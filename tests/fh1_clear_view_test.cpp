// FH1 (1510, #1221): the clear view classifier's parts without the GPU
// (rex/graphics/fh1_clear_view.h): the registers of Direct3D's clear view (the sun shadow map's,
// as traced: 4x pitch 520, depth only, z ALWAYS with writes, stencil off, window-space x, y and z)
// and the vertex checks (rectangles on the half grid of the 4x pixels, one depth). Whether the
// accepted shapes are exact on a GPU is scripts/check_clear_view_on_owner.py's question.
#include <rex/graphics/fh1_clear_view.h>

#include <cmath>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace cv = rex::graphics::fh1_clear_view;

#define CHECK(x)                                                            \
  do {                                                                      \
    if (!(x)) {                                                             \
      std::fprintf(stderr, "clear view: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                         \
    }                                                                       \
  } while (false)

namespace {

cv::Fields ShadowClearView() {
  cv::Fields f;
  f.msaa = cv::kMsaa4X;
  f.surface_pitch = 520;
  f.primitive_type = cv::kPrimitiveRectangleList;
  f.clip_disable = true;
  f.vte = 0x300;
  f.z_enable = true;
  f.z_write = true;
  f.z_function = cv::kCompareAlways;
  f.depth_format = cv::kDepthFormatD24S8;
  f.position_from_fetch = true;
  return f;
}

void Fields() {
  CHECK(cv::CheckFields(ShadowClearView()) == cv::Verdict::kOnOwner);
  cv::Fields f = ShadowClearView();
  f.msaa = cv::kMsaa1X;  // the 1x rectangle list before it: not a view
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.msaa = 1;  // 2x
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.primitive_type = 4;  // a triangle list
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.z_function = 3;  // LEQUAL: the shadow draws
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.z_write = false;
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.clip_disable = false;
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.vte = 0x200;  // projected x and y
  CHECK(cv::CheckFields(f) == cv::Verdict::kNotView);
  f = ShadowClearView();
  f.stencil_enable = true;  // the scene's depth and stencil clear views
  CHECK(cv::CheckFields(f) == cv::Verdict::kStencil);
  f = ShadowClearView();
  f.color_mask = 0xF;
  CHECK(cv::CheckFields(f) == cv::Verdict::kColor);
  f = ShadowClearView();
  f.pixel_shader = true;
  CHECK(cv::CheckFields(f) == cv::Verdict::kColor);
  f = ShadowClearView();
  f.vte = 0x33F;  // window space with a viewport transform
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.vte = 0x301;
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.vte = 0x700;  // vtx_w0_fmt is left to the vertices (w must be 1)
  CHECK(cv::CheckFields(f) == cv::Verdict::kOnOwner);
  f = ShadowClearView();
  f.poly_offset = true;
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.memexport = true;
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.non_solid_fill = true;  // dual mode with a point or line polymode: wireframe
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.depth_format = 1;  // D24FS8: not drawn in a test yet
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.position_from_fetch = false;  // a computed position
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f = ShadowClearView();
  f.surface_pitch = 4096;  // 1x 8192: the limit
  CHECK(cv::CheckFields(f) == cv::Verdict::kOnOwner);
  f.surface_pitch = 4097;
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
  f.surface_pitch = 0;
  CHECK(cv::CheckFields(f) == cv::Verdict::kState);
}

cv::Vertex V(float x, float y, float z = 1.0f) {
  cv::Vertex v;
  v.x = x;
  v.y = y;
  v.z = z;
  v.has_xy = v.has_z = true;
  return v;
}

void Rectangle(cv::Vertex* out, float x0, float y0, float x1, float y1, float z = 1.0f) {
  out[0] = V(x0, y0, z);
  out[1] = V(x1, y0, z);
  out[2] = V(x0, y1, z);
}

void Vertices() {
  cv::Vertex v[cv::kMaxVertices + 3];
  // The whole 4x view (520x1264), a quadrant, the corners in any order, a corner at the origin.
  Rectangle(v, 0, 0, 520, 1264);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  Rectangle(v, 256, 256, 512, 512, 0.0f);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  v[0] = V(512, 512);
  v[1] = V(256, 256);
  v[2] = V(256, 512);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  // Half-pixel corners (odd 1x edges) and D3D's -0.5 corners.
  Rectangle(v, 0.5f, 0, 260.5f, 300.5f);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  Rectangle(v, -0.5f, -0.5f, 519.5f, 1263.5f);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  // Two rectangles.
  Rectangle(v, 0, 0, 10, 10);
  Rectangle(v + 3, 10, 0, 20, 10);
  CHECK(cv::CheckVertices(v, 6) == cv::Verdict::kOnOwner);
  // Off the half grid: a quarter pixel, a hair off, NaN, past the guest's range.
  Rectangle(v, 0.25f, 0, 10, 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kGrid);
  Rectangle(v, 0, 0, 10, std::nextafter(10.0f, 11.0f));
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kGrid);
  Rectangle(v, 0, 0, std::numeric_limits<float>::quiet_NaN(), 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kGrid);
  Rectangle(v, 0, 0, 8192.5f, 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kGrid);
  Rectangle(v, -8192, 0, 8192, 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  // Not axis-aligned rectangles: a slanted triangle, three in a line, a repeated corner.
  v[0] = V(0, 0);
  v[1] = V(10, 0);
  v[2] = V(5, 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kShape);
  v[0] = V(0, 0);
  v[1] = V(10, 0);
  v[2] = V(20, 0);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kShape);
  v[0] = V(0, 0);
  v[1] = V(0, 0);
  v[2] = V(10, 10);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kShape);
  v[0] = V(0, 0);
  v[1] = V(10, 10);
  v[2] = V(20, 20);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kShape);
  // Depth: one value in 0...1, bit for bit; w 1.
  Rectangle(v, 0, 0, 10, 10, 0.5f);
  v[2].z = std::nextafter(0.5f, 1.0f);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kDepth);
  Rectangle(v, 0, 0, 10, 10, 0.0f);
  v[1].z = -0.0f;  // equal as a number, not as bits
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kDepth);
  Rectangle(v, 0, 0, 10, 10, 1.5f);
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kDepth);
  Rectangle(v, 0, 0, 10, 10, 0.25f);
  v[0].has_w = true;
  v[0].w = 2.0f;
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kDepth);
  v[0].w = 1.0f;
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kOnOwner);
  Rectangle(v, 0, 0, 10, 10);
  Rectangle(v + 3, 10, 0, 20, 10, 0.5f);  // two rectangles, two depths
  CHECK(cv::CheckVertices(v, 6) == cv::Verdict::kDepth);
  // What the CPU could not give.
  Rectangle(v, 0, 0, 10, 10);
  CHECK(cv::CheckVertices(v, 0) == cv::Verdict::kVertices);
  CHECK(cv::CheckVertices(v, 2) == cv::Verdict::kVertices);
  v[1].killed = true;
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kVertices);
  Rectangle(v, 0, 0, 10, 10);
  v[2].has_z = false;
  CHECK(cv::CheckVertices(v, 3) == cv::Verdict::kVertices);
  for (uint32_t i = 0; i < cv::kMaxVertices + 3; i += 3) {
    Rectangle(v + i, 0, 0, 10, 10);
  }
  CHECK(cv::CheckVertices(v, cv::kMaxVertices) == cv::Verdict::kOnOwner);
  CHECK(cv::CheckVertices(v, cv::kMaxVertices + 3) == cv::Verdict::kVertices);
}

void Reach() {
  // The host viewport without clipping reaches min(8192, bound / 2) window coordinates with the
  // device's full bound (kBoundsShift 0): the whole 1x target at the Vulkan minimum of 4096.
  CHECK(cv::kBoundsShift == 0);
  CHECK(cv::Reach(16384) == 8192.0f);
  CHECK(cv::Reach(32768) == 8192.0f);
  CHECK(cv::Reach(8192) == 4096.0f);
  CHECK(cv::Reach(4096) == 2048.0f);
  cv::Vertex v[3];
  Rectangle(v, 0, 0, 520, 1264);
  CHECK(cv::CheckVertices(v, 3, cv::Reach(4096) - 0.5f, cv::Reach(4096) - 0.5f) ==
        cv::Verdict::kOnOwner);
  Rectangle(v, 0, 0, 520, 2048);  // at the reach less the half-pixel offset: past it
  CHECK(cv::CheckVertices(v, 3, cv::Reach(4096) - 0.5f, cv::Reach(4096) - 0.5f) ==
        cv::Verdict::kGrid);
  Rectangle(v, 0, 0, 520, 2047.5f);  // exactly at it
  CHECK(cv::CheckVertices(v, 3, cv::Reach(4096) - 0.5f, cv::Reach(4096) - 0.5f) ==
        cv::Verdict::kOnOwner);
}

void Doubling() {
  uint32_t offset = 3, extent = 517;
  cv::DoubleScissor(offset, extent);
  CHECK(offset == 6 && extent == 1034);
  cv::Counts c;
  c.verdicts[size_t(cv::Verdict::kOnOwner)] = 5;
  c.verdicts[size_t(cv::Verdict::kNotView)] = 100;
  c.verdicts[size_t(cv::Verdict::kStencil)] = 2;
  CHECK(c.candidates() == 7);
  // The minute line: written for a view on its owner or a reason worth seeing, not for the host's
  // settings or stencil alone (1590).
  CHECK(c.WorthAMinuteLine());
  cv::Counts host_only;
  host_only.verdicts[size_t(cv::Verdict::kHost)] = 40;
  host_only.verdicts[size_t(cv::Verdict::kStencil)] = 60;
  host_only.verdicts[size_t(cv::Verdict::kNotView)] = 1000;
  CHECK(host_only.candidates() == 100 && !host_only.WorthAMinuteLine());
  CHECK(!cv::Counts().WorthAMinuteLine());
  for (cv::Verdict v :
       {cv::Verdict::kOnOwner, cv::Verdict::kColor, cv::Verdict::kState, cv::Verdict::kVertices,
        cv::Verdict::kGrid, cv::Verdict::kShape, cv::Verdict::kDepth, cv::Verdict::kOwner}) {
    cv::Counts one = host_only;
    one.verdicts[size_t(v)] = 1;
    CHECK(one.WorthAMinuteLine());
  }
  for (size_t i = 0; i < size_t(cv::Verdict::kCount); ++i) {
    CHECK(cv::VerdictName(cv::Verdict(i))[0] != '?');
  }
}

}  // namespace

int main() {
  Fields();
  Vertices();
  Reach();
  Doubling();
  std::printf("clear view: all checks passed\n");
  return 0;
}
