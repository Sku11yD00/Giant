// The image files the texture library reads beyond stb_image's own: DDS (its
// largest level, block-compressed or plain 8-bit) into RGBA8, and high
// dynamic range pictures (Radiance .hdr through stb_image, OpenEXR through
// tinyexr) into linear float RGBA, with a tone map to look at one.
#include "giant/texture/texture.h"

#include <bc7decomp.h>
#include <rgbcx.h>
#include <stb_image.h>
#include <tinyexr.h>

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace giant::texture {

namespace {

u32 get32(std::span<const u8> b, usize at) {
    u32 v = 0;
    for (u32 i = 0; i < 4; ++i) v |= static_cast<u32>(b[at + i]) << (i * 8);
    return v;
}

constexpr u32 four_cc(char a, char b, char c, char d) {
    return static_cast<u32>(static_cast<u8>(a)) | static_cast<u32>(static_cast<u8>(b)) << 8 |
           static_cast<u32>(static_cast<u8>(c)) << 16 | static_cast<u32>(static_cast<u8>(d)) << 24;
}

enum class DdsLayout { none, bc1, bc2, bc3, bc4, bc5, bc7, rgba8, bgra8, bgrx8, a8, masks };

// A channel's value from a plain texel by its mask (0: none), spread to 0..255 (in 64 bits: a
// 32-bit mask's top value times 255 does not fit in 32).
u8 by_mask(u32 texel, u32 mask, u8 none) {
    if (mask == 0) return none;
    const int shift = std::countr_zero(mask);
    const u64 max = mask >> shift;
    const u64 v = (texel & mask) >> shift;
    return static_cast<u8>((v * 255u + max / 2) / max);
}

// A BC2 or BC3 block's colour half (8 bytes) into 16 RGBA texels' RGB: always the four-colour
// mode, whatever order its ends are in (as D3D10 and later hardware read them; BC1's three-colour
// mode with see-through black is BC1's alone).
void colour_block_4(const u8* src, u8* px) {
    const auto unpack = [](u32 c, u8* out) {
        const u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        out[0] = static_cast<u8>((r << 3) | (r >> 2));
        out[1] = static_cast<u8>((g << 2) | (g >> 4));
        out[2] = static_cast<u8>((b << 3) | (b >> 2));
    };
    u8 c[4][3];
    unpack(static_cast<u32>(src[0]) | static_cast<u32>(src[1]) << 8, c[0]);
    unpack(static_cast<u32>(src[2]) | static_cast<u32>(src[3]) << 8, c[1]);
    for (int k = 0; k < 3; ++k) {
        c[2][k] = static_cast<u8>((2 * c[0][k] + c[1][k] + 1) / 3);
        c[3][k] = static_cast<u8>((c[0][k] + 2 * c[1][k] + 1) / 3);
    }
    const u32 bits = static_cast<u32>(src[4]) | static_cast<u32>(src[5]) << 8 | static_cast<u32>(src[6]) << 16 | static_cast<u32>(src[7]) << 24;
    for (u32 i = 0; i < 16; ++i) {
        const u32 index = (bits >> (i * 2)) & 3;
        for (int k = 0; k < 3; ++k) px[i * 4 + static_cast<u32>(k)] = c[index][k];
    }
}

} // namespace

bool is_dds(std::span<const u8> file) {
    return file.size() >= 4 && std::memcmp(file.data(), "DDS ", 4) == 0;
}

bool decode_dds(std::span<const u8> file, Image& out, std::string& error) {
    out = {};
    if (!is_dds(file) || file.size() < 128 || get32(file, 4) != 124) {
        error = "not a DDS file";
        return false;
    }
    const u32 height = get32(file, 12);
    const u32 width = get32(file, 16);
    const u32 pf_flags = get32(file, 80);
    const u32 fourcc = get32(file, 84);
    const u32 bits = get32(file, 88);
    const u32 masks[4] = {get32(file, 92), get32(file, 96), get32(file, 100), get32(file, 104)};
    usize data = 128;
    DdsLayout layout = DdsLayout::none;
    constexpr u32 k_four_cc = 0x4;
    constexpr u32 k_rgb = 0x40;
    constexpr u32 k_alpha_pixels = 0x1;
    constexpr u32 k_alpha_only = 0x2; // (DDPF_ALPHA: A8 and the like, alpha and nothing else)
    constexpr u32 k_luminance = 0x20000;
    if ((pf_flags & k_four_cc) != 0) {
        if (fourcc == four_cc('D', 'X', '1', '0')) {
            if (file.size() < 148) {
                error = "the DDS file is cut short";
                return false;
            }
            data = 148; // (an array's first picture comes first)
            switch (get32(file, 128)) {
            case 71: case 72: layout = DdsLayout::bc1; break;
            case 74: case 75: layout = DdsLayout::bc2; break;
            case 77: case 78: layout = DdsLayout::bc3; break;
            case 80: layout = DdsLayout::bc4; break;
            case 83: layout = DdsLayout::bc5; break;
            case 98: case 99: layout = DdsLayout::bc7; break;
            case 28: case 29: layout = DdsLayout::rgba8; break;
            case 87: case 91: layout = DdsLayout::bgra8; break;
            case 88: case 93: layout = DdsLayout::bgrx8; break;
            case 65: layout = DdsLayout::a8; break;
            case 94: case 95: case 96:
                error = "a BC6H (high dynamic range) DDS is not one this reads";
                return false;
            default:
                error = "the DDS file's DXGI format " + std::to_string(get32(file, 128)) + " is not one this reads";
                return false;
            }
        } else if (fourcc == four_cc('D', 'X', 'T', '1')) {
            layout = DdsLayout::bc1;
        } else if (fourcc == four_cc('D', 'X', 'T', '2') || fourcc == four_cc('D', 'X', 'T', '3')) {
            layout = DdsLayout::bc2;
        } else if (fourcc == four_cc('D', 'X', 'T', '4') || fourcc == four_cc('D', 'X', 'T', '5')) {
            layout = DdsLayout::bc3;
        } else if (fourcc == four_cc('A', 'T', 'I', '1') || fourcc == four_cc('B', 'C', '4', 'U')) {
            layout = DdsLayout::bc4;
        } else if (fourcc == four_cc('A', 'T', 'I', '2') || fourcc == four_cc('B', 'C', '5', 'U')) {
            layout = DdsLayout::bc5;
        } else {
            error = "the DDS file's compression is not one this reads";
            return false;
        }
    } else if ((pf_flags & (k_rgb | k_luminance | k_alpha_pixels | k_alpha_only)) != 0 && (bits == 32 || bits == 24 || bits == 16 || bits == 8)) {
        layout = DdsLayout::masks;
    } else {
        error = "the DDS file's texel layout is not one this reads";
        return false;
    }
    if (width == 0 || height == 0 || width > 16384 || height > 16384) {
        error = "an image is 1 to 16384 texels a side";
        return false;
    }
    const std::span<const u8> texels = file.subspan(data);
    out.width = width;
    out.height = height;
    const bool blocks = layout != DdsLayout::rgba8 && layout != DdsLayout::bgra8 && layout != DdsLayout::bgrx8 &&
                        layout != DdsLayout::a8 && layout != DdsLayout::masks;
    if (blocks) {
        const u32 block = layout == DdsLayout::bc1 || layout == DdsLayout::bc4 ? 8 : 16;
        const u32 blocks_x = (width + 3) / 4;
        const u32 blocks_y = (height + 3) / 4;
        if (texels.size() < usize{blocks_x} * blocks_y * block) {
            out = {};
            error = "the DDS file is cut short";
            return false;
        }
        out.rgba.assign(usize{width} * height * 4, 0);
        for (u32 by = 0; by < blocks_y; ++by) {
            for (u32 bx = 0; bx < blocks_x; ++bx) {
                const u8* src = texels.data() + (usize{by} * blocks_x + bx) * block;
                u8 px[64] = {};
                switch (layout) {
                case DdsLayout::bc1:
                    rgbcx::unpack_bc1(src, px, true);
                    break;
                case DdsLayout::bc2:
                    colour_block_4(src + 8, px);
                    for (u32 i = 0; i < 16; ++i) {
                        const u32 a = (src[i / 2] >> ((i & 1) * 4)) & 0xf;
                        px[i * 4 + 3] = static_cast<u8>(a * 17);
                    }
                    break;
                case DdsLayout::bc3:
                    colour_block_4(src + 8, px);
                    rgbcx::unpack_bc4(src, px + 3, 4); // (its alpha half)
                    break;
                case DdsLayout::bc4:
                    rgbcx::unpack_bc4(src, px, 4);
                    for (u32 i = 0; i < 16; ++i) {
                        px[i * 4 + 1] = px[i * 4 + 2] = px[i * 4];
                        px[i * 4 + 3] = 255;
                    }
                    break;
                case DdsLayout::bc5:
                    rgbcx::unpack_bc5(src, px, 0, 1, 4);
                    for (u32 i = 0; i < 16; ++i) {
                        px[i * 4 + 2] = 0;
                        px[i * 4 + 3] = 255;
                    }
                    break;
                case DdsLayout::bc7: {
                    bc7decomp::color_rgba c[16];
                    bc7decomp::unpack_bc7(src, c);
                    for (u32 i = 0; i < 16; ++i) {
                        for (u32 k = 0; k < 4; ++k) px[i * 4 + k] = c[i][k];
                    }
                    break;
                }
                default:
                    break;
                }
                for (u32 y = 0; y < 4; ++y) {
                    for (u32 x = 0; x < 4; ++x) {
                        const u32 tx = bx * 4 + x;
                        const u32 ty = by * 4 + y;
                        if (tx < width && ty < height) std::memcpy(&out.rgba[(usize{ty} * width + tx) * 4], px + (y * 4 + x) * 4, 4);
                    }
                }
            }
        }
        return true;
    }
    const u32 bytes = layout == DdsLayout::masks ? bits / 8 : layout == DdsLayout::a8 ? 1 : 4;
    // Its rows as tight as they go, unless the header gives a pitch past that (some writers pad
    // 24-bit rows to 4 bytes).
    usize row = usize{width} * bytes;
    constexpr u32 k_pitch = 0x8;
    if ((get32(file, 8) & k_pitch) != 0 && get32(file, 20) > row && get32(file, 20) <= row + 3) row = get32(file, 20);
    if (texels.size() < row * (height - 1) + usize{width} * bytes) {
        out = {};
        error = "the DDS file is cut short";
        return false;
    }
    out.rgba.resize(usize{width} * height * 4);
    for (usize i = 0, n = usize{width} * height; i < n; ++i) {
        const u8* s = texels.data() + (i / width) * row + (i % width) * bytes;
        u8* d = &out.rgba[i * 4];
        switch (layout) {
        case DdsLayout::rgba8: std::memcpy(d, s, 4); break;
        case DdsLayout::bgra8: d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3]; break;
        case DdsLayout::bgrx8: d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255; break;
        case DdsLayout::a8: d[0] = d[1] = d[2] = 255; d[3] = s[0]; break;
        default: {
            u32 texel = 0;
            for (u32 k = 0; k < bytes; ++k) texel |= static_cast<u32>(s[k]) << (k * 8);
            if ((pf_flags & k_luminance) != 0) {
                d[0] = d[1] = d[2] = by_mask(texel, masks[0], 0);
            } else if ((pf_flags & k_rgb) != 0) {
                d[0] = by_mask(texel, masks[0], 0);
                d[1] = by_mask(texel, masks[1], 0);
                d[2] = by_mask(texel, masks[2], 0);
            } else {
                d[0] = d[1] = d[2] = 255; // (alpha only: white, its alpha below)
            }
            d[3] = (pf_flags & (k_alpha_pixels | k_alpha_only)) != 0 ? by_mask(texel, masks[3], 255) : 255;
            break;
        }
        }
    }
    return true;
}

bool is_hdr_image(std::span<const u8> file) {
    static constexpr u8 k_exr[4] = {0x76, 0x2f, 0x31, 0x01};
    if (file.size() >= 4 && std::memcmp(file.data(), k_exr, 4) == 0) return true;
    return file.size() >= 6 && (std::memcmp(file.data(), "#?RADIANCE", std::min<usize>(file.size(), 10)) == 0 ||
                                std::memcmp(file.data(), "#?RGBE", 6) == 0);
}

bool decode_hdr_image(std::span<const u8> file, HdrImage& out, std::string& error, u64 max_texels) {
    out = {};
    if (file.empty() || file.size() > static_cast<usize>(INT_MAX)) {
        error = "an image file is 1 byte to 2 GiB";
        return false;
    }
    if (!is_hdr_image(file)) {
        error = "not a Radiance HDR or OpenEXR file";
        return false;
    }
    const auto fits = [&](i64 w, i64 h) {
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
            error = "an image is 1 to 16384 texels a side";
            return false;
        }
        if (static_cast<u64>(w) * static_cast<u64>(h) > max_texels) {
            error = "the image is too big to read here (" + std::to_string(w) + " x " + std::to_string(h) + ")";
            return false;
        }
        return true;
    };
    const int length = static_cast<int>(file.size());
    if (file[0] == '#') {
        int w = 0, h = 0, channels = 0;
        if (stbi_info_from_memory(file.data(), length, &w, &h, &channels) == 0) {
            error = std::string("the HDR file could not be read: ") + stbi_failure_reason();
            return false;
        }
        if (!fits(w, h)) return false;
        float* texels = stbi_loadf_from_memory(file.data(), length, &w, &h, &channels, 4);
        if (texels == nullptr) {
            error = std::string("the HDR file could not be decoded: ") + stbi_failure_reason();
            return false;
        }
        out.width = static_cast<u32>(w);
        out.height = static_cast<u32>(h);
        out.rgba.assign(texels, texels + usize{out.width} * out.height * 4);
        stbi_image_free(texels);
        return true;
    }
    // OpenEXR: its size read from the header first (no big file decoded only to be refused).
    EXRVersion version{};
    if (ParseEXRVersionFromMemory(&version, file.data(), file.size()) != TINYEXR_SUCCESS) {
        error = "the EXR file's version could not be read";
        return false;
    }
    if (version.multipart != 0 || version.non_image != 0) {
        error = "multi-part and deep EXR files are not ones this reads";
        return false;
    }
    // (Its own steps, not LoadEXRFromMemory: that one leaks what it read when a file is refused.)
    EXRHeader header;
    InitEXRHeader(&header);
    const char* message = nullptr;
    const auto refuse = [&](const std::string& why, EXRImage* image) {
        error = why + (message != nullptr ? std::string(": ") + message : std::string());
        FreeEXRErrorMessage(message);
        if (image != nullptr) FreeEXRImage(image);
        FreeEXRHeader(&header);
        out = {};
        return false;
    };
    if (ParseEXRHeaderFromMemory(&header, &version, file.data(), file.size(), &message) != TINYEXR_SUCCESS) {
        return refuse("the EXR file's header could not be read", nullptr);
    }
    const i64 w = static_cast<i64>(header.data_window.max_x) - header.data_window.min_x + 1;
    const i64 h = static_cast<i64>(header.data_window.max_y) - header.data_window.min_y + 1;
    if (!fits(w, h)) {
        const std::string why = error;
        return refuse(why, nullptr);
    }
    // Its R, G, B and A (a file of one channel: that one, grey), each read as 32-bit float.
    int index[4] = {-1, -1, -1, -1};
    for (int c = 0; c < header.num_channels; ++c) {
        static constexpr const char* k_names[4] = {"R", "G", "B", "A"};
        for (int k = 0; k < 4; ++k) {
            if (std::strcmp(header.channels[c].name, k_names[k]) == 0) index[k] = c;
        }
    }
    if (header.num_channels == 1) index[0] = index[1] = index[2] = 0;
    // What tinyexr will hold, refused before it is asked for: every channel at its size (those it
    // reads as float, 4 bytes), within the RGBA float budget; tiles of a sensible size and count; no
    // rip maps (each level of each axis decoded). Untrusted files ask for anything otherwise.
    u64 held = 0;
    for (int c = 0; c < header.num_channels; ++c) {
        const bool wanted = c == index[0] || c == index[1] || c == index[2] || c == index[3];
        if (wanted && header.pixel_types[c] == TINYEXR_PIXELTYPE_HALF) header.requested_pixel_types[c] = TINYEXR_PIXELTYPE_FLOAT;
        held += static_cast<u64>(w) * static_cast<u64>(h) * (header.requested_pixel_types[c] == TINYEXR_PIXELTYPE_HALF ? 2u : 4u);
    }
    if (held > max_texels * 16u) return refuse("the EXR file holds too much to read here (" + std::to_string(header.num_channels) + " channels)", nullptr);
    if (header.tiled != 0) {
        const i64 tw = header.tile_size_x, th = header.tile_size_y;
        if (tw < 1 || th < 1 || tw > 65536 || th > 65536) return refuse("the EXR file's tiles are not a size this reads", nullptr);
        const u64 tiles = static_cast<u64>((w + tw - 1) / tw) * static_cast<u64>((h + th - 1) / th);
        if (tiles > (u64{1} << 16) || static_cast<u64>(tw) * static_cast<u64>(th) * 4u * static_cast<u64>(header.num_channels) > max_texels * 16u) {
            return refuse("the EXR file's tiles are too many or too big to read here", nullptr);
        }
        if (header.tile_level_mode == TINYEXR_TILE_RIPMAP_LEVELS) return refuse("a rip-mapped EXR file is not one this reads", nullptr);
    }
    if (index[0] < 0 || index[1] < 0 || index[2] < 0) return refuse("the EXR file has no R, G and B channels", nullptr);
    for (int k = 0; k < 4; ++k) {
        if (index[k] >= 0 && header.pixel_types[index[k]] == TINYEXR_PIXELTYPE_UINT) {
            return refuse("the EXR file's colour channels are whole numbers, not ones this reads", nullptr);
        }
    }
    EXRImage image;
    InitEXRImage(&image);
    if (LoadEXRImageFromMemory(&image, &header, file.data(), file.size(), &message) != TINYEXR_SUCCESS) {
        return refuse("the EXR file could not be decoded", nullptr); // (it frees what it read itself)
    }
    if (image.width != w || image.height != h) return refuse("the EXR file's size does not match its header", &image);
    out.width = static_cast<u32>(w);
    out.height = static_cast<u32>(h);
    out.rgba.assign(usize{out.width} * out.height * 4, 1.0f);
    const auto copy = [&](unsigned char** channels, usize src, usize dst) {
        for (int k = 0; k < 4; ++k) {
            if (index[k] >= 0) out.rgba[dst * 4 + static_cast<usize>(k)] = reinterpret_cast<const float*>(channels[index[k]])[src];
        }
    };
    if (header.tiled != 0) {
        const usize tw = static_cast<usize>(header.tile_size_x);
        const usize th = static_cast<usize>(header.tile_size_y);
        for (int t = 0; t < image.num_tiles; ++t) {
            const EXRTile& tile = image.tiles[t];
            for (usize j = 0; j < static_cast<usize>(tile.height); ++j) {
                for (usize i = 0; i < static_cast<usize>(tile.width); ++i) {
                    const usize x = static_cast<usize>(tile.offset_x) * tw + i;
                    const usize y = static_cast<usize>(tile.offset_y) * th + j;
                    if (x < out.width && y < out.height) copy(tile.images, j * tw + i, y * out.width + x);
                }
            }
        }
    } else {
        for (usize i = 0, n = usize{out.width} * out.height; i < n; ++i) copy(image.images, i, i);
    }
    FreeEXRImage(&image);
    FreeEXRHeader(&header);
    return true;
}

Image tone_map_preview(const HdrImage& image) {
    Image out;
    const usize n = usize{image.width} * image.height;
    if (n == 0 || image.rgba.size() != n * 4) return out;
    out.width = image.width;
    out.height = image.height;
    out.rgba.resize(n * 4);
    // Exposed so the log-average brightness is middle grey (as a camera's meter), then a Reinhard
    // curve on brightness (colours keep their hue), sRGB-encoded.
    double log_sum = 0.0;
    usize counted = 0;
    const usize step = std::max<usize>(1, n / 65536); // (a sample of at most some 65,000 texels meters it)
    for (usize i = 0; i < n; i += step) {
        const float* p = &image.rgba[i * 4];
        const float l = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        if (!std::isfinite(l)) continue;
        log_sum += std::log(1e-4 + std::max(0.0f, l));
        ++counted;
    }
    const double average = counted > 0 ? std::exp(log_sum / static_cast<double>(counted)) : 0.18;
    const float exposure = static_cast<float>(0.18 / std::max(average, 1e-4));
    const auto encode = [](float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        return static_cast<u8>(std::lround(s * 255.0f));
    };
    for (usize i = 0; i < n; ++i) {
        const float* p = &image.rgba[i * 4];
        float rgb[3];
        for (int c = 0; c < 3; ++c) rgb[c] = std::isfinite(p[c]) ? std::min(std::max(0.0f, p[c]) * exposure, 1e30f) : 0.0f;
        const float l = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
        const float scale = l > 0.0f ? (l / (1.0f + l)) / l : 0.0f;
        u8* d = &out.rgba[i * 4];
        for (int c = 0; c < 3; ++c) d[c] = encode(rgb[c] * scale);
        d[3] = std::isfinite(p[3]) ? static_cast<u8>(std::lround(std::clamp(p[3], 0.0f, 1.0f) * 255.0f)) : 255;
    }
    return out;
}

} // namespace giant::texture
