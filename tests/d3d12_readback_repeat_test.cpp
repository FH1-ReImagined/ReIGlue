// FH1 (#1229, patch 1540): which resolves Direct3D 12 copies into a host readback buffer with
// readback_resolve = "some" (include/rex/graphics/d3d12/fh1_readback_repeat.h, header only, no
// GPU). The rule's cases, then a model of IssueCopy_ReadbackResolvePath's two slots run before
// and after 1540 over random sequences of resolves, modes, evictions and the switch: guest memory
// gets the same resolve every time, except right after a switch from "some" to "fast", where 1540
// gives the newer one; and 1540 records no more copies, none at all in "some" after a key's
// first.
//
// The model is copied by hand from that function and leaves out: buffer sizes (a key holds its
// length, so a slot is always big enough but after a key collision), Map and creation failures,
// the scaled path's early returns, and failed waits for the GPU. The wiring checks
// (scripts/tests/test_d3d12_readback_repeat_wiring.py) pin the real code's order instead.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/d3d12/fh1_readback_repeat.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>

namespace r = rex::graphics::d3d12::fh1_readback_repeat;

namespace {

enum class Mode { kSome, kFast, kFull };

// One key's two slots as IssueCopy_ReadbackResolvePath keeps them: which resolve each slot's copy
// holds (0: the slot has no buffer).
struct Key {
  uint64_t slot[2] = {0, 0};
  uint32_t current_index = 0;
  r::KeyState repeat;
};

struct Result {
  bool copy_recorded = false;
  bool waited = false;
  uint64_t to_guest = 0;  // the resolve whose copy went into guest memory (0: none)
};

// `resolve` (1, 2, ...) of the key. `with_1540`: the code after the change, `skip_on` its switch.
Result Resolve(Key& key, uint64_t resolve, Mode mode, bool with_1540, bool skip_on) {
  Result result;
  r::Step step = r::Step::kCopy;
  if (with_1540) {
    step = r::Decide(key.repeat, mode == Mode::kSome, skip_on);
    if (step == r::Step::kSkip) {
      r::Apply(key.repeat, step);
      return result;
    }
  }
  const uint32_t write_index = key.current_index;
  key.slot[write_index] = resolve;  // the buffer is made if needed, the copy recorded
  result.copy_recorded = true;
  if (with_1540) {
    r::Apply(key.repeat, step);
  }
  const bool delayed = mode != Mode::kFull;
  uint32_t read_index = write_index;
  if (delayed) {
    read_index = 1 - write_index;
  } else {
    result.waited = true;
  }
  bool miss = false;
  if (delayed && (step == r::Step::kCopyFresh || !key.slot[read_index])) {
    miss = true;
    read_index = write_index;
    result.waited = true;
  }
  const bool should_copy = mode == Mode::kSome ? miss : true;
  if (should_copy && key.slot[read_index]) {
    result.to_guest = key.slot[read_index];
    if (with_1540) {
      r::CopiedToGuest(key.repeat);
    }
  }
  key.current_index = 1 - key.current_index;
  return result;
}

void TestRule() {
  const r::KeyState fresh;
  r::KeyState copied;
  r::CopiedToGuest(copied);
  assert(copied.in_guest_memory && !copied.copy_skipped);
  r::KeyState skipped = copied;
  r::Apply(skipped, r::Step::kSkip);
  assert(skipped.copy_skipped && skipped.in_guest_memory);

  // A key never copied into guest memory: copied as before in every mode, switch on or off.
  for (bool some : {false, true}) {
    for (bool on : {false, true}) {
      assert(r::Decide(fresh, some, on) == r::Step::kCopy);
    }
  }
  // In guest memory: "some" with the switch skips, without it copies as before.
  static_assert(r::Decide(r::KeyState{true, false}, true, true) == r::Step::kSkip);
  assert(r::Decide(copied, true, true) == r::Step::kSkip);
  assert(r::Decide(copied, true, false) == r::Step::kCopy);
  assert(r::Decide(skipped, true, true) == r::Step::kSkip);
  assert(r::Decide(skipped, true, false) == r::Step::kCopy);
  // "fast" or "full" (or a wait range) copies; after skipped copies it reads the new one.
  assert(r::Decide(copied, false, true) == r::Step::kCopy);
  assert(r::Decide(skipped, false, true) == r::Step::kCopyFresh);
  assert(r::Decide(skipped, false, false) == r::Step::kCopyFresh);
  // A recorded copy makes the slots current again.
  r::KeyState again = skipped;
  r::Apply(again, r::Step::kCopyFresh);
  assert(!again.copy_skipped && again.in_guest_memory);
  again = skipped;
  r::Apply(again, r::Step::kCopy);
  assert(!again.copy_skipped);
}

// FH1's case: readback_resolve = "some", a key resolved every frame. Before 1540 a copy every
// frame and two buffers; after it the first copy only, and guest memory the same.
void TestEveryFrame() {
  Key before, after;
  int copies_before = 0, copies_after = 0;
  for (uint64_t frame = 1; frame <= 600; ++frame) {
    const Result b = Resolve(before, frame, Mode::kSome, false, true);
    const Result a = Resolve(after, frame, Mode::kSome, true, true);
    copies_before += b.copy_recorded;
    copies_after += a.copy_recorded;
    assert(a.to_guest == b.to_guest);
    assert(a.waited == b.waited);
    assert(a.to_guest == (frame == 1 ? 1 : 0));
  }
  assert(copies_before == 600 && copies_after == 1);
  assert(before.slot[0] && before.slot[1]);
  assert(after.slot[0] == 1 && !after.slot[1]);  // one buffer for the key, not two

  // Evicted (60 frames unused): a new entry, copied back again on its first resolve.
  after = Key();
  const Result a = Resolve(after, 601, Mode::kSome, true, true);
  assert(a.copy_recorded && a.waited && a.to_guest == 601);

  // A range in readback_resolve_wait_range (photo mode's Big Shot) is "full" for a while:
  // copied, waited for and read every time, then "some" again copies nothing, as before.
  for (uint64_t frame = 602; frame < 610; ++frame) {
    const Result full = Resolve(after, frame, Mode::kFull, true, true);
    assert(full.copy_recorded && full.waited && full.to_guest == frame);
  }
  const Result back = Resolve(after, 610, Mode::kSome, true, true);
  assert(!back.copy_recorded && !back.to_guest);
}

// Random sequences: the same resolve in guest memory before and after 1540 at every step, except
// a delayed read after skipped copies, which gets the newest resolve; never more copies.
void TestRandom() {
  std::mt19937 random(1229);
  int fresh_reads = 0, skipped = 0;
  for (int run = 0; run < 2000; ++run) {
    Key before, after;
    bool skip_on = true;
    Mode mode = Mode::kSome;
    int copies_before = 0, copies_after = 0;
    for (uint64_t resolve = 1; resolve <= 200; ++resolve) {
      const uint32_t roll = random() % 100;
      if (roll < 3) {
        mode = Mode::kFast;
      } else if (roll < 6) {
        mode = Mode::kFull;
      } else if (roll < 14) {
        mode = Mode::kSome;
      } else if (roll < 16) {
        skip_on = !skip_on;
      } else if (roll < 18) {
        before = Key();  // evicted: both renderers drop the entry
        after = Key();
      }
      const r::Step step = r::Decide(after.repeat, mode == Mode::kSome, skip_on);
      const Result b = Resolve(before, resolve, mode, false, skip_on);
      const Result a = Resolve(after, resolve, mode, true, skip_on);
      copies_before += b.copy_recorded;
      copies_after += a.copy_recorded;
      skipped += step == r::Step::kSkip;
      if (step == r::Step::kCopyFresh && mode == Mode::kFast) {
        // Before: the other slot, the previous resolve (a frame late, as fast is); now this one.
        assert(a.to_guest == resolve && a.waited);
        assert(b.to_guest == 0 || b.to_guest < resolve);
        ++fresh_reads;
        continue;
      }
      assert(a.to_guest == b.to_guest);
      if (step == r::Step::kSkip) {
        assert(!a.copy_recorded && !a.waited && !b.to_guest && !b.waited);
      }
    }
    assert(copies_after <= copies_before);
  }
  assert(fresh_reads > 0 && skipped > 0);
  std::printf("d3d12.readback_repeat: %d skipped copies, %d fresh reads after a switch\n", skipped,
              fresh_reads);
}

// Invariant 2: a released wait range covers the next kWaitRangeLingerFrames frames' resolves.
void TestLinger() {
  constexpr uint64_t kRange = (uint64_t(0x1DAC5000) << 32) | 3768320;
  static_assert(r::RangeOverlaps(kRange, 0x1DAC5000, 3768320));
  static_assert(r::RangeOverlaps(kRange, 0x1DAC5000 + 3768320 - 1, 16));  // its last byte
  static_assert(!r::RangeOverlaps(kRange, 0x1DAC5000 + 3768320, 16));     // just past it
  static_assert(!r::RangeOverlaps(kRange, 0x1DAC5000 - 16, 16));          // just before it
  static_assert(r::RangeOverlaps(kRange, 0x1DAC5000 - 16, 17));
  static_assert(!r::RangeOverlaps(0, 0x1DAC5000, 16));      // no range
  static_assert(!r::RangeOverlaps(kRange, 0x1DAC5000, 0));  // nothing written

  r::WaitRangeLinger linger;
  // No range ever: nothing lingers.
  assert(!r::Lingers(linger, 0, 10, 0x1DAC5000, 3768320));
  // Set: the range itself makes the resolves full (IsReadbackWaitRange), the linger says no.
  assert(!r::Lingers(linger, kRange, 11, 0x1DAC5000, 3768320));
  assert(!r::Lingers(linger, kRange, 20, 0x1DAC5000, 3768320));
  // Released at frame 30: frames 30-37 still covered, 38 not; other memory never.
  assert(r::Lingers(linger, 0, 30, 0x1DAC5000, 3768320));
  assert(!r::Lingers(linger, 0, 30, 0x10000000, 4096));
  assert(r::Lingers(linger, 0, 30 + r::kWaitRangeLingerFrames - 1, 0x1DAC5000, 4096));
  assert(!r::Lingers(linger, 0, 30 + r::kWaitRangeLingerFrames, 0x1DAC5000, 4096));
  assert(!r::Lingers(linger, 0, 100, 0x1DAC5000, 4096));
  // Held again, then moved to another range: the first one lingers from the move on.
  constexpr uint64_t kOther = (uint64_t(0x12000000) << 32) | 0x1000;
  assert(!r::Lingers(linger, kRange, 200, 0x12000000, 0x1000));
  assert(r::Lingers(linger, kOther, 205, 0x1DAC5000, 64));
  assert(!r::Lingers(linger, kOther, 205, 0x13000000, 64));
  // A release seen only at a later resolve starts its frames there (the GPU thread's frames).
  assert(r::Lingers(linger, 0, 400, 0x12000000, 0x1000));
  assert(r::Lingers(linger, 0, 407, 0x12000000, 0x1000));
  assert(!r::Lingers(linger, 0, 408, 0x12000000, 0x1000));
}

// FH1 #1229's sequence: the game resolves the photo target every frame (key P, its pictures 1, 2,
// ... in frame order; frame `last_box` is the last with the shutter's "TAKING PHOTO" box) and
// releases the wait range as it issues frame `release`; the GPU thread reaches each frame `lag`
// frames later. Returns the picture guest memory holds afterwards (the save reads it), with or
// without the linger, using the real rule (Decide, Lingers) and the slot model above.
uint64_t PhotoAfterRelease(uint64_t release, uint64_t lag, bool linger_on) {
  constexpr uint64_t kRange = (uint64_t(0x1DAC5000) << 32) | 3768320;
  Key key;
  r::WaitRangeLinger linger;
  uint64_t guest = 0;
  for (uint64_t frame = 1; frame <= release + 40; ++frame) {
    // The GPU thread is at `frame`; the range it reads is the game's now, `lag` frames later.
    const uint64_t game_frame = frame + lag;
    const uint64_t range = game_frame < release ? kRange : 0;
    const bool in_range = r::RangeOverlaps(range, 0x1DAC5000, 3768320);
    const bool lingers = r::Lingers(linger, range, frame, 0x1DAC5000, 3768320);
    const Mode mode = (in_range || (linger_on && lingers)) ? Mode::kFull : Mode::kSome;
    const Result result = Resolve(key, frame, mode, true, true);
    if (result.to_guest)
      guest = result.to_guest;
  }
  return guest;
}

void TestPhotoRelease() {
  // The picture the game drew last before its release is frame 49.
  for (uint64_t lag = 0; lag < r::kWaitRangeLingerFrames; ++lag) {
    // With the linger, guest memory holds at least that one: the GPU thread sees the release at
    // its frame 50 - lag and keeps the range kWaitRangeLingerFrames frames more, so the last
    // copy is of its frame 50 - lag + kWaitRangeLingerFrames - 1 (newer pictures than 49 when
    // the GPU thread is less than the linger behind).
    const uint64_t with = PhotoAfterRelease(50, lag, true);
    assert(with >= 49);
    assert(with == 50 - lag + r::kWaitRangeLingerFrames - 1);
    // Without the linger, a GPU thread behind the game keeps the frame `lag` earlier: the
    // shutter's box when the game drew the clean picture in its last held frames.
    assert(PhotoAfterRelease(50, lag, false) == 49 - lag);
  }
  // Further behind than the linger: still never older than without it.
  assert(PhotoAfterRelease(50, r::kWaitRangeLingerFrames + 3, true) ==
         PhotoAfterRelease(50, r::kWaitRangeLingerFrames + 3, false) + r::kWaitRangeLingerFrames);
  // The linger never gives an older picture than no linger.
  for (uint64_t lag = 0; lag < 20; ++lag) {
    assert(PhotoAfterRelease(50, lag, true) >= PhotoAfterRelease(50, lag, false));
  }
}

void TestKeyLogFilter() {
  const r::KeyLogFilter off = r::ParseKeyLogFilter(nullptr);
  assert(!off.on && !r::KeyLogWants(off, 0x1DAC5000, 16));
  assert(!r::ParseKeyLogFilter("").on);
  assert(!r::ParseKeyLogFilter("1").on);
  assert(!r::ParseKeyLogFilter("1DAC5000").on);  // no length
  assert(!r::ParseKeyLogFilter("1DAC5000+").on);
  assert(!r::ParseKeyLogFilter("1DAC5000+0").on);    // empty range
  assert(!r::ParseKeyLogFilter("1DAC5000+12a").on);  // decimal length with a letter
  assert(!r::ParseKeyLogFilter("XYZ+16").on);
  assert(!r::ParseKeyLogFilter("40000000+16").on);  // past physical memory
  assert(!r::ParseKeyLogFilter("ALL").on);
  const r::KeyLogFilter all = r::ParseKeyLogFilter("all");
  assert(all.on && all.all && r::KeyLogWants(all, 0x10000000, 4));
  const r::KeyLogFilter photo = r::ParseKeyLogFilter("1DAC5000+3768320");
  assert(photo.on && !photo.all && photo.range == ((uint64_t(0x1DAC5000) << 32) | 3768320));
  assert(r::KeyLogWants(photo, 0x1DAC5000, 3768320));
  assert(r::KeyLogWants(photo, 0x1DAC5000 + 4096, 64));
  assert(!r::KeyLogWants(photo, 0x1C000000, 4096));
  const r::KeyLogFilter hex = r::ParseKeyLogFilter("0x1dac5000+0x398000");
  assert(hex.on && hex.range == ((uint64_t(0x1DAC5000) << 32) | 0x398000));
}

}  // namespace

int main() {
  TestRule();
  TestEveryFrame();
  TestRandom();
  TestLinger();
  TestPhotoRelease();
  TestKeyLogFilter();
  std::printf("d3d12.readback_repeat: ok\n");
  return 0;
}
