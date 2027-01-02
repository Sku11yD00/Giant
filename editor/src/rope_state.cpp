#include "rope_state.h"

#include "giant/core/log.h"
#include "giant/geometry/clusters.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

constexpr float k_tau = 6.28318530717958647692f;

// The two points a place `s` metres along the rope lies between, by how near each is (255 in all).
geometry::SkinWeights between(const sim::Ropes::Line& line, float s) {
    const u32 last = static_cast<u32>(line.points().size()) - 1;
    const float at = std::clamp(s / line.spacing(), 0.0f, static_cast<float>(last));
    const u32 a = std::min(static_cast<u32>(at), last - 1);
    const u32 share = static_cast<u32>(std::lround((at - static_cast<float>(a)) * 255.0f));
    geometry::SkinWeights w;
    w.joints = {static_cast<u16>(a), static_cast<u16>(a + 1), 0, 0};
    w.weights = {static_cast<u8>(255u - share), static_cast<u8>(share), 0, 0};
    return w;
}

// A tube's sides between two rings of `sides` vertices, starting at `a` and `b` (b further along), facing out.
void band(std::vector<u32>& indices, u32 a, u32 b, u32 sides) {
    for (u32 k = 0; k < sides; ++k) {
        const u32 n = (k + 1) % sides;
        indices.insert(indices.end(), {a + k, a + n, b + n, a + k, b + n, b + k});
    }
}

constexpr u32 k_tube_sides = 6;
constexpr u32 k_link_around = 8; // points round a link
constexpr u32 k_link_sides = 4;  // of its wire

u32 tube_rings(const sim::Ropes::Line& line) {
    // (A cable has no twist to show: two rings to each of its pieces.)
    if (line.settings().look == world::RopeLook::cable) return std::min(2 * static_cast<u32>(line.points().size()) - 1, k_max_rope_rings);
    const float wanted = std::min(0.5f * line.spacing(), 2.5f * line.settings().thickness);
    return std::clamp(static_cast<u32>(std::ceil(line.metres() / wanted)) + 1, 2u, k_max_rope_rings);
}

float link_width(const sim::Ropes::Line& line) { return std::min(line.settings().thickness, line.metres() / 1.34f); }

u32 chain_links(const sim::Ropes::Line& line) {
    return std::clamp(static_cast<u32>(std::ceil(line.metres() / (1.34f * link_width(line)))), 1u, k_max_chain_links);
}

} // namespace

usize rope_vertices(const sim::Ropes::Line& line) {
    switch (line.settings().look) {
    case world::RopeLook::chain: return static_cast<usize>(chain_links(line)) * k_link_around * k_link_sides;
    case world::RopeLook::cable: return static_cast<usize>(tube_rings(line)) * k_tube_sides + 2;
    case world::RopeLook::rope: break;
    }
    return static_cast<usize>(tube_rings(line)) * k_tube_sides + 2;
}

geometry::SkinnedTriangleMesh rope_mesh(const sim::Ropes::Line& line) {
    geometry::SkinnedTriangleMesh out;
    const world::RopeSettings& s = line.settings();
    const float metres = line.metres();
    // Straight along x from the origin, whichever way its `end` lies (its pose turns it: sim::Ropes::Line::skin),
    // so a rope whose end is moved about keeps its mesh. Two directions square to it: u x v = along.
    const Vec3 along{1.0f, 0.0f, 0.0f};
    const Vec3 u{0.0f, 0.0f, -1.0f};
    const Vec3 v{0.0f, 1.0f, 0.0f};
    const auto put = [&](const Vec3& position, const Vec3& normal, float at) {
        out.mesh.vertices.push_back({position, normalize_or_zero(normal)});
        out.weights.push_back(between(line, at));
    };
    if (s.look != world::RopeLook::chain) {
        // Three strands: a six-sided section, out and in by turns, that turns along the rope. A cable: a plain
        // round one.
        const bool strands = s.look == world::RopeLook::rope;
        constexpr u32 sides = k_tube_sides;
        const float radius = 0.5f * s.thickness;
        const u32 rings = tube_rings(line);
        const float step = metres / static_cast<float>(rings - 1);
        // A turn every 8 thicknesses, but never more than a ninth of a turn from one ring to the next.
        const float twist = strands ? std::min(k_tau / (8.0f * s.thickness), (k_tau / 9.0f) / step) : 0.0f;
        out.mesh.vertices.reserve(static_cast<usize>(rings) * sides + 2);
        out.weights.reserve(static_cast<usize>(rings) * sides + 2);
        for (u32 r = 0; r < rings; ++r) {
            const float at = step * static_cast<float>(r);
            for (u32 k = 0; k < sides; ++k) {
                const float angle = k_tau * static_cast<float>(k) / static_cast<float>(sides) + twist * at;
                const Vec3 out_from = u * std::cos(angle) + v * std::sin(angle);
                put(along * at + out_from * (radius * (!strands || (k & 1u) == 0 ? 1.0f : 0.8f)), out_from, at);
            }
        }
        out.mesh.indices.reserve(static_cast<usize>(rings - 1) * sides * 6 + sides * 6);
        for (u32 r = 0; r + 1 < rings; ++r) band(out.mesh.indices, r * sides, (r + 1) * sides, sides);
        // Its cut ends.
        const u32 first = static_cast<u32>(out.mesh.vertices.size());
        put({}, along * -1.0f, 0.0f);
        put(along * metres, along, metres);
        const u32 end = (rings - 1) * sides;
        for (u32 k = 0; k < sides; ++k) {
            const u32 n = (k + 1) % sides;
            out.mesh.indices.insert(out.mesh.indices.end(), {first, n, k, first + 1, end + k, end + n});
        }
        return out;
    }
    // Chain links: rings of wire, each through the next, every other one turned a quarter.
    constexpr u32 around = k_link_around;
    constexpr u32 sides = k_link_sides;
    // A link `wide` across (never wider than the chain is long) and 1.9 times as long, of wire 0.14 of that in
    // radius; each hangs 1.34 wide past the last. A very long chain has longer links, not fatter ones or more.
    const float wide = link_width(line);
    const u32 links = chain_links(line);
    const float pitch = metres / static_cast<float>(links);
    const float wire = 0.14f * wide;
    const float half_wide = 0.5f * wide - wire;                        // the wire's middle from the link's
    const float half_long = std::max(0.5f * (pitch + 4.0f * wire) - wire - half_wide, 0.0f); // where its round ends are centred
    out.mesh.vertices.reserve(static_cast<usize>(links) * around * sides);
    out.weights.reserve(static_cast<usize>(links) * around * sides);
    out.mesh.indices.reserve(static_cast<usize>(links) * around * sides * 6);
    for (u32 l = 0; l < links; ++l) {
        const float at = pitch * (static_cast<float>(l) + 0.5f);
        const Vec3 middle = along * at;
        // The link lies in the plane of `along` and `side`; `flat` is square to it.
        const Vec3 side = (l & 1u) == 0 ? u : v;
        const Vec3 flat = (l & 1u) == 0 ? v : u * -1.0f; // side x flat = along
        const u32 base = static_cast<u32>(out.mesh.vertices.size());
        for (u32 m = 0; m < around; ++m) {
            // Round the far end (m 0 to 3), then the near one: a quarter-turn before square to a quarter after, in thirds.
            const bool far = m < around / 2;
            const float angle = (far ? -0.25f : 0.25f) * k_tau + k_tau * static_cast<float>(m % (around / 2)) / 6.0f;
            const Vec3 centre = middle + along * (far ? half_long : -half_long);
            const Vec3 radial = along * std::cos(angle) + side * std::sin(angle);
            const Vec3 path = centre + radial * half_wide;
            // Which way the wire runs here (round the link, turning from `along` towards `side`), and across it.
            const Vec3 runs = side * std::cos(angle) - along * std::sin(angle);
            const Vec3 across = cross(flat, runs); // (across, flat, runs) as (u, v, along)
            for (u32 k = 0; k < sides; ++k) {
                const float turn = k_tau * (static_cast<float>(k) + 0.5f) / static_cast<float>(sides);
                const Vec3 out_from = across * std::cos(turn) + flat * std::sin(turn);
                put(path + out_from * wire, out_from, at);
            }
        }
        for (u32 m = 0; m < around; ++m) band(out.mesh.indices, base + m * sides, base + ((m + 1) % around) * sides, sides);
    }
    return out;
}

geometry::SkinnedClusterMesh rope_clusters(const sim::Ropes::Line& line) {
    // Coarser levels for the far ones: a long chain is thousands of triangles. Not for a cable: its mesh is
    // straight and plain, so leaving out all its rings but a few moves nothing in it as it is made, and a level
    // with triangles ten metres long passed as a millimetre off: a sheet from a pole's top to the ground and along
    // it once the wire hung down and bent. (It has few triangles as it is: two rings a point.)
    return geometry::build_skinned_clusters(rope_mesh(line), line.settings().look != world::RopeLook::cable);
}

RopeState::RopeState(render::Renderer* renderer) : m_renderer(renderer) {
    // (The bodies given each frame: room for a crowd from the start, nothing made on the frame one walks in.)
    m_characters.reserve(256);
    m_bodies.reserve(256);
    m_capsules.reserve(4096);
    m_parts.reserve(world::k_max_kit_pieces);
    m_again.reserve(256);
    m_movers.reserve(sim::k_max_rope_movers);
}

RopeState::~RopeState() {
    if (m_renderer == nullptr) return;
    for (const auto& [id, m] : m_made) {
        m_renderer->remove_mesh(m.current.mesh);
        if (m.replacement.mesh != render::k_no_mesh) m_renderer->remove_mesh(m.replacement.mesh);
    }
}

void RopeState::drop(world::EntityId id) {
    const auto it = m_made.find(id);
    if (it != m_made.end()) {
        if (m_renderer != nullptr) {
            m_renderer->remove_mesh(it->second.current.mesh);
            if (it->second.replacement.mesh != render::k_no_mesh) m_renderer->remove_mesh(it->second.replacement.mesh);
        }
        m_made.erase(it);
    }
    m_drawn.erase(id);
}

namespace {

// A unit cube, plane or sphere scaled by `scale` at `center`, turned by `rotation`, as physics has it
// (sim::ScenePhysics): a box, a slab half a metre thick whose top is the plane, a ball (unevenly scaled: nothing yet).
std::optional<sim::RopeSolid> solid_of(world::Shape shape, const Vec3& scale, const DVec3& center, const Quat& rotation) {
    const Vec3 size{std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)};
    sim::RopeSolid solid;
    solid.center = center;
    solid.rotation = rotation;
    if (shape == world::Shape::cube) {
        solid.half = size * 0.5f;
        return solid;
    }
    if (shape == world::Shape::plane) {
        constexpr float k_half_thickness = 0.25f;
        const Vec3 down = rotate(rotation, Vec3{0.0f, -k_half_thickness, 0.0f});
        solid.center = center + DVec3{static_cast<double>(down.x), static_cast<double>(down.y), static_cast<double>(down.z)};
        solid.half = {0.5f * size.x, k_half_thickness, 0.5f * size.z};
        return solid;
    }
    if (shape == world::Shape::sphere) {
        const float lo = std::min({size.x, size.y, size.z}), hi = std::max({size.x, size.y, size.z});
        if (lo < 0.01f) return std::nullopt; // (flattened under a centimetre: no body either)
        if (hi - lo > 1e-4f * hi) return std::nullopt;
        solid.round = true;
        solid.half = {0.5f * hi, 0.5f * hi, 0.5f * hi};
        return solid;
    }
    return std::nullopt;
}

// (FNV-1a over what is given, eight bytes at a time and then the rest.)
void mix(u64& h, const void* data, usize bytes) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    usize i = 0;
    for (; i + 8 <= bytes; i += 8) {
        u64 word = 0;
        std::memcpy(&word, p + i, 8);
        h = (h ^ word) * 1099511628211ull;
        h ^= h >> 29;
    }
    for (; i < bytes; ++i) h = (h ^ p[i]) * 1099511628211ull;
}

// What of the scene's kits ropes mind: each one's name and its pieces' shapes and places.
u64 kits_hash(const world::Scene& scene) {
    u64 h = 1469598103934665603ull;
    for (const world::Kit& kit : scene.kits) {
        mix(h, kit.name.data(), kit.name.size());
        const usize count = kit.pieces.size();
        mix(h, &count, sizeof(count));
        world::each_piece(kit, [&h](const world::KitPiece& p) {
            const int shape = static_cast<int>(p.shape);
            mix(h, &shape, sizeof(shape));
            mix(h, &p.transform.position, sizeof(p.transform.position));
            mix(h, &p.transform.rotation, sizeof(p.transform.rotation));
            mix(h, &p.transform.scale, sizeof(p.transform.scale));
        });
    }
    return h;
}

} // namespace

namespace {

// A body that falls or swings, with a plain shape: where it is each frame is asked of the poses.
bool may_move(const world::Entity& e) {
    if (e.shape != world::Shape::cube && e.shape != world::Shape::sphere) return false;
    return e.body == world::BodyKind::dynamic || (e.body == world::BodyKind::fixed && e.swing.on);
}

constexpr double k_rope_cell = 8.0; // metres
u64 rope_cell(double x, double z) {
    const i64 cx = static_cast<i64>(std::floor(x / k_rope_cell)), cz = static_cast<i64>(std::floor(z / k_rope_cell));
    return (static_cast<u64>(cx) << 32) ^ (static_cast<u64>(cz) & 0xffffffffull);
}

} // namespace

void RopeState::set_movers(const world::Scene& scene, std::span<const Poses* const> poses, const DVec3& camera) {
    m_movers.clear();
    if (m_wanted.empty() || (m_moving.empty() && (m_loose == nullptr || m_loose->empty()))) {
        if (m_ropes.mover_count() != 0) m_ropes.set_movers({});
        return;
    }
    // Where the ropes are, on the ground plan: a mover is asked about only in a cell one reaches (or the next).
    if (++m_cell_mark == 0) {
        std::fill(m_cell_marks.begin(), m_cell_marks.end(), 0u);
        m_cell_mark = 1;
    }
    m_cells_filled = 0;
    m_all_cells = false;
    const auto slot_of = [&](u64 key) { // where the key is, or the free place it would take
        u32 at = static_cast<u32>((key * 0x9e3779b97f4a7c15ull) >> 50) & (k_cells - 1);
        while (m_cell_marks[at] == m_cell_mark && m_cells[at] != key) at = (at + 1) & (k_cells - 1);
        return at;
    };
    const double reach = static_cast<double>(m_ropes.settings().distance);
    for (const world::EntityId id : m_wanted) {
        const sim::Ropes::Line* line = m_ropes.find(id);
        const world::Transform* place = m_ropes.place(id);
        if (line == nullptr || place == nullptr) continue;
        // (Held where it is tied, which may be far from its entity.)
        DVec3 held = place->position;
        if (const auto t = m_tied.find(id); t != m_tied.end() && t->second.at[0]) held = *t->second.at[0];
        const DVec3 d = held - camera;
        const double far_off = reach + static_cast<double>(line->metres());
        if (!(d.x * d.x + d.y * d.y + d.z * d.z < far_off * far_off)) continue;
        // (Anywhere its length lets it be, round where it is held.)
        const double round_it = static_cast<double>(line->metres()) + 1.0;
        const i64 x0 = static_cast<i64>(std::floor((held.x - round_it) / k_rope_cell)), x1 = static_cast<i64>(std::floor((held.x + round_it) / k_rope_cell));
        const i64 z0 = static_cast<i64>(std::floor((held.z - round_it) / k_rope_cell)), z1 = static_cast<i64>(std::floor((held.z + round_it) / k_rope_cell));
        if (!(x1 - x0 <= 64 && z1 - z0 <= 64)) { // (a rope hundreds of metres long: no cells for it)
            m_all_cells = true;
            break;
        }
        for (i64 x = x0 - 1; x <= x1 + 1 && !m_all_cells; ++x) {
            for (i64 z = z0 - 1; z <= z1 + 1; ++z) {
                const u64 key = (static_cast<u64>(x) << 32) ^ (static_cast<u64>(z) & 0xffffffffull);
                const u32 at = slot_of(key);
                if (m_cell_marks[at] == m_cell_mark) continue;
                if (m_cells_filled >= k_cells / 2) {
                    m_all_cells = true;
                    break;
                }
                m_cells[at] = key;
                m_cell_marks[at] = m_cell_mark;
                ++m_cells_filled;
            }
        }
        if (m_all_cells) break;
    }
    usize past = 0;
    const auto give = [&](u64 id, world::Shape shape, const Vec3& scale, const DVec3& position, const Quat& rotation) {
        // (By its middle: one within a cell's width of a rope's reach is in a marked cell. One wider than a
        // cell is asked about wherever it is.)
        const bool wide = std::max({std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)}) > static_cast<float>(k_rope_cell);
        if (!m_all_cells && !wide && m_cell_marks[slot_of(rope_cell(position.x, position.z))] != m_cell_mark) return;
        const std::optional<sim::RopeSolid> solid = solid_of(shape, scale, position, rotation);
        if (!solid) return;
        if (m_movers.size() >= sim::k_max_rope_movers) {
            ++past;
            return;
        }
        m_movers.push_back({id, *solid});
    };
    if (m_cells_filled != 0 || m_all_cells) {
        for (const world::EntityId id : m_moving) {
            const world::Entity* e = scene.find(id);
            if (e == nullptr) continue;
            const world::Transform* at = &e->transform;
            for (const Poses* map : poses) {
                if (map == nullptr || map->empty()) continue;
                if (const auto it = map->find(id); it != map->end()) {
                    at = &it->second;
                    break;
                }
            }
            give(id, e->shape, e->transform.scale, at->position, at->rotation);
        }
        if (m_loose != nullptr) {
            for (const auto& [id, pieces] : *m_loose) {
                const world::Entity* e = scene.find(id);
                const world::Kit* kit = e != nullptr ? scene.kit_of(*e) : nullptr;
                if (kit == nullptr) continue;
                for (const sim::PiecePose& p : pieces) {
                    if (p.piece >= kit->pieces.size()) continue;
                    const world::Shape shape = kit->pieces[p.piece].shape;
                    if (shape != world::Shape::cube && shape != world::Shape::sphere) continue; // (a plane come loose is no slab)
                    // (A game's own things, numbered from 2^51, in the top bit of the 43.)
                    const u64 whose = (id & ((u64{1} << 42) - 1)) | (id >= world::k_made_entity_base ? u64{1} << 42 : 0);
                    give((u64{1} << 63) | (whose << 20) | (p.piece & 0xfffffu), shape, p.at.scale, p.at.position, p.at.rotation);
                }
            }
        }
    }
    if (past > 0 && !m_warned_movers) {
        m_warned_movers = true;
        log_warning("editor", "ropes: more than " + std::to_string(sim::k_max_rope_movers) + " moving boxes and balls near ropes: the rest keep no rope out");
    }
    m_ropes.set_movers(m_movers);
}

std::optional<sim::RopeSolid> rope_solid(const world::Entity& e) {
    // What stands still and has a plain shape: a wall, a roof, a floor, a
    // crate at rest, a ball. (Things that fall or swing are movers:
    // set_movers. Meshes and unevenly scaled balls keep no rope out yet.)
    if (e.body != world::BodyKind::fixed || e.swing.on) return std::nullopt; // (swinging: it does not stand still)
    return solid_of(e.shape, e.transform.scale, e.transform.position, e.transform.rotation);
}

void rope_solids(const world::Scene& scene, const world::Entity& e, const std::vector<sim::PiecePose>* loose,
                 std::vector<sim::Ropes::SolidPart>& out) {
    if (e.shape != world::Shape::kit) {
        if (const std::optional<sim::RopeSolid> solid = rope_solid(e)) out.push_back({0, *solid});
        return;
    }
    // A kit placement: a body whenever it has one at all (it never falls whole), each piece where the renderer
    // and physics place it (its offset scaled by the placement's scale, then turned and moved with it).
    if (e.body == world::BodyKind::none || e.swing.on) return;
    const world::Kit* kit = scene.kit_of(e);
    if (kit == nullptr) return;
    const Vec3& ps = e.transform.scale;
    // (The loose ones come in piece order: walked alongside. Out of order, each is looked for.)
    const bool rising = loose != nullptr && std::is_sorted(loose->begin(), loose->end(), [](const sim::PiecePose& a, const sim::PiecePose& b) { return a.piece < b.piece; });
    usize next_loose = 0;
    for (u32 i = 0; i < static_cast<u32>(kit->pieces.size()); ++i) {
        const world::KitPiece& p = kit->pieces[i];
        if (p.whole || p.parent != world::k_no_parent) continue; // (the uncut look; what a piece is cut into)
        bool down = false;
        if (rising) {
            while (next_loose < loose->size() && (*loose)[next_loose].piece < i) ++next_loose;
            down = next_loose < loose->size() && (*loose)[next_loose].piece == i;
        } else if (loose != nullptr) {
            down = std::any_of(loose->begin(), loose->end(), [&](const sim::PiecePose& l) { return l.piece == i; });
        }
        if (down) continue;
        if (p.shape != world::Shape::cube && p.shape != world::Shape::plane && p.shape != world::Shape::sphere) continue;
        const Vec3 offset = rotate(e.transform.rotation, Vec3{static_cast<float>(p.transform.position.x) * ps.x,
                                                              static_cast<float>(p.transform.position.y) * ps.y,
                                                              static_cast<float>(p.transform.position.z) * ps.z});
        const DVec3 center = e.transform.position +
                             DVec3{static_cast<double>(offset.x), static_cast<double>(offset.y), static_cast<double>(offset.z)};
        const Vec3 scale{p.transform.scale.x * ps.x, p.transform.scale.y * ps.y, p.transform.scale.z * ps.z};
        if (const std::optional<sim::RopeSolid> solid = solid_of(p.shape, scale, center, normalize(e.transform.rotation * p.transform.rotation))) {
            out.push_back({i, *solid});
        }
    }
}

void RopeState::warn_solids_full() {
    if (m_ropes.solid_count() < sim::k_max_rope_solids || m_warned_solids) return;
    m_warned_solids = true;
    log_warning("editor", "ropes: more than " + std::to_string(sim::k_max_rope_solids) +
                              " boxes and balls (fixed cubes, planes, spheres and kits' pieces): the rest keep no rope out");
}

void RopeState::solids_of(const world::Scene& scene, const world::Entity* e, world::EntityId id) {
    m_parts.clear();
    if (e != nullptr) {
        const std::vector<sim::PiecePose>* loose = nullptr;
        if (m_loose != nullptr && e->shape == world::Shape::kit) {
            if (const auto it = m_loose->find(id); it != m_loose->end()) loose = &it->second;
        }
        rope_solids(scene, *e, loose, m_parts);
    }
    if (m_ropes.set_solids(id, m_parts) > 0) {
        // Refused for want of room (not for bad numbers): given again once there is some.
        if (m_ropes.solid_count() >= sim::k_max_rope_solids) m_short = true;
        warn_solids_full();
    }
}

void RopeState::follow_one(const world::Scene& scene, world::EntityId id) {
    m_refused.erase(id); // changed: tried again
    // (A guest of the scene may be a rope, a power line come down with its pole: road_bodies.h. What else stands
    // along a road keeps no rope out.)
    const world::Entity* e = scene.find_here(id);
    if (!world::is_guest(id)) {
        if (e != nullptr && may_move(*e)) m_moving.insert(id);
        else m_moving.erase(id);
        solids_of(scene, e, id);
    }
    if (e == nullptr || !e->visible || e->shape != world::Shape::rope) {
        m_wanted.erase(id);
        m_tied.erase(id);
        m_ropes.remove(id);
        drop(id);
        return;
    }
    m_wanted.insert(id);
    // (A line knows nothing of what it is tied to but where that is: tied anew, it is the same line.)
    world::RopeSettings settings = e->rope;
    settings.tie_start = settings.tie_end = {};
    m_ropes.set(id, settings, e->transform);
    if (!e->rope.tie_start.tied() && !e->rope.tie_end.tied()) {
        m_tied.erase(id); // (follow_ties lets its ends go)
        m_ropes.tie(id, {}, {});
        return;
    }
    // (What was found of its ends is kept: edited each frame, it goes on holding what hangs from it.)
    const auto [entry, added] = m_tied.try_emplace(id);
    Tied& t = entry->second;
    for (u32 k = 0; k < 2; ++k) {
        const world::RopeTie& tie = k == 0 ? e->rope.tie_start : e->rope.tie_end;
        if (!(tie == t.tie[k])) t.piece[k] = Tied::k_not_found;
        if (tie.part == 0) {
            m_find_parts = m_find_parts || t.tie[k].part != 0; // (asked for no more)
            t.to[k] = tie.to;
        } else {
            m_find_parts = m_find_parts || added || std::none_of(m_asks.begin(), m_asks.end(), [&](const Asks& a) {
                return a.rope == id && a.end == k && a.is(e->prefab.instance, tie.part);
            });
        }
        t.tie[k] = tie;
    }
    const Vec3 out = rotate(e->transform.rotation, e->rope.end);
    t.rest[0] = e->transform.position;
    t.rest[1] = e->transform.position + DVec3{static_cast<double>(out.x), static_cast<double>(out.y), static_cast<double>(out.z)};
    t.length = sim::rope_length(settings);
    t.holds_end = settings.hold_end;
}

bool RopeState::asked_of(const world::Entity* e, world::EntityId id) const {
    if (m_asks.empty()) return false;
    const bool in = e != nullptr && !e->prefab.name.empty();
    return std::any_of(m_asks.begin(), m_asks.end(), [&](const Asks& a) { return (a.found == id) != (in && a.is(e->prefab.instance, e->prefab.part)); });
}

// The entities ties by part name, looked for in one pass over the scene.
void RopeState::find_parts(const world::Scene& scene) {
    m_find_parts = false;
    m_asks.clear();
    for (auto& [id, t] : m_tied) {
        const world::Entity* rope = scene.find(id);
        for (u32 k = 0; k < 2; ++k) {
            if (t.tie[k].part == 0) continue;
            t.to[k] = 0;
            if (rope != nullptr && !rope->prefab.name.empty()) m_asks.push_back({rope->prefab.instance, t.tie[k].part, id, k, 0});
        }
    }
    if (m_asks.empty()) return;
    const auto before = [](const Asks& a, const Asks& b) { return a.instance != b.instance ? a.instance < b.instance : a.part < b.part; };
    std::sort(m_asks.begin(), m_asks.end(), before);
    for (const world::Entity& e : scene.entities()) {
        if (e.prefab.name.empty() || e.person != 0) continue;
        const Asks one{e.prefab.instance, e.prefab.part, 0, 0, 0};
        for (auto it = std::lower_bound(m_asks.begin(), m_asks.end(), one, before); it != m_asks.end() && !before(one, *it); ++it) {
            if (it->found != 0 || scene.find(it->rope)->prefab.name != e.prefab.name) continue;
            it->found = e.id;
            m_tied.at(it->rope).to[it->end] = e.id;
        }
    }
}

const sim::PiecePose* RopeState::loose_piece(const world::Scene& scene, const world::Entity& e, Tied& t, u32 k, Vec3& off) {
    if (e.shape != world::Shape::kit) return nullptr;
    const std::vector<sim::PiecePose>* of = nullptr;
    if (m_loose != nullptr && !m_loose->empty()) {
        if (const auto it = m_loose->find(e.id); it != m_loose->end() && !it->second.empty()) of = &it->second;
    }
    if (of == nullptr) {
        t.piece[k] = Tied::k_not_found;
        return nullptr;
    }
    const world::Kit* kit = scene.kit_of(e);
    if (kit == nullptr) return nullptr;
    const std::vector<sim::PiecePose>& loose = *of;
    const auto now = [&]() -> const sim::PiecePose* { // the one it is on, if that is loose
        const auto l = std::find_if(loose.begin(), loose.end(), [&](const sim::PiecePose& p) { return p.piece == t.piece[k]; });
        return l == loose.end() ? nullptr : &*l;
    };
    // (One that is split is there as its own pieces; those of one that is whole are not there.)
    const auto there = [&](usize i, const sim::PiecePose* l) { return l != nullptr ? !l->split : kit->pieces[i].parent == world::k_no_parent; };
    const Vec3& scale = e.transform.scale;
    const Vec3 on = t.tie[k].at;
    // Where it is tied, from a piece's middle, in that piece's own space (sized as it stands).
    const auto from_piece = [&](const world::KitPiece& p) {
        const Vec3 at{static_cast<float>(p.transform.position.x), static_cast<float>(p.transform.position.y), static_cast<float>(p.transform.position.z)};
        const Vec3 d = on - at;
        return rotate(conjugate(p.transform.rotation), Vec3{d.x * scale.x, d.y * scale.y, d.z * scale.z});
    };
    const sim::PiecePose* on_it = now();
    if (t.piece[k] >= kit->pieces.size() || !there(t.piece[k], on_it) || loose.size() < t.loose[k]) {
        t.piece[k] = Tied::k_not_found;
        m_pieces.assign(kit->pieces.size(), nullptr);
        for (const sim::PiecePose& l : loose) {
            if (l.piece < m_pieces.size()) m_pieces[l.piece] = &l;
        }
        float best = std::numeric_limits<float>::max();
        for (usize i = 0; i < kit->pieces.size(); ++i) {
            const world::KitPiece& p = kit->pieces[i];
            if (p.shape == world::Shape::decal || !there(i, m_pieces[i])) continue;
            Vec3 lo{-0.5f, -0.5f, -0.5f}, hi{0.5f, 0.5f, 0.5f};
            for (usize n = 0; n < p.hull.size(); ++n) {
                const Vec3& c = p.hull[n];
                lo = n == 0 ? c : Vec3{std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
                hi = n == 0 ? c : Vec3{std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
            }
            const Vec3 v = from_piece(p);
            const auto past = [](float x, float from, float to, float by) { // how far x is out of it
                const float a = from * by, b = to * by;
                return x - std::clamp(x, std::min(a, b), std::max(a, b));
            };
            const float away = length(Vec3{past(v.x, lo.x, hi.x, p.transform.scale.x * scale.x), past(v.y, lo.y, hi.y, p.transform.scale.y * scale.y),
                                           past(v.z, lo.z, hi.z, p.transform.scale.z * scale.z)});
            if (away >= best) continue;
            best = away;
            t.piece[k] = static_cast<u32>(i);
        }
        on_it = now();
    }
    t.loose[k] = loose.size();
    if (on_it == nullptr) return nullptr;
    off = from_piece(kit->pieces[t.piece[k]]);
    return on_it;
}

void RopeState::follow_ties(const world::Scene& scene, std::span<const Poses* const> poses, bool more) {
    if (m_tied.empty()) return;
    if (m_find_parts) find_parts(scene);
    for (auto& [id, t] : m_tied) {
        sim::Ropes::Tie ties[2];
        for (u32 k = 0; k < 2; ++k) {
            const std::optional<DVec3> before = std::exchange(t.at[k], std::nullopt);
            const world::Entity* thing = t.to[k] != 0 && t.to[k] != id ? scene.find_here(t.to[k]) : nullptr;
            if (thing == nullptr || world::hangs(thing->shape)) continue;
            const world::Transform* place = &thing->transform;
            const Vec3& on = t.tie[k].at;
            Vec3 off{};
            bool posed = false, on_piece = false;
            if (const sim::PiecePose* piece = loose_piece(scene, *thing, t, k, off)) {
                place = &piece->at;
                posed = on_piece = true;
            } else {
                for (const Poses* map : poses) {
                    if (map == nullptr || map->empty()) continue;
                    if (const auto it = map->find(thing->id); it != map->end()) {
                        place = &it->second;
                        posed = true;
                        break;
                    }
                }
                off = {on.x * place->scale.x, on.y * place->scale.y, on.z * place->scale.z};
            }
            off = rotate(place->rotation, off);
            DVec3 at = place->position + DVec3{static_cast<double>(off.x), static_cast<double>(off.y), static_cast<double>(off.z)};
            // (Not one the physics had moved, or would: it was put back, or stands where the scene has it.)
            const bool physical = thing->body == world::BodyKind::dynamic || on_piece;
            if (more && !posed && before && t.at_of[k] == thing->id && t.at_on[k] == on && !t.physical[k] && !physical && t.had[k] == thing->transform) at = *before;
            if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) continue;
            t.at[k] = at;
            t.at_of[k] = thing->id;
            t.at_on[k] = on;
            t.physical[k] = physical;
            t.had[k] = thing->transform;
            ties[k] = {at, thing->id};
        }
        m_ropes.tie(id, ties[0], ties[1]);
    }
}

std::span<const sim::Tether> RopeState::tethers(const world::Scene& scene, const sim::ScenePhysics& bodies) {
    m_tethers.clear();
    if (m_tied.empty()) return m_tethers;
    if (m_find_parts) find_parts(scene);
    for (auto& [id, t] : m_tied) {
        if (m_tethers.size() >= sim::k_max_tethers) break;
        if (world::is_guest(id)) continue; // (a fallen pole's wires snap: they hold nothing up)
        sim::Tether tether;
        tether.length = t.length;
        tether.key = id;
        bool pulls = false;
        for (u32 k = 0; k < 2; ++k) {
            sim::Tether::End& end = tether.ends[k];
            const world::Entity* thing = t.to[k] != 0 && t.to[k] != id ? scene.find(t.to[k]) : nullptr;
            const bool there = thing != nullptr && !world::hangs(thing->shape);
            if (there) {
                if (const sim::PiecePose* piece = loose_piece(scene, *thing, t, k, end.local)) {
                    end.body = bodies.body_of_piece(thing->id, piece->piece);
                } else if (thing->body == world::BodyKind::dynamic) {
                    end.body = bodies.body_of(thing->id);
                    const Vec3& on = t.tie[k].at;
                    const Vec3& scale = thing->transform.scale;
                    end.local = {on.x * scale.x, on.y * scale.y, on.z * scale.z};
                }
            }
            if (end.body != sim::k_no_body) {
                pulls = true;
            } else if (there && (!t.at[k] || t.at_of[k] != thing->id)) {
                pulls = false; // (its end not followed yet: next frame)
                break;
            } else {
                end.at = there ? *t.at[k] : t.rest[k];
                if (k == 1 && !there && !t.holds_end) { // (its other end hangs free)
                    pulls = false;
                    break;
                }
            }
        }
        if (pulls) m_tethers.push_back(tether);
    }
    return m_tethers;
}

std::array<world::EntityId, 2> RopeState::tied_to(world::EntityId rope) const {
    const auto it = m_tied.find(rope);
    if (it == m_tied.end()) return {0, 0};
    return {it->second.at[0] ? it->second.to[0] : 0, it->second.at[1] ? it->second.to[1] : 0};
}

float RopeState::pulled(world::EntityId rope) const {
    const auto it = m_tied.find(rope);
    if (it == m_tied.end() || !it->second.at[0] || !it->second.at[1] || !(it->second.length > 0.0f)) return 0.0f;
    const DVec3 d = *it->second.at[1] - *it->second.at[0];
    return static_cast<float>(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) / it->second.length;
}

void RopeState::follow(const world::Scene& scene, const world::SceneChanges& changed) {
    // Replacements loaded since: drawn instead of the old meshes from this
    // frame's cells on (their cells are built after this).
    for (const world::EntityId id : m_swaps) {
        const auto it = m_made.find(id);
        if (it == m_made.end() || !it->second.replacement.ready) continue;
        Made& m = it->second;
        if (m_renderer != nullptr) m_renderer->remove_mesh(m.current.mesh);
        m.current = m.replacement;
        m.replacement = {};
        m_drawn[id] = m.current.mesh;
        m_redraw.push_back(id);
    }
    m_swaps.clear();
    catch_up(scene, changed);
}

void RopeState::catch_up(const world::Scene& scene, const world::SceneChanges& changed) {
    if (scene.identity() != m_scene || changed.all) {
        if (scene.identity() != m_scene) m_tied.clear(); // (its ids are others')
        m_scene = scene.identity();
        m_refused.clear();
        std::vector<world::EntityId> ids(m_wanted.begin(), m_wanted.end());
        m_ropes.clear_solids();
        m_kits = kits_hash(scene);
        m_short = false;
        m_loose_seen.clear();
        m_moving.clear();
        for (const world::Entity& e : scene.entities()) {
            if (may_move(e)) m_moving.insert(e.id);
            if (e.shape == world::Shape::rope) ids.push_back(e.id);
            solids_of(scene, &e, e.id);
        }
        for (const auto& [id, guest] : scene.guests()) {
            if (guest.shape == world::Shape::rope) ids.push_back(id);
        }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (const world::EntityId id : ids) follow_one(scene, id);
        m_find_parts = true;
    } else {
        for (const world::EntityId id : changed.ids) {
            m_find_parts = m_find_parts || asked_of(scene.find(id), id);
            follow_one(scene, id);
        }
        // A kit's pieces changed: its placements' solids are made again (all kits': which changed is not kept).
        // (Looked at only while there are ropes: with none, a kit edit waits for the first, which finds it.)
        if (const u64 kits = m_wanted.empty() ? m_kits : kits_hash(scene); kits != m_kits) {
            m_kits = kits;
            for (auto& [id, t] : m_tied) t.piece[0] = t.piece[1] = Tied::k_not_found;
            for (const world::Entity& e : scene.entities()) {
                if (e.shape != world::Shape::kit) continue;
                solids_of(scene, &e, e.id);
                m_ropes.forget_threaded(e.id); // (its pieces' numbers may mean other pieces now)
            }
        }
    }
    // Which pieces of the breakable kits stand: a placement whose loose ones changed (more came down, or it was
    // put back whole) has its solids made again.
    m_again.clear();
    for (auto it = m_loose_seen.begin(); it != m_loose_seen.end();) {
        if (m_loose == nullptr || m_loose->find(it->first) == m_loose->end()) {
            m_again.push_back(it->first);
            it = m_loose_seen.erase(it);
        } else {
            ++it;
        }
    }
    if (m_loose != nullptr) {
        for (const auto& [id, pieces] : *m_loose) {
            u64 h = 1469598103934665603ull;
            for (const sim::PiecePose& p : pieces) mix(h, &p.piece, sizeof(p.piece));
            const auto [it, added] = m_loose_seen.try_emplace(id, h);
            if (!added && it->second == h) continue;
            it->second = h;
            m_again.push_back(id);
        }
    }
    for (const world::EntityId id : m_again) solids_of(scene, scene.find(id), id);
    // Room again where solids were refused for want of it: all are given once more (those kept wake nothing).
    if (m_short && m_ropes.solid_count() < sim::k_max_rope_solids) {
        m_short = false;
        for (const world::Entity& e : scene.entities()) {
            if (!world::hangs(e.shape)) solids_of(scene, &e, e.id);
        }
    }
}

RopeState::Drawn RopeState::make(world::EntityId id, const sim::Ropes::Line& line) {
    Drawn d;
    d.mesh = m_renderer->add_skinned_mesh(rope_clusters(line), static_cast<u32>(line.points().size()));
    if (d.mesh == render::k_no_mesh) {
        log_warning("editor", "rope " + std::to_string(id) + ": the renderer refused its mesh (tried again when it changes)");
        m_refused.insert(id);
        return d;
    }
    d.form = form_of(line.settings());
    return d;
}

void RopeState::pose(Drawn& d, const sim::Ropes::Line& line) {
    if (d.mesh == render::k_no_mesh || !(d.form == form_of(line.settings())) || line.version() == d.sent) {
        return; // made for another form (its old pose stays), or as last posed
    }
    line.skin(m_skin);
    const geometry::Sphere bounds{line.bounds_center(), line.bounds_radius()};
    if (m_renderer->set_pose(d.mesh, m_skin, bounds)) {
        d.sent = line.version();
        ++m_poses;
    }
}

void RopeState::set_bodies(const sim::HitShapes& characters, const DVec3& camera, const sim::RopeCapsule* player) {
    m_bodies.clear();
    m_capsules.clear();
    if (m_wanted.empty()) { // no ropes: nothing to keep out of
        m_ropes.set_bodies({}, {});
        return;
    }
    // (A rope further than this from the camera does not move: a body near it is not asked about.)
    const double reach = static_cast<double>(m_ropes.settings().distance);
    // (The player first: a line with more limbs about it than it minds leaves out the last given.)
    if (player != nullptr) {
        sim::RopeBody body;
        body.center = (player->a + player->b) * 0.5;
        const DVec3 span = player->b - player->a;
        body.radius = 0.5f * static_cast<float>(std::sqrt(span.x * span.x + span.y * span.y + span.z * span.z)) + player->radius;
        body.first = 0;
        body.count = 1;
        body.id = ~u64{0}; // (no entity's)
        m_capsules.push_back(*player);
        m_bodies.push_back(body);
    }
    characters.all(m_characters);
    for (const sim::HitShapes::Bounded& c : m_characters) {
        const DVec3 d = c.center - camera;
        const double beyond = reach + c.radius;
        if (c.character->capsules.empty() || !(d.x * d.x + d.y * d.y + d.z * d.z < beyond * beyond)) continue;
        // (No more than there is room for: nothing grows in a frame. A crowd past it is not kept out.)
        if (m_bodies.size() >= m_bodies.capacity() || m_capsules.size() + c.character->capsules.size() > m_capsules.capacity()) continue;
        sim::RopeBody body;
        body.center = c.center;
        body.radius = static_cast<float>(c.radius);
        body.first = static_cast<u32>(m_capsules.size());
        body.count = static_cast<u32>(c.character->capsules.size());
        body.id = c.owner;
        for (const sim::HitCapsule& capsule : c.character->capsules) m_capsules.push_back({capsule.a, capsule.b, capsule.radius});
        m_bodies.push_back(body);
    }
    m_ropes.set_bodies(m_bodies, m_capsules);
}

void RopeState::update(const WindState& wind, const DVec3& camera, double seconds, const sim::Ropes::Ground* ground) {
    m_ropes.step(seconds, wind, camera, ground, &m_jobs);
    if (m_renderer == nullptr) return;
    // Meshes for the lowest ids waiting (or resized), a few a frame, within the limit.
    u32 made = 0;
    usize vertices = 0; // made this frame: a big mesh is a frame's whole share
    for (const world::EntityId id : m_wanted) {
        if (made >= meshes_per_frame || vertices >= k_vertices_per_frame) break;
        if (m_refused.count(id) != 0) continue;
        const sim::Ropes::Line* line = m_ropes.find(id);
        if (line == nullptr) continue;
        const Form form = form_of(line->settings());
        const auto it = m_made.find(id);
        if (it == m_made.end()) {
            if (m_made.size() >= k_max_ropes) continue;
            ++made;
            vertices += rope_vertices(*line);
            const Drawn d = make(id, *line);
            if (d.mesh != render::k_no_mesh) m_made[id].current = d;
            continue;
        }
        Made& m = it->second;
        const bool current_fits = m.current.form == form;
        Drawn& r = m.replacement;
        const bool replacement_fits = r.mesh != render::k_no_mesh && r.form == form;
        if (current_fits) {
            if (r.mesh != render::k_no_mesh) m_renderer->remove_mesh(r.mesh); // resized back: never drawn
            r = {};
            continue;
        }
        if (replacement_fits) continue;
        if (r.mesh != render::k_no_mesh) m_renderer->remove_mesh(r.mesh); // for a size it no longer has: never drawn
        ++made;
        vertices += rope_vertices(*line);
        r = make(id, *line);
    }
    // Those that moved posed; those loaded and posed drawn.
    for (auto& [id, m] : m_made) {
        const sim::Ropes::Line* line = m_ropes.find(id);
        if (line == nullptr) continue;
        pose(m.current, *line);
        pose(m.replacement, *line);
        if (!m.current.ready && m.current.sent != 0 && m_renderer->mesh_ready(m.current.mesh)) {
            m.current.ready = true;
            m_drawn[id] = m.current.mesh;
            m_redraw.push_back(id);
        }
        Drawn& r = m.replacement;
        if (r.mesh != render::k_no_mesh && !r.ready && r.sent != 0 && m_renderer->mesh_ready(r.mesh)) {
            r.ready = true;
            m_swaps.push_back(id);
        }
    }
}

std::vector<world::EntityId> RopeState::take_redraw() {
    std::vector<world::EntityId> out = std::move(m_redraw);
    m_redraw.clear();
    return out;
}

usize RopeState::waiting() const { return m_wanted.size() - std::min(m_wanted.size(), m_drawn.size()); }

} // namespace giant::editor
