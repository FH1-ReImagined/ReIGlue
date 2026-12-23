"""Source checks for FORZA_TEST_SHADOW_CEILING (patch 1550, FH1 #1233).

The switch only means anything in the game, so these checks read the sources: it is read once,
where the Vulkan command processor sets up its test aids; the pointer the two places test is set
there and cleared at shutdown, nowhere else; the resolve and the texture load each test it once,
the resolve before any dump, copy or invalidation and the load before it is queued; off, those two
tests are all there is (nothing per draw, no log line, nothing on Direct3D 12).

Run with: python -m pytest scripts/tests/test_shadow_ceiling_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
HEADER = SRC / "graphics/fh1_shadow_ceiling.h"
VULKAN = SRC / "graphics/vulkan/command_processor.cpp"
VULKAN_RT = SRC / "graphics/vulkan/render_target_cache.cpp"
TEXTURES = SRC / "graphics/pipeline/texture/cache.cpp"
TEST = REPO_ROOT / "tests/fh1_shadow_ceiling_test.cpp"
TEXTURES_HEADER = REPO_ROOT / "include/rex/graphics/pipeline/texture/cache.h"
TESTS_CMAKE = REPO_ROOT / "tests/CMakeLists.txt"

TEST_ACTIVE = (
    "if(fh1_shadow_ceiling::Ceiling*constceiling=fh1_shadow_ceiling::active)[[unlikely]]{"
)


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


def test_the_switch_is_read_once_in_the_test_aids_setup():
    readers = [p for p in sources() if '"FORZA_TEST_SHADOW_CEILING"' in read(p)]
    assert readers == [VULKAN]
    flat = code(VULKAN)
    assert flat.count('std::getenv("FORZA_TEST_SHADOW_CEILING")') == 1
    setup = body(flat, "voidVulkanCommandProcessor::Fh1TestAidsSetup()")
    assert 'std::getenv("FORZA_TEST_SHADOW_CEILING")' in setup
    # Only "1" turns it on (the 0681 aids' rule), and only then is the state made.
    assert "constboolceiling=ta::ParseOn(ceiling_value);" in setup
    made = block_after(setup, "if(ceiling){")
    assert "aids->ceiling=std::make_unique<fh1_shadow_ceiling::Ceiling>();" in made
    assert "fh1_shadow_ceiling::active=aids->ceiling.get();" in made
    assert "REXGPU_WARN(" in made
    assert setup.index("if(!live&&!dump&&!ceiling&&!a2m)return;") < setup.index("if(ceiling){")


def test_the_pointer_is_set_and_cleared_only_by_the_command_processor():
    writes = {}
    for path in sources():
        flat = code(path)
        n = len(re.findall(r"fh1_shadow_ceiling::active=", flat))
        if n:
            writes[path] = n
    assert writes == {VULKAN: 2}
    flat = code(VULKAN)
    shutdown = body(flat, "voidVulkanCommandProcessor::Fh1TestAidsShutdown()")
    assert "fh1_shadow_ceiling::active=nullptr;" in block_after(shutdown, "if(a.ceiling){")
    # The header's own definition starts null.
    assert "inlineCeiling*active=nullptr;" in code(HEADER)


def test_only_the_two_places_and_the_test_aids_use_it():
    users = {p for p in sources() if "fh1_shadow_ceiling" in read(p)} - {HEADER}
    assert users == {VULKAN, VULKAN_RT, TEXTURES}
    for path in (VULKAN_RT, TEXTURES):
        flat = code(path)
        assert flat.count("fh1_shadow_ceiling::active") == 1, path
        assert flat.count(TEST_ACTIVE) == 1, path
    # The command processor only sets and clears it (in its test aids' setup and shutdown):
    # nothing in its draw path reads it, and Direct3D 12 never mentions it.
    flat = code(VULKAN)
    assert flat.count("fh1_shadow_ceiling::active") == 2
    assert "fh1_shadow_ceiling::active" not in body(flat, "boolVulkanCommandProcessor::IssueDraw(")


def test_the_resolve_does_nothing_before_any_dump_copy_or_invalidation():
    resolve = body(code(VULKAN_RT), "boolVulkanRenderTargetCache::Resolve(")
    at = resolve.index(TEST_ACTIVE)
    # After the scene surface's own resolves, before the copy's first step.
    assert resolve.index("fh1_scene_surface_->TakesResolve(resolve_info)") < at
    for later in ("TryResolveCopyDirectly(", "DumpRenderTargets(", "MarkRangeAsResolved(",
                  "CmdVkDispatch(", "PerformTransfersAndResolveClears("):
        assert at < resolve.index(later), later
    block = block_after(resolve, TEST_ACTIVE)
    assert block.endswith("if(ceiling->Resolve(facts)){returntrue;}}")
    # Nothing written: the caller's written range stays the 0 it was set to.
    assert resolve.index("written_length_out=0;") < at
    assert "written_" not in block
    # The destination's registers as the guest set them: GetResolveInfo makes a depth copy's
    # format k_24_8, so the rule (k_8_8_8_8, Direct3D's depth copy format) reads the register.
    assert "facts.dest_format=uint32_t(register_file().Get<reg::RB_COPY_DEST_INFO>().copy_dest_format);" in block
    assert "resolve_info.copy_dest_info" not in block
    for field in ("copies_depth", "clears", "depth_format", "msaa_samples", "dest_format",
                  "dest_pitch", "dest_height", "dest_base", "copy_length", "scaled"):
        assert f"facts.{field}=" in block, field


def test_the_load_is_left_out_before_it_is_queued():
    prepare = body(code(TEXTURES), "boolTextureCache::PrepareTextureLoad(")
    at = prepare.index(TEST_ACTIVE)
    # After the out-of-date checks (and VR's), before the load is handed back.
    assert prepare.index("if(!base_outdated&&!mips_outdated){returnfalse;}") < at
    assert prepare.index("shared_memory().fh1_keep_uploaded()") < at
    assert at < prepare.index("pending_load_out.texture=&texture;")
    block = block_after(prepare, TEST_ACTIVE)
    # Only a texture object that has had its own load, once its map's resolves are skipped, and
    # only while its memory is still valid (MakeUpToDateAndWatch refuses a range the CPU wrote):
    # then it is up to date and not loaded.
    assert "constintmap=fh1_shadow_ceiling::ReloadMap(facts);" in block
    assert (
        "if(map>=0&&!mips_outdated&&ceiling->KeepsTexture(map,texture.fh1_shadow_ceiling_loaded)){"
    ) in block
    assert (
        "if(texture.MakeUpToDateAndWatch(global_critical_region_.Acquire())){"
        "ceiling->ReloadSkipped(map);returnfalse;}ceiling->ReloadAfterCpuWrite();"
    ) in block
    assert block.count("returnfalse;") == 1


def test_each_texture_object_has_its_own_mark():
    # A member of the texture object, false when it is made: a map texture made again (evicted
    # and back, or in another texture cache) is loaded once before it is kept.
    flat = code(TEXTURES_HEADER)
    texture = flat[flat.index("classTexture{") :]
    assert "boolfh1_shadow_ceiling_loaded=false;" in texture[: texture.index("protected:")]


def test_the_lines_only_while_it_is_on():
    flat = code(VULKAN)
    swap = body(flat, "voidVulkanCommandProcessor::Fh1TestAidsSwap()")
    assert "if(a.ceiling&&a.ceiling->TakeFirstSkip()){" in swap
    assert "if(a.ceiling&&now-a.ceiling_line_ms>=60000){" in swap
    assert swap.count("MinuteLine(") == 1
    shutdown = body(flat, "voidVulkanCommandProcessor::Fh1TestAidsShutdown()")
    last = block_after(shutdown, "if(a.ceiling){")
    assert "fh1_shadow_ceiling::active=nullptr;" in last and "LastLine(" in last
    # The test aids' swap itself runs only while one of their switches is set (0681).
    assert "if(fh1_test_aids_)[[unlikely]]{Fh1TestAidsSwap();}" in code(VULKAN)


def test_the_unit_test_is_registered():
    cmake = read(TESTS_CMAKE)
    assert "add_executable(fh1_shadow_ceiling_test fh1_shadow_ceiling_test.cpp)" in cmake
    assert "add_test(NAME fh1.shadow_ceiling COMMAND fh1_shadow_ceiling_test)" in cmake
    assert '#include "../src/graphics/fh1_shadow_ceiling.h"' in read(TEST)
