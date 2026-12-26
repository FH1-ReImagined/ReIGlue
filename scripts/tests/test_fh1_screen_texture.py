"""Exercise the screen texture and full-raster page checks with synthetic bindings."""

import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "include/rex/graphics/pipeline/texture/cache.h"

HARNESS = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <rex/thread/mutex.h>

namespace thread = rex::thread;
struct SharedMemory { static constexpr uint32_t kBufferSize = 1u << 29; };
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
  thread::global_critical_region global_critical_region_;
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
  cache.Fh1MarkFullRasterResolve(65 << 12, 4096, true);
  CHECK(!cache.IsActiveFh1ScreenTexture(7));
  b.texture_signed = &scaled;
  CHECK(cache.IsActiveTextureResolutionScaled(7));
  CHECK(cache.IsActiveFh1ScreenTexture(7));
  CHECK(cache.IsActiveFh1FullRasterTexture(7));
  CHECK(!cache.IsActiveFh1FullRasterTexture(0));
  // Rebind the signed view to an adjacent page and back, then reuse page 65.
  b.key.base_page = scaled.data.base_page = 64;
  CHECK(!cache.IsActiveFh1FullRasterTexture(7));
  b.key.base_page = scaled.data.base_page = 65;
  CHECK(cache.IsActiveFh1FullRasterTexture(7));
  cache.Fh1MarkFullRasterResolve(64 << 12, 4096, true);
  cache.Fh1MarkFullRasterResolve(65 << 12, 4096, false);
  CHECK(!cache.IsActiveFh1FullRasterTexture(7));
  b.key.base_page = scaled.data.base_page = 64;
  CHECK(cache.IsActiveFh1FullRasterTexture(7));
  b.key.base_page = scaled.data.base_page = 65;
  b.texture = &scaled;
  CHECK(cache.IsActiveFh1ScreenTexture(7));
  CHECK(!cache.IsActiveFh1FullRasterTexture(7));
  cache.Fh1MarkFullRasterResolve(65 << 12, 4096, true);
  CHECK(cache.IsActiveFh1FullRasterTexture(7));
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
    # Exercise the writer and reader together without assuming a particular bitmap layout.
    pages = header.index("\n", header.index("scaled_resolve_global_watch_handle_ =")) + 1
    start = header.index("void Fh1MarkFullRasterResolve(")
    end = header.index("uint32_t GetActiveTextureHostSwizzle(", start)
    scaled = header.index("bool IsActiveTextureResolutionScaled(", end)
    code = header[pages:header.index("\n\n", pages)] + "\n"
    code += header[start:end] + header[scaled:header.index(" protected:", scaled)]
    cpp = tmp_path / "screen.cpp"
    cpp.write_text(HARNESS.replace("// CLASSIFIERS", code), encoding="utf-8")
    exe = tmp_path / ("screen.exe" if os.name == "nt" else "screen")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    include = ROOT / "include"
    mutex = ROOT / "src/core/mutex.cpp"
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        args = ["/nologo", "/std:c++20", "/W4", f"/I{include}", cpp, mutex, f"/Fe:{exe}"]
    else:
        args = ["-std=c++20", "-Wall", "-Wextra", f"-I{include}", cpp, mutex, "-o", exe]
    subprocess.run([cxx, *args], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([exe], cwd=tmp_path, check=True, timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_screen_texture(Path(directory))
