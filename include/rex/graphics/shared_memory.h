#pragma once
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

#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

#include <rex/memory.h>
#include <rex/thread/mutex.h>

namespace rex::graphics {

// Manages memory for unconverted textures, resolve targets, vertex and index
// buffers that can be accessed from shaders with Xenon physical addresses, with
// system page size granularity.
class SharedMemory {
 public:
  static constexpr uint32_t kBufferSizeLog2 = 29;
  static constexpr uint32_t kBufferSize = 1 << kBufferSizeLog2;

  // Patch 0396: while VR true stereo's right eye repeats the frame's main view, requests upload
  // nothing: the GPU copy keeps what the left eye's pass read, even if the CPU has written the
  // memory since (it may already reuse what the left eye's pass was done with).
  void Fh1SetKeepUploaded(bool keep) {
    fh1_keep_uploaded_ = keep;
    fh1_replay_writes_.clear();
  }
  bool fh1_keep_uploaded() const { return fh1_keep_uploaded_; }
  // What the GPU wrote (resolves, memory export) since the right eye's pass began: the only
  // memory a texture is loaded again from in that pass. The rest keeps what the left eye's pass
  // drew with, though the frame may have reused it since (the sun's shadow maps' memory holds
  // the shadow mask and post-processing later in the frame).
  bool Fh1WrittenInReplay(uint32_t start, uint32_t length) const {
    for (const auto& range : fh1_replay_writes_) {
      if (start < range.first + range.second && range.first < start + length) return true;
    }
    return false;
  }
  // The left eye's pass's uploads, with the data the CPU had written then, at their place in
  // the command processor's log (its size in words when the upload was made): the right eye's
  // pass repeats them in order, so a buffer the frame refills (a ring of per-object data) holds
  // for each draw what it held for that draw in the left eye's pass.
  struct Fh1Upload {
    size_t position;
    uint32_t start, length;
    size_t data_offset;
  };
  void Fh1StartUploadLog(const std::vector<uint32_t>* position_source) {
    fh1_upload_position_source_ = position_source;
    fh1_uploads_.clear();
    fh1_upload_data_.clear();
    fh1_upload_log_overflow_ = false;
  }
  void Fh1StopUploadLog() { fh1_upload_position_source_ = nullptr; }
  const std::vector<Fh1Upload>& fh1_uploads() const { return fh1_uploads_; }
  const uint8_t* fh1_upload_data() const { return fh1_upload_data_.data(); }
  size_t fh1_upload_bytes() const { return fh1_upload_data_.size(); }
  bool fh1_upload_log_overflow() const { return fh1_upload_log_overflow_; }
  // Copies `data` into the GPU copy of guest memory at `start` without changing what is valid.
  virtual bool Fh1UploadData(uint32_t start, const uint8_t* data, uint32_t length) {
    (void)start, (void)data, (void)length;
    return false;
  }

  virtual ~SharedMemory();
  // Call in the implementation-specific ClearCache.
  virtual void ClearCache();
  void SetSystemPageBlocksValidWithGpuDataWritten();
  void InvalidateAllPages();

  typedef void (*GlobalWatchCallback)(const std::unique_lock<std::recursive_mutex>& global_lock,
                                      void* context, uint32_t address_first, uint32_t address_last,
                                      bool invalidated_by_gpu);
  typedef void* GlobalWatchHandle;
  // Registers a callback invoked when something is invalidated in the GPU
  // memory copy by the CPU or (if triggered explicitly - such as by a resolve)
  // by the GPU. It will be fired for writes to pages previously requested, but
  // may also be fired regardless of whether it was used by GPU emulation - for
  // example, if the game changes protection level of a memory range containing
  // the watched range.
  //
  // The callback is called within the global critical region.
  GlobalWatchHandle RegisterGlobalWatch(GlobalWatchCallback callback, void* callback_context);
  void UnregisterGlobalWatch(GlobalWatchHandle handle);
  typedef void (*WatchCallback)(const std::unique_lock<std::recursive_mutex>& global_lock,
                                void* context, void* data, uint64_t argument,
                                bool invalidated_by_gpu);
  typedef void* WatchHandle;
  // Registers a callback invoked when the specified memory range is invalidated
  // in the GPU memory copy by the CPU or (if triggered explicitly - such as by
  // a resolve) by the GPU. It will be fired for writes to pages previously
  // requested, but may also be fired regardless of whether it was used by GPU
  // emulation - for example, if the game changes protection level of a memory
  // range containing the watched range.
  //
  // Generally the context is the subsystem pointer (for example, the texture
  // cache), the data is the object (such as a texture), and the argument is
  // additional subsystem/object-specific data (such as whether the range
  // belongs to the base mip level or to the rest of the mips).
  //
  // Called with the global critical region locked. Do NOT watch or unwatch
  // ranges from within it! The watch for the callback is cancelled after the
  // callback - the handle becomes invalid.
  WatchHandle WatchMemoryRange(uint32_t start, uint32_t length, WatchCallback callback,
                               void* callback_context, void* callback_data,
                               uint64_t callback_argument);
  // Unregisters previously registered watched memory range. A watch that fires cancels itself, on
  // any thread that writes guest memory: hold the global critical region from reading the stored
  // handle to this call, and have the callback clear it.
  void UnwatchMemoryRange(WatchHandle handle);
  // ReIGlue 1820: how many times a watch was cancelled whose range was already free (a stale
  // handle; the cancel is skipped and the first one logged). 0 unless there is a bug.
  uint32_t stale_unwatch_count() {
    auto global_lock = global_critical_region_.Acquire();
    return stale_unwatch_count_;
  }

  // Checks if the range has been updated, uploads new data if needed and
  // ensures the host GPU memory backing the range are resident. Returns true if
  // the range has been fully updated and is usable.
  bool RequestRanges(const std::pair<uint32_t, uint32_t>* ranges, size_t count);
  bool RequestRange(uint32_t start, uint32_t length);
  // Returns whether every page in the range is currently valid in the host GPU
  // memory copy. Hold the global critical region if relying on this for state
  // transitions such as watch installation.
  bool IsRangeValid(uint32_t start, uint32_t length) const;
  // FH1 (#384, texture packs): whether a page of the range holds data the GPU wrote
  // (resolves) that the CPU has not overwritten since, and the guest data itself (big-endian).
  bool IsRangeGpuWritten(uint32_t start, uint32_t length);
  // FH1 (#536): whether every page of the range still holds what the GPU wrote (no CPU write
  // since).
  bool IsRangeAllGpuWritten(uint32_t start, uint32_t length);
  const uint8_t* GuestData(uint32_t start) const {
    return memory_.TranslatePhysical<const uint8_t*>(start);
  }

  // Marks the range and, if not exact_range, potentially its surroundings
  // (to up to the first GPU-written page, as an access violation exception
  // count optimization) as modified by the CPU, also invalidating GPU-written
  // pages directly in the range.
  std::pair<uint32_t, uint32_t> MemoryInvalidationCallback(uint32_t physical_address_start,
                                                           uint32_t length, bool exact_range);

  // Marks the range as containing GPU-generated data (such as resolves),
  // triggering modification callbacks, making it valid (so pages are not
  // copied from the main memory until they're modified by the CPU) and
  // protecting it. Before writing anything from the GPU side, RequestRange must
  // be called, to make sure, if the GPU writes don't overwrite *everything* in
  // the pages they touch, the CPU data is properly loaded to the unmodified
  // regions in those pages.
  void RangeWrittenByGpu(uint32_t start, uint32_t length);

 protected:
  SharedMemory(memory::Memory& memory);
  // Call in implementation-specific initialization.
  void InitializeCommon();
  void InitializeSparseHostGpuMemory(uint32_t granularity_log2);
  // Call last in implementation-specific shutdown, also callable from the
  // destructor.
  void ShutdownCommon();

  // Sparse allocations are 4 MB, so not too many of them are allocated, but
  // also not to waste too much memory for padding (with 16 MB there's too
  // much).
  static constexpr uint32_t kHostGpuMemoryOptimalSparseAllocationLog2 = 22;
  static_assert(kHostGpuMemoryOptimalSparseAllocationLog2 <= kBufferSizeLog2);

  memory::Memory& memory() const { return memory_; }

  uint32_t page_size_log2() const { return page_size_log2_; }

  uint32_t host_gpu_memory_sparse_granularity_log2() const {
    return host_gpu_memory_sparse_granularity_log2_;
  }

  // Allocations in the host buffer are aligned the same way as in the guest
  // physical memory (for instance, if an allocation is 64 KB, it can represent
  // 0-64 KB, 64-128 KB, 128-192 KB in the guest memory, and so on, but not
  // something like 16-80 KB. This is assumed by the rules for texture data
  // access in the texture cache.
  virtual bool AllocateSparseHostGpuMemoryRange(uint32_t offset_allocations,
                                                uint32_t length_allocations);

  // Mark the memory range as updated and protect it.
  void MakeRangeValid(uint32_t start, uint32_t length, bool written_by_gpu);

  // Uploads a range of host pages - only called if host GPU sparse memory
  // allocation succeeded if needed. While uploading, MakeRangeValid must be
  // called for each successfully uploaded range as early as possible, before
  // the memcpy, to make sure invalidation that happened during the CPU -> GPU
  // memcpy isn't missed (upload_page_ranges is in pages because of this -
  // MakeRangeValid has page granularity). upload_page_ranges are sorted in
  // ascending address order, so front and back can be used to determine the
  // overall bounds of pages to be uploaded.
  virtual bool UploadRanges(
      const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges) = 0;

 private:
  memory::Memory& memory_;

  // Log2 of invalidation granularity (the system page size, but the dependency
  // on it is not hard - the access callback takes a range as an argument, and
  // touched pages of the buffer of this size will be invalidated).
  uint32_t page_size_log2_;
  bool fh1_keep_uploaded_ = false;  // patch 0396
  std::vector<std::pair<uint32_t, uint32_t>> fh1_replay_writes_;  // patch 0396
  const std::vector<uint32_t>* fh1_upload_position_source_ = nullptr;  // patch 0396
  std::vector<Fh1Upload> fh1_uploads_;
  std::vector<uint8_t> fh1_upload_data_;
  bool fh1_upload_log_overflow_ = false;

  bool EnsureHostGpuMemoryAllocated(uint32_t start, uint32_t length);
  uint32_t host_gpu_memory_sparse_granularity_log2_ = UINT32_MAX;
  std::vector<uint64_t> host_gpu_memory_sparse_allocated_;
  uint32_t host_gpu_memory_sparse_allocations_ = 0;
  uint32_t host_gpu_memory_sparse_used_bytes_ = 0;

  void* memory_invalidation_callback_handle_ = nullptr;
  void* memory_data_provider_handle_ = nullptr;

  // Ranges that need to be uploaded, generated by GetRangesToUpload (a
  // persistently allocated vector).
  std::vector<std::pair<uint32_t, uint32_t>> upload_ranges_;
  // RequestRanges' merged ranges, kept to reuse the allocation.
  std::vector<std::pair<uint32_t, uint32_t>> request_ranges_merged_;

  // Mutex between the guest memory subsystem and the command processor, to be
  // locked when checking or updating validity of pages/ranges and when firing
  // watches.
  rex::thread::global_critical_region global_critical_region_;

  // ***************************************************************************
  // Things below should be fully protected by global_critical_region.
  // ***************************************************************************

  // Pages whose contents in the buffer are in sync with guest memory.
  std::vector<uint64_t> system_page_flags_valid_;
  // Subset of valid pages containing data written by the GPU.
  std::vector<uint64_t> system_page_flags_valid_and_gpu_written_;
  uint32_t num_system_page_flags_ = 0;

  static std::pair<uint32_t, uint32_t> MemoryInvalidationCallbackThunk(
      void* context_ptr, uint32_t physical_address_start, uint32_t length, bool exact_range);

  struct GlobalWatch {
    GlobalWatchCallback callback;
    void* callback_context;
  };
  std::vector<GlobalWatch*> global_watches_;
  struct WatchNode;
  // Watched range placed by other GPU subsystems.
  struct WatchRange {
    union {
      WatchCallback callback;
      WatchRange* next_free;
    };
    void* callback_context;
    void* callback_data;
    uint64_t callback_argument;
    // Null while the range is on the free list (ReIGlue 1820): a watched range has at least one
    // node. Not in the union, so that it can be tested.
    WatchNode* node_first;
    uint32_t page_first;
    uint32_t page_last;
  };
  // Node for faster checking of watches when pages have been written to - all
  // 512 MB are split into smaller equally sized buckets, and then ranges are
  // linearly checked.
  struct WatchNode {
    union {
      struct {
        WatchRange* range;
        // Link to another node of this watched range in the next bucket.
        WatchNode* range_node_next;
        // Links to nodes belonging to other watched ranges in the bucket.
        WatchNode* bucket_node_previous;
        WatchNode* bucket_node_next;
        // FH1 (#45): the range's pages, so a write tests each node of a bucket without loading
        // its range (one cache line per node instead of two).
        uint32_t page_first;
        uint32_t page_last;
      };
      WatchNode* next_free;
    };
  };
  // FH1 (#45): the bucket size is gpu_memory_watch_bucket_log2 (bytes, log2; 22, 4 MB, was the
  // fixed size), the array sized for the smallest.
  static constexpr uint32_t kWatchBucketSizeLog2Min = 18;
  static constexpr uint32_t kWatchBucketSizeLog2Max = 22;
  static constexpr uint32_t kWatchBucketCount = 1 << (kBufferSizeLog2 - kWatchBucketSizeLog2Min);
  uint32_t watch_bucket_size_log2_ = kWatchBucketSizeLog2Max;
  WatchNode* watch_buckets_[kWatchBucketCount] = {};
  // Allocation from pools - taking new WatchRanges and WatchNodes from the free
  // list, and if there are none, creating a pool if the current one is fully
  // used, and linearly allocating from the current pool.
  static constexpr uint32_t kWatchRangePoolSize = 8192;
  static constexpr uint32_t kWatchNodePoolSize = 8192;
  std::vector<WatchRange*> watch_range_pools_;
  std::vector<WatchNode*> watch_node_pools_;
  uint32_t watch_range_current_pool_allocated_ = 0;
  uint32_t watch_node_current_pool_allocated_ = 0;
  WatchRange* watch_range_first_free_ = nullptr;
  WatchNode* watch_node_first_free_ = nullptr;
  uint32_t stale_unwatch_count_ = 0;
  // Triggers the watches (global and per-range), removing triggered range
  // watches.
  void FireWatches(uint32_t page_first, uint32_t page_last, bool invalidated_by_gpu);
  // Unlinks and frees the range and its nodes. Call this in the global critical
  // region. A range that is already free is left alone and reported.
  void UnlinkWatchRange(WatchRange* range);
};

}  // namespace rex::graphics
