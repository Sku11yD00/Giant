// "Find a setting" over the Details panel's cards (redesign piece 3): which cards the words typed find.
#include "../src/details_cards.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/cards.h"
#include "../src/ui/setting_filter.h"

#include "giant_test.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string>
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

namespace {

// A headless ImGui frame around `draw` (no window, no GPU): enough to lay out and click controls.
template <typename Draw>
void imgui_frame(ImVec2 mouse, bool down, Draw&& draw) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.0f / 60.0f;
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(0, down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, 400));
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
    GIANT_CHECK(rows() == 6);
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
                          {&world::Grime::seam, own.seam, world::k_grime_seam_max}};
    for (int k = 0; k < 6; ++k) {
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
    // Only what it takes: what can move, nothing from the ground; cloth, its brightness alone; glass, no card.
    const auto set = [&](ai::Json given) {
        given["id"] = id;
        GIANT_CHECK(commands.execute("set_entity", given, {}).ok);
        for (int i = 0; i < 2; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    };
    set({{"body", "dynamic"}});
    GIANT_CHECK(rows() == 3);
    set({{"body", "fixed"}});
    GIANT_CHECK(rows() == 6);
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
    // Glass: its own wear alone, four rows at glass's automatic values, each chosen by a drag.
    set({{"glass", true}});
    GIANT_CHECK(card->shows(*state.scene.find(id)) && rows() == 4);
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
