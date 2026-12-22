#pragma once
// FH1 (#640): GPU time per kind of work, from Vulkan timestamps (fh1_gpu_profile seconds).
//
// The command processor names what it records ("zones": a render pass's guest draws, render
// target ownership transfers, resolves, texture loads, shared memory uploads, the swap). The
// deferred command buffer writes a timestamp before the first command of a new zone (bottom of
// pipe: when everything before it is done), so the time between two timestamps is the time the
// GPU took for the commands of the zone between them. Off (0) costs one branch per command.
// The zones, their names, the sums, the log lines and the CSV are every renderer's
// (rex/graphics/fh1_gpu_profile.h, 1085); this is the Vulkan part: the query pools.

#include <cstdint>
#include <string>
#include <vector>

#include <rex/graphics/fh1_gpu_profile.h>
#include <rex/ui/vulkan/api.h>

namespace rex::ui::vulkan {
class VulkanDevice;
}

namespace rex::graphics::vulkan {

class DeferredCommandBuffer;

class Fh1GpuProfile : public Fh1GpuProfileCore {
 public:
  Fh1GpuProfile() = default;
  // The query pools go with Shutdown (the device may be gone when this runs at exit).
  ~Fh1GpuProfile() = default;

  // False (and inactive) when the graphics queue has no timestamps.
  bool Initialize(const ui::vulkan::VulkanDevice* device, double period_s,
                  const std::string& path);
  void Shutdown();
  bool active() const { return pools_ready_; }

  // At the start of a submission's commands (no render pass open): resets this submission's
  // queries and writes its first timestamp.
  void BeginSubmission(DeferredCommandBuffer& commands, uint64_t submission, uint64_t frame);
  // After the submission's last command.
  void EndSubmission(DeferredCommandBuffer& commands);
  // A timestamp starting `zone` (DeferredCommandBuffer calls this).
  void Mark(DeferredCommandBuffer& commands, uint16_t zone);
  // Reads the timestamps of the submissions up to `completed`; logs every period.
  void Completed(uint64_t completed);

 private:
  static constexpr uint32_t kSlots = 16;
#if REX_PLATFORM_MAC
  // The M4 Pro accepts at most 32 KiB per MTLCounterSampleBuffer (8 bytes per timestamp).
  static constexpr uint32_t kQueriesPerSlot = 4096;
#else
  static constexpr uint32_t kQueriesPerSlot = 8192;
#endif
  struct Slot {
    VkQueryPool pool = VK_NULL_HANDLE;
    uint64_t submission = 0;
    uint64_t frame = 0;
    uint32_t count = 0;
    bool pending = false;
    std::vector<uint16_t> zones;
    std::vector<uint32_t> tags;  // FH1 (0670)
  };

  const ui::vulkan::VulkanDevice* device_ = nullptr;
  PFN_vkCmdWriteTimestamp write_timestamp_ = nullptr;
  PFN_vkGetQueryPoolResults get_results_ = nullptr;
  double ms_per_tick_ = 0.0;
  uint64_t tick_mask_ = ~uint64_t(0);
  bool pools_ready_ = false;
  Slot slots_[kSlots];
  Slot* current_ = nullptr;  // the open submission's slot, null when not measured
  std::vector<uint64_t> results_;
};

}  // namespace rex::graphics::vulkan
