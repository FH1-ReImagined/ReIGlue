// FH1 (1480, #1093): the DXBC translator keeps a0- and aL-relative float constant reads inside the
// 256 uploaded constants (d3d12_float_constant_index_clamp, on by default). Translated from
// hand-written Xenos microcode by the plugin's own translator sources, no GPU:
//  - a relative read gets an imax and an imin on the address register, with the bounds -c and
//    255 - c for constant number c, and reads constant[clamped + c];
//  - with the switch off, the DXBC has neither (the read of before);
//  - a shader without relative float constants is the same DXBC byte for byte with the switch on
//    and off, so only the shaders that use relative constants change.
#include <rex/cvar.h>
#include <rex/graphics/format/dxbc.h>
#include <rex/graphics/pipeline/shader/dxbc.h>
#include <rex/graphics/pipeline/shader/dxbc_translator.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/string/buffer.h>

#include <xxhash.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

REXCVAR_DECLARE(bool, d3d12_float_constant_index_clamp);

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

// The control flow word pair of one exec_end of `count` ALU instructions at address 1; the second
// control flow instruction of the pair is a nop.
void ExecEnd(uint32_t count, uint32_t* dwords) {
  dwords[0] = 1u | (count << 12);
  dwords[1] = uint32_t(ucode::ControlFlowOpcode::kExecEnd) << 12;
  dwords[2] = 0;
}

// A pair of control flow instructions (two 48-bit instructions in three dwords), each given as
// its 32-bit and 16-bit words.
void ControlFlowPair(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1, uint32_t* dwords) {
  dwords[0] = a0;
  dwords[1] = (a1 & 0xFFFF) | (b0 << 16);
  dwords[2] = (b0 >> 16) | (b1 << 16);
}

// maxas r3.x, r0 (scalar, writes a0 from r0's W and X), the vector half doing nothing.
void MaxAs(uint32_t* dwords) {
  dwords[0] = (3u << 8) | (0x1u << 20) | (uint32_t(ucode::AluScalarOpcode::kMaxAs) << 26);
  dwords[1] = 0;
  dwords[2] =
      0u | (uint32_t(ucode::AluVectorOpcode::kMax) << 24) | (1u << 29) | (1u << 30) | (1u << 31);
}

enum class ConstantRead { kAbsolute, kA0, kAL };

// mul r1, c<constant>[read], r2, the scalar half doing nothing (retain_prev).
void MulConstant(uint32_t constant, ConstantRead read, uint32_t* dwords) {
  dwords[0] = 1u | (0xFu << 16) | (uint32_t(ucode::AluScalarOpcode::kRetainPrev) << 26);
  dwords[1] = 0;
  if (read != ConstantRead::kAbsolute) {
    dwords[1] |= 1u << 31;  // const_0_rel_abs: source 1 is addressed.
    if (read == ConstantRead::kA0) {
      dwords[1] |= 1u << 29;  // const_address_register_relative: a0, not aL.
    }
  }
  // Source 1 a constant (sel 0), sources 2 and 3 temporaries.
  dwords[2] = 0u | (2u << 8) | (constant << 16) | (uint32_t(ucode::AluVectorOpcode::kMul) << 24) |
              (1u << 29) | (1u << 30);
}

struct Program {
  const char* name;
  xenos::ShaderType type;
  std::vector<uint32_t> ucode;
  // The constant numbers of the relative reads, in order.
  std::vector<uint32_t> relative_constants;
};

// exece: maxas a0, r0 / mul r1, c<c>[a0], r2 (or the absolute c<c>).
Program A0Program(const char* name, xenos::ShaderType type, uint32_t constant, bool relative) {
  Program program{name, type, std::vector<uint32_t>(9), {}};
  ExecEnd(2, program.ucode.data());
  MaxAs(program.ucode.data() + 3);
  MulConstant(constant, relative ? ConstantRead::kA0 : ConstantRead::kAbsolute,
              program.ucode.data() + 6);
  if (relative) {
    program.relative_constants.push_back(constant);
  }
  return program;
}

// loop i0 / exec: mul r1, c<c>[aL], r2 / endloop i0 / exece: mul r1, c5, r2.
Program LoopProgram(const char* name, xenos::ShaderType type, uint32_t constant) {
  Program program{name, type, std::vector<uint32_t>(12), {constant}};
  using ucode::ControlFlowOpcode;
  ControlFlowPair(3u, uint32_t(ControlFlowOpcode::kLoopStart) << 12, 2u | (1u << 12),
                  uint32_t(ControlFlowOpcode::kExec) << 12, program.ucode.data());
  ControlFlowPair(1u, uint32_t(ControlFlowOpcode::kLoopEnd) << 12, 3u | (1u << 12),
                  uint32_t(ControlFlowOpcode::kExecEnd) << 12, program.ucode.data() + 3);
  MulConstant(constant, ConstantRead::kAL, program.ucode.data() + 6);
  MulConstant(5, ConstantRead::kAbsolute, program.ucode.data() + 9);
  return program;
}

// ---- Translation -----------------------------------------------------------------------------

std::vector<uint32_t> Translate(bool clamp, const Program& program) {
  REXCVAR_SET(d3d12_float_constant_index_clamp, clamp);
  // As the Direct3D 12 renderer on an Intel GPU with bindless resources and the ROV path.
  DxbcShaderTranslator translator(rex::ui::GraphicsProvider::GpuVendorID::kIntel, true, true, false,
                                  true, 1, 1);
  DxbcShader shader(program.type, XXH3_64bits(program.ucode.data(), program.ucode.size() * 4),
                    program.ucode.data(), program.ucode.size(), std::endian::native);
  rex::string::StringBuffer disassembly;
  shader.AnalyzeUcode(disassembly);
  CHECK(shader.is_ucode_analyzed());
  uint64_t modification = program.type == xenos::ShaderType::kPixel
                              ? translator.GetDefaultPixelShaderModification(64)
                              : translator.GetDefaultVertexShaderModification(64);
  Shader::Translation* translation = shader.GetOrCreateTranslation(modification);
  CHECK(translator.TranslateAnalyzedShader(*translation));
  CHECK(translation->is_valid());
  const std::vector<uint8_t>& bytes = translation->translated_binary();
  CHECK(!bytes.empty() && bytes.size() % 4 == 0);
  std::vector<uint32_t> words(bytes.size() / 4);
  std::memcpy(words.data(), bytes.data(), bytes.size());
  return words;
}

// The instructions of the SHEX blob: each as its dwords.
std::vector<std::vector<uint32_t>> Instructions(const std::vector<uint32_t>& container) {
  CHECK(container.size() >= sizeof(dxbc::ContainerHeader) / 4);
  dxbc::ContainerHeader header;
  std::memcpy(&header, container.data(), sizeof(header));
  CHECK(header.fourcc == dxbc::ContainerHeader::kFourCC);
  const uint32_t* offsets = container.data() + sizeof(header) / 4;
  for (uint32_t i = 0; i < header.blob_count; ++i) {
    uint32_t blob = offsets[i] / 4;
    dxbc::BlobHeader blob_header;
    std::memcpy(&blob_header, container.data() + blob, sizeof(blob_header));
    if (blob_header.fourcc != dxbc::BlobHeader::FourCC::kShaderEx) {
      continue;
    }
    // The version token, the length token in dwords (both included in it), then instructions.
    const uint32_t* code = container.data() + blob + sizeof(blob_header) / 4;
    uint32_t length = code[1];
    std::vector<std::vector<uint32_t>> instructions;
    for (uint32_t position = 2; position < length;) {
      uint32_t token = code[position];
      uint32_t size = (token & 0x7FF) == uint32_t(dxbc::Opcode::kCustomData) ? code[position + 1]
                                                                             : (token >> 24) & 0x7F;
      CHECK(size != 0 && position + size <= length);
      instructions.emplace_back(code + position, code + position + size);
      position += size;
    }
    return instructions;
  }
  CHECK(false);
  return {};
}

uint32_t Opcode(const std::vector<uint32_t>& instruction) {
  return instruction[0] & 0x7FF;
}

bool HasDword(const std::vector<uint32_t>& instruction, uint32_t value) {
  for (size_t i = 1; i < instruction.size(); ++i) {
    if (instruction[i] == value) {
      return true;
    }
  }
  return false;
}

uint32_t Count(const std::vector<std::vector<uint32_t>>& instructions, dxbc::Opcode opcode) {
  uint32_t count = 0;
  for (const auto& instruction : instructions) {
    count += uint32_t(Opcode(instruction) == uint32_t(opcode));
  }
  return count;
}

}  // namespace

int main() {
  const auto kVertex = xenos::ShaderType::kVertex;
  const auto kPixel = xenos::ShaderType::kPixel;
  const std::vector<Program> relative = {
      A0Program("vs maxas a0, r0 / mul r1, c4[a0], r2", kVertex, 4, true),
      A0Program("vs maxas a0, r0 / mul r1, c60[a0], r2", kVertex, 60, true),
      A0Program("ps maxas a0, r0 / mul r1, c0[a0], r2", kPixel, 0, true),
      A0Program("ps maxas a0, r0 / mul r1, c255[a0], r2", kPixel, 255, true),
      LoopProgram("vs loop: mul r1, c13[aL], r2", kVertex, 13),
      LoopProgram("ps loop: mul r1, c0[aL], r2", kPixel, 0),
  };
  const std::vector<Program> absolute = {
      A0Program("vs maxas a0, r0 / mul r1, c4, r2", kVertex, 4, false),
      A0Program("ps maxas a0, r0 / mul r1, c200, r2", kPixel, 200, false),
  };

  for (const Program& program : relative) {
    const std::vector<uint32_t> off = Translate(false, program);
    const std::vector<uint32_t> on = Translate(true, program);
    CHECK(off != on);
    const auto off_instructions = Instructions(off);
    const auto on_instructions = Instructions(on);
    // One imax and one imin more per relative read, and nothing else added.
    uint32_t reads = uint32_t(program.relative_constants.size());
    CHECK(Count(on_instructions, dxbc::Opcode::kIMax) ==
          Count(off_instructions, dxbc::Opcode::kIMax) + reads);
    CHECK(Count(on_instructions, dxbc::Opcode::kIMin) ==
          Count(off_instructions, dxbc::Opcode::kIMin) + reads);
    CHECK(on_instructions.size() == off_instructions.size() + 2 * reads);
    // Their bounds, for each read in order: an imax with -c, then at once an imin with 255 - c
    // (immediates).
    size_t position = 0;
    for (uint32_t c : program.relative_constants) {
      bool found = false;
      for (; position + 1 < on_instructions.size() && !found; ++position) {
        found = Opcode(on_instructions[position]) == uint32_t(dxbc::Opcode::kIMax) &&
                HasDword(on_instructions[position], uint32_t(-int32_t(c))) &&
                Opcode(on_instructions[position + 1]) == uint32_t(dxbc::Opcode::kIMin) &&
                HasDword(on_instructions[position + 1], 255u - c);
      }
      CHECK(found);
      ++position;
    }
    std::printf("%s: %zu instructions, %zu with the clamp\n", program.name, off_instructions.size(),
                on_instructions.size());
  }

  // Without relative float constants the switch changes nothing.
  for (const Program& program : absolute) {
    CHECK(Translate(false, program) == Translate(true, program));
    std::printf("%s: the same with the switch on and off\n", program.name);
  }

  // The switch is read when a translator is made: back to the default for anything after.
  REXCVAR_SET(d3d12_float_constant_index_clamp, true);
  std::printf("gpu.dxbc_float_constant_clamp: ok\n");
  return 0;
}
