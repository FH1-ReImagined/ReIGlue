"""Exercise the screen texture and full-raster page checks with synthetic bindings."""

import os
from pathlib import Path
import subprocess
import tempfile


HEADER = Path(__file__).resolve().parents[2] / "include/rex/graphics/pipeline/texture/cache.h"

HARNESS = r"""
#include <cstdint>
#include <cstdio>

namespace xenos { enum class DataDimension { k2DOrStacked, kCube }; }

struct Key {
  xenos::DataDimension dimension = xenos::DataDimension::k2DOrStacked;
  uint32_t base_page = 65;
  uint32_t width = 320;
  bool scaled_resolve = false;
  uint32_t GetWidth() const { return width; }
};
struct Texture {
  Key data;
  const Key& key() const { return data; }
};
struct TextureBinding {
  Key key;
  Texture *texture = nullptr, *texture_signed = nullptr;
};
struct Cache {
  TextureBinding slot_7;
  uint64_t fh1_full_raster_pages_[2] = {0, 2};
  const TextureBinding* GetValidTextureBinding(uint32_t slot) const {
    return slot == 7 ? &slot_7 : nullptr;
  }
  // CLASSIFIERS
};

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed: %s\n", #x); return 1; } } while (0)
int main() {
  Cache cache;
  Texture scaled, unscaled;
  scaled.data.scaled_resolve = true;
  auto& b = cache.slot_7;
  CHECK(!cache.IsActiveFh1ScreenTexture(7));
  b.texture_signed = &scaled;
  CHECK(cache.IsActiveTextureResolutionScaled(7));
  CHECK(cache.IsActiveFh1ScreenTexture(7));
  CHECK(cache.IsActiveFh1FullRasterTexture(7));
  CHECK(!cache.IsActiveFh1FullRasterTexture(0));
  cache.fh1_full_raster_pages_[1] = 1;
  CHECK(!cache.IsActiveFh1FullRasterTexture(7));
  b.texture = &scaled;
  CHECK(cache.IsActiveFh1ScreenTexture(7));
  b.texture_signed = nullptr;
  CHECK(cache.IsActiveFh1ScreenTexture(7));
  b.texture = nullptr;
  b.texture_signed = &unscaled;
  CHECK(!cache.IsActiveFh1ScreenTexture(7));
  b.texture_signed = &scaled;
  b.key.width = 512;
  CHECK(!cache.IsActiveFh1ScreenTexture(7));
  b.key.width = 1280;
  b.key.dimension = xenos::DataDimension::kCube;
  CHECK(!cache.IsActiveFh1ScreenTexture(7));
}
"""


def test_screen_texture(tmp_path):
    header = HEADER.read_text(encoding="utf-8")
    start = header.index("bool IsActiveFh1FullRasterTexture(")
    end = header.index("uint32_t GetActiveTextureHostSwizzle(", start)
    scaled = header.index("bool IsActiveTextureResolutionScaled(", end)
    code = header[start:end] + header[scaled:header.index(" protected:", scaled)]
    cpp = tmp_path / "screen.cpp"
    cpp.write_text(HARNESS.replace("// CLASSIFIERS", code), encoding="utf-8")
    exe = tmp_path / ("screen.exe" if os.name == "nt" else "screen")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        args = ["/nologo", "/std:c++20", "/W4", cpp, f"/Fe:{exe}"]
    else:
        args = ["-std=c++20", "-Wall", "-Wextra", cpp, "-o", exe]
    subprocess.run([cxx, *args], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([exe], cwd=tmp_path, check=True, timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_screen_texture(Path(directory))
