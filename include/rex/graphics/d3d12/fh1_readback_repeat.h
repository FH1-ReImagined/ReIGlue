#pragma once

// ReIGlue 1540 (FH1 #1229): which resolves Direct3D 12 copies into a host readback buffer with
// readback_resolve = "some", as Vulkan does since 0065.
//
// "some" copies a resolve into guest memory only on a cache miss: the first resolve of a key
// (address, length, source and format) and the first one after the key was evicted (60 frames
// unused). A miss waits for the GPU and reads the copy it has just recorded, never the other
// slot's. So once a key's resolve is in guest memory, the GPU copies of its later resolves are
// never read; Direct3D 12 still recorded one for every resolve of every frame (about 88 a frame
// in FH1's benchmark: 6.8 ms of a 22 ms GPU frame on a GTX 1650 Ti, 12 ms on an Intel UHD), and
// kept a second buffer per key for them. Vulkan returns before that work (0065).
//
// A skipped resolve leaves the key's other slot holding an older copy. "some" never reads it;
// "fast" would (it reads the other slot, a frame late), so if the mode changes while a key has
// skipped copies, its next delayed read waits for the GPU and reads the new copy instead
// (kCopyFresh), which is newer than what "fast" would have read before. "full" (and a range in
// readback_resolve_wait_range) always waits and reads the new copy.
//
// Header only, no Direct3D 12 types (tests/d3d12_readback_repeat_test.cpp).

#include <cstdint>

namespace rex::graphics::d3d12::fh1_readback_repeat {

// Kept with a key's readback buffers; dropped with them when the key is evicted.
struct KeyState {
  // A resolve of this key was copied into guest memory.
  bool in_guest_memory = false;
  // A resolve of this key was not copied since its last recorded copy.
  bool copy_skipped = false;
};

enum class Step : uint8_t {
  kCopy,       // record the copy, as before 1540
  kCopyFresh,  // record it; a delayed read takes this copy after a wait, not the other slot's
  kSkip,       // record nothing: "some" will not read this key's copies again
};

// `some`: the mode of this resolve is "some" (after readback_resolve_wait_range).
// `skip_enabled`: d3d12_readback_skip_repeats.
constexpr Step Decide(const KeyState& key, bool some, bool skip_enabled) {
  if (some && skip_enabled && key.in_guest_memory) {
    return Step::kSkip;
  }
  if (!some && key.copy_skipped) {
    return Step::kCopyFresh;
  }
  return Step::kCopy;
}

// After Decide: a skip is remembered, a recorded copy makes the slots current again.
constexpr void Apply(KeyState& key, Step step) {
  key.copy_skipped = step == Step::kSkip;
}

// After a resolve went into guest memory (the memcpy was done), in any mode: from then on "some"
// would find the key's other slot and copy nothing more (a "fast" or "full" copy, or one in
// readback_resolve_wait_range, followed by "some" never copied again before 1540 either).
constexpr void CopiedToGuest(KeyState& key) {
  key.in_guest_memory = true;
}

}  // namespace rex::graphics::d3d12::fh1_readback_repeat
