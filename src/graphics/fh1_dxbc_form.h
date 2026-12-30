// FH1 (1830): the control-flow form of the shaders translated to DXBC (Direct3D 12), decided in one
// place (Forza Horizon 1: ReImagined #1235, #1256).
//
// The DXBC translator wraps every guest shader in a loop and picks the label to run with a `switch`
// on the program counter, or with a chain of `if`s. Only that wrapper is decided here. The other
// `switch` blocks the translator writes (byte order, texture signs, memory export, output merger)
// are the same in both forms, and nothing here says they are safe.
//
// On a GeForce GTX 1650 Ti (driver 32.0.16.1091) the control flow as a `switch` gives wrong pixels
// (one of every 2x2 block in the cockpit camera, a glow or coloured dots on the car's glass), and
// as if-chains it does not, so NVIDIA cards get if-chains, as Intel cards already did (Xenia
// crashes on Intel HD Graphics 4000 with switch). The dots on the car's exhaust after photo mode
// come in both forms; their cause is not known.
//
// In this order:
// 1. Intel: if-chains, whatever else is set.
// 2. FORZA_TEST_DXBC_SWITCH (1600, test only), for the shaders it covers: the form it names.
// 3. NVIDIA: if-chains. dxbc_switch is on by default, so an explicit `true` cannot be told from the
//    default and does not bring the `switch` back.
// 4. The other cards: as dxbc_switch says.
//
// Header only and without the GPU, for tests/fh1_dxbc_form_test.cpp.
#pragma once

#include "fh1_test_dxbc_switch.h"

#include <cstdint>
#include <string>

namespace rex::graphics::fh1_dxbc_form {

// PCI vendor IDs, the values of ui::GraphicsProvider::GpuVendorID (dxbc_translator.cpp checks
// that).
constexpr uint32_t kVendorIntel = 0x8086;
constexpr uint32_t kVendorNvidia = 0x10DE;

enum class Reason : uint8_t { kIntel, kTestAid, kNvidia, kSetting };

struct Form {
  bool with_switch;  // the control flow as a switch, else as if-chains
  Reason reason;
};

// The form of one guest shader. `test` is fh1_test_dxbc_switch::active: null unless the test aid is
// set. `ucode_hash` is only used with it.
inline Form Decide(uint32_t vendor_id, bool setting_on, const fh1_test_dxbc_switch::Choice* test,
                   uint64_t ucode_hash) {
  if (vendor_id == kVendorIntel)
    return {false, Reason::kIntel};
  if (test && test->Lists(ucode_hash))
    return {test->force_on, Reason::kTestAid};
  if (vendor_id == kVendorNvidia)
    return {false, Reason::kNvidia};
  return {setting_on, Reason::kSetting};
}

inline const char* FormText(bool with_switch) {
  return with_switch ? "a switch statement" : "if-chains";
}

// The one line at start: the form in use and why.
inline std::string StartLine(uint32_t vendor_id, bool setting_on,
                             const fh1_test_dxbc_switch::Choice* test) {
  // Without the test aid: what the shaders it does not cover get.
  const Form base = Decide(vendor_id, setting_on, nullptr, 0);
  const std::string setting = std::string("dxbc_switch=") + (setting_on ? "true" : "false");
  std::string why;
  switch (base.reason) {
    case Reason::kIntel:
      why = "rule for Intel cards, whatever dxbc_switch says";
      break;
    case Reason::kNvidia:
      why = "rule for NVIDIA cards, whatever dxbc_switch says";
      break;
    default:
      why = "setting " + setting;
      break;
  }
  const std::string base_text = std::string(FormText(base.with_switch)) + " (" + why + ")";
  if (!test)
    return "DXBC control flow: " + base_text;
  const std::string head = "DXBC control flow: " + fh1_test_dxbc_switch::ValueText(*test) +
                           ": TEST SWITCH ON, never for play: ";
  if (base.reason == Reason::kIntel)
    return head + "no effect on this card: " + base_text;
  if (test->all) {
    return head + FormText(test->force_on) + " in every guest shader; without the test switch " +
           base_text;
  }
  return head + FormText(test->force_on) + " in the listed guest shaders, " + base_text +
         " in all others; a line for each translation of a listed shader";
}

}  // namespace rex::graphics::fh1_dxbc_form
