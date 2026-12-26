// FH1 (0691): the state of the R1 scene marks (rex/graphics/fh1_host_packet.h kOpScenePassBegin,
// kOpScenePassEnd) outside the GPU backend: whether the recorder has handled one (for the pass
// ledger's cross-check), and the run-ahead measure (rex/graphics/fh1_scene_pass.h CountSwapsUpTo).
// One command processor per process, as fh1_command_cursor.h: process globals, so that no member
// of the command processor moves. Both are null or false, and never looked at on the draw path,
// until a scene mark arrives or the scene surface's test switch is set.
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/graphics/fh1_scene_pass.h>

namespace rex::graphics::fh1_scene_marks {

// When the recorder handles an F2 or F3, how many swaps the guest has written into the ring beyond
// the frames the recorder has ended. The decoder and the recorder count swaps from the same one
// (the decoder's first swap after this was made, which tells the recorder in stream order).
struct RunAhead {
  static constexpr uint32_t kHistory = fh1_scene_pass::kSwapHistory;
  // Decoder: its swaps, and the ring position (dwords since the start) and ring index (dwords) of
  // each, read by the recorder at a fault (the last one's) and by the decoder.
  bool dec_started = false;
  std::atomic<uint64_t> dec_swaps{0};
  std::atomic<uint64_t> positions[kHistory] = {};
  std::atomic<uint32_t> indices[kHistory] = {};
  // Recorder: its swaps from the same one.
  bool rec_started = false;
  uint64_t rec_swaps = 0;
  uint64_t rec_busy = 0;  // faults not measured: one was still pending
  // The request, written by the recorder before `pending` (release), read by the decoder after it.
  std::atomic<bool> pending{false};
  uint64_t req_rec = 0, req_dec = 0, req_write = 0, req_frame = 0;
  uint32_t req_kind = 0, req_reason = 0;
  // Results (decoder).
  uint64_t measured = 0, unknown = 0;
  uint64_t histogram[10] = {};  // run-ahead 0 .. 8, 9 = 9 or more
  uint32_t max_run_ahead = 0;
  uint32_t logged = 0;
};

inline std::atomic<RunAhead*> run_ahead{nullptr};
// The recorder has handled a scene mark (recorder thread only).
inline bool recorder_marks = false;

}  // namespace rex::graphics::fh1_scene_marks
