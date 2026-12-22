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

// ReIGlue 1450 (FH1 #1093), d3d12_readback_release=late: the submission whose completion the
// destruction of a buffer released while `current_submission` is open waits for. The open
// submission is at or past the buffer's last copy, so that copy is done by then.
constexpr uint64_t LateDestroySubmission(uint64_t current_submission, uint64_t delay) {
  return current_submission + delay;
}

// ReIGlue 1450: whether a running count (1, 2, 3, ...) is one to log: 1 and each power of two,
// so a test switch at work shows in the log a few times a run, not once a buffer.
constexpr bool IsLogStep(uint64_t count) {
  return count && !(count & (count - 1));
}

// ReIGlue 1450, d3d12_readback_address_log: what happened to a readback buffer's address range,
// kept in a small ring so a device-lost report can say what was at or next to the fault address
// and how long ago.
enum class AddressEventKind : uint8_t {
  kCreated,          // a new buffer
  kReused,           // a kept buffer handed out again (keep)
  kReleased,         // destroyed at once (normal)
  kReleaseDeferred,  // destroyed once submission `until` is done (normal)
  kKept,             // put in the kept list (keep)
  kLateQueued,       // destroyed once submission `until` is done (late)
  kLateDestroyed,    // destroyed now (late)
};

constexpr const char* AddressEventName(AddressEventKind kind) {
  switch (kind) {
    case AddressEventKind::kCreated:
      return "created";
    case AddressEventKind::kReused:
      return "reused from the kept list";
    case AddressEventKind::kReleased:
      return "destroyed";
    case AddressEventKind::kReleaseDeferred:
      return "released";
    case AddressEventKind::kKept:
      return "kept";
    case AddressEventKind::kLateQueued:
      return "released (late)";
    case AddressEventKind::kLateDestroyed:
      return "destroyed late";
  }
  return "?";
}

struct AddressEvent {
  uint64_t address = 0;
  uint64_t submission = 0;  // the open submission when it happened
  uint64_t until = 0;       // kReleaseDeferred, kLateQueued: destroyed once this one is done
  uint32_t size = 0;
  AddressEventKind kind = AddressEventKind::kCreated;
};

// The last `N` events, the oldest overwritten.
template <size_t N>
class AddressRing {
 public:
  void Push(const AddressEvent& event) {
    events_[pushed_ % N] = event;
    ++pushed_;
  }
  uint64_t pushed() const { return pushed_; }
  size_t size() const { return pushed_ < N ? size_t(pushed_) : N; }
  // 0 is the newest.
  const AddressEvent& Newest(size_t i) const { return events_[(pushed_ - 1 - i) % N]; }
  // The oldest one still kept (the ring must not be empty).
  const AddressEvent& Oldest() const { return Newest(size() - 1); }

 private:
  AddressEvent events_[N] = {};
  uint64_t pushed_ = 0;
};

// Whether an event's `until` applies: the submission a deferred free waits for (kReleaseDeferred,
// kLateQueued), 0 for every other kind.
constexpr bool HasUntil(AddressEventKind kind) {
  return kind == AddressEventKind::kReleaseDeferred || kind == AddressEventKind::kLateQueued;
}

// The newest completed submission a live device reported: `completed` when it is below the open
// submission `current` (a live fence never reaches it), else `last_live` (after a removal the
// fence reads UINT64_MAX).
constexpr uint64_t LiveCompletedSubmission(uint64_t completed, uint64_t current,
                                           uint64_t last_live) {
  return completed < current ? completed : last_live;
}

// How far `address` is from the range [start, start + size): 0 inside it.
constexpr uint64_t RangeDistance(uint64_t start, uint64_t size, uint64_t address) {
  if (address < start) {
    return start - address;
  }
  if (address - start < size) {
    return 0;
  }
  return address - (start + size) + 1;
}

}  // namespace rex::graphics::d3d12::fh1_readback_lifetime
