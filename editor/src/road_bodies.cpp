#include "road_bodies.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

bool moved_much(std::span<const RoadBodies::Near> was, std::span<const RoadBodies::Near> now) {
    if (was.size() != now.size()) return true;
    for (usize i = 0; i < now.size(); ++i) {
        // (Half the slack: nobody gets to a prop before it is looked for again.)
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
    }
    const bool kept_any = !m_kept.empty();
    if (!simulating && !kept_any && scene.guests().empty()) {
        m_on = false;
        m_damage = scene.damage_edits();
        m_scene = scene.identity();
        return;
    }
    const u64 ground = world::Terrain::latest_version();
    const bool same = m_on == simulating && m_scene == scene.identity() && m_makes == props.stats().makes && m_ground == ground &&
                      m_damage == scene.damage_edits() && !moved_much(m_near, near);
    if (same) return;
    m_on = simulating;
    m_scene = scene.identity();
    m_makes = props.stats().makes;
    m_ground = ground;
    m_damage = scene.damage_edits();
    m_near.assign(near.begin(), near.end());
    ++m_stats.looks;

    // The props round each place, each once, by how far outside it.
    m_wanted.clear();
    const auto outside = [&](double x, double z) {
        double least = 1e300;
        for (const Near& n : near) least = std::min(least, std::hypot(x - n.at.x, z - n.at.z) - n.radius);
        return least;
    };
    if (simulating) {
        props.each_cell([&](world::CellCoord c) {
            const double half = 0.5 * world::k_cell_size;
            const double mx = (static_cast<double>(c.x) + 0.5) * world::k_cell_size, mz = (static_cast<double>(c.z) + 0.5) * world::k_cell_size;
            if (outside(mx, mz) > k_slack + 1.4143 * half) return;
            m_props.clear();
            m_wires.clear();
            props.on(c, m_props, m_wires);
            for (const RoadProp* p : m_props) {
                const double out = outside(p->x, p->z);
                if (out <= 0.0 || (out <= k_slack && scene.find(p->id) != nullptr)) m_wanted.push_back({p, out});
            }
        });
        const auto nearer = [](const Wanted& a, const Wanted& b) { return a.out != b.out ? a.out < b.out : a.prop->id < b.prop->id; };
        if (m_wanted.size() > k_most) {
            std::nth_element(m_wanted.begin(), m_wanted.begin() + static_cast<std::ptrdiff_t>(k_most), m_wanted.end(), nearer);
            m_wanted.resize(k_most);
        }
    }
    // Those something is kept of lie broken wherever they are, simulating or not.
    if (kept_any) {
        for (const auto& [c, id] : m_kept) {
            m_props.clear();
            m_wires.clear();
            props.on(c, m_props, m_wires);
            for (const RoadProp* p : m_props) {
                if (p->id == id) m_wanted.push_back({p, 0.0});
            }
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
        if ((at == m_wanted.end() || at->prop->id != id) && !broken(id)) m_gone.push_back(id);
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
        const world::Entity* had = scene.find(w.prop->id);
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
            if (dx * dx + dz * dz < 0.01 && std::fabs(dy) < 3.0) *at = {kept->position, kept->rotation, kept->scale};
        }
        if (had != nullptr && had->kit == kit && had->transform == *at) continue;
        scene.put_guest(guest_of(*w.prop, kit, *at));
    }
    m_stats.guests = scene.guests().size();
}

} // namespace giant::editor
