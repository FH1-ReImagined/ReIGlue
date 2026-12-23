"""Source checks for FORZA_TEST_A2M (patch 1570, FH1 #1235).

The switch only means anything in the game, so these checks read the sources: it is read once by
each command processor (Direct3D 12 in SetupContext, Vulkan with its 0681 test aids); the pointer
the draws test is set there and cleared at shutdown, nowhere else; each renderer tests it once
where it sets the alpha-to-mask system constant, after the value is made from RB_COLORCONTROL and
before it is compared with the current one, and once at the swap for the 10 s line; off, those
tests are all there is. Also: the frame trace's draw line keeps its fields and ends with
RB_COLORCONTROL, RB_BLENDCONTROL0 and RB_ALPHA_REF.

Run with: python -m pytest scripts/tests/test_test_a2m_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
HEADER = SRC / "graphics/fh1_test_a2m.h"
D3D12 = SRC / "graphics/d3d12/command_processor.cpp"
VULKAN = SRC / "graphics/vulkan/command_processor.cpp"
COMMON = SRC / "graphics/command_processor.cpp"
TEST = REPO_ROOT / "tests/fh1_test_a2m_test.cpp"
TESTS_CMAKE = REPO_ROOT / "tests/CMakeLists.txt"

TEST_ACTIVE = "if(fh1_test_a2m::Watch*consta2m=fh1_test_a2m::active)[[unlikely]]{"
# Where each command processor may touch the pointer besides the draw.
PLACES = {
    D3D12: ["boolD3D12CommandProcessor::SetupContext()", "voidD3D12CommandProcessor::ShutdownContext()",
            "voidD3D12CommandProcessor::IssueSwap("],
    VULKAN: ["voidVulkanCommandProcessor::Fh1TestAidsSetup()",
             "voidVulkanCommandProcessor::Fh1TestAidsShutdown()"],
}


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def code(path: Path) -> str:
    """The file without comments and whitespace."""
    text = re.sub(r"/\*.*?\*/", "", read(path), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"\s+", "", text)


def body(flat: str, signature: str) -> str:
    """The body of the function whose (whitespace-free) signature starts with `signature`."""
    start = flat.index(signature)
    index = flat.index("{", start)
    depth = 0
    for end in range(index, len(flat)):
        depth += {"{": 1, "}": -1}.get(flat[end], 0)
        if depth == 0:
            return flat[index : end + 1]
    raise AssertionError(signature)


def block_after(flat: str, marker: str) -> str:
    """The braces' contents that start at the end of `marker` (which ends with "{")."""
    index = flat.index(marker) + len(marker) - 1
    depth = 0
    for end in range(index, len(flat)):
        depth += {"{": 1, "}": -1}.get(flat[end], 0)
        if depth == 0:
            return flat[index : end + 1]
    raise AssertionError(marker)


def sources():
    for path in SRC.rglob("*"):
        if path.suffix in (".cpp", ".h", ".hpp", ".inl", ".mm"):
            yield path


def test_the_switch_is_read_once_by_each_command_processor():
    readers = {p for p in sources() if '"FORZA_TEST_A2M"' in read(p)}
    assert readers == {D3D12, VULKAN}
    for path in (D3D12, VULKAN):
        assert code(path).count('std::getenv("FORZA_TEST_A2M")') == 1, path
    d3d12_setup = body(code(D3D12), "boolD3D12CommandProcessor::SetupContext()")
    assert 'std::getenv("FORZA_TEST_A2M")' in d3d12_setup
    vulkan_setup = body(code(VULKAN), "voidVulkanCommandProcessor::Fh1TestAidsSetup()")
    assert 'std::getenv("FORZA_TEST_A2M")' in vulkan_setup
    # Vulkan: one of the test aids, so the aids exist (and their swap runs) when only it is set.
    assert "if(!live&&!dump&&!ceiling&&!a2m)return;" in vulkan_setup
    assert vulkan_setup.index("if(!live&&!dump&&!ceiling&&!a2m)return;") < vulkan_setup.index(
        "fh1_test_a2m::active=aids->a2m.get();")


def test_only_log_off_and_nodither_turn_it_on():
    for path, setup in ((D3D12, "boolD3D12CommandProcessor::SetupContext()"),
                        (VULKAN, "voidVulkanCommandProcessor::Fh1TestAidsSetup()")):
        flat = body(code(path), setup)
        assert "fh1_test_a2m::Parse(a2m_value,&a2m_mode)" in flat, path
        assert "fh1_test_a2m::Parsed::kSet" in flat and "fh1_test_a2m::Parsed::kJunk" in flat
        assert "REXGPU_WARN(\"{}\",fh1_test_a2m::Watch::StartLine(a2m_mode));" in flat
        assert "onlylog,offornodithertu" in flat.replace("\"", "")
    parse = body(code(HEADER), "inlineParsedParse(constchar*value,Mode*mode)")
    for value in ('"log"', '"off"', '"nodither"'):
        assert value in parse
    assert "if(!value||!*value)returnParsed::kUnset;" in parse


def test_the_pointer_is_set_and_cleared_only_by_the_command_processors():
    writes = {}
    for path in sources():
        n = len(re.findall(r"fh1_test_a2m::active=", code(path)))
        if n:
            writes[path] = n
    assert writes == {D3D12: 2, VULKAN: 2}
    d3d12 = code(D3D12)
    assert "fh1_test_a2m::active=newfh1_test_a2m::Watch(" in body(
        d3d12, "boolD3D12CommandProcessor::SetupContext()")
    shutdown = body(d3d12, "voidD3D12CommandProcessor::ShutdownContext()")
    assert "deletefh1_test_a2m::active;fh1_test_a2m::active=nullptr;" in shutdown
    vulkan_shutdown = body(code(VULKAN), "voidVulkanCommandProcessor::Fh1TestAidsShutdown()")
    assert "fh1_test_a2m::active=nullptr;" in block_after(vulkan_shutdown, "if(a.a2m){")
    assert "inlineWatch*active=nullptr;" in code(HEADER)


def test_the_draw_tests_it_once_where_the_constant_is_set():
    for path, name in ((D3D12, "voidD3D12CommandProcessor::UpdateSystemConstantValues("),
                       (VULKAN, "voidVulkanCommandProcessor::UpdateSystemConstantValues(")):
        flat = code(path)
        update = body(flat, name)
        assert update.count(TEST_ACTIVE) == 1, path
        made = update.index("uint32_talpha_to_mask=rb_colorcontrol.alpha_to_mask_enable?")
        at = update.index(TEST_ACTIVE)
        compared = update.index("dirty|=system_constants_.alpha_to_mask!=alpha_to_mask;")
        assert made < at < compared, path
        block = block_after(update, TEST_ACTIVE)
        # Only draws with alpha to mask on are logged or changed.
        assert block.startswith("{if(alpha_to_mask){"), path
        assert "alpha_to_mask=a2m->Draw(a2m_facts,alpha_to_mask,frame_current_,&a2m_line);" in block
        for field in ("pixel_shader", "vertex_shader", "writes_color0", "colorcontrol", "color_mask",
                      "depthcontrol", "blendcontrol0", "alpha_ref", "surface_info", "color_info",
                      "edram_mode", "host_pixel_shader"):
            assert f"a2m_facts.{field}=" in block, (path, field)
        # The host pixel shader is decided again with the draw's own calls (IssueDraw's rule).
        assert ("draw_util::IsRasterizationPotentiallyDone(regs,primitive_polygonal)&&"
                "a2m_edram_mode==xenos::EdramMode::kColorDepth&&a2m_ps->is_ucode_analyzed()&&"
                "draw_util::IsPixelShaderNeededWithRasterization(*a2m_ps,regs)") in block, path
        # Nowhere else in the file is it touched: the draw, the swap, setup and shutdown.
        rest = flat
        for function in PLACES[path] + [name]:
            rest = rest.replace(body(flat, function), "")
        assert "fh1_test_a2m::active" not in rest, path


def test_the_count_line_at_the_swap():
    d3d12 = code(D3D12)
    swap = body(d3d12, "voidD3D12CommandProcessor::IssueSwap(")
    assert swap.count(TEST_ACTIVE) == 1
    assert "a2m->TakeLines(fh1_test_a2m::NowMs(),&a2m_lines)" in block_after(swap, TEST_ACTIVE)
    vulkan = code(VULKAN)
    aids_swap = body(vulkan, "voidVulkanCommandProcessor::Fh1TestAidsSwap()")
    assert "a.a2m->TakeLines(fh1_test_a2m::NowMs(),&a2m_lines)" in block_after(aids_swap, "if(a.a2m){")
    # The test aids' swap itself runs only while one of their switches is set (0681).
    assert "if(fh1_test_aids_)[[unlikely]]{Fh1TestAidsSwap();}" in vulkan


def test_only_the_command_processors_and_the_test_use_it():
    users = {p for p in sources() if "fh1_test_a2m" in read(p)} - {HEADER}
    assert users == {D3D12, VULKAN}
    assert '#include "../src/graphics/fh1_test_a2m.h"' in read(TEST)


def test_the_frame_trace_appends_the_three_registers():
    text = read(COMMON)
    start = text.index("if (fh1_frame_trace::file && !record_split_) {")
    fmt_part = text[start : text.index("fh1_frame_trace::draws++", start)]
    fmt = "".join(re.findall(r'"([^"]*)"', fmt_part))
    keys = [token.split("=")[0] for token in fmt.split()]
    # The existing fields in their order, then the three new ones at the end.
    assert keys == ["D", "%u", "prim", "n", "src", "vs", "ps", "surf", "mode", "c0", "c1", "c2",
                    "c3", "mask", "depth", "dctl", "vte", "vp", "woff", "wsc", "ssc", "sc", "copy",
                    "dest", "dpitch", "dinfo", "binsel", "binmask", "tf0", "dma", "cc", "bc",
                    "aref"]
    assert fmt.endswith("cc=%08X bc=%08X aref=%08X\\n")
    flat = code(COMMON)
    trace = block_after(flat, "if(fh1_frame_trace::file&&!record_split_){")
    assert trace.rstrip("}").endswith(
        "r[XE_GPU_REG_RB_COLORCONTROL],r[XE_GPU_REG_RB_BLENDCONTROL0],r[XE_GPU_REG_RB_ALPHA_REF]);")


def test_the_unit_test_is_registered():
    cmake = read(TESTS_CMAKE)
    assert "add_executable(fh1_test_a2m_test fh1_test_a2m_test.cpp)" in cmake
    assert "add_test(NAME fh1.test_a2m COMMAND fh1_test_a2m_test)" in cmake
