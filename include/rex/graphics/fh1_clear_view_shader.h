#pragma once
// FH1 #1221 (patch 1510): whether a vertex shader's position comes straight from its vertex fetches
// (rex/graphics/fh1_clear_view.h's position_from_fetch). The clear view's check of its vertices
// runs the shader on the CPU; for a pass-through shader the CPU's x, y and z are the GPU's bit for
// bit. A shader that computes its position is left to the stock path (z from arithmetic is not
// proven equal between the two).
#include <rex/graphics/fh1_clear_view.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>

namespace rex::graphics::fh1_clear_view {

// True when every write to the position export is a `max oPos, rN, rN` (the microcode's move) of
// all four components, each holding the result of a vertex fetch of 32-bit floats without an
// exponent adjustment (or a fetch's constant 0 or 1) at the time of the write (a co-issued scalar
// write lands after the vector one, as on the GPU); every full vertex fetch indexes with r0.x
// before anything writes r0; the control flow is plain execs (no conditions, predicates, loops,
// calls or jumps); no texture fetch; the position is written at least once and never by a scalar
// operation, with saturation or through a relative address.
bool PositionFromFetch(const Shader& vertex_shader);

// The classifier's fields from the registers of the draw being recorded and its normalized state
// (VulkanCommandProcessor::Fh1ClearViewVerdict); position_from_fetch is the caller's.
Fields FieldsFromRegisters(const RegisterFile& regs, reg::RB_DEPTHCONTROL normalized_depth_control,
                           uint32_t normalized_color_mask, bool pixel_shader, bool memexport,
                           bool position_from_fetch);

// The window and half-pixel offsets GetHostViewportInfo adds to a draw without clipping, which the
// classifier takes off the host viewport's Reach.
void ReachOffsets(const RegisterFile& regs, bool half_pixel_offset, float& offset_x,
                  float& offset_y);

}  // namespace rex::graphics::fh1_clear_view
