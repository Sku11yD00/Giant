// The texture cooker: decoding, mips per kind (linear light, alpha
// weighting, normals, roughness widened by normal detail), block encoding,
// and the .gtex file.
#include "giant/core/jobs.h"
#include "giant/core/png.h"
#include "giant/rhi/rhi.h"
#include "giant/texture/texture.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::texture;

namespace {

Image filled(u32 w, u32 h, auto&& texel) {
    Image img;
    img.width = w;
    img.height = h;
    img.rgba.resize(usize{w} * h * 4);
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) {
            u8* t = &img.rgba[(usize{y} * w + x) * 4];
            texel(x, y, t);
        }
    }
    return img;
}

const u8* at(const Image& img, u32 x, u32 y) { return &img.rgba[(usize{y} * img.width + x) * 4]; }

// A gradient with some detail, as a colour texture might be.
Image colour_image(u32 w, u32 h) {
    return filled(w, h, [w, h](u32 x, u32 y, u8* t) {
        t[0] = static_cast<u8>(x * 255 / (w - 1));
        t[1] = static_cast<u8>(y * 255 / (h - 1));
        t[2] = static_cast<u8>(((x / 8 + y / 8) % 2) * 160 + 40);
        t[3] = 255;
    });
}

// Smooth shading of one hue with a little drift, as most photographed
// textures are: channels that move together.
Image smooth_image(u32 w, u32 h) {
    return filled(w, h, [](u32 x, u32 y, u8* t) {
        const double light = 0.5 + 0.4 * std::sin(x * 0.15 + y * 0.05);
        const double drift = 10.0 * std::cos(y * 0.12);
        t[0] = static_cast<u8>(230.0 * light + drift);
        t[1] = static_cast<u8>(180.0 * light + 20.0);
        t[2] = static_cast<u8>(120.0 * light + 20.0 - drift);
        t[3] = static_cast<u8>(200.0 + 50.0 * light);
    });
}

// Normals tilted 45 degrees left and right in alternate columns.
Image bumpy_normals(u32 w, u32 h) {
    return filled(w, h, [](u32 x, u32, u8* t) {
        const float s = 0.70710678f * (x % 2 == 0 ? 1.0f : -1.0f);
        t[0] = static_cast<u8>(std::lround((s * 0.5f + 0.5f) * 255.0f));
        t[1] = 128;
        t[2] = static_cast<u8>(std::lround((0.70710678f * 0.5f + 0.5f) * 255.0f));
        t[3] = 255;
    });
}

int largest_difference(std::span<const u8> a, std::span<const u8> b, u32 channels_of_4) {
    int worst = 0;
    for (usize i = 0; i < a.size(); ++i) {
        if (i % 4 >= channels_of_4) continue;
        worst = std::max(worst, std::abs(int{a[i]} - int{b[i]}));
    }
    return worst;
}

double mean_difference(std::span<const u8> a, std::span<const u8> b, u32 channels_of_4) {
    double sum = 0.0;
    usize count = 0;
    for (usize i = 0; i < a.size(); ++i) {
        if (i % 4 >= channels_of_4) continue;
        sum += std::abs(int{a[i]} - int{b[i]});
        ++count;
    }
    return count == 0 ? 0.0 : sum / static_cast<double>(count);
}

} // namespace

GIANT_TEST("texture: decodes a PNG and refuses what is not an image") {
    const Image src = colour_image(13, 7);
    const std::string png = encode_png_rgba(src.width, src.height, src.rgba);
    const std::span<const u8> bytes(reinterpret_cast<const u8*>(png.data()), png.size());
    Image out;
    std::string error;
    GIANT_CHECK(decode_image(bytes, out, error));
    GIANT_CHECK(out.width == 13 && out.height == 7);
    GIANT_CHECK(out.rgba == src.rgba);

    const u8 junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    GIANT_CHECK(!decode_image(junk, out, error));
    GIANT_CHECK(!error.empty());
    GIANT_CHECK(out.width == 0 && out.rgba.empty());
    GIANT_CHECK(!decode_image(bytes.first(bytes.size() / 2), out, error));
    GIANT_CHECK(!decode_image({}, out, error));
}

GIANT_TEST("texture: the PNGs the engine writes read back as they were, whatever is in them") {
    // (encode_png_rgba packs: row filters and deflate. What it wrote is read here by another decoder.)
    const auto round_trip = [](u32 width, u32 height, const std::vector<u8>& rgba) {
        const std::string png = encode_png_rgba(width, height, rgba);
        Image out;
        std::string error;
        return decode_image(std::span<const u8>(reinterpret_cast<const u8*>(png.data()), png.size()), out, error) && out.width == width &&
               out.height == height && out.rgba == rgba;
    };
    u32 seed = 7;
    const auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<u8>(seed >> 24);
    };
    // Sizes from one pixel to rows longer than a match and data past the 32 KB window; noise, flats, slopes, repeats.
    for (const auto& [width, height] : {std::pair<u32, u32>{1, 1}, {1, 9}, {3, 1}, {2, 2}, {65, 3}, {300, 100}, {1024, 40}, {17, 700}}) {
        const usize bytes = static_cast<usize>(width) * height * 4;
        std::vector<u8> noise(bytes), flat(bytes, 255), slope(bytes), repeat(bytes), mixed(bytes);
        for (usize i = 0; i < bytes; ++i) {
            noise[i] = next();
            slope[i] = static_cast<u8>((i / 4) % width * 3 + (i / 4) / width * 5 + i % 4);
            repeat[i] = static_cast<u8>((i % 37) * 11);
            // Runs of one value among noise, of lengths about the longest match (258) and beyond.
            mixed[i] = (i / 300) % 3 == 0 ? next() : static_cast<u8>(i / 300);
        }
        GIANT_CHECK(round_trip(width, height, noise));
        GIANT_CHECK(round_trip(width, height, flat));
        GIANT_CHECK(round_trip(width, height, slope));
        GIANT_CHECK(round_trip(width, height, repeat));
        GIANT_CHECK(round_trip(width, height, mixed));
    }
    // Every byte value, and every length of run from 1 to past the longest match.
    std::vector<u8> runs;
    for (u32 length = 1; length <= 300; ++length) {
        runs.insert(runs.end(), length, static_cast<u8>(length * 7));
    }
    runs.resize((runs.size() / 400 + 1) * 400, 0);
    GIANT_CHECK(round_trip(100, static_cast<u32>(runs.size() / 400), runs));
}

GIANT_TEST("texture: mips run to 1x1 from a top that is a multiple of 4 within max_size") {
    std::string error;
    const auto mips = make_mips(colour_image(64, 64), {}, error);
    GIANT_CHECK(mips.size() == 7);
    GIANT_CHECK(mips.back().width == 1 && mips.back().height == 1);

    const auto odd = make_mips(colour_image(30, 18), {}, error);
    GIANT_CHECK(!odd.empty() && odd[0].width == 32 && odd[0].height == 20);

    CookOptions small;
    small.max_size = 16;
    const auto fit = make_mips(colour_image(64, 40), small, error);
    GIANT_CHECK(!fit.empty() && fit[0].width == 16 && fit[0].height == 12);
    GIANT_CHECK(fit.size() == 5); // 16x12, 8x6, 4x3, 2x1, 1x1

    Image bad = colour_image(8, 8);
    bad.rgba.pop_back();
    GIANT_CHECK(make_mips(bad, {}, error).empty());
    GIANT_CHECK(!error.empty());
    GIANT_CHECK(make_mips(Image{}, {}, error).empty());
}

GIANT_TEST("texture: with a tail side, a top is sized so that its levels halve into multiples of 4 down to it") {
    // (Without, a 4092 map could not start at a finer level than its whole self: it went up
    // whole, 21 MiB in one frame, and was never trimmed; texture stress, 2027-01-01.)
    GIANT_CHECK(streamable_sides(4092, 4092, 256) == std::pair(4096u, 4096u));
    GIANT_CHECK(streamable_sides(2000, 3000, 256) == std::pair(2048u, 3008u));
    GIANT_CHECK(streamable_sides(4096, 4096, 256) == std::pair(4096u, 4096u)); // already so
    GIANT_CHECK(streamable_sides(4096, 64, 256) == std::pair(4096u, 64u));
    GIANT_CHECK(streamable_sides(200, 120, 256) == std::pair(200u, 120u));     // within the tail already
    GIANT_CHECK(streamable_sides(4, 4096, 256) == std::pair(4u, 4096u));       // a thin strip: left as it is
    GIANT_CHECK(streamable_sides(4092, 4092, 0) == std::pair(4092u, 4092u));   // no tail: as before
    GIANT_CHECK(streamable_sides(4092, 4092, 256, 4092) == std::pair(4032u, 4032u)); // down, not past the cap
    GIANT_CHECK(streamable_sides(2052, 2052, 256) == std::pair(2112u, 2112u)); // (2080's 260 is over the tail)
    // Every size given back is so: each level down to the tail a multiple of 4, and given
    // back as it is (else a cached cook would be cooked again on every load).
    for (const u32 tail : {32u, 64u, 256u}) {
        for (u32 w = 4; w <= 16384; w += w < 4200 ? 4 : 124) {
            for (const u32 h : {w, 4u, 264u, 3000u}) {
                const auto [a, b] = streamable_sides(w, h, tail, 16384);
                GIANT_CHECK(streamable_sides(a, b, tail, 16384) == std::pair(a, b));
                GIANT_CHECK(streamable_sides(a, b, tail, 4096) == std::pair(a, b) || std::max(a, b) > 4096);
                if (a == w && b == h) continue;
                for (u32 k = 0; std::max(a, b) >> k > tail; ++k) {
                    GIANT_CHECK((a >> k) % 4 == 0 && (b >> k) % 4 == 0 && (a >> k) >= 4 && (b >> k) >= 4);
                }
            }
        }
    }
    CookOptions streamed;
    streamed.tail_side = 64;
    std::string error;
    const auto mips = make_mips(colour_image(508, 250), streamed, error);
    GIANT_CHECK(!mips.empty() && mips[0].width == 512 && mips[0].height == 256);
}

GIANT_TEST("texture: colour mips average light, not sRGB numbers") {
    // Black and white texels: half the light is sRGB 188, not 128.
    const Image checker = filled(8, 8, [](u32 x, u32 y, u8* t) {
        const u8 v = (x + y) % 2 == 0 ? 255 : 0;
        t[0] = t[1] = t[2] = v;
        t[3] = 255;
    });
    std::string error;
    const auto mips = make_mips(checker, {}, error);
    GIANT_CHECK(mips.size() == 4);
    GIANT_CHECK(std::abs(int{at(mips[1], 1, 1)[0]} - 188) <= 1);
    GIANT_CHECK(std::abs(int{at(mips[3], 0, 0)[1]} - 188) <= 1);
}

GIANT_TEST("texture: colour under transparent texels does not bleed into cut-out edges") {
    // Opaque red beside fully transparent green: the smaller mip stays red,
    // half covered.
    const Image leaf = filled(4, 4, [](u32 x, u32, u8* t) {
        const bool opaque = x % 2 == 0;
        t[0] = opaque ? 255 : 0;
        t[1] = opaque ? 0 : 255;
        t[2] = 0;
        t[3] = opaque ? 255 : 0;
    });
    std::string error;
    const auto mips = make_mips(leaf, {}, error);
    const u8* t = at(mips[1], 0, 0);
    GIANT_CHECK(t[0] == 255 && t[1] == 0);
    GIANT_CHECK(std::abs(int{t[3]} - 128) <= 1);

    // Nothing covered: the plain colour average is kept.
    const Image clear = filled(4, 4, [](u32, u32, u8* c) {
        c[0] = 10;
        c[1] = 200;
        c[2] = 30;
        c[3] = 0;
    });
    const auto clear_mips = make_mips(clear, {}, error);
    GIANT_CHECK(std::abs(int{at(clear_mips[2], 0, 0)[1]} - 200) <= 1);
    GIANT_CHECK(at(clear_mips[2], 0, 0)[3] == 0);
}

GIANT_TEST("texture: normal mips are renormalised averages, green flipped on request") {
    CookOptions options;
    options.kind = Kind::normal;
    std::string error;
    const auto mips = make_mips(bumpy_normals(8, 8), options, error);
    // Left and right tilts average to straight up, unit length.
    const u8* n = at(mips[1], 0, 0);
    GIANT_CHECK(std::abs(int{n[0]} - 128) <= 1 && std::abs(int{n[1]} - 128) <= 1 && n[2] >= 254);

    const Image up = filled(4, 4, [](u32, u32, u8* t) {
        t[0] = 128;
        t[1] = 218; // tilted toward +y (green up)
        t[2] = 218;
        t[3] = 255;
    });
    const auto same = make_mips(up, options, error);
    options.flip_green = true;
    const auto flipped = make_mips(up, options, error);
    GIANT_CHECK(at(same[0], 0, 0)[1] > 200);
    GIANT_CHECK(at(flipped[0], 0, 0)[1] < 56);
    // z is rebuilt from x and y, whatever blue held.
    GIANT_CHECK(std::abs(int{at(same[0], 0, 0)[2]} - int{at(flipped[0], 0, 0)[2]}) <= 1);
}

GIANT_TEST("texture: roughness widens where smaller mips average away normal detail") {
    // A glTF metallic-roughness image: roughness in G, metallic in B.
    const Image orm = filled(16, 16, [](u32, u32, u8* t) {
        t[0] = 200; // occlusion: not this texture's
        t[1] = 64;  // roughness 0.25
        t[2] = 180; // metallic
        t[3] = 255;
    });
    CookOptions options;
    options.kind = Kind::roughness_metal;
    std::string error;
    const auto plain = make_mips(orm, options, error);
    GIANT_CHECK(plain.size() == 5);
    for (const Image& level : plain) {
        GIANT_CHECK(std::abs(int{at(level, 0, 0)[0]} - 64) <= 1); // no normal map: unchanged
        GIANT_CHECK(std::abs(int{at(level, 0, 0)[1]} - 180) <= 1);
    }

    const Image bumps = bumpy_normals(16, 16);
    options.normal = &bumps;
    const auto widened = make_mips(orm, options, error);
    GIANT_CHECK(widened.size() == plain.size());
    // Full size keeps every bump: roughness as authored.
    GIANT_CHECK(std::abs(int{at(widened[0], 3, 3)[0]} - 64) <= 1);
    // Half size averages normals 45 degrees either way: |mean| = 0.704, so
    // alpha^2 = 0.25^4 + 2 (1 - 0.704) / 0.704 = 0.843, roughness 0.958.
    GIANT_CHECK(std::abs(int{at(widened[1], 1, 1)[0]} - 244) <= 2);
    GIANT_CHECK(at(widened[1], 1, 1)[1] == at(plain[1], 1, 1)[1]); // metallic untouched

    // A normal map at another size is matched by texel size: here the
    // texture's texels already span two bumps.
    const Image big_bumps = bumpy_normals(32, 32);
    options.normal = &big_bumps;
    const auto finer = make_mips(orm, options, error);
    GIANT_CHECK(std::abs(int{at(finer[0], 3, 3)[0]} - 244) <= 2);

    // Flat normals widen nothing.
    const Image flat = filled(16, 16, [](u32, u32, u8* t) {
        t[0] = t[1] = 128;
        t[2] = t[3] = 255;
    });
    options.normal = &flat;
    const auto none = make_mips(orm, options, error);
    GIANT_CHECK(std::abs(int{at(none.back(), 0, 0)[0]} - 64) <= 1);

    Image broken = flat;
    broken.width = 15;
    options.normal = &broken;
    GIANT_CHECK(make_mips(orm, options, error).empty());
}

GIANT_TEST("texture: cooks each kind into blocks that decode close to their mips") {
    struct Case {
        Kind kind;
        bool small;
        rhi::Format format;
        u32 channels;
        // Error bounds in 8-bit steps, per channel, on average and at worst:
        // loose enough for each format's limits, far below what blocks
        // written to the wrong place or channel give.
        double mean;
        int worst;
    };
    const Case cases[] = {
        {Kind::color, false, rhi::Format::bc7_srgb, 4, 3.5, 16},
        {Kind::color, true, rhi::Format::bc1_srgb, 3, 9.0, 32},
        {Kind::normal, false, rhi::Format::bc5_unorm, 2, 4.5, 16},
        {Kind::roughness_metal, false, rhi::Format::bc5_unorm, 2, 4.5, 16},
        {Kind::mask, false, rhi::Format::bc4_unorm, 1, 5.0, 16},
        {Kind::flow, false, rhi::Format::bc5_unorm, 2, 4.5, 16},
    };
    const Image image = smooth_image(24, 20);
    for (const Case& c : cases) {
        CookOptions options;
        options.kind = c.kind;
        options.small = c.small;
        std::string error;
        Cooked cooked;
        GIANT_CHECK(cook(image, options, cooked, error));
        GIANT_CHECK(cooked.kind == c.kind);
        GIANT_CHECK(cooked.desc.format == c.format);
        GIANT_CHECK(cooked.desc.width == 24 && cooked.desc.height == 20 && cooked.desc.mips == 5);
        GIANT_CHECK(rhi::texture_desc_problem(cooked.desc) == nullptr);
        GIANT_CHECK(rhi::texture_contents_problem(cooked.desc, cooked.contents.size()) == nullptr);

        const auto mips = make_mips(image, options, error);
        GIANT_CHECK(mips.size() == cooked.desc.mips);
        for (u32 m = 0; m < cooked.desc.mips && m < mips.size(); ++m) {
            const u64 offset = level_offset(cooked.desc, 0, m);
            const u64 bytes = rhi::level_bytes(c.format, mips[m].width, mips[m].height);
            const auto decoded = decode_blocks(c.format, mips[m].width, mips[m].height,
                                               std::span<const u8>(cooked.contents).subspan(offset, bytes));
            GIANT_CHECK(decoded.size() == mips[m].rgba.size());
            if (decoded.size() != mips[m].rgba.size()) continue;
            const int worst = largest_difference(decoded, mips[m].rgba, c.channels);
            const double mean = mean_difference(decoded, mips[m].rgba, c.channels);
            if (worst > c.worst || mean > c.mean) {
                std::fprintf(stderr, "    kind %d mip %u: off by %d, %.2f on average\n", static_cast<int>(c.kind), m,
                             worst, mean);
            }
            GIANT_CHECK(worst <= c.worst);
            GIANT_CHECK(mean <= c.mean);
        }
    }
    // A wrong size or format decodes to nothing.
    GIANT_CHECK(decode_blocks(rhi::Format::bc7_unorm, 4, 4, std::vector<u8>(15)).empty());
    GIANT_CHECK(decode_blocks(rhi::Format::rgba8_unorm, 1, 1, std::vector<u8>(4)).empty());
}

GIANT_TEST("texture: cooking on workers gives the same bytes, and the device takes them") {
    const Image image = colour_image(40, 32);
    std::string error;
    Cooked alone;
    GIANT_CHECK(cook(image, {}, alone, error));
    JobSystem jobs(3);
    CookOptions options;
    options.jobs = &jobs;
    Cooked spread;
    GIANT_CHECK(cook(image, options, spread, error));
    GIANT_CHECK(alone.contents == spread.contents);
    // Every kind's encoder, on a bigger image and on deferred workers (the editor's cooks).
    JobSystem deferred(3, JobSystem::Pace::deferred);
    const Image big = colour_image(256, 256);
    for (const Kind kind : {Kind::color, Kind::normal, Kind::roughness_metal, Kind::mask, Kind::flow}) {
        for (const bool small : {false, true}) {
            CookOptions one;
            one.kind = kind;
            one.small = small;
            Cooked a;
            Cooked b;
            GIANT_CHECK(cook(big, one, a, error));
            one.jobs = &deferred;
            GIANT_CHECK(cook(big, one, b, error));
            GIANT_CHECK(a.contents == b.contents);
        }
    }

    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device) {
        const rhi::TextureHandle texture = device->create_texture(spread.desc, spread.contents);
        GIANT_CHECK(texture.valid());
        device->destroy(texture);
    }
}

GIANT_TEST("texture: level offsets walk layers and mips as rhi lays them out") {
    rhi::TextureDesc desc;
    desc.width = 16;
    desc.height = 8;
    desc.format = rhi::Format::bc7_unorm;
    desc.mips = 5;
    desc.layers = 3;
    desc.array = true;
    // 16x8: 8 blocks, 8x4: 2, 4x2: 1, 2x1: 1, 1x1: 1 = 13 blocks of 16 bytes.
    GIANT_CHECK(level_offset(desc, 0, 0) == 0);
    GIANT_CHECK(level_offset(desc, 0, 1) == 128);
    GIANT_CHECK(level_offset(desc, 0, 2) == 160);
    GIANT_CHECK(level_offset(desc, 1, 0) == 208);
    GIANT_CHECK(level_offset(desc, 2, 4) == 2 * 208 + 192);
    GIANT_CHECK(level_offset(desc, 3, 0) == rhi::texture_bytes(desc));
}

GIANT_TEST("texture: .gtex files round trip and bad ones are refused") {
    CookOptions options;
    options.kind = Kind::normal;
    std::string error;
    Cooked cooked;
    GIANT_CHECK(cook(bumpy_normals(16, 16), options, cooked, error));
    const std::vector<u8> file = write_file(cooked);
    GIANT_CHECK(file.size() > k_file_header_bytes + 8 * 5 && file.size() < k_file_header_bytes + 8 * 5 + cooked.contents.size() + 64);

    Cooked back;
    GIANT_CHECK(read_file(file, back, error));
    GIANT_CHECK(back.kind == Kind::normal);
    GIANT_CHECK(back.desc.format == rhi::Format::bc5_unorm);
    GIANT_CHECK(back.desc.width == 16 && back.desc.height == 16 && back.desc.mips == 5);
    GIANT_CHECK(back.desc.layers == 1 && !back.desc.array);
    GIANT_CHECK(back.contents == cooked.contents);

    const auto refused = [&](std::vector<u8> bad) {
        Cooked out;
        std::string why;
        const bool ok = read_file(bad, out, why);
        return !ok && !why.empty() && out.contents.empty();
    };
    std::vector<u8> bad = file;
    bad[k_file_header_bytes + 2] ^= 0x40; // a flipped bit in the level table
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[file.size() - 6] ^= 0x40; // in the last level's compressed bytes (or its checksum)
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[k_file_header_bytes + 8 * 5 + 20] ^= 0x01; // in the first level's
    GIANT_CHECK(refused(bad));
    GIANT_CHECK(refused(std::vector<u8>(file.begin(), file.end() - 1))); // cut short
    GIANT_CHECK(refused(std::vector<u8>(file.begin(), file.begin() + 10)));
    bad = file;
    bad[0] = 'X'; // not a gtex
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[4] = 9; // another version
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[12] = 77; // unknown format
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[16] = 13; // width 13: not a multiple of 4, rhi refuses
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[24] = 4; // fewer mips than the contents hold
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[8] = 9; // unknown kind
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[8] = static_cast<u8>(Kind::color); // a normal map read as colour
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[12] = 7; // BC7 for a normal map: never cooked that way
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[8] = static_cast<u8>(Kind::roughness_metal); // also BC5: only the hash catches it
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[37] = 1; // reserved
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[60] = 1; // reserved
    GIANT_CHECK(refused(bad));
    bad = file;
    bad[32] = 2; // unknown flag
    GIANT_CHECK(refused(bad));

    // What a file could not take back is not written.
    Cooked odd = cooked;
    odd.contents.pop_back();
    GIANT_CHECK(write_file(odd).empty());
    odd = cooked;
    odd.desc.format = rhi::Format::r32_float;
    GIANT_CHECK(write_file(odd).empty());
    GIANT_CHECK(write_file(Cooked{}).empty());
    odd = cooked;
    odd.kind = Kind::color; // BC5 is never colour
    GIANT_CHECK(write_file(odd).empty());
}

GIANT_TEST("texture: .gtex levels are compressed and read alone") {
    // A smooth 256 x 256 colour: its blocks repeat, so the file is far smaller than the blocks.
    Image smooth;
    smooth.width = 256;
    smooth.height = 256;
    smooth.rgba.resize(256 * 256 * 4);
    for (u32 y = 0; y < 256; ++y) {
        for (u32 x = 0; x < 256; ++x) {
            u8* p = &smooth.rgba[(y * 256 + x) * 4];
            p[0] = static_cast<u8>(x / 32 * 32);
            p[1] = static_cast<u8>(y / 32 * 32);
            p[2] = 90;
            p[3] = 255;
        }
    }
    CookOptions options;
    options.kind = Kind::color;
    std::string error;
    Cooked cooked;
    GIANT_CHECK(cook(smooth, options, cooked, error));
    const std::vector<u8> file = write_file(cooked);
    GIANT_CHECK(!file.empty() && file.size() * 4 < cooked.contents.size());
    Cooked back;
    GIANT_CHECK(read_file(file, back, error) && back.contents == cooked.contents);

    const std::string bytes(file.begin(), file.end());
    const auto levels = [&](const std::string& data, const rhi::TextureDesc& desc, u32 first, u32 end, std::vector<u8>& out) {
        std::istringstream in(data);
        std::string why;
        const bool ok = read_file_levels(in, desc, first, end, out, why);
        GIANT_CHECK(ok == why.empty());
        return ok;
    };
    std::vector<u8> out;
    const u32 mips = cooked.desc.mips;
    GIANT_CHECK(mips == 9);
    for (const auto& [first, end] : {std::pair{0u, mips}, std::pair{3u, mips}, std::pair{2u, 5u}, std::pair{8u, 9u}, std::pair{4u, 4u}}) {
        GIANT_CHECK(levels(bytes, cooked.desc, first, end, out));
        const u64 a = level_offset(cooked.desc, 0, first);
        const u64 b = level_offset(cooked.desc, 0, end);
        GIANT_CHECK(out.size() == b - a && std::equal(out.begin(), out.end(), cooked.contents.begin() + static_cast<std::ptrdiff_t>(a)));
    }
    // Another texture's description, levels past the last, a damaged level, a file cut short: refused.
    rhi::TextureDesc other = cooked.desc;
    other.width = 128;
    GIANT_CHECK(!levels(bytes, other, 0, 1, out) && out.empty());
    GIANT_CHECK(!levels(bytes, cooked.desc, 3, mips + 1, out));
    GIANT_CHECK(!levels(bytes, cooked.desc, 5, 4, out));
    std::string damaged = bytes;
    damaged[damaged.size() - 3] ^= 0x10; // the smallest level's
    GIANT_CHECK(!levels(damaged, cooked.desc, mips - 1, mips, out) && out.empty());
    GIANT_CHECK(levels(damaged, cooked.desc, 0, 2, out)); // the others still read alone
    GIANT_CHECK(!levels(bytes.substr(0, bytes.size() / 2), cooked.desc, 0, mips, out));
    GIANT_CHECK(!levels(bytes.substr(0, 40), cooked.desc, 0, 1, out));

    // A table whose lengths wrap round to the right total is refused, never read past the file.
    std::vector<u8> wrapped = file;
    const auto put64 = [&](usize at, u64 v) {
        for (u32 i = 0; i < 8; ++i) wrapped[at + i] = static_cast<u8>(v >> (i * 8));
    };
    const auto get64 = [&](usize at) {
        u64 v = 0;
        for (u32 i = 0; i < 8; ++i) v |= static_cast<u64>(file[at + i]) << (i * 8);
        return v;
    };
    const u64 first = get64(k_file_header_bytes);
    const u64 second = get64(k_file_header_bytes + 8);
    put64(k_file_header_bytes, first + (u64{1} << 63));
    put64(k_file_header_bytes + 8, second + (u64{1} << 63));
    Cooked refused;
    GIANT_CHECK(!read_file(wrapped, refused, error) && refused.contents.empty());
    GIANT_CHECK(!levels(std::string(wrapped.begin(), wrapped.end()), cooked.desc, 2, 3, out)); // skipped lengths checked too
    // A header that claims a huge texture over a few bytes asks for no memory: its frames do not fit.
    std::vector<u8> huge = file;
    rhi::TextureDesc wide = cooked.desc;
    wide.width = 16384;
    const u64 wide_bytes = rhi::texture_bytes(wide);
    for (u32 i = 0; i < 4; ++i) huge[16 + i] = static_cast<u8>(16384u >> (i * 8));
    for (u32 i = 0; i < 8; ++i) huge[40 + i] = static_cast<u8>(wide_bytes >> (i * 8));
    error.clear();
    GIANT_CHECK(!read_file(huge, refused, error) && error.find("does not decompress") != std::string::npos);
}

GIANT_TEST("texture: a .gtex of several layers reads back, and its first layer's levels alone") {
    Cooked layered;
    layered.kind = Kind::mask;
    layered.desc.width = 16;
    layered.desc.height = 16;
    layered.desc.format = rhi::Format::bc4_unorm;
    layered.desc.mips = 3; // 16, 8, 4
    layered.desc.layers = 3;
    layered.desc.array = true;
    layered.contents.resize(static_cast<usize>(rhi::texture_bytes(layered.desc)));
    u32 seed = 7;
    for (u8& b : layered.contents) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<u8>(seed >> 24);
    }
    const std::vector<u8> file = write_file(layered);
    GIANT_CHECK(!file.empty());
    Cooked back;
    std::string error;
    GIANT_CHECK(read_file(file, back, error) && back.contents == layered.contents && back.desc.layers == 3);
    std::istringstream in(std::string(file.begin(), file.end()));
    std::vector<u8> out;
    GIANT_CHECK(read_file_levels(in, layered.desc, 1, 3, out, error));
    const u64 a = level_offset(layered.desc, 0, 1);
    const u64 b = level_offset(layered.desc, 0, 3);
    GIANT_CHECK(out.size() == b - a && std::equal(out.begin(), out.end(), layered.contents.begin() + static_cast<std::ptrdiff_t>(a)));
}

GIANT_TEST("texture: roughness and metallic stay apart when they do not move together") {
    // Smooth roughness beside metallic in hard diagonal bands, as real
    // metal-and-paint textures are.
    const Image image = filled(32, 32, [](u32 x, u32 y, u8* t) {
        t[0] = static_cast<u8>((x * 37 + y * 11) % 256); // occlusion: ignored
        t[1] = static_cast<u8>(128.0 + 100.0 * std::sin(x * 0.2 + y * 0.07));
        t[2] = ((x + y) / 3) % 2 == 0 ? 255 : 0;
        t[3] = 255;
    });
    CookOptions options;
    options.kind = Kind::roughness_metal;
    std::string error;
    Cooked cooked;
    GIANT_CHECK(cook(image, options, cooked, error));
    GIANT_CHECK(cooked.desc.format == rhi::Format::bc5_unorm);
    const auto mips = make_mips(image, options, error);
    const auto decoded = decode_blocks(cooked.desc.format, 32, 32,
                                       std::span<const u8>(cooked.contents).first(rhi::level_bytes(cooked.desc.format, 32, 32)));
    GIANT_CHECK(decoded.size() == mips[0].rgba.size());
    if (decoded.size() == mips[0].rgba.size()) {
        GIANT_CHECK(largest_difference(decoded, mips[0].rgba, 2) <= 12);
        GIANT_CHECK(mean_difference(decoded, mips[0].rgba, 2) <= 3.0);
    }
}

GIANT_TEST("texture: a mask keeps the channel it is asked for") {
    const Image image = filled(8, 8, [](u32, u32, u8* t) {
        t[0] = 10;
        t[1] = 20;
        t[2] = 30;
        t[3] = 40;
    });
    CookOptions options;
    options.kind = Kind::mask;
    std::string error;
    for (u8 c = 0; c < 4; ++c) {
        options.mask_channel = c;
        const auto mips = make_mips(image, options, error);
        GIANT_CHECK(!mips.empty() && at(mips[0], 0, 0)[0] == 10 * (c + 1) && at(mips[0], 0, 0)[2] == 10 * (c + 1));
    }
    options.mask_channel = 4;
    GIANT_CHECK(make_mips(image, options, error).empty());
}

GIANT_TEST("texture: a flow map keeps its slopes unnormalised, averages them where its alpha says, and is none "
           "where nothing is") {
    // Left half: strands down the image (green 0) on alpha 255; right half: what lies between
    // them, a white that is no direction, on alpha 0.
    const Image image = filled(8, 8, [](u32 x, u32, u8* t) {
        const bool strand = x < 4;
        t[0] = strand ? 128 : 224;
        t[1] = strand ? 0 : 224;
        t[2] = strand ? 128 : 224;
        t[3] = strand ? 255 : 0;
    });
    CookOptions options;
    options.kind = Kind::flow;
    std::string error;
    auto mips = make_mips(image, options, error);
    GIANT_CHECK(mips.size() >= 2);
    if (mips.size() < 2) return;
    // The strand's texel as it is (red 0.5: none across; green -1); between them none at all.
    GIANT_CHECK(at(mips[0], 0, 0)[0] == 128 && at(mips[0], 0, 0)[1] == 0 && at(mips[0], 7, 0)[0] == 128 &&
                at(mips[0], 7, 0)[1] == 128);
    // Smaller: the texels by the white keep the strands' way (not pulled toward it).
    GIANT_CHECK(at(mips[1], 1, 0)[0] == 128 && at(mips[1], 1, 0)[1] <= 2);
    // Green flipped (a map whose green points down the image): the other way.
    options.flip_green = true;
    mips = make_mips(image, options, error);
    GIANT_CHECK(!mips.empty() && at(mips[0], 0, 0)[1] == 255);
    // Two directions that disagree shorten their average rather than turn it.
    const Image crossed = filled(8, 8, [](u32 x, u32, u8* t) {
        t[0] = x % 2 == 0 ? 255 : 128; // along +u, and along the image's green
        t[1] = x % 2 == 0 ? 128 : 255;
        t[2] = 0;
        t[3] = 255;
    });
    options.flip_green = false;
    mips = make_mips(crossed, options, error);
    GIANT_CHECK(mips.size() >= 2);
    if (mips.size() >= 2) {
        const u8* t = at(mips[1], 0, 0);
        const float fx = static_cast<float>(t[0]) / 127.5f - 1.0f;
        const float fy = static_cast<float>(t[1]) / 127.5f - 1.0f;
        GIANT_CHECK(std::abs(fx - fy) < 0.02f && std::sqrt(fx * fx + fy * fy) < 0.75f);
    }
}

GIANT_TEST("texture: blocks decode as D3D lays them out") {
    // BC4: red endpoints, then 3-bit indices; index 0 is the first endpoint.
    const u8 bc4[8] = {200, 40, 0, 0, 0, 0, 0, 0};
    const auto one = decode_blocks(rhi::Format::bc4_unorm, 4, 4, bc4);
    GIANT_CHECK(one.size() == 64 && one[0] == 200 && one[60] == 200 && one[63] == 255);
    // Index 1 everywhere: the second endpoint.
    const u8 bc4_second[8] = {200, 40, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24};
    const auto two = decode_blocks(rhi::Format::bc4_unorm, 4, 4, bc4_second);
    GIANT_CHECK(two.size() == 64 && two[0] == 40 && two[60] == 40);
    // BC5: the red block, then the green one.
    const u8 bc5[16] = {200, 40, 0, 0, 0, 0, 0, 0, 70, 30, 0, 0, 0, 0, 0, 0};
    const auto rg = decode_blocks(rhi::Format::bc5_unorm, 4, 4, bc5);
    GIANT_CHECK(rg.size() == 64 && rg[0] == 200 && rg[1] == 70 && rg[2] == 0);
    // BC1: two 565 colours, then 2-bit indices; index 0 is the first colour.
    const u8 bc1[8] = {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0}; // red 0xF800, blue 0x001F
    const auto rgb = decode_blocks(rhi::Format::bc1_unorm, 4, 4, bc1);
    GIANT_CHECK(rgb.size() == 64 && rgb[0] == 255 && rgb[1] == 0 && rgb[2] == 0 && rgb[3] == 255);
    // BC7 mode 6 (bit 6 set): a whole-block colour; checked as decodable.
    u8 bc7[16] = {};
    bc7[0] = 0x40;
    GIANT_CHECK(decode_blocks(rhi::Format::bc7_unorm, 4, 4, bc7).size() == 64);
}

GIANT_TEST("texture: cut-out colour mips keep the top level's alpha coverage") {
    // Scattered opaque texels, about 30% (leaves on a card): filtered
    // plainly, smaller levels' alpha sinks under the cutoff and they vanish.
    u32 seed = 12345;
    const Image leaves = filled(64, 64, [&seed](u32, u32, u8* t) {
        seed = seed * 1664525u + 1013904223u;
        t[0] = 40;
        t[1] = 160;
        t[2] = 30;
        t[3] = (seed >> 24) < 77u ? 255 : 0;
    });
    const auto covered = [](const Image& img) {
        usize kept = 0;
        for (usize i = 0; i < img.rgba.size(); i += 4) kept += img.rgba[i + 3] >= 128 ? 1u : 0u;
        return static_cast<double>(kept) / static_cast<double>(img.rgba.size() / 4);
    };
    std::string error;
    const auto kept = make_mips(leaves, {}, error);
    CookOptions plain_options;
    plain_options.coverage_cutoff = 0.0f;
    const auto plain = make_mips(leaves, plain_options, error);
    const double top = covered(kept[0]);
    GIANT_CHECK(top > 0.25 && top < 0.35 && covered(plain[0]) == top);
    for (usize level = 1; level <= 4; ++level) {
        GIANT_CHECK(std::abs(covered(kept[level]) - top) < 0.08);
    }
    GIANT_CHECK(covered(plain[3]) < 0.1); // thinned away
    // Colour is untouched by the alpha scale.
    GIANT_CHECK(at(kept[3], 0, 0)[1] == at(plain[3], 0, 0)[1]);
    // BC1 drops alpha: nothing to keep.
    CookOptions small_options;
    small_options.small = true;
    const auto small = make_mips(leaves, small_options, error);
    GIANT_CHECK(at(small[3], 0, 0)[3] == at(plain[3], 0, 0)[3]);
    // A 2x2 level takes the nearest count of texels (1 of 4), not more.
    GIANT_CHECK(covered(kept[5]) <= top);
    // Any cutoff keeps its coverage once stored in bytes.
    CookOptions third_options;
    third_options.coverage_cutoff = 0.33f;
    const auto third = make_mips(leaves, third_options, error);
    const auto covered_at = [](const Image& img, float cutoff) {
        usize kept_texels = 0;
        for (usize i = 0; i < img.rgba.size(); i += 4) kept_texels += img.rgba[i + 3] / 255.0f >= cutoff ? 1u : 0u;
        return static_cast<double>(kept_texels) / static_cast<double>(img.rgba.size() / 4);
    };
    for (usize level = 1; level <= 4; ++level) {
        GIANT_CHECK(std::abs(covered_at(third[level], 0.33f) - top) < 0.08);
    }
    // Opaque images are left as they are.
    const Image solid = filled(8, 8, [](u32, u32, u8* t) {
        t[0] = t[1] = t[2] = 100;
        t[3] = 255;
    });
    const auto solid_mips = make_mips(solid, {}, error);
    GIANT_CHECK(at(solid_mips[2], 0, 0)[3] == 255);
}

GIANT_TEST("texture: colour summaries give the average colour and what cutoffs leave") {
    // 30% opaque green leaf texels over transparent red (which must not tint it).
    u32 seed = 777;
    const Image leaves = filled(256, 256, [&seed](u32, u32, u8* t) {
        seed = seed * 1664525u + 1013904223u;
        const bool leaf = (seed >> 24) < 77u;
        t[0] = leaf ? 40 : 255;
        t[1] = leaf ? 160 : 0;
        t[2] = leaf ? 30 : 0;
        t[3] = leaf ? 255 : 0;
    });
    std::string error;
    Cooked cooked;
    GIANT_CHECK(cook(leaves, {}, cooked, error));
    const ColorSummary s = summarize_color(cooked);
    const auto linear = [](float c) { return std::pow((c / 255.0f + 0.055f) / 1.055f, 2.4f); };
    GIANT_CHECK(std::abs(s.average_at(0.5f).y - linear(160)) < 0.04f);
    GIANT_CHECK(s.average_at(0.5f).x < 0.06f); // red cut away
    // An opaque material shows every texel, whatever its alpha.
    GIANT_CHECK(s.average_at(0.0f).x > 0.5f && s.average_at(0.0f).x == s.average[0].x);
    GIANT_CHECK(std::abs(s.coverage_at(0.5f) - 0.3f) < 0.04f);
    GIANT_CHECK(s.coverage_at(0.0f) == 1.0f && s.coverage[0] == 1.0f);
    GIANT_CHECK(s.coverage_at(std::nanf("")) == 1.0f);
    GIANT_CHECK(s.coverage_at(1.0f) <= s.coverage_at(0.5f) && s.coverage_at(2.0f) == s.coverage_at(1.0f));
    // Measured on a level within max_side: still close at 16.
    GIANT_CHECK(std::abs(summarize_color(cooked, 16).coverage_at(0.5f) - 0.3f) < 0.08f);
    // BC1 has no alpha: fully covered.
    CookOptions small;
    small.small = true;
    Cooked bc1;
    GIANT_CHECK(cook(leaves, small, bc1, error));
    const ColorSummary sb = summarize_color(bc1);
    GIANT_CHECK(sb.coverage_at(0.5f) == 1.0f && sb.coverage_at(1.0f) == 1.0f);
    // Other kinds, or contents cut short: the default.
    CookOptions normal;
    normal.kind = Kind::normal;
    Cooked n;
    GIANT_CHECK(cook(bumpy_normals(64, 64), normal, n, error));
    // Its slices: a picture dark to a quarter of its width and clear from its middle down.
    {
        const Image strip = filled(256, 128, [](u32 x, u32 y, u8* t) {
            t[0] = t[1] = x < 64 ? 40 : 200;
            t[2] = 100;
            t[3] = y < 64 ? 255 : 0;
        });
        Cooked c;
        GIANT_CHECK(cook(strip, {}, c, error));
        const ColorSummary p = summarize_color(c);
        GIANT_CHECK(std::abs(p.across[3].x - 40.0f / 255.0f) < 0.03f && std::abs(p.across[40].x - 200.0f / 255.0f) < 0.03f);
        GIANT_CHECK(std::abs(p.across[3].w - 0.5f) < 0.03f && std::abs(p.across[60].w - 0.5f) < 0.03f);
        GIANT_CHECK(p.down[3].w > 0.98f && p.down[60].w < 0.02f && std::abs(p.down[3].x - p.down[60].x) < 0.03f);
        GIANT_CHECK(std::abs(p.down[3].x - (0.25f * 40.0f + 0.75f * 200.0f) / 255.0f) < 0.03f);
        // (In linear light the mixed rows are brighter than their stored mean turned linear: 0.445 against 0.349.)
        const auto light = [](float v) { return std::pow((v / 255.0f + 0.055f) / 1.055f, 2.4f); };
        GIANT_CHECK(std::abs(p.down_light[3].x - (0.25f * light(40.0f) + 0.75f * light(200.0f))) < 0.03f);
        GIANT_CHECK(std::abs(p.across_light[3].x - light(40.0f)) < 0.01f && std::abs(p.across_light[40].x - light(200.0f)) < 0.03f);
        const ColorSummary none = summarize_color(n);
        GIANT_CHECK(none.across[0].x == 1.0f && none.down[63].w == 1.0f);
        // How a normal map leans: to the right in its left quarter, upright elsewhere.
        const Image tilted = filled(256, 128, [](u32 x, u32, u8* t) {
            t[0] = x < 64 ? 148 : 128; // (0.16)
            t[1] = 128;
            t[2] = 254;
            t[3] = 255;
        });
        Cooked leaning;
        GIANT_CHECK(cook(tilted, normal, leaning, error));
        const ColorSummary lean = summarize_normal(leaning);
        GIANT_CHECK(std::abs(lean.across[3].x * 2.0f - 1.16f) < 0.02f && std::abs(lean.across[40].x * 2.0f - 1.0f) < 0.02f);
        GIANT_CHECK(std::abs(lean.across[3].y * 2.0f - 1.0f) < 0.02f && std::abs(lean.down[3].x * 2.0f - 1.04f) < 0.02f);
        GIANT_CHECK(summarize_normal(c).across[0].x == 1.0f); // (a colour's: none)
    }
    GIANT_CHECK(summarize_color(n).average_at(0.5f).x == 1.0f && summarize_color(n).coverage_at(0.5f) == 1.0f);
    cooked.contents.resize(16);
    GIANT_CHECK(summarize_color(cooked).coverage_at(0.5f) == 1.0f);
}

GIANT_TEST("texture: a roughness image's plain mean is measured on its finest level, whatever its normal map makes of the coarser ones") {
    // Roughness 0.1 and 0.5 in 8 texel squares (a mean of 0.3), under a normal map of sharp bumps.
    const Image rough = filled(256, 256, [](u32 x, u32 y, u8* t) {
        t[0] = 255;
        t[1] = ((x / 8 + y / 8) % 2 == 0) ? 26 : 128; // (roughness is an image's green)
        t[2] = 0;
        t[3] = 255;
    });
    const Image bumps = filled(256, 256, [](u32 x, u32 y, u8* t) {
        const bool tilted = (x + y) % 2 == 0;
        t[0] = tilted ? 218 : 38; // (leaning 45 degrees one way, then the other)
        t[1] = 128;
        t[2] = 218;
        t[3] = 255;
    });
    std::string error;
    CookOptions options;
    options.kind = Kind::roughness_metal;
    Cooked plain;
    GIANT_CHECK(cook(rough, options, plain, error));
    options.normal = &bumps;
    Cooked bumpy;
    GIANT_CHECK(cook(rough, options, bumpy, error));
    const float mean = (26.0f + 128.0f) / (2.0f * 255.0f);
    GIANT_CHECK(std::abs(mean_roughness(plain) - mean) < 0.02f);
    GIANT_CHECK(std::abs(mean_roughness(bumpy) - mean) < 0.02f);
    GIANT_CHECK(std::abs(mean_roughness(bumpy, 7) - mean) < 0.06f); // (from few blocks: near)
    // Its coarsest level is no mean: far rougher under the bumps.
    const std::vector<u8> last = decode_blocks(bumpy.desc.format, 4, 4, std::span<const u8>(bumpy.contents).last(16));
    GIANT_CHECK(last.size() == 64 && last[0] / 255.0f > mean + 0.2f);
    std::printf("roughness mean %.3f: measured %.3f plain, %.3f under bumps, coarsest level %.3f\n", mean, mean_roughness(plain),
                mean_roughness(bumpy), last.empty() ? 0.0f : last[0] / 255.0f);
    // Not of another kind, nor of what does not decode.
    Cooked colour;
    GIANT_CHECK(cook(rough, {}, colour, error) && mean_roughness(colour) < 0.0f);
    Cooked cut = plain;
    cut.contents.resize(100);
    GIANT_CHECK(mean_roughness(cut) < 0.0f && mean_roughness(plain, 0) < 0.0f);
}

GIANT_TEST("texture: colour summaries are exact at any cutoff up to 512 texels, and at 0.5 above") {
    // Alphas of 32, 96, 160 and 255 in equal shares (well between the
    // steps, so block compression does not move them across one).
    const auto image = [](u32 side) {
        u32 seed = 99;
        return filled(side, side, [&seed](u32, u32, u8* t) {
            seed = seed * 1664525u + 1013904223u;
            const u32 pick = seed >> 30;
            t[0] = t[1] = t[2] = static_cast<u8>(40 + pick * 60);
            t[3] = pick == 0 ? 32 : pick == 1 ? 96 : pick == 2 ? 160 : 255;
        });
    };
    std::string error;
    Cooked cooked;
    GIANT_CHECK(cook(image(512), {}, cooked, error));
    const ColorSummary s = summarize_color(cooked);
    GIANT_CHECK(std::abs(s.coverage_at(0.25f) - 0.75f) < 0.02f); // 96 and over
    GIANT_CHECK(std::abs(s.coverage_at(0.5f) - 0.5f) < 0.02f);
    GIANT_CHECK(std::abs(s.coverage_at(0.75f) - 0.25f) < 0.02f);
    // The texels a cutoff leaves are the brighter ones.
    GIANT_CHECK(s.average_at(0.75f).x > s.average_at(0.25f).x && s.average_at(0.25f).x > s.average_at(0.0f).x);
    // Bigger: measured on a mip whose alpha keeps 0.5's coverage (alphas
    // spread evenly, as photographed ones are; the cooker keeps a share by
    // the alpha a count of texels reaches, so many texels on one value
    // move together).
    u32 seed = 5;
    const Image spread = filled(1024, 1024, [&seed](u32, u32, u8* t) {
        seed = seed * 1664525u + 1013904223u;
        t[0] = t[1] = t[2] = 120;
        t[3] = static_cast<u8>(seed >> 24);
    });
    Cooked big;
    GIANT_CHECK(cook(spread, {}, big, error));
    GIANT_CHECK(std::abs(summarize_color(big).coverage_at(0.5f) - summarize_color(big, 1024).coverage_at(0.5f)) < 0.03f);
}

namespace {

// A 16-bit grey PNG, its rows stored unpacked (the smallest writer that makes a true one).
std::vector<u8> grey16_png(u32 width, u32 height, const std::vector<u16>& levels) {
    const auto crc = [](const std::vector<u8>& bytes, usize from) {
        u32 c = 0xFFFFFFFFu;
        for (usize i = from; i < bytes.size(); ++i) {
            c ^= bytes[i];
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        }
        return ~c;
    };
    std::vector<u8> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const auto be32 = [](std::vector<u8>& to, u32 v) {
        for (int shift = 24; shift >= 0; shift -= 8) to.push_back(static_cast<u8>(v >> shift));
    };
    const auto chunk = [&](const char* type, const std::vector<u8>& data) {
        be32(out, static_cast<u32>(data.size()));
        const usize from = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        be32(out, crc(out, from));
    };
    std::vector<u8> header;
    be32(header, width);
    be32(header, height);
    header.insert(header.end(), {16, 0, 0, 0, 0}); // 16 bits, grey, deflate, no filter set, not interlaced
    chunk("IHDR", header);
    std::vector<u8> raw;
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0); // filter: none
        for (u32 x = 0; x < width; ++x) {
            raw.push_back(static_cast<u8>(levels[usize{y} * width + x] >> 8));
            raw.push_back(static_cast<u8>(levels[usize{y} * width + x] & 0xFF));
        }
    }
    GIANT_CHECK(raw.size() < 65536);
    std::vector<u8> packed = {0x78, 0x01, 0x01}; // zlib, one stored block, the last
    const u16 n = static_cast<u16>(raw.size());
    packed.insert(packed.end(), {static_cast<u8>(n & 0xFF), static_cast<u8>(n >> 8), static_cast<u8>(~n & 0xFF),
                                 static_cast<u8>((~n >> 8) & 0xFF)});
    packed.insert(packed.end(), raw.begin(), raw.end());
    u32 a = 1, b = 0;
    for (const u8 v : raw) {
        a = (a + v) % 65521u;
        b = (b + a) % 65521u;
    }
    be32(packed, (b << 16) | a);
    chunk("IDAT", packed);
    chunk("IEND", {});
    return out;
}

} // namespace

GIANT_TEST("texture: a 16-bit grey PNG keeps all its levels; an 8-bit one is spread over them") {
    const std::vector<u16> levels = {0, 1, 255, 256, 32768, 65534, 65535, 12345, 4660};
    const std::vector<u8> png = grey16_png(3, 3, levels);
    Grey16 out;
    std::string error;
    GIANT_CHECK(decode_grey16(png, out, error));
    GIANT_CHECK(out.width == 3 && out.height == 3 && out.levels == levels);
    // An 8-bit colour image: its grey, 0 to 65535.
    const std::vector<u8> rgba = {0, 0, 0, 255, 255, 255, 255, 255, 128, 128, 128, 255, 51, 51, 51, 255};
    const std::string small = encode_png_rgba(2, 2, rgba);
    GIANT_CHECK(decode_grey16(std::span<const u8>(reinterpret_cast<const u8*>(small.data()), small.size()), out, error));
    GIANT_CHECK(out.levels == (std::vector<u16>{0, 65535, 128 * 257, 51 * 257}));
    const u8 junk[] = {1, 2, 3, 4, 5, 6, 7, 8};
    GIANT_CHECK(!decode_grey16(junk, out, error) && out.levels.empty() && !error.empty());
    GIANT_CHECK(!decode_grey16({}, out, error));
}
