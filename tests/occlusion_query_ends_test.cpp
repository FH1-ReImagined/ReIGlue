// FH1 (#995, patch 1200): which EVENT_WRITE_ZPD events end an occlusion query
// (rex/graphics/occlusion_query_ends.h), on the event sequences FH1's D3D gives.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/occlusion_query_ends.h>

#include <cassert>
#include <cstdint>
#include <vector>

using namespace rex::graphics::occlusion_query;

namespace {

struct Event {
  uint32_t report;
  bool marked;
  bool is_end;  // what the game meant
};

// A frame of `queries` queries in `tiles` tiles, as FH1's D3D issues them: every query owns one
// 64-byte pair block per tile (end report low, begin report high, blocks from a 4 KB page, not in
// order), every tile replays begin and end of each query with that tile's pair, and only the last
// pair's end report holds the finished marker.
std::vector<Event> Frame(uint32_t page, uint32_t queries, uint32_t tiles) {
  std::vector<Event> events;
  for (uint32_t tile = 0; tile < tiles; ++tile) {
    for (uint32_t q = 0; q < queries; ++q) {
      // Blocks of different queries interleave, the later tiles' pairs below the earlier ones.
      const uint32_t block = page + kPairBytes * ((tiles - 1 - tile) * queries + q);
      events.push_back({block + kReportBytes, false, false});
      events.push_back({block, tile + 1 == tiles, true});
    }
  }
  return events;
}

// Ends recognised, and whether each event was classified as the game meant.
uint32_t Run(EndTracker& tracker, const std::vector<Event>& events, bool marker_only = false) {
  uint32_t ends = 0;
  for (const Event& e : events) {
    const bool end = marker_only ? e.marked : tracker.Classify(e.marked, e.report);
    if (!marker_only) {
      assert(end == e.is_end);
    }
    ends += end;
  }
  return ends;
}

}  // namespace

int main() {
  constexpr uint32_t kPage = 0x156D0000;

  // The pair layout.
  assert(IsPairEnd(kPage + 0x20, kPage));
  assert(IsPairEnd(kPage + 0xE0, kPage + 0xC0));
  assert(!IsPairEnd(kNoOpenBegin, kNoOpenBegin - 0x20));
  assert(!IsPairEnd(kPage + 0x20, kPage + 0x20));  // the begin report itself
  assert(!IsPairEnd(kPage + 0x20, kPage + 0x40));  // the next block's end report
  assert(!IsPairEnd(kPage + 0x60, kPage + 0x00));  // another block's end report
  assert(!IsPairEnd(kPage + 0x40, kPage + 0x20));  // an open "begin" in a block's lower half
  assert(!IsPairEnd(kPage + 0x30, kPage + 0x10));  // not 32-byte reports

  // scene_msaa off (one tile): every end carries the marker, as before.
  {
    EndTracker tracker;
    assert(Run(tracker, Frame(kPage, 32, 1)) == 32);
    assert(tracker.open_begin() == kNoOpenBegin);
  }
  // 4x (three tiles, FH1's default): 32 queries, 96 pairs, all ended. The marker alone ends 32
  // of them (the last tile's), which is what the backends did before.
  {
    EndTracker tracker;
    const auto frame = Frame(kPage, 32, 3);
    assert(Run(tracker, frame) == 96);
    assert(Run(tracker, frame, true) == 32);
    // The next frame, with the same reports.
    assert(Run(tracker, frame) == 96);
  }
  // 2x (two tiles), and a single query (photo mode's stage light, the sun).
  {
    EndTracker tracker;
    assert(Run(tracker, Frame(kPage, 32, 2)) == 64);
    assert(Run(tracker, Frame(kPage + 0x800, 1, 3)) == 3);
    assert(Run(tracker, Frame(kPage + 0x800, 1, 1)) == 1);
  }

  // Begins stay begins.
  {
    EndTracker tracker;
    // An unmarked report outside any query, even in a block's lower half: a begin.
    assert(!tracker.Classify(false, kPage));
    assert(tracker.open_begin() == kPage);
    // A begin while one is open (the first never ended): the new one is open.
    assert(!tracker.Classify(false, kPage + 0x60));
    assert(tracker.open_begin() == kPage + 0x60);
    // Another block's lower half while a query is open: a begin.
    assert(!tracker.Classify(false, kPage + 0x80));
    assert(tracker.open_begin() == kPage + 0x80);
    // An open begin in a lower half has no pair end below it.
    assert(!tracker.Classify(false, kPage + 0x60));
    assert(tracker.open_begin() == kPage + 0x60);
    // But a begin in an upper half has: its own pair's end.
    assert(tracker.Classify(false, kPage + 0x40));
    // After an end nothing is open, so the address below the last begin is a begin again.
    tracker.Reset();
    assert(!tracker.Classify(false, kPage + 0x20));
    assert(tracker.Classify(false, kPage));
    assert(tracker.open_begin() == kNoOpenBegin);
    assert(!tracker.Classify(false, kPage));
  }
  // A marked end ends whatever its address (titles that end at the begin report's own address).
  {
    EndTracker tracker;
    assert(!tracker.Classify(false, kPage + 0x100));
    assert(tracker.Classify(true, kPage + 0x100));
    assert(tracker.Classify(true, kPage + 0x100));  // a second marked end with nothing open
    assert(tracker.open_begin() == kNoOpenBegin);
  }
  return 0;
}
