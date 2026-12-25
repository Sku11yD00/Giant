// "Find a setting" over the Details panel's cards (redesign piece 3): which cards the words typed find.
#include "../src/ui/setting_filter.h"

#include "giant_test.h"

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
