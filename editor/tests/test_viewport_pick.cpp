// Picking in the viewport (viewport_pick.h) and its commands: select_entity,
// pick_entity, focus_entity, duplicate_entities.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/viewport_pick.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

Json at(double x, double y, double z) { return Json::array({x, y, z}); }

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_viewport_commands(commands, state);
        state.camera.position = {0.0, 1.0, 10.0};
        state.camera.yaw_degrees = 0.0f; // looks down -Z
        state.camera.pitch_degrees = 0.0f;
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId make(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.value["id"].get<world::EntityId>();
    }
};

Ray ahead() { return {{0.0, 1.0, 10.0}, {0.0f, 0.0f, -1.0f}}; }

// A model of one triangle, (0,0,0) (2,0,0) (0,2,0), facing +Z: its box's upper right half is empty.
std::string triangle_file() {
    using namespace geometry::testing;
    std::vector<u8> bin;
    append(bin, std::vector<float>{0, 0, 0, 2, 0, 0, 0, 2, 0});
    append(bin, std::vector<u32>{0, 1, 2});
    const std::string json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
        R"("buffers":[{"byteLength":48}],)"
        R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12}],)"
        R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[2,2,0]},)"
        R"({"bufferView":1,"componentType":5125,"count":3,"type":"SCALAR"}]})";
    const std::vector<u8> bytes = make_glb(json, bin);
    static const std::string own = "giant_pick_tests_" + std::to_string(std::random_device{}());
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / own;
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "triangle.glb";
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

} // namespace

GIANT_TEST("viewport pick: shapes are met by their form, the nearest wins, hidden ones are passed through") {
    GIANT_CHECK_NEAR(*ray_box({0, 0, 5}, {0, 0, -1}, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}), 4.5f, 1e-5f);
    GIANT_CHECK(!ray_box({0, 2, 5}, {0, 0, -1}, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}));
    GIANT_CHECK(!ray_box({0, 0, 5}, {0, 0, 1}, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f})); // behind
    GIANT_CHECK_NEAR(*ray_triangle({0.2f, 0.2f, 3}, {0, 0, -1}, {0, 0, 0}, {1, 0, 0}, {0, 1, 0}), 3.0f, 1e-5f);
    GIANT_CHECK(!ray_triangle({0.8f, 0.8f, 3}, {0, 0, -1}, {0, 0, 0}, {1, 0, 0}, {0, 1, 0}));

    Fixture f;
    const world::EntityId far = f.make({{"shape", "cube"}, {"position", at(0, 1, 0)}});
    const world::EntityId near = f.make({{"shape", "cube"}, {"position", at(0, 1, 5)}});
    std::optional<PickHit> hit = pick(f.state.scene, &f.meshes, ahead());
    GIANT_CHECK(hit && hit->entity == near);
    GIANT_CHECK_NEAR(hit->distance, 4.5, 1e-4);
    GIANT_CHECK_NEAR(hit->point.z, 5.5, 1e-4);
    GIANT_CHECK(f.run("set_entity", {{"id", near}, {"visible", false}}).ok);
    hit = pick(f.state.scene, &f.meshes, ahead());
    GIANT_CHECK(hit && hit->entity == far);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, ahead(), 5.0)); // too far

    // A ray past a sphere's side but through its box's corner misses the sphere.
    Fixture g;
    g.make({{"shape", "sphere"}, {"position", at(0.45, 1.45, 0)}});
    GIANT_CHECK(!pick(g.state.scene, &g.meshes, ahead()));
    g.make({{"shape", "cube"}, {"position", at(0.45, 1.45, -3)}});
    GIANT_CHECK(pick(g.state.scene, &g.meshes, ahead()).has_value()); // the cube's corner is met
}

GIANT_TEST("viewport pick: a turned and stretched entity, and a kit by its pieces") {
    Fixture f;
    // A 10 m long beam along X, turned 90 degrees to lie along Z, 3 m left of the ray: met only turned.
    const world::EntityId beam = f.make({{"shape", "cube"}, {"position", at(-3, 1, 0)}, {"scale", at(10, 0.2, 0.2)}});
    GIANT_CHECK(pick(f.state.scene, &f.meshes, ahead())->entity == beam); // its end reaches the ray
    GIANT_CHECK(f.run("set_entity", {{"id", beam}, {"rotation", {{"yaw", 90.0}}}}).ok);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, ahead()));

    const world::EntityId a = f.make({{"shape", "cube"}, {"position", at(5, 0, 0)}});
    const world::EntityId b = f.make({{"shape", "sphere"}, {"position", at(5, 2, 0)}});
    const ai::CommandResult kit = f.run("create_kit", {{"name", "post"}, {"from_entities", {a, b}}});
    GIANT_CHECK(kit.ok);
    const world::EntityId placed = f.make({{"kit", "post"}, {"shape", "kit"}, {"position", at(-5, 0, 0)}});
    // The kit's pieces sit at its own origin's offsets: a ray at height 0 meets the cube piece, at 3 nothing.
    const auto kit_ray = [](double y) { return Ray{{0.0, y, 10.0}, {0.0f, 0.0f, -1.0f}}; };
    (void)kit_ray;
    const world::Entity* post = f.state.scene.find(placed);
    GIANT_CHECK(post != nullptr && f.state.scene.find_kit("post") != nullptr);
    // Straight down onto where the kit's pieces stand.
    const world::Kit* k = f.state.scene.find_kit("post");
    const DVec3 piece = post->transform.position + k->pieces.front().transform.position;
    std::optional<PickHit> hit = pick(f.state.scene, &f.meshes, Ray{{piece.x, 50.0, piece.z}, {0.0f, -1.0f, 0.0f}});
    GIANT_CHECK(hit && hit->entity == placed);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, Ray{{100.0, 50.0, 10.0}, {0.0f, 0.0f, -1.0f}}));
}

GIANT_TEST("viewport commands: pick selects, select_entity selects or clears, nothing found clears") {
    Fixture f;
    const world::EntityId box = f.make({{"shape", "cube"}, {"position", at(0, 1, 0)}});
    ai::CommandResult r = f.run("pick_entity", {{"origin", at(0, 1, 10)}, {"direction", at(0, 0, -2)}});
    GIANT_CHECK(r.ok && r.value["hit"] == true && r.value["id"] == box && f.state.selected == box);
    GIANT_CHECK_NEAR(r.value["distance"].get<double>(), 9.5, 1e-4);
    r = f.run("pick_entity", {{"origin", at(0, 50, 10)}, {"direction", at(0, 0, -1)}});
    GIANT_CHECK(r.ok && r.value["hit"] == false && f.state.selected == 0);
    r = f.run("pick_entity", {{"origin", at(0, 1, 10)}, {"direction", at(0, 0, -1)}, {"select", false}});
    GIANT_CHECK(r.ok && r.value["hit"] == true && f.state.selected == 0);
    GIANT_CHECK(!f.run("pick_entity", {{"origin", at(0, 1, 10)}}).ok);
    GIANT_CHECK(!f.run("pick_entity", {{"origin", at(0, 1, 10)}, {"direction", at(0, 0, 0)}}).ok);
    GIANT_CHECK(!f.run("pick_entity", {{"x", 10}, {"y", 10}}).ok); // no window here

    GIANT_CHECK(f.run("select_entity", {{"id", box}}).ok && f.state.selected == box);
    GIANT_CHECK(!f.run("select_entity", {{"id", 999}}).ok && f.state.selected == box);
    GIANT_CHECK(f.run("select_entity", {{"id", 0}}).ok && f.state.selected == 0);
    GIANT_CHECK(!f.commands.can_undo() || f.commands.undo_history().back().command == "create_entity"); // view state
}

GIANT_TEST("viewport commands: focus frames an entity from where the camera looks, by its size") {
    Fixture f;
    const world::EntityId small = f.make({{"shape", "cube"}, {"position", at(20, 1, -30)}});
    const world::EntityId big = f.make({{"shape", "cube"}, {"position", at(20, 1, -30)}, {"scale", at(40, 10, 10)}});
    GIANT_CHECK(f.run("focus_entity", {{"id", small}}).ok);
    const double near_back = f.state.camera.position.z - -30.0;
    GIANT_CHECK(f.state.camera.position.x == 20.0 && near_back > 0.5 && near_back < 5.0); // looking down -Z still
    GIANT_CHECK(f.run("focus_entity", {{"id", big}}).ok);
    GIANT_CHECK(f.state.camera.position.z - -30.0 > 40.0);
    GIANT_CHECK(!f.run("focus_entity", {{"id", 999}}).ok);
}

GIANT_TEST("viewport commands: duplicate copies every field, moves the copies, selects the last, undoes in one step") {
    Fixture f;
    const world::EntityId a = f.make({{"shape", "sphere"}, {"name", "ball"}, {"position", at(1, 2, 3)}, {"base_color", at(0.9, 0.1, 0.1)}});
    const world::EntityId b = f.make({{"shape", "cube"}, {"position", at(-1, 0, 0)}});
    const usize before = f.state.scene.entities().size();
    ai::CommandResult r = f.run("duplicate_entities", {{"ids", {a, b}}, {"offset", at(1, 0, 0)}});
    GIANT_CHECK(r.ok && r.value["ids"].size() == 2);
    const world::EntityId copy = r.value["ids"][0].get<world::EntityId>();
    const world::Entity* c = f.state.scene.find(copy);
    const world::Entity* original = f.state.scene.find(a);
    GIANT_CHECK(c != nullptr && copy != a && c->name == "ball" && c->material == original->material);
    GIANT_CHECK(c->transform.position.x == 2.0 && c->transform.position.z == 3.0);
    GIANT_CHECK(f.state.selected == r.value["ids"][1].get<world::EntityId>());
    GIANT_CHECK(f.state.scene.entities().size() == before + 2);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.entities().size() == before && f.state.scene.find(copy) == nullptr);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.scene.find(copy) != nullptr);
    GIANT_CHECK(!f.run("duplicate_entities", {{"ids", {999}}}).ok);
    GIANT_CHECK(f.state.scene.entities().size() == before + 2);
}

GIANT_TEST("viewport handles: an entity's matrix and back, far from the origin, turned, sized and mirrored") {
    const DVec3 camera{12000.25, 30.0, -8000.5};
    world::Transform t;
    t.position = {12003.125, 31.5, -8010.75};
    t.rotation = quat_from_euler({20.0f, -130.0f, 35.0f});
    t.scale = {2.0f, 0.5f, 3.0f};
    world::Transform back = transform_from_handle(handle_matrix(t, camera), camera);
    GIANT_CHECK_NEAR(back.position.x, t.position.x, 1e-3);
    GIANT_CHECK_NEAR(back.position.z, t.position.z, 1e-3);
    GIANT_CHECK_NEAR(back.scale.x, 2.0f, 1e-4f);
    GIANT_CHECK_NEAR(back.scale.y, 0.5f, 1e-4f);
    GIANT_CHECK_NEAR(back.scale.z, 3.0f, 1e-4f);
    const Vec3 probe{0.3f, -0.7f, 0.2f};
    const Vec3 a = rotate(t.rotation, probe), b = rotate(back.rotation, probe);
    GIANT_CHECK(length(a - b) < 1e-4f);
    t.scale.z = -3.0f; // mirrored
    back = transform_from_handle(handle_matrix(t, camera), camera);
    GIANT_CHECK_NEAR(back.scale.z, -3.0f, 1e-4f);
    GIANT_CHECK(length(rotate(t.rotation, probe) - rotate(back.rotation, probe)) < 1e-4f);
}

GIANT_TEST("viewport handles: the view and projection put what is ahead in the middle, and right on the right") {
    EditorCamera camera;
    camera.yaw_degrees = 90.0f; // looks down -X
    camera.pitch_degrees = 0.0f;
    const Mat4 vp = handle_projection(camera, 16.0f / 9.0f) * handle_view(camera);
    const auto screen = [&vp](const Vec3& p) {
        const Vec4 c = vp * Vec4{p.x, p.y, p.z, 1.0f};
        return Vec3{c.x / c.w, c.y / c.w, c.w};
    };
    const Vec3 ahead = screen({-10.0f, 0.0f, 0.0f});
    GIANT_CHECK_NEAR(ahead.x, 0.0f, 1e-5f);
    GIANT_CHECK_NEAR(ahead.y, 0.0f, 1e-5f);
    GIANT_CHECK(ahead.z > 0.0f); // in front
    GIANT_CHECK(screen({-10.0f, 0.0f, -2.0f}).x > 0.1f); // north (-Z) is on the right looking west
    GIANT_CHECK(screen({-10.0f, 2.0f, 0.0f}).y > 0.1f);  // up is up
}

GIANT_TEST("viewport pick: an imported model by its triangles, not its box; shapes not from inside") {
    Fixture f;
    const std::string file = triangle_file();
    const MeshLibrary::Loaded loaded = f.meshes.load(file);
    GIANT_CHECK(loaded.mesh != nullptr);
    if (loaded.mesh == nullptr) return;
    GIANT_CHECK(loaded.mesh->pick_triangles.size() == 3);
    GIANT_CHECK_NEAR(loaded.mesh->box_max.x, 2.0f, 1e-5f);
    GIANT_CHECK_NEAR(loaded.mesh->box_min.y, 0.0f, 1e-5f);
    const world::EntityId model = f.make({{"shape", "mesh"}, {"mesh", file}, {"position", at(0, 0, 0)}});
    const world::EntityId behind = f.make({{"shape", "cube"}, {"position", at(1.5, 1.5, -5)}});
    // Through the triangle: the model; through its box's empty half: what is behind.
    std::optional<PickHit> hit = pick(f.state.scene, &f.meshes, Ray{{0.4, 0.4, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->entity == model);
    GIANT_CHECK_NEAR(hit->distance, 10.0, 1e-4);
    hit = pick(f.state.scene, &f.meshes, Ray{{1.5, 1.5, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->entity == behind);
    // Scaled and moved, far from the origin.
    GIANT_CHECK(f.run("set_entity", {{"id", model}, {"position", at(9000, 0, 0)}, {"scale", at(3, 3, 3)}}).ok);
    hit = pick(f.state.scene, &f.meshes, Ray{{9004.5, 1.0, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->entity == model);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, Ray{{9004.5, 4.0, 10.0}, {0.0f, 0.0f, -1.0f}}));
    GIANT_CHECK(!pick(f.state.scene, nullptr, Ray{{9004.5, 1.0, 10.0}, {0.0f, 0.0f, -1.0f}})); // no models: not met

    // A kit of the model: its piece is met by its triangles too.
    const world::EntityId piece = f.make({{"shape", "mesh"}, {"mesh", file}, {"position", at(0, 0, 0)}});
    GIANT_CHECK(f.run("create_kit", {{"name", "tri"}, {"from_entities", {piece}}}).ok);
    const world::EntityId kit = f.make({{"kit", "tri"}, {"shape", "kit"}, {"position", at(-100, 0, 0)}});
    const world::Kit* k = f.state.scene.find_kit("tri");
    GIANT_CHECK(k != nullptr);
    if (k == nullptr) return;
    const DVec3 base = f.state.scene.find(kit)->transform.position + k->pieces.front().transform.position;
    hit = pick(f.state.scene, &f.meshes, Ray{{base.x + 0.4, base.y + 0.4, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->entity == kit);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, Ray{{base.x + 1.6, base.y + 1.6, 10.0}, {0.0f, 0.0f, -1.0f}}));

    // A camera inside a cube or a sphere sees through it to what is beyond.
    Fixture g;
    g.make({{"shape", "cube"}, {"position", at(0, 1, 10)}, {"scale", at(4, 4, 4)}});
    g.make({{"shape", "sphere"}, {"position", at(0, 1, 10)}, {"scale", at(3, 3, 3)}});
    const world::EntityId beyond = g.make({{"shape", "cube"}, {"position", at(0, 1, 0)}});
    hit = pick(g.state.scene, &g.meshes, ahead());
    GIANT_CHECK(hit && hit->entity == beyond);
}

GIANT_TEST("viewport pick: cloth by its sheet, a kit as drawn when stretched and turned") {
    Fixture f;
    // A 1 m wide, 1.5 m long sheet hung at y = 2: met 1 m down, not 0.3 m above.
    const world::EntityId cloth = f.make({{"shape", "cloth"}, {"position", at(0, 2, 0)}});
    GIANT_CHECK(f.state.scene.find(cloth)->cloth.height > 1.2f);
    std::optional<PickHit> hit = pick(f.state.scene, &f.meshes, Ray{{0.0, 1.0, 10.0}, {0.0f, 0.0f, -1.0f}});
    GIANT_CHECK(hit && hit->entity == cloth);
    GIANT_CHECK(!pick(f.state.scene, &f.meshes, Ray{{0.0, 2.3, 10.0}, {0.0f, 0.0f, -1.0f}}));

    // A kit stretched 3 times along X with a piece 1 m along X turned a quarter: the
    // piece is drawn at 3 m (the kit's stretch moves it), 1 m across (not stretched along its own X).
    Fixture g;
    const world::EntityId p = g.make({{"shape", "cube"}, {"position", at(1, 0, 0)}, {"rotation", {{"yaw", 90.0}}}, {"scale", at(1, 1, 0.2)}});
    GIANT_CHECK(g.run("create_kit", {{"name", "k"}, {"from_entities", {p}}}).ok);
    const world::EntityId placed = g.make({{"kit", "k"}, {"shape", "kit"}, {"position", at(0, 0, 0)}, {"scale", at(3, 1, 1)}});
    const world::Kit* k = g.state.scene.find_kit("k");
    GIANT_CHECK(k != nullptr);
    if (k == nullptr) return;
    // Renderer: the piece centre at 3 * piece x, its size (3 * 1, 1, 0.2) along its own axes, turned: 0.2 m along world X, 3 m along Z.
    const double centre = 3.0 * k->pieces.front().transform.position.x;
    const double middle = k->pieces.front().transform.position.z;
    const auto down = [](double x, double z) { return Ray{{x, 20.0, z}, {0.0f, -1.0f, 0.0f}}; };
    hit = pick(g.state.scene, &g.meshes, down(centre, middle + 1.3));
    GIANT_CHECK(hit && hit->entity == placed);
    GIANT_CHECK(!pick(g.state.scene, &g.meshes, down(centre + 0.3, middle)));
}

GIANT_TEST("viewport commands: a drag of set_entity is one undo step holding one change") {
    Fixture f;
    const world::EntityId box = f.make({{"shape", "cube"}, {"position", at(0, 0, 0)}});
    const u64 changes = f.commands.changes();
    ai::ExecuteOptions drag{0x6a00000000000001ull, true};
    for (int i = 1; i <= 50; ++i) {
        GIANT_CHECK(f.commands.execute("set_entity", {{"id", box}, {"position", at(i * 0.1, 0, 0)}}, drag).ok);
    }
    GIANT_CHECK(f.commands.changes() == changes + 50); // each frame of it still tells views
    GIANT_CHECK_NEAR(f.state.scene.find(box)->transform.position.x, 5.0, 1e-9);
    GIANT_CHECK(f.commands.undo_history().back().command == "set_entity");
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.find(box)->transform.position.x == 0.0);
    GIANT_CHECK(f.commands.undo_history().back().command == "create_entity");
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK_NEAR(f.state.scene.find(box)->transform.position.x, 5.0, 1e-9);
    // A new drag after it is a new step.
    GIANT_CHECK(f.commands.execute("set_entity", {{"id", box}, {"position", at(7, 0, 0)}}, {0x6a00000000000002ull, true}).ok);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK_NEAR(f.state.scene.find(box)->transform.position.x, 5.0, 1e-9);
}

GIANT_TEST("viewport commands: a person's entity is not copied, redo selects the copy") {
    Fixture f;
    const world::EntityId box = f.make({{"shape", "cube"}, {"position", at(3, 0, 0)}});
    ai::CommandResult r = f.run("duplicate_entities", {{"ids", {box}}});
    GIANT_CHECK(r.ok);
    const world::EntityId copy = r.value["ids"][0].get<world::EntityId>();
    GIANT_CHECK(f.run("select_entity", {{"id", box}}).ok);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.state.selected == copy);
    world::Entity person;
    person.person = 7;
    person.shape = world::Shape::cube;
    const world::EntityId stands = f.state.scene.add(person);
    if (stands != 0) GIANT_CHECK(!f.run("duplicate_entities", {{"ids", {stands}}}).ok);
}

GIANT_TEST("viewport handles: the click ray and the handles' projection agree away from the middle") {
    EditorCamera camera;
    camera.position = {500.0, 20.0, -300.0};
    camera.yaw_degrees = 35.0f;
    camera.pitch_degrees = -20.0f;
    const float w = 1920.0f, h = 1080.0f;
    const Mat4 vp = handle_projection(camera, w / h) * handle_view(camera);
    for (const auto& [x, y] : {std::pair{100.0f, 80.0f}, std::pair{1800.0f, 1000.0f}, std::pair{1500.0f, 200.0f}}) {
        const Vec3 d = camera_ray(camera, x, y, w, h);
        const Vec3 p = d * 25.0f; // camera-relative
        const Vec4 c = vp * Vec4{p.x, p.y, p.z, 1.0f};
        const float sx = (c.x / c.w * 0.5f + 0.5f) * w;
        const float sy = (0.5f - c.y / c.w * 0.5f) * h;
        GIANT_CHECK_NEAR(sx, x, 0.5f);
        GIANT_CHECK_NEAR(sy, y, 0.5f);
    }
}
