// Blockout (blockout.h) and models (model_commands.cpp): block names and shapes, the commands with undo, the
// export to Blender at true scale and the pieces brought back.
#include "../src/blockout.h"
#include "../src/editor_commands.h"
#include "../src/mesh_collision.h"
#include "../src/mesh_library.h"
#include "../src/model_mesh.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/scene_render.h"
#include "../src/world_streaming.h"

#include "giant/core/text.h"
#include "giant/geometry/gltf.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;
namespace fs = std::filesystem;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    fs::path folder;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_blockout_commands(commands, state);
        register_model_commands(commands, state);
        folder = fs::temp_directory_path() / ("giant_blockout_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(folder);
    }
    ~Fixture() {
        std::error_code e;
        fs::remove_all(folder, e);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId block(const Json& args) {
        const ai::CommandResult r = run("add_block", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    std::string file(const char* name) const { return path_to_utf8(folder / name); }
};

// Every edge of the triangles met once each way: closed and facing out.
bool closed_mesh(const geometry::TriangleMesh& mesh) {
    std::map<std::array<i64, 3>, u32> at;
    std::vector<u32> id(mesh.vertices.size());
    for (usize i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 p = mesh.vertices[i].position;
        id[i] = at.emplace(std::array<i64, 3>{std::llround(p.x * 1e4), std::llround(p.y * 1e4), std::llround(p.z * 1e4)}, static_cast<u32>(at.size())).first->second;
    }
    std::map<std::pair<u32, u32>, int> edges;
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        for (usize k = 0; k < 3; ++k) ++edges[{id[mesh.indices[t + k]], id[mesh.indices[t + (k + 1) % 3]]}];
    }
    for (const auto& [e, n] : edges) {
        const auto back = edges.find({e.second, e.first});
        if (back == edges.end() || back->second != n) return false;
    }
    return true;
}

double mesh_volume(const geometry::TriangleMesh& mesh) {
    double v = 0.0;
    for (usize i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[i]].position, b = mesh.vertices[mesh.indices[i + 1]].position, c = mesh.vertices[mesh.indices[i + 2]].position;
        v += static_cast<double>(dot(a, cross(b, c))) / 6.0;
    }
    return v;
}

// The same with the physics, on the device that draws nothing.
struct Solid {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    PhysicsState physics;
    EditorState state;
    std::unique_ptr<MeshCollision> shapes;
    ai::CommandRegistry commands;
    fs::path folder;
    Solid() {
        rhi::DeviceDesc desc;
        desc.backend = rhi::Backend::null;
        device = rhi::create_device(desc);
        renderer = render::Renderer::create(*device);
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        shapes = std::make_unique<MeshCollision>(*meshes, *renderer, physics.world());
        physics.set_mesh_shapes(shapes.get());
        physics.before_flush = [this] { follow_made_meshes(state); };
        state.meshes = meshes.get();
        state.physics = &physics;
        register_scene_commands(commands, state);
        register_blockout_commands(commands, state);
        register_model_commands(commands, state);
        register_viewport_commands(commands, state);
        folder = fs::temp_directory_path() / ("giant_blockout_solid_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(folder);
    }
    ~Solid() {
        physics.set_mesh_shapes(nullptr);
        std::error_code e;
        fs::remove_all(folder, e);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId block(const char* shape, const Vec3& size, const DVec3& at) {
        const ai::CommandResult r = run("add_block", {{"shape", shape}, {"size", {size.x, size.y, size.z}}, {"position", {at.x, at.y, at.z}}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
};

// How high one comes down on what stands at x (from above, off the middle: a ray down an edge may slip by), and
// how high it is drawn, as a frame has both; -1: nothing there.
struct Seen {
    double met = -1.0, drawn = -1.0;
};
Seen seen_at(Solid& f, world::EntityId id) {
    f.physics.flush(f.state.scene); // (follows first: before_flush)
    Seen out;
    const world::Entity* e = f.state.scene.find(id);
    if (e == nullptr) return out;
    const auto hit = f.physics.world().raycast({e->transform.position.x + 0.13, 500.0, e->transform.position.z + 0.07}, {0.0f, -1.0f, 0.0f}, 1000.0);
    if (hit) out.met = hit->point.y;
    if (const MeshLibrary::Mesh* m = f.meshes->find_normalized(e->mesh)) out.drawn = static_cast<double>(m->box_max.y);
    return out;
}
bool stands(Solid& f, world::EntityId id, double height) {
    const Seen s = seen_at(f, id);
    if (std::fabs(s.met - height) < 2e-3 && std::fabs(s.drawn - height) < 2e-3) return true;
    std::printf("    entity %llu: wants %.3f, met %.3f, drawn %.3f\n", static_cast<unsigned long long>(id), height, s.met, s.drawn);
    return false;
}
// A box model's top raised.
void raise_top(Solid& f, world::EntityId id, double by, u64 group = 0) {
    const std::optional<std::string> name = model_name_of_path(f.state.scene.find(id)->mesh);
    for (const world::Model& m : f.state.scene.models) {
        if (m.name != name) continue;
        u32 up = 0;
        float most = -1.0f;
        for (u32 i = 0; i < m.faces.size(); ++i) {
            const float y = normalize_or_zero(face_normal(m, m.faces[i])).y;
            if (y > most) {
                most = y;
                up = i;
            }
        }
        ai::ExecuteOptions o;
        o.merge_group = group;
        GIANT_CHECK(f.commands.execute("edit_model", {{"id", id}, {"op", "move"}, {"faces", {up}}, {"offset", {0.0, by, 0.0}}}, o).ok);
        return;
    }
    GIANT_CHECK(false);
}
void drag_top(Solid& f, world::EntityId id, int frames, u64 group) {
    ai::ExecuteOptions o;
    o.merge_group = group;
    for (int k = 0; k < frames; ++k) GIANT_CHECK(f.commands.execute("set_block", {{"id", id}, {"push", {{"face", "+y"}, {"by", 0.01}}}}, o).ok);
}

// How far along a ray the first triangle of `mesh` lies, from either side (edits may push a piece through
// itself); -1: none does.
double first_met(const geometry::TriangleMesh& mesh, const Vec3& from, const Vec3& way) {
    // (In doubles: a thin triangle far along a ray is missed in floats.)
    const auto minus = [](const Vec3& a, const Vec3& b) { return DVec3{static_cast<double>(a.x) - static_cast<double>(b.x), static_cast<double>(a.y) - static_cast<double>(b.y), static_cast<double>(a.z) - static_cast<double>(b.z)}; };
    const auto turned = [](const DVec3& a, const DVec3& b) { return DVec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
    const auto along = [](const DVec3& a, const DVec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    const DVec3 d = minus(way, {});
    double best = -1.0;
    for (usize i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[i]].position;
        const DVec3 ab = minus(mesh.vertices[mesh.indices[i + 1]].position, a), ac = minus(mesh.vertices[mesh.indices[i + 2]].position, a);
        const DVec3 p = turned(d, ac);
        const double det = along(ab, p);
        if (std::fabs(det) < 1e-12) continue;
        const DVec3 o = minus(from, a), q = turned(o, ab);
        const double u = along(o, p) / det, v = along(d, q) / det;
        if (u < 0.0 || v < 0.0 || u + v > 1.0) continue;
        const double t = along(ac, q) / det;
        if (t > 0.0 && (best < 0.0 || t < best)) best = t;
    }
    return best;
}

} // namespace

GIANT_TEST("blockout: block names round trip in whole millimetres, one name a block, faulty ones refused") {
    Block b;
    b.shape = BlockShape::stairs;
    b.size = {3.0f, 1.8f, 1.2f};
    const std::string path = block_path(b);
    GIANT_CHECK(path.starts_with("@block/stairs/3000x1800x1200"));
    const std::optional<Block> back = block_from_path(path);
    GIANT_CHECK(back.has_value() && block_path(*back) == path);
    GIANT_CHECK(resolved(b).steps == 10);
    GIANT_CHECK(!block_from_path("@block/stairs/3000x1800").has_value());
    GIANT_CHECK(!block_from_path("@block/blob/1000x1000x1000").has_value());
    GIANT_CHECK(!block_from_path("@block/box/01000x1000x1000").has_value()); // (not the name it would be given)
    Block tiny;
    tiny.size = {0.001f, 1.0f, 1.0f};
    GIANT_CHECK(!block_problem(tiny).empty());
    Block door;
    door.shape = BlockShape::doorway;
    door.size = {0.8f, 3.0f, 0.2f};
    GIANT_CHECK(!block_problem(resolved(door)).empty() || resolved(door).opening_width < 0.8f);
}

GIANT_TEST("blockout: every shape is closed, faces out, holds what its size says, and its uvs are metres") {
    for (usize s = 0; s < k_block_shape_count; ++s) {
        Block b;
        b.shape = static_cast<BlockShape>(s);
        b.size = {4.0f, 3.0f, 2.0f};
        const geometry::ImportResult r = block_import(resolved(b));
        GIANT_CHECK(r.ok() && !r.mesh.indices.empty());
        GIANT_CHECK(mesh_volume(r.mesh) > 0.0);
        if (b.shape == BlockShape::box) {
            GIANT_CHECK(closed_mesh(r.mesh));
            GIANT_CHECK(std::fabs(mesh_volume(r.mesh) - 24.0) < 1e-3);
            // A side 4 m long: 4 m of uv along it.
            float lo = 1e9f, hi = -1e9f;
            for (const geometry::Vertex& v : r.mesh.vertices) {
                if (v.normal.z > 0.9f) {
                    lo = std::min(lo, v.uv.u);
                    hi = std::max(hi, v.uv.u);
                }
            }
            GIANT_CHECK(std::fabs(hi - lo - 4.0f) < 1e-4f);
        }
        if (b.shape == BlockShape::ramp) {
            GIANT_CHECK(closed_mesh(r.mesh));
            GIANT_CHECK(std::fabs(mesh_volume(r.mesh) - 12.0) < 1e-3);
        }
        if (b.shape == BlockShape::cylinder) GIANT_CHECK(closed_mesh(r.mesh));
        // The origin is the footprint's middle at the bottom.
        float y_lo = 1e9f;
        for (const geometry::Vertex& v : r.mesh.vertices) y_lo = std::min(y_lo, v.position.y);
        GIANT_CHECK(std::fabs(y_lo) < 1e-5f);
    }
}

namespace {

// What a block's shape holds, in cubic metres, by its measures.
double block_holds(const Block& given) {
    const Block b = resolved(given);
    const double w = b.size.x, h = b.size.y, d = b.size.z, ow = b.opening_width, oh = b.opening_height, t = b.wall;
    switch (b.shape) {
    case BlockShape::box: return w * h * d;
    case BlockShape::ramp: return w * h * d * 0.5;
    case BlockShape::stairs: return w * h * d * 0.5 * (1.0 + 1.0 / b.steps);
    case BlockShape::cylinder: return static_cast<double>(b.sides) * 0.125 * w * d * std::sin(2.0 * static_cast<double>(k_pi) / b.sides) * h;
    case BlockShape::doorway:
    case BlockShape::window: return (w * h - ow * oh) * d;
    case BlockShape::arch: return (w * h - ow * (oh - ow * 0.5) - 16.0 * 0.125 * ow * ow * std::sin(static_cast<double>(k_pi) / 16.0)) * d; // (16 pieces round)
    case BlockShape::room:
        return w * h * d - (w - 2 * t) * (h - t - (b.ceiling ? t : 0.0)) * (d - 2 * t) - (b.door ? ow * oh * t : 0.0);
    }
    return 0.0;
}

// A corner of one face in the middle of another's side: a loop cut stops there, and light leaks through.
bool sides_meet_corners(const world::Model& m) {
    std::map<std::pair<u32, u32>, int> sides;
    for (const world::ModelFace& f : m.faces) {
        for (usize i = 0; i < f.corners.size(); ++i) ++sides[{f.corners[i], f.corners[(i + 1) % f.corners.size()]}];
    }
    return std::all_of(sides.begin(), sides.end(), [&](const auto& s) { return s.second == 1 && sides.contains({s.first.second, s.first.first}); });
}

} // namespace

GIANT_TEST("blockout: every shape is one closed skin, whatever its measures, and its model's faces meet side to side") {
    std::mt19937 rng(11);
    const auto pick = [&rng](float lo, float hi) { return std::round((lo + (hi - lo) * static_cast<float>(rng() % 10001) / 10000.0f) * 1000.0f) * 0.001f; };
    for (usize s = 0; s < k_block_shape_count; ++s) {
        u32 made = 0;
        for (u32 i = 0; i < 400; ++i) {
            Block b;
            b.shape = static_cast<BlockShape>(s);
            const float x = pick(0.3f, 12.0f), y = pick(0.3f, 6.0f), z = pick(0.05f, 9.0f);
            b.size = {x, y, z};
            if (i % 2 == 1) { // (else the defaults)
                b.opening_width = pick(0.1f, 2.0f);
                b.opening_height = pick(0.1f, 3.0f);
                b.sill = pick(0.0f, 1.5f);
                b.wall = pick(0.05f, 0.4f);
                b.steps = 1 + static_cast<u32>(rng() % 40);
                b.sides = 3 + static_cast<u32>(rng() % 60);
            }
            b.ceiling = i % 3 == 0;
            b.door = i % 5 < 3;
            if (!block_problem(b).empty()) continue;
            ++made;
            const geometry::ImportResult r = block_import(b);
            const double holds = block_holds(b);
            GIANT_CHECK(closed_mesh(r.mesh));
            GIANT_CHECK(std::fabs(mesh_volume(r.mesh) - holds) < 1e-3 + 1e-4 * holds);
            const world::Model m = model_from_mesh("m", r.mesh, {0.5f, 0.5f, 0.5f}, true);
            GIANT_CHECK(world::model_problem(m).empty() && sides_meet_corners(m));
            GIANT_CHECK(std::fabs(mesh_volume(model_import(m).mesh) - holds) < 1e-3 + 1e-4 * holds);
            if (b.shape != BlockShape::stairs && b.shape != BlockShape::cylinder && b.shape != BlockShape::ramp) {
                GIANT_CHECK(std::all_of(m.faces.begin(), m.faces.end(), [](const world::ModelFace& f) { return f.corners.size() == 4; }));
            }
        }
        GIANT_CHECK(made > 60);
    }
}

GIANT_TEST("blockout: a cylinder keeps a face a pane however wide and flat it is") {
    for (const Vec3 size : {Vec3{10.0f, 3.0f, 0.01f}, Vec3{0.01f, 1.0f, 3.0f}, Vec3{500.0f, 3.0f, 0.2f}, Vec3{8.282f, 3.2f, 0.224f}, Vec3{2.0f, 1.0f, 2.0f}}) {
        for (const u32 sides : {3u, 40u, 128u}) {
            Block b;
            b.shape = BlockShape::cylinder;
            b.size = size;
            b.sides = sides;
            if (!block_problem(b).empty()) continue;
            const world::Model m = model_from_mesh("m", block_import(b).mesh, {0.5f, 0.5f, 0.5f}, true);
            GIANT_CHECK(m.faces.size() == sides + 2);
            GIANT_CHECK(closed_mesh(model_import(m).mesh));
        }
    }
}

GIANT_TEST("blockout: a loop cut runs right round a doorway, a window, an arch and along stairs") {
    for (const BlockShape shape : {BlockShape::doorway, BlockShape::window, BlockShape::arch, BlockShape::stairs}) {
        Block b;
        b.shape = shape;
        b.size = {4.0f, 3.0f, shape == BlockShape::stairs ? 2.0f : 0.3f};
        world::Model m = model_from_mesh("m", block_import(b).mesh, {0.5f, 0.5f, 0.5f}, true);
        // Across its depth: everything that runs from front to back is cut in two.
        ModelEdge across{};
        for (const ModelEdge& e : model_edges(m)) {
            const Vec3 d = m.points[e[1]] - m.points[e[0]];
            if (std::fabs(d.z) > 0.2f && std::max(m.points[e[0]].y, m.points[e[1]].y) < 1e-4f) across = e;
        }
        const usize faces = m.faces.size();
        const usize ring = edge_ring(m, across).size();
        GIANT_CHECK(ring >= 8);
        GIANT_CHECK(loop_cut(m, across, 0.5f).empty());
        GIANT_CHECK(m.faces.size() == faces + ring && sides_meet_corners(m));
    }
}

GIANT_TEST("blockout: a mirrored block's model and export face out") {
    Fixture f;
    const world::EntityId id = f.block({{"shape", "ramp"}, {"size", {4, 2, 3}}, {"position", {0, 0, 0}}});
    f.state.scene.modify(id)->transform.scale = {-1.0f, 1.0f, 1.0f};
    GIANT_CHECK(f.run("export_blockout", {{"file", f.file("mirrored.glb")}}).ok);
    const geometry::ImportResult out = geometry::import_gltf_file(path_from_utf8(f.file("mirrored.glb")));
    GIANT_CHECK(out.ok() && closed_mesh(out.mesh) && std::fabs(mesh_volume(out.mesh) - 12.0) < 1e-3);
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
    GIANT_CHECK(f.state.scene.models.size() == 1 && std::fabs(mesh_volume(model_import(f.state.scene.models[0]).mesh) - 12.0) < 1e-3);
}

GIANT_TEST("blockout: add_block, push a face, change the shape, undo each") {
    Fixture f;
    const world::EntityId id = f.block({{"shape", "box"}, {"size", {2, 3, 4}}, {"position", {10, 0, 0}}});
    const world::Entity* e = f.state.scene.find(id);
    GIANT_CHECK(e != nullptr && e->mesh == "@block/box/2000x3000x4000");
    GIANT_CHECK(f.meshes.find_normalized(e->mesh) != nullptr);
    // +x pushed 1 m: 3 m wide, its middle half a metre on.
    ai::CommandResult r = f.run("set_block", {{"id", id}, {"push", {{"face", "+x"}, {"by", 1.0}}}});
    GIANT_CHECK(r.ok);
    e = f.state.scene.find(id);
    GIANT_CHECK(e->mesh == "@block/box/3000x3000x4000");
    GIANT_CHECK(std::fabs(e->transform.position.x - 10.5) < 1e-6);
    // The bottom pulled down 1 m: 4 m tall, standing a metre lower.
    r = f.run("set_block", {{"id", id}, {"push", {{"face", "-y"}, {"by", 1.0}}}});
    GIANT_CHECK(r.ok && std::fabs(f.state.scene.find(id)->transform.position.y + 1.0) < 1e-6);
    r = f.run("set_block", {{"id", id}, {"shape", "stairs"}});
    GIANT_CHECK(r.ok && f.state.scene.find(id)->mesh.starts_with("@block/stairs/3000x4000x4000"));
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && f.commands.undo());
    GIANT_CHECK(f.state.scene.find(id)->mesh == "@block/box/2000x3000x4000");
    GIANT_CHECK(!f.run("set_block", {{"id", id}, {"push", {{"face", "+x"}, {"by", -5.0}}}}).ok || f.state.scene.find(id)->mesh != "");
    GIANT_CHECK(!f.run("add_block", {{"shape", "box"}, {"size", {0, 1, 1}}, {"position", {0, 0, 0}}}).ok);
    GIANT_CHECK(f.run("get_blocks").value["blocks"].size() == 1);
}

GIANT_TEST("models: make_model from a block, edit it, colour a face, undo, and it draws its current version") {
    Fixture f;
    const world::EntityId id = f.block({{"shape", "box"}, {"size", {2, 2, 2}}, {"position", {0, 0, 0}}, {"colour", {0.5, 0.5, 0.5}}});
    ai::CommandResult r = f.run("make_model", {{"id", id}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["faces"] == 6 && r.value["points"] == 8);
    const std::string first = f.state.scene.find(id)->mesh;
    GIANT_CHECK(first.starts_with("@model/"));
    GIANT_CHECK(f.state.scene.models.size() == 1);
    const MeshLibrary::Mesh* drawn = f.meshes.find_normalized(first);
    GIANT_CHECK(drawn != nullptr && drawn->triangles == 12);
    // The top face (the one facing up) pulled up a metre.
    const world::Model& m = f.state.scene.models[0];
    u32 top = 0;
    for (u32 i = 0; i < m.faces.size(); ++i) {
        if (face_normal(m, m.faces[i]).y > 0.5f) top = i;
    }
    r = f.run("edit_model", {{"id", id}, {"op", "extrude"}, {"faces", {top}}, {"by", 1.0}});
    GIANT_CHECK(r.ok && r.value["faces"] == 10);
    GIANT_CHECK(r.value["picked"] == Json::array({top}));
    const std::string second = f.state.scene.find(id)->mesh;
    GIANT_CHECK(second != first && f.meshes.find_normalized(second) != nullptr);
    r = f.run("edit_model", {{"id", id}, {"op", "colour"}, {"faces", {top}}, {"colour", {0.9, 0.1, 0.1}}});
    GIANT_CHECK(r.ok && r.value["colours"].size() == 2);
    GIANT_CHECK(f.state.scene.find(id)->parts.size() == 2);
    r = f.run("edit_model", {{"id", id}, {"op", "loop_cut"}, {"edges", {{0, 1}}}, {"cuts", 2}});
    GIANT_CHECK(r.ok || r.error.find("no edge") != std::string::npos);
    const Json got = f.run("get_model", {{"id", id}}).value;
    GIANT_CHECK(got["face_list"].size() == got["faces"].get<usize>());
    // Back to the plain box, step by step.
    while (f.state.scene.find(id)->mesh != first) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.models[0].faces.size() == 6);
    GIANT_CHECK(f.commands.undo()); // the make_model
    GIANT_CHECK(f.state.scene.find(id)->mesh.starts_with("@block/"));
    GIANT_CHECK(f.state.scene.models.empty());
    GIANT_CHECK(!f.run("edit_model", {{"id", id}, {"op", "extrude"}, {"faces", {99}}, {"by", 1.0}}).ok);
    GIANT_CHECK(f.state.scene.find(id)->mesh.starts_with("@block/")); // (a failed edit leaves nothing behind)
}

GIANT_TEST("models: kept with the scene as text and drawn again after it is read back") {
    Fixture f;
    const world::EntityId id = f.block({{"shape", "ramp"}, {"size", {3, 1, 2}}, {"position", {0, 0, 0}}});
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
    GIANT_CHECK(f.run("edit_model", {{"id", id}, {"op", "colour"}, {"faces", {0}}, {"colour", {0.2, 0.4, 0.8}}}).ok);
    const std::string text = world::save_scene(f.state.scene);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(text, back).has_value());
    GIANT_CHECK(back.models == f.state.scene.models);
    GIANT_CHECK(model_path(back.models[0]) == f.state.scene.find(id)->mesh);
}

GIANT_TEST("blockout: the export is metres, Y up, one node a thing at its place, a model's faces in their colours") {
    Fixture f;
    const world::EntityId a = f.block({{"shape", "box"}, {"size", {2, 3, 4}}, {"position", {100, 5, 50}}});
    const world::EntityId b = f.block({{"shape", "box"}, {"size", {1, 1, 1}}, {"position", {104, 5, 50}}});
    GIANT_CHECK(f.run("edit_model", {{"id", b}, {"op", "colour"}, {"faces", {0}}, {"colour", {1.0, 0.0, 0.0}}}).ok);
    const ai::CommandResult r = f.run("export_blockout", {{"file", f.file("blockout.glb")}});
    GIANT_CHECK(r.ok && r.value["exported"] == 2);
    // The origin on whole metres at the bottom.
    GIANT_CHECK(r.value["origin"] == Json::array({102.0, 5.0, 50.0}));
    std::ifstream in(f.file("blockout.glb"), std::ios::binary);
    std::vector<u8> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const geometry::ImportResult glb = geometry::import_gltf_memory(bytes);
    GIANT_CHECK(glb.ok());
    // Both things, at their places from the origin (the importer puts nodes where they stand): 24 + 1 cubic metres.
    GIANT_CHECK(std::fabs(mesh_volume(glb.mesh) - 25.0) < 1e-2);
    float x_lo = 1e9f, x_hi = -1e9f;
    for (const geometry::Vertex& v : glb.mesh.vertices) {
        x_lo = std::min(x_lo, v.position.x);
        x_hi = std::max(x_hi, v.position.x);
    }
    GIANT_CHECK(std::fabs(x_lo + 3.0f) < 1e-4f && std::fabs(x_hi - 2.5f) < 1e-4f);
    // Grey for both, red for the model's one face: two materials.
    bool red = false;
    for (const geometry::ImportedMaterial& m : glb.materials) red = red || (m.base_color.x > 0.9f && m.base_color.y < 0.1f);
    GIANT_CHECK(red && glb.materials.size() == 2);
    std::ifstream side(f.file("blockout.giant.json"));
    const Json sidecar = Json::parse(side);
    GIANT_CHECK(sidecar["units"] == "metres" && sidecar["things"].size() == 2);
    GIANT_CHECK(sidecar["things"][0]["id"] == a);
}

GIANT_TEST("blockout: what a block asks of the player: walk, jump or climb up; stairs by step, ramps by slope, openings") {
    const PlayerReach reach{1.8f, 0.4f, 1.27f, 50.0f};
    GIANT_CHECK(reach_of(0.4f, reach) == PlayerCan::walk && reach_of(0.41f, reach) == PlayerCan::jump && reach_of(1.27f, reach) == PlayerCan::jump &&
                reach_of(1.3f, reach) == PlayerCan::climb && reach_of(-1.0f, reach) == PlayerCan::walk);
    const auto says = [&](const Block& b) { return reach_text(b, reach); };
    Block b;
    b.size = {2.0f, 0.25f, 2.0f};
    GIANT_CHECK(says(b).text == "walk up" && says(b).can == PlayerCan::walk);
    b.size.y = 1.0f;
    GIANT_CHECK(says(b).text == "jump up" && says(b).can == PlayerCan::jump);
    b.size.y = 3.0f;
    GIANT_CHECK(says(b).text == "climb up" && says(b).can == PlayerCan::climb);
    b.shape = BlockShape::cylinder;
    GIANT_CHECK(says(b).can == PlayerCan::climb);
    b.shape = BlockShape::stairs; // (as many steps as a comfortable rise needs)
    GIANT_CHECK(says(b).text == "walk up");
    b.steps = 4; // 75 cm each: jumped
    GIANT_CHECK(says(b).can == PlayerCan::jump && says(b).text.starts_with("jump each step (75 cm"));
    b.steps = 2; // 1.5 m: climbed
    GIANT_CHECK(says(b).can == PlayerCan::climb);
    b.shape = BlockShape::ramp;
    b.steps = 0;
    b.size = {4.0f, 3.0f, 2.0f}; // about 37 degrees
    GIANT_CHECK(says(b).text == "walk up");
    b.size.x = 1.0f; // 72 degrees, 3 m
    GIANT_CHECK(says(b).can == PlayerCan::climb && says(b).text.starts_with("too steep to walk (72 deg)"));
    b.size = {0.2f, 0.3f, 2.0f}; // steep but a step high
    GIANT_CHECK(says(b).text == "walk up");
    // The player's own slope: a steeper walker walks it.
    b.size = {1.0f, 1.5f, 2.0f}; // 56 degrees
    GIANT_CHECK(says(b).can == PlayerCan::climb);
    GIANT_CHECK(reach_text(b, PlayerReach{1.8f, 0.4f, 1.27f, 60.0f}).text == "walk up");
    // Openings: a doorway (2.1 m by default) walks through; a low arch does not; a window by its sill; a room says nothing.
    Block door;
    door.shape = BlockShape::doorway;
    door.size = {3.0f, 3.0f, 0.2f};
    GIANT_CHECK(says(door).text == "walk through");
    door.opening_height = 1.5f;
    GIANT_CHECK(says(door).text == "too low to walk through");
    Block window;
    window.shape = BlockShape::window;
    window.size = {3.0f, 3.0f, 0.2f};
    window.sill = 1.0f;
    GIANT_CHECK(says(window).text == "jump through");
    window.sill = 0.3f;
    GIANT_CHECK(says(window).text == "walk through");
    Block room;
    room.shape = BlockShape::room;
    room.size = {6.0f, 3.0f, 6.0f};
    GIANT_CHECK(says(room).text.empty());
}

GIANT_TEST("blockout: an export in the background writes what the scene was when asked, the same bytes, one at a time") {
    Fixture f;
    for (int i = 0; i < 40; ++i) (void)f.block({{"shape", i % 2 == 0 ? "box" : "ramp"}, {"size", {2, 1, 3}}, {"position", {i * 3, 0, 0}}});
    const ai::CommandResult now = f.run("export_blockout", {{"file", f.file("now.glb")}});
    GIANT_CHECK(now.ok && now.value["exported"] == 40 && now.value.contains("ms"));
    const ai::CommandResult asked = f.run("export_blockout", {{"file", f.file("later.glb")}, {"background", true}});
    GIANT_CHECK(asked.ok && asked.value["writing"] == true);
    // Changed after it was asked: not in the file.
    (void)f.block({{"shape", "box"}, {"size", {1, 1, 1}}, {"position", {0, 0, 9}}});
    std::optional<ai::CommandResult> done;
    // Another, in the background or not, is refused till its answer is taken (two writing one file would mix it).
    GIANT_CHECK(background_export_running());
    GIANT_CHECK(!f.run("export_blockout", {{"file", f.file("x.glb")}, {"background", true}}).ok);
    GIANT_CHECK(!f.run("export_blockout", {{"file", f.file("later.glb")}}).ok);
    for (int k = 0; k < 2000 && !done; ++k) {
        done = take_background_export();
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    GIANT_CHECK(done && done->ok && done->value["exported"] == 40);
    GIANT_CHECK(!background_export_running() && !take_background_export());
    const auto bytes = [&](const char* name) {
        std::ifstream in(f.file(name), std::ios::binary);
        return std::vector<u8>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    GIANT_CHECK(!bytes("now.glb").empty() && bytes("now.glb") == bytes("later.glb"));
}

GIANT_TEST("blockout: pieces brought back land at their places, hide what they replace, linked copies each their own") {
    Fixture f;
    const world::EntityId a = f.block({{"shape", "box"}, {"size", {1, 1, 1}}, {"position", {10, 0, 0}}});
    const world::EntityId b = f.block({{"shape", "box"}, {"size", {1, 1, 1}}, {"position", {12, 0, 0}}});
    // A piece file: a small glb made by the exporter itself (one box).
    ExportThing t;
    t.name = "Pillar";
    t.mesh = block_import(Block{}).mesh;
    const ExportFiles piece = blockout_files(std::span<const ExportThing>(&t, 1), {}, "test");
    fs::create_directories(f.folder / "pieces");
    std::ofstream(f.folder / "pieces" / "Pillar.glb", std::ios::binary).write(reinterpret_cast<const char*>(piece.glb.data()), static_cast<std::streamsize>(piece.glb.size()));
    const Json manifest = {{"origin", {10, 0, 0}},
                           {"pieces",
                            {{{"name", "Pillar"}, {"file", "Pillar.glb"}, {"position", {0, 0, 0}}, {"replaces", a}},
                             {{"name", "Pillar.001"}, {"file", "Pillar.glb"}, {"position", {2, 0, 0}}, {"replaces", Json::array({b})}}}},
                           {"gone", Json::array()}};
    std::ofstream(f.folder / "pieces" / "giant_pieces.json") << manifest.dump();
    ai::CommandResult r = f.run("import_blockout_pieces", {{"file", path_to_utf8(f.folder / "pieces" / "giant_pieces.json")}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["made"].size() == 2);
    GIANT_CHECK(!f.state.scene.find(a)->visible && !f.state.scene.find(b)->visible);
    // Again: the two are moved, not made again, and not both onto one.
    r = f.run("import_blockout_pieces", {{"file", path_to_utf8(f.folder / "pieces" / "giant_pieces.json")}});
    GIANT_CHECK(r.ok && r.value["moved"].size() == 2 && r.value["made"].empty());
    const world::Entity* p0 = f.state.scene.find(r.value["moved"][0].get<world::EntityId>());
    const world::Entity* p1 = f.state.scene.find(r.value["moved"][1].get<world::EntityId>());
    GIANT_CHECK(p0 != nullptr && p1 != nullptr && p0->id != p1->id);
    GIANT_CHECK(std::fabs(p0->transform.position.x - p1->transform.position.x) > 1.5);
    // Deleted in Blender: hidden.
    const Json later = {{"origin", {10, 0, 0}}, {"pieces", Json::array()}, {"gone", {"Pillar.glb"}}};
    std::ofstream(f.folder / "pieces" / "giant_pieces.json") << later.dump();
    r = f.run("import_blockout_pieces", {{"file", path_to_utf8(f.folder / "pieces" / "giant_pieces.json")}});
    GIANT_CHECK(r.ok && r.value["gone"].size() == 2);
    const world::EntityId first_piece = p0->id;
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.find(first_piece)->visible);
}

GIANT_TEST("models: what one bumps into is the shape as drawn after every one of hundreds of edits to a piece, undone and redone") {
    u32 wrong = 0, rays = 0, done = 0;
    std::mt19937 rng(20270101);
    const auto pick = [&](u32 n) { return static_cast<u32>(rng() % n); };
    const auto between = [&](float lo, float hi) { return lo + (hi - lo) * static_cast<float>(rng() % 10001) * 1e-4f; };
    const char* const kinds[] = {"box", "ramp", "stairs", "cylinder", "doorway", "window", "arch", "room"};
    for (const char* const kind : kinds) {
        Solid f;
        const DVec3 at{1000.0, 20.0, -500.0};
        const world::EntityId id = f.block(kind, {4.0f, 3.0f, 4.0f}, at);
        GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
        const auto check = [&] {
            f.physics.flush(f.state.scene);
            const world::Entity* e = f.state.scene.find(id);
            GIANT_CHECK(e != nullptr && f.state.scene.models.size() == 1 && model_path(f.state.scene.models[0]) == e->mesh);
            const geometry::TriangleMesh mesh = model_import(f.state.scene.models[0]).mesh;
            for (int k = 0; k < 24; ++k) {
                const Vec3 to{between(-2.5f, 2.5f), between(-0.2f, 3.5f), between(-2.5f, 2.5f)};
                const float turn = between(0.0f, 6.2831f), rise = between(-1.2f, 1.2f);
                const Vec3 out{std::cos(turn) * std::cos(rise), std::sin(rise), std::sin(turn) * std::cos(rise)};
                const Vec3 from = to + out * 60.0f;
                const double should = first_met(mesh, from, out * -1.0f);
                const auto hit = f.physics.world().raycast(at + DVec3{from.x, from.y, from.z}, out * -1.0f, 200.0);
                const double is = hit ? hit->distance : -1.0;
                ++rays;
                if (std::fabs(is - should) <= 2e-3) continue;
                // (A ray along an edge may take either side: a hair beside it both agree.)
                const Vec3 by = from + Vec3{0.0011f, 0.0017f, -0.0013f};
                const auto again = f.physics.world().raycast(at + DVec3{by.x, by.y, by.z}, out * -1.0f, 200.0);
                if (std::fabs((again ? again->distance : -1.0) - first_met(mesh, by, out * -1.0f)) > 2e-3) ++wrong;
            }
        };
        check();
        for (int k = 0; k < 60; ++k) {
            const world::Model& m = f.state.scene.models[0];
            const u32 face = pick(static_cast<u32>(m.faces.size()));
            const std::vector<u32>& c = m.faces[face].corners;
            Json edit{{"id", id}, {"faces", {face}}};
            switch (pick(6)) {
            case 0: edit["op"] = "extrude"; edit["by"] = between(0.1f, 0.8f); break;
            case 1: edit["op"] = "inset"; edit["by"] = between(0.02f, 0.2f); break;
            case 2: edit["op"] = "bevel"; edit["by"] = between(0.02f, 0.2f); break;
            case 3: edit["op"] = "loop_cut"; edit.erase("faces"); edit["edges"] = {{c[0], c[1]}}; edit["cuts"] = 1 + pick(2); break;
            case 4: edit["op"] = "move"; edit["offset"] = {between(-0.1f, 0.1f), between(-0.1f, 0.1f), between(-0.1f, 0.1f)}; break;
            default: edit["op"] = "colour"; edit["colour"] = {between(0.0f, 1.0f), 0.2f, 0.3f}; break;
            }
            if (f.run("edit_model", edit).ok) ++done;
            check();
            if (k % 10 == 9) {
                for (int u = 0; u < 5; ++u) GIANT_CHECK(f.commands.undo());
                check();
                for (int u = 0; u < 3; ++u) GIANT_CHECK(f.commands.redo());
                check();
            }
        }
    }
    GIANT_CHECK(done > 300 && rays > 10000);
    GIANT_CHECK(wrong == 0);
}

GIANT_TEST("models: thousands of edits to one piece leave no more behind than a few") {
    Solid f;
    const world::EntityId id = f.block("box", {2.0f, 2.0f, 2.0f}, {0.0, 0.0, 0.0});
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
    for (int k = 0; k < 1500; ++k) {
        GIANT_CHECK(f.run("edit_model", {{"id", id}, {"op", "move"}, {"faces", {0}}, {"offset", {0.001, 0.0, 0.0}}}).ok);
        f.physics.flush(f.state.scene);
        GIANT_CHECK(f.meshes->meshes().size() <= 2 * MeshLibrary::k_spare_made + 2 && f.shapes->stats().meshes <= 2 * MeshLibrary::k_spare_made + 2);
    }
    // Every step back is drawn and solid, those let go too.
    for (int k = 0; k < 40 && f.commands.undo(); ++k) {
        const world::Entity* e = f.state.scene.find(id);
        GIANT_CHECK(f.meshes->find_normalized(e->mesh) != nullptr);
        if (k % 20 != 0) continue;
        f.physics.flush(f.state.scene);
        const auto hit = f.physics.world().raycast({-50.0, 1.0, 0.0}, {1.0f, 0.0f, 0.0f}, 100.0);
        GIANT_CHECK(hit.has_value() && hit->user == id);
    }
    // A block pushed and pulled as often, the same.
    const world::EntityId block = f.block("box", {2.0f, 2.0f, 2.0f}, {20.0, 0.0, 0.0});
    for (int k = 0; k < 600; ++k) {
        GIANT_CHECK(f.run("set_block", {{"id", block}, {"push", {{"face", "+y"}, {"by", 0.01}}}}).ok);
        f.physics.flush(f.state.scene);
        const auto hit = f.physics.world().raycast({20.0, 50.0, 0.0}, {0.0f, -1.0f, 0.0f}, 100.0);
        GIANT_CHECK(hit.has_value() && std::fabs(hit->point.y - (2.0 + 0.01 * (k + 1))) < 2e-3);
    }
    GIANT_CHECK(f.meshes->meshes().size() <= 2 * MeshLibrary::k_spare_made + 4);
    for (int k = 0; k < 200; ++k) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.meshes->find_normalized(f.state.scene.find(block)->mesh) != nullptr);
}

GIANT_TEST("models: a copy of an edited piece stays whole when either is edited on, and when the scene is read back") {
    Solid f;
    const world::EntityId a = f.block("box", {2.0f, 2.0f, 2.0f}, {0.0, 0.0, 0.0});
    GIANT_CHECK(f.run("edit_model", {{"id", a}, {"op", "extrude"}, {"faces", {0}}, {"by", 0.5}}).ok);
    world::Entity copy = *f.state.scene.find(a);
    copy.id = 0;
    copy.transform.position = {10.0, 0.0, 0.0};
    const world::EntityId b = f.state.scene.add(copy);
    GIANT_CHECK(f.run("edit_model", {{"id", a}, {"op", "extrude"}, {"faces", {1}}, {"by", 0.5}}).ok);
    GIANT_CHECK(f.run("edit_model", {{"id", b}, {"op", "extrude"}, {"faces", {2}}, {"by", 0.5}}).ok);
    const std::string first = f.state.scene.find(a)->mesh, second = f.state.scene.find(b)->mesh;
    GIANT_CHECK(first != second && f.state.scene.models.size() == 2);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), back).has_value());
    for (const std::string& mesh : {first, second}) {
        GIANT_CHECK(std::any_of(back.models.begin(), back.models.end(), [&](const world::Model& m) { return model_path(m) == mesh; }));
    }
    while (f.state.scene.find(b)->mesh != f.state.scene.find(a)->mesh) GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.models.size() == 1);
    f.physics.flush(f.state.scene);
    const auto hit = f.physics.world().raycast({10.0, 50.0, 0.0}, {0.0f, -1.0f, 0.0f}, 100.0);
    GIANT_CHECK(hit.has_value() && hit->user == b);
}

GIANT_TEST("models: a copy of a modelled block gets a model of its own when either is edited") {
    Fixture f;
    const world::EntityId a = f.block({{"shape", "box"}, {"size", {2, 2, 2}}, {"position", {0, 0, 0}}});
    GIANT_CHECK(f.run("make_model", {{"id", a}}).ok);
    world::Entity copy = *f.state.scene.find(a);
    copy.id = 0;
    copy.transform.position = {10.0, 0.0, 0.0};
    const world::EntityId b = f.state.scene.add(copy);
    const std::string shared = f.state.scene.find(a)->mesh;
    GIANT_CHECK(f.state.scene.find(b)->mesh == shared);
    GIANT_CHECK(f.run("edit_model", {{"id", b}, {"op", "extrude"}, {"faces", {0}}, {"by", 1.0}}).ok);
    // The first still draws its version, which the scene still has; the copy a new model.
    GIANT_CHECK(f.state.scene.find(a)->mesh == shared);
    GIANT_CHECK(f.state.scene.models.size() == 2);
    GIANT_CHECK(model_name_of_path(f.state.scene.find(b)->mesh) != model_name_of_path(shared));
    world::Scene again;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), again).has_value());
    GIANT_CHECK(again.models.size() == 2);
}

GIANT_TEST("blockout: a piece goes to Blender and back again and again, and what one bumps into is always the newest") {
    Solid f;
    const world::EntityId old = f.block("box", {2.0f, 6.0f, 2.0f}, {10.0, 0.0, 0.0});
    const std::string manifest = path_to_utf8(f.folder / "giant_pieces.json");
    const auto top = [&]() {
        f.physics.flush(f.state.scene);
        const auto hit = f.physics.world().raycast({10.0, 50.0, 0.0}, {0.0f, -1.0f, 0.0f}, 100.0);
        return hit ? hit->point.y : -1.0;
    };
    const auto send = [&](float height, bool gone) {
        ExportThing t;
        t.name = "Pillar";
        Block b;
        b.size = {2.0f, height, 2.0f};
        t.mesh = block_import(b).mesh;
        const ExportFiles piece = blockout_files(std::span<const ExportThing>(&t, 1), {}, "test");
        std::ofstream(f.folder / "Pillar.glb", std::ios::binary).write(reinterpret_cast<const char*>(piece.glb.data()), static_cast<std::streamsize>(piece.glb.size()));
        Json j = {{"origin", {10, 0, 0}}, {"pieces", Json::array()}, {"gone", Json::array()}};
        if (gone) j["gone"].push_back("Pillar.glb");
        else j["pieces"].push_back({{"name", "Pillar"}, {"file", "Pillar.glb"}, {"position", {0, 0, 0}}, {"replaces", old}});
        std::ofstream(f.folder / "giant_pieces.json") << j.dump();
        GIANT_CHECK(f.run("import_blockout_pieces", {{"file", manifest}}).ok);
    };
    GIANT_CHECK(std::fabs(top() - 6.0) < 1e-3);
    send(1.0f, false); // (lower than the block it replaces, which is hidden)
    GIANT_CHECK(std::fabs(top() - 1.0) < 1e-3);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(std::fabs(top() - 6.0) < 1e-3);
    GIANT_CHECK(f.commands.redo());
    for (int k = 0; k < 40; ++k) {
        const float height = 1.0f + 0.25f * static_cast<float>((k * 7) % 11);
        send(height, false);
        GIANT_CHECK(std::fabs(top() - static_cast<double>(height)) < 1e-3);
        if (k % 8 != 7) continue;
        send(1.0f, true); // (deleted in Blender: nothing stands there)
        GIANT_CHECK(top() < 0.0);
    }
    GIANT_CHECK(f.meshes->meshes().size() <= 4);
}

GIANT_TEST("blockout: dragging a block among thousands looks through none of the others") {
    Solid f;
    SceneFrame frame;
    const world::EntityId id = f.block("box", {2.0f, 2.0f, 2.0f}, {-80.0, 0.0, 0.0});
    world::Entity other = *f.state.scene.find(id);
    for (int k = 0; k < 5000; ++k) {
        other.id = 0;
        other.transform.position = {(k % 100) * 20.0, 0.0, (k / 100) * 20.0 + 100.0};
        f.state.scene.add(other);
    }
    const auto drawn = [&] {
        follow_made_meshes(f.state);
        scene_frame(f.state.scene, *f.renderer, *f.meshes, frame);
        return frame.cells_rebuilt;
    };
    (void)drawn();
    GIANT_CHECK(drawn() == 0);
    for (int k = 0; k < 300; ++k) { // (past where old shapes are let go)
        drag_top(f, id, 1, 3);
        GIANT_CHECK(drawn() == 1);
    }
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok && drawn() == 1);
    for (int k = 0; k < 300; ++k) {
        raise_top(f, id, 0.01, 4);
        GIANT_CHECK(drawn() == 1);
    }
    GIANT_CHECK(f.commands.undo() && drawn() == 1);
    GIANT_CHECK(f.commands.undo() && f.commands.undo() && drawn() == 1);
    GIANT_CHECK(stands(f, id, 2.0));
}

GIANT_TEST("models: edited while the game runs, what stands on a piece comes down onto its new shape") {
    Solid f;
    const world::EntityId id = f.block("box", {4.0f, 3.0f, 4.0f}, {0.0, 0.0, 0.0});
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
    world::Entity crate;
    crate.shape = world::Shape::cube;
    crate.body = world::BodyKind::dynamic;
    crate.transform.position = {0.3, 3.6, 0.2};
    const world::EntityId on = f.state.scene.add(crate);
    f.physics.set_simulating(true);
    const auto lies = [&](int frames) { // (its middle then)
        // The new shape made first: a worker makes it, and on a busy machine a test's frames pass before it gets a
        // turn, where a game's frames would have waited for it over real time. (A top raised further than what lies
        // on it in the time one shape takes leaves that inside: known, a drag's steps are small.)
        f.physics.flush(f.state.scene);
        for (int k = 0; k < frames; ++k) {
            const world::SceneChanges changed = f.state.scene.take_changes();
            f.physics.update(f.state.scene, changed, 1.0 / 60.0);
            std::this_thread::sleep_for(std::chrono::microseconds(200)); // (shapes are made by a worker)
        }
        const auto pose = f.physics.poses().find(on);
        return pose != f.physics.poses().end() ? pose->second.position.y : f.state.scene.find(on)->transform.position.y;
    };
    double top = 3.0;
    GIANT_CHECK(std::fabs(lies(300) - (top + 0.5)) < 0.03);
    for (const double by : {-1.0, -0.5, 1.2, -0.7, 0.4, -1.0}) {
        // Down at once; up as a drag does it, a little each frame or two: it lifts what lies on it.
        const int steps = by < 0.0 ? 1 : 12;
        for (int k = 0; k < steps; ++k) {
            const world::Model& m = f.state.scene.models[0];
            u32 up = 0;
            for (u32 i = 0; i < m.faces.size(); ++i) {
                if (face_normal(m, m.faces[i]).y > 0.5f) up = i;
            }
            GIANT_CHECK(f.run("edit_model", {{"id", id}, {"op", "move"}, {"faces", {up}}, {"offset", {0.0, by / steps, 0.0}}}).ok);
            (void)lies(2);
        }
        top += by;
        const double y = lies(300);
        GIANT_CHECK(std::fabs(y - (top + 0.5)) < 0.03);
    }
}

GIANT_TEST("models: a piece raised past what lies on it in one edit, or a block grown, lifts that onto its top") {
    Solid f;
    const world::EntityId id = f.block("box", {4.0f, 1.0f, 4.0f}, {0.0, 0.0, 0.0});
    const world::EntityId block = f.block("box", {4.0f, 1.0f, 4.0f}, {10.0, 0.0, 0.0});
    GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
    const auto crate_at = [&](DVec3 at) {
        world::Entity crate;
        crate.shape = world::Shape::cube;
        crate.body = world::BodyKind::dynamic;
        crate.transform.position = at;
        return f.state.scene.add(crate);
    };
    const world::EntityId on = crate_at({0.3, 1.6, 0.2}), on_block = crate_at({10.3, 1.6, 0.2});
    f.physics.set_simulating(true);
    const auto lies = [&](world::EntityId which, int frames) {
        f.physics.flush(f.state.scene);
        for (int k = 0; k < frames; ++k) {
            const world::SceneChanges changed = f.state.scene.take_changes();
            f.physics.update(f.state.scene, changed, 1.0 / 60.0);
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        const auto pose = f.physics.poses().find(which);
        return pose != f.physics.poses().end() ? pose->second.position.y : f.state.scene.find(which)->transform.position.y;
    };
    GIANT_CHECK(std::fabs(lies(on, 200) - 1.5) < 0.03 && std::fabs(lies(on_block, 1) - 1.5) < 0.03);
    // Up 2.5 m at once: the crate is wholly in the new shape. The block grows 2 m, as a typed size does.
    const world::Model& m = f.state.scene.models[0];
    u32 up = 0;
    for (u32 i = 0; i < m.faces.size(); ++i) {
        if (face_normal(m, m.faces[i]).y > 0.5f) up = i;
    }
    GIANT_CHECK(f.run("edit_model", {{"id", id}, {"op", "move"}, {"faces", {up}}, {"offset", {0.0, 2.5, 0.0}}}).ok);
    GIANT_CHECK(f.run("set_block", {{"id", block}, {"size", {4, 3, 4}}}).ok);
    GIANT_CHECK(std::fabs(lies(on, 200) - 4.0) < 0.03);
    GIANT_CHECK(std::fabs(lies(on_block, 1) - 3.5) < 0.03);
}

GIANT_TEST("models: whatever a command's undo brings back is there and solid, however long ago its mesh was let go") {
    Solid f;
    const Vec3 two{2.0f, 2.0f, 2.0f};
    const world::EntityId a = f.block("box", two, {0.0, 0.0, 0.0}), b = f.block("box", two, {10.0, 0.0, 0.0}), c = f.block("box", {3.0f, 2.0f, 3.0f}, {20.0, 0.0, 0.0});
    GIANT_CHECK(f.run("set_block", {{"id", a}, {"size", {2, 3, 2}}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {b}}}).ok);
    drag_top(f, c, 200, 7);
    GIANT_CHECK(stands(f, c, 4.0));
    GIANT_CHECK(f.commands.undo() && f.commands.undo());
    GIANT_CHECK(stands(f, b, 2.0) && stands(f, a, 3.0));
    // Commands at random on blocks, models and their copies, back and forth through them.
    for (u32 seed = 1; seed <= 6; ++seed) {
        Solid g;
        std::mt19937 rng(seed);
        const auto pick = [&](u32 n) { return static_cast<u32>(rng() % n); };
        for (int i = 0; i < 4; ++i) (void)g.block("box", two, {i * 10.0, 0.0, 0.0});
        const auto all_stand = [&] {
            for (usize i = 0; i < g.state.scene.entities().size(); ++i) {
                const world::Entity& e = g.state.scene.entities()[i];
                double height = -5.0;
                if (const auto block = block_from_path(e.mesh)) height = static_cast<double>(block->size.y);
                for (const world::Model& m : g.state.scene.models) {
                    if (model_path(m) != e.mesh) continue;
                    for (const Vec3& p : m.points) height = std::max(height, static_cast<double>(p.y));
                }
                GIANT_CHECK(stands(g, e.id, height));
            }
        };
        u64 group = 100;
        for (int k = 0; k < 60 && !g.state.scene.entities().empty(); ++k) {
            const auto& list = g.state.scene.entities();
            const world::EntityId id = list[pick(static_cast<u32>(list.size()))].id;
            const bool model = is_model_path(g.state.scene.find(id)->mesh);
            switch (pick(7)) {
            case 0: GIANT_CHECK(g.run("make_model", {{"id", id}}).ok); break;
            case 1:
            case 2: {
                ++group;
                const int n = pick(3) != 0 ? 3 : 90;
                if (!model) drag_top(g, id, n, group);
                for (int i = 0; model && i < n; ++i) raise_top(g, id, 0.01, group);
                break;
            }
            case 3: GIANT_CHECK(g.run("duplicate_entities", {{"ids", {id}}, {"offset", {100.0 + k * 10.0, 0.0, 0.0}}}).ok); break;
            case 4: GIANT_CHECK(g.run("delete_entities", {{"ids", {id}}}).ok); break;
            case 5:
                for (u32 n = 1 + pick(6); n > 0; --n) (void)g.commands.undo();
                break;
            default:
                for (u32 n = 1 + pick(4); n > 0; --n) (void)g.commands.redo();
                break;
            }
            all_stand();
        }
        while (g.commands.undo()) {}
        all_stand();
        while (g.commands.redo()) {}
        all_stand();
    }
}

GIANT_TEST("models: a saved scene opens with its pieces as they were saved, over any other") {
    Solid first;
    const std::string file = path_to_utf8(first.folder / "one.scene.json");
    const world::EntityId id = first.block("box", {2.0f, 2.0f, 2.0f}, {0.0, 0.0, 0.0});
    GIANT_CHECK(first.run("make_model", {{"id", id}}).ok);
    raise_top(first, id, 1.0);
    GIANT_CHECK(first.run("save_scene", {{"path", file}}).ok);
    Solid f; // (an editor that never had it)
    ai::CommandResult r = f.run("load_scene", {{"path", file}});
    GIANT_CHECK(r.ok && !r.value.contains("mesh_errors"));
    GIANT_CHECK(stands(f, id, 3.0));
    // Changed, a long drag too, and opened again: as it was saved. Undone: as it was changed.
    raise_top(f, id, 2.0);
    for (int k = 0; k < 200; ++k) raise_top(f, id, 0.01, 5);
    GIANT_CHECK(stands(f, id, 7.0));
    r = f.run("load_scene", {{"path", file}});
    GIANT_CHECK(r.ok && !r.value.contains("mesh_errors"));
    GIANT_CHECK(stands(f, id, 3.0));
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(stands(f, id, 7.0));
    // Over another scene's model of the same name.
    Solid g;
    GIANT_CHECK(g.block("box", {2.0f, 5.0f, 2.0f}, {0.0, 0.0, 0.0}) == id && g.run("make_model", {{"id", id}}).ok);
    raise_top(g, id, 2.0);
    GIANT_CHECK(g.run("load_scene", {{"path", file}}).ok);
    GIANT_CHECK(stands(g, id, 3.0));
}

GIANT_TEST("models: far parts of a world keep their blocks and copies while the near ones are edited") {
    Solid f;
    WorldStreaming world;
    SceneFrame frame;
    f.state.world = &world;
    f.physics.take_frame_changes = [&frame] { return frame.take_for_followers(); };
    world.settings.load_radius = 200;
    world.settings.unload_margin = 64;
    world.settings.unload_every = 1;
    const Vec3 wall{4.0f, 3.0f, 2.0f};
    const world::EntityId near_wall = f.block("box", wall, {0.0, 0.0, 0.0}), far_wall = f.block("box", wall, {3000.0, 0.0, 0.0});
    const world::EntityId piece = f.block("box", {2.0f, 2.0f, 2.0f}, {10.0, 0.0, 0.0});
    GIANT_CHECK(f.run("make_model", {{"id", piece}}).ok);
    raise_top(f, piece, 1.0);
    world::Entity copy = *f.state.scene.find(piece);
    copy.id = 0;
    copy.transform.position.x = 3010.0;
    const world::EntityId far_copy = f.state.scene.add(copy);
    const auto go = [&](double x) {
        for (int k = 0; k < 60; ++k) {
            world.finish_reads();
            follow_made_meshes(f.state);
            scene_frame(f.state.scene, *f.renderer, *f.meshes, frame);
            world.update(f.state.scene, f.state.scene_generation, {x, 10.0, 0.0}, frame);
        }
    };
    GIANT_CHECK(f.run("save_world", {{"folder", path_to_utf8(f.folder / "world")}}).ok);
    go(0.0);
    GIANT_CHECK(f.state.scene.find(far_wall) == nullptr && f.state.scene.find(far_copy) == nullptr);
    GIANT_CHECK(f.run("set_block", {{"id", near_wall}, {"size", {5, 3, 2}}}).ok);
    drag_top(f, near_wall, 200, 4);
    for (int k = 0; k < 200; ++k) raise_top(f, piece, 0.01, 5);
    GIANT_CHECK(stands(f, near_wall, 5.0) && stands(f, piece, 5.0));
    go(3000.0);
    GIANT_CHECK(stands(f, far_wall, 3.0));
    GIANT_CHECK(stands(f, far_copy, 5.0)); // (the model as it is now)
    go(0.0);
    GIANT_CHECK(stands(f, piece, 5.0) && stands(f, near_wall, 5.0));
    f.physics.take_frame_changes = nullptr;
    f.state.world = nullptr;
}

GIANT_TEST("models: hundreds of pieces come at once, each drawn and solid") {
    Solid f;
    std::vector<world::EntityId> ids;
    for (int k = 0; k < 300; ++k) {
        const world::EntityId id = f.block("box", {2.0f, 2.0f, 2.0f}, {k * 10.0, 0.0, 0.0});
        GIANT_CHECK(f.run("make_model", {{"id", id}}).ok);
        raise_top(f, id, 0.01 * (k + 1));
        ids.push_back(id);
    }
    const std::string text = world::save_scene(f.state.scene);
    Solid g; // (read straight into the scene, with nobody importing what it uses)
    GIANT_CHECK(!world::load_scene(text, g.state.scene).has_value());
    for (int k = 0; k < 300; ++k) GIANT_CHECK(stands(g, ids[static_cast<usize>(k)], 2.0 + 0.01 * (k + 1)));
}

GIANT_TEST("blockout: who finds the way goes round a wall an undo brought back") {
    Solid f;
    NavState nav(f.renderer.get(), f.meshes.get(), nullptr);
    f.state.nav = &nav;
    register_nav_commands(f.commands, f.state);
    world::Entity ground;
    ground.shape = world::Shape::plane;
    ground.transform.scale = {80.0f, 1.0f, 80.0f};
    f.state.scene.add(ground);
    const world::EntityId wall = f.block("box", {1.0f, 3.0f, 8.0f}, {0.0, 0.0, 0.0});
    const world::EntityId other = f.block("box", {2.0f, 2.0f, 2.0f}, {0.0, 0.0, 25.0});
    const auto way = [&] { // (how long, from one side of the wall to the other)
        f.physics.flush(f.state.scene);
        nav.follow(f.state.scene, f.state.scene.take_changes());
        const ai::CommandResult r = f.run("find_path", {{"from", {-10, 0, 0.5}}, {"to", {10, 0, 0.5}}});
        GIANT_CHECK(r.ok && r.value["state"] == "found");
        return r.value["length"].get<double>();
    };
    const double round = way();
    GIANT_CHECK(round > 21.0);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {wall}}}).ok);
    GIANT_CHECK(way() < 20.1);
    drag_top(f, other, 200, 7);
    (void)way();
    GIANT_CHECK(f.commands.undo() && f.commands.undo());
    GIANT_CHECK(std::fabs(way() - round) < 0.2);
}
