// "Find a setting" over the Details panel's cards (redesign piece 3): which cards the words typed find.
#include "../src/details_cards.h"
#include "../src/ui/setting_filter.h"

#include "giant_test.h"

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
