// FH1 (#607, patch 1460): the thread timers of the frame cost (src/graphics/fh1_frame_cost.h):
// the frame's new counters add up over a minute, the game waits split into the recorder's
// stores and the rest, and the minute line's clause with them. The rest of the header (the
// slow-frame report, the minute line's other parts, the CPU clocks) is tested by Forza Horizon 1:
// ReImagined's tools/test_frame_cost.cpp against the pinned SDK; the CSV's header and row are
// checked from the sources by scripts/tests/test_frame_cost_csv_wiring.py.
#include "../src/graphics/fh1_frame_cost.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace cost = rex::graphics::fh1_frame_cost;

#define CHECK(x)                                                            \
  do {                                                                      \
    if (!(x)) {                                                             \
      std::fprintf(stderr, "frame cost: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                         \
    }                                                                       \
  } while (false)

namespace {

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

cost::Frame Typical(double ms) {
  cost::Frame f;
  f.ms = ms;
  f.cpu_ms = 8;
  f.gpu_wait_ms = 1;
  f.guest_wait_ms = 5;
  f.draws = 4000;
  return f;
}

// A minute of frames into a fresh summary; the line it logs.
std::string MinuteLine(const cost::Frame& f) {
  cost::Summary summary;
  cost::Snapshot s;
  summary.SetStart(0, 0);
  double t = 0;
  std::string line;
  while (line.empty()) {
    t += f.ms / 1000.0;
    if (summary.OnFrame(f, t)) {
      line = summary.Line(t, s);
    }
  }
  return line;
}

void Sums() {
  cost::Frame a = Typical(33.3), b = Typical(33.3);
  a.decoder_cpu_ms = 4;
  a.ring_empty_ms = 3;
  a.guest_wait_store_ms = 2;
  a.present_wait_ms = 0.5;
  b.decoder_cpu_ms = 1;
  b.ring_empty_ms = 2;
  b.guest_wait_store_ms = 1;
  b.present_wait_ms = 0.25;
  a.Add(b);
  CHECK(a.decoder_cpu_ms == 5 && a.ring_empty_ms == 5);
  CHECK(a.guest_wait_store_ms == 3 && a.present_wait_ms == 0.75);
  CHECK(a.guest_wait_ms == 10 && a.GuestWaitOtherMs() == 7);
  // The rest is never negative, even for a store part a rounding above the game waits (the
  // hand-off gives both from one DecoderTimes, so this only guards the arithmetic).
  cost::Frame c;
  c.guest_wait_ms = 1.0;
  c.guest_wait_store_ms = 1.0000001;
  CHECK(c.GuestWaitOtherMs() == 0);
  // Timers off: all 0.
  const cost::Frame off = Typical(33.3);
  CHECK(off.decoder_cpu_ms == 0 && off.ring_empty_ms == 0 && off.guest_wait_store_ms == 0 &&
        off.present_wait_ms == 0 && off.GuestWaitOtherMs() == 5);
}

// The decoder's numbers reach the frame in one piece (by value, at each swap): the game waits and
// their store part together, nothing left for the next swap, nothing counted twice.
void HandOff() {
  cost::DecoderTimes d;
  d.guest_wait_ms = 3;  // a wait of 3 ms, 2 of them in RecordWaitStore
  d.guest_wait_store_ms = 2;
  d.ring_empty_ms = 4;
  d.cpu_ms = 6;
  d.guest_wait_ms += 1;  // a wait for the game, after it
  const cost::DecoderTimes first = d.Take();
  CHECK(d.guest_wait_ms == 0 && d.guest_wait_store_ms == 0 && d.ring_empty_ms == 0 &&
        d.cpu_ms == 0);
  cost::Frame frame;
  frame.guest_wait_ms = 0.5;  // a wait of the command processor thread itself (unsplit path)
  first.AddTo(frame);
  CHECK(frame.guest_wait_ms == 4.5 && frame.guest_wait_store_ms == 2);
  CHECK(frame.GuestWaitOtherMs() == 2.5);
  CHECK(frame.ring_empty_ms == 4 && frame.decoder_cpu_ms == 6);
  // The next swap: only what came after the first one.
  d.guest_wait_ms = 1;
  const cost::DecoderTimes second = d.Take();
  cost::Frame next;
  second.AddTo(next);
  CHECK(next.guest_wait_ms == 1 && next.guest_wait_store_ms == 0 && next.decoder_cpu_ms == 0);
}

// The decoder's CPU time per swap (DecoderSwapClock): a step only between two timed swaps in a
// row. It is told about every swap and keeps no swap number of its own, so nothing else that
// moves between swaps (the command processor's counter_, which the vblank also advances) can
// make it drop steps, as the first version of 1460 did.
void DecoderClock() {
  cost::DecoderSwapClock clock(cost::CpuClock::Precise::kDirect);
  CHECK(clock.Timed(100, -1) == 0);  // the first readings
  CHECK(clock.Timed(104, -1) == 4);
  for (int i = 1; i <= 100; ++i) {  // every timed swap in a row counts
    CHECK(clock.Timed(104 + 2.0 * i, -1) == 2);
  }
  // Timers off for two swaps (no clock read), then on: the first timed swap only reads the
  // clock (the 96 ms since the last reading are not one swap's), the next counts again.
  clock.Untimed();
  clock.Untimed();
  CHECK(clock.Timed(400, -1) == 0);
  CHECK(clock.Timed(403, -1) == 3);
  // Off for one swap only: dropped as well.
  clock.Untimed();
  CHECK(clock.Timed(410, -1) == 0);
  CHECK(clock.Timed(411.5, -1) == 1.5);
  // Windows: the cycles count only once checked against GetThreadTimes; before that the
  // coarse clock's steps.
  cost::DecoderSwapClock win(cost::CpuClock::Precise::kChecked);
  CHECK(win.Timed(10, 0) == 0);
  CHECK(win.Timed(20, 15.625) == 15.625);
  CHECK(win.check().state() == cost::CpuTimeCheck::State::kUnchecked);
}

void Line() {
  // Split: the decoder's CPU time too.
  cost::Frame f = Typical(50);
  f.thread_timed = true;
  f.decoder_cpu_ms = 4;
  f.ring_empty_ms = 3;
  f.guest_wait_store_ms = 2;
  f.present_wait_ms = 0.5;
  std::string line = MinuteLine(f);
  CHECK(Has(line, "GPU minute 1: 20.0 fps"));
  // The parts before it, as they were (the game's tools/test_frame_cost.cpp reads them).
  CHECK(Has(line,
            "command processor 8.0 ms CPU (2.00 us a draw), 1.0 ms GPU waits, 5.0 ms game "
            "waits, 4000 draws"));
  CHECK(Has(line,
            "memory watch nodes checked (0.0 writes); waits a frame: ring empty 3.0 ms, "
            "recorder's stores 2.0 ms (in the game waits), present steps 0.5 ms; decoder "
            "4.0 ms CPU (1.00 us a draw); a second: "));
  // Words the game's test looks for elsewhere in the line are not in the clause.
  CHECK(!Has(line, "GPU memory") && !Has(line, "resident") && !Has(line, "clocks"));
  CHECK(!Has(line, " C ") && !Has(line, " W"));
  // Without the split (or the timers off): no decoder part.
  f.decoder_cpu_ms = 0;
  f.guest_wait_store_ms = 0;
  line = MinuteLine(f);
  CHECK(Has(line,
            "(0.0 writes); waits a frame: ring empty 3.0 ms, recorder's stores 0.0 ms (in "
            "the game waits), present steps 0.5 ms; a second: "));
  CHECK(!Has(line, "decoder"));
  // Timed but nothing waited: the clause with zeros.
  cost::Frame zero = Typical(50);
  zero.thread_timed = true;
  line = MinuteLine(zero);
  CHECK(Has(line,
            "; waits a frame: ring empty 0.0 ms, recorder's stores 0.0 ms (in the game "
            "waits), present steps 0.0 ms; a second: "));
  // Timers off (no CSV): the line is the one before 1460, byte for byte.
  line = MinuteLine(Typical(50));
  CHECK(Has(line, "memory watch nodes checked (0.0 writes); a second: "));
  CHECK(!Has(line, "waits a frame") && !Has(line, "decoder"));
  // A minute with some timed frames shows the clause (the CSV opened during it).
  {
    cost::Summary summary;
    cost::Snapshot s;
    summary.SetStart(0, 0);
    double t = 0;
    std::string mixed;
    cost::Frame timed = Typical(50), untimed = Typical(50);
    timed.thread_timed = true;
    timed.ring_empty_ms = 6;
    for (int i = 0; mixed.empty(); ++i) {
      t += 0.05;
      if (summary.OnFrame(i % 2 ? timed : untimed, t))
        mixed = summary.Line(t, s);
    }
    CHECK(Has(mixed, "; waits a frame: ring empty 3.0 ms,"));
  }
}

}  // namespace

int main() {
  Sums();
  HandOff();
  DecoderClock();
  Line();
  std::printf("frame cost: all checks passed\n");
  return 0;
}
