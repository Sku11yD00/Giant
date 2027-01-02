#include "texture_library.h"

#include "blockout.h"

#include "broken_images.h"

#include "giant/geometry/chop.h"

#include "live_snapshot.h"

#include "mesh_library.h"

#include "giant/core/log.h"
#include "giant/core/text_files.h"
#include "giant/geometry/gltf.h"
#include "giant/texture/texture.h"

#include <algorithm>
#include <cmath>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <system_error>
#include <thread>

namespace giant::editor {

void TextureLibrary::report_live(LiveReport& report) const {
    u64 ready = 0, ready_bytes = 0, failed = 0, unloaded = 0, cooking = 0;
    for (const Entry& e : m_entries) {
        switch (e.status) {
        case Status::ready: ++ready; ready_bytes += e.bytes; break;
        case Status::failed: ++failed; break;
        case Status::unloaded: ++unloaded; break;
        case Status::cooking: ++cooking; break;
        }
    }
    report.container("textures known", m_entries);
    report.add("textures on the GPU", ready, ready_bytes);
    report.add("textures failed", failed);
    report.add("textures unloaded", unloaded);
    report.add("textures cooking", cooking);
    report.cache("texture names", m_lookup); // (every spelling asked for, kept)
}

namespace {

std::filesystem::path from_utf8(std::string_view path) {
    return std::filesystem::path(std::u8string(path.begin(), path.end()));
}

texture::Kind kind_of(TextureLibrary::Slot slot) {
    switch (slot) {
    case TextureLibrary::Slot::base_color: return texture::Kind::color;
    case TextureLibrary::Slot::normal: return texture::Kind::normal;
    case TextureLibrary::Slot::roughness_metal: return texture::Kind::roughness_metal;
    case TextureLibrary::Slot::occlusion: return texture::Kind::mask;
    case TextureLibrary::Slot::flow: return texture::Kind::flow;
    }
    return texture::Kind::color;
}

bool read_bytes(const std::filesystem::path& path, std::vector<u8>& out, std::string& error) {
    std::optional<std::vector<u8>> bytes = read_binary_file(path);
    if (!bytes) {
        error = "cannot read the file";
        return false;
    }
    out = std::move(*bytes);
    return true;
}

// A value in 0 to 1 of a point of a grid, and the grid's smooth value between its points.
float grain_hash(u32 x, u32 y, u32 seed) {
    u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca6bu ^ seed * 0xc2b2ae35u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return static_cast<float>(h & 0xffffffu) / 16777215.0f;
}

float grain_noise(float x, float y, u32 seed, u32 wrap_x = 0) {
    const float fx = std::floor(x), fy = std::floor(y);
    const float tx = x - fx, ty = y - fy;
    const float sx = tx * tx * (3.0f - 2.0f * tx), sy = ty * ty * (3.0f - 2.0f * ty);
    const auto at = [&](float gx, float gy) {
        i64 ix = static_cast<i64>(gx);
        if (wrap_x != 0) ix = ((ix % wrap_x) + wrap_x) % wrap_x;
        return grain_hash(static_cast<u32>(ix), static_cast<u32>(static_cast<i64>(gy)), seed);
    };
    const float a = at(fx, fy), b = at(fx + 1.0f, fy), c = at(fx, fy + 1.0f), d = at(fx + 1.0f, fy + 1.0f);
    return (a + (b - a) * sx) + ((c + (d - c) * sx) - (a + (b - a) * sx)) * sy;
}

u8 srgb_byte(float linear) {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return static_cast<u8>(std::lround(s * 255.0f));
}

// A trunk's end grain, as a cut shows it (geometry::grain_uv lays a cut on it, the bark on the
// circle 0.5 / k_grain_margin from the middle): growth rings round a pith a little off the middle,
// each a pale early wood darkening to a late line, of uneven widths and wavering as rings do; a
// heart a little darker with a soft, uneven edge; fine rays; two or three drying cracks, bent,
// widest at the pith; the saw's faint streaks; and the dark line of the cambium under the bark.
// Written as a tint of TextureLibrary::k_cut_wood (the cut's plain colour, drawn until the image
// is there): each texel is its colour over that one.
void end_grain(texture::Image& out) {
    constexpr u32 side = 512;
    constexpr float rings = 17.0f;
    constexpr float wood = 0.5f / geometry::k_grain_margin;
    out.width = side;
    out.height = side;
    out.rgba.resize(static_cast<usize>(side) * side * 4);
    const auto& base = TextureLibrary::k_cut_wood;
    for (u32 y = 0; y < side; ++y) {
        for (u32 x = 0; x < side; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(side) - 0.5f;
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(side) - 0.5f;
            const float out_r = std::sqrt(u * u + v * v) / wood; // 0 at the middle, 1 at the bark
            // The pith sits off the middle; the rings are round it there and follow the bark at
            // the rim (the offset dies away outward).
            const float fade = std::clamp(1.0f - out_r, 0.0f, 1.0f);
            const float pu = u - 0.07f * wood * fade, pv = v + 0.05f * wood * fade;
            const float turn = std::atan2(pv, pu) / 6.2831853f + 0.5f; // 0 to 1 round the pith
            float r = std::sqrt(pu * pu + pv * pv) / wood;
            // Rings are not circles: they bulge by the side (slow, the same for every ring) and
            // waver ring by ring; less toward the bark, which the cut's own outline is.
            r *= 1.0f + fade * (0.25f * (grain_noise(turn * 5.0f, 0.5f, 11, 5) - 0.5f) + 0.15f * (grain_noise(turn * 13.0f, r * 3.0f, 12, 13) - 0.5f));
            // (Wider rings near the pith, as a young tree grows fast; good years and lean ones.)
            const float age = std::max(0.0f, std::pow(std::clamp(r, 0.0f, 2.0f), 0.8f) * rings +
                                                 1.2f * (grain_noise(turn * 3.0f, r * 3.0f + 40.0f, 13, 3) - 0.5f) * std::clamp(r * 3.0f, 0.0f, 1.0f));
            const float in_ring = age - std::floor(age);
            const float late = std::clamp((in_ring - 0.55f) / 0.35f, 0.0f, 1.0f) * std::clamp((1.0f - in_ring) / 0.06f, 0.0f, 1.0f);
            const float ring_shade = 0.6f + 0.4f * grain_hash(static_cast<u32>(age), 7, 14); // some years darker
            // The heart: soft, and its edge uneven.
            const float heart_edge = 0.38f + 0.14f * (grain_noise(turn * 4.0f, 1.5f, 18, 4) - 0.5f);
            const float heart = 1.0f - std::clamp((r - heart_edge) / 0.3f, 0.0f, 1.0f);
            // Linear colours: sapwood, heartwood.
            float red = 0.50f + (0.40f - 0.50f) * heart;
            float green = 0.36f + (0.26f - 0.36f) * heart;
            float blue = 0.20f + (0.13f - 0.20f) * heart;
            float shade = 1.0f - 0.38f * late * ring_shade;
            // Rays: fine pale lines from the pith out. Speckle: the wood's pores. Streaks: the saw.
            shade *= 1.0f + 0.07f * (grain_noise(turn * 220.0f, r * 2.0f, 15, 220) - 0.5f) * std::clamp(r * 4.0f, 0.0f, 1.0f);
            shade *= 0.94f + 0.12f * grain_noise(u * 180.0f + 80.0f, v * 180.0f + 80.0f, 16);
            shade *= 0.96f + 0.08f * grain_noise((u * 0.93f + v * 0.37f) * 90.0f + 200.0f, (v * 0.93f - u * 0.37f) * 4.0f + 200.0f, 19);
            // Cracks: three from the pith, each its own way and length, bent, widest at the pith.
            for (u32 c = 0; c < 3; ++c) {
                const float way = (static_cast<float>(c) + 0.15f + 0.7f * grain_hash(c, 3, 17)) / 3.0f;
                const float reach = 0.3f + 0.45f * grain_hash(c, 4, 17);
                if (r >= reach) continue;
                float off = turn - way - 0.02f * (grain_noise(r * 9.0f, static_cast<float>(c) + 0.5f, 20) - 0.5f);
                off = std::fabs(off - std::round(off)) * 6.2831853f * r; // across the crack, in trunk radii
                const float thick = 0.012f * (1.0f - r / reach) + 0.002f;
                if (off < thick) shade *= 0.4f + 0.6f * (off / thick);
            }
            // The pith, and the cambium's dark line under the bark (and whatever lies past it).
            shade *= 1.0f - 0.5f * std::clamp(1.0f - r / 0.025f, 0.0f, 1.0f);
            const float skin = std::clamp((out_r - 0.965f) / 0.025f, 0.0f, 1.0f);
            red += (0.16f - red) * skin;
            green += (0.11f - green) * skin;
            blue += (0.07f - blue) * skin;
            u8* texel = &out.rgba[(static_cast<usize>(y) * side + x) * 4];
            texel[0] = srgb_byte(red * shade / base[0]);
            texel[1] = srgb_byte(green * shade / base[1]);
            texel[2] = srgb_byte(blue * shade / base[2]);
            texel[3] = 255;
        }
    }
}

// Decodes an image file, or an image inside a glTF ("file.glb#image2"):
// false with the reason.
bool load_image(const std::string& path, texture::Image& out, std::string& error) {
    if (TextureLibrary::built_in_image(path, out)) return true;
    std::vector<u8> bytes;
    std::string file;
    u32 index = 0;
    if (TextureLibrary::split_image_ref(path, file, index)) {
        if (!geometry::read_gltf_image(from_utf8(file), index, bytes, error)) return false;
    } else if (!read_bytes(from_utf8(path), bytes, error)) {
        return false;
    }
    return texture::decode_image(bytes, out, error);
}

// The red (or `channel`) of `from` where texel (x, y) of an image `width` by `height` lies (the
// same place on the surface in both; blended between texels when the sizes differ).
u8 grey_at(const texture::Image& from, u32 x, u32 y, u32 width, u32 height, u32 channel = 0) {
    if (from.width == width && from.height == height) return from.rgba[(static_cast<usize>(y) * width + x) * 4 + channel];
    const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * static_cast<float>(from.width) - 0.5f;
    const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * static_cast<float>(from.height) - 0.5f;
    const float fx = std::clamp(u, 0.0f, static_cast<float>(from.width - 1));
    const float fy = std::clamp(v, 0.0f, static_cast<float>(from.height - 1));
    const u32 x0 = static_cast<u32>(fx), y0 = static_cast<u32>(fy);
    const u32 x1 = std::min(x0 + 1, from.width - 1), y1 = std::min(y0 + 1, from.height - 1);
    const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
    const auto at = [&](u32 px, u32 py) { return static_cast<float>(from.rgba[(static_cast<usize>(py) * from.width + px) * 4 + channel]); };
    const float value = (at(x0, y0) * (1.0f - tx) + at(x1, y0) * tx) * (1.0f - ty) + (at(x0, y1) * (1.0f - tx) + at(x1, y1) * tx) * ty;
    return static_cast<u8>(std::clamp(value + 0.5f, 0.0f, 255.0f));
}

bool whole(const texture::Image& image) {
    return image.width > 0 && image.height > 0 && image.rgba.size() >= static_cast<usize>(image.width) * image.height * 4;
}

constexpr u64 k_fnv_basis = 1469598103934665603ull;
constexpr u64 k_fnv_prime = 1099511628211ull;

u64 hash_u64(u64 h, u64 v) {
    for (int i = 0; i < 8; ++i) h = (h ^ ((v >> (i * 8)) & 0xFF)) * k_fnv_prime;
    return h;
}

u64 hash_text(u64 h, std::string_view text) {
    for (const char c : text) h = (h ^ static_cast<u8>(c)) * k_fnv_prime;
    return (h ^ 0xFF) * k_fnv_prime; // ends each string, so "ab"+"c" is not "a"+"bc"
}

// The file's size and change time, hashed in (so an edited file cooks
// again); for an image inside a glTF, the glTF's and its buffer files'
// (a .gltf's images can live in its .bin).
u64 hash_one_file(u64 h, const std::filesystem::path& p, bool& ok) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec) {
        ok = false;
        return h;
    }
    const auto time = std::filesystem::last_write_time(p, ec);
    if (ec) {
        ok = false;
        return h;
    }
    h = hash_u64(h, static_cast<u64>(size));
    return hash_u64(h, static_cast<u64>(time.time_since_epoch().count()));
}

u64 hash_file_state(u64 h, const std::string& path, bool& ok) {
    // (An image the editor makes itself: its recipe's version is its state.)
    if (path.starts_with(TextureLibrary::k_built_in_prefix)) return hash_u64(h, TextureLibrary::k_built_in_version);
    std::string file;
    u32 index = 0;
    if (!TextureLibrary::split_image_ref(path, file, index)) return hash_one_file(h, from_utf8(path), ok);
    h = hash_one_file(h, from_utf8(file), ok);
    if (!ok) return h;
    std::string lower = file;
    for (char& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (lower.ends_with(".glb")) return h; // (its images are in its own chunk; reading it all would cost)
    for (const std::filesystem::path& buffer : geometry::gltf_buffer_files(from_utf8(file))) {
        bool buffer_ok = true;
        h = hash_one_file(h, buffer, buffer_ok);
        if (!buffer_ok) h = hash_u64(h, 0); // missing: the cook fails, and says why
    }
    return h;
}

std::string hex(u64 v) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
    return text;
}

} // namespace

// A finished job, waiting for update() to take it.
struct TextureLibrary::Done {
    Ref ref = k_no_ref;
    u32 generation = 0;
    bool ok = false;
    std::string error;
    std::string warning;
    texture::Cooked cooked;
    texture::ColorSummary summary; // base colour, or a normal map's slices: measured on the worker
    float roughness_mean = -1.0f;  // roughness and metal: its roughness's mean (under 0: not known)
    std::filesystem::path file; // the .gtex it is in (read from, or written to), if any
    bool from_cache = false;
    bool preview = false; // a small first version while the whole one cooks (shown only if nothing is yet)
    float seconds = 0.0f;
};

// Finer levels read on a worker, waiting for update() to stream them.
struct TextureLibrary::LevelsDone {
    Ref ref = k_no_ref;
    u32 generation = 0;
    render::TextureId id = render::k_no_texture;
    u32 from_mip = 0; // the first level on the GPU when asked
    u32 to_mip = 0;   // the finest read
    std::vector<u8> bytes;
    bool ok = false;
    std::string error;
};

bool TextureLibrary::split_image_ref(std::string_view path, std::string& file, u32& image) {
    const usize hash = path.rfind("#image");
    if (hash == std::string_view::npos || hash == 0) return false;
    const std::string_view digits = path.substr(hash + 6);
    if (digits.empty() || digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string_view::npos) {
        return false;
    }
    file.assign(path.substr(0, hash));
    image = 0;
    for (const char c : digits) image = image * 10 + static_cast<u32>(c - '0');
    return true;
}

const char* TextureLibrary::to_string(Slot slot) {
    switch (slot) {
    case Slot::base_color: return "base_color";
    case Slot::normal: return "normal";
    case Slot::roughness_metal: return "roughness_metal";
    case Slot::occlusion: return "occlusion";
    case Slot::flow: return "flow";
    }
    return "base_color";
}

const char* TextureLibrary::to_string(Status status) {
    switch (status) {
    case Status::cooking: return "cooking";
    case Status::ready: return "ready";
    case Status::failed: return "failed";
    case Status::unloaded: return "unloaded";
    }
    return "cooking";
}

void TextureLibrary::pack_grey(texture::Image& image, bool is_metal, const texture::Image* metal, bool named) {
    if (!whole(image)) return;
    const bool has_metal = metal != nullptr && whole(*metal);
    for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
            u8* texel = &image.rgba[(static_cast<usize>(y) * image.width + x) * 4];
            const u8 grey = texel[0];
            texel[0] = 255;
            texel[1] = is_metal ? u8{255} : grey;
            texel[2] = is_metal ? grey : has_metal ? grey_at(*metal, x, y, image.width, image.height) : named ? u8{0} : u8{255};
            texel[3] = 255;
        }
    }
}

void TextureLibrary::pack_masks(texture::Image& image, const texture::Image* spread) {
    if (!whole(image)) return;
    const bool has = spread != nullptr && whole(*spread);
    // (The larger image's size for both, so that a small flat one beside a painted one does not
    // blur it away: Character Creator writes a 4 by 4 white image for a mask that is not painted.)
    const bool wider = has && u64{spread->width} * spread->height > u64{image.width} * image.height;
    texture::Image out;
    out.width = wider ? spread->width : image.width;
    out.height = wider ? spread->height : image.height;
    // (Broad areas, never drawn sharper than k_masks_side texels a side: larger images are
    // averaged down to it, a sixteenth of a 4096 image's memory and cooking.)
    u32 taps = 1;
    while (std::max(out.width, out.height) > k_masks_side) {
        out.width = std::max(out.width / 2, 1u);
        out.height = std::max(out.height / 2, 1u);
        taps *= 2;
    }
    taps = std::min(taps, 4u);
    out.rgba.assign(static_cast<usize>(out.width) * out.height * 4, 255);
    // An image's grey under texel (x, y) of the output: the average of taps by taps places in it.
    const auto under = [&](const texture::Image& from, u32 x, u32 y) -> u8 {
        if (taps == 1 || (from.width <= out.width && from.height <= out.height)) return grey_at(from, x, y, out.width, out.height);
        u32 sum = 0;
        for (u32 j = 0; j < taps; ++j) {
            for (u32 i = 0; i < taps; ++i) sum += grey_at(from, x * taps + i, y * taps + j, out.width * taps, out.height * taps);
        }
        return static_cast<u8>((sum + taps * taps / 2) / (taps * taps));
    };
    // (The pore mask as its fourth root: a roughness texture's first channel is averaged to the
    // fourth power into its smaller levels, so the mask itself is what averages, and the shader
    // raises it back. With no spread mask, mid grey: the strength as it is.)
    std::array<u8, 256> root{};
    for (u32 v = 0; v < 256; ++v) root[v] = static_cast<u8>(std::lround(std::pow(static_cast<double>(v) / 255.0, 0.25) * 255.0));
    for (u32 y = 0; y < out.height; ++y) {
        for (u32 x = 0; x < out.width; ++x) {
            u8* texel = &out.rgba[(static_cast<usize>(y) * out.width + x) * 4];
            texel[1] = root[under(image, x, y)];
            texel[2] = has ? under(*spread, x, y) : u8{128};
        }
    }
    image = std::move(out);
}

void TextureLibrary::pack_occlusion(texture::Image& image, const texture::Image* occlusion, bool beside) {
    if (!whole(image)) return;
    const bool has = occlusion != nullptr && whole(*occlusion);
    for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
            u8* texel = &image.rgba[(static_cast<usize>(y) * image.width + x) * 4];
            if (beside) {
                // Roughness stays in green; the occlusion image's red goes where metal was.
                texel[2] = has ? grey_at(*occlusion, x, y, image.width, image.height) : u8{255};
            } else {
                // The image is the occlusion itself: full roughness beside it.
                texel[2] = texel[0];
                texel[1] = 255;
            }
            texel[0] = 255;
            texel[3] = 255;
        }
    }
}

namespace {
// An image's texel under another's (x, y), bilinear, 0 to 1 a channel.
struct Under {
        const texture::Image* image = nullptr;
        std::vector<u32> x0, x1;
        std::vector<float> tx;
        u32 y0 = 0, y1 = 0;
        float ty = 0.0f;
        Under(const texture::Image* from, u32 width) : image(from != nullptr && whole(*from) ? from : nullptr) {
            if (image == nullptr) return;
            x0.resize(width), x1.resize(width), tx.resize(width);
            for (u32 x = 0; x < width; ++x) {
                const float where = std::clamp((static_cast<float>(x) + 0.5f) / static_cast<float>(width) * static_cast<float>(image->width) - 0.5f,
                                            0.0f, static_cast<float>(image->width - 1));
                x0[x] = static_cast<u32>(where);
                x1[x] = std::min(x0[x] + 1, image->width - 1);
                tx[x] = where - static_cast<float>(x0[x]);
            }
        }
        void row(u32 y, u32 height) {
            if (image == nullptr) return;
            const float where = std::clamp((static_cast<float>(y) + 0.5f) / static_cast<float>(height) * static_cast<float>(image->height) - 0.5f,
                                        0.0f, static_cast<float>(image->height - 1));
            y0 = static_cast<u32>(where);
            y1 = std::min(y0 + 1, image->height - 1);
            ty = where - static_cast<float>(y0);
        }
        float at(u32 x, u32 channel) const {
            const u8* const top = image->rgba.data() + static_cast<usize>(y0) * image->width * 4 + channel;
            const u8* const low = image->rgba.data() + static_cast<usize>(y1) * image->width * 4 + channel;
            const usize a = usize{x0[x]} * 4, b = usize{x1[x]} * 4;
            const float upper = static_cast<float>(top[a]) * (1.0f - tx[x]) + static_cast<float>(top[b]) * tx[x];
            const float lower = static_cast<float>(low[a]) * (1.0f - tx[x]) + static_cast<float>(low[b]) * tx[x];
            return (upper * (1.0f - ty) + lower * ty) / 255.0f;
        }
};
} // namespace

void TextureLibrary::add_normals(texture::Image& image, const texture::Image& second, float strength) {
    if (!whole(image) || !whole(second) || !(strength > 0.0f)) return;
    strength = std::min(strength, 2.0f);
    Under other(&second, image.width);
    const float flat = std::min(strength, 1.0f); // (how much of the second's own lean from straight up counts)
    for (u32 y = 0; y < image.height; ++y) {
        other.row(y, image.height);
        u8* texel = &image.rgba[static_cast<usize>(y) * image.width * 4];
        for (u32 x = 0; x < image.width; ++x, texel += 4) {
            const float ax = static_cast<float>(texel[0]) / 127.5f - 1.0f, ay = static_cast<float>(texel[1]) / 127.5f - 1.0f;
            const float bx = other.at(x, 0) * 2.0f - 1.0f, by = other.at(x, 1) * 2.0f - 1.0f;
            // (Texels that are no direction, as the white outside a map's islands: left as they are.)
            if (ax * ax + ay * ay > 1.2f || bx * bx + by * by > 1.2f) continue;
            const float az = std::sqrt(std::max(1.0f - ax * ax - ay * ay, 0.0f));
            const float bz = std::sqrt(std::max(1.0f - bx * bx - by * by, 0.0f));
            float nx = ax + bx * strength, ny = ay + by * strength, nz = az * (1.0f + (bz - 1.0f) * flat);
            const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (!(length > 1e-6f)) continue; // (nothing to say which way: as it was)
            nx /= length, ny /= length, nz /= length;
            texel[0] = static_cast<u8>(std::clamp(nx * 127.5f + 128.0f, 0.0f, 255.0f));
            texel[1] = static_cast<u8>(std::clamp(ny * 127.5f + 128.0f, 0.0f, 255.0f));
            texel[2] = static_cast<u8>(std::clamp(nz * 127.5f + 128.0f, 0.0f, 255.0f));
        }
    }
}

void TextureLibrary::pack_shade(texture::Image& image, const world::ColourShade& shade, const texture::Image* gradient,
                                const texture::Image* kinds, const texture::Image* hollows, const texture::Image* overlay) {
    if (!whole(image)) return;
    const auto within = [](float v, float most, float otherwise) { return std::isfinite(v) ? std::clamp(v, 0.0f, most) : otherwise; };
    Under front(gradient, image.width), kind(kinds, image.width), hollow(hollows, image.width), over(overlay, image.width);
    const float laid = within(shade.overlay_strength, 1.0f, 0.0f);
    if (!(laid > 0.0f)) over.image = nullptr;
    const u32 channel = std::min(shade.gradient_channel, 2u);
    const float to_front = within(shade.front, 4.0f, 1.0f), to_back = within(shade.back, 4.0f, 1.0f);
    const float bright[2] = {within(shade.brightness[0], 4.0f, 1.0f), within(shade.brightness[1], 4.0f, 1.0f)};
    const float vivid[2] = {within(shade.saturation[0], 4.0f, 1.0f), within(shade.saturation[1], 4.0f, 1.0f)};
    const float power[3] = {within(shade.hollow_power[0], 8.0f, 0.0f), within(shade.hollow_power[1], 8.0f, 0.0f),
                            within(shade.hollow_power[2], 8.0f, 0.0f)};
    // (An image with no alpha of its own reads as 255 all over: no third hollow.)
    const bool deep = hollow.image != nullptr && (power[0] > 0.0f || power[1] > 0.0f || power[2] > 0.0f);
    std::array<float, 256> linear{};
    for (usize i = 0; i < linear.size(); ++i) {
        const float c = static_cast<float>(i) / 255.0f;
        linear[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    // (Back to a byte with no power per texel: the byte whose own range of linear light it is in.)
    std::array<float, 255> upper{}; // upper[i]: the linear light where byte i gives way to i + 1
    for (usize i = 0; i < upper.size(); ++i) {
        const float c = (static_cast<float>(i) + 0.5f) / 255.0f;
        upper[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    // (A guess from a table, never more than one byte off, then set right by those.)
    constexpr usize k_guesses = 4096;
    std::vector<u8> guess(k_guesses + 1);
    for (usize i = 0; i < guess.size(); ++i) {
        const float c = static_cast<float>(i) / static_cast<float>(k_guesses);
        guess[i] = static_cast<u8>(std::upper_bound(upper.begin(), upper.end(), c) - upper.begin());
    }
    const auto encoded = [&upper, &guess](float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        usize b = guess[static_cast<usize>(c * static_cast<float>(k_guesses))];
        while (b < 255 && c >= upper[b]) ++b;
        while (b > 0 && c < upper[b - 1]) --b;
        return static_cast<u8>(b);
    };
    // (Nor for a hollow: its channel's power from a table, between two of its entries.)
    constexpr usize k_steps = 1024;
    std::array<std::vector<float>, 3> raised;
    for (u32 h = 0; deep && h < 3; ++h) {
        if (power[h] <= 0.0f) continue;
        raised[h].resize(k_steps + 2);
        for (usize i = 0; i < raised[h].size(); ++i) {
            raised[h][i] = std::pow(std::min(static_cast<float>(i) / static_cast<float>(k_steps), 1.0f), power[h]);
        }
    }
    // (A front and back alike: the gradient says nothing.)
    if (to_front == to_back) front.image = nullptr;
    for (u32 y = 0; y < image.height; ++y) {
        front.row(y, image.height), kind.row(y, image.height), hollow.row(y, image.height), over.row(y, image.height);
        u8* texel = &image.rgba[static_cast<usize>(y) * image.width * 4];
        for (u32 x = 0; x < image.width; ++x, texel += 4) {
            // The first kind where there is no image of them, else by its green.
            const float first = kind.image != nullptr ? kind.at(x, 1) : 1.0f;
            // (Each kind's finished colour, then between them: brightness, and saturation times it.)
            const float brightness = bright[1] + (bright[0] - bright[1]) * first;
            const float vividness = vivid[1] * bright[1] + (vivid[0] * bright[0] - vivid[1] * bright[1]) * first;
            float light = front.image != nullptr ? to_back + (to_front - to_back) * front.at(x, channel) : to_front;
            if (deep) {
                for (u32 h = 0; h < 3; ++h) {
                    if (raised[h].empty()) continue;
                    const float at = std::clamp(hollow.at(x, h + 1), 0.0f, 1.0f) * static_cast<float>(k_steps);
                    const usize under = static_cast<usize>(at);
                    const float t = at - static_cast<float>(under);
                    light *= raised[h][under] + (raised[h][under + 1] - raised[h][under]) * t;
                }
            }
            // (The overlay on the colours as painted, not in linear light: a layer's mid grey,
            // byte 128, is what changes nothing, as in the paint programs such layers come from.)
            if (over.image != nullptr) {
                for (u32 c = 0; c < 3; ++c) {
                    const float b = static_cast<float>(texel[c]) / 255.0f, o = over.at(x, c);
                    const float blended = shade.overlay_multiplies ? b * o : b <= 0.5f ? 2.0f * b * o : 1.0f - 2.0f * (1.0f - b) * (1.0f - o);
                    texel[c] = static_cast<u8>(std::clamp((b + (blended - b) * laid) * 255.0f + 0.5f, 0.0f, 255.0f));
                }
            }
            float rgb[3] = {linear[texel[0]], linear[texel[1]], linear[texel[2]]};
            // (Saturation about the colour's luminance, as Character Creator's shaders have it.)
            const float grey = 0.2126729f * rgb[0] + 0.7151522f * rgb[1] + 0.0721750f * rgb[2];
            for (float& c : rgb) c = std::max(grey * brightness + (c - grey) * vividness, 0.0f) * light;
            texel[0] = encoded(rgb[0]), texel[1] = encoded(rgb[1]), texel[2] = encoded(rgb[2]);
        }
    }
}

void TextureLibrary::pack_shine(texture::Image& image, const world::SkinShine& shine, const texture::Image* mask,
                                const texture::Image* cavity, std::span<const texture::Image* const> areas) {
    if (!whole(image)) return;
    // One channel of an image, read a row at a time at the packed one's size (0 to 1, bilinear). The
    // columns' taps are found once: worked out for every texel of every mask, a head's took seconds.
    struct Channel {
        const texture::Image* image;
        u32 channel;
        float more;
        std::vector<u32> x0, x1;
        std::vector<float> tx, row;
        Channel(const texture::Image& from, u32 which, float amount, u32 width)
            : image(&from), channel(which), more(amount), x0(width), x1(width), tx(width), row(width) {
            for (u32 x = 0; x < width; ++x) {
                const float at = std::clamp((static_cast<float>(x) + 0.5f) / static_cast<float>(width) * static_cast<float>(from.width) - 0.5f,
                                            0.0f, static_cast<float>(from.width - 1));
                x0[x] = static_cast<u32>(at);
                x1[x] = std::min(x0[x] + 1, from.width - 1);
                tx[x] = at - static_cast<float>(x0[x]);
            }
        }
        void read(u32 y, u32 height) {
            const float at = std::clamp((static_cast<float>(y) + 0.5f) / static_cast<float>(height) * static_cast<float>(image->height) - 0.5f,
                                        0.0f, static_cast<float>(image->height - 1));
            const u32 y0 = static_cast<u32>(at), y1 = std::min(y0 + 1, image->height - 1);
            const float ty = at - static_cast<float>(y0);
            const u8* const top = image->rgba.data() + static_cast<usize>(y0) * image->width * 4 + channel;
            const u8* const low = image->rgba.data() + static_cast<usize>(y1) * image->width * 4 + channel;
            for (usize x = 0; x < row.size(); ++x) {
                const usize a = usize{x0[x]} * 4, b = usize{x1[x]} * 4;
                const float upper = static_cast<float>(top[a]) * (1.0f - tx[x]) + static_cast<float>(top[b]) * tx[x];
                const float lower = static_cast<float>(low[a]) * (1.0f - tx[x]) + static_cast<float>(low[b]) * tx[x];
                row[x] = (upper * (1.0f - ty) + lower * ty) / 255.0f;
            }
        }
    };
    const float deep = std::isfinite(shine.cavity) ? std::clamp(shine.cavity, 0.0f, 1.0f) : 0.5f;
    std::vector<Channel> parts; // (only the channels that change something)
    for (usize a = 0; a < areas.size() && a < shine.areas.size(); ++a) {
        if (areas[a] == nullptr || !whole(*areas[a])) continue;
        const texture::Image& from = *areas[a];
        // (An image with no alpha of its own reads as 255 all over: no area, not all of the skin.)
        bool alpha = false;
        for (usize i = 3; !alpha && i < static_cast<usize>(from.width) * from.height * 4; i += 4) alpha = from.rgba[i] != 255;
        for (u32 c = 0; c < (alpha ? 4u : 3u); ++c) {
            const float gloss = shine.areas[a].gloss[c];
            if (std::isfinite(gloss) && std::abs(gloss - 1.0f) > 1e-4f) parts.emplace_back(from, c, std::clamp(gloss, 0.0f, 2.0f) - 1.0f, image.width);
        }
    }
    std::vector<Channel> kept; // what it keeps of its highlights: 1 less `more` of what each lacks
    if (mask != nullptr && whole(*mask)) kept.emplace_back(*mask, 0u, 1.0f, image.width);
    if (cavity != nullptr && whole(*cavity) && deep > 0.0f) kept.emplace_back(*cavity, 0u, deep, image.width);
    // Where water lies on it: the texels whose middles are in a spot.
    const float wet = std::isfinite(shine.wet) ? std::clamp(shine.wet, 0.0f, 1.0f) : 1.0f;
    const auto under_water = [&](u32 x, u32 y) {
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(image.width);
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(image.height);
        return std::any_of(shine.wet_spots.begin(), shine.wet_spots.end(),
                           [&](const std::array<float, 4>& s) { return u >= s[0] && v >= s[1] && u <= s[2] && v <= s[3]; });
    };
    for (u32 y = 0; y < image.height; ++y) {
        for (Channel& p : parts) p.read(y, image.height);
        for (Channel& k : kept) k.read(y, image.height);
        u8* texel = &image.rgba[static_cast<usize>(y) * image.width * 4];
        for (u32 x = 0; x < image.width; ++x, texel += 4) {
            float gloss = 1.0f;
            for (const Channel& p : parts) gloss += p.more * p.row[x];
            if (gloss != 1.0f) {
                const float smooth = std::clamp((255.0f - static_cast<float>(texel[1])) * std::max(gloss, 0.0f), 0.0f, 255.0f);
                texel[1] = static_cast<u8>(255.0f - smooth + 0.5f);
            }
            float keeps = 1.0f;
            for (const Channel& k : kept) keeps *= 1.0f - k.more * (1.0f - k.row[x]);
            if (wet > 0.0f && !shine.wet_spots.empty() && under_water(x, y)) {
                // (Smooth, and whole: the film fills the pores the cavities darken.)
                texel[1] = static_cast<u8>(static_cast<float>(texel[1]) * (1.0f - wet) + 0.5f);
                keeps += (1.0f - keeps) * wet;
            }
            texel[0] = 255;
            texel[2] = static_cast<u8>(std::clamp(keeps, 0.0f, 1.0f) * 255.0f + 0.5f);
            texel[3] = 255;
        }
    }
}

void TextureLibrary::level_under_water(texture::Image& normals, const world::SkinShine& shine) {
    const float wet = std::isfinite(shine.wet) ? std::clamp(shine.wet, 0.0f, 1.0f) : 1.0f;
    if (!whole(normals) || wet <= 0.0f) return;
    // (And a little round each spot: the roughness texels at its rim average what is beside it.)
    for (const std::array<float, 4>& s : shine.wet_spots) {
        if (!(s[0] <= s[2] && s[1] <= s[3])) continue;
        const auto texel = [](float at, u32 side, i64 more) {
            return static_cast<u32>(std::clamp(static_cast<i64>(std::floor(static_cast<double>(at) * side)) + more, i64{0}, static_cast<i64>(side) - 1));
        };
        const i64 more_x = normals.width / 512 + 1, more_y = normals.height / 512 + 1;
        const u32 x0 = texel(s[0], normals.width, -more_x), x1 = texel(s[2], normals.width, more_x);
        const u32 y0 = texel(s[1], normals.height, -more_y), y1 = texel(s[3], normals.height, more_y);
        for (u32 y = y0; y <= y1; ++y) {
            u8* n = &normals.rgba[(static_cast<usize>(y) * normals.width + x0) * 4];
            for (u32 x = x0; x <= x1; ++x, n += 4) {
                constexpr std::array<float, 3> flat{128.0f, 128.0f, 255.0f};
                for (usize c = 0; c < 3; ++c) n[c] = static_cast<u8>(static_cast<float>(n[c]) * (1.0f - wet) + flat[c] * wet + 0.5f);
            }
        }
    }
}

namespace {
constexpr u32 k_opacity_fine_enough = 1024;
} // namespace

void TextureLibrary::take_opacity(texture::Image& image, const texture::Image& opacity, u32 max_side) {
    // An opacity map finer than its colour (Character Creator's eyelashes: a 128-texel brown under
    // a 512-texel strand mask) keeps its own detail: the colour is drawn up to its size first (no
    // finer than twice what the cook keeps), else the strands were averaged into the colour's few
    // texels and cut out as blobs. A colour already k_opacity_fine_enough a side keeps its size (a
    // 2048 lash colour under a 4096 mask looked the same drawn up, at four times the memory).
    if (whole(image) && whole(opacity) && std::max(image.width, image.height) < k_opacity_fine_enough) {
        const u32 cap = std::max(max_side, 1u) * 2u;
        const u32 width = std::max(image.width, std::min(opacity.width, cap));
        const u32 height = std::max(image.height, std::min(opacity.height, cap));
        if (width > image.width || height > image.height) {
            texture::Image wide;
            wide.width = width;
            wide.height = height;
            wide.rgba.resize(static_cast<usize>(width) * height * 4);
            // (Bilinear, each column's and row's weights worked out once.)
            struct Tap {
                u32 a, b;
                float t;
            };
            const auto taps = [](u32 to, u32 from) {
                std::vector<Tap> out(to);
                for (u32 i = 0; i < to; ++i) {
                    const float f = std::clamp((static_cast<float>(i) + 0.5f) / static_cast<float>(to) * static_cast<float>(from) - 0.5f,
                                               0.0f, static_cast<float>(from - 1));
                    const u32 a = static_cast<u32>(f);
                    out[i] = {a, std::min(a + 1, from - 1), f - static_cast<float>(a)};
                }
                return out;
            };
            const std::vector<Tap> xs = taps(width, image.width), ys = taps(height, image.height);
            for (u32 y = 0; y < height; ++y) {
                const u8* row0 = &image.rgba[static_cast<usize>(ys[y].a) * image.width * 4];
                const u8* row1 = &image.rgba[static_cast<usize>(ys[y].b) * image.width * 4];
                for (u32 x = 0; x < width; ++x) {
                    u8* texel = &wide.rgba[(static_cast<usize>(y) * width + x) * 4];
                    for (u32 c = 0; c < 4; ++c) {
                        const float top = row0[xs[x].a * 4 + c] * (1.0f - xs[x].t) + row0[xs[x].b * 4 + c] * xs[x].t;
                        const float bottom = row1[xs[x].a * 4 + c] * (1.0f - xs[x].t) + row1[xs[x].b * 4 + c] * xs[x].t;
                        texel[c] = static_cast<u8>(std::clamp(top + (bottom - top) * ys[y].t + 0.5f, 0.0f, 255.0f));
                    }
                }
            }
            image = std::move(wide);
        }
    }
    take_coverage(image, opacity, false);
}

void TextureLibrary::take_coverage(texture::Image& image, const texture::Image& cover, bool of_alpha) {
    if (!whole(image) || !whole(cover)) return;
    const u32 channel = of_alpha ? 3u : 0u;
    for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
            u8& alpha = image.rgba[(static_cast<usize>(y) * image.width + x) * 4 + 3];
            alpha = static_cast<u8>((static_cast<u32>(alpha) * grey_at(cover, x, y, image.width, image.height, channel) + 127) / 255);
        }
    }
}

usize TextureLibrary::KeyHash::operator()(const Key& k) const {
    u64 h = hash_text(k_fnv_basis, k.path);
    h = hash_text(h, k.normal);
    // (Only where set: a key without them hashes as it did, so the textures cooked before keep their files.)
    if (!k.second.empty() || k.grey != 0) {
        h = hash_text(h, k.second);
        h = (h ^ static_cast<u64>(k.grey)) * k_fnv_prime;
    }
    if (!k.occlusion.empty()) h = hash_text(h ^ 0x6f63636cu, k.occlusion);
    if (!k.shine.empty()) {
        const auto number = [&h](float v) {
            u32 bits = 0;
            std::memcpy(&bits, &v, 4);
            h = (h ^ bits) * k_fnv_prime;
        };
        h = hash_text(hash_text(h ^ 0x7368696eu, k.shine.mask), k.shine.cavity_map);
        number(k.shine.cavity);
        for (const world::SkinShineArea& a : k.shine.areas) {
            h = hash_text(h, a.mask);
            for (const float g : a.gloss) number(g);
        }
        if (!k.shine.wet_spots.empty()) { // (only where set, as above)
            number(k.shine.wet);
            for (const std::array<float, 4>& w : k.shine.wet_spots) {
                for (const float at : w) number(at);
            }
        }
    }
    if (!k.shade.empty()) {
        const world::ColourShade& s = k.shade;
        h = hash_text(hash_text(hash_text(hash_text(h ^ 0x73686164u, s.gradient), s.kinds), s.hollows), s.overlay);
        h = (h ^ (s.gradient_channel | (s.overlay_multiplies ? 0x100u : 0u))) * k_fnv_prime;
        for (const float v : {s.front, s.back, s.brightness[0], s.brightness[1], s.saturation[0], s.saturation[1], s.hollow_power[0],
                              s.hollow_power[1], s.hollow_power[2], s.overlay_strength}) {
            const float value = v + 0.0f; // (-0 is 0: equal keys, one hash)
            u32 bits = 0;
            std::memcpy(&bits, &value, 4);
            h = (h ^ bits) * k_fnv_prime;
        }
    }
    if (k.slot == Slot::normal && !k.second.empty()) {
        u32 bits = 0;
        const float value = k.strength + 0.0f;
        std::memcpy(&bits, &value, 4);
        h = (h ^ bits) * k_fnv_prime;
    }
    h = (h ^ static_cast<u64>(k.slot)) * k_fnv_prime;
    h = (h ^ (k.green_down ? 1u : 0u)) * k_fnv_prime;
    return static_cast<usize>(h);
}

namespace {
// Half the machine's threads, 2 to 16: the frame's own workers keep theirs.
u32 encoder_workers() { return std::clamp(std::thread::hardware_concurrency() / 2, 2u, 16u); }
} // namespace

TextureLibrary::TextureLibrary(render::Renderer* renderer, std::filesystem::path cache, u32 workers)
    : m_renderer(renderer), m_cache(std::move(cache)), m_workers(std::max(workers, 1u)),
      m_encoders(std::make_unique<JobSystem>(encoder_workers(), JobSystem::Pace::deferred)),
      m_jobs(std::make_unique<JobSystem>(m_workers)) {
    // Files of another .gtex version are never read again (their names hash the version): they go,
    // on a worker, so an engine update does not leave the old cache behind.
    if (!m_cache.empty()) {
        m_jobs->submit(m_group, [this] {
            std::error_code ec;
            std::filesystem::directory_iterator it(m_cache, ec), end;
            for (; !ec && it != end && !m_stopping.load(std::memory_order_relaxed); it.increment(ec)) {
                if (it->path().extension() != ".gtex") continue;
                std::array<char, 8> head{};
                {
                    std::ifstream in(it->path(), std::ios::binary);
                    in.read(head.data(), static_cast<std::streamsize>(head.size()));
                    if (!in) continue;
                }
                u32 version = 0;
                for (u32 i = 0; i < 4; ++i) version |= static_cast<u32>(static_cast<u8>(head[4 + i])) << (i * 8);
                if (std::memcmp(head.data(), "GTEX", 4) == 0 && version != texture::k_file_version) {
                    std::error_code ignored;
                    std::filesystem::remove(it->path(), ignored);
                }
            }
        });
    }
}

TextureLibrary::~TextureLibrary() {
    m_stopping.store(true, std::memory_order_relaxed); // jobs not yet begun return at once
    m_jobs->wait(m_group);
    if (m_renderer != nullptr) {
        for (const Entry& e : m_entries) m_renderer->remove_texture(e.id);
        m_renderer->remove_texture(m_clear);
    }
}

bool TextureLibrary::built_in_image(std::string_view path, texture::Image& out) {
    if (path == k_block_grid_image) {
        block_grid_image(out);
        return true;
    }
    if (path != k_end_grain) return broken_image(path, out);
    end_grain(out);
    return true;
}

bool TextureLibrary::built_in_image_there(std::string_view path) { return path == k_end_grain || path == k_block_grid_image || broken_image_there(path); }

namespace {
// Every image a skin's shine names.
template <class Each>
void for_shine_images(const world::SkinShine& shine, const Each& each) {
    if (!shine.mask.empty()) each(shine.mask);
    if (!shine.cavity_map.empty()) each(shine.cavity_map);
    for (const world::SkinShineArea& a : shine.areas) {
        if (!a.mask.empty()) each(a.mask);
    }
}
} // namespace

std::filesystem::path TextureLibrary::cache_file(const Key& key) const {
    return cache_file(key, max_size);
}

std::filesystem::path TextureLibrary::cache_file(const Key& key, u32 max_side) const {
    if (m_cache.empty()) return {};
    bool ok = true;
    // The key (with the cooker's file version) names the texture; the
    // files as they are now, its version.
    const u64 named = hash_u64(static_cast<u64>(KeyHash{}(key)), texture::k_file_version);
    u64 state = hash_u64(k_fnv_basis, max_side); // a cook capped smaller is another version
    state = hash_file_state(state, key.path, ok);
    if (key.slot == Slot::roughness_metal && !key.normal.empty()) {
        bool normal_ok = true;
        state = hash_file_state(state, key.normal, normal_ok);
        state = hash_u64(state, normal_ok ? 1u : 2u); // a missing normal map cooks without one
    }
    if (!key.second.empty()) {
        bool metallic_ok = true;
        state = hash_file_state(state, key.second, metallic_ok);
        state = hash_u64(state, metallic_ok ? 3u : 4u); // (a missing one cooks as no metal, and says so)
        // (Colour drawn up to a finer opacity map's size since: cooked again.)
        if (key.slot == Slot::base_color) state = hash_u64(state, 6u);
    }
    // (A skin's masks: cooked at the larger image's size, the pore mask as its fourth root.)
    if (key.slot == Slot::roughness_metal && key.grey == 4) state = hash_u64(state, 12u);
    if (!key.occlusion.empty()) {
        bool occlusion_ok = true;
        state = hash_file_state(state, key.occlusion, occlusion_ok);
        state = hash_u64(state, occlusion_ok ? 7u : 8u); // (a missing one cooks as open ground, and says so)
    }
    for_shine_images(key.shine, [&](const std::string& path) {
        bool shine_ok = true;
        state = hash_file_state(state, path, shine_ok);
        state = hash_u64(state, shine_ok ? 9u : 10u); // (a missing one changes nothing, and says so)
    });
    if (!key.shade.empty()) {
        for (const std::string* path : {&key.shade.gradient, &key.shade.kinds, &key.shade.hollows, &key.shade.overlay}) {
            if (path->empty()) continue;
            bool shade_ok = true;
            state = hash_file_state(state, *path, shade_ok);
            state = hash_u64(state, shade_ok ? 11u : 12u); // (a missing one leaves its part out, and says so)
        }
    }
    if (!ok) return {};
    return m_cache / (hex(named) + "-" + hex(state) + ".gtex");
}

TextureLibrary::Ref TextureLibrary::request(const Key& given) {
    if (given.path.empty()) return k_no_ref;
    auto it = m_lookup.find(given);
    if (it == m_lookup.end()) {
        // Another spelling of a known path, or new: kept by its normal spelling.
        Key key = given;
        if (!given.path.starts_with(k_built_in_prefix)) key.path = MeshLibrary::normalize(given.path);
        if (!key.normal.empty()) key.normal = MeshLibrary::normalize(given.normal);
        if (!key.second.empty()) key.second = MeshLibrary::normalize(given.second);
        if (!key.occlusion.empty()) key.occlusion = MeshLibrary::normalize(given.occlusion);
        if (!key.shine.mask.empty()) key.shine.mask = MeshLibrary::normalize(given.shine.mask);
        if (!key.shine.cavity_map.empty()) key.shine.cavity_map = MeshLibrary::normalize(given.shine.cavity_map);
        for (world::SkinShineArea& a : key.shine.areas) a.mask = MeshLibrary::normalize(a.mask);
        for (std::string* path : {&key.shade.gradient, &key.shade.kinds, &key.shade.hollows, &key.shade.overlay}) {
            if (!path->empty()) *path = MeshLibrary::normalize(*path);
        }
        auto known = m_lookup.find(key);
        if (known == m_lookup.end()) {
            known = m_lookup.emplace(key, static_cast<Ref>(m_entries.size())).first;
            Entry e;
            e.key = key;
            m_entries.push_back(std::move(e));
            queue(known->second);
        }
        it = m_lookup.emplace(given, known->second).first;
    }
    Entry& e = m_entries[it->second];
    if (!e.used) {
        e.used = true;
    }
    if (e.status == Status::unloaded) {
        e.status = Status::cooking;
        queue(it->second);
    }
    return it->second;
}

TextureLibrary::Ref TextureLibrary::request(const world::SkinLook& skin) {
    Key key;
    key.path = skin.detail_normal;
    key.slot = Slot::normal;
    key.green_down = skin.detail_green_down;
    return request(key);
}

TextureLibrary::Ref TextureLibrary::request_displacement(const world::SkinLook& skin) {
    Key key;
    key.path = skin.displacement;
    // (One linear channel, red, read from an 8-bit image and cooked as a mask (BC4: 8 bits a
    // block's ends, steps between): at most 256 heights across displacement_depth. At a
    // giant's scale a few millimetres are drawn centimetres deep, so a smooth slope in the
    // map can show as terraces of depth / 255 up close; a 16-bit format would hold it.)
    key.slot = Slot::occlusion;
    return request(key);
}

TextureLibrary::Ref TextureLibrary::request_masks(const world::SkinLook& skin) {
    if (skin.detail_mask.empty() && skin.spread_mask.empty()) return k_no_ref;
    Key key;
    key.slot = Slot::roughness_metal; // (two linear channels: the first image's red in the texture's red, the second's in its green)
    if (skin.detail_mask.empty()) {
        key.path = skin.spread_mask;
        key.grey = 2; // (alone, in the second channel: the first white)
    } else {
        key.path = skin.detail_mask;
        key.second = skin.spread_mask;
        key.grey = 4;
    }
    return request(key);
}

TextureLibrary::Ref TextureLibrary::request_transmission(const world::SkinLook& skin) {
    Key key;
    key.path = skin.transmission_map;
    key.slot = Slot::occlusion; // (one linear channel, red: grey maps, as Character Creator's are)
    return request(key);
}

std::array<TextureLibrary::Ref, 4> TextureLibrary::request(const world::HairCardLook& hair, const world::MaterialMaps& maps) {
    // (A direction, not a colour: never sRGB, and never made unit, so its coarser levels
    // shorten where strands cross; averaged only where there are strands, as what lies between
    // them in such a map is no direction.)
    Key flow(hair.flow_map, Slot::flow, hair.flow_green_down);
    if (!hair.flow_map.empty()) {
        // (An opacity image that is the colour map itself: its own alpha, as the colour's cook takes it.)
        const bool opacity = !maps.opacity.empty() && maps.opacity != maps.base_color;
        flow.second = opacity ? maps.opacity : maps.base_color;
        flow.grey = flow.second.empty() ? u8{0} : opacity ? u8{1} : u8{2};
    }
    const Key root(hair.root_map, Slot::occlusion);
    const Key id(hair.id_map, Slot::occlusion);
    const Key shine(hair.shine_mask, Slot::occlusion);
    return {request(flow), request(root), request(id), request(shine)};
}

TextureLibrary::Key TextureLibrary::colour_key(const std::string& path, const world::ColourShade& shade) {
    Key color;
    color.path = path;
    color.slot = Slot::base_color;
    if (!path.empty()) color.shade = shade.drawn(); // (what says nothing left out: one texture for shades drawn alike)
    return color;
}

TextureLibrary::Key TextureLibrary::colour_key(const world::MaterialMaps& maps) {
    Key color = colour_key(maps.base_color, maps.shade);
    if (!maps.base_color.empty() && maps.opacity != maps.base_color) color.second = maps.opacity; // (the same file: its own alpha)
    return color;
}

TextureLibrary::Key TextureLibrary::normal_key(const world::MaterialMaps& maps) {
    Key normal;
    normal.path = maps.normal;
    normal.slot = Slot::normal;
    normal.green_down = maps.normal_green_down && !maps.normal.empty();
    if (!maps.normal.empty() && !maps.normal_second.empty() && maps.normal_second_strength > 0.0f) {
        normal.second = maps.normal_second;
        normal.strength = maps.normal_second_strength;
    }
    return normal;
}

TextureLibrary::MaterialRefs TextureLibrary::request(const world::MaterialMaps& maps, const world::SkinLook* skin, bool through) {
    const bool green_down = maps.normal_green_down && !maps.normal.empty();
    const auto key = [](const std::string& path, Slot slot, bool down) {
        Key k;
        k.path = path;
        k.slot = slot;
        k.green_down = down;
        return k;
    };
    Key surface = key(maps.roughness_metal, Slot::roughness_metal, green_down);
    surface.normal = maps.normal;
    if (maps.roughness_metal.empty() && !maps.roughness.empty()) {
        surface.path = maps.roughness;
        surface.grey = 1;
        surface.second = maps.metallic;
    } else if (maps.roughness_metal.empty() && !maps.metallic.empty()) {
        surface.path = maps.metallic;
        surface.grey = 2;
    }
    if (skin != nullptr && !surface.path.empty()) surface.shine = skin->shine;
    return {request(colour_key(maps)),
            request(normal_key(maps)),
            request(surface),
            request(key(maps.occlusion, Slot::occlusion, false)),
            request(key(maps.emissive, Slot::base_color, false)),
            through ? request(key(maps.through, Slot::base_color, false)) : k_no_ref};
}

std::array<TextureLibrary::Ref, 4> TextureLibrary::request_ground(const world::MaterialMaps& maps, bool& occlusion_packed) {
    const bool green_down = maps.normal_green_down && !maps.normal.empty();
    Key surface(maps.roughness_metal, Slot::roughness_metal, green_down, maps.normal);
    if (maps.roughness_metal.empty() && !maps.roughness.empty()) {
        surface.path = maps.roughness;
        surface.grey = 1;
    }
    if (!maps.occlusion.empty()) {
        if (surface.path.empty()) {
            surface.path = maps.occlusion; // (alone: full roughness beside it)
            surface.grey = 3;
        } else {
            surface.occlusion = maps.occlusion;
        }
    }
    occlusion_packed = !maps.occlusion.empty();
    return {request(Key(maps.base_color, Slot::base_color)), request(Key(maps.normal, Slot::normal, green_down)),
            request(surface), k_no_ref};
}

TextureLibrary::Ref TextureLibrary::request_height(const std::string& path) {
    return path.empty() ? k_no_ref : request(Key(path, Slot::occlusion));
}

render::TextureId TextureLibrary::id(Ref ref) const {
    return ref < m_entries.size() ? m_entries[ref].id : render::k_no_texture;
}

const TextureLibrary::Entry* TextureLibrary::entry(Ref ref) const {
    return ref < m_entries.size() ? &m_entries[ref] : nullptr;
}

render::TextureId TextureLibrary::clear_until_ready(Ref ref) {
    if (m_renderer == nullptr || ref >= m_entries.size()) return render::k_no_texture;
    const Entry& e = m_entries[ref];
    if (e.id != render::k_no_texture || (e.status != Status::cooking && e.status != Status::unloaded)) return render::k_no_texture;
    if (m_clear == render::k_no_texture) {
        rhi::TextureDesc desc;
        desc.width = desc.height = 1;
        desc.format = rhi::Format::rgba8_srgb;
        desc.usage = rhi::TextureUsage::sampled;
        const std::array<u8, 4> texel{255, 255, 255, 0};
        m_clear = m_renderer->add_texture(desc, texel);
    }
    return m_clear;
}

void TextureLibrary::keep(Ref ref) {
    if (ref < m_entries.size()) m_entries[ref].kept = true;
}

usize TextureLibrary::pending() const {
    return m_waiting_to_cook.size() + m_running + m_to_upload.size() + m_reading;
}

void TextureLibrary::set_used(std::span<const Ref> refs) {
    std::vector<bool> used(m_entries.size(), false);
    for (const Ref ref : refs) {
        if (ref < used.size()) used[ref] = true;
    }
    for (Ref ref = 0; ref < m_entries.size(); ++ref) {
        Entry& e = m_entries[ref];
        if (e.used && !used[ref]) e.unused_since = m_updates;
        e.used = used[ref];
        if (e.used && e.status == Status::unloaded) {
            e.status = Status::cooking;
            queue(ref);
        }
    }
}

void TextureLibrary::queue(Ref ref) {
    Entry& e = m_entries[ref];
    ++e.generation; // the answer to this request (an older one still cooking is dropped)
    if (!e.queued) {
        e.queued = true;
        m_waiting_to_cook.push_back(ref);
    }
    start_waiting();
}

void TextureLibrary::start_waiting() {
    // At most one cook a worker at once: each holds its image, mips and
    // blocks only while it runs, and finished ones show while others wait.
    // A key already cooking waits for that cook (two would race over its
    // cache file).
    // Colour maps first (pass 0), then the rest: a character's look reads from its colours, and
    // with a hundred maps waiting her body stayed grey for seconds behind its other maps (the
    // owner's PC, 2026-12-19).
    for (int pass = 0; pass < 2; ++pass)
    for (usize i = 0; i < m_waiting_to_cook.size() && m_running < m_workers;) {
        const Ref ref = m_waiting_to_cook[i];
        Entry& e = m_entries[ref];
        if (e.cooking > 0 || (pass == 0 && e.key.slot != Slot::base_color)) {
            ++i;
            continue;
        }
        m_waiting_to_cook.erase(m_waiting_to_cook.begin() + static_cast<std::ptrdiff_t>(i));
        e.queued = false;
        ++e.cooking;
        ++m_running;
        m_jobs->submit(m_group, [this, key = e.key, ref, generation = e.generation, side = max_size,
                                       // (A small first version only where one can be drawn: a renderer, nothing up yet.)
                                       preview = m_renderer != nullptr && e.status != Status::ready ? tail_size : 0u,
                                       tail = std::max(tail_size, 1u)] {
            cook(key, ref, generation, side, preview, tail);
        });
    }
}

// On a worker: the texture from the cache, else decoded and cooked (and
// cached). Always answers with a Done (unless closing): a failure, or even
// an exception, is a failed one.
void TextureLibrary::cook(Key key, Ref ref, u32 generation, u32 max_side, u32 preview_side, u32 tail_side) {
    if (m_stopping.load(std::memory_order_relaxed)) return; // closing: nobody will take it
    std::unique_ptr<Done> done;
    try {
        done = std::make_unique<Done>();
        done->ref = ref;
        done->generation = generation;
        cook_into(key, max_side, preview_side, tail_side, *done);
    } catch (const std::exception& e) {
        if (done == nullptr) done = std::make_unique<Done>(); // (if this throws too, JobSystem reports it)
        done->ok = false;
        done->error = key.path + ": " + e.what();
    } catch (...) {
        if (done == nullptr) done = std::make_unique<Done>();
        done->ok = false;
        done->error = key.path + ": cooking failed";
    }
    done->ref = ref;
    done->generation = generation;
    const std::lock_guard lock(m_mutex);
    m_done.push_back(std::move(done));
}

void TextureLibrary::cook_into(const Key& key, u32 max_side, u32 preview_side, u32 tail_side, Done& result) {
    const auto begin = std::chrono::steady_clock::now();
    Done* done = &result;
    {
        const texture::Kind kind = kind_of(key.slot);
        const std::filesystem::path cached = cache_file(key, max_side); // (max_size may change meanwhile)
        if (!cached.empty()) {
            std::vector<u8> bytes;
            std::string ignored;
            std::error_code ec;
            // (One cooked before maps were sized to stream, e.g. a 4092 one that went up whole, is
            // cooked again: its sides are not what a cook gives them now.)
            if (std::filesystem::is_regular_file(cached, ec) && read_bytes(cached, bytes, ignored) &&
                texture::read_file(bytes, done->cooked, ignored) && done->cooked.kind == kind &&
                texture::streamable_sides(done->cooked.desc.width, done->cooked.desc.height, tail_side,
                                          std::max(4u, std::min(max_side, 16384u) & ~3u)) ==
                    std::pair{done->cooked.desc.width, done->cooked.desc.height}) {
                done->ok = true;
                done->from_cache = true;
                done->file = cached;
            }
        }
        if (!done->ok) {
            texture::Image image;
            texture::Image normal;
            texture::CookOptions options;
            options.kind = kind;
            options.flip_green = key.green_down;
            options.mask_channel = 0; // glTF occlusion is R
            options.max_size = max_side;
            options.tail_side = tail_side; // (sized so that it streams down to its tail)
            // Encoded on the encoders' workers and this one (the library's own
            // would start other cooks inside this one).
            options.jobs = m_encoders.get();
            if (!load_image(key.path, image, done->error)) {
                done->error = key.path + ": " + done->error;
            } else {
                if (key.slot == Slot::base_color && !key.second.empty()) {
                    texture::Image opacity;
                    std::string why;
                    if (load_image(key.second, opacity, why)) {
                        take_opacity(image, opacity, max_side);
                    } else {
                        done->warning = "opacity map " + key.second + " left out: " + why;
                    }
                }
                if (key.slot == Slot::base_color && !key.shade.empty()) {
                    const auto load = [&](const std::string& path, texture::Image& to) -> const texture::Image* {
                        if (path.empty()) return nullptr;
                        std::string why;
                        if (load_image(path, to, why)) return &to;
                        done->warning += (done->warning.empty() ? "" : "; ") + ("shading picture " + path + " could not be read, so its part of the shading is missing: " + why);
                        return nullptr;
                    };
                    texture::Image gradient, kinds, hollows;
                    // (A front and back alike: the gradient says nothing, and is not read.)
                    const texture::Image* const g = key.shade.front != key.shade.back ? load(key.shade.gradient, gradient) : nullptr;
                    const texture::Image* const k = load(key.shade.kinds, kinds);
                    const texture::Image* const h = load(key.shade.hollows, hollows);
                    texture::Image overlay;
                    pack_shade(image, key.shade, g, k, h, key.shade.overlay_strength > 0.0f ? load(key.shade.overlay, overlay) : nullptr);
                }
                if (key.slot == Slot::normal && !key.second.empty() && key.strength > 0.0f) {
                    texture::Image second;
                    std::string why;
                    if (load_image(key.second, second, why)) {
                        add_normals(image, second, key.strength);
                    } else {
                        done->warning = "second bump picture " + key.second + " could not be read, so it is left out: " + why;
                    }
                }
                if (key.slot == Slot::flow && !key.second.empty()) {
                    texture::Image cover;
                    std::string why;
                    if (load_image(key.second, cover, why)) {
                        take_coverage(image, cover, key.grey == 2);
                    } else {
                        done->warning = "strands' coverage " + key.second + " left out (the flow averaged everywhere): " + why;
                    }
                }
                if (key.slot == Slot::roughness_metal && key.grey == 3) {
                    pack_occlusion(image, nullptr);
                } else if (key.slot == Slot::roughness_metal && key.grey != 0) {
                    texture::Image metal;
                    bool has_metal = false;
                    if (!key.second.empty()) {
                        std::string why;
                        has_metal = load_image(key.second, metal, why);
                        if (!has_metal) {
                            done->warning = key.grey == 4 ? "skin's light-spread mask " + key.second + " could not be read, so it is left out: " + why
                                                          : "metalness map " + key.second + " left out (no metal drawn): " + why;
                        }
                    }
                    if (key.grey == 4) {
                        pack_masks(image, has_metal ? &metal : nullptr);
                    } else {
                        pack_grey(image, key.grey == 2, key.second.empty() ? nullptr : (has_metal ? &metal : nullptr), !key.second.empty());
                    }
                }
                if (key.slot == Slot::roughness_metal && !key.occlusion.empty()) {
                    texture::Image occlusion;
                    std::string why;
                    const bool has = load_image(key.occlusion, occlusion, why);
                    if (!has) {
                        done->warning += (done->warning.empty() ? "" : "; ") + ("occlusion map " + key.occlusion + " left out: " + why);
                    }
                    pack_occlusion(image, has ? &occlusion : nullptr, true);
                }
                if (key.slot == Slot::roughness_metal && !key.shine.empty()) {
                    const auto load = [&](const std::string& path, texture::Image& to) -> const texture::Image* {
                        if (path.empty()) return nullptr;
                        std::string why;
                        if (load_image(path, to, why)) return &to;
                        done->warning += (done->warning.empty() ? "" : "; ") + ("skin's shine map " + path + " left out: " + why);
                        return nullptr;
                    };
                    texture::Image mask, cavity;
                    std::array<texture::Image, world::k_max_skin_shine_areas> area;
                    std::array<const texture::Image*, world::k_max_skin_shine_areas> areas{};
                    const usize count = std::min(key.shine.areas.size(), areas.size());
                    for (usize a = 0; a < count; ++a) areas[a] = load(key.shine.areas[a].mask, area[a]);
                    pack_shine(image, key.shine, load(key.shine.mask, mask), load(key.shine.cavity_map, cavity), std::span(areas.data(), count));
                }
                if (key.slot == Slot::roughness_metal && !key.normal.empty()) {
                    std::string why;
                    if (load_image(key.normal, normal, why)) {
                        level_under_water(normal, key.shine);
                        options.normal = &normal;
                    } else {
                        done->warning += (done->warning.empty() ? "" : "; ") + ("normal map " + key.normal + " left out: " + why);
                    }
                }
                // A cook from the image (not the cache) takes a while for a big map: a small
                // version first, shown until the whole one is up.
                // (Not when the whole one is itself small: capped by max_side too.)
                const u32 preview_cap = std::max(preview_side, 4u); // (0: none wanted)
                const u32 whole_side = std::min(std::max(image.width, image.height), std::max(max_side, 4u));
                if (preview_side != 0 && whole_side > preview_cap * 2u && !m_stopping.load(std::memory_order_relaxed)) {
                    auto preview = std::make_unique<Done>();
                    preview->ref = done->ref;
                    preview->generation = done->generation;
                    preview->preview = true;
                    texture::CookOptions small = options;
                    small.max_size = preview_cap;
                    small.normal = nullptr; // (its roughness widened by the whole cook alone)
                    std::string why;
                    if (texture::cook(image, small, preview->cooked, why)) {
                        preview->ok = true;
                        if (key.slot == Slot::base_color) preview->summary = texture::summarize_color(preview->cooked);
                        if (key.slot == Slot::normal) preview->summary = texture::summarize_normal(preview->cooked);
                        // (Close to the whole one's: a road is dulled from the first version on.)
                        if (key.slot == Slot::roughness_metal) preview->roughness_mean = texture::mean_roughness(preview->cooked);
                        const std::lock_guard lock(m_mutex);
                        m_done.push_back(std::move(preview));
                    }
                }
                done->ok = texture::cook(image, options, done->cooked, done->error);
                if (!done->ok) done->error = key.path + ": " + done->error;
            }
            // Cached only when whole (one cooked without its normal map
            // cooks again next time, and says why again).
            if (done->ok && done->warning.empty() && !cached.empty() && !m_stopping.load(std::memory_order_relaxed)) {
                const std::vector<u8> file = texture::write_file(done->cooked);
                std::error_code ec;
                std::filesystem::create_directories(m_cache, ec);
                // Written beside under a name no other thread or editor
                // uses, then renamed: a reader never sees half a file.
                const u64 unique = hash_u64(hash_u64(k_fnv_basis, std::hash<std::thread::id>{}(std::this_thread::get_id())),
                                            static_cast<u64>(begin.time_since_epoch().count()));
                std::filesystem::path temp = cached;
                temp += "." + hex(unique) + ".tmp";
                bool written = false;
                {
                    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
                    written = !file.empty() && static_cast<bool>(out);
                }
                if (written) std::filesystem::rename(temp, cached, ec);
                if (!written || ec) {
                    std::filesystem::remove(temp, ec);
                } else {
                    done->file = cached;
                    // The key's older versions (the file since edited) go.
                    const std::string prefix = cached.filename().string().substr(0, 17); // "<key hash>-"
                    std::filesystem::directory_iterator it(m_cache, ec), end;
                    for (; !ec && it != end; it.increment(ec)) {
                        const std::string name = it->path().filename().string();
                        if (name.size() == cached.filename().string().size() && name.starts_with(prefix) &&
                            name.ends_with(".gtex") && it->path() != cached) {
                            std::error_code ignored_ec;
                            std::filesystem::remove(it->path(), ignored_ec);
                        }
                    }
                }
            }
        }
    }
    if (done->ok && key.slot == Slot::base_color) done->summary = texture::summarize_color(done->cooked);
    if (done->ok && key.slot == Slot::normal) done->summary = texture::summarize_normal(done->cooked);
    if (done->ok && key.slot == Slot::roughness_metal) done->roughness_mean = texture::mean_roughness(done->cooked);
    done->seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - begin).count();
}

void TextureLibrary::take_done() {
    std::vector<std::unique_ptr<Done>> done;
    {
        const std::lock_guard lock(m_mutex);
        done.swap(m_done);
    }
    for (auto& d : done) {
        Entry& e = m_entries[d->ref];
        if (d->preview) {
            // (Shown only while nothing is: never over a drawn version, and the cook goes on.)
            if (d->generation == e.generation && e.status != Status::ready) {
                ++e.uploading;
                m_to_upload.push_back(std::move(d));
            }
            continue;
        }
        --m_running;
        --e.cooking;
        // Asked for again since (reload): the newer answer counts.
        if (d->generation == e.generation) {
            ++e.uploading;
            m_to_upload.push_back(std::move(d));
        }
    }
    start_waiting();
}

u32 TextureLibrary::upload_first(const Done& done, bool whole) const {
    u32 first = whole ? 0 : tail_of(done.cooked.desc);
    const Entry& e = m_entries[done.ref];
    if (m_renderer != nullptr && e.id != render::k_no_texture && !e.previewed && !done.preview) {
        // A new version of a drawn texture: as sharp as the one it replaces
        // (a reload does not blur the screen).
        if (const auto r = m_renderer->texture_residency(e.id)) first = std::min(first, r->first_mip);
    }
    return first;
}

u32 TextureLibrary::tail_of(const rhi::TextureDesc& desc) const {
    u32 tail = 0;
    const u32 coarsest = render::coarsest_first_mip(desc);
    while (tail < coarsest && std::max(desc.width, desc.height) >> tail > std::max(tail_size, 1u)) ++tail;
    return tail;
}

void TextureLibrary::upload(Done& done, bool whole) {
    Entry& e = m_entries[done.ref];
    if (done.generation != e.generation) return; // asked for again while it waited to upload
    const std::string name = e.key.path + " (" + to_string(e.key.slot) + ")";
    const rhi::TextureDesc& desc = done.cooked.desc;
    const u32 tail = tail_of(desc);
    const u32 first = upload_first(done, whole);
    render::TextureId id = render::k_no_texture;
    if (done.ok && m_renderer != nullptr) {
        const std::span<const u8> all(done.cooked.contents);
        const u64 skip = rhi::level_offset(desc, first);
        id = skip <= all.size() ? m_renderer->add_texture(desc, all.subspan(static_cast<usize>(skip)), first)
                                : render::k_no_texture;
        if (id == render::k_no_texture) {
            done.ok = false;
            done.error = e.key.path + ": the renderer refused the texture";
        }
    }
    if (!done.ok && done.preview) return; // (a refused first version: the whole one still comes)
    if (!done.ok) {
        log_warning("editor", "texture " + name + " failed: " + done.error);
        e.error = done.error;
        e.seconds = done.seconds;
        // (A small first version alone is no good version: it stays drawn, but the texture failed.)
        if (e.status != Status::ready || e.previewed) e.status = Status::failed; // else it keeps its last good version
        ++m_version;
        return;
    }
    if (m_renderer != nullptr) m_renderer->remove_texture(e.id); // frames in flight finish with it
    e.id = id;
    e.status = Status::ready;
    e.previewed = done.preview;
    e.error.clear();
    e.warning = std::move(done.warning);
    e.width = desc.width;
    e.height = desc.height;
    e.mips = desc.mips;
    e.full_bytes = done.cooked.contents.size();
    e.bytes = m_renderer != nullptr ? done.cooked.contents.size() - rhi::level_offset(desc, first) : e.full_bytes;
    e.first_mip = m_renderer != nullptr ? first : 0;
    e.tail_mip = tail;
    e.wanted_mip = render::TextureResidency::k_not_seen;
    e.reading = false; // (a read for the texture it replaces is dropped)
    e.coarser_since = 0;
    e.desc = desc;
    e.desc.name = "material texture";
    for (u32 mip = 0; mip < e.bytes_from.size(); ++mip) {
        e.bytes_from[mip] = mip < desc.mips ? rhi::texture_bytes(render::texture_from_mip(desc, mip)) : 0;
    }
    e.file = done.file;
    // Without a file its levels stay in memory (only while they may stream).
    e.contents.reset();
    if (e.file.empty() && m_renderer != nullptr && tail > 0) {
        e.contents = std::make_shared<const std::vector<u8>>(std::move(done.cooked.contents));
    }
    e.from_cache = done.from_cache;
    e.summary = done.summary;
    e.roughness_mean = done.roughness_mean;
    e.seconds = done.seconds;
    if (!e.used) e.unused_since = m_updates; // its wait to unload starts now
    ++m_version;
    char seconds[32];
    std::snprintf(seconds, sizeof(seconds), "%.2f", static_cast<double>(done.seconds));
    log_info("editor", std::string(done.from_cache ? "loaded cooked texture " : "cooked texture ") + name + ": " +
                           std::to_string(e.width) + "x" + std::to_string(e.height) + ", " +
                           std::to_string(e.mips) + " mips (" + seconds + " s)");
    if (!e.warning.empty()) log_warning("editor", "texture " + name + ": " + e.warning);
}

void TextureLibrary::take_levels() {
    std::vector<std::unique_ptr<LevelsDone>> done;
    {
        const std::lock_guard lock(m_mutex);
        done.swap(m_levels_done);
    }
    for (auto& d : done) {
        --m_reading;
        Entry& e = m_entries[d->ref];
        if (d->id == e.id) e.reading = false; // (also when asked for again: a failed cook keeps this id)
        if (d->generation != e.generation || d->id != e.id || e.id == render::k_no_texture) {
            continue; // cooked again, replaced or unloaded meanwhile
        }
        if (!d->ok) {
            // Its .gtex changed or went (another editor, a cleared cache):
            // cooked again; it draws what it has meanwhile.
            log_warning("editor", "texture " + e.key.path + " (" + to_string(e.key.slot) +
                                      "): finer levels could not be read (" + d->error + "); cooking it again");
            e.file.clear(); // no more reads until cooked again
            queue(d->ref);
            continue;
        }
        const std::optional<render::TextureResidency> r = m_renderer->texture_residency(e.id);
        if (!r || r->first_mip != d->from_mip || r->target_mip != r->first_mip) {
            continue; // its levels changed meanwhile: asked again by stream()
        }
        m_renderer->stream_texture(e.id, d->to_mip, std::move(d->bytes));
    }
}

void TextureLibrary::stream() {
    if (m_renderer == nullptr) return;
    struct Finer {
        Ref ref;
        u32 from;
        u32 to;
        u32 gap;
    };
    struct Coarser {
        Ref ref;
        u32 to;
        u64 freed;
    };
    std::vector<Finer> finer;
    std::vector<Coarser> coarser;
    std::vector<Coarser> wanted; // finer than their tails and wanted so: trimmed only past the budget
    const auto bytes_from = [](const Entry& e, u32 mip) { return e.bytes_from[std::min<usize>(mip, e.bytes_from.size() - 1)]; };
    // Each drawn texture, and the detail it is to have.
    struct Held {
        Ref ref;
        render::TextureResidency r;
        u32 goal; // never coarser than its tail; not drawn lately: its tail
    };
    std::vector<Held> held;
    u64 resident = 0;
    u64 at_goals = 0;
    for (Ref ref = 0; ref < m_entries.size(); ++ref) {
        Entry& e = m_entries[ref];
        if (e.status != Status::ready || e.id == render::k_no_texture) continue;
        const std::optional<render::TextureResidency> r = m_renderer->texture_residency(e.id);
        if (!r) continue;
        e.first_mip = r->first_mip;
        e.bytes = r->bytes; // (ids are unchanged: no new version)
        // Counted at the most it is heading for: levels on their way
        // (read, or handed to the renderer) count already.
        // A trim counts at its target: it lands in a few frames (behind
        // uploads under way), and counting it whole would trim more.
        u32 heading = r->target_mip;
        if (e.reading) heading = std::min(heading, e.read_to);
        resident += heading == r->first_mip ? r->bytes : bytes_from(e, heading);
        e.wanted_mip = wanted_override ? wanted_override(ref) : r->wanted_mip;
        held.push_back({ref, *r, std::min(e.wanted_mip, e.tail_mip)});
        at_goals += bytes_from(e, held.back().goal);
    }
    // More wanted than the budget holds: every texture's detail capped at one
    // size, the largest at which all fit, then the rest of the budget spent
    // on the next size up, those wanted sharpest first. Before, the reads
    // that came first took the budget to their finest level: with 3 GB of
    // maps wanted and 1 GB to hold them, 67 were sharp and 1,064 stayed at
    // their tails (texture stress, 2027-01-01).
    const bool squeezed = at_goals > gpu_budget_bytes;
    if (squeezed) {
        const auto level_within = [](const rhi::TextureDesc& desc, u32 side) {
            u32 level = 0;
            while (level + 1 < desc.mips && std::max(desc.width, desc.height) >> level > side) ++level;
            return level;
        };
        const auto goal_at = [&](const Held& h, u32 side) {
            const Entry& e = m_entries[h.ref];
            return std::max(h.goal, std::min(level_within(e.desc, side), e.tail_mip));
        };
        const auto total_at = [&](u32 side) {
            u64 total = 0;
            for (const Held& h : held) total += bytes_from(m_entries[h.ref], goal_at(h, side));
            return total;
        };
        // (The largest power of two side that fits; side 1 is every texture at its tail, or
        // coarser wanted: if even that does not fit the biggest lose their finest level below.)
        u32 low = 0;
        u32 high = 15; // 1 << 15 holds every texture's want: it did not fit
        while (high - low > 1) {
            const u32 mid = (low + high) / 2;
            (total_at(1u << mid) <= gpu_budget_bytes ? low : high) = mid;
        }
        const u32 side = 1u << low;
        u64 total = total_at(side);
        // (Wanted sharpest first, then by ref, as held is: one pass a wanted level, no sort.)
        std::vector<u32> goals(held.size());
        for (usize i = 0; i < held.size(); ++i) goals[i] = goal_at(held[i], side);
        for (u32 level = 0; level < 16; ++level) {
            for (usize i = 0; i < held.size(); ++i) {
                if (std::min(held[i].goal, 15u) != level) continue;
                const u32 up = goal_at(held[i], side * 2);
                if (up >= goals[i]) continue;
                const Entry& e = m_entries[held[i].ref];
                const u64 more = bytes_from(e, up) - bytes_from(e, goals[i]);
                if (total + more > gpu_budget_bytes) continue;
                total += more;
                goals[i] = up;
            }
        }
        for (usize i = 0; i < held.size(); ++i) held[i].goal = goals[i];
    }
    for (const Held& h : held) {
        Entry& e = m_entries[h.ref];
        const render::TextureResidency& r = h.r;
        // (Not while a newer version is on its way: it may replace the file.)
        const bool readable =
            (!e.file.empty() || e.contents != nullptr) && !e.queued && e.cooking == 0 && e.uploading == 0;
        const u32 desired = h.goal;
        const bool busy = e.reading || r.target_mip != r.first_mip;
        if (desired < e.first_mip) {
            e.coarser_since = 0;
            if (!busy && readable) finer.push_back({h.ref, e.first_mip, desired, e.first_mip - desired});
        } else if (desired > e.first_mip) {
            if (e.coarser_since == 0) e.coarser_since = m_updates;
            if (!busy) {
                const u64 kept = bytes_from(e, desired);
                coarser.push_back({h.ref, desired, r.bytes > kept ? r.bytes - kept : 0});
            }
        } else {
            e.coarser_since = 0;
        }
        if (!busy && desired <= e.first_mip && e.first_mip < e.tail_mip) {
            const u64 kept = bytes_from(e, e.first_mip + 1);
            wanted.push_back({h.ref, e.first_mip + 1, r.bytes > kept ? r.bytes - kept : 0});
        }
    }
    // What those under their share wait for: squeezed, what is over its own goes for it at once
    // (only as far as that room needs: a want that crosses the budget and back does not
    // trim everyone and read them again).
    u64 waiting = 0;
    if (squeezed) {
        for (const Finer& f : finer) {
            const Entry& e = m_entries[f.ref];
            waiting += bytes_from(e, f.to) - bytes_from(e, f.from);
        }
    }
    m_over_budget = resident > gpu_budget_bytes; // (before what is drawn is trimmed: what is only kept goes first)
    // Detail no longer wanted goes after a while, or at once (most bytes
    // first) while over the budget.
    std::sort(coarser.begin(), coarser.end(), [](const Coarser& a, const Coarser& b) { return a.freed > b.freed; });
    for (const Coarser& c : coarser) {
        Entry& e = m_entries[c.ref];
        if (resident + waiting > gpu_budget_bytes || m_updates - e.coarser_since >= trim_after_updates) {
            if (m_renderer->trim_texture(e.id, c.to)) {
                resident -= std::min(resident, c.freed);
                e.coarser_since = 0;
                e.trimmed_at = m_updates;
            }
        }
    }
    // Still over (the budget was lowered): the biggest textures lose their
    // finest level, wanted or not, until it fits.
    std::sort(wanted.begin(), wanted.end(), [](const Coarser& a, const Coarser& b) {
        return a.freed != b.freed ? a.freed > b.freed : a.ref < b.ref;
    });
    for (const Coarser& c : wanted) {
        if (resident <= gpu_budget_bytes) break;
        if (m_renderer->trim_texture(m_entries[c.ref].id, c.to)) {
            resident -= std::min(resident, c.freed);
            m_entries[c.ref].trimmed_at = m_updates;
        }
    }
    // Finer levels where wanted: the furthest from it first, within the
    // budget (coarser than wanted if that is what fits).
    std::sort(finer.begin(), finer.end(), [](const Finer& a, const Finer& b) {
        return a.gap != b.gap ? a.gap > b.gap : a.ref < b.ref;
    });
    for (const Finer& f : finer) {
        if (m_reading >= std::max(max_level_reads, 1u)) break;
        Entry& e = m_entries[f.ref];
        if (e.trimmed_at == m_updates) continue; // trimmed for the budget just now
        u32 to = f.to;
        const auto bytes = [&](u32 mip) { return rhi::level_offset(e.desc, f.from) - rhi::level_offset(e.desc, mip); };
        while (to < f.from && resident + bytes(to) > gpu_budget_bytes) ++to;
        if (to == f.from) continue; // nothing finer fits
        e.reading = true;
        e.read_to = to;
        ++m_reading;
        resident += bytes(to);
        m_jobs->submit(m_group, [this, ref = f.ref, generation = e.generation, id = e.id, from = f.from, to,
                                 desc = e.desc, file = e.file, contents = e.contents] {
            if (m_stopping.load(std::memory_order_relaxed)) return; // closing: nobody will take it
            auto done = std::make_unique<LevelsDone>();
            done->ref = ref;
            done->generation = generation;
            done->id = id;
            done->from_mip = from;
            done->to_mip = to;
            const u64 begin = rhi::level_offset(desc, to);
            const u64 end = rhi::level_offset(desc, from);
            try {
                if (contents != nullptr) {
                    if (end <= contents->size()) {
                        done->bytes.assign(contents->begin() + static_cast<std::ptrdiff_t>(begin),
                                           contents->begin() + static_cast<std::ptrdiff_t>(end));
                        done->ok = true;
                    } else {
                        done->error = "its levels are not all kept";
                    }
                } else {
                    // The .gtex as cooked: only these levels read and decompressed.
                    std::ifstream in(file, std::ios::binary);
                    std::string why;
                    if (!in) {
                        done->error = "its cooked file is gone";
                    } else if (texture::read_file_levels(in, desc, to, from, done->bytes, why) &&
                               done->bytes.size() == end - begin) {
                        done->ok = true;
                    } else {
                        done->error = "its cooked file changed: " + why;
                    }
                }
            } catch (const std::exception& ex) {
                done->ok = false;
                done->error = ex.what();
            }
            if (!done->ok) done->bytes.clear();
            const std::lock_guard lock(m_mutex);
            m_levels_done.push_back(std::move(done));
        });
    }
}

void TextureLibrary::update() {
    ++m_updates;
    take_done();
    u64 spent = 0;
    usize taken = 0;
    for (; taken < m_to_upload.size(); ++taken) {
        Done& d = *m_to_upload[taken];
        const bool current = d.generation == m_entries[d.ref].generation;
        // Charged what goes up: its tail, as sharp as a version it
        // replaces, or all of it when whole.
        const u64 bytes = !current || !d.ok ? 0
                                            : rhi::texture_bytes(render::texture_from_mip(
                                                  d.cooked.desc, upload_first(d, m_whole)));
        if (spent > 0 && spent + bytes > upload_bytes_per_update) break; // next frame
        spent += bytes;
        --m_entries[d.ref].uploading;
        if (current) upload(d, m_whole);
    }
    m_to_upload.erase(m_to_upload.begin(), m_to_upload.begin() + static_cast<std::ptrdiff_t>(taken));
    take_levels();
    stream();
    // Textures no drawn material has used for a while leave the GPU, a few a call: leaving a
    // town let 1,125 go in one call, an 18 ms frame (texture stress, 2027-01-01).
    u32 unloads = 0;
    for (Entry& e : m_entries) {
        if (unloads >= std::max(unloads_per_update, 1u)) break;
        if (!e.used && (!e.kept || m_over_budget || e.bytes > k_most_kept_bytes) && e.status == Status::ready && !e.queued && e.cooking == 0 && e.uploading == 0 &&
            m_updates - e.unused_since >= unload_after_updates) {
            if (m_renderer != nullptr) m_renderer->remove_texture(e.id);
            e.id = render::k_no_texture;
            e.status = Status::unloaded;
            e.bytes = 0;
            e.contents.reset();
            e.reading = false; // (a read under way is dropped: the id is gone)
            ++m_version;
            ++unloads;
        }
    }
}

u64 TextureLibrary::budget_for(u64 video_memory) {
    constexpr u64 mib = u64{1} << 20;
    constexpr u64 gib = u64{1} << 30;
    // (What the rest takes, its voxels, geometry, targets, grows far less with the card.)
    if (video_memory == 0) return gib;
    if (video_memory < 3 * gib + gib / 2) return 384 * mib;
    if (video_memory < 7 * gib) return 768 * mib;
    if (video_memory < 10 * gib) return gib;
    if (video_memory < 14 * gib) return gib + gib / 2;
    if (video_memory < 20 * gib) return 2 * gib;
    return 3 * gib;
}

void TextureLibrary::reload() {
    for (Ref ref = 0; ref < m_entries.size(); ++ref) {
        Entry& e = m_entries[ref];
        if (e.status == Status::unloaded || (e.status == Status::ready && !e.used && !e.kept)) {
            continue; // loads from its file when used again (an unused one is on its way out)
        }
        if (e.status == Status::failed) e.status = Status::cooking;
        e.error.clear();
        queue(ref);
    }
    ++m_version;
}

void TextureLibrary::wait_cooked() {
    while (m_running > 0 || !m_waiting_to_cook.empty() || m_reading > 0) {
        m_jobs->wait(m_group); // cooks and level reads both land meanwhile
        take_done();           // starts what waits
        take_levels();         // (a failed read queues a cook again)
    }
}

void TextureLibrary::finish() {
    // (Again while a read found its file gone and cooked it again.)
    for (int pass = 0; pass < 4; ++pass) {
        wait_cooked();
        const u64 budget = upload_bytes_per_update;
        upload_bytes_per_update = ~u64{0};
        m_whole = true;
        update();
        m_whole = false;
        upload_bytes_per_update = budget;
        // Reads update() started: taken (dropped by make_whole's new ids).
        while (m_reading > 0) {
            m_jobs->wait(m_group);
            take_levels();
        }
        // Textures already up from their tails: put up whole now.
        for (Ref ref = 0; ref < m_entries.size(); ++ref) make_whole(ref);
        if (pending() == 0) break;
    }
}

void TextureLibrary::make_whole(Ref ref) {
    Entry& e = m_entries[ref];
    if (m_renderer == nullptr || e.status != Status::ready || e.id == render::k_no_texture) return;
    const std::optional<render::TextureResidency> r = m_renderer->texture_residency(e.id);
    if (!r || (r->first_mip == 0 && r->target_mip == 0)) return;
    const u64 size = rhi::texture_bytes(e.desc);
    std::vector<u8> read;
    std::span<const u8> all;
    if (e.contents != nullptr && e.contents->size() == size) {
        all = *e.contents;
    } else if (!e.file.empty()) {
        std::ifstream in(e.file, std::ios::binary);
        std::string why;
        if (in && texture::read_file_levels(in, e.desc, 0, e.desc.mips, read, why) && read.size() == size) all = read;
    }
    const render::TextureId id = all.empty() ? render::k_no_texture : m_renderer->add_texture(e.desc, all, 0);
    if (id == render::k_no_texture) {
        log_warning("editor", "texture " + e.key.path + " (" + to_string(e.key.slot) +
                                  "): could not be put up whole (its cooked file changed or is gone)");
        return;
    }
    m_renderer->remove_texture(e.id); // frames in flight finish with it
    e.id = id;
    e.first_mip = 0;
    e.bytes = size;
    e.reading = false; // (a read for the old id is dropped)
    e.wanted_mip = render::TextureResidency::k_not_seen;
    e.coarser_since = m_updates; // kept sharp at least trim_after_updates
    ++m_version;
}

} // namespace giant::editor
