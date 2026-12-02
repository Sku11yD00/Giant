// Keys that run commands while playing: bound, replaced, unbound, undone,
// refused; pressed (once a press, not with a modifier, not while a text
// field has the keys); a press whose command fails; a bind that changes
// the binds.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"

#include "giant_test.h"

#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::InputEvent;
using platform::Key;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    KeyBinds keys;
    EditorState state;
    Fixture() {
        state.key_binds = &keys;
        register_scene_commands(commands, state);
        register_key_bind_commands(commands, state);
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
        return keys.handle_input(events, state.scene, commands, ui_has_keyboard);
    }
};

} // namespace

GIANT_TEST("key binds: every key has a name that finds it again, and the player's own are kept from binds") {
    for (u16 i = 1; i < static_cast<u16>(Key::count); ++i) {
        const Key k = static_cast<Key>(i);
        const std::string_view name = key_name(k);
        GIANT_CHECK(!name.empty() && name.size() <= 16 && key_from_name(name) == k);
        GIANT_CHECK(world::key_bind_problem({std::string(name), "grow", "{}"}).empty());
    }
    GIANT_CHECK(key_name(Key::unknown).empty() && key_name(Key::count).empty());
    GIANT_CHECK(!key_from_name("") && !key_from_name("G") && !key_from_name("n1") && !key_from_name("f13"));
    GIANT_CHECK(key_from_name("1") == Key::n1 && key_from_name("delete") == Key::del && key_from_name("f12") == Key::f12);
    for (const Key k : {Key::w, Key::a, Key::s, Key::d, Key::c, Key::space, Key::escape, Key::left_shift, Key::right_alt}) {
        GIANT_CHECK(key_kept_from_binds(k));
    }
    GIANT_CHECK(!key_kept_from_binds(Key::g) && !key_kept_from_binds(Key::f1) && !key_kept_from_binds(Key::tab));
}

GIANT_TEST("key bind commands: a key is bound, replaced, read, unbound and undone, and what cannot be is refused") {
    Fixture f;
    ai::CommandResult r = f.run("get_key_binds");
    GIANT_CHECK(r.ok && r.value["binds"].empty() && r.value["most"] == 64 && r.value["presses"] == 0 && !r.value.contains("last"));
    r = f.run("bind_key", {{"key", "g"}, {"command", "create_entity"}, {"args", {{"shape", "cube"}}}});
    GIANT_CHECK(r.ok && r.value["binds"].size() == 1 && r.value["binds"][0]["key"] == "g" &&
                r.value["binds"][0]["command"] == "create_entity" && r.value["binds"][0]["args"]["shape"] == "cube");
    // Kept by key; no args is an empty object.
    GIANT_CHECK(f.run("bind_key", {{"key", "f1"}, {"command", "get_camera"}}).ok);
    GIANT_CHECK(f.run("bind_key", {{"key", "1"}, {"command", "get_key_binds"}}).ok);
    r = f.run("get_key_binds");
    GIANT_CHECK(r.value["binds"].size() == 3 && r.value["binds"][0]["key"] == "1" && r.value["binds"][1]["key"] == "f1" &&
                r.value["binds"][2]["key"] == "g" && r.value["binds"][1]["args"] == Json::object());
    GIANT_CHECK((f.state.scene.key_binds[1] == world::KeyBind{"f1", "get_camera", "{}"}));
    // Bound again: replaced, one undo step.
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "create_entity"}, {"args", {{"shape", "sphere"}}}}).ok);
    GIANT_CHECK(f.state.scene.key_binds.size() == 3 && f.state.scene.key_binds[2].args == R"({"shape":"sphere"})");
    GIANT_CHECK(f.run("undo").ok && f.state.scene.key_binds[2].args == R"({"shape":"cube"})");
    GIANT_CHECK(f.run("redo").ok && f.state.scene.key_binds[2].args == R"({"shape":"sphere"})");
    // Refused, and nothing changed: no such key, the player's own, no such command, args the command does not take, not for a key.
    const std::vector<world::KeyBind> before = f.state.scene.key_binds;
    GIANT_CHECK(!f.run("bind_key", {{"key", "f13"}, {"command", "get_camera"}}).ok);
    GIANT_CHECK(!f.run("bind_key", {{"key", "G"}, {"command", "get_camera"}}).ok);
    for (const char* own : {"w", "a", "s", "d", "c", "space", "escape", "left_shift", "right_ctrl"}) {
        GIANT_CHECK(!f.run("bind_key", {{"key", own}, {"command", "get_camera"}}).ok);
    }
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", "no_such_command"}}).ok);
    r = f.run("bind_key", {{"key", "h"}, {"command", "create_entity"}, {"args", {{"shape", 7}}}});
    GIANT_CHECK(!r.ok && r.error.find("create_entity does not take these args") != std::string::npos);
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", "create_entity"}, {"args", {{"shape", "cube"}, {"name", std::string(3000, 'x')}}}}).ok);
    for (const char* no : {"undo", "redo", "bind_key", "unbind_key"}) {
        GIANT_CHECK(!f.run("bind_key", {{"key", "h"}, {"command", no}}).ok);
    }
    GIANT_CHECK(!f.run("bind_key", {{"key", "h"}}).ok && !f.run("bind_key", {{"command", "get_camera"}}).ok);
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
        const bool ok = f.run("bind_key", {{"key", std::string(key_name(static_cast<Key>(i)))}, {"command", "get_camera"}}).ok;
        GIANT_CHECK(ok == (bound < world::k_max_key_binds));
        if (ok) ++bound;
    }
    GIANT_CHECK(bound == world::k_max_key_binds && f.state.scene.key_binds.size() == world::k_max_key_binds);
    // (One already bound is still replaced.)
    GIANT_CHECK(f.run("bind_key", {{"key", f.state.scene.key_binds[0].key}, {"command", "get_key_binds"}}).ok);
    // A scene saved and loaded has them.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() && loaded.key_binds == f.state.scene.key_binds);
}

GIANT_TEST("key binds: a bound key's command runs once a press, off the undo history, and not when it should not") {
    Fixture f;
    GIANT_CHECK(f.run("bind_key", {{"key", "g"}, {"command", "create_entity"}, {"args", {{"shape", "cube"}, {"name", "made"}}}}).ok);
    const auto made = [&] { return f.state.scene.entities().size(); };
    const usize undo_steps = f.commands.undo_names().size();
    // Nothing bound to it, a release, the system repeating a held key, a modifier down, a text field with the keys: nothing.
    GIANT_CHECK(f.press({Fixture::key(Key::h)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, false)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, true)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, false, platform::modifier::ctrl)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, false, platform::modifier::alt)}) == 0);
    GIANT_CHECK(f.press({Fixture::key(Key::g)}, true) == 0);
    InputEvent text;
    text.type = InputEvent::Type::text;
    text.text = "g";
    GIANT_CHECK(f.press({text}) == 0);
    GIANT_CHECK(made() == 0 && f.keys.presses() == 0 && !f.keys.last());
    // A press (shift held is still a press): once, and nothing to undo.
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 1 && made() == 1);
    GIANT_CHECK(f.press({Fixture::key(Key::g, true, false, platform::modifier::shift), Fixture::key(Key::g, true, true), Fixture::key(Key::g, false)}) == 1);
    GIANT_CHECK(made() == 2 && f.keys.presses() == 2 && f.commands.undo_names().size() == undo_steps);
    ai::CommandResult r = f.run("get_key_binds");
    GIANT_CHECK(r.value["presses"] == 2 && r.value["last"]["key"] == "g" && r.value["last"]["command"] == "create_entity" &&
                r.value["last"]["ok"] == true && !r.value["last"].contains("error"));
    // Two keys in one frame, in order.
    GIANT_CHECK(f.run("bind_key", {{"key", "x"}, {"command", "delete_entities"}, {"args", {{"ids", Json::array({1})}}}}).ok);
    GIANT_CHECK(f.press({Fixture::key(Key::g), Fixture::key(Key::x)}) == 2 && made() == 2 && f.state.scene.find(1) == nullptr);
    // A command that fails: said, and the next press is tried again.
    GIANT_CHECK(f.press({Fixture::key(Key::x)}) == 1);
    r = f.run("get_key_binds");
    GIANT_CHECK(r.value["last"]["key"] == "x" && r.value["last"]["ok"] == false && !r.value["last"]["error"].get<std::string>().empty());
    GIANT_CHECK(f.press({Fixture::key(Key::x)}) == 1 && f.keys.presses() == 6 && made() == 2);
    // Args that are no object (a file by hand): said, nothing run.
    f.state.scene.key_binds.push_back({"z", "create_entity", "{nonsense"});
    GIANT_CHECK(f.press({Fixture::key(Key::z)}) == 1 && made() == 2 && f.keys.last() && !f.keys.last()->ok);
    // A bound command that takes every bind away under the key that ran it.
    f.state.scene.key_binds.back() = {"z", "unbind_key", R"({"all":true})"};
    GIANT_CHECK(f.press({Fixture::key(Key::z), Fixture::key(Key::g)}) == 1 && f.state.scene.key_binds.empty() && f.keys.last()->ok);
    // No binds: nothing.
    GIANT_CHECK(f.press({Fixture::key(Key::g)}) == 0 && made() == 2);
}
