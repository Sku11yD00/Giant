// The Destruction panel and the Details card "Breaking", clicked and dragged in a window without a GPU:
// what they change, as one undo step each; the world's amounts kept with the scene and followed.
#include "../src/break_effects.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/fire_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/smoke_state.h"
#include "../src/ui/destruction_panel.h"

#include "giant_test.h"

#include <imgui.h>
#include <imgui_internal.h> // GetHoveredID

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    BreakEffects breaking;
    SmokeState smoke;
    FireState fire;
    EditorState state;
    ImGuiContext* ctx = ImGui::CreateContext();
    Cards cards;
    u32 epoch = 1;
    DestructionPanel panel{commands, state};

    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        state.break_effects = &breaking;
        state.smoke = &smoke;
        state.fire = &fire;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        add_breaking_card(commands, state);
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        ImGui::GetIO().IniFilename = nullptr;
    }
    ~Fixture() { ImGui::DestroyContext(ctx); }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    Json ok(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = commands.execute(name, args, {});
        if (!r.ok) std::printf("  %s: %s\n", name, r.error.c_str());
        GIANT_CHECK(r.ok);
        return r.value;
    }
    usize steps() { return ok("get_history")["undo"].size(); }
    void frame(ImVec2 mouse, bool down, const std::function<void()>& draw) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(800, 1400);
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(300, 1400));
        ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoDecoration);
        draw();
        ImGui::End();
        ImGui::Render();
    }
    // The picked thing's card, as the Details panel draws it.
    void card(world::EntityId id) {
        const world::Entity* e = state.scene.find(id);
        const DetailsCardSpec* spec = state.details_cards.find("Breaking");
        if (e == nullptr || spec == nullptr || !spec->shows(*e)) return;
        DetailsEdit edit;
        if (!ImGui::IsAnyItemActive()) ++epoch;
        edit.run = [this](std::string_view command, Json args) { // (as EditorPanels::edit_group)
            GIANT_CHECK(commands.execute(command, args, {(static_cast<u64>(ImGui::GetItemID()) << 32) | epoch, true}).ok);
        };
        if (cards.begin(spec->title, spec->icon, std::span<const std::string>(spec->settings), spec->about)) {
            spec->draw(*e, edit);
            cards.end();
        }
    }
    // Where a control is: swept for with the mouse, by what it hovers.
    std::optional<ImVec2> find(const char* label, const std::function<void()>& draw) {
        ImGuiID wanted = 0;
        const auto look = [&] {
            wanted = ImGui::GetID(label);
            draw();
        };
        for (float y = 4.0f; y < 1390.0f; y += 6.0f) {
            const ImVec2 at{60.0f, y};
            frame(at, false, look);
            frame(at, false, look);
            if (ImGui::GetHoveredID() == wanted) return at;
        }
        return std::nullopt;
    }
    bool click(const char* label, const std::function<void()>& draw) {
        const std::optional<ImVec2> at = find(label, draw);
        if (!at) return false;
        frame(*at, true, draw);
        frame(*at, false, draw);
        frame({-100, -100}, false, draw);
        return true;
    }
    // Held and pulled `by` points to the right over ten frames.
    bool drag(const char* label, float by, const std::function<void()>& draw) {
        const std::optional<ImVec2> at = find(label, draw);
        if (!at) return false;
        frame(*at, true, draw);
        for (int i = 1; i <= 10; ++i) frame({at->x + by * static_cast<float>(i) / 10.0f, at->y}, true, draw);
        frame({at->x + by, at->y}, false, draw);
        for (int i = 0; i < 2; ++i) frame({-100, -100}, false, draw);
        return true;
    }
};

} // namespace

GIANT_TEST("destruction panel: the world's amounts are the scene's: undone, and followed by what breaks") {
    Fixture f;
    f.ok("set_break_effects", {{"dust", 0.5}, {"shake", 0}});
    f.ok("set_smoke", {{"share", 2}});
    f.ok("set_fire", {{"on", false}, {"spread", 3}});
    f.ok("set_damage_marks", {{"most", 100}});
    const world::Destruction d = f.state.scene.destruction;
    GIANT_CHECK(d.dust == 0.5f && d.shake == 0.0f && d.chips == 1.0f && d.smoke == 2.0f && !d.fire && d.fire_spread == 3.0f && d.most_marks == 100 && d.marks);
    GIANT_CHECK(f.breaking.settings.dust == 0.5f && f.smoke.settings.amount == 2.0f && !f.fire.settings.on && f.physics.marks().settings.most == 100);
    const usize steps = f.steps();
    GIANT_CHECK(steps == 4);
    f.ok("set_break_effects"); // (asked, not changed: nothing to undo)
    f.ok("set_smoke", {{"share", 2}, {"clear", true}});
    GIANT_CHECK(f.steps() == steps);
    f.ok("undo");
    f.ok("undo");
    GIANT_CHECK(f.fire.settings.on && f.fire.settings.spread == 1.0f && f.physics.marks().settings.most == 2048 && f.smoke.settings.amount == 2.0f);
    f.ok("redo");
    GIANT_CHECK(!f.fire.settings.on && f.fire.settings.spread == 3.0f);
    // Another scene: its own amounts, followed the next frame.
    f.ok("new_scene");
    follow_destruction(f.state);
    GIANT_CHECK(f.breaking.settings.dust == 1.0f && f.smoke.settings.amount == 1.0f && f.fire.settings.on);
}

GIANT_TEST("destruction panel: dragging a number is one undo step; its switches and a level of its own do as they say") {
    Fixture f;
    const auto draw = [&f] { f.panel.draw(); };
    GIANT_CHECK(f.drag("Dust", 60.0f, draw));
    GIANT_CHECK(f.state.scene.destruction.dust > 1.2f && f.steps() == 1);
    f.ok("undo");
    GIANT_CHECK(f.state.scene.destruction.dust == 1.0f && f.breaking.settings.dust == 1.0f);
    GIANT_CHECK(f.click("Leave marks", draw) && !f.state.scene.destruction.marks && !f.physics.marks().settings.on);
    GIANT_CHECK(f.click("Blasts set fires", draw) && !f.state.scene.destruction.fire);
    GIANT_CHECK(f.state.scene.destruction.glass_shatters && f.click("Glass shatters by itself", draw) && !f.state.scene.destruction.glass_shatters);
    f.ok("undo");
    GIANT_CHECK(f.state.scene.destruction.glass_shatters);
    GIANT_CHECK(f.drag("Fire spreads", 60.0f, draw) && f.state.scene.destruction.fire_spread > 1.2f);
    GIANT_CHECK(f.drag("Bent pieces", 10.0f, draw) && f.physics.destruction().max_bends.has_value());
    GIANT_CHECK(!f.physics.destruction().chosen.has_value());
}

GIANT_TEST("destruction panel: everything made breakable a file at a time, one undo step; sets when ticked, never what moves") {
    Fixture f;
    const auto draw = [&f] { f.panel.draw(); };
    const usize none = f.steps();
    GIANT_CHECK(f.click("Make everything breakable", draw) && f.steps() == none); // (nothing there)
    std::vector<world::EntityId> walls;
    for (int i = 0; i < 12; ++i) {
        walls.push_back(f.ok("create_entity", {{"shape", "cube"}, {"position", {i * 10, 0, 0}}, {"scale", {4, 3 + i % 6, 0.3}}, {"surface", "brick"}})["id"].get<world::EntityId>());
    }
    const world::EntityId crate = f.ok("create_entity", {{"shape", "cube"}, {"body", "dynamic"}})["id"].get<world::EntityId>();
    const world::EntityId part = f.ok("create_entity", {{"shape", "cube"}, {"position", {0, 0, 50}}})["id"].get<world::EntityId>();
    f.ok("create_kit", {{"name", "Pillar"}, {"from_entities", {part}}, {"replace_entities", true}});
    const usize before = f.steps();
    const auto shape = [&f](world::EntityId id) { return f.state.scene.find(id)->shape; };
    GIANT_CHECK(f.click("Make everything breakable", draw));
    for (int i = 0; i < 200; ++i) f.frame({-100, -100}, false, draw);
    for (const world::EntityId id : walls) GIANT_CHECK(shape(id) == world::Shape::kit);
    GIANT_CHECK(shape(crate) == world::Shape::cube && !f.state.scene.find_kit("Pillar")->breakable);
    GIANT_CHECK(f.state.scene.kits.size() == 7 && f.steps() == before + 1);
    f.ok("undo");
    for (const world::EntityId id : walls) GIANT_CHECK(shape(id) == world::Shape::cube);
    GIANT_CHECK(f.state.scene.kits.size() == 1);
    f.ok("redo");
    for (const world::EntityId id : walls) GIANT_CHECK(shape(id) == world::Shape::kit);
    GIANT_CHECK(f.state.scene.kits.size() == 7);
    GIANT_CHECK(f.click("Building sets too", draw) && f.click("Make everything breakable", draw));
    for (int i = 0; i < 50; ++i) f.frame({-100, -100}, false, draw);
    GIANT_CHECK(f.state.scene.find_kit("Pillar")->breakable && shape(crate) == world::Shape::cube);
}

GIANT_TEST("breaking card: a block is made breakable at a click, its strength set by one drag, undone in one step each") {
    Fixture f;
    const world::EntityId wall = f.ok("create_entity", {{"shape", "cube"}, {"scale", {4, 3, 0.3}}, {"surface", "brick"}})["id"].get<world::EntityId>();
    const auto draw = [&f, wall] { f.card(wall); };
    const usize before = f.steps();
    GIANT_CHECK(f.click("Make breakable", draw));
    const world::Entity* e = f.state.scene.find(wall);
    GIANT_CHECK(e != nullptr && e->shape == world::Shape::kit && f.steps() == before + 1);
    const auto kit = [&]() -> const world::Kit& { return *f.state.scene.find_kit(f.state.scene.find(wall)->kit); };
    GIANT_CHECK(kit().breakable && kit().strength == 0.0f);
    GIANT_CHECK(f.drag("Strength", 40.0f, draw));
    GIANT_CHECK(kit().strength > world::k_default_kit_strength && f.steps() == before + 2); // (many frames, one step)
    GIANT_CHECK(!kit().other_cuts.empty() && kit().other_cuts.begin()->strength == kit().strength);
    GIANT_CHECK(f.drag("Burns", 30.0f, draw) && kit().burns > 1.0f && f.steps() == before + 3);
    GIANT_CHECK(f.click("One with its neighbours", draw) && !kit().joins && f.steps() == before + 4);
    GIANT_CHECK(f.click("Breaks", draw) && !kit().breakable);
    GIANT_CHECK(!f.find("Strength", draw).has_value()); // (what does not break has none)
    for (int i = 0; i < 5; ++i) f.ok("undo");
    e = f.state.scene.find(wall);
    GIANT_CHECK(e != nullptr && e->shape == world::Shape::cube);
    // How abandoned it is stays its own to change: in no piece, where it would win over the wall's.
    f.ok("set_entity", {{"id", wall}, {"grime", {{"abandoned", 0.7}}}});
    f.ok("make_breakable", {{"ids", {wall}}});
    e = f.state.scene.find(wall);
    GIANT_CHECK(e != nullptr && e->shape == world::Shape::kit && e->material.grime.abandoned == 0.7f);
    for (const world::KitPiece& p : kit().pieces) GIANT_CHECK(!p.material.grime.abandoned);
}

GIANT_TEST("breaking card: what cannot break stays as it is; what is neither a model nor a block has no such card") {
    Fixture f;
    const world::EntityId crate = f.ok("create_entity", {{"shape", "cube"}, {"body", "dynamic"}})["id"].get<world::EntityId>();
    const world::EntityId ball = f.ok("create_entity", {{"shape", "sphere"}})["id"].get<world::EntityId>();
    const auto draw = [&f, crate] { f.card(crate); };
    const usize before = f.steps();
    GIANT_CHECK(f.click("Make breakable", draw) && f.steps() == before && f.state.scene.find(crate)->shape == world::Shape::cube);
    const DetailsCardSpec* spec = f.state.details_cards.find("Breaking");
    GIANT_CHECK(spec != nullptr && spec->shows(*f.state.scene.find(crate)) && !spec->shows(*f.state.scene.find(ball)));
}

GIANT_TEST("breaking card: while playing nothing is made breakable, and a kit stays as it is") {
    Fixture f;
    f.ok("create_entity", {{"shape", "cube"}, {"position", {0, -1, 0}}, {"scale", {60, 1, 60}}});
    const world::EntityId a = f.ok("create_entity", {{"shape", "cube"}, {"position", {9, 1, 0}}, {"surface", "brick"}})["id"].get<world::EntityId>();
    const world::EntityId b = f.ok("create_entity", {{"shape", "cube"}, {"position", {-9, 1, 0}}, {"surface", "brick"}})["id"].get<world::EntityId>();
    f.ok("make_breakable", {{"ids", {a}}});
    f.ok("play", {{"on", true}});
    GIANT_CHECK(f.play.playing());
    const usize before = f.steps();
    (void)f.click("Make breakable", [&f, b] { f.card(b); });
    (void)f.click("Breaks", [&f, a] { f.card(a); });
    (void)f.click("Make everything breakable", [&f] { f.panel.draw(); });
    GIANT_CHECK(f.steps() == before && f.state.scene.find(b)->shape == world::Shape::cube && f.state.scene.find_kit(f.state.scene.find(a)->kit)->breakable);
}
