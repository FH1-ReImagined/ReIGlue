// FH1 (#983): the host memory line of a Vulkan allocation failure report.
#include <rex/graphics/vulkan/fh1_host_memory.h>

#include <cstdio>
#include <string>

int main() {
  using namespace rex::graphics::vulkan::fh1_host_memory;
  unsigned failures = 0;
  auto check = [&](bool result, const char* what) {
    if (!result) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  };

  // A real /proc/meminfo layout (kB), the fields in their usual order with others around them.
  const char* meminfo =
      "MemTotal:        7274496 kB\n"
      "MemFree:          201216 kB\n"
      "MemAvailable:     831488 kB\n"
      "Buffers:           10240 kB\n"
      "SwapTotal:       4194304 kB\n"
      "CommitLimit:    10485760 kB\n"
      "Committed_AS:   10113024 kB\n"
      "VmallocTotal:   34359738367 kB\n";
  const Status s = ParseMeminfo(meminfo);
  check(s.known && s.commit_known, "all four fields");
  check(s.physical_total == 7274496ull * 1024, "MemTotal");
  check(s.physical_available == 831488ull * 1024, "MemAvailable");
  check(s.commit_limit == 10485760ull * 1024, "CommitLimit");
  check(s.commit_charge == 10113024ull * 1024, "Committed_AS");
  check(Describe(s) == "host RAM 812 of 7104 MB available, commit 9876 of 10240 MB", "the line");
  Status relaxed = s;
  relaxed.commit_enforced = false;
  check(Describe(relaxed) ==
            "host RAM 812 of 7104 MB available, commit 9876 of 10240 MB (limit not enforced)",
        "the line without strict overcommit");

  // No trailing newline, no commit fields (an old kernel or a container): RAM only.
  const Status ram = ParseMeminfo("MemAvailable: 1048576 kB\nMemTotal: 2097152 kB");
  check(ram.known && !ram.commit_known, "RAM without commit");
  check(Describe(ram) == "host RAM 1024 of 2048 MB available", "the RAM line");

  // Missing or malformed: unknown, not zeros.
  check(!ParseMeminfo("").known, "empty");
  check(!ParseMeminfo("MemTotal: 2097152 kB\n").known, "MemAvailable missing");
  check(!ParseMeminfo("MemTotal: kB\nMemAvailable: 1 kB\n").known, "no digits");
  check(!ParseMeminfo("MemTotalX: 1 kB\nMemAvailable: 1 kB\n").known, "a longer key");
  check(!ParseMeminfo("CommitLimit: 1 kB\n").commit_known, "half the commit pair");
  check(Describe(Status{}) == "host memory unknown", "unknown");

  // Windows' numbers go through the same text (GlobalMemoryStatusEx fills the struct).
  Status windows;
  windows.known = windows.commit_known = true;
  windows.physical_total = 8ull << 30;
  windows.physical_available = 300ull << 20;
  windows.commit_charge = 15ull << 30;
  windows.commit_limit = 16ull << 30;
  check(Describe(windows) == "host RAM 300 of 8192 MB available, commit 15360 of 16384 MB",
        "Windows numbers");

#if defined(__linux__)
  // This machine's own numbers, read the way the report reads them.
  const Status here = Query();
  check(here.known && here.physical_available <= here.physical_total && here.physical_total > 0,
        "Query on Linux");
  std::printf("This host: %s\n", Describe(here).c_str());
#endif

  if (failures) {
    std::printf("%u host memory checks failed\n", failures);
    return 1;
  }
  std::printf("Host memory: /proc/meminfo parsing and the report line pass\n");
  return 0;
}
