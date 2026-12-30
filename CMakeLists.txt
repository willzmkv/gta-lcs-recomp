cmake_minimum_required(VERSION 3.25)

# The C++ runtime is linked into lcs.exe (third-party libraries included): the player's PC may not have Microsoft's
# redistributable. Before project() and every add_subdirectory; CMP0091 is what makes the setting count in libraries
# written for an older CMake.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(gta-lcs-recomp
    VERSION 1.0.0
    DESCRIPTION "Native PC port of GTA Liberty City Stories with Dynarmic ARM64 JIT, D3D12/Vulkan 1.4, and iPad Definitive Assets"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Platform detection
if(WIN32)
    set(LCS_PLATFORM_WINDOWS ON)
    add_compile_definitions(LCS_PLATFORM_WINDOWS=1)
elseif(UNIX AND NOT APPLE)
    set(LCS_PLATFORM_LINUX ON)
    add_compile_definitions(LCS_PLATFORM_LINUX=1)
else()
    message(FATAL_ERROR "Unsupported target platform. Only Windows and Linux are supported.")
endif()

# Configuration options
option(ENABLE_D3D12 "Enable Direct3D 12 rendering backend (Windows only)" ON)
option(ENABLE_VULKAN "Enable Vulkan 1.3 rendering backend" ON)
option(ENABLE_LTO "Enable Link-Time Optimization (LTO) for release builds" OFF)
option(ENABLE_NATIVE_ARCH "Enable -march=native on GCC/Clang for host CPU tuning" OFF)
option(ENABLE_TESTS "Build internal test harness" OFF)

if(ENABLE_D3D12 AND NOT WIN32)
    set(ENABLE_D3D12 OFF)
    message(STATUS "Disabling Direct3D 12 on non-Windows platform.")
endif()

# Compiler options
if(MSVC)
    add_compile_options(/W4 /WX- /wd4100 /permissive- /utf-8 /Zc:__cplusplus)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -fvisibility=hidden)
    if(ENABLE_NATIVE_ARCH)
        add_compile_options(-march=native)
    endif()
endif()

# CMake writes the precompiled header's #include path in the Windows code page and /utf-8 has the compiler read it as
# UTF-8: in a folder with an accent ("Área de Trabalho") it isn't found. Such folders build without them.
if(MSVC AND "${CMAKE_SOURCE_DIR}${CMAKE_BINARY_DIR}" MATCHES "[^ -~]")
    set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
endif()

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Source files
set(SOURCES
    # Core
    src/core/main.cpp
    src/core/crash_handler.cpp
    src/core/config.cpp
    src/core/memory.cpp
    src/core/logging.cpp
    src/core/perf_log.cpp

    # CPU & Dynarmic
    src/cpu/dynarmic_core.cpp
    src/cpu/elf_loader.cpp
    src/cpu/callbacks.cpp

    # OS & Bionic
    src/os/bionic_libc.cpp
    src/os/bionic_libm.cpp
    src/os/jni_bridge.cpp
    src/os/thread_manager.cpp

    # Audio
    src/audio/audio_system.cpp
    src/audio/dualsense_haptics.cpp
    src/audio/dualsense_bluetooth.cpp
    src/audio/openal_bridge.cpp

    # VFS & Mod Loader
    src/vfs/logical_fs.cpp
    src/vfs/wad_archive.cpp
    src/vfs/mod_loader.cpp
    src/vfs/mod_texture.cpp

    # Input
    src/input/input_system.cpp
    src/input/mouse_aim.cpp
    src/input/pc_controls.cpp
    src/input/gamepad.cpp

    # Graphics abstraction
    src/graphics/render_bridge.cpp
    src/graphics/window.cpp
    src/graphics/shader_compiler.cpp
    src/graphics/texture_pipeline.cpp
    src/graphics/video_player.cpp

    # Game world enhancements, PS2 Effects Pipeline & Trainer
    src/game/lcs_world_hd.cpp
    src/game/lcs_flicker_probe.cpp
    src/game/lcs_popin_probe.cpp
    src/game/lcs_batched_fast.cpp
    src/game/lcs_distance.cpp
    src/game/lcs_memory.cpp
    src/game/lcs_ps2_effects.cpp
    src/game/lcs_physics_timing.cpp
    src/game/lcs_radar_smooth.cpp
    src/game/lcs_shadows.cpp
    src/game/lcs_volume.cpp
    src/game/lcs_texture_loader.cpp
    src/game/lcs_speed_cam.cpp
    src/game/lcs_free_camera.cpp
    src/game/lcs_hud_layout.cpp
    src/game/lcs_stochastic.cpp
    src/game/lcs_driveby.cpp
    src/game/lcs_crouch.cpp
    src/game/lcs_tyres.cpp
    src/game/lcs_aim_walk.cpp
    src/game/lcs_vehicle_shots.cpp
    src/game/lcs_execution.cpp
    src/game/lcs_gore.cpp
    src/game/lcs_car_dents.cpp
    src/game/lcs_camera_test.cpp
    src/game/lcs_left_car_test.cpp
    src/game/lcs_mission_test.cpp
    src/game/lcs_police_radio.cpp
    src/game/lcs_save_thumbs.cpp
    src/game/lcs_dialogue_speakers.cpp
    src/game/lcs_subtitles.cpp
    src/ui/ui_loc.cpp
    src/game/lcs_free_aim.cpp
    src/game/lcs_prompts.cpp
    src/game/lcs_trainer.cpp

    # Settings & Unified GTA 6-style Global In-Game Menu
    src/settings/settings.cpp
    src/settings/settings_io.cpp
    src/ui/ui_theme.cpp
    src/ui/global_menu.cpp
    src/ui/imgui_overlay.cpp
    src/ui/diag_overlay.cpp

    # Dear ImGui core + backends
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
)

if(WIN32)
    list(APPEND SOURCES third_party/imgui/backends/imgui_impl_win32.cpp)
else()
    list(APPEND SOURCES src/core/win32_compat.cpp)
endif()

# Renderers
if(ENABLE_D3D12)
    list(APPEND SOURCES
        src/graphics/r_d3d12/d3d12_backend.cpp
        src/graphics/r_d3d12/d3d12_pipeline.cpp
        src/graphics/r_d3d12/d3d12_resources.cpp
        third_party/imgui/backends/imgui_impl_dx12.cpp
    )
    add_compile_definitions(LCS_ENABLE_D3D12=1)
endif()

if(ENABLE_VULKAN)
    list(APPEND SOURCES
        src/graphics/r_vulkan/vulkan_backend.cpp
        src/graphics/r_vulkan/vulkan_draw.cpp
        src/graphics/r_vulkan/vulkan_postprocess.cpp
        src/graphics/r_vulkan/vulkan_pipeline.cpp
        src/graphics/r_vulkan/vulkan_resources.cpp
        src/graphics/r_vulkan/vulkan_shaders.cpp
        src/graphics/r_vulkan/vulkan_vma.cpp
        third_party/volk/volk.c
        third_party/imgui/backends/imgui_impl_vulkan.cpp
    )
    add_compile_definitions(LCS_ENABLE_VULKAN=1)
endif()
list(APPEND SOURCES src/graphics/fsr/fsr.cpp)
if(ENABLE_VULKAN)
    list(APPEND SOURCES src/graphics/r_vulkan/vulkan_fsr.cpp src/graphics/fsr/fsr_vulkan.cpp src/graphics/fsr/pe_loader.cpp)
endif()

# Executable target
add_executable(lcs ${SOURCES})
# llvm-mingw (tools/cross/llvm-mingw.cmake): __try, and the libraries MSVC takes from the #pragma comment lines
if(MINGW)
    set_source_files_properties(src/cpu/dynarmic_core.cpp PROPERTIES COMPILE_OPTIONS -fms-extensions)
    target_link_libraries(lcs PRIVATE pdh psapi dwmapi)
endif()

target_include_directories(lcs PRIVATE
    src
    src/core
    src/cpu
    src/graphics
    src/os
    src/audio
    src/vfs
    src/input
    third_party
    third_party/imgui
    third_party/imgui/backends
)

# Crash reports: the version, and a .pdb and a .map next to the executable in the build folder (keep those of
# every release: they name the functions behind a report's offsets). Function names only, on purpose: with
# /Zi or /Z7 this MSVC toolset writes corrupt type records in LTO builds (LNK4020, LNK1103).
file(STRINGS VERSION LCS_VERSION LIMIT_COUNT 1)
set_source_files_properties(src/core/crash_handler.cpp PROPERTIES COMPILE_DEFINITIONS "LCS_VERSION=\"${LCS_VERSION}\"")
if(MSVC)
    target_link_options(lcs PRIVATE "$<$<CONFIG:Release>:/DEBUG;/OPT:REF;/OPT:ICF;/MAP:$<TARGET_FILE_DIR:lcs>/lcs.map>")
endif()

# System libraries
if(WIN32)
    target_link_libraries(lcs PRIVATE
        ntdll
        user32
        gdi32
        shell32
        ole32
        uuid
        dxgi
        mfplat
        mfreadwrite
        mfuuid
        delayimp
    )
    # Media Foundation is missing in Windows N: loaded only when a video plays (video_player.cpp checks for it first)
    if(MSVC)
        target_link_options(lcs PRIVATE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
    endif()
    if(ENABLE_D3D12)
        target_link_libraries(lcs PRIVATE d3d12 d3dcompiler)
    endif()
elseif(UNIX)
    target_link_libraries(lcs PRIVATE
        pthread
        dl
        m
    )
endif()

# Vulkan: headers, loader (volk opens the driver's loader at run time, nothing is linked), memory
# allocator and the HLSL -> SPIR-V compiler, all from third_party.
if(ENABLE_VULKAN)
    add_subdirectory(third_party/glslang EXCLUDE_FROM_ALL)
    target_link_libraries(lcs PRIVATE lcs_glslang)
    target_include_directories(lcs SYSTEM PRIVATE
        third_party/vulkan-headers/include
        third_party/volk
        third_party/vma
    )
    target_compile_definitions(lcs PRIVATE
        VK_NO_PROTOTYPES
        IMGUI_IMPL_VULKAN_USE_VOLK
        $<$<BOOL:${WIN32}>:VK_USE_PLATFORM_WIN32_KHR>
    )
endif()

# AMD FSR 3.1 / 4.1: headers here, the signed DLLs downloaded once by their SHA-256 and put beside the game
include(third_party/fidelityfx/fidelityfx.cmake)
lcs_stage_fsr(lcs)

# SDL3 gamepad, DualSense & audio layer (vendored in third_party/SDL3, see VENDORED.md),
# built as a static library from this tree.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/SDL3 EXCLUDE_FROM_ALL)
target_link_libraries(lcs PRIVATE SDL3::SDL3-static)
add_compile_definitions(LCS_HAS_SDL3=1)

# Opus, only to encode the sound of a DualSense connected by Bluetooth (vendored in third_party/opus, see VENDORED.md)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/opus EXCLUDE_FROM_ALL)
target_link_libraries(lcs PRIVATE opus)

# Dynarmic ARM64 JIT (vendored in third_party/dynarmic, see VENDORED.md).
# Its bundled externals (fmt, mcl, xbyak, zydis, robin-map) and a header-only Boost
# subset (third_party/boost) are all built from this tree: no paths outside the repo.
set(Boost_DIR "${CMAKE_SOURCE_DIR}/third_party/boost/cmake" CACHE PATH "Vendored header-only Boost" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_FRONTENDS "A64" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_IGNORE_ASSERTS ON CACHE BOOL "" FORCE)
set(DYNARMIC_USE_PRECOMPILED_HEADERS ON CACHE BOOL "" FORCE)
set(_lcs_saved_skip_install ${CMAKE_SKIP_INSTALL_RULES})
set(CMAKE_SKIP_INSTALL_RULES ON)
add_subdirectory(third_party/dynarmic EXCLUDE_FROM_ALL)
set(CMAKE_SKIP_INSTALL_RULES ${_lcs_saved_skip_install})
target_link_libraries(lcs PRIVATE dynarmic)
add_compile_definitions(LCS_HAS_DYNARMIC=1)

# Link-time optimization for the game executable (build.py --opt lto, the default)
if(ENABLE_LTO)
    set_property(TARGET lcs PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    message(STATUS "  LTO:          ON (lcs)")
endif()

# Deploy executable to project root for direct execution
if(WIN32)
    set(LCS_DEPLOY_NAME "lcs.exe")
else()
    set(LCS_DEPLOY_NAME "lcs")
endif()
add_custom_command(TARGET lcs POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:lcs>
    "${CMAKE_SOURCE_DIR}/${LCS_DEPLOY_NAME}"
)

# Unit tests (pure C++20 modules, zero runtime/GPU dependencies)
if(ENABLE_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

message(STATUS "GTA: Liberty City Stories Native PC Port configured.")
message(STATUS "  Platform:     ${CMAKE_SYSTEM_NAME} (${CMAKE_SYSTEM_PROCESSOR})")
message(STATUS "  Direct3D 12:  ${ENABLE_D3D12}")
message(STATUS "  Vulkan:       ${ENABLE_VULKAN}")
