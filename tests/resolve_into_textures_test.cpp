// Resolves into textures (ReIGlue 1260: resolve_into_current_textures,
// resolve_partial_into_outdated_textures), on the real TextureCache and SharedMemory with a
// backend that records its loads (no GPU):
//  - the tile rows of a tiled texture: rows 32 * k further are row pitch * 32 * k bytes further
//    for every x, at 4, 8 and 16 bytes per block (texture_util::GetTiledOffset2D, which the load
//    shaders compute), so a band of tile rows loads as a texture of its own; not at 1 or 2
//    bytes, which are left out;
//  - GetResolveRowBand: the rows of a range, and the textures it leaves out;
//  - both switches off: the same loads and the same outdated textures as a cache that never
//    hears of a resolve into textures, step by step;
//  - into current textures: an up-to-date texture a resolve writes in part loads the rows the
//    resolve wrote and is up to date; one it writes whole, one with mips, one of 2-byte texels,
//    an outdated one: as before; a CPU write after it still makes it outdated;
//  - partial into outdated textures: only an outdated texture at the destination, loaded
//    before, of the destination's pitch and block size, taller than the resolve, from the
//    corner; a CPU write to its rows below keeps it outdated; on its own, it leaves up-to-date
//    textures to their usual load;
//  - a scaled cache (2x2): scaled textures as above; an unscaled texture over the memory of a
//    scaled resolve from its corner is not loaded;
//  - with texture packs on, and in VR's second eye: neither applies;
//  - the resolve's registers as BeginResolveIntoTextures takes them.
// Its own process: Memory maps 4.5GB.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <rex/graphics/pipeline/texture/cache.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/shared_memory.h>
#include <rex/graphics/util/draw.h>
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
using rex::memory::BaseHeap;
using rex::memory::Memory;

constexpr uint32_t kCommit =
    rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit;
constexpr uint32_t kReadWrite = rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite;

Memory& TestMemory() {
  static Memory memory;
  static bool initialized = [] {
    rex::InitLogging();
    return memory.Initialize();
  }();
  REQUIRE(initialized);
  return memory;
}
BaseHeap& E0() {
  return *TestMemory().LookupHeap(0xE0000000);
}
uint32_t E0Address(uint32_t physical) {
  return 0xE0000000 + physical - 0x1000;
}
void GuestStore(uint32_t physical, uint32_t value) {
  *TestMemory().TranslateVirtual<volatile uint32_t*>(E0Address(physical)) = value;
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

// The texture cache with a backend that records its loads.
class TestCache final : public TextureCache {
 public:
  struct LoadCall {
    const void* texture;
    bool base, mips, rows;
    uint32_t row_first, row_count;
    bool operator==(const LoadCall& o) const {
      return texture == o.texture && base == o.base && mips == o.mips && rows == o.rows &&
             row_first == o.row_first && row_count == o.row_count;
    }
  };
  using Key = TextureKey;
  using Tex = Texture;

  TestCache(const RegisterFile& registers, SharedMemory& shared_memory, uint32_t scale)
      : TextureCache(registers, shared_memory, scale, scale) {
    BeginFrame();  // Texture packs looked up (none).
  }
  ~TestCache() { DestroyAllTextures(true); }

  using TextureCache::SetTexturePacksOnForTesting;
  Texture* Find(const TextureKey& key) { return FindOrCreateTexture(key); }
  bool Load(Texture* texture) { return LoadTextureData(*texture); }
  static uint32_t Outdated(const Texture* texture) { return texture->outdated_mask(); }

  std::vector<LoadCall> loads;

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
  bool EnsureScaledResolveMemoryCommitted(uint32_t, uint32_t, uint32_t) override { return true; }
  bool LoadTextureDataFromResidentMemoryImpl(Texture& texture, bool base, bool mips) override {
    loads.push_back({&texture, base, mips, false, 0, 0});
    return true;
  }
  bool LoadTextureBaseRowsImpl(Texture& texture, uint32_t row_first, uint32_t row_count) override {
    loads.push_back({&texture, true, false, true, row_first, row_count});
    return true;
  }
};

TestCache::Key MakeKey(uint32_t physical, uint32_t width, uint32_t height,
                       xenos::TextureFormat format, uint32_t mip_max_level = 0,
                       bool scaled = false) {
  TestCache::Key key;
  key.base_page = physical >> 12;
  key.dimension = xenos::DataDimension::k2DOrStacked;
  key.width_minus_1 = width - 1;
  key.height_minus_1 = height - 1;
  key.tiled = 1;
  key.packed_mips = 1;
  key.mip_page = mip_max_level ? (physical + 0x400000) >> 12 : 0;
  key.depth_or_array_size_minus_1 = 0;
  key.pitch = (width + 31) / 32;
  key.mip_max_level = mip_max_level;
  key.format = format;
  key.endianness = xenos::Endian::k8in32;
  key.scaled_resolve = scaled;
  key.is_valid = 1;
  return key;
}

// A resolve of `rows` x `width` from the corner of a destination at `dest_base` with that pitch,
// writing [start, start + length).
TextureCache::ResolveIntoTextures Resolve(uint32_t start, uint32_t length, uint32_t dest_base,
                                          uint32_t pitch_bytes, uint32_t bytes_per_block,
                                          uint32_t rows, uint32_t width) {
  TextureCache::ResolveIntoTextures resolve;
  resolve.extent_start = start;
  resolve.extent_length = length;
  resolve.dest_base = dest_base;
  resolve.dest_row_pitch_bytes = pitch_bytes;
  resolve.dest_bytes_per_block = bytes_per_block;
  resolve.rows = rows;
  resolve.width = width;
  resolve.from_origin = start == dest_base;
  return resolve;
}

void DoResolve(TestCache& cache, const TextureCache::ResolveIntoTextures& resolve,
               bool into_textures = true) {
  if (into_textures)
    cache.BeginResolveIntoTextures(resolve);
  cache.MarkRangeAsResolved(resolve.extent_start, resolve.extent_length);
  if (into_textures)
    cache.EndResolveIntoTextures();
}

constexpr uint32_t kTileRow1024 = 1024 * 4 * 32;  // 1024 texels of 4 bytes, 32 rows

// ---- Tile rows ------------------------------------------------------------------------------

void TileRows() {
  current_case = "tile rows";
  for (uint32_t bpb_log2 = 0; bpb_log2 <= 4; ++bpb_log2) {
    bool all_hold = true;
    for (uint32_t pitch = 32; pitch <= 1024 && all_hold; pitch += 32) {
      for (uint32_t k = 1; k <= 3 && all_hold; ++k) {
        for (uint32_t y = 0; y < 64 && all_hold; ++y) {
          for (uint32_t x = 0; x < pitch && all_hold; ++x) {
            const int64_t a = texture_util::GetTiledOffset2D(x, y, pitch, bpb_log2);
            const int64_t b = texture_util::GetTiledOffset2D(x, y + 32 * k, pitch, bpb_log2);
            all_hold = b - a == int64_t(pitch) * 32 * k << bpb_log2;
          }
        }
      }
    }
    // From 4 bytes per block on, for every pitch; at 1 and 2 bytes not (some pitches), which
    // GetResolveRowBand leaves out.
    CHECK(all_hold == (bpb_log2 >= 2));
  }
}

void RowBands() {
  current_case = "row bands";
  uint32_t first, count;
  const auto key = MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8);
  const auto layout = key.GetGuestLayout();
  CHECK(layout.base.row_pitch_bytes == 4096);
  // 520 rows from the top: 17 tile rows.
  CHECK(TextureCache::GetResolveRowBand(key, layout, 0, 17 * kTileRow1024, first, count));
  CHECK(first == 0 && count == 544);
  // Bytes inside tile rows 2 and 3.
  CHECK(TextureCache::GetResolveRowBand(key, layout, 2 * kTileRow1024 + 100, 3 * kTileRow1024 + 5,
                                        first, count));
  CHECK(first == 64 && count == 64);
  // Past the end: clamped to the texture.
  CHECK(TextureCache::GetResolveRowBand(key, layout, 31 * kTileRow1024, 40 * kTileRow1024, first,
                                        count));
  CHECK(first == 992 && count == 32);
  // Nothing.
  CHECK(TextureCache::GetResolveRowBand(key, layout, 100, 100, first, count) && count == 0);
  // A height that is not a multiple of 32.
  const auto key_720 = MakeKey(0x0A000000, 1280, 720, xenos::TextureFormat::k_8_8_8_8);
  CHECK(TextureCache::GetResolveRowBand(key_720, key_720.GetGuestLayout(), 0, UINT32_MAX, first,
                                        count));
  CHECK(first == 0 && count == 720);
  // Left out: mips, 2-byte texels, compressed blocks, linear, 3D, arrays.
  const auto with_mips = MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8, 10);
  CHECK(!TextureCache::GetResolveRowBand(with_mips, with_mips.GetGuestLayout(), 0, 4096, first,
                                         count));
  const auto texels_16 = MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_5_6_5);
  CHECK(!TextureCache::GetResolveRowBand(texels_16, texels_16.GetGuestLayout(), 0, 4096, first,
                                         count));
  const auto dxt = MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_DXT1);
  CHECK(!TextureCache::GetResolveRowBand(dxt, dxt.GetGuestLayout(), 0, 4096, first, count));
  auto linear = key;
  linear.tiled = 0;
  CHECK(!TextureCache::GetResolveRowBand(linear, linear.GetGuestLayout(), 0, 4096, first, count));
  auto volume = key;
  volume.dimension = xenos::DataDimension::k3D;
  volume.depth_or_array_size_minus_1 = 3;
  CHECK(!TextureCache::GetResolveRowBand(volume, volume.GetGuestLayout(), 0, 4096, first, count));
  auto array = key;
  array.depth_or_array_size_minus_1 = 1;
  CHECK(!TextureCache::GetResolveRowBand(array, array.GetGuestLayout(), 0, 4096, first, count));
  // 8 and 16 bytes per block.
  const auto texels_64 = MakeKey(0x0A000000, 512, 512, xenos::TextureFormat::k_16_16_16_16);
  CHECK(TextureCache::GetResolveRowBand(texels_64, texels_64.GetGuestLayout(), 0, 512 * 8 * 32,
                                        first, count));
  CHECK(first == 0 && count == 32);
}

// ---- The texture cache ----------------------------------------------------------------------

struct Fixture {
  RegisterFile registers;
  TestSharedMemory shared_memory{TestMemory()};
  std::unique_ptr<TestCache> cache;
  explicit Fixture(bool into_current, bool partial, uint32_t scale = 1) {
    cache = std::make_unique<TestCache>(registers, shared_memory, scale);
    cache->SetResolveIntoTextures(into_current, partial);
  }
};

// Guest memory for the textures of these cases.
void AllocateGuest() {
  static bool allocated = false;
  if (allocated)
    return;
  allocated = true;
  REQUIRE(E0().AllocFixed(E0Address(0x0A000000), 0x02000000, 0x1000, kCommit, kReadWrite));
}

// One script of textures and resolves, run on a cache. Returns the loads and, after each step,
// the outdated masks of its textures.
std::vector<uint32_t> Script(TestCache& cache, bool into_textures) {
  std::vector<uint32_t> states;
  TestCache::Tex* textures[] = {
      cache.Find(MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8)),
      cache.Find(MakeKey(0x0A400000, 1024, 1024, xenos::TextureFormat::k_24_8)),
      cache.Find(MakeKey(0x0A800000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8, 10)),
      cache.Find(MakeKey(0x0B000000, 1024, 1024, xenos::TextureFormat::k_5_6_5)),
  };
  auto note = [&]() {
    for (auto* texture : textures)
      states.push_back(TestCache::Outdated(texture));
  };
  for (auto* texture : textures)
    REQUIRE(texture && cache.Load(texture));
  note();
  // Part of the first texture (tile rows 2 and 3), all of the second, part of the third and
  // the fourth.
  DoResolve(cache,
            Resolve(0x0A000000 + 2 * kTileRow1024, 2 * kTileRow1024, 0x0A000000, 4096, 4, 64, 1024),
            into_textures);
  note();
  DoResolve(cache, Resolve(0x0A400000, 32 * kTileRow1024, 0x0A400000, 4096, 4, 1024, 1024),
            into_textures);
  note();
  DoResolve(cache, Resolve(0x0A800000, kTileRow1024, 0x0A800000, 4096, 4, 32, 1024), into_textures);
  DoResolve(cache, Resolve(0x0B000000, 0x10000, 0x0B000000, 2048, 2, 32, 1024), into_textures);
  note();
  // The CPU writes rows of the first texture far from the resolve.
  GuestStore(0x0A000000 + 20 * kTileRow1024, 1);
  note();
  // The second texture (out of date), resolved into from its corner, 520 rows.
  DoResolve(cache, Resolve(0x0A400000, 17 * kTileRow1024, 0x0A400000, 4096, 4, 520, 520),
            into_textures);
  note();
  for (auto* texture : textures)
    cache.Load(texture);
  note();
  return states;
}

void SwitchesOff() {
  current_case = "switches off";
  AllocateGuest();
  std::vector<uint32_t> main_states, off_states;
  std::vector<TestCache::LoadCall> main_loads, off_loads;
  {
    Fixture main_like(false, false);
    main_states = Script(*main_like.cache, false);
    main_loads = main_like.cache->loads;
    CHECK(!main_like.cache->resolves_into_textures());
  }
  {
    Fixture off(false, false);
    off_states = Script(*off.cache, true);
    off_loads = off.cache->loads;
  }
  CHECK(main_states == off_states);
  CHECK(main_loads.size() == off_loads.size());
  for (size_t i = 0; i < std::min(main_loads.size(), off_loads.size()); ++i) {
    // Same order of loads (texture addresses differ between the two caches).
    CHECK(main_loads[i].rows == off_loads[i].rows && !off_loads[i].rows);
  }
}

void IntoCurrent() {
  current_case = "into current textures";
  AllocateGuest();
  Fixture f(true, false);
  TestCache& cache = *f.cache;
  auto* t = cache.Find(MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8));
  auto* mips = cache.Find(MakeKey(0x0A800000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8, 10));
  auto* t565 = cache.Find(MakeKey(0x0B000000, 1024, 1024, xenos::TextureFormat::k_5_6_5));
  REQUIRE(t && mips && t565);
  for (auto* texture : {t, mips, t565})
    REQUIRE(cache.Load(texture));
  cache.loads.clear();

  // Tile rows 2 and 3 of t: those rows loaded, up to date.
  DoResolve(cache,
            Resolve(0x0A000000 + 2 * kTileRow1024 + 64, kTileRow1024, 0x0A000000, 4096, 4, 32, 64));
  CHECK(cache.loads.size() == 1 && cache.loads[0].texture == t && cache.loads[0].rows &&
        cache.loads[0].row_first == 64 && cache.loads[0].row_count == 64);
  CHECK(TestCache::Outdated(t) == 0);
  // A CPU write to it afterwards still makes it outdated (it is watched again).
  GuestStore(0x0A000000 + 20 * kTileRow1024, 1);
  CHECK(TestCache::Outdated(t) != 0);
  cache.Load(t);
  cache.loads.clear();
  // All of it: no rows, outdated as before (loaded whole when used).
  DoResolve(cache, Resolve(0x0A000000, 32 * kTileRow1024, 0x0A000000, 4096, 4, 1024, 1024));
  CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
  // An outdated texture: nothing (and nothing for partial resolves, which are off).
  DoResolve(cache, Resolve(0x0A000000, kTileRow1024, 0x0A000000, 4096, 4, 32, 1024));
  CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
  // With mips, of 2-byte texels: outdated as before.
  DoResolve(cache, Resolve(0x0A800000, kTileRow1024, 0x0A800000, 4096, 4, 32, 1024));
  DoResolve(cache, Resolve(0x0B000000, 0x10000, 0x0B000000, 2048, 2, 32, 1024));
  CHECK(cache.loads.empty());
  CHECK(TestCache::Outdated(mips) != 0 && TestCache::Outdated(t565) != 0);
  // The last tile row of a texture of 720 rows (rows 704 to 719).
  auto* t720 = cache.Find(MakeKey(0x0B800000, 1280, 720, xenos::TextureFormat::k_8_8_8_8));
  REQUIRE(t720 && cache.Load(t720));
  cache.loads.clear();
  const uint32_t tile_row_1280 = 1280 * 4 * 32;
  DoResolve(cache,
            Resolve(0x0B800000 + 22 * tile_row_1280, tile_row_1280, 0x0B800000, 5120, 4, 16, 1280));
  CHECK(cache.loads.size() == 1 && cache.loads[0].row_first == 704 &&
        cache.loads[0].row_count == 16 && TestCache::Outdated(t720) == 0);
}

void PartialIntoOutdated() {
  current_case = "partial into outdated textures";
  AllocateGuest();
  for (int into_current = 0; into_current < 2; ++into_current) {
    Fixture f(into_current != 0, true);
    TestCache& cache = *f.cache;
    // FH1's shadow cascades: 520 x 520 into the corner of a 1024 x 1024 24_8 texture.
    const uint32_t base = 0x0A400000;
    auto* t = cache.Find(MakeKey(base, 1024, 1024, xenos::TextureFormat::k_24_8));
    REQUIRE(t && cache.Load(t));
    // Other writes of the GPU to its memory (not a resolve into textures; with into current
    // textures on, such a resolve would load those rows): out of date.
    DoResolve(cache,
              Resolve(base + 25 * kTileRow1024, 0x1000, base + 25 * kTileRow1024, 4096, 4, 8, 8),
              false);
    REQUIRE(TestCache::Outdated(t) != 0);
    cache.loads.clear();
    // Not from the corner, another pitch, another block size, all of its rows: nothing.
    auto off_corner = Resolve(base + kTileRow1024, 17 * kTileRow1024, base, 4096, 4, 520, 520);
    off_corner.from_origin = false;
    DoResolve(cache, off_corner);
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 8192, 4, 520, 520));
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 8, 520, 520));
    DoResolve(cache, Resolve(base, 32 * kTileRow1024, base, 4096, 4, 1024, 1024));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
    // The cascade: rows 0 to 543 loaded, up to date.
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 4, 520, 520));
    CHECK(cache.loads.size() == 1 && cache.loads[0].texture == t && cache.loads[0].rows &&
          cache.loads[0].row_first == 0 && cache.loads[0].row_count == 544);
    CHECK(TestCache::Outdated(t) == 0);
    // Watched again: a write below makes it outdated.
    GuestStore(base + 28 * kTileRow1024, 1);
    CHECK(TestCache::Outdated(t) != 0);
    cache.loads.clear();
    // A CPU write to its rows below the cascade before the resolve: the rows are loaded, but
    // the texture stays outdated (loaded whole when used).
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 4, 520, 520));
    CHECK(cache.loads.size() == 1 && TestCache::Outdated(t) != 0);
    cache.loads.clear();
    // A texture never loaded: nothing.
    auto* fresh = cache.Find(MakeKey(0x0AC00000, 1024, 1024, xenos::TextureFormat::k_24_8));
    REQUIRE(fresh);
    DoResolve(cache, Resolve(0x0AC00000, 17 * kTileRow1024, 0x0AC00000, 4096, 4, 520, 520));
    CHECK(cache.loads.empty());
  }
  // Off (into current on): an outdated texture is not loaded in part.
  {
    Fixture f(true, false);
    TestCache& cache = *f.cache;
    const uint32_t base = 0x0A400000;
    auto* t = cache.Find(MakeKey(base, 1024, 1024, xenos::TextureFormat::k_24_8));
    REQUIRE(t && cache.Load(t));
    DoResolve(cache,
              Resolve(base + 25 * kTileRow1024, 0x1000, base + 25 * kTileRow1024, 4096, 4, 8, 8),
              false);
    cache.loads.clear();
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 4, 520, 520));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
  }
  // On its own (into current off): an up-to-date texture is left to its usual load, whether
  // the resolve is from its corner or not.
  {
    Fixture f(false, true);
    TestCache& cache = *f.cache;
    const uint32_t base = 0x0A400000;
    auto* t = cache.Find(MakeKey(base, 1024, 1024, xenos::TextureFormat::k_24_8));
    REQUIRE(t && cache.Load(t));
    cache.loads.clear();
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 4, 520, 520));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
    REQUIRE(cache.Load(t));
    cache.loads.clear();
    DoResolve(cache, Resolve(base + 2 * kTileRow1024, kTileRow1024, base, 4096, 4, 32, 1024));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
  }
}

void Scaled() {
  current_case = "scaled (2x2)";
  AllocateGuest();
  Fixture f(true, true, 2);
  TestCache& cache = *f.cache;
  auto* scaled =
      cache.Find(MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8, 0, true));
  auto* unscaled = cache.Find(MakeKey(0x0A000000, 1024, 1024, xenos::TextureFormat::k_8_8_8_8));
  REQUIRE(scaled && unscaled && cache.Load(scaled) && cache.Load(unscaled));
  cache.loads.clear();
  DoResolve(cache, Resolve(0x0A000000 + 2 * kTileRow1024, 2 * kTileRow1024, 0x0A000000, 4096, 4, 64,
                           1024));
  // The scaled texture loads its rows; the unscaled one, which the scaled resolve did not
  // write, is outdated as before.
  CHECK(cache.loads.size() == 1 && cache.loads[0].texture == scaled &&
        cache.loads[0].row_first == 64 && cache.loads[0].row_count == 64);
  CHECK(TestCache::Outdated(scaled) == 0 && TestCache::Outdated(unscaled) != 0);
  // A scaled resolve from the corner (520 x 520), the unscaled texture outdated and loaded
  // before: not loaded in part (the scaled resolve did not write its memory, which still holds
  // what was there before), still outdated. The scaled one, up to date, loads the rows.
  cache.loads.clear();
  DoResolve(cache, Resolve(0x0A000000, 17 * kTileRow1024, 0x0A000000, 4096, 4, 520, 520));
  CHECK(cache.loads.size() == 1 && cache.loads[0].texture == scaled &&
        cache.loads[0].row_first == 0 && cache.loads[0].row_count == 544);
  CHECK(TestCache::Outdated(scaled) == 0 && TestCache::Outdated(unscaled) != 0);
  // Both outdated (another write, not a resolve into textures): the same resolve loads the
  // scaled texture's rows only.
  DoResolve(cache,
            Resolve(0x0A000000 + 25 * kTileRow1024, 0x1000, 0x0A000000 + 25 * kTileRow1024, 4096, 4,
                    8, 8),
            false);
  REQUIRE(TestCache::Outdated(scaled) != 0);
  cache.loads.clear();
  DoResolve(cache, Resolve(0x0A000000, 17 * kTileRow1024, 0x0A000000, 4096, 4, 520, 520));
  CHECK(cache.loads.size() == 1 && cache.loads[0].texture == scaled &&
        cache.loads[0].row_first == 0 && cache.loads[0].row_count == 544);
  CHECK(TestCache::Outdated(scaled) == 0 && TestCache::Outdated(unscaled) != 0);
}

// With texture packs on (a replaced texture is not its guest memory) and in VR's second eye
// (0396), neither switch applies: no rows loaded, the texture outdated as before.
void PacksAndVrReplay() {
  AllocateGuest();
  for (int vr = 0; vr < 2; ++vr) {
    current_case = vr ? "VR's second eye" : "texture packs";
    Fixture f(true, true);
    TestCache& cache = *f.cache;
    const uint32_t base = 0x0A000000;
    auto* t = cache.Find(MakeKey(base, 1024, 1024, xenos::TextureFormat::k_8_8_8_8));
    REQUIRE(t && cache.Load(t));
    cache.loads.clear();
    if (vr) {
      f.shared_memory.Fh1SetKeepUploaded(true);
    } else {
      cache.SetTexturePacksOnForTesting(true);
    }
    // Into current: tile rows 2 and 3 of an up-to-date texture.
    DoResolve(cache, Resolve(base + 2 * kTileRow1024 + 64, kTileRow1024, base, 4096, 4, 32, 64));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
    // Partial into outdated: 520 x 520 from its corner.
    DoResolve(cache, Resolve(base, 17 * kTileRow1024, base, 4096, 4, 520, 520));
    CHECK(cache.loads.empty() && TestCache::Outdated(t) != 0);
    f.shared_memory.Fh1SetKeepUploaded(false);
    cache.SetTexturePacksOnForTesting(false);
  }
}

// TextureCache::GetResolveIntoTextures: the resolve's registers as BeginResolveIntoTextures
// takes them.
void FromRegisters() {
  current_case = "from the registers";
  draw_util::ResolveInfo info{};
  info.rb_copy_control.copy_src_select = 0;  // color
  info.copy_dest_info.copy_dest_format = xenos::ColorFormat::k_8_8_8_8;
  info.copy_dest_coordinate_info.pitch_aligned_div_32 = 1024 / 32;
  info.coordinate_info.width_div_8 = 1024 / 8;
  info.height_div_8 = 520 / 8;
  info.copy_dest_base = 0x0A400000;
  info.copy_dest_extent_start = 0x0A400000;
  info.copy_dest_extent_length = 17 * kTileRow1024;
  auto r = TextureCache::GetResolveIntoTextures(info);
  CHECK(r.extent_start == 0x0A400000 && r.extent_length == 17 * kTileRow1024);
  CHECK(r.dest_base == 0x0A400000);
  CHECK(r.dest_bytes_per_block == 4 && r.dest_row_pitch_bytes == 4096);
  CHECK(r.rows == 520 && r.width == 1024);
  CHECK(r.from_origin);
  // 8 bytes per block: the pitch in bytes doubles.
  auto info_64 = info;
  info_64.copy_dest_info.copy_dest_format = xenos::ColorFormat::k_16_16_16_16;
  r = TextureCache::GetResolveIntoTextures(info_64);
  CHECK(r.dest_bytes_per_block == 8 && r.dest_row_pitch_bytes == 8192);
  // Depth: 4 bytes per block whatever the color format says.
  auto depth = info_64;
  depth.rb_copy_control.copy_src_select = xenos::kMaxColorRenderTargets;
  r = TextureCache::GetResolveIntoTextures(depth);
  CHECK(r.dest_bytes_per_block == 4 && r.dest_row_pitch_bytes == 4096 && r.from_origin);
  // Not from the corner: an offset in x or y, an array destination, or a range that starts
  // past the base.
  auto offset_x = info;
  offset_x.copy_dest_coordinate_info.offset_x_div_8 = 1;
  CHECK(!TextureCache::GetResolveIntoTextures(offset_x).from_origin);
  auto offset_y = info;
  offset_y.copy_dest_coordinate_info.offset_y_div_8 = 1;
  CHECK(!TextureCache::GetResolveIntoTextures(offset_y).from_origin);
  auto array = info;
  array.copy_dest_info.copy_dest_array = 1;
  CHECK(!TextureCache::GetResolveIntoTextures(array).from_origin);
  auto later = info;
  later.copy_dest_extent_start = info.copy_dest_base + 0x1000;
  CHECK(!TextureCache::GetResolveIntoTextures(later).from_origin);
}

}  // namespace

int main() {
  TileRows();
  RowBands();
  SwitchesOff();
  IntoCurrent();
  PartialIntoOutdated();
  Scaled();
  PacksAndVrReplay();
  FromRegisters();
  if (failures) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("resolves into textures: all checks passed\n");
  return 0;
}
