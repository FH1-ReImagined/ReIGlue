// FH1 (1570, test only): FORZA_TEST_A2M, a look at the console's alpha to mask (Forza Horizon 1:
// ReImagined #1235). Never for play.
//
// The translated pixel shaders emulate alpha to mask: the system constant `alpha_to_mask` holds
// RB_COLORCONTROL's four 2-bit offsets (bits 0:7) and an enable bit (bit 8), and at 1x MSAA a
// pixel is covered when alpha >= 1 - offset / 4, the offset picked by the pixel's place in its
// 2x2 block. With the dithered offsets 3, 1, 0, 2 the top-left pixel is covered from alpha 0.25
// and the bottom-right one from 0.5 (the other two from 0.75 and 1). The green cockpit of #1235 is
// one pixel of every 2x2 block wrong, the top-left one. The switch tells whether that emulation
// is what draws it:
// - `log`: nothing changes. Each new combination (Key) among the draws with alpha to mask on gets
//   one line, up to kMaxLines; past that the combinations are still counted (up to kMaxKeys) but
//   not named, and the line that says so comes once. Every 10 s a line counts those draws by MSAA,
//   and one line each names the combinations with the most draws in those 10 s, with the last
//   frame each was seen in: the dithered ones first, then the others, at most kTopLines of each;
// - `off`: as `log`, and the system constant is 0 for every draw. That is not a clean frame: every
//   draw with alpha to mask on then writes every pixel it covers, whatever its alpha (alpha cards
//   become solid). It can only show whether alpha to mask makes a pattern, not a right picture;
// - `nodither`: as `log`, and the offsets are 2, 2, 2, 2: one threshold (0.5 at 1x) for every
//   pixel of a 2x2 block, so an alpha in [0.25, 0.5) covers nothing.
// Anything else (and an empty value) leaves it off, with a warning for a value that is not empty.
// Off (unset, the default), `active` stays null: one test of it where the system constant is set
// for a draw and one at the swap, nothing else, no line.
//
// The counts are an upper bound of the draws the constant reaches: a draw is counted where its
// constant is made, also when the host draws it without a pixel shader or the shader does not
// write colour target 0. Both renderers take the pixel shader only when RB_MODECONTROL's EDRAM
// mode is colour+depth and draw_util::IsPixelShaderNeededWithRasterization says so; the line gives
// the EDRAM mode, the same decision ("host pixel shader: yes/no", made with the same calls) and
// what the guest shader's analysis says of colour target 0. The frame number on the lines is the
// renderer's own frame counter; the frame trace (FORZA_GPU_FRAME_TRACE) prints none, so a line and
// a traced draw match by shader hashes.
//
// Read once when the command processor starts: Direct3D 12 in its SetupContext, Vulkan with the
// 0681 test aids (fh1_test_aids.h). Both renderers set the same system constant from the same
// register. On Vulkan's render target path the emulation exists only with sampleRateShading; the
// log counts the draws either way. The parts without the GPU are here, for
// tests/fh1_test_a2m_test.cpp.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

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
// Combinations named by a line; combinations counted (named or not), which bounds the memory.
constexpr uint32_t kMaxLines = 256;
constexpr uint32_t kMaxKeys = 4096;
// Combinations named in each 10 s window, by their draws in it: dithered ones, then the others.
constexpr uint32_t kTopLines = 8;
// Milliseconds between the count lines.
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

// Dithered: the four offsets are not all the same (2,2,2,2, 0,0,0,0 and 3,3,3,3 are not).
inline bool Dithered(uint32_t offsets) {
  const uint32_t o0 = offsets & 3;
  return ((offsets >> 2) & 3) != o0 || ((offsets >> 4) & 3) != o0 || ((offsets >> 6) & 3) != o0;
}

// What the line says of a draw (the registers as the guest set them).
struct DrawFacts {
  uint64_t pixel_shader = 0;   // the guest pixel shader's ucode hash, 0 without one
  uint64_t vertex_shader = 0;  // the guest vertex shader's ucode hash, 0 without one
  int writes_color0 = -1;      // the guest pixel shader writes colour target 0: 1, 0, -1 unknown
  uint32_t colorcontrol = 0;   // RB_COLORCONTROL
  uint32_t color_mask = 0;     // RB_COLOR_MASK
  uint32_t depthcontrol = 0;   // RB_DEPTHCONTROL
  uint32_t blendcontrol0 = 0;  // RB_BLENDCONTROL0
  uint32_t alpha_ref = 0;      // RB_ALPHA_REF, the float's bits
  uint32_t surface_info = 0;   // RB_SURFACE_INFO
  uint32_t color_info = 0;     // RB_COLOR_INFO (colour target 0)
  uint32_t edram_mode = 0;     // RB_MODECONTROL's EDRAM mode (xenos::EdramMode)
  int host_pixel_shader = -1;  // the draw takes the pixel shader on the host: 1, 0, -1 unknown
};

// xenos::EdramMode's values (rex/graphics/xenos.h) and their names on the line.
constexpr uint32_t kEdramColorDepth = 4;
constexpr uint32_t kEdramDepthOnly = 5;
constexpr uint32_t kEdramCopy = 6;
inline const char* EdramModeName(uint32_t mode) {
  switch (mode) {
    case 0:
      return "no operation";
    case kEdramColorDepth:
      return "colour+depth";
    case kEdramDepthOnly:
      return "depth only";
    case kEdramCopy:
      return "copy";
    default:
      return "unknown";
  }
}

// RB_COLORCONTROL's parts in the key: the alpha function and test enable (0-3), alpha to mask (4)
// and the offsets (24-31).
constexpr uint32_t kColorControlKeyBits = 0xFF00001Fu;

using Key = std::tuple<uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                       uint32_t, uint32_t, uint32_t>;

inline Key KeyOf(const DrawFacts& f) {
  return Key(f.pixel_shader, f.vertex_shader, f.colorcontrol & kColorControlKeyBits, f.color_mask,
             f.depthcontrol, f.blendcontrol0, f.alpha_ref, f.surface_info, f.color_info,
             f.edram_mode);
}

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

  // At a draw whose system constant has the enable bit: the value the shaders get. A new named
  // combination's line, or the cap's, goes to *line (left empty otherwise).
  uint32_t Draw(const DrawFacts& f, uint32_t alpha_to_mask, uint64_t frame, std::string* line) {
    const uint32_t msaa = (f.surface_info >> 16) & 3;
    ++counts_[msaa < 3 ? msaa : 2];
    if (Dithered(alpha_to_mask & kOffsetsMask))
      ++dithered_;
    const Key key = KeyOf(f);
    auto it = named_.find(key);
    if (it != named_.end()) {
      Stat& s = stats_[it->second];
      ++s.draws;
      s.last_frame = frame;
    } else if (keys_ < kMaxKeys && others_.find(key) == others_.end()) {
      // A combination not seen before: named while there is room, else only counted.
      ++keys_;
      if (named_.size() < kMaxLines) {
        named_.emplace(key, uint32_t(stats_.size()));
        stats_.push_back(Stat{1, 0, frame, Dithered((f.colorcontrol >> 24) & kOffsetsMask)});
        *line = CombinationLine(f, alpha_to_mask, frame, uint32_t(stats_.size()));
      } else {
        others_.insert(key);
        ++unnamed_draws_;
        if (!cap_line_given_) {
          cap_line_given_ = true;
          char text[200];
          std::snprintf(text, sizeof(text),
                        "FORZA_TEST_A2M: naming stopped in frame %llu, after %u combinations; more "
                        "are counted but not named (the 10 s line gives how many)",
                        static_cast<unsigned long long>(frame), kMaxLines);
          *line = text;
        }
      }
    } else {
      ++unnamed_draws_;  // past the cap, or past kMaxKeys
      // "or more" only when a combination in neither container arrives at kMaxKeys (a repeat of
      // a counted one is not new).
      if (keys_ >= kMaxKeys && others_.find(key) == others_.end())
        keys_saturated_ = true;
    }
    return Apply(mode_, alpha_to_mask);
  }

  // At a swap: once kLineMs have passed since the last lines (or the start), the count line and
  // the lines of the combinations with the most draws in the window. Returns false before that.
  bool TakeLines(int64_t now_ms, std::vector<std::string>* lines) {
    if (now_ms - line_ms_ < kLineMs)
      return false;
    const double seconds = double(now_ms - line_ms_) * 1e-3;
    lines->push_back(CountLine(seconds));
    std::vector<std::pair<uint64_t, uint32_t>> window;  // draws in the window, combination
    for (uint32_t i = 0; i < stats_.size(); ++i) {
      const uint64_t n = stats_[i].draws - stats_[i].draws_at_line;
      if (n)
        window.emplace_back(n, i);
      stats_[i].draws_at_line = stats_[i].draws;
    }
    std::stable_sort(window.begin(), window.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    // The dithered combinations first (they are rare: the most drawn are the undithered foliage),
    // then the others, each at most kTopLines.
    for (int dithered = 1; dithered >= 0; --dithered) {
      uint32_t taken = 0;
      for (size_t k = 0; k < window.size() && taken < kTopLines; ++k) {
        const Stat& s = stats_[window[k].second];
        if (s.dithered != bool(dithered))
          continue;
        ++taken;
        char text[220];
        std::snprintf(text, sizeof(text),
                      "FORZA_TEST_A2M: combination %u%s: %llu draws in the last %.1f s, last in "
                      "frame %llu, %llu in all",
                      window[k].second + 1, s.dithered ? " (dithered)" : "",
                      static_cast<unsigned long long>(window[k].first), seconds,
                      static_cast<unsigned long long>(s.last_frame),
                      static_cast<unsigned long long>(s.draws));
        lines->push_back(text);
      }
    }
    line_ms_ = now_ms;
    return true;
  }

  // The warning when it starts.
  static std::string StartLine(Mode mode) {
    std::string text =
        std::string("FORZA_TEST_A2M=") + ModeName(mode) +
        ": TEST SWITCH ON, never for play: draws with alpha to mask on are logged "
        "(one line per new combination of shaders, RB_MODECONTROL, RB_COLORCONTROL, RB_COLOR_MASK, "
        "RB_DEPTHCONTROL, RB_BLENDCONTROL0, RB_ALPHA_REF, RB_SURFACE_INFO and "
        "RB_COLOR_INFO, " +
        std::to_string(kMaxLines) + " named) and counted every 10 s by MSAA and by combination";
    switch (mode) {
      case Mode::kOff:
        text +=
            "; alpha to mask is switched off for every draw (a draw that uses it covers all "
            "its pixels, whatever its alpha): the picture is wrong by design";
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
  uint32_t named() const { return uint32_t(named_.size()); }
  uint32_t combinations() const { return keys_; }
  // A combination's draws and last frame (index from 0, in the order they were named).
  uint64_t draws_of(uint32_t index) const { return stats_[index].draws; }
  uint64_t last_frame_of(uint32_t index) const { return stats_[index].last_frame; }

 private:
  struct Stat {
    uint64_t draws;
    uint64_t draws_at_line;
    uint64_t last_frame;
    bool dithered;  // the combination's own offsets (RB_COLORCONTROL) are dithered
  };

  std::string CombinationLine(const DrawFacts& f, uint32_t alpha_to_mask, uint64_t frame,
                              uint32_t index) const {
    float alpha_ref;
    std::memcpy(&alpha_ref, &f.alpha_ref, sizeof(alpha_ref));
    const uint32_t offsets = f.colorcontrol >> 24;
    char text[760];
    std::snprintf(
        text, sizeof(text),
        "FORZA_TEST_A2M: alpha-to-mask combination %u in frame %llu: pixel shader %016llX (writes "
        "colour 0: %s; host pixel shader: %s), vertex shader %016llX, RB_MODECONTROL EDRAM mode %u "
        "(%s), %ux MSAA, offsets %u,%u,%u,%u, RB_COLORCONTROL "
        "%08X (alpha test %s, function %u), RB_COLOR_MASK %08X, RB_DEPTHCONTROL %08X, "
        "RB_BLENDCONTROL0 %08X, RB_ALPHA_REF %g, RB_SURFACE_INFO %08X (pitch %u), RB_COLOR_INFO "
        "%08X (base tile %u, format %u); the shaders get %03X",
        index, static_cast<unsigned long long>(frame),
        static_cast<unsigned long long>(f.pixel_shader),
        f.writes_color0 > 0 ? "yes" : (f.writes_color0 == 0 ? "no" : "unknown"),
        f.host_pixel_shader > 0 ? "yes" : (f.host_pixel_shader == 0 ? "no" : "unknown"),
        static_cast<unsigned long long>(f.vertex_shader), f.edram_mode, EdramModeName(f.edram_mode),
        1u << ((f.surface_info >> 16) & 3), offsets & 3, (offsets >> 2) & 3, (offsets >> 4) & 3,
        (offsets >> 6) & 3, f.colorcontrol, (f.colorcontrol & 8) ? "on" : "off", f.colorcontrol & 7,
        f.color_mask, f.depthcontrol, f.blendcontrol0, double(alpha_ref), f.surface_info,
        f.surface_info & 0x3FFF, f.color_info, f.color_info & 0x7FF, (f.color_info >> 16) & 0xF,
        Apply(mode_, alpha_to_mask));
    return text;
  }

  std::string CountLine(double seconds) {
    const uint64_t n1 = counts_[0] - last_[0], n2 = counts_[1] - last_[1],
                   n4 = counts_[2] - last_[2];
    const uint64_t dithered = dithered_ - last_dithered_;
    const uint64_t unnamed = unnamed_draws_ - last_unnamed_;
    last_ = counts_;
    last_dithered_ = dithered_;
    last_unnamed_ = unnamed_draws_;
    char text[400];
    std::snprintf(text, sizeof(text),
                  "FORZA_TEST_A2M=%s: TEST SWITCH ON, %llu alpha-to-mask draws in the last %.1f s "
                  "(1x %llu, 2x %llu, 4x %llu; %llu with dithered offsets; %llu of combinations "
                  "not named), %u%s combinations so far, %u named",
                  ModeName(mode_), static_cast<unsigned long long>(n1 + n2 + n4), seconds,
                  static_cast<unsigned long long>(n1), static_cast<unsigned long long>(n2),
                  static_cast<unsigned long long>(n4), static_cast<unsigned long long>(dithered),
                  static_cast<unsigned long long>(unnamed), keys_,
                  keys_saturated_ ? " or more" : "", named());
    return text;
  }

  Mode mode_;
  int64_t line_ms_;
  std::array<uint64_t, 3> counts_ = {};  // 1x, 2x, 4x
  std::array<uint64_t, 3> last_ = {};
  uint64_t dithered_ = 0;
  uint64_t last_dithered_ = 0;
  uint64_t unnamed_draws_ = 0;
  uint64_t last_unnamed_ = 0;
  uint32_t keys_ = 0;  // distinct combinations seen, named or not (at most kMaxKeys)
  bool keys_saturated_ = false;
  bool cap_line_given_ = false;
  std::map<Key, uint32_t> named_;  // combination -> its index in stats_
  std::vector<Stat> stats_;
  std::set<Key> others_;  // seen past the cap, counted only
};

// Set by the command processor when the switch is on, cleared at its shutdown; null otherwise.
inline Watch* active = nullptr;

}  // namespace rex::graphics::fh1_test_a2m
