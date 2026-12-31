// Worlds streamed by cell: cells load around the camera, far ones unload,
// and edits are never lost by streaming.
#include "../src/road_edit.h"
#include "../src/road_kinds.h"
#include "../src/ui/placed_view.h"
#include "../src/editor_commands.h"
#include "../src/live_cells.h"
#include "../src/mesh_library.h"
#include "../src/people_state.h"
#include "../src/scatter_placer.h"
#include "../src/scene_render.h"
#include "../src/world_streaming.h"

#include "giant_test.h"

#include "giant/rhi/rhi.h"
#include "giant/world/ground_damage.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <string_view>

using namespace giant;
using namespace giant::editor;

namespace {

std::filesystem::path fresh_folder() {
    static std::atomic<int> n{0};
    const std::filesystem::path p = std::filesystem::temp_directory_path() /
                                    ("giant_world_test_" + std::to_string(std::chrono::steady_clock::now()
                                                                              .time_since_epoch()
                                                                              .count()) +
                                     "_" + std::to_string(n++));
    std::filesystem::remove_all(p);
    return p;
}

struct World {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    world::Scene scene;
    SceneFrame frame;
    WorldStreaming streaming;
    std::filesystem::path folder = fresh_folder();
    u64 generation = 1;

    World() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        streaming.settings.load_radius = 200.0;
        streaming.settings.unload_margin = 64.0;
        streaming.settings.unload_every = 1;
    }
    ~World() {
        std::error_code error;
        std::filesystem::remove_all(folder, error);
    }
    world::EntityId add(double x, double z, const char* name = "") {
        world::Entity e;
        e.name = name;
        e.transform.position = {x, 0.0, z};
        return scene.add(e);
    }
    void step(const DVec3& camera) {
        scene_frame(scene, *renderer, *meshes, frame);
        streaming.update(scene, generation, camera, frame);
    }
    // Until nothing is read, waiting or left to unload.
    void settle(double x, double z) {
        for (int i = 0; i < 50; ++i) {
            streaming.finish_reads();
            step({x, 10.0, z});
        }
    }
    void reopen() {
        ++generation;
        GIANT_CHECK(!streaming.open(folder, scene, generation).has_value());
    }
    usize named(const char* name) const {
        usize n = 0;
        for (const world::Entity& e : scene.entities()) n += e.name == name ? usize{1} : usize{0};
        return n;
    }
};

} // namespace

GIANT_TEST("world streaming: cells near the camera load, far ones unload") {
    World w;
    if (w.renderer == nullptr) return;
    const world::EntityId a = w.add(10.0, 10.0, "near");
    w.add(20.0, 30.0, "near");
    w.add(100.0, 10.0, "next");        // cell (1, 0)
    w.add(2570.0, 10.0, "far");        // cell (40, 0)
    w.add(2600.0, 20.0, "far");
    const auto saved = w.streaming.create(w.folder, w.scene, w.generation, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 3 && saved.cells == 3);
    GIANT_CHECK(std::filesystem::exists(w.folder / "world.json"));
    GIANT_CHECK(std::filesystem::exists(w.folder / "cells" / "40_0.cell.json"));

    w.reopen();
    GIANT_CHECK(w.scene.size() == 0 && w.scene.next_id() == 6);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 3 && w.named("near") == 2 && w.named("next") == 1);
    GIANT_CHECK(w.scene.find(a) != nullptr); // ids are the saved ones
    GIANT_CHECK(w.streaming.stats().loaded == 2 && w.streaming.stats().entities_loaded == 3);

    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.size() == 2 && w.named("far") == 2);
    GIANT_CHECK(w.streaming.stats().entities_unloaded == 3);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0);
}

GIANT_TEST("world streaming: cells play holds (something live in them) stay loaded however far the camera goes, and load") {
    World w;
    if (w.renderer == nullptr) return;
    const world::EntityId giant = w.add(10.0, 10.0, "giant");  // cell (0, 0)
    w.add(100.0, 10.0, "next");                                 // cell (1, 0)
    w.add(1290.0, 10.0, "over there");                          // cell (20, 0)
    w.add(2570.0, 10.0, "dungeon");                             // cell (40, 0)
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("giant") == 1 && w.named("next") == 1 && w.named("over there") == 0);

    // The giant walked to the next cell (its pose; the scene still keeps it at its start): play
    // holds both cells, and the camera goes down a dungeon far off.
    LivePoses walked;
    world::Transform pose;
    pose.position = {101.0, 0.0, 12.0};
    walked[giant] = pose;
    walked[999] = pose; // (not in the scene: holds nothing)
    std::unordered_set<world::CellCoord, world::CellCoordHash> live;
    const LiveSource lists[] = {{&walked, false}, {nullptr, true}};
    live_cells(w.scene, lists, nullptr, live);
    GIANT_CHECK(live.size() == 2 && live.contains({0, 0}) && live.contains({1, 0}));
    // One that goes places holds the cells round it too (the ground it steps onto next).
    const LiveSource travelling[] = {{&walked, true}};
    live_cells(w.scene, travelling, nullptr, live);
    GIANT_CHECK(live.size() == 9 && live.contains({0, 0}) && live.contains({2, 1}) && live.contains({0, -1}));
    live_cells(w.scene, lists, nullptr, live);
    w.streaming.set_held(live);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("giant") == 1 && w.named("next") == 1 && w.named("dungeon") == 1);
    GIANT_CHECK(w.streaming.stats().held == 2);

    // Something live rolled into a cell on disk, far from the camera: it loads (it has ground and things to hit).
    pose.position = {1290.0, 0.0, 12.0};
    walked[giant] = pose;
    live_cells(w.scene, lists, nullptr, live);
    w.streaming.set_held(live);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("over there") == 1 && w.named("next") == 0); // (no longer held: let go)

    // Play stopped (no poses): they all go as any far cell does. A cell with no file is never held.
    walked.clear();
    live_cells(w.scene, lists, nullptr, live);
    live.insert({-500, 7});
    w.streaming.set_held(live);
    GIANT_CHECK(w.streaming.held().empty());
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("giant") == 0 && w.named("over there") == 0 && w.named("dungeon") == 1);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0);

    // Persons are not kept in cells: their poses hold nothing.
    world::Entity person;
    person.person = 7;
    person.transform.position = {3000.0, 0.0, 0.0};
    const world::EntityId p = w.scene.add(person);
    walked[p] = pose;
    live_cells(w.scene, lists, nullptr, live);
    GIANT_CHECK(live.empty());

    // A body that settled a hair from where it came in (or bobs in place) holds nothing: it would
    // come back the same. Turned over in place, it does.
    w.settle(2570.0, 10.0);
    const world::EntityId crate = w.add(2575.0, 20.0, "crate");
    walked.clear();
    world::Transform settled = w.scene.find(crate)->transform;
    settled.position.y -= 0.01;
    walked[crate] = settled;
    live_cells(w.scene, lists, nullptr, live);
    GIANT_CHECK(live.empty());
    settled.rotation = {0.0f, 0.0f, 0.7071068f, 0.7071068f};
    walked[crate] = settled;
    live_cells(w.scene, lists, nullptr, live);
    GIANT_CHECK(live.size() == 1 && live.contains({40, 0}));

    // A broken house's loose pieces hold their cells, and the house's.
    walked.clear();
    LivePieces pieces;
    sim::PiecePose piece;
    piece.at.position = {2700.0, 0.0, 20.0}; // cell (42, 0)
    pieces[crate].push_back(piece);
    live_cells(w.scene, lists, &pieces, live);
    GIANT_CHECK(live.size() == 2 && live.contains({40, 0}) && live.contains({42, 0}));
    // One lying as the save has it holds nothing.
    live_cells(w.scene, lists, &pieces, live, [&](world::EntityId id) { return id == crate; });
    GIANT_CHECK(live.empty());
    // A charge planted on something, and where something burns.
    const LivePlace places[] = {{crate, {2700.0, 1.0, 20.0}}, {0, {-10.0, 0.0, 5.0}}, {0, {std::nan(""), 0.0, 0.0}}};
    hold_places(w.scene, places, live);
    GIANT_CHECK(live.size() == 3 && live.contains({40, 0}) && live.contains({42, 0}) && live.contains({-1, 0}));
}

GIANT_TEST("world streaming: cells with unsaved edits stay until saved") {
    World w;
    if (w.renderer == nullptr) return;
    const world::EntityId a = w.add(10.0, 10.0, "near");
    w.add(100.0, 10.0, "next");
    w.add(2570.0, 10.0, "far");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    w.scene.modify(a)->name = "edited";
    const world::EntityId fresh = w.add(30.0, 5.0, "new"); // same cell
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("edited") == 1 && w.named("new") == 1); // kept: unsaved
    GIANT_CHECK(w.named("next") == 0);                           // clean: unloaded
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    const auto saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("edited") == 0 && w.scene.size() == 1);

    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.find(a) != nullptr && w.scene.find(a)->name == "edited");
    GIANT_CHECK(w.scene.find(fresh) != nullptr);
    GIANT_CHECK(w.scene.next_id() > fresh);
}

GIANT_TEST("world streaming: an entity moved into a cell on disk keeps that cell's others") {
    World w;
    if (w.renderer == nullptr) return;
    const world::EntityId a = w.add(10.0, 10.0, "mover");
    const world::EntityId b = w.add(20.0, 10.0, "stayer");
    w.add(2570.0, 10.0, "far");
    w.add(2600.0, 20.0, "far");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 2);
    // Moved into cell (40, 0), on disk, and saved at once: the far file
    // gains the mover and keeps its two.
    w.scene.modify(a)->transform.position = {2580.0, 0.0, 30.0};
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    std::vector<world::Entity> far;
    std::string text;
    {
        // Closed again at once: Windows cannot replace a file that is open.
        std::ifstream file(w.folder / "cells" / "40_0.cell.json", std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    GIANT_CHECK(!world::load_cell(text, {40, 0}, far).has_value() && far.size() == 3);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.size() == 3 && w.named("mover") == 1 && w.named("far") == 2);
    GIANT_CHECK(std::filesystem::exists(w.folder / "cells" / "0_0.cell.json")); // the stayer's
    // Moved there unsaved, from near: the far cell loads at once to join it.
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 1);
    w.scene.modify(b)->transform.position = {2590.0, 0.0, 40.0};
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 4 && w.named("stayer") == 1 && w.named("far") == 2 && w.named("mover") == 1);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 2); // the far cell and the emptied near one
    const WorldStreaming::Saved last = w.streaming.save(w.scene, {});
    GIANT_CHECK(last.error.empty() && last.cells_removed == 1);
    GIANT_CHECK(!std::filesystem::exists(w.folder / "cells" / "0_0.cell.json"));
}

GIANT_TEST("world streaming: whole cells join the scene within the per-frame budget") {
    World w;
    if (w.renderer == nullptr) return;
    for (int i = 0; i < 30; ++i) w.add(1.0 + i, 1.0, "a");   // cell (0, 0)
    for (int i = 0; i < 30; ++i) w.add(65.0 + i, 1.0, "b");  // cell (1, 0)
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.streaming.settings.entities_per_frame = 40;
    w.step({10.0, 0.0, 10.0}); // starts both reads
    w.streaming.finish_reads();
    w.step({10.0, 0.0, 10.0});
    GIANT_CHECK(w.scene.size() == 30); // one cell: a second would pass the budget
    w.step({10.0, 0.0, 10.0});
    GIANT_CHECK(w.scene.size() == 60);
}

GIANT_TEST("world streaming: a bad cell file fails alone, and saving over it is refused") {
    World w;
    if (w.renderer == nullptr) return;
    w.add(10.0, 10.0, "good");
    w.add(100.0, 10.0, "bad");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    {
        std::ofstream broken(w.folder / "cells" / "1_0.cell.json", std::ios::binary | std::ios::trunc);
        broken << "{ not json";
    }
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("good") == 1 && w.scene.size() == 1 && w.streaming.stats().failed == 1);
    w.add(110.0, 10.0, "into the bad cell");
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.find("could not be read") != std::string::npos);
}

GIANT_TEST("world streaming: a world keeps its ground recipe; ground a step reaches that is not loaded is brought in first") {
    World w;
    if (w.renderer == nullptr) return;
    ai::CommandRegistry commands;
    EditorState state;
    state.world = &w.streaming;
    register_scene_commands(commands, state);
    register_terrain_commands(commands, state);
    const std::string folder = w.folder.generic_string();
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            w.streaming.finish_reads();
            scene_frame(state.scene, *w.renderer, *w.meshes, w.frame);
            w.streaming.update(state.scene, state.scene_generation, {10.0, 10.0, 10.0}, w.frame);
        }
    };
    GIANT_CHECK(commands.execute("create_terrain", {{"from", {0, 0}}, {"to", {63, 63}}, {"height", 2}}).ok);
    GIANT_CHECK(commands.execute("create_terrain", {{"from", {1280, 0}}, {"to", {1343, 63}}, {"height", 2}}).ok);
    GIANT_CHECK(commands.execute("save_world", {{"folder", folder}}).ok);
    ai::Json steps = ai::Json::array({{{"kind", "raise"}, {"amount", 3}, {"outline", {{0, 0}, {40, 0}, {40, 40}, {0, 40}}}}});
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", steps}}).ok);
    GIANT_CHECK(state.scene.terrain.height_at(20, 20).value() == 5.0 && w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("save_world").ok && !w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("open_world", {{"folder", folder}, {"discard_unsaved", true}}).ok);
    GIANT_CHECK(state.scene.recipe.steps.size() == 1 && state.scene.recipe.steps[0].outline.size() == 4);
    // The far tile is not loaded with the camera at the near one.
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({0, 0}) != nullptr && state.scene.terrain.find({20, 0}) == nullptr);
    GIANT_CHECK(w.streaming.ground_on_disk({20, 0}));
    // A name is no change to the ground: taken whatever is loaded.
    steps[0]["name"] = "knoll";
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", steps}}).ok && w.streaming.brought().empty());
    // A step lying everywhere reaches the far tile: nothing is changed, the tile is asked for, and
    // once it is in the same steps are taken, over both tiles.
    ai::Json wide = steps;
    wide.push_back({{"kind", "raise"}, {"amount", 10}});
    const auto loading = commands.execute("set_ground_recipe", {{"steps", wide}});
    GIANT_CHECK(!loading.ok && loading.error.rfind("loading ground", 0) == 0);
    GIANT_CHECK(state.scene.recipe.steps.size() == 1 && state.scene.terrain.height_at(20, 20).value() == 5.0);
    GIANT_CHECK(w.streaming.brought().contains({20, 0}));
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) != nullptr); // brought in, far from the camera, and kept
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok && w.streaming.brought().empty());
    GIANT_CHECK(state.scene.terrain.height_at(20, 20).value() == 15.0 && state.scene.terrain.height_at(1300, 20).value() == 12.0);
    // Saved, the far tile may go again, and comes back as it was left.
    GIANT_CHECK(commands.execute("save_world").ok);
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    // A step ending on the unloaded tile's edge reaches its first samples: asked for too.
    wide.push_back({{"kind", "raise"}, {"amount", 1}, {"outline", {{1200, 0}, {1280, 0}, {1280, 40}, {1200, 40}}}});
    GIANT_CHECK(!commands.execute("set_ground_recipe", {{"steps", wide}}).ok && w.streaming.brought().contains({20, 0}));
    frames(50);
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok);
    GIANT_CHECK(state.scene.terrain.height_at(1280, 20).value() == 13.0 && state.scene.terrain.height_at(1284, 20).value() == 12.0);
    // Pulled back one metre short: the step as it was still reached the tile's first samples, so
    // taking them back needs the tile too.
    wide[2]["outline"] = {{1200, 0}, {1279, 0}, {1279, 40}, {1200, 40}};
    GIANT_CHECK(commands.execute("save_world").ok);
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    GIANT_CHECK(!commands.execute("set_ground_recipe", {{"steps", wide}}).ok && w.streaming.brought().contains({20, 0}));
    frames(50);
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok);
    GIANT_CHECK(state.scene.terrain.height_at(1280, 20).value() == 12.0);
    // A step that never reached ground on disk is taken at once.
    GIANT_CHECK(commands.execute("save_world").ok);
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    wide.push_back({{"kind", "raise"}, {"amount", 1}, {"outline", {{100, 0}, {200, 0}, {200, 40}, {100, 40}}}});
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok);
    // Nor does one starting on the tile's far edge, one spacing short of its first sample: ask
    // for nothing (a cell's samples end a spacing before the next cell's).
    wide.push_back({{"kind", "raise"}, {"amount", 1}, {"outline", {{1344, 0}, {1400, 0}, {1400, 40}, {1344, 40}}}});
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok && w.streaming.brought().empty());
    // Asked for, then the world closed: nothing is asked for any more.
    ai::Json far = wide;
    far.push_back({{"kind", "raise"}, {"amount", 1}, {"outline", {{1290, 0}, {1300, 0}, {1300, 10}, {1290, 10}}}});
    GIANT_CHECK(!commands.execute("set_ground_recipe", {{"steps", far}}).ok && !w.streaming.brought().empty());
    // A call that ends any other way lets go of the ask (here: the same steps as now, a name changed).
    wide[0]["name"] = "hill";
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", wide}}).ok && w.streaming.brought().empty());
    GIANT_CHECK(!commands.execute("set_ground_recipe", {{"steps", far}}).ok && !w.streaming.brought().empty());
    GIANT_CHECK(commands.execute("open_world", {{"folder", folder}, {"discard_unsaved", true}}).ok);
    GIANT_CHECK(w.streaming.brought().empty());

    // What people do waits for its ground and is given again by itself, then what goes with it, each an undo step of its own.
    register_road_commands(commands, state);
    register_road_edit_commands(commands, state);
    frames(50);
    GroundWait& wait = state.ground_wait;
    const auto let = [&](int count) {
        for (int i = 0; i < count; ++i) {
            frames(1);
            wait.update(state, commands);
        }
    };
    const usize were = state.scene.recipe.steps.size();
    ai::Json with_road = ai::Json::parse(world::save_ground_recipe(state.scene.recipe));
    with_road.push_back({{"kind", "path"}, {"name", "far road"}, {"surface", "road"}, {"path", {{{"x", 1285}, {"z", 8}, {"width", 6}}, {{"x", 1335}, {"z", 8}, {"width", 6}}}}});
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    ai::CommandResult r = wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}});
    GIANT_CHECK(r.ok && r.value.value("waiting", false) && wait.waiting() && state.scene.recipe.steps.size() == were);
    // Its roadside goes with it. Any other edit of the ground meanwhile is refused, not lost in silence nor given to
    // steps it was not made on; what is not of the ground goes through.
    GIANT_CHECK(wait.after(state, commands, "dress_road", {{"name", "far road"}, {"style", "town"}}).ok);
    ai::Json other = with_road;
    other.back()["name"] = "another road";
    const u64 changes = commands.changes();
    r = wait.run(state, commands, "set_ground_recipe", {{"steps", other}});
    GIANT_CHECK(!r.ok && r.error.find("waiting") != std::string::npos && commands.changes() == changes);
    GIANT_CHECK(!wait.run(state, commands, "set_path", {{"name", "hill"}, {"wear", 0.1}}, {77, true}).ok && wait.waiting());
    GIANT_CHECK(wait.run(state, commands, "create_entity", {{"name", "meanwhile"}, {"position", {5, 0, 5}}}).ok && wait.waiting());
    let(80);
    GIANT_CHECK(!wait.waiting() && state.scene.recipe.steps.size() == were + 1 && w.streaming.brought().empty());
    if (state.scene.recipe.steps.size() == were + 1) {
        GIANT_CHECK(state.scene.recipe.steps.back().name == "far road" && !state.scene.recipe.steps.back().props.empty());
        for (int i = 0; i < 3; ++i) GIANT_CHECK(wait.run(state, commands, "undo", {}).ok);
    }
    GIANT_CHECK(state.scene.recipe.steps.size() == were && commands.execute("save_world").ok);
    // Undo while it waits takes that one back, not the one before it; what went with it goes too.
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}).ok && wait.waiting());
    GIANT_CHECK(wait.after(state, commands, "dress_road", {{"name", "far road"}, {"style", "town"}}).ok);
    const world::GroundRecipe as_was = state.scene.recipe;
    r = wait.run(state, commands, "undo", {});
    GIANT_CHECK(r.ok && r.value.value("dropped", "") == "set_ground_recipe" && !wait.waiting() && w.streaming.brought().empty());
    let(60);
    GIANT_CHECK(state.scene.recipe == as_was);
    // Something made meanwhile is undone before it: what waits stays, and goes at the next undo.
    GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}).ok && wait.waiting());
    GIANT_CHECK(wait.run(state, commands, "create_entity", {{"name", "after it"}, {"position", {5, 0, 5}}}).ok);
    const usize entities = state.scene.entities().size();
    GIANT_CHECK(wait.run(state, commands, "undo", {}).ok && wait.waiting() && state.scene.entities().size() == entities - 1);
    GIANT_CHECK(wait.run(state, commands, "undo", {}).value.value("dropped", "") == "set_ground_recipe" && !wait.waiting());
    // A copy that waits is picked once it is made, unless something else was picked meanwhile.
    add_road_kinds(state, commands);
    register_placed_commands(commands, state);
    {
        PlacedView view(commands, state);
        // (Its road ends just short of the far tile, the copy beside it reaches it.)
        ai::Json near_it = ai::Json::parse(world::save_ground_recipe(state.scene.recipe));
        near_it.push_back({{"kind", "path"}, {"name", "short of it"}, {"surface", "road"}, {"falloff", 2}, {"path", {{{"x", 1268}, {"z", 0}, {"width", 6}}, {{"x", 1268}, {"z", 60}, {"width", 6}}}}});
        GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", near_it}}).ok);
        for (const bool look_away : {false, true}) {
            GIANT_CHECK(commands.execute("save_world").ok);
            frames(50);
            GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
            const PlacedPick first{"road", "short of it", std::nullopt};
            state.placed_pick = first;
            view.copy_picked();
            view.begin_frame();
            GIANT_CHECK(wait.waiting() && state.placed_pick == first);
            if (look_away) state.placed_pick.reset();
            let(80);
            GIANT_CHECK(!wait.waiting() && state.scene.recipe.steps.size() == were + 2);
            view.begin_frame();
            GIANT_CHECK(look_away ? !state.placed_pick : state.placed_pick && state.placed_pick->name == state.scene.recipe.steps.back().name && !(state.placed_pick == first));
            GIANT_CHECK(wait.run(state, commands, "undo", {}).ok);
            view.begin_frame();
            GIANT_CHECK(!state.placed_pick);
        }
        GIANT_CHECK(wait.run(state, commands, "undo", {}).ok && state.scene.recipe.steps.size() == were);
        GIANT_CHECK(commands.execute("save_world").ok);
        frames(50);
    }
    // A drag keeps its last value only.
    for (const double z : {8.0, 12.0, 16.0}) {
        with_road.back()["path"][1]["z"] = z;
        GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}, {78, true}).ok && wait.waiting());
    }
    let(80);
    GIANT_CHECK(state.scene.recipe.steps.size() == were + 1 && state.scene.recipe.steps.back().path[1].z == 16.0);
    GIANT_CHECK(wait.run(state, commands, "undo", {}).ok);
    GIANT_CHECK(state.scene.recipe.steps.size() == were);
    // The recipe changed from elsewhere meanwhile: dropped, not given late. And given up by hand.
    GIANT_CHECK(commands.execute("save_world").ok);
    frames(50);
    GIANT_CHECK(state.scene.terrain.find({20, 0}) == nullptr);
    GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}).ok && wait.waiting());
    ai::Json renamed = ai::Json::parse(world::save_ground_recipe(state.scene.recipe));
    renamed[0]["name"] = "renamed meanwhile";
    GIANT_CHECK(commands.execute("set_ground_recipe", {{"steps", renamed}}).ok);
    let(60);
    GIANT_CHECK(!wait.waiting() && state.scene.recipe.steps.size() == were && state.scene.recipe.steps[0].name == "renamed meanwhile");
    GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}).ok && wait.waiting());
    wait.give_up(state);
    GIANT_CHECK(!wait.waiting() && w.streaming.brought().empty());
    // Another scene meanwhile: dropped.
    GIANT_CHECK(wait.run(state, commands, "set_ground_recipe", {{"steps", with_road}}).ok && wait.waiting());
    GIANT_CHECK(commands.execute("open_world", {{"folder", folder}, {"discard_unsaved", true}}).ok);
    let(60);
    GIANT_CHECK(!wait.waiting() && std::none_of(state.scene.recipe.steps.begin(), state.scene.recipe.steps.end(),
                                                [](const world::RecipeStep& step) { return step.name == "far road"; }));
    // Anything else goes straight through.
    GIANT_CHECK(!wait.run(state, commands, "select_nothing_such", {}).ok);
}

GIANT_TEST("world streaming: open_world and save_world commands") {
    World w;
    if (w.renderer == nullptr) return;
    ai::CommandRegistry commands;
    EditorState state;
    state.world = &w.streaming;
    register_scene_commands(commands, state);
    const std::string folder = w.folder.generic_string();
    GIANT_CHECK(!commands.execute("save_world").ok); // no world, no folder
    GIANT_CHECK(commands.execute("create_entity", {{"name", "x"}, {"position", {5, 0, 5}}}).ok);
    state.scene.player_start = world::PlayerStart{{1.0, 2.0, 3.0}, 10.0f}; // (a world made with one keeps it)
    state.scene.run.far_radius = 40000.0;
    const auto made = commands.execute("save_world", {{"folder", folder}});
    GIANT_CHECK(made.ok && made.value["cells_written"] == 1 && !w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(!commands.execute("save_world", {{"folder", folder + "_other"}}).ok);
    GIANT_CHECK(commands.execute("save_world").ok);
    // (A player start is the world's: unsaved it is a change, saved it comes back with the world.)
    GIANT_CHECK(!w.streaming.unsaved_settings(state.scene));
    state.scene.player_start = world::PlayerStart{{7.0, 3.0, -9.0}, 45.0f};
    GIANT_CHECK(w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("save_world").ok && !w.streaming.unsaved_settings(state.scene));
    // (A fall limit, the same.)
    state.scene.fall_limit = world::FallLimit{-55.5, 2.0f};
    GIANT_CHECK(w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("save_world").ok && !w.streaming.unsaved_settings(state.scene));
    state.scene.fall_limit->height = -56.0;
    GIANT_CHECK(w.streaming.unsaved_settings(state.scene));
    state.scene.fall_limit->height = -55.5;
    // (How much breaking makes, the same.)
    state.scene.destruction.dust = 0.5f;
    GIANT_CHECK(w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("save_world").ok && !w.streaming.unsaved_settings(state.scene));
    // (How it runs, the same.)
    state.scene.run.load_radius = 700.0;
    GIANT_CHECK(w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("save_world").ok && !w.streaming.unsaved_settings(state.scene));
    GIANT_CHECK(commands.execute("new_scene").ok && !state.scene.player_start && !state.scene.fall_limit && state.scene.destruction == world::Destruction{} && state.scene.run == world::RunSettings{});
    GIANT_CHECK(!commands.execute("save_world").ok); // the scene is not the world's now
    const auto opened = commands.execute("open_world", {{"folder", folder}, {"discard_unsaved", true}});
    GIANT_CHECK(opened.ok && opened.value["cells"] == 1);
    GIANT_CHECK((state.scene.player_start == world::PlayerStart{{7.0, 3.0, -9.0}, 45.0f}));
    GIANT_CHECK((state.scene.fall_limit == world::FallLimit{-55.5, 2.0f}));
    GIANT_CHECK(state.scene.destruction.dust == 0.5f && state.scene.destruction.chips == 1.0f);
    GIANT_CHECK(state.scene.run.load_radius == 700.0 && w.streaming.settings.load_radius == 700.0 && state.scene.run.far_radius == 40000.0);
    GIANT_CHECK(state.scene.size() == 0);
    const auto info = commands.execute("get_world");
    GIANT_CHECK(info.ok && info.value["open"] == true && info.value["active"] == true && info.value["cells"] == 1);
    GIANT_CHECK(commands.execute("set_world_streaming", {{"load_radius", 500}}).ok);
    GIANT_CHECK(w.streaming.settings.load_radius == 500.0);
    // How far plants are placed as instances (their far tiles past it): the placer's radius, where there is one.
    GIANT_CHECK(!commands.execute("set_world_streaming", {{"load_radius", 500}}).value.contains("scatter_radius"));
    ScatterPlacer placer;
    state.scatter = &placer;
    const auto reach = commands.execute("set_world_streaming", {{"scatter_radius", 384}});
    GIANT_CHECK(reach.ok && reach.value["scatter_radius"] == 384.0 && placer.radius == 384.0);
    GIANT_CHECK(commands.execute("set_world_streaming", {{"load_radius", 600}}).value["scatter_radius"] == 384.0);
    GIANT_CHECK(!commands.execute("set_world_streaming", {{"scatter_radius", 10}}).ok && placer.radius == 384.0);
    state.scatter = nullptr;
    GIANT_CHECK(!commands.execute("open_world", {{"folder", folder + "_missing"}}).ok);
}

namespace {
// The editor's state and commands, with frames built and streamed as main does.
struct Editor {
    World w;
    ai::CommandRegistry commands;
    EditorState state;
    Editor() {
        state.world = &w.streaming;
        register_scene_commands(commands, state);
        register_terrain_commands(commands, state);
        register_effects_commands(commands, state);
        register_cutscene_commands(commands, state);
        register_people_commands(commands, state);
    }
    bool run(const char* name, const ai::Json& args = ai::Json::object()) { return commands.execute(name, args).ok; }
    bool script(const char* name, const ai::Json& args = ai::Json::object()) { // outside the history
        ai::ExecuteOptions options;
        options.record_history = false;
        return commands.execute(name, args, options).ok;
    }
    void settle(double x, double z) {
        for (int i = 0; i < 50; ++i) {
            w.streaming.finish_reads();
            scene_frame(state.scene, *w.renderer, *w.meshes, w.frame);
            w.streaming.update(state.scene, state.scene_generation, {x, 10.0, z}, w.frame);
        }
    }
    std::string folder() const { return w.folder.generic_string(); }
};

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
}
} // namespace

GIANT_TEST("world streaming: undo and redo across new_scene never lose cell files") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}, {{"position", {70, 0, 5}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("new_scene"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("new_scene"));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.size() == 0); // paused: the scene is not the world's
    GIANT_CHECK(e.commands.undo());
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.size() == 2); // resumed
    // The world's scene comes back as it was left, cells loaded.
    GIANT_CHECK(e.commands.redo());
    GIANT_CHECK(e.commands.undo());
    GIANT_CHECK(e.state.scene.size() == 2);
    const auto saved = e.commands.execute("save_world");
    GIANT_CHECK(saved.ok && saved.value["cells_removed"] == 0 && saved.value["cells_written"] == 0 &&
                saved.value["cells"] == 2);
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.size() == 2);
    // open_world is undoable too.
    GIANT_CHECK(e.commands.undo() && e.state.scene.size() == 0 && !e.w.streaming.active(e.state.scene_generation));
}

GIANT_TEST("world streaming: an id two cell files share is loaded twice, under a new id") {
    World w;
    if (w.renderer == nullptr) return;
    w.add(10.0, 10.0, "a");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    write_file(w.folder / "cells" / "0_0.cell.json", R"({"format": "giant-cell", "version": 1, "cell": [0, 0],
        "entities": [{"id": 1, "name": "a1"}, {"id": 2, "name": "a2"}]})");
    write_file(w.folder / "cells" / "1_0.cell.json", R"({"format": "giant-cell", "version": 1, "cell": [1, 0],
        "entities": [{"id": 2, "name": "b2", "position": [70, 0, 5]}]})");
    write_file(w.folder / "world.json", R"({"format": "giant-world", "version": 1, "next_id": 2,
        "cells": [[0, 0], [1, 0], [2, 0]]})"); // a stale next id, and a cell whose file is gone
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 3 && w.named("a2") == 1 && w.named("b2") == 1);
    GIANT_CHECK(w.streaming.stats().ids_changed == 1 && w.streaming.stats().failed == 0);
    GIANT_CHECK(w.streaming.stats().cells == 2); // the missing file counts as an empty cell
    const world::EntityId fresh = w.add(20.0, 20.0, "new");
    GIANT_CHECK(fresh > 2);
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 4 && w.streaming.stats().ids_changed == 0);
}

GIANT_TEST("world streaming: saving merges a cell parsed but not yet added") {
    World w;
    if (w.renderer == nullptr) return;
    w.add(10.0, 10.0, "old");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.step({10.0, 10.0, 10.0}); // starts the read
    w.streaming.finish_reads(); // parsed, waiting for the next frame
    GIANT_CHECK(w.streaming.stats().waiting == 1 && w.scene.size() == 0);
    w.add(30.0, 30.0, "new"); // into that cell
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("old") == 1 && w.named("new") == 1);
}

GIANT_TEST("world streaming: commands guard what streaming cannot see") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_kit", {{"name", "hut"}, {"pieces", {{{"shape", "cube"}}}}}));
    GIANT_CHECK(e.run("create_entity", {{"shape", "kit"}, {"kit", "hut"}, {"position", {2570, 0, 5}}}));
    GIANT_CHECK(e.run("create_entity", {{"position", {5, 0, 5}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(!e.run("save_world", {{"folder", e.folder() + "_2"}})); // a world is open
    GIANT_CHECK(e.run("new_scene"));
    GIANT_CHECK(!e.run("save_world", {{"folder", e.folder() + "_2"}})); // still open, paused
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}})); // the world is open, its scene replaced
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}, {"discard_unsaved", true}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.size() == 1);
    GIANT_CHECK(e.run("delete_entities", {{"ids", {e.state.scene.entities()[0].id}}}));
    // The far cell places the kit, unseen: deleting it is refused.
    GIANT_CHECK(!e.run("delete_kit", {{"name", "hut"}}));
    // Unsaved edits: another open is refused unless they are given up.
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}, {"discard_unsaved", true}}));
    GIANT_CHECK(e.run("close_world"));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder() + "_2"}}));
    std::error_code error;
    std::filesystem::remove_all(e.folder() + "_2", error);
}

GIANT_TEST("world streaming: the people, their looks and places are the world's, whichever cells are loaded") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    world::PersonLook look;
    look.name = "villager";
    look.mesh = "./people/villager.glb"; // (not there: the world opens all the same, saying so)
    e.state.scene.person_looks.push_back(look);
    GIANT_CHECK(e.run("create_place", {{"name", "inn"}, {"position", {10, 0, 10}}, {"tags", {"home"}}}));
    // One near, one far beyond what is ever loaded here.
    GIANT_CHECK(e.run("create_people", {{"people", {{{"look", "villager"}, {"home", "inn"}},
                                                    {{"look", "villager"}, {"position", {90000, 0, -90000}}}}}}));
    GIANT_CHECK(e.run("remove_people", {{"ids", {1}}}));
    // (A behaviour had before the world is made goes into it with the rest.)
    GIANT_CHECK(e.run("set_behaviour", {{"name", "calm"}, {"states", {{{"name", "only"}, {"activity", "idle"}}}}}));
    GIANT_CHECK(e.run("set_person", {{"id", 2}, {"behaviour", "calm"}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(!e.w.streaming.unsaved_settings(e.state.scene));
    GIANT_CHECK(e.run("set_person", {{"id", 2}, {"yaw", 30.0}}));
    GIANT_CHECK(e.w.streaming.unsaved_settings(e.state.scene));
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}})); // unsaved people
    GIANT_CHECK(e.run("save_world") && !e.w.streaming.unsaved_settings(e.state.scene));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    const world::Scene& scene = e.state.scene;
    GIANT_CHECK(scene.places.size() == 1 && scene.places[0].name == "inn" && scene.person_looks.size() == 1);
    GIANT_CHECK(scene.person_looks[0].mesh == "people/villager.glb"); // spelt one way on opening
    GIANT_CHECK(scene.behaviours.size() == 1 && scene.behaviours[0].name == "calm" && scene.behaviours[0].states[0].own &&
                scene.people[0].behaviour == "calm");
    GIANT_CHECK(scene.people.size() == 1 && scene.people[0].id == 2 && scene.people[0].yaw == 30.0f &&
                scene.people[0].position.x == 90000.0);
    // The id taken out before the save is not given again.
    GIANT_CHECK(scene.next_person_id == 3 && !e.w.streaming.unsaved_settings(scene));
    // Roads are the world's too.
    world::Routes routes;
    routes.nodes = {{1, {0, 0, 0}}, {2, {90000, 0, 0}}};
    routes.links = {{1, 2, 4.0f, world::RouteKind::road}};
    routes.next_id = 3;
    e.state.scene.routes = routes;
    GIANT_CHECK(e.w.streaming.unsaved_settings(scene) && !e.run("open_world", {{"folder", e.folder()}}) && e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.routes == routes && !e.w.streaming.unsaved_settings(e.state.scene));
    // Routines are the world's too, and a person's among its fields.
    GIANT_CHECK(e.run("set_routine", {{"name", "day"}, {"entries", {{{"from", 7.5}, {"activity", "work"}, {"at", "tag"}, {"name", "work"}},
                                                                     {{"from", 21}, {"activity", "sleep"}, {"at", "home"}}}}}));
    GIANT_CHECK(e.w.streaming.unsaved_settings(scene) && !e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("set_person", {{"id", 2}, {"routine", "day"}}) && e.run("save_world"));
    GIANT_CHECK(!e.w.streaming.unsaved_settings(scene));
    const std::vector<world::Routine> kept = scene.routines;
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(kept.size() == 1 && scene.routines == kept && scene.people[0].routine == "day" &&
                !e.w.streaming.unsaved_settings(scene));
    // Behaviours likewise.
    GIANT_CHECK(e.run("set_behaviour", {{"name", "wary"},
                                        {"states", {{{"name", "day"}, {"transitions", {{{"to", "hide"}, {"when", {{{"is", "alarm_over"}, {"value", 0.5}}}}}}}},
                                                    {{"name", "hide"}, {"activity", "hide"}, {"at", "home"}, {"speed", 4.0}}}}}));
    GIANT_CHECK(e.w.streaming.unsaved_settings(scene) && !e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("set_person", {{"id", 2}, {"behaviour", "wary"}}) && e.run("save_world"));
    GIANT_CHECK(!e.w.streaming.unsaved_settings(scene));
    const std::vector<world::Behaviour> behaved = scene.behaviours;
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(behaved.size() == 2 && scene.behaviours == behaved && scene.people[0].behaviour == "wary" &&
                scene.people[0].routine == "day" && !e.w.streaming.unsaved_settings(scene));
    // A person made and undone leaves its id used (the world then has that to save).
    GIANT_CHECK(e.run("create_people", {{"people", {{{"look", "villager"}, {"home", "inn"}}}}}) && e.commands.undo());
    GIANT_CHECK(scene.people.size() == 1 && scene.next_person_id == 4 && e.w.streaming.unsaved_settings(scene));
}

GIANT_TEST("world streaming: entities standing for people are not the cells': not saved, not unsaved edits") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    PeopleState people;
    e.state.people = &people;
    world::PersonLook look;
    look.name = "villager";
    look.mesh = "people/villager.glb";
    e.state.scene.person_looks.push_back(look);
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"name", "post"}, {"position", {5, 0, 5}}}}}}));
    GIANT_CHECK(e.run("create_people", {{"people", {{{"look", "villager"}, {"position", {8, 0, 8}}},
                                                    {{"look", "villager"}, {"position", {70, 0, 8}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    const DVec3 camera{10.0, 10.0, 10.0};
    people.update(e.state.scene, camera, &e.w.streaming);
    e.settle(10.0, 10.0);
    GIANT_CHECK(people.stats().embodied == 1 && e.state.scene.size() == 2);
    // One stands in the post's cell, one could stand in a cell with no file: neither is an edit.
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 0);
    people.settings.embody_distance = 100.0f;
    people.settings.release_distance = 100.0f;
    people.update(e.state.scene, camera, &e.w.streaming);
    e.settle(10.0, 10.0);
    GIANT_CHECK(people.stats().embodied == 2 && e.state.scene.size() == 3 && e.w.streaming.unsaved_cells(e.state.scene) == 0);
    const auto saved = e.commands.execute("save_world");
    GIANT_CHECK(saved.ok && saved.value["cells_written"] == 0 && saved.value["cells"] == 1);
    GIANT_CHECK(e.w.streaming.index().next_id == 2); // the post's alone: people's entities use none of the scene's ids
    // Opened again: the post alone comes from the files; the people are made again by their keeper.
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.size() == 1 && e.state.scene.people.size() == 2);
    people.update(e.state.scene, camera, &e.w.streaming);
    GIANT_CHECK(e.state.scene.size() == 3 && people.stats().embodied == 2);
}

GIANT_TEST("world streaming: a moved entity survives undo and redo of new_scene once, not twice") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"name", "a"}, {"position", {10, 0, 10}}},
                                                        {{"name", "b"}, {"position", {100, 0, 10}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    world::EntityId a = 0;
    for (const auto& x : e.state.scene.entities()) a = x.name == "a" ? x.id : a;
    GIANT_CHECK(e.run("set_entity", {{"id", a}, {"position", {110, 0, 10}}})); // into b's cell
    GIANT_CHECK(e.run("new_scene"));
    GIANT_CHECK(e.commands.undo() && e.commands.redo() && e.commands.undo());
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(!std::filesystem::exists(e.w.folder / "cells" / "0_0.cell.json")); // emptied
    e.settle(10.0, 10.0);
    usize as = 0;
    for (const auto& x : e.state.scene.entities()) as += x.name == "a" ? usize{1} : usize{0};
    GIANT_CHECK(as == 1 && e.w.streaming.stats().ids_changed == 0);
}

GIANT_TEST("world streaming: ids saved since never go out again after undo and redo of open_world") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    const ai::CommandResult made = e.commands.execute("create_entity", {{"name", "B"}, {"position", {20, 0, 20}}});
    GIANT_CHECK(made.ok);
    const world::EntityId b = made.value["id"];
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.commands.undo());                      // B goes (unsaved: its file still has it)
    GIANT_CHECK(e.commands.undo() && e.commands.redo()); // out of the world and back
    const ai::CommandResult next = e.commands.execute("create_entity", {{"name", "C"}, {"position", {30, 0, 30}}});
    GIANT_CHECK(next.ok);
    const world::EntityId c = next.value["id"];
    e.settle(10.0, 10.0);
    GIANT_CHECK(c > b && e.state.scene.find(b) == nullptr && e.state.scene.find(c) != nullptr);
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1); // B's removal, C's arrival
}

GIANT_TEST("world streaming: cells near the camera are read before cells left behind") {
    World w;
    if (w.renderer == nullptr) return;
    for (int z = -3; z <= 3; ++z)
        for (int x = -3; x <= 3; ++x) w.add(x * 64.0 + 10.0, z * 64.0 + 10.0, "home");
    w.add(20005.0, 10.0, "far");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.streaming.settings.reads_in_flight = 1;
    w.step({0.0, 10.0, 0.0});
    for (int i = 0; i < 3; ++i) {
        w.streaming.finish_reads();
        w.step({20005.0, 10.0, 10.0});
    }
    GIANT_CHECK(w.named("far") == 1);
}

GIANT_TEST("world streaming: a loading screen's extra readers bring in the same world") {
    World w;
    if (w.renderer == nullptr)
        return;
    for (int z = -2; z <= 2; ++z)
        for (int x = -2; x <= 2; ++x)
            w.add(x * 64.0 + 10.0, z * 64.0 + 10.0, "home");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    // The one reader alone hands nothing to the others...
    w.reopen();
    w.streaming.settings.reads_in_flight = 64;
    w.settle(0.0, 0.0);
    GIANT_CHECK(w.named("home") == 25 && w.streaming.handed_to_more_readers() == 0);
    // ...and with three more, three reads in four go to them, and every cell arrives once.
    w.reopen();
    w.streaming.settings.more_readers = 3;
    w.step({0.0, 10.0, 0.0});
    GIANT_CHECK(w.streaming.stats().reading == 25 && w.streaming.handed_to_more_readers() == 18);
    w.settle(0.0, 0.0);
    const u64 handed = w.streaming.handed_to_more_readers();
    GIANT_CHECK(w.named("home") == 25 && handed == 18);
    // Back in play, the reads are the one reader's again.
    w.reopen();
    w.streaming.settings.more_readers = 0;
    w.settle(0.0, 0.0);
    GIANT_CHECK(w.named("home") == 25 && w.streaming.handed_to_more_readers() == handed);
}

GIANT_TEST("more workers: a loading screen's threads take their share of the turns, and none in play") {
    MoreWorkers more;
    GIANT_CHECK(more.next(0, 2) == nullptr && more.handed() == 0); // play: the system's own, always
    std::atomic<u32> ran{0};
    u32 own = 0;
    for (int i = 0; i < 50; ++i) {
        if (JobSystem* jobs = more.next(3, 2)) {
            jobs->submit(more.group(), [&ran] { ++ran; });
        } else {
            ++own;
        }
    }
    more.wait();
    GIANT_CHECK(own == 20 && more.handed() == 30 && ran == 30); // two turns in five are the system's
    GIANT_CHECK(more.next(MoreWorkers::k_most + 50, 1) != nullptr); // (turn 50 of 1 + k_most: theirs; no more than k_most are started)
    GIANT_CHECK(more.next(0, 2) == nullptr && more.handed() == 31); // play again
    GIANT_CHECK(MoreWorkers::for_loading() >= 1 && MoreWorkers::for_loading() <= MoreWorkers::k_most);
}

namespace {
usize count_named(const world::Scene& scene, const char* name) {
    usize n = 0;
    for (const world::Entity& e : scene.entities()) n += e.name == name ? usize{1} : usize{0};
    return n;
}
} // namespace

GIANT_TEST("world streaming: a cell saved after open_world survives undo and redo of open_world") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.run("create_entity", {{"name", "C"}, {"position", {100, 0, 10}}})); // new cell (1, 0)
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.commands.undo());                      // C leaves the scene, not the file
    GIANT_CHECK(e.commands.undo() && e.commands.redo()); // out of the world and back
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.w.streaming.stats().cells == 2 && count_named(e.state.scene, "C") == 0);
    GIANT_CHECK(e.commands.redo()); // C again
    GIANT_CHECK(count_named(e.state.scene, "C") == 1);
    GIANT_CHECK(e.run("create_entity", {{"name", "D"}, {"position", {110, 0, 10}}}));
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(count_named(e.state.scene, "C") == 1 && count_named(e.state.scene, "D") == 1);
}

GIANT_TEST("world streaming: redoing an entity saved elsewhere since does not copy it") {
    for (const bool swap : {true, false}) {
        Editor e;
        if (e.w.renderer == nullptr) return;
        GIANT_CHECK(e.run("create_entities", {{"entities", {{{"name", "a"}, {"position", {10, 0, 10}}},
                                                            {{"name", "b"}, {"position", {100, 0, 10}}}}}}));
        GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(10.0, 10.0);
        const ai::CommandResult made = e.commands.execute("create_entity", {{"name", "X"}, {"position", {20, 0, 10}}});
        GIANT_CHECK(made.ok);
        const world::EntityId x = made.value["id"];
        GIANT_CHECK(e.run("save_world"));
        GIANT_CHECK(e.run("set_entity", {{"id", x}, {"position", {110, 0, 10}}})); // into b's cell
        GIANT_CHECK(e.run("save_world"));
        if (swap) {
            GIANT_CHECK(e.commands.undo() && e.commands.undo()); // the move, the create
            GIANT_CHECK(e.commands.undo() && e.commands.redo()); // open_world
        } else {
            e.settle(5000.0, 10.0); // every cell unloads
            GIANT_CHECK(e.state.scene.size() == 0);
            GIANT_CHECK(e.commands.undo() && e.commands.undo());
        }
        GIANT_CHECK(e.commands.redo()); // the create: X back in cell (0, 0), its file in (1, 0)
        e.settle(10.0, 10.0);
        GIANT_CHECK(count_named(e.state.scene, "X") == 1 && e.w.streaming.stats().ids_changed == 0);
    }
}

GIANT_TEST("world streaming: a world made from a new scene keeps streaming across its undo and redo") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("new_scene"));
    GIANT_CHECK(e.run("create_entity", {{"name", "a"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.commands.undo() && e.commands.undo()); // the create, new_scene
    GIANT_CHECK(e.commands.redo() && e.commands.redo());
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.w.streaming.active(e.state.scene_generation));
    GIANT_CHECK(count_named(e.state.scene, "a") == 1);
    GIANT_CHECK(e.run("create_entity", {{"name", "b"}, {"position", {20, 0, 10}}}));
    GIANT_CHECK(e.run("save_world"));
}

GIANT_TEST("world streaming: a scene a script put there is never kept as an undo step's") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.run("create_entity", {{"name", "two"}, {"position", {20, 0, 10}}})); // unsaved
    GIANT_CHECK(e.script("new_scene"));
    GIANT_CHECK(e.script("create_entity", {{"name", "s"}}));
    GIANT_CHECK(e.commands.undo() && e.commands.undo()); // two (not this scene's: nothing), open_world
    GIANT_CHECK(e.commands.redo() && e.commands.redo()); // open_world, two
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.w.streaming.active(e.state.scene_generation));
    GIANT_CHECK(count_named(e.state.scene, "one") == 1 && count_named(e.state.scene, "two") == 1 &&
                count_named(e.state.scene, "s") == 0);
}

GIANT_TEST("world streaming: a save the stored bookkeeping does not know of is merged, not lost") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.run("create_entity", {{"name", "two"}, {"position", {20, 0, 10}}}));
    GIANT_CHECK(e.run("create_entity", {{"name", "far"}, {"position", {150, 0, 10}}})); // a new cell
    GIANT_CHECK(e.run("save_world"));
    // A script replaces the world's scene, so the open_world step keeps its
    // world side from before the save.
    GIANT_CHECK(e.script("new_scene"));
    GIANT_CHECK(e.commands.undo() && e.commands.undo()); // far, two: not this scene's
    GIANT_CHECK(e.commands.undo() && e.commands.redo()); // open_world
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.w.streaming.active(e.state.scene_generation) && e.w.streaming.stats().cells == 2);
    // That side held no cells yet, so every cell is read as it is now,
    // the new one included: nothing saved is lost or copied.
    GIANT_CHECK(count_named(e.state.scene, "one") == 1 && count_named(e.state.scene, "far") == 1 &&
                count_named(e.state.scene, "two") == 1);
    GIANT_CHECK(e.commands.redo() && e.commands.redo());
    GIANT_CHECK(count_named(e.state.scene, "two") == 1 && count_named(e.state.scene, "far") == 1);
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(count_named(e.state.scene, "one") == 1 && count_named(e.state.scene, "two") == 1 &&
                count_named(e.state.scene, "far") == 1 && e.w.streaming.stats().ids_changed == 0);
}

GIANT_TEST("world streaming: redo of new_scene after a script's new_scene gives back the user's scene") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "p"}}));
    GIANT_CHECK(e.run("new_scene"));
    GIANT_CHECK(e.run("create_entity", {{"name", "n"}}));
    GIANT_CHECK(e.script("new_scene"));
    GIANT_CHECK(e.script("create_entity", {{"name", "s"}}));
    GIANT_CHECK(e.commands.undo() && e.commands.undo()); // n (not this scene's), new_scene
    GIANT_CHECK(count_named(e.state.scene, "p") == 1);
    GIANT_CHECK(e.commands.redo() && e.commands.redo()); // new_scene, n
    GIANT_CHECK(count_named(e.state.scene, "n") == 1 && count_named(e.state.scene, "s") == 0);
}

namespace {
// How many entities named `name` the world's cell files hold, in all.
usize in_files(const std::filesystem::path& folder, const char* name) {
    usize n = 0;
    for (const auto& f : std::filesystem::directory_iterator(folder / "cells")) {
        if (!f.is_regular_file()) continue;
        std::string text;
        {
            std::ifstream in(f.path(), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const std::string stem = f.path().filename().string(); // "<x>_<z>.cell.json"
        i32 x = 0, z = 0;
        const char* end = stem.data() + stem.size();
        const auto [after_x, x_error] = std::from_chars(stem.data(), end, x);
        if (x_error != std::errc{} || after_x == end || *after_x != '_') continue;
        const auto [after_z, z_error] = std::from_chars(after_x + 1, end, z);
        if (z_error != std::errc{} || std::string_view(after_z, end) != ".cell.json") continue;
        std::vector<world::Entity> entities;
        if (world::load_cell(text, {x, z}, entities).has_value()) continue;
        for (const world::Entity& e : entities) n += e.name == name ? usize{1} : usize{0};
    }
    return n;
}
ai::ExecuteOptions unrecorded() {
    ai::ExecuteOptions options;
    options.record_history = false;
    return options;
}
} // namespace

GIANT_TEST("world streaming: an id one undo side holds is never handed out by another") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    const ai::CommandResult z = e.commands.execute("create_entity", {{"name", "Z"}, {"position", {20, 0, 10}}});
    GIANT_CHECK(z.ok);
    GIANT_CHECK(e.run("new_scene") && e.commands.undo()); // the world side, with Z, kept by new_scene's step
    GIANT_CHECK(e.script("new_scene"));
    GIANT_CHECK(e.commands.undo() && e.commands.undo()); // Z (not this scene's), open_world
    GIANT_CHECK(e.commands.redo());                      // open_world: its side as opened
    e.settle(10.0, 10.0);
    const ai::CommandResult q =
        e.commands.execute("create_entity", {{"name", "Q"}, {"position", {100, 0, 10}}}, unrecorded());
    GIANT_CHECK(q.ok && q.value["id"] != z.value["id"]);
    GIANT_CHECK(e.script("save_world") && e.script("new_scene"));
    GIANT_CHECK(e.commands.redo() && e.commands.redo() && e.commands.undo()); // the world side with Z
    e.settle(10.0, 10.0);
    GIANT_CHECK(count_named(e.state.scene, "Z") == 1 && count_named(e.state.scene, "Q") == 1);
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(in_files(e.w.folder, "Q") == 1 && in_files(e.w.folder, "Z") == 1);
}

GIANT_TEST("world streaming: an entity put back away from the file it was saved to leaves that file") {
    for (const double to : {110.0, 3000.0}) {
        Editor e;
        if (e.w.renderer == nullptr) return;
        GIANT_CHECK(e.run("create_entity", {{"name", "a"}, {"position", {10, 0, 10}}}));
        GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(10.0, 10.0);
        const ai::CommandResult made = e.commands.execute("create_entity", {{"name", "X"}, {"position", {20, 0, 10}}});
        GIANT_CHECK(made.ok && e.run("save_world"));
        GIANT_CHECK(e.run("set_entity", {{"id", made.value["id"]}, {"position", {to, 0, 10}}}));
        GIANT_CHECK(e.run("save_world"));
        e.settle(9000.0, 10.0); // every cell unloads
        GIANT_CHECK(e.state.scene.size() == 0);
        GIANT_CHECK(e.commands.undo() && e.commands.undo()); // the move, the create: nothing loaded to change
        GIANT_CHECK(e.commands.redo());                      // the create: X back at (20, 10)
        GIANT_CHECK(e.run("save_world"));                    // before X's last cell loads
        GIANT_CHECK(in_files(e.w.folder, "X") == 1);
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(to, 10.0);
        e.settle(10.0, 10.0);
        GIANT_CHECK(count_named(e.state.scene, "X") == 1 && e.w.streaming.stats().ids_changed == 0);
    }
}

GIANT_TEST("world streaming: a loaded cell written since the stored bookkeeping is merged again") {
    for (const bool save_at_once : {false, true}) {
        Editor e;
        if (e.w.renderer == nullptr) return;
        GIANT_CHECK(e.run("create_entity", {{"name", "one"}, {"position", {10, 0, 10}}}));
        GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(10.0, 10.0);
        GIANT_CHECK(e.run("new_scene") && e.commands.undo()); // the world side kept, its cell loaded
        GIANT_CHECK(e.commands.execute("create_entity", {{"name", "two"}, {"position", {20, 0, 10}}}, unrecorded()).ok);
        GIANT_CHECK(e.script("save_world") && e.script("new_scene"));
        GIANT_CHECK(e.commands.redo() && e.commands.undo()); // that side, from before "two" was saved
        if (save_at_once) {
            GIANT_CHECK(e.run("save_world"));
        } else {
            e.settle(10.0, 10.0);
            GIANT_CHECK(count_named(e.state.scene, "one") == 1 && count_named(e.state.scene, "two") == 1);
        }
        GIANT_CHECK(in_files(e.w.folder, "one") == 1 && in_files(e.w.folder, "two") == 1);
    }
}

GIANT_TEST("world streaming: a save cut short keeps the bookkeeping true to the files") {
    for (const bool swap : {false, true}) {
        Editor e;
        if (e.w.renderer == nullptr) return;
        GIANT_CHECK(e.run("create_entities", {{"entities", {{{"name", "one"}, {"position", {10, 0, 10}}},
                                                            {{"name", "x"}, {"position", {20, 0, 10}}},
                                                            {{"name", "e"}, {"position", {140, 0, 10}}}}}}));
        GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(10.0, 10.0);
        world::EntityId x = 0, far = 0;
        for (const world::Entity& en : e.state.scene.entities()) {
            if (en.name == "x") x = en.id;
            if (en.name == "e") far = en.id;
        }
        if (swap) GIANT_CHECK(e.run("new_scene") && e.commands.undo()); // the world side kept: one and x
        // Removing the far cell's file fails: it is now a folder with something in it.
        const std::filesystem::path stuck = e.w.folder / "cells" / "2_0.cell.json";
        std::filesystem::remove(stuck);
        std::filesystem::create_directories(stuck / "keep");
        const ai::Json ids = {x, far};
        if (swap) {
            GIANT_CHECK(e.script("delete_entities", {{"ids", ids}}));
        } else {
            GIANT_CHECK(e.run("delete_entities", {{"ids", ids}}));
        }
        GIANT_CHECK(!e.run("save_world")); // cell (0, 0) is written without x, then it stops
        if (swap) {
            GIANT_CHECK(e.script("new_scene"));
            GIANT_CHECK(e.commands.redo() && e.commands.undo()); // the world side, x in it
        } else {
            GIANT_CHECK(e.commands.undo()); // the delete
        }
        GIANT_CHECK(count_named(e.state.scene, "x") == 1 && e.w.streaming.unsaved_cells(e.state.scene) >= 1);
        e.settle(5000.0, 10.0); // x's cell differs from its file: it stays
        e.settle(10.0, 10.0);
        GIANT_CHECK(count_named(e.state.scene, "x") == 1);
        std::filesystem::remove_all(stuck);
    }
}

GIANT_TEST("world streaming: a cell an entity left, emptied by a save mid-read, stays gone") {
    for (const bool missing : {false, true}) {
        Editor e;
        if (e.w.renderer == nullptr) return;
        GIANT_CHECK(e.run("create_entity", {{"name", "a"}, {"position", {10, 0, 10}}}));
        GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
        GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
        e.settle(10.0, 10.0);
        const ai::CommandResult made = e.commands.execute("create_entity", {{"name", "X"}, {"position", {20, 0, 10}}});
        GIANT_CHECK(made.ok && e.run("save_world"));
        GIANT_CHECK(e.run("set_entity", {{"id", made.value["id"]}, {"position", {110, 0, 10}}})); // cell (1, 0)
        GIANT_CHECK(e.run("save_world"));
        e.settle(9000.0, 10.0);
        GIANT_CHECK(e.commands.undo() && e.commands.undo() && e.commands.redo()); // X back in (0, 0)
        if (missing) {
            // Its old cell's file removed by hand: taken as empty, not a reason to refuse.
            std::filesystem::remove(e.w.folder / "cells" / "1_0.cell.json");
        } else {
            // One frame starts reading both cells; the save finds (1, 0) parsed.
            scene_frame(e.state.scene, *e.w.renderer, *e.w.meshes, e.w.frame);
            e.w.streaming.update(e.state.scene, e.state.scene_generation, {110.0, 10.0, 10.0}, e.w.frame);
        }
        const ai::CommandResult saved = e.commands.execute("save_world");
        GIANT_CHECK(saved.ok);
        GIANT_CHECK(!std::filesystem::exists(e.w.folder / "cells" / "1_0.cell.json"));
        e.settle(110.0, 10.0);
        GIANT_CHECK(count_named(e.state.scene, "X") == 1 && e.w.streaming.stats().ids_changed == 0);
        GIANT_CHECK(e.w.streaming.stats().cells == 1 && e.w.streaming.stats().loaded == 1);
        GIANT_CHECK(e.run("save_world") && in_files(e.w.folder, "X") == 1);
    }
}

GIANT_TEST("world streaming: ids seen in one world do not carry into the next") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    ai::Json many = ai::Json::array();
    for (int i = 0; i < 40; ++i) many.push_back({{"position", {10.0 + i, 0.0, 10.0}}});
    GIANT_CHECK(e.run("create_entities", {{"entities", many}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world"));
    World other; // a second world folder, one entity
    other.add(10.0, 10.0, "b");
    GIANT_CHECK(other.streaming.create(other.folder, other.scene, other.generation, {}).error.empty());
    other.streaming.close();
    GIANT_CHECK(e.run("open_world", {{"folder", other.folder.generic_string()}}));
    GIANT_CHECK(e.state.scene.next_id() == 2);
}

namespace {
world::Terrain::Heights ramp(u32 samples, float base) {
    world::Terrain::Heights h(usize{samples} * samples);
    for (usize k = 0; k < h.size(); ++k) h[k] = base + 0.25f * static_cast<float>(k % 7) - 0.1f * static_cast<float>(k / 97);
    return h;
}
} // namespace

GIANT_TEST("world streaming: terrain tiles are saved in their cell's file and stream with it") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(16);
    w.scene.terrain.material.roughness = 0.5f;
    w.scene.terrain.set({0, 0}, ramp(16, 1.0f));
    w.scene.terrain.set({1, 0}, ramp(16, 2.0f));
    w.scene.terrain.set({40, 0}, ramp(16, 3.0f));
    w.add(100.0, 10.0, "next"); // cell (1, 0): entities and a tile in one file
    const world::Terrain made = w.scene.terrain;
    const auto saved = w.streaming.create(w.folder, w.scene, w.generation, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 3 && saved.cells == 3);
    GIANT_CHECK(w.streaming.stats().ground == 3 && w.streaming.ground_samples() == 16u);

    w.reopen();
    GIANT_CHECK(w.scene.terrain.empty() && w.scene.terrain.samples() == 16);
    GIANT_CHECK(w.scene.terrain.material.roughness == 0.5f);
    GIANT_CHECK(w.streaming.index().terrain_cells.size() == 3);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 2 && w.named("next") == 1);
    GIANT_CHECK(*w.scene.terrain.find({0, 0}) == *made.find({0, 0})); // bit for bit
    GIANT_CHECK(*w.scene.terrain.find({1, 0}) == *made.find({1, 0}));
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0 && w.streaming.stats().tiles_loaded == 2);

    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 1 && *w.scene.terrain.find({40, 0}) == *made.find({40, 0}));
    GIANT_CHECK(w.scene.size() == 0 && w.streaming.stats().tiles_unloaded == 2);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0);
    // Nothing changed: a save writes no cell.
    const auto again = w.streaming.save(w.scene, {});
    GIANT_CHECK(again.error.empty() && again.cells_written == 0 && again.cells_removed == 0);
}

GIANT_TEST("world streaming: ground dented in play streams out with its cell and comes back dented; it keeps no chunk in") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(16);
    w.scene.terrain.set({0, 0}, ramp(16, 1.0f));
    w.scene.terrain.set({1, 0}, ramp(16, 2.0f));   // the same far-ground chunk
    w.scene.terrain.set({40, 0}, ramp(16, 3.0f));
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 2);
    world::GroundDamage play;
    world::Dent d;
    d.radius = 6.0;
    d.depth = 2.0f;
    std::vector<world::CellCoord> changed;
    play.dent(w.scene.terrain, d, 30.0, 30.0, changed);
    GIANT_CHECK(changed.size() == 1);
    const world::Terrain::Heights dented = *w.scene.terrain.find({0, 0});
    // Without the hooks a dent is an edit: its tile, and its chunk's others, stay.
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.find({0, 0}) != nullptr && w.scene.terrain.find({1, 0}) != nullptr);
    // With them (main's: PhysicsState's), both go; the dents are kept aside.
    w.streaming.ground_can_go = [&play](const world::Terrain& t, world::CellCoord c, u64 v) {
        const std::optional<u64> under = play.under(t, c);
        return under && *under == v;
    };
    w.streaming.ground_go = [&play](world::Terrain& t, world::CellCoord c) { play.send_away(t, c); };
    w.streaming.ground_back = [&play](world::Terrain& t, world::CellCoord c) { play.bring_back(t, c); };
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 1 && w.scene.terrain.find({40, 0}) != nullptr);
    GIANT_CHECK(play.away_tiles() == 1 && w.streaming.unsaved_cells(w.scene) == 0);
    // Back: dented again, bit for bit; the other tile as its file has it.
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 2 && *w.scene.terrain.find({0, 0}) == dented);
    GIANT_CHECK(play.away_tiles() == 0 && play.under(w.scene.terrain, {0, 0}).has_value());
    // The files never had the dents: a save with them lifted (as GroundAsSaved does) writes nothing.
    play.lift(w.scene.terrain);
    const auto none = w.streaming.save(w.scene, {});
    GIANT_CHECK(none.error.empty() && none.cells_written == 0);
    play.put_back(w.scene.terrain);
    GIANT_CHECK(*w.scene.terrain.find({0, 0}) == dented);
    // A dent over a sculpt not saved yet is an edit still: the tile stays (the file is older than both).
    (*w.scene.terrain.modify({1, 0}))[3] = 9.0f;
    play.dent(w.scene.terrain, d, 94.0, 30.0, changed);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.find({1, 0}) != nullptr && w.scene.terrain.find({0, 0}) != nullptr);
    play.restore(w.scene.terrain);
}

GIANT_TEST("world streaming: an edited tile stays loaded until saved; a cell left without ground loses its file") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(8);
    w.scene.terrain.set({0, 0}, ramp(8, 1.0f));
    w.scene.terrain.set({1, 0}, ramp(8, 2.0f));
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 2);
    (*w.scene.terrain.modify({0, 0}))[5] = 9.5f;
    GIANT_CHECK(w.scene.terrain.remove({1, 0}).has_value());
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 2);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 1); // the edited tile stays; nothing to unload in (1, 0)
    const auto saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1 && saved.cells_removed == 1 && saved.cells == 1);
    GIANT_CHECK(!std::filesystem::exists(w.folder / "cells" / "1_0.cell.json"));
    GIANT_CHECK(w.streaming.stats().ground == 1 && w.streaming.index().terrain_cells.size() == 1);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.empty()); // saved: it goes
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 1 && w.scene.terrain.find({0, 0})->at(5) == 9.5f);
}

GIANT_TEST("world streaming: a tile made in a cell still on disk keeps the file's entities, and wins over its tile") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(8);
    w.add(2570.0, 10.0, "far");            // cell (40, 0)
    w.scene.terrain.set({41, 0}, ramp(8, 1.0f)); // a tile on disk
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.size() == 0 && w.scene.terrain.empty());
    // Saved straight away, before streaming reads the cells: the files are merged.
    w.scene.terrain.set({40, 0}, ramp(8, 5.0f));
    w.scene.terrain.set({41, 0}, ramp(8, 6.0f));
    const auto saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 2);
    w.reopen();
    w.settle(2600.0, 10.0);
    GIANT_CHECK(w.named("far") == 1 && w.scene.terrain.size() == 2);
    GIANT_CHECK(*w.scene.terrain.find({40, 0}) == ramp(8, 5.0f) && *w.scene.terrain.find({41, 0}) == ramp(8, 6.0f));

    // Not saved: the cells are read anyway (whatever the distance), and the scene's tile stays.
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.empty());
    w.scene.terrain.set({41, 0}, ramp(8, 7.0f));
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.streaming.stats().loaded == 1 && *w.scene.terrain.find({41, 0}) == ramp(8, 7.0f));
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
}

GIANT_TEST("world streaming: the terrain keeps the spacing of the world's tiles") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}, {"samples", 16}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.w.streaming.ground_samples() == 16u);
    // Undo takes the tile away and the spacing back to 64; streaming puts the world's back.
    GIANT_CHECK(e.commands.undo());
    GIANT_CHECK(e.state.scene.terrain.empty() && e.state.scene.terrain.samples() == 64);
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.samples() == 16);
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1); // the tile's cell, emptied
    GIANT_CHECK(e.commands.redo() && e.state.scene.terrain.size() == 1);
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 0);
    // New ground takes the world's spacing; another is refused.
    const ai::CommandResult refused =
        e.commands.execute("create_terrain", {{"from", {200, 0}}, {"to", {210, 10}}, {"samples", 64}});
    GIANT_CHECK(!refused.ok && refused.error.find("16 samples") != std::string::npos);
    const ai::CommandResult made = e.commands.execute("create_terrain", {{"from", {200, 0}}, {"to", {210, 10}}});
    GIANT_CHECK(made.ok && made.value["spacing"] == 4.0);
    // A file whose tile is another spacing fails alone.
    write_file(e.w.folder / "cells" / "9_0.cell.json", R"({"format": "giant-cell", "version": 1, "cell": [9, 0],
        "entities": [], "heights": ["0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0",
                                    "0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0", "0 0 0 0 0 0 0 0"]})");
    GIANT_CHECK(e.run("save_world"));
    world::WorldIndex index = e.w.streaming.index();
    index.cells.push_back({9, 0});
    write_file(e.w.folder / "world.json", world::save_world_index(index));
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    e.settle(600.0, 10.0);
    GIANT_CHECK(e.w.streaming.stats().failed == 1 && e.state.scene.terrain.find({9, 0}) == nullptr);
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.size() == 2);
}

GIANT_TEST("world streaming: undo and redo of terrain edits in a streamed world") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {0, 0}}, {"to", {100, 10}}, {"samples", 8}, {"height", 2}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("set_terrain_heights", {{"cell", {0, 0}}, {"heights", ai::Json(std::vector<float>(64, 4.0f))}}));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1);
    GIANT_CHECK(e.commands.undo() && e.w.streaming.unsaved_cells(e.state.scene) == 0);
    e.settle(2570.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.empty());
    // Redo puts the edit back in a cell now on disk: read again, the scene's tile wins.
    GIANT_CHECK(e.commands.redo() && e.state.scene.terrain.size() == 1);
    e.settle(2570.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.size() == 1 && e.state.scene.terrain.find({0, 0})->at(0) == 4.0f);
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1);
    GIANT_CHECK(e.run("save_world"));
    e.settle(2570.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.empty());
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.size() == 2 && e.state.scene.terrain.find({0, 0})->at(0) == 4.0f &&
                e.state.scene.terrain.find({1, 0})->at(0) == 2.0f);
}

GIANT_TEST("world streaming: terrain commands leave ground on disk alone until it is loaded") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {2560, 0}}, {"to", {2570, 10}}, {"samples", 8}, {"height", 3}}));
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {2600, 0, 20}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0); // cell (40, 0) stays on disk
    GIANT_CHECK(e.w.streaming.ground_on_disk({40, 0}) && e.state.scene.terrain.empty());
    // Made, set or removed there, the undo would not know the file's tile: refused.
    ai::CommandResult r = e.commands.execute("create_terrain", {{"from", {2560, 0}}, {"to", {2570, 10}}, {"height", 9}});
    GIANT_CHECK(!r.ok && r.error.find("not loaded") != std::string::npos);
    r = e.commands.execute("set_terrain_heights", {{"cell", {40, 0}}, {"heights", ai::Json(std::vector<float>(64, 9.0f))}});
    GIANT_CHECK(!r.ok && e.state.scene.terrain.empty());
    r = e.commands.execute("remove_terrain", {{"from", {2560, 0}}, {"to", {2570, 10}}});
    GIANT_CHECK(!r.ok && r.error.find("not loaded") != std::string::npos);
    // Next to it is fine; loaded, it is too, and undo then save keeps the file's tile.
    GIANT_CHECK(e.run("create_terrain", {{"from", {2500, 0}}, {"to", {2510, 10}}, {"height", 1}}));
    e.settle(2565.0, 5.0);
    GIANT_CHECK(!e.w.streaming.ground_on_disk({40, 0}) && e.state.scene.terrain.find({40, 0})->at(0) == 3.0f);
    GIANT_CHECK(e.run("set_terrain_heights", {{"cell", {40, 0}}, {"heights", ai::Json(std::vector<float>(64, 9.0f))}}));
    GIANT_CHECK(e.commands.undo());
    const ai::CommandResult saved = e.commands.execute("save_world");
    GIANT_CHECK(saved.ok && saved.value["cells_removed"] == 0);
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    e.settle(2565.0, 5.0);
    GIANT_CHECK(e.state.scene.terrain.find({40, 0}) != nullptr && e.state.scene.terrain.find({40, 0})->at(0) == 3.0f);
    GIANT_CHECK(e.state.scene.size() == 1);
}

GIANT_TEST("world streaming: undo puts back tiles of a spacing the world has since left") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}, {"samples", 16}, {"height", 1}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("remove_terrain", {{"all", true}}) && e.run("save_world"));
    GIANT_CHECK(!e.w.streaming.ground_samples());
    GIANT_CHECK(e.run("create_terrain", {{"from", {200, 0}}, {"to", {210, 10}}, {"samples", 32}}));
    GIANT_CHECK(e.run("save_world") && e.w.streaming.ground_samples() == 32u);
    GIANT_CHECK(e.commands.undo()); // the 32-sample tile goes; spacing 16
    e.settle(10.0, 10.0);             // streaming gives the empty terrain the world's 32
    GIANT_CHECK(e.state.scene.terrain.samples() == 32);
    GIANT_CHECK(e.commands.undo()); // the 16-sample tile comes back, its spacing with it (no assert)
    GIANT_CHECK(e.state.scene.terrain.size() == 1 && e.state.scene.terrain.samples() == 16);
    GIANT_CHECK(e.state.scene.terrain.find({0, 0})->at(0) == 1.0f);
    // Saved: the cell left with no ground loses its file, the 16-sample tile gets one.
    const ai::CommandResult saved = e.commands.execute("save_world");
    GIANT_CHECK(saved.ok && saved.value["cells_removed"] == 1);
    GIANT_CHECK(e.w.streaming.ground_samples() == 16u);
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    e.settle(10.0, 10.0);
    GIANT_CHECK(e.state.scene.terrain.size() == 1 && e.state.scene.terrain.samples() == 16);
}

GIANT_TEST("world streaming: tiles join within the per-frame budget and leave a few cells a frame") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(16); // a tile weighs 4 entities
    for (i32 x = 0; x < 3; ++x) {
        for (i32 z = 0; z < 4; ++z) w.scene.terrain.set({x, z}, ramp(16, static_cast<float>(x + z)));
    }
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.streaming.settings.entities_per_frame = 8;
    w.step({90.0, 10.0, 120.0}); // starts reading all twelve
    w.streaming.finish_reads();
    w.step({90.0, 10.0, 120.0});
    GIANT_CHECK(w.scene.terrain.size() == 2); // 8 entities' worth
    w.settle(90.0, 120.0);
    GIANT_CHECK(w.scene.terrain.size() == 12 && w.streaming.unsaved_cells(w.scene) == 0);
    // Far off: three cells a frame go.
    w.streaming.settings.unloads_per_frame = 3;
    w.step({5000.0, 10.0, 0.0});
    GIANT_CHECK(w.scene.terrain.size() == 9);
    w.step({5000.0, 10.0, 0.0});
    GIANT_CHECK(w.scene.terrain.size() == 6);
    w.settle(5000.0, 0.0);
    GIANT_CHECK(w.scene.terrain.empty() && w.streaming.stats().tiles_unloaded == 12);
}

GIANT_TEST("world streaming: a tile undone to what its file holds is clean again, with no copy kept") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}, {"samples", 8}, {"height", 2}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 0);
    GIANT_CHECK(e.run("set_terrain_heights", {{"cell", {0, 0}}, {"heights", ai::Json(std::vector<float>(64, 5.0f))}}));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1);
    GIANT_CHECK(e.commands.undo() && e.w.streaming.unsaved_cells(e.state.scene) == 0);
    GIANT_CHECK(e.commands.redo() && e.w.streaming.unsaved_cells(e.state.scene) == 1);
    // Set back to the same heights by hand is a change (versions, not a compare): saved, clean.
    GIANT_CHECK(e.run("set_terrain_heights", {{"cell", {0, 0}}, {"heights", ai::Json(std::vector<float>(64, 2.0f))}}));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1);
    const ai::CommandResult saved = e.commands.execute("save_world");
    GIANT_CHECK(saved.ok && saved.value["cells_written"] == 1 && e.w.streaming.unsaved_cells(e.state.scene) == 0);
}

GIANT_TEST("world streaming: the weather is saved in world.json and comes back on open") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    world::Weather storm;
    storm.cloud_cover = 0.9f;
    storm.fog_density = 0.25f;
    e.state.scene.weather = storm;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("new_scene"));
    GIANT_CHECK(!e.state.scene.weather.has_value());
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.weather == storm);
    // A change saved again with the world open, and cleared: written as none.
    e.state.scene.weather->haze = 3.0f;
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}, {"discard_unsaved", true}}));
    GIANT_CHECK(e.state.scene.weather && e.state.scene.weather->haze == 3.0f);
    e.state.scene.weather.reset();
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}, {"discard_unsaved", true}}));
    GIANT_CHECK(!e.state.scene.weather.has_value());
}

GIANT_TEST("world streaming: key binds are saved in world.json, come back on open, and count as unsaved") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    const std::vector<world::KeyBind> binds = {{"g", "grow", R"({"id":1,"to":20})", ""}, {"h", "speak", "{}", ""}};
    e.state.scene.key_binds = binds;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("new_scene"));
    GIANT_CHECK(e.state.scene.key_binds.empty());
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.key_binds == binds);
    // One taken away with the world open is an unsaved change: opening again is refused until saved or discarded.
    e.state.scene.key_binds.pop_back();
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.run("close_world") && e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.key_binds.size() == 1 && e.state.scene.key_binds[0] == binds[0]);
}

GIANT_TEST("world streaming: water is saved in world.json, comes back on open, and holds the settings unsaved") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    world::Water sea;
    sea.name = "sea";
    sea.kind = world::WaterKind::sea;
    sea.level = -2.0f;
    e.state.scene.water = {sea};
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.water[0].level = -1.0f;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("close_world") && e.run("new_scene") && e.state.scene.water.empty());
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.water.size() == 1 && e.state.scene.water[0] == sea);
}

GIANT_TEST("world streaming: cutscenes are saved in world.json and come back on open; far entities may be named") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}, {{"position", {2570, 0, 5}}}}}}));
    const world::EntityId near_id = e.state.scene.entities()[0].id;
    const world::EntityId far_id = e.state.scene.entities()[1].id;
    const ai::Json cut = {{"name", "pan"},
                          {"seconds", 4},
                          {"end", "loop"},
                          {"camera", {{{"t", 0}, {"position", {0, 5, 0}}}, {{"t", 4}, {"position", {10, 5, 0}}}}},
                          {"tracks", {{{"entity", far_id}, {"keys", {{{"t", 0}, {"position", {2570, 0, 5}}}}}}}},
                          {"sounds", {{{"t", 1}, {"sound", "tone"}, {"entity", near_id}}}}};
    GIANT_CHECK(e.run("set_cutscene", cut));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    const std::vector<world::Cutscene> saved = e.state.scene.cutscenes;
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.cutscenes[0].seconds = 5.0;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("close_world") && e.run("new_scene") && e.state.scene.cutscenes.empty());
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.cutscenes == saved);
    e.settle(10.0, 10.0);
    // The far cell is not loaded: its entity may still be named (it is kept, and skipped while away).
    GIANT_CHECK(e.state.scene.find(far_id) == nullptr);
    ai::Json again = cut;
    again["seconds"] = 6;
    GIANT_CHECK(e.run("set_cutscene", again));
    const ai::Json listed = e.commands.execute("get_cutscenes").value;
    GIANT_CHECK(listed["cutscenes"][0]["missing"] == ai::Json::array({far_id}));
}

GIANT_TEST("world streaming: effects are saved in world.json, come back on open, and renames wait for every cell") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("set_particle_look", {{"name", "steam"}, {"buoyancy", 1.5}}));
    GIANT_CHECK(e.run("create_effect", {{"name", "vent"}, {"emitters", {{{"look", "steam"}}}}}));
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}},
                                                        {{"position", {2570, 0, 5}},
                                                         {"effect", {{"on", true}, {"effect", "vent"}}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    const std::vector<world::ParticleLook> looks = e.state.scene.particle_looks;
    const std::vector<world::Effect> effects = e.state.scene.effects;
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.effects[0].duration = 2.0f;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.effects = effects;
    e.state.scene.particle_looks[0].drag = 3.0f;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("close_world") && e.run("new_scene") && e.state.scene.effects.empty());
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.state.scene.particle_looks == looks && e.state.scene.effects == effects);
    e.settle(10.0, 10.0);
    // The far cell's entity runs it, unseen: renaming it is refused.
    GIANT_CHECK(!e.run("set_effect", {{"name", "vent"}, {"new_name", "chimney"}}));
    GIANT_CHECK(e.run("set_effect", {{"name", "vent"}, {"duration", 1}})); // (other changes are fine)
}

GIANT_TEST("world streaming: unsaved weather, lighting, kits or scatter keep open_world from discarding them") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_entities", {{"entities", {{{"position", {5, 0, 5}}}}}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.weather = world::Weather{};
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    // Weather zones: the same, and there again when the world is opened.
    e.state.scene.weather_zones.push_back({});
    e.state.scene.weather_zones[0].name = "pass";
    e.state.scene.weather_zones[0].weather.snow_cover = 1.0f;
    const std::vector<world::WeatherZone> zones = e.state.scene.weather_zones;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.weather_on_lens = 0.5f;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("save_world"));
    e.state.scene.icicles = 0.5f;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("save_world"));
    e.state.scene.weather_everywhere = true;
    GIANT_CHECK(e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(!e.commands.execute("get_world").value["unsaved_settings"].get<bool>());
    e.state.scene.weather_everywhere = false;
    e.state.scene.weather_on_lens = 0.0f;
    e.state.scene.icicles = 1.0f;
    e.state.scene.weather_zones.clear();
    e.state.scene.lighting.exposure = 2.0f;
    GIANT_CHECK(!e.run("open_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("open_world", {{"folder", e.folder()}, {"discard_unsaved", true}}));
    GIANT_CHECK(e.state.scene.weather_zones == zones && e.state.scene.weather_everywhere && e.state.scene.weather_on_lens == 0.5f && e.state.scene.icicles == 0.5f);
    GIANT_CHECK(e.state.scene.weather.has_value() && e.state.scene.lighting.exposure == 1.0f);
}

GIANT_TEST("world streaming: kept damage is saved in its cell's file, streams with it, and holds a cell as unsaved") {
    World w;
    if (w.renderer == nullptr) return;
    w.add(10.0, 10.0, "near");
    world::CellDamage near;
    world::KeptTree t;
    t.x = 20.0;
    t.z = 20.0;
    t.position = {20.0, 0.5, 20.0};
    near.trees.push_back(t);
    w.scene.set_damage({0, 0}, near);
    world::CellDamage far = near; // a cell with nothing but damage
    far.trees[0].x = t.position.x = 2580.0;
    far.trees[0].position = {2580.0, 0.5, 20.0};
    w.scene.set_damage({40, 0}, far);
    auto saved = w.streaming.create(w.folder, w.scene, w.generation, {});
    GIANT_CHECK(saved.error.empty() && saved.cells == 2);
    GIANT_CHECK(std::filesystem::exists(w.folder / "cells" / "40_0.cell.json"));
    w.reopen();
    GIANT_CHECK(w.scene.damage().empty());
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({0, 0}) != nullptr && *w.scene.damage_in({0, 0}) == near);
    GIANT_CHECK(w.scene.damage_in({40, 0}) == nullptr && w.streaming.unsaved_cells(w.scene) == 0);
    // Far off: it unloads with its cell, and the far cell's comes.
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({0, 0}) == nullptr && w.scene.damage_in({40, 0}) != nullptr);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0);
    // Changed: unsaved, and the cell stays loaded however far the camera goes.
    world::CellDamage more = far;
    more.trees[0].position.y = 1.0;
    w.scene.set_damage({40, 0}, more);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({40, 0}) != nullptr && *w.scene.damage_in({40, 0}) == more);
    saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1 && w.streaming.unsaved_cells(w.scene) == 0);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({40, 0}) == nullptr); // saved: it may go now
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({40, 0}) != nullptr && *w.scene.damage_in({40, 0}) == more);
    // An undo while the cell is on disk ("none here", held): when the cell
    // comes back the scene's side wins over its file's, and saving writes it.
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.damage_in({40, 0}) == nullptr);
    w.scene.set_damage({40, 0}, {}, true);
    GIANT_CHECK(w.scene.damage_in({40, 0}) != nullptr && w.scene.damage_in({40, 0})->empty());
    w.settle(10.0, 10.0); // loaded wherever it is (the scene holds something of it)
    GIANT_CHECK(w.scene.damage_in({40, 0}) != nullptr && w.scene.damage_in({40, 0})->empty());
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    w.scene.set_damage({40, 0}, more); // (redone)
    w.settle(2570.0, 10.0);
    // Taken away, the file of a cell with nothing else goes on saving.
    w.scene.set_damage({40, 0}, {});
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_removed == 1);
    GIANT_CHECK(!std::filesystem::exists(w.folder / "cells" / "40_0.cell.json"));
}

GIANT_TEST("world streaming: tile paint is saved in its cell's file, streams with it, and holds a cell as unsaved") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(8);
    w.scene.terrain.set({0, 0}, ramp(8, 1.0f));
    w.scene.terrain.set({1, 0}, ramp(8, 2.0f));
    world::Terrain::Paint paint(64 * world::k_paint_channels, 0);
    paint[3] = 200;
    paint[100] = 17;
    GIANT_CHECK(w.scene.terrain.set_paint({0, 0}, paint));
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.paint({0, 0}) && *w.scene.terrain.paint({0, 0}) == paint);
    GIANT_CHECK(w.scene.terrain.paint({1, 0}) == nullptr && w.streaming.unsaved_cells(w.scene) == 0);
    // Repainted: unsaved, and it stays loaded however far the camera goes; heights alone are clean.
    (*w.scene.terrain.modify_paint({1, 0}))[0] = 255;
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 1 && w.scene.terrain.paint({1, 0}) != nullptr);
    auto saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1 && w.streaming.unsaved_cells(w.scene) == 0);
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.scene.terrain.empty()); // saved: it goes
    // Paint taken off is a change too, and saves as none.
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.paint({1, 0}) && w.scene.terrain.paint({1, 0})->at(0) == 255);
    GIANT_CHECK(w.scene.terrain.set_paint({0, 0}, {}));
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1);
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.size() == 2 && w.scene.terrain.paint({0, 0}) == nullptr);
    GIANT_CHECK(w.scene.terrain.paint({1, 0}) && w.scene.terrain.paint({1, 0})->at(0) == 255);
}

GIANT_TEST("world streaming: paint undone to what its file holds is clean again") {
    Editor e;
    if (e.w.renderer == nullptr) return;
    GIANT_CHECK(e.run("create_terrain", {{"from", {0, 0}}, {"to", {10, 10}}, {"samples", 8}, {"height", 2}}));
    GIANT_CHECK(e.run("save_world", {{"folder", e.folder()}}));
    GIANT_CHECK(e.run("paint_terrain", {{"layer", 1}, {"points", {{5, 5}}}, {"radius", 12}}));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 1);
    GIANT_CHECK(e.commands.undo() && e.w.streaming.unsaved_cells(e.state.scene) == 0);
    GIANT_CHECK(e.commands.redo() && e.w.streaming.unsaved_cells(e.state.scene) == 1);
    GIANT_CHECK(e.run("save_world"));
    GIANT_CHECK(e.w.streaming.unsaved_cells(e.state.scene) == 0);
    // Undone after the save: the file holds the paint, the scene none.
    GIANT_CHECK(e.commands.undo() && e.w.streaming.unsaved_cells(e.state.scene) == 1);
}

GIANT_TEST("world streaming: a cell on disk rewritten for an entity keeps its file's paint") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(8);
    w.scene.terrain.set({40, 0}, ramp(8, 1.0f));
    world::Terrain::Paint paint(64 * world::k_paint_channels, 0);
    paint[9] = 77;
    GIANT_CHECK(w.scene.terrain.set_paint({40, 0}, paint));
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.scene.terrain.empty());
    w.add(2570.0, 10.0, "moved in"); // into cell (40, 0), still on disk
    const auto saved = w.streaming.save(w.scene, {});
    GIANT_CHECK(saved.error.empty() && saved.cells_written == 1);
    w.reopen();
    w.settle(2570.0, 10.0);
    GIANT_CHECK(w.named("moved in") == 1 && w.scene.terrain.paint({40, 0}) && *w.scene.terrain.paint({40, 0}) == paint);
}

GIANT_TEST("world streaming: a tile in the scene before its cell is read is clean only with the file's paint too") {
    World w;
    if (w.renderer == nullptr) return;
    w.scene.terrain.set_samples(8);
    w.scene.terrain.set({41, 0}, ramp(8, 1.0f));
    world::Terrain::Paint paint(64 * world::k_paint_channels, 0);
    paint[4] = 50;
    GIANT_CHECK(w.scene.terrain.set_paint({41, 0}, paint));
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    // The same heights and paint put there by hand while on disk: clean once read (so it may go again).
    w.scene.terrain.set({41, 0}, ramp(8, 1.0f));
    GIANT_CHECK(w.scene.terrain.set_paint({41, 0}, paint));
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 0 && w.scene.terrain.empty());
    // Other paint: the scene's is newer and stays, unsaved, and is what a save writes.
    world::Terrain::Paint other = paint;
    other[4] = 51;
    w.scene.terrain.set({41, 0}, ramp(8, 1.0f));
    GIANT_CHECK(w.scene.terrain.set_paint({41, 0}, other));
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.streaming.stats().loaded == 1 && *w.scene.terrain.paint({41, 0}) == other);
    GIANT_CHECK(w.streaming.unsaved_cells(w.scene) == 1);
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty() && w.streaming.unsaved_cells(w.scene) == 0);
    w.reopen();
    w.settle(2620.0, 10.0);
    GIANT_CHECK(w.scene.terrain.paint({41, 0}) && *w.scene.terrain.paint({41, 0}) == other);
}

namespace {
// Seen from afar by name: "giant" from 6 km, "titan" from past the cap, "unknown" cannot be told.
std::optional<float> seen_by_name(const world::Entity& e) {
    if (e.name == "giant") return 6000.0f;
    if (e.name == "titan") return 1.0e9f;
    if (e.name == "unknown") return std::nullopt;
    if (e.name == "tall") return 900.0f; // under k_seen_far_least: the load radius is enough
    return 0.0f;
}
bool index_mentions(const std::filesystem::path& folder, const char* what) {
    std::ifstream in(folder / "world.json");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text.find(what) != std::string::npos;
}
} // namespace

GIANT_TEST("world streaming: a cell holding a giant loads, and stays, as far as she is seen from") {
    World w;
    if (w.renderer == nullptr) return;
    w.streaming.seen_from = seen_by_name;
    w.add(10.0, 10.0, "near");
    w.add(2570.0, 10.0, "far");        // cell (40, 0)
    w.add(2580.0, 10.0, "tall");
    const world::EntityId giant = w.add(5000.0, 10.0, "giant"); // cell (78, 0): from x 4992
    w.add(5010.0, 20.0, "beside her");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    GIANT_CHECK(w.streaming.seen_far({78, 0}) == 6000.0f && w.streaming.seen_far({40, 0}) == 0.0f);
    GIANT_CHECK(w.streaming.index().seen_far.size() == 1 && index_mentions(w.folder, "seen_far"));
    GIANT_CHECK(w.streaming.stats().seen_far == 1);

    // 4982 m from her cell with a 200 m load radius: she is in the scene, the far cell is not.
    w.reopen();
    GIANT_CHECK(w.streaming.seen_far({78, 0}) == 6000.0f);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("near") == 1 && w.named("giant") == 1 && w.named("beside her") == 1 && w.named("far") == 0);
    GIANT_CHECK(w.scene.find(giant) != nullptr && w.streaming.unsaved_cells(w.scene) == 0);
    // Past what she is seen from and the margin (6000 + 64): gone, clean. Back inside: in again.
    w.settle(-1100.0, 10.0);
    GIANT_CHECK(w.named("giant") == 0 && w.scene.size() == 0);
    w.settle(-1050.0, 10.0); // inside the margin, outside what she is seen from: not read
    GIANT_CHECK(w.named("giant") == 0);
    w.settle(-1000.0, 10.0);
    GIANT_CHECK(w.named("giant") == 1 && w.named("near") == 0);
    w.settle(-1050.0, 10.0); // and inside the margin she stays
    GIANT_CHECK(w.named("giant") == 1);

    // One that cannot be told of now (its mesh not imported) keeps what the cell had.
    w.settle(10.0, 10.0);
    w.scene.modify(giant)->name = "unknown";
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    GIANT_CHECK(w.streaming.seen_far({78, 0}) == 6000.0f);
    // Saved by something with no seen_from (a tool): what the files hold stays too.
    w.streaming.seen_from = nullptr;
    w.scene.modify(giant)->name = "giant";
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty() && w.streaming.seen_far({78, 0}) == 6000.0f);
    w.streaming.seen_from = seen_by_name;
    // Bigger than the most there is: capped.
    w.scene.modify(giant)->name = "titan";
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    GIANT_CHECK(w.streaming.seen_far({78, 0}) == world::k_max_seen_far);
    // Moved to another cell: that one is seen from afar now, hers no longer.
    w.scene.modify(giant)->name = "giant";
    w.scene.modify(giant)->transform.position.x = 5100.0; // cell (79, 0)
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    GIANT_CHECK(w.streaming.seen_far({78, 0}) == 0.0f && w.streaming.seen_far({79, 0}) == 6000.0f);
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("giant") == 1 && w.named("beside her") == 0);
    // No giant any more: her cell goes by the load radius like any other, and the index says nothing.
    w.scene.modify(giant)->name = "small";
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    GIANT_CHECK(w.streaming.index().seen_far.empty() && !index_mentions(w.folder, "seen_far"));
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("small") == 0);
    // Deleted with her cell's file: forgotten.
    w.reopen();
    w.settle(5100.0, 10.0);
    w.scene.modify(giant)->name = "giant";
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty() && w.streaming.seen_far({79, 0}) == 6000.0f);
    w.scene.remove(giant);
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty() && w.streaming.seen_far({79, 0}) == 0.0f);
}

GIANT_TEST("world streaming: a giant's cell is found in a world of many cells, and without seen_from none is") {
    World w;
    if (w.renderer == nullptr) return;
    w.streaming.seen_from = seen_by_name;
    for (int i = 0; i < 200; ++i) w.add(20000.0 + 64.0 * i, 10.0, "crowd"); // more cells than the square round the camera
    w.add(10.0, 10.0, "near");
    w.add(10.0, 5000.0, "giant");
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("near") == 1 && w.named("giant") == 1 && w.named("crowd") == 0);
    GIANT_CHECK(w.streaming.stats().loaded == 2);

    // Saved with no seen_from, nothing is seen from afar.
    World plain;
    plain.add(10.0, 10.0, "near");
    plain.add(10.0, 5000.0, "giant");
    GIANT_CHECK(plain.streaming.create(plain.folder, plain.scene, plain.generation, {}).error.empty());
    GIANT_CHECK(plain.streaming.index().seen_far.empty());
    plain.reopen();
    plain.settle(10.0, 10.0);
    GIANT_CHECK(plain.named("giant") == 0);
}

GIANT_TEST("world streaming: a cell holding something grown since loads, and stays, as far as it is now seen; never written") {
    World w;
    if (w.renderer == nullptr) return;
    for (int i = 0; i < 200; ++i) w.add(20000.0 + 64.0 * i, 10.0, "crowd"); // more cells than the square round the camera
    w.add(10.0, 10.0, "near");
    w.add(5000.0, 10.0, "grown"); // cell (78, 0): from x 4992
    GIANT_CHECK(w.streaming.create(w.folder, w.scene, w.generation, {}).error.empty());
    w.reopen();
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("near") == 1 && w.named("grown") == 0);
    // Play says it is seen from 6 km now (GrowthState::seen_more): in, as one the files say so of.
    std::unordered_map<world::CellCoord, float, world::CellCoordHash> more;
    more[{78, 0}] = 6000.0f;
    w.streaming.set_seen_more(more);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("near") == 1 && w.named("grown") == 1 && w.named("crowd") == 0);
    w.settle(-1100.0, 10.0); // past it and the margin: gone
    GIANT_CHECK(w.named("grown") == 0);
    w.settle(-1000.0, 10.0);
    GIANT_CHECK(w.named("grown") == 1);
    // Its own size again: only by the load radius.
    w.streaming.set_seen_more({});
    w.settle(-1000.0, 10.0);
    GIANT_CHECK(w.named("grown") == 0);
    w.streaming.set_seen_more(more);
    w.settle(10.0, 10.0);
    GIANT_CHECK(w.named("grown") == 1);
    // View state: saving writes none of it.
    GIANT_CHECK(w.streaming.save(w.scene, {}).error.empty());
    GIANT_CHECK(w.streaming.index().seen_far.empty() && !index_mentions(w.folder, "seen_far") && w.streaming.seen_far({78, 0}) == 0.0f);
}

GIANT_TEST("world streaming: a scene that replaced a world becomes one of its own; a folder that will not do leaves the first open") {
    World w;
    if (w.renderer == nullptr) return;
    ai::CommandRegistry commands;
    EditorState state;
    state.world = &w.streaming;
    register_scene_commands(commands, state);
    const std::string first = w.folder.generic_string(), second = first + "_second";
    std::filesystem::remove_all(second);
    GIANT_CHECK(commands.execute("create_entity", {{"shape", "cube"}}).ok && commands.execute("save_world", {{"folder", first}}).ok);
    GIANT_CHECK(commands.execute("new_scene").ok && !w.streaming.active(state.scene_generation));
    GIANT_CHECK(!commands.execute("save_world", {{"folder", second}}).ok); // (one is open)
    GIANT_CHECK(!commands.execute("save_world", {{"folder", first}, {"replace_open", true}}).ok); // (holds a world)
    GIANT_CHECK(w.streaming.is_open() && commands.undo() && w.streaming.active(state.scene_generation)); // (still there to go back to)
    GIANT_CHECK(commands.redo() && commands.execute("save_world", {{"folder", second}, {"replace_open", true}}).ok);
    GIANT_CHECK(w.streaming.active(state.scene_generation) && std::filesystem::exists(std::filesystem::path(second) / "world.json"));
    w.streaming.close();
    std::filesystem::remove_all(second);
}
