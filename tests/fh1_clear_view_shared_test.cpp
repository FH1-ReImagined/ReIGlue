// FH1 (1510, #1221): the shared parts of the clear view on its 1x owner, without a GPU:
// - fh1_clear_view::PositionFromFetch, the walk that takes only a pass-through position, on
//   microcode built here in the layout of rex/graphics/format/ucode.h (checked against the
//   disassembler) and on variants that must be refused;
// - DrawExtentEstimator::Fh1VertexPositions, the CPU's run of that shader: auto and 32-bit DMA
//   indices, a reset index, a killed vertex;
// - FieldsFromRegisters (the polymode bits, the depth format and the rest) and ReachOffsets;
// - RenderTargetCache: Fh1OwnsAnyOf and its wrap past tile 2048, Update's choice of the 1x key for
// a
//   requested clear view (taken over a 1x owner; not over a 4x owner, not without a 1x owner, not
//   without the request) and the request in the update-reuse inputs.
// Not covered here (they need a Vulkan device): the Vulkan Update reuse keeping the answer, the
// pipeline lookahead's hold of it, the doubled viewport and scissor and the render pass; the
// viewport and the exactness are scripts/check_clear_view_on_owner.py's.
// Its own process: Memory maps 4.5 GB.
#include <rex/graphics/fh1_clear_view.h>
#include <rex/graphics/fh1_clear_view_shader.h>
#include <rex/graphics/pipeline/render_target/cache.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw_extent_estimator.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/string/buffer.h>
#include <rex/system/xmemory.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace rex::graphics;
namespace cv = rex::graphics::fh1_clear_view;
using rex::memory::Memory;

namespace {

int failures = 0;
const char* current_case = "";
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      std::fprintf(stderr, "%s:%d: %s: check failed: %s\n", __FILE__, __LINE__, current_case, #x); \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)
#define REQUIRE(x)                                                                             \
  do {                                                                                         \
    if (!(x)) {                                                                                \
      std::fprintf(stderr, "%s:%d: %s: required: %s\n", __FILE__, __LINE__, current_case, #x); \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

// --- microcode in ucode.h's layout
// ----------------------------------------------------------------

// A control flow exec (48 bits): address 0-11, count 12-14, sequence 16-27; opcode in bits 44-47.
uint64_t Exec(uint32_t opcode, uint32_t address, uint32_t count, uint32_t sequence) {
  uint64_t low = address | (count << 12) | (sequence << 16);
  uint64_t high = uint64_t(opcode) << 12;
  return low | (high << 32);
}
void PackCf(uint64_t a, uint64_t b, uint32_t* out) {
  out[0] = uint32_t(a);
  out[1] = uint32_t((a >> 32) & 0xFFFF) | (uint32_t(b) << 16);
  out[2] = uint32_t(b >> 16);
}

struct VFetch {
  uint32_t src = 0, dst = 1, fetch_constant = 0, stride = 4;  // fetch constant 0: "vf95"
  uint32_t dst_swizzle = 0 | (1 << 3) | (2 << 6) | (5 << 9);  // xyz1
  uint32_t format = uint32_t(xenos::VertexFormat::k_32_32_32_FLOAT);
  int32_t exp_adjust = 0;
  bool predicated = false;
  uint32_t opcode = 0;  // 0 vfetch, 1 tfetch
  void Encode(uint32_t* out) const {
    out[0] = opcode | (src << 5) | (dst << 12) | (1u << 19) | ((fetch_constant / 3) << 20) |
             ((fetch_constant % 3) << 25);
    // Signed, NumFormat=integer, as FH1's clear shader's fetch (meaningless for 32-bit floats).
    out[1] = dst_swizzle | (1u << 12) | (1u << 13) | (format << 16) |
             ((uint32_t(exp_adjust) & 0x3F) << 24) | (uint32_t(predicated) << 31);
    out[2] = stride;
  }
};

constexpr uint32_t kPositionExport = 62, kPointSizeKillExport = 63;
constexpr uint32_t kMax = 2, kAdd = 0, kRetainPrev = 50, kScalarAdds = 0;
constexpr uint32_t kRelative = 0x40;  // an ALU temporary source's aL-relative flag

struct Alu {
  uint32_t vector_opcode = kMax;
  uint32_t dest = kPositionExport;
  bool export_data = true;
  uint32_t write_mask = 0xF;
  uint32_t src1 = 1, src2 = 1;
  bool src1_negate = false;
  bool clamp = false;
  bool predicated = false;
  uint32_t scalar_opcode = kRetainPrev, scalar_write_mask = 0, scalar_dest = 0;
  void Encode(uint32_t* out) const {
    out[0] = dest | (scalar_dest << 8) | (uint32_t(export_data) << 15) | (write_mask << 16) |
             (scalar_write_mask << 20) | (uint32_t(clamp) << 24) | (scalar_opcode << 26);
    out[1] = (uint32_t(src1_negate) << 26) | (uint32_t(predicated) << 28);
    out[2] =
        (src2 << 8) | (src1 << 16) | (vector_opcode << 24) | (1u << 29) | (1u << 30) | (1u << 31);
  }
};

// exec: vfetch; exece: the ALU instructions (one or two).
std::vector<uint32_t> Microcode(const VFetch& fetch, const std::vector<Alu>& alus,
                                uint32_t first_cf_opcode = 1 /* exec */) {
  std::vector<uint32_t> ucode(3 * (2 + alus.size()), 0);
  PackCf(Exec(first_cf_opcode, 1, 1, 0b01), Exec(2 /* exece */, 2, uint32_t(alus.size()), 0),
         ucode.data());
  fetch.Encode(&ucode[3]);
  for (size_t i = 0; i < alus.size(); ++i) {
    alus[i].Encode(&ucode[6 + 3 * i]);
  }
  return ucode;
}

// Two fetches, each in an exec of its own: vfetch r1, r0.x; max rN, r1, r1; vfetch r2, r0.x;
// max oPos, r2, r2 (N = 0 rewrites the index the second fetch reads).
std::vector<uint32_t> TwoFetches(uint32_t moved_to) {
  std::vector<uint32_t> ucode(3 * 6, 0);
  PackCf(Exec(1, 2, 1, 0b01), Exec(1, 3, 1, 0), ucode.data());
  PackCf(Exec(1, 4, 1, 0b01), Exec(2 /* exece */, 5, 1, 0), &ucode[3]);
  VFetch first;
  first.Encode(&ucode[6]);
  Alu move;
  move.export_data = false;
  move.dest = moved_to;
  move.Encode(&ucode[9]);
  VFetch second;
  second.dst = 2;
  second.Encode(&ucode[12]);
  Alu position;
  position.src1 = position.src2 = 2;
  position.Encode(&ucode[15]);
  return ucode;
}

std::unique_ptr<Shader> MakeShader(const std::vector<uint32_t>& ucode, uint64_t hash) {
  auto shader = std::make_unique<Shader>(xenos::ShaderType::kVertex, hash, ucode.data(),
                                         ucode.size(), std::endian::native);
  rex::string::StringBuffer buffer;
  shader->AnalyzeUcode(buffer);
  return shader;
}

void PassThrough() {
  current_case = "pass-through";
  auto shader = MakeShader(Microcode(VFetch(), {Alu()}), 1);
  const std::string& text = shader->ucode_disassembly();
  // The microcode built here is what the comments say (FH1's clear shader's two instructions).
  CHECK(text.find("vfetch_full r1.xyz1, r0.x, vf95") != std::string::npos);
  CHECK(text.find("FMT_32_32_32_FLOAT") != std::string::npos);
  CHECK(text.find("max oPos, r1, r1") != std::string::npos);
  if (failures) {
    std::fprintf(stderr, "%s\n", text.c_str());
  }
  CHECK(cv::PositionFromFetch(*shader));

  struct Variant {
    const char* name;
    VFetch fetch;
    std::vector<Alu> alus;
    uint32_t first_cf = 1;
  };
  std::vector<Variant> refused;
  {
    Variant v{"add instead of max", VFetch(), {Alu()}};
    v.alus[0].vector_opcode = kAdd;
    refused.push_back(v);
  }
  {
    Variant v{"max of two registers", VFetch(), {Alu()}};
    v.alus[0].src2 = 2;
    refused.push_back(v);
  }
  {
    Variant v{"negated operand", VFetch(), {Alu()}};
    v.alus[0].src1_negate = true;
    refused.push_back(v);
  }
  {
    Variant v{"saturated", VFetch(), {Alu()}};
    v.alus[0].clamp = true;
    refused.push_back(v);
  }
  {
    Variant v{"predicated", VFetch(), {Alu()}};
    v.alus[0].predicated = true;
    refused.push_back(v);
  }
  {
    Variant v{"16-bit float fetch", VFetch(), {Alu()}};
    v.fetch.format = uint32_t(xenos::VertexFormat::k_16_16_16_16_FLOAT);
    refused.push_back(v);
  }
  {
    Variant v{"exponent adjusted fetch", VFetch(), {Alu()}};
    v.fetch.exp_adjust = 1;
    refused.push_back(v);
  }
  {
    Variant v{"position from a register never fetched", VFetch(), {Alu()}};
    v.fetch.dst = 2;
    refused.push_back(v);
  }
  {
    Variant v{"computed register moved to the position", VFetch(), {Alu(), Alu()}};
    v.alus[0].vector_opcode = kAdd;  // add r1, r1, r1
    v.alus[0].export_data = false;
    v.alus[0].dest = 1;
    refused.push_back(v);
  }
  {
    Variant v{"conditional exec", VFetch(), {Alu()}, 3 /* cexec */};
    refused.push_back(v);
  }
  // The review's cases: a co-issued scalar write lands after the vector one (vfetch r1.xyz1;
  // max r2, r1, r1 with adds r2.z in the same instruction; max oPos, r2, r2).
  {
    Variant v{"co-issued scalar write over the moved register", VFetch(), {Alu(), Alu()}};
    v.alus[0].export_data = false;
    v.alus[0].dest = 2;
    v.alus[0].scalar_opcode = kScalarAdds;
    v.alus[0].scalar_dest = 2;
    v.alus[0].scalar_write_mask = 0b0100;
    v.alus[1].src1 = v.alus[1].src2 = 2;
    refused.push_back(v);
  }
  {
    Variant v{"position xyz only (oPos.xyz_)", VFetch(), {Alu()}};
    v.alus[0].write_mask = 0b0111;
    refused.push_back(v);
  }
  {
    // A good max oPos, r1, r1, then an instruction whose only write is a scalar one to oPos.z.
    Variant v{"scalar op writing the position", VFetch(), {Alu(), Alu()}};
    v.alus[1].src1 = v.alus[1].src2 = 0;
    v.alus[1].write_mask = 0;
    v.alus[1].scalar_opcode = kScalarAdds;
    v.alus[1].scalar_write_mask = 0b0100;
    refused.push_back(v);
  }
  {
    Variant v{"fetch indexed by another register", VFetch(), {Alu()}};
    v.fetch.src = 2;
    refused.push_back(v);
  }
  {
    Variant v{"predicated vertex fetch", VFetch(), {Alu()}};
    v.fetch.predicated = true;
    refused.push_back(v);
  }
  {
    Variant v{"texture fetch", VFetch(), {Alu()}};
    v.fetch.opcode = 1;
    refused.push_back(v);
  }
  {
    Variant v{"loop", VFetch(), {Alu()}, 7 /* loop_start */};
    refused.push_back(v);
  }
  {
    Variant v{"jump", VFetch(), {Alu()}, 11 /* cjmp */};
    refused.push_back(v);
  }
  {
    Variant v{"call", VFetch(), {Alu()}, 9 /* ccall */};
    refused.push_back(v);
  }
  {
    Variant v{"relative source", VFetch(), {Alu()}};
    v.alus[0].src1 = v.alus[0].src2 = 1 | kRelative;
    refused.push_back(v);
  }
  for (const Variant& v : refused) {
    current_case = v.name;
    auto variant = MakeShader(Microcode(v.fetch, v.alus, v.first_cf), 2);
    CHECK(!cv::PositionFromFetch(*variant));
  }
  // The second fetch's index r0.x was rewritten before it: refused; the same moved to r3: taken.
  current_case = "second fetch after r0 was written";
  {
    auto shader = MakeShader(TwoFetches(0), 8);
    const std::string& text = shader->ucode_disassembly();
    CHECK(text.find("max r0, r1, r1") != std::string::npos);
    CHECK(text.find("vfetch_full r2.xyz1, r0.x") != std::string::npos);
    CHECK(!cv::PositionFromFetch(*shader));
    if (failures) {
      std::fprintf(stderr, "%s\n", text.c_str());
    }
  }
  current_case = "second fetch, r0 untouched";
  CHECK(cv::PositionFromFetch(*MakeShader(TwoFetches(3), 9)));
  // A co-issued scalar write to another register leaves the moved one fetched.
  current_case = "co-issued scalar write elsewhere";
  {
    std::vector<Alu> alus{Alu(), Alu()};
    alus[0].export_data = false;
    alus[0].dest = 2;
    alus[0].scalar_opcode = kScalarAdds;
    alus[0].scalar_dest = 3;
    alus[0].scalar_write_mask = 0b0100;
    alus[1].src1 = alus[1].src2 = 2;
    auto shader = MakeShader(Microcode(VFetch(), alus), 7);
    CHECK(cv::PositionFromFetch(*shader));
  }
  // A second export of the fetched register elsewhere is still a pass-through position.
  current_case = "pass-through with oPts";
  Alu pts;
  pts.dest = kPointSizeKillExport;
  auto with_pts = MakeShader(Microcode(VFetch(), {Alu(), pts}), 3);
  CHECK(cv::PositionFromFetch(*with_pts));
}

// --- the CPU's run: Fh1VertexPositions
// -------------------------------------------------------------

Memory& TestMemory() {
  static Memory memory;
  static bool initialized = [] {
    rex::InitLogging();
    return memory.Initialize();
  }();
  REQUIRE(initialized);
  return memory;
}

constexpr uint32_t kVertexPhysical = 0x01000000, kIndexPhysical = 0x01010000;

void Commit(uint32_t physical) {
  auto& heap = *TestMemory().LookupHeap(0xE0000000);
  uint32_t address = 0xE0000000 + physical - 0x1000;
  REQUIRE(
      heap.AllocFixed(address, 0x10000, 0x1000,
                      rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                      rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite));
}

void SetVertices(RegisterFile& regs, const std::vector<std::array<float, 3>>& vertices) {
  float* data = TestMemory().TranslatePhysical<float*>(kVertexPhysical);
  for (size_t i = 0; i < vertices.size(); ++i) {
    std::memcpy(data + 4 * i, vertices[i].data(), sizeof(vertices[i]));
    data[4 * i + 3] = 0.0f;
  }
  xenos::xe_gpu_vertex_fetch_t fetch = {};
  fetch.type = xenos::FetchConstantType::kVertex;
  fetch.address = kVertexPhysical >> 2;
  fetch.endian = xenos::Endian::kNone;
  fetch.size = uint32_t(4 * vertices.size());
  std::memcpy(&regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], &fetch, sizeof(fetch));
}

void Draw(RegisterFile& regs, uint32_t count, bool dma) {
  reg::VGT_DRAW_INITIATOR draw = {};
  draw.prim_type = xenos::PrimitiveType::kRectangleList;
  draw.source_select = dma ? xenos::SourceSelect::kDMA : xenos::SourceSelect::kAutoIndex;
  draw.index_size = xenos::IndexFormat::kInt32;
  draw.num_indices = count;
  regs.values[XE_GPU_REG_VGT_DRAW_INITIATOR] = draw.value;
  reg::VGT_DMA_SIZE size = {};
  size.num_words = count;
  size.swap_mode = xenos::Endian::kNone;
  regs.values[XE_GPU_REG_VGT_DMA_SIZE] = size.value;
  regs.values[XE_GPU_REG_VGT_DMA_BASE] = kIndexPhysical;
  regs.values[XE_GPU_REG_VGT_MAX_VTX_INDX] = 0xFFFFFF;
}

void VertexPositions() {
  current_case = "vertex positions";
  Commit(kVertexPhysical);
  Commit(kIndexPhysical);
  RegisterFile regs;
  std::memset(regs.values, 0, sizeof(regs.values));
  DrawExtentEstimator estimator(regs, TestMemory());
  auto shader = MakeShader(Microcode(VFetch(), {Alu()}), 4);
  // A shadow cascade's view as the game draws it (D3D's -0.5 corners), then the same through an
  // index buffer in another order.
  SetVertices(regs, {{279.5f, 255.5f, 1.0f}, {479.5f, 255.5f, 1.0f}, {479.5f, 511.5f, 1.0f}});
  Draw(regs, 3, false);
  cv::Vertex v[cv::kMaxVertices];
  uint32_t count = 0;
  CHECK(estimator.Fh1VertexPositions(*shader, v, cv::kMaxVertices, count));
  CHECK(count == 3);
  CHECK(v[0].x == 279.5f && v[0].y == 255.5f && v[0].z == 1.0f && v[0].has_xy && v[0].has_z);
  CHECK(v[2].x == 479.5f && v[2].y == 511.5f && v[2].has_w && v[2].w == 1.0f && !v[2].killed);
  CHECK(cv::CheckVertices(v, count) == cv::Verdict::kOnOwner);

  current_case = "index buffer";
  uint32_t* indices = TestMemory().TranslatePhysical<uint32_t*>(kIndexPhysical);
  indices[0] = 2;
  indices[1] = 0;
  indices[2] = 1;
  Draw(regs, 3, true);
  CHECK(estimator.Fh1VertexPositions(*shader, v, cv::kMaxVertices, count));
  CHECK(count == 3 && v[0].x == 479.5f && v[0].y == 511.5f && v[1].x == 279.5f);

  current_case = "reset index";
  reg::PA_SU_SC_MODE_CNTL mode = {};
  mode.multi_prim_ib_ena = 1;
  regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = mode.value;
  regs.values[XE_GPU_REG_VGT_MULTI_PRIM_IB_RESET_INDX] = 1;  // index 1 restarts
  CHECK(!estimator.Fh1VertexPositions(*shader, v, cv::kMaxVertices, count));
  CHECK(count == 0);
  regs.values[XE_GPU_REG_VGT_MULTI_PRIM_IB_RESET_INDX] = 0xFFFF;
  CHECK(estimator.Fh1VertexPositions(*shader, v, cv::kMaxVertices, count) && count == 3);

  current_case = "more indices than asked";
  CHECK(!estimator.Fh1VertexPositions(*shader, v, 2, count));

  current_case = "killed vertex";
  Alu kill;  // oPts.z from the fetched z: 1.0 is a kill
  kill.dest = kPointSizeKillExport;
  kill.write_mask = 0b0100;
  auto killing = MakeShader(Microcode(VFetch(), {Alu(), kill}), 5);
  Draw(regs, 3, false);
  CHECK(estimator.Fh1VertexPositions(*killing, v, cv::kMaxVertices, count) && count == 3);
  CHECK(v[0].killed && v[1].killed && v[2].killed);
  CHECK(cv::CheckVertices(v, count) == cv::Verdict::kVertices);
  SetVertices(regs, {{279.5f, 255.5f, 0.0f}, {479.5f, 255.5f, 0.0f}, {479.5f, 511.5f, 0.0f}});
  CHECK(estimator.Fh1VertexPositions(*killing, v, cv::kMaxVertices, count) && !v[0].killed);
}

// --- the render target cache
// -----------------------------------------------------------------------

class TestCache : public RenderTargetCache {
 public:
  TestCache(const RegisterFile& regs, const Memory& memory)
      : RenderTargetCache(regs, memory, 1, 1) {
    InitializeCommon();
  }
  Path GetPath() const override { return Path::kHostRenderTargets; }
  using RenderTargetCache::Fh1OwnsAnyOf;
  using RenderTargetCache::GetUpdateInputs;
  using RenderTargetCache::RenderTargetKey;
  using RenderTargetCache::UpdateInputs;

 protected:
  class TestRenderTarget : public RenderTarget {
   public:
    explicit TestRenderTarget(RenderTargetKey key) : RenderTarget(key) {}
  };
  bool IsGammaFormatHostStorageSeparate() const override { return false; }
  uint32_t GetMaxRenderTargetWidth() const override { return 16384; }
  uint32_t GetMaxRenderTargetHeight() const override { return 16384; }
  RenderTarget* CreateRenderTarget(RenderTargetKey key) override {
    return new TestRenderTarget(key);
  }
  bool IsHostDepthEncodingDifferent(xenos::DepthRenderTargetFormat) const override { return false; }
};

// The sun shadow map's target at tile 720: 1x pitch 1040 (13 tiles), or its 4x view, pitch 520;
// D24S8, depth only, a 1024x1024 (512x512 at 4x) scissor, no clipping (the scissor bounds it).
void Surface(RegisterFile& regs, bool four_x, uint32_t base = 720) {
  reg::RB_SURFACE_INFO surface = {};
  surface.surface_pitch = four_x ? 520 : 1040;
  surface.msaa_samples = four_x ? xenos::MsaaSamples::k4X : xenos::MsaaSamples::k1X;
  regs.values[XE_GPU_REG_RB_SURFACE_INFO] = surface.value;
  reg::RB_DEPTH_INFO depth = {};
  depth.depth_base = base;
  depth.depth_format = xenos::DepthRenderTargetFormat::kD24S8;
  regs.values[XE_GPU_REG_RB_DEPTH_INFO] = depth.value;
  reg::PA_SC_WINDOW_SCISSOR_BR br = {};
  br.br_x = four_x ? 512 : 1024;
  br.br_y = four_x ? 512 : 1024;
  regs.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] = br.value;
  reg::PA_SC_SCREEN_SCISSOR_BR screen = {};
  screen.br_x = 8192;
  screen.br_y = 8192;
  regs.values[XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR] = screen.value;
  regs.values[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL] = 0;
  reg::PA_CL_CLIP_CNTL clip = {};
  clip.clip_disable = 1;
  regs.values[XE_GPU_REG_PA_CL_CLIP_CNTL] = clip.value;
  regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = 0;
}

reg::RB_DEPTHCONTROL DepthAlways() {
  reg::RB_DEPTHCONTROL d = {};
  d.z_enable = 1;
  d.z_write_enable = 1;
  d.zfunc = xenos::CompareFunction::kAlways;
  return d;
}

TestCache::RenderTargetKey Key(bool four_x, uint32_t base = 720) {
  TestCache::RenderTargetKey key;
  key.base_tiles = base;
  key.pitch_tiles_at_32bpp = 13;
  key.msaa_samples = four_x ? xenos::MsaaSamples::k4X : xenos::MsaaSamples::k1X;
  key.is_depth = 1;
  key.resource_format = uint32_t(xenos::DepthRenderTargetFormat::kD24S8);
  return key;
}

constexpr uint32_t kViewTiles = 64 * 13;  // 1024 rows of 1x samples, 13 tiles a row

void Owner() {
  RegisterFile regs;
  std::memset(regs.values, 0, sizeof(regs.values));
  auto shader = MakeShader(Microcode(VFetch(), {Alu()}), 6);

  current_case = "update: the 1x clear, then the requested view on its owner";
  TestCache cache(regs, TestMemory());
  Surface(regs, false);
  REQUIRE(cache.Update(true, DepthAlways(), 0, *shader));
  CHECK(!cache.Fh1ClearViewOnOwner());
  CHECK(cache.Fh1OwnsAnyOf(Key(false), 0, kViewTiles));
  Surface(regs, true);
  cache.Fh1RequestClearViewOnOwner(true);
  REQUIRE(cache.Update(true, DepthAlways(), 0, *shader));
  CHECK(cache.Fh1ClearViewOnOwner());
  CHECK(cache.Fh1OwnsAnyOf(Key(false), 0, kViewTiles));
  CHECK(!cache.Fh1OwnsAnyOf(Key(true), 0, kViewTiles));
  uint32_t formats[5] = {};
  CHECK(cache.GetLastUpdateBoundRenderTargets(formats) == 1);

  current_case = "update reuse inputs: the request is one";
  TestCache::UpdateInputs with_request, without_request;
  cache.GetUpdateInputs(true, DepthAlways(), 0, *shader, with_request);
  cache.Fh1RequestClearViewOnOwner(false);
  cache.GetUpdateInputs(true, DepthAlways(), 0, *shader, without_request);
  CHECK(!(with_request == without_request));

  current_case = "update: without the request the view takes the tiles";
  REQUIRE(cache.Update(true, DepthAlways(), 0, *shader));
  CHECK(!cache.Fh1ClearViewOnOwner());
  CHECK(cache.Fh1OwnsAnyOf(Key(true), 0, kViewTiles));

  current_case = "update: a 4x owner keeps its clears";
  cache.Fh1RequestClearViewOnOwner(true);
  REQUIRE(cache.Update(true, DepthAlways(), 0, *shader));
  CHECK(!cache.Fh1ClearViewOnOwner());
  CHECK(cache.Fh1OwnsAnyOf(Key(true), 0, kViewTiles));
  cache.Fh1RequestClearViewOnOwner(false);

  current_case = "update: no 1x owner, no redirect";
  TestCache fresh(regs, TestMemory());
  Surface(regs, true);
  fresh.Fh1RequestClearViewOnOwner(true);
  REQUIRE(fresh.Update(true, DepthAlways(), 0, *shader));
  CHECK(!fresh.Fh1ClearViewOnOwner());
  CHECK(fresh.Fh1OwnsAnyOf(Key(true), 0, kViewTiles));

  current_case = "ownership past tile 2048";
  TestCache wrap(regs, TestMemory());
  Surface(regs, false, 2000);
  REQUIRE(wrap.Update(true, DepthAlways(), 0, *shader));
  CHECK(wrap.Fh1OwnsAnyOf(Key(false, 2000), 0, 10));
  CHECK(wrap.Fh1OwnsAnyOf(Key(false, 2000), 60, 10));  // tiles 12-21, wrapped
  CHECK(!wrap.Fh1OwnsAnyOf(Key(false, 0), 12, 1));     // another key owns none of it
  CHECK(!wrap.Fh1OwnsAnyOf(Key(true, 2000), 0, kViewTiles));
  CHECK(!wrap.Fh1OwnsAnyOf(Key(false, 2000), 1000, 10));  // tiles 952-961: not in the range
  CHECK(!wrap.Fh1OwnsAnyOf(Key(false, 2000), 0, 0));
}

// How the registers become the classifier's fields, and the offsets taken off the reach.
void FieldsAndOffsets() {
  current_case = "fields from registers";
  RegisterFile regs;
  std::memset(regs.values, 0, sizeof(regs.values));
  Surface(regs, true);
  reg::VGT_DRAW_INITIATOR draw = {};
  draw.prim_type = xenos::PrimitiveType::kRectangleList;
  regs.values[XE_GPU_REG_VGT_DRAW_INITIATOR] = draw.value;
  regs.values[XE_GPU_REG_PA_CL_VTE_CNTL] = 0x300;
  cv::Fields f = cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true);
  CHECK(f.msaa == cv::kMsaa4X && f.surface_pitch == 520);
  CHECK(f.primitive_type == cv::kPrimitiveRectangleList && f.clip_disable && f.vte == 0x300);
  CHECK(f.z_enable && f.z_write && f.z_function == cv::kCompareAlways && !f.stencil_enable);
  CHECK(f.depth_format == cv::kDepthFormatD24S8 && !f.non_solid_fill && !f.poly_offset);
  CHECK(f.position_from_fetch && !f.pixel_shader && !f.memexport && !f.color_mask);
  CHECK(cv::CheckFields(f) == cv::Verdict::kOnOwner);
  CHECK(!cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, false).position_from_fetch);
  CHECK(cv::FieldsFromRegisters(regs, DepthAlways(), 0xF, true, true, true).color_mask == 0xF);

  current_case = "fields: depth format";
  reg::RB_DEPTH_INFO depth = {};
  depth.depth_base = 720;
  depth.depth_format = xenos::DepthRenderTargetFormat::kD24FS8;
  regs.values[XE_GPU_REG_RB_DEPTH_INFO] = depth.value;
  f = cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true);
  CHECK(f.depth_format == uint32_t(xenos::DepthRenderTargetFormat::kD24FS8));
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  Surface(regs, true);

  current_case = "fields: polygon mode";
  auto fill = [&](xenos::PolygonModeEnable mode, xenos::PolygonType front, xenos::PolygonType back,
                  bool offset) {
    reg::PA_SU_SC_MODE_CNTL m = {};
    m.poly_mode = mode;
    m.polymode_front_ptype = front;
    m.polymode_back_ptype = back;
    m.poly_offset_front_enable = offset;
    regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = m.value;
    return cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true);
  };
  using PM = xenos::PolygonModeEnable;
  using PT = xenos::PolygonType;
  CHECK(fill(PM::kDualMode, PT::kLines, PT::kTriangles, false).non_solid_fill);
  CHECK(fill(PM::kDualMode, PT::kTriangles, PT::kPoints, false).non_solid_fill);
  CHECK(!fill(PM::kDualMode, PT::kTriangles, PT::kTriangles, false).non_solid_fill);
  CHECK(!fill(PM::kDisabled, PT::kPoints, PT::kPoints, false).non_solid_fill);
  CHECK(fill(PM::kDisabled, PT::kTriangles, PT::kTriangles, true).poly_offset);
  {
    reg::PA_SU_SC_MODE_CNTL m = {};
    m.poly_offset_back_enable = 1;
    regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = m.value;
    CHECK(cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true).poly_offset);
    m = {};
    m.poly_offset_para_enable = 1;
    regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = m.value;
    CHECK(cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true).poly_offset);
    m = {};
    regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = m.value;
    CHECK(!cv::FieldsFromRegisters(regs, DepthAlways(), 0, false, false, true).poly_offset);
  }
  CHECK(cv::CheckFields(fill(PM::kDualMode, PT::kLines, PT::kLines, false)) == cv::Verdict::kState);

  current_case = "offsets off the reach";
  regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = 0;
  float x = 9, y = 9;
  reg::PA_SU_VTX_CNTL vtx = {};
  vtx.pix_center = xenos::PixelCenter::kOGLHalf;
  regs.values[XE_GPU_REG_PA_SU_VTX_CNTL] = vtx.value;
  cv::ReachOffsets(regs, true, x, y);
  CHECK(x == 0.0f && y == 0.0f);  // OpenGL pixel centres: no half-pixel offset
  vtx.pix_center = xenos::PixelCenter::kD3DZero;
  regs.values[XE_GPU_REG_PA_SU_VTX_CNTL] = vtx.value;
  cv::ReachOffsets(regs, true, x, y);
  CHECK(x == 0.5f && y == 0.5f);
  cv::ReachOffsets(regs, false, x, y);
  CHECK(x == 0.0f && y == 0.0f);
  reg::PA_SC_WINDOW_OFFSET window = {};
  window.window_x_offset = 3;
  window.window_y_offset = -2;
  regs.values[XE_GPU_REG_PA_SC_WINDOW_OFFSET] = window.value;
  cv::ReachOffsets(regs, true, x, y);
  CHECK(x == 0.5f && y == 0.5f);  // the window offset only with vtx_window_offset_enable
  reg::PA_SU_SC_MODE_CNTL m = {};
  m.vtx_window_offset_enable = 1;
  regs.values[XE_GPU_REG_PA_SU_SC_MODE_CNTL] = m.value;
  cv::ReachOffsets(regs, true, x, y);
  CHECK(x == 3.5f && y == -1.5f);
}

}  // namespace

int main() {
  PassThrough();
  FieldsAndOffsets();
  VertexPositions();
  Owner();
  if (failures) {
    std::fprintf(stderr, "clear view (shared): %d check(s) failed\n", failures);
    return 1;
  }
  std::printf("clear view (shared): all checks passed\n");
  return 0;
}
