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
  // r0.x holds the vertex index when the shader starts: a full fetch must index with it untouched.
  bool r0_written = false;
  bool position_written = false;
  auto note_register_write = [&](uint32_t index, uint32_t mask) {
    if (index == 0 && mask) {
      r0_written = true;
    }
  };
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
        // The index: r0.x as the shader got it (a computed index is not a pass-through).
        if (!vfetch.is_mini_fetch) {
          const InstructionOperand& index = vfetch.operands[0];
          if (index.storage_source != InstructionStorageSource::kRegister ||
              index.storage_addressing_mode != InstructionStorageAddressingMode::kAbsolute ||
              index.storage_index != 0 || index.components[0] != SwizzleSource::kX || r0_written) {
            return false;
          }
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
        note_register_write(result.storage_index, mask);
        continue;
      }
      const auto& op = *reinterpret_cast<const ucode::AluInstruction*>(op_dwords);
      ParsedAluInstruction alu;
      ParseAluInstruction(op, xenos::ShaderType::kVertex, alu);
      if (alu.is_predicated) {
        return false;
      }
      // The vector part first, then the scalar part, as the GPU stores them (the translators and
      // the interpreter): a scalar write to a register the vector move filled leaves it computed.
      // The scalar part never writes the position; a register it writes is computed.
      const bool scalar_writes = !alu.IsScalarOpDefaultNop();
      if (scalar_writes &&
          alu.scalar_result.storage_target == InstructionStorageTarget::kPosition) {
        return false;
      }
      auto apply_scalar = [&]() -> bool {
        if (!scalar_writes) {
          return true;
        }
        const InstructionResult& r = alu.scalar_result;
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
          note_register_write(r.storage_index, r.GetUsedWriteMask());
        }
        return true;
      };
      if (alu.IsVectorOpDefaultNop()) {
        if (!apply_scalar()) {
          return false;
        }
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
        // All four components in one write: the CPU's run takes w as written, never a default.
        if (mask != 0b1111) {
          return false;
        }
        for (uint32_t i = 0; i < 4; ++i) {
          if (!value_fetched[i]) {
            return false;
          }
        }
        position_written = true;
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
        note_register_write(r.storage_index, mask);
      }
      if (!apply_scalar()) {
        return false;
      }
    }
    if (exec.is_end) {
      return position_written;
    }
  }
  return false;
}

Fields FieldsFromRegisters(const RegisterFile& regs, reg::RB_DEPTHCONTROL normalized_depth_control,
                           uint32_t normalized_color_mask, bool pixel_shader, bool memexport,
                           bool position_from_fetch) {
  Fields f;
  const auto surface = regs.Get<reg::RB_SURFACE_INFO>();
  f.msaa = uint32_t(surface.msaa_samples);
  f.surface_pitch = surface.surface_pitch;
  f.primitive_type = uint32_t(regs.Get<reg::VGT_DRAW_INITIATOR>().prim_type);
  f.clip_disable = regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable;
  f.vte = regs.Get<reg::PA_CL_VTE_CNTL>().value;
  f.z_enable = normalized_depth_control.z_enable;
  f.z_write = normalized_depth_control.z_write_enable;
  f.z_function = uint32_t(normalized_depth_control.zfunc);
  f.stencil_enable = normalized_depth_control.stencil_enable;
  f.color_mask = normalized_color_mask;
  f.pixel_shader = pixel_shader;
  const auto mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  f.poly_offset =
      mode.poly_offset_front_enable || mode.poly_offset_back_enable || mode.poly_offset_para_enable;
  f.non_solid_fill = mode.poly_mode == xenos::PolygonModeEnable::kDualMode &&
                     (mode.polymode_front_ptype != xenos::PolygonType::kTriangles ||
                      mode.polymode_back_ptype != xenos::PolygonType::kTriangles);
  f.memexport = memexport;
  f.depth_format = uint32_t(regs.Get<reg::RB_DEPTH_INFO>().depth_format);
  f.position_from_fetch = position_from_fetch;
  return f;
}

void ReachOffsets(const RegisterFile& regs, bool half_pixel_offset, float& offset_x,
                  float& offset_y) {
  offset_x = offset_y = 0.0f;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable) {
    offset_x += float(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_x_offset);
    offset_y += float(regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset);
  }
  if (half_pixel_offset &&
      regs.Get<reg::PA_SU_VTX_CNTL>().pix_center == xenos::PixelCenter::kD3DZero) {
    offset_x += 0.5f;
    offset_y += 0.5f;
  }
}

}  // namespace rex::graphics::fh1_clear_view
