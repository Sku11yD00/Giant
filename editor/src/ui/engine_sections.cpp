#include "command_section.h"

#include "command_form.h"
#include "icons.h"
#include "look.h"
#include "setting_tips.h"

#include <imgui.h>

#include <algorithm>
#include <memory>

namespace giant::editor {

using ai::Json;

bool add_command_section(ai::CommandRegistry& commands, EditorState& state, std::string_view panel, CommandSection s) {
    const ai::CommandDesc* set = commands.find(s.set);
    if (set == nullptr || commands.find(s.get) == nullptr) return false;
    PanelSection section;
    section.title = s.title;
    section.icon = s.icon;
    section.about = s.about;
    section.order = s.order;
    for (const std::string& field : field_order(set->input_schema)) {
        if (std::find(s.skip.begin(), s.skip.end(), field) == s.skip.end()) section.settings.push_back(field_label(field, set->input_schema["properties"]));
    }
    // What the section keeps between frames: its values, asked for again when something was changed, and
    // twice a second (a command of the game's own may change them).
    struct Kept {
        CommandSection s;
        CommandForm form;
        Json now = Json::object();
        std::string error;
        double asked = -1.0;
        u64 changes = ~u64{0};
    };
    const auto kept = std::make_shared<Kept>(Kept{std::move(s), CommandForm(commands, state), Json::object(), {}, -1.0, ~u64{0}});
    section.draw = [&commands, kept](DetailsEdit& edit) {
        Kept& k = *kept;
        const double time = ImGui::GetTime();
        if (k.changes != commands.changes() || time - k.asked > 0.5 || k.asked < 0.0) {
            const ai::CommandResult r = commands.execute(k.s.get, k.s.get_args, {0, false});
            k.asked = time;
            k.changes = commands.changes();
            k.error = r.ok ? std::string() : r.error;
            const Json* at = &r.value;
            for (const std::string& step : k.s.at) {
                const auto it = at->is_object() ? at->find(step) : at->end();
                if (!at->is_object() || it == at->end()) break;
                at = &*it;
            }
            k.now = r.ok && at->is_object() ? *at : Json::object();
        }
        if (!k.error.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("Not now: %s", k.error.c_str());
            ImGui::PopTextWrapPos();
            return;
        }
        const ai::CommandDesc* command = commands.find(k.s.set);
        if (command == nullptr) return;
        const Json& properties = command->input_schema["properties"];
        for (const std::string& field : field_order(command->input_schema)) {
            if (std::find(k.s.skip.begin(), k.s.skip.end(), field) != k.s.skip.end()) continue;
            const Json value = k.now.contains(field) ? k.now[field] : Json();
            if (std::optional<Json> to = k.form.field(field, properties[field], value, command->description, field_label(field, properties))) {
                edit.run(k.s.set, {{field, std::move(*to)}});
                k.asked = -1.0;
            }
        }
        if (!k.s.reset.empty() && k.now.contains(k.s.reset_shows) && !k.now[k.s.reset_shows].is_null()) {
            if (ImGui::SmallButton(k.s.reset.c_str())) {
                edit.run(k.s.set, k.s.reset_args);
                k.asked = -1.0;
            }
        }
        if (!k.s.note.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", k.s.note.c_str());
            ImGui::PopTextWrapPos();
        }
    };
    return state.sections.add(panel, std::move(section));
}

void add_engine_sections(ai::CommandRegistry& commands, EditorState& state) {
    constexpr const char* k_tried = "For this session: not saved with the world, and Undo does not bring the old value back.";
    const auto game = [&](CommandSection s) { (void)add_command_section(commands, state, "Game", std::move(s)); };
    game({.title = "Falling out of the world", .icon = icons::circle_alert, .about = "How far down the player may fall before being put back at the last checkpoint.",
          .set = "set_fall_limit", .get = "get_fall_limit", .skip = {"clear"}, .reset = "Take the limit away", .reset_args = {{"clear", true}}, .reset_shows = "height", .order = 210});
    game({.title = "Subtitles", .icon = icons::message_square, .about = "How what people say is written on the screen. The player can change these too.",
          .set = "set_subtitles", .get = "get_subtitles", .order = 310});
    game({.title = "Bullets", .icon = icons::crosshair, .about = "How shots fly, wear what they hit and glance off.", .set = "set_ballistics", .get = "get_ballistics",
          .skip = {"surfaces"}, .note = k_tried, .order = 400});
    game({.title = "Ragdolls", .icon = icons::bone, .about = "What it takes to knock a character down, and how it gets up again.", .set = "set_ragdoll_settings",
          .get = "set_ragdoll_settings", .note = k_tried, .order = 410});
    game({.title = "Giant footsteps", .icon = icons::footprints, .about = "What the steps of something grown do to the ground and to what stands there.",
          .set = "set_footfalls", .get = "get_footfalls", .note = k_tried, .order = 420});
    game({.title = "Footprints", .icon = icons::footprints, .about = "The prints people, characters and the player leave in soft ground near the camera.",
          .set = "set_footprints", .get = "get_footprints", .note = k_tried, .order = 425});
    game({.title = "Growth pulses", .icon = icons::zap, .about = "How a pulse of growth looks, sounds and how much it adds.", .set = "set_growth_pulse",
          .get = "get_growth_pulses", .note = k_tried, .order = 430});
    game({.title = "What people hear and see", .icon = icons::eye, .about = "How loud a noise must be, and how near and how plain a sight, for people to notice.",
          .set = "set_sense_settings", .get = "set_sense_settings", .note = k_tried, .order = 500});
    game({.title = "People near the camera", .icon = icons::users, .about = "How near people become real characters, and how many at once.", .set = "set_people_settings",
          .get = "set_people_settings", .note = k_tried, .order = 510});
    game({.title = "Crowds far off", .icon = icons::users, .about = "How people farther away are drawn: how far, how many, and how they walk.", .set = "set_figure_settings",
          .get = "set_figure_settings", .skip = {"id"}, .note = k_tried, .order = 520});
    game({.title = "Daily routines", .icon = icons::history, .about = "How closely people keep to the hours of their routines.", .set = "set_routine_settings",
          .get = "set_routine_settings", .note = k_tried, .order = 530});

    const auto test = [&](TestAction a) {
        if (commands.find(a.command) != nullptr) (void)state.tests.add(std::move(a));
    };
    const Json picked{{"id", "{picked}"}};
    test({.name = "Put the player back", .group = "Player", .icon = icons::rotate_ccw, .about = "To the last checkpoint, else to where the game starts.", .command = "respawn",
          .needs_play = true});
    test({.name = "First or third person", .group = "Player", .icon = icons::user, .about = "Looks through the player's eyes, or from behind.", .command = "set_player_view",
          .args = {{"view", "toggle"}}, .needs_play = true});
    test({.name = "Quick save", .group = "Player", .icon = icons::save, .about = "Saves the game as it is now, to the slot \"test\".", .command = "save_game",
          .args = {{"slot", "test"}}, .needs_play = true});
    test({.name = "Load the quick save", .group = "Player", .icon = icons::history, .about = "Goes back to the slot \"test\".", .command = "load_game", .args = {{"slot", "test"}},
          .needs_play = true});
    test({.name = "Grow it to twice its size", .group = "Picked thing", .icon = icons::maximize_2, .about = "Over two seconds. Stopping puts it back.", .command = "grow",
          .args = {{"id", "{picked}"}, {"by", 2.0}, {"seconds", 2.0}}, .needs_run = true, .needs_pick = true});
    test({.name = "Shrink it to half its size", .group = "Picked thing", .icon = icons::scale_3d, .about = "Over two seconds. Stopping puts it back.", .command = "grow",
          .args = {{"id", "{picked}"}, {"by", 0.5}, {"seconds", 2.0}}, .needs_run = true, .needs_pick = true});
    test({.name = "Growth pulse", .group = "Picked thing", .icon = icons::zap, .about = "One pulse, with its light, sound and dust.", .command = "growth_pulse", .args = picked,
          .needs_run = true, .needs_pick = true});
    test({.name = "Make it go limp", .group = "Picked thing", .icon = icons::bone, .about = "The character falls as a ragdoll.", .command = "ragdoll_entity", .args = picked,
          .needs_run = true, .needs_pick = true});
    test({.name = "Make it get up", .group = "Picked thing", .icon = icons::user, .about = "A character that lies as a ragdoll stands up again.", .command = "get_up",
          .args = picked, .needs_run = true, .needs_pick = true});
    test({.name = "Walk to the camera", .group = "Picked thing", .icon = icons::footprints, .about = "The character walks to the ground under the view.", .command = "walk_to",
          .args = {{"id", "{picked}"}, {"to", "{camera}"}}, .needs_run = true, .needs_pick = true});
    test({.name = "Kick", .group = "Picked thing", .icon = icons::footprints, .about = "The character kicks what is before it, as hard as its size makes it.",
          .command = "kick", .args = picked, .needs_run = true, .needs_pick = true});
    test({.name = "Stop walking", .group = "Picked thing", .icon = icons::hand, .about = "It stands where it is.", .command = "stop_walker", .args = picked, .needs_run = true,
          .needs_pick = true});
    test({.name = "Fire a shot", .group = "World", .icon = icons::crosshair, .about = "One rifle round from the view, along where it looks.", .command = "fire",
          .args = {{"origin", "{camera}"}, {"direction", "{ahead}"}}, .needs_run = true});
    test({.name = "Mend the damage kept", .group = "World", .icon = icons::rotate_ccw, .about = "Takes away the damage that was kept in the world. What broke in this play mends when you stop.", .command = "clear_damage"});
    // (Each at what the view looks at, so none needs a place typed.)
    test({.name = "Swing a hammer", .group = "Destruction", .icon = icons::hammer, .about = "One blow of a sledgehammer at what is in the middle of the view, however far. What was made breakable gives after about three.",
          .command = "swing", .args = {{"reach", 500.0}}, .needs_run = true});
    test({.name = "Blast where you look", .group = "Destruction", .icon = icons::zap, .about = "A kilogram of TNT on what is in the middle of the view. While paused it waits for play to go on.",
          .command = "plant_explosive", .args = {{"reach", 500.0}, {"fuse", 0.0}}, .needs_run = true});
    test({.name = "Plant a charge", .group = "Destruction", .icon = icons::crosshair, .about = "A kilogram of TNT on what is in the middle of the view. It waits for you to set it off.",
          .command = "plant_explosive", .args = {{"reach", 500.0}}, .needs_run = true});
    test({.name = "Set off every charge", .group = "Destruction", .icon = icons::zap, .about = "All the charges planted. While paused they wait for play to go on.", .command = "detonate", .needs_run = true});
    test({.name = "Set it alight", .group = "Destruction", .icon = icons::flame, .about = "What is in the middle of the view, if it is built of wood. Fire spreads by itself. Trees and plants do not burn yet.",
          .command = "ignite", .args = {{"reach", 500.0}, {"radius", 1.0}}, .needs_run = true});
}

void add_engine_placed_cards(ai::CommandRegistry& commands, EditorState& state) {
    // Who sets a trigger off: the things chosen and the choice of them go together (set_trigger wants both at once).
    const auto who = std::make_shared<CommandForm>(commands, state);
    PlacedCard card;
    card.title = "Who sets it off";
    card.icon = icons::users;
    card.about = "What counts as coming in: the player, people, anything, or only the things chosen here.";
    card.settings = {"Who", "Entities"};
    card.covers = {"who", "entities"};
    card.order = 10;
    card.draw = [&commands, who, choosing = std::make_shared<std::string>(), shown = std::make_shared<int>(-1)](const PlacedItem& zone, DetailsEdit& edit) {
        const ai::CommandDesc* set = commands.find("set_trigger");
        if (set == nullptr) return;
        const Json& properties = set->input_schema["properties"];
        // (Another zone, or none shown in between: one made anew may have this name.)
        const int frame = ImGui::GetFrameCount();
        if (*shown + 1 < frame) {
            choosing->clear();
            who->of("");
        }
        *shown = frame;
        who->of(zone.name);
        const bool chosen = zone.fields["who"] == "entities";
        const bool list = chosen || *choosing == zone.name; // ("entities" picked, with none given yet)
        if (std::optional<Json> to = who->field("who", properties["who"], list ? Json("entities") : zone.fields["who"], set->description)) {
            if (*to == "entities") {
                *choosing = zone.name;
            } else {
                choosing->clear();
                if (*to != zone.fields["who"]) edit.set("who", std::move(*to));
            }
        }
        if (!list) return;
        if (std::optional<Json> to = who->field("entities", properties["entities"], zone.fields["entities"], set->description); to && !to->empty()) {
            choosing->clear();
            edit.run("set_trigger", {{"name", zone.name}, {"who", "entities"}, {"entities", std::move(*to)}});
        }
        if (!chosen) ImGui::TextDisabled("Choose at least one thing.");
    };
    (void)state.placed.add_card("trigger", std::move(card));

    PlacedCard view;
    view.title = "Width of view";
    view.icon = icons::camera;
    view.about = "How wide this camera sees: as the player's view does, or an angle of its own (a zoom, a wide shot).";
    view.settings = {"An angle of its own", "Degrees", "Width of view", "Zoom"};
    view.covers = {"fov"};
    view.order = 20;
    view.draw = [](const PlacedItem& rig, DetailsEdit& edit) {
        float fov = rig.fields.value("fov", 0.0f);
        bool own = fov > 0.0f;
        if (ImGui::Checkbox("An angle of its own", &own)) edit.set("fov", own ? 60.0 : 0.0);
        item_help("Off: as wide as the player's own view.");
        if (own && ImGui::SliderFloat("Degrees", &fov, 10.0f, 150.0f, "%.0f")) edit.set("fov", std::clamp(fov, 10.0f, 150.0f));
        if (own) item_help("30 is a zoom, 60 as people see, 100 very wide.");
    };
    (void)state.placed.add_card("camera_rig", std::move(view));
}

} // namespace giant::editor
