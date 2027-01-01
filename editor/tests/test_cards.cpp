// "Find a setting" over the Details panel's cards (redesign piece 3): which cards the words typed find.
#include "../src/details_cards.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/building_panel.h"
#include "../src/ui/cards.h"
#include "../src/ui/scatter_items.h"
#include "../src/ui/setting_filter.h"

#include "giant_test.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;

GIANT_TEST("editor cards: find a setting finds cards by their title or a setting's name, any case, every word") {
    GIANT_CHECK(setting_matches("", "Transform", {"Position"}));
    GIANT_CHECK(setting_matches("   ", "Transform", {"Position"}));
    GIANT_CHECK(setting_matches("trans", "Transform", {"Position"}));
    GIANT_CHECK(setting_matches("POS", "Transform", {"Position", "Scale"}));
    GIANT_CHECK(setting_matches("rough", "Look", {"Base colour", "Roughness", "Metallic"}));
    GIANT_CHECK(!setting_matches("rough", "Transform", {"Position", "Rotation", "Scale"}));
    // Every word found somewhere in the card (not all in one name).
    GIANT_CHECK(setting_matches("light range", "Light", {"Intensity", "Range"}));
    GIANT_CHECK(!setting_matches("light hair", "Light", {"Intensity", "Range"}));
    GIANT_CHECK(setting_matches("  shadow   start ", "Light", {"Casts shadows", "Shadow start"}));
    // Longer than anything: no match, no reading past the end.
    GIANT_CHECK(!setting_matches("positionpositionposition", "Transform", {"Position"}));
    GIANT_CHECK(!setting_matches("x", "", {}));
}

GIANT_TEST("editor cards: a card's settings kept as strings are found the same way") {
    const std::vector<std::string> settings = {"Wetness", "Puddles"};
    GIANT_CHECK(setting_matches("PUDD", "Road", std::span<const std::string>(settings)));
    GIANT_CHECK(setting_matches("road wet", "Road", std::span<const std::string>(settings)));
    GIANT_CHECK(!setting_matches("strength", "Road", std::span<const std::string>(settings)));
    GIANT_CHECK(setting_matches("", "Road", std::span<const std::string>()));
}

GIANT_TEST("editor cards: other parts add Details cards by title once, in order, for the things they show on") {
    DetailsCards cards;
    const auto draw = [](const world::Entity&, DetailsEdit&) {};
    DetailsCardSpec a;
    a.title = "Surface detail";
    a.settings = {"Brightness spread"};
    a.draw = draw;
    a.shows = [](const world::Entity& e) { return e.name == "wall"; };
    GIANT_CHECK(cards.add(a));
    GIANT_CHECK(!cards.add(a)); // taken
    DetailsCardSpec b;
    b.title = "Breaking";
    b.order = 10; // before the first
    b.draw = draw;
    GIANT_CHECK(cards.add(b));
    DetailsCardSpec c = b;
    c.title = "Road";
    c.icon = nullptr; // (none: kept as "")
    GIANT_CHECK(cards.add(c)); // equal order: after the one added before it
    DetailsCardSpec bad = b;
    bad.title = "Look"; // a built-in card's
    GIANT_CHECK(!cards.add(bad));
    bad.title = "";
    GIANT_CHECK(!cards.add(bad));
    bad.title = "No draw";
    bad.draw = nullptr;
    GIANT_CHECK(!cards.add(bad));
    GIANT_CHECK(cards.cards().size() == 3);
    GIANT_CHECK(cards.cards()[0].title == "Breaking" && cards.cards()[1].title == "Road" && cards.cards()[2].title == "Surface detail");
    GIANT_CHECK(cards.find("Road") != nullptr && std::string(cards.find("Road")->icon).empty());
    GIANT_CHECK(cards.find("Nope") == nullptr);
    // One of a low order says what the thing is and comes right under Transform; the rest follow the built-in cards.
    GIANT_CHECK(cards.find("Breaking")->order < k_first_details_order && cards.find("Surface detail")->order >= k_first_details_order);

    // Listed: all, or only those a thing shows.
    world::Entity wall;
    wall.name = "wall";
    world::Entity rock;
    rock.name = "rock";
    GIANT_CHECK(cards.to_json()["cards"].size() == 3);
    GIANT_CHECK(cards.to_json(&wall)["cards"].size() == 3);
    GIANT_CHECK(cards.to_json(&rock)["cards"].size() == 2);
    GIANT_CHECK(cards.to_json()["built_in"].size() == DetailsCards::built_in_titles().size());
    GIANT_CHECK(cards.to_json()["cards"][2]["settings"][0] == "Brightness spread");
}

GIANT_TEST("editor cards: the Building piece card comes right under Transform, where it is seen without scrolling") {
    ai::CommandRegistry commands;
    EditorState state;
    const BuildingPanel panel(commands, state);
    const DetailsCardSpec* card = state.details_cards.find("Building piece");
    GIANT_CHECK(card != nullptr && card->order < k_first_details_order);
}

namespace {

// A headless ImGui frame around `draw` (no window, no GPU): enough to lay out and click controls.
template <typename Draw>
void imgui_frame(ImVec2 mouse, bool down, Draw&& draw, float tall = 400.0f) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800, tall + 200.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, tall));
    ImGui::Begin("cards test", nullptr, ImGuiWindowFlags_NoDecoration);
    draw();
    ImGui::End();
    ImGui::Render();
}

} // namespace

GIANT_TEST("editor cards: an automatic setting shows its own value until chosen; the dot puts it back to automatic") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Cards cards;
    AutoEdit<float> f;
    AutoEdit<int> c;
    AutoEdit<bool> b;
    // Where each control's dot and the switch are, taken from the layout itself.
    ImVec2 float_row{}, choice_row{}, check_row{}, check_box{};
    std::optional<float> f_chosen;
    std::optional<int> c_chosen;
    std::optional<bool> b_chosen;
    const std::array<const char*, 3> names = {"Standard", "High", "Ultra"};
    const auto draw = [&] {
        cards.find_box();
        if (cards.begin("Breaking", "", {"Strength", "Quality", "Breaks"})) {
            const auto row = [&] { return ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f); };
            float_row = row();
            f = Cards::auto_float("Strength", 0.5f, f_chosen, 0.0f, 1.0f, "%.2f", "How much it takes to break.");
            choice_row = row();
            c = Cards::auto_choice("Quality", 1, c_chosen, names, "How finely it breaks.");
            check_row = row();
            b = Cards::auto_check("Breaks", true, b_chosen, "Whether it can break.");
            check_box = ImVec2(ImGui::GetItemRectMin().x + ImGui::GetFrameHeight() * 0.5f, check_row.y);
            cards.end();
        }
        cards.finish();
    };
    const auto click = [&](const ImVec2& at) {
        imgui_frame(at, false, draw);
        imgui_frame(at, true, draw);
        imgui_frame(at, false, draw);
    };
    // The dot sits in the card's margin, left of the control.
    const auto dot = [](ImVec2 row) { return ImVec2(row.x - ImGui::GetFontSize() * 0.55f, row.y); };

    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    GIANT_CHECK(!f.changed && !c.changed && !b.changed);
    // Automatic: no dot to click (a click in the margin does nothing).
    click(dot(float_row));
    GIANT_CHECK(!f.changed);
    // The switch clicked while automatic (on): chosen, off.
    imgui_frame(check_box, false, draw);
    imgui_frame(check_box, true, draw);
    GIANT_CHECK(!b.changed); // (a checkbox acts on release)
    imgui_frame(check_box, false, draw);
    GIANT_CHECK(b.changed && b.value == std::optional<bool>(false));
    // Chosen by hand: each one's dot puts it back to automatic (changed, no value).
    f_chosen = 0.9f;
    c_chosen = 2;
    b_chosen = false;
    imgui_frame(ImVec2(-100, -100), false, draw);
    click(dot(float_row));
    GIANT_CHECK(f.changed && !f.value.has_value());
    imgui_frame(ImVec2(-100, -100), false, draw);
    click(dot(choice_row));
    GIANT_CHECK(c.changed && !c.value.has_value());
    imgui_frame(ImVec2(-100, -100), false, draw);
    click(dot(check_row));
    GIANT_CHECK(b.changed && !b.value.has_value());
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("editor cards: a drag that starts from automatic keeps one item id, so it is one undo step") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Cards cards;
    std::optional<float> chosen;
    ImVec2 at{};
    std::vector<ImGuiID> ids; // the last item's id after the control, each frame something changed
    const auto draw = [&] {
        if (cards.begin("Road", "", {"Wetness"})) {
            const AutoEdit<float> w = Cards::auto_float("Wetness", 0.3f, chosen, 0.0f, 1.0f, "%.2f", "");
            at = ImVec2(ImGui::GetItemRectMin().x + 20.0f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            if (w.changed) {
                ids.push_back(ImGui::GetItemID()); // what EditorPanels::edit_group keys the undo step on
                chosen = w.value;
            }
            cards.end();
        }
    };
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    imgui_frame(at, true, draw);
    for (int i = 1; i <= 6; ++i) imgui_frame(ImVec2(at.x + 15.0f * static_cast<float>(i), at.y), true, draw);
    imgui_frame(ImVec2(at.x + 90.0f, at.y), false, draw);
    GIANT_CHECK(chosen.has_value() && ids.size() >= 2);
    GIANT_CHECK(!ids.empty() && ids.front() != 0);
    GIANT_CHECK(std::all_of(ids.begin(), ids.end(), [&](ImGuiID id) { return id == ids.front(); }));
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("editor cards: the Grime card shows a surface's own values, a drag chooses one on the thing and leaves the rest automatic") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const DetailsCardSpec* card = state.details_cards.find("Grime");
    GIANT_CHECK(card != nullptr);
    if (card == nullptr) return;
    const ai::CommandResult wall = commands.execute("create_entity", {{"shape", "cube"}, {"surface", "brick"}}, {});
    GIANT_CHECK(wall.ok);
    if (!wall.ok) return;
    const world::EntityId id = wall.value["id"].get<world::EntityId>();
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Cards cards;
    int sets = 0;
    float top = 0.0f, left = 0.0f, next = 0.0f; // the card's first row, and how far down each next one is
    float drawn = 0.0f;                         // the card's height, all its rows
    DetailsEdit edit;
    edit.set = [&](std::string_view field, ai::Json value) {
        ++sets;
        GIANT_CHECK(commands.execute("set_entity", {{"id", id}, {std::string(field), std::move(value)}}, {}).ok);
    };
    const auto draw = [&] {
        if (cards.begin(card->title, "", std::span<const std::string>(card->settings))) {
            left = ImGui::GetCursorScreenPos().x;
            top = ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f;
            next = ImGui::GetFrameHeightWithSpacing();
            const float from = ImGui::GetCursorScreenPos().y;
            card->draw(*state.scene.find(id), edit);
            drawn = ImGui::GetCursorScreenPos().y - from;
            cards.end();
        }
    };
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    GIANT_CHECK(sets == 0 && state.scene.find(id)->material.grime == world::Grime{}); // (looked at only: all automatic)
    const auto rows = [&] { return static_cast<int>(std::lround(drawn / next)); };
    GIANT_CHECK(rows() == 9);
    // Each row dragged a little: it starts from brick's own value and is the only one chosen; its dot
    // puts it back to automatic.
    const world::GrimeValues own = world::grime_of(state.scene.find(id)->material);
    struct Row {
        std::optional<float> world::Grime::*field;
        float automatic, range;
    };
    const Row fields[] = {{&world::Grime::copy_tone, own.copy_tone, 1.0f},
                          {&world::Grime::noise, own.noise, 1.0f},
                          {&world::Grime::noise_size, own.noise_size, world::k_grime_noise_size_max - world::k_grime_noise_size_min},
                          {&world::Grime::ground, own.ground, 1.0f},
                          {&world::Grime::ground_height, own.ground_height,
                           world::k_grime_ground_height_max - world::k_grime_ground_height_min},
                          {&world::Grime::seam, own.seam, world::k_grime_seam_max},
                          {&world::Grime::streaks, own.streaks, 1.0f},
                          {&world::Grime::algae, own.algae, 1.0f},
                          {&world::Grime::abandoned, own.abandoned, 1.0f}};
    for (int k = 0; k < 9; ++k) {
        const Row& row = fields[k];
        const ImVec2 at(left + 20.0f, top + next * static_cast<float>(k));
        imgui_frame(at, false, draw);
        imgui_frame(at, true, draw);
        for (int i = 1; i <= 6; ++i) imgui_frame(ImVec2(at.x + 5.0f * static_cast<float>(i), at.y), true, draw);
        imgui_frame(ImVec2(at.x + 30.0f, at.y), false, draw);
        world::Grime given = state.scene.find(id)->material.grime;
        const std::optional<float> chosen = given.*row.field;
        GIANT_CHECK(chosen.has_value());
        if (chosen) GIANT_CHECK(*chosen > row.automatic && *chosen < row.automatic + row.range * 0.12f);
        given.*row.field = std::nullopt;
        GIANT_CHECK(given == world::Grime{});
        const ImVec2 dot(left - ImGui::GetFontSize() * 0.55f, at.y);
        imgui_frame(dot, false, draw);
        imgui_frame(dot, true, draw);
        imgui_frame(dot, false, draw);
        GIANT_CHECK(state.scene.find(id)->material.grime == world::Grime{});
        imgui_frame(ImVec2(-100, -100), false, draw);
    }
    GIANT_CHECK(sets >= 12);
    // Only what it takes: what can move, nothing from the ground; cloth, its brightness alone; glass, its own wear alone.
    const auto set = [&](ai::Json given) {
        given["id"] = id;
        GIANT_CHECK(commands.execute("set_entity", given, {}).ok);
        for (int i = 0; i < 2; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    };
    set({{"body", "dynamic"}});
    GIANT_CHECK(rows() == 3);
    set({{"body", "fixed"}});
    GIANT_CHECK(rows() == 9);
    world::Entity cloth = *state.scene.find(id);
    cloth.shape = world::Shape::cloth;
    const auto draw_cloth = [&] {
        if (cards.begin(card->title, "", std::span<const std::string>(card->settings))) {
            const float from = ImGui::GetCursorScreenPos().y;
            card->draw(cloth, edit);
            drawn = ImGui::GetCursorScreenPos().y - from;
            cards.end();
        }
    };
    imgui_frame(ImVec2(-100, -100), false, draw_cloth);
    GIANT_CHECK(card->shows(cloth) && rows() == 1);
    // Glass: its own wear at glass's automatic values, each chosen by a drag, and how abandoned it is.
    set({{"glass", true}});
    GIANT_CHECK(card->shows(*state.scene.find(id)) && rows() == 5);
    const Row glass_rows[] = {{&world::Grime::smudges, world::k_glass_smudges, 1.0f},
                              {&world::Grime::prints, world::k_glass_prints, 1.0f},
                              {&world::Grime::dust, world::k_glass_dust, 1.0f},
                              {&world::Grime::spots, world::k_glass_spots, 1.0f}};
    for (int k = 0; k < 4; ++k) {
        const Row& row = glass_rows[k];
        const ImVec2 at(left + 20.0f, top + next * static_cast<float>(k));
        imgui_frame(at, false, draw);
        imgui_frame(at, true, draw);
        for (int i = 1; i <= 6; ++i) imgui_frame(ImVec2(at.x + 5.0f * static_cast<float>(i), at.y), true, draw);
        imgui_frame(ImVec2(at.x + 30.0f, at.y), false, draw);
        const std::optional<float> chosen = state.scene.find(id)->material.grime.*row.field;
        GIANT_CHECK(chosen.has_value());
        if (chosen) GIANT_CHECK(*chosen > row.automatic && *chosen < row.automatic + row.range * 0.12f);
        imgui_frame(ImVec2(-100, -100), false, draw);
    }
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("editor cards: a kit's Grime card changes how abandoned it is alone, and says where the rest of its pieces' grime is") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const DetailsCardSpec* card = state.details_cards.find("Grime");
    GIANT_CHECK(card != nullptr && card->order == 300);
    if (card == nullptr) return;
    world::Entity kit;
    kit.shape = world::Shape::kit;
    kit.kit = "house";
    GIANT_CHECK(card->shows(kit));
    world::Entity decal;
    decal.shape = world::Shape::decal;
    GIANT_CHECK(!card->shows(decal));
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    Cards cards;
    int sets = 0, others = 0, whole = 0;
    float top = 0.0f, bottom = 0.0f, left = 0.0f;
    DetailsEdit edit;
    edit.set = [&](std::string_view field, ai::Json given) {
        ++sets;
        others += field != "grime" || given.size() != 1 || !given.contains("abandoned") ? 1 : 0;
    };
    edit.run = [&](std::string_view command, ai::Json) { whole += command == "set_building_abandoned" ? 1 : 1000; };
    const auto draw = [&] {
        if (cards.begin(card->title, "", std::span<const std::string>(card->settings))) {
            left = ImGui::GetCursorScreenPos().x;
            top = ImGui::GetCursorScreenPos().y;
            card->draw(kit, edit);
            bottom = ImGui::GetCursorScreenPos().y;
            cards.end();
        }
    };
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    GIANT_CHECK(bottom > top);
    for (float y = top; y < bottom; y += 6.0f) { // (dragged over everywhere)
        imgui_frame(ImVec2(left + 20.0f, y), false, draw);
        imgui_frame(ImVec2(left + 20.0f, y), true, draw);
        imgui_frame(ImVec2(left + 60.0f, y), true, draw);
        imgui_frame(ImVec2(left + 60.0f, y), false, draw);
    }
    GIANT_CHECK(sets > 0 && others == 0);
    for (float y = top; y < bottom; y += 6.0f) { // (clicked: its one button)
        imgui_frame(ImVec2(left + 30.0f, y), false, draw);
        imgui_frame(ImVec2(left + 30.0f, y), true, draw);
        imgui_frame(ImVec2(left + 30.0f, y), false, draw);
    }
    GIANT_CHECK(whole > 0 && whole < 1000);
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("editor cards: each thing a scatter layer spreads has the grime rows it takes, changing that thing alone") {
    GIANT_CHECK([] {
        world::ScatterItem i;
        i.shape = world::Shape::mesh;
        i.mesh = "assets/big rocks/rock.a.glb";
        return scatter_item_name(i);
    }() == "rock.a");
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_scatter_commands(commands, state);
    const ai::CommandResult made = commands.execute(
        "add_scatter_layer",
        {{"name", "rocks"},
         {"items", {{{"shape", "cube"}, {"surface", "stone"}}, {{"shape", "cube"}, {"surface", "stone"}}, {{"shape", "sphere"}, {"glass", true}}}}},
        {});
    GIANT_CHECK(made.ok);
    if (!made.ok) return;
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    std::set<usize> touched;
    float height = 0.0f, left = 0.0f, row = 0.0f;
    ImVec2 list{};
    const auto draw = [&] {
        list = ImGui::GetCursorScreenPos();
        left = list.x;
        row = ImGui::GetFrameHeight();
        draw_scatter_items(state.scene.scatter.front(), [&](usize item, ai::Json grime) {
            touched.insert(item);
            GIANT_CHECK(commands.execute("set_scatter_item_grime", {{"layer", "rocks"}, {"item", item}, {"grime", std::move(grime)}},
                                         {}).ok);
        });
        height = ImGui::GetCursorScreenPos().y - list.y;
    };
    // Folded until it is clicked: a long layer takes one line.
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    GIANT_CHECK(height < row * 2.0f);
    const ImVec2 fold(left + ImGui::GetFontSize() * 0.5f, list.y + ImGui::GetTextLineHeight() * 0.5f);
    imgui_frame(fold, false, draw, 1200.0f);
    imgui_frame(fold, true, draw, 1200.0f);
    imgui_frame(fold, false, draw, 1200.0f);
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    GIANT_CHECK(height > row * 18.0f); // (two of six rows, the glass one's four of its own wear, three headers)
    const float open_height = height;
    GIANT_CHECK(touched.empty() && state.scene.scatter[0].items[0].material.grime == world::Grime{}); // (looked at only)
    // Dragged a little all the way down: every row of the two stones chosen, each its own, and the glass
    // one's own wear, nothing else on it.
    for (float y = list.y + row * 1.2f; y < list.y + open_height; y += 5.0f) {
        const ImVec2 at(left + 60.0f, y);
        imgui_frame(at, false, draw, 1200.0f);
        imgui_frame(at, true, draw, 1200.0f);
        for (int i = 1; i <= 4; ++i) imgui_frame(ImVec2(at.x + 5.0f * static_cast<float>(i), at.y), true, draw, 1200.0f);
        imgui_frame(ImVec2(at.x + 20.0f, at.y), false, draw, 1200.0f);
        imgui_frame(ImVec2(at.x + 20.0f, at.y), false, draw, 1200.0f);
        if (height < open_height - row) { // (a header, folded by it: open again)
            imgui_frame(at, true, draw, 1200.0f);
            imgui_frame(at, false, draw, 1200.0f);
            imgui_frame(at, false, draw, 1200.0f);
        }
    }
    GIANT_CHECK(touched == (std::set<usize>{0, 1, 2}));
    for (usize k = 0; k < 2; ++k) {
        const world::Grime& g = state.scene.scatter[0].items[k].material.grime;
        GIANT_CHECK(g.copy_tone && g.noise && g.noise_size && g.ground && g.ground_height && g.seam && g.streaks && g.algae && g.abandoned);
    }
    {
        const world::Grime& g = state.scene.scatter[0].items[2].material.grime;
        GIANT_CHECK(g.smudges && g.prints && g.dust && g.spots && g.abandoned);
        GIANT_CHECK(!g.copy_tone && !g.noise && !g.noise_size && !g.ground && !g.ground_height && !g.seam && !g.streaks && !g.algae);
    }
    // Grown by the GPU: its brightness alone.
    state.scene.scatter[0].dense = true;
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    GIANT_CHECK(height < open_height - row * 9.0f);
    // A file with bones stands still when scattered: every row, as it is drawn.
    state.scene.scatter[0].dense = false;
    state.scene.scatter[0].items.resize(1);
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    const float one = height;
    state.scene.scatter[0].items[0].shape = world::Shape::mesh;
    state.scene.scatter[0].items[0].mesh = "assets/tree.glb";
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    GIANT_CHECK(std::abs(height - one) < 1.0f);
    // Many: folded, a line each.
    const auto first = state.scene.scatter[0].items[0]; // (a copy: a vector is not assigned from its own element)
    state.scene.scatter[0].items.assign(20, first);
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw, 1200.0f);
    GIANT_CHECK(height < row * 45.0f);
    ImGui::DestroyContext(ctx);
}

GIANT_TEST("editor cards: the Picture panel's Grime section turns the whole view's off and on") {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const std::vector<const PanelSection*> sections = state.sections.of("Picture");
    const auto found = std::find_if(sections.begin(), sections.end(), [](const PanelSection* s) { return s->title == "Grime"; });
    GIANT_CHECK(found != sections.end() && state.render_settings.grime);
    if (found == sections.end()) return;
    GIANT_CHECK((*found)->settings.size() == 1 && (*found)->settings[0] == "Show grime"); // (what Find a setting goes by)
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().IniFilename = nullptr;
    DetailsEdit edit;
    int runs = 0;
    edit.run = [&](std::string_view command, ai::Json args) {
        ++runs;
        GIANT_CHECK(commands.execute(std::string(command), args, {}).ok);
    };
    ImVec2 box{};
    const auto draw = [&] {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        box = ImVec2(at.x + 6.0f, at.y + ImGui::GetFrameHeight() * 0.5f);
        (*found)->draw(edit);
    };
    const auto click = [&] {
        imgui_frame(box, false, draw);
        imgui_frame(box, true, draw);
        imgui_frame(box, false, draw);
    };
    for (int i = 0; i < 2; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    GIANT_CHECK(runs == 0);
    click();
    GIANT_CHECK(runs == 1 && !state.render_settings.grime);
    click();
    GIANT_CHECK(runs == 2 && state.render_settings.grime);
    ImGui::DestroyContext(ctx);
}
