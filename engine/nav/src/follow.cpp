#include "giant/nav/follow.h"

#include "giant/nav/nav.h"

#include <algorithm>
#include <cmath>

namespace giant::nav {

static constexpr float k_least_on = 0.3f; // of the pace it wants, kept along its way whatever pushes

namespace {

double flat_distance(const DVec3& a, const DVec3& b) { return flat_length(b.x - a.x, b.z - a.z); }

float clean(float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; }

} // namespace

void PathFollower::set_path(std::vector<DVec3> path, bool from_first) {
    m_path = std::move(path);
    m_corner = m_path.size() > 1 && !from_first ? 1 : 0;
    m_off = false;
    m_back = 0;
}

double PathFollower::remaining(const DVec3& at) const {
    if (m_path.empty()) return 0.0;
    const usize c = std::min(m_corner, m_path.size() - 1);
    double total = flat_distance(at, m_path[c]);
    for (usize k = c + 1; k < m_path.size(); ++k) total += flat_distance(m_path[k - 1], m_path[k]);
    return total;
}

double room_of(float radius) {
    const double across = 2.0 * static_cast<double>(radius) + static_cast<double>(k_beside);
    return across * across;
}

double gather_radius(double room, float radius, float speed, double waited) {
    const double own = std::sqrt(room_of(radius));
    // (Rows of discs a width apart take up sqrt(3)/2 of its square each.)
    const double full = std::sqrt(std::max(room, 0.0) + own * own) * 0.525;
    const double lap = 2.0 * 3.14159265 * (full + own) / std::max(static_cast<double>(speed), 0.05);
    return full + 0.6 * own + own * std::max(waited - lap, 0.0) / 3.0;
}

bool drops_away(const NavMap& map, const DVec3& from, const DVec3& to, bool* into_water) {
    if (into_water != nullptr) *into_water = false;
    const double dx = to.x - from.x, dz = to.z - from.z, way = flat_length(dx, dz);
    // (Half a sample at a time; a way longer than that many is too far to judge.)
    const double steps = std::ceil(way / (0.5 * k_nav_spacing));
    if (!(steps <= 4096.0)) return true;
    const double most = static_cast<double>(map.settings().step_height);
    double height = from.y;
    bool wet = false, stood = false;
    NavMap::Sample last;
    i64 li = 0, lj = 0;
    for (double k = 0.0; k <= steps; k += 1.0) {
        const double t = steps > 0.0 ? k / steps : 0.0;
        const i64 i = NavMap::sample_of(from.x + dx * t), j = NavMap::sample_of(from.z + dz * t);
        if (k > 0.0 && i == li && j == lj) continue;
        li = i;
        lj = j;
        const NavMap::Sample s = map.sample(map.near(i, j, height), j); // (of the floor it is on)
        if (!s.built) {
            stood = false; // (not known yet)
            continue;
        }
        if (stood) {
            if (into_water != nullptr) *into_water = s.deep && !wet;
            if (!std::isfinite(s.height) || static_cast<double>(s.height) < height - (static_cast<double>(NavMap::step_between(last, s, static_cast<float>(most)))) || (s.deep && !wet)) return true;
        }
        // (Something too high to step on is a wall there: the ground before it still counts.)
        if (std::isfinite(s.height) && (!stood || static_cast<double>(s.height) <= height + (static_cast<double>(NavMap::step_between(last, s, static_cast<float>(most)))))) {
            last = s;
            height = static_cast<double>(s.height);
            wet = s.deep;
            stood = true;
        }
    }
    return false;
}

namespace {
constexpr double k_on_corner = 0.15;  // metres from a corner within which it has been reached, whatever is beyond
constexpr double k_right_on = 0.05;   // ... with stairs up or down from it: which tread one stands on tells whether the way on is a step or a drop
constexpr double k_beside_corner = 0.3; // metres up or down to it, or to the next, that say there are stairs between
constexpr double k_on_line = 0.1;       // metres from its line within which it is on it again
constexpr double k_corner_look = 2.0; // metres of the way on from it looked at for a drop
} // namespace

bool walled(const NavMap& map, const DVec3& from, const DVec3& to) {
    const double dx = to.x - from.x, dz = to.z - from.z, way = flat_length(dx, dz);
    const double steps = std::ceil(way / (0.25 * k_nav_spacing));
    if (!(steps <= 4096.0)) return false;
    const i64 ei = NavMap::sample_of(to.x), ej = NavMap::sample_of(to.z);
    const float step = map.settings().step_height + 1e-3f;
    float height = 0.0f;
    NavMap::Sample last; // the sample before
    bool stood = false; // (off the edge of what is walked, it is on its way out first)
    i64 li = 0, lj = 0;
    for (double k = 0.0; k <= steps; k += 1.0) {
        const double t = steps > 0.0 ? k / steps : 0.0;
        const i64 i = NavMap::sample_of(from.x + dx * t), j = NavMap::sample_of(from.z + dz * t);
        if (k > 0.0 && i == li && j == lj) continue;
        const i64 di = i - li, dj = j - lj;
        li = i;
        lj = j;
        const NavMap::Sample s = map.sample(map.near(i, j, stood ? static_cast<double>(height) : from.y), j);
        if (!s.built) return false; // (not known)
        if (s.aside && k > 0.0 && (i != ei || j != ej)) return true; // (gone through at one spot of it only)
        if (!s.walkable) {
            if (stood) return true;
            continue;
        }
        // (Up or down: a corner is not cut over a stair's open side by hopping off it either.)
        if (stood && std::fabs(s.height - height) > NavMap::step_between(last, s, step)) return true;
        // (Over the open side of a flight of stairs; both ways at once at a corner.)
        const u32 ways = (di > 0 ? 1u : di < 0 ? 2u : 0u) | (dj > 0 ? 4u : dj < 0 ? 8u : 0u);
        const u32 back = (di > 0 ? 2u : di < 0 ? 1u : 0u) | (dj > 0 ? 8u : dj < 0 ? 4u : 0u);
        if (stood && k > 0.0 && ((u32{last.shut} & ways) != 0 || (u32{s.shut} & back) != 0)) return true;
        last = s;
        height = s.height;
        stood = true;
    }
    return false;
}

bool MapGround::falls_away(const DVec3& from, const DVec3& to, double round) const {
    const double past = static_cast<double>(map.settings().agent_radius) + 0.5 * k_nav_spacing;
    const double dx = to.x - from.x, dz = to.z - from.z, way = flat_length(dx, dz);
    const DVec3 on = way > 1e-6 ? to + DVec3{dx, 0.0, dz} * (past / way) : to;
    if (drops_away(map, from, on)) return true;
    if (!(round > 0.0)) return false;
    for (int r = 0; r < 4; ++r) {
        const double by = (r % 2 == 0 ? 1.0 : -1.0) * std::max(round, past);
        if (drops_away(map, to, {to.x + (r < 2 ? by : 0.0), to.y, to.z + (r < 2 ? 0.0 : by)})) return true;
    }
    return false;
}

Vec3 back_from_drop(const DVec3& at, const Vec3& v, float radius, float speed, const Ground& ground, bool& on_lip) {
    static constexpr float k_x[4] = {1.0f, -1.0f, 0.0f, 0.0f}, k_z[4] = {0.0f, 0.0f, 1.0f, -1.0f};
    const double look = static_cast<double>(radius) + 0.15, half = 0.5 * static_cast<double>(radius), close = 0.8 * static_cast<double>(radius);
    Vec3 out_to{};
    bool lip = false;
    for (int k = 0; k < 4; ++k) {
        const DVec3 way{static_cast<double>(k_x[k]), 0.0, static_cast<double>(k_z[k])};
        if (!ground.falls_away(at, at + way * look, 0.0)) continue;
        // (Held up on a walkway: right up to its edge, or two who meet push into each other's way for good.)
        if (ground.squeezes_by(at, at + way * look) && !ground.falls_away(at, at + way * close, 0.0)) continue;
        out_to = out_to + Vec3{k_x[k], 0.0f, k_z[k]};
        lip = lip || ground.falls_away(at, at + way * half, 0.0);
    }
    const float l = length(out_to);
    // (A drop on both its sides, a walkway: in from one is out to the other, and here is as good as anywhere.)
    if (!(l > 0.1f)) return v;
    const Vec3 n = out_to * (1.0f / l);
    // (Two together point between them: at a corner that is over the edge as well, at the mouth of a walkway that
    // lies aslant it is the way in, and stepping back from it nobody got on.)
    const double between = look * 1.5;
    if (l > 1.1f && !ground.falls_away(at, at + DVec3{static_cast<double>(n.x), 0.0, static_cast<double>(n.z)} * between, 0.0)) return v;
    on_lip = on_lip || lip;
    const float in = std::min(0.3f * speed, 0.5f), across = dot(v, n);
    const Vec3 kept = across > -in ? v - n * (across + in) : v;
    const float fast = length(kept);
    return fast > speed && fast > 0.0f ? kept * (speed / fast) : kept;
}

// From the straight way to the corner it walks to (from the one before) to where it is.
static Vec3 off_line(const DVec3& at, std::span<const DVec3> path, usize corner) {
    if (corner == 0 || corner >= path.size()) return {};
    const DVec3 &a = path[corner - 1], &b = path[corner];
    const double dx = b.x - a.x, dz = b.z - a.z, l2 = dx * dx + dz * dz;
    const double t = l2 > 1e-12 ? std::clamp(((at.x - a.x) * dx + (at.z - a.z) * dz) / l2, 0.0, 1.0) : 0.0;
    return {static_cast<float>(at.x - a.x - dx * t), 0.0f, static_cast<float>(at.z - a.z - dz * t)};
}

Steering PathFollower::steer(const DVec3& at, std::span<const Neighbour> near, const FollowSettings& settings, const Ground* ground) {
    const FollowSettings d;
    // (Up to a giant's: a thousand times a person's.)
    const float speed = clean(settings.speed, 0.0f, 100.0f, d.speed);
    const float radius = clean(settings.radius, 0.05f, 1000.0f, d.radius);
    const float corner = clean(settings.corner, 0.05f, 1000.0f, d.corner);
    const float arrive = clean(settings.arrive, 0.01f, 1000.0f, d.arrive);
    const float slow = clean(settings.slow, 0.0f, 5000.0f, d.slow);
    const float avoid = clean(settings.avoid, 0.0f, 2000.0f, d.avoid);
    const float pack = std::isfinite(settings.pack) ? std::max(settings.pack, 0.0f) : d.pack;
    const double gather = std::isfinite(settings.gather) ? static_cast<double>(std::max(settings.gather, 0.0f)) : static_cast<double>(d.gather);
    Steering out;
    const bool looks = settings.look || !m_round;
    m_round = false;
    if (m_path.empty() || !std::isfinite(at.x) || !std::isfinite(at.z)) {
        out.arrived = m_path.empty();
        return out;
    }
    // On to the next corner once near this one, or past it (beyond it
    // along the way it was walked to: a hairpin is walked round, not cut).
    const auto elsewhere = [&](const DVec3& p) { return settings.storey > 0.0f && std::fabs(at.y - p.y) > static_cast<double>(settings.storey); };
    while (m_corner + 1 < m_path.size()) {
        const DVec3& c = m_path[m_corner];
        if (elsewhere(c)) break;
        const DVec3& prev = m_corner > 0 ? m_path[m_corner - 1] : c;
        const double past = (at.x - c.x) * (c.x - prev.x) + (at.z - c.z) * (c.z - prev.z);
        const double off = flat_distance(at, c);
        // (Its first corner, walked up to for being caught where it stands: a hand's width from there may be caught yet.)
        if (off > (m_corner > 0 ? static_cast<double>(corner) : std::max(k_right_on, static_cast<double>(speed) / 60.0)) && !(past > 0.0)) break;
        // (Shoved past it to one side, or round it too soon, the way on may lead over a drop, as at the mouth
        // of a bridge, or into a door's jamb: up to the corner itself, then.)
        // (Right over it, or under it, on a flight of stairs it stands beside: not there yet either.)
        const DVec3& next = m_path[m_corner + 1];
        if (ground != nullptr && (off > (std::fabs(next.y - at.y) > k_beside_corner ? k_right_on : k_on_corner) || std::fabs(at.y - c.y) > k_beside_corner)) {
            const double way = flat_distance(at, next), look = std::min(way, k_corner_look);
            const DVec3 on = way > 1e-6 ? at + DVec3{next.x - at.x, 0.0, next.z - at.z} * (look / way) : at;
            if (way > 1e-6 && (ground->falls_away(at, on, 0.0) || ((off <= static_cast<double>(corner) || std::fabs(next.y - at.y) > k_beside_corner) && ground->in_the_way(at, on)))) break;
        }
        ++m_corner;
        m_off = false;
        m_back = 0;
    }
    const DVec3& corner_target = m_path[m_corner];
    if (m_off && ground != nullptr) { // (free with a hand's width to spare on both sides: no more to go back to its line for)
        const double wx = corner_target.x - at.x, wz = corner_target.z - at.z, l = flat_length(wx, wz);
        bool held = false;
        for (const double aside : {0.0, 0.2, -0.2}) {
            const DVec3 by = l > 1e-6 ? DVec3{-wz / l * aside, 0.0, wx / l * aside} : DVec3{};
            held = held || ground->in_the_way(at + by, DVec3{corner_target.x, at.y, corner_target.z} + by);
        }
        if (!held) {
            m_off = false;
            m_back = 0;
        }
    }
    const double left_along = remaining(at);
    const bool last = m_corner + 1 == m_path.size() && !elsewhere(m_path.back());
    const double to_end = flat_distance(at, m_path.back());
    if (last && to_end <= arrive) {
        out.arrived = true;
        return out;
    }
    const auto kept_on = [&](const Vec3& v) { return ground != nullptr ? back_from_drop(at, v, radius, speed, *ground, out.on_lip) : v; };
    // Others of its crowd (sent to the same spot, come to rest) stand on its end or in its way to it: it
    // goes to a free place beside one of them instead (six round each, a hand's width clear) and
    // stops there, so a crowd gathers round its spot row on row. The place nearest the end of those
    // it can walk straight to between them and that no other of the crowd still walking is nearer
    // to (else several shove for one place, and none of them comes to rest), no farther out than
    // `gather`. With no such place in sight it walks round the crowd until one is.
    // (One walking past, or standing for something else, holds nothing up: `in_line`.) Only within
    // `pack` of the end: a path that is a stretch of a longer way is not ended by one standing in it.
    DVec3 goal = m_path.back();
    bool beside = false, rounding = false;
    if (last && to_end <= static_cast<double>(pack)) {
        // Those standing (in the way, whoever they are), and those of the crowd still walking.
        struct Body {
            double x, z, touching; // from it to one, middle to middle
            bool crowd;            // come to rest where this one is going
        };
        Body standing[k_max_near], walking[k_max_near];
        usize stands = 0, walks = 0;
        const DVec3 end = goal;
        const auto square = [](double x, double z) { return x * x + z * z; };
        // (Against a wall, or in a corner, a crowd as many reaches up to twice as far out.)
        const double reach = 2.5 * gather;
        for (const Neighbour& n : near) {
            if (!std::isfinite(n.position.x) || !std::isfinite(n.position.z)) continue;
            const Body b{n.position.x, n.position.z, static_cast<double>(radius + clean(n.radius, 0.0f, 1000.0f, d.radius)), !n.in_line};
            if (!(length(n.velocity) > 0.1f)) {
                if (stands < k_max_near) standing[stands++] = b;
            } else if (b.crowd && walks < k_max_near) {
                walking[walks++] = b;
            }
        }
        // One standing on the straight way to (cx, cz), or there itself. (Touching one already, it walks
        // off along it or away from it.)
        const auto blocks = [&](const Body& b, double cx, double cz) {
            const double clear = b.touching - 0.02;
            if (square(cx - b.x, cz - b.z) < clear * clear) return true;
            const double wx = cx - at.x, wz = cz - at.z, nx = b.x - at.x, nz = b.z - at.z;
            const double w2 = square(wx, wz), on = nx * wx + nz * wz;
            if (on <= 0.0 || w2 < 1e-12) return false; // (behind it)
            const double along = std::min(on / w2, 1.0);
            const double off2 = square(nx - wx * along, nz - wz * along);
            if (off2 >= clear * clear) return false;
            const double room = std::min(clear, std::sqrt(square(nx, nz)) - 0.01);
            return room > 0.0 && off2 < room * room;
        };
        const auto of_crowd = [&](const Body& b) { return b.crowd && square(b.x - end.x, b.z - end.z) <= (reach + b.touching) * (reach + b.touching); };
        bool taken = false;
        for (usize k = 0; k < stands && !taken; ++k) taken = of_crowd(standing[k]) && blocks(standing[k], end.x, end.z);
        // (Behind a wall from it still, shoved off its line at the doorway: on by its line, not round them, and until it
        // is on it again, or at the door's jamb it turns to and fro.)
        if (taken && ground != nullptr && (m_off || ground->in_the_way(at, {end.x, at.y, end.z}))) taken = false;
        if (taken) {
            // (cos and sin of 0, 60 ... 300 degrees: places beside one another's make rows.)
            static constexpr double k_cos[6] = {1.0, 0.5, -0.5, -1.0, -0.5, 0.5};
            static constexpr double k_sin[6] = {0.0, 0.8660254037844386, 0.8660254037844386, 0.0, -0.8660254037844386, -0.8660254037844386};
            struct Place {
                double score, x, z;
                bool operator<(const Place& o) const { return score > o.score; } // (a heap: the least first)
            };
            Place places[6 * k_max_near];
            usize found = 0;
            double edge = 0.0;
            for (usize k = 0; k < stands; ++k) {
                const Body& b = standing[k];
                if (!of_crowd(b)) continue;
                const double apart = b.touching + static_cast<double>(k_beside);
                edge = std::max(edge, std::sqrt(square(b.x - end.x, b.z - end.z)) + apart);
                if (!looks) continue;
                for (int r = 0; r < 6; ++r) {
                    const double x = b.x + apart * k_cos[r], z = b.z + apart * k_sin[r];
                    const double out2 = square(x - end.x, z - end.z);
                    if (out2 > gather * gather) continue;
                    // (The nearest the end; of two as near, the one nearer itself: not round the crowd for a hair.)
                    places[found++] = {std::sqrt(out2) + 0.05 * std::sqrt(square(x - at.x, z - at.z)), x, z};
                }
            }
            // Free, in sight past those standing, with no wall, ledge or bank on the way, and nobody else's: no other
            // of the crowd still walking is nearer to it, or is all but on it and nearer the end (two face to
            // face, each after a place in the other's way, do not hold each other off).
            const auto free = [&](const Place& c) {
                for (usize k = 0; k < stands; ++k) {
                    if (blocks(standing[k], c.x, c.z)) return false;
                }
                const double away2 = square(c.x - at.x, c.z - at.z);
                for (usize k = 0; k < walks; ++k) {
                    const Body& b = walking[k];
                    const double its2 = square(c.x - b.x, c.z - b.z);
                    if (its2 < away2 || (its2 < b.touching * b.touching && square(b.x - end.x, b.z - end.z) < to_end * to_end)) return false;
                }
                return ground == nullptr || (!ground->falls_away(at, {c.x, at.y, c.z}, static_cast<double>(radius)) && !ground->in_the_way(at, {c.x, at.y, c.z}));
            };
            std::make_heap(places, places + found);
            for (usize n = found; n > 0 && !beside; --n) {
                std::pop_heap(places, places + n);
                if (!free(places[n - 1])) continue;
                goal = {places[n - 1].x, end.y, places[n - 1].z};
                beside = true;
            }
            if (beside) {
                out.beside = true;
                if (flat_distance(at, goal) <= static_cast<double>(std::min(arrive, std::max(k_beside_arrive, 0.28f * radius)))) {
                    out.arrived = true;
                    return out;
                }
            } else {
                // Shut in among them, up against three or more, no farther out than one may stand: that is a place.
                usize against = 0;
                for (usize k = 0; k < stands; ++k) {
                    const double by = standing[k].touching + static_cast<double>(k_beside);
                    if (of_crowd(standing[k]) && square(standing[k].x - at.x, standing[k].z - at.z) < by * by) ++against;
                }
                if (against >= 3 && to_end <= gather) {
                    const Vec3 in = kept_on({});
                    out.arrived = !out.on_lip;
                    if (out.on_lip) out.velocity = in;
                    return out;
                }
                // Round it, clear of those standing, the way it is already going (at first the side it comes on).
                const double bearing = std::atan2(at.z - end.z, at.x - end.x);
                if (m_side == 0) {
                    const DVec3& from = m_path[m_path.size() > 1 ? m_path.size() - 2 : 0];
                    const double cross = (from.x - end.x) * (at.z - end.z) - (from.z - end.z) * (at.x - end.x);
                    m_side = cross < 0.0 ? i8{-1} : i8{1};
                }
                const double on = bearing + static_cast<double>(m_side) * 0.6;
                goal = {end.x + edge * std::cos(on), end.y, end.z + edge * std::sin(on)};
                rounding = m_round = true;
                out.rounding = true;
                // (Not off a ledge, nor into the water: it waits there to be turned round.)
                const double way = flat_distance(at, goal), look = std::min(way, 2.0 * static_cast<double>(radius) + 0.25);
                if (ground != nullptr && way > 1e-6 && ground->falls_away(at, at + DVec3{goal.x - at.x, 0.0, goal.z - at.z} * (look / way), 0.0)) {
                    out.velocity = kept_on({});
                    return out;
                }
            }
        }
    }
    DVec3 target = beside || rounding ? goal : corner_target;
    bool back_on = false; // back to where it was to come off a flight of stairs: over treads, whatever lies past them
    // Pushed off its line (round another, say) the straight way there may lead into the wall beside a doorway the line
    // goes through: back to the line first.
    if (ground != nullptr && !beside && !rounding) {
        const Vec3 off = off_line(at, m_path, m_corner);
        const double by = static_cast<double>(length(off)), way = flat_distance(at, target), look = std::min(way, k_corner_look);
        const auto over_side = [&](const DVec3& to) { // (off a flight of stairs too soon, its open side is a drop)
            const double off_by = flat_distance(at, to), as_far = std::min(off_by, static_cast<double>(radius) + 0.25);
            return off_by > 1e-6 && ground->falls_away(at, at + DVec3{to.x - at.x, 0.0, to.z - at.z} * (as_far / off_by), 0.0);
        };
        const bool side = m_corner > 0 && flat_distance(at, m_path[m_corner - 1]) > k_right_on && std::fabs(target.y - at.y) > k_beside_corner && over_side(target);
        if (way > 1e-6 && (side || (m_off && by > k_on_line) || (by > static_cast<double>(radius) && ground->in_the_way(at, at + DVec3{target.x - at.x, 0.0, target.z - at.z} * (look / way))))) {
            // (All the way: where the way there is only just free it would turn, and be in its way again.)
            // (A little farther on along it, or as far back as it is seen from here.)
            const DVec3& start = m_path[m_corner - 1];
            const double along = flat_distance(start, corner_target), here = flat_distance(start, at - DVec3{static_cast<double>(off.x), 0.0, static_cast<double>(off.z)});
            // (From beside a flight of stairs as far as where it was to come off it.)
            const double back_by[6] = {-0.5 * by, 0.0, 0.5 * by, by, 2.0 * by, along};
            bool found = false;
            // (Never nearer than it has gone back for already: just free of a door's jamb the one or the other is, from step to step.)
            for (int k = m_back; k < (side ? 6 : 5) && !found; ++k) {
                const double t = along > 1e-6 ? std::clamp((here - back_by[k]) / along, 0.0, 1.0) : 0.0;
                target = {start.x + (corner_target.x - start.x) * t, corner_target.y, start.z + (corner_target.z - start.z) * t};
                const bool clear = !ground->in_the_way(at, {target.x, at.y, target.z});
                back_on = side && clear && k == 5; // (its feet hung on the edge of a tread, the foot of the stairs looks as deep as their side)
                found = clear && !(side && over_side(target));
                if (found) m_back = k;
            }
            m_off = true;
            if (!found) m_back = 0;
            // (Shoved up onto the stairs again after it was off them: the way to the corner before leads off them again.)
            if (!found && !back_on && m_corner > 1 && std::fabs(start.y - at.y) > k_beside_corner) --m_corner;
        } else {
            m_off = false;
            m_back = 0;
        }
    }
    const double left = beside || rounding ? flat_distance(at, goal) : left_along;
    const double tx = target.x - at.x, tz = target.z - at.z;
    const double tl = flat_length(tx, tz);
    Vec3 dir = tl > 1e-6 ? Vec3{static_cast<float>(tx / tl), 0.0f, static_cast<float>(tz / tl)} : Vec3{};
    float want = speed;
    if (slow > 0.0f && left < slow && !rounding) want = speed * std::max(0.25f, static_cast<float>(left / slow));
    bool give_way = false;
    // Others near: the nearest few, by distance.
    struct Near {
        double d;
        const Neighbour* n;
    };
    Near nearest[k_max_neighbours];
    usize count = 0;
    for (const Neighbour& n : near) {
        if (!std::isfinite(n.position.x) || !std::isfinite(n.position.z)) continue;
        // (Its way to a place beside them is clear of those standing: it walks up to them.)
        if (beside && !(length(n.velocity) > 0.1f)) continue;
        // (Close to where it stops, those of its crowd farther from there give way, not it: else all hold each other off.)
        const double dist = flat_distance(at, n.position);
        if (last && !rounding && !n.in_line && left < static_cast<double>(slow)) {
            const double its = flat_distance(n.position, target);
            if (its > left) continue;
            // (... and it, up against one nearer, eases off: not both shoved off the spot for good.)
            if (length(n.velocity) > 0.1f && dist < static_cast<double>(radius + clean(n.radius, 0.0f, 1000.0f, d.radius)) + 0.05) give_way = true;
        }
        const float reach = radius + clean(n.radius, 0.0f, 1000.0f, d.radius) + avoid;
        if (dist > reach || dist < 1e-9) continue;
        if (count < k_max_neighbours) {
            nearest[count++] = {dist, &n};
        } else {
            const auto far = std::max_element(nearest, nearest + count, [](const Near& a, const Near& b) { return a.d < b.d; });
            if (dist < far->d) *far = {dist, &n};
        }
    }
    if (give_way) want *= 0.2f;
    Vec3 push{};
    bool stood_ahead = false; // one standing is in the way: stepped round, whatever that takes
    for (usize k = 0; k < count; ++k) {
        const Neighbour& n = *nearest[k].n;
        const double dist = nearest[k].d;
        const float touching = radius + clean(n.radius, 0.0f, 1000.0f, d.radius);
        const Vec3 away{static_cast<float>((at.x - n.position.x) / dist), 0.0f, static_cast<float>((at.z - n.position.z) / dist)};
        // Closer is stronger: 1 at touching (more inside it), 0 at the edge of `avoid`.
        const float w = avoid > 0.0f ? std::clamp(1.0f - (static_cast<float>(dist) - touching) / avoid, 0.0f, 2.0f) : 0.0f;
        push = push + away * w;
        // One ahead, coming at it or slower: step to the right of it (both
        // do, so two meeting pass left side to left side).
        const float ahead = -dot(away, dir);
        if (ahead > 0.0f && w > 0.0f && !(length(n.velocity) > 0.1f)) stood_ahead = true;
        if (ahead > 0.3f) {
            const Vec3 right{-dir.z, 0.0f, dir.x};
            const float closing = dot(n.velocity - dir * want, dir * -1.0f);
            if (closing > -0.1f) push = push + right * (w * ahead);
        }
    }
    // Near the end, others are pushed off less (else two crowding it each
    // hold the other off; their bodies keep them apart).
    if (last && !rounding && slow > 0.0f) push = push * std::clamp(static_cast<float>((beside ? left : to_end) / slow), 0.3f, 1.0f);
    Vec3 v = dir * want + push * std::max(want, 0.5f);
    const float vl = length(v);
    if (vl > speed && vl > 0.0f) v = v * (speed / vl);
    // However it is pushed about it gets on: several in a line along a wall, each stepping aside into
    // it and back from the one before, would all stand there for good. (Not at one standing.)
    const float on = dot(v, dir), least = k_least_on * want;
    if (on < least && !stood_ahead) {
        const Vec3 side = v - dir * on;
        const float across = length(side), most = std::sqrt(std::max(speed * speed - least * least, 0.0f));
        v = dir * least + side * (across > most ? most / across : 1.0f);
    }
    // Nor is it pushed off the ground there is to walk on (a ledge, a bank).
    // (By itself too: pushed aside earlier, its straight way may cross a gap now.)
    if (ground != nullptr && tl > 1e-6) {
        const double look = std::min(static_cast<double>(radius) + 0.25, tl);
        const auto off_ground = [&](const Vec3& way) {
            const double l = static_cast<double>(length(way));
            return l > 1e-6 && ground->falls_away(at, at + DVec3{static_cast<double>(way.x), 0.0, static_cast<double>(way.z)} * (look / l), 0.0);
        };
        const bool off = !back_on && off_ground(v);
        if (off) {
            v = dir * std::min(want, speed);
            if (off_ground(v)) {
                // Its way cuts a corner of the drop (a map's ground reaches a little past the real edge): along
                // the edge, the side its way leads to, until it is past.
                Vec3 out_to{};
                // (Cornerwise too: of an edge that lies aslant those four may see nothing, and it stood there for good.)
                constexpr float k_slant = 0.70710678f;
                static constexpr Vec3 k_ways[8] = {{1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f}, {k_slant, 0.0f, k_slant}, {k_slant, 0.0f, -k_slant}, {-k_slant, 0.0f, k_slant}, {-k_slant, 0.0f, -k_slant}};
                for (const Vec3& axis : k_ways) {
                    const double by = static_cast<double>(radius) + 0.3;
                    if (ground->falls_away(at, at + DVec3{static_cast<double>(axis.x) * by, 0.0, static_cast<double>(axis.z) * by}, 0.0)) out_to = out_to + axis;
                }
                const float ol = length(out_to);
                const Vec3 n = ol > 0.1f ? out_to * (1.0f / ol) : dir;
                const Vec3 along = dir - n * dot(dir, n);
                const float al = length(along);
                v = al > 1e-3f ? along * (0.6f * std::min(want, speed) / al) : Vec3{};
                if (off_ground(v)) v = {};
            }
        }
        if (off || count > 0) v = kept_on(v); // (alone it goes as near an edge as its way does)
        // Beside its way (pushed there, or never quite on it) that says nothing of the ground it is on: with a
        // drop farther out it comes in.
        const Vec3 out_by = off_line(at, m_path, m_corner);
        const float far_out = length(out_by);
        if (far_out > radius) {
            const Vec3 n = out_by * (1.0f / far_out);
            const double by = static_cast<double>(radius) + 0.15;
            const float in = std::min(0.3f * speed, 0.5f), across = dot(v, n);
            if (across > -in && ground->falls_away(at, at + DVec3{static_cast<double>(n.x) * by, 0.0, static_cast<double>(n.z) * by}, 0.0)) {
                v = v - n * (across + in);
                const float fast = length(v);
                if (fast > speed) v = v * (speed / fast);
            }
        }
    }
    out.velocity = {v.x, 0.0f, v.z};
    return out;
}

} // namespace giant::nav
