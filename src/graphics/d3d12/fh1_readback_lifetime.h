#pragma once

// ReIGlue 1390 (FH1 #1093): when a Direct3D 12 readback buffer that leaves its map may be
// released. A resolve or memory export readback copies into the buffer on the GPU, and the
// submission with that copy may still be open (recorded, not handed to the queue) or submitted
// and not finished when the map lets the buffer go (EvictOldReadbackBuffers: more than
// kMaxReadbackBuffers keys evicts in hash order, whatever their age). Releasing it then frees
// memory a command list still writes. Header only, no Direct3D 12 types
// (tests/d3d12_readback_lifetime_test.cpp).

#include <cstddef>
#include <cstdint>

namespace rex::graphics::d3d12::fh1_readback_lifetime {

// The submission whose completion the release of a buffer last written by
// `last_written_submission` (0: never written) waits for, or 0 to release it now.
// `completed_submission` is the newest submission the GPU has finished. Submissions count from 1,
// the open one included, so a buffer written in the open submission waits for it.
constexpr uint64_t ReleaseAfterSubmission(uint64_t last_written_submission,
                                          uint64_t completed_submission) {
  return last_written_submission > completed_submission ? last_written_submission : 0;
}

// Keeps in `high_water` the most keys a map held; true the first time that passes `cap` (to log
// once).
constexpr bool RaiseHighWater(size_t& high_water, size_t size, size_t cap) {
  const bool first_past_cap = size > cap && high_water <= cap;
  if (size > high_water) {
    high_water = size;
  }
  return first_past_cap;
}

}  // namespace rex::graphics::d3d12::fh1_readback_lifetime
