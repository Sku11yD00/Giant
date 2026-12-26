// Skeletons and animation clips as plain data, and what is worked out from
// them each frame: a clip sampled at a time into joint transforms, two
// poses blended, the joints' matrices in the model's space, and the
// skinning matrices that move a vertex from where the mesh was bound to
// where the pose has it.
//
// Spaces. A joint's `local` transform is relative to its parent joint
// (`root` for a root joint). Model space is the mesh's file space: the
// skeleton's joints and `root` placed as the file has them. A skinned
// vertex is stored as the mesh had it when it was bound (bind space), with
// up to four joints and weights; skin matrix j = model(j) * inverse_bind(j)
// moves it into model space, and a vertex's place is the weighted sum.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace giant::anim {

inline constexpr usize k_max_joints = 1024;          // joint indices fit u16
inline constexpr float k_max_clip_seconds = 3600.0f; // an hour
inline constexpr usize k_max_keys = 8'000'000;       // over all of a file's clips
inline constexpr usize k_max_clips = 4096;           // a file's animations
inline constexpr usize k_max_clip_name_bytes = 128;  // longer names are cut at import (world::k_max_name_bytes)
inline constexpr u32 k_no_joint = ~u32{0};

struct JointTransform {
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    bool operator==(const JointTransform&) const = default;
};

struct Skeleton {
    std::vector<std::string> names;
    std::vector<i32> parents;          // -1 for a root; always before its children
    std::vector<JointTransform> rest;  // the pose with no clip playing
    std::vector<Mat4> inverse_bind;    // model space to the joint's space, when bound
    Mat4 root{};                       // where the root joints' parent is, in model space
    usize size() const { return parents.size(); }
};

// Empty when sound: as many names, rest transforms and inverse binds as
// joints, at most k_max_joints, parents before children, finite numbers.
std::string validate(const Skeleton& skeleton);

// A channel moves a joint's translation, rotation or scale, or (morph) a
// morph target's weight: `joint` then names the target, the value is x.
enum class Path : u8 { translation, rotation, scale, morph };
enum class Interpolation : u8 { linear, step, cubic };

// One joint's translation, rotation or scale over time. Values are xyz (w
// unused) or a rotation's xyzw; a cubic channel holds three per key: the
// tangent in, the value, the tangent out (glTF's CUBICSPLINE).
struct Channel {
    u32 joint = 0;
    Path path = Path::translation;
    Interpolation interpolation = Interpolation::linear;
    std::vector<float> times; // seconds, strictly increasing
    std::vector<Vec4> values;
};

struct Clip {
    std::string name;
    float duration = 0.0f; // the last key's time
    std::vector<Channel> channels;
};

// Empty when sound for `skeleton` (and a mesh with `morph_targets`):
// joints and targets in range, times finite and increasing within [0,
// k_max_clip_seconds], one value (three when cubic) per key, finite values.
std::string validate(const Clip& clip, const Skeleton& skeleton, usize morph_targets = 0);

// A clip made for another skeleton of the same rig (`from`: a character's
// animation exported in a file of its own) as one for `to`, joint by joint
// by name (exact names; the first of a name twice in either: `from`'s
// later ones are left out, and counted in `duplicates`).
//
// As retargeting usually goes, the clip gives the joints their turns and
// the character keeps its own build: rotations are the file's; every
// joint's translation and scale but the hips' are `to`'s rest (keyed
// translations and scales left out, so a walk made on a longer-legged
// rig does not stretch her limbs); the hips' keyed translation is the
// file's scaled by `hips_scale`, the character's rest hips height over the
// file's (1 when either is not usable), so her stride fits her legs. A
// joint both have that the clip does not turn is held at `from`'s rest
// rotation where `to`'s differs, so it is posed as its own file posed it
// (rigs whose rest rotations differ, an A pose against a T pose, are not
// made alike: the turns are applied as they are).
//
// Made once for a file (map_joints_by_name) and used for each of its clips.
struct JointMap {
    std::vector<u32> joint_in_to; // per joint of `from`: `to`'s of its name, or k_no_joint
    usize shared = 0;             // how many of `from`'s joints `to` has
    usize duplicates = 0;         // joints of `from` named as one before them: left out
    u32 hips = k_no_joint;        // `from`'s hips (find_motion_joints) when `to` has a joint of their name
    float hips_scale = 1.0f;      // what the hips' keyed translation is scaled by
};
JointMap map_joints_by_name(const Skeleton& from, const Skeleton& to);

// The clip for `to` (`map`: from `from` to `to`). A channel of a joint `to`
// has none of that name for (or of a duplicate) is dropped, and so is a
// morph weight channel whose target `morphs` (one per target of `from`'s
// file: `to`'s target, or k_no_joint) does not map; both are counted in
// `dropped`. (Translations and scales of joints but the hips are left out
// by the rule above, not counted.)
struct Retargeted {
    Clip clip;
    usize dropped = 0;
};
Retargeted retarget(const Clip& clip, const Skeleton& from, const Skeleton& to, const JointMap& map,
                    std::span<const u32> morphs = {});
// The same, its map made for this one clip.
Retargeted retarget_by_name(const Clip& clip, const Skeleton& from, const Skeleton& to,
                            std::span<const u32> morphs = {});

// The clip's pose at `time` (seconds, clamped to the clip; each channel
// holds its first and last keys before and after them): the rest pose,
// with what the clip animates replaced. `local` is one per joint.
void sample(const Skeleton& skeleton, const Clip& clip, float time, std::span<JointTransform> local);
// The clip's morph weights at `time`: each target it animates set in
// `weights` (one per target), the others left as they are.
void sample_morphs(const Clip& clip, float time, std::span<float> weights);

// `a` toward `b` by `t` (0 is a, 1 is b): translations and scales lerped,
// rotations along the shorter way (normalised lerp).
void blend(std::span<const JointTransform> a, std::span<const JointTransform> b, float t,
           std::span<JointTransform> out);

// Each joint's matrix in model space (parents first).
void model_matrices(const Skeleton& skeleton, std::span<const JointTransform> local, std::span<Mat4> model);
// model * inverse_bind, per joint.
void skin_matrices(const Skeleton& skeleton, std::span<const Mat4> model, std::span<Mat4> skin);

// A bind-space point skinned: the weighted sum of its joints' skin matrices
// applied to it (weights in 255ths, summing to 255). The renderer does the
// same on the GPU; this is its reference.
Vec3 skin_point(std::span<const Mat4> skin, const std::array<u16, 4>& joints, const std::array<u8, 4>& weights,
                const Vec3& bind);
// A direction (a normal) the same way, unit length.
Vec3 skin_direction(std::span<const Mat4> skin, const std::array<u16, 4>& joints,
                    const std::array<u8, 4>& weights, const Vec3& bind);

struct Bounds {
    Vec3 center{};
    float radius = 0.0f; // 0 and no joints: nothing
};

// A sphere holding every skinned vertex in this pose. `joint_radius` (per
// joint, from the import) is how far a vertex the joint moves lies from it
// when bound (0: it moves none); a joint's vertices then lie within that
// times the most its skin matrix can stretch (its Frobenius norm, so shear
// and uneven scales are covered).
Bounds pose_bounds(std::span<const Mat4> model, std::span<const Mat4> skin, std::span<const float> joint_radius);

// A bone's hit shape: a capsule in its joint's space (posed by the
// joint's model matrix), round the vertices the joint moves most.
struct BoneCapsule {
    u32 joint = 0;
    Vec3 a{}; // the segment's ends
    Vec3 b{};
    float radius = 0.0f;
    bool operator==(const BoneCapsule&) const = default;
};
// Capsules fitted to a skinned mesh in its bind space: `dominant` is each
// vertex's joint with the most weight (a value past the skeleton: none).
// A joint with at least `min_vertices` of them gets one, along the way to
// its children (or its vertices, for an end joint: a head), as long as
// nearly all of them reach and as thick as most of them lie from that line.
std::vector<BoneCapsule> fit_capsules(const Skeleton& skeleton, std::span<const Vec3> bind_positions,
                                      std::span<const u16> dominant, usize min_vertices = 8);

// A part's hit shape where a capsule fits it badly (a foot: flat under, wide at the toes,
// sloping over the top): the convex shape round the vertices `joint` and every joint under it
// move most, in `joint`'s space, as the farthest of them along k_hull_directions ways spread
// over the sphere (corners kept, the rest of a flat face left out).
struct BoneHull {
    u32 joint = 0;
    std::vector<Vec3> points;
    // It stands for `joint` and every joint under it (a foot, its toes too: fit_hull); else
    // for `joint` alone (fit_bone_hull).
    bool subtree = true;
    // And these joints too, whose skin it holds (a twist or share joint along its bone: a knee's,
    // the lower half of a shin's), which then have no hull of their own.
    std::vector<u32> holds;
    bool operator==(const BoneHull&) const = default;
};
// Whether `hull` stands for `joint`: its own, one of `holds`, or (a foot's) one under it.
bool stands_for(const Skeleton& skeleton, const BoneHull& hull, u32 joint);
inline constexpr usize k_hull_directions = 128;
// With `leg` (a joint above it, the shin): the vertices of the leg's other joints that lie past
// `joint` when bound, away from `leg` (under the ankle), and within the part's own box and a fifth
// of its size round it, as a heel's underside is often moved most by the shin's twist joints (a
// long skirt's hem is not taken). None (no points) when fewer than `min_vertices` are taken, or
// they lie in a plane.
BoneHull fit_hull(const Skeleton& skeleton, std::span<const Vec3> bind_positions, std::span<const u16> dominant, u32 joint,
                  u32 leg = ~u32{0}, usize min_vertices = 8);
// A foot's underside as its skin has it (a bare sole with its toes and arch, a shoe's flat sole, a
// heel's tip and ball): over a grid laid level under the foot as bound (the file's +y up), `cells`
// along its length and as many across as its width takes, the lowest of the vertices fit_hull
// takes in each cell, each kept in the space of the joint that moves it most (the foot's, a toe's,
// the leg's twist joint at a heel), so posed it bends with the toes and tilts with the foot.
// Whatever is worn on the foot is skin like the rest (a shoe skinned to the foot): its sole is
// the shoe's. What a footprint is pressed by (the editor's footprint.h).
struct FootSole {
    u32 joint = 0; // the foot
    struct Point {
        u32 joint = 0;
        Vec3 at{}; // in that joint's space
        bool operator==(const Point&) const = default;
    };
    std::vector<Point> points; // none: no sole (too few vertices, or flat)
    float cell = 0.0f;         // bind-space metres a point stands for each way (the grid's)
    Vec3 forward{};            // the way its toes point, level when bound, in `joint`'s space
    bool operator==(const FootSole&) const = default;
};
inline constexpr u32 k_sole_cells = 40;
FootSole fit_sole(const Skeleton& skeleton, std::span<const Vec3> bind_positions, std::span<const u16> dominant, u32 joint,
                  u32 leg = ~u32{0}, u32 cells = k_sole_cells, usize min_vertices = 8);
// The convex shape round `points` (bind space: the vertices one bone moves, a shin's, a chest's),
// in `joint`'s space, as fit_hull takes it; standing for `joint` alone. None when fewer than
// `min_vertices` are given, `joint` is past the skeleton, or they lie in a plane.
BoneHull fit_bone_hull(const Skeleton& skeleton, u32 joint, std::span<const Vec3> points, usize min_vertices = 8);

// The inverse of an affine matrix (its last row 0 0 0 1); the identity when
// it has none (a zero scale).
Mat4 affine_inverse(const Mat4& m);
// A matrix with no shear taken apart into translation, rotation and scale
// (a mirror goes into a negative x scale).
JointTransform decompose(const Mat4& m);
Mat4 to_matrix(const JointTransform& t);

} // namespace giant::anim
