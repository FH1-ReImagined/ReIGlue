#pragma once
// FH1 (#995, patch 1200): which EVENT_WRITE_ZPD events end an occlusion query.
//
// A ZPD event writes a report of the sample counter at RB_SAMPLE_COUNT_ADDR; D3D takes a query's
// count as end report minus begin report. Before the end event D3D writes 0xFFFFFEED into the end
// report (the "finished" marker its GetData polls), and the backends knew an end by that marker
// alone.
//
// With predicated tiling D3D gives a query one report pair per EDRAM tile and sums the pairs: FH1
// creates its queries with the scene's tile count (three with the default 4x MSAA, two with 2x,
// one without tiling), and every tile replays the query's begin and end with its own pair's
// address (the tile's predicate picks one RB_SAMPLE_COUNT_ADDR write). The marker goes only into
// the last pair's end report: the other tiles' ends had none, were taken as begins and dropped
// their tile's host query, so only the last tile was counted (night light flares missing, #995).
//
// FH1's D3D allocates a pair as one 64-byte block of a page of such blocks (a bitmap allocator,
// 4 KB pages): the end report is the block's lower 32 bytes and the begin report the upper 32.
// So an unmarked report that is the lower half of the open query's begin block is that tile's
// end. A begin can never be there: every begin report is the upper half of its block, and the
// lower half is the end report of the same pair, owned by the same query object. Only a begin
// that opens a query sets the open block, and an end closes it, so a stray event outside a query
// is a begin, as before.
#include <cstdint>

namespace rex::graphics::occlusion_query {

constexpr uint32_t kNoOpenBegin = UINT32_MAX;
// A report: eight 32-bit counters (xenos::xe_gpu_depth_sample_counts).
constexpr uint32_t kReportBytes = 0x20;
// A begin and end report pair: the end report first.
constexpr uint32_t kPairBytes = 2 * kReportBytes;

// Whether `report` is the end report of the pair whose begin report is `open_begin`.
constexpr bool IsPairEnd(uint32_t open_begin, uint32_t report) {
  return open_begin != kNoOpenBegin && (open_begin & (kPairBytes - 1)) == kReportBytes &&
         report == open_begin - kReportBytes;
}

// Follows the open query through the ZPD events of one command processor (the thread that runs
// EVENT_WRITE_ZPD: the decoder while the command processor is split, after the recorder has
// caught up).
class EndTracker {
 public:
  // `marked`: the report holds D3D's finished marker. Returns whether the event ends a query.
  bool Classify(bool marked, uint32_t report) {
    const bool end = marked || IsPairEnd(open_begin_, report);
    open_begin_ = end ? kNoOpenBegin : report;
    return end;
  }
  uint32_t open_begin() const { return open_begin_; }
  void Reset() { open_begin_ = kNoOpenBegin; }

 private:
  uint32_t open_begin_ = kNoOpenBegin;
};

}  // namespace rex::graphics::occlusion_query
