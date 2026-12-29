// Weather zones as things in the scene (placed_things.h): a row in the Outliner,
// a ring on the ground with handles to move and size it, an entry in + Add, and
// two cards in Details (the place, its weather). Every change is set_weather_zone.
#pragma once

#include "../placed_things.h"

#include <vector>

namespace giant::editor {

PlacedKind weather_zone_kind(EditorState& state);
std::vector<PlacedCard> weather_zone_cards(EditorState& state);

} // namespace giant::editor
