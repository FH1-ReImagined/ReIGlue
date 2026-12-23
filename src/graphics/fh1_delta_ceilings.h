// FH1 (#607, patch 1520): the ceilings of the per-draw fast paths of FH1's plan for the CPU cost
// per draw (items B, C and D), measured with the pass ledger's change-mask counter
// (fh1_pass_delta_stats or FORZA_VK_DELTA_STATS=1, which only runs with fh1_pass_cost_csv). Test
// only: it compares, it does not skip.
//
// Per draw the Vulkan recorder hashes the inputs of four draw-setup steps (the item C consumers)
// and what each step produced, and counts how often the inputs were the previous draw's ("inputs
// unchanged", the draws a fast path could skip) and how often, with the inputs unchanged, the
// output still differed (the input list is then incomplete: such a fast path would draw wrong).
// Item B: whether the bound texture descriptor sets stayed the same, with and without a write to
// a texture slot the draw uses. Item D: why the sampler reuse of 0443 missed, and how many misses
// a reuse keyed on the sampler bindings' content (and on the sampler words of the fetch constants,
// not on every word of a slot) would have turned into hits. On 1 draw in 16 the steps are timed,
// split by inputs unchanged or not, which gives each ceiling in microseconds a draw directly.
//
// This header is the part without the runtime and the graphics API (tests/
// fh1_delta_ceilings_test.cpp): the input lists, the hashing, the classifications, the window
// of counts and its log line.
#pragma once

#include <rex/graphics/register_groups.h>

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>

namespace rex::graphics::fh1_delta_ceilings {

namespace rg = register_groups;

// The item C consumers (FH1 PLAN-607 section 3, C1 to C4).
enum Consumer : uint32_t {
  kDynamic,          // C1: GetHostViewportInfo, the FH1 viewport changes, UpdateDynamicState
  kPipeline,         // C2: ConfigurePipeline (the state description, its compare and lookup)
  kRenderTargets,    // C3: the render target cache's Update (inputs, 0340's compare, estimate)
  kSystemConstants,  // C4: UpdateSystemConstantValues
  kConsumerCount,
};

// The steps timed on sampled draws: the four consumers, then item B's texture part of
// UpdateBindings (from its texture and sampler section to its end, the bind of every changed set
// included) and item D's sampler acquisition.
enum Timed : uint32_t {
  kTimeDynamic,
  kTimePipeline,
  kTimeRenderTargets,
  kTimeSystemConstants,
  kTimeTextureSets,
  kTimeSamplers,
  kTimedCount,
};

inline const char* TimedName(uint32_t t) {
  constexpr const char* kNames[kTimedCount] = {"c1_dynamic",        "c2_pipeline",
                                               "c3_render_targets", "c4_system_constants",
                                               "b_texture_sets",    "d_samplers"};
  return t < kTimedCount ? kNames[t] : "?";
}

// A consumer's register inputs: whole groups of rex/graphics/register_groups.h (a bit per Group)
// and single registers outside them. The host inputs (shaders, primitive type, submission, FH1's
// viewport changes, settings) are hashed by the backend and added to every consumer that reads
// them (InputExtras below).
struct RegisterInputs {
  uint32_t groups;           // 1 << Group
  uint32_t singles[4];       // single register indices (0: none)
  bool texture_fetch_words;  // the 6 words of the texture slots the draw uses
};

constexpr uint32_t G(rg::Group g) {
  return 1u << g;
}

// From FH1 PLAN-607 section 1.1 (decision 4: the full input lists) and BINDINGS.md section 1.
// C1: the viewport, scissor, window offset, clip and discard adjust, depth bias, blend constants
// and stencil (dynamic state); the render target layout and MSAA; depth and stencil control,
// clip control and the polygon mode (pipeline state). The index registers (VGT_*_VTX_INDX,
// change with 84.5% of draws) are not read.
constexpr RegisterInputs kInputsDynamic = {
    G(rg::kDynamicState) | G(rg::kRenderTargets) | G(rg::kPipelineState), {0, 0, 0, 0}, false};
// C2: the pipeline state, the render targets (the render pass key, color mask), the
// multi-primitive reset index; the shaders and the primitive type are host inputs.
constexpr RegisterInputs kInputsPipeline = {
    G(rg::kPipelineState) | G(rg::kRenderTargets), {0x2103, 0, 0, 0}, false};
// C3: the render targets, the viewport and scissor and window offset (the draw extent estimate),
// the pipeline state (depth control, clip control); the vertex shader is a host input.
constexpr RegisterInputs kInputsRenderTargets = {
    G(rg::kRenderTargets) | G(rg::kDynamicState) | G(rg::kPipelineState), {0, 0, 0, 0}, false};
// C4: all of the above, the index registers (VGT_MAX/MIN_VTX_INDX, VGT_INDX_OFFSET, the reset
// index) and the texture fetch words of the used slots (signs, swizzles, sizes).
constexpr RegisterInputs kInputsSystemConstants = {
    G(rg::kDynamicState) | G(rg::kRenderTargets) | G(rg::kPipelineState),
    {0x2100, 0x2101, 0x2102, 0x2103},
    true};

constexpr const RegisterInputs* kInputs[kConsumerCount] = {
    &kInputsDynamic, &kInputsPipeline, &kInputsRenderTargets, &kInputsSystemConstants};

// The host inputs, hashed by the backend (one value each), and which consumers read them.
enum Extra : uint32_t {
  kExtraVertexShader,  // the vertex shader (pointer)
  kExtraPixelShader,   // the pixel shader (pointer: writes depth, its translation)
  kExtraPrimitive,     // VGT_DRAW_INITIATOR's primitive type, index size, source and major mode
  kExtraSubmission,    // a new submission or frame drops every bound state (decision 6)
  kExtraViewportHost,  // float24 depth, DLSS jitter, the scene surface's perturbation, VR eye,
                       // the ultrawide HUD settings, the resolution scale
  kExtraRenderTargetCache,  // the render target cache's state generation (0340)
  kExtraCount,
};
constexpr uint32_t kExtrasRead[kConsumerCount] = {
    // C1
    1u << kExtraPixelShader | 1u << kExtraPrimitive | 1u << kExtraSubmission |
        1u << kExtraViewportHost,
    // C2
    1u << kExtraVertexShader | 1u << kExtraPixelShader | 1u << kExtraPrimitive |
        1u << kExtraSubmission,
    // C3
    1u << kExtraVertexShader | 1u << kExtraSubmission | 1u << kExtraViewportHost |
        1u << kExtraRenderTargetCache,
    // C4
    1u << kExtraVertexShader | 1u << kExtraPixelShader | 1u << kExtraPrimitive |
        1u << kExtraSubmission | 1u << kExtraViewportHost,
};

// FNV-1a over 32-bit words.
constexpr uint64_t kSeed = 0xCBF29CE484222325ull;
constexpr uint64_t Mix(uint64_t h, uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    h ^= (v >> (i * 8)) & 0xFF;
    h *= 0x100000001B3ull;
  }
  return h;
}

// The hash of a consumer's inputs: its register groups (from the context range and the fetch
// constants), its single registers, the used texture slots' words, its host extras.
inline uint64_t HashInputs(const RegisterInputs& in, uint32_t extras_read, const uint32_t* regs,
                           uint32_t used_texture_slots, const uint64_t* extras) {
  uint64_t h = kSeed;
  if (in.groups) {
    for (const rg::Range& r : rg::kRanges) {
      if (!(in.groups & (1u << r.group)) || r.first < rg::kContextFirst ||
          r.first >= rg::kContextEnd)
        continue;
      for (uint32_t i = r.first; i <= r.last; ++i)
        h = Mix(h, regs[i]);
    }
  }
  for (uint32_t s : in.singles) {
    if (s)
      h = Mix(h, regs[s]);
  }
  if (in.texture_fetch_words) {
    for (uint32_t slot = 0; slot < rg::kFetchSlots; ++slot) {
      if (!(used_texture_slots & (1u << slot)))
        continue;
      for (uint32_t w = 0; w < rg::kFetchSlotWords; ++w)
        h = Mix(h, regs[rg::kFetchFirst + slot * rg::kFetchSlotWords + w]);
    }
  }
  for (uint32_t e = 0; e < kExtraCount; ++e) {
    if (extras_read & (1u << e))
      h = Mix(h, extras[e]);
  }
  return h;
}

// Which kinds of words of the given slots changed between two copies of the fetch constants:
// 1 << rg::kTextures, kSamplers, kVertexFetch (rg::FetchSlotChange per slot).
inline uint32_t FetchChange(const uint32_t* old_fetch, const uint32_t* new_fetch, uint32_t slots) {
  uint32_t mask = 0;
  for (uint32_t slot = 0; slot < rg::kFetchSlots; ++slot) {
    if (slots & (1u << slot)) {
      mask |= rg::FetchSlotChange(old_fetch + slot * rg::kFetchSlotWords,
                                  new_fetch + slot * rg::kFetchSlotWords);
    }
  }
  return mask;
}

// Item D: why a stage's sampler reuse (0443, keyed on the shader pointer, the submission, the
// anisotropy and the sampled slots marked as written) hit or missed. A slot is marked by any
// write to a fetch register from the first to the last changed one, so the marked slots are
// split by what really changed in them since the samplers were last acquired.
enum SamplerOutcome : uint32_t {
  kSamplerHit,
  kSamplerReuseOff,           // vulkan_binding_request_reuse off: never reused
  kSamplerNewSubmission,      // or a changed anisotropy: content reuse misses too
  kSamplerShaderSameContent,  // another shader, the same sampler bindings: content reuse hits
                              // unless a sampler word changed
  kSamplerShaderOtherContent,
  kSamplerSlotSamplerWords,  // a sampled slot's sampler words changed: a real miss
  kSamplerSlotTextureWords,  // only texture words of the marked sampled slots changed
  kSamplerSlotVertexOrNone,  // only vertex fetch words, or nothing (marked by a range)
  kSamplerOutcomeCount,
};

inline const char* SamplerOutcomeName(uint32_t o) {
  constexpr const char* kNames[kSamplerOutcomeCount] = {"hit",
                                                        "reuse_off",
                                                        "new_submission",
                                                        "shader_same_content",
                                                        "shader_other_content",
                                                        "slot_sampler",
                                                        "slot_texture",
                                                        "slot_vertex_or_none"};
  return o < kSamplerOutcomeCount ? kNames[o] : "?";
}

struct SamplerInputs {
  bool reuse_enabled;
  bool same_shader, same_cache, same_submission, same_anisotropy;
  uint32_t sampled_slots;          // the shader's sampled fetch slots
  uint32_t marked_slots;           // the reuse state's dirty slots plus the cache's pending writes
  bool same_content;               // the sampler bindings (slots and filter overrides) as last time
  uint32_t change_since_acquired;  // FetchChange of the sampled slots since the last acquisition
};

constexpr SamplerOutcome ClassifySampler(const SamplerInputs& s) {
  if (!s.reuse_enabled)
    return kSamplerReuseOff;
  if (!s.same_submission || !s.same_anisotropy || !s.same_cache)
    return kSamplerNewSubmission;
  if (!s.same_shader) {
    return s.same_content && !(s.change_since_acquired & (1u << rg::kSamplers))
               ? kSamplerShaderSameContent
               : kSamplerShaderOtherContent;
  }
  if (!(s.marked_slots & s.sampled_slots))
    return kSamplerHit;
  if (s.change_since_acquired & (1u << rg::kSamplers))
    return kSamplerSlotSamplerWords;
  if (s.change_since_acquired & (1u << rg::kTextures))
    return kSamplerSlotTextureWords;
  return kSamplerSlotVertexOrNone;
}

// Whether a reuse keyed on the bindings' content and the sampler words (FH1 PLAN-607 item D with
// C's per-kind fetch bits) would have kept the samplers.
constexpr bool ContentReuseHits(SamplerOutcome o) {
  return o == kSamplerHit || o == kSamplerShaderSameContent || o == kSamplerSlotTextureWords ||
         o == kSamplerSlotVertexOrNone;
}

// Item B: the draw's texture descriptor sets against the previous draw's, with and without a
// change of a texture word in a slot the draw uses.
enum TextureSetOutcome : uint32_t {
  kSetSameNoWrite,
  kSetSameWrite,
  kSetOtherNoWrite,
  kSetOtherWrite,
  kTextureSetOutcomeCount,
};
constexpr TextureSetOutcome ClassifyTextureSets(bool sets_same, bool texture_words_written) {
  return sets_same ? (texture_words_written ? kSetSameWrite : kSetSameNoWrite)
                   : (texture_words_written ? kSetOtherWrite : kSetOtherNoWrite);
}

// The counts of a window of draws (one log line).
struct Window {
  uint64_t draws = 0;  // draws compared with a previous one
  uint64_t inputs_same[kConsumerCount] = {};
  uint64_t inputs_same_output_differs[kConsumerCount] = {};
  uint64_t output_same[kConsumerCount] = {};
  uint64_t texture_draws = 0;  // of draws, those with textures
  uint64_t texture_sets[kTextureSetOutcomeCount] = {};
  uint64_t sampler_stages = 0;  // vertex and pixel stages with samplers
  uint64_t samplers[kSamplerOutcomeCount] = {};
  uint64_t sampled = 0;  // timed draws
  // [step][0]: the step's inputs unchanged (B: no texture word written and the same shaders and
  // submission; D: a miss that a content reuse would hit), [1]: the others.
  uint64_t time_ns[kTimedCount][2] = {};
  uint64_t time_draws[kTimedCount][2] = {};

  void Add(const Window& o) {
    draws += o.draws;
    for (uint32_t c = 0; c < kConsumerCount; ++c) {
      inputs_same[c] += o.inputs_same[c];
      inputs_same_output_differs[c] += o.inputs_same_output_differs[c];
      output_same[c] += o.output_same[c];
    }
    texture_draws += o.texture_draws;
    for (uint32_t i = 0; i < kTextureSetOutcomeCount; ++i)
      texture_sets[i] += o.texture_sets[i];
    sampler_stages += o.sampler_stages;
    for (uint32_t i = 0; i < kSamplerOutcomeCount; ++i)
      samplers[i] += o.samplers[i];
    sampled += o.sampled;
    for (uint32_t t = 0; t < kTimedCount; ++t) {
      for (uint32_t k = 0; k < 2; ++k) {
        time_ns[t][k] += o.time_ns[t][k];
        time_draws[t][k] += o.time_draws[t][k];
      }
    }
  }

  // The ceiling of a step in ns a draw: its time on sampled draws whose inputs were unchanged,
  // over all sampled draws (what skipping it on exactly those draws would save, on average).
  double CeilingNs(uint32_t t) const {
    return sampled ? double(time_ns[t][0]) / double(sampled) : 0;
  }

  // One line of key=value fields (tools read it by name).
  std::string Line() const {
    std::string s;
    char text[160];
    std::snprintf(text, sizeof(text), "draws=%" PRIu64, draws);
    s += text;
    constexpr const char* kConsumerNames[kConsumerCount] = {
        "c1_dynamic", "c2_pipeline", "c3_render_targets", "c4_system_constants"};
    for (uint32_t c = 0; c < kConsumerCount; ++c) {
      std::snprintf(text, sizeof(text),
                    " %s_inputs_same=%" PRIu64 " %s_inputs_same_output_differs=%" PRIu64
                    " %s_output_same=%" PRIu64,
                    kConsumerNames[c], inputs_same[c], kConsumerNames[c],
                    inputs_same_output_differs[c], kConsumerNames[c], output_same[c]);
      s += text;
    }
    constexpr const char* kSetNames[kTextureSetOutcomeCount] = {"same_no_write", "same_write",
                                                                "other_no_write", "other_write"};
    std::snprintf(text, sizeof(text), " texture_draws=%" PRIu64, texture_draws);
    s += text;
    for (uint32_t i = 0; i < kTextureSetOutcomeCount; ++i) {
      std::snprintf(text, sizeof(text), " sets_%s=%" PRIu64, kSetNames[i], texture_sets[i]);
      s += text;
    }
    std::snprintf(text, sizeof(text), " sampler_stages=%" PRIu64, sampler_stages);
    s += text;
    for (uint32_t i = 0; i < kSamplerOutcomeCount; ++i) {
      std::snprintf(text, sizeof(text), " samplers_%s=%" PRIu64, SamplerOutcomeName(i),
                    samplers[i]);
      s += text;
    }
    std::snprintf(text, sizeof(text), " sampled=%" PRIu64, sampled);
    s += text;
    for (uint32_t t = 0; t < kTimedCount; ++t) {
      std::snprintf(text, sizeof(text),
                    " %s_ns_same=%" PRIu64 " %s_draws_same=%" PRIu64 " %s_ns_other=%" PRIu64
                    " %s_draws_other=%" PRIu64,
                    TimedName(t), time_ns[t][0], TimedName(t), time_draws[t][0], TimedName(t),
                    time_ns[t][1], TimedName(t), time_draws[t][1]);
      s += text;
    }
    return s;
  }
};

// A draw is timed when its serial number is a multiple of this.
constexpr uint64_t kTimeEvery = 16;
constexpr bool TimedDraw(uint64_t serial) {
  return serial % kTimeEvery == 0;
}

}  // namespace rex::graphics::fh1_delta_ceilings
