// The editor's footfalls: what the steps of something grown do to the
// world. While the physics simulates, each foot a grown character
// (GrowthState: `least_size` times the scene's scale or more) puts down
// presses a footprint into the terrain (PhysicsState::dent: as long and
// wide as its foot, as deep as its size asks), strikes what stands there
// (PhysicsState::impact: breakable kits' pieces come loose, trees snap,
// swinging things and cloth are pushed, and the people hear it, as any
// blow), and throws up dust.
//
// A foot is put down when the character's foot joint (LeftFoot, RightFoot:
// anim::find_motion_joints) comes down again after being lifted, as its
// pose has it, whatever moves it (a walker's matched clips, a clip played
// in place: a stamp); something with no such joints that walks (a plain
// shape) puts one down every stride's half it walks, left and right in
// turn. One held in a pose from outside (a ragdoll) puts none down.
//
// What a footfall does is bounded: `per_frame` are worked a frame (one),
// the rest wait their turn (k_max_waiting; more are dropped, the oldest
// first, and counted), so a crowd of giants cannot make a frame long.
//
// View state: not undone, not saved (the dents are the ground's, which
// game saves keep); stopping the simulation, or another scene, forgets
// what waits.
#pragma once

#include "giant/world/scene.h"

#include <deque>
#include <functional>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class AnimationState;
class GrowthState;
class PhysicsState;
class WalkerState;

class FootfallState {
public:
    struct Settings {
        bool on = true;
        float least_size = 3.0f; // times the scene's scale: smaller puts nothing down (1 to 1000)
        float depth = 0.012f;    // metres a footprint is deep for each time its size (0: none; to 1)
        float force = 1.0f;      // times the blow its weight gives (0: none; to 100)
        u32 per_frame = 1;       // footfalls worked a frame (1 to 16)
    };
    const Settings& settings() const { return m_settings; }
    // Numbers that are none, or out of range, are put within it.
    void set_settings(const Settings& settings);

    static constexpr usize k_max_waiting = 32;
    static constexpr usize k_recent = 16;

    struct Footfall {
        world::EntityId entity = 0;
        DVec3 at{};        // where the foot came down (y: its entity's feet)
        float yaw = 0.0f;  // radians about +y from +z toward +x: the way the foot points
        float size = 1.0f; // times the scene's scale
        bool left = false;
        u64 serial = 0; // 1, 2, ...: in the order they came down
        // Once worked:
        usize tiles = 0;    // terrain tiles dented
        usize loosened = 0; // kit pieces
        usize felled = 0;   // trees
    };

    // A foot's size and blow at `size` times a person's: half its width and its length over its
    // width (world::Dent's radius and stretch), how deep it presses, how far its blow reaches
    // and how hard it is (N s: half its weight landing at the speed something that size steps).
    struct Blow {
        double half_width = 0.0;
        float stretch = 1.0f;
        float depth = 0.0f;
        float reach = 0.0f;
        float impulse = 0.0f;
        float dust = 0.0f; // metres across the dust thrown up (0: none)
    };
    static Blow blow(const Settings& settings, float size);

    // A foot's height (metres above the ground, at the scene's size) followed: true when it
    // comes down again after being lifted.
    struct Foot {
        float lowest = 0.0f;
        bool seen = false;
        bool up = false;
    };
    static bool put_down(Foot& foot, float height);

    // Each frame after the walkers and the growth have moved on: feet put down are found and
    // queued, and `per_frame` of those waiting are worked. `walkers` and `animation` may be
    // null.
    void update(world::Scene& scene, PhysicsState& physics, const GrowthState& growth, const WalkerState* walkers,
                const AnimationState* animation);
    void clear();

    // Told of each footfall as it is worked (what else it sets off: sounds, a shake).
    std::function<void(const Footfall&)> on_footfall;

    usize waiting() const { return m_waiting.size(); }
    u64 count() const { return m_serial; }   // put down, ever
    u64 worked() const { return m_worked; }  // dented and struck
    u64 dropped() const { return m_dropped; } // too many waiting
    // The last k_recent worked, oldest first.
    const std::deque<Footfall>& recent() const { return m_recent; }

private:
    struct Tracked {
        Foot left, right;
        // With no foot joints: where it was, how far it has walked since a foot came down, and which is next.
        DVec3 last{};
        double walked = 0.0;
        bool placed = false;
        bool next_left = false;
        bool seen = false; // this update
        // Its file's foot joints, looked up once for the file it draws.
        const void* file = nullptr;
        u32 left_joint = 0;
        u32 right_joint = 0;
        bool joints = false;
    };
    void put(world::EntityId id, const DVec3& at, float yaw, float size, bool left);
    void work(world::Scene& scene, PhysicsState& physics, Footfall fall);

    Settings m_settings;
    std::unordered_map<world::EntityId, Tracked> m_tracked;
    std::deque<Footfall> m_waiting;
    std::deque<Footfall> m_recent;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_serial = 0;
    u64 m_worked = 0;
    u64 m_dropped = 0;
};

} // namespace giant::editor
