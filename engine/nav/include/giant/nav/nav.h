// Navigation: where people can walk, and how to get from here to there,
// over a streamed open world.
//
//   nav::NavMap map;
//   map.set_tile(nav::build_tile(cell, terrain, obstacles, settings)); // per world cell, on a worker
//   nav::PathSearch search(map, from, to);
//   while (search.state() == nav::SearchState::searching) search.advance(4096); // a budget a frame
//   const std::vector<DVec3>& corners = search.path();
//
// The walkable ground is a grid per world cell (world::k_cell_size, 64 m):
// k_nav_side samples a side, 0.5 m apart, each with the height to stand at
// and whether it can be stood on. A sample is walkable where there is
// ground no steeper than max_slope_degrees, with nothing in the way from
// step_height above it up to `clearance` (a wall, a crate, a tree's
// trunk), kept agent_radius from what is (obstacles grow by it). Low
// things (a kerb, a pavement slab, a floor) are stood on: their top is the
// height there. Water too deep to wade (wade_depth or more over the ground:
// a lake, a river, the sea, a crater filled since) is swum: its samples are
// `deep`, walkable whatever the bed does under them (between two of them no
// slope or step counts: a steep bank under water is swum over; the height
// is the bed's), and a path through them
// costs k_swim_cost times its length, so paths go round a pond and across
// a river only where the way round is that much longer; an end in the
// water is reached where a bank into it can be walked (one too steep at
// the waterline is a wall, as on dry ground). What floats or stands in deep
// water blocks, or is stood on, by where a swimmer is (wade_depth under the
// surface), not by the bed. Shallower water is waded as dry ground. Tiles are built alone (build_tile: pure, any thread), from
// the terrain and the obstacles in and around their cell, so a streamed
// world builds the tiles near what walks and drops the rest.
//
// A path is searched over the samples of the tiles there are (8 ways from
// each, no step between neighbours higher than step_height, no corner
// cut past a blocked one), A* in bounded slices (advance: rule 9, a long
// search spreads over frames), from and to the nearest walkable samples
// (within snap_distance), then pulled straight where the way is clear
// (corners only where it turns). A search that reaches a tile not built
// says which (missing): build it and go on.
//
// A long way (SearchLimits::long_trip or more between its ends) is searched
// in two layers. Each tile keeps a coarse map of itself: its samples in
// blocks of k_coarse_block a side (8 m), each block's walkable samples in
// regions one can walk through without leaving the block. The search first
// goes over those regions (a few hundred times fewer than samples: 2 km of
// hills in a few thousand), then over the samples of the blocks that way
// passes and the blocks round them only (the corridor). So a way across a
// whole world is found in the work a few hundred metres took, and a way
// there is not is known from the regions alone. The regions join wherever a
// sample's move either way does, so where they say there is no way, there is
// none; where the samples then find none in the corridor (a move one way
// only, at a step), the search goes on over all the samples as a short one.
//
// Links (NavMap::set_links) are moves the ground does not give: a jump over
// a gap, a drop off a ledge, a climb up a ladder. Each goes from the sample
// under one point to the sample under another (one way, or both), costing
// the distance between them and `cost` metres more. The search takes one as
// it takes a step; the path it finds has a corner at each end of a link
// taken, and path_links() says which corners are reached by one (whoever
// walks the path crosses there in its own way: a hop, a climb). The coarse
// maps join the two ends' regions both ways (they may join more than there
// is, never less). A link's ends must each be on a walkable sample to be
// taken; one that is not is simply never used.
//
// Floors (NavTile::floors). A tile holds one height a sample. Where one stands over that as well (a storey over
// a room, a bridge over a road) or under it (a cave in a hill), the tile has more floors, each a tile of the
// same cell; in open country none but a rock's here and there. Sample (gi, gj) of floor f is sample (gi + f * k_floor_apart, gj), far past
// any world, so all that goes by samples goes by floors. A step goes on to whichever floor lies within a
// step's height beside it (they are head room apart: one at most).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/cell.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <span>
#include <unordered_map>
#include <vector>

namespace giant::nav {

inline constexpr u32 k_nav_side = 128; // samples a tile side
inline constexpr double k_nav_spacing = world::k_cell_size / k_nav_side; // 0.5 m

struct NavSettings {
    float max_slope_degrees = 40.0f; // steeper ground is a wall
    float step_height = 0.4f;        // what is walked up (a step, a kerb) and stood on
    float clearance = 1.8f;          // head room needed above the ground
    float agent_radius = 0.35f;      // kept from obstacles
    float wade_depth = 1.2f;         // water this deep over the ground is swum, not walked (the physics swims from 1.3 m)
};
inline constexpr float k_flight_steps = 2.25f; // the steps' height a flight of stairs goes up from one sample to the next at most (0.9 m: half of `clearance`, or two floors might be meant)
inline constexpr float k_swim_cost = 5.0f; // a metre swum counts as this many walked
inline constexpr u32 k_coarse_block = 16; // samples a side of a block of the coarse map (8 m)
inline constexpr u32 k_coarse_side = k_nav_side / k_coarse_block; // blocks a tile side
static_assert(k_coarse_side * k_coarse_side <= 64);                // (NavTile::floor_blocks)

// What a thing is made of where a box round it would not do (a house one walks into, a cave):
// triangles, asked for a tile at a time, from any thread.
class Solid {
public:
    virtual ~Solid() = default;
    // At least those within the box `lo` to `hi`, none off by more than `error` where that saves any (all in
    // its own space): three corners each, counter-clockwise from outside, put at the end of `out`. How many
    // of the corners put there are solid from outside only: the rest, after those, from behind too (sheets:
    // stood on whichever way they face).
    virtual usize triangles(const Vec3& lo, const Vec3& hi, float error, std::vector<Vec3>& out) const = 0;
};

// Something in the way (or stood on, if low enough): a box in the world, or what `solid` is within it.
struct Obstacle {
    DVec3 center{};
    Quat rotation{};
    Vec3 half{0.5f, 0.5f, 0.5f}; // half its size along its own axes, metres
    // Its triangles, scaled, turned by `rotation` and put at `origin`: walls that are walls and
    // doorways that are open, floors, ramps and stairs (as high as they go) that are walked.
    // The box above holds it whole.
    std::shared_ptr<const Solid> solid;
    DVec3 origin{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// A move the ground does not give (see the top of the file).
struct Link {
    DVec3 from{};
    DVec3 to{};
    bool both_ways = false;
    float cost = 0.0f; // metres on top of its length (0 to 10,000): how much a walker would rather walk round
    u32 id = 0;        // the caller's, given back by PathSearch::path_links (any but k_no_link)
};
inline constexpr float k_max_link_length = world::k_max_nav_link_length; // metres between a link's ends, over the ground
inline constexpr usize k_max_links = world::k_max_nav_links;
inline constexpr u32 k_no_link = 0xffffffffu;

// One world cell's walkable ground.
struct NavTile {
    world::CellCoord cell;
    std::vector<float> height; // per sample (row by row along +z, each along +x): where one stands (NaN: no ground)
    std::vector<u8> walkable;  // 1: can be stood on; 2: deep water there, swum (NavMap::Sample::deep); 3: stood on, but aside,
                               // with (from bit 2 on, a bit each) the ways one does not go from there: +x, -x, +z, -z
                               // (of a 1 too: the open side of a flight of stairs, a step there as high as where it is taken).
                               // And 128: a flight of stairs goes on from it (NavMap::Sample::flight).
                               // And 64: only the next tile can tell whether one gets there (a floor or a wall's
                               // top that goes on past the edge): an end is put there last (Sample::unsure)
    // The samples whose middle is too near something, though a spot beside it is not, and which alone join
    // the ground on two sides (a doorway narrower than the samples can tell): how far from the middle that
    // spot is, metres. In the order of the samples.
    struct Aside {
        u32 sample = 0;
        float x = 0.0f, z = 0.0f;
    };
    std::vector<Aside> asides;
    u32 walkable_count = 0;
    u64 version = 0; // new each build, unique in the process
    // The coarse map (build_coarse; build_tile makes it): each sample's region
    // within its block (0: not walkable; 1 up), and the regions, block by
    // block (row by row along +z, each along +x): block b's are
    // coarse[coarse_first[b]] to coarse[coarse_first[b + 1]] (region r of it
    // the r - 1'th of them).
    struct Region {
        float x = 0.0f, z = 0.0f; // its samples' centre, metres from the tile's corner
        u16 samples = 0;
        u16 deep = 0; // of them, swum
    };
    std::vector<u8> region;
    std::vector<Region> coarse;
    std::array<u16, k_coarse_side * k_coarse_side + 1> coarse_first{};
    // The floors over and under it (floor f is floors[f - 1]; theirs are empty): NaN where a floor is not.
    std::vector<NavTile> floors;
    // The blocks (k_coarse_block samples a side, one a bit) with any of theirs in it: elsewhere a search looks at none.
    u64 floor_blocks = 0;
    // Sample (i, j)'s centre, on the ground (x, z).
    static DVec3 sample_point(world::CellCoord cell, u32 i, u32 j);
};

// The cell's tile from the terrain and the obstacles near it (those whose
// footprint reaches it, grown by agent_radius: others are skipped).
// `waters`: the bodies of water there may be over it (world::water_at: hidden ones are not there).
// `link_ends`: where links start and end (others' cells' too): a loft got to by a ladder alone is kept as a floor.
NavTile build_tile(world::CellCoord cell, const world::Terrain& terrain, std::span<const Obstacle> obstacles,
                   const NavSettings& settings, std::span<const world::Water> waters = {}, std::span<const DVec3> link_ends = {});

// The tile's coarse map from its samples (pure, any thread; `step_height` the settings').
void build_coarse(NavTile& tile, float step_height);

inline constexpr i64 k_floor_cells = i64{1} << 26;                   // cells from a floor to the next (no world has as many)
inline constexpr i64 k_floor_apart = k_floor_cells * i64{k_nav_side}; // ... and samples
inline constexpr u32 k_max_floors = 31;                              // over and under a tile's own

// The tiles there are, by cell.
class NavMap {
public:
    explicit NavMap(const NavSettings& settings = {}) : m_settings(settings) {}

    // (A tile with no coarse map, one filled by hand, gets it here. One whose
    // samples are changed after it has a coarse map: build_coarse again first.)
    void set_tile(NavTile tile);
    void remove_tile(world::CellCoord cell);
    void clear();
    const NavTile* find(world::CellCoord cell) const; // (a floor's cell: ground_of(cell).x + floor * k_floor_cells)
    usize size() const { return m_tiles.size(); }
    const std::unordered_map<world::CellCoord, NavTile, world::CellCoordHash>& tiles() const { return m_tiles; }
    const NavSettings& settings() const { return m_settings; }
    // Changes whenever a tile comes, goes or changes (or the links do).
    u64 version() const { return m_version; }

    // The links there are (all of them, in place of those before). Left out:
    // those past k_max_links, those longer than k_max_link_length (and a
    // sample's slack), whose ends are in one sample, not finite, or with the id
    // k_no_link. Returns how many are kept. The same links again change
    // nothing (no version moves, no search starts again).
    usize set_links(std::span<const Link> links);
    const std::vector<Link>& links() const { return m_links; }
    u64 links_version() const { return m_links_version; } // changes whenever they do
    bool has_links() const { return !m_links.empty(); }
    // A link's move from one sample to another.
    struct Move {
        i64 i = 0, j = 0;     // the sample it is taken from
        i64 to_i = 0, to_j = 0;
        float cost = 0.0f;    // metres over the ground and `Link::cost` (the heights' difference is added by the search)
        float extra = 0.0f;   // of it, Link::cost
        u32 id = 0;           // Link::id
        float y = 0.0f, to_y = 0.0f; // its ends' heights as given (which floor)
        // (touching only) whether the link is taken this way round, and the other.
        bool there = true, back = false;
        bool operator==(const Move&) const = default;
    };
    // The moves that leave sample (gi, gj); those that come to it; and every
    // move with an end in coarse block (bi, bj) (blocks counted from the world
    // origin: sample / k_coarse_block), as if taken from that end (`there` and
    // `back` say which ways it really goes).
    std::span<const Move> leaving(i64 gi, i64 gj) const;
    std::span<const Move> arriving(i64 gi, i64 gj) const;
    std::span<const Move> touching(i64 bi, i64 bj) const;
    // Whether any link has an end in this cell.
    bool links_in(world::CellCoord cell) const { return m_link_cells.contains(cell); }

    // Samples by whole-number coordinates from the world origin (sample
    // (gi, gj) is sample (gi - x * k_nav_side, ...) of cell (x, z)).
    struct Sample {
        bool built = false; // its tile is there
        bool walkable = false;
        float height = 0.0f;
        bool deep = false; // walkable by swimming (water wade_depth or more over the ground)
        bool aside = false; // passed beside its middle (NavTile::asides)
        bool unsure = false; // perhaps nobody gets there
        u8 shut = 0;        // then the ways one does not go from there, though there is ground (a thin wall, the side of a flight of stairs): bits, +x, -x, +z, -z
        bool flight = false; // on a flight of stairs so steep that the next sample may be more than a step up or down, tread by tread
        // What `NavTile::walkable` says of it.
        static Sample of(u8 walkable, float height) {
            const u32 w = walkable;
            return {true, w != 0, height, w == 2, (w & 3u) == 3, (w & 64u) != 0, static_cast<u8>(w >> 2 & 15u), (w & 128u) != 0};
        }
    };
    // The most one goes up or down from one sample to the next beside it.
    static float step_between(const Sample& a, const Sample& b, float step) { return a.flight && b.flight ? k_flight_steps * step : step; }
    Sample sample(i64 gi, i64 gj) const;
    // (Clamped to +-2e9 m: past any world, short of the floors.)
    static i64 sample_of(double metres) {
        const double m = metres >= -2e9 ? (metres <= 2e9 ? metres : 2e9) : -2e9; // NaN: -2e9
        return static_cast<i64>(std::floor(m / k_nav_spacing));
    }
    static world::CellCoord cell_of_sample(i64 gi, i64 gj) {
        static_assert(k_nav_side == 128);
        const auto div = [](i64 a) { return static_cast<i32>(std::clamp<i64>(a >> 7, std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max())); };
        return {div(gi), div(gj)};
    }
    // Whether one can stand at (x, z), and the height there.
    Sample at(double x, double z) const { return sample(sample_of(x), sample_of(z)); }
    // The same on the floor whose height there is nearest `y`.
    Sample at(double x, double z, double y) const { return sample(near(sample_of(x), sample_of(z), y), sample_of(z)); }

    // Which floor a sample is of (0: the tile's own), and that sample of the tile's own.
    static i64 floor_of(i64 gi) { return (gi + k_floor_apart / 2) >> k_floor_shift; }
    static i64 ground_of(i64 gi) { return gi - (floor_of(gi) << k_floor_shift); }
    static world::CellCoord ground_of(world::CellCoord cell) {
        return {static_cast<i32>(i64{cell.x} - (((i64{cell.x} + k_floor_cells / 2) >> 26) << 26)), cell.z};
    }
    // The floors over and under the tile at a sample there are (0 with none in its block, or no tile).
    u32 floors_at(i64 gi, i64 gj) const;
    bool has_floors() const { return m_floored != 0; }
    // Sample (gi, gj), a tile's own, on the floor whose height there is nearest `y`.
    i64 near(i64 gi, i64 gj, double y) const;

private:
    static constexpr int k_floor_shift = 33;
    static_assert(k_floor_apart == i64{1} << k_floor_shift);
    struct At {
        i64 i = 0, j = 0;
        bool operator==(const At&) const = default;
    };
    struct AtHash {
        usize operator()(const At& a) const noexcept {
            return std::hash<u64>{}(static_cast<u64>(a.i) * 0x9E3779B97F4A7C15ull ^ (static_cast<u64>(a.j) + 0x7F4A7C15ull));
        }
    };
    using Moves = std::unordered_map<At, std::vector<Move>, AtHash>;
    static std::span<const Move> moves_at(const Moves& in, i64 i, i64 j);
    NavSettings m_settings;
    std::unordered_map<world::CellCoord, NavTile, world::CellCoordHash> m_tiles;
    u64 m_version = 0;
    usize m_floored = 0; // tiles with floors
    std::vector<Link> m_links;
    std::vector<Move> m_link_moves; // each kept link's move, as given (what set_links compares)
    u64 m_links_version = 0;
    Moves m_leaving, m_arriving, m_touching;
    std::unordered_map<world::CellCoord, u8, world::CellCoordHash> m_link_cells;
};

enum class SearchState : u8 {
    searching, // advance more
    missing,   // waits for a tile not built (missing_tile): build it, then advance
    found,     // path() holds it
    failed,    // no way there (or no ground at either end, or too far: reason())
};
const char* to_string(SearchState state);

// Farthest from the origin (x or z, metres) a search's ends may be.
inline constexpr double k_max_nav_coordinate = 1e9;

struct SearchLimits {
    float snap_distance = 2.0f; // metres an end may be moved to stand on walkable ground
    u32 max_nodes = 1u << 20;   // samples looked at in all, before it gives up (about 0.8 km x 0.8 km of open ground)
    // Metres between the ends (as snapped, in a straight line) from which the
    // way is searched over the tiles' coarse maps first (infinity: never).
    float long_trip = 128.0f;
    // Tiles a long way's coarse search may read before it gives up as too far.
    u32 max_long_tiles = 384;
};

class PathSearch {
public:
    PathSearch(const NavMap& map, const DVec3& from, const DVec3& to, const SearchLimits& limits = {});

    // Does up to about `nodes` samples' worth of work: samples looked at
    // while searching, then the path walked back and pulled straight (a
    // found path spreads over calls too). If a tile it read was rebuilt
    // or dropped since, it starts again (at most 16 times; then it fails).
    // Returns the state after.
    SearchState advance(u32 nodes);
    SearchState state() const { return m_state; }
    world::CellCoord missing_tile() const { return m_missing; }
    const char* reason() const { return m_reason; }
    // Failed because the ground the end stands on is closed round it (as the
    // map is: a wall since taken away and not built out yet still counts).
    // Also of one found: the end asked for was, and the way goes beside it.
    bool walled_in() const { return m_walled_in; }
    // The corners from the start to the end (found): heights where one
    // stands; the first the start, the last the end (each as snapped).
    const std::vector<DVec3>& path() const { return m_path; }
    // Per corner of path(): the link (Link::id) taken to come to it from the
    // corner before, or k_no_link (walked).
    const std::vector<u32>& path_links() const { return m_path_links; }
    double length() const; // metres along it
    u32 nodes() const { return m_nodes; } // looked at so far
    u64 work() const { return m_work; }   // samples' worth of work so far (what advance's budget counts)
    u32 restarts() const { return m_restarts; } // started again after a tile it read changed
    // Searched over the coarse maps first (a long way); the regions that
    // search looked at, and the tiles its corridor crosses.
    bool long_trip() const { return m_long; }
    u32 coarse_nodes() const { return m_coarse_nodes; }
    usize corridor_tiles() const { return m_corridor.size(); }
    // The tiles it has read and goes by (a change to one starts it again:
    // whoever drops tiles keeps these while it runs).
    const std::unordered_map<world::CellCoord, u64, world::CellCoordHash>& tiles_read() const { return m_read; }

private:
    struct Node {
        float f = 0.0f;
        i64 i = 0;
        i64 j = 0;
        bool operator>(const Node& o) const { return f > o.f; }
    };
    SearchState advance_as_is(u32 nodes);
    bool snap(const DVec3& p, bool stands, i64& i, i64& j, bool& missing, u64& work);
    // Whether the tiles it has read are as they were (else start again).
    bool unchanged();
    void restart();
    // The found path made, within the budget left (false: not yet).
    bool finish(u64& looked, u64 budget);
    bool clear_line(i64 ai, i64 aj, i64 bi, i64 bj) const;
    // Whether the ground one can reach from the end closes round it, small,
    // without the start (no way there, known at once); over calls, within
    // the budget (false while m_wall_todo is left).
    bool end_walled_in(u64& looked, u64 budget);
    DVec3 point(i64 i, i64 j) const;

    const NavMap& m_map;
    DVec3 m_from{};
    DVec3 m_to{};
    SearchLimits m_limits;
    SearchState m_state = SearchState::searching;
    world::CellCoord m_missing{};
    const char* m_reason = "";
    bool m_started = false;
    bool m_sure = false;       // the ends are put only where one surely gets
    u64 m_sure_version = 0;    // the map's, then
    bool m_end_unsure = false; // one of them was not
    i64 m_si = 0, m_sj = 0, m_gi = 0, m_gj = 0;
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> m_open;
    // What the search knows of a sample, kept by tile (dense: lookups are
    // most of its time).
    struct Seen {
        float g = std::numeric_limits<float>::infinity(); // metres from the start (inf: not reached)
        u8 from = 0xFF; // the neighbour (0 to 7) it was reached from; 8: by a link (m_link_from); 0xFF: none (the start)
        u8 closed = 0;
        u8 flooded = 0; // reached by end_walled_in
        u8 floor = 0;   // `from`'s
    };
    Seen& seen(i64 i, i64 j);
    // m_map.sample, through the last tile looked at.
    NavMap::Sample at(i64 i, i64 j);
    // The same within the corridor (a long way's fine search): samples out of
    // it are built and not walkable, and their tiles are not read.
    NavMap::Sample at_in(i64 i, i64 j);
    // Where a step from `from` to the sample beside it, (i, j) of the same floor, comes to: that one, or
    // the one of another floor within a step's height. Its sample in `s`.
    i64 onto(const NavMap::Sample& from, i64 i, i64 j, NavMap::Sample& s);
    // (m_map.floors_at, through the last cell looked at.)
    u32 floors_at(i64 i, i64 j);
    world::CellCoord m_floors_cell{};
    u64 m_floors_version = ~u64{0};
    u32 m_floors_there = 0;
    u64 m_floors_blocks = 0;
    // A long way's coarse search: the regions from the start's to the end's,
    // then the corridor from them. False while there is more to do (or it
    // waits for a tile, or has failed: m_state says).
    bool coarse(u64& looked, u64 budget);
    struct CoarseAt {
        world::CellCoord cell{};
        u16 id = 0; // into the tile's coarse
        bool operator==(const CoarseAt&) const = default;
    };
    // The regions one can step to from `at` (false: a tile there is not built, m_missing);
    // `back`: those one can step from, into `at` (the look round the end). m_cextra gets,
    // per region, the metres on top a link there costs (0: walked to).
    bool coarse_neighbours(const CoarseAt& at, std::vector<CoarseAt>& out, bool back = false);
    std::vector<float> m_cextra;
    bool coarse_of(i64 i, i64 j, CoarseAt& out);
    DVec3 coarse_point(const CoarseAt& at);
    u32& coarse_slot(const CoarseAt& at); // into m_cnodes, plus one (0: not reached)
    void make_corridor(u32 end);
    struct CoarseNode {
        CoarseAt at;
        u32 from = ~0u; // into m_cnodes
        float g = 0.0f;
        u8 closed = 0;
    };
    struct CoarseOpen {
        float f = 0.0f;
        u32 node = 0;
        bool operator>(const CoarseOpen& o) const { return f > o.f; }
    };
    enum class CoarsePhase : u8 { none, walled, search, done };
    CoarsePhase m_coarse = CoarsePhase::none;
    bool m_long = false;
    bool m_no_long = false; // its corridor had no way: searched as a short one
    std::vector<CoarseNode> m_cnodes;
    std::unordered_map<world::CellCoord, std::vector<u32>, world::CellCoordHash> m_cslots;
    usize m_cground = 0; // of those the tiles, not their floors
    std::priority_queue<CoarseOpen, std::vector<CoarseOpen>, std::greater<CoarseOpen>> m_copen;
    std::vector<CoarseAt> m_cflood; // the end's regions still to look round (is it walled in?)
    std::vector<CoarseAt> m_cscratch;
    CoarseAt m_cstart{}, m_cgoal{};
    u32 m_coarse_nodes = 0;
    // The corridor: per tile, each of its regions in it or not.
    std::unordered_map<world::CellCoord, std::vector<u8>, world::CellCoordHash> m_corridor;
    world::CellCoord m_in_cell{};
    const std::vector<u8>* m_in = nullptr; // m_corridor's of m_in_cell
    bool m_in_known = false;
    const NavTile* m_tile = nullptr;
    bool m_no_floor = false; // m_tile_cell is a floor's that its tile has not
    world::CellCoord m_tile_cell{};
    u64 m_tile_version = ~u64{0}; // the map's, when m_tile was found
    // (Per tile, a table of its coarse blocks' samples, each made when first
    // reached: a way along a corridor across a hundred tiles keeps a few
    // megabytes, not a hundred tiles' worth.)
    std::unordered_map<world::CellCoord, u32, world::CellCoordHash> m_block_of; // cell -> into m_tables
    std::vector<std::array<u32, k_coarse_side * k_coarse_side>> m_tables;      // per coarse block: its block's number (~0: none yet)
    static constexpr u32 k_chunk = 32; // blocks (k_coarse_block x k_coarse_block samples each) a chunk
    std::vector<std::unique_ptr<Seen[]>> m_chunks;
    u32 m_block_count = 0;
    // Each tile read, its version as read (tiles not there are not kept:
    // their coming is what a missing search waits for).
    std::unordered_map<world::CellCoord, u64, world::CellCoordHash> m_read;
    u64 m_checked_version = 0; // the map's, when the tiles read were last found unchanged
    world::CellCoord m_last_cell{};
    u32 m_last_block = ~0u;
    u32 m_nodes = 0;
    u64 m_work = 0;
    u32 m_restarts = 0;
    u32 m_link_restarts = 0; // of them, for the links changing (not counted against the most it may start again)
    // Making the path once the end is reached: walking back, then pulling straight.
    enum class Phase : u8 { search, walk, pull };
    Phase m_phase = Phase::search;
    std::vector<std::pair<i64, i64>> m_cells;
    i64 m_wi = 0, m_wj = 0;
    usize m_anchor = 0, m_best = 0, m_k = 0;
    std::vector<std::pair<i64, i64>> m_wall_todo; // end_walled_in's samples to look round
    usize m_wall_count = 0; // and reached
    bool m_flooded = false;  // end_walled_in begun (once a search)
    bool m_walled_in = false;
    bool m_far_tried = false; // the lookahead's farthest sample looked at straight from this anchor
    std::vector<DVec3> m_path;
    std::vector<u32> m_path_links;
    // Links: a sample reached by one, and from where (Seen::from 8).
    struct LinkFrom {
        i64 i = 0, j = 0;
        u32 id = 0;
    };
    std::unordered_map<u64, LinkFrom> m_link_from; // by the sample's Seen (its address: blocks never move)
    std::vector<u32> m_cell_links; // per m_cells: the link it was reached by, or k_no_link
    std::vector<u32> m_stops;      // per m_cells: the next one after it reached by a link (or their count)
    u64 m_links_version = 0;       // the map's, when it started
    world::CellCoord m_links_cell{};
    bool m_links_here = false, m_links_known = false; // whether m_links_cell has link ends
    bool links_at(i64 i, i64 j);
};

} // namespace giant::nav
