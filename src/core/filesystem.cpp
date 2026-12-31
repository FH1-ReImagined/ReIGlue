/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>

#include <rex/filesystem.h>

namespace rex {
namespace filesystem {

namespace {

constexpr bool IsSeparator(char16_t c) {
  return c == u'\\' || c == u'/';
}

// What Windows' own normalization drops from a name: a single dot at the end of any name, and all
// dots and spaces at the end of the last one. One known difference: Windows is documented to keep
// the spaces of a last name that a separator follows ("C:\dir \"), and here they go as well. No
// path the SDK makes ends that way.
std::u16string_view TrimName(std::u16string_view name, bool last) {
  if (last) {
    const size_t end = name.find_last_not_of(u". ");
    return name.substr(0, end == std::u16string_view::npos ? 0 : end + 1);
  }
  if (name.size() > 1 && name.back() == u'.' && name[name.size() - 2] != u'.') {
    name.remove_suffix(1);
  }
  return name;
}

}  // namespace

std::u16string ExtendedLengthPath(std::u16string_view path) {
  const auto is_separator = [&](size_t i) { return i < path.size() && IsSeparator(path[i]); };
  // The names from `from` on; ".." stops at `root`, the number of names that are the root.
  const auto split = [&](size_t from, size_t root) {
    std::vector<std::u16string_view> names;
    while (from < path.size()) {
      size_t end = from;
      while (end < path.size() && !IsSeparator(path[end])) {
        ++end;
      }
      const auto name = path.substr(from, end - from);
      if (name == u"..") {
        if (names.size() > root) {
          names.pop_back();
        }
      } else if (!name.empty() && name != u".") {
        names.push_back(name);
      }
      from = end + 1;
    }
    return names;
  };

  std::u16string result;
  std::vector<std::u16string_view> names;
  size_t root = 0;
  if (is_separator(0) && is_separator(1)) {
    // \\?\ and \\.\ name a device or are extended already.
    if (path.size() < 3 || IsSeparator(path[2]) ||
        ((path[2] == u'?' || path[2] == u'.') && (path.size() == 3 || is_separator(3)))) {
      return std::u16string(path);
    }
    root = 2;  // server and share
    names = split(2, root);
    if (names.size() < root) {
      return std::u16string(path);
    }
    result = u"\\\\?\\UNC";
  } else if (path.size() >= 3 && path[1] == u':' && is_separator(2) &&
             ((path[0] >= u'A' && path[0] <= u'Z') || (path[0] >= u'a' && path[0] <= u'z'))) {
    names = split(3, root);
    result = u"\\\\?\\";
    result += path.substr(0, 2);
  } else {
    return std::u16string(path);
  }

  result.reserve(result.size() + path.size() + 1);
  size_t below_root = 0;
  for (size_t i = 0; i < names.size(); ++i) {
    const auto name = i < root ? names[i] : TrimName(names[i], i + 1 == names.size());
    if (!name.empty()) {
      result += u'\\';
      result += name;
      below_root += i >= root;
    }
  }
  if (below_root == 0) {
    result += u'\\';  // the root folder itself
  }
  return result;
}

#if REX_PLATFORM_WIN32
std::filesystem::path HostApiPath(const std::filesystem::path& path) {
  // MAX_PATH is 260 with the terminator, and a folder must leave room for an 8.3 name (248).
  constexpr size_t kPlainPathMax = 240;
  return path.native().size() <= kPlainPathMax ? path : HostTreePath(path);
}

std::filesystem::path HostTreePath(const std::filesystem::path& path) {
  return ExtendedLengthPath(path.u16string());
}
#else
std::filesystem::path HostApiPath(const std::filesystem::path& path) {
  return path;
}

std::filesystem::path HostTreePath(const std::filesystem::path& path) {
  return path;
}
#endif

bool CreateDirectories(const std::filesystem::path& path, std::error_code& ec) {
  ec.clear();
  const auto host_path = HostApiPath(path);
  if (host_path == path) {
    return std::filesystem::create_directories(path, ec);
  }
  // One folder at a time: create_directories would start at the \\?\ prefix.
  if (std::filesystem::is_directory(host_path, ec)) {
    ec.clear();
    return false;
  }
  ec.clear();
  const auto parent_path = path.parent_path();
  if (!parent_path.empty() && parent_path != path) {
    CreateDirectories(parent_path, ec);
    if (ec) {
      return false;
    }
  }
  return std::filesystem::create_directory(host_path, ec);
}

bool CreateParentFolder(const std::filesystem::path& path) {
  if (path.has_parent_path()) {
    auto parent_path = path.parent_path();
    if (!std::filesystem::exists(HostApiPath(parent_path))) {
      std::error_code ec;
      const bool created = CreateDirectories(parent_path, ec);
      if (ec) {
        throw std::filesystem::filesystem_error("CreateParentFolder", parent_path, ec);
      }
      return created;
    }
  }
  return true;
}

}  // namespace filesystem
}  // namespace rex
