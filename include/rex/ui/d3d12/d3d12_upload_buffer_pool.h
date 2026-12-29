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
  // tail_bytes (ReIGlue 1530, FH1 #1093): each page's buffer is made this many bytes larger than
  // the page_size() bytes handed out (rounded up to the placement alignment), so every request has
  // at least tail_bytes of its own page's buffer after its end. 0: as before.
  D3D12UploadBufferPool(const D3D12Provider& provider, size_t page_size = kDefaultPageSize,
                        const char* name = nullptr, size_t tail_bytes = 0);

  uint8_t* Request(uint64_t submission_index, size_t size, size_t alignment,
                   ID3D12Resource** buffer_out, size_t* offset_out,
                   D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out);
  uint8_t* RequestPartial(uint64_t submission_index, size_t size, size_t alignment,
                          ID3D12Resource** buffer_out, size_t* offset_out, size_t* size_out,
                          D3D12_GPU_VIRTUAL_ADDRESS* gpu_address_out);

  // FH1 (#1093, ReIGlue 1450): every page the pool holds, for a device-lost report: its GPU address
  // as GetGPUVirtualAddress gives it (1530: may be sign-extended) and its creation number (the one
  // in its object name). Each is page_size() bytes handed out in a page_buffer_size() buffer. With
  // has_current_page(), the first one is the page being filled; without (a page filled up and no
  // new one could be made), all are earlier pages.
  struct PageAddress {
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address;
    uint32_t index;
  };
  std::vector<PageAddress> GetPageGpuAddresses() const;
  size_t page_size() const { return page_size_; }
  // 1530: the bytes of each page's buffer (page_size() with tail_bytes 0).
  size_t page_buffer_size() const;
  bool has_current_page() const { return writable_first_ != nullptr; }
  // Bytes used in the page being filled; meaningful only with has_current_page().
  size_t current_page_used() const { return current_page_used_; }

 protected:
  Page* CreatePageImplementation() override;

 private:
  struct D3D12Page : public Page {
    // Creates a reference to the buffer. It must not be unmapped until this
    // D3D12Page is deleted.
    D3D12Page(ID3D12Resource* buffer, void* mapping, uint32_t index);
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer_;
    void* mapping_;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address_;
    uint32_t index_;
  };

  const D3D12Provider& provider_;
  const char* name_;
  size_t tail_bytes_;
  uint32_t pages_created_ = 0;
};

}  // namespace rex::ui::d3d12
