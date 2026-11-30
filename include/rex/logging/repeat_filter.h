/**
 * @file        rex/logging/repeat_filter.h
 * @brief       Drops a log line identical to the one written just before it
 *
 * FH1 (#980): a game that loads its GPU plugin in OnPreSetup and lets ReXApp try again logged
 * every failure twice. ShouldLog is true for a line that differs from the previous one it was
 * given (the first ever included); Reset forgets the previous line, so the same failure after
 * a success is written again. Header only and thread safe (a mutex: for failure paths).
 */
#pragma once

#include <mutex>
#include <string>
#include <string_view>

namespace rex::log {

class RepeatFilter {
 public:
  bool ShouldLog(std::string_view line) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (has_last_ && last_ == line)
      return false;
    last_.assign(line);
    has_last_ = true;
    return true;
  }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    last_.clear();
    has_last_ = false;
  }

 private:
  std::mutex mutex_;
  std::string last_;
  bool has_last_ = false;
};

}  // namespace rex::log
