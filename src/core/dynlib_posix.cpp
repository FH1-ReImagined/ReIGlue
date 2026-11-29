#include <rex/platform.h>
#include <rex/platform/dynlib.h>
#include <rex/platform/dynlib_error.h>

static_assert(REX_PLATFORM_LINUX || REX_PLATFORM_MAC, "This file is POSIX-only");

#include <dlfcn.h>

namespace rex::platform {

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

bool DynamicLibrary::Load(const std::filesystem::path& path, SymbolResolution mode,
                          std::string* error) {
  Close();
  int flags = (mode == SymbolResolution::kImmediate) ? RTLD_NOW : RTLD_LAZY;
  handle_ = dlopen(path.c_str(), flags);
  if (handle_)
    return true;
  // dlerror() names the file and the reason (a missing dependency, an undefined symbol with
  // RTLD_NOW, a wrong architecture); read at once, before another dl call replaces it, and only
  // when asked, since reading it also clears it.
  if (error)
    *error = DescribeDlopenError(dlerror());
  return false;
}

bool DynamicLibrary::LoadIfLoaded(const std::filesystem::path& path) {
  Close();
  handle_ = dlopen(path.c_str(), RTLD_LAZY | RTLD_NOLOAD);
  return handle_ != nullptr;
}

void DynamicLibrary::Close() {
  if (handle_) {
    dlclose(handle_);
    handle_ = nullptr;
  }
}

void* DynamicLibrary::GetRawSymbol(const char* name) const {
  if (!handle_)
    return nullptr;
  return dlsym(handle_, name);
}

}  // namespace rex::platform
