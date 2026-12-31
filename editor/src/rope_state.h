// The editor's ropes and chains: rope entities (world::Shape::rope)
// hanging, swinging in the weather's wind and lying on the ground
// (giant/sim/rope.h), each drawn as its own skinned mesh in the renderer
// whose joints are the line's points (render::Renderer::add_skinned_mesh),
// posed when it moves: the path cloth takes, so nothing new is drawn.
//
// Each visible rope entity is a line from its entity's origin (its
// rotation turns it; its scale is unused). Its mesh is made straight,
// along `end`, as long as the rope: a three-strand rope (a tube whose
// section turns along it) or chain links, each vertex carried by the two
// points it lies between. Meshes are made a few a frame (making one
// uploads it), and an entity draws nothing until its mesh is loaded. At
// most k_max_ropes are drawn; the rest wait (lowest ids first).
//
// View state, as cloth: nothing of it is saved or undoable. The
// simulation runs whether or not the physics plays, and only near the
// camera (sim::RopeSettingsSim).
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/wind.h"
#include "giant/geometry/mesh.h"
#include "giant/render/renderer.h"
#include "giant/sim/hit_shapes.h"
#include "giant/sim/rope.h"
#include "giant/sim/scene_physics.h"
#include "giant/world/scene.h"

#include <array>
#include <map>
#include <set>
#include <span>
#include <unordered_map>
#include <optional>
#include <vector>

namespace giant::editor {

// The most rings along a rope's tube and links along a chain (a longer
// one has longer pieces, not more).
inline constexpr u32 k_max_rope_rings = 512;
inline constexpr u32 k_max_chain_links = 192;
// Once this many vertices of rope meshes are made in a frame, the rest wait for the next.
inline constexpr usize k_vertices_per_frame = 4096;

// The line's mesh, straight along x from the origin: a rope's
// tube or a chain's links, each vertex weighted to the two points it lies
// between (joint = point index).
geometry::SkinnedTriangleMesh rope_mesh(const sim::Ropes::Line& line);
// The same as it is drawn: with coarser levels where those still bend as the line does.
geometry::SkinnedClusterMesh rope_clusters(const sim::Ropes::Line& line);
// How many vertices that mesh has.
usize rope_vertices(const sim::Ropes::Line& line);

// What `entity` is to a rope: a box or a ball it cannot pass (a fixed cube,
// plane or evenly scaled sphere), or nothing.
std::optional<sim::RopeSolid> rope_solid(const world::Entity& entity);
// All it is to ropes, added to `out`: the same for a plain entity (part 0),
// and for a kit placement its standing pieces that are such shapes (part:
// the piece's index in the kit; `loose`: its pieces come loose, which keep
// no rope out).
void rope_solids(const world::Scene& scene, const world::Entity& entity, const std::vector<sim::PiecePose>* loose,
                 std::vector<sim::Ropes::SolidPart>& out);

class RopeState {
public:
    static constexpr usize k_max_ropes = 256;

    // Without a renderer (tests) lines move but nothing draws them.
    explicit RopeState(render::Renderer* renderer);
    ~RopeState(); // the meshes leave the renderer
    RopeState(const RopeState&) = delete;
    RopeState& operator=(const RopeState&) = delete;

    // The scene's changes followed (ropes added, changed, moved, gone):
    // before the scene frame is built, with what it will take
    // (Scene::untaken_changes).
    void follow(const world::Scene& scene, const world::SceneChanges& changed);
    // The same, but leaving the meshes drawn as they are (commands and
    // blasts: the scene's latest edits seen first).
    void catch_up(const world::Scene& scene, const world::SceneChanges& changed);
    // Each frame: time moves on under `wind` over `ground` (null: none),
    // meshes are made (at most meshes_per_frame) and those that moved
    // posed. A rope given a new shape keeps showing its old mesh (still,
    // in its last pose) until the new one is loaded.
    void update(const WindState& wind, const DVec3& camera, double seconds, const sim::Ropes::Ground* ground = nullptr);
    // The bodies ropes are kept out of from the next update on: every character's bone capsules as posed
    // (those within the ropes' reach of the camera), and the player's own (none: not playing).
    void set_bodies(const sim::HitShapes& characters, const DVec3& camera, const sim::RopeCapsule* player = nullptr);
    // Breakable kits' loose pieces, by placement (ScenePhysics::piece_poses; null: none are): looked at by each
    // follow, a placement's solids made again when which of its pieces stand changes. Not owned.
    void set_loose(const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>* loose) { m_loose = loose; }
    // The solids that move, from the next update on: the entities with a plain shape (cube, evenly scaled
    // sphere) whose body falls or swings, where `poses` have them (the first map that has one: physics', the
    // swings'; none: where the scene has it), and the breakable kits' loose pieces (set_loose) where they
    // lie. Only those near a rope, within the ropes' reach of the camera; no more than
    // sim::k_max_rope_movers (said once).
    using Poses = std::unordered_map<world::EntityId, world::Transform>;
    void set_movers(const world::Scene& scene, std::span<const Poses* const> poses, const DVec3& camera);
    // Ropes tied to entities (world::RopeTie). `follow_ties`: each frame, before set_movers: their ends brought
    // to where those are drawn now (the first map that has one, else where the scene has it). A thing that
    // is not there: that end is where the rope has it. Tied to a breakable kit's piece that came loose,
    // it goes with that piece. `more`: `poses` are not all there are (a command's, between frames): what
    // none of them has, and the scene has where it had it, is left where it was.
    void follow_ties(const world::Scene& scene, std::span<const Poses* const> poses, bool more = false);
    // What such ropes hold back, for the physics' next steps (PhysicsWorld::set_tethers): one for each with a
    // dynamic body at an end, as long as the rope; its other end where `follow_ties` last had it, or on its body.
    std::span<const sim::Tether> tethers(const world::Scene& scene, const sim::ScenePhysics& bodies);
    // The entity each end of a rope is tied to (0: none, or not there).
    std::array<world::EntityId, 2> tied_to(world::EntityId rope) const;
    // How far apart what its two ends are tied to stands, over its length (as last followed): past 1 it is
    // pulled longer than it is. 0: not tied at both ends.
    float pulled(world::EntityId rope) const;
    u32 meshes_per_frame = 4;

    // What draws each rope entity (the scene frame's rope meshes), and
    // which to draw again (taken by the frame).
    const std::unordered_map<world::EntityId, render::MeshId>& meshes() const { return m_drawn; }
    std::vector<world::EntityId> take_redraw();

    sim::Ropes& ropes() { return m_ropes; }
    const sim::Ropes& ropes() const { return m_ropes; }
    usize waiting() const; // rope entities with no mesh yet
    usize count() const { return m_wanted.size(); } // rope entities, guests of the scene too
    u64 poses() const { return m_poses; } // handed to the renderer, ever

private:
    // What of its settings its mesh is made from.
    struct Form {
        float metres = 0.0f;
        float thickness = 0.0f;
        world::RopeLook look = world::RopeLook::rope;
        bool operator==(const Form&) const = default;
    };
    static Form form_of(const world::RopeSettings& s) { return {sim::rope_length(s), s.thickness, s.look}; }
    struct Drawn {
        render::MeshId mesh = render::k_no_mesh;
        Form form;          // the line it was made for
        u64 sent = 0;       // the line's version last posed
        bool ready = false; // loaded and posed
    };
    struct Made {
        Drawn current;     // drawn once ready
        Drawn replacement; // for a new form, made while `current` still shows; swapped in once ready
    };
    void follow_one(const world::Scene& scene, world::EntityId id);
    void drop(world::EntityId id);
    // A mesh for the line as it is now, or k_no_mesh (refused: noted).
    Drawn make(world::EntityId id, const sim::Ropes::Line& line);
    void pose(Drawn& d, const sim::Ropes::Line& line);

    render::Renderer* m_renderer;
    JobSystem m_jobs{2};
    sim::Ropes m_ropes;
    bool m_warned_solids = false; // said once that the solids are full
    bool m_short = false;         // solids were refused for want of room
    void warn_solids_full();
    std::set<world::EntityId> m_wanted;           // rope entities shown
    struct Tied {
        world::RopeTie tie[2];
        world::EntityId to[2] = {0, 0}; // found (ties by part: once their entities are looked up)
        std::optional<DVec3> at[2];     // where follow_ties last had them
        world::EntityId at_of[2] = {0, 0}; // on what
        Vec3 at_on[2];                  // and where on it
        world::Transform had[2];        // where the scene had those things then
        bool physical[2] = {false, false}; // the physics moved them then
        // Tied to a kit with pieces loose: the one it is on, and how many were then. (Found anew once that one is
        // split, or whole again, or there are fewer.)
        static constexpr u32 k_not_found = std::numeric_limits<u32>::max();
        u32 piece[2] = {k_not_found, k_not_found};
        usize loose[2] = {0, 0};
        DVec3 rest[2];                  // where its settings hold its ends
        float length = 0.0f;
        bool holds_end = false;
    };
    std::map<world::EntityId, Tied> m_tied; // of the wanted ones
    bool m_find_parts = false;              // entities changed: ties by part are looked up again
    void find_parts(const world::Scene& scene);
    struct Asks {
        world::EntityId instance = 0;
        u64 part = 0;
        world::EntityId rope = 0;
        u32 end = 0;
        world::EntityId found = 0;
        bool is(world::EntityId i, u64 p) const { return instance == i && part == p; }
    };
    std::vector<Asks> m_asks; // the ties by part, by instance and part
    bool asked_of(const world::Entity* e, world::EntityId id) const; // `id` (now `e`) became, or is no more, one of them
    // The piece end k is on, come loose (null: it stands, or the thing is no such kit); `off`: where on it, in
    // its own space, turned with it, in metres.
    const sim::PiecePose* loose_piece(const world::Scene& scene, const world::Entity& kit, Tied& t, u32 k, Vec3& off);
    std::vector<const sim::PiecePose*> m_pieces; // scratch
    std::vector<sim::Tether> m_tethers;          // scratch
    std::map<world::EntityId, Made> m_made;       // with a mesh (made, maybe not loaded yet)
    std::set<world::EntityId> m_refused;          // the renderer refused its mesh: not tried again until it changes
    std::vector<world::EntityId> m_swaps;         // replacements ready, swapped in at the next follow
    std::unordered_map<world::EntityId, render::MeshId> m_drawn;
    std::vector<world::EntityId> m_redraw;
    std::vector<Mat4> m_skin; // scratch
    std::vector<sim::HitShapes::Bounded> m_characters; // scratch
    std::vector<sim::RopeBody> m_bodies;               // scratch
    std::vector<sim::RopeCapsule> m_capsules;          // scratch
    std::vector<sim::Ropes::SolidPart> m_parts;        // scratch
    const std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>* m_loose = nullptr;
    std::unordered_map<world::EntityId, u64> m_loose_seen; // placements with pieces loose, and which (a hash)
    std::vector<world::EntityId> m_again;                  // scratch
    std::set<world::EntityId> m_moving;                    // entities that may be movers (a body that falls or swings, a plain shape)
    std::vector<sim::RopeMover> m_movers;                  // scratch
    // Scratch: the cells (of the ground plan) a rope reaches, a set kept in one block (each cell's key where
    // it hashes to or the next free place; `m_cell_mark` in a place: filled this frame). Too many, or a rope
    // too long to mark: all movers are asked about (`m_all_cells`).
    static constexpr u32 k_cells = 1u << 14;
    std::vector<u64> m_cells = std::vector<u64>(k_cells);
    std::vector<u32> m_cell_marks = std::vector<u32>(k_cells);
    u32 m_cell_mark = 0;
    u32 m_cells_filled = 0;
    bool m_all_cells = false;
    bool m_warned_movers = false;
    u64 m_kits = 0;           // the scene's kits as last followed (a hash of what of them ropes mind)
    void solids_of(const world::Scene& scene, const world::Entity* e, world::EntityId id);
    u64 m_scene = 0;          // identity as last followed
    u64 m_poses = 0;
};

} // namespace giant::editor
