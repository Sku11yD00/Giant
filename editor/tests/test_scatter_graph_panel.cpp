// The Scatter graph panel's logic (PCG piece 5): graph edits as commands, node
// places that never re-place, the live preview, the scatter brush's strokes,
// and which brush has the viewport's mouse.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/scatter_brush_tool.h"
#include "../src/scatter_graph_edit.h"
#include "../src/scatter_placer.h"
#include "../src/scatter_preview.h"
#include "../src/terrain_brush_tool.h"
#include "../src/terrain_meshes.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/core/assert.h"

#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"

#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::editor;
using ai::Json;
using world::ScatterGraph;
using world::ScatterNode;
using world::ScatterOp;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TerrainMeshes terrain{nullptr};
    ScatterPlacer scatter;
    WorldStreaming world;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.terrain_meshes = &terrain;
        state.scatter = &scatter;
        state.world = &world;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_scatter_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    const ScatterGraph& graph(const char* layer = "rocks") const {
        for (const world::ScatterLayer& l : state.scene.scatter) {
            if (l.name == layer) return *l.graph;
        }
        GIANT_ASSERT(false, "no such layer");
        return *state.scene.scatter.front().graph;
    }
};

// A layer "rocks" placed by sample -> keep -> prune over flat ground 1 m up, cells 0..3 x 0..3.
void rocks(Fixture& f) {
    GIANT_CHECK(f.run("create_terrain", {{"from", {0, 0}}, {"to", {255, 255}}, {"samples", 16}, {"height", 1}}).ok);
    const Json graph = {{"nodes",
                         {{{"id", "s"}, {"op", "sample"}, {"spacing", 2}},
                          {{"id", "k"}, {"op", "keep"}, {"inputs", {"s"}}, {"share", 0.5}},
                          {{"id", "p"}, {"op", "prune"}, {"inputs", {"k"}}, {"distance", 3}}}}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "rocks"}, {"items", {{{"shape", "sphere"}}}}, {"graph", graph}}).ok);
}

std::vector<std::string> ids(const ScatterGraph& g) {
    std::vector<std::string> out;
    for (const ScatterNode& n : g.nodes) out.push_back(n.id);
    return out;
}

} // namespace

GIANT_TEST("scatter graph panel: nodes are added, wired in order, unwired, renamed and taken out") {
    ScatterGraph g;
    ScatterNodeContext context;
    context.earlier_layers = {"trees"};
    context.x = 100.0;
    GIANT_CHECK(!add_scatter_node(g, new_scatter_node(g, ScatterOp::sample, context), "", 0.0f, 0.0f));
    // A filter needs a node to read; it reads the one given.
    GIANT_CHECK(add_scatter_node(g, new_scatter_node(g, ScatterOp::keep, context), "", 0.0f, 0.0f).has_value());
    GIANT_CHECK(!add_scatter_node(g, new_scatter_node(g, ScatterOp::keep, context), "sample", 200.0f, 0.0f));
    GIANT_CHECK(ids(g) == (std::vector<std::string>{"sample", "keep"}) && g.nodes[1].inputs == std::vector<std::string>{"sample"});
    GIANT_CHECK(g.nodes[1].has_xy && g.nodes[1].x == 200.0f);
    // Ids stay unique; fields start as the scene reads them; subtract reads the node given, then
    // the latest other (never one node twice: the scene refuses that), and is refused with only one.
    const ScatterNode second = new_scatter_node(g, ScatterOp::sample, context);
    GIANT_CHECK(second.id == "sample_2");
    GIANT_CHECK(new_scatter_node(g, ScatterOp::slope, context).max == 90.0f);
    GIANT_CHECK(new_scatter_node(g, ScatterOp::avoid_layer, context).layer == "trees");
    GIANT_CHECK(new_scatter_node(g, ScatterOp::area, context).area.to_x == 132.0);
    GIANT_CHECK(!add_scatter_node(g, second, "", 0.0f, 0.0f));
    GIANT_CHECK(!add_scatter_node(g, new_scatter_node(g, ScatterOp::subtract, context), "keep", 0.0f, 0.0f));
    GIANT_CHECK((g.nodes.back().inputs == std::vector<std::string>{"keep", "sample_2"}));
    GIANT_CHECK(!world::check_scatter_graph(g, 1, 0.0));
    {
        ScatterGraph lone;
        GIANT_CHECK(!add_scatter_node(lone, new_scatter_node(lone, ScatterOp::sample, context), "", 0.0f, 0.0f));
        const ScatterGraph lone_before = lone;
        GIANT_CHECK(add_scatter_node(lone, new_scatter_node(lone, ScatterOp::subtract, context), "sample", 0.0f, 0.0f)
                        .value_or("")
                        .find("different") != std::string::npos);
        GIANT_CHECK(lone == lone_before);
    }
    // Wiring a later node into an earlier one puts the nodes back in order; a loop is refused.
    GIANT_CHECK(!add_scatter_node(g, new_scatter_node(g, ScatterOp::merge, context), "sample", 0.0f, 0.0f));
    GIANT_CHECK(!wire_scatter_nodes(g, "sample_2", "merge", 1));
    ScatterGraph looped = g;
    GIANT_CHECK(wire_scatter_nodes(looped, "subtract", "keep", 0).has_value() && looped == g);
    GIANT_CHECK(wire_scatter_nodes(looped, "keep", "keep", 0).has_value());
    GIANT_CHECK(wire_scatter_nodes(looped, "sample", "keep", 1).has_value()); // keep takes one
    GIANT_CHECK(!wire_scatter_nodes(g, "merge", "keep", 0));
    const std::vector<std::string> order = ids(g);
    const auto at = [&](const char* id) { return std::find(order.begin(), order.end(), id) - order.begin(); };
    GIANT_CHECK(at("merge") < at("keep") && at("sample_2") < at("merge") && at("keep") < at("subtract"));
    GIANT_CHECK(!world::check_written_scatter_graph(g).has_value());
    // Renaming carries its wires and the output.
    GIANT_CHECK(!set_scatter_output(g, "subtract") && g.output == "subtract");
    GIANT_CHECK(!rename_scatter_node(g, "subtract", "cut"));
    GIANT_CHECK(g.output == "cut" && rename_scatter_node(g, "cut", "keep").has_value());
    // Taking a node out: those reading it read its first input (refused when a subtract would take a
    // node's points from themselves); the output hands on to its first input.
    GIANT_CHECK(!wire_scatter_nodes(g, "merge", "cut", 1)); // (keep reads merge: cut would take merge from merge)
    const ScatterGraph before = g;
    GIANT_CHECK(remove_scatter_node(g, "keep").value_or("").find("from themselves") != std::string::npos && g == before);
    GIANT_CHECK(!wire_scatter_nodes(g, "sample", "cut", 1));
    GIANT_CHECK(!remove_scatter_node(g, "keep"));
    for (const ScatterNode& n : g.nodes) {
        if (n.id == "cut") GIANT_CHECK(n.inputs == (std::vector<std::string>{"merge", "sample"}));
    }
    GIANT_CHECK(!remove_scatter_node(g, "cut") && g.output == "merge");
    GIANT_CHECK(!unwire_scatter_input(g, "merge", 1) && unwire_scatter_input(g, "merge", 1).has_value());
    // Places: a node's own, else by depth and row.
    ScatterGraph fresh;
    fresh.nodes = {ScatterNode{}, ScatterNode{}, ScatterNode{}};
    fresh.nodes[0].id = "a";
    fresh.nodes[1].id = "b";
    fresh.nodes[1].inputs = {"a"};
    fresh.nodes[1].op = ScatterOp::keep;
    fresh.nodes[2].id = "c";
    const auto places = scatter_node_places(fresh);
    GIANT_CHECK(places[0] == (std::array<float, 2>{0.0f, 0.0f}) && places[1][0] == k_scatter_column && places[2][1] == k_scatter_row);
    GIANT_CHECK(scatter_pins(ScatterOp::merge).most == world::k_max_scatter_node_inputs && scatter_pins(ScatterOp::sample).most == 0);
    GIANT_CHECK(scatter_ops().size() == 20);
}

GIANT_TEST("scatter graph panel: moving a node is one undoable command, saved, and places nothing again") {
    Fixture f;
    rocks(f);
    f.scatter.camera = {128.0, 0.0, 128.0};
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    const u64 serial = f.scatter.find({1, 1})->serial;
    const u64 placed = f.scatter.stats().placed;
    ScatterGraph moved = f.graph();
    GIANT_CHECK(!move_scatter_node(moved, "k", 300.0f, -20.0f));
    const usize steps = f.commands.undo_history().size();
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", scatter_graph_json(moved)}}).ok);
    GIANT_CHECK(f.graph().nodes[1].has_xy && f.graph().nodes[1].x == 300.0f);
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    GIANT_CHECK(f.scatter.find({1, 1})->serial == serial && f.scatter.stats().placed == placed);
    // Saved with the scene (get_scatter shows it) and back by undo.
    const Json got = f.run("get_scatter").value["layers"][0]["graph"]["nodes"][1];
    GIANT_CHECK(got["x"] == 300.0f && got["y"] == -20.0f);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() && loaded.scatter == f.state.scene.scatter);
    GIANT_CHECK(f.run("undo").ok && !f.graph().nodes[1].has_xy);
    // A field changed is a change: placed again.
    ScatterGraph thinner = f.graph();
    thinner.nodes[1].share = 0.25f;
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", scatter_graph_json(thinner)}}).ok);
    f.scatter.finish(f.state.scene, f.state.scene.terrain.take_changes());
    GIANT_CHECK(f.scatter.find({1, 1})->serial != serial);
    // Half of x and y is refused.
    Json half = scatter_graph_json(thinner);
    half["nodes"][0]["x"] = 1.0;
    GIANT_CHECK(!f.run("set_scatter_layer", {{"name", "rocks"}, {"graph", half}}).ok);
}

GIANT_TEST("scatter graph panel: the preview shows a node's points in the cells round the camera, made on a worker") {
    Fixture f;
    rocks(f);
    const std::vector<world::ScatterLayer> placed = world::placed_layers(f.state.scene.scatter, f.state.scene.scatter_graphs);
    const std::vector<world::CellCoord> cells{{1, 1}, {0, 1}, {2, 2}};
    for (const char* node : {"s", "k", "p"}) {
        const ScatterPreviewResult r = scatter_preview(placed, 0, node, f.state.scene.terrain, cells, nullptr);
        std::vector<world::ScatterNodePoint> want;
        for (const world::CellCoord c : cells) {
            const auto p = world::scatter_node_points(placed, 0, node, f.state.scene.terrain, c);
            want.insert(want.end(), p.begin(), p.end());
        }
        GIANT_CHECK(!r.cut && r.points.size() == want.size() && !want.empty());
        for (usize k = 0; k < want.size() && k < r.points.size(); ++k) {
            GIANT_CHECK(r.points[k].x == want[k].x && r.points[k].z == want[k].z && r.points[k].y == 1.0);
        }
        // Each node's count in the middle cell, as inspect_scatter_graph says.
        const world::ScatterGraphInspection seen = world::inspect_scatter_graph(placed, 0, f.state.scene.terrain, cells[0]);
        GIANT_CHECK(r.counts.size() == 3 && r.counts[1].first == "k" && r.counts[1].second == seen.nodes[1].points);
    }
    // The output's points are the cell's placements.
    std::vector<world::ScatterPoint> out;
    world::scatter_cell(placed, 0, f.state.scene.terrain, {1, 1}, out);
    GIANT_CHECK(world::scatter_node_points(placed, 0, "p", f.state.scene.terrain, {1, 1}).size() == out.size());
    // The class: made on its worker, kept till the node, the scene or the camera's cell changes.
    f.state.camera.position = {96.0, 10.0, 96.0};
    ScatterPreview preview;
    GIANT_CHECK(preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    preview.update(f.state, "rocks", "k", f.commands.changes(), 0.0);
    preview.finish();
    const usize nine = scatter_preview(placed, 0, "k", f.state.scene.terrain,
                                       std::vector<world::CellCoord>{{1, 1}, {0, 0}, {1, 0}, {2, 0}, {0, 1}, {2, 1}, {0, 2}, {1, 2}, {2, 2}},
                                       nullptr)
                           .points.size();
    GIANT_CHECK(preview.node() == "k" && preview.layer() == "rocks" && preview.shows("rocks", "k"));
    GIANT_CHECK(preview.result().points.size() == nine && !preview.building());
    GIANT_CHECK(!preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    GIANT_CHECK(preview.wanted(f.state, "rocks", "s", f.commands.changes()));
    f.state.camera.position.x += 5.0; // the same cell
    GIANT_CHECK(!preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    f.state.camera.position.x += 64.0;
    GIANT_CHECK(preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    f.state.camera.position.x -= 64.0;
    GIANT_CHECK(f.run("set_scatter_layer", {{"name", "rocks"}, {"seed", 7}}).ok);
    GIANT_CHECK(preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    // While values change, the same node is started again at most every k_restart_seconds.
    const u64 serial = preview.serial();
    preview.update(f.state, "rocks", "k", f.commands.changes(), 0.05);
    preview.finish();
    GIANT_CHECK(preview.serial() == serial && preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    preview.update(f.state, "rocks", "k", f.commands.changes(), 0.05 + ScatterPreview::k_restart_seconds);
    preview.finish();
    GIANT_CHECK(preview.serial() == serial + 1 && !preview.wanted(f.state, "rocks", "k", f.commands.changes()));
    // A layer with no graph (or none of that name) shows nothing, at once (another layer).
    preview.update(f.state, "nope", "k", f.commands.changes(), 0.06 + ScatterPreview::k_restart_seconds);
    preview.finish();
    GIANT_CHECK(preview.result().points.empty() && preview.shows("nope", "k") && !preview.shows("rocks", "k"));
}

GIANT_TEST("scatter brush: a drag's points are batched half a radius apart and sent a few times a second") {
    ScatterStroke s;
    GIANT_CHECK(!s.add(0.0, 0.0) && s.take(0.0, true).empty()); // not drawing
    s.begin(4.0f);
    GIANT_CHECK(s.add(0.0, 0.0) && !s.add(1.0, 0.0) && s.add(2.0, 0.0) && !s.add(3.9, 0.0) && s.add(4.0, 0.0));
    std::vector<world::GroundPoint> first = s.take(0.0, false); // the first batch goes at once
    GIANT_CHECK(first.size() == 3 && first[1].x == 2.0 && first[2].x == 4.0);
    GIANT_CHECK(s.add(6.0, 0.0) && s.take(0.05, false).empty()); // too soon
    GIANT_CHECK(s.add(8.0, 0.0));
    std::vector<world::GroundPoint> next = s.take(0.05 + ScatterStroke::k_send_seconds, false);
    // Led by the last point sent, so the stroke runs on unbroken.
    GIANT_CHECK(next.size() == 3 && next[0].x == 4.0 && next[1].x == 6.0 && next[2].x == 8.0);
    for (usize k = 1; k < next.size(); ++k) GIANT_CHECK(std::hypot(next[k].x - next[k - 1].x, next[k].z - next[k - 1].z) >= 2.0);
    GIANT_CHECK(s.add(10.0, 0.0));
    GIANT_CHECK(s.take(0.2, true).size() == 2 && !s.drawing());
    // Many points at once go as soon as k_most_waiting wait.
    s.begin(1.0f);
    (void)s.take(0.0, false);
    for (int k = 0; k < static_cast<int>(ScatterStroke::k_most_waiting); ++k) GIANT_CHECK(s.add(k * 1.0, 0.0));
    GIANT_CHECK(s.take(0.001, false).size() == ScatterStroke::k_most_waiting);
}

GIANT_TEST("scatter brush tool: a drag over the ground is one undo step of brush_scatter strokes; picking steps aside") {
    Fixture f;
    rocks(f);
    f.state.camera.position = {128.0, 60.0, 128.0};
    f.state.camera.pitch_degrees = -89.0f;
    f.state.scatter_brush.enabled = true;
    f.state.scatter_brush.layer = "rocks";
    f.state.scatter_brush.radius = 3.0f;
    GIANT_CHECK(f.state.mouse_tool_active() && !f.state.brush.enabled);
    ScatterBrushTool tool;
    const usize steps = f.commands.undo_history().size();
    platform::InputEvent press;
    press.type = platform::InputEvent::Type::mouse_button;
    press.button = platform::MouseButton::left;
    press.down = true;
    press.x = 400.0f;
    press.y = 300.0f;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(tool.stroking() && f.state.scatter_brush.hover.has_value());
    GIANT_CHECK(std::fabs(f.state.scatter_brush.hover->x - 128.0) < 1.0 && std::fabs(f.state.scatter_brush.hover->y - 1.0) < 1e-3);
    // Drag across the window over a few frames.
    platform::InputEvent move = press;
    move.type = platform::InputEvent::Type::mouse_move;
    for (int k = 1; k <= 20; ++k) {
        move.x = 400.0f + 10.0f * static_cast<float>(k);
        tool.update({move}, false, 800.0f, 600.0f, 0.05f, f.state, f.commands);
    }
    platform::InputEvent release = move;
    release.type = platform::InputEvent::Type::mouse_button;
    release.down = false;
    tool.update({release}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking());
    const std::vector<world::ScatterDab>& erase = f.state.scene.scatter[0].erase;
    GIANT_CHECK(erase.size() > 10);
    // Dabs every half radius at most, along the drag.
    for (const world::ScatterDab& d : erase) GIANT_CHECK(d.radius == 3.0f && std::fabs(d.z - 128.0) < 2.0 && d.x >= 127.0);
    GIANT_CHECK(f.commands.undo_history().size() == steps + 1 && f.commands.undo_history().back().command == "brush_scatter");
    GIANT_CHECK(f.run("undo").ok && f.state.scene.scatter[0].erase.empty());
    // Over a panel, off, or with no layer: nothing.
    tool.update({press}, true, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking());
    f.state.scatter_brush.enabled = false;
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking() && !f.state.scatter_brush.hover.has_value() && !f.state.mouse_tool_active());
    // A refused stroke says why (paint with no paint node) and ends the drag.
    f.state.scatter_brush.enabled = true;
    f.state.scatter_brush.mode = "paint";
    tool.update({press}, false, 800.0f, 600.0f, 0.016f, f.state, f.commands);
    GIANT_CHECK(!tool.stroking() && f.state.scatter_brush.error.find("paint node") != std::string::npos);
    // Either brush has the mouse.
    f.state.scatter_brush.enabled = false;
    f.state.brush.enabled = true;
    GIANT_CHECK(f.state.mouse_tool_active());
}

GIANT_TEST("viewport: a point of the world falls where camera_ray through it points back") {
    EditorCamera camera;
    camera.position = {10.0, 5.0, -3.0};
    camera.yaw_degrees = 30.0f;
    camera.pitch_degrees = -20.0f;
    for (const auto& [x, y] : {std::pair{400.0f, 300.0f}, std::pair{20.0f, 580.0f}, std::pair{700.0f, 40.0f}}) {
        const Vec3 d = camera_ray(camera, x, y, 800.0f, 600.0f);
        const DVec3 p{camera.position.x + d.x * 50.0, camera.position.y + d.y * 50.0, camera.position.z + d.z * 50.0};
        const auto back = view_point(camera, p, 800.0f, 600.0f);
        GIANT_CHECK(back.has_value() && std::fabs((*back)[0] - x) < 0.05f && std::fabs((*back)[1] - y) < 0.05f);
        // Behind the camera: nowhere.
        const DVec3 behind{camera.position.x - d.x * 50.0, camera.position.y - d.y * 50.0, camera.position.z - d.z * 50.0};
        GIANT_CHECK(!view_point(camera, behind, 800.0f, 600.0f).has_value());
    }
}

GIANT_TEST("scatter graph panel: adding, wiring and deleting nodes keep the graph's output") {
    ScatterGraph g;
    g.nodes = {ScatterNode{}, ScatterNode{}, ScatterNode{}};
    g.nodes[0].id = "s";
    g.nodes[1].id = "k";
    g.nodes[1].op = ScatterOp::keep;
    g.nodes[1].inputs = {"s"};
    g.nodes[2].id = "p";
    g.nodes[2].op = ScatterOp::prune;
    g.nodes[2].inputs = {"k"};
    // A filter added in the middle (reading k) comes last, but p stays the output; places are capped.
    ScatterGraph added = g;
    GIANT_CHECK(!add_scatter_node(added, new_scatter_node(added, ScatterOp::noise, {}), "k", 1e9f, -1e9f));
    GIANT_CHECK(added.output == "p" && added.nodes[*world::scatter_graph_output(added)].id == "p");
    GIANT_CHECK(added.nodes.back().x == world::k_max_scatter_node_xy && added.nodes.back().y == -world::k_max_scatter_node_xy);
    // A wire that reorders the nodes keeps the output: [s, k, s2] (s2 the output); k reads s2.
    ScatterGraph wired;
    wired.nodes = {g.nodes[0], g.nodes[1], g.nodes[0]};
    wired.nodes[2].id = "s2";
    GIANT_CHECK(!wire_scatter_nodes(wired, "s2", "k", 0));
    GIANT_CHECK(ids(wired) == (std::vector<std::string>{"s", "s2", "k"}) && wired.output == "s2");
    GIANT_CHECK(wired.nodes[*world::scatter_graph_output(wired)].id == "s2");
    // Deleting the output (the default last, or named) hands it to its first input.
    ScatterGraph cut = g;
    GIANT_CHECK(!remove_scatter_node(cut, "p") && cut.output == "k" && ids(cut) == (std::vector<std::string>{"s", "k"}));
    cut = g;
    cut.output = "k";
    GIANT_CHECK(!remove_scatter_node(cut, "k") && cut.output == "s" && cut.nodes[1].inputs == std::vector<std::string>{"s"});
    // An output reading nothing is not deleted.
    ScatterGraph two;
    two.nodes = {g.nodes[0], g.nodes[0]};
    two.nodes[1].id = "s2";
    two.output = "s";
    GIANT_CHECK(remove_scatter_node(two, "s").value_or("").find("output") != std::string::npos && two.nodes.size() == 2);
    GIANT_CHECK(!remove_scatter_node(two, "s2") && two.output == "s");
}

GIANT_TEST("scatter graph panel: deleting a node reads each node once, and refuses to leave a node short") {
    // merge reads s and k (k reads s): with k gone, merge reads s once.
    ScatterGraph g;
    g.nodes = {ScatterNode{}, ScatterNode{}, ScatterNode{}};
    g.nodes[0].id = "s";
    g.nodes[1].id = "k";
    g.nodes[1].op = ScatterOp::keep;
    g.nodes[1].inputs = {"s"};
    g.nodes[2].id = "m";
    g.nodes[2].op = ScatterOp::merge;
    g.nodes[2].inputs = {"s", "k"};
    ScatterGraph merged = g;
    GIANT_CHECK(!remove_scatter_node(merged, "k") && merged.nodes[1].inputs == std::vector<std::string>{"s"});
    // A keep reading a node that reads nothing would be left reading nothing.
    ScatterGraph lone = g;
    lone.nodes.pop_back();
    GIANT_CHECK(remove_scatter_node(lone, "s").value_or("").find("nothing") != std::string::npos && lone.nodes.size() == 2);
    // A subtract of k from s: with k gone it would take s from s.
    ScatterGraph sub = g;
    sub.nodes[2].op = ScatterOp::subtract;
    sub.nodes[2].inputs = {"k", "s"};
    const ScatterGraph sub_before = sub;
    GIANT_CHECK(remove_scatter_node(sub, "k").value_or("").find("subtract") != std::string::npos && sub == sub_before);
}

GIANT_TEST("scatter brush: renaming the paint node it paints carries it along; it goes off with its panel") {
    ScatterBrushSettings b;
    b.enabled = true;
    b.layer = "rocks";
    b.node = "paint";
    b.hover = DVec3{1.0, 2.0, 3.0};
    rename_brushed_node(b, "trees", "paint", "dabs"); // another layer's
    GIANT_CHECK(b.node == "paint");
    rename_brushed_node(b, "rocks", "other", "dabs");
    GIANT_CHECK(b.node == "paint");
    rename_brushed_node(b, "rocks", "paint", "dabs");
    GIANT_CHECK(b.node == "dabs");
    keep_scatter_brush_with_panel(b, true);
    GIANT_CHECK(b.enabled && b.hover.has_value());
    keep_scatter_brush_with_panel(b, false);
    GIANT_CHECK(!b.enabled && !b.hover.has_value());
}

GIANT_TEST("scatter brush: a stroke keeps its last point, splits where the pointer left the ground, and sends long ones in order") {
    // The last point met is kept at the end, though nearer than half a radius.
    ScatterStroke s;
    s.begin(4.0f);
    GIANT_CHECK(s.add(0.0, 0.0) && !s.add(1.0, 0.0));
    std::vector<world::GroundPoint> end = s.take(0.0, true);
    GIANT_CHECK(end.size() == 2 && end[1].x == 1.0 && !s.drawing());
    // Off the ground mid-drag: the run ends at the last point met; the next is not joined to it.
    s.begin(4.0f);
    GIANT_CHECK(s.add(0.0, 0.0) && s.take(0.0, false).size() == 1);
    GIANT_CHECK(!s.add(1.0, 0.0));
    s.lift();
    GIANT_CHECK(s.lifted() && !s.add(50.0, 0.0)); // (its run is sent first)
    std::vector<world::GroundPoint> run = s.take(0.01, false); // at once, though too soon
    GIANT_CHECK(run.size() == 2 && run[0].x == 0.0 && run[1].x == 1.0 && !s.lifted() && s.drawing());
    GIANT_CHECK(s.add(50.0, 0.0) && s.add(52.0, 0.0));
    std::vector<world::GroundPoint> next = s.take(1.0, true);
    GIANT_CHECK(next.size() == 2 && next[0].x == 50.0 && next[1].x == 52.0);
    // Lifted with nothing waiting: the next run is not joined to what was sent.
    s.begin(4.0f);
    GIANT_CHECK(s.add(0.0, 0.0) && s.take(0.0, false).size() == 1);
    s.lift();
    GIANT_CHECK(!s.lifted() && s.add(30.0, 0.0));
    GIANT_CHECK(s.take(1.0, true).size() == 1);
    // More than a call holds: sent in order, each call led by the last point of the one before.
    s.begin(1.0f);
    for (int k = 0; k < 300; ++k) GIANT_CHECK(s.add(k * 1.0, 0.0));
    std::vector<world::GroundPoint> first = s.take(0.0, true);
    GIANT_CHECK(first.size() == ScatterStroke::k_most_points && s.drawing());
    for (usize k = 0; k < first.size(); ++k) GIANT_CHECK(first[k].x == static_cast<double>(k));
    std::vector<world::GroundPoint> rest = s.take(0.0, true);
    GIANT_CHECK(rest.size() == 1 + 300 - ScatterStroke::k_most_points && !s.drawing());
    for (usize k = 0; k < rest.size(); ++k) GIANT_CHECK(rest[k].x == static_cast<double>(ScatterStroke::k_most_points - 1 + k));
}

GIANT_TEST("scatter graph panel: the preview's cap is met exactly with every cell shown, and reads only the layers it needs") {
    std::vector<std::vector<world::ScatterNodePoint>> cells(4);
    std::vector<usize> counts;
    for (usize k = 0; k < cells.size(); ++k) {
        const usize n = k == 0 ? 30000 : k == 1 ? 3 : k == 2 ? 0 : 500;
        for (usize j = 0; j < n; ++j) cells[k].push_back({static_cast<double>(k), 0.0, static_cast<double>(j), 1.0f});
        counts.push_back(n);
        thin_evenly(cells[k], k_max_preview_points);
    }
    GIANT_CHECK(cells[0].size() == k_max_preview_points);
    const std::vector<world::ScatterNodePoint> thinned = thin_preview_points(cells, counts, k_max_preview_points);
    GIANT_CHECK(thinned.size() == k_max_preview_points);
    usize per[4] = {0, 0, 0, 0};
    for (const world::ScatterNodePoint& p : thinned) ++per[static_cast<usize>(p.x)];
    GIANT_CHECK(per[0] > 0 && per[1] > 0 && per[2] == 0 && per[3] > 0 && per[1] <= 3);
    // A small cap: still one a cell.
    GIANT_CHECK(thin_preview_points(cells, counts, 3).size() == 3);
    usize seen[4] = {0, 0, 0, 0};
    for (const world::ScatterNodePoint& p : thin_preview_points(cells, counts, 3)) ++seen[static_cast<usize>(p.x)];
    GIANT_CHECK(seen[0] == 1 && seen[1] == 1 && seen[3] == 1);
    // Under the cap: all of them.
    GIANT_CHECK(thin_preview_points(std::span(cells).subspan(1), std::span(counts).subspan(1), k_max_preview_points).size() == 503);

    Fixture f;
    rocks(f);
    world::Scene& scene = f.state.scene;
    world::ScatterLayer other = scene.scatter[0];
    other.name = "ferns";
    scene.scatter.insert(scene.scatter.begin(), other);
    other.name = "moss";
    scene.scatter.insert(scene.scatter.begin(), other);
    GIANT_CHECK(preview_layers(scene, "rocks").size() == 1 && preview_layers(scene, "nope").empty());
    ScatterNode avoid;
    avoid.id = "a";
    avoid.op = ScatterOp::avoid_layer;
    avoid.layer = "ferns";
    avoid.inputs = {"p"};
    scene.scatter[2].graph->nodes.push_back(avoid);
    const std::vector<world::ScatterLayer> read = preview_layers(scene, "rocks");
    GIANT_CHECK(read.size() == 2 && read[0].name == "ferns" && read[1].name == "rocks");
}

GIANT_TEST("viewport: points behind the camera or within its near plane fall nowhere; a wide window stretches across") {
    EditorCamera camera;
    camera.position = {0.0, 0.0, 0.0};
    camera.yaw_degrees = 0.0f;
    camera.pitch_degrees = 0.0f;
    const ViewProjector project(camera, 1000.0f, 500.0f, 0.1);
    const auto mid = project({0.0, 0.0, -10.0});
    GIANT_CHECK(mid && std::fabs((*mid)[0] - 500.0f) < 0.01f && std::fabs((*mid)[1] - 250.0f) < 0.01f);
    GIANT_CHECK(!project({0.0, 0.0, 10.0}) && !project({0.0, 0.0, -0.05}) && project({0.0, 0.0, -0.2}));
    // The top edge at the lens's half angle up; the right edge twice as far across (2:1).
    const double t = std::tan(camera.vertical_fov_degrees * 0.5 * 3.14159265358979 / 180.0);
    const auto top = project({0.0, t * 10.0, -10.0});
    const auto right = project({2.0 * t * 10.0, 0.0, -10.0});
    GIANT_CHECK(top && std::fabs((*top)[1]) < 0.05f && std::fabs((*top)[0] - 500.0f) < 0.05f);
    GIANT_CHECK(right && std::fabs((*right)[0] - 1000.0f) < 0.05f);
    // And camera_ray through each place points back at it.
    for (const auto& [x, y] : {std::pair{900.0f, 100.0f}, std::pair{50.0f, 450.0f}}) {
        const Vec3 d = camera_ray(camera, x, y, 1000.0f, 500.0f);
        const auto back = project({d.x * 20.0, d.y * 20.0, d.z * 20.0});
        GIANT_CHECK(back && std::fabs((*back)[0] - x) < 0.05f && std::fabs((*back)[1] - y) < 0.05f);
    }
}

GIANT_TEST("show_scatter_graph: names are checked, the request and the brush set, the view reported headless") {
    Fixture f;
    register_layout_commands(f.commands, f.state);
    PanelSpec panel;
    panel.name = "Scatter graph";
    panel.open = false;
    GIANT_CHECK(f.state.layout.add_panel(std::move(panel)));
    rocks(f);
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "lib"}, {"graph", {{"nodes", {{{"id", "in"}, {"op", "input"}, {"index", 0}}}}}}}).ok);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "grass"}, {"dense", true}, {"items", {{{"shape", "cube"}}}}}).ok);

    // With no arguments: nothing changes, the view is reported.
    const ai::CommandResult empty = f.run("show_scatter_graph");
    GIANT_CHECK(empty.ok && !empty.value["open"].get<bool>() && empty.value["layer"] == "" && empty.value["preview"].is_null());
    GIANT_CHECK(f.state.scatter_graph_view.serial == 0);

    // Refused: nothing taken.
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "nope"}}).ok);
    GIANT_CHECK(!f.run("show_scatter_graph", {{"subgraph", "nope"}}).ok);
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"subgraph", "lib"}}).ok);
    GIANT_CHECK(!f.run("show_scatter_graph", {{"node", "s"}}).ok); // no target yet
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"node", "nope"}}).ok);
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"brush", {{"mode", "smudge"}}}}).ok);
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"brush", {{"node", "s"}}}}).ok); // not a paint node
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"brush", {{"layer", "grass"}, {"mode", "paint"}}}}).ok); // dense: not painted
    GIANT_CHECK(!f.run("show_scatter_graph", {{"layer", "rocks"}, {"brush", {{"radius", 0.0}}}}).ok);
    GIANT_CHECK(f.state.scatter_graph_view.serial == 0 && !f.state.layout.find("Scatter graph")->open);
    GIANT_CHECK(!f.state.scatter_brush.enabled && f.state.scatter_brush.layer.empty());

    // A layer and its node: asked for, the panel opened.
    const ai::CommandResult shown = f.run("show_scatter_graph", {{"layer", "rocks"}, {"node", "k"}});
    GIANT_CHECK(shown.ok && shown.value["layer"] == "rocks" && shown.value["node"] == "k" && shown.value["open"].get<bool>());
    GIANT_CHECK(!shown.value["taken"].get<bool>()); // (no panel drew it)
    const ScatterGraphView& view = f.state.scatter_graph_view;
    GIANT_CHECK(view.serial == 1 && !view.asked.library && view.asked.name == "rocks" && view.asked.node == "k");
    GIANT_CHECK(f.state.layout.find("Scatter graph")->open);

    // The node alone: in the layer shown. The brush: on, for the layer shown, its circle put down.
    f.state.brush.enabled = true;
    const ai::CommandResult brushed =
        f.run("show_scatter_graph", {{"node", "p"}, {"brush", {{"enabled", true}, {"mode", "restore"}, {"radius", 6.5}, {"ring_at", {10.0, 20.0}}}}});
    GIANT_CHECK(brushed.ok && brushed.value["layer"] == "rocks" && brushed.value["node"] == "p");
    const ScatterBrushSettings& b = f.state.scatter_brush;
    GIANT_CHECK(b.enabled && b.mode == "restore" && b.radius == 6.5f && b.layer == "rocks" && !f.state.brush.enabled);
    GIANT_CHECK(b.ring_at && b.ring_at->x == 10.0 && b.ring_at->z == 20.0 && std::fabs(b.ring_at->y - 1.0) < 0.01);
    GIANT_CHECK(brushed.value["brush"]["ring_at"] == Json::array({10.0, 20.0}) && brushed.value["brush"]["enabled"].get<bool>());
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"ring_at", nullptr}}}}).ok && !f.state.scatter_brush.ring_at);

    // A graph of the library; the node cleared.
    const ai::CommandResult library = f.run("show_scatter_graph", {{"subgraph", "lib"}, {"node", "in"}});
    GIANT_CHECK(library.ok && library.value["subgraph"] == "lib" && view.asked.library && view.asked.node == "in");
    GIANT_CHECK(f.run("show_scatter_graph", {{"node", ""}}).ok && view.asked.node.empty() && view.asked.name == "lib");

    // What a panel writes back is what is reported once it took the request.
    f.state.scatter_graph_view.taken = view.serial;
    f.state.scatter_graph_view.shown = {false, "rocks", "s"};
    f.state.scatter_graph_view.preview.serial = 3;
    f.state.scatter_graph_view.preview.layer = "rocks";
    f.state.scatter_graph_view.preview.node = "s";
    f.state.scatter_graph_view.preview.points = 42;
    f.state.scatter_graph_view.preview.counts = {{"s", 40}, {"k", 20}};
    const ai::CommandResult read = f.run("show_scatter_graph");
    GIANT_CHECK(read.ok && read.value["taken"].get<bool>() && read.value["layer"] == "rocks" && read.value["node"] == "s");
    GIANT_CHECK(read.value["preview"]["points"] == 42 && read.value["preview"]["counts"]["k"] == 20 && !read.value["preview"]["cut"].get<bool>());
}

GIANT_TEST("show_scatter_graph: another layer brushed drops the paint node; a target removed since is refused plainly") {
    Fixture f;
    register_layout_commands(f.commands, f.state);
    PanelSpec panel;
    panel.name = "Scatter graph";
    GIANT_CHECK(f.state.layout.add_panel(std::move(panel)));
    rocks(f);
    const Json painted = {{"nodes", {{{"id", "d"}, {"op", "paint"}, {"spacing", 1}}}}};
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "ferns"}, {"items", {{{"shape", "cube"}}}}, {"graph", painted}}).ok);
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "lib"}, {"graph", {{"nodes", {{{"id", "in"}, {"op", "input"}, {"index", 0}}}}}}}).ok);

    // The ferns' paint node picked; the brush moved to the rocks (shown) without one: it is dropped.
    GIANT_CHECK(f.run("show_scatter_graph", {{"layer", "ferns"}, {"brush", {{"mode", "paint"}, {"node", "d"}}}}).ok);
    GIANT_CHECK(f.state.scatter_brush.layer == "ferns" && f.state.scatter_brush.node == "d");
    GIANT_CHECK(f.run("show_scatter_graph", {{"layer", "ferns"}, {"brush", {{"radius", 3.0}}}}).ok);
    GIANT_CHECK(f.state.scatter_brush.node == "d"); // (the same layer: kept)
    GIANT_CHECK(f.run("show_scatter_graph", {{"layer", "rocks"}, {"brush", {{"radius", 4.0}}}}).ok);
    GIANT_CHECK(f.state.scatter_brush.layer == "rocks" && f.state.scatter_brush.node.empty());
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"layer", "ferns"}, {"node", "d"}}}}).ok);
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"layer", "rocks"}}}}).ok && f.state.scatter_brush.node.empty());

    // The layer shown removed since: a node or a brush for it refused, saying so.
    GIANT_CHECK(f.run("show_scatter_graph", {{"layer", "ferns"}}).ok);
    f.state.scatter_brush = {};
    GIANT_CHECK(f.run("remove_scatter_layer", {{"name", "ferns"}}).ok);
    const u64 serial = f.state.scatter_graph_view.serial;
    const ai::CommandResult node = f.run("show_scatter_graph", {{"node", "d"}});
    GIANT_CHECK(!node.ok && node.error.find("ferns shown before is gone") != std::string::npos);
    const ai::CommandResult brush = f.run("show_scatter_graph", {{"brush", {{"enabled", true}}}});
    GIANT_CHECK(!brush.ok && brush.error.find("ferns shown before is gone") != std::string::npos);
    GIANT_CHECK(f.state.scatter_graph_view.serial == serial && !f.state.scatter_brush.enabled);
    GIANT_CHECK(f.run("show_scatter_graph", {{"layer", "rocks"}, {"node", "k"}}).ok); // (another given: fine)

    // A library graph removed since, likewise.
    GIANT_CHECK(f.run("show_scatter_graph", {{"subgraph", "lib"}}).ok);
    GIANT_CHECK(f.run("set_scatter_subgraph", {{"name", "lib"}, {"graph", nullptr}}).ok);
    const ai::CommandResult lib = f.run("show_scatter_graph", {{"node", "in"}});
    GIANT_CHECK(!lib.ok && lib.error.find("library graph lib shown before is gone") != std::string::npos);
}

GIANT_TEST("scatter graph panel: the preview's markers grow with the UI font and the screen") {
    GIANT_CHECK(preview_mark_scale(13.0f, 1080.0f) == 1.0f);
    GIANT_CHECK(preview_mark_scale(8.0f, 600.0f) == 1.0f); // never under 1
    // A 4K screen (3840x2054) at UI scale 1 (16 px): by the screen's height; at UI scale 2: by the font.
    GIANT_CHECK(std::abs(preview_mark_scale(16.0f, 2054.0f) - 2054.0f / 1080.0f) < 1e-5f);
    GIANT_CHECK(std::abs(preview_mark_scale(32.0f, 2054.0f) - 32.0f / 13.0f) < 1e-5f);
    GIANT_CHECK(preview_mark_scale(1e9f, 1e9f) == 8.0f);
    GIANT_CHECK(preview_mark_scale(std::nanf(""), std::numeric_limits<float>::infinity()) == 1.0f);
}

GIANT_TEST("show_scatter_graph: a dense layer is shown and brushed to erase, never painted") {
    Fixture f;
    register_layout_commands(f.commands, f.state);
    PanelSpec panel;
    panel.name = "Scatter graph";
    GIANT_CHECK(f.state.layout.add_panel(std::move(panel)));
    rocks(f);
    GIANT_CHECK(f.run("add_scatter_layer", {{"name", "grass"}, {"dense", true}, {"items", {{{"shape", "cube"}}}}}).ok);
    // Shown (no graph: its own rules), brushed with the brush's mode left as it was (erase).
    const ai::CommandResult shown = f.run("show_scatter_graph", {{"layer", "grass"}, {"brush", {{"enabled", true}}}});
    GIANT_CHECK(shown.ok && shown.value["layer"] == "grass");
    GIANT_CHECK(f.state.scatter_brush.enabled && f.state.scatter_brush.layer == "grass" && f.state.scatter_brush.mode == "erase");
    // Paint asked for: refused; restore taken.
    GIANT_CHECK(!f.run("show_scatter_graph", {{"brush", {{"mode", "paint"}}}}).ok);
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"mode", "restore"}}}}).ok && f.state.scatter_brush.mode == "restore");
    // Paint picked on the rocks, then the grass brushed: it turns to erase.
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"layer", "rocks"}, {"mode", "paint"}}}}).ok);
    GIANT_CHECK(f.run("show_scatter_graph", {{"brush", {{"layer", "grass"}}}}).ok && f.state.scatter_brush.mode == "erase");
    // The stroke itself: erase and restore on the dense layer, paint refused.
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "grass"}, {"mode", "erase"}, {"points", {{10, 10}, {20, 10}}}, {"radius", 2}}).ok);
    GIANT_CHECK(!f.state.scene.scatter.back().erase.empty());
    GIANT_CHECK(!f.run("brush_scatter", {{"layer", "grass"}, {"mode", "paint"}, {"points", {{10, 10}}}}).ok);
    GIANT_CHECK(f.run("brush_scatter", {{"layer", "grass"}, {"mode", "restore"}, {"points", {{10, 10}, {20, 10}}}, {"radius", 3}}).ok);
    GIANT_CHECK(f.state.scene.scatter.back().erase.empty());
}
