// FH1 (#983): the host's memory for a Vulkan allocation failure report (fh1_host_memory.h).

#include <rex/graphics/vulkan/fh1_host_memory.h>

#include <rex/platform.h>

#if REX_PLATFORM_WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// After windows.h. PSAPI_VERSION 2: GetPerformanceInfo is kernel32's K32GetPerformanceInfo.
#include <psapi.h>
#elif REX_PLATFORM_LINUX
#include <fstream>
#include <iterator>
#endif

namespace rex::graphics::vulkan::fh1_host_memory {

Status Query() {
  Status s;
#if REX_PLATFORM_WIN32
  MEMORYSTATUSEX status = {};
  status.dwLength = sizeof(status);
  if (!GlobalMemoryStatusEx(&status))
    return s;
  s.known = true;
  s.physical_total = status.ullTotalPhys;
  s.physical_available = status.ullAvailPhys;
  // The system's commit charge and limit. GlobalMemoryStatusEx's page file numbers are this
  // process's view (a job object's limit can make them smaller), so they are only the fallback.
  PERFORMANCE_INFORMATION performance = {};
  performance.cb = sizeof(performance);
  if (GetPerformanceInfo(&performance, sizeof(performance))) {
    s.commit_known = true;
    s.commit_charge = uint64_t(performance.CommitTotal) * performance.PageSize;
    s.commit_limit = uint64_t(performance.CommitLimit) * performance.PageSize;
  } else if (status.ullTotalPageFile >= status.ullAvailPageFile) {
    s.commit_known = true;
    s.commit_limit = status.ullTotalPageFile;
    s.commit_charge = status.ullTotalPageFile - status.ullAvailPageFile;
  }
#elif REX_PLATFORM_LINUX
  std::ifstream file("/proc/meminfo");
  if (!file)
    return s;
  const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  s = ParseMeminfo(text);
  // 2: strict accounting, CommitLimit is a real limit; 0 (the default) and 1: it is not.
  std::ifstream overcommit("/proc/sys/vm/overcommit_memory");
  int mode = -1;
  s.commit_enforced = overcommit >> mode && mode == 2;
#endif
  return s;
}

}  // namespace rex::graphics::vulkan::fh1_host_memory
