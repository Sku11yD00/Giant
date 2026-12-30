// The Game panel's sections of ui/game_sections.h: the key list that listens for a key, the languages'
// table and its rows, the player start. Drawn headless, over the real commands where they are needed.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/panel_sections.h"
#include "../src/player_keys.h"
#include "../src/ui/game_sections.h"

#include "giant_test.h"

#include <imgui.h>

#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using platform::Key;

namespace {

// A headless ImGui window 420 points wide.
struct Window {
    ImGuiContext* context = ImGui::CreateContext();
    ImVec2 mouse{-1.0f, -1.0f};
    bool down = false;
    float bottom = 0.0f;

    Window() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
    }
    ~Window() { ImGui::DestroyContext(context); }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    template <typename Draw>
    void frame(Draw&& draw) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(700, 1600);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(420, 1600));
        ImGui::Begin("game", nullptr, ImGuiWindowFlags_NoDecoration);
        draw();
        bottom = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
    }
};

// The key list alone: what it asks set_player_keys for is applied to the keys as the command would.
struct Keys {
    Window window;
    KeyList list;
    PlayerKeys keys = PlayerKeys::defaults();
    std::vector<world::KeyBind> binds;
    std::vector<Json> asked;

    void draw() {
        window.frame([this] {
            if (std::optional<Json> to = list.draw(keys, binds)) {
                asked.push_back(*to);
                if (to->value("reset", false)) {
                    keys = PlayerKeys::defaults();
                    return;
                }
                const std::string name = (*to)["key"].get<std::string>();
                const Key key = name.empty() ? Key::unknown : key_from_name(name).value_or(Key::unknown);
                std::string why;
                if (to->contains("bind")) why = keys.set_bind((*to)["bind"].get<std::string>(), key, binds);
                else why = keys.set_action(*player_action_from_name((*to)["move"].get<std::string>()), (*to)["slot"].get<usize>(), key, binds);
                GIANT_CHECK(why.empty()); // (it asked the keys first)
            }
        });
    }
    void click(ImVec2 at) {
        window.mouse = at;
        draw();
        window.down = true;
        draw();
        window.down = false;
        draw();
        draw();
    }
    void press(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        draw();
        ImGui::GetIO().AddKeyEvent(key, false);
        draw();
    }
    // Clicks over the list until a cell listens, pressing `key` each time: true once that asked for `want`.
    bool set_by_clicking(ImGuiKey key, const Json& want) {
        draw();
        for (float y = 4.0f; y < window.bottom; y += 6.0f) {
            for (float x = 40.0f; x < 415.0f; x += 5.0f) {
                const PlayerKeys was = keys;
                click(ImVec2(x, y));
                if (!list.listening()) {
                    keys = was; // (the button that puts every key back)
                    continue;
                }
                const usize before = asked.size();
                press(key);
                GIANT_CHECK(!list.listening());
                if (asked.size() > before && asked.back() == want) return true;
                keys = was; // (another cell: as it was)
            }
        }
        return false;
    }
};

} // namespace

GIANT_TEST("game sections: a key clicked listens, and the key pressed is asked for") {
    Keys k;
    k.draw();
    GIANT_CHECK(!k.list.listening() && k.asked.empty());
    GIANT_CHECK(k.set_by_clicking(ImGuiKey_F, {{"move", "jump"}, {"slot", 0}, {"key", "f"}}));
    GIANT_CHECK(k.keys.actions[static_cast<usize>(PlayerAction::jump)][0] == Key::f);
    // A key another move has: the two swap, and the list asked for just the one.
    const Key forward = k.keys.actions[static_cast<usize>(PlayerAction::forward)][0];
    GIANT_CHECK(forward == Key::w);
    GIANT_CHECK(k.set_by_clicking(ImGuiKey_W, {{"move", "jump"}, {"slot", 0}, {"key", "w"}}));
    GIANT_CHECK(k.keys.actions[static_cast<usize>(PlayerAction::jump)][0] == Key::w && k.keys.actions[static_cast<usize>(PlayerAction::forward)][0] == Key::f);
    // Every key back: the button under the list (shown only while a key differs).
    GIANT_CHECK(!(k.keys == PlayerKeys::defaults()));
    bool reset = false;
    k.draw();
    for (float y = k.window.bottom - 4.0f; y > 4.0f && !reset; y -= 4.0f) {
        k.click(ImVec2(60.0f, y));
        if (k.list.listening()) k.press(ImGuiKey_Escape);
        reset = !k.asked.empty() && k.asked.back() == Json{{"reset", true}};
    }
    GIANT_CHECK(reset && k.keys == PlayerKeys::defaults());
}

GIANT_TEST("game sections: a key list left alone stops listening: a click elsewhere, or not drawn for a while") {
    Keys k;
    const auto listen = [&k] {
        k.draw();
        for (float y = 4.0f; y < k.window.bottom; y += 6.0f) {
            for (float x = 40.0f; x < 415.0f; x += 5.0f) {
                k.click(ImVec2(x, y));
                if (k.list.listening()) return true;
            }
        }
        return false;
    };
    GIANT_CHECK(listen());
    k.click(ImVec2(10.0f, k.window.bottom + 200.0f)); // (on nothing)
    GIANT_CHECK(!k.list.listening());
    k.press(ImGuiKey_M);
    GIANT_CHECK(k.asked.empty() && k.keys == PlayerKeys::defaults());
    // Its section folded for a few frames: the key pressed on coming back is not taken.
    GIANT_CHECK(listen());
    for (int i = 0; i < 3; ++i) k.window.frame([] {});
    k.press(ImGuiKey_M);
    GIANT_CHECK(!k.list.listening() && k.asked.empty() && k.keys == PlayerKeys::defaults());
    // Still listening a frame on, it takes the key.
    GIANT_CHECK(listen());
    k.draw();
    k.press(ImGuiKey_M);
    GIANT_CHECK(k.asked.size() == 1 && k.asked[0]["key"] == "m");
}

GIANT_TEST("game sections: Esc leaves a key as it was, the same key asks for nothing, a refusal is said") {
    Keys k;
    k.binds.push_back({"g", "grow", "{}", "she grows"});
    k.draw();
    // Esc: nothing asked, whichever cell listened.
    usize listened = 0;
    for (float y = 4.0f; y < k.window.bottom; y += 6.0f) {
        for (float x = 40.0f; x < 415.0f; x += 5.0f) {
            k.click(ImVec2(x, y));
            if (!k.list.listening()) continue;
            ++listened;
            k.press(ImGuiKey_Escape);
            GIANT_CHECK(!k.list.listening());
        }
    }
    GIANT_CHECK(listened >= 17 && k.asked.empty() && k.keys == PlayerKeys::defaults()); // (16 keys of moves, the bind's)
    // The key it has already: nothing to ask for.
    GIANT_CHECK(!k.set_by_clicking(ImGuiKey_W, {{"move", "forward"}, {"slot", 0}, {"key", "nothing"}}));
    GIANT_CHECK(!k.asked.empty());
    for (const Json& asked : k.asked) GIANT_CHECK(!(asked.value("move", "") == "forward" && asked.value("slot", 9) == 0));
    k.asked.clear();
    // The world's bind takes a key, and refuses a modifier: said, not asked for.
    GIANT_CHECK(k.set_by_clicking(ImGuiKey_H, {{"bind", "g"}, {"key", "h"}}));
    GIANT_CHECK(k.keys.bind_key("g") == Key::h);
    const usize before = k.asked.size();
    bool refused = false;
    k.draw();
    for (float y = 4.0f; y < k.window.bottom && !refused; y += 6.0f) {
        for (float x = 40.0f; x < 415.0f && !refused; x += 5.0f) {
            k.click(ImVec2(x, y));
            if (!k.list.listening()) continue;
            k.press(ImGuiKey_LeftCtrl);
            refused = !k.list.refused().empty();
        }
    }
    GIANT_CHECK(refused);
    for (usize i = before; i < k.asked.size(); ++i) GIANT_CHECK(!k.asked[i].contains("bind"));
}

GIANT_TEST("game sections: a language's rows are its own keys, then those of the game's own it lacks, by the filter") {
    world::Scene scene;
    scene.languages.push_back({"en", "English", {{"menu.start", "Start"}, {"menu.quit", "Quit"}, {"hud.health", "Health"}}});
    scene.languages.push_back({"fr", "Français", {{"menu.start", "Commencer"}, {"extra", "En plus"}}});
    LanguageRows own = language_rows(scene, 0, "");
    GIANT_CHECK(own.keys == (std::vector<std::string>{"hud.health", "menu.quit", "menu.start"}) && own.missing == 3);
    LanguageRows fr = language_rows(scene, 1, "");
    GIANT_CHECK(fr.keys == (std::vector<std::string>{"extra", "menu.start", "hud.health", "menu.quit"}) && fr.missing == 2);
    fr = language_rows(scene, 1, "menu");
    GIANT_CHECK(fr.keys == (std::vector<std::string>{"menu.start", "menu.quit"}) && fr.missing == 1);
    fr = language_rows(scene, 1, "Health"); // (by the game's own text, for one it lacks)
    GIANT_CHECK(fr.keys == (std::vector<std::string>{"hud.health"}) && fr.missing == 0);
    GIANT_CHECK(language_rows(scene, 2, "").keys.empty());
}

GIANT_TEST("game sections: all three are on the Game panel once, and drawing them changes nothing") {
    ai::CommandRegistry commands;
    EditorState state;
    register_language_commands(commands, state);
    GIANT_CHECK(add_game_sections(state) && !add_game_sections(state));
    const std::vector<const PanelSection*> sections = state.sections.of("Game");
    GIANT_CHECK(sections.size() == 3);
    if (sections.size() != 3) return;
    GIANT_CHECK(sections[0]->title == "Player start" && sections[1]->title == "Controls" && sections[2]->title == "Languages");
    // The most a world holds: 32 languages, the two largest of 16,384 strings.
    Json strings = Json::object();
    for (int i = 0; i < 16384; ++i) strings["line." + std::to_string(i)] = "Text " + std::to_string(i);
    GIANT_CHECK(commands.execute("set_language", {{"code", "en"}, {"name", "English"}, {"strings", strings}}, {0, true}).ok);
    GIANT_CHECK(commands.execute("set_language", {{"code", "fr"}, {"name", "Français"}, {"strings", strings}}, {0, true}).ok);
    for (int i = 0; i < 30; ++i) GIANT_CHECK(commands.execute("set_language", {{"code", "l" + std::to_string(i)}}, {0, true}).ok);
    Window window;
    usize ran = 0;
    DetailsEdit edit;
    edit.set = [&ran](std::string_view, Json) { ++ran; };
    edit.run = [&ran](std::string_view, Json) { ++ran; };
    const auto draw = [&] {
        window.frame([&] {
            for (const PanelSection* s : sections) {
                ImGui::PushID(s->title.c_str());
                s->draw(edit);
                ImGui::PopID();
            }
        });
    };
    draw(); // (the rows are made once)
    const giant::test::Work work;
    const int frames = 200;
    for (int i = 0; i < frames; ++i) draw();
    const double each = work.ms() / frames;
    std::printf("game sections: 32 languages, 16,384 strings shown: %.3f ms a frame\n", each);
    GIANT_CHECK(giant::test::in_time(each < 1.0));
    GIANT_CHECK(ran == 0);
}

GIANT_TEST("game sections stress: the languages clicked and typed at random over the real commands, each run at once") {
    // (At once, not after the frame as the panel runs them: the table must not read a language a command replaced.)
    for (const u32 seed : {1u, 2u, 3u}) {
        ai::CommandRegistry commands;
        EditorState state;
        register_language_commands(commands, state);
        GIANT_CHECK(add_game_sections(state));
        const std::vector<const PanelSection*> sections = state.sections.of("Game");
        const PanelSection* languages = sections.back();
        GIANT_CHECK(languages->title == "Languages");
        Json strings = Json::object();
        for (int i = 0; i < 40; ++i) strings["line." + std::to_string(i)] = "Text " + std::to_string(i);
        GIANT_CHECK(commands.execute("set_language", {{"code", "en"}, {"name", "English"}, {"strings", strings}}, {0, true}).ok);
        GIANT_CHECK(commands.execute("set_language", {{"code", "fr"}, {"name", "Fran"}, {"strings", {{"line.1", "Un"}, {"autre", "x"}}}}, {0, true}).ok);
        GIANT_CHECK(commands.execute("set_language", {{"code", "de"}}, {0, true}).ok);
        Window window;
        usize ran = 0, refused = 0;
        std::set<std::string> kinds;
        DetailsEdit edit;
        edit.set = [](std::string_view, Json) {};
        edit.run = [&](std::string_view command, Json args) {
            ++ran;
            const ai::CommandResult r = commands.execute(std::string(command), args, {0, true});
            refused += r.ok ? 0u : 1u;
            for (const auto& [field, value] : args.items()) kinds.insert(std::string(command) + " " + field);
        };
        const auto draw = [&] {
            window.frame([&] {
                ImGui::PushID("Languages");
                languages->draw(edit);
                ImGui::PopID();
            });
        };
        u32 rng = seed * 2654435761u;
        const auto next = [&rng] {
            rng = rng * 1664525u + 1013904223u;
            return rng >> 8;
        };
        draw();
        for (int i = 0; i < 6000; ++i) {
            const u32 what = next() % 16;
            if (what < 9) {
                window.mouse = ImVec2(static_cast<float>(next() % 420), static_cast<float>(next() % static_cast<u32>(window.bottom + 20.0f)));
                draw();
                window.down = true;
                draw();
                window.down = false;
                draw();
            } else if (what < 13) {
                const char typed[2] = {static_cast<char>('a' + next() % 6), '\0'};
                ImGui::GetIO().AddInputCharactersUTF8(typed);
                draw();
            } else {
                const ImGuiKey key = what == 13 ? ImGuiKey_Enter : what == 14 ? ImGuiKey_Tab : ImGuiKey_Backspace;
                ImGui::GetIO().AddKeyEvent(key, true);
                draw();
                ImGui::GetIO().AddKeyEvent(key, false);
                draw();
            }
            if (i % 500 == 499 && state.scene.languages.size() < 2) {
                GIANT_CHECK(commands.execute("set_language", {{"code", "x" + std::to_string(i)}, {"strings", strings}}, {0, true}).ok);
            }
        }
        std::printf("languages stress seed %u: %zu commands run (%zu refused), %zu kinds, %zu languages left\n", seed, ran, refused, kinds.size(),
                    state.scene.languages.size());
        // (It asks the world's own rules first: what it runs is taken.)
        GIANT_CHECK(ran > 20 && refused == 0 && kinds.size() >= 4);
    }
}
