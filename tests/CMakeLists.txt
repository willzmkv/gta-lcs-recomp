cmake_minimum_required(VERSION 3.25)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(lcs-unit-tests LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(MSVC)
        add_compile_options(/W4 /WX- /wd4100 /permissive- /utf-8 /Zc:__cplusplus)
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        add_compile_options(-Wall -Wextra -Wno-unused-parameter)
    endif()
    enable_testing()
    set(LCS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../src")
else()
    set(LCS_SRC_DIR "${CMAKE_SOURCE_DIR}/src")
endif()

add_executable(test_input_remap test_input_remap.cpp)
target_include_directories(test_input_remap PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME input_remap COMMAND test_input_remap)

add_executable(test_prompt_tokens test_prompt_tokens.cpp)
target_include_directories(test_prompt_tokens PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME prompt_tokens COMMAND test_prompt_tokens)

add_executable(test_audio_sinc test_audio_sinc.cpp)
target_include_directories(test_audio_sinc PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME audio_sinc COMMAND test_audio_sinc)

add_executable(test_vehicle_despawn test_vehicle_despawn.cpp)
target_include_directories(test_vehicle_despawn PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME vehicle_despawn COMMAND test_vehicle_despawn)

add_executable(test_mesh_borders test_mesh_borders.cpp)
target_include_directories(test_mesh_borders PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME mesh_borders COMMAND test_mesh_borders)

add_executable(test_camera_boom test_camera_boom.cpp)
target_include_directories(test_camera_boom PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME camera_boom COMMAND test_camera_boom)

add_executable(test_camera_blend test_camera_blend.cpp)
target_include_directories(test_camera_blend PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME camera_blend COMMAND test_camera_blend)

add_executable(test_fsr_motion test_fsr_motion.cpp)
target_include_directories(test_fsr_motion PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME fsr_motion COMMAND test_fsr_motion)

add_executable(test_fixed_rate_30hz test_fixed_rate_30hz.cpp)
target_include_directories(test_fixed_rate_30hz PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME fixed_rate_30hz COMMAND test_fixed_rate_30hz)

add_executable(test_hd_world_async test_hd_world_async.cpp)
target_include_directories(test_hd_world_async PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hd_world_async COMMAND test_hd_world_async)

add_executable(test_async_releaser test_async_releaser.cpp)
target_include_directories(test_async_releaser PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME async_releaser COMMAND test_async_releaser)

add_executable(test_jit_config test_jit_config.cpp)
target_include_directories(test_jit_config PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME jit_config COMMAND test_jit_config)

add_executable(test_rain_droplets test_rain_droplets.cpp)
target_include_directories(test_rain_droplets PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME rain_droplets COMMAND test_rain_droplets)

add_executable(test_dualsense test_dualsense.cpp)
target_include_directories(test_dualsense PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME dualsense COMMAND test_dualsense)

add_executable(test_guest_format test_guest_format.cpp)
target_include_directories(test_guest_format PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME guest_format COMMAND test_guest_format)

add_executable(test_scene_target test_scene_target.cpp)
target_include_directories(test_scene_target PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME scene_target COMMAND test_scene_target)

add_executable(test_frame_budget test_frame_budget.cpp)
target_include_directories(test_frame_budget PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME frame_budget COMMAND test_frame_budget)

add_executable(test_hd_world_far test_hd_world_far.cpp)
target_include_directories(test_hd_world_far PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hd_world_far COMMAND test_hd_world_far)

add_executable(test_zone_population test_zone_population.cpp)
target_include_directories(test_zone_population PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME zone_population COMMAND test_zone_population)

add_executable(test_gore_math test_gore_math.cpp)
target_include_directories(test_gore_math PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME gore_math COMMAND test_gore_math)
add_executable(test_pose_blend test_pose_blend.cpp)
target_include_directories(test_pose_blend PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME pose_blend COMMAND test_pose_blend)

add_executable(test_dent_math test_dent_math.cpp)
target_include_directories(test_dent_math PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME dent_math COMMAND test_dent_math)

add_executable(test_execution_data test_execution_data.cpp)
target_include_directories(test_execution_data PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME execution_data COMMAND test_execution_data)

add_executable(test_crouch_motion test_crouch_motion.cpp)
target_include_directories(test_crouch_motion PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME crouch_motion COMMAND test_crouch_motion)

add_executable(test_options test_options.cpp "${LCS_SRC_DIR}/settings/settings_io.cpp")
target_include_directories(test_options PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME options COMMAND test_options)

add_executable(test_mod_textures test_mod_textures.cpp "${LCS_SRC_DIR}/vfs/mod_loader.cpp"
    "${LCS_SRC_DIR}/vfs/mod_texture.cpp" "${LCS_SRC_DIR}/settings/settings_io.cpp")
target_include_directories(test_mod_textures PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME mod_textures COMMAND test_mod_textures)

add_executable(test_range_allocator test_range_allocator.cpp)
target_include_directories(test_range_allocator PRIVATE "${LCS_SRC_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME range_allocator COMMAND test_range_allocator)
