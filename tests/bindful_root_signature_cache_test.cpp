#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/d3d12/bindful_root_signature_cache.h>

#include <array>
#include <atomic>
#include <barrier>
#include <cassert>
#include <thread>

struct Signature {
  std::atomic<int> creations{0};
  int releases = 0;
  void Release() { ++releases; }
};

int main() {
  rex::graphics::d3d12::BindfulRootSignatureCache<Signature> cache;
  // The first driver call fails. The next request for this layout must be able to retry.
  assert(cache.GetOrCreate(0, []() -> Signature* { return nullptr; }) == nullptr);

  constexpr uint32_t kLayouts = 257;
  std::array<Signature, kLayouts> signatures;
  std::atomic<bool> creating{false};
  auto lookup = [&](uint32_t index) {
    auto* signature = cache.GetOrCreate(index, [&] {
      assert(!creating.exchange(true));
      ++signatures[index].creations;
      std::this_thread::yield();
      creating.store(false);
      return &signatures[index];
    });
    assert(signature == &signatures[index]);
  };

  // Race the processor and two workers on the same miss, then mix hits with map growth.
  std::barrier start(3);
  auto run = [&](uint32_t offset) {
    start.arrive_and_wait();
    lookup(0);
    for (uint32_t i = 0; i < kLayouts; ++i) {
      lookup((i + offset) % kLayouts);
      lookup(0);
    }
  };
  std::thread first(run, 85);
  std::thread second(run, 170);
  run(0);
  first.join();
  second.join();

  for (const auto& signature : signatures) {
    assert(signature.creations == 1 && signature.releases == 0);
  }
  cache.Clear();
  cache.Clear();
  for (const auto& signature : signatures) {
    assert(signature.releases == 1);
  }
}
