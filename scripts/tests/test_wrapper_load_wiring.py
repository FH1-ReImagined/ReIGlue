"""Source checks for a 3D texture's 2D wrapper whose load fails (patch 1840, FH1 #1297).

A load can fail after its copy was recorded; the wrapper's image must then not be destroyed, since
the recorded commands are replayed later. The rule and the shared part have a unit test
(tests/wrapper_load_test.cpp); the two renderers need a GPU, so these checks read their sources:
each loads its wrapper only through LoadWrapperData, destroys it only when that returns false, and
loads a kept one again in the texture request phase. The test aid is read once and tested in two
places only.

Run with: python -m pytest scripts/tests/test_wrapper_load_wiring.py
"""

from pathlib import Path
import re

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
HEADER = SRC / "graphics/fh1_wrapper_load.h"
CACHE = SRC / "graphics/pipeline/texture/cache.cpp"
CACHE_HEADER = REPO_ROOT / "include/rex/graphics/pipeline/texture/cache.h"
VULKAN = SRC / "graphics/vulkan/texture_cache.cpp"
D3D12 = SRC / "graphics/d3d12/texture_cache.cpp"
TESTS_CMAKE = REPO_ROOT / "tests/CMakeLists.txt"

BACKENDS = [
    pytest.param(
        VULKAN,
        "VkImageViewVulkanTextureCache::VulkanTexture::GetOrCreate3DAs2DImageView(",
        "vulkan_texture_cache",
        "VulkanTextureCache",
        "VulkanTexture",
        "GetOrCreate3DAs2DImageView(",
        id="vulkan",
    ),
    pytest.param(
        D3D12,
        "ID3D12Resource*D3D12TextureCache::D3D12Texture::GetOrCreate3DAs2DResource(",
        "d3d12_cache",
        "D3D12TextureCache",
        "D3D12Texture",
        "GetOrCreate3DAs2DResource(",
        id="d3d12",
    ),
]


def code(path: Path) -> str:
    """The file without comments and whitespace."""
    text = re.sub(r"/\*.*?\*/", "", path.read_text(encoding="utf-8"), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"\s+", "", text)


def block_after(flat: str, marker: str) -> str:
    """From the marker to the end of the first {...} block at or after it."""
    start = flat.index(marker)
    depth = 0
    for index in range(flat.index("{", start), len(flat)):
        if flat[index] == "{":
            depth += 1
        elif flat[index] == "}":
            depth -= 1
            if not depth:
                return flat[start : index + 1]
    raise AssertionError(marker)


@pytest.mark.parametrize("path,create,cache,cache_class,texture_class,call", BACKENDS)
def test_the_wrapper_is_destroyed_only_when_nothing_names_it(
    path, create, cache, cache_class, texture_class, call
):
    flat = code(path)
    body = block_after(flat, create)
    load = f"if(!{cache}.LoadWrapperData(*texture_3d_as_2d_)){{"
    assert body.count(load) == 1
    failed = block_after(body, load)
    assert failed.count("texture_3d_as_2d_.reset();") == 1
    # The only place in the whole renderer that lets a wrapper go by itself (the other reset( makes
    # it), and no load of a wrapper that does not go through the rule.
    assert flat.count("texture_3d_as_2d_.reset();") == 1
    assert f"{cache}.LoadTextureData(" not in flat
    assert "LoadTextureData(*texture_3d_as_2d_)" not in flat


@pytest.mark.parametrize("path,create,cache,cache_class,texture_class,call", BACKENDS)
def test_a_kept_wrapper_is_loaded_again_in_the_request_phase(
    path, create, cache, cache_class, texture_class, call
):
    flat = code(path)
    reload = block_after(flat, f"void{cache_class}::{texture_class}::Reload3DAs2DIfDue(")
    assert f"{cache}.WrapperReloadDue(*texture_3d_as_2d_)" in reload
    assert f"{cache}.LoadWrapperData(*texture_3d_as_2d_);" in reload
    assert "reset(" not in reload
    request = block_after(flat, f"void{cache_class}::RequestTextures(")
    # Before the wrapper is asked for, so one that failed in this request waits for the next.
    for texture in ("texture", "texture_signed"):
        assert f"{texture}->Reload3DAs2DIfDue();{texture}->{call}" in request
    assert flat.count("->Reload3DAs2DIfDue();") == 2


def test_vulkan_makes_a_reloaded_wrapper_readable():
    flat = code(VULKAN)
    reload = block_after(flat, "voidVulkanTextureCache::VulkanTexture::Reload3DAs2DIfDue(")
    assert reload.index("LoadWrapperData(") < reload.index("Transition3DAs2DToSampled();")
    create = block_after(flat, BACKENDS[0].values[1])
    assert create.index("LoadWrapperData(") < create.index("Transition3DAs2DToSampled();")


def test_the_mark_is_set_once_the_copy_is_recorded():
    commit = block_after(code(CACHE), "boolTextureCache::CommitPreparedTextureLoad(")
    record = commit.index("if(!LoadTextureDataFromResidentMemoryImpl(")
    mark = commit.index("texture.SetLoadRecorded();")
    aid = commit.index("fh1_wrapper_load::active")
    watch = commit.index("if(!texture.MakeUpToDateAndWatch(")
    assert record < mark < aid < watch
    # Nothing clears it.
    assert code(CACHE_HEADER).count("load_recorded_=") == 2  # false when made, true when set


def test_the_test_aid_is_read_once_and_used_in_two_places():
    name = '"FORZA_TEST_WRAPPER_LOAD_FAIL"'
    readers = [
        p
        for p in SRC.rglob("*")
        if p.suffix in (".cpp", ".h", ".mm") and name in p.read_text(encoding="utf-8")
    ]
    assert readers == [CACHE]
    flat = code(CACHE)
    assert flat.count(f"std::getenv({name})") == 1
    constructor = flat[flat.index("TextureCache::TextureCache(") : flat.index("TextureCache::~TextureCache(")]
    assert f"staticconstboolwrapper_load_aid_read=[]{{constchar*constvalue=std::getenv({name});" in constructor
    assert flat.count("fh1_wrapper_load::active=") == 1
    assert "inlineTestAid*active=nullptr;" in code(HEADER)
    commit = block_after(flat, "boolTextureCache::CommitPreparedTextureLoad(")
    assert (
        "if(fh1_wrapper_load::TestAid*constaid=fh1_wrapper_load::active)[[unlikely]]{"
        "if(texture.force_load_3d_tiling()&&aid->Fails()){"
    ) in commit
    # The old destruction: only with the aid, only after a late failure.
    rule = block_after(flat, "boolTextureCache::LoadWrapperData(")
    late = block_after(rule, "if(after==fh1_wrapper_load::After::kKeepAndRetry){")
    assert (
        "if(fh1_wrapper_load::active&&fh1_wrapper_load::active->destroy)[[unlikely]]{returnfalse;}"
    ) in late
    assert rule.endswith("returnafter!=fh1_wrapper_load::After::kDestroy;}")


def test_the_unit_test_is_registered():
    cmake = TESTS_CMAKE.read_text(encoding="utf-8")
    assert "add_executable(wrapper_load_test wrapper_load_test.cpp" in cmake
    assert "add_test(NAME gpu.wrapper_load COMMAND wrapper_load_test)" in cmake
