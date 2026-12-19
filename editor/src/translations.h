// The game's text in the player's language (Godot's TranslationServer,
// Unity's Localization string tables): the world's languages
// (world::Language: the game's own first), the player's pick (the game's
// settings), and the engine's own text (its menus) in English under them.
// The game UI shows a string with "{#key}" (ui::Values::set_strings), in
// its screens, subtitles and toasts; a key the picked language leaves out
// shows the game's own language's text, then the engine's, then the key.
//
// Made again only when the languages change (a command counts
// Scene::languages_revision up; a new scene has another generation) or the
// pick does: then every "{#...}" lays out again. A frame otherwise costs
// two comparisons.
#pragma once

#include "giant/core/types.h"
#include "giant/ui/screen.h"
#include "giant/world/scene.h"

#include <memory>
#include <string>
#include <string_view>

namespace giant::editor {

class Translations {
public:
    Translations();

    // The engine's own text (its menus), in English: keys a game's languages may give in theirs.
    static const ui::Values::Strings& engine_strings();
    static std::shared_ptr<const ui::Values::Strings> engine_strings_shared();

    // Each frame (cheap unless something changed): the strings of `picked` (a code; empty or one
    // the world has not: the game's own) put on `values`.
    void update(const world::Scene& scene, u64 scene_generation, std::string_view picked, ui::Values& values);

    // The language in use (its code; empty: none of the world's, the engine's English).
    const std::string& language() const { return m_language; }
    // The text of `key` in use (the key itself: none).
    std::string text(std::string_view key) const;
    const std::shared_ptr<const ui::Values::Strings>& strings() const { return m_strings; }
    u64 builds() const { return m_builds; } // how many times made

private:
    std::shared_ptr<const ui::Values::Strings> m_strings;
    std::string m_language;
    std::string m_picked;
    u64 m_generation = ~u64{0};
    u64 m_revision = ~u64{0};
    u64 m_builds = 0;
};

// The text `key` names among `values`' strings, else the engine's English, else the key.
std::string said(const ui::Values* values, std::string_view key);

} // namespace giant::editor
