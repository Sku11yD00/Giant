#include "scatter_preview.h"

#include "scatter_placer.h"

#include "giant/world/scatter.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

float preview_mark_scale(float font_px, float screen_height) {
    const float by_font = std::isfinite(font_px) ? font_px / 13.0f : 0.0f;
    const float by_screen = std::isfinite(screen_height) ? screen_height / 1080.0f : 0.0f;
    return std::clamp(std::max(by_font, by_screen), 1.0f, 8.0f);
}

void thin_evenly(std::vector<world::ScatterNodePoint>& points, usize cap) {
    if (points.size() <= cap) return;
    const double step = static_cast<double>(points.size()) / static_cast<double>(cap);
    for (usize k = 0; k < cap; ++k) points[k] = points[static_cast<usize>(static_cast<double>(k) * step)];
    points.resize(cap);
}

std::vector<world::ScatterNodePoint> thin_preview_points(std::span<const std::vector<world::ScatterNodePoint>> cells,
                                                         std::span<const usize> counts, usize cap) {
    std::vector<world::ScatterNodePoint> out;
    const usize n = std::min(cells.size(), counts.size());
    usize total = 0;
    for (usize k = 0; k < n; ++k) total += counts[k];
    if (total <= cap) {
        for (usize k = 0; k < n; ++k) out.insert(out.end(), cells[k].begin(), cells[k].end());
        return out;
    }
    // One for each cell with any (while the cap allows), what is left shared by count (rounded
    // down), then the rest one at a time round the cells that have more.
    std::vector<usize> share(n, 0);
    usize given = 0;
    for (usize k = 0; k < n && given < cap; ++k) {
        if (!cells[k].empty()) share[k] = 1, ++given;
    }
    const usize left = cap - given;
    for (usize k = 0; k < n; ++k) {
        if (share[k] == 0) continue;
        const auto more = static_cast<usize>(static_cast<double>(left) * static_cast<double>(counts[k]) / static_cast<double>(total));
        const usize add = std::min(more, cells[k].size() - share[k]);
        share[k] += add;
        given += add;
    }
    for (bool any = true; given < cap && any;) {
        any = false;
        for (usize k = 0; k < n && given < cap; ++k) {
            if (share[k] < cells[k].size()) ++share[k], ++given, any = true;
        }
    }
    out.reserve(given);
    for (usize k = 0; k < n; ++k) {
        const double step = share[k] > 0 ? static_cast<double>(cells[k].size()) / static_cast<double>(share[k]) : 0.0;
        for (usize j = 0; j < share[k]; ++j) out.push_back(cells[k][static_cast<usize>(static_cast<double>(j) * step)]);
    }
    return out;
}

ScatterPreviewResult scatter_preview(std::span<const world::ScatterLayer> placed, usize index, std::string_view node,
                                     const world::Terrain& terrain, std::span<const world::CellCoord> cells,
                                     const world::ScatterFeatures* features) {
    ScatterPreviewResult out;
    // Each cell thinned as it comes (never all nine cells' points held whole), then shared out.
    std::vector<std::vector<world::ScatterNodePoint>> kept(cells.size());
    std::vector<usize> counts(cells.size(), 0);
    for (usize k = 0; k < cells.size(); ++k) {
        kept[k] = world::scatter_node_points(placed, index, node, terrain, cells[k], features);
        counts[k] = kept[k].size();
        thin_evenly(kept[k], k_max_preview_points);
    }
    out.points = thin_preview_points(kept, counts, k_max_preview_points);
    usize total = 0;
    for (const usize c : counts) total += c;
    out.cut = total > out.points.size();
    // (The counts work the whole graph out once more for the middle cell: scatter_node_points
    // stops at the node, and the world has no call giving both.)
    if (!cells.empty()) {
        const world::ScatterGraphInspection seen = world::inspect_scatter_graph(placed, index, terrain, cells[0], features);
        for (const world::ScatterNodeStats& s : seen.nodes) {
            if (s.used) out.counts.emplace_back(s.id, s.points);
        }
    }
    return out;
}

std::vector<world::ScatterLayer> preview_layers(const world::Scene& scene, std::string_view layer) {
    std::vector<world::ScatterLayer> out;
    const auto it = std::find_if(scene.scatter.begin(), scene.scatter.end(), [&](const world::ScatterLayer& l) { return l.name == layer; });
    if (it == scene.scatter.end()) return out;
    std::vector<world::ScatterLayer> self = world::placed_layers(std::span(&*it, 1), scene.scatter_graphs);
    // The layers it reads (each avoids nothing itself: one step is all).
    std::vector<std::string_view> reads;
    for (const world::ScatterAvoid& a : self.front().avoid) reads.push_back(a.layer);
    if (self.front().graph) {
        for (const world::ScatterNode& n : self.front().graph->nodes) {
            if (n.op == world::ScatterOp::avoid_layer) reads.push_back(n.layer);
        }
    }
    for (const world::ScatterLayer& l : scene.scatter) {
        if (&l == &*it) {
            out.push_back(std::move(self.front()));
            break; // (only layers before it are read)
        }
        if (std::find(reads.begin(), reads.end(), l.name) == reads.end()) continue;
        std::vector<world::ScatterLayer> one = world::placed_layers(std::span(&l, 1), scene.scatter_graphs);
        out.push_back(std::move(one.front()));
    }
    return out;
}

ScatterPreview::~ScatterPreview() { m_jobs.wait(m_done); }

ScatterPreview::Key ScatterPreview::key_of(const EditorState& state, const std::string& layer, const std::string& node,
                                           u64 changes) const {
    Key k;
    k.layer = layer;
    k.node = node;
    k.cell = world::cell_of(state.camera.position);
    k.changes = changes;
    k.generation = state.scene_generation;
    k.ground = state.scene.terrain.identity() * 0x9E3779B97F4A7C15ull ^ state.scene.terrain.edits();
    k.world = state.scatter != nullptr ? state.scatter->world().serial() : 0;
    return k;
}

bool ScatterPreview::wanted(const EditorState& state, const std::string& layer, const std::string& node, u64 changes) const {
    return !m_any || !(key_of(state, layer, node, changes) == m_started);
}

void ScatterPreview::take_made() {
    if (!m_in_flight || !m_done.done()) return;
    const std::lock_guard lock(m_mutex);
    if (m_made != nullptr) {
        m_result = std::move(*m_made);
        m_result_layer = std::move(m_made_layer);
        m_result_node = std::move(m_made_node);
        m_made.reset();
        ++m_serial;
    }
    m_in_flight = false;
}

void ScatterPreview::update(const EditorState& state, const std::string& layer, const std::string& node, u64 changes,
                            double now) {
    take_made();
    if (m_in_flight || !wanted(state, layer, node, changes)) return;
    // A value being dragged changes the layer each frame: start again at most so often.
    if (m_any && m_started.layer == layer && m_started.node == node && now - m_started_at < k_restart_seconds &&
        now >= m_started_at) {
        return;
    }
    m_started = key_of(state, layer, node, changes);
    m_started_at = now;
    m_any = true;
    // Copies of what the cells read: the layer and those it reads as placed, and the ground of the
    // 5x5 tiles round the camera's (each of the 3x3 cells reads its neighbours').
    std::vector<world::ScatterLayer> placed = preview_layers(state.scene, layer);
    const auto it = std::find_if(placed.begin(), placed.end(), [&](const world::ScatterLayer& l) { return l.name == layer; });
    if (it == placed.end() || !it->graph) {
        m_result = {};
        m_result_layer = layer;
        m_result_node = node;
        ++m_serial;
        return;
    }
    const usize index = static_cast<usize>(it - placed.begin());
    const world::CellCoord c = m_started.cell;
    world::Terrain ground;
    const world::Terrain& terrain = state.scene.terrain;
    ground.set_samples(terrain.samples());
    for (i32 dz = -2; dz <= 2; ++dz) {
        for (i32 dx = -2; dx <= 2; ++dx) {
            const world::CellCoord n{c.x + dx, c.z + dz};
            if (const world::Terrain::Heights* h = terrain.find(n)) ground.set(n, *h);
        }
    }
    std::vector<world::CellCoord> cells{c};
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            if (dx != 0 || dz != 0) cells.push_back({c.x + dx, c.z + dz});
        }
    }
    std::shared_ptr<const world::ScatterFeatures> features =
        state.scatter != nullptr ? state.scatter->world().features() : nullptr;
    world::ScatterFeatureInputs inputs;
    if (features == nullptr) inputs = world::scatter_feature_inputs(state.scene, placed);
    m_in_flight = true;
    m_jobs.submit(m_done, [this, placed = std::move(placed), index, layer, node, ground = std::move(ground), cells = std::move(cells),
                           features = std::move(features), inputs = std::move(inputs)]() mutable {
        if (features == nullptr) features = std::make_shared<const world::ScatterFeatures>(world::make_scatter_features(inputs));
        auto made = std::make_unique<ScatterPreviewResult>(scatter_preview(placed, index, node, ground, cells, features.get()));
        const std::lock_guard lock(m_mutex);
        m_made = std::move(made);
        m_made_layer = layer;
        m_made_node = node;
    });
}

void ScatterPreview::finish() {
    m_jobs.wait(m_done);
    take_made();
}

} // namespace giant::editor
