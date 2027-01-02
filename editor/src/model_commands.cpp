// The modeling commands (model_mesh.h): make_model, edit_model, get_model, set_model. A model is kept in the
// scene (Scene::models) under its entity's model name; the entity draws it as "@model/<name>/<version>".
#include "model_mesh.h"

#include "blockout.h"
#include "editor_commands.h"
#include "mesh_library.h"
#include "play_state.h"
#include "roof_shape.h"

#include "giant/core/assert.h"
#include "giant/core/text.h"
#include "giant/geometry/fbx.h"
#include "giant/geometry/mesh.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <unordered_set>

namespace giant::editor {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Entity;
using world::EntityId;
using world::Model;

namespace {

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "model command could not be registered");
}

Vec3 vec_of(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

const Model* find_model(const world::Scene& scene, std::string_view name) {
    const auto it = std::find_if(scene.models.begin(), scene.models.end(), [&](const Model& m) { return m.name == name; });
    return it == scene.models.end() ? nullptr : &*it;
}

// The model an entity draws (none: it draws none, or one the scene does not have).
const Model* model_of(const world::Scene& scene, const Entity& e) {
    if (e.shape != world::Shape::mesh) return nullptr;
    const std::optional<std::string> name = model_name_of_path(e.mesh);
    return name ? find_model(scene, *name) : nullptr;
}

bool good_name(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' || c == ' ';
    });
}

std::string fresh_name(const world::Scene& scene, const Entity& e) {
    std::string base = "model_" + std::to_string(e.id);
    std::string name = base;
    for (u32 n = 2; find_model(scene, name) != nullptr; ++n) name = base + "_" + std::to_string(n);
    return name;
}

// Whether anything else draws the model this entity does: a copy of it, a kit's piece, a prefab's part.
bool shared_model(const world::Scene& scene, const Entity& e) {
    const std::optional<std::string> name = e.shape == world::Shape::mesh ? model_name_of_path(e.mesh) : std::nullopt;
    if (!name || find_model(scene, *name) == nullptr) return false;
    const std::string path = std::string(k_model_prefix) + *name + "/";
    const auto draws = [&](const auto& other) { return other.mesh.starts_with(path); };
    return std::any_of(scene.entities().begin(), scene.entities().end(), [&](const Entity& other) { return other.id != e.id && draws(other); }) ||
           std::any_of(scene.kits.begin(), scene.kits.end(), [&](const world::Kit& k) { return std::any_of(k.pieces.begin(), k.pieces.end(), draws); }) ||
           std::any_of(scene.prefabs.begin(), scene.prefabs.end(), [&](const world::Prefab& p) { return std::any_of(p.parts.begin(), p.parts.end(), draws); });
}

// The entity drawing `model`: its mesh the model's version, a part a colour (the blockout grid on each).
void dress(Entity& e, const Model& model) {
    e.shape = world::Shape::mesh;
    e.mesh = model_path(model);
    e.parts.clear();
    for (usize i = 0; i < model.colours.size(); ++i) e.parts.push_back({model_part_name(i), block_material(model.colours[i])});
    e.material = block_material(model.colours.front());
}

Json model_json(const Entity& e, const Model& m, bool full) {
    Json j = {{"id", e.id}, {"name", e.name}, {"model", m.name}, {"mesh", e.mesh}, {"points", m.points.size()}, {"faces", m.faces.size()},
              {"edges", model_edges(m).size()}};
    Json colours = Json::array();
    for (const Vec3& c : m.colours) colours.push_back(vec(c));
    j["colours"] = std::move(colours);
    if (full) {
        Json points = Json::array(), faces = Json::array(), face_colours = Json::array();
        for (const Vec3& p : m.points) points.push_back(vec(p));
        for (const world::ModelFace& f : m.faces) {
            faces.push_back(f.corners);
            face_colours.push_back(f.colour);
        }
        j["point_list"] = std::move(points);
        j["face_list"] = std::move(faces);
        j["face_colours"] = std::move(face_colours);
    }
    return j;
}

// Puts `model` in the scene (in the place of the one of its name, else last) and dresses the entity in it, as
// one undo step with what was there before.
// `base`: the entity to dress (`before` with its scale taken into the model, say).
CommandResult apply(EditorState& state, CommandContext& context, const Entity& before_ref, const Entity& base, const Model& model) {
    // (Copies: the arguments may be the scene's own entity, changed below.)
    const Entity before = before_ref;
    if (std::string bad = world::model_problem(model); !bad.empty()) return CommandResult::failure(bad);
    const Model* had_ptr = find_model(state.scene, model.name);
    if (had_ptr == nullptr && state.scene.models.size() >= world::k_max_models) {
        return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_models) + " models");
    }
    const std::optional<Model> had = had_ptr != nullptr ? std::optional<Model>(*had_ptr) : std::nullopt;
    Entity after = Entity(base);
    dress(after, model);
    const auto put = [&state](const std::optional<Model>& value, const std::string& name) {
        auto& list = state.scene.models;
        const auto it = std::find_if(list.begin(), list.end(), [&](const Model& m) { return m.name == name; });
        if (!value) {
            if (it != list.end()) list.erase(it);
        } else if (it != list.end()) {
            *it = *value;
        } else {
            list.push_back(*value);
        }
    };
    put(model, model.name);
    if (state.meshes != nullptr) {
        const MeshLibrary::Loaded loaded = state.meshes->load_made(after.mesh);
        if (loaded.mesh == nullptr) {
            put(had, model.name);
            return CommandResult::failure(loaded.error);
        }
    }
    *state.scene.modify(before.id) = after;
    const auto leave = [&state](const std::string& was, const std::string& now) {
        if (state.meshes != nullptr && was != now) state.meshes->superseded(was, state.scene);
    };
    leave(before.mesh, after.mesh);
    const auto set = [&state, put, leave](const Entity& e, const std::optional<Model>& m, const std::string& name) {
        put(m, name);
        if (state.meshes != nullptr && e.shape == world::Shape::mesh) (void)state.meshes->load_made(e.mesh);
        if (Entity* target = state.scene.modify(e.id)) {
            const std::string was = target->mesh;
            *target = e;
            leave(was, e.mesh);
        }
    };
    const std::string name = model.name;
    context.record(scene_change(
        state, [set, before, had, name] { set(before, had, name); }, [set, after, model, name] { set(after, model, name); }));
    return CommandResult::success(model_json(after, model, false));
}

std::vector<u32> u32_list(const Json& args, const char* key) {
    std::vector<u32> out;
    if (args.contains(key)) {
        for (const Json& v : args[key]) out.push_back(v.get<u32>());
    }
    return out;
}

std::vector<ModelEdge> edge_list(const Json& args) {
    std::vector<ModelEdge> out;
    if (args.contains("edges")) {
        for (const Json& e : args["edges"]) out.push_back({e[0].get<u32>(), e[1].get<u32>()});
    }
    return out;
}

// A model of what an entity draws now: a block, a cube or a made box, in its own metres with its scale taken in.
std::optional<Model> model_for(const EditorState& state, const Entity& e, const std::string& name, std::string& why) {
    geometry::TriangleMesh mesh;
    const Vec3 s = e.transform.scale;
    const bool mirrored = s.x * s.y * s.z < 0.0f; // (its faces then run the other way round)
    if (e.shape == world::Shape::cube) {
        mesh = geometry::make_cube();
    } else if (e.shape == world::Shape::mesh) {
        if (const Model* m = model_of(state.scene, e)) {
            Model copy = *m;
            copy.name = name;
            for (Vec3& p : copy.points) p = {p.x * e.transform.scale.x, p.y * e.transform.scale.y, p.z * e.transform.scale.z};
            if (mirrored) {
                for (world::ModelFace& f : copy.faces) std::reverse(f.corners.begin(), f.corners.end());
            }
            return copy;
        }
        std::optional<geometry::ImportResult> made = MeshLibrary::made_import(e.mesh);
        if (!made && !e.mesh.starts_with("@") && e.mesh.find('|') == std::string::npos) {
            // (A mesh file: read again, its triangles.)
            const std::filesystem::path file = path_from_utf8(e.mesh);
            geometry::ImportResult read = geometry::is_fbx_path(file) ? geometry::import_fbx_file(file) : geometry::import_gltf_file(file);
            if (read.ok() && !read.skinned) made = std::move(read);
        }
        if (!made) {
            why = e.name + ": its mesh cannot be made into a model (blocks, cubes, boxes and loaded meshes can)";
            return std::nullopt;
        }
        if (made->mesh.indices.size() / 3 > 200000) {
            why = e.name + ": too many triangles to edit (" + std::to_string(made->mesh.indices.size() / 3) + "; at most 200,000)";
            return std::nullopt;
        }
        mesh = std::move(made->mesh);
    } else {
        why = e.name + " is not a block, cube or mesh";
        return std::nullopt;
    }
    for (geometry::Vertex& v : mesh.vertices) {
        v.position = Vec3{v.position.x * e.transform.scale.x, v.position.y * e.transform.scale.y, v.position.z * e.transform.scale.z};
    }
    if (mirrored) {
        for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) std::swap(mesh.indices[t + 1], mesh.indices[t + 2]);
    }
    Model m = model_from_mesh(name, mesh, e.material.base_color, e.shape == world::Shape::mesh && is_block_path(e.mesh));
    Vec3& c = m.colours[0];
    c = {std::clamp(c.x, 0.0f, 1.0f), std::clamp(c.y, 0.0f, 1.0f), std::clamp(c.z, 0.0f, 1.0f)};
    return m;
}

// make_model: the entity's model (made from what it draws, if it has none or is scaled).
CommandResult make_model_now(EditorState& state, CommandContext& context, EntityId id, const std::optional<std::string>& asked) {
    const Entity* e = state.scene.find(id);
    if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
    const Model* own = model_of(state.scene, *e);
    // Drawn by another entity too (a copy of this one): this one gets a model of its own, so editing it leaves the
    // other's version (its mesh names it) as it is.
    const bool shared = shared_model(state.scene, *e);
    if (own != nullptr && !shared && e->transform.scale == Vec3{1.0f, 1.0f, 1.0f}) return CommandResult::success(model_json(*e, *own, false));
    const std::string name = asked ? *asked : own != nullptr && !shared ? own->name : fresh_name(state.scene, *e);
    if (!good_name(name)) return CommandResult::failure("a model's name is letters, digits, space, _ and - (at most 64)");
    if (const Model* other = find_model(state.scene, name); other != nullptr && (own != other || shared)) {
        return CommandResult::failure("there is a model named \"" + name + "\" already");
    }
    std::string why;
    const std::optional<Model> m = model_for(state, *e, name, why);
    if (!m) return CommandResult::failure(why);
    // (The scale is in the points now; the entity's bodies follow its exact shape.)
    Entity scaled = *e;
    scaled.transform.scale = {1.0f, 1.0f, 1.0f};
    scaled.collision = world::Collision::exact;
    return apply(state, context, *e, scaled, *m);
}

const Json k_id = {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}};
const Json k_index_list = {{"type", "array"}, {"maxItems", 262144}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}}};
const Json k_vec3 = {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -100000}, {"maximum", 100000}}}};
const Json k_colour = {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}}};
const Json k_edge = {{"type", "array"}, {"minItems", 2}, {"maxItems", 2}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}}};

} // namespace

void models_as_now(world::Scene& scene) {
    if (scene.models.empty()) return;
    const auto now = [&](const std::string& mesh) -> const Model* {
        const std::optional<std::string> name = model_name_of_path(mesh);
        const Model* m = name ? find_model(scene, *name) : nullptr;
        return m != nullptr && model_path(*m) != mesh ? m : nullptr;
    };
    std::vector<EntityId> ids;
    for (const Entity& e : scene.entities()) {
        if (e.shape == world::Shape::mesh && now(e.mesh) != nullptr) ids.push_back(e.id);
    }
    for (const EntityId id : ids) {
        if (Entity* e = scene.modify(id)) dress(*e, *now(e->mesh));
    }
    for (world::Prefab& p : scene.prefabs) {
        for (Entity& e : p.parts) {
            if (const Model* m = e.shape == world::Shape::mesh ? now(e.mesh) : nullptr) dress(e, *m);
        }
    }
}

void follow_made_meshes(EditorState& state) {
    if (state.meshes == nullptr) return;
    std::vector<EntityId> stale;
    // (A roof's bent pieces and tiles: all a kit is drawn and breaks with. One of a file's is read in the background.)
    std::unordered_set<std::string_view> kits;
    std::vector<std::string> at_once;
    const auto look = [&](const Entity& e) {
        if (e.shape == world::Shape::kit && made_for_a_roof(e.kit) && kits.insert(e.kit).second) {
            const world::Kit* kit = state.scene.find_kit(e.kit);
            if (kit == nullptr) return;
            for (const world::KitPiece& p : kit->pieces) {
                if (p.shape != world::Shape::mesh || !MeshLibrary::comes_and_goes(p.mesh) || state.meshes->find_normalized(p.mesh) != nullptr) continue;
                if (p.mesh.starts_with('@')) {
                    at_once.push_back(p.mesh);
                } else if (!state.meshes->load_later(p.mesh).done) {
                    state.made_meshes_coming.push_back(p.mesh);
                }
            }
            return;
        }
        if (e.shape != world::Shape::mesh || !e.mesh.starts_with('@')) return;
        if (const Model* m = model_of(state.scene, e); m != nullptr && model_path(*m) != e.mesh) {
            stale.push_back(e.id);
        } else if ((is_block_path(e.mesh) || is_model_path(e.mesh)) && state.meshes->find_normalized(e.mesh) == nullptr) {
            // (All on the spot, a few hundredths of a millisecond each: in play nothing is handed over that is made
            // in the background, and a part of the world brings a few a frame.)
            (void)state.meshes->load_made(e.mesh);
        }
    };
    const world::SceneChanges& changed = state.scene.untaken_changes();
    if (changed.all) {
        for (const Entity& e : state.scene.entities()) look(e);
    } else {
        for (const EntityId id : changed.ids) {
            if (const Entity* e = state.scene.find(id)) look(*e);
        }
    }
    if (!at_once.empty()) state.meshes->load_made_all(at_once, edit_jobs(state));
    // (In play nothing read in the background is handed over: what is still on its way is waited for, once.)
    if (!state.made_meshes_coming.empty()) {
        const bool playing = state.play != nullptr && state.play->playing();
        std::erase_if(state.made_meshes_coming, [&](const std::string& mesh) {
            if (playing && state.meshes->is_loading(mesh)) (void)state.meshes->load_made(mesh);
            return !state.meshes->is_loading(mesh);
        });
    }
    // (A copy from a part of the world that was not loaded when its model was edited: as the model is now.)
    for (const EntityId id : stale) {
        Entity* e = state.scene.modify(id);
        const Model* m = e != nullptr ? model_of(state.scene, *e) : nullptr;
        if (m == nullptr) continue;
        dress(*e, *m);
        (void)state.meshes->load_made(e->mesh);
    }
}

void register_model_commands(ai::CommandRegistry& registry, EditorState& state) {
    if (state.meshes != nullptr) {
        state.meshes->set_model_source([&state](std::string_view path) -> std::optional<geometry::ImportResult> {
            const std::optional<std::string> name = model_name_of_path(path);
            const Model* m = name ? find_model(state.scene, *name) : nullptr;
            if (m == nullptr || model_path(*m) != path) return std::nullopt; // (follow_made_meshes has who names another version)
            return model_import(*m);
        });
    }

    add(registry,
        {"make_model",
         "Makes a block, cube or mesh entity an editable model (the blockout tool's modeling mode, Tab): its faces, edges "
         "and points kept in the scene and changed by edit_model. Triangles in one plane become one face (a box has 6), "
         "all of the entity's colour; its scale is taken into the points (scale 1 after). `name`: the model's (letters, "
         "digits, space, _ and -; default model_<id>). Already a model: returned as it is. Undoable. Returns the model.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties", {{"id", k_id}, {"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 64}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             return make_model_now(state, context, args["id"].get<EntityId>(),
                                   args.contains("name") ? std::optional<std::string>(args["name"].get<std::string>()) : std::nullopt);
         }});

    Json edit_properties = {
        {"id", k_id},
        {"op",
         {{"type", "string"},
          {"enum",
           {"move", "transform", "extrude", "inset", "bevel", "loop_cut", "cut", "knife", "delete", "flip", "weld", "weld_close", "bridge",
            "duplicate", "mirror", "colour", "colour_all"}}}},
        {"faces", k_index_list},
        {"edges", {{"type", "array"}, {"maxItems", 262144}, {"items", k_edge}}},
        {"points", k_index_list},
        {"by", {{"type", "number"}, {"minimum", -10000}, {"maximum", 10000}}},
        {"at", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
        {"cuts", {{"type", "integer"}, {"minimum", 1}, {"maximum", 64}}},
        {"offset", k_vec3},
        {"centre", k_vec3},
        {"rotation",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"pitch", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}},
            {"yaw", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}},
            {"roll", {{"type", "number"}, {"minimum", -360}, {"maximum", 360}}}}}}},
        {"scale", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1000}, {"maximum", 1000}}}}},
        {"colour", k_colour},
        {"axis", {{"type", "string"}, {"enum", {"x", "y", "z"}}}},
        {"face", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}},
        {"a", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}},
        {"b", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0}}},
        {"edge_a", k_edge},
        {"at_a", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
        {"edge_b", k_edge},
        {"at_b", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
        {"distance", {{"type", "number"}, {"minimum", 0}, {"maximum", 100}}},
    };
    add(registry,
        {"edit_model",
         "Edits a model (make_model; a block or cube is made one first) as Unreal's modeling tools and Blender's edit mode "
         "do. Faces, points and edges are numbered as get_model lists them (an edge: its two points). `op`:\n"
         "- move: the points of `faces`, `edges` and `points` moved by `offset` (metres, the entity's own axes).\n"
         "- transform: those points turned by `rotation` and scaled by `scale` about `centre`, then moved by `offset`.\n"
         "- extrude: `faces` pulled out `by` metres (in: less than 0) as one region, walls round its border.\n"
         "- inset: each of `faces` gets a smaller face `by` metres in from its edges.\n"
         "- bevel: each of `faces` chamfered: inset and raised `by` metres.\n"
         "- loop_cut: a cut round the ring of quads across `edges[0]`, `at` (0 to 1, default 0.5) along it from its first "
         "point; `cuts` > 1: that many, evenly.\n"
         "- cut: `face` cut in two between its corners `a` and `b`.\n"
         "- knife: `face` cut from a point `at_a` along `edge_a` to one `at_b` along `edge_b` (its edges).\n"
         "- delete: `faces` taken out (the model may be left open).\n"
         "- flip: `faces` turned to face the other way.\n"
         "- weld: the points of `faces`, `edges` and `points` joined into one at their middle.\n"
         "- weld_close: points closer than `distance` joined (those named, else all).\n"
         "- bridge: the two `faces` (as many corners each) taken out and joined by a tube.\n"
         "- duplicate: a copy of `faces` moved by `offset`.\n"
         "- mirror: the whole model mirrored across its own `axis` plane and joined there.\n"
         "- colour: `faces` take `colour` (linear 0 to 1; a model has at most 32 colours). colour_all: every face.\n"
         "Undoable (a drag: one merge group, one step). Returns the model and `picked`: the faces the edit leaves picked.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"id", "op"}}, {"properties", edit_properties}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             if (model_of(state.scene, *e) == nullptr || e->transform.scale != Vec3{1.0f, 1.0f, 1.0f} || shared_model(state.scene, *e)) {
                 const CommandResult made = make_model_now(state, context, id, std::nullopt);
                 if (!made.ok) return made;
                 e = state.scene.find(id);
             }
             const Model* had = model_of(state.scene, *e);
             if (had == nullptr) return CommandResult::failure(e->name + " is not a model");
             Model m = *had;
             const std::string op = args["op"].get<std::string>();
             const std::vector<u32> faces = u32_list(args, "faces");
             const std::vector<u32> points = u32_list(args, "points");
             const std::vector<ModelEdge> edges = edge_list(args);
             const float by = args.value("by", 0.0f);
             const Vec3 offset = args.contains("offset") ? vec_of(args["offset"]) : Vec3{};
             std::vector<u32> picked;
             std::string why;
             const auto need = [&](const char* key) {
                 if (!args.contains(key)) why = op + " needs `" + key + "`";
                 return why.empty();
             };
             if (op == "move" || op == "transform") {
                 const std::vector<u32> moved = points_of(m, faces, edges, points);
                 if (moved.empty()) why = op + " needs faces, edges or points";
                 else if (op == "move") why = move_points(m, moved, offset);
                 else {
                     Quat turn{};
                     if (args.contains("rotation")) {
                         const Json& r = args["rotation"];
                         turn = normalize(quat_from_euler({r.value("pitch", 0.0f), r.value("yaw", 0.0f), r.value("roll", 0.0f)}));
                     }
                     const Vec3 scale = args.contains("scale") ? vec_of(args["scale"]) : Vec3{1, 1, 1};
                     const Vec3 centre = args.contains("centre") ? vec_of(args["centre"]) : Vec3{};
                     why = transform_points(m, moved, centre, turn, scale, offset);
                 }
                 picked = faces;
             } else if (op == "extrude") {
                 if (need("by")) why = extrude_faces(m, faces, by, &picked);
             } else if (op == "inset") {
                 if (need("by")) why = inset_faces(m, faces, by, &picked);
             } else if (op == "bevel") {
                 if (need("by")) why = bevel_faces(m, faces, by, &picked);
             } else if (op == "loop_cut") {
                 if (edges.empty()) why = "loop_cut needs `edges` (the edge to cut across)";
                 else why = loop_cut(m, edges.front(), args.value("at", 0.5f), args.value("cuts", 1u));
             } else if (op == "cut") {
                 if (need("face") && need("a") && need("b")) why = cut_face(m, args["face"].get<u32>(), args["a"].get<u32>(), args["b"].get<u32>());
             } else if (op == "knife") {
                 if (need("face") && need("edge_a") && need("edge_b")) {
                     why = knife_face(m, args["face"].get<u32>(), {args["edge_a"][0].get<u32>(), args["edge_a"][1].get<u32>()}, args.value("at_a", 0.5f),
                                      {args["edge_b"][0].get<u32>(), args["edge_b"][1].get<u32>()}, args.value("at_b", 0.5f));
                 }
             } else if (op == "delete") {
                 why = delete_faces(m, faces);
             } else if (op == "flip") {
                 why = flip_faces(m, faces);
                 picked = faces;
             } else if (op == "weld") {
                 why = weld_points(m, points_of(m, faces, edges, points));
             } else if (op == "weld_close") {
                 if (need("distance")) why = weld_close(m, args["distance"].get<float>(), points);
             } else if (op == "bridge") {
                 if (faces.size() != 2) why = "bridge needs two `faces`";
                 else why = bridge_faces(m, faces[0], faces[1]);
             } else if (op == "duplicate") {
                 why = duplicate_faces(m, faces, offset, &picked);
             } else if (op == "mirror") {
                 if (need("axis")) {
                     const std::string axis = args["axis"].get<std::string>();
                     why = mirror_model(m, axis == "x" ? 0 : axis == "y" ? 1 : 2);
                 }
             } else if (op == "colour") {
                 if (need("colour")) why = colour_faces(m, faces, vec_of(args["colour"]));
                 picked = faces;
             } else if (op == "colour_all") {
                 if (need("colour")) colour_all(m, vec_of(args["colour"]));
             }
             if (!why.empty()) return CommandResult::failure(why);
             if (m == *had && e->mesh == model_path(m)) {
                 Json same = model_json(*e, m, false);
                 same["picked"] = picked;
                 return CommandResult::success(std::move(same));
             }
             CommandResult r = apply(state, context, *e, *e, m);
             if (r.ok) r.value["picked"] = picked;
             return r;
         }});

    add(registry,
        {"get_model",
         "A model's points (metres, the entity's own space), faces (each its points, counter-clockwise from outside), "
         "each face's colour (in `colours`, linear) and counts. The numbers edit_model takes.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"id"}}, {"properties", {{"id", k_id}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Model* m = model_of(state.scene, *e);
             if (m == nullptr) return CommandResult::failure(e->name + " is not a model (make_model)");
             return CommandResult::success(model_json(*e, *m, true));
         }});

    add(registry,
        {"set_model",
         "Gives an entity a whole model at once: `points` (metres, its own space), `faces` (each three or more points, "
         "counter-clockwise from outside), `colours` (linear, at most 32; default its colour) and `face_colours` (one a "
         "face). For models made elsewhere (the AI, a script). Undoable. Returns the model.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id", "points", "faces"}},
              {"properties",
               {{"id", k_id},
                {"points", {{"type", "array"}, {"maxItems", 262144}, {"items", k_vec3}}},
                {"faces", {{"type", "array"}, {"maxItems", 262144}, {"items", k_index_list}}},
                {"colours", {{"type", "array"}, {"minItems", 1}, {"maxItems", 32}, {"items", k_colour}}},
                {"face_colours", {{"type", "array"}, {"maxItems", 262144}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 31}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find(id);
             if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
             const Model* had = model_of(state.scene, *e);
             Model m;
             m.name = had != nullptr && !shared_model(state.scene, *e) ? had->name : fresh_name(state.scene, *e);
             for (const Json& p : args["points"]) m.points.push_back(vec_of(p));
             for (const Json& f : args["faces"]) {
                 world::ModelFace face;
                 for (const Json& c : f) face.corners.push_back(c.get<u32>());
                 m.faces.push_back(std::move(face));
             }
             m.colours = {e->material.base_color};
             if (args.contains("colours")) {
                 m.colours.clear();
                 for (const Json& c : args["colours"]) m.colours.push_back(vec_of(c));
             }
             if (args.contains("face_colours")) {
                 if (args["face_colours"].size() != m.faces.size()) return CommandResult::failure("face_colours: one a face");
                 for (usize i = 0; i < m.faces.size(); ++i) m.faces[i].colour = args["face_colours"][i].get<u8>();
             }
             Entity base = *e;
             base.transform.scale = {1.0f, 1.0f, 1.0f};
             return apply(state, context, *e, base, m);
         }});
}

} // namespace giant::editor
