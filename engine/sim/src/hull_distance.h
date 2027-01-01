#pragma once

#include "giant/core/math.h"

#include <span>

namespace giant::sim {

// How far `from` is from the smallest convex shape around `corners`, each times `scale` (0: in it).
// (In physics.cpp: Jolt's own search, which is seen nowhere else.)
float distance_to_hull(std::span<const Vec3> corners, const Vec3& scale, const Vec3& from);

} // namespace giant::sim
