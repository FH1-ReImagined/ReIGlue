// FH1 (#607, patch 1520): the pure part of the fast paths' ceilings (src/graphics/
// fh1_delta_ceilings.h): which registers and host inputs each consumer reads, the fetch slot
// changes, the sampler reuse outcomes, the texture set buckets, the window and its line.
#include "../src/graphics/fh1_delta_ceilings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace dc = rex::graphics::fh1_delta_ceilings;
namespace rg = rex::graphics::register_groups;

#define CHECK(x)                                                                \
  do {                                                                          \
    if (!(x)) {                                                                 \
      std::fprintf(stderr, "delta ceilings: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                             \
    }                                                                           \
  } while (false)

namespace {

uint64_t Hash(dc::Consumer c, const std::vector<uint32_t>& regs, uint32_t used,
              const uint64_t* extras) {
  return dc::HashInputs(*dc::kInputs[c], dc::kExtrasRead[c], regs.data(), used, extras);
}

void Inputs() {
  std::vector<uint32_t> regs(rg::kRegisterEnd, 0);
  uint64_t extras[dc::kExtraCount] = {};
  uint64_t base[dc::kConsumerCount];
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    base[c] = Hash(dc::Consumer(c), regs, 0x1, extras);
  auto changed = [&](uint32_t c) { return Hash(dc::Consumer(c), regs, 0x1, extras) != base[c]; };
  // A viewport register (PA_CL_VPORT_XSCALE, dynamic state): C1, C3 and C4 read it, C2 does not.
  regs[0x210F] = 1;
  CHECK(changed(dc::kDynamic) && !changed(dc::kPipeline) && changed(dc::kRenderTargets) &&
        changed(dc::kSystemConstants));
  regs[0x210F] = 0;
  // RB_DEPTHCONTROL (pipeline state): all four.
  regs[0x2200] = 1;
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    CHECK(changed(c));
  regs[0x2200] = 0;
  // VGT_INDX_OFFSET (draw setup, changes with most draws): only the system constants.
  regs[0x2102] = 1;
  CHECK(!changed(dc::kDynamic) && !changed(dc::kPipeline) && !changed(dc::kRenderTargets) &&
        changed(dc::kSystemConstants));
  regs[0x2102] = 0;
  // The draw initiator's register (draw setup) is no consumer's register input.
  regs[0x21FC] = 0x12345678;
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    CHECK(!changed(c));
  regs[0x21FC] = 0;
  // A float constant: none.
  regs[0x4000] = 1;
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    CHECK(!changed(c));
  regs[0x4000] = 0;
  // A used texture slot's words: the system constants only; an unused slot's: none.
  regs[rg::kFetchFirst + 0 * rg::kFetchSlotWords + 2] = 7;
  CHECK(changed(dc::kSystemConstants) && !changed(dc::kDynamic) && !changed(dc::kPipeline));
  regs[rg::kFetchFirst + 0 * rg::kFetchSlotWords + 2] = 0;
  regs[rg::kFetchFirst + 5 * rg::kFetchSlotWords + 2] = 7;
  CHECK(!changed(dc::kSystemConstants));
  regs[rg::kFetchFirst + 5 * rg::kFetchSlotWords + 2] = 0;
  // Host inputs.
  extras[dc::kExtraVertexShader] = 1;
  CHECK(!changed(dc::kDynamic) && changed(dc::kPipeline) && changed(dc::kRenderTargets) &&
        changed(dc::kSystemConstants));
  extras[dc::kExtraVertexShader] = 0;
  extras[dc::kExtraRenderTargetCache] = 1;
  CHECK(!changed(dc::kDynamic) && !changed(dc::kPipeline) && changed(dc::kRenderTargets) &&
        !changed(dc::kSystemConstants));
  extras[dc::kExtraRenderTargetCache] = 0;
  extras[dc::kExtraSubmission] = 1;  // a new submission: everything again
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    CHECK(changed(c));
  extras[dc::kExtraSubmission] = 0;
  for (uint32_t c = 0; c < dc::kConsumerCount; ++c)
    CHECK(!changed(c));
}

void Fetch() {
  uint32_t a[rg::kFetchSlots * rg::kFetchSlotWords] = {};
  uint32_t b[rg::kFetchSlots * rg::kFetchSlotWords] = {};
  // Slot 1 a texture, slot 2 vertex fetches.
  a[1 * 6] = b[1 * 6] = rg::kFetchTypeTexture;
  a[2 * 6] = b[2 * 6] = 3;
  CHECK(dc::FetchChange(a, b, ~0u) == 0);
  b[1 * 6 + 1] = 0x1000;  // the texture's address word
  CHECK(dc::FetchChange(a, b, 1u << 1) == 1u << rg::kTextures);
  CHECK(dc::FetchChange(a, b, 1u << 2) == 0);  // another slot
  b[1 * 6 + 4] = 1;                            // word 4: sampler state
  CHECK(dc::FetchChange(a, b, 1u << 1) == (1u << rg::kTextures | 1u << rg::kSamplers));
  b[2 * 6 + 3] = 5;
  CHECK(dc::FetchChange(a, b, 1u << 2) == 1u << rg::kVertexFetch);
}

void Samplers() {
  dc::SamplerInputs s = {};
  s.reuse_enabled = s.same_shader = s.same_cache = s.same_submission = s.same_anisotropy = true;
  s.sampled_slots = 0x3;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerHit);
  s.marked_slots = 0x4;  // another slot marked: still a hit
  CHECK(dc::ClassifySampler(s) == dc::kSamplerHit);
  s.marked_slots = 0x2;  // a sampled slot marked, nothing in it changed (a range)
  CHECK(dc::ClassifySampler(s) == dc::kSamplerSlotVertexOrNone);
  s.change_since_acquired = 1u << rg::kVertexFetch;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerSlotVertexOrNone);
  s.change_since_acquired = 1u << rg::kTextures;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerSlotTextureWords);
  s.change_since_acquired = 1u << rg::kTextures | 1u << rg::kSamplers;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerSlotSamplerWords);
  CHECK(!dc::ContentReuseHits(dc::kSamplerSlotSamplerWords));
  CHECK(dc::ContentReuseHits(dc::kSamplerSlotTextureWords));
  CHECK(dc::ContentReuseHits(dc::kSamplerSlotVertexOrNone));
  // Another shader.
  s.same_shader = false;
  s.change_since_acquired = 0;
  s.same_content = true;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerShaderSameContent);
  CHECK(dc::ContentReuseHits(dc::kSamplerShaderSameContent));
  s.change_since_acquired = 1u << rg::kSamplers;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerShaderOtherContent);
  s.change_since_acquired = 0;
  s.same_content = false;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerShaderOtherContent);
  CHECK(!dc::ContentReuseHits(dc::kSamplerShaderOtherContent));
  // A new submission, another anisotropy: a miss either way.
  s.same_shader = true;
  s.same_submission = false;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerNewSubmission);
  CHECK(!dc::ContentReuseHits(dc::kSamplerNewSubmission));
  s.same_submission = true;
  s.same_anisotropy = false;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerNewSubmission);
  s.reuse_enabled = false;
  CHECK(dc::ClassifySampler(s) == dc::kSamplerReuseOff);
}

void TextureSets() {
  CHECK(dc::ClassifyTextureSets(true, false) == dc::kSetSameNoWrite);
  CHECK(dc::ClassifyTextureSets(true, true) == dc::kSetSameWrite);
  CHECK(dc::ClassifyTextureSets(false, false) == dc::kSetOtherNoWrite);
  CHECK(dc::ClassifyTextureSets(false, true) == dc::kSetOtherWrite);
}

void WindowAndLine() {
  dc::Window a, b;
  a.draws = 10;
  a.inputs_same[dc::kDynamic] = 7;
  a.inputs_same_output_differs[dc::kDynamic] = 1;
  a.output_same[dc::kDynamic] = 8;
  a.texture_draws = 6;
  a.texture_sets[dc::kSetSameNoWrite] = 4;
  a.sampler_stages = 12;
  a.samplers[dc::kSamplerHit] = 9;
  a.sampled = 2;
  a.time_ns[dc::kTimeDynamic][0] = 300;
  a.time_draws[dc::kTimeDynamic][0] = 1;
  a.time_ns[dc::kTimeDynamic][1] = 500;
  a.time_draws[dc::kTimeDynamic][1] = 1;
  b = a;
  b.Add(a);
  CHECK(b.draws == 20 && b.inputs_same[dc::kDynamic] == 14 &&
        b.inputs_same_output_differs[dc::kDynamic] == 2 && b.output_same[dc::kDynamic] == 16);
  CHECK(b.texture_sets[dc::kSetSameNoWrite] == 8 && b.samplers[dc::kSamplerHit] == 18);
  CHECK(b.sampled == 4 && b.time_ns[dc::kTimeDynamic][0] == 600);
  // 300 ns on the unchanged one of 2 sampled draws: 150 ns a draw.
  CHECK(a.CeilingNs(dc::kTimeDynamic) == 150.0);
  CHECK(dc::Window().CeilingNs(dc::kTimeDynamic) == 0);
  const std::string line = a.Line();
  for (const char* part :
       {"draws=10 ", "c1_dynamic_inputs_same=7 ", "c1_dynamic_inputs_same_output_differs=1 ",
        "c1_dynamic_output_same=8 ", "texture_draws=6 ", "sets_same_no_write=4 ",
        "sampler_stages=12 ", "samplers_hit=9 ", "samplers_slot_vertex_or_none=0 ", "sampled=2 ",
        "c1_dynamic_ns_same=300 ", "c1_dynamic_draws_same=1 ", "c1_dynamic_ns_other=500 ",
        "d_samplers_draws_other=0"}) {
    CHECK(line.find(part) != std::string::npos);
  }
  CHECK(dc::TimedDraw(16) && dc::TimedDraw(32) && !dc::TimedDraw(17));
}

}  // namespace

int main() {
  Inputs();
  Fetch();
  Samplers();
  TextureSets();
  WindowAndLine();
  std::printf("delta ceilings: all checks passed\n");
  return 0;
}
