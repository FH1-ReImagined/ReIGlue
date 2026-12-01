#pragma once
// FH1 native renderer R1 (patch 0690): the world scene drawn once into one detached host image
// with N samples (rex/graphics/fh1_scene_pass.h has the rules and the reasons).
//
// Test only: FORZA_TEST_SCENE_SURFACE=2|4 with the game's one-pass scene (scene_msaa=off). The
// render target cache makes this object only when the variable is set; with it unset nothing
// here exists and every branch to it is one pointer test.
//
// The image: a colour (R16G16B16A16_SFLOAT for 7e3) and a depth (D32_SFLOAT_S8_UINT for D24FS8)
// render target, 1280x720 with N samples, made by the cache's CreateRenderTarget, never in its
// ownership map; its own framebuffer. At 4x its render pass key is the tiles' own, so the tiled
// frame's render pass and pipelines are the same objects. Made at the first scope, freed by the
// render target trim, the cache clear and shutdown (before the cache frees its own), made again by
// the next scope.
//
// A scope's draws to the scene's surface (and its no-target draws) bind the image; its two
// resolves are made from it in bands through the stock dump and copy pipelines (each band a tile's
// resolve, with the tiles' sample selects), without clearing the image (the next scene's clear
// view writes every pixel and every depth and stencil bit). At the clearing colour resolve the
// scene's 1x EDRAM ranges get their owners without a transfer and are cleared by the stock code:
// the EDRAM as the stock one-pass frame leaves it.
//
// Other test switches: FORZA_TEST_SCENE_SURFACE_DEBUG=1 fills the image with magenta and a far
// depth before each scene (what the clear view leaves uncovered shows);
// FORZA_TEST_SCENE_EDRAM_POISON=1 clears the handed-off EDRAM with a loud colour and depth instead
// of the resolve's values (what moves reads it before writing it);
// FH1_NATIVE_PASS_PERTURB=drop|shift|zbias[:N] (fh1_scene_pass.h);
// FORZA_TEST_SCENE_SURFACE_FAIL_HAND_OFF=<n> fails every n-th hand-off at a clearing colour
// resolve as a 1x target that could not be made would (the failure path's test).
// Occlusion queries are not touched: a query over routed draws counts the image's samples.
#include <cstdint>
#include <memory>
#include <string>

#include <rex/graphics/fh1_scene_pass.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/util/draw.h>
#include <rex/graphics/vulkan/render_target_cache.h>
#include <rex/graphics/xenos.h>

namespace rex::graphics::vulkan {

class VulkanSharedMemory;
class VulkanTextureCache;

class Fh1SceneSurface {
 public:
  using RenderPassKey = VulkanRenderTargetCache::RenderPassKey;
  using Framebuffer = VulkanRenderTargetCache::Framebuffer;

  // nullptr unless FORZA_TEST_SCENE_SURFACE is 2 or 4 and the cache can take it (host render
  // targets, render scale 1).
  static std::unique_ptr<Fh1SceneSurface> CreateFromEnvironment(VulkanRenderTargetCache& cache);
  Fh1SceneSurface(VulkanRenderTargetCache& cache, uint32_t samples);
  ~Fh1SceneSurface();
  Fh1SceneSurface(const Fh1SceneSurface&) = delete;
  Fh1SceneSurface& operator=(const Fh1SceneSurface&) = delete;

  uint32_t samples() const { return samples_; }

  // Every draw (not a resolve), before anything reads its sample count. Returns false when the
  // draw is to be dropped (FH1_NATIVE_PASS_PERTURB=drop).
  bool BeginDraw();
  bool routed() const { return routed_; }
  // The half-pitch 4x clear view, drawn on the 1x image at twice its coordinates.
  bool clear_view() const { return routed_ && clear_view_; }
  fh1_scene_pass::Perturb perturbation() const { return perturb_now_; }
  // The host's sample count for the draw being recorded (or, in a lookahead walk, the walked one).
  xenos::MsaaSamples HostSamples(xenos::MsaaSamples guest) const {
    return (predicting_ ? walk_routed_ : routed_) ? msaa_ : guest;
  }

  // Update for a routed draw: binds the image as the accumulated targets, its render pass key and
  // framebuffer, and the layouts for drawing.
  bool UpdateRouted(bool is_rasterization_done, reg::RB_DEPTHCONTROL normalized_depth_control,
                    uint32_t normalized_color_mask);
  // Whether this draw's routing differs from the last Update's: the routing is an input of
  // Update the registers do not show, and leaving it the accumulated bindings point at the image.
  bool RoutingChanges() const { return routed_ != last_update_routed_; }
  void NoteRoutingUpdated() { last_update_routed_ = routed_; }
  // Whether the cache's accumulated bindings are the image's (the last Update was routed).
  bool image_bound() const { return last_update_routed_; }

  // A routed draw about to enter its render pass: `begins` when it begins one; the active
  // occlusion query (for the cause).
  void NoteRoutedDrawPass(bool begins, bool query_open, uint32_t query_index);

  // Resolves. TakesResolve: from the current registers, whether the resolve is the scene's.
  bool TakesResolve(const draw_util::ResolveInfo& resolve_info) const;
  bool Resolve(const draw_util::ResolveInfo& resolve_info, VulkanSharedMemory& shared_memory,
               VulkanTextureCache& texture_cache, uint32_t& written_address_out,
               uint32_t& written_length_out);
  // Any resolve (a render pass break's cause).
  void NoteResolve() { resolved_since_draw_ = true; }

  // The pipeline lookahead (fh1_pipeline_lookahead.cpp): the scope as the walked draws would
  // move it, from the live one (or, for a walk resumed where the last one ended, that one's).
  void BeginWalk(bool resumed);
  void EndWalk(bool resumable);
  void WalkDraw(const RegisterFile& regs);
  void WalkSwap();
  bool PredictRenderPassKey(RenderPassKey& key_out) const;

  // Frees the image and its framebuffer (the cache frees its render passes and framebuffers).
  void Release(fh1_scene_pass::FreeCause cause);

  // The frame's end; `refuse_next` (the scene/HUD split, VR stereo) keeps the next frame stock.
  void Swap(uint64_t frame, bool refuse_next);

  // The frame cost CSV's columns (fh1_frame_cost_csv): the header's tail and this frame's values.
  static const char* CsvHeader();
  void AppendCsvRow(std::string& row) const;

 private:
  void FieldsFromRegisters(const RegisterFile& regs, fh1_scene_pass::DrawFields& f) const;
  bool EnsureImage();
  void DestroyImage();
  void Bind(uint32_t used_bits);
  bool EnterImageRenderPass();
  void DebugFill();
  bool DumpBand(VulkanRenderTargetCache::RenderTarget* rt, uint32_t first_tile,
                uint32_t rows_tiles);
  bool CopyBand(const draw_util::ResolveInfo& band, VulkanSharedMemory& shared_memory);
  bool HandOff(const draw_util::ResolveInfo* resolve_info);
  void CountFault(fh1_scene_pass::Fault fault);
  void LogWarning(uint64_t frame, bool force);

  VulkanRenderTargetCache& cache_;
  const uint32_t samples_;
  const xenos::MsaaSamples msaa_;
  bool debug_fill_ = false;
  bool poison_ = false;
  uint32_t fail_hand_off_every_ = 0;
  uint64_t clearing_hand_offs_ = 0;
  fh1_scene_pass::PerturbSpec perturb_;

  fh1_scene_pass::Scope scope_;
  // Stock until the first swap says whether VR stereo or the split refuse the frames after it.
  bool refused_ = true;
  bool swapped_ = false;
  bool routed_ = false;
  bool clear_view_ = false;
  bool last_update_routed_ = false;
  fh1_scene_pass::Perturb perturb_now_ = fh1_scene_pass::Perturb::kNone;
  uint32_t scope_routed_draws_ = 0;
  bool scope_first_pass_ = true;
  bool fill_pending_ = false;
  bool resolved_since_draw_ = false;
  bool query_was_open_ = false;
  uint32_t query_was_ = 0;

  // The image (depth, colour) and its framebuffer; the render pass of the open scope (looked up
  // at its first routed draw, forgotten at its end).
  VulkanRenderTargetCache::RenderTarget* image_[2] = {};
  Framebuffer framebuffer_;
  VkRenderPass scope_render_pass_ = VK_NULL_HANDLE;
  RenderPassKey render_pass_key_;

  // Lookahead.
  bool predicting_ = false;
  bool walk_routed_ = false;
  fh1_scene_pass::Scope walk_scope_;
  fh1_scene_pass::Scope walk_resume_scope_;
  bool walk_resume_valid_ = false;

  fh1_scene_pass::Counters total_;
  fh1_scene_pass::Counters frame_;
  fh1_scene_pass::Counters last_frame_;
  uint64_t last_warning_ms_ = 0;
  uint32_t fault_logs_ = 0;
};

}  // namespace rex::graphics::vulkan
