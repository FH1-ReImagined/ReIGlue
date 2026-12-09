#pragma once
#include <algorithm>
#include <cstddef>

namespace rex::graphics {
// 1290: which completion counts of a startup warm-up get a "SHADER_WARMUP: ... progress" line.
// About 32 lines a warm-up, every 16 completions at most (as the Vulkan replay, 0422), and one at
// the total. Several threads report completions: the caller holds one lock around Add and the
// line it logs, so the lines it logs rise and none is logged twice.
class ShaderWarmupProgressCounter {
 public:
  static size_t StepFor(size_t total) { return std::max<size_t>(16, total / 32); }

  void Reset(size_t total) {
    total_ = total;
    done_ = 0;
    step_ = StepFor(total);
  }

  // Adds completions, capped at the total. Returns the count to log, or 0 for no line.
  size_t Add(size_t count) {
    if (!count || done_ >= total_) {
      return 0;
    }
    const size_t before = done_;
    done_ = count >= total_ - done_ ? total_ : done_ + count;
    return done_ == total_ || done_ / step_ != before / step_ ? done_ : 0;
  }

  size_t done() const { return done_; }
  size_t total() const { return total_; }

 private:
  size_t total_ = 0;
  size_t done_ = 0;
  size_t step_ = 16;
};
}  // namespace rex::graphics
