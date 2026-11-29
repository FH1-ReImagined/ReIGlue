/**
 * @file        system/gpu_plugin_loader.cpp
 * @brief       Host-side loader for GPU emulation plugin DLLs
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/system/gpu_plugin.h>

#include <filesystem>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/logging/repeat_filter.h>
#include <rex/platform.h>
#include <rex/platform/dynlib.h>

namespace rex::system {

namespace {

// Plugin binaries follow the SDK's per-config postfix convention; this TU is
// part of rexruntime, so REXGLUE_BUILD_CONFIG matches the plugin's config.
std::string PluginFileName(std::string_view name) {
  constexpr std::string_view kConfig = REXGLUE_BUILD_CONFIG;
  std::string_view postfix = "";
  if (kConfig == "Debug") {
    postfix = "d";
  } else if (kConfig == "RelWithDebInfo") {
    postfix = "rd";
  }
#if REX_PLATFORM_WIN32
  return fmt::format("rexgpu-{}{}.dll", name, postfix);
#elif REX_PLATFORM_MAC
  return fmt::format("librexgpu-{}{}.dylib", name, postfix);
#else
  return fmt::format("librexgpu-{}{}.so", name, postfix);
#endif
}

// Plugins stay loaded for process lifetime: guest threads may still be in
// plugin code pages at shutdown.
std::vector<platform::DynamicLibrary>& LoadedPlugins() {
  static std::vector<platform::DynamicLibrary> plugins;
  return plugins;
}

// FH1 (1190, #980): a game that loads its plugin in OnPreSetup and then lets ReXApp try again
// would log the same failure twice; an identical line right after the last one is dropped, and
// a successful load forgets it.
rex::log::RepeatFilter& LoadFailureFilter() {
  static rex::log::RepeatFilter filter;
  return filter;
}

void LogLoadFailure(const std::string& line) {
  if (LoadFailureFilter().ShouldLog(line))
    REXSYS_ERROR("{}", line);
}

}  // namespace

std::unique_ptr<IGraphicsSystem> LoadGpuPlugin(std::string_view name, std::string_view backend) {
  return LoadGpuPlugin(name, backend, nullptr);
}

std::unique_ptr<IGraphicsSystem> LoadGpuPlugin(std::string_view name, std::string_view backend,
                                               std::string* error) {
  auto path = rex::filesystem::GetExecutableFolder() / PluginFileName(name);
  const std::string where = rex::path_to_utf8(path);
  const std::string file = rex::path_to_utf8(path.filename());
  // FH1 (#980): the reason also goes to the caller, for the message the player sees.
  auto fail = [error](std::string reason) {
    if (error)
      *error = std::move(reason);
    return nullptr;
  };
  if (!std::filesystem::exists(path)) {
    // Player wording first; the developer hint (how a game stages the plugin) is debug only.
    LogLoadFailure(fmt::format(
        "GPU plugin '{}' not found at {}. Rebuild the game; if it goes missing again, look in "
        "your security software's quarantine.",
        name, where));
    REXSYS_DEBUG("GPU plugin '{}': a game stages it with GPU_PLUGINS {} in rexglue_configure_target",
                 name, name);
    return fail(
        fmt::format("{} is not next to the executable. Rebuild the game; if it goes "
                    "missing again, look in your security software's quarantine.",
                    file));
  }

  platform::DynamicLibrary library;
  std::string load_error;
  if (!library.Load(path, platform::SymbolResolution::kImmediate, &load_error)) {
    // dlerror()'s text starts with the path already; Windows' does not name the file.
    const bool named = load_error.find(where) != std::string::npos;
    LogLoadFailure(fmt::format("GPU plugin '{}' failed to load: {}", name,
                               named ? load_error : fmt::format("{}: {}", where, load_error)));
    return fail(fmt::format("{} did not load. {}", file, load_error));
  }

  auto abi_version_fn = library.GetSymbol<GpuAbiVersionFn>(kGpuAbiVersionSymbol);
  auto create_fn = library.GetSymbol<GpuCreateFn>(kGpuCreateSymbol);
  if (!abi_version_fn || !create_fn) {
    LogLoadFailure(fmt::format(
        "GPU plugin '{}' is not a rexglue GPU plugin (missing {} / {} exports): {}", name,
        kGpuAbiVersionSymbol, kGpuCreateSymbol, where));
    return fail(fmt::format("{} is not a rexglue GPU plugin (missing {} / {} exports).", file,
                            kGpuAbiVersionSymbol, kGpuCreateSymbol));
  }

  uint32_t plugin_abi = abi_version_fn();
  if (plugin_abi != kGpuPluginAbiVersion) {
    LogLoadFailure(fmt::format("GPU plugin '{}' has ABI version {}, host expects {}: {}", name,
                               plugin_abi, kGpuPluginAbiVersion, where));
    return fail(fmt::format("{} has ABI version {}, the runtime expects {}: rebuild the game.",
                            file, plugin_abi, kGpuPluginAbiVersion));
  }

  std::string backend_str(backend);
  GpuCreateInfo info{};
  info.struct_size = sizeof(GpuCreateInfo);
  info.backend = backend_str.c_str();

  IGraphicsSystem* graphics_system = create_fn(kGpuPluginAbiVersion, &info);
  if (!graphics_system) {
    LogLoadFailure(fmt::format("GPU plugin '{}' factory returned no graphics system (backend '{}')",
                               name, backend_str));
    return fail(
        fmt::format("{} could not make a graphics system (backend '{}').", file, backend_str));
  }

  // FH1 (1190, #980): say so when it loads, so a log can tell "loaded" from "not reached".
  LoadFailureFilter().Reset();
  REXSYS_INFO("GPU plugin '{}' loaded: {}", name, where);
  LoadedPlugins().push_back(std::move(library));
  return std::unique_ptr<IGraphicsSystem>(graphics_system);
}

}  // namespace rex::system
