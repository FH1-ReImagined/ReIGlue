// The bounds of spirv_specialize_texture_signs' specialized pipelines (1270, review):
// SpecializedPipelineSet keeps at most so many, has at most so many queued or being built, and
// a draw refused at either limit keeps the description's own (generic) pipeline. No GPU.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/vulkan/specialized_pipeline_set.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using rex::graphics::vulkan::SpecializedPipelineSet;

namespace {

// A pipeline handle: 0 is the generic pipeline, others specialized ones.
struct Entry {
  int pipeline = 0;
  bool done = false;
};
struct Hasher {
  size_t operator()(uint32_t key) const { return size_t(key) * 0x9E3779B97F4A7C15ull; }
};
using Set = SpecializedPipelineSet<uint32_t, Entry, Hasher>;
using Outcome = Set::Outcome;

constexpr int kGeneric = 0;

// What VulkanPipelineCache::UseSpecializedPipeline does with a draw: the pipeline the draw uses.
// `made` and `queued` record the entries made and queued.
struct Draws {
  explicit Draws(Set& set_in) : set(set_in) {}
  Set& set;
  std::vector<Entry*> queued;
  int made = 0;
  bool queue_works = true;
  Outcome last = Outcome::kPending;

  int Draw(uint32_t key) {
    int pipeline = kGeneric;  // ConfigureGenericPipeline's.
    const Set::Result result = set.Use(
        key,
        [this]() {
          ++made;
          return std::make_unique<Entry>();
        },
        [this](Entry& entry) {
          if (!queue_works) {
            entry.done = true;
            return false;
          }
          queued.push_back(&entry);
          return true;
        },
        [](const Entry& entry) { return entry.done && entry.pipeline != 0; });
    last = result.outcome;
    if (result.draw_with) {
      pipeline = result.draw_with->pipeline;
    }
    return pipeline;
  }
  // The specialization thread builds the oldest queued one.
  void Build(int pipeline) {
    Entry* entry = queued.front();
    queued.erase(queued.begin());
    entry->pipeline = pipeline;
    entry->done = true;
    set.Finished(pipeline != 0);
  }
};

void CheckCounts(const Set& set, uint32_t retained, uint32_t in_flight, uint32_t built,
                 uint32_t failed, uint64_t refused_retained, uint64_t refused_in_flight) {
  const Set::Counts c = set.GetCounts();
  assert(c.retained == retained);
  assert(c.in_flight == in_flight);
  assert(c.built == built);
  assert(c.failed == failed);
  assert(c.refused_retained == refused_retained);
  assert(c.refused_in_flight == refused_in_flight);
  assert(set.size() == retained);
}

}  // namespace

int main() {
  // The defaults, as the pull request states them.
  static_assert(Set::kMaxRetained == 1024 && Set::kMaxInFlight == 16);
  {
    Set set;
    assert(set.max_retained() == 1024 && set.max_in_flight() == 16);
  }

  // Switch off: ConfigurePipeline never calls Use (SpecializesTextureSigns is false for the
  // default modification, checked in shader_switches_test), so the set stays empty and nothing
  // is built, queued or counted.
  {
    Set set;
    assert(set.empty());
    CheckCounts(set, 0, 0, 0, 0, 0, 0);
    int visited = 0;
    set.ForEach([&visited](const Entry&) { ++visited; });
    assert(visited == 0);
  }

  // A new combination is queued and the generic pipeline draws until it is built; then the
  // specialized one draws; a failed one keeps the generic pipeline and is not queued again.
  {
    Set set(8, 4);
    Draws d{set};
    assert(d.Draw(1) == kGeneric && d.last == Outcome::kQueued);
    assert(d.Draw(1) == kGeneric && d.last == Outcome::kPending);
    assert(d.made == 1 && d.queued.size() == 1);
    CheckCounts(set, 1, 1, 0, 0, 0, 0);
    d.Build(101);
    assert(d.Draw(1) == 101 && d.last == Outcome::kBuilt);
    CheckCounts(set, 1, 0, 1, 0, 0, 0);
    assert(d.Draw(2) == kGeneric && d.last == Outcome::kQueued);
    d.Build(0);  // Failed.
    assert(d.Draw(2) == kGeneric && d.last == Outcome::kPending);
    assert(d.made == 2 && d.queued.empty());
    CheckCounts(set, 2, 0, 1, 1, 0, 0);
    // Not queued (no creation arguments, no thread): kept as failed, not retried.
    d.queue_works = false;
    assert(d.Draw(3) == kGeneric && d.last == Outcome::kNotQueued);
    assert(d.Draw(3) == kGeneric && d.last == Outcome::kPending);
    assert(d.made == 3);
    CheckCounts(set, 3, 0, 1, 2, 0, 0);
  }

  // The queue limit: a burst of new combinations queues at most max_in_flight; the others draw
  // with the generic pipeline, are not kept, and are queued by a later draw once there is room.
  {
    Set set(100, 4);
    Draws d{set};
    for (uint32_t key = 1; key <= 10; ++key) {
      assert(d.Draw(key) == kGeneric);
      assert(d.last == (key <= 4 ? Outcome::kQueued : Outcome::kRefusedInFlight));
    }
    assert(d.made == 4 && d.queued.size() == 4);
    CheckCounts(set, 4, 4, 0, 0, 0, 6);
    // Again: the four queued ones are pending, the six others refused again.
    for (uint32_t key = 1; key <= 10; ++key) {
      assert(d.Draw(key) == kGeneric);
    }
    CheckCounts(set, 4, 4, 0, 0, 0, 12);
    // One built: one place, which the next new combination takes.
    d.Build(201);
    assert(d.Draw(1) == 201);
    assert(d.Draw(5) == kGeneric && d.last == Outcome::kQueued);
    assert(d.Draw(6) == kGeneric && d.last == Outcome::kRefusedInFlight);
    CheckCounts(set, 5, 4, 1, 0, 0, 13);
    // All built in time: every combination of the burst gets its pipeline.
    while (!d.queued.empty()) {
      d.Build(300 + int(d.queued.size()));
      for (uint32_t key = 1; key <= 10; ++key) {
        d.Draw(key);
      }
    }
    for (uint32_t key = 1; key <= 10; ++key) {
      assert(d.Draw(key) != kGeneric && d.last == Outcome::kBuilt);
    }
    assert(d.made == 10);
    assert(set.GetCounts().in_flight == 0 && set.GetCounts().built == 10);
  }

  // The kept limit: once max_retained are kept, a new combination is refused for the session,
  // also once nothing is in flight; the kept ones still draw specialized.
  {
    Set set(5, 3);
    Draws d{set};
    for (uint32_t key = 1; key <= 5; ++key) {
      d.Draw(key);
      d.Build(400 + int(key));
    }
    CheckCounts(set, 5, 0, 5, 0, 0, 0);
    for (int round = 0; round < 3; ++round) {
      assert(d.Draw(6) == kGeneric && d.last == Outcome::kRefusedRetained);
      assert(d.Draw(7) == kGeneric && d.last == Outcome::kRefusedRetained);
    }
    assert(d.made == 5 && d.queued.empty());
    CheckCounts(set, 5, 0, 5, 0, 6, 0);
    for (uint32_t key = 1; key <= 5; ++key) {
      assert(d.Draw(key) == 400 + int(key));
    }
    // Failed ones count as kept: they are entries too.
    Set failing(2, 2);
    Draws f{failing};
    f.queue_works = false;
    f.Draw(1);
    f.Draw(2);
    assert(f.Draw(3) == kGeneric && f.last == Outcome::kRefusedRetained);
    CheckCounts(failing, 2, 0, 0, 2, 1, 0);
  }

  // Both limits at once: the kept limit is checked first, so a refused draw counts once.
  {
    Set set(2, 2);
    Draws d{set};
    d.Draw(1);
    d.Draw(2);
    assert(d.Draw(3) == kGeneric && d.last == Outcome::kRefusedRetained);
    CheckCounts(set, 2, 2, 0, 0, 1, 0);
  }

  // At shutdown the queued ones are dropped unbuilt; every kept entry is visited for its
  // pipeline to be destroyed, then the set is empty.
  {
    Set set(10, 10);
    Draws d{set};
    for (uint32_t key = 1; key <= 4; ++key) {
      d.Draw(key);
    }
    d.Build(501);
    set.Dropped(uint32_t(d.queued.size()));
    CheckCounts(set, 4, 0, 1, 0, 0, 0);
    int visited = 0, with_pipeline = 0;
    set.ForEach([&](const Entry& entry) {
      ++visited;
      with_pipeline += entry.pipeline != 0;
    });
    assert(visited == 4 && with_pipeline == 1);
    set.Clear();
    assert(set.empty() && set.GetCounts().retained == 0);
  }

  // Builds end on another thread while the command processor draws: in flight never exceeds the
  // limit, and the counts add up.
  {
    constexpr uint32_t kKeys = 2000;
    Set set(1500, 8);
    std::vector<Entry*> handoff;
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> max_seen{0};
    std::mutex lock;
    std::thread builder([&] {
      while (!stop.load()) {
        Entry* entry = nullptr;
        {
          std::lock_guard<std::mutex> guard(lock);
          if (!handoff.empty()) {
            entry = handoff.back();
            handoff.pop_back();
          }
        }
        if (entry) {
          entry->pipeline = 1;
          // The pipeline cache sets `done` (atomic there) before Finished; the test reads it
          // only after the thread has stopped.
          set.Finished(true);
        } else {
          std::this_thread::yield();
        }
      }
    });
    // Until the kept limit is reached (the builder thread's pace decides how many rounds).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (set.GetCounts().retained < 1500 && std::chrono::steady_clock::now() < deadline) {
      for (uint32_t key = 0; key < kKeys; ++key) {
        set.Use(
            key, []() { return std::make_unique<Entry>(); },
            [&](Entry& entry) {
              std::lock_guard<std::mutex> guard(lock);
              handoff.push_back(&entry);
              return true;
            },
            [](const Entry&) { return false; });
        const uint32_t in_flight = set.GetCounts().in_flight;
        if (in_flight > max_seen.load()) {
          max_seen.store(in_flight);
        }
      }
      std::this_thread::yield();
    }
    while (set.GetCounts().in_flight) {
      std::this_thread::yield();
    }
    stop.store(true);
    builder.join();
    const Set::Counts c = set.GetCounts();
    assert(max_seen.load() <= 8);
    assert(c.retained == 1500 && set.size() == 1500);
    assert(c.built == 1500 && c.failed == 0 && c.in_flight == 0);
    assert(c.refused_retained > 0 && c.refused_in_flight > 0);
  }

  std::printf("specialized pipeline set: all checks passed\n");
  return 0;
}
