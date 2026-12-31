// FH1 (1600, test only): FORZA_TEST_DXBC_SWITCH, the DXBC translator's control-flow form chosen per
// guest shader (Forza Horizon 1: ReImagined #1235). Never for play.
//
// The DXBC translator wraps every translated guest shader in a loop, and picks the label to run
// with a `switch` on the program counter or with a chain of `if`s. fh1_dxbc_form.h (1830) decides
// which: if-chains on Intel and NVIDIA, else as `dxbc_switch` says. The translator's other `switch`
// blocks are the same in both forms. This switch names the shaders
// that get another form, so a test can tell which one is at fault:
// - `off:<hash>[,<hash>...]`: those guest shaders (ucode hashes, hex) are translated with
//   if-chains, all others as without the switch;
// - `on:<hash>[,<hash>...]`: those are translated with `switch`, also on an NVIDIA card, all others
//   as without the switch;
// - `off:all` and `on:all` (1830): every guest shader, for a control run on the same build.
// Intel keeps if-chains either way. Anything else (and an empty value) leaves it off, with a
// warning for a value that is not empty. Off (unset, the default), `active` stays null: one test of
// it each time the translator asks for the form, nothing else.
//
// The translations are not stored: the shader storage keeps the guest microcode and the pipeline
// storage the pipeline descriptions, and both are translated again at every start with the forms
// this switch gives, so no translation or pipeline of another run is reused. The driver has its own
// cache; that it tells the two forms apart is inferred from their different bytecode.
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
  kSet,    // off:<list>, on:<list>, off:all or on:all
  kJunk,   // anything else: off, with a warning
};

struct Choice {
  bool force_on = false;         // on: (switch for the shaders it covers), else off:
  bool all = false;              // on:all or off:all: every guest shader, no hashes
  std::vector<uint64_t> hashes;  // guest ucode hashes

  // Whether it picks the form of this shader.
  bool Lists(uint64_t hash) const {
    if (all)
      return true;
    for (uint64_t h : hashes) {
      if (h == hash)
        return true;
    }
    return false;
  }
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
  if (text.compare(start, std::string::npos, "all") == 0) {
    choice.all = true;
    *out = std::move(choice);
    return Parsed::kSet;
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

// The variable as it was understood, for the start line (fh1_dxbc_form.h).
inline std::string ValueText(const Choice& choice) {
  return std::string("FORZA_TEST_DXBC_SWITCH=") + (choice.force_on ? "on:" : "off:") +
         (choice.all ? "all" : HashList(choice));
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
