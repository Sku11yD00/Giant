// The editor's navigation (giant/nav/nav.h): the walkable ground of the
// world cells that are asked for, built on workers from the terrain, the
// scene's fixed bodies and the scatter trees, kept up to date as they
// change, and paths searched over it a bounded share a frame.
//
// Tiles are built when a search reaches one not built, at most
// tiles_in_flight at once on two
// workers, from copies (the terrain's tiles around, the obstacles there),
// so the scene changes freely meanwhile; a tile whose inputs changed
// while it was built is built again. Built tiles are checked against
// their inputs a few a frame (the terrain's tile versions, the scatter
// placements, the entities in and around them), and those changed are
// built again; the oldest unused go past max_tiles.
//
// Obstacles: entities with a fixed body (shown or not, as the physics has them) (cube, sphere, plane,
// kit pieces: boxes of their size, turned as they are; spheres the box
// around them; a kit's pieces knocked loose left out), meshes as they are,
// but for their leaves (mesh_collision.h: their doorways are gone through and
// their floors and stairs walked; `Entity::collision` box or hull: a box), and
// scatter trees' trunks. Dynamic bodies, swinging things, animated meshes,
// cloth and decals are not obstacles (what moves is avoided by what walks,
// not by the map). Where there is no terrain, the lowest obstacle top with
// head room is the ground there (nav.h: a floor plane, a deck). An entity
// whose footprint covers more than k_large_cells cells (a floor under a
// whole town) is kept apart and looked at for every tile.
//
// View state: nothing of it is saved.
#pragma once

#include "mesh_collision.h"
#include "mesh_library.h"
#include "scatter_placer.h"

#include "giant/core/jobs.h"
#include "giant/nav/nav.h"
#include "giant/render/renderer.h"
#include "giant/sim/scene_physics.h"
#include "giant/world/scene.h"

#include <deque>
#include <limits>
#include <memory>
#include <tuple>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

class LiveReport;

// Kit placements' pieces knocked loose while simulating, by placement (ScenePhysics::piece_poses).
using LoosePieces = std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>;

// What an entity stands in the way with (none for those that do not): boxes, and of a mesh what of it is
// solid (`solids`; null: a box of about its size). `live`: pieces knocked
// loose while simulating (left out, as the scene's kept damage's are).
void nav_obstacles(const world::Scene& scene, const world::Entity& e, const render::Renderer* renderer,
                   const MeshLibrary* meshes, std::vector<nav::Obstacle>& out, const LoosePieces* live = nullptr,
                   MeshSolids* solids = nullptr);

// More cells than this under an entity's footprint: kept apart (m_large).
inline constexpr usize k_large_cells = 64;

class NavState {
public:
    // Without a renderer or meshes (tests), mesh entities are boxes of their scale.
    NavState(const render::Renderer* renderer, const MeshLibrary* meshes, const ScatterPlacer* scatter);
    ~NavState();
    NavState(const NavState&) = delete;
    NavState& operator=(const NavState&) = delete;

    // The scene's changes followed (as the cloth's): the tiles they touch
    // marked to be built again.
    void follow(const world::Scene& scene, const world::SceneChanges& changed);
    // Each frame: finished tiles taken, tiles checked and started, searches
    // moved on (at most nodes_per_frame samples between them).
    void update(const world::Scene& scene);
    // The pieces knocked loose while simulating (not owned; null: none): a building brought down
    // while playing is walked through, not round, once its tiles are built again (each update
    // looks over the broken placements for those whose loose pieces changed). Stopping (no loose
    // pieces) puts it back in the way.
    void set_loose(const LoosePieces* loose) { m_loose = loose; }
    u32 nodes_per_frame = 1536;  // about 0.7 ms
    // Work past which a search waits behind the ordinary ones (see update).
    u64 long_search_work = 1u << 16;
    u32 tiles_in_flight = 2;
    u32 checks_per_frame = 32;   // built tiles looked at for changed inputs
    usize max_tiles = 512;       // about 50 MB (a tile's samples and its coarse map)

    // A search, run over frames; its handle. One found over a tile older
    // than what it is built from is searched again once that tile is built
    // (search() then shows the new one, searching: a few times at most).
    using SearchId = u32;
    SearchId find_path(const DVec3& from, const DVec3& to);
    const nav::PathSearch* search(SearchId id) const;
    // Found (and not waiting for stale tiles under its path to be searched
    // again) or failed: its answer stands.
    bool settled(SearchId id) const;
    void cancel(SearchId id);
    usize searches() const { return m_searches.size(); }
    // Searches waiting for a tile to be built (the rest search, or are done).
    usize searches_waiting() const;
    // At once (a command): the tiles it needs built here (at most
    // max_tiles_now), then searched to the end (at most `nodes`).
    // `stale`: the path found crosses a tile older than what it is built
    // from that it could not build again (past max_tiles_now).
    // `work_now`: samples' worth of searching it may do here (past it the
    // search is handed back unfinished: search over frames instead);
    // `work`: what it did (every search it made, searched again past stale
    // tiles, counted).
    std::unique_ptr<nav::PathSearch> find_path_now(const world::Scene& scene, const DVec3& from, const DVec3& to,
                                                   u32 max_tiles_now = 64, u32* built = nullptr, bool* stale = nullptr,
                                                   u64 work_now = std::numeric_limits<u64>::max(), u64* work = nullptr);
    // Searching done at once (commands sending walkers) shares this much a
    // frame (rule 9: three hundred walkers sent in one frame must not search
    // a million samples each there); what is left of it this frame.
    u64 searching_now_per_frame = 1u << 14;
    // What a tile built at once (by a command) is counted as against that
    // share (a bare tile takes about as long as this much searching).
    u64 tile_now_work = 1u << 13;
    u64 search_now_left() const { return m_now_spent >= searching_now_per_frame ? 0 : searching_now_per_frame - m_now_spent; }
    void spend_search_now(u64 work) { m_now_spent += work; }
    bool search_now_untouched() const { return m_now_spent == 0; } // none sent yet this frame
    // The tile of `cell` built now if it is not (or is stale).
    const nav::NavTile* tile_now(const world::Scene& scene, world::CellCoord cell);

    const nav::NavMap& map() const { return m_map; }
    // The scene's nav links (world::NavLink: those enabled) given to the map when they change; a link's
    // id in the map is its place in scene.nav_links. update does it each frame; a command that reads the
    // map just after changing them calls it first.
    // `sure` false: a second look within a frame goes by the links' count alone (three hundred walkers
    // sent in one frame do not each compare four thousand links).
    void follow_links(const world::Scene& scene, bool sure = true);
    usize building() const { return m_building.size(); }
    usize stale() const { return m_dirty.size(); }
    u64 tiles_built() const { return m_built; } // ever
    const nav::NavSettings& settings() const { return m_map.settings(); }

    // Its counts, for take_snapshot (live_snapshot.h).
    void report_live(LiveReport& report) const;

private:
    struct Inputs {
        u64 terrain[9] = {}; // the terrain's tile versions around (3 x 3)
        u64 scatter[9] = {}; // the scatter placements' serials around
        u64 entities = 0;    // the cell's entity stamp
        u64 large = 0;       // the large entities' stamp
        u64 links = 0;       // the ends of the ways over in it (m_link_ends)
        u64 water = 0;       // the waters' reaching the cell (m_waters: their stamps summed)
        bool operator==(const Inputs&) const = default;
    };
    struct Building {
        world::CellCoord cell;
        Inputs inputs;
        std::unique_ptr<WaitGroup> done;
        std::shared_ptr<nav::NavTile> result;
    };
    void follow_one(const world::Scene& scene, world::EntityId id);
    void follow_all(const world::Scene& scene);
    void unplace(world::EntityId id);
    void touch(world::CellCoord cell);
    void want(world::CellCoord cell); // a search waits for it
    Inputs inputs_of(const world::Scene& scene, world::CellCoord cell) const;
    // What build_tile needs, copied: the terrain around, the obstacles there.
    struct Job {
        world::Terrain terrain;
        std::vector<nav::Obstacle> obstacles;
        std::vector<world::Water> waters; // those reaching the cell
        std::vector<DVec3> link_ends;     // the links' in it
    };
    Job job_of(const world::Scene& scene, world::CellCoord cell) const;
    void start(const world::Scene& scene, world::CellCoord cell);
    void keep(nav::NavTile tile, const Inputs& inputs);
    void evict();

    const render::Renderer* m_renderer;
    const MeshLibrary* m_meshes;
    std::optional<MeshSolids> m_solids; // (with both of them)
    const ScatterPlacer* m_scatter;
    JobSystem m_jobs{2};
    nav::NavMap m_map;
    std::vector<world::NavLink> m_links; // the scene's, as last given to the map
    std::unordered_map<world::CellCoord, std::vector<DVec3>, world::CellCoordHash> m_link_ends; // of those not off, by cell
    u64 m_links_frame = ~u64{0};         // the frame they were last compared whole
    u64 m_scene = 0;
    // Each entity's obstacles and the cells they reach; each cell's entities.
    struct Placed {
        std::vector<nav::Obstacle> boxes;
        std::vector<world::CellCoord> cells;
    };
    std::unordered_map<world::EntityId, Placed> m_placed;
    const LoosePieces* m_loose = nullptr;
    // Placements with loose pieces as last seen: how many, the first and last (poses are in piece
    // order: a set put back and broken again differently shows), the frame that last changed, the
    // frame last queued to be followed, and whether a change waits to be followed.
    struct LooseSeen {
        usize count = 0;
        u32 first = 0;
        u32 last = 0;
        u64 changed = 0;
        u64 queued = 0;
        bool waiting = false;
    };
    std::unordered_map<world::EntityId, LooseSeen> m_loose_seen;
    // A collapse goes on over many frames: a placement is followed once its pieces have stopped
    // coming loose for k_loose_quiet frames, or every k_loose_every while they go on (its tiles are
    // not built again and again meanwhile, nor do searches wait on them all that time).
    static constexpr u64 k_loose_quiet = 10;
    static constexpr u64 k_loose_every = 30;
    void follow_loose(const world::Scene& scene);
    void queue_refollow(world::EntityId id);
    std::unordered_map<world::CellCoord, std::vector<world::EntityId>, world::CellCoordHash> m_in_cell;
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_stamp; // the cell's entities changed
    std::unordered_set<world::EntityId> m_large; // placed with no cells: looked at for every tile
    u64 m_large_stamp = 0;
    u64 m_next_stamp = 1;
    u64 m_meshes_version = 0;
    u64 m_meshes_kept = 0; // MeshLibrary::rests_and_wakes when last tidied
    u64 m_made_version = 0; // the library's, when m_solids was last tidied for it
    std::vector<world::Kit> m_kits; // as last followed (the scene does not track them)
    // The scene's water as last looked at (not tracked: compared each update), and each
    // body's ground and stamp: its kind, whether it shows, its level in steps of
    // k_water_step, its ground to the metre and its shore to 2 m, so a lake rising a few
    // millimetres at a time (LakesFilling) builds the tiles under it again as its level or
    // shore passes a step, not each write.
    struct WaterBox {
        double min_x = 0.0, min_z = 0.0, max_x = 0.0, max_z = 0.0;
        bool everywhere = false; // a sea
        u64 stamp = 0;
    };
    std::vector<world::Water> m_water;
    std::vector<WaterBox> m_waters; // as m_water, one each
    static constexpr float k_water_step = 0.2f;
    void follow_water(const world::Scene& scene);
    bool reaches(const WaterBox& box, world::CellCoord cell) const;
    std::unordered_map<world::CellCoord, Inputs, world::CellCoordHash> m_inputs; // each built tile's
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_used;      // frame last used
    std::vector<Building> m_building;
    std::set<std::pair<i32, i32>> m_dirty; // built tiles to build again
    std::deque<world::CellCoord> m_wanted; // tiles searches wait for, first come first
    std::vector<world::CellCoord> m_check; // scratch: built tiles in check order
    usize m_check_next = 0;
    u64 m_frame = 0;
    u64 m_built = 0;
    u64 m_now_spent = 0; // search_now_left: spent this frame
    static constexpr usize k_ahead_tiles = 128; // tiles along a long way's line asked for when it is begun
    u32 m_evict_wait = 0; // frames evict leaves the map alone (it found too few to drop)
    static constexpr u64 k_keep_every = 32; // frames between a running search's tiles marked used (well under evict's k_recent)
    struct Search {
        std::unique_ptr<nav::PathSearch> search;
        DVec3 from{}, to{};
        u32 redone = 0; // searched again, found over a stale tile
        std::vector<world::CellCoord> waits; // found over these stale tiles: searched again once they are built
        bool checked = false; // its path looked over for stale tiles (once, when found)
    };
    std::unordered_map<SearchId, Search> m_searches;
    std::vector<std::tuple<bool, u64, SearchId>> m_moving; // update's scratch: searches to move on, in turn
    // Entities to look at again (their kit or mesh changed), a share a frame.
    std::deque<world::EntityId> m_refollow;
    std::unordered_set<world::EntityId> m_refollowing;
    u32 refollows_per_frame = 256;
    u32 refollow_pieces_per_frame = 16384; // kit pieces looked at by refollow a frame (at least one entity)
    bool stale_at(const world::Scene& scene, world::CellCoord cell) const;
    void refollow(const world::Scene& scene, usize count);
    SearchId m_next_search = 1;
};

} // namespace giant::editor
