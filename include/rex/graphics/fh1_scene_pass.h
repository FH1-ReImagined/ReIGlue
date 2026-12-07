#pragma once
// FH1 native renderer R1 (patch 0690): the world scene drawn once into one host image with N
// samples, instead of three times into three EDRAM tiles for 4x MSAA. This header holds the parts
// without SDK types, for tests/fh1_scene_pass_test.cpp; the Vulkan side is
// src/graphics/vulkan/fh1_scene_surface.{h,cpp}.
//
// Test only for now (FORZA_TEST_SCENE_SURFACE=2|4, with the game's one-pass scene,
// scene_msaa=off): the game sends no marks yet, so the backend finds the scene by the pattern of
// its first draws (the clear-view pair, once per session; Scope) and ends it after its clearing
// colour resolve. With the variable unset nothing here runs.
//
// The one-pass scene (measured): a 1280x720 1x surface, colour at EDRAM tile 0 in 7e3 (guest
// formats 3 and 12, one storage format), depth at tile 720 in D24FS8. Its first two draws are two
// identical clear-view rectangles: D3D clears the 1x surface through a half-pitch 4x view (pitch
// 640, 4x, the same bases), window-space rectangle lists writing depth with ALWAYS. Its two
// resolves are depth (source 4, no clear) then colour (source 0, clearing colour and depth), both
// of the whole surface. After them the post chain binds the same 1x layout again.
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace rex::graphics::fh1_scene_pass {

// Guest register values used here (rex/graphics/xenos.h; fh1_scene_surface.cpp checks them).
constexpr uint32_t kMsaa1X = 0, kMsaa2X = 1, kMsaa4X = 2;
constexpr uint32_t kColorFormat7e3 = 3;  // k_2_10_10_10_FLOAT, the storage format of 3 and 12
constexpr uint32_t kDepthFormatD24FS8 = 1;
constexpr uint32_t kCompareAlways = 7;
constexpr uint32_t kPrimitiveRectangleList = 8;
constexpr uint32_t kEdramModeColorDepth = 4;
constexpr uint32_t kSampleSelect0 = 0, kSampleSelect01 = 4, kSampleSelect0123 = 6;
constexpr uint32_t kEdramTiles = 2048;
constexpr uint32_t kTileWidthSamples = 80, kTileHeightSamples = 16;

// The scene's surface.
constexpr uint32_t kWidth = 1280, kHeight = 720;
constexpr uint32_t kSurfacePitch = 1280;
constexpr uint32_t kClearViewPitch = 640;
constexpr uint32_t kColorBase = 0, kDepthBase = 720;

// What a draw binds and does, from its registers.
struct DrawFields {
  uint32_t surface_pitch = 0;         // RB_SURFACE_INFO
  uint32_t msaa = 0;                  // RB_SURFACE_INFO (kMsaa*)
  uint32_t color_base = 0;            // RB_COLOR_INFO (render target 0)
  uint32_t color_storage_format = 0;  // its format's storage format
  uint32_t depth_base = 0;            // RB_DEPTH_INFO
  uint32_t depth_format = 0;
  uint32_t edram_mode = 0;            // RB_MODECONTROL
  uint32_t primitive_type = 0;        // VGT_DRAW_INITIATOR
  bool window_space_xy = false;       // PA_CL_VTE_CNTL vtx_xy_fmt
  bool z_enable = false, z_write = false, stencil_enable = false;  // RB_DEPTHCONTROL
  uint32_t z_function = 0;
  uint32_t color_mask = 0;            // RB_COLOR_MASK, all four render targets
};

enum class Binding : uint8_t {
  kOther,
  kSignature,  // the scene's 1x surface
  kClearView,  // the half-pitch 4x view of it
};

inline bool OnSceneBases(const DrawFields& f) {
  return f.color_base == kColorBase && f.depth_base == kDepthBase &&
         f.color_storage_format == kColorFormat7e3 && f.depth_format == kDepthFormatD24FS8;
}

// By fields, not register words: the colour format's storage format (3 and 12 alike); exp bias and
// the other render targets' registers are not compared.
inline Binding Classify(const DrawFields& f) {
  if (!OnSceneBases(f)) {
    return Binding::kOther;
  }
  if (f.surface_pitch == kSurfacePitch && f.msaa == kMsaa1X) {
    return Binding::kSignature;
  }
  if (f.surface_pitch == kClearViewPitch && f.msaa == kMsaa4X) {
    return Binding::kClearView;
  }
  return Binding::kOther;
}

// The draw the scene opens with.
inline bool IsClearViewDraw(const DrawFields& f) {
  return Classify(f) == Binding::kClearView && f.edram_mode == kEdramModeColorDepth &&
         f.primitive_type == kPrimitiveRectangleList && f.window_space_xy && f.z_enable &&
         f.z_write && f.z_function == kCompareAlways;
}

// A draw that writes neither colour nor depth nor stencil (it may still be counted by an
// occlusion query).
inline bool HasNoTarget(const DrawFields& f) {
  return (f.edram_mode != kEdramModeColorDepth || !f.color_mask) && !f.z_enable &&
         !f.stencil_enable;
}

enum class State : uint8_t {
  kIdle,      // no scene in this frame yet
  kActive,    // from the opening clear view: the scene's draws go to the image
  kResolved,  // after the clearing colour resolve (and the hand-off)
  kDone,      // the scene is over until the frame ends
};

enum class Fault : uint8_t {
  kNone,
  kNotRouted,               // a draw in an active scope with another binding (stock path)
  kExtraColorTargets,       // a routed draw writing render targets 1-3 (they are not routed)
  kNotAtOrigin,             // a scene resolve not of the whole surface (skipped)
  kResolvedSignatureDraw,   // a draw to the scene's surface after its last resolve
  kAtSwap,                  // a scope still open at the frame's end
  kImage,                   // the image (the frame stays stock) or, at a hand-off, a 1x target
                            // could not be made (the scope stays open)
  kCount,
};

inline const char* FaultName(Fault fault) {
  switch (fault) {
    case Fault::kNotRouted: return "not routed in a scope";
    case Fault::kExtraColorTargets: return "extra colour targets";
    case Fault::kNotAtOrigin: return "not at the origin";
    case Fault::kResolvedSignatureDraw: return "signature draws in Resolved";
    case Fault::kAtSwap: return "at the swap";
    case Fault::kImage: return "image or 1x target not made";
    default: return "none";
  }
}
inline const char* FaultColumn(Fault fault) {
  switch (fault) {
    case Fault::kNotRouted: return "ss_f_not_routed";
    case Fault::kExtraColorTargets: return "ss_f_extra_rt";
    case Fault::kNotAtOrigin: return "ss_f_not_at_origin";
    case Fault::kResolvedSignatureDraw: return "ss_f_resolved_draw";
    case Fault::kAtSwap: return "ss_f_at_swap";
    case Fault::kImage: return "ss_f_image";
    default: return "ss_f_none";
  }
}

// What a draw does in the scope.
struct Route {
  bool routed = false;      // to the image
  bool clear_view = false;  // drawn on the image at twice its coordinates
  bool no_target = false;   // routed because it writes nothing (stays in the image's render pass)
  bool opened = false;      // this draw opened the scope
  Fault fault = Fault::kNone;
};

// The scope of the test switch: opened at the frame's first clear-view draw on the scene's bases,
// Resolved at the scene's clearing colour resolve, ended by the first draw after it, never
// reopened before the swap.
//
// Armed once per session: the scene's own pattern is two clear views in a row. The post chain,
// which runs after the scene in every frame, binds the same bases with one clear view, then a
// 320x192 render whose clearing colour resolve covers only 320x192, colour only, then a mip
// chain on the 1x surface (measured); at start-up the game runs it once with no scene before
// it. Until the pair has been seen, a clear view stays stock and the scope opens at a second one
// right after it (it clears the image as the first would have); after that the scope opens at
// the first clear view of each frame. So a later frame that ran the post chain without the
// scene would open a scope at the post chain's single clear view: not seen on any measured
// route, and the acceptance checks for it (2 clear views in every scoped frame after the
// arming one). PR 1b's PASS_BEGIN replaces the pattern.
class Scope {
 public:
  State state() const { return state_; }
  bool active() const { return state_ == State::kActive; }
  bool armed() const { return armed_; }

  Route OnDraw(const DrawFields& f) {
    Route route;
    switch (state_) {
      case State::kDone:
        return route;
      case State::kResolved:
        // The first draw after the clearing colour resolve ends the scope. The post chain opens
        // with the clear view; a draw to the scene's 1x surface here would write EDRAM the scene
        // was handed off to.
        state_ = State::kDone;
        if (Classify(f) == Binding::kSignature && !HasNoTarget(f)) {
          route.fault = Fault::kResolvedSignatureDraw;
        }
        return route;
      case State::kIdle:
        if (!IsClearViewDraw(f)) {
          pending_clear_view_ = false;
          return route;
        }
        if (!armed_ && !pending_clear_view_) {
          // Not armed yet: this clear view goes to the stock path, the next draw decides.
          pending_clear_view_ = true;
          return route;
        }
        pending_clear_view_ = false;
        armed_ = true;
        state_ = State::kActive;
        route.opened = true;
        break;
      case State::kActive:
        break;
    }
    const Binding binding = Classify(f);
    if (binding != Binding::kOther) {
      route.routed = true;
      route.clear_view = binding == Binding::kClearView;
    } else if (HasNoTarget(f)) {
      route.routed = true;
      route.no_target = true;
    } else {
      route.fault = Fault::kNotRouted;
    }
    return route;
  }

  // Whether a resolve made now is the scene's (taken from the image): in an active scope, of the
  // signature's colour 0 or its depth.
  bool TakesResolve(const DrawFields& f, bool is_depth, uint32_t copy_source) const {
    return state_ == State::kActive && Classify(f) == Binding::kSignature &&
           (is_depth || copy_source == 0);
  }

  // After the scene's clearing colour resolve and its hand-off.
  void OnClearingColorResolve() {
    if (state_ == State::kActive) {
      state_ = State::kResolved;
    }
  }

  // The scope cannot go on this frame (the image could not be made).
  void Abort() { state_ = State::kDone; }

  // The frame's end. Returns whether a scope was still active (no clearing colour resolve).
  bool OnSwap() {
    const bool open = state_ == State::kActive;
    state_ = State::kIdle;
    pending_clear_view_ = false;
    return open;
  }

 private:
  State state_ = State::kIdle;
  bool armed_ = false;               // the scene's clear-view pair seen once
  bool pending_clear_view_ = false;  // not armed: the last draw was a stock clear view
};

// The scene's clearing colour resolve ends it: the hand-off first (the scene's 1x targets made if
// missing, owning its EDRAM ranges, cleared with the resolve's values), and the scope Resolved only
// once that completed. A failed hand-off (a 1x target could not be made) fails the resolve and
// leaves the scope active: the draws after it stay on the image, and the next clearing colour
// resolve of the 1x surface in the frame, or the swap, hands off again (a fault either way). In
// the game's order that resolve is not the scene's: in free roam it is the post chain's 320x192
// colour-only one (which clears only that rectangle; its next draw on the 1x surface then counts
// a signature draw in Resolved), in photo mode the held copy's whole-surface one.
template <typename HandOff>
inline bool EndAtClearingColorResolve(Scope& scope, HandOff&& hand_off) {
  if (!hand_off()) {
    return false;
  }
  scope.OnClearingColorResolve();
  return true;
}

// FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF=<n>: every n-th hand-off at a clearing colour resolve
// fails as a 1x target that could not be made would (n from 1; anything else off).
inline uint32_t ParseFailEvery(const char* text) {
  if (!text || !*text) {
    return 0;
  }
  char* end = nullptr;
  const unsigned long every = std::strtoul(text, &end, 10);
  if (*end || every == 0 || every > 0xFFFFFFFFul || *text == '-' || *text == '+') {
    return 0;
  }
  return uint32_t(every);
}
// Whether the `attempt`-th hand-off (from 1) is one of them.
inline bool FailsHandOff(uint32_t every, uint64_t attempt) { return every && attempt % every == 0; }

// The resolve in bands: each band is one tile's share of the scene (4x: rows 0-255, 256-511,
// 512-719; 2x: one band of all 720 rows), so the stock dump and copy shaders see exactly a tile's
// resolve: the band's samples are dumped into the EDRAM buffer as a tile's render target would be,
// then copied with the tile's own EDRAM layout (N samples, pitch 32 tiles at 4x, 16 at 2x).
struct Band {
  uint32_t first_row = 0;    // in the image and in the destination
  uint32_t rows = 0;
  uint32_t first_tile = 0;   // the dump's dispatch_first_tile: the band's first tile in the image,
                             // not wrapped (the dump wraps only the EDRAM address)
  uint32_t edram_base = 0;   // where that is in the EDRAM (the copy's base): first_tile wrapped
  uint32_t rows_tiles = 0;   // tile rows the dump covers
};

inline uint32_t SamplesLog2(uint32_t samples) { return samples >= 4 ? 2 : (samples >= 2 ? 1 : 0); }
// The guest MSAA value of a sample count.
inline uint32_t GuestMsaa(uint32_t samples) {
  return samples >= 4 ? kMsaa4X : (samples >= 2 ? kMsaa2X : kMsaa1X);
}
// EDRAM tiles across: 2 samples across a pixel at 4x, 1 at 2x and 1x.
inline uint32_t PitchTiles(uint32_t samples) {
  return (kWidth << (samples >= 4 ? 1 : 0)) / kTileWidthSamples;
}
// Sample rows a pixel row: 2 at 2x and 4x.
inline uint32_t SampleRowsPerRow(uint32_t samples) { return samples >= 2 ? 2 : 1; }
inline uint32_t BandRows(uint32_t samples) { return samples >= 4 ? 256 : kHeight; }

// The bands of a resolve of `height` rows from the top (at most kHeight). Returns their count.
inline uint32_t GetBands(uint32_t samples, uint32_t height, Band* bands_out /* [3] */) {
  const uint32_t pitch = PitchTiles(samples);
  const uint32_t per_row = SampleRowsPerRow(samples);
  const uint32_t band_rows = BandRows(samples);
  if (height > kHeight) {
    height = kHeight;
  }
  uint32_t count = 0;
  for (uint32_t r0 = 0; r0 < height && count < 3; r0 += band_rows) {
    const uint32_t r1 = r0 + band_rows < height ? r0 + band_rows : height;
    Band& band = bands_out[count++];
    band.first_row = r0;
    band.rows = r1 - r0;
    band.first_tile = (r0 * per_row / kTileHeightSamples) * pitch;
    band.edram_base = band.first_tile & (kEdramTiles - 1);
    band.rows_tiles = ((r1 - r0) * per_row + kTileHeightSamples - 1) / kTileHeightSamples;
  }
  return count;
}

// The samples a resolve averages: what the tiles' resolves use for colour (all four at 4x, the
// two at 2x), one sample for depth (as the stock path does at any count).
inline uint32_t ColorSampleSelect(uint32_t samples) {
  return samples >= 4 ? kSampleSelect0123 : (samples >= 2 ? kSampleSelect01 : kSampleSelect0);
}
constexpr uint32_t kDepthSampleSelect = kSampleSelect0;

// A band's copy, as the stock resolve info (draw_util::GetResolveInfo) has it for that tile's own
// resolve: the destination base moved to the band's first row (the game moves each tile's base
// that way), the copy at row offset 0 of it, and the band's range of the destination.
struct BandDest {
  uint32_t copy_dest_base = 0;
  uint32_t offset_y_div_8 = 0;  // copy_dest_coordinate_info
  uint32_t extent_start = 0;
  uint32_t extent_length = 0;
  uint32_t height_div_8 = 0;
};
// For a resolve of the whole surface (at the origin, `width` pixels) to the 2D tiled texture at
// `texture_base`. `y_granularity_log2` is the destination's tiled base granularity in rows; the
// three functions are its tiled address math for the destination's pitch and bytes a pixel
// (texture_util::GetTiledOffset2D, GetTiledAddressLowerBound2D, GetTiledAddressUpperBound2D), so
// the fh1.scene_band test runs this with the SDK's own.
template <typename Offset, typename Lower, typename Upper>
inline BandDest GetBandDest(const Band& b, uint32_t texture_base, uint32_t width,
                            uint32_t y_granularity_log2, Offset tiled_offset, Lower lower_bound,
                            Upper upper_bound) {
  const uint32_t y_mask = (UINT32_C(1) << y_granularity_log2) - 1;
  const uint32_t r0 = b.first_row, r1 = b.first_row + b.rows;
  BandDest d;
  d.copy_dest_base = texture_base + uint32_t(tiled_offset(0, r0 & ~y_mask));
  d.offset_y_div_8 = (r0 & y_mask) >> 3;
  d.extent_start = texture_base + lower_bound(0, r0);
  d.extent_length = texture_base + upper_bound(width, r1) - d.extent_start;
  d.height_div_8 = b.rows >> 3;
  return d;
}

// The band's EDRAM layout for the copy: N samples, the image's pitch, the band's wrapped base
// (where the dump wrote it), the select table.
struct BandEdram {
  uint32_t msaa = 0;  // guest value (kMsaa*)
  uint32_t pitch_tiles = 0;
  uint32_t base_tiles = 0;
  uint32_t sample_select = 0;
};
inline BandEdram GetBandEdram(uint32_t samples, const Band& b, bool is_depth) {
  BandEdram e;
  e.msaa = GuestMsaa(samples);
  e.pitch_tiles = PitchTiles(samples);
  e.base_tiles = b.edram_base;
  e.sample_select = is_depth ? kDepthSampleSelect : ColorSampleSelect(samples);
  return e;
}

// Render passes begun on the image inside a scope, by what ended the one before.
enum class PassCause : uint8_t {
  kFirst,       // the scope's first
  kQueryBegin,  // an occlusion query began since the last routed draw
  kQueryEnd,    // one ended
  kResolve,     // a resolve
  kOther,       // texture loads and copies, compute passes, barriers
  kCount,
};
inline const char* PassCauseColumn(PassCause cause) {
  switch (cause) {
    case PassCause::kFirst: return "ss_rp_first";
    case PassCause::kQueryBegin: return "ss_rp_query_begin";
    case PassCause::kQueryEnd: return "ss_rp_query_end";
    case PassCause::kResolve: return "ss_rp_resolve";
    default: return "ss_rp_other";
  }
}
// From the active query (valid, its host index) at the last routed draw and now, and whether a
// resolve ran since.
inline PassCause GetPassCause(bool first, bool query_was_open, uint32_t query_was,
                              bool query_open, uint32_t query_now, bool resolved_since) {
  if (first) {
    return PassCause::kFirst;
  }
  if (query_open && (!query_was_open || query_now != query_was)) {
    return PassCause::kQueryBegin;
  }
  if (query_was_open && !query_open) {
    return PassCause::kQueryEnd;
  }
  if (resolved_since) {
    return PassCause::kResolve;
  }
  return PassCause::kOther;
}

// Why the image was freed.
enum class FreeCause : uint8_t { kTrim, kClearCache, kShutdown, kCount };
inline const char* FreeCauseColumn(FreeCause cause) {
  switch (cause) {
    case FreeCause::kTrim: return "ss_free_trim";
    case FreeCause::kClearCache: return "ss_free_clear_cache";
    default: return "ss_free_shutdown";
  }
}

// FH1_NATIVE_PASS_PERTURB=drop|shift|zbias[:N]: one routed draw of every scope (the N-th, from 0,
// clear views counted; 200 when N is not given) is dropped, moved one pixel right, or has its depth
// moved by two units of 24 bits. For the picture test, which must fail under each.
enum class Perturb : uint8_t { kNone, kDrop, kShift, kZBias };
struct PerturbSpec {
  Perturb kind = Perturb::kNone;
  uint32_t draw = 200;
};
inline bool ParsePerturb(const char* text, PerturbSpec& spec_out) {
  spec_out = PerturbSpec();
  if (!text || !*text) {
    return true;
  }
  const char* colon = std::strchr(text, ':');
  const size_t length = colon ? size_t(colon - text) : std::strlen(text);
  if (length == 4 && !std::strncmp(text, "drop", 4)) {
    spec_out.kind = Perturb::kDrop;
  } else if (length == 5 && !std::strncmp(text, "shift", 5)) {
    spec_out.kind = Perturb::kShift;
  } else if (length == 5 && !std::strncmp(text, "zbias", 5)) {
    spec_out.kind = Perturb::kZBias;
  } else {
    return false;
  }
  if (colon) {
    char* end = nullptr;
    const unsigned long draw = std::strtoul(colon + 1, &end, 10);
    if (end == colon + 1 || *end || draw > 0xFFFFFFFFul) {
      spec_out = PerturbSpec();
      return false;
    }
    spec_out.draw = uint32_t(draw);
  }
  return true;
}
// Two units of 24-bit depth.
constexpr float kZBiasPerturbation = 2.0f / 16777216.0f;

// FORZA_TEST_SCENE_SURFACE: 2 or 4, anything else off.
inline uint32_t ParseSamples(const char* text) {
  if (!text || !*text) {
    return 0;
  }
  if (!std::strcmp(text, "4")) {
    return 4;
  }
  if (!std::strcmp(text, "2")) {
    return 2;
  }
  return 0;
}

// Counters since the start (the log line) and of the open frame (the frame cost CSV).
struct Counters {
  uint64_t frames = 0;
  uint64_t scopes = 0;
  uint64_t routed_draws = 0;
  uint64_t clear_view_draws = 0;
  uint64_t no_target_draws = 0;
  uint64_t render_passes[size_t(PassCause::kCount)] = {};
  uint64_t resolves = 0;
  uint64_t bands = 0;
  uint64_t hand_offs = 0;
  uint64_t faults[size_t(Fault::kCount)] = {};
  uint64_t frees[size_t(FreeCause::kCount)] = {};
  uint64_t perturbed = 0;

  uint64_t render_passes_total() const {
    uint64_t total = 0;
    for (uint64_t n : render_passes) {
      total += n;
    }
    return total;
  }
  uint64_t faults_total() const {
    uint64_t total = 0;
    for (size_t i = 1; i < size_t(Fault::kCount); ++i) {
      total += faults[i];
    }
    return total;
  }
  void Add(const Counters& o) {
    frames += o.frames;
    scopes += o.scopes;
    routed_draws += o.routed_draws;
    clear_view_draws += o.clear_view_draws;
    no_target_draws += o.no_target_draws;
    for (size_t i = 0; i < size_t(PassCause::kCount); ++i) render_passes[i] += o.render_passes[i];
    resolves += o.resolves;
    bands += o.bands;
    hand_offs += o.hand_offs;
    for (size_t i = 0; i < size_t(Fault::kCount); ++i) faults[i] += o.faults[i];
    for (size_t i = 0; i < size_t(FreeCause::kCount); ++i) frees[i] += o.frees[i];
    perturbed += o.perturbed;
  }
};

}  // namespace rex::graphics::fh1_scene_pass
