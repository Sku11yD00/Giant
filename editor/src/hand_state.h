// The editor's hands: a character reaching down, offering a hand palm up
// on the ground, picking the player up and carrying them before its chest,
// and putting them down again, at whatever size it is (a person's hand
// holds nobody: one grown to seven times a person or so does).
//
// The reach is no clip: each frame the hand's goal (on the ground where it
// was offered, or before the chest) is put into the character's own space
// as it stands and is drawn now (a walker's pose, its size on top), how far
// it must bow and crouch for it is planned (anim::plan_reach), and the
// animation bends the pose its clips give (AnimationState::set_reach), so
// one that walks, turns or grows meanwhile keeps its hand where it was
// offered, as far as its arm lets it. Moves between goals are eased over
// `seconds` (default: 1.2 times the root of its size: a giant moves its
// hand slower).
//
// The palm is a body of its own while the hand lies offered or holds (a
// kinematic slab as long and wide as the hand, moved to where the pose has
// it each frame, a frame behind what is drawn): the player can walk or
// climb onto it, and is carried on it as anything carries the player
// (PhysicsWorld::carry_character). Picked up from beside the hand, the
// player is lifted onto the palm over k_take_seconds first.
//
// Stages: reaching (down to the ground), offered (lying there), lifting,
// holding, lowering, withdrawing (back to what its clips give; then gone).
// At most k_max_hands reach at once, one hand each. A hand is let go at
// once (the player released where they are) when its character is hidden,
// goes, draws another file or falls as a ragdoll.
//
// View state: not undone; game saves keep who offers or holds what
// (GameSaves). Stopping the simulation, or another scene, lets all go.
#pragma once

#include "giant/anim/reach.h"
#include "giant/sim/physics.h"
#include "giant/world/scene.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace giant::editor {

class AnimationState;
class GrowthState;
class MeshLibrary;
class PhysicsState;
class PlayState;
class WalkerState;
struct EditorState;

class HandState {
public:
    static constexpr usize k_max_hands = 16;
    static constexpr float k_take_seconds = 0.5f; // the player lifted onto the palm
    static constexpr double k_let_go_seconds = 4.0; // a hand that put someone down waits so long for them to step off
    static constexpr float k_least_seconds = 0.1f;
    static constexpr float k_most_seconds = 60.0f;

    // What a hand works with (each call's own: nothing is kept).
    struct Around {
        world::Scene& scene;
        PhysicsState& physics;
        AnimationState& animation;
        const MeshLibrary& meshes;
        const GrowthState* growth = nullptr;
        const WalkerState* walkers = nullptr;
        PlayState* play = nullptr;
    };

    enum class Stage : u8 { reaching, offered, lifting, holding, lowering, withdrawing };
    static const char* to_string(Stage stage);

    struct Hand {
        world::EntityId entity = 0;
        usize side = 1;        // 0 left, 1 right
        Stage stage = Stage::reaching;
        DVec3 to{};            // where its wrist lies offered: on the ground there (world)
        float seconds = 1.5f;  // each move takes
        bool carrying = false; // the player rides its palm
        bool taking = false;   // the player being lifted onto it
        bool take_next = false;     // once offered: picks the player up
        bool withdraw_next = false; // once put down and stepped off (or k_let_go_seconds): withdraws
        float size = 1.0f;     // times the scene's scale, as last seen
        float reach = 0.0f;    // metres from its feet, over the ground, its hand can be laid
        float short_by = 0.0f; // metres its wrist is from where it should be (out of reach: more than a little)
        bool palm_made = false;
        DVec3 palm_at{};       // the palm's middle, where the player stands (world), once made
        float palm_long = 0.0f; // metres
        float palm_wide = 0.0f;
        std::string why;       // why it did not take the player, when it did not

        // Its own workings.
        std::shared_ptr<const void> file; // the skinned file it was planned for
        const anim::Skeleton* skeleton = nullptr; // (the file's)
        anim::ReachJoints joints;
        std::vector<Mat4> rest;     // the file's rest pose
        float arm = 0.0f;           // model units
        float hand_long = 0.0f;
        float hand_wide = 0.0f;
        float hand_thick = 0.0f;
        float reach_model = 0.0f;
        anim::ReachGoal from;       // the move under way began here
        anim::ReachGoal shown;      // as last given to the animation
        float moved = 1.0f;         // 0 to 1 of the move
        sim::BodyId palm = sim::k_no_body;
        Vec3 palm_half{};           // as the body was made
        Vec3 palm_up{0.0f, 1.0f, 0.0f};
        float taken = 0.0f;         // 0 to 1 of the lift onto the palm
        DVec3 take_from{};
        double offered_for = 0.0;
        bool recarry = false;       // a save's: carried again once its palm is made
    };

    // `id` reaches down and lays a hand palm up with its wrist on `to` (the ground there), its
    // fingers pointing away from itself; `tips`: `to` is where its fingertips end, short by
    // `margin` metres (someone standing there). `side`: 0 left, 1 right; none: the nearer.
    // `seconds`: each move's (0 or less: by its size). Empty: done; else why not (not simulating,
    // no such entity, no arm to reach with, out of reach, too many hands, it holds someone).
    // One already reaching with that hand reaches for the new place.
    std::string offer(const Around& around, world::EntityId id, DVec3 to, bool tips, float margin,
                      std::optional<usize> side, float seconds);
    // The offered hand takes the player (standing on it, or beside it: lifted on) and lifts
    // them before its chest. One still reaching does so once it lies offered. Empty: done or
    // under way; else why not.
    std::string pick_up(const Around& around, world::EntityId id);
    // The hand holding goes down to `at` (none: where it was offered if it still reaches
    // there, else the ground before it) and lets the player go there; `withdraw`: and is
    // taken back once they have stepped off.
    std::string put_down(const Around& around, world::EntityId id, const DVec3* at, bool withdraw);
    // The hand taken back (one holding someone: put_down first).
    std::string withdraw(const Around& around, world::EntityId id);

    // Each frame, before the animation's update (after the walkers have stepped): each hand's
    // goal for the pose to come. `seconds`: the game's (none: nothing moves).
    void update(const Around& around, double seconds);
    // And after it: each palm moved to where the pose has it, the player taken up.
    void follow(const Around& around, double seconds);
    // The simulation and scene as they are now: stopped, run again or another scene, all are let go.
    void current(const Around& around);

    // As a game save had it (GameSaves): lying offered, or holding (`held`), the player on it
    // (`carrying`). False: it cannot (as offer).
    struct Saved {
        world::EntityId entity = 0;
        usize side = 1;
        bool held = false;
        bool carrying = false;
        DVec3 to{};
        float seconds = 1.5f;
    };
    bool restore(const Around& around, const Saved& saved);
    // Every hand let go at once (another game loaded).
    void clear(const Around& around);

    const Hand* find(world::EntityId id) const;
    const std::map<world::EntityId, Hand>& hands() const { return m_hands; }

private:
    // The file's joints and sizes, and where its hand reaches. Empty: done.
    std::string prepare(const Around& around, Hand& hand) const;
    void let_go(const Around& around, Hand& hand, bool clear_reach);
    void begin(Hand& hand, Stage stage);
    void take(const Around& around, Hand& hand);

    std::map<world::EntityId, Hand> m_hands;
    u64 m_scene = 0;
    u64 m_run = 0;
    u64 m_clears = 0;
    // A save's, whose character was not in or not read yet: tried again each update, k_restore_tries at most.
    struct Waiting {
        Saved saved;
        u32 tries = 0;
    };
    std::vector<Waiting> m_waiting;
    static constexpr u32 k_restore_tries = 1200;
    bool restore_now(const Around& around, const Saved& saved);
};

// What the hands work with, from the editor's state (none: hands are not available).
std::optional<HandState::Around> hands_around(EditorState& state);

} // namespace giant::editor
