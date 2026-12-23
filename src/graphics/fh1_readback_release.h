#pragma once

// ReIGlue 1390 (Direct3D 12) and 1500 (Vulkan): when a host readback buffer the renderer lets go of
// may be destroyed. The GPU copies into it, and the submission with that copy may still be open
// (recorded, not handed to the queue) or submitted and not finished. Header only, no graphics API
// types (tests/d3d12_readback_lifetime_test.cpp).

#include <cstdint>

namespace rex::graphics::fh1_readback_release {

// The submission whose completion the release of a buffer last written by
// `last_written_submission` (0: never written) waits for, or 0 to release it now.
// `completed_submission` is the newest submission the GPU has finished. Submissions count from 1,
// the open one included, so a buffer written in the open submission waits for it.
constexpr uint64_t ReleaseAfterSubmission(uint64_t last_written_submission,
                                          uint64_t completed_submission) {
  return last_written_submission > completed_submission ? last_written_submission : 0;
}

}  // namespace rex::graphics::fh1_readback_release
