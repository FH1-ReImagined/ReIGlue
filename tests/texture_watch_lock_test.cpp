// The write watches of destroyed textures (ReIGlue 1820), on the real TextureCache and
// SharedMemory (no GPU):
//  - a texture destroyed while another thread, holding the global lock, writes its memory: the
//    write fires the texture's watch and frees its range, so the destructor must read its handle
//    only once it has the lock. Read before, the range was freed twice, and the same range was
//    then given to two watches;
//  - a watch cancelled twice (not in debug builds, which assert): the second one is skipped and
//    counted, and the free list stays whole.
// Its own process: Memory maps 4.5GB.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include <rex/graphics/pipeline/texture/cache.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/shared_memory.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/xmemory.h>
#include <rex/thread/mutex.h>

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

constexpr uint32_t kTexture = 0x0A000000;  // physical
constexpr uint32_t kMips = kTexture + 0x400000;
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
  ~TestCache() { DestroyAllTextures(true); }

  // A texture of 1024x1024 with mips, loaded and watched (two watches).
  bool LoadWatched() {
    TextureKey key;
    key.base_page = kTexture >> 12;
    key.mip_page = kMips >> 12;
    key.dimension = xenos::DataDimension::k2DOrStacked;
    key.width_minus_1 = 1023;
    key.height_minus_1 = 1023;
    key.tiled = 1;
    key.packed_mips = 1;
    key.pitch = 32;
    key.mip_max_level = 10;
    key.format = xenos::TextureFormat::k_8_8_8_8;
    key.endianness = xenos::Endian::k8in32;
    key.is_valid = 1;
    Texture* const texture = FindOrCreateTexture(key);
    return texture && LoadTextureData(*texture) && !texture->outdated_mask();
  }

 protected:
  uint32_t GetHostFormatSwizzle(TextureKey) const override { return 0; }
  uint32_t GetMaxHostTextureWidthHeight(xenos::DataDimension) const override { return 8192; }
  uint32_t GetMaxHostTextureDepthOrArraySize(xenos::DataDimension) const override { return 2048; }
  class TestTexture final : public Texture {
   public:
    TestTexture(TextureCache& cache, const TextureKey& key) : Texture(cache, key) {}
  };
  std::unique_ptr<Texture> CreateTexture(TextureKey key) override {
    return std::make_unique<TestTexture>(*this, key);
  }
  bool LoadTextureDataFromResidentMemoryImpl(Texture&, bool, bool) override { return true; }
};

void IgnoreWatch(const std::unique_lock<std::recursive_mutex>&, void*, void*, uint64_t, bool) {}

// The next watches each get a range of their own (a range on the free list twice is given out
// twice).
void CheckFreeList(SharedMemory& shared_memory) {
  std::set<SharedMemory::WatchHandle> handles;
  constexpr uint32_t kWatches = 8;
  for (uint32_t i = 0; i < kWatches; ++i) {
    const auto handle = shared_memory.WatchMemoryRange(kTexture + i * 0x10000, 0x1000, IgnoreWatch,
                                                       nullptr, nullptr, 0);
    CHECK(handle != nullptr);
    if (!handles.insert(handle).second) {
      CHECK(!"the same range was given to two watches");
      return;  // Cancelling them would be a stale cancel of its own.
    }
  }
  for (const auto handle : handles)
    shared_memory.UnwatchMemoryRange(handle);
}

void DestroyedWhileWritten() {
  current_case = "destroyed while written";
  RegisterFile registers;
  TestSharedMemory shared_memory(TestMemory());
  TestCache cache(registers, shared_memory);
  REQUIRE(cache.LoadWatched());

  std::atomic<bool> destroying{false};
  std::thread destroyer;
  {
    // The writing thread: it holds the global lock, as a write fault's handler does.
    auto global_lock = rex::thread::global_critical_region::AcquireDirect();
    destroyer = std::thread([&] {
      destroying.store(true);
      cache.ClearCache();
    });
    while (!destroying.load())
      std::this_thread::yield();
    // Time for the destructor to reach the lock (if it needed longer, this case would only not
    // test the order; it cannot fail for it).
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    shared_memory.MemoryInvalidationCallback(kTexture, kGuestLength, true);
  }
  destroyer.join();
  CHECK(shared_memory.stale_unwatch_count() == 0);
  CheckFreeList(shared_memory);
}

void DestroyedWhileWatched() {
  current_case = "destroyed while watched";
  RegisterFile registers;
  TestSharedMemory shared_memory(TestMemory());
  TestCache cache(registers, shared_memory);
  REQUIRE(cache.LoadWatched());
  cache.ClearCache();
  // Its watches are gone: this would call back into the destroyed texture.
  shared_memory.MemoryInvalidationCallback(kTexture, kGuestLength, true);
  CHECK(shared_memory.stale_unwatch_count() == 0);
  CheckFreeList(shared_memory);
}

void CancelledTwice() {
#ifdef NDEBUG
  current_case = "cancelled twice";
  TestSharedMemory shared_memory(TestMemory());
  const auto watch = [&](uint32_t offset) {
    return shared_memory.WatchMemoryRange(kTexture + offset, 0x1000, IgnoreWatch, nullptr, nullptr,
                                          0);
  };
  const auto cancelled = watch(0);
  const auto fired = watch(0x100000);
  shared_memory.UnwatchMemoryRange(cancelled);
  shared_memory.UnwatchMemoryRange(cancelled);
  CHECK(shared_memory.stale_unwatch_count() == 1);
  shared_memory.MemoryInvalidationCallback(kTexture + 0x100000, 0x1000, true);
  shared_memory.UnwatchMemoryRange(fired);
  CHECK(shared_memory.stale_unwatch_count() == 2);
  CheckFreeList(shared_memory);
  CHECK(shared_memory.stale_unwatch_count() == 2);
#endif
}

}  // namespace

int main() {
  REQUIRE(
      TestMemory()
          .LookupHeap(0xE0000000)
          ->AllocFixed(0xE0000000 + kTexture - 0x1000, kGuestLength, 0x1000,
                       rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                       rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite));
  DestroyedWhileWatched();
  DestroyedWhileWritten();
  CancelledTwice();
  if (failures) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("texture watch lock: all checks passed\n");
  return 0;
}
