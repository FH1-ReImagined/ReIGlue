// FH1 (#1074, patch 1300): the shader prebuild run's start decision and log lines
// (rex/graphics/shader_prebuild.h), which every backend follows.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/shader_prebuild.h>

#include <cassert>
#include <string_view>

using rex::graphics::DecideShaderPrebuildStart;
using rex::graphics::ShaderPrebuildStart;

int main() {
  // A normal start, whatever store_shaders says.
  static_assert(DecideShaderPrebuildStart(false, true) == ShaderPrebuildStart::kGame);
  static_assert(DecideShaderPrebuildStart(false, false) == ShaderPrebuildStart::kGame);
  // A prebuild run with the shader storage: create the stored pipelines and exit.
  static_assert(DecideShaderPrebuildStart(true, true) == ShaderPrebuildStart::kPrebuild);
  // A prebuild run without it never reaches InitializeShaderStorage: refused.
  static_assert(DecideShaderPrebuildStart(true, false) == ShaderPrebuildStart::kRefuseNoStorage);
  assert(DecideShaderPrebuildStart(true, false) == ShaderPrebuildStart::kRefuseNoStorage);

  // The launcher (FH1 launcher/forza_launcher/shader_prebuild.py) takes a run as done when the
  // log has a line containing DONE_LINE and the exit code is 0. The Vulkan command processor logs
  // exactly kShaderPrebuildCompleteLine.
  constexpr std::string_view kLauncherDoneLine = "SHADER_PREBUILD: complete";
  constexpr std::string_view complete = rex::graphics::kShaderPrebuildCompleteLine;
  static_assert(complete == "SHADER_PREBUILD: complete, exiting");
  assert(complete.find(kLauncherDoneLine) != std::string_view::npos);
  // The refusal must never read as done, and must exit non-zero.
  constexpr std::string_view refused = rex::graphics::kShaderPrebuildNoStorageLine;
  assert(refused.find(kLauncherDoneLine) == std::string_view::npos);
  assert(refused.find("store_shaders") != std::string_view::npos);
  static_assert(rex::graphics::kShaderPrebuildRefusedExitCode != 0);
  return 0;
}
