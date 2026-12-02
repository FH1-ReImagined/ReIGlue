// FH1 native renderer R1 (patch 0690): the world scene on one detached host image with N
// samples. See fh1_scene_surface.h and rex/graphics/fh1_scene_pass.h.
#include "fh1_scene_surface.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/cvar.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/pipeline/texture/info.h>
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/vulkan/command_processor.h>
#include <rex/graphics/vulkan/deferred_command_buffer.h>
#include <rex/graphics/vulkan/fh1_gpu_profile.h>
#include <rex/graphics/vulkan/shared_memory.h>
#include <rex/graphics/vulkan/texture_cache.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/ui/vulkan/util.h>

namespace rex::graphics::vulkan {

namespace sp = fh1_scene_pass;

static_assert(sp::kMsaa1X == uint32_t(xenos::MsaaSamples::k1X) &&
              sp::kMsaa2X == uint32_t(xenos::MsaaSamples::k2X) &&
              sp::kMsaa4X == uint32_t(xenos::MsaaSamples::k4X));
static_assert(sp::kColorFormat7e3 == uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT));
static_assert(sp::kDepthFormatD24FS8 == uint32_t(xenos::DepthRenderTargetFormat::kD24FS8));
static_assert(sp::kCompareAlways == uint32_t(xenos::CompareFunction::kAlways));
static_assert(sp::kPrimitiveRectangleList == uint32_t(xenos::PrimitiveType::kRectangleList));
static_assert(sp::kEdramModeColorDepth == uint32_t(xenos::EdramMode::kColorDepth));
static_assert(sp::kSampleSelect0 == uint32_t(xenos::CopySampleSelect::k0) &&
              sp::kSampleSelect01 == uint32_t(xenos::CopySampleSelect::k01) &&
              sp::kSampleSelect0123 == uint32_t(xenos::CopySampleSelect::k0123));
static_assert(sp::kEdramTiles == xenos::kEdramTileCount);
static_assert(sp::kTileWidthSamples == xenos::kEdramTileWidthSamples &&
              sp::kTileHeightSamples == xenos::kEdramTileHeightSamples);

namespace {

uint64_t NowMs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

bool EnvironmentFlag(const char* name) {
  const char* value = std::getenv(name);
  return value && *value && std::strcmp(value, "0");
}

// FORZA_TEST_SCENE_EDRAM_POISON: what the hand-off clears the scene's 1x EDRAM with instead of the
// resolve's values: 7e3 red and blue at their largest, alpha 1; depth 0x555555, stencil 0x55.
constexpr uint32_t kPoisonColor = 0x3FFu | (0x3FFu << 20) | (3u << 30);
constexpr uint32_t kPoisonDepth = 0x55555555u;

}  // namespace

std::unique_ptr<Fh1SceneSurface> Fh1SceneSurface::CreateFromEnvironment(
    VulkanRenderTargetCache& cache) {
  const char* value = std::getenv("FORZA_TEST_SCENE_SURFACE");
  if (!value || !*value) {
    return nullptr;
  }
  const uint32_t samples = sp::ParseSamples(value);
  if (!samples) {
    REXGPU_WARN("TEST ONLY scene surface: FORZA_TEST_SCENE_SURFACE={} is not 2 or 4: off", value);
    return nullptr;
  }
  if (cache.GetPath() != RenderTargetCache::Path::kHostRenderTargets) {
    REXGPU_WARN("TEST ONLY scene surface: needs host render targets (not FSI): off");
    return nullptr;
  }
  if (cache.draw_resolution_scale_x() != 1 || cache.draw_resolution_scale_y() != 1) {
    REXGPU_WARN("TEST ONLY scene surface: render scale 1 only: off");
    return nullptr;
  }
  // The scene/HUD split's second cache (the scene's, made after the split is set) gets none: the
  // split is refused. Its first cache is at the output scale (2 or more), refused above.
  if (cache.command_processor_.fh1_split_enabled()) {
    REXGPU_WARN(
        "TEST ONLY scene surface: not with the scene/HUD split (upscalers, native HUD): off");
    return nullptr;
  }
  return std::make_unique<Fh1SceneSurface>(cache, samples);
}

Fh1SceneSurface::Fh1SceneSurface(VulkanRenderTargetCache& cache, uint32_t samples)
    : cache_(cache),
      samples_(samples),
      msaa_(xenos::MsaaSamples(sp::GuestMsaa(samples))) {
  debug_fill_ = EnvironmentFlag("FORZA_TEST_SCENE_SURFACE_DEBUG");
  poison_ = EnvironmentFlag("FORZA_TEST_SCENE_EDRAM_POISON");
  fail_hand_off_every_ = sp::ParseFailEvery(std::getenv("FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF"));
  const char* perturb = std::getenv("FH1_NATIVE_PASS_PERTURB");
  if (!sp::ParsePerturb(perturb, perturb_)) {
    REXGPU_WARN("TEST ONLY scene surface: FH1_NATIVE_PASS_PERTURB={} is not drop, shift or "
                "zbias[:N]: no perturbation",
                perturb);
  }
  // At 4x the tiles' own key: the tiled frame's render pass and pipelines.
  render_pass_key_.msaa_samples = msaa_;
  render_pass_key_.depth_and_color_used = 0b11;
  render_pass_key_.depth_format = xenos::DepthRenderTargetFormat::kD24FS8;
  render_pass_key_.color_0_view_format = xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT;
  static const char* const kPerturbNames[] = {"", "drop", "shift", "zbias"};
  REXGPU_WARN(
      "TEST ONLY scene surface ON: the one-pass scene goes to a detached 1280x720 {}x image "
      "(FORZA_TEST_SCENE_SURFACE; for tests and measurements, never for play){}{}{}{}{}",
      samples_, debug_fill_ ? ", debug fill" : "", poison_ ? ", EDRAM poison" : "",
      fail_hand_off_every_
          ? ", every " + std::to_string(fail_hand_off_every_) + "th clearing hand-off fails"
          : std::string(),
      perturb_.kind != sp::Perturb::kNone ? ", perturbation " : "",
      perturb_.kind != sp::Perturb::kNone
          ? std::string(kPerturbNames[size_t(perturb_.kind)]) + " of routed draw " +
                std::to_string(perturb_.draw)
          : std::string());
}

Fh1SceneSurface::~Fh1SceneSurface() {
  // The cache's Shutdown released the image (Release(kShutdown)) before its own resources.
  assert_true(!image_[0] && !image_[1] && framebuffer_.framebuffer == VK_NULL_HANDLE);
}

void Fh1SceneSurface::FieldsFromRegisters(const RegisterFile& regs, sp::DrawFields& f) const {
  const auto surface = regs.Get<reg::RB_SURFACE_INFO>();
  const auto color = regs.Get<reg::RB_COLOR_INFO>();
  const auto depth = regs.Get<reg::RB_DEPTH_INFO>();
  const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  f.surface_pitch = surface.surface_pitch;
  f.msaa = uint32_t(surface.msaa_samples);
  f.color_base = color.color_base;
  f.color_storage_format = uint32_t(xenos::GetStorageColorFormat(color.color_format));
  f.depth_base = depth.depth_base;
  f.depth_format = uint32_t(depth.depth_format);
  f.edram_mode = uint32_t(regs.Get<reg::RB_MODECONTROL>().edram_mode);
  f.primitive_type = uint32_t(regs.Get<reg::VGT_DRAW_INITIATOR>().prim_type);
  f.window_space_xy = regs.Get<reg::PA_CL_VTE_CNTL>().vtx_xy_fmt != 0;
  f.z_enable = depth_control.z_enable != 0;
  f.z_write = depth_control.z_write_enable != 0;
  f.stencil_enable = depth_control.stencil_enable != 0;
  f.z_function = uint32_t(depth_control.zfunc);
  f.color_mask = regs.Get<reg::RB_COLOR_MASK>().value;
}

void Fh1SceneSurface::CountFault(sp::Fault fault) {
  ++frame_.faults[size_t(fault)];
  if (fault_logs_ < 8) {
    ++fault_logs_;
    const RegisterFile& regs = cache_.register_file();
    REXGPU_WARN(
        "TEST ONLY scene surface: fault: {} (RB_SURFACE_INFO {:08X}, RB_COLOR_INFO {:08X}, "
        "RB_DEPTH_INFO {:08X}, RB_DEPTHCONTROL {:08X}, RB_COLOR_MASK {:08X})",
        sp::FaultName(fault), regs[XE_GPU_REG_RB_SURFACE_INFO], regs[XE_GPU_REG_RB_COLOR_INFO],
        regs[XE_GPU_REG_RB_DEPTH_INFO], regs[XE_GPU_REG_RB_DEPTHCONTROL],
        regs[XE_GPU_REG_RB_COLOR_MASK]);
  }
}

bool Fh1SceneSurface::BeginDraw() {
  routed_ = false;
  clear_view_ = false;
  perturb_now_ = sp::Perturb::kNone;
  if (refused_) {
    return true;
  }
  sp::DrawFields f;
  FieldsFromRegisters(cache_.register_file(), f);
  const sp::Route route = scope_.OnDraw(f);
  if (route.fault != sp::Fault::kNone) {
    CountFault(route.fault);
  }
  if (route.opened) {
    if (!EnsureImage()) {
      CountFault(sp::Fault::kImage);
      scope_.Abort();
      return true;
    }
    ++frame_.scopes;
    scope_routed_draws_ = 0;
    scope_first_pass_ = true;
    resolved_since_draw_ = false;
    fill_pending_ = debug_fill_;
    scope_render_pass_ = VK_NULL_HANDLE;
  }
  if (!route.routed) {
    return true;
  }
  routed_ = true;
  clear_view_ = route.clear_view;
  ++frame_.routed_draws;
  if (route.clear_view) {
    ++frame_.clear_view_draws;
  }
  if (route.no_target) {
    ++frame_.no_target_draws;
  }
  const uint32_t index = scope_routed_draws_++;
  if (perturb_.kind != sp::Perturb::kNone && index == perturb_.draw) {
    ++frame_.perturbed;
    if (perturb_.kind == sp::Perturb::kDrop) {
      routed_ = false;
      clear_view_ = false;
      return false;
    }
    perturb_now_ = perturb_.kind;
  }
  return true;
}

bool Fh1SceneSurface::EnsureImage() {
  if (image_[0] && image_[1] && framebuffer_.framebuffer != VK_NULL_HANDLE) {
    return true;
  }
  DestroyImage();
  using RenderTargetKey = VulkanRenderTargetCache::RenderTargetKey;
  RenderTargetKey color_key;
  color_key.base_tiles = 0;
  color_key.pitch_tiles_at_32bpp = sp::PitchTiles(samples_);
  color_key.msaa_samples = msaa_;
  color_key.is_depth = 0;
  color_key.resource_format = uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  RenderTargetKey depth_key = color_key;
  depth_key.is_depth = 1;
  depth_key.resource_format = uint32_t(xenos::DepthRenderTargetFormat::kD24FS8);
  cache_.fh1_create_height_ = sp::kHeight;
  image_[0] = cache_.CreateRenderTarget(depth_key);
  image_[1] = cache_.CreateRenderTarget(color_key);
  cache_.fh1_create_height_ = 0;
  if (!image_[0] || !image_[1]) {
    DestroyImage();
    return false;
  }
  const VkRenderPass render_pass = cache_.GetHostRenderTargetsRenderPass(render_pass_key_);
  if (render_pass == VK_NULL_HANDLE) {
    DestroyImage();
    return false;
  }
  const ui::vulkan::VulkanDevice* const vulkan_device =
      cache_.command_processor_.GetVulkanDevice();
  using VulkanRenderTarget = VulkanRenderTargetCache::VulkanRenderTarget;
  VkImageView attachments[2] = {static_cast<VulkanRenderTarget*>(image_[0])->view_depth_stencil(),
                                static_cast<VulkanRenderTarget*>(image_[1])->view_depth_color()};
  VkFramebufferCreateInfo framebuffer_create_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  framebuffer_create_info.renderPass = render_pass;
  framebuffer_create_info.attachmentCount = 2;
  framebuffer_create_info.pAttachments = attachments;
  framebuffer_create_info.width = sp::kWidth;
  framebuffer_create_info.height = sp::kHeight;
  framebuffer_create_info.layers = 1;
  VkFramebuffer framebuffer;
  if (vulkan_device->functions().vkCreateFramebuffer(vulkan_device->device(),
                                                      &framebuffer_create_info, nullptr,
                                                      &framebuffer) != VK_SUCCESS) {
    DestroyImage();
    return false;
  }
  framebuffer_ = Framebuffer(framebuffer, VkExtent2D{sp::kWidth, sp::kHeight});
  const uint64_t bytes = static_cast<VulkanRenderTarget*>(image_[0])->memory_size_ +
                         static_cast<VulkanRenderTarget*>(image_[1])->memory_size_;
  REXGPU_INFO("TEST ONLY scene surface: 1280x720 {}x colour + depth image made ({:.1f} MB)",
              samples_, double(bytes) / 1048576.0);
  return true;
}

void Fh1SceneSurface::DestroyImage() {
  if (!image_[0] && !image_[1] && framebuffer_.framebuffer == VK_NULL_HANDLE) {
    return;
  }
  const ui::vulkan::VulkanDevice* const vulkan_device =
      cache_.command_processor_.GetVulkanDevice();
  if (framebuffer_.framebuffer != VK_NULL_HANDLE) {
    vulkan_device->functions().vkDestroyFramebuffer(vulkan_device->device(),
                                                    framebuffer_.framebuffer, nullptr);
  }
  if (cache_.last_update_framebuffer_ == &framebuffer_) {
    cache_.last_update_framebuffer_ = nullptr;
  }
  framebuffer_ = Framebuffer();
  // The last binding may still point at the image.
  cache_.BindDetachedRenderTargets(nullptr, nullptr, 0);
  cache_.ResetAccumulatedRenderTargets();
  std::memset(cache_.last_update_framebuffer_attachments_, 0,
              sizeof(cache_.last_update_framebuffer_attachments_));
  for (VulkanRenderTargetCache::RenderTarget*& rt : image_) {
    delete static_cast<VulkanRenderTargetCache::VulkanRenderTarget*>(rt);
    rt = nullptr;
  }
  scope_render_pass_ = VK_NULL_HANDLE;
  last_update_routed_ = false;
  cache_.update_reuse_valid_ = false;
}

void Fh1SceneSurface::Release(sp::FreeCause cause) {
  if (!image_[0] && !image_[1] && framebuffer_.framebuffer == VK_NULL_HANDLE) {
    return;
  }
  ++frame_.frees[size_t(cause)];
  DestroyImage();
}

void Fh1SceneSurface::Bind(uint32_t used_bits) {
  cache_.BindDetachedRenderTargets(image_[0], image_[1], used_bits);
  cache_.last_update_render_pass_key_ = render_pass_key_;
  cache_.last_update_render_pass_ = scope_render_pass_;
  cache_.last_update_framebuffer_pitch_tiles_at_32bpp_ = image_[1]->key().pitch_tiles_at_32bpp;
  std::memcpy(cache_.last_update_framebuffer_attachments_,
              cache_.last_update_accumulated_render_targets(),
              sizeof(cache_.last_update_framebuffer_attachments_));
  cache_.last_update_framebuffer_ = &framebuffer_;
  using VulkanRenderTarget = VulkanRenderTargetCache::VulkanRenderTarget;
  for (uint32_t i = 0; i < 2; ++i) {
    auto& vulkan_rt = *static_cast<VulkanRenderTarget*>(image_[i]);
    VkPipelineStageFlags stage_mask;
    VkAccessFlags access_mask;
    VkImageLayout layout;
    VulkanRenderTarget::GetDrawUsage(i == 0, &stage_mask, &access_mask, &layout);
    cache_.command_processor_.PushImageMemoryBarrier(
        vulkan_rt.image(),
        ui::vulkan::util::InitializeSubresourceRange(
            i ? VK_IMAGE_ASPECT_COLOR_BIT
              : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)),
        vulkan_rt.current_stage_mask(), stage_mask, vulkan_rt.current_access_mask(), access_mask,
        vulkan_rt.current_layout(), layout);
    vulkan_rt.SetUsage(stage_mask, access_mask, layout);
  }
}

bool Fh1SceneSurface::UpdateRouted(bool is_rasterization_done,
                                   reg::RB_DEPTHCONTROL normalized_depth_control,
                                   uint32_t normalized_color_mask) {
  if (!EnsureImage()) {
    return false;
  }
  if (scope_render_pass_ == VK_NULL_HANDLE) {
    scope_render_pass_ = cache_.GetHostRenderTargetsRenderPass(render_pass_key_);
    if (scope_render_pass_ == VK_NULL_HANDLE) {
      return false;
    }
  }
  uint32_t used = 0;
  if (is_rasterization_done) {
    if (normalized_depth_control.z_enable || normalized_depth_control.stencil_enable) {
      used |= 1;
    }
    if (normalized_color_mask & 0xF) {
      used |= 2;
    }
    if (normalized_color_mask & ~uint32_t(0xF)) {
      // Render targets 1-3 are not routed (none in the one-pass scene).
      CountFault(sp::Fault::kExtraColorTargets);
    }
  }
  // The debug fill first: it enters the image's render pass with nothing marked used, and this
  // draw's binding (the used bits) must be the last.
  if (fill_pending_) {
    DebugFill();
  }
  Bind(used);
  return true;
}

bool Fh1SceneSurface::EnterImageRenderPass() {
  if (!EnsureImage()) {
    return false;
  }
  if (scope_render_pass_ == VK_NULL_HANDLE) {
    scope_render_pass_ = cache_.GetHostRenderTargetsRenderPass(render_pass_key_);
    if (scope_render_pass_ == VK_NULL_HANDLE) {
      return false;
    }
  }
  Bind(0);
  cache_.update_reuse_valid_ = false;
  cache_.command_processor_.SubmitBarriersAndEnterRenderTargetCacheRenderPass(scope_render_pass_,
                                                                             &framebuffer_);
  return true;
}

void Fh1SceneSurface::DebugFill() {
  fill_pending_ = false;
  if (!EnterImageRenderPass()) {
    return;
  }
  VkClearAttachment attachments[2] = {};
  attachments[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  attachments[0].colorAttachment = 0;
  attachments[0].clearValue.color.float32[0] = 1.0f;
  attachments[0].clearValue.color.float32[2] = 1.0f;
  attachments[0].clearValue.color.float32[3] = 1.0f;
  attachments[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  attachments[1].clearValue.depthStencil.depth = 1.0f;
  attachments[1].clearValue.depthStencil.stencil = 0xFF;
  VkClearRect rect{};
  rect.rect.extent = framebuffer_.host_extent;
  rect.layerCount = 1;
  cache_.command_processor_.deferred_command_buffer().CmdVkClearAttachments(2, attachments, 1,
                                                                            &rect);
}

void Fh1SceneSurface::NoteRoutedDrawPass(bool begins, bool query_open, uint32_t query_index) {
  if (begins) {
    const sp::PassCause cause =
        sp::GetPassCause(scope_first_pass_, query_was_open_, query_was_, query_open, query_index,
                         resolved_since_draw_);
    ++frame_.render_passes[size_t(cause)];
    scope_first_pass_ = false;
  }
  query_was_open_ = query_open;
  query_was_ = query_index;
  resolved_since_draw_ = false;
}

bool Fh1SceneSurface::TakesResolve(const draw_util::ResolveInfo& resolve_info) const {
  if (!scope_.active()) {
    return false;
  }
  sp::DrawFields f;
  FieldsFromRegisters(cache_.register_file(), f);
  return scope_.TakesResolve(f, resolve_info.IsCopyingDepth(),
                             resolve_info.rb_copy_control.copy_src_select);
}

bool Fh1SceneSurface::DumpBand(VulkanRenderTargetCache::RenderTarget* rt, uint32_t first_tile,
                               uint32_t rows_tiles) {
  using VulkanRenderTarget = VulkanRenderTargetCache::VulkanRenderTarget;
  auto& vulkan_rt = *static_cast<VulkanRenderTarget*>(rt);
  const VulkanRenderTargetCache::RenderTargetKey rt_key = vulkan_rt.key();
  VulkanCommandProcessor& command_processor = cache_.command_processor_;
  cache_.UseEdramBuffer(VulkanRenderTargetCache::EdramBufferUsage::kComputeWrite);
  command_processor.PushImageMemoryBarrier(
      vulkan_rt.image(),
      ui::vulkan::util::InitializeSubresourceRange(
          rt_key.is_depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                          : VK_IMAGE_ASPECT_COLOR_BIT),
      vulkan_rt.current_stage_mask(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
      vulkan_rt.current_access_mask(), VK_ACCESS_SHADER_READ_BIT, vulkan_rt.current_layout(),
      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  vulkan_rt.SetUsage(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  VulkanRenderTargetCache::DumpPipelineKey pipeline_key;
  pipeline_key.msaa_samples = rt_key.msaa_samples;
  pipeline_key.resource_format = rt_key.resource_format;
  pipeline_key.is_depth = rt_key.is_depth;
  const VkPipeline pipeline = cache_.GetDumpPipeline(pipeline_key);
  if (pipeline == VK_NULL_HANDLE) {
    return false;
  }
  DeferredCommandBuffer& command_buffer = command_processor.deferred_command_buffer();
  command_processor.BindExternalComputePipeline(pipeline);
  const VkPipelineLayout pipeline_layout =
      rt_key.is_depth ? cache_.dump_pipeline_layout_depth_ : cache_.dump_pipeline_layout_color_;
  command_buffer.CmdVkBindDescriptorSets(
      VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
      VulkanRenderTargetCache::kDumpDescriptorSetEdram, 1,
      &cache_.edram_storage_buffer_descriptor_set_, 0, nullptr);
  const VkDescriptorSet source_descriptor_set = vulkan_rt.GetDescriptorSetTransferSource();
  command_buffer.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout,
                                         VulkanRenderTargetCache::kDumpDescriptorSetSource, 1,
                                         &source_descriptor_set, 0, nullptr);
  VulkanRenderTargetCache::DumpPitches pitches;
  pitches.dest_pitch = rt_key.GetPitchTiles();
  pitches.source_pitch = rt_key.GetPitchTiles();
  command_buffer.CmdVkPushConstants(
      pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
      sizeof(uint32_t) * VulkanRenderTargetCache::kDumpPushConstantPitches, sizeof(pitches),
      &pitches);
  // The band's first tile in the image, not wrapped: the dump wraps only the EDRAM address, so
  // the image's rows past one EDRAM period are read from where they are.
  VulkanRenderTargetCache::DumpOffsets offsets;
  offsets.source_base_tiles = rt_key.base_tiles;
  offsets.dispatch_first_tile = first_tile;
  command_buffer.CmdVkPushConstants(
      pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
      sizeof(uint32_t) * VulkanRenderTargetCache::kDumpPushConstantOffsets, sizeof(offsets),
      &offsets);
  command_processor.SubmitBarriers(true);
  const uint32_t pitch_tiles = rt_key.GetPitchTiles();
  command_buffer.CmdVkDispatch(
      ((xenos::kEdramTileWidthSamples >> uint32_t(rt_key.Is64bpp())) * pitch_tiles +
       (VulkanRenderTargetCache::kDumpSamplesPerGroupX - 1)) /
          VulkanRenderTargetCache::kDumpSamplesPerGroupX,
      (xenos::kEdramTileHeightSamples * rows_tiles +
       (VulkanRenderTargetCache::kDumpSamplesPerGroupY - 1)) /
          VulkanRenderTargetCache::kDumpSamplesPerGroupY,
      1);
  cache_.MarkEdramBufferModified();
  return true;
}

bool Fh1SceneSurface::CopyBand(const draw_util::ResolveInfo& band,
                               VulkanSharedMemory& shared_memory) {
  draw_util::ResolveCopyShaderConstants constants;
  uint32_t group_count_x, group_count_y;
  const draw_util::ResolveCopyShaderIndex shader =
      band.GetCopyShader(1, 1, constants, group_count_x, group_count_y);
  if (shader == draw_util::ResolveCopyShaderIndex::kUnknown || !group_count_x ||
      !group_count_y) {
    return false;
  }
  if (!shared_memory.RequestRange(band.copy_dest_extent_start, band.copy_dest_extent_length)) {
    return false;
  }
  VulkanCommandProcessor& command_processor = cache_.command_processor_;
  const ui::vulkan::VulkanDevice* const vulkan_device = command_processor.GetVulkanDevice();
  const VkDescriptorSet descriptor_set_dest = command_processor.AllocateSingleTransientDescriptor(
      VulkanCommandProcessor::SingleTransientDescriptorLayout::kStorageBufferCompute);
  if (descriptor_set_dest == VK_NULL_HANDLE) {
    return false;
  }
  VkDescriptorBufferInfo buffer_info;
  buffer_info.buffer = shared_memory.buffer();
  buffer_info.offset = band.copy_dest_base;
  buffer_info.range =
      band.copy_dest_extent_start - band.copy_dest_base + band.copy_dest_extent_length;
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = descriptor_set_dest;
  write.dstBinding = 0;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &buffer_info;
  vulkan_device->functions().vkUpdateDescriptorSets(vulkan_device->device(), 1, &write, 0,
                                                    nullptr);
  shared_memory.Use(VulkanSharedMemory::Usage::kComputeWrite,
                    std::pair<uint32_t, uint32_t>(band.copy_dest_extent_start,
                                                  band.copy_dest_extent_length));
  cache_.UseEdramBuffer(VulkanRenderTargetCache::EdramBufferUsage::kComputeRead);
  command_processor.BindExternalComputePipeline(cache_.resolve_copy_pipelines_[size_t(shader)]);
  VkDescriptorSet descriptor_sets[VulkanRenderTargetCache::kResolveCopyDescriptorSetCount] = {};
  descriptor_sets[VulkanRenderTargetCache::kResolveCopyDescriptorSetEdram] =
      cache_.edram_storage_buffer_descriptor_set_;
  descriptor_sets[VulkanRenderTargetCache::kResolveCopyDescriptorSetDest] = descriptor_set_dest;
  DeferredCommandBuffer& command_buffer = command_processor.deferred_command_buffer();
  command_buffer.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE,
                                         cache_.resolve_copy_pipeline_layout_, 0,
                                         uint32_t(rex::countof(descriptor_sets)), descriptor_sets,
                                         0, nullptr);
  constants.dest_base -= uint32_t(buffer_info.offset);
  command_buffer.CmdVkPushConstants(cache_.resolve_copy_pipeline_layout_,
                                    VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
  command_processor.SubmitBarriers(true);
  command_buffer.CmdVkDispatch(group_count_x, group_count_y, 1);
  return true;
}

bool Fh1SceneSurface::HandOff(const draw_util::ResolveInfo* resolve_info) {
  using RenderTargetKey = VulkanRenderTargetCache::RenderTargetKey;
  RenderTargetKey color_key;
  color_key.base_tiles = sp::kColorBase;
  color_key.pitch_tiles_at_32bpp = sp::kWidth / xenos::kEdramTileWidthSamples;
  color_key.msaa_samples = xenos::MsaaSamples::k1X;
  color_key.is_depth = 0;
  color_key.resource_format = uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  RenderTargetKey depth_key = color_key;
  depth_key.base_tiles = sp::kDepthBase;
  depth_key.is_depth = 1;
  depth_key.resource_format = uint32_t(xenos::DepthRenderTargetFormat::kD24FS8);
  // 1280x720 at 1x: 16 tiles across, 45 rows.
  const uint32_t tiles = (sp::kWidth / xenos::kEdramTileWidthSamples) *
                         (sp::kHeight / xenos::kEdramTileHeightSamples);
  cache_.update_reuse_valid_ = false;
  // FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF: as if a 1x target could not be made.
  const bool fail = resolve_info && sp::FailsHandOff(fail_hand_off_every_, ++clearing_hand_offs_);
  if (fail || !cache_.TakeOwnershipWithoutTransfer(color_key, tiles, depth_key, tiles)) {
    CountFault(sp::Fault::kImage);
    return false;
  }
  ++frame_.hand_offs;
  if (!resolve_info) {
    return true;
  }
  // The stock clear of the 1x targets (what the stock one-pass frame's clearing resolve leaves).
  VulkanRenderTargetCache::Transfer::Rectangle clear_rectangle;
  VulkanRenderTargetCache::RenderTarget* clear_render_targets[2];
  if (cache_.PrepareHostRenderTargetsResolveClear(
          *resolve_info, clear_rectangle, clear_render_targets[0], cache_.clear_transfers_[0],
          clear_render_targets[1], cache_.clear_transfers_[1])) {
    uint64_t clear_values[2];
    clear_values[0] = poison_ ? kPoisonDepth : resolve_info->rb_depth_clear;
    clear_values[1] = poison_ ? kPoisonColor : resolve_info->rb_color_clear;
    Fh1GpuZoneScope gpu_zone(cache_.command_processor_.deferred_command_buffer(),
                             Fh1GpuProfile::kResolveClear);
    cache_.PerformTransfersAndResolveClears(2, clear_render_targets, cache_.clear_transfers_,
                                            clear_values, &clear_rectangle);
  }
  return true;
}

bool Fh1SceneSurface::Resolve(const draw_util::ResolveInfo& resolve_info,
                              VulkanSharedMemory& shared_memory,
                              VulkanTextureCache& texture_cache, uint32_t& written_address_out,
                              uint32_t& written_length_out) {
  ++frame_.resolves;
  const bool is_depth = resolve_info.IsCopyingDepth();
  VulkanRenderTargetCache::RenderTarget* rt = image_[is_depth ? 0 : 1];
  if (!rt) {
    CountFault(sp::Fault::kImage);
    return false;
  }
  const RegisterFile& regs = cache_.register_file();
  const draw_util::ResolveEdramInfo& source_info =
      is_depth ? resolve_info.depth_edram_info : resolve_info.color_edram_info;
  const bool at_origin =
      source_info.base_tiles ==
          (is_depth ? resolve_info.depth_original_base : resolve_info.color_original_base) &&
      !resolve_info.coordinate_info.edram_offset_x_div_8 &&
      !resolve_info.coordinate_info.edram_offset_y_div_8 &&
      !resolve_info.copy_dest_coordinate_info.offset_x_div_8 &&
      !resolve_info.copy_dest_coordinate_info.offset_y_div_8 &&
      !resolve_info.copy_dest_info.copy_dest_array;
  const uint32_t width = uint32_t(resolve_info.coordinate_info.width_div_8)
                         << xenos::kResolveAlignmentPixelsLog2;
  const uint32_t height =
      std::min(uint32_t(resolve_info.height_div_8) << xenos::kResolveAlignmentPixelsLog2,
               sp::kHeight);
  DeferredCommandBuffer& command_buffer = cache_.command_processor_.deferred_command_buffer();

  bool copied = true;
  if (!at_origin) {
    // Both of the scene's resolves are of the whole surface; another is not copied.
    CountFault(sp::Fault::kNotAtOrigin);
  } else if (resolve_info.copy_dest_extent_length) {
    const auto rb_copy_dest_info = regs.Get<reg::RB_COPY_DEST_INFO>();
    const uint32_t dest_pitch = regs.Get<reg::RB_COPY_DEST_PITCH>().copy_dest_pitch;
    const xenos::TextureFormat dest_format =
        is_depth ? DepthRenderTargetToTextureFormat(regs.Get<reg::RB_DEPTH_INFO>().depth_format)
                 : xenos::TextureFormat(rb_copy_dest_info.copy_dest_format);
    const uint32_t bpp_log2 = rex::log2_floor(FormatInfo::Get(dest_format)->bits_per_pixel >> 3);
    const uint32_t y_granularity_log2 =
        xenos::GetTextureTiledYBaseGranularityLog2(false, bpp_log2);
    const uint32_t texture_base = resolve_info.copy_dest_base;
    // The stock path's zone of the dumps (TryResolveCopyDirectly ends in DumpRenderTargets).
    const Fh1GpuProfile::Zone dump_zone = REXCVAR_GET(direct_host_resolve) &&
                                            cache_.direct_resolve_pipeline_layout_color_ &&
                                            cache_.direct_resolve_pipeline_layout_depth_
                                        ? Fh1GpuProfile::kResolveDirect
                                        : Fh1GpuProfile::kResolveDump;
    sp::Band bands[3];
    const uint32_t band_count = sp::GetBands(samples_, height, bands);
    for (uint32_t i = 0; i < band_count; ++i) {
      const sp::Band& b = bands[i];
      const sp::BandDest dest = sp::GetBandDest(
          b, texture_base, width, y_granularity_log2,
          [&](uint32_t x, uint32_t y) {
            return texture_util::GetTiledOffset2D(int32_t(x), int32_t(y), dest_pitch, bpp_log2);
          },
          [&](uint32_t x, uint32_t y) {
            return texture_util::GetTiledAddressLowerBound2D(x, y, dest_pitch, bpp_log2);
          },
          [&](uint32_t x, uint32_t y) {
            return texture_util::GetTiledAddressUpperBound2D(x, y, dest_pitch, bpp_log2);
          });
      const sp::BandEdram edram = sp::GetBandEdram(samples_, b, is_depth);
      draw_util::ResolveInfo band = resolve_info;
      band.height_div_8 = dest.height_div_8;
      band.copy_dest_base = dest.copy_dest_base;
      band.copy_dest_coordinate_info.offset_x_div_8 = 0;
      band.copy_dest_coordinate_info.offset_y_div_8 = dest.offset_y_div_8;
      band.copy_dest_extent_start = dest.extent_start;
      band.copy_dest_extent_length = dest.extent_length;
      band.copy_dest_coordinate_info.copy_sample_select =
          xenos::CopySampleSelect(edram.sample_select);
      draw_util::ResolveEdramInfo edram_info = source_info;
      edram_info.msaa_samples = xenos::MsaaSamples(edram.msaa);
      edram_info.pitch_tiles = edram.pitch_tiles;
      edram_info.base_tiles = edram.base_tiles;
      if (is_depth) {
        band.depth_edram_info = edram_info;
      } else {
        band.color_edram_info = edram_info;
      }
      {
        Fh1GpuZoneScope gpu_zone(command_buffer, dump_zone);
        if (!DumpBand(rt, b.first_tile, b.rows_tiles)) {
          copied = false;
          break;
        }
      }
      if (!CopyBand(band, shared_memory)) {
        copied = false;
        break;
      }
      ++frame_.bands;
    }
    if (copied) {
      texture_cache.MarkRangeAsResolved(resolve_info.copy_dest_extent_start,
                                        resolve_info.copy_dest_extent_length);
      written_address_out = resolve_info.copy_dest_extent_start;
      written_length_out = resolve_info.copy_dest_extent_length;
    } else {
      REXGPU_ERROR("TEST ONLY scene surface: a band of the scene's resolve could not be copied");
    }
  }

  // No clear of the image: the next scene's clear view writes every pixel, depth and stencil
  // bit. The clearing colour resolve ends the scene: the hand-off and the stock clear of the 1x
  // EDRAM, then the scope is Resolved. If the hand-off fails the resolve fails and the scope stays
  // active (fh1_scene_pass.h EndAtClearingColorResolve).
  if (!is_depth && resolve_info.IsClearingColor() &&
      !sp::EndAtClearingColorResolve(scope_, [&] { return HandOff(&resolve_info); })) {
    return false;  // counted (ss_f_image) and logged by HandOff
  }
  return copied;
}

void Fh1SceneSurface::BeginWalk(bool resumed) {
  predicting_ = true;
  walk_routed_ = false;
  walk_scope_ = resumed && walk_resume_valid_ ? walk_resume_scope_ : scope_;
}

void Fh1SceneSurface::EndWalk(bool resumable) {
  walk_resume_scope_ = walk_scope_;
  walk_resume_valid_ = resumable;
  predicting_ = false;
  walk_routed_ = false;
}

void Fh1SceneSurface::WalkDraw(const RegisterFile& regs) {
  walk_routed_ = false;
  if (refused_) {
    return;
  }
  sp::DrawFields f;
  FieldsFromRegisters(regs, f);
  if (regs.Get<reg::RB_MODECONTROL>().edram_mode == xenos::EdramMode::kCopy) {
    const auto copy_control = regs.Get<reg::RB_COPY_CONTROL>();
    const bool is_depth = copy_control.copy_src_select >= xenos::kMaxColorRenderTargets;
    if (!is_depth && copy_control.color_clear_enable &&
        walk_scope_.TakesResolve(f, false, copy_control.copy_src_select)) {
      walk_scope_.OnClearingColorResolve();
    }
    return;
  }
  walk_routed_ = walk_scope_.OnDraw(f).routed;
}

void Fh1SceneSurface::WalkSwap() {
  walk_scope_.OnSwap();
  walk_routed_ = false;
}

bool Fh1SceneSurface::PredictRenderPassKey(RenderPassKey& key_out) const {
  if (!predicting_ || !walk_routed_) {
    return false;
  }
  key_out = render_pass_key_;
  return true;
}

void Fh1SceneSurface::Swap(uint64_t frame, bool refuse_next) {
  ++frame_.frames;
  if (scope_.OnSwap()) {
    // No clearing colour resolve: the ranges still get their owners (not cleared).
    CountFault(sp::Fault::kAtSwap);
    HandOff(nullptr);
  }
  routed_ = false;
  clear_view_ = false;
  perturb_now_ = sp::Perturb::kNone;
  scope_render_pass_ = VK_NULL_HANDLE;
  if (swapped_ ? refuse_next != refused_ : refuse_next) {
    REXGPU_WARN("TEST ONLY scene surface: {} (the scene/HUD split or VR stereo)",
                refuse_next ? "refused from the next frame on" : "allowed again");
  }
  swapped_ = true;
  refused_ = refuse_next;
  total_.Add(frame_);
  last_frame_ = frame_;
  frame_ = sp::Counters();
  LogWarning(frame, false);
}

void Fh1SceneSurface::LogWarning(uint64_t frame, bool force) {
  const uint64_t now = NowMs();
  if (!force && now - last_warning_ms_ < 10000) {
    return;
  }
  last_warning_ms_ = now;
  const sp::Counters& t = total_;
  using sp::Fault;
  using sp::FreeCause;
  using sp::PassCause;
  REXGPU_WARN(
      "TEST ONLY scene surface ON ({}x): frame {}: frames {}, scopes {}, routed draws {} "
      "(clear view {}, no target {}), render passes in scopes {} (first {}, query begin {}, "
      "query end {}, resolve {}, other {}), resolves {} (bands {}), hand-offs {}; faults: not "
      "routed in a scope {}, extra colour targets {}, not at the origin {}, signature draws in "
      "Resolved {}, at the swap {}, image or 1x target not made {}; image frees: trim {}, cache "
      "clear {}, shutdown {}; perturbed draws {}",
      samples_, frame, t.frames, t.scopes, t.routed_draws, t.clear_view_draws, t.no_target_draws,
      t.render_passes_total(), t.render_passes[size_t(PassCause::kFirst)],
      t.render_passes[size_t(PassCause::kQueryBegin)],
      t.render_passes[size_t(PassCause::kQueryEnd)], t.render_passes[size_t(PassCause::kResolve)],
      t.render_passes[size_t(PassCause::kOther)], t.resolves, t.bands, t.hand_offs,
      t.faults[size_t(Fault::kNotRouted)], t.faults[size_t(Fault::kExtraColorTargets)],
      t.faults[size_t(Fault::kNotAtOrigin)], t.faults[size_t(Fault::kResolvedSignatureDraw)],
      t.faults[size_t(Fault::kAtSwap)], t.faults[size_t(Fault::kImage)],
      t.frees[size_t(FreeCause::kTrim)], t.frees[size_t(FreeCause::kClearCache)],
      t.frees[size_t(FreeCause::kShutdown)], t.perturbed);
}

const char* Fh1SceneSurface::CsvHeader() {
  return ",ss_scopes,ss_routed_draws,ss_clear_view_draws,ss_no_target_draws,ss_rp_first,"
         "ss_rp_query_begin,ss_rp_query_end,ss_rp_resolve,ss_rp_other,ss_resolves,ss_bands,"
         "ss_hand_offs,ss_f_not_routed,ss_f_extra_rt,ss_f_not_at_origin,ss_f_resolved_draw,"
         "ss_f_at_swap,ss_f_image,ss_free_trim,ss_free_clear_cache,ss_free_shutdown,ss_perturbed,"
         "ss_image_mb";
}

void Fh1SceneSurface::AppendCsvRow(std::string& row) const {
  const sp::Counters& c = last_frame_;
  char text[512];
  using VulkanRenderTarget = VulkanRenderTargetCache::VulkanRenderTarget;
  const uint64_t image_bytes =
      (image_[0] ? static_cast<const VulkanRenderTarget*>(image_[0])->memory_size_ : 0) +
      (image_[1] ? static_cast<const VulkanRenderTarget*>(image_[1])->memory_size_ : 0);
  std::snprintf(
      text, sizeof(text),
      ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
      ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
      ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
      ",%" PRIu64 ",%.1f",
      c.scopes, c.routed_draws, c.clear_view_draws, c.no_target_draws,
      c.render_passes[size_t(sp::PassCause::kFirst)],
      c.render_passes[size_t(sp::PassCause::kQueryBegin)],
      c.render_passes[size_t(sp::PassCause::kQueryEnd)],
      c.render_passes[size_t(sp::PassCause::kResolve)],
      c.render_passes[size_t(sp::PassCause::kOther)], c.resolves, c.bands, c.hand_offs,
      c.faults[size_t(sp::Fault::kNotRouted)], c.faults[size_t(sp::Fault::kExtraColorTargets)],
      c.faults[size_t(sp::Fault::kNotAtOrigin)],
      c.faults[size_t(sp::Fault::kResolvedSignatureDraw)], c.faults[size_t(sp::Fault::kAtSwap)],
      c.faults[size_t(sp::Fault::kImage)], c.frees[size_t(sp::FreeCause::kTrim)],
      c.frees[size_t(sp::FreeCause::kClearCache)], c.frees[size_t(sp::FreeCause::kShutdown)],
      c.perturbed, double(image_bytes) / 1048576.0);
  row += text;
}

}  // namespace rex::graphics::vulkan
