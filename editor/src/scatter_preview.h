// The Scatter graph panel's live preview: the points one node of a layer's
// graph hands on in the 3x3 cells round the camera, worked out on a worker
// (never in the frame) from copies of the layer, the layers it reads and the
// ground there, and kept until the graph, the ground, the node or the
// camera's cell changes (started again at most 10 times a second while a
// value is being dragged).
// With them, each node's count of points in the camera's cell (as
// inspect_scatter_graph gives it), shown on the node boxes.
#pragma once

#include "editor_commands.h"

#include "giant/core/jobs.h"
#include "giant/world/cell.h"
#include "giant/world/scatter_graph.h"

#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

struct ScatterPreviewResult {
    std::vector<world::ScatterNodePoint> points; // over the cells, at most k_max_preview_points
    bool cut = false;                            // more there than that: every so many kept
    // Each node's points in the middle cell and as far past it as later nodes look (nodes not
    // leading to the output left out), by id as placed ("<call>/<id>" inside a subgraph's).
    std::vector<std::pair<std::string, u64>> counts;
};
inline constexpr usize k_max_preview_points = 24576;

// What scatter_node_points gives for node `node` of layer `index` (of `placed`: placed_layers'),
// cell by cell over `cells`, thinned to k_max_preview_points (thin_preview_points); with the
// counts of `cells[0]`.
ScatterPreviewResult scatter_preview(std::span<const world::ScatterLayer> placed, usize index, std::string_view node,
                                     const world::Terrain& terrain, std::span<const world::CellCoord> cells,
                                     const world::ScatterFeatures* features);

// Points of several cells, `cap` at most in all: each cell's (`cells[k]`, thinned evenly to `cap`
// at most already, of `counts[k]` before that) its share by count, at least one each while the
// cap allows, picked evenly through it. Exactly `cap` when there are more.
std::vector<world::ScatterNodePoint> thin_preview_points(std::span<const std::vector<world::ScatterNodePoint>> cells,
                                                         std::span<const usize> counts, usize cap);
// How much bigger than at a 13 px font on a 1080 pixel high screen the preview's markers and the
// brush's circle are drawn: the larger of `font_px` / 13 and `screen_height` / 1080, never under
// 1 (a 4K screen: about 2), so they stay seen however large the UI and the screen are.
float preview_mark_scale(float font_px, float screen_height);

// `points` thinned evenly to `cap` at most (every so many kept).
void thin_evenly(std::vector<world::ScatterNodePoint>& points, usize cap);

// The layers the preview of layer `layer` reads, as placed (placed_layers of them alone, in the
// scene's order): it, and those its avoid rules and avoid_layer nodes (its subgraphs' too) name.
std::vector<world::ScatterLayer> preview_layers(const world::Scene& scene, std::string_view layer);

class ScatterPreview {
public:
    ScatterPreview() = default;
    ~ScatterPreview();
    ScatterPreview(const ScatterPreview&) = delete;
    ScatterPreview& operator=(const ScatterPreview&) = delete;

    // Once a frame while the panel shows node `node` (its id as placed) of layer `layer`: takes in
    // what was made, and starts the cells round the camera again when nothing is in flight and the
    // layers, the ground, the node or the camera's cell changed (`changes`: the commands' count,
    // CommandRegistry::changes), but for the same layer and node not within k_restart_seconds of
    // the last start (`now`, seconds). Copies only then.
    void update(const EditorState& state, const std::string& layer, const std::string& node, u64 changes, double now);
    static constexpr double k_restart_seconds = 0.1;
    // What was last made (for the layer and node asked for then: shown till the next is in).
    const ScatterPreviewResult& result() const { return m_result; }
    const std::string& layer() const { return m_result_layer; }
    const std::string& node() const { return m_result_node; }
    // Whether what was made is for node `node` of layer `layer`.
    bool shows(const std::string& layer, const std::string& node) const { return m_result_layer == layer && m_result_node == node; }
    // Counts up each time a result is taken in (so what is drawn from it can be kept).
    u64 serial() const { return m_serial; }
    bool building() const { return m_in_flight; }
    // Whether update has anything to start: false once what is shown is what was asked for.
    bool wanted(const EditorState& state, const std::string& layer, const std::string& node, u64 changes) const;

    // Blocks until what is in flight is in (tests).
    void finish();

private:
    struct Key {
        std::string layer, node;
        world::CellCoord cell{};
        u64 changes = 0, generation = 0, ground = 0, world = 0;
        bool operator==(const Key&) const = default;
    };
    Key key_of(const EditorState& state, const std::string& layer, const std::string& node, u64 changes) const;
    void take_made();

    Key m_started;
    double m_started_at = 0.0;
    bool m_any = false;
    bool m_in_flight = false;
    ScatterPreviewResult m_result;
    std::string m_result_layer, m_result_node;
    u64 m_serial = 0;

    std::mutex m_mutex; // protects m_made
    std::unique_ptr<ScatterPreviewResult> m_made;
    std::string m_made_layer, m_made_node;
    WaitGroup m_done;
    JobSystem m_jobs{1}; // last: destroyed (finishing its job) first
};

} // namespace giant::editor
