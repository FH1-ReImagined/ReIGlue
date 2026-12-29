// FH1 (#1131, patch 1350): the device-lost report's list of the draws after the unfinished one,
// with how each was drawn, and the driver's report of the fault (VK_EXT_device_fault) in words
// (src/graphics/vulkan/fh1_device_lost_trail.h, header only, no GPU).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "fh1_device_lost_trail.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace t = rex::graphics::vulkan::fh1_device_lost_trail;

namespace {

bool Has(const std::string& s, const char* part) {
  return s.find(part) != std::string::npos;
}

void Print(const std::vector<std::string>& lines) {
  for (const std::string& line : lines)
    std::printf("%s\n", line.c_str());
}

// 1x, depth D24FS8 and color 0 2_10_10_10_FLOAT (the car paint's pass in #1131's report).
constexpr uint32_t kScenePass = (3u << 2) | (1u << 7) | (3u << 8);  // 0x38C

t::DrawFacts Strip() {
  t::DrawFacts f;
  f.guest_primitive = 0x06;  // triangle strip
  f.host_primitive = 0x06;
  f.indexed = true;
  f.primitive_restart = true;
  f.render_pass_key = kScenePass;
  return f;
}

t::DrawFacts Quads() {
  t::DrawFacts f;
  f.guest_primitive = 0x0D;  // quad list: line list with adjacency and a geometry shader
  f.host_primitive = 0x0D;
  f.render_pass_key = kScenePass;
  return f;
}

void TestFacts() {
  // The entry keeps the facts as recorded.
  static t::Trail trail;
  const uint32_t a = trail.Record(t::Kind::kDraw, 1, 1, 385, 0xD34Aull, 0xE9CDull, Strip());
  const t::DrawFacts f = trail.Find(a)->facts();
  assert(f.guest_primitive == 0x06 && f.host_primitive == 0x06 && f.indexed &&
         f.primitive_restart && f.host_vertex_shader == 0 && f.render_pass_key == kScenePass);
  // The old call (no facts): nothing is made up.
  const uint32_t b = trail.Record(t::Kind::kDraw, 1, 1, 3, 1, 2);
  assert(!trail.Find(b)->facts().guest_primitive && !trail.Find(b)->facts().indexed);

  // The geometry shader, as the pipeline cache chooses it.
  assert(std::string(t::GeometryShaderOf(Quads())) == "quad list");
  t::DrawFacts rect = Quads();
  rect.guest_primitive = rect.host_primitive = 0x08;
  assert(std::string(t::GeometryShaderOf(rect)) == "rectangle list");
  rect.host_vertex_shader = t::kHostVertexShaderRectangleListAsTriangleStrip;
  rect.host_primitive = 0x06;
  assert(!t::GeometryShaderOf(rect));  // expanded in the vertex shader instead
  t::DrawFacts patch = Quads();
  patch.host_vertex_shader = t::kHostVertexShaderDomainStart + 4;  // quad domain
  assert(!t::GeometryShaderOf(patch));                             // tessellated
  assert(!t::GeometryShaderOf(Strip()));
}

void TestFollowing() {
  // Submission 23962 as in #1131's report: draws 1-58 finished, 59 unfinished, then 942 more.
  static t::Trail trail;
  uint32_t finished = 0;
  for (uint32_t i = 1; i <= 1001; ++i) {
    t::DrawFacts f = i % 3 ? Strip() : Quads();
    if (i == 64)
      f.render_pass_key = 2;  // 4x, no attachments
    const uint32_t seq = i == 40 ? trail.Record(t::Kind::kResolve, 23962, 12201, 0, 0, 0)
                                 : trail.Record(t::Kind::kDraw, 23962, 12201, 100 + i,
                                                0xD000ull + i, i == 61 ? 0 : 0xE000ull + i, f);
    if (i == 58)
      finished = seq;
  }
  trail.Record(t::Kind::kDraw, 23963, 12201, 6, 1, 2, Strip());  // the next submission
  std::vector<std::string> lines = t::DescribeFollowing(trail, finished, 0);
  Print(lines);
  // The head line, the unfinished draw and 16 after it.
  assert(lines.size() == 1 + 1 + t::kFollowing);
  assert(Has(lines[0],
             "GPU breadcrumbs, in flight with the unfinished #59: it and the 16 recorded "
             "after it in submission 23962 (926 more after those); the GPU runs several "
             "at once"));
  assert(Has(lines[1],
             "GPU breadcrumbs, #59 (unfinished): draw 59 of 1001, VS 000000000000D03B, "
             "PS 000000000000E03B, 159 indices, triangle strip with primitive restart, "
             "no geometry shader, render pass 0x0000038C (1x, depth D24FS8, color 0 "
             "2_10_10_10_FLOAT)"));
  assert(Has(lines[2],
             "GPU breadcrumbs, #60 (+1): draw 60 of 1001, VS 000000000000D03C, PS "
             "000000000000E03C, 160 vertices, quad list, geometry shader (quad list), "
             "render pass 0x0000038C"));
  assert(!Has(lines[2], "(1x"));  // the same pass as the line before: the key only
  assert(Has(lines[3], "#61 (+2)") && Has(lines[3], "PS none"));
  // A new render pass is put in words, and the next line goes back to the scene's in words too.
  assert(Has(lines[6], "#64 (+5)") && Has(lines[6], "render pass 0x00000002 (4x, no attachments)"));
  assert(Has(lines[7], "#65 (+6)") && Has(lines[7], "render pass 0x0000038C (1x"));
  assert(Has(lines[17], "#75 (+16)"));

  // A submission shorter than the window: every entry after it, then the end of the submission.
  // The resolve is listed as one.
  lines = t::DescribeFollowing(trail, 36, 0);
  assert(Has(lines[4], "GPU breadcrumbs, #40 (+3): resolve 40 of 1001") && !Has(lines[4], "VS"));
  lines = t::DescribeFollowing(trail, 1001 - 6, 0);
  Print(lines);
  assert(lines.size() == 1 + 6);
  assert(Has(lines[0],
             "#996: it and the 5 recorded after it in submission 23962 (the end of the "
             "submission)"));
  assert(Has(lines[6], "#1001 (+5): draw 1001 of 1001"));
  // The unfinished draw is the last of its submission.
  lines = t::DescribeFollowing(trail, 1000, 0);
  assert(lines.size() == 2);
  assert(Has(lines[0],
             "the unfinished #1001: it is the last entry recorded in submission 23962, "
             "so the GPU had nothing after it of this submission"));
  // The last one recorded of all, in a submission of its own.
  lines = t::DescribeFollowing(trail, 1001, 0);
  assert(lines.size() == 2 && Has(lines[0],
                                  "#1002: it is the last entry recorded in submission "
                                  "23963"));
  // Everything finished, or the unfinished number no longer in the trail: nothing.
  assert(t::DescribeFollowing(trail, trail.last_recorded(), 0).empty());
  // Fewer lines on request.
  assert(t::DescribeFollowing(trail, finished, 23963, 8).size() == 1 + 1 + 8);

  // The newest submission on the queue: 23962 was submitted, so its draws are listed as before.
  assert(t::DescribeFollowing(trail, finished, 23962).size() == 1 + 1 + t::kFollowing);
  // The unfinished entry in a submission not handed to the queue yet (#1131's race evidence:
  // 23962 submitted and finished to its last draw, the next one still recorded): one line, no
  // draw listed as in flight.
  lines = t::DescribeFollowing(trail, 1001, 23962);
  Print(lines);
  assert(lines.size() == 1);
  assert(lines[0] ==
         "GPU breadcrumbs, the unfinished #1002 is in submission 23963, which had not been "
         "submitted yet (the newest submitted is 23962): every draw on the GPU had finished, so "
         "the hang was in other work on the queue (after the last draw of a submission, or the "
         "presenter's) or the loss did not come from a draw");
  assert(t::DescribeFollowing(trail, finished, 23961).size() == 1);
  // 0: the newest submitted is not known, so every entry is taken as submitted (as before).
  assert(t::DescribeFollowing(trail, finished, 0).size() == 1 + 1 + t::kFollowing);
}

void TestFaultQueryDecision() {
  // A driver call returned VK_ERROR_DEVICE_LOST: ask, also when the test hook fired too.
  assert(!t::DeviceFaultQuerySkipReason(true, false, false));
  assert(!t::DeviceFaultQuerySkipReason(true, true, false));
  // The loss was reported for another failure (vkQueueSubmit out of memory, ExecuteStreams):
  // the device is not lost, so no query, with the reason.
  const char* why = t::DeviceFaultQuerySkipReason(false, false, false);
  assert(why && Has(why, "no driver call returned VK_ERROR_DEVICE_LOST"));
  assert(t::DeviceFaultQuerySkipReason(false, false, true));  // the test switch alone: no
  // The made-up test loss: not asked, unless the test switch asks anyway.
  why = t::DeviceFaultQuerySkipReason(false, true, false);
  assert(why && Has(why, "FORZA_TEST_GPU_LOSS_AT_FRAME"));
  assert(!t::DeviceFaultQuerySkipReason(false, true, true));
}

void TestHungRangeKept() {
  // FH1 (1560): at 100 draws a submission the recorder goes on for about two frames (here 130
  // submissions) after the hung one; the report still has its draw index and its range.
  static t::Trail trail;
  uint32_t finished = 0;
  for (uint32_t i = 1; i <= 100; ++i) {
    const uint32_t seq = trail.Record(t::Kind::kDraw, 23962, 12201, 9, 1, 2, Strip());
    if (i == 58)
      finished = seq;
  }
  for (uint64_t s = 23963; s < 23963 + 130; ++s) {
    for (uint32_t i = 0; i < 100; ++i)
      trail.Record(t::Kind::kDraw, s, 12202 + (s - 23963) / 50, 9, 1, 2, Strip());
  }
  static_assert(t::Trail::kRanges >= 512, "the ranges must outlast two frames at 100");
  const std::string r = t::Describe(trail, "VK_AMD_buffer_marker", 0, finished);
  std::printf("%s\n", r.c_str());
  assert(Has(r, "unfinished: #59 (draw 59 of 100 in submission 23962"));
  assert(Has(r, "submission 23962 holds #1-#100"));
}

void TestWrap() {
  // The ring wraps: the unfinished entry sits in the last slot, the next ones in the first.
  static t::Trail trail;
  const uint32_t before = t::Trail::kEntries - 3;  // numbers 1 .. kEntries - 3
  for (uint32_t i = 0; i < before; ++i)
    trail.Record(t::Kind::kDraw, 1, 1, 3, 1, 2, Strip());
  for (uint32_t i = 0; i < 40; ++i)
    trail.Record(t::Kind::kDraw, 2, 2, 3, 0x100 + i, 2, Quads());
  // Numbers kEntries - 2 .. kEntries + 37 are submission 2; slot 0 holds kEntries now.
  const uint32_t unfinished = t::Trail::kEntries - 1;
  std::vector<std::string> lines = t::DescribeFollowing(trail, unfinished - 1, 0);
  assert(lines.size() == 1 + 1 + t::kFollowing);
  assert(Has(lines[0], "it and the 16 recorded after it in submission 2 (22 more after those)"));
  assert(Has(lines[1], "#16383 (unfinished): draw 2 of 40"));
  assert(Has(lines[2], "#16384 (+1): draw 3 of 40, VS 0000000000000102"));
  assert(Has(lines[3], "#16385 (+2): draw 4 of 40, VS 0000000000000103"));
  // The overwritten numbers are gone: the walk stops at a number the trail does not hold.
  for (uint32_t i = 0; i < t::Trail::kEntries; ++i)
    trail.Record(t::Kind::kDraw, 3, 3, 3, 1, 2);
  assert(t::DescribeFollowing(trail, unfinished - 1, 0).empty());
  // Entries recorded without facts still get their line, without the primitive part.
  lines = t::DescribeFollowing(trail, trail.last_recorded() - 2, 0);
  assert(lines.size() == 3 && Has(lines[1], "3 vertices") && !Has(lines[1], "geometry"));
}

void TestFault() {
  t::Fault f;
  f.result = -4;  // VK_ERROR_DEVICE_LOST
  std::vector<std::string> lines = t::DescribeFault(f);
  assert(
      lines.size() == 1 &&
      lines[0] ==
          "GPU fault info (VK_EXT_device_fault): the query failed (VkResult -4); the driver said "
          "nothing more");
  f = t::Fault();
  lines = t::DescribeFault(f);
  assert(lines.size() == 1 && Has(lines[0], "the driver reported nothing"));

  const char raw[] = {'p', 'a', 'g', 'e', '\n', 'f', 'a', 'u', 'l', 't', '\0', 'x'};
  f.description = t::CleanDriverText(raw, sizeof(raw));
  assert(f.description == "page?fault");
  f.addresses.push_back({1, 0x0000800012345678ull, 4096});
  f.addresses.push_back({6, 0x00001234ull, 0});
  f.addresses.push_back({9, 0x10, 1});
  f.vendors.push_back({"GCVM_L2_PROTECTION_FAULT_STATUS", 0x00040B3Aull, 0x1ull});
  f.result = 5;  // VK_INCOMPLETE
  lines = t::DescribeFault(f);
  Print(lines);
  assert(lines.size() == 1 + 3 + 1);
  assert(lines[0] ==
         "GPU fault info (VK_EXT_device_fault): \"page?fault\"; 3 addresses, 1 vendor "
         "record (the driver had more than it returned)");
  assert(lines[1] ==
         "GPU fault info, address 1 of 3: invalid read, 0x0000800012345678 (precision "
         "4096: 0x0000800012345000-0x0000800012345FFF)");
  assert(lines[2] ==
         "GPU fault info, address 2 of 3: instruction pointer (fault), "
         "0x0000000000001234 (precision 0)");
  assert(lines[3] == "GPU fault info, address 3 of 3: type 9, 0x0000000000000010 (precision 1)");
  assert(lines[4] ==
         "GPU fault info, vendor record 1 of 1: \"GCVM_L2_PROTECTION_FAULT_STATUS\", "
         "code 0x40B3A, data 0x1");
  // Only a description: the counts say none.
  t::Fault d;
  d.description = "hang";
  lines = t::DescribeFault(d);
  assert(lines.size() == 1 && Has(lines[0], "\"hang\"; 0 addresses, 0 vendor records") &&
         !Has(lines[0], "more than"));
}

}  // namespace

int main() {
  TestFacts();
  TestFollowing();
  TestWrap();
  TestHungRangeKept();
  TestFault();
  TestFaultQueryDecision();
  std::printf("device lost trail: OK\n");
  return 0;
}
