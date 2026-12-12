// FH1 (1320): the guest sets a capture hold and a timer clears it, both through
// FlagEntry::setter. Both backends read it directly on the GPU thread. Use one
// atomic for both access paths and keep the usual Boolean parser and defaults.
#include <rex/graphics/flags.h>

std::atomic_bool& FLAGS_sync_pipeline_creation_storage_() {
  static std::atomic_bool hold{false};
  return hold;
}

static const rex::cvar::FlagRegistrar sync_pipeline_creation_flag({
    .name = "sync_pipeline_creation",
    .type = rex::cvar::FlagType::Boolean,
    .category = "GPU",
    .description = "While set, draws wait for their real pipeline (created at once, or waited "
                   "for when it is queued) instead of being skipped with a placeholder, "
                   "whatever async_shader_compilation says. A game sets it around a render that "
                   "is made once and read back (a car's picture), which would otherwise lose "
                   "the skipped draws for good.",
    .setter =
        [](std::string_view value) {
          REXCVAR_SET(sync_pipeline_creation, rex::string::from_string<bool>(value, false));
          return true;
        },
    .getter = [] { return REXCVAR_GET(sync_pipeline_creation) ? "true" : "false"; },
    .command_callback = [](std::string_view) {},
    .lifecycle = rex::cvar::Lifecycle::kHotReload,
    .constraints = {},
    .default_value = "false",
});
