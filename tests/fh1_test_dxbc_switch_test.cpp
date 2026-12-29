// FH1 (1600): FORZA_TEST_DXBC_SWITCH's parts without the GPU (src/graphics/fh1_test_dxbc_switch.h):
// the values it takes (off:<list>, on:<list>; unset, empty and anything else leave it off), the
// hashes, the form each shader gets, and the lines.
#include "../src/graphics/fh1_test_dxbc_switch.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace ts = rex::graphics::fh1_test_dxbc_switch;

#define CHECK(x)                                                                  \
  do {                                                                            \
    if (!(x)) {                                                                   \
      std::fprintf(stderr, "test dxbc switch: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                               \
    }                                                                             \
  } while (false)

namespace {

bool Has(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

void Parse() {
  ts::Choice c;
  CHECK(ts::Parse(nullptr, &c) == ts::Parsed::kUnset);
  CHECK(ts::Parse("", &c) == ts::Parsed::kUnset);
  CHECK(ts::Parse("off:FCC1E477D4363AF8", &c) == ts::Parsed::kSet);
  CHECK(!c.force_on && c.hashes.size() == 1 && c.hashes[0] == 0xFCC1E477D4363AF8ull);
  CHECK(ts::Parse("on:fcc1e477d4363af8,0x64AEAE9314A0118B,1", &c) == ts::Parsed::kSet);
  CHECK(c.force_on && c.hashes.size() == 3);
  CHECK(c.hashes[0] == 0xFCC1E477D4363AF8ull && c.hashes[1] == 0x64AEAE9314A0118Bull &&
        c.hashes[2] == 1);
  // A repeat is kept once.
  CHECK(ts::Parse("off:1,1,2", &c) == ts::Parsed::kSet && c.hashes.size() == 2);
  // Anything else stays off (the caller warns), and leaves the last good value alone.
  for (const char* junk :
       {"1", "off", "off:", "on:", "OFF:1", "off:1,", "off:,1", "off:0", "off:0x", "off:xyz",
        "off:12345678901234567", "off: 1", "both:1", "on:1;2", "off:FCC1E477D4363AF8 "}) {
    c.hashes = {7};
    CHECK(ts::Parse(junk, &c) == ts::Parsed::kJunk);
    CHECK(c.hashes.size() == 1 && c.hashes[0] == 7);
  }
  // At most kMaxHashes.
  std::string many = "off:";
  for (size_t i = 1; i <= ts::kMaxHashes; ++i)
    many += (i > 1 ? "," : "") + std::to_string(i);
  CHECK(ts::Parse(many.c_str(), &c) == ts::Parsed::kSet && c.hashes.size() == ts::kMaxHashes);
  many += ",FFFF";
  CHECK(ts::Parse(many.c_str(), &c) == ts::Parsed::kJunk);
}

void Decide() {
  ts::Choice off;
  CHECK(ts::Parse("off:FCC1E477D4363AF8", &off) == ts::Parsed::kSet);
  // Listed: if-chains whatever the setting; not listed: the setting.
  CHECK(!off.Decide(true, 0xFCC1E477D4363AF8ull));
  CHECK(!off.Decide(false, 0xFCC1E477D4363AF8ull));
  CHECK(off.Decide(true, 0x64AEAE9314A0118Bull));
  CHECK(!off.Decide(false, 0x64AEAE9314A0118Bull));
  ts::Choice on;
  CHECK(ts::Parse("on:FCC1E477D4363AF8", &on) == ts::Parsed::kSet);
  CHECK(on.Decide(false, 0xFCC1E477D4363AF8ull));
  CHECK(on.Decide(true, 0xFCC1E477D4363AF8ull));
  CHECK(!on.Decide(false, 0x64AEAE9314A0118Bull));
  CHECK(on.Decide(true, 0x64AEAE9314A0118Bull));
}

void Lines() {
  ts::Choice c;
  CHECK(ts::Parse("off:fcc1e477d4363af8,1", &c) == ts::Parsed::kSet);
  CHECK(Has(ts::StartLine(c, true),
            "FORZA_TEST_DXBC_SWITCH=off:FCC1E477D4363AF8,0000000000000001: TEST SWITCH ON, never "
            "for play: these guest shaders are translated to DXBC with if-chains, all others as "
            "dxbc_switch says (on)"));
  CHECK(ts::Parse("on:1", &c) == ts::Parsed::kSet);
  CHECK(
      Has(ts::StartLine(c, false), "=on:0000000000000001: TEST SWITCH ON") &&
      Has(ts::StartLine(c, false), "with switch statements, all others as dxbc_switch says (off)"));
  CHECK(ts::TranslationLine(0xFCC1E477D4363AF8ull, true, 0xFFFF, false) ==
        "FORZA_TEST_DXBC_SWITCH: pixel shader FCC1E477D4363AF8 (modification 000000000000FFFF) "
        "translated with if-chains");
  CHECK(Has(ts::TranslationLine(2, false, 0, true), "vertex shader 0000000000000002") &&
        Has(ts::TranslationLine(2, false, 0, true), "with switch statements"));
}

}  // namespace

int main() {
  Parse();
  Decide();
  Lines();
  // Off: nothing has set it.
  CHECK(ts::active == nullptr);
  std::printf("test dxbc switch: all checks passed\n");
  return 0;
}
