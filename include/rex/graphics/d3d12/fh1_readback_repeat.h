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
// THE INVARIANT (with d3d12_readback_skip_repeats on): guest memory never gets older bytes of a
// resolve than the path before 1540 gave it.
// 1. For any order of modes, the resolves copied into guest memory are the old path's: the skip
//    leaves out only copies "some" never reads (Decide, tested against a model of the old path).
// 2. The mode of a resolve is decided when the GPU thread reaches it, but the game sets and
//    releases readback_resolve_wait_range on its own thread, when it issues the commands: a
//    resolve the game issued while the range covered it can reach the GPU thread after the
//    release, and is then "some" (not copied: its key was copied under the range already), so
//    guest memory keeps an earlier frame. That is the likely cause of FH1 #1229's bad photos (on
//    an Intel UHD at 6 fps the first saved photo was the shutter's "TAKING PHOTO" frame in 3 of 7
//    sessions with the switch on, 0 of 6 off): the old path had the same rule, but its extra GPU
//    work changed which resolves came before the release. So a released range stays
//    in force for kWaitRangeLingerFrames more frames of the GPU thread (WaitRangeLinger): more
//    than the frames the game can have queued. That only adds copies (they wait for the GPU, as
//    the range's own do), never removes one; ranges are set only while a picture is being made, so
//    a frame without a wait range (the benchmark: 88 resolves a frame skipped) pays nothing.
//
// Header only, no Direct3D 12 types (tests/d3d12_readback_repeat_test.cpp).

#include <cstddef>
#include <cstdint>
#include <string_view>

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

// A readback_resolve_wait_range value: (address << 32) | length in bytes, 0 for none.
constexpr bool RangeOverlaps(uint64_t range, uint32_t address, uint32_t length) {
  const uint64_t start = range >> 32, range_length = uint32_t(range);
  return range_length && length && address < start + range_length &&
         start < uint64_t(address) + length;
}

// How many frames of the GPU thread a released wait range stays in force (invariant 2): the
// game queues at most a few frames ahead of the GPU thread (Direct3D 12 keeps three in flight).
constexpr uint64_t kWaitRangeLingerFrames = 8;

// The wait range as the GPU thread saw it at its last resolve, and the one released last.
struct WaitRangeLinger {
  uint64_t seen = 0;
  uint64_t released = 0;
  uint64_t until_frame = 0;  // `released` covers the resolves of frames before this one
};

// Notes the range in force now (`current`) at the GPU thread's `frame`, and returns whether a
// released range still covers [address, address + length). Called for every resolve readback,
// so a release is seen at the first resolve after it.
constexpr bool Lingers(WaitRangeLinger& linger, uint64_t current, uint64_t frame, uint32_t address,
                       uint32_t length) {
  if (current != linger.seen) {
    if (linger.seen) {
      linger.released = linger.seen;
      linger.until_frame = frame + kWaitRangeLingerFrames;
    }
    linger.seen = current;
  }
  return linger.released && frame < linger.until_frame &&
         RangeOverlaps(linger.released, address, length);
}

// FORZA_TEST_D3D12_READBACK_LOG (a test aid, read once): "all", or a guest physical range
// "<address hex>+<length>" (length hex with 0x, else decimal), whose resolve readbacks get one
// log line each, at most kKeyLogLines a session. Anything else (or nothing): off.
constexpr uint32_t kKeyLogLines = 4000;
struct KeyLogFilter {
  bool on = false;
  bool all = false;
  uint64_t range = 0;  // as readback_resolve_wait_range
};

inline bool ParseNumber(std::string_view text, int base, uint64_t& value) {
  if (text.empty() || text.size() > 16)
    return false;
  value = 0;
  for (char c : text) {
    int digit;
    if (c >= '0' && c <= '9') {
      digit = c - '0';
    } else if (base == 16 && c >= 'a' && c <= 'f') {
      digit = c - 'a' + 10;
    } else if (base == 16 && c >= 'A' && c <= 'F') {
      digit = c - 'A' + 10;
    } else {
      return false;
    }
    if (digit >= base)
      return false;
    value = value * uint64_t(base) + uint64_t(digit);
  }
  return true;
}

inline KeyLogFilter ParseKeyLogFilter(const char* value) {
  KeyLogFilter filter;
  if (!value)
    return filter;
  const std::string_view text(value);
  if (text == "all") {
    filter.on = filter.all = true;
    return filter;
  }
  const size_t plus = text.find('+');
  if (plus == std::string_view::npos)
    return filter;
  std::string_view address_text = text.substr(0, plus), length_text = text.substr(plus + 1);
  if (address_text.size() > 2 && address_text[0] == '0' &&
      (address_text[1] == 'x' || address_text[1] == 'X')) {
    address_text.remove_prefix(2);
  }
  int length_base = 10;
  if (length_text.size() > 2 && length_text[0] == '0' &&
      (length_text[1] == 'x' || length_text[1] == 'X')) {
    length_text.remove_prefix(2);
    length_base = 16;
  }
  uint64_t address = 0, length = 0;
  if (!ParseNumber(address_text, 16, address) || !ParseNumber(length_text, length_base, length) ||
      address > 0x1FFFFFFF || !length || length > 0x20000000) {
    return filter;
  }
  filter.on = true;
  filter.range = (address << 32) | length;
  return filter;
}

constexpr bool KeyLogWants(const KeyLogFilter& filter, uint32_t address, uint32_t length) {
  return filter.on && (filter.all || RangeOverlaps(filter.range, address, length));
}

}  // namespace rex::graphics::d3d12::fh1_readback_repeat
