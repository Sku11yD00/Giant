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
};
inline constexpr float k_beside = 0.1f;        // metres clear of one standing a place beside it is
inline constexpr float k_beside_arrive = 0.1f; // metres from such a place it stops (or `arrive`, if less)
// Metres from the spot a crowd standing round it reaches once one more of `radius` has joined, each
// with its own room and row on row: `room` is the sum of `room_of` over those standing there. One that
// has walked round it for `waited` seconds at `speed`, a lap and more, and found no place that near
// (a wall takes up a side) is let stand farther out, bit by bit.
double room_of(float radius);
double gather_radius(double room, float radius, float speed, double waited);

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

struct Steering {
    Vec3 velocity{}; // over the ground (y 0)
    bool arrived = false;
    bool beside = false;   // its end is crowded: to a free place beside those standing round it
    bool rounding = false; // its end is crowded and no place is in sight: on round the crowd
};

class PathFollower {
public:
    // Corners (PathSearch::path): the first where it starts.
    void set_path(std::vector<DVec3> path);
    void clear() { m_path.clear(); m_corner = 0; m_side = 0; }
    // The velocity to walk at, from `at` (its feet), keeping clear of `near`
    // (at most the few nearest are looked at: rule 9).
    Steering steer(const DVec3& at, std::span<const Neighbour> near, const FollowSettings& settings);
    // Kept from going round a crowd the way it is (a wall): the other way round from now on.
    void turn_round() { m_side = m_side > 0 ? i8{-1} : i8{1}; }
    const std::vector<DVec3>& path() const { return m_path; }
    usize corner() const { return m_corner; } // the one walked to now
    bool empty() const { return m_path.empty(); }
    // Metres left along the path from `at`.
    double remaining(const DVec3& at) const;

    static constexpr usize k_max_neighbours = 8;

private:
    std::vector<DVec3> m_path;
    usize m_corner = 0;
    i8 m_side = 0; // the way round a crowd it took (1 or -1; 0: none yet)
};

} // namespace giant::nav
