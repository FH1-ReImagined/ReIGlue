#pragma once
// FH1 (#1198): the frame cost CSV (fh1_frame_cost_csv), the same file from every command processor
// that writes it (Vulkan, Direct3D 12): one header, one row per frame, the same columns in the
// same order with the same meaning. A renderer that cannot measure a column yet writes 0 there.
// The switch is read here only. fh1_frame_cost.h stays free of the runtime (tools/
// test_frame_cost.cpp); this file is the part that needs it (the cvar, the log, the clocks).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>

#include "fh1_frame_cost.h"

namespace rex::graphics::fh1_frame_cost {

// The columns of every row, in order (tools read them by name). A renderer may add columns of
// its own after them (Vulkan's scene surface, test only).
extern const char kCsvColumns[];

// Whether fh1_frame_cost_csv is set.
bool CsvRequested();

// When fh1_frame_cost_csv is set: opens it, writes the header (kCsvColumns, extra_columns, the
// line's end) and logs which renderer writes it, or why it could not be opened. nullptr when not
// set or not opened. Called once, by the command processor that writes the rows.
std::FILE* OpenCsv(const char* renderer, const char* extra_columns = "");

// One frame's kCsvColumns, without the line's end (a renderer's own columns may follow). t: the
// seconds since the first frame; the texture total is TextureBytes(); the render target total
// and count are the renderer's (0 where not known).
void WriteCsvRow(std::FILE* csv, const Frame& frame, double t, uint64_t render_target_bytes,
                 uint32_t render_target_count);

// A row's end, after its columns (a renderer's own ones included): the line's end, and a flush
// when at least a second has passed since the last one (the first row flushes). The file is never
// closed: a window close (_Exit), the close watchdog (TerminateProcess) and a device loss (abort)
// all skip the C runtime's buffers, so this bounds what an exit loses to about a second of rows
// (one row when frames take longer). The only flush of the CSV.
void EndCsvRow(std::FILE* csv, std::chrono::steady_clock::time_point now);

// A command processor that writes the CSV says so when it is made (its constructor), before
// CommandProcessor::Initialize, which then warns once when the switch is set and no command
// processor of this plugin writes it. Both of this plugin's command processors (Vulkan, Direct3D
// 12) write it, so today the warning cannot fire; it is there for a renderer added later.
void RegisterCsvWriter(const char* renderer);
void WarnIfCsvNotWritten();

// Direct3D 12: true while its command processor writes the CSV (set at the first frame end that
// opened the file). Its own counters (draws, uploads, GPU waits) are kept only then, so with the
// switch off they cost this test and nothing else. Vulkan keeps its counters always (its
// slow-frame log line uses them).
inline bool& D3D12CountersOn() {
  static bool on = false;
  return on;
}

// FH1 (#607, patch 1460): whether the thread timers run (Frame's decoder_cpu_ms, ring_empty_ms,
// guest_wait_store_ms, present_wait_ms): only while a frame's numbers are written somewhere.
// Vulkan sets it at every frame end: the CSV is written or the GPU log writes its info lines
// (the minute line, MinuteLineLogged). Direct3D 12 sets it where it opens the CSV (it has no
// minute line). Off: no clock reads for them, one relaxed load and a branch per stall, wait,
// swap and present wait. Read on the decoder and the recorder, a frame late at most.
inline std::atomic<bool>& ThreadTimersOn() {
  static std::atomic<bool> on{false};
  return on;
}
bool MinuteLineLogged();

// A Timer (fh1_frame_cost.h) that runs only when on is true: no clock reads otherwise.
class GatedTimer {
 public:
  GatedTimer(bool on, double& ms) : ms_(on ? &ms : nullptr) {
    if (ms_)
      start_ = std::chrono::steady_clock::now();
  }
  ~GatedTimer() {
    if (ms_) {
      *ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_)
                  .count();
    }
  }
  GatedTimer(const GatedTimer&) = delete;
  GatedTimer& operator=(const GatedTimer&) = delete;

 private:
  double* ms_;
  std::chrono::steady_clock::time_point start_;
};

// The command processor thread's CPU time, in ms since it started, from a precise clock and a
// coarse one (negative where there is none; fh1_frame_cost.h CpuClock decides which one times the
// frames). Linux and macOS: CLOCK_THREAD_CPUTIME_ID, no coarse one. Windows: the thread's cycles
// (QueryThreadCycleTime) at the time stamp counter's rate, measured once for 2 ms against
// QueryPerformanceCounter, only with an invariant time stamp counter (CPUID 0x80000007 EDX bit 8);
// and GetThreadTimes, which CpuClock checks the cycles against.
double ThreadCpuPreciseMs();
double ThreadCpuCoarseMs();

}  // namespace rex::graphics::fh1_frame_cost
