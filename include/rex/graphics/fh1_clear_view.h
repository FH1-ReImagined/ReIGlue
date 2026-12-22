#pragma once
// FH1 #1221 (patch 1510): Direct3D's clear view drawn on its 1x owner (Vulkan, host render
// targets). The parts without SDK types, for tests/fh1_clear_view_test.cpp and
// scripts/check_clear_view_on_owner.py (which compiles this header); the plugin side is in
// src/graphics/vulkan/command_processor.cpp (the classifier's inputs, the doubled viewport and
// scissor), render_target_cache.cpp (the render pass's sample count) and the shared
// pipeline/render_target/cache.cpp (the 1x key where it owns some of the range, as after
// Direct3D's 1x rectangles, and the 4x key none: a real 4x surface keeps its clears).
//
// The console's Direct3D clears a depth buffer through a second view of the same EDRAM tiles:
// after a 1x rectangle list it draws a rectangle list on a 4x surface of half the pitch at the
// same depth base, so each 4x pixel is a 2x2 block of 1x pixels (the 4x->1x transfer reads 1x
// pixel (2x + i, 2y + j) from sample i + 2j of 4x pixel (x, y)). The render target cache gave the
// view a 4x render target of its own: one 4x <- 1x transfer at the clear and one 1x <- 4x at the
// next draw. Drawn on the 1x owner at twice its coordinates instead, nothing changes owner and
// nothing is copied.
//
// It is exact (the 1x pixels equal what the 4x samples would give, depth and stencil bit for
// bit) when every sample's coverage and depth come out the same both ways:
// - Coverage: the host's standard 4x sample positions are (0.375, 0.125), (0.875, 0.375),
//   (0.125, 0.625) and (0.625, 0.875) of a 4x pixel; the doubled 1x pixel centres are at 0.25 and
//   0.75 of it. A vertical or horizontal edge on the half grid of the 4x pixels (k or k + 0.5,
//   window and half-pixel offsets included, both of which are on that grid) has every one of
//   them on the same side, so each 1x pixel is covered exactly when its 4x sample is. An edge
//   anywhere else (k + 0.25, say) splits a sample pair, and a slanted edge can pass through a
//   1x pixel centre that no 4x sample sits on. So: axis-aligned rectangles (each of the rectangle
//   list's triples three corners of one, as the host expands it by mirroring across the longest
//   edge) with all coordinates on the half grid, and the scissor doubled (it is in whole 4x
//   pixels).
// - Depth: one z for every vertex (window-space z, no viewport transform, no polygon offset), so
//   every sample and every pixel interpolates the same value; w is 1.
// - Nothing else written: depth only (no colour, no pixel shader, stencil off), z ALWAYS.
// Anything else is drawn as before (stock). So are draws the host cannot treat this way: see
// the guards in VulkanCommandProcessor::Fh1ClearViewCandidate.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace rex::graphics::fh1_clear_view {

// Guest register values used here (rex/graphics/xenos.h; command_processor.cpp checks them).
constexpr uint32_t kMsaa1X = 0, kMsaa4X = 2;
constexpr uint32_t kPrimitiveRectangleList = 8;
constexpr uint32_t kCompareAlways = 7;
// The largest 1x pitch a host render target takes here (twice the view's).
constexpr uint32_t kMaxPitch1x = 8192;
// The most vertices looked at (16 rectangles); a longer list is drawn as before.
constexpr uint32_t kMaxVertices = 48;
// The window coordinates' limit (the guest's 8192 scissor).
constexpr float kMaxCoordinate = 8192.0f;

// What a draw is, from its registers (filled by the plugin, normalized as the draw uses them).
struct Fields {
  uint32_t msaa = 0;                       // RB_SURFACE_INFO msaa_samples
  uint32_t surface_pitch = 0;              // RB_SURFACE_INFO, in 4x pixels for the view
  uint32_t primitive_type = 0;             // VGT_DRAW_INITIATOR
  bool clip_disable = false;               // PA_CL_CLIP_CNTL
  uint32_t vte = 0;                        // PA_CL_VTE_CNTL
  bool z_enable = false, z_write = false;  // the normalized RB_DEPTHCONTROL
  uint32_t z_function = 0;
  bool stencil_enable = false;
  uint32_t color_mask = 0;    // the normalized colour mask, all four render targets
  bool pixel_shader = false;  // the draw runs a guest pixel shader
  bool poly_offset = false;   // PA_SU_SC_MODE_CNTL poly_offset_front/back/para_enable
  bool memexport = false;     // the vertex shader exports to memory
};

enum class Verdict : uint8_t {
  kOnOwner,   // drawn on the 1x owner at twice its coordinates
  kNotView,   // not a 4x window-space rectangle list writing depth with ALWAYS: not counted
  kStencil,   // stencil test or writes on
  kColor,     // writes colour or runs a pixel shader
  kState,     // a viewport transform, polygon offset, memory export or a pitch past the limit
  kHost,      // a host state it is not checked for (VR stereo, render scale, the split, ...)
  kVertices,  // the vertices could not be read on the CPU, or too many, or killed
  kGrid,      // a coordinate off the half grid of the 4x pixels, or out of range
  kShape,     // not axis-aligned rectangles
  kDepth,     // z not one value in 0...1, or w not 1
  kOwner,     // the 1x key owns none of the range, or the 4x key some (a real 4x surface)
  kOff,       // vulkan_clear_view_on_owner is off (only the registers are looked at)
  kCount,
};

inline const char* VerdictName(Verdict v) {
  switch (v) {
    case Verdict::kOnOwner:
      return "on owner";
    case Verdict::kNotView:
      return "not a view";
    case Verdict::kStencil:
      return "stencil";
    case Verdict::kColor:
      return "colour";
    case Verdict::kState:
      return "state";
    case Verdict::kHost:
      return "host";
    case Verdict::kVertices:
      return "vertices";
    case Verdict::kGrid:
      return "grid";
    case Verdict::kShape:
      return "shape";
    case Verdict::kDepth:
      return "depth";
    case Verdict::kOwner:
      return "owner";
    case Verdict::kOff:
      return "switched off";
    default:
      return "?";
  }
}

// PA_CL_VTE_CNTL: x, y and z in window space as the vertex shader gives them (vtx_xy_fmt,
// vtx_z_fmt; no viewport scale or offset on any axis). vtx_w0_fmt is not looked at: w must be 1.
constexpr uint32_t kVteWindowSpaceMask = 0x33F;
constexpr uint32_t kVteWindowSpace = 0x300;

// The registers alone: a clear view and whether it may go to the owner (the vertices and the
// host decide the rest).
inline Verdict CheckFields(const Fields& f) {
  if (f.msaa != kMsaa4X || f.primitive_type != kPrimitiveRectangleList || !f.clip_disable ||
      (f.vte & 0x300) != 0x300 || !f.z_enable || !f.z_write || f.z_function != kCompareAlways) {
    return Verdict::kNotView;
  }
  if (f.stencil_enable) {
    return Verdict::kStencil;
  }
  if (f.color_mask || f.pixel_shader) {
    return Verdict::kColor;
  }
  if ((f.vte & kVteWindowSpaceMask) != kVteWindowSpace || f.poly_offset || f.memexport ||
      !f.surface_pitch || f.surface_pitch * 2 > kMaxPitch1x) {
    return Verdict::kState;
  }
  return Verdict::kOnOwner;
}

// A vertex as the vertex shader exports it (the CPU's run of it).
struct Vertex {
  float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
  bool has_xy = false, has_z = false, has_w = false;
  bool killed = false;
};

inline bool OnHalfGrid(float v) {
  if (!(std::fabs(v) <= kMaxCoordinate)) {  // also NaN
    return false;
  }
  float twice = v * 2.0f;  // exact: |v| <= 8192
  return twice == std::floor(twice);
}

// The window-space rectangle list's vertices, in order (3 a rectangle).
inline Verdict CheckVertices(const Vertex* v, uint32_t count) {
  if (!count || count % 3 || count > kMaxVertices) {
    return Verdict::kVertices;
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (v[i].killed || !v[i].has_xy || !v[i].has_z) {
      return Verdict::kVertices;
    }
  }
  for (uint32_t i = 0; i < count; ++i) {
    if (!OnHalfGrid(v[i].x) || !OnHalfGrid(v[i].y)) {
      return Verdict::kGrid;
    }
  }
  for (uint32_t r = 0; r < count; r += 3) {
    const Vertex* t = v + r;
    // Two distinct x, two distinct y, three distinct points: three corners of one axis-aligned
    // rectangle, so its longest edge is the diagonal and the mirrored fourth vertex the corner
    // left (both the geometry shader's and the vertex shader's rectangle expansion).
    bool x01 = t[0].x == t[1].x, x02 = t[0].x == t[2].x, x12 = t[1].x == t[2].x;
    bool y01 = t[0].y == t[1].y, y02 = t[0].y == t[2].y, y12 = t[1].y == t[2].y;
    int x_pairs = int(x01) + int(x02) + int(x12), y_pairs = int(y01) + int(y02) + int(y12);
    if (x_pairs != 1 || y_pairs != 1 || (x01 && y01) || (x02 && y02) || (x12 && y12)) {
      return Verdict::kShape;
    }
  }
  uint32_t z_bits;
  std::memcpy(&z_bits, &v[0].z, sizeof(z_bits));
  if (!(v[0].z >= 0.0f && v[0].z <= 1.0f)) {
    return Verdict::kDepth;
  }
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t bits;
    std::memcpy(&bits, &v[i].z, sizeof(bits));
    if (bits != z_bits || (v[i].has_w && v[i].w != 1.0f)) {
      return Verdict::kDepth;
    }
  }
  return Verdict::kOnOwner;
}

// The doubling: the host viewport as at a render scale twice the draw's (with half its bounds,
// so the host viewport stays inside the device's), and the scissor, in whole 4x pixels, doubled.
constexpr uint32_t kScaleShift = 1;
inline void DoubleScissor(uint32_t& offset, uint32_t& extent) {
  offset <<= kScaleShift;
  extent <<= kScaleShift;
}

// The draws counted (the minute line).
struct Counts {
  uint64_t verdicts[size_t(Verdict::kCount)] = {};
  uint64_t candidates() const {
    uint64_t n = 0;
    for (size_t i = 0; i < size_t(Verdict::kCount); ++i) {
      if (i != size_t(Verdict::kNotView)) {
        n += verdicts[i];
      }
    }
    return n;
  }
};

}  // namespace rex::graphics::fh1_clear_view
