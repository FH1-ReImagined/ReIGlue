cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(long_paths LANGUAGES C CXX)
  enable_testing()
endif()

add_executable(long_paths_test long_paths_test.cpp)
if(TARGET rexruntime)
  # In the SDK's own test build: against the runtime.
  target_include_directories(long_paths_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(long_paths_test PRIVATE rexruntime)
  set_target_properties(long_paths_test PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:rexruntime>)
else()
  # On its own: the production host file layer and the virtual file system over it, without the
  # rest of the SDK, so that it runs in minutes on Windows, the one system with the limit.
  get_filename_component(sdk_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
  set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)
  add_subdirectory("${sdk_root}/thirdparty/fmt" fmt)
  add_subdirectory("${sdk_root}/thirdparty/spdlog" spdlog)
  add_subdirectory("${sdk_root}/thirdparty/utfcpp" utfcpp)
  if(WIN32)
    set(host win)
  else()
    set(host posix)
  endif()
  target_sources(long_paths_test PRIVATE
      ${sdk_root}/src/core/cvar.cpp
      ${sdk_root}/src/core/filesystem.cpp
      ${sdk_root}/src/core/filesystem_${host}.cpp
      ${sdk_root}/src/core/filesystem_wildcard.cpp
      ${sdk_root}/src/core/logging.cpp
      ${sdk_root}/src/core/mapped_memory_${host}.cpp
      ${sdk_root}/src/core/memory.cpp
      ${sdk_root}/src/core/memory_${host}.cpp
      ${sdk_root}/src/core/mutex.cpp
      ${sdk_root}/src/core/platform/env_${host}.cpp
      ${sdk_root}/src/core/string_buffer.cpp
      ${sdk_root}/src/core/utf8.cpp
      ${sdk_root}/src/filesystem/device.cpp
      ${sdk_root}/src/filesystem/entry.cpp
      ${sdk_root}/src/filesystem/virtual_file_system.cpp
      ${sdk_root}/src/filesystem/devices/host_path_device.cpp
      ${sdk_root}/src/filesystem/devices/host_path_entry.cpp
      ${sdk_root}/src/filesystem/devices/host_path_file.cpp)
  target_include_directories(long_paths_test PRIVATE
      ${sdk_root}
      ${sdk_root}/include
      ${sdk_root}/thirdparty/cli11/include
      ${sdk_root}/thirdparty/simde
      ${sdk_root}/thirdparty/simde/simde
      ${sdk_root}/thirdparty/tomlplusplus/include)
  target_link_libraries(long_paths_test PRIVATE fmt::fmt spdlog::spdlog utf8cpp)
  if(WIN32)
    target_compile_definitions(long_paths_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(long_paths_test PRIVATE ole32 shell32)
  endif()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_compile_options(long_paths_test PRIVATE -msse4.1)
  endif()
endif()
target_compile_features(long_paths_test PRIVATE cxx_std_23)
add_test(NAME core.long_paths COMMAND long_paths_test)
set_tests_properties(core.long_paths PROPERTIES TIMEOUT 60)
