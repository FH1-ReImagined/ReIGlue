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

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>

#include <rex/assert.h>
#include <rex/logging.h>
#include <rex/ui/d3d12/d3d12_util.h>

namespace rex::ui::d3d12 {
namespace util {

ID3D12RootSignature* CreateRootSignature(const D3D12Provider& provider,
                                         const D3D12_ROOT_SIGNATURE_DESC& desc) {
  ID3DBlob* blob;
  ID3DBlob* error_blob = nullptr;
  if (FAILED(provider.SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob,
                                             &error_blob))) {
    REXLOG_ERROR("Failed to serialize a root signature");
    if (error_blob != nullptr) {
      REXLOG_ERROR("{}", reinterpret_cast<const char*>(error_blob->GetBufferPointer()));
      error_blob->Release();
    }
    return nullptr;
  }
  if (error_blob != nullptr) {
    error_blob->Release();
  }
  ID3D12RootSignature* root_signature = nullptr;
  provider.GetDevice()->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                            IID_PPV_ARGS(&root_signature));
  blob->Release();
  return root_signature;
}

ID3D12PipelineState* CreateComputePipeline(ID3D12Device* device, const void* shader,
                                           size_t shader_size, ID3D12RootSignature* root_signature,
                                           const char* name) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
  desc.pRootSignature = root_signature;
  desc.CS.pShaderBytecode = shader;
  desc.CS.BytecodeLength = shader_size;
  desc.NodeMask = 0;
  desc.CachedPSO.pCachedBlob = nullptr;
  desc.CachedPSO.CachedBlobSizeInBytes = 0;
  desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
  ID3D12PipelineState* pipeline = nullptr;
  device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline));
  if (name) {
    SetObjectName(pipeline, name);
  }
  return pipeline;
}

namespace {
std::atomic<bool> object_names_enabled{false};
// The names set while names are on, and the steady-clock time spent on them.
std::atomic<uint64_t> object_names_set{0};
std::atomic<uint64_t> object_names_nanoseconds{0};

void SetNameNow(ID3D12Object* object, const char* name) {
  wchar_t wide[object_names::kMaxLength + 1];
  object_names::Widen(name, wide, object_names::kMaxLength + 1);
  object->SetName(wide);
}

void CountName(std::chrono::steady_clock::time_point start) {
  const uint64_t nanoseconds = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
          .count());
  object_names_nanoseconds.fetch_add(nanoseconds, std::memory_order_relaxed);
  if (object_names::ShouldLogNameStats(object_names_set.fetch_add(1, std::memory_order_relaxed) +
                                       1)) {
    LogObjectNameStats("so far");
  }
}
}  // namespace

void SetObjectNamesEnabled(bool enabled) {
  object_names_enabled.store(enabled, std::memory_order_relaxed);
}

bool AreObjectNamesEnabled() {
  return object_names_enabled.load(std::memory_order_relaxed);
}

void SetObjectName(ID3D12Object* object, const char* name) {
  if (!object || !name || !AreObjectNamesEnabled()) {
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  SetNameNow(object, name);
  CountName(start);
}

void SetObjectNameF(ID3D12Object* object, const char* format, ...) {
  if (!object || !format || !AreObjectNamesEnabled()) {
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  va_list args;
  va_start(args, format);
  const object_names::Name name = object_names::FormatV(format, args);
  va_end(args);
  SetNameNow(object, name.c_str());
  CountName(start);
}

void SetObjectNameAlways(ID3D12Object* object, const char* name) {
  if (!object || !name) {
    return;
  }
  if (!AreObjectNamesEnabled()) {
    SetNameNow(object, name);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  SetNameNow(object, name);
  CountName(start);
}

void GetObjectNameStats(uint64_t& names_set, uint64_t& nanoseconds) {
  names_set = object_names_set.load(std::memory_order_relaxed);
  nanoseconds = object_names_nanoseconds.load(std::memory_order_relaxed);
}

void LogObjectNameStats(const char* when) {
  uint64_t names_set, nanoseconds;
  GetObjectNameStats(names_set, nanoseconds);
  REXLOG_INFO("Direct3D 12 object names {}: {} set in {:.3f} ms ({:.2f} us each){}",
              when ? when : "", names_set, double(nanoseconds) / 1e6,
              names_set ? double(nanoseconds) / 1e3 / double(names_set) : 0.0,
              AreObjectNamesEnabled() ? "" : " (names off)");
}

void CreateBufferRawSRV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                        ID3D12Resource* buffer, uint32_t size, uint64_t offset) {
  assert_false(size & (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT - 1));
  assert_false(offset & (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT - 1));
  D3D12_SHADER_RESOURCE_VIEW_DESC desc;
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Buffer.FirstElement = offset >> 2;
  desc.Buffer.NumElements = size >> 2;
  desc.Buffer.StructureByteStride = 0;
  desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
  device->CreateShaderResourceView(buffer, &desc, handle);
}

void CreateBufferRawUAV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                        ID3D12Resource* buffer, uint32_t size, uint64_t offset) {
  assert_false(size & (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT - 1));
  assert_false(offset & (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT - 1));
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  desc.Buffer.FirstElement = offset >> 2;
  desc.Buffer.NumElements = size >> 2;
  desc.Buffer.StructureByteStride = 0;
  desc.Buffer.CounterOffsetInBytes = 0;
  desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  device->CreateUnorderedAccessView(buffer, nullptr, &desc, handle);
}

void CreateBufferTypedSRV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                          ID3D12Resource* buffer, DXGI_FORMAT format, uint32_t num_elements,
                          uint64_t first_element) {
  D3D12_SHADER_RESOURCE_VIEW_DESC desc;
  desc.Format = format;
  desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Buffer.FirstElement = first_element;
  desc.Buffer.NumElements = num_elements;
  desc.Buffer.StructureByteStride = 0;
  desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
  device->CreateShaderResourceView(buffer, &desc, handle);
}

void CreateBufferTypedUAV(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE handle,
                          ID3D12Resource* buffer, DXGI_FORMAT format, uint32_t num_elements,
                          uint64_t first_element) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
  desc.Format = format;
  desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  desc.Buffer.FirstElement = first_element;
  desc.Buffer.NumElements = num_elements;
  desc.Buffer.StructureByteStride = 0;
  desc.Buffer.CounterOffsetInBytes = 0;
  desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
  device->CreateUnorderedAccessView(buffer, nullptr, &desc, handle);
}

}  // namespace util
}  // namespace rex::ui::d3d12
