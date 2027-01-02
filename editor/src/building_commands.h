// Building sets' commands and what they place (building_commands.cpp).
#pragma once

#include "bent_mesh.h"
#include "editor_commands.h"
#include "grid_snap.h"
#include "mesh_library.h"
#include "roof_shape.h"

#include "giant/world/building_set.h"

#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <span>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::editor {

// How a file's picture lies on its face: u = a p + b q + c, v = d p + e q + f, p and q metres along the face
// as the piece is fitted in its set (a wall's: along it and up; a roof's: along x and z).
struct PictureMap {
    double a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
};

// All of a scene's building sets together get so much memory for the ways their files are cut to break past each
// one's first (WaysPlan); what one way of a file of so many triangles takes (measured: 1.2 MB for a box, 4.5 for
// a wall of 5,000 triangles, 25 for one of 51,000).
inline constexpr double k_most_ways_mb = 256.0;
inline double way_megabytes(u32 triangles) { return 1.5 + 0.0005 * triangles; }
class WaysPlan;

// Building sets' work while their files are read in the background (EditorState::building_loads).
struct BuildingLoads {
    // A command that waits for its files: run again (`background`) once they are there, one after another.
    struct Ask {
        std::string command;
        ai::Json args;
        u64 scene = 0;                    // the scene it is for (EditorState::scene_generation)
        std::chrono::steady_clock::time_point asked = std::chrono::steady_clock::now();
        u64 undo_step = 0;                // the last undo step when it was asked (CommandRegistry::undo_step)
        std::vector<std::string> waiting; // the meshes it said it waits for (MeshLibrary::is_loading)
        usize next = 0;                   // the first of them not known to be there
        u32 rounds = 0;
        std::function<void(const ai::CommandResult&)> then; // told how it went
        u64 merge_group = 0;              // joins the undo step of the drag it is from (ExecuteOptions)
    };
    std::vector<Ask> asks;
    bool dropping = false; // while a `then` is told that its ask was given up (undone, another scene), not refused
    // A file's picture map (a made gable takes its wall's), read on a thread of its own: by file and role.
    struct Picture {
        u64 serial = 0; // of the mesh it was read for
        std::future<std::optional<PictureMap>> reading;
        std::optional<PictureMap> map;
    };
    std::map<std::pair<std::string, world::BuildingRole>, Picture> pictures;
    // The set being made ready for the Build tool, and how far.
    world::BuildingSet warm;
    u64 warm_scene = 0;
    std::vector<std::string> warm_files;
    usize warm_next = 0; // the first of them not cut yet
    usize warm_first = 0; // so many are their role's first file: cut in all their ways at once
    usize warm_ways = 0; // the first not cut in its other ways (once all are cut)
    std::shared_ptr<WaysPlan> warm_plan;
    std::unordered_map<std::string, double> warm_made; // files cut in other ways ahead and what those take, whatever the set; all told:
    double warm_mb = 0.0;
};

// Runs a building command with `background`: at once when its files are there and nothing asked before it
// waits, else once they are, on a later frame (building_frame), in the order asked. Its result, or one with
// `loading` true; `then` is told the last word either way.
ai::CommandResult build_when_ready(ai::CommandRegistry& registry, EditorState& state, const std::string& command, ai::Json args,
                                   std::function<void(const ai::CommandResult&)> then = {}, u64 merge_group = 0);
// The same, never before the next frame: for a card drawn from what it would change.
void build_next_frame(ai::CommandRegistry& registry, EditorState& state, const std::string& command, ai::Json args);
// The last wall, room or building asked for that waits for its files is not built after all; false when none waits.
bool drop_waiting_build(EditorState& state);
// "undo" while the last thing done waits for its files: that is dropped (its command returned), nothing undone.
// Not one asked for before `since` (another edit waits since then).
std::optional<std::string> undo_waiting_build(ai::CommandRegistry& registry, EditorState& state, std::chrono::steady_clock::time_point since = {});
// Whether anything waits that "undo" may drop, with nothing done yet to take back too.
bool undo_can_drop(const EditorState& state);
// Each frame but in play, after MeshLibrary::poll: runs what waited and is ready, and with the Build tool in
// hand reads and cuts its set's files ahead, so that the first building stands at once.
void building_frame(ai::CommandRegistry& registry, EditorState& state);

// How a building piece's mesh file is cut to break, by what it is made of and its size (cut_building_piece); `way`
// over 0: another way of as many pieces, for placements side by side not to break alike (Kit::other_cuts).
MeshLibrary::CutAsk building_piece_cut(const MeshLibrary::Mesh& whole, u32 way = 0);
// A mesh on its way in the background (MeshLibrary::load_later), as commands with `background` list it.
ai::Json loading_json(const std::string& path, const MeshLibrary::Loading& l);

// How a mesh piece of `role` whose own box is `lo`..`hi` sits in its kit: a wall's kind (wall,
// window, door, half_wall, gable, trim, roof_edge, roof_ridge) turned to run along x if it was made
// along z, then from the origin along x, its bottom on it, its thickness centred; a floor or
// ceiling or roof from the origin along x and z, its top at it; a corner, inner_corner or pillar centred
// on it, standing on it; anything else standing on it from its low corner.
world::Transform fit_building_piece(world::BuildingRole role, const Vec3& lo, const Vec3& hi);

// The grey-box set's kits ("<set>: <role>"), breakable, of blocks about a metre each. Its stairs: two
// flights and a half landing in one module, or (`straight_stairs`, as sets made before landings) one flight.
// `hip_thickness`: its hip triangle's own (0: `thickness`; at least a centimetre).
std::vector<std::pair<world::BuildingRole, world::Kit>> grey_box_kits(const std::string& set, double width, double height,
                                                                      double thickness, bool straight_stairs = false,
                                                                      double hip_thickness = 0.0);

// One piece to put down: its role at a place, turned `yaw` degrees about up (then `pitch` about its
// own x: a roof's slope, its +z going down), stretched along its run (x) by `stretch` (a wall cut to
// fill a gap) and by `stretch_y` and `stretch_z` along its own y and z, as one variant or picked.
struct PiecePlace {
    world::BuildingRole role = world::BuildingRole::wall;
    DVec3 at{};
    float yaw = 0.0f;
    float stretch = 1.0f;
    std::optional<usize> variant;
    float pitch = 0.0f;
    float stretch_y = 1.0f;
    float stretch_z = 1.0f;
    // A whole wall of plan_walls: its side (from points[side]) and its place along it, counted from 0
    // (k_no_side: anything else).
    u32 side = k_no_side;
    u32 along = 0;
    static constexpr u32 k_no_side = ~u32{0};
    // Its turn whole, instead of yaw and pitch (a hip's triangles, turned in the slope's plane).
    std::optional<Quat> turn = std::nullopt;
    // A hip's triangle at its row's far end: a made one's picture is turned to lie as the slabs' there (the
    // triangle itself is the near end's, a quarter turn round).
    bool far_end = false;
    // A floor's or flat roof's tile cut slanting: a right triangle, its right angle at `at`, `stretch` modules along its x and
    // `stretch_z` along its z. In the tiles' frame: where its corner lies, metres, and which way its x runs (the picture's place).
    struct Sawn {
        double u = 0.0, v = 0.0, x = 1.0, z = 0.0;
    };
    std::optional<Sawn> sawn = std::nullopt;
    // A cut tile's start within the module, millimetres along its x and z: its picture carries on from there.
    i32 from_x = 0, from_z = 0;
    // Part of a gable or hip roof or its gables, over the walls' top.
    bool on_roof = false;
    // A section of a roof's separate tiles (role roof_tile), its frame as a roof slab's.
    std::optional<LaidTiles> laid = std::nullopt;
};

// A tile a gable or hip roof is covered with, metres: how wide its place is, how far apart the rows are, how far it reaches
// up under the row above, how thick it is. plan_building lays it on its slabs in sections of about a module, rows from
// the ridge down spread so that whole ones end at the eave, and along the ridge and the hips where the set has no piece for them.
struct RoofTile {
    double cover = 0.3, exposure = 0.32, lap = 0.1, thick = 0.022;
    usize triangles = 12;
    bool of_file = false; // it is laid in its own proportions: wider, it is thicker too
    // How thick it is, laid `wide` metres wide.
    double thick_at(double wide) const { return of_file ? thick * wide / cover : thick; }
};

// Walls along `points` (a line through them; `closed`: back to the first), each stretch from one
// point to the next filled with the set's wall pieces end to end from its start, a leftover a
// half_wall when it is about half the module, else a wall cut to it (stretched along its run);
// `corners`: a corner piece (else a pillar, if the set has one) on every point the line turns at or
// ends on. Each stretch's walls
// stand at its first point's height. `cut` (if given) counts the walls cut to fit.
std::vector<PiecePlace> plan_walls(const world::BuildingSet& set, std::span<const DVec3> points, bool closed, bool corners,
                                   usize* cut = nullptr);

// Floor pieces (or `role`: ceiling) filling the outline `points` (closed, at the first point's
// height plus `rise`), laid on a grid of the module from the first point along the first side with a
// length: each tile whose middle is inside.
// Row by row, so the work is the rows times the sides plus the tiles; at most `most` tiles (`over` set
// when there would be more).
std::vector<PiecePlace> plan_floor(const world::BuildingSet& set, std::span<const DVec3> points,
                                   world::BuildingRole role = world::BuildingRole::floor, double rise = 0.0,
                                   usize most = 20000, bool* over = nullptr);

// Turns whole walls (plan_walls') of one storey into the set's windows and a door, by rule (as Unreal's
// modular building tools and Bethesda's kits lay a facade out): on each side, from the middle piece out,
// every `window_every`th wall a window (0: none), keeping a side's end pieces solid when it has three or
// more; with `door`, the middle wall of the longest side (the first of equal ones) a door. Roles the set
// lacks are left walls. Cut walls, half walls and posts are kept.
void add_openings(const world::BuildingSet& set, std::span<PiecePlace> storey, usize window_every, bool door);

// Which building set, role and variant (its number among the set's pieces of that role) a placed thing is,
// and the cut after it (`by`, 1 1 1: none), read back from its kit; none for a thing not from a set.
// The mesh tiles are made from for a set that has no tile of its own but may have them (a grey box).
std::string made_tile_mesh(const RoofTile& tile);
struct PlacedPiece {
    const world::BuildingSet* set = nullptr;
    world::BuildingRole role = world::BuildingRole::wall;
    usize variant = 0;
    Vec3 by{1.0f, 1.0f, 1.0f};
    bool far_end = false; // a hip's triangle cut for its row's far end (PiecePlace::far_end)
    i32 from_x = 0, from_z = 0; // PiecePlace's
};
// Whether a gable or hip roof fits the outline: four sides at right angles.
bool gable_fits(std::span<const DVec3> points);
// The set's pieces of a role, listed once (for many lookups in one step).
class PieceLookup {
public:
    const std::vector<const world::BuildingPiece*>& pieces_for(const world::BuildingSet& set, world::BuildingRole role);

private:
    std::map<std::pair<const world::BuildingSet*, world::BuildingRole>, std::vector<const world::BuildingPiece*>> m_pieces;
};
std::optional<PlacedPiece> building_piece_of(const world::Scene& scene, const world::Entity& e, PieceLookup* lookup = nullptr);

// Whether `set` is a grey-box set (make_grey_box_set): every piece its own kit "<set>: <role>", cut to the
// set's module (so a new module is make_grey_box_set again, not set_building_set).
bool is_grey_box_set(const world::BuildingSet& set);
// The name a set made from the mesh files in `folder` takes: the folder's own name, or when a set of that
// name came from another folder, the first free "<name> 2", "<name> 3"... `replace` (if given) says whether
// the name is that folder's own set already (make_building_set's replace).
std::string building_set_name_for(const std::vector<world::BuildingSet>& sets, const std::string& folder, bool* replace);
// The same, beside the scene's sets those whose files are still being read.
std::string building_set_name_for(const EditorState& state, const std::string& folder, bool* replace);

// How a building is topped (build_building): `automatic` a gable roof on a four-sided outline with
// right angles, else flat.
enum class RoofKind : u8 { automatic, none, flat, gable, hip };

// A building on the closed outline `points`: `storeys` of walls (as plan_walls), a floor on each
// (`floors`), and its roof: flat (the set's roof pieces, else its floors, at the top) or gable (a
// rectangle's two slopes at `pitch` degrees from its long middle line, a ridge piece along it if
// the set has one, and its two short ends closed by the set's gable pieces or, without, by rows of
// wall cut to a stepped triangle). At most `most` pieces: `problem` says what is wrong instead.
struct BuildingPlan {
    std::vector<PiecePlace> places;
    usize cut = 0;
    RoofKind roof = RoofKind::none; // what it got
    bool no_room_for_edges = false; // built without what runs along its roof: with it there were too many pieces
    bool no_room_for_tiles = false; // or without its separate tiles
    bool no_stair_side = false;     // stairs with a landing left out: no floor beside any tile to step from
    std::string problem;
    RoofFrame frame;     // where a gable or hip roof lies (none: !there())
    usize roof_from = 0; // the first of its places that is the roof's
};
// A piece of the set's that runs along a roof's eaves (its trim, fascia or gutter), as its kit has it.
struct RoofEdgePiece {
    usize variant = 0;     // its number among the set's roof_edge pieces
    DVec3 lo{}, hi{};      // its box in the kit's frame, x along it
    bool turned = false;   // its outer side is the kit's -z: laid turned round
    bool gutter = false;   // by its name: it runs level, never up a gable
};
// Where on a roof they run: along its eaves, or up a gable's slanting ends and round a flat roof.
enum class RoofEdgeOn : u8 { eaves, slopes };
// The set's roof_edge pieces that can run along an eave: longer than twice their height and depth and a
// quarter of the module to four long, at most a quarter of a storey high and a third of a module deep, alike:
// of those not named an end or a corner, the one nearest the module long and its like (a twentieth in length,
// a quarter in height and depth). `why`, if given, says why no piece is left. A file's outer side is the one its body lies on from its own origin
// (its origin at its back); one made round its origin has it at +z, as a roof piece's low edge. `read`: import
// files not in memory yet. `on` the eaves a gutter comes before any other, on slopes none is given.
std::vector<RoofEdgePiece> roof_edge_pieces(const EditorState& state, const world::BuildingSet& set, bool read, std::string* why = nullptr,
                                            RoofEdgeOn on = RoofEdgeOn::eaves);

// `gable_height`: the set's gable piece's own height (0: unknown, not raised).
inline constexpr float k_default_roof_pitch = 35.0f;
inline constexpr float k_default_roof_overhang = 0.4f; // metres past the walls (build_building's)
// `window_every` and `door`: add_openings on each storey (the door on the ground storey only). `stairs`
// (with floors, two storeys or more, and a set with stairs): a flight on each storey but the top one in a
// well on the floor tile farthest from the door (else from the first point), the tile left open on every
// storey over the ground; flights switch back, rising along the tile's x on even storeys and back on odd
// ones from its far corner. `landings`: the set's stairs turn back at a half landing within their module
// (stairs_have_landings), so each stands as the one under it, by a side that has floor. `roof_thickness`: the
// roof files' own (0: the set's thickness), which a made gable's top is kept inside. `overhang`: metres a
// gable or hip roof reaches past the walls at its eaves and a gable's ends (at most half a module; less at
// a steep roof's eaves). `edges`: the pieces run along a gable or hip roof's eaves (roof_edge_pieces; none: bare),
// hung on the slabs' low ends, the tops level, or on the walls' faces where the roof ends over them. `slopes`: those
// run up a gable's slanting ends, flush with its slabs' top, the eaves' run on past them, and round a flat roof on the
// walls' faces (without, `edges` go round it), whatever the outline; with `overhang` 0 (houses wall to wall) neither.
// With them too many pieces, it is planned without (no_room_for_edges).
BuildingPlan plan_building(const world::BuildingSet& set, std::span<const DVec3> points, usize storeys, bool floors, RoofKind roof,
                           float pitch, usize most, double gable_height = 0.0, usize window_every = 0, bool door = false,
                           bool stairs = false, bool landings = false, double roof_thickness = 0.0,
                           double overhang = 0.0, std::span<const RoofEdgePiece> edges = {}, std::span<const RoofEdgePiece> slopes = {},
                           const RoofTile* tile = nullptr);
// Whether the set's stairs are a grey box's two flights and a half landing in one module (made since
// landings were; a set saved before has one straight flight): they come back to the side they left, so
// `landings` stands every storey's alike instead of switching back.
bool stairs_have_landings(const world::Scene& scene, const world::BuildingSet& set);

// The build tool's next point for the pointer over `ground`: on the module grid `step` (x and z;
// `free`: where it is), or with `angled` from the last point at a whole eighth of a turn and whole
// modules long; at the first point's height once there is one; with three points or more and
// `closable`, the first point itself when within half a module of it (`closing` set).
DVec3 build_point(const DVec3& ground, double step, bool free, std::span<const DVec3> points, bool closable, bool* closing,
                  bool angled = false);

// A building planned and its pieces made, nothing of it in the scene yet (add_building, set_building): `args` as
// build_building's. `arrange` may change, drop and set the variants of its places before their kits are made. What it
// answers: a failure, one that waits for files (`loading`, with `background`), or the roof it got and the notes
// build_building gives.
struct PreparedBuilding {
    std::vector<world::Entity> pieces; // one for each place, in order
    std::vector<PiecePlace> places;    // and where it was planned
    RoofFrame frame;                   // its gable or hip roof
    std::vector<world::Kit> kits;      // made for them, to go into the scene with them
};
ai::CommandResult prepare_building(EditorState& state, const ai::Json& args,
                                   const std::function<void(const world::BuildingSet&, std::vector<PiecePlace>&)>& arrange, PreparedBuilding& out);
// Only where such a building's gable or hip roof would lie (none: !there()), no file read.
RoofFrame plan_roof_frame(const EditorState& state, const std::string& set, std::span<const DVec3> points, usize storeys, const std::string& roof, float pitch,
                          double overhang);
// The variant (its number among the set's pieces of `role`) a place numbered `key` gets with `seed`, by weight.
usize seeded_variant(const world::BuildingSet& set, world::BuildingRole role, u64 key, u32 seed);

} // namespace giant::editor
