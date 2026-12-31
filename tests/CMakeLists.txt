# ReXGlue Tests
# Test infrastructure for PPC instruction validation and unit tests

# Unit tests for core components
add_subdirectory(unit)
add_subdirectory(mnk-fast-taps)
add_subdirectory(dynlib-loaded-only)
# Host paths past Windows' MAX_PATH (1810, FH1 #1283); also builds on its own (long-paths-tests.yaml).
add_subdirectory(long-paths)

# Header-only FH1 raster policy: no game data, GPU, or runtime library needed.
add_executable(fh1_screen_raster_test fh1_screen_raster_test.cpp)
target_include_directories(fh1_screen_raster_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.screen_raster COMMAND fh1_screen_raster_test)

# FH1 (0650): the model list registry and its shadow compare, header only, on a fixture of FH1's
# converter (tests/fh1_native_list_fixture.h).
add_executable(fh1_native_list_test fh1_native_list_test.cpp)
target_include_directories(fh1_native_list_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.native_list COMMAND fh1_native_list_test)

# FH1 (0670): the pass ledger's pure parts and the register groups, header only.
add_executable(fh1_pass_ledger_test fh1_pass_ledger_test.cpp)
target_include_directories(fh1_pass_ledger_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.pass_ledger COMMAND fh1_pass_ledger_test)

# FH1 (1460, #607): the frame cost's thread timers and their minute line clause, header only.
add_executable(fh1_frame_cost_test fh1_frame_cost_test.cpp)
target_include_directories(fh1_frame_cost_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.frame_cost COMMAND fh1_frame_cost_test)

# FH1 (1440, #1085): the GPU profile's shared part (both renderers' sums, pass rows and CSV) on
# synthetic timestamps; it builds src/graphics/fh1_gpu_profile.cpp (its switches and log lines
# need the runtime).
add_executable(fh1_gpu_profile_test fh1_gpu_profile_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/fh1_gpu_profile.cpp)
target_include_directories(fh1_gpu_profile_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(fh1_gpu_profile_test PRIVATE rexruntime)
set_target_properties(fh1_gpu_profile_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME fh1.gpu_profile COMMAND fh1_gpu_profile_test)

# FH1 (1470, #607): the allocator of the record batches and the deferred command streams (it
# grows without writing the new elements), header only.
add_executable(uninitialized_allocator_test uninitialized_allocator_test.cpp)
target_include_directories(uninitialized_allocator_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME graphics.uninitialized_allocator COMMAND uninitialized_allocator_test)

# FH1 (0681): the picture-test aids' parts without the GPU, header only.
add_executable(fh1_test_aids_test fh1_test_aids_test.cpp)
target_include_directories(fh1_test_aids_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.test_aids COMMAND fh1_test_aids_test)

# FH1 (1550, #1233): FORZA_TEST_SHADOW_CEILING's rules and counts, header only.
add_executable(fh1_shadow_ceiling_test fh1_shadow_ceiling_test.cpp)
target_include_directories(fh1_shadow_ceiling_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.shadow_ceiling COMMAND fh1_shadow_ceiling_test)

# FH1 (1570, #1235): FORZA_TEST_A2M's values, offsets, lines and counts, header only.
add_executable(fh1_test_a2m_test fh1_test_a2m_test.cpp)
target_include_directories(fh1_test_a2m_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.test_a2m COMMAND fh1_test_a2m_test)

# FH1 (1600, #1235): FORZA_TEST_DXBC_SWITCH's values, hashes and lines, header only.
add_executable(fh1_test_dxbc_switch_test fh1_test_dxbc_switch_test.cpp)
add_test(NAME fh1.test_dxbc_switch COMMAND fh1_test_dxbc_switch_test)

# FH1 (1830, #1235, #1256): the DXBC control-flow form by card, setting and test aid, and its start
# line, header only.
add_executable(fh1_dxbc_form_test fh1_dxbc_form_test.cpp)
add_test(NAME fh1.dxbc_form COMMAND fh1_dxbc_form_test)

# FH1 (1200, #995): which occlusion query events end a query in a tiled frame, header only.
add_executable(occlusion_query_ends_test occlusion_query_ends_test.cpp)
target_include_directories(occlusion_query_ends_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME graphics.occlusion_query_ends COMMAND occlusion_query_ends_test)

# FH1 (1390, #1093): when a Direct3D 12 readback buffer that leaves its map may be released,
# header only.
add_executable(d3d12_readback_lifetime_test d3d12_readback_lifetime_test.cpp)
target_include_directories(d3d12_readback_lifetime_test PRIVATE ${PROJECT_SOURCE_DIR}/src/graphics/d3d12)
add_test(NAME d3d12.readback_lifetime COMMAND d3d12_readback_lifetime_test)

# FH1 (1540, #1229): which resolves Direct3D 12 copies back with readback_resolve = some, header
# only.
add_executable(d3d12_readback_repeat_test d3d12_readback_repeat_test.cpp)
target_include_directories(d3d12_readback_repeat_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME d3d12.readback_repeat COMMAND d3d12_readback_repeat_test)

# FH1 (1560, #1131): the draw limit per GPU submission (both renderers' rule), header only.
add_executable(fh1_submission_watch_test fh1_submission_watch_test.cpp)
target_include_directories(fh1_submission_watch_test PRIVATE ${PROJECT_SOURCE_DIR}/src/graphics/vulkan)
add_test(NAME fh1.submission_watch COMMAND fh1_submission_watch_test)

# FH1 (1350, #1131): the device-lost report's draws after the unfinished one and the driver's
# fault report in words, and taking VK_EXT_device_fault back out of the device creation, header
# only.
add_executable(device_lost_trail_test device_lost_trail_test.cpp)
target_include_directories(device_lost_trail_test PRIVATE ${PROJECT_SOURCE_DIR}/src/graphics/vulkan)
add_test(NAME vulkan.device_lost_trail COMMAND device_lost_trail_test)
add_executable(fh1_device_creation_test fh1_device_creation_test.cpp)
target_include_directories(fh1_device_creation_test PRIVATE ${PROJECT_SOURCE_DIR}/src/ui/vulkan)
add_test(NAME vulkan.fh1_device_creation COMMAND fh1_device_creation_test)

# FH1 (1380, #1093): the Direct3D 12 object names and the device-lost report's page fault lists,
# header only, no Windows headers (runs on every platform). The timeout catches a lost list cap.
add_executable(d3d12_object_names_test d3d12_object_names_test.cpp)
target_include_directories(d3d12_object_names_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME d3d12.object_names COMMAND d3d12_object_names_test)
set_tests_properties(d3d12.object_names PROPERTIES TIMEOUT 60)

# FH1 (1510, #1221): Direct3D's clear view on its 1x owner, the classifier's registers and
# vertices, header only.
add_executable(fh1_clear_view_test fh1_clear_view_test.cpp)
target_include_directories(fh1_clear_view_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.clear_view COMMAND fh1_clear_view_test)

# FH1 (1510, #1221, review): the shared parts with the plugin's own sources, no GPU: the
# pass-through position walk, the CPU's run of the vertex shader (Memory maps 4.5 GB: its own
# process), the render target cache's ownership query and Update's choice of the 1x key.
add_executable(fh1_clear_view_shared_test fh1_clear_view_shared_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/format/ucode.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/xenos.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/fh1_clear_view_shader.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/shader.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator_disasm.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/interpreter.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/util/draw_extent_estimator.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/util/draw.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/render_target/cache.cpp)
target_include_directories(fh1_clear_view_shared_test PRIVATE ${PROJECT_SOURCE_DIR}/include
    $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
target_compile_definitions(fh1_clear_view_shared_test PRIVATE
    $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS>)
target_link_libraries(fh1_clear_view_shared_test PRIVATE rexruntime)
target_compile_options(fh1_clear_view_shared_test PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS)
set_target_properties(fh1_clear_view_shared_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME fh1.clear_view_shared COMMAND fh1_clear_view_shared_test)

# FH1 (0690): the scene surface's scope, routing rule, resolve bands and switches, header only.
add_executable(fh1_scene_pass_test fh1_scene_pass_test.cpp)
target_include_directories(fh1_scene_pass_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.scene_pass COMMAND fh1_scene_pass_test)

# FH1 (0691): the game's scene marks, the contract of a granted scope, F2/F3, the re-arm and the
# feedback word, header only.
add_executable(fh1_scene_protocol_test fh1_scene_protocol_test.cpp)
target_include_directories(fh1_scene_protocol_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.scene_protocol COMMAND fh1_scene_protocol_test)

# FH1 (0690): the scene surface's band resolves against the game's recorded tile resolves, with
# the SDK's tiled address math (texture util and the format table it reads; lzcnt from math).
if(MSVC)
    set(FH1_SCENE_BAND_MATH ${PROJECT_SOURCE_DIR}/src/core/math_msvc.cpp)
else()
    set(FH1_SCENE_BAND_MATH ${PROJECT_SOURCE_DIR}/src/core/math_gcc.cpp)
endif()
add_executable(fh1_scene_band_test fh1_scene_band_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${FH1_SCENE_BAND_MATH})
target_include_directories(fh1_scene_band_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME fh1.scene_band COMMAND fh1_scene_band_test)

find_package(Threads REQUIRED)

# FH1 (1170, #980): why a library did not load (Windows error codes, dlerror), header only.
add_executable(dynlib_error_test dynlib_error_test.cpp)
target_include_directories(dynlib_error_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME core.dynlib_error COMMAND dynlib_error_test)

# FH1 (1170, #983): the log rate limiter, header only, with threads.
add_executable(log_rate_limit_test log_rate_limit_test.cpp)
target_include_directories(log_rate_limit_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(log_rate_limit_test PRIVATE Threads::Threads)
add_test(NAME core.log_rate_limit COMMAND log_rate_limit_test)

# FH1 (1190, #980): the filter that drops a repeated plugin load failure line, header only.
add_executable(log_repeat_filter_test log_repeat_filter_test.cpp)
target_include_directories(log_repeat_filter_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(log_repeat_filter_test PRIVATE Threads::Threads)
add_test(NAME core.log_repeat_filter COMMAND log_repeat_filter_test)

# FH1 (1170, #983): the host memory in a Vulkan allocation failure report: /proc/meminfo parsing
# and the text (header only), and the plugin's query on this machine.
add_executable(fh1_host_memory_test fh1_host_memory_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/vulkan/fh1_host_memory.cpp)
target_include_directories(fh1_host_memory_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME vulkan.fh1_host_memory COMMAND fh1_host_memory_test)

add_executable(pipeline_retirement_test pipeline_retirement_test.cpp)
target_include_directories(pipeline_retirement_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(pipeline_retirement_test PRIVATE Threads::Threads)
add_test(NAME vulkan.pipeline_retirement COMMAND pipeline_retirement_test)

# 1270 (review): the bounds of spirv_specialize_texture_signs' specialized pipelines (kept, and
# queued or being built), and the generic pipeline at either limit; header only, with threads.
add_executable(specialized_pipeline_set_test specialized_pipeline_set_test.cpp)
target_include_directories(specialized_pipeline_set_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(specialized_pipeline_set_test PRIVATE Threads::Threads)
add_test(NAME vulkan.specialized_pipeline_set COMMAND specialized_pipeline_set_test)

# 1290: the startup warm-up's progress lines (Direct3D 12's storage replay), header only, with
# threads.
add_executable(shader_warmup_progress_test shader_warmup_progress_test.cpp)
target_include_directories(shader_warmup_progress_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(shader_warmup_progress_test PRIVATE Threads::Threads)
add_test(NAME gpu.shader_warmup_progress COMMAND shader_warmup_progress_test)

# ReIGlue 1280: resolves into up-to-date textures, on the real TextureCache and SharedMemory with a
# backend that records its loads (no GPU). Its own process: Memory maps 4.5GB.
if(MSVC)
    set(RESOLVE_INTO_TEXTURES_MATH ${PROJECT_SOURCE_DIR}/src/core/math_msvc.cpp)
else()
    set(RESOLVE_INTO_TEXTURES_MATH ${PROJECT_SOURCE_DIR}/src/core/math_gcc.cpp)
endif()
add_executable(resolve_into_textures_test resolve_into_textures_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/cache.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack_format.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/shared_memory.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp)
target_include_directories(resolve_into_textures_test PRIVATE ${PROJECT_SOURCE_DIR}/include
    $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
target_compile_definitions(resolve_into_textures_test PRIVATE
    $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS>)
target_link_libraries(resolve_into_textures_test PRIVATE rexruntime xxHash::xxhash)
target_compile_options(resolve_into_textures_test PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS)
set_target_properties(resolve_into_textures_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME gpu.resolve_into_textures COMMAND resolve_into_textures_test)

# 1820: a texture destroyed while another thread's write fires its watch, and a watch cancelled
# twice, on the real TextureCache and SharedMemory (no GPU). Its own process: Memory maps 4.5GB.
add_executable(texture_watch_lock_test texture_watch_lock_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/cache.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack_format.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/shared_memory.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp)
target_include_directories(texture_watch_lock_test PRIVATE ${PROJECT_SOURCE_DIR}/include
    $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
target_compile_definitions(texture_watch_lock_test PRIVATE
    $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS>)
target_link_libraries(texture_watch_lock_test PRIVATE rexruntime xxHash::xxhash Threads::Threads)
target_compile_options(texture_watch_lock_test PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS)
set_target_properties(texture_watch_lock_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME gpu.texture_watch_lock COMMAND texture_watch_lock_test)
# Without the lock and the guard the free list becomes a loop and the test never ends:
# fail fast instead of holding the job.
set_tests_properties(gpu.texture_watch_lock PROPERTIES TIMEOUT 60)

# 1840: a 3D texture's 2D wrapper whose load fails, early or after its copy was recorded, on the real
# TextureCache and SharedMemory (no GPU). Its own process: Memory maps 4.5GB.
add_executable(wrapper_load_test wrapper_load_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/cache.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/pack_format.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/util.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/texture/info_formats.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/shared_memory.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp)
target_include_directories(wrapper_load_test PRIVATE ${PROJECT_SOURCE_DIR}/include
    $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
target_compile_definitions(wrapper_load_test PRIVATE
    $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS>)
target_link_libraries(wrapper_load_test PRIVATE rexruntime xxHash::xxhash)
target_compile_options(wrapper_load_test PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS)
set_target_properties(wrapper_load_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME gpu.wrapper_load COMMAND wrapper_load_test)

# PPC instruction tests (requires PPC toolchain)
add_subdirectory(ppc)

# linux_thread_cores: core lists, name matching and the auto layout, header only.
add_executable(thread_cores_test thread_cores_test.cpp)
target_include_directories(thread_cores_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME thread.cores COMMAND thread_cores_test)

add_executable(wheel_gear_transit_test wheel_gear_transit_test.cpp)
target_include_directories(wheel_gear_transit_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME input.wheel_gear_transit COMMAND wheel_gear_transit_test)

add_executable(wheel_rumble_pace_test wheel_rumble_pace_test.cpp)
target_include_directories(wheel_rumble_pace_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME input.wheel_rumble_pace COMMAND wheel_rumble_pace_test)

# The presenter's publish deferrer (#476, 0419): a fake presenter against the runtime, no GPU.
add_executable(presenter_publish_deferrer_test presenter_publish_deferrer_test.cpp)
target_include_directories(presenter_publish_deferrer_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(presenter_publish_deferrer_test PRIVATE rexruntime)
# Next to the runtime library, which Windows loads from the program's folder.
set_target_properties(presenter_publish_deferrer_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME ui.presenter_publish_deferrer COMMAND presenter_publish_deferrer_test)

# The log file's size limit (0421, FH1 #609): rolls over to <stem>.1<ext>, one roll kept.
add_executable(log_file_sink_test log_file_sink_test.cpp)
target_include_directories(log_file_sink_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(log_file_sink_test PRIVATE rexruntime)
set_target_properties(log_file_sink_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME core.log_file_sink COMMAND log_file_sink_test)

# InputSystem thread safety and unchanged device refresh (0425, FH1 #590, #420).
add_executable(input_system_concurrency_test input_system_concurrency_test.cpp)
target_include_directories(input_system_concurrency_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(input_system_concurrency_test PRIVATE rexruntime)
set_target_properties(input_system_concurrency_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME input.system_concurrency COMMAND input_system_concurrency_test)

# A window close handled inside SDL's event watcher against the keyboard and mouse driver's
# capture update (FH1 #1079): a fake app context whose wakeup waits like SDL_PushEvent. A
# deadlock fails after the wakeup's timeout instead of hanging.
add_executable(mnk_close_deadlock_test mnk_close_deadlock_test.cpp)
target_include_directories(mnk_close_deadlock_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(mnk_close_deadlock_test PRIVATE rexruntime)
set_target_properties(mnk_close_deadlock_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME input.mnk_close_deadlock COMMAND mnk_close_deadlock_test)
set_tests_properties(input.mnk_close_deadlock PROPERTIES TIMEOUT 30)

# Which guest users have a racing wheel, whatever device they used last (1370, FH1 #878).
add_executable(input_wheel_users_test input_wheel_users_test.cpp)
target_include_directories(input_wheel_users_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(input_wheel_users_test PRIVATE rexruntime)
set_target_properties(input_wheel_users_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME input.wheel_users COMMAND input_wheel_users_test)

# The shader disassembler with values that have no name (FH1 #808): a fetch opcode the GPU does
# not define, an exec past the end of the microcode. No GPU: the plugin exports none of these, so
# the test builds the parser and disassembler sources itself.
add_executable(shader_disasm_test shader_disasm_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/format/ucode.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/shader.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator_disasm.cpp)
target_include_directories(shader_disasm_test PRIVATE ${PROJECT_SOURCE_DIR}/include
    $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
target_compile_definitions(shader_disasm_test PRIVATE
    $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS>)
target_link_libraries(shader_disasm_test PRIVATE rexruntime)
set_target_properties(shader_disasm_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME gpu.shader_disasm COMMAND shader_disasm_test)

# The GPU's copy of guest memory and its write watches (1110, ReIGlue #64): the real guest Memory
# and SharedMemory, no GPU (the plugin does not export SharedMemory, so the test builds
# shared_memory.cpp).
# Its own process: Memory maps 4.5GB, one per process.
add_executable(shared_memory_watch_test shared_memory_watch_test.cpp
    ${PROJECT_SOURCE_DIR}/src/graphics/shared_memory.cpp)
target_include_directories(shared_memory_watch_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(shared_memory_watch_test PRIVATE rexruntime)
target_compile_options(shared_memory_watch_test PRIVATE
    -UTRACY_ENABLE -UREXGLUE_ENABLE_PROFILING
    -UREXGLUE_ENABLE_PERF_COUNTERS -UREXGLUE_PROFILE_GUEST_FUNCTIONS)
set_target_properties(shared_memory_watch_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
add_test(NAME gpu.shared_memory_watch COMMAND shared_memory_watch_test)
# The views as Windows maps them (64 KB view offset granularity: the 0xE0000000 heap's 0x1000
# is a host address offset).
add_test(NAME gpu.shared_memory_watch.64k COMMAND shared_memory_watch_test --view-granularity 0x10000)

add_executable(driver_cache_file_test driver_cache_file_test.cpp)
target_include_directories(driver_cache_file_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME vulkan.driver_cache_file COMMAND driver_cache_file_test)

# The shader pack's file format (0600, FH1 native renderer M1), header only.
add_executable(shader_pack_file_test shader_pack_file_test.cpp)
target_include_directories(shader_pack_file_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME vulkan.shader_pack_file COMMAND shader_pack_file_test)

# FH1 (1300, #1074): the shader prebuild run's start decision and log lines, header only.
add_executable(shader_prebuild_test shader_prebuild_test.cpp)
target_include_directories(shader_prebuild_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
add_test(NAME graphics.shader_prebuild COMMAND shader_prebuild_test)

# The SPIR-V translator's switches for weak GPUs (1270), on hand-written microcode: off gives
# the SPIR-V and keys of before, each switch only its change. Built from the plugin's translator
# sources, as rexglue-shaders is (the plugin exports none of them); no GPU.
if(REXGLUE_USE_VULKAN)
    add_executable(shader_switches_test shader_switches_test.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/flags.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/register_file.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/registers.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/util/draw.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/shader.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/format/ucode.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/translator_disasm.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_builder.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_translator.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_translator_alu.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_translator_fetch.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_translator_memexport.cpp
        ${PROJECT_SOURCE_DIR}/src/graphics/pipeline/shader/spirv_translator_rb.cpp)
    target_include_directories(shader_switches_test PRIVATE ${PROJECT_SOURCE_DIR}/include
        $<TARGET_PROPERTY:rexgpu-xenos,INCLUDE_DIRECTORIES>)
    target_compile_definitions(shader_switches_test PRIVATE
        $<TARGET_PROPERTY:rexgpu-xenos,COMPILE_DEFINITIONS> REX_INLINE_BIT_SCANS=1)
    target_compile_options(shader_switches_test PRIVATE -Wno-unused-variable)
    target_link_libraries(shader_switches_test PRIVATE
        rexruntime xxHash::xxhash Vulkan::Headers GPUOpen::VulkanMemoryAllocator
        glslang::SPIRV glslang MachineIndependent GenericCodeGen OSDependent OGLCompiler)
    set_target_properties(shader_switches_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
    add_test(NAME gpu.shader_switches COMMAND shader_switches_test)
endif()
