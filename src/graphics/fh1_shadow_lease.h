// FH1 (1580): the shadow lease on Vulkan, `vulkan_shadow_lease` (Forza Horizon 1: ReImagined
// #1233). Off by default.
//
// FH1 draws its sun shadow maps on one 1x D24S8 depth target and resolves each to a 1024x1024
// texture in guest memory; the shadow mask then samples that memory as a k_24_8 texture. Stock,
// that is a round trip: the resolve dumps the host depth into the EDRAM buffer, copies it to guest
// memory (which makes the texture out of date), and the mask's next use loads the texture again,
// untiling it and converting each 24-bit depth to R32_SFLOAT. The lease writes the texture's own
// image at the resolve instead, straight from the host depth, with the round trip's arithmetic:
//
//   d = RoundEven(depth * 16777215) (the dump, as an unsigned 32-bit conversion), kept in the 24
//   bits the dump puts it in; the copy moves the 32-bit word and swaps its bytes with the copy's
//   endian, the load swaps them back with the texture's (the same endian: they cancel), shifts
//   the stencil out and gives float(d + (d >> 23)) * 2^-24 (texture_load_depth_unorm).
//
// so the texel the mask reads is the same 32 bits. The modes:
// - `verify`: the stock resolve and the stock load run as always; the lease writes a private
//   buffer, and right after the texture's next load a GPU pass counts the texels where the
//   loaded image and the lease differ (a line every 30 s, and the first differences); with
//   `vulkan_shadow_lease_write=storage` (the default) the lease is the storage write into a
//   scratch R32_SFLOAT storage image, with `copy` the buffer write: verify checks the write
//   that keep and lease would use. With storage it proves the shader and the R32_SFLOAT store on
//   that driver, on its own scratch image (the textures do not even get the storage usage in
//   verify); it does not prove the texture's own image, its lease view or its move back to the
//   sampled layout: the paused photo mode pictures of `lease` and `keep` are the check of those;
// - `keep`: the stock resolve still writes guest memory; the lease writes the texture and marks it
//   up to date, so it is not loaded again: exact for any reader of that memory;
// - `lease`: no dump and no copy; the destination is still marked resolved (its textures out of
//   date), then the lease writes the texture and marks it up to date. Guest memory keeps what it
//   held before, so every other access to it that the code sees is counted (the tripwire): a
//   texture load over it, another resolve or a memory export over it, a vertex or index fetch
//   from it, the scene/UI split's mirror of it into the UI's scaled resolve buffer, a reload of
//   the lease's own texture, a readback copy that could not be written back. After a range's
//   first hit it is no longer leased for the session (kept: the copy runs again), with a line.
//   One texture per listed range holds the lease: when more than one up-to-date texture would
//   take it (another height over the same memory, say), the resolve is the stock one (refused,
//   "more than one texture").
//   Pages of the stale memory the CPU has written since hold the CPU's bytes in stock too (the
//   game puts the map screen's texture there): a load of only those is no hit, and once the CPU
//   has written all of it the range is not stale any more.
//   While its memory is stale, the lease's texture is the only copy of what the last resolve
//   drew, so it must never be loaded again from memory:
//   - the texture cache's eviction (memory over its limits, a menu that leaves the map unused)
//     keeps it (Pinned), until the range's next stock write or write-back, a reload of it, a
//     cache teardown or a device loss; also after a retire, until the range's next (stock)
//     resolve: until then the texture is still the only place with the right texels;
//   - the live graphics change, which replaces the caches, first writes the texture's texels back
//     into the pages of the range that still hold the lease's stale bytes (WriteBackHolder, as the
//     reload after a CPU write below: all of them, or all but those the CPU wrote since), so the
//     range is not stale and the new cache loads the texture from that memory, which holds what
//     stock's would (the CPU's bytes where it wrote, the resolve's elsewhere), and a CPU write
//     after the change lands on that memory as it would in stock (State::Teardown). Only for a
//     whole lease of a range that is not retired. When the write-back cannot be made, the texture
//     is copied instead, and the new cache's first load of the same texture is written from that
//     copy (ServeCheck, ServeLoad): once, only if no page of the range was written by the CPU
//     since, only while the range is not retired and nothing has written it since (a lease, a
//     stock write or a write-back ends the copy), and counted only once that texture is up to
//     date. So after a CPU write into part of the range, before the change or after it and before
//     the new cache's first load, a copy is not served, and that load reads the lease's stale
//     pages: one counted hit and a retire. That order is left as it is: it needs the write-back
//     to fail first (its GPU objects, a busy descriptor set, more than 16 runs of pages). Only
//     when the copy cannot be made either is the change refused (the old caches and the texture
//     stay; the graphics screen says so in plain words, the log says why). Nothing is done for a
//     lease that did not write all of the texture (the atlas, a quadrant at a time): it cannot be
//     written back and a copy of it would never be served, so it is not copied any more and never
//     refuses the change; the new cache's first load over its stale pages is a counted hit (a
//     retire), as it was when it was copied. Nor for a retired range (skipped before too): its
//     next load over the stale pages is not counted again (Hit counts it as after_retire; the
//     retire was the verdict). Nor for a range whose stale memory the CPU has written all of
//     since (that load ends its staleness, no hit);
//   - a CPU write into part of the range (the map screen) makes the texture out of date: before
//     its reload, its texels are written back into the pages that still hold the lease's stale
//     bytes (the depth in bits 8...31 as the copy lays it out, the stencil byte, which the load
//     shifts out, 0), so the reload reads the texels stock would, the CPU's bytes and the
//     resolve's; the range is then not stale (leased again from its next resolve), counted as
//     "written back from the texture after a CPU write", not as a hit. Only after a lease of the
//     whole texture, and never for a retired range (its GPU-written pages may hold another
//     writer's bytes by then); else, or if that write-back cannot be made, it is a stale reload,
//     a hit. The walk over the pages goes in host pages from the page holding the base, so a
//     16 KB-page host with a 4 KB aligned base is walked right (PageSteps);
//   - a write-back from the texture (either of the two above) is exact for the texture, not for
//     the memory: the low byte of each word is 0 where stock has the stencil. Until the range's
//     next stock write or lease, a texture load over those pages by another key (another format
//     or size) is a tripwire hit, as a load over stale memory is (Range::written_back); the
//     texture's own key reloads its texels exactly;
//   - the scene/UI split has a second texture cache for the UI's layer, whose textures over a
//     resolved range load from its own scaled copy of the range. A frame that starts with a draw
//     in the UI's format (the first seconds of an event) draws its whole scene there, so the
//     shadow mask samples the map from that copy, which no lease writes. The frame's own resolve
//     of the map writes it (stock: render scale above 1), but a frame that does not draw the map
//     again would sample an older one: a real stale load, not only a count. The frame's resolves
//     there do not write guest memory either, so the scene's cache would load the lease's stale
//     bytes when the scene comes back to its own layer. So before such a change of layer the
//     texture is written back into guest memory and mirrored to the UI's copy (LayerChange), once
//     per change: the range is then not stale. Not for the atlas or a retired range (as at a
//     teardown): their loads there stay as they were, the first one a counted hit;
//   - nothing else destroys a texture while the game runs: ClearCaches has no caller on Vulkan
//     (and it would drop the shared memory, stock's resolved bytes with it), the split's cache
//     swap destroys nothing, shutdown and a device loss end the frames.
//   Not seen by the tripwire:
//   - other GPU passes that read the shared memory directly: the native shadow mask compare and the
//     scene surface test aid;
//   - a vertex fetch slot whose address and size match its last request: the command processor
//     skips those (vertex_buffer_states_, reset only by ClearCaches), so a slot that pointed at
//     the range once and keeps the same address and size is never counted again, in any frame;
//   - with the split, a resolve of the range in the UI's layer (render scale above 1) ends the
//     staleness although it wrote only the UI's scaled copy: where LayerChange did not write the
//     range back first (the atlas, a retired range, a write-back that failed), a later load by the
//     scene's cache from guest memory is not counted;
//   - the resolve dump test aid (FORZA_TEST_DUMP_RESOLVE): after a leased resolve to its address it
//     copies the memory the lease left, so in `lease` it dumps stale bytes (dump in `verify`);
//   - the CPU, which only gets guest memory through the readback copy: when the readback path
//     copies a leased range back (the "some" mode's first copy of a key), the stock resolve runs
//     again first, so the CPU gets the real bytes (and memory over the rest of a stale extent,
//     another quadrant of the atlas, stays stale: StockWrote decides, not WrittenBack).
//   The frame trace (FORZA_GPU_FRAME_TRACE) writes packets and registers, not memory; VR's replay
//   of a frame is refused (the second eye). With the scene/UI split the leased resolve is not
//   mirrored into the UI's scaled resolve buffer (there is nothing new to mirror); that copy stays
//   stale until the range's next stock write or write-back mirrors it, or the scene itself is about
//   to be drawn in the UI's layer (above), and the UI's loads from it are counted. `lease` is a
//   measuring setting for now: only the car cascade is known to be safe with it (the atlas showed
//   stale loads).
// A resolve is leased only to an address in `vulkan_shadow_lease_ranges` (default the car
// cascade, 1D295000; any of the four maps may be listed), and only when every guard below holds;
// a refusal is the stock resolve, counted by reason.
//
// This header is the part without the GPU (tests/fh1_shadow_lease_test.cpp); the Vulkan part is
// src/graphics/vulkan/fh1_shadow_lease.cpp. Off, `active` stays null and each place that tests
// it costs one test: a resolve, a texture load and its commit, a texture's creation and
// destruction, a draw that exports memory, a vertex buffer that is not in sync (not every draw),
// an index buffer fetched from guest memory, the split's mirror, the readback path and the swap.
// A device loss drops the leases, but only as a line of the device-lost report (the game stops
// right after it; the report runs only where the device-lost reporter is registered).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace rex::graphics::fh1_shadow_lease {

enum class Mode : uint8_t { kOff, kVerify, kKeep, kLease };

inline const char* ModeName(Mode mode) {
  switch (mode) {
    case Mode::kVerify:
      return "verify";
    case Mode::kKeep:
      return "keep";
    case Mode::kLease:
      return "lease";
    default:
      return "off";
  }
}

// The switch's value: off, verify, keep or lease. False for anything else (the caller warns and
// stays off).
inline bool ParseMode(std::string_view value, Mode* mode) {
  for (Mode m : {Mode::kOff, Mode::kVerify, Mode::kKeep, Mode::kLease}) {
    if (value == ModeName(m)) {
      *mode = m;
      return true;
    }
  }
  if (value.empty()) {
    *mode = Mode::kOff;
    return true;
  }
  return false;
}

// The four sun shadow maps (census at 540p and 720p 4x, FH1 #1233): the cascade atlas (a 512x512
// quadrant a frame), the car cascade (all of it), the two near cascades (520x520 each). The
// default list is the car cascade only.
constexpr std::array<uint32_t, 4> kMaps = {0x1D6C5000u, 0x1D295000u, 0x1CE95000u, 0x1CA95000u};
constexpr char kDefaultRanges[] = "1D295000";
constexpr size_t kMaxRanges = 8;

// `vulkan_shadow_lease_ranges`: guest addresses, hex (an optional 0x), separated by commas or
// spaces, each 4 KB aligned and not 0, at most kMaxRanges, none twice. False with `error` set
// otherwise (the caller logs it and stays off).
inline bool ParseRanges(std::string_view text, std::vector<uint32_t>* out, std::string* error) {
  out->clear();
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ',' || text[i] == ' '))
      ++i;
    if (i >= text.size())
      break;
    size_t end = i;
    while (end < text.size() && text[end] != ',' && text[end] != ' ')
      ++end;
    std::string_view item = text.substr(i, end - i);
    i = end;
    if (item.size() > 2 && item[0] == '0' && (item[1] == 'x' || item[1] == 'X'))
      item.remove_prefix(2);
    uint32_t value = 0;
    bool ok = !item.empty() && item.size() <= 8;
    for (char c : item) {
      uint32_t digit;
      if (c >= '0' && c <= '9') {
        digit = uint32_t(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        digit = uint32_t(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
        digit = uint32_t(c - 'A' + 10);
      } else {
        ok = false;
        break;
      }
      value = (value << 4) | digit;
    }
    if (!ok || !value || (value & 0xFFFu) || value >= 0x20000000u) {
      *error = "not a 4 KB aligned guest address: \"" + std::string(item) + "\"";
      return false;
    }
    if (std::find(out->begin(), out->end(), value) != out->end()) {
      *error = "an address twice: \"" + std::string(item) + "\"";
      return false;
    }
    if (out->size() == kMaxRanges) {
      *error = "more than 8 addresses";
      return false;
    }
    out->push_back(value);
  }
  if (out->empty()) {
    *error = "no address";
    return false;
  }
  return true;
}

// FORZA_TEST_SHADOW_LEASE_PERTURB (test only, `verify`): a lease made wrong on purpose, so that a
// run shows the compare sees a difference. depth+2: d biased by 2; stale: every other lease of a
// range is not written (the compare then sees the previous lease's texels).
enum class Perturb : uint8_t { kNone, kDepthPlus2, kStale };

inline bool ParsePerturb(std::string_view value, Perturb* perturb) {
  if (value.empty()) {
    *perturb = Perturb::kNone;
  } else if (value == "depth+2") {
    *perturb = Perturb::kDepthPlus2;
  } else if (value == "stale") {
    *perturb = Perturb::kStale;
  } else {
    return false;
  }
  return true;
}

inline const char* PerturbName(Perturb perturb) {
  switch (perturb) {
    case Perturb::kDepthPlus2:
      return "depth+2";
    case Perturb::kStale:
      return "stale";
    default:
      return "none";
  }
}

// xenos values the rules compare with (rex/graphics/xenos.h; checked in the test).
constexpr uint32_t kDepthFormatD24S8 = 0;    // xenos::DepthRenderTargetFormat::kD24S8
constexpr uint32_t kMsaa1X = 0;              // xenos::MsaaSamples::k1X
constexpr uint32_t kTextureFormat24_8 = 22;  // xenos::TextureFormat::k_24_8

// The texel the stock round trip gives for a host depth (dump, copy, texture_load_depth_unorm),
// computed on the CPU as the shaders do: an unsigned conversion of RoundEven(depth * 16777215)
// (FE_TONEAREST, the default rounding mode), its low 24 bits, then float(d + (d >> 23)) * 2^-24.
// For tests and the hand-run check; the GPU computes its own. `bias` is the depth+2 perturbation.
inline uint32_t StockTexelBits(float depth, uint32_t bias = 0) {
  const float scaled = depth * 16777215.0f;
  const float rounded = std::nearbyint(scaled);
  // OpConvertFToU of a value outside 0...2^32 is undefined; depth is 0...1 here.
  const uint32_t d = (uint32_t(std::max(rounded, 0.0f)) + bias) & 0xFFFFFFu;
  const float texel = float(d + (d >> 23)) * 0x1p-24f;
  uint32_t bits;
  std::memcpy(&bits, &texel, sizeof(bits));
  return bits;
}

// What the guards read of a resolve.
struct ResolveFacts {
  bool copies_depth = false;  // RB_COPY_CONTROL's source select is the depth buffer
  bool clears = false;        // RB_COPY_CONTROL clears depth or colour
  uint32_t depth_format = 0;  // the depth buffer's format (xenos::DepthRenderTargetFormat)
  uint32_t msaa_samples = 0;  // the surface's samples (xenos::MsaaSamples)
  bool dest_array = false;    // RB_COPY_DEST_INFO's copy_dest_array
  uint32_t dest_endian = 0;   // RB_COPY_DEST_INFO's copy_dest_endian (xenos::Endian)
  uint32_t dest_pitch = 0;    // RB_COPY_DEST_PITCH, in pixels
  uint32_t dest_height = 0;   // RB_COPY_DEST_PITCH, in pixels
  uint32_t dest_base = 0;     // RB_COPY_DEST_BASE
  uint32_t copy_length = 0;   // the guest memory the copy writes (0: nothing to copy)
  // The rectangle, in pixels of the surface from its depth base: the same texels of the
  // destination from RB_COPY_DEST_BASE (a resolve copies pixel (x, y) to texel (x, y)).
  uint32_t x = 0, y = 0, width = 0, height = 0;
  bool scaled = false;         // a draw resolution scale above 1
  bool fractional = false;     // the last draw on the fractional raster, or a moved copy
  bool scene_surface = false;  // the 0690 scene surface test aid is on
  bool texture_packs = false;  // texture packs are on (a replaced texture is not its memory)
  bool vr_second_eye = false;  // VR true stereo's second eye (0396: fh1_keep_uploaded)
  bool resolve_into_textures = false;  // 1280 is on (it uses the same capture of textures)
  // readback_resolve `fast` or `full`, or a readback_resolve_wait_range over the destination:
  // every resolve copied back for the CPU (a lease would be followed by the stock resolve)
  bool readback_every_resolve = false;
};

enum class Refusal : uint8_t {
  kShape,                // not a 1x D24S8 depth copy without a clear, 2D, with something to copy
  kScaled,               // draw resolution scale above 1
  kFractional,           // the fractional raster
  kSceneSurface,         // the scene surface test aid
  kTexturePacks,         // texture packs on
  kVrSecondEye,          // VR's second eye
  kResolveIntoTextures,  // resolve_into_current_textures on
  kReadbackFast,         // every resolve is copied back (readback fast/full, a wait range)
  kRectangle,            // the rectangle is not inside the destination's pitch and height
  kOwner,                // not one 1x D24S8 host render target owning all of the rectangle
  kNoTexture,            // keep/lease: no up-to-date texture of the range the lease can write
  kOtherTexture,         // lease: another up-to-date texture over the range needs the memory
  kManyTextures,         // lease: more than one texture would take it (one holder per range)
  kGpu,                  // a pipeline, buffer or descriptor could not be made
  kCount,
};

inline const char* RefusalName(Refusal refusal) {
  static const char* const kNames[] = {
      "shape",
      "scaled",
      "fractional",
      "scene surface",
      "texture packs",
      "VR second eye",
      "resolve into textures",
      "readback every copy",
      "rectangle",
      "owner",
      "no texture",
      "other texture",
      "more than one texture",
      "gpu",
  };
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == size_t(Refusal::kCount));
  return size_t(refusal) < size_t(Refusal::kCount) ? kNames[size_t(refusal)] : "?";
}

// The range a resolve writes to (its RB_COPY_DEST_BASE in the list), or -1: then the lease does not
// look at it at all.
inline int RangeOf(uint32_t dest_base, const std::vector<uint32_t>& ranges) {
  for (size_t i = 0; i < ranges.size(); ++i) {
    if (ranges[i] == dest_base)
      return int(i);
  }
  return -1;
}

// The guards that need nothing but the registers and the settings, in this order. kCount: all
// hold (the owner and the texture are checked after).
inline Refusal JudgeResolve(const ResolveFacts& f) {
  if (!f.copies_depth || f.clears || f.depth_format != kDepthFormatD24S8 ||
      f.msaa_samples != kMsaa1X || f.dest_array || !f.copy_length || !f.width || !f.height) {
    return Refusal::kShape;
  }
  if (f.scaled)
    return Refusal::kScaled;
  if (f.fractional)
    return Refusal::kFractional;
  if (f.scene_surface)
    return Refusal::kSceneSurface;
  if (f.texture_packs)
    return Refusal::kTexturePacks;
  if (f.vr_second_eye)
    return Refusal::kVrSecondEye;
  if (f.resolve_into_textures)
    return Refusal::kResolveIntoTextures;
  if (f.readback_every_resolve)
    return Refusal::kReadbackFast;
  const uint32_t pitch = (f.dest_pitch + 31) & ~31u;
  if (uint64_t(f.x) + f.width > pitch || uint64_t(f.y) + f.height > f.dest_height) {
    return Refusal::kRectangle;
  }
  return Refusal::kCount;
}

// The host render target the dump would read: what the owner guard reads of it.
struct OwnerFacts {
  bool single = false;  // one render target owns every tile of the rectangle's span
  bool is_depth = false;
  uint32_t msaa_samples = 0;
  uint32_t depth_format = 0;  // the render target key's format (xenos::DepthRenderTargetFormat)
  uint32_t base_tiles = 0;    // the render target's EDRAM base
  uint32_t pitch_tiles = 0;   // the render target's pitch, in 80x16 tiles
  uint32_t width = 0, height = 0;  // the host image's size, in pixels
  // The surface's depth base and pitch (RB_DEPTH_INFO, RB_SURFACE_INFO).
  uint32_t surface_base_tiles = 0;
  uint32_t surface_pitch_tiles = 0;
};

// Where the rectangle's first pixel is in the render target's image: true when the owner guard
// holds (one 1x D24S8 depth target, of the surface's pitch, the rectangle inside its rows).
inline bool OwnerOrigin(const OwnerFacts& o, const ResolveFacts& f, uint32_t* x_out,
                        uint32_t* y_out) {
  if (!o.single || !o.is_depth || o.msaa_samples != kMsaa1X ||
      o.depth_format != kDepthFormatD24S8 || !o.pitch_tiles ||
      o.pitch_tiles != o.surface_pitch_tiles) {
    return false;
  }
  // The surface's base in the render target, in tiles (EDRAM addressing wraps at 2048 tiles).
  const uint32_t delta = (o.surface_base_tiles - o.base_tiles) & 2047u;
  const uint32_t x = delta % o.pitch_tiles * 80 + f.x;
  const uint32_t y = delta / o.pitch_tiles * 16 + f.y;
  if (uint64_t(x) + f.width > uint64_t(o.pitch_tiles) * 80 || uint64_t(x) + f.width > o.width ||
      uint64_t(y) + f.height > o.height) {
    return false;
  }
  *x_out = x;
  *y_out = y;
  return true;
}

// What the lease reads of a texture.
struct TextureFacts {
  uint32_t format = 0;  // xenos::TextureFormat
  uint32_t width = 0, height = 0;
  bool plain_2d = false;  // 2D, one layer, tiled, no mips
  bool scaled = false;    // a scaled resolve texture
  bool signed_separate = false;
  bool one_image = false;  // the host image is the one loads write (not a separate upload image)
  bool r32_float = false;  // its host format is R32_SFLOAT, loaded with texture_load_depth_unorm
  uint32_t base = 0;       // the base level's guest address
  uint32_t pitch = 0;      // the row pitch, in texels
  uint32_t endian = 0;     // xenos::Endian of the fetch
};

// Whether the lease may write this texture for this resolve: a k_24_8 texture of the resolve's
// destination, as the copy lays it out (base, pitch, endian), holding the whole rectangle.
inline bool TextureTakesLease(const TextureFacts& t, const ResolveFacts& f) {
  return t.format == kTextureFormat24_8 && t.plain_2d && !t.scaled && !t.signed_separate &&
         t.one_image && t.r32_float && t.base == f.dest_base &&
         t.pitch == ((f.dest_pitch + 31) & ~31u) && t.endian == f.dest_endian &&
         uint64_t(f.x) + f.width <= t.width && uint64_t(f.y) + f.height <= t.height;
}

inline bool Overlaps(uint32_t a_start, uint32_t a_length, uint32_t b_start, uint32_t b_length) {
  return a_length && b_length && uint64_t(a_start) < uint64_t(b_start) + b_length &&
         uint64_t(b_start) < uint64_t(a_start) + a_length;
}

// The lease's state and counts, on the command processor's thread. The Vulkan part derives from it
// and does the GPU work (TextureLoaded: the verify compare).
class State {
 public:
  static constexpr size_t kRefusals = size_t(Refusal::kCount);
  struct Range {
    uint32_t base = 0;
    // `lease` mode: guest memory over [extent_start, + extent_length) is not what the last resolve
    // drew (the lease skipped the copy), until a stock resolve writes it again.
    bool stale = false;
    uint32_t extent_start = 0, extent_length = 0;
    // The texture the last lease wrote (keep and lease), or null: an identity only, never read.
    const void* holder = nullptr;
    // `lease`: the stale extent is exactly the base level of the holder, all of whose texels the
    // last lease wrote, so its image holds every byte of that memory as the lease would have
    // written it (what the saved copy and the write-back after a CPU write rely on).
    bool whole = false;
    // `lease`: a copy of the holder saved before a cache teardown whose write-back failed
    // (Teardown), which the new cache's first load of the same texture may be written from: once,
    // and only while the range is stale, not retired, and nothing has written it since (its next
    // lease, a stock write or a write-back ends it). `saved_texture` is what the copy was made of.
    bool saved = false;
    TextureFacts saved_texture;
    // `lease`: the holder's texels were written back into guest memory (WriteBackHolder: after a
    // CPU write into part of the range, or at a live graphics change), until the range's next
    // stock write or lease. That memory reloads the holder's texture exactly, but it
    // is not stock's memory: the low byte of each word is 0 where stock has the stencil. So while
    // this is set, a texture load over those pages by another key than `written_back_texture`'s
    // (another format or size) is a tripwire hit, as a load over stale memory is; a reload of the
    // holder's own key is not.
    bool written_back = false;
    TextureFacts written_back_texture;
    // With written_back, after LayerChange: the UI cache's scaled copy of the range holds those
    // texels too, so the same key's scaled twin reloads them exactly as well.
    bool mirrored = false;
    uint64_t leases = 0;  // keep/lease: textures written; verify: private writes
    uint64_t refusals[kRefusals] = {};
    uint64_t compares = 0, texels = 0, mismatches = 0;
    uint64_t perturbed = 0;  // verify with a perturbation: leases made wrong
    // Which write ran (the default storage write falls back to the copy for a texture without a
    // storage view, such as a direct-upload texture on NVIDIA).
    uint64_t storage_writes = 0, copy_writes = 0;
    // `lease`: the tripwire's hits over this range. After the first, the range is no longer leased
    // for the session (it is kept: the copy to guest memory runs again, `retired`).
    uint64_t hits = 0;
    uint64_t after_retire = 0;  // accesses over its stale memory after the retire, not counted
    bool retired = false;
    uint64_t retired_frame = 0;
  };

  State(Mode mode, const std::vector<uint32_t>& ranges, Perturb perturb, bool poison,
        uint32_t alternate)
      : mode_(mode),
        perturb_(perturb),
        poison_(poison),
        alternate_(alternate),
        alternate_stock_(alternate != 0) {
    for (uint32_t base : ranges) {
      Range r;
      r.base = base;
      ranges_.push_back(r);
    }
    bases_ = ranges;
  }
  virtual ~State() = default;

  Mode mode() const { return mode_; }
  // The mode this frame: FORZA_TEST_SHADOW_LEASE_ALTERNATE=n switches between `mode` and stock
  // (off) every n frames, starting with stock.
  Mode effective_mode() const { return alternate_stock_ ? Mode::kOff : mode_; }
  Perturb perturb() const { return perturb_; }
  bool poison() const { return poison_; }
  uint32_t alternate() const { return alternate_; }
  const std::vector<uint32_t>& bases() const { return bases_; }
  std::vector<Range>& ranges() { return ranges_; }
  const std::vector<Range>& ranges() const { return ranges_; }

  // At each frame's end: true when the alternation switched (for its log line).
  bool FrameEnd() {
    ++frames_;
    if (!alternate_)
      return false;
    if (frames_ % alternate_)
      return false;
    alternate_stock_ = !alternate_stock_;
    return true;
  }
  uint64_t frames() const { return frames_; }

  void Refuse(int range, Refusal why) { ++ranges_[size_t(range)].refusals[size_t(why)]; }

  // A stock resolve of the range wrote [start, + length): guest memory holds what it drew again
  // when it covers the stale extent.
  void StockWrote(int range, uint32_t start, uint32_t length) {
    Range& r = ranges_[size_t(range)];
    if (r.stale && start <= r.extent_start &&
        uint64_t(start) + length >= uint64_t(r.extent_start) + r.extent_length) {
      r.stale = false;
    }
    r.holder = nullptr;
    r.whole = false;
    r.saved = false;  // the copy is older than this write
    r.written_back = false;
  }
  // keep/lease: the lease wrote `texture` for a resolve of [start, + length). `whole`: that is
  // all of the texture's base level, from its first byte (see Range::whole).
  void Leased(int range, const void* texture, uint32_t start, uint32_t length, bool stale,
              bool whole = false) {
    Range& r = ranges_[size_t(range)];
    ++r.leases;
    r.holder = texture;
    r.saved = false;  // the copy is older than this lease
    r.written_back = false;
    if (stale) {
      // The union with what was stale already (the atlas leases one quadrant at a time).
      if (r.stale && r.extent_length) {
        const uint64_t end =
            std::max(uint64_t(r.extent_start) + r.extent_length, uint64_t(start) + length);
        r.extent_start = std::min(r.extent_start, start);
        r.extent_length = uint32_t(end - r.extent_start);
      } else {
        r.extent_start = start;
        r.extent_length = length;
      }
      r.stale = true;
      r.whole = whole && r.extent_start == start && r.extent_length == length;
    } else {
      r.whole = false;
    }
  }

  // Any other resolve (not a lease) wrote [start, + length): over a stale range, a tripwire hit.
  void OtherResolve(uint32_t start, uint32_t length) {
    for (Range& r : ranges_) {
      if (r.stale && Overlaps(start, length, r.extent_start, r.extent_length))
        Hit(r, trip_resolves_);
    }
  }
  // A memory export wrote [start, + length) (length 0xFFFFFFFF: unknown, all of memory).
  void MemExport(uint32_t start, uint32_t length) {
    for (Range& r : ranges_) {
      if (r.stale &&
          (length == 0xFFFFFFFFu || Overlaps(start, length, r.extent_start, r.extent_length))) {
        Hit(r, trip_memexports_);
      }
    }
  }
  // A draw fetches vertices or indices from [start, + length) of the shared memory.
  void SharedRead(uint32_t start, uint32_t length) {
    for (Range& r : ranges_) {
      if (r.stale && Overlaps(start, length, r.extent_start, r.extent_length))
        Hit(r, trip_fetches_);
    }
  }
  // The scene/UI split mirrors the resolve [start, + length) into the UI's scaled resolve buffer.
  void Mirror(uint32_t start, uint32_t length) {
    for (Range& r : ranges_) {
      if (r.stale && Overlaps(start, length, r.extent_start, r.extent_length))
        Hit(r, trip_mirrors_);
    }
  }
  // Whether the pages of [start, + length) still hold what the GPU wrote there (a resolve: over a
  // stale range, the lease's, and its stale bytes) and not what the CPU wrote since: `all` false,
  // at least one page; true, every page. The shared memory's answer, through the texture cache.
  using GpuWritten = bool (*)(void* context, uint32_t start, uint32_t length, bool all);
  // A texture is loaded from guest memory ([base_start, + base_length) and its mips); `facts` is
  // what its key says (format, size, base, pitch, endian; null: not known, taken as another
  // key). The holder of a lease loaded again is a guest reload (in `lease` mode from memory the
  // lease did not write: a hit); any other texture over a stale range is a hit. Pages of the
  // stale memory the CPU has written since (the game putting another texture there) hold the
  // CPU's bytes, as they would in stock: a load of only those is no hit, and once the CPU has
  // written all of it the range is not stale any more. When the holder itself is loaded again
  // because the CPU wrote part of the range (the map screen's texture), its image still holds
  // what the lease wrote: the pages still holding the lease's stale bytes are written back from
  // it into guest memory first (WriteBackHolder), so the reload reads the texels stock would
  // (the CPU's bytes where the CPU wrote, the resolve's elsewhere), and the range is not stale
  // any more (leased again from its next resolve): counted on its own, not a hit. Exact for the
  // texture, not for the memory (the stencil byte is 0): Range::written_back. Never for a
  // retired range (after a hit by another resolve or a memory export, its GPU-written pages may
  // hold the other writer's bytes, which the old texels must not overwrite), nor without a whole
  // lease or when the write-back cannot be made: then it is the stale reload it was.
  void TextureLoading(const void* texture, uint32_t base_start, uint32_t base_length,
                      uint32_t mip_start, uint32_t mip_length, GpuWritten gpu_written = nullptr,
                      void* context = nullptr, const TextureFacts* facts = nullptr) {
    for (size_t i = 0; i < ranges_.size(); ++i) {
      Range& r = ranges_[i];
      const bool holder = r.holder == texture && texture;
      if (holder) {
        ++guest_reloads_;
        r.holder = nullptr;
      }
      if (!r.stale && !r.written_back)
        continue;
      const bool base = Overlaps(base_start, base_length, r.extent_start, r.extent_length);
      const bool mips = Overlaps(mip_start, mip_length, r.extent_start, r.extent_length);
      if (!base && !mips)
        continue;
      // Whether the load reaches a page of the extent that still holds what the GPU wrote (the
      // lease's stale bytes, or the write-back's); without the shared memory's answer, yes.
      auto part = [&](uint32_t start, uint32_t length) {
        if (!gpu_written)
          return true;
        const uint32_t a = std::max(start, r.extent_start);
        const uint64_t b =
            std::min(uint64_t(start) + length, uint64_t(r.extent_start) + r.extent_length);
        return gpu_written(context, a, uint32_t(b - a), false);
      };
      const bool gpu_pages = (base && part(base_start, base_length)) ||
                             (mips && part(mip_start, mip_length));
      if (!r.stale) {
        // Written back: the holder's own key reloads its texels exactly; any other key over the
        // pages the write-back wrote would read words whose stencil byte is not stock's.
        if (!gpu_pages || (facts && SameKey(*facts, r.written_back_texture)))
          continue;
        if (facts && facts->scaled && r.mirrored) {
          TextureFacts unscaled = *facts;
          unscaled.scaled = false;
          if (SameKey(unscaled, r.written_back_texture))
            continue;
        }
        if (!r.retired) {
          ++written_back_loads_;
          LoadHit(texture);
        }
        Hit(r, trip_loads_);
        continue;
      }
      if (gpu_written) {
        if (!gpu_written(context, r.extent_start, r.extent_length, false)) {
          EndStale(r);
          ++cpu_rewrites_;
          continue;
        }
        if (holder && r.whole && !r.retired &&
            !gpu_written(context, r.extent_start, r.extent_length, true) &&
            WriteBackHolder(int(i), texture)) {
          EndStale(r);
          MarkWrittenBack(r, facts);
          ++holder_write_backs_;
          continue;
        }
        if (!gpu_pages)
          continue;
      }
      if (!holder && !r.retired)
        LoadHit(texture);
      Hit(r, holder ? stale_reloads_ : trip_loads_);
    }
  }
  // Whether the texture cache must keep `texture` when it evicts: it holds a lease whose guest
  // memory is stale, so it is the only copy of what the range's last resolve drew (an eviction
  // and a load from that memory would sample stale bytes). Bounded by one texture per listed
  // range (a lease that more than one texture would take is refused); it ends with the range's
  // next stock write or write-back, a reload of the texture, its destruction by a cache teardown
  // and a device loss. A RETIRED range's holder is kept too, on purpose: between the retire and
  // the range's next resolve (which is the stock one) its memory is still stale, and the holder
  // is the only place with the right texels; evicted, the next load would read the stale memory.
  // (HasStaleHolders skips retired ranges: they cannot be written back, nor their copy served.)
  bool Pinned(const void* texture) const {
    if (!texture)
      return false;
    for (const Range& r : ranges_) {
      if (r.stale && r.holder == texture)
        return true;
    }
    return false;
  }
  void EvictionKept() { ++eviction_keeps_; }
  // Whether a cache teardown (the live graphics change) has anything to do before the old caches
  // go: a texture holds a stale, whole lease of a range that is not retired (Teardown). Not a
  // retired range or a lease that did not write all of the texture: neither can be written
  // back, a copy of them would never be served (ServeRange), so nothing is done for them and
  // nothing refuses the change on their account.
  bool HasStaleHolders() const {
    for (const Range& r : ranges_) {
      if (r.stale && r.holder && !r.retired && r.whole)
        return true;
    }
    return false;
  }
  // Whether the range's holder may be written back into guest memory (WriteBackHolder): a stale,
  // whole lease of a range that is not retired.
  bool WriteBackAllowed(int range) const {
    const Range& r = ranges_[size_t(range)];
    return r.stale && r.whole && r.holder && !r.retired;
  }
  // What a cache teardown did for a range (Teardown).
  enum class TeardownStep : uint8_t {
    kNone,         // nothing to do
    kWrittenBack,  // the holder's texels written back into guest memory: not stale any more
    kCopied,       // the write-back failed; the holder copied (SavedCopy), the copy may be served
    kFailed,       // the copy failed too: the change must be refused (the old caches stay)
  };
  // At a live graphics change, before the old caches go, for each range (Vulkan's SaveHolders
  // runs it with the GPU steps WriteBackHolder and CopyHolder; the unit test with models of
  // them). `t` is the holder's facts. Nothing unless the write-back is allowed (a stale, whole
  // lease of a range that is not retired) and some page of the stale extent still holds what the
  // GPU wrote (if the CPU wrote all of it, the next load ends the staleness). Then the holder's
  // texels are written back into those pages (all of them, or all but the ones the CPU wrote
  // since the lease), so the memory holds what stock's would and the new cache loads the
  // texture from it, whatever the CPU writes there later. Only if that cannot be done is the
  // holder copied (the order before the write-back came first; that copy is served only if no
  // page was written by the CPU, so after a CPU write the new cache's first load is one counted
  // hit and a retire). Only if the copy fails too is the result kFailed.
  TeardownStep Teardown(int range, const TextureFacts& t, GpuWritten gpu_written, void* context) {
    const Range& r = ranges_[size_t(range)];
    if (!WriteBackAllowed(range))
      return TeardownStep::kNone;
    if (gpu_written && !gpu_written(context, r.extent_start, r.extent_length, false))
      return TeardownStep::kNone;
    if (WriteBackHolder(range, r.holder)) {
      WrittenBackForTeardown(range, t);
      return TeardownStep::kWrittenBack;
    }
    if (CopyHolder(range)) {
      SavedCopy(range, t);
      return TeardownStep::kCopied;
    }
    return TeardownStep::kFailed;
  }
  // A cache teardown wrote the holder `t` of `range` back into guest memory (WriteBackHolder), so
  // the memory reloads its texels (the new cache's first load of it reads them): not stale, and
  // the holder goes with the old caches.
  void WrittenBackForTeardown(int range, const TextureFacts& t) {
    Range& r = ranges_[size_t(range)];
    EndStale(r);
    MarkWrittenBack(r, &t);
    r.holder = nullptr;
    ++teardown_write_backs_;
  }
  // The scene/UI split is about to draw the rest of a frame in the UI's layer although the frame
  // has not composited its scene, so the scene itself is drawn there, with the UI's texture cache:
  // it samples the shadow map from the UI's scaled copy of the range, which no lease writes, and
  // its own resolves of the range write only that copy. So before the change (Vulkan's
  // SceneToUiLayer) the holder `t` is written back into guest memory, as at a teardown, and
  // mirrored to the UI's copy, as a stock resolve is (only when every page is the GPU's: the
  // mirror copies all of it). The range is then not stale; the holder stays the scene cache's
  // texture. False, and nothing changed, when the write-back is not allowed (the atlas, a retired
  // range), the CPU wrote all of the range since, or the write-back failed: a load over the stale
  // memory is then a hit, as before.
  bool LayerChange(int range, const TextureFacts& t, GpuWritten gpu_written, void* context) {
    Range& r = ranges_[size_t(range)];
    if (!WriteBackAllowed(range) ||
        (gpu_written && !gpu_written(context, r.extent_start, r.extent_length, false)) ||
        !WriteBackHolder(range, r.holder)) {
      return false;
    }
    const bool all =
        !gpu_written || gpu_written(context, r.extent_start, r.extent_length, true);
    EndStale(r);
    MarkWrittenBack(r, &t);
    r.mirrored = all && MirrorWriteBack(range);
    ++layer_write_backs_;
    return true;
  }
  // The range whose saved copy a new texture over `base` may be written from: stale, not retired,
  // without a holder (its texture went with a cache teardown after the copy was saved) and with a
  // copy saved since its last lease that has not been used yet, or -1.
  int ServableRange(uint32_t base) const {
    for (size_t i = 0; i < ranges_.size(); ++i) {
      const Range& r = ranges_[i];
      if (r.stale && !r.retired && !r.holder && r.saved && r.base == base)
        return int(i);
    }
    return -1;
  }
  // Whether `t` (a texture about to be loaded, whose base level is [t.base, + base_size)) may be
  // written from a saved copy instead, and from which range's, or -1: the copy must be of the same
  // texture (the same facts), the lease must have written all of it, and every page of the stale
  // extent must still hold what the GPU wrote (a page the CPU wrote since has the CPU's bytes in
  // stock, which the copy does not). A refused texture is loaded from memory as usual (and that
  // load over the stale range is the tripwire's).
  int ServeRange(const TextureFacts& t, uint32_t base_size, GpuWritten gpu_written,
                 void* context) const {
    const int range = ServableRange(t.base);
    if (range < 0)
      return -1;
    const Range& r = ranges_[size_t(range)];
    if (!SameTexture(t, r.saved_texture) || !r.whole || r.extent_start != t.base ||
        r.extent_length < base_size) {
      return -1;
    }
    if (!gpu_written || !gpu_written(context, r.extent_start, r.extent_length, true))
      return -1;
    return range;
  }
  // The same texture key: what the texture cache knows of any texture (the host format and the
  // upload image are the Vulkan part's, and the same for the same key).
  static bool SameKey(const TextureFacts& a, const TextureFacts& b) {
    return a.format == b.format && a.width == b.width && a.height == b.height &&
           a.plain_2d == b.plain_2d && a.scaled == b.scaled &&
           a.signed_separate == b.signed_separate && a.base == b.base && a.pitch == b.pitch &&
           a.endian == b.endian;
  }
  static bool SameTexture(const TextureFacts& a, const TextureFacts& b) {
    return a.format == b.format && a.width == b.width && a.height == b.height &&
           a.plain_2d == b.plain_2d && a.scaled == b.scaled &&
           a.signed_separate == b.signed_separate && a.one_image == b.one_image &&
           a.r32_float == b.r32_float && a.base == b.base && a.pitch == b.pitch &&
           a.endian == b.endian;
  }
  // The texture was written from the range's saved copy (after its load was made up to date):
  // the lease's texture again, and the copy is used up.
  void Served(int range, const void* texture) {
    Range& r = ranges_[size_t(range)];
    r.holder = texture;
    r.saved = false;
    ++serves_;
  }
  // The copy of the range's holder `t` saved before a cache teardown.
  void SavedCopy(int range, const TextureFacts& t) {
    Range& r = ranges_[size_t(range)];
    r.saved = true;
    r.saved_texture = t;
    ++saves_;
  }
  // The teardown the copies were saved for did not happen (the old caches stay): no copy is used.
  void DiscardSaved() {
    for (Range& r : ranges_)
      r.saved = false;
  }
  // The texture cache, before it loads a texture from guest memory (Vulkan's): the range whose
  // saved copy it may be written from instead (ServeRange and the texture's own key), or -1; and,
  // once the cache has made it up to date, the copy itself (ServeLoad), so a load that goes ahead
  // from memory is never also a serve.
  virtual int ServeCheck(void* /*texture*/, GpuWritten /*gpu_written*/, void* /*context*/) {
    return -1;
  }
  virtual void ServeLoad(void* /*texture*/, int /*range*/) {}
  // `lease`, Vulkan's: the holder of `range` is about to be loaded again after a CPU write into
  // part of its memory, or to go with a cache teardown (Teardown): its texels written back into
  // the pages of the stale extent that still hold what the GPU wrote, before anything reads them.
  // False when that cannot be done.
  virtual bool WriteBackHolder(int /*range*/, const void* /*texture*/) { return false; }
  // `lease`, Vulkan's: a copy of the holder of `range` made before a cache teardown (Teardown,
  // when the write-back failed). False when it cannot be made.
  virtual bool CopyHolder(int /*range*/) { return false; }
  // `lease`, Vulkan's: the range's memory, just written back (LayerChange), mirrored into the UI
  // cache's scaled copy of it. False when it cannot be.
  virtual bool MirrorWriteBack(int /*range*/) { return false; }
  uint64_t eviction_keeps() const { return eviction_keeps_; }
  uint64_t saves() const { return saves_; }
  uint64_t serves() const { return serves_; }
  uint64_t holder_write_backs() const { return holder_write_backs_; }
  uint64_t teardown_write_backs() const { return teardown_write_backs_; }
  uint64_t layer_write_backs() const { return layer_write_backs_; }
  uint64_t written_back_loads() const { return written_back_loads_; }

  // A texture object is destroyed (evicted, or the cache cleared): a lease it held is dropped.
  void TextureGone(const void* texture) {
    for (Range& r : ranges_) {
      if (r.holder == texture && texture) {
        r.holder = nullptr;
        ++drops_;
      }
    }
  }
  // The device was lost: every lease is dropped (the game stops right after, so this is only
  // what the device-lost report says).
  void DropAll() {
    for (Range& r : ranges_) {
      if (r.holder)
        ++drops_;
      r.holder = nullptr;
      r.saved = false;
    }
  }
  // `lease`: the CPU asked for a copy of a leased range, so the stock resolve ran again. When it
  // did not (`written` false), the CPU's copy is made from the memory the lease left: a hit.
  // When it did, its After already called StockWrote with what it wrote, which ends the
  // staleness only if that covers the whole stale extent: the resolve writes its own extent,
  // and with the atlas listed another quadrant leased before it still holds stale memory.
  void WrittenBack(int range, bool written) {
    Range& r = ranges_[size_t(range)];
    if (!written) {
      Hit(r, failed_write_backs_);
      return;
    }
    ++write_backs_;
    r.written_back = false;  // the stock resolve's own bytes
    r.holder = nullptr;
  }
  void PoisonFilled() { ++poison_fills_; }
  // verify: one compare's result (range, texels compared, texels that differ).
  void Compared(int range, uint64_t texels, uint64_t mismatches) {
    Range& r = ranges_[size_t(range)];
    ++r.compares;
    r.texels += texels;
    r.mismatches += mismatches;
  }
  void CompareSkipped() { ++compares_skipped_; }
  void CompareIncomplete() { ++compares_incomplete_; }
  void Perturbed(int range) { ++ranges_[size_t(range)].perturbed; }
  void Wrote(int range, bool storage) {
    Range& r = ranges_[size_t(range)];
    ++(storage ? r.storage_writes : r.copy_writes);
  }
  // Whether the range is still leased in `lease` mode (false after its first hit: then kept).
  bool Leasable(int range) const { return !ranges_[size_t(range)].retired; }

  // The tripwire's hits so far (0 for a valid `lease` run): every access to memory a lease left
  // as it was that the code sees, and a reload of a lease's texture from it.
  uint64_t tripwire() const {
    return trip_loads_ + trip_resolves_ + trip_memexports_ + trip_fetches_ + trip_mirrors_ +
           stale_reloads_ + failed_write_backs_;
  }
  uint64_t trip_loads() const { return trip_loads_; }
  uint64_t trip_resolves() const { return trip_resolves_; }
  uint64_t trip_memexports() const { return trip_memexports_; }
  uint64_t trip_fetches() const { return trip_fetches_; }
  uint64_t trip_mirrors() const { return trip_mirrors_; }
  uint64_t failed_write_backs() const { return failed_write_backs_; }
  uint64_t guest_reloads() const { return guest_reloads_; }
  uint64_t stale_reloads() const { return stale_reloads_; }
  uint64_t drops() const { return drops_; }
  uint64_t cpu_rewrites() const { return cpu_rewrites_; }
  uint64_t write_backs() const { return write_backs_; }
  uint64_t poison_fills() const { return poison_fills_; }
  uint64_t compares_skipped() const { return compares_skipped_; }
  uint64_t compares_incomplete() const { return compares_incomplete_; }
  // A run's verdict: false when a compare's results were not all seen (its line says FAILED).
  bool verify_failed() const { return compares_incomplete_ != 0; }

  // Called by the texture cache right after a texture's load is recorded (verify compares it).
  virtual void TextureLoaded(void* /*texture*/) {}
  // A load hit: which texture it was (Vulkan's logs it).
  virtual void LoadHit(const void* /*texture*/) {}

  // The frame the hits are counted in (for the range's retired line).
  void set_frame(uint64_t frame) { frame_ = frame; }

  // The counts since the start.
  std::string TotalLine() const {
    std::string text = std::string("Shadow lease (vulkan_shadow_lease ") + ModeName(mode_);
    if (perturb_ != Perturb::kNone)
      text += std::string(", perturbed ") + PerturbName(perturb_);
    if (poison_)
      text += ", poison";
    char part[512];
    if (alternate_) {
      std::snprintf(part, sizeof(part), ", alternating every %u frames", alternate_);
      text += part;
    }
    text += "), in all:";
    auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    for (const Range& r : ranges_) {
      std::snprintf(part, sizeof(part), " %08X: %llu leases", r.base, u(r.leases));
      text += part;
      if (mode_ == Mode::kVerify) {
        std::snprintf(part, sizeof(part), ", %llu compares of %llu texels, %llu differ",
                      u(r.compares), u(r.texels), u(r.mismatches));
        text += part;
      }
      if (r.storage_writes || r.copy_writes) {
        std::snprintf(part, sizeof(part), " (written: storage %llu, copy %llu)",
                      u(r.storage_writes), u(r.copy_writes));
        text += part;
      }
      if (r.retired) {
        std::snprintf(part, sizeof(part),
                      ", NO LONGER LEASED after %llu tripwire hits (kept; %llu accesses over its "
                      "old stale memory since, not counted)",
                      u(r.hits), u(r.after_retire));
        text += part;
      }
      std::string refused;
      for (size_t k = 0; k < kRefusals; ++k) {
        if (!r.refusals[k])
          continue;
        std::snprintf(part, sizeof(part), "%s%s %llu", refused.empty() ? "" : ", ",
                      RefusalName(Refusal(k)), u(r.refusals[k]));
        refused += part;
      }
      text += "; stock: " + (refused.empty() ? std::string("none") : refused) + ";";
    }
    std::snprintf(part, sizeof(part),
                  " tripwire %llu (loads %llu, resolves %llu, memory exports %llu, fetches %llu, "
                  "mirrors %llu, stale reloads %llu, failed write-backs %llu), reloads after a "
                  "lease %llu (%llu from stale memory), dropped %llu, written back %llu, stale "
                  "memory rewritten by the CPU %llu, kept from eviction %llu, saved %llu, loaded "
                  "from a saved copy %llu, written back from the texture after a CPU write %llu, "
                  "written back from the texture at a live graphics change %llu (loads by another "
                  "texture over written-back memory %llu, in the loads)",
                  u(tripwire()), u(trip_loads_), u(trip_resolves_), u(trip_memexports_),
                  u(trip_fetches_), u(trip_mirrors_), u(stale_reloads_), u(failed_write_backs_),
                  u(guest_reloads_), u(stale_reloads_), u(drops_), u(write_backs_),
                  u(cpu_rewrites_), u(eviction_keeps_), u(saves_), u(serves_),
                  u(holder_write_backs_), u(teardown_write_backs_), u(written_back_loads_));
    text += part;
    std::snprintf(part, sizeof(part), ", written back before a scene drawn in the UI's layer %llu",
                  u(layer_write_backs_));
    text += part;
    if (poison_) {
      std::snprintf(part, sizeof(part), ", poison fills %llu", u(poison_fills_));
      text += part;
    }
    if (mode_ == Mode::kVerify) {
      std::snprintf(part, sizeof(part), ", compares not made %llu, incomplete %llu",
                    u(compares_skipped_), u(compares_incomplete_));
      text += part;
      if (compares_incomplete_)
        text += ": FAILED, the results of some compares were not all seen, this run proves nothing";
    }
    return text;
  }

 private:
  // Guest memory over the range holds what stock would have again: not stale, and nothing the
  // lease saved or wrote whole is used any more.
  static void EndStale(Range& r) {
    r.stale = false;
    r.whole = false;
    r.saved = false;
  }
  // The holder's texels were written back (Range::written_back); `t` is its key's facts (null:
  // not known, so every later load over those pages counts as another key's).
  static void MarkWrittenBack(Range& r, const TextureFacts* t) {
    r.written_back = true;
    r.mirrored = false;
    r.written_back_texture = t ? *t : TextureFacts{};
    if (!t)
      r.written_back_texture.format = ~0u;  // no key has this format
  }
  // A tripwire hit over `r`: counted, and in `lease` mode the range is retired (kept from its next
  // resolve on: the copy to guest memory runs again and makes the memory right).
  void Hit(Range& r, uint64_t& kind) {
    // A retired range is kept: guest memory is written again at its resolves, so the leftovers
    // of the lease (the parts of a union of partial resolves, such as the atlas's quadrants, that
    // no kept resolve has covered yet) are not counted again: the run's verdict was its retire.
    if (r.retired) {
      ++r.after_retire;
      return;
    }
    ++kind;
    ++r.hits;
    if (mode_ == Mode::kLease && !r.retired) {
      r.retired = true;
      r.retired_frame = frame_;
      r.saved = false;  // a retired range is never served
    }
  }

  Mode mode_;
  Perturb perturb_;
  bool poison_;
  uint32_t alternate_;
  bool alternate_stock_;
  uint64_t frames_ = 0;
  uint64_t frame_ = 0;
  std::vector<uint32_t> bases_;
  std::vector<Range> ranges_;
  uint64_t trip_loads_ = 0, trip_resolves_ = 0, trip_memexports_ = 0, trip_fetches_ = 0;
  uint64_t trip_mirrors_ = 0, failed_write_backs_ = 0;
  uint64_t guest_reloads_ = 0, stale_reloads_ = 0, drops_ = 0, write_backs_ = 0;
  uint64_t poison_fills_ = 0, compares_skipped_ = 0, compares_incomplete_ = 0;
  uint64_t cpu_rewrites_ = 0;
  uint64_t eviction_keeps_ = 0, saves_ = 0, serves_ = 0, holder_write_backs_ = 0;
  uint64_t teardown_write_backs_ = 0, written_back_loads_ = 0, layer_write_backs_ = 0;
};

// The steps of a walk over the guest memory [start, + length) in host pages of `page` bytes (a
// power of two: 4 KB, or 16 KB on some ARM hosts): from the host page holding `start`, each step
// clamped to the range, so that no step covers parts of two host pages (a CPU-written page then
// fails only its own step). f(step_start, step_length) for each; returns the steps.
template <typename F>
uint32_t PageSteps(uint32_t start, uint32_t length, uint32_t page, F&& f) {
  const uint64_t end = uint64_t(start) + length;
  uint32_t steps = 0;
  for (uint64_t p = uint64_t(start) & ~uint64_t(page - 1); p < end; p += page) {
    const uint64_t a = std::max<uint64_t>(p, start);
    const uint64_t b = std::min<uint64_t>(p + page, end);
    f(uint32_t(a), uint32_t(b - a));
    ++steps;
  }
  return steps;
}

// The texture cache's eviction walk (TextureCache::CompletedSubmissionUpdated), a template so that
// the unit test runs the code the cache runs, without a GPU. From the least recently used texture
// on: `stop(t)` ends the walk at t (the limits are met, the GPU may still use t, or t is younger
// than the soft limit's lifetime); `keep(t)` skips t and goes on to the next (the lease's Pinned
// texture); otherwise `evict(t)` destroys t. The next texture is read before t is kept or
// destroyed. The walk ends at the end of the list when the limits cannot be met. Returns the
// textures evicted.
template <typename T, typename Next, typename Stop, typename Keep, typename Evict>
uint32_t EvictionWalk(T* first, Next&& next_of, Stop&& stop, Keep&& keep, Evict&& evict) {
  uint32_t evicted = 0;
  T* texture = first;
  while (texture != nullptr) {
    if (stop(texture))
      break;
    T* const next = next_of(texture);
    if (keep(texture)) [[unlikely]] {
      texture = next;
      continue;
    }
    evict(texture);
    ++evicted;
    texture = next;
  }
  return evicted;
}

// Set by the Vulkan command processor when the switch is on, before its first draw, and cleared
// when it shuts down; null otherwise (and always on Direct3D 12).
inline State* active = nullptr;

}  // namespace rex::graphics::fh1_shadow_lease
