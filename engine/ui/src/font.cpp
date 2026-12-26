// Fonts: TrueType outlines to signed distance glyphs (stb_truetype), packed
// into one atlas (stb_rect_pack). Both are compiled here, static, apart
// from the copies ImGui compiles for the editor.
#include "giant/ui/font.h"

#include <algorithm>
#include <array>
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

// Text may ask for it to be made: not a control character, a lone surrogate or no character at all.
bool may_be_drawn(char32_t c) {
    return c >= 0xA0 && c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF) && c != 0xFFFD && (c & 0xFFFE) != 0xFFFE &&
           !(c >= 0xE000 && c <= 0xF8FF);
}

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

struct FontFace::Data {
    std::vector<u8> bytes;
    stbtt_fontinfo info{};
};

FontFace::FontFace() : m_data(std::make_unique<Data>()) {}
FontFace::~FontFace() = default;

std::shared_ptr<const FontFace> FontFace::open(std::vector<u8> bytes, int index, std::string& error) {
    error.clear();
    if (bytes.size() < 12 || bytes.size() > (256u << 20)) {
        error = "not a font";
        return nullptr;
    }
    std::shared_ptr<FontFace> face(new FontFace());
    Data& d = *face->m_data;
    d.bytes = std::move(bytes);
    const int offset = stbtt_GetFontOffsetForIndex(d.bytes.data(), std::max(index, 0));
    if (offset < 0 || static_cast<usize>(offset) + 12 > d.bytes.size() || stbtt_InitFont(&d.info, d.bytes.data(), offset) == 0) {
        error = "not a font (TrueType or OpenType)";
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

Font::Font() = default;
Font::~Font() = default;
Font::Font(Font&&) noexcept = default;
Font& Font::operator=(Font&&) noexcept = default;

std::unique_ptr<Font> Font::load_default(std::string& error, const FontDesc& desc) {
    return load(default_font_ttf(), error, desc);
}

std::unique_ptr<Font> Font::load(std::span<const u8> ttf, std::string& error, const FontDesc& desc) {
    error.clear();
    if (!(desc.pixel_size >= 8.0f && desc.pixel_size <= 256.0f) || desc.spread < 1 || desc.spread > 64 ||
        desc.atlas_width < 64 || desc.atlas_width > 8192 || desc.atlas_height < 64 || desc.atlas_height > k_max_height) {
        error = "pixel_size 8 to 256, spread 1 to 64, atlas_width 64 to 8192, atlas_height 64 to 4096";
        return nullptr;
    }
    if (ttf.size() < 12 || ttf.size() > (64u << 20)) {
        error = "not a font";
        return nullptr;
    }
    // stb_truetype reads from where the bytes are: kept for the load only.
    stbtt_fontinfo info{};
    const int offset = stbtt_GetFontOffsetForIndex(ttf.data(), 0);
    if (offset < 0 || stbtt_InitFont(&info, ttf.data(), offset) == 0) {
        error = "not a font (TrueType or OpenType with TrueType outlines)";
        return nullptr;
    }
    std::unique_ptr<Font> font(new Font());
    Font& f = *font;
    f.m_desc = desc;
    f.m_scale = stbtt_ScaleForPixelHeight(&info, desc.pixel_size);
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    f.m_ascent = static_cast<float>(ascent) * f.m_scale;
    f.m_descent = static_cast<float>(-descent) * f.m_scale;
    f.m_line_height = static_cast<float>(ascent - descent + gap) * f.m_scale;

    // Each glyph's distance field (as stb makes it: 128 on the outline, `spread` pixels to 0 or 255).
    struct Made {
        char32_t c = 0;
        int index = 0; // the font's glyph
        Glyph glyph;
        int w = 0, h = 0;
        unsigned char* pixels = nullptr;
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
        m.glyph.advance = static_cast<float>(advance) * f.m_scale;
        int xoff = 0, yoff = 0;
        m.pixels = stbtt_GetGlyphSDF(&info, f.m_scale, index, desc.spread, 128, per_pixel, &m.w, &m.h, &xoff, &yoff);
        if (m.pixels != nullptr && m.w > 0 && m.h > 0) {
            m.glyph.empty = false;
            m.glyph.x0 = static_cast<float>(xoff);
            m.glyph.y0 = static_cast<float>(yoff);
            m.glyph.x1 = static_cast<float>(xoff + m.w);
            m.glyph.y1 = static_cast<float>(yoff + m.h);
        } else {
            m.w = m.h = 0;
        }
        made.push_back(m);
    }
    const auto free_all = [&] {
        for (Made& m : made) {
            if (m.pixels != nullptr) stbtt_FreeSDF(m.pixels, nullptr);
            m.pixels = nullptr;
        }
    };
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
        free_all();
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
    f.add_page();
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
            for (int x = 0; x < m.w; ++x) put(r.x + x, r.y + y, m.pixels[y * m.w + x]);
        m.glyph.u0 = static_cast<float>(r.x) * iw;
        m.glyph.v0 = static_cast<float>(r.y) * ih;
        m.glyph.u1 = static_cast<float>(r.x + m.w) * iw;
        m.glyph.v1 = static_cast<float>(r.y + m.h) * ih;
    }
    free_all();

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
    if (low_has[U'?']) f.m_fallback = f.m_low[U'?'];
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

    f.m_face = FontFace::open(std::vector<u8>(ttf.begin(), ttf.end()), 0, error);
    f.m_em = f.m_scale / stbtt_ScaleForMappingEmToPixels(&info, 1.0f);
    f.m_blank.advance = 0.55f * f.m_em;
    f.m_wide_blank.advance = f.m_em;
    return font;
}

const Glyph& Font::glyph(char32_t c) const {
    if (c < k_low) return m_low[c];
    const auto it = m_high.find(c);
    if (it != m_high.end()) return it->second;
    if (!m_growing || !may_be_drawn(c)) return m_fallback;
    const auto more = m_more.find(c);
    if (more != m_more.end()) return more->second;
    if (m_asked.insert(c).second) m_wanted.push_back(c);
    return is_wide(c) ? m_wide_blank : m_blank;
}

void Font::want(char32_t c) const {
    if (!m_growing || !may_be_drawn(c) || c < k_low || m_high.count(c) != 0) return;
    if (m_asked.insert(c).second) m_later.push_back(c);
}

void Font::take_wanted(std::vector<char32_t>& out, usize most) {
    const usize now = std::min(most, m_wanted.size());
    out.insert(out.end(), m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(now));
    m_wanted.erase(m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(now));
    for (usize left = most - now; left > 0 && m_later_at < m_later.size(); --left) out.push_back(m_later[m_later_at++]);
    if (m_later_at == m_later.size()) {
        m_later.clear();
        m_later_at = 0;
    }
}

void Font::add_page() {
    Page p;
    p.pixels.assign(static_cast<usize>(m_width) * m_height, 0);
    p.dirty.push_back({0, m_height}); // (all of it: its texture is new)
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
            add_page();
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

void Font::make_room(usize more) {
    const float side = (m_em + 2.0f * static_cast<float>(m_desc.spread)) * k_wide_detail;
    const float per_page = 0.85f * static_cast<float>(m_width) * static_cast<float>(m_height) / (side * side);
    const usize pages = static_cast<usize>(std::ceil(static_cast<float>(m_put + more + 400) / per_page));
    while (m_pages.size() < std::min(pages, k_max_pages)) add_page();
}

bool Font::put(const MadeGlyph& made) {
    if (made.c < k_low || m_high.count(made.c) != 0) return true;
    m_asked.insert(made.c);
    Glyph& g = m_more[made.c];
    g = m_fallback;
    if (!made.found) {
        ++m_missing;
        return true;
    }
    if (made.glyph.empty) {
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
    m_asked.clear();
    m_wanted.clear();
    m_later.clear();
    m_later_at = 0;
    m_put = m_missing = m_no_room = 0;
    for (const u64 key : m_put_kerning) m_kerning.erase(key);
    m_put_kerning.clear();
    for (usize i = 0; i < m_pages.size(); ++i) {
        Page& p = m_pages[i];
        const int keep = i == 0 ? m_first_used : 0;
        if (p.used <= keep) continue;
        // (Emptied: what is put where a wider one was has nothing beside it.)
        std::fill(p.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<usize>(keep) * m_width),
                  p.pixels.begin() + static_cast<std::ptrdiff_t>(static_cast<usize>(p.used) * m_width), u8{0});
        const Page::Rows emptied{static_cast<u32>(keep), static_cast<u32>(p.used)};
        std::erase_if(p.dirty, [&](const Page::Rows& r) { return r.from >= emptied.from && r.to <= emptied.to; });
        p.dirty.push_back(emptied);
        p.shelves.clear();
        p.used = keep;
    }
}

bool Font::has(char32_t c) const {
    if (c < k_low) return m_held[c];
    if (m_high.count(c) != 0) return true;
    const auto more = m_more.find(c); // (not one that draws as the fallback)
    return more != m_more.end() && !(more->second.u0 == m_fallback.u0 && more->second.v0 == m_fallback.v0 && !more->second.empty);
}

float Font::kerning(char32_t a, char32_t b) const {
    if (m_kerning.empty()) return 0.0f;
    const auto it = m_kerning.find(Font::pair_key(a, b));
    return it != m_kerning.end() ? it->second : 0.0f;
}

} // namespace giant::ui
