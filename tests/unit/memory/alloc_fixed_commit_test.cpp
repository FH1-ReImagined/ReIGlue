/**
 * @file        alloc_fixed_commit_test.cpp
 * @brief       AllocFixed's commit on an existing reservation (Linux): the range must be mapped
 *              with no gap, checked with PROCMAP_QUERY and with the /proc/self/maps fallback (1410)
 */

#include <cstddef>
#include <cstdint>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <rex/memory/utils.h>

#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/mman.h>

namespace rex::memory::testing {
// src/core/memory_posix.cpp: false makes every mapping lookup read /proc/self/maps.
void SetProcmapQueryEnabled(bool enabled);
}  // namespace rex::memory::testing

namespace {

using rex::memory::AllocationType;
using rex::memory::PageAccess;

struct Reservation {
  uint8_t* base = nullptr;
  size_t length = 0;
  explicit Reservation(size_t pages) : length(pages * rex::memory::page_size()) {
    base = static_cast<uint8_t*>(
        rex::memory::AllocFixed(nullptr, length, AllocationType::kReserve, PageAccess::kNoAccess));
  }
  ~Reservation() {
    if (base) {
      munmap(base, length);
    }
  }
};

// Both ways of walking the mappings: the PROCMAP_QUERY ioctl (Linux 6.11+) and the /proc/self/maps
// loop older kernels use. The ioctl is allowed again at the end of each case.
struct Lookup {
  explicit Lookup(bool use_ioctl) { rex::memory::testing::SetProcmapQueryEnabled(use_ioctl); }
  ~Lookup() { rex::memory::testing::SetProcmapQueryEnabled(true); }
};

}  // namespace

TEST_CASE("AllocFixed commits a whole reservation", "[memory][alloc_fixed]") {
  const bool use_ioctl = GENERATE(true, false);
  Lookup lookup(use_ioctl);
  Reservation r(16);
  REQUIRE(r.base != nullptr);
  REQUIRE(rex::memory::AllocFixed(r.base, r.length, AllocationType::kCommit,
                                  PageAccess::kReadWrite) == r.base);
  r.base[0] = 1;
  r.base[r.length - 1] = 2;
  CHECK(r.base[0] == 1);
}

TEST_CASE("AllocFixed commits a range split into many mappings", "[memory][alloc_fixed]") {
  // Alternating protections split the reservation into one mapping per page, as write watches do.
  const bool use_ioctl = GENERATE(true, false);
  Lookup lookup(use_ioctl);
  const size_t page = rex::memory::page_size();
  Reservation r(64);
  REQUIRE(r.base != nullptr);
  for (size_t i = 0; i < 64; i += 2) {
    REQUIRE(mprotect(r.base + i * page, page, PROT_READ) == 0);
  }
  REQUIRE(rex::memory::AllocFixed(r.base + page, 60 * page, AllocationType::kCommit,
                                  PageAccess::kReadWrite) == r.base + page);
  r.base[page] = 3;
  r.base[61 * page - 1] = 4;
  CHECK(r.base[page] == 3);
}

TEST_CASE("AllocFixed commits ranges that start or end inside a mapping", "[memory][alloc_fixed]") {
  // Two mappings: pages 0-15 reserved only, pages 16-31 read-only.
  const bool use_ioctl = GENERATE(true, false);
  Lookup lookup(use_ioctl);
  const size_t page = rex::memory::page_size();
  Reservation r(32);
  REQUIRE(r.base != nullptr);
  REQUIRE(mprotect(r.base + 16 * page, 16 * page, PROT_READ) == 0);
  // Several pages inside the first mapping, touching neither of its ends.
  REQUIRE(rex::memory::AllocFixed(r.base + 2 * page, 5 * page, AllocationType::kCommit,
                                  PageAccess::kReadWrite) == r.base + 2 * page);
  r.base[2 * page] = 5;
  r.base[7 * page - 1] = 6;
  CHECK(r.base[2 * page] == 5);
  // From the middle of the first mapping into the middle of the second.
  REQUIRE(rex::memory::AllocFixed(r.base + 10 * page, 11 * page, AllocationType::kCommit,
                                  PageAccess::kReadWrite) == r.base + 10 * page);
  r.base[10 * page] = 7;
  r.base[21 * page - 1] = 8;
  CHECK(r.base[21 * page - 1] == 8);
}

TEST_CASE("AllocFixed does not commit past the end of a reservation", "[memory][alloc_fixed]") {
  const bool use_ioctl = GENERATE(true, false);
  Lookup lookup(use_ioctl);
  const size_t page = rex::memory::page_size();
  Reservation r(9);
  REQUIRE(r.base != nullptr);
  REQUIRE(munmap(r.base + 8 * page, page) == 0);  // the page after the 8 reserved ones: unmapped
  // Pages 4-7 are reserved, page 8 is not mapped at all.
  CHECK(rex::memory::AllocFixed(r.base + 4 * page, 5 * page, AllocationType::kCommit,
                                PageAccess::kReadWrite) == nullptr);
  // Refused before any change: the reserved pages are still no-access.
  size_t length = 4 * page;
  PageAccess access = PageAccess::kReadWrite;
  REQUIRE(rex::memory::QueryProtect(r.base + 4 * page, length, access));
  CHECK(access == PageAccess::kNoAccess);
}

TEST_CASE("AllocFixed does not commit over a gap", "[memory][alloc_fixed]") {
  const bool use_ioctl = GENERATE(true, false);
  Lookup lookup(use_ioctl);
  const size_t page = rex::memory::page_size();
  Reservation r(16);
  REQUIRE(r.base != nullptr);
  REQUIRE(munmap(r.base + 8 * page, page) == 0);  // a hole in the middle
  CHECK(rex::memory::AllocFixed(r.base, 16 * page, AllocationType::kCommit,
                                PageAccess::kReadWrite) == nullptr);
  // Refused before any change: the pages before the hole are still reserved only. (Without the
  // check, the mprotect over the hole would fail too, but only after making them read-write.)
  size_t length = 8 * page;
  PageAccess access = PageAccess::kReadWrite;
  REQUIRE(rex::memory::QueryProtect(r.base, length, access));
  CHECK(access == PageAccess::kNoAccess);
  // The part before the hole is still committed as one range.
  CHECK(rex::memory::AllocFixed(r.base, 8 * page, AllocationType::kCommit,
                                PageAccess::kReadWrite) == r.base);
}

#endif  // __linux__ && !__ANDROID__
