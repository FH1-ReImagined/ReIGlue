// FH1 (1480, #1093): the index of a relative float constant read in a translated shader and the
// bytes it can reach (include/rex/graphics/pipeline/shader/fh1_float_constant_index.h, header
// only, no GPU).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/pipeline/shader/fh1_float_constant_index.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace t = rex::graphics::fh1_float_constant_index;

int main() {
  // The upload of a shader with relative float constants: 256 constants, 4 KB.
  static_assert(t::kRelativeUploadBytes == 4096);

  // The old read reaches from 4 KB before the bound address to 8176 bytes after it, 4080 past the
  // end of the upload: a0 -256 with c0 and a0 255 with c255.
  static_assert(t::UnclampedA0Reach().first == -4096);
  static_assert(t::UnclampedA0Reach().end == 8176);
  static_assert(t::UnclampedA0Reach().end - int64_t(t::kRelativeUploadBytes) == 4080);
  assert(!t::InsideUpload(t::UnclampedIndex(-256, 0)));
  assert(!t::InsideUpload(t::UnclampedIndex(255, 255)));
  assert(!t::InsideUpload(t::UnclampedIndex(-1, 0)));
  assert(t::InsideUpload(0) && t::InsideUpload(255) && !t::InsideUpload(256));

  // Every a0 the translator can write, with every constant number: the clamped read stays inside
  // the upload, and in range it is the index of the old read.
  uint32_t changed = 0;
  for (int32_t a0 = t::kA0Min; a0 <= t::kA0Max; ++a0) {
    for (uint32_t c = 0; c <= t::kConstantNumberMax; ++c) {
      int64_t old_index = t::UnclampedIndex(a0, c);
      int64_t new_index = t::ClampedIndex(a0, c);
      assert(t::InsideUpload(new_index));
      if (t::InsideUpload(old_index)) {
        assert(new_index == old_index);
      } else {
        // Below the upload: the first constant; past it: the last.
        assert(new_index == (old_index < 0 ? 0 : int64_t(t::kRelativeCount) - 1));
        ++changed;
      }
    }
  }
  // Of the 512 * 256 sums, 256 * 257 / 2 are below 0 and 255 * 256 / 2 past 255.
  assert(changed == 256u * 257u / 2u + 255u * 256u / 2u);

  // aL is not bounded (a start of 0..255 and a step of -128..127 per loop pass): far values too.
  for (int64_t aL : {int64_t(-40000), int64_t(-257), int64_t(256), int64_t(32513),
                     int64_t(INT32_MAX), int64_t(INT32_MIN)}) {
    for (uint32_t c : {0u, 1u, 63u, 255u}) {
      assert(t::InsideUpload(t::ClampedIndex(aL, c)));
    }
  }

  // The bounds the translator writes into imax and imin: the address register lands in
  // -c..255 - c, so that the immediate part c brings it to 0..255.
  static_assert(t::ClampLow(0) == 0 && t::ClampHigh(0) == 255);
  static_assert(t::ClampLow(60) == -60 && t::ClampHigh(60) == 195);
  static_assert(t::ClampLow(255) == -255 && t::ClampHigh(255) == 0);
  // Another count (the translator passes float_count; 256 for every relative shader).
  static_assert(t::ClampHigh(4, 16) == 11);
  assert(t::ClampedIndex(100, 4, 16) == 15 && t::ClampedIndex(-100, 4, 16) == 0);

  // The constants Forza Horizon 1's relative reads use (vertex c4 and c60 to c63, pixel c0 and
  // c32 to c36): the bone or instance index one past the uploaded constants reads the last one.
  assert(t::ClampedIndex(255, 63) == 255 && t::UnclampedIndex(255, 63) == 318);
  assert(t::ClampedIndex(-256, 4) == 0);
  assert(t::ClampedIndex(3, 60) == 63);

  std::printf("gpu.float_constant_index: ok\n");
  return 0;
}
