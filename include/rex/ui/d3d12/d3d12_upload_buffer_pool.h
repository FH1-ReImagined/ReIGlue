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

#pragma once

#include <vector>

#include <rex/ui/d3d12/d3d12_provider.h>
#include <rex/ui/graphics_upload_buffer_pool.h>

namespace rex::ui::d3d12 {

class D3D12UploadBufferPool : public GraphicsUploadBufferPool {
 public:
  // name: the pool's name in its pages' object names (FH1 #1093), a string that outlives the pool.
  D3D12UploadBufferPool(const D3D12Provider& provider, size_t page_size = kDefaultPageSize,
                        const char* name = nullptr);

  uint8_t* Request(uint64_t submission_index, size_t size, size_t alignment,
                   ID3D12Resource** buffer_out, size_t* offset_out,
                   D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out);
  uint8_t* RequestPartial(uint64_t submission_index, size_t size, size_t alignment,
                          ID3D12Resource** buffer_out, size_t* offset_out, size_t* size_out,
                          D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out);

  // FH1 (#1093, ReIGlue 1450): the GPU address of every page the pool holds, each page_size()
  // bytes, for a device-lost report. With has_current_page(), the first one is the page being
  // filled; without (a page filled up and no new one could be made), all are earlier pages.
  std::vector<D3D12_GPU_VIRTUAL_ADDRESS> GetPageGpuAddresses() const;
  size_t page_size() const { return page_size_; }
  bool has_current_page() const { return writable_first_ != nullptr; }
  // Bytes used in the page being filled; meaningful only with has_current_page().
  size_t current_page_used() const { return current_page_used_; }

 protected:
  Page* CreatePageImplementation() override;

 private:
  struct D3D12Page : public Page {
    // Creates a reference to the buffer. It must not be unmapped until this
    // D3D12Page is deleted.
    D3D12Page(ID3D12Resource* buffer, void* mapping);
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_;
    void* mapping_;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address_;
  };

  const D3D12Provider& provider_;
  const char* name_;
  uint32_t pages_created_ = 0;
};

}  // namespace rex::ui::d3d12
