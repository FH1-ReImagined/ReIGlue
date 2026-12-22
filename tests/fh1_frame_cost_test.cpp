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
  // A frame's store part is never more than its game waits, but the two are rounded apart in
  // the hand-off: the rest is not negative.
  cost::Frame c;
  c.guest_wait_ms = 1.0;
  c.guest_wait_store_ms = 1.0000001;
  CHECK(c.GuestWaitOtherMs() == 0);
  // Timers off: all 0.
  const cost::Frame off = Typical(33.3);
  CHECK(off.decoder_cpu_ms == 0 && off.ring_empty_ms == 0 && off.guest_wait_store_ms == 0 &&
        off.present_wait_ms == 0 && off.GuestWaitOtherMs() == 5);
}

void Line() {
  // Split: the decoder's CPU time too.
  cost::Frame f = Typical(50);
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
  line = MinuteLine(Typical(50));
  CHECK(Has(line,
            "; waits a frame: ring empty 0.0 ms, recorder's stores 0.0 ms (in the game "
            "waits), present steps 0.0 ms; a second: "));
}

}  // namespace

int main() {
  Sums();
  Line();
  std::printf("frame cost: all checks passed\n");
  return 0;
}
