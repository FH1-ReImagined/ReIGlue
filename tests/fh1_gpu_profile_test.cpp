// FH1 (1440, #1085): the GPU profile's shared part (rex/graphics/fh1_gpu_profile.h,
// src/graphics/fh1_gpu_profile.cpp), fed synthetic timestamps without a GPU: a frame over two
// submissions counted once, the zone and pass sums, a pass ledger tag change in the same zone, the
// tick mask and the 1 s limit, a pass not named yet, the report period, the slot's rule for a full
// submission, the command lists' zone tracker (a forced mark kept through an empty zone scope),
// and the CSV's exact bytes.
//
// The expected CSV text is derived by hand from main's Vulkan writer before 1440
// (Fh1GpuProfile::Report in src/graphics/vulkan/fh1_gpu_profile.cpp at b1abe6c): its header string,
// the zone rows sorted by ms a frame, then the pass rows by kind (the fixed kinds in their order,
// then "draws"), each "%u,%.1f,%" PRIu64 ",%.3f,%s,%.4f,%.2f\n" with the window, the seconds since
// the start, the frames, the busy ms a frame, the name, the ms a frame and the intervals a frame.
#include <rex/graphics/fh1_gpu_profile.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x)) {                                                               \
      std::fprintf(stderr, "gpu profile: FAIL line %d: %s\n", __LINE__, #x);  \
      std::exit(1);                                                           \
    }                                                                         \
  } while (false)

namespace {

using rex::graphics::Fh1GpuProfileCore;
using rex::graphics::Fh1GpuProfileSlot;
using rex::graphics::Fh1GpuZoneTracker;
using Clock = std::chrono::steady_clock;

const Clock::time_point kStart = Clock::time_point{} + std::chrono::seconds(100);
constexpr double kMsPerTick = 1.0e-3;  // a tick is a microsecond
constexpr uint64_t kAllBits = ~uint64_t(0);

// A tag of the pass ledger's form: (segment serial + 1) << 5 | class slot.
constexpr uint32_t Tag(uint32_t segment, uint32_t slot) { return segment << 5 | slot; }

// The core as a renderer uses it, with the clock given.
class TestProfile : public Fh1GpuProfileCore {
 public:
  using Fh1GpuProfileCore::AddSubmission;
  using Fh1GpuProfileCore::BeginReading;
  using Fh1GpuProfileCore::EndReading;
  using Fh1GpuProfileCore::NotMeasured;
  using Fh1GpuProfileCore::not_measured;
  using Fh1GpuProfileCore::not_measured_frames;
  using Fh1GpuProfileCore::overflowed_;
  using Fh1GpuProfileCore::StartReports;
  using Fh1GpuProfileCore::StopReports;

  // Segments up to `ended` have a name ("L<segment>|cls|<slot>"); later ones are not known yet.
  void NameSegmentsUpTo(const uint32_t* ended) {
    SetTagNames(
        [ended](uint32_t tag) -> uint64_t {
          const uint32_t segment = tag >> 5;
          if (!segment || segment > *ended)
            return ~uint64_t(0);
          return uint64_t(segment) << 8 | (tag & 31);
        },
        [](uint64_t key) {
          return "L" + std::to_string(key >> 8) + "|cls|" + std::to_string(key & 0xFF);
        });
  }
  void Submission(uint64_t frame, const std::vector<uint64_t>& ticks,
                  const std::vector<uint16_t>& zones, const std::vector<uint32_t>& tags,
                  uint64_t mask = kAllBits) {
    CHECK(ticks.size() == zones.size() && ticks.size() == tags.size());
    AddSubmission(frame, ticks.data(), zones.data(), tags.data(), uint32_t(ticks.size()), mask,
                  kMsPerTick);
  }
};

std::string CsvPath(const char* name) {
  // Two runs at once on one machine get their own files.
  static const uint32_t run = std::random_device{}();
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("fh1_gpu_profile_test_") + name + "_" + std::to_string(run) + ".csv");
  std::filesystem::remove(path);
  return path.string();
}

// In text mode, as StartReports writes it (fopen "a": "\r\n" line ends on Windows).
std::string ReadText(const std::string& path) {
  std::ifstream file(path);
  std::stringstream text;
  text << file.rdbuf();
  return text.str();
}

std::vector<std::string> Lines(const std::string& text) {
  std::vector<std::string> lines;
  std::stringstream stream(text);
  std::string line;
  while (std::getline(stream, line))
    lines.push_back(line);
  return lines;
}

const char kHeader[] = "window,t_s,frames,busy_ms,zone,ms_per_frame,intervals_per_frame\n";

// One frame (7) over two submissions: counted once; the zone rows by ms, the pass rows by kind;
// the bytes main's Vulkan writer prints for it.
void ExactCsv() {
  const std::string path = CsvPath("exact");
  {
    TestProfile p;
    const uint32_t ended = 2;
    p.NameSegmentsUpTo(&ended);
    const char* colors[1] = {"8_8_8_8"};
    const uint16_t draw = p.DrawZone(0x1234, 960, 540, 1, "D24S8", colors, 1, 0);
    CHECK(draw == Fh1GpuProfileCore::kFirstDrawZone);
    p.StartReports(1.0, path, kStart);
    p.BeginReading();
    // Upload 2 ms and draws 4 ms in segment 1; then draws 1 ms in segment 1 and the swap 3 ms in
    // segment 2.
    p.Submission(7, {1000, 3000, 7000}, {Fh1GpuProfileCore::kUpload, draw, 0},
                 {Tag(1, 0), Tag(1, 0), 0});
    p.Submission(7, {10000, 11000, 14000}, {draw, Fh1GpuProfileCore::kSwap, 0},
                 {Tag(1, 0), Tag(2, 0), 0});
    p.EndReading(kStart + std::chrono::milliseconds(1500));
    p.StopReports();
  }
  const std::string expected = std::string(kHeader) +
                               "0,1.5,1,10.000,960x540 2x D24S8 8_8_8_8,5.0000,2.00\n"
                               "0,1.5,1,10.000,swap,3.0000,1.00\n"
                               "0,1.5,1,10.000,upload,2.0000,1.00\n"
                               "0,1.5,1,10.000,pass|L1|cls|0|upload,2.0000,1.00\n"
                               "0,1.5,1,10.000,pass|L2|cls|0|swap,3.0000,1.00\n"
                               "0,1.5,1,10.000,pass|L1|cls|0|draws,5.0000,2.00\n";
  const std::string written = ReadText(path);
  if (written != expected) {
    std::fprintf(stderr, "written:\n%s\nexpected:\n%s\n", written.c_str(), expected.c_str());
  }
  CHECK(written == expected);
  std::filesystem::remove(path);
}

// No report before the period has passed; frames counted by their number across submissions and
// readings; the tick mask; an interval over a second left out; a tag change in the same zone
// splits the pass rows; a segment not ended yet is named at the next reading or is unlabelled.
void SumsFramesTagsAndMask() {
  const std::string path = CsvPath("sums");
  {
    TestProfile p;
    uint32_t ended = 1;
    p.NameSegmentsUpTo(&ended);
    const char* colors[1] = {"8_8_8_8"};
    const uint16_t draw = p.DrawZone(0x99, 1280, 720, 0, nullptr, colors, 1, 0);
    p.StartReports(1.0, path, kStart);

    p.BeginReading();
    // Frame 3: draws 1 ms in segment 1, then 2 ms of the same zone in segment 2 (the pass ledger
    // marked a new segment on an unchanged surface: two intervals of one zone, two passes).
    p.Submission(3, {0, 1000, 3000}, {draw, draw, 0}, {Tag(1, 0), Tag(2, 0), 0});
    // The period (1 s) has not passed: no report. (Every row below is window 0 at 2.0 s with both
    // readings' sums: a report here would have made window 0 at 0.4 s.)
    p.EndReading(kStart + std::chrono::milliseconds(400));

    ended = 2;  // segment 2 ended: its interval is named at this reading
    p.BeginReading();
    // Frame 3 again (a second submission): not a new frame. A 32-bit counter that wraps: 512
    // ticks. Then a pair over a second apart: left out.
    p.Submission(3, {0xFFFFFF00ull, 0x100ull}, {Fh1GpuProfileCore::kTransfer, 0}, {Tag(2, 0), 0},
                 0xFFFFFFFFull);
    p.Submission(4, {0, 2000000000ull, 2000001000ull},
                 {Fh1GpuProfileCore::kResolve, Fh1GpuProfileCore::kResolveClear, 0},
                 {Tag(2, 1), Tag(3, 1), 0});
    p.NotMeasured(4);
    p.NotMeasured(4);
    CHECK(p.not_measured() == 2 && p.not_measured_frames() == 1);
    p.EndReading(kStart + std::chrono::milliseconds(2000));
    p.StopReports();
  }
  const std::vector<std::string> lines = Lines(ReadText(path));
  CHECK(!lines.empty() && lines[0] + "\n" == kHeader);
  // Frames 3 and 4: 2 frames. Busy: 1 + 2 + 0.512 + 1 = 4.512 ms in all, 2.256 a frame.
  const std::set<std::string> rows(lines.begin() + 1, lines.end());
  const std::set<std::string> expected = {
      "0,2.0,2,2.256,1280x720 1x 8_8_8_8,1.5000,1.00",
      "0,2.0,2,2.256,rt transfer,0.2560,0.50",
      "0,2.0,2,2.256,resolve clear,0.5000,0.50",
      "0,2.0,2,2.256,pass|L1|cls|0|draws,0.5000,0.50",
      "0,2.0,2,2.256,pass|L2|cls|0|draws,1.0000,0.50",
      "0,2.0,2,2.256,pass|L2|cls|0|rt transfer,0.2560,0.50",
      // Segment 3 had not ended at the report: unlabelled (label 0xFF000000), its class kept.
      "0,2.0,2,2.256,pass|L4278190080|cls|1|resolve clear,0.5000,0.50",
  };
  if (rows != expected) {
    for (const std::string& row : rows)
      std::fprintf(stderr, "written: %s\n", row.c_str());
  }
  CHECK(rows == expected);
  // The zone rows first, by ms a frame; the resolve copy over a second is not there.
  CHECK(lines.size() == 1 + expected.size());
  CHECK(lines[1] == "0,2.0,2,2.256,1280x720 1x 8_8_8_8,1.5000,1.00");
  CHECK(lines[2] == "0,2.0,2,2.256,resolve clear,0.5000,0.50");
  CHECK(lines[3] == "0,2.0,2,2.256,rt transfer,0.2560,0.50");
  std::filesystem::remove(path);
}

// Submissions not measured and their frames, exact when a failed read of an older frame comes
// between two skips of the newest one; reset at each report.
void NotMeasuredFrames() {
  const std::string path = CsvPath("skips");
  TestProfile p;
  p.StartReports(1.0, path, kStart);
  p.NotMeasured(10);  // a slot not read yet
  p.NotMeasured(8);   // a failed read of an older frame
  p.NotMeasured(10);
  CHECK(p.not_measured() == 3 && p.not_measured_frames() == 2);
  // A window with nothing measured reports (a log line only) and starts again from 0.
  p.BeginReading();
  p.EndReading(kStart + std::chrono::milliseconds(1500));
  CHECK(p.not_measured() == 0 && p.not_measured_frames() == 0);
  p.StopReports();
  CHECK(ReadText(path) == kHeader);  // no rows without a measured frame
  std::filesystem::remove(path);
}

// Frame 1 was counted at 1 s. Its tail is alone at the next deadline, followed by failed
// readings. Each deadline must account for its own losses and close open tags, while keeping
// the measured time until the next measured frame supplies a denominator.
void LateSubmissions() {
  const std::string path = CsvPath("late");
  TestProfile p;
  uint32_t ended = 1;
  p.NameSegmentsUpTo(&ended);
  p.StartReports(1.0, path, kStart);
  p.BeginReading();
  p.Submission(1, {0, 2000}, {Fh1GpuProfileCore::kResolve, 0}, {Tag(1, 0), 0});
  p.EndReading(kStart + std::chrono::seconds(1));
  p.BeginReading();
  p.Submission(1, {0, 3000, 4000}, {Fh1GpuProfileCore::kReadback, Fh1GpuProfileCore::kUpload, 0},
               {Tag(1, 0), Tag(2, 3), 0});
  p.EndReading(kStart + std::chrono::seconds(2));
  ended = 2;  // Too late for the upload: unlabelled at 2 s, with its class kept.
  for (int second = 3; second <= 5; ++second) {
    p.BeginReading();
    p.NotMeasured(second);
    p.NotMeasured(second);
    ++p.overflowed_;
    p.EndReading(kStart + std::chrono::seconds(second));
    CHECK(!p.not_measured() && !p.not_measured_frames() && !p.overflowed_);
  }
  p.BeginReading();
  p.Submission(6, {0, 2000}, {Fh1GpuProfileCore::kResolve, 0}, {Tag(2, 0), 0});
  p.EndReading(kStart + std::chrono::milliseconds(5100));
  p.StopReports();
  const std::string expected = std::string(kHeader) +
                               "0,1.0,1,2.000,resolve copy,2.0000,1.00\n"
                               "0,1.0,1,2.000,pass|L1|cls|0|resolve copy,2.0000,1.00\n"
                               "1,5.1,1,6.000,readback,3.0000,1.00\n"
                               "1,5.1,1,6.000,resolve copy,2.0000,1.00\n"
                               "1,5.1,1,6.000,upload,1.0000,1.00\n"
                               "1,5.1,1,6.000,pass|L4278190080|cls|3|upload,1.0000,1.00\n"
                               "1,5.1,1,6.000,pass|L2|cls|0|resolve copy,2.0000,1.00\n"
                               "1,5.1,1,6.000,pass|L1|cls|0|readback,3.0000,1.00\n";
  CHECK(ReadText(path) == expected);
  std::filesystem::remove(path);
}

// Even a first frame of zero is distinguishable from no frame. Its late submissions span
// another period and more distinct keys than the pass ledger ring. Retain known labels and
// account for excess ones in the matching unlabelled class.
void LatePassLimit() {
  const std::string path = CsvPath("limit");
  TestProfile p;
  const uint32_t ended = 8194;
  p.NameSegmentsUpTo(&ended);
  p.StartReports(1.0, path, kStart);
  for (int second = 1; second <= 2; ++second) {
    p.BeginReading();
    p.Submission(0, {0, 1000}, {Fh1GpuProfileCore::kUpload, 0}, {Tag(1, 3), 0});
    p.EndReading(kStart + std::chrono::seconds(second));
  }
  p.BeginReading();
  for (uint32_t tag = 2; tag <= ended; ++tag) {
    p.Submission(0, {0, 1}, {Fh1GpuProfileCore::kUpload, 0}, {Tag(tag, 3), 0});
  }
  p.Submission(0, {0, 1000}, {Fh1GpuProfileCore::kUpload, 0}, {Tag(1, 3), 0});
  p.EndReading(kStart + std::chrono::seconds(3));
  p.BeginReading();
  p.Submission(1, {0, 1000}, {Fh1GpuProfileCore::kSwap, 0}, {Tag(1, 3), 0});
  p.EndReading(kStart + std::chrono::milliseconds(3100));
  p.StopReports();
  const std::string csv = ReadText(path);
  CHECK(csv.find("0,1.0,1,1.000,upload,1.0000,1.00\n") != std::string::npos);
  CHECK(csv.find("1,3.1,1,11.193,pass|L1|cls|3|upload,2.0000,2.00\n") != std::string::npos);
  CHECK(csv.find("pass|L4278190080|cls|3|upload,0.0020,2.00\n") != std::string::npos);
  std::filesystem::remove(path);
}

// Both backends start at 1 and reuse their profile object. Its previous partial report and
// pass ledger must not follow it into the next context. Keep window numbers distinct on append.
void RestartReports() {
  const std::string path = CsvPath("restart");
  TestProfile p;
  const uint32_t ended = 1;
  p.NameSegmentsUpTo(&ended);
  p.StartReports(1.0, path, kStart);
  p.BeginReading();
  p.Submission(1, {0, 1000}, {Fh1GpuProfileCore::kUpload, 0}, {Tag(1, 0), 0});
  p.EndReading(kStart + std::chrono::seconds(1));
  p.BeginReading();
  p.Submission(1, {0, 3000}, {Fh1GpuProfileCore::kReadback, 0}, {Tag(2, 0), 0});
  p.EndReading(kStart + std::chrono::seconds(2));
  p.StopReports();
  p.StartReports(1.0, path, kStart);
  p.BeginReading();
  p.Submission(1, {0, 2000}, {Fh1GpuProfileCore::kSwap, 0}, {Tag(1, 0), 0});
  p.EndReading(kStart + std::chrono::seconds(1));
  p.StopReports();
  const std::string expected = std::string(kHeader) +
                               "0,1.0,1,1.000,upload,1.0000,1.00\n"
                               "0,1.0,1,1.000,pass|L1|cls|0|upload,1.0000,1.00\n" +
                               kHeader + "1,1.0,1,2.000,swap,2.0000,1.00\n";
  CHECK(ReadText(path) == expected);
  std::filesystem::remove(path);
}

// The slot: the last query kept for the end; full counted once, no end timestamp then.
void SlotRule() {
  Fh1GpuProfileSlot slot;
  slot.Resize(4);
  slot.Start(10, 3);
  uint32_t query = 99;
  bool became_full = true;
  CHECK(slot.Mark(5, 32, query, became_full) && query == 0 && !became_full);
  CHECK(slot.Mark(6, 32, query, became_full) && query == 1);
  CHECK(slot.Mark(7, 64, query, became_full) && query == 2);
  // Query 3 is the end's: the next mark makes the slot full, once.
  CHECK(!slot.Mark(8, 64, query, became_full) && became_full && slot.full);
  CHECK(!slot.Mark(9, 64, query, became_full) && !became_full);
  CHECK(!slot.End(query));
  CHECK(slot.count == 3 && slot.zones[2] == 7 && slot.tags[2] == 64);
  // A new submission in the slot starts empty; its end takes the kept query.
  slot.Start(11, 4);
  CHECK(!slot.full && slot.count == 0 && slot.submission == 11 && slot.frame == 4);
  CHECK(slot.Mark(5, 32, query, became_full) && slot.Mark(6, 32, query, became_full) &&
        slot.Mark(7, 32, query, became_full));
  CHECK(slot.End(query) && query == 3 && slot.count == 4 && !slot.full);
}

// The command lists' zone tracker: a zone back to the marked one needs no timestamp; a forced
// mark (the pass ledger's tag changed) survives a zone scope that opens and closes without a
// command, and a zone set equal to the last marked one.
void ZoneTracker() {
  Fh1GpuZoneTracker zones;
  bool pending = true;
  zones.Marked(40, pending);
  CHECK(!pending && zones.zone() == 0);
  CHECK(zones.Set(40, true, pending) == 0 && !pending);  // the marked zone: nothing to write
  CHECK(zones.Set(Fh1GpuProfileCore::kTransfer, true, pending) == 40 && pending);
  CHECK(zones.Set(40, true, pending) == Fh1GpuProfileCore::kTransfer && !pending);
  // Without a profile nothing is ever pending.
  CHECK(zones.Set(41, false, pending) == 40 && !pending);
  zones.Set(40, true, pending);
  // The tag changed; a transfer scope opens and closes with no command (ROV, or RTV with
  // unchanged bindings), then the draw's zone, which is the marked one: still pending.
  zones.Force(true, pending);
  CHECK(pending);
  const uint16_t previous = zones.Set(Fh1GpuProfileCore::kTransfer, true, pending);
  CHECK(pending);
  zones.Set(previous, true, pending);
  CHECK(pending);
  zones.Set(40, true, pending);
  CHECK(pending && zones.zone() == 40);
  zones.Marked(40, pending);  // the profile wrote it
  CHECK(!pending);
  zones.Set(40, true, pending);
  CHECK(!pending);
  zones.Force(false, pending);
  CHECK(!pending);
}

// Named zones stop below kNoZone, which the tracker's forced mark relies on.
void ZoneIdsStopBelowNoZone() {
  TestProfile p;
  uint16_t last = 0;
  for (uint32_t i = 0; i < 0x10000; ++i) {
    const uint16_t zone = p.DrawZone(i, 1, 1, 0, nullptr, nullptr, 0, 0);
    CHECK(zone != Fh1GpuProfileCore::kNoZone);
    last = std::max(last, zone);
  }
  CHECK(last < Fh1GpuProfileCore::kNoZone);
  CHECK(p.AddZone(0x7D00000000000000ull, "~tex") != Fh1GpuProfileCore::kNoZone);
  // Direct3D 12's render pass zones.
  TestProfile d3d12;
  const char* colors[1] = {"8_8_8_8"};
  last = 0;
  for (uint32_t i = 0; i < 0x10000; ++i) {
    const uint16_t zone = d3d12.SurfaceDrawZone(i, 1280, 0, "D24S8", colors, 1, 0);
    CHECK(zone != Fh1GpuProfileCore::kNoZone);
    last = std::max(last, zone);
  }
  CHECK(last < Fh1GpuProfileCore::kNoZone);
  CHECK(d3d12.SurfaceDrawZone(0x123456, 1280, 0, nullptr, colors, 1, 0x77) !=
        Fh1GpuProfileCore::kNoZone);
}

}  // namespace

int main() {
  ExactCsv();
  SumsFramesTagsAndMask();
  NotMeasuredFrames();
  LateSubmissions();
  LatePassLimit();
  RestartReports();
  SlotRule();
  ZoneTracker();
  ZoneIdsStopBelowNoZone();
  std::printf("fh1_gpu_profile_test: ok\n");
  return 0;
}
