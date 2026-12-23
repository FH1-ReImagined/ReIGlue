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
//   loaded image and the lease differ (a once-a-minute line, and the first differences);
// - `keep`: the stock resolve still writes guest memory; the lease writes the texture and marks it
//   up to date, so it is not loaded again: exact for any reader of that memory;
// - `lease`: no dump and no copy; the destination is still marked resolved (its textures out of
//   date), then the lease writes the texture and marks it up to date. Guest memory keeps what it
//   held before, so every other access to it is counted (the tripwire): a run with one is not
//   valid. A readback copy of the range for the CPU (the "some" mode's first copy of a key) makes
//   the stock resolve run again right away, so the CPU gets the real bytes.
// A resolve is leased only to an address in `vulkan_shadow_lease_ranges` (default the car
// cascade, 1D295000; any of the four maps may be listed), and only when every guard below holds;
// a refusal is the stock resolve, counted by reason.
//
// This header is the part without the GPU (tests/fh1_shadow_lease_test.cpp); the Vulkan part is
// src/graphics/vulkan/fh1_shadow_lease.cpp. Off, `active` stays null and each place that tests
// it (a resolve, a texture load, a texture's destruction, a memory export) costs one test.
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
  bool resolve_into_textures = false;   // 1280 is on (it uses the same capture of textures)
  bool readback_every_resolve = false;  // vulkan_readback_resolve "fast" copies every resolve back
};

enum class Refusal : uint8_t {
  kShape,                // not a 1x D24S8 depth copy without a clear, 2D, with something to copy
  kScaled,               // draw resolution scale above 1
  kFractional,           // the fractional raster
  kSceneSurface,         // the scene surface test aid
  kTexturePacks,         // texture packs on
  kVrSecondEye,          // VR's second eye
  kResolveIntoTextures,  // resolve_into_current_textures on
  kReadbackFast,         // every resolve is copied back for the CPU
  kRectangle,            // the rectangle is not inside the destination's pitch and height
  kOwner,                // not one 1x D24S8 host render target owning all of the rectangle
  kNoTexture,            // keep/lease: no up-to-date texture of the range the lease can write
  kOtherTexture,         // lease: another up-to-date texture over the range needs the memory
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
      "readback fast",
      "rectangle",
      "owner",
      "no texture",
      "other texture",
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
    uint64_t leases = 0;  // keep/lease: textures written; verify: private writes
    uint64_t refusals[kRefusals] = {};
    uint64_t compares = 0, texels = 0, mismatches = 0;
    uint64_t perturbed = 0;  // verify with a perturbation: leases made wrong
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
  }
  // keep/lease: the lease wrote `texture` for a resolve of [start, + length).
  void Leased(int range, const void* texture, uint32_t start, uint32_t length, bool stale) {
    Range& r = ranges_[size_t(range)];
    ++r.leases;
    r.holder = texture;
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
    }
  }

  // Any other resolve (not a lease) wrote [start, + length): over a stale range, a tripwire hit.
  void OtherResolve(uint32_t start, uint32_t length) {
    for (const Range& r : ranges_) {
      if (r.stale && Overlaps(start, length, r.extent_start, r.extent_length))
        ++trip_resolves_;
    }
  }
  // A memory export wrote [start, + length) (length 0xFFFFFFFF: unknown, all of memory).
  void MemExport(uint32_t start, uint32_t length) {
    for (const Range& r : ranges_) {
      if (r.stale &&
          (length == 0xFFFFFFFFu || Overlaps(start, length, r.extent_start, r.extent_length))) {
        ++trip_memexports_;
      }
    }
  }
  // A texture is loaded from guest memory ([base_start, + base_length) and its mips). The holder
  // of a lease loaded again is a guest reload (in `lease` mode from memory the lease did not
  // write); any other texture over a stale range is a tripwire hit.
  void TextureLoading(const void* texture, uint32_t base_start, uint32_t base_length,
                      uint32_t mip_start, uint32_t mip_length) {
    for (Range& r : ranges_) {
      if (r.holder == texture && texture) {
        ++guest_reloads_;
        if (r.stale)
          ++stale_reloads_;
        r.holder = nullptr;
        continue;
      }
      if (r.stale && (Overlaps(base_start, base_length, r.extent_start, r.extent_length) ||
                      Overlaps(mip_start, mip_length, r.extent_start, r.extent_length))) {
        ++trip_loads_;
      }
    }
  }
  // A texture object is destroyed (evicted, or the cache cleared): a lease it held is dropped.
  void TextureGone(const void* texture) {
    for (Range& r : ranges_) {
      if (r.holder == texture && texture) {
        r.holder = nullptr;
        ++drops_;
      }
    }
  }
  // The device was lost: every lease is dropped.
  void DropAll() {
    for (Range& r : ranges_) {
      if (r.holder)
        ++drops_;
      r.holder = nullptr;
    }
  }
  // `lease`: the CPU asked for a copy of a leased range, so the stock resolve ran again.
  void WrittenBack(int range) {
    ++write_backs_;
    Range& r = ranges_[size_t(range)];
    r.stale = false;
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
  void Perturbed(int range) { ++ranges_[size_t(range)].perturbed; }

  // The tripwire's hits so far (0 for a valid `lease` run).
  uint64_t tripwire() const { return trip_loads_ + trip_resolves_ + trip_memexports_; }
  uint64_t trip_loads() const { return trip_loads_; }
  uint64_t trip_resolves() const { return trip_resolves_; }
  uint64_t trip_memexports() const { return trip_memexports_; }
  uint64_t guest_reloads() const { return guest_reloads_; }
  uint64_t stale_reloads() const { return stale_reloads_; }
  uint64_t drops() const { return drops_; }
  uint64_t write_backs() const { return write_backs_; }
  uint64_t poison_fills() const { return poison_fills_; }
  uint64_t compares_skipped() const { return compares_skipped_; }

  // Called by the texture cache right after a texture's load is recorded (verify compares it).
  virtual void TextureLoaded(void* /*texture*/) {}

  // The minute line (the counts since the last line, then remembered) and the totals line.
  std::string MinuteLine(double seconds) { return Line(seconds, true); }
  std::string TotalLine() {
    Snapshot zero;
    Snapshot now = Take();
    return Format("in all", 0.0, now, zero);
  }

 private:
  struct Snapshot {
    std::vector<std::array<uint64_t, 4 + kRefusals>> per_range;  // leases, compares, texels,
                                                                 // mismatches, refusals...
    uint64_t trip_loads = 0, trip_resolves = 0, trip_memexports = 0, guest_reloads = 0,
             stale_reloads = 0, drops = 0, write_backs = 0, poison_fills = 0, compares_skipped = 0;
  };
  Snapshot Take() const {
    Snapshot s;
    for (const Range& r : ranges_) {
      std::array<uint64_t, 4 + kRefusals> a{};
      a[0] = r.leases;
      a[1] = r.compares;
      a[2] = r.texels;
      a[3] = r.mismatches;
      for (size_t i = 0; i < kRefusals; ++i)
        a[4 + i] = r.refusals[i];
      s.per_range.push_back(a);
    }
    s.trip_loads = trip_loads_;
    s.trip_resolves = trip_resolves_;
    s.trip_memexports = trip_memexports_;
    s.guest_reloads = guest_reloads_;
    s.stale_reloads = stale_reloads_;
    s.drops = drops_;
    s.write_backs = write_backs_;
    s.poison_fills = poison_fills_;
    s.compares_skipped = compares_skipped_;
    return s;
  }
  std::string Format(const char* when, double seconds, const Snapshot& now,
                     const Snapshot& before) const {
    std::string text = std::string("Shadow lease (vulkan_shadow_lease ") + ModeName(mode_);
    if (perturb_ != Perturb::kNone)
      text += std::string(", perturbed ") + PerturbName(perturb_);
    if (poison_)
      text += ", poison";
    char part[256];
    if (alternate_) {
      std::snprintf(part, sizeof(part), ", alternating every %u frames", alternate_);
      text += part;
    }
    if (seconds > 0.0) {
      std::snprintf(part, sizeof(part), "), %s %.1f s:", when, seconds);
    } else {
      std::snprintf(part, sizeof(part), "), %s:", when);
    }
    text += part;
    for (size_t i = 0; i < now.per_range.size(); ++i) {
      const auto& a = now.per_range[i];
      const auto* b = i < before.per_range.size() ? &before.per_range[i] : nullptr;
      auto d = [&](size_t k) { return a[k] - (b ? (*b)[k] : 0); };
      std::snprintf(part, sizeof(part), " %08X: %llu leases", ranges_[i].base,
                    static_cast<unsigned long long>(d(0)));
      text += part;
      if (mode_ == Mode::kVerify) {
        std::snprintf(part, sizeof(part), ", %llu compares of %llu texels, %llu differ",
                      static_cast<unsigned long long>(d(1)), static_cast<unsigned long long>(d(2)),
                      static_cast<unsigned long long>(d(3)));
        text += part;
      }
      std::string refused;
      for (size_t k = 0; k < kRefusals; ++k) {
        if (!d(4 + k))
          continue;
        std::snprintf(part, sizeof(part), "%s%s %llu", refused.empty() ? "" : ", ",
                      RefusalName(Refusal(k)), static_cast<unsigned long long>(d(4 + k)));
        refused += part;
      }
      text += "; stock: " + (refused.empty() ? std::string("none") : refused) + ";";
    }
    std::snprintf(
        part, sizeof(part),
        " tripwire %llu (loads %llu, resolves %llu, memory exports %llu), reloads after a lease "
        "%llu (%llu from stale memory), dropped %llu, written back %llu",
        static_cast<unsigned long long>((now.trip_loads - before.trip_loads) +
                                        (now.trip_resolves - before.trip_resolves) +
                                        (now.trip_memexports - before.trip_memexports)),
        static_cast<unsigned long long>(now.trip_loads - before.trip_loads),
        static_cast<unsigned long long>(now.trip_resolves - before.trip_resolves),
        static_cast<unsigned long long>(now.trip_memexports - before.trip_memexports),
        static_cast<unsigned long long>(now.guest_reloads - before.guest_reloads),
        static_cast<unsigned long long>(now.stale_reloads - before.stale_reloads),
        static_cast<unsigned long long>(now.drops - before.drops),
        static_cast<unsigned long long>(now.write_backs - before.write_backs));
    text += part;
    if (poison_) {
      std::snprintf(part, sizeof(part), ", poison fills %llu",
                    static_cast<unsigned long long>(now.poison_fills - before.poison_fills));
      text += part;
    }
    if (mode_ == Mode::kVerify) {
      std::snprintf(
          part, sizeof(part), ", compares not made %llu",
          static_cast<unsigned long long>(now.compares_skipped - before.compares_skipped));
      text += part;
    }
    return text;
  }
  std::string Line(double seconds, bool remember) {
    Snapshot now = Take();
    std::string text = Format("in the last", seconds, now, line_);
    if (remember)
      line_ = now;
    return text;
  }

  Mode mode_;
  Perturb perturb_;
  bool poison_;
  uint32_t alternate_;
  bool alternate_stock_;
  uint64_t frames_ = 0;
  std::vector<uint32_t> bases_;
  std::vector<Range> ranges_;
  uint64_t trip_loads_ = 0, trip_resolves_ = 0, trip_memexports_ = 0;
  uint64_t guest_reloads_ = 0, stale_reloads_ = 0, drops_ = 0, write_backs_ = 0;
  uint64_t poison_fills_ = 0, compares_skipped_ = 0;
  Snapshot line_;
};

// Set by the Vulkan command processor when the switch is on, before its first draw, and cleared
// when it shuts down; null otherwise (and always on Direct3D 12).
inline State* active = nullptr;

}  // namespace rex::graphics::fh1_shadow_lease
