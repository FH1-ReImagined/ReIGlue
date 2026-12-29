#pragma once
// FH1 (#607): an allocator whose vectors grow without zeroing the new elements: resize() and the
// one-argument construct leave a default-constructed element alone (default initialization,
// nothing for an integer), instead of value initialization (a zero fill). For buffers whose
// writer fills every element it adds right after growing them: the split command processor's
// record batches (patch 0451) and the deferred command streams of Vulkan and Direct3D 12 (patch
// 1470). Everything else is std::allocator's.
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

namespace rex::graphics {

template <typename T>
struct UninitializedAllocator : std::allocator<T> {
  template <typename U>
  struct rebind {
    using other = UninitializedAllocator<U>;
  };
  UninitializedAllocator() = default;
  template <typename U>
  UninitializedAllocator(const UninitializedAllocator<U>&) noexcept {}
  template <typename U>
  void construct(U* p) noexcept {
    ::new (static_cast<void*>(p)) U;
  }
  template <typename U, typename... Args>
  void construct(U* p, Args&&... args) {
    ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
  }
};

// FH1 (#607, patch 1470): fh1_deferred_stream_fill (a test setting) as the byte the deferred
// command streams write into their new words before a command writes them: -1 none (0, the
// default), 0x00 (1: zeroed, as before 1470), 0xCD (2: a pattern that makes a field a command
// does not write visible).
inline int DeferredStreamFillByte(int32_t setting) {
  return setting == 1 ? 0x00 : setting == 2 ? 0xCD : -1;
}

}  // namespace rex::graphics
