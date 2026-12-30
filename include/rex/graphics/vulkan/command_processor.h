#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rex/assert.h>
#include <rex/graphics/command_processor.h>
#include <rex/graphics/fh1_clear_view.h>
#include <rex/graphics/pipeline/shader/spirv_translator.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/vulkan/deferred_command_buffer.h>
#include <rex/graphics/vulkan/fh1_descriptor_memo.h>
#include <rex/graphics/vulkan/graphics_system.h>
#include <rex/graphics/vulkan/pipeline_cache.h>
#include <rex/graphics/vulkan/primitive_processor.h>
#include <rex/graphics/vulkan/render_target_cache.h>
#include <rex/graphics/vulkan/shader.h>
#include <rex/graphics/vulkan/shared_memory.h>
#include <rex/graphics/vulkan/texture_cache.h>
#include <rex/graphics/xenos.h>
#include <rex/hash.h>
#include <rex/system/kernel_state.h>
#include <rex/thread.h>
#include <rex/ui/vulkan/linked_type_descriptor_set_allocator.h>
#include <rex/ui/vulkan/presenter.h>
#include <rex/ui/vulkan/provider.h>
#include <rex/ui/vulkan/upload_buffer_pool.h>

namespace rex::graphics::vulkan {
class Fh1Dlss;
class Fh1ShadowLease;

class VulkanCommandProcessor : public CommandProcessor {
 public:
  // Single-descriptor layouts for use within a single frame.
  enum class SingleTransientDescriptorLayout {
    kStorageBufferCompute,
    kStorageBufferPairCompute,
    kStorageImageCompute,
    kCount,
  };

  class ScratchBufferAcquisition {
   public:
    explicit ScratchBufferAcquisition() = default;
    explicit ScratchBufferAcquisition(VulkanCommandProcessor& command_processor, VkBuffer buffer,
                                      VkPipelineStageFlags stage_mask, VkAccessFlags access_mask)
        : command_processor_(&command_processor),
          buffer_(buffer),
          stage_mask_(stage_mask),
          access_mask_(access_mask) {}

    ScratchBufferAcquisition(const ScratchBufferAcquisition& acquisition) = delete;
    ScratchBufferAcquisition& operator=(const ScratchBufferAcquisition& acquisition) = delete;

    ScratchBufferAcquisition(ScratchBufferAcquisition&& acquisition) {
      command_processor_ = acquisition.command_processor_;
      buffer_ = acquisition.buffer_;
      stage_mask_ = acquisition.stage_mask_;
      access_mask_ = acquisition.access_mask_;
      acquisition.command_processor_ = nullptr;
      acquisition.buffer_ = VK_NULL_HANDLE;
      acquisition.stage_mask_ = 0;
      acquisition.access_mask_ = 0;
    }
    ScratchBufferAcquisition& operator=(ScratchBufferAcquisition&& acquisition) {
      if (this == &acquisition) {
        return *this;
      }
      command_processor_ = acquisition.command_processor_;
      buffer_ = acquisition.buffer_;
      stage_mask_ = acquisition.stage_mask_;
      access_mask_ = acquisition.access_mask_;
      acquisition.command_processor_ = nullptr;
      acquisition.buffer_ = VK_NULL_HANDLE;
      acquisition.stage_mask_ = 0;
      acquisition.access_mask_ = 0;
      return *this;
    }

    ~ScratchBufferAcquisition() {
      if (buffer_ != VK_NULL_HANDLE) {
        assert_true(command_processor_->scratch_buffer_used_);
        assert_true(command_processor_->scratch_buffer_ == buffer_);
        command_processor_->scratch_buffer_last_stage_mask_ = stage_mask_;
        command_processor_->scratch_buffer_last_access_mask_ = access_mask_;
        command_processor_->scratch_buffer_last_usage_submission_ =
            command_processor_->GetCurrentSubmission();
        command_processor_->scratch_buffer_used_ = false;
      }
    }

    // VK_NULL_HANDLE if failed to acquire or if moved.
    VkBuffer buffer() const { return buffer_; }

    VkPipelineStageFlags GetStageMask() const { return stage_mask_; }
    VkPipelineStageFlags SetStageMask(VkPipelineStageFlags new_stage_mask) {
      VkPipelineStageFlags old_stage_mask = stage_mask_;
      stage_mask_ = new_stage_mask;
      return old_stage_mask;
    }
    VkAccessFlags GetAccessMask() const { return access_mask_; }
    VkAccessFlags SetAccessMask(VkAccessFlags new_access_mask) {
      VkAccessFlags old_access_mask = access_mask_;
      access_mask_ = new_access_mask;
      return old_access_mask;
    }

   private:
    VulkanCommandProcessor* command_processor_ = nullptr;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkPipelineStageFlags stage_mask_ = 0;
    VkAccessFlags access_mask_ = 0;
  };

  VulkanCommandProcessor(VulkanGraphicsSystem* graphics_system, system::KernelState* kernel_state);
  ~VulkanCommandProcessor();

  void ClearCaches() override;
  // FH1 (#241): a device-local allocation failed; free unused render targets at the frame end.
  void RequestRenderTargetTrim() { render_target_trim_requested_ = true; }
  void InvalidateGpuMemory() override;
  void InitializeShaderStorage(const std::filesystem::path& cache_root, uint32_t title_id,
                               bool blocking) override;

#if REX_PLATFORM_MAC
  const PrimitiveProcessor& GetPrimitiveProcessor() const { return *primitive_processor_; }
#endif

  ui::vulkan::VulkanDevice* GetVulkanDevice() const {
    // FH1 (#45, patch 0361): the provider made the device before this processor and keeps it
    // until after it; the constructor keeps the pointer (the virtual provider() call, several
    // times a draw, was about 1% of the command processor).
    if (fh1_vulkan_device_) [[likely]] {
      return fh1_vulkan_device_;
    }
    return static_cast<const ui::vulkan::VulkanProvider*>(graphics_system_->provider())
        ->vulkan_device();
  }

  bool CompileGlslToSpirv(VkShaderStageFlagBits stage, std::string_view source,
                          std::vector<uint32_t>& spirv_out, std::string& error_out) const;

  // FH1 (1580): the shadow lease wrote [address, + length) back into guest memory: mirrored to the
  // UI cache's scaled copy, as a stock resolve in this format and endian is.
  bool Fh1MirrorWrittenBack(uint32_t address, uint32_t length, const reg::RB_COPY_DEST_INFO& info) {
    return Fh1SynchronizeResolve(address, length, &info);
  }
  // FH1 (1580, test only, FORZA_TEST_SHADOW_LEASE_EVICT, _EVICT_IDLE and _EVICT_ON): an eviction
  // pass of the texture caches (both with the scene/UI split) once the submissions so far are done.
  void Fh1EvictionPassForTest() {
    const uint64_t after = GetCurrentSubmission() - (submission_open_ ? 0 : 1);
    if (texture_cache_) texture_cache_->Fh1EvictionPassForTest(after);
    if (fh1_other_textures_) fh1_other_textures_->Fh1EvictionPassForTest(after);
  }
  // Returns the deferred drawing command list for the currently open
  // submission.
  DeferredCommandBuffer& deferred_command_buffer() {
    assert_true(submission_open_);
    return deferred_command_buffer_;
  }
  // FH1 (#45): barriers pushed and not submitted yet (render target update reuse checks).
  size_t GetPendingBarrierCount() const {
    return pending_barriers_buffer_memory_barriers_.size() +
           pending_barriers_image_memory_barriers_.size() + pending_barriers_.size();
  }

  bool submission_open() const { return submission_open_; }
  Fh1Dlss* fh1_dlss() const { return fh1_dlss_.get(); }
  bool fh1_split_enabled() const { return fh1_split_enabled_; }
  // FH1 (0691): the scene surface's feedback word (fh1_host_packet.h kFeedback*), release-stored
  // big endian at the guest (virtual) address the game's PASS_BEGIN gave.
  void Fh1SceneWriteFeedback(uint32_t address, uint32_t word);
  // FH1 (0691): VR stereo wanted (a static cause of the scene surface's capability bit).
  bool Fh1SceneStereoWanted() { return Fh1StereoWanted(); }
  void Fh1InvalidateBindings() {
    current_external_compute_pipeline_ = VK_NULL_HANDLE;
    current_external_graphics_pipeline_ = VK_NULL_HANDLE;
    current_guest_graphics_pipeline_ = VK_NULL_HANDLE;
    current_graphics_descriptor_sets_bound_up_to_date_ = 0;
    if (fh1_dlss_ && fh1_dlss_->UsesMetalFx()) {
      // The native pass starts a new Vulkan command buffer; dynamic state is not inherited.
      dynamic_viewport_update_needed_ = dynamic_scissor_update_needed_ = true;
      dynamic_depth_bias_update_needed_ = dynamic_blend_constants_update_needed_ = true;
      dynamic_stencil_compare_mask_front_update_needed_ = dynamic_stencil_compare_mask_back_update_needed_ = true;
      dynamic_stencil_write_mask_front_update_needed_ = dynamic_stencil_write_mask_back_update_needed_ = true;
      dynamic_stencil_reference_front_update_needed_ = dynamic_stencil_reference_back_update_needed_ = true;
    }
  }
  uint64_t GetCurrentSubmission() const {
    return submission_completed_ + uint64_t(submissions_in_flight_fences_.size()) + 1;
  }
  uint64_t GetCompletedSubmission() const { return submission_completed_; }

  // Sparse binds are:
  // - In a single submission, all submitted in one vkQueueBindSparse.
  // - Sent to the queue without waiting for a semaphore.
  // Thus, multiple sparse binds between the completed and the current
  // submission, and within one submission, must not touch any overlapping
  // memory regions.
  void SparseBindBuffer(VkBuffer buffer, uint32_t bind_count, const VkSparseMemoryBind* binds,
                        VkPipelineStageFlags wait_stage_mask);

  uint64_t GetCurrentFrame() const { return frame_current_; }
  uint64_t GetCompletedFrame() const { return frame_completed_; }

  // Submission must be open to insert barriers. If no pipeline stages access
  // the resource in a synchronization scope, the stage masks should be 0 (top /
  // bottom of pipe should be specified only if explicitly needed). Returning
  // true if the barrier has actually been inserted and not dropped.
  bool PushBufferMemoryBarrier(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                               VkPipelineStageFlags src_stage_mask,
                               VkPipelineStageFlags dst_stage_mask, VkAccessFlags src_access_mask,
                               VkAccessFlags dst_access_mask,
                               uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
                               uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
                               bool skip_if_equal = true);
  bool PushImageMemoryBarrier(VkImage image, const VkImageSubresourceRange& subresource_range,
                              VkPipelineStageFlags src_stage_mask,
                              VkPipelineStageFlags dst_stage_mask, VkAccessFlags src_access_mask,
                              VkAccessFlags dst_access_mask, VkImageLayout old_layout,
                              VkImageLayout new_layout,
                              uint32_t src_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
                              uint32_t dst_queue_family_index = VK_QUEUE_FAMILY_IGNORED,
                              bool skip_if_equal = true);
  // Returns whether any barriers have been submitted - if true is returned, the
  // render pass will also be closed.
  bool SubmitBarriers(bool force_end_render_pass);

  // If not started yet, begins a render pass from the render target cache.
  // Submission must be open.
  void SubmitBarriersAndEnterRenderTargetCacheRenderPass(
      VkRenderPass render_pass, const VulkanRenderTargetCache::Framebuffer* framebuffer);
  // Overload for transfer operations with dynamic rendering.
  void SubmitBarriersAndEnterRenderTargetCacheRenderPass(
      VkRenderPass render_pass, const VulkanRenderTargetCache::Framebuffer* framebuffer,
      VkImageView transfer_dest_view, bool transfer_dest_is_depth);
  // Must be called before doing anything outside the render pass scope,
  // including adding pipeline barriers that are not a part of the render pass
  // scope. Submission must be open.
  void EndRenderPass();

  // Shared memory upload hoisting (VulkanSharedMemory::UploadRanges): in a render pass begun for
  // guest draws, an upload of pages that no draw in the render pass has read yet is recorded
  // before the render pass (after the barriers preceding it) instead of ending it. Without
  // this, every vertex or index upload in a render pass (tens of thousands a second in a Forza
  // race) ends it, copies between two barriers and begins it again.
  // Whether an upload of these shared memory pages (first, count) can be hoisted now.
  bool CanHoistSharedMemoryUpload(
      const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges) const;
  // A new value for every render pass that hoisted commands can go before.
  uint64_t hoist_render_pass_serial() const { return hoist_render_pass_serial_; }
  // Between these, the deferred command buffer's commands go before the current render pass.
  void BeginHoistedCommands() { deferred_command_buffer_.SetWritingHoisted(true); }
  void EndHoistedCommands() {
    deferred_command_buffer_.SetWritingHoisted(false);
    deferred_command_buffer_.ExtendHoistPoint(hoist_point_);
  }
  // Records that the GPU reads (or will read, for the upload itself) these bytes of the shared
  // memory in the current render pass, so they are not uploaded before it any more.
  void MarkSharedMemoryReadInRenderPass(uint32_t start, uint32_t length);

  VkDescriptorSetLayout GetSingleTransientDescriptorLayout(
      SingleTransientDescriptorLayout transient_descriptor_layout) const {
    return descriptor_set_layouts_single_transient_[size_t(transient_descriptor_layout)];
  }
  // A frame must be open.
  VkDescriptorSet AllocateSingleTransientDescriptor(
      SingleTransientDescriptorLayout transient_descriptor_layout);

  // The returned reference is valid until a cache clear.
  VkDescriptorSetLayout GetTextureDescriptorSetLayout(bool is_vertex, size_t texture_count,
                                                      size_t sampler_count);
  // ReIGlue 1270: the signs of the textures bound for the draw being issued (requested before
  // its pipeline is configured), for the pipeline cache's specialized pipelines.
  uint8_t GetActiveTextureSwizzledSigns(uint32_t fetch_constant_index) const;

  // The returned reference is valid until a cache clear.
  const VulkanPipelineCache::PipelineLayoutProvider* GetPipelineLayout(size_t texture_count_pixel,
                                                                       size_t sampler_count_pixel,
                                                                       size_t texture_count_vertex,
                                                                       size_t sampler_count_vertex);

  // Returns a single temporary GPU-side buffer within a submission for tasks
  // like texture untiling and resolving. May push a buffer memory barrier into
  // the initial usage. Submission must be open.
  ScratchBufferAcquisition AcquireScratchGpuBuffer(VkDeviceSize size,
                                                   VkPipelineStageFlags initial_stage_mask,
                                                   VkAccessFlags initial_access_mask);

  // Binds a graphics pipeline for host-specific purposes, invalidating the
  // affected state. keep_dynamic_* must be false (to invalidate the dynamic
  // state after binding the pipeline with the same state being static, or if
  // the caller changes the dynamic state bypassing the VulkanCommandProcessor)
  // unless the caller has these state variables as dynamic and uses the
  // tracking in VulkanCommandProcessor to modify them.
  void BindExternalGraphicsPipeline(VkPipeline pipeline, bool keep_dynamic_depth_bias = false,
                                    bool keep_dynamic_blend_constants = false,
                                    bool keep_dynamic_stencil_mask_ref = false);
  void BindExternalComputePipeline(VkPipeline pipeline);
  void SetViewport(const VkViewport& viewport);
  void SetScissor(const VkRect2D& scissor);

  // Returns the text to display in the GPU backend name in the window title.
  std::string GetWindowTitleText() const;

  // FH1 (#378): called by the pipeline cache, inside a draw whose pipeline does not exist yet:
  // walks the commands queued behind the draw and starts building the pipelines they need
  // (VulkanPipelineCache::QueuePipelineAhead). fh1_pipeline_lookahead.cpp.
  void Fh1PipelineLookahead();

 protected:
  bool SetupContext() override;
  void ShutdownContext() override;

  void WriteRegister(uint32_t index, uint32_t value) override;
  void WriteRegistersFromMem(uint32_t start_index, uint32_t* base, uint32_t num_registers) override;
  void WriteRegistersFromHost(uint32_t start_index, const uint32_t* values,
                              uint32_t num_registers) override;
  // FH1 (#607, patch 0450): the two above, guest or host byte order.
  template <bool kGuestEndian>
  void WriteRegistersImpl(uint32_t start_index, const uint32_t* base, uint32_t num_registers);
  bool ExecutePacketType3_EVENT_WRITE_ZPD(memory::RingBuffer* reader, uint32_t packet,
                                          uint32_t count) override;

  void OnGammaRamp256EntryTableValueWritten() override;
  void OnGammaRampPWLValueWritten() override;
  void OnPrimaryBufferEnd() override;
  // FH1 (#536): resolves seen for the first time (readback_resolve = some) put in guest memory
  // when the GPU has done their copy, without waiting for it (vulkan_readback_defer).
  struct Fh1PendingReadback {
    uint64_t submission = 0;  // the copy's
    uint64_t key = 0;         // in readback_buffers_
    uint32_t index = 0;       // its buffer
    uint32_t address = 0;
    uint32_t length = 0;
    bool dropped = false;     // a later resolve wrote over the range first
  };
  std::deque<Fh1PendingReadback> fh1_pending_readbacks_;
  // Puts in guest memory the copies the GPU has done.
  void Fh1LandDoneReadbacks();
  void Fh1WarnIncompleteReadback(uint32_t address, uint32_t length);

  void IssueSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                 uint32_t frontbuffer_height) override;

  Shader* LoadShader(xenos::ShaderType shader_type, uint32_t guest_address,
                     const uint32_t* host_address, uint32_t dword_count) override;

  bool IssueDraw(xenos::PrimitiveType prim_type, uint32_t index_count,
                 IndexBufferInfo* index_buffer_info, bool major_mode_explicit) override;
  bool IssueCopy() override;
  // FH1 (#474): gpu_split_command_processor.
  bool SupportsRecordThread() const override { return true; }

 private:
  // GetVulkanDevice's pointer, set in the constructor (null while the members are made).
  ui::vulkan::VulkanDevice* fh1_vulkan_device_ = nullptr;

  struct CommandBuffer {
    VkCommandPool pool;
    VkCommandBuffer buffer;
    VkCommandBuffer continuation = VK_NULL_HANDLE;
  };

  struct SparseBufferBind {
    VkBuffer buffer;
    size_t bind_offset;
    uint32_t bind_count;
  };

  // Threaded submission (vulkan_threaded_submission): EndSubmission hands the closed
  // submission to a thread that records its deferred commands into the Vulkan command buffer
  // and submits it, while the command processor goes on with the next packets. Before, that
  // replay (mostly driver time) ran on the command processor thread at every submission.
  struct SubmissionJob {
    uint64_t submission;
    DeferredCommandBuffer::Streams streams;
    CommandBuffer command_buffer;
    VkFence fence;
    std::vector<VkSemaphore> wait_semaphores;
    std::vector<VkPipelineStageFlags> wait_stage_masks;
    // A job without a command buffer (command_buffer.buffer null): work to run on the thread
    // after the jobs before it, the presenter's publish step (vulkan_present_on_submission_thread).
    std::function<void()> callback;
  };
  void SubmissionThread();
  VkResult ReplayAndSubmit(const CommandBuffer& buffer, const DeferredCommandBuffer::Streams& streams,
                           VkFence fence, const std::vector<VkSemaphore>& waits,
                           const std::vector<VkPipelineStageFlags>& stages);
  // Waits until the submission thread has submitted everything up to `submission` (or
  // failed to).
  void AwaitSubmissionThread(uint64_t submission);
  void ShutdownSubmissionThread();
  // FH1 (#476), after Pinyon Shift (ShiftGlue 960d853, BSD-3): with vulkan_present_on_submission_thread,
  // the swap does not wait for the thread to replay the frame. The presenter's publish step (making
  // the image the next to present, painting it, the VR export and the image's fence) is queued
  // behind the frame's submission instead, and the next swap waits for it only if it has not run.
  void DeferPresentStep(std::function<void()> step);
  // Waits until every queued publish step has run.
  void AwaitPresentSteps();

  union TextureDescriptorSetLayoutKey {
    uint32_t key;
    struct {
      // If texture and sampler counts are both 0, use
      // descriptor_set_layout_empty_ instead as these are owning references.
      uint32_t texture_count : 16;
      uint32_t sampler_count : 15;
      uint32_t is_vertex : 1;
    };

    TextureDescriptorSetLayoutKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const TextureDescriptorSetLayoutKey& key) const {
        return std::hash<decltype(key.key)>{}(key.key);
      }
    };
    bool operator==(const TextureDescriptorSetLayoutKey& other_key) const {
      return key == other_key.key;
    }
    bool operator!=(const TextureDescriptorSetLayoutKey& other_key) const {
      return !(*this == other_key);
    }
  };

  union PipelineLayoutKey {
    uint64_t key;
    struct {
      // Pixel textures in the low bits since those are varied much more
      // commonly.
      uint16_t texture_count_pixel;
      uint16_t sampler_count_pixel;
      uint16_t texture_count_vertex;
      uint16_t sampler_count_vertex;
    };

    PipelineLayoutKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const PipelineLayoutKey& key) const {
        return std::hash<decltype(key.key)>{}(key.key);
      }
    };
    bool operator==(const PipelineLayoutKey& other_key) const { return key == other_key.key; }
    bool operator!=(const PipelineLayoutKey& other_key) const { return !(*this == other_key); }
  };

  class PipelineLayout : public VulkanPipelineCache::PipelineLayoutProvider {
   public:
    explicit PipelineLayout(VkPipelineLayout pipeline_layout,
                            VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref,
                            VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref)
        : pipeline_layout_(pipeline_layout),
          descriptor_set_layout_textures_vertex_ref_(descriptor_set_layout_textures_vertex_ref),
          descriptor_set_layout_textures_pixel_ref_(descriptor_set_layout_textures_pixel_ref) {}
    VkPipelineLayout GetPipelineLayout() const override { return pipeline_layout_; }
    VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref() const {
      return descriptor_set_layout_textures_vertex_ref_;
    }
    VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref() const {
      return descriptor_set_layout_textures_pixel_ref_;
    }

   private:
    VkPipelineLayout pipeline_layout_;
    VkDescriptorSetLayout descriptor_set_layout_textures_vertex_ref_;
    VkDescriptorSetLayout descriptor_set_layout_textures_pixel_ref_;
  };

  struct UsedSingleTransientDescriptor {
    uint64_t frame;
    SingleTransientDescriptorLayout layout;
    VkDescriptorSet set;
  };

  struct UsedTextureTransientDescriptorSet {
    uint64_t frame;
    TextureDescriptorSetLayoutKey layout;
    VkDescriptorSet set;
  };

  enum SwapApplyGammaDescriptorSet : uint32_t {
    kSwapApplyGammaDescriptorSetRamp,
    kSwapApplyGammaDescriptorSetSource,

    kSwapApplyGammaDescriptorSetCount,
  };
  enum SwapApplyGammaComputeDescriptorSet : uint32_t {
    kSwapApplyGammaComputeDescriptorSetRamp,
    kSwapApplyGammaComputeDescriptorSetSource,
    kSwapApplyGammaComputeDescriptorSetDestination,

    kSwapApplyGammaComputeDescriptorSetCount,
  };
  struct SwapApplyGammaConstants {
    uint32_t size[2];
  };
  enum SwapFxaaDescriptorSet : uint32_t {
    kSwapFxaaDescriptorSetSource,
    kSwapFxaaDescriptorSetDestination,

    kSwapFxaaDescriptorSetCount,
  };
  struct SwapFxaaConstants {
    uint32_t size[2];
    float size_inv[2];
  };

  // Framebuffer for the current presenter's guest output image revision, and
  // its usage tracking.
  struct SwapFramebuffer {
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    uint64_t version = UINT64_MAX;
    uint64_t last_submission = 0;
  };

  // BeginSubmission and EndSubmission may be called at any time. If there's an
  // open non-frame submission, BeginSubmission(true) will promote it to a
  // frame. EndSubmission(true) will close the frame no matter whether the
  // submission has already been closed.
  // Unlike on Direct3D 12, submission boundaries do not imply any memory
  // barriers aside from an incoming host write (but not outgoing host read)
  // dependency.

  // Rechecks submission number and reclaims per-submission resources. Pass 0 as
  // the submission to await to simply check status, or pass
  // GetCurrentSubmission() to wait for all queue operations to be completed.
  void CheckSubmissionFenceAndDeviceLoss(uint64_t await_submission);
  // If is_guest_command is true, a new full frame - with full cleanup of
  // resources and, if needed, starting capturing - is opened if pending (as
  // opposed to simply resuming after mid-frame synchronization). Returns
  // whether a submission is open currently and the device is not lost.
  bool BeginSubmission(bool is_guest_command);
  // If is_swap is true, a full frame is closed - with, if needed, cache
  // clearing and stopping capturing. Returns whether the submission was done
  // successfully, if it has failed, leaves it open.
  bool EndSubmission(bool is_swap);
  bool AwaitAllQueueOperationsCompletion() {
    CheckSubmissionFenceAndDeviceLoss(GetCurrentSubmission());
    return !submission_open_ && submissions_in_flight_fences_.empty();
  }
  // Keep primary-buffer-end submit behavior aligned with D3D12: only submit
  // when immediate submission is safe.
  bool CanEndSubmissionImmediately() const;

  void ClearTransientDescriptorPools();
  bool IssueCopy_ReadbackResolvePath();
  bool IssueDraw_MemexportReadbackFullPath(uint32_t total_size);
  bool IssueDraw_MemexportReadbackFastPath(uint32_t total_size);

  void SplitPendingBarrier();

  void DestroyScratchBuffer();
  bool InitializeOcclusionQueryResources();
  void ShutdownOcclusionQueryResources();
  bool BeginGuestOcclusionQuery(uint32_t sample_count_address);
  bool EndGuestOcclusionQuery(uint32_t sample_count_address);
  bool AcquireOcclusionQueryIndex(uint32_t& host_index_out);
  void DisableHostOcclusionQueries();
  uint64_t NormalizeOcclusionSamples(uint64_t samples) const;
  void WriteGuestOcclusionResult(uint32_t sample_count_address, uint64_t samples);
  void InvalidateAllVertexBufferResidency();
  void InvalidateVertexBufferResidency(uint32_t vfetch_index);
  void InvalidateVertexBufferResidencyRange(uint32_t first_vfetch, uint32_t last_vfetch);
  struct ReadbackBuffer {
    VkBuffer buffers[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceMemory memories[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    void* mapped_data[2] = {nullptr, nullptr};
    uint32_t sizes[2] = {0, 0};
    uint64_t submission_written[2] = {0, 0};
    uint32_t written_size[2] = {0, 0};
    uint32_t current_index = 0;
    uint64_t last_used_frame = 0;
    // Resolve "some" mode keeps the first CPU copy until this entry is evicted.
    bool resolve_cpu_copy_valid = false;
    // FH1 (#536): copies of this entry still on their way to guest memory (not evicted).
    uint32_t pending_landings = 0;
  };
  void EvictOldReadbackBuffers(std::unordered_map<uint64_t, ReadbackBuffer>& buffer_map);
  // FH1 (#536): resolve readback host buffers kept for the next miss instead of freed
  // (vulkan_readback_reuse_buffers): "some" gives a key's buffer back once its copy is in guest
  // memory, and an evicted key's buffers come here too, so a miss takes one of these instead of
  // a new allocation, and an eviction frees nothing.
  struct Fh1SpareReadback {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapping = nullptr;
    uint32_t size = 0;
    uint64_t submission = 0;  // usable again when this submission is done
    uint64_t frame = 0;       // given back in this frame
  };
  std::vector<Fh1SpareReadback> fh1_spare_readbacks_;
  uint64_t fh1_spare_readback_bytes_ = 0;
  bool Fh1TakeSpareReadback(ReadbackBuffer& readback, uint32_t index, uint32_t size);
  void Fh1GiveBackReadback(ReadbackBuffer& readback, uint32_t index, uint64_t submission);
  void Fh1DestroySpareReadbacks(uint64_t older_than_frame);
  // 1500 (FH1 #1182): the buffer `index` of `readback` destroyed, once the GPU is done with the
  // last copy into it, and its slot emptied.
  void Fh1DestroyReadback(ReadbackBuffer& readback, uint32_t index);
  uint64_t readback_buffers_destroyed_late_ = 0;
  static constexpr uint64_t kSpareReadbackMaxBytes = 64 * 1024 * 1024;
  static constexpr uint64_t kSpareReadbackAgeFrames = 600;
  static constexpr uint32_t kReadbackBufferSizeIncrement = 16 * 1024 * 1024;
  static constexpr size_t kMaxReadbackBuffers = 256;
  static constexpr uint64_t kReadbackBufferEvictionAgeFrames = 60;
  // FH1 (#536): resolves of this size or more are not copied back without a wait (a car's targets
  // are 4-64 KB; the thumbnail of a vinyl group, 256x128, is exactly this).
  static constexpr uint32_t kDeferMaxBytes = 128 * 1024;
  static inline uint32_t AlignReadbackBufferSize(uint32_t size) {
    if (size < 1 * 1024 * 1024) {
      return rex::align(size, 256u * 1024u);
    }
    if (size < 4 * 1024 * 1024) {
      return rex::align(size, 1u * 1024u * 1024u);
    }
    return rex::align(size, kReadbackBufferSizeIncrement);
  }
  static inline uint64_t MakeMemexportReadbackKey(uint32_t first_base_address_dwords,
                                                  uint32_t total_size) {
    return (uint64_t(first_base_address_dwords) << 32) | uint64_t(total_size);
  }
  struct ResolveDownscaleConstants {
    uint32_t scale_x;
    uint32_t scale_y;
    uint32_t pixel_size_log2;
    uint32_t tile_count;
    uint32_t source_offset_bytes;
    // Bit 0: center sample; bit 1: RGBA8 box filter (car thumbnails, 8:8:8:8 color copies);
    // bit 2: 2:10:10:10 box filter, its endianness (up to 16in32) in bits 4-5.
    uint32_t half_pixel_offset;
  };
  bool EnsureSwapFxaaSourceImage(uint32_t width, uint32_t height);
  void DestroySwapFxaaSourceImage();

  void UpdateDynamicState(const draw_util::ViewportInfo& viewport_info, bool primitive_polygonal,
                          reg::RB_DEPTHCONTROL normalized_depth_control);
  void UpdateSystemConstantValues(
      bool primitive_polygonal,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      bool shader_32bit_index_dma, uint32_t compute_memexport_vertex_count,
      const draw_util::ViewportInfo& viewport_info, uint32_t used_texture_mask,
      reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask);
  bool UpdateBindings(const VulkanShader* vertex_shader, const VulkanShader* pixel_shader);
  // Allocates a descriptor set and fills one or two VkWriteDescriptorSet
  // structure instances (for images and samplers).
  // The descriptor set layout must be the one for the given is_vertex,
  // texture_count, sampler_count (from GetTextureDescriptorSetLayout - may be
  // already available at the moment of the call, no need to locate it again).
  // Returns how many VkWriteDescriptorSet structure instances have been
  // written, or 0 if there was a failure to allocate the descriptor set or no
  // bindings were requested.
  uint32_t WriteTransientTextureBindings(bool is_vertex, uint32_t texture_count,
                                         uint32_t sampler_count,
                                         VkDescriptorSetLayout descriptor_set_layout,
                                         const VkDescriptorImageInfo* texture_image_info,
                                         const VkDescriptorImageInfo* sampler_image_info,
                                         VkWriteDescriptorSet* descriptor_set_writes_out);

  bool device_lost_ = false;

  bool cache_clear_requested_ = false;

  // FH1 (#241): render targets are cached for the whole session, one per EDRAM layout, and
  // at a high resolution scale they fill the device memory. TrimRenderTargetsIfNeeded frees
  // those holding no EDRAM data at a frame end when the memory is nearly full.
  void TrimRenderTargetsIfNeeded();
  bool render_target_trim_requested_ = false;
  uint64_t render_target_trim_next_check_frame_ = 0;
  uint64_t render_target_trim_next_allowed_frame_ = 0;

  // Host shader types that guest shaders can be translated into - they can
  // access the shared memory (via vertex fetch, memory export, or manual index
  // buffer reading) and textures.
  VkPipelineStageFlags guest_shader_pipeline_stages_ = 0;
  VkShaderStageFlags guest_shader_vertex_stages_ = 0;

  std::vector<VkFence> fences_free_;
  std::vector<VkSemaphore> semaphores_free_;

  bool submission_open_ = false;
  uint64_t submission_completed_ = 0;
  // In case vkQueueSubmit fails after something like a successful
  // vkQueueBindSparse, to wait correctly on the next attempt.
  std::vector<VkSemaphore> current_submission_wait_semaphores_;
  std::vector<VkPipelineStageFlags> current_submission_wait_stage_masks_;
  std::vector<VkFence> submissions_in_flight_fences_;
  std::deque<std::pair<uint64_t, VkSemaphore>> submissions_in_flight_semaphores_;

  static constexpr uint32_t kMaxFramesInFlight = 3;
  bool frame_open_ = false;
  // Tracks whether any draw in the current frame used an async placeholder
  // graphics pipeline and may have produced incomplete output.
  bool frame_used_async_placeholder_pipeline_ = false;
  // FH1 (#167): whether the last frames used placeholders, and since when (IssueSwap); whether
  // this frame skipped a draw that must not be missing from a shown frame (Fh1SkipMustHoldFrame);
  // what is left of this frame's wait for pipelines being built (Fh1PipelineWaitMs).
  bool fh1_incomplete_frames_ = false;
  std::chrono::steady_clock::time_point fh1_incomplete_since_{};
  bool fh1_frame_skipped_critical_ = false;
  double fh1_pipeline_wait_left_ms_ = 0;
  bool Fh1SkipMustHoldFrame(bool has_pixel_shader, uint32_t color_mask, uint32_t host_vertex_count);
  int32_t Fh1PipelineWaitMs() const;
  // Guest frame index, since some transient resources can be reused across
  // submissions. Values updated in the beginning of a frame.
  uint64_t frame_current_ = 1;
  uint64_t frame_completed_ = 0;
  // Submission indices of frames that have already been submitted.
  uint64_t closed_frame_submissions_[kMaxFramesInFlight] = {};

  // <Submission where last used, resource>, sorted by the submission number.
  std::deque<std::pair<uint64_t, VkDeviceMemory>> destroy_memory_;
  std::deque<std::pair<uint64_t, VkBuffer>> destroy_buffers_;
  std::deque<std::pair<uint64_t, VkImageView>> destroy_image_views_;
  std::deque<std::pair<uint64_t, VkImage>> destroy_images_;
  std::deque<std::pair<uint64_t, VkFramebuffer>> destroy_framebuffers_;

  std::vector<CommandBuffer> command_buffers_writable_;
  std::deque<std::pair<uint64_t, CommandBuffer>> command_buffers_submitted_;
  DeferredCommandBuffer deferred_command_buffer_;

  // Threaded submission (SubmissionJob). A submission's fence may only be waited for once the
  // thread has submitted it (submission_thread_submitted_).
  std::unique_ptr<rex::thread::Thread> submission_thread_;
  std::mutex submission_thread_mutex_;
  std::condition_variable submission_thread_request_cond_;
  std::condition_variable submission_thread_done_cond_;
  std::deque<SubmissionJob> submission_thread_jobs_;
  std::vector<DeferredCommandBuffer::Streams> submission_thread_free_streams_;
  bool submission_thread_shutdown_ = false;
  // The last submission the thread has handled (submitted, or failed to).
  std::atomic<uint64_t> submission_thread_submitted_{0};
  std::atomic<bool> submission_thread_failed_{false};
  std::atomic<bool> submission_thread_device_lost_{false};
  // The presenter whose publish steps run on the submission thread (nullptr: none), the steps
  // queued so far (command processor thread) and the steps the thread has run.
  ui::Presenter* present_deferred_presenter_ = nullptr;
  uint64_t present_steps_queued_ = 0;
  std::atomic<uint64_t> present_steps_done_{0};

  std::vector<VkSparseMemoryBind> sparse_memory_binds_;
  std::vector<SparseBufferBind> sparse_buffer_binds_;
  // SparseBufferBind converted to VkSparseBufferMemoryBindInfo to this buffer
  // on submission (because pBinds should point to a place in std::vector, but
  // it may be reallocated).
  std::vector<VkSparseBufferMemoryBindInfo> sparse_buffer_bind_infos_temp_;
  VkPipelineStageFlags sparse_bind_wait_stage_mask_ = 0;

  // Temporary storage with reusable memory for creating descriptor set layouts.
  std::vector<VkDescriptorSetLayoutBinding> descriptor_set_layout_bindings_;
  // Temporary storage with reusable memory for writing image and sampler
  // descriptors.
  std::vector<VkDescriptorImageInfo> descriptor_write_image_info_;

  std::unique_ptr<ui::vulkan::VulkanUploadBufferPool> uniform_buffer_pool_;

  // Descriptor set layouts used by different shaders.
  VkDescriptorSetLayout descriptor_set_layout_empty_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout descriptor_set_layout_constants_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSetLayout, size_t(SingleTransientDescriptorLayout::kCount)>
      descriptor_set_layouts_single_transient_{};
  VkDescriptorSetLayout descriptor_set_layout_shared_memory_and_edram_ = VK_NULL_HANDLE;

  // Descriptor set layouts are referenced by pipeline_layouts_.
  std::unordered_map<TextureDescriptorSetLayoutKey, VkDescriptorSetLayout,
                     TextureDescriptorSetLayoutKey::Hasher>
      descriptor_set_layouts_textures_;
  // Pipeline layouts are referenced by VulkanPipelineCache.
  std::unordered_map<PipelineLayoutKey, PipelineLayout, PipelineLayoutKey::Hasher>
      pipeline_layouts_;

  // No specific reason for 32768, just the "too much" descriptor count from
  // Direct3D 12 PIX warnings.
  static constexpr uint32_t kLinkedTypeDescriptorPoolSetCount = 32768;
  static const VkDescriptorPoolSize kDescriptorPoolSizeUniformBuffer;
  static const VkDescriptorPoolSize kDescriptorPoolSizeDynamicUniformBuffer;
  static const VkDescriptorPoolSize kDescriptorPoolSizeStorageBuffer;
  static const VkDescriptorPoolSize kDescriptorPoolSizeStorageImage;
  static const VkDescriptorPoolSize kDescriptorPoolSizeTextures[2];
  ui::vulkan::LinkedTypeDescriptorSetAllocator transient_descriptor_allocator_uniform_buffer_;
  ui::vulkan::LinkedTypeDescriptorSetAllocator transient_descriptor_allocator_dynamic_uniform_buffer_;
  ui::vulkan::LinkedTypeDescriptorSetAllocator transient_descriptor_allocator_storage_buffer_;
  ui::vulkan::LinkedTypeDescriptorSetAllocator transient_descriptor_allocator_storage_image_;
  std::deque<UsedSingleTransientDescriptor> single_transient_descriptors_used_;
  std::array<std::vector<VkDescriptorSet>, size_t(SingleTransientDescriptorLayout::kCount)>
      single_transient_descriptors_free_;
  // <Usage frame, set>.
  std::deque<std::pair<uint64_t, VkDescriptorSet>> constants_transient_descriptors_used_;
  std::vector<VkDescriptorSet> constants_transient_descriptors_free_;

  ui::vulkan::LinkedTypeDescriptorSetAllocator transient_descriptor_allocator_textures_;
  std::deque<UsedTextureTransientDescriptorSet> texture_transient_descriptor_sets_used_;
  std::unordered_map<TextureDescriptorSetLayoutKey, std::vector<VkDescriptorSet>,
                     TextureDescriptorSetLayoutKey::Hasher>
      texture_transient_descriptor_sets_free_;

  std::unique_ptr<VulkanSharedMemory> shared_memory_;

  std::unique_ptr<VulkanPrimitiveProcessor> primitive_processor_;

  std::unique_ptr<VulkanRenderTargetCache> render_target_cache_;

  std::unique_ptr<VulkanPipelineCache> pipeline_cache_;

  std::unique_ptr<VulkanTextureCache> texture_cache_;
  // Experimental FH1 scene/UI split. The inactive pair stays alive across frames.
  std::unique_ptr<VulkanRenderTargetCache> fh1_other_render_targets_;
  std::unique_ptr<VulkanTextureCache> fh1_other_textures_;
  std::unique_ptr<VulkanPipelineCache> fh1_other_pipelines_;
  std::unique_ptr<Fh1Dlss> fh1_dlss_;
  bool fh1_split_enabled_ = false;
  bool fh1_native_hud_active_ = true;
  bool fh1_scene_composited_ = false;
  bool fh1_seed_pending_ = false;
  uint32_t fh1_scene_base_ = UINT32_MAX;
  VkPipeline fh1_resolve_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_resolve_layout_ = VK_NULL_HANDLE;
  // 1000 (#879): a resolve drawn on the fractional raster is copied back to guest memory from
  // the raster's part of its scaled copy (fh1_screen_raster.h, FractionalReadback).
  VkPipeline fh1_raster_readback_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_raster_readback_layout_ = VK_NULL_HANDLE;
  bool fh1_raster_readback_failed_ = false;
  uint64_t fh1_raster_readbacks_ = 0;
  uint64_t fh1_raster_readbacks_logged_ = 0;
  bool Fh1RasterReadback(VkDescriptorSet descriptor_set, uint32_t tile_count,
                         uint32_t source_offset_bytes, uint32_t written_address,
                         uint32_t written_length);
  // `written_back` (FH1 1580): the shadow lease wrote the range back into guest memory in this
  // format and endian, not the resolve in the registers.
  bool Fh1SynchronizeResolve(uint32_t address, uint32_t length,
                             const reg::RB_COPY_DEST_INFO* written_back = nullptr);
  void Fh1NoteResolve(uint32_t address, uint32_t length);
  // FH1 (1510, #1221): Direct3D's clear view drawn on its 1x owner (rex/graphics/fh1_clear_view.h).
  // The verdict for the draw being recorded, from its registers, the host state and (with
  // with_vertices) the CPU's run of its vertex shader; the counts for the minute line.
  fh1_clear_view::Verdict Fh1ClearViewVerdict(const RegisterFile& regs, const Shader& vertex_shader,
                                              bool pixel_shader, uint32_t normalized_color_mask,
                                              reg::RB_DEPTHCONTROL normalized_depth_control,
                                              bool with_vertices);
  bool Fh1ClearViewHostAllows(const RegisterFile& regs);
  fh1_clear_view::Counts fh1_clear_view_counts_;
  uint64_t fh1_clear_view_on_owner_total_ = 0;
  uint32_t fh1_clear_view_logged_ = 0;  // verdicts already logged once (bits)
  bool fh1_clear_view_host_logged_ = false;  // the host setting that keeps views stock, once
  uint64_t fh1_clear_view_shader_hash_ = 0;  // the last vertex shader walked
  bool fh1_clear_view_shader_walked_ = false;
  bool fh1_clear_view_shader_from_fetch_ = false;
  // FH1 (#380): ambient occlusion in the world's sun shadow mask (fh1_world_ao.cpp).
  struct Fh1WorldAo;
  Fh1WorldAo* fh1_world_ao_ = nullptr;
  // 0681 (test only): the picture-test aids FORZA_TEST_PHOTO_LIVE and FORZA_TEST_DUMP_RESOLVE
  // (src/graphics/fh1_test_aids.h), and 1550's FORZA_TEST_SHADOW_CEILING
  // (src/graphics/fh1_shadow_ceiling.h); their state is fh1_test_aids_, the class's last member.
  struct Fh1TestAids;
  void Fh1TestAidsSetup();
  void Fh1TestAidsShutdown();
  bool Fh1TestAidsDropDraw(const Shader* pixel_shader);
  bool Fh1TestAidsDropResolve();
  void Fh1TestAidsResolved(uint32_t written_address, uint32_t written_length);
  void Fh1TestAidsSwap();
  // FH1 (#551): breadcrumbs per draw, and the report of the draw the GPU was on when the device
  // was lost (fh1_device_lost_trail.h).
  void Fh1BreadcrumbsInitialize();
  // FH1 (#640): fh1_gpu_profile's zone for the draw being recorded.
  void Fh1SetDrawGpuZone(uint64_t pixel_shader);
  void Fh1ReportDeviceLost(const char* source);
  // FH1 (#1131): the breadcrumb lines of that report (Fh1ReportDeviceLost adds the driver's).
  void Fh1ReportBreadcrumbs(const char* source);
  void Fh1WorldAoInitialize();
  void Fh1WorldAoShutdown();
  bool Fh1WorldAoBeforeDraw(const Shader* pixel_shader, uint32_t used_texture_mask);
  void Fh1WorldAoAfterDraw(const Shader* pixel_shader);
  bool Fh1WorldAoResources(uint32_t width, uint32_t height);
  void Fh1WorldAoCompute(VkImageView depth_view, VkImageView packed_view);
  VkPipeline Fh1WorldAoApplyPipeline(VulkanRenderTargetCache::RenderPassKey key);
  bool Fh1WorldAoProjection(float* params);
  // FH1 (0620): the native renderer's shadow mode content compare
  // (fh1_native_shadow_compare.cpp).
  struct Fh1ShadowCompare;
  Fh1ShadowCompare* fh1_shadow_compare_ = nullptr;
  void Fh1ShadowCompareShutdown();
  bool Fh1ShadowCompareCompute(const uint32_t* words, uint32_t count);
  bool Fh1ShadowCompareRun();
  void Fh1SelectNativeHud(bool native_hud);
  bool Fh1CreateRenderCaches(uint32_t scale_x, uint32_t scale_y);
  void Fh1ApplyGraphicsRequest();
  std::string fh1_last_graphics_request_;
  std::filesystem::path fh1_storage_root_;
  uint32_t fh1_storage_title_ = 0;

  // FH1 HDR: pre-HUD scene copies are retired independently per in-flight frame.
  struct HdrScene {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    uint64_t submission = 0, frame = UINT64_MAX;
  };
  std::array<HdrScene, kMaxFramesInFlight> hdr_scenes_{};
  uint32_t hdr_scene_base_ = UINT32_MAX;
  bool hdr_capture_attempted_ = false;
  void CaptureHdrScene();
  void DestroyHdrScene(HdrScene& scene);
  bool EnsureSwapHudMask();
  VkDescriptorSetLayout swap_hud_mask_set_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool swap_hud_mask_descriptor_pool_ = VK_NULL_HANDLE;
  VkPipelineLayout swap_hud_mask_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline swap_hud_mask_pipeline_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_hud_mask_descriptor_sets_{};
  bool swap_hud_mask_failed_ = false;

  // Patch 0393: VR layers for the guest output export (rex/ui/vulkan/guest_output_export.h): the
  // HDR path's pre-HUD snapshot through the swap's gamma ramp, and the HUD alone.
  struct Fh1VrSlot;
  std::vector<std::shared_ptr<Fh1VrSlot>> fh1_vr_slots_;
  VkDescriptorSetLayout fh1_vr_hud_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_vr_hud_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline fh1_vr_hud_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorPool fh1_vr_descriptor_pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_gamma_source_sets_{};
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_gamma_destination_sets_{};
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_hud_sets_{};
  bool fh1_vr_failed_ = false;
  bool Fh1VrLayersWanted() const;
  bool Fh1VrEnsurePipelines();
  std::shared_ptr<Fh1VrSlot> Fh1VrTakeSlot(uint32_t width, uint32_t height);
  void Fh1VrLayers(VkImage guest_output, VkImageView guest_output_view, uint32_t width,
                   uint32_t height, VkImageView snapshot_view, VkPipeline gamma_pipeline,
                   VkDescriptorSet gamma_ramp_set, uint32_t frame_index);
  void Fh1VrDestroy();
  // Patch 0394: stereo from the scene and the depth pre-pass. The main view's depth, as view
  // distance, captured at the first shadow pass of the frame (the AO's hook point), per frame in
  // flight; the eyes made at the swap by splatting the scene to each eye and filling the holes.
  struct Fh1VrDepth {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
    uint64_t frame = UINT64_MAX, submission = 0;
    float projection[4] = {};  // A, B, tan of half the field of view in x and y
    bool fresh = true;  // not transitioned yet
  };
  std::array<Fh1VrDepth, kMaxFramesInFlight> fh1_vr_depths_{};
  uint32_t fh1_vr_depth_width_ = 0, fh1_vr_depth_height_ = 0;  // wanted by the last capture
  VkDescriptorSetLayout fh1_vr_depth_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_vr_depth_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline fh1_vr_depth_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout fh1_vr_stereo_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_vr_stereo_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline fh1_vr_stereo_splat_pipeline_ = VK_NULL_HANDLE;
  VkPipeline fh1_vr_stereo_resolve_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorPool fh1_vr_stereo_descriptor_pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_depth_sets_{};
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_stereo_sets_{};
  bool fh1_vr_stereo_failed_ = false;
  bool Fh1VrStereoWanted() const;
  bool Fh1VrStereoEnsurePipelines();
  void Fh1VrDepthBeforeDraw(const Shader* pixel_shader, uint32_t used_texture_mask);
  void Fh1VrEnsureDepthImages();
  bool Fh1VrStereo(Fh1VrSlot& slot, uint32_t width, uint32_t height, uint32_t frame_index);
  // Patch 0395: contrast-adaptive sharpening of the VR scene layer.
  VkDescriptorSetLayout fh1_vr_sharpen_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout fh1_vr_sharpen_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline fh1_vr_sharpen_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorPool fh1_vr_sharpen_descriptor_pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_vr_sharpen_sets_{};
  bool fh1_vr_sharpen_failed_ = false;
  bool Fh1VrSharpenEnsurePipeline();
  void Fh1VrSharpen(Fh1VrSlot& slot, uint32_t width, uint32_t height, uint32_t frame_index);
  // Patch 0396: true stereo. The base command processor executes the main view's segment of
  // the frame twice (CommandProcessor::Fh1Stereo*); here: which draws start and end it, each
  // eye's offset for the main view's 3D draws, the left eye's picture (the pre-HUD composite
  // before the right eye's pass) and both eyes, side by side, for the VR client.
  bool Fh1StereoWanted() override;
  void Fh1HostPacket(const uint32_t* words, uint32_t count) override;
  // FH1 (0691): the R1 scene marks on the recorder (fh1_scene_surface.h), the ledger's
  // cross-check, and the ring walk of the run-ahead measure (fh1_pipeline_lookahead.cpp).
  void Fh1ScenePassMark(const uint32_t* words, uint32_t count) override;
  void Fh1SceneLedgerSegment(uint32_t label) override;
  bool Fh1SceneCountSwapsAhead(uint32_t ring_dwords, uint32_t& swaps_out) override;
  // FH1 (0670): the pass ledger's backend part (fh1_pass_ledger.cpp): the recorder stages'
  // choices after a draw, the deferred command buffer's size, the GPU profile's tags.
  bool Fh1PassLedgerStages(uint64_t* stages) override;
  uint64_t Fh1PassLedgerWork() override;
  void Fh1PassLedgerTag(uint32_t tag) override;
  void Fh1PassLedgerStarted() override;
  // FH1 (0680): a draw FORZA_TEST_SKIP_PASS skips, without `copies`: its render targets bound.
  bool Fh1PassLedgerSkippedDraw() override;
  bool Fh1PassLedgerSkippedCopy() override;
  Fh1StereoDraw Fh1StereoClassify() override;
  void Fh1StereoBegin() override;
  bool Fh1StereoLeftDone() override;
  void Fh1StereoReplayBegin() override;
  void Fh1StereoEnd(bool right_eye_done) override;
  void Fh1StereoRegistersReplaced() override;
  SharedMemory* Fh1StereoSharedMemory() override;
  // The main view's 3D draws while an eye is drawn: the offset to take from the clip-space
  // position (zero for every other draw).
  void Fh1StereoDrawOffset(const reg::RB_DEPTHCONTROL& normalized_depth_control);
  int fh1_stereo_eye_ = -1;  // -1: mono; 0: the left eye's pass; 1: the right eye's
  float fh1_stereo_eye_clip_[2][4] = {};
  float fh1_stereo_draw_eye_[4] = {};
  uint32_t fh1_stereo_scissor_x_[2][2] = {{0, 1280}, {0, 1280}};  // guest pixels per eye
  bool fh1_stereo_draw_scissor_ = false;
  bool fh1_stereo_mirrored_ = false, fh1_stereo_handedness_known_ = false;
  uint32_t fh1_stereo_depth_base_ = UINT32_MAX;
  bool fh1_stereo_composite_seen_ = false;
  uint32_t fh1_stereo_composite_base_ = 0;
  uint64_t fh1_stereo_offset_draws_ = 0;  // this frame's draws with the eye offset (left eye)
  std::array<HdrScene, kMaxFramesInFlight> fh1_stereo_left_{};
  VkDescriptorPool fh1_stereo_descriptor_pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_stereo_gamma_source_sets_{};
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_stereo_gamma_destination_sets_{};
  std::array<VkDescriptorSet, kMaxFramesInFlight> fh1_stereo_sharpen_sets_{};
  bool fh1_stereo_failed_ = false;
  bool Fh1StereoEnsureDescriptors();
  bool Fh1StereoLayers(Fh1VrSlot& slot, uint32_t width, uint32_t height, VkPipeline gamma_pipeline,
                       VkDescriptorSet gamma_ramp_set, uint32_t frame_index);
  void Fh1VrSharpenImage(VkImageView source, VkImage destination, VkImageView destination_view,
                         VkDescriptorSet set, uint32_t width, uint32_t height);

  VkDescriptorPool shared_memory_and_edram_descriptor_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet shared_memory_and_edram_descriptor_set_;

  // Bytes 0x0...0x3FF - 256-entry gamma ramp table with B10G10R10X2 data (read
  // as R10G10B10X2 with swizzle).
  // Bytes 0x400...0x9FF - 128-entry PWL R16G16 gamma ramp (R - base, G - delta,
  // low 6 bits of each are zero, 3 elements per entry).
  // kMaxFramesInFlight pairs of gamma ramps if in host-visible memory and
  // uploaded directly, one otherwise.
  VkDeviceMemory gamma_ramp_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer gamma_ramp_buffer_ = VK_NULL_HANDLE;
  // kMaxFramesInFlight pairs, only when the gamma ramp buffer is not
  // host-visible.
  VkDeviceMemory gamma_ramp_upload_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer gamma_ramp_upload_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize gamma_ramp_upload_memory_size_;
  uint32_t gamma_ramp_upload_memory_type_;
  // Mapping of either gamma_ramp_buffer_memory_ (if it's host-visible) or
  // gamma_ramp_upload_buffer_memory_ (otherwise).
  void* gamma_ramp_upload_mapping_;
  std::array<VkBufferView, 2 * kMaxFramesInFlight> gamma_ramp_buffer_views_{};
  // UINT32_MAX if outdated.
  uint32_t gamma_ramp_256_entry_table_current_frame_ = UINT32_MAX;
  uint32_t gamma_ramp_pwl_current_frame_ = UINT32_MAX;

  VkDescriptorSetLayout swap_descriptor_set_layout_sampled_image_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout swap_descriptor_set_layout_combined_image_sampler_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout swap_descriptor_set_layout_storage_image_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout swap_descriptor_set_layout_uniform_texel_buffer_ = VK_NULL_HANDLE;

  // Descriptor pool for allocating descriptors needed for presentation, such as
  // the destination images and the gamma ramps.
  VkDescriptorPool swap_descriptor_pool_ = VK_NULL_HANDLE;
  // Interleaved 256-entry table and PWL texel buffer descriptors.
  // kMaxFramesInFlight pairs of gamma ramps if in host-visible memory and
  // uploaded directly, one otherwise.
  std::array<VkDescriptorSet, 2 * kMaxFramesInFlight> swap_descriptors_gamma_ramp_;
  // Sampled images.
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_descriptors_source_;
  // Combined image sampler descriptors for FXAA.
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_descriptors_fxaa_source_;
  // Storage image descriptors for the apply-gamma compute pass destination.
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_descriptors_destination_storage_;
  // Separate storage image descriptors for the FXAA compute destination.
  std::array<VkDescriptorSet, kMaxFramesInFlight> swap_descriptors_fxaa_destination_storage_;

  VkSampler swap_sampler_linear_clamp_ = VK_NULL_HANDLE;

  VkPipelineLayout swap_apply_gamma_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout swap_apply_gamma_compute_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout swap_fxaa_pipeline_layout_ = VK_NULL_HANDLE;
  // Has no dependencies on specific pipeline stages on both ends to simplify
  // use in different scenarios with different pipelines - use explicit barriers
  // for synchronization.
  VkRenderPass swap_apply_gamma_render_pass_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_256_entry_table_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_pwl_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_256_entry_table_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_pwl_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_256_entry_table_fxaa_luma_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_pwl_fxaa_luma_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_256_entry_table_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_pwl_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_256_entry_table_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_pwl_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_256_entry_table_fxaa_luma_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_pwl_fxaa_luma_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_256_entry_table_fxaa_luma_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_apply_gamma_compute_pwl_fxaa_luma_rb_swap_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_fxaa_pipeline_ = VK_NULL_HANDLE;
  VkPipeline swap_fxaa_extreme_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout resolve_downscale_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipeline resolve_downscale_pipeline_ = VK_NULL_HANDLE;
  VkBuffer resolve_downscale_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory resolve_downscale_buffer_memory_ = VK_NULL_HANDLE;
  uint32_t resolve_downscale_buffer_size_ = 0;

  VkImage swap_fxaa_source_image_ = VK_NULL_HANDLE;
  VkDeviceMemory swap_fxaa_source_image_memory_ = VK_NULL_HANDLE;
  VkImageView swap_fxaa_source_image_view_ = VK_NULL_HANDLE;
  uint32_t swap_fxaa_source_image_width_ = 0;
  uint32_t swap_fxaa_source_image_height_ = 0;
  uint64_t swap_fxaa_source_image_submission_ = 0;
  VkPipelineStageFlags swap_fxaa_source_stage_mask_ = 0;
  VkAccessFlags swap_fxaa_source_access_mask_ = 0;
  VkImageLayout swap_fxaa_source_layout_ = VK_IMAGE_LAYOUT_UNDEFINED;

  std::array<SwapFramebuffer, ui::vulkan::VulkanPresenter::kMaxActiveGuestOutputImageVersions>
      swap_framebuffers_;

  // Pending pipeline barriers.
  std::vector<VkBufferMemoryBarrier> pending_barriers_buffer_memory_barriers_;
  std::vector<VkImageMemoryBarrier> pending_barriers_image_memory_barriers_;
  struct PendingBarrier {
    VkPipelineStageFlags src_stage_mask = 0;
    VkPipelineStageFlags dst_stage_mask = 0;
    size_t buffer_memory_barriers_offset = 0;
    size_t image_memory_barriers_offset = 0;
  };
  std::vector<PendingBarrier> pending_barriers_;
  PendingBarrier current_pending_barrier_;

  // GPU-local scratch buffer.
  static constexpr VkDeviceSize kScratchBufferSizeIncrement = 16 * 1024 * 1024;
  VkDeviceMemory scratch_buffer_memory_ = VK_NULL_HANDLE;
  VkBuffer scratch_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize scratch_buffer_size_ = 0;
  VkPipelineStageFlags scratch_buffer_last_stage_mask_ = 0;
  VkAccessFlags scratch_buffer_last_access_mask_ = 0;
  uint64_t scratch_buffer_last_usage_submission_ = 0;
  bool scratch_buffer_used_ = false;

  static constexpr uint32_t kMaxOcclusionQueries = 8192;
  VkQueryPool occlusion_query_pool_ = VK_NULL_HANDLE;
  VkBuffer occlusion_query_readback_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory occlusion_query_readback_memory_ = VK_NULL_HANDLE;
  uint32_t occlusion_query_readback_memory_type_ = UINT32_MAX;
  VkDeviceSize occlusion_query_readback_memory_size_ = 0;
  uint8_t* occlusion_query_readback_mapping_ = nullptr;
  uint32_t occlusion_query_cursor_ = 0;
  bool occlusion_query_resources_available_ = false;
  struct ActiveOcclusionQuery {
    uint32_t sample_count_address = 0;
    uint32_t host_index = UINT32_MAX;
    bool valid = false;
  } active_occlusion_query_;
  struct VertexBufferState {
    uint32_t address = UINT32_MAX;
    uint32_t size = UINT32_MAX;
  };
  std::array<VertexBufferState, 96> vertex_buffer_states_{};
  uint64_t vertex_buffers_in_sync_[2] = {};
  std::unordered_map<uint64_t, ReadbackBuffer> readback_buffers_;
  std::unordered_map<uint64_t, ReadbackBuffer> memexport_readback_buffers_;

  // The current dynamic state of the graphics pipeline bind point. Note that
  // binding any pipeline to the bind point with static state (even if it's
  // unused, like depth bias being disabled, but the values themselves still not
  // declared as dynamic in the pipeline) invalidates such dynamic state.
  VkViewport dynamic_viewport_;
  VkRect2D dynamic_scissor_;
  // Dynamic fixed-function depth bias, blend constants, stencil state are
  // applicable only to the render target implementations where they are
  // actually involved.
  float dynamic_depth_bias_constant_factor_;
  float dynamic_depth_bias_slope_factor_;
  float dynamic_blend_constants_[4];
  // The stencil values are pre-initialized (to D3D11_DEFAULT_STENCIL_*, and the
  // initial values for front and back are the same for portability subset
  // safety) because they're updated conditionally to avoid changing the back
  // face values when stencil is disabled and the primitive type is changed
  // between polygonal and non-polygonal.
  uint32_t dynamic_stencil_compare_mask_front_ = UINT8_MAX;
  uint32_t dynamic_stencil_compare_mask_back_ = UINT8_MAX;
  uint32_t dynamic_stencil_write_mask_front_ = UINT8_MAX;
  uint32_t dynamic_stencil_write_mask_back_ = UINT8_MAX;
  uint32_t dynamic_stencil_reference_front_ = 0;
  uint32_t dynamic_stencil_reference_back_ = 0;
  bool dynamic_viewport_update_needed_;
  bool dynamic_scissor_update_needed_;
  bool dynamic_depth_bias_update_needed_;
  bool dynamic_blend_constants_update_needed_;
  bool dynamic_stencil_compare_mask_front_update_needed_;
  bool dynamic_stencil_compare_mask_back_update_needed_;
  bool dynamic_stencil_write_mask_front_update_needed_;
  bool dynamic_stencil_write_mask_back_update_needed_;
  bool dynamic_stencil_reference_front_update_needed_;
  bool dynamic_stencil_reference_back_update_needed_;

  SamplerBindingReuse sampler_reuse_[2];
  uint64_t binding_sampler_calls_ = 0, binding_sampler_hits_ = 0;
  uint64_t binding_sampler_verified_ = 0, binding_mismatches_ = 0;
  // Currently used samplers.
  std::vector<std::pair<VulkanTextureCache::SamplerParameters, VkSampler>> current_samplers_vertex_;
  std::vector<std::pair<VulkanTextureCache::SamplerParameters, VkSampler>> current_samplers_pixel_;

  // Cache render pass currently started in the command buffer with the
  // framebuffer. For dynamic rendering, current_render_pass_ is VK_NULL_HANDLE
  // but in_render_pass_ is true.
  VkRenderPass current_render_pass_;
  const VulkanRenderTargetCache::Framebuffer* current_framebuffer_;
  bool in_render_pass_ = false;

  // Upload hoisting (CanHoistSharedMemoryUpload): whether the current render pass takes
  // hoisted commands, its hoist point in the deferred command buffer, and the shared memory
  // pages its draws read (a bit per page, in 64-page words that only count if their serial is
  // the render pass's, so nothing needs clearing between render passes).
  bool hoist_render_pass_ = false;
  size_t hoist_point_ = 0;
  uint64_t hoist_render_pass_serial_ = 0;
  std::vector<uint64_t> hoist_read_pages_;
  std::vector<uint64_t> hoist_read_pages_serial_;

  // Currently bound graphics pipeline, either from the pipeline cache (with
  // potentially deferred creation - current_external_graphics_pipeline_ is
  // VK_NULL_HANDLE in this case) or a non-Xenos one
  // (current_guest_graphics_pipeline_ is VK_NULL_HANDLE in this case).
  // TODO(Triang3l): Change to a deferred compilation handle.
  VkPipeline current_guest_graphics_pipeline_;
  VkPipeline current_external_graphics_pipeline_;
  VkPipeline current_external_compute_pipeline_;

  // Pipeline layout of the current guest graphics pipeline.
  const PipelineLayout* current_guest_graphics_pipeline_layout_;
  VkDescriptorBufferInfo
      current_constant_buffer_infos_[SpirvShaderTranslator::kConstantBufferCount];
  // Whether up-to-date data has been written to constant (uniform) buffers, and
  // the buffer infos in current_constant_buffer_infos_ point to them.
  uint32_t current_constant_buffers_up_to_date_;
  // Experimental, fixed at device setup. Dynamic offsets vary per draw; keys
  // include every buffer and range, and descriptor ownership remains with the
  // existing fence-retired transient queues. Never reuse entries across frames.
  bool dynamic_uniform_constants_ = false;
  bool binding_stats_ = false;
  using DynamicConstantsKey = std::array<std::pair<VkBuffer, VkDeviceSize>,
                                        SpirvShaderTranslator::kConstantBufferCount>;
  struct DynamicConstantsHasher {
    size_t operator()(const DynamicConstantsKey& key) const {
      size_t hash = 0;
      for (const auto& [buffer, range] : key) {
        hash ^= std::hash<VkBuffer>{}(buffer) + size_t(0x9e3779b9) + (hash << 6) + (hash >> 2);
        hash ^= std::hash<VkDeviceSize>{}(range) + size_t(0x9e3779b9) + (hash << 6) + (hash >> 2);
      }
      return hash;
    }
  };
  std::unordered_map<DynamicConstantsKey, VkDescriptorSet, DynamicConstantsHasher>
      dynamic_constants_sets_;
  uint64_t dynamic_constants_frame_ = UINT64_MAX;
  uint64_t binding_draws_ = 0, binding_constant_sets_ = 0, binding_constant_hits_ = 0;

  // FH1 (#192, patch 0444): the texture descriptor sets written in this frame, by their
  // contents (vulkan_texture_descriptor_reuse, read at each frame start). Cleared at each frame,
  // with the transient pools and when a view or a sampler is destroyed.
  bool fh1_texture_set_reuse_ = false;
  fh1_descriptor_memo::DescriptorMemo<VkDescriptorSet> fh1_texture_set_memo_;
  uint64_t fh1_texture_set_memo_frame_ = UINT64_MAX;
  uint64_t fh1_texture_set_memo_handles_ = UINT64_MAX;
  std::vector<uint64_t> fh1_texture_set_words_;
  uint64_t binding_texture_sets_ = 0, binding_texture_set_hits_ = 0;
  uint64_t binding_texture_set_kept_ = 0, binding_texture_set_clears_ = 0;

  VkDescriptorSet current_graphics_descriptor_sets_[SpirvShaderTranslator::kDescriptorSetCount];
  // Whether descriptor sets in current_graphics_descriptor_sets_ point to
  // up-to-date data.
  uint32_t current_graphics_descriptor_set_values_up_to_date_;
  // Whether the descriptor sets currently bound to the command buffer - only
  // low bits for the descriptor set layouts that remained the same are kept
  // when changing the pipeline layout. May be out of sync with
  // current_graphics_descriptor_set_values_up_to_date_, but should be ensured
  // to be a subset of it at some point when it becomes important; bits for
  // non-existent descriptor set layouts may also be set, but need to be ignored
  // when they start to matter.
  uint32_t current_graphics_descriptor_sets_bound_up_to_date_;
  static_assert(SpirvShaderTranslator::kDescriptorSetCount <=
                    sizeof(current_graphics_descriptor_set_values_up_to_date_) * CHAR_BIT,
                "Bit fields storing descriptor set validity must be large enough");
  static_assert(SpirvShaderTranslator::kDescriptorSetCount <=
                    sizeof(current_graphics_descriptor_sets_bound_up_to_date_) * CHAR_BIT,
                "Bit fields storing descriptor set validity must be large enough");

  // Float constant usage masks of the last draw call.
  uint64_t current_float_constant_map_vertex_[4];
  uint64_t current_float_constant_map_pixel_[4];

  // System shader constants.
  SpirvShaderTranslator::SystemConstants system_constants_;

  // Temporary storage for memexport stream constants used in the draw.
  std::vector<draw_util::MemExportRange> memexport_ranges_;

  // 0681 (test only): null unless FORZA_TEST_PHOTO_LIVE or FORZA_TEST_DUMP_RESOLVE is set. Last,
  // so that no other member's offset moves.
  Fh1TestAids* fh1_test_aids_ = nullptr;
  // FH1 (1580): null unless vulkan_shadow_lease is on (src/graphics/vulkan/fh1_shadow_lease.h).
  // After the test aids, for the same reason.
  Fh1ShadowLease* fh1_shadow_lease_ = nullptr;
};

}  // namespace rex::graphics::vulkan
