// FH1 (#983): RateLimiter, the first few lines in full, then a count every interval.
#include <rex/logging/rate_limit.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

int main() {
  using rex::log::RateLimiter;
  using namespace std::chrono_literals;
  unsigned failures = 0;
  auto check = [&](bool result, const char* what) {
    if (!result) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  };

  {
    RateLimiter limiter(3, 5s);
    const RateLimiter::Clock::time_point t0 = RateLimiter::Clock::now();
    // The burst: three lines, the last says later ones are counted.
    for (int i = 0; i < 3; ++i) {
      const RateLimiter::Line line = limiter.Admit(t0 + i * 1ms);
      check(line.log && line.count == 1 && !line.count_line, "burst lines are logged");
      check(line.last_of_burst == (i == 2), "the third is the last of the burst");
      check(line.Suffix() == (i == 2 ? " (later ones are counted every 5 s)" : ""), "burst suffix");
    }
    // Within 5 s of the last line: counted, not logged.
    for (int i = 0; i < 1000; ++i) {
      check(!limiter.Admit(t0 + 2ms + i * 4ms).log, "counted within the interval");
    }
    check(limiter.pending() == 1000, "1000 pending");
    // 5 s after the last line: one line for them and this one.
    const RateLimiter::Line count = limiter.Admit(t0 + 2ms + 5s);
    check(count.log && count.count_line && count.count == 1001, "a count line of 1001");
    check(count.Suffix() == " (1001 times in 5.0 s)", "count suffix");
    check(limiter.pending() == 0 && limiter.total() == 1004, "counts reset, total kept");
    // The next interval starts at that line.
    check(!limiter.Admit(t0 + 2ms + 9s).log, "still counted 4 s later");
    const RateLimiter::Line one = limiter.Admit(t0 + 2ms + 12s);
    check(one.log && one.count == 2, "a count line of 2");
    check(one.Suffix() == " (2 times in 7.0 s)", "count suffix, 7 s");
    // A single event after a long quiet time.
    const RateLimiter::Line late = limiter.Admit(t0 + 2ms + 60s);
    check(late.log && late.count == 1 && late.Suffix() == " (1 time in 48.0 s)", "one time");
  }

  {
    // Default-constructed lines never log and add nothing.
    RateLimiter::Line none;
    check(!none.log && none.Suffix().empty(), "an empty line");
  }

  {
    // Threads: every event is either in a line or still pending, the burst is logged once.
    RateLimiter limiter(3, 1h);
    const RateLimiter::Clock::time_point t0 = RateLimiter::Clock::now();
    constexpr int kThreads = 8, kEach = 20000;
    std::atomic<uint64_t> logged_lines{0}, logged_events{0}, burst_ends{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&] {
        for (int i = 0; i < kEach; ++i) {
          const RateLimiter::Line line = limiter.Admit(t0);
          if (!line.log)
            continue;
          ++logged_lines;
          logged_events += line.count;
          burst_ends += line.last_of_burst;
        }
      });
    }
    for (std::thread& thread : threads)
      thread.join();
    check(logged_lines == 3 && burst_ends == 1, "threads: the burst only");
    check(limiter.total() == uint64_t(kThreads) * kEach, "threads: every event admitted");
    check(logged_events + limiter.pending() == limiter.total(), "threads: none lost");
    const RateLimiter::Line count = limiter.Admit(t0 + 1h);
    check(count.count == uint64_t(kThreads) * kEach - 3 + 1, "threads: one count for the rest");
  }

  {
    // A burst of 0 is taken as 1: the first event is written in full.
    RateLimiter limiter(0, 5s);
    const RateLimiter::Line first = limiter.Admit(RateLimiter::Clock::now());
    check(first.log && first.last_of_burst && !first.count_line, "burst 0 is 1");
  }

  {
    // The real clock: the burst, then nothing within the interval.
    RateLimiter limiter(1, 1h);
    check(limiter.Admit().log && !limiter.Admit().log, "the real clock");
  }

  if (failures) {
    std::printf("%u rate limit checks failed\n", failures);
    return 1;
  }
  std::printf("Log rate limit: burst, counts, intervals and threads pass\n");
  return 0;
}
