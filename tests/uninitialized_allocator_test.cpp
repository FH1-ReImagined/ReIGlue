// FH1 (#607, patch 1470): rex/graphics/uninitialized_allocator.h, the allocator of the record
// batches (0451) and the deferred command streams. A vector with it grows without writing the
// new elements: resize after a shrink, inside the capacity, leaves the old bytes where they were
// (std::allocator's resize would zero them). Swaps and moves keep the storage. Also the test
// setting's fill bytes (DeferredStreamFillByte).
#include <rex/graphics/uninitialized_allocator.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#define CHECK(x)                                                                         \
  do {                                                                                   \
    if (!(x)) {                                                                          \
      std::fprintf(stderr, "uninitialized allocator: FAIL line %d: %s\n", __LINE__, #x); \
      std::exit(1);                                                                      \
    }                                                                                    \
  } while (false)

namespace {

using Stream = std::vector<uintmax_t, rex::graphics::UninitializedAllocator<uintmax_t>>;
constexpr uintmax_t kPattern = UINTMAX_C(0x5A5A1234ABCD0F0F);

// Reads an element's bytes through a volatile pointer, so the compiler cannot assume what a
// default-initialized element holds.
uintmax_t Bytes(const Stream& stream, size_t index) {
  const volatile unsigned char* bytes =
      reinterpret_cast<const volatile unsigned char*>(stream.data() + index);
  unsigned char copy[sizeof(uintmax_t)];
  for (size_t i = 0; i < sizeof(copy); ++i)
    copy[i] = bytes[i];
  uintmax_t value;
  std::memcpy(&value, copy, sizeof(value));
  return value;
}

void GrowsWithoutWriting() {
  Stream stream;
  stream.reserve(1024);
  stream.resize(1024);
  for (size_t i = 0; i < stream.size(); ++i)
    stream[i] = kPattern ^ i;
  const uintmax_t* storage = stream.data();
  // What a deferred stream does at each submission: cleared, then grown command by command.
  stream.clear();
  for (size_t size = 0; size < 1024; size += 8) {
    stream.resize(size + 8);
  }
  CHECK(stream.data() == storage);  // inside the capacity: no new storage
  for (size_t i = 0; i < stream.size(); ++i)
    CHECK(Bytes(stream, i) == (kPattern ^ i));
  // A shrink and a grow (TruncateHoistedStream, then the next command).
  stream.resize(100);
  stream.resize(600);
  for (size_t i = 0; i < 600; ++i)
    CHECK(Bytes(stream, i) == (kPattern ^ i));
  // Elements with a value are constructed with it.
  stream.resize(700, 7);
  for (size_t i = 600; i < 700; ++i)
    CHECK(stream[i] == 7);
  stream.push_back(9);
  CHECK(stream.back() == 9);
}

void SwapsAndMovesKeepTheStorage() {
  Stream a(64), b;
  for (size_t i = 0; i < a.size(); ++i)
    a[i] = kPattern + i;
  const uintmax_t* storage = a.data();
  a.swap(b);  // TakeStreams
  CHECK(a.empty() && b.data() == storage && b.size() == 64);
  Stream c = std::move(b);  // a Streams moved into a submission job and back
  CHECK(c.data() == storage);
  for (size_t i = 0; i < c.size(); ++i)
    CHECK(c[i] == kPattern + i);
  c.clear();
  c.resize(64);
  CHECK(c.data() == storage);
  for (size_t i = 0; i < c.size(); ++i)
    CHECK(Bytes(c, i) == kPattern + i);
}

void FillBytes() {
  CHECK(rex::graphics::DeferredStreamFillByte(0) == -1);
  CHECK(rex::graphics::DeferredStreamFillByte(1) == 0x00);
  CHECK(rex::graphics::DeferredStreamFillByte(2) == 0xCD);
  CHECK(rex::graphics::DeferredStreamFillByte(3) == -1);
}

}  // namespace

int main() {
  GrowsWithoutWriting();
  SwapsAndMovesKeepTheStorage();
  FillBytes();
  std::printf("uninitialized allocator: all checks passed\n");
  return 0;
}
