// FH1 (0681): the picture-test aids' parts without the GPU (src/graphics/fh1_test_aids.h): the
// values the two environment variables take, the held copy's draw and the resolve after it with
// the count of dropped resolves not to the scene's address (FORZA_TEST_PHOTO_LIVE), the dump's
// trigger, address match and swap steps, and the file names and .json of FORZA_TEST_DUMP_RESOLVE.
#include "../src/graphics/fh1_test_aids.h"

#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>

namespace ta = rex::graphics::fh1_test_aids;

#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x)) {                                                               \
      std::fprintf(stderr, "test aids: FAIL line %d: %s\n", __LINE__, #x);    \
      std::exit(1);                                                           \
    }                                                                         \
  } while (false)

namespace {

void Values() {
  CHECK(ta::ParseOn("1"));
  CHECK(!ta::ParseOn(nullptr));
  CHECK(!ta::ParseOn(""));
  CHECK(!ta::ParseOn("0"));
  CHECK(!ta::ParseOn("10"));
  CHECK(!ta::ParseOn("true"));

  uint32_t a = 7;
  CHECK(ta::ParseGuestAddress("1DAC5000", &a) && a == 0x1DAC5000u);
  CHECK(ta::ParseGuestAddress("1dac5000", &a) && a == 0x1DAC5000u);
  CHECK(ta::ParseGuestAddress("0x1C4E1000", &a) && a == 0x1C4E1000u);
  CHECK(ta::ParseGuestAddress("0XFFFFFFFF", &a) && a == 0xFFFFFFFFu);
  CHECK(ta::ParseGuestAddress("F", &a) && a == 0xFu);
  a = 7;
  CHECK(!ta::ParseGuestAddress(nullptr, &a));
  CHECK(!ta::ParseGuestAddress("", &a));
  CHECK(!ta::ParseGuestAddress("0x", &a));
  CHECK(!ta::ParseGuestAddress("0", &a));          // 0 is no address
  CHECK(!ta::ParseGuestAddress("123456789", &a));  // 9 digits
  CHECK(!ta::ParseGuestAddress("1DAC500G", &a));
  CHECK(!ta::ParseGuestAddress(" 1DAC5000", &a));
  CHECK(a == 7u);  // a refused value leaves it as it was
  CHECK(ta::ParseGuestAddress("1", &a) && a == 1u);
}

void PhotoLive() {
  constexpr uint32_t kScene = ta::kSceneResolveBase;
  ta::PhotoLive live;
  // Other draws and resolves pass.
  CHECK(!live.Draw(0x87428E646F344519ull));  // the copy into the held picture stays
  CHECK(!live.Draw(0));
  CHECK(!live.Resolve(kScene).drop);
  // The held copy's draw and the next resolve are dropped, one resolve only; the first dropped
  // resolve asks for its log line.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  ta::PhotoLive::ResolveVerdict v = live.Resolve(kScene);
  CHECK(v.drop && v.first && !v.first_elsewhere);
  CHECK(!live.Resolve(kScene).drop);
  CHECK(live.draws_dropped() == 1 && live.resolves_dropped() == 1 && live.unpaired() == 0);
  CHECK(live.dropped_elsewhere() == 0);
  // The resolve after it is dropped even with another draw in between; not the first any more.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(!live.Draw(1));
  v = live.Resolve(kScene);
  CHECK(v.drop && !v.first && !v.first_elsewhere);
  // A held-copy draw without a resolve before the swap: counted, not carried over.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  live.Swap();
  CHECK(live.unpaired() == 1);
  CHECK(!live.Resolve(kScene).drop);
  live.Swap();
  CHECK(live.unpaired() == 1);
  CHECK(live.draws_dropped() == 3 && live.resolves_dropped() == 2);
  // Two held-copy draws, then one resolve: one resolve dropped, the next passes, nothing unpaired.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(live.Resolve(kScene).drop);
  CHECK(!live.Resolve(kScene).drop);
  live.Swap();
  CHECK(live.draws_dropped() == 5 && live.resolves_dropped() == 3 && live.unpaired() == 1);
  // A dropped resolve to another destination is still dropped (the rule), but counted, and the
  // first such one asks for a warning; later ones only count.
  CHECK(live.dropped_elsewhere() == 0);
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  v = live.Resolve(0x1DAC5000u);
  CHECK(v.drop && !v.first && v.first_elsewhere);
  CHECK(live.dropped_elsewhere() == 1);
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  v = live.Resolve(0x1E759000u);
  CHECK(v.drop && !v.first && !v.first_elsewhere);
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(live.Resolve(kScene).drop);
  // A resolve without a pending draw is not counted anywhere, whatever its destination.
  CHECK(!live.Resolve(0x1DAC5000u).drop);
  CHECK(live.dropped_elsewhere() == 2 && live.resolves_dropped() == 6);
  // The first drop of all can also be the first elsewhere.
  ta::PhotoLive fresh;
  CHECK(fresh.Draw(ta::kHeldPhotoCopyPixelShader));
  v = fresh.Resolve(0u);
  CHECK(v.drop && v.first && v.first_elsewhere && fresh.dropped_elsewhere() == 1);
}

void Dump() {
  using Action = ta::ResolveDump::SwapAction;
  ta::ResolveDump d(0x1DAC5000u);
  // Not armed: nothing wanted, nothing written.
  CHECK(!d.armed() && !d.Wants(0x1DAC5000u));
  CHECK(d.Swap(false) == Action::kNone);
  // The trigger seen at a swap arms the next frame.
  CHECK(d.Swap(true) == Action::kNone);
  CHECK(d.armed());
  CHECK(d.Wants(0x1DAC5000u));
  CHECK(!d.Wants(0x1C4E1000u));
  d.CopyIfHostVisible(true, [] {});
  d.CopyIfHostVisible(true, [] {});  // the frame's second resolve to the address: each gets its own file
  CHECK(d.Swap(false) == Action::kWrite);
  CHECK(!d.armed() && !d.Wants(0x1DAC5000u));
  CHECK(d.Swap(false) == Action::kNone);
  // Armed, but no resolve to the address in that frame.
  CHECK(d.Swap(true) == Action::kNone);
  CHECK(d.Swap(false) == Action::kWriteNothingResolved);
  // A trigger at the swap that ends an armed frame arms the next one too.
  CHECK(d.Swap(true) == Action::kNone);
  d.Matched();
  d.CopyIfHostVisible(true, [] {});
  CHECK(d.Swap(true) == Action::kWrite);
  CHECK(d.armed());
  CHECK(d.Swap(false) == Action::kWriteNothingResolved);
  // A resolve to the address that could not be copied (scaled, no buffer, the wait failed):
  // "none copied", not "no resolve".
  CHECK(d.Swap(true) == Action::kNone);
  d.Matched();
  CHECK(d.Swap(false) == Action::kWriteNothingCopied);
  // Not carried into the next armed frame.
  CHECK(d.Swap(true) == Action::kNone);
  CHECK(d.Swap(false) == Action::kWriteNothingResolved);
}

void Place() {
  uint32_t skip = 9, off = 9, len = 9;
  // A whole-surface resolve at the address (the one-pass scene's, 1280x736 words).
  CHECK(ta::DumpPlace(0x1DAC5000u, 0x1DAC5000u, 3768320, &skip, &off, &len));
  CHECK(skip == 0 && off == 0 && len == 3768320);
  // A tile's band further in (a tiled scene's depth resolve).
  CHECK(ta::DumpPlace(0x1DAC5000u, 0x1DAC5000u + 2621440u, 1146880, &skip, &off, &len));
  CHECK(skip == 0 && off == 2621440u && len == 1146880);
  // A write that starts before the address: only its part from the address on.
  CHECK(ta::DumpPlace(0x1DAC5000u, 0x1DAC4000u, 0x3000, &skip, &off, &len));
  CHECK(skip == 0x1000 && off == 0 && len == 0x2000);
  // Wholly before it: nothing (a resolve with a dest base of the address writes at or after it).
  skip = off = len = 9;
  CHECK(!ta::DumpPlace(0x1DAC5000u, 0x1DAC4000u, 0x1000, &skip, &off, &len));
  CHECK(skip == 9 && off == 9 && len == 9);
  // No 32-bit overflow at the top of the address space.
  CHECK(ta::DumpPlace(0xFFFFF000u, 0xFFFFF000u, 0x1000, &skip, &off, &len));
  CHECK(off == 0 && len == 0x1000);
}

void Files() {
  CHECK(ta::DumpStem(0x1DAC5000u, 4252, 1) == "forza_resolve_1DAC5000_f4252_1");
  ta::DumpInfo i;
  i.frame = 4252;
  i.index = 1;
  i.window_offset = 0x7F000000u;
  i.address = 0x1DAC5000u;
  i.written_address = 0x1DAC5000u;
  i.written_length = 3686400;
  i.copy_control = 0x00000004u;  // depth (FH1's scene depth resolve to WorldDepth)
  i.dest_info = 0x00004302u;
  i.dest_pitch = 0x02D00500u;
  i.source_info = 0x00010000u;  // RB_DEPTH_INFO: D24FS8
  i.resolves = 2;
  const std::string j = ta::DumpJson(i);
  CHECK(j.find("\"frame\": 4252, \"index\": 1,") != std::string::npos);
  CHECK(j.find("\"window_offset\": \"7F000000\"") != std::string::npos);
  CHECK(j.find("\"address\": \"1DAC5000\"") != std::string::npos);
  CHECK(j.find("\"written_length\": 3686400,") != std::string::npos);
  CHECK(j.find("\"source\": \"depth\"") != std::string::npos);
  CHECK(j.find("\"pitch\": 1280,") != std::string::npos);
  CHECK(j.find("\"height\": 720,") != std::string::npos);
  CHECK(j.find("\"format\": 6,") != std::string::npos);  // k_8_8_8_8
  CHECK(j.find("\"endian\": 2,") != std::string::npos);
  CHECK(j.find("\"resolves_in_frame\": 2}") != std::string::npos);
  CHECK(j.find("\"source_info\": \"00010000\", \"source_format\": 1, \"tiled\": true,") !=
        std::string::npos);
  // Source selects 5-7 are depth too; only bit 16 of RB_DEPTH_INFO is its format.
  i.copy_control = 0x00000007u;
  i.source_info = 0xFFFE0000u;
  CHECK(ta::DumpJson(i).find("\"source\": \"depth\"") != std::string::npos);
  CHECK(ta::DumpJson(i).find("\"source_format\": 0,") != std::string::npos);
  i.copy_control = 0x00100300u;  // colour 0 with its clears (FH1's post chain to WorldDepth)
  i.dest_info = 0x003E0382u;
  i.source_info = 0x00060000u;  // RB_COLOR_INFO: k_2_10_10_10_AS_10_10_10_10
  CHECK(ta::DumpJson(i).find("\"source\": \"color\"") != std::string::npos);
  CHECK(ta::DumpJson(i).find("\"format\": 7,") != std::string::npos);
  CHECK(ta::DumpJson(i).find("\"source_format\": 6,") != std::string::npos);
  // High bits around the fields: each field is cut to its own bits.
  i.copy_control = 0xFFFFFFFBu;  // source select 3: colour
  i.dest_info = 0xFFFFE07Cu;     // format bits 7-12 = 0, endian bits 0-2 = 4, the rest set
  i.dest_pitch = 0xC000C000u;    // pitch and height 0, bits 14-15 and 30-31 set
  i.source_info = 0xFFF0FFFFu;   // colour format bits 16-19 = 0, the rest set
  const std::string h = ta::DumpJson(i);
  CHECK(h.find("\"source\": \"color\"") != std::string::npos);
  CHECK(h.find("\"pitch\": 0, \"height\": 0, \"format\": 0, \"endian\": 4,") != std::string::npos);
  CHECK(h.find("\"source_format\": 0,") != std::string::npos);
  i.dest_info = 0x00001F83u;  // format 63, endian 3
  i.dest_pitch = 0x3FFF3FFFu;
  i.source_info = 0x000F0000u;
  const std::string m = ta::DumpJson(i);
  CHECK(m.find("\"pitch\": 16383, \"height\": 16383, \"format\": 63, \"endian\": 3,") !=
        std::string::npos);
  CHECK(m.find("\"source_format\": 15,") != std::string::npos);
  CHECK(m.size() < 896);  // fits the buffer with every field at its widest
}

void FailedReadback() {
  ta::ResolveDump dump(0x2000);
  dump.Swap(true);
  dump.Matched();
  bool read = false;
  dump.CopyIfHostVisible(false, [&] { read = true; });
  CHECK(!read);
  CHECK(dump.Swap(false) == ta::ResolveDump::SwapAction::kWriteNothingCopied);
}

void Publication() {
  namespace fs = std::filesystem;
  auto root = fs::temp_directory_path() / "fh1_test_aids_publication";
  for (unsigned n = 0; !fs::create_directory(root); ++n) {
    root = fs::temp_directory_path() / ("fh1_test_aids_publication_" + std::to_string(n));
  }
  const auto stem = ta::DumpStem(0x2000, 3, 0);
  const auto first = ta::PublishFrame(root, stem, [&](const fs::path& stage) {
    return ta::WriteDumpFile(stage / "dump.bin", "A", 1) &&
           ta::WriteDumpFile(stage / "dump.json", "1", 1);
  });
  CHECK(!first.empty());
  const auto failed = ta::PublishFrame(root, stem, [&](const fs::path& stage) {
    CHECK(ta::WriteDumpFile(stage / "dump.bin", "B", 1));
    return ta::WriteDumpFile(stage / "missing" / "dump.json", "2", 1);
  });
  CHECK(failed.empty());
  CHECK(std::distance(fs::directory_iterator(root), fs::directory_iterator{}) == 1);
  const auto next = ta::PublishFrame(root, stem, [&](const fs::path& stage) {
    return ta::WriteDumpFile(stage / "dump.bin", "B", 1) &&
           ta::WriteDumpFile(stage / "dump.json", "2", 1);
  });
  CHECK(!next.empty() && next != first);
  CHECK(std::ifstream(first / "dump.bin").get() == 'A');
  CHECK(std::ifstream(first / "dump.json").get() == '1');
  CHECK(std::ifstream(next / "dump.bin").get() == 'B');
  CHECK(std::ifstream(next / "dump.json").get() == '2');
  fs::remove_all(root);
}

}  // namespace

int main() {
  Values();
  PhotoLive();
  Dump();
  FailedReadback();
  Publication();
  Place();
  Files();
  std::printf("test aids: all passed\n");
  return 0;
}
