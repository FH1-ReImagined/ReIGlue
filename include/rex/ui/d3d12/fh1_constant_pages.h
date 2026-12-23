#pragma once

// ReIGlue 1530 (FH1 #1093): the Direct3D 12 constants upload pages against a page fault, and the
// test switch that keeps an unused tail after each page.
//
// The shader constants are root constant buffer views into 2 MiB upload pages. A root view has no
// size, so a driver may fetch a fixed window from where the view starts; a view at the very end of
// a page then reads past it, which faults once the allocation after the page is freed. On an Intel
// UHD with Intel's 2020 driver three faults were exactly at the end of a constants page, where a
// readback buffer had been freed. d3d12_constant_page_tail_bytes makes each page's buffer that many
// bytes larger than the part the pool hands out, so every view has at least that many mapped bytes
// of its own page after its start; with d3d12_constant_page_tail_inside the buffer stays 2 MiB and
// the pool hands out that much less of it instead (ConstantPoolShape). A grown buffer can also
// change what the driver places after it, so the address log counts the readback buffers made
// right at the end of a page's buffer (StartsAtAPageEnd).
//
// The address log (1450, d3d12_readback_address_log) printed the pages' addresses as that driver
// gives them, sign-extended from bit 47 (0xFFFFB802...), while DRED's fault address is not
// (0x0000B802...): every distance was wrong and its "nearest" pages were the lowest ones. The log
// now compares canonical addresses and lists the nearest pages on both sides of the fault.
//
// Header only, no Direct3D 12 types (tests/d3d12_readback_lifetime_test.cpp). Used by the
// constants pool (D3D12UploadBufferPool::page_buffer_size) and the Direct3D 12 command processor.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rex::ui::d3d12::fh1_constant_pages {

// The most d3d12_constant_page_tail_bytes may ask for; more is lowered to it.
constexpr uint32_t kMaxTailBytes = uint32_t(1) << 20;

constexpr uint32_t ClampTailBytes(uint32_t requested) {
  return requested < kMaxTailBytes ? requested : kMaxTailBytes;
}

// The bytes of a page's buffer: the part handed out and the tail after it, rounded up to the
// placement alignment (the heap behind a buffer is that big anyway, so the rounding is in the
// buffer itself, not past its end). A power of two `alignment`.
constexpr uint64_t PageBufferBytes(uint64_t page_size, uint64_t tail_bytes, uint64_t alignment) {
  return (page_size + tail_bytes + alignment - 1) & ~(alignment - 1);
}

// The constants pool's page size (what it hands out) and tail for a page size `page_size` (the
// pool's without a tail), the clamped tail `tail_bytes` and the form:
// - grown (`inside` false): the buffer is page_size + tail, all of page_size handed out;
// - inside (`inside` true): the tail, rounded up to `alignment` (so the buffer stays page_size),
//   is taken from what is handed out: page_size - tail handed out, the buffer page_size.
// No tail: page_size and 0 either way, the pool as before.
struct PoolShape {
  uint64_t page_size = 0;
  uint64_t tail_bytes = 0;
};

constexpr PoolShape ConstantPoolShape(uint64_t page_size, uint32_t tail_bytes, bool inside,
                                      uint64_t alignment) {
  if (!tail_bytes) {
    return {page_size, 0};
  }
  if (!inside) {
    return {page_size, tail_bytes};
  }
  const uint64_t tail = (uint64_t(tail_bytes) + alignment - 1) & ~(alignment - 1);
  return {page_size - tail, tail};
}

// A GPU virtual address as a 48-bit number: an address sign-extended from bit 47 (the top 16 bits
// all set, as Intel's 2020 driver gives GetGPUVirtualAddress) loses its top 16 bits; any other is
// kept as it is.
constexpr uint64_t CanonicalGpuAddress(uint64_t address) {
  return (address >> 48) == 0xFFFF ? address & ((uint64_t(1) << 48) - 1) : address;
}

// Where an address is against the range [start, start + bytes).
enum class Side : uint8_t {
  kBefore,  // `distance` bytes before its start
  kInside,  // `distance` bytes before its end (1 for its last byte)
  kPast,    // `distance` bytes past its end (0 for the first byte after it)
};

struct Place {
  Side side = Side::kBefore;
  uint64_t distance = 0;
};

constexpr Place PlaceAddress(uint64_t start, uint64_t bytes, uint64_t address) {
  if (address < start) {
    return {Side::kBefore, start - address};
  }
  if (address - start < bytes) {
    return {Side::kInside, bytes - (address - start)};
  }
  return {Side::kPast, address - start - bytes};
}

// The pages nearest an address, by index into `starts` (all pages `bytes` long, canonical
// addresses): `inside` the ones holding it (one, unless pages overlap), `below` the ones that end
// at or before it, the nearest end first, `above` the ones that start after it, the nearest start
// first; at most `per_side` in each of `below` and `above`.
struct Nearest {
  std::vector<size_t> inside;
  std::vector<size_t> below;
  std::vector<size_t> above;
};

inline Nearest NearestPages(const std::vector<uint64_t>& starts, uint64_t bytes, uint64_t address,
                            size_t per_side) {
  Nearest nearest;
  for (size_t i = 0; i < starts.size(); ++i) {
    switch (PlaceAddress(starts[i], bytes, address).side) {
      case Side::kInside:
        nearest.inside.push_back(i);
        break;
      case Side::kPast:
        nearest.below.push_back(i);
        break;
      case Side::kBefore:
        nearest.above.push_back(i);
        break;
    }
  }
  auto distance = [&](size_t i) { return PlaceAddress(starts[i], bytes, address).distance; };
  for (std::vector<size_t>* side : {&nearest.below, &nearest.above}) {
    std::stable_sort(side->begin(), side->end(),
                     [&](size_t a, size_t b) { return distance(a) < distance(b); });
    if (side->size() > per_side) {
      side->resize(per_side);
    }
  }
  return nearest;
}

// Whether a buffer at `address` (canonical) starts exactly where one of the pages' buffers
// (canonical starts, `buffer_bytes` each) ends: the allocation right after a constants page.
inline bool StartsAtAPageEnd(const std::vector<uint64_t>& starts, uint64_t buffer_bytes,
                             uint64_t address) {
  return std::any_of(starts.begin(), starts.end(),
                     [&](uint64_t start) { return start + buffer_bytes == address; });
}

// How many of `addresses` (canonical) start right at the end of a page's buffer: the live readback
// buffers checked against the pages that exist now, which also catches a page made after the
// buffer next to it.
inline size_t CountStartingAtAPageEnd(const std::vector<uint64_t>& starts, uint64_t buffer_bytes,
                                      const std::vector<uint64_t>& addresses) {
  return size_t(std::count_if(addresses.begin(), addresses.end(), [&](uint64_t address) {
    return StartsAtAPageEnd(starts, buffer_bytes, address);
  }));
}

}  // namespace rex::ui::d3d12::fh1_constant_pages
