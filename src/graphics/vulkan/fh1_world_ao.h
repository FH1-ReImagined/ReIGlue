// FH1 (#380): the decisions of the world ambient occlusion (fh1_world_ao.cpp), without Vulkan,
// so tools/test_world_ao.cpp can check them.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string_view>

namespace rex::graphics::vulkan::fh1_world_ao {

// Replacing images may wait for the queue and close the current draw's submission. Resume
// and refresh its texture references before continuing, including when allocation failed
// and the guest draw will proceed without AO. A failed resume must abort the draw.
enum class ResourceStatus { kReady, kUnavailable, kSubmissionFailed };
template <typename Update, typename IsOpen, typename Resume, typename Refresh>
ResourceStatus PrepareResourcesForDraw(Update&& update, IsOpen&& is_open, Resume&& resume,
                                      Refresh&& refresh) {
  const bool ready = update();
  if (!is_open()) {
    if (!resume()) return ResourceStatus::kSubmissionFailed;
    refresh();
  }
  return ready ? ResourceStatus::kReady : ResourceStatus::kUnavailable;
}

// The stencil's 8-bit view is a texture request through a fetch constant the draw does not use
// (#823). A request that finds a texture outdated (a memory watch fired since the draw's own
// request) resets every binding and resolves only the constants it was given, so after the
// borrowed one is put back the draw's own textures are requested again: otherwise the first
// shadow pass sampled null views for its depth and shadow map that frame, and its cascade (the
// nearest ground) went black. Returns the borrowed constant's view.
template <typename Borrow, typename Request, typename View, typename Restore>
auto RequestThroughBorrowedFetch(uint32_t draw_mask, uint32_t borrowed_mask, Borrow&& borrow,
                                 Request&& request, View&& view, Restore&& restore) {
  borrow();
  request(borrowed_mask);
  auto result = view();
  restore();
  request(draw_mask);
  return result;
}

// The game's `world_ambient_occlusion`: 0 off, 1 low, 2 high; anything else is off.
inline int Level(std::string_view value) {
  return value == "high" ? 2 : value == "low" ? 1 : 0;
}
// The occlusion's strength (SAO intensity) for a level.
inline float Intensity(int level) { return level >= 2 ? 1.0f : 0.6f; }

// The engine effect's ApplyShadows techniques: the pixel shaders of the shadow mask's passes
// (tf0 the scene depth, tf1 the cascade's shadow map).
inline constexpr uint64_t kShadowPasses[] = {0x93626E75D17576C5ull, 0x26EB620936001876ull,
                                             0x11824C2EC1B156C6ull, 0x26C4FD34AECBE4DEull,
                                             0xFCDF9BE8C57F7D01ull, 0x8418C40F121D7EA7ull,
                                             0x22DA22B5639EBAE4ull};
inline bool IsShadowPass(uint64_t hash) {
  return std::find(std::begin(kShadowPasses), std::end(kShadowPasses), hash) !=
         std::end(kShadowPasses);
}

// Where the occlusion is computed: half the scene's resolution from 1920 pixels wide (render
// scale 2 and above), the scene's own below.
struct Grid {
  uint32_t downsample, width, height;
};
constexpr Grid GridFor(uint32_t width, uint32_t height) {
  const uint32_t d = width >= 1920 ? 2 : 1;
  return {d, (width + d - 1) / d, (height + d - 1) / d};
}

struct ImageSize {
  uint32_t width = 0, height = 0;
};

// In split rendering the scene and HUD can alternate on successive frames. Keep the larger
// images only while that size still belongs to the other cache. A live mode change can shrink
// the allocation. The compose shader bounds its 8x8 groups by the allocated image size, so
// require whole groups (four pixels per texel) when drawing into a smaller rectangle.
constexpr bool CanReuseImages(ImageSize allocated, ImageSize draw, ImageSize other) {
  if (allocated.width == draw.width && allocated.height == draw.height)
    return true;
  if (allocated.width != other.width || allocated.height != other.height ||
      draw.width > allocated.width || draw.height > allocated.height || draw.width % 32 ||
      draw.height % 8)
    return false;
  // Below 1920 the AO grid is full resolution and may grow even when the scene shrinks.
  const auto capacity = GridFor(allocated.width, allocated.height);
  const auto grid = GridFor(draw.width, draw.height);
  return grid.width <= capacity.width && grid.height <= capacity.height;
}

// The shadow passes rebuild a pixel's view position from the depth with their pixel constants:
// view z = c25.y / (1 - c25.x - depth), x = z * ndc.x / c0.x, y = z * ndc.y / c1.y. Out: A, B
// and the tangents of half the field of view in x and y.
inline bool Projection(float c0x, float c1y, float c25x, float c25y, float out[4]) {
  if (!std::isfinite(c0x) || !std::isfinite(c1y) || !std::isfinite(c25x) ||
      !std::isfinite(c25y) || c25y == 0.0f || std::fabs(c0x) < 1e-3f || std::fabs(c1y) < 1e-3f)
    return false;
  out[0] = c25x;
  out[1] = c25y;
  out[2] = 1.0f / std::fabs(c0x);
  out[3] = 1.0f / std::fabs(c1y);
  return true;
}
// The view distance of a depth value with those constants (the compute shaders' viewZ); 0 for
// the sky.
inline float ViewZ(const float projection[4], float depth) {
  const float den = 1.0f - projection[0] - depth;
  const float z = std::fabs(projection[1] / (std::fabs(den) > 1e-20f ? den : 1e-20f));
  return depth <= 0.0f || !std::isfinite(z) ? 0.0f : z;
}

// The depth pre-pass's stencil (the low byte of the resolved depth): 0 the static world,
// 3 x an object id for the cars, 128 the ground around the player's car, 129 the
// alpha-tested trees. Cars and trees keep their own shading (the compose shader's
// keepsItsShading).
inline bool KeepsItsShading(uint32_t stencil) {
  return (stencil >= 1 && stencil < 128) || stencil == 129;
}

// Radius (m), and the distance range over which the occlusion fades out (m).
inline constexpr float kRadius = 1.5f, kFadeStart = 60.0f, kFadeEnd = 160.0f;

}  // namespace rex::graphics::vulkan::fh1_world_ao
