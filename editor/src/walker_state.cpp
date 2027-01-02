#include "walker_state.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::editor {

namespace {

constexpr double k_grid = 2.0;          // metres a side of the squares others are looked for in
constexpr double k_stuck_seconds = 2.0; // looked at this often while walking
constexpr double k_by_end = 1.0;            // metres from its end it is as good as there, whatever holds it
constexpr double k_storey = 1.5;            // metres up or down that are another storey
constexpr double k_room = 6.0;               // metres high a cellar is at most
constexpr double k_sky = 1000.0;             // metres over a floor looked at for what lies on it
constexpr double k_floor_within = 0.5;      // metres over or under where one was sent there is a floor
constexpr double k_near_end_seconds = 10.0; // within 3 m of the end this long: as near as it comes
constexpr double k_link_reach = 1.2;    // metres from a link's start (at the scene's size) one crosses from
constexpr double k_queue_metres = 8.0;  // within this of a link's start one is queueing for it
constexpr double k_queue_patience = 8.0;
constexpr double k_pack_apart = 1.0; // metres between two walkers' ends within which they are one crowd (one standing ends the other's walk)
constexpr double k_link_wait_seconds = 3.0; // one waits this long for a link's far end to be free
constexpr float k_least_shove = 0.02f;   // m/s times its size: slower into a wall is brushing along it
constexpr double k_shove_patience = 5.0; // times as long pushing at what may give
constexpr double k_crowded_seconds = 3.0; // looked at this often whether one at a crowded end gets on
constexpr usize k_same_spot = 8;         // spots others were last seen sent to, looked through for the same one
constexpr u64 k_place_looks = 4;        // one going round a crowd looks for a place in it every so many steps
constexpr double k_rest_moved = 0.02;    // metres one at rest is shoved before it looks for a drop beside it
constexpr double k_level_metres = 0.75;  // walked, and
constexpr u64 k_level_looks = 60;       // steps gone by, until one looks again for a drop near it
constexpr double k_squeezed_metres = 3.0; // from where it was held up it keeps its usual room again
constexpr double k_edge_seconds = 0.5;   // at the edge of a roof no way leads from, before it says so
constexpr double k_behind_told = 0.25;   // metres from one who has said so, behind whom it says so too
constexpr double k_by_told = 1.0;        // metres from one who has, by whom it looks for a way through for
constexpr double k_told_seconds = 3.0;   // so long without getting
constexpr double k_told_metres = 0.5;    // so much nearer
constexpr u32 k_edge_looks = 3; // looks at being stuck among others at the edge of a roof no way leads from
constexpr u32 k_max_jams = 30; // looks (k_stuck_seconds apart) at being stuck among others who are walking too
constexpr double k_slip_out_seconds = 2.0;   // going straight out of those it slipped into, before it goes back the way it came
constexpr double k_slip_back_seconds = 14.0; // ... and all in all, before the physics parts them
constexpr double k_slip_seen_seconds = 60.0; // after anyone slipped, those at rest are looked at for standing in another
constexpr u32 k_past_after = 2; // looks at being stuck before it brushes past one who comes the other way
constexpr u32 k_beside_after = 4; // ... or past one beside it who goes its own way (two in a doorway's mouth at once)
constexpr u32 k_any_after = 6;    // ... or past whoever is in its way
constexpr double k_past_look = 0.2;    // seconds between looks for one to brush past
constexpr double k_past_seconds = 1.0; // ... for so long at most (then whoever is most in its way by now)
constexpr u32 k_slip_after = 3; // looks at being stuck before it slips through those who hold it
constexpr double k_stuck_share = 0.33;  // moved less than this share of what it was steered to: stuck
constexpr float k_aside_clear = 1.15f;  // one held up can pass this many times both their widths beside its way (step_aside)
constexpr float k_refit = 0.02f;        // its size this far (a share) from its character's: made again
constexpr double k_clear = 0.1;         // metres between two who touch no more
constexpr float k_step_over = 0.3f;     // others under this share of its width are stepped over
constexpr float k_rise = 4.0f;          // striding: its step's height climbed (or let down) this many times a second
constexpr float k_gravity = 9.81f;
constexpr u32 k_most_strides = 8;       // fixed steps stridden in one frame (a long one drops the rest)
// Striding with nothing under it within its reach: the ground is looked for further down under
// its middle, a stretch at a time (short rays keep their hits exact); none: the world there is
// not in yet.
constexpr double k_far_stretch = 128.0;
constexpr int k_far_stretches = 8;
constexpr u64 k_stand_check = 30;       // striding, standing: the ground under it looked at again every so many fixed steps

float size_number(float v) { return std::isfinite(v) ? std::clamp(v, 0.01f, 1000.0f) : 1.0f; }

world::CellCoord square_of(const DVec3& p) {
    const auto at = [](double v) {
        return static_cast<i32>(std::clamp(std::floor(v / k_grid), -2.0e9, 2.0e9));
    };
    return {at(p.x), at(p.z)};
}

// Its origin above its feet: a cube's or a sphere's centre stands half its
// height up; a mesh's or a kit's origin is at its feet.
double lift_of(const world::Entity& e) {
    switch (e.shape) {
    case world::Shape::cube:
    case world::Shape::sphere: return 0.5 * std::fabs(e.transform.scale.y);
    default: return 0.0;
    }
}


} // namespace

// What it stands on, as the physics has it (any floor), and as the map does where it is the same
// one (water).
struct WalkerState::Underfoot final : nav::Ground {
    const sim::PhysicsWorld& world;
    const nav::NavMap& map;
    double step;
    bool on_map;
    bool over_lip = false; // its middle is past the last of its floor the map has, over lower ground (the floor's own edge is nearer than a sample's)
    float girth = 0.0f;    // its own radius
    double tall = 0.0;     // its own height
    bool pressed = false;  // others are close by, to be shoved by
    double wary = k_wary;  // metres more it keeps from a drop then, on a walkway: less the more often it was held up
    const DVec3* level; // the middle of k_level metres each way with no drop in them, as the map has it (none: not known)
    Underfoot(const sim::PhysicsWorld& w_in, const nav::NavMap& m, double step_in, bool on, const DVec3* level_in)
        : world(w_in), map(m), step(step_in), on_map(on), level(level_in) {}
    // Whether the map has ground for k_level metres each way of `at` (and as far again as its ground may reach
    // past a real edge), none of it more than a step from the next.
    static bool level_round(const nav::NavMap& map, const DVec3& at) {
        const double past = k_level + static_cast<double>(map.settings().agent_radius) + 0.5 * nav::k_nav_spacing;
        const int n = static_cast<int>(std::ceil(past / nav::k_nav_spacing));
        const float most = map.settings().step_height;
        std::array<float, 2 * k_level_most + 1> row{}; // the row before's
        if (n > k_level_most) return false;
        for (int j = -n; j <= n; ++j) {
            float before = 0.0f;
            for (int i = -n; i <= n; ++i) {
                const nav::NavMap::Sample s = map.at(at.x + i * nav::k_nav_spacing, at.z + j * nav::k_nav_spacing, at.y);
                if (!s.built || !s.walkable || s.deep) return false;
                float& up = row[static_cast<usize>(i + n)];
                if ((i > -n && std::fabs(s.height - before) > most) || (j > -n && std::fabs(s.height - up) > most)) return false;
                before = up = s.height;
            }
        }
        return true;
    }
    // Down to the ground under (x, z), one standing at `height`: none in a stretch's slope (45 degrees) and a step.
    // (`steep`: whether that is more than one stands on.)
    std::optional<double> under(double x, double z, double height, bool* steep = nullptr) const {
        // (A platform that moves or floats is ground as any is; those standing below a ledge are not.)
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        const std::optional<sim::RayHit> hit = world.raycast({x, height + step, z}, {0.0f, -1.0f, 0.0f}, 2.0 * step + k_stretch, solid);
        if (!hit) return std::nullopt;
        if (steep != nullptr) *steep = hit->distance > 1e-4 && std::fabs(hit->normal.y) < k_steep; // (a wall's underside flush with the floor is as level)
        return hit->distance > 1e-4 ? hit->point.y : height; // (inside something: a wall, no drop)
    }
    // The same `t` metres from `from` along (x, z), a length of 1; over a crack too narrow to fall into (where a hole in
    // the terrain and the floor set in it do not quite meet), the ground across it.
    std::optional<double> under_on(const DVec3& from, double x, double z, double t, double height, double least, bool* steep = nullptr) const {
        const std::optional<double> g = under(from.x + x * t, from.z + z * t, height, steep);
        if (g && *g >= least) return g;
        // (Ground on both sides of it, no farther apart than that: wherever in it this is, one two thirds as wide is
        // stepped over, and none as wide as a small one is thick.)
        const double wide = std::min(k_crack, 1.6 * static_cast<double>(girth));
        const auto at = [&](double by, bool* slants) { return under(from.x + x * (t + by), from.z + z * (t + by), height, slants); };
        for (const double ahead : {wide / 3.0, 2.0 * wide / 3.0}) {
            bool other = false;
            const std::optional<double> across = at(ahead, &other);
            if (!across || *across < least) continue;
            const std::optional<double> before = at(ahead - wide, nullptr);
            if (!before || *before < least) continue;
            if (steep != nullptr) *steep = other;
            return across;
        }
        // (Under the edge of ground a little over a step up, which is as thin as paper: a wall to it, no drop. Not
        // with room under it, as below a board: a low one walks on, and over the edge there.)
        if (!g) {
            sim::PhysicsWorld::RayFilter solid;
            solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
            const std::optional<sim::RayHit> up = world.raycast({from.x + x * t, height + 2.0 * step, from.z + z * t}, {0.0f, -1.0f, 0.0f}, step, solid);
            if (up && up->distance > 1e-4 && up->point.y < height + tall) return height;
        }
        return g;
    }
    bool in_the_way(const DVec3& from, const DVec3& to) const override { return on_map && (nav::walled(map, from, to) || wall_between(from, to) || (level == nullptr && steps_wrong(from, to))); }
    // Whether a wall stands between (up against one the map has no ground under it to say so): as far off at its knees as
    // at its chest, which a flight of stairs is not.
    bool wall_between(const DVec3& from, const DVec3& to) const {
        const double dx = to.x - from.x, dz = to.z - from.z, way = nav::flat_length(dx, dz);
        if (!(way > 1e-6)) return false;
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        const Vec3 ahead{static_cast<float>(dx / way), 0.0f, static_cast<float>(dz / way)};
        const std::optional<sim::RayHit> low = world.raycast({from.x, from.y + step + 0.05, from.z}, ahead, way, solid);
        if (!low || std::fabs(low->normal.y) >= k_steep) return false;
        const std::optional<sim::RayHit> high = world.raycast({from.x, from.y + 3.0 * step, from.z}, ahead, way, solid);
        return high && std::fabs(high->normal.y) < k_steep && std::fabs(high->distance - low->distance) < 0.1f;
    }
    // Whether something loose lies on `spot`, or no farther from it than `within` on the side of one at `from`, with
    // nothing else between them.
    bool loose_at(const DVec3& spot, const DVec3& from, double within) const {
        const double dx = spot.x - from.x, dz = spot.z - from.z, way = nav::flat_length(dx, dz);
        if (!(way > 1e-6)) return false;
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        const std::optional<sim::RayHit> hit = world.raycast({spot.x - dx / way * within, spot.y + step + 0.05, spot.z - dz / way * within}, {static_cast<float>(dx / way), 0.0f, static_cast<float>(dz / way)}, within, solid);
        if (!hit || !world.is_dynamic(hit->body)) return false;
        const double up = spot.y - from.y, far_off = nav::flat_length(way, up);
        const std::optional<sim::RayHit> first = world.raycast({from.x, from.y + step + 0.05, from.z}, {static_cast<float>(dx / far_off), static_cast<float>(up / far_off), static_cast<float>(dz / far_off)}, far_off, solid);
        return !first || first->body == hit->body;
    }
    // Whether the way there goes over more than a step at once, as from the floor onto the open side of a flight of
    // stairs or down off it (between two samples the map does not say where), as far as one looks past a
    // corner. Asked only where the map has higher or lower ground on it.
    bool steps_wrong(const DVec3& from, const DVec3& to) const {
        const double dx = to.x - from.x, dz = to.z - from.z, way = nav::flat_length(dx, dz);
        if (!(way > 1e-6)) return false;
        const double most = std::min(way, 2.0), look = 0.5 * nav::k_nav_spacing;
        // (By the ground under its middle: its feet may hang on the edge of a step beside it.)
        double height = under(from.x, from.z, from.y).value_or(from.y);
        bool level_way = true;
        for (double on = look; on < most + look && level_way; on += look) {
            const double by = std::min(on, most);
            const nav::NavMap::Sample s = map.at(from.x + dx / way * by, from.z + dz / way * by, from.y);
            level_way = !s.built || (s.walkable && std::fabs(static_cast<double>(s.height) - height) <= 0.5 * k_side_step);
        }
        if (level_way) return false;
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        // Down from its head: a tread it would walk against is in the way as well as one it would step on.
        const double head = 0.95 * static_cast<double>(map.settings().clearance) * step / std::max(static_cast<double>(map.settings().step_height), 1e-3);
        const int parts = static_cast<int>(std::clamp(std::ceil(most / k_close), 1.0, 16.0));
        for (int k = 1; k <= parts; ++k) {
            const double on = most / way * k / parts;
            const std::optional<sim::RayHit> hit = world.raycast({from.x + dx * on, height + head, from.z + dz * on}, {0.0f, -1.0f, 0.0f}, head + step + k_stretch, solid);
            if (!hit) return false; // (a drop: falls_away's)
            if (!(hit->distance > 1e-4) || std::fabs(hit->point.y - height) > step + k_hair) return true;
            // (As wide as it is: from beside a flight its middle would go up the second tread, its shoulder against the third.)
            // (On the level there is nothing to look for.)
            if (std::fabs(hit->point.y - height) < k_hair) continue;
            const double stands = std::max(height, hit->point.y), r = static_cast<double>(girth), ax = r * dx / way, az = r * dz / way;
            for (const double side : {-0.87, 0.87}) {
                const std::optional<sim::RayHit> by = world.raycast({from.x + dx * on + 0.5 * ax - side * az, height + head, from.z + dz * on + 0.5 * az + side * ax}, {0.0f, -1.0f, 0.0f}, head, solid);
                if (by && by->distance > 1e-4 && by->point.y > stands + step + k_hair && by->point.y < height + head - 0.05) return true;
            }
            height = hit->point.y;
        }
        return false;
    }
    bool squeezes_by(const DVec3& from, const DVec3& to) const override {
        // (Not with little ground behind it too, as in the middle of a very narrow one: no two get by each other
        // there, and it would only stand nearer an edge.)
        return wary < k_wary && walkway(from, to, 2.0 * k_give) && !ledge(from, {from.x - 1.25 * (to.x - from.x), from.y, from.z - 1.25 * (to.z - from.z)}, 0.0);
    }
    // Whether the ground ends behind it too, no farther off than `wide` (or a wall stands there: a flight of stairs along
    // one), or cornerwise on both sides (the bend of one).
    bool walkway(const DVec3& from, const DVec3& to, double wide) const {
        const double dx = to.x - from.x, dz = to.z - from.z, way = nav::flat_length(dx, dz);
        const auto ends = [&](double back, double aside, double past = k_wary) { return ledge(from, {from.x - (dx * back + dz * aside) / way, from.y, from.z - (dz * back - dx * aside) / way}, past); };
        return way > 1e-6 && (ends(wide, 0.0, 0.0) || wall_behind(from, dx / way, dz / way, wide) || (ends(k_give, k_give) && ends(k_give, -k_give)));
    }
    bool wall_behind(const DVec3& from, double x, double z, double within) const {
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        return world.raycast({from.x, from.y + 2.0 * step, from.z}, {static_cast<float>(-x), 0.0f, static_cast<float>(-z)}, within, solid).has_value();
    }
    bool falls_away(const DVec3& from, const DVec3& to, double round) const override {
        if (level != nullptr && std::fabs(to.x - level->x) + round <= k_level && std::fabs(to.z - level->z) + round <= k_level) return false;
        const double dx = to.x - from.x, dz = to.z - from.z, way = nav::flat_length(dx, dz);
        const int parts = static_cast<int>(std::clamp(std::ceil(way / k_stretch), 1.0, 64.0));
        double height = from.y;
        for (int k = 1; k <= parts; ++k) {
            const std::optional<double> g = way > 1e-6 ? under_on(from, dx / way, dz / way, way * k / parts, height, -std::numeric_limits<double>::infinity()) : under(from.x, from.z, height);
            if (!g) return true;
            height = *g;
        }
        for (int r = 0; r < 4 && round > 0.0; ++r) {
            const double by = r % 2 == 0 ? round : -round;
            if (!under(to.x + (r < 2 ? by : 0.0), to.z + (r < 2 ? 0.0 : by), height)) return true;
        }
        bool water = false;
        if (over_lip) return ledge(from, to); // (the map sees none from the lower ground: by what is under it alone)
        if (!on_map) return false;
        const bool near_by = nav::drops_away(map, from, to, &water);
        if (near_by && water) return true;
        // (A bank's face may take up the whole of the sample next the lip, and the map's drop lies a sample
        // farther out than the real one: looked for that much farther, as the ledge itself is where others may
        // shove it. By itself it goes as near the edge as it was sent.)
        if (!(way > 1e-6)) return false;
        const DVec3 past{to.x + dx / way * nav::k_nav_spacing, to.y, to.z + dz / way * nav::k_nav_spacing};
        if (!near_by && !nav::drops_away(map, from, past, &water)) return false;
        if (ledge(from, to, 0.0)) return true;
        if ((!pressed && !near_by) || !ledge(from, to)) return false;
        // (With a drop as near behind it, a walkway: all kept to its middle, no two would pass each other. One held up
        // on a wider one, or in the bend of one, dares nearer; at a bank with ground behind it a jam is no reason to.)
        if (ledge(from, {from.x - dx * k_give / way, from.y, from.z - dz * k_give / way})) return false;
        return !(wary < k_wary) || ledge(from, to, wary) || !walkway(from, to, 2.0 * k_give);
    }
    // Where the map says so, half a metre at a time: whether there is a ledge indeed, more than a step down, and
    // not the ground on the other side of a door's jamb, or a flight of stairs come down aslant.
    bool ledge(const DVec3& from, const DVec3& to, double past = k_wary) const {
        // (As far past `to` as the map is wary of one: a crowd's shove needs that much room.)
        const double dx = to.x - from.x, dz = to.z - from.z, far_way = nav::flat_length(dx, dz), way = far_way + past;
        if (!(far_way > 1e-6)) return true;
        sim::PhysicsWorld::RayFilter solid;
        solid.accept = [this](sim::BodyId id, u64) { return !world.is_character_body(id); };
        const std::optional<sim::RayHit> wall = world.raycast({from.x, from.y + step + 0.05, from.z}, {static_cast<float>(dx / far_way), 0.0f, static_cast<float>(dz / far_way)}, way, solid);
        const double open = wall ? static_cast<double>(wall->distance) : way;
        const int parts = static_cast<int>(std::clamp(std::ceil(open / k_close), 1.0, 64.0));
        // (By the ground under its middle: hung on the edge of the tread over the one it stands on, the open side of a
        // flight of stairs is a step deeper than it is, and it kept off the way down for good.)
        double height = under(from.x, from.z, from.y).value_or(from.y);
        if (height < from.y - step) height = from.y;
        double before = height;
        bool was_steep = false; // (a bank too steep to stand on is one as well: twice running, not a stair's rounded nose)
        for (int k = 1; k <= parts; ++k) {
            bool steep = false;
            const std::optional<double> g = under_on(from, dx / far_way, dz / far_way, open * k / parts, height, before - step, &steep);
            if (!g || *g < before - step || (steep && was_steep && *g < height)) return true;
            was_steep = steep;
            before = height;
            height = *g;
        }
        return false;
    }
    static constexpr double k_close = 0.125;
    static constexpr double k_crack = 0.24;     // metres: as wide as a grown one's foot is long; nobody falls into less
    static constexpr double k_side_step = 0.26; // metres: a stair's own step is lower
    static constexpr double k_hair = 0.01;      // metres more than a step's height is a step still
    static constexpr double k_wary = 0.5;
    static constexpr double k_give = 1.3;    // metres of ground to give way to (and k_wary), or it is a walkway (one aslant is looked across aslant)
    static constexpr float k_steep = 0.695f; // the cosine of 46 degrees (a character stands on 45)
    static constexpr double k_stretch = 0.5; // metres looked at a time
    static constexpr double k_level = 1.75;
    static constexpr int k_level_most = 8;   // samples each way
};

const char* WalkerState::to_string(Phase phase) {
    switch (phase) {
    case Phase::searching: return "searching";
    case Phase::walking: return "walking";
    case Phase::arrived: return "arrived";
    case Phase::failed: return "failed";
    }
    return "failed";
}

WalkerState::WalkerState(PhysicsState& physics, NavState& nav) : m_physics(physics), m_nav(nav) {}

WalkerState::~WalkerState() {
    for (const auto& [id, w] : m_walkers) {
        if (w.character != sim::k_no_character) m_physics.world().remove_character(w.character);
        if (w.search != 0) m_nav.cancel(w.search);
    }
}

float WalkerState::pace(float size) { return std::sqrt(size_number(size)); }
float WalkerState::tempo(float size) { return 1.0f / std::sqrt(size_number(size)); }

nav::FollowSettings WalkerState::sized(const Walker& w) {
    nav::FollowSettings s = w.settings;
    if (w.size == 1.0f) return s;
    s.speed = std::min(s.speed * pace(w.size), 100.0f); // (the physics' fastest)
    s.radius *= w.size;
    s.corner *= w.size;
    s.arrive *= w.size;
    s.slow *= w.size;
    s.avoid *= w.size;
    return s;
}

Vec3 WalkerState::clip_velocity(const Walker& w) {
    const float by = pace(w.size);
    return {w.velocity.x / by, 0.0f, w.velocity.z / by};
}

sim::CharacterDesc WalkerState::describe(const Walker& w) const {
    const sim::CharacterDesc person;
    sim::CharacterDesc desc;
    desc.position = w.feet;
    desc.radius = std::max(w.settings.radius * w.size, 0.05f);
    desc.height = std::max(w.height * w.size, 2.0f * desc.radius + 0.02f);
    desc.step_height = std::min(m_nav.settings().step_height * w.size, 0.5f * desc.height);
    desc.max_slope_degrees = m_nav.settings().max_slope_degrees + 5.0f; // walks what the map says it can
    // (As heavy as its volume, as strong as its muscles' section, swimming where it is as deep in.)
    desc.mass = std::clamp(person.mass * w.size * w.size * w.size, 1e-3f, 1.0e9f);
    desc.strength = person.strength * w.size * w.size;
    desc.swim_depth = person.swim_depth * w.size;
    desc.swim_speed = std::min(person.swim_speed * pace(w.size), 100.0f);
    desc.climb_speed = person.climb_speed * pace(w.size);
    desc.user = w.entity; // a shot or a ray that meets it names it
    return desc;
}

bool WalkerState::make_character(Walker& w) {
    w.character = m_physics.world().add_character(describe(w));
    w.made_size = w.size;
    return w.character != sim::k_no_character;
}

void WalkerState::again(Walker& w) {
    if (w.phase != Phase::searching && w.phase != Phase::walking) return;
    if (w.search != 0) m_nav.cancel(w.search);
    w.search = 0;
    drop_way(w);
    w.follow.clear();
    w.stuck_for = 0.0;
    w.expected = 0.0;
    w.stuck_from = w.feet;
    seek(w);
}

void WalkerState::mind_fall(const world::Scene& scene, Walker& w) {
    if (w.crossing) return;
    sim::PhysicsWorld& world = m_physics.world();
    const std::optional<double> floor = world.fall_floor();
    const auto let_go = [&](bool lost) {
        w.lost = lost;
        w.velocity = {};
        w.fall = 0.0f;
        if (w.striding) return;
        world.set_character_input(w.character, {});
        world.hold_character(w.character, lost);
    };
    sim::PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    const double tall = static_cast<double>(w.height * w.size);
    const double knee = std::max(0.5 * tall, 0.5);
    // Fixed ground at a place, and room to stand on it (built over meanwhile, a ray begun inside meets it at once).
    const auto ground_at = [&](const DVec3& place) -> std::optional<DVec3> {
        const DVec3 from = place + DVec3{0.0, knee, 0.0};
        const std::optional<sim::RayHit> hit = world.raycast(from, {0.0f, -1.0f, 0.0f}, 3.0 * knee, fixed);
        if (!hit || !(hit->distance > 1e-4)) return std::nullopt;
        if (world.raycast(from, {0.0f, 1.0f, 0.0f}, std::max(hit->point.y + tall - from.y, 0.01), fixed)) return std::nullopt;
        return hit->point;
    };
    // (A place that is no number is under any floor.)
    if (!floor || w.feet.y >= *floor) {
        if (w.lost) let_go(false); // (there is ground further down now: it falls on)
        const std::optional<sim::CharacterState> c = w.striding ? std::nullopt : world.character_state(w.character);
        if (w.striding ? !w.grounded : !(c && c->on_ground)) return;
        // (A step or so between the two, so the older is clear of an edge the newer is at.)
        const double apart = 2.0 * std::max(static_cast<double>(w.radius()), 0.2);
        const auto near_to = [&](const std::optional<DVec3>& place) {
            if (!place) return false;
            const DVec3 d = w.feet - *place;
            return d.x * d.x + d.y * d.y + d.z * d.z < apart * apart;
        };
        if (near_to(w.stood[1]) || near_to(w.tried)) return;
        w.tried = w.feet;
        // (On a raft or a lift, it may be gone: the fixed ground is further down, if any.)
        const std::optional<DVec3> on = ground_at(w.feet);
        if (!on || std::fabs(on->y - w.feet.y) > 0.1 * tall) return;
        w.stood[0] = w.stood[1];
        w.stood[1] = w.feet;
        return;
    }
    if (w.lost && m_looks % k_lost_look != 0) return;
    // Back where it stood, if there is still ground there; else where the scene has it, if there is.
    std::optional<DVec3> to, at[3] = {w.stood[0], w.stood[1], std::nullopt};
    // (As the scene has it: at its own size, whatever it has grown to.)
    if (const world::Entity* e = scene.find(w.entity)) at[2] = e->transform.position - DVec3{0.0, w.lift, 0.0};
    for (const std::optional<DVec3>& place : at) {
        if (!to && place && place->y >= *floor) to = ground_at(*place);
    }
    if (!to) {
        if (!w.lost) let_go(true);
        return;
    }
    let_go(false);
    w.stood[0].reset(); // (fallen from there again: the next place is tried)
    w.stood[1].reset();
    w.tried.reset();
    w.feet = *to;
    w.previous = *to;
    w.landed.reset();
    w.aside.reset();
    if (!w.striding) world.set_character_position(w.character, *to); // (at rest)
    w.back_for = 0.0;
    ++w.fell;
    ++m_fallen;
    if (w.phase == Phase::arrived) return;
    if (++w.falls > k_most_falls) {
        if (w.search != 0) m_nav.cancel(w.search);
        if (w.next_search != 0) m_nav.cancel(w.next_search);
        w.search = 0;
        w.next_search = 0;
        drop_way(w);
        w.follow.clear();
        w.phase = Phase::failed;
        w.reason = "it falls out of the world on its way";
        return;
    }
    // (Sent somewhere as it fell, or stuck in the air, there was no way: there may be from here.)
    if (w.phase == Phase::failed) w.phase = Phase::searching;
    w.reason.clear();
    w.short_of = 0.0;
    w.searches = 1;
    w.least_left = -1.0;
    w.slipped = false;
    again(w);
}

bool WalkerState::fit(Walker& w) {
    sim::PhysicsWorld& world = m_physics.world();
    const bool wide = w.radius() > k_stride_radius;
    if (wide) {
        if (!w.striding) {
            // Its character let go: its feet stride on from where they are.
            Vec3 moving{};
            if (const auto s = world.character_state(w.character)) {
                w.feet = s->position;
                moving = s->velocity;
            }
            if (world.contains_character(w.character)) world.remove_character(w.character);
            w.character = sim::k_no_character;
            w.striding = true;
            w.crossing.reset(); // (too wide for links now: it strides on from where it is)
            drop_way(w);
            w.previous = w.feet;
            w.fall = std::max(-moving.y, 0.0f);
            w.grounded = false;
            again(w); // (its way is another's now: straight, or the map's)
        }
        w.made_size = w.size;
        return true;
    }
    if (w.striding) {
        w.striding = false;
        w.shoving = false;
        if (!make_character(w)) return false;
        world.set_character_velocity(w.character, {w.velocity.x, -w.fall, w.velocity.z});
        w.fall = 0.0f;
        again(w); // (its way is another's now: straight, or the map's)
        return true;
    }
    if (!world.contains_character(w.character)) return make_character(w);
    if (!world.reshape_character(w.character, describe(w))) return false;
    w.made_size = w.size;
    return true;
}

void WalkerState::seek(Walker& w) {
    w.seek_in = 0.0;
    if (w.striding) {
        // (The map is a person's: one this wide goes straight there, over what it can step on.)
        drop_way(w);
        w.follow.set_path({w.feet, w.target});
        w.left_from = w.follow.remaining(w.feet);
        w.phase = Phase::walking;
        w.search = 0;
        return;
    }
    w.phase = Phase::searching;
    w.search = m_nav.find_path(from_where(w), w.target);
    w.sought_y = from_where(w).y;
}

float WalkerState::radius_of(const world::Entity& e) const {
    const float wide = 0.5f * std::max(std::fabs(e.transform.scale.x), std::fabs(e.transform.scale.z));
    return std::clamp(wide, 0.2f, std::max(0.2f, m_nav.settings().agent_radius));
}

bool WalkerState::strides(const world::Scene& scene, world::EntityId id) const {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return false;
    return radius_of(*e) * (size_of ? size_number(size_of(id)) : 1.0f) > k_stride_radius;
}

std::optional<WalkerState::Standing> WalkerState::standing(world::EntityId id) const {
    const Walker* w = find(id);
    if (w == nullptr) return std::nullopt;
    if (w->striding) return Standing{w->feet, {w->velocity.x, -w->fall, w->velocity.z}};
    if (w->crossing) return Standing{w->crossing->to, {}}; // (over a link: where it lands, as a save should have it)
    if (const auto s = m_physics.world().character_state(w->character)) return Standing{s->position, s->velocity};
    return std::nullopt;
}

std::optional<DVec3> WalkerState::feet_of(const world::Scene& scene, world::EntityId id) const {
    if (const Walker* w = find(id)) {
        if (w->striding) return w->feet;
        if (w->crossing) return w->crossing->to; // (a way asked for now starts where it lands)
        if (const auto s = m_physics.world().character_state(w->character)) return s->position;
        return w->feet;
    }
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return std::nullopt;
    // (Its origin is as far above its feet as its size puts it: stands().)
    const double size = static_cast<double>(size_of ? size_number(size_of(id)) : 1.0f);
    return e->transform.position - DVec3{0.0, lift_of(*e) * size, 0.0};
}

std::string WalkerState::walk_to(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed,
                                 const std::vector<DVec3>* path, float pack, const Vec3* moving) {
    const bool was = m_walkers.contains(id) && scene.identity() == m_scene && m_physics.runs() == m_run;
    std::string why = start(scene, id, to, speed, path, nullptr);
    if (!why.empty()) return why;
    Walker& w = m_walkers.at(id);
    w.settings.pack = pack;
    if (moving != nullptr && !was && std::isfinite(moving->x) && std::isfinite(moving->z)) {
        // (Over the ground only, and no faster than it walks: falling is the physics'.)
        Vec3 v{moving->x, 0.0f, moving->z};
        const float fast = std::sqrt(v.x * v.x + v.z * v.z);
        const float most = sized(w).speed;
        if (fast > most) v = {v.x * most / fast, 0.0f, v.z * most / fast};
        if (!w.striding) m_physics.world().set_character_velocity(w.character, v);
        w.velocity = v;
    }
    return why;
}

std::string WalkerState::head_for(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed) {
    const auto it = m_walkers.find(id);
    const bool ours = it != m_walkers.end() && scene.identity() == m_scene && m_physics.runs() == m_run;
    if (!ours || (it->second.phase != Phase::walking && it->second.phase != Phase::searching)) {
        return walk_to(scene, id, to, speed);
    }
    if (!(std::fabs(to.x) <= nav::k_max_nav_coordinate) || !(std::fabs(to.z) <= nav::k_max_nav_coordinate) ||
        !std::isfinite(to.y)) {
        return "not a place";
    }
    if (!(speed > 0.0f) || !(speed <= 20.0f)) return "speed must be over 0 and at most 20 m/s";
    Walker& w = it->second;
    w.settings.speed = speed;
    if (w.next_search != 0) m_nav.cancel(w.next_search);
    w.next_search = 0;
    if (w.phase == Phase::searching) {
        // Still looking for its way (its first, or stuck and looking again): for the way there instead, the times
        // it has looked kept (one held up still fails in the end).
        if (w.search != 0) m_nav.cancel(w.search);
        w.search = 0;
        w.target = to;
        seek(w);
        return {};
    }
    if (w.striding) {
        // (What it had walked of its way since it was last looked at is kept: held up, it is still stuck.)
        const double walked = w.left_from - w.follow.remaining(w.feet);
        w.target = to;
        drop_way(w);
        w.follow.set_path({w.feet, w.target});
        w.left_from = w.follow.remaining(w.feet) + walked;
        w.near_end_for = 0.0;
        w.crowd_anew();
        return {};
    }
    w.next_target = to;
    w.asked = false;
    w.next_sought_y = from_where(w).y;
    const std::optional<sim::CharacterState> c = m_physics.world().character_state(w.character);
    w.next_in_air = !w.striding && !(c && c->on_ground);
    w.next_search = m_nav.find_path(from_where(w), to);
    return {};
}

bool WalkerState::halt(world::EntityId id) {
    const auto it = m_walkers.find(id);
    if (it == m_walkers.end()) return false;
    Walker& w = it->second;
    if (w.search != 0) m_nav.cancel(w.search);
    if (w.next_search != 0) m_nav.cancel(w.next_search);
    w.search = 0;
    w.next_search = 0;
    drop_way(w);
    w.follow.clear();
    w.target = w.feet;
    w.phase = Phase::arrived;
    w.reason.clear();
    w.short_of = 0.0;
    w.cut_off = w.cut_unsure = false;
    w.velocity = {};
    w.landed.reset();
    w.aside.reset(); // (it stays right here)
    return true;
}

void WalkerState::stay(world::EntityId id) {
    const auto it = m_walkers.find(id);
    if (it == m_walkers.end()) return;
    const Walker& w = it->second;
    if (w.cut_off || w.phase == Phase::walking || w.phase == Phase::searching) static_cast<void>(halt(id));
}

bool WalkerState::face(world::EntityId id, float yaw) {
    const auto it = m_walkers.find(id);
    if (it == m_walkers.end() || !std::isfinite(yaw)) return false;
    if (it->second.phase != Phase::arrived && it->second.phase != Phase::failed) return false;
    it->second.yaw = yaw;
    return true;
}

float WalkerState::radius(const world::Scene& scene, world::EntityId id) const {
    if (const Walker* w = find(id)) return w->radius();
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return 0.0f;
    return radius_of(*e) * (size_of ? size_number(size_of(id)) : 1.0f);
}

std::string WalkerState::resume(const world::Scene& scene, world::EntityId id, const Resume& r) {
    if (!(std::fabs(r.feet.x) <= nav::k_max_nav_coordinate) || !(std::fabs(r.feet.z) <= nav::k_max_nav_coordinate) ||
        !(std::fabs(r.feet.y) <= 1e8) || !std::isfinite(r.yaw) || !std::isfinite(r.velocity.x) ||
        !std::isfinite(r.velocity.y) || !std::isfinite(r.velocity.z)) {
        return "not a place";
    }
    if (m_walkers.contains(id)) drop(id); // (made again where the save had it)
    return start(scene, id, r.target, r.speed, nullptr, &r);
}

std::string WalkerState::start(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed,
                               const std::vector<DVec3>* path, const Resume* from) {
    if (!m_physics.simulating()) return "not simulating (simulate on first): walkers move with the physics";
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    if (e->shape == world::Shape::decal || world::hangs(e->shape)) return "a decal, cloth or rope cannot walk";
    if (e->body != world::BodyKind::none) {
        return "entity " + std::to_string(id) + " has a body (set body \"none\" first: it walks as a character)";
    }
    (void)let_go(id); // (held till now: it walks)
    if (!(std::fabs(to.x) <= nav::k_max_nav_coordinate) || !(std::fabs(to.z) <= nav::k_max_nav_coordinate) ||
        !std::isfinite(to.y)) {
        return "not a place";
    }
    if (!(speed > 0.0f) || !(speed <= 20.0f)) return "speed must be over 0 and at most 20 m/s";
    if (scene.identity() != m_scene || m_physics.runs() != m_run) {
        clear();
        m_scene = scene.identity();
        m_run = m_physics.runs();
    }
    auto it = m_walkers.find(id);
    if (it == m_walkers.end()) {
        if (m_walkers.size() >= k_max_walkers) return "too many walkers (" + std::to_string(k_max_walkers) + ")";
        Walker w;
        w.entity = id;
        w.lift = lift_of(*e);
        w.rotation = e->transform.rotation;
        w.scale = e->transform.scale;
        w.size = size_of ? size_number(size_of(id)) : 1.0f;
        w.feet = from != nullptr ? from->feet
                                 : e->transform.position - DVec3{0.0, w.lift * static_cast<double>(w.size), 0.0};
        // As wide as it is (within what the map keeps clear), as tall as a cube or sphere is.
        const nav::NavSettings& map = m_nav.settings();
        w.settings.radius = radius_of(*e);
        if (e->shape == world::Shape::cube || e->shape == world::Shape::sphere) {
            w.height = std::clamp(std::fabs(e->transform.scale.y), 2.0f * w.settings.radius + 0.1f,
                                  std::max(2.0f * w.settings.radius + 0.1f, map.clearance));
        }
        w.made_size = w.size;
        w.striding = w.radius() > k_stride_radius;
        w.previous = w.feet;
        if (!w.striding && !make_character(w)) return "the physics refused its character";
        // Facing as placed: its +z turned about y.
        const Vec3 f = rotate(w.rotation, Vec3{0.0f, 0.0f, 1.0f});
        w.yaw = std::atan2(f.x, f.z);
        w.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -w.yaw) * w.rotation); // its turn about y taken out
        if (from != nullptr) w.yaw = from->yaw;
        it = m_walkers.emplace(id, std::move(w)).first; // (drawn as moving from its first pose)
    }
    Walker& w = it->second;
    if (w.search != 0) m_nav.cancel(w.search);
    if (w.next_search != 0) m_nav.cancel(w.next_search);
    w.next_search = 0;
    if (!w.striding) {
        if (const auto s = m_physics.world().character_state(w.character)) w.feet = s->position;
    }
    w.target = to;
    w.settings.speed = speed;
    w.settings.pack = nav::FollowSettings{}.pack;
    drop_way(w);
    w.follow.clear();
    w.phase = Phase::searching;
    w.reason.clear();
    w.searches = 1;
    w.falls = 0;
    w.seek_in = 0.0;
    w.stuck_for = 0.0;
    w.expected = 0.0;
    w.left_from = 0.0;
    w.near_end_for = 0.0;
    w.crowd_anew();
    w.aside.reset();
    w.stuck_from = w.feet;
    w.landed.reset(); // (a walk begun anew is judged as any)
    w.search = 0;
    if (from != nullptr) {
        if (w.striding) {
            w.fall = std::max(-from->velocity.y, 0.0f);
        } else {
            m_physics.world().set_character_velocity(w.character, from->velocity);
        }
        w.velocity = {from->velocity.x, 0.0f, from->velocity.z};
        if (from->phase == Phase::arrived || from->phase == Phase::failed) {
            w.phase = from->phase; // (standing where it got to)
            w.reason = from->reason;
            w.short_of = from->phase == Phase::failed ? from->short_of : 0.0;
            w.cut_off = w.short_of < 0.0; // (up on a lift that stood still, it goes on once that comes down)
            w.cut_from = w.target.y;
            w.sought_y = w.feet.y;
            return {};
        }
    }
    if (path != nullptr && !path->empty()) {
        drop_way(w);
        w.follow.set_path(*path);
        w.given = true;
        w.cut_off = false;
        w.left_from = w.follow.remaining(w.feet);
        w.phase = Phase::walking;
    } else {
        seek(w);
    }
    return {};
}

void WalkerState::drop(world::EntityId id) {
    const auto it = m_walkers.find(id);
    if (it == m_walkers.end()) return;
    if (it->second.character != sim::k_no_character && m_physics.world().contains_character(it->second.character)) {
        m_physics.world().remove_character(it->second.character);
    }
    if (it->second.search != 0) m_nav.cancel(it->second.search);
    if (it->second.next_search != 0) m_nav.cancel(it->second.next_search);
    m_walkers.erase(it);
    if (m_poses.erase(id) != 0) m_redraw.push_back(id);
}

bool WalkerState::stop(world::EntityId id) {
    if (!m_walkers.contains(id)) return false;
    drop(id);
    return true;
}

void WalkerState::clear() {
    m_waiting_turns = 0;
    m_over.clear();
    std::vector<world::EntityId> ids;
    ids.reserve(m_walkers.size());
    for (const auto& [id, w] : m_walkers) ids.push_back(id);
    for (const world::EntityId id : ids) drop(id);
    while (!m_held.empty()) (void)let_go(m_held.back());
}

const WalkerState::Walker* WalkerState::find(world::EntityId id) const {
    const auto it = m_walkers.find(id);
    return it != m_walkers.end() ? &it->second : nullptr;
}

WalkerState::Underfoot WalkerState::underfoot(Walker& w) const {
    const nav::NavMap& map = m_nav.map();
    const double step = static_cast<double>(map.settings().step_height);
    const nav::NavMap::Sample here = map.at(w.feet.x, w.feet.z, w.feet.y);
    // (Within a step, and the slope there may be to the sample's middle: the floor it is on.)
    const bool on_map = here.built && std::fabs(static_cast<double>(here.height) - w.feet.y) < step + 0.36;
    // (On open ground, as most are, it is known once each stride or so that there is no drop near.)
    if (!w.striding && (w.level_look == 0 || m_looks - w.level_look > k_level_looks || nav::flat_length(w.feet.x - w.level_at.x, w.feet.z - w.level_at.z) > k_level_metres)) {
        w.level_at = w.feet;
        w.level_look = m_looks;
        w.level = on_map && Underfoot::level_round(map, w.feet);
    }
    Underfoot ground(m_physics.world(), map, step * static_cast<double>(std::max(w.size, 1.0f)), on_map, on_map && w.level ? &w.level_at : nullptr);
    ground.girth = w.radius();
    ground.tall = static_cast<double>(w.height * w.size);
    // Shoved to the very lip of a bank, its middle is over the sample of the ground below, or of the bank's face
    // (no height: not to be stood on), and the map knows of no drop from there: it went over. Its own floor is the map's a sample away (a crate in a yard is not: one
    // steps off that as before).
    if (!on_map && !w.striding && here.built && !(static_cast<double>(here.height) >= w.feet.y - (step + 0.36))) {
        // (All eight round it: over a bank's corner its floor is the one cornerwise. Walked on or not: a post by the lip.)
        for (int k = 0; k < 9 && !ground.over_lip; ++k) {
            if (k == 4) continue;
            const nav::NavMap::Sample by = map.at(w.feet.x + (k % 3 - 1) * nav::k_nav_spacing, w.feet.z + (k / 3 - 1) * nav::k_nav_spacing, w.feet.y);
            ground.over_lip = by.built && std::fabs(static_cast<double>(by.height) - w.feet.y) < step + 0.36;
        }
    }
    ground.pressed = ground.level == nullptr && !w.striding && pressed(w);
    // (Two who meet on a narrow way, each keeping that far from its edges, would never pass.)
    ground.wary = Underfoot::k_wary / (1.0 + std::min(w.squeeze, 5u));
    return ground;
}

// Whether others are so close by that they may shove it (less than a metre between them).
bool WalkerState::pressed(const Walker& w) const {
    constexpr double k_arms = 1.0;
    const auto close = [&](const DVec3& at, float radius) {
        return std::fabs(at.y - w.feet.y) < static_cast<double>(w.height * w.size) &&
               nav::flat_length(at.x - w.feet.x, at.z - w.feet.z) < static_cast<double>(w.radius() + radius) + k_arms;
    };
    const world::CellCoord c = square_of(w.feet);
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const auto in = m_grid.find({c.x + dx, c.z + dz});
            if (in == m_grid.end()) continue;
            for (const world::EntityId other : in->second) {
                const Walker& o = m_walkers.at(other);
                if (&o != &w && close(o.feet, o.radius())) return true;
            }
        }
    }
    for (const nav::Neighbour& o : others) {
        if (close(o.position, o.radius)) return true;
    }
    for (const Big& big : m_big) {
        if (&m_walkers.at(big.id) != &w && close(big.as.position, big.as.radius)) return true;
    }
    return false;
}

void WalkerState::before_step(const world::Scene& scene, double seconds) {
    if (m_walkers.empty() && m_held.empty()) return;
    if (!m_physics.simulating() || scene.identity() != m_scene || m_physics.runs() != m_run) {
        clear();
        m_scene = scene.identity();
        return;
    }
    sim::PhysicsWorld& world = m_physics.world();
    // Simulated time since the last look (a long frame drops steps: not walked, not stuck).
    const u64 steps = world.stats().steps;
    const double simulated = std::min(static_cast<double>(steps - std::min(m_steps, steps)) * sim::PhysicsWorld::k_step_seconds,
                                      0.1); // (at most a frame's worth: the first look after a while counts no more)
    m_since_slip += simulated;
    m_steps = steps;
    (void)seconds;
    // Gone (removed, given a body, hidden): let go. A character lost (the
    // physics made again): made again where it was.
    std::vector<world::EntityId> gone;
    m_refit.clear();
    for (auto& [id, w] : m_walkers) {
        const world::Entity* e = scene.find(id);
        if (e == nullptr || e->body != world::BodyKind::none || !e->visible) {
            gone.push_back(id);
            continue;
        }
        w.scale = e->transform.scale; // (a scale changed meanwhile drawn too)
        // At the size it now is: its character made again a fiftieth at a time, or none (striding).
        w.size = size_of ? size_number(size_of(id)) : 1.0f;
        const bool wide = w.radius() > k_stride_radius;
        const bool lost = !w.striding && !world.contains_character(w.character);
        const float off = std::fabs(w.size - w.made_size) / std::min(w.size, w.made_size);
        if (lost || wide != w.striding) {
            if (!fit(w)) gone.push_back(id);
        } else if (!wide && off > k_refit) {
            m_refit.push_back({id, off});
        }
    }
    // (Many grown at once: a few a step, those furthest from their size first; the rest are a
    // little behind theirs meanwhile.)
    if (m_refit.size() > fits_per_step) {
        std::nth_element(m_refit.begin(), m_refit.begin() + static_cast<std::ptrdiff_t>(fits_per_step), m_refit.end(),
                         [](const Refit& a, const Refit& b) { return a.off != b.off ? a.off > b.off : a.id < b.id; });
        m_refit.resize(fits_per_step);
    }
    for (const Refit& r : m_refit) {
        if (!fit(m_walkers.at(r.id))) gone.push_back(r.id);
    }
    for (const world::EntityId id : gone) drop(id);
    // Where each stands now, by square, for the others to keep clear of
    // (the squares' lists kept for the next step; emptied ones dropped now and then).
    if (m_grid.size() > 4 * m_walkers.size() + 64) m_grid.clear();
    for (auto& [square, ids] : m_grid) ids.clear();
    m_big.clear();
    for (auto& [id, w] : m_walkers) {
        if (!w.striding) {
            if (const auto s = world.character_state(w.character)) w.feet = s->position;
        }
        mind_fall(scene, w);
        // (One wider than a square is found by all, not by the squares round them.)
        if (w.radius() > 0.5f * static_cast<float>(k_grid)) {
            m_big.push_back({id, {w.feet, w.velocity, w.radius(), false}});
        } else {
            m_grid[square_of(w.feet)].push_back(id);
        }
    }
    // Those come to rest, by where they were sent; those sent to one spot (as most of a crowd) counted once.
    m_there.clear();
    double resting = 0.0;
    for (const auto& [id, w] : m_walkers) {
        if (w.phase != Phase::arrived && w.phase != Phase::failed) continue;
        const There t{w.target, w.feet.y, std::max(w.size, 1.0f), nav::room_of(w.radius())};
        resting += t.room;
        const auto first = m_there.end() - static_cast<std::ptrdiff_t>(std::min(m_there.size(), k_same_spot));
        const auto same = std::find_if(first, m_there.end(), [&t](const There& o) {
            return o.target.x == t.target.x && o.target.z == t.target.z && o.size == t.size && std::fabs(o.at_height - t.at_height) < 0.25;
        });
        if (same != m_there.end()) {
            same->room += t.room;
        } else {
            m_there.push_back(t);
        }
    }
    // The links someone is over as the step begins (one at a time on those not `together`).
    m_over.clear();
    m_waiting_turns = 0;
    ++m_looks;
    for (auto& [id, w] : m_walkers) {
        if (w.crossing) over(w.crossing->link_from, w.crossing->link_to, true)->crossed = true;
        // (A wait it did not go on with at the last look is over: pushed off the link's start, stopped, failed.)
        if (w.waited_at + 1 != m_looks) {
            w.link_wait = 0.0;
            w.turn_wait = 0.0;
        }
        if (w.phase == Phase::walking && !w.striding && !w.rest_links.empty() && w.rest_links.front() < scene.nav_links.size()) {
            const world::NavLink& l = scene.nav_links[w.rest_links.front()];
            if (!l.together) {
                Over* o = over(l.from, l.to, true);
                o->waited = std::max(o->waited, w.turn_wait);
            }
        }
    }
    m_held_up.clear();
    for (const auto& [id, w] : m_walkers) {
        if (w.phase != Phase::walking || w.squeeze == 0 || w.striding || w.crossing || w.lost || w.follow.corner() >= w.follow.path().size()) continue;
        const DVec3& to = w.follow.path()[w.follow.corner()];
        const Vec3 way{static_cast<float>(to.x - w.feet.x), 0.0f, static_cast<float>(to.z - w.feet.z)};
        const float l = length(way);
        if (l > 1e-3f) m_held_up.push_back({w.feet, way * (1.0f / l), w.radius(), w.height * std::max(w.size, 1.0f), w.target});
    }
    for (auto& [id, w] : m_walkers) {
        if (w.lost) continue; // (fallen out of the world: held there, see mind_fall)
        Vec3 velocity{};
        if (w.crossing) {
            // Over a link: moved along it, whatever else it was told meanwhile (it lands first).
            Walker::Crossing& c = *w.crossing;
            c.done += simulated;
            const double t = c.seconds > 0.0 ? std::min(c.done / c.seconds, 1.0) : 1.0;
            const DVec3 at = crossing_point(c, t);
            world.set_character_position(w.character, at);
            world.set_character_velocity(w.character, {});
            world.set_character_input(w.character, standing(w));
            w.feet = at;
            const double run = nav::flat_length(c.to.x - c.from.x, c.to.z - c.from.z);
            if (run > 1e-6 && c.seconds > 0.0) {
                w.velocity = {static_cast<float>((c.to.x - c.from.x) / c.seconds), 0.0f, static_cast<float>((c.to.z - c.from.z) / c.seconds)};
                w.yaw = std::atan2(w.velocity.x, w.velocity.z);
            }
            // (Not stuck meanwhile: what is left of its way is counted from where it lands.)
            w.stuck_for = 0.0;
            w.expected = 0.0;
            w.stuck_from = w.feet;
            if (t >= 1.0) {
                // Landed: on along the rest of its way (if it was not given another meanwhile).
                std::vector<DVec3> rest = std::move(c.rest);
                std::vector<u32> rest_links = std::move(c.rest_links);
                w.landed = c.to;
                w.crossing.reset();
                ++m_crossed;
                if (!rest.empty() && w.phase == Phase::walking) {
                    rest_links[0] = nav::k_no_link;
                    w.follow.set_path(std::move(rest));
                    take_links(scene, rest_links, w);
                }
                if (w.phase == Phase::walking) w.left_from = w.follow.remaining(w.feet);
            }
            continue;
        }
        if (w.fell > 0) w.back_for = std::min(w.back_for + seconds, k_back_seconds);
        // (It said that no way leads down, and what it stands on moves now, or has brought it there: a lift.)
        // (Or it was shoved down onto a lower roof: there may be stairs from that.)
        if (w.phase == Phase::failed && w.cut_off && (!stands_apart(w, w.cut_from, w.target) || sought_elsewhere(w))) {
            const std::optional<sim::CharacterState> c = m_physics.world().character_state(w.character);
            if (c && c->on_ground) {
                w.cut_off = false;
                w.crowd_anew();
                w.reason.clear();
                w.searches = 1;
                seek(w);
            }
        }
        if (w.phase == Phase::searching && w.seek_in > 0.0) {
            w.seek_in -= seconds;
            if (w.seek_in <= 0.0) seek(w);
        } else if (w.phase == Phase::searching && (w.search == 0 || m_nav.settled(w.search) || m_nav.search(w.search) == nullptr)) {
            const nav::PathSearch* s = m_nav.search(w.search);
            if (s == nullptr) {
                w.phase = Phase::failed;
                w.reason = "its search went";
            } else if (s->state() == nav::SearchState::found) {
                const double begins = s->path().empty() ? w.feet.y : s->path().front().y;
                if (stands_apart(w, begins, w.target) && sought_elsewhere(w)) {
                    m_nav.cancel(w.search);
                    seek(w); // (it has landed meanwhile: from here)
                    continue;
                }
                // (Every other time it was stuck: by the middle of the ground it stands on, off the door's jamb it
                // was caught on.)
                w.follow.set_path(s->path(), w.searches % 2 == 0 && !w.striding);
                w.cut_from = begins;
                w.cut_off = stands_apart(w, w.cut_from, w.target);
                w.cut_unsure = !w.cut_off;
                w.edge_for = w.told_for = 0.0;
                w.given = w.asked = false;
                take_links(scene, s->path_links(), w);
                w.phase = Phase::walking;
                w.stuck_for = 0.0;
                w.expected = 0.0;
                w.left_from = w.follow.remaining(w.feet);
                w.stuck_from = w.feet;
                m_nav.cancel(w.search);
                w.search = 0;
            } else if (s->state() == nav::SearchState::failed) {
                if (w.falls > 0 && w.back_for < k_back_seconds) {
                    w.seek_in = 1.0;
                } else if (w.asked || (w.given && !w.striding && std::fabs(w.target.y - w.feet.y) > k_storey * static_cast<double>(std::max(w.size, 1.0f)) && floor_at_target(w))) {
                    // (Or held up on the way it was given, and no way up there on the map either.)
                    w.asked = w.given = false;
                    come_to_rest(w);
                } else {
                    w.phase = Phase::failed;
                    w.reason = s->reason();
                }
                m_nav.cancel(w.search);
                w.search = 0;
            }
        }
        // Headed somewhere else as it walks (head_for): the new way taken once found, from where
        // it now is; none found: it keeps the one it has.
        if (w.next_search != 0 && (m_nav.settled(w.next_search) || m_nav.search(w.next_search) == nullptr)) {
            const nav::PathSearch* s = m_nav.search(w.next_search);
            const bool found = s != nullptr && s->state() == nav::SearchState::found;
            if (found && w.striding) {
                // (It strides now: straight there.)
                w.target = w.next_target;
                seek(w);
            } else if (found) {
                // (Arrived meanwhile where it was going before: it walks on. Stuck meanwhile and looking for the
                // old way again: this one instead.)
                if (w.search != 0) m_nav.cancel(w.search);
                w.search = 0;
                const bool walking = w.phase == Phase::walking;
                const double walked = walking ? w.left_from - w.follow.remaining(w.feet) : 0.0;
                std::vector<DVec3> path = s->path();
                w.cut_from = path.empty() ? w.feet.y : path.front().y;
                w.sought_y = w.next_sought_y;
                w.cut_off = stands_apart(w, w.cut_from, w.next_target) && !sought_elsewhere(w);
                if (!path.empty()) path.front() = w.feet;
                w.follow.set_path(std::move(path));
                w.given = false;
                take_links(scene, s->path_links(), w);
                w.target = w.next_target;
                w.near_end_for = 0.0;
                w.crowd_anew();
                w.cut_unsure = w.next_in_air && !w.cut_off; // (not: climbing stairs meanwhile)
                w.left_from = w.follow.remaining(w.feet) + walked;
                if (!walking) {
                    w.phase = Phase::walking;
                    w.reason.clear();
                    w.stuck_for = 0.0;
                    w.expected = 0.0;
                    w.stuck_from = w.feet;
                    w.searches = 1;
                }
            } else if (!found) {
                ++w.missed;
            }
            if (s != nullptr) m_nav.cancel(w.next_search);
            w.next_search = 0;
        }
        if (w.phase == Phase::walking) {
            if (w.cut_unsure) {
                const std::optional<sim::CharacterState> c = world.character_state(w.character);
                if (w.striding || (c && c->on_ground)) {
                    w.cut_unsure = false;
                    w.cut_off = stands_apart(w, w.cut_from, w.target);
                    if (w.cut_off && sought_elsewhere(w)) {
                        // (Landed on a roof there may well be stairs from: its way is looked for from here.)
                        w.cut_off = false;
                        drop_way(w);
                        w.follow.clear();
                        seek(w);
                        w.velocity = {};
                        world.set_character_input(w.character, standing(w));
                        continue;
                    }
                }
            } else if (w.cut_off && std::fabs(w.cut_from - w.feet.y) <= k_storey * static_cast<double>(std::max(w.size, 1.0f))) {
                w.cut_off = false; // (down there after all, pushed over the edge)
            }
            // Others near: its own square first, then those around (the
            // follower keeps the nearest few), and the player.
            m_near.clear();
            const world::CellCoord c = square_of(w.feet);
            constexpr usize k_most = 8 * nav::PathFollower::k_max_neighbours;
            // (The wide ones first: a crowd round it does not hide a giant beside it.)
            nav::FollowSettings as = sized(w);
            const bool to_link = !w.rest.empty() && !w.striding;
            if (to_link) {
                // (Its path now ends where a link is taken: no slowing to a stop there, no packing behind
                // one who waits, and near enough is the link's start as a corner's is.)
                as.pack = 0.0f;
                as.slow = 0.0f;
                as.arrive = std::max(as.arrive, as.corner);
            }
            // (Held up hereabouts: it keeps less room to the others each time, and squeezes by.)
            as.avoid /= static_cast<float>(1u + std::min(w.squeeze, 5u));
            // (Where there are floors over one another: half a storey.)
            if (m_nav.map().floors_at(nav::NavMap::sample_of(w.feet.x), nav::NavMap::sample_of(w.feet.z)) != 0) as.storey = 1.5f * std::max(w.size, 1.0f);
            if (w.squeeze > 0 && nav::flat_length(w.feet.x - w.squeezed_at.x, w.feet.z - w.squeezed_at.z) > k_squeezed_metres * static_cast<double>(std::max(w.size, 1.0f))) {
                w.squeeze = 0;
                w.slipped = false;
            }
            // How far out the crowd at its end stands, by those who have come to rest there. With some there,
            // those who came to rest at a spot as near as twice that are of it: two crowds side by side are one
            // to walk round.
            const double storey = static_cast<double>(w.height * std::max(w.size, 1.0f)); // (one farther up or down is on another floor)
            double beside_it = 0.0;
            // (Farther from its end than all who have come to rest anywhere would take up there: none of its concern yet.)
            const double crowd_reach = 3.0 * nav::gather_radius(resting, as.radius, as.speed, w.rounded_for) + 4.0 * static_cast<double>(as.radius + as.avoid) + 2.0 * k_grid;
            if (!to_link) as.gather = static_cast<float>(nav::gather_radius(0.0, as.radius, as.speed, w.rounded_for));
            if (!to_link && !m_there.empty() && nav::flat_length(w.feet.x - w.target.x, w.feet.z - w.target.z) < crowd_reach) {
                const double end_height = w.follow.empty() ? w.feet.y : w.follow.path().back().y;
                // (The map has one floor a place, which may be another than the one it walks on.)
                const auto on_its_floor = [&](double y) {
                    return std::fabs(y - end_height) < storey || std::fabs(y - w.target.y) < storey || std::fabs(y - w.feet.y) < storey;
                };
                const auto room_within = [&](double metres) {
                    double room = 0.0;
                    for (const There& t : m_there) {
                        const double apart = std::max(k_pack_apart * static_cast<double>(std::max(w.size, t.size)), metres);
                        const double dx = t.target.x - w.target.x, dz = t.target.z - w.target.z;
                        if (dx * dx + dz * dz <= apart * apart && on_its_floor(t.at_height)) room += t.room;
                    }
                    return room;
                };
                double room = room_within(0.0);
                if (room > 0.0) {
                    beside_it = 2.0 * nav::gather_radius(room, as.radius, as.speed, 0.0);
                    room = room_within(beside_it);
                }
                as.gather = static_cast<float>(nav::gather_radius(room, as.radius, as.speed, w.rounded_for));
            }
            as.look = (m_looks + id) % k_place_looks == 0;
            // One standing in the way ends a walk near its end only if it is of the same crowd: sent to the
            // same spot, or near it, and come to rest there. One in line at a link (walking still), or
            // standing where it was sent somewhere else, is walked round and on.
            // (One of them still walking is of the crowd too: no two make for one place beside those standing.)
            const auto passed = [&w, beside_it, storey](const Walker& o) {
                const bool rests = o.phase == Phase::arrived || o.phase == Phase::failed;
                const double apart = std::max(k_pack_apart * static_cast<double>(std::max({w.size, o.size, 1.0f})), rests ? beside_it : 0.0);
                // (Nor one that only stands for now, its own way still looked for or blocked: it has not come
                // as near as it can.)
                const bool there = rests || (o.phase == Phase::walking && length(o.velocity) > 0.1f);
                // (Nor one sent to another floor, right over there or under it.)
                return !there || nav::flat_length(o.target.x - w.target.x, o.target.z - w.target.z) > apart || std::fabs(o.target.y - w.target.y) > storey;
            };
            // Right behind one in the line for the link its own way takes next.
            bool behind = false;
            // Against another who is on its way too.
            bool jam = false;
            // Right behind one who has said that no way leads down (Walker::cut_off): nor can it.
            bool behind_told = false, by_told = false; // (by_told: beside one, or a little behind)
            const auto lines = [&](const Walker& o) {
                if (w.cut_off && o.cut_off && o.phase == Phase::failed && !behind_told && !w.follow.empty()) {
                    const DVec3& end = w.follow.path().back();
                    const double ex = end.x - w.feet.x, ez = end.z - w.feet.z, x = o.feet.x - w.feet.x, z = o.feet.z - w.feet.z;
                    const double off = nav::flat_length(x, z), size = static_cast<double>(std::max(w.size, 1.0f)), gap = off - static_cast<double>(o.radius() + w.radius());
                    behind_told = gap < k_behind_told * size && x * ex + z * ez > 0.5 * off * nav::flat_length(ex, ez);
                    by_told = by_told || gap < k_by_told * size;
                }
                if (!o.crossing && (o.phase == Phase::walking || o.phase == Phase::searching)) {
                    const double touching = static_cast<double>(o.radius() + 1.5f * w.radius());
                    jam = jam || nav::flat_length(o.feet.x - w.feet.x, o.feet.z - w.feet.z) < touching;
                }
                if (!to_link || o.lined_at + 1 < m_looks || o.rest_links.empty() || o.rest_links.front() != w.rest_links.front()) return;
                const double touching = static_cast<double>(o.radius() + w.radius()) + 1.0;
                behind = behind || nav::flat_length(o.feet.x - w.feet.x, o.feet.z - w.feet.z) < touching;
            };
            // (It keeps clear of none it goes through: sim::CharacterInput::slips has the same rule.)
            const auto through = [&](const Walker& o) {
                return w.slips && lets_by(o) && std::max(o.radius(), w.radius()) <= 2.0f * std::min(o.radius(), w.radius());
            };
            // (On another floor, over it or under it: nothing to it.)
            for (const Big& big : m_big) {
                if (m_near.size() >= k_most) break;
                if (big.id == id) continue;
                nav::Neighbour o = big.as;
                if (w.striding && o.radius < k_step_over * w.radius()) continue;
                const double reach = static_cast<double>(o.radius + as.radius + as.avoid) + k_grid;
                const double dx = o.position.x - w.feet.x, dz = o.position.z - w.feet.z;
                if (dx * dx + dz * dz >= reach * reach) continue;
                if (std::fabs(o.position.y - w.feet.y) > std::max(storey, static_cast<double>(m_walkers.at(big.id).height * m_walkers.at(big.id).size))) continue;
                if (through(m_walkers.at(big.id))) continue;
                o.in_line = passed(m_walkers.at(big.id));
                lines(m_walkers.at(big.id));
                m_near.push_back(o);
            }
            for (int ring = 0; ring < 10 && m_near.size() < k_most; ++ring) {
                const i32 dx = ring == 0 ? 0 : (ring - 1) % 3 - 1, dz = ring == 0 ? 0 : (ring - 1) / 3 - 1;
                if (ring > 0 && dx == 0 && dz == 0) continue;
                const auto in = m_grid.find({c.x + dx, c.z + dz});
                if (in == m_grid.end()) continue;
                for (const world::EntityId other : in->second) {
                    if (m_near.size() >= k_most) break;
                    if (other == id) continue;
                    const Walker& o = m_walkers.at(other);
                    if (w.striding && o.radius() < k_step_over * w.radius()) continue; // stepped over
                    if (std::fabs(o.feet.y - w.feet.y) > std::max(storey, static_cast<double>(o.height * o.size))) continue;
                    lines(o);
                    if (through(o)) continue;
                    m_near.push_back({o.feet, o.velocity, o.radius(), passed(o)});
                }
            }
            for (const nav::Neighbour& o : others) {
                if (!w.striding || o.radius >= k_step_over * w.radius()) m_near.push_back(o);
            }
            const Underfoot ground = underfoot(w);
            const nav::Steering st = w.follow.steer(w.feet, m_near, as, w.striding ? nullptr : &ground);
            // Sent down off a roof no way leads from, it goes no farther than the edge, or than those who stand there and
            // have said so: a crowd pressing on behind them would push them over it.
            if (w.cut_off && !to_link && !w.follow.empty()) {
                const DVec3& end = w.follow.path().back();
                const double ex = end.x - w.feet.x, ez = end.z - w.feet.z, way = nav::flat_length(ex, ez), by = static_cast<double>(w.radius()) + Underfoot::k_wary;
                const bool kept = way > 1e-6 && length(st.velocity) < 0.3f * as.speed && ground.falls_away(w.feet, {w.feet.x + ex / way * by, w.feet.y, w.feet.z + ez / way * by}, 0.0);
                w.edge_for = kept ? w.edge_for + simulated : 0.0;
                // (Nor does it look for a way through them for long, to and fro in a gap between them.)
                const double left = w.follow.remaining(w.feet);
                if (w.told_for == 0.0 || left < w.told_left - k_told_metres * static_cast<double>(std::max(w.size, 1.0f))) {
                    w.told_for = by_told ? simulated : 0.0;
                    w.told_left = left;
                } else if (by_told) {
                    w.told_for += simulated;
                }
                if (behind_told || w.edge_for > k_edge_seconds || w.told_for > k_told_seconds) {
                    w.cut_off = stands_apart(w, w.cut_from, w.target); // (a lift begins to move)
                    w.edge_for = w.told_for = 0.0;
                    if (w.cut_off && sought_elsewhere(w)) {
                        w.cut_off = false; // (on a lower roof by now, or up its slope: asked from here first)
                        drop_way(w);
                        w.follow.clear();
                        seek(w);
                        w.velocity = {};
                        world.set_character_input(w.character, standing(w));
                        continue;
                    }
                    if (w.cut_off) {
                        come_to_rest(w);
                        if (w.phase == Phase::arrived) {
                            w.phase = Phase::failed;
                            w.reason = "stuck";
                        }
                        if (w.phase == Phase::failed) {
                            w.velocity = {};
                            world.set_character_input(w.character, standing(w));
                            continue;
                        }
                    }
                }
            }
            // At the start of the link its way takes next: it crosses (from where it stands, within a
            // corner's reach of the link's start).
            if (to_link) {
                w.near_end_for = 0.0;
                // (Near enough: within a stride of the link's start. A crowd does not have to squeeze
                // onto one spot to take it.)
                const DVec3& start = w.follow.path().back();
                const double off = nav::flat_length(w.feet.x - start.x, w.feet.z - start.z);
                if (st.arrived || off <= k_link_reach * static_cast<double>(std::max(w.size, 1.0f))) {
                    // The link its way was found over may be gone since (taken away, switched off, moved,
                    // another in its place in the list): then it does not leap into the air where the link
                    // was. Its way is looked for again from here.
                    const u32 index = w.rest_links.front();
                    bool stands = index < scene.nav_links.size() && scene.nav_links[index].enabled;
                    if (stands) {
                        const world::NavLink& link = scene.nav_links[index];
                        const DVec3& land = w.rest.front();
                        const auto near = [](const DVec3& a, const DVec3& b) {
                            return nav::flat_length(a.x - b.x, a.z - b.z) < 0.5 && std::fabs(a.y - b.y) < 2.0;
                        };
                        stands = (near(link.from, start) && near(link.to, land)) || (link.both_ways && near(link.to, start) && near(link.from, land));
                    }
                    if (!stands) {
                        if (w.searches >= k_max_searches) {
                            w.phase = Phase::failed;
                            w.reason = "no way";
                        } else {
                            ++w.searches;
                            drop_way(w);
                            w.follow.clear();
                            seek(w);
                        }
                        w.velocity = {};
                        world.set_character_input(w.character, standing(w));
                        continue;
                    }
                    Walker::Crossing hop;
                    hop.from = w.feet;
                    hop.to = w.rest.front();
                    // Someone walking where it would land: it waits its turn (a few seconds at most). One
                    // who stands there is not waited for: landed beside, and pushed apart as any two are.
                    bool taken = false;
                    for (const nav::Neighbour& o : m_near) {
                        const double reach = static_cast<double>(o.radius + as.radius);
                        const double dx = o.position.x - hop.to.x, dz = o.position.z - hop.to.z;
                        taken = taken || (nav::flat_length(o.velocity.x, o.velocity.z) > 0.1f && dx * dx + dz * dz < reach * reach &&
                                          std::fabs(o.position.y - hop.to.y) < 2.0 * static_cast<double>(w.height * w.size));
                    }
                    if (taken && w.link_wait < k_link_wait_seconds) {
                        w.link_wait += simulated;
                        w.waited_at = m_looks;
                        w.velocity = {};
                        world.set_character_input(w.character, standing(w));
                        continue;
                    }
                    w.link_wait = 0.0;
                    hop.link = w.rest_links.front();
                    hop.link_from = scene.nav_links[hop.link].from;
                    hop.link_to = scene.nav_links[hop.link].to;
                    // Another over this link (either way): it waits its turn, however long (a crossing ends).
                    // The turn is the one's who has waited longest (none is passed over for ever).
                    if (!scene.nav_links[hop.link].together) {
                        Over* o = over(hop.link_from, hop.link_to, true);
                        if (o->crossed || o->waited > w.turn_wait + 1e-9) {
                            w.turn_wait += simulated;
                            w.waited_at = m_looks;
                            w.lined_at = m_looks;
                            ++m_waiting_turns;
                            w.velocity = {};
                            world.set_character_input(w.character, standing(w));
                            continue;
                        }
                        o->crossed = true;
                    }
                    w.turn_wait = 0.0;
                    hop.kind = hop.link < scene.nav_links.size() ? scene.nav_links[hop.link].kind : world::NavLinkKind::jump;
                    const double run = nav::flat_length(hop.to.x - hop.from.x, hop.to.z - hop.from.z);
                    const double rise = hop.to.y - hop.from.y;
                    // (A drop taken upwards, a link both ways: climbed.)
                    if (hop.kind == world::NavLinkKind::drop && rise > 0.0) hop.kind = world::NavLinkKind::climb;
                    const double pace = std::max(static_cast<double>(as.speed), 0.2);
                    if (hop.kind == world::NavLinkKind::climb) {
                        hop.seconds = (run + std::fabs(rise)) / (k_climb_pace * pace);
                    } else if (hop.kind == world::NavLinkKind::drop) {
                        hop.seconds = std::max(run / pace, std::sqrt(2.0 * std::max(-rise, 0.0) / 9.81));
                    } else {
                        hop.arc = static_cast<float>(std::clamp(0.25 * run, 0.3, 2.5));
                        hop.seconds = std::max(run / pace, 2.0 * std::sqrt(2.0 * static_cast<double>(hop.arc) / 9.81));
                    }
                    hop.seconds = std::clamp(hop.seconds, 0.2, 30.0);
                    hop.rest = std::move(w.rest);
                    hop.rest_links = std::move(w.rest_links);
                    w.rest.clear();
                    w.rest_links.clear();
                    w.crossing = std::move(hop);
                    w.velocity = {};
                    world.set_character_input(w.character, standing(w));
                    continue;
                }
            }
            // Circling a crowded end (nothing holds it, nothing lets it in): there, after a while. (Not one pushing at a wall.)
            const bool crowded = (st.beside || st.rounding) && !to_link;
            if (st.rounding) w.rounded_for += simulated;
            bool held_off = false, again = false;
            const double to_end = nav::flat_length(w.feet.x - w.target.x, w.feet.z - w.target.z);
            // (Once begun it runs on whether it is crowded at every step or not: which others it sees changes
            // as it crosses from one square of theirs to the next.)
            if (w.crowded_for == 0.0) {
                if (crowded) {
                    w.crowded_from = w.feet;
                    w.crowded_for = simulated;
                }
            } else if ((w.crowded_for += simulated) >= k_crowded_seconds) {
                // It does not get on (a wall in the way round, or where the place would be): the other way
                // round, once; then its way is looked for again (shoved past a doorway, the wall is between
                // them), and last, or where the crowd's edge would be anyhow, it has come as near as it can.
                const double got = nav::flat_length(w.feet.x - w.crowded_from.x, w.feet.z - w.crowded_from.z);
                if (got < std::min(0.1 * k_crowded_seconds * static_cast<double>(as.speed), static_cast<double>(as.radius))) {
                    if (st.rounding && !w.turned) {
                        w.turned = true;
                        w.follow.turn_round();
                    } else if ((to_end > static_cast<double>(as.gather + 2.0f * as.radius) || ground.in_the_way(w.feet, {w.target.x, w.feet.y, w.target.z})) && w.sought < k_max_searches && !w.striding) {
                        ++w.sought;
                        w.turned = false;
                        again = true;
                    } else if (st.on_lip && w.sought < k_max_searches) {
                        ++w.sought; // (not on the lip of a ledge: it has a while yet to step in)
                    } else {
                        held_off = true;
                    }
                }
                w.crowded_for = 0.0;
            }
            // Those of its crowd, or anyone on its spot, are what may keep it from there, or something loose put there (a
            // crate): not one who stands in a doorway on the way, nor a wall it was shoved along (it gets by those, or looks
            // for its way again).
            const auto kept_off = [&] {
                if (w.follow.remaining(w.feet) < k_by_end * static_cast<double>(std::max(w.size, 1.0f))) return true;
                if (w.follow.corner() + 1 < w.follow.path().size()) return false; // (a doorway between yet, say)
                bool stands = false;
                for (const nav::Neighbour& o : m_near) {
                    const double off = nav::flat_length(o.position.x - w.target.x, o.position.z - w.target.z);
                    // (Of those of its crowd the ones round its spot: one farther out, by the door, is got past.)
                    const double round = static_cast<double>(o.radius + as.radius) + (o.in_line ? 0.3 : static_cast<double>(std::max(as.gather, 0.3f)));
                    stands = stands || (!(length(o.velocity) > 0.1f) && off < round);
                }
                return (stands && !ground.wall_between(w.feet, {w.target.x, w.feet.y, w.target.z})) || ground.loose_at(w.target, w.feet, static_cast<double>(as.radius));
            };
            const double end_y = w.follow.empty() ? w.target.y : w.follow.path().back().y;
            const bool near_end = !w.shoving && w.follow.remaining(w.feet) < 3.0 * static_cast<double>(std::max(w.size, 1.0f)) &&
                                  !(as.storey > 0.0f && std::fabs(w.feet.y - end_y) > static_cast<double>(as.storey)) && // (nor a floor over it)
                                  kept_off();
            w.near_end_for = near_end && !crowded ? w.near_end_for + simulated : 0.0;
            // (The bigger, the longer it takes over as many of its strides: its pace grows as the root of its size.)
            if (st.arrived || held_off || w.near_end_for > k_near_end_seconds * std::sqrt(static_cast<double>(std::max(w.size, 1.0f)))) {
                come_to_rest(w);
            } else if (again) {
                w.crowded_for = 0.0;
                drop_way(w);
                w.follow.clear();
                seek(w);
            } else {
                velocity = st.velocity;
                // Stuck (a door shut, a crowd): the way looked for again.
                // (By how much less of its path is left, not how far it is from
                // where it was: a way that turns back on itself is walked, not
                // stuck, and one shuffling on the spot is.)
                // (Waiting for ground that is on its way is not being stuck; past the world's edge is.)
                if (w.striding && w.waiting && m_physics.bodies().ground_waiting(scene.terrain, w.feet)) {
                    w.stuck_for = 0.0;
                    w.expected = 0.0;
                    w.left_from = w.follow.remaining(w.feet);
                } else if (to_link && in_line_for(scene, w) &&
                           (behind || w.follow.remaining(w.feet) < k_queue_metres * static_cast<double>(std::max(w.size, 1.0f)))) {
                    // (In line for a link someone is over: near its start, or right behind one who is in
                    // the line, however long the line is and whichever way it trails. It moves as each
                    // lands. One kept back by something else is stuck as any.)
                    w.lined_at = m_looks;
                    w.stuck_for = 0.0;
                    w.expected = 0.0;
                    w.left_from = w.follow.remaining(w.feet);
                } else {
                    // (Queueing for a link, near its start: slow going is its turn coming, not being stuck.
                    // Its test runs k_queue_patience times as long, for that much less ground.)
                    const double queue = k_queue_metres * static_cast<double>(std::max(w.size, 1.0f));
                    if (w.landed && nav::flat_length(w.feet.x - w.landed->x, w.feet.z - w.landed->z) > queue) w.landed.reset();
                    const bool queueing = (to_link && w.follow.remaining(w.feet) < queue) || w.landed;
                    const double patience = queueing ? 1.0 / k_queue_patience : w.shoving ? 1.0 / k_shove_patience : 1.0;
                    w.stuck_for += simulated * patience;
                    // (Pushed to a standstill between others is being stuck too.)
                    w.expected += std::max(static_cast<double>(nav::flat_length(velocity.x, velocity.z)), 0.3 * static_cast<double>(as.speed)) * simulated * patience;
                }
                // (Near its end and kept from it by one standing there: the near-end rule ends the walk, not
                // a way looked for again four times and given up.)
                if (((near_end && !w.striding) || crowded) && !to_link) {
                    w.stuck_for = 0.0;
                    w.expected = 0.0;
                    w.left_from = w.follow.remaining(w.feet);
                }
                w.jammed = w.jammed || jam;
                if (w.stuck_for >= k_stuck_seconds) {
                    const double left = w.follow.remaining(w.feet);
                    const double moved = w.left_from - left;
                    const double expected = w.expected;
                    w.stuck_for = 0.0;
                    w.expected = 0.0;
                    w.left_from = left;
                    w.stuck_from = w.feet;
                    if (expected > 0.1 && moved < k_stuck_share * expected) {
                        ++w.squeeze;
                        w.squeezed_at = w.feet;
                        // Slow going is not no going (pressed along a wall by those it keeps clear of): nearer its
                        // end by its own width or more than at any time it was found stuck, it has not been
                        // stuck that often. (Never the same ground twice: it ends.)
                        if (w.least_left >= 0.0 && left < w.least_left - 2.0 * static_cast<double>(w.radius())) w.searches = std::min(w.searches, 1u);
                        if (w.least_left < 0.0 || left < w.least_left) w.least_left = left;
                        w.cut_off = w.cut_off && stands_apart(w, w.cut_from, w.target) && !sought_elsewhere(w); // (a lift begins to move)
                        // (People can wedge each other for good: three round a gap, each pushing on. One held
                        // up for a while slips by; if that gets it nowhere, a wall or a shut door holds it.)
                        if (w.slips) {
                            w.slipped = true;
                        } else if (w.squeeze >= k_slip_after && !w.slipped && !w.striding && !w.cut_off && room_beyond(id, w)) { // (at a roof's edge it would come out over it)
                            w.slips = true;
                            w.slip_from = w.feet;
                            w.slip_known = true;
                        }
                        // (In a jam, a door many go in by: others against it are on their way too, and it
                        // clears. Its way is looked for again, not given up, for a minute or so.)
                        // (At any time since the last look: those in a queue sway to and fro.)
                        if (w.jammed && w.jams < k_max_jams) {
                            ++w.jams;
                            --w.searches;
                        }
                        // (Sent down off a roof no way leads from, it gets no farther than its edge, or behind those who
                        // stand there.)
                        if (w.cut_off && w.squeeze >= (w.jammed ? k_edge_looks : 1)) {
                            come_to_rest(w);
                            if (w.phase == Phase::arrived) {
                                w.phase = Phase::failed;
                                w.reason = "stuck";
                            }
                            velocity = {};
                        } else
                        // (A giant striding takes the same way however often it is looked for: with others by it
                        // they may clear off it, alone it is stuck.)
                        if (w.searches >= k_max_searches || (w.striding && m_near.empty())) {
                            w.phase = Phase::failed;
                            w.reason = "stuck";
                            velocity = {};
                        } else if (w.striding) {
                            ++w.searches;
                        } else {
                            ++w.searches;
                            drop_way(w);
                            w.follow.clear();
                            seek(w);
                            velocity = {};
                        }
                    }
                    w.jammed = false;
                }
            }
        }
        // Come to rest, and shoved since (or stopped on a lip, nowhere else to go): back from a drop beside it.
        const bool rests = w.phase == Phase::arrived || w.phase == Phase::failed;
        if (rests && !w.striding && (w.on_lip || nav::flat_length(w.feet.x - w.rested_at.x, w.feet.z - w.rested_at.z) > k_rest_moved)) {
            w.rested_at = w.feet;
            w.on_lip = false;
            const Underfoot ground = underfoot(w);
            velocity = nav::back_from_drop(w.feet, {}, w.radius(), sized(w).speed, ground, w.on_lip);
            w.on_lip = w.on_lip || length(velocity) > 0.0f; // (until it is its width from it)
        }
        if (rests && !w.striding && !w.on_lip) {
            const Vec3 aside = step_aside(w, simulated);
            if (length(aside) > 0.0f) {
                const Underfoot ground = underfoot(w);
                bool lip = false;
                velocity = nav::back_from_drop(w.feet, aside, w.radius(), sized(w).speed, ground, lip);
                w.rested_at = w.feet;
            }
        } else if (!rests) {
            w.aside.reset();
        }
        w.velocity = velocity;
        const float speed = nav::flat_length(velocity.x, velocity.z);
        if (speed > 0.05f && !rests) w.yaw = std::atan2(velocity.x, velocity.z);
        if (w.striding) { // (its feet are moved after the step: stride())
            w.slips = false;
            continue;
        }
        // (Back to its place through others only while nobody stands on it: else it would end up in them.)
        // (Counted as a try: after a few it stays where it is, as step_aside has it give up.)
        if (rests && w.aside && w.aside->slip && stood_on(id, w, w.aside->from)) {
            Walker::Aside& a = *w.aside;
            a.slip = false;
            if (++a.tries >= 5) {
                w.aside.reset();
            } else {
                a.nearest = std::numeric_limits<float>::max();
                a.kept = 0.0;
                a.wait = 2.0 * static_cast<double>(1u << a.tries);
            }
        }
        const bool back = rests && w.aside && w.aside->slip; // (on its way back to its place: step_aside)
        if (back && !w.slips) {
            w.slips = true;
            w.slip_from = w.feet;
            w.slip_known = true;
        }
        // Come to rest well inside another (it slipped in among people packed at a door that is shut, and
        // gave up there; not: one slipping by goes through it): it goes back out, once.
        if (w.slips) m_since_slip = 0.0;
        const bool inside = rests && !w.slips && !w.backed && m_since_slip < k_slip_seen_seconds && length(out_of_others(id, w, -0.6f * w.radius(), true)) > 0.0f;
        if (inside) {
            w.slips = w.backed = true;
            w.slip_out = 0.0;
        }
        bool gets_out = false;
        if (w.slips) {
            // Until it touches nobody any more (else the two would be put apart at once); done with slipping,
            // it goes out of those it is in: straight out of them for a moment, and with no room there (people
            // packed at a door that is shut) back the way it came in, to where the crowd ends. For so long at
            // most; then the physics puts them apart as far as they can be.
            const bool over = !back && (rests || w.slipped || w.squeeze == 0);
            const Vec3 out = over ? out_of_others(id, w) : Vec3{};
            if (!over) {
                w.slip_out = 0.0;
            } else if (length(out) > 0.0f && (w.slip_out += simulated) < (rests ? k_slip_back_seconds * std::sqrt(static_cast<double>(std::max(w.size, 1.0f))) : k_slip_out_seconds)) {
                Vec3 way = out;
                gets_out = rests; // (through those too who gave up beside it and hem it in)
                if (rests && w.slip_known && w.slip_out >= k_slip_out_seconds) { // (one still walking goes on with its walk)
                    // (Out of them as it goes, too: two going back the same way would stay in each other.
                    // Back where it began, it has no further way to go than out of them.)
                    const Vec3 came{static_cast<float>(w.slip_from.x - w.feet.x), 0.0f, static_cast<float>(w.slip_from.z - w.feet.z)};
                    const float left = length(came);
                    if (left < w.radius()) {
                        w.slip_known = false;
                    } else {
                        const Vec3 both = came * (1.0f / left) + out;
                        const float l = length(both);
                        if (l > 0.1f) way = both * (1.0f / l);
                    }
                }
                const Underfoot ground = underfoot(w);
                bool lip = false; // (not over a ledge beside it)
                w.velocity = velocity = nav::back_from_drop(w.feet, way * (0.5f * sized(w).speed), w.radius(), sized(w).speed, ground, lip);
                if (rests) w.rested_at = w.feet;
            } else {
                if (rests && length(out) > 0.0f) w.backed = true; // (no room to be had: not all over again)
                w.slips = false;
                w.slip_known = false;
                w.slip_out = 0.0;
            }
        }
        // Held up face to face with one who comes the other way, as two in a doorway no wider than both, or side by side
        // in its mouth: they brush past each other.
        w.past_for += simulated;
        if (w.past != 0) {
            const auto it = m_walkers.find(w.past);
            const double clear = it == m_walkers.end() ? 0.0 : static_cast<double>(w.radius() + it->second.radius()) + k_clear;
            if (it == m_walkers.end() || w.phase != Phase::walking || w.past_for > k_past_seconds || nav::flat_length(it->second.feet.x - w.feet.x, it->second.feet.z - w.feet.z) > clear) w.past = 0;
        } else if (w.phase == Phase::walking && w.squeeze >= k_past_after && !w.slips && w.past_for >= k_past_look) {
            w.past = held_by(id, w);
            if (w.past != 0 && !room_beyond(id, w, true)) w.past = 0; // (a door shut on them all: it would be left standing in the other)
            w.past_for = 0.0;
        }
        if (w.past != 0) m_since_slip = 0.0;
        sim::CharacterInput input = standing(w);
        input.gets_out = gets_out;
        if (w.past != 0) input.past = m_walkers.at(w.past).character;
        input.velocity = velocity;
        world.set_character_input(w.character, input);
    }
}

sim::CharacterInput WalkerState::standing(const Walker& w) {
    sim::CharacterInput input;
    input.slips = w.slips;
    input.lets_slip = lets_by(w);
    return input;
}

// One held up slips through those who have come to where they were going and stand there (or were never sent
// anywhere). Not through one on its way, who is held up by what holds it up, and not through one who gave up:
// where that one could not get on, neither can it, and it would end up standing in it (a crowd at a door that
// is shut).
bool WalkerState::lets_by(const Walker& w) { return w.phase == Phase::arrived || w.short_of != 0.0; }

// Whether a floor lies where `w` was sent to, apart from the ground it stands on. A height is given loosely too (0, on
// a hill), and what lies buried under that hill (its foundation, a plane) is no floor.
bool WalkerState::floor_at_target(const Walker& w) const {
    const sim::PhysicsWorld& world = m_physics.world();
    sim::PhysicsWorld::RayFilter solid;
    solid.no_dynamic = true;
    solid.accept = [&world](sim::BodyId id, u64) { return !world.is_character_body(id); };
    const double size = static_cast<double>(std::max(w.size, 1.0f)), by = k_floor_within * size;
    const bool down = w.target.y < w.feet.y;
    // (Afloat over where it was sent: the bed is not where it stands.)
    if (const std::optional<sim::CharacterState> c = world.character_state(w.character); down && c && c->swimming) return false;
    const auto floor_near = [&](double x, double z) {
        const std::optional<sim::RayHit> floor = world.raycast({x, w.target.y + by, z}, {0.0f, -1.0f, 0.0f}, 2.0 * by, solid);
        if (!floor || !(floor->distance > 1e-4) || !(floor->normal.y > Underfoot::k_steep)) return false;
        if (!down) return true;
        // Open over it, up to the next underside or the sky: met by nothing on the way back down, it is a floor; met
        // by ground (which shows nothing from below), it lies in the hill, but for a cellar: no higher than a room, its
        // ceiling the floor of the house on that ground.
        const double foot = floor->point.y + 0.05;
        sim::PhysicsWorld::RayFilter faces = solid;
        faces.surfaces_only = true;
        const std::optional<sim::RayHit> above = world.raycast({x, foot, z}, {0.0f, 1.0f, 0.0f}, k_sky, faces);
        const double from = above ? above->point.y - 0.01 : foot + k_sky;
        const std::optional<sim::RayHit> ground = from > foot + 0.1 ? world.raycast({x, from, z}, {0.0f, -1.0f, 0.0f}, from - foot, faces) : std::nullopt;
        return !ground || (above && above->distance < k_room && ground->distance < k_storey);
    };
    if (floor_near(w.target.x, w.target.z)) return true;
    // (Just past its edge: the map takes that for the floor too.)
    for (const DVec3& to : {DVec3{by, 0.0, 0.0}, DVec3{-by, 0.0, 0.0}, DVec3{0.0, 0.0, by}, DVec3{0.0, 0.0, -by}}) {
        if (floor_near(w.target.x + to.x, w.target.z + to.z)) return true;
    }
    return false;
}

// Whether it stands on what the map has no way from, and was sent off it: its way begins on the ground a good step or more
// under its feet (or over them), `from` high. Not on what moves, as a lift, which comes down by itself.
bool WalkerState::stands_apart(const Walker& w, double from, const DVec3& to) const {
    if (w.striding) return false;
    const double size = static_cast<double>(std::max(w.size, 1.0f));
    if (!(std::fabs(from - w.feet.y) > k_storey * size) || !(std::fabs(to.y - w.feet.y) > k_storey * size)) return false;
    const std::optional<sim::CharacterState> c = m_physics.world().character_state(w.character);
    return c && c->on_ground && !c->ground_moving && !c->swimming;
}

// Whether its way was looked for from another height than it stands at now (in the air, say, on its way down to a roof).
bool WalkerState::sought_elsewhere(const Walker& w) { return std::fabs(w.sought_y - w.feet.y) > 0.5 * static_cast<double>(std::max(w.size, 1.0f)); }

// A way ends on the ground nearest to where one was sent, and no way up there (no stairs, or none left) that is the floor
// below: it has failed, not arrived. (A way it was given may only not know the stairs: the map is asked first, once.)
void WalkerState::come_to_rest(Walker& w) {
    w.phase = Phase::arrived;
    w.short_of = 0.0;
    const double storey = k_storey * static_cast<double>(std::max(w.size, 1.0f)), off = w.target.y - w.feet.y;
    if (w.striding || !(std::fabs(off) > storey) || !floor_at_target(w)) return;
    if (w.given) {
        w.given = false;
        w.asked = true;
        drop_way(w);
        w.follow.clear();
        seek(w);
        return;
    }
    // (Its way did lead there: those before it fill the place, and it stands behind them on the stairs.)
    const bool full = !w.cut_off && !w.follow.empty() && std::fabs(w.target.y - w.follow.path().back().y) <= storey;
    w.phase = Phase::failed;
    w.short_of = off;
    char text[96];
    std::snprintf(text, sizeof(text), "no %s %s there: it stands as near as it gets, %.1f m %s", full ? "room" : "way", off > 0.0 ? "up" : "down", std::fabs(off), off > 0.0 ? "below" : "above");
    w.reason = text;
}

// Of those right up against it, on their way as it is, the one most in its way: whose way goes against its own, or,
// held up longer, who goes in beside it, or whoever it is.
world::EntityId WalkerState::held_by(world::EntityId id, const Walker& w) const {
    const auto way_of = [](const Walker& o) {
        const std::vector<DVec3>& path = o.follow.path();
        for (usize k = o.follow.corner(); k < path.size(); ++k) {
            const Vec3 way{static_cast<float>(path[k].x - o.feet.x), 0.0f, static_cast<float>(path[k].z - o.feet.z)};
            // (A corner it all but stands on says nothing.)
            if (const float l = length(way); l > o.radius()) return way * (1.0f / l);
        }
        return Vec3{};
    };
    const Vec3 way = way_of(w);
    world::EntityId found = 0;
    float most = 0.0f;
    const world::CellCoord c = square_of(w.feet);
    for (i32 k = 0; k < 9; ++k) {
        const auto in = m_grid.find({c.x + k % 3 - 1, c.z + k / 3 - 1});
        if (in == m_grid.end()) continue;
        for (const world::EntityId other : in->second) {
            const Walker& o = m_walkers.at(other);
            if (other == id || o.phase != Phase::walking || o.striding || o.crossing || std::fabs(o.feet.y - w.feet.y) > 0.5 * static_cast<double>(w.height * w.size)) continue;
            if (std::max(o.radius(), w.radius()) > 2.0f * std::min(o.radius(), w.radius())) continue;
            const double off = nav::flat_length(o.feet.x - w.feet.x, o.feet.z - w.feet.z);
            if (off > static_cast<double>(o.radius() + w.radius()) + k_clear) continue;
            // (Nor one it is in already: those two do not stop each other till they are clear, it is the next who does.)
            if (off < 0.9 * static_cast<double>(o.radius() + w.radius())) continue;
            // (Not the nearest: two side by side in a doorway are each held by the one before them, not by each other.)
            const Vec3 to{static_cast<float>(o.feet.x - w.feet.x), 0.0f, static_cast<float>(o.feet.z - w.feet.z)};
            const float ahead = dot(to, way) / std::max(length(to), 1e-3f);
            const bool against = dot(way, way_of(o)) < -0.3f && ahead > -0.1f;
            const bool beside = w.squeeze >= k_beside_after && std::fabs(ahead) < 0.7f;
            if ((!against && !beside && w.squeeze < k_any_after) || (found != 0 && ahead <= most)) continue;
            found = other;
            most = ahead;
        }
    }
    return found;
}

// Whether another stands on `at` (so that `w` there would stand in it).
bool WalkerState::stood_on(world::EntityId id, const Walker& w, const DVec3& at, bool* lets) const {
    const world::CellCoord c = square_of(at);
    bool taken = false;
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const auto in = m_grid.find({c.x + dx, c.z + dz});
            if (in == m_grid.end()) continue;
            for (const world::EntityId other : in->second) {
                if (other == id) continue;
                const Walker& o = m_walkers.at(other);
                if (std::fabs(at.y - o.feet.y) > static_cast<double>(w.height * w.size)) continue;
                if (nav::flat_length(at.x - o.feet.x, at.z - o.feet.z) < static_cast<double>(w.radius() + o.radius())) {
                    // (Whoever is found first: with `lets` all of them are looked at.)
                    taken = true;
                    if (lets == nullptr) return true;
                    *lets = *lets || lets_by(o);
                }
            }
        }
    }
    for (const Big& big : m_big) {
        if (big.id == id) continue;
        const Walker& o = m_walkers.at(big.id);
        // (Not one on another floor: under its feet, or over its head.)
        if (at.y + static_cast<double>(w.height * w.size) < o.feet.y || at.y > o.feet.y + static_cast<double>(o.height * o.size)) continue;
        if (nav::flat_length(at.x - o.feet.x, at.z - o.feet.z) < static_cast<double>(w.radius() + o.radius())) {
            taken = true;
            if (lets == nullptr) return true;
            *lets = *lets || lets_by(o);
        }
    }
    return taken;
}

// Whether there is room to slip to: a place on its way, within a few steps, where nobody stands, nothing
// but people between it and there, and its way going on as far again behind it. Without one (a crowd packed at a door that is shut) slipping would leave
// it standing in someone. (`met`: past one who comes the other way, wherever that one is by now.)
bool WalkerState::room_beyond(world::EntityId id, const Walker& w, bool met) const {
    const std::vector<DVec3>& path = w.follow.path();
    usize corner = w.follow.corner();
    if (corner >= path.size()) return false;
    double reach = 3.0 * static_cast<double>(std::max(w.size, 1.0f));
    const double pace = 0.25 * static_cast<double>(std::max(w.size, 1.0f));
    bool found = false, through = met;
    const double chest = 0.5 * static_cast<double>(w.height * w.size);
    sim::PhysicsWorld::RayFilter solid;
    solid.accept = [this](sim::BodyId body, u64) { return !m_physics.world().is_character_body(body); };
    DVec3 at = w.feet;
    // (Shoved off its line, up against the wall beside the doorway it was going through: from the line, as it walks.)
    const auto walled = [&](const DVec3& to) {
        const double way = nav::flat_length(to.x - at.x, to.z - at.z);
        if (way < 1e-3) return false;
        const auto wall = m_physics.world().raycast({at.x, at.y + chest, at.z}, {static_cast<float>((to.x - at.x) / way), 0.0f, static_cast<float>((to.z - at.z) / way)}, std::min(way, reach), solid);
        return wall && std::fabs(wall->normal.y) < 0.7f;
    };
    if (corner > 0 && walled(path[corner])) {
        const DVec3 &a = path[corner - 1], &b = path[corner];
        const double dx = b.x - a.x, dz = b.z - a.z, l2 = dx * dx + dz * dz, l = std::sqrt(l2);
        const double t = l2 > 1e-9 ? std::clamp(((at.x - a.x) * dx + (at.z - a.z) * dz) / l2, 0.0, 1.0) : 0.0;
        const double by = nav::flat_length(at.x - a.x - dx * t, at.z - a.z - dz * t);
        for (const double back : {0.0, 0.5 * by, by, 2.0 * by}) {
            const double on = l > 1e-6 ? std::clamp(t - back / l, 0.0, 1.0) : 0.0;
            const DVec3 to{a.x + dx * on, at.y, a.z + dz * on};
            if (by > reach || walled(to)) continue;
            at = to;
            break;
        }
    }
    for (double gone = 0.0; gone < reach;) {
        const DVec3 to = path[corner];
        const double left = nav::flat_length(to.x - at.x, to.z - at.z);
        if (left < 1e-3) {
            if (++corner >= path.size()) return found; // (its way ends here)
            continue;
        }
        const double go = std::min(left, pace);
        const Vec3 dir{static_cast<float>((to.x - at.x) / left), 0.0f, static_cast<float>((to.z - at.z) / left)};
        // (A wall, a door shut. Not ground that rises there, which it walks up.)
        if (const auto wall = m_physics.world().raycast({at.x, at.y + chest, at.z}, dir, go, solid); wall && std::fabs(wall->normal.y) < 0.7f) return false;
        at.x += static_cast<double>(dir.x) * go;
        at.z += static_cast<double>(dir.z) * go;
        // (On over the ground as it rises and falls: up stairs and slopes the look stays at its chest.)
        if (const auto ground = m_physics.world().raycast({at.x, at.y + chest, at.z}, {0.0f, -1.0f, 0.0f}, 2.0 * chest, solid)) at.y = ground->point.y;
        gone += go;
        if (found) continue;
        // (Someone to slip through, who stands where they were going: among people on their way like itself
        // it is held up as they are, and slipping gets it nowhere.)
        bool lets = false;
        const bool taken = stood_on(id, w, at, &lets);
        through = through || lets;
        if (through && !taken && gone > 2.0 * static_cast<double>(w.radius())) {
            found = true;
            reach = gone + reach; // (and the way goes on behind it: not the last spot before a door that is shut)
        }
    }
    return found;
}

// The way out of those it slipped into (a unit vector; none within `within` of touching it: 0). `staying`: not
// counting those who slip, and will be gone from it by themselves.
Vec3 WalkerState::out_of_others(world::EntityId id, const Walker& w, float within, bool staying) const {
    Vec3 out{};
    bool touched = false;
    const world::CellCoord c = square_of(w.feet);
    for (i32 dz = -1; dz <= 1; ++dz) {
        for (i32 dx = -1; dx <= 1; ++dx) {
            const auto in = m_grid.find({c.x + dx, c.z + dz});
            if (in == m_grid.end()) continue;
            for (const world::EntityId other : in->second) {
                if (other == id) continue;
                const Walker& o = m_walkers.at(other);
                if (staying && o.slips) continue;
                const float room = w.radius() + o.radius() + within;
                const Vec3 off{static_cast<float>(w.feet.x - o.feet.x), 0.0f, static_cast<float>(w.feet.z - o.feet.z)};
                const float apart = length(off);
                if (apart >= room || std::fabs(w.feet.y - o.feet.y) > static_cast<double>(w.height * w.size)) continue;
                touched = true;
                // (On the very same spot: each its own way, by its number.)
                const float turn = static_cast<float>(id % 16) * 0.3927f;
                out += (apart > 1e-3f ? off * (1.0f / apart) : Vec3{std::cos(turn), 0.0f, std::sin(turn)}) * (room - apart);
            }
        }
    }
    for (const Big& big : m_big) { // (those wider than a square of the grid)
        if (big.id == id) continue;
        const Walker& o = m_walkers.at(big.id);
        if (staying && o.slips) continue;
        const float room = w.radius() + o.radius() + within;
        const Vec3 off{static_cast<float>(w.feet.x - o.feet.x), 0.0f, static_cast<float>(w.feet.z - o.feet.z)};
        const float apart = length(off);
        if (apart >= room || apart <= 1e-3f || std::fabs(w.feet.y - o.feet.y) > static_cast<double>(w.height * w.size)) continue;
        touched = true;
        out += off * ((room - apart) / apart);
    }
    if (!touched) return {};
    const float l = length(out);
    const float turn = static_cast<float>(id % 16) * 0.3927f; // (between two, pushed both ways alike)
    return l > 1e-4f ? out * (1.0f / l) : Vec3{std::cos(turn), 0.0f, std::sin(turn)};
}

// People stood in a row a metre apart leave no gap one can walk through: held up by them, one would look for
// its way again a few times and give up. Who stands at rest in the way of one held up steps to the side of its
// way, and goes back once nobody held up is near. (Not for one who is to stop right there: see nav::gather_radius.)
Vec3 WalkerState::step_aside(Walker& w, double simulated) const {
    const float pace = sized(w).speed;
    // The nearest of those it stands in the way of (which one does not hang on the order they are kept in).
    const Held* by = nullptr;
    float by_dist = 0.0f, by_side = 0.0f, by_room = 0.0f;
    bool one_near = false;
    for (const Held& h : m_held_up) {
        const Vec3 off{static_cast<float>(w.feet.x - h.feet.x), 0.0f, static_cast<float>(w.feet.z - h.feet.z)};
        const float room = w.radius() + h.radius;
        const float dist = length(off);
        if (dist > 3.0f * room || std::fabs(w.feet.y - h.feet.y) > static_cast<double>(h.height)) continue;
        if (nav::flat_length(h.target.x - w.feet.x, h.target.z - w.feet.z) < 2.0 * static_cast<double>(room)) continue;
        one_near = true;
        const float ahead = dot(off, h.dir);
        if (ahead < -0.5f * room || ahead > 1.5f * room) continue;
        const float side = off.z * h.dir.x - off.x * h.dir.z; // to the right of its way
        if (std::fabs(side) >= k_aside_clear * room || (by != nullptr && dist >= by_dist)) continue;
        by = &h;
        by_dist = dist;
        by_side = side;
        by_room = room;
    }
    if (by != nullptr) {
        const Vec3 right{-by->dir.z, 0.0f, by->dir.x};
        if (!w.aside) {
            Walker::Aside begun;
            begun.from = w.feet;
            w.aside = begun;
        }
        Walker::Aside& a = *w.aside;
        a.nearest = std::numeric_limits<float>::max(); // (going back begins anew)
        a.kept = a.wait = 0.0;
        a.tries = 0;
        a.slip = false;
        // The nearer side; the one it has chosen while it is at it, or two held up either way send it to and fro;
        // but not ever farther from its place.
        float to = by_side < 0.0f ? -1.0f : 1.0f;
        if (const float chosen = dot(a.dir, right); std::fabs(chosen) > 0.3f) to = chosen < 0.0f ? -1.0f : 1.0f;
        const float gone = static_cast<float>((w.feet.x - a.from.x) * static_cast<double>(right.x) + (w.feet.z - a.from.z) * static_cast<double>(right.z));
        if (std::fabs(gone) > 2.0f * by_room) to = gone < 0.0f ? 1.0f : -1.0f;
        a.dir = right * to;
        const float left = k_aside_clear * by_room - to * by_side; // metres until it is clear
        return a.dir * std::min(pace, std::max(4.0f * left, 0.2f * pace));
    }
    if (!w.aside) return {};
    Walker::Aside& a = *w.aside;
    if (one_near) {
        a.slip = false; // (not left standing in someone while it waits)
        return {};
    }
    a.dir = {};
    // (On a raft or a lift the place has gone on without it: it stays where it is.)
    if (const auto s = m_physics.world().character_state(w.character); s && s->ground_moving) {
        w.aside.reset();
        return {};
    }
    if (a.wait > 0.0) {
        a.wait -= simulated;
        return {};
    }
    const Vec3 back{static_cast<float>(a.from.x - w.feet.x), 0.0f, static_cast<float>(a.from.z - w.feet.z)};
    const float left = length(back);
    if (left < 0.05f) {
        w.aside.reset();
        return {};
    }
    if (left < a.nearest - 0.05f) {
        a.nearest = left;
        a.kept = 0.0;
    }
    a.kept += simulated;
    if (a.kept > 4.0 && !a.slip) {
        // Others stand between it and its place (it was moved on behind the next row, and they are too near
        // each other to pass between): through them, as one held up for long goes.
        a.slip = true;
        a.kept = 0.0;
    } else if (a.kept > 4.0) { // (someone else stands there now: again in a while, a few times)
        a.slip = false; // (not left standing inside whoever it is)
        if (++a.tries >= 5) {
            w.aside.reset();
            return {};
        }
        a.nearest = std::numeric_limits<float>::max();
        a.kept = 0.0;
        a.wait = 2.0 * static_cast<double>(1u << a.tries);
        return {};
    }
    const Vec3 way = back * (1.0f / left);
    // Held off (by one on its way back too, it may be): to its right as well, so two face to face pass.
    const Vec3 steer = a.kept > 0.7 ? Vec3{way.x - way.z, 0.0f, way.z + way.x} * std::sqrt(0.5f) : way;
    return steer * std::min(pace, 4.0f * left);
}

WalkerState::Over* WalkerState::over(const DVec3& from, const DVec3& to, bool add) {
    for (Over& o : m_over) {
        if (o.from == from && o.to == to) return &o;
    }
    if (!add) return nullptr;
    m_over.push_back({from, to, false, 0.0});
    return &m_over.back();
}

bool WalkerState::in_line_for(const world::Scene& scene, const Walker& w) {
    if (w.rest_links.empty() || w.rest_links.front() >= scene.nav_links.size()) return false;
    const world::NavLink& l = scene.nav_links[w.rest_links.front()];
    if (l.together) return false;
    const Over* o = over(l.from, l.to, false);
    return o != nullptr && (o->crossed || o->waited > 0.0);
}

DVec3 WalkerState::crossing_point(const Walker::Crossing& c, double t) {
    t = std::clamp(t, 0.0, 1.0);
    DVec3 p = c.from + (c.to - c.from) * t;
    if (c.kind == world::NavLinkKind::drop) {
        // Off the edge at its pace, falling as things fall (down only: a drop that rises is a straight line).
        if (c.to.y < c.from.y) p.y = c.from.y + (c.to.y - c.from.y) * t * t;
    } else if (c.kind == world::NavLinkKind::jump) {
        p.y += 4.0 * static_cast<double>(c.arc) * t * (1.0 - t);
    }
    return p;
}

void WalkerState::set_path_links(const world::Scene& scene, world::EntityId id, const std::vector<u32>& links) {
    const auto it = m_walkers.find(id);
    if (it != m_walkers.end() && it->second.phase == Phase::walking && !it->second.striding) take_links(scene, links, it->second);
}

void WalkerState::drop_way(Walker& w) {
    w.rest.clear();
    w.rest_links.clear();
    w.link_wait = 0.0;
    w.turn_wait = 0.0;
    if (w.crossing) {
        w.crossing->rest.clear();
        w.crossing->rest_links.clear();
    }
}

DVec3 WalkerState::from_where(const Walker& w) { return w.crossing ? w.crossing->to : w.feet; }

void WalkerState::take_links(const world::Scene& scene, const std::vector<u32>& links, Walker& w) {
    (void)scene;
    drop_way(w);
    const std::vector<DVec3>& path = w.follow.path();
    if (links.size() != path.size() || w.striding) return;
    // Its path is walked a stretch at a time: up to where the first link is taken; the rest (from
    // the link's far end) kept for when it has crossed.
    usize k = 1;
    while (k < links.size() && links[k] == nav::k_no_link) ++k;
    if (k >= links.size()) return;
    w.rest.assign(path.begin() + static_cast<std::ptrdiff_t>(k), path.end());
    w.rest_links.assign(links.begin() + static_cast<std::ptrdiff_t>(k), links.end());
    std::vector<DVec3> stretch(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(k));
    w.follow.set_path(std::move(stretch));
}

void WalkerState::stride(Walker& w, u32 steps) {
    const sim::PhysicsWorld& world = m_physics.world();
    sim::PhysicsWorld::RayFilter fixed;
    fixed.fixed_only = true;
    const float dt = static_cast<float>(sim::PhysicsWorld::k_step_seconds);
    const float r = w.radius();
    // What gives way to her does not keep her at arm's length: she walks up to it with her body
    // (her limbs strike it from there), held by what still stands.
    const float core = k_core_share * r;
    sim::PhysicsWorld::RayFilter gives = fixed, holds = fixed;
    gives.accept = [this](sim::BodyId body, u64) { return m_physics.bodies().breaks(body); };
    holds.accept = [this](sim::BodyId body, u64) { return !m_physics.bodies().breaks(body); };
    const float step = std::min(m_nav.settings().step_height * w.size, 0.5f * w.height * w.size);
    const double knee = static_cast<double>(step);
    // What held it that may give, how it went at it, and for how many of the steps.
    std::optional<sim::RayHit> held;
    Vec3 held_way{};
    float held_speed = 0.0f;
    u32 held_steps = 0;
    u32 stopped = 0; // of those, the ones it was held in, not only slowed
    w.shoving = false;
    const u64 now = world.stats().steps;
    for (u32 i = 0; i < steps; ++i) {
        w.previous = w.feet;
        Vec3 v{w.velocity.x, 0.0f, w.velocity.z};
        // Standing on the ground: nothing to look for but, now and then, whether it is still there.
        if (w.grounded && v.x == 0.0f && v.z == 0.0f && (now + i + w.entity) % k_stand_check != 0) continue;
        // Something fixed higher than its step in its way (looked for at that height, across its
        // width): it slides along it, or stops.
        for (int tries = 0; tries < 2; ++tries) {
            const float fast = nav::flat_length(v.x, v.z);
            if (!(fast > 1e-4f)) {
                v = {};
                break;
            }
            const Vec3 along{v.x / fast, 0.0f, v.z / fast};
            const Vec3 side{along.z, 0.0f, -along.x};
            std::optional<sim::RayHit> first;
            bool pushed = false; // it is something that may give
            // (Across the same width; how near it comes is what differs.)
            const auto look = [&](float reach, const sim::PhysicsWorld::RayFilter& filter) {
                for (const float across : {0.0f, -0.7f, 0.7f}) {
                    const DVec3 from = w.feet + DVec3{static_cast<double>(side.x * across * r), knee,
                                                      static_cast<double>(side.z * across * r)};
                    const std::optional<sim::RayHit> hit = world.raycast(from, along, static_cast<double>(fast * dt + reach), filter);
                    if (hit && hit->distance > 1e-4 && (!first || hit->distance < first->distance)) first = hit;
                }
            };
            look(r, holds);
            // (Glass left in a window she goes at gives too.)
            if (first && tries == 0 && m_physics.bodies().breaks(first->body, first->part)) pushed = true;
            if (!first) {
                look(core, gives);
                pushed = first.has_value() && tries == 0;
            }
            if (!first) break;
            Vec3 n{first->normal.x, 0.0f, first->normal.z};
            // (Met on the very edge of a block, the seam between two: its side's normal, not the wall's.)
            if (pushed && dot(n, along) > -0.01f) n = along * -1.0f;
            const float flat = nav::flat_length(n.x, n.z);
            const float into = flat > 1e-3f ? (v.x * n.x + v.z * n.z) / flat : -1.0f;
            // Pushed as hard as it goes into it, straight in (brushed along, hardly).
            if (pushed && flat > 1e-3f && into < -k_least_shove * w.size) {
                held = first;
                held_way = {-n.x / flat, 0.0f, -n.z / flat};
                held_speed = -into;
                ++held_steps;
                stopped += static_cast<double>(fast + into) < k_stuck_share * static_cast<double>(fast) ? 1u : 0u;
            }
            if (tries == 1 || !(flat > 1e-3f) || into >= 0.0f) {
                v = {};
                break;
            }
            v = {v.x - n.x / flat * into, 0.0f, v.z - n.z / flat * into};
        }
        DVec3 to = w.feet + DVec3{static_cast<double>(v.x * dt), 0.0, static_cast<double>(v.z * dt)};
        // The ground under it: the highest of what is under its middle and round its feet, no
        // higher than its step (a gap narrower than it is stood across).
        const double reach = 3.0 * knee + static_cast<double>(w.fall * dt) + 0.5;
        std::optional<double> ground;
        const float around[5][2] = {{0.0f, 0.0f}, {0.7f, 0.0f}, {-0.7f, 0.0f}, {0.0f, 0.7f}, {0.0f, -0.7f}};
        for (const auto& o : around) {
            const DVec3 from = to + DVec3{static_cast<double>(o[0] * r), knee, static_cast<double>(o[1] * r)};
            const std::optional<sim::RayHit> hit = world.raycast(from, {0.0f, -1.0f, 0.0f}, reach, fixed);
            if (hit && hit->distance > 1e-4 && (!ground || hit->point.y > *ground)) ground = hit->point.y;
        }
        const double rise = static_cast<double>(k_rise * step * dt);
        bool below = false; // ground further down than its reach: it falls to it
        if (!ground) {
            DVec3 from = to + DVec3{0.0, knee - reach + 0.01, 0.0};
            for (int far_stretch = 0; far_stretch < k_far_stretches && !below; ++far_stretch) {
                below = world.raycast(from, {0.0f, -1.0f, 0.0f}, k_far_stretch, fixed).has_value();
                from.y -= k_far_stretch - 0.01;
            }
            if (!below) {
                // Nothing under it: the world there is not in yet (or there is none). It
                // waits where it is rather than fall out of it.
                w.fall = 0.0f;
                w.grounded = false;
                w.waiting = true;
                continue;
            }
        }
        w.waiting = false;
        if (ground && *ground >= to.y - knee && w.fall <= 0.0f) {
            // On it (up a step, down a slope): followed at the rate it climbs.
            to.y = *ground > to.y ? std::min(*ground, to.y + rise) : std::max(*ground, to.y - rise);
            w.grounded = to.y == *ground; // (still coming up or down to it: not at rest yet)
        } else {
            w.grounded = false;
            w.fall = std::min(w.fall + k_gravity * dt, 100.0f);
            to.y -= static_cast<double>(w.fall * dt);
            if (ground && to.y <= *ground) {
                // Landed (on what came up under it meanwhile: up to it at the rate it climbs).
                to.y = std::min(*ground, w.feet.y + rise);
                w.fall = 0.0f;
            }
        }
        w.feet = to;
    }
    if (held) {
        // Its weight behind it (a person of 1.8 m: 80 kg; by the cube of its height), a blow at its
        // walk's speed each k_press_seconds it pushes on.
        const float tall = w.height * w.size / 1.8f;
        const float share = static_cast<float>(static_cast<double>(held_steps) * sim::PhysicsWorld::k_step_seconds /
                                               sim::PhysicsWorld::k_press_seconds);
        w.shoving = stopped > 0;
        m_physics.shove(w.entity, *held, held_way, 80.0f * tall * tall * tall * held_speed * share, held_speed);
    }
}

world::Transform WalkerState::stands(const Walker& w) {
    world::Transform t;
    t.position = w.feet + DVec3{0.0, w.lift * static_cast<double>(w.size), 0.0};
    t.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, w.yaw) * w.rotation);
    t.scale = w.scale;
    return t;
}

void WalkerState::after_step() {
    const sim::PhysicsWorld& world = m_physics.world();
    const double f = world.step_fraction();
    // Those striding: moved by the fixed steps taken since they last were.
    const u64 steps = world.stats().steps;
    const u32 taken = static_cast<u32>(std::min<u64>(steps - std::min(m_stride_steps, steps), k_most_strides));
    m_stride_steps = steps;
    for (auto& [id, w] : m_walkers) {
        DVec3 at{};
        if (w.striding) {
            if (taken > 0 && !w.lost) stride(w, taken);
            at = w.previous + (w.feet - w.previous) * f;
        } else {
            // (On what it rides as that is drawn: a lift, a giant's hand.)
            const std::optional<DVec3> drawn = world.character_drawn(w.character);
            if (!drawn) continue;
            at = *drawn;
        }
        world::Transform t;
        t.position = at + DVec3{0.0, w.lift * static_cast<double>(w.size), 0.0};
        t.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, w.yaw) * w.rotation);
        t.scale = w.scale;
        pose(id, t);
    }
}

void WalkerState::follow_rides() {
    const sim::PhysicsWorld& world = m_physics.world();
    for (auto& [id, w] : m_walkers) {
        if (w.striding || w.character == sim::k_no_character) continue;
        const std::optional<DVec3> at = world.character_drawn(w.character);
        if (!at) continue;
        world::Transform t;
        t.position = *at + DVec3{0.0, w.lift * static_cast<double>(w.size), 0.0};
        t.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, w.yaw) * w.rotation);
        t.scale = w.scale;
        pose(id, t); // (unchanged: nothing)
    }
}

void WalkerState::pose(world::EntityId id, const world::Transform& t) {
    const auto old = m_poses.find(id);
    if (old != m_poses.end() && old->second.position == t.position && old->second.scale == t.scale &&
        old->second.rotation.x == t.rotation.x &&
        old->second.rotation.y == t.rotation.y && old->second.rotation.z == t.rotation.z &&
        old->second.rotation.w == t.rotation.w) {
        return;
    }
    const bool first = old == m_poses.end();
    m_poses[id] = t;
    if (first) {
        m_redraw.push_back(id); // its cell built again: drawn as moving from now
    } else {
        m_moved.push_back(id);
    }
}

bool WalkerState::hold(const world::Scene& scene, world::EntityId id, const DVec3& feet, float yaw) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr || m_walkers.contains(id) || !std::isfinite(yaw)) return false;
    if (e->body != world::BodyKind::none || e->shape == world::Shape::decal || world::hangs(e->shape)) return false;
    if (scene.identity() != m_scene || m_physics.runs() != m_run) {
        clear();
        m_scene = scene.identity();
        m_run = m_physics.runs();
    }
    if (!holds(id)) m_held.push_back(id);
    // Facing as placed, its turn about y taken out and `yaw` put in (as a walker's).
    const Vec3 f = rotate(e->transform.rotation, Vec3{0.0f, 0.0f, 1.0f});
    const Quat upright = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -std::atan2(f.x, f.z)) * e->transform.rotation);
    world::Transform t;
    const float size = size_of ? size_number(size_of(id)) : 1.0f; // (grown: its middle as far up as it now is)
    t.position = feet + DVec3{0.0, lift_of(*e) * static_cast<double>(size), 0.0};
    t.rotation = normalize(quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw) * upright);
    t.scale = e->transform.scale;
    pose(id, t);
    return true;
}

bool WalkerState::let_go(world::EntityId id) {
    const auto it = std::find(m_held.begin(), m_held.end(), id);
    if (it == m_held.end()) return false;
    m_held.erase(it);
    if (!m_walkers.contains(id) && m_poses.erase(id) != 0) m_redraw.push_back(id);
    return true;
}

std::vector<world::EntityId> WalkerState::take_moved() {
    std::vector<world::EntityId> out;
    out.swap(m_moved);
    return out;
}

std::vector<world::EntityId> WalkerState::take_redraw() {
    std::vector<world::EntityId> out;
    out.swap(m_redraw);
    return out;
}

} // namespace giant::editor
