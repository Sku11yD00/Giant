// The Scatter graph panel: a layer's graph (or a graph of the scene's library)
// as boxes wired on a canvas that pans (drag the background, or the middle
// button) and zooms (the wheel). Drag from a node's output pin to another's
// input pin to wire them; click a node to edit its fields at the side; right
// click for the add-node menu (every op) or a node's own (set as output,
// delete). Every edit is a command (set_scatter_layer graph,
// set_scatter_subgraph, add_scatter_biome, brush_scatter), so it is undoable
// and the AI sees it; what a command refuses is shown above the canvas. While
// a node is picked, its points in the cells round the camera are drawn in the
// viewport (ScatterPreview, worked out on a worker), and each box shows its
// count. The scatter brush's settings are here too (scatter_brush_tool.h).
// The logic is in scatter_graph_edit.h, scatter_preview.h and
// scatter_brush_tool.h; this file only draws.
#pragma once

#include "../editor_commands.h"
#include "../scatter_preview.h"

#include "giant/ai/commands.h"

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class ScatterGraphPanel {
public:
    ScatterGraphPanel(ai::CommandRegistry& commands, EditorState& state) : m_commands(commands), m_state(state) {}

    static constexpr const char* k_name = "Scatter graph";

    void draw(); // the panel's contents
    // Each frame the panel is open but not shown (a tab behind another): the brush goes off after a
    // few such frames (keep_scatter_brush_with_panel), so none is left on with nothing showing it.
    void hidden();
    // Each frame, over the viewport: the brush's circle, and the picked node's points while the
    // panel is open. The brush goes off while the panel is closed.
    void draw_overlay(bool panel_open);
    // Each draw it takes show_scatter_graph's request (EditorState::scatter_graph_view: a target and
    // a node) and writes back what it shows and the preview's last result.
    // Shows layer `name`'s graph (the Scatter panel's "Edit graph").
    void show_layer(const std::string& name);
    // Turns the brush on for layer `name` (the Scatter panel's "Brush"; the caller opens the panel).
    void brush_layer(const std::string& name);

private:
    struct Target {
        bool library = false;
        std::string name;
        bool operator==(const Target&) const = default;
    };
    const world::ScatterGraph* graph() const; // the target's (none: it has none)
    // Every command is run at the end of draw (run_queued), so the graph drawn this frame stays as
    // it is while it is drawn (no copy of it each frame). `then`: after it was done.
    // Sends `graph` as the target's (and the reason kept to show when refused).
    void send(const world::ScatterGraph& graph, u64 merge_group = 0, std::function<void()> then = {});
    void run(const char* command, ai::Json args, u64 merge_group = 0, std::function<void()> then = {});
    void run_queued();
    // The inspector's values are edited on a copy of the node while a widget is held, sent at most
    // every k_send_seconds and when let go (one undo step a drag).
    void send_draft(const world::ScatterGraph& graph);
    static constexpr double k_send_seconds = 0.1;
    u64 edit_group() const;
    // The layer whose placing shows the target's nodes, and what their ids are prefixed with there
    // (a library graph's: inside the first layer running it, "<call>/"). None: no layer runs it.
    std::optional<std::pair<std::string, std::string>> preview_place() const;

    // show_scatter_graph's request (EditorState::scatter_graph_view) taken in at the start of a draw,
    // and what is shown and the preview's last result written back at its end.
    void take_request();
    void report();
    void draw_contents();
    void draw_target_picker();
    void draw_canvas(const world::ScatterGraph& graph, float width);
    void draw_inspector(const world::ScatterGraph& graph);
    void draw_biome_popup();
    void draw_brush();

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    Target m_target;
    bool m_show_tab = false; // select the target's tab at the next draw (show_layer)
    std::string m_selected;   // the node picked (its id as written)
    std::string m_error;      // why the last edit was refused
    u32 m_epoch = 1;          // bumped whenever no widget is held (edit_group)
    // The canvas: pan (points) and zoom, a node being dragged and how far, a wire being drawn.
    std::array<float, 2> m_pan{40.0f, 40.0f};
    float m_zoom = 1.0f;
    std::string m_dragging;
    std::array<float, 2> m_drag{0.0f, 0.0f};
    bool m_panning = false;
    std::string m_wire_from; // from this node's output
    std::string m_wire_to;   // or from this node's input `m_wire_slot` (drawn back to an output)
    usize m_wire_slot = 0;
    std::array<float, 2> m_menu_at{0.0f, 0.0f}; // where the add-node menu puts the node (canvas)
    std::string m_menu_node;                    // the node a node menu is for
    std::array<char, 129> m_rename{};
    std::string m_rename_of;
    std::array<char, 129> m_new_graph{};
    std::array<char, 129> m_match{};
    std::string m_match_of;
    // add_scatter_biome's form: the preset, a prefix, a seed and each role's item ("shape:cube",
    // "kit:<name>", "mesh:<path>"; empty: none).
    int m_biome = 0;
    std::array<char, 65> m_biome_prefix{};
    int m_biome_seed = 1;
    std::map<std::string, std::string> m_biome_items;
    std::string m_biome_error;

    struct Queued {
        std::string command;
        ai::Json args;
        u64 merge_group = 0;
        std::function<void()> then;
    };
    std::vector<Queued> m_queued;
    std::optional<world::ScatterNode> m_draft; // the picked node as its widgets have it now
    bool m_draft_waiting = false;              // edited since last sent
    u64 m_draft_group = 0;
    Target m_draft_of;
    double m_draft_sent_at = -1.0;
    u32 m_hidden_frames = 0;
    // show_scatter_graph's request waited for while hidden (its serial), and for how many frames.
    u64 m_waited_for = 0;
    u32 m_waited_frames = 0;
    static constexpr u32 k_request_wait_frames = 40;

    ScatterPreview m_preview;
    // The preview's points as drawn (screen points and colour), kept while the camera, the window
    // and the result stay as they were; at most k_most_markers of them.
    struct Marker {
        float x, y;
        u32 colour;
    };
    struct MarkerKey {
        DVec3 camera{};
        float yaw = 0.0f, pitch = 0.0f, fov = 0.0f, width = 0.0f, height = 0.0f;
        u64 serial = 0;
        bool operator==(const MarkerKey&) const = default;
    };
    static constexpr usize k_most_markers = 8192;
    std::optional<MarkerKey> m_markers_for;
    std::vector<Marker> m_markers;
};

} // namespace giant::editor
