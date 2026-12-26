#include <rex/graphics/vulkan/fh1_screen_raster.h>
#include <rex/graphics/vulkan/fh1_native_scene_host_modes.h>
#include <rex/graphics/xenos.h>
#include <rex/graphics/vulkan/fh1_hud_seed.h>

#include <cstdio>
#include <initializer_list>

namespace {
using namespace rex::graphics::vulkan::fh1;

constexpr bool CheckResolveEvidence() {
  ResolveProducerRaster producers;
  if (producers.Evidence() != ResolveEvidence::kAbsent) return false;
  producers.Add(false, false);
  if (producers.Evidence() != ResolveEvidence::kUnknown || producers.IsFractional()) return false;
  producers = {};
  producers.Add(true, false);  // A stale fractional bit cannot certify an unknown owner.
  if (producers.Evidence() != ResolveEvidence::kUnknown || producers.IsFractional()) return false;
  producers.Add(true);
  if (producers.Evidence() != ResolveEvidence::kMixed || producers.IsFractional()) return false;
  producers = {};
  producers.Add(true);
  producers.Add(true, false);  // Unknown must poison a previously fractional owner as well.
  if (producers.Evidence() != ResolveEvidence::kMixed || producers.IsFractional()) return false;
  producers = {};
  producers.Add(false, false);
  producers.Add(true);
  if (producers.Evidence() != ResolveEvidence::kMixed || producers.IsFractional()) return false;
  producers = {};
  producers.Add(false);
  if (producers.Evidence() != ResolveEvidence::kInteger || producers.IsFractional()) return false;
  producers = {};
  producers.Add(true);
  return producers.Evidence() == ResolveEvidence::kFractional && producers.IsFractional();
}

constexpr bool CheckResolveTrace() {
  ResolveTraceHistory history;
  if (history.Find(0x100)) return false;
  history.Record({0x100000, 0x100100, 0x1000, 7, ResolveEvidence::kFractional, true});
  const auto* trace = history.Find(0x100);
  if (!trace || !trace->MatchesBase(0x100) || !trace->final_hud) return false;
  history.Record({0x0FF000, 0x0FF000, 0x2000, 9, ResolveEvidence::kMixed, false});
  trace = history.Find(0x100);
  if (!trace || trace->MatchesBase(0x100) || trace->edram_base != 9 ||
      trace->evidence != ResolveEvidence::kMixed || history.Find(0x102))
    return false;
  for (unsigned i = 0; i < 64; ++i)
    history.Record({0x200000, 0x200000, 1, 0, ResolveEvidence::kInteger, false});
  return history.Find(0x200) && !history.Find(0x100);
}

constexpr bool CheckFullSwapNormalization() {
  constexpr uint32_t address = 0x1BDB1000;
  constexpr RasterExtent guest{1280, 720};
  constexpr RasterExtent backing{1280, 1440};
  ResolveTrace integer{address, address, 3768320, 0, ResolveEvidence::kInteger,
                       false, UINT32_MAX, guest, true};
  if (!CanResampleIntegerSwap(&integer, address, address, guest, backing, guest)) return false;
  if (!CanResampleIntegerSwap(&integer, address, address, guest, {2560, 720}, guest)) return false;
  if (CanResampleIntegerSwap(&integer, address, address, guest, {2560, 1440}, guest) ||
      CanResampleIntegerSwap(&integer, address, address, guest, backing, backing) ||
      CanResampleIntegerSwap(&integer, address, address, guest, backing, {1920, 1080}) ||
      CanResampleIntegerSwap(&integer, address, address + 4096, guest, backing, guest) ||
      CanResampleIntegerSwap(nullptr, address, address, guest, backing, guest))
    return false;
  auto other = integer;
  other.destination_base -= 4096;
  if (CanResampleIntegerSwap(&other, address, address, guest, backing, guest)) return false;
  other = integer;
  other.copy_extent = {1280, 256};
  if (CanResampleIntegerSwap(&other, address, address, guest, backing, guest)) return false;
  other = integer;
  other.color = false;
  if (CanResampleIntegerSwap(&other, address, address, guest, backing, guest)) return false;
  other = integer;
  other.written_length = 4;
  if (CanResampleIntegerSwap(&other, address, address, guest, backing, guest)) return false;
  other = integer;
  other.evidence = ResolveEvidence::kMixed;
  if (CanResampleIntegerSwap(&other, address, address, guest, backing, guest)) return false;
  other.evidence = ResolveEvidence::kFractional;
  return !CanResampleIntegerSwap(&other, address, address, guest, backing, guest);
}

constexpr bool CheckMixedHudSwap() {
  constexpr uint32_t address = 0x1BDB1000;
  constexpr RasterExtent guest{1280, 720}, backing{2560, 1440};
  ResolveProducerRaster producers;
  producers.Add(false, false);  // Earlier owner, followed by the dialog's HUD draw.
  producers.Add(true);
  const ResolveTrace dialog{address, address, 3768320, 7, producers.Evidence(), true, 7, guest, true};
  auto check = [&](const ResolveTrace* trace, RasterExtent source, RasterExtent expected,
                   uint32_t packet = 0x1BDB1000, RasterExtent output = {1280, 720}) {
    const auto active = MixedHudSwapExtent(trace, address, packet, guest, source, output);
    return active.width == expected.width && active.height == expected.height;
  };
  for (auto source : {backing, RasterExtent{1280, 1440}, RasterExtent{2560, 720}}) {
    if (!check(&dialog, source, guest) ||
        CanResampleIntegerSwap(&dialog, address, address, guest, source, guest))
      return false;
  }
  if (!check(nullptr, backing, backing) || !check(&dialog, backing, backing, address + 4096) ||
      !check(&dialog, backing, backing, address, {1920, 1080}))
    return false;
  for (auto evidence : {ResolveEvidence::kAbsent, ResolveEvidence::kUnknown,
                        ResolveEvidence::kInteger, ResolveEvidence::kFractional}) {
    auto other = dialog;
    other.evidence = evidence;
    if (!check(&other, backing, backing)) return false;
  }
  auto other = dialog;
  other.final_hud = false;
  if (!check(&other, backing, backing)) return false;
  other = dialog;
  other.expected_hud_base = 8;
  if (!check(&other, backing, backing)) return false;
  other = dialog;
  other.edram_base = other.expected_hud_base = UINT32_MAX;
  if (!check(&other, backing, backing)) return false;
  other = dialog;
  other.written_address -= 4096;
  return check(&other, backing, backing);
}

constexpr bool CheckHostModes() {
  NativeSceneHostModes m{"720", "off", "false", "bilinear", 0, 0};
  if(!CompatibleNativeSceneHostModes(m))return false;
  m.scene_resolution="540";if(CompatibleNativeSceneHostModes(m))return false;m.scene_resolution="720";
  m.vr_mode="cockpit";if(CompatibleNativeSceneHostModes(m))return false;m.vr_mode="off";
  m.ultrawide="true";if(CompatibleNativeSceneHostModes(m))return false;m.ultrawide="false";
  m.present_effect="fsr3";if(CompatibleNativeSceneHostModes(m))return false;m.present_effect="bilinear";
  m.native_width=1;if(CompatibleNativeSceneHostModes(m))return false;m.native_width=0;
  m.native_height=1;if(CompatibleNativeSceneHostModes(m))return false;m.native_height=0;
  return CompatibleNativeSceneHostModes(m) && CompatibleNativeSceneHostModes({});
}
static_assert(CheckHostModes());
static_assert(CheckResolveEvidence());
static_assert(CheckResolveTrace());
static_assert(CheckFullSwapNormalization());
static_assert(CheckMixedHudSwap());
}  // namespace

int main() {
  using namespace rex::graphics::vulkan::fh1;
  constexpr HudSeedSurface color{2560, 1536, 64, true, true, true};
  constexpr auto admits = [=](HudSeedSurface src, HudSeedSurface dst, int sx, int sy,
                              int dx, int dy, bool distinct = true) {
    return CanCopyHudSeed(src, dst, sx, sy, dx, dy, distinct, 64);
  };
  static_assert(admits(color, color, 2560, 1440, 2560, 1440));
  static_assert(!admits(color, color, 2560, 1440, 3840, 2160));
  static_assert(!admits(color, {2559,1440,64,true,true,true}, 2560,1440,2560,1440));
  static_assert(!admits(color, {2560,1439,64,true,true,true}, 2560,1440,2560,1440));
  static_assert(!admits(color, {2560,1440,64,false,true,true}, 2560,1440,2560,1440));
  static_assert(!admits(color, color, 959, 539, 1280, 720));
  static_assert(!admits(color, color, 2560, 1440, 2560, 1440, false));
  static_assert(!admits({2560, 1440, 37, true, true, true},
                        {2560, 1440, 37, true, true, true}, 2560, 1440, 2560, 1440));
  static_assert(!admits({2560,1439,64,true,true,true}, color, 2560,1440,2560,1440));
  static_assert(!admits(color, {2560,1440,37,true,true,true}, 2560,1440,2560,1440));
  static_assert(!admits(color, {2560,1440,64,true,true,false}, 2560,1440,2560,1440));
  static_assert(!admits({2560,1440,64,true,false,true}, color, 2560,1440,2560,1440));
  static_assert(!admits({2560,1440,64,false,true,true}, color, 2560,1440,2560,1440));
  unsigned failures = 0;
  auto check = [&](bool result) { failures += !result; };
  // Actual cockpit producer and downsample chain, with either viewport Y sign.
  for (unsigned width : {512u, 256u, 128u, 64u}) {
    const unsigned height = width * 9 / 16;
    for (float sign : {-1.0f, 1.0f}) {
      const float x = width / 2.0f, y = sign * height / 2.0f;
      check(IsInstrumentViewport(1280, true, true, x, y, width, height));
      check(!IsNativeScreenViewport(1280, true, true, x, y, width, height));
      check(!IsInstrumentViewport(640, true, true, x, y, width, height));
      check(!IsInstrumentViewport(1280, true, true, x, y, 1280, 720));
      check(!IsInstrumentViewport(1280, false, true, x, y, width, height));
      check(!IsInstrumentViewport(1280, true, true, x + 0.5f, y, width, height));
    }
  }
  // Preserve the existing policy for display, padded bloom, square reflections,
  // software viewports, unsupported pitches and dimensions close to the family.
  for (unsigned pitch : {1280u, 640u, 320u, 160u, 80u, 512u}) {
    for (unsigned width : {1280u, 640u, 512u, 320u, 256u, 160u, 128u, 80u, 64u}) {
      for (unsigned height : {720u, 360u, 288u, 192u, 144u, 96u, 72u, 45u, 36u, width}) {
        for (bool xe : {false, true})
          for (bool ye : {false, true}) {
            const float x = width / 2.0f, y = -height / 2.0f;
            const bool supported = pitch == 1280 || pitch == 640 || pitch == 320 || pitch == 160;
            const bool prior = supported && IsDisplayViewport(xe, ye, x, y, width, height);
            const bool instrument = IsInstrumentViewport(pitch, xe, ye, x, y, width, height);
            check(IsNativeScreenViewport(pitch, xe, ye, x, y, width, height) ==
                  (prior && !instrument));
          }
      }
    }
  }
  // Square faces remain integer; padded bloom and cinematic display remain native.
  check(!IsNativeScreenViewport(1280, true, true, 256, -256, 512, 512));
  check(IsNativeScreenViewport(1280, true, true, 160, -96, 320, 192));
  check(IsNativeScreenViewport(1280, true, true, 80, -96, 160, 192));
  check(IsNativeScreenViewport(1280, true, true, 640, -232, 1280, 464));
  check(IsNativeScreenViewport(1280, false, false, 1, 1, 1280, 720));
  check(!IsNativeScreenViewport(1280, false, false, 1, 1, 512, 288));
  // Both reflection and bloom can use the same pitch. The producer viewport
  // distinguishes their coordinate systems even when they resolve to same-width textures.
  check(!IsFractionalSceneViewport(1280, true, true, 256, -256, 512, 512));
  check(!IsFractionalSceneViewport(1280, true, true, 256, -144, 512, 288));
  const bool reflection = IsFractionalSceneViewport(320, true, true, 160, -160, 320, 320);
  const bool bloom = IsFractionalSceneViewport(320, true, true, 160, -96, 320, 192);
  check(!reflection);
  check(bloom);
  ResolveProducerRaster reflection_resolve;
  reflection_resolve.Add(reflection);
  check(!reflection_resolve.IsFractional() && !reflection_resolve.IsMixed());
  ResolveProducerRaster bloom_resolve;
  bloom_resolve.Add(bloom);
  bloom_resolve.Add(bloom);
  check(bloom_resolve.IsFractional() && !bloom_resolve.IsMixed());
  bloom_resolve.Add(reflection);
  check(!bloom_resolve.IsFractional() && bloom_resolve.IsMixed());
  check(!ResolveProducerRaster{}.IsFractional());
  check(IsFractionalSceneViewport(80, true, true, 40, -22.5f, 80, 45));
  check(!IsFractionalSceneViewport(80, true, true, 40, -40, 80, 80));

  constexpr RasterExtent device_pixels{16384, 16384};
  const auto standard = GetNativeSceneRaster({1920, 1080}, {3840, 2160}, device_pixels, 7);
  check(standard.IsEnabled() && standard.backing_scale.width == 3 &&
        standard.backing_scale.height == 3 && standard.scene.width == 1920 &&
        standard.hud.width == 3840);
  const auto asymmetric = GetNativeSceneRaster({2501, 751}, {1280, 720}, device_pixels, 7);
  check(asymmetric.IsEnabled() && asymmetric.backing_scale.width == 2 &&
        asymmetric.backing_scale.height == 2 && asymmetric.scene.height == 751);
  const auto wide = GetNativeSceneRaster({7681, 719}, {1280, 720}, device_pixels, 7);
  check(wide.IsEnabled() && wide.backing_scale.width == 7 && wide.backing_scale.height == 1);
  const auto subnative = GetNativeSceneRaster({959, 539}, {1280, 720}, device_pixels, 7);
  check(subnative.IsEnabled() && subnative.backing_scale.width == 1 &&
        subnative.backing_scale.height == 2);
  const auto subnative_short_device = GetNativeSceneRaster({959, 539}, {1280, 720}, {4096, 1024}, 7);
  check(subnative_short_device.IsEnabled() && subnative_short_device.backing_scale.width == 2 &&
        subnative_short_device.backing_scale.height == 1);
  check(!GetNativeSceneRaster({0, 720}, {1280, 720}, device_pixels, 7).IsEnabled());
  check(!GetNativeSceneRaster({8961, 720}, {1280, 720}, device_pixels, 7).IsEnabled());
  check(!GetNativeSceneRaster({3001, 700}, {1280, 720}, {3200, 1024}, 7).IsEnabled());
  check(!GetNativeSceneRaster({UINT32_MAX, 720}, {1280, 720}, device_pixels, 7).IsEnabled());

  unsigned offset = 0, extent = 2560;
  ScaleRasterScissor(offset, extent, 1920, 2560);
  check(offset == 0 && extent == 1920);
  offset = 1;
  extent = 4;
  ScaleRasterScissor(offset, extent, 1920, 2560);
  check(offset == 0 && extent == 4);
  offset = 5;
  extent = 0;
  ScaleRasterScissor(offset, extent, 1920, 2560);
  check(offset == 3 && extent == 0);
  offset = 0;
  extent = 1440;
  ScaleRasterScissor(offset, extent, 751, 1440);
  check(offset == 0 && extent == 751);
  offset = 320;
  extent = 320;
  ScaleRasterScissor(offset, extent, 959, 1280);
  check(offset == 239 && extent == 241);

  check(SupportsFractionalPredicatedTiles({1920, 1080}, {2560, 1440}));
  check(SupportsFractionalPredicatedTiles({2560, 1080}, {2560, 1440}));
  check(!SupportsFractionalPredicatedTiles({2501, 751}, {2560, 1440}));
  check(!SupportsFractionalPredicatedTiles({959, 539}, {1280, 1440}));

  constexpr RasterExtent scene_backing{2560, 1440};
  constexpr RasterExtent exact_1080p{1920, 1080};
  constexpr RasterExtent odd_1080p{1919, 1079};
  check(KeepIntegerRaster(exact_1080p, scene_backing, true, false, false, true));
  check(KeepIntegerRaster({2560, 1080}, scene_backing, true, false, false, true));
  check(!KeepIntegerRaster(exact_1080p, scene_backing, true, false, false, false));
  check(KeepIntegerRaster(odd_1080p, scene_backing, true, false, false, true));
  check(!KeepIntegerRaster(exact_1080p, scene_backing, false, false, false, true));
  check(!KeepIntegerRaster(scene_backing, scene_backing, true, false, false, true));
  check(KeepIntegerRaster(exact_1080p, scene_backing, false, true, false, true));

  // The copied TU4 profile draws the 720p HUD on the seeded color target.
  // Guest draw and resolve use different packed views of the same base.
  using Color = rex::graphics::xenos::ColorRenderTargetFormat;
  constexpr RasterExtent hud720{1280, 720};
  constexpr RasterExtent asymmetric_backing{1280, 1440};
  const auto hud_target = [hud720](unsigned expected, unsigned actual, bool one_sample,
                              Color format, bool offset = false) {
    return IsNative720pHudTarget(hud720, expected, actual, 1280, one_sample, format, offset);
  };
  const bool hud_draw = hud_target(0, 0, true, Color::k_2_10_10_10_AS_10_10_10_10);
  const bool hud_copy = hud_target(0, 0, true, Color::k_2_10_10_10);
  check(hud_draw && hud_copy);
  check(!KeepIntegerRaster(hud720, asymmetric_backing, true, false, hud_draw, false));
  check(KeepIntegerRaster(hud720, asymmetric_backing, true, false, false, false));
  check(KeepIntegerRaster(hud720, asymmetric_backing, true, true, hud_draw, false));
  ResolveProducerRaster hud_producer;
  const bool final_hud_resolve = IsNative720pHudResolve(hud_copy, true, hud720, false);
  check(final_hud_resolve && !hud_producer.IsFractional());
  hud_producer.Add(true);
  check(final_hud_resolve && hud_producer.IsFractional());
  hud_producer.Add(false);
  check(final_hud_resolve && !hud_producer.IsFractional());
  check(!IsNative720pHudResolve(hud_target(UINT32_MAX, 0, true, Color::k_2_10_10_10),
                                true, hud720, false));
  check(!IsNative720pHudResolve(hud_target(0, 1, true, Color::k_2_10_10_10),
                                true, hud720, false));
  check(!IsNative720pHudResolve(hud_target(0, 0, false, Color::k_2_10_10_10),
                                true, hud720, false));
  check(!IsNative720pHudResolve(hud_target(0, 0, true, Color::k_2_10_10_10, true),
                                true, {1280, 256}, true));
  check(!IsNative720pHudResolve(hud_copy, false, hud720, false));
  check(!IsNative720pHudResolve(hud_copy, true, {1280, 256}, false));
  check(!IsNative720pHudResolve(hud_copy, true, hud720, true));
  check(!hud_target(0, 0, true, Color::k_8_8_8_8));
  check(!IsNative720pHudTarget({1920, 1080}, 0, 0, 1280, true, Color::k_2_10_10_10, false));

  // #785: the race intro's three 1280x256 tiles on the 1080p HUD target (raster 0.75).
  FractionalTileResolve tile{};
  check(GetFractionalTileResolve(0, -256, 0.75f, 0.75f, 1280, 256, tile) && tile.x == 0 &&
        tile.y == 192 && tile.width == 960 && tile.height == 192);
  check(GetFractionalTileResolve(0, -512, 0.75f, 0.75f, 1280, 208, tile) && tile.x == 0 &&
        tile.y == 384 && tile.width == 960 && tile.height == 160);
  // Columns too; the moved copy never grows past the tile.
  check(GetFractionalTileResolve(-640, 0, 0.75f, 0.75f, 640, 720, tile) && tile.x == 480 &&
        tile.y == 0 && tile.width == 480 && tile.height == 544);
  check(GetFractionalTileResolve(0, -256, 1.0f, 0.75f, 1280, 8, tile) && tile.width == 1280 &&
        tile.height == 8);
  // Nothing moves: the first tile, an untiled resolve, an integer raster (1440p, 4K), a
  // position off the 8-pixel alignment (0.75 * 8 = 6), a positive offset.
  check(!GetFractionalTileResolve(0, 0, 0.75f, 0.75f, 1280, 256, tile));
  check(!GetFractionalTileResolve(0, -256, 1.0f, 1.0f, 1280, 256, tile));
  check(!GetFractionalTileResolve(0, -8, 0.75f, 0.75f, 1280, 256, tile));
  check(!GetFractionalTileResolve(0, 256, 0.75f, 0.75f, 1280, 256, tile));
  check(!GetFractionalTileResolve(0, -256, 0.75f, 0.75f, 1280, 0, tile));
  check(!GetFractionalTileResolve(0, -256, 1.5f, 0.75f, 1280, 256, tile));
  // 0900 (FH1 #827): the scene tiles' place in the frame for the marked FM4 shadow fetch. The
  // frame's viewport (scale 640, -360; offset 640, 360) starts in the target: no offset.
  check(TileFrameOrigin(true, 640.0f, 640.0f, 0, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, 0, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, 0, 2.0f) == 0.0f);
  // The second and third tiles, moved up by the window offset: 256 and 512 rows, in host
  // pixels at render scale 1, at render scale 2 and on the 1080p raster (0.75 of scale 2).
  check(TileFrameOrigin(true, -360.0f, 360.0f, -256, 1.0f) == 256.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -512, 1.0f) == 512.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -256, 2.0f) == 512.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -512, 2.0f) == 1024.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -256, 1.5f) == 384.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -512, 1.5f) == 768.0f);
  // The same tiles moved by the viewport's own offset, either scale sign, columns too.
  check(TileFrameOrigin(true, -360.0f, 104.0f, 0, 1.0f) == 256.0f);
  check(TileFrameOrigin(true, 360.0f, -152.0f, 0, 1.0f) == 512.0f);
  check(TileFrameOrigin(true, 640.0f, 0.0f, 0, 1.0f) == 640.0f);
  check(TileFrameOrigin(true, 640.0f, 640.0f, -640, 2.0f) == 1280.0f);
  // A half-pixel offset is not a tile, and a tile with one is still 256 rows up.
  check(TileFrameOrigin(true, -360.0f, 359.5f, 0, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.5f, 0, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.5f, -256, 1.0f) == 256.0f);
  // No offset: a viewport inside the target (a small view further down), a disabled axis, a
  // value no frame has.
  check(TileFrameOrigin(true, -64.0f, 400.0f, 0, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, 256, 1.0f) == 0.0f);
  check(TileFrameOrigin(false, -360.0f, 360.0f, -256, 1.0f) == 0.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -8192, 1.0f) == 8192.0f);
  check(TileFrameOrigin(true, -360.0f, 360.0f, -8193, 1.0f) == 0.0f);
  {
    const float zero = 0.0f, not_a_number = zero / zero;
    check(TileFrameOrigin(true, not_a_number, 360.0f, -256, 1.0f) == 0.0f);
    check(TileFrameOrigin(true, -360.0f, not_a_number, -256, 1.0f) == 0.0f);
  }
  // #879: a whole picture drawn on the 1080p HUD target (raster 0.75 of render scale 2) is
  // copied back from the raster's part: a Big Shot's tile, a movie's frame, a photo's thumbnail.
  FractionalReadback copy{};
  check(GetFractionalReadback(1280, 720, 2, 2, 0.75f, 0.75f, 40, copy) && copy.width == 1280 &&
        copy.height == 720 && copy.raster_width == 1920 && copy.raster_height == 1080 &&
        copy.pitch_tiles == 40 && copy.valid());
  check(GetFractionalReadback(640, 360, 2, 2, 0.75f, 0.75f, 20, copy) && copy.raster_width == 960 &&
        copy.raster_height == 540);
  check(GetFractionalReadback(416, 240, 2, 2, 0.75f, 0.75f, 13, copy) && copy.raster_width == 624 &&
        copy.raster_height == 360);
  // Nothing changes: an integer raster (1440p, 4K), an empty copy, a part that is not whole
  // host pixels, a copy wider than its texture.
  copy = {};
  check(!GetFractionalReadback(1280, 720, 2, 2, 1.0f, 1.0f, 40, copy) && !copy.valid());
  check(!GetFractionalReadback(1280, 720, 3, 3, 1.0f, 1.0f, 40, copy));
  check(!GetFractionalReadback(0, 720, 2, 2, 0.75f, 0.75f, 40, copy));
  check(!GetFractionalReadback(1280, 0, 2, 2, 0.75f, 0.75f, 40, copy));
  check(!GetFractionalReadback(1280, 720, 2, 2, 0.77f, 0.75f, 40, copy));
  check(!GetFractionalReadback(1280, 720, 2, 2, 0.75f, 1.5f, 40, copy));
  check(!GetFractionalReadback(1280, 720, 2, 2, 0.75f, 0.75f, 39, copy));
  check(!GetFractionalReadback(1280, 720, 2, 2, 0.75f, 0.75f, 0, copy) && !copy.valid());
  // A copy narrower than its texture keeps the ordinary copy: its run of tiles holds other
  // pictures (the car picture's two views, 608 and 160 wide, in a 768x288 texture: 24 tiles; a
  // 640x360 or 256x256 corner of a 1280-pixel pitch). One that ends in the last tile column is
  // whole (768 and 750 of 24 tiles).
  check(!GetFractionalReadback(608, 288, 2, 2, 0.75f, 0.75f, 24, copy) && !copy.valid());
  check(!GetFractionalReadback(160, 288, 2, 2, 0.75f, 0.75f, 24, copy) && !copy.valid());
  check(!GetFractionalReadback(736, 288, 2, 2, 0.75f, 0.75f, 24, copy) && !copy.valid());
  check(!GetFractionalReadback(640, 360, 2, 2, 0.75f, 0.75f, 40, copy) && !copy.valid());
  check(!GetFractionalReadback(256, 256, 2, 2, 0.75f, 0.75f, 40, copy) && !copy.valid());
  check(GetFractionalReadback(768, 288, 2, 2, 0.75f, 0.75f, 24, copy) &&
        copy.raster_width == 1152 && copy.raster_height == 432 && copy.pitch_tiles == 24);
  check(GetFractionalReadback(744, 288, 2, 2, 0.75f, 0.75f, 24, copy) && copy.raster_width == 1116);
  copy = {};
  // A guest pixel covers 1.5 host pixels there: one whole and half of its neighbour, in turn.
  const auto near = [](float a, float b) { return a - b < 1e-5f && b - a < 1e-5f; };
  RasterTaps taps = GetRasterTaps(0, 1280, 1920);
  check(taps.first == 0 && near(taps.weights[0], 2.0f / 3) && near(taps.weights[1], 1.0f / 3) &&
        taps.weights[2] == 0.0f && taps.weights[3] == 0.0f);
  taps = GetRasterTaps(1, 1280, 1920);
  check(taps.first == 1 && near(taps.weights[0], 1.0f / 3) && near(taps.weights[1], 2.0f / 3) &&
        taps.weights[2] == 0.0f);
  taps = GetRasterTaps(1279, 1280, 1920);
  check(taps.first == 1918 && near(taps.weights[0], 1.0f / 3) && near(taps.weights[1], 2.0f / 3));
  // Every host pixel of the picture is used once in all, and nothing outside it.
  for (unsigned size : {1280u, 720u, 640u, 360u, 416u, 240u}) {
    for (unsigned raster : {size * 3 / 2, size * 2, size * 9 / 4, size * 3, size}) {
      float used[8] = {};
      bool inside = true;
      for (unsigned guest = 0; guest < 2; ++guest) {
        taps = GetRasterTaps(guest, size, raster);
        float sum = 0.0f;
        for (unsigned i = 0; i < 4; ++i) {
          sum += taps.weights[i];
          if (taps.weights[i] > 0.0f)
            used[taps.first + i] += taps.weights[i] * raster / size;
        }
        check(near(sum, 1.0f));
      }
      taps = GetRasterTaps(size - 1, size, raster);
      for (unsigned i = 0; i < 4; ++i)
        inside &= taps.weights[i] <= 1e-5f || taps.first + i < raster;
      check(inside);
      for (unsigned host = 0; host + 1 < 2 * raster / size; ++host)
        check(near(used[host], 1.0f));
    }
  }
  std::printf("FH1 instrument/native raster policy: %u failures\n", failures);
  return failures ? 1 : 0;
}
