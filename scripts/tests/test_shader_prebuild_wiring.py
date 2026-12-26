"""Source checks for the shader prebuild run (patch 1300, FH1 #1074).

tests/shader_prebuild_test.cpp covers rex/graphics/shader_prebuild.h. The Direct3D 12 command
processor only builds on Windows, so these checks read the sources instead: the cvar is defined
once for every backend, both backends log the same done line, and Direct3D 12 has its exit block
and its store_shaders refusal in place.

Run with: python -m pytest scripts/tests/test_shader_prebuild_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
HEADER = REPO_ROOT / "include/rex/graphics/shader_prebuild.h"
COMMON = REPO_ROOT / "src/graphics/command_processor.cpp"
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"
D3D12 = REPO_ROOT / "src/graphics/d3d12/command_processor.cpp"

# The launcher (FH1 launcher/forza_launcher/shader_prebuild.py) takes a run as done on a log line
# containing this and exit code 0.
LAUNCHER_DONE_LINE = "SHADER_PREBUILD: complete"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    open_brace = source.index("{", start)
    depth = 0
    for index in range(open_brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace + 1:index]
    raise AssertionError(f"unbalanced braces after {signature}")


def complete_line() -> str:
    match = re.search(r'kShaderPrebuildCompleteLine\[\]\s*=\s*"([^"]*)"', read(HEADER))
    assert match, "kShaderPrebuildCompleteLine not found in shader_prebuild.h"
    return match.group(1)


def in_order(text: str, *needles: str) -> None:
    position = 0
    for needle in needles:
        found = text.find(needle, position)
        assert found >= 0, f"{needle!r} missing, or out of order"
        position = found + len(needle)


def test_cvar_defined_once_for_every_backend():
    definitions = []
    for path in (REPO_ROOT / "src").rglob("*.cpp"):
        for line in read(path).splitlines():
            if re.match(r"\s*REXCVAR_DEFINE_\w+\(\s*shader_prebuild_only\b", line):
                definitions.append(path.relative_to(REPO_ROOT).as_posix())
    assert definitions == ["src/graphics/command_processor.cpp"]
    assert "REXCVAR_DECLARE(bool, shader_prebuild_only);" in read(
        REPO_ROOT / "include/rex/graphics/flags.h")


def test_done_line_is_the_launchers_and_vulkans():
    line = complete_line()
    assert LAUNCHER_DONE_LINE in line
    vulkan = function_body(read(VULKAN), "void VulkanCommandProcessor::InitializeShaderStorage(")
    assert f'REXGPU_INFO("{line}");' in vulkan


def test_d3d12_ends_the_prebuild_run():
    body = function_body(read(D3D12), "void D3D12CommandProcessor::InitializeShaderStorage(")
    in_order(
        body,
        "pipeline_cache_->InitializeShaderStorage(",
        "if (REXCVAR_GET(shader_prebuild_only)) {",
        "pipeline_cache_->EndSubmission();",
        'REXGPU_INFO("{}", kShaderPrebuildCompleteLine);',
        "rex::FlushLogging();",
        "std::_Exit(0);",
    )


def test_d3d12_refuses_a_prebuild_run_without_storage():
    body = function_body(read(D3D12), "bool D3D12CommandProcessor::SetupContext(")
    in_order(
        body,
        "DecideShaderPrebuildStart(REXCVAR_GET(shader_prebuild_only), REXCVAR_GET(store_shaders))",
        "ShaderPrebuildStart::kRefuseNoStorage",
        'REXGPU_ERROR("{}", kShaderPrebuildNoStorageLine);',
        "std::_Exit(kShaderPrebuildRefusedExitCode);",
        "CommandProcessor::SetupContext()",
    )
