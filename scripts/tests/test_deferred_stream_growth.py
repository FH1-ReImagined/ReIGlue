"""Source checks for the deferred command streams' growth (patch 1470, FH1 #607).

Vulkan's DeferredCommandBuffer and Direct3D 12's DeferredCommandList grow their command streams
without zeroing the new words (the allocator of the split command processor's record batches,
0451). fh1_deferred_stream_fill, a test setting, zeroes them again as the old growth did (1, to
measure the saving) or fills them with 0xCD bytes (2, to find a field a command does not write).
These checks read the sources: Direct3D 12 builds only on Windows. The allocator itself is tested
by tests/uninitialized_allocator_test.cpp.

Run with: python -m pytest scripts/tests/test_deferred_stream_growth.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
ALLOCATOR = REPO_ROOT / "include/rex/graphics/uninitialized_allocator.h"
COMMAND_PROCESSOR_H = REPO_ROOT / "include/rex/graphics/command_processor.h"
VULKAN_H = REPO_ROOT / "include/rex/graphics/vulkan/deferred_command_buffer.h"
VULKAN = REPO_ROOT / "src/graphics/vulkan/deferred_command_buffer.cpp"
D3D12_H = REPO_ROOT / "include/rex/graphics/d3d12/deferred_command_list.h"
D3D12 = REPO_ROOT / "src/graphics/d3d12/deferred_command_list.cpp"
FLAGS_H = REPO_ROOT / "include/rex/graphics/flags.h"
FLAGS = REPO_ROOT / "src/graphics/flags.cpp"
VULKAN_RT = REPO_ROOT / "src/graphics/vulkan/render_target_cache.cpp"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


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


def in_order(text: str, *needles: str) -> None:
    text = squash(text)
    position = 0
    for needle in needles:
        found = text.find(squash(needle), position)
        assert found >= 0, f"{needle!r} missing, or out of order"
        position = found + len(squash(needle))


def all_sources():
    for folder in ("src", "include"):
        for path in (REPO_ROOT / folder).rglob("*"):
            if path.suffix in (".cpp", ".h", ".inl"):
                yield path


def test_allocator_leaves_new_elements_alone():
    text = read(ALLOCATOR)
    # The one-argument construct (resize's) default-initializes; with arguments it constructs.
    assert squash("void construct(U* p) noexcept { ::new (static_cast<void*>(p)) U; }") in squash(text)
    assert squash("::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);") in squash(text)
    # The record batches use the same one (0451).
    assert squash("using UninitializedAllocator = rex::graphics::UninitializedAllocator<T>;") in \
        squash(read(COMMAND_PROCESSOR_H))


def test_streams_use_it():
    vulkan_h = read(VULKAN_H)
    assert squash("using Stream = std::vector<uintmax_t, UninitializedAllocator<uintmax_t>>;") in \
        squash(vulkan_h)
    in_order(vulkan_h, "struct Streams {", "Stream main;", "Stream hoisted;")
    in_order(vulkan_h, "Stream command_stream_;", "Stream hoisted_stream_;",
             "Stream* write_stream_ = &command_stream_;")
    # No stream of the old type is left (a swap between the two types would not compile anyway).
    assert "std::vector<uintmax_t>" not in vulkan_h
    d3d12_h = read(D3D12_H)
    assert squash("std::vector<uintmax_t, UninitializedAllocator<uintmax_t>> command_stream_;") in \
        squash(d3d12_h)
    assert "std::vector<uintmax_t>" not in d3d12_h


def test_setting_fills_as_asked():
    for path, reset, write, stream in (
            (VULKAN, "void DeferredCommandBuffer::Reset(", "void* DeferredCommandBuffer::WriteCommand(",
             "stream"),
            (D3D12, "void DeferredCommandList::Reset(", "void* DeferredCommandList::WriteCommand(",
             "command_stream_")):
        text = read(path)
        assert squash("fh1_fill_byte_ = DeferredStreamFillByte(REXCVAR_GET(fh1_deferred_stream_fill));") \
            in squash(function_body(text, reset)), path.name
        in_order(function_body(text, write),
                 f"{stream}.resize(offset + kCommandHeaderSizeElements + arguments_size_elements);",
                 "if (fh1_fill_byte_ >= 0) [[unlikely]] {",
                 f"std::memset({stream}.data() + offset, fh1_fill_byte_,",
                 "sizeof(uintmax_t) * (kCommandHeaderSizeElements + arguments_size_elements));")
    # The byte for each value: none by default, zero as before, the 0xCD pattern.
    fill = function_body(read(ALLOCATOR), "inline int DeferredStreamFillByte(")
    assert squash("return setting == 1 ? 0x00 : setting == 2 ? 0xCD : -1;") in squash(fill)
    # Defined once (hidden, 0 by default, 0 to 2, hot reload), declared for both renderers.
    definitions = [path for path in all_sources()
                   if re.search(r"REXCVAR_DEFINE_\w+\(\s*fh1_deferred_stream_fill\b", read(path))]
    assert definitions == [FLAGS], definitions
    define = read(FLAGS).split("REXCVAR_DEFINE_INT32(fh1_deferred_stream_fill")[1].split(";")[0]
    assert define.lstrip().startswith(", 0,")
    assert ".range(0, 2)" in define and ".debug_only()" in define and "Lifecycle::kHotReload" in define
    assert "REXCVAR_DECLARE(int32_t, fh1_deferred_stream_fill);" in read(FLAGS_H)


def test_stencil_clear_writes_its_whole_clear_value():
    # The one emplaced VkClearAttachment: its union is written whole, not only the 8 bytes of
    # depthStencil.
    in_order(read(VULKAN_RT), "command_buffer.CmdClearAttachmentsEmplace(1, stencil_clear_attachment,",
             "stencil_clear_attachment->clearValue = {};",
             "stencil_clear_attachment->clearValue.depthStencil.depth = 0.0f;")
