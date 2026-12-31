// FH1 (#640, #1085): GPU time per kind of work and per pass, the part every renderer shares
// (rex/graphics/fh1_gpu_profile.h).
#include <rex/graphics/fh1_gpu_profile.h>

#include <rex/cvar.h>
#include <rex/logging.h>

#include <algorithm>
#include <atomic>
#include <cinttypes>

// The one definition of the switches, for every renderer of this plugin.
REXCVAR_DEFINE_DOUBLE(fh1_gpu_profile, 0.0, "GPU",
                      "Testing: every this many seconds, log the GPU time of the command "
                      "processor's work by kind and render pass (GPU timestamps; Vulkan and "
                      "Direct3D 12); 0 = off")
    .debug_only();
REXCVAR_DEFINE_STRING(fh1_gpu_profile_csv, "", "GPU",
                      "Testing: also append fh1_gpu_profile's reports to this CSV file")
    .debug_only();
REXCVAR_DEFINE_BOOL(fh1_gpu_profile_shaders, false, "GPU",
                    "Testing: fh1_gpu_profile splits render passes by pixel shader")
    .debug_only();

namespace rex::graphics {

namespace fh1_gpu_profile {

double PeriodS() {
  return REXCVAR_GET(fh1_gpu_profile);
}

std::string CsvPath() {
  return REXCVAR_GET(fh1_gpu_profile_csv);
}

bool SplitByShader() {
  return REXCVAR_GET(fh1_gpu_profile_shaders);
}

const char kCsvColumns[] = "window,t_s,frames,busy_ms,zone,ms_per_frame,intervals_per_frame";

void WarnUnavailable(const char* renderer, const char* reason) {
  static std::atomic<bool> warned{false};
  if (warned.exchange(true)) {
    return;
  }
  REXGPU_WARN("FH1 GPU profile ({}): fh1_gpu_profile is set, but {}; off", renderer, reason);
}

}  // namespace fh1_gpu_profile

namespace {
constexpr uint64_t UnlabelledKey(uint32_t tag) {
  return uint64_t(0xFF000000u) << 8 | (tag & 31);
}

const char* const kFixedNames[Fh1GpuProfileCore::kFixedCount] = {
    "other", "upload", "texture load", "rt transfer", "resolve copy", "resolve dump",
    "resolve direct", "resolve clear", "readback", "swap", "fh1 effects", "lease",
#if REX_PLATFORM_MAC
    "query overflow", "resolve mirror 2x32", "resolve mirror other",
#endif
};
}  // namespace

void Fh1GpuProfileCore::StartReports(double period_s, const std::string& path,
                                     Clock::time_point start) {
  period_s_ = std::max(period_s, 1.0);
  sums_.resize(kFirstDrawZone);
  if (!path.empty() && !file_) {
    file_ = std::fopen(path.c_str(), "a");
    if (file_) {
      std::fputs(fh1_gpu_profile::kCsvColumns, file_);
      std::fputc('\n', file_);
    }
  }
  start_ = window_start_ = start;
}

void Fh1GpuProfileCore::StopReports() {
  if (deferred_report_) {
    REXGPU_INFO("FH1 GPU profile: {:.3f} ms held at shutdown, no new frame to report", busy_ms_);
  }
  if (file_) {
    std::fclose(file_);
    file_ = nullptr;
  }
  // Both renderers reuse the profile object. Leave incomplete windows out of the CSV and
  // drop the old command processor's pass callbacks, but keep window numbers unique on append.
  ResetWindow(false);
  last_frame_.reset();
  tag_ = 0;
  key_of_tag_ = {};
  name_of_key_ = {};
}

void Fh1GpuProfileCore::AddTagged(uint32_t tag, uint16_t kind, double ms) {
  uint64_t key = key_of_tag_(tag);
  if (key == ~uint64_t(0)) {
    pending_tags_.push_back({tag, kind, ms});
    return;
  }
  // A single frame can span arbitrarily many periods. Beyond one ledger ring of keys per
  // kind, keep accumulating new late labels by class until the next measured frame.
  constexpr size_t kMaxLateKeysPerKind = 8192;  // kLabelRing in fh1_pass_ledger.cpp.
  auto& sums = tag_sums_[kind];
  if (deferred_report_ && !frames_ && sums.size() >= kMaxLateKeysPerKind && !sums.contains(key)) {
    key = UnlabelledKey(tag);
  }
  ZoneSum& sum = sums[key];
  sum.ms += ms;
  ++sum.intervals;
}

void Fh1GpuProfileCore::BeginReading() {
  if (!pending_tags_.empty() && key_of_tag_) {
    // The segments of the previous reading's open intervals may have ended since.
    std::vector<PendingTag> pending;
    pending.swap(pending_tags_);
    for (const PendingTag& p : pending)
      AddTagged(p.tag, p.kind, p.ms);
  }
}

void Fh1GpuProfileCore::AddSubmission(uint64_t frame, const uint64_t* ticks,
                                      const uint16_t* zones, const uint32_t* tags, uint32_t count,
                                      uint64_t tick_mask, double ms_per_tick) {
  ++submissions_;
  if (frame != last_frame_) {
    last_frame_ = frame;
    ++frames_;
  }
  for (uint32_t i = 1; i < count; ++i) {
    const double ms = double((ticks[i] - ticks[i - 1]) & tick_mask) * ms_per_tick;
    // A wrapped or reordered pair (should not happen within a command buffer).
    if (ms > 1000.0) continue;
    const uint16_t zone = zones[i - 1];
    if (zone >= sums_.size()) sums_.resize(zone + 1);
    sums_[zone].ms += ms;
    ++sums_[zone].intervals;
    busy_ms_ += ms;
    if (file_ && key_of_tag_)
      AddTagged(tags[i - 1], std::min<uint16_t>(zone, kFirstDrawZone), ms);
  }
}

void Fh1GpuProfileCore::EndReading(Clock::time_point now) {
  if ((deferred_report_ && frames_) ||
      std::chrono::duration<double>(now - window_start_).count() >= period_s_) {
    Report(now);
    window_start_ = now;
  }
}

void Fh1GpuProfileCore::NotMeasured(uint64_t frame) {
  ++skipped_;
  // Exact: a failed read of an older frame can come between two skips of the newest one.
  skipped_frames_.insert(frame);
}

const char* Fh1GpuProfileCore::LookupZoneName(uint16_t zone) const {
  if (zone < kFixedCount) return kFixedNames[zone];
  if (zone >= kFirstDrawZone && size_t(zone - kFirstDrawZone) < draw_names_.size())
    return draw_names_[zone - kFirstDrawZone].c_str();
  return "?";
}

void Fh1GpuProfileCore::Report(Clock::time_point now) {
  // Close unnamed segments at each deadline even when the CSV rows have to wait.
  for (const PendingTag& p : pending_tags_) {
    ZoneSum& sum = tag_sums_[p.kind][UnlabelledKey(p.tag)];
    sum.ms += p.ms;
    ++sum.intervals;
  }
  if (!frames_ && submissions_) {
    // All measurements belong to the last frame of the previous report. Keep its time
    // without counting that frame twice. Loss counts still belong to this period alone.
    if (skipped_ || overflowed_) {
      REXGPU_INFO(
          "FH1 GPU profile: holding {:.3f} ms for the next measured frame "
          "(last {:.0f} s, {} not measured in {} frames, {} full)",
          busy_ms_, std::chrono::duration<double>(now - window_start_).count(), skipped_,
          skipped_frames_.size(), overflowed_);
    }
    ResetWindow(true);
    return;
  }
  if (!frames_ && (skipped_ || overflowed_)) {
    // 1440: a window without a measured submission still says what it lost.
    REXGPU_INFO(
        "FH1 GPU profile: no submission measured in the last {:.0f} s ({} not measured in {} "
        "frames, {} full)",
        std::chrono::duration<double>(now - window_start_).count(), skipped_,
        skipped_frames_.size(), overflowed_);
  }
  if (frames_) {
    const double frames = double(frames_);
    std::vector<uint16_t> order;
    for (uint16_t z = 0; z < sums_.size(); ++z) {
      if (sums_[z].intervals) order.push_back(z);
    }
    std::sort(order.begin(), order.end(),
              [this](uint16_t a, uint16_t b) { return sums_[a].ms > sums_[b].ms; });
    // Kinds: all draws together, then each fixed zone; then the costliest draw zones.
    double draws = 0.0;
    for (uint16_t z = kFirstDrawZone; z < sums_.size(); ++z) {
      if (LookupZoneName(z)[0] != '~') draws += sums_[z].ms;
    }
    std::string kinds = fmt::format("draws {:.2f}", draws / frames);
    for (uint16_t z = 0; z < kFixedCount && z < sums_.size(); ++z) {
      if (sums_[z].intervals) kinds += fmt::format(", {} {:.2f}", kFixedNames[z], sums_[z].ms / frames);
    }
    std::string top;
    uint32_t shown = 0;
    for (uint16_t z : order) {
      if (z < kFirstDrawZone) continue;
      if (shown++ == 12) break;
      top += fmt::format("{}[{}] {:.2f} ({:.0f})", top.empty() ? "" : "; ", LookupZoneName(z),
                         sums_[z].ms / frames, double(sums_[z].intervals) / frames);
    }
    REXGPU_INFO(
        "FH1 GPU profile: {} frames, {:.2f} ms a frame in the command processor's submissions "
        "({:.1f} submissions a frame, {} not measured in {} frames, {} full): {}",
        frames_, busy_ms_ / frames, double(submissions_) / frames, skipped_,
        skipped_frames_.size(), overflowed_, kinds);
    REXGPU_INFO("FH1 GPU profile: costliest render passes, ms a frame (intervals): {}", top);
    if (file_) {
      const double t = std::chrono::duration<double>(now - start_).count();
      for (uint16_t z : order) {
        std::string name = LookupZoneName(z);
        std::replace(name.begin(), name.end(), ',', ' ');
        std::fprintf(file_, "%u,%.1f,%" PRIu64 ",%.3f,%s,%.4f,%.2f\n", window_, t, frames_,
                     busy_ms_ / frames, name.c_str(), sums_[z].ms / frames,
                     double(sums_[z].intervals) / frames);
      }
      if (name_of_key_) {
        for (uint16_t kind = 0; kind <= kFirstDrawZone; ++kind) {
          const char* kind_name = kind < kFixedCount ? kFixedNames[kind] : "draws";
          if (kind >= kFixedCount && kind < kFirstDrawZone)
            continue;
          for (const auto& [key, sum] : tag_sums_[kind]) {
            std::string name = "pass|" + name_of_key_(key) + "|" + kind_name;
            std::replace(name.begin(), name.end(), ',', ' ');
            std::fprintf(file_, "%u,%.1f,%" PRIu64 ",%.3f,%s,%.4f,%.2f\n", window_, t, frames_,
                         busy_ms_ / frames, name.c_str(), sum.ms / frames,
                         double(sum.intervals) / frames);
          }
        }
      }
      std::fflush(file_);
    }
  }
  ++window_;
  ResetWindow(false);
}

void Fh1GpuProfileCore::ResetWindow(bool keep_measurements) {
  skipped_ = overflowed_ = 0;
  skipped_frames_.clear();
  pending_tags_.clear();
  deferred_report_ = keep_measurements;
  if (keep_measurements)
    return;
  for (auto& sums : tag_sums_)
    sums.clear();
  for (ZoneSum& sum : sums_)
    sum = ZoneSum();
  busy_ms_ = 0.0;
  submissions_ = frames_ = 0;
}

uint16_t Fh1GpuProfileCore::AddZone(uint64_t key, std::string name) {
  auto it = draw_zones_.find(key);
  if (it != draw_zones_.end()) return it->second;
  if (draw_names_.size() >= 0xFFF0 - kFirstDrawZone) return kOther;
  const uint16_t zone = uint16_t(kFirstDrawZone + draw_names_.size());
  draw_names_.push_back(std::move(name));
  draw_zones_.emplace(key, zone);
  return zone;
}

uint16_t Fh1GpuProfileCore::DrawZone(uint64_t key, uint32_t width, uint32_t height,
                                     uint32_t msaa_log2, const char* depth,
                                     const char* const* colors, uint32_t color_count,
                                     uint64_t pixel_shader) {
  const uint64_t full = key ^ (pixel_shader * 0x9E3779B97F4A7C15ull) ^
                        (uint64_t(width) << 40) ^ (uint64_t(height) << 52);
  auto it = draw_zones_.find(full);
  if (it != draw_zones_.end()) return it->second;
  if (draw_names_.size() >= 0xFFFF - kFirstDrawZone) return kOther;
  std::string name = fmt::format("{}x{} {}x", width, height, 1u << msaa_log2);
  if (depth) name += fmt::format(" {}", depth);
  for (uint32_t i = 0; i < color_count; ++i) {
    if (colors[i]) name += fmt::format(" {}", colors[i]);
  }
  if (!depth && !color_count) name += " no targets";
  if (pixel_shader) name += fmt::format(" ps {:016X}", pixel_shader);
  const uint16_t zone = uint16_t(kFirstDrawZone + draw_names_.size());
  draw_names_.push_back(std::move(name));
  draw_zones_.emplace(full, zone);
  return zone;
}

uint16_t Fh1GpuProfileCore::SurfaceDrawZone(uint64_t key, uint32_t pitch, uint32_t msaa_log2,
                                            const char* depth, const char* const* colors,
                                            uint32_t color_count, uint64_t pixel_shader) {
  const uint64_t full = (uint64_t(0x7C) << 56) ^ key ^ (pixel_shader * 0x9E3779B97F4A7C15ull);
  auto it = draw_zones_.find(full);
  if (it != draw_zones_.end()) return it->second;
  if (draw_names_.size() >= 0xFFFF - kFirstDrawZone) return kOther;
  std::string name = fmt::format("pitch {} {}x", pitch, 1u << msaa_log2);
  bool any = depth != nullptr;
  if (depth) name += fmt::format(" {}", depth);
  for (uint32_t i = 0; i < color_count; ++i) {
    if (colors[i]) {
      name += fmt::format(" {}", colors[i]);
      any = true;
    }
  }
  if (!any) name += " no targets";
  if (pixel_shader) name += fmt::format(" ps {:016X}", pixel_shader);
  const uint16_t zone = uint16_t(kFirstDrawZone + draw_names_.size());
  draw_names_.push_back(std::move(name));
  draw_zones_.emplace(full, zone);
  return zone;
}

uint16_t Fh1GpuProfileCore::TextureLoadZone(uint32_t format, const char* format_name,
                                            uint32_t width, uint32_t height,
                                            uint32_t mip_max_level, bool scaled_resolve,
                                            bool load_base, bool load_mips,
                                            bool rows_after_resolve) {
  const uint64_t key = (uint64_t(0x7D) << 56) ^ (uint64_t(format) << 40) ^
                       (uint64_t(width) << 20) ^ height ^ (uint64_t(scaled_resolve) << 52) ^
                       (uint64_t(mip_max_level) << 53) ^ (uint64_t(load_mips) << 46) ^
                       (uint64_t(load_base) << 47) ^ (uint64_t(rows_after_resolve) << 45);
  uint16_t zone = FindZone(key);
  if (zone == kNoZone) {
    zone = AddZone(key, fmt::format("~tex {} {}x{} mips {}{}{}{}{}", format_name, width, height,
                                    mip_max_level + 1, scaled_resolve ? " resolved" : "",
                                    load_base ? "" : " (mips only)",
                                    load_mips ? "" : " (base only)",
                                    rows_after_resolve ? " (rows after a resolve)" : ""));
  }
  return zone;
}

}  // namespace rex::graphics
