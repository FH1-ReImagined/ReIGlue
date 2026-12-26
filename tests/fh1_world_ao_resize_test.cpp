// FH1 #1137: the logged 1440p scene and 4K HUD alternate after returning to the world.
#include "fh1_world_ao.h"

namespace ao = rex::graphics::vulkan::fh1_world_ao;

constexpr ao::ImageSize kScene{2560, 1440}, kHud{3840, 2160};

constexpr int SplitReplacements() {
  ao::ImageSize allocated{};
  int replacements = 0;
  for (auto draw : {kScene, kHud, kScene, kHud, kScene}) {
    const auto other = draw.width == kScene.width ? kHud : kScene;
    if (!ao::CanReuseImages(allocated, draw, other)) {
      if (allocated.width)
        ++replacements;
      allocated = draw;
    }
  }
  return replacements;
}

static_assert(SplitReplacements() == 1);
static_assert(!ao::CanReuseImages({}, kScene, kHud));
static_assert(!ao::CanReuseImages(kScene, kHud, kScene));
static_assert(ao::CanReuseImages(kHud, kScene, kHud));
// The larger mode has gone away. Allow its images to shrink again.
static_assert(!ao::CanReuseImages(kHud, kScene, {}));
static_assert(!ao::CanReuseImages(kHud, kScene, {1280, 720}));

// A smaller full-resolution scene can have a larger AO grid on either axis.
static_assert(ao::CanReuseImages(kScene, {1280, 720}, kScene));
// The same AO grid in the opposite direction still needs a larger full-resolution factor.
static_assert(!ao::CanReuseImages({1280, 720}, kScene, {1280, 720}));
static_assert(!ao::CanReuseImages(kScene, {1600, 720}, kScene));
static_assert(!ao::CanReuseImages(kScene, {1280, 800}, kScene));
// Compose bounds against the backing image. Rounded dispatches need an exact allocation.
static_assert(!ao::CanReuseImages(kHud, {2561, 1440}, kHud));
static_assert(!ao::CanReuseImages(kHud, {2560, 1441}, kHud));
static_assert(ao::CanReuseImages({2561, 1441}, {2561, 1441}, {}));

int main() {}
