// The Scatter panel: the scene's scatter layers with their main settings, and in
// each the list of what it places (its items: how often, how big, how they lean,
// a plant's wind, a tree that can fall). A model, tree or plant dragged from the
// Assets panel onto a layer becomes an item of it, onto the rest of the panel a
// layer of its own (scatter_asset: its settings worked out from the file). Every
// edit is a command (set_scatter_layer, set_scatter_item, scatter_asset,
// remove_scatter_layer), so it is undoable and the AI sees it. A layer's graph
// and the brush are on the Scatter graph panel.
#pragma once

#include "../editor_commands.h"
#include "scatter_graph_panel.h"

#include "giant/ai/commands.h"

#include <array>
#include <string>
#include <vector>

namespace giant::editor {

class ScatterPanel {
public:
    // `graph`: the Scatter graph panel, for "Edit graph" and the brush.
    ScatterPanel(ai::CommandRegistry& commands, EditorState& state, ScatterGraphPanel& graph)
        : m_commands(commands), m_state(state), m_graph(graph) {}

    static constexpr const char* k_name = "Scatter";

    void draw(); // the panel's contents

private:
    // Every command is run at the end of draw, so the layers drawn this frame stay as they are while drawn.
    void run(const char* command, ai::Json args, u64 merge_group = 0);
    u64 edit_group() const;
    void draw_layer(const world::ScatterLayer& layer);
    void draw_rules(const world::ScatterLayer& layer);
    void draw_items(const world::ScatterLayer& layer);
    void draw_item(const world::ScatterLayer& layer, usize index);
    // The popup of what to strew: the asset picked in the Assets panel, a kit of the scene, a file's path.
    // `layer`: "" for a layer of its own.
    void draw_add_popup(const std::string& layer);
    // Takes an asset dragged onto the last item (`whole`: onto the panel) into `layer` ("": one of its own).
    void drop_target(const std::string& layer, bool whole);

    ai::CommandRegistry& m_commands;
    EditorState& m_state;
    ScatterGraphPanel& m_graph;
    std::string m_error; // why the last edit was refused
    u32 m_epoch = 1;     // bumped whenever no widget is held (edit_group)
    std::array<char, 1024> m_path{};
    struct Queued {
        std::string command;
        ai::Json args;
        u64 merge_group = 0;
    };
    std::vector<Queued> m_queued;
};

} // namespace giant::editor
