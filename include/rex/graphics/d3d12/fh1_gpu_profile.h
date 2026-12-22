#pragma once
// FH1 (#1085): GPU time per kind of work and per pass on Direct3D 12 (fh1_gpu_profile seconds),
// the Direct3D 12 part. The zones, their names, the sums, the log lines and the CSV are every
// renderer's (rex/graphics/fh1_gpu_profile.h); Vulkan's part is
// rex/graphics/vulkan/fh1_gpu_profile.h.
//
// One timestamp query heap of kSlots * kQueriesPerSlot queries and one readback buffer of the same
// size, made only when the switch is set and the direct queue has a timestamp frequency. Each
// submission takes the slot (submission % kSlots): its queries are slot * kQueriesPerSlot + i.
// The command list records EndQuery(TIMESTAMP) into the deferred command list, so each query
// runs where its mark was recorded, in order, when the list is replayed at the submission's end:
// one at the start of the submission, one before the first command of each new zone (and when
// the pass ledger's tag changes), one at its end. The end also records ResolveQueryData of the
// slot's queries into the slot's part of the readback buffer. The results are read only once the
// submission's fence has passed (CheckSubmissionFence): no wait for the GPU.
//
// A submission whose slot was not read yet (more submissions in flight than slots) is not
// measured (counted, "not measured" in the log). A submission that reaches kQueriesPerSlot - 1
// marks takes no more: its intervals up to the last mark are kept, the rest of it is not measured
// and no end timestamp is written, so no interval spans several zones or passes (counted, "full"
// in the log), as on Vulkan.

#include <cstdint>
#include <string>
#include <vector>

#include <rex/graphics/fh1_gpu_profile.h>
#include <rex/ui/d3d12/d3d12_api.h>

namespace rex::graphics::d3d12 {

class DeferredCommandList;

class Fh1GpuProfile : public Fh1GpuProfileCore {
 public:
  Fh1GpuProfile() = default;
  // The query heap and the buffer go with Shutdown.
  ~Fh1GpuProfile() = default;

  // False (and inactive, with a warning once) when the direct queue has no timestamp frequency
  // or the query heap or buffer cannot be made.
  bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, D3D12_HEAP_FLAGS heap_flags,
                  double period_s, const std::string& path);
  void Shutdown();
  bool active() const { return heap_ != nullptr; }

  // When a submission opens (its deferred command list empty): takes its slot and records its
  // first timestamp.
  void BeginSubmission(DeferredCommandList& commands, uint64_t submission, uint64_t frame);
  // After the submission's last command, before the deferred command list is replayed: its last
  // timestamp and the resolve of its queries.
  void EndSubmission(DeferredCommandList& commands);
  // A timestamp starting `zone` (DeferredCommandList calls this).
  void Mark(DeferredCommandList& commands, uint16_t zone);
  // Reads the timestamps of the submissions up to `completed` (their fence has passed); logs
  // every period.
  void Completed(uint64_t completed);

  // The same numbers as Vulkan's (rex/graphics/vulkan/fh1_gpu_profile.h), so that both renderers
  // drop marks at the same count; kSlots is twice Vulkan's, as a Direct3D 12 frame may be split
  // into more submissions (readbacks, the integrated GPUs' draw limit) with three frames queued.
  static constexpr uint32_t kSlots = 32;
  static constexpr uint32_t kQueriesPerSlot = 8192;

 private:
  struct Slot {
    uint64_t submission = 0;
    uint64_t frame = 0;
    uint32_t count = 0;
    bool pending = false;
    bool full = false;
    std::vector<uint16_t> zones;
    std::vector<uint32_t> tags;
  };

  ID3D12QueryHeap* heap_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  double ms_per_tick_ = 0.0;
  Slot slots_[kSlots];
  Slot* current_ = nullptr;  // the open submission's slot, null when not measured
  uint32_t current_base_ = 0;  // its first query
};

}  // namespace rex::graphics::d3d12
