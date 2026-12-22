// FH1 (#1198): the frame cost CSV, shared by the command processors that write it
// (fh1_frame_cost_csv.h).

#include "fh1_frame_cost_csv.h"

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

#if REX_PLATFORM_WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if REX_ARCH_AMD64
#include <intrin.h>
#endif
#else
#include <time.h>
#endif

// The one definition of the switch, for every renderer of this plugin.
REXCVAR_DEFINE_STRING(fh1_frame_cost_csv, "", "GPU",
                      "Testing: write what the command processor did in every frame (draws, "
                      "textures, uploads, pipelines, render targets, waits) to this CSV file "
                      "(Vulkan and Direct3D 12)")
    .debug_only();

namespace rex::graphics::fh1_frame_cost {

// FH1 (#607, patch 1460): the last five are the thread timers (fh1_frame_cost.h Frame).
const char kCsvColumns[] =
    "epoch,t,ms,cpu_ms,gpu_wait_ms,guest_wait_ms,draws,textures_created,texture_created_bytes,"
    "texture_create_ms,texture_loads,texture_load_bytes,texture_load_ms,textures_evicted,"
    "texture_evicted_bytes,upload_bytes,upload_ms,shaders,shader_ms,pipelines,pipeline_ms,"
    "render_targets,render_target_bytes,render_target_ms,render_target_trims,"
    "texture_total_mb,render_target_total_mb,render_target_count,readbacks,readback_bytes,"
    "readback_ms,readback_wait_ms,readbacks_skipped,cpu_per_frame,readbacks_deferred,"
    "bg_pipelines,bg_pipeline_ms,bg_pipeline_max_ms,cpu_write_faults,cpu_write_fault_ms,"
    "held,skipped_draws,queued_ahead,readback_buffers_created,readback_buffers_freed,"
    "readback_free_ms,cpu_invalidations,cpu_invalidation_ms,"
    "decoder_cpu_ms,ring_empty_ms,guest_wait_store_ms,guest_wait_other_ms,present_wait_ms";

bool CsvRequested() {
  const std::string path = REXCVAR_GET(fh1_frame_cost_csv);
  return !path.empty();
}

std::FILE* OpenCsv(const char* renderer, const char* extra_columns) {
  const std::string path = REXCVAR_GET(fh1_frame_cost_csv);
  if (path.empty()) {
    return nullptr;
  }
  std::FILE* csv = std::fopen(path.c_str(), "w");
  if (!csv) {
    REXGPU_WARN("Frame cost CSV ({}): cannot open {} for writing", renderer, path);
    return nullptr;
  }
  std::fputs(kCsvColumns, csv);
  if (extra_columns) {
    std::fputs(extra_columns, csv);
  }
  std::fputc('\n', csv);
  REXGPU_INFO("Frame cost CSV: the {} command processor writes every frame to {}", renderer, path);
  return csv;
}

void WriteCsvRow(std::FILE* csv, const Frame& frame, double t, uint64_t render_target_bytes,
                 uint32_t render_target_count) {
  std::fprintf(
      csv,
      "%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%u,%u,%llu,%.3f,%u,%llu,%.3f,%u,%llu,%llu,%.3f,%u,"
      "%.3f,%u,%.3f,%u,%llu,%.3f,%u,%.1f,%.1f,%u,%u,%llu,%.3f,%.3f,%u,%d,%u,"
      "%u,%.3f,%.3f,%u,%.3f,%u,%u,%u,%u,%u,%.3f,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f",
      std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(), t,
      frame.ms, frame.cpu_ms, frame.gpu_wait_ms, frame.guest_wait_ms, frame.draws,
      frame.textures_created, (unsigned long long)frame.texture_created_bytes,
      frame.texture_create_ms, frame.texture_loads, (unsigned long long)frame.texture_load_bytes,
      frame.texture_load_ms, frame.textures_evicted,
      (unsigned long long)frame.texture_evicted_bytes, (unsigned long long)frame.upload_bytes,
      frame.upload_ms, frame.shaders, frame.shader_ms, frame.pipelines, frame.pipeline_ms,
      frame.render_targets, (unsigned long long)frame.render_target_bytes, frame.render_target_ms,
      frame.render_target_trims, double(TextureBytes()) / 1048576.0,
      double(render_target_bytes) / 1048576.0, render_target_count, frame.readbacks,
      (unsigned long long)frame.readback_bytes, frame.readback_ms, frame.readback_wait_ms,
      frame.readbacks_skipped, int(frame.cpu_per_frame), frame.readbacks_deferred,
      frame.bg_pipelines, frame.bg_pipeline_ms, frame.bg_pipeline_max_ms, frame.cpu_write_faults,
      frame.cpu_write_fault_ms, frame.held, frame.skipped_draws, frame.queued_ahead,
      frame.readback_buffers_created, frame.readback_buffers_freed, frame.readback_free_ms,
      frame.cpu_invalidations, frame.cpu_invalidation_ms, frame.decoder_cpu_ms, frame.ring_empty_ms,
      frame.guest_wait_store_ms, frame.GuestWaitOtherMs(), frame.present_wait_ms);
}

bool MinuteLineLogged() {
  const auto* logger = rex::GetLoggerRaw(rex::log::gpu());
  return logger && logger->should_log(spdlog::level::info);
}

void EndCsvRow(std::FILE* csv, std::chrono::steady_clock::time_point now) {
  // One file at a time (one command processor), on the command processor thread.
  static std::chrono::steady_clock::time_point last_flush;
  std::fputc('\n', csv);
  if (last_flush == std::chrono::steady_clock::time_point() ||
      now - last_flush >= std::chrono::seconds(1)) {
    std::fflush(csv);
    last_flush = now;
  }
}

namespace {
const char* csv_writer = nullptr;  // set by the writing command processor's constructor
}  // namespace

void RegisterCsvWriter(const char* renderer) {
  csv_writer = renderer;
}

void WarnIfCsvNotWritten() {
  if (!csv_writer && CsvRequested()) {
    REXGPU_WARN(
        "Frame cost CSV: fh1_frame_cost_csv is set, but this renderer does not write it "
        "(Vulkan and Direct3D 12 do); no file will be written");
  }
}

double ThreadCpuPreciseMs() {
#if REX_PLATFORM_WIN32
#if REX_ARCH_AMD64
  static const double cycles_per_ms = [] {
    int regs[4] = {};
    __cpuid(regs, int(0x80000000u));
    const uint32_t max_extended_leaf = uint32_t(regs[0]);
    uint32_t edx = 0;
    if (max_extended_leaf >= 0x80000007u) {
      __cpuid(regs, int(0x80000007u));
      edx = uint32_t(regs[3]);
    }
    if (!InvariantTsc(max_extended_leaf, edx))
      return 0.0;
    LARGE_INTEGER frequency, first, last;
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&first))
      return 0.0;
    const uint64_t tsc_first = __rdtsc();
    do {
      QueryPerformanceCounter(&last);
    } while (last.QuadPart - first.QuadPart < frequency.QuadPart / 500);
    const uint64_t tsc_last = __rdtsc();
    return CyclesPerMs(tsc_first, tsc_last, first.QuadPart, last.QuadPart, frequency.QuadPart);
  }();
  ULONG64 cycles = 0;
  if (cycles_per_ms <= 0 || !QueryThreadCycleTime(GetCurrentThread(), &cycles))
    return -1;
  return CyclesToMs(cycles, cycles_per_ms);
#else
  return -1;
#endif
#else
  timespec ts;
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
    return -1;
  return double(ts.tv_sec) * 1000.0 + double(ts.tv_nsec) / 1.0e6;
#endif
}

double ThreadCpuCoarseMs() {
#if REX_PLATFORM_WIN32
  FILETIME creation, exited, kernel, user;
  if (!GetThreadTimes(GetCurrentThread(), &creation, &exited, &kernel, &user))
    return -1;
  const auto units = [](const FILETIME& f) {
    return uint64_t(f.dwHighDateTime) << 32 | uint64_t(f.dwLowDateTime);
  };
  return ThreadTimesToMs(units(kernel), units(user));
#else
  return -1;
#endif
}

}  // namespace rex::graphics::fh1_frame_cost
