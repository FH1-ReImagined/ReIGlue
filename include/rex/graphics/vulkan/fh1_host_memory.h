#pragma once
// FH1 (#983): the host's memory for a Vulkan allocation failure report. On an integrated GPU
// (and for a discrete one's system memory heap) a driver that refuses every memory type while
// the heap budgets it reports still have room may be short of host RAM or of commit (Windows:
// RAM plus page files): the report says how much of each was left.
//
// The parsing and the text are header only (tests/fh1_host_memory_test.cpp); Query is in
// src/graphics/vulkan/fh1_host_memory.cpp.
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace rex::graphics::vulkan::fh1_host_memory {

struct Status {
  bool known = false;
  uint64_t physical_total = 0;
  uint64_t physical_available = 0;
  // Windows: the system's commit charge and limit (RAM plus page files). Linux: Committed_AS and
  // CommitLimit, which the kernel only enforces with vm.overcommit_memory = 2 (with the default
  // 0, Committed_AS is often above CommitLimit and means nothing is short).
  bool commit_known = false;
  bool commit_enforced = true;
  uint64_t commit_charge = 0;
  uint64_t commit_limit = 0;
};

// /proc/meminfo: MemTotal, MemAvailable, Committed_AS and CommitLimit (in kB there). Known when
// MemTotal and MemAvailable are present; the commit numbers when both of theirs are.
inline Status ParseMeminfo(std::string_view text) {
  bool total = false, available = false, charge = false, limit = false;
  Status s;
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos)
      continue;
    const std::string_view key = line.substr(0, colon);
    uint64_t* field = nullptr;
    bool* seen = nullptr;
    if (key == "MemTotal") {
      field = &s.physical_total, seen = &total;
    } else if (key == "MemAvailable") {
      field = &s.physical_available, seen = &available;
    } else if (key == "Committed_AS") {
      field = &s.commit_charge, seen = &charge;
    } else if (key == "CommitLimit") {
      field = &s.commit_limit, seen = &limit;
    } else {
      continue;
    }
    size_t i = colon + 1;
    while (i < line.size() && line[i] == ' ')
      ++i;
    uint64_t kb = 0;
    size_t digits = 0;
    for (; i < line.size() && line[i] >= '0' && line[i] <= '9'; ++i, ++digits) {
      kb = kb * 10 + uint64_t(line[i] - '0');
    }
    if (!digits)
      continue;
    *field = kb * 1024;
    *seen = true;
  }
  s.known = total && available;
  s.commit_known = charge && limit;
  return s;
}

// "host RAM 812 of 7104 MB available, commit 9876 of 10240 MB" ("..., commit 9876 of 10240 MB
// (limit not enforced)" on Linux without strict overcommit), "host memory unknown".
inline std::string Describe(const Status& s) {
  if (!s.known)
    return "host memory unknown";
  auto mb = [](uint64_t bytes) { return static_cast<unsigned long long>(bytes >> 20); };
  char text[160];
  if (s.commit_known) {
    std::snprintf(text, sizeof(text),
                  "host RAM %llu of %llu MB available, commit %llu of %llu MB%s",
                  mb(s.physical_available), mb(s.physical_total), mb(s.commit_charge),
                  mb(s.commit_limit), s.commit_enforced ? "" : " (limit not enforced)");
  } else {
    std::snprintf(text, sizeof(text), "host RAM %llu of %llu MB available",
                  mb(s.physical_available), mb(s.physical_total));
  }
  return text;
}

// Now: GlobalMemoryStatusEx and GetPerformanceInfo on Windows, /proc/meminfo and
// /proc/sys/vm/overcommit_memory on Linux (and Android); unknown elsewhere.
Status Query();

}  // namespace rex::graphics::vulkan::fh1_host_memory
