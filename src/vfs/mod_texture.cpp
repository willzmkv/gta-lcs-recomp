#include "mod_texture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <system_error>

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../third_party/bcdec/bcdec.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "../../third_party/stb/stb_image.h"  // implementation in ui/imgui_overlay.cpp

namespace lcs::vfs {

namespace {

namespace fs = std::filesystem;

const char* const kCacheDir = "build/textures";
constexpr uint32_t kCacheVersion = 1;  // raise it when the converted files change

uint32_t read_u32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void put_u32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void put_u32_be(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

constexpr uint32_t four_cc(char a, char b, char c, char d) {
    return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24);
}

enum class Block { None, Bc1, Bc2, Bc3, Bc4, Bc7 };

void decode_blocks(Block kind, const uint8_t* src, Image& out) {
    const size_t block_bytes = (kind == Block::Bc1 || kind == Block::Bc4) ? 8 : 16;
    uint8_t px[4 * 4 * 4];
    for (uint32_t by = 0; by < out.height; by += 4) {
        for (uint32_t bx = 0; bx < out.width; bx += 4, src += block_bytes) {
            switch (kind) {
                case Block::Bc1: bcdec_bc1(src, px, 16); break;
                case Block::Bc2: bcdec_bc2(src, px, 16); break;
                case Block::Bc3: bcdec_bc3(src, px, 16); break;
                case Block::Bc7: bcdec_bc7(src, px, 16); break;
                case Block::Bc4: {
                    uint8_t grey[16];
                    bcdec_bc4(src, grey, 4);
                    for (int i = 0; i < 16; ++i) {
                        px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = grey[i];
                        px[i * 4 + 3] = 255;
                    }
                    break;
                }
                case Block::None: return;
            }
            const uint32_t w = std::min(4u, out.width - bx), h = std::min(4u, out.height - by);
            for (uint32_t y = 0; y < h; ++y)
                std::memcpy(&out.rgba[(size_t(by + y) * out.width + bx) * 4], px + y * 16, size_t(w) * 4);
        }
    }
}

// One channel of an uncompressed pixel, scaled to 8 bits; `none` when the file does not have it.
uint8_t channel(uint32_t pixel, uint32_t mask, uint8_t none) {
    if (!mask) return none;
    uint32_t v = pixel & mask, m = mask;
    while (!(m & 1u)) { m >>= 1; v >>= 1; }
    return static_cast<uint8_t>((uint64_t(v) * 255u + m / 2u) / m);
}

uint32_t crc32(const uint8_t* p, size_t n) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

void put_png_chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& body) {
    put_u32_be(out, static_cast<uint32_t>(body.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
    put_u32_be(out, crc32(out.data() + start, out.size() - start));
}

bool read_file(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff size = in.tellg();
    if (size <= 0) return false;
    out.resize(static_cast<size_t>(size));
    in.seekg(0);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), size));
}

bool load_image(const std::string& source, Image& out, std::string& error) {
    std::vector<uint8_t> file;
    if (!read_file(source, file)) {
        error = "the file could not be read";
        return false;
    }
    // By content, not by name: a renamed file still loads.
    if (file.size() >= 4 && read_u32(file.data()) == four_cc('D', 'D', 'S', ' '))
        return decode_dds(file.data(), file.size(), out, error);
    int w = 0, h = 0, comp = 0;
    const int len = static_cast<int>(std::min<size_t>(file.size(), 0x7FFFFFFF));
    if (!stbi_info_from_memory(file.data(), len, &w, &h, &comp)) {
        error = "not a PNG or DDS image";
        return false;
    }
    if (w <= 0 || h <= 0 || uint32_t(w) > kMaxTextureSide || uint32_t(h) > kMaxTextureSide) {
        error = "larger than " + std::to_string(kMaxTextureSide) + " pixels";
        return false;
    }
    stbi_uc* px = stbi_load_from_memory(file.data(), len, &w, &h, &comp, 4);
    if (!px) {
        error = std::string("damaged image (") + stbi_failure_reason() + ")";
        return false;
    }
    out.width = static_cast<uint32_t>(w);
    out.height = static_cast<uint32_t>(h);
    out.rgba.assign(px, px + size_t(out.width) * out.height * 4);
    stbi_image_free(px);
    return true;
}

// The cached copy's name: the source's path, size and date. Empty if the source is gone.
std::string cache_name(const std::string& source, const std::string& extension) {
    std::error_code ec;
    const uint64_t size = fs::file_size(source, ec);
    if (ec) return {};
    const auto date = fs::last_write_time(source, ec).time_since_epoch().count();
    if (ec) return {};
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : source + "|" + std::to_string(size) + "|" + std::to_string(static_cast<long long>(date)) + "|" + std::to_string(kCacheVersion))
        h = (h ^ static_cast<uint8_t>(c)) * 0x100000001b3ull;
    static const char* hex = "0123456789abcdef";
    std::string name;
    for (int i = 60; i >= 0; i -= 4) name.push_back(hex[(h >> i) & 15u]);
    return name + extension;
}

} // namespace

bool decode_dds(const uint8_t* data, size_t size, Image& out, std::string& error) {
    if (size < 128 || read_u32(data) != four_cc('D', 'D', 'S', ' ') || read_u32(data + 4) != 124) {
        error = "damaged DDS header";
        return false;
    }
    out.height = read_u32(data + 12);
    out.width = read_u32(data + 16);
    if (!out.width || !out.height || out.width > kMaxTextureSide || out.height > kMaxTextureSide) {
        error = "DDS size out of range";
        return false;
    }
    const uint32_t flags = read_u32(data + 80), code = read_u32(data + 84);
    uint32_t bits = read_u32(data + 88);
    uint32_t r = read_u32(data + 92), g = read_u32(data + 96), b = read_u32(data + 100);
    uint32_t a = (flags & 0x1u) ? read_u32(data + 104) : 0;  // DDPF_ALPHAPIXELS
    size_t offset = 128;
    Block block = Block::None;
    if (flags & 0x4u) {  // DDPF_FOURCC
        if (code == four_cc('D', 'X', 'T', '1')) block = Block::Bc1;
        else if (code == four_cc('D', 'X', 'T', '2') || code == four_cc('D', 'X', 'T', '3')) block = Block::Bc2;
        else if (code == four_cc('D', 'X', 'T', '4') || code == four_cc('D', 'X', 'T', '5')) block = Block::Bc3;
        else if (code == four_cc('A', 'T', 'I', '1') || code == four_cc('B', 'C', '4', 'U')) block = Block::Bc4;
        else if (code == four_cc('D', 'X', '1', '0') && size >= 148) {
            offset = 148;
            const uint32_t dxgi = read_u32(data + 128);
            if (dxgi >= 70 && dxgi <= 72) block = Block::Bc1;
            else if (dxgi >= 73 && dxgi <= 75) block = Block::Bc2;
            else if (dxgi >= 76 && dxgi <= 78) block = Block::Bc3;
            else if (dxgi == 79 || dxgi == 80) block = Block::Bc4;
            else if (dxgi >= 97 && dxgi <= 99) block = Block::Bc7;
            else if (dxgi >= 27 && dxgi <= 29) { bits = 32; r = 0xFFu; g = 0xFF00u; b = 0xFF0000u; a = 0xFF000000u; }
            else if (dxgi == 87 || dxgi == 90 || dxgi == 91) { bits = 32; b = 0xFFu; g = 0xFF00u; r = 0xFF0000u; a = 0xFF000000u; }
            else if (dxgi == 88 || dxgi == 92 || dxgi == 93) { bits = 32; b = 0xFFu; g = 0xFF00u; r = 0xFF0000u; a = 0; }
            else { error = "DDS format DXGI " + std::to_string(dxgi) + " is not supported (use DXT1, DXT5, BC7 or RGBA)"; return false; }
        } else {
            error = "DDS format is not supported (use DXT1, DXT5, BC7 or RGBA)";
            return false;
        }
    } else if (flags & 0x20000u) {  // DDPF_LUMINANCE
        g = b = r;
    } else if (!(flags & 0x40u)) {  // DDPF_RGB
        error = "DDS format is not supported (use DXT1, DXT5, BC7 or RGBA)";
        return false;
    }

    const size_t pixels = size_t(out.width) * out.height;
    if (block != Block::None) {
        const size_t blocks = size_t((out.width + 3) / 4) * ((out.height + 3) / 4);
        if (size - offset < blocks * ((block == Block::Bc1 || block == Block::Bc4) ? 8 : 16)) {
            error = "DDS file is cut short";
            return false;
        }
        out.rgba.resize(pixels * 4);
        decode_blocks(block, data + offset, out);
        return true;
    }
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
        error = "DDS with " + std::to_string(bits) + " bits per pixel is not supported";
        return false;
    }
    const size_t bytes = bits / 8;
    if (size - offset < pixels * bytes) {
        error = "DDS file is cut short";
        return false;
    }
    out.rgba.resize(pixels * 4);
    const uint8_t* src = data + offset;
    for (size_t i = 0; i < pixels; ++i, src += bytes) {
        uint32_t v = 0;
        for (size_t k = 0; k < bytes; ++k) v |= uint32_t(src[k]) << (8 * k);
        uint8_t* px = &out.rgba[i * 4];
        px[0] = channel(v, r, 0);
        px[1] = channel(v, g, 0);
        px[2] = channel(v, b, 0);
        px[3] = channel(v, a, 255);
    }
    return true;
}

Image half_size(const Image& src) {
    Image out;
    out.width = std::max(1u, src.width / 2);
    out.height = std::max(1u, src.height / 2);
    out.rgba.resize(size_t(out.width) * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y) {
        const uint32_t y0 = std::min(y * 2, src.height - 1), y1 = std::min(y * 2 + 1, src.height - 1);
        for (uint32_t x = 0; x < out.width; ++x) {
            const uint32_t x0 = std::min(x * 2, src.width - 1), x1 = std::min(x * 2 + 1, src.width - 1);
            const uint8_t* p[4] = {&src.rgba[(size_t(y0) * src.width + x0) * 4], &src.rgba[(size_t(y0) * src.width + x1) * 4],
                                   &src.rgba[(size_t(y1) * src.width + x0) * 4], &src.rgba[(size_t(y1) * src.width + x1) * 4]};
            const uint32_t alpha = p[0][3] + p[1][3] + p[2][3] + p[3][3];
            uint8_t* d = &out.rgba[(size_t(y) * out.width + x) * 4];
            for (int c = 0; c < 3; ++c) {
                if (alpha) {
                    uint32_t sum = 0;
                    for (const uint8_t* q : p) sum += uint32_t(q[c]) * q[3];
                    d[c] = static_cast<uint8_t>((sum + alpha / 2) / alpha);
                } else {
                    d[c] = static_cast<uint8_t>((p[0][c] + p[1][c] + p[2][c] + p[3][c] + 2) / 4);
                }
            }
            d[3] = static_cast<uint8_t>((alpha + 2) / 4);
        }
    }
    return out;
}

std::vector<uint8_t> encode_pvr(const Image& image) {
    const Image half = half_size(image);
    std::vector<uint8_t> out;
    out.reserve(52 + image.rgba.size() + half.rgba.size());
    put_u32(out, 52);  // header size
    put_u32(out, image.height);
    put_u32(out, image.width);
    put_u32(out, 1);                   // levels below the first one
    put_u32(out, 0x12u | 0x100u);      // RGBA 8888, with mip levels: the game then asks for a mip filter
    put_u32(out, static_cast<uint32_t>(image.rgba.size() + half.rgba.size()));
    put_u32(out, 32);                  // bits per pixel
    put_u32(out, 0x000000FFu);
    put_u32(out, 0x0000FF00u);
    put_u32(out, 0x00FF0000u);
    put_u32(out, 0xFF000000u);
    put_u32(out, 0x21525650u);         // "PVR!"
    put_u32(out, 1);                   // surfaces
    out.insert(out.end(), image.rgba.begin(), image.rgba.end());
    out.insert(out.end(), half.rgba.begin(), half.rgba.end());
    return out;
}

std::vector<uint8_t> encode_png(const Image& image) {
    std::vector<uint8_t> raw;
    const size_t row = size_t(image.width) * 4;
    raw.reserve((row + 1) * image.height);
    for (uint32_t y = 0; y < image.height; ++y) {
        raw.push_back(0);  // no filter
        raw.insert(raw.end(), image.rgba.begin() + row * y, image.rgba.begin() + row * (y + 1));
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    for (size_t pos = 0; pos < raw.size();) {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);  // stored block, last or not
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    uint32_t s1 = 1, s2 = 0;
    for (const uint8_t v : raw) {
        s1 = (s1 + v) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    put_u32_be(z, (s2 << 16) | s1);

    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> head;
    put_u32_be(head, image.width);
    put_u32_be(head, image.height);
    head.insert(head.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA
    put_png_chunk(out, "IHDR", head);
    put_png_chunk(out, "IDAT", z);
    put_png_chunk(out, "IEND", {});
    return out;
}

std::string converted_texture(const std::string& source, const std::string& extension) {
    static std::mutex mutex;
    static std::set<std::string> refused;
    static std::atomic<uint32_t> serial{0};
    const std::string name = cache_name(source, extension);
    if (name.empty()) return {};
    const fs::path target = fs::path(kCacheDir) / name;
    std::error_code ec;
    if (fs::exists(target, ec)) return target.generic_string();
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (refused.count(name)) return {};
    }

    Image image;
    std::string error;
    bool ok = load_image(source, image, error);
    if (ok) {
        const std::vector<uint8_t> bytes = extension == ".png" ? encode_png(image) : encode_pvr(image);
        fs::create_directories(kCacheDir, ec);
        // Written under another name first: the game never sees half a file, even with two loads at once.
        const fs::path part = fs::path(kCacheDir) / (name + "." + std::to_string(serial.fetch_add(1)) + ".part");
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.close();
        if (file) fs::rename(part, target, ec);
        if (!file || (ec && !fs::exists(target, ec))) {
            fs::remove(part, ec);
            error = std::string("no copy could be written in ") + kCacheDir;
            ok = false;
        }
    }
    if (ok) return target.generic_string();
    std::lock_guard<std::mutex> lock(mutex);
    if (refused.insert(name).second) std::cerr << "[ModLoader] " << source << " ignored: " << error << ".\n";
    return {};
}

void clean_texture_cache(const std::vector<std::string>& sources) {
    std::error_code ec;
    if (!fs::is_directory(kCacheDir, ec)) return;
    std::set<std::string> wanted;
    for (const std::string& s : sources) {
        wanted.insert(cache_name(s, ".pvr"));
        wanted.insert(cache_name(s, ".png"));
    }
    std::vector<fs::path> old;
    for (fs::directory_iterator it(kCacheDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && !wanted.count(it->path().filename().string())) old.push_back(it->path());
    }
    for (const fs::path& p : old) fs::remove(p, ec);
}

} // namespace lcs::vfs
