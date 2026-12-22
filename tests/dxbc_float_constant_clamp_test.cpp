// FH1 (1480, #1093): the DXBC translator keeps a0- and aL-relative float constant reads inside the
// 256 uploaded constants (d3d12_float_constant_index_clamp, on by default). Translated from
// hand-written Xenos microcode by the plugin's own translator sources, no GPU:
//  - a relative read gets an imax of the address register (a0's .w or aL's .x) with the
//    immediate -c into a temp's .x, then an imin of that .x with the immediate 255 - c, for
//    constant number c; every float constant read after it is indexed by that temp's .x plus the
//    immediate c, and nothing else changes in the instruction count;
//  - with the switch off, the reads are indexed by the address register plus c (the old read);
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
  ConstantRead read;
  std::vector<uint32_t> ucode;
  // The constant numbers of the relative reads, in order.
  std::vector<uint32_t> relative_constants;
};

// exece: maxas a0, r0 / mul r1, c<c>[a0], r2 (or the absolute c<c>).
Program A0Program(const char* name, xenos::ShaderType type, uint32_t constant, bool relative) {
  Program program{name,
                  type,
                  relative ? ConstantRead::kA0 : ConstantRead::kAbsolute,
                  std::vector<uint32_t>(9),
                  {}};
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
  Program program{name, type, ConstantRead::kAL, std::vector<uint32_t>(12), {constant}};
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

// ---- Operand decoding (the D3D10+ shader bytecode operand tokens) ----------------------------

constexpr uint32_t kOperandTemp = uint32_t(dxbc::OperandType::kTemp);
constexpr uint32_t kOperandImmediate32 = uint32_t(dxbc::OperandType::kImmediate32);
constexpr uint32_t kOperandConstantBuffer = uint32_t(dxbc::OperandType::kConstantBuffer);

struct Operand {
  uint32_t type = UINT32_MAX;
  // 0, 1 or 4 components.
  uint32_t components = 0;
  // 0 mask, 1 swizzle, 2 select one; and the 8 bits after it.
  uint32_t selection_mode = 0;
  uint32_t selection = 0;
  uint32_t dimensions = 0;
  // Per index dimension: the immediate part (0 if none) and, if relative, the register operand.
  uint32_t index_immediate[3] = {};
  bool index_relative[3] = {};
  uint32_t relative_type[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
  uint32_t relative_register[3] = {};
  uint32_t relative_component[3] = {};
  // Immediate32 values.
  std::vector<uint32_t> values;

  uint32_t Register() const { return index_immediate[0]; }
  // The component of a one-component selection (select-1 mode, or a write mask of one bit).
  uint32_t SingleComponent() const {
    if (selection_mode == 2) {
      return selection & 3;
    }
    if (selection_mode == 0 && std::has_single_bit(selection & 0xF)) {
      return uint32_t(std::countr_zero(selection & 0xF));
    }
    return UINT32_MAX;
  }
};

Operand DecodeOperand(const std::vector<uint32_t>& instruction, size_t& position) {
  CHECK(position < instruction.size());
  uint32_t token = instruction[position++];
  Operand operand;
  uint32_t component_encoding = token & 3;
  CHECK(component_encoding <= 2);
  operand.components = component_encoding == 2 ? 4 : component_encoding;
  operand.selection_mode = (token >> 2) & 3;
  operand.selection = (token >> 4) & 0xFF;
  operand.type = (token >> 12) & 0xFF;
  operand.dimensions = (token >> 20) & 3;
  // Extended operand tokens (modifiers).
  for (bool extended = (token >> 31) != 0; extended;) {
    CHECK(position < instruction.size());
    extended = (instruction[position++] >> 31) != 0;
  }
  if (operand.type == kOperandImmediate32) {
    for (uint32_t i = 0; i < operand.components; ++i) {
      CHECK(position < instruction.size());
      operand.values.push_back(instruction[position++]);
    }
    return operand;
  }
  for (uint32_t i = 0; i < operand.dimensions; ++i) {
    uint32_t representation = (token >> (22 + 3 * i)) & 7;
    // 0 immediate32, 2 relative, 3 immediate32 + relative (64-bit ones are not written).
    CHECK(representation == 0 || representation == 2 || representation == 3);
    if (representation != 2) {
      CHECK(position < instruction.size());
      operand.index_immediate[i] = instruction[position++];
    }
    if (representation != 0) {
      Operand relative = DecodeOperand(instruction, position);
      CHECK(relative.dimensions == 1 && !relative.index_relative[0]);
      operand.index_relative[i] = true;
      operand.relative_type[i] = relative.type;
      operand.relative_register[i] = relative.Register();
      operand.relative_component[i] = relative.SingleComponent();
    }
  }
  return operand;
}

// The operands of an instruction that uses the common operand encoding (not declarations or
// custom data); empty for the others.
std::vector<Operand> Operands(const std::vector<uint32_t>& instruction) {
  uint32_t opcode = instruction[0] & 0x7FF;
  bool common = (opcode < uint32_t(dxbc::Opcode::kDclResource) &&
                 opcode != uint32_t(dxbc::Opcode::kCustomData)) ||
                opcode == uint32_t(dxbc::Opcode::kUBFE) || opcode == uint32_t(dxbc::Opcode::kIBFE);
  std::vector<Operand> operands;
  if (!common) {
    return operands;
  }
  size_t position = 1;
  for (bool extended = (instruction[0] >> 31) != 0; extended;) {
    CHECK(position < instruction.size());
    extended = (instruction[position++] >> 31) != 0;
  }
  while (position < instruction.size()) {
    operands.push_back(DecodeOperand(instruction, position));
  }
  return operands;
}

bool IsTemp(const Operand& operand, uint32_t reg, uint32_t component) {
  return operand.type == kOperandTemp && operand.dimensions == 1 && !operand.index_relative[0] &&
         operand.Register() == reg && operand.SingleComponent() == component;
}

bool IsImmediate(const Operand& operand, int32_t value) {
  if (operand.type != kOperandImmediate32 || operand.values.empty()) {
    return false;
  }
  for (uint32_t v : operand.values) {
    if (v != uint32_t(value)) {
      return false;
    }
  }
  return true;
}

// A float constant read: a cb operand of the float constants binding, its vector index relative.
bool IsRelativeFloatConstant(const Operand& operand) {
  return operand.type == kOperandConstantBuffer && operand.dimensions == 3 &&
         operand.index_immediate[1] ==
             uint32_t(DxbcShaderTranslator::CbufferRegister::kFloatConstants) &&
         operand.index_relative[2];
}

// The register an instruction with this opcode last writes with exactly this write mask, before
// the instruction at `end`.
uint32_t LastWritten(const std::vector<std::vector<uint32_t>>& instructions, size_t end,
                     dxbc::Opcode opcode, uint32_t write_mask) {
  uint32_t reg = UINT32_MAX;
  for (size_t i = 0; i < end; ++i) {
    if ((instructions[i][0] & 0x7FF) != uint32_t(opcode)) {
      continue;
    }
    std::vector<Operand> operands = Operands(instructions[i]);
    if (!operands.empty() && operands[0].type == kOperandTemp && operands[0].selection_mode == 0 &&
        (operands[0].selection & 0xF) == write_mask) {
      reg = operands[0].Register();
    }
  }
  return reg;
}

// Every relative float constant read in the shader, as (instruction, relative register,
// component, immediate).
struct Read {
  size_t instruction;
  uint32_t reg;
  uint32_t component;
  uint32_t immediate;
};
std::vector<Read> RelativeReads(const std::vector<std::vector<uint32_t>>& instructions) {
  std::vector<Read> reads;
  for (size_t i = 0; i < instructions.size(); ++i) {
    for (const Operand& operand : Operands(instructions[i])) {
      if (IsRelativeFloatConstant(operand)) {
        CHECK(operand.relative_type[2] == kOperandTemp);
        reads.push_back({i, operand.relative_register[2], operand.relative_component[2],
                         operand.index_immediate[2]});
      }
    }
  }
  return reads;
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
    // The address register: a0 is written by the ftoi into .w after maxas, aL by the ubfe into .x
    // at the loop start.
    bool a0 = program.read == ConstantRead::kA0;
    auto address_register = [&](const std::vector<std::vector<uint32_t>>& instructions,
                                size_t end) {
      return a0 ? LastWritten(instructions, end, dxbc::Opcode::kFToI, 0b1000)
                : LastWritten(instructions, end, dxbc::Opcode::kUBFE, 0b0001);
    };
    const uint32_t address_component = a0 ? 3 : 0;

    // Switch off: every relative float constant read is indexed by the address register plus c.
    const std::vector<Read> off_reads = RelativeReads(off_instructions);
    CHECK(!off_reads.empty());
    for (const Read& read : off_reads) {
      uint32_t reg = address_register(off_instructions, read.instruction);
      CHECK(reg != UINT32_MAX);
      CHECK(read.reg == reg && read.component == address_component);
    }

    // Switch on: for each relative read in order, imax t.x, address, -c; imin t.x, t.x, 255 - c;
    // and the reads after it until the next clamp are indexed by t.x plus c.
    const std::vector<Read> on_reads = RelativeReads(on_instructions);
    CHECK(on_reads.size() == off_reads.size());
    size_t position = 0;
    size_t read_index = 0;
    for (uint32_t c : program.relative_constants) {
      // The next imax followed at once by an imin (the translator has imax elsewhere too, for
      // example in the pixel shader's prologue).
      while (position + 1 < on_instructions.size() &&
             !(Opcode(on_instructions[position]) == uint32_t(dxbc::Opcode::kIMax) &&
               Opcode(on_instructions[position + 1]) == uint32_t(dxbc::Opcode::kIMin))) {
        ++position;
      }
      CHECK(position + 1 < on_instructions.size());
      std::vector<Operand> imax = Operands(on_instructions[position]);
      std::vector<Operand> imin = Operands(on_instructions[position + 1]);
      CHECK(imax.size() == 3 && imin.size() == 3);
      CHECK(Opcode(on_instructions[position + 1]) == uint32_t(dxbc::Opcode::kIMin));
      uint32_t temp = imax[0].Register();
      uint32_t reg = address_register(on_instructions, position);
      CHECK(reg != UINT32_MAX && reg != temp);
      CHECK(IsTemp(imax[0], temp, 0));
      CHECK(IsTemp(imax[1], reg, address_component));
      CHECK(IsImmediate(imax[2], -int32_t(c)));
      CHECK(IsTemp(imin[0], temp, 0));
      CHECK(IsTemp(imin[1], temp, 0));
      CHECK(IsImmediate(imin[2], int32_t(255 - c)));
      // The read (or reads) that follow, before the next clamp.
      size_t next = position + 2;
      while (next + 1 < on_instructions.size() &&
             !(Opcode(on_instructions[next]) == uint32_t(dxbc::Opcode::kIMax) &&
               Opcode(on_instructions[next + 1]) == uint32_t(dxbc::Opcode::kIMin))) {
        ++next;
      }
      if (next + 1 >= on_instructions.size()) {
        next = on_instructions.size();
      }
      bool any = false;
      for (; read_index < on_reads.size() && on_reads[read_index].instruction < next;
           ++read_index) {
        const Read& read = on_reads[read_index];
        CHECK(read.instruction > position + 1);
        CHECK(read.reg == temp && read.component == 0 && read.immediate == c);
        any = true;
      }
      CHECK(any);
      position = next;
    }
    CHECK(read_index == on_reads.size());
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
