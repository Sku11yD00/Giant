// Ropes and chains (world::RopeSettings, Shape::rope): a line of points
// between an end held at the entity's origin and another held `end` away
// (or hanging free), that sags under its weight, swings in the wind, is
// thrown by blasts and lies on the ground under it.
//
//   Ropes ropes;
//   ropes.set(id, entity.rope, entity.transform);       // when it changes
//   ropes.step(seconds, wind, camera, &ground, &jobs);  // each frame
//   ropes.push(at, radius, velocity);                   // a gust, a hand
//   ropes.blast(at, radius, impulse);                   // a blast, outwards
//   const Ropes::Line* line = ropes.find(id);
//   line->skin(matrices);                               // its pose: a matrix a point
//
// Each line is simulated in its entity's space (so moving the entity moves
// it whole): Verlet points, each `spacing` from the next, at most
// k_max_rope_points (a long rope has longer pieces, not more). The wind
// pushes on it as on a cylinder its thickness across (the push across the
// rope: along it the air slips by). The ground is asked for once a frame
// for each point of the lines that move (on the caller's thread), and a
// point never goes under it.
//
// Work is bounded (rule 9): at most max_simulated lines and max_points
// points move a frame, of those within `distance` of the camera. When
// more are awake than that, the nearest always move (half the budget)
// and the rest take turns at the other half, so the far ones move
// slower but none holds its pose for good (RopeStats::waiting: how many
// had no turn last step). They move in fixed steps of `step_seconds`, at most
// max_steps a frame (time past that is dropped). A line that has come to
// rest in calm air sleeps until the wind rises, it is pushed, or it is
// moved. It carries no load and pushes nothing: what it looks like,
// not what it holds. Solids (set_solid: boxes and balls that stand still,
// a house's walls, a crate at rest) keep it out: a point that would enter
// one stops at its face and slides along it, so a rope drapes over a
// roof's edge and lies on a table. Only its points are kept out: between
// two of them (15 cm) it may cut a corner by that much. Bodies
// (set_bodies: capsules that move, a character's limbs as its animation
// poses them, the player) push it aside as they pass and carry it where
// it lies on them; they are given anew whenever they move. Movers
// (set_movers: boxes and balls that move, a crate pushed, a wall's piece
// on its way down) keep it out as solids do, met along the way both have
// come, and carry what lies on them.
// View state: nothing of it is saved.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/core/wind.h"
#include "giant/world/scene.h"

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace giant::sim {

// The most points on a line, and the spacing aimed for between them
// (metres); a line has at least 3.
inline constexpr u32 k_max_rope_points = 64;
inline constexpr float k_rope_spacing = 0.15f;

struct RopeSettingsSim {
    u32 max_simulated = 64;   // lines that move a frame, nearest first
    u32 max_points = 2048;    // and their points, in all (the nearest line always moves)
    double distance = 80.0;   // metres from the camera: farther ones hold still
    float step_seconds = 1.0f / 60.0f;
    u32 max_steps = 4;        // a frame
    u32 iterations = 6;       // the pieces' lengths put back, a step (then passes from the held ends leave none stretched)
    float gravity = 9.81f;    // m/s²
    float air_density = 1.2f; // kg/m³
};

struct RopeStats {
    u32 lines = 0;
    u32 simulated = 0; // last step: lines that moved
    u32 waiting = 0;   // last step: awake lines in reach that did not (over the budget: they take turns)
    u32 asleep = 0;    // last step: within reach but resting
    u32 steps = 0;     // last step: fixed steps taken
    u32 grounded = 0;  // last step: points lying on the ground, of the lines in reach (those asleep too)
    u32 touching = 0;  // and points against a solid, of the same lines
    u32 solids = 0;    // solids known
    u32 pressed = 0;   // last step: points against a body's capsule (counted in `touching` too)
    u32 tight = 0;     // last step: lines pulled tight about a body and taken through it
    u32 bodies = 0;    // bodies known
    u32 movers = 0;    // moving solids known
    u64 resets = 0;    // in all: lines put back at rest after going wrong (numbers not finite)
};

// `settings` with every number in its range (one that is none: its default).
world::RopeSettings clean(const world::RopeSettings& settings);
// How long it is: its ends' distance times its slack (metres).
float rope_length(const world::RopeSettings& settings);
// How many points simulate it.
u32 rope_points(const world::RopeSettings& settings);
// Where it hangs before anything moves it, in its entity's space: `out`'s
// points spread along it from the origin's end (`down`: which way is down
// there, unit). Between held ends a sag about as long as the rope; an end
// free, straight down.
void rope_at_rest(const world::RopeSettings& settings, const Vec3& down, std::span<Vec3> out);

// A thing a rope cannot pass: a box (its half sizes along its own axes)
// or, `round`, a ball (its radius in half.x), where it stands in the world.
struct RopeSolid {
    DVec3 center{};
    Quat rotation;
    Vec3 half{0.5f, 0.5f, 0.5f};
    bool round = false;
};

// The most solids kept (more are refused), and the most one line minds at
// once (the nearest to where it lies, of those its length can reach).
inline constexpr u32 k_max_rope_solids = 32768; // (a town of houses, each a kit of pieces)
inline constexpr u32 k_max_line_solids = 48;

// A moving thing a rope cannot pass: a capsule in the world (the segment a
// to b, `radius` round it), and a body of them (a character): `count`
// capsules from `first` of the list given with it, all of them within
// `radius` of `center`.
struct RopeCapsule {
    DVec3 a{};
    DVec3 b{};
    float radius = 0.0f;
};
struct RopeBody {
    DVec3 center{};
    float radius = 0.0f;
    u32 first = 0;
    u32 count = 0;
    // Who it is, the same from frame to frame (0: no one known). A body known
    // by it is followed from where its capsules were given last, so a limb
    // faster than it is thick still carries a rope before it and does not
    // step past it. One that moved more than k_rope_body_leap since (set
    // down somewhere else) is taken as new.
    u64 id = 0;
};
inline constexpr float k_rope_body_leap = 1.5f; // metres
inline constexpr float k_rope_tie_leap = 5.0f;  // metres: a tied end that moved more at once was set down there
// A solid that moves (a crate pushed or falling, a ball rolling, a piece of
// a wall on its way down): given anew each frame, where it is now.
struct RopeMover {
    // Who it is, the same from frame to frame (0: no one known, new each
    // time). One known is followed from where it was as the last step was
    // taken, so however fast it comes it carries a rope before it and does
    // not step past it. One that moved more than k_rope_body_leap since, or
    // changed its size, is taken as new.
    u64 id = 0;
    RopeSolid solid;
};
// The most movers known at once (the first given), and the most one line
// minds (the nearest of those near it).
inline constexpr usize k_max_rope_movers = 1024;
inline constexpr u32 k_max_line_movers = 32;
// The most capsules one line minds at once (the first given of those near it).
inline constexpr u32 k_max_line_capsules = 96;

class Ropes {
public:
    // The height of the ground (world y) under a point (world x, z); none: no ground there.
    using Ground = std::function<std::optional<double>(double x, double z)>;

    class Line {
    public:
        // `down`: which way it hangs as it is made, in its space (unit).
        Line(const world::RopeSettings& settings, const Vec3& down);

        const world::RopeSettings& settings() const { return m_settings; }
        float metres() const { return m_length; }
        float spacing() const { return m_spacing; }
        // Point 0 is the end at the origin. Where each lies on the straight
        // rope its mesh is made as (along x from the origin, `spacing`
        // apart) and where it is now, in the line's space.
        const std::vector<Vec3>& rest() const { return m_rest; }
        const std::vector<Vec3>& points() const { return m_points; }
        bool held(u32 index) const { return m_inverse_mass[index] == 0.0f; }
        // Its pose: a matrix per point, from where it lies on the straight
        // rope to where it is, turned as the rope runs there (carried
        // along it without twisting), and a sphere around it (centre,
        // radius) in the line's space.
        void skin(std::vector<Mat4>& out) const;
        Vec3 bounds_center() const { return m_center; }
        float bounds_radius() const { return m_radius; }
        // Changes whenever its points move (never the same twice).
        u64 version() const { return m_version; }
        bool asleep() const { return m_asleep; }
        u32 grounded() const { return m_grounded; }
        // Points against a solid at the last step, and the solids in its reach.
        u32 touching() const { return m_touching; }
        u32 solids() const { return static_cast<u32>(m_solids.size()); }
        /// How many solids it was made running through (they do not keep it out).
        u32 threaded() const { return static_cast<u32>(m_threaded.size()); }
        // Points against a body's capsule at the last step (counted in touching() too).
        u32 pressed() const { return m_pressed; }
        // Last step: pulled tight about a body and so allowed through it, as far as its length made it go. A
        // line held at both ends is tight when the way from end to end, straight between all the bodies touch
        // of it, takes 97% of its length (judged where the bodies pushed it to, at the height they caught it:
        // one that sags deep is nearly that from each end to its lowest place, and is tight as soon as a thick
        // limb catches it there, though kept out for as long as its length allows; and a limb that throws a
        // few points far can have it called a step early, about one call in 250 in the stress test). Any line
        // is tight when its pieces add up to a quarter over its length. A line with a free end is otherwise
        // never tight: its tail has itself to give. False for a line that does not move (asleep, out of the
        // camera's reach, or waiting for its turn when more are awake than the budget holds: such a line is
        // pressed or tight only on the frames it moves). A game may read it as a trip line run into.
        bool tight() const { return m_tight; }

    private:
        friend class Ropes;
        // One fixed step under gravity and wind (both in the line's
        // space; `up` the world's up there). Returns the most any point
        // moved, or -1 when a number went wrong.
        float advance(float dt, const Vec3& gravity, const Vec3& wind, const Vec3& up, float air_density, u32 iterations);
        void bound();
        void reset(const Vec3& down);
        // Hung between where its ends are held, as it is tied now.
        void hang(const Vec3& down);
        // Its pieces' length: as made, or longer while its ends are held farther apart than it is long.
        void measure();
        void wake() { m_asleep = false; m_still_steps = 0; m_slow_steps = 0; m_look_steps = 0; m_looks_still = 0; m_calm_steps = 0; m_low = k_no_low; }

        world::RopeSettings m_settings;
        float m_length = 0.0f;
        float m_spacing = 0.0f;
        // Where its ends are held, in its space: the origin and `end`, or where a tied one is (Ropes::tie).
        Vec3 m_hold[2]{};
        bool m_tied[2] = {false, false};
        world::EntityId m_tied_to[2] = {0, 0};
        bool m_holds_end = true;    // its far end is held (by its settings, or tied)
        Vec3 m_gathered_at{};       // where its first end was held as its solids were gathered
        u32 m_long_for = 0;         // tied: steps running with a piece long (its end was taken through a solid)
        bool m_solids_far = false;  // they are gathered again only because that end has moved on
        bool tied() const { return m_tied[0] || m_tied[1]; }
        std::vector<Vec3> m_rest;
        std::vector<Vec3> m_points;
        std::vector<Vec3> m_previous;
        std::vector<float> m_inverse_mass; // 0: held
        // The ground under each point, as a height along `up` in the
        // line's space (very low: none), asked for before the step.
        std::vector<float> m_floor;
        Vec3 m_center{};
        float m_radius = 0.0f;
        u64 m_version = 1;
        bool m_asleep = false;
        u32 m_still_steps = 0;
        u32 m_slow_steps = 0;
        u32 m_let_out = 0; // steps left in which a point that began a step inside a solid is let out through others
        static constexpr float k_no_low = 1.0e30f;
        float m_low = k_no_low; // the lowest its points' mean height has been since it was last stirred
        u32 m_calm_steps = 0;  // awake in calm air since it was last stirred (it tires)
        u32 m_look_steps = 0;  // since it was last looked at where it lies
        u32 m_looks_still = 0; // looks running that found it where it lay
        std::vector<Vec3> m_snapshot; // where it lay at the last look
        std::vector<Vec3> m_scratch;  // a step's working copy
        std::vector<Vec3> m_shift;    // a step's: what each point's length pass may not add to its speed
        std::vector<Vec3> m_safe;     // a step's start: where each point was last out of every solid
        std::vector<Vec3> m_passed;   // where a step's last pass over the solids left each point, clear of them
        std::vector<u8> m_round;      // is the piece up to this point taken round a box: a loose line's point drawn after the one before it, a held line's piece measured so
        struct Round { // the way a piece of a line held at both ends goes round a box it is through
            Vec3 edge_a, edge_b;  // where it crosses the box's edges, from the first end and from the other
            float across = 0.0f;  // from the one to the other
            float goal = 0.0f;    // how long the whole way may be at most after the next step
        };
        std::vector<Round> m_ways; // for the pieces `m_round` marks
        u32 m_cut = 0;                // steps in a row a line has been left through a box, or (held at both ends) a piece of it long
        std::vector<float> m_drawn_speed; // a step's: each point's speed before its length pass, while drawn
        bool m_kept = false; // scratch (Ropes::gather): moved, it stays where it lay
        bool m_fresh = false; // made (or made again by `reset`) and not judged among the solids yet
        u32 m_drawn = 0; // steps left in which it is drawn after holds moved from it (its length adds no speed)
        Vec3 m_run{1.0f, 0.0f, 0.0f}; // the way it ran from its first point when last bounded,
        Quat m_turn;                  // and its pose's frame there
        u32 m_grounded = 0;
        // The solids its length can reach, in its space (gathered when it
        // or one in its reach changes).
        struct Solid {
            Vec3 center{};
            Quat to_box; // from the line's space to the solid's own
            Vec3 half{};
            float reach = 0.0f; // the sphere round it
            bool round = false;
            // Where it was a step ago, for one that moves (one that stands: the same).
            Vec3 was_center{};
            Quat was_to_box;
        };
        std::vector<Solid> m_solids;
        // Is any of the line in `solid`?
        bool runs_through(const Solid& solid) const;
        // The movers near it this frame, in its space (after m_solids among those a step minds).
        std::vector<Solid> m_movers;
        // Solids it was made (or moved) running through, in one face and out another:
        // it stays threaded through them, and they do not keep it out.
        std::vector<std::pair<world::EntityId, u32>> m_threaded; // (id, part)
        bool m_placed = true;       // made, put back at rest or moved since its solids were last gathered
        bool m_moved = false;       // moved (not made anew) since then, from `m_moved_from`
        world::Transform m_moved_from;
        bool m_solids_stale = true; // a solid in its reach changed, or it did
        std::vector<u32> m_active; // scratch: those of them near enough to meet this step
        std::vector<int> m_exit;   // scratch: the face a rope inside each leaves by (-1: not yet asked)
        u32 m_touching = 0;
        // The bodies' capsules near it this frame, in its space.
        struct Capsule {
            Vec3 a{};
            Vec3 b{};
            float radius = 0.0f;
            Vec3 was_a{}; // where it was a step ago
            Vec3 was_b{};
        };
        std::vector<Capsule> m_capsules;
        std::vector<u8> m_pressed_at; // scratch: its points a body's limb moved this pass
        std::vector<Vec3> m_pressed_out; // scratch: and the way out of the limb each was moved
        std::vector<Vec3> m_laid;        // scratch: the line as its length left it, before the bodies' last word
        u32 m_pressed = 0;
        bool m_tight = false;
        bool m_moves = false; // scratch (Ropes::step)
    };

    explicit Ropes(const RopeSettingsSim& settings = {}) : m_settings(settings) {
        // (Room for a crowd before the first is given: none made as the first body comes near a rope.)
        m_bodies.reserve(256);
        m_stepped_bodies.reserve(256);
        m_body_capsules.reserve(4096);
        m_body_was.reserve(4096);
        m_stepped_capsules.reserve(4096);
        m_movers.reserve(k_max_rope_movers);
        m_mover_was.reserve(k_max_rope_movers);
        m_mover_stirs.reserve(k_max_rope_movers);
        m_stepped_movers.reserve(k_max_rope_movers);
        m_given_movers.reserve(k_max_rope_movers);
        m_mover_order.reserve(k_max_rope_movers);
    }

    // Adds the line or follows changes to it: new settings make it again
    // (hanging at rest); a new place moves it whole. Bad numbers are clamped.
    void set(world::EntityId id, const world::RopeSettings& settings, const world::Transform& place);
    // An end tied to a thing: held at `at` in the world, given anew as the
    // thing moves (each frame; the same as before costs nothing and wakes
    // nothing). The line keeps its length: ends farther apart than that pull
    // it straight, its pieces longer alike (what is tied is for others to
    // hold back). An end that leaps more than k_rope_tie_leap at once, or is
    // tied as the line is made, has the line hung anew from there. `to` (0:
    // none) is what keeps this line out no more: the thing it is tied to.
    // No `at`: that end is as its settings have it. After `set`.
    struct Tie {
        std::optional<DVec3> at;
        world::EntityId to = 0;
    };
    void tie(world::EntityId id, const Tie& start, const Tie& end);
    void remove(world::EntityId id);
    void clear();
    // A solid added or changed (false: bad numbers or too many, and it is
    // not kept), or taken away. Lines it could touch wake. One id may have
    // many (`part`: a kit placement's pieces); remove_solid(id) takes all
    // of them, and set_solids gives the whole of an id's at once: those
    // not among `parts` go, those the same as before wake nothing (returns
    // how many were refused).
    struct SolidPart {
        u32 part = 0;
        RopeSolid solid;
    };
    bool set_solid(world::EntityId id, const RopeSolid& solid, u32 part = 0);
    usize set_solids(world::EntityId id, std::span<const SolidPart> parts);
    void remove_solid(world::EntityId id);
    // `id`'s parts no longer mean the solids they did (a kit's pieces
    // were changed: piece 3 may be another wall now): lines made running
    // through any of them are judged anew where they lie, as when made.
    void forget_threaded(world::EntityId id);
    void clear_solids();
    usize solid_count() const { return m_solid_list.size(); }
    // The bodies there are now, in place of those given before (kept until
    // given again, standing where they were last given; none: no bodies).
    // A body's capsules are `capsules[first]` on; one with bad numbers, or
    // capsules the list has not, is left out. A body with an `id` it had
    // when last given, and as many capsules, has moved from there to here
    // (unless by more than k_rope_body_leap: then it was set down anew): a
    // line it would step past is carried before it, however thin the limb
    // and long the step. Given more than once between two steps, its way
    // is from where it was at the last step. With no id it is new each
    // time: a line it lands in is pushed out the nearest way. A line minds
    // the first k_max_line_capsules near it, in the order given: give first
    // those that matter most. A sleeping line one of them has come into, or
    // gone by, wakes at the next step.
    // Held between a body and its held ends with slack left, a line goes
    // round the body. Pulled tight by a body that walks on (nothing stops a
    // body), it is taken through it: Line::tight() that step.
    void set_bodies(std::span<const RopeBody> bodies, std::span<const RopeCapsule> capsules);
    usize body_count() const { return m_bodies.size(); }
    // The solids that move, where they are now (all of them, each frame;
    // those not given again are gone). A rope's points are kept out of one
    // as out of a solid that stands, met along the way both have come since
    // the last step: a crate pushed into a rope carries it before it, a
    // rope lying on a crate rides on it, a ball rolled at it does not pass
    // through. One set down over a rope at once (new, or come by a leap)
    // puts it out by the nearest face. A sleeping line one has moved
    // against wakes at the next step. (Only its points, as with any solid:
    // between two a corner may cut in by a piece's length.) Returns how
    // many were left out (bad numbers, or past k_max_rope_movers).
    usize set_movers(std::span<const RopeMover> movers);
    usize mover_count() const { return m_movers.size(); }
    // Time moves on: the nearest lines in reach move under `wind`, over
    // `ground` (null: none). With `jobs`, lines step on its workers
    // (`ground` is only called here, on the caller's thread).
    void step(double seconds, const WindState& wind, const DVec3& camera, const Ground* ground = nullptr, JobSystem* jobs = nullptr);
    // Every free point within `radius` metres of `at` (world) gains
    // `velocity` (m/s, world), less towards the edge. Wakes what it reaches.
    void push(const DVec3& at, float radius, const Vec3& velocity);
    // A blast: the same, but each point gains speed away from `at`: the
    // blow's `impulse` (N s) over the line's weight (at most 30 m/s), less
    // towards the edge. (No point moves more than three pieces a step,
    // so a short rope is thrown slower.)
    void blast(const DVec3& at, float radius, float impulse);

    const Line* find(world::EntityId id) const;
    const std::map<world::EntityId, Line>& lines() const { return m_lines; }
    const world::Transform* place(world::EntityId id) const;
    RopeStats stats() const;
    const RopeSettingsSim& settings() const { return m_settings; }

private:
    RopeSettingsSim m_settings;
    std::map<world::EntityId, Line> m_lines;
    std::map<world::EntityId, world::Transform> m_places;
    std::vector<std::pair<double, world::EntityId>> m_near; // scratch
    std::vector<Line*> m_moving;                             // scratch
    std::vector<world::EntityId> m_moving_ids;               // scratch: theirs
    std::vector<world::EntityId> m_moved;                    // the lines that moved at the last step
    std::vector<Vec3> m_wind;                                // scratch: each moving line's, in its space
    std::vector<Vec3> m_down;                                // scratch: gravity, in its space
    std::vector<Vec3> m_up;                                  // scratch: the world's up, in its space
    float m_clock = 0.0f; // seconds of steps not yet taken (one clock for every line)
    std::vector<u32> m_steps;                                // scratch
    std::vector<u8> m_broke;                                 // scratch
    u32 m_looked = 0; // which sleeping line's ground is looked at next
    u32 m_turn = 0;   // which waiting line moves next, when more are awake than the budget holds
    u32 m_turn_was = 0; // and which was first at the last step
    std::vector<std::pair<world::EntityId, Vec3>> m_waiting; // scratch: awake lines past the near half of the budget, and their wind
    std::map<std::pair<world::EntityId, u32>, RopeSolid> m_solid_list; // by (id, part)
    struct NearSolid {
        float far = 0.0f;
        std::pair<world::EntityId, u32> id{}; // (id, part)
        u32 local = 0; // which of m_solids_local
        bool operator<(const NearSolid& o) const { return far != o.far ? far < o.far : id < o.id; }
    };
    std::vector<NearSolid> m_solids_near;      // scratch
    std::vector<Line::Solid> m_solids_local;   // scratch: those, in the line's space
    std::vector<u8> m_free;                    // scratch: a line's points outside every solid
    std::vector<Line::Solid> m_solids_before;  // scratch: a moved line's solids as they were in its space
    std::vector<u8> m_came;                    // scratch: which of m_solids_local moved with the line
    std::vector<Vec3> m_scratch_points;        // scratch: a line as it lay
    bool m_solids_all_stale = false;      // every line is to gather afresh (the list was cleared): no need to look for which
    std::vector<RopeBody> m_bodies;
    std::vector<RopeCapsule> m_body_capsules;
    std::vector<RopeCapsule> m_body_was;         // each capsule where it was as the last step was taken (itself, for one not known then)
    std::vector<RopeBody> m_stepped_bodies;      // the bodies as the last step was taken
    std::vector<RopeCapsule> m_stepped_capsules;
    void wake_near(const RopeSolid& solid);
    // The capsules near `line` put in its space (true: one of them holds a point of it).
    bool gather_capsules(Line& line, const world::Transform& place);
    std::vector<RopeMover> m_movers;         // by id
    std::vector<RopeSolid> m_mover_was;      // each where it was as the last step was taken (itself, for one not known then)
    std::vector<u8> m_mover_stirs;           // each: new, or moved since then (it wakes what it touches)
    std::vector<RopeMover> m_stepped_movers; // the movers as the last step was taken, by id
    std::vector<RopeMover> m_given_movers;   // set_movers' own: the good ones as given
    std::vector<std::pair<u64, u32>> m_mover_order; // and their order by id, then as given
    // The movers near `line` put in its space (true: one that stirs is at a point of it).
    bool gather_movers(Line& line, const world::Transform& place);
    void wake_lying_on(const RopeSolid& solid); // sleeping lines whose sphere reaches it
    void gather(Line& line, const world::Transform& place);
    // `solid` in the space of what is at `place` (as one that stands).
    static Line::Solid local_of(const RopeSolid& solid, const world::Transform& place);
    // What it ran through and is out of keeps it out again; true: something does.
    bool unthread(Line& line, const world::Transform& place);
    // The solids a tied line's long pieces run through are let through it (its end was taken through them).
    void let_through(Line& line, const world::Transform& place);
    void thread(Line& line, const Vec3& up, bool made);
    void lift(Line& line, const Vec3& up);
    u32 lay_moved(Line& line, const world::Transform& place);
    RopeStats m_stats;
};

} // namespace giant::sim
