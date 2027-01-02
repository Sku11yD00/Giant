// Rigid bodies and collision on Jolt Physics: the one physics world the
// game's moving things share (debris, falling trees, the player, a
// giantess's feet). Double precision, so a body keeps millimetres anywhere
// in a 30 km world. Jolt stays behind this header: nothing else includes it.
//
//   JobSystem jobs;
//   PhysicsWorld physics(jobs);
//   BodyDesc ground;  ground.parts.push_back({BoxShape{{50, 0.5f, 50}}});
//   physics.add(ground);
//   BodyDesc crate;   crate.motion = Motion::dynamic;  crate.position = {0, 5, 0};
//   crate.parts.push_back({BoxShape{{0.5f, 0.5f, 0.5f}}});
//   const BodyId id = physics.add(crate);
//   physics.step(1.0);                     // a second: 60 fixed steps
//   const BodyState s = *physics.state(id); // resting on the ground
//   const CharacterId player = physics.add_character({.position = {3, 0.5, 0}});
//   physics.set_character_input(player, {.velocity = {1.5f, 0, 0}});
//   physics.step(1.0);                     // walked 1.5 m along x
//
// Time moves in fixed steps of 1/60 s (the same result at any frame rate),
// each spread over the job system's workers where there is enough to do; step() runs as many as the
// time given holds, at most `max_steps_per_call` (fewer when steps are slow
// and most of the frame: step_budget_ms, step_budget_share), and keeps the
// remainder.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/water.h"

#include <array>
#include <memory>
#include <functional>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace giant::world {
struct Water;
struct Swell;
}

namespace giant::sim {

// Fixed: never moves (the ground, buildings standing). Kinematic: moved by
// the game (move_kinematic), pushes dynamic bodies, is not pushed (a
// giantess's foot). Dynamic: moved by forces and contacts (debris).
enum class Motion : u8 { fixed, kinematic, dynamic };

// Shapes, in the body's frame (metres).
struct BoxShape {
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
};
struct SphereShape {
    float radius = 0.5f;
};
// Round-ended, along y: `half_height` is the straight part's half length.
struct CapsuleShape {
    float half_height = 0.5f;
    float radius = 0.5f;
};
// The smallest convex shape around the points (an ellipsoid, a rock).
struct ConvexShape {
    std::vector<Vec3> points;
    float rounding = -1.0f; // its corners' round, metres; below 0: Jolt's own (5 cm, less on a small one)
};
// A square grid of heights (y) over x and z: sample (i, j) is at
// (i, j) * spacing from the body's origin, at heights[j * samples + i].
// A NaN height leaves a hole. Fixed bodies only.
struct HeightShape {
    u32 samples = 0;
    float spacing = 1.0f;
    std::vector<float> heights;
};
// Triangles as they are, in the body's frame: a cave, a cliff, a house with its doorways open.
// Solid from the side their corners go round against the clock (see `both_sides`). Bodies that do not
// move only, and costly to make from many (about a second a million): PhysicsWorld::prepare, on a worker.
struct TriangleShape {
    std::vector<Vec3> points;
    std::vector<u32> corners; // three a triangle, each a point's index
    // Solid from behind as well. Unset: where they do not close up all round (a sheet, a cave with a way in),
    // as what is inside a closed one is let out.
    std::optional<bool> both_sides;
};
using Shape = std::variant<BoxShape, SphereShape, CapsuleShape, ConvexShape, HeightShape, TriangleShape>;

struct PreparedShapeData;

// A body's shape made ahead (PhysicsWorld::prepare): the costly part of
// adding a body (a 128-sample height field takes about a millisecond).
// Cheap to copy; invalid when the description was not.
class PreparedShape {
public:
    bool valid() const { return m_data != nullptr; }
    const PreparedShapeData* data() const { return m_data.get(); }

private:
    friend class PhysicsWorld;
    std::shared_ptr<const PreparedShapeData> m_data;
};

// One shape of a body, placed in the body's frame. A body of several
// parts is one rigid compound (a house's walls and roof).
struct Part {
    Shape shape;
    Vec3 offset{};
    Quat rotation{};
    PreparedShape ready{}; // one shape made ahead (of a body of one part, not placed): used, not `shape`
};

struct BodyDesc {
    std::vector<Part> parts; // at least one
    Motion motion = Motion::fixed;
    DVec3 position{};
    Quat rotation{};
    // Kilograms (dynamic bodies); 0: from the shape's volume at the
    // density of water (1000 kg per cubic metre).
    float mass = 0.0f;
    float friction = 0.6f;
    float restitution = 0.1f;
    // How fast its spin dies away on its own (a share of it each second; 0.05: next to nothing).
    // More for what rolls on and on (a log on level ground: a round shape has no rolling friction).
    float angular_damping = 0.05f;
    // More inertia than its shape has, about its own x, y and z through its centre of mass
    // (kilogram square metres, each 0 or more; dynamic bodies): for what the shape leaves out
    // (a tree's trunk stands for the tree: the crown's resistance to spinning it goes here).
    Vec3 extra_inertia{};
    Vec3 linear_velocity{};
    Vec3 angular_velocity{}; // radians a second
    // The game's own tag (an entity id): handed back by queries.
    u64 user = 0;
    // Contacts name the part hit exactly (hits(): a building's pieces),
    // at the cost of a little more contact work.
    bool report_parts = false;
};

// A body's handle. 0 is none; a removed body's id is not reused at once
// (Jolt's sequence numbers), so a stale id finds nothing.
using BodyId = u32;
constexpr BodyId k_no_body = 0;

struct BodyState {
    DVec3 position{};
    Quat rotation{};
    Vec3 linear_velocity{};
    Vec3 angular_velocity{};
    bool active = false; // simulated this step (a resting body sleeps)
};

// Where to draw a body this frame (PhysicsWorld::drawn): step_fraction() of
// the way from where it was before the last fixed step to where that step
// left it (turned the short way round), so loose things move as smoothly at
// 144 Hz as at 60 and match the characters, drawn the same way. `still`: the
// last step did not move it (put somewhere since, or asleep): drawn where it
// is, and nothing changes until another step moves it.
struct DrawnPose {
    DVec3 position{};
    Quat rotation{};
    bool still = true;
};

struct RayHit {
    BodyId body = k_no_body;
    u64 user = 0;
    DVec3 point{};
    Vec3 normal{};
    double distance = 0.0;
    u32 part = 0; // which of a compound's parts (0 for one shape), as ContactHit's
};

// Something struck something (a contact begun this step, hard enough):
// what breaks buildings. `normal` points from a to b; `impulse` (N s) is
// about how much the blow would take to stop (the closing speed at the
// point times the pair's effective mass there: masses, and inertia as they
// turn, so a falling log's tip strikes softer than a block as heavy).
struct ContactHit {
    BodyId a = 0;
    BodyId b = 0;
    u32 part_a = 0; // which of a compound's parts (0 for one shape)
    u32 part_b = 0;
    float impulse = 0.0f;
    DVec3 point{};
    Vec3 normal{};
    // A striker's (PhysicsWorld::set_striker: a giant's limb, `a`) on a fixed body (`b`), found by
    // the world itself, as Jolt makes no contacts between a kinematic body and a fixed one. A
    // contact begun this step strikes with the striker's mass times its closing speed; one
    // going on (`pressed`) with that times the step over k_press_seconds, so a limb pushing
    // steadily into a wall wears it as a blow every k_press_seconds would, at any step rate.
    bool striker = false;
    bool pressed = false;
    // A character's own body run into a fixed one (`b`; `a` is none, `user` the character's
    // CharacterDesc::user): a striker's blow once as they meet, by k_bump_share of its mass (a body
    // gives, and stops over a longer time than a boot does) at its closing speed. Only of those
    // that come at k_least_bump_speed or more (at a person's 80 kg; a heavier one from slower), so
    // a walk up to a window taps it and a run goes through.
    bool bump = false;
    u64 user = 0;
    // How each went before they met (0: not moving, or a striker's): what goes through what it
    // breaks goes on so, less what the breaking took.
    Vec3 velocity_a{};
    Vec3 velocity_b{};
    Vec3 turning_a{};
    Vec3 turning_b{};
};

// Two bodies still held together where they came apart: steel in concrete, a beam's flange, the
// fibres of green wood. They turn about one axis there, stiffly (a bend stays bent), and it tears.
struct HingeDesc {
    BodyId a = 0;
    BodyId b = 0;
    // The hinge in each body's own frame (its position and rotation, not its weight's middle): the
    // point, its axis, and a way square to it that both share while it is not bent.
    Vec3 at_a{};
    Vec3 axis_a{0.0f, 0.0f, 1.0f};
    Vec3 normal_a{0.0f, 1.0f, 0.0f};
    Vec3 at_b{};
    Vec3 axis_b{0.0f, 0.0f, 1.0f};
    Vec3 normal_b{0.0f, 1.0f, 0.0f};
    float stiff = 0.0f;                    // N m it resists being bent with
    float holds = 1.0e6f;                  // N: pulled harder, it tears
    float most = 1.57f;                    // radians: bent further, either way, it tears
    float worn = 0.0f;                     // radians it has been bent in all (back and forth), so far
    float wears = 3.0f;                    // and stands
};
using HingeId = u64; // never used again; 0: none
struct HingeState {
    enum class Is : u8 {
        holds,
        torn,   // it gave
        parted, // one of its bodies is gone
    };
    Is is = Is::holds;
    float bent = 0.0f; // radians
    float worn = 0.0f;
    float force = 0.0f; // N, in the last step it moved in
};

// What a loose body would press against as it goes on, through other loose ones ahead of it (a truck
// pushing rubble into a wall): PhysicsWorld::pressed_ahead.
struct Ahead {
    struct Met {
        BodyId body = 0; // fixed
        u32 part = 0;
        bool operator==(const Met&) const = default;
    };
    float mass = 0.0f;    // its own, kg
    float carried = 0.0f; // of what it pushes
    Vec3 velocity{};
    std::vector<Met> met; // in a fixed order
};

// Two strikers (a finger and a thumb, two hands) closing on a fixed or a loose body from its two sides: the
// parts each of them is in, once a step while either moves on in, from when they are a tenth of
// what lies between them in it (Impl::k_squeezed_in): less is a brush.
struct Squeeze {
    BodyId a = 0;
    BodyId b = 0;
    BodyId body = 0;
    u32 part_a = 0;       // of `body`, that `a` is in
    u32 part_b = 0;
    float force = 0.0f;   // N each presses with (k_grip times the lighter one's weight)
    float across = 0.0f;  // metres of it between them
    Vec3 normal{};        // the way `a` presses
};

// A body or a character going into water (water plan W5e: a splash):
// where it broke the surface, how fast it went in (down against the
// surface, metres a second: the surface rising to meet it counted) and
// across (level), how heavy (kg) and how big across (metres, level). Only
// a dynamic body awake and dry (none of its shape under) the step before
// and wet now, or a character whose feet went under, going down at
// k_entry_speed or more by itself and against the surface: one woken,
// pushed down or made under water, riding a falling swell, met by a rising
// one, walking down into it, or held or carried in makes none; a body that
// went in within half a second not again. A sea steeper than seas stand
// (2 m waves 40 m long) throws a light raft clear now and then: it slaps
// down once or twice a wave. (Not yet: kinematic bodies.)
struct WaterEntry {
    BodyId body = 0;          // the body (0: a character)
    u32 character = 0;        // the character (0: a body)
    DVec3 point{};            // on the surface
    float speed = 0.0f;
    float across = 0.0f;
    float mass = 0.0f;
    float size = 0.0f;
    float round = 0.0f; // metres across, were it round and its level extent the same (a log: between its length and its thickness)
};

// A body or a character with some of it under water in a fixed step
// (water plan W5f: what gets wet): `level` is the surface's height over
// it then.
struct InWater {
    BodyId body = 0;   // the body (0: a character)
    u32 character = 0; // the character (0: a body)
    double level = 0.0;
};

// A body's shape's bounds in the body's own frame (around its position,
// turning with it).
struct LocalBounds {
    Vec3 min{};
    Vec3 max{};
};

struct PhysicsSettings {
    u32 max_bodies = 1u << 18;
    u32 max_body_pairs = 1u << 18;
    u32 max_contacts = 1u << 17;
    // Fixed steps a step() call runs at most (time past them is dropped,
    // so a long frame slows the world down rather than freezing the game).
    u32 max_steps_per_call = 4;
    // A step() call's time it aims to stay within (ms; 0: no aim): it runs only as many steps as the
    // last call's cost a step fits in it (at least one), so heavy steps slow the world down at once
    // instead of each frame running four, growing longer and owing more (a city falling at once
    // took 190 ms frames on a 4-core machine). The rest is dropped, as past max_steps_per_call.
    // The cost a step is smoothed, and the count rises again only after a few calls with room.
    double step_budget_ms = 0.0; // (the editor and games: 10)
    // The budget is never less than this share of the time a call covers: steps are left out only
    // when they themselves would be most of the frame, not because the frame is long (a slow
    // machine, a debug build, a hitch elsewhere), which would only slow the world down for nothing.
    float step_budget_share = 0.25f;
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    // Hits under this (N s) are not reported (resting, rolling, a nudge).
    float min_hit_impulse = 50.0f;
    // With no more bodies awake than this (characters' too) a step runs on the thread that calls step():
    // waking the workers for so little takes longer than the work (one crate: 80 microseconds instead of
    // 10), and takes them from what else they do. Wakes a step more than that (a heap struck), the rest of
    // it is shared out at once. What comes out is the same either way. 0: always shared out.
    u32 alone_up_to = 64;
    // Three steps in a row that take longer than this alone (ms; few bodies, but costly ones) have the
    // next two seconds' shared out. 0: however long they take.
    double alone_ms = 0.4;
};

struct PhysicsStats {
    u32 bodies = 0;     // characters' bodies left out
    u32 characters = 0;
    u32 active = 0;  // dynamic and kinematic bodies awake
    u64 steps = 0;   // fixed steps run since made
    u64 alone_steps = 0; // of them, those run wholly on the calling thread (PhysicsSettings::alone_up_to)
    u32 dropped = 0; // steps a step() call left out (over max_steps_per_call or step_budget_ms), in all
    double last_step_ms = 0.0; // CPU time of the last step() call
    u64 fallen = 0;  // dynamic bodies that fell out of the world and were let lie (fall_floor), in all
};

// A walking character (the player, later people in the town): a capsule
// that is moved, not pushed about like a body. It walks up steps, stays on
// the ground walking down slopes and stairs, stops at walls and slides off
// slopes too steep, jumps, rides what it stands on, and pushes dynamic
// bodies it walks into. Its position is its feet.
struct CharacterDesc {
    float height = 1.8f; // feet to the top of the head
    float radius = 0.3f;
    float max_slope_degrees = 50.0f; // steeper is a wall it slides down
    float step_height = 0.4f;        // steps it walks up (and down without leaving the ground); at most half its height
    float mass = 80.0f;              // kilograms: how hard what it stands on is pressed
    float strength = 500.0f;         // newtons it pushes dynamic bodies with
    float climb_speed = 2.0f;        // metres a second up, down or across a wall
    // In water (set_water) this deep over its feet (at most three quarters
    // of its height) it swims, head and shoulders out at rest, until 0.3 m
    // shallower; shallower it wades, slowed the deeper it is.
    float swim_depth = 1.3f;
    float swim_speed = 1.6f; // metres a second, any way, through the water
    DVec3 position{};
    u64 user = 0; // handed back by queries that hit it
};

// A character's handle; 0 is none.
using CharacterId = u32;
constexpr CharacterId k_no_character = 0;

// What the character is told to do, held until told otherwise.
struct CharacterInput {
    // Metres a second over the ground (y left out; each at most 100): reached at
    // once on the ground (within `acceleration`), slowly in the air (there
    // over the world, not over what it jumped off). Swimming, through the
    // water (carried by a river's flow) at most swim_speed, and y is up
    // (to the surface, no higher) or down (diving); with none it floats
    // up to the surface.
    Vec3 velocity{};
    float acceleration = 60.0f;     // metres a second squared, on the ground
    float air_acceleration = 6.0f;  // and in the air
    // Climbs what is too steep to walk (a wall, a cliff, a giant's leg)
    // when walked into: then `velocity` into the wall climbs up, away
    // from it climbs down, across it along it (at climb_speed). At the top
    // it pulls itself up onto the ledge; a jump pushes off; down on the
    // ground, or told not to climb, it lets go.
    bool climb = false;
    // Slips through characters about its size that let themselves be slipped through (a crowd so tight that
    // nobody in it can move): neither stops the other. Told so until they are clear of each other again, or
    // the one is put out of the other at once.
    bool slips = false;
    bool lets_slip = false;
    // With `slips`: through any about its size, whether they let it or not. For one that has come to stand in
    // others, to get out of them.
    bool gets_out = false;
    // Slips through this one alone, whether it lets it or not (two who meet in a doorway too narrow for both
    // brush past each other). 0: none. Told no more while in it, the two go on not stopping each other, and drift
    // apart, until they are clear.
    u32 past = 0;
};

struct CharacterState {
    DVec3 position{}; // feet
    // Where it was before the last fixed step: draw it at
    // lerp(previous, position, step_fraction()) so it moves smoothly at any frame rate.
    DVec3 previous{};
    bool held = false; // see hold_character
    Vec3 velocity{};
    bool on_ground = false; // stands on ground it can walk on
    bool on_steep = false;  // on a slope too steep: sliding
    Vec3 ground_normal{0.0f, 1.0f, 0.0f};
    BodyId ground = k_no_body; // the body stood on (or touched, sliding)
    bool ground_moving = false; // that body is not fixed (a lift, a raft, a giant's foot)
    bool climbing = false;     // on a wall (`wall`: the body, `wall_normal`: out of it)
    bool mantling = false;     // pulling itself up onto a ledge
    BodyId wall = k_no_body;
    Vec3 wall_normal{};
    BodyId carrier = k_no_body; // carried by this body (carry_character)
    bool swimming = false;
    float water_depth = 0.0f; // of the water over its feet (0: none)
};

// --- Tethers ------------------------------------------------------------------
//
// Two places no farther apart than `length` (a rope between them, drawn by
// others: sim::Ropes): each on a body, or in the world (moved by giving it
// anew). It pulls, never pushes; only dynamic bodies are held back. A body
// farther off than that as it is tied is brought in at 5 m/s at most.
struct Tether {
    struct End {
        BodyId body = k_no_body; // k_no_body: `at` in the world
        Vec3 local{};            // on the body, metres from its position, turned with it
        DVec3 at{};
        bool operator==(const End&) const = default;
    };
    End ends[2];
    float length = 1.0f; // metres, over 0
    u64 key = 0;         // whose it is (the rope's id): the same one again from call to call. 0: found by its places
    bool operator==(const Tether&) const = default;
};
inline constexpr usize k_max_tethers = 1024;

// --- Ragdolls -----------------------------------------------------------------
//
// A ragdoll is a tree of dynamic bodies (bones) held together at joints:
// each bone but the first hangs from an earlier one at its own origin, free
// to lean within a cone and to twist within limits. Limp, it falls as a
// body does. Driven (drive_ragdoll), each joint's motor turns its bone
// toward a wanted turn in its parent's space, as hard as it is allowed to:
// an animated pose it follows while still being pushed about by what hits
// it (an active ragdoll). A bone and the bone it hangs from never collide,
// nor do the pairs listed in `no_collide` (bones that overlap as made:
// both thighs at the hips, the short bones of a spine); other bones of the
// ragdoll do. Its bones are bodies like any other (ragdoll_bodies: state,
// set_velocity, add_impulse; rays and contacts name them, with the
// ragdoll's `user`; a hard contact between two bones of one ragdoll is no
// hit), but they leave only with the ragdoll and are placed only together
// (move_ragdoll: set_transform and move_kinematic leave a bone be).
struct RagdollBone {
    i32 parent = -1; // an earlier bone; -1 for the first (the root) only
    Part part;       // its shape in the bone's space (not a height field)
    DVec3 position{}; // the bone's origin: where it joins its parent
    Quat rotation{};
    float mass = 1.0f; // kilograms, 0.001 to 1e6
    Vec3 linear_velocity{};
    Vec3 angular_velocity{}; // radians a second
    // The joint to its parent. The bone leans at most `swing_degrees` (0
    // to 179) from the middle of its range and twists at most
    // `twist_degrees` (0 to 179) either way about `twist_axis` (in the
    // bone's space: along the bone). The middle of the range is where it
    // is placed, or at `centre` when given: the bone's turn in its
    // parent's space there (a ragdoll made mid-stride keeps the limits of
    // its rest pose; a bone placed outside them is pulled back in over
    // the first steps).
    Vec3 twist_axis{0.0f, 1.0f, 0.0f}; // its length 0.001 to 1000
    float swing_degrees = 45.0f;
    float twist_degrees = 20.0f;
    std::optional<Quat> centre;
    // A joint that folds one way (an elbow, a knee): with a `hinge_axis`
    // (in the bone's space; its length 0.001 to 1000, and not along
    // twist_axis: what of it is square to that counts), the bone leans up
    // to `swing_degrees` either way about it and only `side_degrees` (0 to
    // 179; 0: not at all) the other way. All zeros: none, the bone leans
    // `swing_degrees` all round. (A knee that folds 140 degrees one way is
    // a hinge of 70 whose `centre` is the leg half folded.)
    Vec3 hinge_axis{};
    float side_degrees = 0.0f;
};

constexpr usize k_max_ragdoll_bones = 128;

struct RagdollDesc {
    std::vector<RagdollBone> bones; // 1 to k_max_ragdoll_bones, parents first
    std::vector<std::pair<u32, u32>> no_collide; // more pairs of bones that never collide (two different bones each)
    float friction = 0.8f;
    float restitution = 0.0f;
    float joint_friction = 1.0f; // newton metres resisting a joint no motor drives (0 and up)
    u64 user = 0;                // on every bone's body
};

// How hard a driven ragdoll's joints turn toward their targets.
struct RagdollDrive {
    float frequency = 6.0f;    // hertz: how fast a joint closes on its target (0.1 to 30)
    float damping = 1.0f;      // 1: without swinging past (0 to 10)
    float max_torque = 200.0f; // newton metres a joint's motor may use (over 0)
};

using RagdollId = u32;
constexpr RagdollId k_no_ragdoll = 0;

struct RagdollBoneOf {
    RagdollId ragdoll = k_no_ragdoll;
    u32 bone = 0;
};

class PhysicsWorld {
public:
    // Steps are shared out on `jobs` (which must outlive the world).
    explicit PhysicsWorld(JobSystem& jobs, const PhysicsSettings& settings = {});
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    static constexpr double k_step_seconds = 1.0 / 60.0;

    // k_no_body when the description is not valid (no parts, a shape with
    // bad numbers, a height shape on a moving body) or the world is full.
    // Sizes under a millimetre are taken as a millimetre (a sign, a sheet);
    // a compound leaves out a part it cannot make, if any is left.
    BodyId add(const BodyDesc& desc);
    // Many at once (cheaper: one pass into the broad phase); ids in order.
    std::vector<BodyId> add_many(std::span<const BodyDesc> descs);
    // The shape of `desc` (its parts and motion), made now on the calling
    // thread: any thread, while this world lives. Then add_many with it.
    PreparedShape prepare(const BodyDesc& desc) const;
    // `shape` scaled along its own axes (a negative one mirrors it), sharing what was made for it: a
    // convex hull made once and scaled again as a giant grows costs next to nothing. Invalid when
    // `shape` was, or a scale is zero or not finite.
    PreparedShape scaled(const PreparedShape& shape, Vec3 scale) const;
    // As add_many, each body made with its prepared shape (`shapes` as many
    // as `descs`; their parts are not looked at). An invalid shape is refused.
    std::vector<BodyId> add_many(std::span<const BodyDesc> descs, std::span<const PreparedShape> shapes);
    // Removes bodies (listing one twice is fine). Sleeping bodies that may
    // have rested on one are woken (`wake_neighbours`; off when the whole
    // world is going).
    void remove(BodyId id);
    // Where its weight's middle is (none: no such body).
    std::optional<DVec3> centre_of_mass(BodyId id) const;
    void remove_many(std::span<const BodyId> ids, bool wake_neighbours = true);
    // Every body gone at once (a new scene): the world starts afresh and the
    // old one is let go on a thread of its own. Every body id handed out
    // before is stale, and may name a new body later: forget them all.
    // Characters stay (made again where they were; their bodies' ids change).
    void clear();
    // The tethers from the next step on, in place of those given last (each
    // frame; the same as before costs a look). The first k_max_tethers with
    // numbers in them; an end on a body no longer there holds nothing.
    // Bodies whose tethers changed or went are woken.
    void set_tethers(std::span<const Tether> tethers);
    usize tether_count() const;
    bool contains(BodyId id) const;
    usize size() const;

    std::optional<BodyState> state(BodyId id) const;
    std::optional<LocalBounds> local_bounds(BodyId id) const;
    u64 user(BodyId id) const;
    // Puts a body somewhere at once (a teleport; wakes it, and what rested
    // on a fixed body where it was).
    void set_transform(BodyId id, const DVec3& position, const Quat& rotation);
    void set_velocity(BodyId id, const Vec3& linear, const Vec3& angular);
    // Puts heaps of dynamic bodies, each as good as at rest, to sleep where they lie. One that a
    // body awake may touch stays awake, unless that one's heap sleeps with it: what lies on a lift
    // or in a hand goes with it, however slowly it moves.
    void rest(std::span<const std::vector<BodyId>> heaps);
    // Dynamic bodies held where they are, as fixed ones (what lands on them does not move them), or
    // let go again: asleep, until something touches them, or `awake`.
    void hold(std::span<const BodyId> bodies, bool held, bool awake = false);
    // Held `bodies` looked over, by their bounds, within 5 cm: `adrift`, with nothing under them any
    // more (neither ground, nor what is not held, nor a held one that has; a `wedged` one needs
    // none), or carried by something moving that is none of `ours` (a lift); `calm`, those of a
    // heap touching nothing awake.
    struct HeldLook {
        std::vector<BodyId> adrift;
        std::vector<BodyId> calm;
    };
    HeldLook look_at_held(std::span<const BodyId> bodies, const std::function<bool(BodyId)>& ours,
                          const std::function<bool(BodyId)>& wedged) const;
    // Of `bodies` those that touch (within 5 cm, by their bounds) none of `on` lying lower.
    std::vector<BodyId> clear_of(std::span<const BodyId> bodies, std::span<const BodyId> on) const;
    // Three points of a body by which its rest is told: its centre of mass, and the ends of its two
    // longest sides through it (nullopt: no such body).
    std::optional<std::array<DVec3, 3>> rest_points(BodyId id) const;
    // A dynamic body pushed by `impulse` (N s) at `point` (a bullet's
    // blow: it may turn as well as move); wakes it. Other bodies (and
    // characters') are left alone.
    void add_impulse(BodyId id, const Vec3& impulse, const DVec3& point);
    // A kinematic body reaches this place by the end of the next step()
    // that runs a fixed step (at one speed over all that call's steps),
    // pushing what is in the way, and stands there (until sent again).
    // Sent twice before then, it goes where it was last sent; put
    // somewhere with set_transform meanwhile, it stays there.
    void move_kinematic(BodyId id, const DVec3& position, const Quat& rotation);
    // A kinematic body's shape scaled by `by` along its own axes from the shape it was made with
    // (rescaled again: from that same shape, never compounded; `by` all 1: as made). What rested on
    // it or it now reaches into is woken (pushed out, or falling, by the next step). Each new scale
    // is a small shape made (Jolt's scaled shapes are fixed). False (left as it is): not a
    // kinematic body, a character's or a bone, or a scale its shape cannot take (zero, not finite,
    // a sphere made uneven, or skewing a part turned within it).
    bool rescale_kinematic(BodyId id, Vec3 by);

    // Moves time on by `seconds` (see the top of this file); returns the
    // fixed steps run.
    u32 step(double seconds);
    // Called after each fixed step of step(), before the next: what must be measured step by step (a
    // frame may run several). It may read bodies, not add, remove or move any.
    std::function<void()> after_fixed_step;
    // Bodies that moved in the last step() call (dynamic and kinematic ones
    // awake in any of its fixed steps, characters' bodies too), in id order.
    const std::vector<BodyId>& moved() const { return m_moved; }
    // Contacts begun in the last step() call at least min_hit_impulse
    // hard, in a fixed order.
    const std::vector<ContactHit>& hits() const { return m_hits; }
    // What `body` (dynamic) meets within `steps` steps at its speed, through the loose bodies it pushes
    // (not what it touches itself: that is a hit). At most k_most_pushed of those are looked past.
    // `looks`: how many of them it may still look from (one each), taken off as it goes.
    Ahead pressed_ahead(BodyId body, float steps, usize& looks) const;
    // Of a dynamic body, kg; else 0.
    float mass(BodyId body) const;
    // Whether anything fixed that `wanted` takes lies within `reach` of it (their bounds).
    bool fixed_near(BodyId body, float reach, const std::function<bool(BodyId)>& wanted) const;
    // The dynamic bodies `wanted` takes with their middles within `radius`, the nearest first (then by
    // id), at most `most`: how far, and the area they show the point.
    struct Near {
        BodyId body = 0;
        float distance = 0.0f;
        float area = 0.0f; // m2
        Vec3 away{};       // unit, off the point
        DVec3 middle{};
    };
    std::vector<Near> dynamic_near(const DVec3& point, float radius, usize most, const std::function<bool(BodyId)>& wanted) const;
    static constexpr usize k_most_pushed = 64;
    // Joins two bodies, one at least dynamic, with a hinge (0: refused: bad numbers, no such bodies).
    // It tears by itself; the bodies it held are woken when it goes, however it goes. What is known
    // of it stays until remove_hinge (or clear, which forgets them all).
    HingeId add_hinge(const HingeDesc& desc);
    void remove_hinge(HingeId id);
    std::optional<HingeState> hinge(HingeId id) const;
    // Whether a hinge holds the body to another.
    bool hinged(BodyId body) const;
    usize hinges() const; // that hold
    // What strikers squeezed between them in the last step() call.
    const std::vector<Squeeze>& squeezes() const { return m_squeezes; }
    static constexpr float k_grip = 3.0f; // times its weight a striker presses with
    // A kinematic body that strikes the fixed bodies it moves into (a giant's limb: a shin
    // kicking a wall, a shoulder walking into one), as if it were `mass` kg (the limb's own and
    // what drives it): each step it is met against the fixed bodies it overlaps (not the
    // ground's height fields) and each part it moves into, closing at k_least_strike_speed or
    // more, is reported in hits() (ContactHit::striker), whatever min_hit_impulse says. One
    // standing still strikes nothing. 0 or bad: no longer a striker. Not kinematic: ignored.
    // The strikers share them: each a part of k_most_strikes, its hardest first, and those that got
    // none begin the next step. Each looks at k_most_met parts at most.
    // At most k_most_strikes a step (the rest that step are not reported: a giant wading
    // through a city of small pieces cannot make a step long). Forgotten with the body.
    // `before`: the body this one takes the place of (a limb made again at another size): what that
    // one was pushing on, this one pushes on.
    void set_striker(BodyId body, float mass, BodyId before = k_no_body);
    // Whether a striker touched the fixed body `body` in the last step; and what touched `was` touches
    // `now`, made in its place, by which of its parts each part of `was` is (~0u: none): it pushes on,
    // and does not strike afresh.
    bool struck_by_strikers(BodyId body) const;
    void retouch(BodyId was, BodyId now, std::span<const u32> parts);
    // A body that is a part of what carries `user` (a giant's limb; `user` its entity): a character
    // made with that CharacterDesc::user walks as if it were not there, every other one is met by
    // it as ever. 0: nobody's. Forgotten with the body.
    void set_part_of(BodyId body, u64 user);
    static constexpr double k_press_seconds = 0.25;
    static constexpr float k_bump_share = 0.25f;
    static constexpr float k_least_bump_speed = 2.5f; // m/s, of an 80 kg character
    static constexpr float k_least_bump_landing = 8.0f; // m/s, onto a floor (a jump's landing is under it)
    static constexpr usize k_most_bumps = 128;          // a step
    static constexpr float k_least_strike_speed = 0.05f; // m/s
    static constexpr usize k_most_strikes = 512;
    static constexpr usize k_most_met = 256;       // contacts of one striker looked at in a step
    static constexpr usize k_most_met_step = 4096; // and of all
    usize strikers() const;
    // Bodies and characters gone into water in the last step() call (each
    // as it goes in: out again and back in, again, a body not within half a
    // second), in step order, each step's bodies then characters, each in id order.
    const std::vector<WaterEntry>& water_entries() const;
    static constexpr float k_entry_speed = 1.0f;
    // What had some of it under water in the last step() call's fixed
    // steps: dynamic bodies awake (a body asleep is not looked at: one at
    // rest stays as it was) and characters (not held or carried), each
    // step's bodies then characters, each in id order (one in several
    // steps: listed for each).
    const std::vector<InWater>& in_water() const;
    // How far time is into the next fixed step (0 to 1): the share of the
    // way from where things were to where they are to draw them at.
    double step_fraction() const;
    // A body where it is to be drawn now (see DrawnPose); none for no body.
    // Cheap (no lock: for the game thread between steps). Only bodies awake
    // as the last fixed step began have their pose from before it kept (one
    // woken in it is taken back along its speed); one put somewhere with
    // set_transform since is drawn there.
    std::optional<DrawnPose> drawn(BodyId id) const;
    // A character's feet where they are to be drawn now: between the last two
    // steps (lerp(previous, position, step_fraction())), and on what it rides
    // (what carries it, what it pulls itself onto or climbs, else what it
    // stands on; held: nothing) as that is drawn this frame: its place on it
    // blended between the steps in its frame, put where it is drawn. A kinematic
    // body sent with move_kinematic counts as where it was last sent (as its
    // animation draws it), one moved by steps alone as drawn(), another
    // character's body as that character is drawn. Getting on or off a ride,
    // the gap is eased out over k_ride_ease seconds of the world's clock, not
    // jumped. For the game thread, after this frame's sends (a send after it
    // is drawn next frame); it keeps what it last drew (cheap: no allocation).
    std::optional<DVec3> character_drawn(CharacterId id) const;
    static constexpr double k_ride_ease = 0.1;

    // Characters (see CharacterDesc). k_no_character when the description
    // has bad numbers (a radius too big for the height) or the world is full.
    CharacterId add_character(const CharacterDesc& desc);
    void remove_character(CharacterId id);
    // The character made again where it stands as `as` describes it (its
    // height, radius, step and the rest; `as`'s position and user are left
    // out), moving as it was: one that grows. What it now reaches into
    // pushes it out over the next steps (not taken for speed of its own
    // for half a second: it does not slide on); one climbing lets go. False: not a
    // character, not a description, or the world is full (it stays as it was).
    bool reshape_character(CharacterId id, const CharacterDesc& as);
    bool contains_character(CharacterId id) const;
    // Followed in each fixed step until changed.
    void set_character_input(CharacterId id, const CharacterInput& input);
    // A jump at `speed` m/s: at once when on the ground, else as soon as it
    // lands within a fifth of a second (a press just before landing counts).
    void jump(CharacterId id, float speed);
    // Puts it somewhere at once, still.
    void set_character_position(CharacterId id, const DVec3& position);
    // Moving at `velocity` (m/s) from now, as if it had been (a fall goes on
    // falling, a run goes on running until its input says otherwise); at
    // most the characters' top speed. On the ground, rising (up a step, a
    // slope) is not taken as a jump. Climbing, pulling up or carried, the
    // next step sets its own speed. Bad numbers change nothing.
    void set_character_velocity(CharacterId id, const Vec3& velocity);
    // Takes hold of the wall it faces out of along `wall_normal` (flat),
    // as walking into it would: a wall too steep to walk on, not a moving
    // body, within reach. It keeps hold only while its input says climb (as
    // climbing does). False (nothing changed): none there, or carried.
    bool take_hold(CharacterId id, const Vec3& wall_normal);
    // Carried by `carrier` (a hand that picks it up, a platform it is
    // strapped to): from now it goes wherever the body takes it, held where
    // it is against it (in the body's frame), its input left aside, until
    // released (or the body goes). False (nothing changed) when either is
    // not there, or the body is a character's.
    bool carry_character(CharacterId id, BodyId carrier);
    // Let go, moving as it was carried (it falls from there).
    void release_character(CharacterId id);
    // Held: left where it is by the steps (the ground under it on its way),
    // keeping its speed (a jump asked for still lasts a fifth of a second).
    void hold_character(CharacterId id, bool held);
    std::optional<CharacterState> character_state(CharacterId id) const;
    // As it was added (its position where it was put then).
    std::optional<CharacterDesc> character_desc(CharacterId id) const;
    // The body standing for the character (raycasts hit it; falling things
    // land on it): kinematic, moved with it; remove, set_transform,
    // set_velocity and move_kinematic leave it alone. k_no_body when not a character.
    BodyId character_body(CharacterId id) const;
    usize characters() const;
    // Whether the body stands for a character (character_body of one).
    bool is_character_body(BodyId id) const;
    // Whether the body moves by itself (Motion::dynamic): a crate, not a wall or a door.
    bool is_dynamic(BodyId id) const;

    // Ragdolls (see RagdollDesc). k_no_ragdoll for a description that
    // cannot be (no bones or too many, a parent that is not an earlier
    // bone, a second root, a number that is none or out of range, a shape
    // that could not be made) or when the world is full: nothing is added.
    // They are not carried over clear().
    RagdollId add_ragdoll(const RagdollDesc& desc);
    void remove_ragdoll(RagdollId id);
    bool contains_ragdoll(RagdollId id) const;
    usize ragdolls() const;
    usize ragdoll_bones() const; // bodies that are bones, in all
    // Its bones' bodies, in the description's order (none: no such ragdoll).
    // remove() leaves them be: they go with remove_ragdoll.
    std::span<const BodyId> ragdoll_bodies(RagdollId id) const;
    // The ragdoll and bone a body is, if it is one's.
    std::optional<RagdollBoneOf> ragdoll_bone(BodyId id) const;
    // Drives each bone toward `turns[bone]`, its turn in its parent's
    // space (the root's is ignored: its mover sets its body's velocity),
    // until relax_ragdoll or the next call. A turn outside the joint's
    // limits is driven to as near as they allow. False (and nothing
    // changed): no such ragdoll, not a turn for each bone, a number that
    // is none or out of range.
    bool drive_ragdoll(RagdollId id, std::span<const Quat> turns, const RagdollDrive& drive = {});
    // Limp again.
    void relax_ragdoll(RagdollId id);
    bool ragdoll_driven(RagdollId id) const;
    // The whole ragdoll moved as one piece so that its root is at
    // `position`, turned `rotation`: every bone keeps its place and turn
    // about the root, and its velocity turned with it. False: no such
    // ragdoll, or a number that is none.
    bool move_ragdoll(RagdollId id, const DVec3& position, const Quat& rotation);
    // Every bone put where `bones[bone]` has it, moving as it says (a
    // saved game's ragdoll lying as it lay): left asleep when none of
    // them is `active`, else awake. `made_now`: it was added this moment
    // and nothing can have come to rest on it where it was made, so what
    // sleeps there is left asleep. False (and nothing changed): no such
    // ragdoll, not a state for each bone, a number that is none, or a
    // speed past 1000 m/s or rad/s.
    bool place_ragdoll(RagdollId id, std::span<const BodyState> bones, bool made_now = false);
    // How many times clear() has made the world afresh: an owner of
    // ragdolls (which clear lets go) sees by it that its own are gone.
    u64 clears() const { return m_clears; }

    // The lakes, rivers and sea (world/water.h), copied. In each fixed
    // step a dynamic body in water is buoyed up by the water it displaces
    // (at 1000 kg per cubic metre: lighter than that it floats, heavier it
    // sinks; a body of the default mass hangs where it is), slowed by it,
    // and carried along by a river's flow; characters wade and swim
    // (CharacterDesc). Water does not reach under something fixed between
    // a body all under it and the surface with something fixed under it
    // within 6 m, not the terrain's heightfield (a tunnel under a lake;
    // under a pier over the bed is open water). The
    // bodies where it was and where it is are woken (`wake` false: not now;
    // wake_in_water before stepping again). Lakes and rivers are flat; the
    // sea rises and falls with the swell (set_swell).
    void set_water(std::span<const world::Water> water, bool wake = true);
    // The same bodies of water, one of them (`changed`, its place in
    // `water`) standing at other levels (a river run dry below a hole and
    // filling again, ten times a second): as set_water, but the moving
    // water stays as given, and only what lies in that body, where it was
    // and where it is, is woken. Another count of bodies than set_water
    // had, or `changed` past them: set_water(water). `wake` false: nothing
    // is woken (a lake rising by centimetres several times a second: what
    // is awake floats on the new level at once, what sleeps is woken by
    // the caller's next call with it true, every quarter metre or so).
    void set_water_levels(std::span<const world::Water> water, usize changed, bool wake = true);
    // Water that moves (living ground, piece 3c): inside one rectangle the
    // surface is as given, corner by corner, in place of set_water's lakes
    // and rivers there (a hole struck in a lake is dry until it fills; what
    // floats rides the waves and is carried by the flow); a sea over it is
    // the sea still (the higher of the two). `level` is each corner's
    // surface measured from `base` (under the ground where it is dry),
    // `flow_x` and `flow_z` the water's velocity there (m/s), `across` by
    // `down` corners `spacing` apart from (x, z), rows along x. `water` is
    // the one of set_water's it is (WaterHere::water). Copied; nullptr or
    // anything unusable (`water` past set_water's): none, set_water's
    // everywhere again; set_water itself ends it (give it again after).
    // All the bodies in it are woken when it comes, moves or goes; while it
    // stays, only those its surface passes (where a corner's level has
    // moved 2 cm since they were last woken, a few times a second): one
    // asleep on a dry bed the water reaches is lifted, and what rests
    // under still water sleeps on.
    struct MovingWater {
        double x = 0.0, z = 0.0;
        double base = 0.0;
        float spacing = 0.0f;
        u32 across = 0, down = 0;
        std::span<const float> level, flow_x, flow_z;
        u32 water = 0;
    };
    // The giant waves of the water last set, as `water` (the same bodies in the same order) has them now: nothing is
    // woken, the rest stays as it is.
    void set_giant_waves(std::span<const world::Water> water);
    void set_moving_water(const MovingWater* window);
    bool has_moving_water() const;
    // The bodies where the water is woken (to float or fall from rest).
    void wake_in_water();
    std::span<const world::Water> water() const;
    // The sea's swell (world::sea_swell, SwellTrack) at `seconds` on its
    // clock (the clock drawing it keeps: what floats rides what is seen),
    // given before step() with the time it is to step to still to come:
    // the swell's clock is set to `seconds` less the time not yet stepped
    // (step_fraction's), and each fixed step moves it on by itself. Seas
    // rise and fall under it by their `waves`; floating bodies bob and tilt
    // with the surface (kept awake while they float; a body sunk to the
    // bed sleeps) and swimmers ride it. A bad clock: 0. Sleeping bodies in
    // the water are woken when the swell first comes, and again each time
    // it has risen another quarter metre.
    void set_swell(const world::Swell& swell, double seconds);
    // What stands in running water (world::WaterObstacle: the editor finds
    // them, WaterRocks): the current at a point parts round each, runs slow
    // behind it and turns in its eddies, and the surface rises at its nose
    // and dips at its sides and in the eddies (world::obstacle_flow, on the
    // swell's clock), so what floats or swims is carried round it, caught
    // behind it. Copied (at most k_most_water_obstacles; the first kept); not
    // the sea's. Bad numbers: that one left out.
    static constexpr usize k_most_water_obstacles = 256;
    void set_water_obstacles(std::span<const world::WaterObstacle> obstacles);
    std::span<const world::WaterObstacle> water_obstacles() const;
    // The small waves under what floats (a wake passing, the wind's chop), over the still water and the swell:
    // for each body how much higher the surface stands round it and how it leans, as the caller found them
    // for that body's breadth (what is shorter than the body does not move it). In force until the next call:
    // a body not among them floats on the water as it is. One asleep that a wave of a centimetre reaches is
    // woken. Bad numbers: left out.
    struct BodyRipple {
        BodyId body = k_no_body;
        float height = 0.0f;  // metres
        float slope_x = 0.0f; // its rise a metre along x and z
        float slope_z = 0.0f;
    };
    void set_water_ripples(std::span<const BodyRipple> ripples);
    // The tide: how far seas with one (Water::tide) stand off their level now (metres, under 0: lower; the caller's
    // world::tide_share of half their range), and the rivers that run out into them with them. What floats or lies
    // in them is woken as it moves by another 5 cm. A bad number: 0.
    void set_tide(double metres);
    double tide() const;
    const world::Swell& swell() const;
    double swell_seconds() const;
    // Whether water whose surface is at `level` reaches `point` under it:
    // not in a room under something fixed (a tunnel under a lake), as
    // set_water keeps it out for bodies. (The camera under water.)
    bool water_reaches(const DVec3& point, double level) const;
    // The water at (x, z) as the physics has it (world::water_at's answer,
    // found through its index of where the bodies are, the sea risen or
    // fallen with the swell now): none there. For the game thread between
    // steps (what is heard of the water); one thread at a time (it keeps a
    // scratch list, so a lookup allocates nothing once warm).
    std::optional<world::WaterHere> water_at(double x, double z) const;

    std::optional<RayHit> raycast(const DVec3& origin, const Vec3& direction, double max_distance) const;
    // Only bodies `accept` takes (called with each candidate's id and user
    // value, under the body's lock: it must not call back into the world, but for
    // is_character_body, a plain lookup),
    // and with fixed_only only fixed ones: what something can rest on for good.
    // With `body`, only that body; and with `part` too, only that part of
    // it (a compound's: RayHit::part), the others passed through.
    // With surfaces_only, a ray starting inside a convex body meets nothing there (not a hit at its
    // start) and back faces are passed through: only surfaces met from outside (what a particle
    // leaving one meets next). A ray starting exactly on a convex face and going in passes
    // through that body (Jolt meets a face only past the start); a particle is born off the
    // surface for that.
    struct RayFilter {
        bool fixed_only = false;
        bool surfaces_only = false;
        bool no_dynamic = false; // nothing that falls or is pushed
        // (Asked with the body locked: it may not ask the world anything that locks one, as is_dynamic does.)
        std::function<bool(BodyId, u64)> accept;
        BodyId body = k_no_body;
        std::optional<u32> part;
    };
    std::optional<RayHit> raycast(const DVec3& origin, const Vec3& direction, double max_distance,
                                  const RayFilter& filter) const;

    PhysicsStats stats() const;

    // Falling out of the world: a dynamic body that has come under the fall floor, still going down, is
    // let lie where it is, asleep (it would fall for good, costing every step; what moves it wakes it, and
    // it is let lie again). The floor is `k_fall_under` metres under the lowest there ever was to come down
    // on: fixed bodies, those moved about (a lift), water's surface; none yet: nothing is let lie. It only
    // ever goes down, and those it leaves over it fall on. Under it dynamic bodies pass through each other
    // (they would heap up, one waking all). Looked at every k_fall_look steps.
    static constexpr double k_fall_under = 200.0;
    static constexpr u32 k_fall_look = 30;
    std::optional<double> fall_floor() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::vector<BodyId> m_moved;
    std::vector<ContactHit> m_hits;
    std::vector<Squeeze> m_squeezes;
    u64 m_clears = 0;
    // Cleared worlds being let go, each on a thread of its own (joined once
    // done, or when this world goes).
    struct Disposal;
    std::vector<std::unique_ptr<Disposal>> m_disposals;
};

} // namespace giant::sim
