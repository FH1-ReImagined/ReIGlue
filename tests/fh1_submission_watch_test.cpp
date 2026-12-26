// FH1 (1560, #1131): the draw limit per GPU submission
// (src/graphics/vulkan/fh1_submission_watch.h): on Windows every integrated GPU gets the automatic
// limit of 100, whatever its carve-out; Linux keeps the rule it had (1000 on an integrated GPU with
// a small carve-out, else none); a setting of 0 or more always wins; the test switch
// FORZA_TEST_INTEGRATED_GPU; the start-up line; what puts a split off; the split line. The rest of
// the header (the slow-wait log, the records) is tested by Forza Horizon 1: ReImagined's
// tools/test_submission_watch.cpp against the pinned SDK, which also keeps the two-argument
// DrawLimit of #268.
#include "fh1_submission_watch.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace w = rex::graphics::vulkan::fh1_submission_watch;

#define CHECK(x)                                                                  \
  do {                                                                            \
    if (!(x)) {                                                                   \
      std::fprintf(stderr, "submission watch: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                               \
    }                                                                             \
  } while (false)

namespace {

w::Gpu MakeGpu(bool windows, bool integrated, bool small_carve_out) {
  w::Gpu gpu;
  gpu.windows = windows;
  gpu.integrated = integrated;
  gpu.small_carve_out = small_carve_out;
  return gpu;
}

// ReIGlue main's rule before 1560 (0230's DrawLimit, both renderers: Vulkan passed
// fh1_device_memory's integrated(), Direct3D 12 UMA), copied here so that the "unchanged off
// Windows" checks do not compare the header with itself.
uint32_t MainDrawLimit(int32_t setting, bool integrated) {
  if (setting >= 0)
    return uint32_t(setting);
  return integrated ? 1000u : 0u;
}

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

}  // namespace

int main() {
  CHECK(w::kWindowsIntegratedDrawLimit == 100);
  CHECK(w::kIntegratedDrawLimit == 1000);

  // Windows: every integrated GPU gets 100, whatever its carve-out (an Intel UHD reports one 4 GB
  // heap: integrated by type, not a small carve-out); the carve-out rule alone (the test budget
  // cap, or an integrated device of another type) too; a discrete GPU none.
  {
    const w::Limit uhd = w::ChooseLimit(-1, MakeGpu(true, true, false));
    CHECK(uhd.draws == 100 && uhd.why == w::Why::kWindowsIntegrated);
    const w::Limit vega = w::ChooseLimit(-1, MakeGpu(true, true, true));
    CHECK(vega.draws == 100 && vega.why == w::Why::kWindowsIntegrated);
    CHECK(w::ChooseLimit(-1, MakeGpu(true, false, true)).draws == 100);
    const w::Limit discrete = w::ChooseLimit(-1, MakeGpu(true, false, false));
    CHECK(discrete.draws == 0 && discrete.why == w::Why::kNone);
  }
  // Linux and the Windows build under Wine or Proton: as before 1560. An integrated GPU with a
  // small carve-out 1000, one with a big carve-out none, a discrete GPU none; and for every
  // setting and combination (test cap, software adapter included) the same as main's rule.
  {
    const w::Limit small = w::ChooseLimit(-1, MakeGpu(false, true, true));
    CHECK(small.draws == 1000 && small.why == w::Why::kSmallCarveOut);
    const w::Limit big = w::ChooseLimit(-1, MakeGpu(false, true, false));
    CHECK(big.draws == 0 && big.why == w::Why::kNone);
    CHECK(w::ChooseLimit(-1, MakeGpu(false, false, false)).draws == 0);
    for (int32_t setting : {-1, 0, 1, 100, 250, 1000, 5000}) {
      for (int bits = 0; bits < 32; ++bits) {
        w::Gpu gpu = MakeGpu(bits & 1, bits & 2, bits & 4);
        gpu.test_cap = bits & 8;
        gpu.software = bits & 16;
        // Linux (windows false), and any Windows build under Wine.
        for (int wine = 0; wine < 2; ++wine) {
          gpu.wine = wine;
          if (gpu.windows && !gpu.wine)
            continue;
          CHECK(w::ChooseLimit(setting, gpu).draws == MainDrawLimit(setting, gpu.small_carve_out));
        }
      }
      CHECK(w::DrawLimit(setting, true) == MainDrawLimit(setting, true));
      CHECK(w::DrawLimit(setting, false) == MainDrawLimit(setting, false));
    }
    // Under Wine an integrated GPU with a small carve-out (a Steam Deck running the Windows
    // build) keeps 1000, not Windows' 100.
    w::Gpu deck = MakeGpu(true, true, true);
    deck.wine = true;
    CHECK(w::ChooseLimit(-1, deck).draws == 1000 &&
          w::ChooseLimit(-1, deck).why == w::Why::kSmallCarveOut);
    CHECK(!w::WindowsRule(deck) && w::WindowsRule(MakeGpu(true, false, false)));
  }
  // #268's two-argument rule, unchanged.
  CHECK(w::DrawLimit(-1, true) == 1000);
  CHECK(w::DrawLimit(-1, false) == 0);
  CHECK(w::DrawLimit(0, true) == 0);
  CHECK(w::DrawLimit(250, false) == 250);
  // A setting of 0 or more wins on every platform and GPU.
  for (int windows = 0; windows < 2; ++windows) {
    for (int integrated = 0; integrated < 2; ++integrated) {
      for (int carve = 0; carve < 2; ++carve) {
        const w::Gpu gpu = MakeGpu(windows, integrated, carve);
        CHECK(w::ChooseLimit(0, gpu).draws == 0 && w::ChooseLimit(0, gpu).why == w::Why::kSetting);
        CHECK(w::ChooseLimit(250, gpu).draws == 250);
        CHECK(w::ChooseLimit(1000, gpu).draws == 1000);
        CHECK(w::ChooseLimit(7, gpu).why == w::Why::kSetting);
      }
    }
  }

  // FORZA_TEST_INTEGRATED_GPU: off unless "1" or "windows".
  {
    const w::Gpu discrete_linux = MakeGpu(false, false, false);
    for (const char* off : {static_cast<const char*>(nullptr), "", "0", "yes", "Windows", "1 "}) {
      const w::Gpu gpu = w::ApplyTestIntegrated(discrete_linux, off);
      CHECK(!gpu.test && !gpu.integrated && !gpu.small_carve_out && !gpu.windows);
      CHECK(w::ChooseLimit(-1, gpu).draws == 0);
    }
    const w::Gpu one = w::ApplyTestIntegrated(discrete_linux, "1");
    CHECK(one.test && !one.windows && w::ChooseLimit(-1, one).draws == 1000);
    const w::Gpu as_windows = w::ApplyTestIntegrated(discrete_linux, "windows");
    w::Gpu under_wine = MakeGpu(true, false, false);
    under_wine.wine = true;
    CHECK(w::ChooseLimit(-1, w::ApplyTestIntegrated(under_wine, "windows")).draws == 100);
    CHECK(w::ChooseLimit(-1, w::ApplyTestIntegrated(under_wine, "1")).draws == 1000);
    CHECK(as_windows.test && as_windows.windows && w::ChooseLimit(-1, as_windows).draws == 100);
    CHECK(w::ChooseLimit(-1, w::ApplyTestIntegrated(MakeGpu(true, false, false), "1")).draws ==
          100);
    // A setting still wins.
    CHECK(w::ChooseLimit(250, as_windows).draws == 250);
  }

  // The start-up line: the limit and why, the setting's name and value, the test switch.
  {
    const std::string uhd =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, MakeGpu(true, true, false));
    CHECK(Has(uhd, "Vulkan submissions: at most 100 draws each"));
    CHECK(Has(uhd, "integrated GPU on Windows"));
    CHECK(Has(uhd, "vulkan_submission_draw_limit = -1"));
    CHECK(!Has(uhd, "FORZA_TEST"));
    const std::string deck =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, MakeGpu(false, true, true));
    CHECK(Has(deck, "at most 1000 draws each") && Has(deck, "small carve-out"));
    const std::string big =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, MakeGpu(false, true, false));
    CHECK(Has(big, "no draw limit") && Has(big, "not on Windows"));
    const std::string discrete = w::DescribeLimit("Direct3D 12", "d3d12_submission_draw_limit", -1,
                                                  MakeGpu(true, false, false));
    CHECK(Has(discrete, "Direct3D 12 submissions: no draw limit") &&
          Has(discrete, "not an integrated GPU") &&
          Has(discrete, "d3d12_submission_draw_limit = -1"));
    const std::string set =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", 250, MakeGpu(true, true, true));
    CHECK(Has(set, "at most 250 draws each (vulkan_submission_draw_limit = 250)"));
    const std::string none =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", 0, MakeGpu(true, true, true));
    CHECK(Has(none, "no draw limit (vulkan_submission_draw_limit = 0)"));
    // What counts as integrated without being one, and Wine, are named.
    w::Gpu cap = MakeGpu(true, false, true);
    cap.test_cap = true;
    const std::string capped = w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, cap);
    CHECK(Has(capped, "at most 100 draws each") && Has(capped, "test budget cap") &&
          !Has(capped, "an integrated GPU on Windows"));
    cap.windows = false;
    CHECK(Has(w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, cap),
              "at most 1000 draws each (automatic: the test budget cap"));
    w::Gpu warp = MakeGpu(true, true, true);
    warp.software = true;
    const std::string soft =
        w::DescribeLimit("Direct3D 12", "d3d12_submission_draw_limit", -1, warp);
    CHECK(Has(soft, "at most 100 draws each") && Has(soft, "a software adapter on Windows") &&
          !Has(soft, "an integrated GPU on Windows"));
    w::Gpu proton = MakeGpu(true, true, true);
    proton.wine = true;
    const std::string wine = w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, proton);
    CHECK(Has(wine, "at most 1000 draws each") && Has(wine, "small carve-out") &&
          Has(wine, "under Wine or Proton") && !Has(wine, "on Windows"));
    proton.small_carve_out = false;
    const std::string wine_big =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1, proton);
    CHECK(Has(wine_big, "no draw limit") && Has(wine_big, "under Wine or Proton"));
    CHECK(!Has(w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", 250, proton), "Wine"));
    const std::string test =
        w::DescribeLimit("Vulkan", "vulkan_submission_draw_limit", -1,
                         w::ApplyTestIntegrated(MakeGpu(false, false, false), "windows"));
    CHECK(Has(test, "at most 100 draws each") && Has(test, "FORZA_TEST_INTEGRATED_GPU"));
  }

  // What puts a split off: an open occlusion query; pipelines being created until twice the
  // limit; no limit never splits.
  {
    CHECK(w::Decide(99, 100, false, false) == w::Split::kNo);
    CHECK(w::Decide(100, 100, false, false) == w::Split::kNow);
    CHECK(w::Decide(100, 100, true, false) == w::Split::kPutOffQuery);
    CHECK(w::Decide(5000, 100, true, true) == w::Split::kPutOffQuery);
    CHECK(w::Decide(100, 100, false, true) == w::Split::kPutOffPipelines);
    CHECK(w::Decide(199, 100, false, true) == w::Split::kPutOffPipelines);
    CHECK(w::Decide(200, 100, false, true) == w::Split::kNow);
    CHECK(w::Decide(100000, 0, false, false) == w::Split::kNo);
    CHECK(w::Decide(0xFFFFFFFFu, 0xF0000000u, false, true) == w::Split::kPutOffPipelines);
  }
  // A 5500-draw frame at the Windows limit reaches the GPU in 55 parts.
  {
    const uint32_t limit = w::ChooseLimit(-1, MakeGpu(true, true, false)).draws;
    uint32_t in_submission = 0, submissions = 1;
    for (int draw = 0; draw < 5500; ++draw) {
      if (w::Decide(in_submission, limit, false, false) == w::Split::kNow) {
        ++submissions;
        in_submission = 0;
      }
      ++in_submission;
    }
    CHECK(submissions == 55 && in_submission == 100);
  }

  // The split count and its line: the first split logged, then at most one every 5 minutes;
  // submissions over the limit counted with the largest.
  {
    w::SplitCount count;
    CHECK(count.Split(1000));
    CHECK(!count.Split(2000));
    CHECK(!count.Split(1000 + w::kSplitLogIntervalMs - 1));
    CHECK(count.Split(1000 + w::kSplitLogIntervalMs));
    CHECK(count.splits() == 4);
    count.Ended(100, 100);
    count.Ended(5000, 0);
    CHECK(count.over() == 0);
    std::string line = w::SplitLine("Vulkan", 100, 100, count);
    CHECK(Has(line, "Vulkan: ended a submission after 100 draws (limit 100; 4 so far)"));
    CHECK(!Has(line, "held more"));
    count.Ended(140, 100);
    count.Ended(120, 100);
    CHECK(count.over() == 2 && count.largest_over() == 140);
    line = w::SplitLine("Direct3D 12", 101, 100, count);
    CHECK(Has(line, "2 held more than the limit") && Has(line, "the largest 140 draws"));
    CHECK(!Has(line, "while pipelines"));
    count.Split(5000000, true);
    CHECK(count.splits() == 5 && count.past_pipelines() == 1);
    CHECK(Has(w::SplitLine("Direct3D 12", 200, 100, count),
              "1 ended at twice the limit while pipelines were being created"));
  }

  // The records outlast three frames at 100 (36-65 submissions a frame): 512 of them.
  {
    static w::Watch watch;
    CHECK(w::Watch::kRecords == 512);
    for (uint64_t s = 1; s <= 600; ++s)
      watch.Submitted(s, uint32_t(s * 10), int64_t(s));
    CHECK(watch.Find(600) && watch.Find(600)->draws == 6000);
    CHECK(watch.Find(89) && watch.Find(89)->draws == 890);
    CHECK(!watch.Find(88));  // overwritten by 600
    // The frame-open wait awaits frame N-3's last submission: three frames of 65 back is there.
    CHECK(watch.Find(600 - 3 * 65));
  }

  std::puts("submission watch (1560): ok");
  return 0;
}
