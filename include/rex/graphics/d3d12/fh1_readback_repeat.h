#pragma once

// ReIGlue 1540 (FH1 #1229): which resolves Direct3D 12 copies into a host readback buffer with
// readback_resolve = "some", as Vulkan does since 0065.
//
// "some" copies a resolve into guest memory only on a cache miss: the first resolve of a key
// (address, length, source and format) and the first one after the key was evicted (60 frames
// unused, or any key while more than kMaxReadbackBuffers, 256, are held). A miss waits for the GPU
// and reads the copy it has just recorded, never the other slot's. So once a key's resolve is in
// guest memory, the GPU copies of its later resolves are never read; Direct3D 12 still recorded one
// for every resolve of every frame (about 88 a frame in FH1's benchmark: 6.8 ms of a 22 ms GPU
// frame on a GTX 1650 Ti, 12 ms on an Intel UHD), and kept a second buffer per key for them. Vulkan
// returns before that work (0065).
//
// A skipped resolve leaves the key's other slot holding an older copy. "some" never reads it;
// "fast" would (it reads the other slot, a frame late), so if the mode changes while a key has
// skipped copies, its next delayed read waits for the GPU and reads the new copy instead
// (kCopyFresh), which is newer than what "fast" would have read before. "full" (and a range in
// readback_resolve_wait_range) always waits and reads the new copy.
//
// THE INVARIANT (with d3d12_readback_skip_repeats on): for any order of modes, the resolves copied
// into guest memory are the old path's, with one exception: the newer copy of kCopyFresh above. The
// skip leaves out only copies "some" never reads (Decide, tested against a model of the old path).
// The model leaves out what else the skipped work did: the shared memory's COPY_SOURCE barrier and
// the copy itself on the GPU, the second buffer per key, buffer sizes, Map and creation failures,
// the scaled path's early returns and failed waits.
//
// FH1 #1300 is not caused by this: at 5 to 6 fps in photo mode on an Intel UHD a saved photo can
// show the "TAKING PHOTO" box, with the switch off (3 of 18 photos) and on (2 of 18). The game drew
// the box before it made the photo in the bad frames that were recorded; the copy into guest memory
// was right. Two test aids from that search stay, off by default:
// FORZA_TEST_D3D12_READBACK_LOG (KeyLogFilter, a line per resolve readback) and
// FORZA_TEST_D3D12_READBACK_SKIP_BARRIER=1 (a skipped resolve still records the shared memory's
// barrier to COPY_SOURCE, without a copy).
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

// FORZA_TEST_D3D12_READBACK_LOG (a test aid, read once): "all", or up to kKeyLogRanges guest
// physical ranges "<address hex>+<length>" separated by commas (length hex with 0x, else
// decimal), whose resolve readbacks get one log line each, at most kKeyLogLines a session.
// Anything else (or nothing): off.
constexpr uint32_t kKeyLogLines = 20000;
constexpr size_t kKeyLogRanges = 4;
struct KeyLogFilter {
  bool on = false;
  bool all = false;
  size_t count = 0;
  uint64_t ranges[kKeyLogRanges] = {};  // as readback_resolve_wait_range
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

// One "<address hex>+<length>" (0 when it is not one).
inline uint64_t ParseKeyLogRange(std::string_view text) {
  const size_t plus = text.find('+');
  if (plus == std::string_view::npos) {
    return 0;
  }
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
    return 0;
  }
  return (address << 32) | length;
}

inline KeyLogFilter ParseKeyLogFilter(const char* value) {
  KeyLogFilter filter;
  if (!value) {
    return filter;
  }
  std::string_view text(value);
  if (text == "all") {
    filter.on = filter.all = true;
    return filter;
  }
  KeyLogFilter parsed;
  for (;;) {
    const size_t comma = text.find(',');
    const uint64_t range = ParseKeyLogRange(text.substr(0, comma));
    if (!range || parsed.count == kKeyLogRanges) {
      return filter;  // one bad or extra range: off, as junk
    }
    parsed.ranges[parsed.count++] = range;
    if (comma == std::string_view::npos) {
      break;
    }
    text.remove_prefix(comma + 1);
  }
  parsed.on = true;
  return parsed;
}

constexpr bool KeyLogWants(const KeyLogFilter& filter, uint32_t address, uint32_t length) {
  if (!filter.on) {
    return false;
  }
  if (filter.all) {
    return true;
  }
  for (size_t i = 0; i < filter.count; ++i) {
    if (RangeOverlaps(filter.ranges[i], address, length)) {
      return true;
    }
  }
  return false;
}

}  // namespace rex::graphics::d3d12::fh1_readback_repeat
