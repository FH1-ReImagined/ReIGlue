#pragma once
// FH1 (#640, #1085): GPU time per kind of work and per pass (fh1_gpu_profile seconds), the part
// every renderer shares: the switch, the kinds of work ("zones") and their names, the pass
// ledger's tags, the sums, the log lines and the CSV.
//
// A renderer writes the timestamps: before the first command of a new zone and at the start and
// end of each submission, so the time between two timestamps is the GPU's time for the commands
// of the zone between them (Vulkan: a query pool per submission,
// rex/graphics/vulkan/fh1_gpu_profile.h; Direct3D 12: a timestamp query heap,
// rex/graphics/d3d12/fh1_gpu_profile.h). When a submission has completed it hands its ticks to
// AddSubmission. Every renderer writes the same log lines and the same CSV (one header, the same
// rows), so tools/pass_cost_report.py in Forza Horizon 1: ReImagined reads them all.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/platform.h>

namespace rex::graphics {

namespace fh1_gpu_profile {

// The switch, read here only: every this many seconds a report (0 = off).
double PeriodS();
// fh1_gpu_profile_csv: the CSV the reports are appended to (empty: the log only).
std::string CsvPath();
// fh1_gpu_profile_shaders: render passes split by pixel shader.
bool SplitByShader();

// The CSV's header (without the line's end): its readers use the names.
extern const char kCsvColumns[];

// The switch is set and this renderer cannot measure (`reason`): a warning, once per process.
void WarnUnavailable(const char* renderer, const char* reason);

}  // namespace fh1_gpu_profile

class Fh1GpuProfileCore {
 public:
  enum Zone : uint16_t {
    kOther,          // anything not named below (draw setup, barriers)
    kUpload,         // guest memory the CPU wrote, copied into the shared memory
    kTextureLoad,    // textures untiled / converted from the shared memory
    kTransfer,       // render target ownership transfers (EDRAM aliasing)
    kResolve,        // resolve copies to the shared memory (compute)
    kResolveDump,    // render targets dumped to the EDRAM buffer for a resolve
    kResolveDirect,  // resolves copied directly from the host render target
    kResolveClear,   // the clears of resolves
    kReadback,       // resolves and memexports copied back to the CPU
    kSwap,           // the swap: gamma, the front buffer copy, the HUD masks
    kEffects,        // FH1 additions: ambient occlusion, SMAA, DLSS / FSR 3
    kLease,          // FH1 1580: the shadow lease's writes, compares and poison fills
#if REX_PLATFORM_MAC
    kQueryOverflow,  // mixed zones after a submission fills its timestamp pool
    kResolveMirror2x,
    kResolveMirrorOther,
#endif
    kFixedCount,
  };
  static constexpr uint16_t kFirstDrawZone = 32;
  // FindZone's answer for a zone not named yet.
  static constexpr uint16_t kNoZone = 0xFFFF;

  Fh1GpuProfileCore(const Fh1GpuProfileCore&) = delete;
  Fh1GpuProfileCore& operator=(const Fh1GpuProfileCore&) = delete;

  // The zone of a render pass's draws, named on its first use (Vulkan: by its host render pass
  // and framebuffer size).
  uint16_t DrawZone(uint64_t key, uint32_t width, uint32_t height, uint32_t msaa_log2,
                    const char* depth, const char* const* colors, uint32_t color_count,
                    uint64_t pixel_shader);
  // 1085: the zone of a render pass's draws named by the guest's surface (pitch in pixels,
  // MSAA, the formats written), for a renderer without a host render pass (Direct3D 12, both
  // render target paths). `key` identifies the surface; the pixel shader is added here.
  uint16_t SurfaceDrawZone(uint64_t key, uint32_t pitch, uint32_t msaa_log2, const char* depth,
                           const char* const* colors, uint32_t color_count,
                           uint64_t pixel_shader);
  // Any other named zone (a kind of transfer, a texture format): kNoZone if not named yet.
  uint16_t FindZone(uint64_t key) const {
    auto it = draw_zones_.find(key);
    return it != draw_zones_.end() ? it->second : kNoZone;
  }
  uint16_t AddZone(uint64_t key, std::string name);

  // The ownership transfers into one render target, named by their destination and first source
  // ("~xfer ..."). RenderTargetKey: RenderTargetCache::RenderTargetKey (its key and
  // GetDebugName); `source` null when there is none (a resolve clear only).
  template <typename RenderTargetKey>
  uint16_t TransferZone(const RenderTargetKey& dest, const RenderTargetKey* source,
                        bool host_depth_source, size_t transfers, bool resolve_clear) {
    const uint64_t key = (uint64_t(0x7E) << 56) ^ (uint64_t(dest.key) << 24) ^
                         (source ? uint64_t(source->key) * 0x9E3779B1ull : 0) ^
                         (host_depth_source ? 0x5555 : 0) ^ (uint64_t(transfers) << 50);
    uint16_t zone = FindZone(key);
    if (zone == kNoZone) {
      zone = AddZone(key, fmt::format("~xfer {} <- {}{} ({} transfers{})", dest.GetDebugName(),
                                      source ? source->GetDebugName() : std::string("none"),
                                      host_depth_source ? " +host depth" : "", transfers,
                                      resolve_clear ? ", clear" : ""));
    }
    return zone;
  }
  // A texture load, named by format, size and scaling ("~tex ...").
  uint16_t TextureLoadZone(uint32_t format, const char* format_name, uint32_t width,
                           uint32_t height, uint32_t mip_max_level, bool scaled_resolve,
                           bool load_base, bool load_mips, bool rows_after_resolve);

  // FH1 (0670): the pass ledger's tag of the commands recorded from now on (the caller makes the
  // next command write a timestamp: the command list's Fh1ForceGpuZoneMark). With names set,
  // every interval is also summed by the tag's key (its segment label and draw class), and each
  // report adds a CSV row per key and kind of work, its zone "pass|<label>|<class>|<layer>|<kind>".
  // Tag 0 is no segment: such intervals are "unlabelled".
  void SetTag(uint32_t tag) { tag_ = tag; }
  void SetTagNames(std::function<uint64_t(uint32_t)> key_of_tag,
                   std::function<std::string(uint64_t)> name_of_key) {
    key_of_tag_ = std::move(key_of_tag);
    name_of_key_ = std::move(name_of_key);
  }

 protected:
  Fh1GpuProfileCore() = default;
  // The CSV is closed here too (a renderer's own objects go with its Shutdown).
  ~Fh1GpuProfileCore() {
    if (file_)
      std::fclose(file_);
  }

  using Clock = std::chrono::steady_clock;

  // When the renderer can measure: a report every period_s (at least 1 s), also appended to the
  // CSV at `path` when it is not empty (its header first). StopReports closes the CSV. `start`
  // (the reports' t_s 0) and EndReading's `now` are parameters for tests/fh1_gpu_profile_test.cpp.
  void StartReports(double period_s, const std::string& path,
                    Clock::time_point start = Clock::now());
  void StopReports();
  double report_period_s() const { return period_s_; }
  bool csv_open() const { return file_ != nullptr; }
  uint32_t tag() const { return tag_; }

  // One reading of the submissions completed since the last one: BeginReading, AddSubmission for
  // each in submission order (so that a frame's submissions count one frame), EndReading (which
  // reports losses each period and holds a previously counted frame's tail until a new frame).
  // `ticks[i]` is timestamp i, `zones[i]` and `tags[i]` the zone and tag of the interval it starts.
  // The last timestamp only ends an interval. Intervals over a second are left out.
  void BeginReading();
  void AddSubmission(uint64_t frame, const uint64_t* ticks, const uint16_t* zones,
                     const uint32_t* tags, uint32_t count, uint64_t tick_mask,
                     double ms_per_tick);
  void EndReading(Clock::time_point now = Clock::now());

  // 1440: a submission of `frame` that is not measured (its slot not read yet, or its results not
  // readable). The log line counts them and the distinct frames they belong to in the window. A
  // frame with some submissions measured still counts in the frames, so its ms a frame is low by
  // what was not measured; a frame with none measured is not counted at all. The skips are counted
  // when they happen and the frames when they are read, so the two can fall in different windows.
  void NotMeasured(uint64_t frame);
  // This window's counts so far (tests/fh1_gpu_profile_test.cpp).
  uint64_t not_measured() const { return skipped_; }
  uint64_t not_measured_frames() const { return uint64_t(skipped_frames_.size()); }
  // Submissions whose timestamps ran out (Fh1GpuProfileSlot::Mark), once each.
  uint64_t overflowed_ = 0;

 private:
  struct ZoneSum {
    double ms = 0.0;
    uint64_t intervals = 0;
  };

  void Report(Clock::time_point now);
  void ResetWindow(bool keep_measurements);
  const char* LookupZoneName(uint16_t zone) const;
  void AddTagged(uint32_t tag, uint16_t kind, double ms);

  double period_s_ = 10.0;
  std::FILE* file_ = nullptr;
  std::chrono::steady_clock::time_point window_start_{};
  std::chrono::steady_clock::time_point start_{};
  std::vector<ZoneSum> sums_;
  double busy_ms_ = 0.0;
  uint64_t submissions_ = 0, frames_ = 0;
  std::optional<uint64_t> last_frame_;
  bool deferred_report_ = false;
  uint64_t skipped_ = 0;
  std::unordered_set<uint64_t> skipped_frames_;  // the window's frames with a submission skipped
  uint32_t window_ = 0;
  std::unordered_map<uint64_t, uint16_t> draw_zones_;
  std::vector<std::string> draw_names_;
  // FH1 (0670): the pass ledger's tags.
  uint32_t tag_ = 0;
  std::function<uint64_t(uint32_t)> key_of_tag_;
  std::function<std::string(uint64_t)> name_of_key_;
  // Per key (label << 8 | slot) and kind (a fixed zone, or kFirstDrawZone for all the draws).
  std::unordered_map<uint64_t, ZoneSum> tag_sums_[kFirstDrawZone + 1];
  // Intervals whose segment had not ended when its results were read (a wait for the GPU in the
  // middle of a segment): named at the next reading, or unlabelled at the report.
  struct PendingTag {
    uint32_t tag;
    uint16_t kind;
    double ms;
  };
  std::vector<PendingTag> pending_tags_;
};

// 1440: one submission's timestamps, the same rule on both renderers (Vulkan's macOS pools keep
// their own overflow zone). Query i starts the interval of zones[i] and tags[i]; the last query
// of the slot is kept for the submission's end. A submission that reaches it takes no more marks
// ("full", counted once) and gets no end timestamp: its intervals up to the last mark are kept,
// the rest is not measured, and no interval spans several zones or passes.
struct Fh1GpuProfileSlot {
  uint64_t submission = 0;
  uint64_t frame = 0;
  uint32_t count = 0;
  bool pending = false;  // ended, its results not read yet
  bool full = false;
  std::vector<uint16_t> zones;
  std::vector<uint32_t> tags;

  void Resize(uint32_t capacity) {
    zones.resize(capacity);
    tags.resize(capacity);
  }
  uint32_t capacity() const { return uint32_t(zones.size()); }
  void Start(uint64_t submission_index, uint64_t frame_index) {
    submission = submission_index;
    frame = frame_index;
    count = 0;
    full = false;
  }
  // A mark: true and the query to write, or false when full (became_full the first time).
  bool Mark(uint16_t zone, uint32_t tag, uint32_t& query, bool& became_full) {
    became_full = false;
    if (full)
      return false;
    if (count + 1 >= capacity()) {
      full = true;
      became_full = true;
      return false;
    }
    zones[count] = zone;
    tags[count] = tag;
    query = count++;
    return true;
  }
  // The end: true and the query to write (its own zone is not used), or false when full.
  bool End(uint32_t& query) {
    if (full || count >= capacity())
      return false;
    zones[count] = 0;
    tags[count] = 0;
    query = count++;
    return true;
  }
};

// 1440: the zone a command list records in and the one its last timestamp started, for both
// renderers' command lists. `pending` is the command list's flag: the next command written gets a
// timestamp first.
class Fh1GpuZoneTracker {
 public:
  // Returns the previous zone. A zone left without commands of its own back to the marked one
  // needs no timestamp.
  uint16_t Set(uint16_t zone, bool profiling, bool& pending) {
    const uint16_t previous = zone_;
    zone_ = zone;
    pending = profiling && zone != marked_;
    return previous;
  }
  // A timestamp starting `zone` was written.
  void Marked(uint16_t zone, bool& pending) {
    marked_ = zone;
    pending = false;
  }
  // The pass ledger's tag changed: the next command gets a timestamp even in the zone that was
  // marked, whatever zone scopes open and close (without commands) before it. No zone is
  // Fh1GpuProfileCore::kNoZone (AddZone, DrawZone and SurfaceDrawZone stop below it).
  void Force(bool profiling, bool& pending) {
    marked_ = Fh1GpuProfileCore::kNoZone;
    pending = profiling;
  }
  uint16_t zone() const { return zone_; }

 private:
  uint16_t zone_ = 0;
  uint16_t marked_ = 0;
};

// The zone of the commands recorded in a scope, for a renderer's command list (Vulkan's
// DeferredCommandBuffer, Direct3D 12's DeferredCommandList: SetFh1GpuZone, fh1_gpu_profiling).
// Without a profile it does nothing but that test (1085; the zone is only read with a profile,
// which is set before the first command and never changes).
template <typename Commands>
class Fh1GpuZoneScopeOf {
 public:
  Fh1GpuZoneScopeOf(Commands& commands, uint16_t zone)
      : commands_(commands.fh1_gpu_profiling() ? &commands : nullptr) {
    if (commands_)
      previous_ = commands_->SetFh1GpuZone(zone);
  }
  ~Fh1GpuZoneScopeOf() {
    if (commands_)
      commands_->SetFh1GpuZone(previous_);
  }
  Fh1GpuZoneScopeOf(const Fh1GpuZoneScopeOf&) = delete;
  Fh1GpuZoneScopeOf& operator=(const Fh1GpuZoneScopeOf&) = delete;

 private:
  Commands* commands_;
  uint16_t previous_ = 0;
};

}  // namespace rex::graphics
