// Where two convex pieces of a cut thing lie against each other: the plane between them and the patch of
// it both share. Pure maths, safe on a worker.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <span>
#include <utility>
#include <vector>

namespace giant::sim {

// A convex hull with its faces' ways out (unit) and its edges (by corner).
struct HullFaces {
    std::vector<Vec3> corners;
    std::vector<Vec3> normals;
    std::vector<std::pair<u32, u32>> edges;
    float thin = 0.0f; // metres through it where it is thinnest
};
// (In physics.cpp: Jolt's hull builder, which is seen nowhere else. No normals: flat, or too few points.)
HullFaces hull_faces(std::span<const Vec3> corners);

struct HullContact {
    float apart = 0.0f; // metres between them at least (under 0: how deep they are in each other)
    float area = 0.0f;  // square metres shared (0: an edge or a corner at most)
    Vec3 at{};          // the patch's middle
    u8 axis = 1;        // the axis nearest the way through it
    // Along the other two axes (as they run in the patch), a rectangle as big as it and as long for its width.
    float wide[2] = {}; // (axis + 1) % 3, (axis + 2) % 3
};
// Seen `near` apart at most; farther, only `apart` is told.
HullContact hull_contact(const HullFaces& a, const HullFaces& b, float near);

} // namespace giant::sim
