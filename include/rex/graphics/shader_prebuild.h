#pragma once
// FH1 (#1074, patch 1300): the launcher's "Prebuild shaders" run (`shader_prebuild_only`, defined
// in command_processor.cpp for every backend).
//
// The launcher starts the game with --shader_prebuild_only=true and waits for the process to end
// with exit code 0 after logging a line that contains "SHADER_PREBUILD: complete" (FH1
// launcher/forza_launcher/shader_prebuild.py, DONE_LINE). Each backend's command processor does
// it at the end of InitializeShaderStorage, once the stored pipelines are created and before the
// guest starts: Vulkan in VulkanCommandProcessor::InitializeShaderStorage, Direct3D 12 in
// D3D12CommandProcessor::InitializeShaderStorage, with the same line.
//
// InitializeShaderStorage is only reached with store_shaders on: GraphicsSystem's returns before
// calling it otherwise. A prebuild run with store_shaders off would start the game and never end,
// so Direct3D 12 refuses it when its command processor is set up, with an error line and a
// non-zero exit code (the launcher shows the run's last error line).

namespace rex::graphics {

// What the Vulkan command processor logs (literally) and Direct3D 12 logs from here.
inline constexpr char kShaderPrebuildCompleteLine[] = "SHADER_PREBUILD: complete, exiting";
inline constexpr char kShaderPrebuildNoStorageLine[] =
    "SHADER_PREBUILD: store_shaders is off, so no pipelines are stored to prebuild and the run "
    "would never end; start it with --store_shaders=true. Exiting";
inline constexpr int kShaderPrebuildRefusedExitCode = 1;

enum class ShaderPrebuildStart {
  kGame,             // Not a prebuild run: the game starts as usual.
  kPrebuild,         // Create the stored pipelines, log kShaderPrebuildCompleteLine, exit with 0.
  kRefuseNoStorage,  // A prebuild run without shader storage: log the refusal, exit non-zero.
};

constexpr ShaderPrebuildStart DecideShaderPrebuildStart(bool shader_prebuild_only,
                                                        bool store_shaders) {
  if (!shader_prebuild_only) {
    return ShaderPrebuildStart::kGame;
  }
  return store_shaders ? ShaderPrebuildStart::kPrebuild : ShaderPrebuildStart::kRefuseNoStorage;
}

}  // namespace rex::graphics
