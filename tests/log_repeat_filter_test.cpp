// FH1 (#980): RepeatFilter, an identical line right after the previous one is dropped.
#include <rex/logging/repeat_filter.h>

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
  using rex::log::RepeatFilter;
  unsigned failures = 0;
  auto check = [&](bool result, const char* what) {
    if (!result) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  };

  {
    RepeatFilter filter;
    check(filter.ShouldLog("A"), "the first line is written");
    check(!filter.ShouldLog("A"), "an identical repeat is dropped");
    check(!filter.ShouldLog("A"), "and again");
  }
  {
    RepeatFilter filter;
    check(filter.ShouldLog("A") && filter.ShouldLog("B") && filter.ShouldLog("A"),
          "A, B, A: a line that is not a repeat of the previous one is written");
  }
  {
    RepeatFilter filter;
    check(filter.ShouldLog("A"), "A");
    filter.Reset();
    check(filter.ShouldLog("A"), "after Reset the same line is written again");
    check(!filter.ShouldLog("A"), "and then dropped again");
  }
  {
    RepeatFilter filter;
    check(filter.ShouldLog(""), "an empty line counts as a line");
    check(!filter.ShouldLog(""), "and repeats");
  }
  {
    RepeatFilter filter;
    std::atomic<int> written{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
      threads.emplace_back([&] {
        for (int i = 0; i < 1000; ++i) {
          if (filter.ShouldLog("the same line"))
            ++written;
        }
      });
    }
    for (auto& thread : threads)
      thread.join();
    check(written == 1, "8 threads logging the same line: exactly one is written");
  }

  if (failures) {
    std::printf("%u repeat filter checks failed\n", failures);
    return 1;
  }
  std::printf("Log repeat filter: repeats, other lines, Reset and threads pass\n");
  return 0;
}
