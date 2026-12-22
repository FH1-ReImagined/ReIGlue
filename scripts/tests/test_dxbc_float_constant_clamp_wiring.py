"""Source checks for the clamp of relative float constant reads (patch 1480, FH1 #1093).

tests/dxbc_float_constant_clamp_test.cpp translates microcode with the real DXBC translator and
tests/fh1_float_constant_index_test.cpp covers the index rules. These checks tie the sources
together: the switch is defined once and read once (when a translator is made), the clamp is
only on the relative float constant read, and the 256 constants of the rules are the ones the
shader analysis gives a relative shader and the Direct3D 12 renderer uploads for it.

Run with: python -m pytest scripts/tests/test_dxbc_float_constant_clamp_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
HEADER = REPO_ROOT / "include/rex/graphics/pipeline/shader/fh1_float_constant_index.h"
TRANSLATOR = REPO_ROOT / "src/graphics/pipeline/shader/dxbc_translator.cpp"
ANALYSIS = REPO_ROOT / "src/graphics/pipeline/shader/translator.cpp"
D3D12 = REPO_ROOT / "src/graphics/d3d12/command_processor.cpp"
CVAR = "d3d12_float_constant_index_clamp"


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


def test_switch_defined_once_and_read_in_the_constructor():
    definitions = []
    reads = []
    for path in (REPO_ROOT / "src").rglob("*.cpp"):
        text = read(path)
        if re.search(rf"REXCVAR_DEFINE_\w+\(\s*{CVAR}\b", text):
            definitions.append(path)
        reads += [path] * len(re.findall(rf"REXCVAR_GET\(\s*{CVAR}\s*\)", text))
    assert definitions == [TRANSLATOR]
    assert reads == [TRANSLATOR]
    source = read(TRANSLATOR)
    definition = source[source.index(f"REXCVAR_DEFINE_BOOL({CVAR}"):]
    definition = definition[:definition.index(";")]
    assert f"REXCVAR_DEFINE_BOOL({CVAR}, true," in definition, "the clamp must be the default"
    assert "kRequiresRestart" in definition
    constructor = function_body(source, "DxbcShaderTranslator::DxbcShaderTranslator(")
    assert f"float_constant_index_clamp_ = REXCVAR_GET({CVAR});" in constructor


def test_clamp_only_on_the_relative_float_constant_read():
    body = function_body(read(TRANSLATOR), "dxbc::Src DxbcShaderTranslator::LoadOperand(")
    constant_case = body[body.index("case InstructionStorageSource::kConstantFloat:"):]
    constant_case = constant_case[:constant_case.index("default:")]
    absolute, relative = constant_case.split("} else {", 1)
    assert "kAbsolute" in absolute and "GetPackedFloatConstantIndex" in absolute
    assert "float_constant_index_clamp_" not in absolute
    assert "if (float_constant_index_clamp_)" in relative
    for needle in ("OpIMax", "ClampLow(constant_number)", "OpIMin",
                   "ClampHigh(constant_number, constant_count)",
                   "dxbc::Index(index_temp, 0, constant_number)", "temp_pushed_out = true"):
        assert needle in relative, needle
    assert relative.index("OpIMax") < relative.index("OpIMin")
    # Nowhere else in the translators.
    for path in (REPO_ROOT / "src/graphics/pipeline/shader").glob("dxbc_translator*.cpp"):
        text = read(path)
        expected = 1 if path == TRANSLATOR else 0
        assert text.count("fh1_float_constant_index::ClampLow") == expected, path.name


def test_relative_shaders_get_the_256_constants_of_the_rules():
    header = read(HEADER)
    assert "inline constexpr uint32_t kRelativeCount = 256;" in header
    analysis = read(ANALYSIS)
    dynamic = analysis[analysis.index("if (constant_register_map_.float_dynamic_addressing) {"):]
    dynamic = dynamic[:dynamic.index("} else {")]
    assert "constant_register_map_.float_count = 256;" in dynamic
    # The Direct3D 12 renderer uploads float_count constants for each stage (unchanged by 1480).
    d3d12 = read(D3D12)
    for stage in ("vertex", "pixel"):
        assert (f"sizeof(float) * 4 * std::max(float_constant_count_{stage}, uint32_t(1))"
                in d3d12), stage
