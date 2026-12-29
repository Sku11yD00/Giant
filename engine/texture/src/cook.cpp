// Decoding images, block compression, and the .gtex file.
#include "giant/core/jobs.h"
#include "giant/texture/texture.h"

#include <bc7decomp.h>
#include <bc7enc.h>
#include <rgbcx.h>
#include <stb_image.h>
#include <webp/decode.h>
#define ZSTD_STATIC_LINKING_ONLY // (ZSTD_getFrameHeader: zstd is linked in, never a shared library)
#include <zstd.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <istream>
#include <memory>
#include <mutex>

namespace giant::texture {

namespace {

void init_encoders() {
    static std::once_flag once;
    std::call_once(once, [] {
        rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
        bc7enc_compress_block_init();
    });
}

rhi::Format format_for(const CookOptions& options) {
    switch (options.kind) {
    case Kind::color: return options.small ? rhi::Format::bc1_srgb : rhi::Format::bc7_srgb;
    case Kind::normal: return rhi::Format::bc5_unorm;
    case Kind::roughness_metal: return rhi::Format::bc5_unorm;
    case Kind::mask: return rhi::Format::bc4_unorm;
    case Kind::flow: return rhi::Format::bc5_unorm;
    }
    return rhi::Format::unknown;
}

// One 4x4 block of a level, edge texels repeated past its right and bottom.
void gather_block(const Image& level, u32 bx, u32 by, u8 out[64]) {
    for (u32 y = 0; y < 4; ++y) {
        const u32 sy = std::min(by * 4 + y, level.height - 1);
        for (u32 x = 0; x < 4; ++x) {
            const u32 sx = std::min(bx * 4 + x, level.width - 1);
            std::memcpy(out + (y * 4 + x) * 4, &level.rgba[(usize{sy} * level.width + sx) * 4], 4);
        }
    }
}

void encode_block(rhi::Format format, const u8 pixels[64], u8* dst) {
    switch (format) {
    case rhi::Format::bc1_srgb:
    case rhi::Format::bc1_unorm:
        rgbcx::encode_bc1(10, dst, pixels, true, false);
        break;
    case rhi::Format::bc4_unorm:
        rgbcx::encode_bc4_hq(dst, pixels, 4);
        break;
    case rhi::Format::bc5_unorm:
        rgbcx::encode_bc5_hq(dst, pixels, 0, 1, 4);
        break;
    case rhi::Format::bc7_srgb:
    case rhi::Format::bc7_unorm: {
        bc7enc_compress_block_params params;
        bc7enc_compress_block_params_init(&params); // colour error judged as the eye sees it
        bc7enc_compress_block(dst, pixels, &params);
        break;
    }
    default:
        break;
    }
}

// Whether cooking gives this kind this format: anything else read from a
// file would be sampled in the wrong colour space or channels.
bool cooks_to(Kind kind, rhi::Format format) {
    switch (kind) {
    case Kind::color: return format == rhi::Format::bc7_srgb || format == rhi::Format::bc1_srgb;
    case Kind::normal:
    case Kind::roughness_metal:
    case Kind::flow: return format == rhi::Format::bc5_unorm;
    case Kind::mask: return format == rhi::Format::bc4_unorm;
    }
    return false;
}

constexpr u64 k_fnv_offset = 1469598103934665603ull;

u64 hash_bytes(std::span<const u8> bytes, u64 h = k_fnv_offset) {
    // FNV-1a over 8-byte words, then the tail bytes.
    const usize words = bytes.size() / 8;
    for (usize i = 0; i < words; ++i) {
        u64 w = 0;
        std::memcpy(&w, bytes.data() + i * 8, 8);
        h = (h ^ w) * 1099511628211ull;
    }
    for (usize i = words * 8; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 1099511628211ull;
    return h;
}

// Format codes in files, fixed whatever rhi's enum becomes.
struct FileFormat {
    u32 code;
    rhi::Format format;
};
constexpr FileFormat k_file_formats[] = {
    {1, rhi::Format::rgba8_unorm}, {2, rhi::Format::rgba8_srgb}, {3, rhi::Format::bc1_unorm},
    {4, rhi::Format::bc1_srgb},    {5, rhi::Format::bc4_unorm},  {6, rhi::Format::bc5_unorm},
    {7, rhi::Format::bc7_unorm},   {8, rhi::Format::bc7_srgb},
};

void put32(u8* p, u32 v) {
    for (u32 i = 0; i < 4; ++i) p[i] = static_cast<u8>(v >> (i * 8));
}
void put64(u8* p, u64 v) {
    for (u32 i = 0; i < 8; ++i) p[i] = static_cast<u8>(v >> (i * 8));
}
u32 get32(const u8* p) {
    u32 v = 0;
    for (u32 i = 0; i < 4; ++i) v |= static_cast<u32>(p[i]) << (i * 8);
    return v;
}
u64 get64(const u8* p) {
    u64 v = 0;
    for (u32 i = 0; i < 8; ++i) v |= static_cast<u64>(p[i]) << (i * 8);
    return v;
}

constexpr u8 k_magic[4] = {'G', 'T', 'E', 'X'};

// A WebP file (glTF's EXT_texture_webp) by its first bytes.
bool is_webp_image(std::span<const u8> file) {
    return file.size() >= 12 && std::memcmp(file.data(), "RIFF", 4) == 0 && std::memcmp(file.data() + 8, "WEBP", 4) == 0;
}

// Its first picture (an animation's first frame is not read: refused), as RGBA8.
bool decode_webp(std::span<const u8> file, Image& out, std::string& error) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(file.data(), file.size(), &features) != VP8_STATUS_OK) {
        error = "the WebP image could not be read";
        return false;
    }
    if (features.has_animation != 0) {
        error = "an animated WebP is not an image a material takes";
        return false;
    }
    if (features.width <= 0 || features.height <= 0 || features.width > 16384 || features.height > 16384) {
        error = "an image is 1 to 16384 texels a side";
        return false;
    }
    out.width = static_cast<u32>(features.width);
    out.height = static_cast<u32>(features.height);
    out.rgba.resize(usize{out.width} * out.height * 4);
    if (WebPDecodeRGBAInto(file.data(), file.size(), out.rgba.data(), out.rgba.size(), static_cast<int>(out.width * 4)) == nullptr) {
        out = {};
        error = "the WebP image could not be decoded";
        return false;
    }
    return true;
}

} // namespace

bool decode_image(std::span<const u8> file, Image& out, std::string& error) {
    out = {};
    if (is_dds(file)) return decode_dds(file, out, error);
    if (is_hdr_image(file)) {
        error = "a high dynamic range image (HDR or EXR) is not one a material takes";
        return false;
    }
    if (file.empty() || file.size() > static_cast<usize>(INT_MAX)) {
        error = "an image file is 1 byte to 2 GiB";
        return false;
    }
    const int length = static_cast<int>(file.size());
    int w = 0;
    int h = 0;
    int channels = 0;
    if (is_webp_image(file)) return decode_webp(file, out, error);
    if (stbi_info_from_memory(file.data(), length, &w, &h, &channels) == 0) {
        error = std::string("not a PNG, JPEG, WebP, TGA or BMP image this reads: ") + stbi_failure_reason();
        return false;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        error = "an image is 1 to 16384 texels a side";
        return false;
    }
    stbi_uc* pixels = stbi_load_from_memory(file.data(), length, &w, &h, &channels, 4);
    if (pixels == nullptr) {
        error = std::string("the image could not be decoded: ") + stbi_failure_reason();
        return false;
    }
    out.width = static_cast<u32>(w);
    out.height = static_cast<u32>(h);
    out.rgba.assign(pixels, pixels + usize{out.width} * out.height * 4);
    stbi_image_free(pixels);
    return true;
}

bool decode_grey16(std::span<const u8> file, Grey16& out, std::string& error) {
    out = {};
    if (is_hdr_image(file)) {
        error = "a high dynamic range image (HDR or EXR) is not one this reads as levels";
        return false;
    }
    if (file.empty() || file.size() > static_cast<usize>(INT_MAX)) {
        error = "an image file is 1 byte to 2 GiB";
        return false;
    }
    const int length = static_cast<int>(file.size());
    int w = 0;
    int h = 0;
    int channels = 0;
    if (is_webp_image(file)) {
        // (WebP holds 8 bits a channel: its grey, spread over the 16.)
        Image image;
        if (!decode_webp(file, image, error)) return false;
        out.width = image.width;
        out.height = image.height;
        out.levels.resize(usize{image.width} * image.height);
        for (usize i = 0; i < out.levels.size(); ++i) {
            const u8* p = &image.rgba[i * 4];
            out.levels[i] = static_cast<u16>(((p[0] * 77u + p[1] * 150u + p[2] * 29u) >> 8) * 257u);
        }
        return true;
    }
    if (stbi_info_from_memory(file.data(), length, &w, &h, &channels) == 0) {
        error = std::string("not a PNG, JPEG, WebP, TGA or BMP image this reads: ") + stbi_failure_reason();
        return false;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        error = "an image is 1 to 16384 texels a side";
        return false;
    }
    stbi_us* levels = stbi_load_16_from_memory(file.data(), length, &w, &h, &channels, 1);
    if (levels == nullptr) {
        error = std::string("the image could not be decoded: ") + stbi_failure_reason();
        return false;
    }
    out.width = static_cast<u32>(w);
    out.height = static_cast<u32>(h);
    out.levels.assign(levels, levels + usize{out.width} * out.height);
    stbi_image_free(levels);
    return true;
}

bool cook(const Image& image, const CookOptions& options, Cooked& out, std::string& error) {
    out = {};
    const std::vector<Image> levels = make_mips(image, options, error);
    if (levels.empty()) return false;
    init_encoders();

    out.kind = options.kind;
    out.desc.width = levels[0].width;
    out.desc.height = levels[0].height;
    out.desc.format = format_for(options);
    out.desc.usage = rhi::TextureUsage::sampled;
    out.desc.name = "cooked texture";
    out.desc.mips = static_cast<u32>(levels.size());
    out.desc.layers = 1;
    if (const char* problem = rhi::texture_desc_problem(out.desc)) {
        error = problem;
        out = {};
        return false;
    }
    out.contents.resize(rhi::texture_bytes(out.desc));

    // Every row of blocks of every level is one piece of work.
    struct Row {
        u32 mip;
        u32 by;
    };
    std::vector<Row> rows;
    for (u32 m = 0; m < out.desc.mips; ++m) {
        const u32 blocks_y = rhi::level_rows(out.desc.format, levels[m].height);
        for (u32 by = 0; by < blocks_y; ++by) rows.push_back({m, by});
    }
    const u32 block = rhi::block_bytes(out.desc.format);
    const auto encode_rows = [&](usize begin, usize end) {
        u8 pixels[64];
        for (usize r = begin; r < end; ++r) {
            const Image& level = levels[rows[r].mip];
            const u64 row_bytes = rhi::level_row_bytes(out.desc.format, level.width);
            u8* dst = out.contents.data() + level_offset(out.desc, 0, rows[r].mip) + row_bytes * rows[r].by;
            const u32 blocks_x = (level.width + 3) / 4;
            for (u32 bx = 0; bx < blocks_x; ++bx) {
                gather_block(level, bx, rows[r].by, pixels);
                encode_block(out.desc.format, pixels, dst + usize{bx} * block);
            }
        }
    };
    if (options.jobs != nullptr) {
        options.jobs->parallel_for(rows.size(), 2, encode_rows);
    } else {
        encode_rows(0, rows.size());
    }
    return true;
}

std::vector<u8> decode_blocks(rhi::Format format, u32 width, u32 height, std::span<const u8> blocks) {
    if (!rhi::is_block_compressed(format) || width == 0 || height == 0 ||
        blocks.size() != rhi::level_bytes(format, width, height)) {
        return {};
    }
    init_encoders();
    std::vector<u8> out(usize{width} * height * 4);
    const u32 block = rhi::block_bytes(format);
    const u32 blocks_x = (width + 3) / 4;
    const u32 blocks_y = (height + 3) / 4;
    for (u32 by = 0; by < blocks_y; ++by) {
        for (u32 bx = 0; bx < blocks_x; ++bx) {
            const u8* src = blocks.data() + (usize{by} * blocks_x + bx) * block;
            u8 px[64] = {};
            switch (format) {
            case rhi::Format::bc1_unorm:
            case rhi::Format::bc1_srgb:
                rgbcx::unpack_bc1(src, px, true);
                break;
            case rhi::Format::bc4_unorm:
                rgbcx::unpack_bc4(src, px, 4);
                for (u32 i = 0; i < 16; ++i) {
                    px[i * 4 + 1] = px[i * 4 + 2] = px[i * 4];
                    px[i * 4 + 3] = 255;
                }
                break;
            case rhi::Format::bc5_unorm:
                rgbcx::unpack_bc5(src, px, 0, 1, 4);
                for (u32 i = 0; i < 16; ++i) {
                    px[i * 4 + 2] = 0;
                    px[i * 4 + 3] = 255;
                }
                break;
            case rhi::Format::bc7_unorm:
            case rhi::Format::bc7_srgb: {
                bc7decomp::color_rgba c[16];
                bc7decomp::unpack_bc7(src, c);
                for (u32 i = 0; i < 16; ++i) {
                    for (u32 k = 0; k < 4; ++k) px[i * 4 + k] = c[i][k];
                }
                break;
            }
            default:
                return {};
            }
            for (u32 y = 0; y < 4; ++y) {
                for (u32 x = 0; x < 4; ++x) {
                    const u32 tx = bx * 4 + x;
                    const u32 ty = by * 4 + y;
                    if (tx < width && ty < height) {
                        std::memcpy(&out[(usize{ty} * width + tx) * 4], px + (y * 4 + x) * 4, 4);
                    }
                }
            }
        }
    }
    return out;
}

u64 level_offset(const rhi::TextureDesc& desc, u32 layer, u32 mip) {
    u64 layer_bytes = 0;
    u64 within = 0;
    for (u32 m = 0; m < desc.mips; ++m) {
        const u64 bytes = rhi::level_bytes(desc.format, std::max(1u, desc.width >> m), std::max(1u, desc.height >> m));
        if (m < mip) within += bytes;
        layer_bytes += bytes;
    }
    return layer_bytes * layer + within;
}

// The bytes the hash covers: the header up to the hash, the level table,
// then the contents as they are once decompressed.
constexpr u32 k_hashed_header_bytes = 48;
constexpr int k_zstd_level = 9; // (19 saves 3% more for 15x the time)

namespace {

// A level's place in the contents: (layer, mip) in rhi's order, layer by layer.
u64 level_size(const rhi::TextureDesc& desc, u32 mip) {
    return rhi::level_bytes(desc.format, std::max(1u, desc.width >> mip), std::max(1u, desc.height >> mip));
}

// The header's fields, checked; `bytes` is the contents' size once decompressed.
bool parse_header(std::span<const u8> file, Cooked& t, u64& bytes, std::string& error) {
    if (file.size() < k_file_header_bytes || std::memcmp(file.data(), k_magic, 4) != 0) {
        error = "not a .gtex texture";
        return false;
    }
    const u8* h = file.data();
    if (get32(h + 4) != k_file_version) {
        error = "a .gtex texture of another version (" + std::to_string(get32(h + 4)) + ")";
        return false;
    }
    const u32 kind = get32(h + 8);
    if (kind > static_cast<u32>(Kind::flow)) {
        error = "a .gtex texture of an unknown kind";
        return false;
    }
    rhi::Format format = rhi::Format::unknown;
    for (const FileFormat& f : k_file_formats) {
        if (f.code == get32(h + 12)) format = f.format;
    }
    const u32 flags = get32(h + 32);
    if (format == rhi::Format::unknown || (flags & ~1u) != 0) {
        error = "a .gtex texture of an unknown format";
        return false;
    }
    if (!cooks_to(static_cast<Kind>(kind), format)) {
        error = "a .gtex texture whose format does not suit its kind";
        return false;
    }
    if (get32(h + 36) != 0 || get64(h + 56) != 0) {
        error = "a .gtex texture with reserved header bytes set";
        return false;
    }
    t = {};
    t.kind = static_cast<Kind>(kind);
    t.desc.width = get32(h + 16);
    t.desc.height = get32(h + 20);
    t.desc.format = format;
    t.desc.usage = rhi::TextureUsage::sampled;
    t.desc.name = "gtex texture";
    t.desc.mips = get32(h + 24);
    t.desc.layers = get32(h + 28);
    t.desc.array = (flags & 1u) != 0;
    if (const char* problem = rhi::texture_desc_problem(t.desc)) {
        error = std::string("a .gtex texture rhi refuses: ") + problem;
        return false;
    }
    bytes = get64(h + 40);
    if (bytes == 0) {
        error = "a .gtex texture without contents";
        return false;
    }
    if (const char* problem = rhi::texture_contents_problem(t.desc, bytes)) {
        error = std::string("a .gtex texture rhi refuses: ") + problem;
        return false;
    }
    return true;
}

// Whether `packed` is exactly one zstd frame of `size` bytes once
// decompressed, carrying its checksum (looked at, not decompressed).
bool level_frame_fits(std::span<const u8> packed, u64 size) {
    ZSTD_FrameHeader header{};
    if (packed.size() > ZSTD_compressBound(static_cast<size_t>(size)) ||
        ZSTD_getFrameHeader(&header, packed.data(), packed.size()) != 0 || header.frameType != ZSTD_frame ||
        header.frameContentSize != size || header.checksumFlag == 0) {
        return false;
    }
    return ZSTD_findFrameCompressedSize(packed.data(), packed.size()) == packed.size();
}

// One level's compressed bytes back into `out` (exactly its size), its
// checksum checked, or false. One decompression context per thread, kept.
bool unpack_level(std::span<const u8> packed, std::span<u8> out) {
    if (!level_frame_fits(packed, out.size())) return false;
    thread_local const std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> context(ZSTD_createDCtx(), &ZSTD_freeDCtx);
    if (context == nullptr) return false;
    const size_t got = ZSTD_decompressDCtx(context.get(), out.data(), out.size(), packed.data(), packed.size());
    return ZSTD_isError(got) == 0 && got == out.size();
}

} // namespace

std::vector<u8> write_file(const Cooked& texture) {
    u32 code = 0;
    for (const FileFormat& f : k_file_formats) {
        if (f.format == texture.desc.format) code = f.code;
    }
    if (code == 0 || !cooks_to(texture.kind, texture.desc.format) || rhi::texture_desc_problem(texture.desc) != nullptr || texture.contents.empty() ||
        rhi::texture_contents_problem(texture.desc, texture.contents.size()) != nullptr) {
        return {};
    }
    const u32 levels = texture.desc.layers * texture.desc.mips;
    const usize table = usize{8} * levels;
    std::vector<u8> file(k_file_header_bytes + table, 0);
    u8* h = file.data();
    std::memcpy(h, k_magic, 4);
    put32(h + 4, k_file_version);
    put32(h + 8, static_cast<u32>(texture.kind));
    put32(h + 12, code);
    put32(h + 16, texture.desc.width);
    put32(h + 20, texture.desc.height);
    put32(h + 24, texture.desc.mips);
    put32(h + 28, texture.desc.layers);
    put32(h + 32, texture.desc.array ? 1u : 0u);
    put64(h + 40, texture.contents.size());
    // Each level its own zstd frame (with its checksum), so a level reads alone.
    ZSTD_CCtx* context = ZSTD_createCCtx();
    if (context == nullptr) return {};
    ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, k_zstd_level);
    ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
    ZSTD_CCtx_setParameter(context, ZSTD_c_contentSizeFlag, 1);
    u64 at = 0;
    bool ok = true;
    for (u32 i = 0; i < levels && ok; ++i) {
        const u64 size = level_size(texture.desc, i % texture.desc.mips);
        const usize before = file.size();
        file.resize(before + ZSTD_compressBound(static_cast<size_t>(size)));
        const size_t packed = ZSTD_compress2(context, file.data() + before, file.size() - before, texture.contents.data() + at,
                                             static_cast<size_t>(size));
        ok = ZSTD_isError(packed) == 0;
        file.resize(ok ? before + packed : before);
        put64(file.data() + k_file_header_bytes + usize{8} * i, ok ? packed : 0);
        at += size;
    }
    ZSTD_freeCCtx(context);
    if (!ok) return {};
    h = file.data();
    const u64 header_hash = hash_bytes(std::span<const u8>(file).subspan(k_file_header_bytes, table),
                                       hash_bytes(std::span<const u8>(h, k_hashed_header_bytes)));
    put64(h + 48, hash_bytes(texture.contents, header_hash));
    return file;
}

bool read_file(std::span<const u8> file, Cooked& out, std::string& error) {
    out = {};
    Cooked t;
    u64 bytes = 0;
    if (!parse_header(file, t, bytes, error)) return false;
    const u64 levels = u64{t.desc.layers} * t.desc.mips;
    const u64 table = 8 * levels;
    if (file.size() < k_file_header_bytes + table) {
        error = "a .gtex texture cut short";
        return false;
    }
    // Every level's frame looked at before anything is made: a cut-short or
    // broken file asks for no memory (a crafted one of the right frames
    // still can, up to zstd's own ratio; the cache is the engine's own).
    const u64 body = file.size() - k_file_header_bytes - table;
    u64 packed_total = 0;
    for (u64 i = 0; i < levels; ++i) {
        const u64 packed = get64(file.data() + k_file_header_bytes + 8 * i);
        if (packed > body - packed_total) {
            error = "a .gtex texture cut short";
            return false;
        }
        const usize from = static_cast<usize>(k_file_header_bytes + table + packed_total);
        if (!level_frame_fits(file.subspan(from, static_cast<usize>(packed)), level_size(t.desc, static_cast<u32>(i % t.desc.mips)))) {
            error = "a .gtex texture whose level " + std::to_string(i) + " does not decompress";
            return false;
        }
        packed_total += packed;
    }
    if (packed_total != body) {
        error = "a .gtex texture with extra bytes";
        return false;
    }
    t.contents.resize(static_cast<usize>(bytes));
    u64 from = k_file_header_bytes + table;
    u64 to = 0;
    for (u64 i = 0; i < levels; ++i) {
        const u64 packed = get64(file.data() + k_file_header_bytes + 8 * i);
        const u64 size = level_size(t.desc, static_cast<u32>(i % t.desc.mips));
        if (to + size > bytes || !unpack_level(file.subspan(static_cast<usize>(from), static_cast<usize>(packed)),
                                               std::span<u8>(t.contents).subspan(static_cast<usize>(to), static_cast<usize>(size)))) {
            error = "a .gtex texture whose level " + std::to_string(i) + " does not decompress";
            return false;
        }
        from += packed;
        to += size;
    }
    const u64 header_hash = hash_bytes(file.subspan(k_file_header_bytes, static_cast<usize>(table)),
                                       hash_bytes(file.first(k_hashed_header_bytes)));
    if (to != bytes || hash_bytes(t.contents, header_hash) != get64(file.data() + 48)) {
        error = "a .gtex texture whose header or contents fail their hash";
        return false;
    }
    out = std::move(t);
    return true;
}

bool read_file_levels(std::istream& in, const rhi::TextureDesc& desc, u32 first_mip, u32 end_mip, std::vector<u8>& out,
                      std::string& error) {
    out.clear();
    std::array<u8, k_file_header_bytes> head{};
    in.seekg(0);
    in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
    Cooked t;
    u64 bytes = 0;
    if (!in || !parse_header(head, t, bytes, error)) {
        if (!in) error = "a .gtex texture cut short";
        return false;
    }
    if (t.desc.width != desc.width || t.desc.height != desc.height || t.desc.format != desc.format ||
        t.desc.mips != desc.mips || t.desc.layers != desc.layers) {
        error = "a .gtex texture other than the one expected";
        return false;
    }
    if (first_mip > end_mip || end_mip > desc.mips) {
        error = "levels past the texture's";
        return false;
    }
    std::vector<u8> table(usize{8} * desc.mips); // (the first layer's levels come first)
    in.read(reinterpret_cast<char*>(table.data()), static_cast<std::streamsize>(table.size()));
    if (!in) {
        error = "a .gtex texture cut short";
        return false;
    }
    u64 at = k_file_header_bytes + u64{8} * desc.layers * desc.mips;
    for (u32 m = 0; m < first_mip; ++m) {
        const u64 length = get64(table.data() + usize{8} * m);
        if (length > ZSTD_compressBound(static_cast<size_t>(level_size(desc, m)))) {
            error = "a .gtex texture whose level table is broken";
            return false;
        }
        at += length; // (bounded: no wrap)
    }
    u64 total = 0;
    for (u32 m = first_mip; m < end_mip; ++m) total += level_size(desc, m);
    out.resize(static_cast<usize>(total));
    std::vector<u8> packed;
    u64 to = 0;
    in.seekg(static_cast<std::streamoff>(at));
    for (u32 m = first_mip; m < end_mip; ++m) {
        const u64 size = level_size(desc, m);
        const u64 length = get64(table.data() + usize{8} * m);
        if (length > ZSTD_compressBound(static_cast<size_t>(size))) {
            error = "a .gtex texture whose level table is broken";
            out.clear();
            return false;
        }
        // (A level the table points at wrongly but of the same size passes its own checksum: the
        // whole-file hash is read_file's. Tail levels are a few bytes; the cache is the engine's own.)
        packed.resize(static_cast<usize>(length));
        in.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
        if (!in || !unpack_level(packed, std::span<u8>(out).subspan(static_cast<usize>(to), static_cast<usize>(size)))) {
            error = in ? "a .gtex texture whose level " + std::to_string(m) + " does not decompress" : "a .gtex texture cut short";
            out.clear();
            return false;
        }
        to += size;
    }
    return true;
}

} // namespace giant::texture
