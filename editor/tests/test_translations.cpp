// The game's text in other languages: "{#key}" in the game UI's text, the
// picked language over the game's own over the engine's English, kept with
// the world, its commands (undoable); made again only on a change; 32
// languages of 16384 strings kept cheap.
#include "../src/editor_commands.h"
#include "../src/translations.h"

#include "giant_test.h"

#include "giant/ui/font.h"
#include "giant/ui/screen.h"
#include "giant/world/scene.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

world::Language language(std::string code, std::string name, std::initializer_list<std::pair<const std::string, std::string>> strings) {
    world::Language l;
    l.code = std::move(code);
    l.name = std::move(name);
    l.strings = strings;
    return l;
}

} // namespace

GIANT_TEST("translations: {#key} fills in the language's text, its own values too; a key it has not shows as the key") {
    ui::Values v;
    GIANT_CHECK(ui::fill_text("[{#menu.resume}]", v) == "[menu.resume]"); // (no strings: the key)
    auto strings = std::make_shared<ui::Values::Strings>();
    (*strings)["menu.resume"] = "Reprendre";
    (*strings)["more"] = "et {n} de plus, {#menu.resume} {{ok}}";
    v.set_strings(strings);
    v.set("n", 3.0);
    GIANT_CHECK(ui::fill_text("[{#menu.resume}]", v) == "[Reprendre]");
    // Values inside a string filled in; a "{#...}" inside one left as it is (no loops); braces doubled kept.
    GIANT_CHECK(ui::fill_text("{#more}", v) == "et 3 de plus, {#menu.resume} {ok}");
    GIANT_CHECK(ui::fill_text("{#missing.key}", v) == "missing.key");
    // A screen lays out again when the strings change (and only then).
    std::string error;
    const std::unique_ptr<ui::Screen> screen = ui::Screen::load(R"({"type": "panel", "children": [{"type": "text", "id": "t", "text": "{#menu.resume}"}]})", error);
    GIANT_CHECK(screen != nullptr);
    std::string font_error;
    const std::unique_ptr<ui::Font> font = ui::Font::load_default(font_error);
    GIANT_CHECK(font != nullptr);
    if (screen == nullptr || font == nullptr) return;
    screen->lay_out(*font, v, {1920.0f, 1080.0f}, 1.0f);
    GIANT_CHECK(screen->find("t")->shown_text == "Reprendre");
    auto english = std::make_shared<ui::Values::Strings>();
    (*english)["menu.resume"] = "Resume";
    v.set_strings(english);
    screen->lay_out(*font, v, {1920.0f, 1080.0f}, 1.0f);
    GIANT_CHECK(screen->find("t")->shown_text == "Resume");
}

GIANT_TEST("translations: the picked language over the game's own over the engine's; made again only on a change") {
    world::Scene scene;
    ui::Values values;
    Translations t;
    t.update(scene, 1, "", values);
    GIANT_CHECK(t.language().empty() && t.text("menu.resume") == "Resume" && values.string("menu.paused") != nullptr);
    scene.languages = {language("en", "English", {{"line.hello", "Hello"}, {"line.bye", "Bye"}}),
                       language("fr", "Français", {{"line.hello", "Bonjour"}, {"menu.resume", "Reprendre"}})};
    ++scene.languages_revision;
    t.update(scene, 1, "fr", values);
    GIANT_CHECK(t.language() == "fr" && ui::fill_text("{#line.hello} {#line.bye} {#menu.resume} {#menu.quit}", values) ==
                                            "Bonjour Bye Reprendre Quit");
    const u64 builds = t.builds();
    for (int i = 0; i < 1000; ++i) t.update(scene, 1, "fr", values);
    GIANT_CHECK(t.builds() == builds);
    // A code the world has not: the game's own.
    t.update(scene, 1, "de", values);
    GIANT_CHECK(t.language() == "en" && ui::fill_text("{#line.hello}", values) == "Hello" && t.builds() == builds + 1);
    // Changed through a command (the revision), or another scene (its generation): made again.
    scene.languages[0].strings["line.hello"] = "Hi";
    t.update(scene, 1, "de", values);
    GIANT_CHECK(ui::fill_text("{#line.hello}", values) == "Hello"); // (not told: not looked at)
    ++scene.languages_revision;
    t.update(scene, 1, "de", values);
    GIANT_CHECK(ui::fill_text("{#line.hello}", values) == "Hi");
    GIANT_CHECK(said(&values, "line.bye") == "Bye" && said(nullptr, "menu.back") == "Back" && said(nullptr, "nope") == "nope");
}

GIANT_TEST("translations: kept with the scene; what a file has wrong is refused") {
    world::Scene scene;
    scene.languages = {language("en", "English", {{"a.b", "Line one\nline two"}}), language("pt_br", "Português", {{"a.b", "Olá"}})};
    const std::string text = world::save_scene(scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(text, back).has_value() && back.languages == scene.languages);
    for (const char* bad :
         {R"({"format": "giant-scene", "version": 1, "languages": [{"code": "EN", "strings": {}}]})",
          R"({"format": "giant-scene", "version": 1, "languages": [{"code": "en"}, {"code": "en"}]})",
          R"({"format": "giant-scene", "version": 1, "languages": [{"code": "en", "strings": {"Bad Key": "x"}}]})",
          R"({"format": "giant-scene", "version": 1, "languages": [{"code": "en", "strings": {"k": "tab\there"}}]})",
          R"({"format": "giant-scene", "version": 1, "languages": [{"code": "en", "strings": {"k": 3}}]})"}) {
        world::Scene s;
        GIANT_CHECK(world::load_scene(bad, s).has_value());
    }
}

GIANT_TEST("translations: set_language, remove_language and get_languages, undoable") {
    ai::CommandRegistry commands;
    EditorState state;
    Translations t;
    state.translations = &t;
    register_language_commands(commands, state);
    const auto run = [&](const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); };
    GIANT_CHECK(run("set_language", {{"code", "en"}, {"name", "English"}, {"strings", {{"line.hello", "Hello"}, {"line.bye", "Bye"}}}}).ok);
    GIANT_CHECK(run("set_language", {{"code", "fr"}, {"name", "Français"}, {"strings", {{"line.hello", "Bonjour"}}}}).ok);
    const u64 revision = state.scene.languages_revision;
    Json r = run("get_languages", {{"code", "fr"}}).value;
    GIANT_CHECK(r["languages"].size() == 2 && r["languages"][1]["strings"] == 1 && r["missing"] == Json::array({"line.bye"}));
    GIANT_CHECK(r["strings"]["line.hello"] == "Bonjour");
    // Refused: a bad code, key or text; nothing changed.
    GIANT_CHECK(!run("set_language", {{"code", "Fr"}}).ok && !run("set_language", {{"code", "fr"}, {"strings", {{"Bad", "x"}}}}).ok);
    GIANT_CHECK(!run("set_language", {{"code", "fr"}, {"strings", {{"k", std::string(3000, 'x')}}}}).ok);
    GIANT_CHECK(state.scene.languages_revision == revision);
    // First: French becomes the game's own; undo puts it back; remove and its undo.
    GIANT_CHECK(run("set_language", {{"code", "fr"}, {"first", true}, {"remove", {"line.hello"}}}).ok);
    GIANT_CHECK(state.scene.languages[0].code == "fr" && state.scene.languages[0].strings.empty());
    GIANT_CHECK(run("undo").ok && state.scene.languages[1].code == "fr" && state.scene.languages[1].strings.size() == 1);
    GIANT_CHECK(run("redo").ok && state.scene.languages[0].code == "fr");
    GIANT_CHECK(run("undo").ok);
    GIANT_CHECK(run("remove_language", {{"code", "en"}}).ok && state.scene.languages.size() == 1);
    GIANT_CHECK(run("undo").ok && state.scene.languages.size() == 2 && state.scene.languages[0].code == "en");
    GIANT_CHECK(!run("remove_language", {{"code", "de"}}).ok);
    GIANT_CHECK(state.scene.languages_revision > revision);
    // The text as it would show; the engine's keys.
    ui::Values values;
    t.update(state.scene, state.scene_generation, "fr", values);
    r = run("get_languages", {{"text", "{#line.hello}, {#line.bye}!"}, {"engine_keys", true}}).value;
    GIANT_CHECK(r["shown"] == "Bonjour, Bye!" && r["engine_keys"]["menu.resume"] == "Resume" && r["in_use"] == "en"); // (no menus: none picked)
    // At most 32.
    for (int i = 0; i < 40; ++i) (void)run("set_language", {{"code", "l" + std::to_string(i)}});
    GIANT_CHECK(state.scene.languages.size() == world::k_max_languages);
}

GIANT_TEST("translations: 32 languages of 16384 strings: made in a moment, a frame with nothing changed costs nothing") {
    world::Scene scene;
    for (usize l = 0; l < world::k_max_languages; ++l) {
        world::Language lang;
        lang.code = "l" + std::to_string(l);
        for (usize i = 0; i < world::k_max_language_strings; ++i)
            lang.strings.emplace("line." + std::to_string(i), "Text " + std::to_string(i) + " in " + lang.code + ", {n} left");
        scene.languages.push_back(std::move(lang));
    }
    ui::Values values;
    values.set("n", 2.0);
    Translations t;
    const auto start = std::chrono::steady_clock::now();
    t.update(scene, 1, "l7", values);
    const double build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto frames_start = std::chrono::steady_clock::now();
    for (int i = 0; i < 100000; ++i) t.update(scene, 1, "l7", values);
    const double frame_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - frames_start).count() / 100000.0;
    const auto fill_start = std::chrono::steady_clock::now();
    usize bytes = 0;
    for (int i = 0; i < 10000; ++i) bytes += ui::fill_text("{#line." + std::to_string(i) + "}", values).size();
    const double fill_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - fill_start).count() / 10000.0;
    std::printf("    made in %.1f ms (%zu strings), a frame unchanged %.3f us, a string filled %.2f us\n", build_ms,
                t.strings()->size(), frame_us, fill_us);
    GIANT_CHECK(ui::fill_text("{#line.5}", values) == "Text 5 in l7, 2 left" && bytes > 0);
    GIANT_CHECK(frame_us < 5.0 && fill_us < 100.0 && build_ms < 2000.0); // (debug and sanitizers)
    // The world's file with all of it: written and read back.
    const auto save_start = std::chrono::steady_clock::now();
    const std::string text = world::save_scene(scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(text, back).has_value() && back.languages.size() == world::k_max_languages);
    std::printf("    the scene with them: %.1f MB, written and read in %.0f ms\n", static_cast<double>(text.size()) / 1.0e6,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - save_start).count());
}
