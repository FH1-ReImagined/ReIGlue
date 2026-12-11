# ReXGlue 

add_executable(rexglue
    main.cpp
    ui/ui.cpp
    ui/progress.cpp
    commands/codegen_command.cpp
    commands/init_command.cpp
    commands/test_recompiler.cpp
    commands/project_scan.cpp
)

rex_config_postfix(rexglue)
rexglue_add_version_resource(rexglue DESCRIPTION "ReXGlue recompiler")

# Windows: rexglue.manifest (asInvoker, UTF-8 active code page) is the exe's RT_MANIFEST
# resource, and the linker's own default manifest is off: two would collide. Without the UTF-8
# code page a project in a folder with non-ASCII letters fails to load its includes.
if(WIN32)
    set(REXGLUE_MANIFEST_FILE "${CMAKE_CURRENT_SOURCE_DIR}/rexglue.manifest")
    set(_rexglue_manifest_rc "${CMAKE_CURRENT_BINARY_DIR}/rexglue_rc/rexglue_manifest.rc")
    configure_file(rexglue_manifest.rc.in "${_rexglue_manifest_rc}" @ONLY)
    set_source_files_properties("${_rexglue_manifest_rc}" PROPERTIES
        OBJECT_DEPENDS "${REXGLUE_MANIFEST_FILE}")
    target_sources(rexglue PRIVATE "${_rexglue_manifest_rc}")
    target_link_options(rexglue PRIVATE "LINKER:/MANIFEST:NO")
endif()

target_include_directories(rexglue
    PRIVATE
        ${REXGLUE_ROOT}/src
        ${REXGLUE_ROOT}/thirdparty/disasm
        ${REXGLUE_ROOT}/thirdparty/cli11/include
)

target_link_libraries(rexglue
    PRIVATE
        rexcodegen
)

rex_target_pch(rexglue <CLI/CLI.hpp>)

# Delay-load FidelityFX DLLs so rexglue can run in tool mode without them.
if(WIN32)
    if(TARGET amd_fidelityfx_vk)
        target_link_options(rexglue PRIVATE
            "LINKER:/DELAYLOAD:$<TARGET_FILE_NAME:amd_fidelityfx_vk>")
    endif()
    if(TARGET amd_fidelityfx_dx12)
        target_link_options(rexglue PRIVATE
            "LINKER:/DELAYLOAD:$<TARGET_FILE_NAME:amd_fidelityfx_dx12>")
    endif()
    if(TARGET amd_fidelityfx_vk OR TARGET amd_fidelityfx_dx12)
        target_link_libraries(rexglue PRIVATE delayimp)
    endif()
endif()

add_executable(rex::rexglue ALIAS rexglue)
