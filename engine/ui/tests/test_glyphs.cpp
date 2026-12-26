// Fonts that grow: characters made on the job system from this font or another file, the atlas'
// pages, and lines broken between Chinese and Japanese characters. The other font is a file made here:
// a box of its own size for each character it has.
#include "giant/ui/canvas.h"
#include "giant/ui/glyph_maker.h"
#include "giant/ui/screen.h"

#include "giant/core/text.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>

using namespace giant;
using namespace giant::ui;

namespace {

std::string utf8(char32_t c) {
    std::string s;
    const auto b = [&](u32 v) { s.push_back(static_cast<char>(static_cast<u8>(v))); };
    if (c < 0x80) {
        b(c);
    } else if (c < 0x800) {
        b(0xC0 | (c >> 6)), b(0x80 | (c & 63));
    } else if (c < 0x10000) {
        b(0xE0 | (c >> 12)), b(0x80 | ((c >> 6) & 63)), b(0x80 | (c & 63));
    } else {
        b(0xF0 | (c >> 18)), b(0x80 | ((c >> 12) & 63)), b(0x80 | ((c >> 6) & 63)), b(0x80 | (c & 63));
    }
    return s;
}

// A TrueType font of 1000 units an em with a box for each character from `first` on: 300 to 900 units wide and high.
std::vector<u8> box_font(char32_t first, u32 count) {
    std::vector<u8> glyf, loca, hmtx, cmap, head(54, 0), hhea(36, 0), maxp(6, 0);
    const auto u16_to = [](std::vector<u8>& v, int x) { v.push_back(static_cast<u8>((x >> 8) & 255)), v.push_back(static_cast<u8>(x & 255)); };
    const auto u32_to = [&](std::vector<u8>& v, u32 x) { u16_to(v, static_cast<int>(x >> 16)), u16_to(v, static_cast<int>(x & 0xFFFF)); };
    u32_to(loca, 0);
    u32_to(loca, 0); // (glyph 0: nothing)
    u16_to(hmtx, 500), u16_to(hmtx, 0);
    for (u32 i = 0; i < count; ++i) {
        const int w = 300 + static_cast<int>(i * 37 % 600), h = 300 + static_cast<int>(i * 101 % 600);
        for (const int v : {1, 50, 0, 50 + w, h, 3, 0}) u16_to(glyf, v); // one contour, its box, its last point, no instructions
        for (int p = 0; p < 4; ++p) glyf.push_back(1);                   // on the outline, two bytes a step
        for (const int dx : {50, 0, w, 0}) u16_to(glyf, dx);
        for (const int dy : {0, h, 0, -h}) u16_to(glyf, dy);
        while (glyf.size() % 4 != 0) glyf.push_back(0);
        u32_to(loca, static_cast<u32>(glyf.size()));
        u16_to(hmtx, w + 100), u16_to(hmtx, 50);
    }
    for (const int v : {0, 1, 3, 10}) u16_to(cmap, v); // one table: Windows, every character
    u32_to(cmap, 12);
    u16_to(cmap, 12), u16_to(cmap, 0);
    for (const u32 v : {28u, 0u, 1u, static_cast<u32>(first), static_cast<u32>(first) + count - 1, 1u}) u32_to(cmap, v);
    head[18] = 1000 >> 8, head[19] = 1000 & 255, head[51] = 1; // (long places)
    hhea[4] = 800 >> 8, hhea[5] = 800 & 255, hhea[6] = 0xFF, hhea[7] = 0x38; // 800 up, 200 down
    hhea[34] = static_cast<u8>((count + 1) >> 8), hhea[35] = static_cast<u8>((count + 1) & 255);
    maxp[4] = hhea[34], maxp[5] = hhea[35];
    std::vector<u8> out;
    const std::pair<const char*, const std::vector<u8>*> tables[] = {{"cmap", &cmap}, {"glyf", &glyf}, {"head", &head}, {"hhea", &hhea},
                                                                    {"hmtx", &hmtx}, {"loca", &loca}, {"maxp", &maxp}};
    u32_to(out, 0x00010000);
    for (const int v : {7, 0, 0, 0}) u16_to(out, v);
    u32 at = 12 + 7 * 16;
    for (const auto& [name, t] : tables) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(name[i]));
        for (const u32 v : {0u, at, static_cast<u32>(t->size())}) u32_to(out, v);
        at += static_cast<u32>((t->size() + 3) / 4 * 4);
    }
    for (const auto& [name, t] : tables) {
        out.insert(out.end(), t->begin(), t->end());
        while (out.size() % 4 != 0) out.push_back(0);
    }
    return out;
}

std::string font_file(const char* name, const std::vector<u8>& bytes) {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path_to_utf8(path);
}

std::unique_ptr<Font> new_font(const FontDesc& desc = {}) {
    std::string error;
    auto f = Font::load_default(error, desc);
    GIANT_CHECK(f != nullptr);
    f->texture = 1;
    for (usize i = 1; i < Font::k_max_pages; ++i) f->more_textures[i] = i + 1;
    return f;
}

// Frames until nothing is being made.
int settle(GlyphMaker& maker, Font& font) {
    int frames = 0;
    for (; maker.busy(font) && frames < 200000; ++frames) {
        maker.update(font);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    GIANT_CHECK(!maker.busy(font));
    return frames;
}

// The atlas as a GPU would hold it: only what is said to have changed copied.
struct Copy {
    std::vector<std::vector<u8>> pages;
    void take(Font& font) {
        for (usize i = 0; i < font.pages().size(); ++i) {
            const Font::Page& p = font.pages()[i];
            if (i == pages.size()) pages.push_back(p.pixels);
            for (const Font::Page::Rows& r : p.dirty) {
                GIANT_CHECK(r.from < r.to && r.to <= font.atlas_height());
                std::copy(p.pixels.begin() + static_cast<std::ptrdiff_t>(usize{r.from} * font.atlas_width()),
                          p.pixels.begin() + static_cast<std::ptrdiff_t>(usize{r.to} * font.atlas_width()),
                          pages[i].begin() + static_cast<std::ptrdiff_t>(usize{r.from} * font.atlas_width()));
            }
            font.clean(i);
        }
    }
    bool same(const Font& font) const {
        for (usize i = 0; i < font.pages().size(); ++i)
            if (i >= pages.size() || pages[i] != font.pages()[i].pixels) return false;
        return true;
    }
};

} // namespace

GIANT_TEST("ui glyphs: made from the outline filled in, as near its edge as the font's own") {
    const std::unique_ptr<Font> font = new_font();
    int worst = 0;
    double sum = 0.0;
    usize count = 0;
    for (const char32_t c : std::u32string_view(U"AQgj&@8%Wßéøſ€")) {
        if (!font->has(c)) continue;
        MadeGlyph made;
        GIANT_CHECK(font->face()->make(c, font->em(), font->reach(), 1.0f, false, made) && made.found && !made.glyph.empty);
        const Glyph& own = font->glyph(c);
        GIANT_CHECK(std::fabs(made.glyph.advance - own.advance) < 1e-3f && made.glyph.x0 == own.x0 && made.glyph.y0 == own.y0 &&
                    made.glyph.x1 == own.x1 && made.glyph.y1 == own.y1);
        const usize u = static_cast<usize>(std::lround(own.u0 * static_cast<float>(font->atlas_width())));
        const usize v = static_cast<usize>(std::lround(own.v0 * static_cast<float>(font->atlas_height())));
        for (usize y = 0; y < static_cast<usize>(made.h); ++y) {
            for (usize x = 0; x < static_cast<usize>(made.w); ++x) {
                const int a = font->atlas()[(v + y) * font->atlas_width() + u + x], b = made.distance[y * static_cast<usize>(made.w) + x];
                if (std::abs(a - 128) > 24) continue; // (a pixel and a half of the edge: what is seen)
                worst = std::max(worst, std::abs(a - b));
                sum += std::abs(a - b);
                ++count;
            }
        }
    }
    std::printf("    by the edge %.2f of 255 apart, %d at most (16 are a pixel)\n", sum / static_cast<double>(count), worst);
    GIANT_CHECK(count > 1000 && sum / static_cast<double>(count) < 1.5 && worst <= 10);
}

GIANT_TEST("ui glyphs: Russian and Greek from the font itself, Chinese from another file; blank until made; '?' where no font has it") {
    const std::unique_ptr<Font> font = new_font();
    const float q = font->glyph(U'?').advance;
    GIANT_CHECK(font->glyph(U'Ж').advance == q && font->wanted() == 0); // (one that does not grow: as ever)
    const std::string boxes = font_file("giant_test_boxes.ttf", box_font(0x4E00, 10000));
    JobSystem jobs(2);
    GlyphMaker maker(jobs);
    maker.set_files(*font, {{"/nowhere/none.ttf", 0}, {boxes, 0}});
    TextStyle style;
    const std::string text = "Привет, Κόσμε 中文\xF0\x9F\xA6\x84";
    const Vec2 before = measure(*font, text, style);
    GIANT_CHECK(before.x > 0.0f && font->wanted() == 6 + 5 + 2 + 1);
    (void)measure(*font, text, style); // (noted once)
    GIANT_CHECK(font->wanted() == 14 && font->glyph(U'中').empty && !font->has(U'中') && font->glyph(U'中').advance == font->em());
    settle(maker, *font);
    GIANT_CHECK(font->put_count() == 13 && font->missing_count() == 1 && font->no_room_count() == 0);
    for (const char32_t c : std::u32string_view(U"ПриветΚόσμε中文")) GIANT_CHECK(font->has(c) && !font->glyph(c).empty);
    GIANT_CHECK(!font->has(U'🦄') && font->glyph(U'🦄').advance == q && font->wanted() == 0);
    // 中 is the box of its place in the file: 300 + 45 * 37 % 600 units wide.
    const Glyph& g = font->glyph(U'中');
    const float unit = font->em() / 1000.0f, w = static_cast<float>(300 + 45 * 37 % 600);
    GIANT_CHECK(std::fabs(g.advance - (w + 100.0f) * unit) < 0.01f);
    GIANT_CHECK(std::fabs((g.x1 - g.x0) - (w * unit + 2.0f * static_cast<float>(font->reach()))) < 2.5f);
    // Its middle inside, its corner outside.
    const auto at = [&](float u, float v) {
        return font->pages()[g.page].pixels[static_cast<usize>(v * static_cast<float>(font->atlas_height())) * font->atlas_width() +
                                            static_cast<usize>(u * static_cast<float>(font->atlas_width()))];
    };
    GIANT_CHECK(at(0.5f * (g.u0 + g.u1), 0.5f * (g.v0 + g.v1)) > 200 && at(g.u0 + 1e-4f, g.v0 + 1e-4f) < 20);
    // Russian is kerned as Latin is.
    GIANT_CHECK(font->has(U'т'));
    MadeGlyph te;
    GIANT_CHECK(font->face()->make(U'Т', font->em(), font->reach(), 1.0f, true, te) && !te.kerning.empty());
    // Drawn: one command for text on one page.
    Canvas canvas;
    canvas.begin(800, 200, *font);
    canvas.text({10, 10}, "Привет 中文 abc", style);
    GIANT_CHECK(canvas.commands() == 1 && canvas.vertices() == 11 * 4);
    // Another list of files: forgotten, and made anew as it is shown.
    maker.set_files(*font, {{boxes, 0}});
    GIANT_CHECK(font->put_count() == 0 && !font->has(U'Ж') && !font->has(U'中') && font->has(U'A') && font->pages()[0].shelves.empty());
    maker.set_files(*font, {{boxes, 0}}); // (the same: nothing)
    (void)measure(*font, text, style);
    settle(maker, *font);
    GIANT_CHECK(font->put_count() == 13 && font->has(U'中'));
    // What has no width is no '?': a joiner, a direction mark, an emoji's look.
    GIANT_CHECK(measure(*font, "a\u200D\u200E\uFEFF\uFE0Fb", style).x == measure(*font, "ab", style).x);
    std::filesystem::remove(path_from_utf8(boxes));
}

GIANT_TEST("ui glyphs stress: thousands over the pages, none over another; full; forgotten and changed while being made; garbage") {
    const std::string boxes = font_file("giant_test_boxes2.ttf", box_font(0x4E00, 20000));
    const std::string others = font_file("giant_test_boxes3.ttf", box_font(0x4DFF, 20000));
    const std::unique_ptr<Font> font = new_font();
    JobSystem jobs(3);
    Copy gpu;
    {
        GlyphMaker maker(jobs);
        maker.set_files(*font, {{boxes, 0}});
        std::mt19937 random(7);
        std::string text;
#ifdef NDEBUG
        constexpr u32 k_many = 3000, k_past = 1500;
#else
        constexpr u32 k_many = 900, k_past = 1500; // (the sanitizers' builds are many times slower)
#endif
        for (u32 i = 0; i < k_many; ++i) text += utf8(0x4E00 + static_cast<u32>(random() % 20000));
        GlyphMaker::want(*font, text);
        const usize asked = font->wanted();
        // One shown now is made before all those that will be, one of them too: the last asked for.
        (void)font->glyph(U'Ж');
        usize last = text.size() - 3;
        const char32_t shown = next_code_point(text, last);
        (void)font->glyph(shown);
        GIANT_CHECK(font->wanted() == asked + 1 && font->shown_to_come() == 2);
        {
            // (Among the first handed to be made: told by what is taken, not by which worker is done first.)
            const std::unique_ptr<Font> like = new_font();
            GlyphMaker same(jobs);
            same.set_files(*like, {{boxes, 0}});
            GlyphMaker::want(*like, text);
            (void)like->glyph(U'Ж');
            (void)like->glyph(shown);
            std::vector<char32_t> first;
            like->take_wanted(first, 2);
            std::sort(first.begin(), first.end());
            GIANT_CHECK(first.size() == 2 && first[0] == U'Ж' && first[1] == shown && like->shown_to_come() == 2);
        }
        double worst = 0.0;
        int frames = 0;
        for (; maker.busy(*font) && frames < 200000; ++frames) {
            const giant::test::Work from;
            maker.update(*font);
            worst = std::max(worst, from.ms());
            gpu.take(*font);
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
        std::printf("    %zu glyphs on %zu pages in %d frames, a frame at most %.2f ms\n", font->put_count(), font->pages().size(), frames, worst);
        GIANT_CHECK(font->put_count() == asked + 1 && font->missing_count() == 0 && font->no_room_count() == 0);
        GIANT_CHECK(font->shown_to_come() == 0 && font->has(U'Ж') && font->has(shown));
        GIANT_CHECK(gpu.same(*font));
        // None over another, all within their page.
        const auto apart = [&] {
            std::vector<std::vector<u8>> taken(font->pages().size(), std::vector<u8>(usize{font->atlas_width()} * font->atlas_height(), 0));
            bool ok = true;
            for (char32_t c = 0x400; c < 0x4E00 + 20000; ++c) {
                if (c == 0x530) c = 0x4E00;
                if (!font->has(c)) continue;
                const Glyph& g = font->glyph(c);
                const auto px = [](float u, u32 n) { return static_cast<int>(std::lround(u * static_cast<float>(n))); };
                const int x0 = px(g.u0, font->atlas_width()), x1 = px(g.u1, font->atlas_width());
                const int y0 = px(g.v0, font->atlas_height()), y1 = px(g.v1, font->atlas_height());
                ok = ok && x0 >= 0 && y0 >= 0 && x1 < static_cast<int>(font->atlas_width()) && y1 <= static_cast<int>(font->atlas_height()) && x1 > x0;
                for (int y = y0; ok && y < y1; ++y) {
                    for (int x = x0; x < x1; ++x) {
                        u8& t = taken[g.page][static_cast<usize>(y) * font->atlas_width() + static_cast<usize>(x)];
                        ok = ok && t == 0;
                        t = 1;
                    }
                }
            }
            return ok;
        };
        GIANT_CHECK(apart());
        // Another font in the middle of it, again and again: only its glyphs stand after.
        for (int i = 0; i < 40; ++i) {
            maker.set_files(*font, {{i % 2 == 0 ? others : boxes, 0}});
            GlyphMaker::want(*font, std::string_view(text).substr(0, 300));
            for (int k = 0; k < i % 5; ++k) {
                maker.update(*font);
                gpu.take(*font);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
        maker.set_files(*font, {{others, 0}});
        (void)font->glyph(U'中');
        settle(maker, *font);
        gpu.take(*font);
        GIANT_CHECK(gpu.same(*font) && apart());
        GIANT_CHECK(std::fabs(font->glyph(U'中').advance - static_cast<float>(400 + 46 * 37 % 600) * font->em() / 1000.0f) < 0.01f);
        // More than there is room for (small pages): the rest draw as '?', nothing is lost or drawn over.
        FontDesc small;
        small.atlas_width = small.atlas_height = 512;
        const std::unique_ptr<Font> full = new_font(small);
        maker.set_files(*full, {{boxes, 0}});
        Copy held;
        for (char32_t c = 0x4E00; c < 0x4E00 + k_past; ++c) full->want(c);
        for (frames = 0; maker.busy(*full) && frames < 200000; ++frames) {
            maker.update(*full);
            held.take(*full);
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
        GIANT_CHECK(full->no_room_count() >= 200 && full->pages().size() == Font::k_max_pages && full->put_count() > 400 &&
                    full->put_count() + full->no_room_count() == k_past && held.same(*full));
        GIANT_CHECK(full->glyph(0x4E00 + k_past - 1).advance == full->glyph(U'?').advance && full->wanted() == 0);
        maker.set_files(*font, {{others, 0}});
        // Bytes that are no text ask for nothing that breaks it.
        std::string garbage;
        for (int i = 0; i < 20000; ++i) garbage.push_back(static_cast<char>(static_cast<u8>(random() & 255)));
        GlyphMaker::want(*font, garbage);
        (void)measure(*font, garbage, TextStyle{});
        for (int i = 0; i < 20; ++i) maker.update(*font);
        // (Ended with some still being made.)
    }
    std::filesystem::remove(path_from_utf8(boxes));
    std::filesystem::remove(path_from_utf8(others));
}

GIANT_TEST("ui glyphs: a screen laid out before its letters came is laid out again once they have; text over many pages is a few commands") {
    const std::string boxes = font_file("giant_test_boxes4.ttf", box_font(0x4E00, 6000));
    JobSystem jobs(2);
    const std::unique_ptr<Font> font = new_font();
    GlyphMaker maker(jobs);
    maker.set_files(*font, {{boxes, 0}});
    const std::string_view json = R"({"type": "panel", "stretch": [true, true], "children": [
        {"type": "button", "id": "a", "text": "Широкоформатный", "padding": 8}, {"type": "text", "id": "b", "text": "文字 тест"}]})";
    std::string error;
    Values values;
    const auto widths = [&](Screen& s) {
        s.lay_out(*font, values, {1280, 720}, 1.0f);
        return std::pair{s.find("a")->rect.w, s.find("b")->rect.w};
    };
    const std::unique_ptr<Screen> early = Screen::load(json, error);
    GIANT_CHECK(early != nullptr);
    if (early == nullptr) return;
    const auto before = widths(*early);
    settle(maker, *font);
    const std::unique_ptr<Screen> late = Screen::load(json, error);
    GIANT_CHECK(widths(*late) != before && widths(*early) == widths(*late));
    // (Settled, nothing raises it: a screen is not laid out for letters it does not show.)
    const u64 changes = font->changes();
    GlyphMaker::want(*font, "Ωμέγα 漢");
    settle(maker, *font);
    GIANT_CHECK(font->has(U'Ω') && font->changes() == changes);
    // One line with characters of all the pages, a shadow under it.
    FontDesc small;
    small.atlas_width = small.atlas_height = 512;
    const std::unique_ptr<Font> paged = new_font(small);
    maker.set_files(*paged, {{boxes, 0}});
    std::string all, line;
    for (u32 i = 0; i < 700; ++i) all += utf8(0x4E00 + i);
    GlyphMaker::want(*paged, all);
    settle(maker, *paged);
    GIANT_CHECK(paged->pages().size() >= 5 && paged->no_room_count() == 0);
    for (u32 i = 0; i < 700; ++i) line += utf8(0x4E00 + i * 263 % 700);
    paged->texture = 1;
    for (usize i = 1; i < Font::k_max_pages; ++i) paged->more_textures[i] = 1 + i;
    Canvas canvas;
    canvas.begin(4000, 4000, *paged);
    TextStyle style;
    style.shadow = 2.0f;
    canvas.text({0, 0}, line, style);
    GIANT_CHECK(canvas.commands() <= 2 * paged->pages().size() && canvas.vertices() == 700 * 4 * 2);
    std::filesystem::remove(path_from_utf8(boxes));
}

GIANT_TEST("ui glyphs: a typeface asked for by name; what it has not, the letters of the alphabet too, from the fonts behind it") {
    // A font of boxes for Chinese alone: its Latin comes from the engine's.
    std::string error;
    const std::shared_ptr<const FontFace> only = FontFace::open(box_font(0x4E00, 50), 0, error);
    GIANT_CHECK(only != nullptr);
    const std::unique_ptr<Font> title = Font::load(only, error, {});
    const std::unique_ptr<Font> text = new_font();
    GIANT_CHECK(title != nullptr);
    if (title == nullptr) return;
    JobSystem jobs(2);
    GlyphMaker maker(jobs);
    maker.set_files(*title, {}, {title->face(), text->face()}); // (its own is not tried twice)
    text->set_named({{"title", title.get()}});
    GIANT_CHECK(&text->named("title") == title.get() && &text->named("x") == text.get() && &text->named("") == text.get());
    Values values;
    const std::unique_ptr<Screen> screen = Screen::load(R"({"type": "panel", "children": [{"type": "text", "id": "t", "text": "Abé 一", "font": "title", "font_size": 40}]})", error);
    GIANT_CHECK(screen != nullptr);
    if (screen == nullptr) return;
    screen->lay_out(*text, values, {1280, 720}, 1.0f);
    settle(maker, *title);
    screen->lay_out(*text, values, {1280, 720}, 1.0f);
    for (const char32_t c : std::u32string_view(U"Abé一")) GIANT_CHECK(title->has(c) && !title->glyph(c).empty);
    TextStyle style;
    style.size = 40.0f;
    GIANT_CHECK(std::fabs(screen->find("t")->rect.w - measure(*title, "Abé 一", style).x) < 0.01f);
    // (The same letters, by the em.)
    GIANT_CHECK(std::fabs(title->glyph(U'A').advance / title->em() - text->glyph(U'A').advance / text->em()) < 0.01f);
    const u64 before = text->changes();
    text->set_named({});
    GIANT_CHECK(text->changes() > before && &text->named("title") == text.get());
}

GIANT_TEST("ui glyphs: odd fonts: icons only, no space nor '?', heights and units that make no sense") {
    std::string error;
    // Icons where a font keeps its own: its own drawn, never looked for in another.
    const std::unique_ptr<Font> icons = Font::load(FontFace::open(box_font(0xF000, 40), 0, error), error, {});
    const std::unique_ptr<Font> text = new_font();
    GIANT_CHECK(icons != nullptr);
    if (icons == nullptr) return;
    JobSystem jobs(2);
    GlyphMaker maker(jobs), texts(jobs);
    maker.set_files(*icons, {}, {text->face()});
    texts.set_files(*text, {}, {icons->face()});
    TextStyle style;
    const std::string line = "a b " + utf8(0xF005) + utf8(0xF500);
    for (int i = 0; i < 2; ++i) {
        (void)measure(*icons, line, style);
        (void)measure(*text, line, style);
        settle(maker, *icons);
        settle(texts, *text);
    }
    GIANT_CHECK(icons->has(U'\uF005') && !icons->glyph(U'\uF005').empty && !icons->has(U'\uF500') && icons->has(U'a') && !text->has(U'\uF005'));
    // No space and no '?' of its own: a blank, and a box for what no font has. A no-break space is a space, others blank too.
    const Glyph &space = icons->glyph(U' '), &none = icons->glyph(U'\uF500');
    GIANT_CHECK(space.empty && space.advance > 0.2f * icons->em() && space.advance < 0.4f * icons->em() && icons->glyph(0xA0).advance == space.advance);
    GIANT_CHECK(!none.empty && none.advance > 0.0f && none.u0 == icons->solid_u());
    for (const char32_t c : {U'\u202F', U'\u2007', U'\u3000'}) (void)icons->glyph(c);
    settle(maker, *icons);
    for (const char32_t c : {U'\u202F', U'\u2007', U'\u3000'}) GIANT_CHECK(icons->glyph(c).empty && icons->glyph(c).advance > 0.0f);
    // A line's height of any two numbers: its letters are drawn at a size by its em; no units: refused.
    const auto table = [](std::vector<u8>& bytes, const char* tag) {
        for (usize at = 12; at + 16 <= bytes.size(); at += 16) {
            if (std::memcmp(bytes.data() + at, tag, 4) == 0) {
                return (usize{bytes[at + 8]} << 24) | (usize{bytes[at + 9]} << 16) | (usize{bytes[at + 10]} << 8) | usize{bytes[at + 11]};
            }
        }
        return usize{0};
    };
    const auto put16 = [](std::vector<u8>& bytes, usize at, int v) {
        bytes[at] = static_cast<u8>((v >> 8) & 255);
        bytes[at + 1] = static_cast<u8>(v & 255);
    };
    const std::span<const u8> whole = default_font_ttf();
    for (const auto& [up, down] : {std::pair{20, 0}, {1, 0}, {-1000, 500}, {0, 0}, {30000, -30000}, {32767, 32767}, {-100, -1500}, {8000, 6000}, {32767, 30000}}) {
        std::vector<u8> bytes(whole.begin(), whole.end());
        const usize hhea = table(bytes, "hhea");
        put16(bytes, hhea + 4, up);
        put16(bytes, hhea + 6, down);
        put16(bytes, hhea + 8, up == 20 ? -32768 : 0); // (the gap between lines)
        const std::unique_ptr<Font> odd = Font::load(FontFace::open(std::move(bytes), 0, error), error, {});
        GIANT_CHECK(odd != nullptr && odd->em() > 20.0f && odd->em() < 60.0f && odd->line_height() > 20.0f && odd->line_height() < 80.0f && odd->ascent() > 0.0f &&
                    odd->glyph(U'H').advance > 10.0f);
    }
    for (const int units : {0, 1, 15, 40000}) {
        std::vector<u8> bytes(whole.begin(), whole.end());
        put16(bytes, table(bytes, "head") + 18, units);
        GIANT_CHECK(FontFace::open(std::move(bytes), 0, error) == nullptr && !error.empty());
    }
}

GIANT_TEST("ui glyphs: a font file cut short anywhere is refused or drawn, never read past its end") {
    const std::span<const u8> whole = default_font_ttf();
    int refused = 0;
    for (usize i = 0; i < 60; ++i) {
        const usize n = i < 20 ? i : whole.size() * i / 60;
        std::string error;
        const std::shared_ptr<const FontFace> face = FontFace::open(std::vector<u8>(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n)), 0, error);
        MadeGlyph made;
        if (face == nullptr) ++refused;
        else for (const char32_t c : std::u32string_view(U"AЖώ")) (void)face->make(c, 40.0f, 8, 1.0f, true, made);
    }
    GIANT_CHECK(refused >= 55);
    // A collection cut inside its own header, before it says where the font asked for is.
    std::vector<u8> several = {'t', 't', 'c', 'f', 0, 1, 0, 0, 0, 0, 0, 10, 0, 0, 0, 40, 0, 0, 0, 40};
    for (usize n = 0; n <= several.size(); ++n) {
        for (const int index : {0, 1, 3, 2000000000}) {
            std::string error;
            GIANT_CHECK(FontFace::open(std::vector<u8>(several.begin(), several.begin() + static_cast<std::ptrdiff_t>(n)), index, error) == nullptr);
        }
    }
}

GIANT_TEST("ui text: Chinese and Japanese lines broken between characters, not before what closes nor after what opens") {
    const std::unique_ptr<Font> font = new_font();
    JobSystem jobs(1);
    GlyphMaker maker(jobs);
    maker.set_files(*font, {});
    TextStyle style;
    style.size = 40.0f;
    // (Each still to come: an em wide. The canvas' lines read back by its quads would be of glyphs: measured instead.)
    const float em = font->em();
    const auto lines = [&](std::string_view text, float ems, bool within = true) {
        style.wrap = (ems + 0.01f) * em;
        const float one = measure(*font, "x", style).y, size = measure(*font, text, style).y;
        const float step = font->line_height();
        GIANT_CHECK(!within || measure(*font, text, style).x <= style.wrap);
        return static_cast<int>(std::lround((size - one) / step)) + 1;
    };
    GIANT_CHECK(lines("一二三四五六七八九十", 5.0f) == 2);
    GIANT_CHECK(lines("一二三四五六七八九十", 4.0f) == 3);
    GIANT_CHECK(lines("一二三四五。", 5.0f) == 2 && lines("一二三四。", 5.0f) == 1);
    // The full stop takes the character before it along: 四 / 五。
    GIANT_CHECK(lines("一二三四五。六七八九十", 5.0f) == 3); // 一二三四 五。六七八 九十
    GIANT_CHECK(lines("一二三四「五六」", 5.0f) == 2);       // 一二三四 「五六」
    GIANT_CHECK(lines("「「「「「「「「", 3.0f) == 3);       // (nothing but what opens: broken where it must)
    // Kept together by a no-break space or a joiner; parted by a space of no width, in any script.
    GIANT_CHECK(lines("一二三四\u2060五", 4.0f) == 2 && lines("一二三\u2060四五", 3.0f) == 2 && lines("一二三四五六", 3.0f) == 2);
    GIANT_CHECK(lines("一二\u2060三\u2060四五", 3.0f) == 3); // 一 二三四 五
    style.wrap = 5.0f * em;
    const float parted = measure(*font, "aaaaaa\u200Bbbbbbb", style).x, whole = measure(*font, "aaaaaabbbbbb", style).x;
    GIANT_CHECK(std::fabs(parted - std::max(measure(*font, "aaaaaa", style).x, measure(*font, "bbbbbb", style).x)) < 0.01f && whole > parted);
    // (A line that begins with one of no width, its letter wider than the wrap: no empty line before it.)
    GIANT_CHECK(lines("一 \u200B二", 0.5f, false) == 2 && lines("一 二", 0.5f, false) == 2);
    // Latin words among them whole; Korean at its spaces only.
    GIANT_CHECK(lines("一二三four五", 4.0f) == 2);
    GIANT_CHECK(lines("가나다 라마바", 5.0f) == 2);
    // Any text at any width: never wider, and every line but the last holds something.
    std::mt19937 random(3);
    const std::u32string_view some = U"一二三。「」、ーっabc de!가나 (ア)\u2060\u200B\u00A0\u3000";
    for (int i = 0; i < 3000; ++i) {
        std::string text;
        for (u32 n = static_cast<u32>(random() % 40); n > 0; --n) text += utf8(some[random() % some.size()]);
        text.erase(0, text.find_first_not_of(' ')); // (a line is not broken after only the spaces it begins with)
        style.wrap = em * (1.3f + static_cast<float>(random() % 100) * 0.1f);
        const Vec2 size = measure(*font, text, style);
        GIANT_CHECK(size.x <= style.wrap + 0.01f && size.y < 42.0f * font->line_height());
    }
}
