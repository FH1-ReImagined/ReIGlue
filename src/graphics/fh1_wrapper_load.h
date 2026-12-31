// ReIGlue 1840 (Forza Horizon 1: ReImagined #1297): what happens to a 3D texture's 2D wrapper
// image after a load of its data, on both renderers, and the test aid that makes such a load fail.
//
// The game samples some 3D textures as 2D ones. The texture cache then makes a second, 2D image
// (the wrapper) and loads the first slice into it. TextureCache::LoadTextureData can report a
// failure at two different moments:
// - early, before anything was recorded (no memory for a buffer, no load shader): no command names
//   the wrapper's image, so it can be destroyed at once;
// - late, after the copy into the image was recorded: the CPU wrote the texture's memory between
//   the upload and the watch on it (Texture::MakeUpToDateAndWatch), so the data may be old. The
//   recorded copy names the image, and the command buffer is replayed later (on Vulkan by the
//   submission thread): destroying the image here made the driver read a destroyed image.
// So after a late failure the wrapper stays, is drawn with what was loaded, and is loaded again
// when it is next requested, as every other texture is.
//
// The test aid, never for play: FORZA_TEST_WRAPPER_LOAD_FAIL=<n> makes every n-th wrapper load
// that recorded its copy fail there, as if the CPU had written the memory. <n>:destroy also
// destroys the wrapper at once, as before 1840, to show the fault: expect a crash. Read once, when
// the first texture cache is made. Off (unset, the default) `active` stays null, and each texture
// load costs one test of it.
//
// The parts without the GPU are here, for tests/wrapper_load_test.cpp.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace rex::graphics::fh1_wrapper_load {

enum class After : uint8_t {
  kReady,         // loaded
  kKeepAndRetry,  // failed, but recorded commands name the image: keep it, load it again later
  kDestroy,       // failed, and no command names the image
};

// copy_recorded: whether any load of this wrapper, this one or an earlier one, recorded its copy.
constexpr After Decide(bool loaded, bool copy_recorded) {
  return loaded ? After::kReady : copy_recorded ? After::kKeepAndRetry : After::kDestroy;
}

enum class Parsed : uint8_t {
  kUnset,  // no variable, or an empty value: off, no line
  kSet,    // <n> or <n>:destroy
  kJunk,   // anything else: off, with a warning
};

constexpr uint32_t kMaxEvery = 1000000;

struct TestAid {
  uint32_t every = 1;
  bool destroy = false;  // the wrapper destroyed at once, as before 1840
  uint64_t loads = 0;    // wrapper loads that recorded their copy
  uint64_t failed = 0;   // those reported as failed

  // One wrapper load that recorded its copy: whether it is to fail.
  bool Fails() {
    if (++loads % every)
      return false;
    ++failed;
    return true;
  }

  // Whether to write the count now: 1, 2, 4, ... 512, then every 1000th.
  bool CountLineDue() const {
    return failed && (failed < 1000 ? !(failed & (failed - 1)) : !(failed % 1000));
  }

  std::string CountLine() const {
    char text[160];
    std::snprintf(text, sizeof(text),
                  "FORZA_TEST_WRAPPER_LOAD_FAIL: %llu of %llu wrapper loads failed on purpose, "
                  "after their copy was recorded",
                  static_cast<unsigned long long>(failed), static_cast<unsigned long long>(loads));
    return text;
  }

  std::string StartLine() const {
    char text[320];
    std::snprintf(text, sizeof(text),
                  "FORZA_TEST_WRAPPER_LOAD_FAIL=%u%s: TEST SWITCH ON, never for play: one in %u "
                  "loads of a 3D texture's 2D wrapper fails after its copy was recorded%s",
                  every, destroy ? ":destroy" : "", every,
                  destroy ? ", and the wrapper's image is destroyed at once, as before 1840: "
                            "expect a crash"
                          : "");
    return text;
  }
};

inline Parsed Parse(const char* value, TestAid* out) {
  if (!value || !*value)
    return Parsed::kUnset;
  uint32_t every = 0;
  const char* c = value;
  for (; *c >= '0' && *c <= '9'; ++c) {
    every = every * 10 + uint32_t(*c - '0');
    if (every > kMaxEvery)
      return Parsed::kJunk;
  }
  if (!every)
    return Parsed::kJunk;
  const std::string rest(c);
  if (!rest.empty() && rest != ":destroy")
    return Parsed::kJunk;
  *out = TestAid{};
  out->every = every;
  out->destroy = !rest.empty();
  return Parsed::kSet;
}

// The aid, when it is on: set once by the first texture cache, used on the command processor's
// thread only.
inline TestAid storage;
inline TestAid* active = nullptr;

}  // namespace rex::graphics::fh1_wrapper_load
