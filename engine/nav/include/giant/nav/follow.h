// Following a path (nav.h's PathSearch) as a person walks it: towards the
// next corner at a walking speed, slowing to stop at the end, and keeping
// clear of others walking near (each steers a little to its right of one
// coming at it, and away from any too close), so a crowd passes in a
// corridor without a planner of its own. Pure: the caller moves the walker
// (a physics character) with the velocity, and says where it is now.
//
//   nav::PathFollower f;
//   f.set_path(search.path());
//   const nav::Steering s = f.steer(position, neighbours, settings); // each step
//   character.velocity = s.velocity;
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <cmath>
#include <span>
#include <vector>

namespace giant::nav {

struct FollowSettings {
    float speed = 1.4f;         // metres a second (a walk; 3 a jog; 6 a run)
    float radius = 0.35f;       // the walker's own, kept from others' (theirs added)
    float corner = 0.6f;        // metres from a corner it turns for the next
    float arrive = 0.25f;       // metres from the end it stops
    float slow = 1.2f;          // metres from the end it starts to slow
    float avoid = 1.5f;         // metres past touching others are steered round
    // Metres from the end within which others of its crowd standing on it send it to the free place
    // beside them nearest the end (0: never: it walks on at its end whoever stands there).
    float pack = 1.0e9f;
    // ... and how far from the end such a place may be (`gather_radius`): with none so near in sight it
    // walks round the crowd to its open side. One standing farther out than that is not of the crowd at
    // the end: stepped round.
    float gather = 3.0f;
    // Whether one going round the crowd looks for a place this time (a long look: one that asks each
    // step can leave it to every few of them; one not going round it always looks).
    bool look = true;
    // Metres over or under it from which a corner, or the end, is on another floor (0: heights are not looked
    // at: a swimmer is far over its way's bed): not come to, however near it is seen from above.
    float storey = 0.0f;
};
// How long (x, z) is across the ground. (std::hypot guards against numbers no world has, at twice the time, and a
// walker among others measures hundreds a step.)
inline double flat_length(double x, double z) { return std::sqrt(x * x + z * z); }
inline float flat_length(float x, float z) { return std::sqrt(x * x + z * z); }
inline constexpr float k_beside = 0.1f;        // metres clear of one standing a place beside it is
inline constexpr float k_beside_arrive = 0.1f; // metres from such a place it stops (or `arrive`, if less)
// Metres from the spot a crowd standing round it reaches once one more of `radius` has joined, each
// with its own room and row on row: `room` is the sum of `room_of` over those standing there. One that
// has walked round it for `waited` seconds at `speed`, a lap and more, and found no place that near
// (a wall takes up a side) is let stand farther out, bit by bit.
double room_of(float radius);
double gather_radius(double room, float radius, float speed, double waited);

// Whether the ground falls away on the straight way from one point to another: off a ledge (more than
// the map's step down), into water that is swum, or where there is none. (Walls do not count, nor
// ground whose tiles are not built yet. `into_water`: whether it was that.)
class NavMap;
bool drops_away(const NavMap& map, const DVec3& from, const DVec3& to, bool* into_water = nullptr);

// What walkers stand on, for the follower to ask: whether it falls away on the straight way from `from`
// (where one stands) to `to`, or within `round` metres of `to`.
struct Ground {
    virtual ~Ground() = default;
    virtual bool falls_away(const DVec3& from, const DVec3& to, double round) const = 0;
    // Whether something stands in that way (a door's jamb).
    virtual bool in_the_way(const DVec3&, const DVec3&) const { return false; }
    // Whether it was held up on a walkway, the drop at `to` one side of it: nearer that edge, then, to get by others.
    virtual bool squeezes_by(const DVec3&, const DVec3&) const { return false; }
};
// Whether the straight way from `from` (where one stands, near a wall perhaps) to `to` leads over a sample one does
// not stand on, or up more than a step.
bool walled(const NavMap& map, const DVec3& from, const DVec3& to);
// What it stands on as a map has it (which may have ground a little past the edge of what is stood on: looked at that much wider).
struct MapGround final : Ground {
    explicit MapGround(const NavMap& m) : map(m) {}
    bool falls_away(const DVec3& from, const DVec3& to, double round) const override;
    bool in_the_way(const DVec3& from, const DVec3& to) const override { return walled(map, from, to); }
    const NavMap& map;
};

// Another walker near.
struct Neighbour {
    DVec3 position{};
    Vec3 velocity{};
    float radius = 0.35f;
    // Not of this one's crowd (sent somewhere else, or standing still for now without having come to
    // rest): steered round as any other, but no place beside it is taken as the crowd's, and its
    // standing on one's end does not end one's walk (`pack`).
    bool in_line = false;
};

// One at `at`, going at `v`, back from a drop closer than its own width to one side (a ledge it was pushed
// up to): never nearer, and a step in, no faster than `speed`. A drop on both sides (a narrow bridge) leaves
// `v` as it is. `on_lip`: whether one is within half its width: no place to stop.
Vec3 back_from_drop(const DVec3& at, const Vec3& v, float radius, float speed, const Ground& ground, bool& on_lip);

struct Steering {
    Vec3 velocity{}; // over the ground (y 0)
    bool arrived = false;
    bool beside = false;   // its end is crowded: to a free place beside those standing round it
    bool rounding = false; // its end is crowded and no place is in sight: on round the crowd
    bool on_lip = false;   // a drop right beside it (less than half its width off): no place to stop, it steps in
};

class PathFollower {
public:
    // Corners (PathSearch::path): the first where it starts. `from_first`: walked up to first as well, not
    // straight on from where it stands (for one caught on something beside it: the first is clear of all).
    void set_path(std::vector<DVec3> path, bool from_first = false);
    void clear() { m_path.clear(); m_corner = 0; m_side = 0; m_back = 0; m_round = m_off = false; }
    // The velocity to walk at, from `at` (its feet), keeping clear of `near`
    // (at most the few nearest are looked at: rule 9).
    // `ground`: what it walks on, if it is to be looked at: no place beside others and no way round them
    // is taken where it falls away (a ledge, a bank), and it is not pushed off it.
    Steering steer(const DVec3& at, std::span<const Neighbour> near, const FollowSettings& settings, const Ground* ground = nullptr);
    // Kept from going round a crowd the way it is (a wall): the other way round from now on.
    void turn_round() { m_side = m_side > 0 ? i8{-1} : i8{1}; }
    // Sent somewhere else: round the crowd there by the side it comes on.
    void forget_side() { m_side = 0; }
    const std::vector<DVec3>& path() const { return m_path; }
    usize corner() const { return m_corner; } // the one walked to now
    bool empty() const { return m_path.empty(); }
    // Metres left along the path from `at`.
    double remaining(const DVec3& at) const;

    static constexpr usize k_max_neighbours = 8;
    static constexpr usize k_max_near = 64; // of `near`, looked at for a place beside those standing

private:
    std::vector<DVec3> m_path;
    usize m_corner = 0;
    i8 m_side = 0; // the way round a crowd it took (1 or -1; 0: none yet)
    bool m_round = false; // it went round one the last time
    bool m_off = false;   // on its way back to its line, off which something is in its way
    int m_back = 0;       // ... and how far back along it, of the places tried
};

} // namespace giant::nav
