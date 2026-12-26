#include "scatter_items.h"

#include "../grime_card.h"
#include "cards.h"
#include "icons.h"
#include "look.h"

#include <imgui.h>

#include <algorithm>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {
constexpr usize k_open_items = 3; // a layer of no more has its things' cards open
}

std::string scatter_item_name(const world::ScatterItem& item) {
    if (item.shape == world::Shape::kit) return item.kit;
    if (item.shape != world::Shape::mesh) return std::string(world::to_string(item.shape));
    const usize slash = item.mesh.find_last_of('/');
    const std::string file = slash == std::string::npos ? item.mesh : item.mesh.substr(slash + 1);
    const usize dot = file.find_last_of('.');
    return dot == std::string::npos || dot == 0 ? file : file.substr(0, dot);
}

void draw_scatter_items(const world::ScatterLayer& layer, const std::function<void(usize item, ai::Json grime)>& set) {
    if (layer.items.empty()) return;
    const bool open = ImGui::TreeNodeEx("##things", ImGuiTreeNodeFlags_NoTreePushOnOpen, "Its things (%zu)", layer.items.size());
    item_help("Its things", "Each thing this layer spreads, and the dirt and wear laid over its look.");
    if (!open) return;
    std::vector<std::string> names; // (two alike are told apart by their place in the list)
    names.reserve(layer.items.size());
    for (const world::ScatterItem& item : layer.items) names.push_back(scatter_item_name(item));
    Cards cards;
    for (usize k = 0; k < layer.items.size(); ++k) {
        const world::ScatterItem& item = layer.items[k];
        ImGui::PushID(static_cast<int>(k));
        // Many: folded until wanted.
        if (layer.items.size() > k_open_items) ImGui::SetNextItemOpen(false, ImGuiCond_FirstUseEver);
        const std::string title = names[k] + (std::count(names.begin(), names.end(), names[k]) > 1 ? " (" + std::to_string(k + 1) + ")" : "");
        if (cards.begin(title, icons::layers, std::initializer_list<std::string_view>{})) {
            if (item.shape == world::Shape::kit) {
                kit_grime_line();
            } else if (!takes_grime(item.shape, item.material)) {
                ImGui::TextDisabled("Glass, skin and hair take no grime.");
            } else {
                // (Grass grown by the GPU: its blades differ in brightness, nothing else is laid on them.)
                // (A file with bones stands in its rest pose here: it takes all of it.)
                grime_rows(item.material, layer.dense ? GrimeRows::brightness : GrimeRows::all,
                           [&set, k](ai::Json values) { set(k, std::move(values)); });
            }
            cards.end();
        }
        ImGui::PopID();
    }
}

} // namespace giant::editor
