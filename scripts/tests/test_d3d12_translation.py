"""Exercise the D3D12 translation and root signature handoff without a GPU."""

import os
from pathlib import Path
import subprocess
import tempfile


def test_translation():
    root = Path(__file__).resolve().parents[2]
    shader = (root / "include/rex/graphics/d3d12/shader.h").read_text(encoding="utf-8")
    cache = (root / "src/graphics/d3d12/pipeline_cache.cpp").read_text(encoding="utf-8")

    def between(text, start, end):
        offset = text.index(start)
        return text[offset:text.index(end, offset)]

    harness = Path(__file__).with_suffix(".cpp.in").read_text(encoding="utf-8")
    snippets = {
        "PUBLICATION": between(shader, "bool IsTranslationPublished()", "void Disassemble"),
        "TRANSLATION_CHECKS": between(cache, "if (!use_async && !vertex_shader",
                                      "PipelineRuntimeDescription runtime_description;"),
        "LOOKUP": between(cache, "if (!for_placeholder)", "// Vertex shader."),
        "PREPARE": between(cache.split("bool PipelineCache::PrepareRuntimeDescriptionForQueuedCreation(",
                                       1)[1], "assert_not_null(pipeline);", "\n}"),
    }
    for key, value in snippets.items():
        harness = harness.replace("// PRODUCTION_" + key, value)

    translator = between(cache, "bool PipelineCache::TranslateAnalyzedShader(",
                         "bool PipelineCache::GetCurrentStateDescription(")
    assert translator.index("shader.SetSamplerBindingLayoutUserUID") < translator.rindex(
        "translation.PublishTranslation()")
    assert cache.count("PrepareRuntimeDescriptionForQueuedCreation(pipeline_to_create,") == 2

    compiler = os.environ.get("CXX", "cl" if os.name == "nt" else "c++")
    with tempfile.TemporaryDirectory(prefix="d3d12-translation-") as directory:
        source = Path(directory) / "translation.cpp"
        source.write_text(harness, encoding="utf-8")
        exe = Path(directory) / ("translation.exe" if os.name == "nt" else "translation")
        if Path(compiler).stem.lower() in ("cl", "clang-cl"):
            args = ["/nologo", "/std:c++20", "/EHsc", str(source), "/Fe" + str(exe)]
        else:
            args = ["-std=c++20", "-pthread", str(source), "-o", str(exe)]
        subprocess.run([compiler, *args], cwd=directory, timeout=60, check=True)
        subprocess.run([str(exe)], cwd=directory, timeout=10, check=True)


if __name__ == "__main__":
    test_translation()
