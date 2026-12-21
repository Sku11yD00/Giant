// Use points: made, changed, removed, undone, refused; while playing, the
// one within reach and looked at is shown and its actions run when used
// (once, cooldown, turned off and on for a play, behind a wall, on an
// entity that moves); the use key runs a world's bind only while no point
// is shown; the prompt's text; and the most points a scene may have kept
// cheap.
#include "../src/editor_commands.h"
#include "../src/game_menus.h"
#include "../src/game_ui.h"
#include "../src/key_binds.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/trigger_state.h"
#include "../src/use_state.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::InputEvent;
using platform::Key;

namespace {

// The use commands over stand-ins for what a point may run: `grow` (adds
// `by`), `impact` (keeps the ids), `open_menu` (ends what may run),
// `show_toast` (fails), and `save_scene`, which no point may run.
struct Fixture {
    ai::CommandRegistry commands;
    UseState uses;
    TriggerState triggers;
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    double grown = 0.0;
    bool menu = false;
    std::vector<u64> hit;
    std::unordered_map<world::EntityId, world::Transform> posed;
    bool wall = false; // something stands between
    u64 wall_asked_for = 0;
    Fixture() {
        state.uses = &uses;
        state.triggers = &triggers;
        state.play = &play;
        register_use_commands(commands, state);
        add("grow", Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"by"}},
                         {"properties", {{"by", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                grown += args["by"].get<double>();
                return ai::CommandResult::success();
            });
        add("impact", Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"id"}},
                           {"properties", {{"id", {{"type", "integer"}, {"minimum", 0}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                hit.push_back(args["id"].get<u64>());
                return ai::CommandResult::success();
            });
        add("open_menu", Json{{"type", "object"}, {"additionalProperties", false}}, [this](const Json&, ai::CommandContext&) {
            menu = true;
            return ai::CommandResult::success();
        });
        add("show_toast", Json{{"type", "object"}}, [](const Json&, ai::CommandContext&) { return ai::CommandResult::failure("no UI"); });
        add("save_scene", Json{{"type", "object"}, {"additionalProperties", false}}, [](const Json&, ai::CommandContext&) {
            return ai::CommandResult::success();
        });
        add("load_game", Json{{"type", "object"}}, [](const Json&, ai::CommandContext&) { return ai::CommandResult::success(); });
    }
    void add(const char* name, Json schema, std::function<ai::CommandResult(const Json&, ai::CommandContext&)> run_it) {
        GIANT_CHECK(commands.add({name, "A stand-in.", std::move(schema), false, std::move(run_it)}));
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A frame of play with the eyes at `eyes`, looking along `forward`.
    const std::string& frame(const DVec3& eyes, const Vec3& forward = {0.0f, 0.0f, -1.0f}, double seconds = 1.0 / 60.0) {
        UseWatch watch;
        watch.eyes = eyes;
        watch.forward = forward;
        watch.drawn.physics = &posed;
        watch.blocked = [this](const DVec3&, const DVec3&, u64 entity) {
            wall_asked_for = entity;
            return wall;
        };
        uses.update(state.scene, watch, seconds);
        return uses.shown();
    }
    bool press() { return uses.press(state.scene, commands, [this] { return !menu; }); }
    static Json grow(double by) { return Json::array({{{"command", "grow"}, {"args", {{"by", by}}}}}); }
    bool start() { return play.start(state.scene, state.camera, state.scene_generation) && play.playing(); }
};

} // namespace

GIANT_TEST("use commands: a point is made, changed field by field, shown, removed, and each step undone") {
    Fixture f;
    GIANT_CHECK(!f.run("set_use", {{"name", "lever"}}).ok && f.state.scene.uses.empty()); // (a new one needs a place)
    ai::CommandResult r = f.run("set_use", {{"name", "lever"}, {"position", {1, 2, 3}}, {"label", "pull the lever"}, {"actions", Fixture::grow(5)}});
    GIANT_CHECK(r.ok && f.state.scene.uses.size() == 1 && r.value["reach"] == 2.0 && r.value["look"] == true &&
                r.value["through_walls"] == false && r.value["actions"][0]["args"]["by"] == 5 && r.value["entity"] == 0);
    r = f.run("set_use", {{"name", "lever"}, {"reach", 40}, {"once", true}, {"look", false}});
    const world::UsePoint& u = f.state.scene.uses[0];
    GIANT_CHECK(r.ok && u.reach == 40.0f && u.once && !u.look && u.position.y == 2.0 && u.label == "pull the lever" && u.actions.size() == 1);
    GIANT_CHECK(f.commands.undo() && !f.state.scene.uses[0].once && f.state.scene.uses[0].reach == 2.0f);
    GIANT_CHECK(f.commands.redo() && f.state.scene.uses[0].once);
    const usize steps = f.commands.undo_names().size();
    GIANT_CHECK(f.run("set_use", {{"name", "lever"}, {"once", true}}).ok && f.commands.undo_names().size() == steps); // (the same again)
    // On an entity: it must be there; 0 takes it off.
    GIANT_CHECK(!f.run("set_use", {{"name", "lever"}, {"entity", 99}}).ok && f.state.scene.uses[0].entity == 0);
    world::Entity door;
    door.name = "door";
    const world::EntityId door_id = f.state.scene.add(door);
    GIANT_CHECK(f.run("set_use", {{"name", "lever"}, {"entity", door_id}}).ok && f.state.scene.uses[0].entity == door_id);
    GIANT_CHECK(f.run("set_use", {{"name", "lever"}, {"entity", 0}}).ok && f.state.scene.uses[0].entity == 0);
    GIANT_CHECK(f.run("set_use", {{"name", "bed"}, {"position", {0, 0, 0}}}).ok);
    r = f.run("get_uses");
    GIANT_CHECK(r.ok && r.value["count"] == 2 && r.value["points"][1]["name"] == "bed" && !r.value.contains("playing"));
    GIANT_CHECK(f.run("get_uses", {{"limit", 1}, {"offset", 1}}).value["points"][0]["name"] == "bed");
    GIANT_CHECK(f.run("get_uses", {{"name", "lever"}}).value["points"].size() == 1 && !f.run("get_uses", {{"name", "gate"}}).ok);
    GIANT_CHECK(!f.run("remove_use", {{"name", "gate"}}).ok && !f.run("remove_use").ok);
    GIANT_CHECK(f.run("remove_use", {{"name", "lever"}}).ok && f.state.scene.uses.size() == 1);
    GIANT_CHECK(f.run("remove_use", {{"all", true}}).ok && f.state.scene.uses.empty());
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.state.scene.uses.size() == 2);
}

GIANT_TEST("use commands: refused are commands a point may not run, args they do not take, bad points, and using when nothing is shown") {
    Fixture f;
    const auto set = [&](Json more) {
        Json args{{"name", "p"}, {"position", {0, 0, 0}}};
        args.update(more);
        return f.run("set_use", args);
    };
    GIANT_CHECK(!set({{"actions", Json::array({{{"command", "save_scene"}}})}}).ok);
    GIANT_CHECK(!set({{"actions", Json::array({{{"command", "load_game"}}})}}).ok);
    GIANT_CHECK(!set({{"actions", Json::array({{{"command", "fly"}}})}}).ok);
    GIANT_CHECK(!set({{"actions", Json::array({{{"command", "grow"}, {"args", {{"by", "much"}}}}})}}).ok);
    GIANT_CHECK(!set({{"actions", Json::array({{{"command", "grow"}, {"args", {{"by", 1}, {"wait", true}}}}})}}).ok);
    GIANT_CHECK(!set({{"reach", 0.01}}).ok && !set({{"reach", 2000}}).ok && !set({{"cooldown", -1}}).ok);
    GIANT_CHECK(!set({{"label", std::string(81, 'a')}}).ok && !set({{"label", "two\nlines"}}).ok);
    GIANT_CHECK(f.state.scene.uses.empty());
    GIANT_CHECK(set({{"actions", Json::array({{{"command", "impact"}, {"args", {{"id", "$other"}}}}})}}).ok); // ($other stands for an id)
    // Only while playing: enable_use and use.
    GIANT_CHECK(!f.run("enable_use", {{"name", "p"}, {"enabled", false}}).ok && !f.run("use").ok);
    GIANT_CHECK(f.start());
    GIANT_CHECK(!f.run("use").ok && !f.run("enable_use", {{"name", "nobody"}}).ok); // (nothing shown yet; no such point)
}

GIANT_TEST("uses: the point in reach and looked at is shown, the nearest the middle of the view first; used, its actions run") {
    Fixture f;
    GIANT_CHECK(f.run("set_use", {{"name", "lever"}, {"position", {0, 1.6, -1.5}}, {"label", "pull"}, {"actions", Fixture::grow(1)}}).ok);
    GIANT_CHECK(f.run("set_use", {{"name", "button"}, {"position", {0.4, 1.6, -1.5}}, {"label", "push"}, {"actions", Fixture::grow(100)}}).ok);
    GIANT_CHECK(f.start());
    const DVec3 eyes{0.0, 1.6, 0.0};
    // Looked at: the lever (dead ahead) over the button beside it.
    GIANT_CHECK(f.frame(eyes) == "lever" && f.uses.shown_label() == "pull" && f.uses.shown_at().z == -1.5);
    ai::CommandResult r = f.run("get_uses");
    GIANT_CHECK(r.value["playing"]["shown"] == "lever" && r.value["points"][0]["playing"]["shown"] == true &&
                r.value["points"][1]["playing"]["shown"] == false);
    // The view turned towards the button: it is the one.
    const float a = std::atan2(0.4f, 1.5f);
    GIANT_CHECK(f.frame(eyes, {std::sin(a), 0.0f, -std::cos(a)}) == "button");
    // Looking away, behind, or out of reach: none.
    GIANT_CHECK(f.frame(eyes, {1.0f, 0.0f, 0.0f}).empty() && f.frame(eyes, {0.0f, 0.0f, 1.0f}).empty());
    GIANT_CHECK(f.frame({0.0, 1.6, 0.6}).empty() && !f.press() && f.grown == 0.0); // (2.1 m away; a press with nothing shown does nothing)
    // At arm's length a point just off the middle still counts (within 0.6 m of the line of sight).
    GIANT_CHECK(f.frame({-0.5, 1.6, -1.2}) == "lever");
    // One right behind the eyes (within arm's length) never goes before the one looked at.
    GIANT_CHECK(f.run("set_use", {{"name", "behind"}, {"position", {0, 1.6, 0.3}}}).ok && f.frame(eyes) == "lever");
    GIANT_CHECK(f.run("remove_use", {{"name", "behind"}}).ok);
    // Used: its actions run, as the `use` command does too.
    GIANT_CHECK(f.frame(eyes) == "lever" && f.press() && f.grown == 1.0 && f.uses.runs() == 1 && f.uses.last()->ok);
    r = f.run("use"); // (put by: a command runs no other; answered where the key's press is)
    GIANT_CHECK(r.ok && r.value["used"] == "lever" && f.grown == 1.0 && f.uses.take_asked() && !f.uses.take_asked() && f.press() && f.grown == 2.0);
    GIANT_CHECK(f.run("get_uses", {{"name", "lever"}}).value["points"][0]["playing"]["used"] == 2);
    // Something bad in the view: nothing shown, nothing thrown.
    const float nan = std::nanf("");
    GIANT_CHECK(f.frame(eyes, {nan, 0.0f, 0.0f}).empty() && f.frame({static_cast<double>(nan), 0.0, 0.0}).empty());
    // Play stopped: forgotten.
    f.uses.stop();
    GIANT_CHECK(f.uses.shown().empty() && f.uses.point("lever") == nullptr);
}

GIANT_TEST("uses: once and cooldown, turned off and on for a play, a menu ending a point's actions, a failed action said") {
    Fixture f;
    GIANT_CHECK(f.run("set_use", {{"name", "chest"}, {"position", {0, 1.6, -1}}, {"once", true}, {"actions", Fixture::grow(1)}}).ok);
    GIANT_CHECK(f.start());
    const DVec3 eyes{0.0, 1.6, 0.0};
    GIANT_CHECK(f.frame(eyes) == "chest" && f.press() && f.grown == 1.0);
    GIANT_CHECK(f.uses.shown().empty() && f.frame(eyes).empty() && !f.press()); // (used up: not shown again)
    // A cooldown: gone until it runs out.
    GIANT_CHECK(f.run("set_use", {{"name", "bell"}, {"position", {0, 1.6, -1}}, {"cooldown", 2.0}, {"actions", Fixture::grow(10)}}).ok);
    GIANT_CHECK(f.frame(eyes) == "bell" && f.press() && f.grown == 11.0 && f.frame(eyes, {0.0f, 0.0f, -1.0f}, 1.0).empty());
    GIANT_CHECK(f.frame(eyes, {0.0f, 0.0f, -1.0f}, 1.1) == "bell");
    // A cooldown runs on while a cutscene has the player (nothing shown meanwhile).
    GIANT_CHECK(f.press() && f.frame(eyes).empty());
    f.uses.hide(2.5);
    GIANT_CHECK(f.uses.shown().empty() && f.frame(eyes, {0.0f, 0.0f, -1.0f}, 0.0) == "bell");
    // Another scene since it was found: a press does nothing.
    {
        world::Scene other;
        other.uses = f.state.scene.uses;
        const double grown = f.grown;
        GIANT_CHECK(!f.uses.press(other, f.commands) && f.grown == grown);
    }
    // Off for this play: the saved point untouched; on again.
    GIANT_CHECK(f.run("enable_use", {{"name", "bell"}, {"enabled", false}}).ok && f.uses.shown().empty() && f.state.scene.uses[1].enabled);
    GIANT_CHECK(f.frame(eyes).empty() && f.run("get_uses", {{"name", "bell"}}).value["points"][0]["playing"]["enabled"] == false);
    GIANT_CHECK(f.run("enable_use", {{"name", "bell"}}).ok && f.frame(eyes) == "bell");
    // A saved point that is off, turned on by another's action.
    GIANT_CHECK(f.run("remove_use", {{"all", true}}).ok);
    GIANT_CHECK(f.run("set_use", {{"name", "door"}, {"position", {3, 1.6, -1}}, {"enabled", false}, {"actions", Fixture::grow(1000)}}).ok);
    GIANT_CHECK(f.run("set_use", {{"name", "key"}, {"position", {0, 1.6, -1}},
                                  {"actions", Json::array({{{"command", "enable_use"}, {"args", {{"name", "door"}}}}})}}).ok);
    GIANT_CHECK(f.frame({3.0, 1.6, 0.0}).empty() && f.frame(eyes) == "key" && f.press() && f.uses.last()->ok);
    GIANT_CHECK(f.frame({3.0, 1.6, 0.0}) == "door");
    // A menu opened by the first action: the rest do not run. A failed action is kept as the last.
    GIANT_CHECK(f.run("set_use", {{"name", "sign"}, {"position", {9, 1.6, -1}},
                                  {"actions", Json::array({{{"command", "open_menu"}}, {{"command", "grow"}, {"args", {{"by", 1}}}}})}}).ok);
    const double before = f.grown;
    GIANT_CHECK(f.frame({9.0, 1.6, 0.0}) == "sign" && f.press() && f.menu && f.grown == before);
    f.menu = false;
    GIANT_CHECK(f.run("set_use", {{"name", "note"}, {"position", {20, 1.6, -1}}, {"actions", Json::array({{{"command", "show_toast"}}})}}).ok);
    GIANT_CHECK(f.frame({20.0, 1.6, 0.0}) == "note" && f.press() && !f.uses.last()->ok && f.uses.last()->error == "no UI");
    GIANT_CHECK(f.run("get_uses").value["playing"]["last"]["error"] == "no UI");
    // An action from a file that no point may run does not run.
    world::UsePoint bad;
    bad.name = "trap";
    bad.position = {40.0, 1.6, -1.0};
    bad.actions = {{"save_scene", "{}"}};
    f.state.scene.uses.push_back(bad);
    GIANT_CHECK(f.frame({40.0, 1.6, 0.0}) == "trap" && f.press() && !f.uses.last()->ok);
    GIANT_CHECK(f.run("get_uses", {{"name", "trap"}}).value["points"][0]["actions"][0].contains("refused"));
    // Removed while shown: a press does nothing.
    GIANT_CHECK(f.frame({40.0, 1.6, 0.0}) == "trap" && f.run("remove_use", {{"name", "trap"}}).ok && !f.press());
}

GIANT_TEST("uses: behind a wall unless it may be used through one, without a look, and on an entity where it is drawn") {
    Fixture f;
    GIANT_CHECK(f.run("set_use", {{"name", "lever"}, {"position", {0, 1.6, -1.5}}}).ok);
    GIANT_CHECK(f.run("set_use", {{"name", "far"}, {"position", {0, 1.6, -1.8}}}).ok);
    GIANT_CHECK(f.start());
    const DVec3 eyes{0.0, 1.6, 0.0};
    f.wall = true;
    GIANT_CHECK(f.frame(eyes).empty() && f.uses.sight_checks() == 2); // (both asked for, both hidden)
    GIANT_CHECK(f.run("set_use", {{"name", "far"}, {"through_walls", true}}).ok && f.frame(eyes) == "far");
    f.wall = false;
    GIANT_CHECK(f.frame(eyes, {0.0f, 0.0f, -1.0f}, 0.3) == "lever" && f.uses.sight_checks() == 1); // (the first that can be seen ends the looking)
    // Never more rays a frame than the cap, whatever stands in the view.
    for (int i = 0; i < 20; ++i) {
        GIANT_CHECK(f.run("set_use", {{"name", "n" + std::to_string(i)}, {"position", {0.01 * i, 1.6, -1.0}}}).ok);
    }
    f.wall = true;
    GIANT_CHECK(f.run("set_use", {{"name", "far"}, {"through_walls", false}}).ok && f.frame(eyes).empty());
    GIANT_CHECK(f.uses.sight_checks() == UseState::k_most_sight_checks);
    // Hidden ones do not starve one in plain sight: found hidden, they are left alone a moment and the rays move on.
    GIANT_CHECK(f.run("set_use", {{"name", "open"}, {"position", {0.5, 1.6, -1.0}}}).ok);
    UseWatch watch;
    watch.eyes = eyes;
    watch.blocked = [](const DVec3&, const DVec3& to, u64) { return to.x < 0.45; }; // (all but `open` behind glass)
    bool found = false;
    for (int i = 0; i < 12 && !found; ++i) {
        f.uses.update(f.state.scene, watch, 1.0 / 60.0);
        GIANT_CHECK(f.uses.sight_checks() <= UseState::k_most_sight_checks);
        found = f.uses.shown() == "open";
    }
    GIANT_CHECK(found);
    // One that needs no ray is found though the rays are spent.
    GIANT_CHECK(f.run("remove_use", {{"name", "open"}}).ok && f.run("set_use", {{"name", "far"}, {"through_walls", true}}).ok);
    f.uses.stop();
    f.wall = true;
    GIANT_CHECK(f.frame(eyes) == "far");
    f.wall = false;
    GIANT_CHECK(f.run("remove_use", {{"all", true}}).ok);
    // Without a look: usable from any side, but one looked at goes first.
    GIANT_CHECK(f.run("set_use", {{"name", "bed"}, {"position", {0, 0.5, 1.0}}, {"look", false}}).ok);
    GIANT_CHECK(f.frame(eyes) == "bed"); // (behind the player)
    GIANT_CHECK(f.run("set_use", {{"name", "lamp"}, {"position", {0, 1.6, -1.0}}}).ok && f.frame(eyes) == "lamp");
    GIANT_CHECK(f.frame(eyes, {1.0f, 0.0f, 0.0f}) == "bed");
    GIANT_CHECK(f.run("remove_use", {{"all", true}}).ok);
    // On an entity: in its own space, turned and sized with it, where it is drawn; "$other" is the entity.
    world::Entity door;
    door.name = "door";
    door.transform.position = {10.0, 0.0, 0.0};
    const world::EntityId id = f.state.scene.add(door);
    GIANT_CHECK(f.run("set_use", {{"name", "handle"}, {"position", {0, 1.0, -1.0}}, {"entity", id},
                                  {"actions", Json::array({{{"command", "impact"}, {"args", {{"id", "$other"}}}}})}}).ok);
    GIANT_CHECK(f.frame({10.0, 1.0, 0.0}) == "handle" && f.uses.shown_at().x == 10.0 && f.uses.shown_at().z == -1.0);
    GIANT_CHECK(f.wall_asked_for == id && f.press() && f.hit == std::vector<u64>{id});
    // The physics moves and turns it (a quarter turn about up: -Z goes to -X) and it is twice the size.
    world::Transform moved;
    moved.position = {50.0, 0.0, 0.0};
    moved.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(90.0f));
    moved.scale = {2.0f, 2.0f, 2.0f};
    f.posed[id] = moved;
    GIANT_CHECK(f.frame({10.0, 1.0, 0.0}).empty());
    GIANT_CHECK(f.frame({49.0, 2.0, 0.0}, {-1.0f, 0.0f, 0.0f}) == "handle");
    GIANT_CHECK(std::abs(f.uses.shown_at().x - 48.0) < 1e-4 && std::abs(f.uses.shown_at().y - 2.0) < 1e-4 && std::abs(f.uses.shown_at().z) < 1e-4);
    // Its entity gone (a cell not loaded): not there, and said so.
    f.posed.clear();
    GIANT_CHECK(f.state.scene.remove(id));
    GIANT_CHECK(f.frame({10.0, 1.0, 0.0}).empty() && f.run("get_uses").value["points"][0]["entity_missing"] == true);
}

GIANT_TEST("uses: the use key runs a world's bind while no point is shown, not while one is; the prompt names the key and the label") {
    Fixture f;
    KeyBinds keys;
    GIANT_CHECK(keys.keys.held(PlayerAction::use, Key::e) && keys.keys.held(PlayerAction::use, Key::pad_x) &&
                player_action_name(PlayerAction::use) == "use" && player_action_from_name("use") == PlayerAction::use);
    f.state.scene.key_binds = {{"e", "grow", R"({"by":1})", "she grows"}, {"pad_x", "grow", R"({"by":10})", ""}};
    const auto key = [](Key k) {
        InputEvent e;
        e.type = InputEvent::Type::key;
        e.key = k;
        e.down = true;
        return e;
    };
    GIANT_CHECK(keys.handle_input({key(Key::e), key(Key::pad_x)}, f.state.scene, f.commands, false) == 2 && f.grown == 11.0);
    keys.use_shown = true;
    GIANT_CHECK(keys.handle_input({key(Key::e), key(Key::pad_x)}, f.state.scene, f.commands, false) == 0 && f.grown == 11.0);
    // The player moved use to another key: E is the bind's alone again.
    GIANT_CHECK(keys.keys.set_action(PlayerAction::use, 0, Key::r, f.state.scene.key_binds).empty());
    GIANT_CHECK(keys.handle_input({key(Key::e)}, f.state.scene, f.commands, false) == 1 && f.grown == 12.0);
    GIANT_CHECK(keys.keys.cleaned() == keys.keys);

    GameUi ui(nullptr);
    GIANT_CHECK(ui.prompt().empty());
    ui.set_prompt("e", "open the gate");
    GIANT_CHECK(ui.prompt() == "[E] open the gate");
    ui.set_prompt("pad_x", "");
    GIANT_CHECK(ui.prompt() == "[Pad X]"); // (the engine's English name for the button; no label: the key alone)
    ui.clear_prompt();
    GIANT_CHECK(ui.prompt().empty());
    // A label of many lines or too long (a language's string may be): one short line.
    ui.set_prompt("e", std::string(70, 'a') + "\xC3\xA9");
    GIANT_CHECK(ui.prompt().size() == 4 + 72);
    auto strings = std::make_shared<ui::Values::Strings>();
    (*strings)["use.long"] = std::string(100, 'x') + "\n" + std::string(100, 'y') + "\xC3\xA9";
    ui.values.set_strings(strings);
    ui.set_prompt("e", "{#use.long}");
    GIANT_CHECK(ui.prompt().size() <= 160 && ui.prompt().find('\n') == std::string::npos && ui.prompt().find("x y") != std::string::npos);

    // press_key's press of the use key is held as a real one: no bind while a point is shown.
    KeyBinds told;
    told.use_shown = true;
    const double grown = f.grown;
    GIANT_CHECK(told.press(Key::e) && told.handle_input({}, f.state.scene, f.commands, false) == 0 && f.grown == grown);
    told.use_shown = false;
    GIANT_CHECK(told.press(Key::e) && told.handle_input({}, f.state.scene, f.commands, false) == 1 && f.grown == grown + 1.0);

    // A settings file from before the use move, with E and a pad's X on other moves: use takes free keys.
    std::vector<std::string> problems;
    const GameMenus::Settings old = settings_from_text(R"({"keys": {"forward": ["e"], "jump": ["space", "", "pad_x"]}})", problems);
    const auto& use = old.keys.actions[static_cast<usize>(PlayerAction::use)];
    GIANT_CHECK(problems.empty() && old.keys.action_of(Key::e) == PlayerAction::forward && old.keys.action_of(Key::pad_x) == PlayerAction::jump);
    GIANT_CHECK(use[0] == Key::f && use[2] == Key::pad_y && old.keys.cleaned() == old.keys);
    // One that has use already is read as it is.
    const GameMenus::Settings kept = settings_from_text(R"({"keys": {"use": ["r"]}})", problems);
    GIANT_CHECK(kept.keys.actions[static_cast<usize>(PlayerAction::use)][0] == Key::r && kept.keys.actions[static_cast<usize>(PlayerAction::use)][2] == Key::pad_x);
}

GIANT_TEST("uses stress: the most points a scene may have, a third on moving entities, found in a few microseconds a frame") {
    Fixture f;
    u32 seed = 11;
    const auto rnd = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<double>(seed >> 8) / static_cast<double>(1u << 24);
    };
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 342; ++i) {
        world::Entity e;
        e.name = "e" + std::to_string(i);
        e.transform.position = {rnd() * 200.0, 0.0, rnd() * 200.0};
        ids.push_back(f.state.scene.add(e));
        f.posed[ids.back()] = e.transform;
    }
    for (usize i = 0; i < world::k_max_uses; ++i) {
        world::UsePoint u;
        u.name = "p" + std::to_string(i);
        if (i % 3 == 0) {
            u.entity = ids[(i / 3) % ids.size()];
            u.position = {0.0, 1.0, 0.0};
        } else {
            u.position = {rnd() * 200.0, 1.6, rnd() * 200.0};
        }
        u.reach = i % 50 == 0 ? 1000.0f : 3.0f; // (some reach across the whole map: always candidates)
        u.label = "{#use.thing}";
        u.actions = {{"grow", R"({"by":1})"}};
        f.state.scene.uses.push_back(u);
    }
    GIANT_CHECK(f.run("set_use", {{"name", "one too many"}, {"position", {0, 0, 0}}}).ok == false);
    f.wall = true; // (the worst: every candidate hidden, so the cap of rays is spent each frame)
    double worst = 0.0, total = 0.0;
    constexpr int k_frames = 200;
    usize shown = 0;
    for (int frame = 0; frame < k_frames; ++frame) {
        if (frame == k_frames / 2) f.wall = false;
        for (auto& [id, t] : f.posed) t.position.x += (rnd() - 0.5) * 0.5;
        const DVec3 eyes{rnd() * 200.0, 1.6, rnd() * 200.0};
        const float a = static_cast<float>(rnd() * 6.2831853);
        const auto t0 = std::chrono::steady_clock::now();
        const std::string& now = f.frame(eyes, {std::sin(a), 0.0f, -std::cos(a)});
        if (!now.empty() && frame % 4 == 0) (void)f.press();
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        worst = std::max(worst, us);
        total += us;
        shown += now.empty() ? 0u : 1u;
        GIANT_CHECK(f.uses.sight_checks() <= UseState::k_most_sight_checks);
    }
    std::printf("    1024 use points (342 on moving entities): %.1f us a frame on average, worst %.1f us; shown in %zu of %d frames, %llu actions run\n",
                total / k_frames, worst, shown, k_frames, static_cast<unsigned long long>(f.uses.runs()));
    GIANT_CHECK(shown > 0 && f.uses.runs() > 0 && f.grown == static_cast<double>(f.uses.runs()));
    // Checked against a plain look at every point: what is shown can be used by the rules.
    f.wall = false;
    const DVec3 eyes{100.0, 1.6, 100.0};
    const std::string now = f.frame(eyes);
    if (!now.empty()) {
        const DVec3 d = f.uses.shown_at() - eyes;
        const auto it = std::find_if(f.state.scene.uses.begin(), f.state.scene.uses.end(), [&](const world::UsePoint& u) { return u.name == now; });
        GIANT_CHECK(it != f.state.scene.uses.end() && std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) <= static_cast<double>(it->reach) + 1e-6);
    }
}
