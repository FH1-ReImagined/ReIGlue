// 1320: exercise the same registry access as a game's capture hooks. No GPU.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/graphics/flags.h>

#include <cassert>
#include <thread>
#include <type_traits>

int main() {
  using namespace rex::cvar;
  static_assert(std::is_same_v<decltype(REXCVAR_GET(sync_pipeline_creation)), std::atomic_bool&>);
  static_assert(std::is_same_v<decltype(REXCVAR_GET(async_shader_compilation)), bool&>);
  const auto* flag = GetFlagInfo("sync_pipeline_creation");
  assert(flag && flag->type == FlagType::Boolean && flag->category == "GPU");
  assert(flag->lifecycle == Lifecycle::kHotReload && flag->default_value == "false");
  assert(!REXCVAR_GET(sync_pipeline_creation) && flag->getter() == "false");

  // The registry and the direct accessors must refer to the same storage.
  assert(flag->setter("yes") && REXCVAR_GET(sync_pipeline_creation));
  REXCVAR_SET(sync_pipeline_creation, false);
  assert(flag->getter() == "false");
  assert(SetFlagByName(flag->name, "1") && REXCVAR_GET(sync_pipeline_creation));
  ResetToDefault(flag->name);
  assert(!REXCVAR_GET(sync_pipeline_creation));

  // The reader must observe each transition. The acknowledgement lets the
  // writer proceed only after both read paths have seen the same value.
  std::atomic_bool observed{false};
  std::thread capture([&] {
    for (int i = 0; i < 1000; ++i) {
      bool hold = !(i & 1);
      assert(flag->setter(hold ? "true" : "false"));
      while (observed.load() != hold) {
        std::this_thread::yield();
      }
    }
  });
  for (int i = 0; i < 1000; ++i) {
    bool hold = !(i & 1);
    while (REXCVAR_GET(sync_pipeline_creation) != hold) {
      std::this_thread::yield();
    }
    assert(flag->getter() == (hold ? "true" : "false"));
    observed.store(hold);
  }
  capture.join();
}
