#include "broken_images.h"

#include "giant/core/types.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace giant::editor {

namespace {

constexpr u32 k_side = 1024; // texels, and a metre: a millimetre each
constexpr std::string_view k_prefix = "@image/broken_";
constexpr std::string_view k_normal = "_normal";

enum class Inside : u8 { concrete, brick, stone, plaster, wood, wood_across };

std::optional<Inside> named(std::string_view name) {
    if (name == "concrete") return Inside::concrete;
    if (name == "brick") return Inside::brick;
    if (name == "stone") return Inside::stone;
    if (name == "plaster") return Inside::plaster;
    if (name == "wood") return Inside::wood;
    if (name == "wood_across") return Inside::wood_across;
    return std::nullopt;
}

u32 mix(u32 x, u32 y, u32 seed) {
    u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca6bu ^ seed * 0xc2b2ae35u;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    return h ^ (h >> 15);
}
float unit(u32 h) { return static_cast<float>(h & 0xffffffu) / 16777215.0f; }
float smooth(float lo, float hi, float x) {
    const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
u32 wrapped(i32 i, u32 n) { return static_cast<u32>(((i % static_cast<i32>(n)) + static_cast<i32>(n)) % static_cast<i32>(n)); }

// Smooth noise about 0 to 1 at (u, v) of the image, `nx` by `ny` of its cells across it (so it repeats).
float noise(float u, float v, u32 nx, u32 ny, u32 seed) {
    const float x = u * static_cast<float>(nx), y = v * static_cast<float>(ny);
    const float fx = std::floor(x), fy = std::floor(y);
    const float tx = x - fx, ty = y - fy;
    const float sx = tx * tx * (3.0f - 2.0f * tx), sy = ty * ty * (3.0f - 2.0f * ty);
    const u32 x0 = wrapped(static_cast<i32>(fx), nx), x1 = (x0 + 1) % nx, y0 = wrapped(static_cast<i32>(fy), ny), y1 = (y0 + 1) % ny;
    const float a = unit(mix(x0, y0, seed)), b = unit(mix(x1, y0, seed)), c = unit(mix(x0, y1, seed)), d = unit(mix(x1, y1, seed));
    return (a + (b - a) * sx) + ((c + (d - c) * sx) - (a + (b - a) * sx)) * sy;
}

// `octaves` of it, each twice as fine and half as strong: 0 to 1.
float layers(float u, float v, u32 n, u32 octaves, u32 seed) {
    float sum = 0.0f, all = 0.0f, share = 1.0f;
    for (u32 k = 0; k < octaves; ++k, share *= 0.5f) {
        sum += share * noise(u, v, n << k, n << k, seed + k);
        all += share;
    }
    return sum / all;
}

// The nearest of points strewn one a cell, `n` cells across: how far (in cells), how much further the next, and which.
struct Near {
    float far = 9.0f, next = 9.0f;
    u32 which = 0;
};
Near nearest(float u, float v, u32 n, u32 seed) {
    Near out;
    const float x = u * static_cast<float>(n), y = v * static_cast<float>(n);
    const i32 cx = static_cast<i32>(std::floor(x)), cy = static_cast<i32>(std::floor(y));
    for (i32 j = cy - 1; j <= cy + 1; ++j) {
        for (i32 i = cx - 1; i <= cx + 1; ++i) {
            const u32 h = mix(wrapped(i, n), wrapped(j, n), seed);
            const float dx = static_cast<float>(i) + unit(h) - x, dy = static_cast<float>(j) + unit(mix(h, 1, seed)) - y;
            const float d = std::sqrt(dx * dx + dy * dy);
            if (d < out.far) {
                out.next = out.far;
                out.far = d;
                out.which = h;
            } else {
                out.next = std::min(out.next, d);
            }
        }
    }
    return out;
}

// A point of a broken face: how high it stands (metres) and its tint, about 1.
struct Point {
    float high = 0.0f;
    float red = 1.0f, green = 1.0f, blue = 1.0f;
    void shade(float by) { red *= by, green *= by, blue *= by; }
    void toward(float r, float g, float b, float share) { red += (r - red) * share, green += (g - green) * share, blue += (b - blue) * share; }
};

// Gravel `n` stones across, `share` of the cells holding one, in what is there already.
void gravel(Point& p, float u, float v, u32 n, float share, u32 seed) {
    // (Not round: the way to its middle wavers.)
    const float wu = u + (noise(u, v, n * 3, n * 3, seed + 7) - 0.5f) * 0.45f / static_cast<float>(n);
    const float wv = v + (noise(u, v, n * 3, n * 3, seed + 8) - 0.5f) * 0.45f / static_cast<float>(n);
    const Near s = nearest(wu, wv, n, seed);
    if (unit(mix(s.which, 2, seed)) > share) return;
    const float radius = 0.24f + 0.24f * unit(mix(s.which, 3, seed)); // cells
    // (Kept off its neighbours: a stone ends where the next is nearer.)
    const float in = std::min(1.0f - s.far / radius, (s.next - s.far) * 3.0f);
    if (in <= -0.25f) return;
    const float size = radius / static_cast<float>(n); // metres
    const float kind = unit(mix(s.which, 4, seed));
    if (kind < 0.22f) { // torn out: the hollow it left
        p.high -= size * 0.45f * smooth(0.0f, 0.55f, in);
        p.shade(1.0f - 0.3f * smooth(0.0f, 0.5f, in));
        return;
    }
    // Its own colour, broken through (flat) or standing out (round); a dark line of cement round it.
    const float body = smooth(0.0f, 0.12f, in);
    p.shade(1.0f - 0.22f * smooth(-0.25f, 0.0f, in) * (1.0f - body));
    const float pale = 0.62f + 0.75f * unit(mix(s.which, 5, seed));
    const float warm = unit(mix(s.which, 6, seed)) - 0.4f;
    const float speck = 0.92f + 0.16f * noise(u, v, 400, 400, seed + 9);
    p.toward(pale * (1.0f + 0.16f * warm) * speck, pale * speck, pale * (1.0f - 0.18f * warm) * speck, 0.85f * body);
    p.high += size * (kind < 0.55f ? 0.16f * body : 0.5f * std::sqrt(std::clamp(in, 0.0f, 1.0f)));
}

Point concrete(float u, float v) {
    Point p;
    p.high = 0.014f * (layers(u, v, 5, 4, 101) - 0.5f) + 0.0022f * (layers(u, v, 90, 3, 111) - 0.5f);
    p.shade(0.84f + 0.2f * layers(u, v, 6, 3, 121) + 0.16f * (noise(u, v, 480, 480, 131) - 0.5f));
    gravel(p, u, v, 78, 0.62f, 141);
    gravel(p, u, v, 34, 0.55f, 151);
    // (Its low parts hold dust and shade.)
    p.shade(1.0f + 9.0f * std::clamp(p.high, -0.012f, 0.006f));
    return p;
}

// A face knocked out of planes that lean every way (the highest of the nearest `n` a metre): split rock. Metres.
float facets(float u, float v, u32 n, float steep, u32 seed) {
    const float x = u * static_cast<float>(n), y = v * static_cast<float>(n);
    const i32 cx = static_cast<i32>(std::floor(x)), cy = static_cast<i32>(std::floor(y));
    float top = -9.0f;
    for (i32 j = cy - 1; j <= cy + 1; ++j) {
        for (i32 i = cx - 1; i <= cx + 1; ++i) {
            const u32 h = mix(wrapped(i, n), wrapped(j, n), seed);
            const float dx = x - static_cast<float>(i) - unit(h), dy = y - static_cast<float>(j) - unit(mix(h, 1, seed));
            const float way = 6.2831853f * unit(mix(h, 2, seed)), lean = steep * (0.3f + 0.7f * unit(mix(h, 3, seed)));
            top = std::max(top, 0.35f * unit(mix(h, 4, seed)) + lean * (std::cos(way) * dx + std::sin(way) * dy) - 0.55f * (dx * dx + dy * dy));
        }
    }
    return top / static_cast<float>(n);
}

// A wall broken through: its bricks end on, each torn off at its own depth, and the mortar between.
Point brick(float u, float v) {
    Point p;
    constexpr u32 courses = 13, across = 5; // a metre
    // (Broken, not sawn: the joints waver.)
    const float wu = u + 0.007f * (layers(u, v, 24, 3, 201) - 0.5f), wv = v + 0.008f * (layers(u, v, 24, 3, 205) - 0.5f);
    const float row = std::floor(wv * courses);
    const u32 r = wrapped(static_cast<i32>(row), courses);
    const float along = wu * across + 0.5f * static_cast<float>(r % 2) + 0.2f * unit(mix(r, 5, 209));
    const u32 which = mix(r, wrapped(static_cast<i32>(std::floor(along)), across), 211);
    // How far into the brick from its nearest joint (metres).
    const float fv = wv * courses - row, fu = along - std::floor(along);
    const float in = std::min(std::min(fv, 1.0f - fv) / courses, std::min(fu, 1.0f - fu) / across);
    const float clay = smooth(0.0035f, 0.0065f, in);
    // The clay: baked unevenly, specks of grog and burnt grains, pits, a rough tear.
    Point c;
    c.high = 0.016f * (unit(mix(which, 1, 213)) - 0.5f) + 0.55f * facets(u, v, 21, 0.5f, 215) + 0.0035f * (layers(u, v, 60, 4, 217) - 0.5f);
    c.shade((0.72f + 0.4f * unit(mix(which, 2, 213))) * (0.82f + 0.32f * layers(u, v, 9, 4, 221) + 0.18f * (noise(u, v, 420, 420, 231) - 0.5f)));
    c.toward(c.red * 0.9f, c.green * 0.8f, c.blue * 0.85f, unit(mix(which, 3, 213)));
    const Near grain = nearest(u, v, 120, 241);
    const float kind = unit(mix(grain.which, 2, 241)), size = 0.12f + 0.3f * unit(mix(grain.which, 3, 241));
    const float grit = smooth(size, size * 0.4f, grain.far);
    if (kind < 0.10f) c.toward(1.4f, 1.9f, 2.1f, 0.45f * grit);
    if (kind > 0.90f) c.shade(1.0f - 0.45f * grit);
    if (kind > 0.45f && kind < 0.52f) {
        c.high -= 0.003f * grit;
        c.shade(1.0f - 0.35f * grit);
    }
    // The mortar: pale and sandy, stuck to the clay past its joint here and there.
    Point m;
    m.high = -0.003f + 0.010f * (layers(u, v, 20, 5, 261) - 0.5f);
    m.toward(1.42f, 2.95f, 4.0f, 1.0f);
    m.shade(0.72f + 0.2f * layers(u, v, 14, 4, 265) + 0.2f * (noise(u, v, 400, 400, 269) - 0.5f));
    const float smear = smooth(0.60f, 0.63f, layers(u + 0.37f, v + 0.11f, 9, 5, 251));
    const float of_clay = clay * (1.0f - 0.85f * smear);
    p.high = m.high + (c.high - m.high) * clay + 0.0025f * smear * clay;
    p.red = m.red + (c.red - m.red) * of_clay;
    p.green = m.green + (c.green - m.green) * of_clay;
    p.blue = m.blue + (c.blue - m.blue) * of_clay;
    p.shade(1.0f + 9.0f * std::clamp(p.high, -0.014f, 0.004f));
    return p;
}

Point stone(float u, float v) {
    Point p;
    const float wu = u + 0.02f * (layers(u, v, 12, 4, 301) - 0.5f), wv = v + 0.02f * (layers(u, v, 12, 4, 306) - 0.5f);
    const float big = facets(wu, wv, 6, 0.55f, 311), small = facets(wu, wv, 19, 0.5f, 313);
    p.high = 0.75f * big + 0.6f * small + 0.0022f * (layers(u, v, 60, 5, 321) - 0.5f);
    p.shade(0.8f + 0.25f * layers(u, v, 5, 5, 331) + 0.2f * (noise(u, v, 380, 380, 335) - 0.5f));
    p.toward(p.red * 1.08f, p.green * 0.98f, p.blue * 0.84f, smooth(0.5f, 0.7f, layers(u, v, 7, 4, 337))); // rust
    const float vein = std::abs(layers(u, v, 3, 6, 341) - 0.5f);
    p.toward(1.5f, 1.48f, 1.45f, 0.45f * smooth(0.007f, 0.0f, vein));
    return p;
}

Point plaster(float u, float v) {
    Point p;
    p.high = 0.3f * facets(u + 0.03f * (layers(u, v, 10, 4, 403) - 0.5f), v + 0.03f * (layers(u, v, 10, 4, 407) - 0.5f), 14, 0.35f, 401) +
             0.011f * (layers(u, v, 14, 6, 411) - 0.5f);
    const Near crumb = nearest(u + 0.006f * noise(u, v, 90, 90, 415), v, 70, 421);
    const float kind = unit(mix(crumb.which, 2, 421)), size = 0.15f + 0.3f * unit(mix(crumb.which, 3, 421));
    if (kind < 0.3f) p.high += 0.004f * size * smooth(size, 0.0f, crumb.far);
    if (kind > 0.8f) p.high -= 0.005f * size * smooth(size, size * 0.3f, crumb.far);
    p.shade(0.88f + 0.16f * layers(u, v, 8, 5, 431) + 0.1f * (noise(u, v, 400, 400, 441) - 0.5f));
    return p;
}

// Along v.
Point wood(float u, float v) {
    Point p;
    // (Fibres wander a little as they run.)
    const float w = u + 0.012f * (noise(u, v, 4, 5, 501) - 0.5f);
    const float strand = noise(w, v, 34, 3, 511), fibre = noise(w, v, 130, 7, 521), hair = noise(w, v, 420, 16, 531);
    p.high = 0.012f * (strand - 0.5f) + 0.0055f * (fibre - 0.5f) + 0.0014f * (hair - 0.5f);
    p.shade(0.78f + 0.2f * strand + 0.22f * fibre + 0.14f * (hair - 0.5f));
    p.toward(p.red * 0.8f, p.green * 0.68f, p.blue * 0.52f, 0.7f * smooth(0.55f, 0.8f, noise(w, v, 26, 2, 541))); // late wood
    p.shade(1.0f + 14.0f * std::clamp(p.high, -0.012f, 0.004f));
    return p;
}

Point at(Inside what, float u, float v) {
    switch (what) {
    case Inside::concrete: return concrete(u, v);
    case Inside::brick: return brick(u, v);
    case Inside::stone: return stone(u, v);
    case Inside::plaster: return plaster(u, v);
    case Inside::wood: return wood(u, v);
    case Inside::wood_across: return wood(v, u);
    }
    return {};
}

float to_srgb(float linear) {
    const float c = std::clamp(linear, 0.0f, 1.0f);
    return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
u8 byte(float x) { return static_cast<u8>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); }

// Each material's own colour (linear), and the brighter one its image is a tint of: what a cut face shows until
// the image is cooked, and as bright as anything in it gets (pale gravel, mortar on a brick).
struct Colours {
    Vec3 plain, drawn;
};
Colours colours_of(Inside what) {
    switch (what) {
    case Inside::concrete: return {{0.36f, 0.345f, 0.32f}, {0.60f, 0.58f, 0.54f}};
    case Inside::brick: return {{0.40f, 0.155f, 0.09f}, {0.62f, 0.46f, 0.37f}};
    case Inside::stone: return {{0.37f, 0.35f, 0.31f}, {0.60f, 0.57f, 0.51f}};
    case Inside::plaster: return {{0.62f, 0.60f, 0.56f}, {0.80f, 0.775f, 0.725f}};
    case Inside::wood:
    case Inside::wood_across: return {{0.55f, 0.38f, 0.21f}, {0.76f, 0.54f, 0.30f}};
    }
    return {{0.5f, 0.5f, 0.5f}, {1.0f, 1.0f, 1.0f}};
}

} // namespace

bool broken_image_there(std::string_view path) {
    if (!path.starts_with(k_prefix)) return false;
    path.remove_prefix(k_prefix.size());
    if (path.ends_with(k_normal)) path.remove_suffix(k_normal.size());
    return named(path).has_value();
}

bool broken_image(std::string_view path, texture::Image& out) {
    if (!path.starts_with(k_prefix)) return false;
    std::string_view name = path.substr(k_prefix.size());
    const bool normal = name.ends_with(k_normal);
    if (normal) name.remove_suffix(k_normal.size());
    const std::optional<Inside> what = named(name);
    if (!what) return false;
    out.width = out.height = k_side;
    out.rgba.resize(usize{k_side} * k_side * 4);
    const Colours of = colours_of(*what);
    const Vec3 tint{of.plain.x / of.drawn.x, of.plain.y / of.drawn.y, of.plain.z / of.drawn.z};
    std::vector<float> high(normal ? usize{k_side} * k_side : 0);
    for (u32 y = 0; y < k_side; ++y) {
        for (u32 x = 0; x < k_side; ++x) {
            const Point p = at(*what, (static_cast<float>(x) + 0.5f) / k_side, (static_cast<float>(y) + 0.5f) / k_side);
            const usize i = usize{y} * k_side + x;
            if (normal) {
                high[i] = p.high;
                continue;
            }
            u8* t = &out.rgba[i * 4];
            t[0] = byte(to_srgb(p.red * tint.x));
            t[1] = byte(to_srgb(p.green * tint.y));
            t[2] = byte(to_srgb(p.blue * tint.z));
            t[3] = 255;
        }
    }
    if (!normal) return true;
    // glTF's way: x along u, y up the image (against v). Heights are metres, and so are texels (1 / k_side).
    const float per = k_side * 0.5f;
    for (u32 y = 0; y < k_side; ++y) {
        const usize row = usize{y} * k_side, up = usize{(y + k_side - 1) % k_side} * k_side, down = usize{(y + 1) % k_side} * k_side;
        for (u32 x = 0; x < k_side; ++x) {
            const float dx = (high[row + (x + 1) % k_side] - high[row + (x + k_side - 1) % k_side]) * per;
            const float dy = (high[up + x] - high[down + x]) * per;
            const float l = 1.0f / std::sqrt(dx * dx + dy * dy + 1.0f);
            u8* t = &out.rgba[(row + x) * 4];
            t[0] = byte(0.5f - 0.5f * dx * l);
            t[1] = byte(0.5f - 0.5f * dy * l);
            t[2] = byte(0.5f + 0.5f * l);
            t[3] = 255;
        }
    }
    return true;
}

bool broken_look(geometry::ImportedMaterial& m, world::Surface surface, std::optional<geometry::BreakStyle> style, bool grain_up) {
    using world::Surface;
    if (surface == Surface::standard && style) {
        // (How it was cut says what it was taken for. Chunks are what all unknown things break in: a soft crumb suits any.)
        switch (*style) {
        case geometry::BreakStyle::courses: surface = Surface::brick; break;
        case geometry::BreakStyle::grain: surface = Surface::wood; break;
        case geometry::BreakStyle::chunks:
        case geometry::BreakStyle::crumbs: surface = Surface::plaster; break;
        case geometry::BreakStyle::shards:
        case geometry::BreakStyle::few: return false;
        }
        // (A factor beside a map is the map's scale.)
        if (m.metallic >= 0.5f && m.says_metallic && !m.names_roughness_metal && m.metallic_image.empty()) return false;
    }
    Inside what = Inside::concrete;
    std::string_view name;
    switch (surface) {
    case Surface::concrete: what = Inside::concrete, name = "concrete"; break;
    case Surface::brick: what = Inside::brick, name = "brick"; break;
    case Surface::stone: what = Inside::stone, name = "stone"; break;
    case Surface::plaster:
    case Surface::drywall: what = Inside::plaster, name = "plaster"; break;
    case Surface::wood: what = Inside::wood, name = grain_up ? "wood" : "wood_across"; break;
    default: return false;
    }
    const Colours of = colours_of(what);
    // Its own colour, where that is a plain one that could be this material's (not a map's tint, nor paint:
    // far from the material's own hue): lit up or down as the outside is, half way.
    Vec3 colour = of.plain;
    if (m.base_color_image.empty()) {
        const auto grey = [](const Vec3& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
        const float own = grey(m.base_color), plain = grey(of.plain);
        if (own > 0.02f) {
            const Vec3 a = m.base_color * (1.0f / own), b = of.plain * (1.0f / plain);
            const float off = std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z);
            const float bright = std::clamp(own / plain, 0.4f, 1.6f);
            if (off < 0.9f) colour = (m.base_color + of.plain * bright) * 0.5f;
        }
    }
    const std::string path = std::string(k_prefix) + std::string(name);
    geometry::ImportedMaterial out;
    out.name = std::move(m.name);
    out.triangles = m.triangles;
    const auto drawn = [](float c, float plain, float full) { return std::min(c / plain * full, 1.0f); };
    out.base_color = {drawn(colour.x, of.plain.x, of.drawn.x), drawn(colour.y, of.plain.y, of.drawn.y), drawn(colour.z, of.plain.z, of.drawn.z)};
    out.roughness = 0.95f;
    out.metallic = 0.0f;
    out.says_metallic = true;
    out.base_color_image.path = path;
    out.normal_image.path = path + std::string(k_normal);
    m = std::move(out);
    return true;
}

} // namespace giant::editor
