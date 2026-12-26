#pragma once
// FH1 native renderer R1 (patch 0690): the world scene drawn once into one host image with N
// samples, instead of three times into three EDRAM tiles for 4x MSAA. This header holds the parts
// without SDK types, for tests/fh1_scene_pass_test.cpp; the Vulkan side is
// src/graphics/vulkan/fh1_scene_surface.{h,cpp}.
//
// Two ways a scope is found. The game's marks (0691; fh1_host_packet.h kOpScenePassBegin and
// kOpScenePassEnd, sent around every world scene by a game that knows them): a scope begins at
// PASS_BEGIN, is granted when the game drew the scene one-pass for the image and the backend is
// capable, and must then keep the contract of MarkedScope. Without marks, the test switch
// (FORZA_TEST_SCENE_SURFACE=2|4, with the game's one-pass scene, scene_msaa=off) finds the scene by
// the pattern of its first draws (the clear-view pair, once per session; Scope) and ends it after
// its clearing colour resolve; with the switch set, the first mark moves the session to the marks.
// With no mark and the variable unset nothing here runs.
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

#include <rex/graphics/fh1_host_packet.h>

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
// arming one). The game's marks replace the pattern (MarkedScope, 0691).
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
template <typename ScopeType, typename HandOff>
inline bool EndAtClearingColorResolve(ScopeType& scope, HandOff&& hand_off) {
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
// kSamples (0691): a granted scene asked for another sample count.
enum class FreeCause : uint8_t { kTrim, kClearCache, kShutdown, kSamples, kCount };
inline const char* FreeCauseColumn(FreeCause cause) {
  switch (cause) {
    case FreeCause::kTrim: return "ss_free_trim";
    case FreeCause::kClearCache: return "ss_free_clear_cache";
    case FreeCause::kSamples:
      return "ss_free_samples";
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
  // 0691 (the marks, the forced faults and the re-arm).
  uint64_t marks_begin = 0;       // PASS_BEGIN handled
  uint64_t marks_end = 0;         // PASS_END handled
  uint64_t probe_scopes = 0;      // scenes the game did not lower (kScenePassProbe)
  uint64_t refused_scopes = 0;    // lowered scenes refused while the capability bit was clear
  uint64_t f2 = 0, f3 = 0;        // faults (also counted by kind in `faults` where one fits)
  uint64_t torn = 0;              // scopes whose first draw is the other stream's
  uint64_t query_span = 0;        // an occlusion query open at a PASS_BEGIN or PASS_END
  uint64_t tile_order_reads = 0;  // routed draws of a WorldRender/WorldDepth reader with b133 set
  uint64_t stock_in_scope = 0;    // draws of another binding in an active scope, outside its EDRAM
  uint64_t empty_scopes = 0;      // granted scopes ended without a draw
  uint64_t unended = 0;           // probe or refused scopes still open at the swap or a new begin
  uint64_t serial_mismatch = 0;   // a PASS_END whose serial is not the open scope's, or none open
  uint64_t holds_begun = 0, rearms = 0, frames_held = 0;
  uint64_t new_image_clears = 0;  // a new image cleared at its first routed draw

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
    marks_begin += o.marks_begin;
    marks_end += o.marks_end;
    probe_scopes += o.probe_scopes;
    refused_scopes += o.refused_scopes;
    f2 += o.f2;
    f3 += o.f3;
    torn += o.torn;
    query_span += o.query_span;
    tile_order_reads += o.tile_order_reads;
    stock_in_scope += o.stock_in_scope;
    empty_scopes += o.empty_scopes;
    unended += o.unended;
    serial_mismatch += o.serial_mismatch;
    holds_begun += o.holds_begun;
    rearms += o.rearms;
    frames_held += o.frames_held;
    new_image_clears += o.new_image_clears;
  }
};

// ---------------------------------------------------------------------------------------------
// 0691: the game's marks, the contract of a granted scope, its faults, the re-arm and the
// feedback word (fh1_host_packet.h kOpScenePassBegin, kOpScenePassEnd, kFeedback*).
//
// F2 (late refusal): a granted scope refused at its first draw; the whole frame is the stock
// one-pass frame at 1x. F3: a fault inside a granted scope; the frame finishes on the image. Either
// clears the capability bit and starts a hold (Holds). A scene the game lowered while the bit was
// already clear (it latched it before it could read the word) is refused without a new fault
// (refused_scopes): those are the frames a late refusal shows without MSAA.

// Why a scene is not (or no longer) on the image: the feedback word's reason (6 bits), and a
// fault's reason. Codes 1-15 are static causes of the capability bit, 16-31 F2, 32-63 F3.
enum class Reason : uint8_t {
  kNone = 0,
  kStaticPath = 1,     // not the host render target path (FSI)
  kStaticScale = 2,    // a render scale other than 1
  kStaticSplit = 3,    // the scene/HUD split (upscalers, native HUD)
  kStaticVr = 4,       // VR stereo
  kStaticSamples = 5,  // the samples asked are not 2 or 4
  kStaticMark = 6,     // the mark asks for another kind, scenario drawn or size
  kF2Image = 16,       // the image could not be made
  kF2FirstDraw = 17,   // the first draw is not the clear view
  kF2Layout = 18,   // the first draw binds the scene's colour in another layout (2x, tiles, split)
  kF2Forced = 19,   // FORZA_TEST_SCENE_SURFACE_FAULT=f2:<n>
  kF3Overlap = 32,  // another binding inside the scene's EDRAM in an active scope
  kF3ExtraTargets = 33,       // a routed draw writes colour targets 1-3
  kF3NotAtOrigin = 34,        // a scene resolve not of the whole surface
  kF3ResolvedDraw = 35,       // a draw to the scene's surface after its clearing colour resolve
  kF3NoClearingResolve = 36,  // PASS_END before the clearing colour resolve
  kF3NoPassEnd = 37,          // the swap (or the next PASS_BEGIN) before PASS_END
  kF3Ledger = 38,             // the pass ledger's segments disagree with the scope
  kF3HandOff = 39,            // a 1x target of the hand-off could not be made
  kF3Forced = 40,             // FORZA_TEST_SCENE_SURFACE_FAULT=f3:<n>
};
constexpr uint32_t kReasonCount = 64;

enum class FaultKind : uint8_t { kNone, kF2, kF3 };

inline const char* ReasonName(Reason reason) {
  switch (reason) {
    case Reason::kNone:
      return "none";
    case Reason::kStaticPath:
      return "not the host render target path";
    case Reason::kStaticScale:
      return "render scale not 1";
    case Reason::kStaticSplit:
      return "the scene/HUD split";
    case Reason::kStaticVr:
      return "VR stereo";
    case Reason::kStaticSamples:
      return "samples not 2 or 4";
    case Reason::kStaticMark:
      return "the mark asks for another scene";
    case Reason::kF2Image:
      return "F2 image not made";
    case Reason::kF2FirstDraw:
      return "F2 first draw not the clear view";
    case Reason::kF2Layout:
      return "F2 first draw in another layout";
    case Reason::kF2Forced:
      return "F2 forced";
    case Reason::kF3Overlap:
      return "F3 other binding in the scene's EDRAM";
    case Reason::kF3ExtraTargets:
      return "F3 colour targets 1-3 written";
    case Reason::kF3NotAtOrigin:
      return "F3 resolve not at the origin";
    case Reason::kF3ResolvedDraw:
      return "F3 signature draw in Resolved";
    case Reason::kF3NoClearingResolve:
      return "F3 PASS_END before the clearing colour resolve";
    case Reason::kF3NoPassEnd:
      return "F3 no PASS_END before the swap";
    case Reason::kF3Ledger:
      return "F3 pass ledger disagrees";
    case Reason::kF3HandOff:
      return "F3 hand-off target not made";
    case Reason::kF3Forced:
      return "F3 forced";
  }
  return "?";
}

// The PR 1a fault column (Counters::faults) a fault also counts in, so that "every ss_f_* 0" keeps
// its meaning with the marks.
inline Fault FaultColumnOf(Reason reason) {
  switch (reason) {
    case Reason::kF2Image:
    case Reason::kF3HandOff:
      return Fault::kImage;
    case Reason::kF3Overlap:
      return Fault::kNotRouted;
    case Reason::kF3ExtraTargets:
      return Fault::kExtraColorTargets;
    case Reason::kF3NotAtOrigin:
      return Fault::kNotAtOrigin;
    case Reason::kF3ResolvedDraw:
      return Fault::kResolvedSignatureDraw;
    case Reason::kF3NoPassEnd:
      return Fault::kAtSwap;
    default:
      return Fault::kNone;
  }
}

inline uint32_t FeedbackWord(bool capable, bool hold, Reason last, uint32_t serial) {
  namespace h = fh1_host;
  return (capable ? h::kFeedbackCapable : 0u) | (hold ? h::kFeedbackHold : 0u) |
         (uint32_t(last) & h::kFeedbackReasonMask) << h::kFeedbackReasonShift |
         (serial & h::kFeedbackSerialMask) << h::kFeedbackSerialShift;
}

// A PASS_BEGIN's words.
struct BeginMark {
  uint32_t serial = 0, kind = 0, flags = 0, scenario_asked = 0, scenario_drawn = 0, samples = 0,
           width = 0, height = 0, feedback = 0;
  bool surface() const { return (flags & fh1_host::kScenePassSurface) != 0; }
};
inline bool ParseBegin(const uint32_t* words, uint32_t count, BeginMark& out) {
  out = BeginMark();
  if (count < fh1_host::kScenePassBeginWords || words[1] != fh1_host::kOpScenePassBegin) {
    return false;
  }
  out.serial = words[2];
  out.kind = words[3];
  out.flags = words[4];
  out.scenario_asked = words[5];
  out.scenario_drawn = words[6];
  out.samples = words[7];
  out.width = words[8];
  out.height = words[9];
  out.feedback = words[10];
  return true;
}
// What a lowered scene must be for the image: the world scene drawn one-pass (scenario 2),
// 1280x720, 2 or 4 samples (`samples`: the mark's, or the test switch's in its place).
inline Reason MarkRefusal(const BeginMark& m, uint32_t samples) {
  if (m.kind != fh1_host::kScenePassKindScene || m.scenario_drawn != 2 || m.width != kWidth ||
      m.height != kHeight) {
    return Reason::kStaticMark;
  }
  if (samples != 2 && samples != 4) {
    return Reason::kStaticSamples;
  }
  return Reason::kNone;
}

// The decision at a PASS_BEGIN. `static_reason`: the first static cause that holds now (kNone:
// none); `held`: a hold is active (or the session is stuck); `told_capable`: the last feedback word
// written said capable (the game may lower only then).
struct Grant {
  bool granted = false;
  FaultKind fault = FaultKind::kNone;
  Reason reason = Reason::kNone;  // why not granted (kNone for a probe)
};
inline Grant DecideGrant(const BeginMark& m, uint32_t samples, Reason static_reason, bool held,
                         bool told_capable) {
  Grant g;
  if (!m.surface()) {
    return g;  // a probe: the game did not lower this scene
  }
  const Reason reason = static_reason != Reason::kNone ? static_reason : MarkRefusal(m, samples);
  if (reason == Reason::kNone && !held) {
    g.granted = true;
    return g;
  }
  g.reason = reason;
  // Lowered against a bit that said capable: an F2 (a static cause the game asked against). In a
  // hold, or after the bit was cleared, the game had latched it before it could know.
  if (reason != Reason::kNone && !held && told_capable) {
    g.fault = FaultKind::kF2;
  }
  return g;
}

// The re-arm: an F2 or F3 starts a hold of the capability bit, 300 frames for the first fault of
// its reason in the session, doubled each time that reason repeats (300, 600, 1200); the 4th fault
// of one reason keeps the bit clear for the rest of the session. Holds never overlap: a fault
// while the bit is already clear (a hold active, or stuck) begins no hold and is no repeat: one bad
// scope can fault at many draws, and the frames the game latched before it could read the bit are
// not new faults. `frame` counts the frames the backend has ended (the swaps), so the frame being
// recorded is `frame`.
class Holds {
 public:
  static constexpr uint32_t kFrames = 300;
  static constexpr uint32_t kStickAt = 4;
  static constexpr uint32_t kInHold = UINT32_MAX;

  // Returns the hold's length in frames, 0 when the reason is stuck from now on, kInHold when the
  // bit was already clear (counted in faults_in_hold only).
  uint32_t Fault(Reason reason, uint64_t frame) {
    if (held(frame)) {
      ++faults_in_hold_;
      return kInHold;
    }
    uint32_t& n = faults_[uint32_t(reason) % kReasonCount];
    if (n < 0xFFFFu) {
      ++n;
    }
    if (n >= kStickAt) {
      if (!stuck_) {
        stuck_ = true;
        stuck_reason_ = reason;
        newly_stuck_ = true;
      }
      return 0;
    }
    const uint32_t frames = kFrames << (n - 1);
    ++holds_begun_;
    // Not held, so hold_end_ <= frame: the new hold always ends later.
    hold_end_ = frame + frames;
    hold_reason_ = reason;
    return frames;
  }
  bool held(uint64_t frame) const { return stuck_ || frame < hold_end_; }
  bool stuck() const { return stuck_; }
  Reason stuck_reason() const { return stuck_reason_; }
  Reason hold_reason() const { return stuck_ ? stuck_reason_ : hold_reason_; }
  // Whether the session got stuck since the last call (to log it once).
  bool TakeNewlyStuck() {
    const bool n = newly_stuck_;
    newly_stuck_ = false;
    return n;
  }
  uint32_t faults(Reason reason) const { return faults_[uint32_t(reason) % kReasonCount]; }
  uint64_t holds_begun() const { return holds_begun_; }
  uint64_t faults_in_hold() const { return faults_in_hold_; }
  uint64_t rearms() const { return rearms_; }
  uint64_t frames_held() const { return frames_held_; }
  // Frame `frame` ended: counted when it was held. Returns true when the hold ends with it (the
  // next frame is capable again: the re-arm).
  bool OnFrameEnd(uint64_t frame) {
    if (stuck_) {
      ++frames_held_;
      return false;
    }
    if (!hold_end_) {
      return false;
    }
    if (frame < hold_end_) {
      ++frames_held_;
    }
    if (frame + 1 >= hold_end_) {
      hold_end_ = 0;
      ++rearms_;
      return true;
    }
    return false;
  }

 private:
  uint32_t faults_[kReasonCount] = {};
  uint64_t hold_end_ = 0;  // the first frame not held (0: none)
  Reason hold_reason_ = Reason::kNone;
  bool stuck_ = false, newly_stuck_ = false;
  Reason stuck_reason_ = Reason::kNone;
  uint64_t holds_begun_ = 0, rearms_ = 0, frames_held_ = 0, faults_in_hold_ = 0;
};

// The other stream's first draw: the tiled scene's layout (pitch 1280 at 4x, depth at tile 1024).
inline bool IsTiledLayout(const DrawFields& f) {
  return f.surface_pitch == kSurfacePitch && f.msaa == kMsaa4X && f.depth_base == 1024;
}
// A torn frame: the scope's first draw is the other stream's (the mark says one-pass but the
// tiles draw, or tiled but the one-pass clear view opens it).
inline bool IsTorn(uint32_t scenario_drawn, const DrawFields& f) {
  return (scenario_drawn == 2 && IsTiledLayout(f)) || (scenario_drawn == 0 && IsClearViewDraw(f));
}

// The scene's EDRAM: colour tiles [0, 720), depth [720, 1440) (1280x720 at 1x, 32 bpp). A binding
// overlaps when one of its written bases is inside, the base taken modulo EDRAM's 2048 tiles (the
// 12-bit base fields wrap as the EDRAM does). The base, not its extent: a target that starts above
// 1440 and wraps around the end of EDRAM into the scene is not seen; the game's bindings in the
// scene never wrap, measured: no other binding in any scope.
constexpr uint32_t kSceneTiles = (kWidth / kTileWidthSamples) * (kHeight / kTileHeightSamples);
inline bool InSceneEdram(uint32_t base_tiles) {
  return (base_tiles % kEdramTiles) < kDepthBase + kSceneTiles;
}

// The scope of the marks (the contract of R1-DESIGN 1.3): Idle -> Armed at a granted PASS_BEGIN
// -> Active at the first draw (the clear view; anything else is F2: Refused, the frame stock) ->
// Resolved at the clearing colour resolve -> Idle at PASS_END. A PASS_BEGIN that is not granted
// opens a Probe (the game did not lower it) or Refused scope: every draw stock.
enum class MarkState : uint8_t { kIdle, kProbe, kRefused, kArmed, kActive, kResolved };

struct MarkRoute {
  bool routed = false;      // to the image
  bool clear_view = false;  // drawn on the image at twice its coordinates
  bool no_target = false;   // routed because it writes nothing
  bool opened = false;      // this draw made the scope Active
  bool other = false;       // another binding in an Active scope: stock; the caller checks
                            // InSceneEdram (F3 kF3Overlap) or counts it (stock_in_scope)
  bool torn = false;
  FaultKind fault = FaultKind::kNone;
  Reason reason = Reason::kNone;
};

// What closing a scope found.
struct MarkClose {
  FaultKind fault = FaultKind::kNone;
  Reason reason = Reason::kNone;
  bool hand_off = false;         // the scope was Active: the scene's EDRAM gets its owners
  bool empty = false;            // granted, ended before any draw
  bool unended = false;          // a probe or refused scope left open
  bool serial_mismatch = false;  // PASS_END of another serial, or of no open scope
};

class MarkedScope {
 public:
  MarkState state() const { return state_; }
  bool open() const { return state_ != MarkState::kIdle; }
  bool granted() const { return state_ >= MarkState::kArmed; }
  bool active() const { return state_ == MarkState::kActive; }
  uint32_t serial() const { return serial_; }

  // PASS_BEGIN: Close the scope still open first (an F3 found there starts a hold, which the grant
  // of the new scope must see), then DecideGrant, then Open. Begin does both for the lookahead's
  // guess and the tests.
  MarkClose Close() {
    MarkClose c;
    switch (state_) {
      case MarkState::kIdle:
        break;
      case MarkState::kProbe:
      case MarkState::kRefused:
        c.unended = true;
        break;
      case MarkState::kArmed:
        c.empty = true;
        c.fault = FaultKind::kF3;
        c.reason = Reason::kF3NoPassEnd;
        break;
      case MarkState::kActive:
        c.hand_off = true;
        [[fallthrough]];
      case MarkState::kResolved:
        c.fault = FaultKind::kF3;
        c.reason = Reason::kF3NoPassEnd;
        break;
    }
    state_ = MarkState::kIdle;
    return c;
  }
  void Open(const BeginMark& m, bool granted) {
    state_ = granted ? MarkState::kArmed : m.surface() ? MarkState::kRefused : MarkState::kProbe;
    scenario_drawn_ = m.scenario_drawn;
    serial_ = m.serial;
    first_draw_ = true;
  }
  MarkClose Begin(const BeginMark& m, bool granted) {
    const MarkClose closed = Close();
    Open(m, granted);
    return closed;
  }

  // Whether a draw can change anything: a granted scope, or the first draw of any scope (the torn
  // check). The other draws of a probe or refused scope (the whole tiled scene) are stock without
  // a look at their registers.
  bool watches_draws() const {
    return state_ >= MarkState::kArmed || (state_ != MarkState::kIdle && first_draw_);
  }

  // A draw. `forced`: a forced fault for this scope (FORZA_TEST_SCENE_SURFACE_FAULT), taken at its
  // first draw.
  MarkRoute OnDraw(const DrawFields& f, FaultKind forced = FaultKind::kNone) {
    MarkRoute r;
    const bool first = first_draw_;
    first_draw_ = false;
    if (first && open()) {
      r.torn = IsTorn(scenario_drawn_, f);
    }
    switch (state_) {
      case MarkState::kIdle:
      case MarkState::kProbe:
      case MarkState::kRefused:
        return r;
      case MarkState::kResolved:
        // Every draw stock; one to the scene's surface would write EDRAM the scene was handed
        // off to after its last resolve.
        if (Classify(f) == Binding::kSignature && !HasNoTarget(f)) {
          r.fault = FaultKind::kF3;
          r.reason = Reason::kF3ResolvedDraw;
        }
        return r;
      case MarkState::kArmed:
        if (!IsClearViewDraw(f)) {
          state_ = MarkState::kRefused;
          r.fault = FaultKind::kF2;
          r.reason = f.color_base == kColorBase && f.color_storage_format == kColorFormat7e3
                         ? Reason::kF2Layout
                         : Reason::kF2FirstDraw;
          return r;
        }
        if (forced == FaultKind::kF2) {
          state_ = MarkState::kRefused;
          r.fault = FaultKind::kF2;
          r.reason = Reason::kF2Forced;
          return r;
        }
        state_ = MarkState::kActive;
        r.opened = true;
        if (forced == FaultKind::kF3) {
          r.fault = FaultKind::kF3;
          r.reason = Reason::kF3Forced;
        }
        break;
      case MarkState::kActive:
        break;
    }
    const Binding binding = Classify(f);
    if (binding != Binding::kOther) {
      r.routed = true;
      r.clear_view = binding == Binding::kClearView;
    } else if (HasNoTarget(f)) {
      r.routed = true;
      r.no_target = true;
    } else {
      r.other = true;
    }
    return r;
  }

  // The image could not be made at the opening draw: F2, the frame stock.
  void Refuse() {
    if (granted()) {
      state_ = MarkState::kRefused;
    }
  }

  bool TakesResolve(const DrawFields& f, bool is_depth, uint32_t copy_source) const {
    return state_ == MarkState::kActive && Classify(f) == Binding::kSignature &&
           (is_depth || copy_source == 0);
  }
  void OnClearingColorResolve() {
    if (state_ == MarkState::kActive) {
      state_ = MarkState::kResolved;
    }
  }

  MarkClose End(uint32_t serial) {
    MarkClose c;
    if (!open()) {
      c.serial_mismatch = true;
      return c;
    }
    c.serial_mismatch = serial != serial_;
    if (state_ == MarkState::kActive) {
      c.fault = FaultKind::kF3;
      c.reason = Reason::kF3NoClearingResolve;
      c.hand_off = true;
    } else if (state_ == MarkState::kArmed) {
      c.empty = true;
    }
    state_ = MarkState::kIdle;
    return c;
  }

  // The frame's end.
  MarkClose OnSwap() { return Close(); }

  // A pass ledger segment end (fh1_host_packet.h PassLabel), when the ledger is on: the named
  // segment of presentation pass 5 (the one-pass scene's draws up to its first resolve) outside
  // every open scope, or of pass 3 or 4 (tiles) inside a granted one, is an F3. The segments after
  // a named one keep its pass in their label with a count (`+1`, `+2`: the scene's second resolve,
  // the post chain, ...) and are not checked.
  Reason OnLedgerSegmentEnd(uint32_t label) const {
    if ((label >> 24) != fh1_host::kPassKindPresentation || (label & 0xFF) != 0) {
      return Reason::kNone;
    }
    const uint32_t pass = (label >> 16) & 0xFF;
    if ((pass == 5 && !open()) || ((pass == 3 || pass == 4) && granted())) {
      return Reason::kF3Ledger;
    }
    return Reason::kNone;
  }

 private:
  MarkState state_ = MarkState::kIdle;
  uint32_t scenario_drawn_ = 0;
  uint32_t serial_ = 0;
  bool first_draw_ = false;
};

// FORZA_TEST_SCENE_SURFACE_FAULT=f2:<n>|f3:<n>|f3end:<n>|f3swap:<n>: every n-th granted scope
// (from 1) gets that fault: f2 and f3 at its first draw (the earliest point of the frame), f3end at
// its PASS_END (the post chain still to come), f3swap at the frame's swap (the latest point), so
// that the run-ahead is measured where a late F3 falls (with the marks or the test switch's
// pattern; the pattern has no PASS_END: f3end there falls at the swap). Anything else: off.
enum class FaultAt : uint8_t { kFirstDraw, kPassEnd, kSwap };
struct FaultSpec {
  FaultKind kind = FaultKind::kNone;
  uint32_t every = 0;
  FaultAt at = FaultAt::kFirstDraw;
};
inline bool ParseFaultSpec(const char* text, FaultSpec& out) {
  out = FaultSpec();
  if (!text || !*text) {
    return true;
  }
  static constexpr struct {
    const char* prefix;
    FaultKind kind;
    FaultAt at;
  } kForms[] = {{"f2:", FaultKind::kF2, FaultAt::kFirstDraw},
                {"f3:", FaultKind::kF3, FaultAt::kFirstDraw},
                {"f3end:", FaultKind::kF3, FaultAt::kPassEnd},
                {"f3swap:", FaultKind::kF3, FaultAt::kSwap}};
  for (const auto& form : kForms) {
    const size_t length = std::strlen(form.prefix);
    if (std::strncmp(text, form.prefix, length)) {
      continue;
    }
    const uint32_t every = ParseFailEvery(text + length);
    if (!every) {
      return false;
    }
    out.kind = form.kind;
    out.every = every;
    out.at = form.at;
    return true;
  }
  return false;
}
// The forced fault of a granted scope at its first draw.
inline FaultKind ForcedFault(const FaultSpec& spec, uint64_t granted_scope) {
  return spec.every && spec.at == FaultAt::kFirstDraw && granted_scope % spec.every == 0
             ? spec.kind
             : FaultKind::kNone;
}
// Whether a granted scope gets a forced F3 later (at its PASS_END or the swap).
inline bool ForcedLateF3(const FaultSpec& spec, uint64_t granted_scope) {
  return spec.every && spec.at != FaultAt::kFirstDraw && granted_scope % spec.every == 0;
}

// FORZA_TEST_SCENE_SURFACE_FLIP_SAMPLES=<n> (test only): the sample count a granted scope asks for
// (the mark's, or the test switch's) is swapped between 2 and 4 for scopes n .. 2n-1, 3n .. 4n-1,
// ... (counted from 0 over the granted scopes), so a session changes the image's sample count
// every n granted scenes (the image of the old count is freed once the GPU is done with it).
inline uint32_t FlippedSamples(uint32_t every, uint64_t granted_before, uint32_t asked) {
  if (!every || (asked != 2 && asked != 4) || !((granted_before / every) & 1)) {
    return asked;
  }
  return asked == 4 ? 2 : 4;
}

// The draws that read this frame's WorldRender (9 pixel shaders) or WorldDepth (2) as a
// reflection source behind `!b133` (R1-DESIGN 1.6, Step 0 S0.5): in tiles they read earlier tiles,
// on the image the whole previous frame. b133 = 0 in every measured reader draw; a routed reader
// draw with b133 set is counted (tile_order_reads) and logged once with its hash.
constexpr uint64_t kTileOrderReaders[] = {
    0x05C925A925AAE9A4ull, 0x0B39CFDF01153E0Dull, 0x1109604AF0DCF01Cull, 0x32B4E3E497CE1288ull,
    0x3C303254EC8B306Bull, 0x43C27E18C178F912ull, 0x51552FC80F537D45ull, 0x66A4BC137EAE22CBull,
    0xAD6EC778F4D043E5ull, 0x8A911DCC4060CAE4ull, 0xE83C2220D62BBC7Dull};
inline bool IsTileOrderReader(uint64_t pixel_shader_hash) {
  for (uint64_t hash : kTileOrderReaders) {
    if (hash == pixel_shader_hash) {
      return true;
    }
  }
  return false;
}
// b133: the bool constants' word 4 (bools 128-159), bit 5.
constexpr uint32_t kB133Word = 4, kB133Bit = 5;

// The run-ahead (R1-DESIGN 1.8): when the recorder handles a fault, how many swaps the guest has
// written into the ring beyond the frames the recorder has ended. The decoder keeps the ring
// position (dwords since the start, only growing) of its last kSwapHistory swaps; the recorder
// takes the write pointer's position at the fault; the decoder, at its next swap, counts the swaps
// it decoded since the fault up to that position, and walks the ring for the ones it has not
// decoded yet.
constexpr uint32_t kSwapHistory = 256;
// Of the decoder's swaps `first` .. `last` (counted from 1; history[s % kSwapHistory] is swap s's
// position), those at or before `position`. False if the history no longer holds them all.
inline bool CountSwapsUpTo(const uint64_t* history, uint64_t first, uint64_t last,
                           uint64_t position, uint32_t& count_out) {
  count_out = 0;
  if (first > last) {
    return true;
  }
  if (last - first >= kSwapHistory) {
    return false;
  }
  for (uint64_t s = first; s <= last; ++s) {
    if (history[s % kSwapHistory] <= position) {
      ++count_out;
    }
  }
  return true;
}

}  // namespace rex::graphics::fh1_scene_pass
