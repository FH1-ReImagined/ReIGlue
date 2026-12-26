#pragma once
// FH1 (#268, #725, #1131): how much work one GPU submission holds, and the submissions the GPU
// was slow to finish. Shared by the Vulkan and Direct3D 12 command processors.
//
// Windows resets the GPU when one submission keeps it from switching to other work for 2 s
// (TDR, "device lost"/"device removed"). On a Vega APU with its carve-out nearly full the game's
// frames took 50 ms, now and then 200-450 ms, and then one submission 3.8 s (#268). So a
// submission is ended after so many draws (vulkan_submission_draw_limit,
// d3d12_submission_draw_limit): the next draw starts a new one, as after a resolve that is copied
// back. And waits of the command processor for the GPU of kSlowWaitMs or more are logged with the
// draws of the submission waited for, so a player's log shows whether a slow submission held
// much work.
//
// The automatic limit (the settings' -1), ChooseLimit:
// - Windows, every integrated GPU (Vulkan: the device type, or the carve-out rule below;
//   Direct3D 12: a UMA device): kWindowsIntegratedDrawLimit (1560, #1131). A Ryzen 5 5500U (Vega)
//   still lost the device at Red Rock with 1000 draws a submission on both renderers (the GPU was
//   on draw 59 of 1001 on Vulkan, on draw 887 of a list of 1039 on Direct3D 12) and played clean
//   with 100; an Intel UHD reports one 4 GB heap, which the carve-out rule does not count as
//   small, so on Vulkan it had no limit at all.
//   The same for what counts as one there without being one: Vulkan's test budget cap
//   (vulkan_device_local_budget_mb, part of fh1_device_memory's integrated()) and Direct3D 12's
//   software adapter (WARP reports UMA); the start-up line names them.
// - Elsewhere (Linux: no 2 s timeout there), and the Windows build under Wine or Proton (a Steam
//   Deck running it included: the timeout is the Windows kernel's, not Wine's):
//   kIntegratedDrawLimit on an integrated GPU with a small carve-out that can move memory
//   (fh1_device_memory's integrated(), #268; Direct3D 12: UMA), no limit otherwise: unchanged by
//   1560, the Steam Deck included.
// - Any GPU: none on a discrete one.
//
// Free of the Vulkan, Direct3D and platform headers (the caller passes the platform, Wine and the
// device type in; ../fh1_wine.h finds Wine)
// so that tests/fh1_submission_watch_test.cpp and Forza Horizon 1: ReImagined's
// tools/test_submission_watch.cpp can test it.
#include <array>
#include <cstdint>
#include <cstring>
#include <string>

namespace rex::graphics::vulkan::fh1_submission_watch {

// The automatic limit on Windows integrated GPUs (1560): the value that held on the #1131 Vega.
constexpr int32_t kWindowsIntegratedDrawLimit = 100;
// The automatic limit elsewhere on an integrated GPU with a small carve-out (#268).
constexpr int32_t kIntegratedDrawLimit = 1000;
// Direct3D 12: ending a submission waits for the pipelines still being created for it, so while
// some are, a split is put off until the submission holds this many times the limit.
constexpr uint32_t kPipelinesPutOffFactor = 2;
constexpr int64_t kSlowWaitMs = 250;
constexpr int64_t kSlowLogIntervalMs = 10000;
constexpr uint32_t kMaxSlowLogs = 50;
// The split line: the first split, then at most one every 5 minutes.
constexpr int64_t kSplitLogIntervalMs = 300000;

// What the automatic limit goes by.
struct Gpu {
  bool windows = false;          // a Windows build (its 2 s GPU timeout)
  bool wine = false;             // ... running under Wine or Proton: the other platforms' rule
  bool integrated = false;       // Vulkan: device type integrated; Direct3D 12: UMA
  bool small_carve_out = false;  // Vulkan: fh1_device_memory's integrated(); D3D12: UMA
  bool test_cap = false;         // Vulkan: small_carve_out only by vulkan_device_local_budget_mb
  bool software = false;         // Direct3D 12: a software adapter (WARP), which reports UMA
  bool test = false;             // FORZA_TEST_INTEGRATED_GPU made it so
};

// Whether Windows' rule applies: a Windows build not under Wine.
inline bool WindowsRule(const Gpu& gpu) {
  return gpu.windows && !gpu.wine;
}

enum class Why : uint8_t {
  kSetting,            // the setting is 0 or more
  kWindowsIntegrated,  // automatic: an integrated GPU on Windows
  kSmallCarveOut,      // automatic: an integrated GPU with a small carve-out, not on Windows
  kNone,               // automatic: none of those
};

struct Limit {
  uint32_t draws = 0;  // 0: no limit
  Why why = Why::kNone;
};

// The draws a submission may hold: the setting (-1 = automatic, see above; 0 = no limit; N).
inline Limit ChooseLimit(int32_t setting, const Gpu& gpu) {
  if (setting >= 0)
    return {uint32_t(setting), Why::kSetting};
  if (WindowsRule(gpu) && (gpu.integrated || gpu.small_carve_out)) {
    return {uint32_t(kWindowsIntegratedDrawLimit), Why::kWindowsIntegrated};
  }
  if (!WindowsRule(gpu) && gpu.small_carve_out) {
    return {uint32_t(kIntegratedDrawLimit), Why::kSmallCarveOut};
  }
  return {0, Why::kNone};
}

// The rule without a platform (#268's: 1000 on an integrated GPU with a small carve-out), as
// before 1560; Forza Horizon 1's tools/test_submission_watch.cpp tests it.
inline uint32_t DrawLimit(int32_t setting, bool integrated) {
  Gpu gpu;
  gpu.small_carve_out = integrated;
  return ChooseLimit(setting, gpu).draws;
}

// FORZA_TEST_INTEGRATED_GPU (test only, unset by default): "1" treats the GPU as an integrated
// one with a small carve-out under this platform's rule, "windows" under Windows' rule too (to
// see the Windows limit on a Linux PC without an integrated GPU, or under Wine). Anything else
// changes nothing.
inline Gpu ApplyTestIntegrated(Gpu gpu, const char* value) {
  if (!value)
    return gpu;
  const bool one = std::strcmp(value, "1") == 0;
  const bool windows = std::strcmp(value, "windows") == 0;
  if (!one && !windows)
    return gpu;
  gpu.integrated = gpu.small_carve_out = gpu.test = true;
  if (windows) {
    gpu.windows = true;
    gpu.wine = false;
  }
  return gpu;
}

// The start-up line: the limit in force and why. `renderer` "Vulkan" or "Direct3D 12".
inline std::string DescribeLimit(const char* renderer, const char* setting_name, int32_t setting,
                                 const Gpu& gpu) {
  const Limit limit = ChooseLimit(setting, gpu);
  std::string text = std::string(renderer) + " submissions: ";
  text += limit.draws ? "at most " + std::to_string(limit.draws) + " draws each"
                      : std::string("no draw limit");
  text += " (";
  switch (limit.why) {
    case Why::kSetting:
      break;
    case Why::kWindowsIntegrated:
      text += gpu.software ? "automatic: a software adapter on Windows, which reports shared "
                             "memory as an integrated GPU does; "
              : gpu.test_cap && !gpu.integrated
                  ? "automatic: the test budget cap (vulkan_device_local_budget_mb) places "
                    "memory as on an integrated GPU, on Windows; "
                  : "automatic: an integrated GPU on Windows, which resets the driver when the "
                    "GPU takes 2 s for one submission; ";
      break;
    case Why::kSmallCarveOut:
      text += gpu.software   ? "automatic: a software adapter, which reports shared memory as an "
                               "integrated GPU does; "
              : gpu.test_cap ? "automatic: the test budget cap (vulkan_device_local_budget_mb) "
                               "places memory as on an integrated GPU with a small carve-out; "
                             : "automatic: an integrated GPU with a small carve-out; ";
      break;
    case Why::kNone:
      text += WindowsRule(gpu)             ? "automatic: not an integrated GPU; "
              : gpu.integrated && gpu.wine ? "automatic: an integrated GPU without a small "
                                             "carve-out; "
              : gpu.integrated             ? "automatic: an integrated GPU, not on Windows, "
                                             "without a small carve-out; "
                                           : "automatic: not an integrated GPU; ";
      break;
  }
  if (gpu.windows && gpu.wine && limit.why != Why::kSetting) {
    text += "under Wine or Proton, which has no 2 s GPU timeout: the rule of other platforms; ";
  }
  text += std::string(setting_name) + " = " + std::to_string(setting) + ")";
  if (gpu.test)
    text += " [FORZA_TEST_INTEGRATED_GPU: treated as an integrated GPU]";
  return text;
}

// Whether to end the open submission before the next draw.
inline bool ShouldSplit(uint32_t draws_in_submission, uint32_t limit) {
  return limit && draws_in_submission >= limit;
}

// The decision before a draw, with what can put a split off: an open occlusion query (the
// submission's end would cut it short: the draws of one query) and, on Direct3D 12, pipelines
// still being created (until kPipelinesPutOffFactor times the limit).
enum class Split : uint8_t { kNo, kNow, kPutOffQuery, kPutOffPipelines };
inline Split Decide(uint32_t held, uint32_t limit, bool query_open, bool creating_pipelines) {
  if (!ShouldSplit(held, limit))
    return Split::kNo;
  if (query_open)
    return Split::kPutOffQuery;
  if (creating_pipelines && uint64_t(held) < uint64_t(limit) * kPipelinesPutOffFactor) {
    return Split::kPutOffPipelines;
  }
  return Split::kNow;
}

// The splits and the submissions that held more than the limit, for the split line.
class SplitCount {
 public:
  // A submission ended holding `held` draws under `limit` (0: none).
  void Ended(uint32_t held, uint32_t limit) {
    if (!limit || held <= limit)
      return;
    ++over_;
    if (held > largest_over_)
      largest_over_ = held;
  }
  // A submission was ended at the limit: whether to log the split line now (the first, then at
  // most one every kSplitLogIntervalMs).
  // past_pipelines: Direct3D 12 ended it at kPipelinesPutOffFactor times the limit while
  // pipelines were still being created (this thread then builds the queued ones and waits).
  bool Split(int64_t now_ms, bool past_pipelines = false) {
    ++splits_;
    if (past_pipelines)
      ++past_pipelines_;
    if (logged_ && now_ms < last_log_ms_ + kSplitLogIntervalMs)
      return false;
    logged_ = true;
    last_log_ms_ = now_ms;
    return true;
  }
  uint64_t splits() const { return splits_; }
  uint64_t past_pipelines() const { return past_pipelines_; }
  uint64_t over() const { return over_; }
  uint32_t largest_over() const { return largest_over_; }

 private:
  uint64_t splits_ = 0;
  uint64_t past_pipelines_ = 0;
  uint64_t over_ = 0;
  uint32_t largest_over_ = 0;
  bool logged_ = false;
  int64_t last_log_ms_ = 0;
};

// The split line: `held` draws when the submission was ended, the limit and the counts so far.
inline std::string SplitLine(const char* renderer, uint32_t held, uint32_t limit,
                             const SplitCount& count) {
  std::string text = std::string(renderer) + ": ended a submission after " + std::to_string(held) +
                     " draws (limit " + std::to_string(limit) + "; " +
                     std::to_string(count.splits()) + " so far)";
  if (count.over()) {
    text += "; " + std::to_string(count.over()) +
            " held more than the limit (an occlusion query open, pipelines being created or "
            "one draw's own render target transfers), the largest " +
            std::to_string(count.largest_over()) + " draws";
  }
  if (count.past_pipelines()) {
    text += "; " + std::to_string(count.past_pipelines()) +
            " ended at twice the limit while pipelines were being created";
  }
  return text;
}

// The last submissions: their draws and when they were handed to the GPU. kRecords: at 100
// draws a submission a frame is 36-65 submissions, and the wait at a frame's start is for the
// last one of the frame three back: 512 keep about eight such frames.
class Watch {
 public:
  static constexpr uint32_t kRecords = 512;

  struct Record {
    uint64_t submission = 0;
    uint32_t draws = 0;
    int64_t submitted_ms = 0;
  };

  void Submitted(uint64_t submission, uint32_t draws, int64_t now_ms) {
    Record& r = records_[submission % records_.size()];
    r.submission = submission;
    r.draws = draws;
    r.submitted_ms = now_ms;
  }

  // The record of a submission among the last ones, or nullptr.
  const Record* Find(uint64_t submission) const {
    const Record& r = records_[submission % records_.size()];
    return r.submission == submission && submission ? &r : nullptr;
  }

  // A wait for the GPU ended after `waited_ms`: whether to log it (slow, and not too often).
  bool ShouldLogWait(int64_t waited_ms, int64_t now_ms) {
    if (waited_ms < slow_wait_ms_) return false;
    ++slow_waits_;
    if (logged_ >= kMaxSlowLogs || (logged_ && now_ms < last_log_ms_ + kSlowLogIntervalMs)) {
      return false;
    }
    ++logged_;
    last_log_ms_ = now_ms;
    return true;
  }
  // Slow waits since the last logged one (that one included).
  uint32_t TakeSlowWaits() {
    const uint32_t n = slow_waits_;
    slow_waits_ = 0;
    return n;
  }
  // Tests: log shorter waits too (FORZA_TEST_SLOW_WAIT_MS).
  void SetSlowWaitMs(int64_t ms) { slow_wait_ms_ = ms; }

 private:
  std::array<Record, kRecords> records_{};
  int64_t slow_wait_ms_ = kSlowWaitMs;
  uint32_t slow_waits_ = 0;
  uint32_t logged_ = 0;
  int64_t last_log_ms_ = 0;
};

}  // namespace rex::graphics::vulkan::fh1_submission_watch
