"""Run the production native HUD switch on synthetic Xenos fetches, without Vulkan or a game."""

import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]


def test_save_capture():
    source = (ROOT / "src/graphics/vulkan/command_processor.cpp").read_text(encoding="utf-8")
    draw = source.index("bool VulkanCommandProcessor::IssueDraw(")
    start = source.index("const bool front_buffer =", draw)
    end = source.index("// Shader translations and render passes", start)
    block = source[start:end].rstrip().removesuffix("}")
    texture = ROOT / "src/graphics/pipeline/texture"
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        (work / "draw.inc").write_text(block, encoding="utf-8")
        main = work / "save_capture.cpp"
        main.write_bytes(Path(__file__).with_suffix(".cpp.in").read_bytes())
        files = [main, texture / "util.cpp", texture / "info_formats.cpp"]
        if os.name == "nt":
            exe = work / "capture.exe"
            command = [os.environ.get("CXX", "clang-cl"), "/std:c++latest", "/EHsc", "/DNDEBUG",
                       "/DREX_INLINE_BIT_SCANS",
                       f"/I{ROOT / 'include'}", *files, f"/Fe:{exe}"]
        else:
            exe = work / "capture"
            command = [os.environ.get("CXX", "c++"), "-std=c++23", "-DNDEBUG", "-DREX_INLINE_BIT_SCANS",
                       "-I", ROOT / "include", *files, "-o", exe]
        subprocess.run(command, cwd=work, check=True, timeout=90)
        subprocess.run([exe], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    test_save_capture()
