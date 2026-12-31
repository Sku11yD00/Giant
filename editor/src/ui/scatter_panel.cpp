#include "scatter_panel.h"

#include "asset_browser.h"
#include "icons.h"
#include "look.h"
#include "scatter_items.h"
#include "setting_tips.h"

#include "../physics_state.h"
#include "../scatter_brush_tool.h"

#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"

#include <imgui.h>
#include <imgui_internal.h> // BeginDragDropTargetCustom (the whole panel takes a drop)

#include <algorithm>
#include <cstring>

namespace giant::editor {

namespace {

using world::ScatterItem;
using world::ScatterLayer;

// "maple" of "trees/maple.glb": what an item is called.
std::string item_name(const ScatterItem& item) {
    if (item.shape == world::Shape::kit) return item.kit;
    if (item.shape != world::Shape::mesh) return world::to_string(item.shape);
    const std::string_view path = item.mesh;
    const std::string_view name = path.substr(path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1);
    const usize dot = name.rfind('.');
    return std::string(dot == std::string_view::npos || dot == 0 || name.find('|') != std::string_view::npos ? name : name.substr(0, dot));
}

// A slider's value for a command: its float's least may read a hair under the same number as the command takes it.
double at_least(float value, double least) { return std::max(static_cast<double>(value), least); }

// What scatter_asset takes: the kinds place_asset does.
bool scatters(std::string_view type) { return type == "model" || type == "assembly"; }

} // namespace

void ScatterPanel::run(const char* command, ai::Json args, u64 merge_group) {
    m_queued.push_back({command, std::move(args), merge_group});
}

u64 ScatterPanel::edit_group() const { return (static_cast<u64>(ImGui::GetItemID()) << 32) | m_epoch; }

void ScatterPanel::draw() {
    if (!ImGui::IsAnyItemActive()) ++m_epoch; // the next edit starts a new undo step
    for (const std::string* why : {&m_error, &m_state.strew_failed}) {
        if (why->empty()) continue;
        ImGui::PushStyleColor(ImGuiCol_Text, to_imvec(k_warn));
        ImGui::TextWrapped("%s", why->c_str());
        ImGui::PopStyleColor();
    }
    for (const std::shared_ptr<Placing>& p : m_state.placing) {
        if (p->scatter) hint("Reading %s...", p->file.substr(p->file.rfind('/') + 1).c_str());
    }
    const std::vector<ScatterLayer>& layers = m_state.scene.scatter;
    if (layers.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
        ImGui::TextWrapped("Nothing is spread over the ground yet. Drag a tree, a plant or a rock here from the Assets panel.");
        ImGui::PopStyleColor();
    }
    for (const ScatterLayer& l : layers) {
        ImGui::PushID(l.name.c_str());
        draw_layer(l);
        ImGui::PopID();
    }
    if (ImGui::Button("+ Layer")) ImGui::OpenPopup("add_layer");
    item_help("New layer", "Spread something over the ground. Its spacing, wind and how far it is drawn are worked out from the file; "
                           "change any of them after.");
    if (ImGui::BeginPopup("add_layer")) {
        draw_add_popup("");
        ImGui::EndPopup();
    }
    beside(button_width("+ Biome"));
    if (ImGui::Button("+ Biome")) run("show_command", {{"name", "add_scatter_biome"}});
    item_help("Biome", "Ready-made layers for a forest, meadow, riverbank or rocky slope.");
    drop_target("", true);

    std::vector<Queued> queued = std::move(m_queued);
    m_queued.clear();
    for (const Queued& q : queued) {
        const ai::CommandResult r = m_commands.execute(q.command, q.args, {q.merge_group, true});
        m_error = r.ok ? std::string{} : r.error;
    }
}

void ScatterPanel::draw_layer(const ScatterLayer& l) {
    const std::string& name = l.name;
    bool visible = l.visible;
    if (ImGui::Checkbox(name.c_str(), &visible)) run("set_scatter_layer", {{"name", name}, {"visible", visible}}, edit_group());
    item_help("Draws this layer. Off: kept, but nothing of it is seen or planted.");
    drop_target(name, false);
    if (ImGui::BeginPopupContextItem("layer_menu")) {
        if (ImGui::MenuItem("Remove layer")) run("remove_scatter_layer", {{"name", name}});
        ImGui::EndPopup();
    }
    if (!l.dense) {
        ImGui::SameLine();
        if (ImGui::SmallButton(l.graph ? "Edit graph" : "Graph...")) {
            m_graph.show_layer(name);
            m_state.layout.set_open(ScatterGraphPanel::k_name, true);
            ImGui::SetWindowFocus(ScatterGraphPanel::k_name);
        }
    }
    ImGui::SameLine();
    // On and off; on brings up the Scatter graph panel (its settings), and closing it turns it off.
    const bool brushing = m_state.scatter_brush.enabled && m_state.scatter_brush.layer == name;
    if (brushing) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::SmallButton(brushing ? "Brush: on###brush" : "Brush: off###brush")) {
        if (brushing) {
            m_state.scatter_brush.enabled = false;
            m_state.scatter_brush.ring_at.reset();
        } else {
            m_graph.brush_layer(name);
            m_state.layout.set_open(ScatterGraphPanel::k_name, true);
            ImGui::SetWindowFocus(ScatterGraphPanel::k_name);
        }
    }
    if (brushing) ImGui::PopStyleColor();
    item_help(l.dense ? "Erase or restore it by dragging over the ground (Scatter graph panel: its "
                        "settings; closing that panel turns the brush off)"
                      : "Erase, paint or restore it by dragging over the ground (Scatter graph panel: its "
                                    "settings; closing that panel turns the brush off)");
    draw_items(l);
    // The dirt and wear on each thing (scatter_items.h: set_scatter_item_grime).
    draw_scatter_items(l, [&](usize item, ai::Json grime) {
        run("set_scatter_item_grime", {{"layer", l.name}, {"item", item}, {"grime", std::move(grime)}}, edit_group());
    });
    draw_rules(l);
}

void ScatterPanel::draw_items(const ScatterLayer& l) {
    const std::string title = "Items (" + std::to_string(l.items.size()) + ")###items";
    const bool open = ImGui::TreeNodeEx(title.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
    item_help("Items", "What this layer places, each picked as often as its share says. Drag a file here from the Assets panel to add it.");
    drop_target(l.name, false);
    if (!open) return;
    for (usize i = 0; i < l.items.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        draw_item(l, i);
        ImGui::PopID();
    }
    if (ImGui::SmallButton("Add item")) ImGui::OpenPopup("add_item");
    item_help("Add item", "Something else this layer places among the rest.");
    if (ImGui::BeginPopup("add_item")) {
        draw_add_popup(l.name);
        ImGui::EndPopup();
    }
    ImGui::TreePop();
}

void ScatterPanel::draw_item(const ScatterLayer& l, usize index) {
    const ScatterItem& item = l.items[index];
    const std::string label = item_name(item) + "###item";
    const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
    if (item.shape == world::Shape::mesh) item_note(item.mesh);
    if (ImGui::BeginPopupContextItem("item_menu")) {
        if (ImGui::MenuItem("Remove item", nullptr, false, l.items.size() > 1)) {
            run("set_scatter_item", {{"layer", l.name}, {"index", index}, {"remove", true}});
        }
        ImGui::EndPopup();
    }
    if (!open) return;
    const auto set = [&](const char* field, ai::Json value) {
        run("set_scatter_item", {{"layer", l.name}, {"index", index}, {field, std::move(value)}}, edit_group());
    };
    const auto slider = [&](const char* text, const char* field, float value, float lo, float hi, const char* format, const char* about,
                            ImGuiSliderFlags flags = 0) {
        if (ImGui::SliderFloat(text, &value, lo, hi, format, flags | ImGuiSliderFlags_AlwaysClamp)) set(field, value);
        item_help(text, about);
    };
    if (l.items.size() > 1) {
        slider("Share", "weight", item.weight, 0.01f, 100.0f, "%.2f", "How often it is picked against the layer's other items: 2 is twice as often as 1.",
               ImGuiSliderFlags_Logarithmic);
    }
    float scale[2] = {item.scale_min, item.scale_max};
    if (ImGui::DragFloatRange2("Size", &scale[0], &scale[1], 0.01f, 0.0001f, 10000.0f, "%.2f", "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
        set("scale", ai::Json::array({at_least(scale[0], 0.0001), at_least(std::max(scale[0], scale[1]), 0.0001)}));
    }
    item_help("Size", "The smallest and largest it is placed: 1 is as in its file.");
    slider("Lean with slope", "align", item.align, 0.0f, 1.0f, "%.2f", "0 stands upright (trees), 1 lies along the ground (rocks).");
    float sink = item.sink;
    if (ImGui::DragFloat("Sink (m)", &sink, 0.01f, -1000.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) set("sink", sink);
    item_help("Sink", "Metres into the ground, so roots and stones do not float on a slope.");
    if (item.shape != world::Shape::kit) { // (a kit's pieces carry their own)
        slider("Bends in wind", "sway", item.material.sway, 0.0f, 4.0f, "%.2f", "How far the wind bends it from its foot: 1 a tree, 2 to 3 bushes and grass, 0 still.");
        slider("Leaves shake", "flutter", item.material.flutter, 0.0f, 4.0f, "%.2f", "How much its tips shake in the wind.");
        slider("Soft crown", "canopy", item.material.canopy, 0.0f, 1.0f, "%.2f", "Lights a leafy crown as one rounded mass instead of many flat leaves.");
        int season = static_cast<int>(item.material.season);
        if (ImGui::Combo("In autumn", &season, k_season_names, IM_ARRAYSIZE(k_season_names))) {
            set("season", world::to_string(static_cast<world::SeasonTurn>(season)));
        }
        item_help("In autumn", k_season_help);
        float color[3] = {item.material.base_color.x, item.material.base_color.y, item.material.base_color.z};
        room_for_numbers("Colour");
        if (ImGui::ColorEdit3("Colour", color, ImGuiColorEditFlags_Float)) {
            set("base_color", ai::Json::array({std::clamp(color[0], 0.0f, 1.0f), std::clamp(color[1], 0.0f, 1.0f), std::clamp(color[2], 0.0f, 1.0f)}));
        }
        item_help("Colour", "Tints it: white leaves its textures as they are.");
    }
    if (!l.dense) {
        bool falls = item.tree.has_value();
        if (ImGui::Checkbox("Can fall (a tree)", &falls)) set("tree", falls ? ai::Json::object() : ai::Json(nullptr));
        item_help("Can fall", "Its trunk stands as a solid thing while playing, and struck hard enough it falls.");
        if (item.tree) {
            const world::ScatterTree& tree = *item.tree;
            const float thickest = std::min(100.0f, 0.5f * tree.height);
            float radius = tree.trunk_radius;
            if (ImGui::SliderFloat("Trunk radius (m)", &radius, 0.01f, std::max(thickest, 0.011f), "%.2f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
                set("tree", {{"trunk_radius", at_least(radius, 0.01)}});
            }
            item_help("Trunk radius", "The trunk's, at size 1. Taken from the file when it can tell.");
            float height = tree.height;
            if (ImGui::SliderFloat("Height (m)", &height, std::max(0.1f, 2.0f * tree.trunk_radius), 100.0f, "%.1f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
                set("tree", {{"height", at_least(height, 0.1)}});
            }
            item_help("Height", "From its foot to its top, at size 1: what falls.");
            float strength = tree.strength;
            if (ImGui::DragFloat("Strength", &strength, 50.0f, 0.0f, 1e9f, strength > 0.0f ? "%.0f" : "Auto", ImGuiSliderFlags_AlwaysClamp)) {
                set("tree", {{"strength", strength}});
            }
            item_help("Strength", "How hard a blow (newton seconds) fells it at size 1. 0 is automatic.");
            if (m_state.physics == nullptr || m_state.physics->can_be_drawn_cut(item, &m_state.scene)) { // (one with no trunk to cut never does)
                float snap = tree.snap;
                if (ImGui::SliderFloat("Snaps at", &snap, 0.0f, 10.0f, snap > 0.0f ? "%.1f x strength" : "Never", ImGuiSliderFlags_AlwaysClamp)) {
                    set("tree", {{"snap", snap}});
                }
                item_help("Snaps at", "A blow this many times its strength breaks the trunk in two and leaves a splintered stump. A lesser one tears it up whole.");
                float breaks = tree.breaks;
                if (ImGui::SliderFloat("Breaks when down", &breaks, 0.0f, 5.0f, breaks > 0.0f ? "%.1f x a landing" : "Never", ImGuiSliderFlags_AlwaysClamp)) {
                    set("tree", {{"breaks", breaks}});
                }
                item_help("Breaks when down", "Landing hard, or struck where it lies, its trunk breaks in two again. Lower breaks more of them: at 1 a third to a half do as they land.");
            }
        }
    }
    ImGui::TreePop();
}

void ScatterPanel::draw_add_popup(const std::string& layer) {
    const auto strew = [&](const std::string& path) {
        ai::Json args{{"path", path}};
        if (!layer.empty()) args["layer"] = layer;
        run("scatter_asset", std::move(args));
        ImGui::CloseCurrentPopup();
    };
    const std::string& picked = m_state.asset_view.selected;
    const std::string file = picked.substr(picked.rfind('/') + 1);
    const std::optional<u32> kind = m_state.assets != nullptr ? m_state.assets->types().for_file(file) : std::nullopt;
    const bool fits = kind && scatters(m_state.assets->types().all()[*kind].name);
    ImGui::BeginDisabled(!fits);
    const std::string use = !fits ? "Pick a model or a tree in the Assets panel first" : "Use " + file;
    if (ImGui::MenuItem((use + "###picked").c_str())) strew(picked);
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
    const bool entered = ImGui::InputTextWithHint("##path", "or its path: assets/pine.glb", m_path.data(), m_path.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(m_path[0] == '\0');
    if (ImGui::Button("Add") || (entered && m_path[0] != '\0')) strew(m_path.data());
    ImGui::EndDisabled();
    if (!m_state.scene.kits.empty() && ImGui::BeginMenu("A kit of the scene")) {
        for (const world::Kit& kit : m_state.scene.kits) {
            ImGui::PushID(kit.name.c_str());
            if (ImGui::MenuItem(kit.name.c_str())) {
                if (!layer.empty()) {
                    run("set_scatter_item", {{"layer", layer}, {"kit", kit.name}});
                } else {
                    std::string name = kit.name;
                    const auto taken = [&](const std::string& n) {
                        return std::any_of(m_state.scene.scatter.begin(), m_state.scene.scatter.end(), [&](const ScatterLayer& l) { return l.name == n; });
                    };
                    for (int n = 2; taken(name); ++n) name = kit.name + " " + std::to_string(n);
                    run("add_scatter_layer", {{"name", name}, {"items", ai::Json::array({{{"kit", kit.name}}})}});
                }
            }
            ImGui::PopID();
        }
        ImGui::EndMenu();
    }
}

void ScatterPanel::drop_target(const std::string& layer, bool whole) {
    if (whole) {
        const ImGuiWindow* const window = ImGui::GetCurrentWindow();
        if (!ImGui::BeginDragDropTargetCustom(window->InnerRect, window->ID)) return;
    } else if (!ImGui::BeginDragDropTarget()) {
        return;
    }
    const ImGuiPayload* const dragged = ImGui::GetDragDropPayload();
    if (dragged != nullptr && dragged->IsDataType(k_asset_payload) && dragged->DataSize == static_cast<int>(sizeof(AssetPayload))) {
        AssetPayload asset{};
        std::memcpy(&asset, dragged->Data, sizeof asset);
        asset.path[sizeof asset.path - 1] = '\0';
        asset.type[sizeof asset.type - 1] = '\0';
        if (scatters(asset.type) && ImGui::AcceptDragDropPayload(k_asset_payload) != nullptr) {
            ai::Json args{{"path", std::string(asset.path)}};
            if (!layer.empty()) args["layer"] = layer;
            run("scatter_asset", std::move(args));
        }
    }
    ImGui::EndDragDropTarget();
}

void ScatterPanel::draw_rules(const ScatterLayer& l) {
    const std::string& name = l.name;
    const auto set = [&](const char* field, ai::Json value) {
        run("set_scatter_layer", {{"name", name}, {field, std::move(value)}}, edit_group());
    };
    if (!l.dense) {
        bool limited = l.draw_distance > 0.0f;
        if (ImGui::Checkbox("Limit draw distance", &limited)) set("draw_distance", limited ? 300.0f : 0.0f);
        item_help("Cells farther away draw none of this layer: small things stop near");
        if (limited) {
            float far = l.draw_distance;
            if (ImGui::SliderFloat("Draw distance (m)", &far, world::k_min_scatter_draw_distance, world::k_max_scatter_draw_distance, "%.0f",
                                   ImGuiSliderFlags_Logarithmic)) {
                set("draw_distance", std::clamp(far, world::k_min_scatter_draw_distance, world::k_max_scatter_draw_distance));
            }
        }
    }
    if (l.graph) { // its nodes say where (set_scatter_layer graph; inspect_scatter_graph)
        hint("Placed by a graph of %zu nodes", l.graph->nodes.size());
        return;
    }
    // Layers that avoid this one keep it at least a quarter of their distance apart.
    float fewest = world::k_min_scatter_spacing;
    for (const world::ScatterLayer& other : m_state.scene.scatter) {
        for (const world::ScatterAvoid& a : other.avoid) {
            if (a.layer == name) fewest = std::max(fewest, a.distance / world::k_scatter_avoid_reach);
        }
    }
    float spacing = l.spacing;
    // (A dense layer, grass and pebbles grown by the GPU, stands far closer.)
    if (ImGui::SliderFloat("Spacing (m)", &spacing, l.dense ? fewest : std::max(1.0f, fewest), l.dense ? 8.0f : 64.0f,
                           "%.2f", ImGuiSliderFlags_Logarithmic)) {
        set("spacing", std::clamp(spacing, fewest, world::k_max_scatter_spacing));
    }
    bool bare = l.keep_off_paths;
    if (ImGui::Checkbox("Keep off trails and roads", &bare)) set("keep_off_paths", bare);
    item_help("Off the ground recipe's trails and roads, and off the poles and wires along them (a graph that looks at paths itself is left alone)");
    if (l.dense) {
        hint("Dense: grown by the GPU round the camera");
        bool dry = l.keep_out_of_water;
        if (ImGui::Checkbox("Keep out of water", &dry)) set("keep_out_of_water", dry);
        item_help("Off ground under lakes, rivers and the sea (no cost without water)");
        const bool outlined = l.outline.size() >= 3;
        if (l.area || outlined || !l.erase.empty()) {
            hint("%s%s%zu erased dabs", l.area ? "Inside an area; " : "", outlined ? "inside an outline; " : "",
                                l.erase.size());
        }
        float reach = l.reach;
        if (ImGui::SliderFloat("Reach (m)", &reach, world::k_min_dense_reach, world::k_max_dense_reach, "%.0f",
                               ImGuiSliderFlags_Logarithmic)) {
            set("reach", std::clamp(reach, world::k_min_dense_reach, world::k_max_dense_reach));
        }
    }
    float density = l.density;
    if (ImGui::SliderFloat("Density", &density, 0.0f, 1.0f, "%.2f")) set("density", std::clamp(density, 0.0f, 1.0f));
    float slope = l.slope_max;
    if (ImGui::SliderFloat("Steepest (deg)", &slope, l.slope_min, 90.0f, "%.0f")) {
        set("slope_max", std::clamp(slope, l.slope_min, 90.0f));
    }
    if (!l.outline.empty()) hint("Inside an outline of %zu points", l.outline.size());
    // Its avoid rules' distances (set_scatter_layer's avoid adds or takes them out).
    for (usize k = 0; k < l.avoid.size(); ++k) {
        const world::ScatterAvoid& a = l.avoid[k];
        float most = world::k_max_scatter_avoid_distance;
        for (const world::ScatterLayer& other : m_state.scene.scatter) {
            if (other.name == a.layer) {
                most = std::min(most, world::k_scatter_avoid_reach * world::scatter_layer_spacing(other));
            }
        }
        float distance = a.distance;
        ImGui::PushID(static_cast<int>(k));
        const std::string label = "Clear of " + a.layer + " (m)";
        if (ImGui::SliderFloat(label.c_str(), &distance, 0.01f, std::max(most, 0.01f), "%.2f")) {
            ai::Json rules = ai::Json::array();
            for (usize n = 0; n < l.avoid.size(); ++n) {
                rules.push_back({{"layer", l.avoid[n].layer},
                                 {"distance", n == k ? std::clamp(distance, 0.01f, std::max(most, 0.01f)) : l.avoid[n].distance}});
            }
            set("avoid", std::move(rules));
        }
        item_help("Metres this layer keeps away from the plants of that one.");
        ImGui::PopID();
    }
}

} // namespace giant::editor
