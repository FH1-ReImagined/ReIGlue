// FH1 (#1085): GPU time per kind of work and per pass, the Direct3D 12 part
// (rex/graphics/d3d12/fh1_gpu_profile.h).
#include <rex/graphics/d3d12/fh1_gpu_profile.h>

#include <rex/graphics/d3d12/deferred_command_list.h>
#include <rex/logging.h>
#include <rex/ui/d3d12/d3d12_util.h>

namespace rex::graphics::d3d12 {

bool Fh1GpuProfile::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue,
                               D3D12_HEAP_FLAGS heap_flags, double period_s,
                               const std::string& path) {
  UINT64 frequency = 0;
  if (!queue || FAILED(queue->GetTimestampFrequency(&frequency)) || !frequency) {
    fh1_gpu_profile::WarnUnavailable("Direct3D 12",
                                     "the direct queue has no timestamp frequency");
    return false;
  }
  ms_per_tick_ = 1000.0 / double(frequency);
  constexpr uint32_t kQueries = kSlots * kQueriesPerSlot;
  D3D12_QUERY_HEAP_DESC heap_desc = {};
  heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  heap_desc.Count = kQueries;
  if (FAILED(device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&heap_)))) {
    heap_ = nullptr;
    fh1_gpu_profile::WarnUnavailable("Direct3D 12", "its timestamp query heap could not be made");
    return false;
  }
  D3D12_RESOURCE_DESC buffer_desc;
  ui::d3d12::util::FillBufferResourceDesc(buffer_desc, UINT64(kQueries) * sizeof(uint64_t),
                                          D3D12_RESOURCE_FLAG_NONE);
  // A readback buffer stays in COPY_DEST, the state ResolveQueryData writes in.
  if (FAILED(device->CreateCommittedResource(&ui::d3d12::util::kHeapPropertiesReadback, heap_flags,
                                             &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                             nullptr, IID_PPV_ARGS(&readback_)))) {
    readback_ = nullptr;
    Shutdown();
    fh1_gpu_profile::WarnUnavailable("Direct3D 12", "its timestamp readback buffer could not be made");
    return false;
  }
  ui::d3d12::util::SetObjectName(heap_, "FH1 GPU profile timestamps");
  ui::d3d12::util::SetObjectName(readback_, "FH1 GPU profile timestamp readback");
  for (Slot& slot : slots_) {
    slot.zones.resize(kQueriesPerSlot);
    slot.tags.resize(kQueriesPerSlot);
  }
  StartReports(period_s, path);
  REXGPU_INFO(
      "FH1 GPU profile (Direct3D 12): on, {:.3f} ns a tick, {} submissions of at most {} "
      "timestamps, a report every {:.0f} s{}",
      1.0e9 / double(frequency), kSlots, kQueriesPerSlot, report_period_s(),
      csv_open() ? " (also to " + path + ")" : std::string());
  return true;
}

void Fh1GpuProfile::Shutdown() {
  // After the command processor awaited the GPU (ShutdownContext).
  ui::d3d12::util::ReleaseAndNull(readback_);
  ui::d3d12::util::ReleaseAndNull(heap_);
  StopReports();
  current_ = nullptr;
  for (Slot& slot : slots_) {
    slot.pending = false;
  }
}

void Fh1GpuProfile::BeginSubmission(DeferredCommandList& commands, uint64_t submission,
                                    uint64_t frame) {
  current_ = nullptr;
  if (!heap_) return;
  const uint32_t index = uint32_t(submission % kSlots);
  Slot& slot = slots_[index];
  if (slot.pending) {
    // Its results were not read yet (more submissions in flight than slots): not measured.
    ++skipped_;
    return;
  }
  slot.submission = submission;
  slot.frame = frame;
  slot.count = 0;
  slot.full = false;
  current_ = &slot;
  current_base_ = index * kQueriesPerSlot;
  // The first timestamp, in the zone (and with the tag) the previous submission ended in.
  Mark(commands, commands.fh1_gpu_zone());
}

void Fh1GpuProfile::EndSubmission(DeferredCommandList& commands) {
  if (!current_) return;
  Slot& slot = *current_;
  const uint32_t base = current_base_;
  // From here on a mark writes no query; and none is pending (the zone change the next command
  // would have marked), so nothing comes between the last timestamp and the resolve.
  current_ = nullptr;
  commands.Fh1GpuZoneMarked(kOther);
  // The last timestamp (the query kept for it) ends the last zone; its own zone is not used. A
  // full submission has none: the rest of it is not measured.
  if (!slot.full) {
    slot.zones[slot.count] = kOther;
    slot.tags[slot.count] = 0;
    commands.D3DEndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, base + slot.count);
    ++slot.count;
  }
  commands.D3DResolveQueryData(heap_, D3D12_QUERY_TYPE_TIMESTAMP, base, slot.count, readback_,
                               UINT64(base) * sizeof(uint64_t));
  slot.pending = slot.count >= 2;
}

void Fh1GpuProfile::Mark(DeferredCommandList& commands, uint16_t zone) {
  commands.Fh1GpuZoneMarked(zone);
  Slot* slot = current_;
  if (!slot || slot->full) return;
  // The last query of the slot is kept for the submission's end.
  if (slot->count >= kQueriesPerSlot - 1) {
    slot->full = true;
    ++overflowed_;
    return;
  }
  slot->zones[slot->count] = zone;
  slot->tags[slot->count] = tag();
  commands.D3DEndQuery(heap_, D3D12_QUERY_TYPE_TIMESTAMP, current_base_ + slot->count);
  ++slot->count;
}

void Fh1GpuProfile::Completed(uint64_t completed) {
  if (!heap_) return;
  BeginReading();
  while (true) {
    // In submission order, so that frames are counted once.
    Slot* next = nullptr;
    for (Slot& s : slots_) {
      if (s.pending && s.submission <= completed && (!next || s.submission < next->submission))
        next = &s;
    }
    if (!next) break;
    Slot& slot = *next;
    slot.pending = false;
    const size_t base = size_t(&slot - slots_) * kQueriesPerSlot;
    const D3D12_RANGE read_range = {base * sizeof(uint64_t),
                                    (base + slot.count) * sizeof(uint64_t)};
    void* mapping = nullptr;
    if (FAILED(readback_->Map(0, &read_range, &mapping)) || !mapping) {
      ++skipped_;
      continue;
    }
    const uint64_t* ticks = reinterpret_cast<const uint64_t*>(mapping) + base;
    AddSubmission(slot.frame, ticks, slot.zones.data(), slot.tags.data(), slot.count,
                  ~uint64_t(0), ms_per_tick_);
    const D3D12_RANGE written_range = {};
    readback_->Unmap(0, &written_range);
  }
  EndReading();
}

}  // namespace rex::graphics::d3d12
