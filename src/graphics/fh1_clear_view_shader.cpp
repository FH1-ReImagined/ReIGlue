// FH1 #1221 (patch 1510): see rex/graphics/fh1_clear_view_shader.h.
#include <rex/graphics/fh1_clear_view_shader.h>

#include <cstring>

#include <rex/graphics/format/ucode.h>

namespace rex::graphics::fh1_clear_view {

namespace {

bool IsFloat32Format(xenos::VertexFormat format) {
  switch (format) {
    case xenos::VertexFormat::k_32_FLOAT:
    case xenos::VertexFormat::k_32_32_FLOAT:
    case xenos::VertexFormat::k_32_32_32_FLOAT:
    case xenos::VertexFormat::k_32_32_32_32_FLOAT:
      return true;
    default:
      return false;
  }
}

}  // namespace

bool PositionFromFetch(const Shader& vertex_shader) {
  if (vertex_shader.type() != xenos::ShaderType::kVertex) {
    return false;
  }
  const std::vector<uint32_t>& ucode_data = vertex_shader.ucode_data();
  const uint32_t* ucode = ucode_data.data();
  const size_t ucode_dwords = ucode_data.size();
  // Per temporary register and component: holds a fetched 32-bit float (or a constant) now.
  bool fetched[64][4] = {};
  bool position_written = false;
  ucode::VertexFetchInstruction previous_vfetch_full;
  std::memset(&previous_vfetch_full, 0, sizeof(previous_vfetch_full));
  for (uint32_t cf_index = 0; size_t(cf_index >> 1) * 3 + 3 <= ucode_dwords; ++cf_index) {
    ucode::ControlFlowInstruction cf_ab[2];
    ucode::UnpackControlFlowInstructions(ucode + (cf_index >> 1) * 3, cf_ab);
    const ucode::ControlFlowInstruction& cf = cf_ab[cf_index & 1];
    switch (cf.opcode()) {
      case ucode::ControlFlowOpcode::kNop:
      case ucode::ControlFlowOpcode::kAlloc:
        continue;
      case ucode::ControlFlowOpcode::kExec:
      case ucode::ControlFlowOpcode::kExecEnd:
        break;
      default:
        return false;  // conditions, predicates, loops, calls, jumps, returns
    }
    ParsedExecInstruction exec;
    ParseControlFlowExec(cf.exec, cf_index, exec);
    uint32_t sequence = exec.sequence;
    for (uint32_t address = exec.instruction_address;
         address < exec.instruction_address + exec.instruction_count; ++address, sequence >>= 2) {
      if (size_t(address) * 3 + 3 > ucode_dwords) {
        return false;
      }
      const uint32_t* op_dwords = ucode + size_t(address) * 3;
      if (sequence & 0b01) {
        const auto& op = *reinterpret_cast<const ucode::FetchInstruction*>(op_dwords);
        if (op.opcode() != ucode::FetchOpcode::kVertexFetch) {
          return false;
        }
        ParsedVertexFetchInstruction vfetch;
        if (ParseVertexFetchInstruction(op.vertex_fetch(), previous_vfetch_full, vfetch)) {
          previous_vfetch_full = op.vertex_fetch();
        }
        if (vfetch.is_predicated) {
          return false;
        }
        const InstructionResult& result = vfetch.result;
        uint32_t mask = result.GetUsedWriteMask();
        if (!mask) {
          continue;
        }
        if (result.storage_target != InstructionStorageTarget::kRegister ||
            result.storage_addressing_mode != InstructionStorageAddressingMode::kAbsolute ||
            result.storage_index >= 64) {
          return false;
        }
        // 32-bit floats are taken as they are (the signed and integer flags do not apply to them).
        const bool exact =
            IsFloat32Format(vfetch.attributes.data_format) && !vfetch.attributes.exp_adjust;
        for (uint32_t i = 0; i < 4; ++i) {
          if (mask & (1u << i)) {
            fetched[result.storage_index][i] = exact || result.components[i] > SwizzleSource::kW;
          }
        }
        continue;
      }
      const auto& op = *reinterpret_cast<const ucode::AluInstruction*>(op_dwords);
      ParsedAluInstruction alu;
      ParseAluInstruction(op, xenos::ShaderType::kVertex, alu);
      if (alu.is_predicated) {
        return false;
      }
      // The scalar part: never the position; a register it writes is computed.
      if (!alu.IsScalarOpDefaultNop()) {
        const InstructionResult& r = alu.scalar_result;
        if (r.storage_target == InstructionStorageTarget::kPosition) {
          return false;
        }
        if (r.storage_target == InstructionStorageTarget::kRegister) {
          if (r.storage_addressing_mode != InstructionStorageAddressingMode::kAbsolute ||
              r.storage_index >= 64) {
            return false;
          }
          for (uint32_t i = 0; i < 4; ++i) {
            if (r.GetUsedWriteMask() & (1u << i)) {
              fetched[r.storage_index][i] = false;
            }
          }
        }
      }
      if (alu.IsVectorOpDefaultNop()) {
        continue;
      }
      const InstructionResult& r = alu.vector_and_constant_result;
      // The move: max of one register with itself, same swizzle, no negation or absolute value.
      const InstructionOperand& a = alu.vector_operands[0];
      const InstructionOperand& b = alu.vector_operands[1];
      const bool move =
          alu.vector_opcode == ucode::AluVectorOpcode::kMax && alu.vector_operand_count == 2 &&
          a.storage_source == InstructionStorageSource::kRegister &&
          b.storage_source == InstructionStorageSource::kRegister &&
          a.storage_addressing_mode == InstructionStorageAddressingMode::kAbsolute &&
          b.storage_addressing_mode == InstructionStorageAddressingMode::kAbsolute &&
          a.storage_index == b.storage_index && a.storage_index < 64 && !a.is_negated &&
          !b.is_negated && !a.is_absolute_value && !b.is_absolute_value &&
          a.component_count == b.component_count &&
          std::memcmp(a.components, b.components, sizeof(a.components)) == 0 && !r.is_clamped;
      uint32_t mask = r.GetUsedWriteMask();
      bool value_fetched[4];
      for (uint32_t i = 0; i < 4; ++i) {
        SwizzleSource c = r.components[i];
        if (c > SwizzleSource::kW) {
          value_fetched[i] = true;  // constant 0 or 1
        } else {
          value_fetched[i] = move &&
                             fetched[a.storage_index][uint32_t(a.GetComponent(uint32_t(c))) & 3] &&
                             a.GetComponent(uint32_t(c)) <= SwizzleSource::kW;
        }
      }
      if (r.storage_target == InstructionStorageTarget::kPosition) {
        if (r.storage_addressing_mode != InstructionStorageAddressingMode::kAbsolute || !move) {
          return false;
        }
        for (uint32_t i = 0; i < 4; ++i) {
          if ((mask & (1u << i)) && !value_fetched[i]) {
            return false;
          }
        }
        position_written = position_written || mask;
      } else if (r.storage_target == InstructionStorageTarget::kRegister) {
        if (r.storage_addressing_mode != InstructionStorageAddressingMode::kAbsolute ||
            r.storage_index >= 64) {
          return false;
        }
        for (uint32_t i = 0; i < 4; ++i) {
          if (mask & (1u << i)) {
            fetched[r.storage_index][i] = value_fetched[i];
          }
        }
      }
    }
    if (exec.is_end) {
      return position_written;
    }
  }
  return false;
}

}  // namespace rex::graphics::fh1_clear_view
