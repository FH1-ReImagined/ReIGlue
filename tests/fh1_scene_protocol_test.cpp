// FH1 native renderer R1 (patch 0691): the game's scene marks, the contract of a granted scope,
// its faults, the re-arm and the feedback word (rex/graphics/fh1_scene_pass.h).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/fh1_scene_pass.h>

#include <cassert>
#include <cstdint>
#include <cstdio>

using namespace rex::graphics::fh1_scene_pass;
namespace h = rex::graphics::fh1_host;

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

DrawFields TiledDraw() {
  DrawFields f = SceneDraw();
  f.msaa = kMsaa4X;
  f.depth_base = 1024;
  return f;
}

DrawFields OtherDraw(uint32_t color_base, uint32_t depth_base) {
  DrawFields f = SceneDraw();
  f.surface_pitch = 320;
  f.color_base = color_base;
  f.depth_base = depth_base;
  return f;
}

DrawFields NoTarget() {
  DrawFields f = OtherDraw(1600, 1800);
  f.color_mask = 0;
  f.z_enable = false;
  f.z_write = false;
  return f;
}

BeginMark Mark(uint32_t serial, bool surface, uint32_t drawn = 2, uint32_t samples = 4) {
  uint32_t w[h::kScenePassBeginWords] = {h::kMagic,
                                         h::kOpScenePassBegin,
                                         serial,
                                         h::kScenePassKindScene,
                                         surface ? h::kScenePassSurface : h::kScenePassProbe,
                                         0,
                                         drawn,
                                         surface ? samples : 0,
                                         1280,
                                         720,
                                         0x40001000u};
  BeginMark m;
  bool ok = ParseBegin(w, h::kScenePassBeginWords, m);
  assert(ok);
  return m;
}

void TestParse() {
  const BeginMark m = Mark(7, true);
  assert(m.serial == 7 && m.kind == 1 && m.surface() && m.scenario_asked == 0 &&
         m.scenario_drawn == 2 && m.samples == 4 && m.width == 1280 && m.height == 720 &&
         m.feedback == 0x40001000u);
  uint32_t w[h::kScenePassBeginWords] = {h::kMagic, h::kOpScenePassBegin};
  BeginMark bad;
  assert(!ParseBegin(w, h::kScenePassBeginWords - 1, bad));
  w[1] = h::kOpScenePassEnd;
  assert(!ParseBegin(w, h::kScenePassBeginWords, bad));
  assert(!Mark(1, false).surface());
  // The ops after the ledger's, and the word layout.
  static_assert(h::kOpScenePassBegin == 0x40 && h::kOpScenePassEnd == 0x41);
  assert(FeedbackWord(true, false, Reason::kNone, 5) == (1u | 5u << 8));
  assert(FeedbackWord(false, true, Reason::kF3Forced, 0x1234567) ==
         (2u | 40u << 2 | 0x234567u << 8));
  assert(((FeedbackWord(false, false, Reason::kF2Image, 0) >> h::kFeedbackReasonShift) &
          h::kFeedbackReasonMask) == uint32_t(Reason::kF2Image));
}

void TestGrant() {
  // A probe is never granted, never a fault.
  Grant g = DecideGrant(Mark(1, false), 4, Reason::kNone, false, true);
  assert(!g.granted && g.fault == FaultKind::kNone && g.reason == Reason::kNone);
  // A lowered scene with the bit set and no cause: granted.
  g = DecideGrant(Mark(1, true), 4, Reason::kNone, false, true);
  assert(g.granted && g.fault == FaultKind::kNone);
  // Granted also if no word was written yet (the backend decides; the game should not lower
  // then, but the scope is fine).
  g = DecideGrant(Mark(1, true), 4, Reason::kNone, false, false);
  assert(g.granted);
  // A static cause the game asked against while the bit said capable: F2.
  g = DecideGrant(Mark(1, true), 4, Reason::kStaticVr, false, true);
  assert(!g.granted && g.fault == FaultKind::kF2 && g.reason == Reason::kStaticVr);
  // The same after the bit was cleared (a frame latched before the game could read it): refused,
  // no new fault.
  g = DecideGrant(Mark(1, true), 4, Reason::kStaticVr, false, false);
  assert(!g.granted && g.fault == FaultKind::kNone && g.reason == Reason::kStaticVr);
  // In a hold: refused without a fault, whatever the bit said.
  g = DecideGrant(Mark(1, true), 4, Reason::kNone, true, true);
  assert(!g.granted && g.fault == FaultKind::kNone);
  g = DecideGrant(Mark(1, true), 4, Reason::kStaticSplit, true, true);
  assert(!g.granted && g.fault == FaultKind::kNone);
  // The mark asks for another scene: tiles drawn, another size, samples.
  g = DecideGrant(Mark(1, true, 0), 4, Reason::kNone, false, true);
  assert(!g.granted && g.fault == FaultKind::kF2 && g.reason == Reason::kStaticMark);
  g = DecideGrant(Mark(1, true, 2, 8), 8, Reason::kNone, false, true);
  assert(!g.granted && g.reason == Reason::kStaticSamples);
  g = DecideGrant(Mark(1, true, 2, 8), 2, Reason::kNone, false, true);  // the switch's samples
  assert(g.granted);
  BeginMark small = Mark(1, true);
  small.height = 368;
  assert(MarkRefusal(small, 4) == Reason::kStaticMark);
}

// A whole scene: begin, the two clear views, draws, no-target draws, the depth then the clearing
// colour resolve, end.
void TestScene() {
  MarkedScope s;
  assert(!s.open());
  MarkClose c = s.Begin(Mark(1, true), true);
  assert(c.fault == FaultKind::kNone && !c.unended && s.state() == MarkState::kArmed);
  MarkRoute r = s.OnDraw(ClearView());
  assert(r.routed && r.clear_view && r.opened && !r.torn && r.fault == FaultKind::kNone);
  assert(s.active());
  r = s.OnDraw(ClearView());
  assert(r.routed && r.clear_view && !r.opened);
  r = s.OnDraw(SceneDraw());
  assert(r.routed && !r.clear_view && r.fault == FaultKind::kNone);
  DrawFields f12 = SceneDraw();  // formats 3 and 12: one storage format
  r = s.OnDraw(f12);
  assert(r.routed);
  DrawFields color_only = SceneDraw();
  color_only.z_enable = color_only.z_write = false;
  assert(s.OnDraw(color_only).routed);
  DrawFields depth_only = SceneDraw();
  depth_only.color_mask = 0;
  assert(s.OnDraw(depth_only).routed);
  r = s.OnDraw(NoTarget());
  assert(r.routed && r.no_target && !r.other);
  r = s.OnDraw(OtherDraw(1600, 1800));
  assert(!r.routed && r.other && r.fault == FaultKind::kNone);
  // Resolves: the signature's depth and colour 0; not another source.
  assert(s.TakesResolve(SceneDraw(), true, 4));
  assert(s.TakesResolve(SceneDraw(), false, 0));
  assert(!s.TakesResolve(SceneDraw(), false, 1));
  assert(!s.TakesResolve(OtherDraw(1600, 1800), false, 0));
  s.OnClearingColorResolve();
  assert(s.state() == MarkState::kResolved);
  assert(!s.TakesResolve(SceneDraw(), false, 0));
  // Resolved: every draw stock; no-target draws and other bindings are fine.
  r = s.OnDraw(NoTarget());
  assert(!r.routed && r.fault == FaultKind::kNone);
  r = s.OnDraw(ClearView());
  assert(!r.routed && r.fault == FaultKind::kNone);
  c = s.End(1);
  assert(c.fault == FaultKind::kNone && !c.hand_off && !c.serial_mismatch && !c.empty);
  assert(!s.open());
  // After PASS_END the same fields are stock again, no fault (the post chain).
  r = s.OnDraw(SceneDraw());
  assert(!r.routed && r.fault == FaultKind::kNone);
  r = s.OnDraw(ClearView());
  assert(!r.routed && !r.opened);
  assert(s.OnSwap().fault == FaultKind::kNone);
}

void TestResolvedDraw() {
  MarkedScope s;
  s.Begin(Mark(2, true), true);
  s.OnDraw(ClearView());
  s.OnClearingColorResolve();
  MarkRoute r = s.OnDraw(SceneDraw());
  assert(!r.routed && r.fault == FaultKind::kF3 && r.reason == Reason::kF3ResolvedDraw);
  DrawFields nothing = SceneDraw();
  nothing.color_mask = 0;
  nothing.z_enable = nothing.z_write = false;
  assert(s.OnDraw(nothing).fault == FaultKind::kNone);
}

void TestFirstDraw() {
  // Not the clear view first: F2, then everything stock (the whole frame stock one-pass).
  MarkedScope s;
  s.Begin(Mark(3, true), true);
  DrawFields other = OtherDraw(1600, 1800);
  MarkRoute r = s.OnDraw(other);
  assert(r.fault == FaultKind::kF2 && r.reason == Reason::kF2FirstDraw && !r.routed);
  assert(s.state() == MarkState::kRefused && !s.granted());
  assert(!s.OnDraw(ClearView()).routed);
  assert(!s.OnDraw(SceneDraw()).routed);
  assert(!s.TakesResolve(SceneDraw(), false, 0));
  MarkClose c = s.End(3);
  assert(c.fault == FaultKind::kNone && !c.hand_off);
  // The scene's colour in another layout first (2x two tiles, split screen): F2 layout.
  s.Begin(Mark(4, true), true);
  DrawFields two_x = SceneDraw();
  two_x.msaa = kMsaa2X;
  two_x.depth_base = 1024;
  r = s.OnDraw(two_x);
  assert(r.fault == FaultKind::kF2 && r.reason == Reason::kF2Layout);
  // The clear view on other bases is not the clear view.
  s.Begin(Mark(5, true), true);
  DrawFields cv = ClearView();
  cv.depth_base = 1024;
  r = s.OnDraw(cv);
  assert(r.fault == FaultKind::kF2);
  // The clear view must write depth with ALWAYS.
  s.Begin(Mark(6, true), true);
  cv = ClearView();
  cv.z_function = 3;
  assert(s.OnDraw(cv).fault == FaultKind::kF2);
}

void TestForced() {
  MarkedScope s;
  s.Begin(Mark(1, true), true);
  MarkRoute r = s.OnDraw(ClearView(), FaultKind::kF2);
  assert(r.fault == FaultKind::kF2 && r.reason == Reason::kF2Forced && !r.routed);
  assert(s.state() == MarkState::kRefused);
  s.Begin(Mark(2, true), true);
  r = s.OnDraw(ClearView(), FaultKind::kF3);
  assert(r.fault == FaultKind::kF3 && r.reason == Reason::kF3Forced && r.routed && r.opened);
  assert(s.active());
  // Only at the first draw.
  r = s.OnDraw(SceneDraw(), FaultKind::kF2);
  assert(r.fault == FaultKind::kNone && r.routed);
  // A forced fault is never taken by a probe.
  s.Begin(Mark(3, false), false);
  assert(s.OnDraw(ClearView(), FaultKind::kF2).fault == FaultKind::kNone);

  FaultSpec spec;
  assert(ParseFaultSpec(nullptr, spec) && spec.kind == FaultKind::kNone);
  assert(ParseFaultSpec("f2:50", spec) && spec.kind == FaultKind::kF2 && spec.every == 50);
  assert(ParseFaultSpec("f3:7", spec) && spec.kind == FaultKind::kF3 && spec.every == 7);
  assert(!ParseFaultSpec("f3:", spec) && spec.kind == FaultKind::kNone);
  assert(!ParseFaultSpec("f4:2", spec));
  assert(!ParseFaultSpec("f2:0", spec));
  assert(!ParseFaultSpec("f2:-3", spec));
  assert(!ParseFaultSpec("f2:3x", spec));
  ParseFaultSpec("f2:3", spec);
  assert(ForcedFault(spec, 1) == FaultKind::kNone && ForcedFault(spec, 3) == FaultKind::kF2 &&
         ForcedFault(spec, 6) == FaultKind::kF2 && ForcedFault(spec, 7) == FaultKind::kNone);
  assert(spec.at == FaultAt::kFirstDraw && !ForcedLateF3(spec, 3));
  // The late positions: an F3 at PASS_END or at the swap, never at the first draw.
  assert(ParseFaultSpec("f3end:4", spec) && spec.kind == FaultKind::kF3 && spec.every == 4 &&
         spec.at == FaultAt::kPassEnd);
  assert(ForcedFault(spec, 4) == FaultKind::kNone);
  assert(ForcedLateF3(spec, 4) && ForcedLateF3(spec, 8) && !ForcedLateF3(spec, 5));
  assert(ParseFaultSpec("f3swap:2", spec) && spec.at == FaultAt::kSwap && spec.every == 2);
  assert(ForcedFault(spec, 2) == FaultKind::kNone && ForcedLateF3(spec, 2));
  assert(!ParseFaultSpec("f2end:2", spec) && spec.every == 0 && !ForcedLateF3(spec, 2));
  assert(!ParseFaultSpec("f3swap:0", spec) && !ParseFaultSpec("f3end", spec));
  assert(ParseFaultSpec("f3:2", spec) && spec.at == FaultAt::kFirstDraw);
}

void TestFlipSamples() {
  // Off, or a count the flip does not know: as asked.
  assert(FlippedSamples(0, 5, 4) == 4 && FlippedSamples(3, 5, 8) == 8 &&
         FlippedSamples(3, 5, 0) == 0);
  // Every 3 granted scopes: 0-2 as asked, 3-5 the other, 6-8 as asked.
  for (uint64_t g = 0; g < 9; ++g) {
    const bool flipped = g >= 3 && g < 6;
    assert(FlippedSamples(3, g, 4) == (flipped ? 2u : 4u));
    assert(FlippedSamples(3, g, 2) == (flipped ? 4u : 2u));
  }
  assert(FlippedSamples(1, 0, 4) == 4 && FlippedSamples(1, 1, 4) == 2 &&
         FlippedSamples(1, 2, 4) == 4);
}

// The recorder's order at a PASS_BEGIN (Fh1SceneSurface::OnPassBegin): the scope still open is
// closed first, its F3 starts a hold, and only then the new scope's grant is decided.
void TestBeginOrder() {
  MarkedScope s;
  Holds holds;
  const uint64_t frame = 10;
  s.Begin(Mark(1, true), true);
  s.OnDraw(ClearView());
  const MarkClose closed = s.Close();
  assert(!s.open() && closed.fault == FaultKind::kF3 && closed.reason == Reason::kF3NoPassEnd &&
         closed.hand_off);
  assert(holds.Fault(closed.reason, frame) == Holds::kFrames);
  const Grant g = DecideGrant(Mark(2, true), 4, Reason::kNone, holds.held(frame), true);
  assert(!g.granted && g.fault == FaultKind::kNone);
  s.Open(Mark(2, true), g.granted);
  assert(s.state() == MarkState::kRefused && s.serial() == 2);
  // Deciding before the close (the old order) would have granted it.
  assert(DecideGrant(Mark(2, true), 4, Reason::kNone, false, true).granted);
}

// Which draws the recorder looks at: a granted scope's, and the first draw of any scope.
void TestWatchesDraws() {
  MarkedScope s;
  assert(!s.watches_draws());
  s.Begin(Mark(1, false), false);  // probe
  assert(s.watches_draws());
  s.OnDraw(TiledDraw());
  assert(!s.watches_draws());
  s.Begin(Mark(2, true), false);  // refused
  assert(s.watches_draws());
  s.OnDraw(ClearView());
  assert(!s.watches_draws());
  s.Begin(Mark(3, true), true);  // granted: every draw until PASS_END
  assert(s.watches_draws());
  s.OnDraw(ClearView());
  assert(s.watches_draws());
  s.OnClearingColorResolve();
  assert(s.watches_draws());
  s.End(3);
  assert(!s.watches_draws());
  // F2 at the first draw: Refused, nothing more to look at.
  s.Begin(Mark(4, true), true);
  s.OnDraw(SceneDraw());
  assert(s.state() == MarkState::kRefused && !s.watches_draws());
}

void TestEnds() {
  MarkedScope s;
  // PASS_END while Active (no clearing colour resolve): F3, hand-off owed.
  s.Begin(Mark(1, true), true);
  s.OnDraw(ClearView());
  MarkClose c = s.End(1);
  assert(c.fault == FaultKind::kF3 && c.reason == Reason::kF3NoClearingResolve && c.hand_off);
  // PASS_END of a granted scope without a draw: empty, no fault.
  s.Begin(Mark(2, true), true);
  c = s.End(2);
  assert(c.empty && c.fault == FaultKind::kNone);
  // Serial mismatch; PASS_END of nothing.
  s.Begin(Mark(3, false), false);
  c = s.End(4);
  assert(c.serial_mismatch && c.fault == FaultKind::kNone);
  c = s.End(4);
  assert(c.serial_mismatch);
  // The swap with a granted scope open: F3 (no PASS_END); Active owes the hand-off.
  s.Begin(Mark(5, true), true);
  s.OnDraw(ClearView());
  c = s.OnSwap();
  assert(c.fault == FaultKind::kF3 && c.reason == Reason::kF3NoPassEnd && c.hand_off);
  assert(!s.open());
  s.Begin(Mark(6, true), true);
  s.OnDraw(ClearView());
  s.OnClearingColorResolve();
  c = s.OnSwap();
  assert(c.fault == FaultKind::kF3 && c.reason == Reason::kF3NoPassEnd && !c.hand_off);
  s.Begin(Mark(7, true), true);
  c = s.OnSwap();
  assert(c.fault == FaultKind::kF3 && c.empty);
  // A probe left open: counted, no fault.
  s.Begin(Mark(8, false), false);
  c = s.OnSwap();
  assert(c.unended && c.fault == FaultKind::kNone);
  // A PASS_BEGIN while a granted scope is open closes it as the swap would.
  s.Begin(Mark(9, true), true);
  s.OnDraw(ClearView());
  c = s.Begin(Mark(10, false), false);
  assert(c.fault == FaultKind::kF3 && c.reason == Reason::kF3NoPassEnd && c.hand_off);
  assert(s.state() == MarkState::kProbe && s.serial() == 10);
  // Refused (asked, not granted).
  c = s.Begin(Mark(11, true), false);
  assert(c.unended && s.state() == MarkState::kRefused);
  assert(!s.OnDraw(ClearView()).routed);
}

void TestTorn() {
  MarkedScope s;
  // Says one-pass, opens with the tiles: torn (and F2).
  s.Begin(Mark(1, true), true);
  MarkRoute r = s.OnDraw(TiledDraw());
  assert(r.torn && r.fault == FaultKind::kF2);
  // Says tiled (a probe), opens with the one-pass clear view: torn, no fault.
  s.Begin(Mark(2, false, 0), false);
  r = s.OnDraw(ClearView());
  assert(r.torn && r.fault == FaultKind::kNone && !r.routed);
  // Only the first draw.
  r = s.OnDraw(ClearView());
  assert(!r.torn);
  // A probe of a one-pass scene (scene_msaa=off, not lowered): the clear view is right.
  s.Begin(Mark(3, false, 2), false);
  assert(!s.OnDraw(ClearView()).torn);
  s.Begin(Mark(4, false, 0), false);
  assert(!s.OnDraw(TiledDraw()).torn);
  // Not counted outside a scope.
  s.End(4);
  assert(!s.OnDraw(TiledDraw()).torn);
}

void TestLedger() {
  using h::PassLabel;
  const uint32_t p5 = PassLabel(h::kPassKindPresentation, 5, 0, 0);
  const uint32_t p4 = PassLabel(h::kPassKindPresentation, 4, 1, 0);
  const uint32_t p3 = PassLabel(h::kPassKindPresentation, 3, 2, 0);
  const uint32_t cars5 = PassLabel(h::kPassKindCars, 5, 0, 0);
  MarkedScope s;
  assert(s.OnLedgerSegmentEnd(p5) == Reason::kF3Ledger);
  // The segments after a named one (the post chain's after the scene) keep its pass: not checked.
  assert(s.OnLedgerSegmentEnd(PassLabel(h::kPassKindPresentation, 5, 0, 7)) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p4) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(cars5) == Reason::kNone);
  s.Begin(Mark(1, false, 0), false);  // a tiled probe: passes 3-5 fine
  assert(s.OnLedgerSegmentEnd(p5) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p4) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p3) == Reason::kNone);
  s.Begin(Mark(2, true), true);
  assert(s.OnLedgerSegmentEnd(p5) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p4) == Reason::kF3Ledger);
  assert(s.OnLedgerSegmentEnd(PassLabel(h::kPassKindPresentation, 4, 1, 3)) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p3) == Reason::kF3Ledger);
  s.OnDraw(ClearView());
  s.OnClearingColorResolve();
  assert(s.OnLedgerSegmentEnd(PassLabel(h::kPassKindPresentation, 5, 0, 1)) == Reason::kNone);
  assert(s.OnLedgerSegmentEnd(p4) == Reason::kF3Ledger);
}

void TestHolds() {
  Holds holds;
  assert(!holds.held(0));
  // First fault of a reason: 300 frames (frames 10 .. 309 held).
  assert(holds.Fault(Reason::kF2Forced, 10) == 300);
  assert(holds.held(10) && holds.held(309) && !holds.held(310));
  uint64_t rearm_at = 0;
  for (uint64_t frame = 10; frame < 400; ++frame) {
    if (holds.OnFrameEnd(frame)) {
      assert(!rearm_at);
      rearm_at = frame;
    }
  }
  assert(rearm_at == 309 && holds.frames_held() == 300 && holds.rearms() == 1);
  // Doubled for the same reason, 600 then 1200.
  assert(holds.Fault(Reason::kF2Forced, 1000) == 600);
  assert(holds.held(1599) && !holds.held(1600));
  // A fault while held (the same scope's later draws, the frames latched before the game could
  // read the bit) is no repeat and begins no hold.
  assert(holds.Fault(Reason::kF2Forced, 1599) == Holds::kInHold);
  assert(holds.Fault(Reason::kF3Overlap, 1100) == Holds::kInHold);
  assert(holds.faults(Reason::kF2Forced) == 2 && holds.faults(Reason::kF3Overlap) == 0);
  assert(holds.faults_in_hold() == 2);
  assert(holds.Fault(Reason::kF2Forced, 1700) == 1200);
  assert(holds.held(2899) && !holds.held(2900) && holds.hold_reason() == Reason::kF2Forced);
  // Another reason, once the bit is set again, starts at 300.
  assert(holds.Fault(Reason::kF3Forced, 2900) == 300);
  assert(holds.faults(Reason::kF2Forced) == 3 && holds.faults(Reason::kF3Forced) == 1);
  assert(holds.holds_begun() == 4);
  // The 4th fault of one reason: stuck for the session, reported once.
  assert(!holds.stuck());
  assert(holds.Fault(Reason::kF2Forced, 3200) == 0);
  assert(holds.stuck() && holds.held(1000000) && holds.stuck_reason() == Reason::kF2Forced);
  assert(holds.TakeNewlyStuck() && !holds.TakeNewlyStuck());
  assert(holds.Fault(Reason::kF2Forced, 3201) == Holds::kInHold && !holds.TakeNewlyStuck());
  const uint64_t held_before = holds.frames_held();
  assert(!holds.OnFrameEnd(3001) && holds.frames_held() == held_before + 1);
  assert(holds.holds_begun() == 4);
  // A hold of one frame's length re-arms at its end.
  Holds one;
  one.Fault(Reason::kF3Overlap, 5);
  for (uint64_t frame = 5; frame < 304; ++frame)
    assert(!one.OnFrameEnd(frame));
  assert(one.OnFrameEnd(304) && !one.held(305) && one.frames_held() == 300);
}

// The capability bit through a session: grant, fault, refused while held (no new fault), re-arm.
void TestSession() {
  Holds holds;
  MarkedScope s;
  bool told_capable = true;
  uint64_t frame = 0;
  uint32_t granted = 0, refused = 0, faults = 0;
  for (; frame < 1000; ++frame) {
    const BeginMark m = Mark(uint32_t(frame), true);
    const Grant g = DecideGrant(m, 4, Reason::kNone, holds.held(frame), told_capable);
    if (g.fault != FaultKind::kNone)
      ++faults;
    s.Begin(m, g.granted);
    if (g.granted) {
      ++granted;
      const FaultKind forced = frame == 100 ? FaultKind::kF2 : FaultKind::kNone;
      MarkRoute r = s.OnDraw(ClearView(), forced);
      if (r.fault != FaultKind::kNone) {
        ++faults;
        holds.Fault(r.reason, frame);
      }
      s.OnDraw(ClearView());
      s.OnClearingColorResolve();
    } else {
      ++refused;
      s.OnDraw(ClearView());
    }
    assert(s.End(uint32_t(frame)).fault == FaultKind::kNone);
    told_capable = !holds.held(frame + 1);
    holds.OnFrameEnd(frame);
  }
  // Frames 100-399 held (frame 100 itself was granted, then refused at its first draw).
  assert(faults == 1 && refused == 299 && granted == 701);
  assert(holds.rearms() == 1);
}

void TestHandOffFailure() {
  MarkedScope s;
  s.Begin(Mark(1, true), true);
  s.OnDraw(ClearView());
  assert(!EndAtClearingColorResolve(s, [] { return false; }));
  assert(s.active());
  assert(EndAtClearingColorResolve(s, [] { return true; }));
  assert(s.state() == MarkState::kResolved);
}

void TestEdram() {
  assert(kSceneTiles == 720);
  assert(InSceneEdram(0) && InSceneEdram(719) && InSceneEdram(720) && InSceneEdram(1439));
  assert(!InSceneEdram(1440) && !InSceneEdram(2047));
  // The 12-bit base fields wrap as EDRAM does (2048 tiles).
  assert(InSceneEdram(2048) && InSceneEdram(2048 + 1439) && !InSceneEdram(2048 + 1440) &&
         !InSceneEdram(4095));
  // The tiled layout needs 4x: the same pitch and depth base at 2x or 1x is not the tiles'.
  DrawFields tiled = TiledDraw();
  assert(IsTiledLayout(tiled));
  tiled.msaa = kMsaa2X;
  assert(!IsTiledLayout(tiled) && !IsTorn(2, tiled));
  tiled.msaa = kMsaa1X;
  assert(!IsTiledLayout(tiled));
  tiled = TiledDraw();
  tiled.depth_base = 720;
  assert(!IsTiledLayout(tiled));
  assert(FaultColumnOf(Reason::kF3Overlap) == Fault::kNotRouted);
  assert(FaultColumnOf(Reason::kF3ResolvedDraw) == Fault::kResolvedSignatureDraw);
  assert(FaultColumnOf(Reason::kF3NoPassEnd) == Fault::kAtSwap);
  assert(FaultColumnOf(Reason::kF2Image) == Fault::kImage);
  assert(FaultColumnOf(Reason::kF3HandOff) == Fault::kImage);
  assert(FaultColumnOf(Reason::kF3NotAtOrigin) == Fault::kNotAtOrigin);
  assert(FaultColumnOf(Reason::kF3ExtraTargets) == Fault::kExtraColorTargets);
  assert(FaultColumnOf(Reason::kF2Forced) == Fault::kNone);
  assert(FaultColumnOf(Reason::kF3Ledger) == Fault::kNone);
  for (uint32_t r = 0; r < kReasonCount; ++r) {
    assert(ReasonName(Reason(r)) != nullptr);
  }
}

void TestReaders() {
  assert(sizeof(kTileOrderReaders) / sizeof(kTileOrderReaders[0]) == 11);
  assert(IsTileOrderReader(0x05C925A925AAE9A4ull) && IsTileOrderReader(0xE83C2220D62BBC7Dull));
  assert(IsTileOrderReader(0x8A911DCC4060CAE4ull));
  assert(!IsTileOrderReader(0xA4A965C189287B99ull));  // the clear view's pixel shader
  assert(!IsTileOrderReader(0));
  assert(kB133Word * 32 + kB133Bit == 133);  // bool constants 128-159 are word 4
}

void TestRunAhead() {
  uint64_t history[kSwapHistory] = {};
  for (uint64_t s = 1; s <= 10; ++s)
    history[s % kSwapHistory] = s * 1000;
  uint32_t n = 0;
  assert(CountSwapsUpTo(history, 4, 10, 6500, n) && n == 3);  // 4000, 5000, 6000
  assert(CountSwapsUpTo(history, 4, 10, 6000, n) && n == 3);  // a swap ending at the position
  assert(CountSwapsUpTo(history, 4, 10, 100000, n) && n == 7);
  assert(CountSwapsUpTo(history, 4, 10, 3999, n) && n == 0);
  assert(CountSwapsUpTo(history, 5, 4, 100000, n) && n == 0);  // none decoded since
  assert(!CountSwapsUpTo(history, 1, kSwapHistory + 1, 0, n));
}

}  // namespace

int main() {
  TestParse();
  TestGrant();
  TestScene();
  TestResolvedDraw();
  TestFirstDraw();
  TestForced();
  TestFlipSamples();
  TestBeginOrder();
  TestWatchesDraws();
  TestEnds();
  TestTorn();
  TestLedger();
  TestHolds();
  TestSession();
  TestHandOffFailure();
  TestEdram();
  TestReaders();
  TestRunAhead();
  std::printf("fh1_scene_protocol_test: all checks passed\n");
  return 0;
}
