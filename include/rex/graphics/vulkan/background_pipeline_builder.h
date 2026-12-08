// ReIGlue 1280 (FH1 #1032): pipelines built on a thread of their own, never waited for.
//
// Get(key) is called by one thread (the GPU command processor's) for each use. It returns the
// pipeline once the worker has built it, and null until then (the caller uses its generic
// pipeline, whose output is the same), after a build failed (forever: a key is built once), and
// past the entry limit. Get never waits for a build: the worker holds the lock only to take a
// key from the queue and to hand back a result, never while building.
//
// Shutdown (also the destructor) stops the worker after the build it is in, joins it, drops the
// keys still queued and destroys every pipeline built. The caller must not use the pipelines
// from then on, and must keep what the build and destroy functions use alive until then.
//
// Following Pinyon Shift's worker for its specialized pass pipelines (ShiftGlue 5c819d0, Brandon
// G. Neri; see NOTICE); this class is written for ReIGlue.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rex::graphics::vulkan {

template <typename Key, typename Handle, typename KeyHasher>
class BackgroundPipelineBuilder {
 public:
  // Runs on the worker. Returns a null handle on failure.
  using BuildFunction = std::function<Handle(const Key& key)>;
  // Runs on the thread calling Shutdown, for each handle built.
  using DestroyFunction = std::function<void(Handle handle)>;
  // Runs on the worker before its first build (to name the thread).
  using StartFunction = std::function<void()>;

  struct Counts {
    // Keys queued, built, failed, and Get calls that returned a pipeline or null.
    uint64_t requested = 0;
    uint64_t built = 0;
    uint64_t failed = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
  };

  BackgroundPipelineBuilder(size_t max_entries, BuildFunction build, DestroyFunction destroy,
                            StartFunction start = nullptr)
      : max_entries_(max_entries),
        build_(std::move(build)),
        destroy_(std::move(destroy)),
        start_(std::move(start)) {}
  ~BackgroundPipelineBuilder() { Shutdown(); }

  BackgroundPipelineBuilder(const BackgroundPipelineBuilder&) = delete;
  BackgroundPipelineBuilder& operator=(const BackgroundPipelineBuilder&) = delete;

  Handle Get(const Key& key) {
    TakeResults();
    auto it = entries_.find(key);
    if (it != entries_.end()) {
      if (it->second.state == State::kReady) {
        ++counts_.hits;
        return it->second.handle;
      }
      ++counts_.misses;
      return Handle();
    }
    ++counts_.misses;
    if (shut_down_ || entries_.size() >= max_entries_) {
      return Handle();
    }
    entries_.emplace(key, Entry());
    ++counts_.requested;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      queue_.push_back(key);
      if (!worker_.joinable()) {
        worker_ = std::thread([this]() { WorkerMain(); });
      }
    }
    wake_.notify_one();
    return Handle();
  }

  // Whether no key is queued or being built (for logs and tests; takes finished results).
  bool Idle() {
    TakeResults();
    for (const auto& entry : entries_) {
      if (entry.second.state == State::kQueued)
        return false;
    }
    return true;
  }

  const Counts& counts() const { return counts_; }
  size_t size() const { return entries_.size(); }

  void Shutdown() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
      queue_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
    shut_down_ = true;
    TakeResults();
    for (auto& entry : entries_) {
      if (entry.second.state == State::kReady && destroy_) {
        destroy_(entry.second.handle);
      }
      entry.second.state = State::kFailed;
      entry.second.handle = Handle();
    }
  }

 private:
  enum class State { kQueued, kReady, kFailed };
  struct Entry {
    State state = State::kQueued;
    Handle handle = Handle();
  };

  void TakeResults() {
    std::vector<std::pair<Key, Handle>> results;
    {
      // try_lock: never wait for the worker, which holds the lock only for a moment anyway.
      std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
      if (!lock.owns_lock() || results_.empty()) {
        return;
      }
      results.swap(results_);
    }
    for (auto& [key, handle] : results) {
      auto it = entries_.find(key);
      if (it == entries_.end()) {
        if (handle && destroy_)
          destroy_(handle);
        continue;
      }
      if (handle) {
        it->second.state = State::kReady;
        it->second.handle = handle;
        ++counts_.built;
      } else {
        it->second.state = State::kFailed;
        ++counts_.failed;
      }
    }
  }

  void WorkerMain() {
    if (start_) {
      start_();
    }
    for (;;) {
      Key key;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this]() { return stop_ || !queue_.empty(); });
        if (stop_) {
          return;
        }
        key = queue_.front();
        queue_.pop_front();
      }
      Handle handle = build_(key);
      std::lock_guard<std::mutex> lock(mutex_);
      results_.emplace_back(key, handle);
    }
  }

  const size_t max_entries_;
  BuildFunction build_;
  DestroyFunction destroy_;
  StartFunction start_;

  // Owned by the thread calling Get.
  std::unordered_map<Key, Entry, KeyHasher> entries_;
  Counts counts_;
  bool shut_down_ = false;

  // Shared with the worker.
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Key> queue_;
  std::vector<std::pair<Key, Handle>> results_;
  bool stop_ = false;
  std::thread worker_;
};

}  // namespace rex::graphics::vulkan
