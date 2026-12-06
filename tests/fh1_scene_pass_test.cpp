// FH1 native renderer R1 (patch 0690): the scene scope of the test switch, the routing rule, the
// resolve's bands and sample selects, the perturbation switch (rex/graphics/fh1_scene_pass.h).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/fh1_scene_pass.h>

#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace rex::graphics::fh1_scene_pass;

namespace {

DrawFields SceneDraw() {
  DrawFields f;
  f.surface_pitch = 1280;
  f.msaa = kMsaa1X;
  f.color_base = 0;
  f.color_storage_format = kColorFormat7e3;
  f.depth_base = 720;
  f.depth_format = kDepthFormatD24FS8;
  f.edram_mode = kEdramModeColorDepth;
  f.primitive_type = 4;  // triangle list
  f.z_enable = true;
  f.z_write = true;
  f.z_function = 3;  // LEQUAL
  f.color_mask = 0xF;
  return f;
}

DrawFields ClearView() {
  DrawFields f = SceneDraw();
  f.surface_pitch = 640;
  f.msaa = kMsaa4X;
  f.primitive_type = kPrimitiveRectangleList;
  f.window_space_xy = true;
  f.z_function = kCompareAlways;
  f.stencil_enable = true;
  return f;
}

// The tiled scene's layout (scenario 0): pitch 1280 at 4x, depth at tile 1024.
DrawFields TiledDraw() {
  DrawFields f = SceneDraw();
  f.msaa = kMsaa4X;
  f.depth_base = 1024;
  return f;
}

DrawFields NoTarget() {
  DrawFields f = SceneDraw();
  f.surface_pitch = 320;  // any binding
  f.color_mask = 0;
  f.z_enable = false;
  f.z_write = false;
  return f;
}

// A scope past the session's first scene (armed): the clear-view pair, its clearing colour
// resolve, the swap.
Scope ArmedScope() {
  Scope scope;
  scope.OnDraw(ClearView());
  assert(scope.OnDraw(ClearView()).opened);
  scope.OnClearingColorResolve();
  assert(!scope.OnSwap() && scope.armed());
  return scope;
}

void TestClassify() {
  assert(Classify(SceneDraw()) == Binding::kSignature);
  assert(Classify(ClearView()) == Binding::kClearView);
  assert(IsClearViewDraw(ClearView()));
  // Formats 3 and 12 have one storage format: the caller passes the storage format.
  DrawFields f = SceneDraw();
  f.color_storage_format = 6;  // k_16_16_16_16_FLOAT, not the scene's
  assert(Classify(f) == Binding::kOther);
  f = SceneDraw();
  f.depth_base = 1024;
  assert(Classify(f) == Binding::kOther);
  f = SceneDraw();
  f.color_base = 1440;
  assert(Classify(f) == Binding::kOther);
  f = SceneDraw();
  f.depth_format = 0;  // D24S8
  assert(Classify(f) == Binding::kOther);
  assert(Classify(TiledDraw()) == Binding::kOther);
  // 1280 at 2x (the two-tile scenes) and 640 at 1x are neither.
  f = SceneDraw();
  f.msaa = kMsaa2X;
  assert(Classify(f) == Binding::kOther);
  f = ClearView();
  f.msaa = kMsaa1X;
  assert(Classify(f) == Binding::kOther);
  // A clear view that is not the clear (no ALWAYS, not window space, not a rectangle) does not
  // open a scope, but is routed as the clear view's layout inside one.
  f = ClearView();
  f.z_function = 3;
  assert(!IsClearViewDraw(f) && Classify(f) == Binding::kClearView);
  f = ClearView();
  f.window_space_xy = false;
  assert(!IsClearViewDraw(f));
  f = ClearView();
  f.primitive_type = 4;
  assert(!IsClearViewDraw(f));
  f = ClearView();
  f.z_write = false;
  assert(!IsClearViewDraw(f));
  f = ClearView();
  f.edram_mode = 5;  // depth only
  assert(!IsClearViewDraw(f));
  f = ClearView();
  f.z_enable = false;  // writing depth needs the test on
  assert(!IsClearViewDraw(f));
  // The half-pitch view is the 4x one only: 640 at 2x is another layout and opens no scope.
  f = ClearView();
  f.msaa = kMsaa2X;
  assert(Classify(f) == Binding::kOther);
  assert(HasNoTarget(NoTarget()));
  assert(!HasNoTarget(SceneDraw()));
  f = NoTarget();
  f.stencil_enable = true;
  assert(!HasNoTarget(f));
  f = NoTarget();
  f.color_mask = 1;
  assert(!HasNoTarget(f));
  f.edram_mode = 5;  // depth only: the colour mask does not count
  assert(HasNoTarget(f));
}

void TestScope() {
  Scope scope = ArmedScope();
  // Before the scene: shadow maps, pre-pass (1x at tile 0), the tiled layout: nothing happens.
  DrawFields prepass = SceneDraw();
  prepass.depth_base = 0;
  assert(!scope.OnDraw(prepass).routed);
  assert(!scope.OnDraw(SceneDraw()).routed);  // the scene's layout before its clear
  assert(scope.OnDraw(SceneDraw()).fault == Fault::kNone);
  assert(scope.state() == State::kIdle);
  // A resolve before the scope is stock.
  assert(!scope.TakesResolve(SceneDraw(), false, 0));
  // The two clear views open it and are routed at twice their coordinates.
  Route r = scope.OnDraw(ClearView());
  assert(r.opened && r.routed && r.clear_view && !r.no_target);
  r = scope.OnDraw(ClearView());
  assert(!r.opened && r.routed && r.clear_view);
  r = scope.OnDraw(SceneDraw());
  assert(r.routed && !r.clear_view && r.fault == Fault::kNone);
  // A no-target draw with any binding stays on the image (its render pass).
  r = scope.OnDraw(NoTarget());
  assert(r.routed && r.no_target);
  // Another binding with a target: stock, a fault.
  r = scope.OnDraw(TiledDraw());
  assert(!r.routed && r.fault == Fault::kNotRouted);
  assert(scope.active());
  // Resolves: depth (source 4) and colour 0 of the signature; colour 1 and other layouts stock.
  assert(scope.TakesResolve(SceneDraw(), true, 4));
  assert(scope.TakesResolve(SceneDraw(), false, 0));
  assert(!scope.TakesResolve(SceneDraw(), false, 1));
  assert(!scope.TakesResolve(TiledDraw(), false, 0));
  assert(!scope.TakesResolve(ClearView(), false, 0));
  scope.OnClearingColorResolve();
  assert(scope.state() == State::kResolved);
  assert(!scope.TakesResolve(SceneDraw(), false, 0));
  // The post chain's clear view ends it, unrouted, no fault; nothing reopens it.
  r = scope.OnDraw(ClearView());
  assert(!r.routed && r.fault == Fault::kNone && scope.state() == State::kDone);
  r = scope.OnDraw(ClearView());
  assert(!r.routed && !r.opened);
  r = scope.OnDraw(SceneDraw());
  assert(!r.routed && r.fault == Fault::kNone);
  assert(!scope.OnSwap());
  assert(scope.state() == State::kIdle);

  // A draw to the scene's surface right after its last resolve is a fault; a no-target one not.
  scope.OnDraw(ClearView());
  scope.OnClearingColorResolve();
  r = scope.OnDraw(SceneDraw());
  assert(!r.routed && r.fault == Fault::kResolvedSignatureDraw);
  scope.OnSwap();
  scope.OnDraw(ClearView());
  scope.OnClearingColorResolve();
  DrawFields quiet = SceneDraw();
  quiet.color_mask = 0;
  quiet.z_enable = false;
  r = scope.OnDraw(quiet);
  assert(r.fault == Fault::kNone && scope.state() == State::kDone);
  scope.OnSwap();

  // No clearing colour resolve before the swap.
  scope.OnDraw(ClearView());
  scope.OnDraw(SceneDraw());
  assert(scope.OnSwap());
  // A colour resolve without a clear does not end the scope (the caller only calls
  // OnClearingColorResolve for a clearing one).
  scope.OnDraw(ClearView());
  assert(scope.TakesResolve(SceneDraw(), false, 0));
  assert(scope.active());
  // Abort: nothing more this frame.
  scope.Abort();
  assert(!scope.OnDraw(SceneDraw()).routed && !scope.OnDraw(ClearView()).opened);
  assert(!scope.OnSwap());
}

// The rules the scope test above leaves open.
void TestScopeEdges() {
  Scope scope = ArmedScope();
  // In Idle only the clear itself opens the scope, not any draw with the clear view's binding.
  DrawFields f = ClearView();
  f.z_function = 3;  // LEQUAL
  Route r = scope.OnDraw(f);
  assert(!r.opened && !r.routed && scope.state() == State::kIdle);
  f = ClearView();
  f.primitive_type = 4;  // a triangle list
  assert(!scope.OnDraw(f).opened);
  f = ClearView();
  f.window_space_xy = false;
  assert(!scope.OnDraw(f).opened);
  f = ClearView();
  f.z_write = false;
  assert(!scope.OnDraw(f).opened);
  f = ClearView();
  f.edram_mode = 0;
  assert(!scope.OnDraw(f).opened);
  assert(scope.state() == State::kIdle);

  // A clearing colour resolve outside an active scope moves nothing.
  scope.OnClearingColorResolve();
  assert(scope.state() == State::kIdle);
  scope.OnDraw(ClearView());
  scope.Abort();
  scope.OnClearingColorResolve();
  assert(scope.state() == State::kDone);
  assert(!scope.OnSwap());

  // Resolved at the swap (no draw after the resolve): the scene was handed off, not open.
  scope.OnDraw(ClearView());
  scope.OnClearingColorResolve();
  assert(scope.state() == State::kResolved);
  assert(!scope.OnSwap());
  assert(scope.state() == State::kIdle);
}

// The session's start (the hook runs before the arming: one ss_f_resolved_draw in the first
// scoped frame of every run). The game's first use of the scene's bases is the post chain with no
// scene before it: one clear view, a 320x192 render on the 1x surface, its clearing colour resolve
// (320x192, colour only), then a mip chain on the 1x surface. It stays stock; the scene's
// clear-view pair arms the scope.
void TestStartUpOrder() {
  Scope scope;
  assert(!scope.armed() && scope.state() == State::kIdle);
  DrawFields small = SceneDraw();  // the 320x192 render and the mip chain: 1x surface, no depth
  small.z_enable = false;
  small.z_write = false;
  small.primitive_type = kPrimitiveRectangleList;
  small.window_space_xy = true;
  Route r = scope.OnDraw(ClearView());
  assert(!r.opened && !r.routed && r.fault == Fault::kNone && scope.state() == State::kIdle);
  r = scope.OnDraw(small);
  assert(!r.routed && r.fault == Fault::kNone && scope.state() == State::kIdle);
  assert(!scope.TakesResolve(small, false, 0));  // its resolve is stock
  scope.OnClearingColorResolve();
  assert(scope.state() == State::kIdle);
  for (int i = 0; i < 8; ++i) {
    r = scope.OnDraw(small);
    assert(!r.routed && r.fault == Fault::kNone);
  }
  // Another single clear view in the frame does not arm it either.
  assert(!scope.OnDraw(ClearView()).routed);
  assert(!scope.OnDraw(small).routed && !scope.armed());
  assert(!scope.OnSwap());
  // A clear view at a frame's end and one at the next frame's start are not the pair.
  scope.OnDraw(ClearView());
  assert(!scope.OnSwap());
  r = scope.OnDraw(ClearView());
  assert(!r.opened && !r.routed && !scope.armed());
  assert(!scope.OnDraw(small).routed);
  assert(!scope.OnSwap());

  // The first scene: its first clear view is stock, the second opens the scope.
  r = scope.OnDraw(ClearView());
  assert(!r.opened && !r.routed);
  r = scope.OnDraw(ClearView());
  assert(r.opened && r.routed && r.clear_view && scope.armed() && scope.active());
  assert(scope.OnDraw(SceneDraw()).routed);
  assert(scope.TakesResolve(SceneDraw(), true, 4) && scope.TakesResolve(SceneDraw(), false, 0));
  assert(EndAtClearingColorResolve(scope, [] { return true; }));
  r = scope.OnDraw(NoTarget());
  assert(r.fault == Fault::kNone && scope.state() == State::kDone);
  assert(!scope.OnSwap());
  // Armed: every later frame opens at its first clear view; Abort and the swap keep it armed.
  r = scope.OnDraw(ClearView());
  assert(r.opened && r.routed);
  assert(scope.OnDraw(ClearView()).routed);
  scope.Abort();
  assert(!scope.OnSwap() && scope.armed());
  assert(scope.OnDraw(ClearView()).opened);
  assert(scope.OnSwap());
  // Once armed, the post chain without the scene opens a scope at its one clear view and is
  // counted (the acceptance's 2 clear views in every scoped frame catch it).
  assert(scope.OnDraw(ClearView()).opened);
  assert(scope.OnDraw(small).routed);
  scope.OnClearingColorResolve();
  assert(scope.OnDraw(small).fault == Fault::kResolvedSignatureDraw);
  assert(!scope.OnSwap());
}

// The clearing colour resolve's hand-off (ReIGlue#89 review): the scope is Resolved only after a
// hand-off that completed; a 1x target that could not be made fails the resolve and keeps it open.
void TestHandOffFailure() {
  Scope scope = ArmedScope();
  scope.OnDraw(ClearView());
  scope.OnDraw(SceneDraw());
  int calls = 0;
  // Simulated target-creation failure.
  assert(!EndAtClearingColorResolve(scope, [&] {
    ++calls;
    return false;
  }));
  assert(calls == 1 && scope.active());
  // Still the scene's: the draws after it stay on the image, its next resolve is taken.
  assert(scope.OnDraw(SceneDraw()).routed);
  assert(scope.TakesResolve(SceneDraw(), false, 0));
  // The next clearing colour resolve hands off again; now it completes.
  assert(EndAtClearingColorResolve(scope, [&] {
    ++calls;
    return true;
  }));
  assert(calls == 2 && scope.state() == State::kResolved);
  assert(!scope.OnSwap());
  // A failure with no later resolve: the swap sees the scope open (its own hand-off and fault).
  scope.OnDraw(ClearView());
  assert(!EndAtClearingColorResolve(scope, [] { return false; }));
  assert(scope.OnSwap() && scope.state() == State::kIdle);
  // An armed scope does not open at a 640 view at 2x.
  {
    Scope armed = ArmedScope();
    DrawFields view2x = ClearView();
    view2x.msaa = kMsaa2X;
    assert(!armed.OnDraw(view2x).opened && armed.state() == State::kIdle);
  }

  // FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF.
  assert(ParseFailEvery("1") == 1 && ParseFailEvery("50") == 50);
  assert(!ParseFailEvery(nullptr) && !ParseFailEvery("") && !ParseFailEvery("0") &&
         !ParseFailEvery("x") && !ParseFailEvery("5x") && !ParseFailEvery("-3") &&
         !ParseFailEvery("+3"));
  assert(!FailsHandOff(0, 1) && !FailsHandOff(0, 50));
  assert(FailsHandOff(1, 1) && FailsHandOff(1, 2));
  assert(!FailsHandOff(3, 1) && !FailsHandOff(3, 2) && FailsHandOff(3, 3) && !FailsHandOff(3, 4) &&
         FailsHandOff(3, 6));
}

// FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF in the game's order. The scene's hand-off fails, so the
// scope stays open past the scene; what comes next in the frame decides where it ends.
DrawFields SmallRender() {  // the post chain's 320x192 render and mip chain: 1x surface, no depth
  DrawFields f = SceneDraw();
  f.z_enable = false;
  f.z_write = false;
  f.primitive_type = kPrimitiveRectangleList;
  f.window_space_xy = true;
  return f;
}
void FailedSceneHandOff(Scope& scope) {
  assert(scope.OnDraw(ClearView()).opened);
  assert(scope.OnDraw(ClearView()).routed);
  assert(scope.OnDraw(SceneDraw()).routed);
  assert(scope.TakesResolve(SceneDraw(), true, 4));  // the depth resolve
  assert(!EndAtClearingColorResolve(scope, [] { return false; }));
  assert(scope.active());
}
void TestHandOffFailureInFrame() {
  // Free roam: the post chain follows. Its clear view and 320x192 render go to the image, its
  // 320x192 clearing colour resolve is taken and hands off (3 clear views, 3 resolves in the
  // frame), and its next draw on the 1x surface counts one signature draw in Resolved.
  Scope scope = ArmedScope();
  FailedSceneHandOff(scope);
  Route r = scope.OnDraw(NoTarget());  // the one-vertex draws after the scene's resolves
  assert(r.routed && r.no_target && r.fault == Fault::kNone);
  r = scope.OnDraw(ClearView());
  assert(r.routed && r.clear_view && !r.opened);
  assert(scope.OnDraw(SmallRender()).routed);
  assert(scope.TakesResolve(SmallRender(), false, 0));
  assert(EndAtClearingColorResolve(scope, [] { return true; }));
  assert(scope.state() == State::kResolved);
  assert(scope.OnDraw(SmallRender()).fault == Fault::kResolvedSignatureDraw);
  assert(scope.state() == State::kDone && !scope.OnDraw(SmallRender()).routed);
  assert(!scope.OnSwap());

  // Photo mode, the frames before the held copy is shown: a draw to another target comes first
  // (stock, counted as not routed), then the held copy on the 1x surface (routed), whose
  // whole-surface clearing colour resolve is taken and hands off; the post chain's clear view
  // then ends the scope with no fault (2 clear views in the frame).
  FailedSceneHandOff(scope);
  DrawFields other = SceneDraw();
  other.color_base = 1440;
  other.depth_base = 2000;
  r = scope.OnDraw(other);
  assert(!r.routed && r.fault == Fault::kNotRouted && scope.active());
  DrawFields held_copy = SmallRender();
  r = scope.OnDraw(held_copy);
  assert(r.routed && r.fault == Fault::kNone);
  assert(scope.TakesResolve(held_copy, false, 0));
  assert(EndAtClearingColorResolve(scope, [] { return true; }));
  r = scope.OnDraw(ClearView());
  assert(!r.routed && r.fault == Fault::kNone && scope.state() == State::kDone);
  assert(!scope.OnSwap());
}

void TestBands() {
  Band bands[3];
  // 4x: the three tiles' bands.
  assert(PitchTiles(4) == 32);
  assert(GetBands(4, 720, bands) == 3);
  assert(bands[0].first_row == 0 && bands[0].rows == 256 && bands[0].first_tile == 0 &&
         bands[0].edram_base == 0 && bands[0].rows_tiles == 32);
  assert(bands[1].first_row == 256 && bands[1].rows == 256 && bands[1].first_tile == 1024 &&
         bands[1].edram_base == 1024 && bands[1].rows_tiles == 32);
  assert(bands[2].first_row == 512 && bands[2].rows == 208 && bands[2].first_tile == 2048 &&
         bands[2].edram_base == 0 && bands[2].rows_tiles == 26);
  // Each band is at most one EDRAM period: a tile render target's size (1280x256 at 4x).
  for (const Band& band : bands) {
    assert(band.rows_tiles * PitchTiles(4) <= kEdramTiles);
  }
  // 2x: one band, 16 tiles across, 90 rows.
  assert(PitchTiles(2) == 16);
  assert(GetBands(2, 720, bands) == 1);
  assert(bands[0].first_row == 0 && bands[0].rows == 720 && bands[0].first_tile == 0 &&
         bands[0].edram_base == 0 && bands[0].rows_tiles == 90);
  assert(bands[0].rows_tiles * PitchTiles(2) <= kEdramTiles);
  // Shorter resolves, and a height above the surface's.
  assert(GetBands(4, 256, bands) == 1 && bands[0].rows == 256);
  assert(GetBands(4, 264, bands) == 2 && bands[1].rows == 8 && bands[1].rows_tiles == 1);
  assert(GetBands(4, 736, bands) == 3 && bands[2].rows == 208);
  assert(GetBands(2, 736, bands) == 1 && bands[0].rows == 720);
  // Selects: the tiles' colour selects, one depth sample.
  assert(ColorSampleSelect(4) == kSampleSelect0123);
  assert(ColorSampleSelect(2) == kSampleSelect01);
  assert(kDepthSampleSelect == kSampleSelect0);
  assert(GuestMsaa(4) == kMsaa4X && GuestMsaa(2) == kMsaa2X && GuestMsaa(1) == kMsaa1X);
}

void TestPassCause() {
  assert(GetPassCause(true, false, 0, true, 3, true) == PassCause::kFirst);
  assert(GetPassCause(false, false, 0, true, 3, false) == PassCause::kQueryBegin);
  assert(GetPassCause(false, true, 3, true, 4, false) == PassCause::kQueryBegin);
  assert(GetPassCause(false, true, 3, false, 0, false) == PassCause::kQueryEnd);
  assert(GetPassCause(false, true, 3, true, 3, true) == PassCause::kResolve);
  assert(GetPassCause(false, false, 0, false, 0, false) == PassCause::kOther);
}

void TestSwitches() {
  assert(ParseSamples("4") == 4 && ParseSamples("2") == 2);
  assert(!ParseSamples(nullptr) && !ParseSamples("") && !ParseSamples("8") && !ParseSamples("1") &&
         !ParseSamples("4x") && !ParseSamples(" 4"));
  PerturbSpec spec;
  assert(ParsePerturb(nullptr, spec) && spec.kind == Perturb::kNone);
  assert(ParsePerturb("", spec) && spec.kind == Perturb::kNone);
  assert(ParsePerturb("drop", spec) && spec.kind == Perturb::kDrop && spec.draw == 200);
  assert(ParsePerturb("shift:17", spec) && spec.kind == Perturb::kShift && spec.draw == 17);
  assert(ParsePerturb("zbias:0", spec) && spec.kind == Perturb::kZBias && spec.draw == 0);
  assert(!ParsePerturb("drops", spec) && spec.kind == Perturb::kNone);
  assert(!ParsePerturb("drop:", spec) && spec.kind == Perturb::kNone);
  assert(!ParsePerturb("drop:1x", spec));
  assert(!ParsePerturb("bias", spec));
}

void TestCounters() {
  Counters a, b;
  a.scopes = 2;
  a.faults[size_t(Fault::kNotRouted)] = 1;
  a.render_passes[size_t(PassCause::kFirst)] = 2;
  b.scopes = 3;
  b.faults[size_t(Fault::kAtSwap)] = 2;
  b.render_passes[size_t(PassCause::kQueryEnd)] = 5;
  a.Add(b);
  assert(a.scopes == 5 && a.faults_total() == 3 && a.render_passes_total() == 7);
  // Every fault and cause has a name.
  for (size_t i = 1; i < size_t(Fault::kCount); ++i) {
    assert(FaultName(Fault(i))[0] && FaultColumn(Fault(i))[0]);
  }
}

}  // namespace

int main() {
  TestClassify();
  TestScope();
  TestScopeEdges();
  TestStartUpOrder();
  TestHandOffFailure();
  TestHandOffFailureInFrame();
  TestBands();
  TestPassCause();
  TestSwitches();
  TestCounters();
  std::printf("fh1_scene_pass_test: all checks passed\n");
  return 0;
}
