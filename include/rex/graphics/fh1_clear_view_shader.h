#pragma once
// FH1 #1221 (patch 1510): whether a vertex shader's position comes straight from its vertex fetches
// (rex/graphics/fh1_clear_view.h's position_from_fetch). The clear view's check of its vertices
// runs the shader on the CPU; for a pass-through shader the CPU's x, y and z are the GPU's bit for
// bit. A shader that computes its position is left to the stock path (z from arithmetic is not
// proven equal between the two).
#include <rex/graphics/pipeline/shader/shader.h>

namespace rex::graphics::fh1_clear_view {

// True when every write to the position export is a `max oPos, rN, rN` (the microcode's move)
// whose used components hold the result of a vertex fetch of 32-bit floats without an exponent
// adjustment (or a fetch's constant 0 or 1), at the time of the write; the control flow is plain
// execs (no conditions, predicates, loops, calls or jumps); no texture fetch; the position is
// written at least once and never by a scalar operation, with saturation or through a relative
// address.
bool PositionFromFetch(const Shader& vertex_shader);

}  // namespace rex::graphics::fh1_clear_view
