// Run via test_d3d12_upload_buffer_pool.py. The resource outlives its last reference
// so an extra Release is observable without accessing freed memory.
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>

#if defined(_WIN32) && !defined(UPLOAD_POOL_TEST_PORTABLE) && __has_include(<wrl/client.h>)
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#undef IID_PPV_ARGS
#else
// Only the owning operations used by D3D12UploadBufferPool.
namespace Microsoft::WRL {
template <typename T>
struct ComPtr {
  T* ptr = nullptr;
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  explicit ComPtr(T* p) : ptr(p) { ptr->AddRef(); }
  ~ComPtr() {
    if (ptr)
      ptr->Release();
  }
  T** operator&() { return &ptr; }
  T* operator->() const { return ptr; }
  T* Get() const { return ptr; }
};
}  // namespace Microsoft::WRL
#define FAILED(result) ((result) < 0)
#endif

#define IID_PPV_ARGS(out) (out)
#define REXLOG_ERROR(...) ((void)0)
#define assert_true(condition) assert(condition)
#define assert_not_null(ptr) assert((ptr) != nullptr)
using D3D12_GPU_VIRTUAL_ADDRESS = uint64_t;
constexpr size_t D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT = 65536;
constexpr int D3D12_RESOURCE_FLAG_NONE = 0, D3D12_RESOURCE_STATE_GENERIC_READ = 0;
struct D3D12_RESOURCE_DESC {};
struct D3D12_RANGE {
  size_t Begin, End;
};
struct ID3D12Resource {
  int refs = 1, releases = 0;
  bool fail_map = true;
  uint8_t data[256]{};
  unsigned long AddRef() { return ++refs; }
  unsigned long Release() {
    ++releases;
    return --refs;
  }
  uint64_t GetGPUVirtualAddress() const { return 0; }
  int Map(unsigned, D3D12_RANGE*, void** out) {
    if (fail_map)
      return -1;
    *out = data;
    return 0;
  }
};

namespace rex::ui::d3d12 {
struct D3D12Provider {
  mutable std::deque<ID3D12Resource> resources;
  const D3D12Provider* GetDevice() const { return this; }
  int GetHeapFlagCreateNotZeroed() const { return 0; }
  int CreateCommittedResource(const int*, int, D3D12_RESOURCE_DESC*, int, void*,
                              ID3D12Resource** out) const {
    *out = &resources.emplace_back();
    (*out)->fail_map = resources.size() == 1;
    return 0;
  }
};
namespace util {
constexpr int kHeapPropertiesUpload = 0;
void FillBufferResourceDesc(D3D12_RESOURCE_DESC&, size_t, int) {}
struct ObjectNameScope {
  bool on() const { return false; }
  void Set(ID3D12Resource*, const char*) const {}
};
}  // namespace util
namespace object_names {
std::string PoolPageName(const char*, uint32_t, size_t) {
  return {};
}
}  // namespace object_names
}  // namespace rex::ui::d3d12

#include "ui/graphics_upload_buffer_pool.cpp"
#include "ui/d3d12/d3d12_upload_buffer_pool.cpp"

int main() {
  using namespace rex::ui::d3d12;
  D3D12Provider provider;
  {
    D3D12UploadBufferPool pool(provider);
    if (pool.Request(1, 256, 256, nullptr, nullptr, nullptr) || pool.has_current_page())
      return 1;
    const auto& failed = provider.resources.at(0);
    if (failed.releases != 1 || failed.refs != 0) {
      std::fprintf(stderr, "Failed Map had %d releases and %d remaining references\n",
                   failed.releases, failed.refs);
      return 2;
    }

    ID3D12Resource* buffer = nullptr;
    auto* write = pool.Request(2, 256, 256, &buffer, nullptr, nullptr);
    if (!write || buffer != &provider.resources.at(1) || buffer->refs != 1)
      return 3;
    *write = 42;
  }
  const auto& success = provider.resources.at(1);
  return success.data[0] == 42 && success.refs == 0 ? 0 : 4;
}
