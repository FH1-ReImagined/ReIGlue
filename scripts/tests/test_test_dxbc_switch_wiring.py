"""Source checks for the DXBC control-flow form (patch 1830) and FORZA_TEST_DXBC_SWITCH (1600, FH1 #1235).

The switch only means anything in the game, so these checks read the sources: it is read once, at the
start of the Direct3D 12 command processor's SetupContext (before any guest shader can be translated);
the pointer the translator tests is set there and nowhere else; the translator's one place that picks
the control-flow form hands the card, the setting and the pointer to fh1_dxbc_form::Decide (the rule,
tests/fh1_dxbc_form_test.cpp), and its line comes from the main loop's start; off, that is all there is
(nothing per draw, nothing on Vulkan). One line at every start says which form is in use and why.

Run with: python -m pytest scripts/tests/test_test_dxbc_switch_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
HEADER = SRC / "graphics/fh1_test_dxbc_switch.h"
FORM = SRC / "graphics/fh1_dxbc_form.h"
D3D12 = SRC / "graphics/d3d12/command_processor.cpp"
TRANSLATOR = SRC / "graphics/pipeline/shader/dxbc_translator.cpp"
TEST = REPO_ROOT / "tests/fh1_test_dxbc_switch_test.cpp"
FORM_TEST = REPO_ROOT / "tests/fh1_dxbc_form_test.cpp"
TESTS_CMAKE = REPO_ROOT / "tests/CMakeLists.txt"

TEST_ACTIVE = (
    "if(constfh1_test_dxbc_switch::Choice*consttest=fh1_test_dxbc_switch::active)[[unlikely]]{"
)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def code(path: Path) -> str:
    """The file without comments and whitespace."""
    text = re.sub(r"/\*.*?\*/", "", read(path), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"\s+", "", text)


def body(flat: str, signature: str) -> str:
    start = flat.index(signature)
    index = flat.index("{", start)
    depth = 0
    for end in range(index, len(flat)):
        depth += {"{": 1, "}": -1}.get(flat[end], 0)
        if depth == 0:
            return flat[index : end + 1]
    raise AssertionError(signature)


def sources():
    for path in SRC.rglob("*"):
        if path.suffix in (".cpp", ".h", ".hpp", ".inl", ".mm"):
            yield path


def test_read_once_at_the_start_of_setup_context():
    readers = {p for p in sources() if '"FORZA_TEST_DXBC_SWITCH"' in read(p)}
    assert readers == {D3D12}
    flat = code(D3D12)
    assert flat.count('std::getenv("FORZA_TEST_DXBC_SWITCH")') == 1
    setup = body(flat, "boolD3D12CommandProcessor::SetupContext()")
    at = setup.index('std::getenv("FORZA_TEST_DXBC_SWITCH")')
    # Before the base context and everything that could translate a guest shader.
    assert at < setup.index("CommandProcessor::SetupContext()")
    assert "fh1_test_dxbc_switch::Parse(dxbc_switch_value,&dxbc_switch_choice)" in setup
    assert "fh1_test_dxbc_switch::active=&fh1_test_dxbc_switch::storage;" in setup


def test_one_line_at_every_start_says_the_form_and_why():
    flat = code(D3D12)
    assert flat.count("fh1_dxbc_form::") == 1
    setup = body(flat, "boolD3D12CommandProcessor::SetupContext()")
    line = setup.index(
        "conststd::stringform_line=fh1_dxbc_form::StartLine("
        "uint32_t(GetD3D12Provider().GetAdapterVendorID()),REXCVAR_GET(dxbc_switch),"
        "fh1_test_dxbc_switch::active);"
    )
    # After the test aid is read, so the line knows it, and before anything is translated.
    assert setup.index("fh1_test_dxbc_switch::active=&") < line
    assert line < setup.index("CommandProcessor::SetupContext()")
    # Written on both sides of the only condition, so on every card.
    assert (
        'if(fh1_test_dxbc_switch::active){REXGPU_WARN("{}",form_line);}'
        'else{REXGPU_INFO("{}",form_line);}'
    ) in setup


def test_the_pointer_is_set_only_there():
    writes = {}
    for path in sources():
        n = len(re.findall(r"fh1_test_dxbc_switch::active=", code(path)))
        if n:
            writes[path] = n
    assert writes == {D3D12: 1}
    assert "inlineconstChoice*active=nullptr;" in code(HEADER)


def test_the_translator_picks_the_form_with_the_rule():
    flat = code(TRANSLATOR)
    pick = body(flat, "boolDxbcShaderTranslator::UseSwitchForControlFlow()const")
    # Nothing but the rule: no condition of its own beside it.
    assert pick == (
        "{constfh1_test_dxbc_switch::Choice*consttest=fh1_test_dxbc_switch::active;"
        "returnfh1_dxbc_form::Decide(uint32_t(vendor_id_),REXCVAR_GET(dxbc_switch),test,"
        "test?current_shader().ucode_data_hash():0).with_switch;}"
    )
    assert flat.count("fh1_dxbc_form::Decide(") == 1
    # The rule's vendor IDs are the provider's.
    for vendor in ("Intel", "Nvidia"):
        assert (
            f"static_assert(fh1_dxbc_form::kVendor{vendor}=="
            f"uint32_t(ui::GraphicsProvider::GpuVendorID::k{vendor}));"
        ) in flat
    # The test aid's only other use: the line at the main loop's start, for the listed shaders.
    assert flat.count("fh1_test_dxbc_switch::active") == 2
    loop = flat.index("a_.OpLoop();if(UseSwitchForControlFlow())")
    line = flat.index("fh1_test_dxbc_switch::TranslationLine(")
    assert line < loop
    assert flat.rfind(TEST_ACTIVE, 0, line) > flat.index("boolDxbcShaderTranslator::UseSwitchForControlFlow()")


def test_the_setting_is_read_only_where_the_form_is_picked():
    # A second read of dxbc_switch anywhere in the translator would give a listed shader a mixed form.
    translators = sorted((SRC / "graphics/pipeline/shader").glob("dxbc_translator*.cpp"))
    assert TRANSLATOR in translators
    reads = {p: code(p).count("REXCVAR_GET(dxbc_switch)") for p in translators}
    assert sum(reads.values()) == 1, reads
    pick = body(code(TRANSLATOR), "boolDxbcShaderTranslator::UseSwitchForControlFlow()const")
    assert pick.count("REXCVAR_GET(dxbc_switch)") == 1


def test_only_the_translator_and_d3d12_use_it():
    users = {p for p in sources() if "fh1_test_dxbc_switch" in read(p)} - {HEADER}
    assert users == {D3D12, TRANSLATOR, FORM}
    users = {p for p in sources() if "fh1_dxbc_form" in code(p)} - {FORM}
    assert users == {D3D12, TRANSLATOR}


def test_the_unit_tests_are_registered():
    cmake = read(TESTS_CMAKE)
    assert "add_executable(fh1_test_dxbc_switch_test fh1_test_dxbc_switch_test.cpp)" in cmake
    assert "add_test(NAME fh1.test_dxbc_switch COMMAND fh1_test_dxbc_switch_test)" in cmake
    assert '#include "../src/graphics/fh1_test_dxbc_switch.h"' in read(TEST)
    assert "add_executable(fh1_dxbc_form_test fh1_dxbc_form_test.cpp)" in cmake
    assert "add_test(NAME fh1.dxbc_form COMMAND fh1_dxbc_form_test)" in cmake
    assert '#include "../src/graphics/fh1_dxbc_form.h"' in read(FORM_TEST)


def test_no_translation_is_stored_or_reused():
    # A start after an update must not take a switch-form result of an older version. The Direct3D 12
    # storage holds guest microcode and pipeline descriptions only; whoever stores host shaders or
    # driver blobs has to key them by the form, and then change this test.
    cache = code(SRC / "graphics/d3d12/pipeline_cache.cpp")
    writer = body(cache, "voidPipelineCache::StorageWriteThread()")
    assert re.findall(r"fwrite\((.*?),", writer) == [
        "&shader_header",
        "ucode_guest_endian.data()",
        "&pipeline_description",
    ]
    d3d12 = [p for p in sources() if "d3d12" in p.parts]
    assert d3d12
    for path in d3d12:
        text = code(path)
        for name in ("GetCachedBlob(", "ID3D12PipelineLibrary", "CreatePipelineLibrary(", "CreateShaderCacheSession("):
            assert name not in text, (path, name)
