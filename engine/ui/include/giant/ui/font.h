// A font for the game UI: its glyphs as signed distance fields in one atlas
// (built once, when it is loaded: never mid-frame), so text is sharp at any
// size from one texture. Loaded from TTF or OTF (TrueType outlines) bytes.
//
// The atlas is R8: the distance (0.5 on the outline, more inside); drawn
// with rhi::UiShade::sdf. It holds the glyphs of Basic Latin, Latin-1,
// Latin Extended-A and a few symbols from the start. A block of it is solid
// (fully inside), for rectangles drawn in the same command.
//
// Every other character (Cyrillic, Greek, Chinese, Japanese, Korean...)
// comes in as text asks for it: a font that grows (`grow`) notes each one
// it is first asked for, a ui::GlyphMaker makes it on the job system from
// the font's own outlines or another font file's, and `put` puts it in the
// atlas' free room, or another page of it. Until then it takes its room and
// shows nothing; one no font has draws as '?', as all do in a font that
// does not grow.
#pragma once

#include "giant/core/types.h"
#include "giant/rhi/rhi.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::ui {

struct Glyph {
    // Where its quad is from the pen on the baseline, at the atlas's pixel
    // size (y down), and where in the atlas (0 to 1).
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
    float advance = 0.0f; // at the atlas's pixel size
    bool empty = true;    // nothing to draw (a space)
    u8 page = 0;          // of the atlas
    bool stand_in = false; // the fallback, for a character no font has or there was no room for
};

// A glyph made on another thread, on its way into a font (Font::put).
struct MadeGlyph {
    char32_t c = 0;
    bool found = false; // no font had it
    Glyph glyph;        // (its places in the atlas not yet known)
    int w = 0, h = 0;
    std::vector<u8> distance; // w * h
    std::vector<std::pair<u64, float>> kerning; // by Font::pair_key
};

// A font file's outlines, only read: by any thread. TTF, OTF or TTC (TrueType or CFF outlines).
class FontFace {
public:
    // `index`: which font of a collection. Null (and `error` set) if it cannot be read. Only for fonts the
    // game ships or the system has: stb_truetype trusts its input (one cut
    // short or with impossible sizes is refused; one with other bytes changed inside may crash it).
    static std::shared_ptr<const FontFace> open(std::vector<u8> bytes, int index, std::string& error);
    static std::shared_ptr<const FontFace> open(std::shared_ptr<const std::vector<u8>> bytes, int index, std::string& error);
    ~FontFace();
    FontFace(const FontFace&) = delete;
    FontFace& operator=(const FontFace&) = delete;

    bool has(char32_t c) const;
    // `c` with an em `em` pixels high, its distance reaching `spread` pixels out (false: the font has it not).
    // `detail`: made as many times finer (dense characters), its sizes as without.
    // `kerned`: its kerning with the letters of its own alphabet too (Greek, Cyrillic).
    bool make(char32_t c, float em, int spread, float detail, bool kerned, MadeGlyph& out) const;

private:
    FontFace();
    friend class Font;
    struct Data;
    std::unique_ptr<Data> m_data;
};

struct FontDesc {
    float pixel_size = 40.0f; // the size the glyphs are made at (text is drawn at any size)
    int spread = 8;           // pixels the distance reaches out from the outline at that size (outlines reach at most this)
    u32 atlas_width = 2048;   // a page's size (a page is higher if what it begins with needs it)
    u32 atlas_height = 2048;
};

class Font {
public:
    ~Font();
    Font(Font&&) noexcept;
    Font& operator=(Font&&) noexcept;
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    // Null (and `error` set) if the bytes are not a font this can read or
    // what it begins with does not fit an atlas 4096 high. Only for fonts the game
    // ships: stb_truetype trusts its input (a malformed file may crash it).
    static std::unique_ptr<Font> load(std::span<const u8> ttf, std::string& error, const FontDesc& desc = {});
    // From an open file (any FontFace: CFF outlines too).
    static std::unique_ptr<Font> load(std::shared_ptr<const FontFace> face, std::string& error, const FontDesc& desc = {});
    // The default font (Roboto Medium), built into the engine.
    static std::unique_ptr<Font> load_default(std::string& error, const FontDesc& desc = {});

    // Its glyph (the fallback's if it has none; one still to come: its room, nothing drawn). One thread's.
    const Glyph& glyph(char32_t c) const;
    bool has(char32_t c) const;

    // Characters it is asked for and does not hold are noted, to be made (a GlyphMaker's).
    void grow(bool on);
    // `c` will be shown later: noted behind those shown now.
    void want(char32_t c) const;
    // The next noted, those shown first: at most `most` more in `out`.
    void take_wanted(std::vector<char32_t>& out, usize most);
    usize wanted() const { return m_wanted.size() + m_later_left; }
    // Characters text was laid out with that are still to come (noted or being made).
    usize shown_to_come() const { return m_shown_left; }
    // One made: into the atlas (or known to be in no font). False: no room left, it draws as the fallback.
    bool put(const MadeGlyph& made);
    // Chinese and Japanese characters are made this much finer than the rest: many thin strokes.
    static constexpr float k_wide_detail = 1.35f;
    // Another page will be needed soon: `pixels` (atlas_width * atlas_height zeros), made on another thread,
    // is it. (With none ready `put` makes one itself, a millisecond of a frame.)
    bool wants_page() const;
    void add_page(std::vector<u8> pixels);
    // All that was put forgotten (another language's fonts): asked for anew as text shows it.
    void forget_put();
    // Characters put, those no font has, and those there was no room for.
    usize put_count() const { return m_put; }
    usize missing_count() const { return m_missing; }
    usize no_room_count() const { return m_no_room; }
    // Raised when characters text was laid out with turned out to have other sizes than the room they had
    // been given: what was laid out is to be laid out anew.
    u64 changes() const {
        u64 all = m_changes;
        for (const auto& [name, font] : m_named) all += font->m_changes;
        return all;
    }
    // Other typefaces text may ask for by name (a screen's titles): whoever holds them keeps them as long as
    // this one is used. One not there is this one.
    void set_named(std::vector<std::pair<std::string, const Font*>> named) {
        m_changes = changes() + 1; // (more than it has ever said, whatever the new ones' are)
        m_named = std::move(named);
    }
    const Font& named(std::string_view name) const {
        for (const auto& [n, font] : m_named) {
            if (n == name) return *font;
        }
        return *this;
    }
    static u64 pair_key(char32_t a, char32_t b) { return (static_cast<u64>(a) << 32) | static_cast<u64>(b); }
    // Its own outlines, and an em's height at the pixel size.
    const std::shared_ptr<const FontFace>& face() const { return m_face; }
    float em() const { return m_em; }
    int reach() const { return m_desc.spread; }
    // How much closer (negative) or further the pen moves between the two, at
    // the pixel size: the font's kern table between the glyphs held, and
    // its GPOS kerning between Basic Latin's.
    float kerning(char32_t a, char32_t b) const;

    float pixel_size() const { return m_desc.pixel_size; }
    // How far the distance reaches out, as a share of the distance's 0 to 1 per pixel at pixel_size.
    float spread() const { return static_cast<float>(m_desc.spread); }
    // At the pixel size: above the baseline, below it (positive), and the line's height.
    float ascent() const { return m_ascent; }
    float descent() const { return m_descent; }
    float line_height() const { return m_line_height; }
    usize glyph_count() const { return m_count; }

    u32 atlas_width() const { return m_width; }
    u32 atlas_height() const { return m_height; }
    // Its pages, one byte a pixel, width * height each; `dirty`: the rows changed since clean() (a new page has
    // none: only the rows glyphs are put in are ever drawn from).
    static constexpr usize k_max_pages = 8;
    struct Page {
        std::vector<u8> pixels;
        struct Rows {
            u32 from = 0, to = 0;
            bool operator==(const Rows&) const = default;
        };
        std::vector<Rows> dirty; // (a few: the shelves written to)
        struct Shelf {
            int y = 0, h = 0, x = 0;
        };
        std::vector<Shelf> shelves;
        int used = 0; // rows
    };
    const std::vector<Page>& pages() const { return m_pages; }
    void clean(usize page) { m_pages[page].dirty.clear(); }
    const std::vector<u8>& atlas() const { return m_pages[0].pixels; } // the first
    // The middle of the solid block (0 to 1).
    float solid_u() const { return m_solid_u; }
    float solid_v() const { return m_solid_v; }

    // The atlas on the GPU, set by whoever uploads it (0: not uploaded; nothing is drawn): its first page, and the others.
    rhi::TextureId texture = 0;
    std::array<rhi::TextureId, k_max_pages> more_textures{}; // by page (the first unused)
    rhi::TextureId page_texture(u8 page) const { return page == 0 ? texture : more_textures[page]; }

private:
    Font();
    FontDesc m_desc;
    std::vector<Glyph> m_low;     // by code point, below 0x180 (the fallback's where not held)
    std::vector<bool> m_held;     // by code point, below 0x180
    std::unordered_map<char32_t, Glyph> m_high;
    // Growing: what was put, what was asked for and is still to come (or never will), in the order noted.
    void begin_stages();
    bool room_for(int w, int h, u8& page, int& x, int& y, Page::Rows& shelf);
    std::shared_ptr<const FontFace> m_face;
    float m_em = 0.0f;
    bool m_growing = false;
    std::unordered_map<char32_t, Glyph> m_more;
    // Of each code point (one that grows): not asked for; noted for later (in m_later); being made, not yet shown;
    // laid out with its room before it came; settled (held, put, or known not to come).
    enum class Stage : u8 { none, later, making, shown, settled };
    mutable std::vector<Stage> m_stage;
    mutable std::vector<char32_t> m_wanted, m_later; // (m_later from m_later_at on: those still at Stage::later)
    mutable usize m_later_left = 0, m_shown_left = 0;
    usize m_later_at = 0;
    u64 m_changes = 0;
    std::vector<std::pair<std::string, const Font*>> m_named;
    Glyph m_blank, m_wide_blank;
    usize m_put = 0, m_missing = 0, m_no_room = 0;
    int m_first_used = 0;       // the first page's rows it began with
    std::vector<u64> m_put_kerning;
    Glyph m_fallback;
    usize m_count = 0;
    float m_ascent = 0.0f, m_descent = 0.0f, m_line_height = 0.0f, m_scale = 0.0f;
    u32 m_width = 0, m_height = 0;
    std::vector<Page> m_pages;
    float m_solid_u = 0.0f, m_solid_v = 0.0f;
    std::unordered_map<u64, float> m_kerning; // the font's kerning table (kern), between the glyphs it holds
};

// Characters as wide as they are high, that a line may break beside (Chinese, Japanese; Korean is wide too
// but breaks at its spaces).
bool is_wide(char32_t c);
bool breaks_beside(char32_t c);
// Nothing to draw and no room to take: joiners, marks of direction, a byte order mark, which look an emoji has.
bool has_no_width(char32_t c);

// The default font's TTF bytes.
std::span<const u8> default_font_ttf();

} // namespace giant::ui
