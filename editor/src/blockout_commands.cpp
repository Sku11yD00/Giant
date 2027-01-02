// Blockout's commands (blockout.h): add_block, set_block, get_blocks, export_blockout, import_blockout_pieces.
#include "blockout.h"

#include "editor_commands.h"
#include "material_maps.h"
#include "mesh_library.h"
#include "model_mesh.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <unordered_set>

namespace giant::editor {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Entity;
using world::EntityId;

namespace {

namespace fs = std::filesystem;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "blockout command could not be registered");
}

// The block an entity draws (none: it is not a block).
std::optional<Block> block_of(const Entity& e) {
    if (e.shape != world::Shape::mesh || !is_block_path(e.mesh)) return std::nullopt;
    return block_from_path(e.mesh);
}

Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Json dvec(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }
Vec3 vec_of(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
DVec3 dvec_of(const Json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }

Json block_json(const Block& block) {
    const Block b = resolved(block);
    Json j = {{"shape", to_string(b.shape)}, {"size", vec(b.size)}};
    if (b.shape == BlockShape::stairs) j["steps"] = b.steps;
    if (b.shape == BlockShape::cylinder) j["sides"] = b.sides;
    if (b.shape == BlockShape::room) {
        j["wall"] = b.wall;
        j["ceiling"] = b.ceiling;
        j["door"] = b.door;
    }
    if (b.shape == BlockShape::doorway || b.shape == BlockShape::window || b.shape == BlockShape::arch || (b.shape == BlockShape::room && b.door)) {
        j["opening_width"] = b.opening_width;
        j["opening_height"] = b.opening_height;
    }
    if (b.shape == BlockShape::window) j["sill"] = b.sill;
    return j;
}

Json entity_block_json(const Entity& e, const Block& b) {
    Json j = block_json(b);
    const EulerDegrees r = euler_from_quat(e.transform.rotation);
    j["id"] = e.id;
    j["name"] = e.name;
    j["mesh"] = e.mesh;
    j["position"] = dvec(e.transform.position);
    j["rotation"] = {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}};
    j["colour"] = vec(e.material.base_color);
    j["visible"] = e.visible;
    return j;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The block's fields the arguments give, over `b`. "" or why not.
std::string read_block(const Json& args, Block& b) {
    if (args.contains("shape")) b.shape = *block_shape_from_string(args["shape"].get<std::string>());
    if (args.contains("size")) b.size = vec_of(args["size"]);
    if (args.contains("steps")) b.steps = args["steps"].get<u32>();
    if (args.contains("sides")) b.sides = args["sides"].get<u32>();
    if (args.contains("opening_width")) b.opening_width = args["opening_width"].get<float>();
    if (args.contains("opening_height")) b.opening_height = args["opening_height"].get<float>();
    if (args.contains("sill")) b.sill = args["sill"].get<float>();
    if (args.contains("wall")) b.wall = args["wall"].get<float>();
    if (args.contains("ceiling")) b.ceiling = args["ceiling"].get<bool>();
    if (args.contains("door")) b.door = args["door"].get<bool>();
    // (What the shape does not use is left out of its name: block_path.)
    return block_problem(b);
}

std::optional<Vec3> colour_named(const std::string& name) {
    for (const BlockColour& c : k_block_colours) {
        if (lower(c.name) == lower(name)) return c.colour;
    }
    return std::nullopt;
}

// The turn the arguments give over `turn`: `yaw` (degrees about up) or `rotation` {pitch, yaw, roll}.
Quat read_turn(const Json& args, Quat turn) {
    if (args.contains("rotation")) {
        EulerDegrees r = euler_from_quat(turn);
        const Json& j = args["rotation"];
        if (j.contains("pitch")) r.pitch = j["pitch"].get<float>();
        if (j.contains("yaw")) r.yaw = j["yaw"].get<float>();
        if (j.contains("roll")) r.roll = j["roll"].get<float>();
        turn = normalize(quat_from_euler(r));
    }
    if (args.contains("yaw")) {
        EulerDegrees r = euler_from_quat(turn);
        r.yaw = args["yaw"].get<float>();
        turn = normalize(quat_from_euler(r));
    }
    return turn;
}

// Hidden, and nothing one bumps into: what is only hidden still collides.
Entity out_of_the_way(Entity e) {
    e.visible = false;
    e.body = world::BodyKind::none;
    return e;
}

// Loads the block's mesh (made from its name at once): "" or why not.
std::string load_block(EditorState& state, const std::string& path) {
    if (state.meshes == nullptr) return {};
    const MeshLibrary::Loaded loaded = state.meshes->load_made(path);
    return loaded.mesh == nullptr ? loaded.error : std::string{};
}

Json block_properties() {
    Json shapes = Json::array();
    for (usize i = 0; i < k_block_shape_count; ++i) shapes.push_back(to_string(static_cast<BlockShape>(i)));
    Json colours = Json::array();
    for (const BlockColour& c : k_block_colours) colours.push_back(lower(c.name));
    const Json metres = {{"type", "number"}, {"minimum", 0}, {"maximum", k_most_block}};
    return {
        {"shape", {{"type", "string"}, {"enum", shapes}}},
        {"size",
         {{"type", "array"},
          {"minItems", 3},
          {"maxItems", 3},
          {"items", {{"type", "number"}, {"minimum", k_least_block}, {"maximum", k_most_block}}},
          {"description", "Metres: width (x, a ramp's and stairs' run, a wall's length), height, depth (z, a wall's thickness)."}}},
        {"steps", {{"type", "integer"}, {"minimum", 0}, {"maximum", k_most_steps}, {"description", "Stairs: 0 as many as 18 cm rises need."}}},
        {"sides", {{"type", "integer"}, {"minimum", 0}, {"maximum", k_most_sides}, {"description", "Cylinder: 0 is 16; else 3 up."}}},
        {"opening_width", metres},
        {"opening_height", metres},
        {"sill", metres},
        {"wall", metres},
        {"ceiling", {{"type", "boolean"}}},
        {"door", {{"type", "boolean"}}},
        {"yaw", {{"type", "number"}, {"minimum", -3600}, {"maximum", 3600}}},
        {"rotation",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"pitch", {{"type", "number"}, {"minimum", -3600}, {"maximum", 3600}}},
            {"yaw", {{"type", "number"}, {"minimum", -3600}, {"maximum", 3600}}},
            {"roll", {{"type", "number"}, {"minimum", -3600}, {"maximum", 3600}}}}}}},
        {"colour", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}}},
        {"colour_name", {{"type", "string"}, {"enum", colours}}},
        {"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
    };
}

std::string capitalised(const char* s) {
    std::string out(s);
    if (!out.empty()) out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

// What one entity gives the export: its mesh in its own space with its scale in it (none for what does not
// go: a file's mesh, a person, cloth...). Kits give their pieces' made meshes and cubes (a breakable one its
// whole look only).
struct Part {
    geometry::TriangleMesh mesh;
    bool grid = false;
    std::vector<Vec3> colours;        // a model's: each face its colour
    std::vector<u16> triangle_colours;
    std::string model;
};

void add_placed(geometry::TriangleMesh& into, const geometry::TriangleMesh& mesh, const Vec3& scale, const Quat& turn, const Vec3& at) {
    const u32 base = static_cast<u32>(into.vertices.size());
    const auto least = [](float s) { return std::copysign(std::max(std::fabs(s), 1e-6f), s); };
    for (geometry::Vertex v : mesh.vertices) {
        v.position = rotate(turn, Vec3{v.position.x * scale.x, v.position.y * scale.y, v.position.z * scale.z}) + at;
        const Vec3 n{v.normal.x / least(scale.x), v.normal.y / least(scale.y), v.normal.z / least(scale.z)};
        v.normal = normalize_or_zero(rotate(turn, n));
        into.vertices.push_back(v);
    }
    // (Mirrored: its triangles run the other way round.)
    const bool mirrored = scale.x * scale.y * scale.z < 0.0f;
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        for (const usize k : {usize{0}, usize{mirrored ? 2u : 1u}, usize{mirrored ? 1u : 2u}}) into.indices.push_back(base + mesh.indices[t + k]);
    }
}

// A unit cube of that size with the grid in metres (a cube entity's middle at its origin).
geometry::TriangleMesh metre_cube(const Vec3& size) {
    Block b;
    b.size = {std::max(std::fabs(size.x), k_least_block), std::max(std::fabs(size.y), k_least_block), std::max(std::fabs(size.z), k_least_block)};
    geometry::TriangleMesh m = block_import(b).mesh;
    for (geometry::Vertex& v : m.vertices) v.position.y -= b.size.y * 0.5f;
    return m;
}

// What an export reads of the scene, copied (so the export can run on a worker while the scene changes).
struct ExportScene {
    std::vector<Entity> entities;
    std::vector<world::Model> models;
    std::vector<world::Kit> kits;
    const world::Kit* find_kit(std::string_view name) const {
        const auto it = std::find_if(kits.begin(), kits.end(), [&](const world::Kit& k) { return k.name == name; });
        return it == kits.end() ? nullptr : &*it;
    }
};

std::optional<Part> export_part(const ExportScene& scene, const Entity& e) {
    if (e.person != 0) return std::nullopt;
    const Vec3 s = e.transform.scale;
    if (e.shape == world::Shape::cube) {
        Part p;
        p.mesh = metre_cube(s);
        p.grid = true;
        return p;
    }
    if (e.shape == world::Shape::mesh) {
        if (const std::optional<Block> b = block_of(e); b && block_problem(*b).empty()) {
            Part p;
            p.grid = true;
            add_placed(p.mesh, block_import(*b).mesh, s, {}, {});
            return p;
        }
        if (const std::optional<std::string> name = model_name_of_path(e.mesh)) {
            const auto it = std::find_if(scene.models.begin(), scene.models.end(), [&](const world::Model& m) { return m.name == *name; });
            if (it == scene.models.end()) return std::nullopt;
            const geometry::ImportResult r = model_import(*it);
            Part p;
            p.grid = true;
            p.model = *name;
            add_placed(p.mesh, r.mesh, s, {}, {});
            for (const geometry::ImportedMaterial& m : r.materials) p.colours.push_back(m.base_color);
            p.triangle_colours = r.triangle_materials;
            return p;
        }
        std::optional<geometry::ImportResult> made = MeshLibrary::made_import(e.mesh);
        if (!made || !made->ok()) return std::nullopt;
        Part p;
        add_placed(p.mesh, made->mesh, s, {}, {});
        return p;
    }
    if (e.shape != world::Shape::kit) return std::nullopt;
    const world::Kit* kit = scene.find_kit(e.kit);
    if (kit == nullptr) return std::nullopt;
    const bool has_whole = std::any_of(kit->pieces.begin(), kit->pieces.end(), [](const world::KitPiece& p) { return p.whole; });
    Part part;
    for (const world::KitPiece& piece : kit->pieces) {
        if (has_whole ? !piece.whole : piece.parent != world::k_no_parent) continue;
        geometry::TriangleMesh m;
        if (piece.shape == world::Shape::cube) {
            m = metre_cube(piece.transform.scale);
        } else if (piece.shape == world::Shape::mesh) {
            std::optional<geometry::ImportResult> made = MeshLibrary::made_import(piece.mesh);
            if (!made || !made->ok()) continue;
            add_placed(m, made->mesh, piece.transform.scale, {}, {});
        } else {
            continue;
        }
        // The piece in the kit's space, then the entity's scale over it.
        const DVec3 at = piece.transform.position;
        geometry::TriangleMesh placed;
        add_placed(placed, m, {1.0f, 1.0f, 1.0f}, piece.transform.rotation, Vec3{static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z)});
        add_placed(part.mesh, placed, s, {}, {});
    }
    if (part.mesh.indices.empty()) return std::nullopt;
    return part;
}

bool write_file(const fs::path& file, const void* data, usize size, std::string& why) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        why = "cannot write " + path_to_utf8(file);
        return false;
    }
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!out) {
        why = "cannot write " + path_to_utf8(file);
        return false;
    }
    return true;
}

// A file's path as an entity keeps it: relative to the working folder where it lies inside it.
std::string kept_path(const fs::path& file) {
    std::error_code ec;
    const fs::path here = fs::current_path(ec);
    const fs::path whole = fs::weakly_canonical(fs::absolute(file, ec), ec);
    if (!ec && !here.empty()) {
        const fs::path rel = whole.lexically_relative(here);
        if (!rel.empty() && *rel.begin() != "..") return path_to_utf8(rel.generic_string());
    }
    return path_to_utf8(whole.generic_string());
}


// The export itself, from a copy of what it reads: gathers the meshes (spread over threads), packs the files and
// writes them. Runs on the main thread (the command) or on a worker (`background`).
struct ExportAsk {
    ExportScene scene;
    fs::path file;
    bool blocks_only = false;
    bool by_ids = false;
    std::optional<DVec3> origin;
};
CommandResult run_export(const ExportAsk& ask) {
    using Clock = std::chrono::steady_clock;
    const auto since = [](Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
    const Clock::time_point t_start = Clock::now();
    const std::vector<Entity>& picked = ask.scene.entities;
    // Each thing's mesh: independent, so made on several threads at once.
    std::vector<std::optional<Part>> parts(picked.size());
    const usize workers = std::clamp<usize>(std::thread::hardware_concurrency(), 1, 8);
    const usize per = (picked.size() + workers - 1) / workers;
    std::mutex failed_lock;
    std::string failed; // (the first thing that could not be made: the export fails with it)
    const auto gather = [&](usize w) {
        try {
            for (usize i = w * per; i < std::min(picked.size(), (w + 1) * per); ++i) {
                const std::optional<Block> b = block_of(picked[i]);
                parts[i] = ask.blocks_only && !b ? std::nullopt : export_part(ask.scene, picked[i]);
            }
        } catch (const std::exception& error) {
            const std::lock_guard lock(failed_lock);
            if (failed.empty()) failed = error.what()[0] != '\0' ? error.what() : "out of memory";
        }
    };
    {
        std::vector<std::thread> threads;
        usize w = 0;
        try {
            for (; w + 1 < workers && (w + 1) * per < picked.size(); ++w) threads.emplace_back(gather, w);
        } catch (const std::system_error&) {
            // (No more threads to be had: the rest here.)
        }
        for (; w < workers && w * per < picked.size(); ++w) gather(w);
        for (std::thread& t : threads) t.join();
    }
    if (!failed.empty()) return CommandResult::failure("could not export: " + failed);
    std::vector<ExportThing> things;
    std::vector<std::pair<DVec3, DVec3>> boxes;
    std::vector<DVec3> places;
    Json skipped = Json::array();
    for (usize i = 0; i < picked.size(); ++i) {
        const Entity* e = &picked[i];
        const std::optional<Block> b = block_of(*e);
        std::optional<Part>& part = parts[i];
        if (!part) {
            // (Left out quietly when not asked for by id: the ground's rocks, people, lamps.)
            if (ask.by_ids || e->shape == world::Shape::mesh) skipped.push_back({{"id", e->id}, {"name", e->name}});
            continue;
        }
        ExportThing t;
        t.name = e->name.empty() ? "thing " + std::to_string(e->id) : e->name;
        t.id = e->id;
        t.block = b ? e->mesh : std::string{};
        t.rotation = e->transform.rotation;
        t.colour = e->material.base_color;
        t.grid = part->grid;
        t.colours = std::move(part->colours);
        t.triangle_colours = std::move(part->triangle_colours);
        t.model = std::move(part->model);
        Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        for (const geometry::Vertex& v : part->mesh.vertices) {
            const Vec3 p = rotate(t.rotation, v.position);
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        const DVec3 at = e->transform.position;
        boxes.push_back({at + DVec3{lo.x, lo.y, lo.z}, at + DVec3{hi.x, hi.y, hi.z}});
        places.push_back(at);
        t.mesh = std::move(part->mesh);
        things.push_back(std::move(t));
    }
    if (things.empty()) return CommandResult::failure(ask.blocks_only ? "no blocks to export (add_block makes them)" : "nothing to export: no blocks, cubes or grey-box pieces");
    const DVec3 origin = ask.origin ? *ask.origin : export_origin(boxes);
    for (usize i = 0; i < things.size(); ++i) {
        const DVec3 d = places[i] - origin;
        things[i].position = {static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)};
    }
    const double gather_ms = since(t_start);
    const Clock::time_point t_pack = Clock::now();
    const ExportFiles files = blockout_files(things, origin, "Giant editor");
    const double pack_ms = since(t_pack);
    const Clock::time_point t_write = Clock::now();
    std::string why;
    const fs::path& file = ask.file;
    if (!write_file(file, files.glb.data(), files.glb.size(), why)) return CommandResult::failure(why);
    fs::path sidecar = file;
    sidecar.replace_extension(".giant.json");
    if (!write_file(sidecar, files.giant_json.data(), files.giant_json.size(), why)) return CommandResult::failure(why);
    std::error_code ec;
    return CommandResult::success({{"file", path_to_utf8(fs::absolute(file, ec))},
                                   {"giant_json", path_to_utf8(fs::absolute(sidecar, ec))},
                                   {"origin", dvec(origin)},
                                   {"exported", things.size()},
                                   {"bytes", files.glb.size()},
                                   {"ms", {{"gather", gather_ms}, {"pack", pack_ms}, {"write", since(t_write)}}},
                                   {"skipped", std::move(skipped)}});
}

// The one export running in the background, if any (the File menu's and the Blockout tool's: no frame waits on it).
struct BackgroundExport {
    std::mutex mutex;
    std::future<CommandResult> running;
    std::string file;
};
BackgroundExport& background_export() {
    static BackgroundExport b;
    return b;
}

} // namespace

std::optional<ai::CommandResult> take_background_export() {
    BackgroundExport& job = background_export();
    const std::lock_guard lock(job.mutex);
    if (!job.running.valid() || job.running.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
    return job.running.get();
}

bool background_export_running() {
    BackgroundExport& job = background_export();
    const std::lock_guard lock(job.mutex);
    return job.running.valid(); // (written, its answer not yet taken: still in the way of another)
}

std::optional<Block> entity_block(const world::Entity& e) { return block_of(e); }

world::Entity make_block_entity(const Block& b, const DVec3& at, const Quat& turn, const Vec3& colour, std::string name) {
    Entity e;
    e.name = std::move(name);
    e.shape = world::Shape::mesh;
    e.mesh = block_path(b);
    e.transform.position = at;
    e.transform.rotation = turn;
    e.material = block_material(colour);
    e.collision = world::Collision::exact; // (stairs, doorways, rooms: their triangles, so ways in stay open)
    return e;
}

void register_blockout_commands(ai::CommandRegistry& registry, EditorState& state) {
    Json add_properties = block_properties();
    add_properties["position"] = {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}},
                                  {"description", "World metres: the middle of its footprint, at its bottom."}};
    add_properties["select"] = {{"type", "boolean"}, {"description", "Default true: the new block is picked."}};
    add(registry,
        {"add_block",
         "Adds a block: a blockout shape (box, ramp, stairs, cylinder, doorway, window, arch, room) that stays a clean shape "
         "at any size, with a 1 m grid on it, solid by its triangles (stairs are climbed, doorways walked through). Its "
         "origin is the middle of its footprint, at its bottom: `position`. Width along its own x (ramps and stairs rise "
         "toward +x; a wall runs along x), height up, depth along z (a wall's thickness). `yaw` turns it about up (or "
         "`rotation`). Stairs: `steps` (0: as many as 18 cm rises need). Cylinder: `sides`. Doorway, window, arch: "
         "`opening_width` and `opening_height` (0: a default that fits; an arch's to the top of its round), a window's "
         "`sill`. Room: hollow, its walls, floor and ceiling `wall` thick, `ceiling`, `door` (a doorway in its front, "
         "-z, wall). Its look: `colour` (linear) or `colour_name` (grey, floor, wall, cover, climb, hazard, water, goal). "
         "Undoable. Returns the block (get_blocks' fields).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"shape", "size", "position"}}, {"properties", add_properties}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Block b;
             if (std::string why = read_block(args, b); !why.empty()) return CommandResult::failure(why);
             Vec3 colour = k_block_colours[0].colour;
             if (args.contains("colour")) colour = vec_of(args["colour"]);
             if (args.contains("colour_name")) colour = *colour_named(args["colour_name"].get<std::string>());
             const Quat turn = read_turn(args, {});
             std::string name = args.contains("name") ? args["name"].get<std::string>()
                                                      : capitalised(to_string(b.shape)) + " " + std::to_string(state.scene.next_id());
             Entity e = make_block_entity(b, dvec_of(args["position"]), turn, colour, std::move(name));
             if (std::string why = load_block(state, e.mesh); !why.empty()) return CommandResult::failure(why);
             const EntityId id = state.scene.add(e);
             if (id == 0) return CommandResult::failure("no entity ids left");
             e.id = id;
             if (args.value("select", true)) state.selected = id;
             context.record(scene_change(
                 state,
                 [&state, id] {
                     const EntityId ids[1] = {id};
                     state.scene.remove_many(ids);
                     if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                 },
                 [&state, e] {
                     if (state.scene.find(e.id) == nullptr) state.scene.add(e);
                 }));
             return CommandResult::success(entity_block_json(e, b));
         }});

    Json set_properties = block_properties();
    set_properties["id"] = {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}};
    set_properties["position"] = add_properties["position"];
    set_properties["push"] = {{"type", "object"},
                              {"additionalProperties", false},
                              {"required", {"face", "by"}},
                              {"properties",
                               {{"face", {{"type", "string"}, {"enum", {"+x", "-x", "+y", "-y", "+z", "-z"}}}},
                                {"by", {{"type", "number"}, {"minimum", -k_most_block}, {"maximum", k_most_block}}}}}};
    add(registry,
        {"set_block",
         "Changes a block (add_block's fields; left out: as they are). `push` moves one face of its box out (`by` metres; "
         "in: less than 0) along its own axes (+x, -x, +y, -y, +z, -z) while the face across stays put: the block grows "
         "or shrinks and its position follows, its corners square and its grid still metres. A plain cube entity given "
         "a shape becomes a block of its size. Undoable (a drag, one merge group: one step). Returns the block.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"id"}}, {"properties", set_properties}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* found = state.scene.find(id);
             if (found == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Entity before = *found;
             Entity after = before;
             std::optional<Block> had = block_of(before);
             if (!had) {
                 // (A cube made into a block keeps its size and place: its middle at its bottom now.)
                 if (before.shape != world::Shape::cube || !args.contains("shape")) {
                     return CommandResult::failure(before.name + " is not a block (add_block makes them; a cube given a `shape` becomes one)");
                 }
                 Block b;
                 b.size = {std::fabs(before.transform.scale.x), std::fabs(before.transform.scale.y), std::fabs(before.transform.scale.z)};
                 const Vec3 down = rotate(before.transform.rotation, Vec3{0.0f, -b.size.y * 0.5f, 0.0f});
                 after.transform.position = before.transform.position + DVec3{down.x, down.y, down.z};
                 after.transform.scale = {1.0f, 1.0f, 1.0f};
                 after.material = block_material(before.material.base_color);
                 after.collision = world::Collision::exact;
                 had = b;
             }
             Block b = *had;
             if (std::string why = read_block(args, b); !why.empty()) return CommandResult::failure(why);
             if (args.contains("position")) after.transform.position = dvec_of(args["position"]);
             after.transform.rotation = read_turn(args, after.transform.rotation);
             if (args.contains("push")) {
                 const BlockPlace pushed = push_face(b, after.transform, *block_face_from_string(args["push"]["face"].get<std::string>()),
                                                     args["push"]["by"].get<float>());
                 b = pushed.block;
                 after.transform = pushed.transform;
                 if (std::string why = block_problem(b); !why.empty()) return CommandResult::failure(why);
             }
             if (args.contains("colour")) after.material.base_color = vec_of(args["colour"]);
             if (args.contains("colour_name")) after.material.base_color = *colour_named(args["colour_name"].get<std::string>());
             if (args.contains("name")) after.name = args["name"].get<std::string>();
             after.shape = world::Shape::mesh;
             after.mesh = block_path(b);
             if (std::string why = load_block(state, after.mesh); !why.empty()) return CommandResult::failure(why);
             const auto set = [&state](const Entity& value) {
                 if (block_of(value)) (void)load_block(state, value.mesh); // (let go since, maybe)
                 if (Entity* target = state.scene.modify(value.id)) {
                     const std::string was = target->mesh;
                     *target = value;
                     if (state.meshes != nullptr && was != value.mesh) state.meshes->superseded(was, state.scene);
                 }
             };
             set(after);
             context.record(scene_change(state, [set, before] { set(before); }, [set, after] { set(after); }));
             return CommandResult::success(entity_block_json(after, b));
         }});

    add(registry,
        {"get_blocks",
         "Lists the scene's blocks (add_block): each one's id, name, shape, size and the rest of its fields, position, "
         "rotation, colour and whether it shows. `ids`: only those.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "ids": {"type": "array", "maxItems": 100000, "items": {"type": "integer", "minimum": 1, "maximum": 9007199254740991}}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             Json out = Json::array();
             const auto one = [&](const Entity& e) {
                 if (const std::optional<Block> b = block_of(e)) out.push_back(entity_block_json(e, *b));
             };
             if (args.contains("ids")) {
                 for (const Json& id : args["ids"]) {
                     const Entity* e = state.scene.find(id.get<EntityId>());
                     if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id.get<EntityId>()));
                     if (!block_of(*e)) return CommandResult::failure(e->name + " is not a block");
                     one(*e);
                 }
             } else {
                 for (const Entity& e : state.scene.entities()) one(e);
             }
             return CommandResult::success({{"blocks", std::move(out)}});
         }});

    add(registry,
        {"export_blockout",
         "Writes the blockout for Blender: `file` (a .glb, relative to the project folder; default exports/blockout.glb) "
         "in metres with Y up, glTF's own units, which Blender's importer opens at true scale (its Z up). Each thing is a "
         "node of its own (its name, its place and turn; its scale worked into its mesh, so it comes in at scale 1) with "
         "`giant_id` (its entity) and, for a block, `giant_block` among its custom properties; a model's faces keep their own colours (a material a colour); blocks and cubes wear a "
         "1 m grid (metres from their low corner). What goes: `ids`, else every shown block, cube entity, made mesh "
         "(@box, @wedge: grey-box pieces), model (make_model) and kit of such pieces (a building from a grey-box set); with `blocks_only` "
         "only blocks. Files of meshes are art already and stay out (`skipped`). Everything is measured from `origin` "
         "(world metres; default the middle of what goes, at its bottom, on whole metres), written with each thing's "
         "id beside the file (<file stem>.giant.json), which Blender's Giant Blockout add-on reads so pieces made "
         "there come back to their places (import_blockout_pieces). Returns the files, the origin, how many went and "
         "what was skipped.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "file": {"type": "string", "minLength": 5, "maxLength": 1024},
             "ids": {"type": "array", "minItems": 1, "maxItems": 100000, "items": {"type": "integer", "minimum": 1, "maximum": 9007199254740991}},
             "blocks_only": {"type": "boolean"},
             "background": {"type": "boolean"},
             "origin": {"type": "array", "minItems": 3, "maxItems": 3, "items": {"type": "number", "minimum": -1e8, "maximum": 1e8}}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             const std::string file_text = args.value("file", std::string("exports/blockout.glb"));
             const fs::path file = path_from_utf8(file_text);
             if (lower(path_to_utf8(file.extension())) != ".glb") return CommandResult::failure("file: a .glb");
             const bool blocks_only = args.value("blocks_only", false);
             std::vector<const Entity*> picked;
             if (args.contains("ids")) {
                 for (const Json& id : args["ids"]) {
                     const Entity* e = state.scene.find(id.get<EntityId>());
                     if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id.get<EntityId>()));
                     picked.push_back(e);
                 }
             } else {
                 for (const Entity& e : state.scene.entities()) {
                     if (e.visible && e.person == 0) picked.push_back(&e);
                 }
             }
             ExportAsk ask;
             ask.file = file;
             ask.blocks_only = blocks_only;
             ask.by_ids = args.contains("ids");
             if (args.contains("origin")) ask.origin = dvec_of(args["origin"]);
             // (Only what the picked things draw is copied: their kits and models.)
             // (Only what can go is copied, unless asked for by id (it is named as skipped then): no trees or lamps.)
             ask.scene.entities.reserve(picked.size());
             std::unordered_set<std::string> kits, models;
             for (const Entity* e : picked) {
                 const bool can = blocks_only ? block_of(*e).has_value()
                                              : e->shape == world::Shape::cube || e->shape == world::Shape::kit || e->shape == world::Shape::mesh;
                 if (!can && !ask.by_ids) continue;
                 ask.scene.entities.push_back(*e);
                 if (e->shape == world::Shape::kit && kits.insert(e->kit).second) {
                     if (const world::Kit* k = state.scene.find_kit(e->kit)) ask.scene.kits.push_back(*k);
                 }
                 if (const std::optional<std::string> name = e->shape == world::Shape::mesh ? model_name_of_path(e->mesh) : std::nullopt) models.insert(*name);
             }
             for (const world::Model& m : state.scene.models) {
                 if (models.contains(m.name)) ask.scene.models.push_back(m);
             }
             BackgroundExport& job = background_export();
             const std::lock_guard lock(job.mutex);
             // (One at a time, and none while one's answer is still to be told: two writing one file would mix it.)
             if (job.running.valid()) return CommandResult::failure("an export is being written already (" + job.file + ")");
             if (!args.value("background", false)) return run_export(ask);
             std::error_code ec;
             const std::string path = path_to_utf8(fs::absolute(file, ec));
             job.file = path;
             job.running = std::async(std::launch::async, [ask = std::move(ask)] {
                 try {
                     return run_export(ask);
                 } catch (const std::exception& error) {
                     return CommandResult::failure(std::string("could not export: ") + error.what());
                 }
             });
             return CommandResult::success({{"file", path}, {"writing", true}});
         }});

    add(registry,
        {"import_blockout_pieces",
         "Brings back the pieces modelled in Blender over an exported blockout: `file` is the giant_pieces.json the "
         "Giant Blockout add-on writes (Export Pieces to Giant), naming each piece's .glb (beside it), its place, turn "
         "and scale from the blockout's origin (in metres, Y up) and the block it was made over, if any (`replaces`, its "
         "entity's id, or a list of them). Each piece becomes a mesh entity with its file's own look at that place in the scene; a piece "
         "brought back before (an entity drawing the same file) is moved and its file read again instead. What it "
         "replaces: `blocks` hide (default: hidden and no longer solid, `body` none, kept to go back to), delete, or keep. One undo step. Returns the ids "
         "made, moved and replaced, and those hidden because their file is in the pieces file's `gone` (deleted in Blender: no longer solid either; brought back again they stand fixed. The blocks they stood for stay hidden).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["file"], "properties": {
             "file": {"type": "string", "minLength": 1, "maxLength": 1024},
             "blocks": {"type": "string", "enum": ["hide", "delete", "keep"]}}})"),
         false,
         [&state](const Json& args, CommandContext& context) {
             const fs::path manifest = path_from_utf8(args["file"].get<std::string>());
             std::ifstream in(manifest, std::ios::binary);
             if (!in) return CommandResult::failure("cannot read " + args["file"].get<std::string>());
             std::stringstream text;
             text << in.rdbuf();
             const Json read = Json::parse(text.str(), nullptr, false);
             if (read.is_discarded() || !read.is_object() || !read.contains("pieces") || !read["pieces"].is_array()) {
                 return CommandResult::failure("not a Giant Blockout pieces file (giant_pieces.json: \"pieces\" missing)");
             }
             const auto triple = [](const Json& j, usize n) {
                 if (!j.is_array() || j.size() != n) return false;
                 return std::all_of(j.begin(), j.end(), [](const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); });
             };
             if (!read.contains("origin") || !triple(read["origin"], 3)) return CommandResult::failure("the pieces file has no origin (export_blockout writes it)");
             if (state.meshes == nullptr) return CommandResult::failure("meshes cannot be imported in this editor");
             const DVec3 origin = dvec_of(read["origin"]);
             const std::string what = args.value("blocks", std::string("hide"));
             const Json& pieces = read["pieces"];
             // Files of pieces sent before and deleted in Blender since: the entities drawing them are hidden.
             std::vector<std::string> gone;
             if (read.contains("gone")) {
                 if (!read["gone"].is_array() || read["gone"].size() > 10000) return CommandResult::failure("gone: a list of at most 10,000 files");
                 for (const Json& g : read["gone"]) {
                     if (!g.is_string()) return CommandResult::failure("gone: file names");
                     gone.push_back(MeshLibrary::normalize(kept_path(manifest.parent_path() / path_from_utf8(g.get<std::string>()))));
                 }
             }
             if (pieces.empty() && gone.empty()) return CommandResult::failure("the pieces file names no pieces");
             if (pieces.size() > 10000) return CommandResult::failure("at most 10,000 pieces at once");
             // All checked and read first: nothing changes unless every piece is good.
             struct Piece {
                 std::string name, mesh;
                 world::Transform at;
                 std::vector<EntityId> replaces;
             };
             std::vector<Piece> list;
             for (usize i = 0; i < pieces.size(); ++i) {
                 const Json& p = pieces[i];
                 const std::string where = "pieces[" + std::to_string(i) + "]: ";
                 if (!p.is_object() || !p.contains("file") || !p["file"].is_string()) return CommandResult::failure(where + "no file");
                 Piece piece;
                 piece.name = p.value("name", std::string{});
                 const fs::path file = manifest.parent_path() / path_from_utf8(p["file"].get<std::string>());
                 piece.mesh = MeshLibrary::normalize(kept_path(file));
                 if (p.contains("position") && !triple(p["position"], 3)) return CommandResult::failure(where + "position: three numbers");
                 if (p.contains("rotation") && !triple(p["rotation"], 4)) return CommandResult::failure(where + "rotation: a quaternion x, y, z, w");
                 if (p.contains("scale") && !triple(p["scale"], 3)) return CommandResult::failure(where + "scale: three numbers");
                 const DVec3 rel = p.contains("position") ? dvec_of(p["position"]) : DVec3{};
                 piece.at.position = origin + rel;
                 if (p.contains("rotation")) {
                     const Json& q = p["rotation"];
                     piece.at.rotation = normalize(Quat{q[0].get<float>(), q[1].get<float>(), q[2].get<float>(), q[3].get<float>()});
                 }
                 if (p.contains("scale")) piece.at.scale = vec_of(p["scale"]);
                 if (p.contains("replaces")) {
                     // (One id, or a list: one modelled wall over three blocks.)
                     const Json& r = p["replaces"];
                     const Json list_of = r.is_array() ? r : Json::array({r});
                     if (list_of.size() > 10000) return CommandResult::failure(where + "replaces: at most 10,000 ids");
                     for (const Json& id : list_of) {
                         if (!id.is_number_unsigned() || id.get<EntityId>() == 0) return CommandResult::failure(where + "replaces: entity ids");
                         piece.replaces.push_back(id.get<EntityId>());
                     }
                 }
                 if (piece.name.empty()) piece.name = path_to_utf8(path_from_utf8(piece.mesh).stem());
                 const MeshLibrary::Loaded loaded = state.meshes->reload(piece.mesh);
                 if (loaded.mesh == nullptr) return CommandResult::failure(where + loaded.error);
                 list.push_back(std::move(piece));
             }
             auto before = std::make_shared<std::vector<Entity>>();     // entities changed, as they were
             auto after = std::make_shared<std::vector<Entity>>();      // and as they are now
             auto made = std::make_shared<std::vector<Entity>>();       // entities added
             auto deleted = std::make_shared<std::vector<world::Scene::Removed>>();
             Json made_ids = Json::array(), moved_ids = Json::array(), replaced_ids = Json::array();
             std::vector<EntityId> to_delete;
             const auto change = [&](const Entity& was, const Entity& now) {
                 before->push_back(was);
                 after->push_back(now);
                 *state.scene.modify(now.id) = now;
             };
             std::vector<EntityId> taken; // entities this import has placed already (linked copies share a file)
             for (const Piece& piece : list) {
                 // The same file brought back before: moved, its look as the file has it now. Several pieces of one
                 // file (linked copies) each take their own: one of that name first, else any not taken yet.
                 const Entity* again = nullptr;
                 for (const Entity& e : state.scene.entities()) {
                     if (e.shape != world::Shape::mesh || e.mesh != piece.mesh) continue;
                     if (std::find(taken.begin(), taken.end(), e.id) != taken.end()) continue;
                     if (again == nullptr || (e.name == piece.name && again->name != piece.name)) again = &e;
                 }
                 const MeshLibrary::Mesh* mesh = state.meshes->find_normalized(piece.mesh);
                 EntityId placed = 0;
                 if (again != nullptr) {
                     Entity now = *again;
                     now.transform = piece.at;
                     if (!now.visible && now.body == world::BodyKind::none) now.body = world::BodyKind::fixed; // (gone before)
                     now.visible = true;
                     if (mesh != nullptr) take_file_look(*mesh, now.material, Json::object());
                     moved_ids.push_back(now.id);
                     placed = now.id;
                     change(*again, now);
                 } else {
                     Entity e;
                     e.name = piece.name;
                     e.shape = world::Shape::mesh;
                     e.mesh = piece.mesh;
                     e.transform = piece.at;
                     if (mesh != nullptr) take_file_look(*mesh, e.material, Json::object());
                     const EntityId id = state.scene.add(e);
                     if (id == 0) break;
                     made->push_back(*state.scene.find(id));
                     made_ids.push_back(id);
                     placed = id;
                 }
                 taken.push_back(placed);
                 if (what == "keep") continue;
                 // What it was modelled over (blocks, cubes, grey-box pieces, models: whatever the export sent).
                 for (const EntityId r : piece.replaces) {
                     const Entity* old = state.scene.find(r);
                     if (old == nullptr || r == placed || std::find(taken.begin(), taken.end(), r) != taken.end()) continue;
                     if (std::find(replaced_ids.begin(), replaced_ids.end(), Json(r)) == replaced_ids.end()) replaced_ids.push_back(r);
                     if (what == "delete") {
                         if (std::find(to_delete.begin(), to_delete.end(), r) == to_delete.end()) to_delete.push_back(r);
                     } else if (old->visible || old->body != world::BodyKind::none) {
                         change(*old, out_of_the_way(*old));
                     }
                 }
             }
             Json gone_ids = Json::array();
             for (const std::string& file : gone) {
                 for (const Entity& e : state.scene.entities()) {
                     if (e.shape != world::Shape::mesh || e.mesh != file || (!e.visible && e.body == world::BodyKind::none)) continue;
                     if (std::find(taken.begin(), taken.end(), e.id) != taken.end()) continue;
                     gone_ids.push_back(e.id);
                     change(e, out_of_the_way(e));
                 }
             }
             if (!to_delete.empty()) *deleted = state.scene.remove_many(to_delete);
             if (state.scene.find(state.selected) == nullptr) state.selected = 0;
             context.record(scene_change(
                 state,
                 [&state, before, made, deleted] {
                     std::vector<EntityId> ids;
                     for (const Entity& e : *made) ids.push_back(e.id);
                     state.scene.remove_many(ids);
                     std::vector<world::Scene::Removed> back;
                     for (const auto& r : *deleted) {
                         if (state.scene.find(r.entity.id) == nullptr) back.push_back(r);
                     }
                     state.scene.restore_many(std::move(back));
                     for (auto it = before->rbegin(); it != before->rend(); ++it) {
                         if (Entity* e = state.scene.modify(it->id)) *e = *it;
                     }
                     if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                 },
                 [&state, after, made, deleted] {
                     for (const Entity& e : *after) {
                         if (Entity* t = state.scene.modify(e.id)) *t = e;
                     }
                     for (const Entity& e : *made) {
                         if (state.scene.find(e.id) == nullptr) state.scene.add(e);
                     }
                     std::vector<EntityId> ids;
                     for (const auto& r : *deleted) ids.push_back(r.entity.id);
                     state.scene.remove_many(ids);
                     if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                 }));
             return CommandResult::success({{"made", std::move(made_ids)}, {"moved", std::move(moved_ids)}, {"replaced", std::move(replaced_ids)}, {"gone", std::move(gone_ids)}});
         }});
}

} // namespace giant::editor
