#include "shader_cache.h"

#include <cstring>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace launcher
{
    namespace
    {
        // The file's layout (ShaderBlobCache): an 8-byte magic, then records of
        // [key0 u64][key1 u64][size u32][check u64][size bytes]
        constexpr char kMagic[8] = {'L', 'C', 'S', 'D', 'X', 'B', 'C', '1'};
        constexpr size_t kRecordHeader = 28;

        struct Seen
        {
            fs::path path;
            uint64_t size = 0;
            fs::file_time_type time{};
            ShaderCacheStatus status;
        };
        Seen g_seen;
    }

    ShaderCacheStatus inspectShaderCache(const fs::path &buildDir)
    {
        const fs::path path = buildDir / "shaders" / "dxbc_cache.bin";
        std::error_code ec;
        const uint64_t size = fs::file_size(path, ec);
        if (ec)
            return {};
        const fs::file_time_type time = fs::last_write_time(path, ec);
        if (path == g_seen.path && size == g_seen.size && time == g_seen.time)
            return g_seen.status;

        ShaderCacheStatus st;
        st.bytes = size;
        std::ifstream in(path, std::ios::binary);
        std::vector<char> buf(static_cast<size_t>(size));
        if (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) && buf.size() >= sizeof(kMagic) &&
            std::memcmp(buf.data(), kMagic, sizeof(kMagic)) == 0)
        {
            st.exists = true;
            size_t pos = sizeof(kMagic);
            while (pos + kRecordHeader <= buf.size())
            {
                uint32_t n = 0;
                std::memcpy(&n, buf.data() + pos + 16, 4);
                if (n == 0 || pos + kRecordHeader + n > buf.size())
                    break;
                ++st.shaders;
                pos += kRecordHeader + n;
            }
        }
        g_seen = {path, size, time, st};
        return st;
    }
}
