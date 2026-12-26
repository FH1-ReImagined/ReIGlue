#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>

namespace rex::graphics::vulkan {

// ReIGlue 1270 (spirv_specialize_texture_signs): the specialized pipelines of
// VulkanPipelineCache, by key (the description and the bound textures' signs), with two bounds.
// A draw whose combination is refused at either one uses the description's own (generic)
// pipeline, the one it uses with the switch off: it never waits, and is never skipped.
//
// - At most `max_retained` entries are kept (built, being built or failed), kMaxRetained by
//   default. None is evicted before shutdown: the creation queue and the draws' pipeline handles
//   point at the entries, and an evicted combination drawn again would be built again, in a loop
//   with another one. A new combination at this limit is refused for the rest of the session.
// - At most `max_in_flight` of them are queued or being built, kMaxInFlight by default. A new
//   combination over this limit is not kept, so a later draw with it queues it once the queue has
//   room: a burst of new combinations (a new area, a load) is built a few at a time, and none is
//   lost for the session.
//
// Use runs on the command processor thread (the only one that reads or changes the map);
// Finished on any thread (the specialization thread); the counts are read on either.
template <typename Key, typename Entry, typename Hasher>
class SpecializedPipelineSet {
 public:
  // Kept: measured sessions on an RX 9060 XT (title, free roam, a race start; ReIGlue #95)
  // built 320 (cold), 384 and about 370, about 1.05 for each description with one. 1024 is
  // more than 2.5 times the most counted, so a session like those never reaches it, and caps
  // the pipelines the switch adds at about 2.4 times the generic ones of such a session (430).
  static constexpr uint32_t kMaxRetained = 1024;
  // Queued or being built: a cold build took about 9 ms of driver time there, so at most about
  // 0.15 s of work waits on the one specialization thread; the creation threads of the generic
  // pipelines have their own queue and are not behind it.
  static constexpr uint32_t kMaxInFlight = 16;

  enum class Outcome {
    kBuilt,            // Known and built: the draw uses it.
    kPending,          // Known, still being built or failed: the generic pipeline draws.
    kQueued,           // New, kept and queued: the generic pipeline draws until it is built.
    kNotQueued,        // New and kept, but could not be queued (counted as failed): generic.
    kRefusedRetained,  // New, at the kept limit, refused for the session: generic.
    kRefusedInFlight,  // New, at the in-flight limit, not kept (later draws retry): generic.
  };
  struct Result {
    // The specialized pipeline to draw with; nullptr: the description's own pipeline.
    Entry* draw_with = nullptr;
    Outcome outcome = Outcome::kPending;
  };
  struct Counts {
    uint32_t retained = 0;
    uint32_t in_flight = 0;
    uint32_t built = 0;
    uint32_t failed = 0;
    // Draws with a new combination refused at each limit (not distinct combinations: those are
    // not kept).
    uint64_t refused_retained = 0;
    uint64_t refused_in_flight = 0;
  };

  explicit SpecializedPipelineSet(uint32_t max_retained = kMaxRetained,
                                  uint32_t max_in_flight = kMaxInFlight)
      : max_retained_(max_retained), max_in_flight_(max_in_flight) {}

  uint32_t max_retained() const { return max_retained_; }
  uint32_t max_in_flight() const { return max_in_flight_; }

  // Command processor thread. The entry for `key` if `is_built(entry)`. A new key within both
  // limits gets the entry `make_entry()` returns (a std::unique_ptr<Entry>), kept, and passed to
  // `queue(entry)`, which returns whether it was queued for building; Finished must then be
  // called once for it when its build ends. If it was not queued it counts as failed at once
  // (and stays, so it is not retried at every draw).
  template <typename MakeEntry, typename Queue, typename IsBuilt>
  Result Use(const Key& key, MakeEntry&& make_entry, Queue&& queue, IsBuilt&& is_built) {
    auto it = entries_.find(key);
    if (it != entries_.end()) {
      Entry* entry = it->second.get();
      return is_built(*entry) ? Result{entry, Outcome::kBuilt} : Result{nullptr, Outcome::kPending};
    }
    if (entries_.size() >= max_retained_) {
      refused_retained_.fetch_add(1, std::memory_order_relaxed);
      return {nullptr, Outcome::kRefusedRetained};
    }
    // Only this thread adds to in_flight_, so this check cannot be passed by more than the limit.
    if (in_flight_.load(std::memory_order_acquire) >= max_in_flight_) {
      refused_in_flight_.fetch_add(1, std::memory_order_relaxed);
      return {nullptr, Outcome::kRefusedInFlight};
    }
    it = entries_.emplace(key, make_entry()).first;
    retained_.store(uint32_t(entries_.size()), std::memory_order_relaxed);
    in_flight_.fetch_add(1, std::memory_order_acq_rel);
    if (!queue(*it->second)) {
      Finished(false);
      return {nullptr, Outcome::kNotQueued};
    }
    return {nullptr, Outcome::kQueued};
  }

  // Any thread, once for each entry Use queued: its build ended, with a pipeline if `created`.
  void Finished(bool created) {
    (created ? built_ : failed_).fetch_add(1, std::memory_order_relaxed);
    in_flight_.fetch_sub(1, std::memory_order_acq_rel);
  }
  // At shutdown: `count` queued entries dropped without being built.
  void Dropped(uint32_t count) { in_flight_.fetch_sub(count, std::memory_order_acq_rel); }

  Counts GetCounts() const {
    Counts counts;
    counts.retained = retained_.load(std::memory_order_relaxed);
    counts.in_flight = in_flight_.load(std::memory_order_relaxed);
    counts.built = built_.load(std::memory_order_relaxed);
    counts.failed = failed_.load(std::memory_order_relaxed);
    counts.refused_retained = refused_retained_.load(std::memory_order_relaxed);
    counts.refused_in_flight = refused_in_flight_.load(std::memory_order_relaxed);
    return counts;
  }

  // Command processor thread (or once no other thread uses the set).
  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }
  template <typename Function>
  void ForEach(Function&& function) const {
    for (const auto& [key, entry] : entries_) {
      function(*entry);
    }
  }
  void Clear() {
    entries_.clear();
    retained_.store(0, std::memory_order_relaxed);
  }

 private:
  uint32_t max_retained_;
  uint32_t max_in_flight_;
  std::unordered_map<Key, std::unique_ptr<Entry>, Hasher> entries_;
  std::atomic<uint32_t> retained_{0};
  std::atomic<uint32_t> in_flight_{0};
  std::atomic<uint32_t> built_{0};
  std::atomic<uint32_t> failed_{0};
  std::atomic<uint64_t> refused_retained_{0};
  std::atomic<uint64_t> refused_in_flight_{0};
};

}  // namespace rex::graphics::vulkan
