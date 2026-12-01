// Skinned meshes with levels of detail: how far a pose moves the mesh from
// bind (its LOD spheres, at bind, widen by that), and the finest depth a
// view can draw (the pose pass skips finer ones).
#pragma once
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"

#include "giant/core/math.h"
#include "giant/render/renderer.h"

#include <span>
#include <utility>
#include <vector>

namespace giant::render {

// The most any vertex moves from bind under a pose: `matrices` holds 12
// floats per joint (3 rows of the 3x4, bind space to the mesh's),
// `joint_spheres` 4 per joint (the bind-space sphere around the vertices
// the joint moves; radius < 0: none). A vertex blends its joints with
// weights summing to one, so it moves no further than its farthest joint
// would move it alone: |(A - I) c + t| + |A - I| r over the joint's sphere,
// with the Frobenius norm over the spectral one (larger, so safe). A huge
// finite number when a number is not finite (never NaN in the cut).
// It bounds where things go, not how a pose bends them: errors stay the
// bind pose's (a stretched joint or a coarse triangle across a bent joint
// can look further off than the threshold, though the cut stays whole).
float pose_reach(std::span<const float> matrices, std::span<const float> joint_spheres);

// The most morph targets move a vertex further, posed: morphs add
// sum(weight * delta) to a bind vertex before skinning, and a joint moves
// that by its 3x3 A (|A|_2 <= sqrt(|A|_1 |A|_inf) bounds it), so at most
// that bound's largest over the joints moving any vertex times
// sum(|weight| * morph_max). 0 with no
// morphs; a huge finite number when a number is not finite.
float morph_reach(std::span<const float> matrices, std::span<const float> joint_spheres,
                  std::span<const float> weights, std::span<const float> morph_max);

// The ball in the world round what a joint moves: its bind-space sphere
// (`sphere`, 4 floats; radius < 0: none) as the joint matrix `matrix` (12
// floats) poses it and an instance at `position`, turned by `rotation` and
// sized by `scale`, places it. Its radius is the sphere's, plus `more`
// bind-space units (what morph targets add), times the most the joint and
// the instance together stretch a length (so shear and uneven scales are
// covered). None when a number is not finite.
SkinBall skin_ball(const float* matrix, const float* sphere, const DVec3& position, const Quat& rotation,
                   const Vec3& scale, float more = 0.0f);

// Every joint's ball (`out` sized to the joints), as skin_ball; `more` per joint (short: 0).
void skin_balls(std::span<const float> matrices, std::span<const float> joint_spheres, std::span<const float> more,
                const DVec3& position, const Quat& rotation, const Vec3& scale, std::vector<SkinBall>& out);

// Which joints share triangles: per joint, the others weighing on any vertex of a triangle
// it weighs on (`joints` of them at 4 a vertex, with their `weights`, 0: not used; `indices`
// in threes, every level's), as lists one after another: joint j's are beside[first[j]] to
// beside[first[j + 1]]. A vertex blended between joints lies between where each alone would
// put it, and a triangle between its vertices, so what a joint's move changes lies within
// the boxes round its ball and its neighbours' (moved_balls). Over k_max_beside_joints
// joints: none made (`first` empty).
inline constexpr u32 k_max_beside_joints = 4096;
void joints_beside(std::span<const u16> joints, std::span<const u8> weights, std::span<const u32> indices, u32 joint_count,
                   std::vector<u32>& first, std::vector<u32>& beside);

// Which balls moved. A ball of `now` counts as moved when anything it holds
// may be more than `slack` from where it was with the one `kept`: its
// centre's move, plus how far the change of its 3x3 takes a point of its
// sphere (a turn in place), plus its radius's change, plus what morph
// targets moved since (`step`, per joint, bind-space units this call adds
// to the kept ball's drift; short: 0); or when it came or went. Each gives
// two boxes, appended to `dirty`: one round where it and its neighbours
// (joints_beside; none given: itself alone) were, one round where they
// are, both grown by the slack (what was drawn lies within a slack of the
// kept ball); and `kept` takes it. The others stay as kept, so slow drift
// adds up and is seen once it passes the slack. More than `most_boxes`:
// one box round them all. Returns how many moved. `kept` of another size
// is replaced whole (every ball there counts as moved, one box round them
// all). `before` is scratch.
u32 moved_balls(std::vector<SkinBall>& kept, std::span<const SkinBall> now, double slack, std::span<const double> step,
                std::span<const u32> first, std::span<const u32> beside, u32 most_boxes, std::vector<SkinBall>& before,
                std::vector<std::pair<DVec3, DVec3>>& dirty);

// Per depth: a sphere around every non-terminal group's simplified sphere
// of that depth, with their largest error (error < 0: the depth has none).
// A depth's clusters are drawn only where its group projects over the
// threshold; terminal groups are always drawn where reached (and always
// posed), so they are left out (their error is infinite: they would make
// every depth look needed at any distance).
std::vector<geometry::LodBounds> depth_bounds(const geometry::ClusterMesh& mesh);

// The finest depth `view` may draw of non-terminal groups: the first whose
// depth_bounds project over the threshold; the coarsest depth when none
// does. Finer depths have no non-terminal cluster in the cut
// (select_clusters); the frustum is not looked at.
u32 finest_depth(std::span<const geometry::LodBounds> depths, const geometry::LodView& view);

} // namespace giant::render
