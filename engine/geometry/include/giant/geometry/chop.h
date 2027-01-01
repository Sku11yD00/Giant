// Chopping a tree (foliage plan, piece 3): the meshes an axe's work shows.
// A trunk is cut at one height, the same for every tree drawn from a mesh
// (k_chop_height in the mesh's space, so each is made once, when the mesh
// is imported, never while playing, rule 9):
//
//   standing, notched   the trunk without the band the notch is in
//                       (ChopMeshes::open), and the band as a ring with a
//                       wedge cut out of it (notches[stage - 1]: its bark,
//                       and the pale wood the cut shows), turned about the
//                       trunk to where the blows came from;
//   chopped down        the stump (the trunk below the cut) with its flat
//                       top, and the trunk above the cut (top) with its
//                       flat foot, which falls.
//
// The wedge opens toward +Z: a level floor at the cut and a face sloping up
// from the back of the cut to the bark, as an axe leaves it, deeper stage by
// stage (sim::Forest::chop counts them).
#pragma once

#include <array>
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <optional>
#include <vector>

namespace giant::geometry {

inline constexpr float k_chop_height = 1.1f; // metres over the mesh's foot: the cut
inline constexpr float k_chop_notch = 0.35f; // metres above it the notch's mouth reaches at most
inline constexpr u32 k_chop_stages = 12;     // as sim::ForestSettings::chop_stages
inline constexpr u32 k_chop_sides = 16;
inline constexpr float k_chop_deepest = 0.85f; // of the trunk's width, the stage before it falls

// The part of a mesh on the side of a plane `normal` points to (dot(p - point, normal) >= 0):
// triangles crossing it end there, their new corners shared along it and put on it. `edges` gets
// each kept triangle's new edge on the plane (two vertices returned: where its outline leaves the kept side, then where it comes back), and
// `from` each triangle returned's triangle of `mesh`, and `edge_from` each edge's, when given.
TriangleMesh clip_by_plane(const TriangleMesh& mesh, const Vec3& point, const Vec3& normal,
                           std::vector<std::array<u32, 2>>* edges = nullptr, std::vector<u32>* from = nullptr,
                           std::vector<u32>* edge_from = nullptr);
// The part of a mesh between two heights (y; an infinite one: no cut that side): triangles
// crossing a cut end there, their new corners shared along it.
TriangleMesh slice_mesh(const TriangleMesh& mesh, float low, float high);
// What of a cut mesh must stay in place at every detail, so its pieces go on meeting (one a vertex,
// k_vertex_locked or 0; for build_clusters and simplify_part): the vertices at either height
// (a trunk's cut edges), or those on an open edge (a notch's band and its wood, a stump).
std::vector<u8> locks_at(const TriangleMesh& mesh, float low, float high, float within = 1e-4f);
std::vector<u8> locks_on_edges(const TriangleMesh& mesh);

// Where a trunk crosses a height: the middle of its outline there and its mean radius, from
// the triangles crossing within `reach` metres of the y axis (then within twice the radius
// found, so a branch passing by does not count). `found` false: nothing crosses.
// `outline`: how far the bark is from the middle round the trunk, k_outline_steps even steps of
// angle from +Z toward +X (a trunk is seldom round: a cut face a circle of the mean radius
// stood out past the bark on one side and short of it on the other); all 0: round, `radius`.
inline constexpr u32 k_outline_steps = 32;
struct TrunkSection {
    Vec3 center{};
    float radius = 0.0f;
    bool found = false;
    std::array<float, k_outline_steps> outline{};
    // The bark's distance from the middle toward `angle` (radians, 0: +Z, toward +X).
    float reach(float angle) const;
};
// `under`: the section a little under it, to follow a trunk that leans (looked for about its
// middle, not the y axis, and about as thick). `alone`, when
// given: whether hardly anything else crosses the height (another limb of a forked trunk).
TrunkSection trunk_section(const TriangleMesh& mesh, float y, float reach = 1.5f, const TrunkSection& under = {}, bool* alone = nullptr);

// The notched band between two sections, `stage` of `stages` deep (1 to stages - 1).
struct NotchMeshes {
    TriangleMesh bark; // the band's outside, but the wedge's mouth
    TriangleMesh wood; // the wedge's floor and sloping face
};
// `yaw`: where the wedge opens (radians from +Z toward +X); the band follows the sections'
// outlines, so one made for a yaw is not another's turned unless the trunk is round.
NotchMeshes make_notch(const TrunkSection& low, const TrunkSection& high, u32 stage, u32 stages = k_chop_stages,
                       u32 sides = k_chop_sides, float yaw = 0.0f);
// The same, its bark the trunk's own: `band` (the trunk between the two sections, as slice_mesh
// gives it) without what the wedge takes, so the bark round a notch is the tree's, shape and
// texture, with no seam where the band meets the trunk above and below.
NotchMeshes make_notch(const TriangleMesh& band, const TrunkSection& low, const TrunkSection& high, u32 stage,
                       u32 stages = k_chop_stages, u32 sides = k_chop_sides, float yaw = 0.0f);
// Whether a section is round enough that a notch's band made for one yaw can be turned to any.
bool round_enough(const TrunkSection& s);
// The ways a notch opens on a trunk that is not round (even steps of yaw; the nearest is drawn).
inline constexpr u32 k_chop_turns = 8;
// A cut trunk's flat end at a section, facing up (a stump's top) or down (a felled trunk's foot).
// Where a point of cut wood lies on an image of the trunk's end grain (growth rings round the
// image's middle): the trunk's middle at (0.5, 0.5) and its bark, round or not, on the circle
// 0.5 / k_grain_margin from it, so the rings follow the trunk's own outline and every cut of one
// trunk (stump, foot, notch) shows the same rings in place.
inline constexpr float k_grain_margin = 1.1f;
TexCoord grain_uv(const TrunkSection& at, const Vec3& p);

TriangleMesh make_cut_face(const TrunkSection& at, bool up, u32 sides = k_chop_sides);

// A trunk's end where it was snapped, not cut: the wood's own splinters standing out of the
// section (up: a stump's; down: the foot of what fell), long at one side where it tore last,
// over the flat face that closes the trunk between them. None reaches farther than
// k_splinter_reach of the trunk's radius.
inline constexpr u32 k_splinters = 30;
inline constexpr float k_splinter_reach = 2.4f;
TriangleMesh make_splinters(const TrunkSection& at, bool up, u32 count = k_splinters);
// What of make_splinters' mesh meets the trunk: the rim of its flat face (the splinters only stand
// on it, so far off they may simplify away).
std::vector<u8> locks_on_face(const TriangleMesh& mesh, u32 sides = k_chop_sides);

// A log to be scaled to its size (radius, length, radius): a cylinder's side 1 in radius along
// y from -0.5 to 0.5 (bark: u once around, v along), and its two flat ends (cut wood).
inline constexpr float k_log_length = 2.0f; // metres: what a felled trunk is cut into
TriangleMesh make_log(u32 sides = k_chop_sides);
TriangleMesh make_log_ends(u32 sides = k_chop_sides);

struct ChopMeshes {
    bool ok = false; // false: the trunk does not cross the cut and the notch's top (nothing made)
    TrunkSection cut;  // at `height`
    TrunkSection over; // at the notch's top
    TriangleMesh open;  // the trunk without the notch's band
    TriangleMesh stump; // the trunk below the cut
    TriangleMesh top;   // the trunk above the cut
    TriangleMesh stump_face;
    TriangleMesh top_face;
    TriangleMesh stump_splinters; // the same two ends where a blow snapped it instead
    TriangleMesh top_splinters;
    // Stage 1 first, stages - 1 of them, opening toward +Z; with `turns` over 1 (a trunk not
    // round) as many again for each further step of yaw (2 pi / turns): [turn * (stages - 1) + stage - 1].
    std::vector<NotchMeshes> notches;
    u32 turns = 1;
};
// A felled trunk that breaks again where it lies (sim::FallenTree::broken): the part between the
// cut and the break, and all above it, with the splintered ends that meet there.
struct BreakMeshes {
    bool ok = false; // false: the trunk has no height fit to break at
    TrunkSection at;
    TriangleMesh butt;
    TriangleMesh crown;
    TriangleMesh butt_splinters;  // facing up
    TriangleMesh crown_splinters; // facing down
};
// Where a trunk (in the tree's space) whose cut is `cut` breaks: as near k_break_share of its height as
// it stands alone (not where it forks) with at most k_break_limbs of `limbs`, the heights its
// branches grow from, under it. None: nowhere.
inline constexpr float k_break_share = 0.42f;
inline constexpr float k_break_limbs = 0.1f;
std::optional<TrunkSection> break_section(const TriangleMesh& trunk, const TrunkSection& cut, std::vector<float> limbs = {});
BreakMeshes make_break_meshes(const TriangleMesh& trunk, const TrunkSection& cut, std::vector<float> limbs = {});

ChopMeshes make_chop_meshes(const TriangleMesh& trunk, float height = k_chop_height, float notch = k_chop_notch,
                            u32 stages = k_chop_stages);

} // namespace giant::geometry
