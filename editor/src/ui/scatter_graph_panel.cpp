#include "scatter_graph_panel.h"

#include "../mesh_library.h"
#include "../scatter_biomes.h"
#include "../scatter_brush_tool.h"
#include "../scatter_graph_edit.h"
#include "../terrain_brush_tool.h"

#include "giant/world/scatter_graph.h"
#include "giant/world/terrain.h"

#include "look.h"
#include "setting_tips.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace giant::editor {

namespace {

using world::ScatterGraph;
using world::ScatterNode;
using world::ScatterOp;

const ScatterNode* find_node(const ScatterGraph& g, const std::string& id) {
    for (const ScatterNode& n : g.nodes) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

std::string item_label(const world::ScatterItem& item) {
    if (item.shape == world::Shape::kit) return "kit " + item.kit;
    if (item.shape == world::Shape::mesh) return std::filesystem::path(item.mesh).filename().string();
    return world::to_string(item.shape);
}

void copy_text(std::array<char, 129>& to, const std::string& from) {
    const usize n = std::min(from.size(), to.size() - 1);
    std::memcpy(to.data(), from.data(), n);
    to[n] = '\0';
}

// A node's box on the canvas (screen points) and its pins.
struct Box {
    ImVec2 min, max, out;
    std::vector<ImVec2> ins; // its inputs' pins, and one more where it may take another
};

bool near(const ImVec2& a, const ImVec2& b, float r) {
    const float dx = a.x - b.x, dy = a.y - b.y;
    return dx * dx + dy * dy <= r * r;
}

const char* const k_features[] = {"water", "rivers", "paths", "places"};
const char* const k_sides[] = {"both", "left", "right", "middle", "steps"};
const char* const k_prune_by[] = {"random", "larger", "denser"};
const char* const k_modes[] = {"erase", "paint", "restore"};
const char* const k_mode_labels[] = {"Erase", "Paint", "Restore"};

} // namespace

const ScatterGraph* ScatterGraphPanel::graph() const {
    if (m_target.library) {
        for (const world::ScatterSubgraph& g : m_state.scene.scatter_graphs) {
            if (g.name == m_target.name) return &g.graph;
        }
        return nullptr;
    }
    for (const world::ScatterLayer& l : m_state.scene.scatter) {
        if (l.name == m_target.name) return l.graph ? &*l.graph : nullptr;
    }
    return nullptr;
}

void ScatterGraphPanel::run(const char* command, ai::Json args, u64 merge_group, std::function<void()> then) {
    m_queued.push_back({command, std::move(args), merge_group, std::move(then)});
}

void ScatterGraphPanel::send(const ScatterGraph& g, u64 merge_group, std::function<void()> then) {
    run(m_target.library ? "set_scatter_subgraph" : "set_scatter_layer", {{"name", m_target.name}, {"graph", scatter_graph_json(g)}},
        merge_group, std::move(then));
}

void ScatterGraphPanel::run_queued() {
    std::vector<Queued> queued = std::move(m_queued);
    m_queued.clear();
    for (Queued& q : queued) {
        if (q.command.empty()) {
            if (q.then) q.then();
            continue;
        }
        const ai::CommandResult r = m_commands.execute(q.command, q.args, {q.merge_group, true});
        m_error = r.ok ? std::string{} : q.command + ": " + r.error;
        if (r.ok && q.then) q.then();
    }
}

void ScatterGraphPanel::send_draft(const ScatterGraph& g) {
    if (!m_draft) return;
    if (!(m_draft_of == m_target)) { // (another graph shown since: its edit is dropped)
        m_draft.reset();
        m_draft_waiting = false;
        return;
    }
    const bool held = ImGui::IsAnyItemActive();
    const double now = ImGui::GetTime();
    if (m_draft_waiting && (!held || now - m_draft_sent_at >= k_send_seconds || now < m_draft_sent_at)) {
        ScatterGraph changed = g; // (copied only to send an edit)
        bool found = false;
        for (ScatterNode& n : changed.nodes) {
            if (n.id == m_draft->id) n = *m_draft, found = true;
        }
        if (found) send(changed, m_draft_group);
        m_draft_waiting = false;
        m_draft_sent_at = now;
    }
    if (!held && !m_draft_waiting) m_draft.reset(); // (shown from the scene again once in)
}

void ScatterGraphPanel::hidden() {
    // (Not while show_scatter_graph's request waits: the panel is being brought forward to take it,
    // for as long as the editor tries, panels.cpp's 30 frames, and a few more.)
    const ScatterGraphView& v = m_state.scatter_graph_view;
    if (v.taken != v.serial) {
        if (m_waited_for != v.serial) m_waited_for = v.serial, m_waited_frames = 0;
        if (++m_waited_frames <= k_request_wait_frames) return;
    }
    if (++m_hidden_frames >= 3) keep_scatter_brush_with_panel(m_state.scatter_brush, false);
}

void ScatterGraphPanel::brush_layer(const std::string& name) {
    ScatterBrushSettings& b = m_state.scatter_brush;
    if (b.layer != name) b.node.clear();
    b.layer = name;
    b.enabled = true;
    b.ring_at.reset(); // (show_scatter_graph's circle: the pointer shows it now)
    m_state.brush.enabled = false; // (one brush has the mouse)
    m_state.path_draw.enabled = false;
    m_hidden_frames = 0;           // (the panel is brought up: a few frames to show)
}

u64 ScatterGraphPanel::edit_group() const { return (static_cast<u64>(ImGui::GetItemID()) << 32) | m_epoch; }

void ScatterGraphPanel::show_layer(const std::string& name) {
    m_target = {false, name};
    m_selected.clear();
    m_show_tab = true;
}

std::optional<std::pair<std::string, std::string>> ScatterGraphPanel::preview_place() const {
    if (!m_target.library) return std::pair{m_target.name, std::string{}};
    for (const world::ScatterLayer& l : m_state.scene.scatter) {
        if (!l.graph || l.dense) continue;
        for (const ScatterNode& n : l.graph->nodes) {
            if (n.op == ScatterOp::subgraph && n.subgraph == m_target.name) return std::pair{l.name, n.id + "/"};
        }
    }
    return std::nullopt;
}

void ScatterGraphPanel::take_request() {
    ScatterGraphView& v = m_state.scatter_graph_view;
    if (v.taken == v.serial) return;
    v.taken = v.serial;
    if (!v.asked.name.empty() && !(m_target == Target{v.asked.library, v.asked.name})) {
        m_target = {v.asked.library, v.asked.name};
        m_show_tab = true;
    }
    m_selected = v.asked.node;
}

void ScatterGraphPanel::report() {
    ScatterGraphView& v = m_state.scatter_graph_view;
    v.shown.library = m_target.library;
    v.shown.name = m_target.name; // (no allocation once as long)
    v.shown.node = m_selected;
    // None while the preview's result is not of the place and node shown (picked since, or none).
    const auto place = preview_place();
    if (!place || m_selected.empty() || !m_preview.shows(place->first, place->second + m_selected)) {
        if (v.preview.serial != 0) v.preview = {};
        v.preview.building = m_preview.building();
        return;
    }
    v.preview.building = m_preview.building();
    if (v.preview.serial == m_preview.serial()) return; // (copied only when a new result is in)
    const ScatterPreviewResult& r = m_preview.result();
    v.preview.serial = m_preview.serial();
    v.preview.layer = m_preview.layer();
    v.preview.node = m_preview.node();
    v.preview.points = r.points.size();
    v.preview.cut = r.cut;
    v.preview.counts = r.counts;
}

void ScatterGraphPanel::draw() {
    m_hidden_frames = 0;
    take_request();
    draw_contents();
    run_queued(); // (after everything drawn from the scene's graph)
    report();
}

void ScatterGraphPanel::draw_contents() {
    if (!ImGui::IsAnyItemActive()) ++m_epoch;
    draw_target_picker();
    const ScatterGraph* g = graph();
    if (g == nullptr) {
        m_draft.reset();
        m_draft_waiting = false;
        if (!m_error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
        if (!m_target.name.empty()) {
            const bool there = m_target.library
                                   ? std::any_of(m_state.scene.scatter_graphs.begin(), m_state.scene.scatter_graphs.end(),
                                                 [&](const world::ScatterSubgraph& s) { return s.name == m_target.name; })
                                   : std::any_of(m_state.scene.scatter.begin(), m_state.scene.scatter.end(),
                                                 [&](const world::ScatterLayer& l) { return l.name == m_target.name; });
            if (!there) {
                ImGui::TextColored({1.0f, 0.8f, 0.4f, 1.0f}, "%s \"%s\" is gone (renamed or removed): pick another above.",
                                   m_target.library ? "Graph" : "Layer", m_target.name.c_str());
            }
        }
        draw_brush();
        return;
    }
    // Drawn from the scene's graph itself: every edit is queued and run after (run_queued).
    const ScatterGraph& shown = *g;
    if (!m_selected.empty() && find_node(shown, m_selected) == nullptr) m_selected.clear();
    // The picked node's points round the camera, worked out on a worker.
    const auto place = preview_place();
    if (place && !m_selected.empty()) {
        m_preview.update(m_state, place->first, place->second + m_selected, m_commands.changes(), ImGui::GetTime());
    }
    if (!m_error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_error.c_str());
    const float side = std::min(ImGui::GetFontSize() * 20.0f, ImGui::GetContentRegionAvail().x * 0.45f);
    draw_canvas(shown, ImGui::GetContentRegionAvail().x - side - ImGui::GetStyle().ItemSpacing.x);
    ImGui::SameLine();
    ImGui::BeginChild("inspector", ImVec2(side, 0.0f), ImGuiChildFlags_Borders);
    draw_inspector(shown);
    draw_brush();
    ImGui::EndChild();
    send_draft(shown);
}

void ScatterGraphPanel::draw_target_picker() {
    if (ImGui::Button("Add a biome...")) {
        m_biome_error.clear();
        ImGui::OpenPopup("biome");
    }
    item_help("Ready-made layers for a forest, meadow, riverbank or rocky slope");
    draw_biome_popup();
    if (!begin_inner_tabs("targets")) return;
    // (A tab asked for is selected from the next frame: till then the other may still show, and
    // must not take the target back.)
    const bool to_layers = m_show_tab && !m_target.library, to_library = m_show_tab && m_target.library;
    const ImGuiTabItemFlags layer_flag = to_layers ? ImGuiTabItemFlags_SetSelected : 0;
    const ImGuiTabItemFlags library_flag = to_library ? ImGuiTabItemFlags_SetSelected : 0;
    m_show_tab = false;
    if (ImGui::BeginTabItem("Layers", nullptr, layer_flag)) {
        if (m_target.library && !to_library) {
            m_target = {};
            m_selected.clear();
        }
        if (ImGui::BeginCombo("Layer", m_target.name.empty() ? "(pick one)" : m_target.name.c_str())) {
            for (const world::ScatterLayer& l : m_state.scene.scatter) {
                const std::string label = l.name + (l.dense ? "  (dense: erase only)" : l.graph ? "" : "  (its own rules)");
                if (ImGui::Selectable(label.c_str(), l.name == m_target.name)) {
                    m_target = {false, l.name};
                    m_selected.clear();
                }
            }
            ImGui::EndCombo();
        }
        const world::ScatterLayer* layer = nullptr;
        for (const world::ScatterLayer& l : m_state.scene.scatter) {
            if (l.name == m_target.name) layer = &l;
        }
        if (layer != nullptr && layer->dense) {
            ImGui::TextDisabled("Dense: grown on the GPU by its own rules (no graph); the brush erases it");
        } else if (layer != nullptr && !layer->graph) {
            if (ImGui::Button("Place it by a graph")) {
                ai::Json sample = {{"id", "sample"}, {"op", "sample"}, {"spacing", layer->spacing}, {"seed", layer->seed}};
                run("set_scatter_layer", {{"name", layer->name}, {"graph", {{"nodes", {sample}}}}});
            }
            item_help("A graph of one sample node at the layer's spacing (its own rules are then unused)");
        } else if (layer != nullptr) {
            ImGui::SameLine();
            if (ImGui::Button("Its own rules again")) run("set_scatter_layer", {{"name", layer->name}, {"graph", nullptr}});
            item_help("Takes the graph away: the layer's spacing, density and the rest place it (undoable)");
        }
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Library", nullptr, library_flag)) {
        if (!m_target.library && !to_layers) {
            m_target = {true, {}};
            m_selected.clear();
        }
        if (ImGui::BeginCombo("Graph", m_target.name.empty() ? "(pick one)" : m_target.name.c_str())) {
            for (const world::ScatterSubgraph& g : m_state.scene.scatter_graphs) {
                if (ImGui::Selectable(g.name.c_str(), g.name == m_target.name)) {
                    m_target = {true, g.name};
                    m_selected.clear();
                }
            }
            ImGui::EndCombo();
        }
        if (!m_target.name.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Remove")) {
                run("set_scatter_subgraph", {{"name", m_target.name}, {"graph", nullptr}}, 0, [this] { m_target.name.clear(); });
            }
            item_help("Refused while a layer or another graph runs it");
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
        ImGui::InputTextWithHint("##new", "new graph's name", m_new_graph.data(), m_new_graph.size());
        ImGui::SameLine();
        if (ImGui::Button("New graph") && m_new_graph[0] != '\0') {
            const std::string name = m_new_graph.data();
            const ai::Json input = {{"id", "in"}, {"op", "input"}, {"index", 0}};
            run("set_scatter_subgraph", {{"name", name}, {"graph", {{"nodes", {input}}}}}, 0, [this, name] {
                m_target = {true, name};
                m_selected.clear();
                m_new_graph[0] = '\0';
            });
        }
        item_help("A graph of the scene's library, run by layers' subgraph nodes (set_scatter_subgraph)");
        ImGui::EndTabItem();
    }
    end_inner_tabs();
}

void ScatterGraphPanel::draw_canvas(const ScatterGraph& g, float width) {
    ImGui::BeginChild("canvas", ImVec2(std::max(width, 80.0f), 0.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::max(ImGui::GetContentRegionAvail().x, 50.0f), std::max(ImGui::GetContentRegionAvail().y, 50.0f)};
    ImGui::InvisibleButton("##canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;
    // The wheel zooms about the pointer.
    if (hovered && io.MouseWheel != 0.0f) {
        const float was = m_zoom;
        m_zoom = std::clamp(m_zoom * std::pow(1.15f, io.MouseWheel), 0.3f, 2.0f);
        const float k = m_zoom / was;
        m_pan[0] = mouse.x - p0.x - (mouse.x - p0.x - m_pan[0]) * k;
        m_pan[1] = mouse.y - p0.y - (mouse.y - p0.y - m_pan[1]) * k;
    }
    const float z = m_zoom;
    const float font = ImGui::GetFontSize() * z;
    const float line = font * 1.35f;
    const float pin = std::max(4.0f, 5.0f * z);
    const auto to_screen = [&](float x, float y) { return ImVec2(p0.x + m_pan[0] + x * z, p0.y + m_pan[1] + y * z); };
    const auto to_canvas = [&](ImVec2 p) { return std::array<float, 2>{(p.x - p0.x - m_pan[0]) / z, (p.y - p0.y - m_pan[1]) / z}; };

    std::vector<std::array<float, 2>> places = scatter_node_places(g);
    std::vector<Box> boxes(g.nodes.size());
    for (usize k = 0; k < g.nodes.size(); ++k) {
        const ScatterNode& n = g.nodes[k];
        std::array<float, 2> at = places[k];
        if (n.id == m_dragging) at = {at[0] + m_drag[0], at[1] + m_drag[1]};
        const ScatterPins pins = scatter_pins(n.op);
        const usize slots = std::min(pins.most, std::max(n.inputs.size() + (n.inputs.size() < pins.most && pins.most > pins.least ? 1 : 0), pins.least));
        Box& b = boxes[k];
        b.min = to_screen(at[0], at[1]);
        b.max = ImVec2(b.min.x + 170.0f * z, b.min.y + line * static_cast<float>(2 + std::max<usize>(slots, 1)) + 4.0f * z);
        b.out = ImVec2(b.max.x, b.min.y + line * 2.5f);
        for (usize s = 0; s < slots; ++s) b.ins.push_back(ImVec2(b.min.x, b.min.y + line * (2.5f + static_cast<float>(s))));
    }
    const auto node_at = [&](ImVec2 p) -> std::optional<usize> {
        for (usize k = boxes.size(); k-- > 0;) {
            if (p.x >= boxes[k].min.x && p.x <= boxes[k].max.x && p.y >= boxes[k].min.y && p.y <= boxes[k].max.y) return k;
        }
        return std::nullopt;
    };
    const auto out_pin_at = [&](ImVec2 p) -> std::optional<usize> {
        for (usize k = 0; k < boxes.size(); ++k) {
            if (near(p, boxes[k].out, pin * 1.8f)) return k;
        }
        return std::nullopt;
    };
    const auto in_pin_at = [&](ImVec2 p) -> std::optional<std::pair<usize, usize>> {
        for (usize k = 0; k < boxes.size(); ++k) {
            for (usize s = 0; s < boxes[k].ins.size(); ++s) {
                if (near(p, boxes[k].ins[s], pin * 1.8f)) return std::pair{k, s};
            }
        }
        return std::nullopt;
    };

    // Taking hold: a pin starts a wire, a box is picked and dragged, the background pans.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (const auto o = out_pin_at(mouse)) {
            m_wire_from = g.nodes[*o].id;
        } else if (const auto i = in_pin_at(mouse)) {
            m_wire_to = g.nodes[i->first].id;
            m_wire_slot = i->second;
        } else if (const auto n = node_at(mouse)) {
            m_selected = g.nodes[*n].id;
            m_dragging = m_selected;
            m_drag = {0.0f, 0.0f};
        } else {
            m_panning = true;
        }
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) m_panning = true;
    if (m_panning) {
        m_pan[0] += io.MouseDelta.x;
        m_pan[1] += io.MouseDelta.y;
    }
    if (!m_dragging.empty()) {
        m_drag[0] += io.MouseDelta.x / z;
        m_drag[1] += io.MouseDelta.y / z;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) m_panning = false;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        m_panning = false;
        ScatterGraph changed = g;
        std::optional<std::string> bad;
        bool edited = false;
        if (!m_dragging.empty() && (m_drag[0] != 0.0f || m_drag[1] != 0.0f)) {
            // Every node keeps where it is drawn now, so laying out the others moves none.
            for (usize k = 0; k < changed.nodes.size(); ++k) {
                if (!changed.nodes[k].has_xy) (void)move_scatter_node(changed, changed.nodes[k].id, places[k][0], places[k][1]);
            }
            for (usize k = 0; k < changed.nodes.size(); ++k) {
                if (changed.nodes[k].id == m_dragging) {
                    bad = move_scatter_node(changed, m_dragging, places[k][0] + m_drag[0], places[k][1] + m_drag[1]);
                }
            }
            edited = true;
        } else if (!m_wire_from.empty()) {
            if (const auto i = in_pin_at(mouse)) {
                bad = wire_scatter_nodes(changed, m_wire_from, g.nodes[i->first].id, i->second);
                edited = true;
            }
        } else if (!m_wire_to.empty()) {
            const ScatterNode* to = find_node(g, m_wire_to);
            if (const auto o = out_pin_at(mouse)) {
                bad = wire_scatter_nodes(changed, g.nodes[*o].id, m_wire_to, m_wire_slot);
                edited = true;
            } else if (to != nullptr && m_wire_slot < to->inputs.size() && !in_pin_at(mouse)) {
                bad = unwire_scatter_input(changed, m_wire_to, m_wire_slot); // dropped on nothing: taken out
                edited = true;
            }
        }
        if (bad) {
            m_error = *bad;
        } else if (edited) {
            send(changed);
        }
        m_dragging.clear();
        m_wire_from.clear();
        m_wire_to.clear();
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (const auto n = node_at(mouse)) {
            m_menu_node = g.nodes[*n].id;
            m_selected = m_menu_node;
            ImGui::OpenPopup("node menu");
        } else {
            m_menu_at = to_canvas(mouse);
            ImGui::OpenPopup("add node");
        }
    }

    dl->PushClipRect(p0, ImVec2(p0.x + size.x, p0.y + size.y), true);
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y), IM_COL32(28, 30, 34, 255));
    const float step = 64.0f * z;
    for (float x = std::fmod(m_pan[0], step); x < size.x; x += step) {
        dl->AddLine(ImVec2(p0.x + x, p0.y), ImVec2(p0.x + x, p0.y + size.y), IM_COL32(45, 48, 54, 255));
    }
    for (float y = std::fmod(m_pan[1], step); y < size.y; y += step) {
        dl->AddLine(ImVec2(p0.x, p0.y + y), ImVec2(p0.x + size.x, p0.y + y), IM_COL32(45, 48, 54, 255));
    }
    const auto wire = [&](ImVec2 a, ImVec2 b, ImU32 colour) {
        const float bend = std::max(30.0f * z, std::fabs(b.x - a.x) * 0.5f);
        dl->AddBezierCubic(a, ImVec2(a.x + bend, a.y), ImVec2(b.x - bend, b.y), b, colour, 2.0f * std::max(z, 0.6f));
    };
    for (usize k = 0; k < g.nodes.size(); ++k) {
        for (usize s = 0; s < g.nodes[k].inputs.size() && s < boxes[k].ins.size(); ++s) {
            for (usize i = 0; i < g.nodes.size(); ++i) {
                if (g.nodes[i].id == g.nodes[k].inputs[s]) wire(boxes[i].out, boxes[k].ins[s], IM_COL32(170, 180, 200, 255));
            }
        }
    }
    if (!m_wire_from.empty()) {
        for (usize k = 0; k < g.nodes.size(); ++k) {
            if (g.nodes[k].id == m_wire_from) wire(boxes[k].out, mouse, IM_COL32(255, 210, 90, 255));
        }
    }
    if (!m_wire_to.empty()) {
        for (usize k = 0; k < g.nodes.size(); ++k) {
            if (g.nodes[k].id == m_wire_to && m_wire_slot < boxes[k].ins.size()) wire(mouse, boxes[k].ins[m_wire_slot], IM_COL32(255, 210, 90, 255));
        }
    }
    // The boxes: op and id, the points counted in the camera's cell (the middle one of the nine the
    // markers and the inspector's count cover), the pins.
    // Nodes not leading to the output are dimmed: they place nothing.
    const std::optional<usize> output = world::scatter_graph_output(g);
    const std::vector<double> reach = world::scatter_graph_reach(g);
    const auto place = preview_place();
    const ScatterPreviewResult& seen = m_preview.result();
    const bool counted = place && m_preview.layer() == place->first;
    for (usize k = 0; k < g.nodes.size(); ++k) {
        const ScatterNode& n = g.nodes[k];
        const Box& b = boxes[k];
        const bool picked = n.id == m_selected;
        const bool used = k < reach.size() && reach[k] >= 0.0;
        const int alpha = used ? 255 : 110;
        dl->AddRectFilled(b.min, b.max, IM_COL32(52, 56, 64, used ? 240 : 120), 4.0f * z);
        dl->AddRectFilled(b.min, ImVec2(b.max.x, b.min.y + line),
                          output == k ? IM_COL32(60, 110, 70, 255) : IM_COL32(70, 80, 105, alpha), 4.0f * z, ImDrawFlags_RoundCornersTop);
        dl->AddRect(b.min, b.max, picked ? IM_COL32(255, 210, 90, 255) : IM_COL32(20, 20, 24, 255), 4.0f * z, 0, picked ? 2.0f : 1.0f);
        const ImVec4 clip{b.min.x, b.min.y, b.max.x - 4.0f * z, b.max.y};
        const std::string title = std::string(world::to_string(n.op)) + (output == k ? "  (output)" : "");
        dl->AddText(ImGui::GetFont(), font, ImVec2(b.min.x + 6.0f * z, b.min.y + 2.0f * z), IM_COL32(235, 235, 240, alpha),
                    title.c_str(), nullptr, 0.0f, &clip);
        std::string count = n.id + (used ? "" : "  (unused)");
        if (counted) {
            const std::string flat = place->second + n.id;
            const auto c = std::find_if(seen.counts.begin(), seen.counts.end(), [&](const auto& e) { return e.first == flat; });
            if (c != seen.counts.end()) count += "  " + std::to_string(c->second) + " pts (this cell)";
        }
        dl->AddText(ImGui::GetFont(), font, ImVec2(b.min.x + 6.0f * z, b.min.y + line + 2.0f * z), IM_COL32(190, 195, 205, alpha),
                    count.c_str(), nullptr, 0.0f, &clip);
        for (usize s = 0; s < b.ins.size(); ++s) {
            const bool wired = s < n.inputs.size();
            dl->AddCircleFilled(b.ins[s], pin, wired ? IM_COL32(170, 180, 200, 255) : IM_COL32(90, 95, 105, 255));
        }
        dl->AddCircleFilled(b.out, pin, IM_COL32(120, 200, 140, 255));
    }
    dl->PopClipRect();

    if (ImGui::BeginPopup("add node")) {
        ImGui::TextDisabled("Add a node%s", m_selected.empty() ? "" : (" reading " + m_selected).c_str());
        ImGui::Separator();
        for (const ScatterOp op : scatter_ops()) {
            if (op == ScatterOp::input && !m_target.library) continue;  // (a library graph's alone)
            if (op == ScatterOp::paint && m_target.library) continue;   // (brushes paint layers' own graphs)
            if (!ImGui::MenuItem(world::to_string(op))) continue;
            ScatterNodeContext context;
            for (const world::ScatterLayer& l : m_state.scene.scatter) {
                if (!m_target.library && l.name == m_target.name) break;
                context.earlier_layers.push_back(l.name);
            }
            for (const world::ScatterSubgraph& s : m_state.scene.scatter_graphs) {
                if (!(m_target.library && s.name == m_target.name)) context.library.push_back(s.name);
            }
            context.x = m_state.camera.position.x;
            context.z = m_state.camera.position.z;
            ScatterGraph changed = g;
            std::string from = m_selected;
            if (from.empty() && output) from = g.nodes[*output].id;
            ScatterNode node = new_scatter_node(changed, op, context);
            const std::string id = node.id;
            if (const auto bad = add_scatter_node(changed, std::move(node), from, m_menu_at[0], m_menu_at[1])) {
                m_error = *bad;
            } else {
                send(changed, 0, [this, id] { m_selected = id; });
            }
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("node menu")) {
        ImGui::TextDisabled("%s", m_menu_node.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Set as output")) {
            ScatterGraph changed = g;
            if (const auto bad = set_scatter_output(changed, m_menu_node)) {
                m_error = *bad;
            } else {
                send(changed);
            }
        }
        if (ImGui::MenuItem("Delete")) {
            ScatterGraph changed = g;
            if (const auto bad = remove_scatter_node(changed, m_menu_node)) {
                m_error = *bad;
            } else {
                send(changed, 0, [this] { m_selected.clear(); });
            }
        }
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

void ScatterGraphPanel::draw_inspector(const ScatterGraph& g) {
    const ScatterNode* picked = find_node(g, m_selected);
    if (picked == nullptr) {
        ImGui::TextDisabled("Click a node to edit it; right click\nthe canvas to add one.");
        ImGui::TextDisabled("Drag from an output pin (right)\nto an input pin (left) to wire.");
        return;
    }
    // Its values as its widgets have them: the draft while one is being edited (send_draft).
    if (m_draft && m_draft->id != picked->id) m_draft.reset();
    const ScatterNode& node = m_draft ? *m_draft : *picked;
    const auto edit = [&](const auto& change) {
        ScatterNode changed = node;
        change(changed);
        m_draft = std::move(changed);
        m_draft_waiting = true;
        m_draft_group = edit_group();
        m_draft_of = m_target;
    };
    const auto number = [&](const char* label, float ScatterNode::*field, float lo, float hi, float speed) {
        float v = node.*field;
        if (ImGui::DragFloat(label, &v, speed, lo, hi, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
            edit([&](ScatterNode& n) { n.*field = std::clamp(v, lo, hi); });
        }
    };
    const auto range = [&](const char* label, float ScatterNode::*lo_field, float ScatterNode::*hi_field, float lo, float hi,
                           float speed) {
        float v[2] = {node.*lo_field, node.*hi_field};
        if (ImGui::DragFloat2(label, v, speed, lo, hi, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
            edit([&](ScatterNode& n) {
                n.*lo_field = std::clamp(v[0], lo, hi);
                n.*hi_field = std::clamp(v[1], lo, hi);
            });
        }
    };
    const auto seed = [&] {
        u32 v = node.seed;
        if (ImGui::InputScalar("Seed", ImGuiDataType_U32, &v)) edit([&](ScatterNode& n) { n.seed = v; });
    };
    const auto pick = [&](const char* label, const char* const* names, int count, int now, const auto& apply) {
        int v = now;
        if (ImGui::Combo(label, &v, names, count)) edit([&](ScatterNode& n) { apply(n, v); });
    };
    const auto match = [&](const char* label) {
        if (m_match_of != node.id) {
            copy_text(m_match, node.match);
            m_match_of = node.id;
        }
        ImGui::InputText(label, m_match.data(), m_match.size());
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const std::string text = m_match.data();
            edit([&](ScatterNode& n) { n.match = text; });
        }
    };

    ImGui::SeparatorText(world::to_string(node.op));
    if (m_rename_of != node.id) {
        copy_text(m_rename, node.id);
        m_rename_of = node.id;
    }
    ImGui::InputText("Id", m_rename.data(), m_rename.size());
    if (ImGui::IsItemDeactivatedAfterEdit() && node.id != m_rename.data()) {
        ScatterGraph changed = g;
        const std::string from = node.id, to = m_rename.data();
        if (const auto bad = rename_scatter_node(changed, from, to)) {
            m_error = *bad;
        } else {
            const std::string layer = m_target.library ? std::string{} : m_target.name;
            send(changed, 0, [this, layer, from, to] {
                m_selected = to;
                if (!layer.empty()) rename_brushed_node(m_state.scatter_brush, layer, from, to);
            });
        }
        m_rename_of.clear();
    }
    // Its inputs, each to take out (down to what the op needs).
    const ScatterPins pins = scatter_pins(node.op);
    for (usize s = 0; s < node.inputs.size(); ++s) {
        ImGui::PushID(static_cast<int>(s));
        ImGui::BulletText("reads %s", node.inputs[s].c_str());
        if (node.inputs.size() > pins.least) {
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) {
                ScatterGraph changed = g;
                if (const auto bad = unwire_scatter_input(changed, node.id, s)) {
                    m_error = *bad;
                } else {
                    send(changed);
                }
            }
        }
        ImGui::PopID();
    }

    const world::ScatterLayer* layer = nullptr;
    for (const world::ScatterLayer& l : m_state.scene.scatter) {
        if (!m_target.library && l.name == m_target.name) layer = &l;
    }
    switch (node.op) {
    case ScatterOp::sample:
    case ScatterOp::paint:
        number("Spacing (m)", &ScatterNode::spacing, world::k_min_scatter_spacing, world::k_max_scatter_spacing, 0.05f);
        number("Jitter", &ScatterNode::jitter, 0.0f, 1.0f, 0.01f);
        seed();
        if (node.op == ScatterOp::paint) {
            ImGui::TextDisabled("%zu dabs painted", node.dabs.size());
            if (ImGui::Button("Paint with the brush") && layer != nullptr) {
                brush_layer(layer->name);
                m_state.scatter_brush.mode = "paint";
                m_state.scatter_brush.node = node.id;
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear its dabs") && layer != nullptr) {
                run("brush_scatter", {{"layer", layer->name}, {"mode", "clear"}, {"node", node.id}});
            }
        }
        break;
    case ScatterOp::noise:
        number("Size (m)", &ScatterNode::size, 1.0f, 100000.0f, 0.5f);
        number("Amount", &ScatterNode::amount, 0.0f, 1.0f, 0.01f);
        seed();
        break;
    case ScatterOp::keep:
        number("Share", &ScatterNode::share, 0.0f, 1.0f, 0.01f);
        seed();
        break;
    case ScatterOp::density: range("Min, max", &ScatterNode::min, &ScatterNode::max, 0.0f, 1.0f, 0.01f); break;
    case ScatterOp::height:
        range("Min, max (m)", &ScatterNode::min, &ScatterNode::max, -world::k_max_terrain_height, world::k_max_terrain_height, 0.5f);
        break;
    case ScatterOp::slope: range("Min, max (deg)", &ScatterNode::min, &ScatterNode::max, 0.0f, 90.0f, 0.5f); break;
    case ScatterOp::area:
    case ScatterOp::outline: {
        if (node.op == ScatterOp::area) {
            double from[2] = {node.area.from_x, node.area.from_z};
            double to[2] = {node.area.to_x, node.area.to_z};
            if (ImGui::DragScalarN("From x, z", ImGuiDataType_Double, from, 2, 0.5f)) {
                edit([&](ScatterNode& n) { n.area.from_x = from[0], n.area.from_z = from[1]; });
            }
            if (ImGui::DragScalarN("To x, z", ImGuiDataType_Double, to, 2, 0.5f)) {
                edit([&](ScatterNode& n) { n.area.to_x = to[0], n.area.to_z = to[1]; });
            }
        } else {
            ImGui::TextDisabled("An outline of %zu points (set_scatter_layer)", node.outline.size());
        }
        bool outside = node.outside;
        if (ImGui::Checkbox("Keep those outside", &outside)) edit([&](ScatterNode& n) { n.outside = outside; });
        break;
    }
    case ScatterOp::transform:
        range("Scale", &ScatterNode::scale_min, &ScatterNode::scale_max, 0.0001f, 10000.0f, 0.01f);
        range("Turn (deg)", &ScatterNode::yaw_min, &ScatterNode::yaw_max, -360.0f, 360.0f, 1.0f);
        number("Lean (-1: item's)", &ScatterNode::align, -1.0f, 1.0f, 0.01f);
        number("Sink (m)", &ScatterNode::sink, -1000.0f, 1000.0f, 0.01f);
        seed();
        break;
    case ScatterOp::prune:
        number("Distance (m)", &ScatterNode::distance, 0.01f, world::k_max_scatter_avoid_distance, 0.05f);
        pick("Keep the", k_prune_by, 3, static_cast<int>(node.by),
             [](ScatterNode& n, int v) { n.by = static_cast<world::ScatterPruneBy>(v); });
        break;
    case ScatterOp::subtract:
        number("Distance (m)", &ScatterNode::distance, 0.01f, world::k_max_scatter_avoid_distance, 0.05f);
        break;
    case ScatterOp::avoid_layer:
        if (ImGui::BeginCombo("Layer", node.layer.c_str())) {
            for (const world::ScatterLayer& l : m_state.scene.scatter) {
                if (!m_target.library && l.name == m_target.name) break; // (only those before it)
                if (ImGui::Selectable(l.name.c_str(), l.name == node.layer)) {
                    const std::string name = l.name;
                    edit([&](ScatterNode& n) { n.layer = name; });
                }
            }
            ImGui::EndCombo();
        }
        number("Distance (m)", &ScatterNode::distance, 0.01f, world::k_max_scatter_avoid_distance, 0.05f);
        break;
    case ScatterOp::items: {
        const usize count = layer != nullptr ? layer->items.size() : 8; // (a library graph's: the caller's)
        for (usize k = 0; k < count; ++k) {
            bool on = std::find(node.items.begin(), node.items.end(), static_cast<u32>(k)) != node.items.end();
            const std::string label = layer != nullptr ? item_label(layer->items[k]) + "##" + std::to_string(k)
                                                       : "item " + std::to_string(k);
            if (ImGui::Checkbox(label.c_str(), &on)) {
                edit([&](ScatterNode& n) {
                    std::erase(n.items, static_cast<u32>(k));
                    if (on) n.items.push_back(static_cast<u32>(k));
                    std::sort(n.items.begin(), n.items.end());
                });
            }
        }
        seed();
        break;
    }
    case ScatterOp::merge: ImGui::TextDisabled("Joins its inputs (drag a wire to the free pin)"); break;
    case ScatterOp::distance_to:
    case ScatterOp::along:
        pick("To", k_features, node.op == ScatterOp::along ? 3 : 4, static_cast<int>(node.to),
             [](ScatterNode& n, int v) { n.to = static_cast<world::ScatterFeature>(v); });
        match("Only (name)");
        if (node.op == ScatterOp::distance_to) {
            range("Min, max (m)", &ScatterNode::min, &ScatterNode::max, -256.0f, 256.0f, 0.25f);
            number("Fade (m)", &ScatterNode::fade, 0.0f, 256.0f, 0.1f);
        } else {
            number("Spacing (m)", &ScatterNode::spacing, world::k_min_scatter_spacing, world::k_max_scatter_spacing, 0.05f);
            number("Jitter", &ScatterNode::jitter, 0.0f, 1.0f, 0.01f);
            number("Offset (m)", &ScatterNode::offset, -256.0f, 256.0f, 0.1f);
            pick("Sides", k_sides, 5, static_cast<int>(node.sides),
                 [](ScatterNode& n, int v) { n.sides = static_cast<world::ScatterSides>(v); });
            seed();
        }
        break;
    case ScatterOp::around: {
        match("Tag");
        int count = static_cast<int>(node.count);
        if (ImGui::SliderInt("Count", &count, 1, 256)) edit([&](ScatterNode& n) { n.count = static_cast<u32>(std::clamp(count, 1, 256)); });
        range("Min, max (m)", &ScatterNode::min, &ScatterNode::max, 0.0f, 256.0f, 0.25f);
        seed();
        break;
    }
    case ScatterOp::input: {
        int index = static_cast<int>(node.index);
        if (ImGui::SliderInt("Caller's input", &index, 0, static_cast<int>(world::k_max_scatter_node_inputs) - 1)) {
            edit([&](ScatterNode& n) { n.index = static_cast<u32>(index); });
        }
        break;
    }
    case ScatterOp::subgraph:
        if (ImGui::BeginCombo("Runs", node.subgraph.c_str())) {
            for (const world::ScatterSubgraph& s : m_state.scene.scatter_graphs) {
                if (m_target.library && s.name == m_target.name) continue;
                if (ImGui::Selectable(s.name.c_str(), s.name == node.subgraph)) {
                    const std::string name = s.name;
                    edit([&](ScatterNode& n) { n.subgraph = name; });
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::Button("Edit that graph")) {
            const std::string name = node.subgraph;
            m_queued.push_back({{}, {}, 0, [this, name] { // (once this graph is drawn and its edits sent)
                                    m_target = {true, name};
                                    m_selected.clear();
                                    m_show_tab = true;
                                }});
        }
        break;
    }
    ImGui::Separator();
    if (ImGui::Button("Set as output")) {
        ScatterGraph changed = g;
        if (const auto bad = set_scatter_output(changed, node.id)) {
            m_error = *bad;
        } else {
            send(changed);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete node")) {
        ScatterGraph changed = g;
        if (const auto bad = remove_scatter_node(changed, node.id)) {
            m_error = *bad;
        } else {
            send(changed, 0, [this] { m_selected.clear(); });
        }
    }
    if (const auto place = preview_place()) {
        const bool shown = m_preview.shows(place->first, place->second + node.id);
        ImGui::TextDisabled("%zu points shown around the camera (9 cells; node boxes: this cell)%s%s", shown ? m_preview.result().points.size() : usize{0},
                            shown && m_preview.result().cut ? " (thinned)" : "", m_preview.building() || !shown ? " ..." : "");
    } else {
        ImGui::TextDisabled("No layer runs this graph: nothing to show");
    }
}

void ScatterGraphPanel::draw_biome_popup() {
    if (!ImGui::BeginPopup("biome")) return;
    const std::span<const std::string_view> presets = scatter_biome_names();
    m_biome = std::clamp(m_biome, 0, static_cast<int>(presets.size()) - 1);
    if (ImGui::BeginCombo("Preset", std::string(presets[static_cast<usize>(m_biome)]).c_str())) {
        for (usize k = 0; k < presets.size(); ++k) {
            if (ImGui::Selectable(std::string(presets[k]).c_str(), static_cast<int>(k) == m_biome)) m_biome = static_cast<int>(k);
        }
        ImGui::EndCombo();
    }
    const std::string preset(presets[static_cast<usize>(m_biome)]);
    ImGui::InputTextWithHint("Prefix", preset.c_str(), m_biome_prefix.data(), m_biome_prefix.size());
    ImGui::InputInt("Seed", &m_biome_seed);
    m_biome_seed = std::clamp(m_biome_seed, 0, 1000000);
    // Each role's item: a shape, a kit of the scene or an imported mesh.
    std::vector<std::pair<std::string, std::string>> choices{{"", "(none)"}, {"shape:cube", "cube"}, {"shape:sphere", "sphere"}};
    for (const world::Kit& kit : m_state.scene.kits) choices.emplace_back("kit:" + kit.name, "kit " + kit.name);
    if (m_state.meshes != nullptr) {
        for (const auto& mesh : m_state.meshes->meshes()) {
            // (Not a tree's own cut meshes, nor a breakable kit's pieces.)
            if (mesh->path.find(MeshLibrary::k_chop_marker) != std::string::npos || mesh->path.find(MeshLibrary::k_cut_marker) != std::string::npos ||
                mesh->path.find(MeshLibrary::k_stretch_marker) != std::string::npos || MeshLibrary::stretched_name(mesh->path) || mesh->path.starts_with(MeshLibrary::k_box_prefix) || mesh->path.starts_with(MeshLibrary::k_wedge_prefix)) continue;
            choices.emplace_back("mesh:" + mesh->path, std::filesystem::path(mesh->path).filename().string());
        }
    }
    ai::Json items = ai::Json::object();
    for (const std::string_view role_view : scatter_biome_roles(preset)) {
        const std::string role(role_view);
        std::string& choice = m_biome_items[role];
        const auto now = std::find_if(choices.begin(), choices.end(), [&](const auto& c) { return c.first == choice; });
        if (now == choices.end()) choice.clear();
        if (ImGui::BeginCombo(role.c_str(), now == choices.end() ? "(none)" : now->second.c_str())) {
            for (const auto& [key, label] : choices) {
                if (ImGui::Selectable(label.c_str(), key == choice)) choice = key;
            }
            ImGui::EndCombo();
        }
        if (choice.empty()) continue;
        const usize colon = choice.find(':');
        const std::string kind = choice.substr(0, colon), what = choice.substr(colon + 1);
        items[role] = ai::Json::array({kind == "shape" ? ai::Json{{"shape", what}} : ai::Json{{kind, what}}});
    }
    if (!m_biome_error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", m_biome_error.c_str());
    ImGui::BeginDisabled(items.empty());
    if (ImGui::Button("Add")) {
        ai::Json args = {{"preset", preset}, {"items", items}, {"seed", m_biome_seed}};
        if (m_biome_prefix[0] != '\0') args["prefix"] = std::string(m_biome_prefix.data());
        const ai::CommandResult r = m_commands.execute("add_scatter_biome", args, {0, true});
        m_biome_error = r.ok ? std::string{} : r.error;
        if (r.ok) ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    if (items.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Pick an item for a role first (a shape, a kit or a mesh)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void ScatterGraphPanel::draw_brush() {
    ImGui::SeparatorText("Brush");
    ScatterBrushSettings& b = m_state.scatter_brush;
    if (b.layer.empty() && !m_target.library) b.layer = m_target.name;
    bool on = b.enabled;
    if (ImGui::Checkbox("Brush (left mouse in the viewport)", &on)) {
        b.enabled = on;
        b.ring_at.reset(); // (show_scatter_graph's circle: the pointer shows it now)
        if (on) m_state.brush.enabled = m_state.path_draw.enabled = false; // (one tool has the mouse)
    }
    if (ImGui::BeginCombo("Brushes", b.layer.empty() ? "(pick a layer)" : b.layer.c_str())) {
        for (const world::ScatterLayer& l : m_state.scene.scatter) {
            if (ImGui::Selectable(l.name.c_str(), l.name == b.layer)) b.layer = l.name;
        }
        ImGui::EndCombo();
    }
    const world::ScatterLayer* layer = nullptr;
    for (const world::ScatterLayer& l : m_state.scene.scatter) {
        if (l.name == b.layer) layer = &l;
    }
    // (A dense layer grows wherever its rules let it: erased or restored, never painted.)
    const bool dense = layer != nullptr && layer->dense;
    if (dense && b.mode == "paint") b.mode = "erase";
    for (int k = 0; k < 3; ++k) {
        if (k > 0) beside(checkbox_width(k_mode_labels[k]));
        const bool paint = std::string_view(k_modes[k]) == "paint";
        ImGui::BeginDisabled(dense && paint);
        if (ImGui::RadioButton(k_mode_labels[k], b.mode == k_modes[k])) b.mode = k_modes[k];
        ImGui::EndDisabled();
    }
    ImGui::SliderFloat("Radius (m)", &b.radius, 0.5f, 64.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    b.radius = std::clamp(b.radius, 0.1f, 256.0f);
    if (b.mode == "paint") {
        if (ImGui::BeginCombo("Paint node", b.node.empty() ? "(its only one)" : b.node.c_str())) {
            if (ImGui::Selectable("(its only one)", b.node.empty())) b.node.clear();
            for (const ScatterNode& n : layer != nullptr && layer->graph ? layer->graph->nodes : std::vector<ScatterNode>{}) {
                if (n.op == ScatterOp::paint && ImGui::Selectable(n.id.c_str(), n.id == b.node)) b.node = n.id;
            }
            ImGui::EndCombo();
        }
    }
    if (layer != nullptr) {
        ImGui::TextDisabled("%zu erased dabs", layer->erase.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear erased")) run("brush_scatter", {{"layer", layer->name}, {"mode", "clear"}});
    }
    if (!b.error.empty()) ImGui::TextColored({1.0f, 0.45f, 0.4f, 1.0f}, "%s", b.error.c_str());
}

void ScatterGraphPanel::draw_overlay(bool panel_open) {
    if (!panel_open) keep_scatter_brush_with_panel(m_state.scatter_brush, false);
    const ImGuiIO& io = ImGui::GetIO();
    const float width = io.DisplaySize.x, height = io.DisplaySize.y;
    if (width <= 0.0f || height <= 0.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ViewProjector project(m_state.camera, width, height);
    const float scale = preview_mark_scale(ImGui::GetFontSize(), height);
    // The picked node's points: small squares, brighter the denser. Projected again only when the
    // camera, the window or the points changed, at most k_most_markers of them.
    const auto place = preview_place();
    if (panel_open && place && !m_selected.empty() && m_preview.shows(place->first, place->second + m_selected)) {
        const EditorCamera& c = m_state.camera;
        const MarkerKey key{c.position, c.yaw_degrees, c.pitch_degrees, c.vertical_fov_degrees, width, height, m_preview.serial()};
        if (m_markers_for != key) {
            m_markers_for = key;
            m_markers.clear();
            const std::vector<world::ScatterNodePoint>& points = m_preview.result().points;
            const usize step = (points.size() + k_most_markers - 1) / k_most_markers;
            for (usize k = 0; k < points.size(); k += std::max<usize>(step, 1)) {
                const world::ScatterNodePoint& p = points[k];
                const auto at = project({p.x, p.y + 0.1, p.z});
                if (!at || (*at)[0] < 0.0f || (*at)[1] < 0.0f || (*at)[0] > width || (*at)[1] > height) continue;
                const auto shade = static_cast<int>(80.0f + 175.0f * std::clamp(p.density, 0.0f, 1.0f));
                m_markers.push_back({(*at)[0], (*at)[1], IM_COL32(255, shade, 60, 230)});
            }
        }
        // Each a square scale * 2.5 px across the half, on a dark one a pixel or two wider so it reads on
        // grass and rock alike: 3 px squares were lost on a 4K screen.
        const float half = 2.5f * scale, rim = half + std::max(1.0f, scale);
        for (const Marker& m : m_markers) dl->AddRectFilled(ImVec2(m.x - rim, m.y - rim), ImVec2(m.x + rim, m.y + rim), IM_COL32(10, 10, 12, 200));
        for (const Marker& m : m_markers) dl->AddRectFilled(ImVec2(m.x - half, m.y - half), ImVec2(m.x + half, m.y + half), m.colour);
    }
    // The brush's circle on the ground.
    // At the pointer's ground while it is over the viewport; else at ring_at (show_scatter_graph's).
    const ScatterBrushSettings& b = m_state.scatter_brush;
    const bool pointer_on_view = ImGui::IsMousePosValid() && !io.WantCaptureMouse;
    const std::optional<DVec3>& centre = pointer_on_view || !b.ring_at ? b.hover : b.ring_at;
    if (b.enabled && centre) {
        constexpr int k_ring_sides = 48;
        ImVec2 ring[k_ring_sides];
        int n = 0;
        const world::Terrain& t = m_state.scene.terrain;
        for (int k = 0; k < k_ring_sides; ++k) {
            const double a = 2.0 * 3.14159265358979 * k / k_ring_sides;
            const double x = centre->x + std::cos(a) * b.radius, z = centre->z + std::sin(a) * b.radius;
            const auto at = project({x, t.height_at(x, z).value_or(centre->y) + 0.05, z});
            if (!at) {
                n = 0;
                break;
            }
            ring[n++] = ImVec2((*at)[0], (*at)[1]);
        }
        const ImU32 colour = b.mode == "erase" ? IM_COL32(255, 110, 90, 255) : b.mode == "paint" ? IM_COL32(120, 230, 120, 255)
                                                                                                    : IM_COL32(120, 180, 255, 255);
        if (n == k_ring_sides) {
            dl->AddPolyline(ring, n, IM_COL32(10, 10, 12, 160), ImDrawFlags_Closed, 2.0f * scale + 2.0f);
            dl->AddPolyline(ring, n, colour, ImDrawFlags_Closed, 2.0f * scale);
        }
    }
}

} // namespace giant::editor
