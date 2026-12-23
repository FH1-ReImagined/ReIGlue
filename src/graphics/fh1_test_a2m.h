// FH1 (1570, test only): FORZA_TEST_A2M, a look at the console's alpha to mask (Forza Horizon 1:
// ReImagined #1235). Never for play.
//
// The translated pixel shaders emulate alpha to mask: the system constant `alpha_to_mask` holds
// RB_COLORCONTROL's four 2-bit offsets (bits 0:7) and an enable bit (bit 8), and at 1x MSAA a
// pixel is covered when alpha >= 1 - offset / 4, the offset picked by the pixel's place in its
// 2x2 block. With the dithered offsets 3, 1, 0, 2 the top-left pixel is covered from alpha 0.25,
// the next one from 0.5. The green cockpit of #1235 is exactly that: one pixel of every 2x2 block
// wrong, the top-left one. The switch tells whether that emulation is what draws it:
// - `log`: nothing changes. Each new combination of pixel shader, RB_COLORCONTROL's alpha-to-mask
//   bits, RB_BLENDCONTROL0, RB_ALPHA_REF, RB_SURFACE_INFO and RB_COLOR_INFO (colour target 0) among
//   the draws with alpha to mask on gets one line (at most kMaxLines, then one line that says so),
//   and every 10 s a count of those draws by MSAA;
// - `off`: as `log`, and the system constant is 0 for every draw: no alpha to mask, a draw that
//   uses it covers all its pixels;
// - `nodither`: as `log`, and the offsets are 2, 2, 2, 2: one threshold (0.5 at 1x) for every
//   pixel of a 2x2 block.
// Anything else (and an empty value) leaves it off, with a warning for a value that is not empty.
// Off (unset, the default), `active` stays null: one test of it where the system constant is set
// for a draw and one at the swap, nothing else, no line.
//
// Read once when the command processor starts: Direct3D 12 in its SetupContext, Vulkan with the
// 0681 test aids (fh1_test_aids.h). Both renderers set the same system constant from the same
// register. The parts without the GPU are here, for tests/fh1_test_a2m_test.cpp.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <tuple>

namespace rex::graphics::fh1_test_a2m {

enum class Mode : uint8_t { kLog, kOff, kNoDither };

enum class Parsed : uint8_t {
  kUnset,  // no variable, or an empty value: off, no line
  kSet,    // log, off or nodither
  kJunk,   // anything else: off, with a warning
};

inline Parsed Parse(const char* value, Mode* mode) {
  if (!value || !*value)
    return Parsed::kUnset;
  if (std::strcmp(value, "log") == 0) {
    *mode = Mode::kLog;
  } else if (std::strcmp(value, "off") == 0) {
    *mode = Mode::kOff;
  } else if (std::strcmp(value, "nodither") == 0) {
    *mode = Mode::kNoDither;
  } else {
    return Parsed::kJunk;
  }
  return Parsed::kSet;
}

inline const char* ModeName(Mode mode) {
  switch (mode) {
    case Mode::kOff:
      return "off";
    case Mode::kNoDither:
      return "nodither";
    default:
      return "log";
  }
}

// The system constant's parts (dxbc_translator.h, SystemConstants::alpha_to_mask).
constexpr uint32_t kEnableBit = UINT32_C(1) << 8;
constexpr uint32_t kOffsetsMask = 0xFF;
// Offsets 2, 2, 2, 2: undithered alpha to mask (registers.h, RB_COLORCONTROL).
constexpr uint32_t kUndithered = 0xAA;
// Combination lines before the cap.
constexpr uint32_t kMaxLines = 64;
// Seconds between the count lines.
constexpr int64_t kLineMs = 10000;

// The value the shaders get for a draw whose constant (from the registers) is `alpha_to_mask`.
inline uint32_t Apply(Mode mode, uint32_t alpha_to_mask) {
  if (!(alpha_to_mask & kEnableBit))
    return alpha_to_mask;
  switch (mode) {
    case Mode::kOff:
      return 0;
    case Mode::kNoDither:
      return (alpha_to_mask & ~kOffsetsMask) | kUndithered;
    default:
      return alpha_to_mask;
  }
}

// What the line says of a draw (the registers as the guest set them).
struct DrawFacts {
  uint64_t pixel_shader = 0;   // the pixel shader's ucode hash, 0 without one
  uint32_t colorcontrol = 0;   // RB_COLORCONTROL
  uint32_t blendcontrol0 = 0;  // RB_BLENDCONTROL0
  uint32_t alpha_ref = 0;      // RB_ALPHA_REF, the float's bits
  uint32_t surface_info = 0;   // RB_SURFACE_INFO
  uint32_t color_info = 0;     // RB_COLOR_INFO (colour target 0)
};

// RB_COLORCONTROL's alpha-to-mask parts: the enable bit (4) and the offsets (24-31).
constexpr uint32_t kColorControlA2mBits = 0xFF000010u;

inline int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The switch's state and counts (on the command processor's thread).
class Watch {
 public:
  Watch(Mode mode, int64_t now_ms) : mode_(mode), line_ms_(now_ms) {}
  Mode mode() const { return mode_; }

  // At a draw whose system constant has the enable bit: the value the shaders get. A new
  // combination's line goes to *line (left empty otherwise).
  uint32_t Draw(const DrawFacts& f, uint32_t alpha_to_mask, uint64_t frame, std::string* line) {
    const uint32_t msaa = (f.surface_info >> 16) & 3;
    ++counts_[msaa < 3 ? msaa : 2];
    if ((alpha_to_mask & kOffsetsMask) != kUndithered)
      ++dithered_;
    const auto key = std::make_tuple(f.pixel_shader, f.colorcontrol & kColorControlA2mBits,
                                     f.blendcontrol0, f.alpha_ref, f.surface_info, f.color_info);
    if (combinations_ < kMaxLines + 1 && seen_.insert(key).second) {
      ++combinations_;
      if (combinations_ <= kMaxLines) {
        *line = CombinationLine(f, alpha_to_mask, frame);
      } else {
        char text[160];
        std::snprintf(text, sizeof(text),
                      "FORZA_TEST_A2M: %u combinations logged; no more combination lines (the "
                      "10 s counts go on)",
                      kMaxLines);
        *line = text;
      }
    }
    return Apply(mode_, alpha_to_mask);
  }

  // At a swap: the count line, once kLineMs have passed since the last one (or the start).
  bool TakeLine(int64_t now_ms, std::string* line) {
    if (now_ms - line_ms_ < kLineMs)
      return false;
    *line = CountLine(double(now_ms - line_ms_) * 1e-3);
    line_ms_ = now_ms;
    return true;
  }

  // The warning when it starts.
  static std::string StartLine(Mode mode) {
    std::string text = std::string("FORZA_TEST_A2M=") + ModeName(mode) +
                       ": TEST SWITCH ON, never for play: draws with alpha to mask on are logged "
                       "(one line per new combination of pixel shader, RB_COLORCONTROL alpha-to-"
                       "mask bits, RB_BLENDCONTROL0, RB_ALPHA_REF, RB_SURFACE_INFO and "
                       "RB_COLOR_INFO, at most " +
                       std::to_string(kMaxLines) + ") and counted every 10 s by MSAA";
    switch (mode) {
      case Mode::kOff:
        text +=
            "; alpha to mask is switched off for every draw (a draw that uses it covers all "
            "its pixels): the picture is wrong by design";
        break;
      case Mode::kNoDither:
        text +=
            "; the alpha-to-mask offsets are forced to 2,2,2,2 (no dither: one threshold for "
            "every pixel of a 2x2 block): the picture is wrong by design";
        break;
      default:
        text += "; nothing else changes";
        break;
    }
    return text;
  }

  uint64_t count(uint32_t msaa) const { return counts_[msaa]; }
  uint32_t combinations() const { return combinations_ < kMaxLines ? combinations_ : kMaxLines; }

 private:
  std::string CombinationLine(const DrawFacts& f, uint32_t alpha_to_mask, uint64_t frame) const {
    float alpha_ref;
    std::memcpy(&alpha_ref, &f.alpha_ref, sizeof(alpha_ref));
    const uint32_t offsets = f.colorcontrol >> 24;
    char text[512];
    std::snprintf(
        text, sizeof(text),
        "FORZA_TEST_A2M: alpha-to-mask combination %u/%u in frame %llu: pixel shader %016llX, %ux "
        "MSAA, offsets %u,%u,%u,%u, RB_COLORCONTROL %08X, RB_BLENDCONTROL0 %08X, RB_ALPHA_REF %g, "
        "RB_SURFACE_INFO %08X (pitch %u), RB_COLOR_INFO %08X (base tile %u, format %u); the "
        "shaders get %03X",
        combinations_, kMaxLines, static_cast<unsigned long long>(frame),
        static_cast<unsigned long long>(f.pixel_shader), 1u << ((f.surface_info >> 16) & 3),
        offsets & 3, (offsets >> 2) & 3, (offsets >> 4) & 3, (offsets >> 6) & 3, f.colorcontrol,
        f.blendcontrol0, double(alpha_ref), f.surface_info, f.surface_info & 0x3FFF, f.color_info,
        f.color_info & 0x7FF, (f.color_info >> 16) & 0xF, Apply(mode_, alpha_to_mask));
    return text;
  }

  std::string CountLine(double seconds) {
    const uint64_t n1 = counts_[0] - last_[0], n2 = counts_[1] - last_[1],
                   n4 = counts_[2] - last_[2];
    const uint64_t dithered = dithered_ - last_dithered_;
    last_ = counts_;
    last_dithered_ = dithered_;
    char text[320];
    std::snprintf(text, sizeof(text),
                  "FORZA_TEST_A2M=%s: TEST SWITCH ON, %llu alpha-to-mask draws in the last %.1f s "
                  "(1x %llu, 2x %llu, 4x %llu; %llu with dithered offsets), %u combinations so far",
                  ModeName(mode_), static_cast<unsigned long long>(n1 + n2 + n4), seconds,
                  static_cast<unsigned long long>(n1), static_cast<unsigned long long>(n2),
                  static_cast<unsigned long long>(n4), static_cast<unsigned long long>(dithered),
                  combinations());
    return text;
  }

  Mode mode_;
  int64_t line_ms_;
  std::array<uint64_t, 3> counts_ = {};  // 1x, 2x, 4x
  std::array<uint64_t, 3> last_ = {};
  uint64_t dithered_ = 0;
  uint64_t last_dithered_ = 0;
  uint32_t combinations_ = 0;  // kMaxLines + 1 once the cap's line was given
  std::set<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> seen_;
};

// Set by the command processor when the switch is on, cleared at its shutdown; null otherwise.
inline Watch* active = nullptr;

}  // namespace rex::graphics::fh1_test_a2m
