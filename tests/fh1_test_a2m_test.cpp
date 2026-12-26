// FH1 (1570): FORZA_TEST_A2M's parts without the GPU (src/graphics/fh1_test_a2m.h): the values
// it takes (log, off, nodither; unset, empty and anything else leave it off), what each mode does
// to the alpha-to-mask system constant, the dithered rule, the combination lines, the cap and the
// counting past it, the per-combination counts and the 10 s lines.
#include "../src/graphics/fh1_test_a2m.h"

#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace a2m = rex::graphics::fh1_test_a2m;
namespace reg = rex::graphics::reg;
namespace xenos = rex::graphics::xenos;

static_assert(uint32_t(xenos::MsaaSamples::k1X) == 0);
static_assert(uint32_t(xenos::MsaaSamples::k2X) == 1);
static_assert(uint32_t(xenos::MsaaSamples::k4X) == 2);

#define CHECK(x)                                                          \
  do {                                                                    \
    if (!(x)) {                                                           \
      std::fprintf(stderr, "test a2m: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                       \
    }                                                                     \
  } while (false)

namespace {

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

// RB_COLORCONTROL from its fields (registers.h).
uint32_t ColorControl(bool a2m_on, uint32_t o0, uint32_t o1, uint32_t o2, uint32_t o3,
                      bool alpha_test = false, uint32_t alpha_func = 0) {
  reg::RB_COLORCONTROL c;
  c.value = 0;
  c.alpha_func = xenos::CompareFunction(alpha_func);
  c.alpha_test_enable = alpha_test;
  c.alpha_to_mask_enable = a2m_on;
  c.alpha_to_mask_offset0 = o0;
  c.alpha_to_mask_offset1 = o1;
  c.alpha_to_mask_offset2 = o2;
  c.alpha_to_mask_offset3 = o3;
  return c.value;
}

// The constant as both command processors make it from the register (the enable bit and the
// offsets of bits 24-31).
uint32_t Constant(uint32_t colorcontrol) {
  reg::RB_COLORCONTROL c;
  c.value = colorcontrol;
  return c.alpha_to_mask_enable ? (c.value >> 24) | (UINT32_C(1) << 8) : 0;
}

void Parse() {
  a2m::Mode mode = a2m::Mode::kOff;
  CHECK(a2m::Parse(nullptr, &mode) == a2m::Parsed::kUnset);
  CHECK(a2m::Parse("", &mode) == a2m::Parsed::kUnset);
  CHECK(mode == a2m::Mode::kOff);  // untouched
  CHECK(a2m::Parse("log", &mode) == a2m::Parsed::kSet && mode == a2m::Mode::kLog);
  CHECK(a2m::Parse("off", &mode) == a2m::Parsed::kSet && mode == a2m::Mode::kOff);
  CHECK(a2m::Parse("nodither", &mode) == a2m::Parsed::kSet && mode == a2m::Mode::kNoDither);
  // Anything else stays off (the caller warns).
  for (const char* junk :
       {"1", "0", "on", "OFF", "Log", "log ", " off", "nodither2", "no", "maybe"}) {
    mode = a2m::Mode::kLog;
    CHECK(a2m::Parse(junk, &mode) == a2m::Parsed::kJunk);
    CHECK(mode == a2m::Mode::kLog);
  }
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kLog), "log") == 0);
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kOff), "off") == 0);
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kNoDither), "nodither") == 0);
}

void Offsets() {
  // The register layout: offsets 3,1,0,2 with alpha to mask on is 0x87000010.
  CHECK(ColorControl(true, 3, 1, 0, 2) == 0x87000010u);
  CHECK(ColorControl(true, 2, 2, 2, 2) == 0xAA000010u);
  const uint32_t dithered = Constant(ColorControl(true, 3, 1, 0, 2));
  CHECK(dithered == 0x187);
  CHECK(a2m::Apply(a2m::Mode::kLog, dithered) == 0x187);
  CHECK(a2m::Apply(a2m::Mode::kOff, dithered) == 0);
  CHECK(a2m::Apply(a2m::Mode::kNoDither, dithered) == 0x1AA);
  // Undithered already: nodither changes nothing.
  CHECK(a2m::Apply(a2m::Mode::kNoDither, Constant(ColorControl(true, 2, 2, 2, 2))) == 0x1AA);
  // Offsets 0, 0, 0, 0 (enable bit set, value 0x100): not mistaken for "off".
  CHECK(a2m::Apply(a2m::Mode::kNoDither, 0x100) == 0x1AA);
  CHECK(a2m::Apply(a2m::Mode::kOff, 0x100) == 0);
  // Alpha to mask off in the register: every mode leaves the 0 alone.
  for (a2m::Mode mode : {a2m::Mode::kLog, a2m::Mode::kOff, a2m::Mode::kNoDither}) {
    CHECK(a2m::Apply(mode, Constant(ColorControl(false, 3, 1, 0, 2))) == 0);
    CHECK(a2m::Apply(mode, 0) == 0);
  }
}

void DitheredRule() {
  CHECK(a2m::Dithered(0x87));   // 3,1,0,2
  CHECK(!a2m::Dithered(0xAA));  // 2,2,2,2
  CHECK(!a2m::Dithered(0x00));  // 0,0,0,0
  CHECK(!a2m::Dithered(0xFF));  // 3,3,3,3
  CHECK(a2m::Dithered(0xAB));   // 3,2,2,2
  CHECK(a2m::Dithered(0x6A));   // 2,2,2,1
}

a2m::DrawFacts Facts(uint64_t ps, uint32_t msaa, uint32_t colorcontrol) {
  a2m::DrawFacts f;
  f.pixel_shader = ps;
  f.vertex_shader = 0x25DFE108A4731139ull;
  f.writes_color0 = 1;
  f.colorcontrol = colorcontrol;
  f.color_mask = 0;
  f.depthcontrol = 0x087087E7u;
  f.blendcontrol0 = 0x00010001u;
  f.alpha_ref = 0x3E800000u;  // 0.25f
  f.surface_info = (msaa << 16) | 1280;
  f.color_info = (uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT) << 16) | 5;
  f.edram_mode = uint32_t(xenos::EdramMode::kColorDepth);
  f.host_pixel_shader = 1;
  return f;
}

void Lines() {
  // Offsets 3,1,0,2, alpha to mask on, alpha test off with function 4 (0x87000014).
  const uint32_t cc = ColorControl(true, 3, 1, 0, 2, false, 4);
  CHECK(cc == 0x87000014u);
  a2m::Watch w(a2m::Mode::kOff, 1000);
  std::string line;
  // First draw of a combination: a line, and the value the mode gives.
  CHECK(w.Draw(Facts(0x1122334455667788ull, 0, cc), Constant(cc), 42, &line) == 0);
  CHECK(Has(line,
            "FORZA_TEST_A2M: alpha-to-mask combination 1 in frame 42: pixel shader "
            "1122334455667788 (writes colour 0: yes; host pixel shader: yes), vertex shader "
            "25DFE108A4731139, RB_MODECONTROL EDRAM mode 4 (colour+depth), 1x MSAA, offsets "
            "3,1,0,2, RB_COLORCONTROL 87000014 (alpha test off, function 4), "
            "RB_COLOR_MASK 00000000, RB_DEPTHCONTROL 087087E7, RB_BLENDCONTROL0 00010001, "
            "RB_ALPHA_REF 0.25, RB_SURFACE_INFO 00000500 (pitch 1280), RB_COLOR_INFO "
            "00030005 (base tile 5, format 3); the shaders get 000"));
  // The same combination again: no line, counted, its last frame kept.
  line.clear();
  w.Draw(Facts(0x1122334455667788ull, 0, cc), Constant(cc), 43, &line);
  CHECK(line.empty());
  CHECK(w.draws_of(0) == 2 && w.last_frame_of(0) == 43);
  // The alpha test's bits are part of the key now (the alpha test on: a new combination).
  const uint32_t tested = ColorControl(true, 3, 1, 0, 2, true, 4);
  w.Draw(Facts(0x1122334455667788ull, 0, tested), Constant(tested), 43, &line);
  CHECK(Has(line, "combination 2 in frame 43") && Has(line, "(alpha test on, function 4)"));
  // So are the colour mask, the depth control and the vertex shader.
  a2m::DrawFacts masked = Facts(0x1122334455667788ull, 0, cc);
  masked.color_mask = 0xF;
  line.clear();
  w.Draw(masked, Constant(cc), 44, &line);
  CHECK(Has(line, "combination 3 in frame 44") && Has(line, "RB_COLOR_MASK 0000000F"));
  a2m::DrawFacts other_vs = Facts(0x1122334455667788ull, 0, cc);
  other_vs.vertex_shader = 7;
  other_vs.writes_color0 = -1;
  line.clear();
  w.Draw(other_vs, Constant(cc), 44, &line);
  CHECK(Has(line, "combination 4 in frame 44") &&
        Has(line,
            "(writes colour 0: unknown; host pixel shader: yes), vertex shader "
            "0000000000000007"));
  // And the EDRAM mode: a depth-only draw, where the host takes no pixel shader.
  a2m::DrawFacts depth_only = Facts(0x1122334455667788ull, 0, cc);
  depth_only.edram_mode = uint32_t(xenos::EdramMode::kDepthOnly);
  depth_only.host_pixel_shader = 0;
  line.clear();
  w.Draw(depth_only, Constant(cc), 44, &line);
  CHECK(Has(line, "combination 5 in frame 44") &&
        Has(line, "(writes colour 0: yes; host pixel shader: no)") &&
        Has(line, "RB_MODECONTROL EDRAM mode 5 (depth only)"));
  CHECK(std::strcmp(a2m::EdramModeName(uint32_t(xenos::EdramMode::kCopy)), "copy") == 0);
  CHECK(std::strcmp(a2m::EdramModeName(uint32_t(xenos::EdramMode::kNoOperation)), "no operation") ==
        0);
  CHECK(std::strcmp(a2m::EdramModeName(3), "unknown") == 0);
  // Another MSAA: a new line.
  line.clear();
  w.Draw(Facts(0x1122334455667788ull, 2, cc), Constant(cc), 45, &line);
  CHECK(Has(line, "combination 6 in frame 45") && Has(line, "4x MSAA"));
  CHECK(w.named() == 6 && w.combinations() == 6);
  CHECK(w.count(0) == 6 && w.count(1) == 0 && w.count(2) == 1);

  // nodither: the line names the value the shaders get.
  a2m::Watch n(a2m::Mode::kNoDither, 0);
  line.clear();
  CHECK(n.Draw(Facts(7, 0, cc), 0x187, 1, &line) == 0x1AA);
  CHECK(Has(line, "the shaders get 1AA"));
}

void Cap() {
  // kMaxLines named, then one line that says so, then nothing; the rest still counted.
  const uint32_t cc = ColorControl(true, 2, 2, 2, 2);
  a2m::Watch c(a2m::Mode::kLog, 0);
  std::string line;
  uint32_t lines = 0, cap_lines = 0;
  for (uint64_t ps = 1; ps <= 300; ++ps) {
    line.clear();
    CHECK(c.Draw(Facts(ps, 0, cc), 0x1AA, ps, &line) == 0x1AA);
    if (Has(line, "alpha-to-mask combination"))
      ++lines;
    if (Has(line,
            "naming stopped in frame 257, after 256 combinations; more are counted but not "
            "named"))
      ++cap_lines;
  }
  CHECK(lines == a2m::kMaxLines);
  CHECK(cap_lines == 1);
  CHECK(c.named() == a2m::kMaxLines);
  CHECK(c.combinations() == 300);
  // A combination past the cap seen again is not counted twice.
  line.clear();
  c.Draw(Facts(300, 0, cc), 0x1AA, 301, &line);
  CHECK(line.empty() && c.combinations() == 300);
  std::vector<std::string> out;
  CHECK(c.TakeLines(10000, &out));
  CHECK(Has(out[0],
            "301 alpha-to-mask draws in the last 10.0 s (1x 301, 2x 0, 4x 0; 0 with "
            "dithered offsets; 45 of combinations not named), 300 combinations so far, 256 "
            "named"));
  // Past kMaxKeys: counted as "or more".
  a2m::Watch k(a2m::Mode::kLog, 0);
  for (uint64_t ps = 1; ps <= a2m::kMaxKeys + 10; ++ps) {
    line.clear();
    k.Draw(Facts(ps, 0, cc), 0x1AA, 1, &line);
  }
  CHECK(k.combinations() == a2m::kMaxKeys);
  // A named combination is still found and counted after that (its lookup comes first).
  line.clear();
  k.Draw(Facts(1, 0, cc), 0x1AA, 2, &line);
  CHECK(line.empty() && k.draws_of(0) == 2 && k.last_frame_of(0) == 2);
  out.clear();
  CHECK(k.TakeLines(10000, &out));
  CHECK(Has(out[0], "4096 or more combinations so far, 256 named"));

  // Exactly kMaxKeys distinct combinations, with repeats of named and unnamed ones: no "or
  // more"; one more distinct combination: "or more".
  a2m::Watch x(a2m::Mode::kLog, 0);
  for (uint64_t ps = 1; ps <= a2m::kMaxKeys; ++ps)
    x.Draw(Facts(ps, 0, cc), 0x1AA, 1, &line);
  for (uint64_t ps : {uint64_t(1), uint64_t(300), uint64_t(a2m::kMaxKeys)})
    x.Draw(Facts(ps, 0, cc), 0x1AA, 2, &line);
  out.clear();
  CHECK(x.TakeLines(10000, &out));
  CHECK(Has(out[0], ", 4096 combinations so far, 256 named"));
  x.Draw(Facts(a2m::kMaxKeys + 1, 0, cc), 0x1AA, 3, &line);
  out.clear();
  CHECK(x.TakeLines(20000, &out));
  CHECK(Has(out[0], "4096 or more combinations so far, 256 named"));
}

void Counts() {
  const uint32_t dith = ColorControl(true, 3, 1, 0, 2);
  const uint32_t flat = ColorControl(true, 2, 2, 2, 2);
  const uint32_t zero = ColorControl(true, 0, 0, 0, 0);
  a2m::Watch w(a2m::Mode::kNoDither, 1000);
  std::string line;
  std::vector<std::string> out;
  CHECK(!w.TakeLines(1000 + 9999, &out) && out.empty());
  w.Draw(Facts(1, 0, dith), Constant(dith), 10, &line);  // combination 1
  w.Draw(Facts(1, 0, dith), Constant(dith), 11, &line);
  w.Draw(Facts(2, 2, flat), Constant(flat), 11, &line);  // combination 2
  w.Draw(Facts(3, 0, zero), Constant(zero), 12, &line);  // combination 3: 0,0,0,0 is not dithered
  CHECK(w.TakeLines(11000, &out));
  CHECK(out.size() == 4);
  CHECK(Has(out[0],
            "FORZA_TEST_A2M=nodither: TEST SWITCH ON, 4 alpha-to-mask draws in the last "
            "10.0 s (1x 3, 2x 0, 4x 1; 2 with dithered offsets; 0 of combinations not "
            "named), 3 combinations so far, 3 named"));
  // The combinations with draws in the window, most first, with their last frame.
  CHECK(Has(out[1],
            "FORZA_TEST_A2M: combination 1 (dithered): 2 draws in the last 10.0 s, last in frame "
            "11, 2 in all"));
  CHECK(Has(out[2], "combination 2: 1 draws in the last 10.0 s, last in frame 11, 1 in all"));
  CHECK(Has(out[3], "combination 3: 1 draws in the last 10.0 s, last in frame 12, 1 in all"));
  // Counted from the last lines: only what ran since, at most kTopLines combinations.
  out.clear();
  CHECK(!w.TakeLines(20999, &out));
  w.Draw(Facts(2, 2, flat), Constant(flat), 50, &line);
  for (uint64_t ps = 100; ps < 120; ++ps)
    w.Draw(Facts(ps, 1, flat), Constant(flat), 51, &line);
  CHECK(w.TakeLines(21000, &out));
  CHECK(Has(out[0],
            "21 alpha-to-mask draws in the last 10.0 s (1x 0, 2x 20, 4x 1; 0 with "
            "dithered offsets; 0 of combinations not named), 23 combinations so far"));
  CHECK(out.size() == 1 + a2m::kTopLines);
  CHECK(Has(out[1], "combination 2: 1 draws in the last 10.0 s, last in frame 50, 2 in all"));

  // A rare dithered combination is named although undithered ones have far more draws.
  a2m::Watch r(a2m::Mode::kLog, 0);
  for (uint64_t ps = 1; ps <= 10; ++ps)
    for (int i = 0; i < 100; ++i)
      r.Draw(Facts(ps, 0, flat), Constant(flat), 5, &line);
  r.Draw(Facts(99, 0, dith), Constant(dith), 6, &line);
  out.clear();
  CHECK(r.TakeLines(10000, &out));
  CHECK(out.size() == 1 + 1 + a2m::kTopLines);
  CHECK(Has(out[1],
            "combination 11 (dithered): 1 draws in the last 10.0 s, last in frame 6, 1 in "
            "all"));
  CHECK(Has(out[2], "combination 1: 100 draws"));

  // Order and limits: 10 dithered combinations, the later ones drawn more (a missing sort would
  // list combination 1 first); 10 undithered ones; and combinations past the naming cap, drawn
  // most of all, which never appear in these lines.
  a2m::Watch o(a2m::Mode::kLog, 0);
  for (uint64_t ps = 1; ps <= 10; ++ps)
    for (uint64_t i = 0; i < ps; ++i)
      o.Draw(Facts(ps, 0, dith), Constant(dith), 7, &line);
  for (uint64_t ps = 11; ps <= 20; ++ps)
    for (uint64_t i = 0; i < ps; ++i)
      o.Draw(Facts(ps, 0, flat), Constant(flat), 7, &line);
  for (uint64_t ps = 21; ps <= a2m::kMaxLines; ++ps)
    o.Draw(Facts(ps, 0, flat), Constant(flat), 7, &line);
  for (uint64_t ps = a2m::kMaxLines + 1; ps <= a2m::kMaxLines + 5; ++ps)
    for (int i = 0; i < 1000; ++i)
      o.Draw(Facts(ps, 0, dith), Constant(dith), 8, &line);
  out.clear();
  CHECK(o.TakeLines(10000, &out));
  CHECK(out.size() == 1 + 2 * a2m::kTopLines);
  // The 8 most drawn dithered: combinations 10 down to 3, then the 8 most drawn others: 20 to 13.
  for (uint32_t k = 0; k < a2m::kTopLines; ++k) {
    char want[96];
    std::snprintf(want, sizeof(want), "FORZA_TEST_A2M: combination %u (dithered): %u draws", 10 - k,
                  10 - k);
    CHECK(Has(out[1 + k], want));
    std::snprintf(want, sizeof(want), "FORZA_TEST_A2M: combination %u: %u draws", 20 - k, 20 - k);
    CHECK(Has(out[1 + a2m::kTopLines + k], want));
  }
  for (const std::string& l : out) {
    char name[48];
    for (uint32_t c = a2m::kMaxLines + 1; c <= a2m::kMaxLines + 5; ++c) {
      std::snprintf(name, sizeof(name), "combination %u", c);
      CHECK(!Has(l, name));
    }
  }
  CHECK(Has(out[0], "5000 of combinations not named"));
}

void StartLines() {
  CHECK(Has(a2m::Watch::StartLine(a2m::Mode::kLog),
            "FORZA_TEST_A2M=log: TEST SWITCH ON, never for play"));
  CHECK(Has(a2m::Watch::StartLine(a2m::Mode::kLog), "nothing else changes"));
  CHECK(Has(a2m::Watch::StartLine(a2m::Mode::kOff), "alpha to mask is switched off"));
  CHECK(Has(a2m::Watch::StartLine(a2m::Mode::kNoDither), "forced to 2,2,2,2"));
}

}  // namespace

int main() {
  Parse();
  Offsets();
  DitheredRule();
  Lines();
  Cap();
  Counts();
  StartLines();
  // Off: nothing has set it.
  CHECK(a2m::active == nullptr);
  std::printf("test a2m: all checks passed\n");
  return 0;
}
