#include "physics_state.h"

#include "mesh_collision.h"

#include "live_snapshot.h"

#include "giant/geometry/chop.h"
#include "giant/core/assert.h"
#include "giant/world/water.h"

#include <algorithm>
#include <unordered_set>
#include <cmath>
#include <thread>

namespace giant::editor {

void PhysicsState::report_live(LiveReport& report) const {
    report.add("bodies", m_physics.size());
    report.add("forest bodies", m_forest.bodies());
    report.container("stand-ins", m_stand_ins);
    report.container("dent marks", m_dents);
    report.container("recent hits", m_recent);
    report.container("cells with kept trees waiting", m_kept_waiting);
    report.container("rivers run", m_rivers_run);
}

namespace {

// Physics gets its own workers (the other systems keep theirs): half the
// cores, two to four.
u32 physics_workers() {
    const u32 cores = std::max(1u, std::thread::hardware_concurrency());
    return std::clamp(cores / 2u, 2u, 4u);
}

} // namespace

// What the editor's bodies are made with, at any amount of destruction.
static sim::ScenePhysicsSettings body_settings() {
    sim::ScenePhysicsSettings settings;
    settings.hulls_behind = true; // (a new house's break shapes never hold a frame up)
    return settings;
}

PhysicsState::PhysicsState()
    : m_jobs(physics_workers()), m_physics(m_jobs, sim::PhysicsSettings{.step_budget_ms = 10.0}), m_bodies(m_physics, body_settings()),
      m_forest(m_physics),
      m_ballistics(m_physics) {
    m_bodies.set_dust(&m_dust);
    m_forest.set_dust(&m_dust);
    m_forest.set_breaks(&m_bodies.breaks());
    m_forest.break_height = [this](world::CellCoord cell, u32 point) { return tree_breaks_at(cell, point); };
    m_ballistics.target_of = [this](const sim::RayHit& hit) { return target_of(hit); };
}

sim::Ballistics::Target PhysicsState::target_of(const sim::RayHit& hit) const {
    sim::Ballistics::Target out;
    if (const world::EntityId stands_for = stand_in(hit.body); stands_for != 0) {
        out.owner = stands_for; // a giant's limb
        out.surface = world::Surface::flesh;
        return out;
    }
    const sim::ScenePhysics::Owner owner = m_bodies.owner_of(hit.body, hit.part);
    if (owner.entity != 0) {
        out.owner = owner.entity;
        out.piece = owner.piece;
        const world::Entity* e = m_scene_at != nullptr ? m_scene_at->find_here(owner.entity) : nullptr;
        if (e == nullptr) return out;
        if (e->shape != world::Shape::kit) {
            out.surface = e->material.surface;
            return out;
        }
        const world::Kit* kit = m_scene_at->kit_of(*e);
        if (kit != nullptr && owner.piece && *owner.piece < kit->pieces.size()) {
            out.surface = kit->pieces[*owner.piece].material.surface;
        }
        return out;
    }
    if (const auto tree = m_forest.tree_of(hit.body)) {
        // The tree item's own surface, while the forest has the placement
        // the placer draws (else wood).
        out.surface = world::Surface::wood;
        const ScatterPlacer::Cell* placed = m_scatter != nullptr ? m_scatter->find(tree->cell) : nullptr;
        if (placed != nullptr && placed->serial == m_forest.serial(tree->cell) && tree->point < placed->points.size()) {
            const world::ScatterPoint& p = placed->points[tree->point];
            const ScatterPlacer::Layers& layers = *placed->layers;
            if (p.layer < layers.size() && p.item < layers[p.layer].items.size()) {
                const world::Surface own = layers[p.layer].items[p.item].material.surface;
                // (Its look may be its leaves': what is struck is the trunk.)
                if (own != world::Surface::standard && own != world::Surface::foliage) out.surface = own;
            }
        }
        return out;
    }
    if (m_physics.is_character_body(hit.body) || m_physics.ragdoll_bone(hit.body)) {
        out.owner = m_physics.user(hit.body); // a walker's entity (the player: 0), a ragdoll's
        out.surface = world::Surface::flesh;
        return out;
    }
    out.surface = world::Surface::dirt; // the ground's tiles
    return out;
}

world::Surface PhysicsState::surface_of(const sim::RayHit& hit) const { return target_of(hit).surface; }

std::vector<PhysicsState::ShotHit> PhysicsState::take(std::span<const sim::BulletHit> hits, bool apply) {
    // Each hit named as it happened (sim::BulletHit::owner, piece): a piece
    // shot out by one changes the bodies the next ones met.
    std::vector<ShotHit> out;
    out.reserve(hits.size());
    std::vector<sim::ScenePhysics::Strike> strikes;
    std::vector<usize> struck_by;
    for (const sim::BulletHit& hit : hits) {
        ShotHit& s = out.emplace_back();
        s.hit = hit;
        s.entity = hit.owner;
        s.piece = hit.piece;
        s.tree = m_forest.tree_of(hit.body).has_value();
        s.character = hit.character || m_physics.is_character_body(hit.body) || m_physics.ragdoll_bone(hit.body).has_value();
        if (hit.character && m_targets != nullptr) {
            // Named now: the map or the file may change before it is read.
            s.zone = m_targets->zone_name(hit.owner, hit.zone);
            s.bone = m_targets->bone_name(hit.owner, hit.bone);
        } else if (const auto bone = m_physics.ragdoll_bone(hit.body); bone && ragdoll_joint) {
            s.bone = ragdoll_joint(static_cast<world::EntityId>(hit.owner), bone->bone);
            const world::Entity* e = m_scene_at != nullptr ? m_scene_at->find_here(static_cast<world::EntityId>(hit.owner)) : nullptr;
            if (!s.bone.empty() && e != nullptr && m_targets != nullptr) {
                const sim::HitZoneMap& map = m_targets->zones(e->mesh);
                const u16 zone = map.zone_of(s.bone);
                if (zone < map.rules.size()) s.zone = map.rules[zone].zone;
            }
        }
        if (!apply) continue;
        m_physics.add_impulse(hit.body, hit.impulse, hit.point); // dynamic bodies only
        if (hit.owner != 0 && !s.character && !s.tree && stand_in(hit.body) == 0 && hit.energy > 0.0f && m_scene_at != nullptr) {
            m_marks.add(*m_scene_at, m_bodies,
                        {static_cast<world::EntityId>(hit.owner), hit.piece, hit.point, hit.normal, hit.energy * blow_per_joule, true});
        }
        if (hit.owner != 0 && hit.piece && hit.energy > 0.0f) {
            strikes.push_back({hit.owner, *hit.piece, hit.energy * blow_per_joule, hit.direction, 0.0f, 0.0f, hit.point});
            struck_by.push_back(out.size() - 1);
        }
    }
    if (!strikes.empty()) {
        const std::vector<usize> loosened = m_bodies.strike(strikes);
        for (usize k = 0; k < loosened.size(); ++k) out[struck_by[k]].loosened = loosened[k];
    }
    for (const ShotHit& s : out) m_recent.push_back(s);
    while (m_recent.size() > k_kept_hits) m_recent.pop_front();
    if (apply && on_hits && !out.empty()) on_hits(out);
    return out;
}

void PhysicsState::set_destruction(const DestructionQuality& quality) {
    m_destruction = quality;
    m_bodies.set_settings(quality.physics(body_settings()));
    m_marks.set_share(quality.amounts().marks);
}

void PhysicsState::take_hits() {
    if (!m_ballistics.hits().empty()) take(m_ballistics.hits(), true);
}

void PhysicsState::take_splashes() {
    const std::vector<sim::WaterEntry>& entries = m_physics.water_entries();
    if (entries.empty()) return;
    m_water_entries += entries.size();
    if (on_splashes) on_splashes(entries);
}

void PhysicsState::add_blow(const Blow& blow) {
    if (m_blows.size() >= k_most_blows) m_blows.erase(m_blows.begin(), m_blows.begin() + static_cast<std::ptrdiff_t>(k_most_blows / 4));
    m_blows.push_back(blow);
    ++m_blow_counts[static_cast<usize>(blow.kind)];
}

void PhysicsState::shove(world::EntityId from, const sim::RayHit& on, const Vec3& way, float impulse, float speed) {
    if (!m_on || !std::isfinite(impulse) || !(impulse > 0.0f)) return;
    const sim::ScenePhysics::Owner owner = m_bodies.owner_of(on.body, on.part);
    if (owner.entity == 0 || !owner.piece) return;
    add_blow({BlowKind::limb, from, on.point, 0.0f, impulse, way, true});
    if (m_scene_at != nullptr) m_marks.add(*m_scene_at, m_bodies, {owner.entity, owner.piece, on.point, way * -1.0f, impulse, false});
    const sim::ScenePhysics::Strike strike{owner.entity, *owner.piece, impulse, way, speed, 0.0f, on.point};
    m_bodies.strike(std::span<const sim::ScenePhysics::Strike>(&strike, 1));
}

void PhysicsState::after_step(u32 steps) {
    for (const sim::ContactHit& h : m_physics.hits()) {
        if (!h.striker) continue;
        add_blow({BlowKind::limb, h.bump ? static_cast<world::EntityId>(h.user) : stand_in(h.a), h.point, 0.0f, h.impulse, h.normal, h.pressed});
    }
    // What hit what, marked before it may break (m_bodies.update_poses).
    m_marks.begin_frame();
    if (m_scene_at != nullptr) {
        for (const sim::ContactHit& h : m_physics.hits()) {
            const auto mark = [&](sim::BodyId body, u32 part, const Vec3& out) {
                const sim::ScenePhysics::Owner on = m_bodies.owner_of(body, part);
                if (on.entity != 0) m_marks.add(*m_scene_at, m_bodies, {on.entity, on.piece, h.point, out, h.impulse, false});
            };
            // (A person run into brick leaves no crack in it.)
            if (h.bump && !felt(m_bodies.owner_of(h.b, h.part_b), h.b, h.impulse)) continue;
            mark(h.b, h.part_b, h.normal * -1.0f); // (the normal runs from a to b: out of b is back)
            if (!h.striker) mark(h.a, h.part_a, h.normal);
            if (h.striker || !(h.impulse >= k_least_knock)) continue;
            const auto is_ground = [&](sim::BodyId body, u32 part) {
                return stand_in(body) == 0 && !m_bodies.owns(body) && m_bodies.owner_of(body, part).entity == 0 && !m_forest.tree_of(body) &&
                       !m_physics.is_character_body(body) && !m_physics.ragdoll_bone(body);
            };
            if (!is_ground(h.b, h.part_b) && !is_ground(h.a, h.part_a)) continue;
            if (m_knocks.size() >= k_dents_kept) m_knocks.erase(m_knocks.begin());
            m_knocks.push_back({h.point, h.impulse});
        }
    }
    take_splashes();
    m_wet.after_step(m_physics, static_cast<double>(steps) * sim::PhysicsWorld::k_step_seconds);
    m_movers.after_step(m_physics, steps);
}

void PhysicsState::set_hit_targets(const HitTargets* targets) {
    m_targets = targets;
    m_ballistics.hit_shapes = targets != nullptr ? &targets->shapes() : nullptr;
}

sim::BulletId PhysicsState::fire(const sim::Shot& shot) {
    if (!m_on) return sim::k_no_bullet;
    return m_ballistics.fire(shot);
}

std::vector<PhysicsState::ShotHit> PhysicsState::resolve(const sim::Shot& shot) {
    return take(m_ballistics.resolve(shot), m_on);
}

namespace {
// Whether a mesh path names wood that can be drawn cut (MeshLibrary::Mesh::chop: an assembly
// with a trunk): by its name alone, so the simulation need not wait for the mesh to be read.
bool cuttable_wood(std::string_view mesh) {
    if (mesh.starts_with("@assembly/")) return mesh.ends_with("/wood");
    return mesh.find(".assembly") != std::string_view::npos;
}
} // namespace

bool PhysicsState::can_be_drawn_cut(const world::ScatterItem& item, const world::Scene* scene) const {
    const auto wood = [this](std::string_view mesh) {
        if (!cuttable_wood(mesh)) return false;
        // (Read already: whether it has a trunk to cut. Else as its name says.)
        const std::optional<bool> known = has_cut_meshes ? has_cut_meshes(mesh) : std::nullopt;
        return known.value_or(true);
    };
    if (item.shape == world::Shape::mesh) return wood(item.mesh);
    if (item.shape != world::Shape::kit || scene == nullptr) return false;
    const world::Kit* kit = scene->find_kit(item.kit);
    return kit != nullptr && std::any_of(kit->pieces.begin(), kit->pieces.end(), [&](const world::KitPiece& piece) {
        return piece.shape == world::Shape::mesh && wood(piece.mesh);
    });
}

std::vector<sim::TreeSpot> PhysicsState::trees_of(const ScatterPlacer::Cell& placed, const world::Scene* scene) const {
    std::vector<sim::TreeSpot> out;
    const ScatterPlacer::Layers& layers = *placed.layers;
    // Per item: can it be drawn cut (a mesh, or a piece of its kit)?
    std::vector<std::vector<i8>> cuttable(layers.size());
    const auto cut = [&](u32 layer, u32 index, const world::ScatterItem& item) {
        std::vector<i8>& known = cuttable[layer];
        if (known.size() < layers[layer].items.size()) known.resize(layers[layer].items.size(), -1);
        if (known[index] < 0) known[index] = can_be_drawn_cut(item, scene) ? 1 : 0;
        return known[index] == 1;
    };
    for (u32 k = 0; k < placed.points.size(); ++k) {
        const world::ScatterPoint& p = placed.points[k];
        if (p.layer >= layers.size() || p.item >= layers[p.layer].items.size()) continue;
        const world::ScatterItem& item = layers[p.layer].items[p.item];
        if (!item.tree) continue;
        const float scale = p.transform.scale.x; // uniform
        sim::TreeSpot& s = out.emplace_back();
        s.point = k;
        s.at = p.transform;
        s.trunk_radius = item.tree->trunk_radius * scale;
        s.height = item.tree->height * scale;
        s.buried = item.sink * scale;
        const float strength = item.tree->strength > 0.0f ? item.tree->strength : world::k_default_tree_strength;
        s.strength = strength * scale * scale;
        if (cut(p.layer, p.item, item)) {
            s.chop_at = geometry::k_chop_height * scale; // (where its chop meshes are cut: MeshLibrary::Mesh::chop)
            s.log_length = geometry::k_log_length;
            s.snap = item.tree->snap;
            s.breaks = item.tree->breaks;
            s.break_at = -1.0f; // (its mesh says where: tree_breaks_at, asked when it is about to)
        } else {
            s.chop_at = -1.0f; // drawn whole: an axe fells it whole
        }
    }
    return out;
}

std::optional<float> PhysicsState::tree_breaks_at(world::CellCoord cell, u32 point) const {
    const ScatterPlacer::Cell* placed = m_scatter != nullptr ? m_scatter->find(cell) : nullptr;
    if (!break_height || placed == nullptr || placed->serial != m_forest.serial(cell) || point >= placed->points.size()) return std::nullopt;
    const world::ScatterPoint& p = placed->points[point];
    const ScatterPlacer::Layers& layers = *placed->layers;
    if (p.layer >= layers.size() || p.item >= layers[p.layer].items.size()) return std::nullopt;
    const world::ScatterItem& item = layers[p.layer].items[p.item];
    const float scale = p.transform.scale.x;
    if (item.shape == world::Shape::mesh) {
        const std::optional<float> at = break_height(item.mesh);
        return at ? std::optional<float>(*at * scale) : std::nullopt;
    }
    const world::Kit* kit = item.shape == world::Shape::kit && m_scene_at != nullptr ? m_scene_at->find_kit(item.kit) : nullptr;
    if (kit == nullptr) return std::nullopt;
    for (const world::KitPiece& piece : kit->pieces) { // (its wood: the one with a height)
        if (piece.shape != world::Shape::mesh || !cuttable_wood(piece.mesh)) continue;
        if (const std::optional<float> at = break_height(piece.mesh); at && *at > 0.0f) {
            return (static_cast<float>(piece.transform.position.y) + *at * piece.transform.scale.y) * scale;
        }
    }
    return std::nullopt;
}

void PhysicsState::give(world::CellCoord cell, const ScatterPlacer::Cell& placed) {
    const world::CellDamage* kept = m_scene_at != nullptr ? m_scene_at->shown_damage_in(cell) : nullptr;
    m_forest.set_cell(cell, placed.serial, trees_of(placed, m_scene_at), kept != nullptr ? kept->trees : std::vector<world::KeptTree>{});
}

void PhysicsState::follow_kept(const world::Scene& scene, u64* looked) {
    if (m_scatter == nullptr) return;
    const auto differs = [&](world::CellCoord c) {
        const world::CellDamage* kept = scene.shown_damage_in(c);
        const std::vector<world::KeptTree>* had = m_forest.records(c);
        const usize now = kept != nullptr ? kept->trees.size() : 0;
        if (had == nullptr) return now > 0;
        return now == 0 ? !had->empty() : !(*had == kept->trees);
    };
    if (scene.damage_edits() != m_damage_edits) {
        m_damage_edits = scene.damage_edits();
        // Cells the forest knows: given again now (keep_damage, an undo: what
        // falls stops where it is, what was kept goes, the same frame).
        for (const world::CellCoord c : m_forest.cells()) {
            if (!differs(c)) continue;
            if (const ScatterPlacer::Cell* placed = m_scatter->find(c)) {
                give(c, *placed);
            } else {
                m_kept_waiting.insert(c);
            }
        }
        // Others (streamed in, or not placed yet): within the feed's budget, when placed.
        for (const world::Damage* layer : {&scene.damage(), &scene.game_damage()}) {
            for (const auto& [c, d] : *layer) {
                if (!d.trees.empty() && m_forest.records(c) == nullptr) m_kept_waiting.insert(c);
            }
        }
    }
    std::erase_if(m_kept_waiting, [&](world::CellCoord c) {
        if (!differs(c)) return true;
        const ScatterPlacer::Cell* placed = m_scatter->find(c);
        if (placed == nullptr) return false; // given once it is placed
        if (looked != nullptr) {
            if (*looked > 0 && *looked + placed->points.size() > points_per_feed) return false;
            *looked += placed->points.size();
        }
        give(c, *placed);
        return true;
    });
}

void PhysicsState::notice_scene(const world::Scene& scene) {
    m_scene_at = &scene;
    if (scene.identity() == m_scene) return;
    m_scene = scene.identity();
    m_damage_edits = ~u64{0};
    m_kept_waiting.clear();
    m_dust.clear();
    m_ballistics.clear();
    m_recent.clear();
    m_drips.clear();
    m_wet.clear(); // (its bodies' ids made again)
    m_movers.clear();
    m_marks.clear();
    m_blows.clear();
    m_ground.forget(); // another scene's ground
    m_crush.clear(m_crushed);
    m_water_left.clear(); // (and the water left on it)
    m_drive_last.clear(); // (ScenePhysics::clear forgets what it drove)
    m_rivers_run.clear();
    m_water_lifted = false;
    m_game_ground.forget();
    m_restore_ground = false;
    // The scene's bodies and the trunks all go: the world cleared whole
    // (off the frame) when they are all it holds, the trunks' ids forgotten.
    // (Ragdolls' bones go with a world cleared whole: their owner sees
    // PhysicsWorld::clears move, and lets them go itself otherwise.)
    if (m_bodies.clear(m_forest.bodies() + m_physics.ragdoll_bones())) {
        m_forest.forget();
    } else {
        m_forest.clear();
    }
}

void PhysicsState::set_mesh_shapes(MeshCollision* shapes) {
    m_mesh_shapes = shapes;
    m_bodies.set_mesh_shapes(shapes);
}

void PhysicsState::set_simulating(bool on) {
    if (on == m_on) return;
    m_on = on;
    m_blows.clear();
    m_blow_counts[0] = m_blow_counts[1] = 0;
    if (on) {
        ++m_runs;
        m_physics.wake_in_water(); // (the water kept while editing woke nothing: what it reaches floats now)
    }
    if (!on) {
        // (Driven bodies let go first: made again where the scene has them, as everything is now.)
        if (m_scene_at != nullptr && m_bodies.driven_count() != 0) m_bodies.set_driven(*m_scene_at, {});
        m_drive_last.clear();
        m_bodies.reset_poses();
        m_forest.reset();
        m_dust.clear();
        m_ballistics.clear();
        m_drips.clear();
        m_wet.clear(); // (the bodies back where they were: dry)
        m_movers.clear();
        m_marks.clear();
        m_restore_ground = true; // with the scene, at the next update
    }
}

void PhysicsState::drive_posed(const world::Scene& scene, const std::unordered_map<world::EntityId, world::Transform>& posed,
                               double seconds) {
    m_drive_ids.clear();
    if (m_on) {
        for (const auto& [id, pose] : posed) {
            const world::Entity* e = scene.find(id);
            // (Kits stay fixed; a body none has nothing to drive.)
            if (e != nullptr && e->body != world::BodyKind::none && e->shape != world::Shape::kit) m_drive_ids.push_back(id);
        }
    }
    if (m_drive_ids.empty() && m_bodies.driven_count() == 0) {
        m_drive_last.clear();
        return;
    }
    m_bodies.set_driven(scene, m_drive_ids);
    std::erase_if(m_drive_last, [&](const auto& kept) { return !m_bodies.driven(kept.first); });
    for (const world::EntityId id : m_drive_ids) {
        const world::Transform& pose = posed.at(id);
        const auto last = m_drive_last.find(id);
        // Faster than k_drive_jump_speed over the frame (a cut, a loop going round): there at once.
        const bool jump = last != m_drive_last.end() &&
                          length(pose.position - last->second) > std::max(k_drive_jump_least, k_drive_jump_speed * std::max(seconds, 0.0));
        (void)m_bodies.drive(id, pose, jump);
        // (Also while its kinematic body waits to be made: a cut on the frame it is first moved is seen.)
        m_drive_last[id] = pose.position;
    }
}

void PhysicsState::feed_forest(const world::Scene& scene, const ScatterPlacer& scatter, const DVec3& camera) {
    notice_scene(scene);
    m_camera = camera;
    m_scatter = &scatter;
    m_bodies.set_camera(camera);
    u64 looked = 0;
    // Within the budget (one cell at least).
    const auto fits = [&](const ScatterPlacer::Cell& placed) {
        return looked == 0 || looked + placed.points.size() <= points_per_feed;
    };
    const auto give_cell = [&](world::CellCoord c, const ScatterPlacer::Cell& placed) {
        give(c, placed);
        looked += placed.points.size();
    };
    follow_kept(scene, &looked);
    // Cells known whose placement went, or changed (a cell with fallen
    // trees is given again wherever it is: they stay down where they stand).
    for (const world::CellCoord c : m_forest.cells()) {
        const ScatterPlacer::Cell* placed = scatter.find(c);
        if (placed == nullptr) {
            m_forest.remove_cell(c);
        } else if (placed->serial != m_forest.serial(c)) {
            if (m_forest.fallen_in(c) > 0 || (m_forest.wants(c, camera) && fits(*placed))) {
                give_cell(c, *placed);
            } else {
                m_forest.remove_cell(c); // given again when in reach
            }
        }
    }
    // Cells in reach not given yet, nearest first.
    const double reach = m_forest.settings().radius + world::k_cell_size;
    const world::CellCoord lo = world::cell_of({camera.x - reach, 0.0, camera.z - reach});
    const world::CellCoord hi = world::cell_of({camera.x + reach, 0.0, camera.z + reach});
    std::vector<std::pair<double, world::CellCoord>> wanted;
    for (i32 z = lo.z; z <= hi.z; ++z) {
        for (i32 x = lo.x; x <= hi.x; ++x) {
            const world::CellCoord c{x, z};
            if (!m_forest.wants(c, camera)) continue;
            const ScatterPlacer::Cell* placed = scatter.find(c);
            if (placed == nullptr || placed->serial == m_forest.serial(c)) continue;
            const double dx = (x + 0.5) * world::k_cell_size - camera.x;
            const double dz = (z + 0.5) * world::k_cell_size - camera.z;
            wanted.push_back({dx * dx + dz * dz, c});
        }
    }
    std::sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : (a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x);
    });
    for (const auto& [d, c] : wanted) {
        const ScatterPlacer::Cell& placed = *scatter.find(c);
        if (!fits(placed)) break;
        give_cell(c, placed);
    }
}

void PhysicsState::refresh_forest(const world::Scene& scene, const ScatterPlacer& scatter) {
    notice_scene(scene);
    for (const world::CellCoord c : m_forest.cells()) {
        const ScatterPlacer::Cell* placed = scatter.find(c);
        if (placed == nullptr || placed->serial == m_forest.serial(c) || m_forest.fallen_in(c) == 0) continue;
        give(c, *placed);
    }
}

void PhysicsState::restore_ground(world::Scene& scene) {
    if (!m_restore_ground) return;
    m_restore_ground = false;
    m_ground.restore(scene.terrain);
    m_crush.clear(m_crushed); // (the foliage stands whole again with the ground)
    lift_water(scene); // (the water left on the dented ground goes with it)
    m_water_left.clear();
    m_rivers_run.clear();
    m_water_lifted = false;
}

namespace {
world::Water* river_named(world::Scene& scene, const std::string& name) {
    const auto it = std::ranges::find_if(scene.water, [&](const world::Water& w) {
        return w.kind == world::WaterKind::river && w.name == name;
    });
    return it == scene.water.end() ? nullptr : &*it;
}
} // namespace

bool PhysicsState::run_river(world::Scene& scene, const std::string& name, std::span<const world::RiverPoint> path) {
    notice_scene(scene);
    restore_ground(scene);
    if (!m_on || m_water_lifted || path.size() < 2 || path.size() > world::k_max_water_points) return false;
    world::Water* river = river_named(scene, name);
    const auto run = std::ranges::find_if(m_rivers_run, [&](const RiverRun& r) { return r.name == name; });
    if (river == nullptr || (run != m_rivers_run.end() && river->path != run->running)) {
        if (run != m_rivers_run.end()) m_rivers_run.erase(run); // (gone, or its author's again)
        return false;
    }
    if (run == m_rivers_run.end()) {
        m_rivers_run.push_back({name, river->path, {path.begin(), path.end()}});
    } else {
        run->running.assign(path.begin(), path.end()); // (their room kept)
    }
    river->path.assign(path.begin(), path.end());
    m_physics.set_water_levels(scene.water, static_cast<usize>(river - scene.water.data()));
    return true;
}

void PhysicsState::settle_river(world::Scene& scene, const std::string& name) {
    const auto run = std::ranges::find_if(m_rivers_run, [&](const RiverRun& r) { return r.name == name; });
    if (run == m_rivers_run.end()) return;
    if (!m_water_lifted) {
        if (world::Water* river = river_named(scene, name); river != nullptr && river->path == run->running) {
            river->path = run->saved;
            m_physics.set_water_levels(scene.water, static_cast<usize>(river - scene.water.data()));
        }
    }
    m_rivers_run.erase(run);
}

const std::vector<world::RiverPoint>* PhysicsState::river_as_saved(const std::string& name) const {
    const auto run = std::ranges::find_if(m_rivers_run, [&](const RiverRun& r) { return r.name == name; });
    return run == m_rivers_run.end() ? nullptr : &run->saved;
}

void PhysicsState::leave_water(world::Scene& scene, std::vector<world::Water> lakes) {
    notice_scene(scene);
    restore_ground(scene);
    if (!m_on || m_water_lifted) return;
    for (world::Water& lake : lakes) {
        const auto named = [&](const world::Water& w) { return w.name == lake.name; };
        if (scene.water.size() >= world::k_max_waters || std::ranges::any_of(scene.water, named)) continue;
        scene.water.push_back(lake);
        m_water_left.push_back(std::move(lake));
    }
}

usize PhysicsState::take_left(world::Scene& scene, std::span<const std::string> names, bool on_game_ground) {
    notice_scene(scene);
    usize gone = 0;
    const std::vector<world::CellCoord> tiles =
        on_game_ground && !m_water_left.empty() ? m_game_ground.ours_tiles(scene.terrain) : std::vector<world::CellCoord>{};
    const auto on_tiles = [&](const world::Water& left) {
        return std::ranges::any_of(left.outline, [&](const world::WaterPoint& p) {
            return std::ranges::find(tiles, world::cell_of(DVec3{p.x, 0.0, p.z})) != tiles.end();
        });
    };
    std::erase_if(m_water_left, [&](const world::Water& left) {
        if (std::ranges::find(names, left.name) == names.end() && !on_tiles(left)) return false;
        // (As lift_water takes them: the physics follows the scene's water.)
        const auto it = std::ranges::find(scene.water, left);
        if (it != scene.water.end()) scene.water.erase(it);
        ++gone;
        return true;
    });
    return gone;
}

bool PhysicsState::raise_left(world::Scene& scene, const std::string& name, float level,
                              std::vector<world::WaterPoint> outline, bool wake) {
    notice_scene(scene);
    restore_ground(scene);
    if (!m_on || m_water_lifted || outline.size() < 3 || outline.size() > world::k_max_water_points) return false;
    const auto left = std::ranges::find_if(m_water_left, [&](const world::Water& w) { return w.name == name; });
    if (left == m_water_left.end()) return false;
    const auto it = std::ranges::find(scene.water, *left);
    if (it == scene.water.end()) {
        m_water_left.erase(left); // (its author's now, or gone)
        return false;
    }
    left->level = level;
    left->outline = std::move(outline);
    it->level = level;
    it->outline = left->outline;
    m_physics.set_water_levels(scene.water, static_cast<usize>(it - scene.water.begin()), wake);
    return true;
}

// Those of them still in the scene as they were left (one edited or
// removed since is the scene's own now: forgotten), each with its place
// among the scene's water, to go back to.
void PhysicsState::lift_water(world::Scene& scene) {
    if (m_water_lifted) return;
    m_water_left_at.clear();
    std::erase_if(m_water_left, [&](const world::Water& left) {
        const auto it = std::ranges::find(scene.water, left);
        if (it == scene.water.end()) return true;
        m_water_left_at.push_back(static_cast<usize>(it - scene.water.begin()));
        scene.water.erase(it);
        return false;
    });
    // Rivers run at other levels: as saved (one whose author changed it since is forgotten).
    std::erase_if(m_rivers_run, [&](const RiverRun& run) {
        world::Water* river = river_named(scene, run.name);
        if (river == nullptr || river->path != run.running) return true;
        river->path = run.saved;
        return false;
    });
    m_water_lifted = true;
}

// Back where they were, the last lifted first (each place was counted with
// the ones before it gone already); past the end now, at the end.
void PhysicsState::put_back_water(world::Scene& scene) {
    if (!m_water_lifted) return;
    m_water_lifted = false;
    for (usize k = m_water_left.size(); k-- > 0;) {
        const world::Water& left = m_water_left[k];
        const auto named = [&](const world::Water& w) { return w.name == left.name; };
        if (scene.water.size() >= world::k_max_waters || std::ranges::any_of(scene.water, named)) {
            m_water_left.erase(m_water_left.begin() + static_cast<std::ptrdiff_t>(k));
            continue;
        }
        const usize at = k < m_water_left_at.size() ? std::min(m_water_left_at[k], scene.water.size())
                                                    : scene.water.size();
        scene.water.insert(scene.water.begin() + static_cast<std::ptrdiff_t>(at), left);
    }
    m_water_left_at.clear();
    std::erase_if(m_rivers_run, [&](const RiverRun& run) {
        world::Water* river = river_named(scene, run.name);
        if (river == nullptr || river->path != run.saved) return true;
        river->path = run.running;
        return false;
    });
}

namespace {
void sort_cells(std::vector<world::CellCoord>& cells) {
    std::sort(cells.begin(), cells.end(), [](world::CellCoord a, world::CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
}
} // namespace

usize PhysicsState::dent(world::Scene& scene, const world::Dent& dent, const DVec3& at) {
    notice_scene(scene);
    restore_ground(scene); // (stopped and started again since: that first)
    std::vector<world::CellCoord> changed;
    m_ground.dent(scene.terrain, dent, at.x, at.z, changed);
    m_crush.press(dent, at.x, at.z, m_crushed, &m_jobs); // (foliage bends where the ground did not change too)
    if (m_crushed.size() > 4 * world::k_max_crush_tiles) sort_cells(m_crushed); // (nobody taking them: kept short)
    if (!changed.empty()) {
        if (m_dents.size() == k_dents_kept) {
            m_dents.erase(m_dents.begin());
        }
        m_dents.push_back({dent, at.x, at.z});
    }
    // A crater throws up the ground it was.
    if (!changed.empty() && dent.stamp == nullptr && dent.stretch <= 1.0f && dent.radius >= 2.0) {
        const float r = std::clamp(static_cast<float>(0.8 * dent.radius), 2.0f, 60.0f);
        const std::optional<double> ground = scene.terrain.height_at(at.x, at.z);
        m_dust.emit({at.x, ground.value_or(at.y) + 0.4 * r, at.z}, r, 1.2f / r, sim::k_dust_earth, sim::DustSource::ground,
                    0.4f * r);
    }
    return changed.size();
}

std::vector<world::CellCoord> PhysicsState::take_crushed() {
    std::vector<world::CellCoord> out;
    out.swap(m_crushed);
    sort_cells(out);
    return out;
}

usize PhysicsState::wear_ground(world::Scene& scene, double x, double z, float spacing, u32 cells,
                                std::span<const float> delta, u32 i0, u32 j0, u32 i1, u32 j1) {
    notice_scene(scene);
    restore_ground(scene);
    if (!m_on || m_as_saved != 0 || cells < 2 || !(spacing > 0.0f) || scene.terrain.empty() ||
        delta.size() != static_cast<usize>(cells) * cells || !std::isfinite(x) || !std::isfinite(z) ||
        std::abs(x) > 1.0e9 || std::abs(z) > 1.0e9) {
        return 0;
    }
    i1 = std::min(i1, cells - 1);
    j1 = std::min(j1, cells - 1);
    if (i1 < i0 || j1 < j0) return 0;
    const double s = scene.terrain.spacing(), q = static_cast<double>(spacing);
    const i64 n = scene.terrain.samples();
    // The samples that those cells' moves reach: between the middles of the cells beside them.
    const double x0 = x + 0.5 * q, z0 = z + 0.5 * q;
    const double reach = std::max(q, 0.5 * s);
    const i64 a0 = static_cast<i64>(std::ceil((x0 + i0 * q - reach) / s)), a1 = static_cast<i64>(std::floor((x0 + i1 * q + reach) / s));
    const i64 b0 = static_cast<i64>(std::ceil((z0 + j0 * q - reach) / s)), b1 = static_cast<i64>(std::floor((z0 + j1 * q + reach) / s));
    const auto tile_of = [n](i64 sample) { return sample >= 0 ? sample / n : -((-sample + n - 1) / n); };
    const double last = static_cast<double>(cells - 1);
    // What a sample takes.
    const auto moved_at = [&](double u, double v) { // (in cells, from the first cell's middle)
        if (s > q) {
            // Coarser ground: the mean of the cells whose middles lie in the sample's own square.
            const double half = 0.5 * s / q;
            const i64 ua = static_cast<i64>(std::ceil(u - half)), ub = static_cast<i64>(std::ceil(u + half)) - 1;
            const i64 va = static_cast<i64>(std::ceil(v - half)), vb = static_cast<i64>(std::ceil(v + half)) - 1;
            double sum = 0.0;
            for (i64 b = std::max<i64>(va, 0); b <= std::min<i64>(vb, cells - 1); ++b) {
                for (i64 a = std::max<i64>(ua, 0); a <= std::min<i64>(ub, cells - 1); ++a) {
                    sum += static_cast<double>(delta[static_cast<usize>(b) * cells + static_cast<usize>(a)]);
                }
            }
            return sum * (q * q) / (s * s);
        }
        if (u < 0.0 || v < 0.0 || u > last || v > last) return 0.0;
        const u32 a = std::min(static_cast<u32>(u), cells - 2), b = std::min(static_cast<u32>(v), cells - 2);
        const double fu = u - a, fv = v - b;
        const usize c = static_cast<usize>(b) * cells + a;
        return (1.0 - fv) * ((1.0 - fu) * delta[c] + fu * delta[c + 1]) +
               fv * ((1.0 - fu) * delta[c + cells] + fu * delta[c + cells + 1]);
    };
    usize changed = 0;
    world::Terrain::Heights heights;
    for (i64 cz = tile_of(b0); cz <= tile_of(b1); ++cz) {
        for (i64 cx = tile_of(a0); cx <= tile_of(a1); ++cx) {
            const world::CellCoord cell{static_cast<i32>(cx), static_cast<i32>(cz)};
            const world::Terrain::Heights* now = scene.terrain.find(cell);
            if (now == nullptr) continue;
            bool any = false;
            for (i64 j = std::max(b0, cz * n); j <= std::min(b1, cz * n + n - 1); ++j) {
                for (i64 i = std::max(a0, cx * n); i <= std::min(a1, cx * n + n - 1); ++i) {
                    const double d = moved_at((static_cast<double>(i) * s - x0) / q, (static_cast<double>(j) * s - z0) / q);
                    if (!(std::abs(d) > 1.0e-5)) continue; // (or not a number)
                    if (std::isnan((*now)[static_cast<usize>((j - cz * n) * n + (i - cx * n))])) continue; // (a hole stays one)
                    if (!any) {
                        heights = *now;
                        any = true;
                    }
                    const usize at = static_cast<usize>((j - cz * n) * n + (i - cx * n));
                    heights[at] = std::clamp(heights[at] + static_cast<float>(d), -world::k_max_terrain_height,
                                             world::k_max_terrain_height);
                }
            }
            if (any && m_ground.press(scene.terrain, cell, std::move(heights))) {
                ++changed;
            }
            heights = {};
        }
    }
    return changed;
}

void PhysicsState::puff(const DVec3& at, float across) {
    if (!m_on || !std::isfinite(across) || !(across > 0.0f) || !std::isfinite(at.x) || !std::isfinite(at.y) ||
        !std::isfinite(at.z)) {
        return;
    }
    const float r = std::clamp(0.5f * across, 0.5f, 60.0f);
    m_dust.emit({at.x, at.y + 0.4 * static_cast<double>(r), at.z}, r, 1.2f / r, sim::k_dust_earth, sim::DustSource::ground,
                0.4f * r);
}

bool PhysicsState::press_game_ground(world::Scene& scene, world::CellCoord cell, world::Terrain::Heights heights) {
    notice_scene(scene);
    restore_ground(scene);
    GIANT_ASSERT(m_as_saved == 0, "a game's ground pressed while the ground is lifted");
    const std::vector<world::CellCoord> dented = m_ground.ours_tiles(scene.terrain);
    if (std::find(dented.begin(), dented.end(), cell) == dented.end()) {
        return m_game_ground.press(scene.terrain, cell, std::move(heights));
    }
    // Dented by the simulation: the game's ground goes under the ground as
    // authored (never over the dents, which would make them its "before"),
    // and the dents there go (the game's ground wins the tile).
    m_ground.lift(scene.terrain);
    const bool pressed = m_game_ground.press(scene.terrain, cell, std::move(heights));
    m_ground.put_back(scene.terrain);
    return pressed;
}

bool PhysicsState::ground_can_go(const world::Terrain& terrain, world::CellCoord cell, u64 file_version) const {
    if (m_as_saved > 0 || m_restore_ground || file_version == 0) return false;
    u64 version = terrain.version(cell);
    bool any = false;
    if (const std::optional<u64> under = m_ground.under(terrain, cell)) {
        version = *under;
        any = true;
    }
    if (const std::optional<u64> under = m_game_ground.under_version(terrain, cell, version)) {
        version = *under;
        any = true;
    }
    return any && version == file_version;
}

void PhysicsState::ground_go(world::Terrain& terrain, world::CellCoord cell) {
    // The dents first (they lie over the game's ground), then the game's.
    m_ground.send_away(terrain, cell);
    m_game_ground.send_away(terrain, cell);
}

void PhysicsState::ground_forget(world::CellCoord cell) {
    m_ground.drop_away(cell);
    m_game_ground.drop_away(cell);
}

void PhysicsState::ground_back(world::Terrain& terrain, world::CellCoord cell) {
    m_game_ground.bring_back(terrain, cell);
    m_ground.bring_back(terrain, cell);
}

void PhysicsState::clear_game_ground(world::Scene& scene) {
    notice_scene(scene);
    restore_ground(scene);
    GIANT_ASSERT(m_as_saved == 0, "a game's ground cleared while the ground is lifted");
    if (m_game_ground.tiles() == 0) return;
    // The dents lifted over it, the game's ground put back as authored, and
    // the dents pressed in again where their tile is as they were made over
    // (those over the game's ground go with it).
    m_ground.lift(scene.terrain);
    // (Out with their cells: the dents over the game's ground there go with it, as the tiles in do.)
    for (const world::CellCoord c : m_game_ground.away_cells()) m_ground.drop_away(c);
    m_game_ground.restore(scene.terrain);
    m_ground.put_back(scene.terrain);
}

std::unordered_map<world::CellCoord, world::Terrain::Heights, world::CellCoordHash> PhysicsState::ground_now(world::Scene& scene) {
    notice_scene(scene);
    restore_ground(scene);
    std::unordered_map<world::CellCoord, world::Terrain::Heights, world::CellCoordHash> out;
    for (const world::GroundDamage* layer : {&m_game_ground, &m_ground}) {
        for (const world::CellCoord c : layer->ours_tiles(scene.terrain)) out.emplace(c, *scene.terrain.find(c));
    }
    // And those out with their cells, as they were when they went (the dents' over the game's).
    for (const world::GroundDamage* layer : {&m_game_ground, &m_ground}) {
        for (const world::CellCoord c : layer->away_cells()) out[c] = *layer->away(c);
    }
    return out;
}

world::Damage PhysicsState::game_damage_now(world::Scene& scene) {
    notice_scene(scene);
    follow_kept(scene, nullptr); // the forest holds the shown trees as they are
    world::Damage next = scene.game_damage();
    // A cell the bodies or the forest add to starts as it shows now (a game cell is shown whole:
    // the kept records the bodies or the forest do not report must not be lost).
    const auto cell = [&](world::CellCoord c) -> world::CellDamage& {
        const auto it = next.find(c);
        if (it != next.end()) return it->second;
        const world::CellDamage* kept = scene.damage_in(c);
        return next.emplace(c, kept != nullptr ? *kept : world::CellDamage{}).first->second;
    };
    const auto placed_as = [&](const world::KeptKit& k) {
        const world::Entity* e = scene.find_here(k.entity);
        return e != nullptr && e->shape == world::Shape::kit && e->kit == k.kit && e->transform.position == k.position &&
               e->transform.rotation == k.rotation && e->transform.scale == k.scale && scene.cut_as(k);
    };
    // The broken placements as the bodies have them (only those in the scene as they are placed now).
    for (world::KeptKit& k : m_bodies.damage()) {
        if (!placed_as(k)) continue;
        std::vector<world::KeptKit>& kits = cell(world::cell_of(k.position)).kits;
        const auto same = std::find_if(kits.begin(), kits.end(), [&](const world::KeptKit& x) { return x.entity == k.entity; });
        if (same != kits.end()) {
            *same = std::move(k);
        } else {
            kits.push_back(std::move(k));
        }
    }
    // The fallen trees of every cell the forest knows (those in the scene now).
    for (auto& [c, trees] : m_forest.damage()) {
        if (scene.terrain.find(c) == nullptr) continue;
        std::erase_if(trees, [c](const world::KeptTree& t) { return !(world::cell_of({t.x, 0.0, t.z}) == c); });
        if (trees.empty() && next.find(c) == next.end() && scene.damage_in(c) == nullptr) continue;
        cell(c).trees = std::move(trees);
    }
    for (auto it = next.begin(); it != next.end();) {
        // Records whose placement is there but moved or changed since apply no more.
        std::erase_if(it->second.kits, [&](const world::KeptKit& k) { return scene.find_here(k.entity) != nullptr && !placed_as(k); });
        world::sort_damage(it->second);
        // A cell not the game's that shows only what the world keeps there is the world's: not saved.
        const world::CellDamage* kept = scene.game_damage_in(it->first) == nullptr ? scene.damage_in(it->first) : nullptr;
        const bool only_kept = kept != nullptr && *kept == it->second;
        it = it->second.empty() || only_kept ? next.erase(it) : std::next(it);
    }
    return next;
}

PhysicsState::KeptDamage PhysicsState::keep_damage(world::Scene& scene, std::span<const world::Kit> not_kept) {
    notice_scene(scene);
    restore_ground(scene); // (stopped since: that ground is not this simulation's)
    follow_kept(scene, nullptr); // the forest holds the scene's kept trees as they are
    KeptDamage out;
    world::Damage next = scene.damage();
    std::unordered_set<world::CellCoord, world::CellCoordHash> touched;
    // Records whose placement is there but moved or changed since: they no
    // longer apply, and go.
    for (auto& [c, d] : next) {
        const usize was = d.kits.size();
        std::erase_if(d.kits, [&](const world::KeptKit& k) {
            const world::Entity* e = scene.find_here(k.entity);
            return e != nullptr && (e->shape != world::Shape::kit || e->kit != k.kit ||
                                    !(e->transform.position == k.position) || !(e->transform.rotation == k.rotation) ||
                                    !(e->transform.scale == k.scale) || !scene.cut_as(k));
        });
        if (d.kits.size() != was) touched.insert(c);
    }
    // The broken placements as they are now.
    for (world::KeptKit& k : m_bodies.damage()) {
        // Only placements in the scene as the bodies have them (one streamed
        // out, moved or deleted since the last sync is not this damage's).
        const world::Entity* e = scene.find_here(k.entity);
        if (e == nullptr || e->shape != world::Shape::kit || e->kit != k.kit || !(e->transform.position == k.position) ||
            !(e->transform.rotation == k.rotation) || !(e->transform.scale == k.scale) || !scene.cut_as(k)) {
            continue;
        }
        if (std::any_of(not_kept.begin(), not_kept.end(), [&](const world::Kit& kit) { return kit.name == k.kit; })) {
            ++out.kits_not_kept; // (a mod's pieces: a record of them is not the world's to hold)
            continue;
        }
        const world::CellCoord c = world::cell_of(k.position);
        std::vector<world::KeptKit>& kits = next[c].kits;
        const auto same = std::find_if(kits.begin(), kits.end(), [&](const world::KeptKit& x) { return x.entity == k.entity; });
        if (same != kits.end()) {
            *same = std::move(k);
        } else {
            kits.push_back(std::move(k));
        }
        touched.insert(c);
    }
    // The fallen trees of every cell the forest knows (its own trees only:
    // those standing in it).
    for (auto& [c, trees] : m_forest.damage()) {
        // (A cell streamed out since its placement was made: not in the scene now.)
        if (scene.terrain.find(c) == nullptr) continue;
        std::erase_if(trees, [c](const world::KeptTree& t) { return !(world::cell_of({t.x, 0.0, t.z}) == c); });
        const world::CellDamage* had = scene.damage_in(c);
        if (trees.empty() && (had == nullptr || had->trees.empty())) continue;
        next[c].trees = std::move(trees);
        touched.insert(c);
    }
    for (const world::CellCoord c : touched) {
        world::CellDamage d = next[c];
        world::sort_damage(d);
        const world::CellDamage* had = scene.damage_in(c);
        if (had == nullptr ? d.empty() : *had == d) continue;
        if (had != nullptr) out.before[c] = *had;
        if (!d.empty()) out.after[c] = d;
        scene.set_damage(c, std::move(d));
    }
    out.ground = m_ground.keep(scene.terrain);
    for (const auto& [c, d] : scene.damage()) {
        out.kits += d.kits.size();
        for (const world::KeptKit& k : d.kits) out.pieces += k.pieces.size();
        out.trees += d.trees.size();
    }
    follow_kept(scene, nullptr); // the trees laid as kept now (the kit placements follow with the scene's changes)
    return out;
}

PhysicsState::GroundAsSaved::GroundAsSaved(PhysicsState* physics, world::Scene& scene)
    : m_physics(physics), m_scene(scene) {
    if (m_physics == nullptr) return;
    if (m_physics->m_as_saved++ > 0) return; // lifted already
    m_physics->restore_ground(scene);
    // The dents first (they lie over the game's ground), then the game's.
    m_physics->m_ground.lift(scene.terrain);
    m_physics->m_game_ground.lift(scene.terrain);
    m_physics->lift_water(scene);
}

PhysicsState::GroundAsSaved::~GroundAsSaved() {
    if (m_physics == nullptr || --m_physics->m_as_saved > 0) return;
    m_physics->m_game_ground.put_back(m_scene.terrain);
    m_physics->m_ground.put_back(m_scene.terrain);
    m_physics->put_back_water(m_scene);
}

void PhysicsState::update(world::Scene& scene, const world::SceneChanges& changed, double seconds) {
    notice_scene(scene);
    restore_ground(scene);
    m_bodies.sync(scene, changed.ids, changed.all);
    m_forest.sync(m_camera);
    sync_water(scene); // (simulating or not: the water is heard while editing too)
    if (!m_on) return;
    after_step(m_physics.step(seconds));
    m_crush.stand(static_cast<float>(seconds), m_crushed);
    m_bodies.update_poses();
    m_forest.after_step();
    m_ballistics.step(seconds);
    take_hits();
    m_dust.step(static_cast<float>(seconds), wind);
}

PhysicsState::ChopHit PhysicsState::chop(const DVec3& origin, const Vec3& direction, float reach, float damage) {
    ChopHit out;
    if (!m_on || !std::isfinite(reach) || !(reach > 0.0f)) return out;
    const auto hit = m_physics.raycast(origin, direction, static_cast<double>(reach));
    if (!hit) return out;
    out.hit = true;
    out.point = hit->point;
    const auto tree = m_forest.tree_of(hit->body);
    if (!tree) return out;
    out.cell = tree->cell;
    out.tree_point = tree->point;
    out.chop = m_forest.chop(tree->cell, tree->point, hit->point, direction, damage);
    out.tree = out.chop.hit;
    return out;
}

PhysicsState::Aim PhysicsState::aim(const DVec3& origin, const Vec3& direction, float reach, sim::BodyId ignore) const {
    Aim out;
    const Vec3 way = normalize_or_zero(direction);
    if (!std::isfinite(reach) || !(reach > 0.0f) || length(way) < 0.5f) return out;
    sim::PhysicsWorld::RayFilter filter;
    filter.accept = [this, ignore](sim::BodyId body, u64) { return body != ignore && !m_physics.is_character_body(body); };
    const auto hit = m_physics.raycast(origin, way, static_cast<double>(reach), filter);
    if (!hit) return out;
    out.hit = true;
    out.point = hit->point;
    out.normal = hit->normal;
    out.surface = surface_of(*hit);
    const sim::ScenePhysics::Owner owner = m_bodies.owner_of(hit->body, hit->part);
    out.entity = owner.entity;
    out.piece = owner.piece;
    out.body = hit->body;
    out.part = hit->part;
    return out;
}

PhysicsState::Swing PhysicsState::swing(const DVec3& origin, const Vec3& direction, float reach, float impulse, sim::BodyId ignore) {
    Swing out;
    if (!m_on || !std::isfinite(impulse) || !(impulse > 0.0f)) return out;
    static_cast<Aim&>(out) = aim(origin, direction, reach, ignore);
    if (!out.hit) return out;
    const Vec3 way = normalize_or_zero(direction);
    if (out.entity != 0 && m_scene_at != nullptr) {
        m_marks.add(*m_scene_at, m_bodies, {out.entity, out.piece, out.point, out.normal, impulse, false});
    }
    sim::BreakEvent told;
    told.kind = sim::BreakKind::landed;
    told.surface = out.surface;
    told.entity = out.entity;
    told.at = out.point;
    told.out = out.normal;
    told.spread = 0.08f;
    told.size = 0.25f;
    told.impulse = impulse;
    m_bodies.tell(told);
    add_blow({BlowKind::limb, 0, out.point, 0.0f, impulse, way, false});
    if (m_bodies.breaks(out.body, out.part) && out.piece) {
        const sim::ScenePhysics::Strike strike{out.entity, *out.piece, impulse, way, 4.0f, 0.0f, out.point};
        out.loosened = m_bodies.strike(std::span<const sim::ScenePhysics::Strike>(&strike, 1)).front();
        return out;
    }
    m_physics.add_impulse(out.body, way * impulse, out.point);
    out.loosened = m_bodies.knock(out.body, out.part, impulse, way);
    return out;
}

bool PhysicsState::felt(const sim::ScenePhysics::Owner& on, sim::BodyId body, float impulse) const {
    const world::Entity* e = m_scene_at != nullptr ? m_scene_at->find_here(on.entity) : nullptr;
    const world::Kit* kit = e != nullptr && on.piece && m_bodies.breaks(body) ? m_scene_at->kit_of(*e) : nullptr;
    if (kit == nullptr || *on.piece >= kit->pieces.size()) return impulse >= k_least_kick_mark;
    return impulse >= sim::ScenePhysics::k_least_wear_share * world::piece_strength(*kit, *on.piece);
}

PhysicsState::Kick PhysicsState::kick(world::EntityId from, const DVec3& origin, const Vec3& way, float reach, float impulse, float speed,
                                      Kicked& kicked, std::optional<Vec3> push) {
    Kick out;
    const Vec3 looks = normalize_or_zero(way);
    const Vec3 along = push ? normalize_or_zero(*push) : looks;
    if (!m_on || !std::isfinite(impulse) || !(impulse > 0.0f) || !std::isfinite(speed) || !(speed > 0.0f) ||
        !std::isfinite(reach) || !(reach > 0.0f) || !(length(looks) > 0.5f) || !(length(along) > 0.5f)) {
        return out;
    }
    sim::PhysicsWorld::RayFilter filter;
    filter.accept = [this, from, &kicked](sim::BodyId body, u64) {
        return stand_in(body) != from && !m_physics.is_character_body(body) && !(m_physics.ragdoll_bone(body) && m_physics.user(body) == from) &&
               std::find(kicked.loose.begin(), kicked.loose.end(), body) == kicked.loose.end();
    };
    // (A sheet may be met from behind.)
    const auto faces = [&looks](const Vec3& normal) { return dot(normal, looks) > 0.0f ? normal * -1.0f : normal; };
    // Through what gives, to what holds (a wall, what stood behind it, ...).
    for (u32 k = 0; k < k_most_kicked; ++k) {
        const std::optional<sim::RayHit> hit = m_physics.raycast(origin, looks, static_cast<double>(reach), filter);
        if (!hit) return out;
        const sim::ScenePhysics::Owner owner = m_bodies.owner_of(hit->body, hit->part);
        const float mass = m_physics.mass(hit->body);
        // (Over the ground, or a floor, its foot slides: that is no kick.)
        if (!(mass > 0.0f) && hit->normal.y > 0.7f) return out;
        if (!out.hit) {
            out.hit = true;
            out.point = hit->point;
            out.normal = hit->normal;
            out.surface = surface_of(*hit);
            out.entity = owner.entity;
            out.piece = owner.piece;
        }
        if (!kicked.told) {
            kicked.told = true;
            sim::BreakEvent told;
            told.kind = sim::BreakKind::landed;
            told.surface = out.surface;
            told.entity = out.entity;
            told.at = out.point;
            told.out = out.normal;
            told.spread = std::clamp(0.2f * reach, 0.05f, 4.0f);
            told.size = std::clamp(reach, 0.1f, 8.0f);
            // (Dust and chips as of a foot's worth of wall, however heavy the leg behind it: what breaks tells of itself.)
            told.impulse = std::min(impulse, k_most_kick_told);
            m_bodies.tell(told);
        }
        if (mass > 0.0f) {
            // (It had its blow, and is in the way still, whichever part of the foot met it first.)
            if (std::find(kicked.heavy.begin(), kicked.heavy.end(), hit->body) != kicked.heavy.end()) {
                out.held = true, out.held_at = hit->point, out.held_out = faces(hit->normal);
                return out;
            }
            // Loose: sent off no faster than the foot goes, whatever is behind it, and gone by.
            const std::optional<sim::BodyState> at = m_physics.state(hit->body);
            const float has = at ? dot(at->linear_velocity, along) : 0.0f;
            const float gives = std::min(impulse, mass * std::max(speed - has, 0.0f));
            if (gives > 0.0f) m_physics.add_impulse(hit->body, along * gives, hit->point);
            if (kicked.loose.size() + kicked.heavy.size() >= k_most_sent) return out;
            // (Far heavier than what is behind the foot: a car stops it. Not what it broke out itself.)
            const bool stops = !kicked.gave && mass * speed > k_stops * impulse;
            (stops ? kicked.heavy : kicked.loose).push_back(hit->body);
            out.loosened += m_bodies.knock(hit->body, hit->part, impulse, along);
            if (stops) {
                out.held = true, out.held_at = hit->point, out.held_out = faces(hit->normal);
                return out;
            }
            continue;
        }
        const std::pair<world::EntityId, u32> thing{owner.entity, owner.entity != 0 ? owner.piece.value_or(~0u) : hit->body};
        if (std::find(kicked.stood.begin(), kicked.stood.end(), thing) != kicked.stood.end()) {
            out.held = true, out.held_at = hit->point, out.held_out = faces(hit->normal); // (it had its blow, and stands)
            return out;
        }
        // One blow a foot gives what stands: told once, for what reacts with no body of its own.
        if (kicked.blows++ == 0) add_blow({BlowKind::limb, from, hit->point, 0.0f, impulse, along, false});
        ++out.blows;
        if (owner.entity != 0 && m_scene_at != nullptr && felt(owner, hit->body, impulse)) {
            m_marks.add(*m_scene_at, m_bodies, {owner.entity, owner.piece, hit->point, hit->normal, impulse, false});
        }
        usize loosened = 0;
        if (m_bodies.breaks(hit->body, hit->part) && owner.piece) {
            const sim::ScenePhysics::Strike strike{owner.entity, *owner.piece, impulse, along, speed, sim::ScenePhysics::k_least_wear_share, hit->point};
            loosened = m_bodies.strike(std::span<const sim::ScenePhysics::Strike>(&strike, 1)).front();
        } else if (const auto tree = m_forest.tree_of(hit->body)) {
            loosened = m_forest.strike(hit->body, hit->point, along, impulse) ? 1 : 0;
            // (Falling as the blow tipped it: its trunk is gone by, not struck again at her foot's height.)
            if (loosened != 0) {
                if (const sim::BodyId falls = m_forest.body_of(tree->cell, tree->point); falls != sim::k_no_body) kicked.loose.push_back(falls);
            }
        }
        out.loosened += loosened;
        if (loosened == 0) {
            kicked.stood.push_back(thing);
            out.held = true, out.held_at = hit->point, out.held_out = faces(hit->normal);
            return out;
        }
        kicked.gave = true;
    }
    return out;
}

void PhysicsState::stir(world::EntityId from, const DVec3& point, float radius, float impulse) {
    if (!m_on || !on_impact || !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) ||
        !std::isfinite(radius) || !(radius > 0.0f) || !std::isfinite(impulse) || !(impulse > 0.0f)) {
        return;
    }
    const world::EntityId outer = m_blow_from;
    const bool stirred = m_stirring;
    m_blow_from = from;
    m_stirring = true;
    on_impact(point, radius, impulse);
    m_stirring = stirred;
    m_blow_from = outer;
}

// A blast's marks: on what a few rays out from it meet, as hard as it is there.
void PhysicsState::mark_blast(const DVec3& point, float radius, float impulse) {
    if (!m_on || m_scene_at == nullptr || !m_marks.settings.on || !std::isfinite(radius) || !(radius > 0.0f) ||
        !std::isfinite(impulse) || !(impulse > 0.0f) || !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        return;
    }
    constexpr u32 k_rays = 32;
    // (Past people and her own limbs: a footfall's lies inside her foot.)
    sim::PhysicsWorld::RayFilter marked;
    marked.accept = [this](sim::BodyId body, u64) {
        return stand_in(body) == 0 && !m_physics.is_character_body(body) && !m_physics.ragdoll_bone(body);
    };
    for (u32 k = 0; k < k_rays; ++k) {
        // Evenly round it (a Fibonacci sphere).
        const float y = 1.0f - 2.0f * (static_cast<float>(k) + 0.5f) / static_cast<float>(k_rays);
        const float round = std::sqrt(std::max(0.0f, 1.0f - y * y));
        const float turn = 2.39996323f * static_cast<float>(k);
        const Vec3 way{round * std::cos(turn), y, round * std::sin(turn)};
        const std::optional<sim::RayHit> hit = m_physics.raycast(point, way, static_cast<double>(radius), marked);
        if (!hit) continue;
        const sim::ScenePhysics::Owner on = m_bodies.owner_of(hit->body, hit->part);
        if (on.entity == 0) continue;
        const float taken = impulse * (1.0f - static_cast<float>(hit->distance) / radius);
        m_marks.add(*m_scene_at, m_bodies, {on.entity, on.piece, hit->point, hit->normal, taken, false});
    }
}

PhysicsState::Impact PhysicsState::impact(const DVec3& point, float radius, float impulse, world::EntityId from,
                                          u32 points) {
    Impact out;
    const u64 most_points = points != 0 ? points : points_per_impact;
    // The scatter cells the blow reaches, nearest first, given to the
    // forest if it has not their trees (far ones: laid down, not toppled).
    if (m_scatter != nullptr && std::isfinite(radius) && radius > 0.0f && std::isfinite(point.x) &&
        std::isfinite(point.z)) {
        const double reach = static_cast<double>(radius) + world::k_cell_size;
        const world::CellCoord lo = world::cell_of({point.x - reach, 0.0, point.z - reach});
        const world::CellCoord hi = world::cell_of({point.x + reach, 0.0, point.z + reach});
        std::vector<std::pair<double, world::CellCoord>> cells;
        for (i32 z = lo.z; z <= hi.z; ++z) {
            for (i32 x = lo.x; x <= hi.x; ++x) {
                const world::CellCoord c{x, z};
                const ScatterPlacer::Cell* placed = m_scatter->find(c);
                if (placed == nullptr || placed->serial == m_forest.serial(c)) continue;
                const double dx = std::max({x * world::k_cell_size - point.x, 0.0, point.x - (x + 1) * world::k_cell_size});
                const double dz = std::max({z * world::k_cell_size - point.z, 0.0, point.z - (z + 1) * world::k_cell_size});
                const double d = std::sqrt(dx * dx + dz * dz);
                if (d <= reach) cells.push_back({d, c});
            }
        }
        std::sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first < b.first
                                      : (a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x);
        });
        u64 looked = 0;
        for (const auto& [d, c] : cells) {
            const ScatterPlacer::Cell& placed = *m_scatter->find(c);
            if (looked > 0 && looked + placed.points.size() > most_points) break;
            give(c, placed);
            looked += placed.points.size();
        }
    }
    mark_blast(point, radius, impulse);
    out.loosened = m_bodies.impact(point, radius, impulse);
    out.felled = m_forest.impact(point, radius, impulse);
    if (m_on && std::isfinite(radius) && radius > 0.0f && std::isfinite(impulse) && impulse > 0.0f) {
        add_blow({BlowKind::footfall, from, point, radius, impulse, {}, false});
    }
    const world::EntityId outer = m_blow_from;
    m_blow_from = from;
    if (on_impact) on_impact(point, radius, impulse);
    m_blow_from = outer;
    return out;
}

void PhysicsState::flush(world::Scene& scene) {
    if (before_flush) before_flush();
    notice_scene(scene);
    restore_ground(scene);
    if (take_frame_changes) {
        const world::SceneChanges taken = take_frame_changes();
        m_bodies.sync(scene, taken.ids, taken.all);
    }
    const world::SceneChanges& untaken = scene.untaken_changes();
    m_bodies.flush(scene, untaken.ids, untaken.all);
    m_forest.flush(m_camera);
    sync_water(scene);
}

void PhysicsState::catch_up(world::Scene& scene) {
    if (before_flush) before_flush();
    notice_scene(scene);
    restore_ground(scene);
    if (take_frame_changes) {
        const world::SceneChanges taken = take_frame_changes();
        m_bodies.sync(scene, taken.ids, taken.all);
    }
    const world::SceneChanges& untaken = scene.untaken_changes();
    m_bodies.sync(scene, untaken.ids, untaken.all);
    sync_water(scene);
}

void PhysicsState::sync_water(const world::Scene& scene) {
    // The lakes, rivers and sea (the physics keeps a copy, also asked by
    // the water's sound while editing, so kept whether simulating or not): compared rather than tracked, as their edits come from many
    // places (commands, undo, the panel, a world opened). A few bodies of
    // ordinary size compare in microseconds; at the limits (256 bodies of
    // 4096 points) it would be about a millisecond a call.
    // Only what the physics uses (a sea's waves: how high its swell rises):
    // a new colour wakes nothing.
    const auto same = [](const world::Water& a, const world::Water& b) {
        return a.kind == b.kind && a.visible == b.visible && a.level == b.level && a.flow == b.flow &&
               a.outline == b.outline && a.path == b.path && world::swell_scale(a) == world::swell_scale(b) && a.tide == b.tide;
    };
    // (Not simulating: nothing woken while the water is edited, frame after
    // frame; set_simulating wakes what it reaches once, as the steps begin.)
    if (!std::ranges::equal(scene.water, m_physics.water(), same)) {
        m_physics.set_water(scene.water, m_on);
    } else if (!std::ranges::equal(scene.water, m_physics.water(), [](const world::Water& a, const world::Water& b) { return a.giants == b.giants; })) {
        m_physics.set_giant_waves(scene.water); // (one sent for as the game runs)
    }
}

u32 PhysicsState::run_steps(u32 steps) {
    for (u32 i = 0; i < steps; ++i) {
        if (before_fixed_step) before_fixed_step(sim::PhysicsWorld::k_step_seconds);
        after_step(m_physics.step(sim::PhysicsWorld::k_step_seconds));
        m_bodies.update_poses();
        m_forest.after_step();
        m_ballistics.step(sim::PhysicsWorld::k_step_seconds);
        take_hits();
        m_dust.step(static_cast<float>(sim::PhysicsWorld::k_step_seconds), wind);
        if (after_fixed_step) after_fixed_step();
    }
    return steps;
}

} // namespace giant::editor
