// The People panel's editors (ui/people_editors.h) in a window without a GPU, over the real commands:
// looks, routines and behaviours made, renamed, changed, copied and removed, one undo step each; then
// clicks, drags and typing all over them while the scene changes under them.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/icons.h"
#include "../src/ui/people_editors.h"

#include "giant_test.h"

#include "giant/world/people.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <optional>
#include <random>
#include <string>
#include <variant>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

using Step = std::variant<const char*, int>; // one pushed id

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    ImGuiContext* context = ImGui::CreateContext();
    PeopleEditors panel{commands, state};
    std::function<void()> tab;
    ImVec2 mouse{-100.0f, -100.0f};
    bool down = false;
    float bottom = 0.0f;
    world::EntityId model = 0;

    Fixture() {
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigInputTrickleEventQueue = false;
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_people_commands(commands, state);
        world::Entity e; // a dressed character to take looks from (never drawn here)
        e.name = "Villager";
        e.shape = world::Shape::mesh;
        e.mesh = "people/villager.glb";
        model = state.scene.add(e);
    }
    ~Fixture() { ImGui::DestroyContext(context); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    Json ok(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = commands.execute(name, args, {});
        if (!r.ok) std::printf("  %s: %s\n", name, r.error.c_str());
        GIANT_CHECK(r.ok);
        return r.value;
    }
    usize steps() { return ok("get_history")["undo"].size(); }
    void look() { ok("set_person_look", {{"name", "villager"}, {"entity", model}}); }

    void draw() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(700, 1600);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(300, 1600));
        ImGui::Begin("people", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::PushItemWidth(150.0f);
        if (tab) tab();
        ImGui::PopItemWidth();
        bottom = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
    }
    void away() {
        mouse = {-100.0f, -100.0f};
        draw();
        draw();
    }
    std::optional<ImVec2> find(std::initializer_list<Step> path) {
        ImGuiID id = ImGui::FindWindowByName("people")->ID;
        for (const Step& s : path) {
            if (const char* const* text = std::get_if<const char*>(&s)) id = ImHashStr(*text, 0, id);
            else id = ImHashData(&std::get<int>(s), sizeof(int), id);
        }
        for (float y = 2.0f; y < bottom; y += 6.0f) {
            for (const float x : {40.0f, 12.0f, 90.0f, 150.0f, 210.0f}) {
                mouse = ImVec2(x, y);
                draw();
                if (GImGui->HoveredId == id) return mouse;
            }
        }
        std::printf("  no control %s\n", std::get_if<const char*>(&*(path.end() - 1)) != nullptr ? std::get<const char*>(*(path.end() - 1)) : "(number)");
        return std::nullopt;
    }
    void press() {
        down = true;
        draw();
        down = false;
        draw();
        draw();
    }
    bool click(std::initializer_list<Step> path) {
        away();
        if (!find(path)) return false;
        press();
        away();
        return true;
    }
    bool shows(std::initializer_list<Step> path) {
        away();
        const bool there = find(path).has_value();
        away();
        return there;
    }
    bool drag(std::initializer_list<Step> path, float by) {
        away();
        const std::optional<ImVec2> at = find(path);
        if (!at) return false;
        down = true;
        draw();
        for (int i = 1; i <= 10; ++i) {
            mouse.x = at->x + by * static_cast<float>(i) / 10.0f;
            draw();
        }
        down = false;
        draw();
        away();
        return true;
    }
    void key(ImGuiKey k) {
        ImGui::GetIO().AddKeyEvent(k, true);
        draw();
        ImGui::GetIO().AddKeyEvent(k, false);
        draw();
    }
    // Opens a list, types what to find (or use), and takes it.
    bool pick(std::initializer_list<Step> path, const char* text) {
        if (!click(path)) return false;
        draw();
        ImGui::GetIO().AddInputCharactersUTF8(text);
        draw();
        draw();
        key(ImGuiKey_Enter);
        away();
        return true;
    }
    // The nth row of the open list (a plain one, with no search).
    void take(int n) {
        GIANT_CHECK(!GImGui->OpenPopupStack.empty() && GImGui->OpenPopupStack.back().Window != nullptr);
        if (GImGui->OpenPopupStack.empty() || GImGui->OpenPopupStack.back().Window == nullptr) return;
        const ImGuiWindow* popup = GImGui->OpenPopupStack.back().Window;
        mouse = ImVec2(popup->Pos.x + 30.0f, popup->Pos.y + ImGui::GetStyle().WindowPadding.y + 6.0f + static_cast<float>(n) * ImGui::GetTextLineHeightWithSpacing());
        press();
        away();
    }
    bool write(std::initializer_list<Step> path, const char* text) {
        if (!click(path)) return false;
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
        key(ImGuiKey_A);
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
        draw();
        ImGui::GetIO().AddInputCharactersUTF8(text);
        draw();
        key(ImGuiKey_Enter);
        away();
        return true;
    }
    // What a scene's loading would refuse.
    bool sound() const {
        const world::Scene& s = state.scene;
        for (const world::PersonLook& l : s.person_looks) {
            if (world::check_person_look(l)) return false;
        }
        for (const world::Routine& r : s.routines) {
            if (world::check_routine(r)) return false;
        }
        for (const world::Behaviour& b : s.behaviours) {
            if (world::check_behaviour(b)) return false;
        }
        for (const world::Person& p : s.people) {
            if (world::check_person(p)) return false;
        }
        return !world::check_people(s.places, s.person_looks, s.routines, s.people, s.next_person_id) && !world::check_behaviours(s.behaviours, s.people);
    }
};

} // namespace

GIANT_TEST("people editors: the clock, words, free names and one more part of the day") {
    GIANT_CHECK(clock_text(8.5) == "08:30" && clock_text(24.0) == "00:00" && clock_text(23.999) == "00:00" && clock_text(-1.0) == "23:00");
    GIANT_CHECK(word_of("Go to Work!") == "go_to_work" && word_of("  --  ").empty() && word_of("a - b_") == "a_b" && word_of("caf\xc3\xa9") == "caf");
    GIANT_CHECK(word_of(std::string(500, 'x')).size() == world::k_max_tag_bytes && world::place_tag_ok(word_of("Sit down, 2")));
    const auto taken = [](const std::string& n) { return n == "Day" || n == "Day 2"; };
    GIANT_CHECK(free_name("Day", taken) == "Day 3" && free_name("Night", taken) == "Night");
    const std::string longest(world::k_max_name_bytes, 'n');
    GIANT_CHECK(free_name(longest, [&](const std::string& n) { return n == longest; }).size() == world::k_max_name_bytes);

    world::Routine r;
    GIANT_CHECK(!add_routine_part(r));
    r.name = "day";
    r.entries.push_back({20.0f, "sleep", world::RoutineAt::home, {}, 1.4f});
    GIANT_CHECK(add_routine_part(r) == std::optional<usize>(0) && r.entries[0].from == 8.0f && r.entries[1].from == 20.0f);
    usize added = 0;
    while (add_routine_part(r)) ++added;
    GIANT_CHECK(added == world::k_max_routine_entries - 2 && !world::check_routine(r));
    // Any day at all: what is added always keeps it one that can be.
    std::mt19937 random(7);
    for (int n = 0; n < 2000; ++n) {
        world::Routine any;
        any.name = "any";
        float from = static_cast<float>(random() % 1000u) / 100.0f;
        while (from < 24.0f && any.entries.size() < 23) {
            any.entries.push_back({from, "x", world::RoutineAt::stay, {}, 1.4f});
            from += static_cast<float>(random() % 600u + 1u) / 100.0f;
        }
        add_routine_part(any);
        GIANT_CHECK(!world::check_routine(any));
    }
}

GIANT_TEST("people editors: a look, a routine or a behaviour given another name takes its people along, undone too") {
    Fixture f;
    f.look();
    f.ok("set_routine", {{"name", "day"}, {"entries", {{{"from", 8}, {"activity", "work"}}}}});
    f.ok("set_routine", {{"name", "night"}, {"entries", {{{"from", 20}, {"activity", "work"}}}}});
    f.ok("set_behaviour", {{"name", "calm"}, {"states", {{{"name", "a"}}}}});
    f.ok("create_people", {{"people", {{{"look", "villager"}, {"position", {0, 0, 0}}, {"routine", "day"}, {"behaviour", "calm"}},
                                       {{"look", "villager"}, {"position", {1, 0, 0}}, {"routine", "night"}}}}});
    const std::vector<world::Person>& people = f.state.scene.people;
    GIANT_CHECK(f.ok("set_person_look", {{"name", "villager"}, {"new_name", "farmer"}})["people"] == 2);
    GIANT_CHECK(f.ok("set_routine", {{"name", "day"}, {"new_name", "early"}, {"entries", {{{"from", 6}, {"activity", "work"}}}}})["people"] == 1);
    GIANT_CHECK(f.ok("set_behaviour", {{"name", "calm"}, {"new_name", "still"}, {"states", {{{"name", "a"}}}}})["people"] == 1);
    GIANT_CHECK(people[0].look == "farmer" && people[1].look == "farmer" && people[0].routine == "early" && people[1].routine == "night" && people[0].behaviour == "still" && f.sound());
    for (int i = 0; i < 3; ++i) f.ok("undo");
    GIANT_CHECK(people[0].look == "villager" && people[0].routine == "day" && people[0].behaviour == "calm" && f.state.scene.routines[0].entries[0].from == 8.0f && f.sound());
    for (int i = 0; i < 3; ++i) f.ok("redo");
    GIANT_CHECK(people[1].look == "farmer" && people[0].routine == "early" && f.sound());
    // Refused: a name taken, one of nothing; and a new look like none.
    const auto refused = [&f](const char* name, const Json& args) { return !f.commands.execute(name, args, {}).ok; };
    GIANT_CHECK(refused("set_routine", {{"name", "early"}, {"new_name", "night"}, {"entries", {{{"from", 6}, {"activity", "work"}}}}}));
    GIANT_CHECK(refused("set_routine", {{"name", "new"}, {"new_name", "newer"}, {"entries", {{{"from", 6}, {"activity", "work"}}}}}));
    GIANT_CHECK(refused("set_person_look", {{"name", "copy"}, {"like", "nobody"}}) && refused("set_person_look", {{"name", "farmer"}, {"like", "farmer"}}));
    f.ok("set_person_look", {{"name", "copy"}, {"like", "farmer"}, {"height", 2}});
    GIANT_CHECK(f.state.scene.person_looks.size() == 2 && f.state.scene.person_looks[1].mesh == "people/villager.glb" && f.state.scene.person_looks[1].height == 2.0f);
}

GIANT_TEST("people editors: places taken away or named anew under a routine lock nothing; undo keeps everyone") {
    Fixture f;
    f.look();
    for (const char* place : {"mill", "inn", "well"}) f.ok("create_place", {{"name", place}, {"position", {5, 0, 0}}});
    f.ok("set_routine", {{"name", "day"}, {"entries", {{{"from", 6}, {"activity", "work"}, {"at", "place"}, {"name", "mill"}}, {{"from", 12}, {"activity", "eat"}, {"at", "place"}, {"name", "inn"}}}}});
    f.ok("set_behaviour", {{"name", "drinks"}, {"states", {{{"name", "a"}, {"activity", "drink"}, {"at", "place"}, {"place", "well"}}}}});
    f.ok("create_people", {{"people", {{{"look", "villager"}, {"home", "well"}, {"routine", "day"}}}}});
    const world::Scene& scene = f.state.scene;
    // Another name goes everywhere the place is named, and back.
    f.ok("set_place", {{"name", "well"}, {"new_name", "fountain"}});
    f.ok("set_place", {{"name", "mill"}, {"new_name", "bakery"}});
    GIANT_CHECK(scene.people[0].home == "fountain" && scene.behaviours[0].states[0].does.name == "fountain" && scene.routines[0].entries[0].name == "bakery" && f.sound());
    GIANT_CHECK(!f.commands.execute("set_place", {{"name", "inn"}, {"new_name", "bakery"}}, {}).ok);
    f.ok("undo");
    f.ok("undo");
    GIANT_CHECK(scene.people[0].home == "well" && scene.behaviours[0].states[0].does.name == "well" && scene.routines[0].entries[0].name == "mill" && f.sound());
    // Two gone: one can be put right after the other, and the routine copied meanwhile.
    f.ok("remove_place", {{"name", "mill"}});
    f.ok("remove_place", {{"name", "inn"}});
    f.tab = [&f] { f.panel.draw_routines(); };
    f.draw();
    GIANT_CHECK(f.click({"routines", "day", 0, "##part"}) && f.pick({"routines", "day", 0, "##part", "Place"}, "well") && scene.routines[0].entries[0].name == "well" && scene.routines[0].entries[1].name == "inn");
    GIANT_CHECK(f.click({"routines", "day", "Copy"}) && scene.routines.size() == 2 && f.panel.problem().empty());
    GIANT_CHECK(!f.commands.execute("set_routine", {{"name", "new"}, {"entries", {{{"from", 6}, {"activity", "work"}, {"at", "place"}, {"name", "nowhere"}}}}}, {}).ok);
    // A person changed, then its look named anew outside the history (a script): undo keeps the person.
    const world::PersonId id = scene.people[0].id;
    f.ok("set_person", {{"id", id}, {"name", "Ada"}});
    f.state.scene.person_looks[0].name = "farmer";
    f.state.scene.people[0].look = "farmer";
    f.ok("undo");
    GIANT_CHECK(scene.people.size() == 1 && scene.people[0].look == "farmer" && scene.people[0].name.empty() && f.sound());
    // A mod's people hold a name fast.
    world::Person mods = scene.people[0];
    mods.id = world::mod_person_id(0, 1);
    f.state.scene.people.push_back(mods);
    GIANT_CHECK(!f.commands.execute("set_person_look", {{"name", "farmer"}, {"new_name", "baker"}}, {}).ok && f.commands.execute("set_person_look", {{"name", "farmer"}, {"height", 2}}, {}).ok);
}

GIANT_TEST("people editors: a look from the picked model, dressed, coloured, copied and removed") {
    Fixture f;
    f.tab = [&f] { f.panel.draw_looks(); };
    const std::vector<world::PersonLook>& looks = f.state.scene.person_looks;
    f.draw();
    GIANT_CHECK(f.click({"New look from the picked model"}) && looks.empty()); // (nothing picked)
    f.state.selected = f.model;
    GIANT_CHECK(f.click({"New look from the picked model"}) && looks.size() == 1 && looks[0].name == "Villager");
    const usize steps = f.steps();
    GIANT_CHECK(f.drag({"looks", "Villager", "Size"}, 40.0f) && looks[0].height != 1.0f && f.steps() == steps + 1);
    GIANT_CHECK(f.click({"looks", "Villager", "Add a colour"}) && f.click({"looks", "Villager", "Add a colour"}) && looks[0].tints.size() == 2);
    GIANT_CHECK(f.pick({"looks", "Villager", "##new activity"}, "Sit Down") && looks[0].activities.size() == 1 && looks[0].activities[0].activity == "sit_down");
    GIANT_CHECK(f.click({"looks", "Villager", 0, "##activity"}) && f.pick({"looks", "Villager", 0, "##activity", "Plays"}, "Sit Loop") && looks[0].activities[0].clip == "Sit Loop");
    GIANT_CHECK(f.click({"looks", "Villager", 0, "##activity", "Repeats"}) && !looks[0].activities[0].loop);
    // One taken out: the next, now in its place, is closed as it was.
    GIANT_CHECK(f.pick({"looks", "Villager", "##new activity"}, "Wave") && looks[0].activities.size() == 2);
    GIANT_CHECK(f.click({"looks", "Villager", 0, "##activity", "Take it out"}) && looks[0].activities.size() == 1 && looks[0].activities[0].activity == "wave");
    GIANT_CHECK(!f.shows({"looks", "Villager", 0, "##activity", "Repeats"}));
    f.ok("set_entity", {{"id", f.model}, {"roughness", 0.25}});
    GIANT_CHECK(f.click({"looks", "Villager", "Dress it as the picked model"}) && looks[0].material.roughness == 0.25f && looks[0].tints.size() == 2 && looks[0].height == 1.0f);
    f.ok("set_person_look", {{"name", "Villager"}, {"matched", {"walk", "idle"}}});
    GIANT_CHECK(f.pick({"looks", "Villager", "##more"}, "run") && looks[0].matched.size() == 3 && f.click({"looks", "Villager", 0, icons::x}) && looks[0].matched.size() == 2 && looks[0].matched[0] == "idle");
    GIANT_CHECK(f.click({"looks", "Villager", "Walks with any animation"}) && looks[0].matched == std::vector<std::string>{"*"});
    GIANT_CHECK(f.click({"looks", "Villager", "Copy"}) && looks.size() == 2 && looks[1].name == "Villager 2" && looks[1].tints.size() == 2);
    GIANT_CHECK(f.click({"looks", "Villager 2", "Remove"}) && looks.size() == 1 && looks[0].name == "Villager"); // (the copy, picked since)
    f.ok("create_people", {{"people", {{{"look", "Villager"}, {"position", {0, 0, 0}}}}}});
    GIANT_CHECK(f.click({"looks", "Villager", "Remove"}) && looks.size() == 1 && f.panel.problem().starts_with("1 person has this look"));
    GIANT_CHECK(f.write({"looks", "Villager", "Name"}, "Baker") && looks[0].name == "Baker" && f.state.scene.people[0].look == "Baker" && f.sound());
}

GIANT_TEST("people editors: a day made, its hours dragged, its places picked, its alarm set") {
    Fixture f;
    f.ok("create_place", {{"name", "The mill"}, {"position", {5, 0, 0}}, {"tags", {"work"}}});
    f.tab = [&f] { f.panel.draw_routines(); };
    f.draw();
    const std::vector<world::Routine>& routines = f.state.scene.routines;
    GIANT_CHECK(f.click({"New routine"}) && routines.size() == 1 && routines[0].entries.size() == 4 && f.sound());
    if (routines.empty()) return;
    const usize steps = f.steps();
    GIANT_CHECK(f.click({"routines", "Day", 1, "##part"}));
    GIANT_CHECK(f.drag({"routines", "Day", 1, "##part", "Begins"}, 30.0f) && f.steps() == steps + 1);
    const float from = routines[0].entries[1].from;
    GIANT_CHECK(from > 7.0f && from < 18.0f && from != 8.0f && std::fabs(from * 12.0f - std::round(from * 12.0f)) < 0.001f);
    GIANT_CHECK(f.pick({"routines", "Day", 1, "##part", "Does"}, "Grind flour") && routines[0].entries[1].activity == "grind_flour");
    // Enter with nothing typed takes the only one there is, never nothing.
    GIANT_CHECK(f.pick({"routines", "Day", 1, "##part", "Kind of place"}, "") && routines[0].entries[1].name == "work" && f.panel.problem().empty());
    GIANT_CHECK(f.click({"routines", "Day", 1, "##part", "Where"}));
    f.take(2); // (to a place: the first there is)
    GIANT_CHECK(routines[0].entries[1].at == world::RoutineAt::place && routines[0].entries[1].name == "The mill");
    // The longest part, the night, is split over midnight: the new part is the day's first, and open; the
    // one that was open still is, a place further down.
    GIANT_CHECK(f.click({"routines", "Day", "Add a part of the day"}) && routines[0].entries.size() == 5);
    const usize added = routines[0].entries[2].activity == "grind_flour" ? 0 : 2, was = added == 0 ? 2 : 1;
    f.draw();
    GIANT_CHECK(f.shows({"routines", "Day", static_cast<int>(added), "##part", "Begins"}) && f.shows({"routines", "Day", static_cast<int>(was), "##part", "Begins"}));
    GIANT_CHECK(!f.shows({"routines", "Day", 3, "##part", "Begins"}));
    GIANT_CHECK(f.click({"routines", "Day", "Add what it does when alarmed"}) && f.click({"routines", "Day", "Add what it does when alarmed"}));
    GIANT_CHECK(routines[0].alarmed.size() == 2 && routines[0].alarmed[1].does.activity == "flee" && routines[0].alarmed[1].over > routines[0].alarmed[0].over);
    GIANT_CHECK(f.click({"routines", "Day", "alarmed", 0, "##alarm"}) && f.drag({"routines", "Day", "alarmed", 0, "##alarm", "From alarm"}, 20.0f) && routines[0].alarmed[0].over > 0.0f && routines[0].alarmed[0].over < routines[0].alarmed[1].over && routines[0].alarmed[0].over != 0.2f);
    f.ok("undo");
    // Undone while it is shown: the controls follow.
    f.ok("undo");
    f.draw();
    GIANT_CHECK(f.click({"routines", "Day", "Add what it does when alarmed"}) && routines[0].alarmed.size() == 2 && f.panel.problem().empty() && f.sound());
    GIANT_CHECK(f.write({"routines", "Day", "Name"}, "Miller") && routines[0].name == "Miller" && routines[0].alarmed.size() == 2);
    GIANT_CHECK(f.click({"routines", "Miller", "Remove"}) && routines.empty());
}

GIANT_TEST("people editors: a behaviour's states and changes; one renamed or taken out keeps the rest whole") {
    Fixture f;
    f.tab = [&f] { f.panel.draw_behaviours(); };
    f.draw();
    const std::vector<world::Behaviour>& all = f.state.scene.behaviours;
    GIANT_CHECK(f.click({"New behaviour"}) && all.size() == 1 && all[0].states.size() == 3 && f.sound());
    if (all.empty()) return;
    const char* name = "Runs from shots";
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state"}));
    GIANT_CHECK(f.write({"behaviours", name, 1, "##state", "State"}, "Run Home") && all[0].states[1].name == "run_home" && all[0].states[0].transitions[0].to == "run_home");
    GIANT_CHECK(f.write({"behaviours", name, 1, "##state", "State"}, "hide") && all[0].states[1].name == "run_home" && !f.panel.problem().empty());
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", 0, "##change"}) && f.click({"behaviours", name, 1, "##state", 0, "##change", 0, "When"}));
    f.take(6); // (the time of day)
    GIANT_CHECK(all[0].states[1].transitions[0].conditions[0].when == world::BehaviourWhen::hour && f.sound());
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", 0, "##change", "And when..."}) && all[0].states[1].transitions[0].conditions.size() == 2);
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", 1, "##change"}) && f.click({"behaviours", name, 1, "##state", 1, "##change", "Try it sooner"}));
    GIANT_CHECK(all[0].states[1].transitions[0].conditions[0].when == world::BehaviourWhen::failed && all[0].states[1].transitions[1].conditions.size() == 2);
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", 1, "##change", 1, "Take this out"}) && all[0].states[1].transitions[1].conditions.size() == 1);
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", 1, "##change", "Remove"}) && all[0].states[1].transitions.size() == 1);
    GIANT_CHECK(f.click({"behaviours", name, "Add a state"}) && f.click({"behaviours", name, "Add a state"}) && all[0].states.size() == 5 && f.sound());
    GIANT_CHECK(f.shows({"behaviours", name, 1, "##state", 0, "##change", "Goes to"}));
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", "Begin here"}) && all[0].states[0].name == "run_home" && all[0].states[1].name == "day");
    // (The one that was open moved up, open still; the one now in its place is as it was, closed.)
    GIANT_CHECK(f.shows({"behaviours", name, 0, "##state", "Add a change"}) && !f.shows({"behaviours", name, 1, "##state", "Add a change"}));
    GIANT_CHECK(f.shows({"behaviours", name, 0, "##state", 0, "##change", "Goes to"})); // (its change too)
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state"}));
    GIANT_CHECK(f.click({"behaviours", name, 1, "##state", "Remove state"}) && all[0].states.size() == 4 && f.sound());
    for (const world::BehaviourState& s : all[0].states) {
        for (const world::BehaviourTransition& t : s.transitions) GIANT_CHECK(t.to != "day");
    }
}

GIANT_TEST("people editors: a person added, given a look, home, routine and behaviour, and removed") {
    Fixture f;
    world::PersonId shown = 0;
    f.tab = [&] {
        if (const auto made = f.panel.draw_add_person()) shown = *made;
        if (const world::Person* p = world::find_person(f.state.scene.people, shown)) f.panel.draw_person(*p);
    };
    f.draw();
    const std::vector<world::Person>& people = f.state.scene.people;
    GIANT_CHECK(f.click({"Add a person"}) && people.empty()); // (no look yet)
    f.look();
    f.ok("create_place", {{"name", "Inn"}, {"position", {5, 0, 0}}});
    f.ok("set_routine", {{"name", "day"}, {"entries", {{{"from", 8}, {"activity", "work"}}}}});
    f.ok("set_behaviour", {{"name", "calm"}, {"states", {{{"name", "a"}}}}});
    GIANT_CHECK(f.click({"Add a person"}) && people.size() == 1 && shown == people[0].id);
    if (people.empty()) return;
    const int id = static_cast<int>(shown);
    GIANT_CHECK(f.write({id, "Name"}, "Ada") && people[0].name == "Ada");
    GIANT_CHECK(f.pick({id, "Home"}, "in") && people[0].home == "Inn");
    GIANT_CHECK(f.pick({id, "Routine"}, "day") && people[0].routine == "day");
    GIANT_CHECK(f.pick({id, "Behaviour"}, "calm") && people[0].behaviour == "calm");
    const usize steps = f.steps();
    GIANT_CHECK(f.drag({id, "Faces"}, 30.0f) && people[0].yaw != 0.0f && f.steps() == steps + 1);
    f.ok("set_person_look", {{"name", "villager"}, {"tints", {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}});
    const u32 tint = world::person_tint(f.state.scene.person_looks[0], people[0].seed);
    GIANT_CHECK(f.click({id, "Another colour"}) && world::person_tint(f.state.scene.person_looks[0], people[0].seed) == (tint + 1) % 3);
    GIANT_CHECK(f.click({id, "Remove person"}) && people.empty());
    f.ok("undo");
    GIANT_CHECK(people.size() == 1 && people[0].name == "Ada" && f.sound());
}

GIANT_TEST("people editors stress: clicks, drags and typing everywhere while the scene changes; nothing asked is refused") {
    for (u32 seed = 1; seed <= 8; ++seed) {
        Fixture f;
        std::mt19937 random(seed);
        f.state.selected = f.model;
        f.look();
        f.ok("create_place", {{"name", "Inn ##1"}, {"position", {5, 0, 0}}, {"tags", {"work", "rest"}}});
        const std::function<void()> tabs[] = {[&f] { f.panel.draw_looks(); }, [&f] { f.panel.draw_routines(); }, [&f] { f.panel.draw_behaviours(); },
                                              [&f] {
                                                  f.panel.draw_add_person();
                                                  if (!f.state.scene.people.empty()) f.panel.draw_person(f.state.scene.people.back());
                                              }};
        const char* words[] = {"Sleep Late", "x", "", "%s%n", "##", "Day", "caf\xc3\xa9", "9999999999", "a_b c"};
        std::string said;
        for (int n = 0; n < 2500; ++n) {
            f.tab = tabs[n / 125 % 4];
            f.mouse.x = static_cast<float>(random() % 300u); // (one at a time: the same on every compiler)
            f.mouse.y = static_cast<float>(random() % 1000u) * std::min(f.bottom + 40.0f, 1590.0f) / 1000.0f;
            const u32 what = static_cast<u32>(random() % 24u);
            if (what < 14) f.press();
            else if (what < 19) {
                f.down = true;
                f.draw();
                f.mouse.x += static_cast<float>(random() % 200u) - 100.0f;
                f.draw();
                f.down = false;
                f.draw();
            } else if (what < 21) {
                ImGui::GetIO().AddInputCharactersUTF8(words[random() % std::size(words)]);
                f.draw();
            } else if (what == 21) f.key(ImGuiKey_Enter);
            else if (what == 22 && n % 40 == 0) (void)f.commands.execute(f.state.scene.places.empty() ? "create_place" : "remove_place", f.state.scene.places.empty() ? Json{{"name", "Inn ##1"}, {"position", {5, 0, 0}}, {"tags", {"work"}}} : Json{{"name", "Inn ##1"}}, {});
            else if (what == 22) (void)f.commands.execute(random() % 3u != 0 ? "undo" : "redo", Json::object(), {});
            else f.key(ImGuiKey_Escape);
            const std::string& problem = f.panel.problem();
            // Only what the panel itself says no to in plain words.
            if (!problem.empty() && !problem.starts_with("It needs a name") && !problem.starts_with("There is ") && !problem.starts_with("A state's name") &&
                problem.find("Give them another first") == std::string::npos && problem.find("has its animation already") == std::string::npos) {
                said = problem;
                break;
            }
            if (!f.sound()) {
                said = "the scene is broken";
                break;
            }
        }
        if (!said.empty()) std::printf("  seed %u: %s\n", seed, said.c_str());
        GIANT_CHECK(said.empty());
    }
}
