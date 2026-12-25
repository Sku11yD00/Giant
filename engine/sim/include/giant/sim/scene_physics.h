// The scene in the physics world: a body for each entity that collides
// (world::Entity::body), the ground's tiles as height fields, kept in step
// with edits; and where the dynamic bodies have moved to, as poses beside
// the scene (the scene keeps where things were put: what undo, saving and
// stopping a simulation go by).
//
//   ScenePhysics follow(physics);
//   follow.sync(scene, changed.ids, changed.all); // each frame, what the scene changed
//   physics.step(delta);
//   follow.update_poses();                        // where the dynamic entities are now
//   draw(follow.poses(), follow.take_redraw());
//
// Bodies are made from what the renderer draws: a cube is a box, a sphere
// a ball (an ellipsoid when scaled unevenly), a plane a slab whose top is
// the plane, a kit one compound of its cube, sphere and plane pieces. Meshes
// and decals do not collide yet. A kit entity is fixed whatever its body
// says: a house breaks rather than falls over. A breakable kit's pieces
// (world::Kit::breakable) come loose when struck hard enough (a contact,
// or impact()), and so do the pieces no longer standing on the ground
// through pieces they touch; loose pieces fall as bodies of their own,
// drawn where they are (piece_poses), until reset_poses puts them back.
// Near the camera they fall as bodies; far off (or past a cap) they come
// down at once as rubble, laid on what is under them, with no body (the
// mid ring: a city wrecked a kilometre away costs the steps nothing). A
// collapse throws up dust (set_dust).
//
// A sync does a bounded amount of work (rule 9): at most
// `entities_per_sync` entities are looked at and `tiles_per_sync` ground
// tiles copied out, the rest wait for the next; a tile's height field is
// made on a worker of its own and swapped in when ready (the old one holds
// the ground meanwhile). A dynamic entity's body waits until the fixed
// bodies waiting are made and the ground round it is in, so nothing falls
// through ground still being built. flush() does all of it at once.
#pragma once

#include "giant/core/jobs.h"
#include "giant/sim/dust.h"
#include "giant/sim/physics.h"
#include "giant/world/scene.h"

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::sim {

struct ScenePhysicsSettings {
    // Entities looked at (bodies made, remade, moved or let go) per sync,
    // a body made counting each of its parts (a kit of 40 pieces counts 40).
    u32 entities_per_sync = 1024;
    u32 tiles_per_sync = 16;      // ground tiles copied out per sync (their shapes are made on a worker)
    // Bodies of ground tiles taken away let go per sync (each wakes what
    // rested on it): ground removed all at once (4,096 tiles) leaves over
    // a second or so, not in one frame. The tiles themselves are forgotten
    // at once (state().tile_bodies, a new tile in the same place).
    u32 tile_removals_per_sync = 64;
    // Loose pieces fall as bodies within `simulate_radius` metres of the
    // camera (set_camera), at most `max_loose` at once; past either they
    // come down as rubble: no body, laid flat on what is under them (where
    // the blow threw them), at once. Without a camera all are bodies.
    double simulate_radius = 600.0;
    u32 max_loose = 4096;
    // Rays a blow (an impact, a step's hits) casts at most to lay rubble on
    // what is under it; past them rubble lies at its building's foot.
    u32 rubble_rays = 4096;
    // Moving bodies' poses as drawn (PhysicsWorld::drawn): between the last
    // two fixed steps each update, smooth at any frame rate. Off: where the
    // last step left them (a test that checks poses against bodies).
    bool smooth = true;
    // A breakable kit with pieces gone is weighed (stress.h): what is left carrying too much gives,
    // and what that held falls. Off: only what nothing touches any more falls.
    bool stress = true;
    // What falls still joined falls as one body (the top of a tower, a slab of wall) and comes apart
    // where it lands; off: every piece by itself from the start.
    bool chunks = true;
    // Bodies made at most a step by loose things breaking up as they land.
    u32 breaks_per_step = 256;
};

struct ScenePhysicsStats {
    u32 entity_bodies = 0;
    u32 dynamic_bodies = 0;
    u32 tile_bodies = 0;
    u32 not_colliding = 0;  // entities whose shape does not collide (meshes, decals) or body is none
    u32 refused = 0;        // entities the physics world refused (bad numbers, or full)
    u32 waiting = 0;        // entities waiting to be looked at
    u32 tiles_waiting = 0;  // ground tiles waiting to be copied out or for their shape
    u32 tiles_leaving = 0;  // bodies of ground tiles taken away, not let go yet (tile_removals_per_sync)
    u32 posed = 0;          // dynamic entities drawn where the simulation moved them
    u32 broken_kits = 0;    // breakable kit placements with pieces loose
    u32 loose_pieces = 0;   // their pieces falling (or fallen) as bodies of their own
    u32 rubble = 0;         // their pieces come down as rubble (no body: far off, or past max_loose)
    u32 kept_pieces = 0;    // their pieces down as the scene's kept damage says (no body)
    u32 chunks = 0;         // bodies of several pieces still joined, falling or fallen
    u32 straining = 0;      // broken placements being weighed: they may give further
    u32 bonds_gave = 0;     // joints between pieces given way under what they carried
};

// A breakable kit's piece, come loose: where it is (its world transform).
// Moving (its body moved in one of the last k_still updates: drifting down
// a river, still falling) it is drawn kept out of the voxel world, so it
// costs the voxels nothing each frame; once still, it is drawn into it
// again (once).
struct PiecePose {
    static constexpr u32 k_still = 30; // update_poses calls without moving
    u32 piece = 0; // its index in the kit
    world::Transform at;
    u32 still = k_still; // update_poses calls since its body last moved (rubble and kept pieces: still)
    // update_poses calls its body moved in, in a row, no faster than a creep (k_creep: a heap's
    // pieces jostling one another, awake but going nowhere).
    u32 creeping = 0;
    static constexpr float k_creep = 0.05f; // m/s (and rad/s over 2)
    // Came loose as the pieces cut from it (world::KitPiece::parent): drawn no more, no body; `at`
    // is where it stood.
    bool split = false;
    bool moving() const { return still < k_still; }
    // At rest for good: still, or creeping for k_still updates (its body may give way when room is
    // wanted: ScenePhysicsSettings::max_loose).
    bool resting() const { return !moving() || creeping >= k_still; }
};

class ScenePhysics {
public:
    explicit ScenePhysics(PhysicsWorld& physics, const ScenePhysicsSettings& settings = {});
    ~ScenePhysics();
    ScenePhysics(const ScenePhysics&) = delete;
    ScenePhysics& operator=(const ScenePhysics&) = delete;

    // Brings the bodies in line with the scene, within the budgets.
    // `changed`: the ids the scene handed out since the last sync
    // (SceneChanges::ids); `all`: look at every entity. A new scene (another
    // identity), changed kits and the ground's tiles (it takes
    // Terrain::take_physics_changes) are noticed here. An entity moved by an
    // edit is put there, at rest (and drawn there again).
    void sync(world::Scene& scene, std::span<const world::EntityId> changed, bool all);
    // A sync with no budget: every entity waiting (and in `changed`) looked
    // at, every tile's shape made and in (a command's answer: a raycast,
    // step_physics).
    void flush(world::Scene& scene, std::span<const world::EntityId> changed = {}, bool all = false);

    // After a step (each frame, steps run or not): the dynamic entities whose
    // bodies moved get their pose as drawn now (settings' `smooth`; and are to
    // be drawn again). Returns how many.
    usize update_poses();
    // Where the simulation has moved dynamic entities to (position and
    // rotation; the scale is the entity's). Entities not in it are where
    // the scene puts them.
    const std::unordered_map<world::EntityId, world::Transform>& poses() const { return m_poses; }
    // Of those, the ones whose bodies moved in one of the last
    // PiecePose::k_still update_poses calls (drawn kept out of the voxel
    // world; once still, they are to be drawn again, into it).
    const std::unordered_set<world::EntityId>& moving() const { return m_moving; }
    // A dynamic entity's body put at `position` and `rotation` (unit), at
    // rest, and posed there (a game save's bodies loaded). False, changing
    // nothing: not a dynamic entity with a body now, an edit of it waiting
    // to be seen, or bad numbers. reset_poses puts it back as any pose.
    bool place(world::EntityId entity, const DVec3& position, const Quat& rotation);
    // Every moved body back where its entity is, at rest; no poses (a
    // simulation stopping).
    void reset_poses();
    // The entities whose pose changed or went since the last call (to draw
    // again), each once (a kit whose pieces moved among them).
    std::vector<world::EntityId> take_redraw();

    // Breakable kits' loose pieces, by placement, in piece order; the rest
    // of a kit's pieces are where the scene puts them.
    const std::unordered_map<world::EntityId, std::vector<PiecePose>>& piece_poses() const { return m_piece_poses; }
    // A blow at `point`: the breakable kits' pieces within `radius` metres
    // take `impulse` (N s; less toward the edge) pushing them away, and
    // those it is enough for come loose. Returns how many came loose
    // (with what they held up). A giantess's footstep, an explosion.
    usize impact(const DVec3& point, float radius, float impulse);
    // What a body is in the scene (what a ray or a bullet met; `part` the
    // RayHit's): an entity's, and for a kit placement which of the kit's
    // pieces (its standing body's part, or a loose piece's own body). 0: not
    // an entity's (the ground, a tree, a character).
    struct Owner {
        world::EntityId entity = 0;
        std::optional<u32> piece; // a kit placement's piece, as its index in the kit
    };
    Owner owner_of(BodyId body, u32 part) const;
    // Whether the body is what stands of a breakable kit: it gives way to a blow hard enough.
    bool breaks(BodyId body) const;
    // Bullets' blows (N s) on breakable kit placements' standing pieces:
    // a piece's blows add up (wear), and once they come to the kit's
    // strength it comes loose, pushed along `direction`, with what it held
    // up. A batch (a frame's hits) loosens each placement once, within one
    // blow's rubble rays. Returns how many pieces came loose by each strike
    // (counted on the strike that brought its placement's pieces down).
    // Wear is forgotten when the placement is moved or made again, and by
    // reset_poses.
    struct Strike {
        world::EntityId entity = 0;
        u32 piece = 0;
        float blow = 0.0f;
        Vec3 direction{};
        // How fast (m/s) a piece it brings down is thrown along `direction` (0: a bullet's
        // nudge). A giant's kick throws what it breaks.
        float speed = 0.0f;
    };
    std::vector<usize> strike(std::span<const Strike> strikes);
    // Where the camera is (the near ring: loose pieces within
    // simulate_radius of it fall as bodies).
    void set_camera(const DVec3& camera) { m_camera = camera; }
    // Where collapses throw up dust (none: no dust). Not owned.
    void set_dust(Dust* dust) { m_dust = dust; }
    // The broken kit placements as they are now, by id (keep_damage): each
    // piece down where it is drawn (falling ones where they are this step).
    // The scene's kept damage (world::Scene::damage) is applied by sync: a
    // placement its record still matches stands with those pieces down
    // where the record says, with no bodies, simulating or not, and
    // reset_poses puts it back so (not whole).
    std::vector<world::KeptKit> damage() const;

    // Where the scene had the entity when its body was last brought in line
    // (null: not tracked). A pose is stale while the scene's transform differs.
    const world::Transform* placed(world::EntityId entity) const;
    // Where a dynamic entity's body is now: where the last step left it (poses() has it as
    // drawn, up to a step behind: a save keeps this). None: not a dynamic entity with a body.
    std::optional<world::Transform> body_at(world::EntityId entity) const;
    world::EntityId entity_of(BodyId body) const;
    BodyId body_of(world::EntityId entity) const;

    // Entities moved by something else (a cutscene's tracks): while driven their bodies are
    // kinematic, whatever their own body says (kits aside: a house stays fixed), so they push
    // dynamic bodies and stand where they are drawn; let go, they are made again as the scene has
    // them. `ids` replaces the set; those that came or went are queued to be made again, as an
    // edit is (kits never are: they stay fixed). A dynamic entity let go is made again where it was
    // last driven, at rest, and drawn there (not where the scene put it). Cheap when nothing
    // changed (a lookup each).
    void set_driven(const world::Scene& scene, std::span<const world::EntityId> ids);
    // A driven entity's body sent to `to`, reached by the end of the next step that runs (pushing
    // what is in the way, carrying what stands on it); put there at once (a teleport, pushing
    // nothing) the first time its kinematic body is seen, or with `jump` (a cut, a loop going
    // round). `to.scale` over the scene's scales its shape (only when it changed: a small shape made;
    // see PhysicsWorld::rescale_kinematic). False: not driven, or its body not made kinematic yet
    // (still queued: it is made where `to` puts it, at that scale).
    bool drive(world::EntityId id, const world::Transform& to, bool jump);
    bool driven(world::EntityId id) const { return m_driven.count(id) != 0; }
    // Where a driven entity was last sent (none: not driven, or not sent anywhere yet).
    std::optional<world::Transform> driven_at(world::EntityId id) const {
        const auto it = m_driven.find(id);
        return it != m_driven.end() ? it->second.sent : std::nullopt;
    }
    usize driven_count() const { return m_driven.size(); }
    ScenePhysicsStats stats() const;
    // True while ground near `at` (its tile and those round it) is still on
    // its way: what walks or falls there would go through.
    bool ground_waiting(const world::Terrain& terrain, const DVec3& at) const;
    // True while entities are still waiting to be looked at (bodies to make).
    bool entities_waiting() const;
    // Lets every body go (the physics world is left empty of the scene's).
    // `others`: bodies in the world not ours that may go too (a forest's);
    // when ours and those are all it holds, the world is cleared whole (off
    // the frame) and true is returned: the others' ids are stale.
    bool clear(usize others = 0);

private:
    struct Frame;  // a breakable kit as the stress solver sees it
    struct Strain; // a broken placement being weighed
    struct Broken; // a breakable kit placement with pieces loose
    struct Tracked {
        BodyId body = k_no_body; // a broken kit's: the pieces still standing (k_no_body: none)
        world::Entity look; // what the body was made from, where the scene put it
        bool dynamic = false;
        bool kinematic = false; // made kinematic: driven (set_driven)
        bool remake = false; // its kit changed: made again whatever else
        std::shared_ptr<Broken> broken;
        std::vector<world::KeptPiece> kept; // the scene's kept damage it was made with (none: none)
        std::vector<std::pair<u32, float>> wear; // blows taken by standing pieces (strike), by piece
        mutable std::vector<u32> part_pieces;    // unbroken kit body: which piece each part is (owner_of's, made on first use)
    };
    struct Build; // a tile's shape being made
    struct Tile {
        BodyId body = k_no_body;
        u64 versions[4] = {}; // of the body: the tile's and its +x, +z and +x+z neighbours'
        std::shared_ptr<Build> building; // the shape on its way, with the versions it is of
    };
    struct Made {
        world::EntityId id = 0;
        BodyDesc desc;
        bool dynamic = false;
        bool kinematic = false;
    };

    void enqueue(const world::Scene& scene, world::EntityId id);
    void enqueue_tile(world::CellCoord cell);
    // Returns its cost against the budget.
    u32 sync_entity(const world::Scene& scene, world::EntityId id, std::vector<Made>& made, std::vector<BodyId>& gone);
    void sync_entities(const world::Scene& scene, u32 budget);
    void sync_tiles(world::Terrain& terrain, u32 budget, u32 removals);
    void finish_tiles(bool wait);
    void drop_pose(world::EntityId id);
    // update_poses' start: an update further for what moves (moving()).
    void settle_poses();
    const world::Kit* find_kit(const std::string& name) const;
    // A breakable kit's pieces placed whole at `scale` (their bounds, which touch, how far they
    // reach): made once a kit and scale, shared by every placement (a blow looks at it; a placement
    // that breaks takes its own copy). Forgotten when the kits change.
    std::shared_ptr<const Broken> whole(const world::Kit& kit, const Vec3& scale) const;
    // Loose pieces at rest (not moving) given up as bodies to make room for `want` more, the
    // farthest from the camera first: they stay where they lie, as rubble. Returns how many.
    usize retire_still(usize want, BodyId but = k_no_body);
    u64 m_none_still = ~u64{0}; // the step it last found fewer than wanted: no use looking again in it
    BodyDesc entity_body(const world::Kit* kit, const world::Entity& e) const;
    // The scene's kept record of `e` while it still matches it (null: none).
    const world::KeptKit* kept_of(const world::Scene& scene, const world::Entity& e) const;
    // A placement broken as `kept` says (Tracked::broken, its poses): returns
    // the body of what still stands (no parts: none).
    BodyDesc make_kept(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const world::KeptPiece> kept);
    // The standing pieces of a broken placement as one fixed body (its standing_parts set).
    BodyDesc standing_body(world::EntityId id, Tracked& t, const world::Kit& kit) const;
    // A broken kit's bodies gone (into `gone`), its pieces drawn whole again.
    void mend(world::EntityId id, Tracked& t, std::vector<BodyId>& gone);
    // Pieces of a breakable kit come loose (with what they held up), each
    // pushed by its `pushes` entry (m/s). Returns how many came loose. `given`: bonds of it gave
    // way (Broken::cut): what they held falls though nothing is pushed.
    usize loosen(world::EntityId id, Tracked& t, const std::vector<std::pair<u32, Vec3>>& pushes, bool given = false);
    // A broken placement to be weighed again in a moment (the stress solver, on m_builder), and the
    // answers in: overloaded bonds give, what loses its hold falls. Returns how many pieces fell.
    void strain(world::EntityId id);
    // A limb (`by`) pushing on a standing piece with `force` (N, world): it bears on the joints too.
    void push(world::EntityId id, const Tracked& t, u32 piece, BodyId by, const Vec3& force);
    usize settle_strains();
    void break_from_hits();
    // Pieces falling still joined: its body lies about the placement's origin.
    struct Chunk {
        std::vector<u32> pieces;      // in order
        std::vector<u32> part_pieces; // which piece each of its body's parts is
        // What is left of the blow it landed with, in pieces it still breaks off, and the step the
        // next come off (it crumbles from below, not all in a frame).
        u32 unspent = 0;
        u64 crumbles = 0;
        // Come loose over other loose pieces: if it has not come down by `crumbles`, pinning them
        // where they were, it gives way under its own weight from the foot up until it does (a
        // building does not stand on columns that were cut).
        std::optional<DVec3> pinned{}; // where it came loose
        double drop = 0.0;             // how far it has gone then, if it fell
        double tall = 0.0;             // looked at again while it reaches so high over the building's foot (m)
    };
    struct HullShapes; // (below)
    std::shared_ptr<Chunk> chunk_of(const world::Kit& kit, const Vec3& scale, std::span<const u32> pieces) const;
    // `pieces` by which are joined to one another (each group in order, k_most_chunk at most).
    std::vector<std::vector<u32>> joined(const Broken& b, std::span<const u32> pieces) const;
    // One loose body of `pieces` of a placement standing (or falling) at `at`; `shape` its ready
    // shape, if there is one.
    BodyDesc loose_body(world::EntityId id, const world::Kit& kit, const Broken& b, std::span<const u32> pieces,
                        const world::Transform& at, const HullShapes* hulls, PreparedShape& shape) const;
    // A blow on a loose body: on which piece, how many times its strength, how it is thrown.
    struct Landing {
        BodyId body = k_no_body;
        u32 piece = 0;
        float times = 0.0f;
        Vec3 push{};
    };
    // One loose body breaks up under its blows (all of the one body); `crumbling`: a chunk going on
    // breaking of the blow it landed with. Returns the bodies made.
    usize break_loose(std::span<const Landing> hits, bool crumbling = false);
    // Bodies by body, the hardest blow first, k_most of a step's budget; how many bodies are left of it.
    void break_all(std::vector<Landing>& landings);
    // The chunks whose next pieces come off by now, each struck at its foot.
    void crumble();
    // Whether what holds still under a chunk is what stands for good (ground, a terrace), not loose pieces.
    bool rests(const Chunk& chunk, const Broken& b, const BodyState& at) const;
    // Where a loose piece placed `at` comes down as rubble: thrown by
    // `push`, flat on what is under it (`base`: the building's foot, if nothing).
    world::Transform rubble_at(world::EntityId id, const world::KitPiece& piece, const world::Transform& at,
                               const Vec3& push, u32 index, double base) const;

    PhysicsWorld& m_physics;
    ScenePhysicsSettings m_settings;
    u64 m_scene = 0;
    std::vector<world::Kit> m_kits;
    std::unordered_map<world::EntityId, Tracked> m_entities;
    // Driven entities (set_driven): the kinematic body last put where it was sent (k_no_body:
    // none yet: the next drive puts it there at once), the scale its shape was last given (over
    // the scene's), and where it was last sent: a kinematic body made for it (made again by an edit
    // too) is made there and at that scale, not where the scene puts it (no step back at home under
    // what stands on it), and moved on from there.
    struct Driven {
        BodyId body = k_no_body;
        Vec3 scaled{1.0f, 1.0f, 1.0f};
        std::optional<world::Transform> sent;
    };
    std::unordered_map<world::EntityId, Driven> m_driven;
    void rescale_driven(Driven& d, const Tracked& t, const Vec3& scale); // (drive's, and a body made where sent)
    std::vector<world::EntityId> m_driven_scratch; // (set_driven's: those let go, grown once)
    // Dynamic entities let go: where they were last driven, made there (and drawn there) when made
    // again, not back where the scene put them.
    struct Released {
        world::Transform at;     // where it was last driven
        world::Transform placed; // where the scene had it then (an edit since wins)
    };
    std::unordered_map<world::EntityId, Released> m_released;
    std::unordered_map<BodyId, world::EntityId> m_by_body;
    std::unordered_map<world::EntityId, world::Transform> m_poses;
    std::unordered_set<world::EntityId> m_moving;           // of m_poses (moving())
    std::unordered_map<world::EntityId, u32> m_still;       // m_moving's update_poses calls since they moved
    std::unordered_set<world::EntityId> m_settling;         // kits with moving pieces (PiecePose::moving)
    std::vector<world::EntityId> m_redraw;
    std::unordered_map<world::EntityId, std::vector<PiecePose>> m_piece_poses;
    struct PieceOf {
        world::EntityId entity = 0;
        u32 piece = 0; // its first
        std::shared_ptr<const Chunk> chunk; // several still joined (null: one)
    };
    std::unordered_map<BodyId, PieceOf> m_piece_bodies; // loose pieces' bodies
    // Lets a kit's loose pieces sleep together once nearly all of them lie still: a heap of hundreds
    // stays awake for half a minute for the one or two wedged pieces the solver goes on pushing out
    // of others. Looked at every so many physics steps.
    void rest_heaps();
    u64 m_rest_at = 0;                                                // the step of the last look
    std::unordered_map<BodyId, std::array<DVec3, 3>> m_rest_points; // where those awake were then
    std::vector<BodyId> m_crumbling;                    // chunks with a blow unspent (Chunk::unspent)
    // Bodies drawn on their way between two steps (smooth): posed again each
    // update until a step leaves them still; in id order.
    std::vector<BodyId> m_blending;
    std::vector<BodyId> m_blend_scratch;
    // A body's entity or loose piece posed as drawn now; false: neither (any more).
    // `stepped`: its body moved in this update's steps (a loose piece's creep counted).
    bool pose_body(BodyId body, const DVec3& position, const Quat& rotation, bool stepped);
    std::unordered_set<world::EntityId> m_broken;       // placements with pieces loose
    struct Whole {
        Vec3 scale{};
        std::shared_ptr<const Broken> pieces;
    };
    mutable std::unordered_map<std::string, std::vector<Whole>> m_whole; // whole()'s, by kit
    // A kit's loose hull pieces' shapes at one placement size, made ahead on m_builder (a convex
    // hull is costly: 64 of them made when a piece splits stalled a frame 14 ms).
    // Each hull by itself too, as it stands and a hair smaller (loose): a building's body and a
    // chunk's are made of them (every hull of 2,000 pieces made again at each step of a collapse
    // stalled frames 60 to 170 ms).
    struct HullShapes {
        std::vector<PreparedShape> shapes; // by piece; invalid: none (not a hull piece)
        std::vector<std::vector<PreparedShape>> stands; // by piece, by hull (KitPiece::hull_parts)
        std::vector<std::vector<PreparedShape>> loose;
        std::atomic<bool> done{false};
    };
    struct Hulls {
        Vec3 scale{};
        std::shared_ptr<HullShapes> made;
    };
    mutable std::unordered_map<std::string, std::vector<Hulls>> m_hulls; // by kit, as m_whole
    // The kit's hull shapes at `scale`, started on m_builder the first time (null past k_whole_sizes,
    // or when it has no hull pieces).
    std::shared_ptr<HullShapes> hull_shapes(const world::Kit& kit, const Vec3& scale) const;
    std::unordered_set<world::EntityId> m_worn;         // placements with wear (strike)
    std::unordered_map<world::EntityId, Strain> m_strains; // broken placements being weighed
    u32 m_gave = 0; // bonds given way since the simulation began
    // Entities to look at: those changed (queued once), then the scene's in
    // turn after an "all"; new dynamic ones go to their own queue to wait
    // for what they could land on.
    std::deque<world::EntityId> m_queue;
    std::unordered_set<world::EntityId> m_queued;
    std::vector<world::EntityId> m_scan;
    usize m_scan_at = 0;
    std::deque<world::EntityId> m_dynamic_queue;
    std::unordered_set<world::EntityId> m_dynamic_queued;
    std::unordered_set<world::EntityId> m_edited; // moved by an edit not yet seen: no pose from the old body
    bool m_closing = false;                        // going: no fresh physics world to clear into
    std::optional<DVec3> m_camera;
    Dust* m_dust = nullptr;
    u32 m_rubble = 0;
    u32 m_kept = 0; // pieces down as kept damage says
    mutable u32 m_rays_left = 0; // rubble_rays left in this blow
    // Ground tiles to look at, and those whose shape is being made.
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::deque<world::CellCoord> m_tile_queue;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_tile_queued;
    std::vector<world::CellCoord> m_building;
    std::deque<BodyId> m_tiles_leaving; // of tiles taken away: let go a share a sync
    mutable WaitGroup m_builds;
    WaitGroup m_weighings; // settle_strains' jobs
    mutable JobSystem m_builder{1}; // last: its jobs end before the rest goes
};

} // namespace giant::sim
