// ScenePhysics: entities and ground tiles as bodies, kept in step.
#include "giant/sim/scene_physics.h"

#include "hull_contact.h"
#include "hull_distance.h"

#include "giant/sim/stress.h"

#include <algorithm>
#include <bit>
#include <atomic>
#include <iterator>
#include <string>
#include <cmath>
#include <limits>
#include <numeric>
#include <mutex>
#include <map>
#include <set>
#include <tuple>

namespace giant::sim {

namespace {
constexpr float k_dust_whole = 10.0f; // metres across of what comes down with a collapse's full dust


// Shape, kit, size and body (and mass, for a dynamic one): what a body is
// made from (not where it is, what it is called or how it looks).
bool same_body(const world::Entity& a, const world::Entity& b) {
    return a.shape == b.shape && world::name_of_kit(a.kit) == world::name_of_kit(b.kit) && a.transform.scale == b.transform.scale && a.body == b.body &&
           (a.body != world::BodyKind::dynamic || a.mass == b.mass) &&
           (a.shape != world::Shape::mesh || (a.mesh == b.mesh && a.collision == b.collision));
}

// How near a mesh whose shape is still being made nothing may fall or walk yet, past how far it goes itself.
constexpr double k_mesh_near = 4.0;
// ...and how far what falls keeps from one nobody knows the size of (its file is being read).
constexpr double k_mesh_unknown = 150.0;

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
        if (before == nullptr || !world::same_pieces(*before, k) || before->breakable != k.breakable) {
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

// How far `at` (in the frame of what the pieces are of, `scale` that one's) is from the piece itself: from
// the hulls it is solid as, a cube as it is turned. Its bounds (`lo` to `hi`) reach farther: those of a
// slanted piece of a cut wall hold half of each neighbour. They are never the farther, so past `within` they
// will do; and all of it nearer than `sure` is as good as on it.
float piece_apart(const world::KitPiece& p, const Vec3& scale, const Vec3& lo, const Vec3& hi, const Vec3& at, float within, float sure = 0.0f) {
    constexpr float k_on_it = 0.02f; // (a blow lands on the face, not in it)
    const float bounds = length(Vec3{std::clamp(at.x, lo.x, hi.x), std::clamp(at.y, lo.y, hi.y), std::clamp(at.z, lo.z, hi.z)} - at);
    const bool mesh = p.shape == world::Shape::mesh && p.hull.size() >= 4;
    if (bounds > within || (!mesh && p.shape != world::Shape::cube)) return bounds;
    if (sure > 0.0f) {
        const Vec3 corner{std::max(at.x - lo.x, hi.x - at.x), std::max(at.y - lo.y, hi.y - at.y), std::max(at.z - lo.z, hi.z - at.z)};
        if (length(corner) <= sure) return bounds;
    }
    const Vec3 offset = mul3({static_cast<float>(p.transform.position.x), static_cast<float>(p.transform.position.y), static_cast<float>(p.transform.position.z)}, scale);
    const Vec3 own = rotate(conjugate(p.transform.rotation), at - offset);
    const Vec3 size = mul3(p.transform.scale, scale);
    float least = std::numeric_limits<float>::max();
    if (!mesh) {
        const Vec3 half = abs3(size) * 0.5f;
        least = length(Vec3{std::clamp(own.x, -half.x, half.x), std::clamp(own.y, -half.y, half.y), std::clamp(own.z, -half.z, half.z)} - own);
    } else {
        const std::span<const Vec3> corners(p.hull);
        usize from = 0;
        for (const u32 count : p.hull_parts) { // (as piece_hulls reads them)
            if (count < 4 || from + count > corners.size() || least <= k_on_it) break;
            least = std::min(least, distance_to_hull(corners.subspan(from, count), size, own));
            from += count;
        }
        if (from == 0) least = distance_to_hull(corners, size, own);
    }
    return std::max(bounds, least <= k_on_it ? 0.0f : least);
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
// Placements this near are one building (snapped together by eye), and what touches nothing in it rests on
// what is this near.
constexpr float k_loose_fit = 0.3f;
constexpr u64 k_let_be = 15; // steps after a placement was last moved till it is of the broken building it touches
// Pieces whose bottom is this close to the kit's lowest stand on the ground.
constexpr float k_footing = 0.05f;
// What a joined building's own kit is called by first (no scene's is).
constexpr char k_joined_name = '\x1f';
// Metres a side of the squares placements are looked up by; one over more of them than this each way is
// in none, and joins nothing.
constexpr double k_near_cell = 4.0;
constexpr i32 k_most_cells = 128;
// How far under its bottom the ground a joined piece stands on may be (m).
constexpr double k_on_ground = 0.15;
// Pieces falling shred nothing of their own joined building nearer than this to where they were (m).
constexpr float k_own_fall = 6.0f;
// Sizes of each kit whose whole pieces are kept (ScenePhysics::whole).
constexpr usize k_whole_sizes = 8;
// Of a cut piece's bounds, the share its hull fills (Voronoi cells: about half).
constexpr float k_hull_fill = 0.5f;
// How long (fixed steps) a broken kit's pieces creak before what is overloaded gives: a collapse
// runs through a building bond after bond, not all in a frame (but what is far overloaded: k_give_at_once). A step more for every k_strain_work
// pieces being weighed (about 3 ms of a worker), k_strain_late at most: the answer is taken at that
// step whether the worker was quick or not, or a collapse would not come down the same twice.
constexpr u64 k_strain_steps = 5;
// A bond carrying this many times what it takes is no creak: the next weighing's answer is taken sooner,
// up to k_give_passes of them in the steps of one (k_quick_steps each at least).
constexpr float k_give_at_once = 2.0f;
constexpr u64 k_quick_steps = 2;
constexpr u32 k_give_passes = 6;
// Fewer for a large building, by its pieces (the answer is waited for at its step): 6 up to 1,000 pieces,
// 3 at 2,000, 2 at 3,000 and one over that, as before.
constexpr usize k_give_work = 6000;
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
// Pieces falling still joined as one body, at most: enough for storeys of a building of small pieces (at 256
// a tower snapped together from finely cut walls burst apart in the air).
constexpr usize k_most_chunk = 1024;
// More are parted level while they stand taller than this (m: a storey and a bit).
constexpr float k_storey = 4.5f;
// How a chunk that lands harder than it can take goes on breaking: a share at a time, so many steps
// between, what comes off thrown out from under it this fast (m/s: what stood on it falls on, and
// lands again). So few still joined stay so: slabs lie in the heap, not only single pieces.
constexpr u64 k_crumble_steps = 6;
constexpr float k_burst = 2.5f;
// A post, a rail: so many times longer than wide.
constexpr float k_slender = 2.5f;
// What is struck out from under something goes straight out, unturned, at this speed or more (m/s).
constexpr float k_clears = 1.0f;
// And only if this share of its speed is that way (else it is struck against what stands, and stays about there).
constexpr float k_goes_on = 0.1f;
// Steel struck in so few places and thrown no faster (m/s) bends over with what it carries.
constexpr usize k_bent_over = 3;
constexpr float k_bent_under = 12.0f;
// And of no more than so many times its own weight (what stands on it comes down off it).
constexpr float k_bent_carries = 12.0f;
// Of what falls so many pieces together, the share (per cent) of the slabs and girders at its torn edge that
// stay hanging there, and how many at most.
constexpr usize k_big_tear = 6;
constexpr u32 k_ragged_share = 65;
constexpr usize k_most_ragged = 24;
// Times a piece's strength a landing takes for each piece it breaks off.
constexpr float k_break_times = 3.0f;

// What pieces pushed each on its own leave at as one: their energy, the way they were pushed.
struct Shove {
    Vec3 way{};
    float energy = 0.0f, mass = 0.0f; // (twice the energy)
    void add(const Vec3& push, float m) {
        way = way + push * m;
        energy += m * dot(push, push);
        mass += m;
    }
    Vec3 speed() const { return mass > 0.0f ? normalize_or_zero(way) * std::sqrt(energy / mass) : Vec3{}; }
};

// How a seam bends: as well as the worse of its two sides (glass set in concrete comes clean out).
Bending bending_at(const world::Kit& kit, const StressBond& seam) {
    const Bending a = bending_of(kit.pieces[seam.a].material.surface), b = bending_of(kit.pieces[seam.b].material.surface);
    return {std::min(a.stiff, b.stiff), std::min(a.holds, b.holds), std::min(a.most, b.most), std::min(a.wears, b.wears)};
}
constexpr usize k_least_crumbles = 4;
// One pinning what was struck from under it (Chunk::pinned): given so many steps to fall so far
// (m), it gives way as if it had landed at this speed (m/s).
constexpr u64 k_pinned_steps = 24;
constexpr double k_pinned_drop = 0.3;
constexpr float k_pinned_speed = 2.4f;
// Fastest a blow sends a piece flying (m/s).
constexpr float k_max_push = 15.0f;
// A piece so big (the cube root of its volume, m) goes without a body once max_awake are awake;
// smaller and bigger ones by their size, a chip at k_chip_share of it, the biggest at k_big_share.
constexpr float k_big = 0.5f;
constexpr float k_lies_solid = 0.2f;    // m across: smaller, a kept piece is no obstacle
constexpr float k_lies_far = 500.0f;    // m from its placement
constexpr float k_lies_moved = 0.1f;    // m/s: struck so that it would go faster, what lies is loose again
constexpr usize k_hold_panes = 16;      // windows an update whose glass is looked at again
constexpr float k_lies_round = 0.3f;    // m round the blow
constexpr float k_chip_share = 0.125f;
constexpr float k_big_share = 2.0f;
// Rubble: thrown so far at most; taking up more room than its own (heaped any way up); no steeper than
// so much a metre; one piece spread over so many metres of ground each way at most.
constexpr float k_most_throw = 10.0f;
// What lies is looked over for what lies on nothing so long after anything last moved (steps), by so big squares
// of ground (m); so many pieces an update, and so many asked what they touch.
constexpr u64 k_look_every = 120;
constexpr double k_look_square = 2.0;
constexpr usize k_look_pieces = 1000;
constexpr usize k_look_asks = 64;
// Rubble whose floor went: so many rays an update looking what is under it now, and so many updates waited for
// a building that is being made again.
constexpr usize k_perch_rays = 1024;
constexpr u32 k_perch_waits = 60;
constexpr double k_perch_heap = 1.0; // m: a chip of a save lies on a building no further under it
constexpr double k_ground_seen = 4.0; // m: past the rays a blow may cast, the ground is looked for once in so much of it
constexpr float k_heaped = 1.6f;
constexpr float k_steep = 0.7f;
constexpr i64 k_heap_reach = 3;
constexpr float k_gravity = 9.81f;
// How fast a piece shot out (strike) is sent the way the shots went (m/s).
constexpr float k_bullet_push = 1.5f;

// A loose piece on end (tip): so tall at least (m), leaning no more than this (the cosine of its thin
// side from upright), no faster than this (m/s) already, pushed so fast at its middle, so many times.
constexpr float k_tip_tall = 0.8f;
constexpr float k_tip_lean = 0.3f;
constexpr float k_tip_still = 0.5f;
constexpr float k_tip_push = 1.5f;
constexpr u8 k_most_tips = 1;

// The force that crushes a piece squeezed from two sides: so many newtons for each N s of its
// strength and each metre between them (a wooden pole 25 cm thick: 30 kN).
constexpr float k_crush = 80.0f;
constexpr float k_least_across = 0.02f;

// What it breaks as: see-through is glass, whatever it is called.
world::Surface stuff_of(const world::Material& m) { return m.glass ? world::Surface::glass : m.surface; }

// How far the cracks of what shatters run from a piece just knocked out (metres, by a blow as hard as
// a bullet's; by the square root of a harder one's push).
float shatter_reach(world::Surface surface) {
    switch (surface) {
    case world::Surface::glass: return 0.36f;
    case world::Surface::plaster:
    case world::Surface::drywall: return 0.12f;
    default: return 0.0f;
    }
}


// A box turned any way.
struct TurnedBox {
    Vec3 middle{}, half{};
    Quat turn{};
};

// Whether two boxes come within `slack` of each other (no axis parts them by more).
bool boxes_meet(const TurnedBox& a, const TurnedBox& b, float slack) {
    const Vec3 to = b.middle - a.middle;
    const std::array<Vec3, 3> x{rotate(a.turn, {1.0f, 0.0f, 0.0f}), rotate(a.turn, {0.0f, 1.0f, 0.0f}), rotate(a.turn, {0.0f, 0.0f, 1.0f})};
    const std::array<Vec3, 3> y{rotate(b.turn, {1.0f, 0.0f, 0.0f}), rotate(b.turn, {0.0f, 1.0f, 0.0f}), rotate(b.turn, {0.0f, 0.0f, 1.0f})};
    const auto parts = [&](const Vec3& axis) {
        const float ra = a.half.x * std::abs(dot(axis, x[0])) + a.half.y * std::abs(dot(axis, x[1])) + a.half.z * std::abs(dot(axis, x[2]));
        const float rb = b.half.x * std::abs(dot(axis, y[0])) + b.half.y * std::abs(dot(axis, y[1])) + b.half.z * std::abs(dot(axis, y[2]));
        return std::abs(dot(axis, to)) > ra + rb + slack;
    };
    for (usize i = 0; i < 3; ++i) {
        if (parts(x[i]) || parts(y[i])) return false;
    }
    for (const Vec3& i : x) {
        for (const Vec3& j : y) {
            const Vec3 axis = cross(i, j);
            const float l = length(axis);
            if (l > 1.0e-3f && parts(axis * (1.0f / l))) return false; // (else along each other: tried above)
        }
    }
    return true;
}

} // namespace

// A kit's joints as they are weighed: where two pieces cut from one thing lie against each other, by the
// hulls they are solid as. Their bounds (StressBond as Broken makes it) meet otherwise: a slanted piece's
// reach over its neighbours, or past them by a sliver, and a wall weighed so gave for one piece out.
// Worked out once by the first to need it, on a worker.
struct Seams {
    mutable std::vector<std::vector<Vec3>> hulls; // in the kit's frame (let go once measured)
    std::vector<u32> first;               // by piece, its first of `hulls`; one more at the end
    std::vector<float> across;            // by piece, corner to corner of its bounds (m)
    std::vector<StressBond> bounds;       // (and what a piece that is no hull keeps)

    struct Real {
        std::vector<StressBond> bonds; // by bond, as `bounds`
        std::vector<u8> apart;         // by bond: k_parted where the two do not meet
        std::vector<float> far;        // and how far from each other (m; 0 where they do)
    };
    const Real& real() const {
        std::call_once(m_once, [&] { measure(); });
        return m_real;
    }

private:
    void measure() const;
    mutable std::once_flag m_once;
    mutable Real m_real;
};

// An edge or a corner that meets is no joint: it is as long as a share of the smaller piece's reach, and as
// wide as that or a share of the thinner one's thickness.
constexpr float k_least_seam = 0.01f;
constexpr float k_least_seam_thin = 0.25f;
// Of what hangs together by its bounds alone: joints so much farther than the nearest hold too (m, and a share of it).
constexpr float k_gap_slack = 0.01f;
constexpr float k_gap_share = 0.5f;

void Seams::measure() const {
    m_real.bonds = bounds;
    m_real.apart.assign(bounds.size(), 0);
    m_real.far.assign(bounds.size(), 0.0f);
    std::vector<HullFaces> faces;
    std::vector<std::pair<Vec3, Vec3>> reach;
    faces.reserve(hulls.size());
    reach.reserve(hulls.size());
    for (const std::vector<Vec3>& h : hulls) {
        faces.push_back(hull_faces(h));
        Vec3 lo = h.front(), hi = h.front();
        for (const Vec3& p : h) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        reach.push_back({lo, hi});
    }
    for (u32 k = 0; k < bounds.size(); ++k) {
        StressBond& bond = m_real.bonds[k];
        if (bond.a >= across.size() || bond.b >= across.size()) continue;
        if (first[bond.a] == first[bond.a + 1] || first[bond.b] == first[bond.b + 1]) continue; // (a cube, a ball: by its bounds)
        // (Square pieces edge to edge: their bounds say so too, and the little that holds. Cubes do so.)
        float thin = std::numeric_limits<float>::max();
        for (const u32 piece : {bond.a, bond.b}) {
            for (u32 i = first[piece]; i < first[piece + 1]; ++i) {
                if (!faces[i].normals.empty()) thin = std::min(thin, faces[i].thin);
            }
        }
        const float least = k_least_seam * std::min(across[bond.a], across[bond.b]);
        const float least_area = least * std::min(least, k_least_seam_thin * thin);
        if (!(bond.size[(bond.axis + 1u) % 3u] * bond.size[(bond.axis + 2u) % 3u] > least_area)) continue;
        std::vector<HullContact> met;
        std::array<float, 3> area{};
        bool known = true;
        for (u32 i = first[bond.a]; i < first[bond.a + 1]; ++i) {
            for (u32 j = first[bond.b]; j < first[bond.b + 1]; ++j) {
                const auto &[alo, ahi] = reach[i];
                const auto &[blo, bhi] = reach[j];
                const float gap = std::max({alo.x - bhi.x, blo.x - ahi.x, alo.y - bhi.y, blo.y - ahi.y, alo.z - bhi.z, blo.z - ahi.z});
                if (gap > k_touching) continue;
                if (faces[i].normals.empty() || faces[j].normals.empty()) {
                    known = false;
                    continue;
                }
                const HullContact c = hull_contact(faces[i], faces[j], k_touching);
                if (c.apart > k_touching || !(c.area > 0.0f)) continue;
                met.push_back(c);
                area[c.axis] += c.area;
            }
        }
        if (!known) continue; // (a flat hull: by its bounds)
        const float all = area[0] + area[1] + area[2];
        if (!(all > least_area)) {
            m_real.apart[k] = k_parted;
            float nearest = std::numeric_limits<float>::max();
            for (u32 i = first[bond.a]; i < first[bond.a + 1]; ++i) {
                for (u32 j = first[bond.b]; j < first[bond.b + 1]; ++j) nearest = std::min(nearest, hull_contact(faces[i], faces[j], nearest).apart);
            }
            m_real.far[k] = std::max(nearest, 0.0f);
            continue;
        }
        // (Hulls of one piece meet the other's side by side: one patch, through it the way most of it goes.)
        const u8 axis = area[0] >= area[1] && area[0] >= area[2] ? u8{0} : area[1] >= area[2] ? u8{1} : u8{2};
        const u32 t1 = (axis + 1u) % 3u, t2 = (axis + 2u) % 3u;
        const auto of = [](const Vec3& p, u32 n) { return n == 0 ? p.x : n == 1 ? p.y : p.z; };
        Vec3 at{};
        float lo1 = std::numeric_limits<float>::max(), hi1 = -lo1, lo2 = lo1, hi2 = -lo1, sum = 0.0f;
        for (const HullContact& c : met) {
            at = at + c.at * (c.area / all);
            if (c.axis != axis) continue;
            sum += c.area;
            lo1 = std::min(lo1, of(c.at, t1) - c.wide[0] * 0.5f);
            hi1 = std::max(hi1, of(c.at, t1) + c.wide[0] * 0.5f);
            lo2 = std::min(lo2, of(c.at, t2) - c.wide[1] * 0.5f);
            hi2 = std::max(hi2, of(c.at, t2) + c.wide[1] * 0.5f);
        }
        const float less = std::sqrt(std::min(1.0f, sum / std::max((hi1 - lo1) * (hi2 - lo2), 1.0e-12f)));
        bond.at = at;
        bond.axis = axis;
        bond.size[axis] = 0.0f;
        bond.size[t1] = (hi1 - lo1) * less;
        bond.size[t2] = (hi2 - lo2) * less;
    }
    hulls = {};
}

// A breakable kit's pieces as the stress solver sees them (engine/sim/stress.h), at one placement
// size: shared by every placement of it.
struct ScenePhysics::Frame {
    std::vector<StressBlock> blocks; // by piece
    std::vector<StressBond> bonds;
    // Whose seams those are, and how it is turned here (a building joined out of several kits: each its own);
    // by bond, which of those and which bond there (k_by_bounds: of two kits, as `bonds` has it).
    struct Of {
        std::shared_ptr<const Seams> seams;
        Vec3 at{};
        Quat turned{};
    };
    static constexpr u32 k_by_bounds = ~0u;
    std::vector<Of> of;
    std::vector<std::pair<u32, u32>> seam_of;
    void take_from(const Frame& other) {
        blocks = other.blocks;
        bonds = other.bonds;
        of = other.of;
        seam_of = other.seam_of;
    }
    // `bonds` as they are weighed (Seams). On a worker.
    const Seams::Real& real() const {
        std::call_once(m_real_once, [&] {
            m_real.bonds = bonds;
            m_real.apart.assign(bonds.size(), 0);
            m_real.far.assign(bonds.size(), 0.0f);
            for (usize k = 0; k < bonds.size() && k < seam_of.size(); ++k) {
                if (seam_of[k].first >= of.size()) continue;
                const Of& o = of[seam_of[k].first];
                const Seams::Real& its = o.seams->real();
                const u32 n = seam_of[k].second;
                if (n >= its.bonds.size()) continue;
                const StressBond& own = its.bonds[n];
                StressBond& here = m_real.bonds[k];
                m_real.apart[k] = its.apart[n];
                m_real.far[k] = its.far[n];
                here.at = o.at + rotate(o.turned, own.at);
                // (Turned about anything but a quarter: each way to the axis it is nearest.)
                std::array<std::array<float, 3>, 3> to{};
                for (u32 i = 0; i < 3; ++i) {
                    const Vec3 w = rotate(o.turned, {i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f});
                    to[i] = {std::fabs(w.x), std::fabs(w.y), std::fabs(w.z)};
                }
                std::array<bool, 3> had{}, used{};
                for (u32 round = 0; round < 3; ++round) {
                    u32 from = 3, onto = 3;
                    for (u32 i = 0; i < 3; ++i) {
                        for (u32 j = 0; j < 3; ++j) {
                            if (!had[i] && !used[j] && (from == 3 || to[i][j] > to[from][onto])) {
                                from = i;
                                onto = j;
                            }
                        }
                    }
                    had[from] = used[onto] = true;
                    here.size[onto] = own.size[from];
                    if (own.axis == from) here.axis = static_cast<u8>(onto);
                }
            }
            keep_whole();
        });
        return m_real;
    }
    std::vector<float> holds; // by bond, times what it takes (a building joined out of several kits: each its own; empty: 1)
    // What each bond takes, from what it carries in the whole thing standing upright: worked out
    // by the first to need it (on a worker).
    const std::vector<float>& capacity(float hold) const {
        std::call_once(m_once, [&] {
            StressSolver whole(blocks, real().bonds);
            const StressSolver::Result r = whole.solve({}, real().apart);
            if (r.settled()) m_capacity = taking(r.bonds, hold);
        });
        return m_capacity;
    }
    // How far out each block may hang (stress.h), from how it stands whole and upright.
    const std::vector<float>& may_hang(float hold) const {
        std::call_once(m_hangs_once, [&] { m_hangs = sim::may_hang(blocks, real().bonds, overhang(blocks, real().bonds, {}, real().apart), hold, holds); });
        return m_hangs;
    }
    // Likewise, from what they carry (0: never gives).
    std::vector<float> taking(std::span<const BondStress> intact, float hold) const {
        std::vector<float> out = bond_capacity(real().bonds, intact, hold);
        for (usize k = 0; k < holds.size() && k < out.size(); ++k) out[k] *= holds[k];
        return out;
    }

private:
    // What hangs together by its bounds alone (a file cut with gaps, hulls a little short of each other)
    // keeps the nearest of those: nothing whole comes apart for being measured.
    void keep_whole() const {
        std::vector<std::pair<float, u32>> parted; // how far, which
        for (u32 k = 0; k < bonds.size(); ++k) {
            if (m_real.apart[k] != 0) parted.push_back({m_real.far[k], k});
        }
        if (parted.empty()) return;
        std::vector<u32> group(blocks.size());
        for (u32 i = 0; i < group.size(); ++i) group[i] = i;
        const auto root = [&](u32 i) {
            while (group[i] != i) i = group[i] = group[group[i]];
            return i;
        };
        for (usize k = 0; k < bonds.size(); ++k) {
            if (m_real.apart[k] == 0) group[root(bonds[k].a)] = root(bonds[k].b);
        }
        u32 ground = ~0u; // (each that stands on it holds itself)
        for (u32 i = 0; i < blocks.size(); ++i) {
            if (!blocks[i].fixed) continue;
            if (ground == ~0u) ground = i;
            group[root(i)] = root(ground);
        }
        std::sort(parted.begin(), parted.end());
        std::vector<u32> was(group.size());
        for (u32 i = 0; i < was.size(); ++i) was[i] = root(i);
        std::vector<float> nearest(group.size(), -1.0f); // by group, as they were (each bond in turn, nearest first)
        for (const auto& [far, k] : parted) {
            const u32 a = was[bonds[k].a], b = was[bonds[k].b];
            if (a == b) continue;
            bool holds_it = false;
            for (const u32 g : {a, b}) {
                if (nearest[g] < 0.0f) nearest[g] = far;
                // (What stands on the ground needs no other.)
                if (ground != ~0u && g == was[ground]) continue;
                holds_it = holds_it || far <= nearest[g] + std::max(k_gap_slack, k_gap_share * nearest[g]);
            }
            const u32 x = root(a), y = root(b);
            if (!holds_it && x == y) continue;
            group[x] = y;
            m_real.apart[k] = 0;
        }
    }

    mutable std::once_flag m_real_once;
    mutable Seams::Real m_real;
    mutable std::once_flag m_once;
    mutable std::vector<float> m_capacity; // empty: not to be had
    mutable std::once_flag m_hangs_once;
    mutable std::vector<float> m_hangs;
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
        std::vector<u32> parted; // bonds of bounds alone (Seams) that something loose by now hung by: nothing holds there
        std::vector<u32> lets;  // bonds given before, where what hung out too far is let go now: no steel holds there either
        usize let_go = ~usize{0}; // and from this one on, those of what hung out too far: no steel holds it (k_let_go)
        std::shared_ptr<const Broken> of; // what was weighed
        bool far = false; // something carried k_give_at_once times what it takes
        std::atomic<bool> done{false};
    };
    std::shared_ptr<Job> job;
    bool quick = false; // the last answer was far overloaded: this one is taken sooner (k_give_passes)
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
        bool kept = false;       // loose as the scene's kept damage says (a part of `lies`, or no body)
        bool rests = false;      // of rubble: given up its body where it lay (retire_still), so a part of `lies`
        bool split = false;      // loose as its children (cut from it): drawn no more, no body
        std::vector<u32> children; // the pieces cut from it (world::KitPiece::parent)
        bool away = false;       // of a placement gone from its joined building: no body, nor will it fall
        bool lying() const { return (kept || rests) && !split; }
    };
    std::vector<Piece> pieces;
    std::vector<float> bends; // by piece, its own kit's Kit::bend (a joined building; empty: the kit's)
    float bend_of(const world::Kit& kit, u32 piece) const { return piece < bends.size() ? bends[piece] : kit.bend; }
    std::shared_ptr<const Frame> frame;
    std::vector<u8> cut; // bonds given way, by bond (empty: none); k_let_go: and nothing hangs by it
    static constexpr u8 k_let_go = k_parted;
    std::vector<u32> standing_parts; // the standing body's parts: which piece each is
    BodyId lies = k_no_body;         // the kept and resting pieces', till something touches them (ScenePhysics::lay_kept)
    std::vector<u32> lying_parts;    // its parts, likewise
    DVec3 lies_lo{1.0, 1.0, 1.0}, lies_hi{}; // round all that lies (nothing: the wrong way round)
    std::vector<std::vector<PreparedShape>> lying_hulls; // by piece, of those hull_shapes has none ready of (made once)
    float lowest = 0.0f;             // the lowest piece's bottom in the placement's frame
    float reach = 0.0f;              // the farthest any piece's bounds reach from the placement's origin
    // Over each piece, its bounds' centre's distance plus half their diagonal: at scale 1, times a
    // placement's largest scale it bounds how far that placement reaches (rotated pieces and
    // uneven scales included; a metre more covers a plane's fixed thickness).
    float reach_bound = 0.0f;

    // The pieces of `kit` placed at `at`: their bounds, which touch, which stand on the ground.
    // `of`: the placements it is joined out of, in piece order, when it is. Two pieces of one touch as they
    // do in it alone, and weigh the same, however it is turned here; those of two, by their boxes as turned.
    struct Own {
        u32 from = 0;
        std::shared_ptr<const Broken> alone; // (or with some of it loose)
        world::Transform at;
        TurnedBox box(u32 piece) const {
            const Piece& p = alone->pieces[piece];
            const Vec3 to = rotate(at.rotation, (p.lo + p.hi) * 0.5f);
            return {{static_cast<float>(at.position.x) + to.x, static_cast<float>(at.position.y) + to.y, static_cast<float>(at.position.z) + to.z},
                    (p.hi - p.lo) * 0.5f,
                    at.rotation};
        }
    };
    Broken() = default;
    Broken(const world::Kit& kit, const world::Transform& at, std::span<const Own> of = {}) {
        pieces.resize(kit.pieces.size());
        std::vector<u32> owner(of.empty() ? 0 : pieces.size());
        for (u32 n = 0; n < of.size(); ++n) {
            std::fill_n(owner.begin() + of[n].from, of[n].alone->pieces.size(), n);
        }
        float bottom = std::numeric_limits<float>::max();
        std::vector<Part> scratch;
        const auto seams = of.empty() ? std::make_shared<Seams>() : nullptr;
        if (seams != nullptr) seams->first.assign(kit.pieces.size() + 1, 0);
        for (usize i = 0; i < kit.pieces.size(); ++i) {
            const world::KitPiece& p = kit.pieces[i];
            scratch.clear();
            if (seams != nullptr) seams->first[i + 1] = seams->first[i];
            const Vec3 offset{static_cast<float>(p.transform.position.x) * at.scale.x,
                              static_cast<float>(p.transform.position.y) * at.scale.y,
                              static_cast<float>(p.transform.position.z) * at.scale.z};
            if (p.parent != world::k_no_parent && p.parent < kit.pieces.size()) pieces[p.parent].children.push_back(static_cast<u32>(i));
            Piece& piece = pieces[i];
            if (!of.empty()) { // (measured already: thousands of hulls are not made again to join them)
                const Own& one = of[owner[i]];
                const Piece& was = one.alone->pieces[i - one.from];
                if (!(was.volume > 0.0f)) continue; // (none that collides)
                const TurnedBox box = one.box(static_cast<u32>(i) - one.from);
                const Vec3 half = abs3(rotate(box.turn, {box.half.x, 0.0f, 0.0f})) + abs3(rotate(box.turn, {0.0f, box.half.y, 0.0f})) + abs3(rotate(box.turn, {0.0f, 0.0f, box.half.z}));
                piece.lo = box.middle - half;
                piece.hi = box.middle + half;
                piece.volume = was.volume;
                piece.collides = was.collides;
                if (piece.collides) bottom = std::min(bottom, piece.lo.y);
                continue;
            }
            if (add_piece_parts(p, mul3(p.transform.scale, at.scale), offset, p.transform.rotation, scratch) == 0) continue;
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
            for (Part& part : scratch) {
                auto* hull = std::get_if<ConvexShape>(&part.shape);
                if (hull == nullptr || hull->points.empty()) continue;
                for (Vec3& q : hull->points) q = part.offset + rotate(part.rotation, q);
                seams->hulls.push_back(std::move(hull->points));
                ++seams->first[i + 1];
            }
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
        for (const Own& one : of) {
            // (Its own are one kit's, turned by nothing.)
            const std::vector<Frame::Of>& its = one.alone->frame->of;
            const Vec3 to{static_cast<float>(one.at.position.x), static_cast<float>(one.at.position.y), static_cast<float>(one.at.position.z)};
            made->of.push_back({its.empty() ? nullptr : its.front().seams, to, one.at.rotation});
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
                std::pair<u32, u32> seam{Frame::k_by_bounds, 0u};
                if (!of.empty()) {
                    const Own &x = of[owner[order[oi]]], &y = of[owner[order[oj]]];
                    if (&x == &y) {
                        const auto& its = x.alone->pieces[order[oi] - x.from].touching;
                        const auto to = std::lower_bound(its.begin(), its.end(), std::pair<u32, u32>{order[oj] - x.from, 0u});
                        if (to == its.end() || to->first != order[oj] - x.from) continue;
                        if (made->of[owner[order[oi]]].seams != nullptr) seam = {owner[order[oi]], to->second};
                    } else if (!boxes_meet(x.box(order[oi] - x.from), y.box(order[oj] - y.from), k_touching)) {
                        continue;
                    }
                }
                const u32 k = static_cast<u32>(made->bonds.size());
                made->bonds.push_back(bond_between(order[oi], order[oj], a, b, kit));
                made->seam_of.push_back(of.empty() ? std::pair<u32, u32>{0u, k} : seam);
                pieces[order[oi]].touching.push_back({order[oj], k});
                pieces[order[oj]].touching.push_back({order[oi], k});
            }
        }
        // (In piece order, as the pairs were once found: the same walks.)
        for (Piece& p : pieces) std::sort(p.touching.begin(), p.touching.end());
        if (seams != nullptr) {
            seams->bounds = made->bonds;
            seams->across.resize(pieces.size());
            for (usize i = 0; i < pieces.size(); ++i) {
                seams->across[i] = length(pieces[i].hi - pieces[i].lo);
            }
            made->of.push_back({seams, {}, {}});
        }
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
    m_builder.wait(m_hull_builds);
    m_builder.wait(m_weighings);
    m_closing = true;
    clear();
}

bool ScenePhysics::clear(usize others) {
    std::vector<BodyId> gone;
    gone.reserve(m_entities.size() + m_tiles.size());
    for (const auto& [id, t] : m_entities) {
        if (t.body != k_no_body) gone.push_back(t.body);
        if (t.broken != nullptr && t.broken->lies != k_no_body) gone.push_back(t.broken->lies);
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
    m_flights.clear();
    m_flying = 0;
    m_perched.clear();
    m_unperched.clear();
    m_look = {};
    m_hold_again.clear();
    m_hold_panes.clear();
    m_firm.clear();
    m_blows.clear();
    m_heaps.clear();
    m_heaped.clear();
    m_piece_bodies.clear();
    m_knocked.clear();
    m_pushing.clear();
    m_told.clear();
    m_broken.clear();
    m_worn.clear();
    m_strains.clear();
    m_joined.clear();
    m_joined_kits.clear();
    m_joined_changed.clear();
    m_away.clear();
    m_moved.clear();
    m_joined_next = k_joined_id;
    m_blown_by.clear();
    m_near.clear();
    ++m_near_version;
    drop_bends();
    m_gave = 0;
    m_rubble = 0;
    m_kept = 0;
    m_laid = 0;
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
    m_mesh_users.clear();
    m_mesh_waits.clear();
    m_hull_waits.clear();
    m_waits_near.clear();
    m_waits_falls.clear();
    m_scene = 0;
    return whole;
}

void ScenePhysics::drop_pose(world::EntityId id) {
    m_moving.erase(id); // (drawn again where the scene puts it: into the voxel world)
    m_still.erase(id);
    if (m_poses.erase(id) != 0) m_redraw.push_back(id);
}

const world::Kit* ScenePhysics::find_kit(const std::string& name) const {
    if (!name.empty() && name.front() == k_joined_name) {
        const auto of = m_joined_kits.find(name);
        return of != m_joined_kits.end() ? &m_joined.at(of->second).kit : nullptr;
    }
    const std::string_view own = world::name_of_kit(name);
    for (const world::Kit& k : m_kits) {
        if (k.name != own) continue;
        if (own.size() == name.size()) return &k;
        for (const world::Kit& cut : k.other_cuts) {
            if (cut.name == name) return &cut;
        }
        return nullptr;
    }
    return nullptr;
}

void ScenePhysics::set_mesh_shapes(MeshShapes* shapes) {
    if (shapes == m_mesh_shapes) return;
    m_mesh_shapes = shapes;
    for (auto& [id, t] : m_entities) {
        const world::Kit* kit = t.look.shape == world::Shape::kit ? find_kit(t.look.kit) : nullptr;
        if (t.look.shape != world::Shape::mesh && kit == nullptr) continue;
        t.remake = true;
        if (m_queued.insert(id).second) m_queue.push_back(id);
    }
}

void ScenePhysics::add_mesh(world::EntityId id, const std::string& mesh, world::Collision collision, const Vec3& scale,
                            const Vec3& offset, const Quat& rotation, bool moves, BodyDesc& d) {
    if (m_mesh_shapes == nullptr || mesh.empty()) return;
    m_mesh_users[mesh].insert(id);
    const MeshShapes::Found found = m_mesh_shapes->find(mesh, collision, moves);
    if (found.is == MeshShapes::Found::Is::none) return;
    if (found.is == MeshShapes::Found::Is::waiting) {
        const Vec3 s = abs3(scale);
        const double size = found.guessed ? 1.0 : static_cast<double>(std::max({s.x, s.y, s.z}));
        const double reach = static_cast<double>(length(offset)) + static_cast<double>(found.reach) * size;
        if (const auto t = m_entities.find(id); t != m_entities.end()) t->second.mesh_waits = true;
        if (d.motion == Motion::dynamic) return; // (it falls when it is there)
        MeshWait w{d.position, reach, found.guessed};
        if (const auto before = m_mesh_waits.find(id); before != m_mesh_waits.end()) {
            w.reach = std::max(w.reach, before->second.reach);
            w.guessed = w.guessed || before->second.guessed;
        }
        put_wait(id, w);
        return;
    }
    PreparedShape shape = scale == Vec3{1.0f, 1.0f, 1.0f} ? found.shape : m_physics.scaled(found.shape, scale);
    if (shape.valid()) d.parts.push_back({BoxShape{}, offset, rotation, std::move(shape)});
}

void ScenePhysics::put_wait(world::EntityId id, const MeshWait& wait) {
    m_mesh_waits[id] = wait;
    m_waits_near.put(id, wait.at, wait.reach + k_mesh_near);
    m_waits_falls.put(id, wait.at, (wait.guessed ? std::max(wait.reach, k_mesh_unknown) : wait.reach) + k_mesh_near);
}

void ScenePhysics::drop_wait(world::EntityId id) {
    if (m_mesh_waits.erase(id) == 0) return;
    m_waits_near.drop(id);
    m_waits_falls.drop(id);
}

void ScenePhysics::move_wait(world::EntityId id, const DVec3& at) {
    if (m_mesh_waits.empty()) return;
    const auto it = m_mesh_waits.find(id);
    if (it == m_mesh_waits.end() || it->second.at == at) return;
    it->second.at = at;
    put_wait(id, MeshWait{it->second});
}

bool ScenePhysics::mesh_on_its_way(const world::Entity& e, const world::Kit* kit, bool moves) {
    if (m_mesh_shapes == nullptr || e.body == world::BodyKind::none) return false;
    bool waits = false;
    MeshWait wait{e.transform.position};
    const auto ask = [&](const std::string& mesh, world::Collision collision, bool falls, double offset, const Vec3& scale) {
        if (mesh.empty()) return;
        m_mesh_users[mesh].insert(e.id);
        const MeshShapes::Found found = m_mesh_shapes->find(mesh, collision, falls);
        if (found.is != MeshShapes::Found::Is::waiting) return;
        waits = true;
        const auto largest = [](const Vec3& v) { return static_cast<double>(std::max({std::fabs(v.x), std::fabs(v.y), std::fabs(v.z)})); };
        const double size = found.guessed ? 1.0 : largest(e.transform.scale) * largest(scale);
        wait.reach = std::max(wait.reach, offset * largest(e.transform.scale) + static_cast<double>(found.reach) * size);
        wait.guessed = wait.guessed || found.guessed;
    };
    if (e.shape == world::Shape::mesh) {
        ask(e.mesh, e.collision, moves || e.body == world::BodyKind::dynamic, 0.0, {1.0f, 1.0f, 1.0f});
    } else if (e.shape == world::Shape::kit && kit != nullptr && !kit->breakable) {
        for (const world::KitPiece& p : kit->pieces) {
            if (p.shape == world::Shape::mesh && p.hull.empty() && stands_whole(p)) {
                const DVec3& at = p.transform.position;
                ask(p.mesh, world::Collision::automatic, false, std::sqrt(at.x * at.x + at.y * at.y + at.z * at.z), p.transform.scale);
            }
        }
    }
    // What it will be may reach further than what it is: that ground is waited for. (Driven now, or its file
    // read again: it stands where it stood.)
    const auto it = m_entities.find(e.id);
    const bool other = it == m_entities.end() || it->second.look.shape != e.shape || it->second.look.mesh != e.mesh || e.shape == world::Shape::kit ||
                       !(it->second.look.transform.scale == e.transform.scale);
    // (A kit always stands.)
    if (waits && other && (moves || e.shape == world::Shape::kit || e.body != world::BodyKind::dynamic)) put_wait(e.id, wait);
    else drop_wait(e.id);
    return waits;
}

void ScenePhysics::forget_meshes(world::EntityId id, const world::Entity& look) {
    const auto forget = [&](const std::string& mesh) {
        const auto it = m_mesh_users.find(mesh);
        if (it == m_mesh_users.end()) return;
        it->second.erase(id);
        if (it->second.empty()) m_mesh_users.erase(it);
    };
    if (look.shape == world::Shape::mesh) forget(look.mesh);
    if (look.shape != world::Shape::kit) return;
    if (const world::Kit* kit = find_kit(look.kit); kit != nullptr && !kit->breakable) {
        for (const world::KitPiece& p : kit->pieces) {
            if (p.shape == world::Shape::mesh) forget(p.mesh);
        }
    }
}

bool ScenePhysics::follow_meshes(const world::Scene& scene, bool wait) {
    if (m_mesh_shapes == nullptr) return false;
    m_mesh_changed.clear();
    m_mesh_shapes->take_changed(m_mesh_changed, wait);
    for (const std::string& mesh : m_mesh_changed) {
        const auto of = m_mesh_users.find(mesh);
        if (of == m_mesh_users.end()) continue;
        const std::unordered_set<world::EntityId> users = std::move(of->second); // (put down again as they are made)
        m_mesh_users.erase(of);
        for (const world::EntityId id : users) {
            const auto it = m_entities.find(id);
            if (it == m_entities.end()) continue;
            // (Another mesh since: its own word comes. As the scene has it: one whose shape is awaited looks as it did.)
            const world::Entity* e = scene.find(id);
            if (e == nullptr || (e->shape == world::Shape::mesh ? e->mesh != mesh : e->shape != world::Shape::kit)) continue;
            it->second.remake = true;
            enqueue(scene, id);
        }
    }
    return !m_mesh_changed.empty();
}

const world::Kit* ScenePhysics::kit_for(const world::Entity& e) const {
    const world::Kit* kit = e.shape == world::Shape::kit ? find_kit(e.kit) : nullptr;
    return kit != nullptr ? &world::cut_for(*kit, e.id) : nullptr;
}

BodyDesc ScenePhysics::entity_body(const world::Kit* kit, const world::Entity& e, bool moves) {
    BodyDesc d;
    if (e.body == world::BodyKind::none) return d;
    d.position = e.transform.position;
    d.rotation = e.transform.rotation;
    d.user = e.id;
    if (e.shape == world::Shape::kit) {
        if (kit == nullptr) return d;
        const Vec3& ps = e.transform.scale;
        // Its hull pieces' shapes made ahead, off this thread: a town's second house of a kind takes the first one's.
        const std::shared_ptr<HullShapes> hulls = hull_shapes(*kit, ps);
        const bool ready = hulls != nullptr && hulls->done.load(std::memory_order_acquire);
        for (u32 i = 0; i < kit->pieces.size(); ++i) {
            const world::KitPiece& p = kit->pieces[i];
            if (!stands_whole(p)) continue;
            // As the renderer places a piece: its offset scaled by the kit's scale.
            const Vec3 offset{static_cast<float>(p.transform.position.x) * ps.x,
                              static_cast<float>(p.transform.position.y) * ps.y,
                              static_cast<float>(p.transform.position.z) * ps.z};
            if (ready && add_ready_parts(hulls->stands, i, offset, p.transform.rotation, d.parts) > 0) continue;
            if (p.shape == world::Shape::mesh && !kit->breakable && p.hull.empty()) { // (none of its own: the mesh's)
                add_mesh(e.id, p.mesh, world::Collision::automatic, mul3(p.transform.scale, ps), offset, p.transform.rotation, false, d);
                continue;
            }
            add_piece_parts(p, mul3(p.transform.scale, ps), offset, p.transform.rotation, d.parts);
        }
        d.motion = Motion::fixed; // a kit never falls whole: a breakable one breaks
        d.report_parts = kit->breakable; // which piece a blow strikes
        return d;
    }
    if (e.shape == world::Shape::mesh) {
        if (e.body == world::BodyKind::dynamic && !moves) d.motion = Motion::dynamic;
        add_mesh(e.id, e.mesh, e.collision, e.transform.scale, {}, {}, moves || e.body == world::BodyKind::dynamic, d);
    } else {
        add_part(e.shape, e.transform.scale, {}, {}, d.parts);
    }
    if (e.body == world::BodyKind::dynamic) {
        d.motion = Motion::dynamic;
        d.mass = e.mass;
    }
    return d;
}

void ScenePhysics::enqueue(const world::Scene& scene, world::EntityId id) {
    // Moved by an edit: drawn where it was put now, though its body may wait.
    if (m_poses.count(id) != 0) {
        const world::Entity* e = scene.find_here(id);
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
    const world::Entity* e = scene.find_here(id);
    const auto it = m_entities.find(id);
    const bool dynamic = (e != nullptr && e->body == world::BodyKind::dynamic && e->shape != world::Shape::kit) ||
                         (it != m_entities.end() && it->second.dynamic);
    if (dynamic) {
        if (m_hull_waits.erase(id) != 0) drop_wait(id); // (no kit any more: what it waits for from now on is its own)
        if (!m_driven.contains(id)) drop_wait(id); // (it stood there: it must not wait for itself)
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
    if (is_joined(id)) return 0;
    m_edited.erase(id);
    const world::Entity* e = scene.find_here(id);
    const world::KeptKit* kept = e != nullptr ? kept_of(scene, *e) : nullptr;
    u32 others = 0; // (its building's, made again with it)
    if (const auto joined = m_entities.find(id); joined != m_entities.end() && joined->second.in != 0) {
        const Tracked& t = joined->second;
        const bool there = e != nullptr && same_body(t.look, *e) && t.look.transform.position == e->transform.position &&
                           t.look.transform.rotation == e->transform.rotation;
        const bool same = same_kept(t.kept, kept);
        if (there && !t.remake && same) return 1;
        if (t.remake || (there && !same)) { // (its kit changed, or what is kept of it: all of the building anew)
            for (const world::EntityId other : part(t.in, gone)) {
                if (other != id) others += sync_entity(scene, other, made, gone);
            }
        } else {
            leave(id, joined->second);
        }
    }
    if (e != nullptr && kept == nullptr && come_back(*e)) return others + 1;
    const auto it = m_entities.find(id);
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
        drop_wait(id);
        m_strains.erase(id);
        if (it != m_entities.end()) {
            forget_meshes(id, it->second.look);
            if (it->second.body != k_no_body) {
                gone.push_back(it->second.body);
                m_by_body.erase(it->second.body);
            }
            take_near(id, it->second);
            m_entities.erase(it);
        }
        m_moved.erase(id);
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
            if (const auto on = m_perched.find(t.body); on != m_perched.end()) { // (what lay on it does not go with it)
                m_unperched.insert(m_unperched.end(), on->second.begin(), on->second.end());
                m_perched.erase(on);
            }
            if (t.dynamic) m_physics.set_velocity(t.body, {}, {});
        }
        t.look.transform = e->transform;
        move_wait(id, e->transform.position);
        put_near(id, t);
        if (!t.cells.empty() && !m_joined.empty()) m_moved[id] = m_physics.stats().steps;
        // (A guest went with its ground, a dent under it: worn as it was.)
        if (!world::is_guest(id)) {
            t.wear.clear();
            m_worn.erase(id);
        }
        m_strains.erase(id); // (weighed whole, a giant pushing it where it was)
        drop_pose(id);
        return 1;
    }
    const world::Kit* kit = kit_for(*e);
    // Its mesh's shape on its way (it moves now, or collides in another way, or its file was read again):
    // it keeps the body it has till then, so what stands on it stands.
    // (Not one that falls and is to stand: it would go on falling.)
    if (it != m_entities.end() && it->second.body != k_no_body && it->second.broken == nullptr && it->second.in == 0 && kept == nullptr &&
        (!it->second.dynamic || e->body == world::BodyKind::dynamic) &&
        mesh_on_its_way(*e, kit, kit == nullptr && m_driven.contains(id))) {
        Tracked& t = it->second;
        t.remake = true;
        t.mesh_waits = true;
        if (stand_at(id, t, e->transform)) {
            // (Put where the scene has it now, at rest.)
        } else if (t.kinematic && !m_driven.contains(id) && !m_released.contains(id)) {
            // (Let go by what drove it: home, as the scene has it, whatever it still looks like.)
            m_physics.set_transform(t.body, e->transform.position, e->transform.rotation);
            m_physics.set_velocity(t.body, {}, {});
            (void)m_physics.rescale_kinematic(t.body, {1.0f, 1.0f, 1.0f});
        }
        return others + 1;
    }
    if (it != m_entities.end()) {
        forget_meshes(id, it->second.look);
        if (it->second.body != k_no_body) {
            gone.push_back(it->second.body);
            m_by_body.erase(it->second.body);
        }
    }
    drop_pose(id);
    Tracked& t = m_entities[id];
    take_near(id, t);
    t = Tracked{};
    m_worn.erase(id);
    m_strains.erase(id); // (an answer on its way is of what it was: its bonds are not these)
    t.look = *e;
    drop_wait(id); // (put down again if it still waits)
    if (kit != nullptr) t.look.kit = kit->name;
    // Kept damage: the pieces it says came down lie where it says (no
    // bodies), the rest stand as one body.
    // Driven (a cutscene's track): kinematic while it is, so it pushes and is not pushed. (Kits stay
    // fixed: their breaking goes by a fixed body.)
    const auto driven = kit == nullptr ? m_driven.find(id) : m_driven.end();
    const bool kinematic = driven != m_driven.end();
    BodyDesc desc = kept != nullptr && kit != nullptr ? make_kept(id, t, *kit, kept->pieces) : entity_body(kit, *e, kinematic);
    if (kinematic) {
        desc.motion = Motion::kinematic;
        // (Sent somewhere: made there, so what stands on it is not dropped home for a step.)
        if (driven->second.sent) {
            desc.position = driven->second.sent->position;
            desc.rotation = driven->second.sent->rotation;
            move_wait(id, desc.position);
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
    // A kit's pieces count each, standing and lying.
    const u32 cost = others + std::max<u32>(1, static_cast<u32>(desc.parts.size() + (t.broken != nullptr ? t.broken->lying_parts.size() : 0)));
    if (!desc.parts.empty()) {
        const bool dynamic = desc.motion == Motion::dynamic;
        made.push_back({id, std::move(desc), dynamic, kinematic});
    }
    return cost;
}

bool ScenePhysics::entities_waiting() const {
    return !m_queue.empty() || !m_dynamic_queue.empty() || m_scan_at < m_scan.size() || !m_hull_waits.empty();
}

bool ScenePhysics::grounds_waiting() const { return entities_waiting() || !m_tile_queued.empty() || !m_building.empty() || !m_mesh_waits.empty(); }

bool ScenePhysics::ground_waiting(const world::Terrain& terrain, const DVec3& at, bool falls) const {
    if ((falls ? m_waits_falls : m_waits_near).any(at)) return true;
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

std::shared_ptr<const ScenePhysics::HullShapes> ScenePhysics::hulls_on_their_way(const world::Scene& scene, const world::Entity& e) const {
    if (e.shape != world::Shape::kit || e.body == world::BodyKind::none || kept_of(scene, e) != nullptr) return nullptr;
    if (const auto it = m_entities.find(e.id); it != m_entities.end()) {
        const Tracked& t = it->second;
        // (One of a building is made with all of it, a broken one mended, at once.)
        if (t.in != 0 || t.broken != nullptr || (!t.remake && same_body(t.look, e))) return nullptr;
    }
    const world::Kit* const kit = kit_for(e);
    if (kit == nullptr) return nullptr;
    std::shared_ptr<const HullShapes> hulls = hull_shapes(*kit, e.transform.scale);
    return hulls != nullptr && !hulls->done.load(std::memory_order_acquire) ? hulls : nullptr;
}

void ScenePhysics::wait_for_hulls(const world::Entity& e, std::shared_ptr<const HullShapes> hulls) {
    m_hull_waits[e.id] = std::move(hulls);
    // Where it will stand: what walks or falls there waits, the rest of the world does not.
    double reach = 0.0;
    for (const world::KitPiece& p : kit_for(e)->pieces) {
        const DVec3& at = p.transform.position;
        float far = 0.5f * length(p.transform.scale);
        for (const Vec3& v : p.hull) far = std::max(far, length(mul3(v, p.transform.scale)));
        reach = std::max(reach, std::sqrt(at.x * at.x + at.y * at.y + at.z * at.z) + static_cast<double>(far));
    }
    const Vec3 s = abs3(e.transform.scale);
    put_wait(e.id, MeshWait{e.transform.position, reach * static_cast<double>(std::max({s.x, s.y, s.z}))});
    // (It keeps the body it has till then, where it is now.)
    if (const auto it = m_entities.find(e.id); it != m_entities.end() && it->second.body != k_no_body) stand_at(e.id, it->second, e.transform);
}

bool ScenePhysics::stand_at(world::EntityId id, Tracked& t, const world::Transform& at) {
    if (t.look.transform.position == at.position && t.look.transform.rotation == at.rotation) return false;
    m_physics.set_transform(t.body, at.position, at.rotation);
    if (t.dynamic) m_physics.set_velocity(t.body, {}, {});
    t.look.transform.position = at.position;
    t.look.transform.rotation = at.rotation;
    put_near(id, t);
    drop_pose(id);
    return true;
}

void ScenePhysics::sync_entities(const world::Scene& scene, u32 budget) {
    std::vector<Made> made;
    std::vector<BodyId> gone;
    // A new dynamic body waits for what it could land on: the fixed bodies
    // waiting, and the ground round it.
    const auto is_new_dynamic = [&](world::EntityId id, const world::Entity* e) {
        if (e == nullptr || e->body != world::BodyKind::dynamic || e->shape == world::Shape::kit || m_driven.contains(id)) return false;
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
    const bool all_now = budget == ~u32{0}; // (flush: none waits)
    if (!m_hull_waits.empty()) {
        std::vector<world::EntityId> ready;
        for (const auto& [waits, hulls] : m_hull_waits) {
            if (all_now || hulls->done.load(std::memory_order_acquire)) ready.push_back(waits);
        }
        std::sort(ready.begin(), ready.end());
        for (const world::EntityId r : ready) {
            if (m_queued.insert(r).second) m_queue.push_back(r);
        }
    }
    world::EntityId id = 0;
    while (fixed_budget > 0 && next_fixed(id)) {
        const world::Entity* e = scene.find_here(id);
        if (m_hull_waits.erase(id) != 0) drop_wait(id); // (put down again if it still waits)
        if (!all_now && m_settings.hulls_behind && e != nullptr) {
            if (std::shared_ptr<const HullShapes> hulls = hulls_on_their_way(scene, *e); hulls != nullptr) {
                wait_for_hulls(*e, std::move(hulls));
                --fixed_budget;
                continue;
            }
        }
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
        const world::Entity* e = scene.find_here(id);
        if (is_new_dynamic(id, e) && (fixed_waiting || ground_waiting(scene.terrain, e->transform.position, true))) {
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
            put_near(made[k].id, t);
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
    remake_joined();
    std::vector<world::EntityId> new_ids;
    for (const Made& m : made) {
        if (!m_moved.contains(m.id)) new_ids.push_back(m.id);
    }
    if (!m_moved.empty()) {
        const u64 now = m_physics.stats().steps;
        std::erase_if(m_moved, [&](const auto& m) {
            if (now < m.second + k_let_be) return false;
            new_ids.push_back(m.first);
            return true;
        });
    }
    std::sort(new_ids.begin(), new_ids.end());
    adopt(new_ids);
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
        ++m_kits_version;
        std::erase_if(m_whole, [](const auto& w) { return w.first.empty() || w.first.front() != k_joined_name; });
        // (Made of the kit's pieces alone: the other kits keep theirs, so a new house does not have a town's made
        // anew. Every cut of a kit goes with it, and one with no room for another size starts over.)
        std::erase_if(m_hulls, [&kits](const auto& h) {
            if (!h.first.empty() && h.first.front() == k_joined_name) return false;
            return h.second.size() >= k_whole_sizes || std::find(kits.begin(), kits.end(), world::name_of_kit(h.first)) != kits.end();
        });
        ++m_near_version; // (what may join)
        // One gone from its building whose kit is another now does not come back into it.
        std::erase_if(m_away, [&](const auto& a) {
            const std::vector<Joined::Member>& of = m_joined.at(a.second).members;
            const auto own = std::find_if(of.begin(), of.end(), [&a](const Joined::Member& m) { return m.id == a.first; });
            return own == of.end() || std::find(kits.begin(), kits.end(), world::name_of_kit(own->kit)) != kits.end();
        });
        for (auto& [id, j] : m_joined) take_strengths(id, j); // (read at each break, as one's by itself)
        for (auto& [id, t] : m_entities) {
            if (t.look.shape == world::Shape::kit && std::find(kits.begin(), kits.end(), world::name_of_kit(t.look.kit)) != kits.end()) {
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
        for (const auto& [id, guest] : scene.guests()) m_scan.push_back(id);
        m_scan_at = 0;
        for (const auto& [id, t] : m_entities) {
            if (!is_joined(id) && scene.find_here(id) == nullptr) enqueue(scene, id);
        }
        // Drawn where they were put until their bodies catch up.
        std::vector<world::EntityId> moved;
        for (const auto& [id, pose] : m_poses) moved.push_back(id);
        for (const world::EntityId id : moved) enqueue(scene, id);
    } else {
        for (const world::EntityId id : changed) enqueue(scene, id);
    }
    follow_meshes(scene, false);
    finish_tiles(false);
    sync_tiles(scene.terrain, m_settings.tiles_per_sync, m_settings.tile_removals_per_sync);
    sync_entities(scene, m_settings.entities_per_sync);
    show();
}

void ScenePhysics::flush(world::Scene& scene, std::span<const world::EntityId> changed, bool all) {
    sync(scene, changed, all);
    sync_tiles(scene.terrain, ~u32{0}, ~u32{0});
    finish_tiles(true);
    sync_entities(scene, ~u32{0});
    // Their shapes, asked for by now: waited for, and what waited on them, which may ask for its own.
    for (int k = 0; k < 8 && (follow_meshes(scene, true) || k == 0); ++k) sync_entities(scene, ~u32{0});
    show();
}

usize ScenePhysics::update_poses() {
    settle_poses(); // (first: what moves in this update counts from 0)
    rest_heaps();
    look_at_held();
    break_from_hits(); // the last step's blows
    settle_strains();  // and what gives under what it is left carrying
    if (!m_blows.empty() && m_physics.stats().steps != m_blown) { // a big blow going on
        m_blown = m_physics.stats().steps;
        new_rays();
        usize loosened = 0;
        for (usize left = m_blows.size(); left > 0 && 4 * loosened < m_settings.blow_pieces; --left) {
            const auto [id, blow] = m_blows.front();
            m_blows.pop_front();
            const auto it = m_entities.find(id);
            if (it != m_entities.end() && it->second.remake) m_blows.push_back({id, blow}); // (once it is made again)
            else loosened += blow_on(id, blow);
        }
    }
    mind_bends(); // (after all that breaks: what still hangs, from what is there now)
    fly_on();
    look_at_lying();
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
    moved += fly();
    show();
    return moved;
}

usize ScenePhysics::fly() {
    if (m_flights.empty()) return 0;
    const double now = static_cast<double>(m_physics.stats().steps) + m_physics.step_fraction();
    if (now == m_flown) return 0; // (paused)
    const double before = m_flown;
    m_flown = now;
    usize flown = 0;
    for (auto it = m_flights.begin(); it != m_flights.end();) {
        std::vector<Flight>& flights = it->second;
        const auto poses = m_piece_poses.find(it->first);
        if (poses == m_piece_poses.end()) {
            m_flying -= flights.size();
            it = m_flights.erase(it);
            continue;
        }
        // (Both in piece order: walked together.)
        auto pose = poses->second.begin();
        const auto of = m_entities.find(it->first);
        const world::Kit* kit = of != m_entities.end() ? find_kit(of->second.look.kit) : nullptr;
        for (const Flight& f : flights) {
            if (const double down = f.began + static_cast<double>(f.falls) / PhysicsWorld::k_step_seconds;
                before < down && down <= now && kit != nullptr && of->second.broken != nullptr && !of->second.remake && f.piece < of->second.broken->pieces.size()) {
                const float volume = of->second.broken->pieces[f.piece].volume;
                const world::KitPiece& p = kit->pieces[f.piece];
                tell_landed(it->first, f.piece, p, f.hop, {0.0f, 1.0f, 0.0f}, std::cbrt(volume),
                            std::max(volume, 1e-6f) * world::surface_density(p.material.surface) * k_gravity * f.falls);
            }
            pose = std::lower_bound(pose, poses->second.end(), f.piece, [](const PiecePose& p, u32 k) { return p.piece < k; });
            if (pose == poses->second.end()) break;
            if (pose->piece != f.piece) continue;
            pose->at = along(f, static_cast<float>((now - f.began) * PhysicsWorld::k_step_seconds));
            pose->still = 0;
            ++flown;
        }
        m_flying -= std::erase_if(flights, [now](const Flight& f) {
            return (now - f.began) * PhysicsWorld::k_step_seconds >= static_cast<double>(f.falls + f.hops);
        });
        m_settling.insert(it->first);
        m_redraw.push_back(it->first);
        it = flights.empty() ? m_flights.erase(it) : std::next(it);
    }
    return flown;
}

world::Transform ScenePhysics::along(const Flight& f, float seconds) {
    const float all = f.falls + f.hops;
    if (seconds >= all) return f.end;
    seconds = std::max(seconds, 0.0f);
    world::Transform out = f.end;
    out.rotation = normalize(quat_from_axis_angle(f.axis, f.turns * seconds / all) * f.turned);
    // Each leg: level at an even speed, falling as things fall (so it ends where the leg does).
    const auto leg = [](const DVec3& from, const DVec3& to, float t, float whole, float rise) {
        const double part = static_cast<double>(t / whole);
        DVec3 p = from + (to - from) * part;
        p.y += static_cast<double>(rise * t - 0.5f * k_gravity * t * t) - static_cast<double>(rise * whole - 0.5f * k_gravity * whole * whole) * part;
        return p;
    };
    DVec3 middle;
    if (seconds < f.falls) {
        middle = leg(f.from, f.hop, seconds, f.falls, f.rise);
    } else {
        middle = leg(f.hop, f.to, seconds - f.falls, f.hops, 0.5f * k_gravity * f.hops);
    }
    const Vec3 off = rotate(out.rotation, f.middle);
    out.position = middle - DVec3{off.x, off.y, off.z};
    return out;
}

bool ScenePhysics::worth_body(float across, usize awake) const {
    const float share = std::clamp(across / k_big, k_chip_share, k_big_share);
    return static_cast<float>(awake) < share * static_cast<float>(m_settings.max_awake);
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
    constexpr double k_creeps = 0.2;        // metres
    constexpr u8 k_rattles = 3;             // looks
    constexpr u8 k_stays = 16;              // looks
    constexpr double k_near_anchor = 0.25;  // metres
    constexpr double k_gone = 100.0;        // metres under its building's foot (before PhysicsWorld lets it lie: k_fall_under)
    static_assert(2.0 * k_gone <= PhysicsWorld::k_fall_under);
    constexpr usize k_few = 16;             // one in so many
    const u64 now = m_physics.stats().steps;
    if (m_piece_bodies.empty()) {
        m_rest_at = now; // (the looks go by when the first comes loose: the same collapse, the same looks)
        m_rest_points.clear();
        return;
    }
    if (now < m_rest_at + k_every && now >= m_rest_at) return;
    m_rest_at = now;
    struct Awake {
        world::EntityId entity;
        BodyId body;
        u8 how; // 0 still, 1 wedged, 2 going somewhere (or new since the last look)
    };
    std::vector<Awake> awake;
    std::vector<BodyId> lost;  // under the ground
    std::vector<BodyId> gone;  // off the edge of the world
    std::vector<BodyId> gives; // standing under what lies on them (tip)
    std::vector<BodyId> firm;  // still: held, but for what lies on
    std::vector<BodyId> going_on; // what is not
    std::unordered_map<BodyId, std::array<DVec3, 3>> points;
    // (And what a tip did not bring down and has gone to sleep where it stood: tried again, till it gives.)
    std::vector<BodyId> looked(m_physics.moved().begin(), m_physics.moved().end());
    std::unordered_set<BodyId> moves(looked.begin(), looked.end());
    const usize moving = looked.size();
    for (auto& [body, of] : m_piece_bodies) {
        if (of.tipped > 0 && !moves.contains(body)) looked.push_back(body);
    }
    std::sort(looked.begin() + static_cast<std::ptrdiff_t>(moving), looked.end());
    for (usize n = moving; n < looked.size(); ++n) {
        PieceOf& of = m_piece_bodies.at(looked[n]);
        const std::optional<BodyState> s = m_physics.state(looked[n]);
        const Stands stands = s && !m_physics.hinged(looked[n]) ? tip(looked[n], of, *s) : Stands::no;
        if (stands == Stands::gives) gives.push_back(looked[n]);
        if (stands == Stands::no) of.tipped = 0;
    }
    looked.resize(moving);
    for (const BodyId body : looked) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end()) {
            going_on.push_back(body); // (a lift, a hand: what lies on it goes with it)
            continue;
        }
        const std::optional<std::array<DVec3, 3>> at = m_physics.rest_points(body);
        const std::optional<BodyState> s = m_physics.state(body);
        if (!at || !s || !s->active) continue;
        const auto tracked = m_entities.find(of->second.entity);
        if (tracked == m_entities.end() || tracked->second.broken == nullptr) continue;
        if (tracked->second.remake) continue; // (its kit changed: made again in a moment)
        const double foot = tracked->second.look.transform.position.y + static_cast<double>(foot_of(tracked->first, tracked->second, of->second.piece));
        if (const DVec3& middle = (*at)[0]; middle.y < foot - 1.0 && s->linear_velocity.y < -1.0f) {
            PhysicsWorld::RayFilter filter;
            filter.fixed_only = true;
            if (!m_physics.raycast(middle, {0.0f, -1.0f, 0.0f}, 1.0e4, filter)) {
                // (Ground over it, close: it was pushed through. None: it went over the edge.)
                if (m_physics.raycast(middle, {0.0f, 1.0f, 0.0f}, foot - middle.y + 20.0, filter)) {
                    lost.push_back(body);
                    continue;
                }
                if (middle.y < foot - k_gone) {
                    gone.push_back(body);
                    continue;
                }
            }
        }
        u8 how = 2;
        bool creeps = false;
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
            // (Shaking between others, going nowhere for a second and a half: wedged as well.)
            of->second.rattles = moved <= k_wedged_reach ? static_cast<u8>(std::min(of->second.rattles + 1, 100)) : u8{0};
            if (how == 2 && of->second.rattles >= k_rattles) how = 1;
            creeps = speed <= k_tip_still && moved <= k_creeps;
            // (Nor anywhere to speak of for eight seconds, however it shakes or turns there.)
            if (length((*at)[0] - of->second.anchor) > k_near_anchor) {
                of->second.anchor = (*at)[0];
                of->second.stays = 0;
            }
            of->second.stays = static_cast<u8>(std::min(of->second.stays + 1, 100));
            if (how == 2 && of->second.stays >= k_stays) how = 1;
        }
        // (New since the last look as well: by the next it may be asleep, on end in the hole it was struck out of.)
        if (std::find(m_crumbling.begin(), m_crumbling.end(), body) == m_crumbling.end() && !m_physics.hinged(body) &&
            length(s->linear_velocity) + length(s->angular_velocity) * static_cast<float>(length((*at)[1] - (*at)[0])) <= k_tip_still) {
            const Stands stands = tip(body, of->second, *s);
            if (stands == Stands::gives) gives.push_back(body);
            if (stands != Stands::no) {
                how = 2;
                creeps = false;
            }
        }
        // (Creeping, it is neither: not held, and what lies on it may be.)
        // (What hangs from another, or holds one, is not either: held, it would hang on nothing.)
        if (how != 2) {
            if (!m_physics.hinged(body)) firm.push_back(body);
        } else if (!creeps) going_on.push_back(body);
        if (how == 2 && !creeps) of->second.freed = 0;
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
    let_fall(lost, Falls::through);
    let_fall(gone, Falls::gone);
    let_fall(gives, Falls::flying);
    set_firm(firm, going_on);
}

void ScenePhysics::look_at_held() {
    const u64 now = m_physics.stats().steps;
    if (m_firm.empty() || now < m_rest_at + 15 || m_held_at == m_rest_at) return;
    m_held_at = m_rest_at;
    std::vector<BodyId> held;
    for (auto it = m_firm.begin(); it != m_firm.end();) {
        std::erase_if(it->second, [this](BodyId body) {
            const auto of = m_piece_bodies.find(body);
            return of == m_piece_bodies.end() || !of->second.firm;
        });
        held.insert(held.end(), it->second.begin(), it->second.end());
        it = it->second.empty() ? m_firm.erase(it) : std::next(it);
    }
    // (One let go twice that did not fall is jammed between others.)
    const PhysicsWorld::HeldLook look = m_physics.look_at_held(
        held, [this](BodyId b) { return m_piece_bodies.contains(b); }, [this](BodyId b) { return m_piece_bodies.at(b).freed >= 2; });
    for (const BodyId body : look.adrift) ++m_piece_bodies.at(body).freed;
    loosen_firm(look.adrift, true);
    loosen_firm(look.calm, false);
}

ScenePhysics::Stands ScenePhysics::tip(BodyId body, PieceOf& of, const BodyState& at) {
    if (of.chunk != nullptr) return Stands::no;
    const Tracked& t = m_entities.at(of.entity);
    const Broken::Piece& p = t.broken->pieces[of.piece];
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr || t.remake) return Stands::no; // (its kit changed: made again in a moment)
    // Its box as it stood (level then), as it is turned now.
    const Quat turned = normalize(at.rotation * conjugate(normalize(kit->pieces[of.piece].transform.rotation)));
    const Vec3 size = p.hi - p.lo;
    const Vec3 up = rotate(conjugate(turned), Vec3{0.0f, 1.0f, 0.0f});
    const float tall = std::fabs(up.x) * size.x + std::fabs(up.y) * size.y + std::fabs(up.z) * size.z;
    const float thin = std::min({size.x, size.y, size.z});
    const float middle = std::max(std::min(size.x, size.y), std::min(std::max(size.x, size.y), size.z));
    if (tall < k_tip_tall || tall < 2.0f * thin || tall < 0.9f * middle) return Stands::no; // (small, lying, or as tall any way up)
    const Vec3 across = size.x == thin ? Vec3{1.0f, 0.0f, 0.0f} : size.y == thin ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
    if (std::fabs(dot(across, up)) > k_tip_lean) return Stands::no; // (leaning, or flat already)
    // Something on it, or it on another loose one, over the foot.
    const DVec3 centre = m_physics.centre_of_mass(body).value_or(at.position);
    const double half = 0.5 * static_cast<double>(tall);
    PhysicsWorld::RayFilter other;
    other.accept = [body](BodyId b, u64) { return b != body; };
    bool heaped = m_physics.raycast(centre, {0.0f, 1.0f, 0.0f}, half + 0.3, other).has_value();
    const double foot = t.look.transform.position.y + static_cast<double>(foot_of(of.entity, t, of.piece));
    if (!heaped && centre.y - half > foot + 0.5) {
        const std::optional<RayHit> under = m_physics.raycast(centre, {0.0f, -1.0f, 0.0f}, half + 0.3, other);
        heaped = under && m_piece_bodies.contains(under->body);
    }
    // (Or on end within a step of the hole it was struck out of, shutting it.)
    if (!heaped) {
        const Vec3 local = (p.lo + p.hi) * 0.5f;
        const Vec3 off = rotate(t.look.transform.rotation, local);
        const DVec3 stood = t.look.transform.position + DVec3{off.x, off.y, off.z};
        heaped = length(centre - stood) < static_cast<double>(1.5f * thin) + 0.25;
    }
    if (!heaped) return Stands::no;
    if (of.tipped >= k_most_tips) return Stands::gives;
    // Over the way it is thin, one way or the other (by which piece it is and how often it was tried).
    Vec3 way = rotate(turned, across);
    way.y = 0.0f;
    way = normalize_or_zero(way) * ((((of.piece * 2654435761u) >> 16) + of.tipped) % 2u == 0 ? k_tip_push : -k_tip_push);
    const float arm = std::max(0.5f * tall, 0.25f);
    m_physics.set_velocity(body, at.linear_velocity + way, at.angular_velocity + Vec3{way.z, 0.0f, -way.x} * (1.0f / arm));
    ++of.tipped;
    return Stands::tipped;
}

void ScenePhysics::let_fall(std::span<const BodyId> bodies, Falls how) {
    if (bodies.empty()) return;
    new_rays();
    std::vector<BodyId> fallen;
    for (const BodyId body : bodies) {
        const auto found = m_piece_bodies.find(body);
        if (found == m_piece_bodies.end()) continue;
        const PieceOf of = found->second;
        const Tracked& t = m_entities.at(of.entity);
        const world::Kit* kit = find_kit(t.look.kit);
        if (t.broken == nullptr || t.remake) continue; // (made again in a moment)
        fallen.push_back(body);
        const std::optional<BodyState> now = m_physics.state(body);
        std::vector<PiecePose>& poses = m_piece_poses[of.entity];
        const std::vector<u32> alone{of.piece};
        for (const u32 i : of.chunk != nullptr ? of.chunk->pieces : alone) {
            Broken::Piece& p = t.broken->pieces[i];
            p.body = k_no_body;
            p.rubble = true;
            ++m_rubble;
            const auto pose = std::lower_bound(poses.begin(), poses.end(), i, [](const PiecePose& q, u32 k) { return q.piece < k; });
            if (kit == nullptr || pose == poses.end() || pose->piece != i) continue;
            const double foot = t.look.transform.position.y + static_cast<double>(foot_of(of.entity, t, i));
            pose->still = 0; // (drawn into the voxel world once still)
            pose->creeping = 0;
            if (how == Falls::gone) continue;
            if (how == Falls::flying) {
                std::vector<Flight>& flights = m_flights[of.entity];
                Flight f = come_down(of.entity, kit->pieces[i], pose->at, now ? now->linear_velocity : Vec3{}, i, foot, true);
                flights.insert(std::lower_bound(flights.begin(), flights.end(), i, [](const Flight& x, u32 k) { return x.piece < k; }), std::move(f));
                ++m_flying;
            } else { // (from over the ground where it went through)
                pose->at.position.y = foot + static_cast<double>(p.hi.y - p.lo.y) + 1.0;
                pose->at = come_down(of.entity, kit->pieces[i], pose->at, {}, i, foot, false).end;
            }
        }
        m_settling.insert(of.entity);
        m_redraw.push_back(of.entity);
        m_piece_bodies.erase(body);
    }
    m_physics.remove_many(fallen); // (what lay on them wakes)
}

void ScenePhysics::set_firm(std::span<const BodyId> still, std::span<const BodyId> going) {
    std::vector<BodyId> held;
    for (const BodyId body : m_physics.clear_of(still, going)) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end() || of->second.firm) continue;
        of->second.firm = true;
        held.push_back(body);
        m_firm[of->second.entity].push_back(body);
    }
    m_physics.hold(held, true);
}

void ScenePhysics::loosen_firm(std::span<const BodyId> bodies, bool awake) {
    std::vector<BodyId> let_go;
    for (const BodyId body : bodies) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end() || !of->second.firm) continue;
        of->second.firm = false; // (its entry in m_firm goes at the next look)
        of->second.rattles = 0;
        of->second.stays = 0;
        let_go.push_back(body);
    }
    std::sort(let_go.begin(), let_go.end());
    let_go.erase(std::unique(let_go.begin(), let_go.end()), let_go.end());
    m_physics.hold(let_go, false, awake);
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
    m_perched.clear();
    m_unperched.clear();
    m_look = {};
    m_hold_again.clear();
    m_hold_panes.clear();
    drop_bends();
    m_crumbling.clear();
    m_blows.clear();
    m_told.clear();
    m_knocked.clear();
    m_pushing.clear();
    m_gave = 0;
    // Broken kits whole again: their loose pieces back, as one body.
    std::vector<BodyId> gone;
    std::vector<world::EntityId> made_ids;
    std::vector<BodyDesc> descs;
    // (What was joined first: each placement by itself again.)
    std::vector<world::EntityId> buildings;
    for (const auto& [id, j] : m_joined) buildings.push_back(id);
    std::sort(buildings.begin(), buildings.end());
    for (const world::EntityId building : buildings) {
        for (const world::EntityId id : part(building, gone)) {
            Tracked& t = m_entities.at(id);
            const world::Kit* kit = find_kit(t.look.kit);
            if (kit == nullptr || m_edited.contains(id)) continue; // (made again by the next sync)
            t.remake = false;
            const std::vector<world::KeptPiece> kept = t.kept;
            BodyDesc d = !kept.empty() ? make_kept(id, t, *kit, kept) : entity_body(kit, t.look, false);
            if (d.parts.empty()) continue;
            made_ids.push_back(id);
            descs.push_back(std::move(d));
        }
    }
    std::vector<world::EntityId> mended(m_broken.begin(), m_broken.end());
    std::sort(mended.begin(), mended.end());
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
        BodyDesc d = !kept.empty() && kit != nullptr ? make_kept(id, t, *kit, kept) : entity_body(kit, t.look, false);
        if (d.parts.empty()) continue;
        made_ids.push_back(id);
        descs.push_back(std::move(d));
    }
    if (!descs.empty()) {
        const std::vector<BodyId> ids = m_physics.add_many(descs);
        for (usize k = 0; k < ids.size(); ++k) {
            Tracked& t = m_entities[made_ids[k]];
            t.body = ids[k];
            if (ids[k] != k_no_body) m_by_body[ids[k]] = made_ids[k];
            put_near(made_ids[k], t);
        }
    }
    ++m_near_version; // (all of it whole: what found nothing to join may now)
    m_moved.clear();
    m_joined_next = k_joined_id; // (none left: the same blows again fall the same way)
    m_blown_by.clear();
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
    show();
}

std::vector<world::EntityId> ScenePhysics::take_redraw() {
    show();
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
    return it == m_by_body.end() || is_joined(it->second) ? 0 : it->second; // (owner_of says whose part)
}

usize ScenePhysics::throw_loose(const DVec3& point, float radius, float impulse) {
    if (!std::isfinite(impulse) || !(impulse > 0.0f)) return 0;
    wake_kept_near(point, radius);
    const std::vector<PhysicsWorld::Near> near = m_physics.dynamic_near(
        point, radius, k_most_thrown, [this](BodyId body) { return m_piece_bodies.contains(body) || m_by_body.contains(body); });
    std::vector<BodyId> held;
    for (const PhysicsWorld::Near& n : near) held.push_back(n.body);
    loosen_firm(held, true);
    usize thrown = 0;
    for (const PhysicsWorld::Near& n : near) {
        const float mass = m_physics.mass(n.body);
        if (!(mass > 0.0f)) continue;
        const float push = std::min(impulse * (1.0f - n.distance / radius) * n.area, k_thrown_fastest * mass);
        // (A little up: the ground under it throws the blast back.)
        const Vec3 way = normalize_or_zero(n.away + Vec3{0.0f, 0.3f, 0.0f});
        // (Not through its very middle: it tumbles.)
        const float off = 0.1f * std::sqrt(n.area);
        m_physics.add_impulse(n.body, way * push, n.middle + DVec3{0.0, static_cast<double>(off), 0.0});
        ++thrown;
    }
    return thrown;
}

usize ScenePhysics::knock(BodyId body, u32 part, float blow, const Vec3& direction) {
    if (const Owner on = owner_in(body, part); on.piece && !m_piece_bodies.contains(body)) {
        const auto it = m_entities.find(on.entity);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        if (kit == nullptr || it->second.remake || it->second.broken == nullptr || it->second.broken->lies != body) return 0;
        const std::vector<PiecePose>& poses = m_piece_poses[on.entity];
        const auto pose = std::find_if(poses.begin(), poses.end(), [&on](const PiecePose& q) { return q.piece == *on.piece; });
        if (pose == poses.end()) return 0;
        if (in_frame(it->second, *kit, *pose)) {
            const Strike glass{on.entity, *on.piece, blow, direction, 0.0f, 0.0f, lying_box(kit->pieces[*on.piece], pose->at).middle};
            return strike(std::span<const Strike>(&glass, 1)).front();
        }
        const Box at = lying_box(kit->pieces[*on.piece], pose->at);
        if (wake_kept(on.entity, it->second, std::span<const Box>(&at, 1)) == 0) return 0;
        body = it->second.broken->pieces[*on.piece].body;
        part = 0;
    }
    const auto of = m_piece_bodies.find(body);
    if (of == m_piece_bodies.end() || !std::isfinite(blow) || !(blow > 0.0f) || !std::isfinite(direction.x) || !std::isfinite(direction.y) ||
        !std::isfinite(direction.z)) {
        return 0;
    }
    const PieceOf& p = of->second;
    if (p.chunk != nullptr && part >= p.chunk->part_pieces.size()) return 0;
    const u32 piece = p.chunk != nullptr ? p.chunk->part_pieces[part] : p.piece;
    const auto it = m_entities.find(p.entity);
    const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
    if (kit == nullptr || it->second.broken == nullptr || it->second.remake || piece >= it->second.broken->pieces.size()) return 0;
    if (p.chunk == nullptr && it->second.broken->pieces[piece].children.empty()) return 0;
    if (m_knocked.size() > 1024) std::erase_if(m_knocked, [this](const auto& k) { return !m_piece_bodies.contains(k.first); });
    auto& [worn_piece, worn] = m_knocked[body];
    if (worn_piece != piece) worn = 0.0f;
    worn_piece = piece;
    worn += blow;
    const float strength = world::piece_strength(*kit, piece);
    if (worn < strength) return 0;
    loosen_firm(std::span<const BodyId>(&body, 1), true);
    const Landing hit{body, piece, std::max(worn / strength, 1.0f), normalize_or_zero(direction) * k_bullet_push};
    m_knocked.erase(body);
    const usize apart = break_loose(std::span<const Landing>(&hit, 1));
    show();
    return apart;
}

ScenePhysics::Owner ScenePhysics::owner_of(BodyId body, u32 part) const {
    const Owner in = owner_in(body, part);
    if (!is_joined(in.entity)) return in;
    if (!in.piece) return {};
    const auto [id, piece] = outside(in.entity, *in.piece);
    return {id, piece};
}

ScenePhysics::Owner ScenePhysics::owner_in(BodyId body, u32 part) const {
    if (body == k_no_body) return {};
    if (const auto loose = m_piece_bodies.find(body); loose != m_piece_bodies.end()) {
        const PieceOf& p = loose->second;
        return {p.entity, p.chunk != nullptr && part < p.chunk->part_pieces.size() ? p.chunk->part_pieces[part] : p.piece};
    }
    const auto owner = m_by_body.find(body);
    if (owner == m_by_body.end()) return {};
    Owner out{owner->second, std::nullopt};
    const auto it = m_entities.find(owner->second);
    if (it == m_entities.end() || it->second.look.shape != world::Shape::kit) return out;
    const Tracked& t = it->second;
    if (t.broken != nullptr && t.broken->lies == body) {
        if (part < t.broken->lying_parts.size()) out.piece = t.broken->lying_parts[part];
        return out;
    }
    if (t.body != body) return out;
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

bool ScenePhysics::breaks(BodyId body, u32 part) const {
    if (breaks(body)) return true;
    const auto owner = m_by_body.find(body);
    const auto it = owner != m_by_body.end() ? m_entities.find(owner->second) : m_entities.end();
    if (it == m_entities.end() || it->second.broken == nullptr || it->second.broken->lies != body || it->second.remake) return false;
    const world::Kit* kit = find_kit(it->second.look.kit);
    return kit != nullptr && part < it->second.broken->lying_parts.size() && framed(owner->second, it->second, *kit, it->second.broken->lying_parts[part]) != nullptr;
}

std::vector<usize> ScenePhysics::strike(std::span<const Strike> strikes) {
    std::vector<usize> out(strikes.size(), 0);
    struct Glass { // left in its frame, broken out of it
        world::EntityId entity = 0;
        usize by = 0;
        KnockedOut out;
    };
    std::vector<Glass> glass;
    // The pieces worn through, by placement (in the order first struck), and
    // the strike that wore each placement's first one through.
    struct Through {
        world::EntityId entity = 0;
        usize by = 0;
        std::vector<std::pair<u32, Vec3>> pushes;
    };
    std::vector<Through> through;
    for (usize k = 0; k < strikes.size(); ++k) {
        Strike s = strikes[k];
        std::tie(s.entity, s.piece) = inside(s.entity, s.piece);
        if (!std::isfinite(s.blow) || s.blow <= 0.0f || !std::isfinite(s.direction.x) ||
            !std::isfinite(s.direction.y) || !std::isfinite(s.direction.z)) {
            continue;
        }
        const auto it = m_entities.find(s.entity);
        if (it == m_entities.end()) continue;
        Tracked& t = it->second;
        if (t.look.shape != world::Shape::kit || t.remake) continue;
        const world::Kit* kit = find_kit(t.look.kit);
        if (kit == nullptr || !kit->breakable || s.piece >= kit->pieces.size()) continue;
        const bool in_a_frame = framed(s.entity, t, *kit, s.piece) != nullptr;
        if (!in_a_frame && t.body == k_no_body) continue;
        if (!in_a_frame && t.broken != nullptr && (!t.broken->pieces[s.piece].collides || t.broken->pieces[s.piece].loose)) continue;
        Through* mine = nullptr;
        for (Through& th : through) {
            if (th.entity == s.entity) mine = &th;
        }
        if (mine != nullptr && std::any_of(mine->pushes.begin(), mine->pushes.end(),
                                           [&](const auto& p) { return p.first == s.piece; })) {
            if (s.at) m_struck_at.push_back(*s.at); // (a charge of shot: a hole each)
            continue; // already coming down in this batch
        }
        const float strength = world::piece_strength(*kit, s.piece);
        if (s.blow < s.least * strength) continue;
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
        // Shot out: it drops from where it was, nudged the way the shots went.
        const float speed = std::isfinite(s.speed) && s.speed > 0.0f ? std::min(s.speed, k_max_push) : k_bullet_push;
        if (in_a_frame) {
            glass.push_back({s.entity, k, {piece, normalize_or_zero(s.direction) * speed, s.at}});
            continue;
        }
        if (s.at) m_struck_at.push_back(*s.at);
        if (mine == nullptr) {
            through.push_back({s.entity, k, {}});
            mine = &through.back();
        }
        mine->pushes.push_back({piece, normalize_or_zero(s.direction) * speed});
    }
    new_rays();
    // (Several of one building joined just now: one blow, counted on the first.)
    for (usize k = 0; k < through.size(); ++k) {
        if (join(through[k].entity) == through[k].entity) continue;
        for (auto& [piece, push] : through[k].pushes) piece = inside(through[k].entity, piece).second;
        through[k].entity = join(through[k].entity);
    }
    for (usize k = 0; k < through.size(); ++k) {
        for (usize n = k + 1; n < through.size();) {
            if (through[n].entity != through[k].entity) {
                ++n;
                continue;
            }
            through[k].pushes.insert(through[k].pushes.end(), through[n].pushes.begin(), through[n].pushes.end());
            through.erase(through.begin() + static_cast<std::ptrdiff_t>(n));
        }
        const auto it = m_entities.find(through[k].entity);
        if (it != m_entities.end()) out[through[k].by] = loosen(through[k].entity, it->second, through[k].pushes);
    }
    m_struck_at.clear();
    for (Glass& g : glass) {
        std::tie(g.entity, g.out.piece) = inside(g.entity, g.out.piece);
        out[g.by] = knock_out(g.entity, g.out);
    }
    show();
    return out;
}

bool ScenePhysics::crumbled(world::EntityId entity, u32 piece) const {
    std::tie(entity, piece) = inside(entity, piece);
    const auto it = m_entities.find(entity);
    if (it == m_entities.end() || it->second.broken == nullptr || piece >= it->second.broken->pieces.size()) return false;
    const auto& p = it->second.broken->pieces[piece];
    return p.loose && p.body == k_no_body && !(p.lying() && it->second.broken->lies != k_no_body);
}

bool ScenePhysics::as_kept(world::EntityId entity) const {
    const auto it = m_entities.find(entity);
    if (it != m_entities.end() && it->second.in != 0) { // (its share of the building)
        const Tracked& all = m_entities.at(it->second.in);
        const Broken& b = *all.broken;
        const Joined& j = m_joined.at(it->second.in);
        const u32 from = it->second.from;
        const auto own = std::find_if(j.members.begin(), j.members.end(), [&](const Joined::Member& m) { return m.from == from; });
        const u32 to = from + own->count;
        if (std::any_of(all.wear.begin(), all.wear.end(), [&](const auto& w) { return w.first >= from && w.first < to; })) return false;
        for (u32 i = from; i < to; ++i) {
            const Broken::Piece& p = b.pieces[i];
            if (p.loose && !p.kept && !p.split) return false;
            if (!b.cut.empty() && std::any_of(p.touching.begin(), p.touching.end(), [&b](const auto& k) { return b.gave(k.second); })) return false;
        }
        return true;
    }
    if (it == m_entities.end() || it->second.broken == nullptr) return false;
    const Tracked& t = it->second;
    if (t.remake || !t.wear.empty() || !t.broken->cut.empty()) return false; // (cracked since, if standing)
    const std::vector<Broken::Piece>& pieces = t.broken->pieces;
    return std::all_of(pieces.begin(), pieces.end(), [](const Broken::Piece& p) { return !p.loose || p.kept || p.split; });
}

usize ScenePhysics::give_way(std::span<const std::pair<world::EntityId, u32>> pieces) {
    std::vector<std::pair<world::EntityId, u32>> left;
    for (const auto& [id, piece] : pieces) {
        join(id);
        left.push_back(inside(id, piece));
    }
    std::sort(left.begin(), left.end());
    left.erase(std::unique(left.begin(), left.end()), left.end());
    usize went = 0;
    new_rays();
    for (usize from = 0; from < left.size();) {
        const world::EntityId id = left[from].first;
        usize to = from;
        while (to < left.size() && left[to].first == id) ++to;
        const std::span<const std::pair<world::EntityId, u32>> own(left.data() + from, to - from);
        from = to;
        const auto it = m_entities.find(id);
        if (it == m_entities.end()) continue;
        Tracked& t = it->second;
        if (t.look.shape != world::Shape::kit || t.remake) continue;
        const world::Kit* kit = find_kit(t.look.kit);
        if (kit == nullptr || !kit->breakable) continue;
        // What lies kept, or at rest: straight out of there, and what was on it is loose.
        if (t.broken != nullptr && t.broken->lies != k_no_body) {
            std::vector<Box> from_under;
            for (PiecePose& pose : m_piece_poses[id]) {
                if (!t.broken->pieces[pose.piece].lying() || !std::binary_search(own.begin(), own.end(), std::pair{id, pose.piece})) continue;
                from_under.push_back(lying_box(kit->pieces[pose.piece], pose.at));
                drop_lying(id, t, *kit, pose);
                ++went;
            }
            if (!from_under.empty()) {
                lay_kept(id, t, *kit, true);
                std::vector<Box>& near = m_hold_again[id];
                near.insert(near.end(), from_under.begin(), from_under.end());
                let_go(std::move(from_under));
                m_settling.insert(id);
                m_redraw.push_back(id);
            }
        }
        std::vector<std::pair<u32, Vec3>> standing;
        std::vector<u32> loose;
        for (const auto& [entity, piece] : own) {
            if (piece >= kit->pieces.size()) continue;
            if (t.broken != nullptr && t.broken->pieces[piece].loose) loose.push_back(piece);
            else standing.push_back({piece, Vec3{}});
        }
        if (!standing.empty() && t.body != k_no_body) went += loosen(id, t, standing, false, true);
        for (const u32 piece : loose) {
            Broken& b = *t.broken;
            // Out of the chunk it is in first.
            if (const auto of = m_piece_bodies.find(b.pieces[piece].body); of != m_piece_bodies.end() && of->second.chunk != nullptr) {
                const BodyId body = b.pieces[piece].body;
                loosen_firm(std::span<const BodyId>(&body, 1), true);
                const Landing hit{body, piece, 1.0f, Vec3{}};
                (void)break_loose(std::span<const Landing>(&hit, 1));
                if (crumbled(id, piece)) ++went; // (at once: counted below otherwise)
            }
            const BodyId body = b.pieces[piece].body;
            const auto of = m_piece_bodies.find(body);
            if (of == m_piece_bodies.end() || of->second.chunk != nullptr) continue; // (rubble already, split, or no room to come apart)
            loosen_firm(std::span<const BodyId>(&body, 1), true);
            std::vector<PiecePose>& poses = m_piece_poses[id];
            const auto pose = std::lower_bound(poses.begin(), poses.end(), piece, [](const PiecePose& p, u32 i) { return p.piece < i; });
            if (pose == poses.end() || pose->piece != piece) continue;
            const Vec3 going = m_physics.state(body) ? m_physics.state(body)->linear_velocity : Vec3{};
            m_piece_bodies.erase(of);
            m_physics.remove(body); // (what rested on it wakes)
            b.pieces[piece].body = k_no_body;
            b.pieces[piece].rubble = true;
            ++m_rubble;
            ++went;
            const bool flies = m_flying < m_settings.max_flying;
            Flight f = come_down(id, kit->pieces[piece], pose->at, going, piece, t.look.transform.position.y + foot_of(id, t, piece), flies);
            pose->creeping = 0;
            if (flies) {
                pose->still = 0;
                std::vector<Flight>& flights = m_flights[id];
                flights.insert(std::upper_bound(flights.begin(), flights.end(), piece, [](u32 i, const Flight& x) { return i < x.piece; }), std::move(f));
                ++m_flying;
            } else {
                pose->at = f.end;
                pose->still = PiecePose::k_still;
            }
            m_settling.insert(id);
            m_redraw.push_back(id);
        }
    }
    show();
    return went;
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
        const world::Entity* e = scene.find_here(id);
        return e != nullptr && e->shape == world::Shape::kit;
    };
    m_driven_scratch.clear();
    for (const auto& [id, driven] : m_driven) {
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) m_driven_scratch.push_back(id);
    }
    for (const world::EntityId id : m_driven_scratch) {
        m_driven.erase(id);
        // Let go: made again as the scene has it; a dynamic one where it was last driven.
        const world::Entity* e = scene.find_here(id);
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
    move_wait(id, to.position);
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
    auto it = m_entities.find(entity);
    if (it != m_entities.end() && it->second.in != 0) it = m_entities.find(it->second.in);
    return it == m_entities.end() ? k_no_body : it->second.body;
}

BodyId ScenePhysics::body_of_piece(world::EntityId entity, u32 piece) const {
    const auto it = m_entities.find(entity);
    if (it == m_entities.end() || it->second.broken == nullptr || piece >= it->second.broken->pieces.size()) return k_no_body;
    return it->second.broken->pieces[piece].body;
}

ScenePhysicsStats ScenePhysics::stats() const {
    ScenePhysicsStats s;
    for (const auto& [id, t] : m_entities) {
        if (is_joined(id)) continue; // (its placements, each)
        if (t.body != k_no_body || t.broken != nullptr || t.in != 0) { // (a kit all in loose pieces has no body of its own)
            ++s.entity_bodies;
            s.dynamic_bodies += t.dynamic ? 1u : 0u;
        } else if (t.mesh_waits) {
            ++s.meshes_waiting;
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
    for (const auto& [id, j] : m_joined) {
        if (m_broken.contains(id)) --s.broken_kits;
        for (const Joined::Member& m : j.members) {
            if (m.away) continue;
            ++s.joined;
            s.broken_kits += m_piece_poses.contains(m.id) ? 1u : 0u;
        }
    }
    for (const auto& [body, of] : m_piece_bodies) {
        s.loose_pieces += of.chunk != nullptr ? static_cast<u32>(of.chunk->pieces.size()) : 1u;
        s.chunks += of.chunk != nullptr ? 1u : 0u;
        s.firm += of.firm ? 1u : 0u;
    }
    s.rubble = m_rubble;
    s.flying = static_cast<u32>(m_flying);
    s.kept_pieces = m_kept;
    s.struck = static_cast<u32>(m_blows.size());
    s.straining = static_cast<u32>(m_strains.size());
    s.bonds_gave = m_gave;
    s.bends = static_cast<u32>(m_physics.hinges());
    s.bends_torn = m_torn;
    return s;
}

} // namespace giant::sim

namespace giant::sim {

void ScenePhysics::mend(world::EntityId id, Tracked& t, std::vector<BodyId>& gone) {
    if (t.broken == nullptr) return;
    m_hold_again.erase(id);
    m_hold_panes.erase(m_hold_panes.lower_bound({id, 0}), m_hold_panes.lower_bound({id + 1, 0}));
    m_look.let_go.erase(m_look.let_go.lower_bound({id, 0}), m_look.let_go.lower_bound({id + 1, 0})); // (broken anew, all anew)
    for (const Broken::Piece& p : t.broken->pieces) {
        if (p.rubble) --m_rubble;
        if (p.kept && !p.split) --m_kept; // (split: counted as the pieces cut from it)
        if (p.body == k_no_body) continue;
        if (m_piece_bodies.erase(p.body) > 0) gone.push_back(p.body); // (a chunk's once)
    }
    if (t.broken->lies != k_no_body) {
        gone.push_back(t.broken->lies);
        m_by_body.erase(t.broken->lies);
        --m_laid;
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
    if (const auto flights = m_flights.find(id); flights != m_flights.end()) {
        m_flying -= flights->second.size();
        m_flights.erase(flights);
    }
    m_firm.erase(id);
    if (const auto heaped = m_heaped.find(id); heaped != m_heaped.end()) {
        std::unordered_map<Heap, float, HeapHash> gave; // (what flew on took its own back: fly_on)
        for (const auto& [heap, high] : heaped->second) gave[heap] += high;
        for (const auto& [heap, high] : gave) {
            const auto at = m_heaps.find(heap);
            if (at != m_heaps.end() && (at->second -= high) < 1.0e-3f) m_heaps.erase(at);
        }
        m_heaped.erase(heaped);
    }
    m_broken.erase(id);
    m_redraw.push_back(id);
}

// A pane of glass standing by itself (a placement all of thin glass: a window, a mirror), once shards are
// out of it, stands by what holds its rim and not by being the lowest of its kit: a shard of the rim
// has footing where something fixed that is not the pane meets its edge (a frame, a wall's opening, a
// sill, the floor it is set in). What is left in one piece and held along two sides or more stays, as a
// pane with a hole in it does, and so does what hangs on a piece made to hold (anchor) or lies with
// the most of its face against something (a mirror on a wall: each such shard sticks where it is);
// held along one side only, the jagged glass within k_pane_left of that side stays and the rest comes
// down; held nowhere, all of it does. Sets the pieces' footing, for loosen (which lets go what none
// holds) and for the weighing, and gives the pieces past a single side's strip. Asked at each
// loosening, not when what held it goes: a pane whose frame is taken away comes down at its next blow.
std::optional<std::vector<u32>> ScenePhysics::hold_pane(Tracked& t, const world::Kit& kit) {
    constexpr float k_thin = 0.1f;        // m: thicker is a block of glass, standing as blocks do
    constexpr float k_rim = 0.02f;        // m: a shard this near the pane's edge is of its rim
    constexpr double k_frame = 0.04;      // m: how far past the rim what holds it may be
    constexpr float k_pane_left = 0.3f;   // m of jagged glass left along a single side that holds
    Broken& b = *t.broken;
    std::vector<u32> let_go;
    Vec3 lo{}, hi{};
    bool any = false;
    for (usize i = 0; i < b.pieces.size(); ++i) {
        const Broken::Piece& p = b.pieces[i];
        if (!p.collides) continue;
        if (stuff_of(kit.pieces[i].material) != world::Surface::glass) return std::nullopt;
        lo = any ? Vec3{std::min(lo.x, p.lo.x), std::min(lo.y, p.lo.y), std::min(lo.z, p.lo.z)} : p.lo;
        hi = any ? Vec3{std::max(hi.x, p.hi.x), std::max(hi.y, p.hi.y), std::max(hi.z, p.hi.z)} : p.hi;
        any = true;
    }
    if (!any) return std::nullopt;
    const Vec3 size = hi - lo;
    const usize thin = size.x <= size.y && size.x <= size.z ? 0 : size.y <= size.z ? 1 : 2;
    const std::array<usize, 2> along{(thin + 1) % 3, (thin + 2) % 3};
    const auto of = [](const Vec3& v, usize axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; };
    if (of(size, thin) > k_thin || of(size, thin) * 4.0f > std::min(of(size, along[0]), of(size, along[1]))) return std::nullopt;
    PhysicsWorld::RayFilter not_own;
    not_own.fixed_only = true;
    not_own.accept = [mine = t.body, lies = b.lies](BodyId body, u64) { return body != mine && body != lies; };
    const Quat& turn = t.look.transform.rotation;
    const auto ray = [&](const Vec3& middle, const Vec3& to, double far) {
        const Vec3 from = rotate(turn, middle);
        return m_physics.raycast(t.look.transform.position + DVec3{from.x, from.y, from.z}, rotate(turn, to), far, not_own).has_value();
    };
    // By piece, which of the four sides of the rim hold it (bits: along[0] low, high, along[1] low, high).
    // Rays only from the shards of the rim: a pane of 96 asks some 40.
    constexpr u8 k_anchored = 16;
    Vec3 across{};
    (thin == 0 ? across.x : thin == 1 ? across.y : across.z) = 1.0f;
    std::vector<u8> sides(b.pieces.size(), 0);
    std::vector<u8> footing(b.pieces.size(), 0);
    for (usize i = 0; i < b.pieces.size(); ++i) {
        const Broken::Piece& p = b.pieces[i];
        if (!p.collides) continue; // (those out of it too: the weighing knows the pane whole by the same footing)
        if (kit.pieces[i].anchor) sides[i] |= k_anchored;
        const Vec3 middle = (p.lo + p.hi) * 0.5f;
        for (usize s = 0; s < 4; ++s) {
            const usize axis = along[s / 2];
            const bool high = s % 2 == 1;
            if (high ? of(p.hi, axis) < of(hi, axis) - k_rim : of(p.lo, axis) > of(lo, axis) + k_rim) continue;
            Vec3 out{};
            (axis == 0 ? out.x : axis == 1 ? out.y : out.z) = high ? 1.0f : -1.0f;
            const double far = static_cast<double>(high ? of(hi, axis) - of(middle, axis) : of(middle, axis) - of(lo, axis)) + k_frame;
            if (ray(middle, out, far)) sides[i] |= static_cast<u8>(1u << s);
        }
        footing[i] = sides[i] != 0 ? 1 : 0;
    }
    // Each part of it left in one piece: by how many sides it is held.
    std::vector<u8> seen(b.pieces.size(), 0);
    std::vector<u32> walk, part;
    for (u32 start = 0; start < b.pieces.size(); ++start) {
        if (seen[start] != 0 || !b.pieces[start].collides || b.pieces[start].loose) continue;
        part.clear();
        walk.assign(1, start);
        seen[start] = 1;
        u8 held = 0;
        while (!walk.empty()) {
            const u32 i = walk.back();
            walk.pop_back();
            part.push_back(i);
            held |= sides[i];
            for (const auto& [j, bond] : b.pieces[i].touching) {
                if (seen[j] != 0 || b.pieces[j].loose || b.gave(bond)) continue;
                seen[j] = 1;
                walk.push_back(j);
            }
        }
        // Held by a piece made to hold, or along two sides or more (it bridges): it stays as it is.
        if ((held & k_anchored) != 0 || std::popcount(held) >= 2) continue;
        // Else its face is asked (only now: most panes are held by their rim). Against a wall the
        // most of it lies on something; a kerb or a prop beside one shard holds no pane.
        usize lying = 0;
        const double deep = 0.5 * static_cast<double>(of(size, thin)) + k_frame;
        for (const u32 i : part) {
            const Vec3 middle = (b.pieces[i].lo + b.pieces[i].hi) * 0.5f;
            if (ray(middle, across, deep) || ray(middle, across * -1.0f, deep)) {
                seen[i] = 2;
                ++lying;
            }
        }
        if (lying * 2 >= part.size()) {
            for (const u32 i : part) footing[i] = seen[i] == 2 ? 1 : footing[i];
            continue;
        }
        if (held == 0) continue; // (none holds it: loosen lets it go)
        const usize s = static_cast<usize>(std::countr_zero(held));
        const usize axis = along[s / 2];
        const bool high = s % 2 == 1;
        // (What is past the jagged strip hangs on nothing: its bonds to the strip are as given. A
        // small pane keeps a quarter of itself.)
        const float left = std::min(k_pane_left, 0.25f * of(size, axis));
        for (const u32 i : part) {
            const float middle = 0.5f * (of(b.pieces[i].lo, axis) + of(b.pieces[i].hi, axis));
            const float off = high ? of(hi, axis) - middle : middle - of(lo, axis);
            if (off > left) let_go.push_back(i);
        }
    }
    // The weighing goes by the same footing (a weighing on its way has the old frame; held nowhere,
    // all of it is let go and there is nothing to weigh).
    bool changed = false, any_holds = false;
    for (usize i = 0; i < b.pieces.size(); ++i) {
        Broken::Piece& p = b.pieces[i];
        if (!p.collides) continue;
        p.footing = footing[i] != 0;
        any_holds = any_holds || p.footing;
        changed = changed || b.frame->blocks[i].fixed != p.footing;
    }
    if (changed && any_holds) {
        const auto frame = std::make_shared<Frame>();
        frame->take_from(*b.frame);
        frame->holds = b.frame->holds;
        for (usize i = 0; i < b.pieces.size(); ++i) {
            if (b.pieces[i].collides) frame->blocks[i].fixed = b.pieces[i].footing;
        }
        b.frame = frame;
    }
    return let_go;
}

// A box in a pane's own frame, and a pane there: which way it is thin, and what holds it by hold_pane's
// rule and numbers.
struct Beside {
    Vec3 lo{}, hi{};
    bool glass = false;
};
struct PaneShape {
    static constexpr float k_thin = 0.1f, k_rim = 0.02f, k_frame = 0.04f, k_pane_left = 0.3f;
    static constexpr u8 k_backed = 32;
    Vec3 lo{}, hi{};
    usize across = 0;
    std::array<usize, 2> along{};
    PaneShape(const Vec3& from, const Vec3& to) : lo(from), hi(to) {
        const Vec3 size = hi - lo;
        across = size.x <= size.y && size.x <= size.z ? 0 : size.y <= size.z ? 1 : 2;
        along = {(across + 1) % 3, (across + 2) % 3};
    }
    static float of(const Vec3& v, usize axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }
    bool thin() const {
        const Vec3 size = hi - lo;
        return of(size, across) <= k_thin && of(size, across) * 4.0f <= std::min(of(size, along[0]), of(size, along[1]));
    }
    // Whether something is as deep as the pane is, or against its face.
    bool by(const Beside& box) const { return of(box.lo, across) <= of(hi, across) + k_frame && of(box.hi, across) >= of(lo, across) - k_frame; }
    // Whether a shard is of the rim's side `s` (0, 1: along[0] low, high; 2, 3: along[1]).
    bool rim(const Beside& own, usize s) const {
        const usize axis = along[s / 2];
        return s % 2 == 1 ? of(own.hi, axis) >= of(hi, axis) - k_rim : of(own.lo, axis) <= of(lo, axis) + k_rim;
    }
    // By which sides a shard is held by what stands about the pane (a bit each), and k_backed.
    u8 held_by(const Beside& own, std::span<const Beside> near) const {
        u8 sides = 0;
        for (const Beside& box : near) {
            const std::array<float, 2> over{std::min(of(box.hi, along[0]), of(own.hi, along[0])) - std::max(of(box.lo, along[0]), of(own.lo, along[0])),
                                            std::min(of(box.hi, along[1]), of(own.hi, along[1])) - std::max(of(box.lo, along[1]), of(own.lo, along[1]))};
            u8 through = 0;
            for (usize s = 0; s < 4; ++s) {
                const usize a = s / 2, axis = along[a];
                if (!rim(own, s) || !(over[1 - a] > 0.001f)) continue; // (not beside it)
                const float middle = 0.5f * (of(own.lo, axis) + of(own.hi, axis));
                // (Reaching the edge from outside, and wholly past the shard's middle: under a corner shard a sill is no jamb.)
                if (s % 2 == 1 ? of(box.lo, axis) >= middle && of(box.lo, axis) <= of(hi, axis) + k_frame && of(box.hi, axis) >= of(hi, axis) - k_rim
                               : of(box.hi, axis) <= middle && of(box.hi, axis) >= of(lo, axis) - k_frame && of(box.lo, axis) <= of(lo, axis) + k_rim) {
                    through |= static_cast<u8>(1u << s);
                }
            }
            // (About the pane's own depth and all along a side of it: a frame or a wall in one piece with the opening in it.)
            const float deep = 0.5f * (of(lo, across) + of(hi, across));
            if (through == 0 && of(box.lo, across) < deep && of(box.hi, across) > deep) {
                for (usize s = 0; s < 4; ++s) {
                    const usize a = s / 2, axis = along[a], other = along[1 - a];
                    if (rim(own, s) && of(box.lo, other) <= of(lo, other) + k_frame && of(box.hi, other) >= of(hi, other) - k_frame &&
                        (s % 2 == 1 ? of(box.hi, axis) > of(hi, axis) + k_rim : of(box.lo, axis) < of(lo, axis) - k_rim)) {
                        through |= static_cast<u8>(1u << s);
                    }
                }
                sides |= through;
                continue;
            }
            if (through != 0) sides |= through;
            else if (!box.glass && over[0] > 0.001f && over[1] > 0.001f) sides |= k_backed;
        }
        return sides;
    }
    // Whether a shard is past the jagged strip that the one side `held` (a bit) keeps.
    bool past_strip(const Beside& own, u8 held) const {
        const usize s = static_cast<usize>(std::countr_zero(held));
        const usize axis = along[s / 2];
        const float middle = 0.5f * (of(own.lo, axis) + of(own.hi, axis));
        return (s % 2 == 1 ? of(hi, axis) - middle : middle - of(lo, axis)) > std::min(k_pane_left, 0.25f * (of(hi, axis) - of(lo, axis)));
    }
};

// The same for the panes of a building joined out of several placements (hold_pane's rule and numbers):
// a member all of thin glass with shards out. A shard of its rim is held on a side where a standing piece
// of another placement lies within k_frame past that edge, beside the shard (a sill, a jamb, the pane
// next to it: by their boxes in the pane's own frame, so gaps, a pane set into its frame and walls askew
// read alike), or where it stands on the ground; a piece against its face backs it. Gives the pieces of
// panes that hang on nothing by that rule (past the strip of a single side), and marks in `shard` all
// the pieces of such panes (they fall shard by shard, whatever lets them go).
std::vector<u32> ScenePhysics::hold_joined_panes(const Tracked& t, const Joined& j, std::vector<u8>& shard) const {
    constexpr float k_frame = PaneShape::k_frame;
    constexpr u8 k_anchored = 16, k_backed = PaneShape::k_backed;
    const Broken& b = *t.broken;
    std::vector<u32> let_go;
    std::vector<Beside> near;
    std::vector<u8> sides, seen;
    std::vector<u32> walk, part;
    for (const Joined::Member& m : j.members) {
        if (m.id == 0 || m.away || m.alone == nullptr || m.from + m.count > b.pieces.size() || m.alone->pieces.size() < m.count) continue;
        // A pane: all of glass and thin, with shards out.
        Vec3 lo{}, hi{}, all_lo{}, all_hi{}; // in its own frame, and in the building's
        bool any = false, out = false, glass = true;
        for (u32 k = 0; k < m.count && glass; ++k) {
            const Broken::Piece& p = b.pieces[m.from + k];
            if (!p.collides) continue;
            glass = stuff_of(j.kit.pieces[m.from + k].material) == world::Surface::glass;
            const Broken::Piece& own = m.alone->pieces[k];
            lo = any ? Vec3{std::min(lo.x, own.lo.x), std::min(lo.y, own.lo.y), std::min(lo.z, own.lo.z)} : own.lo;
            hi = any ? Vec3{std::max(hi.x, own.hi.x), std::max(hi.y, own.hi.y), std::max(hi.z, own.hi.z)} : own.hi;
            all_lo = any ? Vec3{std::min(all_lo.x, p.lo.x), std::min(all_lo.y, p.lo.y), std::min(all_lo.z, p.lo.z)} : p.lo;
            all_hi = any ? Vec3{std::max(all_hi.x, p.hi.x), std::max(all_hi.y, p.hi.y), std::max(all_hi.z, p.hi.z)} : p.hi;
            any = true;
            out = out || p.loose;
        }
        if (!glass || !any || !out) continue;
        const PaneShape pane(lo, hi);
        if (!pane.thin()) continue;
        const std::array<usize, 2>& along = pane.along;
        if (shard.empty()) shard.assign(b.pieces.size(), 0);
        std::fill_n(shard.begin() + m.from, m.count, u8{1});
        // The side it stands on the ground by, if it stands upright (bit as below; none: lying flat).
        u8 down = k_anchored;
        float most = 0.7f;
        for (usize a = 0; a < 2; ++a) {
            Vec3 axis{};
            (along[a] == 0 ? axis.x : along[a] == 1 ? axis.y : axis.z) = 1.0f;
            const float up = rotate(t.look.transform.rotation * m.in.rotation, axis).y;
            if (std::fabs(up) > most) {
                most = std::fabs(up);
                down = static_cast<u8>(1u << (2 * a + (up > 0.0f ? 0 : 1)));
            }
        }
        // The standing pieces of the other placements about it, as boxes in the pane's own frame.
        const Quat back = conjugate(m.in.rotation);
        const Vec3 origin{static_cast<float>(m.in.position.x), static_cast<float>(m.in.position.y), static_cast<float>(m.in.position.z)};
        near.clear();
        for (u32 g = 0; g < b.pieces.size(); ++g) {
            if (g == m.from) g += m.count; // (not its own)
            if (g >= b.pieces.size()) break;
            const Broken::Piece& p = b.pieces[g];
            if (!p.collides || p.loose || p.lo.x > all_hi.x + k_frame || p.hi.x < all_lo.x - k_frame || p.lo.y > all_hi.y + k_frame || p.hi.y < all_lo.y - k_frame ||
                p.lo.z > all_hi.z + k_frame || p.hi.z < all_lo.z - k_frame) {
                continue;
            }
            const Joined::Member& its = member_of(j, g);
            if (its.alone == nullptr || g - its.from >= its.alone->pieces.size()) continue;
            const TurnedBox box = Broken::Own{its.from, its.alone, its.in}.box(g - its.from);
            const Vec3 middle = rotate(back, box.middle - origin);
            const Quat turn = back * box.turn;
            Vec3 half{};
            for (const Vec3& side : {Vec3{box.half.x, 0.0f, 0.0f}, Vec3{0.0f, box.half.y, 0.0f}, Vec3{0.0f, 0.0f, box.half.z}}) {
                const Vec3 to = rotate(turn, side);
                half = half + Vec3{std::fabs(to.x), std::fabs(to.y), std::fabs(to.z)};
            }
            if (pane.by({middle - half, middle + half})) near.push_back({middle - half, middle + half, stuff_of(j.kit.pieces[g].material) == world::Surface::glass});
        }
        // By shard, which of the four sides of the rim hold it (bits: along[0] low, high, along[1] low, high).
        sides.assign(m.count, 0);
        for (u32 k = 0; k < m.count; ++k) {
            const Broken::Piece& p = b.pieces[m.from + k];
            if (!p.collides || p.loose) continue;
            const Broken::Piece& own = m.alone->pieces[k];
            if (j.kit.pieces[m.from + k].anchor) sides[k] |= k_anchored;
            if (p.footing) sides[k] |= down;
            sides[k] |= pane.held_by({own.lo, own.hi}, near);
        }
        // Each part of it left in one piece.
        seen.assign(m.count, 0);
        for (u32 start = 0; start < m.count; ++start) {
            if (seen[start] != 0 || !b.pieces[m.from + start].collides || b.pieces[m.from + start].loose) continue;
            part.clear();
            walk.assign(1, start);
            seen[start] = 1;
            u8 held = 0;
            usize lying = 0;
            while (!walk.empty()) {
                const u32 k = walk.back();
                walk.pop_back();
                part.push_back(k);
                held = static_cast<u8>(held | (sides[k] & 31u));
                lying += (sides[k] & k_backed) != 0 ? 1u : 0u;
                for (const auto& [other, bond] : b.pieces[m.from + k].touching) {
                    if (other < m.from || other >= m.from + m.count || seen[other - m.from] != 0 || b.pieces[other].loose || b.gave(bond)) continue;
                    seen[other - m.from] = 1;
                    walk.push_back(other - m.from);
                }
            }
            if ((held & k_anchored) != 0 || std::popcount(held) != 1 || lying * 2 >= part.size()) continue;
            for (const u32 k : part) {
                const Broken::Piece& own = m.alone->pieces[k];
                if (pane.past_strip({own.lo, own.hi}, held)) let_go.push_back(m.from + k);
            }
        }
    }
    return let_go;
}

// A window that is one piece of a kit of other stuff (a wall with its pane in one kit), struck at some point of
// it: its shards (the pieces cut from it) are no part of what stands, so what the blow left is held here
// by the same rule, read from the standing pieces about it and the fixed things past its edge. Gives the
// shards that stay where they are. None: not such a pane, or not struck at a point (a blast, a fire, a wall
// gone from round it take all of it). Asked again once it is split (`left`: where its shards are): of those
// still in the frame, the ones it holds yet.
std::vector<u32> ScenePhysics::hold_shards(const Tracked& t, const world::Kit& kit, u32 pane_piece, const Vec3& push, bool cracked, std::span<const PiecePose> left) const {
    const Broken& b = *t.broken;
    const std::vector<u32>& shards = b.pieces[pane_piece].children;
    std::vector<u32> stay;
    const bool again = b.pieces[pane_piece].split;
    if ((!again && m_struck_at.empty()) || shards.size() < 3 || stuff_of(kit.pieces[pane_piece].material) != world::Surface::glass) return stay;
    // The shards as boxes in the pane's own frame.
    const world::Transform place = piece_place(t.look.transform, kit.pieces[pane_piece].transform);
    const Quat back = conjugate(place.rotation);
    const auto here = [&](const DVec3& at) {
        const DVec3 off = at - place.position;
        return rotate(back, Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
    };
    const auto boxed = [&](u32 i) {
        world::Transform at = piece_place(t.look.transform, kit.pieces[i].transform);
        const Vec3 to = here(at.position);
        at.position = {static_cast<double>(to.x), static_cast<double>(to.y), static_cast<double>(to.z)};
        at.rotation = back * at.rotation;
        const Box box = lying_box(kit.pieces[i], at);
        const Vec3 middle{static_cast<float>(box.middle.x), static_cast<float>(box.middle.y), static_cast<float>(box.middle.z)};
        return Beside{middle - box.half, middle + box.half};
    };
    std::vector<Beside> own;
    own.reserve(shards.size());
    Vec3 lo{}, hi{};
    for (const u32 i : shards) {
        if (stuff_of(kit.pieces[i].material) != world::Surface::glass || !b.pieces[i].children.empty() || (!again && b.pieces[i].loose)) return stay;
        const Beside box = boxed(i);
        lo = own.empty() ? box.lo : Vec3{std::min(lo.x, box.lo.x), std::min(lo.y, box.lo.y), std::min(lo.z, box.lo.z)};
        hi = own.empty() ? box.hi : Vec3{std::max(hi.x, box.hi.x), std::max(hi.y, box.hi.y), std::max(hi.z, box.hi.z)};
        own.push_back(box);
    }
    const PaneShape pane(lo, hi);
    if (!pane.thin()) return stay;
    // What the blows on it take: as far as the cracks run (loosen's reach), from where they met it.
    const float reach = shatter_reach(world::Surface::glass) * std::sqrt(std::max(length(push), k_bullet_push) / k_bullet_push);
    std::vector<u8> out(shards.size(), 0);
    bool struck = again;
    for (usize k = 0; again && k < shards.size(); ++k) {
        const auto pose = std::lower_bound(left.begin(), left.end(), shards[k], [](const PiecePose& q, u32 i) { return q.piece < i; });
        out[k] = pose != left.end() && pose->piece == shards[k] && b.pieces[shards[k]].lying() && in_frame(t, kit, *pose) ? 0 : 1;
    }
    std::vector<std::pair<Vec3, Vec3>> blows; // (where, and the nearest of the pane to it)
    for (const DVec3& at : again ? std::span<const DVec3>() : std::span<const DVec3>(m_struck_at)) {
        const Vec3 p = here(at);
        blows.push_back({p, {std::clamp(p.x, lo.x, hi.x), std::clamp(p.y, lo.y, hi.y), std::clamp(p.z, lo.z, hi.z)}});
    }
    if (cracked && !blows.empty()) { // (cracks ran into it from the pane beside: a bite out of the edge nearest the blow)
        const auto nearest = std::min_element(blows.begin(), blows.end(), [](const auto& x, const auto& y) { return length(x.first - x.second) < length(y.first - y.second); });
        // (No blow of a pane beside it is farther: another thing's.)
        if (length(nearest->first - nearest->second) > length(hi - lo)) return stay;
        blows = {{nearest->second, nearest->second}};
    }
    for (const auto& [p, on] : blows) {
        if (length(p - on) > std::max(reach, 0.1f)) continue; // (another thing's blow)
        struck = true;
        for (usize k = 0; k < own.size(); ++k) {
            const Vec3 nearest{std::clamp(on.x, own[k].lo.x, own[k].hi.x), std::clamp(on.y, own[k].lo.y, own[k].hi.y), std::clamp(on.z, own[k].lo.z, own[k].hi.z)};
            if (length((own[k].lo + own[k].hi) * 0.5f - p) <= reach || length(nearest - on) < 0.01f) out[k] = 1;
        }
    }
    if (!struck) return stay;
    // What stands about it, of its building and not.
    std::vector<Beside> near;
    const Vec3 far = Vec3{1.0f, 1.0f, 1.0f} * (PaneShape::k_frame + 0.01f);
    const Vec3 all_lo = b.pieces[pane_piece].lo - far, all_hi = b.pieces[pane_piece].hi + far;
    for (u32 g = 0; g < b.pieces.size(); ++g) {
        const Broken::Piece& p = b.pieces[g];
        if (!p.collides || p.loose || p.lo.x > all_hi.x || p.hi.x < all_lo.x || p.lo.y > all_hi.y || p.hi.y < all_lo.y || p.lo.z > all_hi.z || p.hi.z < all_lo.z) continue;
        if (Beside box = boxed(g); pane.by(box)) {
            box.glass = stuff_of(kit.pieces[g].material) == world::Surface::glass;
            near.push_back(box);
        }
    }
    PhysicsWorld::RayFilter not_own;
    not_own.fixed_only = true;
    not_own.accept = [mine = t.body, lies = b.lies](BodyId body, u64) { return body != mine && body != lies; };
    std::vector<u8> sides(shards.size(), 0);
    for (usize k = 0; k < own.size(); ++k) {
        if (out[k] != 0) continue;
        sides[k] = pane.held_by(own[k], near);
        const Vec3 middle = (own[k].lo + own[k].hi) * 0.5f, from = rotate(place.rotation, middle);
        for (usize s = 0; s < 4; ++s) {
            if ((sides[k] & (1u << s)) != 0 || !pane.rim(own[k], s)) continue;
            const usize axis = pane.along[s / 2];
            Vec3 way{};
            (axis == 0 ? way.x : axis == 1 ? way.y : way.z) = s % 2 == 1 ? 1.0f : -1.0f;
            const float to = s % 2 == 1 ? PaneShape::of(hi, axis) - PaneShape::of(middle, axis) : PaneShape::of(middle, axis) - PaneShape::of(lo, axis);
            if (m_physics.raycast(place.position + DVec3{from.x, from.y, from.z}, rotate(place.rotation, way), static_cast<double>(to + PaneShape::k_frame), not_own)) {
                sides[k] |= static_cast<u8>(1u << s);
            }
        }
    }
    // Each part of it left in one piece (its shards touch by their boxes: they have no bonds).
    std::vector<u32> part;
    for (u32 start = 0; start < own.size(); ++start) {
        if (out[start] != 0) continue;
        part.assign(1, start);
        out[start] = 1;
        u8 held = 0;
        usize lying = 0;
        for (usize n = 0; n < part.size(); ++n) {
            const Beside& x = own[part[n]];
            held = static_cast<u8>(held | (sides[part[n]] & 15u));
            lying += (sides[part[n]] & PaneShape::k_backed) != 0 ? 1u : 0u;
            for (u32 k = 0; k < own.size(); ++k) {
                const Beside& y = own[k];
                const Vec3 past = x.lo - y.hi, short_of = y.lo - x.hi;
                if (out[k] != 0 || std::max({past.x, past.y, past.z, short_of.x, short_of.y, short_of.z}) > k_touching) continue;
                out[k] = 1;
                part.push_back(k);
            }
        }
        const bool backed = lying * 2 >= part.size();
        if (held == 0 && !backed) continue;
        for (const u32 k : part) {
            if (backed || std::popcount(held) > 1 || !pane.past_strip(own[k], held)) stay.push_back(shards[k]);
        }
    }
    return stay;
}

bool ScenePhysics::in_frame(const Tracked& t, const world::Kit& kit, const PiecePose& pose) {
    const world::KitPiece& p = kit.pieces[pose.piece];
    if (p.parent == world::k_no_parent || p.parent >= kit.pieces.size() || stuff_of(p.material) != world::Surface::glass || stuff_of(kit.pieces[p.parent].material) != world::Surface::glass) return false;
    return length(pose.at.position - piece_place(t.look.transform, p.transform).position) < 0.005;
}

void ScenePhysics::hold_again() {
    if ((m_hold_again.empty() && m_hold_panes.empty()) || grounds_waiting()) return; // (what holds it may not be there yet)
    const auto broken = [this](world::EntityId id) -> Tracked* {
        const auto it = m_entities.find(id);
        return it == m_entities.end() || it->second.broken == nullptr || it->second.remake || it->second.broken->lies == k_no_body ? nullptr : &it->second;
    };
    // Which windows what went was near.
    for (const auto& [id, near] : std::exchange(m_hold_again, {})) {
        Tracked* t = broken(id);
        const world::Kit* kit = t != nullptr ? find_kit(t->look.kit) : nullptr;
        if (kit == nullptr || near.empty()) continue;
        DVec3 lo = near.front().middle, hi = lo;
        for (const Box& n : near) {
            const DVec3 half{n.half.x, n.half.y, n.half.z};
            const DVec3 a = n.middle - half, z = n.middle + half;
            lo = {std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
            hi = {std::max(hi.x, z.x), std::max(hi.y, z.y), std::max(hi.z, z.z)};
        }
        const DVec3 across = (hi - lo) * 0.5;
        const Box all{(lo + hi) * 0.5, Vec3{static_cast<float>(across.x), static_cast<float>(across.y), static_cast<float>(across.z)}};
        for (const PiecePose& pose : m_piece_poses[id]) {
            if (!t->broken->pieces[pose.piece].lying() || !in_frame(*t, *kit, pose)) continue;
            const u32 pane = kit->pieces[pose.piece].parent;
            if (m_hold_panes.contains({id, pane})) continue;
            const Box box = lying_box(kit->pieces[pose.piece], pose.at);
            if (meet(all, box) && std::any_of(near.begin(), near.end(), [&box](const Box& n) { return meet(n, box); })) m_hold_panes.insert({id, pane});
        }
    }
    // A few of them an update (a tower coming down leaves hundreds), and what is let go of a building at once.
    std::map<world::EntityId, std::vector<u32>> going;
    for (usize n = 0; n < k_hold_panes && !m_hold_panes.empty(); ++n) {
        const auto [id, pane] = m_hold_panes.extract(m_hold_panes.begin()).value();
        const Tracked* t = broken(id);
        const world::Kit* kit = t != nullptr ? find_kit(t->look.kit) : nullptr;
        if (kit == nullptr || pane >= t->broken->pieces.size()) continue;
        const std::vector<PiecePose>& poses = m_piece_poses[id];
        const std::vector<u32> stay = hold_shards(*t, *kit, pane, {}, false, poses);
        for (const u32 c : t->broken->pieces[pane].children) {
            const PiecePose* pose = framed(id, *t, *kit, c);
            if (pose != nullptr && std::find(stay.begin(), stay.end(), c) == stay.end()) going[id].push_back(static_cast<u32>(pose - poses.data()));
        }
    }
    std::vector<Box> from;
    for (auto& [id, pieces] : going) {
        Tracked* t = broken(id);
        if (t == nullptr) continue;
        const world::Kit& kit = *find_kit(t->look.kit);
        const std::vector<PiecePose>& poses = m_piece_poses[id];
        for (const u32 k : pieces) from.push_back(lying_box(kit.pieces[poses[k].piece], poses[k].at));
        drop_from(id, *t, kit, pieces);
    }
    let_go(std::move(from)); // (what lay on it)
}

const PiecePose* ScenePhysics::framed(world::EntityId id, const Tracked& t, const world::Kit& kit, u32 piece) const {
    if (t.broken == nullptr || piece >= t.broken->pieces.size() || !t.broken->pieces[piece].lying()) return nullptr;
    const auto poses = m_piece_poses.find(id);
    if (poses == m_piece_poses.end()) return nullptr;
    const auto pose = std::lower_bound(poses->second.begin(), poses->second.end(), piece, [](const PiecePose& q, u32 i) { return q.piece < i; });
    return pose != poses->second.end() && pose->piece == piece && in_frame(t, kit, *pose) ? &*pose : nullptr;
}

usize ScenePhysics::knock_out(world::EntityId id, const KnockedOut& blow) {
    const auto it = m_entities.find(id);
    const world::Kit* kit = it != m_entities.end() && !it->second.remake ? find_kit(it->second.look.kit) : nullptr;
    const PiecePose* met = kit != nullptr ? framed(id, it->second, *kit, blow.piece) : nullptr;
    if (met == nullptr) return 0; // (another blow of these took it)
    Tracked& t = it->second;
    const std::shared_ptr<Broken> keep = t.broken;
    const Broken& b = *keep;
    const std::vector<PiecePose>& poses = m_piece_poses[id];
    const DVec3 at = blow.at.value_or(lying_box(kit->pieces[blow.piece], met->at).middle);
    const float reach = shatter_reach(world::Surface::glass) * std::sqrt(std::max(length(blow.push), k_bullet_push) / k_bullet_push);
    std::vector<std::pair<double, u32>> out; // (how far, the pose)
    for (const u32 c : b.pieces[kit->pieces[blow.piece].parent].children) {
        const PiecePose* pose = framed(id, t, *kit, c);
        if (pose == nullptr) continue;
        const double far = c == blow.piece ? 0.0 : length(lying_box(kit->pieces[c], pose->at).middle - at);
        if (far <= static_cast<double>(reach)) out.push_back({far, static_cast<u32>(pose - poses.data())});
    }
    std::sort(out.begin(), out.end());
    const usize most = m_settings.max_loose - m_settings.max_loose / 4;
    if (const usize want = m_piece_bodies.size() + out.size(); want > most) retire_still(want - most);
    const usize room = most > m_piece_bodies.size() ? most - m_piece_bodies.size() : 0;
    const usize awake = 2 * static_cast<usize>(m_physics.stats().active);
    std::vector<u32> bodied, dropped, down;
    std::vector<Box> from;
    for (const auto& [far, k] : out) {
        const u32 piece = poses[k].piece;
        down.push_back(piece);
        from.push_back(lying_box(kit->pieces[piece], poses[k].at));
        (bodied.size() < room && worth_body(std::cbrt(b.pieces[piece].volume), awake + 2 * bodied.size()) ? bodied : dropped).push_back(k);
    }
    std::vector<Box>& near = m_hold_again[id];
    near.insert(near.end(), from.begin(), from.end());
    free_lying(id, t, *kit, bodied, dropped);
    for (const auto& [far, k] : out) {
        const BodyId body = b.pieces[poses[k].piece].body;
        if (body != k_no_body) m_physics.set_velocity(body, blow.push * (1.0f - 0.8f * static_cast<float>(far) / reach), {});
    }
    std::sort(down.begin(), down.end());
    tell_torn(id, b, down, true, t.look.transform);
    let_go(std::move(from)); // (what lay on it)
    return down.size();
}

usize ScenePhysics::loosen(world::EntityId id, Tracked& t, const std::vector<std::pair<u32, Vec3>>& pushes, bool given, bool crumbles) {
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr || !kit->breakable || t.look.shape != world::Shape::kit) return 0;
    // Its kit changed and it waits to be made again: its pieces (and parts)
    // are the old kit's, not `kit`'s.
    if (t.remake) return 0;
    // Of a building made of several placements: it breaks as that.
    if (!is_joined(id) && (given || !pushes.empty())) {
        if (const world::EntityId in = join(id); in != id) {
            std::vector<std::pair<u32, Vec3>> there;
            for (const auto& [piece, velocity] : pushes) {
                if (piece < kit->pieces.size()) there.push_back({t.from + piece, velocity});
            }
            return loosen(in, m_entities.at(in), there, given, crumbles);
        }
    }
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
    // What shatters does not keep to the one piece struck: the cracks run on through what is of
    // the same stuff and joined to it, farther for a harder blow.
    const usize struck = newly.size();
    const std::vector<u8> struck_one = named; // (the rest of those named: cracks reached them)
    std::vector<u32> seen; // by which of those struck last (1 on)
    for (usize s = 0; s < struck; ++s) {
        const u32 from = newly[s];
        const world::Surface surface = stuff_of(kit->pieces[from].material);
        float reach = shatter_reach(surface);
        if (!(reach > 0.0f)) continue;
        const auto middle = [&](u32 i) { return (b.pieces[i].lo + b.pieces[i].hi) * 0.5f; };
        // (A pane cut into few large shards: past the next one at the least. Whole panes side by
        // side are no shards.)
        if (kit->pieces[from].shape == world::Shape::mesh) {
            const Vec3 size = b.pieces[from].hi - b.pieces[from].lo;
            reach = std::max(reach, (surface == world::Surface::glass ? 1.0f : 0.0f) * std::max({size.x, size.y, size.z}));
        }
        reach *= std::sqrt(length(push[from]) / k_bullet_push);
        const Vec3 hit = push[from];
        seen.resize(b.pieces.size(), 0);
        const u32 mark = static_cast<u32>(s) + 1;
        seen[from] = mark;
        std::vector<u32> run{from};
        while (!run.empty()) {
            const u32 i = run.back();
            run.pop_back();
            for (const auto& [j, bond] : b.pieces[i].touching) {
                const Broken::Piece& p = b.pieces[j];
                if (seen[j] == mark || !p.collides || p.loose || b.gave(bond) || stuff_of(kit->pieces[j].material) != surface) continue;
                seen[j] = mark;
                const float away = length(middle(j) - middle(from));
                if (away > reach) continue;
                run.push_back(j);
                // (Of several blows on one pane the hardest there throws it, in whatever order they come.)
                const Vec3 thrown = hit * (1.0f - 0.8f * away / reach);
                if (named[j] == 0) newly.push_back(j);
                else if (dot(push[j], push[j]) >= dot(thrown, thrown)) continue;
                named[j] = 1;
                push[j] = thrown;
            }
        }
    }
    for (const u32 i : newly) b.pieces[i].loose = true;
    // (Also as bonds give with no blow, and for what a kept game left broken: any of it out.)
    bool pane = false; // (what a pane lets go falls shard by shard, not as a slab of glass in one piece)
    if (!is_joined(id) && (!newly.empty() || std::any_of(b.pieces.begin(), b.pieces.end(), [](const Broken::Piece& p) { return p.loose; }))) {
        if (const std::optional<std::vector<u32>> let_go = hold_pane(t, *kit)) {
            pane = true;
            for (const u32 i : *let_go) {
                b.pieces[i].loose = true;
                newly.push_back(i);
            }
        }
    }
    // What still stands on the ground through touching pieces; the rest falls.
    std::vector<u8> held;
    std::vector<u32> walk;
    const auto fall = [&] {
        held.assign(b.pieces.size(), 0);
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
    };
    fall();
    // The panes of a joined building, by what is left standing about them (hold_pane's rule); what hung
    // on the glass they let go falls with it.
    std::vector<u8> shard; // (the pieces of such panes: they fall shard by shard)
    if (const auto joined = is_joined(id) ? m_joined.find(id) : m_joined.end(); joined != m_joined.end()) {
        const std::vector<u32> let_go = hold_joined_panes(t, joined->second, shard);
        for (const u32 i : let_go) {
            b.pieces[i].loose = true;
            newly.push_back(i);
        }
        if (!let_go.empty()) fall();
    }
    // (What is not there any more is not seen to fall. Those struck stay the first of the rest.)
    const usize struck_here = static_cast<usize>(std::count_if(newly.begin(), newly.begin() + static_cast<std::ptrdiff_t>(struck), [&b](u32 i) { return !b.pieces[i].away; }));
    std::erase_if(newly, [&b](u32 i) {
        if (b.pieces[i].away) b.pieces[i].split = true;
        return b.pieces[i].away;
    });
    if (newly.empty()) return 0; // (bonds gave, and what they held hangs on by others)
    if (b.lies != k_no_body) { // (what lies or hangs by those is loose with them)
        std::vector<Box> by;
        for (const u32 i : newly) by.push_back(lying_box(kit->pieces[i], piece_place(t.look.transform, kit->pieces[i].transform)));
        wake_kept(id, t, by);
        std::vector<Box>& near = m_hold_again[id]; // (and the glass left in a frame that lost a part)
        near.insert(near.end(), by.begin(), by.end());
    }
    // A piece cut into smaller ones (a pre-cut file's levels) comes loose as them: it is split
    // (drawn no more, no body) and its children fall in its place, thrown as it would have been.
    // One level a blow: a child with children of its own comes loose whole (it breaks again when
    // struck again).
    // What nobody struck and still holds together falls as it is, a slab of wall, the top of a
    // tower: one body, coming apart as it lands (break_loose).
    std::vector<std::vector<u32>> chunks;
    if (m_settings.chunks) {
        std::vector<u32> fell;
        const Vec3 down = rotate(conjugate(t.look.transform.rotation), Vec3{0.0f, -1.0f, 0.0f});
        for (const u32 i : newly) {
            if (named[i] == 0 && !pane && (shard.empty() || shard[i] == 0)) fell.push_back(i);
        }
        std::sort(fell.begin(), fell.end());
        // (A steel post knocked over, not away, bends over with what it carries, if that is little: one
        // struck is not a length of it kicked out from under the rest.)
        if (struck <= k_bent_over && kit->bend > 0.0f && m_settings.max_bends > 0) {
            // (All of them looked at together, in whatever order they were struck.)
            std::vector<u32> posts;
            for (usize s = 0; s < struck_here; ++s) {
                const u32 i = newly[s];
                if (kit->pieces[i].material.surface != world::Surface::metal || !(length(push[i]) < k_bent_under) || !b.pieces[i].children.empty() ||
                    !is_post(b, i, down)) {
                    continue;
                }
                posts.push_back(i);
            }
            if (!posts.empty()) {
                std::sort(posts.begin(), posts.end());
                std::vector<u32> with;
                std::merge(fell.begin(), fell.end(), posts.begin(), posts.end(), std::back_inserter(with));
                std::vector<u32> bent;
                for (const std::vector<u32>& g : joined(b, with, down * -1.0f)) {
                    float all = 0.0f, own = 0.0f;
                    for (const u32 j : g) {
                        all += mass_of(*kit, b, j);
                        if (std::binary_search(posts.begin(), posts.end(), j)) own += mass_of(*kit, b, j);
                    }
                    if (g.size() < 2 || all > k_bent_carries * own) continue;
                    for (const u32 j : g) {
                        if (std::binary_search(posts.begin(), posts.end(), j)) bent.push_back(j);
                    }
                }
                fell.insert(fell.end(), bent.begin(), bent.end());
                std::sort(fell.begin(), fell.end());
            }
        }
        // What tears off a building leaves a ragged edge: of a big piece going down, some of the slabs
        // and girders held at their ends by what stands stay there, bent, as the rest goes on.
        usize ragged = 0;
        const auto stays = [&](u32 i) {
            if (ragged >= k_most_ragged || ((i * 2654435761u) >> 16) % 100u >= k_ragged_share) return false;
            for (const auto& [j, bond] : b.pieces[i].touching) {
                if (held[j] == 0 || !(b.bend_of(*kit, i) > 0.0f) || !hangs_out(*kit, b, bond, i, down)) continue;
                ++ragged;
                return true;
            }
            return false;
        };
        const bool tears = kit->bend > 0.0f && m_physics.hinges() < m_settings.max_bends;
        for (std::vector<u32>& g : joined(b, fell, down * -1.0f)) {
            if (g.size() < 2) continue;
            if (!tears || g.size() < k_big_tear) {
                chunks.push_back(std::move(g));
                continue;
            }
            std::vector<u32> rest;
            for (const u32 i : g) {
                if (!stays(i)) rest.push_back(i);
            }
            if (rest.size() == g.size()) {
                chunks.push_back(std::move(g));
                continue;
            }
            for (std::vector<u32>& part : joined(b, rest, down * -1.0f)) {
                if (part.size() > 1) chunks.push_back(std::move(part));
            }
        }
    }
    std::vector<u8> in_chunk(b.pieces.size(), 0);
    for (const std::vector<u32>& g : chunks) {
        for (const u32 i : g) in_chunk[i] = 1;
    }
    std::vector<u32> split;
    std::vector<u32> stay; // shards of windows that stay in their frames
    const Vec3 level = rotate(conjugate(t.look.transform.rotation), Vec3{0.0f, -1.0f, 0.0f});
    const usize first_level = newly.size();
    for (usize k = 0; k < first_level; ++k) {
        const u32 i = newly[k];
        if (in_chunk[i] != 0) continue;
        if (b.pieces[i].children.empty()) continue;
        // (Nobody struck it and it hangs on by its end: whole, till something breaks it.)
        if (named[i] == 0 && b.bend_of(*kit, i) > 0.0f && m_physics.hinges() < m_settings.max_bends &&
            std::any_of(b.pieces[i].touching.begin(), b.pieces[i].touching.end(), [&](const auto& to) { return held[to.first] != 0 && hangs_out(*kit, b, to.second, i, level); })) {
            continue;
        }
        // (A window struck at a point: what its frame holds stays, lying where it is.)
        const usize had = stay.size();
        if (named[i] != 0 && !crumbles) {
            for (const u32 c : hold_shards(t, *kit, i, push[i], struck_one[i] == 0, {})) stay.push_back(c);
            for (usize n = had; n < stay.size(); ++n) b.pieces[stay[n]].loose = b.pieces[stay[n]].rubble = b.pieces[stay[n]].rests = true;
        }
        b.pieces[i].split = true;
        split.push_back(i);
        for (const u32 c : b.pieces[i].children) {
            if (b.pieces[c].loose) continue;
            b.pieces[c].loose = true;
            push[c] = push[i];
            if (crumbles) named[c] = named[i];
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
    // (Over the cap, as after it was lowered: those too many as well.)
    if (const usize want = m_piece_bodies.size() + std::min<usize>(wanted, m_settings.max_loose); want > m_settings.max_loose) {
        retire_still(want - m_settings.max_loose);
    }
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
        // (Of those a blow bent over: how it goes, over its foot.)
        float foot = std::numeric_limits<float>::max(), top = -foot;
        Shove shove;
        for (const u32 i : g) {
            shove.add(named[i] != 0 ? push[i] : Vec3{}, mass_of(*kit, b, i));
            foot = std::min(foot, b.pieces[i].lo.y);
            top = std::max(top, b.pieces[i].hi.y);
        }
        const Vec3 thrown = shove.speed();
        d.linear_velocity = thrown;
        d.angular_velocity = Vec3{thrown.z, 0.0f, -thrown.x} * (1.0f / std::max(0.5f, 0.5f * (top - foot)));
        shapes.push_back(m_physics.prepare(d));
        descs.push_back(std::move(d));
        fallen.push_back(&g);
        for (const u32 i : g) poses.push_back({i, piece_place(t.look.transform, kit->pieces[i].transform), 0, 0, false});
        m_settling.insert(id);
    }
    // (The biggest first: with little room it is the chips that go without.)
    std::vector<u32> alone;
    for (const u32 i : newly) {
        if (in_chunk[i] == 0) alone.push_back(i);
    }
    std::stable_sort(alone.begin(), alone.end(), [&b](u32 x, u32 y) { return b.pieces[x].volume > b.pieces[y].volume; });
    const usize awake = m_physics.stats().active + fallen.size();
    for (const u32 i : alone) {
        const world::KitPiece& p = kit->pieces[i];
        const world::Transform at = piece_place(t.look.transform, p.transform);
        if ((crumbles && named[i] != 0) || !near_camera(at) || fallen.size() + bodied.size() >= room || !worth_body(std::cbrt(b.pieces[i].volume), awake + bodied.size())) {
            rubbled.push_back(i);
            continue;
        }
        PreparedShape shape;
        BodyDesc d = loose_body(id, *kit, b, std::span<const u32>(&i, 1), t.look.transform, hulls.get(), shape);
        // Not into what still stands beside it, over it or under it, nor into the ground: pressed there it
        // would stick in its hole however hard it was struck. It goes with what is left of the push.
        if (const float fast = length(push[i]); fast > k_clears) {
            Vec3 open = rotate(conjugate(t.look.transform.rotation), push[i]);
            for (const auto& [j, bond] : b.pieces[i].touching) {
                if (b.pieces[j].loose) continue;
                const u8 n = b.frame->bonds[bond].axis;
                float& along = n == 0 ? open.x : n == 1 ? open.y : open.z;
                const Vec3 to = b.frame->bonds[bond].at * 2.0f - b.pieces[i].lo - b.pieces[i].hi;
                if (along * (n == 0 ? to.x : n == 1 ? to.y : to.z) > 0.0f) along = 0.0f;
            }
            if (const float into = dot(open, level); b.pieces[i].footing && into > 0.0f) open = open - level * into;
            if (length(open) > k_goes_on * fast) push[i] = rotate(t.look.transform.rotation, open);
        }
        d.linear_velocity = push[i];
        // Knocked over as well as away: turning about the level axis across
        // the push, as fast as the push would tip something its height (a
        // wall knocked out topples rather than stand balanced on its end).
        const float tall = std::max(0.5f, 0.5f * (b.pieces[i].hi.y - b.pieces[i].lo.y));
        const Vec3 tip{push[i].z, 0.0f, -push[i].x}; // up x push
        // (Not a pillar under what still stands, nor a panel struck hard: turned there it jams, and stays. It goes out from under.)
        const bool capped = (is_post(b, i, level) || length(push[i]) > k_clears) && std::any_of(b.pieces[i].touching.begin(), b.pieces[i].touching.end(), [&](const auto& to) {
            return !b.pieces[to.first].loose && b.pieces[to.first].lo.y > b.pieces[i].hi.y - 2.0f * k_touching;
        });
        if (!capped) d.angular_velocity = tip * (1.0f / tall);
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
            const float foot = foot_of(id, t, g->front());
            float under = 0.0f;
            for (const u32 i : *g) {
                for (const auto& [to, bond] : b.pieces[i].touching) {
                    if (!b.pieces[to].loose || b.pieces[to].hi.y > b.pieces[i].lo.y + 2.0f * k_touching || std::binary_search(g->begin(), g->end(), to)) continue;
                    under = std::max(under, b.pieces[i].lo.y - foot);
                }
            }
            // (Over something lower than half its own pieces it only settles.)
            float size = 0.0f;
            float high = foot;
            for (const u32 i : *g) {
                const Vec3 extent = b.pieces[i].hi - b.pieces[i].lo;
                // (Their middle side: a wall panel's height, whichever way it is long.)
                const float middle = std::max(std::min(extent.x, extent.y), std::min(std::max(extent.x, extent.y), extent.z));
                size += middle / static_cast<float>(g->size());
                high = std::max(high, b.pieces[i].hi.y);
            }
            if (chunk != nullptr && under >= 0.5f * size) {
                chunk->tall = 0.5 * static_cast<double>(high - foot);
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
        const world::Transform at = piece_place(t.look.transform, kit->pieces[i].transform);
        const bool flies = near_camera(at) && m_flying < m_settings.max_flying;
        Flight f = come_down(id, kit->pieces[i], at, push[i], i, t.look.transform.position.y + foot_of(id, t, i), flies);
        poses.push_back({i, flies ? at : f.end, flies ? 0 : PiecePose::k_still, 0, false});
        if (flies) {
            m_flights[id].push_back(std::move(f));
            ++m_flying;
        }
    }
    // What a save has hanging where it broke off (it keeps no more than where a piece was) comes down once
    // what it hung from goes.
    constexpr double k_lies = 0.15; // m over where it would come to lie
    const auto place_of = [&](u32 i) { return piece_place(t.look.transform, kit->pieces[i].transform).position; };
    std::vector<std::pair<u32, DVec3>> off; // (where it was)
    for (const u32 i : newly) off.push_back({i, place_of(i)});
    bool lifted = false; // out of what lies as one body
    // (And what hung from that in turn.)
    for (usize n = 0; m_kept > 0 && n < off.size(); ++n) {
        const auto [from, was_at] = off[n];
        const std::vector<std::pair<u32, u32>>& touching = b.pieces[from].touching;
        for (const auto& [i, bond] : touching) {
            if (!b.pieces[i].kept || b.pieces[i].split) continue;
            const auto pose = std::find_if(poses.begin(), poses.end(), [i](const PiecePose& q) { return q.piece == i; });
            if (pose == poses.end()) continue;
            // (By it still, as far as they can be with one hung on the other.)
            const float by = length(b.pieces[i].hi - b.pieces[i].lo) + length(b.pieces[from].hi - b.pieces[from].lo);
            if (length(pose->at.position - was_at) > 0.6 * static_cast<double>(by)) continue;
            const bool flies = near_camera(pose->at) && m_flying < m_settings.max_flying;
            Flight f = come_down(id, kit->pieces[i], pose->at, {}, i, t.look.transform.position.y + foot_of(id, t, i), flies);
            if (pose->at.position.y - f.end.position.y < k_lies) continue; // (on something already)
            b.pieces[i].kept = false;
            b.pieces[i].rubble = true;
            lifted = true;
            --m_kept;
            ++m_rubble;
            off.push_back({i, pose->at.position});
            if (!flies) {
                pose->at = f.end;
                continue;
            }
            m_flights[id].push_back(std::move(f));
            ++m_flying;
            pose->still = 0;
        }
    }
    for (const u32 i : stay) poses.push_back({i, piece_place(t.look.transform, kit->pieces[i].transform), PiecePose::k_still, 0, false});
    m_rubble += static_cast<u32>(stay.size());
    if (!stay.empty() || (lifted && b.lies != k_no_body)) lay_kept(id, t, *kit, true);
    if (const auto flights = m_flights.find(id); flights != m_flights.end()) {
        std::sort(flights->second.begin(), flights->second.end(), [](const Flight& x, const Flight& y) { return x.piece < y.piece; });
        m_settling.insert(id);
    }
    for (const u32 i : split) {
        poses.push_back({i, piece_place(t.look.transform, kit->pieces[i].transform), PiecePose::k_still, 0, true});
    }
    std::sort(poses.begin(), poses.end(), [](const PiecePose& x, const PiecePose& y) { return x.piece < y.piece; });
    std::vector<u32> down = newly;
    std::sort(down.begin(), down.end());
    tell_torn(id, b, down, true, t.look.transform);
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
        // (As thick as it is big: a house coming down hides what is behind it, one panel of it does not,
        // and a building of twenty panels throws up twenty of these.)
        const float thick = 1.5f * std::clamp(static_cast<float>(across) / k_dust_whole, 0.2f, 1.0f);
        m_dust->emit(at, r, thick / r, k_dust_rubble, DustSource::rubble, 0.4f * r);
    }
    m_broken.insert(id);
    m_redraw.push_back(id);
    for (usize i = 0; i < named.size(); ++i) named[i] = named[i] != 0 && in_chunk[i] == 0 ? 1 : 0;
    bend(id, t, *kit, down, push, named, t.look.transform.rotation, false);
    mind_bends(id); // (what hung from the standing body hangs from the new one, before any step runs)
    if (any_standing) strain(id);
    // What lay on it (another building's too) and has nothing under it now does not stay up there.
    if (m_laid > 0 || m_kept > 0) {
        std::vector<Box> from;
        for (const u32 i : newly) from.push_back(lying_box(kit->pieces[i], piece_place(t.look.transform, kit->pieces[i].transform)));
        let_go(std::move(from));
    }
    return newly.size();
}

void ScenePhysics::fly_on() {
    if (m_perched.empty() && m_unperched.empty()) return;
    for (auto it = m_perched.begin(); it != m_perched.end();) {
        if (m_by_body.contains(it->first)) {
            ++it;
            continue;
        }
        m_unperched.insert(m_unperched.end(), it->second.begin(), it->second.end());
        it = m_perched.erase(it);
    }
    if (m_unperched.empty()) return;
    // (What is being made again, whole or as a save has it, is waited for, not for ever.)
    if (!entities_waiting()) m_unperched_waits = 0;
    else if (m_unperched_waits < k_perch_waits && ++m_unperched_waits < k_perch_waits) return;
    new_rays();
    PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    std::map<world::EntityId, std::vector<Flight>> off; // what flies on, by building
    const auto by_piece = [](const Flight& f, u32 i) { return f.piece < i; };
    usize done = 0;
    for (usize cost = 0; done < m_unperched.size() && done < 8 * k_perch_rays && cost < k_perch_rays; ++done) {
        Perched p = m_unperched[done];
        std::tie(p.of, p.piece) = inside(p.of, p.piece); // (joined since)
        const auto found = m_entities.find(p.of);
        if (found == m_entities.end() || found->second.broken == nullptr || found->second.remake) continue;
        const Tracked& of = found->second;
        const world::Kit* kit = find_kit(of.look.kit);
        if (kit == nullptr || p.piece >= of.broken->pieces.size() || p.piece >= kit->pieces.size()) continue;
        Broken::Piece& piece = of.broken->pieces[p.piece];
        if (!(piece.rubble || piece.kept) || piece.split || piece.body != k_no_body) continue;
        std::vector<PiecePose>& poses = m_piece_poses[p.of];
        const auto pose = std::lower_bound(poses.begin(), poses.end(), p.piece, [](const PiecePose& q, u32 i) { return q.piece < i; });
        if (pose == poses.end() || pose->piece != p.piece) continue;
        std::vector<Flight>* flights = nullptr;
        if (const auto some = m_flights.find(p.of); some != m_flights.end()) flights = &some->second;
        const auto flown = flights != nullptr ? std::lower_bound(flights->begin(), flights->end(), p.piece, by_piece) : std::vector<Flight>::iterator{};
        const bool flying = flights != nullptr && flown != flights->end() && flown->piece == p.piece;
        const DVec3 to = flying ? flown->end.position : pose->at.position;
        if (to.x != p.at.x || to.y != p.at.y || to.z != p.at.z) continue; // (it has gone elsewhere since)
        ++cost;
        if (const std::optional<RayHit> hit = m_physics.raycast({to.x, std::max(to.y, p.floor) + 0.1, to.z}, {0.0f, -1.0f, 0.0f},
                                                               std::max(to.y - p.floor, 0.0) + 0.3, fixed)) {
            p.looked = true;
            p.floor = hit->point.y;
            if (m_by_body.contains(hit->body)) m_perched[hit->body].push_back(p);
            continue;
        }
        if (!p.looked) continue; // (as a save has it, on nothing: left so)
        if (piece.kept) {
            piece.kept = false;
            piece.rubble = true;
            --m_kept;
            ++m_rubble;
        }
        cost += 3; // (to come down takes as many more)
        const bool flies = flying || m_flying < m_settings.max_flying;
        if (p.raises > 0.0f) { // (nor does it lie on itself)
            std::vector<std::pair<Heap, float>>& given = m_heaped[p.of];
            for (i64 x = 0; x < p.wide; ++x) {
                for (i64 z = 0; z < p.wide; ++z) {
                    const Heap covered{p.on.x + x - p.wide / 2, p.on.y, p.on.z + z - p.wide / 2};
                    const auto heap = m_heaps.find(covered);
                    if (heap == m_heaps.end()) continue;
                    if ((heap->second -= p.raises) < 1.0e-3f) m_heaps.erase(heap);
                    given.push_back({covered, -p.raises});
                }
            }
        }
        Flight f = come_down(p.of, kit->pieces[p.piece], pose->at, {}, p.piece, of.look.transform.position.y + foot_of(p.of, of, p.piece), flies);
        pose->creeping = 0;
        pose->still = flies ? 0 : PiecePose::k_still;
        if (flying) *flown = std::move(f);
        else if (flies) off[p.of].push_back(std::move(f));
        else pose->at = f.end;
        m_settling.insert(p.of);
        m_redraw.push_back(p.of);
    }
    m_unperched.erase(m_unperched.begin(), m_unperched.begin() + static_cast<std::ptrdiff_t>(done));
    for (auto& [id, more] : off) {
        const auto before = [](const Flight& x, const Flight& y) { return x.piece < y.piece; };
        std::stable_sort(more.begin(), more.end(), before);
        more.erase(std::unique(more.begin(), more.end(), [](const Flight& x, const Flight& y) { return x.piece == y.piece; }), more.end());
        m_flying += more.size();
        std::vector<Flight>& all = m_flights[id];
        const auto had = static_cast<std::ptrdiff_t>(all.size());
        all.insert(all.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        std::inplace_merge(all.begin(), all.begin() + had, all.end(), before);
    }
}

// Placements that touch, broken as one building.

void ScenePhysics::take_near(world::EntityId id, Tracked& t) {
    if (t.cells.empty()) return;
    for (const world::CellCoord c : t.cells) {
        const auto at = m_near.find(c);
        if (at == m_near.end()) continue;
        std::erase(at->second, id);
        if (at->second.empty()) m_near.erase(at);
    }
    t.cells.clear();
    ++m_near_version;
}

void ScenePhysics::put_near(world::EntityId id, Tracked& t) {
    take_near(id, t);
    if (t.look.shape != world::Shape::kit || t.body == k_no_body) return;
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr || !kit->breakable) return; // (whether it joins is asked as it does: may_join)
    const std::optional<LocalBounds> own = m_physics.local_bounds(t.body);
    if (!own) return;
    const Box at = turned((own->min + own->max) * 0.5f, (own->max - own->min) * 0.5f, t.look.transform);
    const auto cell = [](double v) { return static_cast<i32>(std::floor(std::clamp(v / k_near_cell, -1.0e9, 1.0e9))); };
    const double r = static_cast<double>(k_loose_fit);
    const i32 x0 = cell(at.middle.x - static_cast<double>(at.half.x) - r), x1 = cell(at.middle.x + static_cast<double>(at.half.x) + r);
    const i32 z0 = cell(at.middle.z - static_cast<double>(at.half.z) - r), z1 = cell(at.middle.z + static_cast<double>(at.half.z) + r);
    if (x1 - x0 >= k_most_cells || z1 - z0 >= k_most_cells) return;
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) {
            t.cells.push_back({x, z});
            m_near[{x, z}].push_back(id);
        }
    }
    ++m_near_version;
}

ScenePhysics::Box ScenePhysics::turned(const Vec3& middle, const Vec3& half, const world::Transform& at) {
    const Vec3 to = rotate(at.rotation, middle);
    const Vec3 x = abs3(rotate(at.rotation, Vec3{half.x, 0.0f, 0.0f})), y = abs3(rotate(at.rotation, Vec3{0.0f, half.y, 0.0f})),
               z = abs3(rotate(at.rotation, Vec3{0.0f, 0.0f, half.z}));
    return {at.position + DVec3{to.x, to.y, to.z}, x + y + z};
}

bool ScenePhysics::may_join(world::EntityId id) const {
    if (is_joined(id) || world::is_guest(id) || m_edited.contains(id)) return false;
    const auto it = m_entities.find(id);
    if (it == m_entities.end()) return false;
    const Tracked& t = it->second;
    if (t.in != 0 || t.remake || t.body == k_no_body || t.look.shape != world::Shape::kit) return false;
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr || !kit->breakable || !kit->joins) return false;
    // (Broken by itself already, before the rest was there: it goes on by itself. What lies as a save has it may.)
    return t.broken == nullptr || (!m_flights.contains(id) && std::all_of(t.broken->pieces.begin(), t.broken->pieces.end(),
                                                                          [](const Broken::Piece& p) { return p.body == k_no_body; }));
}

std::pair<world::EntityId, u32> ScenePhysics::inside(world::EntityId id, u32 piece) const {
    const auto it = m_entities.find(id);
    if (it == m_entities.end() || it->second.in == 0) return {id, piece};
    const Joined& j = m_joined.at(it->second.in);
    const auto own = std::lower_bound(j.members.begin(), j.members.end(), it->second.from, [](const Joined::Member& m, u32 from) { return m.from < from; });
    if (piece >= own->count) return {it->second.in, std::numeric_limits<u32>::max()}; // (none of its)
    return {it->second.in, it->second.from + piece};
}

std::pair<world::EntityId, u32> ScenePhysics::outside(world::EntityId id, u32 piece) const {
    const auto j = is_joined(id) ? m_joined.find(id) : m_joined.end();
    if (j == m_joined.end()) return {id, piece};
    const std::vector<Joined::Member>& all = j->second.members;
    const auto after = std::upper_bound(all.begin(), all.end(), piece, [](u32 i, const Joined::Member& m) { return i < m.from; });
    const Joined::Member& own = after == all.begin() ? all.front() : *std::prev(after);
    return {own.id, piece - own.from};
}

// A placement about to be one of a building: its pieces as they stand, in the building's frame.
struct ScenePhysics::Joining {
    struct Side {
        Vec3 lo{}, hi{};
        TurnedBox box;
    };
    world::EntityId id = 0;
    Tracked* t = nullptr;
    const world::Kit* kit = nullptr;
    std::shared_ptr<const Broken> alone;
    world::Transform at;
    std::vector<Side> sides; // of its standing pieces
    Vec3 lo{}, hi{};         // round all of them
    void add(const TurnedBox& box) {
        const Vec3 half = abs3(rotate(box.turn, {box.half.x, 0.0f, 0.0f})) + abs3(rotate(box.turn, {0.0f, box.half.y, 0.0f})) + abs3(rotate(box.turn, {0.0f, 0.0f, box.half.z}));
        const Side s{box.middle - half, box.middle + half, box};
        lo = sides.empty() ? s.lo : Vec3{std::min(lo.x, s.lo.x), std::min(lo.y, s.lo.y), std::min(lo.z, s.lo.z)};
        hi = sides.empty() ? s.hi : Vec3{std::max(hi.x, s.hi.x), std::max(hi.y, s.hi.y), std::max(hi.z, s.hi.z)};
        sides.push_back(s);
    }
    static bool near(const Vec3& alo, const Vec3& ahi, const Vec3& blo, const Vec3& bhi) {
        return alo.x <= bhi.x + k_loose_fit && blo.x <= ahi.x + k_loose_fit && alo.y <= bhi.y + k_loose_fit && blo.y <= ahi.y + k_loose_fit &&
               alo.z <= bhi.z + k_loose_fit && blo.z <= ahi.z + k_loose_fit;
    }
    bool touches(const Joining& other) const {
        if (sides.empty() || other.sides.empty() || !near(lo, hi, other.lo, other.hi)) return false;
        std::vector<const Side*> close;
        for (const Side& s : other.sides) {
            if (near(s.lo, s.hi, lo, hi)) close.push_back(&s);
        }
        return !close.empty() && std::any_of(sides.begin(), sides.end(), [&](const Side& s) {
            return near(s.lo, s.hi, other.lo, other.hi) &&
                   std::any_of(close.begin(), close.end(), [&s](const Side* c) { return near(s.lo, s.hi, c->lo, c->hi) && boxes_meet(s.box, c->box, k_loose_fit); });
        });
    }
};

ScenePhysics::Joining ScenePhysics::joining(world::EntityId id, const world::Transform& base) {
    Joining p;
    p.id = id;
    p.t = &m_entities.at(id);
    p.kit = find_kit(p.t->look.kit);
    const world::Transform& placed = p.t->look.transform;
    p.alone = p.t->broken != nullptr ? p.t->broken : whole(*p.kit, placed.scale);
    const Quat back = conjugate(base.rotation);
    const DVec3 off = placed.position - base.position;
    const Vec3 to = rotate(back, Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
    p.at = {{to.x, to.y, to.z}, normalize(back * placed.rotation), placed.scale};
    const Broken::Own own{0, p.alone, p.at};
    for (u32 i = 0; i < p.alone->pieces.size(); ++i) {
        if (p.alone->pieces[i].collides && !p.alone->pieces[i].loose) p.add(own.box(i));
    }
    return p;
}

// What those of `seen` (placements to be joined, by id; the ones in `next`, by how far off) touch, and
// what that touches, the nearest over the ground first: whole columns of it, up to as many pieces as are
// one building, `solid` and `count` of which it has.
std::vector<ScenePhysics::Joining> ScenePhysics::gather(std::vector<Joining> first, const world::Transform& base, usize solid, usize count) {
    const auto apart = [&](const Joining& p) {
        const Vec3 middle = rotate(base.rotation, (p.lo + p.hi) * 0.5f);
        return middle.x * middle.x + middle.z * middle.z;
    };
    std::unordered_map<world::EntityId, Joining> seen;
    std::unordered_set<world::EntityId> asked; // (to be joined, or never)
    std::set<std::pair<float, world::EntityId>> next;
    for (Joining& p : first) {
        next.insert({&p == first.data() ? 0.0f : apart(p), p.id});
        asked.insert(p.id);
        const world::EntityId id = p.id;
        seen.emplace(id, std::move(p));
    }
    std::vector<Joining> parts;
    std::vector<world::EntityId> near;
    const usize most = m_settings.joined_pieces;
    while (!next.empty()) {
        const world::EntityId id = next.begin()->second;
        next.erase(next.begin());
        Joining p = std::move(seen.at(id));
        seen.erase(id);
        // (What stands counts, and up to four times as many with what is cut from it.)
        if (solid > 0 && (solid + p.sides.size() > most || count + p.kit->pieces.size() > 4 * most)) break;
        solid += p.sides.size();
        count += p.kit->pieces.size();
        near.clear();
        for (const world::CellCoord c : p.t->cells) {
            const auto at = m_near.find(c);
            if (at == m_near.end()) continue;
            for (const world::EntityId other : at->second) {
                if (!asked.contains(other)) near.push_back(other);
            }
        }
        std::sort(near.begin(), near.end());
        near.erase(std::unique(near.begin(), near.end()), near.end());
        for (const world::EntityId other : near) {
            auto there = seen.find(other);
            if (there == seen.end()) {
                if (!may_join(other)) {
                    asked.insert(other);
                    continue;
                }
                there = seen.emplace(other, joining(other, base)).first;
            }
            if (!p.touches(there->second)) continue;
            asked.insert(other);
            next.insert({apart(there->second), other});
        }
        parts.push_back(std::move(p));
    }
    return parts;
}

world::EntityId ScenePhysics::join(world::EntityId id) {
    const auto first = m_entities.find(id);
    if (first == m_entities.end() || is_joined(id)) return id;
    if (first->second.in != 0) return first->second.in;
    if (m_moved.erase(id) != 0) { // (put down against a broken building, and struck)
        adopt(std::span(&id, 1));
        if (first->second.in != 0) return first->second.in;
    }
    if (m_settings.joined_pieces == 0 || first->second.alone == m_near_version || !may_join(id)) return id;
    // Its pieces and its neighbours' in its own frame.
    const world::Transform base{first->second.look.transform.position, normalize(first->second.look.transform.rotation), {1.0f, 1.0f, 1.0f}};
    std::vector<Joining> seed;
    seed.push_back(joining(id, base));
    std::vector<Joining> parts = gather(std::move(seed), base, 0, 0);
    if (parts.size() < 2) {
        first->second.alone = m_near_version;
        return id;
    }
    const world::EntityId in = ++m_joined_next;
    Joined& j = m_joined[in];
    j.kit.name = k_joined_name + std::to_string(in - k_joined_id);
    j.kit.breakable = true;
    m_joined_kits[j.kit.name] = in;
    Tracked& t = m_entities[in];
    t.look = parts.front().t->look;
    t.look.id = in;
    t.look.kit = j.kit.name;
    t.look.transform = base;
    append(in, parts);
    return in;
}

// Placements whose bodies were made just now (streamed in, or put there) are of the broken buildings
// they touch.
void ScenePhysics::adopt(std::span<const world::EntityId> made) {
    if (m_joined.empty() || m_settings.joined_pieces == 0) return;
    std::map<world::EntityId, std::vector<world::EntityId>> into;
    for (const world::EntityId id : made) {
        if (!may_join(id)) continue;
        std::vector<world::EntityId> near;
        for (const world::CellCoord c : m_entities.at(id).cells) {
            const auto at = m_near.find(c);
            if (at == m_near.end()) continue;
            for (const world::EntityId other : at->second) {
                if (m_entities.at(other).in != 0) near.push_back(other);
            }
        }
        std::sort(near.begin(), near.end());
        near.erase(std::unique(near.begin(), near.end()), near.end());
        for (const world::EntityId other : near) {
            const Tracked& of = m_entities.at(other);
            const Tracked& all = m_entities.at(of.in);
            const Joined& j = m_joined.at(of.in);
            const Joined::Member& m = member_of(j, of.from);
            Joining there;
            const Broken::Own own{m.from, m.alone, m.in};
            for (u32 i = 0; i < m.count; ++i) {
                const Broken::Piece& p = all.broken->pieces[m.from + i];
                if (p.collides && !p.loose && !p.away) there.add(own.box(i));
            }
            if (!joining(id, all.look.transform).touches(there)) continue;
            into[of.in].push_back(id);
            break;
        }
    }
    for (const auto& [in, ids] : into) {
        const world::Transform base = m_entities.at(in).look.transform;
        std::vector<Joining> seeds;
        for (const world::EntityId id : ids) {
            if (may_join(id)) seeds.push_back(joining(id, base)); // (else gathered by another building just now)
        }
        if (seeds.empty()) continue;
        const Broken& b = *m_entities.at(in).broken;
        const usize solid = static_cast<usize>(std::count_if(b.pieces.begin(), b.pieces.end(), [](const Broken::Piece& p) { return p.collides && !p.away; }));
        std::vector<Joining> parts = gather(std::move(seeds), base, std::max<usize>(solid, 1), b.pieces.size());
        if (!parts.empty()) append(in, parts);
    }
}

const ScenePhysics::Joined::Member& ScenePhysics::member_of(const Joined& j, u32 piece) {
    const auto after = std::upper_bound(j.members.begin(), j.members.end(), piece, [](u32 i, const Joined::Member& m) { return i < m.from; });
    return after == j.members.begin() ? j.members.front() : *std::prev(after);
}

float ScenePhysics::foot_of(world::EntityId id, const Tracked& t, u32 piece) const {
    const auto j = is_joined(id) ? m_joined.find(id) : m_joined.end();
    return j == m_joined.end() ? t.broken->lowest : member_of(j->second, piece).foot;
}

void ScenePhysics::take_strengths(world::EntityId id, Joined& j) {
    Broken& b = *m_entities.at(id).broken;
    std::vector<float> holds(b.pieces.size());
    b.bends.resize(b.pieces.size());
    j.kit.bend = 0.0f;
    for (Joined::Member& m : j.members) {
        const world::Kit* kit = find_kit(m.kit);
        if (kit != nullptr && kit->pieces.size() == m.count) { // (else made again in a moment, or gone: as it was)
            m.hold = kit->hold;
            m.bend = kit->bend;
            for (u32 i = 0; i < m.count; ++i) j.kit.pieces[m.from + i].strength = world::piece_strength(*kit, i);
        }
        j.kit.bend = std::max(j.kit.bend, m.bend);
        std::fill_n(holds.begin() + m.from, m.count, m.hold);
        std::fill_n(b.bends.begin() + m.from, m.count, m.bend);
    }
    std::vector<float> by_bond;
    by_bond.reserve(b.frame->bonds.size());
    for (const StressBond& k : b.frame->bonds) by_bond.push_back(std::min(holds[k.a], holds[k.b]));
    if (b.frame->holds == by_bond) return;
    const auto frame = std::make_shared<Frame>(); // (a weighing on its way has the old one)
    frame->take_from(*b.frame);
    frame->holds = std::move(by_bond);
    b.frame = frame;
}

// `parts` as the building `in`'s last pieces (its first, when it has none yet): the pieces and bonds it had
// keep their numbers.
void ScenePhysics::append(world::EntityId in, std::vector<Joining>& parts) {
    Joined& j = m_joined.at(in);
    Tracked& t = m_entities.at(in);
    const u32 had = static_cast<u32>(j.kit.pieces.size());
    // Each part's place in it: one that left and is back somewhere else takes the place it had (moved about
    // for minutes it is one placement still); with other pieces than it had, its old ones are gone for good.
    const usize members_had = j.members.size();
    std::vector<usize> slots;
    std::vector<u8> is_new(had, 0);
    usize count = had;
    for (const Joining& p : parts) {
        const u32 its = static_cast<u32>(p.kit->pieces.size());
        const auto had_to = j.members.begin() + static_cast<std::ptrdiff_t>(members_had);
        const auto old = std::find_if(j.members.begin(), had_to, [&p](const Joined::Member& m) { return m.id == p.id; });
        if (old != had_to) {
            m_away.erase(p.id);
            if (old->count == its) {
                std::fill_n(is_new.begin() + old->from, its, u8{1});
                slots.push_back(static_cast<usize>(old - j.members.begin()));
                continue;
            }
            for (u32 i = old->from; i < old->from + old->count; ++i) t.broken->pieces[i].loose = t.broken->pieces[i].split = true;
            old->id = 0;
        }
        slots.push_back(j.members.size());
        Joined::Member& m = j.members.emplace_back();
        m.from = static_cast<u32>(count);
        count += its;
        is_new.resize(count, 1);
    }
    std::vector<u8> new_member(j.members.size(), 0);
    for (const usize n : slots) new_member[n] = 1;
    j.kit.pieces.resize(count);
    auto hulls = std::make_shared<HullShapes>();
    bool any_hulls = false;
    const auto add_hulls = [&](const HullShapes& of, usize from) {
        any_hulls = true;
        std::copy(of.shapes.begin(), of.shapes.end(), hulls->shapes.begin() + static_cast<std::ptrdiff_t>(from));
        std::copy(of.stands.begin(), of.stands.end(), hulls->stands.begin() + static_cast<std::ptrdiff_t>(from));
        std::copy(of.loose.begin(), of.loose.end(), hulls->loose.begin() + static_cast<std::ptrdiff_t>(from));
    };
    hulls->shapes.resize(count);
    hulls->stands.resize(count);
    hulls->loose.resize(count);
    if (const auto before = m_hulls.find(j.kit.name); before != m_hulls.end() && before->second.front().made != nullptr) add_hulls(*before->second.front().made, 0);
    for (usize n = 0; n < parts.size(); ++n) {
        Joining& p = parts[n];
        Joined::Member& m = j.members[slots[n]];
        const u32 from = m.from;
        m.id = p.id;
        m.away = false;
        m.cells = p.t->cells;
        m.count = static_cast<u32>(p.kit->pieces.size());
        m.at = p.t->look.transform;
        m.kit = p.t->look.kit;
        m.alone = p.alone;
        m.in = p.at;
        for (usize i = 0; i < p.kit->pieces.size(); ++i) {
            const world::KitPiece& was = p.kit->pieces[i];
            world::KitPiece& k = j.kit.pieces[from + i];
            k = {};
            k.shape = was.shape;
            // (Of its look only what it is made of: thousands of pieces' maps would be most of the work.)
            k.material.surface = was.material.surface;
            k.material.glass = was.material.glass;
            k.transform = piece_place(p.at, was.transform);
            k.parent = was.parent == world::k_no_parent ? was.parent : was.parent + from;
            k.level = was.level;
            k.whole = was.whole;
            k.hull = was.hull;
            k.hull_parts = was.hull_parts;
            k.support = was.support;
            k.anchor = was.anchor;
        }
        // (Their hulls' shapes as they were made for each: the same here.)
        const std::shared_ptr<HullShapes> made = hull_shapes(*p.kit, p.t->look.transform.scale);
        if (made == nullptr) {
            for (u32 i = from; i < from + m.count; ++i) {
                hulls->shapes[i] = {};
                hulls->stands[i] = {};
                hulls->loose[i] = {};
            }
            continue;
        }
        if (!made->done.load(std::memory_order_acquire)) m_builder.wait(m_hull_builds);
        add_hulls(*made, from);
    }
    hulls->done.store(true, std::memory_order_release);
    m_hulls[j.kit.name] = {Hulls{{1.0f, 1.0f, 1.0f}, any_hulls ? hulls : nullptr}};
    m_whole.erase(j.kit.name);
    std::vector<Broken::Own> owns;
    owns.reserve(j.members.size());
    for (const Joined::Member& m : j.members) owns.push_back({m.from, m.alone, m.in});
    auto fresh = std::make_shared<Broken>(j.kit, world::Transform{}, owns);
    const auto frame = std::make_shared<Frame>();
    frame->blocks = fresh->frame->blocks;
    if (had == 0) {
        frame->take_from(*fresh->frame);
        t.broken = fresh;
    } else {
        // (What it had as it is now, the bends hung from it and all.)
        Broken& b = *t.broken;
        frame->bonds = b.frame->bonds;
        frame->of = b.frame->of;
        frame->seam_of = b.frame->seam_of;
        frame->seam_of.resize(frame->bonds.size(), {Frame::k_by_bounds, 0u});
        std::vector<u32> owned(fresh->frame->of.size(), Frame::k_by_bounds); // (only those the new bonds are of)
        b.pieces.resize(fresh->pieces.size());
        for (u32 i = 0; i < b.pieces.size(); ++i) {
            if (is_new[i] == 0) continue;
            // (What held it where it was holds it no more.)
            for (const auto& [other, bond] : b.pieces[i].touching) {
                if (b.cut.empty()) b.cut.assign(frame->bonds.size(), 0);
                b.cut[bond] = Broken::k_let_go;
                if (is_new[other] == 0) std::erase_if(b.pieces[other].touching, [bond](const auto& k) { return k.second == bond; });
            }
            b.pieces[i] = std::move(fresh->pieces[i]);
            b.pieces[i].touching.clear();
            if (i < b.lying_hulls.size()) b.lying_hulls[i] = {};
        }
        for (usize n = 0; n < fresh->frame->bonds.size(); ++n) {
            const StressBond& k = fresh->frame->bonds[n];
            if (is_new[k.a] == 0 && is_new[k.b] == 0) continue;
            const u32 bond = static_cast<u32>(frame->bonds.size());
            frame->bonds.push_back(k);
            const auto [whose, which] = fresh->frame->seam_of[n];
            if (whose < owned.size() && owned[whose] == Frame::k_by_bounds) {
                owned[whose] = static_cast<u32>(frame->of.size());
                frame->of.push_back(fresh->frame->of[whose]);
            }
            frame->seam_of.push_back({whose < owned.size() ? owned[whose] : Frame::k_by_bounds, which});
            b.pieces[k.a].touching.push_back({k.b, bond});
            b.pieces[k.b].touching.push_back({k.a, bond});
        }
        for (Broken::Piece& p : b.pieces) std::sort(p.touching.begin(), p.touching.end());
        b.lowest = std::min(b.lowest, fresh->lowest);
        b.reach = std::max(b.reach, fresh->reach);
        b.reach_bound = std::max(b.reach_bound, fresh->reach_bound);
        if (!b.lying_hulls.empty()) b.lying_hulls.resize(b.pieces.size());
    }
    Broken& b = *t.broken;
    b.frame = frame;
    find_footing(t, j, new_member, *frame);
    for (usize i = 0; i < b.pieces.size(); ++i) frame->blocks[i].fixed = b.pieces[i].footing;
    // The ground under each: of what stands on it, the lowest under or over that placement.
    struct Plan {
        float x0 = std::numeric_limits<float>::max(), x1 = -std::numeric_limits<float>::max(), z0 = x0, z1 = x1, low = x0;
        bool stands = false;
    };
    std::vector<Plan> plans(j.members.size());
    for (usize n = 0; n < plans.size(); ++n) {
        for (u32 i = j.members[n].from; i < j.members[n].from + j.members[n].count; ++i) {
            const Broken::Piece& p = b.pieces[i];
            if (!p.collides || (p.loose && p.split)) continue;
            Plan& of = plans[n];
            of = {std::min(of.x0, p.lo.x), std::max(of.x1, p.hi.x), std::min(of.z0, p.lo.z), std::max(of.z1, p.hi.z), std::min(of.low, p.lo.y), of.stands || p.footing};
        }
    }
    std::vector<Plan> standing;
    std::copy_if(plans.begin(), plans.end(), std::back_inserter(standing), [](const Plan& p) { return p.stands; });
    for (usize n = 0; n < plans.size(); ++n) {
        constexpr float k_over = 0.3f; // (more than a wall both houses share)
        float foot = std::numeric_limits<float>::max();
        for (const Plan& on : standing) {
            if (std::min(on.x1, plans[n].x1) - std::max(on.x0, plans[n].x0) > std::min(k_over, 0.5f * (plans[n].x1 - plans[n].x0)) &&
                std::min(on.z1, plans[n].z1) - std::max(on.z0, plans[n].z0) > std::min(k_over, 0.5f * (plans[n].z1 - plans[n].z0))) {
                foot = std::min(foot, on.low);
            }
        }
        j.members[n].foot = foot == std::numeric_limits<float>::max() ? b.lowest : foot;
    }
    // What of them is down already, as a save has it or long at rest, and how they were worn; and which
    // part of which body was which piece, for what leans on them (PhysicsWorld::retouch).
    std::vector<BodyId> gone;
    std::vector<std::pair<BodyId, std::vector<u32>>> stood;
    const auto stands_no_more = [&](Tracked& of, std::vector<u32> pieces, u32 from) {
        if (of.body == k_no_body) return;
        if (m_physics.struck_by_strikers(of.body)) {
            for (u32& i : pieces) i += from;
            stood.push_back({of.body, std::move(pieces)});
        }
        gone.push_back(of.body);
        m_by_body.erase(of.body);
        of.body = k_no_body;
    };
    stands_no_more(t, had == 0 ? std::vector<u32>{} : b.standing_parts, 0);
    bool lies = false;
    if (!b.cut.empty()) b.cut.resize(frame->bonds.size(), 0);
    for (usize n = 0; n < parts.size(); ++n) {
        Joining& p = parts[n];
        Tracked& own = *p.t;
        const u32 from = j.members[slots[n]].from;
        stands_no_more(own, own.broken != nullptr ? own.broken->standing_parts : own.body != k_no_body && m_physics.struck_by_strikers(own.body) ? kit_parts(*p.kit, own.look.transform.scale) : std::vector<u32>{}, from);
        if (own.broken != nullptr) {
            const Broken& was = *own.broken;
            for (usize i = 0; i < was.pieces.size(); ++i) {
                Broken::Piece& to = b.pieces[from + i];
                const Broken::Piece& of = was.pieces[i];
                to.loose = of.loose;
                to.rubble = of.rubble;
                to.kept = of.kept;
                to.rests = of.rests;
                to.split = of.split;
                for (const auto& [other, bond] : of.touching) {
                    if (!was.gave(bond)) continue;
                    if (b.cut.empty()) b.cut.assign(frame->bonds.size(), 0);
                    for (const auto& [there, k] : to.touching) {
                        if (there == from + other) b.cut[k] = was.cut[bond];
                    }
                }
            }
            lies = lies || was.lies_lo.x <= was.lies_hi.x; // (chips alone: no body, but they lie there)
            if (was.lies != k_no_body) {
                gone.push_back(was.lies);
                m_by_body.erase(was.lies);
                --m_laid;
            }
            if (const auto poses = m_piece_poses.find(p.id); poses != m_piece_poses.end()) {
                std::vector<PiecePose>& all = m_piece_poses[in];
                for (PiecePose pose : m_piece_poses.at(p.id)) {
                    pose.piece += from;
                    all.push_back(pose);
                }
                std::sort(all.begin(), all.end(), [](const PiecePose& x, const PiecePose& y) { return x.piece < y.piece; });
                m_settling.insert(in);
            }
            if (auto heaped = m_heaped.extract(p.id); !heaped.empty()) {
                std::vector<std::pair<Heap, float>>& to = m_heaped[in];
                to.insert(to.end(), heaped.mapped().begin(), heaped.mapped().end());
            }
            if (auto near = m_hold_again.extract(p.id); !near.empty()) {
                std::vector<Box>& to = m_hold_again[in];
                to.insert(to.end(), near.mapped().begin(), near.mapped().end());
            }
            for (auto pane = m_hold_panes.lower_bound({p.id, 0}); pane != m_hold_panes.end() && pane->first == p.id; pane = m_hold_panes.erase(pane)) {
                m_hold_panes.insert({in, pane->second + from});
            }
            own.broken.reset();
            m_broken.erase(p.id);
        }
        for (const auto& [piece, worn] : own.wear) t.wear.push_back({piece + from, worn});
        own.wear.clear();
        m_worn.erase(p.id);
        m_strains.erase(p.id);
        own.part_pieces.clear();
        own.in = in;
        own.from = from;
    }
    take_strengths(in, j);
    if (!t.wear.empty()) m_worn.insert(in);
    m_broken.insert(in);
    if (lies) lay_kept(in, t, j.kit, b.lies != k_no_body);
    const BodyDesc standing_now = standing_body(in, t, j.kit);
    if (!standing_now.parts.empty()) {
        t.body = m_physics.add(standing_now);
        if (t.body != k_no_body) m_by_body[t.body] = in;
    }
    hand_over(stood, t);
    if (had != 0) {
        mind_bends(in);
        strain(in);
    }
    m_physics.remove_many(gone, false); // (all of it is there still: nothing on it is without)
}

// What leaned on bodies that `t`'s is made in place of leans on it (`stood`: each, and which piece each of
// its parts was).
void ScenePhysics::hand_over(std::vector<std::pair<BodyId, std::vector<u32>>>& stood, const Tracked& t) {
    if (stood.empty() || t.body == k_no_body) return;
    const Broken& b = *t.broken;
    std::vector<u32> part_of(b.pieces.size(), ~0u); // (each piece's first)
    for (u32 k = static_cast<u32>(b.standing_parts.size()); k-- > 0;) part_of[b.standing_parts[k]] = k;
    for (auto& [body, pieces] : stood) {
        u32 last = ~0u, nth = 0; // (a piece of several parts: which of them)
        for (u32& k : pieces) {
            nth = k == last ? nth + 1 : 0;
            last = k;
            const u32 now = part_of[k] == ~0u ? ~0u : part_of[k] + nth;
            k = now < b.standing_parts.size() && b.standing_parts[now] == last ? now : ~0u;
        }
        m_physics.retouch(body, t.body, pieces);
    }
}

void ScenePhysics::join(std::vector<std::pair<world::EntityId, Pushes>>& blows) {
    for (auto& [id, list] : blows) {
        const world::EntityId in = join(id);
        if (in == id) continue;
        for (auto& [piece, push] : list) piece = inside(id, piece).second;
        id = in;
    }
    for (usize k = 0; k < blows.size(); ++k) {
        for (usize n = k + 1; n < blows.size();) {
            if (blows[n].first != blows[k].first) {
                ++n;
                continue;
            }
            blows[k].second.insert(blows[k].second.end(), blows[n].second.begin(), blows[n].second.end());
            blows.erase(blows.begin() + static_cast<std::ptrdiff_t>(n));
        }
    }
}

// What of the building stands on the ground, of its placements from the `from`th on (the others know).
void ScenePhysics::find_footing(Tracked& t, const Joined& of, std::span<const u8> fresh, Frame& frame) {
    Broken& b = *t.broken;
    std::unordered_set<BodyId> own{t.body, b.lies};
    for (const Joined::Member& m : of.members) {
        const auto one = m_entities.find(m.id);
        if (one == m_entities.end()) continue; // (away)
        own.insert(one->second.body);
        if (one->second.broken != nullptr) own.insert(one->second.broken->lies);
    }
    PhysicsWorld::RayFilter not_own;
    not_own.fixed_only = true;
    not_own.accept = [&own](BodyId body, u64) { return !own.contains(body); };
    const Quat& turned_by = t.look.transform.rotation;
    // Under the piece whose own box this is: ground, or something fixed that stands on something else
    // than the building (a terrace, a rock; not the cupboard under the ceiling).
    const auto on_ground = [&](const TurnedBox& box) {
        const Vec3 mid = rotate(turned_by, box.middle);
        const Quat turn = turned_by * box.turn;
        const float half = std::fabs(rotate(turn, {box.half.x, 0.0f, 0.0f}).y) + std::fabs(rotate(turn, {0.0f, box.half.y, 0.0f}).y) + std::fabs(rotate(turn, {0.0f, 0.0f, box.half.z}).y);
        const DVec3 middle = t.look.transform.position + DVec3{mid.x, mid.y, mid.z};
        // (From its top: it may be sunk in the ground.)
        const double top = middle.y + static_cast<double>(half), bottom = middle.y - static_cast<double>(half);
        for (const Vec3& to : {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.7f, 0.0f, 0.7f}, Vec3{-0.7f, 0.0f, 0.7f}, Vec3{0.7f, 0.0f, -0.7f}, Vec3{-0.7f, 0.0f, -0.7f}}) {
            const Vec3 off = rotate(turn, mul3(to, box.half));
            const DVec3 at{middle.x + static_cast<double>(off.x), top, middle.z + static_cast<double>(off.z)};
            const std::optional<RayHit> hit = m_physics.raycast(at, {0.0f, -1.0f, 0.0f}, top - bottom + k_on_ground, not_own);
            if (!hit) continue;
            if (!m_by_body.contains(hit->body)) return true; // (the ground itself)
            PhysicsWorld::RayFilter under;
            under.fixed_only = true;
            under.accept = [body = hit->body](BodyId other, u64) { return other != body; };
            const std::optional<RayHit> below = m_physics.raycast({at.x, std::min(hit->point.y, bottom) - 0.01, at.z}, {0.0f, -1.0f, 0.0f}, 100.0, under);
            if (!below || !own.contains(below->body)) return true;
        }
        return false;
    };
    // The lowest pieces of each stood on the ground when it was by itself: those that are on something
    // still do; the others stand on the rest of the building.
    std::vector<u8> reached(b.pieces.size(), 0);
    std::vector<u32> walk;
    const auto spread = [&] {
        while (!walk.empty()) {
            const u32 i = walk.back();
            walk.pop_back();
            for (const auto& [j, bond] : b.pieces[i].touching) {
                if (reached[j] != 0 || b.pieces[j].loose || b.gave(bond)) continue;
                reached[j] = 1;
                walk.push_back(j);
            }
        }
    };
    const float bottom = b.lowest + k_footing;
    const bool all_new = std::find(fresh.begin(), fresh.end(), u8{0}) == fresh.end();
    for (usize n = 0; n < of.members.size(); ++n) {
        const Joined::Member& m = of.members[n];
        const Broken::Own its{m.from, m.alone, m.in};
        for (u32 i = 0; i < m.count; ++i) {
            Broken::Piece& p = b.pieces[m.from + i];
            if (!p.collides || p.loose) continue;
            if (fresh[n] != 0) p.footing = of.kit.pieces[m.from + i].anchor || (m.alone->pieces[i].footing && ((all_new && p.lo.y <= bottom) || on_ground(its.box(i))));
            if (!p.footing) continue;
            reached[m.from + i] = 1;
            walk.push_back(m.from + i);
        }
    }
    spread();
    // Whatever was built stands. What touches nothing held rests on what is held close by (a roof set a
    // little over its walls), each group of it in turn, lowest first; with nothing near, on its own lowest
    // pieces, as it did alone. (So does what stood on one that was moved from under it.)
    struct Group {
        std::vector<u32> pieces;
        Vec3 lo{}, hi{};
        bool look = true; // something near it was reached since it was looked at
    };
    std::vector<Group> loose;
    std::vector<u32> solid, left;
    std::vector<u8> grouped = reached;
    for (u32 i = 0; i < b.pieces.size(); ++i) {
        if (!b.pieces[i].collides || b.pieces[i].loose) continue;
        solid.push_back(i);
        if (reached[i] == 0) left.push_back(i);
    }
    std::sort(left.begin(), left.end(), [&b](u32 x, u32 y) { return std::pair(b.pieces[x].lo.y, x) < std::pair(b.pieces[y].lo.y, y); });
    for (const u32 lowest : left) {
        if (grouped[lowest] != 0) continue;
        Group& g = loose.emplace_back(Group{{lowest}, b.pieces[lowest].lo, b.pieces[lowest].hi, true});
        grouped[lowest] = 1;
        for (usize n = 0; n < g.pieces.size(); ++n) {
            const Broken::Piece& p = b.pieces[g.pieces[n]];
            g.lo = {std::min(g.lo.x, p.lo.x), std::min(g.lo.y, p.lo.y), std::min(g.lo.z, p.lo.z)};
            g.hi = {std::max(g.hi.x, p.hi.x), std::max(g.hi.y, p.hi.y), std::max(g.hi.z, p.hi.z)};
            for (const auto& [j, bond] : p.touching) {
                if (grouped[j] != 0 || b.pieces[j].loose || b.gave(bond)) continue;
                grouped[j] = 1;
                g.pieces.push_back(j);
            }
        }
    }
    const auto gap = [](const Vec3& alo, const Vec3& ahi, const Vec3& blo, const Vec3& bhi) {
        return std::max({alo.x - bhi.x, blo.x - ahi.x, alo.y - bhi.y, blo.y - ahi.y, alo.z - bhi.z, blo.z - ahi.z, 0.0f});
    };
    const auto rest = [&](const Group& g) {
        std::vector<u32> near;
        for (const u32 i : solid) {
            if (reached[i] != 0 && gap(g.lo, g.hi, b.pieces[i].lo, b.pieces[i].hi) <= k_loose_fit) near.push_back(i);
        }
        struct Near {
            float gap;
            u32 piece, on;
        };
        std::vector<Near> found;
        float least = k_loose_fit;
        for (const u32 i : g.pieces) {
            for (const u32 on : near) {
                const float d = gap(b.pieces[i].lo, b.pieces[i].hi, b.pieces[on].lo, b.pieces[on].hi);
                if (d > least + k_footing) continue;
                least = std::min(least, d);
                found.push_back({d, i, on});
            }
        }
        std::erase_if(found, [least](const Near& n) { return n.gap > least + k_footing; });
        for (const Near& n : found) {
            const u32 bond = static_cast<u32>(frame.bonds.size());
            frame.bonds.push_back(Broken::bond_between(n.piece, n.on, b.pieces[n.piece], b.pieces[n.on], of.kit));
            for (const auto& [x, y] : {std::pair(n.piece, n.on), std::pair(n.on, n.piece)}) {
                auto& all = b.pieces[x].touching;
                all.insert(std::upper_bound(all.begin(), all.end(), std::pair(y, bond)), {y, bond});
            }
        }
        return !found.empty();
    };
    const auto held = [&](usize n) {
        const Group g = std::move(loose[n]);
        loose.erase(loose.begin() + static_cast<std::ptrdiff_t>(n));
        for (const u32 i : g.pieces) reached[i] = 1;
        for (Group& other : loose) other.look = other.look || gap(g.lo, g.hi, other.lo, other.hi) <= k_loose_fit;
    };
    while (!loose.empty()) {
        usize n = 0;
        while (n < loose.size()) {
            if (loose[n].look && rest(loose[n])) {
                held(n);
                n = 0;
            } else {
                loose[n].look = false;
                ++n;
            }
        }
        if (loose.empty()) break;
        for (const u32 i : loose.front().pieces) b.pieces[i].footing = b.pieces[i].lo.y <= loose.front().lo.y + k_footing;
        held(0);
    }
}

void ScenePhysics::leave(world::EntityId id, Tracked& t) {
    const world::EntityId in = t.in;
    Joined& j = m_joined.at(in);
    const auto own = std::find_if(j.members.begin(), j.members.end(), [id](const Joined::Member& m) { return m.id == id && !m.away; });
    Tracked& all = m_entities.at(in);
    Broken& b = *all.broken;
    const u32 from = own->from, to = from + own->count;
    const auto its = [from, to](u32 piece) { return piece >= from && piece < to; };
    // What of it is in the air comes down no more, but what it is still joined to does.
    std::set<BodyId> bodies;
    for (u32 i = from; i < to; ++i) {
        if (b.pieces[i].body != k_no_body) bodies.insert(b.pieces[i].body);
    }
    const std::vector<BodyId> falling(bodies.begin(), bodies.end());
    let_fall(falling, Falls::flying);
    bool lay = false;
    for (u32 i = from; i < to; ++i) {
        Broken::Piece& p = b.pieces[i];
        p.away = true;
        if (!p.loose || p.split) continue;
        lay = lay || p.lying();
        if (p.kept) --m_kept;
        else if (p.rubble) --m_rubble;
        p.kept = p.rubble = p.rests = false;
        p.split = true;
    }
    if (const auto flights = m_flights.find(in); flights != m_flights.end()) {
        m_flying -= std::erase_if(flights->second, [&](const Flight& f) { return its(f.piece); });
        if (flights->second.empty()) m_flights.erase(flights);
    }
    if (const auto poses = m_piece_poses.find(in); poses != m_piece_poses.end()) std::erase_if(poses->second, [&](const PiecePose& p) { return its(p.piece); });
    std::erase_if(all.wear, [&](const auto& w) { return its(w.first); });
    if (lay && b.lies != k_no_body) lay_kept(in, all, j.kit, true);
    own->away = true;
    t.in = 0;
    t.from = 0;
    t.remake = true; // (it has no body of its own yet)
    m_away[id] = in;
    m_moved[id] = m_physics.stats().steps; // (moved again and again, as it is dragged: joined once it is let be)
    m_piece_poses.erase(id);
    m_redraw.push_back(id);
    m_joined_changed.push_back(in);
}

bool ScenePhysics::come_back(const world::Entity& e) {
    const auto away = m_away.find(e.id);
    if (away == m_away.end()) return false;
    const world::EntityId in = away->second;
    Joined& j = m_joined.at(in);
    const auto own = std::find_if(j.members.begin(), j.members.end(), [&e](const Joined::Member& m) { return m.id == e.id; });
    Broken& b = *m_entities.at(in).broken;
    if (e.shape != world::Shape::kit || e.kit != world::name_of_kit(own->kit) || e.body == world::BodyKind::none || !(e.transform.position == own->at.position) ||
        !(e.transform.rotation == own->at.rotation) || !(e.transform.scale == own->at.scale)) {
        return false; // (somewhere else: by itself)
    }
    const auto from = b.pieces.begin() + own->from, to = from + own->count;
    if (std::any_of(from, to, [](const Broken::Piece& p) { return p.loose; })) return false;
    const auto had = m_entities.find(e.id);
    if (had != m_entities.end()) return false; // (by itself since; it is whole, and stands there)
    Tracked& t = m_entities[e.id];
    t.look = e;
    t.look.kit = own->kit;
    t.in = in;
    t.from = own->from;
    t.cells = own->cells;
    for (const world::CellCoord c : t.cells) m_near[c].push_back(e.id);
    ++m_near_version;
    m_moved.erase(e.id);
    own->away = false;
    for (auto p = from; p != to; ++p) p->away = false;
    m_away.erase(away);
    m_joined_changed.push_back(in);
    m_redraw.push_back(e.id);
    return true;
}

void ScenePhysics::remake_joined() {
    if (m_joined_changed.empty()) return;
    std::sort(m_joined_changed.begin(), m_joined_changed.end());
    m_joined_changed.erase(std::unique(m_joined_changed.begin(), m_joined_changed.end()), m_joined_changed.end());
    std::vector<BodyId> gone;
    std::vector<std::pair<BodyId, std::vector<u32>>> stood;
    for (const world::EntityId in : m_joined_changed) {
        const auto j = m_joined.find(in);
        if (j == m_joined.end()) continue;
        if (std::all_of(j->second.members.begin(), j->second.members.end(), [](const Joined::Member& m) { return m.away; })) {
            (void)part(in, gone);
            continue;
        }
        Tracked& t = m_entities.at(in);
        stood.clear();
        if (t.body != k_no_body) {
            if (m_physics.struck_by_strikers(t.body)) stood.push_back({t.body, t.broken->standing_parts});
            gone.push_back(t.body);
            m_by_body.erase(t.body);
            t.body = k_no_body;
        }
        const BodyDesc standing = standing_body(in, t, j->second.kit);
        if (standing.parts.empty()) continue;
        t.body = m_physics.add(standing);
        if (t.body != k_no_body) m_by_body[t.body] = in;
        hand_over(stood, t);
        mind_bends(in);
    }
    m_joined_changed.clear();
    m_physics.remove_many(gone);
}

std::vector<world::EntityId> ScenePhysics::part(world::EntityId id, std::vector<BodyId>& gone) {
    const auto found = m_joined.find(id);
    if (found == m_joined.end()) return {};
    mend(id, m_entities.at(id), gone);
    std::vector<world::EntityId> out;
    for (const Joined::Member& m : found->second.members) {
        if (m.away) {
            if (const auto away = m_away.find(m.id); away != m_away.end() && away->second == id) m_away.erase(away); // (else of another since)
            continue;
        }
        Tracked& t = m_entities.at(m.id);
        t.in = 0;
        t.from = 0;
        t.remake = true;
        m_piece_poses.erase(m.id);
        m_redraw.push_back(m.id);
        out.push_back(m.id);
    }
    m_entities.erase(id);
    m_blown_by.erase(id);
    m_whole.erase(found->second.kit.name);
    m_hulls.erase(found->second.kit.name);
    m_joined_kits.erase(found->second.kit.name);
    m_joined.erase(found);
    return out;
}

void ScenePhysics::show() {
    if (m_joined.empty() && std::none_of(m_redraw.begin(), m_redraw.end(), is_joined)) return;
    std::vector<world::EntityId> buildings;
    std::erase_if(m_redraw, [&](world::EntityId id) {
        if (is_joined(id)) buildings.push_back(id);
        return is_joined(id);
    });
    std::sort(buildings.begin(), buildings.end());
    buildings.erase(std::unique(buildings.begin(), buildings.end()), buildings.end());
    for (const world::EntityId id : buildings) {
        const auto j = m_joined.find(id);
        const auto all = m_piece_poses.find(id);
        if (j == m_joined.end() || all == m_piece_poses.end()) continue;
        const std::vector<PiecePose>& poses = all->second;
        auto at = poses.begin();
        for (const Joined::Member& m : j->second.members) {
            const auto to = std::lower_bound(at, poses.end(), m.from + m.count, [](const PiecePose& p, u32 i) { return p.piece < i; });
            if (at == to) {
                if (!m.away && m_piece_poses.erase(m.id) != 0) m_redraw.push_back(m.id);
                continue;
            }
            std::vector<PiecePose>& own = m_piece_poses[m.id];
            bool changed = own.size() != static_cast<usize>(to - at);
            own.resize(static_cast<usize>(to - at));
            for (PiecePose& p : own) {
                PiecePose now = *at++;
                now.piece -= m.from;
                changed = changed || now.piece != p.piece || now.split != p.split || now.moving() != p.moving() || !(now.at == p.at);
                p = now;
            }
            if (changed) m_redraw.push_back(m.id); // (one house of a street, not all of it)
        }
    }
}

void ScenePhysics::tell_seam(BreakKind kind, world::EntityId id, const Broken& b, u32 bond, const world::Transform& at) {
    const StressBond& k = b.frame->bonds[bond];
    BreakEvent e;
    e.kind = kind;
    e.surface = k.surface;
    e.entity = outside(id, k.a).first;
    const Vec3 middle = rotate(at.rotation, k.at);
    e.at = at.position + DVec3{middle.x, middle.y, middle.z};
    e.out = rotate(at.rotation, Vec3{k.axis == 0 ? 1.0f : 0.0f, k.axis == 1 ? 1.0f : 0.0f, k.axis == 2 ? 1.0f : 0.0f});
    const float u = k.size[k.axis == 0 ? 1 : 0], v = k.size[k.axis == 2 ? 1 : 2];
    e.area = u * v;
    e.spread = 0.5f * std::sqrt(u * u + v * v);
    e.size = std::cbrt(std::min(b.pieces[k.a].volume, b.pieces[k.b].volume));
    if (!(e.spread > 0.01f)) return; // (corner to corner: nothing was joined there)
    m_told.add(e);
}

void ScenePhysics::tell_torn(world::EntityId id, const Broken& b, std::span<const u32> pieces, bool standing, const world::Transform& at) {
    for (const u32 i : pieces) {
        for (const auto& [j, bond] : b.pieces[i].touching) {
            const bool both = std::binary_search(pieces.begin(), pieces.end(), j);
            if (both ? j < i || (b.pieces[i].body != k_no_body && b.pieces[i].body == b.pieces[j].body) : !standing || b.pieces[j].loose) continue;
            tell_seam(BreakKind::torn, id, b, bond, at);
        }
    }
}

void ScenePhysics::tell_landed(world::EntityId id, u32 index, const world::KitPiece& piece, const DVec3& at, const Vec3& out, float size, float impulse) {
    BreakEvent e;
    e.kind = BreakKind::landed;
    e.surface = stuff_of(piece.material);
    e.entity = outside(id, index).first;
    e.at = at;
    e.out = out;
    e.spread = 0.5f * size;
    e.size = size;
    e.impulse = impulse;
    m_told.add(e);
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
    new_rays();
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
            if (s.quick && !pushed) {
                // (As many weighings in the time of one as the building is small: 6 up to 1,000 pieces, 2 at
                // 3,000, one over that. And never sooner than the one worker gets through all that is being
                // weighed, a third of the usual wait: the answer is waited for at its step.)
                const u64 sooner = std::clamp<usize>(k_give_work / std::max<usize>(s.work, 1), 1, k_give_passes);
                s.due = now + std::max<u64>((s.due - now) / sooner, k_quick_steps + work / (3 * k_strain_work));
            }
            s.quick = false;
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
                const std::vector<StressBond>& bonds = frame->real().bonds;
                const std::vector<u8>& apart = frame->real().apart;
                StressSolver solver(frame->blocks, bonds, how);
                std::vector<float> own;
                const bool upright = down.y < -9.8f;
                if (!upright) {
                    const StressSolver::Result whole = solver.solve({}, apart);
                    if (whole.settled()) own = frame->taking(whole.bonds, hold);
                }
                const std::vector<float>& takes = upright ? frame->capacity(hold) : own;
                for (usize k = 0; k < pushes.size(); ++k) { // (two hands on one piece bear on it together)
                    Vec3 sum{};
                    for (const Strain::Push& p : pushes) {
                        if (p.piece == pushes[k].piece) sum = sum + p.force;
                    }
                    solver.set_load(pushes[k].piece, sum);
                }
                // What is overloaded gives bond after bond, a weighing each, and what lost its hold falls
                // before the next (weighing on in one answer with what gave cut, the fallen still hanging
                // on, ran away: a house beside a blast came down whole). What carries far more than it can
                // (k_give_at_once: a ground floor blown out from under five storeys) only says so, and is
                // weighed again sooner (Strain::quick).
                std::vector<u8> cuts = cut;
                const auto parted = [&] { // (cut, or never met)
                    std::vector<u8> out = apart;
                    for (usize k = 0; k < cuts.size() && k < out.size(); ++k) out[k] = out[k] != 0 || cuts[k] != 0 ? 1 : 0;
                    return out;
                };
                bool calm = true; // nothing far overloaded is left to give next time, and the answer is sure
                {
                    const StressSolver::Result r = solver.solve(alive, parted());
                    float worst = 1.0f;
                    const auto over = [&](usize k) { return takes[k] > 0.0f ? r.bonds[k].most() / takes[k] : 0.0f; };
                    if (takes.empty() || !r.settled()) { // (no sure answer: nothing gives, nothing is let go)
                        calm = false;
                    } else {
                        for (usize k = 0; k < takes.size(); ++k) worst = std::max(worst, over(k));
                    }
                    if (worst > 1.0f) {
                        const float gives = std::max(1.0f, k_give_together * worst);
                        if (cuts.empty()) cuts.assign(takes.size(), 0);
                        for (usize k = 0; k < takes.size(); ++k) {
                            if (cuts[k] == 0 && over(k) >= gives) {
                                job->gives.push_back(static_cast<u32>(k));
                                cuts[k] = 1;
                            }
                        }
                        // (Never under a hand: a grip is weighed as it squeezes, time after time.)
                        if (worst >= k_give_at_once && pushes.empty()) {
                            job->far = true;
                            calm = false;
                        }
                    }
                }
                // And what the weighing leaves hanging out too far over nothing: let go where it meets what may stay, whatever
                // its joints would bear (stress.h, overhang). Not under a hand: what a grip bends stays weighed.
                if (pushes.empty() && !takes.empty() && calm) {
                    std::vector<float> own_may;
                    if (!upright) own_may = sim::may_hang(frame->blocks, bonds, overhang(frame->blocks, bonds, {}, apart, down), hold, frame->holds);
                    const std::vector<float>& may = upright ? frame->may_hang(hold) : own_may;
                    // (Upright within a degree or two: measured as the whole was, straight down.)
                    // (What gave under its load still bears what lies on it: k_cracked.)
                    std::vector<u8> gone = apart;
                    for (usize k = 0; k < cuts.size() && k < gone.size(); ++k) {
                        gone[k] = std::max(gone[k], cuts[k]);
                    }
                    const std::vector<float> hangs = overhang(frame->blocks, bonds, alive, gone, upright ? Vec3{0.0f, -1.0f, 0.0f} : down);
                    job->let_go = job->gives.size();
                    const std::vector<u8> far = hangs_too_far(bonds, hangs, may, gone);
                    for (usize k = 0; k < frame->bonds.size(); ++k) {
                        const StressBond& b = frame->bonds[k];
                        if (alive[b.a] == 0 || alive[b.b] == 0 || far[b.a] == far[b.b]) continue;
                        if (k < cuts.size() && cuts[k] != 0) {
                            job->lets.push_back(static_cast<u32>(k)); // (gave under its load before: the rest of the seam goes now)
                            continue;
                        }
                        if (cuts.empty()) cuts.assign(frame->bonds.size(), 0);
                        job->gives.push_back(static_cast<u32>(k));
                        cuts[k] = 1;
                    }
                }
                // What is held by nothing that truly meets it, only by bounds that do: those give too, and it falls.
                if (std::find(apart.begin(), apart.end(), k_parted) != apart.end()) {
                    const std::vector<u8> gone = parted();
                    std::vector<std::vector<u32>> next(alive.size());
                    std::vector<u32> walk;
                    std::vector<u8> stands(alive.size(), 0);
                    for (usize k = 0; k < bonds.size(); ++k) {
                        if (gone[k] != 0 || alive[bonds[k].a] == 0 || alive[bonds[k].b] == 0) continue;
                        next[bonds[k].a].push_back(bonds[k].b);
                        next[bonds[k].b].push_back(bonds[k].a);
                    }
                    for (u32 i = 0; i < alive.size(); ++i) {
                        if (alive[i] == 0 || !frame->blocks[i].fixed) continue;
                        stands[i] = 1;
                        walk.push_back(i);
                    }
                    while (!walk.empty()) {
                        const u32 i = walk.back();
                        walk.pop_back();
                        for (const u32 j : next[i]) {
                            if (stands[j] != 0) continue;
                            stands[j] = 1;
                            walk.push_back(j);
                        }
                    }
                    for (usize k = 0; k < bonds.size(); ++k) {
                        if (apart[k] == 0 || (k < cuts.size() && cuts[k] != 0)) continue;
                        if (alive[bonds[k].a] == 0 || alive[bonds[k].b] == 0 || (stands[bonds[k].a] != 0 && stands[bonds[k].b] != 0)) continue;
                        job->parted.push_back(static_cast<u32>(k));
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
        const usize let_go = s.job->let_go;
        std::vector<u32> lets = std::move(s.job->lets);
        std::vector<u32> parted = std::move(s.job->parted);
        const bool far = s.job->far;
        if (it->second.broken != nullptr && it->second.broken->frame->bonds.size() != of->frame->bonds.size()) {
            gives.clear();
            lets.clear();
            parted.clear();
        }
        const bool calm = gives.empty() && parted.empty();
        const bool again = s.again || !calm || pushed;
        s.asked = false;
        s.again = false;
        s.job.reset();
        s.due = calm && pushed ? now + k_push_again : now;
        if (!again) {
            m_strains.erase(id);
            continue;
        }
        if (calm) continue; // (more came loose since: weighed again next update)
        s.quick = far;
        if (it->second.broken == nullptr) it->second.broken = std::make_shared<Broken>(*of);
        Broken& b = *it->second.broken;
        if (b.cut.empty()) b.cut.assign(b.frame->bonds.size(), 0);
        for (usize n = 0; n < gives.size(); ++n) {
            const u32 k = gives[n];
            b.cut[k] = std::max<u8>(b.cut[k], n >= let_go ? Broken::k_let_go : u8{1});
            tell_seam(BreakKind::gave, id, b, k, it->second.look.transform);
        }
        for (const u32 k : parted) b.cut[k] = Broken::k_let_go; // (no crack to tell of: they never met)
        for (const u32 k : lets) {
            if (k < b.cut.size() && b.cut[k] != 0) b.cut[k] = Broken::k_let_go; // (not told again, not counted again)
        }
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
        m_builder.submit(m_hull_builds, [hulls, pieces = kit.pieces, scale, &physics = m_physics] {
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
        if (body == but || m_physics.hinged(body)) continue; // (hanging in the air: it falls when what holds it goes)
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
    std::vector<world::EntityId> more; // placements with more that lies now
    for (usize k = 0; k < want; ++k) {
        const auto of = m_piece_bodies.find(still[k].body);
        const auto it = m_entities.find(of->second.entity);
        if (it != m_entities.end() && it->second.broken != nullptr && of->second.piece < it->second.broken->pieces.size()) {
            const auto lay = [&](u32 i) {
                Broken::Piece& p = it->second.broken->pieces[i];
                p.body = k_no_body;
                p.rubble = true;
                p.rests = true;
                ++m_rubble;
                if (of->second.chunk == nullptr) return;
                std::vector<PiecePose>& poses = m_piece_poses[of->second.entity];
                const auto q = std::lower_bound(poses.begin(), poses.end(), i, [](const PiecePose& x, u32 piece) { return x.piece < piece; });
                if (q == poses.end() || q->piece != i) return;
                q->still = PiecePose::k_still;
                q->creeping = 0;
            };
            if (of->second.chunk != nullptr) {
                for (const u32 i : of->second.chunk->pieces) lay(i);
            } else {
                lay(of->second.piece);
            }
        }
        m_redraw.push_back(of->second.entity); // (drawn again, into the voxel world)
        more.push_back(of->second.entity);
        m_piece_bodies.erase(of);
        gone.push_back(still[k].body);
        still[k].pose->still = PiecePose::k_still; // (a creeping one: lying where it is, as rubble does)
        still[k].pose->creeping = 0;
    }
    std::sort(more.begin(), more.end());
    more.erase(std::unique(more.begin(), more.end()), more.end());
    for (const world::EntityId id : more) {
        const auto it = m_entities.find(id);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        if (kit != nullptr && it->second.broken != nullptr && !it->second.remake) lay_kept(id, it->second, *kit);
    }
    // (Not waking what rests on them: they lie on as one fixed body.)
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
    const world::Kit* kit = kit_for(e);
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
    for (const PiecePose& pose : poses) { // (what the chips lie on, a heap's height under them)
        const Broken::Piece& piece = b.pieces[pose.piece];
        if (!piece.split && std::cbrt(piece.volume) < k_lies_solid && !in_frame(t, kit, pose)) m_unperched.push_back({id, pose.piece, pose.at.position, pose.at.position.y - k_perch_heap, false, {}, 0, 0.0f});
    }
    lay_kept(id, t, kit);
    d = standing_body(id, t, kit);
    m_broken.insert(id);
    m_redraw.push_back(id);
    return d;
}

void ScenePhysics::lay_kept(world::EntityId id, Tracked& t, const world::Kit& kit, bool wake) {
    Broken& b = *t.broken;
    const BodyId had = b.lies;
    if (had != k_no_body) {
        m_by_body.erase(had);
        --m_laid;
    }
    b.lies = k_no_body;
    BodyDesc d;
    d.position = t.look.transform.position;
    d.rotation = t.look.transform.rotation;
    d.user = id;
    d.report_parts = true;
    b.lying_parts.clear();
    const Quat back = conjugate(d.rotation);
    const std::shared_ptr<HullShapes> hulls = hull_shapes(kit, t.look.transform.scale);
    const bool ready = hulls != nullptr && hulls->done.load(std::memory_order_acquire);
    constexpr double far = std::numeric_limits<double>::max();
    b.lies_lo = {far, far, far};
    b.lies_hi = {-far, -far, -far};
    for (const PiecePose& pose : m_piece_poses[id]) {
        const Broken::Piece& piece = b.pieces[pose.piece];
        if (!piece.lying()) continue;
        const Box box = lying_box(kit.pieces[pose.piece], pose.at);
        const DVec3 half{box.half.x, box.half.y, box.half.z};
        const DVec3 lo = box.middle - half, hi = box.middle + half;
        b.lies_lo = {std::min(b.lies_lo.x, lo.x), std::min(b.lies_lo.y, lo.y), std::min(b.lies_lo.z, lo.z)};
        b.lies_hi = {std::max(b.lies_hi.x, hi.x), std::max(b.lies_hi.y, hi.y), std::max(b.lies_hi.z, hi.z)};
        if (std::cbrt(piece.volume) < k_lies_solid && !in_frame(t, kit, pose)) continue; // (glass in a frame is struck, however thin)
        const DVec3 off = pose.at.position - d.position;
        const Vec3 way = rotate(back, Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
        if (!(length(way) < k_lies_far)) continue; // (a record gone wrong; or where a float is too coarse)
        const Quat turned = normalize(back * pose.at.rotation);
        usize made = ready ? add_ready_parts(hulls->loose, pose.piece, way, turned, d.parts) : 0;
        const world::KitPiece& p = kit.pieces[pose.piece];
        const Vec3& s = pose.at.scale;
        if (made == 0 && p.shape == world::Shape::mesh) {
            b.lying_hulls.resize(b.pieces.size());
            std::vector<PreparedShape>& own = b.lying_hulls[pose.piece];
            if (own.empty()) {
                for (ConvexShape& hull : piece_hulls(p, s, true)) {
                    BodyDesc one;
                    one.motion = Motion::dynamic;
                    one.parts.push_back({std::move(hull), {}, {}, {}});
                    own.push_back(m_physics.prepare(one));
                }
            }
            made = add_ready_parts(b.lying_hulls, pose.piece, way, turned, d.parts);
        }
        if (made == 0) { // (as its loose body is: loose_body)
            made = add_piece_parts(p, p.shape == world::Shape::mesh ? s : Vec3{loose_size(s.x), loose_size(s.y), loose_size(s.z)}, way, turned, d.parts);
        }
        b.lying_parts.insert(b.lying_parts.end(), made, pose.piece);
    }
    if (!d.parts.empty()) b.lies = m_physics.add(d);
    if (b.lies != k_no_body) {
        m_by_body[b.lies] = id;
        ++m_laid;
    } else {
        b.lying_parts.clear();
    }
    // (Nothing it held is without, unless there is none now or some is gone from under it.)
    if (had != k_no_body) m_physics.remove_many(std::span<const BodyId>(&had, 1), wake || b.lies == k_no_body);
}

ScenePhysics::Box ScenePhysics::lying_box(const world::KitPiece& piece, const world::Transform& at) {
    Vec3 middle{}, half = abs3(at.scale) * 0.5f;
    if (!piece.hull.empty()) {
        Vec3 lo = piece.hull.front(), hi = lo;
        for (const Vec3& v : piece.hull) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
        }
        middle = mul3((lo + hi) * 0.5f, at.scale);
        half = mul3((hi - lo) * 0.5f, abs3(at.scale));
    }
    const Vec3 off = rotate(at.rotation, middle);
    const Vec3 x = abs3(rotate(at.rotation, {half.x, 0.0f, 0.0f})), y = abs3(rotate(at.rotation, {0.0f, half.y, 0.0f})), z = abs3(rotate(at.rotation, {0.0f, 0.0f, half.z}));
    return {at.position + DVec3{off.x, off.y, off.z}, x + y + z};
}

void ScenePhysics::drop_lying(world::EntityId id, Tracked& t, const world::Kit& kit, PiecePose& pose) {
    Broken::Piece& piece = t.broken->pieces[pose.piece];
    if (piece.kept) {
        --m_kept;
        ++m_rubble;
    }
    piece.kept = piece.rests = false;
    piece.rubble = true;
    const bool flies = m_flying < m_settings.max_flying;
    Flight f = come_down(id, kit.pieces[pose.piece], pose.at, {}, pose.piece, t.look.transform.position.y + foot_of(id, t, pose.piece), flies);
    pose.creeping = 0;
    if (flies) {
        pose.still = 0;
        std::vector<Flight>& flights = m_flights[id];
        flights.insert(std::upper_bound(flights.begin(), flights.end(), pose.piece, [](u32 i, const Flight& x) { return i < x.piece; }), std::move(f));
        ++m_flying;
    } else {
        pose.at = f.end;
        pose.still = PiecePose::k_still;
    }
}

bool ScenePhysics::meet(const Box& x, const Box& y) {
    constexpr double k_by = 0.06; // m: nearer, one touches the other
    const DVec3 d = x.middle - y.middle;
    return std::fabs(d.x) <= static_cast<double>(x.half.x + y.half.x) + k_by && std::fabs(d.y) <= static_cast<double>(x.half.y + y.half.y) + k_by &&
           std::fabs(d.z) <= static_cast<double>(x.half.z + y.half.z) + k_by;
}

usize ScenePhysics::wake_kept(world::EntityId id, Tracked& t, std::span<const Box> touched, bool glass) {
    if (t.broken == nullptr || t.broken->lies == k_no_body || t.remake || touched.empty()) return 0;
    const world::Kit* kit = find_kit(t.look.kit);
    if (kit == nullptr) return 0;
    if (m_camera && length(t.look.transform.position - *m_camera) > m_settings.simulate_radius) return 0; // (it lies on)
    const std::shared_ptr<Broken> keep = t.broken;
    Broken& b = *keep;
    std::vector<PiecePose>& poses = m_piece_poses[id];
    struct Lying {
        u32 pose = 0;
        Box box;
        bool framed = false; // (glass held from beside: hold_again says when that is gone, a blow on it breaks it out)
        bool taken = false;
    };
    std::vector<Lying> lying;
    for (u32 k = 0; k < poses.size(); ++k) {
        if (b.pieces[poses[k].piece].lying()) lying.push_back({k, lying_box(kit->pieces[poses[k].piece], poses[k].at), in_frame(t, *kit, poses[k])});
    }
    // Room is left for what breaks next: a quarter of the cap, and half of what may be awake.
    const usize most = m_settings.max_loose - m_settings.max_loose / 4;
    const usize awake = 2 * static_cast<usize>(m_physics.stats().active);
    const auto worth = [&](u32 piece, usize so_far) { return worth_body(std::cbrt(b.pieces[piece].volume), awake + 2 * so_far); };
    std::vector<u32> take, chips; // (of `lying`)
    const auto reach = [&](u32 k) {
        Lying& l = lying[k];
        const u32 piece = poses[l.pose].piece;
        if (l.taken) return;
        const bool chip = std::cbrt(b.pieces[piece].volume) < k_lies_solid;
        if ((!chip || l.framed) && take.size() < most && worth(piece, take.size())) take.push_back(k);
        else if (chip) chips.push_back(k);
        else return; // (it lies on)
        l.taken = true;
    };
    for (u32 k = 0; k < lying.size(); ++k) {
        if ((glass || !lying[k].framed) && std::any_of(touched.begin(), touched.end(), [&](const Box& at) { return meet(at, lying[k].box); })) reach(k);
    }
    // And what lies on those, on and up.
    for (usize n = 0; n < take.size(); ++n) {
        const Box under = lying[take[n]].box;
        for (u32 k = 0; k < lying.size(); ++k) {
            if (!lying[k].taken && !lying[k].framed && lying[k].box.middle.y > under.middle.y && meet(under, lying[k].box)) reach(k);
        }
    }
    if (take.empty() && chips.empty()) return 0;
    if (const usize want = m_piece_bodies.size() + take.size(); want > most) retire_still(want - most);
    if (const usize room = most > m_piece_bodies.size() ? most - m_piece_bodies.size() : 0; take.size() > room) take.resize(room);
    std::vector<Box> from;
    for (const u32 k : take) from.push_back(lying[k].box);
    for (const std::vector<u32>* of : {&take, &chips}) {
        for (const u32 k : *of) {
            if (lying[k].framed) m_hold_again[id].push_back(lying[k].box);
        }
    }
    for (std::vector<u32>* of : {&take, &chips}) {
        for (u32& k : *of) k = lying[k].pose;
    }
    const usize woke = free_lying(id, t, *kit, take, chips);
    if (woke > 0) let_go(std::move(from)); // (what there was no room for, on those; another building's on them)
    return woke;
}

usize ScenePhysics::free_lying(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const u32> bodied, std::span<const u32> dropped) {
    Broken& b = *t.broken;
    std::vector<PiecePose>& poses = m_piece_poses[id];
    struct Woken {
        PiecePose* pose = nullptr;
        bool kept = false;
    };
    std::vector<Woken> woken;
    std::vector<BodyDesc> descs;
    std::vector<PreparedShape> shapes;
    const std::shared_ptr<HullShapes> hulls = hull_shapes(kit, t.look.transform.scale);
    for (const u32 k : bodied) {
        PiecePose& pose = poses[k];
        PreparedShape shape;
        BodyDesc d = loose_body(id, kit, b, std::span<const u32>(&pose.piece, 1), t.look.transform, hulls.get(), shape);
        if (!shape.valid() && d.parts.empty()) continue;
        d.position = pose.at.position;
        d.rotation = pose.at.rotation;
        if (!shape.valid()) shape = m_physics.prepare(d);
        shapes.push_back(std::move(shape));
        descs.push_back(std::move(d));
        Broken::Piece& piece = b.pieces[pose.piece];
        woken.push_back({&pose, piece.kept});
        if (piece.kept) --m_kept;
        else --m_rubble;
        piece.kept = piece.rubble = piece.rests = false;
    }
    if (woken.empty() && dropped.empty()) return 0;
    // The rest lies on without them.
    const bool solid = std::any_of(dropped.begin(), dropped.end(), [&](u32 k) { return std::cbrt(b.pieces[poses[k].piece].volume) >= k_lies_solid || in_frame(t, kit, poses[k]); });
    for (const u32 k : dropped) drop_lying(id, t, kit, poses[k]);
    lay_kept(id, t, kit, solid);
    const std::vector<BodyId> ids = m_physics.add_many(descs, shapes);
    usize woke = 0;
    for (usize k = 0; k < ids.size(); ++k) {
        Broken::Piece& piece = b.pieces[woken[k].pose->piece];
        if (ids[k] == k_no_body) { // (refused: it lies on)
            piece.kept = woken[k].kept;
            piece.rubble = piece.rests = !woken[k].kept;
            if (woken[k].kept) ++m_kept;
            else ++m_rubble;
            continue;
        }
        piece.body = ids[k];
        m_piece_bodies[ids[k]] = {id, woken[k].pose->piece, nullptr};
        woken[k].pose->still = 0;
        ++woke;
    }
    if (woke < ids.size()) lay_kept(id, t, kit);
    m_settling.insert(id);
    m_redraw.push_back(id);
    return woke;
}

void ScenePhysics::let_go(std::vector<Box> from) {
    if ((m_laid == 0 && m_kept == 0) || from.empty()) return;
    struct Lying {
        u32 pose = 0;
        Box box;
        bool goes = false;
    };
    struct Site {
        world::EntityId id = 0;
        Tracked* t = nullptr;
        const world::Kit* kit = nullptr;
        std::vector<Lying> lying; // once something goes near it
        std::vector<u8> gone;     // by piece
        std::vector<u32> going;   // of `lying`
    };
    std::vector<Site> sites;
    std::unordered_map<BodyId, usize> by_body;
    for (const world::EntityId id : m_broken) {
        const auto it = m_entities.find(id);
        if (it == m_entities.end() || it->second.broken == nullptr || it->second.remake) continue;
        if (it->second.broken->lies_lo.x > it->second.broken->lies_hi.x) continue; // (nothing lies there)
        if (const world::Kit* kit = find_kit(it->second.look.kit)) sites.push_back({id, &it->second, kit, {}, {}, {}});
    }
    std::sort(sites.begin(), sites.end(), [](const Site& x, const Site& y) { return x.id < y.id; });
    for (usize n = 0; n < sites.size(); ++n) {
        if (sites[n].t->broken->lies != k_no_body) by_body[sites[n].t->broken->lies] = n; // (chips alone: none)
    }
    // Whether something fixed is under it, a hand's breadth down at the most, that is not going itself.
    PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    const auto held = [&](const Box& box) {
        const double y = box.middle.y - static_cast<double>(box.half.y) - 0.01;
        for (const Vec3& to : {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.7f, 0.0f, 0.7f}, Vec3{-0.7f, 0.0f, 0.7f}, Vec3{0.7f, 0.0f, -0.7f}, Vec3{-0.7f, 0.0f, -0.7f}}) {
            const DVec3 at{box.middle.x + static_cast<double>(to.x * box.half.x), y, box.middle.z + static_cast<double>(to.z * box.half.z)};
            const std::optional<RayHit> hit = m_physics.raycast(at, {0.0f, -1.0f, 0.0f}, 0.15, fixed);
            if (!hit) continue;
            const auto of = by_body.find(hit->body);
            if (of == by_body.end()) return true;
            const Site& s = sites[of->second];
            const std::vector<u32>& parts = s.t->broken->lying_parts;
            if (s.gone.empty() || hit->part >= parts.size() || s.gone[parts[hit->part]] == 0) return true;
        }
        return false;
    };
    while (!from.empty()) {
        DVec3 lo = from.front().middle, hi = lo;
        for (const Box& f : from) {
            const DVec3 half{f.half.x + 0.1f, f.half.y + 0.1f, f.half.z + 0.1f};
            const DVec3 a = f.middle - half, z = f.middle + half;
            lo = {std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
            hi = {std::max(hi.x, z.x), std::max(hi.y, z.y), std::max(hi.z, z.z)};
        }
        const Box all{(lo + hi) * 0.5, Vec3{static_cast<float>(hi.x - lo.x), static_cast<float>(hi.y - lo.y), static_cast<float>(hi.z - lo.z)} * 0.5f};
        std::vector<Box> next;
        for (Site& s : sites) {
            const Broken& b = *s.t->broken;
            if (b.lies_lo.x > hi.x || b.lies_lo.y > hi.y || b.lies_lo.z > hi.z || b.lies_hi.x < lo.x || b.lies_hi.y < lo.y || b.lies_hi.z < lo.z) continue;
            const std::vector<PiecePose>& poses = m_piece_poses[s.id];
            if (s.gone.empty()) {
                s.gone.resize(b.pieces.size(), 0);
                for (u32 k = 0; k < poses.size(); ++k) {
                    // (Not glass in its frame, held from beside: hold_again's.)
                    if (b.pieces[poses[k].piece].lying() && !in_frame(*s.t, *s.kit, poses[k])) s.lying.push_back({k, lying_box(s.kit->pieces[poses[k].piece], poses[k].at), false});
                }
            }
            for (u32 k = 0; k < s.lying.size(); ++k) {
                Lying& l = s.lying[k];
                if (l.goes || !meet(all, l.box)) continue;
                if (std::none_of(from.begin(), from.end(), [&](const Box& f) { return l.box.middle.y > f.middle.y && meet(f, l.box); }) || held(l.box)) continue;
                l.goes = true;
                s.gone[poses[l.pose].piece] = 1;
                s.going.push_back(l.pose);
                next.push_back(l.box);
            }
        }
        std::swap(from, next);
    }
    for (Site& s : sites) {
        if (!s.going.empty()) drop_from(s.id, *s.t, *s.kit, s.going);
    }
}

void ScenePhysics::drop_from(world::EntityId id, Tracked& t, const world::Kit& kit, std::vector<u32>& going) {
    // As bodies while there is room, the biggest first; else down as rubble.
    const usize most = m_settings.max_loose - m_settings.max_loose / 4;
    const Broken& b = *t.broken;
    const std::vector<PiecePose>& poses = m_piece_poses[id];
    const auto size = [&](u32 k) { return std::cbrt(b.pieces[poses[k].piece].volume); };
    std::sort(going.begin(), going.end(), [&](u32 x, u32 y) { return size(x) > size(y) || (size(x) == size(y) && x < y); });
    const bool near = !m_camera || length(t.look.transform.position - *m_camera) <= m_settings.simulate_radius;
    const usize room = near && most > m_piece_bodies.size() ? most - m_piece_bodies.size() : 0;
    const usize awake = 2 * static_cast<usize>(m_physics.stats().active);
    std::vector<u32> bodied, dropped;
    for (const u32 k : going) {
        const bool falls = (size(k) >= k_lies_solid || in_frame(t, kit, poses[k])) && bodied.size() < room && worth_body(size(k), awake + 2 * bodied.size());
        (falls ? bodied : dropped).push_back(k);
    }
    (void)free_lying(id, t, kit, bodied, dropped);
}

void ScenePhysics::look_at_lying() {
    hold_again();
    Look& l = m_look;
    const u64 now = m_physics.stats().steps;
    if (now < l.began) l = {}; // (the steps count from 0 again)
    if (m_physics.stats().active > 0 || m_flying > 0) l.stirred = now;
    if (l.sites.empty()) {
        if (m_laid == 0 || l.stirred <= l.began || now < l.began + k_look_every || grounds_waiting()) return;
        l.began = now;
        for (const world::EntityId id : m_broken) {
            if (const auto it = m_entities.find(id); it != m_entities.end() && it->second.broken != nullptr && it->second.broken->lies != k_no_body) l.sites.push_back(id);
        }
        std::sort(l.sites.begin(), l.sites.end());
        l.next = 0;
        l.lying.clear();
        l.squares.clear();
        l.bodies.clear();
        l.going.clear();
        l.widest = 0.0f;
    }
    // At the end those that hang come down, a placement's at once (what lies there is made anew each time).
    const auto done = [&] {
        for (auto& [id, pieces] : l.going) {
            const auto it = m_entities.find(id);
            const auto poses = m_piece_poses.find(id);
            if (it == m_entities.end() || poses == m_piece_poses.end() || it->second.broken == nullptr || it->second.remake || it->second.broken->lies == k_no_body) continue;
            const world::Kit* kit = find_kit(it->second.look.kit);
            if (kit == nullptr) continue;
            std::vector<u32> going;
            for (const auto& [piece, at] : pieces) {
                if (piece >= it->second.broken->pieces.size() || !it->second.broken->pieces[piece].lying()) continue;
                const auto pose = std::lower_bound(poses->second.begin(), poses->second.end(), piece, [](const PiecePose& q, u32 i) { return q.piece < i; });
                if (pose == poses->second.end() || pose->piece != piece || length(pose->at.position - at) > 0.01) continue;
                // (Let go once from a place: found on nothing there again, it lies by a corner no ray meets.)
                const auto [was, first] = l.let_go.try_emplace({id, piece}, at);
                if (!first && length(was->second - at) < 0.3) continue;
                was->second = at;
                going.push_back(static_cast<u32>(pose - poses->second.begin()));
            }
            if (!going.empty()) drop_from(id, it->second, *kit, going);
        }
        l.sites.clear();
    };
    if (l.sites.empty()) return;
    if (grounds_waiting()) return; // (what it lies on may not be there yet)
    const auto square = [](double v) { return static_cast<i32>(std::floor(std::clamp(v / k_look_square, -1.0e9, 1.0e9))); };
    if (l.next < l.sites.size()) { // what lies, where
        for (usize had = l.lying.size(); l.next < l.sites.size() && l.lying.size() < had + k_look_pieces; ++l.next) {
            const world::EntityId id = l.sites[l.next];
            const auto it = m_entities.find(id);
            const auto poses = m_piece_poses.find(id);
            if (it == m_entities.end() || poses == m_piece_poses.end() || it->second.broken == nullptr || it->second.remake) continue;
            const world::Kit* kit = find_kit(it->second.look.kit);
            if (kit == nullptr) continue;
            l.bodies.insert(it->second.broken->lies);
            for (const PiecePose& pose : poses->second) {
                if (!it->second.broken->pieces[pose.piece].lying()) continue;
                const Box box = lying_box(kit->pieces[pose.piece], pose.at);
                l.squares[{square(box.middle.x), square(box.middle.z)}].push_back(static_cast<u32>(l.lying.size()));
                l.widest = std::max({l.widest, box.half.x, box.half.z});
                l.lying.push_back({id, pose.piece, pose.at.position, box, false, in_frame(it->second, *kit, pose)});
            }
        }
        l.at = 0;
        l.group.clear();
        l.met = l.asked = 0;
        return;
    }
    // Those that touch, a group at a time: does any of it touch what is not lying there itself?
    PhysicsWorld::RayFilter other;
    // (A body of what lies made anew since holds it, for now: more may lie in it than was looked at.)
    other.accept = [&l](BodyId body, u64) { return !l.bodies.contains(body); };
    const auto touches = [&](const Box& box, bool closely, bool framed) {
        constexpr double k_by = 0.08; // m
        const DVec3 h{box.half.x, box.half.y, box.half.z};
        const auto down = [&](double x, double z) {
            return m_physics.raycast({box.middle.x + x * h.x, box.middle.y + h.y, box.middle.z + z * h.z}, {0.0f, -1.0f, 0.0f}, 2.0 * h.y + k_by, other).has_value();
        };
        if (closely) { // a ray each 30 cm: a slab may lie across no more than a post
            const auto rays = [](double half) { return std::clamp(static_cast<int>(2.0 * half / 0.3) + 1, 3, 12); };
            const int nx = rays(h.x), nz = rays(h.z);
            for (int z = 0; z < nz; ++z) {
                for (int x = 0; x < nx; ++x) {
                    if (down((2.0 * x + 1.0) / nx - 1.0, (2.0 * z + 1.0) / nz - 1.0)) return true;
                }
            }
            return false;
        }
        for (const Vec3& to : {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.7f, 0.0f, 0.7f}, Vec3{-0.7f, 0.0f, 0.7f}, Vec3{0.7f, 0.0f, -0.7f}, Vec3{-0.7f, 0.0f, -0.7f}}) {
            if (down(static_cast<double>(to.x), static_cast<double>(to.z))) return true;
        }
        if (framed && m_physics.raycast(box.middle, {0.0f, 1.0f, 0.0f}, h.y + k_by, other)) return true; // (glass left at a lintel)
        for (const float way : {-1.0f, 1.0f}) {
            if (m_physics.raycast(box.middle, {way, 0.0f, 0.0f}, h.x + k_by, other) || m_physics.raycast(box.middle, {0.0f, 0.0f, way}, h.z + k_by, other)) return true;
        }
        return false;
    };
    usize looked = 0, asked = 0;
    while (looked < k_look_pieces && asked < k_look_asks) {
        if (l.group.empty()) {
            while (l.at < l.lying.size() && l.lying[l.at].seen) ++l.at;
            if (l.at == l.lying.size()) return done();
            l.group.push_back(static_cast<u32>(l.at));
            l.lying[l.at].seen = true;
            l.met = 0;
        }
        if (l.met < l.group.size()) { // (as far as this update goes)
            for (; l.met < l.group.size() && looked < k_look_pieces; ++l.met, ++looked) {
                const Box box = l.lying[l.group[l.met]].box;
                const i32 r = 1 + static_cast<i32>(static_cast<double>(std::max(box.half.x, box.half.z) + l.widest) / k_look_square);
                for (i32 z = square(box.middle.z) - r; z <= square(box.middle.z) + r; ++z) {
                    for (i32 x = square(box.middle.x) - r; x <= square(box.middle.x) + r; ++x) {
                        const auto in = l.squares.find({x, z});
                        if (in == l.squares.end()) continue;
                        std::erase_if(in->second, [&](u32 k) { // (each found once, and passed over no more)
                            if (l.lying[k].seen) return true;
                            if (!meet(box, l.lying[k].box)) return false;
                            l.lying[k].seen = true;
                            l.group.push_back(k);
                            return true;
                        });
                    }
                }
            }
            if (l.met < l.group.size()) return;
            // (The lowest first: a heap on the ground is told by its first few.)
            std::sort(l.group.begin(), l.group.end(), [&l](u32 x, u32 y) {
                const double a = l.lying[x].box.middle.y - static_cast<double>(l.lying[x].box.half.y), b = l.lying[y].box.middle.y - static_cast<double>(l.lying[y].box.half.y);
                return a < b || (a == b && x < y);
            });
            l.asked = 0;
        }
        bool held = false;
        for (; !held && l.asked < l.group.size() && asked < k_look_asks; ++l.asked, ++asked) held = touches(l.lying[l.group[l.asked]].box, false, l.lying[l.group[l.asked]].framed);
        if (!held && l.asked < l.group.size()) return; // (on with it the next update)
        if (!held) held = std::any_of(l.group.begin(), l.group.end(), [&](u32 k) {
            const Box& box = l.lying[k].box;
            return std::max(box.half.x, box.half.z) > 0.3f && touches(box, true, false);
        });
        if (!held) {
            for (const u32 k : l.group) l.going[l.lying[k].id].push_back({l.lying[k].piece, l.lying[k].at});
        }
        l.group.clear();
    }
}

usize ScenePhysics::wake_kept_near(const DVec3& point, float radius) {
    if (m_laid == 0 || !(radius > 0.0f)) return 0;
    std::vector<std::pair<double, world::EntityId>> near;
    for (const world::EntityId id : m_broken) {
        const auto it = m_entities.find(id);
        const auto poses = m_piece_poses.find(id);
        if (it == m_entities.end() || poses == m_piece_poses.end() || it->second.broken == nullptr || it->second.broken->lies == k_no_body) continue;
        const DVec3 &lo = it->second.broken->lies_lo, &hi = it->second.broken->lies_hi;
        const double r = static_cast<double>(radius) + 0.1;
        if (lo.x > point.x + r || lo.y > point.y + r || lo.z > point.z + r || hi.x < point.x - r || hi.y < point.y - r || hi.z < point.z - r) continue;
        near.push_back({length(it->second.look.transform.position - point), id});
    }
    std::sort(near.begin(), near.end()); // (the nearest first; the same order every run)
    const Box at{point, {radius, radius, radius}};
    usize woke = 0;
    for (const auto& [off, id] : near) woke += wake_kept(id, m_entities.find(id)->second, std::span<const Box>(&at, 1), true);
    return woke;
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
        if (!b.pieces[i].collides || b.pieces[i].loose || b.pieces[i].away) continue;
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
    // Placement `id`'s pieces, those of `all` from `from` on, `count` of them.
    const auto keep = [&](world::EntityId id, world::EntityId all, u32 from, u32 count) {
        const auto it = m_entities.find(id);
        const auto found = m_piece_poses.find(all);
        if (it == m_entities.end() || found == m_piece_poses.end()) return;
        const std::vector<PiecePose>& poses = found->second;
        auto p = std::lower_bound(poses.begin(), poses.end(), from, [](const PiecePose& q, u32 i) { return q.piece < i; });
        if (p == poses.end() || p->piece - from >= count) return;
        world::KeptKit& k = out.emplace_back();
        k.entity = id;
        k.kit = world::name_of_kit(it->second.look.kit);
        if (const world::Kit* kit = find_kit(it->second.look.kit)) k.cut = world::kit_cut(*kit);
        k.position = it->second.look.transform.position;
        k.rotation = it->second.look.transform.rotation;
        k.scale = it->second.look.transform.scale;
        // (What is still in the air without a body: kept where it will lie.)
        const auto flights = m_flights.find(all);
        for (; p != poses.end() && p->piece - from < count; ++p) {
            const world::Transform* at = &p->at;
            if (flights != m_flights.end()) {
                const auto f = std::lower_bound(flights->second.begin(), flights->second.end(), p->piece,
                                                [](const Flight& x, u32 i) { return x.piece < i; });
                if (f != flights->second.end() && f->piece == p->piece) at = &f->end;
            }
            k.pieces.push_back({p->piece - from, at->position, at->rotation, at->scale});
        }
    };
    for (const world::EntityId id : ids) {
        const auto joined = m_joined.find(id);
        if (joined == m_joined.end()) {
            keep(id, id, 0, std::numeric_limits<u32>::max());
            continue;
        }
        for (const Joined::Member& m : joined->second.members) {
            if (!m.away) keep(m.id, id, m.from, m.count);
        }
    }
    std::sort(out.begin(), out.end(), [](const world::KeptKit& x, const world::KeptKit& y) { return x.entity < y.entity; });
    return out;
}

ScenePhysics::Flight ScenePhysics::come_down(world::EntityId id, const world::KitPiece& piece, const world::Transform& at,
                                             const Vec3& push, u32 index, double base, bool flies) {
    Flight f;
    f.piece = index;
    f.end = at;
    f.turned = at.rotation;
    f.began = static_cast<double>(m_physics.stats().steps);
    // The same every time for the same piece.
    u64 h = (static_cast<u64>(id) * 0x9E3779B97F4A7C15ull) ^ (static_cast<u64>(index) * 0xC2B2AE3D27D4EB4Full);
    const auto chance = [&h] { // 0 to 1
        h ^= h >> 29;
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 32;
        return static_cast<float>(h & 0xFFFFu) / 65535.0f;
    };
    // Its size and middle, in its own axes.
    Vec3 s = abs3(at.scale);
    if (!piece.hull.empty()) {
        Vec3 lo = piece.hull.front(), hi = lo;
        for (const Vec3& v : piece.hull) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
        }
        f.middle = mul3((lo + hi) * 0.5f, at.scale);
        s = mul3(hi - lo, s);
    }
    const Vec3 off = rotate(at.rotation, f.middle);
    f.from = at.position + DVec3{off.x, off.y, off.z};
    // Flat: its thinnest side down, turned any way about the up axis.
    Quat lay{};
    float thick = s.y;
    Vec3 across{s.x, 0.0f, s.z};
    if (piece.shape == world::Shape::plane) {
        thick = 0.02f;
    } else if (s.x <= s.y && s.x <= s.z) {
        lay = quat_from_axis_angle({0.0f, 0.0f, 1.0f}, 0.5f * k_pi);
        thick = s.x;
        across.x = s.y;
    } else if (s.z < s.y) {
        lay = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 0.5f * k_pi);
        thick = s.z;
        across.z = s.y;
    }
    const float half = 0.5f * thick;
    Quat rests = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, chance() * 2.0f * k_pi) * lay;
    // Thrown as far as the push carries it while it falls to the building's foot.
    const Vec3 thrown = std::isfinite(length(push)) ? push : Vec3{};
    f.rise = flies ? std::clamp(thrown.y, -30.0f, 10.0f) + 0.2f * chance() * std::min(length(thrown), 10.0f) : 0.0f;
    const auto falling = [&f](double to) { // seconds to come down to that height
        const float drop = std::max(0.0f, static_cast<float>(f.from.y - to));
        return std::max(0.05f, (f.rise + std::sqrt(f.rise * f.rise + 2.0f * k_gravity * drop)) / k_gravity);
    };
    Vec3 way = Vec3{thrown.x, 0.0f, thrown.z} * (flies ? falling(base + half) : 0.5f);
    if (const float far = length(way); far > k_most_throw) way = way * (k_most_throw / far);
    // On what is under it for good: fixed bodies only (what falls would
    // leave it in the air), not its own building's standing pieces (they may
    // go); within the rays a blow may cast (rule 9), else on its building's foot.
    PhysicsWorld::RayFilter filter;
    filter.fixed_only = true;
    // (Flying, in sight: on its floors too. On a building, its own or another: flown on when
    // that goes, fly_on.)
    const auto own = m_entities.find(id);
    const BodyId standing = flies && own != m_entities.end() ? own->second.body : k_no_body;
    filter.accept = [id, standing](BodyId body, u64 user) { return user != id || (body == standing && standing != k_no_body); };
    if (const float far = length(way); flies && far > 1.0f && m_rays_left > 0) { // (not through the house next door)
        --m_rays_left;
        if (const std::optional<RayHit> hit = m_physics.raycast(f.from, way * (1.0f / far), static_cast<double>(far), filter)) {
            const float free = static_cast<float>(length(hit->point - f.from)) - half;
            way = way * (std::max(0.0f, free) / far);
        }
    }
    BodyId on_body = k_no_body;
    const auto ground = [&](double x, double z) {
        on_body = k_no_body;
        const double foot = std::min(f.from.y - static_cast<double>(half), base);
        if (m_rays_left == 0) {
            // (One ray more for every few metres of ground: the foot of a storey standing by itself is up in the air.)
            const auto square = [](double v) { return static_cast<i32>(std::floor(std::clamp(v / k_ground_seen, -1.0e9, 1.0e9))); };
            const world::CellCoord in{square(x), square(z)};
            const auto seen = m_ground_seen.find(in);
            if (seen != m_ground_seen.end() && seen->second <= f.from.y) return std::min(foot, seen->second);
            // (Not looked for yet, or that was a deck over this one.)
            PhysicsWorld::RayFilter others;
            others.fixed_only = true;
            others.accept = [this](BodyId, u64 user) { // (no building that may go: it is not kept count of)
                const auto of = m_entities.find(user);
                if (of == m_entities.end() || of->second.look.shape != world::Shape::kit) return true;
                const world::Kit* kit = find_kit(of->second.look.kit);
                return kit == nullptr || !kit->breakable;
            };
            if (const std::optional<RayHit> hit = m_physics.raycast({x, f.from.y, z}, {0.0f, -1.0f, 0.0f}, 1000.0, others)) {
                m_ground_seen[in] = hit->point.y;
                on_body = hit->body;
                return std::min(foot, hit->point.y);
            }
            return foot;
        }
        --m_rays_left;
        const std::optional<RayHit> hit = m_physics.raycast({x, f.from.y, z}, {0.0f, -1.0f, 0.0f}, 1000.0, filter);
        if (hit) on_body = hit->body;
        return hit ? hit->point.y : foot;
    };
    f.to = {f.from.x + static_cast<double>(way.x), 0.0, f.from.z + static_cast<double>(way.z)};
    double floor = ground(f.to.x, f.to.z);
    // On the rubble there, or down its side while it is steep.
    const auto heap_of = [&floor](double x, double z) {
        return Heap{static_cast<i64>(std::floor(x)), static_cast<i64>(std::floor((floor + 1.0) / 3.0)), static_cast<i64>(std::floor(z))};
    };
    const auto high = [this](const Heap& at_heap) {
        const auto found = m_heaps.find(at_heap);
        return found == m_heaps.end() ? 0.0f : found->second;
    };
    Heap on = heap_of(f.to.x, f.to.z);
    bool rolled = false;
    for (int k = 0; k < 16; ++k) {
        const float here = high(on);
        if (here < k_steep) break;
        Heap low = on;
        float least = here - k_steep;
        const int first = static_cast<int>(chance() * 3.99f); // (no side always first)
        for (int side = 0; side < 4; ++side) {
            Heap next = on;
            const int way_out = (first + side) % 4;
            (way_out < 2 ? next.x : next.z) += way_out % 2 == 0 ? 1 : -1;
            if (high(next) < least) {
                least = high(next);
                low = next;
            }
        }
        if (low == on) break;
        on = low;
        rolled = true;
    }
    if (rolled) {
        f.to.x = static_cast<double>(on.x) + static_cast<double>(chance());
        f.to.z = static_cast<double>(on.z) + static_cast<double>(chance());
        floor = ground(f.to.x, f.to.z);
        on = heap_of(f.to.x, f.to.z);
    }
    const float under = high(on);
    // What it takes of the ground it covers.
    const i64 wide = std::clamp<i64>(static_cast<i64>(std::ceil(std::max(across.x, across.z))), 1, k_heap_reach);
    const float raises = k_heaped * s.x * s.y * s.z * k_hull_fill / static_cast<float>(wide * wide);
    if (raises > 0.0f && std::isfinite(raises)) {
        std::vector<std::pair<Heap, float>>& given = m_heaped[id];
        for (i64 x = 0; x < wide; ++x) {
            for (i64 z = 0; z < wide; ++z) {
                const Heap covered{on.x + x - wide / 2, on.y, on.z + z - wide / 2};
                m_heaps[covered] += raises;
                given.push_back({covered, raises});
            }
        }
    }
    // Lying on rubble, tipped whichever way that lies.
    if (under > 0.15f) {
        const float round = chance() * 2.0f * k_pi;
        rests = quat_from_axis_angle({std::cos(round), 0.0f, std::sin(round)}, 0.5f * chance()) * rests;
    }
    f.end.rotation = normalize(rests);
    f.to.y = floor + static_cast<double>(under + half);
    if (!flies) f.to.y = std::min(f.to.y, std::max(f.from.y, floor + static_cast<double>(half)));
    const Vec3 lies = rotate(f.end.rotation, f.middle);
    f.end.position = f.to - DVec3{lies.x, lies.y, lies.z};
    if (on_body != k_no_body && m_by_body.contains(on_body)) m_perched[on_body].push_back({id, index, f.end.position, floor, true, on, wide, raises});
    if (!flies) return f;
    // Down, then a last small hop off the ground.
    f.falls = falling(f.to.y);
    const float landing = std::fabs(f.rise - k_gravity * f.falls);
    f.hops = 2.0f * std::min(0.2f * landing, 1.5f) / k_gravity;
    const DVec3 went = f.to - f.from;
    f.hop = f.from + went * static_cast<double>(f.falls / (f.falls + f.hops));
    f.hop.y = f.to.y;
    // Turning from how it was to how it lies, and over a few times on the way.
    Quat turn = normalize(f.end.rotation * conjugate(f.turned));
    if (turn.w < 0.0f) turn = {-turn.x, -turn.y, -turn.z, -turn.w};
    const Vec3 about{turn.x, turn.y, turn.z};
    const float sine = length(about);
    f.axis = sine > 1.0e-4f ? about * (1.0f / sine) : Vec3{1.0f, 0.0f, 0.0f};
    const float size = std::max(0.1f, std::max({s.x, s.y, s.z}));
    const float whole_turns = std::floor(std::min(6.0f, length(thrown) * f.falls / (3.0f * size)) * chance());
    f.turns = 2.0f * std::atan2(sine, turn.w) + 2.0f * k_pi * whole_turns;
    return f;
}

void ScenePhysics::new_rays() {
    m_rays_left = m_settings.rubble_rays;
    m_ground_seen.clear();
}

void ScenePhysics::break_from_hits() {
    new_rays();
    // The blows on breakable kits' standing bodies, by placement.
    std::vector<std::pair<world::EntityId, std::vector<std::pair<u32, Vec3>>>> blows;
    std::vector<Strike> strikes; // a giant's limbs' (ContactHit::striker): worn through
    std::vector<DVec3> struck_at; // where the blows met them
    // (Which piece of which breakable kit a part of a standing body is; no kit: none.)
    struct Struck {
        world::EntityId id = 0;
        Tracked* t = nullptr;
        const world::Kit* kit = nullptr;
        u32 piece = 0;
    };
    const auto piece_of = [&](BodyId body, u32 part) -> Struck {
        const auto owner = m_by_body.find(body);
        if (owner == m_by_body.end()) return {};
        const auto it = m_entities.find(owner->second);
        if (it == m_entities.end() || it->second.body != body || it->second.look.shape != world::Shape::kit) return {};
        const world::Kit* kit = find_kit(it->second.look.kit);
        if (kit == nullptr || !kit->breakable) return {};
        if (it->second.broken != nullptr) {
            if (part >= it->second.broken->standing_parts.size()) return {};
            return {owner->second, &it->second, kit, it->second.broken->standing_parts[part]};
        }
        // (Its parts' pieces made once, as owner_of's: a castle under a heap of falling pieces
        // takes many hard hits a step.)
        std::vector<u32>& parts = it->second.part_pieces;
        if (parts.empty()) parts = kit_parts(*kit, it->second.look.transform.scale);
        if (part >= parts.size()) return {};
        return {owner->second, &it->second, kit, parts[part]};
    };
    // What a loose body met: it goes on through what breaks, less what that took (a car through a
    // wall), though the step stopped it dead against the standing building.
    struct Meet {
        BodyId by = k_no_body;
        world::EntityId id = 0;
        u32 piece = 0;
        const ContactHit* hit = nullptr;
        Vec3 away{};
        float impulse = 0.0f;
        float strength = 0.0f; // 0: it held
    };
    std::vector<Meet> meets;
    const auto struck = [&](BodyId body, u32 part, BodyId by, float impulse, const Vec3& away, bool striker, bool pressed, const ContactHit* hit) {
        const Struck on = piece_of(body, part);
        if (on.kit == nullptr) return;
        // Its own falling pieces bring down only what they held up (the
        // support graph's work), never shred the rest.
        if (const auto piece = m_piece_bodies.find(by); piece != m_piece_bodies.end() && piece->second.entity == on.id) {
            if (!is_joined(on.id) || outside(on.id, on.piece).first == outside(on.id, piece->second.piece).first) return;
            // (A street of houses joined: one coming down on another does break it.)
            const Broken::Piece &falling = on.t->broken->pieces[piece->second.piece], &under = on.t->broken->pieces[on.piece];
            const Vec3 off = (falling.lo + falling.hi - under.lo - under.hi) * 0.5f;
            if (off.x * off.x + off.z * off.z < k_own_fall * k_own_fall) return;
        }
        const u32 piece = on.piece;
        const float strength = world::piece_strength(*on.kit, piece);
        if (striker) {
            // A giant's limb: its blows add up on the piece (a kick at once, a shoulder pushing
            // into a wall over a second or so), as bullets' do.
            strikes.push_back({on.id, piece, impulse, away, std::min(k_max_push, 2.0f * impulse / strength),
                               hit != nullptr && hit->bump ? k_least_wear_share : 0.0f, hit != nullptr ? std::optional(hit->point) : std::nullopt});
            // And one pushing on loads what stands behind it: a wall leant on hard enough goes over.
            if (pressed) push(on.id, *on.t, piece, by, away * static_cast<float>(impulse / PhysicsWorld::k_step_seconds));
            return;
        }
        if (impulse < strength) {
            if (hit != nullptr) meets.push_back({by, on.id, piece, hit, away, impulse, 0.0f});
            return;
        }
        const float speed = std::min(k_max_push, 2.0f * impulse / strength);
        const Vec3 push = away * speed;
        if (hit != nullptr) meets.push_back({by, on.id, piece, hit, away, impulse, strength});
        if (hit != nullptr) struck_at.push_back(hit->point);
        for (auto& [id, list] : blows) {
            if (id == on.id) {
                list.push_back({piece, push});
                return;
            }
        }
        blows.push_back({on.id, {{piece, push}}});
    };
    // Loose ones struck (landing, mostly): a chunk comes apart where it is hit, a piece with smaller
    // ones cut from it into them.
    std::vector<Landing> landings;
    const auto landed = [&](BodyId body, u32 part, float impulse, const Vec3& away, const DVec3& at) {
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end()) return;
        const PieceOf& p = of->second;
        if (p.chunk != nullptr && part >= p.chunk->part_pieces.size()) return;
        const u32 piece = p.chunk != nullptr ? p.chunk->part_pieces[part] : p.piece;
        const auto it = m_entities.find(p.entity);
        const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
        if (kit == nullptr || it->second.broken == nullptr || it->second.remake || piece >= it->second.broken->pieces.size()) return;
        tell_landed(p.entity, piece, kit->pieces[piece], at, away, std::cbrt(it->second.broken->pieces[piece].volume), impulse);
        if (p.chunk == nullptr && it->second.broken->pieces[piece].children.empty()) return;
        const float strength = world::piece_strength(*kit, piece);
        if (impulse < strength) return;
        landings.push_back({body, piece, impulse / strength, away * std::min(1.0f, 0.1f * impulse / strength)});
    };
    // What lies as a save has it is loose again, and what struck it goes on into it.
    for (const ContactHit& h : m_physics.hits()) {
        if (m_laid == 0) break;
        for (const bool second : {true, false}) {
            const BodyId body = second ? h.b : h.a, by = second ? h.a : h.b;
            const auto owner = m_by_body.find(body);
            const auto it = owner != m_by_body.end() ? m_entities.find(owner->second) : m_entities.end();
            const Tracked* t = it != m_entities.end() ? &it->second : nullptr;
            const world::Kit* kit = t != nullptr ? find_kit(t->look.kit) : nullptr;
            const u32 part = second ? h.part_b : h.part_a;
            if (kit == nullptr || t->remake || t->broken == nullptr || t->broken->lies != body || part >= t->broken->lying_parts.size()) continue;
            const u32 piece = t->broken->lying_parts[part];
            if (piece >= kit->pieces.size()) continue;
            if (framed(it->first, *t, *kit, piece) != nullptr) { // (glass in its frame is broken out of it, not nudged)
                const float strength = world::piece_strength(*kit, piece);
                strikes.push_back({it->first, piece, h.impulse, h.normal * (second ? 1.0f : -1.0f), std::min(k_max_push, 2.0f * h.impulse / strength),
                                   !h.striker ? 1.0f : h.bump ? k_least_wear_share : 0.0f, h.point});
                if (!h.striker && h.impulse >= strength) m_physics.set_velocity(by, second ? h.velocity_a : h.velocity_b, second ? h.turning_a : h.turning_b);
                continue;
            }
            if ((!h.striker || h.bump) && h.impulse < k_lies_moved * mass_of(*kit, *t->broken, piece)) continue;
            const Box at{h.point, {k_lies_round, k_lies_round, k_lies_round}};
            if (wake_kept(it->first, it->second, std::span<const Box>(&at, 1)) == 0) continue;
            if (!h.striker) m_physics.set_velocity(by, second ? h.velocity_a : h.velocity_b, second ? h.turning_a : h.turning_b);
        }
    }
    for (const ContactHit& h : m_physics.hits()) {
        if (h.striker && !h.bump) { // (her foot on a heap still settling: what it met gives again)
            loosen_firm(std::span<const BodyId>(&h.b, 1), true);
        }
        if (!h.striker || !h.pressed) {
            landed(h.b, h.part_b, h.impulse, h.normal, h.point);
            landed(h.a, h.part_a, h.impulse, h.normal * -1.0f, h.point);
        }
        struck(h.b, h.part_b, h.a, h.impulse, h.normal, h.striker, h.pressed, &h); // pushed along the normal (a to b)
        if (!h.striker) struck(h.a, h.part_a, h.b, h.impulse, h.normal * -1.0f, false, false, &h); // and a the other way
    }
    // Something heavy pushing rubble into a wall strikes it with its own weight, not each brick's. (By
    // the step, however many frames there are to one.)
    const u64 now = m_physics.stats().steps;
    constexpr u64 k_pushing_steps = 180;
    constexpr usize k_most_pushing = 64;
    constexpr float k_least_pushing = 200.0f; // N s, about the weakest pane's
    const auto pushes = [&](BodyId by) { // its momentum
        const std::optional<BodyState> at = m_physics.state(by);
        return at && at->active ? m_physics.mass(by) * length(at->linear_velocity) : 0.0f;
    };
    for (const ContactHit& h : m_physics.hits()) {
        if (h.striker) continue;
        for (const auto& [by, piece] : {std::pair(h.a, h.b), std::pair(h.b, h.a)}) {
            if (!m_piece_bodies.contains(piece) || m_piece_bodies.contains(by) || pushes(by) < k_least_pushing) continue;
            m_pushing.insert_or_assign(by, now + k_pushing_steps);
        }
    }
    std::vector<BodyId> pushing;
    if (now != m_pushed_step) {
        if (m_pushing.size() > k_most_pushing) {
            std::vector<std::pair<float, BodyId>> least;
            for (const auto& [by, until] : m_pushing) least.push_back({pushes(by), by});
            std::sort(least.begin(), least.end());
            for (usize k = 0; k + k_most_pushing < least.size(); ++k) m_pushing.erase(least[k].second);
        }
        std::erase_if(m_pushing, [&](const auto& p) { return now >= p.second || !m_physics.contains(p.first); });
        // (Those there were no looks left for last time first.)
        for (auto at = m_pushing.upper_bound(m_pushed_last); at != m_pushing.end(); ++at) pushing.push_back(at->first);
        for (auto at = m_pushing.begin(); at != m_pushing.end() && at->first <= m_pushed_last; ++at) pushing.push_back(at->first);
    }
    const float steps_ahead = 0.5f + static_cast<float>(std::min<u64>(now - std::min(now, m_pushed_step), 4));
    m_pushed_step = now;
    usize looks = 192;
    for (const BodyId by : pushing) {
        if (looks == 0) break;
        m_pushed_last = by;
        if (pushes(by) < k_least_pushing) continue;
        // (Nothing to break near: most of what lies about in a heap.)
        constexpr float k_near = 4.0f;
        if (!m_physics.fixed_near(by, k_near, [this](BodyId body) {
                const auto owner = m_by_body.find(body);
                if (owner == m_by_body.end()) return false;
                const auto it = m_entities.find(owner->second);
                const world::Kit* kit = it != m_entities.end() && it->second.look.shape == world::Shape::kit ? find_kit(it->second.look.kit) : nullptr;
                return kit != nullptr && kit->breakable;
            })) {
            continue;
        }
        const Ahead ahead = m_physics.pressed_ahead(by, steps_ahead, looks);
        const float speed = length(ahead.velocity);
        if (ahead.met.empty() || !(speed > 0.5f)) continue;
        const Vec3 way = ahead.velocity * (1.0f / speed);
        std::vector<std::pair<float, Struck>> on; // (by strength)
        for (const Ahead::Met& m : ahead.met) {
            const Struck s = piece_of(m.body, m.part);
            if (s.kit == nullptr) continue;
            if (std::any_of(on.begin(), on.end(), [&](const auto& o) { return o.second.id == s.id && o.second.piece == s.piece; })) continue;
            on.push_back({world::piece_strength(*s.kit, s.piece), s});
        }
        std::stable_sort(on.begin(), on.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        // As many as its push breaks, the weakest first; the rest of it is pushed as what is loose is.
        const float push = ahead.mass * speed;
        const float share = std::min(0.1f * speed, 1.0f);
        float taken = 0.0f;
        for (const auto& [strength, s] : on) {
            if (!(strength > 0.0f) || taken + strength > push) break;
            taken += strength;
            const auto list = std::find_if(blows.begin(), blows.end(), [&](const auto& b) { return b.first == s.id; });
            if (list != blows.end()) list->second.push_back({s.piece, way * share});
            else blows.push_back({s.id, {{s.piece, way * share}}});
        }
        if (taken > 0.0f) m_physics.set_velocity(by, ahead.velocity * (1.0f - taken / push), m_physics.state(by)->angular_velocity);
    }
    join(blows);
    m_struck_at = std::move(struck_at);
    for (const auto& [id, list] : blows) {
        const auto it = m_entities.find(id);
        if (it != m_entities.end()) loosen(id, it->second, list);
    }
    m_struck_at.clear();
    for (Meet& m : meets) std::tie(m.id, m.piece) = inside(m.id, m.piece);
    // One of each piece it met (a corner's lighter touch is not another), then the hardest first.
    std::stable_sort(meets.begin(), meets.end(), [](const Meet& x, const Meet& y) {
        return std::tie(x.by, x.id, x.piece, y.impulse) < std::tie(y.by, y.id, y.piece, x.impulse);
    });
    meets.erase(std::unique(meets.begin(), meets.end(), [](const Meet& x, const Meet& y) { return x.by == y.by && x.id == y.id && x.piece == y.piece; }),
                meets.end());
    std::stable_sort(meets.begin(), meets.end(), [](const Meet& x, const Meet& y) {
        return std::tie(x.by, y.impulse, x.id, x.piece) < std::tie(y.by, x.impulse, y.id, y.piece);
    });
    for (usize k = 0, end = 0; k < meets.size(); k = end) {
        // (The hardest blow first: the speeds before it.)
        const Meet& first = meets[k];
        const Vec3 speed = first.hit->b == first.by ? first.hit->velocity_b : first.hit->velocity_a;
        const Vec3 turning = first.hit->b == first.by ? first.hit->turning_b : first.hit->turning_a;
        const float closing = dot(speed, first.away);
        float breaking = 0.0f, weight = 0.0f;
        bool through = true;
        for (end = k; end < meets.size() && meets[end].by == first.by; ++end) {
            const Meet& m = meets[end];
            const auto it = m_entities.find(m.id);
            const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
            if (!(m.strength > 0.0f) || kit == nullptr || it->second.broken == nullptr || m.piece >= it->second.broken->pieces.size() ||
                !it->second.broken->pieces[m.piece].loose) {
                through = false; // (something held)
                continue;
            }
            breaking += m.strength;
            weight += it->second.broken->pieces[m.piece].volume * world::surface_density(kit->pieces[m.piece].material.surface);
        }
        if (!through || !(closing > 0.5f)) continue;
        // The blows they take to break, or what it takes to carry them all along.
        float taken = std::max(breaking, first.impulse * weight / (weight + first.impulse / closing));
        // And what it gave other loose things in the same step is theirs: had back too, it would be made
        // of nothing.
        std::vector<BodyId> given;
        for (const ContactHit& h : m_physics.hits()) {
            if (h.striker || (h.a != first.by && h.b != first.by)) continue;
            const BodyId other = h.a == first.by ? h.b : h.a;
            const float mass = m_physics.mass(other);
            const std::optional<BodyState> at = mass > 0.0f ? m_physics.state(other) : std::nullopt;
            if (!at || std::find(given.begin(), given.end(), other) != given.end()) continue;
            given.push_back(other);
            taken += std::max(0.0f, mass * dot(at->linear_velocity - (h.a == first.by ? h.velocity_b : h.velocity_a), first.away));
        }
        if (!(taken < first.impulse)) continue;
        const float left = 1.0f - taken / first.impulse;
        m_physics.set_velocity(first.by, speed - first.away * (closing * (1.0f - left)), turning * left);
    }
    // Squeezed between two of her fingers, or her hands: crushed where they press, if she is strong
    // enough for a thing so thick. (Gripped with less, nothing wears: a hand can hold a pole.)
    for (const Squeeze& q : m_physics.squeezes()) {
        if (const auto of = m_piece_bodies.find(q.body); of != m_piece_bodies.end()) {
            // Something loose, in her hand: a chunk (a length of pole) gives where she presses, a
            // piece with smaller ones cut from it goes into them. The smallest only stay held.
            loosen_firm(std::span<const BodyId>(&q.body, 1), true);
            const auto it = m_entities.find(of->second.entity);
            const world::Kit* kit = it != m_entities.end() ? find_kit(it->second.look.kit) : nullptr;
            const Chunk* chunk = of->second.chunk.get();
            if (kit == nullptr || it->second.broken == nullptr || it->second.remake) continue;
            const auto give = [&](u32 part, const Vec3& away) {
                if (chunk != nullptr && part >= chunk->part_pieces.size()) return;
                const u32 piece = chunk != nullptr ? chunk->part_pieces[part] : of->second.piece;
                if (piece >= it->second.broken->pieces.size() || piece >= kit->pieces.size()) return;
                if (chunk == nullptr && it->second.broken->pieces[piece].children.empty()) return;
                if (q.force < k_crush * world::piece_strength(*kit, piece) * std::max(q.across, k_least_across)) return;
                landings.push_back({q.body, piece, 1.0f, away * k_bullet_push}); // (one a step: what is out of her grip stays whole)
            };
            give(q.part_a, q.normal);
            give(q.part_b, q.normal * -1.0f);
            continue;
        }
        const auto crush = [&](u32 part, const Vec3& away) {
            const Struck on = piece_of(q.body, part);
            if (on.kit == nullptr) return;
            const float strength = world::piece_strength(*on.kit, on.piece);
            if (q.force < k_crush * strength * std::max(q.across, k_least_across)) return;
            strikes.push_back({on.id, on.piece, q.force * static_cast<float>(PhysicsWorld::k_step_seconds), away, k_bullet_push});
        };
        crush(q.part_a, q.normal);
        crush(q.part_b, q.normal * -1.0f);
    }
    if (!strikes.empty()) {
        strike(strikes);
    }
    break_all(landings);
    crumble();
    // What a giant leans on is one with what it touches from here on, so it is weighed as that. (After the
    // step's hits are used: they name the bodies there were.)
    for (const ContactHit& h : m_physics.hits()) {
        if (!h.striker || !h.pressed) continue;
        if (const auto on = m_by_body.find(h.b); on != m_by_body.end()) join(on->second);
    }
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
            if (hangs(body)) { // (by its steel, for now: looked at again)
                auto again = std::make_shared<Chunk>(*of->second.chunk);
                again->crumbles = now + k_pinned_steps;
                of->second.chunk = std::move(again);
                waiting.push_back(body);
                continue;
            }
            const DVec3 went = at->position - *of->second.chunk->pinned;
            if (std::sqrt(went.x * went.x + went.y * went.y + went.z * went.z) > of->second.chunk->drop) {
                // It moves: looked at again a while on, as long as it reaches half as high as it did
                // (it may have sunk a little and stand on them yet).
                float high = -std::numeric_limits<float>::max();
                const Vec3 up = rotate(conjugate(at->rotation), Vec3{0.0f, 1.0f, 0.0f});
                for (const u32 i : of->second.chunk->pieces) {
                    high = std::max(high, dot((b.pieces[i].lo + b.pieces[i].hi) * 0.5f, up));
                }
                const double foot = it->second.look.transform.position.y + static_cast<double>(foot_of(it->first, it->second, of->second.chunk->pieces.front()));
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
        const usize made_again = of->second.chunk->pieces.size() / 16; // (what stays joined is put together anew: that costs too)
        const usize made = break_loose(std::span<const Landing>(&foot, 1), true);
        left -= std::min<u32>(left, static_cast<u32>(made + (made > 0 ? made_again : 0)));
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

void ScenePhysics::bend(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const u32> newly, std::span<const Vec3> push, std::span<const u8> struck,
                        const Quat& at_rest, bool fell) {
    constexpr usize k_most_at_once = 32; // of one blow or fall
    constexpr float k_least = 0.12f;     // metres across: smaller ones just fall
    constexpr float k_flat = 0.05f;      // seams this far off one plane are not one hinge
    constexpr float k_spare = 4.0f;      // times what hangs on it that it must stand (it falls with a jerk)
    constexpr float k_crumpled = 0.35f;  // of it, what lands crumpled: it holds together, it does not stand
    constexpr float k_hit = 4.0f;        // what a blow knocked out is off at half the speed
    constexpr float k_blow = 5.0f;       // 1/s: how hard a throw bends it, as the weight does
    if (!(kit.bend > 0.0f) || m_physics.hinges() >= m_settings.max_bends) return;
    Broken& b = *t.broken;
    const auto body_of_piece = [&](u32 i) { return b.pieces[i].loose ? b.pieces[i].body : t.body; };
    // The seams between bodies that came apart just now.
    struct Seam {
        BodyId x, y;
        u8 axis;
        u32 bond;
        float area;
    };
    std::vector<Seam> seams;
    for (const u32 i : newly) {
        const BodyId own = body_of_piece(i);
        if (own == k_no_body) continue;
        for (const auto& [j, bond] : b.pieces[i].touching) {
            const bool both = std::binary_search(newly.begin(), newly.end(), j);
            if (both ? j < i || struck[i] != 0 || struck[j] != 0 : fell || b.pieces[j].loose) continue;
            const BodyId other = body_of_piece(j);
            const StressBond& k = b.frame->bonds[bond];
            if (other == k_no_body || other == own || !(bending_at(kit, k).stiff > 0.0f)) continue;
            // (Let go for hanging out too far: it is to come down, not to hang on by its steel where it did.)
            if (bond < b.cut.size() && b.cut[bond] == Broken::k_let_go) continue;
            if (fell && k.surface != world::Surface::metal) continue; // (what else lands hard enough to break is rubble)
            const float area = k.size[(k.axis + 1u) % 3u] * k.size[(k.axis + 2u) % 3u];
            if (area > 1.0e-3f) seams.push_back({std::min(own, other), std::max(own, other), k.axis, bond, area});
        }
    }
    if (seams.empty()) return;
    std::sort(seams.begin(), seams.end(), [](const Seam& p, const Seam& q) { return std::tie(p.x, p.y, p.axis, p.bond) < std::tie(q.x, q.y, q.axis, q.bond); });
    const auto middle = [&](u32 i) { return (b.pieces[i].lo + b.pieces[i].hi) * 0.5f; };
    const Vec3 down = rotate(conjugate(at_rest), Vec3{0.0f, -1.0f, 0.0f});
    const auto unit = [](u32 axis) { return Vec3{axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f}; };
    struct Weight {
        float mass = 0.0f;
        Vec3 heart{};
        Vec3 thrown{};
        Vec3 lo{}, hi{};
    };
    std::unordered_map<BodyId, Weight> weights;
    const auto weigh = [&](BodyId body, u32 piece) -> const Weight& {
        const auto [it, fresh] = weights.try_emplace(body);
        if (!fresh) return it->second;
        Weight& w = it->second;
        const auto of = m_piece_bodies.find(body);
        const std::vector<u32> alone{piece};
        const std::vector<u32>& all = of != m_piece_bodies.end() && of->second.chunk != nullptr ? of->second.chunk->pieces : alone;
        Shove shove;
        w.lo = b.pieces[all[0]].lo;
        w.hi = b.pieces[all[0]].hi;
        for (const u32 i : all) {
            const Broken::Piece& p = b.pieces[i];
            const float m = mass_of(kit, b, i);
            w.mass += m;
            w.heart = w.heart + middle(i) * m;
            shove.add(push[i], m);
            w.lo = {std::min(w.lo.x, p.lo.x), std::min(w.lo.y, p.lo.y), std::min(w.lo.z, p.lo.z)};
            w.hi = {std::max(w.hi.x, p.hi.x), std::max(w.hi.y, p.hi.y), std::max(w.hi.z, p.hi.z)};
        }
        w.heart = w.heart * (1.0f / w.mass);
        w.thrown = rotate(conjugate(at_rest), shove.speed());
        return w;
    };
    std::vector<Bend> found;
    for (usize from = 0, to = 0; from < seams.size(); from = to) {
        for (to = from; to < seams.size() && seams[to].x == seams[from].x && seams[to].y == seams[from].y;) ++to;
        // Of what joins the two, the side with the most seam, and all of it on one plane with the widest.
        std::array<float, 3> sides{};
        for (usize k = from; k < to; ++k) sides[seams[k].axis] += seams[k].area;
        const u32 n = static_cast<u32>(std::max_element(sides.begin(), sides.end()) - sides.begin());
        const Seam* widest = nullptr;
        for (usize k = from; k < to; ++k) {
            if (seams[k].axis == n && (widest == nullptr || seams[k].area > widest->area)) widest = &seams[k];
        }
        const StressBond& main = b.frame->bonds[widest->bond];
        std::array<float, 3> lo{}, hi{};
        float area = 0.0f;
        const auto at = [](const Vec3& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; };
        for (usize k = from; k < to; ++k) {
            const StressBond& s = b.frame->bonds[seams[k].bond];
            if (seams[k].axis != n || std::fabs(at(s.at, n) - at(main.at, n)) > k_flat) continue;
            for (u32 c = 0; c < 3; ++c) {
                const float l = at(s.at, c) - 0.5f * s.size[c], h = at(s.at, c) + 0.5f * s.size[c];
                lo[c] = area > 0.0f ? std::min(lo[c], l) : l;
                hi[c] = area > 0.0f ? std::max(hi[c], h) : h;
            }
            area += seams[k].area;
        }
        const Vec3 centre{0.5f * (lo[0] + hi[0]), 0.5f * (lo[1] + hi[1]), 0.5f * (lo[2] + hi[2])};
        // Which hangs from which: from what stands, else the lighter from the heavier.
        Bend made;
        made.bond = widest->bond;
        made.holds = main.a;
        made.hangs = main.b;
        const auto stands = [&](u32 i) { return !b.pieces[i].loose; };
        if (stands(made.hangs) || (!stands(made.holds) && weigh(body_of_piece(made.hangs), made.hangs).mass > weigh(body_of_piece(made.holds), made.holds).mass)) {
            std::swap(made.holds, made.hangs);
        }
        const float bends = std::min(b.bend_of(kit, made.holds), b.bend_of(kit, made.hangs));
        if (!(bends > 0.0f)) continue;
        const Weight w = weigh(body_of_piece(made.hangs), made.hangs);
        const Vec3 size = w.hi - w.lo;
        if (std::cbrt(size.x * size.y * size.z) < k_least) continue;
        const Bending how = bending_at(kit, main);
        const Vec3 arm = w.heart - centre;
        const float reach = length(arm);
        const float weight = w.mass * k_gravity;
        // (No two alike: each a little stiffer or slacker, by which seam it is.)
        const float own = static_cast<float>((made.bond * 2654435761u) >> 20) / 4096.0f; // 0 to 1
        made.desc.stiff = std::min(how.stiff * bends * (0.92f + 0.14f * own), std::max(0.98f, bends)) * weight * reach;
        if (fell) made.desc.stiff *= k_crumpled;
        made.desc.holds = how.holds * bends * area;
        made.desc.most = how.most;
        made.desc.wears = how.wears;
        if (weight * k_spare > made.desc.holds || !(reach > 0.01f)) continue;
        // (Thrown harder than bending can stop: it is off.)
        const float fast = length(w.thrown);
        const bool hit = struck[made.hangs] != 0;
        if ((hit ? k_hit : 1.0f) * 0.375f * w.mass * fast * fast > made.desc.stiff * made.desc.most) continue;
        // What hangs straight down from it is where it was: out of the way it falls (a panel struck out of a
        // wall leaves a hole, not itself on its wires).
        const float below = dot(arm, down) / reach;
        if (!fell && below > 0.7f) continue;
        // Over the hinge only what is slender stays so, bent (a post, a rail): a storey on columns comes down.
        if (!fell && below < -0.3f) {
            std::array<float, 3> sides_of{size.x, size.y, size.z};
            std::sort(sides_of.begin(), sides_of.end());
            if (main.surface == world::Surface::standard || main.surface == world::Surface::concrete || sides_of[2] < k_slender * sides_of[1]) continue;
        }
        // It folds the way its weight and the throw bend it hardest for how thick it is that way.
        const Vec3 load = (down * k_gravity + w.thrown * k_blow) * w.mass;
        const Vec3 twist = cross(arm, load);
        const u32 u = (n + 1) % 3, v = (n + 2) % 3;
        const float su = std::max(hi[u] - lo[u], 0.01f), sv = std::max(hi[v] - lo[v], 0.01f);
        const float bends_u = std::fabs(at(twist, u)) / (su * sv * sv), bends_v = std::fabs(at(twist, v)) / (sv * su * su);
        const bool about_u = std::fabs(bends_u - bends_v) > 1.0e-3f * (bends_u + bends_v) ? bends_u > bends_v : su >= sv;
        const u32 axis = about_u ? u : v, across = about_u ? v : u;
        // (Nor as a door: a wall struck in stands open.)
        if (!fell && std::fabs(at(down, axis)) > 0.5f) continue;
        // Its far side tears open, the near one stays shut: the hinge is at the edge it folds toward.
        const Vec3 goes = cross(unit(axis) * (at(twist, axis) < 0.0f ? -1.0f : 1.0f), arm);
        made.axis = unit(axis);
        made.through = unit(n);
        made.at = centre + unit(across) * (0.5f * (hi[across] - lo[across]) * (at(goes, across) < 0.0f ? -1.0f : 1.0f));
        found.push_back(std::move(made));
    }
    // The strongest first, and no ring of them: held at both ends a slab would not come down, so the
    // weaker end tears.
    std::stable_sort(found.begin(), found.end(), [](const Bend& p, const Bend& q) { return p.desc.holds > q.desc.holds || (p.desc.holds == q.desc.holds && p.bond < q.bond); });
    std::unordered_map<BodyId, BodyId> joined_to;
    const auto root = [&joined_to](BodyId x) {
        for (auto it = joined_to.find(x); it != joined_to.end(); it = joined_to.find(x)) x = it->second;
        return x;
    };
    usize made = 0;
    for (Bend& k : found) {
        if (made >= k_most_at_once || m_physics.hinges() >= m_settings.max_bends) break;
        const BodyId x = root(body_of_piece(k.holds)), y = root(body_of_piece(k.hangs));
        if (x == y || !hang(t, kit, k)) continue;
        joined_to[y] = x;
        Bends& of = m_bends[id];
        if (of.of != t.broken) {
            for (const Bend& old : of.all) m_physics.remove_hinge(old.hinge);
            of = {t.broken, {}};
        }
        of.all.push_back(k);
        ++made;
    }
}

bool ScenePhysics::hang(const Tracked& t, const world::Kit& kit, Bend& bend) {
    const Broken& b = *t.broken;
    const Vec3& scale = t.look.transform.scale;
    // The hinge in a piece's body: a lone one's frame is its own, all others' the placement's.
    const auto in = [&](u32 piece, BodyId& body, Vec3& at, Vec3& axis, Vec3& through) {
        const Broken::Piece& p = b.pieces[piece];
        body = p.loose ? p.body : t.body;
        at = bend.at;
        axis = bend.axis;
        through = bend.through;
        if (!p.loose || body == k_no_body) return;
        const auto of = m_piece_bodies.find(body);
        if (of == m_piece_bodies.end() || of->second.chunk != nullptr) return;
        const world::Transform& own = kit.pieces[piece].transform;
        const Quat back = conjugate(normalize(own.rotation));
        at = rotate(back, at - mul3({static_cast<float>(own.position.x), static_cast<float>(own.position.y), static_cast<float>(own.position.z)}, scale));
        axis = rotate(back, axis);
        through = rotate(back, through);
    };
    HingeDesc& d = bend.desc;
    in(bend.holds, d.a, d.at_a, d.axis_a, d.normal_a);
    in(bend.hangs, d.b, d.at_b, d.axis_b, d.normal_b);
    if (d.a == k_no_body || d.b == k_no_body || d.a == d.b) return false;
    bend.hinge = m_physics.add_hinge(d);
    return bend.hinge != 0;
}

void ScenePhysics::mind_bends() {
    for (auto it = m_bends.begin(); it != m_bends.end();) {
        const world::EntityId id = (it++)->first; // (mind_bends may let it go)
        mind_bends(id);
    }
}

void ScenePhysics::mind_bends(world::EntityId id) {
    const auto it = m_bends.find(id);
    if (it == m_bends.end()) return;
    const auto found = m_entities.find(id);
    const Tracked* t = found != m_entities.end() ? &found->second : nullptr;
    const world::Kit* kit = t != nullptr ? find_kit(t->look.kit) : nullptr;
    std::vector<Bend>& all = it->second.all;
    if (kit == nullptr || t->remake || t->broken != it->second.of) {
        for (const Bend& k : all) m_physics.remove_hinge(k.hinge);
        m_bends.erase(it);
        return;
    }
    std::erase_if(all, [&](Bend& k) {
        const std::optional<HingeState> now = m_physics.hinge(k.hinge);
        if (now && now->is == HingeState::Is::holds) return false;
        m_physics.remove_hinge(k.hinge);
        if (!now) return true; // (the world was cleared)
        if (now->is == HingeState::Is::parted) {
            k.desc.worn = now->worn;
            return !hang(*t, *kit, k);
        }
        ++m_torn;
        if (const std::optional<BodyState> at = m_physics.state(k.desc.b)) {
            // (Told as if the placement stood where what hung has it.)
            world::Transform as = t->look.transform;
            const auto of = m_piece_bodies.find(k.desc.b);
            const bool alone = of != m_piece_bodies.end() && of->second.chunk == nullptr;
            const Quat turned = alone ? normalize(at->rotation * conjugate(normalize(kit->pieces[k.hangs].transform.rotation))) : at->rotation;
            as.rotation = turned;
            const Vec3 own = rotate(at->rotation, k.desc.at_b), stood = rotate(turned, k.at);
            as.position = at->position + DVec3{own.x, own.y, own.z} - DVec3{stood.x, stood.y, stood.z};
            tell_seam(BreakKind::torn, id, *t->broken, k.bond, as);
        }
        return true;
    });
    if (all.empty()) m_bends.erase(it);
}

void ScenePhysics::drop_bends() {
    for (const auto& [id, bends] : m_bends) {
        for (const Bend& k : bends.all) m_physics.remove_hinge(k.hinge);
    }
    m_bends.clear();
    m_torn = 0;
}

bool ScenePhysics::hangs(BodyId body) const {
    if (!m_physics.hinged(body)) return false;
    const auto of = m_piece_bodies.find(body);
    const auto bends = of != m_piece_bodies.end() ? m_bends.find(of->second.entity) : m_bends.end();
    if (bends == m_bends.end()) return false;
    return std::any_of(bends->second.all.begin(), bends->second.all.end(), [body](const Bend& k) { return k.desc.b == body; });
}

bool ScenePhysics::is_post(const Broken& b, u32 piece, const Vec3& down) {
    const Vec3 size = b.pieces[piece].hi - b.pieces[piece].lo;
    const Vec3 up = abs3(down);
    const float tall = dot(up, size);
    const Vec3 wide = up.y > 0.7f ? Vec3{size.x, 0.0f, size.z} : up.x > 0.7f ? Vec3{0.0f, size.y, size.z} : Vec3{size.x, size.y, 0.0f};
    return tall > k_slender * std::max({wide.x, wide.y, wide.z});
}

bool ScenePhysics::hangs_out(const world::Kit& kit, const Broken& b, u32 bond, u32 piece, const Vec3& down) {
    const StressBond& seam = b.frame->bonds[bond];
    if (!(bending_at(kit, seam).stiff > 0.0f)) return false;
    const auto at = [](const Vec3& v, u32 axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; };
    if (std::fabs(at(down, seam.axis)) > 0.5f) return false; // (it lies on it, or hangs under it)
    const Broken::Piece& p = b.pieces[piece];
    const Vec3 arm = (p.lo + p.hi) * 0.5f - seam.at, size = p.hi - p.lo;
    const float tall = std::fabs(down.x) * size.x + std::fabs(down.y) * size.y + std::fabs(down.z) * size.z;
    return std::fabs(dot(arm, down)) < 0.5f * length(arm) && tall < 0.5f * at(size, seam.axis); // (flat, held out by its end)
}

float ScenePhysics::mass_of(const world::Kit& kit, const Broken& b, u32 piece) {
    return std::max(b.pieces[piece].volume, 1.0e-6f) * world::surface_density(kit.pieces[piece].material.surface);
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

std::vector<std::vector<u32>> ScenePhysics::joined(const Broken& b, std::span<const u32> pieces, const Vec3& up) const {
    std::vector<std::vector<u32>> out;
    std::vector<u8> in(b.pieces.size(), 0);
    // The pieces joined to one another out of `all`.
    const auto part = [&](std::span<const u32> all, std::vector<std::vector<u32>>& to) {
        for (const u32 i : all) in[i] = 1;
        for (const u32 seed : all) {
            if (in[seed] != 1) continue;
            std::vector<u32>& group = to.emplace_back();
            group.push_back(seed);
            in[seed] = 0;
            for (usize at = 0; at < group.size(); ++at) {
                for (const auto& [j, bond] : b.pieces[group[at]].touching) {
                    if (in[j] != 1 || b.gave(bond)) continue;
                    in[j] = 0;
                    group.push_back(j);
                }
            }
            std::sort(group.begin(), group.end());
        }
    };
    std::vector<std::vector<u32>> left;
    part(pieces, left);
    // Too many for one body: parted where a building parts, level between two storeys while it is taller than
    // one, else across its longer side, along the plane near its middle that the fewest pieces reach over.
    const Vec3 side = normalize_or_zero(std::fabs(up.x) < 0.9f ? cross(up, Vec3{1.0f, 0.0f, 0.0f}) : cross(up, Vec3{0.0f, 0.0f, 1.0f}));
    const std::array<Vec3, 3> axes{up, side, cross(up, side)};
    const auto span_of = [&](u32 i, const Vec3& axis) {
        const Vec3 half = (b.pieces[i].hi - b.pieces[i].lo) * 0.5f;
        const float middle = dot((b.pieces[i].lo + b.pieces[i].hi) * 0.5f, axis);
        const float reach = std::fabs(axis.x) * half.x + std::fabs(axis.y) * half.y + std::fabs(axis.z) * half.z;
        return std::pair{middle - reach, middle + reach};
    };
    std::vector<std::pair<float, float>> spans;
    while (!left.empty()) {
        std::vector<u32> group = std::move(left.back());
        left.pop_back();
        if (group.size() <= k_most_chunk) {
            out.push_back(std::move(group));
            continue;
        }
        std::array<std::pair<float, float>, 3> box;
        for (usize a = 0; a < 3; ++a) {
            box[a] = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
            for (const u32 i : group) {
                const auto [lo, hi] = span_of(i, axes[a]);
                box[a] = {std::min(box[a].first, lo), std::max(box[a].second, hi)};
            }
        }
        const auto long_of = [&](usize a) { return box[a].second - box[a].first; };
        const usize across = long_of(1) >= long_of(2) ? 1 : 2;
        const usize axis = long_of(0) > k_storey ? 0 : across;
        spans.clear();
        for (const u32 i : group) spans.push_back(span_of(i, axes[axis]));
        float cut = 0.5f * (box[axis].first + box[axis].second);
        usize fewest = std::numeric_limits<usize>::max();
        constexpr int k_tries = 24;
        for (int t = 0; t < k_tries; ++t) {
            // (The middle first, then further from it to either side, to a quarter of the way in.)
            const float off = 0.25f * static_cast<float>((t + 1) / 2) / static_cast<float>(k_tries / 2) * (t % 2 == 0 ? 1.0f : -1.0f);
            const float plane = box[axis].first + (0.5f + off) * long_of(axis);
            const usize over = static_cast<usize>(std::count_if(spans.begin(), spans.end(), [&](const auto& s) { return s.first < plane - k_touching && s.second > plane + k_touching; }));
            if (over < fewest) {
                fewest = over;
                cut = plane;
            }
        }
        std::vector<u32> low, high;
        for (usize k = 0; k < group.size(); ++k) (spans[k].first + spans[k].second < 2.0f * cut ? low : high).push_back(group[k]);
        if (low.empty() || high.empty()) { // (all of them in one place: any half)
            low.assign(group.begin(), group.begin() + static_cast<std::ptrdiff_t>(group.size() / 2));
            high.assign(group.begin() + static_cast<std::ptrdiff_t>(group.size() / 2), group.end());
        }
        part(low, left);
        part(high, left);
    }
    // (In the order of their first pieces: the same every run.)
    std::sort(out.begin(), out.end());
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
        for (std::vector<u32>& g : joined(b, rest, rotate(conjugate(at.rotation), Vec3{0.0f, 1.0f, 0.0f}))) groups.push_back(std::move(g));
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
    // Single pieces too small for a body with so many awake, or with no room left (the smallest first),
    // fly without one; more of what is still joined than there is room for stays joined as it was.
    std::vector<u8> flies(groups.size(), 0);
    usize bodies = 0;
    {
        std::vector<usize> order(groups.size());
        std::iota(order.begin(), order.end(), usize{0});
        const auto volume = [&](usize g) { return groups[g].size() > 1 ? std::numeric_limits<float>::max() : b.pieces[groups[g][0]].volume; };
        std::stable_sort(order.begin(), order.end(), [&](usize x, usize y) { return volume(x) > volume(y); });
        const usize awake = m_physics.stats().active;
        for (const usize g : order) {
            if (groups[g].size() == 1 && !worth_body(std::cbrt(b.pieces[groups[g][0]].volume), awake + bodies)) flies[g] = 1;
            else ++bodies;
        }
        if (m_piece_bodies.size() + bodies > m_settings.max_loose) retire_still(m_piece_bodies.size() + bodies - m_settings.max_loose, hits.front().body);
        for (usize k = order.size(); k > 0 && m_piece_bodies.size() + bodies > m_settings.max_loose + 1; --k) {
            const usize g = order[k - 1];
            if (groups[g].size() > 1) break;
            if (flies[g] == 0) --bodies;
            flies[g] = 1;
        }
    }
    if (m_piece_bodies.size() + bodies > m_settings.max_loose + 1) {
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
    std::vector<Vec3> speeds(groups.size()); // of the single ones
    for (usize g = 0; g < groups.size(); ++g) {
        PreparedShape shape;
        BodyDesc d;
        if (flies[g] == 0) d = loose_body(was.entity, *kit, b, groups[g], at, hulls.get(), shape);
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
        speeds[g] = d.linear_velocity;
        if (!shape.valid() && d.parts.empty()) continue;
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
        if (ids[k] == k_no_body) continue; // (below: it flies)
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
    if (was.chunk != nullptr) {
        tell_torn(was.entity, b, was.chunk->pieces, false, at);
    } else {
        // (Cut from one: their seams are not bonds of the building's.)
        const Vec3 off = rotate(at.rotation, middle(was.piece));
        const Vec3 size = b.pieces[was.piece].hi - b.pieces[was.piece].lo;
        BreakEvent e;
        e.surface = stuff_of(kit->pieces[was.piece].material);
        e.entity = outside(was.entity, was.piece).first;
        e.at = at.position + DVec3{off.x, off.y, off.z};
        e.spread = 0.5f * length(size);
        e.size = std::cbrt(b.pieces[was.piece].volume / static_cast<float>(groups.size()));
        e.area = e.size * e.size * static_cast<float>(groups.size());
        m_told.add(e);
    }
    // (In order as they came: a chunk of a thousand is found in them at each piece it sheds.)
    const std::ptrdiff_t had = static_cast<std::ptrdiff_t>(poses.size());
    std::vector<Flight>* flights = nullptr;
    for (usize g = 0; g < groups.size(); ++g) {
        for (const u32 i : groups[g]) {
            const auto pose = std::lower_bound(poses.begin(), poses.begin() + had, i, [](const PiecePose& p, u32 piece) { return p.piece < piece; });
            if (pose == poses.begin() + had || pose->piece != i) {
                poses.push_back({i, piece_place(at, kit->pieces[i].transform), 0, 0, false});
            } else {
                pose->still = 0;
                pose->creeping = 0;
            }
            if (b.pieces[i].body != k_no_body) continue;
            b.pieces[i].rubble = true;
            ++m_rubble;
            if (flights == nullptr) flights = &m_flights[was.entity];
            flights->push_back(come_down(was.entity, kit->pieces[i], piece_place(at, kit->pieces[i].transform),
                                         groups[g].size() == 1 ? speeds[g] : now->linear_velocity, i,
                                         t.look.transform.position.y + foot_of(was.entity, t, i), true));
            ++m_flying;
        }
    }
    if (flights != nullptr) {
        std::sort(flights->begin(), flights->end(), [](const Flight& x, const Flight& y) { return x.piece < y.piece; });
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
    // (A frame of steel crumples: what breaks off it as it lands hangs on, bent. Not at the foot of one
    // still standing on what was cut from under it: tied together, that would go on carrying it.)
    if (was.chunk != nullptr && !was.chunk->pinned) bend(was.entity, t, *kit, was.chunk->pieces, push, std::vector<u8>(b.pieces.size(), 0), at.rotation, true);
    mind_bends(was.entity);
    return groups.size();
}

usize ScenePhysics::impact(const DVec3& point, float radius, float impulse) {
    new_rays();
    if (!std::isfinite(radius) || radius <= 0.0f || !std::isfinite(impulse) || impulse <= 0.0f ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) {
        return 0;
    }
    wake_kept_near(point, radius);
    std::vector<std::pair<double, world::EntityId>> ids;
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
        const float bound = (is_joined(id) ? t.broken->reach_bound : whole(*kit, {1.0f, 1.0f, 1.0f})->reach_bound) * most + 1.0f;
        if (apart > static_cast<double>(radius) + bound) continue;
        const float reach = t.broken != nullptr ? t.broken->reach : whole(*kit, sc)->reach;
        if (apart > static_cast<double>(radius) + reach + 0.01) continue;
        ids.push_back({std::max(0.0, apart - static_cast<double>(reach)), id});
    }
    std::sort(ids.begin(), ids.end()); // (the nearest first; the same order every run)
    // What is held within its reach is thrown as any loose thing is.
    std::vector<BodyId> struck_held;
    for (const auto& [id, held] : m_firm) {
        for (const BodyId body : held) {
            const std::optional<DVec3> middle = m_physics.centre_of_mass(body);
            if (middle && length(*middle - point) <= static_cast<double>(radius) + 2.0) struck_held.push_back(body);
        }
    }
    loosen_firm(struck_held, true);
    if (m_blows.empty()) m_blown_by.clear(); // (none going on)
    const Blow blow{point, radius, impulse, ++m_blow_serial};
    usize loosened = 0;
    for (const auto& [apart, id] : ids) {
        if (loosened >= m_settings.blow_pieces) {
            m_blows.push_back({id, blow});
        } else {
            loosened += blow_on(id, blow);
        }
    }
    // What came down and holds together still is broken up by it too (what is loose is
    // thrown by throw_loose).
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
            const float strength = world::piece_strength(*kit, i);
            const float reach = radius * (1.0f - strength / impulse); // (past it the blow is under its strength)
            const float distance = piece_apart(kit->pieces[i], it->second.look.transform.scale, p.lo, p.hi, local, reach);
            if (distance > reach) continue;
            const float times = impulse * (1.0f - distance / radius) / strength;
            if (times < 1.0f) continue;
            landings.push_back({body, i, times, normalize_or_zero(rotate(at->rotation, (p.lo + p.hi) * 0.5f - local)) * std::min(k_max_push, 2.0f * times)});
        }
    }
    break_all(landings);
    show();
    return loosened;
}

usize ScenePhysics::blow_on(world::EntityId id, const Blow& blow) {
    const auto& [point, radius, impulse, serial] = blow;
    const auto found = m_entities.find(id);
    if (found == m_entities.end()) return 0; // (gone since)
    Tracked& t = found->second;
    if (t.in != 0) return blow_on(t.in, blow); // (joined since)
    if (is_joined(id)) {
        std::vector<u64>& had = m_blown_by[id]; // (more than one may be going on)
        if (std::find(had.begin(), had.end(), serial) != had.end()) return 0;
        had.push_back(serial);
    }
    const world::Kit* kit = find_kit(t.look.kit);
    if (t.look.shape != world::Shape::kit || t.body == k_no_body || t.remake || kit == nullptr || !kit->breakable) return 0;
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
        // (Past `reach` the blow is under its strength; within `hard` of all of it, it is thrown as fast as any.)
        const float strength = world::piece_strength(*kit, i);
        const float reach = radius * (1.0f - strength / impulse), hard = radius * (1.0f - 0.5f * k_max_push * strength / impulse);
        const float distance = piece_apart(kit->pieces[i], t.look.transform.scale, p.lo, p.hi, local, reach, hard);
        if (distance > reach) continue;
        const float taken = impulse * (1.0f - distance / radius);
        if (taken < strength) continue;
        const Vec3 centre = (p.lo + p.hi) * 0.5f;
        Vec3 away = centre - local;
        const float length = std::sqrt(away.x * away.x + away.y * away.y + away.z * away.z);
        away = length > 1e-4f ? away * (1.0f / length) : Vec3{0.0f, 1.0f, 0.0f};
        pushes.push_back({i, rotate(t.look.transform.rotation, away) * std::min(k_max_push, 2.0f * taken / strength)});
    }
    if (!pushes.empty() && !is_joined(id)) {
        if (const world::EntityId in = join(id); in != id) return blow_on(in, blow);
    }
    return loosen(id, t, pushes);
}

} // namespace giant::sim
