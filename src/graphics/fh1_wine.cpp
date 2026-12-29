// FH1 (1560, #1131): see fh1_wine.h.
#include "fh1_wine.h"

#include <rex/platform.h>

#if REX_PLATFORM_WIN32
#include <windows.h>
#endif

namespace rex::graphics {

bool Fh1RunningUnderWine() {
#if REX_PLATFORM_WIN32
  static const bool wine = [] {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
  }();
  return wine;
#else
  return false;
#endif
}

}  // namespace rex::graphics
