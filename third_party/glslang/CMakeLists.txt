# glslang as one static library: GLSL/HLSL front ends and the SPIR-V generator, without SPIRV-Tools
# (see VENDORED.md). Not upstream's build script.
file(GLOB_RECURSE GLSLANG_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/glslang/GenericCodeGen/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/glslang/HLSL/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/glslang/MachineIndependent/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/glslang/ResourceLimits/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/SPIRV/*.cpp"
)
if(WIN32)
    list(APPEND GLSLANG_SOURCES glslang/OSDependent/Windows/ossource.cpp)
else()
    list(APPEND GLSLANG_SOURCES glslang/OSDependent/Unix/ossource.cpp)
endif()
add_library(lcs_glslang STATIC ${GLSLANG_SOURCES})
target_include_directories(lcs_glslang PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(lcs_glslang PRIVATE ENABLE_HLSL ENABLE_SPIRV)
if(WIN32)
    target_compile_definitions(lcs_glslang PRIVATE GLSLANG_OSINCLUDE_WIN32)
else()
    target_compile_definitions(lcs_glslang PRIVATE GLSLANG_OSINCLUDE_UNIX)
endif()
if(MSVC)
    target_compile_options(lcs_glslang PRIVATE /W0)
else()
    target_compile_options(lcs_glslang PRIVATE -w)
endif()
