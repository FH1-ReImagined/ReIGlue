"""A CPU write may discard scaled resolves only on the pages the watch reports."""

import os
from pathlib import Path
import subprocess
import tempfile


SOURCE = Path(__file__).resolve().parents[2] / "src/graphics/pipeline/texture/cache.cpp"

HARNESS = r"""
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <utility>

#define assert_true assert
#define REXCVAR_GET(name) (name)
namespace rex {
bool bit_scan_forward(uint64_t bits, uint32_t* index) {
  *index = std::countr_zero(bits);
  return bits != 0;
}
}

struct TextureCache {
  bool pre_mask_resolve_l2_block;
  uint32_t scaled_resolve_pages_[128];
  uint64_t scaled_resolve_pages_l2_[2];
  bool IsDrawResolutionScaled() const { return true; }
  void ScaledResolveGlobalWatchCallback(const std::unique_lock<std::recursive_mutex>&,
                                        uint32_t, uint32_t, bool);
};

// CALLBACK

int main() {
  TextureCache cache{};
  std::recursive_mutex mutex;
  std::unique_lock lock(mutex);
  for (bool mask : {true, false}) {
    cache.pre_mask_resolve_l2_block = mask;
    // A single page, an entire block, and writes crossing a block or L2 boundary.
    for (auto [first, last] : {std::pair{65u, 65u}, {32u, 63u}, {31u, 32u}, {2047u, 2048u}}) {
      for (bool gpu : {false, true}) {
        for (auto& word : cache.scaled_resolve_pages_) word = UINT32_MAX;
        for (auto& word : cache.scaled_resolve_pages_l2_) word = UINT64_MAX;
        cache.ScaledResolveGlobalWatchCallback(lock, first << 12, (last << 12) | 4095, gpu);
        for (uint32_t block = 0; block < 128; ++block) {
          uint32_t expected = 0;
          for (uint32_t bit = 0; bit < 32; ++bit) {
            const uint32_t page = block * 32 + bit;
            if (gpu || page < first || page > last) expected |= UINT32_C(1) << bit;
          }
          const bool present = (cache.scaled_resolve_pages_l2_[block / 64] >> (block % 64)) & 1;
          if (cache.scaled_resolve_pages_[block] != expected || present != (expected != 0)) {
            std::fprintf(stderr, "mask=%d gpu=%d pages=%u..%u block=%u expected=%08x got=%08x\n",
                         mask, gpu, first, last, block, expected, cache.scaled_resolve_pages_[block]);
            return 1;
          }
        }
      }
    }
  }
}
"""


def test_scaled_resolve_invalidation(tmp_path):
    source = SOURCE.read_text(encoding="utf-8")
    start = source.index("void TextureCache::ScaledResolveGlobalWatchCallback(")
    callback = source[start:source.index("\n}", start) + 2]
    cpp = tmp_path / "resolve_watch.cpp"
    cpp.write_text(HARNESS.replace("// CALLBACK", callback), encoding="utf-8")
    exe = tmp_path / ("resolve_watch.exe" if os.name == "nt" else "resolve_watch")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        args = ["/nologo", "/std:c++20", "/W4", cpp, f"/Fe:{exe}"]
    else:
        args = ["-std=c++20", "-Wall", "-Wextra", cpp, "-o", exe]
    subprocess.run([cxx, *args], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([exe], cwd=tmp_path, check=True, timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_scaled_resolve_invalidation(Path(directory))
