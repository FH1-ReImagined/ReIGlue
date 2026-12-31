// FH1 (1580): the shadow lease on Vulkan (src/graphics/fh1_shadow_lease.h says what it does and
// why the texels are the same; this is the GPU part and the render target cache's hooks).
#include "fh1_shadow_lease.h"

#include <rex/cvar.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/vulkan/command_processor.h>
#include <rex/graphics/vulkan/deferred_command_buffer.h>
#include <rex/graphics/vulkan/fh1_gpu_profile.h>
#include <rex/graphics/vulkan/shared_memory.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/ui/vulkan/util.h>

#include "../fh1_test_aids.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

REXCVAR_DEFINE_STRING(vulkan_shadow_lease, "off", "GPU/Vulkan",
                      "FH1 shadow lease (off, verify, keep, lease), off by default: at the resolve "
                      "of a sun shadow map, its texture is written straight from the host depth "
                      "with the arithmetic of the copy and the texture load, instead of the trip "
                      "through guest memory. verify: stock, plus a GPU compare of every lease "
                      "with the loaded texture; keep: the copy to guest memory still runs; lease: "
                      "no copy to guest memory (other readers are counted, and a range with one "
                      "is kept from then on). lease is a measuring setting for now: only the car "
                      "cascade (the default range) is known to be safe with it")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_STRING(vulkan_shadow_lease_write, "storage", "GPU/Vulkan",
                      "FH1 shadow lease: how the lease writes the texture, and which write verify "
                      "checks: storage (the texture gets the storage usage and the lease pass "
                      "writes it directly; the default until the Intel UHD measurement picks one) "
                      "or copy (a buffer, then a copy into the image, as texture loads do). "
                      "verify's storage check is the shader's store into a scratch image, not "
                      "into the texture itself: the pictures of lease and keep check that")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_STRING(vulkan_shadow_lease_ranges, "1D295000", "GPU/Vulkan",
                      "FH1 shadow lease: the guest addresses of the shadow maps it may lease (hex, "
                      "comma separated; the car cascade by default; the others are 1D6C5000, "
                      "1CE95000 and 1CA95000)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DECLARE(uint64_t, readback_resolve_wait_range);
REXCVAR_DECLARE(uint32_t, fh1_output_width);  // FORZA_TEST_SHADOW_LEASE_APPLY_IDLE's request
REXCVAR_DECLARE(uint32_t, fh1_native_scene_scale);
REXCVAR_DECLARE(std::string, fh1_upscaler);

namespace rex::graphics::vulkan {

namespace sl = fh1_shadow_lease;

namespace {

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The lease pass, one body for both writes. The host depth as the dump reads it (an image fetch
// of the render target's depth view, VulkanRenderTargetCache::GetDumpPipeline), converted as the
// dump does for kD24S8 (an unsigned conversion of RoundEven(depth * 16777215), put in bits
// 8...31), then as texture_load_depth_unorm does with the 32-bit word: the copy swaps its bytes
// with the copy's endian and the load swaps them back with the texture's, and the guard
// (TextureTakesLease) requires the two to be equal, so they cancel; then >> 8,
// float(d + (d >> 23)) * 2^-24. pc.misc.x is the depth+2 test perturbation (0 otherwise).
// LeaseStore is the write: into a buffer (kLeaseToBuffer, vulkan_shadow_lease_write=copy, and
// copied into the image after) or into the image itself at the texels' origin pc.misc.yz
// (kLeaseToImage, storage).
constexpr char kLeaseHead[] = R"glsl(#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform texture2D xe_depth;
layout(push_constant) uniform Params {
  ivec4 rect;  // the rectangle's origin in the render target's image, its width and height
  uvec4 misc;  // x: the depth bias of the depth+2 perturbation; y, z: the texels' origin
} pc;
)glsl";
constexpr char kLeaseToBuffer[] =
    R"glsl(layout(set = 1, binding = 0) buffer LeaseTexels { uint texels[]; };
void LeaseStore(uvec2 p, float texel) {
  texels[p.y * uint(pc.rect.z) + p.x] = floatBitsToUint(texel);
}
)glsl";
constexpr char kLeaseToImage[] =
    R"glsl(layout(set = 1, binding = 0, r32f) uniform writeonly image2D xe_texture;
void LeaseStore(uvec2 p, float texel) {
  imageStore(xe_texture, ivec2(pc.misc.yz + p), vec4(texel, 0.0, 0.0, 0.0));
}
)glsl";
constexpr char kLeaseBody[] = R"glsl(void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  if (p.x >= uint(pc.rect.z) || p.y >= uint(pc.rect.w)) {
    return;
  }
  float depth = texelFetch(xe_depth, pc.rect.xy + ivec2(p), 0).x;
  uint packed = bitfieldInsert(0u, uint(roundEven(depth * 16777215.0)) + pc.misc.x, 8, 24);
  uint d = packed >> 8u;
  float texel = float(d + (d >> 23u)) * uintBitsToFloat(0x33800000u);
  LeaseStore(p, texel);
}
)glsl";

// verify: the loaded texture against the lease, 32 bits each. stats (16 words a slot): [0] texels
// that differ, [1] workgroups that ran, [4 + 3k...] the first 4 differences: (y << 16 | x) in the
// rectangle, the lease's bits, the loaded texture's bits. LeaseRead reads the lease: the copy
// write's buffer (kCompareFromBuffer) or the storage write's scratch image at the same texels as
// the texture (kCompareFromImage).
constexpr char kCompareHead[] = R"glsl(#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform texture2DArray xe_texture;
layout(set = 0, binding = 2) buffer Stats { uint stats[]; };
layout(push_constant) uniform Params {
  ivec4 rect;  // the rectangle in the texture: origin, width, height
  uvec4 misc;  // x: the slot's first word
} pc;
)glsl";
constexpr char kCompareFromBuffer[] =
    R"glsl(layout(set = 0, binding = 1) readonly buffer LeaseTexels { uint texels[]; };
uint LeaseRead(uvec2 p) {
  return texels[p.y * uint(pc.rect.z) + p.x];
}
)glsl";
constexpr char kCompareFromImage[] = R"glsl(layout(set = 0, binding = 1) uniform texture2D xe_lease;
uint LeaseRead(uvec2 p) {
  return floatBitsToUint(texelFetch(xe_lease, pc.rect.xy + ivec2(p), 0).x);
}
)glsl";
constexpr char kCompareBody[] = R"glsl(void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  uint base = pc.misc.x;
  if (gl_LocalInvocationIndex == 0u) {
    atomicAdd(stats[base + 1u], 1u);
  }
  if (p.x >= uint(pc.rect.z) || p.y >= uint(pc.rect.w)) {
    return;
  }
  uint stock = floatBitsToUint(texelFetch(xe_texture, ivec3(pc.rect.xy + ivec2(p), 0), 0).x);
  uint mine = LeaseRead(p);
  if (stock != mine) {
    uint n = atomicAdd(stats[base], 1u);
    if (n < 4u) {
      stats[base + 4u + 3u * n] = (p.y << 16u) | p.x;
      stats[base + 5u + 3u * n] = mine;
      stats[base + 6u + 3u * n] = stock;
    }
  }
}
)glsl";

// The poison test aid: `count` words of guest memory from word `first` set to zero.
constexpr char kPoisonShader[] = R"glsl(#version 450
layout(local_size_x = 64) in;
layout(set = 0, binding = 0) buffer Memory { uint words[]; };
layout(push_constant) uniform Params { uvec4 range; } pc;  // x: first word, y: count
void main() {
  uint i = gl_GlobalInvocationID.x;
  if (i < pc.range.y) {
    words[pc.range.x + i] = 0u;
  }
}
)glsl";

// The write-back after a CPU write (WriteBackHolder): the holder's texels into the shared memory
// as the copy would have put them, for the bytes [range.y, range.z) of the texture's memory. The
// texel is float(d + (d >> 23)) * 2^-24 (texture_load_depth_unorm), an exact float, so its 24-bit
// d comes back exactly and goes into bits 8...31 as the dump puts it, with the stencil bits, which
// the load shifts out, 0; the word is swapped with the copy's endian (which the texture's equals),
// at its tiled place (texture_util::GetTiledOffset2D for 4-byte texels). The texture's load then
// gives each texel's 32 bits back.
constexpr char kWriteBackShader[] = R"glsl(#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform texture2DArray xe_texture;
layout(set = 0, binding = 1) buffer Memory { uint words[]; };
layout(push_constant) uniform Params {
  uvec4 texture;  // width, height, row pitch in texels (a multiple of 32), xenos::Endian
  uvec4 range;    // x: the word of `words` at the texture's base; y, z: the bytes written
} pc;
uint TiledOffset(uint x, uint y, uint pitch) {
  uint macro = ((x >> 5u) + (y >> 5u) * (pitch >> 5u)) << 9u;
  uint micro = ((x & 7u) + ((y & 0xEu) << 2u)) << 2u;
  uint offset = macro + ((micro & ~0xFu) << 1u) + (micro & 0xFu) + ((y & 1u) << 4u);
  return ((offset & ~0x1FFu) << 3u) + ((y & 16u) << 7u) + ((offset & 0x1C0u) << 2u) +
         (((((y & 8u) >> 2u) + (x >> 3u)) & 3u) << 6u) + (offset & 0x3Fu);
}
uint Swap(uint v, uint endian) {
  if (endian == 1u || endian == 2u) {
    v = ((v & 0x00FF00FFu) << 8u) | ((v >> 8u) & 0x00FF00FFu);
  }
  if (endian == 2u || endian == 3u) {
    v = (v << 16u) | (v >> 16u);
  }
  return v;
}
void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  if (p.x >= pc.texture.x || p.y >= pc.texture.y) {
    return;
  }
  uint offset = TiledOffset(p.x, p.y, pc.texture.z);
  if (offset < pc.range.y || offset >= pc.range.z) {
    return;
  }
  uint v = uint(texelFetch(xe_texture, ivec3(ivec2(p), 0), 0).x * 16777216.0);
  uint d = v < 0x800000u ? v : v - 1u;
  words[pc.range.x + (offset >> 2u)] = Swap(d << 8u, pc.texture.w);
}
)glsl";

struct PushConstants {
  int32_t rect[4];
  uint32_t misc[4];
};

}  // namespace

bool CompileFh1Compute(std::string_view source, std::vector<uint32_t>& spirv, std::string& error);

Fh1ShadowLease* Fh1ShadowLease::Create(VulkanCommandProcessor& command_processor) {
  sl::Mode mode;
  const std::string value = REXCVAR_GET(vulkan_shadow_lease);
  if (!sl::ParseMode(value, &mode)) {
    REXGPU_WARN("vulkan_shadow_lease={}: not off, verify, keep or lease; it stays off", value);
    return nullptr;
  }
  if (mode == sl::Mode::kOff)
    return nullptr;
  std::vector<uint32_t> ranges;
  std::string error;
  if (!sl::ParseRanges(REXCVAR_GET(vulkan_shadow_lease_ranges), &ranges, &error)) {
    REXGPU_WARN("vulkan_shadow_lease_ranges={}: {}; the shadow lease stays off",
                REXCVAR_GET(vulkan_shadow_lease_ranges), error);
    return nullptr;
  }
  // Test aids (never for play).
  sl::Perturb perturb = sl::Perturb::kNone;
  if (const char* p = std::getenv("FORZA_TEST_SHADOW_LEASE_PERTURB"); p && *p) {
    // depth+2 in every mode (keep and lease: the picture test must then see it), stale in verify.
    if (!sl::ParsePerturb(p, &perturb) ||
        (perturb == sl::Perturb::kStale && mode != sl::Mode::kVerify)) {
      REXGPU_WARN(
          "FORZA_TEST_SHADOW_LEASE_PERTURB={}: only depth+2, or stale with verify; no "
          "perturbation",
          p);
      perturb = sl::Perturb::kNone;
    }
  }
  const bool poison = fh1_test_aids::ParseOn(std::getenv("FORZA_TEST_SHADOW_LEASE_POISON")) &&
                      mode == sl::Mode::kLease;
  // A plain positive number (frames), else 0 with a warning.
  auto frames_of = [](const char* name) -> uint32_t {
    const char* value = std::getenv(name);
    if (!value || !*value)
      return 0;
    uint64_t n = 0;
    bool ok = true;
    for (const char* c = value; *c; ++c) {
      if (*c < '0' || *c > '9' || n > 100000000) {
        ok = false;
        break;
      }
      n = n * 10 + uint64_t(*c - '0');
    }
    if (!ok || !n || n > 100000000) {
      REXGPU_WARN("{}={}: not a plain positive number of frames; it stays off", name, value);
      return 0;
    }
    return uint32_t(n);
  };
  const uint32_t alternate = frames_of("FORZA_TEST_SHADOW_LEASE_ALTERNATE");
  const uint32_t evict = frames_of("FORZA_TEST_SHADOW_LEASE_EVICT");
  const uint32_t evict_idle = frames_of("FORZA_TEST_SHADOW_LEASE_EVICT_IDLE");
  const uint32_t evict_on_frames = frames_of("FORZA_TEST_SHADOW_LEASE_EVICT_ON_FRAMES");
  const uint32_t apply_idle =
      mode == sl::Mode::kOff ? 0 : frames_of("FORZA_TEST_SHADOW_LEASE_APPLY_IDLE");
  const uint32_t trip = mode == sl::Mode::kLease ? frames_of("FORZA_TEST_SHADOW_LEASE_TRIP") : 0;
  // FORZA_TEST_SHADOW_LEASE_CPU_WRITE=<n> (test only): every n-th resolve of a listed range, leased
  // or stock (not keep's or verify's), is followed by a CPU write of one page in the middle of its
  // memory, as the shared memory sees one (its texture is then loaded again at its next use).
  const uint32_t cpu_write = frames_of("FORZA_TEST_SHADOW_LEASE_CPU_WRITE");
  // FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=1 (test only, `lease`): the write-backs before a cache
  // teardown fail as if they could not be made (the copies then run instead); =2: the copies fail
  // too, as if their image could not be made (the change is refused).
  const char* save_fail_value = std::getenv("FORZA_TEST_SHADOW_LEASE_SAVE_FAIL");
  const bool save_fail =
      mode == sl::Mode::kLease && save_fail_value && std::string_view(save_fail_value) == "2";
  const bool write_back_fail =
      mode == sl::Mode::kLease && (fh1_test_aids::ParseOn(save_fail_value) || save_fail);
  // FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE=before or after (test only, with _APPLY_IDLE): its
  // live graphics change is preceded (before) or followed (after) by a CPU write of one page in
  // the middle of each listed range's stale or written-back memory, as the shared memory sees
  // one: the teardown after a CPU write, and a CPU write before the new cache's first load.
  const char* apply_cpu_write_value = std::getenv("FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE");
  const std::string_view apply_cpu_write =
      apply_idle && apply_cpu_write_value ? apply_cpu_write_value : "";
  if (!apply_cpu_write.empty() && apply_cpu_write != "before" && apply_cpu_write != "after") {
    REXGPU_WARN("FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE={}: not before or after; it stays off",
                apply_cpu_write);
  }
  const std::string write = REXCVAR_GET(vulkan_shadow_lease_write);
  if (write != "copy" && write != "storage") {
    REXGPU_WARN("vulkan_shadow_lease_write={}: not copy or storage; storage", write);
  }
  auto* lease =
      new Fh1ShadowLease(command_processor, mode, ranges, perturb, poison, alternate, evict);
  lease->storage_ = write != "copy" && mode != sl::Mode::kVerify;
  lease->verify_storage_ = write != "copy" && mode == sl::Mode::kVerify;
  lease->trip_frame_ = trip;
  lease->evict_idle_ = evict_idle;
  // FORZA_TEST_SHADOW_LEASE_EVICT_ON=<file>: once the file appears (a test driver makes it when
  // it wants: in a menu), an eviction pass with the GPU idle at the end of each of the next
  // _EVICT_ON_FRAMES frames (90 by default); the file is deleted.
  // FORZA_TEST_SHADOW_LEASE_EVICT_AT=<n>: the same passes once, from the n-th frame after the first
  // lease on (no file, so a run can place them to the frame).
  lease->evict_at_ = frames_of("FORZA_TEST_SHADOW_LEASE_EVICT_AT");
  const char* evict_on = std::getenv("FORZA_TEST_SHADOW_LEASE_EVICT_ON");
  if ((evict_on && *evict_on) || lease->evict_at_) {
    lease->evict_on_ = evict_on ? evict_on : "";
    lease->evict_on_frames_ = evict_on_frames ? evict_on_frames : 90;
    lease->evict_on_skip_ =
        fh1_test_aids::ParseOn(std::getenv("FORZA_TEST_SHADOW_LEASE_EVICT_ON_SKIP"));
  }
  lease->apply_idle_ = apply_idle;
  lease->cpu_write_ = cpu_write;
  lease->save_fail_ = save_fail;
  lease->write_back_fail_ = write_back_fail;
  lease->apply_cpu_write_ = apply_cpu_write == "before" ? 1 : apply_cpu_write == "after" ? 2 : 0;
  lease->bias_ = perturb == sl::Perturb::kDepthPlus2 && mode != sl::Mode::kVerify ? 2 : 0;
  std::string list;
  for (uint32_t base : ranges)
    list += fmt::format("{}{:08X}", list.empty() ? "" : ", ", base);
  REXGPU_WARN(
      "Shadow lease on (vulkan_shadow_lease={}, write {}): the sun shadow map resolves to {} are "
      "written into their k_24_8 textures from the host depth{}{}{}{}{}{}{}{}{}{}{}{}",
      sl::ModeName(mode), write != "copy" ? "storage" : "copy", list,
      mode == sl::Mode::kVerify ? ", and compared with the stock load"
      : mode == sl::Mode::kKeep ? " (the copy to guest memory still runs)"
                                : " without the copy to guest memory",
      perturb != sl::Perturb::kNone
          ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_PERTURB={} (the leases are wrong on "
                        "purpose, the compare must see it)",
                        sl::PerturbName(perturb))
          : std::string(),
      poison ? "; TEST: FORZA_TEST_SHADOW_LEASE_POISON=1 (leased memory filled with zeros)" : "",
      alternate ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_ALTERNATE={} (stock and {} in "
                              "turn, every {} frames, stock first)",
                              alternate, sl::ModeName(mode), alternate)
                : std::string(),
      evict ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_EVICT={} (an eviction pass of the "
                          "texture cache as under its hard memory limit every {} frames)",
                          evict, evict)
            : std::string(),
      evict_idle ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_EVICT_IDLE={} (an eviction pass "
                               "of the texture cache as under its hard memory limit once the "
                               "listed ranges have had no resolve for {} frames)",
                               evict_idle, evict_idle)
                 : std::string(),
      lease->evict_on_.empty() && !lease->evict_at_
          ? std::string()
          : fmt::format(
                "; TEST: FORZA_TEST_SHADOW_LEASE_EVICT_{} (once {}, "
                "an eviction pass as under the hard memory limit with the GPU idle at the "
                "end of each of the next {} frames{})",
                lease->evict_at_ ? fmt::format("AT={}", lease->evict_at_)
                                 : fmt::format("ON={}", lease->evict_on_),
                lease->evict_at_ ? "that many frames have passed since the first lease"
                                 : "that file appears",
                lease->evict_on_frames_,
                lease->evict_on_skip_ ? ", and the listed ranges' resolves dropped meanwhile" : ""),
      apply_idle ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_APPLY_IDLE={} (a live graphics "
                               "change once the listed ranges have had no resolve for {} frames; "
                               "with _ALTERNATE only in the {} periods)",
                               apply_idle, apply_idle, sl::ModeName(mode))
                 : std::string(),
      (trip ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_TRIP={} (the first lease "
                          "from that frame on is followed by a reload of its "
                          "texture from the memory it left: a tripwire hit)",
                          trip)
            : std::string()),
      cpu_write ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_CPU_WRITE={} (every {}th leased or "
                              "stock resolve of a listed range is followed by a CPU write of one "
                              "page in the middle of its memory)",
                              cpu_write, cpu_write)
                : std::string(),
      save_fail         ? "; TEST: FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=2 (the write-backs before a "
                          "cache teardown fail, and so do the copies instead of them)"
      : write_back_fail ? "; TEST: FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=1 (the write-backs before a "
                          "cache teardown fail; the copies instead of them run)"
                        : "",
      lease->apply_cpu_write_
          ? fmt::format("; TEST: FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE={} (a CPU write of one "
                        "page of each listed range {} the live graphics change)",
                        apply_cpu_write,
                        lease->apply_cpu_write_ == 1 ? "right before" : "right after")
          : std::string());
  sl::active = lease;
  return lease;
}

Fh1ShadowLease::Fh1ShadowLease(VulkanCommandProcessor& command_processor, Mode mode,
                               const std::vector<uint32_t>& ranges, sl::Perturb perturb,
                               bool poison, uint32_t alternate, uint32_t evict)
    : sl::State(mode, ranges, perturb, poison, alternate),
      command_processor_(command_processor),
      evict_(evict) {
  buffers_.resize(ranges.size());
  pending_.resize(ranges.size());
  first_logged_.resize(ranges.size());
  retired_logged_.resize(ranges.size());
  images_.resize(ranges.size());
  saved_.resize(ranges.size());
  line_ms_ = NowMs();
}

Fh1ShadowLease::~Fh1ShadowLease() {
  sl::active = nullptr;
  REXGPU_WARN("{}", TotalLine());
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const auto& f = device->functions();
  const VkDevice d = device->device();
  for (VkPipeline p : {lease_pipeline_, poison_pipeline_, compare_pipeline_, storage_pipeline_,
                       write_back_pipeline_}) {
    if (p)
      f.vkDestroyPipeline(d, p, nullptr);
  }
  for (VkPipelineLayout l :
       {lease_layout_, poison_layout_, compare_layout_, storage_layout_, write_back_layout_}) {
    if (l)
      f.vkDestroyPipelineLayout(d, l, nullptr);
  }
  for (VkDescriptorPool pool : {compare_pool_, write_back_pool_}) {
    if (pool)
      f.vkDestroyDescriptorPool(d, pool, nullptr);
  }
  for (VkDescriptorSetLayout l : {compare_set_layout_, write_back_set_layout_}) {
    if (l)
      f.vkDestroyDescriptorSetLayout(d, l, nullptr);
  }
  retired_images_.insert(retired_images_.end(), images_.begin(), images_.end());
  for (const Saved& s : saved_)
    retired_images_.push_back({s.image, s.memory});
  for (const Image& i : retired_images_) {
    if (i.view)
      f.vkDestroyImageView(d, i.view, nullptr);
    if (i.image)
      f.vkDestroyImage(d, i.image, nullptr);
    if (i.memory)
      f.vkFreeMemory(d, i.memory, nullptr);
  }
  retired_.insert(retired_.end(), buffers_.begin(), buffers_.end());
  retired_.push_back(stats_);
  for (const Buffer& b : retired_) {
    if (b.buffer)
      f.vkDestroyBuffer(d, b.buffer, nullptr);
    if (b.memory)
      f.vkFreeMemory(d, b.memory, nullptr);
  }
}

bool Fh1ShadowLease::Pipelines(VulkanRenderTargetCache& render_target_cache) {
  if (lease_pipeline_)
    return true;
  if (failed_)
    return false;
  failed_ = true;
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const auto& f = device->functions();
  const VkDevice d = device->device();
  const VkDescriptorSetLayout storage = command_processor_.GetSingleTransientDescriptorLayout(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageBufferCompute);
  VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
  auto make_layout = [&](uint32_t count, const VkDescriptorSetLayout* sets, VkPipelineLayout* out) {
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = count;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    return f.vkCreatePipelineLayout(d, &info, nullptr, out) == VK_SUCCESS;
  };
  // The lease: the render target's transfer source set (depth, stencil), then the texels.
  const VkDescriptorSetLayout lease_sets[2] = {
      render_target_cache.descriptor_set_layout_sampled_image_x2_, storage};
  const VkDescriptorSetLayout storage_sets[2] = {
      render_target_cache.descriptor_set_layout_sampled_image_x2_,
      command_processor_.GetSingleTransientDescriptorLayout(
          VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageImageCompute)};
  if (!make_layout(2, lease_sets, &lease_layout_) || !make_layout(1, &storage, &poison_layout_) ||
      !make_layout(2, storage_sets, &storage_layout_)) {
    REXGPU_ERROR("Shadow lease: pipeline layouts");
    return false;
  }
  // The compare: one set per slot (the texture, the lease: the buffer, or with the storage write
  // the scratch image, sampled; the stats).
  VkDescriptorSetLayoutBinding bindings[3] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    bindings[i].binding = i;
    bindings[i].descriptorType = (i == 2 || (i == 1 && !verify_storage_))
                                     ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                     : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[i].descriptorCount = 1;
    bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = 3;
  set_info.pBindings = bindings;
  if (f.vkCreateDescriptorSetLayout(d, &set_info, nullptr, &compare_set_layout_) != VK_SUCCESS ||
      !make_layout(1, &compare_set_layout_, &compare_layout_)) {
    REXGPU_ERROR("Shadow lease: compare layouts");
    return false;
  }
  if (mode() == Mode::kVerify) {
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * kSlots},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kSlots}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = kSlots;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    if (f.vkCreateDescriptorPool(d, &pool_info, nullptr, &compare_pool_) != VK_SUCCESS) {
      REXGPU_ERROR("Shadow lease: compare descriptor pool");
      return false;
    }
    std::array<VkDescriptorSetLayout, kSlots> layouts;
    layouts.fill(compare_set_layout_);
    std::array<VkDescriptorSet, kSlots> sets{};
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = compare_pool_;
    alloc.descriptorSetCount = kSlots;
    alloc.pSetLayouts = layouts.data();
    if (f.vkAllocateDescriptorSets(d, &alloc, sets.data()) != VK_SUCCESS) {
      REXGPU_ERROR("Shadow lease: compare descriptor sets");
      return false;
    }
    for (uint32_t i = 0; i < kSlots; ++i)
      slots_[i].set = sets[i];
    const VkDeviceSize stats_size = kSlots * kSlotWords * sizeof(uint32_t);
    if (!ui::vulkan::util::CreateDedicatedAllocationBuffer(
            device, stats_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            ui::vulkan::util::MemoryPurpose::kReadback, stats_.buffer, stats_.memory) ||
        f.vkMapMemory(d, stats_.memory, 0, VK_WHOLE_SIZE, 0,
                      reinterpret_cast<void**>(&stats_mapped_)) != VK_SUCCESS) {
      REXGPU_ERROR("Shadow lease: compare statistics buffer");
      return false;
    }
    stats_.size = stats_size;
    std::memset(stats_mapped_, 0, size_t(stats_size));
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = stats_.memory;
    range.size = VK_WHOLE_SIZE;
    f.vkFlushMappedMemoryRanges(d, 1, &range);
  }
  auto make_pipeline = [&](const char* name, const char* source, VkPipelineLayout layout,
                           VkPipeline* out) {
    std::vector<uint32_t> spirv;
    std::string error;
    if (!CompileFh1Compute(source, spirv, error)) {
      REXGPU_ERROR("Shadow lease: the {} shader: {}", name, error);
      return false;
    }
    *out = ui::vulkan::util::CreateComputePipeline(device, layout, spirv.data(),
                                                   spirv.size() * sizeof(uint32_t));
    return *out != VK_NULL_HANDLE;
  };
  const std::string lease_buffer = std::string(kLeaseHead) + kLeaseToBuffer + kLeaseBody;
  const std::string lease_image = std::string(kLeaseHead) + kLeaseToImage + kLeaseBody;
  const std::string compare = std::string(kCompareHead) +
                              (verify_storage_ ? kCompareFromImage : kCompareFromBuffer) +
                              kCompareBody;
  if (!make_pipeline("lease", lease_buffer.c_str(), lease_layout_, &lease_pipeline_) ||
      !make_pipeline("compare", compare.c_str(), compare_layout_, &compare_pipeline_) ||
      !make_pipeline("poison", kPoisonShader, poison_layout_, &poison_pipeline_) ||
      ((storage_ || verify_storage_) &&
       !make_pipeline("lease storage", lease_image.c_str(), storage_layout_, &storage_pipeline_))) {
    if (lease_pipeline_) {
      f.vkDestroyPipeline(d, lease_pipeline_, nullptr);
      lease_pipeline_ = VK_NULL_HANDLE;
    }
    return false;
  }
  failed_ = false;
  return true;
}

bool Fh1ShadowLease::RangeBuffer(int range, VkDeviceSize size) {
  Buffer& b = buffers_[size_t(range)];
  if (b.size >= size)
    return true;
  if (b.buffer)
    retired_.push_back(b);
  b = {};
  if (!ui::vulkan::util::CreateDedicatedAllocationBuffer(
          command_processor_.GetVulkanDevice(), size,
          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
          ui::vulkan::util::MemoryPurpose::kDeviceLocal, b.buffer, b.memory)) {
    REXGPU_ERROR("Shadow lease: a {} KB buffer", size >> 10);
    b = {};
    return false;
  }
  b.size = size;
  return true;
}

bool Fh1ShadowLease::WriteLease(VulkanRenderTargetCache& render_target_cache, uint32_t bias) {
  const Plan& p = plan_;
  const uint32_t w = p.facts.width, h = p.facts.height;
  if (!Pipelines(render_target_cache) || !RangeBuffer(p.range, VkDeviceSize(w) * h * 4)) {
    return false;
  }
  VkDescriptorSet out = command_processor_.AllocateSingleTransientDescriptor(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageBufferCompute);
  if (out == VK_NULL_HANDLE)
    return false;
  const Buffer& buffer = buffers_[size_t(p.range)];
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  VkDescriptorBufferInfo buffer_info{buffer.buffer, 0, VkDeviceSize(w) * h * 4};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = out;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &buffer_info;
  device->functions().vkUpdateDescriptorSets(device->device(), 1, &write, 0, nullptr);
  // The render target as the dump reads it.
  auto& rt = *static_cast<VulkanRenderTargetCache::VulkanRenderTarget*>(p.render_target);
  command_processor_.PushImageMemoryBarrier(
      rt.image(),
      ui::vulkan::util::InitializeSubresourceRange(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                   VK_IMAGE_ASPECT_STENCIL_BIT),
      rt.current_stage_mask(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rt.current_access_mask(),
      VK_ACCESS_SHADER_READ_BIT, rt.current_layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  rt.SetUsage(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  // The buffer's last readers (the copy into a texture, a compare) before it is written again.
  command_processor_.PushBufferMemoryBarrier(
      buffer.buffer, 0, VK_WHOLE_SIZE,
      VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
      VK_ACCESS_SHADER_WRITE_BIT);
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  command_processor_.BindExternalComputePipeline(lease_pipeline_);
  const VkDescriptorSet sets[2] = {rt.GetDescriptorSetTransferSource(), out};
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, lease_layout_, 0, 2, sets, 0,
                                   nullptr);
  PushConstants constants{{int32_t(p.source_x), int32_t(p.source_y), int32_t(w), int32_t(h)},
                          {bias, 0, 0, 0}};
  commands.CmdVkPushConstants(lease_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                              &constants);
  command_processor_.SubmitBarriers(true);
  commands.CmdVkDispatch((w + 7) / 8, (h + 7) / 8, 1);
  return true;
}

void Fh1ShadowLease::CopyToTexture(VulkanTextureCache& texture_cache,
                                   VulkanTextureCache::Texture& texture) {
  const Plan& p = plan_;
  auto& vt = static_cast<VulkanTextureCache::VulkanTexture&>(texture);
  const Buffer& buffer = buffers_[size_t(p.range)];
  command_processor_.PushBufferMemoryBarrier(
      buffer.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  vt.MarkAsUsed();
  // As a load: into the transfer destination usage, or ordered after an earlier copy into it.
  const VulkanTextureCache::VulkanTexture::Usage old_usage =
      vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kTransferDestination);
  VkPipelineStageFlags src_stage;
  VkAccessFlags src_access;
  VkImageLayout old_layout;
  texture_cache.GetTextureUsageMasks(old_usage, src_stage, src_access, old_layout);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), src_stage,
      VK_PIPELINE_STAGE_TRANSFER_BIT, src_access, VK_ACCESS_TRANSFER_WRITE_BIT, old_layout,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      false);
  command_processor_.SubmitBarriers(true);
  VkBufferImageCopy* region =
      command_processor_.deferred_command_buffer().CmdCopyBufferToImageEmplace(
          buffer.buffer, vt.image(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
  *region = {};
  region->bufferOffset = 0;
  region->bufferRowLength = p.facts.width;
  region->bufferImageHeight = p.facts.height;
  region->imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region->imageOffset = {int32_t(p.facts.x), int32_t(p.facts.y), 0};
  region->imageExtent = {p.facts.width, p.facts.height, 1};
}

bool Fh1ShadowLease::LeaseTexture(const VulkanTextureCache::TextureKey& key,
                                  VkFormat format) const {
  if (format != VK_FORMAT_R32_SFLOAT || uint32_t(key.format) != sl::kTextureFormat24_8 ||
      key.scaled_resolve || key.dimension != xenos::DataDimension::k2DOrStacked ||
      key.GetDepthOrArraySize() != 1 || key.mip_max_level || !key.tiled) {
    return false;
  }
  return sl::RangeOf(key.base_page << 12, bases()) >= 0;
}

bool Fh1ShadowLease::WantsStorage(VulkanTextureCache& texture_cache,
                                  const VulkanTextureCache::TextureKey& key,
                                  VkFormat format) const {
  (void)texture_cache;
  return storage_ && LeaseTexture(key, format);
}

bool Fh1ShadowLease::WantsCopySource(const VulkanTextureCache::TextureKey& key,
                                     VkFormat format) const {
  return mode() == sl::Mode::kLease && LeaseTexture(key, format);
}

PFN_vkCmdCopyImage Fh1ShadowLease::CopyImageFunction() {
  if (!copy_image_) {
    const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
    copy_image_ = reinterpret_cast<PFN_vkCmdCopyImage>(
        device->vulkan_instance()->functions().vkGetDeviceProcAddr(device->device(),
                                                                   "vkCmdCopyImage"));
  }
  return copy_image_;
}

// The shared memory's answer whether the pages of [start, + length) still hold what the GPU wrote
// (State::GpuWritten), as the texture cache passes it to the lease.
static bool SharedMemoryGpuWritten(void* memory, uint32_t start, uint32_t length, bool all) {
  SharedMemory& shared = *static_cast<SharedMemory*>(memory);
  return all ? shared.IsRangeAllGpuWritten(start, length) : shared.IsRangeGpuWritten(start, length);
}

bool Fh1ShadowLease::SaveHolders() {
  bool all = true;
  for (size_t i = 0; i < ranges().size(); ++i) {
    const Range& r = ranges()[i];
    if (!r.stale || !r.holder || r.retired || !r.whole)
      continue;  // as HasStaleHolders
    const uint32_t base = r.base;
    auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
        static_cast<VulkanTextureCache::Texture*>(const_cast<void*>(r.holder)));
    auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
    SharedMemory& shared = cache.shared_memory();
    // The write-back first, then the copy if it fails (State::Teardown); the lines say which.
    teardown_cpu_wrote_ = !shared.IsRangeAllGpuWritten(r.extent_start, r.extent_length);
    for_teardown_ = true;
    const TeardownStep step = Teardown(int(i), Facts(cache, vt), SharedMemoryGpuWritten, &shared);
    for_teardown_ = false;
    if (step == TeardownStep::kCopied && teardown_cpu_wrote_) {
      REXGPU_WARN(
          "Shadow lease: {:08X}'s texture copied before a cache teardown after a CPU write into "
          "part of its memory, as its write-back could not be made: the copy is not served, so the "
          "new cache's first load of it reads the lease's stale pages (a tripwire hit)",
          base);
    }
    if (step == TeardownStep::kFailed) {
      REXGPU_ERROR(
          "Shadow lease: {:08X}'s texture could neither be written back nor copied before a cache "
          "teardown",
          base);
      all = false;
    }
  }
  return all;
}

void Fh1ShadowLease::SceneToUiLayer() {
  for (size_t i = 0; i < ranges().size(); ++i) {
    if (!WriteBackAllowed(int(i)))
      continue;
    auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
        static_cast<VulkanTextureCache::Texture*>(const_cast<void*>(ranges()[i].holder)));
    auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
    for_layer_ = true;
    const bool written =
        LayerChange(int(i), Facts(cache, vt), SharedMemoryGpuWritten, &cache.shared_memory());
    for_layer_ = false;
    if (written && layer_lines_ < 10) {
      ++layer_lines_;
      REXGPU_WARN(
          "Shadow lease: frame {} draws its scene in the UI's layer: {:08X}'s texels written back "
          "from its texture into guest memory first{}; not stale any more",
          command_processor_.GetCurrentFrame(), ranges()[i].base,
          ranges()[i].mirrored ? " and mirrored to the UI's copy" : " (not mirrored)");
    }
  }
}

bool Fh1ShadowLease::MirrorWriteBack(int range) {
  const Range& r = ranges()[size_t(range)];
  reg::RB_COPY_DEST_INFO info{};
  info.copy_dest_format = xenos::ColorFormat::k_8_8_8_8;  // any 32-bit format: whole words move
  info.copy_dest_endian = xenos::Endian128(r.written_back_texture.endian);
  return command_processor_.Fh1MirrorWrittenBack(r.extent_start, r.extent_length, info);
}

bool Fh1ShadowLease::CopyHolder(int range) {
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  const Range& r = ranges()[size_t(range)];
  auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
      static_cast<VulkanTextureCache::Texture*>(const_cast<void*>(r.holder)));
  auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
  const VulkanTextureCache::TextureKey key = vt.key();
  const uint32_t width = key.GetWidth(), height = key.GetHeight();
  Saved& s = saved_[size_t(range)];
  if (save_fail_) {
    REXGPU_ERROR(
        "Shadow lease: TEST: FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=2: the copy of {:08X}'s texture "
        "before a cache teardown not made",
        r.base);
    return false;
  }
  if (!s.image || s.width != width || s.height != height) {
    if (s.image)
      retired_images_.push_back({s.image, s.memory});
    s = {};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R32_SFLOAT;  // LeaseTexture's
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!ui::vulkan::util::CreateDedicatedAllocationImage(
            device, info, ui::vulkan::util::MemoryPurpose::kDeviceLocal, s.image, s.memory)) {
      REXGPU_ERROR("Shadow lease: a {}x{} image for the copy of {:08X}'s texture", width, height,
                   r.base);
      s = {};
      return false;
    }
    s.width = width;
    s.height = height;
  }
  // The texture: into the transfer source layout and back (if the teardown fails, the old
  // caches stay in use).
  VkPipelineStageFlags stage;
  VkAccessFlags access;
  VkImageLayout layout;
  const VulkanTextureCache::VulkanTexture::Usage usage =
      vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kTransferDestination);
  vt.SetUsage(usage);  // read only: the copy leaves it as it was
  cache.GetTextureUsageMasks(usage, stage, access, layout);
  if (layout == VK_IMAGE_LAYOUT_UNDEFINED) {
    // Written by a lease, so never undefined; if it were, nothing could be copied from it.
    REXGPU_ERROR("Shadow lease: {:08X}'s texture has no known layout: not copied", r.base);
    return false;
  }
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), stage,
      VK_PIPELINE_STAGE_TRANSFER_BIT, access, VK_ACCESS_TRANSFER_READ_BIT, layout,
      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      false);
  command_processor_.PushImageMemoryBarrier(
      s.image, ui::vulkan::util::InitializeSubresourceRange(), VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      false);
  command_processor_.SubmitBarriers(true);
  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {width, height, 1};
  commands.CmdVkCopyImage(CopyImageFunction(), vt.image(), s.image, region);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), VK_PIPELINE_STAGE_TRANSFER_BIT,
      stage, 0, access, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout, VK_QUEUE_FAMILY_IGNORED,
      VK_QUEUE_FAMILY_IGNORED, false);
  command_processor_.PushImageMemoryBarrier(
      s.image, ui::vulkan::util::InitializeSubresourceRange(), VK_PIPELINE_STAGE_TRANSFER_BIT,
      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  command_processor_.SubmitBarriers(true);
  s.key = key;
  REXGPU_WARN(
      "Shadow lease: {:08X}'s texture copied before a cache teardown in frame {}, as its "
      "write-back could not be made (its memory is stale): the new cache's first load of it is "
      "written from the copy unless the CPU writes a page of it first",
      r.base, command_processor_.GetCurrentFrame());
  return true;
}

int Fh1ShadowLease::ServeCheck(void* texture_pointer, GpuWritten gpu_written, void* context) {
  auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
      static_cast<VulkanTextureCache::Texture*>(texture_pointer));
  auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
  const VulkanTextureCache::TextureKey& key = vt.key();
  if (sl::RangeOf(key.base_page << 12, bases()) < 0)
    return -1;
  const int range =
      ServeRange(Facts(cache, vt), uint32_t(vt.GetGuestBaseSize()), gpu_written, context);
  if (range < 0)
    return -1;
  const Saved& s = saved_[size_t(range)];
  if (!s.image || !(s.key == key) || s.width != key.GetWidth() || s.height != key.GetHeight())
    return -1;
  return range;
}

void Fh1ShadowLease::ServeLoad(void* texture_pointer, int range) {
  auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
      static_cast<VulkanTextureCache::Texture*>(texture_pointer));
  const Saved& s = saved_[size_t(range)];
  auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
  vt.MarkAsUsed();
  // As a load: into the transfer destination usage.
  const VulkanTextureCache::VulkanTexture::Usage old_usage =
      vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kTransferDestination);
  VkPipelineStageFlags stage;
  VkAccessFlags access;
  VkImageLayout layout;
  cache.GetTextureUsageMasks(old_usage, stage, access, layout);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), stage,
      VK_PIPELINE_STAGE_TRANSFER_BIT, access, VK_ACCESS_TRANSFER_WRITE_BIT, layout,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      false);
  command_processor_.SubmitBarriers(true);
  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {s.width, s.height, 1};
  command_processor_.deferred_command_buffer().CmdVkCopyImage(CopyImageFunction(), s.image,
                                                              vt.image(), region);
  Served(range, texture_pointer);
  if (!served_logged_) {
    served_logged_ = true;
    REXGPU_WARN(
        "Shadow lease: {:08X}'s new texture written from the copy saved before the cache "
        "teardown in frame {} (not loaded from the memory the lease left)",
        bases()[size_t(range)], command_processor_.GetCurrentFrame());
  }
}

bool Fh1ShadowLease::WriteBackPipeline() {
  if (write_back_pipeline_)
    return true;
  if (write_back_failed_)
    return false;
  write_back_failed_ = true;
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const auto& f = device->functions();
  const VkDevice d = device->device();
  VkDescriptorSetLayoutBinding bindings[2] = {};
  for (uint32_t i = 0; i < 2; ++i) {
    bindings[i].binding = i;
    bindings[i].descriptorType =
        i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[i].descriptorCount = 1;
    bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = 2;
  set_info.pBindings = bindings;
  const uint32_t count = kWriteBackSets;
  VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count},
                                   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, count}};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = count;
  pool_info.poolSizeCount = 2;
  pool_info.pPoolSizes = sizes;
  VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants)};
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &write_back_set_layout_;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &push;
  if (f.vkCreateDescriptorSetLayout(d, &set_info, nullptr, &write_back_set_layout_) !=
          VK_SUCCESS ||
      f.vkCreateDescriptorPool(d, &pool_info, nullptr, &write_back_pool_) != VK_SUCCESS ||
      f.vkCreatePipelineLayout(d, &layout_info, nullptr, &write_back_layout_) != VK_SUCCESS) {
    REXGPU_ERROR("Shadow lease: the write-back's layouts");
    return false;
  }
  std::array<VkDescriptorSetLayout, kWriteBackSets> layouts;
  layouts.fill(write_back_set_layout_);
  std::array<VkDescriptorSet, kWriteBackSets> sets{};
  VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  alloc.descriptorPool = write_back_pool_;
  alloc.descriptorSetCount = count;
  alloc.pSetLayouts = layouts.data();
  if (f.vkAllocateDescriptorSets(d, &alloc, sets.data()) != VK_SUCCESS) {
    REXGPU_ERROR("Shadow lease: the write-back's descriptor sets");
    return false;
  }
  for (uint32_t i = 0; i < count; ++i)
    write_back_sets_[i].set = sets[i];
  std::vector<uint32_t> spirv;
  std::string error;
  if (!CompileFh1Compute(kWriteBackShader, spirv, error)) {
    REXGPU_ERROR("Shadow lease: the write-back shader: {}", error);
    return false;
  }
  write_back_pipeline_ = ui::vulkan::util::CreateComputePipeline(
      device, write_back_layout_, spirv.data(), spirv.size() * sizeof(uint32_t));
  if (!write_back_pipeline_) {
    REXGPU_ERROR("Shadow lease: the write-back pipeline");
    return false;
  }
  write_back_failed_ = false;
  return true;
}

bool Fh1ShadowLease::WriteBackHolder(int range, const void* texture_pointer) {
  auto& vt = *static_cast<VulkanTextureCache::VulkanTexture*>(
      static_cast<VulkanTextureCache::Texture*>(const_cast<void*>(texture_pointer)));
  auto& cache = static_cast<VulkanTextureCache&>(vt.texture_cache());
  auto& shared_memory = static_cast<VulkanSharedMemory&>(cache.shared_memory());
  const Range& r = ranges()[size_t(range)];
  const VulkanTextureCache::TextureKey& key = vt.key();
  const uint32_t base = key.base_page << 12;
  const sl::TextureFacts facts = Facts(cache, vt);
  if (for_teardown_ && write_back_fail_) {
    REXGPU_ERROR(
        "Shadow lease: TEST: FORZA_TEST_SHADOW_LEASE_SAVE_FAIL: the write-back of {:08X}'s "
        "texture before a cache teardown not made",
        r.base);
    return false;
  }
  // Never over a retired range: its GPU-written pages may hold another writer's bytes.
  if (!r.stale || r.retired || base != r.extent_start ||
      facts.format != sl::kTextureFormat24_8 || !facts.r32_float || !facts.plain_2d ||
      facts.scaled || !WriteBackPipeline()) {
    return false;
  }
  // The host pages of the extent that still hold what the GPU wrote (the CPU's are uploaded from
  // its memory by the load that follows), as runs of bytes from the texture's base. The steps
  // start at the host page holding the base and never cover parts of two host pages (16 KB
  // pages and a base that is only 4 KB aligned: sl::PageSteps).
  const uint32_t page = UINT32_C(1) << shared_memory.page_size_log2();
  std::vector<std::pair<uint32_t, uint32_t>> runs;
  uint32_t pages = 0;
  const uint32_t steps =
      sl::PageSteps(base, r.extent_length, page, [&](uint32_t start, uint32_t length) {
        if (!shared_memory.IsRangeAllGpuWritten(start, length))
          return;
        ++pages;
        const uint32_t offset = start - base;
        if (!runs.empty() && runs.back().second == offset) {
          runs.back().second = offset + length;
        } else {
          runs.emplace_back(offset, offset + length);
        }
      });
  if (runs.empty() || runs.size() > 16)
    return false;
  const uint64_t completed = command_processor_.GetCompletedSubmission();
  WriteBackSet* slot = nullptr;
  for (WriteBackSet& w : write_back_sets_) {
    if (w.submission <= completed) {
      slot = &w;
      break;
    }
  }
  if (!slot)
    return false;
  const VkImageView view = vt.GetView(false, xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA, true);
  if (view == VK_NULL_HANDLE)
    return false;
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const VkDeviceSize align =
      std::max<VkDeviceSize>(device->properties().minStorageBufferOffsetAlignment, 4);
  const VkDeviceSize buffer_offset = VkDeviceSize(base) / align * align;
  VkDescriptorImageInfo image_info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorBufferInfo buffer_info{shared_memory.buffer(), buffer_offset,
                                     VkDeviceSize(base) + r.extent_length - buffer_offset};
  VkWriteDescriptorSet writes[2] = {};
  for (uint32_t i = 0; i < 2; ++i) {
    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i].dstSet = slot->set;
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType =
        i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  }
  writes[0].pImageInfo = &image_info;
  writes[1].pBufferInfo = &buffer_info;
  device->functions().vkUpdateDescriptorSets(device->device(), 2, writes, 0, nullptr);
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  Fh1GpuZoneScope gpu_zone(commands, Fh1GpuProfile::kLease);
  // The texture sampled by this pass (and by the guest's shaders as usual afterwards).
  vt.MarkAsUsed();
  const auto old_usage = vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kGuestShaderSampled);
  VkPipelineStageFlags src_stage, dst_stage;
  VkAccessFlags src_access, dst_access;
  VkImageLayout old_layout, new_layout;
  cache.GetTextureUsageMasks(old_usage, src_stage, src_access, old_layout);
  cache.GetTextureUsageMasks(VulkanTextureCache::VulkanTexture::Usage::kGuestShaderSampled,
                             dst_stage, dst_access, new_layout);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), src_stage,
      dst_stage | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, src_access, dst_access, old_layout,
      new_layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  shared_memory.Use(VulkanSharedMemory::Usage::kComputeWrite, {base, r.extent_length});
  command_processor_.BindExternalComputePipeline(write_back_pipeline_);
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, write_back_layout_, 0, 1,
                                   &slot->set, 0, nullptr);
  command_processor_.SubmitBarriers(true);
  const uint32_t w = facts.width, h = facts.height;
  for (const auto& run : runs) {
    PushConstants constants{{int32_t(w), int32_t(h), int32_t(facts.pitch), int32_t(facts.endian)},
                            {uint32_t((base - buffer_offset) / 4), run.first, run.second, 0}};
    commands.CmdVkPushConstants(write_back_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                                sizeof(constants), &constants);
    commands.CmdVkDispatch((w + 7) / 8, (h + 7) / 8, 1);
  }
  // The texture's next barrier starts from the guest shaders' stages: this pass's read is ordered
  // before them.
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(),
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, dst_stage, 0, 0, new_layout, new_layout,
      VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  slot->submission = command_processor_.GetCurrentSubmission();
  if (for_teardown_) {
    REXGPU_WARN(
        "Shadow lease: {:08X}'s texels written back from its texture into the {} of {} pages "
        "that still held the lease ({} runs) in frame {}, before a cache teardown{}: not stale "
        "any more, the new cache loads it from that memory",
        r.base, pages, steps, runs.size(), command_processor_.GetCurrentFrame(),
        teardown_cpu_wrote_ ? " (the CPU wrote the others since the lease)" : "");
  } else if (!for_layer_ && write_back_lines_ < 10) {
    ++write_back_lines_;
    REXGPU_WARN(
        "Shadow lease: {:08X}'s texture went out of date through a CPU write into part of its "
        "stale memory in frame {}: its texels written back into the {} of {} pages that still "
        "held the lease ({} runs) before its reload; not stale any more, leased again from the "
        "next resolve",
        r.base, command_processor_.GetCurrentFrame(), pages, steps, runs.size());
  }
  return true;
}

void Fh1ShadowLease::CpuWriteForTest(VulkanSharedMemory& shared_memory, uint32_t start,
                                     uint32_t length) {
  if (!cpu_write_ || ++cpu_write_resolves_ % cpu_write_)
    return;
  const uint32_t page = UINT32_C(1) << shared_memory.page_size_log2();
  const uint32_t address = (start + length / 2) & ~(page - 1);
  shared_memory.MemoryInvalidationCallback(address, page, true);
  if (!cpu_writes_++) {
    REXGPU_WARN(
        "FORZA_TEST_SHADOW_LEASE_CPU_WRITE: the page at {:08X} written by the CPU after a resolve "
        "of the listed range at {:08X} in frame {} (and after every {}th from then on)",
        address, start, command_processor_.GetCurrentFrame(), cpu_write_);
  }
}

std::string Fh1ShadowLease::TakeApplyRequest() {
  std::string request;
  request.swap(apply_request_);
  if (!request.empty() && apply_cpu_write_ == 1)
    CpuWriteAtChangeForTest("before");
  apply_cpu_write_after_ = !request.empty() && apply_cpu_write_ == 2;
  return request;
}

void Fh1ShadowLease::LiveChangeApplied() {
  if (apply_cpu_write_after_)
    CpuWriteAtChangeForTest("after");
  apply_cpu_write_after_ = false;
}

void Fh1ShadowLease::CpuWriteAtChangeForTest(const char* when) {
  if (!shared_memory_)
    return;
  const uint32_t page = UINT32_C(1) << shared_memory_->page_size_log2();
  for (const Range& r : ranges()) {
    if ((!r.stale && !r.written_back) || !r.extent_length)
      continue;
    const uint32_t address = (r.extent_start + r.extent_length / 2) & ~(page - 1);
    shared_memory_->MemoryInvalidationCallback(address, page, true);
    REXGPU_WARN(
        "FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE: the page at {:08X} of {:08X} written by the "
        "CPU {} the live graphics change in frame {} ({})",
        address, r.base, when, command_processor_.GetCurrentFrame(),
        r.stale ? "stale" : "written back");
  }
}

bool Fh1ShadowLease::WriteLeaseStorage(VulkanRenderTargetCache& render_target_cache,
                                       VulkanTextureCache& texture_cache,
                                       VulkanTextureCache::Texture& texture) {
  auto& vt = static_cast<VulkanTextureCache::VulkanTexture&>(texture);
  if (!vt.fh1_lease_view() || !Pipelines(render_target_cache) || !storage_pipeline_)
    return false;
  const Plan& p = plan_;
  VkDescriptorSet out = command_processor_.AllocateSingleTransientDescriptor(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageImageCompute);
  if (out == VK_NULL_HANDLE)
    return false;
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  VkDescriptorImageInfo image_info{VK_NULL_HANDLE, vt.fh1_lease_view(), VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = out;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  write.pImageInfo = &image_info;
  device->functions().vkUpdateDescriptorSets(device->device(), 1, &write, 0, nullptr);
  auto& rt = *static_cast<VulkanRenderTargetCache::VulkanRenderTarget*>(p.render_target);
  command_processor_.PushImageMemoryBarrier(
      rt.image(),
      ui::vulkan::util::InitializeSubresourceRange(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                   VK_IMAGE_ASPECT_STENCIL_BIT),
      rt.current_stage_mask(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rt.current_access_mask(),
      VK_ACCESS_SHADER_READ_BIT, rt.current_layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  rt.SetUsage(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  vt.MarkAsUsed();
  // Into the compute destination usage (the general layout), as a direct load leaves it.
  const auto old_usage = vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kComputeDestination);
  VkPipelineStageFlags src_stage;
  VkAccessFlags src_access;
  VkImageLayout old_layout;
  texture_cache.GetTextureUsageMasks(old_usage, src_stage, src_access, old_layout);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), src_stage,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, src_access, VK_ACCESS_SHADER_WRITE_BIT, old_layout,
      VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  command_processor_.BindExternalComputePipeline(storage_pipeline_);
  const VkDescriptorSet sets[2] = {rt.GetDescriptorSetTransferSource(), out};
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, storage_layout_, 0, 2, sets, 0,
                                   nullptr);
  const uint32_t w = p.facts.width, h = p.facts.height;
  PushConstants constants{{int32_t(p.source_x), int32_t(p.source_y), int32_t(w), int32_t(h)},
                          {bias_, p.facts.x, p.facts.y, 0}};
  commands.CmdVkPushConstants(storage_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                              &constants);
  command_processor_.SubmitBarriers(true);
  commands.CmdVkDispatch((w + 7) / 8, (h + 7) / 8, 1);
  return true;
}

bool Fh1ShadowLease::WriteTextures(VulkanRenderTargetCache& render_target_cache,
                                   VulkanTextureCache& texture_cache,
                                   const std::vector<VulkanTextureCache::Texture*>& textures) {
  bool buffer_written = false;
  for (VulkanTextureCache::Texture* texture : textures) {
    if (storage_ && WriteLeaseStorage(render_target_cache, texture_cache, *texture)) {
      Wrote(plan_.range, true);
      last_write_ = "storage";
      continue;
    }
    if (!buffer_written) {
      if (!WriteLease(render_target_cache, bias_))
        return false;
      buffer_written = true;
    }
    CopyToTexture(texture_cache, *texture);
    Wrote(plan_.range, false);
    // The default storage write falls back to the copy for a texture without its view: a
    // direct-upload texture (NVIDIA), or one made without the storage usage.
    auto& vt = static_cast<VulkanTextureCache::VulkanTexture&>(*texture);
    last_write_ = !storage_           ? "copy"
                  : vt.storage_view() ? "copy (a direct-upload texture: no lease view)"
                                      : "copy (the texture has no storage usage)";
  }
  return true;
}

bool Fh1ShadowLease::ScratchImage(int range, uint32_t width, uint32_t height) {
  Image& i = images_[size_t(range)];
  if (i.image && i.width >= width && i.height >= height)
    return true;
  if (i.image)
    retired_images_.push_back(i);  // may be in flight: freed at exit
  i = {};
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = VK_FORMAT_R32_SFLOAT;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  // As a leased texture: sampled, with the storage usage the storage write adds.
  info.usage =
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (!ui::vulkan::util::CreateDedicatedAllocationImage(
          device, info, ui::vulkan::util::MemoryPurpose::kDeviceLocal, i.image, i.memory)) {
    REXGPU_ERROR("Shadow lease: a {}x{} scratch image", width, height);
    i = {};
    return false;
  }
  VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view_info.image = i.image;
  view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view_info.format = VK_FORMAT_R32_SFLOAT;
  view_info.subresourceRange = ui::vulkan::util::InitializeSubresourceRange();
  if (device->functions().vkCreateImageView(device->device(), &view_info, nullptr, &i.view) !=
      VK_SUCCESS) {
    retired_images_.push_back(i);
    i = {};
    return false;
  }
  i.width = width;
  i.height = height;
  return true;
}

bool Fh1ShadowLease::WriteScratchStorage(VulkanRenderTargetCache& render_target_cache,
                                         uint32_t bias) {
  const Plan& p = plan_;
  const uint32_t w = p.facts.width, h = p.facts.height;
  if (!Pipelines(render_target_cache) || !storage_pipeline_ ||
      !ScratchImage(p.range, std::max(p.facts.dest_pitch, p.facts.x + w),
                    std::max(p.facts.dest_height, p.facts.y + h))) {
    return false;
  }
  Image& i = images_[size_t(p.range)];
  VkDescriptorSet out = command_processor_.AllocateSingleTransientDescriptor(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageImageCompute);
  if (out == VK_NULL_HANDLE)
    return false;
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  VkDescriptorImageInfo image_info{VK_NULL_HANDLE, i.view, VK_IMAGE_LAYOUT_GENERAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = out;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  write.pImageInfo = &image_info;
  device->functions().vkUpdateDescriptorSets(device->device(), 1, &write, 0, nullptr);
  auto& rt = *static_cast<VulkanRenderTargetCache::VulkanRenderTarget*>(p.render_target);
  command_processor_.PushImageMemoryBarrier(
      rt.image(),
      ui::vulkan::util::InitializeSubresourceRange(VK_IMAGE_ASPECT_DEPTH_BIT |
                                                   VK_IMAGE_ASPECT_STENCIL_BIT),
      rt.current_stage_mask(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rt.current_access_mask(),
      VK_ACCESS_SHADER_READ_BIT, rt.current_layout(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  rt.SetUsage(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  // As WriteLeaseStorage takes a texture: from its last use (the compare's read) into the general
  // layout for the compute write.
  command_processor_.PushImageMemoryBarrier(
      i.image, ui::vulkan::util::InitializeSubresourceRange(),
      i.layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                            : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      // Still GENERAL: its last access was the previous lease's write (two resolves before a
      // load, a compare not made), so write after write.
      i.layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0
      : i.layout == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_SHADER_WRITE_BIT
                                            : VK_ACCESS_SHADER_READ_BIT,
      VK_ACCESS_SHADER_WRITE_BIT, i.layout, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
      VK_QUEUE_FAMILY_IGNORED, false);
  i.layout = VK_IMAGE_LAYOUT_GENERAL;
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  command_processor_.BindExternalComputePipeline(storage_pipeline_);
  const VkDescriptorSet sets[2] = {rt.GetDescriptorSetTransferSource(), out};
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, storage_layout_, 0, 2, sets, 0,
                                   nullptr);
  PushConstants constants{{int32_t(p.source_x), int32_t(p.source_y), int32_t(w), int32_t(h)},
                          {bias, p.facts.x, p.facts.y, 0}};
  commands.CmdVkPushConstants(storage_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                              &constants);
  command_processor_.SubmitBarriers(true);
  commands.CmdVkDispatch((w + 7) / 8, (h + 7) / 8, 1);
  return true;
}

void Fh1ShadowLease::Poison(VulkanSharedMemory& shared_memory, uint32_t start, uint32_t length) {
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const VkDeviceSize align =
      std::max<VkDeviceSize>(device->properties().minStorageBufferOffsetAlignment, 4);
  const uint32_t first = start & ~3u, end = (start + length + 3) & ~3u;
  const VkDeviceSize offset = VkDeviceSize(first) / align * align;
  VkDescriptorSet set = command_processor_.AllocateSingleTransientDescriptor(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageBufferCompute);
  if (set == VK_NULL_HANDLE)
    return;
  VkDescriptorBufferInfo info{shared_memory.buffer(), offset, VkDeviceSize(end) - offset};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = set;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &info;
  device->functions().vkUpdateDescriptorSets(device->device(), 1, &write, 0, nullptr);
  shared_memory.Use(VulkanSharedMemory::Usage::kComputeWrite, {first, end - first});
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  command_processor_.BindExternalComputePipeline(poison_pipeline_);
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, poison_layout_, 0, 1, &set, 0,
                                   nullptr);
  const uint32_t words = (end - first) / 4;
  PushConstants constants{{}, {uint32_t((first - offset) / 4), words, 0, 0}};
  commands.CmdVkPushConstants(poison_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                              &constants);
  command_processor_.SubmitBarriers(true);
  commands.CmdVkDispatch((words + 63) / 64, 1, 1);
  PoisonFilled();
}

sl::TextureFacts Fh1ShadowLease::Facts(VulkanTextureCache& texture_cache,
                                       VulkanTextureCache::Texture& texture) {
  const auto& key = texture.key();
  sl::TextureFacts t;
  t.format = uint32_t(key.format);
  t.width = key.GetWidth();
  t.height = key.GetHeight();
  t.plain_2d = key.dimension == xenos::DataDimension::k2DOrStacked &&
               key.GetDepthOrArraySize() == 1 && key.tiled && !key.mip_max_level &&
               !key.packed_mips;
  t.scaled = key.scaled_resolve;
  t.signed_separate = key.signed_separate;
  auto& vt = static_cast<VulkanTextureCache::VulkanTexture&>(texture);
  t.one_image = vt.upload_texture() == &vt;
  const auto& host = texture_cache.GetHostFormatPair(key);
  t.r32_float =
      host.format_unsigned.load_shader == VulkanTextureCache::kLoadShaderIndexDepthUnorm &&
      host.format_unsigned.format == VK_FORMAT_R32_SFLOAT;
  t.base = key.base_page << 12;
  t.pitch = key.pitch * 32;
  t.endian = uint32_t(key.endianness);
  return t;
}

void Fh1ShadowLease::LogFirstLease(int range, VulkanRenderTargetCache& render_target_cache,
                                   const char* write) {
  if (first_logged_[size_t(range)])
    return;
  first_logged_[size_t(range)] = true;
  if (!first_lease_frame_)
    first_lease_frame_ = command_processor_.GetCurrentFrame();
  const Plan& p = plan_;
  const auto key = p.render_target->key();
  const VkFormat format = render_target_cache.GetDepthVulkanFormat(key.GetDepthFormat());
  REXGPU_WARN(
      "Shadow lease ({}, write {}): the first lease of {:08X} in frame {}: texels ({}, {}) {}x{} "
      "from the host depth at ({}, {}) of the 1x render target at tile {} (pitch {} tiles), host "
      "format {}",
      sl::ModeName(p.mode), write, bases()[size_t(range)], command_processor_.GetCurrentFrame(),
      p.facts.x, p.facts.y, p.facts.width, p.facts.height, p.source_x, p.source_y,
      uint32_t(key.base_tiles), uint32_t(key.pitch_tiles_at_32bpp),
      format == VK_FORMAT_D24_UNORM_S8_UINT    ? "D24_UNORM_S8_UINT"
      : format == VK_FORMAT_D32_SFLOAT_S8_UINT ? "D32_SFLOAT_S8_UINT"
                                               : "other");
}

void Fh1ShadowLease::TextureLoaded(void* texture_pointer) {
  if (mode() != Mode::kVerify)
    return;
  auto& texture = *static_cast<VulkanTextureCache::Texture*>(texture_pointer);
  auto& texture_cache = static_cast<VulkanTextureCache&>(texture.texture_cache());
  const int range = sl::RangeOf(texture.key().base_page << 12, bases());
  if (range < 0)
    return;
  Pending& pending = pending_[size_t(range)];
  if (!pending.valid)
    return;
  if (!sl::TextureTakesLease(Facts(texture_cache, texture), pending.facts))
    return;
  pending.valid = false;
  Slot* slot = nullptr;
  for (Slot& s : slots_) {
    if (!s.busy) {
      slot = &s;
      break;
    }
  }
  if (!slot || !compare_pipeline_) {
    CompareSkipped();
    return;
  }
  auto& vt = static_cast<VulkanTextureCache::VulkanTexture&>(texture);
  const VkImageView view = vt.GetView(false, xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA, true);
  if (view == VK_NULL_HANDLE) {
    CompareSkipped();
    return;
  }
  const uint32_t slot_index = uint32_t(slot - slots_.data());
  const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
  const Buffer& buffer = buffers_[size_t(range)];
  const auto& f = pending.facts;
  Image& scratch = images_[size_t(range)];
  if (verify_storage_ && !scratch.view) {
    CompareSkipped();
    return;
  }
  VkDescriptorImageInfo image_info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo scratch_info{VK_NULL_HANDLE, scratch.view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorBufferInfo lease_info{buffer.buffer, 0, VkDeviceSize(f.width) * f.height * 4};
  VkDescriptorBufferInfo stats_info{stats_.buffer, 0, VK_WHOLE_SIZE};
  VkWriteDescriptorSet writes[3] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i].dstSet = slot->set;
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = (i == 2 || (i == 1 && !verify_storage_))
                                   ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                   : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  }
  writes[0].pImageInfo = &image_info;
  if (verify_storage_) {
    writes[1].pImageInfo = &scratch_info;
  } else {
    writes[1].pBufferInfo = &lease_info;
  }
  writes[2].pBufferInfo = &stats_info;
  device->functions().vkUpdateDescriptorSets(device->device(), 3, writes, 0, nullptr);
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  Fh1GpuZoneScope gpu_zone(commands, Fh1GpuProfile::kLease);
  // The loaded image, sampled by the compare and then by the guest's shaders as usual.
  const auto old_usage = vt.SetUsage(VulkanTextureCache::VulkanTexture::Usage::kGuestShaderSampled);
  VkPipelineStageFlags src_stage, dst_stage;
  VkAccessFlags src_access, dst_access;
  VkImageLayout old_layout, new_layout;
  texture_cache.GetTextureUsageMasks(old_usage, src_stage, src_access, old_layout);
  texture_cache.GetTextureUsageMasks(VulkanTextureCache::VulkanTexture::Usage::kGuestShaderSampled,
                                     dst_stage, dst_access, new_layout);
  command_processor_.PushImageMemoryBarrier(
      vt.image(), ui::vulkan::util::InitializeSubresourceRange(), src_stage,
      dst_stage | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, src_access, dst_access, old_layout,
      new_layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  if (verify_storage_) {
    // The storage write's image into the sampled layout, as the guest's shaders get a texture.
    command_processor_.PushImageMemoryBarrier(
        scratch.image, ui::vulkan::util::InitializeSubresourceRange(),
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, scratch.layout,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        false);
    scratch.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  } else {
    command_processor_.PushBufferMemoryBarrier(
        buffer.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT);
  }
  command_processor_.BindExternalComputePipeline(compare_pipeline_);
  commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, compare_layout_, 0, 1,
                                   &slot->set, 0, nullptr);
  PushConstants constants{{int32_t(f.x), int32_t(f.y), int32_t(f.width), int32_t(f.height)},
                          {slot_index * kSlotWords, 0, 0, 0}};
  commands.CmdVkPushConstants(compare_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants),
                              &constants);
  command_processor_.SubmitBarriers(true);
  commands.CmdVkDispatch((f.width + 7) / 8, (f.height + 7) / 8, 1);
  // The counts visible to the host once the submission's fence is signalled.
  command_processor_.PushBufferMemoryBarrier(
      stats_.buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
      VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, false);
  command_processor_.SubmitBarriers(true);
  slot->busy = true;
  slot->submission = command_processor_.GetCurrentSubmission();
  slot->range = range;
  slot->x = f.x;
  slot->y = f.y;
  slot->width = f.width;
  slot->height = f.height;
}

bool Fh1ShadowLease::TakeFrameEviction() {
  if (!evict_on_left_)
    return false;
  if (!--evict_on_left_ && evict_on_skip_) {
    REXGPU_WARN("FORZA_TEST_SHADOW_LEASE_EVICT_ON: the passes end in frame {}; {} resolves dropped",
                command_processor_.GetCurrentFrame(), skipped_resolves_);
  }
  return true;
}

void Fh1ShadowLease::LoadHit(const void* texture_pointer) {
  if (!texture_pointer || load_hit_lines_ >= 10)
    return;
  ++load_hit_lines_;
  const auto& texture = *static_cast<const VulkanTextureCache::Texture*>(texture_pointer);
  const VulkanTextureCache::TextureKey& key = texture.key();
  REXGPU_WARN(
      "Shadow lease: a load hit in frame {}: a texture at {:08X} (+{} bytes), format {}, {}x{}x{}, "
      "dimension {}, pitch {}, mips {}, {}{}",
      command_processor_.GetCurrentFrame(), key.base_page << 12, texture.GetGuestBaseSize(),
      uint32_t(key.format), key.GetWidth(), key.GetHeight(), key.GetDepthOrArraySize(),
      uint32_t(key.dimension), uint32_t(key.pitch), uint32_t(key.mip_max_level),
      key.tiled ? "tiled" : "linear", key.scaled_resolve ? ", scaled" : "");
}

void Fh1ShadowLease::FrameEnd() {
  // The compares that are done.
  if (stats_mapped_) {
    const uint64_t completed = command_processor_.GetCompletedSubmission();
    bool any = false;
    for (const Slot& s : slots_)
      any |= s.busy && s.submission <= completed;
    if (any) {
      const ui::vulkan::VulkanDevice* device = command_processor_.GetVulkanDevice();
      VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
      range.memory = stats_.memory;
      range.size = VK_WHOLE_SIZE;
      device->functions().vkInvalidateMappedMemoryRanges(device->device(), 1, &range);
      for (uint32_t i = 0; i < kSlots; ++i) {
        Slot& s = slots_[i];
        if (!s.busy || s.submission > completed)
          continue;
        uint32_t* st = stats_mapped_ + i * kSlotWords;
        const uint64_t groups = uint64_t((s.width + 7) / 8) * ((s.height + 7) / 8);
        if (st[1] != groups) {
          ++incomplete_;
          CompareIncomplete();
          REXGPU_WARN(
              "Shadow lease (verify): FAILED: a compare of {:08X} ran {} of its {} groups (its "
              "results were not all seen)",
              bases()[size_t(s.range)], st[1], groups);
        }
        Compared(s.range, uint64_t(s.width) * s.height, st[0]);
        if (st[0] && mismatch_lines_ < 20) {
          ++mismatch_lines_;
          std::string samples;
          for (uint32_t k = 0; k < std::min<uint32_t>(st[0], 4); ++k) {
            const uint32_t* q = st + 4 + 3 * k;
            samples += fmt::format(" texel ({}, {}) lease {:08X} stock {:08X}",
                                   s.x + (q[0] & 0xFFFF), s.y + (q[0] >> 16), q[1], q[2]);
          }
          REXGPU_WARN("Shadow lease (verify): {:08X}: {} of {} texels differ in frame {}:{}",
                      bases()[size_t(s.range)], st[0], uint64_t(s.width) * s.height,
                      command_processor_.GetCurrentFrame(), samples);
        }
        std::memset(st, 0, kSlotWords * sizeof(uint32_t));
        s.busy = false;
      }
      device->functions().vkFlushMappedMemoryRanges(device->device(), 1, &range);
    }
  }
  set_frame(command_processor_.GetCurrentFrame());
  // A range retired by a hit: from its next resolve on it is kept (the copy runs again).
  for (size_t i = 0; i < ranges().size(); ++i) {
    const Range& r = ranges()[i];
    if (r.retired && !retired_logged_[i]) {
      retired_logged_[i] = true;
      REXGPU_WARN(
          "Shadow lease: {:08X} is no longer leased: a tripwire hit in frame {} ({} so far); it "
          "is kept from its next resolve on (the copy to guest memory runs again), for the rest "
          "of the session",
          r.base, r.retired_frame, r.hits);
    }
  }
  // A tripwire hit is always logged when it happens: it makes a `lease` run invalid (and there
  // are few: the first hit retires its range, and a retired range's accesses are not counted).
  // A reload of a lease's texture that is no hit gets its own line, the first 10 (the map screen
  // makes one a visit), unless the write-back after a CPU write (which has its line) explains it.
  const bool hits = tripwire() != logged_tripwire_;
  const bool reloads =
      guest_reloads() != logged_reloads_ && holder_write_backs() == logged_write_backs_;
  if (hits || (reloads && reload_lines_ < 10)) {
    if (hits) {
      REXGPU_WARN(
          "Shadow lease: TRIPWIRE in frame {}: {} hits (loads {}, resolves {}, memory exports {}, "
          "fetches {}, mirrors {}, stale reloads {}, failed write-backs {}), {} reloads after a "
          "lease so far",
          command_processor_.GetCurrentFrame(), tripwire(), trip_loads(), trip_resolves(),
          trip_memexports(), trip_fetches(), trip_mirrors(), stale_reloads(), failed_write_backs(),
          guest_reloads());
    } else {
      ++reload_lines_;
      REXGPU_WARN(
          "Shadow lease: a leased texture loaded again in frame {} (no hit): {} reloads after a "
          "lease so far, {} from stale memory",
          command_processor_.GetCurrentFrame(), guest_reloads(), stale_reloads());
    }
  }
  logged_tripwire_ = tripwire();
  logged_reloads_ = guest_reloads();
  logged_write_backs_ = holder_write_backs();
  if (State::FrameEnd()) {
    // The counts so far with each switch, so a run's last period is counted too.
    REXGPU_WARN("FORZA_TEST_SHADOW_LEASE_ALTERNATE={}: {} from frame {}; {}", alternate(),
                effective_mode() == Mode::kOff ? "stock" : sl::ModeName(mode()),
                command_processor_.GetCurrentFrame() + 1, TotalLine());
  }
  // FORZA_TEST_SHADOW_LEASE_EVICT and _EVICT_IDLE: an eviction pass of the texture caches as
  // under their hard memory limit (every texture the GPU is done with goes, as a real eviction
  // under memory pressure would), every n frames or once the listed ranges have had no resolve for
  // n frames (a menu: the moment a real eviction is most likely).
  const char* evict_why = nullptr;
  if (evict_ && frames() % evict_ == 0)
    evict_why = "EVICT";
  if (evict_idle_ && !idle_evicted_ && frames() - last_range_resolve_ >= evict_idle_) {
    idle_evicted_ = true;
    evict_why = "EVICT_IDLE";
  }
  if (!evict_on_.empty() && !evict_on_left_) {
    std::error_code error;
    if (std::filesystem::remove(evict_on_, error)) {
      evict_on_left_ = evict_on_frames_;
      REXGPU_WARN(
          "FORZA_TEST_SHADOW_LEASE_EVICT_ON: an eviction pass at the end of each of the next {} "
          "frames, from frame {}",
          evict_on_frames_, command_processor_.GetCurrentFrame() + 1);
    }
  }
  if (evict_at_ && !evict_on_left_ && first_lease_frame_ &&
      command_processor_.GetCurrentFrame() + 1 >= first_lease_frame_ + evict_at_) {
    REXGPU_WARN(
        "FORZA_TEST_SHADOW_LEASE_EVICT_AT={}: an eviction pass at the end of each of the next {} "
        "frames, from frame {} (the first lease was in frame {})",
        evict_at_, evict_on_frames_, command_processor_.GetCurrentFrame() + 1, first_lease_frame_);
    evict_on_left_ = evict_on_frames_;
    evict_at_ = 0;
  }
  if (evict_why) {
    REXGPU_WARN(
        "FORZA_TEST_SHADOW_LEASE_{}: an eviction pass in frame {} ({} frames since a "
        "listed range's last resolve)",
        evict_why, command_processor_.GetCurrentFrame(), frames() - last_range_resolve_);
    command_processor_.Fh1EvictionPassForTest();
  }
  // With _ALTERNATE, only in the mode's periods (a stock period then shows the same output size
  // as the lease period before it, for the pictures).
  // The answer to the last request (what the graphics screen would show), once.
  if (!apply_waiting_.empty()) {
    const std::string answer = rex::cvar::GetFlagByName("fh1_graphics_result");
    if (answer.rfind(apply_waiting_ + "|", 0) == 0) {
      REXGPU_WARN("FORZA_TEST_SHADOW_LEASE_APPLY_IDLE: the change's result in frame {}: {}",
                  command_processor_.GetCurrentFrame(), answer.substr(apply_waiting_.size() + 1));
      apply_waiting_.clear();
    }
  }
  if (apply_idle_ && !idle_applied_ && effective_mode() != Mode::kOff &&
      frames() - last_range_resolve_ >= apply_idle_) {
    idle_applied_ = true;
    const bool big = REXCVAR_GET(fh1_output_width) != 2560;
    apply_request_ =
        fmt::format("{} {} {} {} {}", 9000 + ++apply_count_, big ? 2560 : 1920, big ? 1440 : 1080,
                    REXCVAR_GET(fh1_native_scene_scale), REXCVAR_GET(fh1_upscaler));
    REXGPU_WARN("FORZA_TEST_SHADOW_LEASE_APPLY_IDLE: a live graphics change in frame {}: {}",
                command_processor_.GetCurrentFrame(), apply_request_);
    apply_waiting_ = apply_request_;
  }
  if (eviction_keeps() && !kept_logged_) {
    kept_logged_ = true;
    REXGPU_WARN(
        "Shadow lease: a leased texture was kept from an eviction in frame {} (its memory "
        "is stale)",
        command_processor_.GetCurrentFrame());
  }
  // Every 30 s the counts since the start (the game ends with a hard exit when its window
  // closes, so a line at shutdown is not always written).
  const int64_t now = NowMs();
  if (now - line_ms_ >= 30000) {
    REXGPU_WARN("{} (frame {})", TotalLine(), command_processor_.GetCurrentFrame());
    line_ms_ = now;
  }
}

// Called from the device-lost report (only where its reporter is registered: breadcrumbs or the
// fault extension), on the thread that reports the loss, right before the game stops: the leases
// are dropped, but in practice this is the run's last line.
void Fh1ShadowLease::DeviceLost() {
  DropAll();
  REXGPU_WARN("Shadow lease: the device was lost, the leases are dropped; {}", TotalLine());
}

// --- the render target cache's hooks -------------------------------------------------------

bool VulkanRenderTargetCache::Fh1ShadowLeaseBefore(const draw_util::ResolveInfo& resolve_info,
                                                   bool copy_moved, bool draw_resolution_scaled,
                                                   VulkanSharedMemory& shared_memory,
                                                   VulkanTextureCache& texture_cache,
                                                   uint32_t& written_address_out,
                                                   uint32_t& written_length_out) {
  return static_cast<Fh1ShadowLease*>(sl::active)
      ->Before(*this, resolve_info, copy_moved, draw_resolution_scaled, shared_memory,
               texture_cache, written_address_out, written_length_out);
}

void VulkanRenderTargetCache::Fh1ShadowLeaseCaptureBegin(VulkanTextureCache& texture_cache) {
  if (static_cast<Fh1ShadowLease*>(sl::active)->plan_.capture) {
    texture_cache.Fh1BeginLeaseCapture();
  }
}

void VulkanRenderTargetCache::Fh1ShadowLeaseAfter(VulkanTextureCache& texture_cache,
                                                  const draw_util::ResolveInfo& copy_info) {
  static_cast<Fh1ShadowLease*>(sl::active)->After(*this, texture_cache, copy_info);
}

bool VulkanRenderTargetCache::Fh1ShadowLeaseWriteBack(const memory::Memory& memory,
                                                      VulkanSharedMemory& shared_memory,
                                                      VulkanTextureCache& texture_cache) {
  const int range = fh1_lease_taken_;
  if (range < 0)
    return false;
  fh1_lease_taken_ = -1;
  fh1_lease_bypass_ = range;
  uint32_t address = 0, length = 0;
  const bool written =
      Resolve(memory, shared_memory, texture_cache, address, length) && length != 0;
  fh1_lease_bypass_ = -1;
  static_cast<Fh1ShadowLease*>(sl::active)->WrittenBack(range, written);
  return written;
}

bool Fh1ShadowLease::Before(VulkanRenderTargetCache& rtc,
                            const draw_util::ResolveInfo& resolve_info, bool copy_moved,
                            bool draw_resolution_scaled, VulkanSharedMemory& shared_memory,
                            VulkanTextureCache& texture_cache, uint32_t& written_address_out,
                            uint32_t& written_length_out) {
  Fh1ShadowLease& lease = *this;
  Plan& plan = plan_;
  plan = {};
  rtc.fh1_lease_taken_ = -1;
  shared_memory_ = &shared_memory;
  if (rtc.fh1_lease_bypass_ >= 0) {
    // Fh1ShadowLeaseWriteBack's stock resolve: guest memory is written again.
    plan.range = rtc.fh1_lease_bypass_;
    plan.stock = true;
    return false;
  }
  sl::Mode mode = effective_mode();
  const uint32_t dest_base = rtc.register_file()[XE_GPU_REG_RB_COPY_DEST_BASE];
  const int range = sl::RangeOf(dest_base, lease.bases());
  if (range < 0)
    return false;
  set_frame(command_processor_.GetCurrentFrame());
  // FORZA_TEST_SHADOW_LEASE_EVICT_ON_SKIP=1 (test only): while the passes of _EVICT_ON last, the
  // listed ranges' resolves (without a clear) are dropped, in every mode: frames where the game
  // does not draw the shadow map again, as in a menu, followed by its sampling.
  if (evict_on_skip_ && evict_on_left_ && !resolve_info.rb_copy_control.depth_clear_enable &&
      !resolve_info.rb_copy_control.color_clear_enable) {
    ++skipped_resolves_;
    plan = {};
    written_address_out = 0;
    written_length_out = 0;
    return true;
  }
  last_range_resolve_ = frames();  // FORZA_TEST_SHADOW_LEASE_EVICT_IDLE and _APPLY_IDLE
  idle_evicted_ = false;
  idle_applied_ = false;
  // A range with a tripwire hit is no longer leased: kept (exact for any reader).
  if (mode == sl::Mode::kLease && !Leasable(range))
    mode = sl::Mode::kKeep;
  plan.range = range;
  plan.mode = mode;
  plan.stock = true;
  // The stock periods of FORZA_TEST_SHADOW_LEASE_ALTERNATE: a stock resolve of the range (its
  // memory written again), not a refusal.
  if (mode == sl::Mode::kOff)
    return false;
  sl::ResolveFacts& f = plan.facts;
  f.copies_depth = resolve_info.IsCopyingDepth();
  f.clears = resolve_info.rb_copy_control.depth_clear_enable ||
             resolve_info.rb_copy_control.color_clear_enable;
  f.depth_format = uint32_t(resolve_info.depth_edram_info.format);
  f.msaa_samples = uint32_t(resolve_info.depth_edram_info.msaa_samples);
  const auto dest_info = rtc.register_file().Get<reg::RB_COPY_DEST_INFO>();
  f.dest_array = dest_info.copy_dest_array;
  f.dest_endian = uint32_t(dest_info.copy_dest_endian);
  const auto dest_pitch = rtc.register_file().Get<reg::RB_COPY_DEST_PITCH>();
  f.dest_pitch = dest_pitch.copy_dest_pitch;
  f.dest_height = dest_pitch.copy_dest_height;
  f.dest_base = dest_base;
  f.copy_length = resolve_info.copy_dest_extent_length;
  // The rectangle: GetResolveInfo folds its origin's whole tiles into the EDRAM base and keeps the
  // rest as the offset within the tile (1x: a pixel is a sample).
  const uint32_t pitch_tiles = resolve_info.depth_edram_info.pitch_tiles;
  const uint32_t offset_tiles =
      (resolve_info.depth_edram_info.base_tiles - resolve_info.depth_original_base) &
      (xenos::kEdramTileCount - 1);
  if (pitch_tiles) {
    f.x = offset_tiles % pitch_tiles * xenos::kEdramTileWidthSamples +
          (uint32_t(resolve_info.coordinate_info.edram_offset_x_div_8) << 3);
    f.y = offset_tiles / pitch_tiles * xenos::kEdramTileHeightSamples +
          (uint32_t(resolve_info.coordinate_info.edram_offset_y_div_8) << 3);
  }
  f.width = uint32_t(resolve_info.coordinate_info.width_div_8) << 3;
  f.height = resolve_info.height_div_8 << 3;
  f.scaled = draw_resolution_scaled;
  f.fractional = copy_moved || rtc.fh1_last_draw_fractional_;
  f.scene_surface = rtc.fh1_scene_surface_ != nullptr;
  f.texture_packs = texture_cache.Fh1TexturePacksMayReplace();
  f.vr_second_eye = shared_memory.fh1_keep_uploaded();
  f.resolve_into_textures = texture_cache.resolves_into_textures();
  // Every resolve copied back for the CPU (readback fast or full), or the wait range over it
  // (which makes its copy a full one): the lease would only add work.
  const uint64_t wait = REXCVAR_GET(readback_resolve_wait_range);
  f.readback_every_resolve =
      lease.readback_fast_ ||
      sl::Overlaps(resolve_info.copy_dest_extent_start, resolve_info.copy_dest_extent_length,
                   uint32_t(wait >> 32), uint32_t(wait));
  sl::Refusal refusal = sl::JudgeResolve(f);
  // The copy's own placement of the rectangle in the destination must be the one read above.
  if (refusal == sl::Refusal::kCount) {
    const uint32_t mask_x = (1u << xenos::GetTextureTiledXBaseGranularityLog2(false, 2)) - 1;
    const uint32_t mask_y = (1u << xenos::GetTextureTiledYBaseGranularityLog2(false, 2)) - 1;
    const uint32_t expected_base =
        dest_base + uint32_t(texture_util::GetTiledOffset2D(
                        int32_t(f.x & ~mask_x), int32_t(f.y & ~mask_y), f.dest_pitch, 2));
    if (pitch_tiles == 0 || resolve_info.copy_dest_base != expected_base ||
        (uint32_t(resolve_info.copy_dest_coordinate_info.offset_x_div_8) << 3) != (f.x & mask_x) ||
        (uint32_t(resolve_info.copy_dest_coordinate_info.offset_y_div_8) << 3) != (f.y & mask_y)) {
      refusal = sl::Refusal::kRectangle;
    }
  }
  if (refusal == sl::Refusal::kCount &&
      rtc.GetPath() != VulkanRenderTargetCache::Path::kHostRenderTargets) {
    refusal = sl::Refusal::kOwner;
  }
  if (refusal == sl::Refusal::kCount) {
    // One host render target owns all of the rectangle's tiles: the one the dump would read.
    uint32_t dump_base, dump_row_length_used, dump_rows, dump_pitch;
    resolve_info.GetCopyEdramTileSpan(dump_base, dump_row_length_used, dump_rows, dump_pitch);
    rtc.GetResolveCopyRectanglesToDump(dump_base, dump_row_length_used, dump_rows, dump_pitch,
                                       rtc.dump_rectangles_);
    sl::OwnerFacts o;
    if (rtc.dump_rectangles_.size() == 1) {
      const VulkanRenderTargetCache::ResolveCopyDumpRectangle& r = rtc.dump_rectangles_[0];
      o.single = r.render_target && r.row_first == 0 && r.rows == dump_rows &&
                 r.row_first_start == 0 && r.row_last_end == dump_row_length_used;
      if (r.render_target) {
        const VulkanRenderTargetCache::RenderTargetKey key = r.render_target->key();
        o.is_depth = key.is_depth;
        o.msaa_samples = uint32_t(key.msaa_samples);
        o.depth_format = key.is_depth ? uint32_t(key.GetDepthFormat()) : 0xFFu;
        o.base_tiles = key.base_tiles;
        o.pitch_tiles = key.pitch_tiles_at_32bpp;
        o.width = key.pitch_tiles_at_32bpp * xenos::kEdramTileWidthSamples;
        o.height = rtc.GetRenderTargetHeight(key.pitch_tiles_at_32bpp, key.msaa_samples);
        plan.render_target = r.render_target;
      }
    }
    o.surface_base_tiles = resolve_info.depth_original_base;
    o.surface_pitch_tiles = pitch_tiles;
    if (!sl::OwnerOrigin(o, f, &plan.source_x, &plan.source_y)) {
      refusal = sl::Refusal::kOwner;
    }
  }
  if (refusal != sl::Refusal::kCount) {
    lease.Refuse(range, refusal);
    return false;
  }
  plan.stock = false;
  if (mode != sl::Mode::kLease) {
    plan.capture = mode == sl::Mode::kKeep;
    return false;  // the stock resolve, then Fh1ShadowLeaseAfter
  }

  // `lease`: the destination marked resolved as the copy would, and the textures it made out of
  // date captured; the lease only when every one of them is a texture it can write.
  const uint32_t start = resolve_info.copy_dest_extent_start;
  const uint32_t length = resolve_info.copy_dest_extent_length;
  if (!shared_memory.RequestRange(start, length)) {
    plan.stock = true;
    return false;
  }
  std::vector<VulkanTextureCache::Texture*> captured;
  texture_cache.Fh1BeginLeaseCapture();
  texture_cache.MarkRangeAsResolved(start, length);
  texture_cache.Fh1EndLeaseCapture(captured);
  std::vector<VulkanTextureCache::Texture*> leasable;
  bool other = false;
  for (VulkanTextureCache::Texture* texture : captured) {
    if (sl::TextureTakesLease(Fh1ShadowLease::Facts(texture_cache, *texture), f)) {
      leasable.push_back(texture);
    } else {
      other = true;
    }
  }
  // One texture per range holds a lease (and is kept from eviction, copied at a cache
  // teardown): when more than one would take it (another height over the same memory, say), the
  // stock resolve, so no second texture is left to load the stale memory.
  const sl::Refusal why = leasable.empty()     ? sl::Refusal::kNoTexture
                          : other              ? sl::Refusal::kOtherTexture
                          : leasable.size() > 1 ? sl::Refusal::kManyTextures
                                               : sl::Refusal::kCount;
  if (why != sl::Refusal::kCount) {
    lease.Refuse(range, why);
    plan.stock = true;
    return false;  // the stock copy marks the range again: nothing more to invalidate
  }
  for (VulkanTextureCache::Texture* texture : leasable) {
    if (!texture_cache.Fh1MakeUpToDate(*texture)) {
      lease.Refuse(range, sl::Refusal::kNoTexture);
      plan.stock = true;
      return false;  // the stock copy makes the ones made up to date out of date again
    }
  }
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  Fh1GpuZoneScope gpu_zone(commands, Fh1GpuProfile::kLease);
  if (!lease.WriteTextures(rtc, texture_cache, leasable)) {
    lease.Refuse(range, sl::Refusal::kGpu);
    plan.stock = true;
    return false;
  }
  if (lease.poison())
    lease.Poison(shared_memory, start, length);
  // Whole: the lease wrote all of the texture's base level, from its first byte.
  VulkanTextureCache::Texture& holder = *leasable.front();
  const bool whole = f.x == 0 && f.y == 0 && f.width == holder.key().GetWidth() &&
                     f.height == holder.key().GetHeight() &&
                     start == (holder.key().base_page << 12) &&
                     uint64_t(length) == holder.GetGuestBaseSize();
  lease.Leased(range, &holder, start, length, true, whole);
  lease.LogFirstLease(range, rtc, last_write_);
  // FORZA_TEST_SHADOW_LEASE_TRIP (test only): the texture just written made out of date again, as
  // a CPU write into the range would, so the mask loads it from the memory the lease left: a
  // stale reload, a tripwire hit, and the range retired.
  if (trip_frame_ && !trip_done_ && command_processor_.GetCurrentFrame() >= trip_frame_) {
    trip_done_ = true;
    REXGPU_WARN(
        "FORZA_TEST_SHADOW_LEASE_TRIP: {:08X}'s texture made out of date after its lease in "
        "frame {}",
        bases()[size_t(range)], command_processor_.GetCurrentFrame());
    texture_cache.MarkRangeAsResolved(start, length);
  }
  CpuWriteForTest(shared_memory, start, length);  // FORZA_TEST_SHADOW_LEASE_CPU_WRITE
  written_address_out = start;
  written_length_out = length;
  rtc.fh1_lease_taken_ = range;
  rtc.fh1_lease_taken_address_ = start;
  return true;
}

void Fh1ShadowLease::After(VulkanRenderTargetCache& rtc, VulkanTextureCache& texture_cache,
                           const draw_util::ResolveInfo& copy_info) {
  Fh1ShadowLease& lease = *this;
  Plan& plan = plan_;
  const uint32_t start = copy_info.copy_dest_extent_start;
  const uint32_t length = copy_info.copy_dest_extent_length;
  std::vector<VulkanTextureCache::Texture*> captured;
  if (plan.capture)
    texture_cache.Fh1EndLeaseCapture(captured);
  if (plan.range < 0) {
    lease.OtherResolve(start, length);
    return;
  }
  lease.StockWrote(plan.range, start, length);  // and any copy it saved is older than this
  if (plan.stock) {
    // verify: the texture now loads from this stock write, not from the last lease.
    if (lease.pending_[size_t(plan.range)].valid) {
      lease.pending_[size_t(plan.range)].valid = false;
      lease.CompareSkipped();
    }
    if (shared_memory_)
      CpuWriteForTest(*shared_memory_, start, length);  // FORZA_TEST_SHADOW_LEASE_CPU_WRITE
    return;
  }
  DeferredCommandBuffer& commands = command_processor_.deferred_command_buffer();
  Fh1GpuZoneScope gpu_zone(commands, Fh1GpuProfile::kLease);
  if (plan.mode == sl::Mode::kVerify) {
    auto& r = lease.ranges()[size_t(plan.range)];
    uint32_t bias = 0;
    bool write = true;
    if (lease.perturb() == sl::Perturb::kDepthPlus2) {
      bias = 2;
      lease.Perturbed(plan.range);
    } else if (lease.perturb() == sl::Perturb::kStale && (r.leases & 1) &&
               (verify_storage_ ? images_[size_t(plan.range)].image != VK_NULL_HANDLE
                                : lease.buffers_[size_t(plan.range)].size >=
                                      VkDeviceSize(plan.facts.width) * plan.facts.height * 4)) {
      write = false;  // the compare sees the previous lease's texels
      lease.Perturbed(plan.range);
    }
    if (write &&
        !(verify_storage_ ? WriteScratchStorage(rtc, bias) : lease.WriteLease(rtc, bias))) {
      lease.Refuse(plan.range, sl::Refusal::kGpu);
      // The texture loads from this resolve's stock write, not from an older lease.
      if (lease.pending_[size_t(plan.range)].valid) {
        lease.pending_[size_t(plan.range)].valid = false;
        lease.CompareSkipped();
      }
      return;
    }
    if (write)
      Wrote(plan.range, verify_storage_);
    ++r.leases;
    // A lease not compared yet (two resolves of a range before its texture's load: the atlas's
    // quadrants) is counted as a compare not made; the later one is compared.
    if (lease.pending_[size_t(plan.range)].valid)
      lease.CompareSkipped();
    lease.pending_[size_t(plan.range)] = {true, plan.facts};
    lease.LogFirstLease(plan.range, rtc, verify_storage_ ? "storage" : "copy");
    return;
  }
  // keep: the textures the copy made out of date that the lease can write.
  std::vector<VulkanTextureCache::Texture*> leasable;
  for (VulkanTextureCache::Texture* texture : captured) {
    if (sl::TextureTakesLease(Fh1ShadowLease::Facts(texture_cache, *texture), plan.facts) &&
        texture_cache.Fh1MakeUpToDate(*texture)) {
      leasable.push_back(texture);
    }
  }
  if (leasable.empty()) {
    lease.Refuse(plan.range, sl::Refusal::kNoTexture);
    return;
  }
  if (!lease.WriteTextures(rtc, texture_cache, leasable)) {
    // Up to date without the lease's texels: out of date again, loaded as usual.
    texture_cache.MarkRangeAsResolved(start, length);
    lease.Refuse(plan.range, sl::Refusal::kGpu);
    return;
  }
  lease.Leased(plan.range, leasable.front(), start, length, false);
  lease.LogFirstLease(plan.range, rtc, last_write_);
}

}  // namespace rex::graphics::vulkan
