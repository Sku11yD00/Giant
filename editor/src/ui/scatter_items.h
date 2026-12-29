// A scatter layer's things on the Scatter panel: a folded list, a card each, with the grime its surface
// gives it (grime_card.h's rows) changeable on that one thing. Every change is set_scatter_item_grime.
#pragma once

#include "giant/ai/json.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <functional>
#include <string>

namespace giant::editor {

// What a list calls it: its file's name, its kit's, or its shape.
std::string scatter_item_name(const world::ScatterItem& item);

// `set` runs the command for the item at that index.
void draw_scatter_items(const world::ScatterLayer& layer, const std::function<void(usize item, ai::Json grime)>& set);

} // namespace giant::editor
