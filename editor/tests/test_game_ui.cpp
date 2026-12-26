// The game's own UI in the editor: shown while playing (or always, or
// never), a crosshair while playing, toasts that fade and go, scaled by the
// window's height; drawn on the null device without a complaint.
#include "../src/editor_commands.h"
#include "../src/game_ui.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/system_fonts.h"
#include "../src/translations.h"

#include "giant_test.h"

#include "giant/core/jobs.h"
#include "giant/core/text.h"
#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

GIANT_TEST("game ui: shown while playing, a crosshair and toasts, scaled to the window; drawn on the null device") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    PhysicsState physics;
    PlayState play{physics};
    GameUi game_ui(device.get());
    EditorState state;
    state.physics = &physics;
    state.play = &play;
    state.game_ui = &game_ui;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    register_game_ui_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    };
    world::Entity floor;
    floor.shape = world::Shape::plane;
    floor.transform.scale = {40.0f, 1.0f, 40.0f};
    state.scene.add(floor);

    ai::CommandResult r = run("get_game_ui");
    GIANT_CHECK(r.ok && r.value["show"] == "playing" && r.value["error"] == "");
    GIANT_CHECK(r.value["font"]["glyphs"].get<int>() > 300 && r.value["font"]["on_gpu"] == true);
    // Not playing: not shown, nothing drawn.
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(!game_ui.shown() && game_ui.list().vertices.empty());
    // Playing: the crosshair (8 rectangles: dark edges, then light), at the middle.
    GIANT_CHECK(run("play", {{"on", true}}).ok && play.playing());
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.shown() && game_ui.vertices() == 8 * 4 && game_ui.commands() == 1);
    float lo = 1e9f, hi = -1e9f;
    for (const rhi::UiVertex& v : game_ui.list().vertices) {
        lo = std::min(lo, v.x);
        hi = std::max(hi, v.x);
    }
    GIANT_CHECK(std::fabs(0.5f * (lo + hi) - 960.0f) <= 1.0f && hi - lo < 40.0f);
    // At 2160 lines: twice the size.
    game_ui.update(state, 1.0 / 60.0, 3840.0f, 2160.0f);
    GIANT_CHECK(game_ui.scale() == 2.0f);
    float lo2 = 1e9f, hi2 = -1e9f;
    for (const rhi::UiVertex& v : game_ui.list().vertices) {
        lo2 = std::min(lo2, v.x);
        hi2 = std::max(hi2, v.x);
    }
    GIANT_CHECK(std::fabs((hi2 - lo2) - 2.0f * (hi - lo)) <= 2.0f);
    // A toast: a band and its text, in the same draw call; gone after its seconds.
    r = run("show_toast", {{"text", "Checkpoint reached"}, {"seconds", 1.0}});
    GIANT_CHECK(r.ok && r.value["toasts"] == 1);
    game_ui.update(state, 0.5, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.vertices() > 8 * 4 + 4 * 10 && game_ui.commands() == 1);
    // Fading over its last half second: a quarter second left, its band half as dark.
    game_ui.update(state, 0.25, 1920.0f, 1080.0f);
    bool faded = false;
    for (const rhi::UiVertex& v : game_ui.list().vertices) {
        if ((v.color & 0xFFFFFFu) == ui::rgba(10, 12, 14, 0)) faded = std::abs(static_cast<int>(v.color >> 24) - 85) <= 1;
    }
    GIANT_CHECK(faded);
    game_ui.update(state, 0.35, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.toasts() == 0 && game_ui.vertices() == 8 * 4);
    // At most four at once (the oldest goes); bad input refused.
    for (int i = 0; i < 6; ++i) GIANT_CHECK(run("show_toast", {{"text", "t" + std::to_string(i)}}).ok);
    GIANT_CHECK(game_ui.toasts() == GameUi::k_max_toasts);
    GIANT_CHECK(!run("show_toast", {{"text", ""}}).ok);
    GIANT_CHECK(!run("show_toast", {{"text", "x"}, {"seconds", 100}}).ok);
    // Drawn on the null device: the list is one it takes.
    rhi::TextureDesc target_desc;
    target_desc.width = 1920;
    target_desc.height = 1080;
    target_desc.format = rhi::Format::rgba8_srgb;
    target_desc.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(target_desc);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    const rhi::UiDrawList list = game_ui.list();
    rhi::CommandList* cmd = device->begin_frame(nullptr);
    cmd->draw_ui(target, rhi::UiFrame{std::span<const rhi::UiDrawList>(&list, 1)});
    device->end_frame();
    GIANT_CHECK(device->last_frame_stats().ui_draws == 1);
    device->destroy(target);
    // Never, and always (in the editor too).
    GIANT_CHECK(run("set_game_ui", {{"show", "never"}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(!game_ui.shown());
    GIANT_CHECK(run("play", {{"on", false}}).ok);
    r = run("set_game_ui", {{"show", "always"}});
    GIANT_CHECK(r.ok && r.value["show"] == "always");
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.shown() && game_ui.vertices() > 0); // the toasts, no crosshair
    GIANT_CHECK(!run("set_game_ui", {{"show", "sometimes"}}).ok);
}

GIANT_TEST("game ui: screens from JSON over the scene, by layer; values filled in; clicks and keys queued as events") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    PhysicsState physics;
    PlayState play{physics};
    GameUi game_ui(device.get());
    EditorState state;
    state.physics = &physics;
    state.play = &play;
    state.game_ui = &game_ui;
    ai::CommandRegistry commands;
    register_game_ui_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    };
    GIANT_CHECK(run("set_game_ui", {{"show", "always"}}).ok);

    // A HUD: ammo text bottom right, a health bar bottom left.
    const Json hud = {{"type", "panel"},
                      {"stretch", {true, true}},
                      {"children",
                       {{{"type", "text"}, {"id", "ammo"}, {"text", "{ammo} / {spare}"}, {"anchor", {1, 1}}, {"offset", {-40, -40}}},
                        {{"type", "bar"},
                         {"id", "hp"},
                         {"value", "health"},
                         {"max", 100},
                         {"size", {300, 16}},
                         {"anchor", {0, 1}},
                         {"offset", {40, -40}},
                         {"background", "#00000080"},
                         {"color", "#c03030"}}}}};
    ai::CommandResult r = run("ui_load_screen", {{"name", "hud"}, {"screen", hud}});
    GIANT_CHECK(r.ok && r.value["screens"].size() == 1 && r.value["screens"][0]["widgets"] == 3);
    // A pause menu on top, given as text, shown while "paused".
    const std::string menu = R"({"type": "panel", "stretch": [true, true], "visible": "paused", "background": "#00000099",
        "children": [{"type": "panel", "anchor": [0.5, 0.5], "layout": "column", "gap": 12, "children": [
            {"type": "button", "id": "resume", "text": "Resume", "size": [320, 56], "background": "#202020", "hover": "#404040"},
            {"type": "button", "id": "quit", "text": "Quit", "size": [320, 56], "background": "#202020"}]}]})";
    r = run("ui_load_screen", {{"name", "pause"}, {"screen", menu}, {"layer", 10}});
    GIANT_CHECK(r.ok && r.value["screens"].size() == 2 && r.value["screens"][1]["name"] == "pause");
    // Wrong screens refused, saying where; nothing changes.
    r = run("ui_load_screen", {{"name", "bad"}, {"screen", {{"type", "panel"}, {"colour", "#fff"}}}});
    GIANT_CHECK(!r.ok && r.error.find("colour") != std::string::npos && game_ui.screen("bad") == nullptr);
    GIANT_CHECK(!run("ui_load_screen", {{"name", "bad"}, {"screen", "{"}}).ok);
    GIANT_CHECK(!run("ui_load_screen", {{"name", "bad"}, {"screen", 3}}).ok);

    r = run("ui_set_values", {{"values", {{"ammo", 30}, {"spare", 90}, {"health", 50}, {"paused", false}}}});
    GIANT_CHECK(r.ok && r.value["values"]["ammo"] == 30.0 && r.value["values"].size() == 4);
    GIANT_CHECK(!run("ui_set_values", {{"values", {{"x", Json::array()}}}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.shown() && game_ui.vertices() > 0);
    const usize hud_only = game_ui.vertices();
    r = run("get_ui_screen", {{"name", "hud"}});
    GIANT_CHECK(r.ok && r.value["widgets"].size() == 3);
    const Json& hp = r.value["widgets"][2];
    GIANT_CHECK(hp["id"] == "hp" && hp["rect"][0] == 40.0 && hp["rect"][1] == 1080.0 - 40.0 - 16.0 && hp["rect"][2] == 300.0);
    const Json& ammo = r.value["widgets"][1];
    GIANT_CHECK(ammo["shown"] == true && std::fabs(ammo["rect"][0].get<double>() + ammo["rect"][2].get<double>() - 1880.0) < 0.01);
    // The bar's fill: half its width.
    bool half = false;
    for (const rhi::UiVertex& v : game_ui.list().vertices) {
        if (v.color == ui::rgba(0xc0, 0x30, 0x30) && std::fabs(v.x - 190.0f) < 0.01f) half = true;
    }
    GIANT_CHECK(half);
    // The menu hidden: its buttons not clicked.
    GIANT_CHECK(run("ui_click", {{"x", 960}, {"y", 540}}).value["event"].is_null());
    GIANT_CHECK(run("ui_click", {{"screen", "pause"}, {"id", "resume"}}).value["event"].is_null());

    // Paused: the menu over the HUD, its buttons clicked and moved through.
    GIANT_CHECK(run("ui_set_values", {{"values", {{"paused", true}}}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.vertices() > hud_only);
    r = run("get_ui_screen", {{"name", "pause"}});
    const Json& resume = r.value["widgets"][2];
    GIANT_CHECK(resume["id"] == "resume" && resume["shown"] == true);
    const double rx = resume["rect"][0].get<double>() + 10.0, ry = resume["rect"][1].get<double>() + 10.0;
    r = run("ui_click", {{"x", rx}, {"y", ry}});
    GIANT_CHECK(r.ok && r.value["event"]["screen"] == "pause" && r.value["event"]["id"] == "resume");
    GIANT_CHECK(run("ui_click", {{"x", 5}, {"y", 5}}).value["event"].is_null());
    r = run("ui_key", {{"screen", "pause"}, {"key", "next"}});
    GIANT_CHECK(r.ok && r.value["focused"] == "quit" && r.value["event"].is_null());
    r = run("ui_key", {{"screen", "pause"}, {"key", "activate"}});
    GIANT_CHECK(r.ok && r.value["event"]["id"] == "quit");
    r = run("ui_click", {{"screen", "pause"}, {"id", "resume"}});
    GIANT_CHECK(r.ok && r.value["event"]["id"] == "resume");
    GIANT_CHECK(!run("ui_click", {{"screen", "nope"}, {"id", "resume"}}).ok);
    GIANT_CHECK(!run("ui_click", {{"x", 1}}).ok);
    GIANT_CHECK(!run("ui_key", {{"screen", "nope"}, {"key", "next"}}).ok);
    // The focused button lit: its hover colour.
    GIANT_CHECK(run("ui_key", {{"screen", "pause"}, {"key", "previous"}}).value["focused"] == "quit");
    GIANT_CHECK(run("ui_key", {{"screen", "pause"}, {"key", "previous"}}).value["focused"] == "resume");
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    bool lit = false;
    for (const rhi::UiVertex& v : game_ui.list().vertices) lit = lit || v.color == ui::rgba(0x40, 0x40, 0x40);
    GIANT_CHECK(lit);

    // The events, oldest first, taken once.
    r = run("get_ui_events");
    GIANT_CHECK(r.ok && r.value["events"].size() == 3 && r.value["events"][0]["id"] == "resume" &&
                r.value["events"][1]["id"] == "quit" && r.value["events"][2]["id"] == "resume");
    GIANT_CHECK(run("get_ui_events").value["events"].empty());
    // At most 64 kept: the oldest go.
    for (int i = 0; i < 70; ++i) game_ui.press("pause", i % 2 == 0 ? "resume" : "quit");
    const std::vector<ui::UiEvent> events = game_ui.take_events();
    GIANT_CHECK(events.size() == GameUi::k_max_events && events.back().id == "quit");

    // Replaced under the same name: its focus kept; removed; limits.
    GIANT_CHECK(run("ui_load_screen", {{"name", "pause"}, {"screen", menu}, {"layer", 10}}).ok);
    GIANT_CHECK(game_ui.screen("pause")->focused() == "quit" && game_ui.screen_names().size() == 2); // (the last pressed)
    GIANT_CHECK(run("ui_load_screen", {{"name", "under"}, {"screen", {{"type", "panel"}}}, {"layer", -5}}).ok);
    GIANT_CHECK(game_ui.screen_names() == std::vector<std::string>({"under", "hud", "pause"}));
    GIANT_CHECK(!run("ui_load_screen", {{"name", "x"}, {"screen", {{"type", "panel"}}}, {"layer", 5000}}).ok);
    std::string error;
    for (usize i = game_ui.screen_names().size(); i < GameUi::k_max_screens; ++i)
        GIANT_CHECK(game_ui.load_screen("s" + std::to_string(i), R"({"type": "panel"})", 0, error));
    GIANT_CHECK(!game_ui.load_screen("one too many", R"({"type": "panel"})", 0, error) && !error.empty());
    GIANT_CHECK(game_ui.load_screen("hud", R"({"type": "panel"})", 0, error)); // (replacing is not one more)
    GIANT_CHECK(run("ui_remove_screen", {{"name", "hud"}}).ok && game_ui.screen("hud") == nullptr);
    GIANT_CHECK(!run("ui_remove_screen", {{"name", "hud"}}).ok && !run("ui_remove_screen").ok);
    r = run("ui_remove_screen", {{"all", true}});
    GIANT_CHECK(r.ok && r.value["screens"].empty());
    // Values: null forgets one; clear forgets all.
    r = run("ui_set_values", {{"values", {{"ammo", nullptr}}}});
    GIANT_CHECK(r.ok && r.value["values"]["ammo"].is_null() && r.value["count"] == 3 + 2); // (and heading, playing: the editor's)
    r = run("ui_set_values", {{"clear", true}, {"values", {{"name", "Ana"}}}});
    GIANT_CHECK(r.ok && r.value["count"] == 1 && r.value["values"]["name"] == "Ana");
    // At the most: one forgotten makes room for one more.
    for (usize i = 1; i < ui::Values::k_max_values; ++i) game_ui.values.set("v" + std::to_string(i), 1.0);
    GIANT_CHECK(!run("ui_set_values", {{"values", {{"new", 1}}}}).ok);
    r = run("ui_set_values", {{"values", {{"v1", nullptr}, {"new", 1}}}});
    GIANT_CHECK(r.ok && r.value["count"] == ui::Values::k_max_values);
    GIANT_CHECK(run("ui_set_values", {{"clear", true}}).ok && game_ui.values.size() == 0);
    // Not shown: clicks go nowhere.
    GIANT_CHECK(run("ui_load_screen", {{"name", "pause"}, {"screen", menu}}).ok);
    GIANT_CHECK(run("ui_set_values", {{"values", {{"paused", true}}}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(run("ui_click", {{"x", rx}, {"y", ry}}).value["event"]["id"] == "resume");
    GIANT_CHECK(run("set_game_ui", {{"show", "never"}}).ok); // (at once: before a frame)
    GIANT_CHECK(run("ui_click", {{"x", rx}, {"y", ry}}).value["event"].is_null());
    GIANT_CHECK(run("ui_click", {{"screen", "pause"}, {"id", "resume"}}).value["event"].is_null());
    GIANT_CHECK(!run("ui_click", {{"x", 1e30}, {"y", 0}}).ok);
    GIANT_CHECK(run("ui_key", {{"screen", "pause"}, {"key", "activate"}}).value["event"].is_null());

    // Loaded after a frame: laid out at once, so what it hides is not pressed before it is drawn.
    GIANT_CHECK(run("set_game_ui", {{"show", "always"}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    const std::string hidden = R"({"type": "panel", "stretch": [true, true], "children": [
        {"type": "button", "id": "secret", "size": [100, 100], "visible": "open"},
        {"type": "button", "id": "plain", "size": [100, 100], "anchor": [1, 1], "pivot": [1, 1]}]})";
    GIANT_CHECK(run("ui_load_screen", {{"name", "late"}, {"screen", hidden}, {"layer", 100}}).ok);
    GIANT_CHECK(run("ui_click", {{"screen", "late"}, {"id", "secret"}}).value["event"].is_null());
    GIANT_CHECK(run("ui_click", {{"x", 1915}, {"y", 1075}}).value["event"]["id"] == "plain");
    GIANT_CHECK(run("ui_key", {{"screen", "late"}, {"key", "next"}}).value["focused"] == "plain");
    // A screen showing a background takes clicks from the screens under it.
    GIANT_CHECK(run("ui_load_screen", {{"name", "modal"}, {"screen", {{"type", "panel"}, {"background", "#000000c0"}}}, {"layer", 200}}).ok);
    GIANT_CHECK(run("ui_click", {{"x", 1915}, {"y", 1075}}).value["event"].is_null());
    GIANT_CHECK(run("ui_remove_screen", {{"name", "modal"}}).ok);
    GIANT_CHECK(run("ui_click", {{"x", 1915}, {"y", 1075}}).value["event"]["id"] == "plain");
}

GIANT_TEST("game ui: HUD pieces: markers in the world, a compass with them on it, a fade, and the player's values") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    PhysicsState physics;
    PlayState play{physics};
    GameUi game_ui(device.get());
    EditorState state;
    state.physics = &physics;
    state.play = &play;
    state.game_ui = &game_ui;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_physics_commands(commands, state);
    register_game_ui_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    };
    GIANT_CHECK(run("set_game_ui", {{"show", "always"}}).ok);
    state.camera.position = {0.0, 2.0, 0.0};
    state.camera.yaw_degrees = 0.0f; // north
    state.camera.pitch_degrees = 0.0f;

    // Markers: one ahead (north), one behind, one east and only near.
    ai::CommandResult r = run("ui_set_marker", {{"id", "camp"}, {"position", {0, 2, -200}}, {"label", "Camp"}});
    GIANT_CHECK(r.ok && r.value["markers"] == 1);
    GIANT_CHECK(run("ui_set_marker", {{"id", "home"}, {"position", {0, 2, 300}}, {"color", "#40c0ffff"}}).ok);
    GIANT_CHECK(run("ui_set_marker", {{"id", "east"}, {"position", {50, 2, 0}}, {"max_distance", 20}}).ok);
    GIANT_CHECK(!run("ui_set_marker", {{"id", "bad"}, {"position", {0, 0, 0}}, {"color", "red"}}).ok);
    GIANT_CHECK(!run("ui_set_marker", {{"id", "bad"}, {"position", {0, 0}}}).ok);
    // A compass across the top, the heading under it.
    const Json hud = {{"type", "panel"},
                      {"children",
                       {{{"type", "compass"}, {"id", "compass"}, {"value", "heading"}, {"size", {640, 44}}, {"anchor", {0.5, 0}},
                         {"offset", {0, 16}}, {"background", "#00000060"}},
                        {{"type", "text"}, {"id", "deg"}, {"text", "{heading}"}, {"anchor", {0.5, 0}}, {"offset", {0, 64}}}}}};
    GIANT_CHECK(run("ui_load_screen", {{"name", "hud"}, {"screen", hud}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    r = run("get_ui_markers");
    GIANT_CHECK(r.ok && r.value["markers"].size() == 3);
    const auto marker = [&](const char* id) {
        for (const Json& m : r.value["markers"]) {
            if (m["id"] == id) return m;
        }
        return Json();
    };
    GIANT_CHECK(marker("camp")["on_screen"] == true && std::fabs(marker("camp")["at"][0].get<double>() - 960.0) < 1.0);
    GIANT_CHECK(std::fabs(marker("camp")["distance"].get<double>() - 200.0) < 0.1);
    GIANT_CHECK(marker("home")["shown"] == true && marker("home")["on_screen"] == false); // at the bottom edge
    GIANT_CHECK(std::fabs(marker("home")["bearing"].get<double>() - 180.0) < 0.1);
    GIANT_CHECK(marker("east")["shown"] == false); // further than its distance
    GIANT_CHECK(game_ui.values.number("heading", -1.0) == 0.0 && game_ui.values.truthy("playing") == false);
    // Turned west: the heading reads 270, and what is shown follows.
    state.camera.yaw_degrees = 90.0f;
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.values.number("heading") == 270.0);
    r = run("get_ui_markers");
    GIANT_CHECK(marker("camp")["on_screen"] == false && marker("camp")["shown"] == true);
    GIANT_CHECK(game_ui.screen("hud")->find("deg")->shown_text == "270");

    // The fade: to black over a second, half way after half of it, then clear at once.
    const usize before = game_ui.vertices();
    r = run("ui_fade", {{"alpha", 1}, {"seconds", 1}});
    GIANT_CHECK(r.ok && r.value["fade"]["to"] == 1.0 && r.value["fade"]["alpha"] == 0.0);
    game_ui.update(state, 0.5, 1920.0f, 1080.0f);
    GIANT_CHECK(std::fabs(game_ui.fade_alpha() - 0.5f) < 0.01f && game_ui.vertices() == before + 4);
    bool half = false;
    for (const rhi::UiVertex& v : game_ui.list().vertices) half = half || v.color == ui::rgba(0, 0, 0, 128);
    GIANT_CHECK(half);
    game_ui.update(state, 1.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.fade_alpha() == 1.0f);
    GIANT_CHECK(run("ui_fade", {{"alpha", 0}, {"seconds", 0}}).ok && game_ui.fade_alpha() == 0.0f);
    GIANT_CHECK(!run("ui_fade", {{"alpha", 2}}).ok && !run("ui_fade", {{"alpha", 0.5}, {"color", "#zzzzzz"}}).ok);

    // Playing: the player's values.
    world::Entity floor;
    floor.shape = world::Shape::plane;
    floor.transform.scale = {40.0f, 1.0f, 40.0f};
    state.scene.add(floor);
    GIANT_CHECK(run("play", {{"on", true}}).ok && play.playing());
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(game_ui.values.truthy("playing") && game_ui.values.find("player.speed") != nullptr &&
                game_ui.values.find("player.on_ground") != nullptr && game_ui.values.find("player.climbing") != nullptr);
    GIANT_CHECK(run("play", {{"on", false}}).ok);
    game_ui.update(state, 1.0 / 60.0, 1920.0f, 1080.0f);
    GIANT_CHECK(!game_ui.values.truthy("playing") && game_ui.values.find("player.speed") == nullptr);
    // Removed.
    GIANT_CHECK(run("ui_remove_marker", {{"id", "camp"}}).ok && !run("ui_remove_marker", {{"id", "camp"}}).ok);
    r = run("ui_remove_marker", {{"all", true}});
    GIANT_CHECK(r.ok && r.value["markers"] == 0 && !run("ui_remove_marker").ok);
}

GIANT_TEST("game ui: another language's letters made beforehand and drawn on the null device; its own fonts first") {
    // Which files, in which order: a language's own first, one of each, what is not there left out.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_fonts_test";
    std::error_code error;
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder, error);
    for (const char* name : {"segoeui.ttf", "seguisym.ttf", "YuGothM.ttc", "meiryo.ttc", "msyh.ttc", "simsun.ttc", "msjh.ttc", "malgun.ttf"})
        std::ofstream(folder / name) << "font";
    const auto order = [&](std::string_view language) {
        std::string names;
        for (const ui::FontFile& f : windows_fonts(language, folder)) names += path_to_utf8(path_from_utf8(f.path).stem()) + " ";
        return names;
    };
    GIANT_CHECK(order("") == "segoeui msyh YuGothM msjh malgun seguisym " && order("jp") == order("ja") && order("ru") == order("") && order("zh") == order(""));
    GIANT_CHECK(order("ja") == "segoeui YuGothM msyh msjh malgun seguisym " && order("ja_jp") == order("ja"));
    GIANT_CHECK(order("zh_tw") == "segoeui msjh msyh YuGothM malgun seguisym " && order("zh_hant_hk") == order("zh_tw") && order("zh_hans_hk") == order("zh") && order("yue") == order("zh_tw"));
    GIANT_CHECK(order("ko") == "segoeui malgun msyh YuGothM msjh seguisym ");
    std::filesystem::remove(folder / "YuGothM.ttc");
    GIANT_CHECK(order("ja") == "segoeui meiryo msyh msjh malgun seguisym ");
    std::filesystem::remove_all(folder, error);
    GIANT_CHECK(order("ja").empty());

    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    JobSystem jobs(2);
    PhysicsState physics;
    PlayState play{physics};
    GameUi game_ui(device.get(), &jobs);
    EditorState state;
    state.physics = &physics;
    state.play = &play;
    state.game_ui = &game_ui;
    ai::CommandRegistry commands;
    register_game_ui_commands(commands, state);
    game_ui.show = GameUi::Show::always;
    world::Language en, ru, ja;
    en.code = "en", en.name = "English", en.strings = {{"line", "Hello"}};
    ru.code = "ru", ru.name = "Русский", ru.strings = {{"line", "Привет, мир! Съешь ещё этих мягких булок"}};
    ja.code = "ja", ja.name = "日本語", ja.strings = {{"line", "こんにちは、世界"}};
    state.scene.languages = {en, ru, ja};
    Translations translations;
    rhi::TextureDesc t;
    t.width = 640;
    t.height = 360;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    const auto frame = [&](const char* picked) {
        translations.update(state.scene, 1, picked, game_ui.values);
        game_ui.follow_language(translations, state.scene);
        game_ui.update(state, 1.0 / 60.0, 640.0f, 360.0f);
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        game_ui.upload();
        const rhi::UiDrawList list = game_ui.list();
        cmd->draw_ui(target, rhi::UiFrame{{&list, 1}, 200.0f});
        game_ui.after_draw(*cmd);
        device->end_frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const auto settle = [&](const char* picked) {
        int frames = 0;
        do frame(picked);
        while ((game_ui.asking() || game_ui.glyphs()->busy(*game_ui.font())) && ++frames < 20000);
        GIANT_CHECK(!game_ui.glyphs()->busy(*game_ui.font()));
    };
    // English: the other languages' names are made (a player picks one by it), before any is shown.
    settle("en");
    for (const char32_t c : std::u32string_view(U"Русский")) GIANT_CHECK(game_ui.font()->has(c));
    GIANT_CHECK(!game_ui.font()->has(U'ё'));
    // Russian: all its text's, before it is shown; a toast in it asks for nothing more.
    settle("ru");
    for (const char32_t c : std::u32string_view(U"ПриветСъшьщё")) GIANT_CHECK(game_ui.font()->has(c));
    game_ui.toast("{#line}", 5.0);
    frame("ru");
    GIANT_CHECK(game_ui.font()->wanted() == 0 && game_ui.vertices() > 0);
    ai::CommandResult r = commands.execute("get_game_ui", Json::object(), {});
    GIANT_CHECK(r.ok && r.value["font"]["to_come"] == 0 && r.value["font"]["added"].get<int>() >= 25 && r.value["font"]["falls_back_on"].is_array());
    // There and back while they are made; a voice line's text and a screen's are asked for as they begin.
    for (int i = 0; i < 60; ++i) frame(i % 3 == 0 ? "ja" : i % 3 == 1 ? "ru" : "en");
    std::string why;
    GIANT_CHECK(game_ui.load_screen("s", R"({"type": "text", "text": "Ω μέγα"})", 0, why));
    settle("ja");
    GIANT_CHECK(game_ui.font()->has(U'Ω') && game_ui.font()->has(U'έ') && game_ui.font()->has(U'Р'));
    std::printf("    here %zu characters are in no font, %zu fonts to fall back on\n", game_ui.font()->missing_count(),
                game_ui.glyphs()->files().size());
    device->wait_idle();
    device->destroy(target);
}

GIANT_TEST("game ui: the game's own typefaces, text's and titles', read on a job; undone, refused, gone, and changed every few frames") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_ui_fonts";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto write = [&](const char* name, std::span<const u8> bytes) {
        std::ofstream(folder / name, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return path_to_utf8(folder / name);
    };
    const std::span<const u8> roboto = ui::default_font_ttf();
    const std::string body = write("body.ttf", roboto), title = write("title.ttf", roboto), cut = write("cut.ttf", roboto.first(roboto.size() / 2));

    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    const std::unique_ptr<rhi::Device> device = rhi::create_device(desc);
    GIANT_CHECK(device != nullptr);
    if (device == nullptr) return;
    JobSystem jobs(2);
    PhysicsState physics;
    PlayState play{physics};
    GameUi game_ui(device.get(), &jobs);
    EditorState state;
    state.physics = &physics;
    state.play = &play;
    state.game_ui = &game_ui;
    ai::CommandRegistry commands;
    register_game_ui_commands(commands, state);
    game_ui.show = GameUi::Show::always;
    Translations translations;
    rhi::TextureDesc t;
    t.width = 640;
    t.height = 360;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle target = device->create_texture(t);
    double worst = 0.0;
    u64 generation = 1;
    const auto frame = [&] {
        const auto from = std::chrono::steady_clock::now();
        translations.update(state.scene, 1, "", game_ui.values);
        game_ui.follow_fonts(state.scene, generation);
        game_ui.follow_language(translations, state.scene);
        game_ui.update(state, 1.0 / 60.0, 640.0f, 360.0f);
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        if (cmd == nullptr) return;
        game_ui.upload();
        const rhi::UiDrawList list = game_ui.list();
        cmd->draw_ui(target, rhi::UiFrame{{&list, 1}, 200.0f});
        game_ui.after_draw(*cmd);
        device->end_frame();
        worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    const auto settle = [&] {
        int frames = 0;
        do frame();
        while ((game_ui.fonts_coming() || game_ui.letters_to_come() > 0) && ++frames < 20000);
        GIANT_CHECK(!game_ui.fonts_coming() && game_ui.letters_to_come() == 0);
    };
    const auto run = [&](const char* name, Json args) { return commands.execute(name, args, {}); };
    std::string why;
    GIANT_CHECK(game_ui.load_screen("s", R"({"type": "panel", "stretch": [true, true], "children": [
        {"type": "text", "id": "t", "text": "Глава 1", "font": "title", "font_size": 60}, {"type": "text", "id": "b", "text": "ab", "font": "none"}]})", 0, why));
    settle();
    const ui::Font* engines = game_ui.font();
    GIANT_CHECK(engines->has(U'Г'));
    // Refused: no file, no font, a wrong name.
    GIANT_CHECK(!run("set_ui_font", {{"path", "nowhere.ttf"}}).ok && !run("set_ui_font", {{"path", cut}}).ok && !run("set_ui_font", {{"path", body}, {"name", "No"}}).ok &&
                !run("set_ui_font", {{"path", "a.txt"}}).ok && !run("remove_ui_font", {{"name", "title"}}).ok && state.scene.ui_fonts.empty());
    // A title's: the screen's title is of it, its own letters, the rest as before.
    ai::CommandResult r = run("set_ui_font", {{"path", title}, {"name", "title"}});
    GIANT_CHECK(r.ok && r.value["ui_fonts"].size() == 1);
    settle();
    GIANT_CHECK(game_ui.font() == engines && game_ui.fonts().size() == 1 && game_ui.fonts()[0].font != nullptr && game_ui.fonts()[0].font->has(U'Г') &&
                &engines->named("title") == game_ui.fonts()[0].font && &engines->named("none") == engines);
    // The text's.
    GIANT_CHECK(run("set_ui_font", {{"path", body}}).ok);
    settle();
    GIANT_CHECK(game_ui.font() != engines && game_ui.font() == game_ui.fonts()[1].font && &game_ui.font()->named("title") == game_ui.fonts()[0].font &&
                &engines->named("title") == engines && game_ui.vertices() > 0);
    r = run("get_game_ui", Json::object());
    GIANT_CHECK(r.ok && r.value["typefaces"].size() == 2 && r.value["typefaces"][1]["on"] == true && r.value["typefaces"][1]["name"] == "text");
    // Kept with the world, read back; wrong ones refused.
    const std::string saved = world::save_scene(state.scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(saved, back).has_value() && back.ui_fonts == state.scene.ui_fonts && back.ui_fonts.size() == 2);
    for (const char* bad : {R"({"format": "giant-scene", "version": 1, "ui_fonts": [{"name": "a", "path": "a.ttf"}, {"name": "a", "path": "b.ttf"}]})",
                            R"({"format": "giant-scene", "version": 1, "ui_fonts": [{"name": "A", "path": "a.ttf"}]})",
                            R"({"format": "giant-scene", "version": 1, "ui_fonts": [{"name": "a", "path": "a.wav"}]})"}) {
        GIANT_CHECK(world::load_scene(bad, back).has_value());
    }
    // A file gone since: said so, the engine's drawn instead.
    std::filesystem::remove(folder / "body.ttf");
    const std::vector<world::UiFont> both = state.scene.ui_fonts;
    state.scene.ui_fonts = {};
    settle();
    GIANT_CHECK(game_ui.font() == engines && game_ui.fonts().empty());
    state.scene.ui_fonts = both;
    settle();
    GIANT_CHECK(game_ui.font() == engines && !game_ui.fonts()[1].error.empty() && game_ui.fonts()[0].font != nullptr);
    // Written again under the same path: read again as it is set again.
    (void)write("body.ttf", roboto);
    GIANT_CHECK(run("set_ui_font", {{"path", body}}).ok && state.scene.ui_fonts == both);
    settle();
    GIANT_CHECK(game_ui.font() != engines && game_ui.fonts()[1].error.empty());
    // Another scene with the same list: read again only if a file changed.
    const ui::Font* held = game_ui.font();
    ++generation;
    frame();
    GIANT_CHECK(!game_ui.fonts_coming() && game_ui.font() == held);
    {
        std::vector<u8> longer(roboto.begin(), roboto.end());
        longer.push_back(0);
        (void)write("body.ttf", longer);
    }
    frame();
    GIANT_CHECK(!game_ui.fonts_coming());
    ++generation;
    frame();
    GIANT_CHECK(game_ui.fonts_coming());
    settle();
    GIANT_CHECK(game_ui.fonts()[1].font == game_ui.font());
    // A game that begins: no text until its typefaces are on, then it; in one that had none, text stays as they come.
    {
        GameUi first(device.get(), &jobs), later(device.get(), &jobs);
        EditorState game;
        game.physics = &physics;
        game.play = &play;
        game.game_mode = true;
        const world::Scene none;
        const auto step = [&](GameUi& ui, const world::Scene& scene) {
            ui.follow_fonts(scene, 1);
            ui.update(game, 5.0, 640.0f, 360.0f); // (a slow first frame does not use the wait up)
            return ui.vertices();
        };
        const std::string_view words = R"({"type": "text", "text": "Hello"})";
        GIANT_CHECK(first.load_screen("s", words, 0, why) && later.load_screen("s", words, 0, why));
        const usize bare = step(first, state.scene), said = step(later, none);
        GIANT_CHECK(first.fonts_coming() && said == bare + 5 * 4 && step(later, state.scene) == said && later.fonts_coming());
        for (int i = 0; i < 20000 && (first.fonts_coming() || later.fonts_coming()); ++i) {
            first.follow_fonts(state.scene, 1);
            later.follow_fonts(state.scene, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GIANT_CHECK(step(first, state.scene) == said && step(later, state.scene) == said);
    }
    // Changed every few frames, drawn all the while.
    for (int i = 0; i < 60; ++i) {
        state.scene.ui_fonts = i % 3 == 0 ? both : i % 3 == 1 ? std::vector<world::UiFont>{both[1]} : std::vector<world::UiFont>{};
        for (int k = 0; k < i % 7; ++k) frame();
    }
    state.scene.ui_fonts = both;
    settle();
    GIANT_CHECK(game_ui.fonts().size() == 2 && game_ui.fonts()[0].font != nullptr && game_ui.fonts()[1].font == game_ui.font());
    std::printf("    a frame at most %.2f ms\n", worst);
    // Let go of while hundreds of letters are being made: not waited for.
    std::string many;
    for (u32 i = 0; i < 600; ++i) {
        const u32 c = 0x4E00 + i * 7;
        many += {static_cast<char>(0xE0 | (c >> 12)), static_cast<char>(0x80 | ((c >> 6) & 63)), static_cast<char>(0x80 | (c & 63))};
    }
    GIANT_CHECK(game_ui.load_screen("m", Json{{"type", "text"}, {"text", many}, {"font", "title"}, {"wrap", true}}.dump(), 0, why));
    for (int i = 0; i < 4; ++i) frame();
    worst = 0.0;
    state.scene.ui_fonts = {};
    frame();
    std::printf("    let go of while %zu letters are made: %.2f ms\n", many.size() / 3, worst);
    settle();
    device->wait_idle();
    device->destroy(target);
    std::filesystem::remove_all(folder, ec);
}
