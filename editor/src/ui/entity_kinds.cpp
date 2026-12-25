#include "entity_kinds.h"

#include "icons.h"

#include <algorithm>
#include <vector>

namespace giant::editor {

namespace {

using world::Entity;
using world::Shape;

// (Hues apart from one another; the shapes left grey, as plain building blocks. A hue may be near an accent
// choice: a picked row's tint is checked in entity_kind_colours.)
std::vector<EntityKind> built_in() {
    return {
        {"Person", icons::user, {0x3e, 0xcf, 0x9e}, [](const Entity& e) { return e.person != 0; }},
        {"Light", icons::lamp, {0xf5, 0xc5, 0x42}, [](const Entity& e) { return e.lamp.on; }},
        {"Effect", icons::flame, {0xf0, 0x7a, 0x3c}, [](const Entity& e) { return e.effect.on; }},
        {"Prefab", icons::component, {0xb0, 0x8c, 0xff}, [](const Entity& e) { return !e.prefab.name.empty(); }},
        {"Model", icons::cuboid, {0x6c, 0xa8, 0xff}, [](const Entity& e) { return e.shape == Shape::mesh; }},
        {"Kit", icons::package, {0xd0, 0x9a, 0xf0}, [](const Entity& e) { return e.shape == Shape::kit; }},
        {"Decal", icons::image, {0xe8, 0x78, 0xb8}, [](const Entity& e) { return e.shape == Shape::decal; }},
        {"Cloth", icons::shirt, {0x5c, 0xc8, 0xe0}, [](const Entity& e) { return e.shape == Shape::cloth; }},
        {"Rope", icons::spline, {0xc8, 0xa0, 0x6e}, [](const Entity& e) { return e.shape == Shape::rope; }},
        {"Plane", icons::square, {0x9a, 0xa4, 0xb2}, [](const Entity& e) { return e.shape == Shape::plane; }},
        {"Sphere", icons::circle, {0x9a, 0xa4, 0xb2}, [](const Entity& e) { return e.shape == Shape::sphere; }},
        {"Cube", icons::box, {0x9a, 0xa4, 0xb2}, [](const Entity&) { return true; }},
    };
}

constexpr usize k_first_shape = 4; // added kinds go here: after Person, Light, Effect and Prefab

std::vector<EntityKind>& kinds() {
    static std::vector<EntityKind> all = built_in();
    return all;
}

struct ColourCache {
    std::string_view theme;
    Rgb accent{};
    usize kinds = 0;
    std::vector<Rgb> colours;
};
ColourCache g_colours;

// `hue` moved toward the theme's text until it stands off every one of `on` at 3:1 (as control_accent).
Rgb stand_off(const ThemeColors& theme, Rgb hue, std::initializer_list<Rgb> on) {
    const auto least = [&](Rgb c) {
        float m = 100.0f;
        for (const Rgb b : on) m = std::min(m, contrast(c, b));
        return m;
    };
    Rgb c = hue;
    for (int step = 1; step <= 12 && least(c) < 3.0f; ++step) c = mix(hue, theme.text, 0.08f * static_cast<float>(step));
    return c;
}

} // namespace

std::span<const EntityKind> entity_kinds() { return kinds(); }

bool add_entity_kind(const EntityKind& kind) {
    if (kind.name.empty() || kind.icon == nullptr || kind.icon[0] == '\0' || kind.fits == nullptr) return false;
    std::vector<EntityKind>& all = kinds();
    if (std::any_of(all.begin(), all.end(), [&](const EntityKind& k) { return k.name == kind.name; })) return false;
    all.insert(all.begin() + static_cast<std::ptrdiff_t>(k_first_shape), kind);
    return true;
}

usize entity_kind_index(const Entity& e) {
    const std::vector<EntityKind>& all = kinds();
    for (usize i = 0; i < all.size(); ++i) {
        if (all[i].fits(e)) return i;
    }
    return all.size() - 1;
}

const EntityKind& entity_kind(const Entity& e) { return kinds()[entity_kind_index(e)]; }

Rgb picked_row(const ThemeColors& theme, Rgb accent) { return mix(theme.field, accent, 0.18f); }

std::span<const Rgb> entity_kind_colours(const ThemeColors& theme, Rgb accent) {
    const std::vector<EntityKind>& all = kinds();
    if (g_colours.theme != theme.name || g_colours.accent != accent || g_colours.kinds != all.size()) {
        g_colours.theme = theme.name;
        g_colours.accent = accent;
        g_colours.kinds = all.size();
        g_colours.colours.clear();
        const Rgb picked = picked_row(theme, accent);
        for (const EntityKind& k : all) g_colours.colours.push_back(stand_off(theme, k.hue, {theme.panel, theme.field, theme.raised, picked}));
    }
    return g_colours.colours;
}

} // namespace giant::editor
