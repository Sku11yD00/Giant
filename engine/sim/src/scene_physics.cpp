// ScenePhysics: entities and ground tiles as bodies, kept in step.
#include "giant/sim/scene_physics.h"

#include "giant/sim/stress.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <string>
#include <cmath>
#include <limits>
#include <mutex>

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
        parts.push_back({BoxShape{{0.5f * s.x, 0.5f * s.y, 0.5f * s.z}}, offset, rotation, {}});
        return true;
    case world::Shape::sphere: {
        const float lo = std::min({s.x, s.y, s.z});
        const float hi = std::max({s.x, s.y, s.z});
        if (hi - lo <= 1e-4f * hi) {
            parts.push_back({SphereShape{0.5f * hi}, offset, rotation, {}});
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
        parts.push_back({std::move(hull), offset, rotation, {}});
        return true;
    }
    case world::Shape::plane: {
        // A slab half a metre thick whose top is the plane (y = 0 in its frame).
        constexpr float k_half_thickness = 0.25f;
        const Vec3 down = rotate(rotation, Vec3{0.0f, -k_half_thickness, 0.0f});
        parts.push_back({BoxShape{{0.5f * s.x, k_half_thickness, 0.5f * s.z}},
                         {offset.x + down.x, offset.y + down.y, offset.z + down.z},
                         rotation, {}});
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
    for (ConvexShape& hull : hulls) parts.push_back({std::move(hull), offset, rotation, {}});
    return hulls.size();
}

// A mesh piece's parts of its hulls made ahead; none (0) when they are not (all) there.
usize add_ready_parts(const std::vector<std::vector<PreparedShape>>& ready, u32 piece, const Vec3& offset, const Quat& rotation,
                      std::vector<Part>& parts) {
    if (piece >= ready.size() || ready[piece].empty()) return 0;
    for (const PreparedShape& hull : ready[piece]) {
        if (!hull.valid()) return 0; // (all or none: the parts are counted)
    }
    for (const PreparedShape& hull : ready[piece]) parts.push_back({BoxShape{}, offset, rotation, hull});
    return ready[piece].size();
}

// How many parts add_piece_parts gives it.
usize piece_part_count(const world::KitPiece& p, const Vec3& scale) {
    if (p.whole) return 0;
    if (p.shape != world::Shape::mesh) {
        std::vector<Part> scratch;
        return add_part(p.shape, scale, {}, {}, scratch) ? 1 : 0;
    }
    if (p.hull.size() < 4) return 0;
    usize from = 0, hulls = 0;
    for (const u32 count : p.hull_parts) {
        if (count < 4 || from + count > p.hull.size()) break;
        from += count;
        ++hulls;
    }
    return std::max<usize>(hulls, 1);
}

// Whether a piece is part of what stands whole (not the uncut look, not cut from another).
bool stands_whole(const world::KitPiece& p) { return !p.whole && p.parent == world::k_no_parent; }

// Which kit piece each part of a kit's body is (pieces that collide, in order).
std::vector<u32> kit_parts(const world::Kit& kit, const Vec3& scale) {
    std::vector<u32> out;
    for (u32 i = 0; i < kit.pieces.size(); ++i) {
        if (!stands_whole(kit.pieces[i])) continue;
        out.insert(out.end(), piece_part_count(kit.pieces[i], mul3(kit.pieces[i].transform.scale, scale)), i);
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
// How long (fixed steps) a broken kit's pieces creak before what is overloaded gives: a collapse
// runs through a building bond after bond, not all in a frame. A step more for every k_strain_work
// pieces being weighed (about 3 ms of a worker), k_strain_late at most: the answer is taken at that
// step whether the worker was quick or not, or a collapse would not come down the same twice.
constexpr u64 k_strain_steps = 5;
constexpr usize k_strain_work = 100;
constexpr u64 k_strain_late = 60;
// A push let go this long (steps) ago is over; one going on that nothing gives to is weighed again
// so often.
constexpr u64 k_push_over = 10;
constexpr u64 k_push_again = 15;
// Placements worked out at once.
constexpr usize k_most_straining = 16;
// Of the most overloaded bond, how near another gives with it.
constexpr float k_give_together = 0.7f;
// Pieces falling still joined as one body, at most.
constexpr usize k_most_chunk = 256;
// How a chunk that lands harder than it can take goes on breaking: a share at a time, so many steps
// between, what comes off thrown out from under it this fast (m/s: what stood on it falls on, and
// lands again). So few still joined stay so: slabs lie in the heap, not only single pieces.
constexpr u64 k_crumble_steps = 6;
constexpr float k_burst = 2.5f;
// Times a piece's strength a landing takes for each piece it breaks off.
constexpr float k_break_times = 3.0f;
constexpr usize k_least_crumbles = 4;
// One pinning what was struck from under it (Chunk::pinned): given so many steps to fall so far
// (m), it gives way as if it had landed at this speed (m/s).
constexpr u64 k_pinned_steps = 24;
constexpr double k_pinned_drop = 0.3;
constexpr float k_pinned_speed = 2.4f;
// Fastest a blow sends a piece flying (m/s).
constexpr float k_max_push = 15.0f;
// How fast a piece shot out (strike) is sent the way the shots went (m/s).
constexpr float k_bullet_push = 1.5f;

} // namespace

// A breakable kit's pieces as the stress solver sees them (engine/sim/stress.h), at one placement
// size: shared by every placement of it.
struct ScenePhysics::Frame {
    std::vector<StressBlock> blocks; // by piece
    std::vector<StressBond> bonds;
    // What each bond takes, from what it carries in the whole thing standing upright: worked out
    // by the first to need it (on a worker).
    const std::vector<float>& capacity(float hold) const {
        std::call_once(m_once, [&] {
            StressSolver whole(blocks, bonds);
            const StressSolver::Result r = whole.solve();
            if (r.settled()) m_capacity = bond_capacity(bonds, r.bonds, hold);
        });
        return m_capacity;
    }

private:
    mutable std::once_flag m_once;
    mutable std::vector<float> m_capacity; // empty: not to be had
};

// A placement's bonds being weighed on a worker.
struct ScenePhysics::Strain {
    u64 due = 0;        // the step from which its answer is taken
    bool asked = false; // on the worker
    usize work = 0;     // its pieces (while asked)
    bool again = false; // something more came loose since it was asked
    // What a giant's limbs push it with, by piece (N, in the placement's frame), and when last.
    struct Push {
        u32 piece = 0;
        BodyId by = k_no_body;
        Vec3 force{};
    };
    std::vector<Push> pushes;
    u64 pushed = 0;
    struct Job {
        std::vector<u32> gives; // the bonds overloaded
        std::shared_ptr<const Broken> of; // what was weighed
        std::atomic<bool> done{false};
    };
    std::shared_ptr<Job> job;
};

// A breakable kit placement with pieces loose.
struct ScenePhysics::Broken {
    struct Piece {
        bool collides = false;
        bool loose = false;
        bool footing = false; // stands on the ground
        Vec3 lo{};            // bounds in the placement's frame
        Vec3 hi{};
        float volume = 0.0f;  // cubic metres of it, about: its parts' bounds, k_hull_fill of each
        std::vector<std::pair<u32, u32>> touching; // the pieces it touches, and by which bond (Frame::bonds)
        BodyId body = k_no_body; // loose: its own
        bool rubble = false;     // loose with no body: lying as rubble
        bool kept = false;       // loose as the scene's kept damage says (no body)
        bool split = false;      // loose as its children (cut from it): drawn no more, no body
        std::vector<u32> children; // the pieces cut from it (world::KitPiece::parent)
    };
    std::vector<Piece> pieces;
    std::shared_ptr<const Frame> frame;
    std::vector<u8> cut; // bonds given way, by bond (empty: none)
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
        const auto made = std::make_shared<Frame>();
        made->blocks.resize(pieces.size());
        for (const u32 i : order) {
            const Piece& p = pieces[i];
            made->blocks[i] = {(p.lo + p.hi) * 0.5f, std::max(p.volume, 1e-6f) * world::surface_density(kit.pieces[i].material.surface),
                               p.footing, {}};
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
                const u32 k = static_cast<u32>(made->bonds.size());
                made->bonds.push_back(bond_between(order[oi], order[oj], a, b, kit));
                pieces[order[oi]].touching.push_back({order[oj], k});
                pieces[order[oj]].touching.push_back({order[oi], k});
            }
        }
        // (In piece order, as the pairs were once found: the same walks.)
        for (Piece& p : pieces) std::sort(p.touching.begin(), p.touching.end());
        frame = made;
    }

    // Where two pieces' bounds meet: their overlap, through its thinnest way.
    static StressBond bond_between(u32 i, u32 j, const Piece& a, const Piece& b, const world::Kit& kit) {
        StressBond k;
        k.a = i;
        k.b = j;
        k.surface = weaker(kit.pieces[i].material.surface, kit.pieces[j].material.surface);
        const Vec3 lo{std::max(a.lo.x, b.lo.x), std::max(a.lo.y, b.lo.y), std::max(a.lo.z, b.lo.z)};
        const Vec3 hi{std::min(a.hi.x, b.hi.x), std::min(a.hi.y, b.hi.y), std::min(a.hi.z, b.hi.z)};
        k.at = (lo + hi) * 0.5f;
        const Vec3 s = hi - lo;
        k.size = {std::max(s.x, 0.0f), std::max(s.y, 0.0f), std::max(s.z, 0.0f)};
        k.axis = s.x <= s.y && s.x <= s.z ? u8{0} : s.y <= s.z ? u8{1} : u8{2};
        return k;
    }
    bool gave(u32 bond) const { return bond < cut.size() && cut[bond] != 0; }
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
    m_builder.wait(m_weighings);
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
    m_strains.clear();
    m_gave = 0;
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
        m_strains.erase(id);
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
        m_strains.erase(id); // (weighed whole, a giant pushing it where it was)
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
    m_strains.erase(id); // (an answer on its way is of what it was: its bonds are not these)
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
    rest_heaps();
    break_from_hits(); // the last step's blows
    settle_strains();  // and what gives under what it is left carrying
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
        if (piece->second.chunk != nullptr) {
            const auto it = m_entities.find(piece->second.entity);
            const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
            if (kit == nullptr) return false;
            world::Transform at = it->second.look.transform;
            at.position = position;
            at.rotation = rotation;
            bool creep = false;
            if (stepped) {
                const std::optional<BodyState> s = m_physics.state(body);
                creep = s && length(s->linear_velocity) <= PiecePose::k_creep && length(s->angular_velocity) <= 2.0f * PiecePose::k_creep;
            }
            // (Both in piece order: walked together.)
            auto pose = poses.begin();
            for (const u32 i : piece->second.chunk->pieces) {
                if (i >= kit->pieces.size()) break;
                pose = std::lower_bound(pose, poses.end(), i, [](const PiecePose& p, u32 k) { return p.piece < k; });
                if (pose == poses.end()) break;
                if (pose->piece != i) continue;
                const world::Transform placed = piece_place(at, kit->pieces[i].transform);
                pose->at.position = placed.position;
                pose->at.rotation = placed.rotation;
                pose->still = 0;
                if (stepped) pose->creeping = creep ? std::min(pose->creeping + 1, PiecePose::k_still) : 0;
            }
            m_settling.insert(piece->second.entity);
            m_redraw.push_back(piece->second.entity);
            return true;
        }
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

void ScenePhysics::rest_heaps() {
    // As Jolt tells rest (three points of a body within k_still_reach over half a second), but a
    // whole heap by most of its pieces, not by its last one.
    constexpr u64 k_every = 30;            // physics steps between looks
    constexpr double k_still_reach = 0.015; // metres
    constexpr double k_wedged_reach = 0.05; // of the few still being pushed out of others: so far at most,
    constexpr float k_wedged_speed = 0.1f;  // and no faster (m/s, at the farthest of the three)
    constexpr usize k_few = 16;             // one in so many
    const u64 now = m_physics.stats().steps;
    if (now < m_rest_at + k_every && now >= m_rest_at) return;
    m_rest_at = now;
    struct Awake {
        world::EntityId entity;
        BodyId body;
        u8 how; // 0 still, 1 wedged, 2 going somewhere (or new since the last look)
    };
    std::vector<Awake> awake;
    std::unordered_map<BodyId, std::array<DVec3, 3>> points;
    for (const BodyId body : m_physics.moved()) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end()) continue;
        const std::optional<std::array<DVec3, 3>> at = m_physics.rest_points(body);
        const std::optional<BodyState> s = m_physics.state(body);
        if (!at || !s || !s->active) continue;
        u8 how = 2;
        const auto was = m_rest_points.find(body);
        // (A chunk still being broken, or watched: not yet.)
        if (was != m_rest_points.end() && std::find(m_crumbling.begin(), m_crumbling.end(), body) == m_crumbling.end()) {
            double moved = 0.0, reach = 0.0;
            for (usize i = 0; i < 3; ++i) {
                moved = std::max(moved, length((*at)[i] - was->second[i]));
                reach = std::max(reach, length((*at)[i] - (*at)[0]));
            }
            const float speed = length(s->linear_velocity) + length(s->angular_velocity) * static_cast<float>(reach);
            if (speed <= k_wedged_speed) how = moved <= k_still_reach ? 0 : moved <= k_wedged_reach ? 1 : 2;
        }
        points.emplace(body, *at);
        awake.push_back({of->second.entity, body, how});
    }
    m_rest_points = std::move(points);
    std::sort(awake.begin(), awake.end(), [](const Awake& a, const Awake& b) { return std::tie(a.entity, a.body) < std::tie(b.entity, b.body); });
    std::vector<std::vector<BodyId>> heaps;
    for (usize k = 0, end = 0; k < awake.size(); k = end) {
        std::vector<BodyId> heap;
        usize wedged = 0;
        bool going = false;
        for (end = k; end < awake.size() && awake[end].entity == awake[k].entity; ++end) {
            going = going || awake[end].how == 2;
            if (awake[end].how == 1) ++wedged;
            heap.push_back(awake[end].body);
        }
        if (!going && wedged <= heap.size() / k_few) heaps.push_back(std::move(heap));
    }
    m_physics.rest(heaps);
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
    m_strains.clear();
    m_crumbling.clear();
    m_gave = 0;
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
                                               [](const Broken::Piece& p) { return !p.loose || p.kept; }) &&
            t.broken->cut.empty()) {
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
        const PieceOf& p = loose->second;
        return {p.entity, p.chunk != nullptr && part < p.chunk->part_pieces.size() ? p.chunk->part_pieces[part] : p.piece};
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
    for (const auto& [body, of] : m_piece_bodies) {
        s.loose_pieces += of.chunk != nullptr ? static_cast<u32>(of.chunk->pieces.size()) : 1u;
        s.chunks += of.chunk != nullptr ? 1u : 0u;
    }
    s.rubble = m_rubble;
    s.kept_pieces = m_kept;
    s.straining = static_cast<u32>(m_strains.size());
    s.bonds_gave = m_gave;
    return s;
}

} // namespace giant::sim

namespace giant::sim {

void ScenePhysics::mend(world::EntityId id, Tracked& t, std::vector<BodyId>& gone) {
    if (t.broken == nullptr) return;
    for (const Broken::Piece& p : t.broken->pieces) {
        if (p.rubble) --m_rubble;
        if (p.kept && !p.split) --m_kept; // (split: counted as the pieces cut from it)
        if (p.body == k_no_body) continue;
        if (m_piece_bodies.erase(p.body) > 0) gone.push_back(p.body); // (a chunk's once)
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
    m_strains.erase(id);
    m_piece_poses.erase(id);
    m_broken.erase(id);
    m_redraw.push_back(id);
}

usize ScenePhysics::loosen(world::EntityId id, Tracked& t, const std::vector<std::pair<u32, Vec3>>& pushes, bool given) {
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
    if (newly.empty() && !given) return 0;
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
        for (const auto& [j, bond] : b.pieces[i].touching) {
            if (held[j] == 0 && !b.pieces[j].loose && !b.gave(bond)) {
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
    if (newly.empty()) return 0; // (bonds gave, and what they held hangs on by others)
    // A piece cut into smaller ones (a pre-cut file's levels) comes loose as them: it is split
    // (drawn no more, no body) and its children fall in its place, thrown as it would have been.
    // One level a blow: a child with children of its own comes loose whole (it breaks again when
    // struck again).
    // What nobody struck and still holds together falls as it is, a slab of wall, the top of a
    // tower: one body, coming apart as it lands (break_loose).
    std::vector<std::vector<u32>> chunks;
    if (m_settings.chunks) {
        std::vector<u32> fell;
        for (const u32 i : newly) {
            if (named[i] == 0) fell.push_back(i);
        }
        std::sort(fell.begin(), fell.end());
        for (std::vector<u32>& g : joined(b, fell)) {
            if (g.size() > 1) chunks.push_back(std::move(g));
        }
    }
    std::vector<u8> in_chunk(b.pieces.size(), 0);
    for (const std::vector<u32>& g : chunks) {
        for (const u32 i : g) in_chunk[i] = 1;
    }
    std::vector<u32> split;
    const usize first_level = newly.size();
    for (usize k = 0; k < first_level; ++k) {
        const u32 i = newly[k];
        if (in_chunk[i] != 0) continue;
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
    for (const u32 i : newly) {
        if (in_chunk[i] == 0) wanted += near_camera(piece_place(t.look.transform, kit->pieces[i].transform)) ? 1u : 0u;
    }
    wanted += chunks.size();
    const usize free_now = m_piece_bodies.size() < m_settings.max_loose ? m_settings.max_loose - m_piece_bodies.size() : 0;
    if (wanted > free_now) retire_still(std::min<usize>(wanted, m_settings.max_loose) - free_now);
    const usize room = m_piece_bodies.size() < m_settings.max_loose ? m_settings.max_loose - m_piece_bodies.size() : 0;
    std::vector<const std::vector<u32>*> fallen; // the chunks made bodies
    for (const std::vector<u32>& g : chunks) {
        const bool falls = fallen.size() < room && near_camera(piece_place(t.look.transform, kit->pieces[g[0]].transform));
        PreparedShape shape;
        BodyDesc d;
        if (falls) d = loose_body(id, *kit, b, g, t.look.transform, hulls.get(), shape);
        if (d.parts.empty()) {
            rubbled.insert(rubbled.end(), g.begin(), g.end());
            continue;
        }
        shapes.push_back(m_physics.prepare(d));
        descs.push_back(std::move(d));
        fallen.push_back(&g);
        for (const u32 i : g) poses.push_back({i, piece_place(t.look.transform, kit->pieces[i].transform), 0, 0, false});
        m_settling.insert(id);
    }
    for (const u32 i : newly) {
        if (in_chunk[i] != 0) continue;
        const world::KitPiece& p = kit->pieces[i];
        const world::Transform at = piece_place(t.look.transform, p.transform);
        if (!near_camera(at) || fallen.size() + bodied.size() >= room) {
            rubbled.push_back(i);
            continue;
        }
        PreparedShape shape;
        BodyDesc d = loose_body(id, *kit, b, std::span<const u32>(&i, 1), t.look.transform, hulls.get(), shape);
        d.linear_velocity = push[i];
        // Knocked over as well as away: turning about the level axis across
        // the push, as fast as the push would tip something its height (a
        // wall knocked out topples rather than stand balanced on its end).
        const float tall = std::max(0.5f, 0.5f * (b.pieces[i].hi.y - b.pieces[i].lo.y));
        const Vec3 tip{push[i].z, 0.0f, -push[i].x}; // up x push
        d.angular_velocity = tip * (1.0f / tall);
        if (!shape.valid() && d.parts.empty()) {
            rubbled.push_back(i); // (no shape to fall with: laid as rubble)
            continue;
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
    for (const std::vector<u32>* g : fallen) {
        const BodyId body = ids[k++];
        for (const u32 i : *g) b.pieces[i].body = body;
        if (body != k_no_body) {
            std::shared_ptr<Chunk> chunk = chunk_of(*kit, t.look.transform.scale, *g);
            // Over loose pieces (struck just now, or before; another chunk): how high over the foot.
            float under = 0.0f;
            for (const u32 i : *g) {
                for (const auto& [to, bond] : b.pieces[i].touching) {
                    if (!b.pieces[to].loose || b.pieces[to].hi.y > b.pieces[i].lo.y + 2.0f * k_touching || std::binary_search(g->begin(), g->end(), to)) continue;
                    under = std::max(under, b.pieces[i].lo.y - b.lowest);
                }
            }
            // (Over something lower than half its own pieces it only settles.)
            float size = 0.0f;
            float high = b.lowest;
            for (const u32 i : *g) {
                const Vec3 extent = b.pieces[i].hi - b.pieces[i].lo;
                // (Their middle side: a wall panel's height, whichever way it is long.)
                const float middle = std::max(std::min(extent.x, extent.y), std::min(std::max(extent.x, extent.y), extent.z));
                size += middle / static_cast<float>(g->size());
                high = std::max(high, b.pieces[i].hi.y);
            }
            if (chunk != nullptr && under >= 0.5f * size) {
                chunk->tall = 0.5 * static_cast<double>(high - b.lowest);
                chunk->drop = std::min(k_pinned_drop, 0.5 * static_cast<double>(under));
                chunk->pinned = t.look.transform.position;
                chunk->crumbles = m_physics.stats().steps + k_pinned_steps;
                m_crumbling.push_back(body);
            }
            m_piece_bodies[body] = {id, g->front(), std::move(chunk)};
        } else {
            std::erase_if(poses, [&](const PiecePose& pp) { return in_chunk[pp.piece] != 0 && b.pieces[pp.piece].body == k_no_body && std::binary_search(g->begin(), g->end(), pp.piece); });
            rubbled.insert(rubbled.end(), g->begin(), g->end());
        }
    }
    for (const u32 i : bodied) {
        const BodyId body = ids[k++];
        b.pieces[i].body = body;
        if (body != k_no_body) {
            m_piece_bodies[body] = {id, i, nullptr};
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
    if (any_standing) strain(id);
    return newly.size();
}

void ScenePhysics::strain(world::EntityId id) {
    if (!m_settings.stress) return;
    Strain& s = m_strains[id];
    if (s.asked) {
        s.again = true;
    } else {
        s.due = m_physics.stats().steps + k_strain_steps;
    }
}

void ScenePhysics::push(world::EntityId id, const Tracked& t, u32 piece, BodyId by, const Vec3& force) {
    if (!m_settings.stress) return;
    const u64 now = m_physics.stats().steps;
    const auto [at, fresh] = m_strains.try_emplace(id);
    Strain& s = at->second;
    if (fresh) s.due = now;
    if (s.pushed != now) s.pushes.clear(); // (this step's pushes, all of them: the last's are over)
    s.pushed = now;
    const Vec3 own = rotate(conjugate(t.look.transform.rotation), force);
    for (Strain::Push& p : s.pushes) {
        if (p.piece != piece || p.by != by) continue;
        // (One limb on a piece's several hulls, or in several steps of one frame, pushes once.)
        if (dot(own, own) > dot(p.force, p.force)) p.force = own;
        return;
    }
    s.pushes.push_back({piece, by, own});
}

usize ScenePhysics::settle_strains() {
    if (m_strains.empty()) return 0;
    m_rays_left = m_settings.rubble_rays;
    const u64 now = m_physics.stats().steps;
    std::vector<world::EntityId> ids; // (in id order: the same every run)
    for (const auto& [id, s] : m_strains) {
        if (now >= s.due) ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end());
    usize asked = 0;
    usize work = 0; // pieces being weighed
    for (const auto& [id, s] : m_strains) {
        if (!s.asked) continue;
        ++asked;
        work += s.work;
    }
    usize fell = 0;
    for (const world::EntityId id : ids) {
        Strain& s = m_strains[id];
        const auto it = m_entities.find(id);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        if (!s.pushes.empty() && now > s.pushed + k_push_over) s.pushes.clear();
        const bool pushed = !s.pushes.empty();
        if (kit == nullptr || it->second.look.shape != world::Shape::kit || !kit->breakable || (it->second.broken == nullptr && !pushed) ||
            it->second.remake || it->second.body == k_no_body || !(kit->hold > 0.0f)) {
            if (s.asked && it != m_entities.end() && it->second.remake) continue; // (made again soon: mended)
            m_strains.erase(id);
            continue;
        }
        // (Whole and pushed: the kit's shared pieces, looked at; its own copy once a joint gives.)
        const std::shared_ptr<const Broken> as = it->second.broken != nullptr ? it->second.broken : whole(*kit, it->second.look.transform.scale);
        if (!s.asked) {
            if (asked >= k_most_straining) continue;
            ++asked;
            s.asked = true;
            s.again = false;
            s.work = as->pieces.size();
            work += s.work;
            s.due = now + k_strain_steps + std::min<u64>(work / k_strain_work, k_strain_late);
            s.job = std::make_shared<Strain::Job>();
            s.job->of = as;
            std::vector<u8> alive(as->pieces.size(), 0);
            for (usize i = 0; i < alive.size(); ++i) alive[i] = as->pieces[i].collides && !as->pieces[i].loose ? 1 : 0;
            // Its weight the way it stands (a placement on its side bears it otherwise).
            const Vec3 down = rotate(conjugate(it->second.look.transform.rotation), {0.0f, -9.81f, 0.0f});
            m_builder.submit(m_weighings, [job = s.job, frame = as->frame, alive = std::move(alive), cut = as->cut, down, hold = kit->hold,
                                        pushes = s.pushes] {
                StressSettings how;
                how.gravity = down;
                StressSolver solver(frame->blocks, frame->bonds, how);
                std::vector<float> own;
                const bool upright = down.y < -9.8f;
                if (!upright) {
                    const StressSolver::Result whole = solver.solve();
                    if (whole.settled()) own = bond_capacity(frame->bonds, whole.bonds, hold);
                }
                const std::vector<float>& takes = upright ? frame->capacity(hold) : own;
                for (usize k = 0; k < pushes.size(); ++k) { // (two hands on one piece bear on it together)
                    Vec3 sum{};
                    for (const Strain::Push& p : pushes) {
                        if (p.piece == pushes[k].piece) sum = sum + p.force;
                    }
                    solver.set_load(pushes[k].piece, sum);
                }
                const StressSolver::Result r = solver.solve(alive, cut);
                if (!takes.empty() && r.settled()) { // (no sure answer: nothing gives)
                    float worst = 1.0f;
                    const auto over = [&](usize k) { return takes[k] > 0.0f ? r.bonds[k].most() / takes[k] : 0.0f; };
                    for (usize k = 0; k < takes.size(); ++k) worst = std::max(worst, over(k));
                    if (worst > 1.0f) {
                        const float gives = std::max(1.0f, k_give_together * worst);
                        for (usize k = 0; k < takes.size(); ++k) {
                            if (over(k) >= gives) job->gives.push_back(static_cast<u32>(k));
                        }
                    }
                }
                job->done.store(true, std::memory_order_release);
            });
            continue;
        }
        if (!s.job->done.load(std::memory_order_acquire)) m_builder.wait(m_weighings); // (steps run faster than time, or the workers busy)
        work -= std::min(work, s.work);
        // (Never another's: its bonds are numbered by the pieces it was weighed as.)
        const std::shared_ptr<const Broken> of = s.job->of;
        std::vector<u32> gives = std::move(s.job->gives);
        if (it->second.broken != nullptr && it->second.broken->frame->bonds.size() != of->frame->bonds.size()) gives.clear();
        const bool again = s.again || !gives.empty() || pushed;
        s.asked = false;
        s.again = false;
        s.job.reset();
        s.due = gives.empty() && pushed ? now + k_push_again : now;
        if (!again) {
            m_strains.erase(id);
            continue;
        }
        if (gives.empty()) continue; // (more came loose since: weighed again next update)
        if (it->second.broken == nullptr) it->second.broken = std::make_shared<Broken>(*of);
        Broken& b = *it->second.broken;
        if (b.cut.empty()) b.cut.assign(b.frame->bonds.size(), 0);
        for (const u32 k : gives) b.cut[k] = 1;
        m_broken.insert(id); // (cracked, though nothing may have come down: mended as what has)
        m_gave += static_cast<u32>(gives.size());
        const usize down = loosen(id, it->second, {}, true);
        fell += down;
    }
    return fell;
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
        hulls->stands.resize(kit.pieces.size());
        hulls->loose.resize(kit.pieces.size());
        // (The pieces copied: the kit may change while it works; a change starts afresh.)
        m_builder.submit(m_builds, [hulls, pieces = kit.pieces, scale, &physics = m_physics] {
            for (usize i = 0; i < pieces.size(); ++i) {
                const world::KitPiece& p = pieces[i];
                if (p.whole || p.shape != world::Shape::mesh) continue;
                const auto each = [&](bool shrunk) {
                    std::vector<PreparedShape> out;
                    for (ConvexShape& hull : piece_hulls(p, mul3(p.transform.scale, scale), shrunk)) {
                        BodyDesc one;
                        one.motion = Motion::dynamic;
                        one.parts.push_back({std::move(hull), {}, {}, {}});
                        out.push_back(physics.prepare(one));
                    }
                    return out;
                };
                hulls->loose[i] = each(true);
                if (stands_whole(p)) hulls->stands[i] = each(false);
                BodyDesc d;
                d.motion = Motion::dynamic;
                if (add_ready_parts(hulls->loose, static_cast<u32>(i), {}, {}, d.parts) > 0) hulls->shapes[i] = physics.prepare(d);
            }
            hulls->done.store(true, std::memory_order_release);
        });
    }
    made.push_back({scale, hulls});
    return hulls;
}

usize ScenePhysics::retire_still(usize want, BodyId but) {
    if (want == 0 || m_piece_bodies.empty() || m_none_still == m_physics.stats().steps) return 0;
    struct Still {
        double far = 0.0; // squared, from the camera
        BodyId body = k_no_body;
        PiecePose* pose = nullptr;
    };
    std::vector<Still> still;
    still.reserve(m_piece_bodies.size());
    for (const auto& [body, of] : m_piece_bodies) {
        if (body == but) continue;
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
    if (still.size() < want) m_none_still = m_physics.stats().steps;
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
            const auto lay = [&](u32 i) {
                Broken::Piece& p = it->second.broken->pieces[i];
                p.body = k_no_body;
                p.rubble = true;
                ++m_rubble;
                if (of->second.chunk == nullptr) return;
                for (PiecePose& q : m_piece_poses[of->second.entity]) {
                    if (q.piece != i) continue;
                    q.still = PiecePose::k_still;
                    q.creeping = 0;
                }
            };
            if (of->second.chunk != nullptr) {
                for (const u32 i : of->second.chunk->pieces) lay(i);
            } else {
                lay(of->second.piece);
            }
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
    const std::shared_ptr<HullShapes> hulls = hull_shapes(kit, ps);
    const bool ready = hulls != nullptr && hulls->done.load(std::memory_order_acquire);
    for (u32 i = 0; i < b.pieces.size(); ++i) {
        if (!b.pieces[i].collides || b.pieces[i].loose) continue;
        const world::KitPiece& p = kit.pieces[i];
        const Vec3 offset{static_cast<float>(p.transform.position.x) * ps.x,
                          static_cast<float>(p.transform.position.y) * ps.y,
                          static_cast<float>(p.transform.position.z) * ps.z};
        usize made = ready ? add_ready_parts(hulls->stands, i, offset, p.transform.rotation, standing.parts) : 0;
        if (made == 0) made = add_piece_parts(p, mul3(p.transform.scale, ps), offset, p.transform.rotation, standing.parts);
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
    const auto struck = [&](BodyId body, u32 part, BodyId by, float impulse, const Vec3& away, bool striker, bool pressed) {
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
            // And one pushing on loads what stands behind it: a wall leant on hard enough goes over.
            if (pressed) push(owner->second, it->second, piece, by, away * static_cast<float>(impulse / PhysicsWorld::k_step_seconds));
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
    // Loose ones struck (landing, mostly): a chunk comes apart where it is hit, a piece with smaller
    // ones cut from it into them.
    std::vector<Landing> landings;
    const auto landed = [&](BodyId body, u32 part, float impulse, const Vec3& away) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end()) return;
        const PieceOf& p = of->second;
        if (p.chunk != nullptr && part >= p.chunk->part_pieces.size()) return;
        const u32 piece = p.chunk != nullptr ? p.chunk->part_pieces[part] : p.piece;
        const auto it = m_entities.find(p.entity);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        if (kit == nullptr || it->second.broken == nullptr || it->second.remake || piece >= it->second.broken->pieces.size()) return;
        if (p.chunk == nullptr && it->second.broken->pieces[piece].children.empty()) return;
        const float strength = world::piece_strength(*kit, piece);
        if (impulse < strength) return;
        landings.push_back({body, piece, impulse / strength, away * std::min(1.0f, 0.1f * impulse / strength)});
    };
    for (const ContactHit& h : m_physics.hits()) {
        if (!h.striker || !h.pressed) {
            landed(h.b, h.part_b, h.impulse, h.normal);
            landed(h.a, h.part_a, h.impulse, h.normal * -1.0f);
        }
        struck(h.b, h.part_b, h.a, h.impulse, h.normal, h.striker, h.pressed); // pushed along the normal (a to b)
        if (!h.striker) struck(h.a, h.part_a, h.b, h.impulse, h.normal * -1.0f, false, false); // and a the other way
    }
    for (const auto& [id, list] : blows) {
        const auto it = m_entities.find(id);
        if (it != m_entities.end()) loosen(id, it->second, list);
    }
    if (!strikes.empty()) {
        strike(strikes);
    }
    break_all(landings);
    crumble();
}

void ScenePhysics::break_all(std::vector<Landing>& landings) {
    // (Body by body, the hardest blow on each first; so many a step: the rest hold till they are
    // struck again.)
    std::sort(landings.begin(), landings.end(), [](const Landing& x, const Landing& y) {
        return x.body != y.body ? x.body < y.body : x.times != y.times ? x.times > y.times : x.piece < y.piece;
    });
    u32 left = m_settings.breaks_per_step;
    for (usize k = 0; k < landings.size() && left > 0;) {
        usize end = k + 1;
        while (end < landings.size() && landings[end].body == landings[k].body) ++end;
        const usize made = break_loose(std::span<const Landing>(landings).subspan(k, end - k));
        left -= std::min<u32>(left, static_cast<u32>(made));
        k = end;
    }
}

bool ScenePhysics::rests(const Chunk& chunk, const Broken& b, const BodyState& at) const {
    // A share of its pieces, from all over it, with what is fixed close under them.
    const Vec3 up = rotate(conjugate(at.rotation), Vec3{0.0f, 1.0f, 0.0f});
    constexpr usize k_looks = 64;
    const usize looks = std::min(k_looks, chunk.pieces.size());
    PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    usize held = 0;
    for (usize k = 0; k < looks; ++k) {
        const Broken::Piece& p = b.pieces[chunk.pieces[k * chunk.pieces.size() / looks]];
        const Vec3 half = (p.hi - p.lo) * 0.5f;
        const float reach = std::fabs(up.x) * half.x + std::fabs(up.y) * half.y + std::fabs(up.z) * half.z;
        const Vec3 middle = rotate(at.rotation, (p.lo + p.hi) * 0.5f);
        const DVec3 from = at.position + DVec3{middle.x, middle.y, middle.z};
        held += m_physics.raycast(from, {0.0f, -1.0f, 0.0f}, static_cast<double>(reach) + 0.08, filter) ? 1u : 0u;
    }
    return 16 * held >= looks;
}

void ScenePhysics::crumble() {
    if (m_crumbling.empty()) return;
    const u64 now = m_physics.stats().steps;
    std::vector<BodyId> waiting;
    std::vector<BodyId> bodies;
    std::swap(bodies, m_crumbling);
    std::sort(bodies.begin(), bodies.end()); // (the same order every run)
    bodies.erase(std::unique(bodies.begin(), bodies.end()), bodies.end());
    u32 left = m_settings.breaks_per_step;
    for (const BodyId body : bodies) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end() || of->second.chunk == nullptr || (of->second.chunk->unspent == 0 && !of->second.chunk->pinned)) continue; // (gone, or broken by another blow)
        const bool full = m_none_still == now && m_piece_bodies.size() >= m_settings.max_loose;
        if (now < of->second.chunk->crumbles || left == 0 || full) {
            waiting.push_back(body);
            continue;
        }
        const auto it = m_entities.find(of->second.entity);
        const std::optional<BodyState> at = m_physics.state(body);
        if (it == m_entities.end() || it->second.broken == nullptr || it->second.remake || !at) continue;
        u32 breaks = of->second.chunk->unspent;
        if (breaks == 0) {
            const Broken& b = *it->second.broken;
            if (rests(*of->second.chunk, b, *at)) continue;
            const DVec3 went = at->position - *of->second.chunk->pinned;
            if (std::sqrt(went.x * went.x + went.y * went.y + went.z * went.z) > of->second.chunk->drop) {
                // It moves: looked at again a while on, as long as it reaches half as high as it did
                // (it may have sunk a little and stand on them yet).
                float high = -std::numeric_limits<float>::max();
                const Vec3 up = rotate(conjugate(at->rotation), Vec3{0.0f, 1.0f, 0.0f});
                for (const u32 i : of->second.chunk->pieces) {
                    high = std::max(high, dot((b.pieces[i].lo + b.pieces[i].hi) * 0.5f, up));
                }
                const double foot = it->second.look.transform.position.y + static_cast<double>(b.lowest);
                if (at->position.y + static_cast<double>(high) - foot < of->second.chunk->tall) continue;
                auto again = std::make_shared<Chunk>(*of->second.chunk);
                again->pinned = at->position;
                again->crumbles = now + k_pinned_steps;
                of->second.chunk = std::move(again);
                waiting.push_back(body);
                continue;
            }
            const world::Kit* kit = find_kit(it->second.look.kit);
            if (kit == nullptr) continue;
            float mass = 0.0f;
            for (const u32 i : of->second.chunk->pieces) mass += it->second.broken->pieces[i].volume * world::surface_density(kit->pieces[i].material.surface);
            const float times = mass * k_pinned_speed / world::piece_strength(*kit, of->second.piece);
            breaks = static_cast<u32>(std::clamp(times / k_break_times, 1.0f, static_cast<float>(of->second.chunk->pieces.size())));
        }
        // Its lowest piece as it lies now, where the weight of the rest comes down.
        const Vec3 up = rotate(conjugate(at->rotation), Vec3{0.0f, 1.0f, 0.0f});
        Landing foot{body, of->second.piece, 0.0f, {}};
        float lowest = std::numeric_limits<float>::max();
        for (const u32 i : of->second.chunk->pieces) {
            const Broken::Piece& p = it->second.broken->pieces[i];
            const Vec3 half = (p.hi - p.lo) * 0.5f;
            const float h = dot((p.lo + p.hi) * 0.5f, up) - std::fabs(up.x) * half.x - std::fabs(up.y) * half.y - std::fabs(up.z) * half.z;
            if (h < lowest - 1e-3f) {
                lowest = h;
                foot.piece = i;
            }
        }
        foot.times = k_break_times * static_cast<float>(breaks);
        const usize made = break_loose(std::span<const Landing>(&foot, 1), true);
        left -= std::min<u32>(left, static_cast<u32>(made));
        if (made == 0) waiting.push_back(body); // (no room for its bodies yet)
    }
    m_crumbling.insert(m_crumbling.end(), waiting.begin(), waiting.end());
}

BodyDesc ScenePhysics::loose_body(world::EntityId id, const world::Kit& kit, const Broken& b, std::span<const u32> pieces,
                                  const world::Transform& at, const HullShapes* hulls, PreparedShape& shape) const {
    BodyDesc d;
    d.motion = Motion::dynamic;
    d.user = id;
    if (pieces.size() == 1) {
        const u32 i = pieces[0];
        const world::KitPiece& p = kit.pieces[i];
        const world::Transform own = piece_place(at, p.transform);
        d.position = own.position;
        d.rotation = own.rotation;
        // A hair smaller than drawn (2 cm across at most, and never under a
        // centimetre: a sphere needs that), so it comes out of the gap it
        // filled rather than wedge in it.
        // A hull piece's shape made ahead (hull_shapes) when it is ready, else made now.
        if (p.shape == world::Shape::mesh) {
            if (hulls != nullptr && hulls->done.load(std::memory_order_acquire) && i < hulls->shapes.size()) shape = hulls->shapes[i];
            if (!shape.valid()) {
                for (ConvexShape& hull : piece_hulls(p, own.scale, true)) d.parts.push_back({std::move(hull), {}, {}, {}});
            }
        } else if (!p.whole) {
            add_part(p.shape, {loose_size(own.scale.x), loose_size(own.scale.y), loose_size(own.scale.z)}, {}, {}, d.parts);
        }
        if (p.material.surface != world::Surface::standard) {
            // Its weight by what it is made of (a concrete chunk 2.4 times water's), from its parts' volume.
            d.mass = std::max(b.pieces[i].volume, 1e-6f) * world::surface_density(p.material.surface);
        }
        d.report_parts = !b.pieces[i].children.empty();
        return d;
    }
    // Several still joined: one body about the placement's own origin, its parts where they stand in it.
    d.position = at.position;
    d.rotation = at.rotation;
    d.report_parts = true;
    const bool ready = hulls != nullptr && hulls->done.load(std::memory_order_acquire);
    for (const u32 i : pieces) {
        const world::KitPiece& p = kit.pieces[i];
        const Vec3 scale = mul3(p.transform.scale, at.scale);
        const Vec3 offset{static_cast<float>(p.transform.position.x) * at.scale.x, static_cast<float>(p.transform.position.y) * at.scale.y,
                          static_cast<float>(p.transform.position.z) * at.scale.z};
        if (p.shape == world::Shape::mesh) {
            if (ready && add_ready_parts(hulls->loose, i, offset, p.transform.rotation, d.parts) > 0) {
            } else {
                for (ConvexShape& hull : piece_hulls(p, scale, true)) d.parts.push_back({std::move(hull), offset, p.transform.rotation, {}});
            }
        } else {
            add_part(p.shape, {loose_size(scale.x), loose_size(scale.y), loose_size(scale.z)}, offset, p.transform.rotation, d.parts);
        }
        d.mass += std::max(b.pieces[i].volume, 1e-6f) * world::surface_density(p.material.surface);
    }
    return d;
}

std::shared_ptr<ScenePhysics::Chunk> ScenePhysics::chunk_of(const world::Kit& kit, const Vec3& scale, std::span<const u32> pieces) const {
    if (pieces.size() < 2) return nullptr;
    auto chunk = std::make_shared<Chunk>();
    chunk->pieces.assign(pieces.begin(), pieces.end());
    for (const u32 i : pieces) {
        chunk->part_pieces.insert(chunk->part_pieces.end(), piece_part_count(kit.pieces[i], mul3(kit.pieces[i].transform.scale, scale)), i);
    }
    return chunk;
}

std::vector<std::vector<u32>> ScenePhysics::joined(const Broken& b, std::span<const u32> pieces) const {
    std::vector<std::vector<u32>> out;
    std::vector<u8> in(b.pieces.size(), 0);
    for (const u32 i : pieces) in[i] = 1;
    for (const u32 seed : pieces) {
        if (in[seed] != 1) continue;
        std::vector<u32>& group = out.emplace_back();
        group.push_back(seed);
        in[seed] = 2;
        for (usize at = 0; at < group.size() && group.size() < k_most_chunk; ++at) {
            for (const auto& [j, bond] : b.pieces[group[at]].touching) {
                if (in[j] != 1 || b.gave(bond) || group.size() >= k_most_chunk) continue;
                in[j] = 2;
                group.push_back(j);
            }
        }
        std::sort(group.begin(), group.end());
    }
    return out;
}

usize ScenePhysics::break_loose(std::span<const Landing> hits, bool crumbling) {
    const auto of = m_piece_bodies.find(hits.front().body);
    if (of == m_piece_bodies.end()) return 0;
    const PieceOf was = of->second;
    const auto it = m_entities.find(was.entity);
    if (it == m_entities.end() || it->second.broken == nullptr) return 0;
    Tracked& t = it->second;
    const world::Kit* kit = find_kit(t.look.kit);
    const std::optional<BodyState> now = m_physics.state(hits.front().body);
    if (kit == nullptr || !now) return 0;
    Broken& b = *t.broken;
    // Where the placement would stand for its pieces to be where they are now.
    world::Transform at = t.look.transform;
    if (was.chunk != nullptr) {
        at.position = now->position;
        at.rotation = now->rotation;
    } else {
        const world::Transform& own = kit->pieces[was.piece].transform;
        at.rotation = normalize(now->rotation * conjugate(own.rotation));
        const Vec3 offset = rotate(at.rotation, mul3({static_cast<float>(own.position.x), static_cast<float>(own.position.y),
                                                      static_cast<float>(own.position.z)}, at.scale));
        at.position = now->position - DVec3{offset.x, offset.y, offset.z};
    }
    const auto middle = [&](u32 i) { return (b.pieces[i].lo + b.pieces[i].hi) * 0.5f; }; // (in the placement's frame)
    // What comes off: the nearest to each blow, more the harder it was, a quarter of it at most at
    // once. A blow that would break more (tonnes landing a storey down) goes on doing so, step by
    // step (Chunk::unspent, crumble()).
    usize unspent = 0;
    std::vector<std::vector<u32>> groups;
    std::vector<Vec3> push(b.pieces.size(), Vec3{});
    std::vector<u32> split;
    if (was.chunk != nullptr) {
        const std::vector<u32>& all = was.chunk->pieces;
        const usize most = std::max<usize>(2, all.size() / 4);
        // (Each contact's blow is reckoned as if it stopped the whole body: the hardest is the
        // landing's, not their sum.)
        float hardest = 0.0f;
        for (const Landing& hit : hits) hardest = std::max(hardest, hit.times);
        unspent = std::min(all.size(), static_cast<usize>(std::clamp(hardest / k_break_times, 0.0f, 1.0e6f)));
        unspent = std::max<usize>(unspent, crumbling ? 0 : was.chunk->unspent);
        Vec3 heart{};
        for (const u32 i : all) heart = heart + middle(i) * (1.0f / static_cast<float>(all.size()));
        const auto burst = [&](u32 i) { // out from under the rest, level
            Vec3 out = rotate(at.rotation, middle(i) - heart);
            out.y = 0.0f;
            return length(out) > 0.1f ? normalize_or_zero(out) * k_burst : Vec3{};
        };
        std::vector<u8> off(b.pieces.size(), 0);
        usize taken = 0;
        std::vector<std::pair<float, u32>> near;
        for (const Landing& hit : hits) {
            if (taken >= most) break;
            const usize want = std::min(most - taken, static_cast<usize>(std::clamp(hit.times / k_break_times, 1.0f, 1.0e6f)));
            near.clear();
            for (const u32 i : all) {
                if (off[i] != 0) continue;
                const Vec3 d = middle(i) - middle(hit.piece);
                near.push_back({dot(d, d), i});
            }
            const usize n = std::min(want, near.size());
            std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(n), near.end());
            for (usize k = 0; k < n; ++k) {
                off[near[k].second] = 1;
                push[near[k].second] = hit.push + (unspent > most || crumbling ? burst(near[k].second) : Vec3{});
                ++taken;
            }
        }
        unspent -= std::min(unspent, taken);
        std::vector<u32> rest;
        for (const u32 i : all) {
            if (off[i] == 0) {
                rest.push_back(i);
            } else {
                groups.push_back({i});
            }
        }
        for (std::vector<u32>& g : joined(b, rest)) groups.push_back(std::move(g));
    } else {
        split.push_back(was.piece);
        for (const u32 c : b.pieces[was.piece].children) {
            if (b.pieces[c].loose) continue;
            b.pieces[c].loose = true;
            push[c] = hits.front().push;
            groups.push_back({c});
        }
        if (groups.empty()) return 0;
        b.pieces[was.piece].split = true;
    }
    // No more bodies than there is room for: what is over stays joined as it was.
    if (m_piece_bodies.size() + groups.size() > m_settings.max_loose) retire_still(m_piece_bodies.size() + groups.size() - m_settings.max_loose, hits.front().body);
    if (m_piece_bodies.size() + groups.size() > m_settings.max_loose + 1) {
        if (was.chunk == nullptr) {
            for (const std::vector<u32>& g : groups) b.pieces[g[0]].loose = false;
            b.pieces[was.piece].split = false;
        }
        return 0;
    }
    const std::shared_ptr<HullShapes> hulls = hull_shapes(*kit, at.scale);
    std::vector<PiecePose>& poses = m_piece_poses[was.entity];
    std::vector<BodyDesc> descs;
    std::vector<PreparedShape> shapes;
    std::vector<usize> which; // the group each is
    const DVec3 pivot = m_physics.centre_of_mass(hits.front().body).value_or(now->position);
    for (usize g = 0; g < groups.size(); ++g) {
        PreparedShape shape;
        BodyDesc d = loose_body(was.entity, *kit, b, groups[g], at, hulls.get(), shape);
        if (!shape.valid() && d.parts.empty()) continue;
        // Going on as it went with the rest, and thrown.
        Vec3 mid{};
        for (const u32 i : groups[g]) mid = mid + middle(i) * (1.0f / static_cast<float>(groups[g].size()));
        const Vec3 off = rotate(at.rotation, mid);
        const DVec3 arm = at.position + DVec3{off.x, off.y, off.z} - pivot;
        d.linear_velocity = now->linear_velocity +
                            cross(now->angular_velocity, Vec3{static_cast<float>(arm.x), static_cast<float>(arm.y), static_cast<float>(arm.z)});
        d.angular_velocity = now->angular_velocity;
        if (groups[g].size() == 1) {
            const Vec3& thrown = push[groups[g][0]];
            d.linear_velocity = d.linear_velocity + thrown;
            // (And tipped over the way it is thrown, as what is knocked out of a wall is: loosen.)
            const Broken::Piece& p = b.pieces[groups[g][0]];
            const float tall = std::max(0.5f, 0.5f * (p.hi.y - p.lo.y));
            d.angular_velocity = d.angular_velocity + Vec3{thrown.z, 0.0f, -thrown.x} * (1.0f / tall);
        }
        if (!shape.valid()) shape = m_physics.prepare(d);
        shapes.push_back(std::move(shape));
        descs.push_back(std::move(d));
        which.push_back(g);
    }
    m_physics.remove(hits.front().body);
    m_piece_bodies.erase(hits.front().body);
    for (const u32 i : was.chunk != nullptr ? was.chunk->pieces : split) b.pieces[i].body = k_no_body;
    const std::vector<BodyId> ids = m_physics.add_many(descs, shapes);
    usize joined_still = 0;
    for (const std::vector<u32>& g : groups) joined_still += g.size() > 1 ? g.size() : 0;
    for (usize k = 0; k < which.size(); ++k) {
        const std::vector<u32>& g = groups[which[k]];
        if (ids[k] == k_no_body) continue; // (below: rubble)
        for (const u32 i : g) b.pieces[i].body = ids[k];
        std::shared_ptr<Chunk> chunk = chunk_of(*kit, at.scale, g);
        // What is left of the blow goes on in what is left of it, by size.
        if (chunk != nullptr && unspent > 0 && g.size() >= k_least_crumbles) {
            chunk->unspent = static_cast<u32>(std::min(unspent * g.size() / joined_still, g.size()));
            chunk->crumbles = m_physics.stats().steps + k_crumble_steps;
            if (chunk->unspent > 0) m_crumbling.push_back(ids[k]);
        }
        // (It may be pinning what was cut from under it yet.)
        if (chunk != nullptr && was.chunk != nullptr && was.chunk->pinned && g.size() >= k_least_crumbles) {
            chunk->pinned = was.chunk->pinned;
            chunk->drop = was.chunk->drop;
            chunk->tall = was.chunk->tall;
            if (chunk->unspent == 0) {
                chunk->crumbles = std::max(was.chunk->crumbles, m_physics.stats().steps + k_crumble_steps);
                m_crumbling.push_back(ids[k]);
            }
        }
        m_piece_bodies[ids[k]] = {was.entity, g[0], std::move(chunk)};
    }
    for (const std::vector<u32>& g : groups) {
        for (const u32 i : g) {
            const bool made = b.pieces[i].body != k_no_body;
            const auto pose = std::find_if(poses.begin(), poses.end(), [i](const PiecePose& p) { return p.piece == i; });
            if (pose == poses.end()) {
                poses.push_back({i, piece_place(at, kit->pieces[i].transform), made ? 0 : PiecePose::k_still, 0, false});
            } else if (made) {
                pose->still = 0;
                pose->creeping = 0;
            }
            if (!made) {
                b.pieces[i].rubble = true; // (refused: lying where it was)
                ++m_rubble;
            }
        }
    }
    for (const u32 i : split) {
        const auto pose = std::find_if(poses.begin(), poses.end(), [i](const PiecePose& p) { return p.piece == i; });
        if (pose != poses.end()) {
            pose->split = true;
            pose->still = PiecePose::k_still;
            pose->at = piece_place(t.look.transform, kit->pieces[i].transform); // (where it stood)
        }
    }
    std::sort(poses.begin(), poses.end(), [](const PiecePose& x, const PiecePose& y) { return x.piece < y.piece; });
    m_settling.insert(was.entity);
    m_redraw.push_back(was.entity);
    return groups.size();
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
    // What came down and holds together still is broken up by it too (single pieces are thrown as
    // any loose body is, by the physics world's blast).
    std::vector<Landing> landings;
    for (const auto& [body, of] : m_piece_bodies) {
        if (of.chunk == nullptr) continue;
        const auto it = m_entities.find(of.entity);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        const std::optional<BodyState> at = m_physics.state(body);
        if (kit == nullptr || it->second.broken == nullptr || it->second.remake || !at) continue;
        const DVec3 rel = point - at->position;
        const Vec3 local = rotate(conjugate(at->rotation), Vec3{static_cast<float>(rel.x), static_cast<float>(rel.y), static_cast<float>(rel.z)});
        for (const u32 i : of.chunk->pieces) {
            const Broken::Piece& p = it->second.broken->pieces[i];
            const Vec3 nearest{std::clamp(local.x, p.lo.x, p.hi.x), std::clamp(local.y, p.lo.y, p.hi.y), std::clamp(local.z, p.lo.z, p.hi.z)};
            const float distance = length(nearest - local);
            if (distance > radius) continue;
            const float times = impulse * (1.0f - distance / radius) / world::piece_strength(*kit, i);
            if (times < 1.0f) continue;
            landings.push_back({body, i, times, normalize_or_zero(rotate(at->rotation, (p.lo + p.hi) * 0.5f - local)) * std::min(k_max_push, 2.0f * times)});
        }
    }
    break_all(landings);
    return loosened;
}

} // namespace giant::sim
