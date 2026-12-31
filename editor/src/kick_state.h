// Kicks: a character of any size swings a leg at a place, a thing or what is
// before it, and what stands there takes the blow (a person cracks a pane, a
// giantess puts her foot through a storey).
//
// It is no clip: the animation bends the pose its clips give
// (AnimationState::set_kick, anim/kick.h), so one that idles or turns
// meanwhile goes on doing so above. Its moves take longer the bigger it is
// (by the root of its height, as a pendulum's do), so its foot goes faster
// by the same root.
//
// Stages: approaching (too far or not facing it: it walks there and turns, by
// WalkerState, as walk_to), winding (its leg drawn back), striking (through to
// where it aims and a little past), recovering (set down again; then gone).
// While it strikes, what its foot meets on its way is given its leg's mass
// times the foot's speed (PhysicsState::kick): what gives is gone through;
// what holds stops the foot there, and it is drawn back. One big enough to
// have limb bodies (LimbState) strikes with the whole leg besides, as those
// go where the pose has them.
//
// At most k_max_kicks at once, one an entity. View state: nothing is saved (a
// save in the middle of one has it standing). Stopping the simulation, or
// another scene, ends all.
#pragma once

#include "hand_state.h"
#include "physics_state.h"

#include "giant/anim/kick.h"
#include "giant/world/scene.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

class KickState {
public:
    static constexpr usize k_max_kicks = 32;
    static constexpr usize k_most_done = 16;           // ended kicks kept to be asked about
    static constexpr float k_least_power = 0.125f;
    static constexpr float k_most_power = 4.0f;
    static constexpr float k_leg_share = 0.17f;        // of its body's mass, behind its foot
    static constexpr float k_strike_seconds = 0.2f;    // of a person's
    static constexpr float k_wind_seconds = 0.38f;
    static constexpr float k_recover_seconds = 0.6f;
    static constexpr double k_approach_seconds = 120.0; // given up after so long

    struct Around {
        HandState::Around base;
        WalkerState* walkers = nullptr; // (none: it does not walk or turn to what it kicks)
    };

    enum class Stage : u8 { approaching, turning, winding, striking, recovering };
    static const char* to_string(Stage stage);

    struct Order {
        std::optional<DVec3> at;               // world; none: what is before it
        world::EntityId target = 0;            // or this entity, where it faces it
        std::optional<usize> side;             // 0 left, 1 right; none: the nearer to it
        float power = 1.0f;                    // times its foot's speed
        bool walk = true;                      // walks and turns to it when it must
    };

    struct Kick {
        world::EntityId entity = 0;
        u64 number = 0;       // of all, ever
        Stage stage = Stage::winding;
        usize side = 1;
        float power = 1.0f;
        DVec3 at{};           // where it is aimed
        float tall = 1.0f;    // times a person's height (1.8 m)
        // What came of it.
        bool hit = false;     // its foot met something
        bool held = false;    // that stopped it
        DVec3 point{};        // where it first did
        world::EntityId entity_hit = 0;
        std::optional<u32> piece;
        world::Surface surface = world::Surface::standard;
        usize loosened = 0;   // pieces its foot brought loose (its leg's bodies' are not counted)
        float speed = 0.0f;   // m/s, the fastest its foot went
        float impulse = 0.0f; // N s, its first blow
        std::string why;      // ended without kicking

        // Its own workings.
        bool walk = true;
        std::shared_ptr<const void> file;
        const anim::Skeleton* skeleton = nullptr;
        anim::ReachJoints joints;
        anim::KickBuild build;
        anim::KickGoal shown;
        float t = 0.0f;        // 0 to 1 of its stage
        float end = 0.0f;      // the swing it goes through to
        float to = 0.0f;       // and the one that brings its foot to what it aims at
        float from_swing = 0.0f; // recovering: from here
        float from_bend = 0.0f;
        double waited = 0.0;   // approaching
        u32 steps_in = 0;      // (WalkerState::walk_to, straight)
        double look_in = 0.0;  // until it looks again where its target is
        std::optional<DVec3> asked; // the place, as asked
        world::EntityId target = 0; // or the entity
        DVec3 sent{};          // where what it kicks was when it was last sent there
        float from_lean = 0.0f;
        float from_toe = 0.0f;
        Vec3 beside{};         // where its foot is drawn from where it is worked out, on and up (its clips do not stand as it rests)
        PhysicsState::Kicked kicked;
        u32 blows = 0;
        bool stirred = false;  // (people and hanging things about its foot told)
        bool swung = false;    // (its swing's sound told)
    };

    // Begins one. Empty: done; else why not (not simulating, no such entity, no legs, too far and it
    // may not walk, too many, one under way already).
    std::string kick(const Around& around, world::EntityId id, const Order& order);
    // Each frame, before the animation's update (after the walkers have stepped).
    void update(const Around& around, double seconds);
    void current(const Around& around);
    void clear(const Around& around);

    const Kick* find(world::EntityId id) const;
    const std::map<world::EntityId, Kick>& kicks() const { return m_kicks; }
    const std::deque<Kick>& done() const { return m_done; } // the newest last
    // How far over the ground from its feet to what it kicks it stands, and to where its foot comes at
    // most, at the size it is now, metres. None: it has no legs to kick with.
    struct Reach {
        float stand = 0.0f;
        float far = 0.0f;
    };
    static Reach reach_of(const Kick& kick, float scale, float height);

    // One whose feet are another's to send (it carries out an order): it does not kick meanwhile.
    std::function<bool(world::EntityId)> busy;

    // The legs that began to rush through the air since clear_sounds (at most k_most_sounds: the
    // oldest go). Each is told early enough that the sound, played as slow as its size has it, is
    // loudest as the foot arrives (k_swing_peak seconds into it at a person's size). What the foot
    // meets is heard by what it does there (break_effects.h: it lands, or what breaks breaks).
    struct Sound {
        DVec3 at{};
        float tall = 1.0f;  // times a person's height
        float speed = 0.0f; // m/s: what its foot comes to
    };
    static constexpr usize k_most_sounds = 32;
    static constexpr float k_swing_peak = 0.33f;
    static float swing_rate(float tall); // how fast its sound is played (AudioState::size_rate's)
    const std::vector<Sound>& sounds() const { return m_sounds; }
    void clear_sounds() { m_sounds.clear(); }

private:
    void sounded(const Sound& sound);
    // Where what it kicks is now, as it stands (`near_it`: its near side, no lower nor higher than its
    // foot comes). False: what it was to kick is gone.
    bool find_place(const Around& around, Kick& kick, const world::Transform& root, bool near_it) const;
    bool aim(const Around& around, Kick& kick, const world::Transform& root) const;
    void strike(const Around& around, Kick& kick, const world::Transform& root, float seconds);

    std::map<world::EntityId, Kick> m_kicks;
    std::deque<Kick> m_done;
    u64 m_number = 0;
    u64 m_scene = 0;
    u64 m_run = 0;
    std::vector<Sound> m_sounds;
};

struct EditorState;
// What a kick works with, from the editor's state (none: not all of it is there).
std::optional<KickState::Around> kicks_around(EditorState& state);
// Plays what the kicks sounded like this frame (after KickState::update), lower and longer for the big.
// Returns how many were heard.
usize sound_kicks(EditorState& state);
// How loud a leg's rush is at 1 m: a person's about as its step, a giant's as hers.
float swing_loudness(float tall, float speed);

} // namespace giant::editor
