// FH1 (#1093, patch 1390): when a Direct3D 12 readback buffer that leaves its map may be
// released (src/graphics/d3d12/fh1_readback_lifetime.h, header only, no GPU).
// 1500: Vulkan has the same rule (src/graphics/fh1_readback_release.h).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../fh1_readback_release.h"
#include "fh1_readback_lifetime.h"

#include <cassert>
#include <cstdint>
#include <cstdio>

namespace t = rex::graphics::d3d12::fh1_readback_lifetime;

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

  std::printf("d3d12.readback_lifetime: ok\n");
  return 0;
}
