// Water put down and moved by hand, with its ground: place_water, edit_water_points, bed_depth.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/water_meshes.h"
#include "../src/water_place.h"

#include "giant/world/water.h"
#include "giant/world/water_bed.h"
#include "giant_test.h"

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    explicit Fixture(double amplitude = 6.0) {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_water_commands(commands, state);
        GIANT_CHECK(run("create_terrain", {{"from", {-250, -250}}, {"to", {250, 250}}, {"hills", {{"amplitude", amplitude}, {"size", 150.0}}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object(), u64 group = 0) {
        ai::ExecuteOptions options;
        options.merge_group = group;
        return commands.execute(name, args, options);
    }
    double ground(double x, double z) const { return state.scene.terrain.height_at(x, z).value_or(-1e9); }
    std::map<std::pair<i32, i32>, world::Terrain::Heights> heights() const {
        std::map<std::pair<i32, i32>, world::Terrain::Heights> out;
        for (const auto& [cell, h] : state.scene.terrain.tiles()) out[{cell.x, cell.z}] = h;
        return out;
    }
    // Places in the water with ground over it, a river's middle and a lake's inside.
    int dry(const std::string& name) const {
        int out = 0;
        for (const world::Water& w : state.scene.water) {
            if (w.name != name) continue;
            double x0, z0, x1, z1;
            if (!world::water_bounds(w, x0, z0, x1, z1)) continue;
            // (Not within two steps of the ground's own spacing of its ends: past those nothing is dug.)
            const double in = 2.0 * state.scene.terrain.spacing();
            for (double z = z0 + in; z <= z1 - in; z += 1.3) {
                for (double x = x0 + in; x <= x1 - in; x += 1.3) {
                    double nearness = 0.0;
                    for (usize k = 0; k < std::max<usize>(1, w.path.size()); ++k) {
                        const auto here = world::water_part_at(w, k, x, z, nearness);
                        if (!here || !(nearness < 0.5) || !(ground(x, z) > static_cast<double>(here->level) + 0.31)) continue;
                        // (Nor by a river's first and last points, however it lies: its ends are not dug, and on
                        // a steep side the ground beside one stands over it.)
                        if (!w.path.empty() && (std::hypot(x - w.path.front().x, z - w.path.front().z) < static_cast<double>(w.path.front().width) + in ||
                                                std::hypot(x - w.path.back().x, z - w.path.back().z) < static_cast<double>(w.path.back().width) + in)) {
                            continue;
                        }
                        ++out;
                    }
                }
            }
        }
        return out;
    }
};

} // namespace

GIANT_TEST("water place: every preset is put down by its name alone, wet, dug in, and undone to the byte") {
    for (const WaterPreset& p : water_presets()) {
        Fixture f;
        const auto before = f.heights();
        const auto r = f.run("place_water", {{"name", "w"}, {"preset", p.name}, {"x", 10.0}, {"z", -20.0}});
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        GIANT_CHECK(f.state.scene.water.size() == 1 && f.state.scene.water[0].kind == p.kind);
        GIANT_CHECK(water_preset_of(f.state.scene.water[0]) == &p);
        GIANT_CHECK(f.dry("w") == 0);
        GIANT_CHECK((f.heights() == before) == (p.kind == world::WaterKind::sea));
        const auto dug = f.heights();
        const auto water = f.state.scene.water;
        GIANT_CHECK(f.commands.undo() && f.state.scene.water.empty() && f.heights() == before);
        GIANT_CHECK(f.commands.redo() && f.state.scene.water == water && f.heights() == dug);
        // Its look is one another body can take.
        GIANT_CHECK(f.run("set_water", [&] {
            Json a = water_look_args(p, p.kind);
            a["name"] = "w";
            return a;
        }()).ok);
    }
    GIANT_CHECK(water_preset("nothing") == nullptr);
}

GIANT_TEST("water place: refused: a name taken, a second sea, no such preset; no ground, the ground left alone") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "a"}, {"kind", "sea"}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("place_water", {{"name", "a"}, {"kind", "lake"}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("place_water", {{"name", "b"}, {"preset", "tropical_sea"}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("place_water", {{"name", "b"}, {"preset", "lava"}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "a"}, {"op", "shift"}, {"x", 1}, {"z", 1}}).ok);
    const auto before = f.heights();
    GIANT_CHECK(f.run("place_water", {{"name", "far"}, {"kind", "river"}, {"x", 9000}, {"z", 0}}).ok);
    GIANT_CHECK(f.run("place_water", {{"name", "flat"}, {"kind", "lake"}, {"x", 0}, {"z", 0}, {"dig", false}}).ok);
    GIANT_CHECK(f.heights() == before && f.state.scene.water.size() == 3);
}

GIANT_TEST("water place: a point dragged is one undo step, its bed dug where it ends and nowhere on the way") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "river"}, {"preset", "wide_river"}, {"x", -80.0}, {"z", 0.0}}).ok);
    const auto placed = f.heights();
    const auto water = f.state.scene.water;
    const world::RiverPoint from = water[0].path[2];
    for (int k = 1; k <= 20; ++k) {
        GIANT_CHECK(f.run("edit_water_points", {{"name", "river"}, {"op", "move"}, {"point", 2}, {"x", from.x + k}, {"z", from.z + 3.0 * k}}, 77).ok);
    }
    GIANT_CHECK(f.dry("river") == 0);
    // Ground far from the point is left as it is, to the version (nothing is built again for it).
    std::map<std::pair<i32, i32>, u64> versions;
    for (const auto& [cell, h] : f.state.scene.terrain.tiles()) versions[{cell.x, cell.z}] = f.state.scene.terrain.version(cell);
    const auto at = f.state.scene.water[0].path;
    GIANT_CHECK(f.run("edit_water_points", {{"name", "river"}, {"op", "move"}, {"point", 4}, {"x", at[4].x + 1.0}, {"z", at[4].z}}, 77).ok);
    int built = 0;
    for (const auto& [cell, h] : f.state.scene.terrain.tiles()) built += versions[{cell.x, cell.z}] != f.state.scene.terrain.version(cell);
    std::printf("    %d tiles built again of %zu\n", built, f.state.scene.terrain.tiles().size());
    GIANT_CHECK(built > 0 && built <= 5);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "river"}, {"op", "move"}, {"point", 4}, {"x", at[4].x}, {"z", at[4].z}, {"level", at[4].level}}, 77).ok);
    const auto dragged = f.heights();
    const auto moved = f.state.scene.water;
    // One call that far does the same.
    Fixture g;
    GIANT_CHECK(g.run("place_water", {{"name", "river"}, {"preset", "wide_river"}, {"x", -80.0}, {"z", 0.0}}).ok);
    GIANT_CHECK(g.run("edit_water_points", {{"name", "river"}, {"op", "move"}, {"point", 2}, {"x", from.x + 20}, {"z", from.z + 60.0}}).ok);
    GIANT_CHECK(g.state.scene.water == moved && g.heights() == dragged);
    GIANT_CHECK(f.commands.undo() && f.state.scene.water == water && f.heights() == placed);
    GIANT_CHECK(f.commands.redo() && f.state.scene.water == moved && f.heights() == dragged);
    // Never uphill, whatever is done to it.
    for (usize k = 1; k < moved[0].path.size(); ++k) GIANT_CHECK(moved[0].path[k].level <= moved[0].path[k - 1].level);
}

GIANT_TEST("water place: points put in and taken out, a lake shifted; too few points, a crossed shore and the recipe's rivers refused") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "lake"}, {"preset", "calm_pond"}, {"x", 0.0}, {"z", 0.0}}).ok);
    {   // A pond's lily pads, gone with another look, none for a river.
        const WaterPreset &pond = *water_preset("calm_pond"), &mountain = *water_preset("mountain_lake");
        GIANT_CHECK(f.state.scene.water[0].lilies == pond.lilies && pond.lilies > 0.0f);
        GIANT_CHECK(water_look_args(mountain, world::WaterKind::lake)["lilies"] == 0.0f && !water_look_args(pond, world::WaterKind::river).contains("lilies"));
    }
    GIANT_CHECK(f.run("place_water", {{"name", "brook"}, {"preset", "mountain_brook"}, {"x", 60.0}, {"z", 60.0}}).ok);
    world::Water& lake = f.state.scene.water[0];
    const usize count = lake.outline.size();
    const world::WaterPoint a = lake.outline[0], b = lake.outline[1];
    GIANT_CHECK(f.run("edit_water_points", {{"name", "lake"}, {"op", "insert"}, {"point", 0}, {"x", 0.55 * (a.x + b.x)}, {"z", 0.55 * (a.z + b.z)}}).ok);
    GIANT_CHECK(f.state.scene.water[0].outline.size() == count + 1);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "lake"}, {"op", "remove"}, {"point", 1}}).ok);
    GIANT_CHECK(f.state.scene.water[0].outline.size() == count && f.state.scene.water[0].outline[1] == b);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "brook"}, {"op", "move"}, {"point", 1}, {"width", 9.0}}).ok);
    GIANT_CHECK(f.state.scene.water[1].path[1].width == 9.0f && f.dry("brook") == 0);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"point", 1}, {"width", 9.0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "brook"}, {"op", "move"}, {"point", 1}, {"x", 9.0}, {"width", 9.0}}).ok);
    const auto sound = f.state.scene.water;
    const auto ground = f.heights();
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"point", 0}, {"x", -50.0}, {"z", 3.0}}).ok); // across itself
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"point", 99}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"x", 0}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"point", 0}}).ok);
    GIANT_CHECK(f.state.scene.water == sound && f.heights() == ground);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "lake"}, {"op", "shift"}, {"x", -60.0}, {"z", 40.0}}).ok && f.dry("lake") == 0);
    while (f.state.scene.water[1].path.size() > 2) GIANT_CHECK(f.run("edit_water_points", {{"name", "brook"}, {"op", "remove"}, {"point", 0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "brook"}, {"op", "remove"}, {"point", 0}}).ok);
    f.state.scene.water[1].from_recipe = true;
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "brook"}, {"op", "shift"}, {"x", 1}, {"z", 0}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "brook"}, {"op", "round"}}).ok);
}

GIANT_TEST("water place: a river's bends rounded: each corner cut in two, its levels and its waterfall kept, until its stretches are as short as it is wide") {
    Fixture f;
    // Two bends, a waterfall of 4 m between them (points 2 and 3), two bends more.
    const double xs[] = {-60, -20, 20, 24, 64, 104}, zs[] = {0, 0, 30, 30, 30, 60}, levels[] = {-30, -30.5, -31, -35, -35.2, -35.5};
    Json path = Json::array();
    for (int i = 0; i < 6; ++i) path.push_back({{"x", xs[i]}, {"z", zs[i]}, {"width", 6}, {"level", levels[i]}});
    GIANT_CHECK(f.run("create_water", {{"name", "r"}, {"kind", "river"}, {"path", path}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "r"}, {"op", "round"}, {"width", 3.0}}).ok);
    const std::vector<world::RiverPoint> before = f.state.scene.water[0].path;
    GIANT_CHECK(f.run("edit_water_points", {{"name", "r"}, {"op", "round"}}).ok);
    {
        // (Dug, as the editor's button does it: the levels are still its own, not the ground's.)
        const std::vector<world::RiverPoint>& p = f.state.scene.water[0].path;
        GIANT_CHECK(p.size() == 8 && f.state.scene.water[0].bed_depth > 0.0f);
        if (p.size() == 8) {
            const auto at = [&](usize i, usize from, double t) {
                const world::RiverPoint &a = before[from], &b = before[from + 1];
                return std::abs(p[i].x - (a.x + (b.x - a.x) * t)) < 1e-9 && std::abs(p[i].z - (a.z + (b.z - a.z) * t)) < 1e-9 &&
                       std::abs(static_cast<double>(p[i].level) - (static_cast<double>(a.level) + (static_cast<double>(b.level) - static_cast<double>(a.level)) * t)) < 1e-4;
            };
            GIANT_CHECK(at(0, 0, 0.0) && at(1, 0, 0.75) && at(2, 1, 0.25) && at(3, 1, 1.0) && at(4, 3, 0.0) && at(5, 3, 0.75) && at(6, 4, 0.25) && at(7, 4, 1.0));
            GIANT_CHECK(p[3].level == before[2].level && p[4].level == before[3].level);
        }
    }
    // Again and again: it ends, the fall whole, no stretch shorter than a metre, never uphill.
    int presses = 1;
    while (presses < 12 && f.run("edit_water_points", {{"name", "r"}, {"op", "round"}}).ok) ++presses;
    const std::vector<world::RiverPoint> round = f.state.scene.water[0].path;
    bool fall = false, down = true;
    double shortest = 1e9;
    for (usize i = 0; i + 1 < round.size(); ++i) {
        fall = fall || (round[i].x == 20.0 && round[i + 1].x == 24.0 && round[i].level == before[2].level && round[i + 1].level == before[3].level);
        down = down && round[i + 1].level <= round[i].level;
        shortest = std::min(shortest, std::hypot(round[i + 1].x - round[i].x, round[i + 1].z - round[i].z));
    }
    std::printf("    %d presses, %zu points, the shortest stretch %.2f m\n", presses, round.size(), shortest);
    GIANT_CHECK(presses >= 2 && presses < 12 && fall && down && shortest > 1.0 && round.size() < 96);
    GIANT_CHECK(rounded_river(round).size() == round.size());
    // One undo step a press; a path that doubles back on itself has no point twice.
    GIANT_CHECK(f.commands.undo() && f.state.scene.water[0].path.size() < round.size());
    const std::vector<world::RiverPoint> back = rounded_river({{0, 0, 2, 5}, {40, 0, 2, 5}, {0, 0, 2, 5}});
    for (usize i = 0; i + 1 < back.size(); ++i) GIANT_CHECK(back[i].x != back[i + 1].x || back[i].z != back[i + 1].z);
}

GIANT_TEST("water place: a lake's corners rounded, its level kept, until none would show; a ready-made one is round to the eye") {
    Fixture f;
    GIANT_CHECK(f.run("create_water", {{"name", "l"}, {"kind", "lake"}, {"level", 0.0}, {"outline", {{-20, -15}, {20, -15}, {20, 15}, {-20, 15}}}}).ok);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "l"}, {"op", "shift"}, {"x", 0.0}, {"z", 0.0}}).ok);
    const auto ground = f.heights();
    const world::Water before = f.state.scene.water[0];
    GIANT_CHECK(f.run("edit_water_points", {{"name", "l"}, {"op", "round"}}).ok);
    const world::Water once = f.state.scene.water[0];
    GIANT_CHECK(once.outline.size() == 8 && once.level == before.level && once.bed_depth == before.bed_depth && f.dry("l") == 0);
    // Every new point on a side of the old shore, a quarter from its corner.
    for (const world::WaterPoint& p : once.outline) GIANT_CHECK(std::abs(p.x) == 20.0 ? std::abs(p.z) == 7.5 : std::abs(p.z) == 15.0 && std::abs(p.x) == 10.0);
    GIANT_CHECK(f.commands.undo() && f.state.scene.water[0].outline == before.outline && f.heights() == ground && f.commands.redo());
    int presses = 1;
    while (presses < 12 && f.run("edit_water_points", {{"name", "l"}, {"op", "round"}}).ok) ++presses;
    const std::vector<world::WaterPoint> round = f.state.scene.water[0].outline;
    double shortest = 1e9;
    for (usize i = 0; i < round.size(); ++i) {
        const world::WaterPoint& q = round[(i + 1) % round.size()];
        shortest = std::min(shortest, std::hypot(q.x - round[i].x, q.z - round[i].z));
    }
    std::printf("    %d presses, %zu points, the shortest side %.2f m\n", presses, round.size(), shortest);
    GIANT_CHECK(presses >= 2 && presses < 8 && round.size() < 100 && shortest > 0.6 && !shore_rounds(round) && rounded_shore(round) == round && f.dry("l") == 0);
    // Too small to show, and of too few points: as they are. A ring given closed, a point given twice: no corner kept for it.
    GIANT_CHECK(rounded_shore({{0, 0}, {0.4, 0}, {0.4, 0.4}, {0, 0.4}}).size() == 4 && rounded_shore({{0, 0}, {40, 0}, {40, 0}, {40, 30}, {0, 30}, {0, 0}}).size() == 8 && rounded_shore({{0, 0}, {20, 0}}).size() == 2 && rounded_shore({}).empty());
    // A headland reaching into the corner by it: that corner is left, and the shore never crosses itself.
    std::vector<world::WaterPoint> bay{{0, 0}, {60, 0}, {60, 60}, {12, 14}, {6, 7}, {5, 6}, {5, 7}, {6, 9}, {12, 20}, {0, 60}};
    for (int k = 0; k < 10 && shore_rounds(bay); ++k) {
        bay = rounded_shore(bay);
        world::Water w;
        w.name = "bay";
        w.kind = world::WaterKind::lake;
        w.outline = bay;
        GIANT_CHECK(!world::check_water(w) && !world::check_lake_shore(w));
    }
    GIANT_CHECK(!shore_rounds(bay) && bay.size() > 20);
    // A ready-made pond with one point dragged out: the spike goes too.
    GIANT_CHECK(f.run("place_water", {{"name", "d"}, {"preset", "calm_pond"}, {"x", 90.0}, {"z", 90.0}, {"size", 10.0}}).ok);
    const world::WaterPoint pulled = f.state.scene.water.back().outline[0];
    GIANT_CHECK(f.run("edit_water_points", {{"name", "d"}, {"op", "move"}, {"point", 0}, {"x", pulled.x + 3.5}, {"z", pulled.z}}).ok);
    for (int k = 0; k < 10 && f.run("edit_water_points", {{"name", "d"}, {"op", "round"}}).ok; ++k) {}
    const std::vector<world::WaterPoint> spike = f.state.scene.water.back().outline;
    double sharpest = 0.0; // radians the shore turns at a point (124 degrees before)
    for (usize i = 0; i < spike.size(); ++i) {
        const world::WaterPoint &a = spike[i], &b = spike[(i + 1) % spike.size()], &c = spike[(i + 2) % spike.size()];
        const double x0 = b.x - a.x, z0 = b.z - a.z, x1 = c.x - b.x, z1 = c.z - b.z;
        sharpest = std::max(sharpest, std::abs(std::atan2(x0 * z1 - z0 * x1, x0 * x1 + z0 * z1)));
    }
    std::printf("    a pond with a point dragged out, rounded: %zu points, turning %.0f degrees at most\n", spike.size(), sharpest * 57.3);
    GIANT_CHECK(sharpest < 1.0 && spike.size() < 80);
    // Ready-made: round to the eye, whatever its size.
    int n = 0;
    for (const double size : {4.0, 18.0, 60.0, 200.0, 1000.0}) {
        const std::string name = "p" + std::to_string(++n);
        GIANT_CHECK(f.run("place_water", {{"name", name}, {"preset", "calm_pond"}, {"x", 0.0}, {"z", 0.0}, {"size", size}, {"dig", false}}).ok);
        const std::vector<world::WaterPoint>& o = f.state.scene.water.back().outline;
        double stray = 0.0;
        for (usize i = 0; i < o.size(); ++i) { // how far a point lies off the line past it: twice what a side strays, or so
            const world::WaterPoint &a = o[i], &b = o[(i + 1) % o.size()], &c = o[(i + 2) % o.size()];
            const double l = std::hypot(c.x - a.x, c.z - a.z);
            stray = std::max(stray, std::abs((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x)) / std::max(l, 1e-9) / 4.0);
        }
        std::printf("    %.0f m across: %zu points, sides within %.2f m of the curve\n", size, o.size(), stray);
        GIANT_CHECK(stray < 0.3 && o.size() <= 256);
    }
}

GIANT_TEST("water place: a river made broader as a whole keeps its shape, its levels and its ground; one short or huge is still put down") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "r"}, {"preset", "wide_river"}, {"x", -60.0}, {"z", 0.0}}).ok);
    const world::Water was = f.state.scene.water[0];
    GIANT_CHECK(std::fabs(river_width(was) - 24.0f) < 3.0f);
    GIANT_CHECK(f.run("edit_water_points", {{"name", "r"}, {"op", "widen"}, {"width", 36.0}}).ok);
    const world::Water now = f.state.scene.water[0];
    GIANT_CHECK(std::fabs(river_width(now) - 36.0f) < 0.01f && now.path.size() == was.path.size() && f.dry("r") == 0);
    for (usize i = 0; i < now.path.size() && i < was.path.size(); ++i) {
        GIANT_CHECK(now.path[i].x == was.path[i].x && now.path[i].level == was.path[i].level);
        GIANT_CHECK(std::fabs(now.path[i].width / was.path[i].width - 36.0f / river_width(was)) < 1e-3f);
    }
    GIANT_CHECK(f.commands.undo() && f.state.scene.water[0].path == was.path);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "r"}, {"op", "widen"}}).ok);
    GIANT_CHECK(!f.run("edit_water_points", {{"name", "r"}, {"op", "widen"}, {"width", 9.0}, {"level", 1.0}}).ok);
    GIANT_CHECK(f.run("remove_water", {{"name", "r"}}).ok);
    for (const auto& [size, width] : {std::pair{12.0, 60.0}, std::pair{30.0, 24.0}, std::pair{400.0, 3.0}, std::pair{200.0, 1200.0}, std::pair{40.0, 0.5}}) {
        const auto r = f.run("place_water", {{"name", "r"}, {"preset", "wide_river"}, {"x", 0.0}, {"z", 0.0}, {"size", size}, {"width", width}});
        GIANT_CHECK(r.ok);
        if (!r.ok) continue;
        GIANT_CHECK(!WaterMeshes::steps_in_width(f.state.scene.water[0].path));
        GIANT_CHECK(f.run("remove_water", {{"name", "r"}}).ok);
    }
}

GIANT_TEST("water place: a bed_depth set on water made by create_water fits the ground to it; again it does nothing; 0 lets it go") {
    Fixture f;
    GIANT_CHECK(f.run("create_water", {{"name", "r"}, {"kind", "river"}, {"path", {{{"x", -60}, {"z", 0}, {"width", 10}, {"level", -30}}, {{"x", 60}, {"z", 10}, {"width", 10}, {"level", -30}}}}}).ok);
    GIANT_CHECK(f.dry("r") > 0);
    const auto ground = f.heights();
    GIANT_CHECK(f.run("edit_water_points", {{"name", "r"}, {"op", "shift"}, {"x", 0}, {"z", 0}, {"depth", 2.0}}).ok && f.dry("r") == 0);
    GIANT_CHECK(f.state.scene.water[0].bed_depth == 2.0f);
    const auto dug = f.heights();
    GIANT_CHECK(f.run("set_water", {{"name", "r"}, {"bed_depth", 2.0}}).ok && f.heights() == dug);
    GIANT_CHECK(f.commands.undo() && f.dry("r") > 0 && f.heights() == ground); // (the second left no step)
    GIANT_CHECK(f.commands.redo() && f.heights() == dug);
    GIANT_CHECK(f.run("set_water", {{"name", "r"}, {"bed_depth", 0.8}}).ok && f.dry("r") == 0 && f.heights() != dug);
    GIANT_CHECK(f.run("set_water", {{"name", "r"}, {"bed_depth", 0.0}}).ok);
    // (The ground as it is, bed and all, is its author's now, whatever the water does.)
    const auto shallow = f.heights();
    GIANT_CHECK(shallow != ground && f.dry("r") == 0);
    GIANT_CHECK(f.run("set_water", {{"name", "r"}, {"bed_depth", 0.8}}).ok && f.heights() == shallow);
    GIANT_CHECK(f.run("remove_water", {{"name", "r"}}).ok && f.heights() == shallow);
    for (int k = 0; k < 4; ++k) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.heights() == dug);
    GIANT_CHECK(f.run("remove_water", {{"name", "r"}}).ok && f.heights() == ground);
}

GIANT_TEST("water place: moved again and again, across each other and away, water leaves no old beds; what was sculpted since stays") {
    Fixture f;
    const auto ground = f.heights();
    GIANT_CHECK(f.run("place_water", {{"name", "lake"}, {"preset", "mountain_lake"}, {"x", 0.0}, {"z", 0.0}}).ok);
    const auto lake_alone = f.heights();
    GIANT_CHECK(f.run("place_water", {{"name", "river"}, {"preset", "wide_river"}, {"x", -90.0}, {"z", 0.0}}).ok);
    for (const double by : {30.0, 45.0, -20.0, -80.0, 25.0}) { // (each a drag of its own)
        GIANT_CHECK(f.run("edit_water_points", {{"name", "river"}, {"op", "shift"}, {"x", 5.0}, {"z", by}}).ok);
        GIANT_CHECK(f.dry("lake") == 0 && f.dry("river") == 0);
    }
    GIANT_CHECK(f.run("remove_water", {{"name", "river"}}).ok && f.heights() == lake_alone && f.dry("lake") == 0);
    GIANT_CHECK(f.run("set_water", {{"name", "lake"}, {"new_name", "mere"}}).ok && f.heights() == lake_alone);
    // Ground raised by hand far from the lake, on tiles it has a bed in, is the ground from then on.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "raise"}, {"points", {{55.0, 0.0}}}, {"radius", 6.0}, {"strength", 3.0}}).ok);
    const double hump = f.ground(55.0, 0.0);
    GIANT_CHECK(f.run("remove_water", {{"name", "mere"}}).ok && f.ground(55.0, 0.0) == hump);
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.commands.undo() && f.heights() == lake_alone);
    // A hole made in it (a cave's mouth) stays one, and is no change by itself.
    GIANT_CHECK(f.run("sculpt_terrain", {{"op", "hole"}, {"points", {{12.0, 5.0}}}, {"radius", 3.0}}).ok);
    const auto still = f.run("edit_water_points", {{"name", "mere"}, {"op", "shift"}, {"x", 0.0}, {"z", 0.0}});
    GIANT_CHECK(!still.ok); // (its name is the old one again)
    const auto dug = f.run("edit_water_points", {{"name", "lake"}, {"op", "move"}, {"point", 0}, {"x", f.state.scene.water[0].outline[0].x}, {"z", f.state.scene.water[0].outline[0].z}});
    GIANT_CHECK(dug.ok && dug.value["tiles_changed"] == 0 && !(f.ground(12.0, 5.0) > -1e8));
    GIANT_CHECK(f.commands.undo() && f.heights() == lake_alone);
    GIANT_CHECK(f.run("remove_water", {{"name", "lake"}}).ok && f.heights() == ground);
}

GIANT_TEST("water place: renamed in a drag; a bed let go of beside one that is kept; the ground recipe changed under a bed; another scene in between") {
    Fixture f;
    const auto ground = f.heights();
    GIANT_CHECK(f.run("place_water", {{"name", "a"}, {"kind", "lake"}, {"x", 0.0}, {"z", 0.0}}).ok);
    const auto with_a = f.heights();
    for (const char* to : {"b", "c", "a", "b"}) {
        const std::string was = f.state.scene.water[0].name;
        GIANT_CHECK(f.run("set_water", {{"name", was}, {"new_name", to}, {"level", f.state.scene.water[0].level + 0.1f}}, 9).ok);
        GIANT_CHECK(f.state.scene.water.size() == 1 && f.state.scene.water[0].name == to && f.dry(to) == 0);
    }
    GIANT_CHECK(f.commands.undo() && f.state.scene.water[0].name == "a" && f.heights() == with_a);

    // Two over each other: one let go of keeps its bed as ground, the other's still goes with it.
    GIANT_CHECK(f.run("place_water", {{"name", "river"}, {"preset", "wide_river"}, {"x", -60.0}, {"z", 0.0}}).ok);
    const auto both = f.heights();
    GIANT_CHECK(f.run("edit_water_points", {{"name", "a"}, {"op", "shift"}, {"x", 150.0}, {"z", 0.0}, {"dig", false}}).ok && f.heights() == both);
    GIANT_CHECK(f.run("remove_water", {{"name", "river"}}).ok);
    // (Only where the two lay over each other: the river runs through the lake's hollow, and its bed there is
    // the ground the lake left. Nowhere else.)
    usize wrong = 0, astray = 0;
    const double spacing = f.state.scene.terrain.spacing();
    for (const auto& [cell, h] : f.heights()) {
        const auto side = static_cast<usize>(std::lround(std::sqrt(static_cast<double>(h.size()))));
        for (usize i = 0; i < h.size(); ++i) {
            if (!(std::abs(h[i] - with_a.at(cell)[i]) > 1e-3f)) continue;
            ++wrong;
            const double x = (static_cast<double>(cell.first) * static_cast<double>(side) + static_cast<double>(i % side)) * spacing;
            const double z = (static_cast<double>(cell.second) * static_cast<double>(side) + static_cast<double>(i / side)) * spacing;
            astray += std::hypot(x, z) > 30.0 + 48.0 ? usize{1} : usize{0}; // (the lake's half width, and a bed's reach)
        }
    }
    std::printf("    %zu samples differ where the two beds lay over each other, %zu away from there\n", wrong, astray);
    GIANT_CHECK(wrong < 4000 && astray == 0);
    for (int k = 0; k < 3; ++k) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.heights() == with_a);

    // A recipe's difference goes to the ground under the bed too.
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", {{{"kind", "noise"}, {"amount", 8.0}, {"wavelength", 90.0}}}}}).ok);
    GIANT_CHECK(f.run("remove_water", {{"name", "a"}}).ok);
    GIANT_CHECK(f.run("set_ground_recipe", {{"steps", Json::array()}}).ok);
    double most = 0.0;
    for (const auto& [cell, h] : f.heights()) {
        for (usize i = 0; i < h.size(); ++i) most = std::max(most, static_cast<double>(std::abs(h[i] - ground.at(cell)[i])));
    }
    std::printf("    %.6f m off after the recipe came and went\n", most);
    GIANT_CHECK(most < 0.001);
    for (int k = 0; k < 3; ++k) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.heights() == with_a);

    GIANT_CHECK(f.run("new_scene").ok && f.run("create_water", {{"name", "s"}, {"kind", "sea"}}).ok);
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.heights() == with_a);
    GIANT_CHECK(f.run("remove_water", {{"name", "a"}}).ok && f.heights() == ground);

    // A tile gone (streamed out) when a step is undone comes back with it, as a sculpt's does.
    GIANT_CHECK(f.commands.undo() && f.heights() == with_a);
    f.state.scene.terrain.remove({0, 0});
    GIANT_CHECK(f.commands.undo() && f.heights() == ground);
}

GIANT_TEST("water place: 250 random edits, drags, undos and redos end where they began") {
    Fixture f(12.0);
    const auto ground = f.heights();
    std::mt19937 rng(5);
    const auto u = [&](double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); };
    int done = 0, refused = 0, undone = 0;
    u64 group = 100;
    for (int k = 0; k < 250; ++k) {
        const auto& waters = f.state.scene.water;
        const int what = static_cast<int>(u(0, 10));
        const std::string name = waters.empty() ? "none" : waters[static_cast<usize>(u(0, static_cast<double>(waters.size()) - 0.001))].name;
        ai::CommandResult r;
        if (what < 2 && waters.size() < 6) {
            const auto presets = water_presets();
            r = f.run("place_water", {{"name", "w" + std::to_string(k)}, {"preset", presets[static_cast<usize>(k) % presets.size()].name}, {"x", u(-150, 150)}, {"z", u(-150, 150)}});
        } else if (what < 7) {
            const char* const ops[] = {"move", "move", "move", "insert", "remove", "shift"};
            const char* op = ops[static_cast<usize>(u(0, 5.99))];
            const bool shift = std::string(op) == "shift";
            if (u(0, 1) < 0.3) ++group; // (else the same drag goes on)
            r = f.run("edit_water_points", {{"name", name}, {"op", op}, {"point", static_cast<int>(u(0, 8))}, {"x", shift ? u(-20, 20) : u(-150, 150)}, {"z", shift ? u(-20, 20) : u(-150, 150)}}, group);
        } else if (what == 7) {
            r = u(0, 1) < 0.2 ? f.run("remove_water", {{"name", name}}) : f.run("set_water", {{"name", name}, {"bed_depth", u(0.3, 6)}, {"waves", u(0, 2)}}, group);
        } else if (what == 8) {
            undone += f.commands.undo() ? 1 : 0;
            continue;
        } else {
            undone += f.commands.redo() ? 1 : 0;
            continue;
        }
        r.ok ? ++done : ++refused;
        for (const world::Water& w : waters) GIANT_CHECK(!world::check_water(w) && !world::check_lake_shore(w));
    }
    while (f.commands.undo()) {}
    GIANT_CHECK(f.commands.redo()); // (the ground itself was a step)
    std::printf("    %d done, %d refused, %d undone or redone on the way\n", done, refused, undone);
    GIANT_CHECK(done > 60 && undone > 20);
    GIANT_CHECK(f.state.scene.water.empty() && f.heights() == ground);
}

GIANT_TEST("water place: a river's point taken out with a place given (it means nothing then) moves no other, the last one too") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "r"}, {"preset", "wide_river"}, {"x", 0.0}, {"z", 0.0}}).ok);
    while (f.state.scene.water[0].path.size() > 2) {
        std::vector<world::RiverPoint> left = f.state.scene.water[0].path;
        const usize gone = left.size() % 2 == 0 ? left.size() - 1 : 1;
        left.erase(left.begin() + static_cast<std::ptrdiff_t>(gone));
        GIANT_CHECK(f.run("edit_water_points", {{"name", "r"}, {"op", "remove"}, {"point", gone}, {"x", 5.0}, {"z", 5.0}}).ok);
        const std::vector<world::RiverPoint>& now = f.state.scene.water[0].path;
        GIANT_CHECK(now.size() == left.size());
        for (usize i = 0; i < left.size(); ++i) GIANT_CHECK(now[i].x == left[i].x && now[i].z == left[i].z && now[i].level == left[i].level);
    }
}

GIANT_TEST("water place: the pools live water left in a bed go with the bed when it moves or is taken away, and come back by undo") {
    Fixture f;
    GIANT_CHECK(f.run("place_water", {{"name", "b"}, {"preset", "mountain_brook"}, {"x", 0.0}, {"z", 0.0}}).ok);
    const world::RiverPoint end = f.state.scene.water[0].path.back();
    const auto pool = [&](const char* name, double x, double z) {
        return f.run("create_water", {{"name", name}, {"kind", "lake"}, {"level", end.level}, {"bed_depth", 0.0},
                                      {"outline", {{x - 2.0, z - 2.0}, {x + 2.0, z - 2.0}, {x + 2.0, z + 2.0}, {x - 2.0, z + 2.0}}}}).ok;
    };
    const auto has = [&](const char* name) {
        for (const world::Water& w : f.state.scene.water) {
            if (w.name == name) return true;
        }
        return false;
    };
    // Its own by the end of it; one far off, one of another's name and one called so by hand stay.
    GIANT_CHECK(pool("b pool 1", end.x, end.z) && pool("b pool 2", end.x + 200.0, end.z) && pool("bb pool 1", end.x + 8.0, end.z) && pool("b pool x", end.x - 8.0, end.z));
    // (Its look changed: nothing moves, nothing goes.)
    GIANT_CHECK(f.run("set_water", {{"name", "b"}, {"waves", 0.5}}).ok && has("b pool 1"));
    GIANT_CHECK(f.run("edit_water_points", {{"name", "b"}, {"op", "shift"}, {"x", 3.0}, {"z", 0.0}}).ok);
    GIANT_CHECK(!has("b pool 1") && has("b pool 2") && has("bb pool 1") && has("b pool x") && has("b"));
    GIANT_CHECK(f.commands.undo() && has("b pool 1"));
    GIANT_CHECK(f.commands.redo() && !has("b pool 1") && f.commands.undo());
    GIANT_CHECK(f.run("remove_water", {{"name", "b"}}).ok && !has("b") && !has("b pool 1") && has("b pool 2"));
    GIANT_CHECK(f.commands.undo() && has("b") && has("b pool 1"));
    // Let go of its bed, the ground is the author's and the pools with it.
    GIANT_CHECK(f.run("set_water", {{"name", "b"}, {"bed_depth", 0.0}}).ok && has("b pool 1"));
}

GIANT_TEST("water place: a ready-made river falls no faster than its kind does, on any hillside, and never runs uphill") {
    std::mt19937 random(7);
    std::uniform_real_distribution<double> place(-30.0, 30.0);
    usize eased = 0;
    double deepest = 0.0;
    for (const double amplitude : {0.0, 3.0, 14.0, 30.0}) {
        for (int round = 0; round < 12; ++round) {
            for (const WaterPreset& p : water_presets()) {
                if (p.kind != world::WaterKind::river) continue;
                GIANT_CHECK(p.fall > 0.0f);
                Fixture f(amplitude);
                const double x = place(random), z = place(random);
                const auto r = f.run("place_water", {{"name", "w"}, {"preset", p.name}, {"x", x}, {"z", z}});
                GIANT_CHECK(r.ok);
                if (!r.ok) continue;
                const world::Water w = f.state.scene.water[0];
                GIANT_CHECK(w.path.size() == 30 && w.path[0].x == x && w.path[0].z == z);
                // It winds: no stretch turns more than 20 degrees from the last (it ran in zigzags of sharp
                // corners, a canal's: PC water_place4; its way's 60 at most, halved twice by the rounding), and none turns
                // back on the first (hooked round on itself).
                bool winds = w.path.size() == 30;
                for (usize i = 2; winds && i < w.path.size(); ++i) {
                    const auto way = [&w](usize k, double& dx, double& dz) {
                        dx = w.path[k].x - w.path[k - 1].x;
                        dz = w.path[k].z - w.path[k - 1].z;
                        const double l = std::hypot(dx, dz);
                        dx /= l;
                        dz /= l;
                    };
                    double ax, az, bx, bz, fx, fz;
                    way(i - 1, ax, az);
                    way(i, bx, bz);
                    way(1, fx, fz);
                    winds = ax * bx + az * bz > 0.939 && bx * fx + bz * fz > -1e-6;
                }
                GIANT_CHECK(winds);
                // Its banks are no two parallel lines: broader and narrower about its kind's width, from a narrow
                // source, and never by a step its banks cannot follow.
                float least = 1e9f, most = 0.0f;
                for (usize i = w.path.size() / 3; i < w.path.size(); ++i) least = std::min(least, w.path[i].width), most = std::max(most, w.path[i].width);
                GIANT_CHECK(w.path[0].width < 0.5f * p.width && least > 0.75f * p.width && most < 1.25f * p.width && most - least > 0.1f * p.width);
                GIANT_CHECK(!WaterMeshes::steps_in_width(w.path));
                // (As the ground alone would have laid it, on ground not dug yet.)
                Fixture bare(amplitude);
                std::vector<world::RiverPoint> laid = w.path;
                world::lay_river(bare.state.scene.terrain, laid);
                for (usize i = 1; i < w.path.size(); ++i) {
                    const double run = std::hypot(w.path[i].x - w.path[i - 1].x, w.path[i].z - w.path[i - 1].z);
                    const double fall = static_cast<double>(w.path[i - 1].level) - static_cast<double>(w.path[i].level);
                    GIANT_CHECK(run > 1.0 && fall >= 0.0);
                    // Never over where the ground put it, and cut no more than 4 m under: but for that, its kind's fall.
                    const double cut = static_cast<double>(laid[i - 1].level) - static_cast<double>(w.path[i - 1].level);
                    GIANT_CHECK(cut >= -1e-3 && cut <= 4.0 + 1e-3);
                    GIANT_CHECK(fall <= static_cast<double>(p.fall) * run + 1e-3 || cut > 4.0 - 1e-2);
                    eased += cut > 0.05 ? usize{1} : usize{0};
                    if (amplitude <= 14.0) deepest = std::max(deepest, cut);
                }
                GIANT_CHECK(f.dry("w") == 0);
                // Moved whole, and fitted to the ground again, it keeps that fall; with a look of its own it takes the ground's.
                GIANT_CHECK(f.run("edit_water_points", {{"name", "w"}, {"op", "shift"}, {"x", 3.0}, {"z", -2.0}}).ok);
                const world::Water moved = f.state.scene.water[0];
                for (usize i = 1; i < moved.path.size(); ++i) {
                    const double run = std::hypot(moved.path[i].x - moved.path[i - 1].x, moved.path[i].z - moved.path[i - 1].z);
                    const double fall = static_cast<double>(moved.path[i - 1].level) - static_cast<double>(moved.path[i].level);
                    GIANT_CHECK(fall >= 0.0 && fall <= std::max(static_cast<double>(p.fall) * run, 12.0) + 1e-3);
                }
            }
        }
    }
    std::printf("    %zu points eased under the ground's own level, on hills of 14 m by %.2f m at most\n", eased, deepest);
    GIANT_CHECK(eased > 20);
    // (A river of no kind keeps the ground's fall: only what is ready-made is eased.)
    Fixture f(14.0);
    GIANT_CHECK(f.run("place_water", {{"name", "plain"}, {"kind", "river"}, {"x", 5.0}, {"z", 5.0}}).ok);
    std::vector<world::RiverPoint> laid = f.state.scene.water[0].path;
    Fixture bare(14.0);
    world::lay_river(bare.state.scene.terrain, laid);
    for (usize i = 0; i < laid.size(); ++i) GIANT_CHECK(laid[i].level == f.state.scene.water[0].path[i].level);
}
