// The Details panel's Animation and Body cards (ui/animation_cards.h) and the Leak finder panel, drawn
// headless over a real character with the real commands: what each control does, then clicks, drags and
// typing all over them while the character is hidden, given another file, gone limp or deleted.
#include "../src/animation_state.h"
#include "../src/audio_state.h"
#include "../src/editor_commands.h"
#include "../src/hit_targets.h"
#include "../src/limb_state.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/ragdoll_state.h"
#include "../src/ui/cards.h"
#include "../src/ui/animation_cards.h"
#include "../src/ui/leak_panel.h"
#include "../src/walker_state.h"

#include "giant/audio/lipsync.h"
#include "giant/audio/sounds.h"
#include "giant/core/text.h"
#include "giant/sim/hit_shapes.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::filesystem::path test_dir() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_character_card_tests";
    std::filesystem::create_directories(dir);
    return dir;
}

std::string person_file(const char* name) {
    const std::filesystem::path path = test_dir() / name;
    const std::vector<u8> bytes = geometry::testing::skinned_person();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// A character's cards in a headless ImGui window 300 points wide, over the real commands.
struct Stage {
    HitTargets hits; // before the physics, which reads its shapes
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    RagdollState ragdolls{physics, animation, &walkers};
    LimbState limbs;
    AudioState audio;
    ai::CommandRegistry commands;
    EditorState state;
    ImGuiContext* context = ImGui::CreateContext();
    Cards cards;
    world::EntityId picked = 0;
    ImVec2 mouse{-1.0f, -1.0f};
    bool down = false;
    float bottom = 0.0f; // where the cards end
    std::vector<std::pair<std::string, Json>> ran;
    std::set<std::string> refused; // "command: why"

    Stage() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.meshes = &meshes;
        state.animation = &animation;
        state.hits = &hits;
        state.ragdolls = &ragdolls;
        state.limbs = &limbs;
        state.audio = &audio;
        physics.set_hit_targets(&hits);
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_ragdoll_commands(commands, state);
        register_limb_commands(commands, state);
        register_audio_commands(commands, state);
        connect_walkers(state);
        connect_ragdolls(state);
        connect_blows(state);
        GIANT_CHECK(register_animation_cards(commands, state));
        const ai::CommandResult r = commands.execute(
            "create_entity", {{"shape", "mesh"}, {"mesh", person_file("person.glb")}, {"name", "Ada"}, {"body", "none"}}, {0, true});
        GIANT_CHECK(r.ok);
        if (r.ok) picked = r.value["id"].get<world::EntityId>();
    }
    ~Stage() { ImGui::DestroyContext(context); }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    const world::Entity* entity() const { return state.scene.find(picked); }

    void draw() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(700, 1600);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(300, 1600));
        ImGui::Begin("details", nullptr, ImGuiWindowFlags_NoDecoration);
        DetailsEdit edit;
        edit.set = [this](std::string_view field, Json value) { run("set_entity", {{"id", picked}, {std::string(field), std::move(value)}}); };
        edit.run = [this](std::string_view command, Json args) { run(command, std::move(args)); };
        for (const DetailsCardSpec& card : state.details_cards.cards()) {
            const world::Entity* e = entity();
            if (e == nullptr) break;
            if (!card.shows(*e)) continue;
            ImGui::PushID(card.title.c_str());
            if (cards.begin(card.title, card.icon, std::span<const std::string>(card.settings), card.about)) {
                ImGui::PushID(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(picked))); // (as the panel: this thing's own)
                card.draw(*e, edit);
                ImGui::PopID();
                cards.end();
            }
            ImGui::PopID();
        }
        bottom = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
    }
    void run(std::string_view command, Json args) {
        const u64 group = (u64{ImGui::GetItemID()} << 32) | 1u;
        ran.emplace_back(std::string(command), args);
        const ai::CommandResult r = commands.execute(std::string(command), args, {group, true});
        if (!r.ok) refused.insert(std::string(command) + ": " + r.error);
    }
    // The world a frame on, as main runs one.
    void step(double seconds = 1.0 / 60.0) {
        const world::SceneChanges changed = state.scene.take_changes();
        nav.follow(state.scene, changed);
        nav.update(state.scene);
        walkers.before_step(state.scene, seconds);
        ragdolls.before_step(state.scene, meshes, seconds);
        physics.update(state.scene, changed, seconds);
        walkers.after_step();
        ragdolls.after_step();
        animation.update(state.scene, meshes, changed, seconds);
        hits.update(state.scene, meshes, animation);
    }
    void click(ImVec2 at) {
        mouse = at;
        draw();
        down = true;
        draw();
        down = false;
        draw();
        draw();
    }
    // Where a control's label or text is drawn, by trying: the row a click on which runs `command`.
    std::optional<ImVec2> where(const char* card, const char* label) {
        // (Its id, as ImGui makes it: window, then the card's pushed title, then the label.)
        ImGuiWindow* window = ImGui::FindWindowByName("details");
        if (window == nullptr) return std::nullopt;
        const void* of = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(picked));
        const ImGuiID id = ImHashStr(label, 0, ImHashData(&of, sizeof of, ImHashStr(card, 0, window->ID)));
        for (float y = 2.0f; y < bottom; y += 4.0f) {
            for (const float x : {40.0f, 90.0f, 140.0f, 190.0f, 240.0f}) {
                mouse = ImVec2(x, y);
                draw();
                if (GImGui->HoveredId == id) return mouse;
            }
        }
        return std::nullopt;
    }
    u32 count(std::string_view command) const {
        u32 n = 0;
        for (const auto& [name, args] : ran) n += name == command ? 1u : 0u;
        return n;
    }
    const Json* last(std::string_view command) const {
        for (auto it = ran.rbegin(); it != ran.rend(); ++it) {
            if (it->first == command) return &it->second;
        }
        return nullptr;
    }
};

void type(const char* text) {
    ImGui::GetIO().AddInputCharactersUTF8(text);
}
void press(Stage& s, ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
    s.draw();
    ImGui::GetIO().AddKeyEvent(key, false);
    s.draw();
}

} // namespace

GIANT_TEST("editor animation cards: words typed with commas, and names for sounds") {
    GIANT_CHECK((words_of("spine, chest") == std::vector<std::string>{"spine", "chest"}));
    GIANT_CHECK((words_of(" , a b ,, a b,\tc ") == std::vector<std::string>{"a b", "c"}));
    GIANT_CHECK(words_of("").empty() && words_of(" , ,").empty());
    GIANT_CHECK(words_line({"spine", "chest"}) == "spine, chest" && words_line({}).empty());
    GIANT_CHECK(sound_name_for("voices/hello there.wav", {}) == "hello there");
    GIANT_CHECK(sound_name_for("C:\\voices\\hello.wav", {"hello"}) == "hello 2");
    GIANT_CHECK(sound_name_for("hello.wav", {"hello", "hello 2"}) == "hello 3");
    GIANT_CHECK(sound_name_for("voices/", {}).empty() && sound_name_for("", {}).empty());
    GIANT_CHECK(sound_name_for(".wav", {}) == ".wav");
    // Never longer than a name may be, nor cut inside a letter (2 bytes each here).
    std::string longest;
    for (int i = 0; i < 50; ++i) longest += "\xc3\xa9";
    const std::string first = sound_name_for(longest + ".wav", {});
    GIANT_CHECK(first.size() == 64);
    const std::string second = sound_name_for(longest + ".wav", {first});
    GIANT_CHECK(second.size() == 64 && second != first && second.substr(62) == " 2");
    GIANT_CHECK(sound_name_for("a" + longest + ".wav", {}).size() == 63);
}

GIANT_TEST("editor animation cards: the foot soles line says what was found") {
    GIANT_CHECK(soles_line(0) == "Foot soles: none found (prints take a shoe's shape)");
    GIANT_CHECK(soles_line(1) == "Foot soles: one foot" && soles_line(2) == "Foot soles: both feet" && soles_line(4) == "Foot soles: 4");
}

GIANT_TEST("editor animation cards: they show on characters only, and the find box knows their settings") {
    Stage s;
    if (s.entity() == nullptr) return;
    const DetailsCardSpec* animation = s.state.details_cards.find("Animation");
    const DetailsCardSpec* body = s.state.details_cards.find("Body");
    GIANT_CHECK(animation != nullptr && body != nullptr);
    if (animation == nullptr || body == nullptr) return;
    GIANT_CHECK(animation->shows(*s.entity()) && body->shows(*s.entity()));
    world::Entity cube;
    GIANT_CHECK(!animation->shows(cube) && !body->shows(cube));
    world::Entity lost = *s.entity();
    lost.mesh = "nowhere.glb";
    GIANT_CHECK(!animation->shows(lost) && !body->shows(lost));
    GIANT_CHECK(!register_animation_cards(s.commands, s.state)); // once
    s.draw();
    GIANT_CHECK(s.ran.empty()); // drawing changes nothing
}

GIANT_TEST("editor animation cards: a number dragged is set once, when it is let go") {
    Stage s;
    if (s.entity() == nullptr) return;
    GIANT_CHECK(s.commands.execute("set_animation", {{"id", s.picked}, {"clip", "idle"}}, {0, true}).ok);
    for (int i = 0; i < 3; ++i) s.draw();
    const auto at = s.where("Animation", "Speed");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    s.mouse = *at;
    s.draw();
    s.down = true;
    s.draw();
    for (int i = 0; i < 30; ++i) {
        s.mouse.x += 3.0f;
        s.draw();
    }
    GIANT_CHECK(s.ran.empty());
    s.down = false;
    s.draw();
    s.draw();
    GIANT_CHECK(s.count("set_animation") == 1 && s.refused.empty());
    GIANT_CHECK(s.entity()->animation.speed > 1.2f && s.entity()->animation.clip == "idle");
    // One undo step, and it is back.
    GIANT_CHECK(s.commands.undo());
    GIANT_CHECK(s.entity()->animation.speed == 1.0f && s.entity()->animation.clip == "idle");
}

GIANT_TEST("editor animation cards: going limp needs the simulation, then falls and is put back") {
    Stage s;
    if (s.entity() == nullptr) return;
    for (int i = 0; i < 3; ++i) s.draw();
    auto at = s.where("Body", "Go limp");
    GIANT_CHECK(!at.has_value() || (s.click(*at), s.count("ragdoll_entity") == 0)); // greyed
    GIANT_CHECK(s.commands.execute("simulate", {{"on", true}}, {0, true}).ok);
    s.step();
    at = s.where("Body", "Go limp");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    s.click(*at);
    GIANT_CHECK(s.count("ragdoll_entity") == 1 && s.refused.empty());
    GIANT_CHECK(s.ragdolls.find(s.picked) != nullptr);
    at = s.where("Body", "Put back");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    s.click(*at);
    GIANT_CHECK(s.count("stop_ragdoll") == 1 && s.ragdolls.find(s.picked) == nullptr);
}

GIANT_TEST("editor animation cards: a hit zone's words are typed, and the usual zones come back") {
    Stage s;
    if (s.entity() == nullptr) return;
    for (int i = 0; i < 3; ++i) s.draw();
    const std::string mesh = s.entity()->mesh;
    const usize usual = s.hits.zones(mesh).rules.size();
    auto at = s.where("Body", "Add a zone");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    s.click(*at);
    GIANT_CHECK(s.hits.zones(mesh).rules.size() == usual + 1);
    // The new one is first (its words win): its box is as many rows over the button.
    const auto words_box = [&s, &mesh] {
        const auto button = s.where("Body", "Add a zone");
        const float row = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
        return ImVec2(200.0f, button ? button->y - row * static_cast<float>(s.hits.zones(mesh).rules.size()) : -1.0f);
    };
    s.click(words_box());
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    press(s, ImGuiKey_A);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    type("tail, wing,");
    s.draw();
    GIANT_CHECK((s.hits.zones(mesh).rules.front().match == std::vector<std::string>{"bone name"})); // not while it is typed
    press(s, ImGuiKey_Enter);
    GIANT_CHECK((s.hits.zones(mesh).rules.front().match == std::vector<std::string>{"tail", "wing"}));
    // Typed on, and another character picked before it is let go: it is on neither.
    const std::string other = person_file("other.glb");
    const ai::CommandResult made = s.commands.execute("create_entity", {{"shape", "mesh"}, {"mesh", other}, {"name", "Bob"}}, {0, true});
    GIANT_CHECK(made.ok);
    const world::EntityId ada = s.picked;
    s.click(words_box());
    type("wrong");
    s.draw();
    s.picked = made.value["id"].get<world::EntityId>();
    s.draw();
    press(s, ImGuiKey_Enter);
    GIANT_CHECK(s.hits.zones(s.entity()->mesh) == sim::default_hit_zones());
    s.picked = ada;
    s.draw();
    GIANT_CHECK((s.hits.zones(mesh).rules.front().match == std::vector<std::string>{"tail", "wing"}));
    // A long list is kept whole when a letter is added.
    std::string longest;
    for (int i = 0; i < 64; ++i) longest += (i > 0 ? "," : "") + std::string(120, 'a') + std::to_string(i);
    Json zones = Json::array({Json{{"zone", "all"}, {"match", words_of(longest)}}});
    GIANT_CHECK(s.commands.execute("set_hit_zones", {{"mesh", mesh}, {"zones", zones}}, {0, true}).ok);
    s.draw();
    s.click(words_box());
    press(s, ImGuiKey_End);
    type("b");
    s.draw();
    press(s, ImGuiKey_Enter);
    GIANT_CHECK(s.hits.zones(mesh).rules.front().match.size() == 64 && s.hits.zones(mesh).rules.front().match.back().ends_with("63b"));
    at = s.where("Body", "Usual zones");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    s.click(*at);
    GIANT_CHECK(s.hits.zones(mesh) == sim::default_hit_zones() && s.refused.empty());
}

GIANT_TEST("editor animation cards: a drag whose card goes away is over, and a lost clip can still be tried and left") {
    Stage s;
    if (s.entity() == nullptr) return;
    for (int i = 0; i < 3; ++i) s.draw();
    const auto at = s.where("Body", "Giant from");
    GIANT_CHECK(at.has_value());
    if (!at) return;
    const float before = s.limbs.settings().from_radius;
    const auto drag = [&](float to) {
        s.mouse = *at;
        s.draw();
        s.down = true;
        s.draw();
        for (int i = 0; i < 20; ++i) {
            s.mouse.x += to / 20.0f;
            s.draw();
        }
    };
    drag(60.0f);
    const world::EntityId ada = s.picked;
    s.picked = 0;
    s.draw();
    s.down = false;
    s.draw();
    s.picked = ada;
    s.draw();
    GIANT_CHECK(s.ran.empty() && s.limbs.settings().from_radius == before);
    drag(20.0f);
    s.down = false;
    s.draw();
    GIANT_CHECK(s.count("set_limbs") == 1 && std::fabs(s.limbs.settings().from_radius - before - 0.2f) < 0.12f);

    // The last moment of a clip can be looked at (not its start again).
    GIANT_CHECK(s.commands.execute("step_animation", {{"paused", true}}, {}).ok);
    const auto list = s.where("Animation", "Clip");
    GIANT_CHECK(list.has_value());
    if (!list) return;
    s.click(*list);
    s.draw();
    GIANT_CHECK(!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window != nullptr);
    if (GImGui->OpenPopupStack.empty() || GImGui->OpenPopupStack.back().Window == nullptr) return;
    const ImGuiWindow* popup = GImGui->OpenPopupStack.back().Window;
    s.click(ImVec2(popup->Pos.x + 30.0f, popup->Pos.y + ImGui::GetStyle().WindowPadding.y + 6.0f));
    GIANT_CHECK(s.count("play_animation") == 1);
    const auto moment = s.where("Animation", "Moment");
    GIANT_CHECK(moment.has_value());
    if (!moment) return;
    s.mouse = *moment;
    s.draw();
    s.down = true;
    s.draw();
    s.mouse.x = 299.0f;
    s.draw();
    s.down = false;
    s.draw();
    const AnimationState::Animated* shown = s.animation.find(s.picked);
    GIANT_CHECK(shown != nullptr && shown->player.main().time > 0.9f);
    GIANT_CHECK(s.commands.execute("step_animation", {{"paused", false}}, {}).ok);

    // Its saved clip gone from its file: another tried, then back to standing at rest, the saved one left as it was.
    if (world::Entity* e = s.state.scene.modify(s.picked)) e->animation.clip = "gone";
    s.step();
    GIANT_CHECK(s.commands.execute("play_animation", {{"id", s.picked}, {"clip", "idle"}}, {0, true}).ok);
    s.draw();
    const auto back = s.where("Animation", "Back to its own");
    GIANT_CHECK(back.has_value());
    if (!back) return;
    s.click(*back);
    GIANT_CHECK(s.refused.empty() && s.entity()->animation.clip == "gone");
    const AnimationState::Animated* playing = s.animation.find(s.picked);
    GIANT_CHECK(playing == nullptr || !playing->by_command);
    GIANT_CHECK(!s.commands.execute("set_animation", {{"id", s.picked}, {"clip", "never"}}, {0, true}).ok);
}

GIANT_TEST("editor animation cards: a recording's own words show, stay its own, and a file refused says why") {
    Stage s;
    if (s.entity() == nullptr) return;
    // Two recordings in a folder of another alphabet; the second has its subtitles already.
    const std::filesystem::path dir = test_dir() / path_from_utf8("\xd0\xb3\xd0\xbe\xd0\xbb\xd0\xbe\xd1\x81");
    std::filesystem::create_directories(dir);
    audio::Sound sound;
    sound.samples.assign(audio::k_sample_rate / 2, 0.25f);
    const std::string a = path_to_utf8(dir / "a.wav"), b = path_to_utf8(dir / "b.wav");
    for (const std::string& file : {a, b}) {
        std::filesystem::remove(path_from_utf8(audio::lipsync_path_for(file)));
        GIANT_CHECK(audio::save_wav(file, sound.samples, 1));
    }
    GIANT_CHECK(s.commands.execute("bake_lip_sync", {{"path", b}, {"text", "The words of b."}}, {0, true}).ok);
    for (int i = 0; i < 3; ++i) s.draw();
    // The box to add one is under the Line list.
    const auto line = s.where("Animation", "Line");
    GIANT_CHECK(line.has_value());
    if (!line) return;
    const float row = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    const auto add = [&](const std::string& file) {
        s.click(ImVec2(100.0f, line->y + row));
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
        press(s, ImGuiKey_A);
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
        type(file.c_str());
        s.draw();
        press(s, ImGuiKey_Enter);
        s.draw();
    };
    add(a + ".nothing");
    GIANT_CHECK(!s.where("Animation", "Make subtitles").has_value());
    add(a);
    GIANT_CHECK(s.audio.path_of("a") == a);
    const auto make = s.where("Animation", "Make subtitles");
    if (make) s.click(*make); // (no words: greyed)
    GIANT_CHECK(s.count("bake_lip_sync") == 0);
    add(b);
    GIANT_CHECK(s.audio.path_of("b") == b);
    const auto again = s.where("Animation", "Make subtitles");
    GIANT_CHECK(again.has_value());
    if (!again) return;
    s.click(*again);
    const Json* ran = s.last("bake_lip_sync");
    GIANT_CHECK(ran != nullptr && (*ran)["path"] == b && (*ran)["text"] == "The words of b." && s.refused.empty());
    const auto sync = s.audio.lipsync("b");
    GIANT_CHECK(sync != nullptr && sync->lines.size() == 1 && sync->lines[0].text == "The words of b.");
    // Back to the first: not the second's words.
    add(a);
    // Written anew by another (Claude, a script): the box follows, and the button keeps it and who says it.
    add(b);
    GIANT_CHECK(s.commands.execute("bake_lip_sync", {{"path", b}, {"text", "Newer words."}, {"speaker", "Guard"}}, {0, true}).ok);
    s.draw();
    const auto newer = s.where("Animation", "Make subtitles");
    if (newer) s.click(*newer);
    ran = s.last("bake_lip_sync");
    GIANT_CHECK(ran != nullptr && (*ran)["text"] == "Newer words." && (*ran)["speaker"] == "Guard");
    add(a);
    const auto first = s.where("Animation", "Make subtitles");
    if (first) s.click(*first);
    GIANT_CHECK(s.count("bake_lip_sync") == 2);
}

GIANT_TEST("editor animation cards stress: clicks, drags and typing anywhere, while the character changes under them") {
    std::set<std::string> commands_run, refused;
#ifdef NDEBUG
    constexpr int steps = 1500;
#else
    constexpr int steps = 500;
#endif
    // (Which controls six runs come upon turns on the build; on until each command below was sent once.)
    const char* const meant[] = {"set_animation", "play_animation", "step_animation", "set_limbs", "set_hit_zones"};
    const auto all_met = [&] {
        return std::all_of(std::begin(meant), std::end(meant), [&](const char* name) { return commands_run.contains(name); });
    };
    for (u32 seed = 1; seed <= 6 || (seed <= 60 && !all_met()); ++seed) {
        Stage s;
        if (s.entity() == nullptr) return;
        const std::string other = person_file("other.glb");
        GIANT_CHECK(s.meshes.load(other).mesh != nullptr);
        std::mt19937 random(seed);
        const auto pick = [&](u32 n) { return static_cast<u32>(random() % n); };
        for (int i = 0; i < 3; ++i) s.draw();
        const ImGuiKey keys[] = {ImGuiKey_Enter, ImGuiKey_Escape, ImGuiKey_Tab, ImGuiKey_Backspace, ImGuiKey_DownArrow, ImGuiKey_Space};
        const char* const words[] = {"3", "-1", "nan", "1e9", "arm, leg", ",", "head", "nowhere.glb", "\xc3\xa9\xe2\x82\xac", ""};
        for (int i = 0; i < steps; ++i) {
            switch (pick(12)) {
            case 0: s.down = !s.down; break;
            case 1: type(words[pick(static_cast<u32>(std::size(words)))]); break;
            case 2: press(s, keys[pick(static_cast<u32>(std::size(keys)))]); break;
            case 3:
                s.mouse.x += static_cast<float>(pick(80)) - 40.0f;
                break;
            case 4: // the world changes it
                switch (pick(8)) {
                case 0: (void)s.commands.execute("set_entity", {{"id", s.picked}, {"visible", pick(3) > 0}}, {0, true}); break;
                case 1: (void)s.commands.execute("set_entity", {{"id", s.picked}, {"mesh", pick(2) > 0 ? other : person_file("person.glb")}}, {0, true}); break;
                case 2: (void)s.commands.execute("simulate", {{"on", pick(2) > 0}}, {0, true}); break;
                case 3: (void)s.commands.undo(); break;
                case 4: (void)s.commands.redo(); break;
                case 5: (void)s.commands.execute("set_entity", {{"id", s.picked}, {"visible", true}, {"shape", pick(3) > 0 ? "mesh" : "cube"}}, {0, true}); break;
                case 6: (void)s.commands.execute("set_animation", {{"id", s.picked}, {"clip", "idle"}}, {0, true}); break;
                default: s.meshes.reload(other); break;
                }
                break;
            case 5:
            case 6: // in the list that is open, if one is
                if (!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window != nullptr) {
                    const ImGuiWindow* w = GImGui->OpenPopupStack.back().Window;
                    s.click(ImVec2(w->Pos.x + static_cast<float>(pick(static_cast<u32>(w->Size.x) + 1)),
                                   w->Pos.y + static_cast<float>(pick(static_cast<u32>(w->Size.y) + 1))));
                }
                break;
            default: s.click(ImVec2(static_cast<float>(pick(300)), static_cast<float>(pick(static_cast<u32>(std::max(s.bottom, 20.0f)) + 40)))); break;
            }
            s.draw();
            if (pick(2) == 0) s.step();
            if (s.entity() == nullptr) break;
        }
        // Taken away with the cards up: nothing drawn, nothing broken.
        (void)s.commands.execute("delete_entity", {{"id", s.picked}}, {0, true});
        s.draw();
        for (const auto& [name, args] : s.ran) commands_run.insert(name);
        refused.insert(s.refused.begin(), s.refused.end());
        GIANT_CHECK(s.limbs.settings().most <= 1024 && s.limbs.settings().from_radius >= 0.01f);
    }
    // What a control sends always fits its command.
    for (const std::string& r : refused) std::printf("refused: %s\n", r.c_str());
    GIANT_CHECK(refused.empty());
    for (const char* const name : meant) {
        if (!commands_run.contains(name)) std::printf("never run: %s\n", name);
        GIANT_CHECK(commands_run.contains(name));
    }
}

GIANT_TEST("editor leak finder: what grew from snapshot to snapshot, with what grows every time marked") {
    EditorState state;
    ai::CommandRegistry commands;
    register_scene_commands(commands, state);
    register_snapshot_commands(commands, state);
    LeakPanel panel(commands);
    panel.compare();
    GIANT_CHECK(panel.changes().empty() && panel.message().starts_with("Take two snapshots"));
    for (int i = 0; i < 4; ++i) {
        panel.take();
        for (int n = 0; n < 50; ++n) GIANT_CHECK(commands.execute("create_entity", {{"shape", "cube"}}, {0, true}).ok);
    }
    GIANT_CHECK(panel.kept() == 4);
    panel.compare();
    const bool likely = std::any_of(panel.changes().begin(), panel.changes().end(), [](const LeakPanel::Change& c) {
        return c.mark == LeakPanel::Change::Mark::likely && c.count.starts_with("+");
    });
    GIANT_CHECK(likely);
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    for (int i = 0; i < 4; ++i) {
        ImGui::GetIO().DisplaySize = ImVec2(400, 400);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        panel.draw();
        ImGui::Render();
    }
    ImGui::DestroyContext(context);
    panel.clear();
    GIANT_CHECK(panel.kept() == 0 && panel.changes().empty());
}
