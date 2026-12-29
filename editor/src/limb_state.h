// A giant's limbs as bodies (giant-scale characters, part 10): while
// simulating, each visible skinned entity big enough to stand on (its
// thickest bone capsule `from_radius` metres or more as drawn; a person's
// is a fifth of a metre) and with no body of its own (`body` none: a
// walker, a follower, one of the people) gets a kinematic capsule for each
// of its bone capsules (MeshLibrary::Skinned::capsules, the ones bullets
// meet on a character) at least `least_radius` thick, or the convex hull in
// its place where one was fitted (Skinned::hulls: each foot's round the foot
// and its toes, a flat sole, toes solid to their tips, standing for all their
// capsules; every other bone's round its own skin, a shin's, a thigh's, a
// chest's, as a capsule is thinner than much of the skin and the player's
// head would go into her leg), moved each frame to
// where its pose has the bone, its ends drawn out to the joint it turns
// about and to the next bone's (a fitted capsule stops a radius short of
// each, which would leave a groove at every knee and ankle to fall into
// and an overhang above it). The player then walks into her foot, climbs
// her leg (the characters' climbing takes hold of any body that is not
// dynamic, and follows one that moves), stands on her shoulder and is
// carried by it as she walks, and is pushed by a limb that swings into
// them; crates are kicked; rays and bullets meet her.
//
// A body's shape cannot change, so one is made again when its giant has
// grown or shrunk by k_limb_change of the size it was made at; at most
// k_limbs_a_frame are made a frame (the rest keep what they have a frame
// longer: no hitch when she grows; a third of them are kept for bodies she
// has none of yet; a hull's shape is made once a file, k_hull_shapes_ms a
// frame, and scaled for her size), and `most` in all, the giants nearest `focus`
// (the player, or the camera) first; one further from it than `within`
// metres and 20 of her thickest radii has none (nobody is there to meet
// them, and a far giant is posed only a few times a second). A limb sent
// much further in a frame than it moved in the last (she was put elsewhere,
// her pose snapped) is put there at once, with no speed, not swept through what
// lies between. While a giant's palm is solid (HandState) that hand and its
// fingers get none: the palm stands for them. Each body is named as hers to
// the physics state (PhysicsState::set_stand_in): rays, the player's ground
// and bullets say her entity, and flesh.
//
// View state: nothing here is saved (the bodies follow from the scene, the
// poses and the sizes).
#pragma once

#include "animation_state.h"
#include "mesh_library.h"
#include "physics_state.h"

#include "giant/world/scene.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class GrowthState;
class HandState;
class WalkerState;

inline constexpr float k_limb_change = 0.05f;
inline constexpr u32 k_limbs_a_frame = 24;
inline constexpr u32 k_limbs_again_a_frame = 16; // of them, made again at a new size at most
inline constexpr double k_hull_shapes_ms = 1.0;   // a frame's time for making hull shapes (each once a file)
inline constexpr float k_hull_rounding = 0.01f;   // a hull shape's corners rounded by this much of its size
// A limb strikes (sim::PhysicsWorld::set_striker: kicks, walking into a wall) as if it were this many
// times its own mass (its flesh at the density of water): the leg and the body behind a shin.
inline constexpr float k_strike_share = 3.0f;

// A giant's limb this frame, as what it strikes is met (LimbState::sweeps): its capsule's ends `a`
// and `b` (a hull's: its middle, with the radius round it), its radius, the mass it strikes with
// (kg: k_strike_share times its own) and its middle's velocity (m/s, over the frame). For things
// with no body while they stand (roadside props, rocks): met against these, they come alive.
struct LimbSweep {
    world::EntityId giant = 0;
    DVec3 a{};
    DVec3 b{};
    float radius = 0.0f;
    float mass = 0.0f;
    Vec3 velocity{};
};
// The blow a limb gives at `point` on a surface facing `normal` (out of it, toward the limb; zero:
// head on): its mass times its closing speed there, N s, as the physics gives a building on a first
// contact, and the way it pushes (the limb's velocity, along it; none when it moves away).
struct LimbBlow {
    float blow = 0.0f;
    Vec3 direction{};
};
LimbBlow limb_blow(const LimbSweep& sweep, const DVec3& point, const Vec3& normal);

class LimbState {
public:
    struct Settings {
        bool on = true;
        float from_radius = 0.5f;   // metres: a giant from this thick (its thickest capsule, as drawn)
        float least_radius = 0.1f;  // metres: thinner capsules of hers get no body
        u32 most = 512;             // bodies in all
        float within = 150.0f;      // metres from the focus (and 20 of her thickest radii) a giant has them
        bool operator==(const Settings&) const = default;
    };
    struct Around {
        const world::Scene& scene;
        PhysicsState& physics;
        const AnimationState& animation;
        const MeshLibrary& meshes;
        const GrowthState* growth = nullptr;
        const WalkerState* walkers = nullptr;
        const HandState* hands = nullptr;
        DVec3 focus{}; // the nearest giants to here come first when there are too many
        double seconds = 0.0; // the game's time this frame (the limbs' velocities: 0, none)
    };
    struct Stats {
        u32 giants = 0;   // with limb bodies now
        u32 bodies = 0;   // limb bodies now
        u32 left_out = 0; // capsules thick enough that got none (`most` reached, or the physics full)
        u32 too_far = 0;  // giants with none for being far from the focus
        u32 waiting = 0;  // to be made or made again in a later frame
        u64 made = 0;     // bodies made, ever
    };

    const Settings& settings() const { return m_settings; }
    // Cleaned: radii to 0.01 m at least, `most` to 1024, `within` to 0 at least.
    void set_settings(const Settings& settings);
    // After the animation's update (the poses of this frame): bodies made, moved and removed.
    void update(const Around& around);
    // Every body removed.
    void clear(PhysicsState& physics);
    const Stats& stats() const { return m_stats; }
    // The giant a body is a limb of (0: none of them).
    world::EntityId owner(sim::BodyId body) const;
    // How many bodies an entity has now.
    u32 bodies_of(world::EntityId id) const;
    // Every giant there now: where she stands and about how tall she is (her joints' height), metres.
    template <typename F> void each_giant(F&& f) const {
        for (const auto& [id, her] : m_giants) f(her.drawn, her.tall);
    }
    // The limbs with bodies, as this frame's update sent them (none while not simulating).
    const std::vector<LimbSweep>& sweeps() const { return m_sweeps; }

private:
    struct Limb {
        sim::BodyId body = sim::k_no_body;
        float made_scale = 0.0f; // the giant's scale as its shape was made
        Quat turn{};             // as last sent: lays +y along the bone (turned on from frame to frame by the least turn, never spun); a hull's, its foot joint's
        DVec3 at{};              // and its middle
        double moved = 0.0;      // how far it was sent the frame before, metres
        Vec3 a{};                // its ends in its joint's space: the bone capsule's, drawn out to the joints
        Vec3 b{};
        bool refused = false;    // a foot's hull the physics could not make (its capsules stand in)
    };
    struct Giant {
        std::shared_ptr<const MeshLibrary::Skinned> skinned;
        std::vector<Limb> limbs; // the hulls (Skinned::hulls), then one by capsule
        std::vector<i32> stood_by;  // by capsule: the hull that stands for it (its body there, it has none), -1 none
        std::vector<float> extent;  // by hull: its farthest point from its joint, model units
        std::vector<float> thick;   // by hull: its bone's capsule radius (what decides if it gets a body), -1 a foot's
        bool seen = false;
        DVec3 drawn{};           // where she is drawn (this frame)
        double tall = 0.0;       // and how tall
    };
    void drop(PhysicsState& physics, Giant& her);
    void forget(PhysicsState& physics, Limb& limb, bool remove);

    Settings m_settings;
    std::unordered_map<world::EntityId, Giant> m_giants;
    std::unordered_map<u32, world::EntityId> m_owner; // by body id
    // A file's thickest capsule at rest, model units (worked out once a file).
    struct Thickest {
        std::weak_ptr<const MeshLibrary::Skinned> of;
        float radius = 0.0f;
        float tall = 0.0f; // its highest joint at rest
    };
    std::unordered_map<const MeshLibrary::Skinned*, Thickest> m_thickest;
    u64 m_clears = 0;           // the physics world's, as the bodies were made
    u64 m_seen_animation = ~u64{0}; // with no giants: nothing is looked at until one of these moves on
    u64 m_seen_growth = ~u64{0};
    bool m_seen_settings = false;
    std::vector<std::pair<double, world::EntityId>> m_order; // scratch
    // A file's hulls as physics shapes, made once in their joints' space and scaled for each giant and
    // each size (sim::PhysicsWorld::scaled): made again as she grows they cost next to nothing.
    struct Shapes {
        std::weak_ptr<const MeshLibrary::Skinned> of;
        std::vector<sim::PreparedShape> unit; // by hull
        std::vector<u8> state;                // by hull: 0 not made yet, 1 made, 2 the physics refused it
    };
    std::unordered_map<const MeshLibrary::Skinned*, Shapes> m_shapes;
    // Scratch, one giant's: by hull, 1 where it stands for its capsules this frame (wanted: it has a body,
    // or is left out as they would be), 0 where they stand in (not wanted, refused, its shape not made yet).
    std::vector<u8> m_covered;
    Stats m_stats;
    u64 m_scene = 0;
    std::vector<LimbSweep> m_sweeps;
};

} // namespace giant::editor
