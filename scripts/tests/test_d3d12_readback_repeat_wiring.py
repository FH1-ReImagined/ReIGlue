"""Source checks for Direct3D 12's resolve readback with readback_resolve = some (patch 1540,
FH1 #1229).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources:
d3d12_readback_skip_repeats is defined once (on, hot reload) and read once, in
IssueCopy_ReadbackResolvePath; the mode (with readback_resolve_wait_range) is worked out once,
before anything of the readback is recorded; a skip returns before a buffer is made or a copy
recorded and after last_used_frame is set (the key keeps its 60-frame lifetime); a recorded copy
clears the skip, a fresh read forces the miss path, and the copy into guest memory marks the key.
The rule itself is tests/d3d12_readback_repeat_test.cpp.

Run with: python -m pytest scripts/tests/test_d3d12_readback_repeat_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
D3D12 = SRC / "graphics/d3d12/command_processor.cpp"
HEADER = REPO_ROOT / "include/rex/graphics/d3d12/command_processor.h"
RULE = REPO_ROOT / "include/rex/graphics/d3d12/fh1_readback_repeat.h"


def read(path):
    return path.read_text(encoding="utf-8")


def squash(text):
    """The text without line comments and white space."""
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", text))


def function_body(source, name):
    """The body of `D3D12CommandProcessor::name(...)` (from its first brace to the matching one)."""
    match = re.search(r"\bD3D12CommandProcessor::" + name + r"\(", source)
    assert match, name
    start = source.index("{", match.end())
    depth = 0
    for index in range(start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start : index + 1]
    raise AssertionError(name)


def resolve_body():
    return squash(function_body(read(D3D12), "IssueCopy_ReadbackResolvePath"))


def at(flat, needle):
    index = flat.find(needle)
    assert index != -1, needle
    assert flat.count(needle) == 1, needle
    return index


def all_sources():
    for path in list(SRC.rglob("*.cpp")) + list(SRC.rglob("*.h")):
        yield path, read(path)


def test_switch_defined_once_on_and_read_once():
    source = read(D3D12)
    definitions = [
        path
        for path, text in all_sources()
        if re.search(r"REXCVAR_DEFINE_\w+\(\s*d3d12_readback_skip_repeats\b", text)
    ]
    assert definitions == [D3D12]
    switch = re.search(
        r"REXCVAR_DEFINE_BOOL\(\s*d3d12_readback_skip_repeats,\s*true,\s*\"GPU/D3D12\",(.*?\);)",
        source,
        re.S,
    )
    assert switch, "d3d12_readback_skip_repeats: a bool, on by default, in GPU/D3D12"
    assert "REXCVAR_DEFINE" not in switch.group(1)
    assert "kHotReload" in switch.group(1)
    reads = [
        (path, len(re.findall(r"REXCVAR_GET\(d3d12_readback_skip_repeats\)", text)))
        for path, text in all_sources()
    ]
    # Read where it decides, and named in the counts' log line.
    assert [(path, count) for path, count in reads if count] == [(D3D12, 2)]
    assert resolve_body().count("REXCVAR_GET(d3d12_readback_skip_repeats)") == 1
    log = squash(function_body(read(D3D12), "LogReadbackCounts"))
    assert log.count("REXCVAR_GET(d3d12_readback_skip_repeats)") == 1


def test_mode_worked_out_once_before_the_readback():
    flat = resolve_body()
    assert flat.count("GetReadbackResolveMode(") == 1
    assert flat.count("IsReadbackWaitRange(written_address,written_length)") == 1
    mode = at(flat, "ReadbackResolveModereadback_mode=GetReadbackResolveMode(")
    wait_range = at(flat, "IsReadbackWaitRange(written_address,written_length)")
    decide = at(flat, "fh1_readback_repeat::Decide(rb.repeat,some_mode,")
    assert mode < wait_range < decide
    # Nothing of the readback before the decision: no buffer, no barrier, no copy, no dispatch.
    before = flat[:decide]
    for recorded in (
        "CreateCommittedResource",
        "TakeKeptReadbackBuffer",
        "D3DCopyBufferRegion",
        "D3DDispatch",
        "UseAsCopySource",
        "SubmitBarriers",
    ):
        assert recorded not in before, recorded
    # The key's lifetime: last_used_frame is set before the decision.
    assert at(flat, "rb.last_used_frame=frame_current_;") < decide
    assert "constboolsome_mode=readback_mode==ReadbackResolveMode::kSome;" in flat


def test_skip_returns_before_any_gpu_work():
    flat = resolve_body()
    skip = at(flat, "if(repeat_step==fh1_readback_repeat::Step::kSkip){")
    end = flat.index("returntrue;}", skip)
    block = flat[skip:end]
    assert "fh1_readback_repeat::Apply(rb.repeat,repeat_step);" in block
    assert "LogReadbackCounts(fh1_readback_lifetime::IsLogStep(++readback_copies_skipped_));" in block
    for recorded in ("D3DCopyBufferRegion", "CreateCommittedResource", "memcpy", "current_index"):
        assert recorded not in block, recorded
    first_copy = flat.index("D3DCopyBufferRegion")
    assert end < first_copy
    assert end < flat.index("uint32_twrite_index=rb.current_index;")


def test_recorded_copy_fresh_read_and_guest_mark():
    flat = resolve_body()
    written = at(flat, "rb.submission_written[write_index]=submission_current_;")
    apply_after = flat.index("fh1_readback_repeat::Apply(rb.repeat,repeat_step);", written)
    assert apply_after - written < 80
    assert flat.index("D3DCopyBufferRegion") < written
    # A fresh read takes the miss path (waits, reads this copy) in a delayed mode only.
    assert (
        "if(use_delayed_sync&&(repeat_step==fh1_readback_repeat::Step::kCopyFresh||"
        "!rb.buffers[read_index]||"
    ) in flat
    # "some" still copies only on a miss.
    assert "boolshould_copy=(readback_mode==ReadbackResolveMode::kSome)?is_cache_miss:true;" in flat
    # The mark and the guest copy count come right after the memcpy, inside `if (destination)`:
    # a mark anywhere else (after the `if (should_copy ...)` block, say) would skip the copies of
    # a key that never reached guest memory, which is the one way this change could lose a picture.
    guest = (
        "uint8_t*destination=memory_->TranslatePhysical(written_address);if(destination){"
        "std::memcpy(destination,static_cast<uint8_t*>(rb.mapped_data[read_index]),"
        "written_length);fh1_readback_repeat::CopiedToGuest(rb.repeat);"
        "LogReadbackCounts(fh1_readback_lifetime::IsLogStep(++readback_copies_to_guest_));}}"
    )
    mark = at(flat, guest)
    assert flat.count("CopiedToGuest(") == 1
    assert flat.count("++readback_copies_to_guest_") == 1
    should_copy = at(flat, "if(should_copy&&rb.buffers[read_index]&&")
    assert should_copy < mark < flat.index("rb.current_index=1-rb.current_index;")
    # Only the memcpy branch reaches it: nothing between the should_copy test and the guest block
    # but its condition.
    assert flat[should_copy:mark] == (
        "if(should_copy&&rb.buffers[read_index]&&written_length<=rb.sizes[read_index]&&"
        "rb.mapped_data[read_index]){"
    )


def test_counts_line_logs_all_three_counts():
    log = squash(function_body(read(D3D12), "LogReadbackCounts"))
    # The 600-frame line only with the GPU profile on; the power-of-two steps always.
    assert log.startswith(
        "{if(!step){if(frame_current_<readback_counts_logged_frame_+600){return;}"
        "readback_counts_logged_frame_=frame_current_;"
        "if(!(rex::graphics::fh1_gpu_profile::PeriodS()>0.0)){return;}}"
    )
    for count in ("readback_copies_to_guest_", "readback_copies_recorded_", "readback_copies_skipped_"):
        assert count in log, count
    flat = resolve_body()
    assert "++readback_copies_recorded_;LogReadbackCounts(false);" in flat


def test_key_state_lives_and_dies_with_the_entry():
    header = squash(read(HEADER))
    assert "#include<rex/graphics/d3d12/fh1_readback_repeat.h>" in header
    struct = header[header.index("structReadbackBuffer{") :]
    struct = struct[: struct.index("};voidEvictOldReadbackBuffers(")]
    assert "fh1_readback_repeat::KeyStaterepeat;" in struct
    # Eviction erases the entry (and its state with it).
    evict = squash(function_body(read(D3D12), "EvictOldReadbackBuffers"))
    assert "it=buffer_map.erase(it);" in evict
    rule = squash(read(RULE))
    assert "boolin_guest_memory=false;" in rule and "boolcopy_skipped=false;" in rule
