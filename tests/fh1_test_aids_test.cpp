// FH1 (0681): the picture-test aids' parts without the GPU (src/graphics/fh1_test_aids.h): the
// values the two environment variables take, the held copy's draw and the resolve after it
// (FORZA_TEST_PHOTO_LIVE), the dump's trigger, address match and swap steps, and the file names
// and .json of FORZA_TEST_DUMP_RESOLVE.
#include "../src/graphics/fh1_test_aids.h"

#include <cstdio>
#include <cstdlib>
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
  ta::PhotoLive live;
  // Other draws and resolves pass.
  CHECK(!live.Draw(0x87428E646F344519ull));  // the copy into the held picture stays
  CHECK(!live.Draw(0));
  CHECK(!live.Resolve());
  // The held copy's draw and the next resolve are dropped, one resolve only.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(live.Resolve());
  CHECK(!live.Resolve());
  CHECK(live.draws_dropped() == 1 && live.resolves_dropped() == 1 && live.unpaired() == 0);
  // The resolve after it is dropped even with another draw in between (Step 0's rule).
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  CHECK(!live.Draw(1));
  CHECK(live.Resolve());
  // A held-copy draw without a resolve before the swap: counted, not carried over.
  CHECK(live.Draw(ta::kHeldPhotoCopyPixelShader));
  live.Swap();
  CHECK(live.unpaired() == 1);
  CHECK(!live.Resolve());
  live.Swap();
  CHECK(live.unpaired() == 1);
  CHECK(live.draws_dropped() == 3 && live.resolves_dropped() == 2);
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
  d.Copied();
  d.Copied();  // the frame's second resolve to the address: each gets its own file
  CHECK(d.Swap(false) == Action::kWrite);
  CHECK(!d.armed() && !d.Wants(0x1DAC5000u));
  CHECK(d.Swap(false) == Action::kNone);
  // Armed, but no resolve to the address in that frame.
  CHECK(d.Swap(true) == Action::kNone);
  CHECK(d.Swap(false) == Action::kWriteNothingResolved);
  // A trigger at the swap that ends an armed frame arms the next one too.
  CHECK(d.Swap(true) == Action::kNone);
  d.Copied();
  CHECK(d.Swap(true) == Action::kWrite);
  CHECK(d.armed());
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
  i.copy_control = 0x00000004u;  // depth (Step 0 trace d2646)
  i.dest_info = 0x00004302u;
  i.dest_pitch = 0x02D00500u;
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
  i.copy_control = 0x00100300u;  // colour 0 with clears (d2647)
  i.dest_info = 0x003E0382u;
  CHECK(ta::DumpJson(i).find("\"source\": \"color\"") != std::string::npos);
  CHECK(ta::DumpJson(i).find("\"format\": 7,") != std::string::npos);
}

}  // namespace

int main() {
  Values();
  PhotoLive();
  Dump();
  Place();
  Files();
  std::printf("test aids: all passed\n");
  return 0;
}
