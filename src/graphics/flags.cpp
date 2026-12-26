/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/graphics/flags.h>
#include <rex/logging.h>
#include <rex/ui/renderdoc_api.h>

// Default true as in Xenia.
REXCVAR_DEFINE_BOOL(gpu_allow_invalid_fetch_constants, true, "GPU",
                    "Allow invalid fetch constants");
REXCVAR_DEFINE_BOOL(native_2x_msaa, true, "GPU", "Enable native 2x MSAA");
REXCVAR_DEFINE_BOOL(depth_float24_round, false, "GPU", "Round float24 depth values");
REXCVAR_DEFINE_BOOL(depth_float24_convert_in_pixel_shader, false, "GPU",
                    "Convert float24 depth in pixel shader");
REXCVAR_DEFINE_BOOL(depth_transfer_not_equal_test, true, "GPU",
                    "Use not-equal test for depth transfer");
REXCVAR_DEFINE_BOOL(gamma_render_target_as_unorm16, true, "GPU",
                    "Use R16G16B16A16_UNORM for gamma render targets (more accurate than sRGB)")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_STRING(dump_shaders, "", "GPU", "Path to dump shaders to");
REXCVAR_DEFINE_BOOL(use_fuzzy_alpha_epsilon, false, "GPU",
                    "Use approximate compare for alpha test values to prevent "
                    "flickering on NVIDIA graphics cards");
REXCVAR_DEFINE_BOOL(gpu_debug_markers, false, "GPU",
                    "Insert debug markers into GPU command streams for tools "
                    "like PIX and RenderDoc. Automatically enabled when "
                    "RenderDoc is detected.");

bool IsGpuDebugMarkersEnabled() {
  static bool cached = false;
  static bool result = false;
  if (!cached) {
    cached = true;
    if (REXCVAR_GET(gpu_debug_markers)) {
      result = true;
      REXLOG_INFO("GPU debug markers enabled via CVar");
    } else {
      auto renderdoc_api = rex::ui::RenderDocAPI::CreateIfConnected();
      if (renderdoc_api) {
        result = true;
        REXLOG_INFO("GPU debug markers auto-enabled (RenderDoc detected)");
      }
    }
  }
  return result;
}

REXCVAR_DEFINE_UINT32(fh1_native_scene_width, 0, "GPU",
                      "FH1 explicit scene width in pixels (0 uses the default)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_UINT32(fh1_native_scene_height, 0, "GPU",
                      "FH1 explicit scene height in pixels (0 uses the default)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DEFINE_INT32(forza_native_width, 0, "GPU",
                     "FH1 active drawing width (0 uses integer scale)")
    .range(0, 8960)
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_INT32(forza_native_height, 0, "GPU",
                     "FH1 active drawing height (0 uses integer scale)")
    .range(0, 5040)
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

// FH1 (#607, patch 1470): a test setting, to be removed once the saving is measured and the
// pattern runs have passed. The deferred command streams (Vulkan, Direct3D 12) grow without
// zeroing the new words (0, the default). 1 zeroes every new word as before 1470, so the two can
// be alternated inside one run to measure the saving. 2 fills every new word with 0xCD bytes
// before the command writes it: a field a writer forgets then holds a value that breaks
// something visibly, instead of a plausible old one or a zero. Read at each submission's start
// (uninitialized_allocator.h DeferredStreamFillByte).
REXCVAR_DEFINE_INT32(fh1_deferred_stream_fill, 0, "GPU",
                     "Testing: how the deferred command streams fill their new words: 0 not at "
                     "all (default), 1 zeroes as before patch 1470 (to measure it), 2 0xCD bytes "
                     "(to find a field a command does not write)")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kHotReload)
    .debug_only();

// FH1 (#164): seam-safe sampling of the car paint's dirt map (SpirvShaderTranslator::
// Fh1DirtSeamInterpolator), idea from ReGPU's Forza Motorsport 2 port (MIT).
REXCVAR_DEFINE_BOOL(fh1_dirt_seam_fix, true, "GPU",
                    "FH1: sample the car paint's dirt map without a seam down the bonnet's centre "
                    "line (Vulkan)");

// Built-in FH1 ultrawide presentation, adapted from Pinyon Shift (BSD-3-Clause).
REXCVAR_DEFINE_BOOL(forza_present_16_9, false, "GPU",
                    "Use FH1's 16:9 source aspect before presentation");
REXCVAR_DEFINE_DOUBLE(forza_ultrawide_hud_x, 1.0, "GPU", "FH1 HUD X scale")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(forza_ultrawide_hud_y, 1.0, "GPU", "FH1 HUD Y scale")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(forza_ultrawide_hud_offset_x, 0.0, "GPU", "FH1 HUD X offset")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_DOUBLE(forza_ultrawide_hud_offset_y, 0.0, "GPU", "FH1 HUD Y offset")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_DOUBLE(forza_ultrawide_hud_edge_shift, 0.0, "GPU", "FH1 horizontal HUD edge-anchor distance")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
