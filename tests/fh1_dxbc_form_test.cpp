// FH1 (1830): the control-flow form of the shaders translated to DXBC
// (src/graphics/fh1_dxbc_form.h): every card, setting and value of the test aid, and the line at
// start.
#include "../src/graphics/fh1_dxbc_form.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace df = rex::graphics::fh1_dxbc_form;
namespace ts = rex::graphics::fh1_test_dxbc_switch;

namespace {

constexpr uint32_t kIntel = 0x8086, kNvidia = 0x10DE, kAmd = 0x1002, kMicrosoft = 0x1414;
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

// true = switch statements, false = if-chains.
const Row kRows[] = {
    // Intel: never switch.
    {"intel", kIntel, true, nullptr, false, false},
    {"intel, setting off", kIntel, false, nullptr, false, false},
    {"intel, off list", kIntel, true, kOff, false, false},
    {"intel, on list", kIntel, true, kOn, false, false},
    {"intel, setting off, on list", kIntel, false, kOn, false, false},
    {"intel, off:all", kIntel, true, "off:all", false, false},
    {"intel, on:all", kIntel, true, "on:all", false, false},
    // NVIDIA: switch only where the test aid asks for it; the setting changes nothing.
    {"nvidia", kNvidia, true, nullptr, false, false},
    {"nvidia, setting off", kNvidia, false, nullptr, false, false},
    {"nvidia, off list", kNvidia, true, kOff, false, false},
    {"nvidia, on list", kNvidia, true, kOn, true, false},
    {"nvidia, setting off, on list", kNvidia, false, kOn, true, false},
    {"nvidia, off:all", kNvidia, true, "off:all", false, false},
    {"nvidia, on:all", kNvidia, true, "on:all", true, true},
    {"nvidia, setting off, on:all", kNvidia, false, "on:all", true, true},
    // AMD and the others: the setting, as before.
    {"amd", kAmd, true, nullptr, true, true},
    {"amd, setting off", kAmd, false, nullptr, false, false},
    {"amd, off list", kAmd, true, kOff, false, true},
    {"amd, setting off, off list", kAmd, false, kOff, false, false},
    {"amd, on list", kAmd, true, kOn, true, true},
    {"amd, setting off, on list", kAmd, false, kOn, true, false},
    {"amd, off:all", kAmd, true, "off:all", false, false},
    {"amd, setting off, on:all", kAmd, false, "on:all", true, true},
    {"microsoft", kMicrosoft, true, nullptr, true, true},
    {"microsoft, setting off", kMicrosoft, false, nullptr, false, false},
    {"unknown card", 0, true, nullptr, true, true},
    {"unknown card, setting off", 0, false, nullptr, false, false},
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
  ExpectLine("nvidia", kNvidia, true, nullptr,
             start +
                 "guest shaders are translated with if-chains (rule for NVIDIA cards, whatever "
                 "dxbc_switch says)");
  ExpectLine("intel", kIntel, true, nullptr,
             start +
                 "guest shaders are translated with if-chains (rule for Intel cards, whatever "
                 "dxbc_switch says)");
  ExpectLine("amd", kAmd, true, nullptr,
             start +
                 "guest shaders are translated with switch statements (setting "
                 "dxbc_switch=true)");
  ExpectLine("amd, setting off", kAmd, false, nullptr,
             start + "guest shaders are translated with if-chains (setting dxbc_switch=false)");
  ExpectLine("nvidia, on:all", kNvidia, true, "on:all",
             start + "FORZA_TEST_DXBC_SWITCH=on:all" + test_on +
                 "every guest shader is translated with switch statements, without it if-chains "
                 "(rule for NVIDIA cards, whatever dxbc_switch says)");
  ExpectLine("nvidia, on list", kNvidia, true, kOn,
             start + "FORZA_TEST_DXBC_SWITCH=on:FCC1E477D4363AF8" + test_on +
                 "the listed guest shaders are translated with switch statements, all others with "
                 "if-chains (rule for NVIDIA cards, whatever dxbc_switch says); a line for each "
                 "translation of a listed shader");
  ExpectLine("intel, on:all", kIntel, true, "on:all",
             start + "FORZA_TEST_DXBC_SWITCH=on:all" + test_on +
                 "no effect on this card, guest shaders are translated with if-chains (rule for "
                 "Intel cards, whatever dxbc_switch says)");

  if (failures)
    return 1;
  std::printf("dxbc form: all checks passed\n");
  return 0;
}
