// FH1 (1580): the shadow lease's parts without the GPU (src/graphics/fh1_shadow_lease.h): the
// switches' values, the texel the stock round trip gives, the guards (each field off by itself),
// where the rectangle is in the render target, which textures the lease writes, and the state:
// leases, refusals, the tripwire, the reload count, drops, write-backs, the alternation and the
// lines.
#include "../src/graphics/fh1_shadow_lease.h"

#include <rex/graphics/xenos.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sl = rex::graphics::fh1_shadow_lease;
namespace xenos = rex::graphics::xenos;

static_assert(sl::kDepthFormatD24S8 == uint32_t(xenos::DepthRenderTargetFormat::kD24S8));
static_assert(sl::kMsaa1X == uint32_t(xenos::MsaaSamples::k1X));
static_assert(sl::kTextureFormat24_8 == uint32_t(xenos::TextureFormat::k_24_8));

#define CHECK(x)                                                              \
  do {                                                                        \
    if (!(x)) {                                                               \
      std::fprintf(stderr, "shadow lease: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                           \
    }                                                                         \
  } while (false)

namespace {

uint32_t Bits(float f) {
  uint32_t b;
  std::memcpy(&b, &f, 4);
  return b;
}

// The car cascade's resolve as the game makes it (RB_COPY_CONTROL 00000004, RB_COPY_DEST_BASE
// 1D295000, RB_COPY_DEST_PITCH 04000400, RB_COPY_DEST_INFO 00000302: endian k8in32, RB_DEPTH_INFO
// 000002D0 on a 1x surface of pitch 1040), the whole 1024x1024.
sl::ResolveFacts CarCascade() {
  sl::ResolveFacts f;
  f.copies_depth = true;
  f.depth_format = sl::kDepthFormatD24S8;
  f.msaa_samples = sl::kMsaa1X;
  f.dest_endian = 0x302u & 3u;
  f.dest_pitch = 1024;
  f.dest_height = 1024;
  f.dest_base = 0x1D295000u;
  f.copy_length = 1024u * 1024u * 4u;
  f.width = 1024;
  f.height = 1024;
  return f;
}

sl::TextureFacts CarTexture() {
  sl::TextureFacts t;
  t.format = sl::kTextureFormat24_8;
  t.width = 1024;
  t.height = 1024;
  t.plain_2d = true;
  t.one_image = true;
  t.r32_float = true;
  t.base = 0x1D295000u;
  t.pitch = 1024;
  t.endian = uint32_t(xenos::Endian::k8in32);
  return t;
}

sl::OwnerFacts ShadowTarget() {
  sl::OwnerFacts o;
  o.single = true;
  o.is_depth = true;
  o.msaa_samples = sl::kMsaa1X;
  o.depth_format = sl::kDepthFormatD24S8;
  o.base_tiles = 720;
  o.pitch_tiles = 13;
  o.width = 1040;
  o.height = 2528;
  o.surface_base_tiles = 720;
  o.surface_pitch_tiles = 13;
  return o;
}

void Switches() {
  sl::Mode m;
  CHECK(sl::ParseMode("off", &m) && m == sl::Mode::kOff);
  CHECK(sl::ParseMode("", &m) && m == sl::Mode::kOff);
  CHECK(sl::ParseMode("verify", &m) && m == sl::Mode::kVerify);
  CHECK(sl::ParseMode("keep", &m) && m == sl::Mode::kKeep);
  CHECK(sl::ParseMode("lease", &m) && m == sl::Mode::kLease);
  CHECK(!sl::ParseMode("on", &m) && !sl::ParseMode("Lease", &m) && !sl::ParseMode("lease ", &m));
  std::vector<uint32_t> r;
  std::string e;
  CHECK(sl::ParseRanges(sl::kDefaultRanges, &r, &e) && r.size() == 1 && r[0] == 0x1D295000u);
  CHECK(sl::ParseRanges("1D6C5000,1d295000, 0x1CE95000 1CA95000", &r, &e) && r.size() == 4 &&
        r[0] == sl::kMaps[0] && r[1] == sl::kMaps[1] && r[2] == sl::kMaps[2] &&
        r[3] == sl::kMaps[3]);
  CHECK(!sl::ParseRanges("", &r, &e) && !sl::ParseRanges(" , ", &r, &e));
  CHECK(!sl::ParseRanges("1D295001", &r, &e));           // not 4 KB aligned
  CHECK(!sl::ParseRanges("0", &r, &e));                  // 0
  CHECK(!sl::ParseRanges("20000000", &r, &e));           // past guest memory
  CHECK(!sl::ParseRanges("1D29500G", &r, &e));           // not hex
  CHECK(!sl::ParseRanges("1D295000,1D295000", &r, &e));  // twice
  CHECK(!sl::ParseRanges("1000 2000 3000 4000 5000 6000 7000 8000 9000", &r, &e));
  CHECK(sl::ParseRanges("1000 2000 3000 4000 5000 6000 7000 8000", &r, &e) && r.size() == 8);
  sl::Perturb p;
  CHECK(sl::ParsePerturb("", &p) && p == sl::Perturb::kNone);
  CHECK(sl::ParsePerturb("depth+2", &p) && p == sl::Perturb::kDepthPlus2);
  CHECK(sl::ParsePerturb("stale", &p) && p == sl::Perturb::kStale);
  CHECK(!sl::ParsePerturb("depth+1", &p));
}

void Texels() {
  // d = 0: 0. d = 0xFFFFFF (depth 1): d + 1 = 2^24, so 1.0 exactly.
  CHECK(sl::StockTexelBits(0.0f) == 0u);
  CHECK(sl::StockTexelBits(1.0f) == Bits(1.0f));
  // 0.5 * 16777215 = 8388607.5 rounds to the even 8388608 = 0x800000; d >> 23 = 1.
  CHECK(sl::StockTexelBits(0.5f) == Bits(float(0x800001) * 0x1p-24f));
  // Below 0.5 the texel is d * 2^-24 (d >> 23 = 0).
  CHECK(sl::StockTexelBits(float(1000) / 16777215.0f) == Bits(1000.0f * 0x1p-24f));
  // The depth+2 perturbation moves the texel; at the top it wraps in the 24 bits.
  CHECK(sl::StockTexelBits(0.25f, 2) != sl::StockTexelBits(0.25f));
  CHECK(sl::StockTexelBits(1.0f, 2) == Bits(1.0f * 0x1p-24f));
  // Not d / (2^24 - 1): sampling the D24 depth straight would be up to 1 ulp off (the plan's
  // rejected design); the round trip's value is not the host depth.
  CHECK(sl::StockTexelBits(float(1000) / 16777215.0f) != Bits(float(1000) / 16777215.0f));
}

void Guards() {
  CHECK(sl::JudgeResolve(CarCascade()) == sl::Refusal::kCount);
  struct Case {
    void (*change)(sl::ResolveFacts&);
    sl::Refusal expect;
  };
  const Case cases[] = {
      {[](sl::ResolveFacts& f) { f.copies_depth = false; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.clears = true; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.depth_format = 1; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.msaa_samples = 2; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.dest_array = true; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.copy_length = 0; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.width = 0; }, sl::Refusal::kShape},
      {[](sl::ResolveFacts& f) { f.scaled = true; }, sl::Refusal::kScaled},
      {[](sl::ResolveFacts& f) { f.fractional = true; }, sl::Refusal::kFractional},
      {[](sl::ResolveFacts& f) { f.scene_surface = true; }, sl::Refusal::kSceneSurface},
      {[](sl::ResolveFacts& f) { f.texture_packs = true; }, sl::Refusal::kTexturePacks},
      {[](sl::ResolveFacts& f) { f.vr_second_eye = true; }, sl::Refusal::kVrSecondEye},
      {[](sl::ResolveFacts& f) { f.resolve_into_textures = true; },
       sl::Refusal::kResolveIntoTextures},
      {[](sl::ResolveFacts& f) { f.readback_every_resolve = true; }, sl::Refusal::kReadbackFast},
      {[](sl::ResolveFacts& f) { f.x = 8; }, sl::Refusal::kRectangle},
      {[](sl::ResolveFacts& f) { f.height = 1032; }, sl::Refusal::kRectangle},
  };
  for (const Case& c : cases) {
    sl::ResolveFacts f = CarCascade();
    c.change(f);
    CHECK(sl::JudgeResolve(f) == c.expect);
  }
  // The atlas's quadrant (512, 512) and a near cascade's 520x520 are inside.
  sl::ResolveFacts q = CarCascade();
  q.x = q.y = 512;
  q.width = q.height = 512;
  CHECK(sl::JudgeResolve(q) == sl::Refusal::kCount);
  q.x = q.y = 0;
  q.width = q.height = 520;
  CHECK(sl::JudgeResolve(q) == sl::Refusal::kCount);
  // Every refusal has a name.
  for (size_t i = 0; i < size_t(sl::Refusal::kCount); ++i) {
    CHECK(std::strcmp(sl::RefusalName(sl::Refusal(i)), "?") != 0);
  }
  CHECK(sl::RangeOf(0x1D295000u, {0x1D6C5000u, 0x1D295000u}) == 1);
  CHECK(sl::RangeOf(0x1D296000u, {0x1D6C5000u, 0x1D295000u}) == -1);
}

void Owner() {
  const sl::ResolveFacts f = CarCascade();
  uint32_t x = 99, y = 99;
  CHECK(sl::OwnerOrigin(ShadowTarget(), f, &x, &y) && x == 0 && y == 0);
  // A surface base further into the render target: its tiles' rows and columns.
  sl::OwnerFacts o = ShadowTarget();
  o.surface_base_tiles = 720 + 13 * 2 + 0;
  CHECK(sl::OwnerOrigin(o, f, &x, &y) && x == 0 && y == 32);
  // Wrapping past tile 2048.
  o = ShadowTarget();
  o.base_tiles = 2040;
  o.surface_base_tiles = (2040 + 13) & 2047;
  CHECK(sl::OwnerOrigin(o, f, &x, &y) && x == 0 && y == 16);
  // A column offset would put 1024 pixels past the 1040 of the pitch.
  o = ShadowTarget();
  o.surface_base_tiles = 721;
  CHECK(!sl::OwnerOrigin(o, f, &x, &y));
  sl::ResolveFacts small = f;
  small.width = small.height = 520;
  CHECK(sl::OwnerOrigin(o, small, &x, &y) && x == 80 && y == 0);
  struct Case {
    void (*change)(sl::OwnerFacts&);
  };
  const Case cases[] = {
      {[](sl::OwnerFacts& o) { o.single = false; }},
      {[](sl::OwnerFacts& o) { o.is_depth = false; }},
      {[](sl::OwnerFacts& o) { o.msaa_samples = 2; }},
      {[](sl::OwnerFacts& o) { o.depth_format = 1; }},
      {[](sl::OwnerFacts& o) { o.pitch_tiles = 26; }},
      {[](sl::OwnerFacts& o) { o.height = 1000; }},
      {[](sl::OwnerFacts& o) { o.width = 1000; }},
  };
  for (const Case& c : cases) {
    sl::OwnerFacts t = ShadowTarget();
    c.change(t);
    CHECK(!sl::OwnerOrigin(t, f, &x, &y));
  }
}

void Textures() {
  const sl::ResolveFacts f = CarCascade();
  CHECK(sl::TextureTakesLease(CarTexture(), f));
  struct Case {
    void (*change)(sl::TextureFacts&);
  };
  const Case cases[] = {
      {[](sl::TextureFacts& t) { t.format = 23; }},  // k_24_8_FLOAT
      {[](sl::TextureFacts& t) { t.plain_2d = false; }},
      {[](sl::TextureFacts& t) { t.scaled = true; }},
      {[](sl::TextureFacts& t) { t.signed_separate = true; }},
      {[](sl::TextureFacts& t) { t.one_image = false; }},
      {[](sl::TextureFacts& t) { t.r32_float = false; }},
      {[](sl::TextureFacts& t) { t.base = 0x1D296000u; }},
      {[](sl::TextureFacts& t) { t.pitch = 2048; }},
      {[](sl::TextureFacts& t) { t.endian = 0; }},
      {[](sl::TextureFacts& t) { t.width = 512; }},
      {[](sl::TextureFacts& t) { t.height = 512; }},
  };
  for (const Case& c : cases) {
    sl::TextureFacts t = CarTexture();
    c.change(t);
    CHECK(!sl::TextureTakesLease(t, f));
  }
  // A quadrant fits a texture whose rectangle it is inside.
  sl::ResolveFacts q = f;
  q.x = 512;
  q.width = 512;
  CHECK(sl::TextureTakesLease(CarTexture(), q));
}

void StateCounts() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, other = 0;
  sl::State s(sl::Mode::kLease, {0x1D295000u, 0x1D6C5000u, 0x1CE95000u}, sl::Perturb::kNone, false,
              0);
  CHECK(s.effective_mode() == sl::Mode::kLease);
  s.Refuse(0, sl::Refusal::kNoTexture);
  s.Leased(0, &holder, start, length, true);
  CHECK(s.ranges()[0].stale && s.ranges()[0].holder == &holder && s.ranges()[0].leases == 1);
  CHECK(s.Leasable(0) && s.tripwire() == 0);
  // Accesses just outside the stale memory: no hit.
  s.OtherResolve(start + length, 8);
  s.MemExport(start - 16, 16);
  s.SharedRead(start - 4, 4);
  s.Mirror(start + length, 16);
  CHECK(s.tripwire() == 0 && s.Leasable(0));
  // Another texture over the stale memory: a hit, and the range is no longer leased.
  s.set_frame(77);
  s.TextureLoading(&other, start + 0x1000, 0x1000, 0, 0);
  CHECK(s.trip_loads() == 1 && s.tripwire() == 1);
  CHECK(!s.Leasable(0) && s.ranges()[0].retired && s.ranges()[0].retired_frame == 77);
  CHECK(s.Leasable(1) && s.Leasable(2));
  // After the retire, accesses over the old stale memory are not counted again.
  s.OtherResolve(start + length - 4, 8);
  s.TextureLoading(&holder, start, length, 0, 0);
  CHECK(s.tripwire() == 1 && s.ranges()[0].hits == 1 && s.ranges()[0].after_retire == 2 &&
        s.guest_reloads() == 1 && s.stale_reloads() == 0 && !s.ranges()[0].holder);
  // A stock resolve of all of it: no longer stale (but still retired).
  s.StockWrote(0, start, length);
  CHECK(!s.ranges()[0].stale && !s.Leasable(0));
  s.TextureLoading(&other, start, length, 0, 0);
  CHECK(s.tripwire() == 1);
  // Each kind of access is a hit, once a range (a range of its own for each kind).
  {
    sl::State k(sl::Mode::kLease, {0x1000000u, 0x2000000u, 0x3000000u, 0x4000000u, 0x5000000u},
                sl::Perturb::kNone, false, 0);
    for (int i = 0; i < 5; ++i)
      k.Leased(i, &holder, 0x1000000u * uint32_t(i + 1), 0x1000u, true);
    k.OtherResolve(0x1000000u, 4);
    k.MemExport(0x2000000u + 8, 4);
    k.SharedRead(0x3000000u, 64);
    k.Mirror(0x4000000u + 16, 16);
    k.TextureLoading(&holder, 0x5000000u, 0x1000u, 0, 0);  // the holder (the last range's)
    CHECK(k.trip_resolves() == 1 && k.trip_memexports() == 1 && k.trip_fetches() == 1 &&
          k.trip_mirrors() == 1 && k.stale_reloads() == 1 && k.tripwire() == 5);
    for (int i = 0; i < 5; ++i)
      CHECK(!k.Leasable(i));
  }
  // Eviction and device loss drop the lease.
  s.Leased(1, &holder, 0x1D6C5000u, 0x200000u, false);
  s.TextureGone(&other);
  CHECK(s.drops() == 0);
  s.TextureGone(&holder);
  CHECK(s.drops() == 1 && !s.ranges()[1].holder);
  s.Leased(1, &holder, 0x1D6C5000u, 0x200000u, false);
  s.DropAll();
  CHECK(s.drops() == 2);
  // A write-back for the CPU: written, not stale; one that did not run is a hit.
  s.Leased(2, &holder, 0x1CE95000u, 0x211000u, true);
  s.WrittenBack(2, false);
  CHECK(s.write_backs() == 0 && s.failed_write_backs() == 1 && s.ranges()[2].stale &&
        !s.Leasable(2) && s.tripwire() == 2);
  // (Fh1ShadowLeaseWriteBack: its stock resolve's After is the StockWrote, then WrittenBack.)
  s.StockWrote(2, 0x1CE95000u, 0x211000u);
  s.WrittenBack(2, true);
  CHECK(s.write_backs() == 1 && !s.ranges()[2].stale);
  // The atlas's quadrants: the stale extent is their union, cleared only by a write over all.
  s.Leased(1, &holder, 0x1D6C5000u, 0x200000u, true);
  s.Leased(1, &holder, 0x1D8C5000u, 0x200000u, true);
  CHECK(s.ranges()[1].extent_start == 0x1D6C5000u && s.ranges()[1].extent_length == 0x400000u);
  s.StockWrote(1, 0x1D8C5000u, 0x200000u);
  CHECK(s.ranges()[1].stale);
  s.StockWrote(1, 0x1D6C5000u, 0x400000u);
  CHECK(!s.ranges()[1].stale);
  // Which write ran, per range.
  s.Wrote(0, true);
  s.Wrote(0, false);
  s.Wrote(0, false);
  // The line carries the counts.
  const std::string line = s.TotalLine();
  CHECK(line.find("vulkan_shadow_lease lease") != std::string::npos);
  CHECK(line.find("1D295000: 1 leases (written: storage 1, copy 2), NO LONGER LEASED after 1 "
                  "tripwire hits (kept; 2 accesses over its old stale memory since, not "
                  "counted); stock: no texture 1;") != std::string::npos);
  CHECK(line.find("tripwire 2 (loads 1, resolves 0, memory exports 0, fetches 0, mirrors 0, stale "
                  "reloads 0, failed write-backs 1), reloads after a lease 1 (0 from stale "
                  "memory), dropped 2, written back 1") != std::string::npos);

  // keep and verify: nothing is stale, so nothing is a hit and nothing is retired.
  sl::State k(sl::Mode::kKeep, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  k.Leased(0, &holder, start, length, false);
  k.TextureLoading(&other, start, length, 0, 0);
  k.TextureLoading(&holder, start, length, 0, 0);
  CHECK(k.tripwire() == 0 && k.guest_reloads() == 1 && k.Leasable(0));

  // verify's counts and line, and an incomplete compare: FAILED.
  sl::State v(sl::Mode::kVerify, {0x1D295000u}, sl::Perturb::kStale, false, 0);
  v.Compared(0, 1024 * 1024, 0);
  v.Compared(0, 1024 * 1024, 7);
  v.CompareSkipped();
  std::string vl = v.TotalLine();
  CHECK(vl.find("perturbed stale") != std::string::npos);
  CHECK(vl.find("2 compares of 2097152 texels, 7 differ") != std::string::npos);
  CHECK(vl.find("compares not made 1, incomplete 0") != std::string::npos);
  CHECK(vl.find("FAILED") == std::string::npos && !v.verify_failed());
  v.CompareIncomplete();
  vl = v.TotalLine();
  CHECK(v.verify_failed() && vl.find("incomplete 1: FAILED") != std::string::npos);
  // In verify nothing is ever held, so loads count nothing.
  v.TextureLoading(&holder, start, length, 0, 0);
  CHECK(v.guest_reloads() == 0 && v.tripwire() == 0);

  // The alternation: stock first, then the mode, every n frames.
  sl::State a(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 3);
  CHECK(a.effective_mode() == sl::Mode::kOff);
  CHECK(!a.FrameEnd() && !a.FrameEnd());
  CHECK(a.FrameEnd() && a.effective_mode() == sl::Mode::kLease);
  CHECK(!a.FrameEnd() && !a.FrameEnd());
  CHECK(a.FrameEnd() && a.effective_mode() == sl::Mode::kOff);
  CHECK(a.TotalLine().find("alternating every 3 frames") != std::string::npos);
}

// The CPU wrote [cpu_start, cpu_end) since the lease (whole 4 KB pages); the rest still holds what
// the GPU wrote. The shared memory's answers as the texture cache passes them on.
struct Pages {
  uint32_t cpu_start, cpu_end;
};
bool PagesGpuWritten(void* context, uint32_t s, uint32_t l, bool all) {
  const Pages& p = *static_cast<const Pages*>(context);
  const bool inside = s >= p.cpu_start && uint64_t(s) + l <= p.cpu_end;  // only CPU pages
  const bool apart = uint64_t(s) + l <= p.cpu_start || s >= p.cpu_end;   // no CPU page
  return all ? apart : !inside;
}

// The CPU writing the stale memory (the game streaming another texture there): those pages hold
// the CPU's bytes in stock too, so loading only them is no hit.
void CpuRewrites() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, other = 0;
  Pages pages{start, start + length / 2};
  const sl::State::GpuWritten gpu_written = PagesGpuWritten;
  sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  s.Leased(0, &holder, start, length, true);
  s.TextureLoading(&other, start + 0x1000, 0x80000, 0, 0, gpu_written, &pages);
  CHECK(s.tripwire() == 0 && s.ranges()[0].stale && s.Leasable(0));
  // A load that reaches the half still holding the lease's stale bytes: a hit.
  sl::State t(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  t.Leased(0, &holder, start, length, true);
  t.TextureLoading(&other, start + length / 2 - 0x1000, 0x2000, 0, 0, gpu_written, &pages);
  CHECK(t.tripwire() == 1 && t.trip_loads() == 1 && !t.Leasable(0));
  // The holder reloaded over the stale half, from a lease that did not write all of it: a stale
  // reload (with a whole lease its texels are written back first: HolderWriteBack).
  sl::State h(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  h.Leased(0, &holder, start, length, true);
  h.TextureLoading(&holder, start, length, 0, 0, gpu_written, &pages);
  CHECK(h.tripwire() == 1 && h.stale_reloads() == 1 && h.guest_reloads() == 1);
  // The CPU wrote all of it: not stale any more, nothing is a hit, and that is counted.
  pages.cpu_end = start + length;
  s.TextureLoading(&holder, start, length, 0, 0, gpu_written, &pages);
  CHECK(s.tripwire() == 0 && !s.ranges()[0].stale && s.cpu_rewrites() == 1 &&
        s.guest_reloads() == 1 && !s.ranges()[0].holder);
  s.TextureLoading(&other, start, length, 0, 0, gpu_written, &pages);
  CHECK(s.tripwire() == 0 && s.cpu_rewrites() == 1);
  CHECK(s.TotalLine().find("stale memory rewritten by the CPU 1") != std::string::npos);
}

// The eviction hole (a texture holding a stale range evicted while unused, then sampled before
// any new resolve, loaded from the stale memory) and what closes it.
void PinAndServe() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, other = 0;
  {
    // Without the pin: the texture goes, a new one loads from the stale memory: a hit, retired.
    sl::State o(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    o.Leased(0, &holder, start, length, true);
    o.TextureGone(&holder);
    o.TextureLoading(&other, start, length, 0, 0);
    CHECK(o.tripwire() == 1 && o.trip_loads() == 1 && !o.Leasable(0));
  }
  sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  CHECK(!s.Pinned(&holder) && !s.Pinned(nullptr) && !s.HasStaleHolders());
  s.Leased(0, &holder, start, length, true, true);
  CHECK(s.HasStaleHolders());
  // Evicted while leased, then sampled before any new resolve: the cache keeps the texture (the
  // only copy of the map), so the sample needs no load and reads what the lease wrote.
  CHECK(s.Pinned(&holder) && !s.Pinned(&other));
  s.EvictionKept();
  CHECK(s.tripwire() == 0 && s.drops() == 0 && s.eviction_keeps() == 1 &&
        s.ServableRange(start) == -1);
  // A cache teardown: the texture goes after its copy was saved; the new cache's texture is
  // written from the copy, not loaded: no hit, and it holds the lease (and the pin) from then on.
  s.SavedCopy(0, CarTexture());
  CHECK(s.ServableRange(start) == -1);  // the holder is still there
  s.TextureGone(&holder);
  CHECK(!s.Pinned(&holder) && s.drops() == 1 && s.ServableRange(start) == 0 &&
        s.ServableRange(start + 0x1000) == -1 && !s.HasStaleHolders());
  Pages none{0, 0};  // no CPU write since the lease
  CHECK(s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == 0);
  s.Served(0, &other);
  CHECK(s.tripwire() == 0 && s.serves() == 1 && s.Pinned(&other) && s.ServableRange(start) == -1 &&
        s.Leasable(0));
  // The copy is used once: when the served texture goes too, nothing is served again (the next
  // load of the range is a load from the stale memory, a hit).
  s.TextureGone(&other);
  CHECK(s.ServableRange(start) == -1 &&
        s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == -1);
  s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &none);
  CHECK(s.tripwire() == 1 && s.trip_loads() == 1 && !s.Leasable(0));
  // The pin ends with the range's next stock write, a write-back and a device loss.
  s.Leased(0, &holder, start, length, true);
  CHECK(s.Pinned(&holder));
  s.StockWrote(0, start, length);
  CHECK(!s.Pinned(&holder) && s.ServableRange(start) == -1);
  s.Leased(0, &holder, start, length, true);
  s.WrittenBack(0, true);
  CHECK(!s.Pinned(&holder));
  s.Leased(0, &holder, start, length, true);
  s.DropAll();
  CHECK(!s.Pinned(&holder));
  CHECK(s.TotalLine().find("kept from eviction 1, saved 1, loaded from a saved copy 1") !=
        std::string::npos);
  // keep and verify: nothing is stale, nothing is pinned or served.
  sl::State k(sl::Mode::kKeep, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  k.Leased(0, &holder, start, length, false);
  k.SavedCopy(0, CarTexture());
  k.TextureGone(&holder);
  CHECK(!k.Pinned(&holder) && k.ServableRange(start) == -1 && !k.HasStaleHolders());
}

// The review's sequence: a teardown's copy served, play goes on; the copy must never be used again
// for a later, different state of the range, and never for a retired range.
void SavedCopyOnce() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, served = 0, other = 0;
  Pages none{0, 0};
  {
    // Served, then more leases (they write the served texture), then a stale reload of it retires
    // the range; the texture goes out of date again or is evicted: nothing is served from the old
    // copy (made at the settings change).
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.SavedCopy(0, CarTexture());
    s.TextureGone(&holder);
    s.Served(0, &served);
    s.Leased(0, &served, start, length, true, true);
    s.Leased(0, &served, start, length, true, true);
    s.TextureLoading(&served, start, length, 0, 0);  // a stale reload (no page model: all GPU's)
    CHECK(s.tripwire() == 1 && s.stale_reloads() == 1 && !s.Leasable(0));
    CHECK(s.ranges()[0].stale && !s.ranges()[0].holder);  // the state the review describes
    CHECK(s.ServableRange(start) == -1 &&
          s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == -1);
  }
  {
    // Saved, then a lease before the teardown's load: the copy is older than that lease.
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.SavedCopy(0, CarTexture());
    s.Leased(0, &holder, start, length, true, true);
    s.TextureGone(&holder);
    CHECK(s.ServableRange(start) == -1);
  }
  {
    // Saved and the holder gone, but the range retired (another texture loaded the stale memory):
    // never served.
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.SavedCopy(0, CarTexture());
    s.TextureLoading(&other, start, length, 0, 0);
    CHECK(!s.Leasable(0));
    s.TextureGone(&holder);
    CHECK(s.ServableRange(start) == -1);
  }
  {
    // The teardown did not happen (the old caches stay): the copy is discarded.
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.SavedCopy(0, CarTexture());
    s.DiscardSaved();
    s.TextureGone(&holder);
    CHECK(s.ServableRange(start) == -1);
  }
}

// ServeRange's own checks: the same texture, a whole lease, no CPU write since; a refused texture
// loads from the stale memory and that load is a hit.
void ServeChecks() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, other = 0;
  Pages none{0, 0};
  auto torn_down = [&](bool whole) {
    sl::State* s = new sl::State(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s->Leased(0, &holder, start, length, true, whole);
    s->SavedCopy(0, CarTexture());
    s->TextureGone(&holder);
    return s;
  };
  {
    sl::State& s = *torn_down(true);
    CHECK(s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == 0);
    // Another height over the same memory: not the saved texture.
    sl::TextureFacts taller = CarTexture();
    taller.height = 2048;
    CHECK(s.ServeRange(taller, 2 * length, PagesGpuWritten, &none) == -1);
    s.TextureLoading(&other, start, 2 * length, 0, 0, PagesGpuWritten, &none);
    CHECK(s.tripwire() == 1 && s.trip_loads() == 1 && !s.Leasable(0) &&
          s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == -1);
    delete &s;
  }
  for (int change = 0; change < 3; ++change) {
    sl::State& s = *torn_down(true);
    sl::TextureFacts t = CarTexture();
    if (change == 0)
      t.format = 0x12;  // another format (DXT1)
    if (change == 1)
      t.pitch = 2048;
    if (change == 2)
      t.endian = 0;
    CHECK(s.ServeRange(t, length, PagesGpuWritten, &none) == -1);
    delete &s;
  }
  {
    // A page the CPU wrote since the lease: the copy has the lease's bytes there, stock the CPU's.
    sl::State& s = *torn_down(true);
    Pages cpu{start + 0x58000u, start + 0xD8000u};
    CHECK(s.ServeRange(CarTexture(), length, PagesGpuWritten, &cpu) == -1);
    CHECK(s.ServeRange(CarTexture(), length, nullptr, nullptr) == -1);
    delete &s;
  }
  {
    // A lease that wrote only part of the texture.
    sl::State& s = *torn_down(false);
    CHECK(s.ServeRange(CarTexture(), length, PagesGpuWritten, &none) == -1);
    delete &s;
  }
  {
    // The texture's base reaches past what the lease made stale.
    sl::State& s = *torn_down(true);
    CHECK(s.ServeRange(CarTexture(), length + 0x1000, PagesGpuWritten, &none) == -1);
    delete &s;
  }
}

// The holder of a stale range out of date through a CPU write into part of its memory (the map
// screen's texture streamed there): its texels are written back into the pages still holding the
// lease's stale bytes before its reload, so the reload reads what stock would; not a hit.
class WriteBackModel : public sl::State {
 public:
  using sl::State::State;
  bool ok = true, copy_ok = true, mirror_ok = true;
  int calls = 0, copies = 0, range = -1;
  const void* texture = nullptr;
  std::string order;  // "w" a write-back, "c" a copy, "m" a mirror, in the order asked for
  bool WriteBackHolder(int r, const void* t) override {
    ++calls;
    range = r;
    texture = t;
    order += "w";
    return ok;
  }
  bool CopyHolder(int /*r*/) override {
    ++copies;
    order += "c";
    return copy_ok;
  }
  bool MirrorWriteBack(int /*r*/) override {
    order += "m";
    return mirror_ok;
  }
};

void HolderWriteBack() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, other = 0;
  Pages map{start + 0x58000u, start + 0xD8000u};  // the map screen's DXT1 texture (512 KB)
  const sl::TextureFacts car = CarTexture();
  sl::TextureFacts dxt1 = CarTexture();  // the map screen's texture over the same memory
  dxt1.format = 0x12;
  dxt1.width = dxt1.height = 2048;
  {
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    // A load of only the CPU's pages (the map texture itself): no hit, no write-back.
    s.TextureLoading(&other, start + 0x58000u, 0x80000u, 0, 0, PagesGpuWritten, &map, &dxt1);
    CHECK(s.calls == 0 && s.tripwire() == 0 && s.ranges()[0].stale);
    // The holder sampled again: written back first, then loaded; not stale, still leasable.
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    CHECK(s.calls == 1 && s.range == 0 && s.texture == &holder);
    CHECK(s.tripwire() == 0 && s.holder_write_backs() == 1 && s.guest_reloads() == 1 &&
          !s.ranges()[0].stale && !s.ranges()[0].holder && s.Leasable(0) && !s.Pinned(&holder));
    CHECK(s.ranges()[0].written_back);
    // Loads after it by the holder's own key reload its texels exactly: nothing is counted; nor
    // is another key's load of only the CPU's pages.
    s.TextureLoading(&other, start, length, 0, 0, PagesGpuWritten, &map, &car);
    s.TextureLoading(&other, start + 0x58000u, 0x80000u, 0, 0, PagesGpuWritten, &map, &dxt1);
    CHECK(s.tripwire() == 0 && s.calls == 1);
    CHECK(s.TotalLine().find("written back from the texture after a CPU write 1") !=
          std::string::npos);
    // The next lease leases again, and ends the mark.
    s.Leased(0, &holder, start, length, true, true);
    CHECK(s.ranges()[0].stale && s.Pinned(&holder) && !s.ranges()[0].written_back);
  }
  {
    // After the write-back the memory is not stock's (the stencil byte is 0): another key's load
    // over the written-back pages is a hit, as a load over stale memory is, and retires the range.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    CHECK(s.holder_write_backs() == 1 && s.tripwire() == 0);
    s.TextureLoading(&other, start, length, 0, 0, PagesGpuWritten, &map, &dxt1);
    CHECK(s.tripwire() == 1 && s.trip_loads() == 1 && s.written_back_loads() == 1 &&
          !s.Leasable(0));
    CHECK(s.TotalLine().find("(loads by another texture over written-back memory 1, in the "
                             "loads)") != std::string::npos);
    // A key not known is taken as another key.
    WriteBackModel u(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    u.Leased(0, &holder, start, length, true, true);
    u.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    u.TextureLoading(&other, start, length, 0, 0, PagesGpuWritten, &map);
    CHECK(u.trip_loads() == 1 && u.written_back_loads() == 1);
  }
  {
    // The mark ends with the range's next stock write: memory is stock's again.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    s.StockWrote(0, start, length);
    CHECK(!s.ranges()[0].written_back);
    s.TextureLoading(&other, start, length, 0, 0, PagesGpuWritten, &map, &dxt1);
    CHECK(s.tripwire() == 0 && s.written_back_loads() == 0);
  }
  {
    // A RETIRED range is never written back: after another resolve's hit its GPU-written pages
    // may hold that writer's bytes. The CPU then writes one other page and the holder is
    // sampled: no write-back, the range stays stale (its accesses are the retire's, not counted).
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.OtherResolve(start + 0x200000u, 0x10000u);
    CHECK(s.tripwire() == 1 && s.trip_resolves() == 1 && !s.Leasable(0));
    CHECK(s.ranges()[0].stale && s.ranges()[0].holder && s.ranges()[0].whole);
    CHECK(!s.WriteBackAllowed(0));
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    CHECK(s.calls == 0 && s.holder_write_backs() == 0 && s.ranges()[0].stale &&
          !s.ranges()[0].written_back && s.tripwire() == 1 && s.ranges()[0].after_retire == 1);
    // A memory export retires it the same way.
    WriteBackModel m(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    m.Leased(0, &holder, start, length, true, true);
    m.MemExport(0, 0xFFFFFFFFu);
    m.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map, &car);
    CHECK(m.calls == 0 && m.holder_write_backs() == 0 && m.trip_memexports() == 1);
  }
  {
    // The write-back could not be made: the stale reload it was.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.ok = false;
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map);
    CHECK(s.calls == 1 && s.tripwire() == 1 && s.stale_reloads() == 1 && !s.Leasable(0) &&
          s.holder_write_backs() == 0);
  }
  {
    // A lease that wrote only part of the texture: not written back, a stale reload.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, false);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map);
    CHECK(s.calls == 0 && s.stale_reloads() == 1);
  }
  {
    // A reload with no CPU write at all (FORZA_TEST_SHADOW_LEASE_TRIP's): the tripwire's case.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    Pages none{0, 0};
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &none);
    CHECK(s.calls == 0 && s.stale_reloads() == 1 && !s.Leasable(0));
  }
  {
    // Another texture over the lease's pages while the holder is fine: a hit, not a write-back.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&other, start, length, 0, 0, PagesGpuWritten, &map);
    CHECK(s.calls == 0 && s.trip_loads() == 1);
  }
  {
    // The CPU wrote all of it: not stale any more, nothing to write back.
    WriteBackModel s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    Pages all{start, start + length};
    s.Leased(0, &holder, start, length, true, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &all);
    CHECK(s.calls == 0 && s.tripwire() == 0 && s.cpu_rewrites() == 1 && !s.ranges()[0].stale);
  }
  {
    // keep: nothing is stale, so nothing is written back.
    WriteBackModel s(sl::Mode::kKeep, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, false, true);
    s.TextureLoading(&holder, start, length, 0, 0, PagesGpuWritten, &map);
    CHECK(s.calls == 0 && s.tripwire() == 0);
  }
}

// The cache's eviction walk (the template TextureCache::CompletedSubmissionUpdated runs) over a
// model of its usage list: least recently used first; evicting a texture unlinks it and frees its
// memory, as the cache's does.
struct ModelTexture {
  int id = 0;
  uint64_t last_submission = 0;  // the GPU may use it until this submission is done
  uint64_t mb = 1;
  ModelTexture* next = nullptr;
  ModelTexture* prev = nullptr;
  bool gone = false;
};

struct ModelCache {
  std::vector<ModelTexture*> all;
  ModelTexture* first = nullptr;
  uint64_t total_mb = 0;
  std::string order;  // "e<id>" evicted, "k<id>" kept
  void Add(int id, uint64_t last_submission) {
    auto* t = new ModelTexture{id, last_submission};
    all.push_back(t);
    ModelTexture* last = first;
    while (last && last->next)
      last = last->next;
    (last ? last->next : first) = t;
    t->prev = last;
    total_mb += t->mb;
  }
  void Destroy(ModelTexture* t) {
    (t->prev ? t->prev->next : first) = t->next;
    if (t->next)
      t->next->prev = t->prev;
    t->next = t->prev = reinterpret_cast<ModelTexture*>(uintptr_t(0xDEAD));  // read after: a crash
    t->gone = true;
    total_mb -= t->mb;
  }
  ~ModelCache() {
    for (ModelTexture* t : all)
      delete t;
  }
  // The cache's walk with a hard limit `limit_mb` and the GPU done with submission `completed`,
  // the lease pinning `pinned`.
  uint32_t Walk(uint64_t limit_mb, uint64_t completed, const sl::State& lease, uint32_t* kept) {
    return sl::EvictionWalk(
        first, [](ModelTexture* t) { return t->next; },
        [&](ModelTexture* t) { return total_mb <= limit_mb || t->last_submission > completed; },
        [&](ModelTexture* t) {
          if (!lease.Pinned(t))
            return false;
          ++*kept;
          order += "k" + std::to_string(t->id);
          return true;
        },
        [&](ModelTexture* t) {
          order += "e" + std::to_string(t->id);
          Destroy(t);
        });
  }
};

void EvictionWalk() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  {
    // The pinned texture first in the list: kept, the walk goes on and evicts what is behind it,
    // and stops at the first texture the GPU may still use.
    ModelCache c;
    for (int i = 1; i <= 5; ++i)
      c.Add(i, i <= 4 ? 10 : 20);
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, c.all[0], start, length, true, true);
    uint32_t kept = 0;
    CHECK(c.Walk(0, 10, s, &kept) == 3 && kept == 1);
    CHECK(c.order == "k1e2e3e4" && !c.all[0]->gone && c.all[3]->gone && !c.all[4]->gone);
    CHECK(c.first == c.all[0] && c.all[0]->next == c.all[4]);
  }
  {
    // Every texture done with but the limit cannot be met (all kept or evicted): the walk ends at
    // the end of the list.
    ModelCache c;
    for (int i = 1; i <= 3; ++i)
      c.Add(i, 1);
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, c.all[2], start, length, true, true);
    uint32_t kept = 0;
    CHECK(c.Walk(0, 5, s, &kept) == 2 && kept == 1 && c.order == "e1e2k3");
    // Again: only the kept texture is left, and the walk still ends.
    kept = 0;
    c.order.clear();
    CHECK(c.Walk(0, 5, s, &kept) == 0 && kept == 1 && c.order == "k3");
  }
  {
    // Under the limit after two evictions: the walk stops there, as before.
    ModelCache c;
    for (int i = 1; i <= 4; ++i)
      c.Add(i, 1);
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    uint32_t kept = 0;
    CHECK(c.Walk(2, 5, s, &kept) == 2 && kept == 0 && c.order == "e1e2");
  }
  {
    // With nothing pinned (the lease off, or not stale: keep), the least recently used texture is
    // evicted until a check stops the walk: the loop the cache had before.
    ModelCache c;
    for (int i = 1; i <= 4; ++i)
      c.Add(i, i == 3 ? 9 : 1);
    sl::State k(sl::Mode::kKeep, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    k.Leased(0, c.all[0], start, length, false);
    uint32_t kept = 0;
    CHECK(c.Walk(0, 5, k, &kept) == 2 && kept == 0 && c.order == "e1e2" && c.first == c.all[2]);
  }
}

// The live graphics change's write-back (a whole lease of a range that is not retired); the new
// cache's load of the same key is no hit, another key's is. The teardown's gate skips a retired
// range, and the eviction keep does not.
void TeardownWriteBack() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, fresh = 0, other = 0;
  Pages none{0, 0};
  const sl::TextureFacts car = CarTexture();
  sl::TextureFacts taller = CarTexture();
  taller.height = 2048;
  {
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    CHECK(s.HasStaleHolders() && s.WriteBackAllowed(0));
    s.WrittenBackForTeardown(0, car);
    CHECK(!s.HasStaleHolders() && !s.ranges()[0].stale && !s.ranges()[0].holder &&
          s.ranges()[0].written_back && s.teardown_write_backs() == 1);
    s.TextureGone(&holder);  // the old caches go
    CHECK(s.drops() == 0);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &none, &car);
    CHECK(s.tripwire() == 0 && s.Leasable(0));
    s.TextureLoading(&other, start, 2 * length, 0, 0, PagesGpuWritten, &none, &taller);
    CHECK(s.tripwire() == 1 && s.written_back_loads() == 1);
    CHECK(s.TotalLine().find("written back from the texture at a live graphics change 1") !=
          std::string::npos);
  }
  {
    // A lease that did not write all of the texture cannot be written back, and its copy would
    // never be served: the teardown has nothing to do for it (TeardownOrder).
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, false);
    CHECK(!s.HasStaleHolders() && !s.WriteBackAllowed(0));
  }
  {
    // Retired (another resolve wrote part of it): the teardown's gate skips it (a copy that fails
    // must not refuse the change for it, and it would never be served), but between the retire
    // and the next resolve the holder is the only place with the right texels: still pinned.
    sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.OtherResolve(start, 0x1000u);
    CHECK(!s.Leasable(0) && s.ranges()[0].stale && s.ranges()[0].holder == &holder);
    CHECK(!s.HasStaleHolders() && !s.WriteBackAllowed(0));
    CHECK(s.Pinned(&holder));
    // The next resolve (the stock one, the range being retired) ends the pin.
    s.StockWrote(0, start, length);
    CHECK(!s.Pinned(&holder) && !s.ranges()[0].stale);
    // Torn down with its copy saved: never served.
    sl::State t(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
    t.Leased(0, &holder, start, length, true, true);
    t.OtherResolve(start, 0x1000u);
    t.SavedCopy(0, car);
    t.TextureGone(&holder);
    CHECK(t.ServableRange(start) == -1);
  }
}

// The CPU's copy of one quadrant of a listed atlas (Fh1ShadowLeaseWriteBack): the stock resolve
// it runs writes that quadrant only (its After is a StockWrote of that extent), so the memory of
// a quadrant leased before it stays stale, and a load of it is still a hit. Only a write over the
// whole stale extent ends it.
void WriteBackOfOneQuadrant() {
  const uint32_t q0 = 0x1D6C5000u, q1 = 0x1D8C5000u, quadrant = 0x200000u;
  int holder = 0, other = 0;
  sl::State s(sl::Mode::kLease, {q0}, sl::Perturb::kNone, false, 0);
  s.Leased(0, &holder, q0, quadrant, true);
  s.Leased(0, &holder, q1, quadrant, true);
  CHECK(s.ranges()[0].stale && s.ranges()[0].extent_length == 2 * quadrant);
  s.StockWrote(0, q1, quadrant);
  s.WrittenBack(0, true);
  CHECK(s.write_backs() == 1 && s.ranges()[0].stale && !s.ranges()[0].holder && s.tripwire() == 0 &&
        s.Leasable(0));
  s.TextureLoading(&other, q0, quadrant, 0, 0);
  CHECK(s.trip_loads() == 1 && s.tripwire() == 1 && !s.Leasable(0));
  // The write-back's resolve covered both quadrants: not stale, and a load is no hit.
  sl::State t(sl::Mode::kLease, {q0}, sl::Perturb::kNone, false, 0);
  t.Leased(0, &holder, q0, quadrant, true);
  t.Leased(0, &holder, q1, quadrant, true);
  t.StockWrote(0, q0, 2 * quadrant);
  t.WrittenBack(0, true);
  CHECK(t.write_backs() == 1 && !t.ranges()[0].stale);
  t.TextureLoading(&other, q0, quadrant, 0, 0);
  CHECK(t.tripwire() == 0 && t.Leasable(0));
}

// A live graphics change after a whole lease and a CPU write into part of its memory that nothing
// has loaded yet: a copy saved then would never be served (ServeRange wants every page as the GPU
// wrote it), so the new cache would load the lease's stale pages. The teardown writes the holder
// back (Teardown), as the reload after a CPU write does.
void TeardownAfterCpuWrite() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, fresh = 0;
  const sl::TextureFacts car = CarTexture();
  Pages cpu{start + 0x10000u, start + 0x11000u};  // one page written by the CPU
  {
    // What a copy leads to: refused at the load, which reads the stale pages (a hit, a retire).
    sl::State s(sl::Mode::kLease, {start}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    s.SavedCopy(0, car);
    s.TextureGone(&holder);
    CHECK(s.ServeRange(car, length, PagesGpuWritten, &cpu) == -1);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &cpu, &car);
    CHECK(s.trip_loads() == 1 && !s.Leasable(0));
  }
  {
    WriteBackModel s(sl::Mode::kLease, {start}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, true, true);
    CHECK(s.HasStaleHolders());
    CHECK(s.Teardown(0, car, PagesGpuWritten, &cpu) == sl::State::TeardownStep::kWrittenBack);
    CHECK(s.order == "w" && s.texture == &holder && s.saves() == 0);
    s.TextureGone(&holder);  // the old caches go
    CHECK(!s.ranges()[0].stale && s.ranges()[0].written_back && s.ServableRange(start) == -1);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &cpu, &car);
    CHECK(s.tripwire() == 0 && s.Leasable(0) && s.teardown_write_backs() == 1);
  }
}

// The order of a teardown's steps for a range (State::Teardown, which SaveHolders runs): the
// write-back first, the copy only when it fails, a refusal only when both fail, and nothing at
// all for a range that can be neither written back nor served (the atlas, a retired range) or
// whose memory the CPU wrote all of. With the CPU write after the change (before the new cache's
// first load), the write-back leaves memory that load reads right.
void TeardownOrder() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, fresh = 0;
  const sl::TextureFacts car = CarTexture();
  Pages none{0, 0}, cpu{start + 0x10000u, start + 0x11000u}, all{start, start + length};
  using Step = sl::State::TeardownStep;
  auto leased = [&](bool whole = true) {
    auto* s = new WriteBackModel(sl::Mode::kLease, {start}, sl::Perturb::kNone, false, 0);
    s->Leased(0, &holder, start, length, true, whole);
    return s;
  };
  {
    // No CPU write before the change, one after it: written back, no copy; the new cache's first
    // load reads the CPU's page and the written-back texels, no hit (the copy it replaces would
    // not have been served after that CPU write: a hit and a retire).
    WriteBackModel& s = *leased();
    CHECK(s.Teardown(0, car, PagesGpuWritten, &none) == Step::kWrittenBack && s.order == "w");
    s.TextureGone(&holder);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &cpu, &car);
    CHECK(s.tripwire() == 0 && s.Leasable(0) && s.serves() == 0 && s.saves() == 0);
    // The next lease leases again.
    s.Leased(0, &fresh, start, length, true, true);
    CHECK(s.ranges()[0].stale && s.Pinned(&fresh));
    delete &s;
  }
  {
    // A CPU write before the change and a write-back that fails (for good: its pipeline, more
    // than 16 runs, a null view): the copy, which is not served after that write; the change goes
    // ahead and the new cache's first load is one counted hit and a retire, as before the
    // write-back came first. Never a refusal: a retry would fail the same way.
    WriteBackModel& s = *leased();
    s.ok = false;
    CHECK(s.Teardown(0, car, PagesGpuWritten, &cpu) == Step::kCopied && s.order == "wc");
    CHECK(s.ranges()[0].stale && s.ranges()[0].saved && s.saves() == 1);
    s.TextureGone(&holder);
    CHECK(s.ServeRange(car, length, PagesGpuWritten, &cpu) == -1);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &cpu, &car);
    CHECK(s.tripwire() == 1 && s.trip_loads() == 1 && !s.Leasable(0));
    delete &s;
  }
  {
    // No CPU write and a write-back that fails: the copy, served at the new cache's first load.
    WriteBackModel& s = *leased();
    s.ok = false;
    CHECK(s.Teardown(0, car, PagesGpuWritten, &none) == Step::kCopied && s.order == "wc");
    s.TextureGone(&holder);
    CHECK(s.ServeRange(car, length, PagesGpuWritten, &none) == 0);
    s.Served(0, &fresh);
    CHECK(s.tripwire() == 0 && s.serves() == 1 && s.Pinned(&fresh));
    delete &s;
  }
  {
    // The same with a CPU write after the change: the order left as it is (a hit, a retire).
    WriteBackModel& s = *leased();
    s.ok = false;
    CHECK(s.Teardown(0, car, PagesGpuWritten, &none) == Step::kCopied);
    s.TextureGone(&holder);
    CHECK(s.ServeRange(car, length, PagesGpuWritten, &cpu) == -1);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &cpu, &car);
    CHECK(s.tripwire() == 1 && !s.Leasable(0));
    delete &s;
  }
  {
    // Both fail: the change is refused; the range is as it was (stale, its holder, no copy).
    WriteBackModel& s = *leased();
    s.ok = false;
    s.copy_ok = false;
    CHECK(s.Teardown(0, car, PagesGpuWritten, &cpu) == Step::kFailed && s.order == "wc");
    CHECK(s.ranges()[0].stale && s.ranges()[0].holder == &holder && !s.ranges()[0].saved &&
          s.Pinned(&holder) && s.tripwire() == 0);
    delete &s;
  }
  {
    // Without the shared memory's answer: written back (some page taken as the GPU's).
    WriteBackModel& s = *leased();
    CHECK(s.Teardown(0, car, nullptr, nullptr) == Step::kWrittenBack && s.order == "w");
    delete &s;
  }
  {
    // The CPU wrote all of it: nothing to do; the new cache's first load ends the staleness.
    WriteBackModel& s = *leased();
    CHECK(s.Teardown(0, car, PagesGpuWritten, &all) == Step::kNone && s.order.empty());
    s.TextureGone(&holder);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &all, &car);
    CHECK(s.tripwire() == 0 && s.cpu_rewrites() == 1 && !s.ranges()[0].stale);
    delete &s;
  }
  {
    // A lease that did not write all of the texture (the atlas): no write-back, no copy (it
    // would never be served), nothing that could refuse the change; its next load over the
    // stale pages is the counted hit it was when it was copied.
    WriteBackModel& s = *leased(false);
    CHECK(!s.HasStaleHolders());
    CHECK(s.Teardown(0, car, PagesGpuWritten, &none) == Step::kNone && s.order.empty());
    s.TextureGone(&holder);
    s.TextureLoading(&fresh, start, length, 0, 0, PagesGpuWritten, &none, &car);
    CHECK(s.tripwire() == 1 && s.trip_loads() == 1 && !s.Leasable(0));
    delete &s;
  }
  {
    // A retired range: nothing either.
    WriteBackModel& s = *leased();
    s.OtherResolve(start, 0x1000u);
    CHECK(!s.HasStaleHolders());
    CHECK(s.Teardown(0, car, PagesGpuWritten, &cpu) == Step::kNone && s.order.empty());
    delete &s;
  }
  {
    // keep: nothing is stale, nothing to do.
    WriteBackModel s(sl::Mode::kKeep, {start}, sl::Perturb::kNone, false, 0);
    s.Leased(0, &holder, start, length, false, true);
    CHECK(!s.HasStaleHolders() && s.Teardown(0, car, PagesGpuWritten, &cpu) == Step::kNone);
  }
}

// The write-back's walk in host pages: with 16 KB pages and a base that is only 4 KB aligned (the
// car cascade's 1D295000), the first step is the 12 KB to the next 16 KB boundary, then 16 KB
// steps, and the last is what is left; no step covers parts of two host pages.
void HostPageSteps() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  for (uint32_t page : {0x1000u, 0x4000u, 0x10000u}) {
    std::vector<std::pair<uint32_t, uint32_t>> steps;
    const uint32_t n = sl::PageSteps(start, length, page, [&](uint32_t a, uint32_t l) {
      steps.emplace_back(a, l);
    });
    CHECK(n == steps.size() && !steps.empty());
    uint64_t next = start;
    for (const auto& [a, l] : steps) {
      CHECK(a == next && l > 0 && l <= page);
      CHECK((a & ~(page - 1)) == ((a + l - 1) & ~(page - 1)));  // inside one host page
      next = uint64_t(a) + l;
    }
    CHECK(next == uint64_t(start) + length);
    if (page == 0x1000u)
      CHECK(n == 1024);
    if (page == 0x4000u) {
      CHECK(n == 257 && steps.front() == std::make_pair(start, 0x3000u) &&
            steps[1].first == 0x1D298000u && steps[1].second == 0x4000u &&
            steps.back() == std::make_pair(0x1D694000u, 0x1000u));
    }
  }
  // A CPU-written 16 KB host page in the middle: only its own step fails; every step around it
  // is wholly GPU-written (a step from the base in 16 KB would have covered parts of two pages).
  const uint32_t cpu = 0x1D494000u;  // a 16 KB host page inside the range
  Pages pages{cpu, cpu + 0x4000u};
  uint32_t gpu_steps = 0, cpu_steps = 0, gpu_bytes = 0;
  sl::PageSteps(start, length, 0x4000u, [&](uint32_t a, uint32_t l) {
    if (PagesGpuWritten(&pages, a, l, true)) {
      ++gpu_steps;
      gpu_bytes += l;
    } else {
      CHECK(!PagesGpuWritten(&pages, a, l, false));  // all of that step is the CPU's
      ++cpu_steps;
    }
  });
  CHECK(cpu_steps == 1 && gpu_steps == 256 && gpu_bytes == length - 0x4000u);
}

// A lease that more than one texture would take is refused with its own reason (one holder per
// range): the reason's name in the counts line.
void ManyTextures() {
  sl::State s(sl::Mode::kLease, {0x1D295000u}, sl::Perturb::kNone, false, 0);
  s.Refuse(0, sl::Refusal::kManyTextures);
  CHECK(std::string(sl::RefusalName(sl::Refusal::kManyTextures)) == "more than one texture");
  CHECK(s.TotalLine().find("stock: more than one texture 1;") != std::string::npos);
}

// The scene/UI split draws a frame's whole scene in the UI's layer (a frame that starts with a
// draw in the UI's format), with the UI's texture cache: the shadow mask then loads the map there
// under its scaled key, from the UI's scaled copy of the range, which no lease writes. When the
// frame's own resolve of the map does not come first, that is a load of an older map: a real stale
// load, which the tripwire must count, and which LayerChange (before the change of layer) avoids.
void SceneInUiLayer() {
  const uint32_t start = 0x1D295000u, length = 0x400000u;
  int holder = 0, ui = 0, other = 0;
  const sl::TextureFacts car = CarTexture();
  sl::TextureFacts scaled = car;
  scaled.scaled = true;
  Pages none{0, 0}, cpu{start + 0x10000u, start + 0x11000u}, all{start, start + length};
  auto leased = [&](bool whole = true) {
    auto s = std::make_unique<WriteBackModel>(sl::Mode::kLease, std::vector<uint32_t>{start},
                                              sl::Perturb::kNone, false, 0);
    s->Leased(0, &holder, start, length, true, whole);
    return s;
  };
  auto load = [&](sl::State& s, const void* t, const sl::TextureFacts& f, Pages& pages) {
    s.TextureLoading(t, start, length, 0, 0, PagesGpuWritten, &pages, &f);
    return s.tripwire();
  };
  {
    // Without the step: a hit and a retire.
    auto s = leased();
    CHECK(load(*s, &ui, scaled, none) == 1 && !s->Leasable(0));
  }
  {
    // Written back, then mirrored: neither cache's load of the map is a hit; the scene's texture
    // is still the holder (its image is right), not pinned any more.
    auto s = leased();
    CHECK(s->LayerChange(0, car, PagesGpuWritten, &none));
    CHECK(s->order == "wm" && s->texture == &holder && s->layer_write_backs() == 1);
    CHECK(!s->ranges()[0].stale && s->ranges()[0].holder == &holder && !s->Pinned(&holder));
    CHECK(load(*s, &ui, scaled, none) == 0 && load(*s, &holder, car, none) == 0);
    CHECK(s->Leasable(0) && !s->LayerChange(0, car, PagesGpuWritten, &none));
    // Another format over it, scaled or not, is still a hit (the stencil byte is not stock's).
    sl::TextureFacts wrong = scaled;
    wrong.format = 0x12;
    CHECK(load(*s, &other, wrong, none) == 1 && !s->Leasable(0));
  }
  {
    // The next lease makes both copies stale again: a load in the UI's layer is caught again.
    auto s = leased();
    CHECK(s->LayerChange(0, car, PagesGpuWritten, &none));
    s->Leased(0, &holder, start, length, true, true);
    CHECK(s->ranges()[0].stale && load(*s, &ui, scaled, none) == 1 && !s->Leasable(0));
  }
  {
    // Not mirrored: guest memory is right, the UI's scaled copy is not.
    auto s = leased();
    s->mirror_ok = false;
    CHECK(s->LayerChange(0, car, PagesGpuWritten, &none) && s->order == "wm");
    CHECK(load(*s, &other, car, none) == 0 && load(*s, &ui, scaled, none) == 1);
    // A CPU write into part of it: written back around the CPU's page, no mirror of the whole.
    auto t = leased();
    CHECK(t->LayerChange(0, car, PagesGpuWritten, &cpu) && t->order == "w");
    CHECK(load(*t, &other, car, cpu) == 0 && load(*t, &ui, scaled, cpu) == 1);
    // A mark of an older mirror does not outlive a later write-back without one.
    auto u = leased();
    CHECK(u->LayerChange(0, car, PagesGpuWritten, &none));
    u->Leased(0, &holder, start, length, true, true);
    CHECK(load(*u, &holder, car, cpu) == 0 && u->holder_write_backs() == 1);
    CHECK(load(*u, &ui, scaled, cpu) == 1);
  }
  {
    // Nothing done, the range as it was: the write-back fails, the CPU wrote all of the range,
    // the atlas, a retired range.
    auto s = leased();
    s->ok = false;
    CHECK(!s->LayerChange(0, car, PagesGpuWritten, &none) && s->order == "w");
    CHECK(s->Pinned(&holder) && s->layer_write_backs() == 0 && load(*s, &ui, scaled, none) == 1);
    CHECK(!s->LayerChange(0, car, PagesGpuWritten, &none) && s->order == "w");  // retired
    auto t = leased();
    CHECK(!t->LayerChange(0, car, PagesGpuWritten, &all) && t->order.empty());
    auto u = leased(false);
    CHECK(!u->LayerChange(0, car, PagesGpuWritten, &none) && u->order.empty());
    CHECK(load(*u, &ui, scaled, none) == 1);
  }
  {
    auto s = leased();
    CHECK(s->LayerChange(0, car, PagesGpuWritten, &none));
    CHECK(s->TotalLine().find("written back before a scene drawn in the UI's layer 1") !=
          std::string::npos);
  }
}

}  // namespace

int main() {
  Switches();
  Texels();
  Guards();
  Owner();
  Textures();
  StateCounts();
  CpuRewrites();
  PinAndServe();
  SavedCopyOnce();
  ServeChecks();
  HolderWriteBack();
  EvictionWalk();
  TeardownWriteBack();
  WriteBackOfOneQuadrant();
  TeardownAfterCpuWrite();
  TeardownOrder();
  SceneInUiLayer();
  HostPageSteps();
  ManyTextures();
  std::printf("shadow lease: all checks passed\n");
  return 0;
}
