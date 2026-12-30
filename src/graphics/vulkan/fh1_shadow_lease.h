// FH1 (1580): the shadow lease's Vulkan part (src/graphics/fh1_shadow_lease.h says what it does).
// Made by the Vulkan command processor when vulkan_shadow_lease is not off; it is then
// fh1_shadow_lease::active, and the render target cache, the texture cache and the command
// processor call it at resolves, texture loads and the swap.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <rex/graphics/vulkan/render_target_cache.h>
#include <rex/graphics/vulkan/texture_cache.h>
#include <rex/ui/vulkan/api.h>

#include "../fh1_shadow_lease.h"

namespace rex::graphics::vulkan {

class VulkanCommandProcessor;

class Fh1ShadowLease final : public fh1_shadow_lease::State {
 public:
  using Mode = fh1_shadow_lease::Mode;
  // Null when the switch is off (or set wrongly: a warning says so). With FORZA_TEST_SHADOW_CEILING
  // on too, the resolves the ceiling skips never reach the lease (it comes first in Resolve).
  static Fh1ShadowLease* Create(VulkanCommandProcessor& command_processor);
  ~Fh1ShadowLease() override;

  // At the swap: the compares that are done, the alternation, the minute line.
  void FrameEnd();
  // The device was lost: the leases are dropped (and the totals logged).
  void DeviceLost();
  // readback_resolve `fast` or `full` (every resolve copied back for the CPU) for this copy.
  void set_readback_fast(bool fast) { readback_fast_ = fast; }
  // The scene/UI split mirrors a resolve into the UI's scaled resolve buffer (its tripwire count).
  void Mirrored(uint32_t start, uint32_t length) { Mirror(start, length); }

  void TextureLoaded(void* texture) override;
  void LoadHit(const void* texture) override;
  // FORZA_TEST_SHADOW_LEASE_EVICT_ON (test only): whether the closed frame now gets an eviction
  // pass with the GPU idle (the command processor awaits it). The pass itself runs at the next
  // completed fence (TextureCache::CompletedSubmissionUpdated): when nothing was in flight at the
  // closed frame, the fence check returns before the cache is told, so a pass may slip a frame or
  // two requests may merge into one pass; "kept from eviction" is then not exactly one per frame
  // of the window (at least one per window is what a run can ask for).
  bool TakeFrameEviction();
  // VulkanTextureCache::CreateTexture: whether this texture gets the storage usage, so that the
  // lease writes it with imageStore (vulkan_shadow_lease_write=storage, keep and lease): a k_24_8
  // texture of a listed range, R32_SFLOAT, plain 2D, unscaled.
  bool WantsStorage(VulkanTextureCache& texture_cache, const VulkanTextureCache::TextureKey& key,
                    VkFormat format) const;
  // And whether it gets the copy source usage (`lease`: SaveHolders copies it).
  bool WantsCopySource(const VulkanTextureCache::TextureKey& key, VkFormat format) const;
  // Before a cache teardown (the live graphics change; State::HasStaleHolders says whether one
  // is needed; the command processor opens a submission and waits for it before the teardown):
  // State::Teardown for each stale, whole lease of a range that is not retired: the texture's
  // texels written back into guest memory (WriteBackHolder), or, when that cannot be done, a copy
  // of the texture (CopyHolder), which the new cache's first load of the range may be written
  // from (ServeCheck, ServeLoad). False when a texture could neither be written back nor copied
  // (the GPU objects, an image allocation, the texture's layout not known,
  // FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=2): then the command processor refuses the change (the old
  // caches stay, so the texture stays too). The write-back is not the readback path's, which runs
  // the resolve again from its registers and render target, which later draws have changed by a
  // closed frame.
  bool SaveHolders();
  // The copy SaveHolders falls back to (State::Teardown).
  bool CopyHolder(int range) override;
  int ServeCheck(void* texture, GpuWritten gpu_written, void* context) override;
  void ServeLoad(void* texture, int range) override;
  // The holder's texels into the pages of its stale extent that still hold what the GPU wrote
  // (State::TextureLoading: before the holder's reload after a CPU write into part of the range).
  bool WriteBackHolder(int range, const void* texture) override;
  // The scene/UI split draws the rest of this frame, its scene included, in the UI's layer:
  // State::LayerChange for each range, while the scene's caches are still the current ones.
  void SceneToUiLayer();
  bool MirrorWriteBack(int range) override;
  // FORZA_TEST_SHADOW_LEASE_APPLY_IDLE: the live graphics request it makes, or empty (with
  // _APPLY_CPU_WRITE=before, the CPU write made right before it).
  std::string TakeApplyRequest();
  // The live graphics change was applied (the new caches are in use): _APPLY_CPU_WRITE=after's
  // CPU write.
  void LiveChangeApplied();

 private:
  friend class VulkanRenderTargetCache;
  Fh1ShadowLease(VulkanCommandProcessor& command_processor, Mode mode,
                 const std::vector<uint32_t>& ranges, fh1_shadow_lease::Perturb perturb,
                 bool poison, uint32_t alternate, uint32_t evict);

  // VulkanRenderTargetCache::Resolve's parts (its Fh1ShadowLease* forward here).
  bool Before(VulkanRenderTargetCache& render_target_cache,
              const draw_util::ResolveInfo& resolve_info, bool copy_moved,
              bool draw_resolution_scaled, VulkanSharedMemory& shared_memory,
              VulkanTextureCache& texture_cache, uint32_t& written_address_out,
              uint32_t& written_length_out);
  void After(VulkanRenderTargetCache& render_target_cache, VulkanTextureCache& texture_cache,
             const draw_util::ResolveInfo& copy_info);

  // What Fh1ShadowLeaseBefore decided for the resolve being made.
  struct Plan {
    int range = -1;      // a listed range, or -1
    bool stock = false;  // refused: the stock resolve only
    Mode mode = Mode::kOff;
    bool capture = false;  // keep: the capture is on around the copy's MarkRangeAsResolved
    fh1_shadow_lease::ResolveFacts facts;
    VulkanRenderTargetCache::RenderTarget* render_target = nullptr;
    uint32_t source_x = 0, source_y = 0;  // the rectangle's origin in the render target's image
  };
  Plan plan_;

  // The GPU objects (made at the first lease; false when they cannot be).
  bool Pipelines(VulkanRenderTargetCache& render_target_cache);
  bool RangeBuffer(int range, VkDeviceSize size);
  // The lease pass: the render target's depth over the plan's rectangle into the range's buffer.
  bool WriteLease(VulkanRenderTargetCache& render_target_cache, uint32_t bias);
  // The range's buffer into the texture's image at the rectangle.
  void CopyToTexture(VulkanTextureCache& texture_cache, VulkanTextureCache::Texture& texture);
  // vulkan_shadow_lease_write=storage: the lease pass writing the texture's image itself (false
  // when the texture has no storage view: then WriteLease and CopyToTexture).
  bool WriteLeaseStorage(VulkanRenderTargetCache& render_target_cache,
                         VulkanTextureCache& texture_cache, VulkanTextureCache::Texture& texture);
  // Both ways: every texture of `textures` written (false: a GPU object could not be made).
  bool WriteTextures(VulkanRenderTargetCache& render_target_cache,
                     VulkanTextureCache& texture_cache,
                     const std::vector<VulkanTextureCache::Texture*>& textures);
  // `lease` with FORZA_TEST_SHADOW_LEASE_POISON=1: the range's memory filled with zeros.
  void Poison(VulkanSharedMemory& shared_memory, uint32_t start, uint32_t length);
  // The facts of a texture for TextureTakesLease.
  static fh1_shadow_lease::TextureFacts Facts(VulkanTextureCache& texture_cache,
                                              VulkanTextureCache::Texture& texture);
  void LogFirstLease(int range, VulkanRenderTargetCache& render_target_cache, const char* write);
  // verify with the storage write: the range's scratch R32_SFLOAT storage image (the texture's
  // size), written as WriteLeaseStorage writes a texture and read by the compare.
  bool ScratchImage(int range, uint32_t width, uint32_t height);
  bool WriteScratchStorage(VulkanRenderTargetCache& render_target_cache, uint32_t bias);

  VulkanCommandProcessor& command_processor_;
  VulkanSharedMemory* shared_memory_ = nullptr;  // the last Before's (the test aid's)
  bool readback_fast_ = false;
  uint32_t evict_ = 0;  // FORZA_TEST_SHADOW_LEASE_EVICT: every n frames
  // FORZA_TEST_SHADOW_LEASE_EVICT_IDLE: once the listed ranges have had no resolve for n frames.
  uint32_t evict_idle_ = 0;
  uint64_t last_range_resolve_ = 0;
  bool idle_evicted_ = false;
  // FORZA_TEST_SHADOW_LEASE_EVICT_ON: the file, the frames of passes it starts and those left.
  std::string evict_on_;
  uint32_t evict_on_frames_ = 0, evict_on_left_ = 0;
  bool evict_on_skip_ = false;  // FORZA_TEST_SHADOW_LEASE_EVICT_ON_SKIP
  // FORZA_TEST_SHADOW_LEASE_EVICT_AT: the same passes from the n-th frame after the first lease.
  uint32_t evict_at_ = 0;
  uint64_t first_lease_frame_ = 0;
  uint64_t skipped_resolves_ = 0;
  // FORZA_TEST_SHADOW_LEASE_APPLY_IDLE: a live graphics change once the ranges have had no resolve
  // for n frames (the output size switched between 1920x1080 and 2560x1440).
  uint32_t apply_idle_ = 0;
  bool idle_applied_ = false;
  std::string apply_request_;
  std::string apply_waiting_;  // the request whose result is not logged yet
  uint32_t apply_count_ = 0;
  bool LeaseTexture(const VulkanTextureCache::TextureKey& key, VkFormat format) const;
  // The copies SaveHolders made, one per range (State::Range::saved says whether one may be used).
  struct Saved {
    VulkanTextureCache::TextureKey key{};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
  };
  std::vector<Saved> saved_;
  bool served_logged_ = false, kept_logged_ = false;
  bool save_fail_ = false;        // FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=2: the copies fail
  bool write_back_fail_ = false;  // FORZA_TEST_SHADOW_LEASE_SAVE_FAIL=1 or 2: the write-backs
  bool for_teardown_ = false;     // WriteBackHolder called for a cache teardown (its line)
  bool for_layer_ = false;           // WriteBackHolder called by SceneToUiLayer (its line)
  uint32_t layer_lines_ = 0;
  bool teardown_cpu_wrote_ = false;  // for a teardown: the CPU wrote part of it since the lease
  // FORZA_TEST_SHADOW_LEASE_APPLY_CPU_WRITE: 1 before, 2 after the change; the write after the
  // change that was just requested is still to be made.
  uint32_t apply_cpu_write_ = 0;
  bool apply_cpu_write_after_ = false;
  void CpuWriteAtChangeForTest(const char* when);
  // FORZA_TEST_SHADOW_LEASE_CPU_WRITE: every n-th resolve of a listed range is followed by a CPU
  // write (as the shared memory sees one) of one page in the middle of its memory.
  uint32_t cpu_write_ = 0;
  uint64_t cpu_write_resolves_ = 0, cpu_writes_ = 0;
  void CpuWriteForTest(VulkanSharedMemory& shared_memory, uint32_t start, uint32_t length);
  // WriteBackHolder's pipeline (the holder's texels, sampled, into the shared memory) and its
  // descriptor sets, each used again once the submission it was recorded in is done.
  VkDescriptorSetLayout write_back_set_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool write_back_pool_ = VK_NULL_HANDLE;
  VkPipelineLayout write_back_layout_ = VK_NULL_HANDLE;
  VkPipeline write_back_pipeline_ = VK_NULL_HANDLE;
  bool write_back_failed_ = false;
  struct WriteBackSet {
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint64_t submission = 0;
  };
  static constexpr uint32_t kWriteBackSets = 8;
  std::array<WriteBackSet, kWriteBackSets> write_back_sets_{};
  bool WriteBackPipeline();
  uint32_t write_back_lines_ = 0;
  uint32_t load_hit_lines_ = 0;
  PFN_vkCmdCopyImage copy_image_ = nullptr;
  PFN_vkCmdCopyImage CopyImageFunction();
  bool failed_ = false;
  VkPipelineLayout lease_layout_ = VK_NULL_HANDLE;
  VkPipeline lease_pipeline_ = VK_NULL_HANDLE;
  bool storage_ = false;         // vulkan_shadow_lease_write=storage, keep and lease
  bool verify_storage_ = false;  // verify checks the storage write (vulkan_shadow_lease_write)
  uint64_t trip_frame_ = 0;      // FORZA_TEST_SHADOW_LEASE_TRIP: the frame of the forced hit
  bool trip_done_ = false;
  // The last write's kind for the first-lease line ("storage", "copy (...)").
  const char* last_write_ = "copy";
  uint32_t bias_ = 0;  // keep/lease with FORZA_TEST_SHADOW_LEASE_PERTURB=depth+2 (test only)
  VkPipelineLayout storage_layout_ = VK_NULL_HANDLE;
  VkPipeline storage_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout poison_layout_ = VK_NULL_HANDLE;
  VkPipeline poison_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout compare_set_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool compare_pool_ = VK_NULL_HANDLE;
  VkPipelineLayout compare_layout_ = VK_NULL_HANDLE;
  VkPipeline compare_pipeline_ = VK_NULL_HANDLE;
  struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
  };
  std::vector<Buffer> buffers_;  // one per range
  std::vector<Buffer> retired_;  // replaced by a larger one (may be in flight): freed at exit
  // verify: the lease waiting for the texture's next load, per range.
  struct Pending {
    bool valid = false;
    fh1_shadow_lease::ResolveFacts facts;
  };
  std::vector<Pending> pending_;
  std::vector<bool> first_logged_;
  std::vector<bool> retired_logged_;
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  };
  std::vector<Image> images_;  // verify with the storage write: one per range
  std::vector<Image> retired_images_;
  // The compares' results: a slot each, read back once its submission is done.
  static constexpr uint32_t kSlots = 64;
  static constexpr uint32_t kSlotWords = 16;
  Buffer stats_;
  uint32_t* stats_mapped_ = nullptr;
  struct Slot {
    bool busy = false;
    uint64_t submission = 0;
    int range = -1;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    VkDescriptorSet set = VK_NULL_HANDLE;
  };
  std::array<Slot, kSlots> slots_;
  uint32_t mismatch_lines_ = 0;
  uint64_t incomplete_ = 0;  // compares whose groups did not all run (must stay 0)
  int64_t line_ms_ = 0;
  uint64_t logged_tripwire_ = 0, logged_reloads_ = 0, logged_write_backs_ = 0;
  uint32_t reload_lines_ = 0;  // the "loaded again (no hit)" lines (a TRIPWIRE line has none)
};

}  // namespace rex::graphics::vulkan
