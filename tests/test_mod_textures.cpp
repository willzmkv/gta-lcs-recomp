// Texture mods in PNG and DDS, and which mod wins (src/vfs/mod_texture.h, src/vfs/mod_loader.h).
#include "test_harness.h"
#include "vfs/mod_loader.h"
#include "vfs/mod_texture.h"

#include <cstring>
#include <filesystem>
#include <fstream>

#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb/stb_image.h"

using namespace lcs::vfs;
namespace fs = std::filesystem;

namespace {

Image checker(uint32_t w, uint32_t h) {
    Image image{w, h, std::vector<uint8_t>(size_t(w) * h * 4)};
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t* p = &image.rgba[(size_t(y) * w + x) * 4];
            p[0] = static_cast<uint8_t>(x * 16);
            p[1] = static_cast<uint8_t>(y * 16);
            p[2] = 7;
            p[3] = (x + y) % 2 ? 255 : 128;
        }
    return image;
}

void word(std::vector<uint8_t>& f, size_t at, uint32_t v) { std::memcpy(f.data() + at, &v, 4); }

std::vector<uint8_t> dds(uint32_t w, uint32_t h, const char* code, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> f(128);
    std::memcpy(f.data(), "DDS ", 4);
    word(f, 4, 124); word(f, 12, h); word(f, 16, w); word(f, 76, 32);
    if (code) {
        word(f, 80, 4);
        std::memcpy(f.data() + 84, code, 4);
    } else {  // 32-bit BGRA
        word(f, 80, 0x41); word(f, 88, 32);
        word(f, 92, 0xFF0000); word(f, 96, 0xFF00); word(f, 100, 0xFF); word(f, 104, 0xFF000000u);
    }
    f.insert(f.end(), body.begin(), body.end());
    return f;
}

void save(const fs::path& p, const std::vector<uint8_t>& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<uint8_t> load(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct Folder {  // an empty working folder for one test
    fs::path old = fs::current_path(), dir = fs::temp_directory_path() / "lcs_test_mod_textures";
    Folder() { fs::remove_all(dir); fs::create_directories(dir); fs::current_path(dir); }
    ~Folder() { fs::current_path(old); std::error_code ec; fs::remove_all(dir, ec); }
};

std::string find(std::initializer_list<std::string> names) {
    const std::vector<std::string> v(names);
    std::string out;
    return ModLoader::instance().resolve_override(v, out) ? out : "";
}

} // namespace

LCS_TEST(Dds_uncompressed_and_dxt1) {
    Image image;
    std::string error;
    const auto raw = dds(2, 1, nullptr, {10, 20, 30, 40, 50, 60, 70, 80});
    EXPECT_TRUE(decode_dds(raw.data(), raw.size(), image, error));
    EXPECT_TRUE((image.rgba == std::vector<uint8_t>{30, 20, 10, 40, 70, 60, 50, 80}));
    // One DXT1 block of pure red (565: 0xF800), for a 3 x 2 image: the block is larger than the picture.
    const auto red = dds(3, 2, "DXT1", {0x00, 0xF8, 0x00, 0x00, 0, 0, 0, 0});
    EXPECT_TRUE(decode_dds(red.data(), red.size(), image, error));
    EXPECT_EQ(image.rgba.size(), size_t(24));
    EXPECT_TRUE(image.rgba[20] == 255 && image.rgba[21] == 0 && image.rgba[23] == 255);
}

LCS_TEST(Dds_refuses_what_it_cannot_read) {
    Image image;
    std::string error;
    const auto cut = dds(64, 64, "DXT5", std::vector<uint8_t>(100));
    EXPECT_TRUE(!decode_dds(cut.data(), cut.size(), image, error));
    const auto other = dds(4, 4, "ETC1", std::vector<uint8_t>(16));
    EXPECT_TRUE(!decode_dds(other.data(), other.size(), image, error));
    const auto huge = dds(1u << 30, 1u << 30, "DXT1", std::vector<uint8_t>(16));
    EXPECT_TRUE(!decode_dds(huge.data(), huge.size(), image, error));
    EXPECT_TRUE(!decode_dds(huge.data(), 40, image, error));
}

LCS_TEST(Png_round_trip_and_pvr_layout) {
    const Image image = checker(13, 9);
    const auto png = encode_png(image);
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &w, &h, &n, 4);
    EXPECT_TRUE(px && w == 13 && h == 9 && std::memcmp(px, image.rgba.data(), image.rgba.size()) == 0);
    stbi_image_free(px);
    const auto pvr = encode_pvr(image);
    EXPECT_EQ(pvr.size(), size_t(52 + 13 * 9 * 4 + 6 * 4 * 4));
    EXPECT_TRUE(std::memcmp(pvr.data() + 44, "PVR!", 4) == 0 && std::memcmp(pvr.data() + 52, image.rgba.data(), 13 * 9 * 4) == 0);
}

LCS_TEST(Half_size_keeps_hidden_colours_out) {
    // Opaque green beside transparent black: the average is green, half as opaque.
    const Image half = half_size(Image{2, 1, {0, 200, 0, 255, 0, 0, 0, 0}});
    EXPECT_TRUE(half.width == 1 && half.height == 1 && half.rgba[1] == 200 && half.rgba[3] == 128);
}

LCS_TEST(Mods_priority_switch_and_loose_files) {
    Folder folder;
    const auto png = encode_png(checker(4, 4));
    save("modloader/A/Textures_PVR/cars/door.PNG", png);
    save("modloader/B/door.dds", dds(2, 1, nullptr, {1, 2, 3, 4, 5, 6, 7, 8}));
    save("modloader/C/Textures_PVR_LOD/cars/door.pvr", {1, 2, 3});
    save("modloader/A/Textures_Shared/hud/map.png", png);
    save("modloader/A/broken.png", {1, 2, 3});
    save("modloader/A/Data/HANDLING.CFG", {1});
    ModLoader& mods = ModLoader::instance();
    const std::initializer_list<std::string> door = {"textures_etc_lod/cars/door.pvr", "textures_pvr_lod/cars/door.pvr"};

    mods.scan_directory();
    EXPECT_EQ(mods.mods().size(), size_t(3));
    EXPECT_EQ(find(door), std::string("modloader/C/Textures_PVR_LOD/cars/door.pvr"));  // same priority: the last name
    EXPECT_EQ(find({"data/handling.cfg"}), std::string("modloader/A/Data/HANDLING.CFG"));
    EXPECT_EQ(find({"textures_shared/hud/map.png"}), std::string("modloader/A/Textures_Shared/hud/map.png"));
    EXPECT_EQ(find({"textures_etc_lod/x/broken.pvr"}), std::string());
    EXPECT_EQ(find({"textures_etc_lod/x/other.pvr"}), std::string());
    EXPECT_EQ(find({"models/door.dff"}), std::string());

    // The launcher switches C off: the loose file of B comes next, converted.
    { std::ofstream("lcs.ini") << "mods.enabled=1\nmods.c=0\n"; }
    mods.scan_directory();
    const std::string b = find(door);
    EXPECT_TRUE(b.rfind("build/textures/", 0) == 0 && b.ends_with(".pvr"));
    EXPECT_EQ(load(b).size(), size_t(52 + 8 + 4));

    // A gets a higher priority there.
    { std::ofstream("modloader/modloader.ini") << "[Profiles.Default.Priority]\nA=90\nB=50\n"; }
    mods.scan_directory();
    const std::string a = find(door);
    EXPECT_EQ(load(a).size(), size_t(52 + 64 + 16));

    // A mod that is gone leaves no converted copy behind.
    fs::remove_all("modloader/B");
    mods.scan_directory();
    EXPECT_TRUE(!fs::exists(b) && fs::exists(a));
}

int main() {
    return ::lcs::test::run_all();
}
