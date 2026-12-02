// The game's compiled-shader cache: lcs.exe keeps every shader it compiles in build/shaders/dxbc_cache.bin
// (src/graphics/r_d3d12/d3d12_backend.cpp, ShaderBlobCache) and loads them from there in later sessions instead of
// compiling them in the middle of play. The launcher shows what it holds and can fill it before playing
// (App::startShaderCacheBuild: the benchmark's tour, unseen); what the tour doesn't reach is added while playing.
#pragma once

#include <cstdint>
#include <filesystem>

namespace launcher
{
    struct ShaderCacheStatus
    {
        bool exists = false;
        uint32_t shaders = 0;
        uint64_t bytes = 0;
    };

    // Counts the records of <buildDir>/shaders/dxbc_cache.bin; read again only when the file changes
    ShaderCacheStatus inspectShaderCache(const std::filesystem::path &buildDir);
}
