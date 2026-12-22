"""Source checks for the frame cost CSV on every renderer (patch 1430, FH1 #1198).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources: the
switch fh1_frame_cost_csv is defined and read in one place, both renderers write the one header
and the one row writer, Direct3D 12 closes a row at each frame's end and keeps its own counters
only while the file is written, a set switch that no renderer writes is logged, and Vulkan's row
is still the same fprintf as before (same format string, same arguments).

Run with: python -m pytest scripts/tests/test_frame_cost_csv_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SHARED_HEADER = REPO_ROOT / "src/graphics/fh1_frame_cost_csv.h"
SHARED = REPO_ROOT / "src/graphics/fh1_frame_cost_csv.cpp"
COMMON = REPO_ROOT / "src/graphics/command_processor.cpp"
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"
D3D12 = REPO_ROOT / "src/graphics/d3d12/command_processor.cpp"
D3D12_SHARED_MEMORY = REPO_ROOT / "src/graphics/d3d12/shared_memory.cpp"
CMAKE = REPO_ROOT / "src/graphics/CMakeLists.txt"

# Tools read these columns by name (FH1 scratch analysis, the CSV's readers): order and names.
COLUMNS = (
    "epoch,t,ms,cpu_ms,gpu_wait_ms,guest_wait_ms,draws,textures_created,texture_created_bytes,"
    "texture_create_ms,texture_loads,texture_load_bytes,texture_load_ms,textures_evicted,"
    "texture_evicted_bytes,upload_bytes,upload_ms,shaders,shader_ms,pipelines,pipeline_ms,"
    "render_targets,render_target_bytes,render_target_ms,render_target_trims,"
    "texture_total_mb,render_target_total_mb,render_target_count,readbacks,readback_bytes,"
    "readback_ms,readback_wait_ms,readbacks_skipped,cpu_per_frame,readbacks_deferred,"
    "bg_pipelines,bg_pipeline_ms,bg_pipeline_max_ms,cpu_write_faults,cpu_write_fault_ms,"
    "held,skipped_draws,queued_ahead,readback_buffers_created,readback_buffers_freed,"
    "readback_free_ms,cpu_invalidations,cpu_invalidation_ms,"
    # 1460 (FH1 #607): the thread timers, after every older column.
    "decoder_cpu_ms,ring_empty_ms,guest_wait_store_ms,guest_wait_other_ms,present_wait_ms"
)

# Vulkan's row before 1430 (its fprintf in VulkanCommandProcessor's frame end): the shared writer
# must print exactly this, then 1460's five columns.
ROW_FORMAT = (
    "%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%u,%u,%llu,%.3f,%u,%llu,%.3f,%u,%llu,%llu,%.3f,%u,"
    "%.3f,%u,%.3f,%u,%llu,%.3f,%u,%.1f,%.1f,%u,%u,%llu,%.3f,%.3f,%u,%d,%u,"
    "%u,%.3f,%.3f,%u,%.3f,%u,%u,%u,%u,%u,%.3f,%u,%.3f"
    ",%.3f,%.3f,%.3f,%.3f,%.3f"
)
ROW_ARGUMENTS = (
    "std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(),"
    "t,frame.ms,frame.cpu_ms,frame.gpu_wait_ms,frame.guest_wait_ms,frame.draws,"
    "frame.textures_created,(unsignedlonglong)frame.texture_created_bytes,"
    "frame.texture_create_ms,frame.texture_loads,(unsignedlonglong)frame.texture_load_bytes,"
    "frame.texture_load_ms,frame.textures_evicted,(unsignedlonglong)frame.texture_evicted_bytes,"
    "(unsignedlonglong)frame.upload_bytes,frame.upload_ms,frame.shaders,frame.shader_ms,"
    "frame.pipelines,frame.pipeline_ms,frame.render_targets,"
    "(unsignedlonglong)frame.render_target_bytes,frame.render_target_ms,frame.render_target_trims,"
    "double(TextureBytes())/1048576.0,double(render_target_bytes)/1048576.0,render_target_count,"
    "frame.readbacks,(unsignedlonglong)frame.readback_bytes,frame.readback_ms,"
    "frame.readback_wait_ms,frame.readbacks_skipped,int(frame.cpu_per_frame),"
    "frame.readbacks_deferred,frame.bg_pipelines,frame.bg_pipeline_ms,frame.bg_pipeline_max_ms,"
    "frame.cpu_write_faults,frame.cpu_write_fault_ms,frame.held,frame.skipped_draws,"
    "frame.queued_ahead,frame.readback_buffers_created,frame.readback_buffers_freed,"
    "frame.readback_free_ms,frame.cpu_invalidations,frame.cpu_invalidation_ms,"
    "frame.decoder_cpu_ms,frame.ring_empty_ms,frame.guest_wait_store_ms,frame.GuestWaitOtherMs(),"
    "frame.present_wait_ms"
)


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def string_literals(text: str) -> str:
    return "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', text))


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


def squash(text: str) -> str:
    """Without whitespace: the checks do not depend on line breaks or indentation."""
    return re.sub(r"\s+", "", text)


def in_order(text: str, *needles: str) -> None:
    text = squash(text)
    position = 0
    for needle in needles:
        found = text.find(squash(needle), position)
        assert found >= 0, f"{needle!r} missing, or out of order"
        position = found + len(squash(needle))


def block_after(source: str, opening: str) -> str:
    """The body of the brace block that starts at `opening` (e.g. "if (!state.started) {")."""
    start = squash(source).index(squash(opening))
    text = squash(source)
    open_brace = start + len(squash(opening)) - 1
    depth = 0
    for index in range(open_brace, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace + 1:index]
    raise AssertionError(f"unbalanced braces after {opening}")


def all_sources():
    for folder in ("src", "include"):
        for path in (REPO_ROOT / folder).rglob("*"):
            if path.suffix in (".cpp", ".h", ".inl"):
                yield path


def test_switch_defined_and_read_in_one_place():
    definitions, reads = [], []
    for path in all_sources():
        text = read(path)
        if re.search(r"REXCVAR_DEFINE_\w+\(\s*fh1_frame_cost_csv\b", text):
            definitions.append(path)
        if re.search(r"REXCVAR_GET\(\s*fh1_frame_cost_csv\s*\)", text):
            reads.append(path)
    assert definitions == [SHARED], definitions
    assert reads == [SHARED], reads


def test_one_header_for_every_renderer():
    match = re.search(r"const char kCsvColumns\[\]\s*=\s*((?:\s*\"[^\"]*\")+)\s*;", read(SHARED))
    assert match, "kCsvColumns not found"
    assert string_literals(match.group(1)) == COLUMNS
    # No renderer writes a header of its own any more.
    for path in (VULKAN, D3D12):
        assert '"epoch,t,ms,' not in read(path), f"{path.name} still has its own header"
    assert "OpenCsv(\"Vulkan\"" in read(VULKAN)
    assert "OpenCsv(\"Direct3D 12\")" in read(D3D12)


def test_shared_row_is_vulkans_row():
    body = function_body(read(SHARED), "void WriteCsvRow(")
    match = re.search(r"std::fprintf\(\s*csv,((?:\s*\"[^\"]*\")+),(.*)\);", body, re.S)
    assert match, "WriteCsvRow's fprintf not found"
    assert string_literals(match.group(1)) == ROW_FORMAT
    assert re.sub(r"\s+", "", match.group(2)) == ROW_ARGUMENTS
    # Both renderers write their rows with it; Vulkan keeps its scene surface columns after it.
    vulkan = read(VULKAN)
    assert "std::fprintf(state.csv" not in vulkan
    in_order(vulkan, "fh1_frame_cost::WriteCsvRow(state.csv, frame, t, render_target_bytes,",
             "scene_surface->AppendCsvRow(scene_row);",
             "fh1_frame_cost::EndCsvRow(state.csv, now);")


def test_d3d12_writes_a_row_at_each_frame_end():
    d3d12 = read(D3D12)
    frame_end = function_body(d3d12, "void Fh1D3D12EndFrameCost(")
    in_order(frame_end, "fh1_frame_cost::OpenCsv(\"Direct3D 12\")",
             "fh1_frame_cost::D3D12CountersOn() = state.csv != nullptr;",
             "if (!state.csv) {", "return;",
             "state.cpu.EndFrame(", "fh1_frame_cost::GetBackground().Take(frame);",
             "fh1_frame_cost::WriteCsvRow(state.csv, frame, t,",
             "fh1_frame_cost::EndCsvRow(state.csv, now);", "frame = fh1_frame_cost::Frame();")
    end_submission = function_body(d3d12, "bool D3D12CommandProcessor::EndSubmission(")
    in_order(end_submission, "if (is_closing_frame) {", "frame_open_ = false;",
             "closed_frame_submissions_[(frame_current_++) % kQueueFrames]",
             "Fh1D3D12EndFrameCost();")


def test_d3d12_counters_only_while_written():
    d3d12 = read(D3D12)
    draw = function_body(d3d12, "bool D3D12CommandProcessor::IssueDraw(")
    in_order(draw, "if (fh1_frame_cost::D3D12CountersOn()) {", "++fh1_frame_cost::Current().draws;")
    fence = function_body(d3d12, "void D3D12CommandProcessor::CheckSubmissionFence(")
    waits = squash(fence).count(squash("WaitForSingleObject(fence_completion_event_, INFINITE);"))
    gated = squash(fence).count(squash("GatedTimer cost_timer(fh1_frame_cost::D3D12CountersOn(), "
                                       "fh1_frame_cost::Current().gpu_wait_ms);"))
    # The submission fence's wait (every frame in flight) is timed; the out-of-submission queue
    # operations' wait before it (rare: tile mappings) is left as it is, the block
    # test_d3d12_submission_fence.py compiles.
    assert waits == 2 and gated == 1, (waits, gated)
    in_order(fence, "submission_fence_->SetEventOnCompletion(await_submission",
             "GatedTimer cost_timer(fh1_frame_cost::D3D12CountersOn(),",
             "WaitForSingleObject(fence_completion_event_, INFINITE);")
    upload = function_body(read(D3D12_SHARED_MEMORY), "bool D3D12SharedMemory::UploadRanges(")
    in_order(upload, "const bool cost_on = fh1_frame_cost::D3D12CountersOn();",
             "GatedTimer cost_timer(cost_on, cost.upload_ms);", "if (cost_on) {",
             "cost.upload_bytes +=")
    # The gate is set only where the file is opened.
    sets = [path for path in all_sources()
            if re.search(r"D3D12CountersOn\(\)\s*=(?!=)", read(path))]
    assert sets == [D3D12], sets
    # GatedTimer reads no clock when off.
    timer = function_body(read(SHARED_HEADER), "GatedTimer(bool on, double& ms)")
    assert squash("if (ms_) start_ = std::chrono::steady_clock::now();") in squash(timer)


def test_log_lines():
    shared = read(SHARED)
    open_csv = function_body(shared, "std::FILE* OpenCsv(")
    in_order(open_csv, "REXCVAR_GET(fh1_frame_cost_csv)", "std::fopen(",
             "REXGPU_WARN(", "cannot open", "REXGPU_INFO(", "command processor writes every frame")
    assert "{}" in open_csv.split("REXGPU_INFO(")[1].split(";")[0], "the info line names the renderer"
    warn = function_body(shared, "void WarnIfCsvNotWritten(")
    in_order(warn, "if (!csv_writer && CsvRequested()) {", "REXGPU_WARN(",
             "this renderer does not write it")
    # Each writer registers in its constructor; the base warns once at Initialize.
    in_order(read(VULKAN), "VulkanCommandProcessor::VulkanCommandProcessor(",
             "fh1_frame_cost::RegisterCsvWriter(\"Vulkan\");")
    in_order(read(D3D12), "D3D12CommandProcessor::D3D12CommandProcessor(",
             "fh1_frame_cost::RegisterCsvWriter(\"Direct3D 12\");")
    initialize = function_body(read(COMMON), "bool CommandProcessor::Initialize(")
    assert "fh1_frame_cost::WarnIfCsvNotWritten();" in initialize


def test_shared_source_is_built():
    sources = read(CMAKE)
    assert re.search(r"^\s*fh1_frame_cost_csv\.cpp\s*$", sources, re.M)


def test_rows_flushed_by_time():
    # The file is never closed and every exit skips the C runtime's buffers (_Exit, TerminateProcess,
    # abort): a row's end flushes once a second has passed, and it is the CSV's only flush.
    end = function_body(read(SHARED), "void EndCsvRow(")
    in_order(end, "std::fputc('\\n', csv);", "now - last_flush >= std::chrono::seconds(1)",
             "std::fflush(csv);", "last_flush = now;")
    flushes = []
    for path in (SHARED, VULKAN, D3D12):  # where the frame cost CSV's file is held
        for match in re.finditer(r"fflush\(\s*(?:state\.)?csv\s*\)", read(path)):
            flushes.append(path)
    assert flushes == [SHARED], flushes
    for path in (VULKAN, D3D12):
        text = read(path)
        assert squash("fh1_frame_cost::EndCsvRow(state.csv, now);") in squash(text), path.name
        assert squash("std::fputc('\\n', state.csv);") not in squash(text), path.name


def test_first_frame_drains_the_other_threads_counters():
    # The first frame end starts the clocks; what the other threads counted since the start (write
    # faults, invalidations, background pipelines) is dropped, not put in the first row.
    for path, signature in ((VULKAN, "void Fh1EndFrameCost("), (D3D12, "void Fh1D3D12EndFrameCost(")):
        frame_end = function_body(read(path), signature)
        first = block_after(frame_end, "if (!state.started) {")
        in_order(first, "fh1_frame_cost::GetBackground().Take(frame);",
                 "frame = fh1_frame_cost::Frame();", "return;")


def test_row_has_one_value_per_column():
    assert len(COLUMNS.split(",")) == len(ROW_FORMAT.split(",")) == 53


def test_thread_timers_gate():
    # 1460 (FH1 #607): the thread timers run only while the frame cost CSV is written. Vulkan sets
    # the gate at every frame end, Direct3D 12 where it opens the file; nothing else sets it.
    sets = [path for path in all_sources()
            if re.search(r"ThreadTimersOn\(\)\s*\.store\(", read(path))]
    assert sorted(sets) == sorted([VULKAN, D3D12]), sets
    frame_end = function_body(read(VULKAN), "void Fh1EndFrameCost(")
    in_order(frame_end, "fh1_frame_cost::ThreadTimersOn().store(state.csv != nullptr,",
             "frame.thread_timed = state.csv != nullptr;", "if (!state.started) {")
    d3d12_end = function_body(read(D3D12), "void Fh1D3D12EndFrameCost(")
    in_order(d3d12_end, "fh1_frame_cost::OpenCsv(\"Direct3D 12\")",
             "fh1_frame_cost::ThreadTimersOn().store(state.csv != nullptr,", "if (!state.csv) {")
    # The log level plays no part any more.
    assert "MinuteLineLogged" not in read(SHARED) + read(SHARED_HEADER) + read(VULKAN)


CLOCK_CALL = re.compile(r"steady_clock::now\(\)|ThreadCpu(?:Precise|Coarse)Ms\(\)|GatedTimer")


def enclosing_condition(text: str, position: int) -> str:
    """What gates `position`: its own statement when that is a `?:`, else the condition of the
    innermost `if (...)` / `else if (...)` whose block holds it ("" when none)."""
    statement_start = max(text.rfind(c, 0, position) for c in ";{}") + 1
    statement = text[statement_start:position]
    if "?" in statement:
        return statement
    depth = 0
    for index in range(position - 1, -1, -1):
        char = text[index]
        if char == "}":
            depth += 1
        elif char == "{":
            if depth == 0:
                head = text[text.rfind(";", 0, index) + 1:index]
                match = re.search(r"\bif\s*\((.*)\)\s*$", head, re.S)
                return match.group(1) if match else ""
            depth -= 1
    return ""


def clock_reads_gated(body: str, gate: str, allowed_ungated: int = 0) -> None:
    """Every clock read in `body` sits under a test of `gate` (an `if` or a `?:`), except the
    first `allowed_ungated` ones (reads that were there before 1460)."""
    ungated = []
    for match in CLOCK_CALL.finditer(body):
        if gate not in enclosing_condition(body, match.start()):
            ungated.append(body[max(0, match.start() - 60):match.end()])
    assert len(ungated) == allowed_ungated, ungated


def test_thread_timers_read_clocks_only_when_on():
    common = read(COMMON)
    # The stall loop: its two clock reads only with the gate.
    worker = function_body(common, "void CommandProcessor::WorkerThreadMain(")
    in_order(worker, "const bool fh1_timed = fh1_frame_cost::ThreadTimersOn().load(",
             "fh1_timed ? std::chrono::steady_clock::now() :", "do {", "} while (",
             "if (fh1_timed) {", "Fh1AddRingEmpty(std::chrono::steady_clock::now() - fh1_empty_start);",
             "ReturnFromWait();")
    clock_reads_gated(worker, "fh1_timed")
    # The waits: the store part's reads only with the gate. The two reads from before 1460 (the
    # wait's start at the first miss, its end) stay as they were, ungated.
    wait = function_body(common, "bool CommandProcessor::ExecutePacketType3_WAIT_REG_MEM(")
    in_order(wait, "const bool fh1_timed = record_split_ && is_memory &&",
             "fh1_frame_cost::ThreadTimersOn().load(",
             "if (fh1_timed && store_mark == std::chrono::steady_clock::time_point{}) {",
             "if (!RecordWaitStore(", "RecordWaitProgress();", "store_mark = {};",
             "} else if (fh1_timed) {", "store_ns +=",
             "times.guest_wait_store_ms += double(store_ns) / 1e6;")
    reads = [m.start() for m in CLOCK_CALL.finditer(wait)]
    new_reads = [r for r in reads if "fh1_timed" in enclosing_condition(wait, r)]
    assert len(new_reads) == 2 and len(reads) == 5, (len(new_reads), len(reads))
    # The swap: the decoder's CPU clock only with the gate (told about untimed swaps too), and
    # one hand-off by value of all the decoder's numbers.
    swap = function_body(common, "bool CommandProcessor::ExecutePacketType3_XE_SWAP(")
    in_order(swap, "if (fh1_frame_cost::ThreadTimersOn().load(std::memory_order_relaxed)) {",
             "fh1_dec.clock.Timed(fh1_frame_cost::ThreadCpuPreciseMs(),", "} else {",
             "fh1_dec.clock.Untimed();", "fh1_dec.times.Take();", "RecordCall(",
             "fh1_times]() {", "fh1_times.AddTo(fh1_frame_cost::Current());", "IssueSwap(")
    clock_reads_gated(swap, "ThreadTimersOn")
    assert "exchange(" not in swap
    # Without the timers the recorded call carries the game waits only, and its size is checked
    # against std::function's inline storage (MSVC STL); the four numbers only with the timers.
    in_order(swap, "if (!fh1_frame_cost::ThreadTimersOn().load(std::memory_order_relaxed)) {",
             "const double guest_wait_ms = fh1_times.guest_wait_ms;",
             "frame_tag, guest_wait_ms]() {",
             "static_assert(sizeof(swap) <= 6 * sizeof(void*),", "RecordCall(std::move(swap));",
             "} else {", "frame_tag, fh1_times]() {")
    # Vulkan's present wait: timed only past the fast path, with the gate.
    await_steps = function_body(read(VULKAN), "void VulkanCommandProcessor::AwaitPresentSteps(")
    in_order(await_steps, "== present_steps_queued_) {", "return;",
             "fh1_frame_cost::GatedTimer cost_timer(",
             "fh1_frame_cost::ThreadTimersOn().load(std::memory_order_relaxed),",
             "fh1_frame_cost::Current().present_wait_ms);", "submission_thread_done_cond_.wait(")
