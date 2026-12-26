#pragma once
// FH1 (#551): which draw the GPU was on when the device was lost.
//
// A Vega APU on Windows loses the device after 1-3 races: one submission of the 3D scene
// (500-1000 draws) never finishes and the driver resets the GPU. The log said which
// submission, not which draw. Now every guest draw (and resolve) gets a sequence number; after
// it the GPU writes that number once it has finished it (VK_AMD_buffer_marker), or passes a
// checkpoint holding it (VK_NV_device_diagnostic_checkpoints, which also says how far the top of
// the pipe got). On a device loss the last numbers the GPU wrote are
// looked up here: the last draw finished, the one that never finished, their shaders and the
// submission's draws.
//
// FH1 (#913): the marker after a draw is written once the draw and everything recorded before
// it has finished, so "unfinished" covers the draw and the work the emulator recorded after the
// draw before it (the draw before's own trailing work, a new render pass, render target
// transfers, texture loads, barriers). With
// gpu_device_lost_setup_breadcrumbs (off by default) the entries also get details, kept apart
// from them (SetDetails): the work as counted while it was recorded, the draw's shader
// modifications and render pass, and, for a draw with such work, whether a second marker went
// before the draw command (offset 8 of the buffer, written once the work has finished): the
// report then says which of the two the GPU hung on. A draw with no work recorded between it and
// the draw before (the draw command itself is not counted) needs no marker: the one after the
// draw before already says that everything before it finished. Without the setting nothing of
// this is recorded: Record is what it was, and the details are never written.
//
// FH1 (#1131): the marker after a draw is written at the bottom of the pipe, so the GPU can have
// many of the draws after the unfinished one in flight with it, and the one that hangs may be any
// of them: the report named a different, innocent-looking draw in every loss of one Vega APU.
// Each entry also keeps the draw's primitive type, how it was drawn (indexed, primitive restart,
// the host vertex shader type, so whether a geometry shader ran) and its render pass (DrawFacts:
// stored by Record in the entry, a few stores, no allocation), and the report lists the
// unfinished draw and the ones recorded after it in its submission (DescribeFollowing). The
// device's own account of the fault (VK_EXT_device_fault), when the driver gives one, is put in
// words by DescribeFault.
//
// Free of the Vulkan headers so that tools/test_device_lost_trail.cpp and
// tests/device_lost_trail_test.cpp can test it.
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace rex::graphics::vulkan::fh1_device_lost_trail {

enum class Kind : uint8_t { kDraw, kResolve };

// FH1 (#1131): how a draw was drawn, besides its shaders. The numbers are the SDK's own enums,
// kept as bytes (command_processor.cpp checks the values these names rely on):
// xenos::PrimitiveType for the primitive types (the guest's, and the host's after primitive
// processing) and Shader::HostVertexShaderType. 0 for a resolve (xenos::PrimitiveType::kNone).
struct DrawFacts {
  uint8_t guest_primitive = 0;
  uint8_t host_primitive = 0;
  uint8_t host_vertex_shader = 0;
  bool indexed = false;            // vkCmdDrawIndexed: the count is of indices
  bool primitive_restart = false;  // the host draw's primitive restart
  uint32_t render_pass_key = 0;    // VulkanRenderTargetCache::RenderPassKey::key
};

// Shader::HostVertexShaderType values the geometry shader choice depends on.
constexpr uint8_t kHostVertexShaderVertex = 0;
constexpr uint8_t kHostVertexShaderDomainStart = 1;
constexpr uint8_t kHostVertexShaderDomainEnd = 7;
constexpr uint8_t kHostVertexShaderPointListAsTriangleStrip = 9;
constexpr uint8_t kHostVertexShaderRectangleListAsTriangleStrip = 10;

// The geometry shader the draw's pipeline has, as VulkanPipelineCache::GetCurrentStateDescription
// chooses it: none when tessellated or expanded in the vertex shader, else one for a host point
// list, rectangle list or quad list. Returns its name, or nullptr for none.
inline const char* GeometryShaderOf(const DrawFacts& f) {
  if (f.host_vertex_shader >= kHostVertexShaderDomainStart &&
      f.host_vertex_shader < kHostVertexShaderDomainEnd) {
    return nullptr;  // tessellated
  }
  if (f.host_vertex_shader == kHostVertexShaderPointListAsTriangleStrip ||
      f.host_vertex_shader == kHostVertexShaderRectangleListAsTriangleStrip) {
    return nullptr;  // expanded in the vertex shader
  }
  switch (f.host_primitive) {
    case 0x01:
      return "point list";
    case 0x08:
      return "rectangle list";
    case 0x0D:
      return "quad list";
    default:
      return nullptr;
  }
}

inline const char* PrimitiveName(uint8_t type) {
  switch (type) {
    case 0x01:
      return "point list";
    case 0x02:
      return "line list";
    case 0x03:
      return "line strip";
    case 0x04:
      return "triangle list";
    case 0x05:
      return "triangle fan";
    case 0x06:
      return "triangle strip";
    case 0x07:
      return "triangle with W flags";
    case 0x08:
      return "rectangle list";
    case 0x0C:
      return "line loop";
    case 0x0D:
      return "quad list";
    case 0x0E:
      return "quad strip";
    case 0x0F:
      return "polygon";
    case 0x10:
      return "line patch";
    case 0x11:
      return "triangle patch";
    case 0x12:
      return "quad patch";
    default:
      return nullptr;
  }
}

// Commands recorded since the previous draw or resolve, in the main command stream. For a draw:
// before the draw command itself; for a resolve: with its own commands. A hoist point counts as
// the hoisted uploads (the shared memory uploads moved before the render pass run there, also
// those recorded for later draws).
struct Work {
  uint16_t render_passes = 0;     // render pass or dynamic rendering begins
  uint16_t render_pass_ends = 0;  // their ends (store and resolve operations)
  uint16_t draws = 0;             // host draws (render target transfers, clears drawn, effects)
  uint16_t dispatches = 0;        // compute (texture loads, resolves, effects)
  uint16_t barriers = 0;
  uint16_t copies = 0;       // buffer and image copies, blits, fills, image clears
  uint16_t clears = 0;       // attachment clears in the render pass
  uint16_t queries = 0;      // query begins, ends and resets
  uint16_t conditional = 0;  // conditional rendering begins
  uint16_t uploads = 0;      // hoist points (the hoisted uploads)
  uint16_t upscales = 0;     // Fh1Dlss passes (DLSS, FSR 3, MetalFX)
  uint16_t test_hangs = 0;   // FORZA_TEST_GPU_HANG_AT_FRAME's wait
  bool Any() const {
    return render_passes || render_pass_ends || draws || dispatches || barriers || copies ||
           clears || queries || conditional || uploads || upscales || test_hangs;
  }
};

// What a draw was drawn with, besides its shaders (0 for a resolve), and the work before it.
struct Details {
  uint64_t vertex_shader_modification = 0;
  uint64_t pixel_shader_modification = 0;
  uint32_t render_pass_key = 0;  // VulkanRenderTargetCache::RenderPassKey::key
  Work work;
  bool setup_marked = false;  // a marker after `work`, before the draw (offset 8)
};

struct Entry {
  uint32_t seq = 0;
  uint32_t index_in_submission = 0;  // 1-based, among the submission's draws and resolves
  uint32_t vertex_count = 0;         // the host draw's count (indices when indexed)
  Kind kind = Kind::kDraw;
  // FH1 (#1131): DrawFacts, packed into what was padding after `kind` and one word at the end.
  uint8_t guest_primitive = 0;
  uint8_t host_primitive = 0;
  uint8_t draw_flags = 0;  // kIndexed, kPrimitiveRestart, host vertex shader type << 4
  uint64_t submission = 0;
  uint64_t frame = 0;
  uint64_t vertex_shader = 0;
  uint64_t pixel_shader = 0;  // 0: none (depth only)
  uint32_t render_pass_key = 0;

  static constexpr uint8_t kIndexed = 1;
  static constexpr uint8_t kPrimitiveRestart = 2;
  DrawFacts facts() const {
    DrawFacts f;
    f.guest_primitive = guest_primitive;
    f.host_primitive = host_primitive;
    f.host_vertex_shader = uint8_t(draw_flags >> 4);
    f.indexed = (draw_flags & kIndexed) != 0;
    f.primitive_restart = (draw_flags & kPrimitiveRestart) != 0;
    f.render_pass_key = render_pass_key;
    return f;
  }
};

struct Range {
  uint64_t submission = 0;
  uint32_t first = 0;
  uint32_t last = 0;
  uint32_t entries = 0;
};

// The last draws and resolves recorded (written by the command processor thread only; read
// once, after a device loss). The reader is not always that thread: when the presenter sees the
// loss first, the report runs on the UI thread while the command processor may still be
// recording, without a lock. Every index is taken modulo the array sizes, so nothing is read
// out of bounds, but an entry being written then can be read half old and half new: a line of
// the report can mix two draws.
class Trail {
 public:
  static constexpr uint32_t kEntries = 1u << 14;  // 4 frames of a busy race
  // FH1 (1560, #1131): the submissions' ranges, indexed by submission. At 100 draws a submission
  // (Windows integrated GPUs) a frame is 36-65 submissions, and after a hang the recorder goes on
  // for up to about two frames before the loss is seen: 512 keep the hung one.
  static constexpr uint32_t kRanges = 512;

  // A new sequence number (never 0) for work about to be recorded. facts: FH1 (#1131), how a
  // draw was drawn (none for a resolve).
  uint32_t Record(Kind kind, uint64_t submission, uint64_t frame, uint32_t vertex_count,
                  uint64_t vertex_shader, uint64_t pixel_shader,
                  const DrawFacts& facts = DrawFacts()) {
    uint32_t seq = ++next_;
    if (!seq) seq = ++next_;  // after 2^32 draws (about 10 hours of racing)
    Range& r = ranges_[submission % kRanges];
    if (r.submission != submission) {
      r.submission = submission;
      r.first = seq;
      r.entries = 0;
    }
    r.last = seq;
    ++r.entries;
    Entry& e = entries_[seq % kEntries];
    e.seq = seq;
    e.kind = kind;
    e.index_in_submission = r.entries;
    e.vertex_count = vertex_count;
    e.submission = submission;
    e.frame = frame;
    e.vertex_shader = vertex_shader;
    e.pixel_shader = pixel_shader;
    e.guest_primitive = facts.guest_primitive;
    e.host_primitive = facts.host_primitive;
    e.draw_flags = uint8_t((facts.indexed ? Entry::kIndexed : 0) |
                           (facts.primitive_restart ? Entry::kPrimitiveRestart : 0) |
                           (facts.host_vertex_shader << 4));
    e.render_pass_key = facts.render_pass_key;
    return seq;
  }

  // FH1 (#913): the number the next Record gives (for the marker written before a draw is
  // recorded).
  uint32_t next() const { return next_ + 1 ? next_ + 1 : 1; }
  // FH1 (#913): the details of entry `seq` (gpu_device_lost_setup_breadcrumbs only). Kept in an
  // array of their own, so that without the setting Record stores what it stored before and
  // these pages are never touched.
  void SetDetails(uint32_t seq, const Details& details) {
    DetailSlot& slot = details_[seq % kEntries];
    slot.seq = seq;
    slot.details = details;
  }
  const Details* FindDetails(uint32_t seq) const {
    const DetailSlot& slot = details_[seq % kEntries];
    return seq && slot.seq == seq && Find(seq) ? &slot.details : nullptr;
  }

  const Entry* Find(uint32_t seq) const {
    const Entry& e = entries_[seq % kEntries];
    return seq && e.seq == seq ? &e : nullptr;
  }
  const Range* FindSubmission(uint64_t submission) const {
    const Range& r = ranges_[submission % kRanges];
    return submission && r.submission == submission ? &r : nullptr;
  }
  uint32_t last_recorded() const { return next_; }

 private:
  std::array<Entry, kEntries> entries_{};
  std::array<Range, kRanges> ranges_{};
  uint32_t next_ = 0;
  struct DetailSlot {
    uint32_t seq = 0;
    Details details;
  };
  std::array<DetailSlot, kEntries> details_{};
};

// printf into a std::string (no fmt here, for the test).
template <typename... Args>
inline std::string Format(const char* format, Args... args) {
  char buffer[256];
  const int n = std::snprintf(buffer, sizeof(buffer), format, args...);
  return n < 0 ? std::string() : std::string(buffer, size_t(n) < sizeof(buffer) ? size_t(n)
                                                                                 : sizeof(buffer) - 1);
}

inline std::string DescribeEntry(const Trail& trail, uint32_t seq) {
  const Entry* e = trail.Find(seq);
  if (!e) {
    return seq ? Format("#%" PRIu32 " (no longer in the trail)", seq) : std::string("none");
  }
  const Range* r = trail.FindSubmission(e->submission);
  const char* what = e->kind == Kind::kDraw ? "draw" : "resolve";
  std::string where =
      r ? Format("%s %" PRIu32 " of %" PRIu32 " in submission %" PRIu64, what,
                 e->index_in_submission, r->entries, e->submission)
        : Format("%s in submission %" PRIu64, what, e->submission);
  if (e->kind == Kind::kResolve) {
    return Format("#%" PRIu32 " (%s, frame %" PRIu64 ")", seq, where.c_str(), e->frame);
  }
  const std::string ps =
      e->pixel_shader ? Format("%016" PRIX64, e->pixel_shader) : std::string("none");
  return Format("#%" PRIu32 " (%s, frame %" PRIu64 ", VS %016" PRIX64 ", PS %s, %" PRIu32
                " vertices)",
                seq, where.c_str(), e->frame, e->vertex_shader, ps.c_str(), e->vertex_count);
}

// The report. started: the last number the GPU reached at the top of the pipe (0: unknown);
// finished: the last one it finished. The work after `finished` is what the GPU was stuck on
// (or the first of the work it never got to).
inline std::string Describe(const Trail& trail, const char* source, uint32_t started,
                            uint32_t finished) {
  std::string out = Format("GPU breadcrumbs (%s): last finished ", source);
  out += DescribeEntry(trail, finished);
  const uint32_t next = finished + 1 ? finished + 1 : 1;
  if (finished == trail.last_recorded()) {
    out += "; every recorded draw finished (the loss came after them, or outside guest draws)";
  } else {
    out += "; unfinished: " + DescribeEntry(trail, next);
  }
  if (started) {
    out += "; last issued " + DescribeEntry(trail, started);
    if (started >= next && trail.Find(next) && trail.Find(started)) {
      out += Format(" (%" PRIu32 " issued but not finished)", started - finished);
    }
  }
  if (const Entry* e = trail.Find(next)) {
    if (const Range* r = trail.FindSubmission(e->submission)) {
      out += Format("; submission %" PRIu64 " holds #%" PRIu32 "-#%" PRIu32, r->submission,
                    r->first, r->last);
    }
  }
  out += Format("; %" PRIu32 " recorded in all", trail.last_recorded());
  return out;
}

// FH1 (#913): a render pass key (VulkanRenderTargetCache::RenderPassKey) in words: the sample
// count, the depth format and each color target's format, as the guest names them.
inline std::string DescribeRenderPass(uint32_t key) {
  static const char* const kSamples[] = {"1x", "2x", "4x", "?x"};
  static const char* const kColor[16] = {"8_8_8_8",
                                         "8_8_8_8_GAMMA",
                                         "2_10_10_10",
                                         "2_10_10_10_FLOAT",
                                         "16_16",
                                         "16_16_16_16",
                                         "16_16_FLOAT",
                                         "16_16_16_16_FLOAT",
                                         "8",
                                         "9",
                                         "2_10_10_10_AS_10_10_10_10",
                                         "11",
                                         "2_10_10_10_FLOAT_AS_16_16_16_16",
                                         "13",
                                         "32_FLOAT",
                                         "32_32_FLOAT"};
  const uint32_t used = (key >> 2) & 0x1F;
  std::string out = Format("render pass 0x%08" PRIX32 " (%s", key, kSamples[key & 3]);
  if (used & 1)
    out += (key >> 7) & 1 ? ", depth D24FS8" : ", depth D24S8";
  for (uint32_t i = 0; i < 4; ++i) {
    if (used & (2u << i)) {
      out += Format(", color %" PRIu32 " %s", i, kColor[(key >> (8 + 4 * i)) & 0xF]);
    }
  }
  if (!used)
    out += ", no attachments";
  return out + ")";
}

inline std::string DescribeWork(const Work& w) {
  if (!w.Any())
    return "nothing";
  std::string out;
  const auto part = [&out](uint32_t n, const char* one, const char* many) {
    if (!n)
      return;
    out += Format("%s%" PRIu32 " %s", out.empty() ? "" : ", ", n, n == 1 ? one : many);
  };
  part(w.render_passes, "render pass", "render passes");
  part(w.render_pass_ends, "render pass end", "render pass ends");
  part(w.draws, "draw", "draws");
  part(w.dispatches, "dispatch", "dispatches");
  part(w.barriers, "barrier", "barriers");
  part(w.copies, "copy", "copies");
  part(w.clears, "attachment clear", "attachment clears");
  part(w.queries, "query command", "query commands");
  part(w.conditional, "conditional rendering begin", "conditional rendering begins");
  part(w.uploads, "hoisted upload point", "hoisted upload points");
  part(w.upscales, "upscaling pass", "upscaling passes");
  part(w.test_hangs, "test hang", "test hangs");
  return out;
}

// The second line of the report: what the unfinished draw was drawn with, the work recorded
// between it and the last finished entry (before its draw command), and whether the GPU finished
// that work. setup_finished: the last number of a draw whose work before it the GPU finished
// (offset 8; 0: none). setup: gpu_device_lost_setup_breadcrumbs was on (the details were
// recorded); without it the line only names the setting. buffer_markers: `finished` and
// `setup_finished` come from VK_AMD_buffer_marker; VK_NV_device_diagnostic_checkpoints say
// where the checkpoints got, not exactly which work finished, so they get no verdict.
//
// Only the deferred command buffer's work is counted. Between two submissions other work runs
// on the same queue (the presenter's, other submissions), so when the last finished entry is in
// another submission (or gone), a verdict that rests on nothing having been recorded in between
// is not given.
inline std::string DescribeDetails(const Trail& trail, uint32_t finished, uint32_t setup_finished,
                                   bool setup, bool buffer_markers) {
  if (finished == trail.last_recorded())
    return std::string();
  const uint32_t next = finished + 1 ? finished + 1 : 1;
  const Entry* e = trail.Find(next);
  if (!e)
    return std::string();
  const char* const what = e->kind == Kind::kDraw ? "draw" : "resolve";
  const std::string since =
      finished ? Format("#%" PRIu32, finished) : std::string("the start of the trail");
  std::string out = Format("GPU breadcrumbs, unfinished #%" PRIu32 " (%s): ", next, what);
  if (!setup) {
    // (Appended, not formatted: Format's buffer is 256 characters.)
    return out + "whether the GPU hung in it or in the work recorded since " + since +
           " (a render pass, render target transfers, texture loads, barriers) is logged with "
           "gpu_device_lost_setup_breadcrumbs";
  }
  const Details* const d = trail.FindDetails(next);
  if (!d)
    return std::string();
  const Entry* const last = trail.Find(finished);
  const bool across = !last || last->submission != e->submission;
  if (e->kind == Kind::kDraw) {
    out += Format("VS modification %016" PRIX64 ", PS modification %016" PRIX64 ", ",
                  d->vertex_shader_modification, d->pixel_shader_modification);
    out += DescribeRenderPass(d->render_pass_key);
    out += "; recorded since " + since + ", before the draw command: " + DescribeWork(d->work);
  } else {
    out += "recorded since " + since + ", with it: " + DescribeWork(d->work);
  }
  if (across) {
    out += last ? Format("; #%" PRIu32 " is in submission %" PRIu64 ", #%" PRIu32
                         " in submission %" PRIu64,
                         finished, last->submission, next, e->submission)
                : std::string("; the last finished entry is no longer in the trail");
  }
  if (e->kind == Kind::kDraw) {
    if (!buffer_markers) {
      out += "; in that work or in the draw (no verdict with VK_NV_device_diagnostic_checkpoints)";
    } else if (d->setup_marked && setup_finished == next) {
      // The marker before the draw command says that everything before it on the queue finished.
      out += "; the GPU finished that work: it hung in the draw itself";
    } else if (d->setup_marked && !across) {
      out +=
          "; the GPU did not finish that work: it hung in it (or in the draw, if the draw ran "
          "alongside it)";
    } else if (d->setup_marked) {
      out +=
          "; the GPU did not finish that work or the other work on the queue between the two "
          "submissions (the presenter's), which is not counted";
    } else if (!d->work.Any() && !across) {
      out += "; nothing else was recorded since " + since + ": it hung in the draw itself";
    } else {
      out +=
          "; in the draw or in the other work on the queue between the two submissions (the "
          "presenter's), which is not counted";
    }
    if (last && last->kind == Kind::kDraw) {
      if (const Details* l = trail.FindDetails(finished);
          l && l->render_pass_key != d->render_pass_key) {
        out += "; last finished in " + DescribeRenderPass(l->render_pass_key);
      }
    }
  }
  return out;
}

// FH1 (#1131): the unfinished entry and the ones recorded after it in its submission, at most
// `after` of them, one line each, after a line that says how many there are. The marker after a
// draw is written at the bottom of the pipe once everything before it has finished, so the GPU
// may have had all of these in flight when it hung. Empty when every recorded entry finished or
// the unfinished one is no longer in the trail.
//
// submitted: the newest submission handed to the queue (0: unknown, taken as all of them). The
// trail also holds the submission still being recorded or waiting for the submission thread;
// when the unfinished entry is in such a submission, none of its draws was on the GPU, so one
// line says so and no draw is listed as in flight.
constexpr uint32_t kFollowing = 16;

inline uint32_t NextSeq(uint32_t seq) {
  return seq + 1 ? seq + 1 : 1;
}

inline std::string DescribeFollowingEntry(const Trail& trail, const Entry& e, uint32_t position,
                                          uint32_t* last_render_pass) {
  std::string out = position
                        ? Format("GPU breadcrumbs, #%" PRIu32 " (+%" PRIu32 "): ", e.seq, position)
                        : Format("GPU breadcrumbs, #%" PRIu32 " (unfinished): ", e.seq);
  const Range* r = trail.FindSubmission(e.submission);
  const char* const what = e.kind == Kind::kDraw ? "draw" : "resolve";
  out += r ? Format("%s %" PRIu32 " of %" PRIu32, what, e.index_in_submission, r->entries)
           : Format("%s %" PRIu32, what, e.index_in_submission);
  if (e.kind != Kind::kDraw)
    return out;
  out += Format(", VS %016" PRIX64 ", PS ", e.vertex_shader);
  out += e.pixel_shader ? Format("%016" PRIX64, e.pixel_shader) : std::string("none");
  const DrawFacts f = e.facts();
  out += Format(", %" PRIu32 " %s", e.vertex_count, f.indexed ? "indices" : "vertices");
  if (!f.guest_primitive)
    return out;  // recorded without its facts
  const auto primitive = [](uint8_t type) {
    const char* name = PrimitiveName(type);
    return name ? std::string(name) : Format("primitive type 0x%02X", type);
  };
  out += ", " + primitive(f.guest_primitive);
  if (f.host_primitive != f.guest_primitive)
    out += " drawn as " + primitive(f.host_primitive);
  if (f.primitive_restart)
    out += " with primitive restart";
  if (f.host_vertex_shader >= kHostVertexShaderDomainStart &&
      f.host_vertex_shader < kHostVertexShaderDomainEnd) {
    out += ", tessellated";
  } else if (f.host_vertex_shader == kHostVertexShaderPointListAsTriangleStrip ||
             f.host_vertex_shader == kHostVertexShaderRectangleListAsTriangleStrip) {
    out += ", expanded in the vertex shader";
  }
  const char* const gs = GeometryShaderOf(f);
  out += gs ? Format(", geometry shader (%s)", gs) : std::string(", no geometry shader");
  // The render pass in words where it changes; the key alone where it is the one before's.
  if (last_render_pass && *last_render_pass == f.render_pass_key) {
    out += Format(", render pass 0x%08" PRIX32, f.render_pass_key);
  } else {
    out += ", " + DescribeRenderPass(f.render_pass_key);
  }
  if (last_render_pass)
    *last_render_pass = f.render_pass_key;
  return out;
}

inline std::vector<std::string> DescribeFollowing(const Trail& trail, uint32_t finished,
                                                  uint64_t submitted, uint32_t after = kFollowing) {
  std::vector<std::string> out;
  if (finished == trail.last_recorded())
    return out;
  const Entry* const first = trail.Find(NextSeq(finished));
  if (!first)
    return out;
  if (submitted && first->submission > submitted) {
    std::string line =
        Format("GPU breadcrumbs, the unfinished #%" PRIu32 " is in submission %" PRIu64
               ", which had not been submitted yet (the newest submitted is %" PRIu64 "): ",
               first->seq, first->submission, submitted);
    // (Appended, not formatted: Format's buffer is 256 characters.)
    line +=
        "every draw on the GPU had finished, so the hang was in other work on the queue (after "
        "the last draw of a submission, or the presenter's) or the loss did not come from a "
        "draw";
    out.push_back(std::move(line));
    return out;
  }
  std::vector<const Entry*> listed{first};
  uint32_t more = 0;
  // Bounded by the trail: a number it no longer (or not yet) holds ends the walk.
  for (uint32_t seq = NextSeq(first->seq); seq != first->seq; seq = NextSeq(seq)) {
    const Entry* const e = trail.Find(seq);
    if (!e || e->submission != first->submission)
      break;
    if (listed.size() <= after) {
      listed.push_back(e);
    } else {
      ++more;
    }
  }
  const uint32_t shown = uint32_t(listed.size() - 1);
  std::string head =
      Format("GPU breadcrumbs, in flight with the unfinished #%" PRIu32 ": ", first->seq);
  if (!shown) {
    head += Format("it is the last entry recorded in submission %" PRIu64
                   ", so the GPU had nothing after it of this submission",
                   first->submission);
  } else {
    head += Format("it and the %" PRIu32 " recorded after it in submission %" PRIu64, shown,
                   first->submission);
    head += more ? Format(" (%" PRIu32 " more after those)", more)
                 : std::string(" (the end of the submission)");
    head += "; the GPU runs several at once, so the one that hung may be any of them";
  }
  out.push_back(std::move(head));
  uint32_t last_render_pass = 0;
  for (uint32_t i = 0; i < listed.size(); ++i) {
    out.push_back(DescribeFollowingEntry(trail, *listed[i], i, i ? &last_render_pass : nullptr));
    if (!i)
      last_render_pass = listed[i]->render_pass_key;
  }
  return out;
}

// FH1 (#1131): whether to call vkGetDeviceFaultInfoEXT, which may only be called on a lost device
// (VUID-vkGetDeviceFaultInfoEXT-device-07336). driver_lost: a driver call returned
// VK_ERROR_DEVICE_LOST (a fence wait, a submission, the presenter's acquire or present);
// test_loss: FORZA_TEST_GPU_LOSS_AT_FRAME made the loss up; test_query:
// FORZA_TEST_DEVICE_FAULT_QUERY=1 asks anyway after that made-up loss. Returns nullptr to ask, or
// the reason it does not ask.
inline const char* DeviceFaultQuerySkipReason(bool driver_lost, bool test_loss, bool test_query) {
  if (driver_lost)
    return nullptr;
  if (test_loss)
    return test_query ? nullptr
                      : "the loss was made by FORZA_TEST_GPU_LOSS_AT_FRAME and the device is not "
                        "lost";
  return "no driver call returned VK_ERROR_DEVICE_LOST (the work failed in another way), and the "
         "query needs a lost device";
}

// FH1 (#1131): what vkGetDeviceFaultInfoEXT returned (VK_EXT_device_fault), without the Vulkan
// headers. The address types are VkDeviceFaultAddressTypeEXT's values.
struct FaultAddress {
  uint32_t type = 0;
  uint64_t address = 0;
  uint64_t precision = 0;
};
struct FaultVendor {
  std::string description;
  uint64_t code = 0;
  uint64_t data = 0;
};
struct Fault {
  int32_t result = 0;  // VkResult of the query that filled the arrays (or of the count query)
  std::string description;
  std::vector<FaultAddress> addresses;
  std::vector<FaultVendor> vendors;
};

// The driver's text, printable and at most 255 characters.
inline std::string CleanDriverText(const char* text, size_t size) {
  std::string out;
  for (size_t i = 0; i < size && text[i] && out.size() < 255; ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    out += c < 32 || c == 127 ? '?' : char(c);
  }
  return out;
}

inline const char* FaultAddressTypeName(uint32_t type) {
  switch (type) {
    case 0:
      return "no address";
    case 1:
      return "invalid read";
    case 2:
      return "invalid write";
    case 3:
      return "invalid execution";
    case 4:
      return "instruction pointer (unknown)";
    case 5:
      return "instruction pointer (invalid)";
    case 6:
      return "instruction pointer (fault)";
    default:
      return nullptr;
  }
}

inline std::vector<std::string> DescribeFault(const Fault& f) {
  std::vector<std::string> out;
  const char* const head = "GPU fault info (VK_EXT_device_fault): ";
  if (f.result < 0) {
    out.push_back(Format("%sthe query failed (VkResult %" PRId32 "); the driver said nothing more",
                         head, f.result));
    return out;
  }
  if (f.description.empty() && f.addresses.empty() && f.vendors.empty()) {
    out.push_back(std::string(head) +
                  "the driver reported nothing (no description, no addresses, no vendor "
                  "information)");
    return out;
  }
  std::string line = head;
  line += f.description.empty() ? std::string("no description") : "\"" + f.description + "\"";
  line += Format("; %zu address%s, %zu vendor record%s", f.addresses.size(),
                 f.addresses.size() == 1 ? "" : "es", f.vendors.size(),
                 f.vendors.size() == 1 ? "" : "s");
  if (f.result == 5)  // VK_INCOMPLETE
    line += " (the driver had more than it returned)";
  out.push_back(std::move(line));
  for (size_t i = 0; i < f.addresses.size(); ++i) {
    const FaultAddress& a = f.addresses[i];
    const char* const type = FaultAddressTypeName(a.type);
    std::string l = Format("GPU fault info, address %zu of %zu: ", i + 1, f.addresses.size());
    l += type ? std::string(type) : Format("type %" PRIu32, a.type);
    l += Format(", 0x%016" PRIX64, a.address);
    if (a.precision > 1 && !(a.precision & (a.precision - 1))) {
      const uint64_t low = a.address & ~(a.precision - 1);
      l += Format(" (precision %" PRIu64 ": 0x%016" PRIX64 "-0x%016" PRIX64 ")", a.precision, low,
                  low + (a.precision - 1));
    } else {
      l += Format(" (precision %" PRIu64 ")", a.precision);
    }
    out.push_back(std::move(l));
  }
  for (size_t i = 0; i < f.vendors.size(); ++i) {
    const FaultVendor& v = f.vendors[i];
    std::string l = Format("GPU fault info, vendor record %zu of %zu: ", i + 1, f.vendors.size());
    l += v.description.empty() ? std::string("no description") : "\"" + v.description + "\"";
    l += Format(", code 0x%" PRIX64 ", data 0x%" PRIX64, v.code, v.data);
    out.push_back(std::move(l));
  }
  return out;
}

}  // namespace rex::graphics::vulkan::fh1_device_lost_trail
