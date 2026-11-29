/**
 * @file        rex/logging/rate_limit.h
 * @brief       A log line that can repeat thousands of times: the first few, then a count
 *
 * FH1 (#983): with the GPU out of memory, two allocation failures were logged on nearly every
 * draw (4,946 and 1,417 lines in ten seconds) and pushed everything else out of the player's
 * log tail. RateLimiter lets the first `burst` events through in full; after that it counts
 * them and lets one through every `interval` with the number of events it stands for.
 *
 * A count is written by the next event once the interval has passed: when the events stop,
 * the ones counted since the last line are not written. Header only and thread safe (a mutex:
 * it is meant for failure paths, not hot ones).
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

namespace rex::log {

class RateLimiter {
 public:
  using Clock = std::chrono::steady_clock;

  // burst: at least 1 (0 is taken as 1), so the first event is always written in full.
  RateLimiter(uint32_t burst, Clock::duration interval)
      : burst_(burst ? burst : 1), interval_(interval) {}
  RateLimiter(const RateLimiter&) = delete;
  RateLimiter& operator=(const RateLimiter&) = delete;

  struct Line {
    bool log = false;  // write the line now
    // The events this line stands for: 1 in the burst, else this one and those left out since
    // the line before.
    uint64_t count = 0;
    bool count_line = false;  // written for the events counted since the line before
    double seconds = 0;       // a count line: the time since the line before
    bool last_of_burst = false;
    double interval_seconds = 0;

    // What to append to the line: " (later ones are counted every 5 s)" on the last line of
    // the burst, " (412 times in 5.0 s)" on a count line, else nothing.
    std::string Suffix() const {
      char text[96];
      if (last_of_burst) {
        std::snprintf(text, sizeof(text), " (later ones are counted every %.0f s)",
                      interval_seconds);
        return text;
      }
      if (count_line) {
        std::snprintf(text, sizeof(text), " (%llu time%s in %.1f s)",
                      static_cast<unsigned long long>(count), count == 1 ? "" : "s", seconds);
        return text;
      }
      return {};
    }
  };

  Line Admit() { return Admit(Clock::now()); }

  Line Admit(Clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++total_;
    Line line;
    line.interval_seconds = std::chrono::duration<double>(interval_).count();
    if (burst_logged_ < burst_) {
      ++burst_logged_;
      last_line_ = now;
      line.log = true;
      line.count = 1;
      line.last_of_burst = burst_logged_ == burst_;
      return line;
    }
    ++pending_;
    if (now - last_line_ < interval_)
      return line;
    line.log = true;
    line.count_line = true;
    line.count = pending_;
    line.seconds = std::chrono::duration<double>(now - last_line_).count();
    pending_ = 0;
    last_line_ = now;
    return line;
  }

  // Every event admitted, and those counted but not yet written.
  uint64_t total() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_;
  }
  uint64_t pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_;
  }

 private:
  const uint32_t burst_;
  const Clock::duration interval_;
  mutable std::mutex mutex_;
  uint32_t burst_logged_ = 0;
  uint64_t pending_ = 0;
  uint64_t total_ = 0;
  Clock::time_point last_line_{};
};

}  // namespace rex::log
