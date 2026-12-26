// 1290: ShaderWarmupProgressCounter, the progress lines of Direct3D 12's storage replay.
#include <rex/graphics/shader_warmup_progress.h>

#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace {
unsigned failures = 0;
void Check(bool result, const char* what) {
  if (!result) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

// The counts that get a line when completions arrive one at a time.
std::vector<size_t> LinesOneByOne(size_t total) {
  rex::graphics::ShaderWarmupProgressCounter counter;
  counter.Reset(total);
  std::vector<size_t> lines;
  for (size_t i = 0; i < total; ++i) {
    if (size_t line = counter.Add(1)) {
      lines.push_back(line);
    }
  }
  return lines;
}

// The Vulkan replay's rule (0422): a line at each multiple of the step and at the total.
std::vector<size_t> VulkanLines(size_t total) {
  const size_t step = rex::graphics::ShaderWarmupProgressCounter::StepFor(total);
  std::vector<size_t> lines;
  for (size_t done = 1; done <= total; ++done) {
    if (done % step == 0 || done == total) {
      lines.push_back(done);
    }
  }
  return lines;
}
}  // namespace

int main() {
  using rex::graphics::ShaderWarmupProgressCounter;

  Check(ShaderWarmupProgressCounter::StepFor(0) == 16, "step 16 for none");
  Check(ShaderWarmupProgressCounter::StepFor(100) == 16, "step 16 for 100");
  Check(ShaderWarmupProgressCounter::StepFor(2831) == 88, "step 88 for 2831");

  // One at a time: the same lines as the Vulkan replay, about 32 of them, rising, the last the
  // total.
  for (size_t total : {size_t(1), size_t(15), size_t(16), size_t(17), size_t(100), size_t(512),
                       size_t(513), size_t(2831), size_t(100000)}) {
    const std::vector<size_t> lines = LinesOneByOne(total);
    Check(lines == VulkanLines(total), "lines as the Vulkan replay");
    Check(!lines.empty() && lines.back() == total, "the last line is the total");
    Check(lines.size() <= 34, "at most about 32 lines");
    for (size_t i = 1; i < lines.size(); ++i) {
      Check(lines[i] > lines[i - 1], "lines rise");
    }
  }
  Check(LinesOneByOne(2831).size() == 33, "33 lines for 2831 (32 steps of 88 and the total)");

  {
    // Skipped descriptions added at once: one line for the steps they cross.
    ShaderWarmupProgressCounter counter;
    counter.Reset(100);
    Check(counter.Add(10) == 0, "10 of 100: no line");
    Check(counter.Add(40) == 50, "50 of 100 crosses 16, 32 and 48: one line");
    Check(counter.Add(0) == 0, "adding none: no line");
    Check(counter.Add(1000) == 100, "capped at the total");
    Check(counter.done() == 100, "done is the total");
    Check(counter.Add(1) == 0, "nothing after the total");
    Check(counter.done() == 100, "still the total");
  }

  {
    // An empty or reset counter.
    ShaderWarmupProgressCounter counter;
    Check(counter.Add(1) == 0 && counter.done() == 0, "no total: no line");
    counter.Reset(3);
    Check(counter.Add(1) == 0 && counter.Add(1) == 0 && counter.Add(1) == 3, "3: the total only");
    counter.Reset(2);
    Check(counter.done() == 0 && counter.total() == 2, "a reset starts again");
    Check(counter.Add(2) == 2, "2 of 2");
  }

  {
    // Threads, one lock around Add and the line, as the replay: every completion is counted, the
    // lines rise and the last is the total.
    for (int round = 0; round < 50; ++round) {
      const size_t total = 2831;
      ShaderWarmupProgressCounter counter;
      counter.Reset(total);
      std::mutex lock;
      std::vector<size_t> lines;
      const size_t skipped = 31;
      std::vector<std::thread> threads;
      const size_t thread_count = 7;
      const size_t per_thread = (total - skipped) / thread_count;
      for (size_t t = 0; t < thread_count; ++t) {
        threads.emplace_back([&, t]() {
          const size_t count = t + 1 == thread_count
                                   ? total - skipped - per_thread * (thread_count - 1)
                                   : per_thread;
          for (size_t i = 0; i < count; ++i) {
            std::lock_guard<std::mutex> guard(lock);
            if (size_t line = counter.Add(1)) {
              lines.push_back(line);
            }
          }
        });
      }
      {
        std::lock_guard<std::mutex> guard(lock);
        if (size_t line = counter.Add(skipped)) {
          lines.push_back(line);
        }
      }
      for (std::thread& thread : threads) {
        thread.join();
      }
      Check(counter.done() == total, "threads: every completion counted");
      Check(!lines.empty() && lines.back() == total, "threads: the last line is the total");
      bool rising = true;
      for (size_t i = 1; i < lines.size(); ++i) {
        rising = rising && lines[i] > lines[i - 1];
      }
      Check(rising, "threads: lines rise");
      Check(lines.size() <= 34, "threads: about 32 lines");
    }
  }

  if (failures) {
    std::printf("%u failures\n", failures);
    return 1;
  }
  std::printf("shader_warmup_progress_test: all passed\n");
  return 0;
}
