#pragma once
// FH1 (#551): the extension the GPU emulation device leaves breadcrumbs with, so that a lost
// device names the draw the GPU was on (graphics/vulkan/fh1_device_lost_trail.h). Set when the
// device is created (cvar gpu_device_lost_breadcrumbs, default on).

namespace rex::ui::vulkan {

enum class Fh1BreadcrumbExtension : int {
  kNone = 0,
  kAmdBufferMarker = 1,  // VK_AMD_buffer_marker (AMD's drivers, RADV)
  kNvCheckpoints = 2,    // VK_NV_device_diagnostic_checkpoints (NVIDIA)
};

Fh1BreadcrumbExtension Fh1GetBreadcrumbExtension();

// FH1 (#1131): VK_EXT_device_fault's deviceFault feature is enabled on the GPU emulation device
// (cvar gpu_device_lost_fault_info, default off, where the driver offers it): after a loss,
// vkGetDeviceFaultInfoEXT gives the driver's report of the fault.
bool Fh1DeviceFaultEnabled();

// FH1 (#1131): a driver call returned VK_ERROR_DEVICE_LOST (the command processor's fence waits
// and submissions, the presenter's acquire and present). vkGetDeviceFaultInfoEXT may only be
// called on a lost device; a loss reported for another failure (a submission that ran out of
// memory, a made-up test loss) does not set this.
void Fh1NoteDriverDeviceLost();
bool Fh1DriverReportedDeviceLost();

}  // namespace rex::ui::vulkan
