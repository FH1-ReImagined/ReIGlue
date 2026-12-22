/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2018 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <utility>

#include <rex/ui/d3d12/d3d12_provider.h>
#include <rex/ui/d3d12/fh1_object_names.h>

namespace rex::ui::d3d12 {
namespace util {

using DescriptorCpuGpuHandlePair =
    std::pair<D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_GPU_DESCRIPTOR_HANDLE>;

inline constexpr D3D12_HEAP_PROPERTIES kHeapPropertiesDefault = {D3D12_HEAP_TYPE_DEFAULT};
inline constexpr D3D12_HEAP_PROPERTIES kHeapPropertiesUpload = {D3D12_HEAP_TYPE_UPLOAD};
inline constexpr D3D12_HEAP_PROPERTIES kHeapPropertiesReadback = {D3D12_HEAP_TYPE_READBACK};

template <typename T>
bool ReleaseAndNull(T& object) {
  if (object != nullptr) {
    object->Release();
    object = nullptr;
    return true;
  }
  return false;
};

ID3D12RootSignature* CreateRootSignature(const D3D12Provider& provider,
                                         const D3D12_ROOT_SIGNATURE_DESC& desc);

// name: for the device-lost report (SetObjectName), or null.
ID3D12PipelineState* CreateComputePipeline(ID3D12Device* device, const void* shader,
                                           size_t shader_size, ID3D12RootSignature* root_signature,
                                           const char* name = nullptr);

// FH1 (#1093): object names for DRED's page fault lists (rex/ui/d3d12/fh1_object_names.h). On
// only while DRED or the debug layer is on and d3d12_object_names is on (the provider sets it when
// it creates the device, object_names::NamesWanted). With names off, every naming call below is
// one load and a return and formats nothing, except render targets (ObjectNameScope::SetAlways),
// which build their name always, as they did before.
void SetObjectNamesEnabled(bool enabled);
bool AreObjectNamesEnabled();
// Names the object with ASCII text (cut at object_names::kMaxLength); nothing when names are off
// or the object is null. For fixed names: the time counted starts here.
void SetObjectName(ID3D12Object* object, const char* name);
// printf-style; formats only when names are on, and the time counted includes the formatting.
void SetObjectNameF(ID3D12Object* object, const char* format, ...) FH1_OBJECT_NAMES_PRINTF(2, 3);
// Names the object and counts the time since start (taken before the name was built). The object
// is named whether names are on or not; ObjectNameScope calls it only as it should.
void SetObjectNameSince(ID3D12Object* object, const char* name,
                        std::chrono::steady_clock::time_point start, bool counted);

// For a name built by the caller (a texture, a render target, a pool page): made before the name
// is built, so that the time counted includes building it. With names off it reads the flag once
// and holds no time.
class ObjectNameScope {
 public:
  ObjectNameScope() : on_(AreObjectNamesEnabled()) {
    if (on_) {
      start_ = std::chrono::steady_clock::now();
    }
  }
  bool on() const { return on_; }
  // Names the object only while names are on.
  void Set(ID3D12Object* object, const char* name) const {
    if (on_) {
      SetObjectNameSince(object, name, start_, true);
    }
  }
  // Names the object even with names off (render targets, always named for graphics captures);
  // counted only while names are on.
  void SetAlways(ID3D12Object* object, const char* name) const {
    SetObjectNameSince(object, name, start_, on_);
  }

 private:
  bool on_;
  std::chrono::steady_clock::time_point start_{};
};

// The names set while names are on and the time spent building and setting them, and a log line
// with both ("when" says at which point).
void GetObjectNameStats(uint64_t& names_set, uint64_t& nanoseconds);
void LogObjectNameStats(const char* when);

constexpr DXGI_FORMAT GetUintPow2DXGIFormat(uint32_t element_size_bytes_log2) {
  switch (element_size_bytes_log2) {
    case 0:
      return DXGI_FORMAT_R8_UINT;
    case 1:
      return DXGI_FORMAT_R16_UINT;
    case 2:
      return DXGI_FORMAT_R32_UINT;
    case 3:
      return DXGI_FORMAT_R32G32_UINT;
    case 4:
      return DXGI_FORMAT_R32G32B32A32_UINT;
    default:
      return DXGI_FORMAT_UNKNOWN;
  }
}

inline void FillBufferResourceDesc(D3D12_RESOURCE_DESC& desc, UINT64 size,
                                   D3D12_RESOURCE_FLAGS flags) {
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Alignment = 0;
  desc.Width = size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_UNKNOWN;
  desc.SampleDesc.Count = 1;
  desc.SampleDesc.Quality = 0;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
}

void CreateBufferRawSRV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                        ID3D12Resource* buffer, uint32_t size, uint64_t offset = 0);
void CreateBufferRawUAV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                        ID3D12Resource* buffer, uint32_t size, uint64_t offset = 0);
void CreateBufferTypedSRV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                          ID3D12Resource* buffer, DXGI_FORMAT format, uint32_t num_elements,
                          uint64_t first_element = 0);
void CreateBufferTypedUAV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                          ID3D12Resource* buffer, DXGI_FORMAT format, uint32_t num_elements,
                          uint64_t first_element = 0);

}  // namespace util
}  // namespace rex::ui::d3d12
