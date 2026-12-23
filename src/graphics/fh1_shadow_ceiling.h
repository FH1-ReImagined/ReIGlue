// FH1 (1550, test only): FORZA_TEST_SHADOW_CEILING=1, the sun shadow maps' round trip through
// guest memory switched off, to time what any change to that round trip could save at most
// (Forza Horizon 1: ReImagined #1233). The picture is wrong by design: never for play.
//
// FH1 draws four sun shadow maps a frame on one 1x D24S8 depth target and resolves each to its
// own 1024x1024 texture in guest memory (the copy writes the depth as k_8_8_8_8, which the shadow
// mask then reads back as k_24_8): the resolve dumps the host render target into the EDRAM buffer
// and copies it to guest memory, which makes the texture out of date, so the mask's next use loads
// it again. With the switch on:
// - each map's first kStockResolves such resolves run as usual (for the atlas, which takes one
//   512x512 quadrant at a time, that is each quadrant twice), and so do the loads until the map's
//   first resolve is skipped: the textures then hold shadows the game really drew;
// - every later such resolve does nothing: no dump, no copy, no invalidation of the textures in
//   its range (it is still a resolve to the command processor, which sees it write nothing);
// - a k_24_8 1024x1024 texture at one of the maps' addresses is then not loaded again: it is
//   marked up to date and watched again instead, also when another resolve wrote over it (the
//   shadow mask's output and the post chain write over two of the maps every frame). Each texture
//   object is loaded once first (a map evicted and made again is loaded again), and one whose
//   memory the CPU has written since is loaded as usual.
// So the shadows the mask reads are those drawn in the first frames: stale, but real shadows. Off
// (unset, the default), nothing of this exists: `active` stays null and each of the two places
// costs one test of it.
//
// Read once when the Vulkan command processor starts (with the 0681 test aids,
// fh1_test_aids.h); Vulkan only. The parts without the GPU are here, for
// tests/fh1_shadow_ceiling_test.cpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace rex::graphics::fh1_shadow_ceiling {

// The four sun shadow maps' guest addresses: RB_COPY_DEST_BASE of their resolves and the base of
// the k_24_8 textures the shadow mask samples. The same in frame traces at 540p without MSAA and at
// 720p with the game's 4x, by day, in the cockpit view and in photo mode (at night the game draws
// none): the cascade atlas (a 512x512 quadrant at a time), the car cascade (all of it) and the two
// near cascades (520x520 each).
constexpr std::array<uint32_t, 4> kMapBases = {0x1D6C5000u, 0x1D295000u, 0x1CE95000u,
                                               0x1CA95000u};
constexpr uint32_t kMapSize = 1024;  // texels, each way
// Resolves of each map that run as usual before the switch skips them: the atlas's four quadrants
// twice, the other maps' first 8 frames.
constexpr uint32_t kStockResolves = 8;

// xenos values the rules compare with (rex/graphics/xenos.h).
constexpr uint32_t kDepthFormatD24S8 = 0;     // xenos::DepthRenderTargetFormat::kD24S8
constexpr uint32_t kMsaa1X = 0;               // xenos::MsaaSamples::k1X
constexpr uint32_t kColorFormat8888 = 6;      // xenos::ColorFormat::k_8_8_8_8 (a depth copy)
constexpr uint32_t kTextureFormat24_8 = 22;   // xenos::TextureFormat::k_24_8

// The map an address is the base of, or -1.
inline int MapIndex(uint32_t address) {
  for (size_t i = 0; i < kMapBases.size(); ++i) {
    if (kMapBases[i] == address) return int(i);
  }
  return -1;
}

// What the resolve rule reads of a resolve.
struct ResolveFacts {
  bool copies_depth = false;    // RB_COPY_CONTROL's source select is the depth buffer
  bool clears = false;          // RB_COPY_CONTROL clears depth or colour
  uint32_t depth_format = 0;    // the depth buffer's format (xenos::DepthRenderTargetFormat)
  uint32_t msaa_samples = 0;    // the depth buffer's samples (xenos::MsaaSamples)
  uint32_t dest_format = 0;     // RB_COPY_DEST_INFO's format as set (xenos::ColorFormat)
  uint32_t dest_pitch = 0;      // RB_COPY_DEST_PITCH, in pixels
  uint32_t dest_height = 0;     // RB_COPY_DEST_PITCH, in pixels
  uint32_t dest_base = 0;       // RB_COPY_DEST_BASE
  uint32_t copy_length = 0;     // the guest memory the copy would write (0: nothing to copy)
  bool scaled = false;          // a render scale above 1
};

enum class ResolveVerdict {
  kStock,            // not a shadow map resolve
  kStockElsewhere,   // a shadow map's shape (depth, D24S8, 1x, no clear, 1024x1024) at
                     // another address: stock, counted (the address list would have missed it)
  kSkip,             // a shadow map resolve: do nothing
};

// The resolve rule: a 1x D24S8 depth copy without a clear, at render scale 1, into a 1024x1024
// k_8_8_8_8 destination at one of the maps' addresses.
inline ResolveVerdict JudgeResolve(const ResolveFacts& f, int* map_out) {
  *map_out = -1;
  if (!f.copies_depth || f.clears || f.depth_format != kDepthFormatD24S8 ||
      f.msaa_samples != kMsaa1X || f.dest_format != kColorFormat8888 ||
      f.dest_pitch != kMapSize || f.dest_height != kMapSize || !f.copy_length || f.scaled) {
    return ResolveVerdict::kStock;
  }
  *map_out = MapIndex(f.dest_base);
  return *map_out < 0 ? ResolveVerdict::kStockElsewhere : ResolveVerdict::kSkip;
}

// What the reload rule reads of a texture.
struct TextureFacts {
  uint32_t format = 0;  // xenos::TextureFormat
  uint32_t width = 0;
  uint32_t height = 0;
  bool plain_2d = false;  // 2D, one layer, tiled, no mips
  bool scaled = false;    // a scaled resolve texture (render scale above 1)
  uint32_t base = 0;      // the base level's guest address
};

// The map a texture is, or -1: k_24_8, 1024x1024, plain 2D, unscaled, at a map's address.
inline int ReloadMap(const TextureFacts& t) {
  if (t.format != kTextureFormat24_8 || t.width != kMapSize || t.height != kMapSize ||
      !t.plain_2d || t.scaled) {
    return -1;
  }
  return MapIndex(t.base);
}

// The switch's state and counts (all on the command processor's thread).
class Ceiling {
 public:
  using Counts = std::array<uint64_t, kMapBases.size()>;

  // At a resolve: true when it must do nothing. A map's first kStockResolves matching resolves
  // run as usual (let through, counted).
  bool Resolve(const ResolveFacts& facts) {
    int map;
    switch (JudgeResolve(facts, &map)) {
      case ResolveVerdict::kSkip:
        if (let_through_[size_t(map)] < kStockResolves) {
          ++let_through_[size_t(map)];
          return false;
        }
        if (!first_skip_) first_skip_ = true;
        ++resolves_skipped_[size_t(map)];
        return true;
      case ResolveVerdict::kStockElsewhere:
        ++elsewhere_;
        return false;
      default:
        return false;
    }
  }

  // At an out-of-date texture of a map (ReloadMap >= 0). `loaded`: the texture object's own flag
  // (false when it is made). True: keep it as it is, not loaded again. False: load it as usual,
  // the first load of that texture object (the flag is set) or a load while the map's resolves
  // still run.
  bool KeepsTexture(int map, bool& loaded) {
    if (!loaded) {
      loaded = true;
      ++first_loads_;
      return false;
    }
    return resolves_skipped_[size_t(map)] != 0;
  }
  void ReloadSkipped(int map) { ++reloads_skipped_[size_t(map)]; }
  // Its memory was written by the CPU since its last load: loaded as usual.
  void ReloadAfterCpuWrite() { ++cpu_reloads_; }

  const Counts& resolves_skipped() const { return resolves_skipped_; }
  const Counts& reloads_skipped() const { return reloads_skipped_; }
  uint64_t elsewhere() const { return elsewhere_; }
  uint64_t first_loads() const { return first_loads_; }
  const Counts& let_through() const { return let_through_; }
  uint64_t let_through_total() const {
    uint64_t n = 0;
    for (uint64_t c : let_through_) n += c;
    return n;
  }
  // True once, after the first skipped resolve (for its log line).
  bool TakeFirstSkip() {
    if (!first_skip_ || first_skip_logged_) return false;
    first_skip_logged_ = true;
    return true;
  }
  uint64_t cpu_reloads() const { return cpu_reloads_; }

  // The minute line's text: the counts since the last line (then remembered as the last line's).
  std::string MinuteLine(double seconds) { return Line("in the last", seconds, true); }
  // The last line, at shutdown: the counts since the last line and in all.
  std::string LastLine(double seconds) {
    const uint64_t resolves = Sum(resolves_skipped_), reloads = Sum(reloads_skipped_);
    std::string text = Line("at shutdown, in the last", seconds, false);
    char all[256];
    std::snprintf(all, sizeof(all),
                  "; in all %llu resolves let through, %llu skipped, %llu reloads skipped, %llu "
                  "resolves of the same shape elsewhere",
                  static_cast<unsigned long long>(let_through_total()),
                  static_cast<unsigned long long>(resolves),
                  static_cast<unsigned long long>(reloads),
                  static_cast<unsigned long long>(elsewhere_));
    return text + all;
  }

 private:
  static uint64_t Sum(const Counts& c) {
    uint64_t n = 0;
    for (uint64_t v : c) n += v;
    return n;
  }
  std::string Line(const char* when, double seconds, bool remember) {
    auto per_map = [](const Counts& now, const Counts& before, uint64_t* total) {
      std::string text;
      *total = 0;
      for (size_t i = 0; i < now.size(); ++i) {
        const uint64_t n = now[i] - before[i];
        *total += n;
        char part[32];
        std::snprintf(part, sizeof(part), "%s%08X %llu", i ? ", " : "", kMapBases[i],
                      static_cast<unsigned long long>(n));
        text += part;
      }
      return text;
    };
    uint64_t resolves, reloads, let;
    const std::string resolve_text = per_map(resolves_skipped_, line_resolves_, &resolves);
    const std::string reload_text = per_map(reloads_skipped_, line_reloads_, &reloads);
    const std::string let_text = per_map(let_through_, line_let_through_, &let);
    char text[640];
    std::snprintf(text, sizeof(text),
                  "FORZA_TEST_SHADOW_CEILING=1: TEST SWITCH ON (shadows are stale by design), %s "
                  "%.1f s %llu shadow map resolves skipped (%s) and %llu reloads skipped (%s); "
                  "stock: %llu resolves let through (%s), %llu resolves of the same shape "
                  "elsewhere, %llu first loads, %llu loads after a CPU write",
                  when, seconds, static_cast<unsigned long long>(resolves), resolve_text.c_str(),
                  static_cast<unsigned long long>(reloads), reload_text.c_str(),
                  static_cast<unsigned long long>(let), let_text.c_str(),
                  static_cast<unsigned long long>(elsewhere_ - line_elsewhere_),
                  static_cast<unsigned long long>(first_loads_ - line_first_loads_),
                  static_cast<unsigned long long>(cpu_reloads_ - line_cpu_reloads_));
    if (remember) {
      line_resolves_ = resolves_skipped_;
      line_reloads_ = reloads_skipped_;
      line_let_through_ = let_through_;
      line_elsewhere_ = elsewhere_;
      line_first_loads_ = first_loads_;
      line_cpu_reloads_ = cpu_reloads_;
    }
    return text;
  }

 private:
  Counts resolves_skipped_{};
  Counts reloads_skipped_{};
  uint64_t elsewhere_ = 0;
  uint64_t first_loads_ = 0;
  uint64_t cpu_reloads_ = 0;
  Counts let_through_{};
  bool first_skip_ = false;
  bool first_skip_logged_ = false;
  Counts line_resolves_{};
  Counts line_let_through_{};
  Counts line_reloads_{};
  uint64_t line_elsewhere_ = 0;
  uint64_t line_first_loads_ = 0;
  uint64_t line_cpu_reloads_ = 0;
};

// Set by the Vulkan command processor when the switch is on, before its first draw, and cleared
// when it shuts down; null otherwise (and always on Direct3D 12).
inline Ceiling* active = nullptr;

}  // namespace rex::graphics::fh1_shadow_ceiling
