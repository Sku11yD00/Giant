// Keys that run commands while playing: bound, replaced, unbound, undone,
// refused; pressed (once a press, not with a modifier, not while a text
// field has the keys, none after one that ended play); a press whose
// command fails; binds from a file that bind_key would not have made.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::InputEvent;
using platform::Key;

namespace {

// The key bind commands over stand-ins for what keys may run: `grow` (adds
// `by` to `grown`; fails over 100), `speak` (counts), `open_menu` (ends
// what may run), and `save_scene`, which no key may run.
struct Fixture {
    ai::CommandRegistry commands;
    KeyBinds keys;
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    double grown = 0.0;
    u32 spoken = 0;
    u32 saved = 0;
    bool menu = false;
    Fixture() {
        state.key_binds = &keys;
        state.play = &play;
        register_key_bind_commands(commands, state);
        add("grow", Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"by"}},
                         {"properties", {{"by", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}}}}},
            [this](const Json& args, ai::CommandContext&) {
                if (grown + args["by"].get<double>() > 100.0) return ai::CommandResult::failure("too big");
                grown += args["by"].get<double>();
                return ai::CommandResult::success();
            });
        add("speak", Json{{"type", "object"}, {"additionalProperties", false}}, [this](const Json&, ai::CommandContext&) {
            ++spoken;
            return ai::CommandResult::success();
        });
        add("open_menu", Json{{"type", "object"}, {"additionalProperties", false}}, [this](const Json&, ai::CommandContext&) {
            menu = true;
            return ai::CommandResult::success();
        });
        add("save_scene", Json{{"type", "object"}, {"additionalProperties", false}}, [this](const Json&, ai::CommandContext&) {
            ++saved;
            return ai::CommandResult::success();
        });
    }
    void add(const char* name, Json schema, std::function<ai::CommandResult(const Json&, ai::CommandContext&)> run_it) {
        GIANT_CHECK(commands.add({name, "A stand-in.", std::move(schema), false, std::move(run_it)}));
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    static InputEvent key(Key k, bool down = true, bool repeat = false, u8 modifiers = 0) {
        InputEvent e;
        e.type = InputEvent::Type::key;
        e.key = k;
        e.down = down;
        e.repeat = repeat;
        e.modifiers = modifiers;
        return e;
    }
    u32 press(std::vector<InputEvent> events, bool ui_has_keyboard = false) {
        return keys.handle_input(events, state.scene, commands, ui_has_keyboard, [this] { return !menu; });
    }
};

} // namespace

GIANT_TEST("key binds: every key has a name that finds it again, and the player's own are kept from binds") {
    for (u16 i = 1; i < static_cast<u16>(Key::count); ++i) {
        const Key k = static_cast<Key>(i);
        const std::string_view name = key_name(k);
        GIANT_CHECK(!name.empty() && name.size() <= 16 && key_from_name(name) == k);
        GIANT_CHECK(world::key_bind_problem({std::string(name), "grow", "{}", ""}).empty());
        GIANT_CHECK(key_bind_refusal({std::string(name), "grow", "{}", ""}).empty() == !key_kept_from_binds(k));
    }
    GIANT_CHECK(key_name(Key::unknown).empty() && key_name(Key::count).empty());
    GIANT_CHECK(!key_from_name("") && !key_from_name("G") && !key_from_name("n1") && !key_from_name("f13"));
    GIANT_CHECK(key_from_name("1") == Key::n1 && key_from_name("delete") == Key::del && key_from_name("f12") == Key::f12);
    GIANT_CHECK(key_from_name("q") == Key::q && key_from_name("left") == Key::left && key_from_name("enter") == Key::enter);
    for (const Key k : {Key::w, Key::a, Key::s, Key::d, Key::c, Key::space, Key::escape, Key::left_shift, Key::right_alt}) {
        GIANT_CHECK(key_kept_from_binds(k));
    }
    GIANT_CHECK(!key_kept_from_binds(Key::g) && !key_kept_from_binds(Key::f1) && !key_kept_from_binds(Key::tab));
    // What a key may run: what a game does as it is played, nothing else.
    for (const char* yes : {"grow", "order", "ride", "dismount", "follow", "pick_up", "put_down", "speak", "show_toast", "save_game"}) {
        GIANT_CHECK(key_may_run(yes));
    }
    for (const char* no : {"undo", "redo", "bind_key", "unbind_key", "press_key", "save_scene", "save_world", "new_scene", "load_scene",
                           "open_world", "package_game", "quit_editor", "chat_send", "enable_mod", "record_audio", "delete_save",
                           "capture_screenshot", "import_mesh", "load_scripts", "get_key_binds", "set_time", "set_weather",
                           "clear_weather", "set_entity", "", "grow "}) {
        GIANT_CHECK(!key_may_run(no));
    }
    GIANT_CHECK(!key_bind_refusal({"g", "save_scene", "{}", ""}).empty() && !key_bind_refusal({"f13", "grow", "{}", ""}).empty());
    for (const std::string_view name : key_commands()) GIANT_CHECK(key_may_run(name));
    // Nor with args that have a command do all its work at once, or that are no object.
    GIANT_CHECK(key_bind_refusal({"g", "save_game", R"({"name":"quick"})", ""}).empty());
    for (const char* args : {R"({"name":"quick","wait":true})", R"({"force":false})", R"({"resolve":true})", "[]", "{nonsense"}) {
        GIANT_CHECK(!key_bind_refusal({"g", "save_game", args, ""}).empty());
    }
}

GIANT_TEST("key bind commands: a key is bound, replaced, read, unbound and undone, and what cannot be is refused") {
    Fixture f;
    ai::CommandResult r = f.run("get_key_binds");
    GIANT_CHECK(r.ok && r.value["binds"].empty() && r.value["most"] == 64 && r.value["presses"] == 0 && !r.value.contains("last"));
    GIANT_CHECK(r.value["commands"].size() == key_commands().size() && r.value["commands"][0] == "grow");
    r = f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 2}}}});
    GIANT_CHECK(r.ok && r.value["binds"].size() == 1 && r.value["binds"][0]["key"] == "g" && r.value["binds"][0]["command"] == "grow" &&
                r.value["binds"][0]["args"]["by"] == 2 && !r.value["binds"][0].contains("refused"));
    // Kept by key; no args is an empty object.
    GIANT_CHECK(f.run("bind_key", {{"key", "f1"}, {"command", "speak"}}).ok);
    // What a player breaks things with.
    for (const char* tool : {"swing", "explode", "plant_explosive", "detonate"}) GIANT_CHECK(key_may_run(tool));
    GIANT_CHECK(f.run("bind_key", {{"key", "1"}, {"command", "open_menu"}}).ok);
    r = f.run("get_key_binds");
    GIANT_CHECK(r.value["binds"].size() == 3 && r.value["binds"][0]["key"] == "1" && r.value["binds"][1]["key"] == "f1" &&
                r.value["binds"][2]["key"] == "g" && r.value["binds"][1]["args"] == Json::object());
    GIANT_CHECK((f.state.scene.key_binds[1] == world::KeyBind{"f1", "speak", "{}", ""}));
    // Bound again: replaced, one undo step; bound as it is: no step at all.
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 5}}}}).ok);
    GIANT_CHECK(f.state.scene.key_binds.size() == 3 && f.state.scene.key_binds[2].args == R"({"by":5})");
    const usize steps = f.commands.undo_names().size();
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 5}}}}).ok && f.commands.undo_names().size() == steps);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.key_binds[2].args == R"({"by":2})");
    GIANT_CHECK(f.run("redo").ok && f.state.scene.key_binds[2].args == R"({"by":5})");
    // A label, said by get_key_binds; too long, or on two lines, refused.
    r = f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 2}}}, {"label", "she grows"}});
    GIANT_CHECK(r.ok && r.value["binds"][2]["label"] == "she grows" && !r.value["binds"][0].contains("label"));
    GIANT_CHECK(f.state.scene.key_binds[2].label == "she grows");
    GIANT_CHECK(!f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"label", std::string(81, 'x')}}).ok);
    GIANT_CHECK(!f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"label", "two\nlines"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.key_binds[2].label.empty());
    // Refused, and nothing changed: no such key, the player's own, no such command, one no key may run, args the command does not take.
    const std::vector<world::KeyBind> before = f.state.scene.key_binds;
    GIANT_CHECK(!f.run("bind_key", {{"key", "f13"}, {"command", "speak"}}).ok);
    GIANT_CHECK(!f.run("bind_key", {{"key", "G"}, {"command", "speak"}}).ok);
    for (const char* own : {"w", "a", "s", "d", "c", "space", "escape", "left_shift", "right_ctrl"}) {
        GIANT_CHECK(!f.run("bind_key", {{"key", own}, {"command", "speak"}}).ok);
    }
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", "no_such_command"}}).ok);
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", "order"}}).ok); // (one a key may run, but not here)
    for (const char* no : {"save_scene", "undo", "redo", "bind_key", "unbind_key", "press_key", "get_key_binds"}) {
        r = f.run("bind_key", {{"key", "h"}, {"command", no}});
        GIANT_CHECK(!r.ok && r.error.find("is not for a key") != std::string::npos);
    }
    r = f.run("bind_key", {{"key", "h"}, {"command", "grow"}, {"args", {{"by", "much"}}}});
    GIANT_CHECK(!r.ok && r.error.find("grow does not take these args") != std::string::npos);
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", "grow"}}).ok); // (`by` is needed)
    r = f.run("bind_key", {{"key", "h"}, {"command", "speak"}, {"args", {{"wait", true}}}});
    GIANT_CHECK(!r.ok && r.error.find("`wait` is not for a key") != std::string::npos);
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}}).ok && !f.run("bind_key", {{"command", "speak"}}).ok);
    GIANT_CHECK(f.state.scene.key_binds == before);
    // Unbound: one, one that is not bound, neither or both asked, all; undone.
    GIANT_CHECK(f.run("unbind_key", {{"key", "f1"}}).ok && f.state.scene.key_binds.size() == 2);
    GIANT_CHECK(!f.run("unbind_key", {{"key", "f1"}}).ok && !f.run("unbind_key").ok);
    GIANT_CHECK(!f.run("unbind_key", {{"key", "g"}, {"all", true}}).ok && f.state.scene.key_binds.size() == 2);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.key_binds == before);
    r = f.run("unbind_key", {{"all", true}});
    GIANT_CHECK(r.ok && r.value["binds"].empty() && f.state.scene.key_binds.empty());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.key_binds == before);
    // No more than there may be.
    GIANT_CHECK(f.run("unbind_key", {{"all", true}}).ok);
    u32 bound = 0;
    for (u16 i = 1; i < static_cast<u16>(Key::count); ++i) {
        if (key_kept_from_binds(static_cast<Key>(i))) continue;
        const bool ok = f.run("bind_key", {{"key", std::string(key_name(static_cast<Key>(i)))}, {"command", "speak"}}).ok;
        GIANT_CHECK(ok == (bound < world::k_max_key_binds));
        if (ok) ++bound;
    }
    GIANT_CHECK(bound == world::k_max_key_binds && f.state.scene.key_binds.size() == world::k_max_key_binds);
    // (One already bound is still replaced.)
    GIANT_CHECK(f.run("bind_key", {{"key", f.state.scene.key_binds[0].key}, {"command", "open_menu"}}).ok);
    // A scene saved and loaded has them.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() && loaded.key_binds == f.state.scene.key_binds);
}

GIANT_TEST("key bind commands: a key a file bound in another order is replaced, not bound twice") {
    Fixture f;
    GIANT_CHECK(!world::load_scene(R"({"format": "giant-scene", "version": 1, "key_binds": [
        {"key": "g", "command": "grow", "args": {"by": 1}}, {"key": "f1", "command": "speak"}]})", f.state.scene).has_value());
    GIANT_CHECK(f.state.scene.key_binds.size() == 2 && f.state.scene.key_binds[0].key == "f1"); // (by key, once loaded)
    // (And one put there out of order by code.)
    f.state.scene.key_binds = {{"g", "grow", R"({"by":1})", ""}, {"f1", "speak", "{}", ""}};
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 3}}}}).ok);
    GIANT_CHECK(f.state.scene.key_binds.size() == 2 && f.state.scene.key_binds[0].key == "f1" && f.state.scene.key_binds[1].args == R"({"by":3})");
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() && loaded.key_binds == f.state.scene.key_binds);
}

GIANT_TEST("key binds: a bound key's command runs once a press, off the undo history, and not when it should not") {
    Fixture f;
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 40}}}}).ok);
    const usize undo_steps = f.commands.undo_names().size();
    // Nothing bound to it, a release, the system repeating a held key, ctrl, alt or super down, a text field with the keys: nothing.
    GIANT_CHECK(f.press({Fixture::key(Key::h)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, false)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, true)}) == 0);
    for (const u8 held : {platform::modifier::ctrl, platform::modifier::alt, platform::modifier::super}) {
        GIANT_CHECK(f.press({Fixture::key(Key::g, true, false, held)}) == 0);
    }
    GIANT_CHECK(f.press({Fixture::key(Key::g)}, true) == 0);
    InputEvent text;
    text.type = InputEvent::Type::text;
    text.text = "g";
    GIANT_CHECK(f.press({text}) == 0);
    GIANT_CHECK(f.grown == 0.0 && f.keys.presses() == 0 && !f.keys.last());
    // A press (shift held is still a press): once, and nothing to undo.
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 1 && f.grown == 40.0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, false, platform::modifier::shift), Fixture::key(Key::g, true, true), Fixture::key(Key::g, false)}) == 1);
    GIANT_CHECK(f.grown == 80.0 && f.keys.presses() == 2 && f.commands.undo_names().size() == undo_steps);
    ai::CommandResult r = f.run("get_key_binds");
    GIANT_CHECK(r.value["presses"] == 2 && r.value["last"]["key"] == "g" && r.value["last"]["command"] == "grow" &&
                r.value["last"]["ok"] == true && !r.value["last"].contains("error"));
    // A command that fails: said, and the next press is tried again.
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 1 && f.grown == 80.0);
    r = f.run("get_key_binds");
    GIANT_CHECK(r.value["last"]["key"] == "g" && r.value["last"]["ok"] == false && r.value["last"]["error"] == "too big");
    f.grown = 0.0;
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 1 && f.grown == 40.0 && f.keys.last()->ok && f.keys.presses() == 4);
    // Two keys in one frame, in order; none after one whose command ended what may run.
    GIANT_CHECK(f.run("bind_key", {{"key", "x"}, {"command", "speak"}}).ok && f.run("bind_key", {{"key", "m"}, {"command", "open_menu"}}).ok);
    f.grown = 0.0;
    GIANT_CHECK(f.press({Fixture::key(Key::g), Fixture::key(Key::x)}) == 2 && f.grown == 40.0 && f.spoken == 1);
    GIANT_CHECK(f.press({Fixture::key(Key::x), Fixture::key(Key::m), Fixture::key(Key::x), Fixture::key(Key::g)}) == 2);
    GIANT_CHECK(f.spoken == 2 && f.menu && f.grown == 40.0);
    GIANT_CHECK(f.press({Fixture::key(Key::x)}) == 0 && f.spoken == 2);
    f.menu = false;
    // A command that is gone by the press, and args it no longer takes: said, nothing run.
    f.state.scene.key_binds = {{"j", "ride", "{}", ""}, {"k", "grow", R"({"by":"much"})", ""}, {"z", "grow", "{nonsense", ""}};
    GIANT_CHECK(f.press({Fixture::key(Key::j)}) == 1 && !f.keys.last()->ok && f.keys.last()->error.find("unknown command") != std::string::npos);
    GIANT_CHECK(f.press({Fixture::key(Key::k)}) == 1 && !f.keys.last()->ok && f.grown == 40.0);
    GIANT_CHECK(f.press({Fixture::key(Key::z)}) == 1 && !f.keys.last()->ok && f.grown == 40.0);
    // No binds: nothing.
    f.state.scene.key_binds.clear();
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 0 && f.grown == 40.0);
}

GIANT_TEST("key binds: what a file binds that bind_key would refuse does not run, and is shown as refused") {
    Fixture f;
    // A scene's file is data from anywhere: the player's own key, a command no key may run, a key there is none of.
    const auto error = world::load_scene(R"({"format": "giant-scene", "version": 1, "key_binds": [
        {"key": "w", "command": "speak"}, {"key": "g", "command": "save_scene"}, {"key": "k0", "command": "speak"},
        {"key": "h", "command": "speak"}, {"key": "j", "command": "speak", "args": {"wait": true}}]})", f.state.scene);
    GIANT_CHECK(!error.has_value() && f.state.scene.key_binds.size() == 5);
    GIANT_CHECK(f.press({Fixture::key(Key::j)}) == 1 && f.spoken == 0 && !f.keys.last()->ok);
    GIANT_CHECK(f.press({Fixture::key(Key::w)}) == 0 && f.spoken == 0); // (the player's move's key: no bind's)
    // Moved off it by the player, w is free: the bind there is answered, and still refused.
    f.keys.keys.actions[0] = {Key::up, Key::unknown};
    GIANT_CHECK(f.press({Fixture::key(Key::w)}) == 1 && f.spoken == 0 && !f.keys.last()->ok);
    f.keys.keys = PlayerKeys::defaults();
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 1 && f.saved == 0 && !f.keys.last()->ok &&
                f.keys.last()->error.find("is not for a key") != std::string::npos);
    GIANT_CHECK(f.press({Fixture::key(Key::h)}) == 1 && f.spoken == 1 && f.keys.last()->ok);
    const ai::CommandResult r = f.run("get_key_binds");
    u32 refused = 0;
    for (const Json& b : r.value["binds"]) {
        GIANT_CHECK(b.contains("refused") == (b["key"] != "h"));
        if (b.contains("refused")) ++refused;
    }
    GIANT_CHECK(refused == 4);
}

GIANT_TEST("key bind commands: press_key presses a bound key as the player would, only in play") {
    Fixture f;
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "grow"}, {"args", {{"by", 10}}}}).ok);
    // Not playing: refused.
    GIANT_CHECK(!f.run("press_key", {{"key", "g"}}).ok && f.keys.waiting() == 0);
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation) && f.play.playing());
    // Not bound, or no key: refused. Bound: it waits for the frame's keys, and nothing ran yet.
    GIANT_CHECK(!f.run("press_key", {{"key", "h"}}).ok && !f.run("press_key", {{"key", "f13"}}).ok && !f.run("press_key").ok);
    ai::CommandResult r = f.run("press_key", {{"key", "g"}});
    GIANT_CHECK(r.ok && r.value["waiting"] == 1 && f.grown == 0.0);
    GIANT_CHECK(f.run("press_key", {{"key", "g"}}).value["waiting"] == 2);
    // The frame: both run, though a text field has the keys (told, not typed).
    GIANT_CHECK(f.press({}, true) == 2 && f.grown == 20.0 && f.keys.waiting() == 0 && f.keys.presses() == 2);
    // Under a menu: dropped, not kept for later.
    GIANT_CHECK(f.run("press_key", {{"key", "g"}}).ok);
    f.menu = true;
    GIANT_CHECK(f.press({}) == 0 && f.keys.waiting() == 0);
    f.menu = false;
    GIANT_CHECK(f.press({}) == 0 && f.grown == 20.0);
    // No more wait than may; dropped when told.
    for (usize i = 0; i < KeyBinds::k_most_waiting; ++i) GIANT_CHECK(f.run("press_key", {{"key", "g"}}).ok);
    GIANT_CHECK(!f.run("press_key", {{"key", "g"}}).ok && f.keys.waiting() == KeyBinds::k_most_waiting);
    f.keys.drop_waiting();
    GIANT_CHECK(f.keys.waiting() == 0 && f.press({}) == 0 && f.grown == 20.0);
    f.play.stop(f.state.camera);
}
