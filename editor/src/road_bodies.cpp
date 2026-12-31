#include "road_bodies.h"

#include <algorithm>
#include <cmath>
#include <iterator>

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

// Where a wire is tied to a prop, in the prop's own space; to nothing while that is no guest (not near enough to be
// struck: that end is held where it is).
world::RopeTie tie_to(const world::Scene& scene, world::EntityId id, const DVec3& at) {
    world::RopeTie t;
    const world::Entity* prop = scene.find_here(id);
    if (prop == nullptr) return t;
    const world::Transform& p = prop->transform;
    const Vec3 local = rotate(conjugate(p.rotation), to_camera_relative(at, p.position));
    t.to = id;
    t.at = {local.x / p.scale.x, local.y / p.scale.y, local.z / p.scale.z};
    return t;
}

// A wire of a prop that is down, as a rope between where it hung: from the end that still stands.
std::optional<world::Entity> rope_of(const RoadPropWire& wire, const world::Scene& scene, bool a_down) {
    const auto ends = road_wire_ends(wire, scene.terrain);
    if (!ends) return std::nullopt;
    const DVec3 from = a_down ? ends->second : ends->first, to = a_down ? ends->first : ends->second;
    world::Entity e;
    e.id = road_wire_id(wire);
    e.name = "power line";
    e.shape = world::Shape::rope;
    e.transform.position = from;
    e.body = world::BodyKind::none;
    e.material = road_wire_material();
    e.rope.end = to_camera_relative(to, from);
    e.rope.hold_end = false; // (snapped, that end is free)
    e.rope.slack = std::clamp(1.0f + 8.0f / 3.0f * wire.sag * wire.sag, 1.0f, 3.0f); // (a parabola's length)
    e.rope.thickness = RoadProps::k_wire_width;
    e.rope.look = world::RopeLook::cable;
    e.rope.weight = 0.5f;
    e.rope.tie_start = tie_to(scene, a_down ? wire.b : wire.a, from);
    e.rope.tie_end = tie_to(scene, a_down ? wire.a : wire.b, to);
    if (!world::rope_problem(e.rope).empty()) return std::nullopt;
    return e;
}

} // namespace

bool road_prop_down(const world::Scene& scene, const world::Entity& prop, std::span<const sim::PiecePose> loose) {
    const world::Kit* kit = scene.kit_of(prop);
    if (kit == nullptr) return true;
    double top = 0.0;
    for (const world::KitPiece& p : kit->pieces) top = std::max(top, p.transform.position.y);
    return std::any_of(loose.begin(), loose.end(), [&](const sim::PiecePose& p) {
        return p.piece < kit->pieces.size() && kit->pieces[p.piece].transform.position.y >= 0.5 * top;
    });
}

const world::Material& road_wire_material() {
    static const world::Material look = [] {
        world::Material m;
        m.base_color = {0.02f, 0.02f, 0.02f};
        m.roughness = 0.6f;
        m.sway = 3.0f; // (a heavy line: some 5 degrees out in a breeze, 17 in a storm)
        return m;
    }();
    return look;
}

void RoadBodies::update_wires(world::Scene& scene, const RoadProps& props, const DVec3& camera,
                              const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>& pieces, const RopeState& ropes) {
    if (m_wires_scene != scene.identity()) { // (its guests went with the scene there was)
        m_wires_scene = scene.identity();
        m_hung.clear();
        m_down.clear();
    }
    m_down_now.clear();
    if (props.stats().wires != 0 || !m_hung.empty()) {
        for (const auto& [id, loose] : pieces) {
            if (!world::is_guest(id) || loose.empty()) continue;
            const world::Entity* prop = scene.find_here(id);
            if (prop != nullptr && props.carries_wires(prop->kit) && road_prop_down(scene, *prop, loose)) m_down_now.push_back(id);
        }
        std::sort(m_down_now.begin(), m_down_now.end());
    }
    usize roped = 0;
    for (const auto& [id, hung] : m_hung) roped += hung.roped ? usize{1} : usize{0};
    const usize others = ropes.count() - std::min(ropes.count(), roped);
    m_wires_since = std::min(m_wires_since + 1, k_every);
    if (m_wires_makes != props.stats().makes && !m_down_now.empty() && m_wires_since >= k_every) {
        // (Roads made or edited since: all of them, now and then.)
        m_wires_makes = props.stats().makes;
        m_wires_since = 0;
        for (auto& [id, hung] : m_hung) hung.seen = false;
        m_down = m_down_now;
        hang_wires(scene, props, camera, others, m_down);
        for (auto& [id, hung] : m_hung) {
            if (hung.seen || !hung.roped) continue;
            scene.remove_guest(id); // (no such wire any more)
            hung.roped = false;
        }
    } else if (m_down_now != m_down) {
        m_down_new.clear();
        std::set_difference(m_down_now.begin(), m_down_now.end(), m_down.begin(), m_down.end(), std::back_inserter(m_down_new));
        m_down = m_down_now;
        hang_wires(scene, props, camera, others, m_down_new);
    }
    m_stats.wires = 0;
    m_stats.snapped = 0;
    for (auto& [id, hung] : m_hung) {
        if (!hung.roped) continue;
        ++m_stats.wires;
        if (!hung.snapped && ropes.pulled(id) > k_snaps) {
            const world::Entity* was = scene.find_here(id);
            if (was == nullptr) continue;
            world::Entity rope = *was;
            rope.rope.tie_end = {}; // (the same line, that end let go)
            scene.put_guest(std::move(rope));
            hung.snapped = true;
        }
        m_stats.snapped += hung.snapped ? usize{1} : usize{0};
    }
}

void RoadBodies::hang_wires(world::Scene& scene, const RoadProps& props, const DVec3& camera, usize others,
                            std::span<const world::EntityId> of) {
    const auto is_down = [&](world::EntityId id) { return std::binary_search(m_down.begin(), m_down.end(), id); };
    usize roped = 0;
    for (auto it = m_hung.begin(); it != m_hung.end();) {
        if (is_down(it->second.a) || is_down(it->second.b)) {
            roped += it->second.roped ? usize{1} : usize{0};
            ++it;
            continue;
        }
        if (it->second.roped) scene.remove_guest(it->first);
        it = m_hung.erase(it);
    }
    const usize room = std::min(k_most_wires, RopeState::k_max_ropes - std::min(RopeState::k_max_ropes, others));
    for (const world::EntityId id : of) {
        const world::Entity* prop = scene.find_here(id);
        if (prop == nullptr) continue;
        const world::CellCoord stood = world::cell_of(prop->transform.position);
        m_cells.assign(1, stood);
        props.wired_from(stood, id, m_cells);
        for (const world::CellCoord c : m_cells) {
            m_props.clear();
            m_wires.clear();
            props.on(c, m_props, m_wires);
            for (const RoadPropWire* w : m_wires) {
                if (w->a != id && w->b != id) continue;
                const world::EntityId wire = road_wire_id(*w);
                const auto [had, fresh] = m_hung.try_emplace(wire, Hung{w->a, w->b});
                Hung& hung = had->second;
                hung.seen = true;
                if (!fresh) {
                    // (The prop at an end held in the air was no guest then: that end goes with it from now on.)
                    const world::Entity* was = hung.roped && !hung.snapped ? scene.find_here(wire) : nullptr;
                    if (was == nullptr || (was->rope.tie_start.to != 0 && was->rope.tie_end.to != 0)) continue;
                    const auto ends = road_wire_ends(*w, scene.terrain);
                    if (!ends) continue;
                    world::Entity rope = *was;
                    // (Which way it runs, by the end that is tied.)
                    const bool from_b = rope.rope.tie_end.to == w->a || rope.rope.tie_start.to == w->b;
                    if (rope.rope.tie_start.to == 0) rope.rope.tie_start = tie_to(scene, from_b ? w->b : w->a, from_b ? ends->second : ends->first);
                    if (rope.rope.tie_end.to == 0) rope.rope.tie_end = tie_to(scene, from_b ? w->a : w->b, from_b ? ends->first : ends->second);
                    if (!(rope.rope == was->rope)) scene.put_guest(std::move(rope));
                    continue;
                }
                const double dx = 0.5 * (w->ax + w->bx) - camera.x, dz = 0.5 * (w->az + w->bz) - camera.z;
                if (roped >= room || !(dx * dx + dz * dz < k_wires_from * k_wires_from)) continue;
                if (std::optional<world::Entity> rope = rope_of(*w, scene, is_down(w->a))) {
                    scene.put_guest(std::move(*rope));
                    hung.roped = true;
                    ++roped;
                }
            }
        }
    }
}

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
        if (e.shape != world::Shape::kit) continue; // (a wire come down: update_wires)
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
