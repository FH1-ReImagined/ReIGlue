#pragma once

#include <array>
#include <cstdint>

namespace rex::graphics::vulkan::fh1 {
struct RasterExtent {
  unsigned width = 0;
  unsigned height = 0;

  constexpr bool IsSpecified() const { return width || height; }
  constexpr bool IsComplete() const { return width && height; }
};

struct NativeSceneRaster {
  RasterExtent scene;
  RasterExtent hud;
  RasterExtent backing_scale;

  constexpr bool IsEnabled() const { return backing_scale.IsComplete(); }
};

constexpr unsigned RasterCeiling(unsigned value, unsigned divisor) {
  return value / divisor + unsigned(value % divisor != 0);
}

// Scaled resolves use private storage only when at least one axis is scaled.
// Keep at least one backing axis at 2 for subnative rasters; prefer the smaller
// height axis to fit devices with a tighter width limit.
constexpr NativeSceneRaster GetNativeSceneRaster(RasterExtent scene, RasterExtent hud,
                                                  RasterExtent max_backing_pixels,
                                                  unsigned max_backing_scale) {
  if (!scene.IsComplete() || !hud.IsComplete())
    return {};
  const RasterExtent max_extent{scene.width > hud.width ? scene.width : hud.width,
                                scene.height > hud.height ? scene.height : hud.height};
  RasterExtent scale{RasterCeiling(max_extent.width, 1280),
                     RasterCeiling(max_extent.height, 720)};
  if (scale.width == 1 && scale.height == 1 &&
      (scene.width != 1280 || scene.height != 720 || hud.width != 1280 || hud.height != 720)) {
    if (max_backing_pixels.height >= 1440)
      scale.height = 2;
    else
      scale.width = 2;
  }
  if (scale.width > max_backing_scale || scale.height > max_backing_scale ||
      scale.width > max_backing_pixels.width / 1280 ||
      scale.height > max_backing_pixels.height / 720)
    return {};
  return {scene, hud, scale};
}

// Screen-pitched EDRAM is reused for square reflection and shadow views.
// Their pixel coordinates must retain the integer resolve storage scale.
constexpr bool IsDisplayViewport(bool x_enabled, bool y_enabled, float x_scale, float y_scale,
                                 unsigned scissor_width, unsigned scissor_height) {
  if (!x_enabled || !y_enabled)
    return scissor_width == 1280 && scissor_height == 720;
  const float x = x_scale < 0.0f ? -x_scale : x_scale;
  const float y = y_scale < 0.0f ? -y_scale : y_scale;
  return x != y || x == 0.0f;
}

// The cockpit builds its instrument texture in a screen-pitched surface, then
// samples the 512x288 image and its smaller resolves in car materials. These
// textures use integer resolve coordinates, with no native-screen UV correction.
// Match active viewport AND scissor dimensions, not the padded allocation pitch.
constexpr bool IsInstrumentViewport(unsigned pitch, bool x_enabled, bool y_enabled, float x_scale,
                                    float y_scale, unsigned scissor_width,
                                    unsigned scissor_height) {
  if (pitch != 1280 || !x_enabled || !y_enabled)
    return false;
  const float x = x_scale < 0.0f ? -x_scale : x_scale;
  const float y = y_scale < 0.0f ? -y_scale : y_scale;
  if (scissor_width != 2.0f * x || scissor_height != 2.0f * y)
    return false;
  return (scissor_width == 512 && scissor_height == 288) ||
         (scissor_width == 256 && scissor_height == 144) ||
         (scissor_width == 128 && scissor_height == 72) ||
         (scissor_width == 64 && scissor_height == 36);
}

constexpr bool IsNativeScreenViewport(unsigned pitch, bool x_enabled, bool y_enabled, float x_scale,
                                      float y_scale, unsigned scissor_width,
                                      unsigned scissor_height) {
  if (pitch != 1280 && pitch != 640 && pitch != 320 && pitch != 160)
    return false;
  return !IsInstrumentViewport(pitch, x_enabled, y_enabled, x_scale, y_scale, scissor_width,
                               scissor_height) &&
         IsDisplayViewport(x_enabled, y_enabled, x_scale, y_scale, scissor_width, scissor_height);
}

// The smallest bloom pass also uses a screen pitch. Cockpit textures and
// square reflection and shadow views keep the integer raster.
constexpr bool IsFractionalSceneViewport(unsigned pitch, bool x_enabled, bool y_enabled,
                                         float x_scale, float y_scale, unsigned width,
                                         unsigned height) {
  if (pitch == 80)
    return IsDisplayViewport(x_enabled, y_enabled, x_scale, y_scale, width, height);
  return IsNativeScreenViewport(pitch, x_enabled, y_enabled, x_scale, y_scale, width, height);
}

// Raster scissor coverage is rounded at the edges. Scaling offset and size
// independently loses a pixel when both have a fractional remainder.
constexpr void ScaleRasterScissor(unsigned& offset, unsigned& extent,
                                 unsigned active_pixels, unsigned backing_pixels) {
  const uint64_t high = (uint64_t(offset) + extent) * active_pixels;
  const unsigned end = unsigned((high + backing_pixels - 1) / backing_pixels);
  offset = unsigned(uint64_t(offset) * active_pixels / backing_pixels);
  if (extent) extent = end - offset;
}

// FH1's known tiled raster is the 0.75 path fixed by 0490. Its tile offsets
// have been checked against the resolve's eight-guest-pixel alignment.
constexpr bool SupportsFractionalPredicatedTiles(RasterExtent active, RasterExtent backing) {
  const auto supported_axis = [](unsigned raster, unsigned storage) {
    return raster == storage || uint64_t(raster) * 4 == uint64_t(storage) * 3;
  };
  return supported_axis(active.width, backing.width) &&
         supported_axis(active.height, backing.height);
}

// The split has already identified this frame's final HUD color target.
template <typename ColorFormat>
constexpr bool IsNative720pHudTarget(RasterExtent raster, unsigned expected_base,
                                     unsigned color_base, unsigned pitch, bool one_sample,
                                     ColorFormat color_format, bool offset_window) {
  const bool packed_color = color_format == ColorFormat::k_2_10_10_10 ||
      color_format == ColorFormat::k_2_10_10_10_AS_10_10_10_10;
  return raster.width == 1280 && raster.height == 720 && expected_base != UINT32_MAX &&
         color_base == expected_base && pitch == 1280 && one_sample && packed_color &&
         !offset_window;
}

constexpr bool KeepIntegerRaster(RasterExtent active, RasterExtent backing, bool predicated,
                                 bool pixel_memexport, bool native_hud_target,
                                 bool explicit_scene) {
  if (pixel_memexport) return true;
  if (!predicated || native_hud_target) return false;
  // Explicit scene tiles require a phase-aware resolve, even when their ratio is 0.75.
  if (explicit_scene) return active.width != backing.width || active.height != backing.height;
  return !SupportsFractionalPredicatedTiles(active, backing);
}

constexpr bool IsNative720pHudResolve(bool hud_target, bool color_zero, RasterExtent extent,
                                      bool source_offset) {
  return hud_target && color_zero && !source_offset && extent.width == 1280 &&
         extent.height == 720;
}

// A single coordinate transform is valid only when all owners in the EDRAM
// copy rectangle wrote with the same raster. Unknown owners use integer UVs.
enum class ResolveEvidence : uint8_t { kAbsent, kUnknown, kMixed, kInteger, kFractional };

constexpr const char* ResolveEvidenceName(ResolveEvidence evidence) {
  switch (evidence) {
    case ResolveEvidence::kAbsent: return "absent";
    case ResolveEvidence::kUnknown: return "unknown-owner";
    case ResolveEvidence::kMixed: return "mixed";
    case ResolveEvidence::kInteger: return "recorded-integer";
    case ResolveEvidence::kFractional: return "recorded-fractional";
  }
  return "invalid";
}

struct ResolveProducerRaster {
  bool has_fractional = false;
  bool has_full_or_unknown = false;
  bool has_integer = false;
  bool has_unknown = false;

  constexpr void Add(bool fractional, bool known = true) {
    // A stale fractional bit is not evidence when ownership is unknown.
    has_fractional |= known && fractional;
    has_full_or_unknown |= !known || !fractional;
    has_integer |= known && !fractional;
    has_unknown |= !known;
  }
  constexpr bool IsFractional() const { return has_fractional && !has_full_or_unknown; }
  constexpr bool IsMixed() const { return has_fractional && has_full_or_unknown; }
  constexpr ResolveEvidence Evidence() const {
    if (IsMixed()) return ResolveEvidence::kMixed;
    if (has_unknown) return ResolveEvidence::kUnknown;
    if (has_integer) return ResolveEvidence::kInteger;
    if (has_fractional) return ResolveEvidence::kFractional;
    return ResolveEvidence::kAbsent;
  }
};

// The latest write covering the sampled base wins, even when another resolve
// overlaps this texture. Presentation requires an exact match for a full swap.
struct ResolveTrace {
  uint32_t destination_base = 0;
  uint32_t written_address = 0;
  uint32_t written_length = 0;
  uint32_t edram_base = 0;
  ResolveEvidence evidence = ResolveEvidence::kAbsent;
  bool final_hud = false;
  uint32_t expected_hud_base = UINT32_MAX;
  RasterExtent copy_extent{};
  bool color = false;

  constexpr bool CoversPage(uint32_t page) const {
    return written_length && page >= written_address >> 12 &&
           page <= (uint64_t(written_address) + written_length - 1) >> 12;
  }
  constexpr bool MatchesBase(uint32_t page) const { return page == destination_base >> 12; }
};

constexpr bool MatchesFullColorSwap(const ResolveTrace* trace, uint32_t source_address,
                                    uint32_t packet_address, RasterExtent guest_extent,
                                    RasterExtent source) {
  return trace && trace->color &&
         trace->destination_base == source_address && trace->written_address == source_address &&
         trace->written_length >= 1280 * 720 * 4 && packet_address == source_address &&
         guest_extent.width == 1280 && guest_extent.height == 720 &&
         trace->copy_extent.width == guest_extent.width &&
         trace->copy_extent.height == guest_extent.height &&
         source.width >= guest_extent.width && source.height >= guest_extent.height;
}

// An attract-mode dialog can mix a native HUD draw with an earlier owner. Only
// the identified final 720p HUD target proves where its active pixels end.
constexpr RasterExtent MixedHudSwapExtent(const ResolveTrace* trace, uint32_t source_address,
                                          uint32_t packet_address, RasterExtent guest_extent,
                                          RasterExtent source, RasterExtent output) {
  if (MatchesFullColorSwap(trace, source_address, packet_address, guest_extent, source) &&
      trace->evidence == ResolveEvidence::kMixed && trace->final_hud &&
      trace->expected_hud_base != UINT32_MAX && trace->edram_base == trace->expected_hud_base &&
      output.width == guest_extent.width && output.height == guest_extent.height)
    return output;
  return source;
}

constexpr bool CanResampleIntegerSwap(const ResolveTrace* trace, uint32_t source_address,
                                      uint32_t packet_address, RasterExtent guest_extent,
                                      RasterExtent source, RasterExtent output) {
  return MatchesFullColorSwap(trace, source_address, packet_address, guest_extent, source) &&
         trace->evidence == ResolveEvidence::kInteger &&
         output.IsComplete() && output.width <= source.width && output.height <= source.height &&
         (source.width != output.width || source.height != output.height) &&
         uint64_t(source.width) * guest_extent.height !=
             uint64_t(source.height) * guest_extent.width;
}

class ResolveTraceHistory {
 public:
  constexpr void Record(ResolveTrace trace) {
    entries_[next_] = trace;
    next_ = (next_ + 1) % entries_.size();
  }
  constexpr const ResolveTrace* Find(uint32_t page) const {
    for (unsigned i = 0; i < entries_.size(); ++i) {
      const auto& entry = entries_[(next_ + entries_.size() - 1 - i) % entries_.size()];
      if (entry.CoversPage(page)) return &entry;
    }
    return nullptr;
  }
  constexpr void Invalidate(uint32_t first_page, uint32_t last_page) {
    for (auto& entry : entries_) {
      if (!entry.written_length) continue;
      const uint32_t base_page = entry.destination_base >> 12;
      const uint32_t written_first = entry.written_address >> 12;
      const uint64_t written_last = (uint64_t(entry.written_address) + entry.written_length - 1) >> 12;
      if ((base_page >= first_page && base_page <= last_page) ||
          (written_first <= last_page && written_last >= first_page)) {
        // A later partial write invalidates the full-texture proof. Clear every
        // overlapping entry, so lookup cannot resurrect an older proof.
        entry = {};
      }
    }
  }

 private:
  std::array<ResolveTrace, 64> entries_{};
  unsigned next_ = 0;
};

// Predicated tiling on the fractional raster (#785). FH1 draws some scenes (the street race
// intro's crowd shot) in three 1280x256 EDRAM tiles with 4x MSAA, each moved into place by a
// negative window offset and resolved to its own rows of the 1280x720 texture. On the HUD
// target at a 1080p output (raster 0.75 of render scale 2) a tile's display-scale draws fill
// only the top-left 0.75 of the tile, so the tile at screen row 256 must land at row 192 of the
// texture and only its first 192 rows hold pixels: the HUD's shaders read every screen texture
// at 0.75 of its coordinates. Kept at row 256, the texture holds the tiles' unrendered rows at
// 192-256 and 448-512, the two grey bands across the screen. Gives the destination position
// and the size of the copy for a tile at screen position (-window_x_offset, -window_y_offset);
// false when nothing moves (the first tile, an untiled resolve) or the moved position is not a
// whole multiple of the 8-pixel resolve alignment.
struct FractionalTileResolve {
  unsigned x, y, width, height;
};
constexpr bool GetFractionalTileResolve(int window_x_offset, int window_y_offset, float scale_x,
                                        float scale_y, unsigned width, unsigned height,
                                        FractionalTileResolve& out) {
  if (window_x_offset > 0 || window_y_offset > 0 || (!window_x_offset && !window_y_offset) ||
      !(scale_x > 0.0f && scale_x <= 1.0f && scale_y > 0.0f && scale_y <= 1.0f) ||
      (scale_x == 1.0f && scale_y == 1.0f) || !width || !height)
    return false;
  const float x = float(-window_x_offset) * scale_x;
  const float y = float(-window_y_offset) * scale_y;
  const unsigned xi = unsigned(x), yi = unsigned(y);
  if (float(xi) != x || float(yi) != y || (xi & 7) || (yi & 7))
    return false;
  const auto shrink = [](unsigned size, float scale) {
    const float scaled = float(size) * scale;
    unsigned aligned = unsigned(scaled);
    if (float(aligned) < scaled)
      ++aligned;
    aligned = (aligned + 7) & ~7u;
    return aligned < 8 ? 8u : (aligned > size ? size : aligned);
  };
  out.x = xi;
  out.y = yi;
  out.width = shrink(width, scale_x);
  out.height = shrink(height, scale_y);
  return true;
}

// The marked FM4 shadow fetch's frame origin (0900, FH1 #827). FH1 draws its 4x MSAA scene in
// three tiles of rows (256, 256 and 208 at 720p), each at the top of the same render target
// with the guest viewport moved up by the rows before it, while the sun's shadow mask covers
// the whole frame. A shader that reads the mask at its pixel's position in the render target
// (SpirvShaderTranslator::Fh1Fm4ShadowFetch) therefore needs the tile's place in the frame:
// how far the guest viewport starts before the target's first pixel on one axis, in host
// pixels (host_scale: the render scale, times the fractional raster's and the native screen's
// ratios where the viewport is scaled by them). viewport_scale and viewport_offset are
// PA_CL_VPORT_*SCALE and *OFFSET, window_offset is PA_SC_WINDOW_OFFSET's when the vertex
// window offset is enabled, 0 otherwise. Zero for a viewport that starts in the target (the
// first tile, every untiled pass, also with a half-pixel offset), for a disabled viewport axis,
// and for a value no frame has (not a number, further out than the largest texture).
constexpr float TileFrameOrigin(bool axis_enabled, float viewport_scale, float viewport_offset,
                                int window_offset, float host_scale) {
  if (!axis_enabled)
    return 0.0f;
  const float extent = viewport_scale < 0.0f ? -viewport_scale : viewport_scale;
  const float before = extent - viewport_offset - float(window_offset);
  if (!(before > 0.5f && before <= 8192.0f))
    return 0.0f;
  return float(int(before + 0.5f)) * host_scale;
}

// A resolve drawn on the fractional raster, copied back to guest memory (#879). The HUD's
// shaders read every screen texture at 0.75 of its coordinates, so in the scaled resolve a
// picture drawn there fills the top-left 0.75. The CPU reads guest memory as it is: a Big
// Shot's tile, a replay movie's frame, a photo and its thumbnail were copied back from the whole
// scaled surface and came out at three quarters of their size in the top left, the rest black.
// Such a copy takes the raster's part: each guest pixel is the average of the host pixels it
// covers there. Only a whole picture: the copy starts at the surface's and at the texture's
// origin and reaches the texture's last column of 32-pixel tiles. The readback covers a run of
// whole tiles from the copy's first to its last, so a copy narrower than its texture has other
// pictures' tiles in its run (a car picture's two views share a 768x288 texture): it keeps the
// ordinary copy, as a predicated tiling tile does.
struct FractionalReadback {
  unsigned width = 0, height = 0;                // the copy, in guest pixels
  unsigned raster_width = 0, raster_height = 0;  // the scaled copy's host pixels with the picture
  unsigned pitch_tiles = 0;                      // the texture's pitch in 32-pixel tiles
  constexpr bool valid() const { return width != 0; }
};
// False when the raster fills the scaled surface (1440p, 4K), for an empty copy, for a copy that
// does not reach the last tile column of its texture's pitch, or when the picture's part is not a
// whole number of host pixels.
constexpr bool GetFractionalReadback(unsigned width, unsigned height, unsigned backing_x,
                                     unsigned backing_y, float scale_x, float scale_y,
                                     unsigned pitch_tiles, FractionalReadback& out) {
  if (!width || !height || !backing_x || !backing_y || !pitch_tiles ||
      !(scale_x > 0.0f && scale_x <= 1.0f && scale_y > 0.0f && scale_y <= 1.0f) ||
      (scale_x == 1.0f && scale_y == 1.0f) || width > pitch_tiles * 32 ||
      width + 32 <= pitch_tiles * 32)
    return false;
  const float raster_x = float(width * backing_x) * scale_x;
  const float raster_y = float(height * backing_y) * scale_y;
  const unsigned raster_width = unsigned(raster_x), raster_height = unsigned(raster_y);
  if (float(raster_width) != raster_x || float(raster_height) != raster_y || !raster_width ||
      !raster_height)
    return false;
  out.width = width;
  out.height = height;
  out.raster_width = raster_width;
  out.raster_height = raster_height;
  out.pitch_tiles = pitch_tiles;
  return true;
}
// The host pixels one guest pixel covers along an axis where `size` guest pixels take `raster`
// host pixels: the first one, and each one's share of the guest pixel (they add up to 1). At
// most four, for a backing scale up to 3. The copy's shader does the same sums.
struct RasterTaps {
  unsigned first = 0;
  float weights[4] = {};
};
constexpr RasterTaps GetRasterTaps(unsigned guest, unsigned size, unsigned raster) {
  RasterTaps taps;
  const float ratio = float(raster) / float(size);
  const float low = float(guest) * ratio, high = low + ratio;
  taps.first = unsigned(low);
  for (unsigned i = 0; i < 4; ++i) {
    const float pixel = float(taps.first + i);
    const float from = low > pixel ? low : pixel;
    const float to = high < pixel + 1.0f ? high : pixel + 1.0f;
    taps.weights[i] = to > from ? (to - from) / ratio : 0.0f;
  }
  return taps;
}
}  // namespace rex::graphics::vulkan::fh1
