#include "road_bodies.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

bool moved_much(std::span<const RoadBodies::Near> was, std::span<const RoadBodies::Near> now) {
    if (was.size() != now.size()) return true;
    for (usize i = 0; i < now.size(); ++i) {
        // (Well inside the circle: nobody gets to a prop before it is looked for again.)
        const double dx = now[i].at.x - was[i].at.x, dz = now[i].at.z - was[i].at.z;
        const double step = std::min(8.0, 0.25 * now[i].radius);
        if (dx * dx + dz * dz > step * step || std::fabs(now[i].radius - was[i].radius) > step) return true;
    }
    return false;
}

world::Entity guest_of(const RoadProp& prop, const std::string& kit, const world::Transform& at) {
    world::Entity e;
    e.id = prop.id;
    e.name = kit;
    e.shape = world::Shape::kit;
    e.kit = kit;
    e.transform = at;
    e.body = world::BodyKind::fixed;
    return e;
}

} // namespace

void RoadBodies::update(world::Scene& scene, const RoadProps& props, std::span<const Near> near, bool simulating,
                        const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>& pieces) {
    if (m_damage != scene.damage_edits() || m_scene != scene.identity()) {
        m_kept.clear();
        scene.each_kept_guest([&](world::CellCoord c, world::EntityId id) { m_kept.emplace_back(c, id); });
        std::sort(m_kept.begin(), m_kept.end(), [](const auto& a, const auto& b) {
            return a.first.z != b.first.z ? a.first.z < b.first.z : a.first.x != b.first.x ? a.first.x < b.first.x : a.second < b.second;
        });
    }
    const bool kept_any = !m_kept.empty();
    if (!simulating && !kept_any && scene.guests().empty()) {
        m_on = false;
        m_damage = scene.damage_edits();
        m_scene = scene.identity();
        return;
    }
    const u64 ground = world::Terrain::latest_version();
    // Props made and ground changed (both go on every frame as the world streams in, or a giant walks) are followed
    // a few frames behind: the circles reach far past where anyone is.
    ++m_since;
    const bool changed = m_makes != props.stats().makes || m_count != props.stats().props || m_ground != ground;
    if (m_on == simulating && m_scene == scene.identity() && m_damage == scene.damage_edits() && !(changed && m_since >= k_every) &&
        !(simulating && moved_much(m_near, near))) {
        return;
    }
    m_since = 0;
    m_on = simulating;
    m_scene = scene.identity();
    const bool others = m_makes != props.stats().makes || m_count != props.stats().props; // (props made or gone since)
    m_makes = props.stats().makes;
    m_count = props.stats().props;
    m_ground = ground;
    m_damage = scene.damage_edits();
    m_near.assign(near.begin(), near.end());
    ++m_stats.looks;

    // The props round each place, each once, by how far out in its circle.
    m_wanted.clear();
    m_cells.clear();
    if (simulating) {
        const double half = 0.5 * world::k_cell_size;
        for (const Near& n : near) {
            const double out = n.radius + k_slack;
            const world::CellCoord lo = world::cell_of({n.at.x - out, 0.0, n.at.z - out}), hi = world::cell_of({n.at.x + out, 0.0, n.at.z + out});
            const auto take = [&](world::CellCoord c) {
                const double mx = static_cast<double>(c.x) * world::k_cell_size + half, mz = static_cast<double>(c.z) * world::k_cell_size + half;
                if (std::hypot(mx - n.at.x, mz - n.at.z) <= out + 1.4143 * half) m_cells.push_back(c);
            };
            // (A circle wider than all the roads there are: their cells instead.)
            if ((static_cast<double>(hi.x) - lo.x + 1.0) * (static_cast<double>(hi.z) - lo.z + 1.0) > static_cast<double>(props.cells())) {
                props.each_cell(take);
                continue;
            }
            for (i32 z = lo.z; z <= hi.z; ++z) {
                for (i32 x = lo.x; x <= hi.x; ++x) {
                    if (props.any({x, z})) take({x, z});
                }
            }
        }
        const auto before = [](world::CellCoord a, world::CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; };
        std::sort(m_cells.begin(), m_cells.end(), before);
        m_cells.erase(std::unique(m_cells.begin(), m_cells.end()), m_cells.end());
        m_stats.cells = m_cells.size();
        for (const world::CellCoord c : m_cells) {
            m_props.clear();
            m_wires.clear();
            props.on(c, m_props, m_wires);
            for (const RoadProp* p : m_props) {
                double out = 1e300, over = 1e300; // as a share of the circle, and metres past it
                for (const Near& n : near) {
                    const double away = std::hypot(p->x - n.at.x, p->z - n.at.z);
                    out = std::min(out, away / std::max(n.radius, 1e-3));
                    over = std::min(over, away - n.radius);
                }
                if (over <= 0.0 || (over <= k_slack && scene.find_here(p->id) != nullptr)) m_wanted.push_back({p, out});
            }
        }
        // (By the share, so a giant's many far off never take the place of those beside the player.)
        const auto nearer = [](const Wanted& a, const Wanted& b) { return a.out != b.out ? a.out < b.out : a.prop->id < b.prop->id; };
        if (m_wanted.size() > k_most) {
            std::nth_element(m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(k_most), m_wanted.end(), nearer);
            m_wanted.resize(k_most);
        }
    }
    // Those something is kept of lie broken wherever they are, simulating or not (m_kept: by cell).
    for (usize k = 0; k < m_kept.size(); ++k) {
        if (k == 0 || !(m_kept[k].first == m_kept[k - 1].first)) {
            m_props.clear();
            m_wires.clear();
            props.on(m_kept[k].first, m_props, m_wires);
        }
        for (const RoadProp* p : m_props) {
            if (p->id == m_kept[k].second) m_wanted.push_back({p, 0.0});
        }
    }
    std::sort(m_wanted.begin(), m_wanted.end(), [](const Wanted& a, const Wanted& b) { return a.prop->id < b.prop->id; });
    m_wanted.erase(std::unique(m_wanted.begin(), m_wanted.end(), [](const Wanted& a, const Wanted& b) { return a.prop->id == b.prop->id; }),
                   m_wanted.end());

    const auto broken = [&](world::EntityId id) {
        const auto it = pieces.find(id);
        return simulating && it != pieces.end() && !it->second.empty();
    };
    m_gone.clear();
    for (const auto& [id, e] : scene.guests()) {
        const auto at = std::lower_bound(m_wanted.begin(), m_wanted.end(), id, [](const Wanted& w, world::EntityId v) { return w.prop->id < v; });
        if (at != m_wanted.end() && at->prop->id == id) continue;
        if (!broken(id)) {
            m_gone.push_back(id);
            continue;
        }
        // (Broken: it stays, unless its road went or goes by another name now: another stands where it was.)
        if (!others || props.stats().waiting != 0) continue;
        m_props.clear();
        m_wires.clear();
        props.on(world::cell_of(e.transform.position), m_props, m_wires);
        if (std::none_of(m_props.begin(), m_props.end(), [&](const RoadProp* p) { return p->id == id; })) m_gone.push_back(id);
    }
    for (const world::EntityId id : m_gone) scene.remove_guest(id);
    u32 of = ~0u;
    bool there = false;
    for (const Wanted& w : m_wanted) {
        const std::string& kit = props.kit_name(w.prop->kit);
        if (w.prop->kit != of) {
            of = w.prop->kit;
            there = scene.find_kit(kit) != nullptr;
        }
        const world::Entity* had = scene.find_here(w.prop->id);
        // (What broke stays as it stood: the ground dented under it does not mend it.)
        if (had != nullptr && had->kit == kit && broken(w.prop->id)) continue;
        std::optional<world::Transform> at = road_prop_transform(*w.prop, scene.terrain);
        if (!at || !there) {
            if (had != nullptr) scene.remove_guest(w.prop->id);
            continue;
        }
        // (Kept broken: just where it stood then, or what is kept would not be this one's. Moved since, it is whole.)
        if (const world::KeptKit* kept = scene.kept_kit(w.prop->id); kept != nullptr && kept->kit == kit) {
            const double dx = kept->position.x - at->position.x, dy = kept->position.y - at->position.y, dz = kept->position.z - at->position.z;
            if (dx * dx + dz * dz < 0.01 && std::fabs(dy) < 3.0 && world::cell_of(kept->position) == world::cell_of(at->position)) {
                *at = {kept->position, kept->rotation, kept->scale};
            }
        }
        if (had != nullptr && had->kit == kit && had->transform == *at) continue;
        scene.put_guest(guest_of(*w.prop, kit, *at));
    }
    m_stats.guests = scene.guests().size();
}

} // namespace giant::editor
