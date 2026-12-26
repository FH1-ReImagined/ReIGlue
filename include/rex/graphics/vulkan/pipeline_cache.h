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
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <set>
#include <rex/graphics/vulkan/driver_cache_file.h>
#include <rex/graphics/vulkan/pipeline_retirement_queue.h>
#include <rex/graphics/vulkan/shader_pack_file.h>
#include <rex/graphics/vulkan/specialized_pipeline_set.h>
#include <rex/graphics/pipeline_store_file.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <rex/graphics/pipeline/shader/spirv_translator.h>
#include <rex/hash.h>
#include <rex/platform.h>
#include <rex/thread.h>
#include <rex/graphics/primitive_processor.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/vulkan/render_target_cache.h>
#include <rex/graphics/vulkan/shader.h>
#include <rex/graphics/xenos.h>
#include <rex/ui/vulkan/api.h>
#include <rex/version.h>

namespace rex::graphics::vulkan {

class VulkanCommandProcessor;

// TODO(Triang3l): Create a common base for both the Vulkan and the Direct3D
// implementations.
class VulkanPipelineCache {
 public:
  static constexpr size_t kLayoutUIDEmpty = 0;

  class PipelineLayoutProvider {
   public:
    virtual ~PipelineLayoutProvider() {}
    virtual VkPipelineLayout GetPipelineLayout() const = 0;

   protected:
    PipelineLayoutProvider() = default;
  };

  VulkanPipelineCache(VulkanCommandProcessor& command_processor, const RegisterFile& register_file,
                      VulkanRenderTargetCache& render_target_cache,
                      VkShaderStageFlags guest_shader_vertex_stages);
  ~VulkanPipelineCache();

  bool Initialize();
  void Shutdown();
  void InitializeShaderStorage(const std::filesystem::path& cache_root, uint32_t title_id,
                               bool blocking);
  // The shader prebuild (pipeline_prebuild_file.h): the list in <cache_root>/shaders/prebuild/
  // and the render partition (kPartitionMain, kPartitionUi, kPartitionScene) this cache serves.
  // Read by the next InitializeShaderStorage.
  void SetShaderPrebuildSource(const std::filesystem::path& cache_root, uint32_t partition) {
    shader_prebuild_root_ = cache_root;
    shader_prebuild_partition_ = partition;
  }
  void ShutdownShaderStorage();
  // FH1 (#167): waits for the pipelines being built for at most wait_ms (0: not at all; -1: until
  // all are, building the queued ones on the command processor); returns the time waited, in ms.
  double EndSubmission(int32_t wait_ms = -1);

  VulkanShader* LoadShader(xenos::ShaderType shader_type, const uint32_t* host_address,
                           uint32_t dword_count);
  // Own a separate translation for this render scale, preserving native-endian ucode.
  VulkanShader* LoadShaderForDraw(const Shader& shader);
  // FH1 (#378): a shader the pipeline lookahead found queued (guest-endian words), without the
  // command processor's memo of loads by address.
  VulkanShader* LoadShaderAhead(xenos::ShaderType shader_type, const uint32_t* words,
                                uint32_t dword_count) {
    return LoadShader(shader_type, words, dword_count,
                      XXH3_64bits(words, dword_count * sizeof(uint32_t)));
  }
  // Analyze shader microcode on the translator thread.
  void AnalyzeShaderUcode(Shader& shader) { shader.AnalyzeUcode(ucode_disasm_buffer_); }

  // Retrieves the shader modification for the current state. The shader must
  // have microcode analyzed.
  SpirvShaderTranslator::Modification GetCurrentVertexShaderModification(
      const Shader& shader, Shader::HostVertexShaderType host_vertex_shader_type,
      uint32_t interpolator_mask, bool ps_param_gen_used) const;
  SpirvShaderTranslator::Modification GetCurrentPixelShaderModification(
      const Shader& shader, uint32_t interpolator_mask, uint32_t param_gen_pos,
      reg::RB_DEPTHCONTROL normalized_depth_control) const;
  // FH1 (#164): sets fh1_dirt_seam in both modifications when the pixel shader samples a car's
  // dirt map (SpirvShaderTranslator::Fh1DirtSeamInterpolator) with an ordinary vertex shader and
  // that interpolator; the pixel shader must have its microcode analyzed.
  static void ApplyFh1DirtSeamModification(const Shader* pixel_shader,
                                           SpirvShaderTranslator::Modification& vertex_modification,
                                           SpirvShaderTranslator::Modification& pixel_modification);

  bool EnsureShadersTranslated(VulkanShader::VulkanTranslation* vertex_shader,
                               VulkanShader::VulkanTranslation* pixel_shader);
  // TODO(Triang3l): Return a deferred creation handle.
  // ReIGlue 1270: with spirv_specialize_texture_signs, the pipeline with the bound textures'
  // signs specialized once it is built (UseSpecializedPipeline); else ConfigureGenericPipeline's.
  bool ConfigurePipeline(
      VulkanShader::VulkanTranslation* vertex_shader, VulkanShader::VulkanTranslation* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask,
      VulkanRenderTargetCache::RenderPassKey render_pass_key, VkPipeline& pipeline_out,
      const PipelineLayoutProvider*& pipeline_layout_out, void** pipeline_handle_out = nullptr);
  bool IsCreatingPipelines() const;
  // FH1 (#378): for a draw queued behind the current one (fh1_pipeline_lookahead.cpp), on the
  // command processor thread with the registers as they will be at that draw: translates its
  // shaders and, if its pipeline does not exist yet, hands it to the creation threads, without a
  // placeholder. A draw that meets it before it is built is skipped as with a placeholder, or
  // waits for it when pipelines are created synchronously.
  enum class AheadResult { kKnown, kQueued, kFailed };
  bool CanQueuePipelinesAhead() const { return !creation_threads_.empty(); }
  AheadResult QueuePipelineAhead(
      VulkanShader::VulkanTranslation* vertex_shader, VulkanShader::VulkanTranslation* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask,
      VulkanRenderTargetCache::RenderPassKey render_pass_key);
  void GetPipelineAndLayoutByHandle(void* handle, VkPipeline& pipeline_out,
                                    const PipelineLayoutProvider*& pipeline_layout_out,
                                    bool* is_placeholder_out = nullptr) const;

 private:
  REXPACKEDSTRUCT(ShaderStoredHeader, {
    uint64_t ucode_data_hash;

    uint32_t ucode_dword_count : 31;
    xenos::ShaderType type : 1;

    static constexpr uint32_t kVersion = 0x20201219;
  });

  enum class PipelineGeometryShader : uint32_t {
    kNone,
    kPointList,
    kRectangleList,
    kQuadList,
  };

  enum class PipelinePrimitiveTopology : uint32_t {
    kPointList,
    kLineList,
    kLineStrip,
    kTriangleList,
    kTriangleStrip,
    kTriangleFan,
    kLineListWithAdjacency,
    kPatchList,
  };

  enum class PipelinePolygonMode : uint32_t {
    kFill,
    kLine,
    kPoint,
  };

  enum class PipelineBlendFactor : uint32_t {
    kZero,
    kOne,
    kSrcColor,
    kOneMinusSrcColor,
    kDstColor,
    kOneMinusDstColor,
    kSrcAlpha,
    kOneMinusSrcAlpha,
    kDstAlpha,
    kOneMinusDstAlpha,
    kConstantColor,
    kOneMinusConstantColor,
    kConstantAlpha,
    kOneMinusConstantAlpha,
    kSrcAlphaSaturate,
  };

  // Update PipelineDescription::kVersion if anything is changed!
  REXPACKEDSTRUCT(PipelineRenderTarget, {
    PipelineBlendFactor src_color_blend_factor : 4;  // 4
    PipelineBlendFactor dst_color_blend_factor : 4;  // 8
    xenos::BlendOp color_blend_op : 3;               // 11
    PipelineBlendFactor src_alpha_blend_factor : 4;  // 15
    PipelineBlendFactor dst_alpha_blend_factor : 4;  // 19
    xenos::BlendOp alpha_blend_op : 3;               // 22
    uint32_t color_write_mask : 4;                   // 26
  });

  REXPACKEDSTRUCT(PipelineDescription, {
    uint64_t vertex_shader_hash;
    uint64_t vertex_shader_modification;
    // 0 if no pixel shader.
    uint64_t pixel_shader_hash;
    uint64_t pixel_shader_modification;
    VulkanRenderTargetCache::RenderPassKey render_pass_key;

    // Shader stages.
    PipelineGeometryShader geometry_shader : 2;  // 2
    // Input assembly.
    PipelinePrimitiveTopology primitive_topology : 3;  // 5
    uint32_t primitive_restart : 1;                    // 6
    xenos::TessellationMode tessellation_mode : 2;     // 8
    // Rasterization.
    uint32_t depth_clamp_enable : 1;       // 9
    PipelinePolygonMode polygon_mode : 2;  // 11
    uint32_t cull_front : 1;               // 12
    uint32_t cull_back : 1;                // 13
    uint32_t front_face_clockwise : 1;     // 14
    uint32_t rasterizer_discard : 1;       // 15
    // Depth / stencil.
    uint32_t depth_write_enable : 1;                      // 16
    xenos::CompareFunction depth_compare_op : 3;          // 19
    uint32_t stencil_test_enable : 1;                     // 20
    xenos::StencilOp stencil_front_fail_op : 3;           // 23
    xenos::StencilOp stencil_front_pass_op : 3;           // 26
    xenos::StencilOp stencil_front_depth_fail_op : 3;     // 29
    xenos::CompareFunction stencil_front_compare_op : 3;  // 32
    xenos::StencilOp stencil_back_fail_op : 3;            // 35

    xenos::StencilOp stencil_back_pass_op : 3;           // 3
    xenos::StencilOp stencil_back_depth_fail_op : 3;     // 6
    xenos::CompareFunction stencil_back_compare_op : 3;  // 9
    uint32_t sample_rate_shading : 1;                    // 10

    // Filled only for the attachments present in the render pass object.
    PipelineRenderTarget render_targets[xenos::kMaxColorRenderTargets];

    // Including all the padding, for a stable hash.
    static constexpr uint32_t kVersion = 0x20260228;
    PipelineDescription() {
      Reset();
    }
    PipelineDescription(const PipelineDescription& description) {
      std::memcpy(this, &description, sizeof(*this));
    }
    PipelineDescription& operator=(const PipelineDescription& description) {
      std::memcpy(this, &description, sizeof(*this));
      return *this;
    }
    bool operator==(const PipelineDescription& description) const {
      return std::memcmp(this, &description, sizeof(*this)) == 0;
    }
    void Reset() {
      std::memset(this, 0, sizeof(*this));
    }
    uint64_t GetHash() const {
      return XXH3_64bits(this, sizeof(*this));
    }
    struct Hasher {
      size_t operator()(const PipelineDescription& description) const {
        return size_t(description.GetHash());
      }
    };
  });
  REXPACKEDSTRUCT(PipelineStoredDescription, {
    uint64_t description_hash;
    PipelineDescription description;
  });

 public:
  // FH1 (patch 0580): the stores' layouts, for the offline tools that read them (rexglue-shaders).
  // <title>.xsh: 'XESH', kShaderStoreVersion (big-endian), then per shader a
  // kShaderStoreRecordHeaderSize header (XXH3 of the microcode, dword count : 31, type : 1) and
  // the microcode. <title>.<fbo|fsi>.vk.xpso: pipeline_store_file with kPipelineStoreVersions and
  // kPipelineStoreRecordSize records; a record holds the vertex shader hash and modification and
  // the pixel shader hash and modification at kPipelineStoreShadersOffset.
  static constexpr uint32_t kShaderStoreVersion = ShaderStoredHeader::kVersion;
  static constexpr size_t kShaderStoreRecordHeaderSize = sizeof(ShaderStoredHeader);
  static constexpr pipeline_store_file::Versions kPipelineStoreVersions{
      PipelineDescription::kVersion, SpirvShaderTranslator::Modification::kVersion};
  static constexpr size_t kPipelineStoreRecordSize = sizeof(PipelineStoredDescription);
  static constexpr size_t kPipelineStoreShadersOffset = sizeof(uint64_t);
  // FH1 (patch 0600): the shader pack (shader_pack_file.h). Its identity's build: the SDK
  // version and the identity of the GPU plugin's file (shader_pack_file::FileId), which the
  // translator is compiled into, so a pack is only taken by the plugin binary that wrote it.
  // Its bindings: a byte per texture binding, 16 bits per sampler.
  static std::string ShaderPackBuild(std::string_view plugin_id) {
    return std::string(REXGLUE_VERSION_STRING) + "+" + std::string(plugin_id);
  }
  static uint8_t EncodeShaderPackTextureBinding(const SpirvShader::TextureBinding& b) {
    return uint8_t(b.fetch_constant | uint32_t(b.dimension) << 5 | uint32_t(b.is_signed) << 7);
  }
  static uint16_t EncodeShaderPackSamplerBinding(const SpirvShader::SamplerBinding& b) {
    return uint16_t(b.fetch_constant | uint32_t(b.mag_filter) << 5 | uint32_t(b.min_filter) << 7 |
                    uint32_t(b.mip_filter) << 9 | uint32_t(b.aniso_filter) << 11);
  }

  // ReIGlue 1270: whether draws with this pixel shader modification look for a specialized
  // pipeline (spirv_specialize_texture_signs on). With the switch off the bit is never set, so
  // ConfigurePipeline does what it did before and the specialized pipelines stay empty.
  static bool SpecializesTextureSigns(uint64_t pixel_shader_modification) {
    return SpirvShaderTranslator::Modification(pixel_shader_modification)
        .pixel.texture_signs_specialized;
  }

  // ReIGlue 1270 (spirv_specialize_texture_signs): the specialization constants' values for the
  // textures in `used_texture_mask`, `signs_of(fetch constant)` (the swizzled signs byte) each,
  // packed as the system constant packs them (word = fetch constant / 4, byte = fetch constant
  // % 4); the bytes of other fetch constants 0.
  using TextureSignsWords = std::array<uint32_t, SpirvShaderTranslator::kTextureSignsWordCount>;
  template <typename SignsOf>
  static TextureSignsWords PackTextureSigns(uint32_t used_texture_mask, SignsOf&& signs_of) {
    TextureSignsWords words{};
    for (uint32_t index = 0; index < 32; ++index) {
      if (used_texture_mask & (UINT32_C(1) << index)) {
        words[index >> 2] |= uint32_t(uint8_t(signs_of(index))) << (8 * (index & 3));
      }
    }
    return words;
  }

  // ReIGlue 1270: stored pipeline descriptions (a description_hash and a description each)
  // written by a start with other switches for weak GPUs take this start's switch bits (from
  // `default_pixel_modification`, the draws' pixel shader modifications have them), with their
  // hash updated, so the warm-up builds the pipelines play uses; a description then there twice
  // (a store made with the switches both ways) is kept once, the first. With the same switches
  // (all off: every store made before them) nothing changes. Returns how many took other bits.
  template <typename StoredDescription>
  static size_t TakeStartSwitchBits(std::vector<StoredDescription>& stored_descriptions,
                                    uint64_t default_pixel_modification) {
    size_t switched = 0;
    for (StoredDescription& stored : stored_descriptions) {
      if (!stored.description.pixel_shader_hash) {
        continue;
      }
      const uint64_t modification = SpirvShaderTranslator::WithDefaultSwitchBits(
          stored.description.pixel_shader_modification, default_pixel_modification);
      if (modification != stored.description.pixel_shader_modification) {
        stored.description.pixel_shader_modification = modification;
        stored.description_hash = stored.description.GetHash();
        ++switched;
      }
    }
    if (switched) {
      using Description = decltype(StoredDescription::description);
      std::unordered_set<Description, typename Description::Hasher> seen;
      seen.reserve(stored_descriptions.size());
      std::erase_if(stored_descriptions, [&seen](const StoredDescription& stored) {
        return !seen.insert(stored.description).second;
      });
    }
    return switched;
  }

 private:

  // Adds the shader prebuild's pipelines for this device and partition to `descriptions`, and
  // their shader modifications to `translations_needed`.
  void ImportShaderPrebuild(uint32_t title_id, uint32_t api,
                            pipeline_store_file::Versions versions,
                            std::vector<PipelineStoredDescription>& descriptions,
                            std::set<std::pair<uint64_t, uint64_t>>& translations_needed);

  struct Pipeline {
    std::atomic<VkPipeline> pipeline{VK_NULL_HANDLE};
    // The layouts are owned by the VulkanCommandProcessor, and must not be
    // destroyed by it while the pipeline cache is active.
    std::atomic<const PipelineLayoutProvider*> pipeline_layout{nullptr};
    std::atomic<bool> is_placeholder{false};
    // FH1 (#378): built ahead of its draw (QueuePipelineAhead) and no draw has used it yet: it
    // is stored at the first. While being built, is_placeholder is set with no pipeline.
    // Command processor thread only.
    bool fh1_ahead = false;
    Pipeline() = default;
    Pipeline(const PipelineLayoutProvider* pipeline_layout_provider)
        : pipeline_layout(pipeline_layout_provider) {}
    Pipeline(const Pipeline& other)
        : pipeline(other.pipeline.load(std::memory_order_acquire)),
          pipeline_layout(other.pipeline_layout.load(std::memory_order_acquire)),
          is_placeholder(other.is_placeholder.load(std::memory_order_acquire)),
          fh1_ahead(other.fh1_ahead) {}
    Pipeline& operator=(const Pipeline& other) {
      if (this == &other) {
        return *this;
      }
      pipeline.store(other.pipeline.load(std::memory_order_acquire), std::memory_order_release);
      pipeline_layout.store(other.pipeline_layout.load(std::memory_order_acquire),
                            std::memory_order_release);
      is_placeholder.store(other.is_placeholder.load(std::memory_order_acquire),
                           std::memory_order_release);
      fh1_ahead = other.fh1_ahead;
      return *this;
    }
  };

  // Description that can be passed from the command processor thread to the
  // creation threads, with everything needed from caches pre-looked-up.
#if REX_PLATFORM_MAC
  enum class CreationSource : uint8_t { kNormal, kLookahead, kMoltenVKFirstUse };
#endif
  struct PipelineCreationArguments {
    uint8_t priority = 0;
#if REX_PLATFORM_MAC
    CreationSource source = CreationSource::kNormal;
    bool CountAsFailedLookahead() const { return source == CreationSource::kLookahead; }
#else
    // Only lookahead can have a pending worker without a drawable placeholder.
    bool CountAsFailedLookahead() const { return true; }
#endif
    std::pair<const PipelineDescription, Pipeline>* pipeline = nullptr;
    const PipelineLayoutProvider* pipeline_layout = nullptr;
    // Guest shader translation (VS or TES depending on host vertex type).
    const VulkanShader::VulkanTranslation* vertex_shader = nullptr;
    const VulkanShader::VulkanTranslation* pixel_shader = nullptr;
    // Non-guest stages for tessellation.
    VkShaderModule tessellation_vertex_shader = VK_NULL_HANDLE;
    VkShaderModule tessellation_control_shader = VK_NULL_HANDLE;
    uint32_t tessellation_patch_control_points = 0;
    VkShaderModule geometry_shader = VK_NULL_HANDLE;
    // VK_NULL_HANDLE when dynamic rendering is used.
    VkRenderPass render_pass = VK_NULL_HANDLE;
    // ReIGlue 1270: the pixel shader's texture signs specialization constants (built without
    // the driver cache file, whose entries are the description's own pipeline's).
    bool specialize_texture_signs = false;
    TextureSignsWords texture_signs{};
  };
  struct PipelineCreationArgumentsPriorityComparator {
    bool operator()(const PipelineCreationArguments& a, const PipelineCreationArguments& b) const {
      return a.priority < b.priority;
    }
  };

  union TessellationControlShaderKey {
    uint32_t key;
    struct {
      Shader::HostVertexShaderType host_vertex_shader_type : Shader::kHostVertexShaderTypeBitCount;
      xenos::TessellationMode tessellation_mode : 2;
    };

    TessellationControlShaderKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const TessellationControlShaderKey& key) const {
        return std::hash<uint32_t>{}(key.key);
      }
    };
    bool operator==(const TessellationControlShaderKey& other_key) const {
      return key == other_key.key;
    }
  };

  union GeometryShaderKey {
    uint32_t key;
    struct {
      PipelineGeometryShader type : 2;
      uint32_t interpolator_count : 5;
      uint32_t user_clip_plane_count : 3;
      uint32_t user_clip_plane_cull : 1;
      uint32_t has_vertex_kill_and : 1;
      uint32_t has_point_size : 1;
      uint32_t has_point_coordinates : 1;
      // PA_CL_CLIP_CNTL::ps_ucp_mode for point primitives.
      uint32_t point_ps_ucp_mode : 2;
    };

    GeometryShaderKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const GeometryShaderKey& key) const {
        return std::hash<uint32_t>{}(key.key);
      }
    };
    bool operator==(const GeometryShaderKey& other_key) const { return key == other_key.key; }
    bool operator!=(const GeometryShaderKey& other_key) const { return !(*this == other_key); }
  };

  VulkanShader* LoadShader(xenos::ShaderType shader_type, const uint32_t* host_address,
                           uint32_t dword_count, uint64_t data_hash);

  // Can be called from multiple threads.
  bool TranslateAnalyzedShader(SpirvShaderTranslator& translator,
                               VulkanShader::VulkanTranslation& translation);

  // FH1 (patches 0590, 0600): the parts of TranslateAnalyzedShader after the translator, and a
  // translator like shader_translator_ for other threads.
  // FinishTranslation: the dump_shaders files and the shader module; per translation, so any
  // thread. SetUpShaderBindingLayouts: the texture binding layout map; one thread at a time.
  bool FinishTranslation(VulkanShader::VulkanTranslation& translation);
  void SetUpShaderBindingLayouts(VulkanShader& shader);
  std::unique_ptr<SpirvShaderTranslator> CreateShaderTranslator() const;
  // The stored and prebuild pipelines' shaders at start: the analysis serially, then the
  // translations on several threads (vulkan_shader_translation_threads), each taken from the
  // shader pack when it has it (vulkan_shader_pack); writes the pack in the launcher's Prebuild
  // shaders step (shader_prebuild_only) or with vulkan_shader_pack_write.
  void TranslateStoredShaders(const std::set<std::pair<uint64_t, uint64_t>>& translations_needed,
                              const std::filesystem::path& cache_root, uint32_t title_id);
  // The shader pack's identity for this cache: the SDK build and the translator configuration
  // ("" when the plugin's file cannot be read: no pack then).
  std::string ShaderPackIdentity() const;
  // A translation from the open pack (its SPIR-V and the shader's bindings); false when the pack
  // does not have it or its module is damaged. Any thread.
  bool TakeTranslationFromPack(VulkanShader::VulkanTranslation& translation,
                               std::vector<uint8_t>& spirv, std::vector<uint8_t>& scratch);
  // In play: from the pack if it has the translation, else the translator.
  bool TranslateOrTakeFromPack(VulkanShader::VulkanTranslation& translation);

  void WritePipelineRenderTargetDescription(reg::RB_BLENDCONTROL blend_control, uint32_t write_mask,
                                            PipelineRenderTarget& render_target_out) const;
  bool GetCurrentStateDescription(
      const VulkanShader::VulkanTranslation* vertex_shader,
      const VulkanShader::VulkanTranslation* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask,
      VulkanRenderTargetCache::RenderPassKey render_pass_key,
      PipelineDescription& description_out) const;

  // Whether the pipeline for the given description is supported by the device.
  bool ArePipelineRequirementsMet(const PipelineDescription& description) const;

  static bool GetGeometryShaderKey(PipelineGeometryShader geometry_shader_type,
                                   SpirvShaderTranslator::Modification vertex_shader_modification,
                                   SpirvShaderTranslator::Modification pixel_shader_modification,
                                   GeometryShaderKey& key_out);
  static uint32_t GetTessellationPatchControlPointCount(
      Shader::HostVertexShaderType host_vertex_shader_type,
      xenos::TessellationMode tessellation_mode);
  VkShaderModule GetTessellationVertexShader(bool adaptive);
  VkShaderModule GetTessellationControlShader(Shader::HostVertexShaderType host_vertex_shader_type,
                                              xenos::TessellationMode tessellation_mode);
  VkShaderModule GetGeometryShader(GeometryShaderKey key);
  bool TryGetPipelineCreationArgumentsForDescription(
      const PipelineDescription& description,
      std::pair<const PipelineDescription, Pipeline>* pipeline,
      PipelineCreationArguments& creation_arguments, bool for_placeholder = false);

  // Can be called from creation threads - all needed data must be fully set up
  // at the point of the call: shaders must be translated, and the pipeline
  // layout and render pass object (unless dynamic rendering is used) must be
  // available.
  bool EnsurePipelineCreated(const PipelineCreationArguments& creation_arguments,
                             VkShaderModule fragment_shader_override = VK_NULL_HANDLE);
  // Driver pipeline data, one entry per description (driver_cache_file.h): each real
  // pipeline is created with a VkPipelineCache of its own, seeded with its stored entry.
  void InitializeDriverPipelineCache(const std::filesystem::path& cache_root, uint32_t title_id);
  void SaveDriverPipelineCache();
  void DestroyDriverPipelineCache();
  // Drops stored entries of descriptions that are not in the pipeline store.
  void PruneDriverPipelineCache(const std::vector<PipelineStoredDescription>& stored);
  void LogDriverPipelineCacheUse();
  VkPipelineCache CreateDriverCache(const std::vector<uint8_t>* data, bool* seeded = nullptr);
  std::vector<uint8_t> GetDriverCacheData(VkPipelineCache cache);
  void CreatePipelineWithDriverCache(const PipelineDescription& description,
                                     const VkGraphicsPipelineCreateInfo& create_info,
                                     VkPipeline& pipeline, VkResult& result);
  std::mutex driver_cache_mutex_;
  bool driver_cache_enabled_ = false;
  std::unordered_map<uint64_t, driver_cache_file::Entry> driver_cache_stored_;
  std::unordered_map<uint64_t, driver_cache_file::Entry> driver_cache_used_;
  PFN_vkCreatePipelineCache create_driver_cache_ = nullptr;
  PFN_vkGetPipelineCacheData get_driver_cache_data_ = nullptr;
  PFN_vkDestroyPipelineCache destroy_driver_cache_ = nullptr;
  driver_cache_file::Identity driver_cache_identity_;
  std::filesystem::path driver_cache_path_;
  uint64_t driver_cache_generation_ = 0;
  uint64_t driver_cache_saved_generation_ = 0;
  driver_cache_file::WriteState driver_cache_write_state_;
  bool driver_cache_limit_logged_ = false;
  driver_cache_file::RetainedPayloads driver_cache_payloads_;
  bool driver_cache_memory_logged_ = false;
  // Replaces a pipeline's in-flight seed and any previously used entry under the cache lock.
  bool KeepDriverCacheEntry(uint64_t key, driver_cache_file::Entry entry,
                            const driver_cache_file::Entry& seed, bool always);
  std::atomic<uint32_t> driver_cache_reused_{0};
  std::atomic<uint32_t> driver_cache_compiled_{0};
  std::atomic<uint32_t> driver_cache_rebuilt_{0};
  std::atomic<uint32_t> driver_cache_unchanged_libraries_{0};
  void CreationThread(size_t thread_index);
  void CreateQueuedPipelinesOnProcessorThread();
  void ProcessDeferredPipelineDestructions(bool force_all);

  VulkanCommandProcessor& command_processor_;
  const RegisterFile& register_file_;
  VulkanRenderTargetCache& render_target_cache_;
  VkShaderStageFlags guest_shader_vertex_stages_;

  // Temporary storage for AnalyzeUcode calls on the processor thread.
  string::StringBuffer ucode_disasm_buffer_;
  // Reusable shader translator on the command processor thread.
  std::unique_ptr<SpirvShaderTranslator> shader_translator_;
  // What shader_translator_ was made with, for the warm-up's translators (patch 0590).
  struct ShaderTranslatorArguments {
    SpirvShaderTranslator::Features features{true};
    bool native_2x_msaa_with_attachments = false;
    bool native_2x_msaa_no_attachments = false;
    bool edram_fragment_shader_interlock = false;
    uint32_t draw_resolution_scale_x = 1, draw_resolution_scale_y = 1;
    float raster_scale_x = 1.0f, raster_scale_y = 1.0f;
    bool fh1_resolve_producers = false;
  } shader_translator_arguments_;
  // FH1 (patch 0600): the shader pack of this cache's configuration, open from the warm-up to
  // ShutdownShaderStorage (only its index is held after the warm-up).
  shader_pack_file::Reader shader_pack_;
  std::atomic<uint32_t> shader_pack_damaged_{0};
  uint32_t shader_pack_play_hits_ = 0;

  struct LayoutUID {
    size_t uid;
    size_t vector_span_offset;
    size_t vector_span_length;
  };
  std::mutex layouts_mutex_;
  // Texture binding layouts of different shaders, for obtaining layout UIDs.
  std::vector<VulkanShader::TextureBinding> texture_binding_layouts_;
  // Map of texture binding layouts used by shaders, for obtaining UIDs. Keys
  // are XXH3 hashes of layouts, values need manual collision resolution using
  // layout_vector_offset:layout_length of texture_binding_layouts_.
  std::unordered_multimap<uint64_t, LayoutUID, rex::IdentityHasher<uint64_t>>
      texture_binding_layout_map_;

  // Ucode hash -> shader.
  std::unordered_map<uint64_t, VulkanShader*, rex::IdentityHasher<uint64_t>> shaders_;

  // Geometry shaders for Xenos primitive types not supported by Vulkan.
  // Stores VK_NULL_HANDLE if failed to create.
  std::unordered_map<GeometryShaderKey, VkShaderModule, GeometryShaderKey::Hasher>
      geometry_shaders_;

  // Fixed-function emulation shaders for tessellation.
  bool tessellation_indexed_vertex_shader_attempted_ = false;
  VkShaderModule tessellation_indexed_vertex_shader_ = VK_NULL_HANDLE;
  bool tessellation_adaptive_vertex_shader_attempted_ = false;
  VkShaderModule tessellation_adaptive_vertex_shader_ = VK_NULL_HANDLE;
  std::unordered_map<TessellationControlShaderKey, VkShaderModule,
                     TessellationControlShaderKey::Hasher>
      tessellation_control_shaders_;

  // Empty depth-only pixel shader for writing to depth buffer using fragment
  // shader interlock when no Xenos pixel shader provided.
  VkShaderModule depth_only_fragment_shader_ = VK_NULL_HANDLE;
  VkShaderModule placeholder_pixel_shader_ = VK_NULL_HANDLE;
  // Depth-only shaders for float24 emulation when no Xenos pixel shader is
  // provided in host render target mode.
  VkShaderModule depth_float24_truncate_fragment_shader_ = VK_NULL_HANDLE;
  VkShaderModule depth_float24_round_fragment_shader_ = VK_NULL_HANDLE;

  std::unordered_map<PipelineDescription, Pipeline, PipelineDescription::Hasher> pipelines_;

  // Previously used pipeline, to avoid lookups if the state wasn't changed.
  const std::pair<const PipelineDescription, Pipeline>* last_pipeline_ = nullptr;

  // ReIGlue 1270 (spirv_specialize_texture_signs, after ShiftGlue efcbb82): pipelines whose
  // pixel shader has the signs of the bound textures as specialization constants, by the
  // description and those signs, so a draw with other signs gets another one. Each is built on
  // a thread of its own in the background (never waited for, never stored); until it is, the
  // draw uses the description's own pipeline, whose constants keep their default and read the
  // signs from the system constant as without the switch. Command processor thread, but
  // `done` and the pipeline, which the specialization thread sets. How many are kept, and how
  // many are queued or being built at a time, is bounded (SpecializedPipelineSet: 1024 and 16);
  // a draw refused at a limit uses the description's own pipeline.
  struct SpecializedKey {
    PipelineDescription description;
    TextureSignsWords texture_signs;
    bool operator==(const SpecializedKey& other) const {
      return description == other.description && texture_signs == other.texture_signs;
    }
  };
  struct SpecializedKeyHasher {
    size_t operator()(const SpecializedKey& key) const {
      return size_t(key.description.GetHash() ^
                    XXH3_64bits(key.texture_signs.data(), sizeof(key.texture_signs)));
    }
  };
  struct SpecializedPipeline {
    std::pair<const PipelineDescription, Pipeline> pipeline;
    // Built or failed (then the pipeline stays VK_NULL_HANDLE).
    std::atomic<bool> done{false};
    explicit SpecializedPipeline(const PipelineDescription& description)
        : pipeline(description, Pipeline()) {}
  };
  SpecializedPipelineSet<SpecializedKey, SpecializedPipeline, SpecializedKeyHasher>
      specialized_pipelines_;
  // The pipeline of the draw's description (all of ConfigurePipeline before ReIGlue 1270).
  bool ConfigureGenericPipeline(
      VulkanShader::VulkanTranslation* vertex_shader, VulkanShader::VulkanTranslation* pixel_shader,
      const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
      reg::RB_DEPTHCONTROL normalized_depth_control, uint32_t normalized_color_mask,
      VulkanRenderTargetCache::RenderPassKey render_pass_key, VkPipeline& pipeline_out,
      const PipelineLayoutProvider*& pipeline_layout_out, void** pipeline_handle_out);
  // Takes the specialized pipeline for the description's pipeline `generic` (ready, not a
  // placeholder) and the textures bound now, if it is built; queues it if it is new and within
  // the limits of specialized_pipelines_.
  void UseSpecializedPipeline(const std::pair<const PipelineDescription, Pipeline>& generic,
                              const VulkanShader::VulkanTranslation& pixel_shader,
                              VkPipeline& pipeline_out,
                              const PipelineLayoutProvider*& pipeline_layout_out,
                              void** pipeline_handle_out);
  // Queues the new `specialized` for building; false if it cannot be (then it is done, without
  // a pipeline).
  bool QueueSpecializedPipeline(const PipelineDescription& description,
                                const TextureSignsWords& texture_signs,
                                SpecializedPipeline& specialized);
  // The counts of the specialized pipelines, logged as they grow and at shutdown.
  void LogSpecializedPipelines(const char* when) const;
  void SpecializationThread();
  void ShutdownSpecializationThread();
  std::mutex specialization_lock_;
  std::condition_variable specialization_cond_;
  std::deque<std::pair<SpecializedPipeline*, PipelineCreationArguments>> specialization_queue_;
  bool specialization_shutdown_ = false;
  std::unique_ptr<rex::thread::Thread> specialization_thread_;
  // The descriptions with at least one specialized pipeline (command processor thread), and their
  // count for the specialization thread's log lines.
  std::unordered_set<uint64_t> specialized_descriptions_;
  std::atomic<uint32_t> specialized_description_count_{0};

  // FH1 (#378): the pipelines the last lookahead started (QueuePipelineAhead), for the wait for
  // all of them with synchronous creation, and that wait.
  std::vector<Pipeline*> fh1_ahead_set_;
  static bool Fh1IsBeingBuiltAhead(const Pipeline& pipeline) {
    return pipeline.is_placeholder.load(std::memory_order_acquire) &&
           pipeline.pipeline.load(std::memory_order_acquire) == VK_NULL_HANDLE;
  }
  bool Fh1WaitForAhead(Pipeline* first);
  void Fh1StoreDrawnAhead(std::pair<const PipelineDescription, Pipeline>& pipeline);
  PipelineRetirementQueue<VkPipeline> deferred_destroy_pipelines_;

  // Where the shader prebuild's list is read from (empty: none), and for which partition.
  std::filesystem::path shader_prebuild_root_;
  uint32_t shader_prebuild_partition_ = 1;

  // Currently open shader storage path.
  std::filesystem::path shader_storage_cache_root_;
  uint32_t shader_storage_title_id_ = 0;

  // Shader storage output stream, for preload in the next emulator runs.
  FILE* shader_storage_file_ = nullptr;
  // For only writing shaders to the currently open storage once, incremented
  // when switching the storage.
  uint32_t shader_storage_index_ = 0;
  bool shader_storage_file_flush_needed_ = false;

  // Pipeline storage output stream, for preload in the next emulator runs.
  FILE* pipeline_storage_file_ = nullptr;
  bool pipeline_storage_file_flush_needed_ = false;

  // Thread for asynchronous writing to the storage streams.
  void StorageWriteThread();
  std::mutex storage_write_request_lock_;
  std::condition_variable storage_write_request_cond_;
  // Storage thread input is protected with storage_write_request_lock_, and the
  // thread is notified about its change via storage_write_request_cond_.
  std::deque<const Shader*> storage_write_shader_queue_;
  std::deque<PipelineStoredDescription> storage_write_pipeline_queue_;
  bool storage_write_flush_shaders_ = false;
  bool storage_write_flush_pipelines_ = false;
  bool storage_write_thread_shutdown_ = false;
  std::unique_ptr<rex::thread::Thread> storage_write_thread_;

  mutable std::mutex creation_request_lock_;
  std::condition_variable creation_request_cond_;
  std::priority_queue<PipelineCreationArguments, std::vector<PipelineCreationArguments>,
                      PipelineCreationArgumentsPriorityComparator>
      creation_queue_;
  size_t creation_threads_busy_ = 0;
  bool startup_loading_ = false;
  std::unique_ptr<rex::thread::Event> creation_completion_event_;
  bool creation_completion_set_event_ = false;
  size_t creation_threads_shutdown_from_ = SIZE_MAX;
  std::vector<std::unique_ptr<rex::thread::Thread>> creation_threads_;
};

}  // namespace rex::graphics::vulkan
