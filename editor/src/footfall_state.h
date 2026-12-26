// The editor's footfalls: what the steps of something grown do to the
// world. While the physics simulates, each foot a grown character
// (GrowthState: `least_size` times the scene's scale or more) puts down
// presses a footprint into the terrain (PhysicsState::dent: as long and
// wide as its foot, as deep as its size asks), strikes what stands there
// (PhysicsState::impact: breakable kits' pieces come loose, trees snap,
// swinging things and cloth are pushed, characters under it are dropped as
// by any blow, never the one whose step it is, and the people hear it), and
// throws up dust.
//
// A foot is put down when the character's foot joint (LeftFoot, RightFoot, CC_Base_L_Foot:
// anim::find_motion_joints) comes down and slows to a stop after being
// lifted (by its clips' own time, so a giant's slow step is not taken for
// one that has stopped), as its pose has it, whatever moves it (a walker's matched clips, a clip
// played in place: a stamp); something with no such joints that walks (a
// plain shape) puts one down every stride's half it walks, left and right
// in turn. One held in a pose from outside (a ragdoll) puts none down, and
// nothing is put down or worked while the game's time stands still.
//
// What a footfall does is bounded, so a crowd of giants cannot make a
// frame long: `per_frame` are worked a frame (one), the rest wait their
// turn (k_max_waiting; more are dropped, the oldest first, and counted).
// A print is pressed at most once each `print_seconds`, never where one of
// the last k_prints already is (a stamp in place does not dig), never by a
// foot narrower than two of the terrain's spacings (it would not show), and never
// once `most_tiles` tiles are dented; a footfall with no print still
// strikes. A blow reaches k_most_reach metres at most and lays down
// k_blow_points points of scatter at most.
//
// View state: not undone, not saved (the dents are the ground's, which
// game saves keep); stopping the simulation, or another scene, forgets
// what waits.
#pragma once

#include "footprint.h"

#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include <deque>
#include <span>
#include <vector>
#include <functional>
#include <memory>
#include <unordered_map>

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
        u32 per_frame = 1;       // footfalls worked a frame (1 to 4)
        float print_seconds = 0.5f; // the least between two prints pressed (0 to 60)
        u32 most_tiles = 256;    // no print once so many terrain tiles are dented (0: never one; to 4096)
        float sound = 1.0f;      // times as loud as its blow makes it (0: silent; to 10)
        float shake = 1.0f;      // times the shake it gives the player's view (0: none; to 4)
    };
    const Settings& settings() const { return m_settings; }
    // Numbers that are none, or out of range, are put within it.
    void set_settings(const Settings& settings);

    static constexpr usize k_max_waiting = 32;
    static constexpr usize k_recent = 16;
    static constexpr usize k_prints = 64;
    static constexpr float k_most_reach = 60.0f;
    static constexpr u32 k_blow_points = 8192;

    struct Footfall {
        world::EntityId entity = 0;
        DVec3 at{};        // where the foot came down (y: its entity's feet)
        float yaw = 0.0f;  // radians about +y from +z toward +x: the way the foot points
        float size = 1.0f; // times the scene's scale
        bool left = false;
        u64 serial = 0; // 1, 2, ...: in the order they came down
        // The foot's sole as it was posed when it came down (its file's anim::FootSole): what the
        // print is pressed by, and `at` is its outline's middle. None (a plain shape, a file with
        // no sole): a person's foot times its size, at the foot joint.
        std::shared_ptr<const PosedSole> sole;
        // Once worked:
        bool printed = false; // a footprint pressed
        bool shaped = false;  // by its sole (else a person's foot's oval)
        world::GroundGive ground; // how the ground there gave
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
    // How far (metres) a footfall of something `size` times a person shakes the view of a player
    // `distance` metres from it: 3 mm for each time its size to the power 0.75 where it lands (1.7 cm
    // at ten times, 6 cm from fifty-five), a quarter of that at four of its sizes off, times
    // `settings.shake`; 6 cm at most (PlayState::k_most_shake), nothing under a millimetre (at ten
    // times: past 90 m) or past 2 km.
    static float shake(const Settings& settings, float size, double distance);

    // A foot's height (metres above the ground, at the scene's size) followed: true when,
    // lifted over where it last stood, it has come down from the top of that lift and slowed
    // to a stop. `seconds`: since it was last followed; `tempo`: how fast its clips play (a
    // giant's play slower), so the speed it comes down at is measured in their own time. A
    // height that has not changed is a pose not made again (one small on screen is posed a few
    // times a second): it has stopped only once it has stayed so for k_held seconds.
    struct Foot {
        float low = 0.0f;  // where it stands, or last stood
        float peak = 0.0f; // the highest of this lift
        float last = 0.0f;
        float held = 0.0f; // seconds at `last`
        bool seen = false;
        bool up = false;
    };
    static constexpr float k_held = 0.3f;
    static bool put_down(Foot& foot, float height, float seconds, float tempo = 1.0f);

    // Each frame after the walkers and the growth have moved on: feet put down are found and
    // queued, and `per_frame` of those waiting are worked. `walkers` and `animation` may be
    // null. `seconds`: the game's time this frame (none: nothing is put down or worked).
    void update(world::Scene& scene, PhysicsState& physics, const GrowthState& growth, const WalkerState* walkers,
                const AnimationState* animation, double seconds);
    void clear();

    // The ground under the weather now (wet ground gives like mud, lying snow like snow): set
    // each frame before update.
    world::Ground weather{};

    // Told of each footfall as it is worked (what else it sets off: sounds, a shake).
    std::function<void(const Footfall&)> on_footfall;

    usize waiting() const { return m_waiting.size(); }
    u64 count() const { return m_serial; }   // put down, ever
    u64 worked() const { return m_worked; }  // dented and struck
    u64 dropped() const { return m_dropped; } // too many waiting
    u64 printed() const { return m_printed; } // footprints pressed
    // The last k_recent worked, oldest first.
    const std::deque<Footfall>& recent() const { return m_recent; }
    // Where each grown character's posed feet are this update (those with
    // foot joints): what stands in water (its legs rise from them). A foot's
    // sole as a footprint's: half its width, length over width, its way.
    // Kept while the game's time stands still; none with footfalls off.
    struct FootNow {
        world::EntityId entity = 0;
        DVec3 at{}; // the foot joint (y: its height in the world)
        double half_width = 0.0;
        float stretch = 1.0f;
        float yaw = 0.0f;
    };
    std::span<const FootNow> feet_now() const { return m_feet_now; }

private:
    struct Tracked {
        Foot left, right;
        // With no foot joints: where it was, how far it has walked since a foot came down, and which is next.
        DVec3 last{};
        double walked = 0.0;
        bool placed = false;
        bool next_left = false;
        bool seen = false; // this update
        // Its file's foot joints, looked up once for the file it draws (kept, so another at its
        // address is never taken for it).
        std::shared_ptr<const void> file;
        u32 left_joint = 0;
        u32 right_joint = 0;
        bool joints = false;
        // Its file's soles by foot (the sole whose joint is that foot's), when it has them.
        const anim::FootSole* left_sole = nullptr;
        const anim::FootSole* right_sole = nullptr;
    };
    void put(world::EntityId id, const DVec3& at, float yaw, float size, bool left, std::shared_ptr<const PosedSole> sole = nullptr);
    void work(world::Scene& scene, PhysicsState& physics, Footfall fall);

    Settings m_settings;
    std::unordered_map<world::EntityId, Tracked> m_tracked;
    std::deque<Footfall> m_waiting;
    std::deque<Footfall> m_recent;
    std::vector<FootNow> m_feet_now;
    struct Print {
        DVec3 at{};
        double half_width = 0.0;
    };
    std::deque<Print> m_prints;
    double m_since_print = 1.0e9;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_serial = 0;
    u64 m_worked = 0;
    u64 m_dropped = 0;
    u64 m_printed = 0;
};

} // namespace giant::editor
