// The editor's physics: the scene's bodies (giant/sim), and simulating them.
//
// The bodies follow the scene always (a bounded share of the work each
// frame), so raycasts answer and simulating starts at once. Simulating is
// view state, as a play button: while on, time moves the dynamic entities,
// which are drawn where they are (poses beside the scene, never written
// into it: undo, saving and the scene's own transforms keep where things
// were put). Turning it off puts every one back where the scene has it.
// Edits while simulating follow (an entity moved is put there, at rest;
// one added joins in). The scatter trees near the camera stand as trunks
// (sim::Forest, fed from the scatter placer); struck while simulating they
// topple, and stopping stands them up again. What comes down throws up
// dust (sim::Dust), drawn by the renderer; far from the camera pieces come
// down as rubble and trees are laid down, with no bodies.
#pragma once

#include "giant/core/jobs.h"
#include "giant/sim/ballistics.h"
#include "giant/sim/dust.h"
#include "giant/sim/forest.h"
#include "giant/sim/physics.h"
#include "giant/sim/scene_physics.h"
#include "giant/world/crush_map.h"
#include "giant/world/ground_damage.h"
#include "giant/world/scene.h"
#include "hit_targets.h"
#include "scatter_placer.h"
#include "damage_marks.h"
#include "destruction_quality.h"
#include "water_movers.h"
#include "water_drips.h"
#include "wet_things.h"

#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

class LiveReport;
class MeshCollision;

class PhysicsState {
public:
    PhysicsState();

    bool simulating() const { return m_on; }
    // A game save's dynamic body put back where it was, at rest (while
    // simulating: sim::ScenePhysics::place). False: not now, not such a body.
    bool place_body(world::EntityId entity, const DVec3& position, const Quat& rotation) {
        return m_on && m_bodies.place(entity, position, rotation);
    }
    // Counts starts: a walker made in another run (stopped and started
    // since, even within a frame) is let go.
    u64 runs() const { return m_runs; }
    // Starts, or stops (every moved entity drawn where the scene has it again).
    void set_simulating(bool on);
    // Each frame before update, once the placer is updated: the scatter
    // trees in reach of `camera` given to the forest (a bounded share of
    // the cells placed anew: at most points_per_feed points looked at, or one cell).
    void feed_forest(const world::Scene& scene, const ScatterPlacer& scatter, const DVec3& camera);
    u32 points_per_feed = 1u << 15;
    // Each frame, with what the scene changed since the last call: brings
    // the bodies in line (within the budgets) and, while simulating, moves
    // time on.
    void update(world::Scene& scene, const world::SceneChanges& changed, double seconds);
    // Brings the bodies wholly in line now (a raycast's or step_physics's
    // answer): with what the frame took from the scene and has not handed
    // over yet (take_frame_changes, when set), and what the scene has not
    // handed out.
    void flush(world::Scene& scene);
    std::function<world::SceneChanges()> take_frame_changes;
    // Run first by flush and catch_up (when set): what changed since the frame has its meshes made (follow_made_meshes).
    std::function<void()> before_flush;
    // Whether a tree's wood has the meshes that draw it cut (MeshLibrary::Mesh::chop); none: not
    // read yet. Not set: by its name alone.
    std::function<std::optional<bool>(std::string_view mesh)> has_cut_meshes;
    // Where a tree's trunk breaks once it is down (MeshLibrary::Mesh::Chop::break_at: metres over its
    // foot at scale 1; 0: it does not; none: not read yet). Not set: no trunk breaks again.
    std::function<std::optional<float>(std::string_view mesh)> break_height;
    // Whether a scatter tree of this item can be chopped to a stump, or snap.
    bool can_be_drawn_cut(const world::ScatterItem& item, const world::Scene* scene) const;
    // As flush, within the budgets of a frame (starting play): what the
    // scene changed is queued and a share made; the rest follows.
    void catch_up(world::Scene& scene);
    // `steps` fixed steps at once (step_physics); the poses follow. Around
    // each, `before_fixed_step` and `after_fixed_step` (when set) steer
    // what walks and pose it (WalkerState).
    u32 run_steps(u32 steps);
    // Each frame once a cutscene has posed its entities (`posed`: its tracks', in the view): while
    // simulating, each one with a body drives it (kinematic while it does, whatever its own body:
    // it pushes what is in the way, reaching its pose in the next step; a move faster than
    // k_drive_jump_speed over the frame's `seconds` (and over k_drive_jump_least metres), a cut
    // or a loop going round, puts it there at once). Kits stay fixed. Those no longer posed, or
    // all when not simulating, are let go: made again as the scene has them (a dynamic one where
    // it was last driven). A lookup each when the set is the same; nothing allocated once grown.
    // Called before update's step (main), so each body is where it is drawn once the frame's fixed
    // step runs and carries what stands on it; a track's scale over the scene's scales its body's shape.
    void drive_posed(const world::Scene& scene, const std::unordered_map<world::EntityId, world::Transform>& posed,
                     double seconds);
    static constexpr double k_drive_jump_speed = 120.0; // m/s
    static constexpr double k_drive_jump_least = 0.5;   // m
    usize driven() const { return m_bodies.driven_count(); }
    std::function<void(double seconds)> before_fixed_step;
    std::function<void()> after_fixed_step;

    // Where simulating has moved dynamic entities to (the renderer draws
    // them there); and which to draw again (taken by the frame).
    const std::unordered_map<world::EntityId, world::Transform>& poses() const { return m_bodies.poses(); }
    std::vector<world::EntityId> take_redraw() { return m_bodies.take_redraw(); }
    bool as_kept(world::EntityId entity) const { return m_bodies.as_kept(entity); }
    const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>& piece_poses() const {
        return m_bodies.piece_poses();
    }
    // Of the posed entities, those whose bodies moved lately (kept out of the voxel world).
    const std::unordered_set<world::EntityId>& moving() const { return m_bodies.moving(); }
    // A blow (impact command): breakable kits' pieces in reach come loose,
    // and trees in reach topple (the scatter cells in the blow given to the
    // forest first, at most points_per_impact points: far ones are laid down).
    struct Impact {
        usize loosened = 0; // kit pieces
        usize felled = 0;   // trees
    };
    // `from` (0: none): the entity whose own blow it is (its footfall), blow_from() while
    // on_impact is told: it is not dropped by it. `points` (0: points_per_impact): the most
    // scatter points given to the forest for this blow.
    Impact impact(const DVec3& point, float radius, float impulse, world::EntityId from = 0, u32 points = 0);
    // While simulating, an axe's blow along a ray: the first thing within `reach` metres; if
    // that is a scatter tree's trunk, `damage` deepens its notch (sim::Forest::chop), and the
    // blow that takes the last of its health fells it toward the notch.
    struct ChopHit {
        bool hit = false;  // the ray struck something
        bool tree = false; // a standing tree's trunk, and the blow counted
        DVec3 point{};
        world::CellCoord cell{};
        u32 tree_point = 0;
        sim::Forest::ChopResult chop;
    };
    ChopHit chop(const DVec3& origin, const Vec3& direction, float reach, float damage);
    // While simulating, a tool swung along a ray (a sledgehammer): the first thing within `reach`
    // metres takes `impulse` (N s). A breakable kit's piece wears by it as by shots, and is thrown
    // the way of the swing when it gives; one already down comes apart; a loose thing is pushed.
    // Marked, told as a blow (blows(), breaks_told()). `ignore`: a body it passes (the swinger's).
    // The first thing along a ray (characters passed, and `ignore`): what it is of.
    struct Aim {
        bool hit = false;
        DVec3 point{};
        Vec3 normal{};
        world::Surface surface = world::Surface::standard;
        world::EntityId entity = 0;
        std::optional<u32> piece; // a kit's
        sim::BodyId body = sim::k_no_body;
        u32 part = 0;
    };
    Aim aim(const DVec3& origin, const Vec3& direction, float reach, sim::BodyId ignore = sim::k_no_body) const;
    struct Swing : Aim {
        usize loosened = 0; // pieces that came loose, or it came apart into
    };
    // What is loose thrown off a blast (sim::ScenePhysics::throw_loose; impact is the blow that breaks).
    usize throw_loose(const DVec3& point, float radius, float impulse) { return m_on ? m_bodies.throw_loose(point, radius, impulse) : 0; }
    Swing swing(const DVec3& origin, const Vec3& direction, float reach, float impulse, sim::BodyId ignore = sim::k_no_body);
    // A foot of `from`'s swung from `origin` along `way`, `reach` metres on this frame: what stands
    // there takes `impulse` (N s; under a fifth of what a piece takes it does nothing to it), and what
    // gives is gone through to what stands behind; `held` when something stood. What is loose goes off
    // no faster than `speed` (m/s, the foot's). Her own limbs and characters are passed. The first
    // thing met is marked and told.
    struct Kick {
        bool hit = false;
        bool held = false;
        DVec3 point{};   // where it first met something
        DVec3 held_at{}; // held: where what held it did (it may have gone through a pane first)
        Vec3 held_out{}; // and which way what held it faces there
        Vec3 normal{};
        world::Surface surface = world::Surface::standard;
        world::EntityId entity = 0;
        std::optional<u32> piece;
        usize loosened = 0;
        u32 blows = 0;
    };
    static constexpr u32 k_most_kicked = 8; // walls one behind another, a frame
    static constexpr float k_least_kick_mark = 600.0f; // N s: a body or a foot marks what never breaks from this
    // What one kick has struck so far, over all its calls: each thing takes its blow once, however
    // many looks (and frames) its foot takes to go by.
    struct Kicked {
        std::vector<sim::BodyId> loose;                              // sent off: gone through
        std::vector<sim::BodyId> heavy;                              // sent off, and too heavy to go through
        std::vector<std::pair<world::EntityId, u32>> stood;          // struck and still standing
        u32 blows = 0;                                               // given what stands
        bool gave = false;                                           // something that stood gave way
        bool told = false;
    };
    static constexpr float k_most_kick_told = 60000.0f; // N s: the most a kick's own dust and sound are sized by
    static constexpr float k_stops = 8.0f;    // times the weight behind a foot: heavier, a loose thing stops it
    static constexpr usize k_most_sent = 256; // loose things a kick sends off
    Kick kick(world::EntityId from, const DVec3& origin, const Vec3& way, float reach, float impulse, float speed, Kicked& kicked,
              std::optional<Vec3> push = {});
    // A limb's blow told round `point` to what has no body of its own to be met there (on_impact:
    // people, who fall, ropes, cloth, what swings): it breaks and marks nothing, and is no bang
    // (stirring(), while it is told).
    void stir(world::EntityId from, const DVec3& point, float radius, float impulse);
    bool stirring() const { return m_stirring; }
    world::EntityId blow_from() const { return m_blow_from; }
    // The blows struck while simulating, as they come: each impact() (a footfall's: `from` its
    // giant) and each hit of a giant's limb on something fixed (a kick, a shoulder pushing into a
    // wall: sim::ContactHit::striker; `from` the giant whose limb it is, radius the contact's,
    // 0). What reacts to blows with no body of its own takes them each frame;
    // at most k_most_blows wait (the oldest go first).
    enum class BlowKind : u8 { footfall, limb };
    struct Blow {
        BlowKind kind = BlowKind::footfall;
        world::EntityId from = 0;
        DVec3 point{};
        float radius = 0.0f;
        float impulse = 0.0f; // N s
        Vec3 direction{};     // impact(): none (all round)
        bool pressed = false; // a limb's blow pushing on (sim::ContactHit::pressed)
    };
    static constexpr usize k_most_blows = 1024;
    std::vector<Blow> take_blows() { return std::exchange(m_blows, {}); }
    const std::vector<Blow>& blows() const { return m_blows; }
    // `from` walking into what `on` met with its whole body, held by it (a striding giant against a
    // wall): pushed with `impulse` (N s) along `way` (unit), worn as by a limb pushing on, marked,
    // told as a limb's blow; what gives is thrown at `speed` (m/s).
    void shove(world::EntityId from, const sim::RayHit& on, const Vec3& way, float impulse, float speed);
    // Blows of a kind since the simulation began (get_physics' `blows`).
    u64 blow_count(BlowKind kind) const { return m_blow_counts[static_cast<usize>(kind)]; }
    u32 points_per_impact = 1u << 16;
    // Told of each blow (impact) and of the shots' hits as they are taken
    // (pushes, wear): what else they move (swinging things, cloth:
    // connect_blows). Null: nothing else.
    std::function<void(const DVec3& point, float radius, float impulse)> on_impact;
    // The dust in the air (drawn by the renderer), moved by `wind` (m/s:
    // the weather's, set each frame) while simulating; stopping clears it.
    const sim::Dust& dust() const { return m_dust; }
    // Dust thrown up off the ground at `at`, `across` metres wide (a footfall); only while simulating.
    void puff(const DVec3& at, float across);
    // What broke, gave and landed since clear_breaks() (BreakEffects takes them each frame).
    const sim::BreakEvents& breaks_told() const { return m_bodies.breaks_told(); }
    void clear_breaks() { m_bodies.clear_breaks(); }
    // Its emits since the last call forgotten (after the effects have followed them).
    void clear_dust_events() { m_dust.clear_events(); }
    Vec3 wind{};
    // A dent pressed into the ground at `at` (x, z) while simulating: a
    // crater (with dust), a footprint. The scene's terrain changes, so all
    // that follows the ground follows; stopping puts it back exactly (the
    // next update), and saving saves the ground as it was (GroundAsSaved).
    // Returns the tiles it changed.
    usize dent(world::Scene& scene, const world::Dent& dent, const DVec3& at);
    // The dents pressed since the last take (each that changed the ground;
    // at most k_dents_kept, the oldest dropped): what stirs water up.
    struct DentMark {
        world::Dent dent;
        double x = 0.0;
        double z = 0.0;
    };
    static constexpr usize k_dents_kept = 64;
    std::vector<DentMark> take_dents() { return std::exchange(m_dents, {}); }
    // Blows on the open ground since the last take, from k_least_knock on (what fell or was thrown on it: a car, a
    // slab off a building; at most k_dents_kept, the oldest dropped): what cracks a road.
    struct GroundKnock {
        DVec3 at{};
        float impulse = 0.0f; // N s
    };
    static constexpr float k_least_knock = 10000.0f; // (1.5 t let fall from 2 m)
    std::vector<GroundKnock> take_knocks() { return std::exchange(m_knocks, {}); }
    const world::GroundDamage& ground() const { return m_ground; }
    // What stomps did to the GPU's small foliage (bent, torn out), and the cells whose crush changed
    // since last taken (the renderer's copy follows).
    const world::CrushMap& crush() const { return m_crush; }
    std::vector<world::CellCoord> take_crushed();
    // Ground that slid while simulating (WaterWake::Worn, piece 5a: a
    // crater's wall slumped under water): the terrain's samples inside
    // the cells i0..i1, j0..j1 of that square each take what the cells
    // round them moved by (straight between the four nearest cells'
    // middles; where the terrain's samples lie further apart than the
    // cells, the mean of the cells in a sample's own square, so no ground
    // is made or lost between them), and the tiles changed are kept aside
    // as a dent's are (stopping puts them back; a save in between does not
    // hold them). `delta`: cells x cells, cell (i, j)'s middle at
    // (x + (i + 0.5) spacing, z + (j + 0.5) spacing). Returns the tiles
    // changed (0: not simulating, while a GroundAsSaved is alive, or
    // nothing moved).
    usize wear_ground(world::Scene& scene, double x, double z, float spacing, u32 cells,
                      std::span<const float> delta, u32 i0 = 0, u32 j0 = 0, u32 i1 = ~0u, u32 j1 = ~0u);
    // Lakes the stirred water left while simulating (WaterWake::leave: a
    // crater filled beside a lake): added to the scene's water so all that
    // follows water follows them, and kept aside as the dents are: stopping
    // takes them out again (restore_ground), and a save in between does not
    // hold them (GroundAsSaved). Those whose name the scene has already,
    // or past k_max_waters, are left out. Not simulating, or while a
    // GroundAsSaved has them out: nothing.
    void leave_water(world::Scene& scene, std::vector<world::Water> lakes);
    const std::vector<world::Water>& water_left() const { return m_water_left; }
    // Lakes left taken out again now, by name (a game closed: its lakes go with its craters):
    // those still in the scene as they were left; one its author changed since is the scene's
    // own and stays. Returns how many went. While a GroundAsSaved has them out: forgotten.
    // With `on_game_ground`, those with a shore point on a tile of the game's ground go too
    // (left over a loaded game's ground since: their dents go with the tile).
    usize take_left(world::Scene& scene, std::span<const std::string> names, bool on_game_ground = false);
    // A lake left that goes on filling asleep (LakesFilling, piece 4c):
    // the lake `name` among those left stands at `level` inside `outline`
    // from now, in the scene and as kept aside alike (so it stays one of
    // those left: out of saves, gone on stopping). False (nothing done):
    // not one of those left, not simulating, while a GroundAsSaved has
    // them out, an outline that is none, or once its author changed or
    // removed it (the scene's own now: forgotten). The physics has the new
    // level at once (PhysicsWorld::set_water_levels), and wakes what
    // sleeps in that lake only with `wake` (the caller's every quarter
    // metre: debris on its bed is not kept awake while it fills).
    bool raise_left(world::Scene& scene, const std::string& name, float level,
                    std::vector<world::WaterPoint> outline, bool wake = true);
    // A river run at other levels while simulating (RiverBelow: dry below
    // a hole taking its water, piece 4b): the scene's river `name` takes
    // `path`, and its path as saved is kept aside as the dents are:
    // stopping puts it back (restore_ground), and a save or a command in
    // between works on it as saved (GroundAsSaved). settle_river puts it
    // back now. False (nothing done) where the scene has no such river,
    // not simulating, while a GroundAsSaved is alive, or once its author
    // changed its path since (it is the author's again: river_as_saved
    // has none for it then). The physics has the new levels at once
    // (PhysicsWorld::set_water_levels: the moving water stays, and only
    // what lies in that river is woken).
    bool run_river(world::Scene& scene, const std::string& name, std::span<const world::RiverPoint> path);
    void settle_river(world::Scene& scene, const std::string& name);
    const std::vector<world::RiverPoint>* river_as_saved(const std::string& name) const;
    // Stopped: the dented ground put back now (else the next update does),
    // and the water left on it taken out.
    void restore_ground(world::Scene& scene);
    // Each frame once the placer swapped in new placements: the cells the
    // forest knows that were placed again, given to it now (so their fallen
    // trees are drawn as they lie this frame, never standing).
    void refresh_forest(const world::Scene& scene, const ScatterPlacer& scatter);
    // A game save's ground (GameSaves): whole tiles pressed in over the
    // ground as authored and shown until clear_game_ground (a new scene
    // forgets it); a simulation's dents go over it and back to it, and
    // GroundAsSaved lifts it too. False: no such tile now, or another size.
    bool press_game_ground(world::Scene& scene, world::CellCoord cell, world::Terrain::Heights heights);
    // The game's ground gone (as authored again; dents simulated over it go too).
    void clear_game_ground(world::Scene& scene);
    const world::GroundDamage& game_ground() const { return m_game_ground; }
    // Dented ground streaming out and back with its cell (WorldStreaming's ground hooks), so a
    // dent does not keep its cell, and its far-ground chunk, loaded:
    // whether `cell`'s tile differs from `file_version` (its file's) by this simulation's dents
    // and a game's ground alone (not while stopped and not yet put back, or a GroundAsSaved lives);
    bool ground_can_go(const world::Terrain& terrain, world::CellCoord cell, u64 file_version) const;
    // the tile as its file has it now, the dented heights kept aside (both layers);
    void ground_go(world::Terrain& terrain, world::CellCoord cell);
    // and, its cell in again, pressed in over it as they were.
    void ground_back(world::Terrain& terrain, world::CellCoord cell);
    // Or, the tile that came back being another (an undo's), the heights kept aside forgotten.
    void ground_forget(world::CellCoord cell);
    // What a game save keeps of the ground: every tile a game's ground or a
    // simulation's dents show now, as it is (touching nothing).
    std::unordered_map<world::CellCoord, world::Terrain::Heights, world::CellCoordHash> ground_now(world::Scene& scene);
    // While one lives, the dented ground (and a game's) is as it was (a save
    // in between). They may nest: only the outermost lifts and puts back.
    class GroundAsSaved {
    public:
        GroundAsSaved(PhysicsState* physics, world::Scene& scene);
        ~GroundAsSaved();
        GroundAsSaved(const GroundAsSaved&) = delete;
        GroundAsSaved& operator=(const GroundAsSaved&) = delete;

    private:
        PhysicsState* m_physics;
        world::Scene& m_scene;
    };
    // What simulating broke, made part of the world (keep_damage): the
    // broken kit placements' pieces down where they are drawn and the felled
    // trees where they lie become the scene's kept damage (world::Scene::
    // set_damage, by cell), and the dents the ground as authored (forgotten
    // here). Bodies falling now stop where they are. Kept damage is applied
    // whether simulating or not, and stopping leaves it so. Returns what
    // changed, for an undo: the cells' damage before and after, and the
    // ground's tiles (heights and versions before their first dent, and now).
    struct KeptDamage {
        world::Damage before; // the cells it changes, as they were (no entry: none)
        world::Damage after;
        std::vector<world::GroundDamage::Kept> ground;
        usize kits = 0;   // kit placements with pieces down, kept now in all
        usize pieces = 0;
        usize trees = 0;
        usize kits_not_kept = 0; // broken placements of a kit among `not_kept`: left as they were
    };
    // `not_kept`: the kits mods brought. Their placements' damage is not kept (the record would
    // be of the mod's pieces, in the world's own files); a record the world holds stays as it is.
    KeptDamage keep_damage(world::Scene& scene, std::span<const world::Kit> not_kept = {});
    // What a game save keeps of the damage shown now, by cell, touching
    // nothing: the game's damage (world::Scene::game_damage), with what the
    // bodies have broken and the forest has felled now (as keep_damage
    // gathers them; the kept damage of the world they show is in it too,
    // as a game breaks more than the world kept, never less). Cells with
    // none are left out.
    world::Damage game_damage_now(world::Scene& scene);
    // Fallen scatter trees (drawn where they lie), and the cells to draw again (taken by the frame).
    const sim::FallenTrees& fallen_trees() const { return m_forest.fallen(); }
    const sim::ChoppedTrees& chopped_trees() const { return m_forest.chopped(); }
    std::vector<world::CellCoord> take_tree_redraw() { return m_forest.take_redraw(); }
    const sim::Forest& forest() const { return m_forest; }

    // Bullets (sim::Ballistics): fired while simulating, they fly with the
    // steps and meet what is made of what (the entity's material surface,
    // a kit piece's own; trees are wood, characters flesh, the ground dirt).
    // What they meet is pushed (dynamic bodies, by the momentum they lose)
    // and a breakable kit's pieces wear (blow_per_joule of the energy they
    // leave there, as N s, adding up to the kit's strength: then the piece
    // is shot out). Stopping clears them.
    struct ShotHit {
        sim::BulletHit hit;
        world::EntityId entity = 0;   // the entity met (0: none of the scene's)
        std::optional<u32> piece;     // a kit placement's piece
        bool tree = false;            // a scatter tree's trunk
        bool character = false;       // a character (the player, a skinned one's capsule)
        usize loosened = 0;           // kit pieces it shot out
        std::string zone;             // a skinned character's capsule or a ragdoll's bone: its zone (empty: none) and bone, as hit
        std::string bone;
    };
    // What a ray met is made of (the scene as last noticed).
    world::Surface surface_of(const sim::RayHit& hit) const;
    // k_no_bullet when refused (not simulating, bad numbers, too many flying).
    sim::BulletId fire(const sim::Shot& shot);
    // A shot flown to its end now, its hits returned (and taken: pushes,
    // wear) while simulating; not simulating, only reported.
    std::vector<ShotHit> resolve(const sim::Shot& shot);
    // Characters' capsules the bullets meet (null: none). Not owned.
    void set_hit_targets(const HitTargets* targets);
    const sim::Ballistics& ballistics() const { return m_ballistics; }
    sim::Ballistics& ballistics() { return m_ballistics; }
    // The latest hits (at most k_kept_hits), oldest first.
    static constexpr usize k_kept_hits = 256;
    const std::deque<ShotHit>& recent_hits() const { return m_recent; }
    std::function<void(std::span<const ShotHit>)> on_hits;
    // The name of the joint a ragdoll's bone follows (entity, bone of its
    // ragdoll): a hit on one is named by it, and by its zone. Null: unnamed.
    std::function<std::string(world::EntityId, u32)> ragdoll_joint;
    // Told after each step of what went into water in it (sim::WaterEntry:
    // splashes), and counted.
    std::function<void(std::span<const sim::WaterEntry>)> on_splashes;
    // What went in the water, wet a while after (drawn with wet decals).
    const WetThings& wet() const { return m_wet; }
    WetThings& wet() { return m_wet; }
    // What drips off them, and the wet marks they leave (event_effects_frame keeps it).
    WaterDrips& drips() { return m_drips; }
    const WaterDrips& drips() const { return m_drips; }
    WaterMovers& water_movers() { return m_movers; } // what makes waves in the water
    const WaterMovers& water_movers() const { return m_movers; }
    // The cracks, dents and gouges of what has hit what since the simulation began.
    // How much destruction there is at once (destruction_quality.h).
    const DestructionQuality& destruction() const { return m_destruction; }
    void set_destruction(const DestructionQuality& quality);
    DamageMarks& marks() { return m_marks; }
    const DamageMarks& marks() const { return m_marks; }
    u64 water_entries() const { return m_water_entries; }
    float blow_per_joule = 0.1f; // N s of wear each joule a bullet leaves in a kit piece

    // Bodies others make that stand for an entity's flesh (a giant's limbs, LimbState): named as
    // hers by entity_of and to bullets (surface flesh), and let through by what listens and looks
    // (sound and sight are not stopped by her own body round where they start). Whoever names one
    // takes the name back before or as the body goes.
    // (Names given in a world since cleared are void: its ids are others' now.)
    void set_stand_in(sim::BodyId body, world::EntityId entity) {
        if (m_stand_in_clears != m_physics.clears()) {
            m_stand_ins.clear();
            m_stand_in_clears = m_physics.clears();
        }
        m_stand_ins[body] = entity;
    }
    void clear_stand_in(sim::BodyId body) { m_stand_ins.erase(body); }
    world::EntityId stand_in(sim::BodyId body) const {
        if (m_stand_ins.empty() || m_stand_in_clears != m_physics.clears()) return 0;
        const auto it = m_stand_ins.find(body);
        return it != m_stand_ins.end() ? it->second : 0;
    }

    // The scene's entity a body is of (0: none, the ground, the player): its
    // own body's, a walker's character's, a ragdoll's bone's, or the one it stands in for.
    world::EntityId entity_of(sim::BodyId body) const {
        if (const world::EntityId stands_for = stand_in(body); stands_for != 0) return stands_for;
        if (m_physics.is_character_body(body) || m_physics.ragdoll_bone(body)) {
            return static_cast<world::EntityId>(m_physics.user(body));
        }
        return m_bodies.entity_of(body);
    }

    sim::PhysicsWorld& world() { return m_physics; }
    // What meshes collide with (null: they do not). To outlive the last update.
    void set_mesh_shapes(MeshCollision* shapes);
    const MeshCollision* mesh_shapes() const { return m_mesh_shapes; }
    const sim::PhysicsWorld& world() const { return m_physics; }
    const sim::ScenePhysics& bodies() const { return m_bodies; }
    // Kits' pieces with nothing left that would bear (burnt through: FireState).
    usize give_way(std::span<const std::pair<world::EntityId, u32>> pieces) { return m_bodies.give_way(pieces); }

    // Its counts, for take_snapshot (live_snapshot.h).
    void report_live(LiveReport& report) const;

private:
    // Whether a foot's or a body's blow does anything to it (sim::ScenePhysics::k_least_wear_share).
    bool felt(const sim::ScenePhysics::Owner& on, sim::BodyId body, float impulse) const;
    // A new scene: the forest's trunks go before the scene's bodies clear the world.
    void notice_scene(const world::Scene& scene);
    void sync_water(const world::Scene& scene);
    // The trees of a cell's placement, in point order.
    sim::Ballistics::Target target_of(const sim::RayHit& hit) const;
    // Hits described (what they met), and taken when `apply` (pushes, wear).
    std::vector<ShotHit> take(std::span<const sim::BulletHit> hits, bool apply);
    void take_hits();
    void take_splashes();
    void after_step(u32 steps); // the splashes, what is wet
    u64 m_water_entries = 0;
    // Where the trunk of the tree at a cell's point breaks once down (sim::Forest::break_height).
    std::optional<float> tree_breaks_at(world::CellCoord cell, u32 point) const;
    std::vector<sim::TreeSpot> trees_of(const ScatterPlacer::Cell& placed, const world::Scene* scene) const;
    // The cell's placement given to the forest, with the scene's kept trees there.
    void give(world::CellCoord cell, const ScatterPlacer::Cell& placed);
    // When the scene's kept damage changed: the cells the forest knows whose
    // kept trees it was given otherwise are given again now; others with
    // kept trees wait until placed, then are given within the feed's budget
    // (`looked`: points looked at this feed; null: no budget).
    void follow_kept(const world::Scene& scene, u64* looked);

    JobSystem m_jobs; // first: outlives the physics world
    sim::Dust m_dust; // before what emits into it
    std::vector<DentMark> m_dents;
    std::vector<GroundKnock> m_knocks;
    world::EntityId m_blow_from = 0;
    bool m_stirring = false;
    std::vector<Blow> m_blows;
    u64 m_blow_counts[2] = {};
    void add_blow(const Blow& blow);
    world::GroundDamage m_ground;
    world::CrushMap m_crush;
    std::vector<world::CellCoord> m_crushed; // cells whose crush changed, not yet taken
    world::GroundDamage m_game_ground; // under m_ground's dents
    std::vector<world::Water> m_water_left; // lakes left while simulating, in the scene's water now
    bool m_water_lifted = false;            // (taken out for a GroundAsSaved)
    std::vector<usize> m_water_left_at;     // (and where each was among the scene's water)
    struct RiverRun {
        std::string name;
        std::vector<world::RiverPoint> saved, running;
    };
    std::vector<RiverRun> m_rivers_run; // rivers run at other levels, in the scene's water now
    void lift_water(world::Scene& scene);
    void put_back_water(world::Scene& scene);
    bool m_restore_ground = false;
    u32 m_as_saved = 0; // GroundAsSaved alive
    sim::PhysicsWorld m_physics;
    std::unordered_map<sim::BodyId, world::EntityId> m_stand_ins; // (set_stand_in)
    u64 m_stand_in_clears = 0;
    u64 m_runs = 0;
    sim::ScenePhysics m_bodies;
    DestructionQuality m_destruction;
    std::vector<world::EntityId> m_drive_ids;                    // (drive_posed's, grown once)
    std::unordered_map<world::EntityId, DVec3> m_drive_last;     // where each driven one was sent last
    sim::Forest m_forest; // after the world: its trunks go first
    sim::Ballistics m_ballistics;
    WetThings m_wet;
    WaterDrips m_drips;
    WaterMovers m_movers;
    DamageMarks m_marks;
    void mark_blast(const DVec3& point, float radius, float impulse);
    std::deque<ShotHit> m_recent;
    const HitTargets* m_targets = nullptr;
    const MeshCollision* m_mesh_shapes = nullptr;
    u64 m_scene = 0;
    const world::Scene* m_scene_at = nullptr; // as last noticed (the editor's scene outlives this)
    u64 m_damage_edits = ~u64{0};             // the scene's kept damage the forest follows
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_kept_waiting; // cells with kept trees not given yet
    DVec3 m_camera{}; // as last fed
    const ScatterPlacer* m_scatter = nullptr; // as last fed (it outlives this)
    bool m_on = false;
};

} // namespace giant::editor
