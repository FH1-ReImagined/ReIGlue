#include <rex/platform.h>
#include <rex/platform/dynlib.h>
#include <rex/platform/dynlib_error.h>

static_assert(REX_PLATFORM_WIN32, "This file is Windows-only");

#include "platform_win.h"

namespace rex::platform {

namespace {

std::string ToUtf8(const wchar_t* wide, int length) {
  std::string text;
  if (length <= 0)
    return text;
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, length, nullptr, 0, nullptr, nullptr);
  if (bytes > 0) {
    text.resize(size_t(bytes));
    WideCharToMultiByte(CP_UTF8, 0, wide, length, text.data(), bytes, nullptr, nullptr);
  }
  return text;
}

// FormatMessage's text for a Win32 error as UTF-8: in English when the system has it (the log
// is read by people triaging reports), else in the user's language; empty when there is none.
std::string SystemErrorText(DWORD code) {
  constexpr DWORD kFlags =
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
  for (DWORD language : {DWORD(MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US)), DWORD(0)}) {
    // With FORMAT_MESSAGE_ALLOCATE_BUFFER, lpBuffer receives a LocalAlloc'd buffer.
    LPWSTR buffer = nullptr;
    const DWORD length = FormatMessageW(kFlags, nullptr, code, language,
                                        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string text = length && buffer ? ToUtf8(buffer, int(length)) : std::string();
    if (buffer)
      LocalFree(buffer);
    if (!text.empty())
      return text;
  }
  return {};
}

}  // namespace

DynamicLibrary::~DynamicLibrary() {
  Close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept : handle_(other.handle_) {
  other.handle_ = nullptr;
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
  if (this != &other) {
    Close();
    handle_ = other.handle_;
    other.handle_ = nullptr;
  }
  return *this;
}

bool DynamicLibrary::Load(const std::filesystem::path& path, SymbolResolution mode) {
  return Load(path, mode, nullptr);
}

bool DynamicLibrary::Load(const std::filesystem::path& path, SymbolResolution /*mode*/,
                          std::string* error) {
  // Windows resolves all imports at load time; mode is informational only.
  Close();
  handle_ = static_cast<void*>(LoadLibraryW(path.c_str()));
  if (handle_)
    return true;
  // Read before anything else can overwrite the thread's last error.
  const DWORD code = GetLastError();
  if (error) {
    const std::wstring file = path.filename().wstring();
    *error = DescribeWindowsLoadError(uint32_t(code), SystemErrorText(code),
                                      ToUtf8(file.c_str(), int(file.size())));
    // FormatMessage and LocalFree may set their own: the caller still finds LoadLibrary's.
    SetLastError(code);
  }
  return false;
}

bool DynamicLibrary::LoadIfLoaded(const std::filesystem::path& path) {
  Close();
  HMODULE module = nullptr;
  // Keep the reference-count increment: Close pairs it with FreeLibrary.
  if (!GetModuleHandleExW(0, path.c_str(), &module)) {
    return false;
  }
  handle_ = static_cast<void*>(module);
  return true;
}

void DynamicLibrary::Close() {
  if (handle_) {
    FreeLibrary(static_cast<HMODULE>(handle_));
    handle_ = nullptr;
  }
}

void* DynamicLibrary::GetRawSymbol(const char* name) const {
  if (!handle_)
    return nullptr;
  return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
}

}  // namespace rex::platform
