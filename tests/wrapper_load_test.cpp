// A 3D texture's 2D wrapper whose load fails (ReIGlue 1840, src/graphics/fh1_wrapper_load.h), on
// the real TextureCache and SharedMemory (no GPU):
//  - the CPU writes the texture's memory while it is loaded: the load reports a failure although
//  its
//    copy is recorded, so the wrapper must be kept, and loaded again once when next requested;
//  - a load that fails before it recorded anything lets the wrapper go;
//  - a later load that fails early keeps it: the first one's commands name its image;
//  - the rule itself, and the test aid's values, counts and lines.
// Its own process: Memory maps 4.5GB.
#include "../src/graphics/fh1_wrapper_load.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <rex/graphics/pipeline/texture/cache.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/shared_memory.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/xmemory.h>

namespace {

int failures = 0;
const char* current_case = "";

#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      std::fprintf(stderr, "%s:%d: %s: check failed: %s\n", __FILE__, __LINE__, current_case, #x); \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)
#define REQUIRE(x)                                                                             \
  do {                                                                                         \
    if (!(x)) {                                                                                \
      std::fprintf(stderr, "%s:%d: %s: required: %s\n", __FILE__, __LINE__, current_case, #x); \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

using namespace rex::graphics;
using rex::memory::Memory;

namespace wl = rex::graphics::fh1_wrapper_load;

constexpr uint32_t kTexture = 0x0A000000;  // physical
constexpr uint32_t kGuestLength = 0x01000000;

Memory& TestMemory() {
  static Memory memory;
  static bool initialized = [] {
    rex::InitLogging();
    return memory.Initialize();
  }();
  REQUIRE(initialized);
  return memory;
}

// Uploads only mark their pages valid (and watched), as the backends do.
class TestSharedMemory final : public SharedMemory {
 public:
  explicit TestSharedMemory(Memory& memory) : SharedMemory(memory) { InitializeCommon(); }

 protected:
  bool UploadRanges(const std::vector<std::pair<uint32_t, uint32_t>>& page_ranges) override {
    for (const auto& [page, count] : page_ranges) {
      MakeRangeValid(page << page_size_log2(), count << page_size_log2(), false);
    }
    return true;
  }
};

class TestCache final : public TextureCache {
 public:
  TestCache(const RegisterFile& registers, SharedMemory& shared_memory)
      : TextureCache(registers, shared_memory, 1, 1) {
    BeginFrame();  // Texture packs looked up (none).
  }
  ~TestCache() {
    wrapper.reset();
    DestroyAllTextures(true);
  }

  // As the backends make a wrapper: one slice, no mips, 3D tiling, not in the usage list.
  void MakeWrapper() {
    TextureKey key;
    key.base_page = kTexture >> 12;
    key.dimension = xenos::DataDimension::k3D;
    key.width_minus_1 = 31;
    key.height_minus_1 = 31;
    key.tiled = 1;
    key.pitch = 1;
    key.format = xenos::TextureFormat::k_8_8_8_8;
    key.endianness = xenos::Endian::k8in32;
    key.is_valid = 1;
    wrapper = std::make_unique<TestTexture>(*this, key);
    wrapper->SetForceLoad3DTiling(true);
  }
  bool Load() { return LoadWrapperData(*wrapper); }
  bool ReloadDue() { return WrapperReloadDue(*wrapper); }

  bool write_during_load = false;
  bool fail_early = false;
  uint32_t copies = 0;

  class TestTexture final : public Texture {
   public:
    TestTexture(TextureCache& cache, const TextureKey& key) : Texture(cache, key, false) {}
  };
  std::unique_ptr<TestTexture> wrapper;

 protected:
  uint32_t GetHostFormatSwizzle(TextureKey) const override { return 0; }
  uint32_t GetMaxHostTextureWidthHeight(xenos::DataDimension) const override { return 8192; }
  uint32_t GetMaxHostTextureDepthOrArraySize(xenos::DataDimension) const override { return 2048; }
  std::unique_ptr<Texture> CreateTexture(TextureKey key) override {
    return std::make_unique<TestTexture>(*this, key);
  }
  bool LoadTextureDataFromResidentMemoryImpl(Texture&, bool, bool) override {
    if (fail_early)
      return false;
    ++copies;
    if (write_during_load)
      shared_memory().MemoryInvalidationCallback(kTexture, kGuestLength, true);
    return true;
  }
};

struct Fixture {
  RegisterFile registers;
  TestSharedMemory shared_memory{TestMemory()};
  TestCache cache{registers, shared_memory};
  explicit Fixture(const char* name) {
    current_case = name;
    cache.MakeWrapper();
  }
};

void Loaded() {
  Fixture f("loaded");
  CHECK(f.cache.Load());
  CHECK(f.cache.copies == 1);
  CHECK(!f.cache.wrapper->outdated_mask());
  CHECK(!f.cache.ReloadDue());
  // A later write does not ask for another load, as before 1840.
  f.shared_memory.MemoryInvalidationCallback(kTexture, kGuestLength, true);
  CHECK(!f.cache.ReloadDue());
}

void WrittenDuringLoad() {
  Fixture f("written during its load");
  f.cache.write_during_load = true;
  CHECK(f.cache.Load());  // Kept: the recorded copy names its image.
  CHECK(f.cache.copies == 1);
  CHECK(f.cache.wrapper->load_recorded());
  CHECK(f.cache.wrapper->outdated_mask() != 0);
  CHECK(f.cache.ReloadDue());
  // Not in VR's right eye pass, which loads nothing again; the request stays.
  f.shared_memory.Fh1SetKeepUploaded(true);
  CHECK(!f.cache.ReloadDue());
  f.shared_memory.Fh1SetKeepUploaded(false);
  CHECK(f.cache.ReloadDue());
  // The next load succeeds, and it is the last one.
  f.cache.write_during_load = false;
  CHECK(f.cache.Load());
  CHECK(f.cache.copies == 2);
  CHECK(!f.cache.wrapper->outdated_mask());
  CHECK(!f.cache.ReloadDue());
}

void FailedEarly() {
  Fixture f("failed before its copy");
  f.cache.fail_early = true;
  CHECK(!f.cache.Load());
  CHECK(!f.cache.wrapper->load_recorded());
  CHECK(!f.cache.ReloadDue());
}

void FailedEarlyAfterACopy() {
  Fixture f("failed before its copy, after an earlier one");
  f.cache.write_during_load = true;
  CHECK(f.cache.Load());
  f.cache.write_during_load = false;
  f.cache.fail_early = true;
  CHECK(f.cache.Load());
  CHECK(f.cache.ReloadDue());
  f.cache.fail_early = false;
  CHECK(f.cache.Load());
  CHECK(!f.cache.ReloadDue());
}

void TestAidOn() {
  wl::TestAid aid;
  REQUIRE(wl::Parse("2", &aid) == wl::Parsed::kSet);
  wl::active = &aid;
  {
    Fixture f("test aid, every second load");
    CHECK(f.cache.Load() && !f.cache.ReloadDue());
    f.cache.MakeWrapper();
    CHECK(f.cache.Load());  // Fails, and is kept.
    CHECK(f.cache.ReloadDue());
    CHECK(f.cache.wrapper->outdated_mask() != 0);
    CHECK(f.cache.Load() && !f.cache.ReloadDue());
    CHECK(aid.loads == 3 && aid.failed == 1);
  }
  REQUIRE(wl::Parse("1:destroy", &aid) == wl::Parsed::kSet);
  {
    Fixture f("test aid, destroyed as before 1840");
    CHECK(!f.cache.Load());
    CHECK(f.cache.wrapper->load_recorded());
  }
  wl::active = nullptr;
}

void Rules() {
  current_case = "rules";
  static_assert(wl::Decide(true, true) == wl::After::kReady);
  // Nothing to load, or nothing allowed to load (patch 0396).
  static_assert(wl::Decide(true, false) == wl::After::kReady);
  static_assert(wl::Decide(false, true) == wl::After::kKeepAndRetry);
  static_assert(wl::Decide(false, false) == wl::After::kDestroy);

  wl::TestAid aid;
  CHECK(wl::Parse(nullptr, &aid) == wl::Parsed::kUnset);
  CHECK(wl::Parse("", &aid) == wl::Parsed::kUnset);
  for (const char* junk : {"0", "x", "-1", "1:", "1:keep", "1 ", ":destroy", "1000001",
                           "99999999999999999999", "1:destroy "}) {
    CHECK(wl::Parse(junk, &aid) == wl::Parsed::kJunk);
  }
  CHECK(wl::Parse("1000000", &aid) == wl::Parsed::kSet && aid.every == 1000000 && !aid.destroy);
  CHECK(wl::Parse("3:destroy", &aid) == wl::Parsed::kSet && aid.every == 3 && aid.destroy);
  CHECK(aid.StartLine().find("expect a crash") != std::string::npos);
  CHECK(!aid.Fails() && !aid.Fails() && aid.Fails() && !aid.Fails());
  CHECK(aid.loads == 4 && aid.failed == 1);
  CHECK(aid.CountLine() ==
        "FORZA_TEST_WRAPPER_LOAD_FAIL: 1 of 4 wrapper loads failed on purpose, after their copy "
        "was recorded");
  CHECK(wl::Parse("1", &aid) == wl::Parsed::kSet && !aid.failed);
  CHECK(aid.StartLine().find("expect a crash") == std::string::npos);
  uint32_t lines = 0;
  for (uint32_t i = 0; i < 3000; ++i) {
    if (aid.Fails() && aid.CountLineDue())
      ++lines;
  }
  CHECK(lines == 13);  // 1, 2, 4, ... 512, then 1000, 2000 and 3000.
}

}  // namespace

int main() {
  REQUIRE(
      TestMemory()
          .LookupHeap(0xE0000000)
          ->AllocFixed(0xE0000000 + kTexture - 0x1000, kGuestLength, 0x1000,
                       rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                       rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite));
  Rules();
  Loaded();
  WrittenDuringLoad();
  FailedEarly();
  FailedEarlyAfterACopy();
  TestAidOn();
  if (failures) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("wrapper load: all checks passed\n");
  return 0;
}
