// FH1 (#640): GPU time per kind of work, the Vulkan part (fh1_gpu_profile.h; the zones, sums,
// log lines and CSV: rex/graphics/fh1_gpu_profile.h, 1085).
#include <rex/graphics/vulkan/fh1_gpu_profile.h>

#include <rex/graphics/vulkan/deferred_command_buffer.h>
#include <rex/logging.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>

#include <algorithm>

namespace rex::graphics::vulkan {

bool Fh1GpuProfile::Initialize(const ui::vulkan::VulkanDevice* device, double period_s,
                               const std::string& path) {
  device_ = device;
  const auto& ifn = device->vulkan_instance()->functions();
  VkPhysicalDeviceProperties properties;
  ifn.vkGetPhysicalDeviceProperties(device->physical_device(), &properties);
  uint32_t family_count = 0;
  ifn.vkGetPhysicalDeviceQueueFamilyProperties(device->physical_device(), &family_count, nullptr);
  std::vector<VkQueueFamilyProperties> families(family_count);
  ifn.vkGetPhysicalDeviceQueueFamilyProperties(device->physical_device(), &family_count,
                                               families.data());
  const uint32_t family = device->queue_family_graphics_compute();
  const uint32_t valid_bits = family < family_count ? families[family].timestampValidBits : 0;
  if (!valid_bits || properties.limits.timestampPeriod <= 0.0f) {
    fh1_gpu_profile::WarnUnavailable("Vulkan", "the graphics queue has no timestamps");
    return false;
  }
  tick_mask_ = valid_bits >= 64 ? ~uint64_t(0) : (uint64_t(1) << valid_bits) - 1;
  ms_per_tick_ = double(properties.limits.timestampPeriod) * 1e-6;
  write_timestamp_ = reinterpret_cast<PFN_vkCmdWriteTimestamp>(
      ifn.vkGetDeviceProcAddr(device->device(), "vkCmdWriteTimestamp"));
  get_results_ = reinterpret_cast<PFN_vkGetQueryPoolResults>(
      ifn.vkGetDeviceProcAddr(device->device(), "vkGetQueryPoolResults"));
  if (!write_timestamp_ || !get_results_) return false;
  const auto& dfn = device->functions();
  VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  info.queryType = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = kQueriesPerSlot;
  for (Slot& slot : slots_) {
    if (dfn.vkCreateQueryPool(device->device(), &info, nullptr, &slot.pool) != VK_SUCCESS) {
      REXGPU_WARN("FH1 GPU profile: no query pool; off");
      Shutdown();
      return false;
    }
    slot.Resize(kQueriesPerSlot);
  }
  results_.resize(kQueriesPerSlot);
  StartReports(period_s, path);
  pools_ready_ = true;
#if REX_PLATFORM_MAC
  REXGPU_INFO("FH1 GPU profile: on, {:.3f} ns a tick, {} valid bits, {} queries per submission, a report every {:.0f} s{}",
              properties.limits.timestampPeriod, valid_bits, kQueriesPerSlot, report_period_s(),
#else
  REXGPU_INFO("FH1 GPU profile: on, {:.3f} ns a tick, {} valid bits, a report every {:.0f} s{}",
              properties.limits.timestampPeriod, valid_bits, report_period_s(),
#endif
              csv_open() ? " (also to " + path + ")" : std::string());
  return true;
}

void Fh1GpuProfile::Shutdown() {
  if (device_) {
    const auto& dfn = device_->functions();
    for (Slot& slot : slots_) {
      if (slot.pool != VK_NULL_HANDLE) {
        dfn.vkDestroyQueryPool(device_->device(), slot.pool, nullptr);
        slot.pool = VK_NULL_HANDLE;
        slot.pending = false;  // An unread submission cannot belong to the next device's pool.
      }
    }
  }
  StopReports();
  pools_ready_ = false;
  current_ = nullptr;
}

void Fh1GpuProfile::BeginSubmission(DeferredCommandBuffer& commands, uint64_t submission,
                                    uint64_t frame) {
  current_ = nullptr;
  if (!pools_ready_) return;
  Slot& slot = slots_[submission % kSlots];
  if (slot.pending) {
    // Its results were not read yet (more submissions in flight than slots): not measured.
    NotMeasured(frame);
    return;
  }
  slot.Start(submission, frame);
  // With current_ null, a zone change pending from before puts no timestamp before the reset.
  commands.CmdVkResetQueryPool(slot.pool, 0, kQueriesPerSlot);
  current_ = &slot;
  Mark(commands, commands.fh1_gpu_zone());
}

void Fh1GpuProfile::EndSubmission(DeferredCommandBuffer& commands) {
  if (!current_) return;
#if REX_PLATFORM_MAC
  // Mark reserves this query even if the submission ran out of zone boundaries.
  commands.Fh1GpuZoneMarked(kOther);
  commands.CmdFh1Timestamp(write_timestamp_, current_->pool, current_->count++);
  current_->pending = true;
#else
  // 1440: the last timestamp (the query Mark keeps for it) ends the last zone; its own zone is
  // not used. A full submission has none: the rest of it is not measured (Fh1GpuProfileSlot).
  commands.Fh1GpuZoneMarked(kOther);
  uint32_t query;
  if (current_->End(query)) {
    commands.CmdFh1Timestamp(write_timestamp_, current_->pool, query);
  }
  current_->pending = current_->count >= 2;
#endif
  current_ = nullptr;
}

void Fh1GpuProfile::Mark(DeferredCommandBuffer& commands, uint16_t zone) {
  commands.Fh1GpuZoneMarked(zone);
  Slot* slot = current_;
  if (!slot) return;
#if REX_PLATFORM_MAC
  // Keep the last query for the end of the submission.
  if (slot->count >= kQueriesPerSlot - 1) {
    // The last measured interval now spans several zones. Keep its elapsed time
    // in a separate bucket and count the full submission only once.
    if (slot->zones[slot->count - 1] != kQueryOverflow) {
      slot->zones[slot->count - 1] = kQueryOverflow;
      ++overflowed_;
    }
    return;
  }
  slot->zones[slot->count] = zone;
  slot->tags[slot->count] = tag();
  commands.CmdFh1Timestamp(write_timestamp_, slot->pool, slot->count);
  ++slot->count;
#else
  // 1440: the last query is kept for the end; a full submission takes no more marks and counts
  // once in "full" (Fh1GpuProfileSlot, the same rule as Direct3D 12).
  uint32_t query;
  bool became_full;
  if (slot->Mark(zone, tag(), query, became_full)) {
    commands.CmdFh1Timestamp(write_timestamp_, slot->pool, query);
  } else if (became_full) {
    ++overflowed_;
  }
#endif
}

void Fh1GpuProfile::Completed(uint64_t completed) {
  if (!pools_ready_) return;
  BeginReading();
  const VkDevice device = device_->device();
  while (true) {
    // In submission order, so that frames are counted once.
    Slot* next = nullptr;
    for (Slot& s : slots_) {
      if (s.pending && s.submission <= completed && (!next || s.submission < next->submission))
        next = &s;
    }
    if (!next) break;
    Slot& slot = *next;
    slot.pending = false;
    const VkResult result =
        get_results_(device, slot.pool, 0, slot.count, sizeof(uint64_t) * slot.count,
                     results_.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    if (result != VK_SUCCESS) {
      NotMeasured(slot.frame);
      continue;
    }
    AddSubmission(slot.frame, results_.data(), slot.zones.data(), slot.tags.data(), slot.count,
                  tick_mask_, ms_per_tick_);
  }
  EndReading();
}

}  // namespace rex::graphics::vulkan
