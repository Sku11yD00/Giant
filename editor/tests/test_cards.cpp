// "Find a setting" over the Details panel's cards (redesign piece 3): which cards the words typed find.
#include "../src/details_cards.h"
#include "../src/ui/cards.h"
#include "../src/ui/setting_filter.h"

#include "giant_test.h"

#include <imgui.h>

#include <array>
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
    ImVec2 dot{};
    std::optional<float> chosen;
    const std::array<const char*, 3> names = {"Standard", "High", "Ultra"};
    const auto draw = [&] {
        cards.find_box();
        if (cards.begin("Breaking", "", {"Strength", "Quality", "Breaks"})) {
            dot = ImVec2(ImGui::GetCursorScreenPos().x - ImGui::GetFontSize() * 0.6f, ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() * 0.5f);
            f = Cards::auto_float("Strength", 0.5f, chosen, 0.0f, 1.0f, "%.2f", "How much it takes to break.");
            c = Cards::auto_choice("Quality", 1, std::nullopt, names, "How finely it breaks.");
            b = Cards::auto_check("Breaks", true, std::optional<bool>(false), "Whether it can break.");
            cards.end();
        }
        cards.finish();
    };
    // Automatic: nothing changes by itself.
    for (int i = 0; i < 3; ++i) imgui_frame(ImVec2(-100, -100), false, draw);
    GIANT_CHECK(!f.changed && !c.changed && !b.changed);
    // Chosen by hand: a click on its dot puts it back to automatic (changed, no value).
    chosen = 0.9f;
    imgui_frame(ImVec2(-100, -100), false, draw);
    imgui_frame(dot, false, draw);
    imgui_frame(dot, true, draw);
    imgui_frame(dot, false, draw);
    GIANT_CHECK(f.changed && !f.value.has_value());
    ImGui::DestroyContext(ctx);
}
