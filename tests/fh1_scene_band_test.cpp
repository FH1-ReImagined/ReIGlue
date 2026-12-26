// FH1 native renderer R1 (patch 0690): the scene surface's band resolves against the tile resolves
// the game makes, with the SDK's own tiled address math (rex/graphics/pipeline/texture/util.h).
//
// The register words below were recorded from the game (Title Update 4) by a trace of one frame
// each: the three tiles' scene resolves of a tiled 4x frame (free roam, scene_msaa=game) and the
// two resolves of a one-pass frame (scene_msaa=off), with the rectangle and sample select that
// draw_util::GetResolveInfo made of them. Each band of R1's resolve must copy as that tile's own
// resolve does: the same destination base (the game moves it per tile), row offset, range,
// height, width, pitch, sample count and sample select. Its EDRAM base is where the band's dump
// put it, not the tile's render target base. A 2x band (one, all rows) must copy as the one-pass
// resolve itself.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/fh1_scene_pass.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/xenos.h>

#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace rex::graphics;
namespace sp = rex::graphics::fh1_scene_pass;

namespace {

// A recorded resolve: the raw words and what GetResolveInfo made of them.
struct Recorded {
  uint32_t copy_control;   // RB_COPY_CONTROL
  uint32_t dest_base;      // RB_COPY_DEST_BASE
  uint32_t dest_pitch;     // RB_COPY_DEST_PITCH
  uint32_t dest_info;      // RB_COPY_DEST_INFO
  uint32_t surface_info;   // RB_SURFACE_INFO
  uint32_t color_info;     // RB_COLOR_INFO
  uint32_t depth_info;     // RB_DEPTH_INFO
  uint32_t window_offset;  // PA_SC_WINDOW_OFFSET
  int32_t x0, y0, x1, y1;  // the rectangle (EDRAM pixels, after the window offset)
  uint32_t select;         // the sample select after sanitizing
};

// Tiled 4x frame: per tile, the depth resolve and the non-empty colour one (the other two colour
// resolves of a tile clip to nothing).
constexpr Recorded kTiles[3][2] = {
    {{0x00000004, 0x1DAC5000, 0x02D00500, 0x00004302, 0x14020500, 0x00030000, 0x00010400,
      0x00000000, 0, 0, 1280, 256, 0},
     {0x00100360, 0x1C4E1000, 0x02D00500, 0x003E0382, 0x14020500, 0x00030000, 0x00010400,
      0x00000000, 0, 0, 1280, 256, 6}},
    {{0x00000004, 0x1DC05000, 0x02D00500, 0x00004302, 0x14020500, 0x00030000, 0x00010400,
      0x7F000000, 0, 0, 1280, 256, 0},
     {0x00100360, 0x1C621000, 0x02D00500, 0x003E0382, 0x14020500, 0x00030000, 0x00010400,
      0x7F000000, 0, 0, 1280, 256, 6}},
    {{0x00000004, 0x1DD45000, 0x02D00500, 0x00004302, 0x14020500, 0x00030000, 0x00010400,
      0x7E000000, 0, 0, 1280, 208, 0},
     {0x00100360, 0x1C761000, 0x02D00500, 0x003E0382, 0x14020500, 0x00030000, 0x00010400,
      0x7E000000, 0, 0, 1280, 208, 6}},
};
// One-pass frame: depth, then the clearing colour resolve.
constexpr Recorded kOnePass[2] = {
    {0x00000004, 0x1DAC5000, 0x02D00500, 0x00004302, 0x14000500, 0x00030000, 0x000102D0, 0, 0, 0,
     1280, 720, 0},
    {0x00100300, 0x1C4E1000, 0x02D00500, 0x003E0382, 0x14000500, 0x00030000, 0x000102D0, 0, 0, 0,
     1280, 720, 0},
};

bool IsDepth(const Recorded& r) { return ((r.copy_control & 7) >= 4); }
uint32_t SurfacePitch(const Recorded& r) { return r.surface_info & 0x3FFF; }
uint32_t SurfaceMsaa(const Recorded& r) { return (r.surface_info >> 16) & 3; }
uint32_t DestPitch(const Recorded& r) { return r.dest_pitch & 0x3FFF; }
uint32_t DestHeight(const Recorded& r) { return (r.dest_pitch >> 16) & 0x3FFF; }
// Every destination here is 32 bits a pixel: k_2_10_10_10 colour (format 7), 24:8 depth.
constexpr uint32_t kBppLog2 = 2;

// The resolve info fields a band must reproduce, as draw_util::GetResolveInfo computes them for a
// 2D destination (rex/graphics/util/draw.cpp, "Calculate the destination memory extent" and the
// EDRAM info that follows).
struct Fields {
  uint32_t copy_dest_base, offset_x_div_8, offset_y_div_8, extent_start, extent_length;
  uint32_t width_div_8, height_div_8, pitch_aligned_div_32, height_aligned_div_32;
  uint32_t msaa, pitch_tiles, base_tiles, select;
};

Fields Stock(const Recorded& r) {
  Fields f = {};
  const uint32_t x_mask =
      (UINT32_C(1) << xenos::GetTextureTiledXBaseGranularityLog2(false, kBppLog2)) - 1;
  const uint32_t y_mask =
      (UINT32_C(1) << xenos::GetTextureTiledYBaseGranularityLog2(false, kBppLog2)) - 1;
  const uint32_t pitch = DestPitch(r);
  f.offset_x_div_8 = (uint32_t(r.x0) & x_mask) >> 3;
  f.offset_y_div_8 = (uint32_t(r.y0) & y_mask) >> 3;
  f.copy_dest_base = r.dest_base + uint32_t(texture_util::GetTiledOffset2D(
                                       int32_t(uint32_t(r.x0) & ~x_mask),
                                       int32_t(uint32_t(r.y0) & ~y_mask), pitch, kBppLog2));
  f.extent_start = r.dest_base + texture_util::GetTiledAddressLowerBound2D(
                                     uint32_t(r.x0), uint32_t(r.y0), pitch, kBppLog2);
  f.extent_length = r.dest_base +
                    texture_util::GetTiledAddressUpperBound2D(uint32_t(r.x1), uint32_t(r.y1),
                                                              pitch, kBppLog2) -
                    f.extent_start;
  f.width_div_8 = uint32_t(r.x1 - r.x0) >> 3;
  f.height_div_8 = uint32_t(r.y1 - r.y0) >> 3;
  f.pitch_aligned_div_32 = (pitch + 31) >> 5;
  f.height_aligned_div_32 = (DestHeight(r) + 31) >> 5;
  f.msaa = SurfaceMsaa(r);
  f.pitch_tiles =
      xenos::GetSurfacePitchTiles(SurfacePitch(r), xenos::MsaaSamples(f.msaa), false);
  // The rectangles here start at the EDRAM origin: no tile offset.
  assert(r.x0 == 0 && r.y0 == 0);
  f.base_tiles = IsDepth(r) ? (r.depth_info & 0xFFF) : (r.color_info & 0xFFF);
  f.select = r.select;
  return f;
}

// What R1's resolve does with the one-pass resolve `r` for band `b` (fh1_scene_surface.cpp,
// Fh1SceneSurface::Resolve): the one-pass resolve's info with the band's destination and EDRAM.
Fields Band(const Recorded& r, uint32_t samples, const sp::Band& b) {
  Fields f = Stock(r);
  const uint32_t pitch = DestPitch(r);
  const sp::BandDest d = sp::GetBandDest(
      b, f.copy_dest_base, f.width_div_8 << 3,
      xenos::GetTextureTiledYBaseGranularityLog2(false, kBppLog2),
      [&](uint32_t x, uint32_t y) {
        return texture_util::GetTiledOffset2D(int32_t(x), int32_t(y), pitch, kBppLog2);
      },
      [&](uint32_t x, uint32_t y) {
        return texture_util::GetTiledAddressLowerBound2D(x, y, pitch, kBppLog2);
      },
      [&](uint32_t x, uint32_t y) {
        return texture_util::GetTiledAddressUpperBound2D(x, y, pitch, kBppLog2);
      });
  const sp::BandEdram e = sp::GetBandEdram(samples, b, IsDepth(r));
  f.copy_dest_base = d.copy_dest_base;
  f.offset_x_div_8 = 0;
  f.offset_y_div_8 = d.offset_y_div_8;
  f.extent_start = d.extent_start;
  f.extent_length = d.extent_length;
  f.height_div_8 = d.height_div_8;
  f.msaa = e.msaa;
  f.pitch_tiles = e.pitch_tiles;
  f.base_tiles = e.base_tiles;
  f.select = e.sample_select;
  return f;
}

int failures = 0;

void Expect(bool ok, const char* what, uint32_t got, uint32_t want, const char* where) {
  if (!ok) {
    std::printf("FAIL %s: %s = 0x%08X, want 0x%08X\n", where, what, got, want);
    ++failures;
  }
}

void ExpectSameCopy(const Fields& band, const Fields& tile, const char* where) {
#define SAME(field) Expect(band.field == tile.field, #field, band.field, tile.field, where)
  SAME(copy_dest_base);
  SAME(offset_x_div_8);
  SAME(offset_y_div_8);
  SAME(extent_start);
  SAME(extent_length);
  SAME(width_div_8);
  SAME(height_div_8);
  SAME(pitch_aligned_div_32);
  SAME(height_aligned_div_32);
  SAME(msaa);
  SAME(pitch_tiles);
  SAME(select);
#undef SAME
}

void Test4x() {
  sp::Band bands[3];
  assert(sp::GetBands(4, 720, bands) == 3);
  for (int kind = 0; kind < 2; ++kind) {
    const Recorded& one_pass = kOnePass[kind];
    for (int k = 0; k < 3; ++k) {
      char where[64];
      std::snprintf(where, sizeof(where), "4x %s band %d", kind ? "colour" : "depth", k);
      const Fields tile = Stock(kTiles[k][kind]);
      const Fields band = Band(one_pass, 4, bands[k]);
      ExpectSameCopy(band, tile, where);
      // The EDRAM base: where the band's dump wrote it (its first tile, wrapped), which is not the
      // tile render target's base (colour 0, depth 1024).
      Expect(band.base_tiles == (bands[k].first_tile & (sp::kEdramTiles - 1)), "base_tiles",
             band.base_tiles, bands[k].first_tile & (sp::kEdramTiles - 1), where);
    }
    // Together the bands write the one-pass resolve's range, which R1 marks as resolved.
    const Fields whole = Stock(one_pass);
    const Fields first = Band(one_pass, 4, bands[0]);
    const Fields last = Band(one_pass, 4, bands[2]);
    Expect(first.extent_start == whole.extent_start, "4x first band start", first.extent_start,
           whole.extent_start, kind ? "colour" : "depth");
    Expect(last.extent_start + last.extent_length == whole.extent_start + whole.extent_length,
           "4x last band end", last.extent_start + last.extent_length,
           whole.extent_start + whole.extent_length, kind ? "colour" : "depth");
  }
  // The recorded tiles: the game moves each tile's destination by its 256 rows.
  assert(kTiles[1][1].dest_base - kTiles[0][1].dest_base == 0x140000);
}

void Test2x() {
  sp::Band bands[3];
  assert(sp::GetBands(2, 720, bands) == 1);
  for (int kind = 0; kind < 2; ++kind) {
    const char* where = kind ? "2x colour" : "2x depth";
    Fields whole = Stock(kOnePass[kind]);
    const Fields band = Band(kOnePass[kind], 2, bands[0]);
    // The one-pass resolve at 2x samples, the select table's selects.
    whole.msaa = sp::kMsaa2X;
    whole.pitch_tiles = xenos::GetSurfacePitchTiles(1280, xenos::MsaaSamples::k2X, false);
    whole.select = kind ? sp::kSampleSelect01 : sp::kSampleSelect0;
    ExpectSameCopy(band, whole, where);
    Expect(band.base_tiles == 0, "base_tiles", band.base_tiles, 0, where);
  }
}

}  // namespace

int main() {
  Test4x();
  Test2x();
  if (failures) {
    std::printf("fh1_scene_band_test: %d checks failed\n", failures);
    return 1;
  }
  std::printf("fh1_scene_band_test: all checks passed\n");
  return 0;
}
