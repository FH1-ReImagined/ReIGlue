// FH1 (1600, test only): FORZA_TEST_DXBC_SWITCH, the DXBC translator's control-flow form chosen per
// guest shader (Forza Horizon 1: ReImagined #1235). Never for play.
//
// The DXBC translator wraps every translated guest shader in a loop, and with `dxbc_switch` (on by
// default except on Intel) picks the label to run with a `switch` on the program counter; without
// it, with a chain of `if`s. The green cockpit of #1235 (Direct3D 12 on a GeForce) went away with
// `--dxbc_switch=false`, which changes the form of every shader at once. This switch names the
// shaders, so a test can tell which one it is:
// - `off:<hash>[,<hash>...]`: those guest shaders (ucode hashes, hex) are translated with
// if-chains,
//   all others as `dxbc_switch` says;
// - `on:<hash>[,<hash>...]`: those are translated with `switch` (for a run with
//   `--dxbc_switch=false`), all others as the setting says.
// Intel stays without `switch` either way (the translator's own rule). Anything else (and an empty
// value) leaves it off, with a warning for a value that is not empty. Off (unset, the default),
// `active` stays null: one test of it each time the translator asks for the form, nothing else,
// no line.
//
// The translations are not stored: the shader storage keeps the guest microcode and the pipeline
// storage the pipeline descriptions, and both are translated again at every start with the forms
// this switch gives; the driver's own cache is keyed by the bytecode, which differs between the
// forms. So no translation or pipeline of another run is reused.
//
// Read once when the Direct3D 12 command processor starts, before any guest shader is translated;
// the state is never changed after that (the translation threads only read it). The parts without
// the GPU are here, for tests/fh1_test_dxbc_switch_test.cpp.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace rex::graphics::fh1_test_dxbc_switch {

// At most this many hashes in the list.
constexpr size_t kMaxHashes = 64;

enum class Parsed : uint8_t {
  kUnset,  // no variable, or an empty value: off, no line
  kSet,    // off:<list> or on:<list>
  kJunk,   // anything else: off, with a warning
};

struct Choice {
  bool force_on = false;         // on:<list> (switch for the listed shaders), else off:<list>
  std::vector<uint64_t> hashes;  // guest ucode hashes

  bool Lists(uint64_t hash) const {
    for (uint64_t h : hashes) {
      if (h == hash)
        return true;
    }
    return false;
  }
  // The form for a shader: the listed ones get the forced form, the others the setting's.
  bool Decide(bool setting_on, uint64_t hash) const { return Lists(hash) ? force_on : setting_on; }
};

// One hash: 1-16 hex digits, an optional 0x, not 0.
inline bool ParseHash(const std::string& text, uint64_t* hash) {
  size_t i = 0;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    i = 2;
  if (text.size() - i < 1 || text.size() - i > 16)
    return false;
  uint64_t value = 0;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    uint64_t digit;
    if (c >= '0' && c <= '9') {
      digit = uint64_t(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = uint64_t(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = uint64_t(c - 'A' + 10);
    } else {
      return false;
    }
    value = (value << 4) | digit;
  }
  if (!value)
    return false;
  *hash = value;
  return true;
}

inline Parsed Parse(const char* value, Choice* out) {
  if (!value || !*value)
    return Parsed::kUnset;
  const std::string text(value);
  Choice choice;
  size_t start;
  if (text.rfind("off:", 0) == 0) {
    choice.force_on = false;
    start = 4;
  } else if (text.rfind("on:", 0) == 0) {
    choice.force_on = true;
    start = 3;
  } else {
    return Parsed::kJunk;
  }
  while (true) {
    const size_t comma = text.find(',', start);
    const std::string item =
        text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    uint64_t hash;
    if (!ParseHash(item, &hash))
      return Parsed::kJunk;
    if (!choice.Lists(hash)) {
      if (choice.hashes.size() >= kMaxHashes)
        return Parsed::kJunk;
      choice.hashes.push_back(hash);
    }
    if (comma == std::string::npos)
      break;
    start = comma + 1;
  }
  *out = std::move(choice);
  return Parsed::kSet;
}

inline std::string HashList(const Choice& choice) {
  std::string text;
  char hex[24];
  for (uint64_t h : choice.hashes) {
    std::snprintf(hex, sizeof(hex), "%s%016llX", text.empty() ? "" : ",",
                  static_cast<unsigned long long>(h));
    text += hex;
  }
  return text;
}

// The warning when it starts.
inline std::string StartLine(const Choice& choice, bool setting_on) {
  return std::string("FORZA_TEST_DXBC_SWITCH=") + (choice.force_on ? "on:" : "off:") +
         HashList(choice) +
         ": TEST SWITCH ON, never for play: these guest shaders are translated to DXBC " +
         (choice.force_on ? "with switch statements" : "with if-chains") +
         ", all others as dxbc_switch says (" + (setting_on ? "on" : "off") +
         "); a line for each translation of a listed shader";
}

// The line for each translation of a listed shader.
inline std::string TranslationLine(uint64_t hash, bool pixel, uint64_t modification,
                                   bool with_switch) {
  char text[200];
  std::snprintf(text, sizeof(text),
                "FORZA_TEST_DXBC_SWITCH: %s shader %016llX (modification %016llX) translated with "
                "%s",
                pixel ? "pixel" : "vertex", static_cast<unsigned long long>(hash),
                static_cast<unsigned long long>(modification),
                with_switch ? "switch statements" : "if-chains");
  return text;
}

// The parsed value, and the pointer the translator tests: set once by the Direct3D 12 command
// processor before any guest shader is translated, null otherwise; never changed after that.
inline Choice storage;
inline const Choice* active = nullptr;

}  // namespace rex::graphics::fh1_test_dxbc_switch
