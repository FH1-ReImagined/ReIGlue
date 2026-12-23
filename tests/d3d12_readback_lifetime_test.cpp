// FH1 (#1093, patch 1390): when a Direct3D 12 readback buffer that leaves its map may be
// released (src/graphics/d3d12/fh1_readback_lifetime.h, header only, no GPU).
// 1500: Vulkan has the same rule (src/graphics/fh1_readback_release.h).
// 1530: the constants pages' tail and the address log's page distances
// (include/rex/ui/d3d12/fh1_constant_pages.h, which the constants pool itself uses).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../fh1_readback_release.h"
#include "fh1_readback_lifetime.h"

#include <rex/ui/d3d12/fh1_constant_pages.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace t = rex::graphics::d3d12::fh1_readback_lifetime;
namespace cp = rex::ui::d3d12::fh1_constant_pages;

namespace {

// 1530: the tail of d3d12_constant_page_tail_bytes, the page buffer and the views in it.
void TestConstantPageTail() {
  constexpr uint64_t kPage = 2 << 20;     // kDefaultPageSize
  constexpr uint64_t kAlign = 64 << 10;   // D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT
  constexpr uint64_t kWindow = 64 << 10;  // 4096 vectors of 16 bytes, Direct3D's largest cbuffer
  constexpr uint64_t kViewAlign = 256;    // D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT

  // The setting: 0 stays 0, up to 1 MB as asked, more lowered to 1 MB.
  static_assert(cp::ClampTailBytes(0) == 0);
  assert(cp::ClampTailBytes(65536) == 65536);
  assert(cp::ClampTailBytes(1) == 1);
  assert(cp::ClampTailBytes(cp::kMaxTailBytes) == cp::kMaxTailBytes);
  assert(cp::ClampTailBytes(cp::kMaxTailBytes + 1) == cp::kMaxTailBytes);
  assert(cp::ClampTailBytes(UINT32_MAX) == cp::kMaxTailBytes);

  // No tail: the buffer is the page, as before (the pool's page size is already aligned).
  static_assert(cp::PageBufferBytes(kPage, 0, kAlign) == kPage);
  // 64 KB: one placement unit more. Less is rounded up to a whole unit, inside the buffer.
  assert(cp::PageBufferBytes(kPage, 65536, kAlign) == kPage + kAlign);
  assert(cp::PageBufferBytes(kPage, 1, kAlign) == kPage + kAlign);
  assert(cp::PageBufferBytes(kPage, 65537, kAlign) == kPage + 2 * kAlign);
  assert(cp::PageBufferBytes(kPage, cp::kMaxTailBytes, kAlign) == kPage + (1 << 20));

  // The pool hands out [0, kPage) of each page. Every view starts at a multiple of 256 and its data
  // ends at or before kPage, so the last view that can be handed out starts at kPage - 256 (256
  // bytes, the smallest request). The tail is what is mapped after its data, in the same buffer.
  for (uint64_t tail : {uint64_t(0), uint64_t(1), uint64_t(4096), uint64_t(65536), uint64_t(100000),
                        uint64_t(cp::kMaxTailBytes)}) {
    const uint64_t buffer = cp::PageBufferBytes(kPage, tail, kAlign);
    assert(buffer % kAlign == 0 && buffer >= kPage + tail);
    for (uint64_t size = kViewAlign; size <= kWindow; size *= 2) {
      const uint64_t last_start = kPage - size;
      assert(last_start % kViewAlign == 0);
      assert(buffer - (last_start + size) >= tail);
      // A driver that fetches a 64 KB window from the view's start stays in the buffer exactly
      // when the tail (as rounded) covers 64 KB less the view's own size.
      const bool window_inside = last_start + kWindow <= buffer;
      assert(window_inside == (buffer - kPage + size >= kWindow));
    }
  }
  // The arm of the test: 65536 keeps a 64 KB window of any view inside its page's buffer; 0 does
  // not for a view at the very end.
  assert(kPage - kViewAlign + kWindow <= cp::PageBufferBytes(kPage, 65536, kAlign));
  assert(kPage - kViewAlign + kWindow > cp::PageBufferBytes(kPage, 0, kAlign));

  // The pool's shape. No tail: the page size as before, either form.
  static_assert(cp::ConstantPoolShape(kPage, 0, false, kAlign).page_size == kPage);
  assert(cp::ConstantPoolShape(kPage, 0, false, kAlign).tail_bytes == 0);
  assert(cp::ConstantPoolShape(kPage, 0, true, kAlign).page_size == kPage);
  assert(cp::ConstantPoolShape(kPage, 0, true, kAlign).tail_bytes == 0);
  // Grown: all of the page handed out, the buffer 64 KB longer.
  constexpr cp::PoolShape grown = cp::ConstantPoolShape(kPage, 65536, false, kAlign);
  static_assert(grown.page_size == kPage && grown.tail_bytes == 65536);
  assert(cp::PageBufferBytes(grown.page_size, grown.tail_bytes, kAlign) == kPage + kAlign);
  // Inside: the buffer stays 2 MB, 64 KB less handed out; a tail that is not a whole unit is
  // rounded up, so the buffer still stays 2 MB.
  for (uint32_t tail : {uint32_t(65536), uint32_t(1), uint32_t(4096), uint32_t(65537),
                        uint32_t(cp::kMaxTailBytes)}) {
    const cp::PoolShape inside = cp::ConstantPoolShape(kPage, tail, true, kAlign);
    assert(inside.tail_bytes >= tail && inside.tail_bytes % kAlign == 0);
    assert(inside.page_size + inside.tail_bytes == kPage);
    assert(inside.page_size % kAlign == 0 && inside.page_size >= kWindow);
    assert(cp::PageBufferBytes(inside.page_size, inside.tail_bytes, kAlign) == kPage);
    // The last view handed out still has the tail after its data.
    assert(cp::PageBufferBytes(inside.page_size, inside.tail_bytes, kAlign) - inside.page_size >=
           tail);
  }
  assert(cp::ConstantPoolShape(kPage, 65536, true, kAlign).page_size == kPage - kAlign);
  assert(cp::ConstantPoolShape(kPage, 1, true, kAlign).page_size == kPage - kAlign);
  assert(cp::ConstantPoolShape(kPage, 65537, true, kAlign).page_size == kPage - 2 * kAlign);
}

// 1530: the address log against the real numbers of a device loss on Intel's 2020 driver.
void TestConstantPageAddresses() {
  // That driver gave the pages sign-extended from bit 47; DRED's fault address was not.
  static_assert(cp::CanonicalGpuAddress(0xFFFFB8021EF80000ull) == 0x0000B8021EF80000ull);
  assert(cp::CanonicalGpuAddress(0x0000B8021F180000ull) == 0x0000B8021F180000ull);
  assert(cp::CanonicalGpuAddress(0xFFFF000000000000ull) == 0);
  assert(cp::CanonicalGpuAddress(0xFFFFFFFFFFFFFFFFull) == 0x0000FFFFFFFFFFFFull);
  // Anything else is kept: a wider address, and a top that is not all ones.
  assert(cp::CanonicalGpuAddress(0x0001B8021F180000ull) == 0x0001B8021F180000ull);
  assert(cp::CanonicalGpuAddress(0xFFFEB8021F180000ull) == 0xFFFEB8021F180000ull);
  assert(cp::CanonicalGpuAddress(0) == 0);

  // Where an address is against a range: before its start, inside (bytes before its end, 1 for
  // the last byte) or past its end (0 for the first byte after it).
  constexpr uint64_t kPage = 2 << 20;
  static_assert(cp::PlaceAddress(0x200000, kPage, 0x400000).side == cp::Side::kPast);
  assert(cp::PlaceAddress(0x200000, kPage, 0x400000).distance == 0);
  assert(cp::PlaceAddress(0x200000, kPage, 0x400100).side == cp::Side::kPast);
  assert(cp::PlaceAddress(0x200000, kPage, 0x400100).distance == 0x100);
  assert(cp::PlaceAddress(0x200000, kPage, 0x3FFFFF).side == cp::Side::kInside);
  assert(cp::PlaceAddress(0x200000, kPage, 0x3FFFFF).distance == 1);
  assert(cp::PlaceAddress(0x200000, kPage, 0x200000).side == cp::Side::kInside);
  assert(cp::PlaceAddress(0x200000, kPage, 0x200000).distance == kPage);
  assert(cp::PlaceAddress(0x200000, kPage, 0x1FFFF0).side == cp::Side::kBefore);
  assert(cp::PlaceAddress(0x200000, kPage, 0x1FFFF0).distance == 0x10);

  // The six pages the old log printed for that loss (the lowest six of 11, as printed), and one
  // more above the fault. The fault is exactly the end of the last of the six.
  const std::vector<uint64_t> raw = {
      0xFFFFB802055B0000ull, 0xFFFFB8020D9D0000ull, 0xFFFFB802165D0000ull, 0xFFFFB80217000000ull,
      0xFFFFB8021E3F0000ull, 0xFFFFB8021EF80000ull, 0xFFFFB8022FE30000ull};
  const uint64_t fault = 0x0000B8021F180000ull;
  // Compared as printed, every page is far above the fault (the old log's wrong distances).
  assert(cp::PlaceAddress(raw[5], kPage, fault).side == cp::Side::kBefore);
  assert(cp::PlaceAddress(raw[5], kPage, fault).distance == 18446462598730743808ull);
  std::vector<uint64_t> starts;
  for (uint64_t address : raw) {
    starts.push_back(cp::CanonicalGpuAddress(address));
  }
  cp::Nearest nearest = cp::NearestPages(starts, kPage, fault, 4);
  assert(nearest.inside.empty());
  // Below, the nearest end first: page 5 ends at the fault.
  assert((nearest.below == std::vector<size_t>{5, 4, 3, 2}));
  assert(cp::PlaceAddress(starts[5], kPage, fault).side == cp::Side::kPast);
  assert(cp::PlaceAddress(starts[5], kPage, fault).distance == 0);
  // Page 4 ends at 0x...1E5F0000.
  assert(cp::PlaceAddress(starts[4], kPage, fault).distance == 0x1F180000ull - 0x1E5F0000ull);
  assert((nearest.above == std::vector<size_t>{6}));
  assert(cp::PlaceAddress(starts[6], kPage, fault).distance == 0x2FE30000ull - 0x1F180000ull);
  // Both sides are cut to the count asked for.
  nearest = cp::NearestPages(starts, kPage, fault, 1);
  assert((nearest.below == std::vector<size_t>{5}) && (nearest.above == std::vector<size_t>{6}));
  // A fault inside a page with a 64 KB tail: the page holds it, and how far before its end.
  const uint64_t buffer = cp::PageBufferBytes(kPage, 65536, 64 << 10);
  nearest = cp::NearestPages(starts, buffer, fault, 4);
  assert((nearest.inside == std::vector<size_t>{5}));
  assert(cp::PlaceAddress(starts[5], buffer, fault).distance == 65536);
  assert(fault - starts[5] >= kPage);  // in the tail, never handed out
  assert((nearest.below == std::vector<size_t>{4, 3, 2, 1}));
  // No page: nothing on either side.
  nearest = cp::NearestPages({}, kPage, fault, 4);
  assert(nearest.inside.empty() && nearest.below.empty() && nearest.above.empty());
  // The readback buffer right after a page: its start is a page's start plus the page's buffer.
  assert(cp::StartsAtAPageEnd(starts, kPage, fault));
  assert(!cp::StartsAtAPageEnd(starts, kPage, fault + 0x10000));
  assert(!cp::StartsAtAPageEnd(starts, kPage, fault - 0x10000));
  // With a grown buffer the page ends 64 KB later: the old neighbour's place is the tail.
  assert(!cp::StartsAtAPageEnd(starts, buffer, fault));
  assert(cp::StartsAtAPageEnd(starts, buffer, fault + 65536));
  assert(!cp::StartsAtAPageEnd({}, kPage, fault));
  // The live buffers against the pages now: one right after page 5, one right after page 4 (made
  // before or after that page, the count is the same), one in the middle of nowhere, one inside a
  // page.
  const std::vector<uint64_t> live = {fault, starts[4] + kPage, fault + 0x123000,
                                      starts[2] + 0x100};
  assert(cp::CountStartingAtAPageEnd(starts, kPage, live) == 2);
  assert(cp::CountStartingAtAPageEnd(starts, buffer, live) == 0);
  assert(cp::CountStartingAtAPageEnd(starts, kPage, {}) == 0);
  assert(cp::CountStartingAtAPageEnd({}, kPage, live) == 0);
  // A page made after the buffer: the buffer is checked again against the new list.
  std::vector<uint64_t> more = starts;
  more.push_back(fault + 0x123000 - kPage);
  assert(cp::CountStartingAtAPageEnd(more, kPage, live) == 3);
  // A fault below every page.
  nearest = cp::NearestPages(starts, kPage, 0x0000B80200000000ull, 4);
  assert(nearest.below.empty() && (nearest.above == std::vector<size_t>{0, 1, 2, 3}));
}

}  // namespace

int main() {
  // Never written (a slot made, its resolve gone before the copy): released now.
  static_assert(t::ReleaseAfterSubmission(0, 0) == 0);
  assert(t::ReleaseAfterSubmission(0, 0) == 0);
  assert(t::ReleaseAfterSubmission(0, 41) == 0);

  // Written by a finished submission (an age eviction, 60 frames after the last copy): released
  // now, as before.
  assert(t::ReleaseAfterSubmission(40, 41) == 0);
  // The newest finished one too: completed means done, not "about to".
  assert(t::ReleaseAfterSubmission(41, 41) == 0);

  // Written by a submitted one the GPU has not finished: kept until it is done.
  assert(t::ReleaseAfterSubmission(42, 41) == 42);
  assert(t::ReleaseAfterSubmission(45, 41) == 45);
  // Written in the open submission (recorded, not handed to the queue yet; its index is past
  // every finished one): kept until that one is done.
  assert(t::ReleaseAfterSubmission(46, 41) == 46);
  // Nothing finished yet (the first frames).
  assert(t::ReleaseAfterSubmission(1, 0) == 1);

  // 1500: the same rule under the name the Vulkan command processor uses.
  namespace shared = rex::graphics::fh1_readback_release;
  static_assert(shared::ReleaseAfterSubmission(0, 41) == 0);
  assert(shared::ReleaseAfterSubmission(41, 41) == 0);
  assert(shared::ReleaseAfterSubmission(42, 41) == 42);

  // The high-water mark: the most keys, never lowered.
  size_t high = 0;
  assert(!t::RaiseHighWater(high, 70, 256) && high == 70);
  assert(!t::RaiseHighWater(high, 40, 256) && high == 70);
  // At the cap is not past it.
  assert(!t::RaiseHighWater(high, 256, 256) && high == 256);
  // Past it: true once (the log line), not again while it stays past or comes back.
  assert(t::RaiseHighWater(high, 257, 256) && high == 257);
  assert(!t::RaiseHighWater(high, 300, 256) && high == 300);
  assert(!t::RaiseHighWater(high, 100, 256) && high == 300);
  assert(!t::RaiseHighWater(high, 260, 256) && high == 300);
  // Straight from below to well past.
  size_t high2 = 10;
  assert(t::RaiseHighWater(high2, 1000, 256) && high2 == 1000);

  // 1450, late: destroyed `delay` submissions after the open one; with no delay, once the open
  // one (at or past the last copy) is done.
  static_assert(t::LateDestroySubmission(46, 600) == 646);
  assert(t::LateDestroySubmission(46, 600) == 646);
  assert(t::LateDestroySubmission(46, 0) == 46);
  assert(t::LateDestroySubmission(1, 0) == 1);

  // 1450, the log steps: 1 and each power of two, never 0.
  static_assert(!t::IsLogStep(0));
  assert(!t::IsLogStep(0));
  assert(t::IsLogStep(1) && t::IsLogStep(2) && t::IsLogStep(4) && t::IsLogStep(1024));
  assert(!t::IsLogStep(3) && !t::IsLogStep(5) && !t::IsLogStep(6) && !t::IsLogStep(1023));
  assert(t::IsLogStep(uint64_t(1) << 63));

  // 1450, the address log's distance: 0 inside, else bytes to the range (1 for the byte just
  // past its end).
  static_assert(t::RangeDistance(0x10000, 0x10000, 0x10000) == 0);
  assert(t::RangeDistance(0x10000, 0x10000, 0x1FFFF) == 0);
  assert(t::RangeDistance(0x10000, 0x10000, 0x20000) == 1);
  assert(t::RangeDistance(0x10000, 0x10000, 0x20010) == 0x11);
  assert(t::RangeDistance(0x10000, 0x10000, 0xFFF0) == 0x10);
  assert(t::RangeDistance(0x10000, 0, 0x10000) == 1);

  // 1450, the ring: newest first, the oldest overwritten past its size.
  t::AddressRing<4> ring;
  assert(ring.size() == 0 && ring.pushed() == 0);
  for (uint64_t i = 1; i <= 6; ++i) {
    ring.Push({i << 16, i, 0, 256 << 10, t::AddressEventKind::kCreated});
  }
  assert(ring.pushed() == 6 && ring.size() == 4);
  assert(ring.Newest(0).submission == 6 && ring.Newest(3).submission == 3);
  t::AddressRing<4> short_ring;
  short_ring.Push({0x10000, 7, 9, 1024, t::AddressEventKind::kReleaseDeferred});
  assert(short_ring.size() == 1 && short_ring.Newest(0).until == 9);
  assert(t::AddressEventName(t::AddressEventKind::kKept)[0] == 'k');
  // The oldest kept: the first pushed until the ring wraps, then the oldest not overwritten.
  assert(short_ring.Oldest().submission == 7);
  assert(ring.Oldest().submission == 3);

  // Only the two deferred frees carry the submission they wait for.
  static_assert(t::HasUntil(t::AddressEventKind::kReleaseDeferred));
  assert(t::HasUntil(t::AddressEventKind::kLateQueued));
  assert(!t::HasUntil(t::AddressEventKind::kKept) && !t::HasUntil(t::AddressEventKind::kCreated));
  assert(!t::HasUntil(t::AddressEventKind::kReused) &&
         !t::HasUntil(t::AddressEventKind::kReleased));
  assert(!t::HasUntil(t::AddressEventKind::kLateDestroyed));

  // The last completed submission a live device gave: a live fence stays below the open one;
  // after a removal it reads UINT64_MAX and the earlier value stays.
  static_assert(t::LiveCompletedSubmission(41, 46, 40) == 41);
  assert(t::LiveCompletedSubmission(45, 46, 41) == 45);
  assert(t::LiveCompletedSubmission(UINT64_MAX, 46, 45) == 45);
  assert(t::LiveCompletedSubmission(46, 46, 45) == 45);
  assert(t::LiveCompletedSubmission(0, 1, 0) == 0);

  TestConstantPageTail();
  TestConstantPageAddresses();

  std::printf("d3d12.readback_lifetime: ok\n");
  return 0;
}
