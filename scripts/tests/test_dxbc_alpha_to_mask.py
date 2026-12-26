"""Exercise the DXBC translator's 4x alpha-to-mask calls without a GPU."""

import os
from pathlib import Path
import subprocess
import tempfile


SOURCE = (Path(__file__).resolve().parents[2] /
          "src/graphics/pipeline/shader/dxbc_translator_om.cpp")

# Capture the translator's arguments and evaluate its threshold comparison on the CPU.
# ROV coverage is already in guest order. RTV writes SV_Coverage in Direct3D order.
HARNESS = r"""
#include <cstdio>

unsigned coverage(bool edram_rov_used_, float alpha, unsigned offset) {
  unsigned mask = 0;
  const unsigned temp_x_src = offset, coverage_temp = 0, coverage_temp_component = 0, temp = 0;
  auto CompletePixelShader_AlphaToMaskSample = [&](bool initialize, unsigned index, float base,
      unsigned dither, float scale, unsigned, unsigned, unsigned, unsigned) {
    if (initialize) mask = 0;
    if (alpha >= base - dither * scale) mask |= 1u << index;
  };
  // PRODUCTION_4X
  return mask;
}

int main() {
  // In guest order the samples enter in sequence BL, TR, TL, BR (registers.h).
  // Host bit 0 of the sample index is X, bit 1 is Y (4x -> 1x EDRAM transfer).
  constexpr unsigned guest[] = {0, 2, 6, 7, 15};
  constexpr unsigned host[] = {0, 4, 6, 7, 15};
  for (unsigned offset = 0; offset < 4; ++offset) {
    for (unsigned step = 0; step <= 32; ++step) {
      // Hit every sixteenth and the midpoint of each interval.
      float alpha = step / 32.0f;
      unsigned count = (step + 2 * offset) / 8;
      unsigned rtv = coverage(false, alpha, offset);
      unsigned rov = coverage(true, alpha, offset);
      if (rtv != host[count] || rov != guest[count]) {
        std::fprintf(stderr, "alpha %g offset %u: RTV %x expected %x, ROV %x expected %x\n",
                     alpha, offset, rtv, host[count], rov, guest[count]);
        return 1;
      }
    }
  }
}
"""


def test_dxbc_4x_coverage(tmp_path):
    source = SOURCE.read_text(encoding="utf-8")
    function = source.index("void DxbcShaderTranslator::CompletePixelShader_AlphaToMask()")
    start = source.index("// 4x MSAA.", function)
    end = source.index("a_.OpElse();", start)
    cpp = tmp_path / "coverage.cpp"
    cpp.write_text(HARNESS.replace("// PRODUCTION_4X", source[start:end]), encoding="utf-8")
    exe = tmp_path / ("coverage.exe" if os.name == "nt" else "coverage")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        args = ["/nologo", "/std:c++20", "/W4", cpp, f"/Fe:{exe}"]
    else:
        args = ["-std=c++20", "-Wall", "-Wextra", cpp, "-o", exe]
    subprocess.run([cxx, *args], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([exe], cwd=tmp_path, check=True, timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test_dxbc_4x_coverage(Path(directory))
