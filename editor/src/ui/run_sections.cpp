#include "run_sections.h"

#include "cards.h"
#include "icons.h"
#include "look.h"
#include "setting_tips.h" // (its Checkbox: a box with a border, seen when off)

#include "../far_ground.h"
#include "../game_menus.h"
#include "../game_saves.h"
#include "../panel_sections.h"
#include "../scatter_placer.h"
#include "../world_streaming.h"

#include "giant/render/graphics_quality.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>

namespace giant::editor {

using ai::Json;

namespace {

constexpr const char* k_tried = "For this session: not saved with the world, and Undo does not bring the old value back.";

constexpr const char* k_kept = "Saved with the world when you save it, and used by the finished game.";

// A slider whose value is asked for once it is let go: the world is not loaded and let go at every step of a drag.
struct HeldSlider {
    std::optional<float> held;
    std::optional<float> draw(const char* label, double now, float least, float most, const char* format, const char* about) {
        float v = held.value_or(static_cast<float>(now));
        if (ImGui::SliderFloat(label, &v, least, most, format, ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) held = v;
        const bool done = ImGui::IsItemDeactivatedAfterEdit();
        if (!ImGui::IsItemActive()) held.reset();
        item_help(label, about);
        return done ? std::optional<float>(v) : std::nullopt;
    }
};

std::string every_text(double seconds) {
    char text[32];
    if (seconds < 60.0) std::snprintf(text, sizeof text, "%.0f seconds", seconds);
    else std::snprintf(text, sizeof text, "%.1f minutes", seconds / 60.0);
    return text;
}

// This session's own value, set by a command over the world's: said, and one click ends it.
void session_own(const char* field, double kept, const std::string& now, DetailsEdit& edit) {
    hint("A command has it %s for now, for this session alone.", now.c_str());
    ImGui::PushID(field);
    if (ImGui::SmallButton("Use the world's")) edit.run("set_run_settings", {{field, kept}});
    ImGui::PopID();
    item_help("Use the world's", "Puts what is shown here in force again. Nothing kept with the world changes.");
}

void autosave(EditorState& state, HeldSlider& minutes, DetailsEdit& edit) {
    if (state.saves == nullptr) {
        hint("Not now: there are no game saves here.");
        return;
    }
    constexpr double fresh = world::RunSettings{}.autosave_seconds;
    const double seconds = state.scene.run.autosave_seconds;
    bool on = seconds > 0.0;
    if (ImGui::Checkbox("Saves by itself", &on)) edit.run("set_run_settings", {{"autosave_seconds", on ? fresh : 0.0}});
    item_help("Saves by itself", "While playing, the game is saved now and then to a slot of its own, beside the player's saves.");
    if (seconds > 0.0) {
        if (Cards::reset_dot(seconds != fresh, "Every")) edit.run("set_run_settings", {{"autosave_seconds", nullptr}});
        if (const std::optional<float> to = minutes.draw("Every", seconds / 60.0, 0.5f, 120.0f, seconds < 60.0 && !minutes.held ? every_text(seconds).c_str() : "%.1f minutes", "How long it plays between two saves. Time in menus and out of play does not count.")) {
            edit.run("set_run_settings", {{"autosave_seconds", static_cast<double>(*to) * 60.0}});
        }
    }
    if (const double now = state.saves->autosave_seconds; now != seconds) {
        session_own("autosave_seconds", seconds, now > 0.0 ? "at " + every_text(now) : std::string("off"), edit);
    }
    const GameSaves::Status& s = state.saves->status();
    if (!s.autosave_error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(k_warn));
        ImGui::TextWrapped("The last one failed: %s", s.autosave_error.c_str());
        ImGui::PopStyleColor();
    }
    if (state.world != nullptr && !state.world->active(state.scene_generation)) hint("Only in a world: this scene is not saved as one, so nothing is saved while it is played.");
    hint("%s", k_kept);
}

void graphics(EditorState& state, DetailsEdit& edit) {
    if (state.menus == nullptr) {
        hint("Not now: the game's menus are not there.");
        return;
    }
    using render::GraphicsQuality;
    static constexpr std::array<GraphicsQuality, 4> k_levels{GraphicsQuality::low, GraphicsQuality::medium, GraphicsQuality::high, GraphicsQuality::ultra};
    static constexpr std::array<const char*, 4> k_names{"Low", "Medium", "High", "Ultra"};
    const GameMenus::Settings& now = state.menus->settings();
    const auto at = [](GraphicsQuality q) { return static_cast<int>(std::find(k_levels.begin(), k_levels.end(), q) - k_levels.begin()) % static_cast<int>(k_levels.size()); };
    const int level = at(now.graphics);
    const render::GraphicsPick& pick = state.menus->graphics_pick();
    // (On automatic, what is in force: a game may have lowered it.)
    const AutoEdit<int> to = Cards::auto_choice("Level", now.graphics_auto ? level : at(pick.quality), now.graphics_auto ? std::nullopt : std::optional<int>(level), k_names,
                                                "How much the graphics card is asked for. High is the world as you made it; Medium and Low cost less, Ultra shows more. "
                                                "Auto picks for the PC the game runs on.", false);
    if (to.changed) edit.run("set_graphics", {{"level", to.value ? render::to_string(k_levels[static_cast<usize>(*to.value)]) : "auto"}});
    hint("This PC: %s. Auto picks %s here.", render::hardware_text(state.menus->hardware()).c_str(), k_names[static_cast<usize>(at(pick.quality))]);
    std::string why;
    for (const std::string& line : pick.why) why += (why.empty() ? "" : "\n") + line;
    item_help("Why", why);
    hint("While you edit you see High; a level picked here shows when you play, Auto only in the game itself, where each player's own choice is kept.");
    hint("%s", k_tried);
}

struct Distances {
    HeldSlider world, plants, far;
};

void streaming(EditorState& state, Distances& held, DetailsEdit& edit) {
    if (state.world == nullptr) {
        hint("Not now: worlds are not available here.");
        return;
    }
    const world::RunSettings& run = state.scene.run;
    constexpr world::RunSettings fresh;
    const auto distance = [&](HeldSlider& slider, const char* label, const char* field, double kept, double usual, double now, float least, float most, const char* about) {
        if (Cards::reset_dot(kept != usual, label)) edit.run("set_run_settings", {{field, nullptr}});
        if (const std::optional<float> to = slider.draw(label, kept, least, most, "%.0f m", about)) edit.run("set_run_settings", {{field, static_cast<double>(*to)}});
        if (now != kept) session_own(field, kept, "at " + std::to_string(std::llround(now)) + " m", edit);
    };
    distance(held.world, "Things and ground", "load_radius", run.load_radius, fresh.load_radius, state.world->settings.load_radius, 64.0f, 8192.0f,
             "How near the camera the world's things and its detailed ground are loaded. Farther shows more and takes more memory; past it the far ground stands in.");
    if (state.scatter != nullptr) {
        distance(held.plants, "Plants", "plant_radius", run.plant_radius, fresh.plant_radius, state.scatter->radius, 128.0f, 16384.0f,
                 "How near plants and stones are drawn one by one. Past it simpler ones stand for them. Less helps where trees are heavy.");
    }
    if (state.far_ground != nullptr) {
        distance(held.far, "Far ground", "far_radius", run.far_radius, fresh.far_radius, state.far_ground->settings.radius[1], 8192.0f, 131072.0f,
                 "How far the land goes on toward the horizon, roughly drawn. Always at least 5.8 km past Things and ground.");
        if (const double used = state.far_ground->radius(2, *state.world); used > state.far_ground->settings.radius[1] + 0.5) hint("Drawn to %.0f m: it never ends nearer.", used);
    }
    const StreamingStats s = state.world->stats();
    if (state.world->active(state.scene_generation)) hint("%u of the world's %u squares are loaded.", s.loaded, s.cells);
    else hint("The scene is not saved as a world: all of it is always loaded.");
    hint("%s", k_kept);
}

} // namespace

bool add_run_sections(EditorState& state) {
    bool all = state.sections.add("Game", {.title = "Autosave", .icon = icons::save, .about = "How often the game saves itself while it is played.",
                                           .settings = {"Saves by itself", "Every"}, .order = 220,
                                           .draw = [&state, minutes = std::make_shared<HeldSlider>()](DetailsEdit& edit) { autosave(state, *minutes, edit); }});
    all = state.sections.add("Game", {.title = "How far the world loads", .icon = icons::globe, .about = "How much of a big world is loaded round the camera, for the editor and in play.",
                                      .settings = {"Things and ground", "Plants", "Far ground"}, .order = 230,
                                      .draw = [&state, held = std::make_shared<Distances>()](DetailsEdit& edit) { streaming(state, *held, edit); }}) && all;
    all = state.sections.add("Picture", {.title = "Graphics level", .icon = icons::gauge, .about = "The game's own graphics setting, as its players have it: Low to Ultra, or picked for the PC.",
                                         .settings = {"Level"}, .order = 10,
                                         .draw = [&state](DetailsEdit& edit) { graphics(state, edit); }}) && all;
    return all;
}

} // namespace giant::editor
