// Host paths past Windows' MAX_PATH (1810, FH1 #1283): the text of the extended-length form, then
// files whose full paths go from under to far past 260 characters through the host file layer and
// the virtual file system. Only Windows has the limit; the rest of the test must hold everywhere.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <spdlog/sinks/base_sink.h>

#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/logging.h>
#include <rex/memory/mapped_memory.h>

#define CHECK(x)                                                                 \
  do {                                                                           \
    if (!(x)) {                                                                  \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

namespace fs = std::filesystem;
namespace rfs = rex::filesystem;
using rex::X_STATUS;

namespace {

constexpr std::string_view kPayload = "rally heats";

void CheckText(std::u16string_view path, std::u16string_view expected) {
  const auto result = rfs::ExtendedLengthPath(path);
  if (result != expected) {
    std::fprintf(stderr, "'%s' became '%s', not '%s'\n",
                 rex::path_to_utf8(rex::to_path(path)).c_str(),
                 rex::path_to_utf8(rex::to_path(result)).c_str(),
                 rex::path_to_utf8(rex::to_path(expected)).c_str());
    std::exit(1);
  }
}

void CheckSame(std::u16string_view path) {
  CheckText(path, path);
}

void TestText() {
  // Drive paths.
  CheckText(u"C:\\dir\\file.xml", u"\\\\?\\C:\\dir\\file.xml");
  CheckText(u"d:\\", u"\\\\?\\d:\\");
  CheckText(u"C:\\dir\\", u"\\\\?\\C:\\dir");
  CheckText(u"C:\\dir\\*", u"\\\\?\\C:\\dir\\*");
  // Network paths.
  CheckText(u"\\\\server\\share\\dir\\file", u"\\\\?\\UNC\\server\\share\\dir\\file");
  CheckText(u"\\\\server\\share", u"\\\\?\\UNC\\server\\share\\");
  CheckText(u"//server/share/dir", u"\\\\?\\UNC\\server\\share\\dir");
  // Forward and repeated separators.
  CheckText(u"C:/dir/sub\\file", u"\\\\?\\C:\\dir\\sub\\file");
  CheckText(u"C:\\dir\\\\sub//file", u"\\\\?\\C:\\dir\\sub\\file");
  // Dots.
  CheckText(u"C:\\a\\.\\b\\..\\c", u"\\\\?\\C:\\a\\c");
  CheckText(u"C:\\a\\..\\..\\..\\b", u"\\\\?\\C:\\b");
  CheckText(u"C:\\a\\..", u"\\\\?\\C:\\");
  CheckText(u"\\\\server\\share\\..\\..\\b", u"\\\\?\\UNC\\server\\share\\b");
  CheckText(u"C:\\a.b\\..c\\d..e", u"\\\\?\\C:\\a.b\\..c\\d..e");
  // The ends of names that Windows drops itself for a plain path.
  CheckText(u"C:\\dir.\\file. .", u"\\\\?\\C:\\dir\\file");
  CheckText(u"C:\\...", u"\\\\?\\C:\\");
  // Already extended, devices, relative, drive-relative, empty: as they are.
  CheckSame(u"\\\\?\\C:\\dir\\..\\file");
  CheckSame(u"\\\\?\\UNC\\server\\share\\file");
  CheckSame(u"\\??\\C:\\dir");
  CheckSame(u"\\\\.\\PhysicalDrive0");
  CheckSame(u"NUL");
  CheckSame(u"CON");
  CheckSame(u"dir\\file");
  CheckSame(u"..\\file");
  CheckSame(u"\\dir\\file");
  CheckSame(u"C:file");
  CheckSame(u"C:");
  CheckSame(u"\\\\server");
  CheckSame(u"\\\\");
  CheckSame(u"/home/user/file");
  CheckSame(u"");
  // 300 characters.
  const std::u16string tail = std::u16string(148, u'a') + u"\\" + std::u16string(148, u'b');
  CheckText(u"C:\\" + tail, u"\\\\?\\C:\\" + tail);
  // A name with a character outside ASCII.
  CheckText(u"C:\\Jos\u00e9\\\u8eca", u"\\\\?\\C:\\Jos\u00e9\\\u8eca");
}

void TestHostForms() {
  // Short paths go to Windows exactly as they are, and every path does elsewhere.
  const fs::path short_path = rex::to_path(u"C:/dir/../file. ");
  CHECK(rfs::HostApiPath(short_path).native() == short_path.native());
  const fs::path long_path = rex::to_path(u"C:/" + std::u16string(300, u'a'));
#if defined(_WIN32)
  CHECK(rfs::HostApiPath(long_path).native() == L"\\\\?\\C:\\" + std::wstring(300, L'a'));
  CHECK(rfs::HostTreePath(short_path).native() == L"\\\\?\\C:\\file");
#else
  CHECK(rfs::HostApiPath(long_path).native() == long_path.native());
  CHECK(rfs::HostTreePath(short_path).native() == short_path.native());
#endif
}

class LinesSink : public spdlog::sinks::base_sink<std::mutex> {
 public:
  std::vector<std::string> lines;

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    lines.emplace_back(msg.payload.data(), msg.payload.size());
  }
  void flush_() override {}
};

std::string ReadMapped(const fs::path& path) {
  auto map = rex::memory::MappedMemory::Open(path, rex::memory::MappedMemory::Mode::kRead);
  CHECK(map);
  return std::string(reinterpret_cast<const char*>(map->data()), kPayload.size());
}

std::string ReadHandle(const fs::path& path) {
  auto handle = rfs::FileHandle::OpenExisting(path, rfs::FileAccess::kGenericRead);
  CHECK(handle);
  CHECK(handle->path() == path);
  std::string text(kPayload.size(), '\0');
  size_t read = 0;
  CHECK(handle->Read(0, text.data(), text.size(), &read));
  text.resize(read);
  return text;
}

void Write(const fs::path& path) {
  FILE* file = rfs::OpenFile(path, "wb");
  CHECK(file);
  CHECK(std::fwrite(kPayload.data(), 1, kPayload.size(), file) == kPayload.size());
  std::fclose(file);
}

rex::X_STATUS GuestOpen(rfs::VirtualFileSystem& vfs, const std::string& path,
                        rfs::FileDisposition disposition, uint32_t access, rfs::File** file) {
  rfs::FileAction action;
  return vfs.OpenFile(nullptr, path, disposition, access, false, true, file, &action);
}

void TestFiles(const fs::path& root) {
  std::error_code ec;
  // A folder whose own path is 200 characters, as in the report: the files in it cross the limit.
  const size_t root_length = root.native().size();
  CHECK(root_length < 180);
  const std::string folder_name(200 - root_length - 1, 'd');
  const fs::path folder = root / folder_name;
  CHECK(rfs::CreateDirectories(folder, ec) && !ec);
  CHECK(!rfs::CreateDirectories(folder, ec) && !ec);
  CHECK(folder.native().size() == 200);

  std::vector<std::string> names;
  for (const size_t length : {239, 240, 241, 247, 248, 258, 259, 260, 261, 278, 330}) {
    names.emplace_back(length - 201, 'f');
    const fs::path path = folder / names.back();
    CHECK(path.native().size() == length);
    Write(path);
    CHECK(ReadHandle(path) == kPayload);
    CHECK(ReadMapped(path) == kPayload);
    rfs::FileInfo info;
    CHECK(rfs::GetInfo(path, &info));
    CHECK(info.type == rfs::FileInfo::Type::kFile && info.total_size == kPayload.size());
    CHECK(info.path == folder && info.name == fs::path(names.back()));
#if defined(_WIN32)
    // The limit is real in this process: the plain path works up to 259 characters only.
    HANDLE plain = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    const DWORD error = GetLastError();
    if (length < 260) {
      CHECK(plain != INVALID_HANDLE_VALUE);
      CloseHandle(plain);
    } else {
      CHECK(plain == INVALID_HANDLE_VALUE && error == ERROR_PATH_NOT_FOUND);
    }
#endif
  }
  CHECK(rfs::ListFiles(folder).size() == names.size());

  // Folders past the limit, listed.
  const fs::path deep = folder / std::string(100, 'e') / std::string(100, 'g');
  CHECK(rfs::CreateDirectories(deep, ec) && !ec);
  CHECK(!rfs::CreateDirectories(deep, ec) && !ec);
  Write(deep / "zone.xml");
  const auto listed = rfs::ListFiles(deep);
  CHECK(listed.size() == 1 && listed[0].name == "zone.xml" && listed[0].path == deep);
  CHECK(rfs::CreateParentFolder(folder / std::string(100, 'p') / "file"));
  CHECK(rfs::ListFiles(folder).size() == names.size() + 2);

  // What the game does: the folder mounted as a device, opened through the virtual file system.
  auto lines = std::make_shared<LinesSink>();
  rex::AddSink(lines);
  rfs::VirtualFileSystem vfs;
  auto device = std::make_unique<rfs::HostPathDevice>("\\Dlc", root, false, true);
  CHECK(device->Initialize());
  CHECK(vfs.RegisterDevice(std::move(device)));
  CHECK(vfs.RegisterSymbolicLink("dlc:", "\\Dlc"));
  const std::string guest_folder = "dlc:\\" + folder_name + "\\";
  rfs::File* file = nullptr;
  for (const auto& name : names) {
    CHECK(GuestOpen(vfs, guest_folder + name, rfs::FileDisposition::kOpen,
                    rfs::FileAccess::kGenericRead, &file) == X_STATUS_SUCCESS);
    std::string text(kPayload.size(), '\0');
    size_t read = 0;
    CHECK(file->ReadSync(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size()), 0,
                         &read) == X_STATUS_SUCCESS);
    CHECK(text == kPayload);
    file->Destroy();
  }

  // Create, truncate, rename and delete.
  const std::string made(120, 'm');
  CHECK(GuestOpen(vfs, guest_folder + made, rfs::FileDisposition::kCreate,
                  rfs::FileAccess::kGenericWrite, &file) == X_STATUS_SUCCESS);
  size_t written = 0;
  CHECK(
      file->WriteSync(std::span(reinterpret_cast<const uint8_t*>(kPayload.data()), kPayload.size()),
                      0, &written) == X_STATUS_SUCCESS);
  file->Destroy();
  CHECK(ReadHandle(folder / made) == kPayload);
  CHECK(GuestOpen(vfs, guest_folder + made, rfs::FileDisposition::kOverwrite,
                  rfs::FileAccess::kGenericWrite, &file) == X_STATUS_SUCCESS);
  file->Destroy();
  rfs::FileInfo info;
  CHECK(rfs::GetInfo(folder / made, &info) && info.total_size == 0);
  auto* entry = vfs.ResolvePath(guest_folder + made);
  CHECK(entry);
  const std::string renamed(121, 'n');
  CHECK(entry->Rename(fs::path("dlc:") / folder_name / renamed) == X_STATUS_SUCCESS);
  CHECK(!rfs::GetInfo(folder / made, &info) && rfs::GetInfo(folder / renamed, &info));
  CHECK(entry->Delete());
  CHECK(!rfs::GetInfo(folder / renamed, &info));

  // Nothing above failed to open; a probe for a file that never existed is not reported either.
  CHECK(GuestOpen(vfs, guest_folder + "never", rfs::FileDisposition::kOpen,
                  rfs::FileAccess::kGenericRead, &file) == X_STATUS_NO_SUCH_FILE);
  const auto reported = [&] {
    size_t count = 0;
    for (const auto& line : lines->lines) {
      count += line.starts_with("Cannot open host file");
    }
    return count;
  };
  CHECK(reported() == 0);
  // A file in the tree that cannot be opened is, once, with the system's error.
  CHECK(fs::remove(rfs::HostApiPath(folder / names.back()), ec));
  CHECK(GuestOpen(vfs, guest_folder + names.back(), rfs::FileDisposition::kOpen,
                  rfs::FileAccess::kGenericRead, &file) == X_STATUS_NO_SUCH_FILE);
  CHECK(reported() == 1);
  CHECK(lines->lines.back().find(names.back()) != std::string::npos);
  CHECK(lines->lines.back().find("(330 characters): system error 2") != std::string::npos);
  CHECK(lines->lines.back().find("\\\\?\\") == std::string::npos);
#if defined(_WIN32)
  // One that another program holds: Windows' sharing violation (32), reported once for two tries.
  HANDLE held = CreateFileW(rfs::HostApiPath(folder / names[0]).c_str(), GENERIC_READ, 0, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(held != INVALID_HANDLE_VALUE);
  for (int i = 0; i < 2; ++i) {
    {
      rfs::File* f = nullptr;
      const auto st = GuestOpen(vfs, guest_folder + names[0], rfs::FileDisposition::kOpen,
                                rfs::FileAccess::kGenericRead, &f);
      std::error_code e1, e2;
      const bool ex = fs::exists(folder / names[0], e1);
      HANDLE h = CreateFileW((folder / names[0]).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, 0, nullptr);
      std::fprintf(stderr, "status %08X exists %d ec %d reopen %p err %lu held %p\n", unsigned(st),
                   int(ex), e1.value(), h, GetLastError(), held);
      for (DWORD acc : {DWORD(GENERIC_READ), DWORD(GENERIC_READ | FILE_READ_DATA), DWORD(FILE_READ_DATA)})
        for (DWORD share : {1, 3, 7})
          for (DWORD flags : {DWORD(0), DWORD(FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS)}) {
            SetLastError(0);
            HANDLE q = CreateFileW((folder / names[0]).c_str(), acc, share, nullptr, OPEN_EXISTING,
                                   flags, nullptr);
            std::fprintf(stderr, "Q acc %08lX share %lu flags %08lX -> %p err %lu\n", acc, share, flags,
                         q, GetLastError());
            if (q != INVALID_HANDLE_VALUE) CloseHandle(q);
          }
      auto direct = rfs::FileHandle::OpenExisting(folder / names[0], rfs::FileAccess::kGenericRead);
      std::fprintf(stderr, "Q direct %p f %p\n", (void*)direct.get(), (void*)f);
      for (auto& l : lines->lines) std::fprintf(stderr, "LOG %s\n", l.c_str());
    }
    CHECK(GuestOpen(vfs, guest_folder + names[0], rfs::FileDisposition::kOpen,
                    rfs::FileAccess::kGenericRead, &file) == X_STATUS_NO_SUCH_FILE);
  }
  CloseHandle(held);
  CHECK(reported() == 2);
  CHECK(lines->lines.back().find(": system error 32") != std::string::npos);
#endif
  rex::RemoveSink(lines);

  // Deleting a folder with a short path takes the long ones below it along.
  auto* folder_entry = vfs.ResolvePath("dlc:\\" + folder_name);
  CHECK(folder_entry && folder_entry->Delete());
  CHECK(!rfs::GetInfo(folder, &info));
  CHECK(rfs::ListFiles(root).empty());
}

}  // namespace

int main() {
  TestText();
  TestHostForms();

  rex::InitLogging();
  std::error_code ec;
  const fs::path root = fs::canonical(fs::temp_directory_path()) / "rex_long_paths_test";
  fs::remove_all(rfs::HostTreePath(root), ec);
  CHECK(fs::create_directories(root));
  TestFiles(root);
  fs::remove_all(rfs::HostTreePath(root), ec);
  std::puts("long paths: all checks passed");
  return 0;
}
