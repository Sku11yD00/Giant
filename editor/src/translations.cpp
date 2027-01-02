#include "translations.h"

namespace giant::editor {

namespace {

ui::Values::Strings make_engine_strings() {
    return {
        {"menu.paused", "Paused"},
        {"menu.resume", "Resume"},
        {"menu.save_game", "Save game"},
        {"menu.load_game", "Load game"},
        {"menu.controls", "Controls"},
        {"menu.photo", "Photo mode"},
        {"menu.respawn", "Respawn"},
        {"checkpoint.reached", "Checkpoint reached"},
        {"photo.help", "Photo mode. Move keys fly, mouse turns, wheel zooms, Z V tilt, F focus, P picture size, H hides this, Enter takes a picture, Esc leaves. Gamepad: sticks fly, Y takes a picture, B its size, X hides this, Start leaves."},
        {"photo.saved", "Picture saved"},
        {"photo.size", "Picture size:"},
        {"photo.taking", "Taking a picture:"},
        {"photo.failed", "The picture could not be taken"},
        {"menu.settings", "Settings"},
        {"menu.quit", "Quit"},
        {"menu.quit_to_menu", "Quit to menu"},
        {"menu.quit_to_editor", "Quit to editor"},
        {"menu.continue", "Continue"},
        {"menu.new_game", "New game"},
        {"menu.loading", "Loading..."},
        {"menu.saving", "Saving…"},
        {"menu.loading_mark", "Loading…"},
        {"menu.back", "Back"},
        {"menu.change", "Change"},
        {"menu.on", "On"},
        {"menu.off", "Off"},
        {"menu.saved", "Saved"},
        {"menu.autosaved", "Autosaved"},
        {"menu.no_ground", "The game could not start here: there is no ground to stand on."},
        {"menu.no_scripts", "This game's rules could not start: {why}"},
        {"menu.not_loaded", "That game could not be loaded: {why}"},
        {"saves.none", "No saves yet"},
        {"saves.new", "New save"},
        {"saves.reading", "Reading saves..."},
        {"saves.no_world", "No world open: games are saved beside an open world."},
        {"saves.unreadable", "That save cannot be read."},
        {"saves.older", "That save is of an older version of this world."},
        // A save's line: when it was saved, then how long it was played ({n}: minutes; {h}, {m}: hours and minutes).
        {"saves.cannot_read", "cannot be read"},
        {"saves.older_world", "(older world)"},
        {"saves.played_min", "{n} min"},
        {"saves.played_h", "{h} h {m} min"},
        {"settings.ui_scale_label", "UI scale"},
        {"settings.fov_label", "Field of view"},
        {"settings.volume_label", "Volume"},
        {"settings.look_label", "Mouse speed"},
        {"settings.fullscreen_label", "Fullscreen"},
        {"settings.vsync_label", "Vsync (next start)"},
        {"settings.vibration_label", "Gamepad vibration"},
        {"settings.stick_label", "Stick look speed"},
        {"settings.invert_label", "Invert stick up/down"},
        {"key.pad_a", "Pad A"}, {"key.pad_b", "Pad B"}, {"key.pad_x", "Pad X"}, {"key.pad_y", "Pad Y"},
        {"key.pad_lb", "Left bumper"}, {"key.pad_rb", "Right bumper"}, {"key.pad_lt", "Left trigger"}, {"key.pad_rt", "Right trigger"},
        {"key.pad_back", "Pad Back"}, {"key.pad_ls", "Left stick click"}, {"key.pad_rs", "Right stick click"},
        {"key.pad_up", "D-pad up"}, {"key.pad_down", "D-pad down"}, {"key.pad_left", "D-pad left"}, {"key.pad_right", "D-pad right"},
        {"settings.language_label", "Language"},
        {"menu.graphics", "Graphics"},
        {"graphics.quality_label", "Quality"},
        {"graphics.auto", "Auto ({level})"},
        {"graphics.low", "Low"},
        {"graphics.medium", "Medium"},
        {"graphics.high", "High"},
        {"graphics.ultra", "Ultra"},
        {"graphics.detect", "Detect again"},
        {"graphics.this_pc", "This PC: {pc}"},
        {"graphics.lowered", "Lowered from {level} to keep the game smooth"},
        {"graphics.recommended", "Recommended for this PC: {level}"},
        {"menu.access", "Accessibility"},
        {"access.filter_label", "Colour-blind filter"},
        {"access.filter.none", "Off"},
        {"access.filter.protanopia", "Protanopia (red-weak)"},
        {"access.filter.deuteranopia", "Deuteranopia (green-weak)"},
        {"access.filter.tritanopia", "Tritanopia (blue-weak)"},
        {"access.strength_label", "Filter strength"},
        {"access.subtitles_label", "Subtitles"},
        {"access.subtitle_size_label", "Subtitle size"},
        {"access.subtitle_back_label", "Subtitle background"},
        {"access.names_label", "Speaker names"},
        {"access.run_label", "Run: press once"},
        // The Controls page ({what}: a move's or a bind's words; {key}, {other}: keys; {n}: a count). (Strings, apart
        // from the UI's values of like names: controls.title, controls.message.)
        {"controls.moving", "Moving"},
        {"controls.this_game", "This game"},
        {"controls.reset", "Reset keys"},
        {"controls.press_a_key", "press a key"},
        {"controls.more_keys", "and {n} more keys"},
        {"controls.mouse", "Mouse"},
        {"controls.mouse_what", "look"},
        {"controls.wheel", "Mouse wheel"},
        {"controls.wheel_what", "third person: the camera nearer / further"},
        {"controls.esc", "Esc"},
        {"controls.esc_what", "the pause menu (in a menu: back)"},
        {"controls.move.forward", "walk forward (held into what can be climbed: climb)"},
        {"controls.move.back", "walk back"},
        {"controls.move.left", "step left"},
        {"controls.move.right", "step right"},
        {"controls.move.run", "run"},
        {"controls.move.jump", "jump (held in water: swim up)"},
        {"controls.move.down", "held in water: swim down"},
        {"controls.move.use", "use what is looked at"},
        {"controls.press_for", "Press a key for \"{what}\" (Esc: leave it as it is)"},
        {"controls.cannot_use", "That key cannot be used: press another (Esc: leave it as it is)"},
        {"controls.reset_done", "Every key is back as the game made it."},
        {"controls.set", "\"{what}\": {key}"},
        {"controls.not_for_move", "'{key}' is not for a move (Esc is the menus')"},
        {"controls.not_for_bind", "'{key}' cannot be the key for \"{what}\" (Esc is the menus'; Shift, Ctrl and Alt are held with other keys)"},
        {"controls.bind_cannot_take", "'{key}' is the key of '{what}', which cannot take '{other}' in its place: give that one another key first"},
        {"controls.too_many", "Too many of this game's keys are moved: Reset keys puts them back"},
        {"controls.not_set", "That key could not be set."},
    };
}

} // namespace

const ui::Values::Strings& Translations::engine_strings() {
    static const ui::Values::Strings strings = make_engine_strings();
    return strings;
}

std::shared_ptr<const ui::Values::Strings> Translations::engine_strings_shared() {
    static const std::shared_ptr<const ui::Values::Strings> shared = std::make_shared<const ui::Values::Strings>(engine_strings());
    return shared;
}

Translations::Translations() : m_strings(engine_strings_shared()) {}

void Translations::update(const world::Scene& scene, u64 scene_generation, std::string_view picked, ui::Values& values) {
    if (scene_generation == m_generation && scene.languages_revision == m_revision && picked == m_picked &&
        values.strings() == m_strings.get())
        return;
    m_generation = scene_generation;
    m_revision = scene.languages_revision;
    m_picked = std::string(picked);
    const world::Language* own = scene.languages.empty() ? nullptr : &scene.languages.front();
    const world::Language* chosen = own;
    for (const world::Language& l : scene.languages)
        if (l.code == picked) chosen = &l;
    if (own == nullptr) {
        m_strings = engine_strings_shared();
        m_language.clear();
    } else {
        // The picked language's text over the game's own over the engine's.
        auto made = std::make_shared<ui::Values::Strings>(engine_strings());
        const auto put = [&](const world::Language& l) {
            for (const auto& [key, text] : l.strings) (*made)[key] = text;
        };
        put(*own);
        if (chosen != own) put(*chosen);
        m_strings = std::move(made);
        m_language = chosen->code;
        ++m_builds;
    }
    values.set_strings(m_strings);
}

std::string Translations::text(std::string_view key) const {
    const auto it = m_strings->find(key);
    return it != m_strings->end() ? it->second : std::string(key);
}

std::string said(const ui::Values* values, std::string_view key) {
    if (values != nullptr) {
        if (const std::string* s = values->string(key)) return *s;
    }
    const auto it = Translations::engine_strings().find(key);
    return it != Translations::engine_strings().end() ? it->second : std::string(key);
}

} // namespace giant::editor
