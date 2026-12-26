// Placing things exactly (grid_snap.h): the world grid, pieces that click
// flush, entity boxes, the move handles' snapped place, snap_to_grid and
// set_viewport_tool's grid settings, drops on the grid.
#include "../src/editor_commands.h"
#include "../src/grid_snap.h"
#include "../src/mesh_library.h"
#include "../src/viewport_pick.h"
#include "../src/asset_index.h"

#include "giant_test.h"

#include <chrono>
#include <cstdio>
#include <cmath>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

Json at(double x, double y, double z) { return Json::array({x, y, z}); }

bool near(const DVec3& a, const DVec3& b, double within = 1e-6) {
    return std::fabs(a.x - b.x) < within && std::fabs(a.y - b.y) < within && std::fabs(a.z - b.z) < within;
}

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_viewport_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId make(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.value["id"].get<world::EntityId>();
    }
    const world::Entity& entity(world::EntityId id) const { return *state.scene.find(id); }
};

} // namespace

GIANT_TEST("grid snap: steps and anchors put a piece's origin or its box's low face on the world grid") {
    GIANT_CHECK_NEAR(to_step(1.26, 0.5), 1.5, 1e-12);
    GIANT_CHECK_NEAR(to_step(-1.26, 0.5), -1.5, 1e-12);
    GIANT_CHECK_NEAR(to_step(3.3, 0.0), 3.3, 1e-12); // no step: as it is
    // A 2.5 m wall with its origin in its middle at x 0.3: its middle on the grid would leave its ends off it.
    const DVec3 pivot{0.3, 0.0, 0.0};
    const WorldBox wall{{-0.95, 0.0, -0.1}, {1.55, 3.0, 0.1}};
    const DVec3 by_pivot = grid_offset(pivot, wall, 0.5, GridAnchor::pivot);
    GIANT_CHECK_NEAR(by_pivot.x, 0.2, 1e-9);
    const DVec3 automatic = grid_offset(pivot, wall, 0.5, GridAnchor::automatic);
    GIANT_CHECK_NEAR(wall.lo.x + automatic.x, -1.0, 1e-9); // its low end on the grid
    GIANT_CHECK_NEAR(automatic.y, 0.0, 1e-9);              // its origin on its bottom face: the origin
    // A piece made with its origin on a corner: automatic keeps to the origin, as its maker meant.
    const DVec3 corner_pivot{4.1, 0.0, 0.0};
    const WorldBox piece{{4.1, 0.0, 0.0}, {8.12, 3.0, 0.2}}; // (its trim overhangs 2 cm at the far end)
    GIANT_CHECK_NEAR(grid_offset(corner_pivot, piece, 0.5, GridAnchor::automatic).x, -0.1, 1e-9);
    GIANT_CHECK_NEAR(grid_offset(corner_pivot, piece, 0.5, GridAnchor::corner).x, -0.1, 1e-9);
    // Only the axes asked for.
    const DVec3 x_only = grid_offset({0.3, 0.3, 0.3}, std::nullopt, 0.5, GridAnchor::automatic, {true, false, false});
    GIANT_CHECK(x_only.x != 0.0 && x_only.y == 0.0 && x_only.z == 0.0);
    GIANT_CHECK(grid_anchor_from_string("corner") == GridAnchor::corner && !grid_anchor_from_string("middle"));
    GIANT_CHECK(std::string(to_string(GridAnchor::automatic)) == "automatic");
}

GIANT_TEST("grid snap: a box brought near another clicks flush with its faces, only within reach") {
    const WorldBox standing{{0.0, 0.0, 0.0}, {4.0, 3.0, 0.2}};
    const WorldBox others[1] = {standing};
    // Beside it, 7 cm apart and 4 cm off in height: its end meets the other's, its bottom the other's.
    const WorldBox brought{{4.07, 0.04, 0.0}, {8.07, 3.04, 0.2}};
    PieceSnap s = snap_to_pieces(brought, others, 0.25);
    GIANT_CHECK(s.snapped[0] && s.snapped[1]);
    GIANT_CHECK_NEAR(brought.lo.x + s.offset.x, 4.0, 1e-12);
    GIANT_CHECK_NEAR(brought.lo.y + s.offset.y, 0.0, 1e-12);
    GIANT_CHECK_NEAR(s.offset.z, 0.0, 1e-12);
    // Farther than the reach: left alone.
    s = snap_to_pieces(moved(brought, {0.5, 0.0, 0.0}), others, 0.25);
    GIANT_CHECK(!s.snapped[0] && !s.snapped[1] && !s.snapped[2] && s.offset == DVec3{});
    // Near on one axis but far on another (a wall 5 m up): not a neighbour.
    s = snap_to_pieces(moved(brought, {0.0, 5.0, 0.0}), others, 0.25);
    GIANT_CHECK(!s.snapped[0]);
    // Only the axes the drag moves.
    s = snap_to_pieces(brought, others, 0.25, {true, false, false});
    GIANT_CHECK(s.snapped[0] && !s.snapped[1] && s.offset.y == 0.0);
    // None at all with no reach.
    GIANT_CHECK(!snap_to_pieces(brought, others, 0.0).snapped[0]);
}

GIANT_TEST("grid snap: the nearest of several faces wins") {
    const WorldBox brought{{4.07, 0.0, 0.0}, {8.07, 3.0, 0.2}};
    const WorldBox two[2] = {{{0.0, 0.0, 0.0}, {4.0, 3.0, 0.2}}, {{4.1, 0.0, 0.0}, {5.0, 1.0, 1.0}}};
    const PieceSnap s = snap_to_pieces(brought, two, 0.25);
    GIANT_CHECK_NEAR(brought.lo.x + s.offset.x, 4.1, 1e-12); // 3 cm to 4.1 beats 7 cm to 4.0
}

GIANT_TEST("grid snap: a turned box's world box is exact at quarter turns") {
    const Quat yaw90 = quat_from_euler({0.0f, 90.0f, 0.0f});
    const WorldBox b = world_box({10.0, 0.0, 10.0}, yaw90, {4.0f, 3.0f, 0.2f}, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    GIANT_CHECK(near(b.lo, {9.9, -1.5, 8.0}, 1e-6) && near(b.hi, {10.1, 1.5, 12.0}, 1e-6));
    // Far from the origin the box keeps its millimetres (doubles).
    const WorldBox far = world_box({12345.25, 0.0, -9876.5}, yaw90, {4.0f, 3.0f, 0.2f}, {0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
    GIANT_CHECK_NEAR(far.lo.x, 12345.25, 1e-6);
    GIANT_CHECK_NEAR(far.lo.z, -9876.5 - 4.0, 1e-6);
}

GIANT_TEST("grid snap: entity boxes for shapes and kits, none for what does not line up") {
    Fixture f;
    const world::EntityId cube = f.make({{"shape", "cube"}, {"position", at(1, 2, 3)}, {"scale", at(2, 4, 6)}});
    std::optional<WorldBox> b = entity_box(f.state.scene, &f.meshes, f.entity(cube));
    GIANT_CHECK(b && near(b->lo, {0, 0, 0}) && near(b->hi, {2, 4, 6}));
    const world::EntityId plane = f.make({{"shape", "plane"}, {"position", at(0, 1, 0)}, {"scale", at(4, 1, 4)}});
    b = entity_box(f.state.scene, &f.meshes, f.entity(plane));
    GIANT_CHECK(b && b->lo.y == 1.0 && b->hi.y == 1.0 && near(b->hi, {2, 1, 2}));
    const world::EntityId decal = f.make({{"shape", "decal"}, {"position", at(0, 0, 0)}});
    GIANT_CHECK(!entity_box(f.state.scene, &f.meshes, f.entity(decal)));
    world::Entity unloaded;
    unloaded.shape = world::Shape::mesh;
    unloaded.mesh = "not_loaded.glb";
    const world::EntityId mesh = f.state.scene.add(std::move(unloaded));
    GIANT_CHECK(!entity_box(f.state.scene, &f.meshes, f.entity(mesh))); // not loaded: nothing to line up

    // A kit of two cubes 3 m apart, placed turned a quarter: the box round both pieces.
    const world::EntityId a = f.make({{"shape", "cube"}, {"position", at(0, 0.5, 0)}});
    const world::EntityId c = f.make({{"shape", "cube"}, {"position", at(3, 0.5, 0)}});
    GIANT_CHECK(f.run("create_kit", {{"name", "pair"}, {"from_entities", {a, c}}}).ok);
    const world::EntityId kit = f.make({{"shape", "kit"}, {"kit", "pair"}, {"position", at(10, 0, 10)}, {"rotation", {{"yaw", 90.0}}}});
    b = entity_box(f.state.scene, &f.meshes, f.entity(kit));
    GIANT_CHECK(b.has_value());
    GIANT_CHECK_NEAR(b->hi.z - b->lo.z, 4.0, 1e-5); // 3 m apart plus half a metre each side, now along z
    GIANT_CHECK_NEAR(b->hi.x - b->lo.x, 1.0, 1e-5);
    GIANT_CHECK_NEAR(b->hi.y - b->lo.y, 1.0, 1e-5);
}

GIANT_TEST("grid snap: a dragged piece lands on the grid on the moved axes and flush with its neighbour") {
    Fixture f;
    ViewportTool tool;
    tool.snap = true;
    // A wall 4 m long standing on the grid, and one dragged in beside it, off the grid in height (moved only along x).
    const world::EntityId standing = f.make({{"shape", "cube"}, {"position", at(2, 1.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    const world::EntityId moving = f.make({{"shape", "cube"}, {"position", at(20, 1.53, 0.1)}, {"scale", at(4, 3, 0.2)}});
    const world::Entity& e = f.entity(moving);
    const std::optional<WorldBox> box = entity_box(f.state.scene, &f.meshes, e);
    const world::EntityId skip[1] = {moving};
    const SnapNeighbours n = snap_neighbours(f.state.scene, &f.meshes, moved(*box, {-13.9, 0, 0}), k_snap_gather_radius, skip);
    GIANT_CHECK(n.size() == 1);
    const DVec3 from = e.transform.position;
    // To x 6.1: the grid (0.5) puts its low end at 4.0 (x 6.0), flush with the standing wall's end; y is not moved.
    DVec3 p = snapped_position(tool, box, from, {6.1, 1.53, 0.1}, {true, false, false}, &n);
    GIANT_CHECK(near(p, {6.0, 1.53, 0.1}));
    // A finer grid (0.1) with the neighbour: 6.13 -> 6.1 on the grid, then 10 cm to meet the wall's end.
    tool.snap_position = 0.1f;
    p = snapped_position(tool, box, from, {6.13, 1.53, 0.1}, {true, false, false}, &n);
    GIANT_CHECK(near(p, {6.0, 1.53, 0.1}));
    // snap_pieces off: only the grid.
    tool.snap_pieces = false;
    p = snapped_position(tool, box, from, {6.13, 1.53, 0.1}, {true, false, false}, &n);
    GIANT_CHECK(near(p, {6.1, 1.53, 0.1}));
    (void)standing;
}

GIANT_TEST("grid snap: an arrow drag moves one axis though the handles work in floats") {
    // The handles get a matrix relative to the camera in floats and give one back: the axes not dragged come
    // back a hair off the start (~1e-6 m here), which must not count as moved (they would be snapped too).
    const DVec3 camera{3.7, 2.9, 14.2};
    world::Transform start;
    start.position = {20.0, 1.53, 0.1};
    Mat4 m = handle_matrix(start, camera);
    m.m[12] += 1.03f; // the x arrow, 1.03 m
    const world::Transform t = transform_from_handle(m, camera);
    const std::array<bool, 3> axes = moved_axes(start.position, t.position);
    GIANT_CHECK(axes[0] && !axes[1] && !axes[2]);
    // Far from the origin, the camera far off: still one axis.
    start.position = {48213.37, 101.53, -7310.1};
    m = handle_matrix(start, {48100.0, 140.0, -7000.0});
    m.m[14] -= 0.5f;
    const std::array<bool, 3> far_axes = moved_axes(start.position, transform_from_handle(m, {48100.0, 140.0, -7000.0}).position);
    GIANT_CHECK(!far_axes[0] && !far_axes[1] && far_axes[2]);
}

GIANT_TEST("grid snap: turns of upright things land on whole steps, pitched ones keep theirs") {
    GIANT_CHECK_NEAR(euler_from_quat(snapped_yaw(quat_from_euler({0.0f, 93.0f, 0.0f}), 15.0f)).yaw, 90.0f, 1e-3f);
    GIANT_CHECK_NEAR(euler_from_quat(snapped_yaw(quat_from_euler({0.0f, -172.0f, 0.0f}), 15.0f)).yaw, -165.0f, 1e-3f);
    // A roof pitched 37 degrees at yaw 32: left as it is (rounding pitch and roll would turn it unasked).
    const Quat roof = quat_from_euler({37.0f, 32.0f, 0.0f});
    const Quat kept = snapped_yaw(roof, 15.0f);
    GIANT_CHECK_NEAR(euler_from_quat(kept).pitch, 37.0f, 1e-3f);
    GIANT_CHECK_NEAR(euler_from_quat(kept).yaw, 32.0f, 1e-3f);
}

GIANT_TEST("grid snap: neighbours are found by their cells, each once, and gathering passes over what does not line up") {
    SnapNeighbours n(8.0);
    n.add({{0, 0, 0}, {4, 3, 0.2}});
    n.add({{100, 0, 0}, {104, 3, 0.2}});
    n.add({{-500, -1, -500}, {500, 0, 500}}); // a huge floor: over too many cells, tried by every query
    std::vector<WorldBox> out;
    n.near({{4.1, 0, 0}, {8.1, 3, 0.2}}, 0.25, out);
    GIANT_CHECK(out.size() == 2); // the wall beside it and the floor, not the far wall
    n.near({{4.1, 0, 0}, {8.1, 3, 0.2}}, 0.05, out);
    GIANT_CHECK(out.size() == 1); // only the floor it stands on (0 apart)
    n.near({{20, 50, 20}, {24, 53, 20.2}}, 0.25, out);
    GIANT_CHECK(out.empty());

    Fixture f;
    const world::EntityId wall = f.make({{"shape", "cube"}, {"position", at(2, 1.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    const world::EntityId hidden = f.make({{"shape", "cube"}, {"position", at(6, 1.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    GIANT_CHECK(f.run("set_entity", {{"id", hidden}, {"visible", false}}).ok);
    f.make({{"shape", "decal"}, {"position", at(1, 1, 0.2)}});
    const world::EntityId skipped = f.make({{"shape", "cube"}, {"position", at(2, 4.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    f.make({{"shape", "cube"}, {"position", at(200, 1.5, 0.1)}}); // too far
    const world::EntityId skip[1] = {skipped};
    const SnapNeighbours g = snap_neighbours(f.state.scene, &f.meshes, *entity_box(f.state.scene, &f.meshes, f.entity(wall)), 16.0, skip);
    GIANT_CHECK(g.size() == 1); // the wall itself (not skipped here); not hidden, decal, skipped or far ones
    GIANT_CHECK(g.covers({{0, 0, 0}, {4, 3, 0.2}}) && !g.covers({{40, 0, 0}, {44, 3, 0.2}}));
}

GIANT_TEST("grid snap: a 0.1 m grid far from the origin stays on round numbers") {
    GIANT_CHECK(grid_step(0.1f) == 0.1 && grid_step(0.3f) == 0.3 && grid_step(0.5f) == 0.5);
    ViewportTool tool;
    tool.snap_position = 0.1f;
    tool.snap_pieces = false;
    tool.grid_anchor = GridAnchor::pivot;
    const DVec3 p = snapped_position(tool, std::nullopt, {}, {48213.3712, 0.0, -97310.1449}, {true, true, true}, nullptr);
    GIANT_CHECK_NEAR(p.x, 48213.4, 1e-7);
    GIANT_CHECK_NEAR(p.z, -97310.1, 1e-7);
}

GIANT_TEST("grid snap: snap_to_grid lines up a rough row of walls wall to wall, in one undo step") {
    Fixture f;
    f.state.tool.snap_position = 0.5f;
    std::vector<world::EntityId> walls;
    // Four 4 m walls dropped by hand: a few centimetres off, one turned 2 degrees.
    const double xs[4] = {2.06, 6.03, 9.91, 14.12};
    for (int i = 0; i < 4; ++i) {
        walls.push_back(f.make({{"shape", "cube"}, {"position", at(xs[i], 1.52, 0.13)}, {"scale", at(4, 3, 0.2)},
                                {"rotation", {{"yaw", i == 2 ? 2.0 : 0.0}}}}));
    }
    const std::vector<DVec3> before = [&] {
        std::vector<DVec3> v;
        for (const world::EntityId id : walls) v.push_back(f.entity(id).transform.position);
        return v;
    }();
    Json ids = Json::array();
    for (const world::EntityId id : walls) ids.push_back(id);
    const ai::CommandResult r = f.run("snap_to_grid", {{"ids", ids}});
    GIANT_CHECK(r.ok && r.value["entities"].size() == 4);
    for (usize i = 0; i < walls.size(); ++i) {
        const WorldBox b = *entity_box(f.state.scene, &f.meshes, f.entity(walls[i]));
        GIANT_CHECK_NEAR(b.lo.x, 4.0 * static_cast<double>(i), 1e-5); // end to end, no gaps or overlaps
        GIANT_CHECK_NEAR(b.lo.y, 0.0, 1e-5);
        GIANT_CHECK_NEAR(euler_from_quat(f.entity(walls[i]).transform.rotation).yaw, 0.0f, 1e-3f);
    }
    GIANT_CHECK(f.commands.undo());
    for (usize i = 0; i < walls.size(); ++i) GIANT_CHECK(near(f.entity(walls[i]).transform.position, before[i]));
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK_NEAR(entity_box(f.state.scene, &f.meshes, f.entity(walls[3]))->lo.x, 12.0, 1e-5);
    // Refused whole: a missing id changes nothing.
    GIANT_CHECK(!f.run("snap_to_grid", {{"ids", {walls[0], 999999}}}).ok);
}

GIANT_TEST("grid snap: set_viewport_tool keeps the grid settings and refuses a bad anchor") {
    Fixture f;
    ai::CommandResult r = f.run("set_viewport_tool", {{"grid_anchor", "corner"}, {"snap_pieces", false}, {"snap_reach", 0.5}, {"show_grid", false}});
    GIANT_CHECK(r.ok && r.value["grid_anchor"] == "corner" && r.value["snap_pieces"] == false && r.value["show_grid"] == false);
    GIANT_CHECK(f.state.tool.grid_anchor == GridAnchor::corner && f.state.tool.snap_reach == 0.5f);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"grid_anchor", "middle"}}).ok);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"snap_reach", 0.0}}).ok);
    GIANT_CHECK(f.state.tool.grid_anchor == GridAnchor::corner);
}

GIANT_TEST("grid snap: snap_to_grid's choices, kits, and things with no box") {
    Fixture f;
    // A kit of two 4 m walls end to end, placed a little off the grid and turned 91 degrees.
    const world::EntityId a = f.make({{"shape", "cube"}, {"position", at(2, 1.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    const world::EntityId b = f.make({{"shape", "cube"}, {"position", at(6, 1.5, 0.1)}, {"scale", at(4, 3, 0.2)}});
    GIANT_CHECK(f.run("create_kit", {{"name", "two walls"}, {"from_entities", {a, b}}, {"replace_entities", true}}).ok);
    const world::EntityId kit =
        f.make({{"shape", "kit"}, {"kit", "two walls"}, {"position", at(30.13, 0.04, 20.21)}, {"rotation", {{"yaw", 91.0}}}});
    ai::CommandResult r = f.run("snap_to_grid", {{"ids", {kit}}});
    GIANT_CHECK(r.ok);
    const WorldBox kb = *entity_box(f.state.scene, &f.meshes, f.entity(kit));
    GIANT_CHECK_NEAR(std::remainder(kb.lo.x, 0.5), 0.0, 1e-5);
    GIANT_CHECK_NEAR(std::remainder(kb.lo.z, 0.5), 0.0, 1e-5);
    GIANT_CHECK_NEAR(std::remainder(kb.lo.y, 0.5), 0.0, 1e-5);
    GIANT_CHECK_NEAR(kb.hi.z - kb.lo.z, 8.0, 1e-4); // turned to a quarter turn: 8 m along z
    // turn false keeps a turn; a coarser step and the corner anchor; pieces false ignores neighbours.
    const world::EntityId c = f.make({{"shape", "cube"}, {"position", at(10.3, 0.5, 10.3)}, {"rotation", {{"yaw", 7.0}}}});
    r = f.run("snap_to_grid", {{"ids", {c}}, {"turn", false}, {"step", 2.0}, {"anchor", "corner"}, {"pieces", false}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK_NEAR(euler_from_quat(f.entity(c).transform.rotation).yaw, 7.0f, 1e-3f);
    const WorldBox cb = *entity_box(f.state.scene, &f.meshes, f.entity(c));
    GIANT_CHECK_NEAR(std::remainder(cb.lo.x, 2.0), 0.0, 1e-5);
    // A decal (no box): only across on the grid, not up or down (it stays on the wall it marks).
    const world::EntityId decal = f.make({{"shape", "decal"}, {"position", at(3.37, 1.37, 0.21)}});
    GIANT_CHECK(f.run("snap_to_grid", {{"ids", {decal}}}).ok);
    GIANT_CHECK(near(f.entity(decal).transform.position, {3.5, 1.37, 0.0}));
    // Nothing to move: no undo step.
    const usize steps = f.commands.undo_history().size();
    GIANT_CHECK(f.run("snap_to_grid", {{"ids", {decal, decal}}}).ok);
    GIANT_CHECK(f.commands.undo_history().size() == steps);
}

GIANT_TEST("grid snap: a dropped model lands on the grid, at the height under its grid point") {
    Fixture f;
    const AssetTypes types = default_asset_types();
    const AssetType* model = types.find("model");
    const AssetType* texture = types.find("texture");
    GIANT_CHECK(model != nullptr && texture != nullptr);
    const Ray down{{3.37, 20.0, -2.81}, {0.0f, -1.0f, 0.0f}};
    AssetDrop where;
    plan_asset_drop(f.state.scene, &f.meshes, *model, "a.glb", down, &where, 0.5);
    GIANT_CHECK(near(where.point, {3.5, 0.0, -3.0}, 1e-9));
    plan_asset_drop(f.state.scene, &f.meshes, *model, "a.glb", down, &where);
    GIANT_CHECK(near(where.point, {3.37, 0.0, -2.81}, 1e-5)); // no grid: where it is met
    // A roof sloping 30 degrees: the height under the grid point, not where the pointer met it.
    const world::EntityId roof = f.make({{"shape", "cube"}, {"position", at(0, 2, 0)}, {"scale", at(20, 0.2, 20)}, {"rotation", {{"pitch", 30.0}}}});
    plan_asset_drop(f.state.scene, &f.meshes, *model, "a.glb", down, &where, 0.5);
    const DropHit under = drop_point(f.state.scene, &f.meshes, Ray{{3.5, 20.0, -3.0}, {0.0f, -1.0f, 0.0f}});
    GIANT_CHECK(where.entity == roof && near(where.point, under.point, 1e-4));
    // A texture painted onto a thing is not moved off it.
    plan_asset_drop(f.state.scene, &f.meshes, *texture, "t/bark_albedo.png", down, &where, 0.5);
    GIANT_CHECK(where.point.x != 3.5 && where.entity == roof);
    // The command follows the tool's Snap.
    AssetScanner scanner(types);
    f.state.assets = &scanner;
    register_asset_commands(f.commands, f.state);
    const Json ray = {{"origin", at(3.37, 20.0, -2.81)}, {"direction", at(0, -1, 0)}};
    Json args = ray;
    args["path"] = "a.glb";
    ai::CommandResult r = f.run("plan_asset_drop", args);
    GIANT_CHECK(r.ok && std::fabs(r.value["point"][0].get<double>() - 3.37) < 1e-5);
    f.state.tool.snap = true;
    r = f.run("plan_asset_drop", args);
    GIANT_CHECK(r.ok && std::fabs(r.value["point"][0].get<double>() - 3.5) < 1e-9);
    f.state.assets = nullptr;
}

GIANT_TEST("grid snap stress: a street of 20,000 walls and 2,000 kits of 40 pieces; drags and 10,000 snaps stay quick and exact") {
    Fixture f;
    // 100 x 200 walls on a 4 m grid, the last row 13 cm off the grid (so the flush step has to move what is dragged).
    for (int i = 0; i < 100; ++i) {
        for (int j = 0; j < 200; ++j) {
            world::Entity e;
            e.shape = world::Shape::cube;
            e.transform.position = {4.0 * i + 2.0 + (i == 99 ? 0.13 : 0.0), 1.5, 4.0 * j + 0.1};
            e.transform.scale = {4.0f, 3.0f, 0.2f};
            GIANT_CHECK(f.state.scene.add(std::move(e)) != 0);
        }
    }
    // A house kit of 40 wall pieces, placed 2,000 times on another block.
    std::vector<world::EntityId> parts;
    for (int k = 0; k < 40; ++k) parts.push_back(f.make({{"shape", "cube"}, {"position", at(2.0 + 4.0 * (k % 4), 1.5 + 3.0 * (k / 4), 0.1)}, {"scale", at(4, 3, 0.2)}}));
    Json part_ids = Json::array();
    for (const world::EntityId id : parts) part_ids.push_back(id);
    GIANT_CHECK(f.run("create_kit", {{"name", "house"}, {"from_entities", part_ids}, {"replace_entities", true}}).ok);
    for (int h = 0; h < 2000; ++h) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "house";
        e.transform.position = {1000.0 + 20.0 * (h % 50), 0.0, 20.0 * (h / 50)};
        GIANT_CHECK(f.state.scene.add(std::move(e)) != 0);
    }
    ViewportTool tool;
    tool.snap = true;
    tool.snap_position = 0.5f;
    world::Entity dragged;
    dragged.shape = world::Shape::cube;
    dragged.transform.scale = {4.0f, 3.0f, 0.2f};
    dragged.transform.position = {420.0, 1.5, 400.3};
    const world::EntityId id = f.state.scene.add(dragged);
    const world::Entity& e = f.entity(id);
    const std::optional<WorldBox> box = entity_box(f.state.scene, &f.meshes, e);
    const world::EntityId skip[1] = {id};
    // Gathered where the drag reaches the last row (the whole scene is walked once: its cost is the drag's start).
    const auto start = std::chrono::steady_clock::now();
    const SnapNeighbours n = snap_neighbours(f.state.scene, &f.meshes, moved(*box, {-18.0, 0.0, -0.2}), k_snap_gather_radius, skip);
    const double gather_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    GIANT_CHECK(n.size() > 0 && n.size() < 200);
    // A thousand frames of dragging beside the off-grid row with the hand's wobble: flush with it every time.
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(-0.04, 0.04);
    const auto drag_start = std::chrono::steady_clock::now();
    for (int k = 0; k < 1000; ++k) {
        const DVec3 to{402.13 + jitter(rng), 1.5 + jitter(rng), 400.1 + jitter(rng)};
        const DVec3 p = snapped_position(tool, box, e.transform.position, to, {true, true, true}, &n);
        GIANT_CHECK(near(p, {402.13, 1.5, 400.1}, 1e-6));
    }
    const double drag_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drag_start).count();
    // 10,000 kits and walls lined up in one command.
    Json ids = Json::array();
    usize kits_taken = 0, walls_taken = 0;
    for (const world::Entity& x : f.state.scene.entities()) {
        if (x.id == id) continue;
        if (x.shape == world::Shape::kit && kits_taken < 2000) {
            ids.push_back(x.id);
            ++kits_taken;
        } else if (x.shape == world::Shape::cube && walls_taken < 8000) {
            ids.push_back(x.id);
            ++walls_taken;
        }
    }
    GIANT_CHECK(ids.size() == 10000);
    const auto snap_start = std::chrono::steady_clock::now();
    const ai::CommandResult r = f.run("snap_to_grid", {{"ids", ids}});
    const double snap_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - snap_start).count();
    GIANT_CHECK(r.ok);
    std::printf("  gather %.1f ms (%zu boxes), a drag frame %.4f ms, snap_to_grid of %zu %.0f ms\n", gather_ms, n.size(),
                drag_ms / 1000.0, ids.size(), snap_ms);
    // (Debug build with sanitizers; release is many times quicker.)
    GIANT_CHECK(gather_ms < 250.0);
    GIANT_CHECK(drag_ms / 1000.0 < 0.2);
    GIANT_CHECK(snap_ms < 4000.0);
}
