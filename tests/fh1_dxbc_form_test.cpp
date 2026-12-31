// FH1 (1830): the control-flow form of the shaders translated to DXBC
// (src/graphics/fh1_dxbc_form.h): every card, setting and value of the test aid, and the line at
// start.
#include "../src/graphics/fh1_dxbc_form.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace df = rex::graphics::fh1_dxbc_form;
namespace ts = rex::graphics::fh1_test_dxbc_switch;

namespace {

constexpr uint32_t kIntel = 0x8086, kNvidia = 0x10DE, kAmd = 0x1002, kMicrosoft = 0x1414,
                   kUnknown = 0;
constexpr uint64_t kListed = 0xFCC1E477D4363AF8ull;
constexpr uint64_t kOther = 0x64AEAE9314A0118Bull;

struct Row {
  const char* name;
  uint32_t vendor;
  bool setting;
  const char* aid;  // FORZA_TEST_DXBC_SWITCH, null = not set
  bool listed;      // the form of a shader the lists name
  bool other;       // and of one they do not
};

constexpr const char* kOff = "off:FCC1E477D4363AF8";
constexpr const char* kOn = "on:FCC1E477D4363AF8";

// true = the control flow as a switch statement, false = as if-chains. main() checks that no
// combination is missing.
const Row kRows[] = {
    // Intel: never the switch.
    {"intel, setting on, no aid", kIntel, true, nullptr, false, false},
    {"intel, setting on, off list", kIntel, true, kOff, false, false},
    {"intel, setting on, on list", kIntel, true, kOn, false, false},
    {"intel, setting on, off:all", kIntel, true, "off:all", false, false},
    {"intel, setting on, on:all", kIntel, true, "on:all", false, false},
    {"intel, setting off, no aid", kIntel, false, nullptr, false, false},
    {"intel, setting off, off list", kIntel, false, kOff, false, false},
    {"intel, setting off, on list", kIntel, false, kOn, false, false},
    {"intel, setting off, off:all", kIntel, false, "off:all", false, false},
    {"intel, setting off, on:all", kIntel, false, "on:all", false, false},
    // NVIDIA: the switch only where the test aid asks for it; the setting changes nothing.
    {"nvidia, setting on, no aid", kNvidia, true, nullptr, false, false},
    {"nvidia, setting on, off list", kNvidia, true, kOff, false, false},
    {"nvidia, setting on, on list", kNvidia, true, kOn, true, false},
    {"nvidia, setting on, off:all", kNvidia, true, "off:all", false, false},
    {"nvidia, setting on, on:all", kNvidia, true, "on:all", true, true},
    {"nvidia, setting off, no aid", kNvidia, false, nullptr, false, false},
    {"nvidia, setting off, off list", kNvidia, false, kOff, false, false},
    {"nvidia, setting off, on list", kNvidia, false, kOn, true, false},
    {"nvidia, setting off, off:all", kNvidia, false, "off:all", false, false},
    {"nvidia, setting off, on:all", kNvidia, false, "on:all", true, true},
    // AMD and the others: the setting, as before, and the test aid.
    {"amd, setting on, no aid", kAmd, true, nullptr, true, true},
    {"amd, setting on, off list", kAmd, true, kOff, false, true},
    {"amd, setting on, on list", kAmd, true, kOn, true, true},
    {"amd, setting on, off:all", kAmd, true, "off:all", false, false},
    {"amd, setting on, on:all", kAmd, true, "on:all", true, true},
    {"amd, setting off, no aid", kAmd, false, nullptr, false, false},
    {"amd, setting off, off list", kAmd, false, kOff, false, false},
    {"amd, setting off, on list", kAmd, false, kOn, true, false},
    {"amd, setting off, off:all", kAmd, false, "off:all", false, false},
    {"amd, setting off, on:all", kAmd, false, "on:all", true, true},
    {"microsoft, setting on, no aid", kMicrosoft, true, nullptr, true, true},
    {"microsoft, setting on, off list", kMicrosoft, true, kOff, false, true},
    {"microsoft, setting on, on list", kMicrosoft, true, kOn, true, true},
    {"microsoft, setting on, off:all", kMicrosoft, true, "off:all", false, false},
    {"microsoft, setting on, on:all", kMicrosoft, true, "on:all", true, true},
    {"microsoft, setting off, no aid", kMicrosoft, false, nullptr, false, false},
    {"microsoft, setting off, off list", kMicrosoft, false, kOff, false, false},
    {"microsoft, setting off, on list", kMicrosoft, false, kOn, true, false},
    {"microsoft, setting off, off:all", kMicrosoft, false, "off:all", false, false},
    {"microsoft, setting off, on:all", kMicrosoft, false, "on:all", true, true},
    {"unknown card, setting on, no aid", kUnknown, true, nullptr, true, true},
    {"unknown card, setting on, off list", kUnknown, true, kOff, false, true},
    {"unknown card, setting on, on list", kUnknown, true, kOn, true, true},
    {"unknown card, setting on, off:all", kUnknown, true, "off:all", false, false},
    {"unknown card, setting on, on:all", kUnknown, true, "on:all", true, true},
    {"unknown card, setting off, no aid", kUnknown, false, nullptr, false, false},
    {"unknown card, setting off, off list", kUnknown, false, kOff, false, false},
    {"unknown card, setting off, on list", kUnknown, false, kOn, true, false},
    {"unknown card, setting off, off:all", kUnknown, false, "off:all", false, false},
    {"unknown card, setting off, on:all", kUnknown, false, "on:all", true, true},
};

int failures = 0;

void Expect(bool ok, const char* name, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "dxbc form: FAIL %s: %s\n", name, what);
    ++failures;
  }
}

void ExpectLine(const char* name, uint32_t vendor, bool setting, const char* aid,
                const std::string& expected) {
  ts::Choice choice;
  const bool set = ts::Parse(aid, &choice) == ts::Parsed::kSet;
  const std::string line = df::StartLine(vendor, setting, set ? &choice : nullptr);
  if (line != expected) {
    std::fprintf(stderr, "dxbc form: FAIL line, %s:\n  %s\n  expected:\n  %s\n", name, line.c_str(),
                 expected.c_str());
    ++failures;
  }
}

}  // namespace

int main() {
  // Five kinds of card, the setting on and off, no test aid or one of four values: each once.
  static_assert(sizeof(kRows) / sizeof(kRows[0]) == 5 * 2 * 5);
  for (const Row& a : kRows) {
    for (const Row& b : kRows) {
      const bool same_aid = a.aid == b.aid || (a.aid && b.aid && !std::strcmp(a.aid, b.aid));
      Expect(&a == &b || a.vendor != b.vendor || a.setting != b.setting || !same_aid, a.name,
             "the row is there twice");
    }
  }
  for (const Row& row : kRows) {
    ts::Choice choice;
    const ts::Parsed parsed = ts::Parse(row.aid, &choice);
    Expect(parsed == (row.aid ? ts::Parsed::kSet : ts::Parsed::kUnset), row.name, "the test aid");
    const ts::Choice* const test = parsed == ts::Parsed::kSet ? &choice : nullptr;
    Expect(df::Decide(row.vendor, row.setting, test, kListed).with_switch == row.listed, row.name,
           "the listed shader");
    Expect(df::Decide(row.vendor, row.setting, test, kOther).with_switch == row.other, row.name,
           "another shader");
  }

  const std::string start = "DXBC control flow: ";
  const std::string test_on = ": TEST SWITCH ON, never for play: ";
  const std::string nvidia = "if-chains (rule for NVIDIA cards, whatever dxbc_switch says)";
  const std::string intel = "if-chains (rule for Intel cards, whatever dxbc_switch says)";
  ExpectLine("nvidia", kNvidia, true, nullptr, start + nvidia);
  ExpectLine("intel", kIntel, true, nullptr, start + intel);
  ExpectLine("amd", kAmd, true, nullptr, start + "a switch statement (setting dxbc_switch=true)");
  ExpectLine("amd, setting off", kAmd, false, nullptr,
             start + "if-chains (setting dxbc_switch=false)");
  ExpectLine("nvidia, on:all", kNvidia, true, "on:all",
             start + "FORZA_TEST_DXBC_SWITCH=on:all" + test_on +
                 "a switch statement in every guest shader; without the test switch " + nvidia);
  ExpectLine("nvidia, on list", kNvidia, true, kOn,
             start + "FORZA_TEST_DXBC_SWITCH=on:FCC1E477D4363AF8" + test_on +
                 "a switch statement in the listed guest shaders, " + nvidia +
                 " in all others; a line for each translation of a listed shader");
  ExpectLine(
      "intel, on:all", kIntel, true, "on:all",
      start + "FORZA_TEST_DXBC_SWITCH=on:all" + test_on + "no effect on this card: " + intel);

  if (failures)
    return 1;
  std::printf("dxbc form: all checks passed\n");
  return 0;
}
