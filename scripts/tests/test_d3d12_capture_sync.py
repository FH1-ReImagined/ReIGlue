"""Compile the D3D12 draw and scheduling decisions against a CPU-only pipeline cache.

Run with a C++ compiler on PATH (on Windows, use a developer command prompt):
    python scripts/tests/test_d3d12_capture_sync.py
"""

import os
from pathlib import Path
import subprocess
import tempfile

D3D12 = Path(__file__).resolve().parents[2] / "src/graphics/d3d12"


def test_capture_sync():
    cache = (D3D12 / "pipeline_cache.cpp").read_text(encoding="utf-8")
    configure = cache[cache.index("bool PipelineCache::ConfigurePipeline("):]
    policy = configure.split("assert_not_null(root_signature_out);", 1)[1].split(
        "// Ensure shaders are translated", 1)[0]
    selection = configure[configure.index("auto select_pipeline ="):configure.index(
        "if (current_pipeline_ != nullptr")]
    for name in ("current_pipeline_", "found_pipeline", "new_pipeline"):
        assert f"return select_pipeline({name});" in configure
    processor = (D3D12 / "command_processor.cpp").read_text(encoding="utf-8")
    draw = processor[processor.index("bool D3D12CommandProcessor::IssueDraw("):]
    draw = draw[draw.index("void* pipeline_handle;"):draw.index("// Update the textures")]
    harness = Path(__file__).with_suffix(".cpp.in").read_text(encoding="utf-8")
    harness = harness.replace("// PRODUCTION_POLICY", policy).replace("// PRODUCTION_DRAW", draw)
    harness = harness.replace("// PRODUCTION_SELECTION", selection)

    compiler = os.environ.get("CXX", "cl" if os.name == "nt" else "c++")
    with tempfile.TemporaryDirectory(prefix="d3d12-capture-") as directory:
        source = Path(directory) / "capture.cpp"
        source.write_text(harness, encoding="utf-8")
        if Path(compiler).stem.lower() in ("cl", "clang-cl"):
            args = ["/nologo", "/std:c++20", "/Zs", "/W4", str(source)]
        else:
            args = ["-std=c++20", "-Wall", "-Wextra", "-fsyntax-only", str(source)]
        subprocess.run([compiler, *args], cwd=directory, timeout=60, check=True)


def test_submission_drains_before_reading_worker_flush_flag():
    # A worker can finish a shader while the processor is draining the creation queue.
    cache = (D3D12 / "pipeline_cache.cpp").read_text(encoding="utf-8")
    end = cache.split("void PipelineCache::EndSubmission() {", 1)[1].split("\n}", 1)[0]
    end = "\n".join(line.split("//", 1)[0] for line in end.splitlines())
    assert end.index("FinishPipelineCreation();") < end.index("shader_storage_file_flush_needed_")


if __name__ == "__main__":
    test_capture_sync()
    test_submission_drains_before_reading_worker_flush_flag()
