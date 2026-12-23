// FH1 (1550): FORZA_TEST_SHADOW_CEILING's parts without the GPU (src/graphics/fh1_shadow_ceiling.h):
// which resolves the switch skips (every field of the rule, each one off by itself), which
// textures it does not load again, the first load of each key, the counts and the minute line.
#include "../src/graphics/fh1_shadow_ceiling.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace sc = rex::graphics::fh1_shadow_ceiling;

#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x)) {                                                               \
      std::fprintf(stderr, "shadow ceiling: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                           \
    }                                                                         \
  } while (false)

namespace {

// The car cascade's resolve as the game makes it (RB_COPY_CONTROL 00000004, RB_COPY_DEST_BASE
// 1D295000, RB_COPY_DEST_PITCH 04000400, RB_COPY_DEST_INFO 00000302, RB_DEPTH_INFO 000002D0 on
// a 1x surface).
sc::ResolveFacts CarCascade() {
  sc::ResolveFacts f;
  f.copies_depth = true;
  f.clears = false;
  f.depth_format = sc::kDepthFormatD24S8;
  f.msaa_samples = sc::kMsaa1X;
  f.dest_format = (0x302u >> 7) & 0x3Fu;
  f.dest_pitch = 0x04000400u & 0x3FFFu;
  f.dest_height = (0x04000400u >> 16) & 0x3FFFu;
  f.dest_base = 0x1D295000u;
  f.copy_length = 1024u * 1024u * 4u;
  f.scaled = false;
  return f;
}

sc::TextureFacts CarTexture() {
  sc::TextureFacts t;
  t.format = sc::kTextureFormat24_8;
  t.width = 1024;
  t.height = 1024;
  t.plain_2d = true;
  t.scaled = false;
  t.base = 0x1D295000u;
  return t;
}

void Addresses() {
  CHECK(sc::MapIndex(0x1D6C5000u) == 0);
  CHECK(sc::MapIndex(0x1D295000u) == 1);
  CHECK(sc::MapIndex(0x1CE95000u) == 2);
  CHECK(sc::MapIndex(0x1CA95000u) == 3);
  CHECK(sc::MapIndex(0x1CE2D000u) == -1);  // the shadow mask's output, over map 2's memory
  CHECK(sc::MapIndex(0x1DAC5000u) == -1);  // WorldDepth
  CHECK(sc::MapIndex(0x1D295000u + 0x1000u) == -1);
  CHECK(sc::MapIndex(0) == -1);
}

void ResolveRule() {
  int map = 7;
  CHECK(sc::JudgeResolve(CarCascade(), &map) == sc::ResolveVerdict::kSkip && map == 1);
  for (uint32_t base : sc::kMapBases) {
    sc::ResolveFacts f = CarCascade();
    f.dest_base = base;
    CHECK(sc::JudgeResolve(f, &map) == sc::ResolveVerdict::kSkip && sc::kMapBases[map] == base);
  }
  // Each field off by itself: stock.
  auto stock = [&](sc::ResolveFacts f) {
    int m = 7;
    return sc::JudgeResolve(f, &m) == sc::ResolveVerdict::kStock && m == -1;
  };
  sc::ResolveFacts f = CarCascade();
  f.copies_depth = false;
  CHECK(stock(f));
  f = CarCascade();
  f.clears = true;
  CHECK(stock(f));
  f = CarCascade();
  f.depth_format = 1;  // kD24FS8
  CHECK(stock(f));
  f = CarCascade();
  f.msaa_samples = 1;  // 2x
  CHECK(stock(f));
  f.msaa_samples = 2;  // 4x
  CHECK(stock(f));
  f = CarCascade();
  f.dest_format = 22;
  CHECK(stock(f));
  f = CarCascade();
  f.dest_pitch = 1280;
  CHECK(stock(f));
  f = CarCascade();
  f.dest_height = 720;
  CHECK(stock(f));
  f = CarCascade();
  f.dest_pitch = 512;
  f.dest_height = 512;
  CHECK(stock(f));
  f = CarCascade();
  f.copy_length = 0;
  CHECK(stock(f));
  f = CarCascade();
  f.scaled = true;
  CHECK(stock(f));
  // The shape at another address: stock, told apart.
  f = CarCascade();
  f.dest_base = 0x1DAC5000u;
  CHECK(sc::JudgeResolve(f, &map) == sc::ResolveVerdict::kStockElsewhere && map == -1);
}

void ReloadRule() {
  CHECK(sc::ReloadMap(CarTexture()) == 1);
  sc::TextureFacts t = CarTexture();
  t.base = 0x1CA95000u;
  CHECK(sc::ReloadMap(t) == 3);
  t = CarTexture();
  t.format = 6;  // k_8_8_8_8 at the same address (a colour view of the memory)
  CHECK(sc::ReloadMap(t) == -1);
  t = CarTexture();
  t.width = 512;
  CHECK(sc::ReloadMap(t) == -1);
  t = CarTexture();
  t.height = 520;
  CHECK(sc::ReloadMap(t) == -1);
  t = CarTexture();
  t.plain_2d = false;
  CHECK(sc::ReloadMap(t) == -1);
  t = CarTexture();
  t.scaled = true;
  CHECK(sc::ReloadMap(t) == -1);
  t = CarTexture();
  t.base = 0x1CE2D000u;
  CHECK(sc::ReloadMap(t) == -1);
}

void Counts() {
  sc::Ceiling c;
  CHECK(c.Resolve(CarCascade()));
  sc::ResolveFacts atlas = CarCascade();
  atlas.dest_base = 0x1D6C5000u;
  CHECK(c.Resolve(atlas));
  CHECK(c.Resolve(atlas));
  sc::ResolveFacts other = CarCascade();
  other.dest_base = 0x1DAC5000u;
  CHECK(!c.Resolve(other));
  sc::ResolveFacts colour = CarCascade();
  colour.copies_depth = false;
  CHECK(!c.Resolve(colour));
  CHECK(c.resolves_skipped()[0] == 2 && c.resolves_skipped()[1] == 1);
  CHECK(c.resolves_skipped()[2] == 0 && c.resolves_skipped()[3] == 0);
  CHECK(c.elsewhere() == 1);

  // The first load of each key goes through; later ones do not.
  const uint64_t key_a[2] = {1, 2}, key_b[2] = {1, 3};
  CHECK(c.FirstLoad(key_a, sizeof(key_a)));
  CHECK(!c.FirstLoad(key_a, sizeof(key_a)));
  CHECK(c.FirstLoad(key_b, sizeof(key_b)));
  CHECK(!c.FirstLoad(key_b, sizeof(key_b)));
  CHECK(c.first_loads() == 2);
  c.ReloadSkipped(1);
  c.ReloadSkipped(1);
  c.ReloadSkipped(3);
  c.ReloadAfterCpuWrite();
  CHECK(c.reloads_skipped()[1] == 2 && c.reloads_skipped()[3] == 1 && c.cpu_reloads() == 1);

  const std::string line = c.MinuteLine(60.0);
  CHECK(line.find("TEST SWITCH ON") != std::string::npos);
  CHECK(line.find("in the last 60.0 s 3 shadow map resolves skipped (1D6C5000 2, 1D295000 1, "
                  "1CE95000 0, 1CA95000 0) and 3 reloads skipped (1D6C5000 0, 1D295000 2, "
                  "1CE95000 0, 1CA95000 1); stock: 1 resolves of the same shape elsewhere, 2 "
                  "first loads, 1 loads after a CPU write") != std::string::npos);
  // The next line counts from there.
  CHECK(c.Resolve(CarCascade()));
  const std::string next = c.MinuteLine(61.5);
  CHECK(next.find("in the last 61.5 s 1 shadow map resolves skipped (1D6C5000 0, 1D295000 1, "
                  "1CE95000 0, 1CA95000 0) and 0 reloads skipped") != std::string::npos);
  CHECK(next.find("stock: 0 resolves of the same shape elsewhere, 0 first loads, 0 loads") !=
        std::string::npos);
}

}  // namespace

int main() {
  Addresses();
  ResolveRule();
  ReloadRule();
  Counts();
  // Off: nothing has set it.
  CHECK(sc::active == nullptr);
  std::printf("shadow ceiling: all checks passed\n");
  return 0;
}
