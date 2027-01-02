// Play mode: walking the scene as the player, in the editor's viewport
// (Unreal's Play in Editor, without leaving the editor).
//
// Starting puts a player character (giant/sim) on the ground under the
// camera, turns simulating on and looks through the player's eyes: the
// mouse looks, W A S D walk, Shift runs, Space jumps, Esc stops. Walked
// into a wall too steep to walk (a cliff, a building's side), the player
// climbs it: W up, S down, A and D along it; at the top it pulls itself up
// onto the ledge, and Space pushes off. Something can carry the player (an
// entity it is held to, later a giant's hand): it goes where that goes
// until let go. Stopping
// takes the player away, puts the camera back where it was and simulating
// back as it was. Like simulating, it is view state: the scene is never
// touched. A new scene stops it.
#pragma once

#include "editor_commands.h"
#include "physics_state.h"
#include "player_keys.h"

#include "giant/platform/input.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <optional>
#include <vector>

namespace giant::editor {

class WalkerState;

// What the player is told, held until told otherwise (the keys, or
// set_player_input).
struct PlayerInput {
    float forward = 0.0f; // -1 (back) to 1, along where it looks
    float right = 0.0f;   // -1 (left) to 1
    bool sprint = false;
    bool climb = true; // climbs walls walked into
    float up = 0.0f;   // swimming: -1 (dive, C) to 1 (up to the surface, Space)
};

struct PlayerSettings {
    float walk_speed = 4.0f;   // metres a second
    float sprint_speed = 8.0f;
    float jump_speed = 5.0f;   // up, metres a second: about 1.3 m high
    float eye_height = 1.65f;  // above the feet
    sim::CharacterDesc body;   // height, radius, steps and slopes (its position is set on starting)
};

// Where a game save had the player (GameSaves): put back so, not on what
// is under the camera.
struct SavedPlayer {
    DVec3 feet{};
    Vec3 velocity{};
    std::optional<Vec3> climbing; // on a wall: its normal (flat, out of it)
    std::optional<world::EntityId> carried_by;
    EditorCamera returns_to;      // where stopping puts the camera
    bool was_simulating = false;  // and simulating as it was
};

class PlayState {
public:
    explicit PlayState(PhysicsState& physics, const PlayerSettings& settings = {});

    bool playing() const { return m_player != sim::k_no_character; }
    // How many plays have started (this one included): what tells one play from the next, stopped and
    // started again within a frame too.
    u64 plays() const { return m_plays; }
    // Starts: the player stands on what is under the camera (or falls from
    // there, if nothing is), looking where the camera looks. Bodies still
    // being made (a world just opened, entities just added) are waited for
    // without stalling a frame: the player is held at the camera until
    // they are in (at most five seconds), then put on what is under it.
    // False when it could not be put there (the physics world refused it).
    // `at`: as a game save had it (its feet, speed, wall and carrier; the
    // camera and simulating to go back to), once what it stands on is in.
    bool start(world::Scene& scene, EditorCamera& camera, u64 scene_generation, const SavedPlayer* at = nullptr);
    // While playing: the player put on what is under `view`, where its eyes would be (as start()
    // would, bodies still being made there waited for the same way), standing still, let go of
    // what carried it or it climbed; where it looks stays. Fast travel: the camera goes with it.
    // Where the world is not in yet (far off, its ground not read) there is nothing under the
    // point to find: while `world_coming` the player is held there, and put down once it is not
    // (or by land), on the ground over the point should that be over it. False when not playing or
    // `view` is no place.
    bool travel(const world::Scene& scene, EditorCamera& camera, const DVec3& view);
    // Set each frame before before_step: the world round the view is still coming in (a loading
    // screen stands, a view that jumped: view_jump.h).
    bool world_coming = false;
    // Travelled and not put down for good yet (held while the world comes).
    bool travelling() const { return m_travelled; }
    // A player that travelled, put down now (the world round it is in: a loading screen's own
    // count), the camera with it. Nothing otherwise.
    void land(const world::Scene& scene, EditorCamera& camera);
    // What stopping goes back to (a game save keeps them).
    const EditorCamera& returns_to() const { return m_saved_camera; }
    void return_to(const EditorCamera& camera) { m_saved_camera = camera; }
    // A game save's start not put down yet (still placing), else none.
    const std::optional<SavedPlayer>& pending_start() const { return m_start; }
    // Carried again from `feet` (its carrier just put back where a save had
    // it: held as the save had it against it, not where it was before).
    bool carry_from(const DVec3& feet, world::EntityId entity);
    bool was_simulating() const { return m_was_simulating; }
    // Stops: the camera back where it was, simulating as it was.
    void stop(EditorCamera& camera);
    // Esc: stops play (true), or is kept for the game's menus to take (false).
    bool escape_stops = true;
    // Esc pressed since last asked (only kept while escape_stops is false).
    bool take_escape();
    // Every key let go of (a menu opened over play: none stays held).
    void release_keys();
    // How far the mouse turns the view (1: 0.15 degrees a point).
    float look_sensitivity = 1.0f;
    float stick_sensitivity = 1.0f; // a gamepad's look stick (GameMenus::Settings)
    // Run is pressed once, not held (a player's setting: hands that cannot hold a key down while pressing
    // others). A press runs the walk, or the next walk when standing, until run is pressed again or the
    // player has stood still for k_run_rest seconds (letting go to change direction keeps the run).
    bool run_toggles = false;
    static constexpr double k_run_rest = 0.4;
    bool stick_inverted = false;    // pushed forward looks down
    // What the player's moves are pressed with (the game's settings: player_keys.h). Changed while
    // a key is held: let the keys go (release_keys), as a menu opening does.
    PlayerKeys keys = PlayerKeys::defaults();

    // The keys and the mouse, while playing (Esc stops on the next update).
    // `ui_has_keyboard`: a panel's text field has the keys.
    void handle_input(const std::vector<platform::InputEvent>& events, bool ui_has_keyboard);
    void set_input(const PlayerInput& input);
    // A gamepad's sticks this frame (after handle_input; each -1 to 1, past their dead zones, y up):
    // the left walks (as far as it is pushed; run's key held, or its pad button clicked since the
    // stick left the middle: runs), the right looks, faster the further it is pushed (its square:
    // fine near the middle), at stick_sensitivity. A stick at rest leaves what the keys or
    // set_input said (let go, it gives back what they said before it).
    void handle_sticks(float move_x, float move_y, float look_x, float look_y, float seconds);
    static constexpr float k_stick_degrees_per_second = 220.0f; // the look stick pushed home
    void jump();
    // Where the player looks, in degrees (as EditorCamera's).
    void look(float yaw_degrees, float pitch_degrees);
    float yaw() const { return m_yaw; }
    float pitch() const { return m_pitch; }

    // Each frame, before the physics steps: the player's wanted motion. A
    // new scene (another generation) stops play; true while still playing.
    bool before_step(const world::Scene& scene, EditorCamera& camera, u64 scene_generation, double seconds);
    // After the physics steps: the camera at the player's eyes, drawn
    // between the last two fixed steps (smooth at any frame rate), a step
    // up eased (`seconds` since the last call), not snapped.
    void after_step(EditorCamera& camera, double seconds);
    // Once what the player rides was sent where this frame's pose has it (a giant's hand, a
    // seat, a limb: after the animation), the camera moved on with it: drawn on it, not a frame
    // behind. Leaves a cutscene's camera be (call only when play has the camera).
    void follow_ride(EditorCamera& camera);
    // The view: through the player's eyes (first), or from behind them
    // (third: what shows how small the player is beside what has grown).
    // In third the camera stands `view_distance` metres back from the eyes
    // along where the player looks and k_view_rise up (the player's body
    // is under the middle of the picture, not on it), never lower than
    // k_view_floor over the feet (looking up brings it down behind the
    // player, not into the ground). Two things stop it short, by one ray
    // each a frame: the fixed world (ground, walls), and what carries the
    // player (in a giant's hand or on her shoulder the camera is not
    // inside her); it keeps k_view_clear from them, at once when they come
    // in the way, gliding (k_view_ease) otherwise, as between the two
    // views. The player still walks and looks as in first: only where the
    // camera stands differs. A game's setting, kept through stop and start.
    enum class View : u8 { first, third };
    void set_view(View to) { m_view = to; }
    View view_now() const { return m_view; }
    static constexpr float k_min_view_distance = 1.0f, k_max_view_distance = 300.0f, k_view_ease = 10.0f;
    static constexpr float k_view_clear = 0.3f; // metres the camera keeps from the face of what stops it
    static constexpr float k_view_clear_most = 1.5f; // and at most this far short of it along its line (met at a shallow angle)
    static constexpr float k_view_rise = 0.5f, k_view_floor = 0.5f;
    // The mouse wheel in third person (handle_input): a notch rolled away brings the camera this
    // share nearer, towards you takes it as far back again.
    static constexpr float k_wheel_step = 1.2f;
    void set_view_distance(float metres);
    float view_distance() const { return m_view_distance; }
    // Metres of its boom the camera is out by now (0: at the eyes).
    float view_back() const { return m_view_back; }
    // The player's eyes now, wherever the camera stands (playing only).
    DVec3 eyes() const { return m_eye_at; }
    // Its feet as drawn now (between the physics' last two steps, as the eyes), playing only.
    DVec3 feet() const { return m_feet_at; }
    // The entity drawn as the player's body (0: none), of the scene with
    // `scene_identity` (another scene has no figure): where the player
    // stands, facing where it looks, while the camera stands back far
    // enough to see it (from k_figure_from, until nearer than
    // k_figure_until), else out of sight. It has no body of its own (it
    // would stand in the player's way). place_figure() draws it so each frame.
    void set_figure(world::EntityId entity, u64 scene_identity);
    world::EntityId figure() const { return m_figure; }
    static constexpr float k_figure_from = 0.6f, k_figure_until = 0.4f;
    // Something other than the player's eyes sets the view (a camera rig): the figure is shown
    // whatever the boom (set by main each frame).
    bool seen_from_outside = false;
    struct FigurePose {
        world::EntityId entity = 0;
        DVec3 feet{};
        float yaw = 0.0f;   // radians about +y, its +z where the player looks
        bool shown = false; // else out of sight
        Vec3 velocity{};    // shown and walking on the ground: how (for its clips: AnimationState::goal_of); else none
    };
    // Where the figure is to be drawn now (none: not playing, or no figure).
    std::optional<FigurePose> figure_pose() const;
    // Each frame, after after_step and the walkers': the figure drawn where
    // figure_pose() has it, with the walkers' poses (WalkerState::hold), or,
    // when it is not to be seen (in first person its head would be round
    // the camera), left k_figure_away metres under where the player stood
    // then; one that is no longer the figure, or play stopped, is let go
    // (drawn where the scene has it). One the walkers will not hold (it
    // walks, it has a body, it is gone) is left.
    void place_figure(const world::Scene& scene, WalkerState& walkers);
    static constexpr double k_figure_away = 10000.0;

    // The ground shaken under the player (a giant's footfall near): the camera rides up and down
    // `metres` at most (k_most_shake), k_shake_hz times a second, falling to a third each
    // k_shake_seconds (under a millimetre within a second and a half); a shake while one goes on
    // adds to what is left of it, and all of it comes in over k_shake_in seconds (no jump). Only
    // its height moves, never where it looks (nothing turns the view but the player). Only while
    // the player stands on the ground (not carried, climbing, swimming or in the air: nothing
    // under it shakes); stopping or starting play, or travel, ends it.
    void shake(float metres);
    float shaking() const { return std::min(m_shake + m_shake_coming, k_most_shake); } // metres left of it
    static constexpr float k_most_shake = 0.06f, k_shake_hz = 5.0f, k_shake_seconds = 0.35f, k_shake_in = 0.05f;

    // Carried by `entity`'s body (a hand, a cart): held where it is against
    // it, going wherever it goes, its input left aside, until released (or
    // the body goes: the entity removed, or its body made again). False
    // when not playing, still being put down (waiting_for_ground just
    // after starting), or the entity has no body.
    bool carry(world::EntityId entity);
    void release();
    // What carries the player: an entity's id, or nothing.
    std::optional<world::EntityId> carried_by() const;
    // Carried by a body that is no entity's (a giant's palm: HandState), as carry; and the
    // body carrying it, whoever's (k_no_body: none).
    // (`whose`: the entity the body is part of, when the physics does not know it: a giant's palm.
    // The third-person camera is kept out of that entity's bodies.)
    bool carry_on(sim::BodyId body, world::EntityId whose = 0);
    sim::BodyId carrier() const;
    // Its feet put there now, standing still, let go of by what carried it (what lifts it onto
    // a palm, before that carries it). False when not playing or still being put down, or for a
    // place that is none.
    bool put_at(const DVec3& feet);

    std::optional<sim::CharacterState> player() const;
    sim::CharacterId player_id() const { return m_player; } // (k_no_character: not playing)
    sim::BodyId player_body() const;
    const PlayerInput& input() const { return m_input; }
    const PlayerSettings& settings() const { return m_settings; }
    // Held still: what it stands on is still being made.
    bool waiting_for_ground() const { return m_waiting || m_placing; }
    bool placing() const { return m_placing; }
    // What a player put down at `eye` would wait for is still being made: entities' bodies, the
    // ground under it, the trunks round it (a loading screen waits for the same, before play).
    bool world_waits(const world::Scene& scene, const DVec3& eye) const { return placing_waits(scene, eye); }
    // Where the player's eyes would be if play started now from the view `view` (stood on what is
    // under it, as start() does): what a loading screen brings the world in round, so that play's
    // first frame looks from where the world was made ready (as far as the bodies made so far say).
    DVec3 eye_at_start(const world::Scene& scene, const DVec3& view) const;
    // The longest a player is held waiting for them (some never come).
    static constexpr double k_most_placing_seconds = 5.0;

    // How the game's player moves (world::GameRules): metres a second walking, running and pushing off to jump, and
    // whether walls are climbed at all (set_input's `climb` only within that).
    void set_rules(float walk, float run, float jump, bool climb) {
        m_settings.walk_speed = walk;
        m_settings.sprint_speed = run;
        m_settings.jump_speed = jump;
        m_climbs = climb;
    }
    // Called as play begins (from start(), before the player is made) and as it ends (at the end of
    // stop()): what follows a play from its first moment to its last (leave_level_as_it_was).
    std::function<void()> begun, ended;

private:
    void apply_input();
    // On what is under `eye` (within a kilometre), else hanging from it.
    DVec3 spawn_at(const DVec3& eye) const;
    DVec3 place_eye(const world::Scene& scene, DVec3 eye) const;
    // Starting waits for this: entities to make, or the ground under `eye`.
    bool placing_waits(const world::Scene& scene, const DVec3& eye) const;
    // Put down where it is to start: on what is under the eyes, or as a game save had it.
    void put_down();

    PhysicsState& m_physics;
    PlayerSettings m_settings;
    bool m_climbs = true;
    sim::CharacterId m_player = sim::k_no_character;
    u64 m_generation = 0;
    EditorCamera m_saved_camera;
    bool m_was_simulating = false;
    u64 m_plays = 0;
    PlayerInput m_input;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    bool action_held(PlayerAction action) const;
    std::array<bool, 6> m_keys{}; // forward, back, left, right, up (jump), down
    std::bitset<static_cast<usize>(platform::Key::count)> m_held; // the keys held now
    bool m_shift_mod = false; // shift held, as the last key's modifiers say (held from before play: run)
    bool m_escape = false; // Esc pressed, for the menus
    bool m_stop = false; // Esc pressed
    bool m_from_keys = false; // the keys, not set_input, give the input
    bool m_from_stick = false; // the pad's left stick gave the walk last frame
    bool m_stick_runs = false; // run's pad button clicked while it walks (until it rests)
    bool m_run_latched = false; // run pressed while run_toggles (until pressed again, or the walk it ran has rested)
    bool m_run_walked = false;  // that run has walked (one pressed while standing waits for its walk)
    double m_run_still = 0.0;   // how long it has stood still since
    PlayerInput m_before_stick; // what was said before the stick walked
    bool m_up_from_keys = false; // jump and down give `up` (pressed since set_input)
    double m_eye = 0.0; // the camera's height shown (eased up steps)
    DVec3 m_drawn_feet{}; // where the feet were drawn (after_step or follow_ride)
    DVec3 m_eye_at{};   // the eyes, as after_step last had them
    DVec3 m_feet_at{};  // and the feet (drawn between steps, a step up eased as the eyes)
    View m_view = View::first;
    float m_view_distance = 4.0f;
    float m_view_back = 0.0f;
    world::EntityId m_figure = 0;
    u64 m_figure_scene = 0;            // the scene it is of
    world::EntityId m_figure_held = 0; // the one place_figure has the walkers hold
    bool m_figure_shown = false;
    DVec3 m_figure_away{};             // where it is left while not seen
    Vec3 m_speed_at{};                 // how the player walks on the ground (level), as after_step last had it
    sim::BodyId m_carried_on = sim::k_no_body; // carry_on's body
    world::EntityId m_carried_whose = 0;       // and whose it is
    float m_shake = 0.0f;       // metres the camera rides by now
    float m_shake_coming = 0.0f; // metres still to come in
    double m_shake_time = 0.0;  // seconds since it began
    bool m_waiting = false;
    bool m_placing = false;   // started, waiting for the bodies before standing
    bool m_travelled = false; // travel()'s placing, to be held while the world comes
    double m_placing_for = 0.0; // seconds of it
    DVec3 m_place_eye{};        // where its eyes are to start (what placing waits under)
    std::optional<SavedPlayer> m_start; // a game save's, until put down
};

} // namespace giant::editor
