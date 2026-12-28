"""Source checks for fh1_gpu_profile on every renderer (patch 1440, FH1 #1085).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources: the
switches are defined and read in one place, both renderers' profiles are the shared part plus
their own timestamps, the CSV header and rows are written by the shared part only (the same bytes
as Vulkan wrote before), Direct3D 12 issues its timestamps through the deferred command list at
the submission's start and end and at each new zone, reads them only after the fence, drops the
rest of a full submission, warns once when it cannot measure, and costs a flag's test when off.

The fence test compiles a CPU fixture with CXX. It needs a C++20 compiler and no Direct3D SDK.
Run with: python -m pytest scripts/tests/test_gpu_profile_wiring.py
"""

import os
from pathlib import Path
import re
import subprocess

REPO_ROOT = Path(__file__).resolve().parents[2]
SHARED_HEADER = REPO_ROOT / "include/rex/graphics/fh1_gpu_profile.h"
SHARED = REPO_ROOT / "src/graphics/fh1_gpu_profile.cpp"
VULKAN_HEADER = REPO_ROOT / "include/rex/graphics/vulkan/fh1_gpu_profile.h"
VULKAN_PROFILE = REPO_ROOT / "src/graphics/vulkan/fh1_gpu_profile.cpp"
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"
VULKAN_COMMANDS = REPO_ROOT / "include/rex/graphics/vulkan/deferred_command_buffer.h"
VULKAN_RT = REPO_ROOT / "src/graphics/vulkan/render_target_cache.cpp"
VULKAN_TEXTURES = REPO_ROOT / "src/graphics/vulkan/texture_cache.cpp"
D3D12_HEADER = REPO_ROOT / "include/rex/graphics/d3d12/fh1_gpu_profile.h"
D3D12_PROFILE = REPO_ROOT / "src/graphics/d3d12/fh1_gpu_profile.cpp"
D3D12 = REPO_ROOT / "src/graphics/d3d12/command_processor.cpp"
D3D12_CP_HEADER = REPO_ROOT / "include/rex/graphics/d3d12/command_processor.h"
D3D12_LIST_HEADER = REPO_ROOT / "include/rex/graphics/d3d12/deferred_command_list.h"
D3D12_LIST = REPO_ROOT / "src/graphics/d3d12/deferred_command_list.cpp"
D3D12_RT = REPO_ROOT / "src/graphics/d3d12/render_target_cache.cpp"
D3D12_TEXTURES = REPO_ROOT / "src/graphics/d3d12/texture_cache.cpp"
D3D12_SHARED_MEMORY = REPO_ROOT / "src/graphics/d3d12/shared_memory.cpp"
CMAKE = REPO_ROOT / "src/graphics/CMakeLists.txt"

# The GPU profile CSV's header since 0460 (Vulkan); tools/pass_cost_report.py in Forza Horizon 1:
# ReImagined reads "window", "frames", "zone" and "ms_per_frame" by name.
COLUMNS = "window,t_s,frames,busy_ms,zone,ms_per_frame,intervals_per_frame"
# Every row (zone rows and pass rows), as Vulkan wrote it before 1440.
ROW_FORMAT = '"%u,%.1f,%" PRIu64 ",%.3f,%s,%.4f,%.2f\\n"'
SWITCHES = ("fh1_gpu_profile", "fh1_gpu_profile_csv", "fh1_gpu_profile_shaders")


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def squash(text: str) -> str:
    """Without whitespace: the checks do not depend on line breaks or indentation."""
    return re.sub(r"\s+", "", text)


def without_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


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


def test_each_switch_is_defined_and_read_in_the_shared_file_only():
    for name in SWITCHES:
        defined = []
        read_in = []
        for path in all_sources():
            text = without_comments(read(path))
            if re.search(r"REXCVAR_DEFINE_\w+\(\s*" + name + r"\s*,", text):
                defined.append(path)
            if re.search(r"REXCVAR_GET\(\s*" + name + r"\s*\)", text):
                read_in.append(path)
        assert defined == [SHARED], (name, defined)
        assert read_in == [SHARED], (name, read_in)
    shared = read(SHARED)
    # One switch for both renderers: not in a renderer's category.
    assert '"GPU/Vulkan"' not in shared and '"GPU/D3D12"' not in shared
    in_order(shared, "REXCVAR_DEFINE_DOUBLE(fh1_gpu_profile, 0.0,", "Vulkan and", "Direct3D 12")


def test_both_renderers_start_from_the_same_switch():
    for path in (VULKAN, D3D12):
        text = read(path)
        assert squash("fh1_gpu_profile::PeriodS() > 0.0") in squash(text).replace("rex::graphics::", ""), path
        assert "fh1_gpu_profile::CsvPath()" in text, path
        assert "fh1_gpu_profile::SplitByShader()" in text, path


def test_csv_header_and_rows_are_written_by_the_shared_part_only():
    shared = read(SHARED)
    assert f'const char kCsvColumns[] = "{COLUMNS}";' in shared
    start_reports = function_body(shared, "void Fh1GpuProfileCore::StartReports")
    in_order(start_reports, 'std::fopen(path.c_str(), "a")', "std::fputs(fh1_gpu_profile::kCsvColumns",
             "std::fputc('\\n', file_)")
    report = function_body(shared, "void Fh1GpuProfileCore::Report(Clock::time_point now)")
    # The zone rows, then the pass rows "pass|<label>|<class>|<layer>|<kind>".
    assert squash(report).count(squash(ROW_FORMAT)) == 2
    in_order(report, "LookupZoneName(z)", ROW_FORMAT, '"pass|" + name_of_key_(key) + "|" + kind_name',
             ROW_FORMAT, "std::fflush(file_)")
    for path in all_sources():
        if path == SHARED:
            continue
        text = read(path)
        assert COLUMNS not in text, path
        assert "busy_ms_ / frames" not in text, path
    for path in (VULKAN_PROFILE, D3D12_PROFILE):
        text = without_comments(read(path))
        for call in ("fopen", "fprintf", "fputs", "void Fh1GpuProfile::Report"):
            assert call not in text, (path, call)


def test_both_profiles_are_the_shared_part_and_hand_it_their_ticks():
    for header in (VULKAN_HEADER, D3D12_HEADER):
        text = read(header)
        assert "#include <rex/graphics/fh1_gpu_profile.h>" in text, header
        assert "class Fh1GpuProfile : public Fh1GpuProfileCore {" in text, header
    for path in (VULKAN_PROFILE, D3D12_PROFILE):
        text = read(path)
        initialize = function_body(text, "bool Fh1GpuProfile::Initialize")
        assert "StartReports(period_s, path);" in initialize, path
        shutdown = without_comments(function_body(text, "void Fh1GpuProfile::Shutdown()"))
        assert "StopReports();" in shutdown and "slot.pending = false;" in shutdown, path
        completed = function_body(text, "void Fh1GpuProfile::Completed(uint64_t completed)")
        in_order(completed, "BeginReading();", "s.submission <= completed", "slot.pending = false;",
                 "AddSubmission(slot.frame,", "EndReading();")
    # The accumulation is defined once.
    for path in all_sources():
        if path == SHARED:
            continue
        text = read(path)
        assert "::AddSubmission(" not in text, path
        assert "::DrawZone(" not in text, path


def test_vulkan_zone_names_are_the_shared_ones():
    rt = read(VULKAN_RT)
    assert "profile->TransferZone(dest_rt_key," in rt
    assert "~xfer" not in rt
    textures = read(VULKAN_TEXTURES)
    assert "profile->TextureLoadZone(" in textures
    assert "~tex" not in textures
    header = read(SHARED_HEADER)
    in_order(header, "uint16_t TransferZone(", "(uint64_t(0x7E) << 56) ^ (uint64_t(dest.key) << 24)",
             '"~xfer {} <- {}{} ({} transfers{})"')
    shared = read(SHARED)
    in_order(shared, "Fh1GpuProfileCore::TextureLoadZone(", "(uint64_t(0x7D) << 56)",
             '"~tex {} {}x{} mips {}{}{}{}{}"')
    commands = read(VULKAN_COMMANDS)
    assert "using Fh1GpuZoneScope = Fh1GpuZoneScopeOf<DeferredCommandBuffer>;" in commands
    assert "class Fh1GpuZoneScope {" not in commands


def test_d3d12_command_list_marks_zones_before_commands_and_only_with_a_profile():
    header = read(D3D12_LIST_HEADER)
    # Both command lists keep their zones in the shared tracker: a forced mark (the pass ledger's
    # tag) survives zone scopes without commands (1440; tests/fh1_gpu_profile_test.cpp runs it).
    for path in (D3D12_LIST_HEADER, VULKAN_COMMANDS):
        text = read(path)
        assert "Fh1GpuZoneTracker fh1_gpu_zones_;" in text, path
        set_zone = squash(function_body(text, "uint16_t SetFh1GpuZone(uint16_t zone)"))
        assert set_zone.startswith("returnfh1_gpu_zones_.Set(zone,fh1_gpu_profile_!=nullptr,"), path
        force = squash(function_body(text, "void Fh1ForceGpuZoneMark()"))
        assert force.startswith("fh1_gpu_zones_.Force(fh1_gpu_profile_!=nullptr,"), path
        assert "fh1_gpu_zone_marked_" not in text, path
    shared_header = read(SHARED_HEADER)
    force = function_body(shared_header, "void Force(bool profiling, bool& pending)")
    in_order(force, "marked_ = Fh1GpuProfileCore::kNoZone;", "pending = profiling;")
    assert "using Fh1GpuZoneScope = Fh1GpuZoneScopeOf<DeferredCommandList>;" in header
    source = read(D3D12_LIST)
    write = function_body(source, "void* DeferredCommandList::WriteCommand")
    # The flag's test first, then the command (the timestamp goes before it).
    in_order(write, "if (fh1_gpu_zone_pending_) [[unlikely]] {", "Fh1GpuZoneMark();", "}",
             "command_stream_.resize(")
    mark = function_body(source, "void DeferredCommandList::Fh1GpuZoneMark()")
    in_order(mark, "fh1_gpu_zone_pending_ = false;", "fh1_gpu_profile_->Mark(*this, fh1_gpu_zones_.zone());")
    # The scope does nothing without a profile.
    shared_header = read(SHARED_HEADER)
    in_order(shared_header, "class Fh1GpuZoneScopeOf {",
             "commands_(commands.fh1_gpu_profiling() ? &commands : nullptr)",
             "if (commands_)", "previous_ = commands_->SetFh1GpuZone(zone);")


def test_d3d12_profile_queries_resolve_and_read_without_waiting():
    text = read(D3D12_PROFILE)
    initialize = function_body(text, "bool Fh1GpuProfile::Initialize")
    in_order(initialize, "queue->GetTimestampFrequency(&frequency)", "!frequency",
             'fh1_gpu_profile::WarnUnavailable("Direct3D 12",', "return false;",
             "D3D12_QUERY_HEAP_TYPE_TIMESTAMP", "heap_desc.Count = kQueries;",
             "device->CreateQueryHeap(", "kHeapPropertiesReadback",
             "D3D12_RESOURCE_STATE_COPY_DEST")
    begin = function_body(text, "void Fh1GpuProfile::BeginSubmission")
    in_order(begin, "if (slot.pending) {", "NotMeasured(frame);", "return;", "slot.Start(submission, frame);",
             "current_base_ = index * kQueriesPerSlot;", "Mark(commands, commands.fh1_gpu_zone());")
    mark = function_body(text, "void Fh1GpuProfile::Mark")
    in_order(mark, "commands.Fh1GpuZoneMarked(zone);", "if (slot->Mark(zone, tag(), query, became_full)) {",
             "commands.D3DEndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, current_base_ + query);",
             "} else if (became_full) {", "++overflowed_;")
    end = function_body(text, "void Fh1GpuProfile::EndSubmission")
    in_order(end, "current_ = nullptr;", "commands.Fh1GpuZoneMarked(kOther);", "if (slot.End(query)) {",
             "commands.D3DEndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, base + query);",
             "commands.D3DResolveQueryData(heap_, D3D12_QUERY_TYPE_TIMESTAMP, base, slot.count,",
             "slot.pending = slot.count >= 2;")
    completed = function_body(text, "void Fh1GpuProfile::Completed(uint64_t completed)")
    in_order(completed, "readback_->Map(0, &read_range, &mapping)", "AddSubmission(",
             "readback_->Unmap(0, &written_range);")
    code = without_comments(text)
    # No stalls: nothing in the profile waits for the GPU.
    for wait in ("WaitForSingleObject", "SetEventOnCompletion", "GetCompletedValue", "Signal("):
        assert wait not in code, wait
    assert code.count("CreateQueryHeap(") == 1
    header = read(D3D12_HEADER)
    assert "static constexpr uint32_t kQueriesPerSlot = 8192;" in header
    vulkan_header = read(VULKAN_HEADER)
    # The same mark limit as Vulkan on Windows and Linux.
    in_order(vulkan_header, "#else", "static constexpr uint32_t kQueriesPerSlot = 8192;")


def test_d3d12_profile_fence_values(tmp_path):
    """Exercise the real dispatch, including the device removal value, on a CPU."""
    fence = function_body(read(D3D12), "void D3D12CommandProcessor::CheckSubmissionFence")
    anchor = "texture_cache_->CompletedSubmissionUpdated(submission_completed_);"
    dispatch = fence.split(anchor, 1)[1]
    assert "fh1_d3d12_gpu_profile.Completed(" in dispatch

    harness = Path(__file__).with_suffix(".cpp.in").read_text(encoding="utf-8")
    cpp = tmp_path / "profile_fence.cpp"
    cpp.write_text(harness.replace("// PROFILE_DISPATCH", dispatch), encoding="utf-8")
    binary = tmp_path / ("profile_fence.exe" if os.name == "nt" else "profile_fence")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        flags = ["/nologo", "/std:c++20", "/EHsc", "/W4", f"/Fe:{binary}"]
    else:
        flags = ["-std=c++20", "-Wall", "-Wextra", "-o", str(binary)]
    subprocess.run([cxx, *flags, str(cpp)], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([str(binary)], cwd=tmp_path, check=True, timeout=10)


def test_d3d12_command_processor_wiring():
    text = read(D3D12)
    assert "#include <rex/graphics/d3d12/fh1_gpu_profile.h>" in text
    setup = function_body(text, "bool D3D12CommandProcessor::SetupContext()")
    in_order(setup, "fh1_d3d12_gpu_profile.Initialize(device, direct_queue,",
             "deferred_command_list_.SetFh1GpuProfile(&fh1_d3d12_gpu_profile);")
    shutdown = function_body(text, "void D3D12CommandProcessor::ShutdownContext()")
    in_order(shutdown, "AwaitAllQueueOperationsCompletion();",
             "deferred_command_list_.SetFh1GpuProfile(nullptr);", "fh1_d3d12_gpu_profile.Shutdown();")
    begin = function_body(text, "bool D3D12CommandProcessor::BeginSubmission")
    in_order(begin, "if (!submission_open_) {", "deferred_command_list_.Reset();",
             "if (deferred_command_list_.fh1_gpu_profiling()) {",
             "fh1_d3d12_gpu_profile.BeginSubmission(deferred_command_list_, submission_current_,",
             "frame_current_);", "SetDescriptorHeaps")
    end = function_body(text, "bool D3D12CommandProcessor::EndSubmission")
    in_order(end, "SubmitBarriers();", "fh1_d3d12_gpu_profile.EndSubmission(deferred_command_list_);",
             "deferred_command_list_.Execute(command_list_, command_list_1_);",
             "direct_queue->Signal(submission_fence_, submission_current_++);")
    fence = function_body(text, "void D3D12CommandProcessor::CheckSubmissionFence")
    in_order(fence, "submission_completed_ = submission_fence_->GetCompletedValue();",
             "if (submission_completed_ <= submission_completed_before) {",
             "fh1_d3d12_gpu_profile.Completed(submission_completed_);")
    draw = function_body(text, "bool D3D12CommandProcessor::IssueDraw(")
    # The draw's zone is set before Update; the transfers are timed inside it (1440).
    in_order(draw, "if (deferred_command_list_.fh1_gpu_profiling()) {",
             "deferred_command_list_.SetFh1GpuZone(", "Fh1D3D12DrawGpuZone(regs,",
             "render_target_cache_->Update(", "pipeline_cache_->ConfigurePipeline(")
    assert "Fh1GpuProfile::kTransfer" not in draw
    swap = function_body(text, "void D3D12CommandProcessor::IssueSwap")
    in_order(swap, "BeginSubmission(true)", "Fh1GpuZoneScope gpu_zone(deferred_command_list_, Fh1GpuProfile::kSwap);")
    copy = function_body(text, "bool D3D12CommandProcessor::IssueCopy()")
    in_order(copy, "BeginSubmission(true)", "Fh1GpuProfile::kResolve);", "render_target_cache_->Resolve(")
    readback = function_body(text, "bool D3D12CommandProcessor::IssueCopy_ReadbackResolvePath()")
    in_order(readback, "if (!written_length) {", "Fh1GpuProfile::kReadback);", "D3DCopyBufferRegion")
    tag = function_body(text, "void D3D12CommandProcessor::Fh1PassLedgerTag(uint32_t tag)")
    in_order(tag, "if (!deferred_command_list_.fh1_gpu_profiling()) {", "return;",
             "fh1_d3d12_gpu_profile.SetTag(tag);", "deferred_command_list_.Fh1ForceGpuZoneMark();")
    started = function_body(text, "void D3D12CommandProcessor::Fh1PassLedgerStarted()")
    in_order(started, "fh1_d3d12_gpu_profile.SetTagNames(", "Fh1PassLedgerTagKey(tag)",
             "Fh1PassLedgerKeyName(key)")
    header = read(D3D12_CP_HEADER)
    assert "void Fh1PassLedgerTag(uint32_t tag) override;" in header
    assert "void Fh1PassLedgerStarted() override;" in header


def test_d3d12_render_target_cache_and_uploads_name_their_zones():
    rt = read(D3D12_RT)
    resolve = function_body(rt, "bool D3D12RenderTargetCache::Resolve(")
    in_order(resolve, "Fh1GpuProfile::kResolveDirect);", "TryResolveCopyDirectly(",
             "Fh1GpuProfile::kResolveDump);", "DumpRenderTargets(",
             "Fh1GpuProfile::kResolveClear);", "case Path::kHostRenderTargets:",
             "case Path::kPixelShaderInterlock:")
    update = function_body(rt, "bool D3D12RenderTargetCache::Update(")
    # Host render targets: the transfers in kTransfer, the binding after the scope (its draw's
    # zone); rasterizer-ordered views write no command here (their barriers go with the draw).
    in_order(update, "case Path::kHostRenderTargets: {", "{", "Fh1GpuProfile::kTransfer);",
             "PerformTransfersAndResolveClears(", "}", "SetCommandListRenderTargets(",
             "case Path::kPixelShaderInterlock: {")
    assert update.count("Fh1GpuZoneScope") == 1
    transfers = function_body(rt, "void D3D12RenderTargetCache::PerformTransfersAndResolveClears(")
    in_order(transfers, "// Perform the transfers and clears.", "std::optional<Fh1GpuZoneScope> gpu_zone;",
             "profile->TransferZone(dest_rt_key,", "D3DOMSetRenderTargets")
    textures = read(D3D12_TEXTURES)
    load = function_body(textures, "bool D3D12TextureCache::LoadTextureDataFromResidentMemoryImpl(")
    in_order(load, "profile->TextureLoadZone(", "Fh1GpuZoneScope gpu_zone(command_list, gpu_zone_id);")
    uploads = function_body(read(D3D12_SHARED_MEMORY), "bool D3D12SharedMemory::UploadRanges(")
    in_order(uploads, "Fh1GpuProfileCore::kUpload);", "CommitUAVWritesAndTransitionBuffer(")


def test_warning_once_when_the_device_cannot_measure():
    shared = read(SHARED)
    warn = function_body(shared, "void WarnUnavailable(const char* renderer, const char* reason)")
    in_order(warn, "static std::atomic<bool> warned{false};", "if (warned.exchange(true)) {",
             "return;", "REXGPU_WARN(")
    vulkan = read(VULKAN_PROFILE)
    assert 'fh1_gpu_profile::WarnUnavailable("Vulkan", "the graphics queue has no timestamps");' in vulkan


def test_both_new_sources_are_built():
    cmake = read(CMAKE)
    assert re.search(r"\n\s+fh1_gpu_profile\.cpp\n", cmake)
    assert re.search(r"\n\s+d3d12/fh1_gpu_profile\.cpp\n", cmake)
    assert re.search(r"\n\s+vulkan/fh1_gpu_profile\.cpp\n", cmake)
    tests = read(REPO_ROOT / "tests/CMakeLists.txt")
    in_order(tests, "add_executable(fh1_gpu_profile_test fh1_gpu_profile_test.cpp",
             "${PROJECT_SOURCE_DIR}/src/graphics/fh1_gpu_profile.cpp)",
             "add_test(NAME fh1.gpu_profile COMMAND fh1_gpu_profile_test)")
