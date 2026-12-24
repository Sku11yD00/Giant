// The editor's look (ui/theme.h): every theme's text reads on every surface,
// accents keep their labels readable, the look is kept with the layout and
// set by set_editor_theme, tooltips split their shortcut, and every icon
// the editor names is in its icon font.
#include "../src/editor_commands.h"
#include "../src/editor_layout.h"
#include "../src/mesh_library.h"
#include "../src/ui/editor_fonts.h"
#include "../src/ui/icons.h"
#include "../src/ui/theme.h"

#include "giant_test.h"

#include <cstdint>
#include <span>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

u32 be16(std::span<const std::uint8_t> b, usize at) { return at + 2 <= b.size() ? (u32(b[at]) << 8) | b[at + 1] : 0; }
u32 be32(std::span<const std::uint8_t> b, usize at) { return at + 4 <= b.size() ? (be16(b, at) << 16) | be16(b, at + 2) : 0; }

// The glyph a TrueType font's character map gives `code` (0: none), from its
// format 4 or 12 table: enough to check the icon font holds what icons.h names.
u32 glyph_of(std::span<const std::uint8_t> ttf, u32 code) {
    const u32 tables = be16(ttf, 4);
    usize cmap = 0;
    for (u32 i = 0; i < tables; ++i) {
        const usize rec = 12 + usize(i) * 16;
        if (be32(ttf, rec) == 0x636d6170) cmap = be32(ttf, rec + 8); // 'cmap'
    }
    if (cmap == 0) return 0;
    const u32 subtables = be16(ttf, cmap + 2);
    for (u32 i = 0; i < subtables; ++i) {
        const usize at = cmap + be32(ttf, cmap + 4 + usize(i) * 8 + 4);
        const u32 format = be16(ttf, at);
        if (format == 12) {
            const u32 groups = be32(ttf, at + 12);
            for (u32 g = 0; g < groups; ++g) {
                const usize gr = at + 16 + usize(g) * 12;
                const u32 first = be32(ttf, gr), last = be32(ttf, gr + 4);
                if (code >= first && code <= last) return be32(ttf, gr + 8) + (code - first);
            }
        } else if (format == 4 && code <= 0xffff) {
            const u32 segs = be16(ttf, at + 6) / 2;
            const usize ends = at + 14, starts = ends + segs * 2 + 2, deltas = starts + segs * 2, offsets = deltas + segs * 2;
            for (u32 s = 0; s < segs; ++s) {
                const u32 end = be16(ttf, ends + s * 2), start = be16(ttf, starts + s * 2);
                if (code < start || code > end) continue;
                const u32 delta = be16(ttf, deltas + s * 2), offset = be16(ttf, offsets + s * 2);
                if (offset == 0) return (code + delta) & 0xffff;
                const u32 glyph = be16(ttf, offsets + s * 2 + offset + (code - start) * 2);
                return glyph == 0 ? 0 : (glyph + delta) & 0xffff;
            }
        }
    }
    return 0;
}

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_layout_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
};

} // namespace

GIANT_TEST("editor theme: every theme's text, labels and hints pass 4.5:1 on every surface they sit on") {
    GIANT_CHECK(themes().size() == 3);
    for (const ThemeColors& t : themes()) {
        for (const Rgb surface : {t.app, t.panel, t.raised, t.field, t.chip, t.sel, t.tip}) {
            GIANT_CHECK(contrast(t.text, surface) >= 7.0f);
            GIANT_CHECK(contrast(t.text2, surface) >= 4.5f);
            GIANT_CHECK(contrast(t.text3, surface) >= 4.5f);
        }
        // The surfaces step apart, so a card on a panel and a field on a card show without heavy borders.
        GIANT_CHECK(contrast(t.panel, t.field) > 1.08f);
        GIANT_CHECK(contrast(t.field, t.chip) > 1.08f);
    }
    GIANT_CHECK(find_theme("Midnight") != nullptr && find_theme("Neon") == nullptr);
    GIANT_CHECK(theme_colors("Neon").name == "Dark");
}

GIANT_TEST("editor theme: a filled accent button keeps white text readable in every accent") {
    for (const AccentChoice& a : accent_choices()) {
        const Rgb fill = solid_fill(a.rgb);
        GIANT_CHECK(contrast(text_on(fill), fill) >= 4.5f);
    }
    // A colour light enough that darkening by 40% is not enough still gets readable (dark) text.
    const Rgb pale{0xff, 0xf2, 0x9a};
    GIANT_CHECK(contrast(text_on(solid_fill(pale)), solid_fill(pale)) >= 4.5f);
    GIANT_CHECK(solid_fill(Rgb{0x20, 0x40, 0x80}) == (Rgb{0x20, 0x40, 0x80})); // dark enough as it is
    GIANT_CHECK(contrast(Rgb{0, 0, 0}, Rgb{0xff, 0xff, 0xff}) > 20.9f);
    GIANT_CHECK(mix(Rgb{0, 0, 0}, Rgb{200, 100, 50}, 0.5f) == (Rgb{100, 50, 25}));
}

GIANT_TEST("editor theme: check marks and grabs stand off their fields, held buttons keep readable text, in every theme and accent") {
    for (const ThemeColors& t : themes()) {
        for (const AccentChoice& a : accent_choices()) {
            const Rgb c = control_accent(t, a.rgb);
            GIANT_CHECK(contrast(c, t.field) >= 3.0f && contrast(c, t.panel) >= 3.0f);
            GIANT_CHECK(contrast(c, t.raised) >= 3.0f); // (a card's reset dot, the rail's bar)
            GIANT_CHECK(contrast(t.text, pressed_fill(t, a.rgb)) >= 4.5f);
        }
        // One that already stands off is left as it is.
        const Rgb strong = t.light ? Rgb{0x10, 0x30, 0x90} : Rgb{0x8c, 0xc0, 0xff};
        GIANT_CHECK(control_accent(t, strong) == strong);
    }
}

GIANT_TEST("editor theme: colours read and written as #rrggbb") {
    GIANT_CHECK(parse_hex("#4d8dff") == (Rgb{0x4d, 0x8d, 0xff}));
    GIANT_CHECK(parse_hex("4D8DFF") == (Rgb{0x4d, 0x8d, 0xff}));
    GIANT_CHECK(!parse_hex("#4d8df"));
    GIANT_CHECK(!parse_hex("#4d8dfg"));
    GIANT_CHECK(!parse_hex(""));
    GIANT_CHECK(to_hex(Rgb{0x0a, 0xb0, 0xff}) == "#0ab0ff");
    GIANT_CHECK(density_from("compact") == Density::compact && !density_from("tight"));
}

GIANT_TEST("editor theme: kept with the layout, unknown values left as they were") {
    EditorLayout layout;
    ThemeSettings look;
    look.theme = "Light";
    look.accent = Rgb{0x2f, 0xb3, 0x8a};
    look.density = Density::compact;
    GIANT_CHECK(layout.set_theme(look));
    EditorLayout again;
    for (const std::string& line : layout.settings_lines()) again.read_setting_line(line);
    GIANT_CHECK(again.theme() == look);
    again.read_setting_line("Theme=Neon");
    again.read_setting_line("Accent=blue");
    again.read_setting_line("Density=tight");
    GIANT_CHECK(again.theme() == look);
    ThemeSettings bad = look;
    bad.theme = "Neon";
    GIANT_CHECK(!again.set_theme(bad) && again.theme() == look);
}

GIANT_TEST("editor theme: set_editor_theme sets any part, checks all first, and list_panels reports it") {
    Fixture f;
    ai::CommandResult r = f.run("set_editor_theme", {{"theme", "Midnight"}, {"accent", "#8b6cff"}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.state.layout.theme().theme == "Midnight" && f.state.layout.theme().accent == (Rgb{0x8b, 0x6c, 0xff}));
    GIANT_CHECK(r.value["density"] == "comfortable");
    r = f.run("set_editor_theme", {{"density", "compact"}, {"accent", "purple"}}); // a bad accent: nothing changes
    GIANT_CHECK(!r.ok);
    GIANT_CHECK(f.state.layout.theme().density == Density::comfortable);
    r = f.run("set_editor_theme", {{"theme", "Neon"}});
    GIANT_CHECK(!r.ok && f.state.layout.theme().theme == "Midnight");
    r = f.run("set_editor_theme");
    GIANT_CHECK(r.ok && r.value["theme"] == "Midnight" && r.value["accent"] == "#8b6cff");
    r = f.run("list_panels");
    GIANT_CHECK(r.ok && r.value["theme"]["theme"] == "Midnight");
}

GIANT_TEST("editor tooltips: a trailing shortcut becomes the key chip, anything else stays text") {
    HelpText h = split_help("Undo (Ctrl+Z)");
    GIANT_CHECK(h.body == "Undo" && h.keys == "Ctrl+Z");
    h = split_help("Mute every sound (Ctrl+M)");
    GIANT_CHECK(h.body == "Mute every sound" && h.keys == "Ctrl+M");
    h = split_help("Stop playing (Esc)");
    GIANT_CHECK(h.keys == "Esc");
    h = split_help("Frame it (F)");
    GIANT_CHECK(h.keys == "F" && h.body == "Frame it");
    h = split_help("Move, turn or size it (W, E or R)");
    GIANT_CHECK(h.keys == "W, E or R");
    h = split_help("Zoom in (Ctrl++)");
    GIANT_CHECK(h.keys == "Ctrl++");
    h = split_help("Things fall and move (stopping puts them back)");
    GIANT_CHECK(h.keys.empty() && h.body == "Things fall and move (stopping puts them back)");
    h = split_help("Far off (2 or more)");
    GIANT_CHECK(h.keys.empty());
    h = split_help("");
    GIANT_CHECK(h.body.empty() && h.keys.empty());
    h = split_help("()");
    GIANT_CHECK(h.keys.empty());
    // Units and counts in brackets are not shortcuts; a digit after a modifier is.
    GIANT_CHECK(split_help("Height (m)").keys.empty() && split_help("Height (m)").body == "Height (m)");
    GIANT_CHECK(split_help("Copy (2)").keys.empty());
    GIANT_CHECK(split_help("Pick a point (x, z)").keys.empty());
    GIANT_CHECK(split_help("Camera 1 (Ctrl+1)").keys == "Ctrl+1");
    GIANT_CHECK(split_help("Delete it (Del)").keys == "Del");
    // A sentence ending in its shortcut.
    h = split_help("Play or pause (Space).");
    GIANT_CHECK(h.keys == "Space" && h.body == "Play or pause");
    GIANT_CHECK(split_help("A note (on it).").body == "A note (on it).");
}

GIANT_TEST("editor icons: every icon the editor names is in the built-in icon font, within the range it is loaded for") {
    const std::span<const std::uint8_t> ttf = fonts::icons();
    GIANT_CHECK(ttf.size() > 100000);
    for (const icons::Entry& icon : icons::all) {
        GIANT_CHECK(glyph_of(ttf, icon.code) != 0);
        GIANT_CHECK(icon.code >= icons::first_code && icon.code <= icons::last_code);
    }
    GIANT_CHECK(glyph_of(ttf, 0xF8FF) == 0); // (the reader says no for what is not there)
    // The text fonts are built in too.
    GIANT_CHECK(glyph_of(fonts::text(), 'A') != 0 && glyph_of(fonts::bold(), 'A') != 0);
}
