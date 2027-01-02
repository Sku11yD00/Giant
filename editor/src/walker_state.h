// The editor's walkers: entities sent walking somewhere (walk_to) while the
// physics simulates, each a physics character (sim/physics.h) that follows
// a path NavState finds (nav/follow.h: corners in turn, slowing at the end,
// stepping round other walkers near). They walk up steps and slopes and
// stop at walls as the player does, and are drawn where they walk (handed
// to the scene's drawing with the swings' poses: moved in place, kept out
// of the voxel world); the scene keeps where they were put.
//
// An entity walks with no body of its own (body "none": else its body
// would stand where it was, and the map would count it in the way). Its
// feet are its origin for meshes and kits, its bottom for cubes and
// spheres; its character is as wide as it (0.2 m round up to the map's
// agent radius) and, for
// a cube or sphere, as tall. One stuck (nearer its path's end by under a third of what it
// was steered to in 2 s of simulated time) looks for the way again (three
// times; then it has failed). A shot or a ray that meets one names its
// entity (its character's body carries it). Stopping the simulation (or another
// scene) lets every walker go.
//
// One grown (GrowthState, through `size_of`) walks at its size: its
// character as wide and tall and stepping as high as it now is (made again
// as it grows, a fiftieth at a time), its speed by the square root of its
// size (pace(): a stride as many times longer, taken as many times the
// root slower, as anything that large and heavy walks; its clips are played
// that much slower: tempo()), keeping as far from others, and they from
// it, as its size asks; it steps over those under a third its width.
// Past k_stride_radius wide it strides: no character (one that wide
// sweeps every triangle under it), its feet follow the fixed world by a
// few rays a fixed step: up what is no higher than its step (a house under
// a hundred-metre giant's knee is stood on), stopped by what is higher
// (sliding along it), falling where there is nothing; its way is straight
// to where it is going (the map is a person's). Then nothing is pushed by
// it and the player is not kept out of it: it has no body.
//
// View state: not undone; game saves keep the walkers (GameSaves: where
// each stands and is going, made again with `resume`), but not those of
// people's entities (people_state.h: theirs walk their trips).
#pragma once

#include "nav_state.h"
#include "physics_state.h"

#include "giant/nav/follow.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class WalkerState {
public:
    WalkerState(PhysicsState& physics, NavState& nav);
    ~WalkerState();
    WalkerState(const WalkerState&) = delete;
    WalkerState& operator=(const WalkerState&) = delete;

    enum class Phase : u8 { searching, walking, arrived, failed };
    static const char* to_string(Phase phase);

    struct Walker {
        world::EntityId entity = 0;
        sim::CharacterId character = sim::k_no_character;
        NavState::SearchId search = 0; // while searching
        NavState::SearchId next_search = 0; // head_for: the way to `next_target`, looked for as it walks on
        DVec3 next_target{};
        u32 missed = 0; // head_for: ways not found (it kept the one it had)
        bool seeking() const { return phase == Phase::searching || next_search != 0; } // a way is being looked for
        nav::PathFollower follow;
        nav::FollowSettings settings;
        DVec3 target{};
        Phase phase = Phase::searching;
        std::string reason; // why it failed
        bool cut_off = false;  // it stands on what the map has no way from (a roof without stairs): its way begins on the ground below,
        double cut_from = 0.0; // at this height
        bool cut_unsure = false; // whether it is, is looked at again at its first step on the ground (its way was found in the air)
        double sought_y = 0.0; // how high its feet were as its way was looked for (from far over where it lands, that says nothing),
        double next_sought_y = 0.0; // and the one to `next_target`,
        bool next_in_air = false;   // from where it was not on the ground
        double edge_for = 0.0; // simulated seconds it has stood at that roof's edge, kept from going on
        double told_for = 0.0; // ... and by those who have said that no way leads down, since it last got on,
        double told_left = 0.0; // with so many metres of its way left
        bool given = false;    // its way was given (a trip's), not found on the map: that it leads there is not known
        bool asked = false;    // ... and at its end, a storey off, it looks on the map for the rest of it
        double short_of = 0.0; // failed, as near as it gets but on another storey: metres up (over 0) or down to where it was sent
        double lift = 0.0;  // its origin above its feet
        Quat rotation{};    // as the scene has it, its turn about y taken out (`yaw` puts one back)
        Vec3 scale{1.0f, 1.0f, 1.0f};
        float yaw = 0.0f;   // radians about +y, where it faces
        Vec3 velocity{};    // as steered
        DVec3 feet{};       // where its feet are (last step)
        DVec3 stuck_from{};
        double stuck_for = 0.0;   // simulated seconds since stuck_from
        double left_from = 0.0;   // metres of its path it had left then
        double expected = 0.0;    // metres it was steered to walk meanwhile
        double near_end_for = 0.0; // simulated seconds within 3 m of the end
        // Its end crowded (nav::Steering): going round the crowd, or to a place beside those standing.
        double rounded_for = 0.0; // simulated seconds it has gone round (nav::gather_radius)
        double crowded_for = 0.0; // ... and since it was last looked at whether it gets on there,
        DVec3 crowded_from{};     // from here
        bool turned = false;      // kept from going round one way: it goes the other
        void crowd_anew() { // (sent somewhere else)
            rounded_for = crowded_for = 0.0;
            turned = false;
            sought = jams = squeeze = 0;
            cut_unsure = false;
            short_of = 0.0;
            given = asked = false;
            jammed = false;
            least_left = -1.0;
            slipped = backed = slip_known = false;
            slip_out = edge_for = told_for = 0.0;
            past = 0;
            follow.forget_side();
        }
        float height = 1.8f;      // its character's, at the scene's size (as settings.radius and speed are)
        u32 squeeze = 0;  // times it was held up lately, near `squeezed_at`: it keeps less room to the others
        DVec3 squeezed_at{};
        // Wedged among others for long: it slips through them, until clear of them all (sim::CharacterInput::slips).
        bool slips = false;
        bool slipped = false; // ... which it has tried hereabouts: not again until it has got on
        double slip_out = 0.0; // simulated seconds it has been going out of those it slipped into
        DVec3 slip_from{};     // where it began to slip
        bool slip_known = false; // slip_from is a place it has been
        // Held up by one who comes the other way, with no room for both (a doorway): the two brush past each other
        // (sim::CharacterInput::past), until they are clear of each other or for so many simulated seconds.
        world::EntityId past = 0;
        double past_for = 0.0;
        bool backed = false;     // come to rest inside others, it has gone back out once
        double least_left = -1.0; // the least of its path it had left when found stuck (less than 0: never yet)
        // Whether the map has ground all round `level_at` with no drop in it, as it did at look `level_look`.
        DVec3 level_at{};
        u64 level_look = 0;
        bool level = false;
        DVec3 rested_at{};    // at rest: where it last looked for a drop beside it
        bool on_lip = false; // ... and found one: it steps back from it
        // At rest, it stepped aside for one held up behind it (step_aside).
        struct Aside {
            DVec3 from{};         // where it goes back to
            Vec3 dir{};           // the way it steps, until nobody is held up by it
            float nearest = 0.0f; // metres from there it has come within, going back this time
            double kept = 0.0;    // simulated seconds since it last came nearer
            double wait = 0.0;    // ... before it tries again
            u32 tries = 0;        // given up so far
            bool slip = false;    // kept from its place by those between: it goes back through them
        };
        std::optional<Aside> aside;
        u32 sought = 0;   // times its way was looked for again at a crowded end it could not get to
        bool jammed = false; // against another on its way too since it was last looked at for being stuck
        u32 jams = 0;     // times it was stuck among others walking (its way looked for again, not counted)
        u32 searches = 0; // the way looked for (1 + times stuck)
        float size = 1.0f;      // times the scene's scale it walks at (size_of)
        float made_size = 1.0f; // its character's
        bool striding = false;  // too wide for a character: its feet follow the ground by rays
        DVec3 previous{};       // striding: its feet before the last fixed step
        float fall = 0.0f;      // striding: metres a second down
        bool shoving = false;   // striding: held by what is breakable, pushing it (its last step)
        bool grounded = false;  // striding: stood on the ground after its last step
        bool waiting = false; // striding: nothing under it at its last step (it waits; not stuck while ground there is on its way)
        // Nav links on its way (world::NavLink): its path is walked a stretch at a time. `follow`
        // has the stretch up to where the next link is taken; `rest` is its way from that link's
        // far end on (empty: no link ahead), `rest_links` per corner of it the link that comes to
        // it (its place in the scene's list; nav::k_no_link: walked).
        std::vector<DVec3> rest;
        std::vector<u32> rest_links;
        // Crossing one now: moved along it (not steered), from where it left the ground to the
        // link's far end.
        struct Crossing {
            DVec3 from{}, to{};
            double seconds = 0.0; // the whole crossing's
            double done = 0.0;    // of them
            float arc = 0.0f;     // metres its hop rises over the straight line, at the middle
            world::NavLinkKind kind = world::NavLinkKind::jump;
            u32 link = 0;         // its place in the scene's list when taken
            DVec3 link_from{}, link_to{}; // the link's own ends then (which link it is, wherever the list puts it since)
            std::vector<DVec3> rest; // its way on from where it lands (emptied if it is given another meanwhile)
            std::vector<u32> rest_links;
        };
        std::optional<Crossing> crossing;
        double link_wait = 0.0; // simulated seconds it has waited for the far end of the link before it to be free
        // Where it last came off a link, until it is clear of there (the line for the way back stands
        // round it: slow going out of it is not being stuck).
        std::optional<DVec3> landed;
        double turn_wait = 0.0; // ... and for its turn on the link (another over it; world::NavLink::together)
        u64 waited_at = 0;      // the look (m_looks) it last waited at a link in: a wait not gone on with is over
        u64 lined_at = 0;       // the look it was last in the line for a busy link (at its start, or behind one who is)
        // Where it last stood on the ground, a step or so apart (the older first): one that falls out of the
        // world is put back there (the newer may be the edge it went over).
        std::optional<DVec3> stood[2];
        std::optional<DVec3> tried; // where that was last looked at (on a raft it is no place to be put back)
        u32 fell = 0;   // times it was put back so
        u32 falls = 0;  // ... since it was sent where it is going
        double back_for = 0.0; // simulated seconds since it was put back (counted to k_back_seconds)
        double seek_in = 0.0;  // ... till its way is looked for again: the map may not have the ground there yet
        bool lost = false; // fallen, and no ground anywhere it stood: held down there till there is some again
        float radius() const { return settings.radius * size; }
    };

    // How many times the scene's scale each walks at (GrowthState::size); not set: all at 1.
    std::function<float(world::EntityId)> size_of;
    // Times its speed at the scene's size one `size` times as large walks, and times as fast
    // its clips play (the two multiply to its stride: `size` times as long).
    static float pace(float size);
    static float tempo(float size);
    // Wider than this (metres, its radius at its size) one strides.
    static constexpr float k_stride_radius = 1.5f;
    // Of its radius, how near one striding comes to what is breakable (its body's own depth).
    static constexpr float k_core_share = 0.4f;
    // What it steers by at its size (speed, radius and the distances of `settings`).
    static nav::FollowSettings sized(const Walker& w);
    // How it moves as its clips have it (AnimationState::goal_of's velocity): at the scene's
    // size, at their own tempo.
    static Vec3 clip_velocity(const Walker& w);
    // Characters made again for their size in one step at most (those furthest from their size first).
    u32 fits_per_step = 8;
    // Where its feet are and how it moves now (its character's, or its stride's).
    struct Standing {
        DVec3 feet{};
        Vec3 velocity{};
    };
    std::optional<Standing> standing(world::EntityId id) const;
    // Whether `id` would stride at the size it has now (walking or not): its way is not the map's.
    bool strides(const world::Scene& scene, world::EntityId id) const;

    // Where one crossing a link is, `t` (0 to 1) of the way over.
    static DVec3 crossing_point(const Walker::Crossing& c, double t);
    // A climb's pace, times its walk's.
    static constexpr double k_climb_pace = 0.5;
    // Links crossed by walkers, ever.
    u64 crossed() const { return m_crossed; }
    // Walkers put back where they stood after falling out of the world, ever (sim::PhysicsWorld::fall_floor);
    // one with no ground left there is looked at again every k_lost_look steps, held where it fell to.
    // One put back over k_most_falls times on one way gives it up (it walks off an edge each time).
    static constexpr u64 k_lost_look = 30;
    static constexpr u32 k_most_falls = 6;
    static constexpr double k_back_seconds = 15.0; // no way found so soon after: looked for again each second
    u64 fallen() const { return m_fallen; }
    // Walkers waiting now for their turn on a link another is over.
    u32 waiting_turns() const { return m_waiting_turns; }
    static constexpr usize k_max_walkers = 512;
    static constexpr u32 k_max_searches = 4;

    // Sends `id` walking to `to` at `speed` (m/s): along `path` (corners
    // from where it stands, a found search's) when given, else along the
    // way NavState finds over the next frames. Empty: done; else why not.
    // `pack`: metres from the path's end within which one standing in
    // the way ends the walk (nav::FollowSettings::pack; 0 for a path that
    // is a stretch of a longer way). `moving`: how one not walking yet
    // moves already as it begins (a person given its entity part way along
    // its trip: it does not start from a standstill).
    std::string walk_to(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed,
                        const std::vector<DVec3>* path = nullptr, float pack = nav::FollowSettings{}.pack,
                        const Vec3* moving = nullptr);
    // Sends one walking somewhere else without stopping it (what follows something that moves):
    // one walking keeps to the way it has until the new one is found (striding: straight there
    // at once), and keeps it if none is (`missed` counts those); one still looking for its way,
    // or not walking, is sent as walk_to sends it. How far it has got is kept, so one held up
    // is still found stuck. Empty: done; else why not.
    std::string head_for(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed);
    // The nav links on the path one was just sent along with walk_to's `path` (the search's
    // path_links, one a corner): it crosses them as one that found its own way does.
    void set_path_links(const world::Scene& scene, world::EntityId id, const std::vector<u32>& links);
    // Stops one where it is, at once and with no way looked for (arrived there). False: no walker.
    bool halt(world::EntityId id);
    // The same for one still on its way, or that would be again once what it stands on moves (no way led down).
    void stay(world::EntityId id);
    // Turns one standing (arrived or failed) to face `yaw` (radians about +y). False: not
    // standing, or no walker.
    bool face(world::EntityId id, float yaw);
    // Its radius at the size it has now (walking or not; 0: no entity).
    float radius(const world::Scene& scene, world::EntityId id) const;
    // A walker as a game save had it: where its feet were, which way it
    // faced, how it moved, where it was going and how far it had got.
    struct Resume {
        DVec3 feet{};
        float yaw = 0.0f;
        Vec3 velocity{}; // its character's (falling too)
        DVec3 target{};
        float speed = 1.4f;
        Phase phase = Phase::searching; // searching or walking: the way looked for again from its feet
        std::string reason;             // failed: why
        double short_of = 0.0;          // failed: see Walker::short_of
    };
    // Puts `id` back as `r` has it (made again there if it is walking now).
    // Empty: done; else why not (as walk_to).
    std::string resume(const world::Scene& scene, world::EntityId id, const Resume& r);
    // Where its feet are now (its character's; else where the scene has it).
    std::optional<DVec3> feet_of(const world::Scene& scene, world::EntityId id) const;
    // Lets it go (drawn where the scene has it again). False: not walking.
    bool stop(world::EntityId id);
    void clear();
    const Walker* find(world::EntityId id) const;
    // Where a walker is drawn standing on its feet as they are (as poses() has it once it has stepped).
    static world::Transform stands(const Walker& w);
    usize size() const { return m_walkers.size(); }
    // Of this scene and the physics' run now (else they are let go on the next step).
    bool current(const world::Scene& scene) const {
        return scene.identity() == m_scene && m_physics.runs() == m_run;
    }
    const std::unordered_map<world::EntityId, Walker>& walkers() const { return m_walkers; }

    // Each frame (and fixed step) before the physics steps: searches taken,
    // each walker steered. Walkers whose entity went (or the simulation
    // stopped, or another scene) are let go.
    void before_step(const world::Scene& scene, double seconds);
    // After it steps: where each is drawn (between the last two steps).
    void after_step();
    // Once what they ride was sent where this frame's pose has it (a giant's hand, a limb: after
    // the animation), those on something moving drawn on it again (cheap: one lookup a walker).
    void follow_rides();

    // An entity that does not walk, drawn where its owner says with the
    // walkers' poses (the player's figure: PlayState::figure_pose): its feet
    // at `feet` (its origin as far over them as a walker's), facing `yaw`
    // (radians about +y, as a walker's), at the scene's scale. Call each
    // frame it is to be drawn so; let_go() has it drawn where the scene has
    // it again. False: no such entity, it walks, it has a body, or it is a
    // decal or cloth (as for walking). Held ones are let go
    // with the walkers (the simulation stopped, another scene).
    bool hold(const world::Scene& scene, world::EntityId id, const DVec3& feet, float yaw);
    bool let_go(world::EntityId id);
    bool holds(world::EntityId id) const { return std::find(m_held.begin(), m_held.end(), id) != m_held.end(); }

    const std::unordered_map<world::EntityId, world::Transform>& poses() const { return m_poses; }
    // Moved since the last call (moved in place); posed or let go since
    // (their cells built again: drawn as moving, or not).
    std::vector<world::EntityId> take_moved();
    std::vector<world::EntityId> take_redraw();

    // Others to keep clear of besides the walkers (the player), set each
    // frame by its owner.
    std::vector<nav::Neighbour> others;

private:
    void drop(world::EntityId id);
    std::string start(const world::Scene& scene, world::EntityId id, const DVec3& to, float speed,
                      const std::vector<DVec3>* path, const Resume* from);
    bool make_character(Walker& w);
    float radius_of(const world::Entity& e) const; // at the scene's size
    sim::CharacterDesc describe(const Walker& w) const;
    // Its character (or none: striding) as its size now asks. False: the physics refused.
    bool fit(Walker& w);
    // Looks for the way from its feet (striding: straight there).
    void seek(Walker& w);
    void stride(Walker& w, u32 steps);
    // Its path's links, from the search that found it (after follow.set_path).
    static void take_links(const world::Scene& scene, const std::vector<u32>& links, Walker& w);
    // Forgets the links ahead (its path is another's now, or none).
    static void drop_way(Walker& w);
    // Where a way looked for now starts: its feet, or where it lands if it is over a link.
    static DVec3 from_where(const Walker& w);
    u64 m_crossed = 0;
    u64 m_fallen = 0;
    void again(Walker& w); // its way looked for anew from where it is now
    void mind_fall(const world::Scene& scene, Walker& w); // keeps where it stood; puts it back there, fallen
    u32 m_waiting_turns = 0;
    // Scratch: the links walkers are over this step, by their ends, and the longest anyone has waited for a
    // turn on each (the turn is that one's).
    struct Over {
        DVec3 from{}, to{};
        bool crossed = false;  // someone is over it
        double waited = 0.0;   // the longest wait for it
    };
    std::vector<Over> m_over;
    // Scratch: those come to rest where they were sent, and the room each takes up (nav::room_of).
    struct Underfoot; // what one stands on (a nav::Ground)
    Underfoot underfoot(Walker& w) const;
    bool pressed(const Walker& w) const;
    struct There {
        DVec3 target{};
        double at_height = 0.0; // its feet's
        float size = 1.0f;
        double room = 0.0;
    };
    std::vector<There> m_there;
    Over* over(const DVec3& from, const DVec3& to, bool add);
    bool in_line_for(const world::Scene& scene, const Walker& w);
    u64 m_looks = 0; // steps looked at (before_step's)

    PhysicsState& m_physics;
    NavState& m_nav;
    u64 m_scene = 0;
    u64 m_run = 0;   // the physics' run they were made in
    u64 m_steps = 0; // the physics' fixed steps, as last seen
    u64 m_stride_steps = 0; // and as last stridden
    struct Big {
        world::EntityId id = 0;
        nav::Neighbour as;
    };
    std::vector<Big> m_big; // scratch: those wider than a square of the grid
    double m_since_slip = 1e9; // simulated seconds since anyone slipped (long ago: nobody is looked for inside another)
    struct Refit {
        world::EntityId id = 0;
        float off = 0.0f; // how far its size is from its character's (a share)
    };
    std::vector<Refit> m_refit; // scratch: those whose characters are to be made again
    std::unordered_map<world::EntityId, Walker> m_walkers;
    std::unordered_map<world::EntityId, world::Transform> m_poses;
    std::vector<world::EntityId> m_moved;
    std::vector<world::EntityId> m_redraw;
    std::vector<world::EntityId> m_held; // posed by hold(), not walkers
    // `id` drawn at `t` from now (as moving from its first pose).
    void pose(world::EntityId id, const world::Transform& t);
    std::vector<nav::Neighbour> m_near; // scratch
    // Walking and held up by others (squeeze): who stands in its way steps aside.
    struct Held {
        DVec3 feet{};
        Vec3 dir{};  // the way it goes on
        float radius = 0.0f, height = 0.0f;
        DVec3 target{};
    };
    std::vector<Held> m_held_up; // scratch
    static sim::CharacterInput standing(const Walker& w); // told to stand
    static bool lets_by(const Walker& w);
    // As near as it gets: there, or on another storey than where it was sent.
    bool floor_at_target(const Walker& w) const;
    void come_to_rest(Walker& w);
    bool stands_apart(const Walker& w, double from, const DVec3& to) const;
    static bool sought_elsewhere(const Walker& w);
    world::EntityId held_by(world::EntityId id, const Walker& w) const; // who comes the other way, right up against it (0: nobody)
    bool room_beyond(world::EntityId id, const Walker& w, bool met = false) const;
    bool stood_on(world::EntityId id, const Walker& w, const DVec3& at, bool* lets = nullptr) const; // (lets: by one who lets others by)
    Vec3 out_of_others(world::EntityId id, const Walker& w, float within = 0.05f, bool staying = false) const;
    Vec3 step_aside(Walker& w, double simulated) const; // its velocity (0: it stands)
    std::unordered_map<world::CellCoord, std::vector<world::EntityId>, world::CellCoordHash> m_grid; // scratch: by 2 m square
};

} // namespace giant::editor
