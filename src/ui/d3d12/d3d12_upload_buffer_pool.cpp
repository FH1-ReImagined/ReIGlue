/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/logging.h>
#include <rex/math.h>
#include <rex/ui/d3d12/d3d12_upload_buffer_pool.h>
#include <rex/ui/d3d12/d3d12_util.h>
#include <rex/ui/d3d12/fh1_constant_pages.h>

namespace rex::ui::d3d12 {

// Align to D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT not to waste any space if
// it's smaller (the size of the heap backing the buffer will be aligned to
// D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT anyway).
D3D12UploadBufferPool::D3D12UploadBufferPool(const D3D12Provider& provider, size_t page_size,
                                             const char* name, size_t tail_bytes)
    : GraphicsUploadBufferPool(
          rex::align(page_size, size_t(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT))),
      provider_(provider),
      name_(name ? name : "upload"),
      tail_bytes_(tail_bytes) {}

// ReIGlue 1530 (FH1 #1093): the tail is in the buffer, never handed out (the base class hands out
// page_size_ bytes of each page); with no tail, page_size_ (already aligned).
size_t D3D12UploadBufferPool::page_buffer_size() const {
  return size_t(fh1_constant_pages::PageBufferBytes(page_size_, tail_bytes_,
                                                    D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT));
}

uint8_t* D3D12UploadBufferPool::Request(uint64_t submission_index, size_t size, size_t alignment,
                                        ID3D12Resource** buffer_out, size_t* offset_out,
                                        D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out) {
  size_t offset;
  const D3D12Page* page = static_cast<const D3D12Page*>(
      GraphicsUploadBufferPool::Request(submission_index, size, alignment, offset));
  if (!page) {
    return nullptr;
  }
  if (buffer_out) {
    *buffer_out = page->buffer_.Get();
  }
  if (offset_out) {
    *offset_out = offset;
  }
  if (gpu_address_out) {
    *gpu_address_out = page->gpu_address_ + offset;
  }
  return reinterpret_cast<uint8_t*>(page->mapping_) + offset;
}

uint8_t* D3D12UploadBufferPool::RequestPartial(uint64_t submission_index, size_t size,
                                               size_t alignment, ID3D12Resource** buffer_out,
                                               size_t* offset_out, size_t* size_out,
                                               D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out) {
  size_t offset, size_obtained;
  const D3D12Page* page = static_cast<const D3D12Page*>(GraphicsUploadBufferPool::RequestPartial(
      submission_index, size, alignment, offset, size_obtained));
  if (!page) {
    return nullptr;
  }
  if (buffer_out) {
    *buffer_out = page->buffer_.Get();
  }
  if (offset_out) {
    *offset_out = offset;
  }
  if (size_out) {
    *size_out = size_obtained;
  }
  if (gpu_address_out) {
    *gpu_address_out = page->gpu_address_ + offset;
  }
  return reinterpret_cast<uint8_t*>(page->mapping_) + offset;
}

std::vector<D3D12UploadBufferPool::PageAddress> D3D12UploadBufferPool::GetPageGpuAddresses() const {
  std::vector<PageAddress> addresses;
  for (const Page* list :
       {static_cast<const Page*>(writable_first_), static_cast<const Page*>(submitted_first_)}) {
    for (const Page* page = list; page; page = page->next_) {
      const D3D12Page* d3d12_page = static_cast<const D3D12Page*>(page);
      addresses.push_back({d3d12_page->gpu_address_, d3d12_page->index_});
    }
  }
  return addresses;
}

GraphicsUploadBufferPool::Page* D3D12UploadBufferPool::CreatePageImplementation() {
  // 1530: page_size_ bytes handed out and the tail after them (none by default).
  const size_t buffer_size = page_buffer_size();
  D3D12_RESOURCE_DESC buffer_desc;
  util::FillBufferResourceDesc(buffer_desc, buffer_size, D3D12_RESOURCE_FLAG_NONE);
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  if (FAILED(provider_.GetDevice()->CreateCommittedResource(
          &util::kHeapPropertiesUpload, provider_.GetHeapFlagCreateNotZeroed(), &buffer_desc,
          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer)))) {
    REXLOG_ERROR("Failed to create a D3D upload buffer with {} bytes", buffer_size);
    return nullptr;
  }
  // FH1 (#1093): "constants upload page 3 1024K" (the buffer's size, with any tail).
  const uint32_t page_index = pages_created_++;
  const util::ObjectNameScope scope;
  if (scope.on()) {
    scope.Set(buffer.Get(), object_names::PoolPageName(name_, page_index, buffer_size).c_str());
  }
  D3D12_RANGE read_range;
  read_range.Begin = 0;
  read_range.End = 0;
  void* mapping;
  if (FAILED(buffer->Map(0, &read_range, &mapping))) {
    REXLOG_ERROR("Failed to map a D3D upload buffer with {} bytes", buffer_size);
    buffer->Release();
    return nullptr;
  }
  // Unmapping will be done implicitly when the resource is destroyed.
  return new D3D12Page(buffer.Get(), mapping, page_index);
}

D3D12UploadBufferPool::D3D12Page::D3D12Page(ID3D12Resource* buffer, void* mapping, uint32_t index)
    : buffer_(buffer), mapping_(mapping), index_(index) {
  gpu_address_ = buffer_->GetGPUVirtualAddress();
}

}  // namespace rex::ui::d3d12
