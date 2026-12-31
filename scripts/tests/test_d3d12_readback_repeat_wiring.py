"""Source checks for Direct3D 12's resolve readback with readback_resolve = some (patch 1540,
FH1 #1229).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources:
d3d12_readback_skip_repeats is defined once (on, hot reload) and read once, in
IssueCopy_ReadbackResolvePath; the mode (with readback_resolve_wait_range) is worked out once,
before anything of the readback is recorded; a skip returns before a buffer is made or a copy
recorded and after last_used_frame is set (the key keeps its 60-frame lifetime); a recorded copy
clears the skip, a fresh read forces the miss path, and the copy into guest memory marks the key.
Above 1x a skip leaves the scaled resolve buffer in the UAV state with its writes not yet ordered
(the copy's barriers are skipped with it), so the next UAV use of that buffer orders them with a
UAV barrier (the texture cache's TransitionCurrentScaledResolveRange).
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
TEXTURES = SRC / "graphics/d3d12/texture_cache.cpp"
TEXTURES_HEADER = REPO_ROOT / "include/rex/graphics/d3d12/texture_cache.h"
RENDER_TARGETS = SRC / "graphics/d3d12/render_target_cache.cpp"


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
    mode = at(flat, "constReadbackResolveModereadback_mode_asked=GetReadbackResolveMode(")
    wait_range = at(flat, "IsReadbackWaitRange(written_address,written_length)")
    decide = at(flat, "fh1_readback_repeat::Decide(rb.repeat,some_mode,")
    assert mode < wait_range < decide
    # The setting reaches the decision as it was read: its value is the third argument.
    setting = at(flat, "constboolskip_repeats=REXCVAR_GET(d3d12_readback_skip_repeats);")
    assert setting < decide
    assert at(flat, "fh1_readback_repeat::Decide(rb.repeat,some_mode,skip_repeats);") == decide
    assert flat.count("skip_repeats") == 3  # the name read, the variable, the argument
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


def test_scaled_resolve_writes_are_ordered_after_a_skip():
    """Above 1x the copy's path ordered a resolve's writes into the scaled resolve buffer (a UAV
    barrier and its transitions); a skip records none of that, so the buffer stays in the UAV state
    and the next resolve into it needs no transition. The pending mark the resolve sets is read
    there: a UAV use of a buffer whose writes are not ordered yet gets a UAV barrier first."""
    flat = resolve_body()
    skip = at(flat, "if(repeat_step==fh1_readback_repeat::Step::kSkip){")
    block = flat[skip : flat.index("returntrue;}", skip)]
    assert "TransitionCurrentScaledResolveRange" not in block
    assert "PushUAVBarrier" not in block
    textures = squash(read(TEXTURES))
    start = textures.index(
        "voidD3D12TextureCache::TransitionCurrentScaledResolveRange(D3D12_RESOURCE_STATESnew_state){"
    )
    transition = textures[start : textures.index("}voidD3D12TextureCache::", start) + 1]
    pending = (
        "constbooluav_barrier=new_state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS&&"
        "buffer.uav_barrier_pending();"
    )
    set_state = "buffer.SetResourceState(new_state)"
    barrier = "if(uav_barrier){command_processor_.PushUAVBarrier(buffer.resource());}"
    # Read before SetResourceState, which clears the mark when the old state is UAV.
    assert transition.index(pending) < transition.index(set_state) < transition.index(barrier)
    header = squash(read(TEXTURES_HEADER))
    assert "booluav_barrier_pending()const{returnuav_barrier_pending_;}" in header
    assert (
        "if(old_state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS){uav_barrier_pending_=false;}"
        in header
    )
    assert (
        "voidMarkCurrentScaledResolveRangeUAVWritesCommitNeeded(){assert_true(IsDrawResolutionScaled());"
        "GetCurrentScaledResolveBuffer().SetUAVBarrierPending();}"
    ) in header
    # The resolve: the UAV use (with the barrier) before its dispatch, the mark after it.
    resolve = squash(read(RENDER_TARGETS))
    use = resolve.index(
        "texture_cache.TransitionCurrentScaledResolveRange(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);"
    )
    dispatch = resolve.index("command_list.D3DDispatch(copy_group_count_x,copy_group_count_y,1);", use)
    submit = resolve.index("command_processor_.SubmitBarriers();", use)
    mark = resolve.index("texture_cache.MarkCurrentScaledResolveRangeUAVWritesCommitNeeded();", use)
    assert use < submit < dispatch < mark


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
        "LogReadbackCounts(fh1_readback_lifetime::IsLogStep(++readback_copies_to_guest_));"
        'key_log.entry.guest=is_cache_miss?"yes(miss)":"yes";}}'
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
    assert (
        "++readback_copies_recorded_;key_log.entry.gpu_copy=true;LogReadbackCounts(false);" in flat
    )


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


def test_no_wait_range_linger():
    """The linger of cf5a00f (a released wait range kept 8 frames) is gone: its reason did not
    hold (the saved photo and its thumbnail are first-seen resolves, long after the release)."""
    for path, text in all_sources():
        assert "Lingers(" not in text and "WaitRangeLinger" not in text, path
    flat = resolve_body()
    assert (
        "if(readback_mode!=ReadbackResolveMode::kFull&&IsReadbackWaitRange(written_address,"
        'written_length)){readback_mode=ReadbackResolveMode::kFull;promotion="waitrange";}'
    ) in flat


def test_skip_barrier_test_aid():
    """FORZA_TEST_D3D12_READBACK_SKIP_BARRIER=1, read once: a skipped resolve records only the
    shared memory barrier the copy had; off, the skip records nothing."""
    source = read(D3D12)
    reads = [
        (path, text.count('std::getenv("FORZA_TEST_D3D12_READBACK_SKIP_BARRIER")'))
        for path, text in all_sources()
    ]
    assert [(path, count) for path, count in reads if count] == [(D3D12, 1)]
    setup = squash(function_body(source, "SetupContext"))
    assert (
        'readback_skip_barrier_=skip_barrier_value&&std::string_view(skip_barrier_value)=="1";'
        in setup
    )
    flat = resolve_body()
    skip = at(flat, "if(repeat_step==fh1_readback_repeat::Step::kSkip){")
    end = flat.index("returntrue;}", skip)
    block = flat[skip:end]
    assert (
        "if(readback_skip_barrier_)[[unlikely]]{shared_memory_->UseAsCopySource();"
        'SubmitBarriers();key_log.entry.step="skip(barrier)";}'
    ) in block
    assert block.count("UseAsCopySource") == 1 and "D3DCopyBufferRegion" not in block
    assert "boolreadback_skip_barrier_=false;" in squash(read(HEADER))


def test_key_log_is_a_test_aid_off_by_default():
    source = read(D3D12)
    reads = [
        (path, text.count('std::getenv("FORZA_TEST_D3D12_READBACK_LOG")'))
        for path, text in all_sources()
    ]
    assert [(path, count) for path, count in reads if count] == [(D3D12, 1)]
    setup = squash(function_body(source, "SetupContext"))
    assert 'std::getenv("FORZA_TEST_D3D12_READBACK_LOG")' in setup
    assert "readback_key_log_=fh1_readback_repeat::ParseKeyLogFilter(key_log_value);" in setup
    flat = resolve_body()
    # Off: one test of the filter, and the scope holds no processor, so it writes nothing.
    assert (
        "constboolkey_logged=fh1_readback_repeat::KeyLogWants(readback_key_log_,written_address,"
        "written_length);ReadbackKeyLogScopekey_log(key_logged?this:nullptr);"
    ) in flat
    assert "if(key_logged){" in flat
    header = squash(read(HEADER))
    assert "~ReadbackKeyLogScope(){if(processor_)processor_->LogReadbackKey(entry);}" in header
    log = squash(function_body(source, "LogReadbackKey"))
    assert log.startswith("{if(readback_key_log_lines_>=fh1_readback_repeat::kKeyLogLines){")
    rule = squash(read(RULE))
    assert "constexpruint32_tkKeyLogLines=20000;" in rule
    assert "constexprsize_tkKeyLogRanges=4;" in rule
    # The key log says whether the key was new and how long since its last resolve, taken before
    # last_used_frame is set.
    assert (
        "constsize_treadback_keys_before=readback_buffers_.size();ReadbackBuffer&rb="
        "readback_buffers_[resolve_key];"
    ) in flat
    assert flat.index("constuint64_tkey_gap=") < flat.index("rb.last_used_frame=frame_current_;")
