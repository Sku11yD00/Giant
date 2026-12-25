#include "road_props.h"

#include <algorithm>
#include <chrono>

namespace giant::editor {

namespace {

bool has_props(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface != world::PathSurface::plain && !s.props.empty() &&
           s.path.size() >= 2;
}

} // namespace

u32 RoadProps::kit_index(std::string_view name) {
    for (u32 k = 0; k < m_kits.size(); ++k) {
        if (m_kits[k] == name) return k;
    }
    m_kits.emplace_back(name);
    return static_cast<u32>(m_kits.size() - 1);
}

void RoadProps::make(Path& path, const world::RecipeStep& step, const world::Terrain& terrain) {
    path.points = step.path;
    path.rules = step.props;
    path.changes = step.prop_changes;
    path.reads_ground = false;
    for (const world::RoadPropRule& r : path.rules) path.reads_ground = path.reads_ground || r.placing == world::RoadPropPlacing::drops;
    path.props.clear();
    path.wires.clear();
    const std::vector<world::RecipePathSample> line = world::recipe_path_spline(step.path);
    if (line.size() < 2) return;
    const world::RoadPropGround ground = [&](double x, double z) { return terrain.height_at(x, z); };
    const std::vector<world::RoadPropPlace> places =
        world::road_prop_places(line, path.rules, path.changes, path.reads_ground ? ground : world::RoadPropGround{});
    path.props.reserve(places.size());
    path.x0 = path.z0 = 1e300;
    path.x1 = path.z1 = -1e300;
    for (const world::RoadPropPlace& p : places) {
        RoadProp prop;
        prop.x = p.x;
        prop.z = p.z;
        prop.yaw = p.yaw;
        prop.kit = kit_index(p.kit);
        prop.step = path.step;
        prop.rule = p.rule;
        prop.slot = p.slot;
        prop.along = p.along;
        prop.left = p.left;
        prop.changed = p.changed;
        path.props.push_back(prop);
        path.x0 = std::min(path.x0, p.x);
        path.x1 = std::max(path.x1, p.x);
        path.z0 = std::min(path.z0, p.z);
        path.z1 = std::max(path.z1, p.z);
    }
    for (const world::RoadPropWire& w : world::road_prop_wires(places, path.rules)) {
        const world::RoadPropRule& rule = path.rules[w.rule];
        const world::RoadPropPlace& a = places[w.from];
        const world::RoadPropPlace& b = places[w.to];
        path.wires.push_back({a.x, a.z, b.x, b.z, rule.wire_height, rule.wire_sag});
    }
}

void RoadProps::bin() {
    // (Every cell that had props or has them now is drawn again: a making is a recipe edit, rare.)
    for (const auto& [c, cell] : m_cells) m_changed.push_back(c);
    m_cells.clear();
    m_stats.props = m_stats.wires = m_stats.changed = 0;
    for (u32 p = 0; p < m_paths.size(); ++p) {
        const Path& path = m_paths[p];
        for (u32 i = 0; i < path.props.size(); ++i) {
            const RoadProp& prop = path.props[i];
            m_cells[world::cell_of(DVec3{prop.x, 0.0, prop.z})].props.emplace_back(p, i);
            if (prop.changed) ++m_stats.changed;
        }
        for (u32 i = 0; i < path.wires.size(); ++i) {
            const world::CellCoord from = world::cell_of(DVec3{path.wires[i].ax, 0.0, path.wires[i].az});
            const world::CellCoord to = world::cell_of(DVec3{path.wires[i].bx, 0.0, path.wires[i].bz});
            m_cells[from].wires.emplace_back(p, i);
            if (!(from == to)) {
                std::vector<world::CellCoord>& others = m_cells[to].wires_from;
                if (std::find(others.begin(), others.end(), from) == others.end()) others.push_back(from);
            }
        }
        m_stats.props += path.props.size();
        m_stats.wires += path.wires.size();
    }
    for (const auto& [c, cell] : m_cells) m_changed.push_back(c);
    std::sort(m_changed.begin(), m_changed.end(),
              [](world::CellCoord a, world::CellCoord b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
    m_changed.erase(std::unique(m_changed.begin(), m_changed.end()), m_changed.end());
    m_stats.cells = m_cells.size();
}

void RoadProps::update(const world::GroundRecipe& recipe, const world::Terrain& terrain, const world::TerrainChanges& changed,
                       bool simulating) {
    // The ground changed: props standing there are stood on it again, and a path reading the
    // ground (drops) is worked out again, once the run is over.
    bool ground_remake = false;
    if (changed.all) {
        for (const auto& [c, cell] : m_cells) m_changed.push_back(c);
        m_ground_stale = true;
    } else {
        for (const world::CellCoord c : changed.tiles) {
            if (const auto it = m_cells.find(c); it != m_cells.end()) {
                m_changed.push_back(c);
                m_changed.insert(m_changed.end(), it->second.wires_from.begin(), it->second.wires_from.end());
            }
            if (m_ground_stale) continue;
            const double x0 = c.x * world::k_cell_size, z0 = c.z * world::k_cell_size;
            for (const Path& p : m_paths) {
                // (Its props' box and the reach a drops rule reads past it.)
                if (p.reads_ground && x0 <= p.x1 + 64.0 && x0 + world::k_cell_size >= p.x0 - 64.0 && z0 <= p.z1 + 64.0 &&
                    z0 + world::k_cell_size >= p.z0 - 64.0) {
                    m_ground_stale = true;
                }
            }
        }
    }
    if (m_ground_stale && !simulating) {
        ground_remake = true;
        m_ground_stale = false;
    }
    // Which paths differ (no allocation when none does).
    usize count = 0;
    bool differ = false;
    for (u32 k = 0; k < recipe.steps.size(); ++k) {
        const world::RecipeStep& s = recipe.steps[k];
        if (!has_props(s)) continue;
        if (count >= m_paths.size()) {
            differ = true;
        } else {
            const Path& p = m_paths[count];
            differ = differ || p.step != k || p.points != s.path || p.rules != s.props || p.changes != s.prop_changes ||
                     (ground_remake && p.reads_ground);
        }
        ++count;
    }
    differ = differ || count != m_paths.size();
    if (!differ) return;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<Path> old = std::move(m_paths);
    m_paths.clear();
    m_paths.reserve(count);
    for (u32 k = 0; k < recipe.steps.size(); ++k) {
        const world::RecipeStep& s = recipe.steps[k];
        if (!has_props(s)) continue;
        // (Kept when the same path is found among the old with nothing differing.)
        Path* same = nullptr;
        for (Path& o : old) {
            if (o.points == s.path && o.rules == s.props && o.changes == s.prop_changes && !(ground_remake && o.reads_ground) &&
                !o.points.empty()) {
                same = &o;
                break;
            }
        }
        Path& p = m_paths.emplace_back();
        if (same != nullptr) {
            p = std::move(*same);
            same->points.clear();
            p.step = k;
            for (RoadProp& prop : p.props) prop.step = k;
        } else {
            p.step = k;
            make(p, s, terrain);
            ++m_stats.makes;
        }
    }
    bin();
    m_stats.make_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void RoadProps::on(world::CellCoord cell, std::vector<const RoadProp*>& props, std::vector<const RoadPropWire*>& wires) const {
    const auto it = m_cells.find(cell);
    if (it == m_cells.end()) return;
    for (const auto& [p, i] : it->second.props) props.push_back(&m_paths[p].props[i]);
    for (const auto& [p, i] : it->second.wires) wires.push_back(&m_paths[p].wires[i]);
}

bool RoadProps::uses(std::span<const std::string> kits) const {
    for (const Path& p : m_paths) {
        for (const RoadProp& prop : p.props) {
            if (std::find(kits.begin(), kits.end(), m_kits[prop.kit]) != kits.end()) return true;
        }
    }
    return false;
}

std::vector<world::CellCoord> RoadProps::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    return out;
}

std::vector<RoadProp> RoadProps::of_step(u32 step) const {
    for (const Path& p : m_paths) {
        if (p.step == step) return p.props;
    }
    return {};
}

} // namespace giant::editor
