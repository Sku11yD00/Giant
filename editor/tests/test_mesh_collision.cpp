// What meshes collide with (MeshCollision): files read, their shapes made on a
// worker, the scene's mesh entities solid by them.
#include "../src/editor_commands.h"
#include "../src/mesh_collision.h"
#include "../src/mesh_keeper.h"
#include "../src/model_mesh.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"
#include "../src/world_streaming.h"

#include "giant/core/text_files.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <random>
#include <string>

using namespace giant;
using namespace giant::editor;
using namespace giant::geometry::testing;
namespace fs = std::filesystem;

namespace {

// A part of a file: triangles (three corners each) in one material (its JSON).
struct FilePart {
    std::string material;
    std::vector<Vec3> corners;
};

void write_file(const std::string& path, const std::vector<FilePart>& parts) {
    std::vector<u8> bin;
    std::string primitives, materials, views, accessors;
    for (usize i = 0; i < parts.size(); ++i) {
        const std::vector<Vec3>& c = parts[i].corners;
        Vec3 lo = c.front(), hi = lo;
        std::vector<float> values;
        for (const Vec3& p : c) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            values.insert(values.end(), {p.x, p.y, p.z});
        }
        const std::string comma = i == 0 ? "" : ",", n = std::to_string(i);
        views += comma + R"({"buffer":0,"byteOffset":)" + std::to_string(bin.size()) + R"(,"byteLength":)" + std::to_string(values.size() * 4) + "}";
        const auto three = [](const Vec3& v) { return std::to_string(v.x) + "," + std::to_string(v.y) + "," + std::to_string(v.z); };
        accessors += comma + R"({"bufferView":)" + n + R"(,"componentType":5126,"type":"VEC3","count":)" + std::to_string(c.size()) + R"(,"min":[)" + three(lo) + R"(],"max":[)" + three(hi) + "]}";
        primitives += comma + R"({"attributes":{"POSITION":)" + n + R"(},"material":)" + n + "}";
        materials += comma + parts[i].material;
        append(bin, values);
    }
    const std::string json = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[)" + primitives +
                             R"(]}],"materials":[)" + materials + R"(],"buffers":[{"byteLength":)" + std::to_string(bin.size()) + R"(}],"bufferViews":[)" + views +
                             R"(],"accessors":[)" + accessors + "]}";
    const std::vector<u8> glb = make_glb(json, bin);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
}

void add_box(std::vector<Vec3>& out, const Vec3& lo, const Vec3& hi) {
    const auto corner = [&](int i) { return Vec3{(i & 1) != 0 ? hi.x : lo.x, (i & 2) != 0 ? hi.y : lo.y, (i & 4) != 0 ? hi.z : lo.z}; };
    constexpr int k_faces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : k_faces) {
        for (const int k : {0, 1, 2, 0, 2, 3}) out.push_back(corner(f[k]));
    }
}

std::vector<Vec3> box(const Vec3& lo, const Vec3& hi) {
    std::vector<Vec3> out;
    add_box(out, lo, hi);
    return out;
}

const std::string k_plain = R"({"name":"stone"})";

// The editor's scene, meshes and physics, on the device that draws nothing.
struct Fixture {
    fs::path dir;
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    EditorState state;
    PhysicsState physics;
    std::unique_ptr<MeshCollision> shapes;
    ai::CommandRegistry commands;

    Fixture() : dir(fs::temp_directory_path() / ("giant_mesh_collision_" + std::to_string(std::random_device{}()))) {
        fs::create_directories(dir);
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        shapes = std::make_unique<MeshCollision>(*meshes, *renderer, physics.world());
        physics.set_mesh_shapes(shapes.get());
        state.meshes = meshes.get();
        state.physics = &physics;
        register_scene_commands(commands, state);
    }
    ~Fixture() {
        physics.set_mesh_shapes(nullptr);
        std::error_code error;
        fs::remove_all(dir, error);
    }
    std::string file(const char* name) const { return MeshLibrary::normalize((dir / name).generic_string()); }
    world::EntityId put(const std::string& mesh, const DVec3& at, world::BodyKind body = world::BodyKind::fixed) {
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = mesh;
        e.transform.position = at;
        e.body = body;
        return state.scene.add(e);
    }
    // How far down from `y` over (x, z) something is met; -1: nothing.
    double down(double x, double y, double z) {
        physics.flush(state.scene);
        const std::optional<sim::RayHit> hit = physics.world().raycast({x, y, z}, {0.0f, -1.0f, 0.0f}, 1000.0);
        return hit ? y - hit->point.y : -1.0;
    }
};

} // namespace

GIANT_TEST("mesh collision: a file's walls and fence stop one, its leaves do not, until they are asked to") {
    Fixture f;
    const std::string hut = f.file("hut.glb");
    write_file(hut, {{k_plain, box({-2.0f, 0.0f, -2.0f}, {2.0f, 1.0f, 2.0f})},
                     {R"({"name":"Fence","alphaMode":"MASK","doubleSided":true})", box({4.0f, 0.0f, -2.0f}, {8.0f, 1.0f, 2.0f})},
                     {R"({"name":"Oak_Leaves","alphaMode":"MASK","doubleSided":true})", box({-2.0f, 5.0f, -2.0f}, {8.0f, 6.0f, 2.0f})}});
    GIANT_CHECK(f.meshes->load(hut).mesh != nullptr);
    const world::EntityId id = f.put(hut, {0.0, 0.0, 0.0});
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 9.0, 1e-3);
    GIANT_CHECK_NEAR(f.down(6.0, 10.0, 0.0), 9.0, 1e-3);
    GIANT_CHECK(f.down(3.0, 10.0, 0.0) < 0.0); // (between them)
    const auto set = [&](const char* way) { GIANT_CHECK(f.commands.execute("set_entity", {{"id", id}, {"collision", way}}).ok); };
    set("exact");
    GIANT_CHECK_NEAR(f.down(3.0, 10.0, 0.0), 4.0, 1e-3);
    set("hull"); // (round walls and fence)
    GIANT_CHECK_NEAR(f.down(3.0, 10.0, 0.0), 9.0, 0.02);
    set("hulls");
    GIANT_CHECK(f.down(3.0, 10.0, 0.0) < 0.0);
    GIANT_CHECK_NEAR(f.down(6.0, 10.0, 0.0), 9.0, 0.02);
    set("box");
    GIANT_CHECK_NEAR(f.down(3.0, 10.0, 1.9), 9.0, 1e-3);
    GIANT_CHECK(!f.commands.execute("set_entity", {{"id", id}, {"collision", "round"}}).ok);
    // Kept with the scene; automatic is not written.
    const std::string text = world::save_scene(f.state.scene);
    GIANT_CHECK(text.find("\"collision\"") != std::string::npos);
    world::Scene again;
    GIANT_CHECK(!world::load_scene(text, again).has_value() && again.find(id) != nullptr && again.find(id)->collision == world::Collision::box);
    set("automatic");
    GIANT_CHECK(world::save_scene(f.state.scene).find("\"collision\"") == std::string::npos);
    GIANT_CHECK(f.down(3.0, 10.0, 0.0) < 0.0);
    // One shape a mesh and way, however many stand.
    const u32 made = f.shapes->stats().shapes;
    for (int k = 1; k < 50; ++k) f.put(hut, {100.0 * k, 0.0, 0.0});
    GIANT_CHECK_NEAR(f.down(4900.0, 10.0, 0.0), 9.0, 1e-3);
    GIANT_CHECK(f.shapes->stats().shapes == made && f.shapes->stats().waiting == 0 && f.shapes->stats().failed == 0);
}

GIANT_TEST("mesh collision: a file read again, or there only later, is what one stands on") {
    Fixture f;
    const std::string rock = f.file("rock.glb");
    const world::EntityId id = f.put(rock, {0.0, 0.0, 0.0});
    GIANT_CHECK(f.down(0.0, 10.0, 0.0) < 0.0); // (not read yet)
    write_file(rock, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    GIANT_CHECK(!f.meshes->load_later(rock).done);
    world::SceneChanges none;
    f.physics.update(f.state.scene, none, 0.0);
    GIANT_CHECK(f.physics.bodies().ground_waiting(f.state.scene.terrain, {5.0, 0.0, 5.0}) || f.meshes->load_later(rock).done);
    for (int k = 0; k < 20000 && !f.meshes->load_later(rock).done; ++k) {
        f.meshes->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 9.0, 1e-3);
    write_file(rock, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 3.0f, 1.0f})}});
    GIANT_CHECK(f.meshes->reload(rock).mesh != nullptr);
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 7.0, 1e-3);
    // Over frames too, with nobody waiting for it.
    write_file(rock, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 5.0f, 1.0f})}});
    GIANT_CHECK(f.meshes->reload(rock).mesh != nullptr);
    double met = 0.0;
    for (int k = 0; k < 5000 && std::fabs(met - 5.0) > 1e-3; ++k) {
        f.physics.update(f.state.scene, none, 0.0);
        const std::optional<sim::RayHit> hit = f.physics.world().raycast({0.0, 10.0, 0.0}, {0.0f, -1.0f, 0.0f}, 100.0);
        met = hit ? 10.0 - hit->point.y : 0.0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK_NEAR(met, 5.0, 1e-3);
    GIANT_CHECK(f.state.scene.remove(id));
    GIANT_CHECK(f.down(0.0, 10.0, 0.0) < 0.0);
}

GIANT_TEST("mesh collision: what falls does by hulls that follow it") {
    Fixture f;
    // A table: something goes under its top.
    std::vector<Vec3> table = box({-1.0f, 0.9f, -0.5f}, {1.0f, 1.0f, 0.5f});
    for (const float x : {-0.95f, 0.85f}) {
        for (const float z : {-0.45f, 0.35f}) add_box(table, {x, 0.0f, z}, {x + 0.1f, 0.9f, z + 0.1f});
    }
    const std::string path = f.file("table.glb");
    write_file(path, {{k_plain, table}});
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    world::Entity ground;
    ground.transform.scale = {50.0f, 1.0f, 50.0f};
    ground.transform.position = {0.0, -0.5, 0.0};
    f.state.scene.add(ground);
    const world::EntityId id = f.put(path, {0.0, 0.5, 0.0}, world::BodyKind::dynamic);
    f.physics.flush(f.state.scene);
    f.physics.set_simulating(true);
    f.physics.run_steps(120);
    const auto& poses = f.physics.poses();
    GIANT_CHECK(poses.contains(id));
    if (!poses.contains(id)) return;
    GIANT_CHECK_NEAR(poses.at(id).position.y, 0.0, 0.02);
    // Along the ground through its middle, between the legs: nothing. Its top holds.
    const std::optional<sim::RayHit> under = f.physics.world().raycast({-5.0, 0.4, 0.0}, {1.0f, 0.0f, 0.0f}, 10.0);
    GIANT_CHECK(!under.has_value());
    GIANT_CHECK_NEAR(f.down(0.0, 5.0, 0.0), 4.0, 0.03);
}

GIANT_TEST("mesh collision: what falls keeps its parts that do not close up") {
    Fixture f;
    // A table whose top is one flat sheet, its legs boxes; then a tent, all of it open.
    std::vector<Vec3> table{{-1.0f, 1.0f, -0.5f}, {-1.0f, 1.0f, 0.5f}, {1.0f, 1.0f, 0.5f}, {-1.0f, 1.0f, -0.5f}, {1.0f, 1.0f, 0.5f}, {1.0f, 1.0f, -0.5f}};
    for (const float x : {-0.95f, 0.85f}) {
        for (const float z : {-0.45f, 0.35f}) add_box(table, {x, 0.0f, z}, {x + 0.1f, 0.9f, z + 0.1f});
    }
    const std::string path = f.file("sheet_table.glb"), tent = f.file("tent.glb");
    write_file(path, {{k_plain, table}});
    write_file(tent, {{k_plain, {{-1.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 1.0f}, {-1.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 1.0f}, {0.0f, 1.0f, -1.0f},
                                 {1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, -1.0f}, {0.0f, 1.0f, -1.0f}, {1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, -1.0f}, {0.0f, 1.0f, 1.0f}}}});
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr && f.meshes->load(tent).mesh != nullptr);
    f.put(path, {0.0, 0.0, 0.0}, world::BodyKind::dynamic);
    f.put(tent, {10.0, 0.0, 0.0}, world::BodyKind::dynamic);
    GIANT_CHECK_NEAR(f.down(0.0, 5.0, 0.0), 4.0, 0.06);
    GIANT_CHECK_NEAR(f.down(0.9, 5.0, 0.4), 4.0, 0.06);
    GIANT_CHECK(!f.physics.world().raycast({-5.0, 0.4, 0.0}, {1.0f, 0.0f, 0.0f}, 10.0).has_value());
    GIANT_CHECK_NEAR(f.down(10.0, 5.0, 0.0), 4.0, 0.06);
}

GIANT_TEST("mesh collision: what falls keeps its opening though a face is missing, and every one of many sheets") {
    Fixture f;
    // An arch, the undersides of its feet left out (as many files have it).
    std::vector<Vec3> arch;
    const Vec3 p[8] = {{-2.0f, 0.0f, 0.0f}, {-1.5f, 0.0f, 0.0f}, {-1.5f, 2.0f, 0.0f}, {1.5f, 2.0f, 0.0f},
                       {1.5f, 0.0f, 0.0f},  {2.0f, 0.0f, 0.0f},  {2.0f, 2.5f, 0.0f},  {-2.0f, 2.5f, 0.0f}};
    const Vec3 front{0.0f, 0.0f, 0.5f};
    for (int k = 0; k < 8; ++k) {
        if (k == 0 || k == 4) continue;
        const Vec3 &a = p[k], &b = p[(k + 1) % 8];
        for (const Vec3& v : {a + front, a - front, b - front, a + front, b - front, b + front}) arch.push_back(v);
    }
    constexpr int k_sides[6][3] = {{0, 1, 2}, {0, 2, 7}, {2, 3, 7}, {3, 6, 7}, {3, 4, 5}, {3, 5, 6}};
    for (const auto& s : k_sides) {
        for (const int k : {0, 1, 2}) arch.push_back(p[s[k]] + front);
        for (const int k : {0, 2, 1}) arch.push_back(p[s[k]] - front);
    }
    // Twenty planks a sheet each.
    std::vector<Vec3> planks;
    for (int k = 0; k < 20; ++k) {
        const float x = 0.5f * static_cast<float>(k);
        for (const Vec3& v : {Vec3{x, 1.0f, -1.0f}, Vec3{x, 1.0f, 1.0f}, Vec3{x + 0.4f, 1.0f, 1.0f}, Vec3{x, 1.0f, -1.0f}, Vec3{x + 0.4f, 1.0f, 1.0f}, Vec3{x + 0.4f, 1.0f, -1.0f}})
            planks.push_back(v);
    }
    const std::string gate = f.file("arch.glb"), raft = f.file("planks.glb");
    write_file(gate, {{k_plain, arch}});
    write_file(raft, {{k_plain, planks}});
    GIANT_CHECK(f.meshes->load(gate).mesh != nullptr && f.meshes->load(raft).mesh != nullptr);
    f.put(gate, {0.0, 0.0, 0.0}, world::BodyKind::dynamic);
    f.put(raft, {20.0, 0.0, 0.0}, world::BodyKind::dynamic);
    GIANT_CHECK_NEAR(f.down(0.0, 5.0, 0.0), 2.5, 0.05);
    GIANT_CHECK(!f.physics.world().raycast({0.0, 1.0, -10.0}, {0.0f, 0.0f, 1.0f}, 20.0).has_value());
    GIANT_CHECK(f.physics.world().raycast({1.75, 1.0, -10.0}, {0.0f, 0.0f, 1.0f}, 20.0).has_value());
    for (int k = 0; k < 20; ++k) GIANT_CHECK_NEAR(f.down(20.2 + 0.5 * k, 5.0, 0.0), 4.0, 0.06);
}

GIANT_TEST("mesh collision: a cave of very many triangles is as it is drawn, made off the frame, and shared") {
    Fixture f;
    // A tunnel along x under a hill, its rough walls a grid: 700,000 triangles (fewer unoptimised).
#ifdef NDEBUG
    constexpr int k_along = 900, k_round = 390;
#else
    constexpr int k_along = 500, k_round = 280;
#endif
    const auto radius_at = [](double u, double v) {
        return 4.0 + 0.5 * std::sin(0.4 * u) + 0.25 * std::sin(1.7 * u + 3.0 * v) + 0.05 * std::sin(9.0 * v + 5.0 * u);
    };
    const auto at = [&](int i, int j) {
        const double u = 90.0 * i / k_along, v = 6.283185307179586 * (j % k_round) / k_round, r = radius_at(u, v);
        return Vec3{static_cast<float>(u - 45.0), static_cast<float>(r * std::cos(v)), static_cast<float>(r * std::sin(v))};
    };
    std::vector<Vec3> c;
    c.reserve(usize{k_along} * k_round * 6);
    for (int i = 0; i < k_along; ++i) {
        for (int j = 0; j < k_round; ++j) {
            for (const Vec3& p : {at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j), at(i + 1, j + 1), at(i, j + 1)}) c.push_back(p);
        }
    }
    const std::string path = f.file("cave.glb");
    write_file(path, {{k_plain, c}});
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    f.put(path, {1000.0, 0.0, 0.0});
    // The frames while it is made: none waits for it.
    const world::SceneChanges changed = f.state.scene.take_changes();
    f.physics.update(f.state.scene, changed, 0.0);
    double longest = 0.0;
    int frames = 0;
    while (f.shapes->stats().waiting != 0 && frames < 60000) {
        const giant::test::Work start;
        f.physics.update(f.state.scene, {}, 0.0);
        longest = std::max(longest, start.ms());
        ++frames;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    f.physics.update(f.state.scene, {}, 0.0);
    const MeshCollision::Stats s = f.shapes->stats();
    GIANT_CHECK(frames > 1); // (went on while it was made)
    GIANT_CHECK(s.shapes == 1 && s.failed == 0 && s.triangles > 20000 && s.triangles <= MeshCollision::k_exact_triangles);
    // From its middle outward, everywhere: the wall is where it is drawn, and its two ends are open.
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> any(0.0, 1.0);
    double worst = 0.0;
    int slipped = 0;
    for (int k = 0; k < 20000; ++k) {
        const double u = 1.0 + 88.0 * any(rng), v = 6.283185307179586 * any(rng);
        const std::optional<sim::RayHit> hit =
            f.physics.world().raycast({1000.0 + u - 45.0, 0.0, 0.0}, {0.0f, static_cast<float>(std::cos(v)), static_cast<float>(std::sin(v))}, 20.0);
        // (A ray exactly along an edge, to the last bit, may slip between its two triangles.)
        if (!hit) {
            ++slipped;
            continue;
        }
        worst = std::max(worst, std::fabs(std::hypot(hit->point.y, hit->point.z) - radius_at(u, v)));
    }
    std::printf("  %zu triangles, %llu kept, made in %.2f s, the longest frame %.2f ms, the wall off by %.1f mm at most\n", c.size() / 3,
                static_cast<unsigned long long>(s.triangles), static_cast<double>(s.seconds), longest, worst * 1000.0);
    GIANT_CHECK(slipped <= 2);
    GIANT_CHECK(worst < 0.06);
    GIANT_CHECK(!f.physics.world().raycast({1000.0, 0.0, 0.0}, {1.0f, 0.0f, 0.0f}, 200.0).has_value());
#ifdef NDEBUG
    GIANT_CHECK(longest < 20.0);
#endif
}

GIANT_TEST("mesh collision: closing in the middle of heavy work, at any moment, ends and leaves nothing behind") {
    // Balls of rough skin, in many parts and in one, asked for in every way at once: standing still and
    // falling. Then all of it goes, right away or some way into the work, and the files are read again.
#ifdef NDEBUG
    constexpr int k_across = 220, k_rounds = 60;
#else
    constexpr int k_across = 60, k_rounds = 20;
#endif
    const auto ball = [&](int parts) {
        std::vector<FilePart> out(static_cast<usize>(parts), FilePart{k_plain, {}});
        const auto at = [&](int i, int j) {
            const double u = 3.141592653589793 * i / k_across, v = 6.283185307179586 * (j % k_across) / k_across;
            const double r = 2.0 + 0.4 * std::sin(5.0 * u) * std::sin(4.0 * v);
            return Vec3{static_cast<float>(r * std::sin(u) * std::cos(v)), static_cast<float>(r * std::cos(u)), static_cast<float>(r * std::sin(u) * std::sin(v))};
        };
        for (int i = 0; i < k_across; ++i) {
            std::vector<Vec3>& c = out[static_cast<usize>(i * parts / k_across)].corners;
            for (int j = 0; j < k_across; ++j) {
                for (const Vec3& p : {at(i, j), at(i + 1, j + 1), at(i + 1, j), at(i, j), at(i, j + 1), at(i + 1, j + 1)}) c.push_back(p);
            }
        }
        return out;
    };
    Fixture f;
    const std::string whole = f.file("whole.glb"), many = f.file("many.glb");
    write_file(whole, ball(1));
    write_file(many, ball(20));
    GIANT_CHECK(f.meshes->load(whole).mesh != nullptr && f.meshes->load(many).mesh != nullptr);
    double x = 0.0;
    for (const std::string& mesh : {whole, many}) {
        for (const world::BodyKind body : {world::BodyKind::fixed, world::BodyKind::dynamic}) f.put(mesh, {x += 10.0, 0.0, 0.0}, body);
    }
    std::mt19937 rng(11);
    double longest = 0.0, all = 0.0;
    int cut_short = 0;
    for (int round = 0; round < k_rounds; ++round) {
        // (A new physics each time: it asks for everything anew.)
        PhysicsState physics;
        auto shapes = std::make_unique<MeshCollision>(*f.meshes, *f.renderer, physics.world());
        physics.set_mesh_shapes(shapes.get());
        physics.update(f.state.scene, {}, 0.0);
        if (round % 4 == 3) {
            GIANT_CHECK(f.meshes->reload(round % 8 == 3 ? whole : many).mesh != nullptr);
            physics.update(f.state.scene, {}, 0.0);
        }
        // (Not at all, or up to about as long as all of it takes.)
        if (round % 3 != 0) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 200000));
        physics.update(f.state.scene, {}, 0.0); // (what is made by now is taken)
        cut_short += shapes->stats().waiting != 0 ? 1 : 0;
        physics.set_mesh_shapes(nullptr);
        const auto start = std::chrono::steady_clock::now();
        shapes.reset();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        longest = std::max(longest, ms);
        all += ms;
    }
    std::printf("  %d closings, %d of them in the middle of it: %.1f ms each, the longest %.1f ms\n", k_rounds, cut_short, all / k_rounds, longest);
    GIANT_CHECK(cut_short > 0);
    // And what is let finish is there.
    f.physics.flush(f.state.scene);
    const MeshCollision::Stats s = f.shapes->stats();
    GIANT_CHECK(s.waiting == 0 && s.failed == 0 && s.shapes >= 4);
}

GIANT_TEST("mesh collision: a skinned mesh does not collide by itself, as a statue it does when asked") {
    Fixture f;
    const std::string path = f.file("arm.glb");
    const std::vector<u8> glb = skinned_arm();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    const world::EntityId id = f.put(path, {0.0, 0.0, 0.0});
    GIANT_CHECK(f.down(0.0, 10.0, 0.0) < 0.0 && f.physics.bodies().body_of(id) == sim::k_no_body);
    GIANT_CHECK(f.commands.execute("set_entity", {{"id", id}, {"collision", "box"}}).ok);
    f.physics.flush(f.state.scene);
    GIANT_CHECK(f.physics.bodies().body_of(id) != sim::k_no_body);
}

GIANT_TEST("mesh collision: which parts give way") {
    world::Material leafy, plain, sheet;
    leafy.translucency = 0.4f;
    sheet.two_sided = true;
    GIANT_CHECK(soft_part("anything", &leafy, false) && soft_part("Oak_LEAVES_01", nullptr, true) && soft_part("grass", &sheet, false));
    GIANT_CHECK(!soft_part("Grass", &plain, false)); // (a lawn's ground)
    // Whole words only, and leaves modelled one by one are leaves without being cut out.
    GIANT_CHECK(soft_part("OakLeaves02", &plain, false) && soft_part("MI_Fern_a", &sheet, false) && soft_part("Pine Needles", nullptr, false));
    GIANT_CHECK(!soft_part("ChairLegs", &sheet, true) && !soft_part("Furniture", &sheet, true) && !soft_part("Splash_guard", &sheet, true));
    GIANT_CHECK(!soft_part("fence", &sheet, true) && !soft_part("", nullptr, false) && !soft_part("rock", &plain, false));
}

namespace {

// Who walks among what the fixture's scene has.
struct Walks : Fixture {
    NavState nav{renderer.get(), meshes.get(), nullptr};
    WalkerState walkers{physics, nav};
    Walks() {
        state.nav = &nav;
        state.walkers = &walkers;
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        connect_walkers(state);
    }
    world::EntityId person(const DVec3& feet) {
        world::Entity e;
        e.transform.position = feet + DVec3{0.0, 0.9, 0.0};
        e.transform.scale = {0.5f, 1.8f, 0.5f};
        e.body = world::BodyKind::none;
        return state.scene.add(e);
    }
    // Until all of `who` have come to where they were sent, or cannot: at most so long.
    void walk(const std::vector<world::EntityId>& who, double seconds) {
        for (double t = 0.0; t < seconds; t += 0.1) {
            nav.follow(state.scene, state.scene.take_changes());
            nav.update(state.scene);
            if (nav.building() != 0) std::this_thread::sleep_for(std::chrono::milliseconds(2)); // (the workers' turn)
            GIANT_CHECK(commands.execute("step_physics", {{"seconds", 0.1}}).ok);
            if (std::all_of(who.begin(), who.end(), [&](world::EntityId id) {
                    const ai::Json w = walker(id);
                    return !w.is_object() || w["phase"] == "arrived" || w["phase"] == "failed"; // (none: refused, it never walked)
                })) {
                return;
            }
        }
    }
    ai::Json walker(world::EntityId id) { return commands.execute("get_walker", {{"id", id}}).value["walker"]; }
};

// A house 6 x 5 m inside, a doorway `width` wide in its -z wall at `door`, its floor `floor` up, with steps to it (or one
// high doorstep).
std::vector<Vec3> house(float width, float door, float floor, bool doorstep = false) {
    std::vector<Vec3> m;
    const float x = 3.0f, z = 2.5f, t = 0.2f, top = floor + 3.0f;
    add_box(m, {-x - t, -0.5f, -z - t}, {x + t, floor, z + t});
    add_box(m, {-x - t, top, -z - t}, {x + t, top + 0.2f, z + t});
    add_box(m, {-x - t, floor, z}, {x + t, top, z + t});
    add_box(m, {-x - t, floor, -z}, {-x, top, z});
    add_box(m, {x, floor, -z}, {x + t, top, z});
    add_box(m, {-x - t, floor, -z - t}, {door - width * 0.5f, top, -z});
    add_box(m, {door + width * 0.5f, floor, -z - t}, {x + t, top, -z});
    add_box(m, {door - width * 0.5f, floor + 2.05f, -z - t}, {door + width * 0.5f, top, -z});
    const int steps = doorstep ? 0 : static_cast<int>(std::ceil(floor / 0.19f)) - 1;
    for (int k = 0; k < steps; ++k) {
        add_box(m, {door - 0.8f, -0.3f, -z - t - 0.3f * static_cast<float>(steps - k)}, {door + 0.8f, floor * static_cast<float>(k + 1) / static_cast<float>(steps + 1), -z - t});
    }
    return m;
}

} // namespace

GIANT_TEST("mesh collision: people walk into a town's houses by their doorways and up their steps, and out again") {
    Walks f;
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.position = {60.0, 0.0, 60.0};
    ground.transform.scale = {140.0f, 1.0f, 140.0f};
    f.state.scene.add(ground);
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> any(0.0f, 1.0f);
#ifdef NDEBUG
    constexpr int k_side = 6;
#else
    constexpr int k_side = 2;
#endif
    struct One {
        world::EntityId who = 0;
        DVec3 at{};
        Quat turn{};
        float floor = 0.0f, width = 0.0f, yaw = 0.0f;
    };
    std::vector<One> all;
    for (int k = 0; k < k_side * k_side; ++k) {
        One o;
        o.floor = k % 3 == 0 ? 0.6f + 0.6f * any(rng) : 0.12f;
        o.width = 0.95f + 0.4f * any(rng);
        const float door = -2.0f + 4.0f * any(rng);
        const std::string path = f.file(("house" + std::to_string(k) + ".glb").c_str());
        write_file(path, {{k_plain, house(o.width, door, o.floor)}});
        GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
        o.at = {10.0 + 20.0 * (k % k_side) + static_cast<double>(any(rng)), 0.0, 10.0 + 20.0 * (k / k_side) + static_cast<double>(any(rng))};
        o.yaw = 360.0f * any(rng);
        o.turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(o.yaw));
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = path;
        e.transform.position = o.at;
        e.transform.rotation = o.turn;
        f.state.scene.add(e);
        const Vec3 from = rotate(o.turn, Vec3{0.0f, 0.0f, -7.0f});
        o.who = f.person(o.at + DVec3{from.x, 0.0, from.z});
        all.push_back(o);
    }
    GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
    f.physics.flush(f.state.scene);
    const auto go = [&](bool in) {
        for (const One& o : all) {
            const Vec3 to = rotate(o.turn, in ? Vec3{0.0f, o.floor, 0.3f} : Vec3{0.0f, 0.0f, -7.0f});
            GIANT_CHECK(f.commands.execute("walk_to", {{"id", o.who}, {"to", {o.at.x + to.x, o.at.y + to.y, o.at.z + to.z}}}).ok);
        }
        std::vector<world::EntityId> who;
        for (const One& o : all) who.push_back(o.who);
        f.walk(who, 60.0);
        int there = 0;
        for (const One& o : all) {
            const ai::Json w = f.walker(o.who);
            const DVec3 off = DVec3{w["feet"][0].get<double>(), w["feet"][1].get<double>(), w["feet"][2].get<double>()} - o.at;
            const Vec3 l = rotate(conjugate(o.turn), Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
            const bool inside = std::fabs(l.x) < 3.0f && std::fabs(l.z) < 2.5f && std::fabs(l.y - o.floor) < 0.1f;
            const bool outside = l.z < -6.0f && std::fabs(l.y) < 0.1f;
            const bool ok = w["phase"] == "arrived" && (in ? inside : outside);
            there += ok ? 1 : 0;
            if (!ok) {
                std::printf("  %s: %s at (%.2f, %.2f, %.2f) of a house with its floor at %.2f, its door %.2f wide, turned %.0f\n", in ? "in" : "out",
                            w["phase"].get<std::string>().c_str(), static_cast<double>(l.x), static_cast<double>(l.y), static_cast<double>(l.z),
                            static_cast<double>(o.floor), static_cast<double>(o.width), static_cast<double>(o.yaw));
            }
        }
        GIANT_CHECK(there == static_cast<int>(all.size()));
    };
    go(true);
    go(false);
}

GIANT_TEST("mesh collision: crowds go in and out over a high doorstep; one sent to where a crate stands comes to it") {
    int came = 0, all = 0;
    for (const float doorstep : {0.15f, 0.3f, 0.35f}) {
        for (const float turned : {0.0f, 25.0f, 45.0f}) {
            Walks f;
            world::Entity ground;
            ground.shape = world::Shape::plane;
            ground.transform.position = {60.0, 0.0, 60.0};
            ground.transform.scale = {140.0f, 1.0f, 140.0f};
            f.state.scene.add(ground);
            const std::string path = f.file("house.glb");
            write_file(path, {{k_plain, house(1.2f, 0.4f, doorstep, true)}});
            GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
            const DVec3 at{60.0, 0.0, 60.0};
            const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(turned));
            world::Entity e;
            e.shape = world::Shape::mesh;
            e.mesh = path;
            e.transform.position = at;
            e.transform.rotation = turn;
            f.state.scene.add(e);
            const auto spot = [&](int k, bool in) {
                const Vec3 p = rotate(turn, Vec3{-1.8f + 1.2f * static_cast<float>(k % 4), in ? doorstep : 0.0f, in ? -0.8f + 1.6f * static_cast<float>(k / 4) : -6.0f - 1.2f * static_cast<float>(k / 4)});
                return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
            };
            std::vector<world::EntityId> who;
            for (int k = 0; k < 8; ++k) who.push_back(f.person(spot(k, false) + DVec3{0.0, 0.02, 0.0}));
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (const bool in : {true, false}) {
                for (int k = 0; k < 8; ++k) {
                    const DVec3 to = spot(k, in);
                    GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[static_cast<usize>(k)]}, {"to", {to.x, to.y, to.z}}}).ok);
                }
                f.walk(who, 90);
                for (int k = 0; k < 8; ++k) {
                    const ai::Json w = f.walker(who[static_cast<usize>(k)]);
                    const DVec3 to = spot(k, in);
                    const bool there = w["phase"] == "arrived" && std::fabs(w["feet"][1].get<double>() - to.y) < 0.1 && std::hypot(w["feet"][0].get<double>() - to.x, w["feet"][2].get<double>() - to.z) < 1.5;
                    ++all;
                    came += there ? 1 : 0;
                    if (!there) std::printf("  doorstep %.2f turned %.0f, %s: %s\n", static_cast<double>(doorstep), static_cast<double>(turned), in ? "in" : "out", w["phase"].get<std::string>().c_str());
                }
            }
        }
    }
    std::printf("  %d of %d came over the doorsteps\n", came, all);
    GIANT_CHECK(came == all);
    for (const float side : {0.8f, 2.0f, 3.2f}) {
        Walks f;
        world::Entity ground;
        ground.shape = world::Shape::plane;
        ground.transform.position = {60.0, 0.0, 60.0};
        ground.transform.scale = {140.0f, 1.0f, 140.0f};
        f.state.scene.add(ground);
        world::Entity crate;
        crate.shape = world::Shape::cube;
        crate.transform.position = {60.0, 0.5 * static_cast<double>(side), 60.0};
        crate.transform.scale = {side, side, side};
        crate.body = world::BodyKind::dynamic;
        crate.mass = 5000.0f;
        f.state.scene.add(crate);
        const world::EntityId who = f.person({50.0, 0.02, 60.5});
        GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
        f.physics.flush(f.state.scene);
        f.walk({}, 1);
        GIANT_CHECK(f.commands.execute("walk_to", {{"id", who}, {"to", {60.0, 0.0, 60.0}}}).ok);
        f.walk({who}, 120);
        const ai::Json w = f.walker(who);
        GIANT_CHECK(w["phase"] == "arrived" && std::hypot(w["feet"][0].get<double>() - 60.0, w["feet"][2].get<double>() - 60.0) < 0.71 * static_cast<double>(side) + 0.7);
        if (w["phase"] != "arrived") std::printf("  a crate of %.1f m: %s\n", static_cast<double>(side), w["phase"].get<std::string>().c_str());
    }
    // (Not to one behind a door that something heavy bars.)
    Walks f;
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.position = {60.0, 0.0, 60.0};
    ground.transform.scale = {140.0f, 1.0f, 140.0f};
    f.state.scene.add(ground);
    const auto put = [&](const DVec3& at, const Vec3& size, float mass) {
        world::Entity e;
        e.shape = world::Shape::cube;
        e.transform.position = at;
        e.transform.scale = size;
        if (mass > 0.0f) {
            e.body = world::BodyKind::dynamic;
            e.mass = mass;
        }
        f.state.scene.add(e);
    };
    put({60.0, 1.5, 63.0}, {6.4f, 3.0f, 0.2f}, 0.0f);
    put({57.0, 1.5, 60.0}, {0.2f, 3.0f, 6.0f}, 0.0f);
    put({63.0, 1.5, 60.0}, {0.2f, 3.0f, 6.0f}, 0.0f);
    put({58.3, 1.5, 57.0}, {2.4f, 3.0f, 0.2f}, 0.0f);
    put({61.7, 1.5, 57.0}, {2.4f, 3.0f, 0.2f}, 0.0f);
    put({60.0, 1.05, 56.6}, {1.6f, 2.1f, 0.3f}, 8000.0f);
    put({60.0, 0.4, 58.0}, {0.5f, 0.8f, 0.5f}, 30.0f);
    const world::EntityId who = f.person({60.0, 0.02, 50.0});
    GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
    f.physics.flush(f.state.scene);
    f.walk({}, 1);
    GIANT_CHECK(f.commands.execute("walk_to", {{"id", who}, {"to", {60.0, 0.0, 58.0}}}).ok);
    f.walk({who}, 120);
    GIANT_CHECK(f.walker(who)["phase"] == "failed");
}

GIANT_TEST("mesh collision: a cave placed at a hole in the ground is walked into down its mouth, to its end and out") {
    Walks f;
    world::Terrain& t = f.state.scene.terrain;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 0; ++cx) t.set({cx, cz}, world::Terrain::Heights(usize{t.samples()} * t.samples(), 10.0f));
    }
    // Down from the ground's edge, 45 m long, rough and winding, 4 m wide, seen from within.
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> any(-0.05f, 0.05f);
    constexpr int k_along = 180, k_round = 40;
    const auto bend = [](float u) { return 6.0f * std::sin(0.15f * u); };
    std::vector<Vec3> ring, c;
    for (int i = 0; i <= k_along; ++i) {
        const float u = 45.0f * static_cast<float>(i) / k_along, down = -std::min(4.0f, 0.4f * u);
        for (int j = 0; j < k_round; ++j) {
            const float v = 6.2831853f * static_cast<float>(j) / k_round;
            ring.push_back({u, down + 1.0f + std::max(-1.0f, 2.0f * std::sin(v)) + any(rng), bend(u) + 2.0f * std::cos(v) + any(rng)});
        }
    }
    for (int i = 0; i < k_along; ++i) {
        for (int j = 0; j < k_round; ++j) {
            const Vec3 &p = ring[static_cast<usize>(i * k_round + j)], &q = ring[static_cast<usize>(i * k_round + (j + 1) % k_round)];
            const Vec3 &r = ring[static_cast<usize>((i + 1) * k_round + j)], &s = ring[static_cast<usize>((i + 1) * k_round + (j + 1) % k_round)];
            c.insert(c.end(), {p, q, r, q, s, r});
        }
    }
    const std::string path = f.file("cave.glb");
    write_file(path, {{k_plain, c}});
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    f.put(path, {63.7, 10.0, 32.0});
    const world::EntityId who = f.person({55.0, 10.0, 32.0});
    GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
    f.physics.flush(f.state.scene);
    const auto go = [&](const DVec3& to) {
        const ai::CommandResult asked = f.commands.execute("walk_to", {{"id", who}, {"to", {to.x, to.y, to.z}}});
        GIANT_CHECK(asked.ok);
        f.walk({who}, 80.0);
        const ai::Json w = f.walker(who);
        GIANT_CHECK(w["phase"] == "arrived");
        GIANT_CHECK_NEAR(w["feet"][1].get<double>(), to.y, 0.2);
        GIANT_CHECK(std::hypot(w["feet"][0].get<double>() - to.x, w["feet"][2].get<double>() - to.z) < 1.2);
        std::printf("  %s at (%.1f, %.1f, %.1f)\n", w["phase"].get<std::string>().c_str(), w["feet"][0].get<double>(), w["feet"][1].get<double>(), w["feet"][2].get<double>());
    };
    go({63.7 + 42.0, 6.0, 32.0 + static_cast<double>(bend(42.0f))});
    go({55.0, 10.0, 32.0});
}

GIANT_TEST("mesh collision: thousands of detailed things come and go with nothing waited for, and rubble lies still on them") {
    Fixture f;
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> any(0.0f, 1.0f);
#ifdef NDEBUG
    constexpr int k_files = 12, k_round = 90, k_put = 6000, k_balls = 1500;
#else
    constexpr int k_files = 4, k_round = 40, k_put = 600, k_balls = 100;
#endif
    // Boulders of their own, 2 to 4 m round, bumpy (16,000 triangles each).
    std::vector<std::string> files;
    for (int n = 0; n < k_files; ++n) {
        const float big = 1.0f + any(rng), a = 6.0f * any(rng), b = 6.0f * any(rng);
        const auto at = [&](int i, int j) {
            const float u = 3.14159265f * static_cast<float>(i) / k_round, v = 6.2831853f * static_cast<float>(j % k_round) / k_round;
            const float r = big * (1.0f + 0.15f * std::sin(3.0f * u + a) * std::cos(2.0f * v + b) + 0.03f * std::sin(17.0f * u) * std::sin(13.0f * v));
            return Vec3{r * std::sin(u) * std::cos(v), r * std::cos(u), r * std::sin(u) * std::sin(v)};
        };
        std::vector<Vec3> c;
        for (int i = 0; i < k_round; ++i) {
            for (int j = 0; j < k_round; ++j) {
                for (const Vec3& p : {at(i, j), at(i + 1, j + 1), at(i + 1, j), at(i, j), at(i, j + 1), at(i + 1, j + 1)}) c.push_back(p);
            }
        }
        files.push_back(f.file(("boulder" + std::to_string(n) + ".glb").c_str()));
        write_file(files.back(), {{k_plain, c}});
        GIANT_CHECK(f.meshes->load(files.back()).mesh != nullptr);
    }
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.scale = {400.0f, 1.0f, 400.0f};
    f.state.scene.add(ground);
    f.physics.update(f.state.scene, f.state.scene.take_changes(), 0.0);
    double longest = 0.0, all = 0.0;
    int frames = 0;
    const auto frame = [&](double dt) {
        const world::SceneChanges changed = f.state.scene.take_changes();
        const giant::test::Work start;
        f.physics.update(f.state.scene, changed, dt);
        const double ms = start.ms();
        longest = std::max(longest, ms);
        all += ms;
        ++frames;
    };
    // Streamed in a hundred a frame, turned and at sizes of their own.
    std::vector<world::EntityId> put;
    const auto one = [&] {
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = files[static_cast<usize>(any(rng) * 0.999f * k_files)];
        e.transform.position = {static_cast<double>(any(rng) * 380.0f - 190.0f), 0.0, static_cast<double>(any(rng) * 380.0f - 190.0f)};
        e.transform.rotation = normalize(Quat{any(rng) - 0.5f, any(rng) - 0.5f, any(rng) - 0.5f, any(rng) + 0.1f});
        const float size = 0.5f + any(rng);
        e.transform.scale = {size, size * (0.7f + 0.6f * any(rng)), size};
        return f.state.scene.add(e);
    };
    while (static_cast<int>(put.size()) < k_put) {
        for (int k = 0; k < 100; ++k) put.push_back(one());
        frame(0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (int k = 0; k < 20000 && f.shapes->stats().waiting != 0; ++k) {
        frame(0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    frame(0.0);
    const MeshCollision::Stats s = f.shapes->stats();
    GIANT_CHECK(s.shapes == static_cast<u32>(k_files) && s.failed == 0); // (one a file, however many stand)
    std::printf("  %d put, %u shapes: %.2f ms a frame, the longest %.2f ms\n", k_put, s.shapes, all / frames, longest);
#ifdef NDEBUG
    GIANT_CHECK(longest < 60.0);
#endif
    // Balls and boxes rain on them; half of what stands goes and comes meanwhile.
    std::vector<world::EntityId> rain;
    for (int k = 0; k < k_balls; ++k) {
        world::Entity e;
        e.shape = k % 2 == 0 ? world::Shape::sphere : world::Shape::cube;
        e.body = world::BodyKind::dynamic;
        e.transform.scale = Vec3{1.0f, 1.0f, 1.0f} * (0.3f + 0.5f * any(rng));
        e.transform.position = {static_cast<double>(any(rng) * 100.0f - 50.0f), static_cast<double>(5.0f + 20.0f * any(rng)), static_cast<double>(any(rng) * 100.0f - 50.0f)};
        rain.push_back(f.state.scene.add(e));
    }
    f.physics.flush(f.state.scene);
    f.physics.set_simulating(true);
    longest = all = 0.0;
    frames = 0;
    for (int k = 0; k < 900; ++k) {
        if (k < 300) {
            for (int n = 0; n < 5; ++n) {
                const usize q = static_cast<usize>(any(rng) * 0.999f * static_cast<float>(put.size()));
                f.state.scene.remove(put[q]);
                put[q] = one();
            }
        }
        frame(1.0 / 60.0);
    }
    // Then: nothing through the ground, and the boxes at rest (a ball rolls on where it is level).
    const auto where = [&](world::EntityId id) {
        const auto p = f.physics.poses().find(id);
        return p != f.physics.poses().end() ? p->second.position : f.state.scene.find(id)->transform.position;
    };
    std::vector<DVec3> was;
    for (const world::EntityId id : rain) was.push_back(where(id));
    for (int k = 0; k < 60; ++k) f.physics.update(f.state.scene, {}, 1.0 / 60.0);
    int under = 0, moving = 0;
    for (usize k = 0; k < rain.size(); ++k) {
        const DVec3 at = where(rain[k]), by = at - was[k];
        under += !(at.y > 0.0) ? 1 : 0;
        moving += k % 2 == 1 && std::hypot(by.x, by.y, by.z) > 0.01 ? 1 : 0;
    }
    std::printf("  %d fallen on them: %d through the ground, %d boxes still moving after 15 s, %.2f ms a frame, the longest %.2f ms\n", k_balls, under, moving, all / frames, longest);
    GIANT_CHECK(under == 0);
    GIANT_CHECK(moving <= k_balls / 200);
}

GIANT_TEST("mesh collision: people come out of a raised doorway from anywhere in the room, whichever way the house is turned") {
    // (Aslant to the map's samples, the yard behind the jamb looked like a ledge beside the top step.)
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> any(0.0f, 1.0f);
#ifdef NDEBUG
    constexpr int k_houses = 9;
#else
    constexpr int k_houses = 3;
#endif
    Walks f;
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.position = {60.0, 0.0, 60.0};
    ground.transform.scale = {140.0f, 1.0f, 140.0f};
    f.state.scene.add(ground);
    std::vector<world::EntityId> who;
    std::vector<DVec3> yards;
    for (int k = 0; k < k_houses; ++k) {
        const float width = 1.0f + 0.3f * any(rng), door = -1.9f + 3.8f * any(rng), floor = 0.55f + 0.6f * any(rng);
        const std::string path = f.file(("raised" + std::to_string(k) + ".glb").c_str());
        std::vector<Vec3> shell = house(width, door, floor);
        for (Vec3& p : shell) p = p + Vec3{any(rng) - 0.5f, any(rng) - 0.5f, any(rng) - 0.5f} * 4e-6f; // (as uneven as files are)
        write_file(path, {{k_plain, shell}});
        GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = path;
        e.transform.position = {15.0 + 25.0 * (k % 3) + static_cast<double>(any(rng)), 0.0, 15.0 + 25.0 * (k / 3) + static_cast<double>(any(rng))};
        e.transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(360.0f * any(rng)));
        f.state.scene.add(e);
        const auto in_world = [&](const Vec3& p) {
            const Vec3 r = rotate(e.transform.rotation, p);
            return e.transform.position + DVec3{r.x, r.y, r.z};
        };
        for (int n = 0; n < 3; ++n) {
            who.push_back(f.person(in_world({-1.8f + 1.8f * static_cast<float>(n), floor + 0.01f, 1.0f})));
            yards.push_back(in_world({-1.5f + 1.5f * static_cast<float>(n), 0.0f, -7.0f}));
        }
    }
    GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
    f.walk({}, 1);
    for (usize k = 0; k < who.size(); ++k) {
        GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[k]}, {"to", {yards[k].x, 0.0, yards[k].z}}}).ok);
    }
    f.walk(who, 40);
    for (usize k = 0; k < who.size(); ++k) {
        const ai::Json w = f.walker(who[k]);
        GIANT_CHECK(w["phase"] == "arrived" && std::fabs(w["feet"][1].get<double>()) < 0.05);
    }
}

GIANT_TEST("mesh collision: a crowd keeps off a bank too steep to stand on as off a ledge") {
    for (const float degrees : {90.0f, 65.0f, 48.0f}) {
        constexpr float k_high = 0.9f;
        constexpr int k_people = 14;
        std::vector<Vec3> bank;
        add_box(bank, {-8.0f, -0.5f, -8.0f}, {0.0f, k_high, 8.0f});
        if (degrees < 89.0f) {
            const float out = k_high / std::tan(degrees_to_radians(degrees));
            const Vec3 a{0.0f, k_high, -8.0f}, b{0.0f, k_high, 8.0f}, c{out, 0.0f, 8.0f}, d{out, 0.0f, -8.0f};
            bank.insert(bank.end(), {a, b, c, a, c, d});
        }
        Walks f;
        world::Entity ground;
        ground.shape = world::Shape::plane;
        ground.transform.position = {40.0, 0.0, 40.0};
        ground.transform.scale = {140.0f, 1.0f, 140.0f};
        f.state.scene.add(ground);
        const std::string path = f.file("bank.glb");
        write_file(path, {{k_plain, bank}});
        GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
        world::Entity e;
        e.shape = world::Shape::mesh;
        e.mesh = path;
        e.transform.position = {40.1, 0.0, 40.2};
        f.state.scene.add(e);
        std::vector<world::EntityId> who;
        for (int k = 0; k < k_people; ++k) who.push_back(f.person({33.6 + 0.8 * (k % 3), static_cast<double>(k_high) + 0.02, 37.0 + 0.9 * (k / 3)}));
        GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
        f.physics.flush(f.state.scene);
        f.walk({}, 1);
        for (int round = 0; round < 2; ++round) { // to one spot by its lip, then along it
            for (int k = 0; k < k_people; ++k) {
                const double z = round == 0 ? 40.0 : 36.0 + 0.6 * k;
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[static_cast<usize>(k)]}, {"to", {39.5, k_high, z}}, {"speed", 1.4 + 0.3 * (k % 4)}}).ok);
            }
            f.walk(who, 20);
        }
        int fell = 0;
        for (const world::EntityId id : who) fell += f.walker(id)["feet"][1].get<double>() < static_cast<double>(k_high) - 0.3 ? 1 : 0;
        GIANT_CHECK(fell <= 1); // (6 of the 14 did; with the lip seen to its end none of 14 in 72 crowds begun a centimetre apart, before that one in every fifth)
    }
}

namespace {

// A deck on nothing, 2 m over the ground, its middle at `at`: boxes as given (x and z from, to), no rail anywhere.
constexpr float k_deck = 2.0f;
void put_deck(Walks& f, const DVec3& at, std::initializer_list<std::array<float, 4>> parts, float turned = 0.0f) {
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.position = {40.0, 0.0, 40.0};
    ground.transform.scale = {140.0f, 1.0f, 140.0f};
    f.state.scene.add(ground);
    std::vector<Vec3> deck;
    for (const auto& [x0, z0, x1, z1] : parts) add_box(deck, {x0, k_deck - 0.3f, z0}, {x1, k_deck, z1});
    const std::string path = f.file("deck.glb");
    write_file(path, {{k_plain, deck}});
    GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = path;
    e.transform.position = at;
    e.transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(turned));
    f.state.scene.add(e);
}
bool on_deck(Walks& f, world::EntityId id) { return f.walker(id)["feet"][1].get<double>() > static_cast<double>(k_deck) - 0.3; }

} // namespace

GIANT_TEST("mesh collision: on a narrow walkway one who rests lets others by, and people pass each other both ways") {
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> any(-1.0, 1.0);
    const DVec3 up{0.0, static_cast<double>(k_deck), 0.0};
    for (const float width : {1.0f, 1.2f, 1.35f, 1.5f}) {
        for (int round = 0; round < 3; ++round) { // (wherever the map's samples lie on it)
            Walks f;
            const DVec3 at{40.0 + 0.25 * any(rng), 0.0, 40.0 + 0.25 * any(rng)};
            put_deck(f, at, {{-8.0f, -0.5f * width, 8.0f, 0.5f * width}, {-12.0f, -2.0f, -8.0f, 2.0f}, {8.0f, -2.0f, 12.0f, 2.0f}});
            const world::EntityId rests = f.person(at + up + DVec3{-9.0, 0.02, 0.0}), passes = f.person(at + up + DVec3{-10.5, 0.02, any(rng)});
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            GIANT_CHECK(f.commands.execute("walk_to", {{"id", rests}, {"to", {at.x + 2.0 * any(rng), k_deck, at.z}}}).ok);
            f.walk({rests}, 25);
            GIANT_CHECK(f.walker(rests)["phase"] == "arrived" && on_deck(f, rests));
            GIANT_CHECK(f.commands.execute("walk_to", {{"id", passes}, {"to", {at.x + 10.0, k_deck, at.z}}}).ok);
            f.walk({passes}, 60);
            GIANT_CHECK(f.walker(passes)["phase"] == "arrived");
            GIANT_CHECK(on_deck(f, rests) && on_deck(f, passes));
        }
    }
    int came = 0, fell = 0;
    for (const float width : {1.0f, 1.2f, 1.5f}) {
        for (int round = 0; round < 3; ++round) {
            Walks f;
            const DVec3 at{40.0 + 0.25 * any(rng), 0.0, 40.0 + 0.25 * any(rng)};
            put_deck(f, at, {{-6.0f, -0.5f * width, 6.0f, 0.5f * width}, {-12.0f, -3.0f, -6.0f, 3.0f}, {6.0f, -3.0f, 12.0f, 3.0f}});
            std::vector<world::EntityId> who;
            const auto side = [](int k) { return k % 2 != 0 ? 1.0 : -1.0; };
            for (int k = 0; k < 10; ++k) who.push_back(f.person(at + up + DVec3{side(k) * (8.5 + 0.8 * (k / 2 % 2)), 0.02, 0.9 * (k / 4) - 0.9}));
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (int k = 0; k < 10; ++k) {
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[static_cast<usize>(k)]}, {"to", {at.x - side(k) * 9.0, k_deck, at.z + 0.5 * (k / 2) - 1.0}}}).ok);
            }
            f.walk(who, 90);
            for (const world::EntityId id : who) {
                came += f.walker(id)["phase"] == "arrived" ? 1 : 0;
                fell += on_deck(f, id) ? 0 : 1;
            }
        }
    }
    GIANT_CHECK(came >= 87 && fell == 0); // (of 90; 60 or so with a crowd's room kept from both its edges)
}

GIANT_TEST("mesh collision: one sent to an edge goes to it, and stays up") {
    std::mt19937 rng(4);
    std::uniform_real_distribution<double> any(-1.0, 1.0);
    const DVec3 up{0.0, static_cast<double>(k_deck), 0.0};
    for (const double off : {0.05, 0.25, 0.5}) { // metres from the edge
        for (const DVec3& from : {DVec3{-6.0, 0.02, 0.0}, DVec3{-4.0, 0.02, -4.0}, DVec3{-0.8, 0.02, -4.5}}) { // head-on, aslant, along it
            for (int round = 0; round < 3; ++round) {
                Walks f;
                const DVec3 at{40.0 + 0.25 * any(rng), 0.0, 40.0 + 0.25 * any(rng)};
                put_deck(f, at, {{-10.0f, -6.0f, 0.0f, 6.0f}});
                const world::EntityId id = f.person(at + up + from);
                GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
                f.physics.flush(f.state.scene);
                f.walk({}, 1);
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", id}, {"to", {at.x - off, k_deck, at.z}}}).ok);
                f.walk({id}, 30);
                for (int k = 0; k < 20; ++k) f.walk({}, 0.1);
                const ai::Json w = f.walker(id);
                GIANT_CHECK(w["phase"] == "arrived" && on_deck(f, id));
                // (Its own half width and where it counts as there; it was 0.95 with a crowd's room kept by one alone.)
                GIANT_CHECK(std::hypot(w["feet"][0].get<double>() - (at.x - off), w["feet"][2].get<double>() - at.z) < 0.78);
            }
        }
    }
}

GIANT_TEST("mesh collision: people crossing a dam with steep banks both ways keep on its top") {
    // (Beside their way, the bank's face level along it: 3 in 10 walked off onto it.)
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> any(-1.0, 1.0);
    constexpr float k_high = 0.9f;
    const auto side = [](int k) { return k % 2 != 0 ? 1.0 : -1.0; };
    int came = 0, fell = 0, all = 0;
    for (const auto& [width, degrees] : {std::pair{3.0f, 48.0f}, std::pair{3.0f, 65.0f}, std::pair{1.0f, 48.0f}}) {
        for (int round = 0; round < 5; ++round) {
            Walks f;
            const DVec3 at{40.0 + 0.25 * any(rng), 0.0, 40.0 + 0.25 * any(rng)};
            world::Entity ground;
            ground.shape = world::Shape::plane;
            ground.transform.position = {40.0, 0.0, 40.0};
            ground.transform.scale = {140.0f, 1.0f, 140.0f};
            f.state.scene.add(ground);
            const float half = width * 0.5f, out = half + k_high / std::tan(degrees_to_radians(degrees));
            std::vector<Vec3> dam;
            add_box(dam, {-12.0f, -0.5f, -3.0f}, {-6.0f, k_high, 3.0f});
            add_box(dam, {6.0f, -0.5f, -3.0f}, {12.0f, k_high, 3.0f});
            add_box(dam, {-6.0f, -0.5f, -half}, {6.0f, k_high, half});
            for (const float z : {1.0f, -1.0f}) {
                const Vec3 a{-6.0f, k_high, z * half}, b{6.0f, k_high, z * half}, c{6.0f, 0.0f, z * out}, d{-6.0f, 0.0f, z * out};
                if (z > 0.0f) dam.insert(dam.end(), {a, c, b, a, d, c});
                else dam.insert(dam.end(), {a, b, c, a, c, d});
            }
            const std::string path = f.file("dam.glb");
            write_file(path, {{k_plain, dam}});
            GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
            world::Entity e;
            e.shape = world::Shape::mesh;
            e.mesh = path;
            e.transform.position = at;
            f.state.scene.add(e);
            std::vector<world::EntityId> who;
            for (int k = 0; k < 10; ++k) who.push_back(f.person(at + DVec3{side(k) * (8.5 + 0.8 * (k / 2 % 2)), static_cast<double>(k_high) + 0.02, 0.9 * (k / 4) - 0.9}));
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (int k = 0; k < 10; ++k) {
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[static_cast<usize>(k)]}, {"to", {at.x - side(k) * 9.0, k_high, at.z + 0.5 * (k / 2) - 1.0}}}).ok);
            }
            f.walk(who, 90);
            for (const world::EntityId id : who) {
                const ai::Json w = f.walker(id);
                came += w["phase"] == "arrived" ? 1 : 0;
                fell += w["feet"][1].get<double>() < static_cast<double>(k_high) - 0.3 ? 1 : 0;
                ++all;
            }
        }
    }
    std::printf("  %d of %d came across, %d walked off\n", came, all, fell);
    GIANT_CHECK(came * 100 >= all * 85 && fell * 100 <= all * 10); // (96 and 4 in a hundred; 72 and 30 before)
}

GIANT_TEST("mesh collision: one alone gets round the bends of a walkway that lies aslant") {
    std::mt19937 rng(6);
    std::uniform_real_distribution<double> any(-1.0, 1.0);
    for (const float width : {1.2f, 2.0f}) {
        for (int round = 0; round < 10; ++round) { // (there and back: each bend from both its sides)
            Walks f;
            const DVec3 at{40.0 + 0.25 * any(rng), 0.0, 40.0 + 0.25 * any(rng)};
            const float half = 0.5f * width, turned = 30.0f;
            put_deck(f, at, {{-8.0f, -half, half, half}, {-half, half, half, 8.0f}, {half, 8.0f - width, 8.0f, 8.0f}}, turned);
            const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(turned));
            const auto spot = [&](float x, float z) {
                const Vec3 p = rotate(turn, {x, k_deck, z});
                return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
            };
            const DVec3 one = spot(-7.0f, 0.3f * half * static_cast<float>(any(rng))), other = spot(7.0f, 8.0f - half);
            const world::EntityId id = f.person(one + DVec3{0.0, 0.02, 0.0});
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (const DVec3& to : {other, one}) {
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", id}, {"to", {to.x, to.y, to.z}}}).ok);
                f.walk({id}, 40);
                GIANT_CHECK(f.walker(id)["phase"] == "arrived" && on_deck(f, id));
            }
        }
    }
}

GIANT_TEST("mesh collision: crowds pass each other on narrow walkways that lie aslant, straight and bent") {
    // (At the mouth of one aslant the drops on both its sides lie ahead: all stepped back from it, for good.)
    std::mt19937 rng(7);
    const auto any = [&] { return static_cast<double>(rng()) / 2147483648.0 - 1.0; }; // (the same with every library)
    int came = 0, fell = 0, all = 0;
    for (const float width : {1.0f, 1.2f}) {
        for (const float turned : {30.0f, 60.0f, 75.0f}) {
            for (const bool bent : {false, true}) {
                for (int round = 0; round < 2; ++round) {
                    Walks f;
                    const DVec3 at{40.0 + 0.25 * any(), 0.0, 40.0 + 0.25 * any()};
                    const float half = 0.5f * width;
                    if (bent) {
                        put_deck(f, at, {{-6.0f, -half, half, half}, {-half, half, half, 6.0f}, {-12.0f, -3.0f, -6.0f, 3.0f}, {-3.0f, 6.0f, 3.0f, 12.0f}}, turned);
                    } else {
                        put_deck(f, at, {{-6.0f, -half, 6.0f, half}, {-12.0f, -3.0f, -6.0f, 3.0f}, {6.0f, -3.0f, 12.0f, 3.0f}}, turned);
                    }
                    const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(turned));
                    // `along` metres out from the walkway's middle on the one side or the other, `across` to the side.
                    const auto spot = [&](bool other, float along, float across) {
                        const Vec3 p = rotate(turn, !other ? Vec3{-along, k_deck, across} : bent ? Vec3{across, k_deck, along} : Vec3{along, k_deck, across});
                        return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
                    };
                    std::vector<world::EntityId> who;
                    for (int k = 0; k < 10; ++k) {
                        const float along = 8.5f + 0.8f * static_cast<float>(k / 2 % 2), across = 0.9f * static_cast<float>(k / 4) - 0.9f;
                        who.push_back(f.person(spot(k % 2 != 0, along, across) + DVec3{0.0, 0.02, 0.0}));
                    }
                    GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
                    f.physics.flush(f.state.scene);
                    f.walk({}, 1);
                    for (int k = 0; k < 10; ++k) {
                        const DVec3 to = spot(k % 2 == 0, 9.0f, 0.5f * static_cast<float>(k / 2) - 1.0f);
                        GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[static_cast<usize>(k)]}, {"to", {to.x, to.y, to.z}}}).ok);
                    }
                    f.walk(who, 90);
                    for (const world::EntityId id : who) {
                        came += f.walker(id)["phase"] == "arrived" ? 1 : 0;
                        fell += on_deck(f, id) ? 0 : 1;
                        ++all;
                    }
                }
            }
        }
    }
    std::printf("  %d of %d came across, %d fell\n", came, all, fell);
    // (45 in a hundred before; 96 now, and a metre is as wide as two of them: which of them jam is chance.)
    GIANT_CHECK(came * 100 >= all * 80 && fell <= 1);
}

namespace {
// A tower of `storeys`, 10 x 8 m inside, 3 m each: a flight of stairs from each to the next by its +z wall (up along
// x), two rooms on each with a doorway between. In by a doorway at x -2 of the -z wall, its floor 0.1 up.
std::vector<Vec3> tower(int storeys) {
    std::vector<Vec3> m;
    const float x = 5.0f, z = 4.0f, w = 0.2f;
    add_box(m, {-x - w, -0.6f, -z - w}, {x + w, 0.1f, z + w});
    for (int n = 0; n < storeys; ++n) {
        const float y = 0.1f + 3.0f * static_cast<float>(n), top = y + 2.75f, next = y + 3.0f;
        if (n == 0) {
            add_box(m, {-x - w, y, -z - w}, {-2.5f, top, -z});
            add_box(m, {-1.5f, y, -z - w}, {x + w, top, -z});
            add_box(m, {-2.5f, y + 2.1f, -z - w}, {-1.5f, top, -z});
        } else {
            add_box(m, {-x - w, y, -z - w}, {x + w, top, -z});
        }
        add_box(m, {-x - w, y, z}, {x + w, top, z + w});
        add_box(m, {-x - w, y, -z}, {-x, top, z});
        add_box(m, {x, y, -z}, {x + w, top, z});
        add_box(m, {2.0f, y, -z}, {2.15f, top, -1.5f});
        add_box(m, {2.0f, y, -0.5f}, {2.15f, top, 2.6f});
        add_box(m, {2.0f, y + 2.1f, -1.5f}, {2.15f, top, -0.5f});
        if (n + 1 == storeys) {
            add_box(m, {-x - w, top, -z - w}, {x + w, next, z + w});
            continue;
        }
        add_box(m, {-x - w, top, -z - w}, {x + w, next, 2.6f});
        add_box(m, {-x - w, top, 2.6f}, {-3.5f, next, z + w});
        add_box(m, {1.3f, top, 2.6f}, {x + w, next, z + w});
        for (int k = 0; k < 16; ++k) {
            const float up = y + 3.0f * static_cast<float>(k + 1) / 16.0f, from = -3.5f + 0.3f * static_cast<float>(k);
            add_box(m, {from, up - 0.22f, 2.6f}, {from + 0.3f, up, z});
        }
    }
    return m;
}
} // namespace

GIANT_TEST("mesh collision: people walk from room to room up and down a building's storeys, at any angle") {
    const std::string seed = giant::environment_path("GIANT_TOWER_SEED").string();
    // (In the last two people who meet in a doorway, and at the side of a stair's foot, had held each other up for good.)
#ifdef NDEBUG
    std::vector<u32> seeds = {3, 105, 159};
#else
    std::vector<u32> seeds = {3};
#endif
    if (!seed.empty()) seeds = {static_cast<u32>(std::atoi(seed.c_str()))};
    int came = 0, all = 0, told = 0;
#ifdef NDEBUG
    constexpr int k_towers = 12;
#else
    constexpr int k_towers = 3;
#endif
    for (const u32 start : seeds) {
        std::mt19937 rng(start);
        const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
        for (int n = 0; n < k_towers; ++n) {
            Walks f;
            world::Entity ground;
            ground.shape = world::Shape::plane;
            ground.transform.position = {60.0, 0.0, 60.0};
            ground.transform.scale = {140.0f, 1.0f, 140.0f};
            f.state.scene.add(ground);
            const int storeys = 2 + n % 4;
            const std::string path = f.file("tower.glb");
            write_file(path, {{k_plain, tower(storeys)}});
            GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
            const DVec3 at{any(50.0, 78.0), 0.0, any(50.0, 78.0)};
            const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(any(0.0, 6.28)));
            world::Entity e;
            e.shape = world::Shape::mesh;
            e.mesh = path;
            e.transform.position = at;
            e.transform.rotation = turn;
            f.state.scene.add(e);
            const auto spot = [&](int storey, bool right, double across, double z) {
                const Vec3 p = rotate(turn, Vec3{static_cast<float>(right ? 2.8 + 1.5 * across : -4.2 + 5.4 * across), 0.1f + 3.0f * static_cast<float>(storey), static_cast<float>(z)});
                return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
            };
            // Two to a storey (or one alone in the house), each sent to four rooms in turn.
            std::vector<world::EntityId> who;
            for (int k = 0; k < (n % 8 >= 4 ? 1 : 2 * storeys); ++k) who.push_back(f.person(spot(k / 2, k % 2 != 0, 0.5, -2.0) + DVec3{0.0, 0.02, 0.0}));
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (int round = 0; round < 4; ++round) {
                std::vector<DVec3> to;
                for (usize k = 0; k < who.size(); ++k) {
                    // (Drawn one by one: in which order a call's arguments are is the compiler's choice.)
                    const int storey = static_cast<int>(rng() % static_cast<u32>(storeys));
                    const bool right = rng() % 2 != 0;
                    const double across = any(0.0, 1.0), z = any(-3.2, 1.6);
                    to.push_back(spot(storey, right, across, z));
                    const auto sent = f.commands.execute("walk_to", {{"id", who[k]}, {"to", {to[k].x, to[k].y, to[k].z}}});
                    if (!sent.ok) std::printf("  tower %d one %zu round %d: refused, %s\n", n, k, round, sent.error.c_str());
                }
                f.walk(who, 120);
                for (usize k = 0; k < who.size(); ++k) {
                    const ai::Json w = f.walker(who[k]);
                    if (!w.is_object()) { // (refused before it ever walked: no way there)
                        ++all;
                        continue;
                    }
                    const DVec3 feet{w["feet"][0].get<double>(), w["feet"][1].get<double>(), w["feet"][2].get<double>()};
                    const bool there = w["phase"] == "arrived" && std::fabs(feet.y - to[k].y) < 0.3 && std::hypot(feet.x - to[k].x, feet.z - to[k].z) < 1.5;
                    ++all;
                    came += there ? 1 : 0;
                    if (!there && told++ < 10) {
                        std::printf("  tower %d (%d storeys) one %zu round %d: %s (%s) at height %.2f, %.2f m off, sent to height %.2f\n", n, storeys, k, round, w["phase"].get<std::string>().c_str(), w.value("reason", std::string()).c_str(), feet.y,
                                    std::hypot(feet.x - to[k].x, feet.z - to[k].z), to[k].y);
                    }
                }
            }
        }
    }
    std::printf("  %d of %d came to the room they were sent to\n", came, all);
    // (All but two or three in a thousand, over 14,400 walks. 6 before.)
    GIANT_CHECK(came * 200 >= all * 199);
}

GIANT_TEST("mesh collision: people walk up and down stairs of every size, set square or not, past each other") {
    const std::string seed = giant::environment_path("GIANT_STAIRS_SEED").string();
    std::mt19937 rng(seed.empty() ? 5u : static_cast<u32>(std::atoi(seed.c_str())));
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    int came = 0, all = 0, n = 0;
#ifdef NDEBUG
    const std::vector<float> rises = {0.18f, 0.22f, 0.25f, 0.28f, 0.3f}, treads = {0.22f, 0.25f, 0.3f, 0.36f};
#else
    const std::vector<float> rises = {0.25f}, treads = {0.25f, 0.3f};
#endif
    for (const float rise : rises) {
        for (const float tread : treads) {
            int here = 0, of = 0;
            for (int turned = 0; turned < 2; ++turned, ++n) {
                Walks f;
                world::Entity ground;
                ground.shape = world::Shape::plane;
                ground.transform.position = {60.0, 0.0, 60.0};
                ground.transform.scale = {140.0f, 1.0f, 140.0f};
                f.state.scene.add(ground);
                // 1.6 m wide, solid under its treads, up along x to a deck.
                std::vector<Vec3> m;
                const int steps = static_cast<int>(std::lround(3.0f / rise));
                for (int k = 0; k < steps; ++k) add_box(m, {tread * static_cast<float>(k), 0.0f, -0.8f}, {tread * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 0.8f});
                const float end = tread * static_cast<float>(steps), top = rise * static_cast<float>(steps);
                add_box(m, {end, top - 0.3f, -2.5f}, {end + 5.0f, top, 2.5f});
                const std::string path = f.file("stairs.glb");
                write_file(path, {{k_plain, m}});
                GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
                const double x = any(50.0, 70.0), z = any(50.0, 70.0), way = any(0.0, 6.28);
                const DVec3 at{x, 0.0, z};
                const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turned != 0 ? static_cast<float>(way) : degrees_to_radians(static_cast<float>(90 * (n / 2 % 4))));
                world::Entity e;
                e.shape = world::Shape::mesh;
                e.mesh = path;
                e.transform.position = at;
                e.transform.rotation = turn;
                f.state.scene.add(e);
                const auto spot = [&](bool up, double off, double across) {
                    const Vec3 p = rotate(turn, Vec3{up ? end + static_cast<float>(off) : -static_cast<float>(off), up ? top : 0.0f, static_cast<float>(across)});
                    return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
                };
                std::vector<world::EntityId> who;
                for (int k = 0; k < 4; ++k) who.push_back(f.person(spot(k % 2 != 0, 1.5 + 1.2 * (k / 2), -0.6) + DVec3{0.0, 0.02, 0.0}));
                GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
                f.physics.flush(f.state.scene);
                f.walk({}, 1);
                for (int round = 0; round < 3; ++round) {
                    std::vector<DVec3> to;
                    for (usize k = 0; k < who.size(); ++k) {
                        const double across = any(-1.5, 1.5);
                        to.push_back(spot((k + static_cast<usize>(round)) % 2 == 0, 1.5 + 1.2 * static_cast<double>(k / 2), across));
                        (void)f.commands.execute("walk_to", {{"id", who[k]}, {"to", {to[k].x, to[k].y, to[k].z}}});
                    }
                    f.walk(who, 60);
                    for (usize k = 0; k < who.size(); ++k) {
                        ++of;
                        const ai::Json w = f.walker(who[k]);
                        if (!w.is_object()) continue; // (refused before it ever walked: no way there)
                        const DVec3 feet{w["feet"][0].get<double>(), w["feet"][1].get<double>(), w["feet"][2].get<double>()};
                        const bool there = w["phase"] == "arrived" && std::fabs(feet.y - to[k].y) < 0.3 && std::hypot(feet.x - to[k].x, feet.z - to[k].z) < 1.5;
                        here += there ? 1 : 0;
                        const Vec3 l = rotate(conjugate(turn), Vec3{static_cast<float>(feet.x - at.x), static_cast<float>(feet.y), static_cast<float>(feet.z - at.z)});
                        if (!there) std::printf("  flight %d one %zu round %d: %s (%s) at %.2f %.2f %.2f, sent to height %.2f\n", n, k, round, w["phase"].get<std::string>().c_str(), w.value("reason", std::string()).c_str(), static_cast<double>(l.x), static_cast<double>(l.y), static_cast<double>(l.z), to[k].y);
                    }
                }
            }
            if (here != of) std::printf("  steps of %.2f m, %.2f deep: %d of %d came\n", static_cast<double>(rise), static_cast<double>(tread), here, of);
            came += here;
            all += of;
        }
    }
    std::printf("  %d of %d came up or down\n", came, all);
    GIANT_CHECK(came * 100 >= all * 99);
}

GIANT_TEST("mesh collision: people walk over a bridge and under it at once, and into a cave under the hill others walk on") {
    int came = 0, all = 0;
    // (At 70 degrees a crack is left between the edge of the hill's hole and the cave's floor, and a hair's turn says where:
    // a ray went down through it, and it was taken for a cliff.)
    for (const float turned : {0.0f, 25.0f, 45.0f, 70.0f, 69.99994f, 70.00004f, 70.00009f}) {
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(turned));
        for (const bool cave : {false, true}) {
            if (!cave && turned != 70.0f && turned > 45.0f) continue;
            Walks f;
            const DVec3 at{60.0, 0.0, 60.0};
            const auto spot = [&](float x, float y, float z) {
                const Vec3 p = rotate(turn, Vec3{x, y, z});
                return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
            };
            const auto hill = [](float x, float z) { return std::clamp(0.6f * std::min(x, 14.0f - std::fabs(z)), 0.0f, 9.0f); };
            world::Terrain& t = f.state.scene.terrain;
            const usize side = t.samples();
            for (int cz = 0; cz <= 1; ++cz) {
                for (int cx = 0; cx <= 1; ++cx) {
                    world::Terrain::Heights h(side * side, 0.0f);
                    for (usize k = 0; k < h.size() && cave; ++k) {
                        const double x = world::k_cell_size * (cx + static_cast<double>(k % side) / static_cast<double>(side)), z = world::k_cell_size * (cz + static_cast<double>(k / side) / static_cast<double>(side));
                        const Vec3 l = rotate(conjugate(turn), Vec3{static_cast<float>(x - at.x), 0.0f, static_cast<float>(z - at.z)});
                        // (No ground in the mouth itself.)
                        h[k] = l.x > -1.5f && l.x < 6.5f && std::fabs(l.z) < 2.0f ? std::numeric_limits<float>::quiet_NaN() : hill(l.x, l.z);
                    }
                    t.set({cx, cz}, h);
                }
            }
            std::vector<Vec3> m;
            if (cave) {
                add_box(m, {-3.0f, -0.5f, -3.0f}, {12.0f, 0.0f, 3.0f});
                add_box(m, {12.0f, -0.5f, -6.0f}, {24.0f, 0.0f, 6.0f});
                add_box(m, {5.0f, 2.6f, -3.0f}, {12.0f, 2.9f, 3.0f});
                add_box(m, {12.0f, 2.6f, -6.0f}, {24.0f, 2.9f, 6.0f});
            } else {
                add_box(m, {-12.0f, 3.7f, -1.5f}, {12.0f, 4.0f, 1.5f});
                for (int k = 0; k < 20; ++k) {
                    const float up = 0.2f * static_cast<float>(k + 1), x = 0.3f * static_cast<float>(20 - k);
                    add_box(m, {-12.0f - x, 0.0f, -1.5f}, {-11.7f - x, up, 1.5f});
                    add_box(m, {11.7f + x, 0.0f, -1.5f}, {12.0f + x, up, 1.5f});
                }
            }
            const std::string path = f.file("built.glb");
            write_file(path, {{k_plain, m}});
            GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
            world::Entity e;
            e.shape = world::Shape::mesh;
            e.mesh = path;
            e.transform.position = at;
            e.transform.rotation = turn;
            f.state.scene.add(e);
            // Each to the spot right over it or under it, and back.
            std::vector<DVec3> low, high;
            std::vector<world::EntityId> who;
            for (int k = 0; k < 4; ++k) {
                const float x = cave ? 14.0f + 2.5f * static_cast<float>(k) : -8.0f + 5.0f * static_cast<float>(k), z = cave ? 2.0f * static_cast<float>(k % 2) : 0.0f;
                low.push_back(spot(x, 0.0f, z));
                high.push_back(spot(x, cave ? hill(x, z) : 4.0f, z));
                who.push_back(f.person(low.back() + DVec3{0.0, 0.02, 0.0}));
                who.push_back(f.person(high.back() + DVec3{0.0, 0.02, 0.0}));
            }
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            for (int round = 0; round < 2; ++round) {
                std::vector<DVec3> to;
                for (usize k = 0; k < who.size(); ++k) {
                    to.push_back((k % 2 == 0) == (round == 0) ? high[k / 2] : low[k / 2]);
                    GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[k]}, {"to", {to[k].x, to[k].y, to[k].z}}}).ok);
                }
                f.walk(who, 150);
                for (usize k = 0; k < who.size(); ++k) {
                    const ai::Json w = f.walker(who[k]);
                    const DVec3 feet{w["feet"][0].get<double>(), w["feet"][1].get<double>(), w["feet"][2].get<double>()};
                    const bool there = w["phase"] == "arrived" && std::fabs(feet.y - to[k].y) < 1.0 && std::hypot(feet.x - to[k].x, feet.z - to[k].z) < 1.5;
                    ++all;
                    came += there ? 1 : 0;
                    if (!there) std::printf("  %s turned %.0f round %d: %s at %.2f %.2f %.2f, sent to %.2f %.2f %.2f\n", cave ? "cave" : "bridge", static_cast<double>(turned), round, w["phase"].get<std::string>().c_str(), feet.x, feet.y, feet.z, to[k].x, to[k].y, to[k].z);
                }
            }
        }
    }
    std::printf("  %d of %d came to where they were sent\n", came, all);
    GIANT_CHECK(came == all);
}

GIANT_TEST("mesh collision: sent to a floor no way leads to, people walk as near as they get and say so; with stairs, or a height given loosely, they arrive") {
    std::mt19937 rng(77);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    enum class Kind : u8 { no_stairs, stairs, taken_away, loose, down, beside, buried };
    int right = 0, all = 0, told_so = 0;
    for (const Kind kind : {Kind::no_stairs, Kind::stairs, Kind::taken_away, Kind::loose, Kind::down, Kind::beside, Kind::buried}) {
#ifdef NDEBUG
        constexpr int k_runs = 6;
#else
        constexpr int k_runs = 2;
#endif
        for (int n = 0; n < k_runs; ++n) {
            Walks f;
            // (What is at a height of its own: the whole of it a few metres up, sent to height 0 when given loosely.)
            const bool given_loosely = kind == Kind::loose || kind == Kind::buried;
            const double level = given_loosely ? 7.0 : 0.0;
            world::Entity ground;
            ground.shape = world::Shape::plane;
            ground.transform.position = {60.0, kind == Kind::buried ? 0.0 : level, 60.0};
            ground.transform.scale = {140.0f, 1.0f, 140.0f};
            f.state.scene.add(ground);
            // (Buried: the plane under the whole of a terrain, level or steep where they go.)
            const double slope = kind == Kind::buried ? 0.14 * n : 0.0;
            const auto hill = [slope](double x) { return slope * std::clamp(x - 40.0, 0.0, 50.0); };
            if (kind == Kind::buried) {
                world::Terrain& terrain = f.state.scene.terrain;
                const usize side = terrain.samples();
                for (int c = 0; c < 4; ++c) {
                    world::Terrain::Heights heights(side * side);
                    for (usize k = 0; k < heights.size(); ++k) heights[k] = static_cast<float>(level + hill(world::k_cell_size * (c % 2 + static_cast<double>(k % side) / static_cast<double>(side))));
                    terrain.set({c % 2, c / 2}, heights);
                }
            }
            const float top = static_cast<float>(any(2.4, 4.5)), rise = top / static_cast<float>(std::lround(top / 0.18f)), tread = 0.3f;
            const int steps = static_cast<int>(std::lround(top / rise));
            const float end = tread * static_cast<float>(steps);
            std::vector<Vec3> deck, flight;
            add_box(deck, {end, top - 0.3f, -2.5f}, {end + 6.0f, top, 2.5f});
            for (int k = 0; k < steps; ++k) add_box(flight, {tread * static_cast<float>(k), 0.0f, -0.8f}, {tread * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 0.8f});
            const double x = any(50.0, 70.0), z = any(50.0, 70.0), way = any(0.0, 6.28);
            const DVec3 at{x, level, z};
            const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(way));
            world::EntityId stairs = 0;
            for (const bool is_deck : {true, false}) {
                if (given_loosely || (!is_deck && (kind == Kind::no_stairs || kind == Kind::down || kind == Kind::beside))) continue;
                const std::string path = f.file(is_deck ? "deck.glb" : "flight.glb");
                write_file(path, {{k_plain, is_deck ? deck : flight}});
                GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
                world::Entity e;
                e.shape = world::Shape::mesh;
                e.mesh = path;
                e.transform.position = at;
                e.transform.rotation = turn;
                const world::EntityId id = f.state.scene.add(e);
                if (!is_deck) stairs = id;
            }
            const auto spot = [&](bool up, double off, double across) {
                const Vec3 p = rotate(turn, Vec3{up ? end + static_cast<float>(off) : -static_cast<float>(off), up ? top : 0.0f, static_cast<float>(across)});
                return at + DVec3{static_cast<double>(p.x), static_cast<double>(p.y) + hill(at.x + static_cast<double>(p.x)), static_cast<double>(p.z)};
            };
            std::vector<world::EntityId> who;
            for (int k = 0; k < 6; ++k) who.push_back(f.person(spot(kind == Kind::down, kind == Kind::down ? 1.0 + 1.2 * (k / 2) : 3.0 + 1.2 * (k / 2), k % 2 != 0 ? 0.6 : -0.6) + DVec3{0.0, 0.02, 0.0}));
            GIANT_CHECK(f.commands.execute("simulate", {{"on", true}}).ok);
            f.physics.flush(f.state.scene);
            f.walk({}, 1);
            std::vector<DVec3> to;
            for (usize k = 0; k < who.size(); ++k) {
                // (Beside the deck: up to 0.3 m past its edge.)
                const double off = any(1.5, 4.5), across = kind == Kind::beside ? (k % 2 != 0 ? 1.0 : -1.0) * any(2.5, 2.8) : any(-1.5, 1.5);
                to.push_back(spot(kind != Kind::down, off, across));
                if (given_loosely) to[k].y = 0.0; // (as where nobody looked how high it is there)
                GIANT_CHECK(f.commands.execute("walk_to", {{"id", who[k]}, {"to", {to[k].x, to[k].y, to[k].z}}}).ok);
            }
            if (kind == Kind::taken_away) {
                f.walk({who[0]}, 1.5); // (on their way to it)
                f.state.scene.remove(stairs);
            }
            f.walk(who, 120);
            for (usize k = 0; k < who.size(); ++k) {
                ++all;
                const ai::Json w = f.walker(who[k]);
                if (!w.is_object()) continue;
                const double feet = w["feet"][1].get<double>(), short_of = w.value("short_of", 0.0);
                const double asked = given_loosely ? level + hill(w["feet"][0].get<double>()) : to[k].y;
                const bool arrived = w["phase"] == "arrived" && short_of == 0.0 && std::fabs(feet - asked) < 0.3, failed = w["phase"] == "failed";
                const bool told = failed && std::fabs(short_of - (to[k].y - feet)) < 0.05 && short_of > 2.0 && w["reason"].get<std::string>().starts_with("no way up there");
                // (Nobody on a deck without a way down steps off it: "stuck" there. Of those on their way to stairs taken away one may be up already.)
                const bool well = kind == Kind::stairs || given_loosely ? arrived : kind == Kind::no_stairs || kind == Kind::beside ? told : kind == Kind::down ? failed : arrived || failed;
                told_so += told ? 1 : 0;
                right += well ? 1 : 0;
                if (!well) std::printf("  kind %d run %d one %zu: %s (%s), feet at %.2f, sent to %.2f\n", static_cast<int>(kind), n, k, w["phase"].get<std::string>().c_str(), w.value("reason", std::string()).c_str(), feet, to[k].y);
            }
        }
    }
    std::printf("  %d of %d said right, %d that no way leads up\n", right, all, told_so);
    GIANT_CHECK(right == all);
}

namespace {

// Frames of the keeper and the library, `seconds` apart from `from`, until `done` says so (a wait
// ends by what was done: a test that never gets there is stopped by ctest's time limit).
template <typename Done>
double keep_until(Fixture& f, MeshKeeper& keeper, const std::vector<std::string>& world, double from, double seconds, Done done) {
    double now = from;
    while (!done()) {
        keeper.update(f.state.scene, &world, *f.meshes, now);
        f.meshes->poll();
        now += seconds;
        if (keeper.waking()) std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (a worker reads it)
    }
    return now;
}

} // namespace

GIANT_TEST("mesh keeper: a world's mesh nothing uses rests, its shapes and geometry let go, and one placed wakes it") {
    Fixture f;
    const std::string rock = f.file("rock.glb");
    write_file(rock, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    const MeshLibrary::Mesh* m = f.meshes->load(rock).mesh;
    GIANT_CHECK(m != nullptr && f.meshes->can_rest(*m));
    const render::MeshId drawn = m->id;
    const world::EntityId id = f.put(rock, {0.0, 0.0, 0.0});
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 9.0, 1e-3);
    const std::vector<std::string> world{rock};
    MeshKeeper keeper;
    keeper.settings.rest_seconds = 10.0;
    // Used: it stays, however long.
    double now = keep_until(f, keeper, world, 0.0, 1.0, [&] { return keeper.stats(*f.meshes).passes >= 30; });
    GIANT_CHECK(!m->resting);
    // Its entity gone: after the wait it rests, out of the renderer and of collision.
    GIANT_CHECK(f.state.scene.remove(id));
    GIANT_CHECK(f.down(0.0, 10.0, 0.0) < 0.0);
    const double gone_at = now;
    const u64 version = f.meshes->version();
    now = keep_until(f, keeper, world, now, 1.0, [&] { return m->resting; });
    GIANT_CHECK(f.meshes->version() == version); // (nothing uses it: the scene's draw lists are not made anew)
    GIANT_CHECK(m->resting && now - gone_at >= keeper.settings.rest_seconds);
    GIANT_CHECK(f.meshes->resting() == 1 && keeper.stats(*f.meshes).rested == 1);
    GIANT_CHECK(f.meshes->find(rock) == m); // (its entry stays: pointers to it stay good)
    GIANT_CHECK(m->id == render::k_no_mesh && f.renderer->mesh(drawn) == nullptr);
    world::SceneChanges none;
    f.physics.update(f.state.scene, none, 0.0);
    GIANT_CHECK(f.shapes->stats().shapes == 0); // (its collision shape went with it)
    // Placed again: woken in the background, drawn and solid again; only that entity made anew.
    const world::EntityId again = f.put(rock, {0.0, 0.0, 0.0});
    (void)f.state.scene.take_changes();
    now = keep_until(f, keeper, world, now, 1.0, [&] { return !m->resting; });
    GIANT_CHECK(f.meshes->version() == version);
    GIANT_CHECK(!m->resting && m->id != render::k_no_mesh && f.meshes->resting() == 0);
    keeper.update(f.state.scene, &world, *f.meshes, now); // (handed over: no longer on its way)
    GIANT_CHECK(keeper.stats(*f.meshes).woken == 1 && !keeper.waking());
    const world::SceneChanges& touched = f.state.scene.untaken_changes(); // (left for physics to follow)
    GIANT_CHECK(!touched.all && std::find(touched.ids.begin(), touched.ids.end(), again) != touched.ids.end());
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 9.0, 1e-3);
}

GIANT_TEST("mesh keeper: kits, scatter and meshes not the world's stay; a cell read and load wake a resting one") {
    Fixture f;
    const std::string piece = f.file("piece.glb"), plant = f.file("plant.glb"), own = f.file("own.glb"), far = f.file("far.glb");
    for (const std::string& path : {piece, plant, own, far}) {
        write_file(path, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
        GIANT_CHECK(f.meshes->load(path).mesh != nullptr);
    }
    world::Kit kit;
    kit.name = "hut";
    world::KitPiece p;
    p.name = "wall";
    p.shape = world::Shape::mesh;
    p.mesh = piece;
    kit.pieces.push_back(p);
    f.state.scene.kits.push_back(kit);
    world::ScatterLayer layer;
    world::ScatterItem item;
    item.shape = world::Shape::mesh;
    item.mesh = plant;
    layer.items.push_back(item);
    f.state.scene.scatter.push_back(layer);
    const std::vector<std::string> world{piece, plant, far}; // (`own` was imported by hand: not the world's)
    MeshKeeper keeper;
    keeper.settings.rest_seconds = 5.0;
    const MeshLibrary::Mesh* gone = f.meshes->find(far);
    double now = keep_until(f, keeper, world, 0.0, 1.0, [&] { return gone->resting; });
    now = keep_until(f, keeper, world, now, 1.0, [&] { return keeper.stats(*f.meshes).passes >= 40; });
    GIANT_CHECK(gone->resting && f.meshes->resting() == 1);
    GIANT_CHECK(!f.meshes->find(piece)->resting && !f.meshes->find(plant)->resting && !f.meshes->find(own)->resting);
    // A cell's file read with it in: woken before its entities join the scene.
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = far;
    keeper.coming({e}, *f.meshes, now);
    GIANT_CHECK(keeper.waking() && f.meshes->is_loading(far));
    keep_until(f, keeper, world, now, 0.0, [&] { return !gone->resting; });
    GIANT_CHECK(!gone->resting && gone->id != render::k_no_mesh);
    // Resting again, load wakes it at once (what import_mesh and open_world do).
    GIANT_CHECK(f.meshes->rest(*gone) && gone->resting);
    GIANT_CHECK(f.meshes->load(far).mesh == gone && !gone->resting && gone->id != render::k_no_mesh && f.meshes->resting() == 0);
    // What is made, not read from a file, never rests.
    const MeshLibrary::Mesh* made = f.meshes->load(MeshLibrary::box_path({1.0f, 2.0f, 3.0f})).mesh;
    GIANT_CHECK(made != nullptr && !f.meshes->can_rest(*made) && !f.meshes->rest(*made));
}

GIANT_TEST("mesh keeper: in play only woken meshes are handed over, and many rest a few a frame") {
    Fixture f;
    std::vector<std::string> world;
    for (int n = 0; n < 12; ++n) {
        world.push_back(f.file(("stone" + std::to_string(n) + ".glb").c_str()));
        write_file(world.back(), {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f + 0.1f * static_cast<float>(n), 1.0f})}});
        GIANT_CHECK(f.meshes->load(world.back()).mesh != nullptr);
    }
    MeshKeeper keeper;
    keeper.settings.rest_seconds = 1.0;
    keeper.settings.rests_per_frame = 4;
    // Past the wait, no more than rests_per_frame a frame.
    double now = keep_until(f, keeper, world, 0.0, 1.0, [&] { return keeper.stats(*f.meshes).passes >= 3; });
    u32 most = 0;
    while (f.meshes->resting() < world.size()) {
        const u32 before = f.meshes->resting();
        keeper.update(f.state.scene, &world, *f.meshes, now);
        most = std::max(most, f.meshes->resting() - before);
        now += 1.0;
    }
    GIANT_CHECK(most >= 1 && most <= 4);
    // Another file asked for meanwhile waits for a poll of all; the woken one does not.
    const std::string other = f.file("other.glb");
    write_file(other, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    GIANT_CHECK(!f.meshes->load_later(other).done);
    const MeshLibrary::Mesh* woken = f.meshes->find(world.front());
    GIANT_CHECK(f.meshes->wake(*woken));
    while (woken->resting) {
        f.meshes->poll(MeshLibrary::k_poll_ms, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(f.meshes->find(other) == nullptr && f.meshes->is_loading(other));
    GIANT_CHECK(f.meshes->take_woken() == std::vector<const MeshLibrary::Mesh*>{woken});
    // A mesh resting asked for by load_later is woken, and done once it is back.
    const MeshLibrary::Mesh* asked = f.meshes->find(world.back());
    GIANT_CHECK(asked->resting && !f.meshes->load_later(asked->path).done);
    while (!f.meshes->load_later(asked->path).done) {
        f.meshes->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(!asked->resting && f.meshes->load_later(asked->path).loaded.mesh == asked);
}

GIANT_TEST("mesh keeper: a world opened without its meshes reads each as its cells come, the version left, a missing file once") {
    Fixture f;
    const std::string rock = f.file("rock.glb"), lost = f.file("lost.glb");
    write_file(rock, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    const std::vector<std::string> world{rock, lost};
    MeshKeeper keeper;
    const u64 version = f.meshes->version();
    // Its entity in the scene, its mesh never read: fetched in the background.
    const world::EntityId id = f.put(rock, {0.0, 0.0, 0.0});
    (void)f.state.scene.take_changes();
    keeper.update(f.state.scene, &world, *f.meshes, 0.0);
    GIANT_CHECK(keeper.waking() && keeper.awaited() == 1 && f.meshes->is_loading(rock) && f.meshes->find(rock) == nullptr);
    double now = keep_until(f, keeper, world, 0.0, 0.0, [&] { return f.meshes->find(rock) != nullptr; });
    const MeshLibrary::Mesh* m = f.meshes->find(rock);
    GIANT_CHECK(m->id != render::k_no_mesh && !m->resting);
    GIANT_CHECK(f.meshes->version() == version); // (a plain mesh: the scene's draw lists are not made anew)
    keeper.update(f.state.scene, &world, *f.meshes, now);
    GIANT_CHECK(!keeper.waking() && keeper.awaited() == 0);
    const world::SceneChanges& touched = f.state.scene.untaken_changes();
    GIANT_CHECK(!touched.all && std::find(touched.ids.begin(), touched.ids.end(), id) != touched.ids.end());
    GIANT_CHECK_NEAR(f.down(0.0, 10.0, 0.0), 9.0, 1e-3);
    // A cell coming with a mesh whose file is gone: tried once, then left (drawn as missing) until the file changes.
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = lost;
    keeper.coming({e}, *f.meshes, now);
    GIANT_CHECK(keeper.waking() && f.meshes->is_loading(lost));
    now = keep_until(f, keeper, world, now, 0.0, [&] { return !keeper.waking(); });
    const world::EntityId lost_one = f.put(lost, {5.0, 0.0, 0.0});
    for (int n = 0; n < 4; ++n) keeper.update(f.state.scene, &world, *f.meshes, now += 1.0);
    GIANT_CHECK(!keeper.waking() && f.meshes->find(lost) == nullptr && f.state.scene.find(lost_one) != nullptr);
    // Written meanwhile: not looked for on the frame; a world opened again asks once more.
    write_file(lost, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    for (int n = 0; n < 4; ++n) keeper.update(f.state.scene, &world, *f.meshes, now += 1.0);
    GIANT_CHECK(!keeper.waking() && f.meshes->find(lost) == nullptr);
    keeper.world_opened();
    now = keep_until(f, keeper, world, now, 0.0, [&] { return f.meshes->find(lost) != nullptr; });
    GIANT_CHECK(f.meshes->version() == version);
    // A mesh not the world's is not fetched (whoever placed it reads it).
    const std::string other = f.file("other.glb");
    write_file(other, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    (void)f.put(other, {9.0, 0.0, 0.0});
    for (int n = 0; n < 4; ++n) keeper.update(f.state.scene, &world, *f.meshes, now += 1.0);
    GIANT_CHECK(!f.meshes->is_loading(other) && f.meshes->find(other) == nullptr);
}

GIANT_TEST("mesh keeper: save_world marks plain meshes to read later; open_world leaves those out, kits' in, and cells bring them") {
    Fixture f;
    WorldStreaming made;
    made.library = f.meshes.get();
    f.state.world = &made;
    const std::string rock = f.file("rock.glb"), wall = f.file("wall.glb");
    for (const std::string& path : {rock, wall}) write_file(path, {{k_plain, box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f})}});
    GIANT_CHECK(f.meshes->load(rock).mesh != nullptr && f.meshes->load(wall).mesh != nullptr);
    world::Kit kit;
    kit.name = "hut";
    world::KitPiece p;
    p.name = "wall";
    p.shape = world::Shape::mesh;
    p.mesh = wall;
    kit.pieces.push_back(p);
    f.state.scene.kits.push_back(kit);
    const world::EntityId far = f.put(rock, {600.0, 0.0, 600.0});
    const std::string folder = (f.dir / "world").generic_string();
    GIANT_CHECK(f.commands.execute("save_world", {{"folder", folder}}).ok);
    const std::vector<std::string>& later = made.index().meshes_later;
    GIANT_CHECK(std::find(later.begin(), later.end(), rock) != later.end() && std::find(later.begin(), later.end(), wall) != later.end());
    (void)far;
    // Opened by an editor that has read none of them, with a keeper.
    Fixture g;
    WorldStreaming w;
    w.library = g.meshes.get();
    w.settings.load_radius = 200.0;
    g.state.world = &w;
    MeshKeeper keeper;
    g.state.keeper = &keeper;
    w.arriving = [&](const std::vector<world::Entity>& entities) { keeper.coming(entities, *g.meshes, 0.0); };
    GIANT_CHECK(g.commands.execute("open_world", {{"folder", folder}}).ok);
    GIANT_CHECK(g.meshes->find(wall) != nullptr && g.meshes->find(rock) == nullptr); // (the kit's at once, the rock later)
    const u64 version = g.meshes->version();
    // Near the rock's cell: read with it, handed over, the version left.
    SceneFrame frame;
    const std::vector<std::string>& list = w.index().meshes;
    while (g.meshes->find(rock) == nullptr || g.state.scene.find(far) == nullptr) {
        w.finish_reads();
        w.update(g.state.scene, g.state.scene_generation, {600.0, 10.0, 600.0}, frame);
        keeper.update(g.state.scene, &list, *g.meshes, 0.0, &w.index().meshes_later);
        g.meshes->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GIANT_CHECK(g.meshes->version() == version && g.meshes->find(rock)->id != render::k_no_mesh);
    // Saved again by an editor that never read the rock: it keeps its mark.
    Fixture h;
    WorldStreaming again;
    again.library = h.meshes.get();
    h.state.world = &again;
    MeshKeeper idle;
    h.state.keeper = &idle;
    GIANT_CHECK(h.commands.execute("open_world", {{"folder", folder}}).ok);
    GIANT_CHECK(h.meshes->find(rock) == nullptr);
    GIANT_CHECK(h.commands.execute("save_world").ok);
    const std::vector<std::string>& kept = again.index().meshes_later;
    GIANT_CHECK(std::find(kept.begin(), kept.end(), rock) != kept.end());
}

GIANT_TEST("mesh collision: a modelled block collides as it is after each edit, and after an undo") {
    Fixture f;
    register_blockout_commands(f.commands, f.state);
    register_model_commands(f.commands, f.state);
    // Where one stands over (x, z). (Off the middle: a ray right down a shared triangle edge can slip through.)
    const auto stand = [&](double x, double z) { return 10.0 - f.down(x, 10.0, z); };
    ai::CommandResult r = f.commands.execute("add_block", {{"shape", "box"}, {"size", {2, 2, 2}}, {"position", {0, 0, 0}}});
    GIANT_CHECK(r.ok);
    const world::EntityId id = r.value["id"].get<world::EntityId>();
    const double was = stand(0.13, 0.17); // the top, where one stands
    GIANT_CHECK(was > 0.0 && was < 3.0);
    GIANT_CHECK(f.commands.execute("make_model", {{"id", id}}).ok);
    GIANT_CHECK_NEAR(stand(0.13, 0.17), was, 1e-3);
    // The top face pulled up 1.5 m: one stands 1.5 m higher, at once.
    const world::Model& m = f.state.scene.models.at(0);
    u32 top = 0;
    for (u32 i = 0; i < m.faces.size(); ++i) {
        if (face_normal(m, m.faces[i]).y > 0.5f) top = i;
    }
    GIANT_CHECK(f.commands.execute("edit_model", {{"id", id}, {"op", "extrude"}, {"faces", {top}}, {"by", 1.5}}).ok);
    GIANT_CHECK_NEAR(stand(0.13, 0.17), was + 1.5, 1e-3);
    // A loop cut round the sides, then the top inset and pushed down: a dip in the middle, the rim as it was.
    r = f.commands.execute("edit_model", {{"id", id}, {"op", "inset"}, {"faces", {top}}, {"by", 0.3}});
    GIANT_CHECK(r.ok);
    const u32 middle = r.value["picked"].at(0).get<u32>();
    GIANT_CHECK(f.commands.execute("edit_model", {{"id", id}, {"op", "extrude"}, {"faces", {middle}}, {"by", -0.5}}).ok);
    GIANT_CHECK_NEAR(stand(0.13, 0.17), was + 1.0, 1e-3);
    GIANT_CHECK_NEAR(stand(0.9, 0.17), was + 1.5, 1e-3);
    // Undone: as before.
    GIANT_CHECK(f.commands.undo() && f.commands.undo());
    GIANT_CHECK_NEAR(stand(0.13, 0.17), was + 1.5, 1e-3);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK_NEAR(stand(0.13, 0.17), was, 1e-3);
    // Edited again and again (as coming back to it many times): each time it stands where it is drawn.
    for (int round = 1; round <= 12; ++round) {
        GIANT_CHECK(f.commands.execute("make_model", {{"id", id}}).ok); // (Tab again: the same model, nothing made anew)
        const world::Model& now = f.state.scene.models.at(0);
        u32 up = 0;
        for (u32 i = 0; i < now.faces.size(); ++i) {
            if (face_normal(now, now.faces[i]).y > 0.5f) up = i;
        }
        GIANT_CHECK(f.commands.execute("edit_model", {{"id", id}, {"op", "extrude"}, {"faces", {up}}, {"by", 0.25}}).ok);
        GIANT_CHECK_NEAR(stand(0.13, 0.17), was + 0.25 * round, 1e-3);
    }
    GIANT_CHECK(f.state.scene.models.size() == 1);
    GIANT_CHECK(f.shapes->stats().failed == 0 && f.shapes->stats().waiting == 0);
}
