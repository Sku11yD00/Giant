// Fonts: TrueType outlines to signed distance glyphs (stb_truetype), packed
// into one atlas (stb_rect_pack). Both are compiled here, static, apart
// from the copies ImGui compiles for the editor.
#include "giant/ui/font.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#if defined(_MSC_VER)
// stb's functions are static here, most unused: MSVC says so at the end of the file (as ImGui's imgui_draw.cpp).
#pragma warning(disable : 4505)
#pragma warning(push, 0)
#endif
#define STBRP_STATIC
#define STB_RECT_PACK_IMPLEMENTATION
#include "imstb_rectpack.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace giant::ui {

namespace embedded {
std::span<const std::uint8_t> default_font();
} // namespace embedded

namespace {

constexpr char32_t k_low = 0x180; // Basic Latin, Latin-1 and Latin Extended-A by index
constexpr u32 k_max_height = 4096;
constexpr int k_gap = 1; // pixels between glyphs (no bleeding when sampled)
constexpr int k_solid = 4;

// What the atlas holds.
std::vector<char32_t> charset() {
    std::vector<char32_t> out;
    for (char32_t c = 0x20; c < 0x7F; ++c) out.push_back(c);
    for (char32_t c = 0xA0; c < k_low; ++c) out.push_back(c);
    for (const char32_t c : {U'\u2013', U'\u2014', U'\u2018', U'\u2019', U'\u201C', U'\u201D', U'\u2022', U'\u2026', U'\u20AC', U'\u2122', U'\u2190',
                             U'\u2191', U'\u2192', U'\u2193', U'\u2212', U'\u00D7'}) {
        out.push_back(c);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string desc_problem(const FontDesc& desc) {
    const bool good = desc.pixel_size >= 8.0f && desc.pixel_size <= 256.0f && desc.spread >= 1 && desc.spread <= 64 && desc.atlas_width >= 64 &&
                      desc.atlas_width <= 8192 && desc.atlas_height >= 64 && desc.atlas_height <= k_max_height;
    return good ? "" : "pixel_size 8 to 256, spread 1 to 64, atlas_width 64 to 8192, atlas_height 64 to 4096";
}

// Of the em, a space of another kind (0: it is none): what no font has of them is blank, not '?'.
float space_of(char32_t c) {
    if (c == 0x3000 || c == 0x2003 || c == 0x2001) return 1.0f;
    if (c == 0x2002 || c == 0x2000 || c == 0x2007) return 0.5f;
    if (c >= 0x2004 && c <= 0x200A) return 0.25f;
    return c == 0x202F || c == 0x205F ? 0.2f : 0.0f;
}

// Text may ask for it to be made: not a control character, a lone surrogate or no character at all.
bool may_be_drawn(char32_t c) {
    return c > 0x20 && !(c >= 0x7F && c <= 0xA0) && c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF) && c != 0xFFFD && (c & 0xFFFE) != 0xFFFE &&
           !(c >= 0xE000 && c <= 0xF8FF) && !has_no_width(c);
}
// (An icon font's own icons; what another font has there is something else.)
bool own_use(char32_t c) { return c >= 0xE000 && c <= 0xF8FF; }

// Squared distances (Felzenszwalb and Huttenlocher): each of `n` values, `step` apart, becomes the least of
// value + squared distance over all of them.
struct Transform {
    std::vector<float> f, z;
    std::vector<int> v;
    void run(float* at, int n, int step) {
        f.resize(static_cast<usize>(n));
        z.resize(static_cast<usize>(n) + 1);
        v.resize(static_cast<usize>(n));
        for (int i = 0; i < n; ++i) f[static_cast<usize>(i)] = at[i * step];
        constexpr float k_far_off = 1e20f;
        int k = 0;
        v[0] = 0;
        z[0] = -k_far_off;
        z[1] = k_far_off;
        const auto meets = [&](int q, int p) {
            const float a = static_cast<float>(q), b = static_cast<float>(p);
            return (f[static_cast<usize>(q)] + a * a - f[static_cast<usize>(p)] - b * b) / (2.0f * (a - b));
        };
        for (int q = 1; q < n; ++q) {
            float s = meets(q, v[static_cast<usize>(k)]);
            while (k > 0 && s <= z[static_cast<usize>(k)]) {
                --k;
                s = meets(q, v[static_cast<usize>(k)]);
            }
            if (s <= z[static_cast<usize>(k)]) { // (before the first: it alone)
                v[0] = q;
                k = 0;
                z[1] = k_far_off;
                continue;
            }
            ++k;
            v[static_cast<usize>(k)] = q;
            z[static_cast<usize>(k)] = s;
            z[static_cast<usize>(k) + 1] = k_far_off;
        }
        k = 0;
        for (int q = 0; q < n; ++q) {
            while (z[static_cast<usize>(k) + 1] < static_cast<float>(q)) ++k;
            const float d = static_cast<float>(q - v[static_cast<usize>(k)]);
            at[q * step] = d * d + f[static_cast<usize>(v[static_cast<usize>(k)])];
        }
    }
};

// How many times finer than the atlas a glyph's outline is filled in, to measure from.
constexpr int k_finer = 4;

} // namespace

bool is_wide(char32_t c) {
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
           (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFD);
}

bool breaks_beside(char32_t c) {
    return is_wide(c) && !(c >= 0x1100 && c <= 0x115F) && !(c >= 0x3130 && c <= 0x318F) && !(c >= 0xAC00 && c <= 0xD7A3);
}

bool has_no_width(char32_t c) {
    return c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF ||
           (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0xE0000 && c <= 0xE0FFF);
}

namespace {

// Whether each table the font at `offset` names lies within the file: one cut short is refused, not read past its end.
bool tables_within(const std::vector<u8>& bytes, int offset) {
    if (offset < 0 || static_cast<usize>(offset) + 12 > bytes.size()) return false;
    const auto word = [&](usize i) {
        return (u64{bytes[i]} << 24) | (u64{bytes[i + 1]} << 16) | (u64{bytes[i + 2]} << 8) | u64{bytes[i + 3]};
    };
    const usize at = static_cast<usize>(offset);
    const usize tables = usize{bytes[at + 4]} * 256 + bytes[at + 5];
    if (at + 12 + tables * 16 > bytes.size()) return false;
    for (usize i = 0; i < tables; ++i) {
        const usize entry = at + 12 + i * 16;
        if (word(entry + 8) + word(entry + 12) > bytes.size()) return false;
    }
    return true;
}

} // namespace

struct FontFace::Data {
    std::shared_ptr<const std::vector<u8>> bytes;
    stbtt_fontinfo info{};
};

FontFace::FontFace() : m_data(std::make_unique<Data>()) {}
FontFace::~FontFace() = default;

std::shared_ptr<const FontFace> FontFace::open(std::vector<u8> bytes, int index, std::string& error) {
    return open(std::make_shared<const std::vector<u8>>(std::move(bytes)), index, error);
}

std::shared_ptr<const FontFace> FontFace::open(std::shared_ptr<const std::vector<u8>> bytes, int index, std::string& error) {
    error.clear();
    if (bytes == nullptr || bytes->size() < 12 || bytes->size() > (256u << 20)) {
        error = "not a font";
        return nullptr;
    }
    std::shared_ptr<FontFace> face(new FontFace());
    Data& d = *face->m_data;
    d.bytes = std::move(bytes);
    index = std::max(index, 0);
    // (A collection says where its fonts are: cut short before the one asked for, it is none.)
    const bool several = std::memcmp(d.bytes->data(), "ttcf", 4) == 0;
    const int offset = several && u64{16} + 4 * static_cast<u64>(index) > d.bytes->size() ? -1 : stbtt_GetFontOffsetForIndex(d.bytes->data(), index);
    if (!tables_within(*d.bytes, offset) || stbtt_InitFont(&d.info, d.bytes->data(), offset) == 0) {
        error = "not a font (TrueType or OpenType)";
        return nullptr;
    }
    // (Units an em is divided in: 16 to 16384 in any font.)
    if (const float unit = stbtt_ScaleForMappingEmToPixels(&d.info, 1.0f); !(unit >= 1.0f / 16384.5f && unit <= 1.0f / 15.5f)) {
        error = "a font whose sizes make no sense";
        return nullptr;
    }
    return face;
}

bool FontFace::has(char32_t c) const { return stbtt_FindGlyphIndex(&m_data->info, static_cast<int>(c)) != 0; }

bool FontFace::make(char32_t c, float em, int base_spread, float detail, bool kerned, MadeGlyph& out) const {
    out = MadeGlyph{};
    out.c = c;
    const stbtt_fontinfo* info = &m_data->info;
    const int index = stbtt_FindGlyphIndex(info, static_cast<int>(c));
    if (index == 0 || !(em > 0.0f && em <= 512.0f) || base_spread < 1 || base_spread > 64 || !(detail >= 1.0f && detail <= 4.0f)) return false;
    float scale = stbtt_ScaleForMappingEmToPixels(info, em);
    out.found = true;
    int advance = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(info, index, &advance, &bearing);
    out.glyph.advance = static_cast<float>(advance) * scale;
    if (kerned) {
        // Its own alphabet's letters, and the marks a word ends in.
        const char32_t from = c < 0x400 ? 0x370 : 0x400, to = c < 0x400 ? 0x400 : 0x530;
        if (c >= 0x370 && c < 0x530) {
            const auto pair = [&](char32_t a, char32_t b, int ia, int ib) {
                const int k = stbtt_GetGlyphKernAdvance(info, ia, ib);
                if (k != 0) out.kerning.emplace_back(Font::pair_key(a, b), static_cast<float>(k) * scale);
            };
            const auto with = [&](char32_t d) {
                const int other = stbtt_FindGlyphIndex(info, static_cast<int>(d));
                if (other == 0) return;
                pair(c, d, index, other);
                if (d != c) pair(d, c, other, index);
            };
            for (char32_t d = from; d < to; ++d) with(d);
            for (const char32_t d : {U',', U'.', U'-', U'"', U'\'', U'\u2019', U'\u201D', U'\u00BB', U'\u00AB'}) with(d);
        }
    }
    scale *= detail; // (from here on in its own finer pixels)
    em *= detail;
    const float reach = static_cast<float>(base_spread) * detail;
    const int spread = static_cast<int>(std::ceil(reach));
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(info, index, scale, scale, &x0, &y0, &x1, &y1);
    if (x1 <= x0 || y1 <= y0) return true; // (nothing to draw)
    // (One of a few symbols many ems wide: no room is given up to it.)
    if (static_cast<float>(x1 - x0) > 4.0f * em || static_cast<float>(y1 - y0) > 4.0f * em) return true;
    out.w = x1 - x0 + 2 * spread;
    out.h = y1 - y0 + 2 * spread;
    // The outline filled in some times finer, then the distance to its edge from the middle of each fine pixel,
    // those it crosses by how much of them it covers.
    const int fw = out.w * k_finer, fh = out.h * k_finer;
    const float fine = scale * static_cast<float>(k_finer);
    int fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
    stbtt_GetGlyphBitmapBox(info, index, fine, fine, &fx0, &fy0, &fx1, &fy1);
    const int ox = fx0 - (x0 - spread) * k_finer, oy = fy0 - (y0 - spread) * k_finer;
    std::vector<u8> filled(static_cast<usize>(fw) * static_cast<usize>(fh), 0);
    if (ox >= 0 && oy >= 0 && ox < fw && oy < fh) {
        stbtt_MakeGlyphBitmap(info, filled.data() + static_cast<usize>(oy) * static_cast<usize>(fw) + static_cast<usize>(ox),
                              std::min(fx1 - fx0, fw - ox), std::min(fy1 - fy0, fh - oy), fw, fine, fine, index);
    }
    constexpr float k_none = 1e12f;
    std::vector<float> outside(filled.size()), inside(filled.size());
    for (usize i = 0; i < filled.size(); ++i) {
        const float a = static_cast<float>(filled[i]) / 255.0f;
        const float o = std::max(0.5f - a, 0.0f), n = std::max(a - 0.5f, 0.0f);
        outside[i] = filled[i] == 255 ? 0.0f : filled[i] == 0 ? k_none : o * o;
        inside[i] = filled[i] == 0 ? 0.0f : filled[i] == 255 ? k_none : n * n;
    }
    Transform t;
    for (std::vector<float>* field : {&outside, &inside}) {
        for (int x = 0; x < fw; ++x) t.run(field->data() + x, fh, fw);
        for (int y = 0; y < fh; ++y) t.run(field->data() + static_cast<usize>(y) * static_cast<usize>(fw), fw, 1);
    }
    const auto fine_at = [&](int x, int y) {
        const usize i = static_cast<usize>(y) * static_cast<usize>(fw) + static_cast<usize>(x);
        return std::sqrt(inside[i]) - std::sqrt(outside[i]);
    };
    out.distance.resize(static_cast<usize>(out.w) * static_cast<usize>(out.h));
    const float per_pixel = 128.0f / reach;
    for (int y = 0; y < out.h; ++y) {
        for (int x = 0; x < out.w; ++x) {
            // (Its middle lies between the four fine ones about it.)
            const int fx = x * k_finer + k_finer / 2, fy = y * k_finer + k_finer / 2;
            const float d = 0.25f * (fine_at(fx - 1, fy - 1) + fine_at(fx, fy - 1) + fine_at(fx - 1, fy) + fine_at(fx, fy)) /
                            static_cast<float>(k_finer);
            out.distance[static_cast<usize>(y) * static_cast<usize>(out.w) + static_cast<usize>(x)] =
                static_cast<u8>(std::lround(std::clamp(128.0f + d * per_pixel, 0.0f, 255.0f)));
        }
    }
    out.glyph.empty = false;
    out.glyph.x0 = static_cast<float>(x0 - spread) / detail;
    out.glyph.y0 = static_cast<float>(y0 - spread) / detail;
    out.glyph.x1 = static_cast<float>(x1 + spread) / detail;
    out.glyph.y1 = static_cast<float>(y1 + spread) / detail;
    return true;
}

std::span<const u8> default_font_ttf() { return embedded::default_font(); }

Font::Font() {
    // (Each font's begin apart: one made where another was is not taken for it.)
    static std::atomic<u64> s_made{0};
    m_changes = s_made.fetch_add(1) << 32;
}
Font::~Font() = default;
Font::Font(Font&&) noexcept = default;
Font& Font::operator=(Font&&) noexcept = default;

std::unique_ptr<Font> Font::load_default(std::string& error, const FontDesc& desc) {
    return load(default_font_ttf(), error, desc);
}

std::unique_ptr<Font> Font::load(std::span<const u8> ttf, std::string& error, const FontDesc& desc) {
    error = desc_problem(desc);
    if (!error.empty()) return nullptr;
    if (ttf.size() < 12 || ttf.size() > (64u << 20)) {
        error = "not a font";
        return nullptr;
    }
    std::shared_ptr<const FontFace> face = FontFace::open(std::vector<u8>(ttf.begin(), ttf.end()), 0, error);
    return face != nullptr ? load(std::move(face), error, desc) : nullptr;
}

std::unique_ptr<Font> Font::load(std::shared_ptr<const FontFace> face, std::string& error, const FontDesc& desc) {
    error = desc_problem(desc);
    if (face == nullptr) error = "no font";
    if (!error.empty()) return nullptr;
    const stbtt_fontinfo& info = face->m_data->info;
    std::unique_ptr<Font> font(new Font());
    Font& f = *font;
    f.m_desc = desc;
    f.m_scale = stbtt_ScaleForPixelHeight(&info, desc.pixel_size);
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    f.m_ascent = static_cast<float>(ascent) * f.m_scale;
    f.m_descent = static_cast<float>(-descent) * f.m_scale;
    f.m_line_height = static_cast<float>(ascent - descent + std::max(gap, 0)) * f.m_scale;
    const float to_em = stbtt_ScaleForMappingEmToPixels(&info, 1.0f);
    float em = f.m_scale / to_em;
    if (ascent <= 0 || ascent - descent <= 0 || !std::isfinite(em) || em < 0.25f * desc.pixel_size || em > 2.5f * desc.pixel_size ||
        f.m_line_height > 4.0f * desc.pixel_size || std::fabs(f.m_descent) > 3.0f * em || f.m_ascent > 3.5f * em) {
        // (Its line's height is not its letters': an icon font's, or a broken one's. The usual, by its em.)
        em = 0.85f * desc.pixel_size;
        f.m_scale = em * to_em;
        f.m_ascent = 0.93f * em;
        f.m_descent = 0.25f * em;
        f.m_line_height = f.m_ascent + f.m_descent;
    }

    // Each glyph's distance field (as stb makes it: 128 on the outline, `spread` pixels to 0 or 255).
    struct Made {
        char32_t c = 0;
        int index = 0; // the font's glyph
        Glyph glyph;
        int w = 0, h = 0;
        std::vector<u8> pixels;
    };
    std::vector<Made> made;
    const float per_pixel = 128.0f / static_cast<float>(desc.spread);
    for (const char32_t c : charset()) {
        const int index = stbtt_FindGlyphIndex(&info, static_cast<int>(c));
        if (index == 0 && c != 0x20) continue; // (not in the font)
        Made m;
        m.c = c;
        m.index = index;
        int advance = 0, bearing = 0;
        stbtt_GetGlyphHMetrics(&info, index, &advance, &bearing);
        // (A font with no space: it would be the box of what it has not.)
        m.glyph.advance = index != 0 ? static_cast<float>(advance) * f.m_scale : 0.28f * em;
        int xoff = 0, yoff = 0, bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
        if (index != 0) stbtt_GetGlyphBitmapBox(&info, index, f.m_scale, f.m_scale, &bx0, &by0, &bx1, &by1);
        const float most = 4.0f * em; // (as FontFace::make's)
        MadeGlyph filled;
        if (index == 0 || static_cast<float>(bx1 - bx0) > most || static_cast<float>(by1 - by0) > most) {
            // (nothing to draw)
        } else if (info.cff.size != 0) { // (its curves are cubic, which stb measures no distance to)
            if (face->make(c, em, desc.spread, 1.0f, false, filled) && !filled.glyph.empty) {
                m.glyph = filled.glyph;
                m.w = filled.w;
                m.h = filled.h;
                m.pixels = std::move(filled.distance);
            }
        } else if (unsigned char* pixels = stbtt_GetGlyphSDF(&info, f.m_scale, index, desc.spread, 128, per_pixel, &m.w, &m.h, &xoff, &yoff);
                   pixels != nullptr && m.w > 0 && m.h > 0) {
            m.pixels.assign(pixels, pixels + static_cast<usize>(m.w) * static_cast<usize>(m.h));
            stbtt_FreeSDF(pixels, nullptr);
            m.glyph.empty = false;
            m.glyph.x0 = static_cast<float>(xoff);
            m.glyph.y0 = static_cast<float>(yoff);
            m.glyph.x1 = static_cast<float>(xoff + m.w);
            m.glyph.y1 = static_cast<float>(yoff + m.h);
        } else {
            m.w = m.h = 0;
        }
        made.push_back(std::move(m));
    }
    if (made.empty()) {
        error = "the font has none of the characters";
        return nullptr;
    }

    // Packed: the glyphs with pixels, and the solid block (last).
    std::vector<stbrp_rect> rects;
    for (usize i = 0; i < made.size(); ++i) {
        if (made[i].w == 0) continue;
        stbrp_rect r{};
        r.id = static_cast<int>(i);
        r.w = made[i].w + k_gap;
        r.h = made[i].h + k_gap;
        rects.push_back(r);
    }
    {
        stbrp_rect r{};
        r.id = -1;
        r.w = k_solid + k_gap;
        r.h = k_solid + k_gap;
        rects.push_back(r);
    }
    const int width = static_cast<int>(desc.atlas_width);
    std::vector<stbrp_node> nodes(static_cast<usize>(width));
    stbrp_context packer{};
    stbrp_init_target(&packer, width, static_cast<int>(k_max_height), nodes.data(), static_cast<int>(nodes.size()));
    if (stbrp_pack_rects(&packer, rects.data(), static_cast<int>(rects.size())) == 0) {
        error = "the glyphs do not fit an atlas " + std::to_string(width) + " wide and " +
                std::to_string(k_max_height) + " high";
        return nullptr;
    }
    int used = 0;
    for (const stbrp_rect& r : rects) used = std::max(used, r.y + r.h);
    u32 height = desc.atlas_height;
    while (height < static_cast<u32>(used)) height *= 2;
    height = std::min(height, k_max_height);
    f.m_width = desc.atlas_width;
    f.m_height = height;
    f.add_page(std::vector<u8>(static_cast<usize>(f.m_width) * f.m_height, 0));
    f.m_pages[0].dirty.push_back({0, f.m_height});
    f.m_first_used = f.m_pages[0].used = used;
    const auto put = [&](int x, int y, u8 a) {
        f.m_pages[0].pixels[static_cast<usize>(y) * f.m_width + static_cast<usize>(x)] = a;
    };
    const float iw = 1.0f / static_cast<float>(f.m_width), ih = 1.0f / static_cast<float>(f.m_height);
    for (const stbrp_rect& r : rects) {
        if (r.id < 0) {
            for (int y = 0; y < k_solid; ++y)
                for (int x = 0; x < k_solid; ++x) put(r.x + x, r.y + y, 255);
            f.m_solid_u = (static_cast<float>(r.x) + 0.5f * k_solid) * iw;
            f.m_solid_v = (static_cast<float>(r.y) + 0.5f * k_solid) * ih;
            continue;
        }
        Made& m = made[static_cast<usize>(r.id)];
        for (int y = 0; y < m.h; ++y)
            for (int x = 0; x < m.w; ++x) put(r.x + x, r.y + y, m.pixels[static_cast<usize>(y) * static_cast<usize>(m.w) + static_cast<usize>(x)]);
        m.glyph.u0 = static_cast<float>(r.x) * iw;
        m.glyph.v0 = static_cast<float>(r.y) * ih;
        m.glyph.u1 = static_cast<float>(r.x + m.w) * iw;
        m.glyph.v1 = static_cast<float>(r.y + m.h) * ih;
    }

    f.m_low.assign(k_low, Glyph{});
    std::vector<bool> low_has(k_low, false);
    std::unordered_map<int, std::vector<char32_t>> by_index; // (some glyphs stand for several characters)
    for (const Made& m : made) {
        if (m.c < k_low) {
            f.m_low[m.c] = m.glyph;
            low_has[m.c] = true;
        } else {
            f.m_high[m.c] = m.glyph;
        }
        if (m.index != 0) by_index[m.index].push_back(m.c);
    }
    f.m_count = made.size();
    if (low_has[U'?']) {
        f.m_fallback = f.m_low[U'?'];
    } else { // (a font without one: a box)
        f.m_fallback.empty = false;
        f.m_fallback.advance = 0.55f * em;
        f.m_fallback.x0 = 0.06f * em;
        f.m_fallback.x1 = 0.49f * em;
        f.m_fallback.y0 = -0.7f * em;
        f.m_fallback.u0 = f.m_fallback.u1 = f.m_solid_u;
        f.m_fallback.v0 = f.m_fallback.v1 = f.m_solid_v;
    }
    if (!low_has[0xA0]) { // (a no-break space is a space)
        f.m_low[0xA0] = f.m_low[U' '];
        low_has[0xA0] = true;
    }
    // Nothing held reads as the fallback (a space has no pixels but is held).
    for (char32_t c = 0; c < k_low; ++c) {
        if (!low_has[c]) f.m_low[c] = f.m_fallback;
    }
    f.m_held.assign(low_has.begin(), low_has.end());

    // Kerning: the kern table's pairs between held glyphs, and (GPOS too) Basic Latin's pairs.
    if (const int n = stbtt_GetKerningTableLength(&info); n > 0 && n <= (1 << 20)) {
        std::vector<stbtt_kerningentry> table(static_cast<usize>(n));
        const int got = stbtt_GetKerningTable(&info, table.data(), n);
        for (int i = 0; i < got; ++i) {
            const stbtt_kerningentry& e = table[static_cast<usize>(i)];
            const auto a = by_index.find(e.glyph1), b = by_index.find(e.glyph2);
            if (a == by_index.end() || b == by_index.end() || e.advance == 0) continue;
            for (const char32_t ca : a->second)
                for (const char32_t cb : b->second) f.m_kerning[Font::pair_key(ca, cb)] = static_cast<float>(e.advance) * f.m_scale;
        }
    }
    for (char32_t a = 0x21; a < 0x7F; ++a) {
        if (!low_has[a]) continue;
        for (char32_t b = 0x20; b < 0x7F; ++b) {
            if (!low_has[b] || f.m_kerning.count(Font::pair_key(a, b)) != 0) continue;
            const int k = stbtt_GetCodepointKernAdvance(&info, static_cast<int>(a), static_cast<int>(b));
            if (k != 0) f.m_kerning[Font::pair_key(a, b)] = static_cast<float>(k) * f.m_scale;
        }
    }
    // Characters that share a glyph (a no-break space is a space) share its pairs.
    std::unordered_map<char32_t, int> index_of;
    for (const Made& m : made) index_of[m.c] = m.index;
    std::vector<std::pair<u64, float>> shared;
    for (const auto& [key, k] : f.m_kerning) {
        const auto ia = index_of.find(static_cast<char32_t>(key >> 32));
        const auto ib = index_of.find(static_cast<char32_t>(key & 0xFFFFFFFFu));
        if (ia == index_of.end() || ib == index_of.end()) continue;
        const auto as = by_index.find(ia->second), bs = by_index.find(ib->second);
        if (as == by_index.end() || bs == by_index.end()) continue;
        for (const char32_t ca : as->second)
            for (const char32_t cb : bs->second) shared.emplace_back(Font::pair_key(ca, cb), k);
    }
    for (const auto& [key, k] : shared) f.m_kerning.emplace(key, k);

    f.m_em = em;
    f.m_face = std::move(face);
    f.m_blank.advance = 0.55f * f.m_em;
    f.m_wide_blank.advance = f.m_em;
    return font;
}

const Glyph& Font::glyph(char32_t c) const {
    if (c < k_low && (m_held[c] || !m_growing)) return m_low[c];
    const auto it = m_high.find(c);
    if (it != m_high.end()) return it->second;
    if (!m_growing) return m_fallback;
    const auto more = m_more.find(c);
    if (more != m_more.end()) return more->second;
    if (!may_be_drawn(c) && !(own_use(c) && m_face->has(c))) return m_fallback;
    Stage& stage = m_stage[c];
    if (stage != Stage::shown) {
        if (stage == Stage::later) --m_later_left; // (shown now: before those only noted)
        if (stage != Stage::making) m_wanted.push_back(c);
        stage = Stage::shown;
        ++m_shown_left;
    }
    return is_wide(c) ? m_wide_blank : m_blank;
}

void Font::grow(bool on) {
    m_growing = on;
    if (!on || !m_stage.empty()) return;
    m_stage.resize(0x110000);
    begin_stages();
}

void Font::begin_stages() {
    std::fill(m_stage.begin(), m_stage.end(), Stage::none);
    for (const auto& [c, g] : m_high) m_stage[c] = Stage::settled;
    for (char32_t c = 0; c < k_low; ++c) {
        if (m_held[c]) m_stage[c] = Stage::settled;
    }
}

void Font::want(char32_t c) const {
    if (!m_growing || !(may_be_drawn(c) || own_use(c)) || m_stage[c] != Stage::none || (own_use(c) && !m_face->has(c))) return;
    m_stage[c] = Stage::later;
    m_later.push_back(c);
    ++m_later_left;
}

void Font::take_wanted(std::vector<char32_t>& out, usize most) {
    const usize now = std::min(most, m_wanted.size());
    out.insert(out.end(), m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(now));
    m_wanted.erase(m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(now));
    for (usize left = most - now; left > 0 && m_later_at < m_later.size();) {
        const char32_t c = m_later[m_later_at++];
        if (m_stage[c] != Stage::later) continue; // (shown since: it went before)
        m_stage[c] = Stage::making;
        out.push_back(c);
        --m_later_left;
        --left;
    }
    if (m_later_at == m_later.size()) {
        m_later.clear();
        m_later_at = 0;
    }
}

bool Font::wants_page() const {
    return m_growing && m_pages.size() < k_max_pages && static_cast<u32>(m_pages.back().used) * 2 > m_height;
}

void Font::add_page(std::vector<u8> pixels) {
    if (m_pages.size() >= k_max_pages || pixels.size() != static_cast<usize>(m_width) * m_height) return;
    Page p;
    p.pixels = std::move(pixels);
    m_pages.push_back(std::move(p));
}

bool Font::room_for(int w, int h, u8& page, int& x, int& y, Page::Rows& shelf_rows) {
    const int width = static_cast<int>(m_width), height = static_cast<int>(m_height);
    if (w > width || h > height) return false;
    const auto take = [&](usize i, Page::Shelf& s) {
        page = static_cast<u8>(i);
        x = s.x;
        y = s.y;
        shelf_rows = {static_cast<u32>(s.y), static_cast<u32>(s.y + s.h)};
        s.x += w;
        return true;
    };
    for (usize i = 0;; ++i) {
        if (i == m_pages.size()) {
            if (m_pages.size() >= k_max_pages) break;
            add_page(std::vector<u8>(static_cast<usize>(m_width) * m_height, 0));
        }
        Page& p = m_pages[i];
        // The lowest shelf it fits on without wasting a quarter of it; else a new one.
        Page::Shelf* best = nullptr;
        for (Page::Shelf& s : p.shelves) {
            if (s.h >= h && s.h * 3 <= h * 4 && s.x + w <= width && (best == nullptr || s.h < best->h)) best = &s;
        }
        if (best != nullptr) return take(i, *best);
        const int shelf = std::min((h + 3) / 4 * 4, height - p.used);
        if (shelf >= h) {
            // (Emptied: what was put there before forget_put.)
            std::fill_n(p.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<usize>(p.used) * m_width),
                        static_cast<usize>(shelf) * m_width, u8{0});
            p.shelves.push_back({p.used, shelf, 0});
            p.used += shelf;
            return take(i, p.shelves.back());
        }
    }
    // Full: wherever it fits at all.
    for (usize i = 0; i < m_pages.size(); ++i) {
        for (Page::Shelf& s : m_pages[i].shelves) {
            if (s.h >= h && s.x + w <= width) return take(i, s);
        }
    }
    return false;
}

bool Font::put(const MadeGlyph& made) {
    if (!m_growing || made.c > 0x10FFFF || m_stage[made.c] == Stage::settled) return true;
    const bool was_shown = m_stage[made.c] == Stage::shown;
    if (was_shown) --m_shown_left;
    if (m_stage[made.c] == Stage::later) --m_later_left;
    m_stage[made.c] = Stage::settled;
    Glyph& g = m_more[made.c];
    g = m_fallback;
    g.stand_in = true;
    // Text laid out with the room it was given before: right only if that was its size.
    const auto laid_out_as = [&](float advance, bool kerned) {
        const float room = (is_wide(made.c) ? m_wide_blank : m_blank).advance;
        if (was_shown && (kerned || std::fabs(advance - room) > 0.001f * m_em)) ++m_changes;
    };
    if (!made.found && space_of(made.c) > 0.0f) {
        g = Glyph{};
        g.advance = space_of(made.c) * m_em;
        laid_out_as(g.advance, false);
        return true;
    }
    if (!made.found) {
        ++m_missing;
        laid_out_as(g.advance, false);
        return true;
    }
    if (made.glyph.empty) {
        laid_out_as(made.glyph.advance, !made.kerning.empty());
        g = made.glyph;
        ++m_put;
        return true;
    }
    u8 page = 0;
    int x = 0, y = 0;
    Page::Rows rows;
    if (made.w <= 0 || made.h <= 0 || made.distance.size() != static_cast<usize>(made.w) * static_cast<usize>(made.h) ||
        !room_for(made.w + k_gap, made.h + k_gap, page, x, y, rows)) {
        ++m_no_room;
        laid_out_as(g.advance, false);
        return false;
    }
    Page& p = m_pages[page];
    for (int row = 0; row < made.h; ++row) {
        std::memcpy(p.pixels.data() + static_cast<usize>(y + row) * m_width + static_cast<usize>(x),
                    made.distance.data() + static_cast<usize>(row) * static_cast<usize>(made.w), static_cast<usize>(made.w));
    }
    if (std::none_of(p.dirty.begin(), p.dirty.end(), [&](const Page::Rows& r) { return r.from <= rows.from && r.to >= rows.to; })) {
        p.dirty.push_back(rows);
    }
    laid_out_as(made.glyph.advance, !made.kerning.empty());
    g = made.glyph;
    g.page = page;
    const float iw = 1.0f / static_cast<float>(m_width), ih = 1.0f / static_cast<float>(m_height);
    g.u0 = static_cast<float>(x) * iw;
    g.v0 = static_cast<float>(y) * ih;
    g.u1 = static_cast<float>(x + made.w) * iw;
    g.v1 = static_cast<float>(y + made.h) * ih;
    for (const auto& [key, k] : made.kerning) {
        if (m_kerning.emplace(key, k).second) m_put_kerning.push_back(key);
    }
    ++m_put;
    return true;
}

void Font::forget_put() {
    m_more.clear();
    if (!m_stage.empty()) begin_stages();
    m_wanted.clear();
    m_later.clear();
    m_later_at = m_later_left = m_shown_left = 0;
    ++m_changes;
    m_put = m_missing = m_no_room = 0;
    for (const u64 key : m_put_kerning) m_kerning.erase(key);
    m_put_kerning.clear();
    for (usize i = 0; i < m_pages.size(); ++i) {
        Page& p = m_pages[i];
        // (Its pixels stay, drawn by nothing, until a shelf is begun over them.)
        p.shelves.clear();
        p.used = i == 0 ? m_first_used : 0;
    }
}

bool Font::has(char32_t c) const {
    if (c < k_low && m_held[c]) return true;
    if (m_high.count(c) != 0) return true;
    const auto more = m_more.find(c);
    return more != m_more.end() && !more->second.stand_in;
}

float Font::kerning(char32_t a, char32_t b) const {
    if (m_kerning.empty()) return 0.0f;
    const auto it = m_kerning.find(Font::pair_key(a, b));
    return it != m_kerning.end() ? it->second : 0.0f;
}

} // namespace giant::ui
