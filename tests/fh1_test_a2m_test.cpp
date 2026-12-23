// FH1 (1570): FORZA_TEST_A2M's parts without the GPU (src/graphics/fh1_test_a2m.h): the values
// it takes (log, off, nodither; unset, empty and anything else leave it off), what each mode does
// to the alpha-to-mask system constant, the combination lines and their cap, and the 10 s counts.
#include "../src/graphics/fh1_test_a2m.h"

#include <rex/graphics/xenos.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace a2m = rex::graphics::fh1_test_a2m;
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

// The constant as the command processors make it: offsets from RB_COLORCONTROL bits 24-31, the
// enable bit 8.
uint32_t Constant(uint32_t colorcontrol) {
  return (colorcontrol & 0x10) ? (colorcontrol >> 24) | (UINT32_C(1) << 8) : 0;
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
  for (const char* junk : {"1", "0", "on", "OFF", "Log", "log ", " off", "nodither2", "no", "x"}) {
    mode = a2m::Mode::kLog;
    CHECK(a2m::Parse(junk, &mode) == a2m::Parsed::kJunk);
    CHECK(mode == a2m::Mode::kLog);
  }
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kLog), "log") == 0);
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kOff), "off") == 0);
  CHECK(std::strcmp(a2m::ModeName(a2m::Mode::kNoDither), "nodither") == 0);
}

void Offsets() {
  // Dithered offsets 3, 1, 0, 2 (registers.h): RB_COLORCONTROL 0x87000010 (enable bit 4).
  const uint32_t dithered = Constant(0x87000010u);
  CHECK(dithered == 0x187);
  CHECK(a2m::Apply(a2m::Mode::kLog, dithered) == 0x187);
  CHECK(a2m::Apply(a2m::Mode::kOff, dithered) == 0);
  CHECK(a2m::Apply(a2m::Mode::kNoDither, dithered) == 0x1AA);
  // Undithered already: nodither changes nothing.
  CHECK(a2m::Apply(a2m::Mode::kNoDither, Constant(0xAA000010u)) == 0x1AA);
  // Offsets 0, 0, 0, 0 (enable bit set, value 0x100): not mistaken for "off".
  CHECK(a2m::Apply(a2m::Mode::kNoDither, 0x100) == 0x1AA);
  CHECK(a2m::Apply(a2m::Mode::kOff, 0x100) == 0);
  // Alpha to mask off in the registers: every mode leaves the 0 alone.
  for (a2m::Mode mode : {a2m::Mode::kLog, a2m::Mode::kOff, a2m::Mode::kNoDither}) {
    CHECK(a2m::Apply(mode, Constant(0x87000000u)) == 0);
    CHECK(a2m::Apply(mode, 0) == 0);
  }
}

a2m::DrawFacts Facts(uint64_t ps, uint32_t msaa) {
  a2m::DrawFacts f;
  f.pixel_shader = ps;
  f.colorcontrol = 0x87000017u;  // alpha test on (function 7, always), A2M on, offsets 3,1,0,2
  f.blendcontrol0 = 0x07FF07FFu;
  f.alpha_ref = 0x3E800000u;  // 0.25f
  f.surface_info = (msaa << 16) | 1280;
  f.color_info = (uint32_t(xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT) << 16) | 5;
  return f;
}

void Lines() {
  a2m::Watch w(a2m::Mode::kOff, 1000);
  std::string line;
  // First draw of a combination: a line, and the value the mode gives.
  CHECK(w.Draw(Facts(0x1122334455667788ull, 0), Constant(0x87000017u), 42, &line) == 0);
  CHECK(Has(line,
            "FORZA_TEST_A2M: alpha-to-mask combination 1/64 in frame 42: pixel shader "
            "1122334455667788, 1x MSAA, offsets 3,1,0,2, RB_COLORCONTROL 87000017, "
            "RB_BLENDCONTROL0 07FF07FF, RB_ALPHA_REF 0.25, RB_SURFACE_INFO 00000500 (pitch "
            "1280), RB_COLOR_INFO 00030005 (base tile 5, format 3); the shaders get 000"));
  // The same combination again: no line.
  line.clear();
  w.Draw(Facts(0x1122334455667788ull, 0), Constant(0x87000017u), 43, &line);
  CHECK(line.empty());
  // Only the alpha-to-mask bits of RB_COLORCONTROL make it new (not the alpha test's).
  a2m::DrawFacts other_test = Facts(0x1122334455667788ull, 0);
  other_test.colorcontrol = 0x87000013u;
  w.Draw(other_test, Constant(other_test.colorcontrol), 43, &line);
  CHECK(line.empty());
  // Another MSAA, another shader: new lines.
  w.Draw(Facts(0x1122334455667788ull, 2), Constant(0x87000017u), 44, &line);
  CHECK(Has(line, "combination 2/64") && Has(line, "4x MSAA"));
  line.clear();
  w.Draw(Facts(0xAAull, 1), Constant(0x87000017u), 44, &line);
  CHECK(Has(line, "combination 3/64") && Has(line, "2x MSAA"));
  CHECK(w.combinations() == 3);
  CHECK(w.count(0) == 3 && w.count(1) == 1 && w.count(2) == 1);

  // The cap: kMaxLines combination lines, then one line that says so, then nothing.
  a2m::Watch c(a2m::Mode::kLog, 0);
  uint32_t lines = 0, cap_lines = 0;
  for (uint64_t ps = 1; ps <= 200; ++ps) {
    line.clear();
    CHECK(c.Draw(Facts(ps, 0), 0x187, 1, &line) == 0x187);
    if (Has(line, "alpha-to-mask combination"))
      ++lines;
    if (Has(line, "64 combinations logged; no more combination lines"))
      ++cap_lines;
  }
  CHECK(lines == a2m::kMaxLines);
  CHECK(cap_lines == 1);
  CHECK(c.combinations() == a2m::kMaxLines);
  CHECK(c.count(0) == 200);

  // nodither: the line names the value the shaders get.
  a2m::Watch n(a2m::Mode::kNoDither, 0);
  line.clear();
  CHECK(n.Draw(Facts(7, 0), 0x187, 1, &line) == 0x1AA);
  CHECK(Has(line, "the shaders get 1AA"));
}

void Counts() {
  a2m::Watch w(a2m::Mode::kNoDither, 1000);
  std::string line;
  CHECK(!w.TakeLine(1000 + 9999, &line));
  w.Draw(Facts(1, 0), 0x187, 1, &line);
  w.Draw(Facts(1, 0), 0x187, 1, &line);
  w.Draw(Facts(2, 2), 0x1AA, 1, &line);
  line.clear();
  CHECK(w.TakeLine(11000, &line));
  CHECK(Has(line,
            "FORZA_TEST_A2M=nodither: TEST SWITCH ON, 3 alpha-to-mask draws in the last "
            "10.0 s (1x 2, 2x 0, 4x 1; 2 with dithered offsets), 2 combinations so far"));
  // Counted from the last line.
  CHECK(!w.TakeLine(20999, &line));
  w.Draw(Facts(1, 1), 0x187, 1, &line);
  CHECK(w.TakeLine(21000, &line));
  CHECK(Has(line,
            "1 alpha-to-mask draws in the last 10.0 s (1x 0, 2x 1, 4x 0; 1 with dithered "
            "offsets), 3 combinations so far"));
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
  Lines();
  Counts();
  StartLines();
  // Off: nothing has set it.
  CHECK(a2m::active == nullptr);
  std::printf("test a2m: all checks passed\n");
  return 0;
}
