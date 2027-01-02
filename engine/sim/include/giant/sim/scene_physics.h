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
// the plane, a kit one compound of its cube, sphere and plane pieces. A mesh
// entity, and a mesh piece of a kit that does not break, collides as the
// MeshShapes given say (set_mesh_shapes; none given: not at all): what
// stands still by its triangles, what moves by hulls. Its body comes once
// its shape is made. Decals do not collide. A kit entity is fixed whatever its body
// says: a house breaks rather than falls over. A breakable kit's pieces
// (world::Kit::breakable) come loose when struck hard enough (a contact,
// or impact()), and so do the pieces no longer standing on the ground
// through pieces they touch; loose pieces fall as bodies of their own,
// drawn where they are (piece_poses), until reset_poses puts them back.
// Placements that touch (a house snapped together from walls, floors and
// roofs: world::Kit::joins) break as the one building they are: the first
// blow that breaks one joins it with all it touches, and what those touch
// (join()), so what a wall carries falls with it whichever kit it is of.
// Near the camera they fall as bodies; far off (or past a cap) they come
// down at once as rubble, laid on what is under them, with no body (the
// mid ring: a city wrecked a kilometre away costs the steps nothing). Near,
// what there is no room for as bodies (the smallest first) flies its throw
// through the air to where it lies, and heaps up on what fell before it. A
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
#include "giant/sim/break_events.h"
#include "giant/sim/dust.h"
#include "giant/sim/physics.h"
#include "giant/sim/place_grid.h"
#include "giant/world/scene.h"

#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <set>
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
    // A breakable kit's body waits (still asked for: grounds_waiting) until its pieces' hulls are made on a
    // worker, instead of making them in the sync that first meets the kit: a dozen pieces of a dozen hulls
    // are milliseconds a kit. flush never waits. Off: made at once, as tests that sync once want.
    bool hulls_behind = false;
    u32 tiles_per_sync = 16;      // ground tiles copied out per sync (their shapes are made on a worker)
    // Bodies of ground tiles taken away let go per sync (each wakes what
    // rested on it): ground removed all at once (4,096 tiles) leaves over
    // a second or so, not in one frame. The tiles themselves are forgotten
    // at once (state().tile_bodies, a new tile in the same place).
    u32 tile_removals_per_sync = 64;
    // Loose pieces fall as bodies within `simulate_radius` metres of the
    // camera (set_camera), at most `max_loose` at once; past either they
    // come down as rubble: no body, laid flat on what is under them (where
    // the blow threw them), near the camera flying there, far off at once.
    // Without a camera all are near.
    double simulate_radius = 600.0;
    u32 max_loose = 4096;
    // Bodies awake at once past which small pieces fly as rubble instead (the smaller, the sooner:
    // a splinter when an eighth of this are awake, a piece half a metre across at this many, a wall
    // panel at twice it): thousands of chips cost the steps nothing, and the big ones still tumble.
    u32 max_awake = 1536;
    // Pieces flying at once at most; more lie where they come down at once.
    u32 max_flying = 32768;
    // Rays a blow (an impact, a step's hits) casts at most to lay rubble on
    // what is under it; past them one more for every few metres of ground.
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
    // Placements that touch break as one building (world::Kit::joins), of so many pieces at most: past
    // them the nearest are one, whole columns of it, and the rest stand by themselves. 0: each by itself.
    u32 joined_pieces = 4096;
    // Pieces a blow (impact) brings down at once, about: nearest first, and past them the rest as it
    // reaches them, a quarter of this an update (a blow over a whole town in one frame stalled it
    // half a second).
    u32 blow_pieces = 8192;
    // Pieces hanging bent from what they broke off (Kit::bend) at once at most; past it they fall
    // clean off, as all do at 0.
    u32 max_bends = 512;
    // Bodies made at most a step by loose things breaking up as they land.
    u32 breaks_per_step = 256;
};

// The shapes meshes collide with, at size 1, made on workers of its own: the editor's, from the files
// it has read. Asked and told on the thread that syncs.
class MeshShapes {
public:
    struct Found {
        enum class Is : u8 {
            none,    // it does not collide (nothing of it is solid, or there is no such mesh, yet)
            waiting, // on its way: take_changed names it once it is there
            ready,
        };
        Is is = Is::none;
        PreparedShape shape;  // ready: to be scaled (PhysicsWorld::scaled)
        float reach = 0.0f;   // waiting: how far of its own origin it goes, at most (metres)
        bool guessed = false; // nobody knows how large it is: `reach` as it stands there, whatever its scale
    };
    virtual ~MeshShapes() = default;
    // `moves`: the body is to fall or be driven.
    virtual Found find(const std::string& mesh, world::Collision collision, bool moves) = 0;
    // The meshes whose find() answers something else than when last asked (come in, read again, gone),
    // since the last call, added to `out`. `wait`: with those on their way, waited for.
    virtual void take_changed(std::vector<std::string>& out, bool wait) = 0;
};

struct ScenePhysicsStats {
    u32 entity_bodies = 0;
    u32 dynamic_bodies = 0;
    u32 tile_bodies = 0;
    u32 not_colliding = 0;  // entities whose shape does not collide (decals, leaves) or body is none
    u32 refused = 0;        // entities the physics world refused (bad numbers, or full)
    u32 waiting = 0;        // entities waiting to be looked at
    u32 meshes_waiting = 0; // entities whose mesh's shape is still being made
    u32 tiles_waiting = 0;  // ground tiles waiting to be copied out or for their shape
    u32 tiles_leaving = 0;  // bodies of ground tiles taken away, not let go yet (tile_removals_per_sync)
    u32 posed = 0;          // dynamic entities drawn where the simulation moved them
    u32 broken_kits = 0;    // breakable kit placements with pieces loose
    u32 loose_pieces = 0;   // their pieces falling (or fallen) as bodies of their own
    u32 firm = 0;           // of loose_pieces' bodies, set firm at the foot of a heap still settling
    u32 rubble = 0;         // their pieces come down as rubble (no body: far off, small in a crowd, or past max_loose)
    u32 flying = 0;         // of those, still in the air
    u32 kept_pieces = 0;    // their pieces down as the scene's kept damage says (no body)
    u32 struck = 0;         // placements a big blow has still to reach (blow_pieces)
    u32 chunks = 0;         // bodies of several pieces still joined, falling or fallen
    u32 straining = 0;      // broken placements being weighed: they may give further
    u32 bends = 0;          // loose pieces hanging bent from what they broke off
    u32 bends_torn = 0;     // of those, torn off since the simulation began
    u32 joined = 0;         // placements broken (or leant on) as one with those they touch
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
    // (Those of placements joined into one building are there under each placement's own id, and under an
    // id no scene has: the building's, all together. Skip what the scene does not find.)
    const std::unordered_map<world::EntityId, std::vector<PiecePose>>& piece_poses() const { return m_piece_poses; }
    // A blow at `point`: the breakable kits' pieces within `radius` metres
    // take `impulse` (N s; less toward the edge) pushing them away, and
    // those it is enough for come loose. Returns how many came loose
    // (with what they held up), so far: a blow bringing down more than
    // ScenePhysicsSettings::blow_pieces goes on over the next updates
    // (stats().struck). A giantess's footstep, an explosion.
    usize impact(const DVec3& point, float radius, float impulse);
    // What is loose thrown off a blast at `point`: buildings' pieces that have bodies and entities, by the
    // area they show it (`impulse`, N s a square metre at its middle, falling to none at `radius`), k_most_thrown
    // of them, no faster than k_thrown_fastest. Returns how many. (impact breaks things; it throws nothing loose.)
    usize throw_loose(const DVec3& point, float radius, float impulse);
    static constexpr usize k_most_thrown = 1024;
    static constexpr float k_thrown_fastest = 25.0f; // m/s, of a blast's own
    // What a body is in the scene (what a ray or a bullet met; `part` the
    // RayHit's): an entity's, and for a kit placement which of the kit's
    // pieces (its standing body's part, or a loose piece's own body). 0: not
    // an entity's (the ground, a tree, a character).
    struct Owner {
        world::EntityId entity = 0;
        std::optional<u32> piece; // a kit placement's piece, as its index in the kit
    };
    Owner owner_of(BodyId body, u32 part) const;
    // Whether the body is anything's here (else the ground's, or made by someone else).
    bool owns(BodyId body) const { return m_by_body.contains(body) || m_piece_bodies.contains(body); }
    // Whether the body is what stands of a breakable kit: it gives way to a blow hard enough.
    bool breaks(BodyId body) const;
    // The same, or glass left in its frame by an earlier blow (a part of what lies: `strike` breaks it out).
    bool breaks(BodyId body, u32 part) const;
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
        // Under this share of what the piece takes it wears it by nothing, however often it comes
        // (a boot or a shoulder on brick: k_least_wear_share).
        float least = 0.0f;
        // Where it met the piece, if at a point: a window that is one piece of a wall's kit keeps what
        // glass its frame holds past the reach of the blow (none: all of it goes).
        std::optional<DVec3> at{};
    };
    static constexpr float k_least_wear_share = 0.2f;
    std::vector<usize> strike(std::span<const Strike> strikes);
    // Pieces with nothing left of them that would bear (burnt through): they come down as rubble, never as
    // bodies that something could go on resting on, standing or loose already; what they held up is weighed
    // again or falls. One cut into smaller ones goes as those. Returns how many went, or came down with them.
    usize give_way(std::span<const std::pair<world::EntityId, u32>> pieces);
    // That it came down as rubble (or was down already, as the scene's kept damage says): no body of it is left.
    bool crumbled(world::EntityId entity, u32 piece) const;
    // That what is down of it lies just as the scene's kept damage says, nothing more since: taken out
    // of the scene and put back, it is the same.
    bool as_kept(world::EntityId entity) const;
    // Moves on whenever the kits it goes by change.
    u64 kits_version() const { return m_kits_version; }
    // A blow (N s) on something loose of a kit (a chunk come down, a piece): its blows add up as a
    // standing piece's do, and once they come to its strength it comes apart there. Returns how
    // many bodies it came apart into.
    usize knock(BodyId body, u32 part, float blow, const Vec3& direction);
    // Something that broke, or was struck, told with the rest (breaks_told).
    void tell(const BreakEvent& event) { m_told.add(event); }
    // Where the camera is (the near ring: loose pieces within
    // simulate_radius of it fall as bodies).
    void set_camera(const DVec3& camera) { m_camera = camera; }
    // Where collapses throw up dust (none: no dust). Not owned.
    void set_dust(Dust* dust) { m_dust = dust; }
    // What broke, gave and landed since clear_breaks() (break_events.h).
    const BreakEvents& breaks_told() const { return m_told; }
    void clear_breaks() { m_told.clear(); }
    // Where others whose things break in the same world tell of it (Forest).
    BreakEvents& breaks() { return m_told; }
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
    // The body of a breakable kit placement's loose piece (none: it stands, or lies as rubble).
    BodyId body_of_piece(world::EntityId entity, u32 piece) const;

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
    // What it may do at once, changed as it runs: what is there already stays till there is call for room.
    const ScenePhysicsSettings& settings() const { return m_settings; }
    void set_settings(const ScenePhysicsSettings& settings) { m_settings = settings; }

    ScenePhysicsStats stats() const;
    // While the game runs: a fixed piece made again in another shape, or moved, puts what now lies in it (loose
    // bodies, characters) on its top (PhysicsWorld::lift_out_of). Off while editing (what the scene says stands).
    // (Not kits, nor pieces joined into a building: a building made whole again keeps what is in it where it is.)
    void set_lifting(bool on) { m_lifting = on; }
    // What meshes collide with (null: they do not). It must outlive this, or be taken back.
    void set_mesh_shapes(MeshShapes* shapes);
    bool grounds_waiting() const; // any body or ground still to be made
    // True while ground near `at` (its tile and those round it, or a mesh
    // that stands there) is still on its way: what walks or falls there
    // would go through.
    // `falls`: for a new body that falls (one let go too soon is gone for good: round a mesh whose size
    // nobody knows yet it waits further off than people do).
    bool ground_waiting(const world::Terrain& terrain, const DVec3& at, bool falls = false) const;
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
        bool remake = false; // its kit or mesh changed: made again whatever else
        bool mesh_waits = false; // a mesh of its is on its way (follow_meshes)
        std::shared_ptr<Broken> broken;
        std::vector<world::KeptPiece> kept; // the scene's kept damage it was made with (none: none)
        std::vector<std::pair<u32, float>> wear; // blows taken by standing pieces (strike), by piece
        mutable std::vector<u32> part_pieces;    // unbroken kit body: which piece each part is (owner_of's, made on first use)
        world::EntityId in = 0;  // the building it is joined into (m_joined), its pieces from `from` on there
        u32 from = 0;
        std::optional<u64> alone; // m_near_version when it was found to touch nothing it could join
        std::vector<world::CellCoord> cells; // where m_near has it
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
        bool reshaped = false; // made again in place of a body it had (what lies in it goes on its top: set_lifting)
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
    const world::Kit* find_kit(const std::string& name) const; // (or one of its other cuts, by that one's)
    const world::Kit* kit_for(const world::Entity& e) const;   // a placement's, as it breaks (world::cut_for)
    // A mesh's shape at `scale` added to `d` as a part (what it says of the mesh otherwise), and `id` told
    // when that changes.
    void add_mesh(world::EntityId id, const std::string& mesh, world::Collision collision, const Vec3& scale, const Vec3& offset,
                  const Quat& rotation, bool moves, BodyDesc& d);
    // Whether some mesh's shape was found changed.
    bool follow_meshes(const world::Scene& scene, bool wait);
    // Whether the shape of a mesh that `e` is (or its kit's pieces are) is on its way: asked for, and `e`
    // put down to be made once it is there.
    bool mesh_on_its_way(const world::Entity& e, const world::Kit* kit, bool moves);
    void forget_meshes(world::EntityId id, const world::Entity& look);
    // A breakable kit's pieces placed whole at `scale` (their bounds, which touch, how far they
    // reach): made once a kit and scale, shared by every placement (a blow looks at it; a placement
    // that breaks takes its own copy). Forgotten when the kits change.
    std::shared_ptr<const Broken> whole(const world::Kit& kit, const Vec3& scale) const;
    // Loose pieces at rest (not moving) given up as bodies to make room for `want` more, the
    // farthest from the camera first: they stay where they lie, as rubble. Returns how many.
    usize retire_still(usize want, BodyId but = k_no_body);
    u64 m_none_still = ~u64{0}; // the step it last found fewer than wanted: no use looking again in it
    BodyDesc entity_body(const world::Kit* kit, const world::Entity& e, bool moves);
    // The scene's kept record of `e` while it still matches it (null: none).
    const world::KeptKit* kept_of(const world::Scene& scene, const world::Entity& e) const;
    // A placement broken as `kept` says (Tracked::broken, its poses): returns
    // the body of what still stands (no parts: none).
    BodyDesc make_kept(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const world::KeptPiece> kept);
    // What of a placement lies as its kept damage says, or has lain long enough to give up its body
    // (retire_still), as one fixed body (Broken::lies): a wrecked town costs a body a building, and is
    // stood on all the same. (The chips: none.) Made again when there is more of it.
    // `wake`: what slept on it is woken (some of it is gone from under that).
    void lay_kept(world::EntityId id, Tracked& t, const world::Kit& kit, bool wake = false);
    // Where something touches what lies: those there, and what is on top of them, are loose bodies
    // again as they were (as many as leave room for what breaks next), the chips among them come down
    // on what is left, and the rest lies on. Returns how many are loose.
    struct Box {
        DVec3 middle{};
        Vec3 half{};
    };
    usize wake_kept(world::EntityId id, Tracked& t, std::span<const Box> touched, bool glass = false); // `glass`: that in frames too
    static Box turned(const Vec3& middle, const Vec3& half, const world::Transform& at); // round a box of its own frame (unscaled)
    static bool meet(const Box& x, const Box& y); // nearer than touching pieces lie
    // These of its poses, which lie: loose bodies, and down as rubble. Returns how many are bodies.
    usize free_lying(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const u32> bodied, std::span<const u32> dropped);
    // What was at `from` no longer holds anything: what lay on it, of any building, and has nothing else
    // under it comes down, and what lay on that; as bodies while there is room, else as rubble.
    void let_go(std::vector<Box> from);
    // These of its poses, which lie, come down: as bodies while there is room, the rest as rubble.
    void drop_from(world::EntityId id, Tracked& t, const world::Kit& kit, std::vector<u32>& going);
    // What lies as one fixed body may have lain on what has gone since without a word (a loose piece that
    // rolled away, a body given up beside it): every two seconds while anything moves, and once more when all
    // is still, what lies is gone over a little an update, and what touches nothing else comes down.
    void look_at_lying();
    struct Look {
        struct Lying {
            world::EntityId id = 0;
            u32 piece = 0;
            DVec3 at{};
            Box box;
            bool seen = false;
            bool framed = false; // (glass where it was cut)
        };
        u64 began = 0, stirred = 0;          // steps
        std::vector<world::EntityId> sites;  // to go over (none: not looking)
        usize next = 0;                      // of them
        std::vector<Lying> lying;
        std::unordered_map<world::CellCoord, std::vector<u32>, world::CellCoordHash> squares; // of `lying`, by its middle
        float widest = 0.0f;
        usize at = 0;                        // of `lying`: all before it seen
        std::vector<u32> group;              // of `lying`, touching each other
        usize met = 0;                       // of it: whom those touch found
        usize asked = 0;                     // of it
        std::unordered_set<BodyId> bodies;   // of `sites`, as `lying` was gathered
        std::map<world::EntityId, std::vector<std::pair<u32, DVec3>>> going; // what hangs: the pieces, and where
        std::map<std::pair<world::EntityId, u32>, DVec3> let_go; // from where, last
    };
    Look m_look;
    // The pieces of what lies as they lie.
    static Box lying_box(const world::KitPiece& piece, const world::Transform& at);
    // One that lay there comes down as rubble (its pose, and the counts).
    void drop_lying(world::EntityId id, Tracked& t, const world::Kit& kit, PiecePose& pose);
    usize wake_kept_near(const DVec3& point, float radius);
    // The standing pieces of a broken placement as one fixed body (its standing_parts set).
    BodyDesc standing_body(world::EntityId id, Tracked& t, const world::Kit& kit) const;
    // A broken kit's bodies gone (into `gone`), its pieces drawn whole again.
    void mend(world::EntityId id, Tracked& t, std::vector<BodyId>& gone);
    // Breakable placements that touch, broken as one building: a kit of all their pieces, placed as one
    // Tracked under an id of its own (k_joined_id on), which everything that breaks things knows as any
    // other. Outside, a placement's pieces are its own still (inside, outside; show).
    struct Joined {
        struct Member {
            world::EntityId id = 0; // 0: gone for good, another of its placement's pieces in its place
            u32 from = 0;
            u32 count = 0;
            world::Transform at; // where the scene had it
            std::string kit;
            bool away = false; // taken out of the scene, or moved: no body, though the rest stand as if it were there
            std::shared_ptr<const Broken> alone; // its pieces by itself,
            world::Transform in;                 // and where it is in the building's frame
            float foot = 0.0f;                   // the ground under it, there
            float hold = 1.0f, bend = 1.0f;      // its kit's (take_strengths)
            std::vector<world::CellCoord> cells; // its squares of ground (Tracked::cells)
        };
        world::Kit kit;
        std::vector<Member> members; // by `from`
    };
    static constexpr world::EntityId k_joined_id = world::EntityId{1} << 63;
    static bool is_joined(world::EntityId id) { return id >= k_joined_id; }
    std::unordered_map<world::EntityId, Joined> m_joined;
    std::unordered_map<std::string, world::EntityId> m_joined_kits; // by the kit's name
    world::EntityId m_joined_next = k_joined_id;
    // The breakable placements by the squares of ground they are over (k_near_cell metres).
    std::unordered_map<world::CellCoord, std::vector<world::EntityId>, world::CellCoordHash> m_near;
    u64 m_near_version = 1;
    void put_near(world::EntityId id, Tracked& t);
    void take_near(world::EntityId id, Tracked& t);
    // The building `id` breaks as: joined with what it touches now, if it is not yet; `id` itself when
    // that is nothing.
    world::EntityId join(world::EntityId id);
    bool may_join(world::EntityId id) const;
    // Blows on pieces of placements as blows on those of the buildings they are of, each once.
    using Pushes = std::vector<std::pair<u32, Vec3>>;
    void join(std::vector<std::pair<world::EntityId, Pushes>>& blows);
    // What stands on the ground of a building just joined: Broken's footings.
    void find_footing(Tracked& t, const Joined& of, std::span<const u8> fresh, Frame& frame); // fresh: the members it is asked of
    // A pane of glass with shards out: held by its frame alone. The pieces that hang on nothing by it.
    std::optional<std::vector<u32>> hold_pane(Tracked& t, const world::Kit& kit);
    std::vector<u32> hold_joined_panes(const Tracked& t, const Joined& j, std::vector<u8>& shard) const;
    // The shards of a pane that is one piece of a kit, struck: those its frame holds stay in it, as what lies.
    std::vector<u32> hold_shards(const Tracked& t, const world::Kit& kit, u32 pane_piece, const Vec3& push, bool cracked, std::span<const PiecePose> left) const;
    const PiecePose* framed(world::EntityId id, const Tracked& t, const world::Kit& kit, u32 piece) const; // none: not glass left in its frame
    struct KnockedOut {
        u32 piece = 0;
        Vec3 push{};
        std::optional<DVec3> at{};
    };
    usize knock_out(world::EntityId id, const KnockedOut& blow); // such glass, and what is within the blow's reach of it
    static bool in_frame(const Tracked& t, const world::Kit& kit, const PiecePose& pose);
    void hold_again();
    std::vector<DVec3> m_struck_at; // where the blows being dealt met things
    std::map<world::EntityId, std::vector<Box>> m_hold_again; // whose glass in frames is judged anew: about what went
    std::set<std::pair<world::EntityId, u32>> m_hold_panes; // and the windows of it still to look at
    struct Joining;
    Joining joining(world::EntityId id, const world::Transform& base);
    std::vector<Joining> gather(std::vector<Joining> first, const world::Transform& base, usize solid, usize count);
    void append(world::EntityId in, std::vector<Joining>& parts);
    void adopt(std::span<const world::EntityId> made);
    void hand_over(std::vector<std::pair<BodyId, std::vector<u32>>>& stood, const Tracked& t);
    void take_strengths(world::EntityId id, Joined& j); // its pieces' strength, hold and bend as their kits say now
    static const Joined::Member& member_of(const Joined& j, u32 piece);
    // How high the ground is under a broken placement's piece, in its frame (a row of houses up a hill:
    // each its own).
    float foot_of(world::EntityId id, const Tracked& t, u32 piece) const;
    // A placement's piece as its building's, and the other way round (not joined: the same).
    std::pair<world::EntityId, u32> inside(world::EntityId id, u32 piece) const;
    std::pair<world::EntityId, u32> outside(world::EntityId id, u32 piece) const;
    // One placement out of its building, which stands on without it (moved by an edit, or streamed out);
    // and in again, where it was. False: it cannot be (broken since).
    void leave(world::EntityId id, Tracked& t);
    bool come_back(const world::Entity& e);
    std::unordered_map<world::EntityId, world::EntityId> m_away; // which building a placement left
    std::unordered_map<world::EntityId, u64> m_moved;           // breakable placements moved a moment ago, and at which step
    std::vector<world::EntityId> m_joined_changed;               // buildings whose standing body is to be made again
    void remake_joined();
    // A building taken apart: its placements stand (or lie) each as `kept` damage has it, to be made anew.
    std::vector<world::EntityId> part(world::EntityId id, std::vector<BodyId>& gone);
    // Joined buildings' poses to be drawn (in m_redraw) told as their placements'.
    void show();
    // owner_of, by the building where it is joined into one.
    Owner owner_in(BodyId body, u32 part) const;
    // Pieces of a breakable kit come loose (with what they held up), each
    // pushed by its `pushes` entry (m/s). Returns how many came loose. `given`: bonds of it gave
    // way (Broken::cut): what they held falls though nothing is pushed.
    // (`crumbles`: what is pushed comes down as rubble, with no body.)
    usize loosen(world::EntityId id, Tracked& t, const std::vector<std::pair<u32, Vec3>>& pushes, bool given = false, bool crumbles = false);
    // One placement under a blow (impact): how many of its pieces came loose.
    struct Blow {
        DVec3 point{};
        float radius = 0.0f;
        float impulse = 0.0f;
        u64 serial = 0; // (a building joined out of several takes one blow once)
    };
    u64 m_blow_serial = 0;
    std::unordered_map<world::EntityId, std::vector<u64>> m_blown_by; // joined buildings' blows taken (Blow::serial), while any is going on
    usize blow_on(world::EntityId id, const Blow& blow);
    std::deque<std::pair<world::EntityId, Blow>> m_blows; // still to reach theirs
    u64 m_blown = 0;                                      // the step they last went on
    // A broken placement to be weighed again in a moment (the stress solver, on m_builder), and the
    // answers in: overloaded bonds give, what loses its hold falls. Returns how many pieces fell.
    void strain(world::EntityId id);
    // A limb (`by`) pushing on a standing piece with `force` (N, world): it bears on the joints too.
    void push(world::EntityId id, const Tracked& t, u32 piece, BodyId by, const Vec3& force);
    usize settle_strains();
    void break_from_hits();
    // The seam at a bond of `b` (placed at `at`) told, as torn or given.
    void tell_seam(BreakKind kind, world::EntityId id, const Broken& b, u32 bond, const world::Transform& at);
    // The seams between `pieces` (in order) and what they were joined to until now: one another, and
    // with `standing` what still stands; not those within one body.
    void tell_torn(world::EntityId id, const Broken& b, std::span<const u32> pieces, bool standing, const world::Transform& at);
    // A loose piece (or several still joined) come down on something.
    void tell_landed(world::EntityId id, u32 index, const world::KitPiece& piece, const DVec3& at, const Vec3& out, float size, float impulse);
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
    // `pieces` by which are joined to one another (each group in order; more than k_most_chunk parted
    // between storeys, `up` in the placement's frame).
    std::vector<std::vector<u32>> joined(const Broken& b, std::span<const u32> pieces, const Vec3& up) const;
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
    // A loose piece with no body on its way through the air to where it will lie: thrown, turning,
    // and once more a little off the ground. Worked out when it comes loose; the steps know nothing
    // of it.
    struct Flight {
        u32 piece = 0;
        world::Transform end;     // where it will lie
        DVec3 from{};             // its middle, at the start
        DVec3 hop{};              // where it first touches down
        DVec3 to{};               // where it lies
        Vec3 middle{};            // its middle from its origin (its own axes, scaled)
        float rise = 0.0f;        // m/s up at the start
        float falls = 0.0f;       // seconds to `hop`
        float hops = 0.0f;        // and from there
        Quat turned{};            // as it was
        Vec3 axis{0.0f, 1.0f, 0.0f};
        float turns = 0.0f;       // radians about `axis` by the end
        double began = 0.0;       // steps
    };
    static world::Transform along(const Flight& f, float seconds);
    // How high rubble lies, by a metre of ground (and which ground: 3 m of height): what comes down
    // next lies on it, or rolls off it when it is steep. What each building's gave, to take back.
    struct Heap {
        i64 x = 0, y = 0, z = 0;
        bool operator==(const Heap&) const = default;
    };
    struct HeapHash {
        usize operator()(const Heap& h) const {
            return static_cast<usize>((static_cast<u64>(h.x) * 0x9E3779B97F4A7C15ull) ^ (static_cast<u64>(h.y) * 0xC2B2AE3D27D4EB4Full) ^
                                      (static_cast<u64>(h.z) * 0x165667B19E3779F9ull));
        }
    };
    // Rubble lying (or to lie) on a building's body, its own or another's: how it lies, and the height of
    // the floor. When that body goes, whatever took it away, it is looked at again (m_unperched) and flies
    // on if nothing is under it.
    struct Perched {
        world::EntityId of = 0;
        u32 piece = 0;
        DVec3 at{};
        double floor = 0.0;
        bool looked = false; // it is known to have been on something (else: a save's, not looked at yet)
        Heap on;             // what it raised the heap there by (come_down), taken back as it flies on
        i64 wide = 0;
        float raises = 0.0f;
    };
    std::map<BodyId, std::vector<Perched>> m_perched;
    std::vector<Perched> m_unperched;
    bool m_lifting = false; // set_lifting
    u32 m_unperched_waits = 0;
    // How a loose piece placed `at` comes down as rubble: thrown by `push` (m/s), flat on what is
    // under it and on the rubble there already (`base`: the building's foot, if nothing). `flies`:
    // falling as long as it takes; else thrown as far as half a second carries it.
    Flight come_down(world::EntityId id, const world::KitPiece& piece, const world::Transform& at,
                     const Vec3& push, u32 index, double base, bool flies);
    // Rubble with nothing under it any more comes down from there (so many an update).
    void fly_on();
    // Flown pieces drawn where they are now; how many.
    usize fly();
    // Whether a piece so big (m across, about) is worth a body with `awake` awake.
    bool worth_body(float across, usize awake) const;
    // What is not of a building and met loose pieces of one: until which step it is looked ahead of.
    std::map<BodyId, u64> m_pushing;
    BodyId m_pushed_last = k_no_body; // whose turn it was last, of those there were no looks left for
    u64 m_pushed_step = 0;            // the step they were last looked at after
    std::unordered_map<BodyId, std::pair<u32, float>> m_knocked; // knock()'s wear: which piece, how much
    std::unordered_map<world::EntityId, std::vector<Flight>> m_flights; // each in piece order
    usize m_flying = 0;    // how many
    double m_flown = -1.0; // when they were last drawn (steps)
    std::unordered_map<Heap, float, HeapHash> m_heaps;
    std::unordered_map<world::EntityId, std::vector<std::pair<Heap, float>>> m_heaped;

    PhysicsWorld& m_physics;
    ScenePhysicsSettings m_settings;
    u64 m_scene = 0;
    std::vector<world::Kit> m_kits;
    u64 m_kits_version = 1;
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
        u8 tipped = 0;     // times tip() has pushed it over
        u8 rattles = 0;    // looks in a row it has gone nowhere, however fast it shakes (rest_heaps)
        u8 stays = 0;      // looks in a row it has been near `anchor`
        DVec3 anchor{};
        u8 freed = 0;      // times it was let go for want of something under it, and stayed there
        bool firm = false; // held where it lies (set_firm)
    };
    std::unordered_map<BodyId, PieceOf> m_piece_bodies; // loose pieces' bodies
    // Lets a kit's loose pieces sleep together once nearly all of them lie still: a heap of hundreds
    // stays awake for half a minute for the one or two wedged pieces the solver goes on pushing out
    // of others. Looked at every so many physics steps.
    void rest_heaps();
    // A loose piece standing on end and still: pushed over, for what nothing joins any more does not
    // go on standing as the storeys it was; one that cannot tip for what is on it gives way under
    // it (`gives`: it comes down with no body).
    // Only while something lies on it, or it stands on other loose pieces: a lone wall may stand.
    enum class Stands : u8 { no, tipped, gives };
    Stands tip(BodyId body, PieceOf& of, const BodyState& at);
    // Loose bodies taken out of the simulation, coming down as rubble: `flying` from where they are,
    // laid back on the ground (`through` it: pushed there by the weight on them, with nothing below
    // to land on), or left where they are (`gone` off the edge of the world).
    enum class Falls : u8 { flying, through, gone };
    void let_fall(std::span<const BodyId> bodies, Falls how);
    // What lies `still` in a heap that is still coming down is held there, but for what lies on
    // something `going`: the heap sets from the bottom up, rather than hundreds of tonnes being
    // pushed about under what lands on it. Let go, asleep, once all of it is at rest, or struck.
    void set_firm(std::span<const BodyId> still, std::span<const BodyId> going);
    void loosen_firm(std::span<const BodyId> bodies, bool awake);
    // Half way between rest_heaps' looks: what is held and has nothing under it any more falls
    // again; a heap touching nothing awake is let go.
    void look_at_held();
    u64 m_held_at = 0; // the step of its last look
    std::unordered_map<world::EntityId, std::vector<BodyId>> m_firm; // (some perhaps gone since)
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
    // Where something loose still hangs on, bent (PhysicsWorld::add_hinge), by placement.
    struct Bend {
        u32 bond = 0;     // the seam (Frame::bonds)
        u32 holds = 0;    // the piece it hangs from
        u32 hangs = 0;    // the piece of it that hangs
        Vec3 at{};        // the hinge, its axis and the way through the seam, all as they stood
        Vec3 axis{};
        Vec3 through{};
        HingeDesc desc;   // what it stands (the rest of it is filled in by hang)
        HingeId hinge = 0;
    };
    struct Bends {
        std::shared_ptr<Broken> of; // (another: the placement was mended, these are over)
        std::vector<Bend> all;
    };
    std::map<world::EntityId, Bends> m_bends;
    u32 m_torn = 0;
    // What of `newly` (just come loose) bends rather than break off: `push` how each is thrown,
    // `struck` those a blow knocked out (from what they carried too: they hang from what stands or not at all).
    // `at` is how the placement stands, or would for them to be where they are. `fell`: they came apart
    // as they landed, and hang from one another only.
    void bend(world::EntityId id, Tracked& t, const world::Kit& kit, std::span<const u32> newly, std::span<const Vec3> push, std::span<const u8> struck,
              const Quat& at, bool fell);
    // Whether a piece is a slab or girder held out level by the seam at its end (`down` in the placement's frame).
    static bool hangs_out(const world::Kit& kit, const Broken& b, u32 bond, u32 piece, const Vec3& down);
    static float mass_of(const world::Kit& kit, const Broken& b, u32 piece); // kg
    // Whether a piece is a length of post: much taller than it is wide.
    static bool is_post(const Broken& b, u32 piece, const Vec3& down);
    // Holds the two bodies its pieces are of now; false: there are no two to hold.
    bool hang(const Tracked& t, const world::Kit& kit, Bend& bend);
    // What tore, and what hangs from (or as) another body than it did.
    void mind_bends();
    void mind_bends(world::EntityId id);
    void drop_bends();
    // Whether the body hangs from another (not: holds one).
    bool hangs(BodyId body) const;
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
    MeshShapes* m_mesh_shapes = nullptr;
    // By mesh, those whose bodies were made from its shape, or would be (some no longer: told once for nothing).
    std::unordered_map<std::string, std::unordered_set<world::EntityId>> m_mesh_users;
    struct MeshWait {
        DVec3 at{};
        double reach = 0.0; // metres round it that it may stand in
        bool guessed = false; // (a guess)
    };
    std::unordered_map<world::EntityId, MeshWait> m_mesh_waits; // whose mesh's shape is on its way, standing still
    PlaceGrid m_waits_near, m_waits_falls;                      // where those are: how near is too near, and for what falls
    void put_wait(world::EntityId id, const MeshWait& wait);
    void drop_wait(world::EntityId id);
    void move_wait(world::EntityId id, const DVec3& at);
    // Placements of breakable kits about to get a body, by the hulls a worker still makes for them
    // (ScenePhysicsSettings::hulls_behind); each has its place among the waits above.
    std::unordered_map<world::EntityId, std::shared_ptr<const HullShapes>> m_hull_waits;
    // What `e` must wait for (begun if it was not); null: nothing.
    std::shared_ptr<const HullShapes> hulls_on_their_way(const world::Scene& scene, const world::Entity& e) const;
    void wait_for_hulls(const world::Entity& e, std::shared_ptr<const HullShapes> hulls);
    // One that keeps its body for now put where the scene has it, at rest. False: it is there.
    bool stand_at(world::EntityId id, Tracked& t, const world::Transform& at);
    std::vector<std::string> m_mesh_changed;                    // (follow_meshes' scratch)
    std::optional<DVec3> m_camera;
    Dust* m_dust = nullptr;
    BreakEvents m_told;
    u32 m_rubble = 0;
    u32 m_kept = 0; // pieces down as kept damage says
    u32 m_laid = 0; // placements with a body of what lies (Broken::lies)
    mutable u32 m_rays_left = 0; // rubble_rays left in this blow
    std::unordered_map<world::CellCoord, double, world::CellCoordHash> m_ground_seen; // past them: how high the ground is, by square of it
    void new_rays();             // (a blow begins)
    // Ground tiles to look at, and those whose shape is being made.
    std::unordered_map<world::CellCoord, Tile, world::CellCoordHash> m_tiles;
    std::deque<world::CellCoord> m_tile_queue;
    std::unordered_set<world::CellCoord, world::CellCoordHash> m_tile_queued;
    std::vector<world::CellCoord> m_building;
    std::deque<BodyId> m_tiles_leaving; // of tiles taken away: let go a share a sync
    mutable WaitGroup m_builds;
    mutable WaitGroup m_hull_builds; // hull_shapes'
    WaitGroup m_weighings; // settle_strains' jobs
    mutable JobSystem m_builder{1}; // last: its jobs end before the rest goes
};

} // namespace giant::sim
