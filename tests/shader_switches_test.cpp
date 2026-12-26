// The SPIR-V translator's switches for weak GPUs (ReIGlue 1270: spirv_specialize_texture_signs,
// spirv_fast_pixel_math, spirv_implicit_lod_2d_quad), translated from hand-written Xenos
// microcode by the plugin's own translator sources (as rexglue-shaders does), no GPU:
//  - all switches off: the SPIR-V, the default modifications and the configuration words are
//    the ones the translator gave before the switches existed (XXH3 values recorded then), also
//    with pixel_shader_contraction, without and with fragment shader interlock;
//  - each switch on: its change and only that one, in the SPIR-V and in the keys (the pixel
//    shader modification, which pipeline descriptions and their hashes hold, and the
//    configuration words the shader pack's identity is made of);
//  - fast pixel math: the products it writes evaluated for 0 * Inf, 0 * NaN, 0 * x, x * 0, -0,
//    a denormal and Inf - Inf, against the console's rule (0 * anything = +0) the switch-off
//    SPIR-V applies; and that it does nothing where the shader cannot keep NaN and Inf;
//  - where a switch must not apply: fast pixel math in a shader writing depth and in the depth
//    test of fragment shader interlock, implicit LOD in a program with a jump or a loop;
//  - stored pipeline descriptions taking the start's switch bits.
#define SPV_ENABLE_UTILITY_CODE  // spv::HasResultAndType
#include <rex/cvar.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/graphics/pipeline/shader/spirv.h>
#include <rex/graphics/pipeline/shader/spirv_translator.h>
#include <rex/graphics/vulkan/pipeline_cache.h>
#include <rex/string/buffer.h>

#include <SPIRV/GLSL.std.450.h>
#include <xxhash.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

REXCVAR_DECLARE(bool, fh1_dirt_seam_fix);

#define CHECK(x)                                                                 \
  do {                                                                           \
    if (!(x)) {                                                                  \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

using namespace rex::graphics;

namespace {

// ---- Microcode -------------------------------------------------------------------------------

// The control flow word pair of one exec_end (or cond_exec_pred_end) of `count` instructions at
// address 1 (the first instruction after the control flow), `fetch_mask` saying which are
// fetches; the second control flow instruction of the pair is a nop.
void ExecEnd(uint32_t count, uint32_t fetch_mask, uint32_t* dwords, bool predicated = false) {
  uint32_t sequence = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (fetch_mask & (1u << i))
      sequence |= 1u << (2 * i);
  }
  dwords[0] = 1u | (count << 12) | (sequence << 16);
  dwords[1] = predicated ? (uint32_t(ucode::ControlFlowOpcode::kCondExecPredEnd) << 12) |
                               (1u << 10)  // condition true
                         : uint32_t(ucode::ControlFlowOpcode::kExecEnd) << 12;
  dwords[2] = 0;
}

// A vector ALU operation on temporary registers, full write mask to r<dest>, the scalar half
// doing nothing (retain_prev writing nothing).
void VectorAlu(ucode::AluVectorOpcode opcode, uint32_t dest, uint32_t src1, uint32_t src2,
               uint32_t src3, uint32_t* dwords) {
  dwords[0] = dest | (0xFu << 16) | (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26);
  dwords[1] = 0;  // Identity swizzles, no negation, not predicated.
  dwords[2] = src3 | (src2 << 8) | (src1 << 16) | (uint32_t(opcode) << 24) | (1u << 29) |
              (1u << 30) | (1u << 31);
}

// A scalar ALU operation on r<src>, writing r<dest>.x, the vector half doing nothing (max
// writing nothing).
void ScalarAlu(ucode::AluScalarOpcode opcode, uint32_t dest, uint32_t src, uint32_t* dwords) {
  dwords[0] = (dest << 8) | (0x1u << 20) | (uint32_t(opcode) << 26);
  dwords[1] = 0;
  dwords[2] =
      src | (uint32_t(ucode::AluVectorOpcode::kMax) << 24) | (1u << 29) | (1u << 30) | (1u << 31);
}

// tfetch2D r1, r0.xy, tf<fetch_constant> with the LOD computed from the coordinates'
// derivatives, optionally predicated (on the predicate being true).
void TextureFetch2D(uint32_t fetch_constant, bool predicated, uint32_t* dwords) {
  dwords[0] = uint32_t(ucode::FetchOpcode::kTextureFetch) | (0u << 5) | (1u << 12) |
              (fetch_constant << 20) | (0x24u << 26);
  dwords[1] = 0x688u | (3u << 12) | (3u << 14) | (3u << 16) | (7u << 18) | (3u << 24) | (3u << 26) |
              (1u << 28) | (predicated ? 1u << 31 : 0u);
  dwords[2] = (uint32_t(xenos::FetchOpDimension::k2D) << 14) | (predicated ? 1u << 31 : 0u);
}

struct Program {
  const char* name;
  xenos::ShaderType type;
  std::vector<uint32_t> ucode;
};

// A pair of control flow instructions (two 48-bit instructions in three dwords), each given as
// its 32-bit and 16-bit words.
void ControlFlowPair(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1, uint32_t* dwords) {
  dwords[0] = a0;
  dwords[1] = (a1 & 0xFFFF) | (b0 << 16);
  dwords[2] = (b0 >> 16) | (b1 << 16);
}

uint32_t ExecWord0(uint32_t address, uint32_t count, uint32_t fetch_mask) {
  uint32_t sequence = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (fetch_mask & (1u << i))
      sequence |= 1u << (2 * i);
  }
  return address | (count << 12) | (sequence << 16);
}

uint32_t ControlFlowWord1(ucode::ControlFlowOpcode opcode) {
  return uint32_t(opcode) << 12;
}

// Programs where a switch must leave the SPIR-V as it is (no goldens of their own: compared
// with their own translation with the switches off).
std::vector<Program> GuardPrograms() {
  using ucode::ControlFlowOpcode;
  std::vector<Program> programs;
  const auto kPixel = xenos::ShaderType::kPixel;
  {
    // jmp 1 (unconditional) / exece: tfetch2D, the jump's target. A program with a jump, a call
    // or a loop anywhere keeps explicit gradients.
    std::vector<uint32_t> ucode(6);
    ControlFlowPair(1u | (1u << 13), ControlFlowWord1(ControlFlowOpcode::kCondJmp),
                    ExecWord0(1, 1, 1), ControlFlowWord1(ControlFlowOpcode::kExecEnd),
                    ucode.data());
    TextureFetch2D(3, false, ucode.data() + 3);
    programs.push_back({"ps jmp, tfetch2D", kPixel, ucode});
  }
  {
    // loop i0 / exec: tfetch2D / endloop i0 / exece: mul r0, r1, r2.
    std::vector<uint32_t> ucode(12);
    ControlFlowPair(3u, ControlFlowWord1(ControlFlowOpcode::kLoopStart), ExecWord0(2, 1, 1),
                    ControlFlowWord1(ControlFlowOpcode::kExec), ucode.data());
    ControlFlowPair(1u, ControlFlowWord1(ControlFlowOpcode::kLoopEnd), ExecWord0(3, 1, 0),
                    ControlFlowWord1(ControlFlowOpcode::kExecEnd), ucode.data() + 3);
    TextureFetch2D(3, false, ucode.data() + 6);
    VectorAlu(ucode::AluVectorOpcode::kMul, 0, 1, 2, 0, ucode.data() + 9);
    programs.push_back({"ps loop with tfetch2D", kPixel, ucode});
  }
  {
    // exece: mul oDepth.x, r1, r2 (and a fetch-free shader otherwise). Depth must match
    // between passes, so its multiplies keep the rule.
    std::vector<uint32_t> ucode(6);
    ExecEnd(1, 0, ucode.data());
    VectorAlu(ucode::AluVectorOpcode::kMul, 0, 1, 2, 0, ucode.data() + 3);
    ucode[3] = uint32_t(ucode::ExportRegister::kPSDepth) | (1u << 15) | (0x1u << 16) |
               (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26);
    programs.push_back({"ps mul oDepth.x, r1, r2", kPixel, ucode});
  }
  return programs;
}

std::vector<Program> Programs() {
  std::vector<Program> programs;
  auto one = [&](const char* name, xenos::ShaderType type, auto instruction, bool fetch,
                 bool predicated_exec = false) {
    std::vector<uint32_t> ucode(6);
    ExecEnd(1, fetch ? 1u : 0u, ucode.data(), predicated_exec);
    instruction(ucode.data() + 3);
    programs.push_back({name, type, ucode});
  };
  const auto kPixel = xenos::ShaderType::kPixel;
  const auto kVertex = xenos::ShaderType::kVertex;
  one(
      "ps mul r0, r1, r2", kPixel,
      [](uint32_t* d) { VectorAlu(ucode::AluVectorOpcode::kMul, 0, 1, 2, 0, d); }, false);
  one(
      "ps mad r0, r1, r2, r3", kPixel,
      [](uint32_t* d) { VectorAlu(ucode::AluVectorOpcode::kMad, 0, 1, 2, 3, d); }, false);
  one(
      "ps muls r0.x, r1", kPixel,
      [](uint32_t* d) { ScalarAlu(ucode::AluScalarOpcode::kMuls, 0, 1, d); }, false);
  one(
      "ps dp4 r0, r1, r2", kPixel,
      [](uint32_t* d) { VectorAlu(ucode::AluVectorOpcode::kDp4, 0, 1, 2, 0, d); }, false);
  one("ps tfetch2D", kPixel, [](uint32_t* d) { TextureFetch2D(3, false, d); }, true);
  one("ps tfetch2D tf13", kPixel, [](uint32_t* d) { TextureFetch2D(13, false, d); }, true);
  one("ps predicated tfetch2D", kPixel, [](uint32_t* d) { TextureFetch2D(3, true, d); }, true);
  one(
      "ps tfetch2D in a predicated exec", kPixel, [](uint32_t* d) { TextureFetch2D(3, false, d); },
      true, true);
  one(
      "vs mul r0, r1, r2", kVertex,
      [](uint32_t* d) { VectorAlu(ucode::AluVectorOpcode::kMul, 0, 1, 2, 0, d); }, false);
  one("vs tfetch2D", kVertex, [](uint32_t* d) { TextureFetch2D(3, false, d); }, true);
  return programs;
}

// ---- Translation -----------------------------------------------------------------------------

SpirvShaderTranslator::Features BaseFeatures() {
  // As rexglue-shaders' default: a Vulkan 1.2 desktop GPU on the framebuffer path.
  SpirvShaderTranslator::Features features(true);
  features.fragment_shader_sample_interlock = false;
  return features;
}

std::unique_ptr<SpirvShaderTranslator> MakeTranslator(const SpirvShaderTranslator::Features& f,
                                                      bool fragment_shader_interlock = false) {
  return std::make_unique<SpirvShaderTranslator>(f, true, true, fragment_shader_interlock);
}

uint64_t DefaultModification(const SpirvShaderTranslator& translator, xenos::ShaderType type) {
  return type == xenos::ShaderType::kPixel ? translator.GetDefaultPixelShaderModification(4)
                                           : translator.GetDefaultVertexShaderModification(4);
}

std::vector<uint32_t> Translate(SpirvShaderTranslator& translator, const Program& program,
                                uint64_t modification) {
  SpirvShader shader(program.type, XXH3_64bits(program.ucode.data(), program.ucode.size() * 4),
                     program.ucode.data(), program.ucode.size(), std::endian::native);
  rex::string::StringBuffer disassembly;
  shader.AnalyzeUcode(disassembly);
  CHECK(shader.is_ucode_analyzed());
  Shader::Translation* translation = shader.GetOrCreateTranslation(modification);
  CHECK(translator.TranslateAnalyzedShader(*translation));
  const std::vector<uint8_t>& bytes = translation->translated_binary();
  CHECK(!bytes.empty() && bytes.size() % 4 == 0);
  std::vector<uint32_t> words(bytes.size() / 4);
  std::memcpy(words.data(), bytes.data(), bytes.size());
  return words;
}

uint64_t Hash(const std::vector<uint32_t>& words) {
  return XXH3_64bits(words.data(), words.size() * 4);
}

// What the translator gave before the switches existed (ReIGlue 488c545), for Programs() in
// order with BaseFeatures(): the SPIR-V's XXH3, and the default modification.
struct Golden {
  uint64_t spirv_hash;
  uint64_t modification;
};
constexpr Golden kGolden[] = {
    {UINT64_C(0xD59C762A6E06FF8F), UINT64_C(0x0000000400000000)},  // ps mul r0, r1, r2
    {UINT64_C(0xB74F296F44D140F4), UINT64_C(0x0000000400000000)},  // ps mad r0, r1, r2, r3
    {UINT64_C(0x297A0B122900CFDC), UINT64_C(0x0000000400000000)},  // ps muls r0.x, r1
    {UINT64_C(0x7EF83573EAABCC66), UINT64_C(0x0000000400000000)},  // ps dp4 r0, r1, r2
    {UINT64_C(0xB78BEC31A1022E0A), UINT64_C(0x0000000400000000)},  // ps tfetch2D
    {UINT64_C(0x32BBB25B45C4D90D), UINT64_C(0x0000000400000000)},  // ps tfetch2D tf13
    {UINT64_C(0x05EAF1733A8548DF), UINT64_C(0x0000000400000000)},  // ps predicated tfetch2D
    {UINT64_C(0xFE9FC68C54E3E939),
     UINT64_C(0x0000000400000000)},  // ps tfetch2D in a predicated exec
    {UINT64_C(0xBC52883E0829BD78), UINT64_C(0x0000000000080000)},  // vs mul r0, r1, r2
    {UINT64_C(0xD9D8658833D78764), UINT64_C(0x0000000000080000)},  // vs tfetch2D
};
constexpr const char* kGoldenConfiguration =
    "spirv_version=0x10500 max_storage_buffer_range=4294967295 full_draw_index_uint32=1 "
    "vertex_pipeline_stores_and_atomics=1 fragment_stores_and_atomics=1 clip_distance=1 "
    "cull_distance=1 image_view_format_swizzle=1 signed_zero_inf_nan_preserve_float32=1 "
    "denorm_flush_to_zero_float32=1 rounding_mode_rte_float32=1 "
    "fragment_shader_sample_interlock=0 demote_to_helper_invocation=1 sample_rate_shading=1 "
    "implicit_cube_lod=0 fh1_native_viewport=0 pixel_shader_contraction=0 "
    "native_2x_msaa_with_attachments=1 native_2x_msaa_no_attachments=1 "
    "edram_fragment_shader_interlock=0 draw_resolution_scale_x=1 draw_resolution_scale_y=1 "
    "raster_scale_x=1 raster_scale_y=1 fh1_dirt_seam_fix=1 modification_version=0x20261018";
// The same with pixel_shader_contraction (macOS), without and with fragment shader interlock
// (ReIGlue 488c545): the contraction the switches must leave as it was, in the shader and in the
// interlock depth test.
constexpr Golden kGoldenContraction[] = {
    {UINT64_C(0xB41909A653FFD3D6), UINT64_C(0x0002000400000000)},  // ps mul r0, r1, r2
    {UINT64_C(0xE8E2973B768810CC), UINT64_C(0x0002000400000000)},  // ps mad r0, r1, r2, r3
    {UINT64_C(0xD857C62EDB5BBD90), UINT64_C(0x0002000400000000)},  // ps muls r0.x, r1
    {UINT64_C(0x7D08AC679966F33E), UINT64_C(0x0002000400000000)},  // ps dp4 r0, r1, r2
    {UINT64_C(0x90E0CE2C7E936D15), UINT64_C(0x0002000400000000)},  // ps tfetch2D
    {UINT64_C(0x7CF0DF4540002084), UINT64_C(0x0002000400000000)},  // ps tfetch2D tf13
    {UINT64_C(0x6C9D6BBBD137290D), UINT64_C(0x0002000400000000)},  // ps predicated tfetch2D
    {UINT64_C(0x50EF2CB337C253F3),
     UINT64_C(0x0002000400000000)},  // ps tfetch2D in a predicated exec
    {UINT64_C(0xBC52883E0829BD78), UINT64_C(0x0000000000080000)},  // vs mul r0, r1, r2
    {UINT64_C(0xD9D8658833D78764), UINT64_C(0x0000000000080000)},  // vs tfetch2D
};
constexpr Golden kGoldenContractionInterlock[] = {
    {UINT64_C(0x044E05E1D4B8622B), UINT64_C(0x0002000400000000)},  // ps mul r0, r1, r2
    {UINT64_C(0xFB3D52F8A50C8F4C), UINT64_C(0x0002000400000000)},  // ps mad r0, r1, r2, r3
    {UINT64_C(0x482613F188BAC8D1), UINT64_C(0x0002000400000000)},  // ps muls r0.x, r1
    {UINT64_C(0x318E0A3D49166E3E), UINT64_C(0x0002000400000000)},  // ps dp4 r0, r1, r2
    {UINT64_C(0x7B0F2040FB2191EE), UINT64_C(0x0002000400000000)},  // ps tfetch2D
    {UINT64_C(0x1C85579CF2D7EE71), UINT64_C(0x0002000400000000)},  // ps tfetch2D tf13
    {UINT64_C(0x94637424670392FF), UINT64_C(0x0002000400000000)},  // ps predicated tfetch2D
    {UINT64_C(0xA5488D79B6E01F0A),
     UINT64_C(0x0002000400000000)},  // ps tfetch2D in a predicated exec
    {UINT64_C(0xBC52883E0829BD78), UINT64_C(0x0000000000080000)},  // vs mul r0, r1, r2
    {UINT64_C(0xD9D8658833D78764), UINT64_C(0x0000000000080000)},  // vs tfetch2D
};

// ---- SPIR-V reading --------------------------------------------------------------------------

struct Instruction {
  uint32_t opcode;
  std::vector<uint32_t> words;  // Including the first (count and opcode).
};

std::vector<Instruction> Instructions(const std::vector<uint32_t>& spirv) {
  std::vector<Instruction> out;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t count = spirv[i] >> 16;
    CHECK(count && i + count <= spirv.size());
    out.push_back(
        {spirv[i] & 0xFFFF, std::vector<uint32_t>(spirv.begin() + i, spirv.begin() + i + count)});
    i += count;
  }
  return out;
}

size_t CountOpcode(const std::vector<uint32_t>& spirv, spv::Op opcode) {
  size_t n = 0;
  for (const Instruction& instruction : Instructions(spirv))
    n += instruction.opcode == opcode;
  return n;
}

// GLSL.std.450 extended instructions of one kind.
size_t CountGlsl(const std::vector<uint32_t>& spirv, uint32_t instruction_number) {
  size_t n = 0;
  for (const Instruction& instruction : Instructions(spirv)) {
    n += instruction.opcode == spv::OpExtInst && instruction.words.size() > 4 &&
         instruction.words[4] == instruction_number;
  }
  return n;
}

// The SpecId decorations, and the default values of the specialization constants they decorate.
std::map<uint32_t, uint32_t> SpecConstants(const std::vector<uint32_t>& spirv) {
  std::map<uint32_t, uint32_t> spec_id_of, defaults;
  const std::vector<Instruction> instructions = Instructions(spirv);
  for (const Instruction& instruction : instructions) {
    if (instruction.opcode == spv::OpDecorate && instruction.words.size() == 4 &&
        instruction.words[2] == spv::DecorationSpecId) {
      spec_id_of[instruction.words[1]] = instruction.words[3];
    }
  }
  for (const Instruction& instruction : instructions) {
    if (instruction.opcode == spv::OpSpecConstant) {
      CHECK(instruction.words.size() == 4);
      CHECK(spec_id_of.count(instruction.words[2]));
      defaults[spec_id_of[instruction.words[2]]] = instruction.words[3];
    }
  }
  CHECK(defaults.size() == spec_id_of.size());
  return defaults;
}

// Whether an OpFMul result is decorated NoContraction.
bool FMulsAllNoContraction(const std::vector<uint32_t>& spirv, bool* any_fmul) {
  std::map<uint32_t, bool> no_contraction;
  const std::vector<Instruction> instructions = Instructions(spirv);
  for (const Instruction& instruction : instructions) {
    if (instruction.opcode == spv::OpDecorate && instruction.words.size() == 3 &&
        instruction.words[2] == spv::DecorationNoContraction) {
      no_contraction[instruction.words[1]] = true;
    }
  }
  bool all = true;
  *any_fmul = false;
  for (const Instruction& instruction : instructions) {
    if (instruction.opcode == spv::OpFMul) {
      *any_fmul = true;
      all = all && no_contraction.count(instruction.words[2]);
    }
  }
  return all;
}

// Export RT0 so the interlock epilogue actually runs the alpha tests. Follow their masks
// through the optional branches to the color and deferred depth/stencil sample checks.
void CheckInterlockAlphaToMask(bool demote, bool writes_depth) {
  Program program{"ps export oC0", xenos::ShaderType::kPixel, {}};
  program.ucode.resize(writes_depth ? 9 : 6);
  ExecEnd(writes_depth ? 2 : 1, 0, program.ucode.data());
  VectorAlu(ucode::AluVectorOpcode::kMax, uint32_t(ucode::ExportRegister::kPSColor0), 1, 1, 0,
            program.ucode.data() + 3);
  program.ucode[3] |= 1u << 15;  // Export.
  if (writes_depth) {
    VectorAlu(ucode::AluVectorOpcode::kMax, uint32_t(ucode::ExportRegister::kPSDepth), 2, 2, 0,
              program.ucode.data() + 6);
    program.ucode[6] = (program.ucode[6] & ~(0xFu << 16)) | (1u << 15) | (1u << 16);
  }
  auto features = BaseFeatures();
  features.fragment_shader_sample_interlock = true;
  features.demote_to_helper_invocation = demote;
  SpirvShaderTranslator translator(features, false, false, true);
  const auto instructions =
      Instructions(Translate(translator, program, DefaultModification(translator, program.type)));
  std::map<uint32_t, const Instruction*> defs;
  auto constant = [&](uint32_t id) {
    const Instruction& value = *defs.at(id);
    CHECK(value.opcode == spv::OpConstant && value.words.size() == 4);
    return value.words[3];
  };
  uint32_t mask = 0, checked = 0, original = 0, sample_bits = 0;
  uint32_t merges = 0;
  bool began = false, helper_checked = false;
  for (const Instruction& instruction : instructions) {
    const auto& w = instruction.words;
    bool result = false, type = false;
    spv::HasResultAndType(spv::Op(instruction.opcode), &result, &type);
    if (result && type)
      defs[w[2]] = &instruction;
    if (instruction.opcode == spv::OpBeginInvocationInterlockEXT)
      began = true;
    // The 1x, 2x and 4x branches each end in a selection on an alpha threshold.
    if (!mask && instruction.opcode == spv::OpPhi && w.size() == 9 && defs.count(w[3]) &&
        defs.at(w[3])->opcode == spv::OpSelect) {
      const auto& first = defs.at(w[3])->words;
      CHECK(defs.at(first[3])->opcode == spv::OpFOrdGreaterThanEqual);
      CHECK(defs.at(w[5])->opcode == spv::OpSelect && defs.at(w[7])->opcode == spv::OpSelect);
      mask = w[2];
      checked = original = first[4];
      if (!demote) {
        // Alpha test disabled ("always") must retain the incoming mask.
        CHECK(defs.at(checked)->opcode == spv::OpPhi);
        const auto& test = defs.at(checked)->words;
        CHECK(test.size() == 7 && defs.at(test[3])->opcode == spv::OpSelect);
        original = test[5];
        const auto& select = defs.at(test[3])->words;
        CHECK(select[4] == original && constant(select[5]) == 0);
      }
    }
    if (!mask)
      continue;
    if (instruction.opcode == spv::OpPhi && w.size() == 7 && w[3] == mask) {
      // Coverage off retains the alpha test result. RT0 unwritten retains the original.
      CHECK(w[5] == (merges ? original : checked));
      ++merges;
      mask = w[2];
    }
    if (instruction.opcode == spv::OpSelect &&
        defs.at(w[3])->opcode == spv::OpIsHelperInvocationEXT) {
      CHECK(demote && w[5] == mask && constant(w[4]) == 0);
      helper_checked = true;
      mask = w[2];
    }
    // Even a zero mask must enter the interlock before skipping late depth and color.
    if (instruction.opcode == spv::OpBranchConditional)
      CHECK(began);
    if (!writes_depth && instruction.opcode == spv::OpBitwiseAnd && w[3] == mask) {
      uint32_t bit = constant(w[4]);
      if (std::has_single_bit(bit))
        sample_bits |= bit;
    }
    if (sample_bits == 0xFF ||
        (writes_depth && instruction.opcode == spv::OpINotEqual && w[3] == mask)) {
      CHECK(began && merges == 2 && helper_checked == demote);
      return;
    }
  }
  CHECK(false);  // No sample checks fed by alpha to coverage.
}

// The float additions, subtractions and multiplications computed from the fragment's depth
// (gl_FragCoord.z), and whether each is decorated NoContraction.
std::vector<bool> DepthArithmeticNoContraction(const std::vector<uint32_t>& spirv) {
  const std::vector<Instruction> instructions = Instructions(spirv);
  uint32_t frag_coord = 0;
  std::map<uint32_t, bool> no_contraction;
  std::map<uint32_t, uint32_t> int_constants;
  std::map<uint32_t, bool> int_types;
  for (const Instruction& instruction : instructions) {
    const std::vector<uint32_t>& w = instruction.words;
    if (instruction.opcode == spv::OpDecorate && w.size() == 4 && w[2] == spv::DecorationBuiltIn &&
        w[3] == spv::BuiltInFragCoord) {
      frag_coord = w[1];
    }
    if (instruction.opcode == spv::OpDecorate && w.size() == 3 &&
        w[2] == spv::DecorationNoContraction) {
      no_contraction[w[1]] = true;
    }
    if (instruction.opcode == spv::OpTypeInt)
      int_types[w[1]] = true;
    if (instruction.opcode == spv::OpConstant && w.size() == 4 && int_types.count(w[1]))
      int_constants[w[2]] = w[3];
  }
  CHECK(frag_coord != 0);
  std::map<uint32_t, bool> from_depth;
  std::vector<bool> result;
  for (const Instruction& instruction : instructions) {
    const std::vector<uint32_t>& w = instruction.words;
    bool has_result = false, has_type = false;
    spv::HasResultAndType(spv::Op(instruction.opcode), &has_result, &has_type);
    if (!has_result || !has_type || w.size() < 4)
      continue;
    bool depth = false;
    if (instruction.opcode == spv::OpAccessChain) {
      // gl_FragCoord.z itself.
      depth = w[3] == frag_coord && w.size() == 5 && int_constants.count(w[4]) &&
              int_constants[w[4]] == 2;
    } else {
      // Id operands only (not the extended instruction set and number, nor literal indices).
      size_t first = 3, last = w.size();
      if (instruction.opcode == spv::OpExtInst)
        first = 5;
      if (instruction.opcode == spv::OpCompositeExtract)
        last = 4;
      if (instruction.opcode == spv::OpVectorShuffle ||
          instruction.opcode == spv::OpCompositeInsert)
        last = 5;
      for (size_t i = first; i < last; ++i)
        depth = depth || from_depth.count(w[i]);
    }
    if (!depth)
      continue;
    from_depth[w[2]] = true;
    if (instruction.opcode == spv::OpFAdd || instruction.opcode == spv::OpFSub ||
        instruction.opcode == spv::OpFMul || instruction.opcode == spv::OpVectorTimesScalar) {
      result.push_back(no_contraction.count(w[2]) != 0);
    }
  }
  return result;
}

// Interlock runs guest 2x at host 4x without attachments. The golden configurations use
// native 2x, so translate the fallback too and evaluate its mask for every host coverage.
void CheckInterlock2xAs4x(const Program& program) {
  auto features = BaseFeatures();
  features.fragment_shader_sample_interlock = true;
  SpirvShaderTranslator translator(features, false, false, true);
  const auto instructions =
      Instructions(Translate(translator, program, DefaultModification(translator, program.type)));
  std::map<uint32_t, uint32_t> constants;
  std::map<uint32_t, const Instruction*> fields;
  uint32_t block_2x = 0;
  for (const Instruction& instruction : instructions) {
    const auto& w = instruction.words;
    if (instruction.opcode == spv::OpConstant && w.size() == 4)
      constants[w[2]] = w[3];
    if (instruction.opcode == spv::OpBitFieldInsert ||
        instruction.opcode == spv::OpBitFieldUExtract)
      fields[w[2]] = &instruction;
    if (instruction.opcode == spv::OpSwitch && w.size() == 7 &&
        w[3] == uint32_t(xenos::MsaaSamples::k2X) && w[5] == uint32_t(xenos::MsaaSamples::k4X))
      block_2x = w[4];
    // The merge takes the unchanged input for 1x, then the 2x and 4x masks.
    if (instruction.opcode != spv::OpPhi || w.size() != 9 || w[6] != block_2x)
      continue;
    const Instruction& insert = *fields.at(w[5]);
    CHECK(insert.opcode == spv::OpBitFieldInsert && insert.words[3] == w[3]);
    const Instruction& extract = *fields.at(insert.words[4]);
    CHECK(extract.opcode == spv::OpBitFieldUExtract && extract.words[3] == w[3]);
    CHECK(constants.at(extract.words[5]) == 1);
    CHECK(constants.at(insert.words[5]) == 1 && constants.at(insert.words[6]) == 31);
    const uint32_t offset = constants.at(extract.words[4]);
    CHECK(offset < 4);
    // Only the top-left and bottom-right host samples (0 and 3) count.
    constexpr uint32_t expected[] = {0, 1, 0, 1, 0, 1, 0, 1, 2, 3, 2, 3, 2, 3, 2, 3};
    for (uint32_t mask = 0; mask < std::size(expected); ++mask) {
      const uint32_t second = (mask >> offset) & 1;
      CHECK(((mask & 1) | (second << 1)) == expected[mask]);
    }
    return;
  }
  CHECK(false);  // No coverage merge.
}

// ---- Evaluating a product --------------------------------------------------------------------

// A float or bool vector (1 to 4 lanes).
struct Value {
  std::vector<float> f;
  std::vector<bool> b;
  size_t size() const { return f.empty() ? b.size() : f.size(); }
};

// Evaluates the value the program stores after its (first) OpFMul, with the multiplicands and,
// for a multiply-add, the addend given: the SPIR-V the translator wrote, between the operands
// it loaded and the register it stores, run on the CPU with IEEE float arithmetic. Handles the
// instructions the multiply rule and fast pixel math write there.
class ProductEvaluator {
 public:
  explicit ProductEvaluator(const std::vector<uint32_t>& spirv)
      : instructions_(Instructions(spirv)) {
    for (size_t i = 0; i < instructions_.size(); ++i) {
      const Instruction& instruction = instructions_[i];
      if (HasResult(instruction.opcode))
        definitions_[instruction.words[2]] = i;
      if (instruction.opcode == spv::OpFMul && fmul_ == SIZE_MAX)
        fmul_ = i;
    }
    CHECK(fmul_ != SIZE_MAX);
    multiplicands_[0] = instructions_[fmul_].words[3];
    multiplicands_[1] = instructions_[fmul_].words[4];
    const uint32_t fmul_id = instructions_[fmul_].words[2];
    // The register store of the result.
    for (size_t i = fmul_ + 1; i < instructions_.size() && stored_ == 0; ++i) {
      if (instructions_[i].opcode == spv::OpStore &&
          DependsOn(instructions_[i].words[2], fmul_id)) {
        stored_ = instructions_[i].words[2];
      }
      // A multiply-add's addend: the FAdd operand that is not the product.
      if (instructions_[i].opcode == spv::OpFAdd && !addend_) {
        const uint32_t x = instructions_[i].words[3], y = instructions_[i].words[4];
        if (DependsOn(x, fmul_id) != DependsOn(y, fmul_id))
          addend_ = DependsOn(x, fmul_id) ? y : x;
      }
    }
    CHECK(stored_ != 0);
  }

  bool has_addend() const { return addend_ != 0; }

  Value Evaluate(const Value& a, const Value& b, const Value& c) {
    cache_.clear();
    cache_[multiplicands_[0]] = a;
    cache_[multiplicands_[1]] = b;
    if (addend_)
      cache_[addend_] = c;
    return Get(stored_);
  }

 private:
  static bool HasResult(uint32_t opcode) {
    switch (opcode) {
      case spv::OpConstant:
      case spv::OpConstantComposite:
      case spv::OpConstantTrue:
      case spv::OpConstantFalse:
      case spv::OpConstantNull:
      case spv::OpSpecConstant:
      case spv::OpExtInst:
      case spv::OpFMul:
      case spv::OpFAdd:
      case spv::OpFNegate:
      case spv::OpFOrdEqual:
      case spv::OpIsNan:
      case spv::OpSelect:
      case spv::OpCompositeExtract:
      case spv::OpCompositeInsert:
      case spv::OpCompositeConstruct:
      case spv::OpVectorShuffle:
      case spv::OpLoad:
      case spv::OpAccessChain:
      case spv::OpCopyObject:
        return true;
      default:
        return false;
    }
  }

  bool DependsOn(uint32_t id, uint32_t target) {
    if (id == target)
      return true;
    auto it = definitions_.find(id);
    if (it == definitions_.end())
      return false;
    const Instruction& instruction = instructions_[it->second];
    if (instruction.opcode == spv::OpLoad || instruction.opcode == spv::OpAccessChain)
      return false;
    size_t first = 3;
    if (instruction.opcode == spv::OpExtInst)
      first = 5;
    for (size_t i = first; i < instruction.words.size(); ++i) {
      if (DependsOn(instruction.words[i], target))
        return true;
    }
    return false;
  }

  static Value Lanes(const Value& v, size_t n) {  // A scalar used with a vector.
    if (v.size() == n)
      return v;
    CHECK(v.size() == 1);
    Value r;
    if (!v.f.empty())
      r.f.assign(n, v.f[0]);
    if (!v.b.empty())
      r.b.assign(n, v.b[0]);
    return r;
  }

  Value Get(uint32_t id) {
    if (auto it = cache_.find(id); it != cache_.end())
      return it->second;
    auto def = definitions_.find(id);
    CHECK(def != definitions_.end());
    const Instruction& in = instructions_[def->second];
    const std::vector<uint32_t>& w = in.words;
    Value r;
    switch (in.opcode) {
      case spv::OpConstant:
        r.f.push_back(std::bit_cast<float>(w[3]));
        break;
      case spv::OpConstantComposite:
      case spv::OpCompositeConstruct:
        for (size_t i = 3; i < w.size(); ++i) {
          const Value part = Get(w[i]);
          r.f.insert(r.f.end(), part.f.begin(), part.f.end());
          r.b.insert(r.b.end(), part.b.begin(), part.b.end());
        }
        break;
      case spv::OpFMul:
      case spv::OpFAdd: {
        const Value x = Get(w[3]), y = Get(w[4]);
        CHECK(x.f.size() == y.f.size());
        for (size_t i = 0; i < x.f.size(); ++i) {
          volatile float xv = x.f[i], yv = y.f[i];
          r.f.push_back(in.opcode == spv::OpFMul ? xv * yv : xv + yv);
        }
      } break;
      case spv::OpFNegate:
        for (float v : Get(w[3]).f)
          r.f.push_back(-v);
        break;
      case spv::OpExtInst: {
        if (w[4] == GLSLstd450FAbs) {
          for (float v : Get(w[5]).f)
            r.f.push_back(std::fabs(v));
        } else if (w[4] == GLSLstd450NMin) {
          const Value x = Get(w[5]), y = Get(w[6]);
          for (size_t i = 0; i < x.f.size(); ++i) {
            // NMin: the other operand if one is NaN.
            r.f.push_back(std::isnan(x.f[i])   ? y.f[i]
                          : std::isnan(y.f[i]) ? x.f[i]
                                               : std::fmin(x.f[i], y.f[i]));
          }
        } else {
          std::fprintf(stderr, "evaluator: GLSL.std.450 instruction %u\n", w[4]);
          CHECK(false);
        }
      } break;
      case spv::OpFOrdEqual: {
        const Value x = Get(w[3]), y = Get(w[4]);
        for (size_t i = 0; i < x.f.size(); ++i)
          r.b.push_back(x.f[i] == y.f[i]);
      } break;
      case spv::OpIsNan:
        for (float v : Get(w[3]).f)
          r.b.push_back(std::isnan(v));
        break;
      case spv::OpSelect: {
        const Value t = Get(w[4]), f = Get(w[5]);
        const Value c = Lanes(Get(w[3]), t.size());
        for (size_t i = 0; i < t.size(); ++i)
          r.f.push_back(c.b[i] ? t.f[i] : f.f[i]);
      } break;
      case spv::OpCompositeExtract: {
        const Value v = Get(w[3]);
        CHECK(w.size() == 5);
        r.f.push_back(v.f[w[4]]);
      } break;
      case spv::OpCompositeInsert: {
        r = Get(w[4]);
        CHECK(w.size() == 6);
        r.f[w[5]] = Get(w[3]).f[0];
      } break;
      case spv::OpVectorShuffle: {
        const Value x = Get(w[3]), y = Get(w[4]);
        for (size_t i = 5; i < w.size(); ++i) {
          r.f.push_back(w[i] < x.f.size() ? x.f[w[i]] : y.f[w[i] - x.f.size()]);
        }
      } break;
      case spv::OpCopyObject:
        r = Get(w[3]);
        break;
      default:
        std::fprintf(stderr, "evaluator: opcode %u (id %u)\n", in.opcode, id);
        CHECK(false);
    }
    cache_[id] = r;
    return r;
  }

  std::vector<Instruction> instructions_;
  std::map<uint32_t, size_t> definitions_;
  size_t fmul_ = SIZE_MAX;
  uint32_t multiplicands_[2] = {};
  uint32_t addend_ = 0;
  uint32_t stored_ = 0;
  std::map<uint32_t, Value> cache_;
};

const float kInf = std::numeric_limits<float>::infinity();
const float kNaN = std::numeric_limits<float>::quiet_NaN();

bool Same(float x, float y) {  // Bit for bit, but any NaN is a NaN.
  return (std::isnan(x) && std::isnan(y)) ||
         std::bit_cast<uint32_t>(x) == std::bit_cast<uint32_t>(y);
}

// One case of a product: a * b (+ c), what the console's rule gives (the switch off) and what
// fast pixel math gives (the rule only where the plain result is NaN).
struct ProductCase {
  const char* name;
  float a, b, c;
  float rule, fast;
};

void CheckProducts(const char* program, const std::vector<uint32_t>& off,
                   const std::vector<uint32_t>& on, const std::vector<ProductCase>& cases,
                   size_t lanes) {
  ProductEvaluator off_eval(off), on_eval(on);
  CHECK(off_eval.has_addend() == on_eval.has_addend());
  for (size_t first = 0; first < cases.size(); first += lanes) {
    Value a, b, c;
    for (size_t i = 0; i < lanes; ++i) {
      const ProductCase& k = cases[std::min(first + i, cases.size() - 1)];
      a.f.push_back(k.a);
      b.f.push_back(k.b);
      c.f.push_back(k.c);
    }
    const Value r_off = off_eval.Evaluate(a, b, c), r_on = on_eval.Evaluate(a, b, c);
    CHECK(r_off.f.size() == lanes && r_on.f.size() == lanes);
    for (size_t i = 0; i < lanes && first + i < cases.size(); ++i) {
      const ProductCase& k = cases[first + i];
      if (!Same(r_off.f[i], k.rule) || !Same(r_on.f[i], k.fast)) {
        std::fprintf(stderr, "%s, %s: off %g (want %g), fast pixel math %g (want %g)\n", program,
                     k.name, r_off.f[i], k.rule, r_on.f[i], k.fast);
        CHECK(false);
      }
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  REXCVAR_SET(fh1_dirt_seam_fix, true);
  const bool print_golden = argc > 1 && std::strcmp(argv[1], "--print-golden") == 0;
  const std::vector<Program> programs = Programs();
  CHECK(print_golden || std::size(kGolden) == programs.size());
  auto index_of = [&](const char* name) {
    for (size_t i = 0; i < programs.size(); ++i) {
      if (std::strcmp(programs[i].name, name) == 0)
        return i;
    }
    CHECK(false);
    return size_t(0);
  };

  // (a) Every switch off: byte for byte what the translator gave before, and the same keys.
  auto off_translator = MakeTranslator(BaseFeatures());
  std::vector<std::vector<uint32_t>> off(programs.size());
  for (size_t i = 0; i < programs.size(); ++i) {
    const uint64_t modification = DefaultModification(*off_translator, programs[i].type);
    off[i] = Translate(*off_translator, programs[i], modification);
    if (const char* dump = std::getenv("SHADER_SWITCHES_DUMP")) {
      // Testing aid: the switch-off SPIR-V of each program, numbered.
      const std::string path = std::string(dump) + "/" + std::to_string(i) + ".spv";
      if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(off[i].data(), 4, off[i].size(), f);
        std::fclose(f);
      }
    }
    if (print_golden) {
      std::printf("    {UINT64_C(0x%016llX), UINT64_C(0x%016llX)},  // %s\n",
                  (unsigned long long)Hash(off[i]), (unsigned long long)modification,
                  programs[i].name);
      continue;
    }
    if (Hash(off[i]) != kGolden[i].spirv_hash || modification != kGolden[i].modification) {
      std::fprintf(stderr, "%s: SPIR-V %016llX modification %016llX, before %016llX %016llX\n",
                   programs[i].name, (unsigned long long)Hash(off[i]),
                   (unsigned long long)modification, (unsigned long long)kGolden[i].spirv_hash,
                   (unsigned long long)kGolden[i].modification);
      CHECK(false);
    }
    // Deterministic: translated again from scratch, the same bytes.
    CHECK(Translate(*MakeTranslator(BaseFeatures()), programs[i], modification) == off[i]);
  }
  if (print_golden) {
    std::printf("configuration: %s\n", off_translator->DescribeConfiguration().c_str());
  } else {
    CHECK(off_translator->DescribeConfiguration() == kGoldenConfiguration);
  }

  // (a) With pixel_shader_contraction, without and with fragment shader interlock: also as
  // before (the contraction of the shader and of the interlock depth test, which fast pixel
  // math keeps apart).
  for (const bool interlock : {false, true}) {
    const Golden* golden = interlock ? kGoldenContractionInterlock : kGoldenContraction;
    CHECK(print_golden || std::size(kGoldenContraction) == programs.size());
    SpirvShaderTranslator::Features features = BaseFeatures();
    features.pixel_shader_contraction = true;
    features.fragment_shader_sample_interlock = interlock;
    auto translator = MakeTranslator(features, interlock);
    if (print_golden) {
      std::printf("%s:\n", interlock ? "contraction + interlock" : "contraction");
    }
    for (size_t i = 0; i < programs.size(); ++i) {
      const uint64_t modification = DefaultModification(*translator, programs[i].type);
      const std::vector<uint32_t> spirv = Translate(*translator, programs[i], modification);
      if (print_golden) {
        std::printf("    {UINT64_C(0x%016llX), UINT64_C(0x%016llX)},  // %s\n",
                    (unsigned long long)Hash(spirv), (unsigned long long)modification,
                    programs[i].name);
        continue;
      }
      if (Hash(spirv) != golden[i].spirv_hash || modification != golden[i].modification) {
        std::fprintf(stderr,
                     "%s, contraction%s: SPIR-V %016llX modification %016llX, before %016llX "
                     "%016llX\n",
                     programs[i].name, interlock ? " + interlock" : "",
                     (unsigned long long)Hash(spirv), (unsigned long long)modification,
                     (unsigned long long)golden[i].spirv_hash,
                     (unsigned long long)golden[i].modification);
        CHECK(false);
      }
    }
  }
  if (print_golden) {
    return 0;
  }
  CheckInterlock2xAs4x(programs[index_of("ps mul r0, r1, r2")]);
  for (const std::vector<uint32_t>& spirv : off) {
    CHECK(SpecConstants(spirv).empty());
    CHECK(CountOpcode(spirv, spv::OpIsNan) == 0);
    CHECK(CountOpcode(spirv, spv::OpImageSampleImplicitLod) == 0);
  }

  // Each switch on alone.
  struct Switch {
    const char* word;
    bool SpirvShaderTranslator::Features::* feature;
    uint64_t modification_bit;
  };
  const Switch switches[] = {
      {"specialize_texture_signs", &SpirvShaderTranslator::Features::specialize_texture_signs,
       UINT64_C(1) << 55},
      {"fast_pixel_math", &SpirvShaderTranslator::Features::fast_pixel_math, UINT64_C(1) << 56},
      {"implicit_lod_2d_quad", &SpirvShaderTranslator::Features::implicit_lod_2d_quad,
       UINT64_C(1) << 57},
  };
  for (const Switch& sw : switches) {
    SpirvShaderTranslator::Features features = BaseFeatures();
    features.*sw.feature = true;
    auto translator = MakeTranslator(features);

    // (c) The keys: the pixel shader modification has the switch's bit, and only it more; the
    // vertex shader's is unchanged; the configuration words (the shader pack identity) have the
    // switch's word more. The pipeline description holds both modifications, and its hash, the
    // pipeline store's and the driver cache's key, covers all its bytes.
    for (size_t i = 0; i < programs.size(); ++i) {
      const uint64_t modification = DefaultModification(*translator, programs[i].type);
      if (programs[i].type == xenos::ShaderType::kPixel) {
        CHECK((modification ^ kGolden[i].modification) == sw.modification_bit);
        SpirvShaderTranslator::Modification m(modification);
        CHECK(int(m.pixel.texture_signs_specialized) + int(m.pixel.fast_math) +
                  int(m.pixel.implicit_lod_2d_quad) ==
              1);
      } else {
        CHECK(modification == kGolden[i].modification);
      }
    }
    CHECK(translator->DescribeConfiguration() ==
          std::string(kGoldenConfiguration) + " " + sw.word + "=1");
    // A stored or prebuilt pixel modification takes the start's bits, and keeps all others.
    const uint64_t stored = UINT64_C(0x00051234ABCD0007);
    const uint64_t on_default = translator->GetDefaultPixelShaderModification(0);
    const uint64_t off_default = off_translator->GetDefaultPixelShaderModification(0);
    CHECK(SpirvShaderTranslator::WithDefaultSwitchBits(stored, off_default) == stored);
    CHECK(SpirvShaderTranslator::WithDefaultSwitchBits(stored, on_default) ==
          (stored | sw.modification_bit));
    CHECK(SpirvShaderTranslator::WithDefaultSwitchBits(stored | sw.modification_bit, off_default) ==
          stored);
    // Draws look for a specialized pipeline only with texture signs on; with it off (the
    // default) ConfigurePipeline never reaches the specialized pipelines, so none is made.
    CHECK(!rex::graphics::vulkan::VulkanPipelineCache::SpecializesTextureSigns(off_default));
    CHECK(rex::graphics::vulkan::VulkanPipelineCache::SpecializesTextureSigns(on_default) ==
          (sw.modification_bit == (UINT64_C(1) << 55)));

    // (b) The SPIR-V: the switch's change, and only where it applies.
    std::vector<std::vector<uint32_t>> on(programs.size());
    for (size_t i = 0; i < programs.size(); ++i) {
      on[i] =
          Translate(*translator, programs[i], DefaultModification(*translator, programs[i].type));
    }
    auto same = [&](const char* name) { return on[index_of(name)] == off[index_of(name)]; };
    // Vertex shaders never change.
    CHECK(same("vs mul r0, r1, r2"));
    CHECK(same("vs tfetch2D"));
    const std::string word = sw.word;
    if (word == "specialize_texture_signs") {
      // Pixel shaders without fetches are unchanged; each fetch's signs word is a specialization
      // constant (ID 64 + fetch constant / 4) whose default reads the system constant.
      for (const char* name : {"ps mul r0, r1, r2", "ps mad r0, r1, r2, r3", "ps muls r0.x, r1",
                               "ps dp4 r0, r1, r2"}) {
        CHECK(same(name));
      }
      const std::map<uint32_t, uint32_t> tf3 = {{64u, UINT32_MAX}}, tf13 = {{67u, UINT32_MAX}};
      CHECK(SpecConstants(on[index_of("ps tfetch2D")]) == tf3);
      CHECK(SpecConstants(on[index_of("ps tfetch2D tf13")]) == tf13);
      CHECK(SpecConstants(on[index_of("ps predicated tfetch2D")]) == tf3);
      CHECK(SpecConstants(on[index_of("ps tfetch2D in a predicated exec")]) == tf3);
      for (const char* name : {"ps tfetch2D", "ps tfetch2D tf13"}) {
        const std::vector<uint32_t>& a = off[index_of(name)];
        const std::vector<uint32_t>& b = on[index_of(name)];
        // Only the constant, its decoration and the choice between it and the loaded word.
        CHECK(CountOpcode(b, spv::OpSpecConstant) == 1);
        CHECK(CountOpcode(b, spv::OpINotEqual) == CountOpcode(a, spv::OpINotEqual) + 1);
        CHECK(CountOpcode(b, spv::OpSelect) == CountOpcode(a, spv::OpSelect) + 1);
        CHECK(CountOpcode(b, spv::OpImageSampleExplicitLod) ==
              CountOpcode(a, spv::OpImageSampleExplicitLod));
        CHECK(CountOpcode(b, spv::OpLoad) == CountOpcode(a, spv::OpLoad));
      }
    } else if (word == "fast_pixel_math") {
      // Products: no operand test (NMin of the absolute values), a NaN test of the result, and
      // multiplies the driver may fuse.
      for (const char* name : {"ps mul r0, r1, r2", "ps mad r0, r1, r2, r3", "ps muls r0.x, r1",
                               "ps dp4 r0, r1, r2"}) {
        const std::vector<uint32_t>& a = off[index_of(name)];
        const std::vector<uint32_t>& b = on[index_of(name)];
        CHECK(CountGlsl(a, GLSLstd450NMin) > 0 && CountGlsl(b, GLSLstd450NMin) == 0);
        CHECK(CountOpcode(a, spv::OpIsNan) == 0 && CountOpcode(b, spv::OpIsNan) > 0);
        bool any_fmul = false;
        CHECK(FMulsAllNoContraction(a, &any_fmul) && any_fmul);
        CHECK(!FMulsAllNoContraction(b, &any_fmul) && any_fmul);
      }
      // The 2D fetch's computed LOD may be contracted too, its sampling is the same.
      CHECK(CountOpcode(on[index_of("ps tfetch2D")], spv::OpImageSampleExplicitLod) ==
            CountOpcode(off[index_of("ps tfetch2D")], spv::OpImageSampleExplicitLod));
      // The rule on the edge cases: 0 * Inf, 0 * NaN, 0 * x, x * 0, -0, and a NaN operand.
      const std::vector<ProductCase> products = {
          {"0 * Inf", 0.0f, kInf, 0.0f, 0.0f, 0.0f},
          {"0 * NaN", 0.0f, kNaN, 0.0f, 0.0f, 0.0f},
          {"0 * 5", 0.0f, 5.0f, 0.0f, 0.0f, 0.0f},
          {"5 * 0", 5.0f, 0.0f, 0.0f, 0.0f, 0.0f},
          {"Inf * 0", kInf, 0.0f, 0.0f, 0.0f, 0.0f},
          {"-0 * 5 (the rule gives +0, a plain product -0)", -0.0f, 5.0f, 0.0f, 0.0f, -0.0f},
          {"-0 * Inf", -0.0f, kInf, 0.0f, 0.0f, 0.0f},
          {"5 * -0", 5.0f, -0.0f, 0.0f, 0.0f, -0.0f},
          {"NaN * 5 (the rule keeps the NaN)", kNaN, 5.0f, 0.0f, kNaN, 0.0f},
          {"Inf * 5", kInf, 5.0f, 0.0f, kInf, kInf},
          {"2 * 3", 2.0f, 3.0f, 0.0f, 6.0f, 6.0f},
          {"-2 * 3", -2.0f, 3.0f, 0.0f, -6.0f, -6.0f},
          // A denormal operand is not 0 to the rule's IEEE compare either: where the GPU keeps
          // denormals (as the CPU here) both forms differ from the console the same way.
          {"denormal * Inf", 1e-40f, kInf, 0.0f, kInf, kInf},
          {"denormal * 5", 1e-40f, 5.0f, 0.0f, 1e-40f * 5.0f, 1e-40f * 5.0f},
      };
      CheckProducts("mul", off[index_of("ps mul r0, r1, r2")], on[index_of("ps mul r0, r1, r2")],
                    products, 4);
      CheckProducts("muls", off[index_of("ps muls r0.x, r1")], on[index_of("ps muls r0.x, r1")],
                    products, 1);
      // Multiply-add: the NaN test after the add, giving the addend.
      const std::vector<ProductCase> multiply_adds = {
          {"0 * Inf + 3", 0.0f, kInf, 3.0f, 3.0f, 3.0f},
          {"0 * NaN - 2", 0.0f, kNaN, -2.0f, -2.0f, -2.0f},
          {"0 * 5 + 1", 0.0f, 5.0f, 1.0f, 1.0f, 1.0f},
          {"5 * 0 + 1", 5.0f, 0.0f, 1.0f, 1.0f, 1.0f},
          {"0 * Inf - Inf", 0.0f, kInf, -kInf, -kInf, -kInf},
          {"-0 * 5 + -0 (the rule gives +0, a plain one -0)", -0.0f, 5.0f, -0.0f, 0.0f, -0.0f},
          {"NaN * 5 + 1 (the rule keeps the NaN)", kNaN, 5.0f, 1.0f, kNaN, 1.0f},
          {"2 * 3 + 1", 2.0f, 3.0f, 1.0f, 7.0f, 7.0f},
          // An infinite product plus the opposite infinity: NaN with the rule, the addend here.
          {"Inf * 2 - Inf", kInf, 2.0f, -kInf, kNaN, -kInf},
          {"1e30 * 1e30 - Inf (the product overflows)", 1e30f, 1e30f, -kInf, kNaN, -kInf},
          {"-Inf * 2 + Inf", -kInf, 2.0f, kInf, kNaN, kInf},
      };
      CheckProducts("mad", off[index_of("ps mad r0, r1, r2, r3")],
                    on[index_of("ps mad r0, r1, r2, r3")], multiply_adds, 4);
    } else {
      // Implicit LOD (with the LOD as a bias) for the 2D fetches every pixel of the quad runs;
      // predicated ones keep their explicit gradients, and everything else is unchanged.
      for (const char* name :
           {"ps mul r0, r1, r2", "ps mad r0, r1, r2, r3", "ps muls r0.x, r1", "ps dp4 r0, r1, r2",
            "ps predicated tfetch2D", "ps tfetch2D in a predicated exec"}) {
        CHECK(same(name));
      }
      for (const char* name : {"ps tfetch2D", "ps tfetch2D tf13"}) {
        const std::vector<uint32_t>& a = off[index_of(name)];
        const std::vector<uint32_t>& b = on[index_of(name)];
        CHECK(CountOpcode(a, spv::OpImageSampleImplicitLod) == 0);
        CHECK(CountOpcode(b, spv::OpImageSampleExplicitLod) == 0);
        CHECK(CountOpcode(b, spv::OpImageSampleImplicitLod) ==
              CountOpcode(a, spv::OpImageSampleExplicitLod));
        CHECK(CountOpcode(a, spv::OpDPdxCoarse) > 0 && CountOpcode(b, spv::OpDPdxCoarse) == 0);
      }
    }
  }

  // Where a switch must not apply: a program with a jump or a loop keeps explicit gradients
  // with implicit LOD on, and a shader writing depth keeps the multiply rule with fast pixel
  // math on (only the modification bit differs, so the SPIR-V is the switch-off one).
  for (const Program& program : GuardPrograms()) {
    const std::vector<uint32_t> program_off =
        Translate(*off_translator, program, DefaultModification(*off_translator, program.type));
    for (const Switch& sw : switches) {
      SpirvShaderTranslator::Features features = BaseFeatures();
      features.*sw.feature = true;
      auto translator = MakeTranslator(features);
      const std::vector<uint32_t> program_on =
          Translate(*translator, program, DefaultModification(*translator, program.type));
      const std::string word = sw.word;
      if (word == "implicit_lod_2d_quad" ||
          (word == "fast_pixel_math" && std::strstr(program.name, "oDepth"))) {
        if (program_on != program_off) {
          std::fprintf(stderr, "%s changed with %s\n", program.name, sw.word);
          CHECK(false);
        }
      }
    }
    if (std::strstr(program.name, "tfetch2D")) {
      CHECK(CountOpcode(program_off, spv::OpImageSampleExplicitLod) > 0);
    } else {
      CHECK(CountGlsl(program_off, GLSLstd450NMin) > 0);
    }
  }

  for (bool demote : {true, false}) {
    CheckInterlockAlphaToMask(demote, false);
    CheckInterlockAlphaToMask(demote, true);
  }

  // Fragment shader interlock does the depth test in every pixel shader; fast pixel math must
  // not reach its arithmetic (the per-sample depth and the polygon offset), which stays as
  // without the switch, while the shader's own multiplies may still be fused.
  {
    SpirvShaderTranslator::Features features = BaseFeatures();
    features.fragment_shader_sample_interlock = true;
    auto fsi_off = MakeTranslator(features, true);
    features.fast_pixel_math = true;
    auto fsi_fast = MakeTranslator(features, true);
    const Program& mul = programs[index_of("ps mul r0, r1, r2")];
    const std::vector<uint32_t> a =
        Translate(*fsi_off, mul, DefaultModification(*fsi_off, mul.type));
    const std::vector<uint32_t> b =
        Translate(*fsi_fast, mul, DefaultModification(*fsi_fast, mul.type));
    const std::vector<bool> depth_off = DepthArithmeticNoContraction(a);
    const std::vector<bool> depth_fast = DepthArithmeticNoContraction(b);
    CHECK(!depth_off.empty());
    CHECK(std::all_of(depth_off.begin(), depth_off.end(), [](bool x) { return x; }));
    if (depth_fast != depth_off) {
      size_t exact = std::count(depth_fast.begin(), depth_fast.end(), true);
      std::fprintf(stderr, "FSI depth math with fast pixel math: %zu of %zu exact (%zu without)\n",
                   exact, depth_fast.size(), depth_off.size());
      CHECK(false);
    }
    bool any_fmul = false;
    CHECK(FMulsAllNoContraction(a, &any_fmul) && any_fmul);
    CHECK(!FMulsAllNoContraction(b, &any_fmul) && any_fmul);
    CHECK(CountOpcode(b, spv::OpIsNan) > 0);
  }

  // Fast pixel math needs the shader to keep NaN and Inf (SignedZeroInfNanPreserve, only with
  // signed_zero_inf_nan_preserve_float32): without it a driver may take no value to be NaN and
  // drop the NaN test. There the switch does nothing: the same keys, and the switch-off SPIR-V,
  // also for a modification that has the bit (as from a store written on another GPU).
  {
    SpirvShaderTranslator::Features features = BaseFeatures();
    features.signed_zero_inf_nan_preserve_float32 = false;
    auto plain_off = MakeTranslator(features);
    features.fast_pixel_math = true;
    auto plain_fast = MakeTranslator(features);
    CHECK(plain_fast->DescribeConfiguration() == plain_off->DescribeConfiguration());
    CHECK(plain_fast->GetDefaultPixelShaderModification(0) ==
          plain_off->GetDefaultPixelShaderModification(0));
    for (const Program& program : programs) {
      const uint64_t modification = DefaultModification(*plain_off, program.type);
      CHECK(DefaultModification(*plain_fast, program.type) == modification);
      const std::vector<uint32_t> a = Translate(*plain_off, program, modification);
      CHECK(Translate(*plain_fast, program, modification) == a);
      if (program.type == xenos::ShaderType::kPixel) {
        CHECK(Translate(*plain_fast, program, modification | (UINT64_C(1) << 56)) == a);
        CHECK(CountOpcode(a, spv::OpIsNan) == 0);
      }
    }
    CHECK(CountGlsl(Translate(*plain_fast, programs[index_of("ps mul r0, r1, r2")],
                              DefaultModification(*plain_fast, xenos::ShaderType::kPixel)),
                    GLSLstd450NMin) > 0);
  }

  // Stored pipeline descriptions take the start's switch bits (with their hash updated), and a
  // description then there twice is kept once.
  {
    struct Description {
      uint64_t pixel_shader_hash;
      uint64_t pixel_shader_modification;
      uint64_t other;
      bool operator==(const Description& d) const {
        return pixel_shader_hash == d.pixel_shader_hash &&
               pixel_shader_modification == d.pixel_shader_modification && other == d.other;
      }
      uint64_t GetHash() const { return XXH3_64bits(this, sizeof(*this)); }
      struct Hasher {
        size_t operator()(const Description& d) const { return size_t(d.GetHash()); }
      };
    };
    struct Stored {
      uint64_t description_hash;
      Description description;
    };
    using rex::graphics::vulkan::VulkanPipelineCache;
    const uint64_t off_default = off_translator->GetDefaultPixelShaderModification(0);
    SpirvShaderTranslator::Features features = BaseFeatures();
    features.fast_pixel_math = true;
    features.implicit_lod_2d_quad = true;
    const uint64_t on_default = MakeTranslator(features)->GetDefaultPixelShaderModification(0);
    const uint64_t on_bits = (UINT64_C(1) << 56) | (UINT64_C(1) << 57);
    const uint64_t m = UINT64_C(0x0000000400000000);
    auto make = [](uint64_t ps, uint64_t modification, uint64_t other) {
      Stored stored{0, {ps, modification, other}};
      stored.description_hash = stored.description.GetHash();
      return stored;
    };
    const std::vector<Stored> store = {
        make(1, m, 7),            // Stored with the switches off.
        make(1, m | on_bits, 7),  // The same, stored with them on: the same once normalised.
        make(2, m | on_bits, 8),  // Only stored with them on.
        make(0, m | on_bits, 9),  // No pixel shader: left as it is.
        make(3, m | (UINT64_C(1) << 55), 10),  // Another switch's bit.
    };
    // All off (every store from before the switches): nothing changes.
    std::vector<Stored> plain = {make(1, m, 7), make(2, m, 8), make(0, m, 9)};
    std::vector<Stored> plain_copy = plain;
    CHECK(VulkanPipelineCache::TakeStartSwitchBits(plain, off_default) == 0);
    CHECK(plain.size() == plain_copy.size());
    for (size_t i = 0; i < plain.size(); ++i) {
      CHECK(plain[i].description == plain_copy[i].description &&
            plain[i].description_hash == plain_copy[i].description_hash);
    }
    // Started with the switches off.
    std::vector<Stored> to_off = store;
    CHECK(VulkanPipelineCache::TakeStartSwitchBits(to_off, off_default) == 3);
    CHECK(to_off.size() == 4);  // The second record is the first one again.
    CHECK(to_off[0].description == store[0].description);
    CHECK(to_off[1].description == make(2, m, 8).description);
    CHECK(to_off[2].description == store[3].description);
    CHECK(to_off[3].description == make(3, m, 10).description);
    for (const Stored& stored : to_off)
      CHECK(stored.description_hash == stored.description.GetHash());
    // Started with fast pixel math and implicit LOD on.
    std::vector<Stored> to_on = store;
    CHECK(VulkanPipelineCache::TakeStartSwitchBits(to_on, on_default) == 2);
    CHECK(to_on.size() == 4);
    CHECK(to_on[0].description == store[1].description);
    CHECK(to_on[1].description == store[2].description);
    CHECK(to_on[2].description == store[3].description);
    CHECK(to_on[3].description == make(3, m | on_bits, 10).description);
    for (const Stored& stored : to_on)
      CHECK(stored.description_hash == stored.description.GetHash());
  }

  // The specialized pipelines' key and data: the signs of the textures the pixel shader reads,
  // packed as the system constant (texture_swizzled_signs) packs them.
  {
    const auto words = rex::graphics::vulkan::VulkanPipelineCache::PackTextureSigns(
        (1u << 0) | (1u << 3) | (1u << 13) | (1u << 31),
        [](uint32_t index) { return uint8_t(0x40 + index); });
    CHECK(words[0] == ((0x40u << 0) | (0x43u << 24)));
    CHECK(words[1] == 0 && words[2] == 0);
    CHECK(words[3] == (0x4Du << 8));
    CHECK(words[7] == (0x5Fu << 24));
    // A texture the shader does not read does not make another pipeline.
    const auto same_words = rex::graphics::vulkan::VulkanPipelineCache::PackTextureSigns(
        (1u << 0) | (1u << 3) | (1u << 13) | (1u << 31),
        [](uint32_t index) { return uint8_t(index == 5 ? 0xFF : 0x40 + index); });
    CHECK(same_words == words);
  }

  std::printf("shader switches: all checks passed\n");
  return 0;
}
