"""Source checks for the Direct3D 12 readback release test switch (patch 1450, FH1 #1093).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources:
d3d12_readback_release and its delay are defined once and read once, their defaults are normal
and 600, every place that lets a readback buffer go calls ReleaseReadbackBuffer (whose normal
branch is the release of 1390), every place that makes one asks for a kept one first (nothing
with normal), and the log lines and the shutdown know the kept and delayed buffers.

Run with: python -m pytest scripts/tests/test_d3d12_readback_release_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
D3D12 = SRC / "graphics/d3d12/command_processor.cpp"
HEADER = REPO_ROOT / "include/rex/graphics/d3d12/command_processor.h"
LIFETIME = SRC / "graphics/d3d12/fh1_readback_lifetime.h"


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


GUARD = "if(readback_address_log_){"


def inside_guard(flat, at):
    """Whether position `at` of squashed source is inside the braces of the nearest
    `if (readback_address_log_) {` before it (not after that block closed)."""
    guard = flat.rfind(GUARD, 0, at)
    if guard == -1:
        return False
    depth = 0
    for char in flat[guard + len(GUARD) - 1 : at]:
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return False
    return depth > 0


def test_inside_guard_tells_a_closed_block():
    assert inside_guard("if(readback_address_log_){x();Push(", len("if(readback_address_log_){x();"))
    assert inside_guard(
        "if(readback_address_log_){if(a){b();}Push(", len("if(readback_address_log_){if(a){b();}")
    )
    # A record right after a guarded block is outside it.
    closed = "if(readback_address_log_){x();}Push("
    assert not inside_guard(closed, len(closed) - len("Push("))
    assert not inside_guard("Push(", 0)


def all_sources():
    for path in list(SRC.rglob("*.cpp")) + list(SRC.rglob("*.h")):
        yield path, read(path)


def test_switches_defined_once_with_test_defaults():
    definitions = [
        (path, text)
        for path, text in all_sources()
        if re.search(r"REXCVAR_DEFINE_\w+\(\s*d3d12_readback_release\b", text)
    ]
    assert [path for path, _ in definitions] == [D3D12]
    source = read(D3D12)
    release = re.search(
        r"REXCVAR_DEFINE_STRING\(\s*d3d12_readback_release,\s*\"normal\",\s*\"GPU/D3D12\","
        r"(.*?\.debug_only\(\);)",
        source,
        re.S,
    )
    assert release, "d3d12_readback_release: a string, normal by default, in GPU/D3D12"
    assert "REXCVAR_DEFINE" not in release.group(1)
    assert '.allowed({"normal", "keep", "late"})' in release.group(1)
    assert "kRequiresRestart" in release.group(1)
    delay = re.search(
        r"REXCVAR_DEFINE_UINT32\(\s*d3d12_readback_release_delay,\s*600,\s*\"GPU/D3D12\","
        r"(.*?\.debug_only\(\);)",
        source,
        re.S,
    )
    assert delay, "d3d12_readback_release_delay: 600 by default, in GPU/D3D12"
    assert "REXCVAR_DEFINE" not in delay.group(1)
    assert "kRequiresRestart" in delay.group(1)
    assert len(re.findall(r"REXCVAR_DEFINE_\w+\(\s*d3d12_readback_release_delay\b", source)) == 1
    for _, text in all_sources():
        assert not re.search(r"REXCVAR_DECLARE\([^)]*d3d12_readback_release", text)


def test_switches_read_once_in_setup_and_normal_otherwise():
    reads = [
        (path, len(re.findall(r"REXCVAR_GET\(d3d12_readback_release\)", text)))
        for path, text in all_sources()
    ]
    assert [(path, count) for path, count in reads if count] == [(D3D12, 1)]
    setup = function_body(read(D3D12), "SetupContext")
    assert "REXCVAR_GET(d3d12_readback_release)" in setup
    assert "REXCVAR_GET(d3d12_readback_release_delay)" in setup
    flat = squash(setup)
    # Only the two other values change anything; any other string is normal.
    assert (
        'readback_release_mode_=release_mode=="keep"?ReadbackReleaseMode::kKeep'
        ':release_mode=="late"?ReadbackReleaseMode::kLate'
        ":ReadbackReleaseMode::kNormal;"
    ) in flat
    assert "Readback buffers: release mode keep" in setup
    assert "Readback buffers: release mode late" in setup
    header = squash(read(HEADER))
    assert "enumclassReadbackReleaseMode:uint8_t{kNormal,kKeep,kLate};" in header
    assert "ReadbackReleaseModereadback_release_mode_=ReadbackReleaseMode::kNormal;" in header


def test_normal_release_is_the_release_of_1390():
    body = squash(function_body(read(D3D12), "ReleaseReadbackBuffer"))
    assert (
        "constuint64_trelease_after=fh1_readback_lifetime::ReleaseAfterSubmission("
        "last_written_submission,submission_completed_);"
    ) in body
    default = body[body.index("default:") :]
    assert default.startswith(
        "default:if(release_after){resources_for_deletion_.emplace_back(release_after,buffer);}"
        "else{buffer->Release();}break;"
    )
    # Keep and late never destroy here; the return value is "a copy was in flight" in every mode.
    keep = body[body.index("caseReadbackReleaseMode::kKeep:") : body.index("caseReadbackReleaseMode::kLate:")]
    late = body[body.index("caseReadbackReleaseMode::kLate:") : body.index("default:")]
    for branch in (keep, late):
        assert "Release()" not in branch
        assert "resources_for_deletion_" not in branch
    assert "readback_buffers_kept_.push_back(" in keep
    assert "readback_buffers_late_.push_back(" in late
    assert "LateDestroySubmission(submission_current_,readback_release_delay_)" in late
    assert body.endswith("returnrelease_after!=0;}")


def test_every_readback_release_site_consults_the_switch():
    source = read(D3D12)
    for name in (
        "EvictOldReadbackBuffers",
        "IssueCopy_ReadbackResolvePath",
        "IssueDraw_MemexportReadbackFastPath",
        "RequestReadbackBuffer",
    ):
        body = function_body(source, name)
        assert "ReleaseReadbackBuffer(" in body, name
        flat = squash(body)
        # No readback buffer of a map, a slot or the single one is released past the switch.
        assert not re.search(r"(rb|readback)\.buffers\[\w+\]->Release\(\)", flat), name
        assert "readback_buffer_->Release()" not in flat, name
        assert not re.search(r"resources_for_deletion_\.emplace_back\([^;]*\.buffers\[", flat), name
    eviction = squash(function_body(source, "EvictOldReadbackBuffers"))
    assert (
        "if(ReleaseReadbackBuffer(readback.buffers[i],readback.sizes[i],"
        "readback.submission_written[i])){++readback_buffers_evicted_in_flight_;}"
    ) in eviction
    resolve = squash(function_body(source, "IssueCopy_ReadbackResolvePath"))
    assert (
        "ReleaseReadbackBuffer(rb.buffers[write_index],rb.sizes[write_index],"
        "rb.submission_written[write_index]);"
    ) in resolve
    # A buffer the memory export fast path made or took goes back the same way when Map or the
    # wait fails: nothing there releases a readback buffer past the switch.
    memexport = squash(function_body(source, "IssueDraw_MemexportReadbackFastPath"))
    assert "->Release()" not in memexport
    assert memexport.count("ReleaseReadbackBuffer(buffer,size,0);") == 2
    # Outside these and ShutdownContext nothing touches a map's buffers' lifetime.
    calls = len(re.findall(r"\bReleaseReadbackBuffer\(", source))
    assert calls == 1 + 4 + 2, "the definition, the four release sites, the two failure paths"


def test_every_readback_creation_asks_for_a_kept_buffer_first():
    source = read(D3D12)
    for name in (
        "IssueCopy_ReadbackResolvePath",
        "IssueDraw_MemexportReadbackFastPath",
        "RequestReadbackBuffer",
    ):
        flat = squash(function_body(source, name))
        assert (
            "ID3D12Resource*buffer=TakeKeptReadbackBuffer(size);if(!buffer&&FAILED("
            "device->CreateCommittedResource(&ui::d3d12::util::kHeapPropertiesReadback,"
        ) in flat, name
        assert "NoteReadbackBufferObtained(buffer,size);" in flat, name
    note = squash(function_body(source, "NoteReadbackBufferObtained"))
    # Nothing to do in normal mode without the address log.
    assert note.startswith(
        "{if(readback_release_mode_==ReadbackReleaseMode::kNormal&&!readback_address_log_){return;}"
    )
    take = squash(function_body(source, "TakeKeptReadbackBuffer"))
    # With normal (and late) nothing is ever handed out: the creation is the one of before.
    assert take.startswith(
        "{if(readback_release_mode_!=ReadbackReleaseMode::kKeep){returnnullptr;}"
    )
    # A kept buffer is handed out only when its copies are done.
    assert "kept.last_written_submission>submission_completed_" in take


def test_log_lines_and_shutdown_know_the_kept_and_delayed_buffers():
    source = read(D3D12)
    report = squash(function_body(source, "ReadbackReleaseReport"))
    assert report.endswith("default:returnstd::string();}}")
    assert "; release mode keep: " in function_body(source, "ReadbackReleaseReport")
    assert "; release mode late (" in function_body(source, "ReadbackReleaseReport")
    assert report.count("ReadbackBytesInUse()>>20") == 2
    lost = function_body(source, "LogDeviceRemovalDiagnostics")
    assert "released when it was done{}" in lost
    assert "readback_buffers_evicted_in_flight_, ReadbackReleaseReport());" in lost
    fence = squash(function_body(source, "CheckSubmissionFence"))
    assert "readback_buffers_late_.front().destroy_after_submission<=submission_completed_" in fence
    shutdown = squash(function_body(source, "ShutdownContext"))
    assert shutdown.startswith("{AwaitAllQueueOperationsCompletion();")
    assert "for(constKeptReadbackBuffer&kept:readback_buffers_kept_){kept.buffer->Release();}" in shutdown
    assert "for(constLateReadbackBuffer&late:readback_buffers_late_){late.buffer->Release();}" in shutdown
    lifetime = read(LIFETIME)
    assert "constexpr uint64_t LateDestroySubmission(" in lifetime
    assert "constexpr bool IsLogStep(" in lifetime


def test_late_list_is_not_drained_after_a_device_removal():
    fence = squash(function_body(read(D3D12), "CheckSubmissionFence"))
    # The fence reads UINT64_MAX after a removal; a live device never completes the open one.
    assert (
        "while(!readback_buffers_late_.empty()&&submission_completed_<submission_current_&&"
        "readback_buffers_late_.front().destroy_after_submission<=submission_completed_)"
    ) in fence


def test_kept_and_late_buffers_are_renamed():
    body = squash(function_body(read(D3D12), "ReleaseReadbackBuffer"))
    keep = body[body.index("caseReadbackReleaseMode::kKeep:") : body.index("caseReadbackReleaseMode::kLate:")]
    late = body[body.index("caseReadbackReleaseMode::kLate:") : body.index("default:")]
    assert 'SetObjectNameF(buffer,"keptreadback%uK",unsigned(size>>10));' in keep
    assert 'SetObjectNameF(buffer,"latereadback%uK",unsigned(size>>10));' in late


def test_address_log_is_off_by_default_and_gated():
    source = read(D3D12)
    definition = re.search(
        r"REXCVAR_DEFINE_BOOL\(\s*d3d12_readback_address_log,\s*false,\s*\"GPU/D3D12\","
        r"(.*?\.debug_only\(\);)",
        source,
        re.S,
    )
    assert definition and "REXCVAR_DEFINE" not in definition.group(1)
    reads = [
        (path, len(re.findall(r"REXCVAR_GET\(d3d12_readback_address_log\)", text)))
        for path, text in all_sources()
    ]
    assert [(path, count) for path, count in reads if count] == [(D3D12, 1)]
    assert "REXCVAR_GET(d3d12_readback_address_log)" in function_body(source, "SetupContext")
    # Without string literals, whose braces ("{}") are not blocks.
    flat = squash(re.sub(r'"(?:\\.|[^"\\])*"', '""', source))
    pushes = [m.start() for m in re.finditer(r"ReadbackAddressRing\(\)\.Push\(", flat)]
    assert len(pushes) == 3, "the late destroy, the release, the creation"
    for at in pushes:
        assert inside_guard(flat, at), "every record inside an if (readback_address_log_) block"
    lost = squash(function_body(source, "LogDeviceRemovalDiagnostics"))
    assert "if(readback_address_log_){LogReadbackAddressesNear(page_fault.PageFaultVA);}" in lost
    assert 'if(readback_address_log_){std::stringafter;' in lost
    assert lost.count("LogReadbackAddressesNear(") == 1
    assert flat.count("LogReadbackAddressesNear(") == 2, "the definition and the one call"
