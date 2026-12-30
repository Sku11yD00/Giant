// The editor window's panels and layouts as commands (editor_layout.h), so
// the AI can open what it wants the person to look at, and what the Scatter
// graph panel shows (show_scatter_graph: ScatterGraphView). View state, like
// the camera: not undoable.
#include "editor_commands.h"
#include "ui/theme.h"

#include "giant/core/assert.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/terrain.h"

#include <optional>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "layout command could not be registered");
}

constexpr const char* k_scatter_graph_panel = "Scatter graph"; // (ScatterGraphPanel::k_name: the UI's)

const world::ScatterLayer* find_layer(const world::Scene& scene, const std::string& name) {
    for (const world::ScatterLayer& l : scene.scatter) {
        if (l.name == name) return &l;
    }
    return nullptr;
}

// The graph of a target (none: no such layer or graph, or a layer placed by its own rules).
const world::ScatterGraph* target_graph(const world::Scene& scene, bool library, const std::string& name) {
    if (library) {
        for (const world::ScatterSubgraph& g : scene.scatter_graphs) {
            if (g.name == name) return &g.graph;
        }
        return nullptr;
    }
    const world::ScatterLayer* l = find_layer(scene, name);
    return l != nullptr && l->graph ? &*l->graph : nullptr;
}

// What show_scatter_graph reports: the panel's view, the brush and the preview's last result.
Json scatter_graph_view_json(const EditorState& state) {
    const ScatterGraphView& v = state.scatter_graph_view;
    const ScatterGraphView::Target& now = v.now();
    const PanelSpec* panel = state.layout.find(k_scatter_graph_panel);
    Json out = {{"open", panel != nullptr && panel->open}, {"taken", v.taken == v.serial}, {"node", now.node}};
    out[now.library ? "subgraph" : "layer"] = now.name;
    const ScatterBrushSettings& b = state.scatter_brush;
    out["brush"] = {{"enabled", b.enabled}, {"mode", b.mode}, {"radius", b.radius}, {"layer", b.layer}, {"node", b.node},
                    {"ring_at", b.ring_at ? Json::array({b.ring_at->x, b.ring_at->z}) : Json(nullptr)}};
    if (!b.error.empty()) out["brush"]["error"] = b.error;
    const ScatterGraphView::Preview& p = v.preview;
    if (p.serial == 0) {
        out["preview"] = nullptr;
    } else {
        Json counts = Json::object();
        for (const auto& [id, n] : p.counts) counts[id] = n;
        out["preview"] = {{"layer", p.layer}, {"node", p.node},          {"points", p.points}, {"cut", p.cut},
                          {"building", p.building}, {"serial", p.serial}, {"counts", std::move(counts)}};
    }
    return out;
}

// show_scatter_graph's arguments made real, every one checked before any is taken.
CommandResult show_scatter_graph(const Json& args, EditorState& state) {
    if (args.empty()) return CommandResult::success(scatter_graph_view_json(state));
    const world::Scene& scene = state.scene;
    ScatterGraphView& view = state.scatter_graph_view;
    if (args.contains("layer") && args.contains("subgraph")) return CommandResult::failure("give a layer or a subgraph, not both");
    ScatterGraphView::Target target = view.now();
    // The target shown before (no layer or subgraph given) may have been removed since: refused where it is used.
    const bool from_before = !args.contains("layer") && !args.contains("subgraph");
    const auto gone = [&]() -> std::optional<std::string> {
        if (!from_before || target.name.empty()) return std::nullopt;
        const bool there = target.library ? target_graph(scene, true, target.name) != nullptr : find_layer(scene, target.name) != nullptr;
        if (there) return std::nullopt;
        return std::string(target.library ? "the library graph " : "the layer ") + target.name +
               " shown before is gone (removed since): give a layer or a subgraph";
    };
    if (args.contains("layer")) {
        const std::string name = args["layer"].get<std::string>();
        const world::ScatterLayer* l = find_layer(scene, name);
        if (l == nullptr) return CommandResult::failure("no scatter layer named " + name + " (get_scatter lists them)");
        target = {false, name, {}};
    } else if (args.contains("subgraph")) {
        const std::string name = args["subgraph"].get<std::string>();
        if (target_graph(scene, true, name) == nullptr) {
            return CommandResult::failure("no graph named " + name + " in the scene's library (set_scatter_subgraph adds one)");
        }
        target = {true, name, {}};
    }
    if (args.contains("node")) {
        const std::string node = args["node"].get<std::string>();
        if (!node.empty()) {
            if (target.name.empty()) return CommandResult::failure("node needs a layer or a subgraph to be in");
            if (const auto why = gone()) return CommandResult::failure(*why);
            const world::ScatterGraph* g = target_graph(scene, target.library, target.name);
            if (g == nullptr) return CommandResult::failure("layer " + target.name + " is placed by its own rules: it has no nodes");
            const bool there = std::any_of(g->nodes.begin(), g->nodes.end(), [&](const world::ScatterNode& n) { return n.id == node; });
            if (!there) return CommandResult::failure("no node " + node + " in " + target.name + " (inspect_scatter_graph lists them)");
        }
        target.node = node;
    }
    // A target and its node must still be there (one shown before may have gone since).
    if (!target.name.empty() && !target.node.empty()) {
        const world::ScatterGraph* g = target_graph(scene, target.library, target.name);
        if (g == nullptr || std::none_of(g->nodes.begin(), g->nodes.end(), [&](const world::ScatterNode& n) { return n.id == target.node; })) {
            target.node.clear();
        }
    }
    ScatterBrushSettings brush = state.scatter_brush;
    if (args.contains("brush")) {
        const Json& b = args["brush"];
        const std::string layer_before = brush.layer;
        if (b.contains("layer")) {
            brush.layer = b["layer"].get<std::string>();
        } else if (args.contains("layer")) {
            brush.layer = target.name; // (the layer shown: the one brushed)
        } else if (brush.layer.empty() && !target.library && !target.name.empty()) {
            if (const auto why = gone()) return CommandResult::failure("brush: " + *why);
            brush.layer = target.name;
        }
        if (brush.layer != layer_before && !b.contains("node")) brush.node.clear(); // (another layer's paint node)
        if (!brush.layer.empty()) {
            const world::ScatterLayer* l = find_layer(scene, brush.layer);
            if (l == nullptr) return CommandResult::failure("brush: no scatter layer named " + brush.layer);
        }
        if (b.contains("mode")) brush.mode = b["mode"].get<std::string>();
        if (const world::ScatterLayer* l = find_layer(scene, brush.layer); l != nullptr && l->dense && brush.mode == "paint") {
            if (b.contains("mode")) return CommandResult::failure("brush: layer " + brush.layer + " is dense: it is erased, not painted");
            brush.mode = "erase"; // (a dense layer picked with the paint brush on)
        }
        if (b.contains("radius")) brush.radius = b["radius"].get<float>();
        if (b.contains("node")) {
            brush.node = b["node"].get<std::string>();
            if (!brush.node.empty()) {
                const world::ScatterLayer* l = find_layer(scene, brush.layer);
                const bool paint = l != nullptr && l->graph &&
                                   std::any_of(l->graph->nodes.begin(), l->graph->nodes.end(), [&](const world::ScatterNode& n) {
                                       return n.id == brush.node && n.op == world::ScatterOp::paint;
                                   });
                if (!paint) return CommandResult::failure("brush: no paint node " + brush.node + " in layer " + brush.layer);
            }
        }
        if (b.contains("enabled")) {
            brush.enabled = b["enabled"].get<bool>();
            if (brush.enabled && brush.layer.empty()) return CommandResult::failure("brush: no layer to brush (give one)");
        }
        if (b.contains("ring_at")) {
            if (b["ring_at"].is_null()) {
                brush.ring_at.reset();
            } else {
                const double x = b["ring_at"][0].get<double>(), z = b["ring_at"][1].get<double>();
                brush.ring_at = DVec3{x, scene.terrain.height_at(x, z).value_or(0.0), z};
            }
        }
        if (brush.enabled) brush.error.clear();
    }
    // Taken: the panel opened, and asked to show the target (from its next draw).
    if (brush.enabled && !state.scatter_brush.enabled) {
        state.brush.enabled = false; // (one tool has the mouse)
        state.path_draw.enabled = false;
    }
    state.scatter_brush = std::move(brush);
    view.asked = std::move(target);
    ++view.serial;
    (void)state.layout.set_open(k_scatter_graph_panel, true);
    return CommandResult::success(scatter_graph_view_json(state));
}

} // namespace

void register_layout_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"show_scatter_graph",
         "Opens the Scatter graph panel on a layer's graph (layer) or one of the scene's library (subgraph), picks a "
         "node (node; \"\" none) so its points round the camera are shown live in the viewport, and sets the scatter "
         "brush (brush: on or off, mode, radius in metres, the layer brushed (default: the one shown), the paint node, "
         "and ring_at [x, z] to draw its circle there while the pointer is not over the viewport, null: not; turning the "
         "brush on or off in the panels clears it; a dense layer is erased or restored, not painted: brushing one "
         "with paint picked turns it to erase). Fields "
         "left out stay as they are. With no arguments it changes nothing and reports: what the panel shows (taken: "
         "the panel has drawn the last request), the brush, and the live preview's last result (the layer and node "
         "as placed, points: shown over all 9 cells round the camera, cut: more there than shown, counts: each node's "
         "points in the middle cell, the camera's, as the node boxes show them). "
         "View state: not undoable. Nothing changes if any argument is refused.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"layer": {"type": "string", "minLength": 1, "maxLength": 128},
                            "subgraph": {"type": "string", "minLength": 1, "maxLength": 128},
                            "node": {"type": "string", "maxLength": 128},
                            "brush": {"type": "object", "additionalProperties": false,
                                      "properties": {"enabled": {"type": "boolean"},
                                                     "mode": {"enum": ["erase", "paint", "restore"]},
                                                     "radius": {"type": "number", "minimum": 0.1, "maximum": 256},
                                                     "layer": {"type": "string", "minLength": 1, "maxLength": 128},
                                                     "node": {"type": "string", "maxLength": 128},
                                                     "ring_at": {"type": ["array", "null"], "minItems": 2, "maxItems": 2,
                                                                 "items": {"type": "number", "minimum": -1e9, "maximum": 1e9}}}}}})"),
         false,
         [&state](const Json& args, CommandContext&) { return show_scatter_graph(args, state); }});

    add(registry,
        {"list_panels",
         "The editor window's panels (name, Window-menu group, what each is for, open or not, where it docks), the "
         "layouts to pick from (set_editor_layout) and the one picked, what the toolbar's Add menu places (each a "
         "create_entity's arguments), the UI's size (ui_scale: 0 is automatic), and what drawing each panel costs a frame "
         "(`ui_ms` on each, and `ui_ms` by name with the bars' and the viewport overlays' own: smoothed over some 20 frames; "
         "a closed panel keeps its last; one behind another tab costs about nothing; Find anything and the asset drawer "
         "are under \"(find anything)\").",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(state.layout.to_json()); }});

    add(registry,
        {"list_details_cards",
         "The Details panel's cards: the built-in ones (Transform, Shape, Look, Light, Physics, Effect, Hair) and those "
         "other parts of the editor added (title, what it is for, its settings' names, order). With `id`, only the "
         "added cards that thing shows. Each card's controls run commands (set_entity and others), so anything "
         "a card does can be done by those commands.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"id": {"type": "integer", "minimum": 1}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             const world::Entity* e = nullptr;
             if (args.contains("id")) {
                 e = state.scene.find(args["id"].get<world::EntityId>());
                 if (e == nullptr) return CommandResult::failure("no thing with id " + std::to_string(args["id"].get<u64>()));
             }
             return CommandResult::success(state.details_cards.to_json(e));
         }});

    add(registry,
        {"show_panel",
         "Opens (or with open false, closes) one of the editor's panels by name (list_panels names them), its tab brought "
         "to the front of its place. View state: "
         "not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["name"],
             "properties": {"name": {"type": "string", "minLength": 1, "maxLength": 128},
                            "open": {"type": "boolean", "description": "Default true."}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             const std::string name = args["name"].get<std::string>();
             const bool open = args.value("open", true);
             if (!(open ? state.layout.show(name) : state.layout.set_open(name, false))) {
                 return CommandResult::failure("no panel named " + name + " (list_panels)");
             }
             return CommandResult::success({{"name", name}, {"open", args.value("open", true)}});
         }});

    add(registry,
        {"find_setting",
         "Sets the Details panel's \"Find a setting\" box to `text` (part of a setting's or a card's name: only the cards "
         "holding it stay, so a card far down the panel comes into view; empty: every card again) and brings the panel "
         "to the front. View state: not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["text"],
             "properties": {"text": {"type": "string", "maxLength": 63}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             if (!state.layout.show("Details")) return CommandResult::failure("there is no Details panel here");
             state.find_setting = args["text"].get<std::string>();
             return CommandResult::success({{"text", *state.find_setting}});
         }});

    add(registry,
        {"show_command",
         "Opens the Commands panel on one command's form (`name`): its arguments as controls, a Run button and its answer. "
         "View state: not undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["name"],
             "properties": {"name": {"type": "string", "minLength": 1, "maxLength": 64}}})"),
         false,
         [&state, &registry](const Json& args, CommandContext&) {
             const std::string name = args["name"].get<std::string>();
             if (registry.find(name) == nullptr) return CommandResult::failure("no command named " + name);
             if (!state.layout.show("Commands")) return CommandResult::failure("there is no Commands panel here");
             state.command_form = name;
             return CommandResult::success({{"name", name}});
         }});

    add(registry,
        {"set_editor_layout",
         "Picks a layout of the editor's panels (preset: list_panels names them; the panels it shows open, the rest "
         "close, and they dock in their places) and how big the UI is drawn (ui_scale 0.5 to 3; 0 is automatic, by the "
         "window's height and the system's display scaling). redock true docks the open panels in their places again, as they are. View state, kept "
         "between runs: not undoable. Nothing changes if any argument is refused.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"preset": {"type": "string", "minLength": 1, "maxLength": 128},
                            "ui_scale": {"type": "number", "minimum": 0, "maximum": 3},
                            "redock": {"type": "boolean"}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             EditorLayout& layout = state.layout;
             // Every argument checked before any is taken.
             if (args.contains("preset")) {
                 const std::string name = args["preset"].get<std::string>();
                 bool known = false;
                 for (const LayoutPreset& p : layout.presets()) known = known || p.name == name;
                 if (!known) return CommandResult::failure("no layout named " + name + " (list_panels)");
             }
             const float before = layout.ui_scale_setting();
             if (args.contains("ui_scale") && !layout.set_ui_scale_setting(args["ui_scale"].get<float>())) {
                 return CommandResult::failure("ui_scale is 0 (automatic) or 0.5 to 3");
             }
             if (args.contains("preset") && !layout.apply_preset(args["preset"].get<std::string>())) {
                 (void)layout.set_ui_scale_setting(before); // (checked above: not reached)
                 return CommandResult::failure("no such layout");
             }
             if (args.value("redock", false)) layout.request_dock(layout.preset());
             return CommandResult::success({{"preset", state.layout.preset()}, {"ui_scale", state.layout.ui_scale_setting()}});
         }});

    add(registry,
        {"set_editor_theme",
         "The editor's look: theme (Dark, Midnight or Light), accent (a colour as \"#rrggbb\": what is picked, held or "
         "chosen; the View menu offers Blue #4d8dff, Violet #8b6cff, Teal #2fb38a, Orange #f08a3c, Rose #e8578a and Gold "
         "#d9a520) and density (comfortable or compact: compact trims padding, never text). Fields left out stay as they "
         "are; with none it changes nothing and reports the look. View state, kept between runs: not undoable. Nothing "
         "changes if any argument is refused.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"theme": {"enum": ["Dark", "Midnight", "Light"]},
                            "accent": {"type": "string", "pattern": "^#?[0-9a-fA-F]{6}$"},
                            "density": {"enum": ["comfortable", "compact"]}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             ThemeSettings theme = state.layout.theme();
             if (args.contains("theme")) theme.theme = args["theme"].get<std::string>();
             if (args.contains("accent")) {
                 const std::optional<Rgb> rgb = parse_hex(args["accent"].get<std::string>());
                 if (!rgb) return CommandResult::failure("accent is a colour as #rrggbb");
                 theme.accent = *rgb;
             }
             if (args.contains("density")) {
                 const std::optional<Density> d = density_from(args["density"].get<std::string>());
                 if (!d) return CommandResult::failure("density is comfortable or compact");
                 theme.density = *d;
             }
             if (!state.layout.set_theme(theme)) return CommandResult::failure("theme is Dark, Midnight or Light");
             const ThemeSettings& now = state.layout.theme();
             return CommandResult::success({{"theme", now.theme}, {"accent", to_hex(now.accent)}, {"density", density_name(now.density)}});
         }});
}

} // namespace giant::editor
