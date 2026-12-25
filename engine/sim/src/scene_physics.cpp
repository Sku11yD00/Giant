// ScenePhysics: entities and ground tiles as bodies, kept in step.
#include "giant/sim/scene_physics.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>
#include <cmath>
#include <limits>

namespace giant::sim {

namespace {

// Shape, kit, size and body (and mass, for a dynamic one): what a body is
// made from (not where it is, what it is called or how it looks).
bool same_body(const world::Entity& a, const world::Entity& b) {
    return a.shape == b.shape && a.kit == b.kit && a.transform.scale == b.transform.scale && a.body == b.body &&
           (a.body != world::BodyKind::dynamic || a.mass == b.mass);
}

// The kits whose pieces differ, or breakable (their bodies report contacts
// by part), or that came or went, by name. Strength is read at each break.
std::vector<std::string> changed_kits(const std::vector<world::Kit>& was, const std::vector<world::Kit>& now) {
    std::vector<std::string> out;
    const auto find = [](const std::vector<world::Kit>& kits, const std::string& name) -> const world::Kit* {
        for (const world::Kit& k : kits) {
            if (k.name == name) return &k;
        }
        return nullptr;
    };
    for (const world::Kit& k : now) {
        const world::Kit* before = find(was, k.name);
        if (before == nullptr || !(before->pieces == k.pieces) || before->breakable != k.breakable) {
            out.push_back(k.name);
        }
    }
    for (const world::Kit& k : was) {
        if (find(now, k.name) == nullptr) out.push_back(k.name);
    }
    return out;
}

Vec3 abs3(const Vec3& v) { return {std::fabs(v.x), std::fabs(v.y), std::fabs(v.z)}; }
Vec3 mul3(const Vec3& a, const Vec3& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

// A unit shape (cube, sphere, plane as the renderer draws them) scaled by
// `scale`, as a part placed at `offset`, turned by `rotation`. False: no
// collision for that shape.
bool add_part(world::Shape shape, const Vec3& scale, const Vec3& offset, const Quat& rotation,
              std::vector<Part>& parts) {
    const Vec3 s = abs3(scale);
    // A sphere flattened under a centimetre makes a hull Jolt cannot build
    // (or give mass): it does not collide, left out here so it is left out
    // of every list of a kit's parts alike. (Thin boxes are fine: their
    // half extents are kept to a millimetre at least.)
    constexpr float k_min_sphere = 0.01f;
    if (shape == world::Shape::sphere && std::min({s.x, s.y, s.z}) < k_min_sphere) return false;
    switch (shape) {
    case world::Shape::cube:
        parts.push_back({BoxShape{{0.5f * s.x, 0.5f * s.y, 0.5f * s.z}}, offset, rotation});
        return true;
    case world::Shape::sphere: {
        const float lo = std::min({s.x, s.y, s.z});
        const float hi = std::max({s.x, s.y, s.z});
        if (hi - lo <= 1e-4f * hi) {
            parts.push_back({SphereShape{0.5f * hi}, offset, rotation});
            return true;
        }
        // Unevenly scaled: an ellipsoid, as a hull of points round it.
        ConvexShape hull;
        constexpr int k_rings = 6;
        constexpr int k_around = 10;
        hull.points.push_back({0.0f, 0.5f * s.y, 0.0f});
        hull.points.push_back({0.0f, -0.5f * s.y, 0.0f});
        for (int r = 1; r < k_rings; ++r) {
            const float lat = 3.14159265f * (static_cast<float>(r) / k_rings - 0.5f);
            for (int a = 0; a < k_around; ++a) {
                const float lon = 6.28318531f * static_cast<float>(a) / k_around;
                hull.points.push_back({0.5f * s.x * std::cos(lat) * std::cos(lon), 0.5f * s.y * std::sin(lat),
                                       0.5f * s.z * std::cos(lat) * std::sin(lon)});
            }
        }
        parts.push_back({std::move(hull), offset, rotation});
        return true;
    }
    case world::Shape::plane: {
        // A slab half a metre thick whose top is the plane (y = 0 in its frame).
        constexpr float k_half_thickness = 0.25f;
        const Vec3 down = rotate(rotation, Vec3{0.0f, -k_half_thickness, 0.0f});
        parts.push_back({BoxShape{{0.5f * s.x, k_half_thickness, 0.5f * s.z}},
                         {offset.x + down.x, offset.y + down.y, offset.z + down.z},
                         rotation});
        return true;
    }
    case world::Shape::mesh:
    case world::Shape::kit:
    case world::Shape::decal:
    case world::Shape::cloth: // moved by the wind, not bodies (giant/sim/cloth.h)
    case world::Shape::rope:  // (giant/sim/rope.h)
        return false;
    }
    return false;
}

// A part's bounds in its body's frame.
void part_bounds(const Part& part, Vec3& lo, Vec3& hi) {
    Vec3 half{};
    if (const auto* box = std::get_if<BoxShape>(&part.shape)) {
        // A turned box: what its corners reach along each axis.
        const Vec3 x = abs3(rotate(part.rotation, Vec3{box->half_extents.x, 0.0f, 0.0f}));
        const Vec3 y = abs3(rotate(part.rotation, Vec3{0.0f, box->half_extents.y, 0.0f}));
        const Vec3 z = abs3(rotate(part.rotation, Vec3{0.0f, 0.0f, box->half_extents.z}));
        half = {x.x + y.x + z.x, x.y + y.y + z.y, x.z + y.z + z.z};
    } else if (const auto* sphere = std::get_if<SphereShape>(&part.shape)) {
        half = {sphere->radius, sphere->radius, sphere->radius};
    } else if (const auto* hull = std::get_if<ConvexShape>(&part.shape); hull != nullptr && !hull->points.empty()) {
        // (A pre-cut piece's hull need not be centred on its origin: its own reach each way.)
        Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        Vec3 high = low * -1.0f;
        for (const Vec3& p : hull->points) {
            const Vec3 r = rotate(part.rotation, p);
            low = {std::min(low.x, r.x), std::min(low.y, r.y), std::min(low.z, r.z)};
            high = {std::max(high.x, r.x), std::max(high.y, r.y), std::max(high.z, r.z)};
        }
        lo = part.offset + low;
        hi = part.offset + high;
        return;
    }
    lo = part.offset - half;
    hi = part.offset + half;
}

// A size a hair smaller (2 cm across at most, and never under a centimetre: a sphere needs that), so a
// loose piece comes out of the gap it filled rather than wedge in it.
float loose_size(float v) {
    const float m = std::fabs(v);
    const float to = std::max({0.9f * m, m - 0.02f, std::min(m, 0.01f)});
    return v >= 0.0f ? to : -to;
}

// A mesh piece's hulls at `scale` (their points times it), one a part of it (KitPiece::hull_parts);
// `shrunk`: each way loose_size of the whole piece's size, about its own middle (its origin may be
// far from it). None for too few points.
std::vector<ConvexShape> piece_hulls(const world::KitPiece& p, const Vec3& scale, bool shrunk) {
    std::vector<ConvexShape> hulls;
    if (p.hull.size() < 4) return hulls;
    Vec3 low{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    Vec3 high = low * -1.0f;
    const auto add = [&](usize from, usize count) {
        ConvexShape hull;
        hull.points.reserve(count);
        for (usize i = from; i < from + count; ++i) {
            const Vec3 q = mul3(p.hull[i], scale);
            hull.points.push_back(q);
            low = {std::min(low.x, q.x), std::min(low.y, q.y), std::min(low.z, q.z)};
            high = {std::max(high.x, q.x), std::max(high.y, q.y), std::max(high.z, q.z)};
        }
        hulls.push_back(std::move(hull));
    };
    usize from = 0;
    for (const u32 count : p.hull_parts) {
        if (count < 4 || from + count > p.hull.size()) break; // (a kit made by hand that does not add up)
        add(from, count);
        from += count;
    }
    if (hulls.empty()) add(0, p.hull.size());
    if (shrunk) {
        const Vec3 middle = (low + high) * 0.5f;
        const Vec3 size = high - low;
        const auto by = [](float s) { return s > 1e-6f ? loose_size(s) / s : 1.0f; };
        const Vec3 f{by(size.x), by(size.y), by(size.z)};
        for (ConvexShape& hull : hulls)
            for (Vec3& q : hull.points) q = middle + mul3(q - middle, f);
    }
    return hulls;
}

// A kit piece's parts: a mesh piece by its hulls (a pre-cut file's), the rest as add_part. How many.
usize add_piece_parts(const world::KitPiece& p, const Vec3& scale, const Vec3& offset, const Quat& rotation,
                      std::vector<Part>& parts) {
    if (p.whole) return 0;
    if (p.shape != world::Shape::mesh) return add_part(p.shape, scale, offset, rotation, parts) ? 1 : 0;
    std::vector<ConvexShape> hulls = piece_hulls(p, scale, false);
    for (ConvexShape& hull : hulls) parts.push_back({std::move(hull), offset, rotation});
    return hulls.size();
}

// Whether a piece is part of what stands whole (not the uncut look, not cut from another).
bool stands_whole(const world::KitPiece& p) { return !p.whole && p.parent == world::k_no_parent; }

// Which kit piece each part of a kit's body is (pieces that collide, in order).
std::vector<u32> kit_parts(const world::Kit& kit, const Vec3& scale) {
    std::vector<u32> out;
    std::vector<Part> scratch;
    for (u32 i = 0; i < kit.pieces.size(); ++i) {
        scratch.clear();
        if (!stands_whole(kit.pieces[i])) continue;
        const usize made = add_piece_parts(kit.pieces[i], mul3(kit.pieces[i].transform.scale, scale), {}, {}, scratch);
        out.insert(out.end(), made, i);
    }
    return out;
}

// A piece's place in the world, as the renderer puts it.
world::Transform piece_place(const world::Transform& parent, const world::Transform& child) {
    world::Transform out;
    const Vec3 scaled{static_cast<float>(child.position.x) * parent.scale.x,
                      static_cast<float>(child.position.y) * parent.scale.y,
                      static_cast<float>(child.position.z) * parent.scale.z};
    const Vec3 offset = rotate(parent.rotation, scaled);
    out.position = parent.position + DVec3{offset.x, offset.y, offset.z};
    out.rotation = normalize(parent.rotation * child.rotation);
    out.scale = mul3(parent.scale, child.scale);
    return out;
}

// Whether a tracked placement's kept pieces are the record's (none: none).
bool same_kept(const std::vector<world::KeptPiece>& had, const world::KeptKit* now) {
    return now == nullptr ? had.empty() : had == now->pieces;
}

// Pieces this close (metres) count as touching: holding each other up.
constexpr float k_touching = 0.02f;
// Pieces whose bottom is this close to the kit's lowest stand on the ground.
constexpr float k_footing = 0.05f;
// Sizes of each kit whose whole pieces are kept (ScenePhysics::whole).
constexpr usize k_whole_sizes = 8;
// Of a cut piece's bounds, the share its hull fills (Voronoi cells: about half).
constexpr float k_hull_fill = 0.5f;
// Fastest a blow sends a piece flying (m/s).
constexpr float k_max_push = 15.0f;
// How fast a piece shot out (strike) is sent the way the shots went (m/s).
constexpr float k_bullet_push = 1.5f;

} // namespace

// A breakable kit placement with pieces loose.
struct ScenePhysics::Broken {
    struct Piece {
        bool collides = false;
        bool loose = false;
        bool footing = false; // stands on the ground
        Vec3 lo{};            // bounds in the placement's frame
        Vec3 hi{};
        float volume = 0.0f;  // cubic metres of it, about: its parts' bounds, k_hull_fill of each
        std::vector<u32> touching;
        BodyId body = k_no_body; // loose: its own
        bool rubble = false;     // loose with no body: lying as rubble
        bool kept = false;       // loose as the scene's kept damage says (no body)
        bool split = false;      // loose as its children (cut from it): drawn no more, no body
        std::vector<u32> children; // the pieces cut from it (world::KitPiece::parent)
    };
    std::vector<Piece> pieces;
    std::vector<u32> standing_parts; // the standing body's parts: which piece each is
    float lowest = 0.0f;             // the lowest piece's bottom in the placement's frame
    float reach = 0.0f;              // the farthest any piece's bounds reach from the placement's origin
    // Over each piece, its bounds' centre's distance plus half their diagonal: at scale 1, times a
    // placement's largest scale it bounds how far that placement reaches (rotated pieces and
    // uneven scales included; a metre more covers a plane's fixed thickness).
    float reach_bound = 0.0f;

    // The pieces of `kit` placed at `at`: their bounds, which touch, which stand on the ground.
    Broken(const world::Kit& kit, const world::Transform& at) {
        pieces.resize(kit.pieces.size());
        float bottom = std::numeric_limits<float>::max();
        std::vector<Part> scratch;
        for (usize i = 0; i < kit.pieces.size(); ++i) {
            const world::KitPiece& p = kit.pieces[i];
            scratch.clear();
            const Vec3 offset{static_cast<float>(p.transform.position.x) * at.scale.x,
                              static_cast<float>(p.transform.position.y) * at.scale.y,
                              static_cast<float>(p.transform.position.z) * at.scale.z};
            if (p.parent != world::k_no_parent && p.parent < kit.pieces.size()) pieces[p.parent].children.push_back(static_cast<u32>(i));
            if (add_piece_parts(p, mul3(p.transform.scale, at.scale), offset, p.transform.rotation, scratch) == 0) continue;
            Piece& piece = pieces[i];
            for (usize k = 0; k < scratch.size(); ++k) {
                Vec3 lo, hi;
                part_bounds(scratch[k], lo, hi);
                piece.lo = k == 0 ? lo : Vec3{std::min(piece.lo.x, lo.x), std::min(piece.lo.y, lo.y), std::min(piece.lo.z, lo.z)};
                piece.hi = k == 0 ? hi : Vec3{std::max(piece.hi.x, hi.x), std::max(piece.hi.y, hi.y), std::max(piece.hi.z, hi.z)};
                const Vec3 size = hi - lo;
                piece.volume += size.x * size.y * size.z * k_hull_fill;
            }
            if (!stands_whole(p)) {
                // Cut from another: bounds of its own (for its weight and fall when its parent
                // splits), but no part of the standing body.
                continue;
            }
            piece.collides = true;
            bottom = std::min(bottom, piece.lo.y);
            standing_parts.insert(standing_parts.end(), scratch.size(), static_cast<u32>(i));
        }
        for (usize i = 0; i < pieces.size(); ++i) {
            Piece& p = pieces[i];
            p.footing = p.collides && (p.lo.y <= bottom + k_footing || kit.pieces[i].anchor);
        }
        lowest = bottom == std::numeric_limits<float>::max() ? 0.0f : bottom;
        // Touching: bounds within k_touching. Swept along x (sorted by their
        // low x, each looks on only while the next starts before it ends), so
        // a kit of thousands of pieces is not every pair (a castle of 4096
        // pieces was 8 million tests, each blow near it).
        std::vector<u32> order;
        order.reserve(pieces.size());
        for (u32 i = 0; i < pieces.size(); ++i) {
            if (!pieces[i].collides) continue;
            order.push_back(i);
            const Piece& p = pieces[i];
            for (const float x : {p.lo.x, p.hi.x}) {
                for (const float y : {p.lo.y, p.hi.y}) {
                    for (const float z : {p.lo.z, p.hi.z}) reach = std::max(reach, std::sqrt(x * x + y * y + z * z));
                }
            }
            reach_bound = std::max(reach_bound, length((p.lo + p.hi) * 0.5f) + length((p.hi - p.lo) * 0.5f));
        }
        std::sort(order.begin(), order.end(), [this](u32 a, u32 b) {
            return pieces[a].lo.x < pieces[b].lo.x || (pieces[a].lo.x == pieces[b].lo.x && a < b);
        });
        for (usize oi = 0; oi < order.size(); ++oi) {
            const Piece& a = pieces[order[oi]];
            for (usize oj = oi + 1; oj < order.size(); ++oj) {
                const Piece& b = pieces[order[oj]];
                if (b.lo.x > a.hi.x + k_touching) break; // (and every one after it)
                if (a.lo.y > b.hi.y + k_touching || b.lo.y > a.hi.y + k_touching || a.lo.z > b.hi.z + k_touching ||
                    b.lo.z > a.hi.z + k_touching) {
                    continue;
                }
                pieces[order[oi]].touching.push_back(order[oj]);
                pieces[order[oj]].touching.push_back(order[oi]);
            }
        }
        // (In piece order, as the pairs were once found: the same walks.)
        for (Piece& p : pieces) std::sort(p.touching.begin(), p.touching.end());
    }
};

// A tile's shape, made on the builder's worker.
struct ScenePhysics::Build {
    u64 versions[4] = {};
    BodyDesc desc;          // where the tile goes (its height samples are moved into the shape)
    PreparedShape shape;    // set by the job
    std::atomic<bool> done{false};
    std::atomic<bool> superseded{false}; // a newer build (or none) took its place: skip the work
};

ScenePhysics::ScenePhysics(PhysicsWorld& physics, const ScenePhysicsSettings& settings)
    : m_physics(physics), m_settings(settings) {}

ScenePhysics::~ScenePhysics() {
    m_builder.wait(m_builds);
    m_closing = true;
    clear();
}

bool ScenePhysics::clear(usize others) {
    std::vector<BodyId> gone;
    gone.reserve(m_entities.size() + m_tiles.size());
    for (const auto& [id, t] : m_entities) {
        if (t.body != k_no_body) gone.push_back(t.body);
    }
    for (const auto& [body, piece] : m_piece_bodies) gone.push_back(body);
    for (const world::EntityId id : m_broken) m_redraw.push_back(id);
    for (const auto& [cell, tile] : m_tiles) {
        if (tile.body != k_no_body) gone.push_back(tile.body);
        if (tile.building != nullptr) tile.building->superseded.store(true, std::memory_order_relaxed);
    }
    gone.insert(gone.end(), m_tiles_leaving.begin(), m_tiles_leaving.end());
    bool whole = false;
    if (!m_closing && gone.size() + others > 0 && gone.size() + others == m_physics.size()) {
        m_physics.clear(); // all of them ours (and the others'): a fresh world, the old let go off the frame
        whole = true;
    } else {
        m_physics.remove_many(gone, false); // all of ours: nothing left to wake
    }
    for (const auto& [id, pose] : m_poses) m_redraw.push_back(id);
    // Freeing tens of thousands of entries takes milliseconds: on the
    // builder's worker, off the frame.
    struct Garbage {
        std::unordered_map<world::EntityId, Tracked> entities;
        std::unordered_map<BodyId, world::EntityId> by_body;
        std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> tiles;
        std::unordered_set<world::EntityId> queued;
    };
    auto garbage = std::make_unique<Garbage>(
        Garbage{std::move(m_entities), std::move(m_by_body), std::move(m_tiles), std::move(m_queued)});
    m_builder.submit(m_builds, [g = std::shared_ptr<Garbage>(std::move(garbage))]() mutable { g.reset(); });
    m_entities = {};
    m_by_body = {};
    m_poses.clear();
    m_moving.clear();
    m_still.clear();
    m_blending.clear();
    m_settling.clear();
    m_piece_poses.clear();
    m_piece_bodies.clear();
    m_broken.clear();
    m_worn.clear();
    m_rubble = 0;
    m_kept = 0;
    m_queue.clear();
    m_dynamic_queue.clear();
    m_dynamic_queued.clear();
    m_edited.clear();
    m_driven.clear(); // (another scene's ids)
    m_released.clear();
    m_queued = {};
    m_scan.clear();
    m_scan_at = 0;
    m_tiles = {}; // builds on their way finish into nothing
    m_tile_queue.clear();
    m_tile_queued.clear();
    m_building.clear();
    m_tiles_leaving.clear();
    m_kits.clear();
    m_whole.clear();
    m_hulls.clear();
    m_scene = 0;
    return whole;
}

void ScenePhysics::drop_pose(world::EntityId id) {
    m_moving.erase(id); // (drawn again where the scene puts it: into the voxel world)
    m_still.erase(id);
    if (m_poses.erase(id) != 0) m_redraw.push_back(id);
}

const world::Kit* ScenePhysics::find_kit(const std::string& name) const {
    for (const world::Kit& k : m_kits) {
        if (k.name == name) return &k;
    }
    return nullptr;
}

BodyDesc ScenePhysics::entity_body(const world::Kit* kit, const world::Entity& e) const {
    BodyDesc d;
    if (e.body == world::BodyKind::none) return d;
    d.position = e.transform.position;
    d.rotation = e.transform.rotation;
    d.user = e.id;
    if (e.shape == world::Shape::kit) {
        if (kit == nullptr) return d;
        const Vec3& ps = e.transform.scale;
        for (const world::KitPiece& p : kit->pieces) {
            // As the renderer places a piece: its offset scaled by the kit's scale.
            const Vec3 offset{static_cast<float>(p.transform.position.x) * ps.x,
                              static_cast<float>(p.transform.position.y) * ps.y,
                              static_cast<float>(p.transform.position.z) * ps.z};
            if (stands_whole(p)) add_piece_parts(p, mul3(p.transform.scale, ps), offset, p.transform.rotation, d.parts);
        }
        d.motion = Motion::fixed; // a kit never falls whole: a breakable one breaks
        d.report_parts = kit->breakable; // which piece a blow strikes
        hull_shapes(*kit, ps); // (its loose hull pieces' shapes made ahead, off this thread)
        return d;
    }
    add_part(e.shape, e.transform.scale, {}, {}, d.parts);
    if (e.body == world::BodyKind::dynamic) {
        d.motion = Motion::dynamic;
        d.mass = e.mass;
    }
    return d;
}

void ScenePhysics::enqueue(const world::Scene& scene, world::EntityId id) {
    // Moved by an edit: drawn where it was put now, though its body may wait.
    if (m_poses.count(id) != 0) {
        const world::Entity* e = scene.find(id);
        const auto it = m_entities.find(id);
        if (e == nullptr || it == m_entities.end() || !(e->transform.position == it->second.look.transform.position) ||
            !(e->transform.rotation == it->second.look.transform.rotation)) {
            drop_pose(id);
            m_edited.insert(id);
        }
    }
    // A dynamic one (now, or as its body was made) goes to its own queue,
    // with its share of each sync: an edit to it never waits behind a
    // stream of fixed ones.
    const world::Entity* e = scene.find(id);
    const auto it = m_entities.find(id);
    const bool dynamic = (e != nullptr && e->body == world::BodyKind::dynamic && e->shape != world::Shape::kit) ||
                         (it != m_entities.end() && it->second.dynamic);
    if (dynamic) {
        if (m_dynamic_queued.insert(id).second) m_dynamic_queue.push_back(id);
    } else if (m_queued.insert(id).second) {
        m_queue.push_back(id);
    }
}

void ScenePhysics::enqueue_tile(world::CellCoord cell) {
    if (m_tile_queued.insert(cell).second) m_tile_queue.push_back(cell);
}

u32 ScenePhysics::sync_entity(const world::Scene& scene, world::EntityId id, std::vector<Made>& made,
                              std::vector<BodyId>& gone) {
    m_edited.erase(id);
    const world::Entity* e = scene.find(id);
    const auto it = m_entities.find(id);
    const world::KeptKit* kept = e != nullptr ? kept_of(scene, *e) : nullptr;
    const bool kept_same = it == m_entities.end() ? kept == nullptr : same_kept(it->second.kept, kept);
    if (it != m_entities.end() && it->second.broken != nullptr) {
        const Tracked& t = it->second;
        const bool unchanged = e != nullptr && !t.remake && kept_same && same_body(t.look, *e) &&
                               t.look.transform.position == e->transform.position &&
                               t.look.transform.rotation == e->transform.rotation;
        if (!unchanged) {
            mend(id, it->second, gone); // moved, resized or gone: whole again first
            it->second.remake = true;
        }
    }
    if (e == nullptr) {
        if (it != m_entities.end()) {
            if (it->second.body != k_no_body) {
                gone.push_back(it->second.body);
                m_by_body.erase(it->second.body);
            }
            m_entities.erase(it);
        }
        m_worn.erase(id);
        m_released.erase(id);
        m_poses.erase(id); // gone from the scene: nothing to draw
        m_moving.erase(id);
        m_still.erase(id);
        return 1;
    }
    if (it != m_entities.end() && !it->second.remake && kept_same && same_body(it->second.look, *e)) {
        Tracked& t = it->second;
        if (t.look.transform.position == e->transform.position && t.look.transform.rotation == e->transform.rotation) {
            return 1; // unchanged where it counts (a colour, a name)
        }
        // Moved by an edit: put there, at rest, and drawn there.
        if (t.body != k_no_body) {
            m_physics.set_transform(t.body, e->transform.position, e->transform.rotation);
            if (t.dynamic) m_physics.set_velocity(t.body, {}, {});
        }
        t.look.transform = e->transform;
        t.wear.clear();
        m_worn.erase(id);
        drop_pose(id);
        return 1;
    }
    if (it != m_entities.end() && it->second.body != k_no_body) {
        gone.push_back(it->second.body);
        m_by_body.erase(it->second.body);
    }
    drop_pose(id);
    Tracked& t = m_entities[id];
    t = Tracked{};
    m_worn.erase(id);
    t.look = *e;
    const world::Kit* kit = e->shape == world::Shape::kit ? find_kit(e->kit) : nullptr;
    // Kept damage: the pieces it says came down lie where it says (no
    // bodies), the rest stand as one body.
    BodyDesc desc = kept != nullptr && kit != nullptr ? make_kept(id, t, *kit, kept->pieces) : entity_body(kit, *e);
    // Driven (a cutscene's track): kinematic while it is, so it pushes and is not pushed. (Kits stay
    // fixed: their breaking goes by a fixed body.)
    const auto driven = kit == nullptr ? m_driven.find(id) : m_driven.end();
    const bool kinematic = driven != m_driven.end();
    if (kinematic) {
        desc.motion = Motion::kinematic;
        // (Sent somewhere: made there, so what stands on it is not dropped home for a step.)
        if (driven->second.sent) {
            desc.position = driven->second.sent->position;
            desc.rotation = driven->second.sent->rotation;
        }
    }
    // A dynamic one let go: made where it was last driven, at rest, and drawn there.
    if (const auto released = m_released.find(id); released != m_released.end()) {
        const world::Transform& placed = released->second.placed;
        const bool edited = !(placed.position == e->transform.position) || !(placed.rotation == e->transform.rotation);
        if (!kinematic && !edited && desc.motion == Motion::dynamic && !desc.parts.empty()) {
            desc.position = released->second.at.position;
            desc.rotation = released->second.at.rotation;
            world::Transform& pose = m_poses[id];
            pose = released->second.at;
            pose.scale = e->transform.scale;
            m_redraw.push_back(id);
            m_moving.insert(id);
            m_still[id] = 0;
        }
        m_released.erase(released);
    }
    const u32 cost = std::max<u32>(1, static_cast<u32>(desc.parts.size())); // a kit's pieces count each
    if (!desc.parts.empty()) {
        const bool dynamic = desc.motion == Motion::dynamic;
        made.push_back({id, std::move(desc), dynamic, kinematic});
    }
    return cost;
}

bool ScenePhysics::entities_waiting() const {
    return !m_queue.empty() || !m_dynamic_queue.empty() || m_scan_at < m_scan.size();
}

bool ScenePhysics::ground_waiting(const world::Terrain& terrain, const DVec3& at) const {
    if (m_tile_queued.empty() && m_building.empty()) return false;
    const world::CellCoord c = terrain.tile_of(at.x, at.z);
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const world::CellCoord n{c.x + dx, c.z + dz};
            if (m_tile_queued.count(n) != 0) return true;
            const auto it = m_tiles.find(n);
            if (it != m_tiles.end() && it->second.building != nullptr && it->second.body == k_no_body) return true;
        }
    }
    return false;
}

void ScenePhysics::sync_entities(const world::Scene& scene, u32 budget) {
    std::vector<Made> made;
    std::vector<BodyId> gone;
    // A new dynamic body waits for what it could land on: the fixed bodies
    // waiting, and the ground round it.
    const auto is_new_dynamic = [&](world::EntityId id, const world::Entity* e) {
        if (e == nullptr || e->body != world::BodyKind::dynamic || e->shape == world::Shape::kit) return false;
        const auto it = m_entities.find(id);
        return it == m_entities.end() || !it->second.dynamic;
    };
    // An eighth kept for dynamic ones (an edit to one must not wait on a
    // stream of fixed ones).
    const u32 reserve = budget / 8;
    u32 fixed_budget = budget - reserve;
    const auto next_fixed = [&](world::EntityId& id) {
        if (!m_queue.empty()) {
            id = m_queue.front();
            m_queue.pop_front();
            m_queued.erase(id);
            return true;
        }
        if (m_scan_at < m_scan.size()) {
            id = m_scan[m_scan_at++];
            if (m_scan_at == m_scan.size()) {
                m_scan.clear();
                m_scan_at = 0;
            }
            return true;
        }
        return false;
    };
    world::EntityId id = 0;
    while (fixed_budget > 0 && next_fixed(id)) {
        const world::Entity* e = scene.find(id);
        if (is_new_dynamic(id, e)) {
            if (m_dynamic_queued.insert(id).second) m_dynamic_queue.push_back(id);
            --fixed_budget;
            continue;
        }
        const u32 cost = sync_entity(scene, id, made, gone);
        fixed_budget -= std::min(cost, fixed_budget); // a big kit may overrun it, never the reserve
    }
    budget = reserve + fixed_budget;
    const bool fixed_waiting = !m_queue.empty() || m_scan_at < m_scan.size();
    usize looked = 0;
    const usize waiting = m_dynamic_queue.size();
    while (budget > 0 && looked < waiting && !m_dynamic_queue.empty()) {
        ++looked;
        id = m_dynamic_queue.front();
        m_dynamic_queue.pop_front();
        const world::Entity* e = scene.find(id);
        if (is_new_dynamic(id, e) && (fixed_waiting || ground_waiting(scene.terrain, e->transform.position))) {
            m_dynamic_queue.push_back(id); // later
            --budget;
            continue;
        }
        m_dynamic_queued.erase(id);
        const u32 cost = sync_entity(scene, id, made, gone);
        budget -= std::min(cost, budget);
    }
    if (!made.empty()) {
        std::vector<BodyDesc> descs;
        descs.reserve(made.size());
        for (Made& m : made) descs.push_back(std::move(m.desc));
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < made.size(); ++k) {
            Tracked& t = m_entities[made[k].id];
            t.body = ids[k];
            t.dynamic = made[k].dynamic && ids[k] != k_no_body;
            t.kinematic = made[k].kinematic && ids[k] != k_no_body;
            if (ids[k] != k_no_body) m_by_body[ids[k]] = made[k].id;
            // A driven one made where it was last sent: at that scale too, and moved on from there.
            if (t.kinematic) {
                if (const auto d = m_driven.find(made[k].id); d != m_driven.end() && d->second.sent) {
                    d->second.body = ids[k];
                    d->second.scaled = {1.0f, 1.0f, 1.0f};
                    rescale_driven(d->second, t, d->second.sent->scale);
                }
            }
        }
    }
    // Old bodies go after the new ones are in (what rested on them wakes).
    m_physics.remove_many(gone);
}

void ScenePhysics::sync_tiles(world::Terrain& terrain, u32 budget, u32 removals) {
    const world::TerrainChanges changes = terrain.take_physics_changes();
    if (changes.all) {
        for (const auto& [cell, heights] : terrain.tiles()) enqueue_tile(cell);
        for (const auto& [cell, tile] : m_tiles) enqueue_tile(cell);
    } else {
        for (const world::CellCoord c : changes.tiles) {
            // The tile, and those whose far edge is its first row or column.
            enqueue_tile(c);
            enqueue_tile({c.x - 1, c.z});
            enqueue_tile({c.x, c.z - 1});
            enqueue_tile({c.x - 1, c.z - 1});
        }
    }
    const u32 n = terrain.samples();
    std::vector<BodyId> gone;
    while (budget > 0 && !m_tile_queue.empty()) {
        const world::CellCoord cell = m_tile_queue.front();
        m_tile_queue.pop_front();
        m_tile_queued.erase(cell);
        const world::Terrain::Heights* own = terrain.find(cell);
        if (own == nullptr) {
            const auto it = m_tiles.find(cell);
            if (it != m_tiles.end()) {
                // (Its body goes with a later sync's share: no budget is spent here.)
                if (it->second.body != k_no_body) m_tiles_leaving.push_back(it->second.body);
                if (it->second.building != nullptr) it->second.building->superseded.store(true, std::memory_order_relaxed);
                m_tiles.erase(it); // a build on its way finishes into nothing
            }
            continue;
        }
        const u64 versions[4] = {terrain.version(cell), terrain.version({cell.x + 1, cell.z}),
                                 terrain.version({cell.x, cell.z + 1}), terrain.version({cell.x + 1, cell.z + 1})};
        Tile& t = m_tiles[cell];
        const u64* have = t.building != nullptr ? t.building->versions : t.versions;
        if ((t.body != k_no_body || t.building != nullptr) && std::equal(versions, versions + 4, have)) continue;
        --budget;
        // The tile's samples and the next tiles' first row and column, as the
        // finest mesh draws it (no seams between tiles); NaN where no ground.
        auto build = std::make_shared<Build>();
        std::copy(versions, versions + 4, build->versions);
        HeightShape h;
        h.samples = n + 1;
        h.spacing = static_cast<float>(terrain.spacing());
        h.heights.resize(static_cast<usize>(h.samples) * h.samples, std::numeric_limits<float>::quiet_NaN());
        for (u32 j = 0; j < n; ++j) {
            std::copy_n(own->begin() + static_cast<std::ptrdiff_t>(j) * n, n,
                        h.heights.begin() + static_cast<std::ptrdiff_t>(j) * h.samples);
        }
        const i64 i0 = static_cast<i64>(cell.x) * n;
        const i64 j0 = static_cast<i64>(cell.z) * n;
        for (u32 k = 0; k <= n; ++k) {
            if (const std::optional<float> v = terrain.sample(i0 + n, j0 + k, &cell)) {
                h.heights[static_cast<usize>(k) * h.samples + n] = *v; // the +x edge
            }
            if (const std::optional<float> v = terrain.sample(i0 + k, j0 + n, &cell)) {
                h.heights[static_cast<usize>(n) * h.samples + k] = *v; // the +z edge
            }
        }
        const double tile = terrain.tile_size();
        build->desc.position = {static_cast<double>(cell.x) * tile, 0.0, static_cast<double>(cell.z) * tile};
        build->desc.parts.push_back({std::move(h)});
        build->desc.friction = 0.8f;
        if (t.building == nullptr) {
            m_building.push_back(cell);
        } else {
            t.building->superseded.store(true, std::memory_order_relaxed); // else already listed
        }
        t.building = build;
        m_builder.submit(m_builds, [build, &physics = m_physics] {
            if (!build->superseded.load(std::memory_order_relaxed)) build->shape = physics.prepare(build->desc);
            build->desc.parts.clear(); // the samples are in the shape now
            build->done.store(true, std::memory_order_release);
        });
    }
    for (; removals > 0 && !m_tiles_leaving.empty(); --removals) {
        gone.push_back(m_tiles_leaving.front());
        m_tiles_leaving.pop_front();
    }
    m_physics.remove_many(gone);
}

void ScenePhysics::finish_tiles(bool wait) {
    if (m_building.empty()) return;
    if (wait) m_builder.wait(m_builds);
    std::vector<world::CellCoord> ready;
    std::vector<BodyDesc> descs;
    std::vector<PreparedShape> shapes;
    std::vector<BodyId> gone;
    std::erase_if(m_building, [&](world::CellCoord cell) {
        const auto it = m_tiles.find(cell);
        if (it == m_tiles.end() || it->second.building == nullptr) return true; // gone meanwhile
        Build& b = *it->second.building;
        if (!b.done.load(std::memory_order_acquire)) return false;
        ready.push_back(cell);
        descs.push_back(b.desc);
        shapes.push_back(b.shape);
        return true;
    });
    if (ready.empty()) return;
    const std::vector<BodyId> ids = m_physics.add_many(descs, shapes);
    for (usize k = 0; k < ready.size(); ++k) {
        Tile& t = m_tiles[ready[k]];
        if (t.body != k_no_body) gone.push_back(t.body); // the old ground held until now
        t.body = ids[k];
        std::copy(t.building->versions, t.building->versions + 4, t.versions);
        t.building.reset();
    }
    m_physics.remove_many(gone);
}

void ScenePhysics::sync(world::Scene& scene, std::span<const world::EntityId> changed, bool all) {
    if (scene.identity() != m_scene) {
        clear();
        m_scene = scene.identity();
        all = true;
    }
    if (!(scene.kits == m_kits)) {
        // A kit's pieces changed: its placements are made again.
        const std::vector<std::string> kits = changed_kits(m_kits, scene.kits);
        m_kits = scene.kits;
        m_whole.clear();
    m_hulls.clear();
        for (auto& [id, t] : m_entities) {
            if (t.look.shape == world::Shape::kit && std::find(kits.begin(), kits.end(), t.look.kit) != kits.end()) {
                t.remake = true;
                enqueue(scene, id);
            }
        }
    }
    if (all) {
        // Everything: what is in the scene (looked at in turn, a share a
        // sync), and what is no longer.
        m_scan.clear();
        m_scan.reserve(scene.entities().size());
        for (const world::Entity& e : scene.entities()) m_scan.push_back(e.id);
        m_scan_at = 0;
        for (const auto& [id, t] : m_entities) {
            if (scene.find(id) == nullptr) enqueue(scene, id);
        }
        // Drawn where they were put until their bodies catch up.
        std::vector<world::EntityId> moved;
        for (const auto& [id, pose] : m_poses) moved.push_back(id);
        for (const world::EntityId id : moved) enqueue(scene, id);
    } else {
        for (const world::EntityId id : changed) enqueue(scene, id);
    }
    finish_tiles(false);
    sync_tiles(scene.terrain, m_settings.tiles_per_sync, m_settings.tile_removals_per_sync);
    sync_entities(scene, m_settings.entities_per_sync);
}

void ScenePhysics::flush(world::Scene& scene, std::span<const world::EntityId> changed, bool all) {
    sync(scene, changed, all);
    sync_tiles(scene.terrain, ~u32{0}, ~u32{0});
    finish_tiles(true);
    sync_entities(scene, ~u32{0});
}

usize ScenePhysics::update_poses() {
    settle_poses(); // (first: what moves in this update counts from 0)
    break_from_hits(); // the last step's blows
    // Those the last step moved join those on their way between steps (both in id order).
    m_blend_scratch.clear();
    std::set_union(m_blending.begin(), m_blending.end(), m_physics.moved().begin(), m_physics.moved().end(),
                   std::back_inserter(m_blend_scratch));
    m_blending.clear();
    usize moved = 0;
    for (const BodyId body : m_blend_scratch) {
        DVec3 position;
        Quat rotation;
        bool still = true;
        if (m_settings.smooth) {
            const std::optional<DrawnPose> d = m_physics.drawn(body);
            if (!d) continue;
            position = d->position;
            rotation = d->rotation;
            still = d->still;
        } else {
            const std::optional<BodyState> s = m_physics.state(body);
            if (!s) continue;
            position = s->position;
            rotation = s->rotation;
        }
        // (Moved by this update's steps: how fast, for a loose piece's creep.)
        const bool stepped = std::binary_search(m_physics.moved().begin(), m_physics.moved().end(), body);
        if (!pose_body(body, position, normalize(rotation), stepped)) continue;
        ++moved;
        if (!still) m_blending.push_back(body); // (on its way: posed again next update, step or not)
    }
    return moved;
}

bool ScenePhysics::pose_body(BodyId body, const DVec3& position, const Quat& rotation, bool stepped) {
    if (const auto piece = m_piece_bodies.find(body); piece != m_piece_bodies.end()) {
        // (In piece order: found, not looked through; a building of 500 loose pieces poses each frame.)
        std::vector<PiecePose>& poses = m_piece_poses[piece->second.entity];
        const u32 want = piece->second.piece;
        for (auto it = std::lower_bound(poses.begin(), poses.end(), want,
                                        [](const PiecePose& p, u32 k) { return p.piece < k; });
             it != poses.end() && it->piece == want; ++it) {
            it->at.position = position;
            it->at.rotation = rotation;
            it->still = 0;
            if (stepped) { // (counted by the updates its body moved in, not the frames drawn between)
                const std::optional<BodyState> s = m_physics.state(body);
                const bool creep = s && length(s->linear_velocity) <= PiecePose::k_creep &&
                                   length(s->angular_velocity) <= 2.0f * PiecePose::k_creep;
                it->creeping = creep ? std::min(it->creeping + 1, PiecePose::k_still) : 0;
            }
        }
        m_settling.insert(piece->second.entity);
        m_redraw.push_back(piece->second.entity);
        return true;
    }
    const auto owner = m_by_body.find(body);
    if (owner == m_by_body.end()) return false;
    const auto it = m_entities.find(owner->second);
    if (it == m_entities.end() || !it->second.dynamic) return false;
    // An edit waiting to be seen: its old body is not where it is drawn.
    if (m_edited.count(owner->second) != 0) return false;
    world::Transform& pose = m_poses[owner->second];
    pose.position = position;
    pose.rotation = rotation;
    pose.scale = it->second.look.transform.scale;
    m_redraw.push_back(owner->second);
    m_moving.insert(owner->second); // kept out of the voxel world until still
    m_still[owner->second] = 0;
    return true;
}

void ScenePhysics::settle_poses() {
    // Moving pieces and entities, an update further from their last move
    // (one that moved k_still updates ago and not since is still now):
    // still long enough, drawn again (into the voxel world).
    for (auto kit = m_settling.begin(); kit != m_settling.end();) {
        const auto poses = m_piece_poses.find(*kit);
        bool any = false;
        if (poses != m_piece_poses.end()) {
            for (PiecePose& pose : poses->second) {
                if (!pose.moving()) continue;
                if (++pose.still == PiecePose::k_still) m_redraw.push_back(*kit);
                any = any || pose.moving();
            }
        }
        kit = any ? std::next(kit) : m_settling.erase(kit);
    }
    for (auto it = m_still.begin(); it != m_still.end();) {
        const world::EntityId id = it->first;
        if (m_poses.count(id) == 0) { // its pose gone: drawn again where the scene puts it
            m_moving.erase(id);
            m_redraw.push_back(id);
            it = m_still.erase(it);
        } else if (++it->second >= PiecePose::k_still) {
            m_moving.erase(id);
            m_redraw.push_back(id);
            it = m_still.erase(it);
        } else {
            ++it;
        }
    }
}

bool ScenePhysics::place(world::EntityId entity, const DVec3& position, const Quat& rotation) {
    const auto it = m_entities.find(entity);
    if (it == m_entities.end() || !it->second.dynamic || it->second.body == k_no_body) return false;
    if (m_edited.count(entity) != 0) return false;
    const bool finite = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
                        std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z) &&
                        std::isfinite(rotation.w);
    const auto sq = [](float v) { return static_cast<double>(v) * static_cast<double>(v); };
    const double len = std::sqrt(sq(rotation.x) + sq(rotation.y) + sq(rotation.z) + sq(rotation.w));
    if (!finite || std::fabs(len - 1.0) > 1e-3) return false;
    const Quat q = normalize(rotation);
    m_physics.set_transform(it->second.body, position, q);
    m_physics.set_velocity(it->second.body, {}, {});
    world::Transform& pose = m_poses[entity];
    pose.position = position;
    pose.rotation = q;
    pose.scale = it->second.look.transform.scale;
    m_redraw.push_back(entity);
    return true;
}

void ScenePhysics::reset_poses() {
    m_released.clear(); // (all back where the scene has them)
    for (const world::EntityId id : m_worn) {
        if (const auto it = m_entities.find(id); it != m_entities.end()) it->second.wear.clear();
    }
    m_worn.clear();
    // Broken kits whole again: their loose pieces back, as one body.
    std::vector<BodyId> gone;
    std::vector<world::EntityId> mended(m_broken.begin(), m_broken.end());
    std::sort(mended.begin(), mended.end());
    std::vector<world::EntityId> made_ids;
    std::vector<BodyDesc> descs;
    for (const world::EntityId id : mended) {
        const auto it = m_entities.find(id);
        if (it == m_entities.end()) continue;
        Tracked& t = it->second;
        // Broken only as its kept damage says: it stays so.
        if (t.broken != nullptr && std::all_of(t.broken->pieces.begin(), t.broken->pieces.end(),
                                               [](const Broken::Piece& p) { return !p.loose || p.kept; })) {
            continue;
        }
        const std::vector<world::KeptPiece> kept = t.kept;
        mend(id, t, gone);
        const world::Kit* kit = find_kit(t.look.kit);
        BodyDesc d = !kept.empty() && kit != nullptr ? make_kept(id, t, *kit, kept) : entity_body(kit, t.look);
        if (d.parts.empty()) continue;
        made_ids.push_back(id);
        descs.push_back(std::move(d));
    }
    if (!descs.empty()) {
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < ids.size(); ++k) {
            m_entities[made_ids[k]].body = ids[k];
            if (ids[k] != k_no_body) m_by_body[ids[k]] = made_ids[k];
        }
    }
    m_physics.remove_many(gone);
    for (const auto& [id, pose] : m_poses) {
        const auto it = m_entities.find(id);
        if (it != m_entities.end() && it->second.body != k_no_body) {
            m_physics.set_transform(it->second.body, it->second.look.transform.position,
                                    it->second.look.transform.rotation);
            m_physics.set_velocity(it->second.body, {}, {});
        }
        m_redraw.push_back(id);
    }
    m_poses.clear();
    m_moving.clear();
    m_still.clear();
    m_blending.clear();
}

std::vector<world::EntityId> ScenePhysics::take_redraw() {
    std::sort(m_redraw.begin(), m_redraw.end());
    m_redraw.erase(std::unique(m_redraw.begin(), m_redraw.end()), m_redraw.end());
    std::vector<world::EntityId> out = std::move(m_redraw);
    m_redraw = {};
    return out;
}

const world::Transform* ScenePhysics::placed(world::EntityId entity) const {
    const auto it = m_entities.find(entity);
    return it == m_entities.end() ? nullptr : &it->second.look.transform;
}

std::optional<world::Transform> ScenePhysics::body_at(world::EntityId entity) const {
    const auto it = m_entities.find(entity);
    if (it == m_entities.end() || !it->second.dynamic || it->second.body == k_no_body) return std::nullopt;
    const std::optional<BodyState> s = m_physics.state(it->second.body);
    if (!s) return std::nullopt;
    return world::Transform{s->position, normalize(s->rotation), it->second.look.transform.scale};
}

world::EntityId ScenePhysics::entity_of(BodyId body) const {
    const auto it = m_by_body.find(body);
    return it == m_by_body.end() ? 0 : it->second;
}

ScenePhysics::Owner ScenePhysics::owner_of(BodyId body, u32 part) const {
    if (body == k_no_body) return {};
    if (const auto loose = m_piece_bodies.find(body); loose != m_piece_bodies.end()) {
        return {loose->second.entity, loose->second.piece};
    }
    const auto owner = m_by_body.find(body);
    if (owner == m_by_body.end()) return {};
    Owner out{owner->second, std::nullopt};
    const auto it = m_entities.find(owner->second);
    if (it == m_entities.end() || it->second.body != body || it->second.look.shape != world::Shape::kit) return out;
    const Tracked& t = it->second;
    if (t.broken != nullptr) {
        if (part < t.broken->standing_parts.size()) out.piece = t.broken->standing_parts[part];
    } else if (const world::Kit* kit = find_kit(t.look.kit); kit != nullptr && !t.remake) {
        if (t.part_pieces.empty()) t.part_pieces = kit_parts(*kit, t.look.transform.scale);
        if (part < t.part_pieces.size()) out.piece = t.part_pieces[part];
    }
    return out;
}

bool ScenePhysics::breaks(BodyId body) const {
    const auto owner = m_by_body.find(body);
    if (body == k_no_body || owner == m_by_body.end()) return false;
    const auto it = m_entities.find(owner->second);
    if (it == m_entities.end() || it->second.body != body || it->second.look.shape != world::Shape::kit) return false;
    if (it->second.broken != nullptr) return true;
    const world::Kit* kit = find_kit(it->second.look.kit);
    return kit != nullptr && kit->breakable;
}

std::vector<usize> ScenePhysics::strike(std::span<const Strike> strikes) {
    std::vector<usize> out(strikes.size(), 0);
    // The pieces worn through, by placement (in the order first struck), and
    // the strike that wore each placement's first one through.
    struct Through {
        world::EntityId entity = 0;
        usize by = 0;
        std::vector<std::pair<u32, Vec3>> pushes;
    };
    std::vector<Through> through;
    for (usize k = 0; k < strikes.size(); ++k) {
        const Strike& s = strikes[k];
        if (!std::isfinite(s.blow) || s.blow <= 0.0f || !std::isfinite(s.direction.x) ||
            !std::isfinite(s.direction.y) || !std::isfinite(s.direction.z)) {
            continue;
        }
        const auto it = m_entities.find(s.entity);
        if (it == m_entities.end()) continue;
        Tracked& t = it->second;
        if (t.look.shape != world::Shape::kit || t.body == k_no_body || t.remake) continue;
        const world::Kit* kit = find_kit(t.look.kit);
        if (kit == nullptr || !kit->breakable || s.piece >= kit->pieces.size()) continue;
        if (t.broken != nullptr && (!t.broken->pieces[s.piece].collides || t.broken->pieces[s.piece].loose)) continue;
        Through* mine = nullptr;
        for (Through& th : through) {
            if (th.entity == s.entity) mine = &th;
        }
        if (mine != nullptr && std::any_of(mine->pushes.begin(), mine->pushes.end(),
                                           [&](const auto& p) { return p.first == s.piece; })) {
            continue; // already coming down in this batch
        }
        const float strength = world::piece_strength(*kit, s.piece);
        float* worn = nullptr;
        for (auto& [p, w] : t.wear) {
            if (p == s.piece) worn = &w;
        }
        if (worn == nullptr) {
            t.wear.push_back({s.piece, 0.0f});
            worn = &t.wear.back().second;
            m_worn.insert(s.entity);
        }
        *worn += s.blow;
        if (*worn < strength) continue;
        const u32 piece = s.piece;
        std::erase_if(t.wear, [piece](const std::pair<u32, float>& w) { return w.first == piece; });
        if (mine == nullptr) {
            through.push_back({s.entity, k, {}});
            mine = &through.back();
        }
        // Shot out: it drops from where it was, nudged the way the shots went.
        const float speed = std::isfinite(s.speed) && s.speed > 0.0f ? std::min(s.speed, k_max_push) : k_bullet_push;
        mine->pushes.push_back({piece, normalize_or_zero(s.direction) * speed});
    }
    m_rays_left = m_settings.rubble_rays;
    for (const Through& th : through) {
        const auto it = m_entities.find(th.entity);
        if (it != m_entities.end()) out[th.by] = loosen(th.entity, it->second, th.pushes);
    }
    return out;
}

void ScenePhysics::set_driven(const world::Scene& scene, std::span<const world::EntityId> ids) {
    // (Cheap when the set is the same: one lookup each, nothing queued.)
    if (ids.size() == m_driven.size() &&
        std::all_of(ids.begin(), ids.end(), [&](world::EntityId id) { return m_driven.count(id) != 0; })) {
        return; // (kits never join, so a set with one is looked at again: rare, and cheap)
    }
    const auto remake = [&](world::EntityId id) {
        if (const auto it = m_entities.find(id); it != m_entities.end()) it->second.remake = true;
        enqueue(scene, id);
    };
    const auto is_kit = [&](world::EntityId id) {
        const world::Entity* e = scene.find(id);
        return e != nullptr && e->shape == world::Shape::kit;
    };
    m_driven_scratch.clear();
    for (const auto& [id, driven] : m_driven) {
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) m_driven_scratch.push_back(id);
    }
    for (const world::EntityId id : m_driven_scratch) {
        m_driven.erase(id);
        // Let go: made again as the scene has it; a dynamic one where it was last driven.
        const world::Entity* e = scene.find(id);
        const auto tracked = m_entities.find(id);
        if (e != nullptr && e->body == world::BodyKind::dynamic && tracked != m_entities.end() && tracked->second.kinematic) {
            if (const std::optional<BodyState> s = m_physics.state(tracked->second.body)) {
                m_released[id] = {{s->position, s->rotation, e->transform.scale}, e->transform};
            }
        }
        remake(id);
    }
    for (const world::EntityId id : ids) {
        if (is_kit(id)) continue; // (kits stay fixed: nothing to make again)
        if (m_driven.emplace(id, Driven{}).second) remake(id);
    }
}

void ScenePhysics::rescale_driven(Driven& d, const Tracked& t, const Vec3& scale) {
    // The track's scale over the scene's (the body was made at that; its shapes from their sizes, a
    // mirror's sign aside): only when it changed.
    const Vec3& made = t.look.transform.scale;
    const auto over = [](float a, float b) { return b != 0.0f ? std::fabs(a) / std::fabs(b) : 1.0f; };
    const Vec3 by{over(scale.x, made.x), over(scale.y, made.y), over(scale.z, made.z)};
    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1e-4f * std::max(1.0f, std::fabs(b)); };
    if (near(by.x, d.scaled.x) && near(by.y, d.scaled.y) && near(by.z, d.scaled.z)) return;
    // (A scale its shape cannot take, a sphere made uneven: kept as it was.)
    if (m_physics.rescale_kinematic(t.body, by)) d.scaled = by;
}

bool ScenePhysics::drive(world::EntityId id, const world::Transform& to, bool jump) {
    const auto it = m_driven.find(id);
    if (it == m_driven.end()) return false;
    Driven& d = it->second;
    d.sent = to; // (a kinematic body made for it is made here)
    const BodyId body = body_of(id);
    if (body == k_no_body || m_edited.count(id) != 0) return false;
    const auto tracked = m_entities.find(id);
    // (Its kinematic body not made yet, the old one waiting to be made again: nothing moved.)
    if (tracked == m_entities.end() || !tracked->second.kinematic || tracked->second.remake) return false;
    if (jump || d.body != body) {
        m_physics.set_transform(body, to.position, to.rotation); // (first seen, or a cut: there at once)
        if (d.body != body) d.scaled = {1.0f, 1.0f, 1.0f}; // (a body made new: as the scene scales it)
        d.body = body;
    } else {
        m_physics.move_kinematic(body, to.position, to.rotation);
    }
    rescale_driven(d, tracked->second, to.scale);
    return true;
}

BodyId ScenePhysics::body_of(world::EntityId entity) const {
    const auto it = m_entities.find(entity);
    return it == m_entities.end() ? k_no_body : it->second.body;
}

ScenePhysicsStats ScenePhysics::stats() const {
    ScenePhysicsStats s;
    for (const auto& [id, t] : m_entities) {
        if (t.body != k_no_body || t.broken != nullptr) { // (a kit all in loose pieces has no body of its own)
            ++s.entity_bodies;
            s.dynamic_bodies += t.dynamic ? 1u : 0u;
        } else if (t.look.body == world::BodyKind::none || t.look.shape == world::Shape::mesh ||
                   t.look.shape == world::Shape::decal || world::hangs(t.look.shape)) {
            ++s.not_colliding;
        } else {
            ++s.refused;
        }
    }
    for (const auto& [cell, tile] : m_tiles) s.tile_bodies += tile.body != k_no_body ? 1u : 0u;
    s.waiting = static_cast<u32>(m_queued.size() + m_dynamic_queue.size() + (m_scan.size() - m_scan_at));
    s.tiles_waiting = static_cast<u32>(m_tile_queued.size() + m_building.size());
    s.tiles_leaving = static_cast<u32>(m_tiles_leaving.size());
    s.posed = static_cast<u32>(m_poses.size());
    s.broken_kits = static_cast<u32>(m_broken.size());
    s.loose_pieces = static_cast<u32>(m_piece_bodies.size());
    s.rubble = m_rubble;
    s.kept_pieces = m_kept;
    return s;
}

} // namespace giant::sim

namespace giant::sim {

void ScenePhysics::mend(world::EntityId id, Tracked& t, std::vector<BodyId>& gone) {
    if (t.broken == nullptr) return;
    for (const Broken::Piece& p : t.broken->pieces) {
        if (p.rubble) --m_rubble;
        if (p.kept) --m_kept;
        if (p.body == k_no_body) continue;
        gone.push_back(p.body);
        m_piece_bodies.erase(p.body);
    }
    if (t.body != k_no_body) {
        gone.push_back(t.body);
        m_by_body.erase(t.body);
        t.body = k_no_body;
    }
    t.broken.reset();
    t.kept.clear();
    t.wear.clear();
    m_worn.erase(id);
    m_piece_poses.erase(id);
    m_broken.erase(id);
    m_redraw.push_back(id);
}

usize ScenePhysics::loosen(world::EntityId id, Tracked& t, const std::vector<std::pair<u32, Vec3>>& pushes) {
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr || !kit->breakable || t.look.shape != world::Shape::kit) return 0;
    // Its kit changed and it waits to be made again: its pieces (and parts)
    // are the old kit's, not `kit`'s.
    if (t.remake) return 0;
    if (t.broken == nullptr) {
        if (t.body == k_no_body) return 0; // never made (refused): nothing to break
        t.broken = std::make_shared<Broken>(*whole(*kit, t.look.transform.scale));
    }
    Broken& b = *t.broken;
    std::vector<Vec3> push(b.pieces.size(), Vec3{});
    std::vector<u32> newly;
    std::vector<u8> named(b.pieces.size(), 0); // (each once, however many pushes name it: the last push wins)
    for (const auto& [piece, velocity] : pushes) {
        if (piece >= b.pieces.size() || !b.pieces[piece].collides || b.pieces[piece].loose) continue;
        if (named[piece] == 0) newly.push_back(piece);
        named[piece] = 1;
        push[piece] = velocity;
    }
    if (newly.empty()) return 0;
    for (const u32 i : newly) b.pieces[i].loose = true;
    // What still stands on the ground through touching pieces; the rest falls.
    std::vector<u8> held(b.pieces.size(), 0);
    std::vector<u32> walk;
    for (u32 i = 0; i < b.pieces.size(); ++i) {
        if (b.pieces[i].footing && !b.pieces[i].loose) {
            held[i] = 1;
            walk.push_back(i);
        }
    }
    while (!walk.empty()) {
        const u32 i = walk.back();
        walk.pop_back();
        for (const u32 j : b.pieces[i].touching) {
            if (held[j] == 0 && !b.pieces[j].loose) {
                held[j] = 1;
                walk.push_back(j);
            }
        }
    }
    for (u32 i = 0; i < b.pieces.size(); ++i) {
        if (b.pieces[i].collides && !b.pieces[i].loose && held[i] == 0) {
            b.pieces[i].loose = true;
            newly.push_back(i);
        }
    }
    // A piece cut into smaller ones (a pre-cut file's levels) comes loose as them: it is split
    // (drawn no more, no body) and its children fall in its place, thrown as it would have been.
    // One level a blow: a child with children of its own comes loose whole (it breaks again when
    // struck again).
    std::vector<u32> split;
    const usize first_level = newly.size();
    for (usize k = 0; k < first_level; ++k) {
        const u32 i = newly[k];
        if (b.pieces[i].children.empty()) continue;
        b.pieces[i].split = true;
        split.push_back(i);
        for (const u32 c : b.pieces[i].children) {
            if (b.pieces[c].loose) continue;
            b.pieces[c].loose = true;
            push[c] = push[i];
            newly.push_back(c);
        }
    }
    std::erase_if(newly, [&b](u32 i) { return b.pieces[i].split; });
    // The standing pieces as one fixed body again (one remake per blow).
    std::vector<BodyId> gone;
    if (t.body != k_no_body) {
        gone.push_back(t.body);
        m_by_body.erase(t.body);
        t.body = k_no_body;
    }
    std::vector<BodyDesc> descs;
    std::vector<PreparedShape> shapes;
    BodyDesc standing = standing_body(id, t, *kit);
    const bool any_standing = !standing.parts.empty();
    if (any_standing) {
        shapes.push_back(m_physics.prepare(standing));
        descs.push_back(std::move(standing));
    }
    const std::shared_ptr<HullShapes> hulls = hull_shapes(*kit, t.look.transform.scale);
    // Each loose piece a body of its own, where it is drawn: near the
    // camera, as many as there is room for; the rest come down as rubble.
    std::vector<PiecePose>& poses = m_piece_poses[id];
    std::vector<u32> bodied;
    std::vector<u32> rubbled;
    const auto near_camera = [&](const world::Transform& at) {
        if (!m_camera) return true;
        const DVec3 d = at.position - *m_camera;
        return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) <= m_settings.simulate_radius;
    };
    // Past the cap, pieces long at rest give up their bodies (lying where they are) so these fall
    // as bodies: a giant's fiftieth step in a town falls as her first did, not as rubble laid at once.
    usize wanted = 0;
    for (const u32 i : newly) wanted += near_camera(piece_place(t.look.transform, kit->pieces[i].transform)) ? 1u : 0u;
    const usize free_now = m_piece_bodies.size() < m_settings.max_loose ? m_settings.max_loose - m_piece_bodies.size() : 0;
    if (wanted > free_now) retire_still(std::min<usize>(wanted, m_settings.max_loose) - free_now);
    const usize room = m_piece_bodies.size() < m_settings.max_loose ? m_settings.max_loose - m_piece_bodies.size() : 0;
    for (const u32 i : newly) {
        const world::KitPiece& p = kit->pieces[i];
        const world::Transform at = piece_place(t.look.transform, p.transform);
        if (!near_camera(at) || bodied.size() >= room) {
            rubbled.push_back(i);
            continue;
        }
        BodyDesc d;
        d.motion = Motion::dynamic;
        d.position = at.position;
        d.rotation = at.rotation;
        d.user = id;
        d.linear_velocity = push[i];
        // Knocked over as well as away: turning about the level axis across
        // the push, as fast as the push would tip something its height (a
        // wall knocked out topples rather than stand balanced on its end).
        const float tall = std::max(0.5f, 0.5f * (b.pieces[i].hi.y - b.pieces[i].lo.y));
        const Vec3 tip{push[i].z, 0.0f, -push[i].x}; // up x push
        d.angular_velocity = tip * (1.0f / tall);
        // A hair smaller than drawn (2 cm across at most, and never under a
        // centimetre: a sphere needs that), so it comes out of the gap it
        // filled rather than wedge in it.
        // A hull piece's shape made ahead (hull_shapes) when it is ready, else made now.
        PreparedShape shape;
        if (p.shape == world::Shape::mesh) {
            if (hulls != nullptr && hulls->done.load(std::memory_order_acquire) && i < hulls->shapes.size()) shape = hulls->shapes[i];
            if (!shape.valid()) {
                for (ConvexShape& hull : piece_hulls(p, at.scale, true)) d.parts.push_back({std::move(hull), {}, {}});
            }
        } else if (!p.whole) {
            add_part(p.shape, {loose_size(at.scale.x), loose_size(at.scale.y), loose_size(at.scale.z)}, {}, {}, d.parts);
        }
        if (!shape.valid() && d.parts.empty()) {
            rubbled.push_back(i); // (no shape to fall with: laid as rubble)
            continue;
        }
        if (p.material.surface != world::Surface::standard) {
            // Its weight by what it is made of (a concrete chunk 2.4 times water's), from its parts' volume.
            d.mass = std::max(b.pieces[i].volume, 1e-6f) * world::surface_density(p.material.surface);
        }
        if (!shape.valid()) shape = m_physics.prepare(d);
        shapes.push_back(std::move(shape));
        descs.push_back(std::move(d));
        poses.push_back({i, at, 0, 0, false}); // moving (thrown loose)
        m_settling.insert(id);
        bodied.push_back(i);
    }
    const std::vector<BodyId> ids = m_physics.add_many(descs, shapes);
    usize k = 0;
    if (any_standing) {
        t.body = ids[k++];
        if (t.body != k_no_body) m_by_body[t.body] = id;
    }
    for (const u32 i : bodied) {
        const BodyId body = ids[k++];
        b.pieces[i].body = body;
        if (body != k_no_body) {
            m_piece_bodies[body] = {id, i};
        } else {
            // Refused (the world full, bad numbers): rubble rather than hang where it stood.
            std::erase_if(poses, [i](const PiecePose& pp) { return pp.piece == i; });
            rubbled.push_back(i);
        }
    }
    m_physics.remove_many(gone); // what rested on the old standing body wakes
    // Rubble laid on what is under it now (the standing pieces' new body in).
    for (const u32 i : rubbled) {
        b.pieces[i].rubble = true;
        ++m_rubble;
        poses.push_back({i,
                         rubble_at(id, kit->pieces[i], piece_place(t.look.transform, kit->pieces[i].transform),
                                   push[i], i, t.look.transform.position.y + b.lowest),
                         PiecePose::k_still, 0, false});
    }
    for (const u32 i : split) {
        poses.push_back({i, piece_place(t.look.transform, kit->pieces[i].transform), PiecePose::k_still, 0, true});
    }
    std::sort(poses.begin(), poses.end(), [](const PiecePose& x, const PiecePose& y) { return x.piece < y.piece; });
    // Dust thrown up at the foot of what came down.
    if (m_dust != nullptr) {
        DVec3 lo{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        DVec3 hi{-lo.x, -lo.y, -lo.z};
        for (const u32 i : newly) {
            const DVec3 c = piece_place(t.look.transform, kit->pieces[i].transform).position;
            lo = {std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z)};
            hi = {std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
        }
        const double across = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
        const float r = std::clamp(static_cast<float>(0.6 * across) + 1.5f, 2.0f, 60.0f);
        const DVec3 at{0.5 * (lo.x + hi.x), lo.y + 0.4 * r, 0.5 * (lo.z + hi.z)};
        m_dust->emit(at, r, 1.5f / r, k_dust_rubble, DustSource::rubble, 0.4f * r);
    }
    m_broken.insert(id);
    m_redraw.push_back(id);
    return newly.size();
}

std::shared_ptr<const ScenePhysics::Broken> ScenePhysics::whole(const world::Kit& kit, const Vec3& scale) const {
    std::vector<Whole>& made = m_whole[kit.name];
    for (const Whole& w : made) {
        if (w.scale == scale) return w.pieces;
    }
    world::Transform at;
    at.scale = scale;
    auto pieces = std::make_shared<const Broken>(kit, at);
    // A few sizes a kit kept (a town's houses share one or two); placements of every size (a
    // scatter's) are made each time, as before, not kept without end.
    if (made.size() < k_whole_sizes) made.push_back({scale, pieces});
    return pieces;
}

std::shared_ptr<ScenePhysics::HullShapes> ScenePhysics::hull_shapes(const world::Kit& kit, const Vec3& scale) const {
    if (!kit.breakable) return nullptr;
    std::vector<Hulls>& made = m_hulls[kit.name];
    for (const Hulls& h : made) {
        if (h.scale == scale) return h.made;
    }
    if (made.size() >= k_whole_sizes) return nullptr; // (a scatter of every size: made when they come loose)
    std::shared_ptr<HullShapes> hulls;
    if (std::any_of(kit.pieces.begin(), kit.pieces.end(),
                    [](const world::KitPiece& p) { return !p.whole && p.shape == world::Shape::mesh && p.hull.size() >= 4; })) {
        hulls = std::make_shared<HullShapes>();
        hulls->shapes.resize(kit.pieces.size());
        // (The pieces copied: the kit may change while it works; a change starts afresh.)
        m_builder.submit(m_builds, [hulls, pieces = kit.pieces, scale, &physics = m_physics] {
            for (usize i = 0; i < pieces.size(); ++i) {
                const world::KitPiece& p = pieces[i];
                if (p.whole || p.shape != world::Shape::mesh) continue;
                BodyDesc d;
                d.motion = Motion::dynamic;
                for (ConvexShape& hull : piece_hulls(p, mul3(p.transform.scale, scale), true)) d.parts.push_back({std::move(hull), {}, {}});
                if (d.parts.empty()) continue;
                hulls->shapes[i] = physics.prepare(d);
            }
            hulls->done.store(true, std::memory_order_release);
        });
    }
    made.push_back({scale, hulls});
    return hulls;
}

usize ScenePhysics::retire_still(usize want) {
    if (want == 0 || m_piece_bodies.empty()) return 0;
    struct Still {
        double far = 0.0; // squared, from the camera
        BodyId body = k_no_body;
        PiecePose* pose = nullptr;
    };
    std::vector<Still> still;
    still.reserve(m_piece_bodies.size());
    for (const auto& [body, of] : m_piece_bodies) {
        const auto poses = m_piece_poses.find(of.entity);
        if (poses == m_piece_poses.end()) continue;
        const auto pose = std::lower_bound(poses->second.begin(), poses->second.end(), of.piece,
                                           [](const PiecePose& p, u32 i) { return p.piece < i; });
        if (pose == poses->second.end() || pose->piece != of.piece || !pose->resting()) continue;
        double far = 0.0;
        if (m_camera) {
            const DVec3 d = pose->at.position - *m_camera;
            far = d.x * d.x + d.y * d.y + d.z * d.z;
        }
        still.push_back({far, body, &*pose});
    }
    // A share of the cap at once (when there are that many at rest), so a giant's next steps find
    // room without each looking over every loose body again.
    want = std::min(std::max<usize>(want, m_settings.max_loose / 16), still.size());
    if (want == 0) return 0;
    // The farthest first (then by body: the same every run).
    const auto farther = [](const Still& a, const Still& b) { return a.far > b.far || (a.far == b.far && a.body < b.body); };
    std::partial_sort(still.begin(), still.begin() + static_cast<std::ptrdiff_t>(want), still.end(), farther);
    std::vector<BodyId> gone;
    gone.reserve(want);
    for (usize k = 0; k < want; ++k) {
        const auto of = m_piece_bodies.find(still[k].body);
        const auto it = m_entities.find(of->second.entity);
        if (it != m_entities.end() && it->second.broken != nullptr && of->second.piece < it->second.broken->pieces.size()) {
            Broken::Piece& p = it->second.broken->pieces[of->second.piece];
            p.body = k_no_body;
            p.rubble = true;
            ++m_rubble;
        }
        m_redraw.push_back(of->second.entity); // (drawn again, into the voxel world)
        m_piece_bodies.erase(of);
        gone.push_back(still[k].body);
        still[k].pose->still = PiecePose::k_still; // (a creeping one: lying where it is, as rubble does)
        still[k].pose->creeping = 0;
    }
    // (Not waking what rests on them: asleep, it stays lying on the rubble they became, rather than
    // drop through it.)
    m_physics.remove_many(gone, false);
    return gone.size();
}

const world::KeptKit* ScenePhysics::kept_of(const world::Scene& scene, const world::Entity& e) const {
    if (e.shape != world::Shape::kit) return nullptr;
    const world::KeptKit* k = scene.kept_kit(e.id, &e.transform);
    if (k == nullptr || k->kit != e.kit || !(k->position == e.transform.position) ||
        !(k->rotation == e.transform.rotation) || !(k->scale == e.transform.scale)) {
        return nullptr; // moved, resized or another kit since: it stands whole
    }
    const world::Kit* kit = find_kit(e.kit);
    return kit != nullptr && kit->breakable ? k : nullptr;
}

BodyDesc ScenePhysics::make_kept(world::EntityId id, Tracked& t, const world::Kit& kit,
                                 std::span<const world::KeptPiece> kept) {
    BodyDesc d;
    if (t.look.body == world::BodyKind::none) return d;
    t.broken = std::make_shared<Broken>(*whole(kit, t.look.transform.scale));
    Broken& b = *t.broken;
    std::vector<PiecePose>& poses = m_piece_poses[id];
    poses.clear();
    for (const world::KeptPiece& k : kept) {
        if (k.piece >= b.pieces.size() || b.pieces[k.piece].loose) continue;
        b.pieces[k.piece].loose = true;
        b.pieces[k.piece].kept = true;
        ++m_kept;
        world::Transform at;
        at.position = k.position;
        at.rotation = k.rotation;
        at.scale = k.scale;
        poses.push_back({k.piece, at, PiecePose::k_still, 0, false});
    }
    // A kept piece with kept pieces cut from it came loose as them (split).
    for (PiecePose& pose : poses) {
        const Broken::Piece& piece = b.pieces[pose.piece];
        if (std::any_of(piece.children.begin(), piece.children.end(), [&b](u32 c) { return b.pieces[c].kept; })) {
            pose.split = true;
            b.pieces[pose.piece].split = true;
            --m_kept; // (down as the pieces cut from it, counted)
        }
    }
    std::sort(poses.begin(), poses.end(), [](const PiecePose& x, const PiecePose& y) { return x.piece < y.piece; });
    t.kept.assign(kept.begin(), kept.end());
    d = standing_body(id, t, kit);
    m_broken.insert(id);
    m_redraw.push_back(id);
    return d;
}

BodyDesc ScenePhysics::standing_body(world::EntityId id, Tracked& t, const world::Kit& kit) const {
    Broken& b = *t.broken;
    BodyDesc standing;
    standing.position = t.look.transform.position;
    standing.rotation = t.look.transform.rotation;
    standing.user = id;
    standing.report_parts = true;
    b.standing_parts.clear();
    const Vec3& ps = t.look.transform.scale;
    for (u32 i = 0; i < b.pieces.size(); ++i) {
        if (!b.pieces[i].collides || b.pieces[i].loose) continue;
        const world::KitPiece& p = kit.pieces[i];
        const Vec3 offset{static_cast<float>(p.transform.position.x) * ps.x,
                          static_cast<float>(p.transform.position.y) * ps.y,
                          static_cast<float>(p.transform.position.z) * ps.z};
        const usize made = add_piece_parts(p, mul3(p.transform.scale, ps), offset, p.transform.rotation, standing.parts);
        b.standing_parts.insert(b.standing_parts.end(), made, i);
    }
    return standing;
}

std::vector<world::KeptKit> ScenePhysics::damage() const {
    std::vector<world::EntityId> ids(m_broken.begin(), m_broken.end());
    std::sort(ids.begin(), ids.end());
    std::vector<world::KeptKit> out;
    for (const world::EntityId id : ids) {
        const auto it = m_entities.find(id);
        const auto poses = m_piece_poses.find(id);
        if (it == m_entities.end() || poses == m_piece_poses.end() || poses->second.empty()) continue;
        world::KeptKit& k = out.emplace_back();
        k.entity = id;
        k.kit = it->second.look.kit;
        if (const world::Kit* kit = find_kit(k.kit)) k.cut = world::kit_cut(*kit);
        k.position = it->second.look.transform.position;
        k.rotation = it->second.look.transform.rotation;
        k.scale = it->second.look.transform.scale;
        for (const PiecePose& p : poses->second) {
            k.pieces.push_back({p.piece, p.at.position, p.at.rotation, p.at.scale});
        }
    }
    return out;
}

world::Transform ScenePhysics::rubble_at(world::EntityId id, const world::KitPiece& piece, const world::Transform& at,
                                         const Vec3& push, u32 index, double base) const {
    world::Transform out = at;
    // Thrown as far as the push carries it in about half a second (10 m at most).
    Vec3 thrown{0.5f * push.x, 0.0f, 0.5f * push.z};
    const float far = length(thrown);
    if (!(far <= 10.0f)) thrown = far > 0.0f && std::isfinite(far) ? thrown * (10.0f / far) : Vec3{};
    // Flat: its thinnest side down, turned any way about the up axis (the
    // same every time for the same piece).
    const Vec3 s = abs3(at.scale);
    Quat lay{};
    float half = 0.5f * s.y;
    if (piece.shape == world::Shape::plane) {
        half = 0.01f;
    } else if (s.x <= s.y && s.x <= s.z) {
        lay = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.5f * k_pi);
        half = 0.5f * s.x;
    } else if (s.z < s.y) {
        lay = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5f * k_pi);
        half = 0.5f * s.z;
    }
    u64 h = (static_cast<u64>(id) * 0x9E3779B97F4A7C15ull) ^ (static_cast<u64>(index) * 0xC2B2AE3D27D4EB4Full);
    h ^= h >> 29;
    const float yaw = static_cast<float>(h % 6283u) * 0.001f;
    out.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw) * lay);
    // On what is under it for good: fixed bodies only (what falls would
    // leave it in the air), not its own building's standing pieces (they may
    // go); within the rays a blow may cast (rule 9), else on its building's foot.
    const DVec3 from = at.position + DVec3{thrown.x, 0.0, thrown.z};
    out.position = {from.x, std::min(from.y, base + half), from.z};
    if (m_rays_left == 0) return out;
    --m_rays_left;
    PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    filter.accept = [id](BodyId, u64 user) { return user != id; };
    if (const std::optional<RayHit> hit = m_physics.raycast(from, {0.0f, -1.0f, 0.0f}, 1000.0, filter)) {
        out.position.y = hit->point.y + half;
    }
    return out;
}

void ScenePhysics::break_from_hits() {
    m_rays_left = m_settings.rubble_rays;
    // The blows on breakable kits' standing bodies, by placement.
    std::vector<std::pair<world::EntityId, std::vector<std::pair<u32, Vec3>>>> blows;
    std::vector<Strike> strikes; // a giant's limbs' (ContactHit::striker): worn through
    const auto struck = [&](BodyId body, u32 part, BodyId by, float impulse, const Vec3& away, bool striker) {
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) return;
        const auto it = m_entities.find(owner->second);
        if (it == m_entities.end() || it->second.body != body || it->second.look.shape != world::Shape::kit) return;
        const world::Kit* kit = find_kit(it->second.look.kit);
        if (kit == nullptr || !kit->breakable) return;
        // Its own falling pieces bring down only what they held up (the
        // support graph's work), never shred the rest.
        if (const auto piece = m_piece_bodies.find(by); piece != m_piece_bodies.end() && piece->second.entity == owner->second) {
            return;
        }
        u32 piece = 0;
        if (it->second.broken != nullptr) {
            if (part >= it->second.broken->standing_parts.size()) return;
            piece = it->second.broken->standing_parts[part];
        } else {
            // (Its parts' pieces made once, as owner_of's: a castle under a heap of falling pieces
            // takes many hard hits a step.)
            std::vector<u32>& parts = it->second.part_pieces;
            if (parts.empty()) parts = kit_parts(*kit, it->second.look.transform.scale);
            if (part >= parts.size()) return;
            piece = parts[part];
        }
        const float strength = world::piece_strength(*kit, piece);
        if (striker) {
            // A giant's limb: its blows add up on the piece (a kick at once, a shoulder pushing
            // into a wall over a second or so), as bullets' do.
            strikes.push_back({owner->second, piece, impulse, away, std::min(k_max_push, 2.0f * impulse / strength)});
            return;
        }
        if (impulse < strength) return;
        const float speed = std::min(k_max_push, 2.0f * impulse / strength);
        const Vec3 push = away * speed;
        for (auto& [id, list] : blows) {
            if (id == owner->second) {
                list.push_back({piece, push});
                return;
            }
        }
        blows.push_back({owner->second, {{piece, push}}});
    };
    for (const ContactHit& h : m_physics.hits()) {
        struck(h.b, h.part_b, h.a, h.impulse, h.normal, h.striker); // pushed along the normal (a to b)
        if (!h.striker) struck(h.a, h.part_a, h.b, h.impulse, h.normal * -1.0f, false); // and a the other way
    }
    for (const auto& [id, list] : blows) {
        const auto it = m_entities.find(id);
        if (it != m_entities.end()) loosen(id, it->second, list);
    }
    if (!strikes.empty()) {
        strike(strikes);
    }
}

usize ScenePhysics::impact(const DVec3& point, float radius, float impulse) {
    m_rays_left = m_settings.rubble_rays;
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(impulse) || impulse <= 0.0f ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        return 0;
    }
    std::vector<world::EntityId> ids;
    for (const auto& [id, t] : m_entities) {
        if (t.look.shape != world::Shape::kit || t.body == k_no_body || t.remake) continue;
        const world::Kit* kit = find_kit(t.look.kit);
        if (kit == nullptr || !kit->breakable) continue;
        // Only placements whose pieces come within the blow's reach: first by the kit's reach at
        // its own size times the placement's largest scale (an upper bound: nothing made for the
        // far ones), then exactly.
        const DVec3 d = t.look.transform.position - point;
        const double apart = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const Vec3& sc = t.look.transform.scale;
        const float most = std::max({std::fabs(sc.x), std::fabs(sc.y), std::fabs(sc.z)});
        if (!std::isfinite(most)) continue;
        const float bound = whole(*kit, {1.0f, 1.0f, 1.0f})->reach_bound * most + 1.0f;
        if (apart > static_cast<double>(radius) + bound) continue;
        const float reach = t.broken != nullptr ? t.broken->reach : whole(*kit, sc)->reach;
        if (apart > static_cast<double>(radius) + reach + 0.01) continue;
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end()); // the same order every run
    usize loosened = 0;
    for (const world::EntityId id : ids) {
        Tracked& t = m_entities[id];
        const world::Kit* kit = find_kit(t.look.kit);
        // (Whole: the kit's shared pieces, looked at, not copied; loosen copies them if it breaks.)
        const std::shared_ptr<const Broken> keep = t.broken != nullptr ? t.broken : whole(*kit, t.look.transform.scale);
        const Broken& pieces = *keep;
        // The blow in the placement's frame.
        const DVec3 rel = point - t.look.transform.position;
        const Vec3 local = rotate(conjugate(t.look.transform.rotation),
                                  Vec3{static_cast<float>(rel.x), static_cast<float>(rel.y), static_cast<float>(rel.z)});
        std::vector<std::pair<u32, Vec3>> pushes;
        for (u32 i = 0; i < pieces.pieces.size(); ++i) {
            const Broken::Piece& p = pieces.pieces[i];
            if (!p.collides || p.loose) continue;
            const Vec3 nearest{std::clamp(local.x, p.lo.x, p.hi.x), std::clamp(local.y, p.lo.y, p.hi.y),
                               std::clamp(local.z, p.lo.z, p.hi.z)};
            const Vec3 gap = nearest - local;
            const float distance = std::sqrt(gap.x * gap.x + gap.y * gap.y + gap.z * gap.z);
            if (distance > radius) continue;
            const float taken = impulse * (1.0f - distance / radius);
            const float strength = world::piece_strength(*kit, i);
            if (taken < strength) continue;
            const Vec3 centre = (p.lo + p.hi) * 0.5f;
            Vec3 away = centre - local;
            const float length = std::sqrt(away.x * away.x + away.y * away.y + away.z * away.z);
            away = length > 1e-4f ? away * (1.0f / length) : Vec3{0.0f, 1.0f, 0.0f};
            pushes.push_back({i, rotate(t.look.transform.rotation, away) * std::min(k_max_push, 2.0f * taken / strength)});
        }
        loosened += loosen(id, t, pushes);
    }
    return loosened;
}

} // namespace giant::sim
