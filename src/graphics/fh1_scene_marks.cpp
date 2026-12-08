// FH1 (0691): the R1 scene marks on the decoder and the scene surface's run-ahead measure
// (fh1_scene_marks.h; the contract: rex/graphics/fh1_scene_pass.h; the Vulkan side:
// vulkan/fh1_scene_surface.cpp).
#include <rex/graphics/command_processor.h>

#include <algorithm>
#include <array>
#include <cstring>

#include <rex/graphics/fh1_host_packet.h>
#include <rex/graphics/fh1_scene_pass.h>
#include <rex/logging.h>

#include "fh1_command_cursor.h"
#include "fh1_scene_marks.h"

namespace rex::graphics {

namespace fh = fh1_host;
namespace sp = fh1_scene_pass;
using fh1_scene_marks::RunAhead;

namespace {

uint32_t RingDistance(uint32_t from, uint32_t to, uint32_t size) {
  return size ? (to + size - from) % size : 0;
}

}  // namespace

void CommandProcessor::Fh1SceneRunAheadEnable() {
  if (!fh1_scene_marks::run_ahead.load(std::memory_order_relaxed)) {
    // Kept to the end of the process (one command processor), as the cursor is.
    fh1_scene_marks::run_ahead.store(new RunAhead, std::memory_order_release);
  }
}

void CommandProcessor::Fh1ScenePacket(const uint32_t* words, uint32_t count) {
  // The measure starts with the first mark (the game sends them from its first world scene on).
  Fh1SceneRunAheadEnable();
  std::array<uint32_t, 16> mark{};
  std::memcpy(mark.data(), words, sizeof(uint32_t) * std::min<uint32_t>(count, 16));
  RecordCall([this, mark, count]() {
    fh1_scene_marks::recorder_marks = true;
    Fh1ScenePassMark(mark.data(), count);
  });
}

void CommandProcessor::Fh1ScenePassMark(const uint32_t* words, uint32_t count) {
  (void)words;
  (void)count;
}

void CommandProcessor::Fh1SceneLedgerSegment(uint32_t label) { (void)label; }

bool CommandProcessor::Fh1SceneCountSwapsAhead(uint32_t ring_dwords, uint32_t& swaps_out) {
  (void)ring_dwords;
  swaps_out = 0;
  return false;
}

void CommandProcessor::Fh1SceneRecorderSwap() {
  RunAhead* ra = fh1_scene_marks::run_ahead.load(std::memory_order_acquire);
  if (ra && ra->rec_started) {
    ++ra->rec_swaps;
  }
}

void CommandProcessor::Fh1SceneRunAheadRequest(uint32_t fault_kind, uint32_t reason,
                                               uint64_t frame) {
  RunAhead* ra = fh1_scene_marks::run_ahead.load(std::memory_order_acquire);
  if (!ra || !ra->rec_started) {
    return;
  }
  if (ra->pending.load(std::memory_order_acquire)) {
    ++ra->rec_busy;
    return;
  }
  const uint64_t dec = ra->dec_swaps.load(std::memory_order_acquire);
  const uint32_t ring_dwords = primary_buffer_size_ / sizeof(uint32_t);
  const uint32_t write_index = write_ptr_index_.load(std::memory_order_acquire);
  if (!dec || !ring_dwords || write_index == 0xBAADF00D) {
    ++ra->rec_busy;
    return;
  }
  // The write pointer as a ring position, from the last swap the decoder read (the guest never
  // writes a ring's length past the decoder). A diagnostic, with two known limits: the distance
  // is taken modulo the ring's size from that swap's index, so it would undercount if the guest
  // were a whole ring ahead of that swap; and rec_swaps counts only while a surface exists (from
  // the first mark), so a surface made late (a static cause that clears, a live render-scale
  // change) would skew the measures after it.
  const uint64_t last_position =
      ra->positions[dec % RunAhead::kHistory].load(std::memory_order_relaxed);
  const uint32_t last_index = ra->indices[dec % RunAhead::kHistory].load(std::memory_order_relaxed);
  ra->req_rec = ra->rec_swaps;
  ra->req_dec = dec;
  ra->req_write = last_position + RingDistance(last_index, write_index % ring_dwords, ring_dwords);
  ra->req_frame = frame;
  ra->req_kind = fault_kind;
  ra->req_reason = reason;
  ra->pending.store(true, std::memory_order_release);
}

void CommandProcessor::Fh1SceneDecoderSwap() {
  RunAhead& ra = *fh1_scene_marks::run_ahead.load(std::memory_order_acquire);
  const auto& cursor = fh1_command_cursor::cursor;
  const memory::RingBuffer* ring = cursor.ring;
  if (!ring) {
    return;  // not from the ring (a replayed log)
  }
  const uint32_t ring_dwords = uint32_t(ring->capacity() / sizeof(uint32_t));
  const uint32_t index = uint32_t(ring->read_offset() / sizeof(uint32_t));
  const uint64_t position = cursor.ring_done + RingDistance(cursor.ring_start, index, ring_dwords);
  if (!ra.dec_started) {
    // The recorder counts from this same swap (its call runs before the swap's own).
    ra.dec_started = true;
    RunAhead* p = &ra;
    RecordCall([p]() {
      p->rec_started = true;
      p->rec_swaps = 0;
    });
  }
  const uint64_t swap = ra.dec_swaps.load(std::memory_order_relaxed) + 1;
  ra.positions[swap % RunAhead::kHistory].store(position, std::memory_order_relaxed);
  ra.indices[swap % RunAhead::kHistory].store(index, std::memory_order_relaxed);
  ra.dec_swaps.store(swap, std::memory_order_release);
  if (!ra.pending.load(std::memory_order_acquire)) {
    return;
  }
  // A fault's measure: the swaps decoded since it that the guest had written by then, and the
  // ones still in the ring after the decoder up to the write position of then.
  uint64_t history[RunAhead::kHistory];
  for (uint32_t i = 0; i < RunAhead::kHistory; ++i) {
    history[i] = ra.positions[i].load(std::memory_order_relaxed);
  }
  uint32_t decoded = 0, walked = 0;
  bool known = sp::CountSwapsUpTo(history, ra.req_dec + 1, swap, ra.req_write, decoded);
  if (known && position < ra.req_write) {
    known = Fh1SceneCountSwapsAhead(uint32_t(std::min<uint64_t>(ra.req_write - position,
                                                                ring_dwords)),
                                    walked);
  }
  const uint64_t ahead_decoded = ra.req_dec - ra.req_rec;
  if (!known) {
    ++ra.unknown;
  } else {
    const uint64_t run_ahead = ahead_decoded + decoded + walked;
    ++ra.measured;
    ++ra.histogram[std::min<uint64_t>(run_ahead, 9)];
    ra.max_run_ahead = std::max(ra.max_run_ahead, uint32_t(std::min<uint64_t>(run_ahead, 0xFFFF)));
    if (ra.logged < 64) {
      ++ra.logged;
      REXGPU_INFO(
          "Scene surface run-ahead: {} ({}) in frame {}: the guest had written {} swaps the "
          "recorder had not ended ({} decoded and not recorded, {} in the ring then); {} measured, "
          "largest {}",
          ra.req_kind == uint32_t(sp::FaultKind::kF2) ? "F2" : "F3",
          sp::ReasonName(sp::Reason(ra.req_reason)), ra.req_frame + 1, run_ahead, ahead_decoded,
          decoded + walked, ra.measured, ra.max_run_ahead);
    }
  }
  ra.pending.store(false, std::memory_order_release);
}

}  // namespace rex::graphics
