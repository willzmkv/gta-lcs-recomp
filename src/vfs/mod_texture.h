#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Texture mods as .png or .dds. The game only reads the files its own loader asks for: .pvr for the world, the
// vehicles and the people, .png for the menus and the HUD. Other images are converted once, on the first use, into
// build/textures/ and served from there; the mod's own files are never changed.
namespace lcs::vfs {

struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;  // 8 bits per channel, first row on top
};

constexpr uint32_t kMaxTextureSide = 8192;

// DXT1/3/5 (BC1-3), BC4, BC7 and uncompressed 16, 24 and 32-bit files. False with the reason in `error`.
bool decode_dds(const uint8_t* data, size_t size, Image& out, std::string& error);

// Half of each side (at least 1), colours weighted by their opacity: no dark edge around cut-out textures.
Image half_size(const Image& src);

// The iPad's PVR container (version 2) with 32-bit colour and two levels. The renderer builds the other levels.
std::vector<uint8_t> encode_pvr(const Image& image);
// PNG without compression: a cache file, read back once per load.
std::vector<uint8_t> encode_png(const Image& image);

// The converted copy of `source`, as `extension` (".pvr" or ".png"), made if it is not in the cache yet. Empty when
// the file cannot be used; the reason goes to the log once.
std::string converted_texture(const std::string& source, const std::string& extension);

// Deletes the cached copies whose source changed or is gone.
void clean_texture_cache(const std::vector<std::string>& sources);

} // namespace lcs::vfs
