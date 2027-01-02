// Scene, lighting and camera commands: how people (through the panels) and
// the AI (over MCP) build and light a scene. Every scene change is undoable;
// the camera is view state and is not.
#include "building_commands.h"
#include "living_building.h"
#include "editor_commands.h"
#include "grime_card.h"
#include "material_maps.h"
#include "mesh_keeper.h"
#include "mesh_library.h"
#include "model_mesh.h"
#include "scatter_by_kind.h"
#include "texture_library.h"
#include "physics_state.h"
#include "play_state.h"
#include "far_ground.h"
#include "game_saves.h"
#include "world_streaming.h"
#include "viewport_pick.h"

#include "giant/geometry/breakable.h"
#include "giant/geometry/fracture.h"
#include "giant/core/assert.h"
#include "giant/core/text.h"
#include "giant/world/prefab.h"
#include "giant/core/thread_time.h"

#include <array>
#include <algorithm>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <future>
#include <chrono>
#include <memory>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <tuple>
#include <unordered_map>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Entity;
using world::EntityId;

constexpr usize k_max_batch = 10'000;
constexpr float k_rope_tie_reach = 2.0f; // metres an end looks about it for what to be tied to
constexpr usize k_max_placing = 256;       // place_asset: things waiting for their files at once
constexpr u32 k_placed_a_frame = 16;       // ... and put in the scene in one frame
constexpr float k_placed_tree_sway = 0.1f; // a tree placed by place_asset, in the wind

// make_breakable's undo step, which the runs joining it (a scene done a few files a frame) add to.
struct MakeBreakableStep {
    u64 group = 0;
    std::vector<world::Kit> kits_before, kits_after;
    std::vector<std::tuple<EntityId, world::Shape, std::string>> before; // shape and kit
    std::vector<std::pair<EntityId, std::string>> after;                 // its kit
};

// set_entity's newest undo step: its merge group and the entity it redoes to.
struct SetEntityStep {
    u64 group = 0;
    Entity after;
};

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "scene command could not be registered");
}

Json vec3_json(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Json dvec3_json(const DVec3& v) { return Json::array({v.x, v.y, v.z}); }
Vec3 vec3_from(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
DVec3 dvec3_from(const Json& j) {
    return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()};
}

// "assets/big rock.glb" -> "big rock"
std::string utf8_stem(const std::string& path) {
    const usize slash = path.find_last_of('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const usize dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name.resize(dot);
    return name.empty() ? std::string("mesh") : name;
}

Json decal_json(const world::DecalSettings& d) {
    Json j{{"shape", world::to_string(d.shape)}, {"opacity", d.opacity}, {"softness", d.softness},
           {"seed", d.seed}, {"depth", d.depth}, {"reach", d.reach}};
    if (!d.height_map.empty()) j["height_map"] = d.height_map;
    if (d.shape == world::DecalShape::image) j["height_surface"] = d.height_surface;
    return j;
}

// A character's own shapes and jiggle (world::EntityCharacter), as set_entity takes them. (Built a
// level at a time: MSVC runs out of memory on deep nested lists, C1060.)
Json character_schema() {
    const auto own = [](double lo, double hi, const char* description) {
        Json j = Json::object();
        j["type"] = std::vector<std::string>{"number", "null"};
        j["minimum"] = lo;
        j["maximum"] = hi;
        j["description"] = description;
        return j;
    };
    Json shapes = Json::object();
    shapes["type"] = "object";
    shapes["maxProperties"] = world::k_max_entity_shapes;
    shapes["additionalProperties"] = own(-world::k_max_shape_weight, world::k_max_shape_weight, "Usually 0 to 1; null: its clips' again.");
    shapes["description"] = "Weights its morph targets (blend shapes: list_animations names them) keep, by name, over what its "
                            "clips give: a rounder face, fuller hips. set_morphs and a line being said go over them. Those left "
                            "out stay.";
    Json on = Json::object();
    on["type"] = std::vector<std::string>{"boolean", "null"};
    on["description"] = "Its soft parts jiggle; null: as set_jiggle.";
    Json out = Json::object();
    out["type"] = "object";
    out["additionalProperties"] = false;
    out["description"] = "A skinned mesh's own shapes and jiggle, saved with the scene. Null puts one back to the editor's.";
    out["properties"]["shapes"] = std::move(shapes);
    out["properties"]["clear_shapes"] = Json{{"type", "boolean"}, {"description", "Lets every shape go first."}};
    out["properties"]["jiggle"] = std::move(on);
    out["properties"]["jiggle_hz"] = own(0.5, 8, "Swings a second, a person-sized one's; null: as set_jiggle.");
    out["properties"]["jiggle_damping"] = own(0.05, 1, "1 does not bounce; null: as set_jiggle.");
    out["properties"]["jiggle_amount"] = own(0, 3, "Times how far they stray; null: as set_jiggle.");
    return out;
}

// The look an entity gives a part of its mesh (world::PartLook), as `parts` takes it.
Json part_look_json(const world::Material& m) {
    Json j = {{"base_color", vec3_json(m.base_color)},
              {"roughness", m.roughness},
              {"metallic", m.metallic},
              {"emissive", vec3_json(m.emissive)},
              {"two_sided", m.two_sided},
              {"casts_shadow", m.casts_shadow},
              {"glow_light", m.glow_light},
              {"glow_motion", world::to_string(m.glow_motion)},
              {"glow_dip", m.glow_dip},
              {"glow_speed", m.glow_speed},
              {"glow_at_night", m.glow_at_night},
              {"translucency", m.translucency},
              {"glass", m.glass},
              {"refraction", m.refraction},
              {"alpha_cutoff", m.alpha_cutoff},
              {"canopy", m.canopy}};
    if (m.season != world::SeasonTurn::automatic) j["season"] = world::to_string(m.season);
    if (m.through_color) j["through_color"] = vec3_json(*m.through_color);
    if (!m.maps.empty() || m.maps.normal_green_down) j["maps"] = maps_json(m.maps);
    if (m.skin) j["skin"] = skin_json(*m.skin);
    if (m.eye) j["eye"] = eye_json(*m.eye);
    if (m.hair_cards) j["hair_cards"] = hair_cards_json(*m.hair_cards);
    return j;
}

Json entity_json(const Entity& e) {
    const EulerDegrees r = euler_from_quat(e.transform.rotation);
    Json j = {{"id", e.id},
            {"name", e.name},
            {"shape", world::to_string(e.shape)},
            {"position", dvec3_json(e.transform.position)},
            {"rotation", {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}}},
            {"scale", vec3_json(e.transform.scale)},
            {"base_color", vec3_json(e.material.base_color)},
            {"roughness", e.material.roughness},
            {"metallic", e.material.metallic},
            {"emissive", vec3_json(e.material.emissive)},
            {"surface", world::to_string(e.material.surface)},
            {"sway", e.material.sway},
            {"flutter", e.material.flutter},
            {"two_sided", e.material.two_sided},
            {"casts_shadow", e.material.casts_shadow},
            {"glow_light", e.material.glow_light},
            {"glow_motion", world::to_string(e.material.glow_motion)},
            {"glow_dip", e.material.glow_dip},
            {"glow_speed", e.material.glow_speed},
            {"glow_at_night", e.material.glow_at_night},
            {"translucency", e.material.translucency},
            {"glass", e.material.glass},
            {"refraction", e.material.refraction},
            {"alpha_cutoff", e.material.alpha_cutoff},
            {"canopy", e.material.canopy},
            {"season", world::to_string(e.material.season)},
            {"visible", e.visible},
            {"body", world::to_string(e.body)}};
    if (e.shape == world::Shape::mesh || e.collision != world::Collision::automatic) j["collision"] = world::to_string(e.collision);
    if (e.material.through_color) j["through_color"] = vec3_json(*e.material.through_color);
    j["grime"] = grime_json(e.material.grime);
    if (e.mass != 0.0f) {
        j["mass"] = e.mass; // kept for a dynamic body (a fixed one keeps it for when it is made dynamic)
    }
    if (!e.mesh.empty()) {
        j["mesh"] = e.mesh;
    }
    if (!e.material.maps.empty() || e.material.maps.normal_green_down) {
        j["maps"] = maps_json(e.material.maps);
    }
    if (e.material.skin) {
        j["skin"] = skin_json(*e.material.skin);
    }
    if (e.material.eye) {
        j["eye"] = eye_json(*e.material.eye);
    }
    if (e.material.hair_cards) {
        j["hair_cards"] = hair_cards_json(*e.material.hair_cards);
    }
    if (!e.kit.empty()) {
        j["kit"] = e.kit;
    }
    if (!e.parts.empty()) {
        Json parts = Json::object(); // kept when the shape or file changes
        for (const world::PartLook& p : e.parts) parts[p.name] = part_look_json(p.material);
        j["parts"] = std::move(parts);
    }
    if (!(e.animation == world::EntityAnimation{})) {
        j["animation"] = {{"clip", e.animation.clip}, {"speed", e.animation.speed}, {"loop", e.animation.loop}}; // set_animation
        if (!e.animation.matched.empty()) j["animation"]["matched"] = e.animation.matched;
    }
    if (!(e.character == world::EntityCharacter{})) {
        Json& c = j["character"] = Json::object();
        for (const world::ShapeWeight& s : e.character.shapes) c["shapes"][s.name] = s.weight;
        if (e.character.jiggle) c["jiggle"] = *e.character.jiggle;
        if (e.character.jiggle_hz) c["jiggle_hz"] = *e.character.jiggle_hz;
        if (e.character.jiggle_damping) c["jiggle_damping"] = *e.character.jiggle_damping;
        if (e.character.jiggle_amount) c["jiggle_amount"] = *e.character.jiggle_amount;
    }
    if (e.person != 0) j["person"] = e.person; // it stands for this person (get_people): made by the editor, never saved
    const world::DecalSettings none;
    if (e.shape == world::Shape::decal || e.decal.shape != none.shape || e.decal.opacity != none.opacity ||
        e.decal.softness != none.softness || e.decal.seed != none.seed || e.decal.depth != none.depth ||
        e.decal.height_map != none.height_map || e.decal.height_surface != none.height_surface || e.decal.reach != none.reach) {
        j["decal"] = decal_json(e.decal); // kept when the shape changes, as mesh and kit are
    }
    if (e.shape == world::Shape::cloth || !(e.cloth == world::ClothSettings{})) {
        const world::ClothSettings& c = e.cloth; // kept when the shape changes, as the decal is
        j["cloth"] = {{"width", c.width},   {"height", c.height},       {"pin", world::to_string(c.pin)},
                      {"weight", c.weight}, {"stiffness", c.stiffness}};
    }
    if (e.shape == world::Shape::rope || !(e.rope == world::RopeSettings{})) {
        const world::RopeSettings& p = e.rope; // kept when the shape changes, as cloth is
        j["rope"] = {{"end", {p.end.x, p.end.y, p.end.z}}, {"hold_end", p.hold_end}, {"slack", p.slack},
                     {"thickness", p.thickness},           {"look", world::to_string(p.look)}, {"weight", p.weight}};
        for (const auto& [key, tie] : {std::pair{"tie_start", &p.tie_start}, std::pair{"tie_end", &p.tie_end}}) {
            if (!tie->tied()) continue;
            j["rope"][key] = {{"at", {tie->at.x, tie->at.y, tie->at.z}}};
            if (tie->to != 0) j["rope"][key]["to"] = tie->to;
            else j["rope"][key]["part"] = tie->part; // (of its own prefab instance)
        }
    }
    if (!(e.swing == world::SwingSettings{})) {
        const world::SwingSettings& w = e.swing;
        j["swing"] = {{"on", w.on},         {"length", w.length}, {"hinge", world::to_string(w.hinge)},
                      {"weight", w.weight}, {"limit", w.limit}};
    }
    if (!(e.lamp == world::Lamp{})) {
        const world::Lamp& l = e.lamp; // kept while off
        j["lamp"] = {{"on", l.on},
                     {"kind", world::to_string(l.kind)},
                     {"color", vec3_json(l.color)},
                     {"intensity", l.intensity},
                     {"range", l.range},
                     {"offset", vec3_json(l.offset)},
                     {"inner_degrees", l.inner_degrees},
                     {"outer_degrees", l.outer_degrees},
                     {"source_radius", l.source_radius},
                     {"width", l.width},
                     {"height", l.height},
                     {"shadows", l.shadows},
                     {"shadow_near", l.shadow_near},
                     {"at_night", l.at_night}};
    }
    if (!(e.mirror == world::Mirror{})) {
        const world::Mirror& m = e.mirror; // kept while off
        j["mirror"] = {{"on", m.on},
                       {"facing", world::to_string(m.facing)},
                       {"width", m.width},
                       {"height", m.height},
                       {"offset", vec3_json(m.offset)},
                       {"glass", m.glass}};
    }
    if (!(e.hair == world::Hair{})) {
        const world::Hair& h = e.hair; // kept while off
        j["hair"] = {{"on", h.on},
                     {"strands", h.strands},
                     {"guides", h.guides},
                     {"top", h.top},
                     {"joint", h.joint},
                     {"from_file", h.from_file},
                     {"file", h.file},
                     {"file_scale", h.file_scale},
                     {"file_axes", world::to_string(h.file_axes)},
                     {"length", h.length},
                     {"length_variation", h.length_variation},
                     {"droop", h.droop},
                     {"curl_radius", h.curl_radius},
                     {"curl_turns", h.curl_turns},
                     {"frizz", h.frizz},
                     {"clump", h.clump},
                     {"seed", h.seed},
                     {"melanin", h.melanin},
                     {"redness", h.redness},
                     {"tint", vec3_json(h.tint)},
                     {"roughness", h.roughness},
                     {"width", h.width},
                     {"tip_width", h.tip_width},
                     {"variation", h.variation},
                     {"moves", h.moves},
                     {"stiffness", h.stiffness},
                     {"damping", h.damping}};
    }
    if (!(e.effect == world::EntityEffect{})) {
        j["effect"] = {{"on", e.effect.on}, {"effect", e.effect.effect}, {"rate", e.effect.rate}}; // kept while off
    }
    if (!e.prefab.name.empty()) {
        j["prefab"] = {{"name", e.prefab.name}, {"part", e.prefab.part}, {"instance", e.prefab.instance}};
    }
    return j;
}

Json mesh_json(const MeshLibrary::Mesh& m) {
    Json j = {{"path", m.path},
              {"triangles", m.triangles},
              {"clusters", m.clusters},
              {"hair_curves", m.curves != nullptr ? m.curves->size() : usize{0}},
              {"levels", m.levels},
              {"coarsest_triangles", m.coarsest_triangles},
              {"import_seconds", m.import_seconds},
              {"uvs", m.has_uvs},
              {"materials", m.file_materials},
              {"warnings", m.warnings}};
    if (!m.character_creator.empty()) j["character_creator"] = m.character_creator;
    if (!m.assembly_parts.empty()) {
        // An assembly: `triangles` is its merged far mesh's; these are its parts'.
        j["assembly"] = {{"parts", m.assembly_parts.size()}, {"placements", m.assembly_placements},
                         {"stored_triangles", m.assembly_stored_triangles}, {"drawn_triangles", m.assembly_drawn_triangles}};
    }
    if (m.skinned != nullptr && m.skinned->wrinkles != nullptr) {
        // A face's expression wrinkles: the part they are on, and how many rules (crease families) came in.
        j["wrinkles"] = {{"part", m.skinned->wrinkles->part}, {"rules", m.skinned->wrinkles->rules.size()}};
    }
    if (!m.parts.empty()) {
        Json parts = Json::array();
        for (const MeshLibrary::Part& part : m.parts) {
            Json p = {{"name", part.name}, {"triangles", part.triangles}};
            if (part.material && part.material->hair_cards) p["hair_cards"] = true; // it came in as hair cards
            if (part.cut_out) p["cut_out"] = true; // cut out by its colour map's alpha, as the file says
            if (part.hidden) p["hidden"] = true;   // a clear shell: not drawn unless given a look
            if (part.material && part.material->glass) p["glass"] = true; // a clear shell named as glass
            if (part.material && part.material->skin) p["skin"] = true;   // a Character Creator character's skin
            if (part.material && part.material->eye) p["eye"] = true;     // and its eye
            parts.push_back(std::move(p));
        }
        j["parts"] = std::move(parts);
    }
    if (m.material) {
        const world::Material& f = *m.material;
        j["material"] = {{"base_color", vec3_json(f.base_color)},
                         {"roughness", f.roughness},
                         {"metallic", f.metallic},
                         {"emissive", vec3_json(f.emissive)},
                         {"maps", maps_json(f.maps)}};
        if (f.surface != world::Surface::standard) j["material"]["surface"] = world::to_string(f.surface); // as its names say
    }
    return j;
}

// JSON Schema helpers.
Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum},
            {"description", description}};
}
Json whole(i32 minimum, i32 maximum, const char* description) {
    return {{"type", "integer"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

Json triple(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

Json tie_schema(const char* which) {
    return {{"type", {"object", "null"}},
            {"additionalProperties", false},
            {"properties",
             {{"to", {{"type", "integer"}, {"minimum", 0}, {"maximum", 9007199254740991.0},
                      {"description", "The entity's id (0: tied to nothing). Left out: what it is tied to now, else what that end is at or nearest to, within 2 m."}}},
              {"part", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_prefab_part_key},
                        {"description", "Instead of `to`: a part of the prefab instance the rope is in, by its key (as get_entity gives it)."}}},
              {"at", triple(-1000, 1000, "Where on it, in its own space, scaled and turned with it: [0, 0.5, 0] is a cube's top. "
                                         "Left out: the place on it nearest to where that end is.")}}},
            {"description", std::string("What ") + which + " is tied to: {} for what it is at (tied already, it stays on that: give `to` for another), null to let it go. It follows the entity as it falls, swings, "
                            "walks or is edited; a dynamic one (a crate) hangs from the rope or is towed by it (a hidden rope holds nothing); tied to a breakable kit, "
                            "it goes with the piece it is on. Copied together, and in "
                            "a prefab, a rope is tied to its own copy's things."}};
}

// Every field an entity has; all optional (defaults on create, unchanged
// on set).
// A material's "through_color" (world::Material::through_color): a colour, or null for its base colour's.
Json through_color_schema(const char* description) {
    return {{"type", {"array", "null"}},
            {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 4}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

constexpr const char* k_through_color_about =
    "Linear RGB colour of the sun's light through it (translucency's), in its base colour's place, times "
    "maps.through: a leaf's is yellower than its face. 0 to 4. Imported from a file's "
    "KHR_materials_diffuse_transmission (Unreal's subsurface colour). null: its base colour (the default).";

std::optional<Vec3> through_color_from(const Json& v) {
    if (v.is_null()) return std::nullopt;
    return vec3_from(v);
}

Json entity_properties_listed() {
    return {
        {"name", {{"type", "string"}, {"maxLength", 128}}},
        {"shape",
         {{"enum", {"cube", "sphere", "plane", "mesh", "kit", "decal", "cloth", "rope"}},
          {"description", "cube (1 m), sphere (1 m wide), plane (1 m square facing up), mesh "
                          "(the file in `mesh`), kit (every piece of the kit named in `kit`; "
                          "create_kit makes kits), decal (stamps its colour and roughness "
                          "onto the surfaces inside its 1 m box, scaled, from above; see "
                          "`decal`), or cloth (a sheet hanging from its origin that the wind "
                          "blows about: a flag, banner, curtain, washing; see `cloth`), or rope (a rope or a chain "
                          "hanging from its origin to its `end`, or loose from it; see `rope`). Default cube."}}},
        {"kit",
         {{"type", "string"},
          {"minLength", 1},
          {"maxLength", world::k_max_name_bytes},
          {"description", "The kit to place (list_kits shows them). Giving it sets shape to "
                          "kit unless shape is given too. A kit entity's own material is "
                          "unused: its pieces have theirs."}}},
        {"decal",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"shape",
             {{"enum", {"disc", "rectangle", "ring", "splat", "cracks", "image"}},
              {"description", "The stamp's mask. splat (mud, blood, scorch) and cracks "
                              "(impacts, footfalls) vary with seed. image: a picture (a scanned crack, a "
                              "pothole, an oil stain): the entity's `maps` over the stamp, base_color "
                              "(times its colour) cut out by its alpha or the opacity map, normal and "
                              "roughness; softness fades the box's edges. Default disc."}}},
            {"opacity", number(0, 1, "How much it covers the surface. Default 1.")},
            {"softness", number(0, 1, "Edge fade, as a fraction of the stamp. Default 0.1.")},
            {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0},
                      {"description", "Varies splat and cracks. Default 0."}}},
            {"depth", number(0, world::k_max_decal_depth,
                             "Metres: a hole this deep seen in a disc, rectangle or splat stamp (a pothole, a "
                             "crater), by parallax: its walls slope over softness (small: steep). The surface "
                             "itself does not change. An image sinks by its height_map instead. Default 0 "
                             "(flat).")},
            {"height_map", {{"type", "string"},
                            {"description", "An image decal's height image (its red; \"\" none): with depth, "
                                            "the picture sinks by it, depth metres where it is black, level "
                                            "with the surface where it is height_surface or brighter."}}},
            {"height_surface", number(0.01, 1, "The height image's value level with the surface. Default 0.5 "
                                               "(a scan's displacement); 1 for white-is-level images.")},
            {"reach", number(0, world::k_max_decal_reach,
                             "Metres from the camera it is drawn to, fading out over the last quarter so it "
                             "never pops; past it it costs nothing. Default 0: any distance.")}}},
          {"description", "Decal settings (shape decal). The box's scale is its size: x and z "
                          "the stamp, y how deep it reaches. Rotate it to stamp walls. Uses "
                          "base_color, roughness, metallic and emissive."}}},
        {"cloth",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"width", number(0.05, 20, "Metres across (its x). Default 1.")},
            {"height", number(0.05, 20, "Metres down from its origin (its -y). Default 1.5.")},
            {"pin",
             {{"enum", {"top", "corners", "left"}},
              {"description", "What holds it: its top edge (a banner, a curtain; the default), its two top "
                              "corners (washing on a line, an awning) or its left edge (a flag on a pole)."}}},
            {"weight", number(0.02, 5, "Kilograms per square metre: 0.05 silk, 0.3 a flag (the default), 1 to 2 "
                                       "canvas, 5 heavy tarpaulin. Lighter blows about more.")},
            {"stiffness", number(0, 1, "0 hangs in soft folds, 1 stiff. Default 0.5.")}}},
          {"description", "Cloth settings (shape cloth). It hangs in the entity's x-y plane from its origin, "
                          "rotated with it; scale is unused. The weather's wind blows it (harder and faster in a "
                          "storm) within 60 m of the camera; farther off it holds still. Uses base_color, "
                          "roughness and metallic; seen from both sides."}}},
        {"rope",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"end", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -100}, {"maximum", 100}}}, {"minItems", 3}, {"maxItems", 3},
                     {"description", "Where its other end is, metres from its origin in its own space (turned with the entity): 0.05 to 100 m away. Default [2, 0, 0]."}}},
            {"hold_end", {{"type", "boolean"}, {"description", "True (the default): that end is held there, the rope sagging between. False: it hangs loose from its origin, as long as `end` is far times `slack`."}}},
            {"slack", number(1, 3, "How many times longer it is than its ends are apart: 1 taut, 1.1 the default, 1.5 hangs deep.")},
            {"thickness", number(0.005, 0.5, "Metres across (a chain: how wide its links are). Default 0.03.")},
            {"look", {{"enum", {"rope", "chain", "cable"}}, {"description", "A three-strand rope (the default), chain links, or a smooth cable (a power line, a wire)."}}},
            {"tie_start", tie_schema("the end at its origin")},
            {"tie_end", tie_schema("the other end (`end`); tied, it is held whatever hold_end says")},
            {"weight", number(0.01, 50, "Kilograms a metre: 0.01 string, 0.3 a rope (the default), 3 a chain, 50 a ship's chain. Lighter swings more in the wind.")}}},
          {"description", "Rope settings (shape rope): a washing line, a chain across a gate, a bell pull, a hanging chain. It sags under its weight, "
                          "swings in the weather's wind, is thrown by blasts (impact, push_ropes) and lies on the terrain under it, within 80 m of the "
                          "camera; farther off it holds still. Scale is unused. Tie an end to an entity (tie_start, tie_end) and it goes with it, and holds back what falls "
                          "(body dynamic): that hangs, swings or is towed on it. Nothing collides with it (it is seen, not climbed). "
                          "Uses base_color, roughness and metallic."}}},
        {"swing",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"on", {{"type", "boolean"}, {"description", "It swings (cube, sphere, plane, mesh, kit). Default off."}}},
            {"length", number(0.02, 20, "Metres from the pivot straight above its origin down to it. Default 0.5.")},
            {"hinge",
             {{"enum", {"free", "x"}},
              {"description", "free swings any way (a lantern on a chain, a lamp on a rope; the default); x "
                              "only about its own x axis, made level (a sign on two hooks: it swings across "
                              "its face)."}}},
            {"weight", number(0.05, 1000, "Kilograms. Lighter swings further. Default 2.")},
            {"limit", number(5, 175, "Degrees from hanging straight it can go at most. Default 80.")}}},
          {"description", "Swinging (a lantern, a sign, a bell, a lamp on a chain): it hangs from a pivot "
                          "`length` above its origin, and the weather's wind swings it (further and faster "
                          "in a storm; its scale is the box the wind pushes on, its mesh's size for a mesh), "
                          "shots knock it and blasts (impact) throw it, within 100 m of the camera; farther "
                          "off it holds still. Put its origin at its middle. View state: the scene keeps "
                          "where it hangs at rest, and so does its body (shots and collisions meet it "
                          "there). Kept when the shape changes."}}},
        {"lamp",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"on", {{"type", "boolean"}, {"description", "It gives light. Default off."}}},
            {"kind",
             {{"enum", {"point", "spot", "rect"}},
              {"description", "point shines all round (a bulb, a lantern; the default); spot shines down the "
                              "entity's own -y in a cone (a street light, a torch: rotate the entity to aim it); "
                              "rect is a glowing panel width x height facing the entity's own -y (a window, a TV, "
                              "a softbox, a strip light): lit by its whole face, soft from a broad one, its "
                              "highlights its shape."}}},
            {"color", triple(0, 1, "Linear RGB. Default a warm lamp [1, 0.8, 0.55].")},
            {"intensity", number(0, world::k_max_lamp_intensity,
                                 "Its light 1 m away, in the sun's units (the default sun is 3): 1 to 5 a lamp or "
                                 "lantern, 20 to 100 a street light seen from below, more for floodlights. Default 3.")},
            {"range", number(0.1, 1000, "Metres; it fades smoothly to nothing there. Default 10.")},
            {"offset", triple(-100, 100, "Where the light is from the entity's origin, in its own space (scaled and "
                                         "turned with it), metres. Default [0, 0, 0].")},
            {"inner_degrees", number(0, 89, "Spot: full light within this angle of its axis. Default 30.")},
            {"outer_degrees", number(0.1, 89, "Spot: no light past this angle (a soft edge between). Default 45.")},
            {"source_radius", number(0, 10, "Metres: the bulb's size (bigger is softer close by, with broader "
                                            "highlights; point and spot). Default 0.05.")},
            {"width", number(0.01, 100, "Rect: metres along the entity's own x (scaled with it, at most 100 m; "
                                        "plain metres for cloth). Its light reaches at least its own size "
                                        "across, whatever the range. Default 1.")},
            {"height", number(0.01, 100, "Rect: metres along the entity's own z (scaled with it, at most 100 m; "
                                         "plain metres for cloth). Default 1.")},
            {"shadows", {{"type", "boolean"},
                         {"description", "It casts shadows (the nearest lamps in view that cast do: 128, or about "
                                         "100 where all are points; a point or rect lamp costs six times a spot). "
                                         "Default on; off, nothing in its room shades it."}}},
            {"at_night", {{"type", "boolean"},
                          {"description", "Lit only while it is dark out: on at dusk (sooner under a dark sky), off at "
                                          "dawn, by the scene's clock or its sun. Default false."}}},
            {"shadow_near", number(0.01, 10, "Metres from the light within which nothing casts (so its own "
                                             "lantern glass or shade does not darken everything). The cube or "
                                             "sphere carrying it, and any lantern up to about 1 m across "
                                             "it is inside of, never cast: a larger mesh round the bulb "
                                             "needs this. Default 0.1.")}}},
          {"description", "A light it carries (a lamp, a lantern, a street light, a window's glow), drawn in the "
                          "lit view out to 4 km, following it as it moves or swings. Any shape; a hidden entity "
                          "gives none. Pair it with emissive for the bulb itself to glow. "
                          "Kept while off. A kit piece's lamp lights every placement (not scatter's); for cloth the offset is in metres (its scale is unused)."}}},
        {"mirror",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"on", {{"type", "boolean"}, {"description", "It carries a mirror. Default off."}}},
            {"glass",
             {{"type", "boolean"},
              {"description", "A large flat pane of glass (a cube with a glass material, under 10 cm and an eighth of its "
                              "other sides thick, those 0.5 m or more) mirrors by itself with no mirror on: a window shows "
                              "the street's true image (render setting glass_reflections; smooth glass, roughness under "
                              "0.15). Default on; off: this pane keeps its soft reflections (one lying in one flat face "
                              "with panes that mirror still shows their image)."}}},
            {"facing",
             {{"enum", {"front", "up"}},
              {"description", "front: the mirror reflects on the entity's own +z side, its height up the entity's "
                              "y (a wall mirror; the default). up: on its +y side, its height along its z (a "
                              "polished floor, a table top)."}}},
            {"width", number(0.01, 1000, "Across the entity's own x, before its scale (a unit cube or plane "
                                         "scaled to size: 1 covers it). Default 1.")},
            {"height", number(0.01, 1000, "Up its y (front) or along its z (up), before its scale. Default 1.")},
            {"offset", triple(-100, 100, "Where the mirror's middle is from the entity's origin, in its own space "
                                         "(scaled and turned with it). It must lie on the surface that is to "
                                         "reflect, within 2 cm: [0, 0, 0.5] for a cube's front face, [0, 0.5, 0] "
                                         "for its top, [0, 0, 0] for a plane facing up. Default [0, 0, 0].")}}},
          {"description", "A true mirror (planar reflections): the world is drawn a second time as the mirror "
                          "shows it, so it shows what is behind the camera and off screen, sharp, which the other "
                          "reflections cannot. This says where the mirror is; the entity's own surface there "
                          "shows the image where it is smooth: give it metallic 1 and roughness 0.03 for mirror "
                          "glass (the image fades out between roughness 0.1 and 0.2; base_color tints it). Cube, "
                          "plane and mesh entities, and a breakable kit until something of it comes loose; a hidden one carries none. One mirror is drawn a "
                          "frame: the one facing the camera, in view and within "
                          "render_settings.planar_reflection_distance that covers most of the screen (the others "
                          "fall back on the screen's and the voxels' reflections), and it costs about what its "
                          "share of the screen costs to draw again. In the image: meshes with their materials, "
                          "the sun, lamps and their shadows, bounce light, the sky and fog; not hair strands, "
                          "particles, water, decals, terrain layers' textures, clouds, or another mirror. Kept "
                          "while off. On by itself when a file is made an entity that is one flat pane of polished metal "
                          "its material's name says is a mirror (M_Mirror), unless `mirror` is given."}}},
        {"hair",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"on", {{"type", "boolean"}, {"description", "It wears hair. Default off."}}},
            {"strands", whole(1, world::k_max_hair_strands,
                              "Strands grown (a head of hair is 100000; fewer, each drawn wider, look the same from "
                              "a few metres). Default 20000.")},
            {"guides", whole(1, world::k_max_hair_guides,
                             "Strands that are simulated; the rest follow the nearest three. Default 256.")},
            {"top", number(0.01, 1, "The share of the shape's height, from its top, that grows hair (0.5: the upper "
                                    "half of a sphere; on a character, of the height of the skin its joint moves). "
                                    "Default 0.5.")},
            {"joint", {{"type", "string"},
                       {"maxLength", world::k_max_hair_joint_bytes},
                       {"description", "For a character (a mesh entity whose file has a skeleton): the joint whose "
                                       "skin grows the hair and which the hair rides, by name (list_meshes / "
                                       "get_animation name them). Empty: the first joint with \"head\" in its "
                                       "name. Default empty."}}},
            {"from_file", {{"type", "boolean"},
                           {"description", "For a mesh entity: wear the hair curves its file brings (glTF line "
                                           "primitives, one strand a curve, root first; list_meshes counts them as "
                                           "hair_curves) instead of growing hair. `strands` is then the most of them "
                                           "kept (evenly), `guides` and `seed` choose the simulated ones, and the "
                                           "growth settings (top, length to clump) are unused. On a character they "
                                           "ride `joint`; on a file without a skeleton, the entity. Default off."}}},
            {"file", {{"type", "string"},
                      {"maxLength", world::k_max_mesh_path_bytes},
                      {"description", "A groom file to wear instead of grown hair: an Alembic file (.abc, the Ogawa "
                                      "kind) of hair curves, such as a groom exported for Unreal. Read in the "
                                      "background (get_hair says `reading`, then the strands or a `problem`). Its "
                                      "curves marked as guides are left out; `strands` is the most kept (evenly), "
                                      "`guides` and `seed` choose the simulated ones, and the growth settings (top, "
                                      "length to clump) are unused. The groom is modelled round the head it is for: "
                                      "on a character it is taken as in the character's model space and rides "
                                      "`joint`; on other entities it is in the entity's space. Set file_scale and "
                                      "file_axes to match the file. Wins over from_file. Empty: none (the default)."}}},
            // (As a float holds it, so what get_entity gives can be set again.)
            {"file_scale", number(static_cast<double>(0.0001f), 10000, "The groom file's units in metres: 1 for metres (the default), "
                                                 "0.01 for centimetres (grooms made for Unreal).")},
            {"file_axes",
             {{"enum", {"y_up", "z_up", "z_up_left"}},
              {"description", "The groom file's axes, which the file does not say: y_up (the engine's and glTF's; "
                              "the default), z_up (right-handed with +Z up: Houdini or Maya set so) or z_up_left "
                              "(left-handed with +Z up: grooms made for Unreal). If the hair lies on its side or "
                              "faces backwards, this is the setting to change."}}},
            {"length", number(0.001, 10, "Metres. Default 0.25.")},
            {"length_variation", number(0, 1, "Strands are shorter by up to this share. Default 0.2.")},
            {"droop", number(0, 1, "0 stands on end, 1 hangs. Default 0.8.")},
            {"curl_radius", number(0, 1, "Metres: the helix each strand winds round its line. Default 0 (straight).")},
            {"curl_turns", number(0, 100, "Turns along a full-length strand. Default 0.")},
            {"frizz", number(0, 1, "Metres a strand wanders by its tip. Default 0.")},
            {"clump", number(0, 1, "How far tips are drawn together into locks. Default 0.")},
            {"seed", whole(1, 1000000, "Another seed, another head of the same hair. Default 1.")},
            {"melanin", number(0, 1, "0 white, 0.2 blond, 0.6 brown, 1 black. Default 0.5.")},
            {"redness", number(0, 1, "Towards ginger. Default 0.2.")},
            {"tint", triple(0, 1, "Linear RGB over the colour (dye). Default [1, 1, 1].")},
            {"roughness", number(0.05, 1, "How wide its highlights spread along a strand. Default 0.3.")},
            {"width", number(0.00001, 0.01, "Metres across a strand at its root. Default 0.00008.")},
            {"tip_width", number(0, 1, "Its width at the tip, as a share of that. Default 0.3.")},
            {"variation", number(0, 1, "How much strands differ in shade. Default 0.15.")},
            {"moves", {{"type", "boolean"},
                       {"description", "Simulated near the camera (gravity, the weather's wind, the entity's own "
                                       "moves); off, it keeps its shape. Default on."}}},
            {"stiffness", number(0, 60, "How firmly the roots hold the style (Hz; the tips an eighth of it). Default 8.")},
            {"damping", number(0, 60, "How fast its swing dies away (1/s). Default 2.")}}},
          {"description", "Hair it wears: strands grown from the top of its shape (cube and sphere entities) or "
                          "from a character's skin round its head joint (mesh entities whose file has a skeleton: "
                          "`joint`; the hair rides the joint as the character is animated and is pushed aside by "
                          "its body), drawn strand by strand in the lit view, shading itself and what is under "
                          "it. Other shapes and mesh files without a skeleton keep the settings and grow none. "
                          "Changing how it grows (strands to seed, the joint, or the entity's scale) grows it "
                          "again over a few frames; its look and motion change at once. Kept while off. See "
                          "get_hair."}}},
        {"effect",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"on", {{"type", "boolean"}, {"description", "It runs the effect. Default off."}}},
            {"effect", {{"type", "string"},
                        {"maxLength", world::k_max_effect_name_bytes},
                        {"description", "The effect, by name: the scene's (create_effect), else a built-in one "
                                        "(smoke, fire, sparks, dust_kick, spray, bubbles, drips, surf_spray, mist, splash, splash_crown, splash_drops, embers, debris_chips, splinters, leaves, rain_splash, grit)."}}},
            {"rate", number(0, world::k_max_effect_rate_scale,
                            "Times its emitters' rates (2: twice the smoke). Default 1.")}}},
          {"description", "An effect it runs where it stands while on (chimney smoke, a torch's fire, mist at a "
                          "waterfall's foot): its emitters' rates, turned with the entity (not scaled). Any "
                          "shape; a hidden entity runs none. Kept while off."}}},
        {"mesh",
         {{"type", "string"},
          {"minLength", 1},
          {"maxLength", world::k_max_mesh_path_bytes},
          {"description", "A glTF or GLB file to draw (path from the editor's working folder); "
                          "imported on first use. Giving it sets shape to mesh unless shape is "
                          "given too, and the file's own look (import_mesh: material) unless "
                          "base_color, roughness, metallic, emissive or maps are given."}}},
        {"position", triple(-1e8, 1e8, "Centre in metres [x, y, z]; +Y up. Default origin.")},
        {"rotation",
         {{"type", "object"},
          {"additionalProperties", false},
          {"properties",
           {{"pitch", number(-360, 360, "Degrees about X (tilt up).")},
            {"yaw", number(-360, 360, "Degrees about Y (turn left).")},
            {"roll", number(-360, 360, "Degrees about Z.")}}},
          {"description", "Degrees; applied yaw, then pitch, then roll. Default none."}}},
        {"scale", triple(0.0001, 1e6, "Size multiplier per axis [x, y, z]. Default [1, 1, 1].")},
        {"base_color", triple(0, 1, "Linear RGB albedo. Default light grey.")},
        {"roughness", number(0, 1, "0 mirror-smooth, 1 matte. Default 0.5.")},
        {"metallic", number(0, 1, "0 for non-metals, 1 for metals. Default 0.")},
        {"emissive", triple(0, 1000, "Linear RGB light it gives off. Default none.")},
        {"surface",
         {{"enum", {"standard", "flesh", "wood", "glass", "dirt", "foliage", "brick", "concrete", "metal", "stone", "plaster", "drywall"}},
          {"description", "What bullets meet (how far they go through, whether they glance off: "
                          "get_ballistics); not drawn. Default standard, a middling solid. A kit's pieces "
                          "keep the surfaces of the entities it was made from."}}},
        {"sway", number(0, 4, "How it bends in the wind from its foot (its origin) up: 0 still (the default), "
                              "1 a tree, 2 to 3 bushes and grass. Harder the harder the weather's wind blows; "
                              "only within the render setting wind_distance of the camera.")},
        {"flutter", number(0, 4, "How its tips shake in the wind (leaves, needles: what stands out from its "
                                 "middle). Default 0.")},
        {"two_sided", {{"type", "boolean"},
                       {"description", "Drawn from both sides, the back lit as the side facing the viewer (leaves, "
                                       "grass, cloth, thin sheets). Default false."}}},
        {"casts_shadow", {{"type", "boolean"},
                          {"description", "In the sun's and lamps' shadows. Default true; false for what should "
                                          "shade nothing (eyelashes over the eye)."}}},
        {"glow_light", {{"type", "boolean"},
                        {"description", "What it gives off (emissive) lights what is round it, as bounce light (with global "
                                        "illumination). Default true; false: it glows itself alone. One with a lamp in it "
                                        "(set_entity's light) leaves that to the lamp."}}},
        {"glow_motion", {{"enum", {"steady", "flicker", "pulse", "blink"}},
                         {"description", "How its glow changes by itself: steady (default), flicker (a failing tube, embers; each "
                                         "thing its own way), pulse (a slow breath, 2 s) or blink (on and off, 1 s)."}}},
        {"glow_dip", number(0, 1, "How far down that takes its glow: 1 out (default), 0.3 a slight waver.")},
        {"glow_speed", number(world::k_least_glow_speed, world::k_most_glow_speed, "How fast (default 1).")},
        {"glow_at_night", {{"type", "boolean"}, {"description", "Glows only once it is dark, as lamps lit at night do (signs, windows). Default false."}}},
        {"translucency", number(0, 1, "How much sun shines through it to the side away from the sun, tinted by its "
                                      "colour (leaves 0.3 to 0.6). Default 0.")},
        {"glass", {{"type", "boolean"},
                   {"description", "Glass (windows, bottles, visors, ice): seen through, tinted by its colour (white: "
                                   "clear), blurred by its roughness (frosted), with highlights and reflections of "
                                   "its own; its `metallic` is a reflective coating (0 bare, 0.3 a tower's glazing, 1 nearly a "
                                   "mirror); the nearest glass in a pixel only, and it casts no shadow. Default false."}}},
        {"refraction", number(0, 1, "Glass: how far it bends what is behind it (a pane 0.05, a bottle 0.5). Default 0.05.")},
        {"alpha_cutoff", number(0, 1, "Cut-outs (leaves on cards, grass, fences): where the base colour map's alpha "
                                      "is under this, nothing is there, in the image and in shadows (0.5 usual). "
                                      "Needs a base_color map with alpha. Default 0: solid.")},
        {"canopy", number(0, 1, "Leafy crowns: how far the shading normal bends outward from the middle of the "
                                "thing (its bounding sphere), so a crown of leaf cards is lit as one soft rounded "
                                "mass, near and far (0.5 to 0.8 for leaves on a tree split from its trunk). "
                                "Default 0: as modelled.")},
        {"season", {{"enum", {"automatic", "evergreen", "leaves", "grass"}},
                    {"description", "How what is green in it turns with the clock's date (set_time's seasons): automatic (default: "
                                    "leaves and grass turn, but not what its file's name says is a pine, fir, palm and the like), evergreen (never), "
                                    "leaves (yellow to red, then brown, and off the tree till spring) or grass (to straw). Bark and flowers keep their colours."}}},
        {"grime", grime_schema()},
        {"maps", maps_schema()},
        {"skin", skin_schema()},
        {"eye", eye_schema()},
        {"hair_cards", hair_cards_schema()},
        {"parts",
         {{"type", "object"},
          {"maxProperties", world::k_max_entity_parts},
          {"additionalProperties",
           {{"type", {"object", "null"}},
            {"additionalProperties", false},
            {"properties",
             {{"base_color", triple(0, 1, "Linear RGB albedo.")},
              {"roughness", number(0, 1, "0 mirror-smooth, 1 matte.")},
              {"metallic", number(0, 1, "0 for non-metals, 1 for metals.")},
              {"emissive", triple(0, 1000, "Linear RGB light it gives off.")},
              {"two_sided", {{"type", "boolean"}, {"description", "Drawn from both sides (hair cards, lashes)."}}},
              {"casts_shadow", {{"type", "boolean"}, {"description", "In the sun's and lamps' shadows (false: eyelashes, as imported)."}}},
              {"glow_light", {{"type", "boolean"}, {"description", "What it gives off lights what is round it (default true)."}}},
              {"glow_motion", {{"enum", {"steady", "flicker", "pulse", "blink"}},
                               {"description", "How its glow changes by itself: steady (default), flicker (a failing tube, embers; each "
                                               "thing its own way), pulse (a slow breath, 2 s) or blink (on and off, 1 s)."}}},
              {"glow_dip", number(0, 1, "How far down that takes its glow: 1 out (default), 0.3 a slight waver.")},
              {"glow_speed", number(world::k_least_glow_speed, world::k_most_glow_speed, "How fast (default 1).")},
              {"glow_at_night", {{"type", "boolean"}, {"description", "Glows only once it is dark, as lamps lit at night do (signs, windows). Default false."}}},
              {"translucency", number(0, 1, "How much sun shines through it.")},
              {"glass", {{"type", "boolean"}, {"description", "Glass: seen through (as the entity's)."}}},
              {"refraction", number(0, 1, "Glass: how far it bends what is behind it.")},
              {"alpha_cutoff", number(0, 1, "Cut-outs: nothing where the base colour map's alpha is under this.")},
              {"canopy", number(0, 1, "As the entity's.")},
              {"season", {{"enum", {"automatic", "evergreen", "leaves", "grass"}},
                          {"description", "How this part's green turns with the date, over the entity's. Default automatic: as the entity's."}}},
              {"maps", maps_schema()},
              {"skin", skin_schema()},
              {"eye", eye_schema()},
              {"hair_cards", hair_cards_schema()}}}}},
          {"description",
           "Looks of its own for the parts of a mesh drawn in parts (a file using 2 to 32 materials; "
           "import_mesh and list_meshes name the parts, each a material of the file), by part name: "
           "{\"eyes\": {\"eye\": {}}, \"hair\": {\"hair_cards\": {}, \"two_sided\": true, \"alpha_cutoff\": 0.5}}. The first "
           "part (most triangles) is the entity's own look, set by the entity's fields, not here. A part "
           "named here starts from the file's look for it under the entity's two_sided, translucency, "
           "alpha_cutoff and canopy (a part that came in as hair cards: with its own; one that came in cut out: with the file's cutoff while the entity has none; a solid part of a file whose first part is a cut-out or leaves: with its own); fields given change it, fields left out keep their value; null takes "
           "the entity's look for the part off again (back to the file's). Every part sways and flutters "
           "as the entity does. Needs shape mesh with its file imported; kept when the mesh changes "
           "(names the new file lacks do nothing)."}}},
        {"character", character_schema()},
        {"visible", {{"type", "boolean"}}},
        {"body",
         {{"enum", {"fixed", "dynamic", "none"}},
          {"description", "Physics: fixed collides and never moves (the default), dynamic falls and is "
                          "pushed while simulating (a crate, a boulder), none does not collide. Cubes, "
                          "spheres, planes, meshes (see `collision`) and kits collide; decals do not. A kit stays "
                          "fixed."}}},
        {"collision",
         {{"enum", {"automatic", "exact", "hulls", "hull", "box"}},
          {"description", "What a mesh collides with. automatic (the default): exact while it stands still, hulls "
                          "where it falls, swings or is moved by a cutscene; its leaves, grass and hair do not collide, nor "
                          "does a skinned mesh. exact: its triangles, leaves and all, so doorways and tunnels are open (what "
                          "moves takes hulls still). hulls: up to eight rounded shapes that follow it. hull: one drawn tight "
                          "round it. box: its box. body none: nothing."}}},
        {"mass", number(0, world::k_max_body_mass,
                        "Kilograms, for a dynamic body. Default 0: from its size, as water.")},
    };
}

Json entity_properties() {
    // (Added after: a longer nested list costs MSVC much more to read.)
    Json j = entity_properties_listed();
    j["through_color"] = through_color_schema(k_through_color_about);
    j["parts"]["additionalProperties"]["properties"]["through_color"] = through_color_schema("As the entity's.");
    return j;
}

// The `character` argument: its own shapes and jiggle. Returns what is wrong (and may have
// changed `e` partly), or "".
std::string apply_character(const Json& given, Entity& e, EditorState& state) {
    world::EntityCharacter& c = e.character;
    if (given.value("clear_shapes", false)) c.shapes.clear();
    if (const auto shapes = given.find("shapes"); shapes != given.end()) {
        const MeshLibrary::Mesh* file =
            e.shape == world::Shape::mesh && state.meshes != nullptr ? state.meshes->find_normalized(e.mesh) : nullptr;
        for (const auto& [name, weight] : shapes->items()) {
            const auto at = std::lower_bound(c.shapes.begin(), c.shapes.end(), name,
                                             [](const world::ShapeWeight& s, const std::string& n) { return s.name < n; });
            const bool had = at != c.shapes.end() && at->name == name;
            if (weight.is_null()) {
                if (had) c.shapes.erase(at);
                continue;
            }
            if (file == nullptr || file->skinned == nullptr) return "character.shapes: only a skinned mesh, imported, has shapes";
            if (name.empty() || name.size() > world::k_max_name_bytes) return "character.shapes: a shape's name is 1 to " + std::to_string(world::k_max_name_bytes) + " bytes";
            if (name.starts_with(geometry::k_soft_morph_prefix) || name.starts_with(geometry::k_swell_morph_prefix)) {
                return "character.shapes: \"" + name + "\" is moved by jiggle and growth pulses, not set";
            }
            const auto& targets = file->skinned->clusters().morphs;
            if (std::none_of(targets.begin(), targets.end(), [&name](const auto& t) { return t.name == name; })) {
                return "character.shapes: " + e.mesh + " has no shape (morph target) named \"" + name + "\"; list_animations names them";
            }
            const float w = weight.get<float>();
            if (had) {
                at->weight = w;
            } else {
                if (c.shapes.size() >= world::k_max_entity_shapes) {
                    return "character.shapes: at most " + std::to_string(world::k_max_entity_shapes) + " an entity";
                }
                c.shapes.insert(at, {name, w});
            }
        }
    }
    const auto own = [&given](const char* key, auto& to) {
        const auto v = given.find(key);
        if (v == given.end()) return;
        if (v->is_null()) to.reset();
        else to = v->get<typename std::remove_reference_t<decltype(to)>::value_type>();
    };
    own("jiggle", c.jiggle);
    own("jiggle_hz", c.jiggle_hz);
    own("jiggle_damping", c.jiggle_damping);
    own("jiggle_amount", c.jiggle_amount);
    return {};
}

// The `parts` argument: looks for the parts of the entity's mesh, by name.
// Returns what is wrong (and may have changed `e` partly), or "".
std::string apply_parts(const Json& parts, Entity& e, EditorState& state) {
    const MeshLibrary::Mesh* file = nullptr;
    for (const auto& [name, given] : parts.items()) {
        const auto had = std::find_if(e.parts.begin(), e.parts.end(), [&](const world::PartLook& p) { return p.name == name; });
        if (given.is_null()) {
            if (had != e.parts.end()) e.parts.erase(had);
            continue;
        }
        if (e.shape != world::Shape::mesh) return "parts: only a mesh has parts (shape is " + std::string(world::to_string(e.shape)) + ")";
        if (file == nullptr && state.meshes != nullptr) file = state.meshes->find_normalized(e.mesh);
        if (file == nullptr) return "parts: " + e.mesh + " is not imported (import_mesh), so its parts are not known";
        if (file->parts.empty()) {
            return "parts: " + e.mesh + " is not drawn in parts (it uses " + std::to_string(file->file_materials) +
                   " materials; files using 2 to " + std::to_string(MeshLibrary::k_max_parts) + " are)";
        }
        usize index = file->parts.size();
        for (usize p = 0; p < file->parts.size(); ++p) {
            if (file->parts[p].name == name) index = p;
        }
        if (index == file->parts.size()) {
            std::string names;
            for (const MeshLibrary::Part& p : file->parts) names += (names.empty() ? "\"" : ", \"") + p.name + "\"";
            return "parts: " + e.mesh + " has no part named \"" + name + "\"; it has " + names;
        }
        if (index == 0) {
            return "parts: \"" + name + "\" is the mesh's first part, which takes the entity's own look: set "
                   "base_color, maps, skin and the rest on the entity itself";
        }
        if (name.size() > world::k_max_name_bytes) return "parts: the part's name is too long to keep a look for";
        world::Material look;
        if (had != e.parts.end()) {
            look = had->material;
        } else {
            // As it draws without a look of its own: the file's, under the entity's surface settings.
            // (A part the file cuts out keeps its own sides and cut-out, as it draws.)
            if (file->parts[index].material) look = *file->parts[index].material;
            file->parts[index].surface_on(e.material, look);
        }
        if (given.contains("base_color")) look.base_color = vec3_from(given["base_color"]);
        if (given.contains("roughness")) look.roughness = given["roughness"].get<float>();
        if (given.contains("metallic")) look.metallic = given["metallic"].get<float>();
        if (given.contains("emissive")) look.emissive = vec3_from(given["emissive"]);
        if (given.contains("two_sided")) look.two_sided = given["two_sided"].get<bool>();
        if (given.contains("glow_light")) look.glow_light = given["glow_light"].get<bool>();
        if (given.contains("glow_motion")) look.glow_motion = world::glow_motion_from_string(given["glow_motion"].get<std::string>()).value_or(look.glow_motion);
        look.glow_dip = given.value("glow_dip", look.glow_dip);
        look.glow_speed = given.value("glow_speed", look.glow_speed);
        look.glow_at_night = given.value("glow_at_night", look.glow_at_night);
        if (given.contains("casts_shadow")) look.casts_shadow = given["casts_shadow"].get<bool>();
        if (given.contains("translucency")) look.translucency = given["translucency"].get<float>();
        if (given.contains("through_color")) look.through_color = through_color_from(given["through_color"]);
        if (given.contains("glass")) look.glass = given["glass"].get<bool>();
        if (given.contains("refraction")) look.refraction = given["refraction"].get<float>();
        if (given.contains("alpha_cutoff")) look.alpha_cutoff = given["alpha_cutoff"].get<float>();
        if (given.contains("canopy")) look.canopy = given["canopy"].get<float>();
        if (given.contains("season")) look.season = world::season_turn_from_string(given["season"].get<std::string>()).value_or(look.season);
        if (given.contains("maps")) {
            if (std::string bad = apply_maps(given["maps"], look.maps); !bad.empty()) return "parts." + name + "." + bad;
        }
        if (std::string bad = apply_skin_and_eye(given, look); !bad.empty()) return "parts." + name + "." + bad;
        // (The look it has without one of its own, as when put back by hand: none is kept, so it follows the
        // file and the entity. A clear shell keeps one: having it is what draws it.)
        if (!file->parts[index].hidden) {
            world::Material plain;
            if (file->parts[index].material) plain = *file->parts[index].material;
            file->parts[index].surface_on(e.material, plain);
            if (look == plain) {
                if (had != e.parts.end()) e.parts.erase(had);
                continue;
            }
        }
        if (had != e.parts.end()) {
            had->material = std::move(look);
        } else {
            if (e.parts.size() >= world::k_max_entity_parts) {
                return "parts: at most " + std::to_string(world::k_max_entity_parts) + " parts' looks an entity";
            }
            e.parts.push_back({name, std::move(look)});
        }
    }
    return {};
}

// Returns what is wrong (and may have changed `e` partly), or "".
// An end of the rope `e` tied as asked: to `to` (0: let go; none: what it is tied to now, or else what
// its end is nearest to), at `at` (none: where that end is now, brought onto the thing's box).
std::string tie_rope(const Json& ask, Entity& e, bool start, EditorState& state) {
    world::RopeTie& tie = start ? e.rope.tie_start : e.rope.tie_end;
    if (ask.is_null()) {
        tie = {};
        return {};
    }
    const Vec3 out = start ? Vec3{} : rotate(e.transform.rotation, e.rope.end);
    const DVec3 end = e.transform.position + DVec3{static_cast<double>(out.x), static_cast<double>(out.y), static_cast<double>(out.z)};
    KitReaches kits;
    std::optional<NearestOn> on;
    const Entity* thing = nullptr;
    world::RopeTie now = tie;
    if (ask.contains("to") || ask.contains("part")) {
        if (ask.contains("to") && ask.contains("part")) return "give `to` or `part`, not both";
        EntityId to = 0;
        if (ask.contains("part")) {
            const u64 part = ask["part"].get<u64>();
            to = world::tied_to(state.scene, e, {0, part, {}});
            if (to == 0) return "no part " + std::to_string(part) + " in the rope's own prefab instance: give `to`, an entity's id";
        } else {
            to = ask["to"].get<EntityId>();
        }
        if (to == 0) {
            tie = {};
            return {};
        }
        if (to == e.id) return "a rope cannot be tied to itself";
        thing = state.scene.find(to);
        if (thing == nullptr) return "no entity with id " + std::to_string(to);
        if (world::hangs(thing->shape)) return "entity " + std::to_string(to) + " is a rope or cloth: tie it to a solid thing";
        now = {to, 0, {}};
        if (!ask.contains("at")) {
            on = nearest_on(state.scene, state.meshes, *thing, end, std::numeric_limits<float>::max(), kits);
            if (!on) return "entity " + std::to_string(to) + " has nothing to tie to: give `at`";
        }
    } else if (world::tied_to(state.scene, e, tie) == 0 || state.scene.find(world::tied_to(state.scene, e, tie)) == nullptr) {
        // What the end touches, or is nearest to within k_rope_tie_reach (of two as near, the smaller:
        // a crate on a floor, not the floor).
        float best = k_rope_tie_reach, best_size = 0.0f;
        for (const Entity& other : state.scene.entities()) {
            if (other.id == e.id || !other.visible) continue;
            const std::optional<NearestOn> there = nearest_on(state.scene, state.meshes, other, end, std::min(best + 0.01f, k_rope_tie_reach), kits);
            if (!there || !(there->off < best - 0.01f || thing == nullptr || there->size < best_size)) continue;
            best = std::min(best, there->off);
            best_size = there->size;
            thing = &other;
            on = there;
        }
        if (thing == nullptr) return "nothing within " + std::to_string(static_cast<int>(k_rope_tie_reach)) + " m of that end: give `to`, the entity's id";
        now = {thing->id, 0, {}};
    }
    if (ask.contains("at")) {
        now.at = {ask["at"][0].get<float>(), ask["at"][1].get<float>(), ask["at"][2].get<float>()};
    } else if (on) {
        now.at = on->at;
    }
    // (One of its own prefab instance: by its part, so that every instance's rope goes with its own.)
    if (thing != nullptr && !e.prefab.name.empty() && thing->prefab.name == e.prefab.name && thing->prefab.instance == e.prefab.instance) {
        now = {0, thing->prefab.part, now.at};
    }
    tie = now;
    return world::rope_problem(e.rope);
}

std::string apply_fields(const Json& args, Entity& e, EditorState& state) {
    const std::string mesh_before = e.mesh;
    if (args.contains("name")) e.name = args["name"].get<std::string>();
    if (args.contains("shape")) {
        e.shape = world::shape_from_string(args["shape"].get<std::string>()).value_or(e.shape);
    }
    if (args.contains("mesh")) {
        e.mesh = MeshLibrary::normalize(args["mesh"].get<std::string>());
        if (!args.contains("shape")) e.shape = world::Shape::mesh;
    }
    if (args.contains("kit")) {
        e.kit = args["kit"].get<std::string>();
        if (!args.contains("shape")) e.shape = world::Shape::kit;
    }
    if (args.contains("decal")) {
        const Json& d = args["decal"];
        if (d.contains("shape")) {
            e.decal.shape = world::decal_shape_from_string(d["shape"].get<std::string>()).value_or(e.decal.shape);
        }
        e.decal.opacity = d.value("opacity", e.decal.opacity);
        e.decal.softness = d.value("softness", e.decal.softness);
        e.decal.seed = d.value("seed", e.decal.seed);
        e.decal.depth = d.value("depth", e.decal.depth);
        e.decal.height_surface = d.value("height_surface", e.decal.height_surface);
        e.decal.reach = d.value("reach", e.decal.reach);
        if (d.contains("height_map")) {
            const std::string given = d["height_map"].get<std::string>();
            if (given.empty()) {
                e.decal.height_map.clear();
            } else {
                const std::string file = MeshLibrary::normalize(given);
                std::error_code ec;
                const std::u8string utf8(file.begin(), file.end());
                if (!std::filesystem::is_regular_file(std::filesystem::path(utf8), ec)) {
                    return "decal.height_map: no file " + file;
                }
                e.decal.height_map = file;
            }
        }
    }
    if (args.contains("cloth")) {
        const Json& c = args["cloth"];
        e.cloth.width = c.value("width", e.cloth.width);
        e.cloth.height = c.value("height", e.cloth.height);
        if (c.contains("pin")) {
            e.cloth.pin = world::cloth_pin_from_string(c["pin"].get<std::string>()).value_or(e.cloth.pin);
        }
        e.cloth.weight = c.value("weight", e.cloth.weight);
        e.cloth.stiffness = c.value("stiffness", e.cloth.stiffness);
    }
    if (args.contains("rope")) {
        const Json& p = args["rope"];
        if (p.contains("end")) e.rope.end = {p["end"][0].get<float>(), p["end"][1].get<float>(), p["end"][2].get<float>()};
        e.rope.hold_end = p.value("hold_end", e.rope.hold_end);
        e.rope.slack = p.value("slack", e.rope.slack);
        e.rope.thickness = p.value("thickness", e.rope.thickness);
        if (p.contains("look")) e.rope.look = world::rope_look_from_string(p["look"].get<std::string>()).value_or(e.rope.look);
        e.rope.weight = p.value("weight", e.rope.weight);
        if (const std::string why = world::rope_problem(e.rope); !why.empty()) return why;
    }
    if (args.contains("swing")) {
        const Json& w = args["swing"];
        e.swing.on = w.value("on", e.swing.on);
        e.swing.length = w.value("length", e.swing.length);
        if (w.contains("hinge")) {
            e.swing.hinge = world::swing_hinge_from_string(w["hinge"].get<std::string>()).value_or(e.swing.hinge);
        }
        e.swing.weight = w.value("weight", e.swing.weight);
        e.swing.limit = w.value("limit", e.swing.limit);
    }
    if (args.contains("lamp")) {
        const Json& l = args["lamp"];
        e.lamp.on = l.value("on", e.lamp.on);
        if (l.contains("kind")) {
            e.lamp.kind = world::lamp_kind_from_string(l["kind"].get<std::string>()).value_or(e.lamp.kind);
        }
        if (l.contains("color")) e.lamp.color = vec3_from(l["color"]);
        e.lamp.intensity = l.value("intensity", e.lamp.intensity);
        e.lamp.range = l.value("range", e.lamp.range);
        if (l.contains("offset")) e.lamp.offset = vec3_from(l["offset"]);
        e.lamp.inner_degrees = l.value("inner_degrees", e.lamp.inner_degrees);
        e.lamp.outer_degrees = l.value("outer_degrees", e.lamp.outer_degrees);
        e.lamp.source_radius = l.value("source_radius", e.lamp.source_radius);
        e.lamp.width = l.value("width", e.lamp.width);
        e.lamp.height = l.value("height", e.lamp.height);
        e.lamp.shadows = l.value("shadows", e.lamp.shadows);
        e.lamp.shadow_near = l.value("shadow_near", e.lamp.shadow_near);
        e.lamp.at_night = l.value("at_night", e.lamp.at_night);
    }
    if (args.contains("mirror")) {
        const Json& m = args["mirror"];
        e.mirror.on = m.value("on", e.mirror.on);
        if (m.contains("facing")) {
            e.mirror.facing =
                world::mirror_facing_from_string(m["facing"].get<std::string>()).value_or(e.mirror.facing);
        }
        e.mirror.width = m.value("width", e.mirror.width);
        e.mirror.height = m.value("height", e.mirror.height);
        if (m.contains("offset")) e.mirror.offset = vec3_from(m["offset"]);
        e.mirror.glass = m.value("glass", e.mirror.glass);
    }
    if (args.contains("hair")) {
        const Json& h = args["hair"];
        world::Hair& o = e.hair;
        o.on = h.value("on", o.on);
        o.strands = h.value("strands", o.strands);
        o.guides = h.value("guides", o.guides);
        o.top = h.value("top", o.top);
        o.joint = h.value("joint", o.joint);
        o.from_file = h.value("from_file", o.from_file);
        o.file = h.value("file", o.file);
        o.file_scale = h.value("file_scale", o.file_scale);
        if (h.contains("file_axes")) {
            o.file_axes = world::hair_axes_from_string(h["file_axes"].get<std::string>()).value_or(o.file_axes);
        }
        o.length = h.value("length", o.length);
        o.length_variation = h.value("length_variation", o.length_variation);
        o.droop = h.value("droop", o.droop);
        o.curl_radius = h.value("curl_radius", o.curl_radius);
        o.curl_turns = h.value("curl_turns", o.curl_turns);
        o.frizz = h.value("frizz", o.frizz);
        o.clump = h.value("clump", o.clump);
        o.seed = h.value("seed", o.seed);
        o.melanin = h.value("melanin", o.melanin);
        o.redness = h.value("redness", o.redness);
        if (h.contains("tint")) o.tint = vec3_from(h["tint"]);
        o.roughness = h.value("roughness", o.roughness);
        o.width = h.value("width", o.width);
        o.tip_width = h.value("tip_width", o.tip_width);
        o.variation = h.value("variation", o.variation);
        o.moves = h.value("moves", o.moves);
        o.stiffness = h.value("stiffness", o.stiffness);
        o.damping = h.value("damping", o.damping);
    }
    if (args.contains("effect")) {
        const Json& f = args["effect"];
        e.effect.on = f.value("on", e.effect.on);
        if (f.contains("effect")) e.effect.effect = f["effect"].get<std::string>();
        e.effect.rate = f.value("rate", e.effect.rate);
        if (const auto bad = world::check_entity_effect(e.effect)) return "effect." + *bad;
    }
    if (args.contains("position")) e.transform.position = dvec3_from(args["position"]);
    if (args.contains("rotation")) {
        // Fields left out keep their current value.
        EulerDegrees r = euler_from_quat(e.transform.rotation);
        const Json& rot = args["rotation"];
        r.pitch = rot.value("pitch", r.pitch);
        r.yaw = rot.value("yaw", r.yaw);
        r.roll = rot.value("roll", r.roll);
        e.transform.rotation = normalize(quat_from_euler(r));
    }
    if (args.contains("scale")) e.transform.scale = vec3_from(args["scale"]);
    if (args.contains("base_color")) e.material.base_color = vec3_from(args["base_color"]);
    if (args.contains("roughness")) e.material.roughness = args["roughness"].get<float>();
    if (args.contains("metallic")) e.material.metallic = args["metallic"].get<float>();
    if (args.contains("emissive")) e.material.emissive = vec3_from(args["emissive"]);
    if (args.contains("surface")) {
        e.material.surface = world::surface_from_string(args["surface"].get<std::string>()).value_or(e.material.surface);
    }
    if (args.contains("sway")) e.material.sway = args["sway"].get<float>();
    if (args.contains("flutter")) e.material.flutter = args["flutter"].get<float>();
    if (args.contains("two_sided")) e.material.two_sided = args["two_sided"].get<bool>();
    if (args.contains("glow_light")) e.material.glow_light = args["glow_light"].get<bool>();
    if (args.contains("glow_motion")) e.material.glow_motion = world::glow_motion_from_string(args["glow_motion"].get<std::string>()).value_or(e.material.glow_motion);
    e.material.glow_dip = args.value("glow_dip", e.material.glow_dip);
    e.material.glow_speed = args.value("glow_speed", e.material.glow_speed);
    e.material.glow_at_night = args.value("glow_at_night", e.material.glow_at_night);
    if (args.contains("casts_shadow")) e.material.casts_shadow = args["casts_shadow"].get<bool>();
    if (args.contains("translucency")) e.material.translucency = args["translucency"].get<float>();
    if (args.contains("through_color")) e.material.through_color = through_color_from(args["through_color"]);
    if (args.contains("glass")) e.material.glass = args["glass"].get<bool>();
    if (args.contains("refraction")) e.material.refraction = args["refraction"].get<float>();
    if (args.contains("alpha_cutoff")) e.material.alpha_cutoff = args["alpha_cutoff"].get<float>();
    if (args.contains("canopy")) e.material.canopy = args["canopy"].get<float>();
    if (args.contains("season")) e.material.season = world::season_turn_from_string(args["season"].get<std::string>()).value_or(e.material.season);
    if (args.contains("grime")) apply_grime(args["grime"], e.material.grime);
    if (args.contains("maps")) {
        if (std::string bad = apply_maps(args["maps"], e.material.maps); !bad.empty()) return bad;
    }
    if (std::string bad = apply_skin_and_eye(args, e.material); !bad.empty()) return bad;
    if (args.contains("visible")) e.visible = args["visible"].get<bool>();
    if (args.contains("body")) {
        e.body = world::body_from_string(args["body"].get<std::string>()).value_or(e.body);
    }
    if (args.contains("mass")) e.mass = args["mass"].get<float>();
    if (args.contains("collision")) {
        e.collision = world::collision_from_string(args["collision"].get<std::string>()).value_or(e.collision);
    }
    if (e.shape == world::Shape::kit && (args.contains("shape") || args.contains("kit"))) {
        if (e.kit.empty()) {
            return "shape kit needs a kit: give kit, e.g. \"house\" (list_kits shows them)";
        }
        if (state.scene.find_kit(e.kit) == nullptr) {
            return "no kit named \"" + e.kit + "\"; list_kits shows them, create_kit makes one";
        }
    }
    // Only a change of shape or file needs the file: an entity whose file
    // failed to load can still be moved, renamed or hidden.
    if (e.shape == world::Shape::mesh && (args.contains("shape") || args.contains("mesh"))) {
        if (e.mesh.empty()) {
            return "shape mesh needs a file: give mesh, e.g. \"assets/rock.glb\"";
        }
        if (e.mesh.size() > world::k_max_mesh_path_bytes) {
            return "the mesh path is too long";
        }
        if (state.meshes == nullptr) {
            return "meshes cannot be imported in this editor";
        }
        const MeshLibrary::Loaded loaded = state.meshes->load(e.mesh);
        if (loaded.mesh == nullptr) {
            return loaded.error;
        }
        // A new file brings its look, under what the arguments give (giving
        // the same file again keeps the look the entity has).
        if (e.mesh != mesh_before) {
            // (What the old file said it was made of goes for what the new one says; one that says
            // nothing leaves it, as it leaves what a person said: they may have said the same.)
            const MeshLibrary::Mesh* old = mesh_before.empty() ? nullptr : state.meshes->find_normalized(mesh_before);
            const bool says = loaded.mesh->material && loaded.mesh->material->surface != world::Surface::standard;
            if (!args.contains("surface") && says && old != nullptr && old->material && old->material->surface == e.material.surface) {
                e.material.surface = world::Surface::standard;
            }
            leave_file_surface(old, e.material, args);
            take_file_look(*loaded.mesh, e.material, args);
        }
    }
    if (args.contains("rope")) {
        const Json& p = args["rope"];
        // (Its ends are tied last: where they are is asked of its place and `end` as given.)
        for (const bool start : {true, false}) {
            const char* const key = start ? "tie_start" : "tie_end";
            if (!p.contains(key)) continue;
            if (std::string why = tie_rope(p[key], e, start, state); !why.empty()) return "rope " + std::string(key) + ": " + why;
        }
    }
    if (args.contains("character")) {
        if (std::string bad = apply_character(args["character"], e, state); !bad.empty()) return bad;
    }
    if (args.contains("parts")) {
        if (std::string bad = apply_parts(args["parts"], e, state); !bad.empty()) return bad;
    }
    return {};
}

// How far up an entity goes for its lowest point to be at its position's
// height, as it is turned and sized: a mesh by its file's box (its corners
// turned), a cube or sphere by its form; others (planes, kits, decals,
// cloth hanging from its origin) not at all.
double standing_lift(const Entity& e, const EditorState& state) {
    Vec3 lo{0.0f, 0.0f, 0.0f}, hi{0.0f, 0.0f, 0.0f};
    if (e.shape == world::Shape::mesh) {
        const MeshLibrary::Mesh* m = state.meshes != nullptr ? state.meshes->find_normalized(e.mesh) : nullptr;
        if (m == nullptr || m->box_min.x > m->box_max.x) return 0.0;
        lo = m->box_min;
        hi = m->box_max;
    } else if (e.shape == world::Shape::cube || e.shape == world::Shape::sphere) {
        lo = {-0.5f, -0.5f, -0.5f};
        hi = {0.5f, 0.5f, 0.5f};
    } else {
        return 0.0;
    }
    float lowest = 0.0f;
    bool first = true;
    for (int c = 0; c < 8; ++c) {
        const Vec3 corner{(c & 1) ? hi.x : lo.x, (c & 2) ? hi.y : lo.y, (c & 4) ? hi.z : lo.z};
        const Vec3 sized{corner.x * e.transform.scale.x, corner.y * e.transform.scale.y, corner.z * e.transform.scale.z};
        const float y = rotate(e.transform.rotation, sized).y;
        lowest = first ? y : std::min(lowest, y);
        first = false;
    }
    return -static_cast<double>(lowest);
}

// The mirror a placed mesh or breakable kit is by its look: one flat pane of polished metal whose material's
// name in its file says it is a mirror. None: it is not, or it faces neither its own z nor up.
std::optional<world::Mirror> mirror_of(const Entity& e, const EditorState& state) {
    if (state.meshes == nullptr) return std::nullopt;
    const world::Material* look = nullptr;
    const std::string* file = nullptr;
    Vec3 scale{1.0f, 1.0f, 1.0f}, moved{};
    if (e.shape == world::Shape::mesh) {
        look = &e.material;
        file = &e.mesh;
    } else if (e.shape == world::Shape::kit) {
        const world::Kit* kit = state.scene.find_kit(e.kit);
        if (kit == nullptr || !kit->breakable) return std::nullopt;
        const auto uncut = std::find_if(kit->pieces.begin(), kit->pieces.end(), [](const world::KitPiece& p) { return p.whole; });
        if (uncut == kit->pieces.end() || uncut->shape != world::Shape::mesh || !(uncut->transform.rotation == Quat{})) return std::nullopt;
        look = &uncut->material;
        file = &uncut->mesh;
        scale = uncut->transform.scale;
        moved = {static_cast<float>(uncut->transform.position.x), static_cast<float>(uncut->transform.position.y),
                 static_cast<float>(uncut->transform.position.z)};
    }
    if (look == nullptr || look->glass || look->metallic < 0.9f || look->roughness > 0.08f ||
        !look->maps.roughness.empty() || !look->maps.roughness_metal.empty()) {
        return std::nullopt;
    }
    const MeshLibrary::Mesh* m = state.meshes->find_normalized(*file);
    if (m == nullptr || !m->named_mirror || !m->parts.empty() || !(m->box_min.x <= m->box_max.x)) return std::nullopt;
    const auto times = [&](const Vec3& v) { return Vec3{v.x * scale.x + moved.x, v.y * scale.y + moved.y, v.z * scale.z + moved.z}; };
    const Vec3 from = times(m->box_min), to = times(m->box_max); // (a mirrored one: the ends change over)
    const Vec3 lo{std::min(from.x, to.x), std::min(from.y, to.y), std::min(from.z, to.z)}, hi{std::max(from.x, to.x), std::max(from.y, to.y), std::max(from.z, to.z)};
    const Vec3 size = hi - lo, middle = (lo + hi) * 0.5f;
    const auto thin = [](float t, float a, float b) { return t <= 0.12f * std::min(a, b) && std::min(a, b) >= 0.01f && std::max(a, b) <= 1000.0f; };
    world::Mirror out;
    out.on = true;
    out.width = size.x;
    if (thin(size.z, size.x, size.y)) {
        out.height = size.y;
        out.offset = {middle.x, middle.y, hi.z};
    } else if (thin(size.y, size.x, size.z)) {
        out.facing = world::MirrorFacing::up;
        out.height = size.z;
        out.offset = {middle.x, hi.y, middle.z};
    } else {
        return std::nullopt;
    }
    const float far_off = std::max({std::fabs(out.offset.x), std::fabs(out.offset.y), std::fabs(out.offset.z)});
    return far_off <= 100.0f ? std::optional(out) : std::nullopt;
}

// An entity from create arguments, or what is wrong with them.
std::string new_entity(const Json& args, EditorState& state, Entity& out) {
    out = Entity{};
    if (std::string error = apply_fields(args, out, state); !error.empty()) {
        return error;
    }
    if (!args.contains("mirror")) {
        if (const std::optional<world::Mirror> own = mirror_of(out, state)) out.mirror = *own;
    }
    if (out.name.empty()) {
        std::string base = world::to_string(out.shape);
        if (out.shape == world::Shape::mesh) {
            base = utf8_stem(out.mesh);
        } else if (out.shape == world::Shape::kit) {
            base = out.kit;
        }
        out.name = base + " " + std::to_string(state.scene.next_id());
    }
    return {};
}

Json lighting_json(const world::Lighting& l) {
    return {{"sun_elevation_degrees", l.sun_elevation_degrees},
            {"sun_azimuth_degrees", l.sun_azimuth_degrees},
            {"sun_color", vec3_json(l.sun_color)},
            {"sun_intensity", l.sun_intensity},
            {"sky_color", vec3_json(l.sky_color)},
            {"ground_color", vec3_json(l.ground_color)},
            {"ambient_intensity", l.ambient_intensity},
            {"exposure", l.exposure},
            {"eclipse", l.eclipse}};
}

const char* to_string(render::DebugView v) {
    switch (v) {
    case render::DebugView::lit: return "lit";
    case render::DebugView::clusters: return "clusters";
    case render::DebugView::lod_levels: return "lod_levels";
    case render::DebugView::triangles: return "triangles";
    case render::DebugView::voxels: return "voxels";
    case render::DebugView::lighting: return "lighting";
    case render::DebugView::far_woods: return "far_woods";
    case render::DebugView::diffuse_light: return "diffuse_light";
    case render::DebugView::specular_light: return "specular_light";
    case render::DebugView::bounce_light: return "bounce_light";
    case render::DebugView::shadow_search: return "shadow_search";
    case render::DebugView::shadow_filter: return "shadow_filter";
    }
    return "lit";
}

render::DebugView debug_view_from(const std::string& name) {
    for (const auto v : {render::DebugView::lit, render::DebugView::clusters,
                         render::DebugView::lod_levels, render::DebugView::triangles,
                         render::DebugView::voxels, render::DebugView::lighting,
                         render::DebugView::far_woods, render::DebugView::diffuse_light,
                         render::DebugView::specular_light, render::DebugView::bounce_light,
                         render::DebugView::shadow_search, render::DebugView::shadow_filter}) {
        if (name == to_string(v)) return v;
    }
    return render::DebugView::lit;
}

Json render_settings_json(const EditorState& state) {
    const render::RenderStats& s = state.scene_stats;
    return {{"lod_error_pixels", state.render_settings.lod_error_pixels},
            {"debug_view", to_string(state.render_settings.debug_view)},
            {"gpu_culling", state.render_settings.gpu_culling},
            {"occlusion_culling", state.render_settings.occlusion_culling},
            {"mesh_shaders", state.render_settings.mesh_shaders},
            {"antialiasing", state.render_settings.antialiasing},
            {"specular_antialiasing", state.render_settings.specular_antialiasing},
            {"voxel_world", state.render_settings.voxel_world},
            {"voxel_ms_per_frame", state.render_settings.voxel_ms_per_frame},
            {"voxel_far_field", state.render_settings.voxel_far_field},
            {"far_field_distance", state.render_settings.far_field_distance},
            {"far_field_max_radius", state.render_settings.far_field_max_radius},
            {"far_field_shadows", state.render_settings.far_field_shadows},
            {"planar_reflections", state.render_settings.planar_reflections},
            {"planar_reflection_scale", state.render_settings.planar_reflection_scale},
            {"planar_reflection_distance", state.render_settings.planar_reflection_distance},
            {"planar_reflection_far", state.render_settings.planar_reflection_far},
            {"planar_water", state.render_settings.planar_water},
            {"planar_water_scale", state.render_settings.planar_water_scale},
            {"planar_water_distance", state.render_settings.planar_water_distance},
            {"planar_water_far", state.render_settings.planar_water_far},
            {"planar_water_cone", state.render_settings.planar_water_cone},
            {"planar_water_foliage", state.render_settings.planar_water_foliage},
            {"shadows", state.render_settings.shadows},
            {"shadow_pages_per_frame", state.render_settings.shadow_pages_per_frame},
            {"gi", state.render_settings.gi},
            {"gi_bricks_per_frame", state.render_settings.gi_bricks_per_frame},
            {"gi_ms_per_frame", state.render_settings.gi_ms_per_frame},
            {"gi_smooth_cones", state.render_settings.gi_smooth_cones},
            {"smooth_reflections", state.render_settings.smooth_reflections},
            {"reflections", state.render_settings.reflections},
            {"screen_space_reflections", state.render_settings.screen_space_reflections},
            {"glossy_reflections", state.render_settings.glossy_reflections},
            {"glass_reflections", state.render_settings.glass_reflections},
            {"glass_back_walls", state.render_settings.glass_back_walls},
            {"ambient_occlusion", state.render_settings.ambient_occlusion},
            {"ambient_occlusion_radius", state.render_settings.ambient_occlusion_radius},
            {"near_light", state.render_settings.near_light},
            {"near_light_strength", state.render_settings.near_light_strength},
            {"half_size_bounce", state.render_settings.half_size_bounce},
            {"contact_shadows", state.render_settings.contact_shadows},
            {"contact_shadow_length", state.render_settings.contact_shadow_length},
            {"shadow_softness", state.render_settings.shadow_softness},
            {"shadow_edge_pixels", state.render_settings.shadow_edge_pixels},
            {"foliage", state.render_settings.foliage},
            {"foliage_distance", state.render_settings.foliage_distance},
            {"assemblies", state.render_settings.assemblies},
            {"assembly_reach", state.render_settings.assembly_reach},
            {"grass_shade", state.render_settings.grass_shade},
            {"far_grass", state.render_settings.far_grass},
            {"character_occlusion", state.render_settings.character_occlusion},
            {"gi_characters", state.render_settings.gi_characters},
            {"glow_light", state.render_settings.glow_light},
            {"subsurface_scattering", state.render_settings.subsurface_scattering},
            {"skin_relief", state.render_settings.skin_relief},
            {"local_lights", state.render_settings.local_lights},
            {"light_occlusion", state.render_settings.light_occlusion},
            {"local_shadows", state.render_settings.local_shadows},
            {"local_shadow_faces_per_frame", state.render_settings.local_shadow_faces_per_frame},
            {"local_shadow_small_texels", state.render_settings.local_shadow_small_texels},
            {"water", state.render_settings.water},
            {"particles", state.render_settings.particles},
            {"physical_sky", state.render_settings.physical_sky},
            {"aerial_distance", state.render_settings.aerial_distance},
            {"glass", state.render_settings.glass},
            {"air_light", state.render_settings.air_light},
            {"air_light_distance", state.render_settings.air_light_distance},
            {"air_dust", state.render_settings.air_dust},
            {"auto_exposure", state.render_settings.auto_exposure},
            {"exposure_compensation", state.render_settings.exposure_compensation},
            {"exposure_min", state.render_settings.exposure_min},
            {"exposure_max", state.render_settings.exposure_max},
            {"exposure_dark", state.render_settings.exposure_dark},
            {"exposure_bright", state.render_settings.exposure_bright},
            {"exposure_speed_up", state.render_settings.exposure_speed_up},
            {"exposure_speed_down", state.render_settings.exposure_speed_down},
            {"bloom", state.render_settings.bloom},
            {"bloom_strength", state.render_settings.bloom_strength},
            {"local_exposure", state.render_settings.local_exposure},
            {"local_exposure_highlights", state.render_settings.local_exposure_highlights},
            {"local_exposure_shadows", state.render_settings.local_exposure_shadows},
            {"grime", state.render_settings.grime},
            {"night_vision", state.render_settings.night_vision},
            {"tone_mapper", render::k_tone_mapper_names[static_cast<u32>(state.render_settings.tone_mapper) % render::k_tone_mapper_count]},
            {"colour_filter", render::k_colour_filter_names[static_cast<u32>(state.render_settings.colour_filter) % render::k_colour_filter_count]},
            {"colour_filter_strength", state.render_settings.colour_filter_strength},
            {"tone_white", state.render_settings.tone_white},
            {"tone_contrast", state.render_settings.tone_contrast},
            {"tone_saturation", state.render_settings.tone_saturation},
            {"tone_toe", state.render_settings.tone_toe},
            {"grade_temperature", state.render_settings.grade_temperature},
            {"grade_tint", state.render_settings.grade_tint},
            {"grade_lift", vec3_json(state.render_settings.grade_lift)},
            {"grade_gamma", vec3_json(state.render_settings.grade_gamma)},
            {"grade_gain", vec3_json(state.render_settings.grade_gain)},
            {"vignette", state.render_settings.vignette},
            {"vignette_start", state.render_settings.vignette_start},
            {"film_grain", state.render_settings.film_grain},
            {"depth_of_field", state.render_settings.depth_of_field},
            {"dof_focus", state.render_settings.dof_focus},
            {"dof_range", state.render_settings.dof_range},
            {"dof_falloff", state.render_settings.dof_falloff},
            {"dof_blur", state.render_settings.dof_blur},
            {"hdr_output", state.render_settings.hdr_output},
            {"hdr_paper_white_nits", state.render_settings.hdr_paper_white_nits},
            {"hdr_peak_nits", state.render_settings.hdr_peak_nits},
            {"clouds", state.render_settings.clouds},
            {"cloud_steps", state.render_settings.cloud_steps},
            {"cloud_shadows", state.render_settings.cloud_shadows},
            {"lightning", state.render_settings.lightning},
            {"precipitation", state.render_settings.precipitation},
            {"wet_surfaces", state.render_settings.wet_surfaces},
            {"wind_distance", state.render_settings.wind_distance},
            {"grow_pixels", state.render_settings.grow_pixels},
            {"supersampling", state.render_settings.supersampling},
            {"multisampling", state.render_settings.multisampling},
            {"multisampling_surfaces", state.render_settings.multisampling_surfaces},
            {"multisampling_samples", state.render_settings.multisampling_samples},
            {"multisampling_hair_layers", state.render_settings.multisampling_hair_layers},
            {"wind_shadow_pages_per_frame", state.render_settings.wind_shadow_pages_per_frame},
            {"giant_shadow_pages_per_frame", state.render_settings.giant_shadow_pages_per_frame},
            {"weather_cover", state.render_settings.weather_cover},
            {"wet_shores", state.render_settings.wet_shores},
            {"water_shoaling", state.render_settings.water_shoaling},
            {"water_breakers", state.render_settings.water_breakers},
            {"water_chop", state.render_settings.water_chop},
            {"water_ripples", state.render_settings.water_ripples},
            {"water_wakes", state.render_settings.water_wakes},
            {"water_shafts", state.render_settings.water_shafts},
            {"water_specks", state.render_settings.water_specks},
            {"water_line", state.render_settings.water_line},
            {"water_foam_pictures", state.render_settings.water_foam_pictures},
            {"water_parts_off", state.render_settings.water_parts_off},
            {"last_frame",
             {{"instances", s.instances}, {"draws", s.draws}, {"post_draws", s.post_draws}, {"multisampled", s.multisampled}, {"samples", s.samples},
              {"clusters", s.clusters},
              {"triangles", s.triangles}, {"from_gpu", s.from_gpu},
              {"occluded_instances", s.occluded_instances},
              {"occluded_clusters", s.occluded_clusters}, {"overflow", s.overflow},
              {"materials", s.materials}, {"decals", s.decals}, {"decal_overflow", s.decal_overflow},
              {"lights", s.lights}, {"light_overflow", s.light_overflow}, {"lamps_in_view", s.light_lamps},
              {"lights_merged", s.lights_merged}, {"lights_hidden", s.lights_hidden},
              {"lamp_boxes",
               {{"binned", s.lights_boxed}, {"hidden", s.lights_box_hidden}, {"untried", s.lights_box_untried}, {"known", s.lamp_boxes_known},
                {"faces_read", s.lamp_faces_read}, {"refused", s.lamp_readings_refused}, {"forgets", s.lamp_box_forgets},
                {"measured", s.lamp_faces_measured}}},
              {"planar_reflection", s.planar_reflection},
              {"planar_reflector", s.planar_reflector},
              {"planar_water", s.planar_water},
              {"glass", s.glass},
              {"air_light", s.air_light},
              {"particles",
               {{"alive", s.particles}, {"born", s.particles_born}, {"dropped", s.particles_dropped},
                {"cut", s.particles_cut}, {"drawn", s.particles_drawn}, {"traced", s.particles_traced},
                {"hits", s.particles_hits}, {"casts", s.particles_casts}, {"untraced", s.particles_untraced}}},
              {"lamp_shadows",
               {{"lights", s.local_shadows}, {"drawn", s.local_shadow_drawn}, {"culls", s.local_shadow_culls},
                {"waiting", s.local_shadow_waiting},
                {"tiles", s.local_shadow_tiles},
                {"small", s.local_shadow_small},
                {"no_room", s.local_shadow_no_room}}},
              {"cells",
               {{"count", s.cells}, {"changed", s.cells_changed}, {"whole", s.cells_whole}, {"past", s.cells_past},
                {"held", s.cells_held}, {"split", s.cells_split}, {"looked", s.cells_looked},
                {"renewed", s.cells_renewed}}},
              {"streaming",
               {{"pool_bytes", s.pool_bytes}, {"pool_used_bytes", s.pool_used_bytes},
                {"resident_groups", s.resident_groups}, {"total_groups", s.total_groups},
                {"streamed_in", s.streamed_in}, {"streamed_bytes", s.streamed_bytes},
                {"budget_bytes", s.stream_budget_bytes}, {"evicted", s.evicted}, {"waiting", s.waiting}}},
              {"textures",
               {{"count", s.textures}, {"bytes", s.texture_bytes}, {"streamed_bytes", s.texture_stream_bytes},
                {"changing", s.textures_changing}, {"feedback", s.texture_feedback}}},
              {"voxels",
               {{"bricks", s.voxel_bricks}, {"capacity", s.voxel_capacity}, {"pending", s.voxel_pending},
                {"built", s.voxel_built}, {"missing", s.voxel_missing}, {"overflow", s.voxel_overflow},
                {"cpu_ms", s.voxel_cpu_ms}, {"rebuilds", s.voxel_rebuilds}, {"waiting", s.voxel_waiting},
                {"building", s.voxel_building}, {"changes", s.voxel_changes}, {"marked", s.voxel_marked},
                {"owed", s.voxel_owed}, {"looks", s.voxel_looks},
                {"shift_ms", s.voxel_shift_ms}, {"changes_ms", s.voxel_changes_ms}, {"find_ms", s.voxel_find_ms},
                {"bricks_ms", s.voxel_bricks_ms}, {"begun_here", s.voxel_begun_here},
                {"begun_rescued", s.voxel_begun_rescued}, {"partial", s.voxel_partial},
                {"stalled_ms", s.voxel_stalled_ms}, {"handoff_ms", s.voxel_handoff_ms}}},
              {"far_field", {{"on", s.far_field}, {"culled", s.far_culled}}},
              {"shadows",
               {{"on", s.shadows}, {"pages", s.shadow_pages}, {"capacity", s.shadow_capacity},
                {"drawn", s.shadow_drawn}, {"swayed", s.shadow_swayed}, {"giant", s.shadow_giant}, {"waiting", s.shadow_waiting}, {"behind", s.shadow_behind}, {"missing", s.shadow_missing},
                {"draws", s.shadow_draws}, {"giants", s.shadow_skin_tracked}, {"giant_joints_moved", s.shadow_skin_moved},
                {"soft_reach", s.shadow_soft_reach},
                {"previous", s.shadow_previous}, {"current_weight", s.shadow_current_weight}}},
              {"gi",
               {{"on", s.gi}, {"lit", s.gi_lit}, {"cleared", s.gi_cleared}, {"waiting", s.gi_waiting},
                {"allowed", s.gi_allowed}, {"ms_per_brick", s.gi_ms_per_brick}, {"fixed_ms", s.gi_fixed_ms}, {"lamps", s.gi_lamps},
                {"glowing", s.glowing}, {"glow_lights", s.glow_lights},
                {"bodies", s.gi_bodies}}},
              {"reflections", {{"voxel", s.reflections}, {"screen", s.screen_reflections}, {"glossy", s.glossy_reflections}, {"glass_back_walls", s.glass_back_walls}}},
              {"ambient_occlusion", s.ambient_occlusion},
              {"near_light", s.near_light},
              {"half_size_bounce", s.half_size_bounce},
              {"sun_pass", s.sun_pass},
              {"people_pass", s.people_pass},
              {"people_pixels", s.people_pixels},
              {"open_pass", s.open_pass},
              {"edge_pass", s.edge_pass},
              {"edge_room", s.edge_room},
              {"contact_shadows", s.contact_shadows},
              {"subsurface_scattering", s.subsurface_scattering},
              {"skin_relief", {{"triangles", s.relief_triangles}, {"clusters", s.relief_clusters},
                               {"plain", s.relief_plain}, {"step", s.relief_step}}},
              {"occluders", s.occluders},
              {"foliage", {{"kinds", s.foliage_kinds}, {"grown", s.foliage_grown}, {"wanted", s.foliage_wanted},
                           {"room", s.foliage_room},
                           {"ground_waiting", s.foliage_ground_waiting}, {"thin", s.foliage_thin}}},
              {"assemblies", {{"plants", s.assembly_plants}, {"parts", s.assembly_parts}, {"wanted", s.assembly_wanted}}},
              {"water", {{"triangles", s.water_triangles}, {"dropped", s.water_dropped}, {"overflow", s.water_overflow},
                         {"broken_lakes", state.water_broken_lakes}, {"underwater", s.underwater},
                         {"swell", state.water_swell},
                         {"sim", {{"steps", s.water_sim_steps}, {"cells", s.water_sim_cells}, {"behind", s.water_sim_behind}}}}},
              {"exposure",
               {{"auto", s.auto_exposure},
                {"multiplier", s.exposure},
                {"measured", s.exposure_measured},
                {"scene_stops", s.scene_stops},
                {"bright_stops", std::isfinite(s.bright_stops) ? Json(s.bright_stops) : Json(nullptr)},
                {"outside_stops", std::isfinite(s.outside_stops) ? Json(s.outside_stops) : Json(nullptr)},
                {"bins", s.exposure_bins},
                {"bloom", s.bloom},
                {"local", s.local_exposure}}},
              {"hdr",
               {{"on", s.hdr},
                {"peak_nits", s.hdr_peak_nits},
                {"paper_white_nits", s.hdr_paper_white_nits},
                {"screen_hdr", state.display.hdr_capable},
                {"screen_peak_nits", state.display.peak_nits},
                {"screen_full_frame_nits", state.display.full_frame_nits}}},
              {"sky",
               {{"on", s.sky},
                {"physical", s.physical_sky},
                {"clouds", s.clouds},
                {"cloud_shadows", s.cloud_shadows},
                {"lightning", s.lightning},
                {"falling", s.falling},
                {"wet_surfaces", s.wet_surfaces},
                {"weather_cover", s.weather_cover}, {"air_shelter", s.air_shelter}, {"wet_shores", s.water_shore}, {"water_bed", s.water_bed}, {"water_lips", s.water_lips}, {"water_line", s.water_line}, {"water_chop", s.water_chop}, {"water_ripples", s.water_ripples}, {"water_wakes", s.water_wakes}, {"water_sea_ice", s.water_sea_ice},
                 {"cover_bodies", s.weather_cover_bodies}}}}}};
}

Json camera_json(const EditorCamera& c) {
    return {{"position", dvec3_json(c.position)},
            {"yaw", c.yaw_degrees},
            {"pitch", c.pitch_degrees},
            {"vertical_fov_degrees", c.vertical_fov_degrees},
            {"fly_speed", c.speed}};
}

const char* const k_ids_exhausted =
    "every entity id has been used (the scene's next id is at the limit, 2^52 - 1); no more "
    "entities can be added";

// Replaces the whole scene, undoably (new_scene, load_scene, open_world).
// Each side keeps its scene with what a streamed world knew of it
// (`after_memo`: the next scene's, when it is a world's). Undo and redo
// keep the side they leave as it is then (with streaming's loads and
// unloads, which are not in the history, and its bookkeeping now), so the
// scene and the bookkeeping put back always match each other and the files.
void swap_scene(EditorState& state, world::Scene next, CommandContext& context,
                std::shared_ptr<const WorldStreaming::Memo> after_memo = nullptr) {
    struct Side {
        world::Scene scene;
        u64 generation = 0;
        std::shared_ptr<const WorldStreaming::Memo> memo;
    };
    WorldStreaming* world = state.world;
    // Only the scene it put there is kept: one a script put there since
    // (outside the history) is not this side's.
    const auto leave = [&state, world](Side& side) {
        if (state.scene_generation != side.generation) return;
        // Kept as authored: never the dents of simulating (they would come back for good).
        const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
        side.memo = world != nullptr && world->active(state.scene_generation) ? world->memo(state.scene) : nullptr;
        side.scene = state.scene;
        side.generation = state.scene_generation;
    };
    const auto enter = [&state, world](const Side& side) {
        state.scene = side.scene;
        state.scene_generation = side.generation;
        state.selected = 0;
        state.placed_pick.reset();
        if (side.memo != nullptr) {
            world->restore(*side.memo, state.scene);
        }
        follow_destruction(state);
        follow_run_settings(state);
    };
    auto before = std::make_shared<Side>();
    before->generation = state.scene_generation;
    leave(*before);
    auto after = std::make_shared<Side>(Side{std::move(next), state.next_scene_generation++, std::move(after_memo)});
    enter(*after);
    // Not guarded: a swap replaces whatever scene is there, and restores the
    // generation its neighbours in the history were recorded against.
    context.record({[leave, enter, before, after] {
                        leave(*after);
                        enter(*before);
                    },
                    [leave, enter, before, after] {
                        leave(*before);
                        enter(*after);
                    }});
}

// One spelling per file, as entities made in the editor have.
void normalize_meshes(world::Scene& scene) {
    std::vector<EntityId> mesh_ids;
    for (const Entity& e : scene.entities()) {
        if (!e.mesh.empty()) mesh_ids.push_back(e.id);
    }
    for (const EntityId id : mesh_ids) {
        Entity* e = scene.modify(id);
        e->mesh = MeshLibrary::normalize(e->mesh);
    }
    for (world::Kit& kit : scene.kits) {
        world::each_piece(kit, [](world::KitPiece& p) {
            if (!p.mesh.empty()) p.mesh = MeshLibrary::normalize(p.mesh);
        });
    }
    for (world::Prefab& prefab : scene.prefabs) {
        for (world::Entity& part : prefab.parts) {
            if (!part.mesh.empty()) part.mesh = MeshLibrary::normalize(part.mesh);
        }
    }
    for (world::ScatterLayer& layer : scene.scatter) {
        for (world::ScatterItem& i : layer.items) {
            if (!i.mesh.empty()) i.mesh = MeshLibrary::normalize(i.mesh);
        }
    }
    for (world::PersonLook& look : scene.person_looks) look.mesh = MeshLibrary::normalize(look.mesh);
    if (!scene.character_animations().empty()) {
        std::vector<world::CharacterAnimations> lists = scene.character_animations();
        MeshLibrary::normalize_animations(lists);
        if (lists != scene.character_animations()) scene.set_character_animations(std::move(lists));
    }
}

// The mesh files the scene's entities, kits, scatter and people draw (normalized, once each).
// `looks_and_kits` false: without its person looks' and its kits' (a world's save adds its own looks' and kits': a mod's are not its to list).
// A person's entity is not asked: it draws its look's mesh, and whether it is in the scene is only where the camera is.
std::vector<std::string> meshes_used(const world::Scene& scene, bool looks_and_kits = true) {
    std::vector<std::string> out;
    for (const Entity& e : scene.entities()) {
        if (e.shape == world::Shape::mesh && e.person == 0) out.push_back(MeshLibrary::normalize(e.mesh));
    }
    if (looks_and_kits) {
        for (const world::Kit& kit : scene.kits) {
            world::each_piece(kit, [&out](const world::KitPiece& p) {
                if (p.shape == world::Shape::mesh) out.push_back(MeshLibrary::normalize(p.mesh));
            });
        }
    }
    for (const world::Prefab& prefab : scene.prefabs) { // (placed later, imported on open all the same)
        for (const Entity& part : prefab.parts) {
            if (part.shape == world::Shape::mesh) out.push_back(MeshLibrary::normalize(part.mesh));
        }
    }
    for (const world::ScatterLayer& layer : scene.scatter) {
        for (const world::ScatterItem& i : layer.items) {
            if (i.shape == world::Shape::mesh) out.push_back(MeshLibrary::normalize(i.mesh));
        }
    }
    for (const world::PersonLook& look : scene.person_looks) {
        if (looks_and_kits) out.push_back(MeshLibrary::normalize(look.mesh));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// A mesh on its way in the background (MeshLibrary::load_later).
// A file whole as a kit's pieces: one for each of its materials (MeshLibrary::whole_file_paths).
Json pieces_of_file(const std::vector<std::string>& paths, float sway) {
    const bool taken = std::any_of(paths.begin(), paths.end(), [](const std::string& path) { return path.ends_with("|whole"); });
    Json pieces = Json::array();
    for (const std::string& path : paths) {
        const usize bar = path.find('|');
        Json made{{"name", bar != std::string::npos ? path.substr(bar + 1) : taken ? std::string("unnamed") : std::string("whole")},
                  {"mesh", path}};
        if (sway > 0.0f) made["sway"] = sway;
        pieces.push_back(std::move(made));
    }
    return pieces;
}

// `name`'s kit as it is now, and where it is (KitChange's before or after).
std::optional<world::Kit> kit_copy(const world::Scene& scene, const std::string& name) {
    const world::Kit* k = scene.find_kit(name);
    return k != nullptr ? std::optional<world::Kit>(*k) : std::nullopt;
}

// The kit that is this file whole, whoever made it and whatever its pieces look like now: "" when none is.
std::string kit_of_file(const world::Scene& scene, const std::vector<std::string>& paths) {
    for (const world::Kit& k : scene.kits) {
        const auto same = [](const world::KitPiece& p, const std::string& path) {
            return p.shape == world::Shape::mesh && p.mesh == path && p.transform == world::Transform{};
        };
        if (std::equal(k.pieces.begin(), k.pieces.end(), paths.begin(), paths.end(), same)) return k.name;
    }
    return {};
}

// "maple" of "trees/maple.assembly", no longer than a name may be with a number after it.
std::string file_stem(const std::string& path) {
    const usize slash = path.rfind('/');
    std::string stem = slash == std::string::npos ? path : path.substr(slash + 1);
    if (const usize dot = stem.rfind('.'); dot != std::string::npos && dot > 0) stem.resize(dot);
    usize most = std::min<usize>(stem.size(), world::k_max_name_bytes - 24);
    while (most > 0 && most < stem.size() && (static_cast<unsigned char>(stem[most]) & 0xC0) == 0x80) --most; // (whole letters)
    stem.resize(most);
    return stem.empty() ? std::string("asset") : stem;
}

} // namespace
Json loading_json(const std::string& path, const MeshLibrary::Loading& l) {
    Json out{{"path", path}, {"seconds", l.seconds}, {"meshes_made", l.meshes_made}};
    if (l.meshes > 0) out["meshes"] = l.meshes;
    return out;
}
namespace {

// Imports each file not imported yet; returns the ones that failed (at most 100).
Json import_meshes(EditorState& state, const std::vector<std::string>& paths) {
    Json errors = Json::array();
    if (state.meshes == nullptr) {
        return errors;
    }
    for (const std::string& path : paths) {
        if (const MeshLibrary::Mesh* there = state.meshes->find(path); there != nullptr && !there->resting) continue; // (resting: woken now)
        const MeshLibrary::Loaded m = state.meshes->load(path);
        if (m.mesh == nullptr && errors.size() < 100) {
            errors.push_back({{"path", path}, {"error", m.error}});
        }
    }
    return errors;
}

Json streaming_json(const WorldStreaming& w, const FarGround* far, const ScatterPlacer* scatter, const MeshKeeper* keeper) {
    const StreamingSettings& k = w.settings;
    Json out = {{"load_radius", k.load_radius},           {"unload_margin", k.unload_margin},
                {"entities_per_frame", k.entities_per_frame}, {"reads_in_flight", k.reads_in_flight},
                {"unload_every", k.unload_every},
                {"unloads_per_frame", k.unloads_per_frame}};
    if (keeper != nullptr) out["mesh_rest_seconds"] = keeper->settings.on ? keeper->settings.rest_seconds : 0.0;
    if (far != nullptr) {
        out["far_radius_1"] = far->settings.radius[0];
        out["far_radius_2"] = far->settings.radius[1];
        // As used: level 1 at least load_radius + 5800 m, level 2 at least level 1.
        out["far_radius_used"] = {far->radius(1, w), far->radius(2, w)};
    }
    if (scatter != nullptr) {
        out["scatter_radius"] = scatter->radius;
    }
    return out;
}

// The world's meshes at rest and woken (mesh_keeper.h): null without a keeper.
Json meshes_kept_json(const EditorState& state) {
    if (state.keeper == nullptr || state.meshes == nullptr) return nullptr;
    const MeshKeeper::Stats k = state.keeper->stats(*state.meshes);
    return {{"imported", state.meshes->meshes().size()}, {"resting", k.resting}, {"waking", k.waking}, {"waiting", state.keeper->awaited()},
            {"rested", k.rested}, {"woken", k.woken}};
}

Json far_ground_json(const FarGround& far) {
    const FarGroundStats s = far.stats();
    Json levels = Json::array();
    for (usize l = 0; l < 2; ++l) {
        levels.push_back({{"files", s.files[l]},
                          {"loaded", s.loaded[l]},
                          {"meshes", s.meshes[l]},
                          {"building", s.building[l]},
                          {"drawn", s.drawn[l]}});
    }
    return {{"levels", std::move(levels)}, {"hidden", s.hidden}, {"reading", s.reading}, {"failed", s.failed}};
}

std::filesystem::path utf8_path(const std::string& path) { return path_from_utf8(path); }


// A pre-cut breakable file's pieces as a kit's (each mesh "file|object" imported now, so what is
// wrong is said here); none with why. Problems (pieces left out or off) go into `problems`.
std::optional<std::vector<world::KitPiece>> breakable_pieces(const std::string& file, MeshLibrary& meshes, bool reload,
                                                             Json& problems, std::string& why) {
    const geometry::BreakableFile read = geometry::read_breakable_gltf(utf8_path(file));
    if (!read.ok()) {
        why = read.error;
        return std::nullopt;
    }
    for (const std::string& p : read.problems) problems.push_back(p);
    if (read.pieces.size() > world::k_max_kit_pieces) {
        why = std::to_string(read.pieces.size()) + " pieces, more than a kit's " + std::to_string(world::k_max_kit_pieces);
        return std::nullopt;
    }
    std::vector<world::KitPiece> out;
    out.reserve(read.pieces.size());
    // (Every piece's mesh read from the file at once: 2000 pieces would be 2000 reads of it.)
    std::vector<std::string> names;
    names.reserve(read.pieces.size());
    for (const geometry::BreakablePiece& b : read.pieces) names.push_back(b.name);
    meshes.read_file_objects(file, names, reload);
    struct Forget {
        MeshLibrary& meshes;
        ~Forget() { meshes.forget_read(); }
    } forget{meshes};
    for (const geometry::BreakablePiece& b : read.pieces) {
        world::KitPiece p;
        // (Cut whole characters only: a cut through one is no UTF-8, which a scene cannot save.)
        usize keep = std::min(b.name.size(), world::k_max_name_bytes);
        while (keep > 0 && keep < b.name.size() && (static_cast<unsigned char>(b.name[keep]) & 0xC0) == 0x80) --keep;
        p.name = b.name.substr(0, keep);
        p.shape = world::Shape::mesh;
        p.mesh = file + "|" + b.name;
        if (p.mesh.size() > world::k_max_mesh_path_bytes) {
            why = b.name + ": the file's path and the object's name together are too long";
            return std::nullopt;
        }
        p.transform.position = {b.position.x, b.position.y, b.position.z};
        p.transform.rotation = b.rotation;
        p.transform.scale = b.scale;
        p.parent = b.parent == geometry::k_breakable_no_parent ? world::k_no_parent : b.parent;
        p.level = b.level;
        p.whole = b.whole;
        if (!b.whole && b.hull.size() >= 4) p.hull = b.hull;
        p.strength = b.strength;
        p.support = b.support;
        p.anchor = b.anchor;
        const MeshLibrary::Loaded m = reload ? meshes.reload(p.mesh) : meshes.load(p.mesh);
        if (m.mesh == nullptr) {
            why = m.error;
            return std::nullopt;
        }
        // Its file's look, and what it is made of as the file says (else as its look says: kept).
        take_file_look(*m.mesh, p.material, Json::object());
        if (const auto s = world::surface_from_string(b.material)) p.material.surface = *s;
        if (!b.whole && p.hull.empty()) problems.push_back(b.name + ": too few points for a collision hull (it will not be solid)");
        out.push_back(std::move(p));
    }
    return out;
}

// How a thing made of `surface` breaks (a cut kit's default): wood along its length, brick in
// courses, glass in shards, plaster and drywall to crumbs, metal in few pieces (it bends), the rest
// in chunks.
geometry::BreakStyle break_style_for(world::Surface surface) {
    switch (surface) {
    case world::Surface::wood:
    case world::Surface::foliage: return geometry::BreakStyle::grain;
    case world::Surface::brick: return geometry::BreakStyle::courses;
    case world::Surface::glass: return geometry::BreakStyle::shards;
    case world::Surface::plaster:
    case world::Surface::drywall: return geometry::BreakStyle::crumbs;
    case world::Surface::metal: return geometry::BreakStyle::few;
    default: return geometry::BreakStyle::chunks;
    }
}

// How a kit was cut from its file, if it was (its pieces' paths say).
std::optional<MeshLibrary::CutAsk> cut_of(const world::Kit& kit) {
    // (A kit made by hand whose panes of glass have their shards, shatter_glass_by_default, is not one.)
    if (kit.pieces.empty() || !kit.pieces.front().whole) return std::nullopt;
    for (const world::KitPiece& p : kit.pieces)
        if (p.shape == world::Shape::mesh && !p.whole) return MeshLibrary::cut_ask(p.mesh);
    return std::nullopt;
}

// A mesh file cut as asked, as a kit's pieces: the file uncut first (drawn while nothing has come
// loose), then each piece by its hulls and what it is made of (`surface` if given, else as its own
// material's name says). None with why; what is off with it goes into `problems`.
std::optional<std::vector<world::KitPiece>> cut_kit_pieces(MeshLibrary& meshes, MeshLibrary::CutAsk ask,
                                                           std::optional<world::Surface> surface, bool fresh, Json& problems,
                                                           std::string& why, bool stretched_cube = false, bool looks_anew = false) {
    const std::string most = "more than a kit's " + std::to_string(world::k_max_kit_pieces) + " pieces";
    // (Asked for more than a kit holds: said before the cut, not after it.)
    if (static_cast<u64>(ask.pieces) * (1 + ask.under) + 1 > world::k_max_kit_pieces) {
        why = std::to_string(ask.pieces) + " pieces with " + std::to_string(ask.under) + " under each could be " + most;
        return std::nullopt;
    }
    // (What a person said it is made of is what its inside shows.)
    if (surface && *surface != world::Surface::standard && !stretched_cube) ask.made_of = surface;
    // (Made in the background already, its pieces loaded: MeshLibrary::cut_later.)
    std::shared_ptr<const MeshLibrary::CutMade> made = fresh || looks_anew ? nullptr : meshes.ready_cut(ask);
    if (made == nullptr) made = meshes.cut(ask, fresh, why);
    if (made == nullptr) return std::nullopt;
    if (made->pieces.size() + 1 > world::k_max_kit_pieces) {
        why = "cut into " + std::to_string(made->pieces.size()) + " pieces, " + most;
        return std::nullopt;
    }
    std::vector<world::KitPiece> out;
    out.reserve(made->pieces.size() + 1);
    // `stretched_cube`: the box stands for a cube entity scaled to its size, so its pieces are of a cube of 1 m.
    const Vec3 box = stretched_cube ? MeshLibrary::box_size(made->ask.file).value_or(Vec3{1.0f, 1.0f, 1.0f}) : Vec3{1.0f, 1.0f, 1.0f};
    MeshLibrary::Loaded whole = meshes.load(made->ask.file);
    // (Read before the file was exported anew: it would change its shape as it breaks.)
    if (whole.mesh != nullptr && whole.mesh->stamp != made->ask.stamp) whole = meshes.reload(made->ask.file);
    if (whole.mesh == nullptr) {
        why = whole.error;
        return std::nullopt;
    }
    world::KitPiece uncut;
    uncut.name = "whole";
    uncut.shape = stretched_cube ? world::Shape::cube : world::Shape::mesh;
    uncut.mesh = stretched_cube ? std::string() : made->ask.file;
    uncut.whole = true;
    take_file_look(*whole.mesh, uncut.material, Json::object());
    if (surface) uncut.material.surface = *surface;
    const world::Surface of_all = uncut.material.surface;
    out.push_back(std::move(uncut));
    std::array<u32, 3> counted{};
    for (u32 i = 0; i < made->pieces.size(); ++i) {
        const MeshLibrary::CutMade::Piece& c = made->pieces[i];
        world::KitPiece p;
        const u32 level = std::min<u32>(c.level, 2);
        p.name = "L" + std::to_string(level) + "_" + std::to_string(counted[level]++);
        p.shape = world::Shape::mesh;
        p.mesh = MeshLibrary::cut_path(made->ask, i);
        if (p.mesh.size() > world::k_max_mesh_path_bytes) {
            why = "the file's path is too long for its pieces' names";
            return std::nullopt;
        }
        p.transform.position = {static_cast<double>(c.middle.x), static_cast<double>(c.middle.y), static_cast<double>(c.middle.z)};
        if (stretched_cube) {
            p.transform.position = {p.transform.position.x / box.x, p.transform.position.y / box.y, p.transform.position.z / box.z};
            p.transform.scale = {1.0f / box.x, 1.0f / box.y, 1.0f / box.z};
        }
        // (Pieces follow the uncut one: a parent's index moves up by one.)
        p.parent = c.parent == geometry::k_cut_no_parent ? world::k_no_parent : c.parent + 1;
        p.level = c.level;
        p.hull = c.hull;
        p.hull_parts = c.hull_parts;
        const MeshLibrary::Loaded m = fresh || looks_anew ? meshes.reload(p.mesh) : meshes.load(p.mesh); // (its look may be another now)
        if (m.mesh == nullptr) {
            why = m.error;
            return std::nullopt;
        }
        take_file_look(*m.mesh, p.material, Json::object());
        // (Named for its outside, the inside's look says the same.)
        p.material.surface = surface ? *surface : m.mesh->material && m.mesh->material->surface != world::Surface::standard ? m.mesh->material->surface : of_all;
        if (p.hull.empty()) problems.push_back(p.name + ": too few corners for a collision hull (it will not be solid)");
        out.push_back(std::move(p));
    }
    if (made->open_pieces > 0) {
        problems.push_back(std::to_string(made->open_pieces) + " of " + std::to_string(made->pieces.size()) +
                           " pieces could not be closed (the mesh has holes): they show into them");
    }
    return out;
}

// Pieces just cut from a file (each about its own middle, unturned), moved as the file is to stand: `fit`,
// a place, a turn and a size (a building piece fitted to its role, a cut one scaled).
void place_cut_pieces(std::vector<world::KitPiece>& pieces, const world::Transform& fit) {
    if (fit == world::Transform{}) return;
    for (world::KitPiece& p : pieces) {
        const Vec3 at{static_cast<float>(p.transform.position.x), static_cast<float>(p.transform.position.y),
                      static_cast<float>(p.transform.position.z)};
        // (And sized as it is: a wall cut short to fill a gap is the file scaled along its own axes.)
        const Vec3 turned = rotate(fit.rotation, Vec3{at.x * fit.scale.x, at.y * fit.scale.y, at.z * fit.scale.z});
        p.transform.position = fit.position + DVec3{static_cast<double>(turned.x), static_cast<double>(turned.y), static_cast<double>(turned.z)};
        p.transform.rotation = fit.rotation;
        p.transform.scale = fit.scale;
    }
}

// The seed of another way to cut what was asked.
MeshLibrary::CutAsk another_way(MeshLibrary::CutAsk ask, u32 n) {
    ask.seed += n * 7919u;
    return ask;
}

// The kits of a scene about to load whose files were exported anew since they were cut, cut again
// the same way (what they are made of kept where someone said it).
struct Recut {
    Json kits = Json::array();   // cut again, by name
    Json failed = Json::array(); // could not be: their pieces are missing ("name: why")
    std::set<std::string> gone;  // the old cuts' pieces, which no file gives any more
    void add_to(Json& result) const {
        if (!kits.empty()) result["kits_cut_again"] = kits;
        if (!failed.empty()) result["kits_not_cut_again"] = failed;
    }
};
// Gives a kit's pieces a look (not what they are made of) where theirs is `of`: what is of another (a window's
// glass in a wall) keeps its own. False: `look` is that already.
bool give_look(std::vector<world::KitPiece>& pieces, world::Material of, const world::Material& look) {
    const auto bare = [](world::Material m) {
        m.surface = world::Surface::standard;
        m.sway = 0.0f;
        return m;
    };
    of = bare(of);
    if (of == bare(look)) return false;
    world::Material unmapped = of; // (a file with no uvs: its pieces name no maps)
    unmapped.maps = {};
    for (world::KitPiece& p : pieces) {
        if (const world::Material own = bare(p.material); !(own == of) && !(own == unmapped)) continue;
        const world::Surface made_of = p.material.surface;
        p.material = look;
        p.material.surface = made_of;
    }
    return true;
}

Recut recut_kits(MeshLibrary& meshes, std::vector<world::Kit>& kits,
                 const std::function<void(const world::Kit& was, const world::Kit& now)>& changed = {}) {
    Recut out;
    MeshLibrary::forget_cuts(); // (the files as they are now)
    for (world::Kit& kit : kits) {
        std::optional<MeshLibrary::CutAsk> ask = cut_of(kit);
        if (!ask) continue;
        const u64 now = meshes.cut_stamp(ask->file);
        if (now == 0 || now == ask->stamp) continue; // (a file gone: said as its meshes are imported)
        ask->stamp = 0;
        Json problems = Json::array();
        std::string why;
        // (Every piece of one surface: it may be a person's choice. Mixed: each as its material says.)
        const world::Surface first = kit.pieces.front().material.surface;
        const bool one = std::all_of(kit.pieces.begin(), kit.pieces.end(), [&](const world::KitPiece& p) { return p.material.surface == first; });
        const bool cube = kit.pieces.front().whole && kit.pieces.front().shape == world::Shape::cube;
        const float sway = kit.pieces.front().material.sway;
        const world::Material look = kit.pieces.front().material;
        // (A building piece's kit: its pieces stay fitted to their role, as the whole one was.)
        world::Transform fit = !cube && kit.pieces.front().whole ? kit.pieces.front().transform : world::Transform{};
        // (One cut to fit whose whole look is stretched with its picture kept: the cut is in that mesh's name,
        // not in its scale as it is in its pieces'. The whole look stays that mesh, made again from the file.)
        const std::optional<MeshLibrary::Stretched> stretched = !cube && kit.pieces.front().whole ? MeshLibrary::stretched_name(kit.pieces.front().mesh) : std::nullopt;
        if (stretched) fit.scale = {fit.scale.x * stretched->by.x, fit.scale.y * stretched->by.y, fit.scale.z * stretched->by.z};
        const auto cut = [&](const MeshLibrary::CutAsk& how) {
            std::optional<std::vector<world::KitPiece>> made = cut_kit_pieces(meshes, how, one ? std::optional(first) : std::nullopt, false, problems, why, cube);
            if (!made) return made;
            place_cut_pieces(*made, fit);
            if (stretched && !made->empty() && made->front().whole) {
                world::KitPiece& whole = made->front();
                whole.mesh = kit.pieces.front().mesh;
                whole.transform.scale = kit.pieces.front().transform.scale;
                for (Vec3& point : whole.hull) point = {point.x * stretched->by.x, point.y * stretched->by.y, point.z * stretched->by.z};
            }
            for (world::KitPiece& p : *made) p.material.sway = sway;
            if (kit.own_look) {
                const world::Material of = made->front().material;
                (void)give_look(*made, of, look);
            }
            return made;
        };
        std::optional<std::vector<world::KitPiece>> pieces = cut(*ask);
        if (!pieces) {
            log_warning("editor", "kit \"" + kit.name + "\": its file has changed and could not be cut again: " + why);
            out.failed.push_back(kit.name + ": " + why);
            continue;
        }
        const world::Kit was = kit;
        kit.pieces = std::move(*pieces);
        if (!was.other_cuts.empty()) {
            // (A file so heavy, grown since perhaps, that its ways alone take more than all building sets' may: in fewer, two at least.)
            const MeshLibrary::Mesh* const file = meshes.find(ask->file);
            const double each = way_megabytes(file != nullptr ? file->triangles : 0);
            cut_other_ways(kit, [&](u32 n) { return kit.cuts == 0 && n > 1 && n * each > k_most_ways_mb ? std::nullopt : cut(another_way(*ask, n)); });
        }
        world::each_piece(was, [&out](const world::KitPiece& p) {
            if (MeshLibrary::cut_ask(p.mesh)) out.gone.insert(p.mesh);
        });
        if (changed) changed(was, kit);
        log_info("editor", "kit \"" + kit.name + "\": its file has changed since it was cut: cut again");
        out.kits.push_back(kit.name);
    }
    return out;
}

// Lets the files and cuts kept for a kit's pieces go when a command is done, however it ends.
struct ForgetCuts {
    ForgetCuts() { MeshLibrary::forget_cuts(); }
    ~ForgetCuts() { MeshLibrary::forget_cuts(); }
    ForgetCuts(const ForgetCuts&) = delete;
    ForgetCuts& operator=(const ForgetCuts&) = delete;
};

// What is drawn or said to be glass (a mirror too), whatever else it says of its look.
bool of_glass(const world::Material& m, bool mirror) {
    return m.surface == world::Surface::glass || ((m.glass || mirror) && m.surface == world::Surface::standard);
}

// Glass smaller than this each way is left as it is by shatter_glass_by_default: a bead, not a pane.
constexpr float k_least_pane = 0.1f;
// And glass longer than this: a dome, a sea of ice (make_breakable's `all` leaves what is over 60 m too).
constexpr float k_most_pane = 60.0f;

// How many shards a box of glass of this size breaks into (about 24 a square metre of its largest face).
u32 glass_shards(const Vec3& size) {
    const float face = std::max({size.x * size.y, size.y * size.z, size.z * size.x});
    return static_cast<u32>(std::clamp(face * 24.0f, 24.0f, 96.0f));
}

constexpr u64 k_most_blocks = 512;

// A cube entity's pieces: blocks of about a metre each way, as many as a kit holds at most.
// `seed` over 0: of uneven sizes, another way for each.
std::vector<world::KitPiece> cube_blocks(const Entity& e, std::optional<world::Surface> surface, u32 seed = 0) {
    const Vec3 size{std::abs(e.transform.scale.x), std::abs(e.transform.scale.y), std::abs(e.transform.scale.z)};
    std::array<u32, 3> n{};
    for (float block = 1.0f;; block *= 1.25f) {
        n = {static_cast<u32>(std::clamp(std::round(size.x / block), 1.0f, 4096.0f)), static_cast<u32>(std::clamp(std::round(size.y / block), 1.0f, 4096.0f)),
             static_cast<u32>(std::clamp(std::round(size.z / block), 1.0f, 4096.0f))};
        if (u64{n[0]} * n[1] * n[2] <= k_most_blocks) break;
    }
    if (n[0] * n[1] * n[2] == 1) n[size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2] = 2; // (it breaks at least in two)
    std::vector<world::KitPiece> out;
    // (Drawn as the one cube it is till something comes loose.)
    world::KitPiece& uncut = out.emplace_back();
    uncut.name = "whole";
    uncut.shape = world::Shape::cube;
    uncut.whole = true;
    uncut.material = e.material;
    if (surface) uncut.material.surface = *surface;
    // Where the blocks meet along each side, 0 to 1.
    std::array<std::vector<float>, 3> at;
    u64 r = seed;
    for (usize side = 0; side < 3; ++side) {
        for (u32 i = 0; i <= n[side]; ++i) {
            r = (r + 0x9E3779B97F4A7C15ull) * 0xBF58476D1CE4E5B9ull;
            r ^= r >> 31;
            const float off = seed == 0 || i == 0 || i == n[side] ? 0.0f : 0.5f * (static_cast<float>(r & 0xFFFFu) / 65535.0f - 0.5f);
            at[side].push_back((static_cast<float>(i) + off) / static_cast<float>(n[side]));
        }
    }
    for (u32 y = 0; y < n[1]; ++y) {
        for (u32 z = 0; z < n[2]; ++z) {
            for (u32 x = 0; x < n[0]; ++x) {
                world::KitPiece p;
                p.shape = world::Shape::cube;
                p.transform.scale = {at[0][x + 1] - at[0][x], at[1][y + 1] - at[1][y], at[2][z + 1] - at[2][z]};
                const auto middle = [](const std::vector<float>& of, u32 i) { return 0.5 * (static_cast<double>(of[i]) + static_cast<double>(of[i + 1])) - 0.5; };
                p.transform.position = {middle(at[0], x), middle(at[1], y), middle(at[2], z)};
                p.material = e.material;
                if (surface) p.material.surface = *surface;
                out.push_back(std::move(p));
            }
        }
    }
    return out;
}

// make_breakable (see its registration).
CommandResult make_breakable(const Json& args, EditorState& state, CommandContext& context, std::shared_ptr<MakeBreakableStep>& last) {
    if (!args.contains("ids") && !args.value("all", false)) return CommandResult::failure("give ids, or all: true");
    if (state.play != nullptr && state.play->playing()) return CommandResult::failure("playing: things are cut while editing (play off first)");
    if (state.meshes == nullptr) return CommandResult::failure("meshes cannot be imported in this editor");
    std::optional<world::Surface> surface;
    if (args.contains("surface")) surface = world::surface_from_string(args["surface"].get<std::string>());
    const bool all = args.value("all", false);
    std::vector<EntityId> ids;
    if (!args.contains("ids")) {
        const std::span<const Entity> own(state.scene.entities().data(), state.scene.authored());
        for (const Entity& e : own) ids.push_back(e.id);
    } else {
        for (const Json& id : args["ids"]) ids.push_back(id.get<EntityId>());
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }
    const usize most = args.value("most_kits", usize{32});
    std::map<std::string, u32> skipped;
    Json problems = Json::array(), kits_json = Json::array();
    std::vector<world::Kit> kits = state.scene.kits;
    // What becomes one kit: the same file (or cube of the same size) with the same look.
    struct Kind {
        const Entity* first = nullptr;
        std::string kit; // empty: it could not be made
        std::string why;
        usize placed = 0;
    };
    std::vector<Kind> kinds;
    std::unordered_map<std::string, std::vector<usize>> by_mesh;
    std::vector<std::pair<EntityId, std::string>> places;
    std::set<std::string> made_breakable;
    usize left = 0, tried = 0;
    const ForgetCuts forget;
    std::set<world::EntityId> driven; // (a door a cutscene opens)
    for (const world::Cutscene& c : state.scene.cutscenes) {
        for (const world::EntityTrack& t : c.tracks) driven.insert(t.entity);
    }
    std::unordered_map<std::string, const MeshLibrary::Mesh*> looked; // (each file once, one that cannot be read too)
    const auto free_name = [&kits](std::string name) {
        usize keep = std::min(name.size(), world::k_max_name_bytes - 8);
        while (keep > 0 && keep < name.size() && (static_cast<unsigned char>(name[keep]) & 0xC0) == 0x80) --keep;
        name.resize(keep);
        const auto taken = [&kits](const std::string& n) { return std::any_of(kits.begin(), kits.end(), [&n](const world::Kit& k) { return k.name == n; }); };
        std::string out = name;
        for (u32 n = 2; taken(out); ++n) out = name + " " + std::to_string(n);
        return out;
    };
    const auto make = [&](const Entity& placed, Kind& kind) {
        // (How abandoned it is stays the placement's own to change: written into its pieces, theirs would win.)
        Entity e = placed;
        e.material.grime.abandoned.reset();
        world::Kit kit;
        kit.breakable = true;
        // (What carries a mirror or is drawn as glass is of glass unless it says otherwise.)
        std::optional<world::Surface> said = surface;
        std::function<std::optional<std::vector<world::KitPiece>>(u32)> other_ways;
        if (!said && (e.mirror.on || e.material.glass) && e.material.surface == world::Surface::standard) said = world::Surface::glass;
        if (e.shape == world::Shape::cube && said.value_or(e.material.surface) == world::Surface::glass) {
            // Glass shatters: shards of the size it stands at, not blocks.
            const Vec3 size{std::abs(e.transform.scale.x), std::abs(e.transform.scale.y), std::abs(e.transform.scale.z)};
            MeshLibrary::CutAsk ask;
            ask.file = MeshLibrary::box_path(size);
            ask.style = break_style_for(world::Surface::glass);
            // (All pane, no wall: slivers among the big ones, about 24 a square metre; a facade of small panes stays cheap.)
            ask.pieces = glass_shards(size);
            ask.seed = 1;
            const auto cut = [&](const MeshLibrary::CutAsk& how) {
                Json notes = Json::array();
                std::optional<std::vector<world::KitPiece>> made = cut_kit_pieces(*state.meshes, how, world::Surface::glass, false, notes, kind.why, true);
                if (!made) return made;
                const world::Material plain = made->front().material;
                kit.own_look = give_look(*made, plain, e.material);
                return made;
            };
            std::optional<std::vector<world::KitPiece>> pieces = cut(ask);
            if (!pieces) return;
            kit.pieces = std::move(*pieces);
            other_ways = [cut, ask](u32 n) { return cut(another_way(ask, n)); };
            kit.name = free_name(e.mirror.on ? "Mirror" : "Glass");
        } else if (e.shape == world::Shape::cube) {
            kit.pieces = cube_blocks(e, said);
            other_ways = [&e, said](u32 n) { return std::optional(cube_blocks(e, said, n)); };
            kit.name = free_name("Blocks");
        } else {
            const std::string file = MeshLibrary::normalize(e.mesh);
            Json notes = Json::array();
            std::optional<std::vector<world::KitPiece>> pieces;
            std::optional<world::Surface> of;
            MeshLibrary::CutAsk ask;
            const bool precut = geometry::is_breakable_gltf(utf8_path(file));
            const MeshLibrary::Loaded m = precut ? MeshLibrary::Loaded{} : state.meshes->load(file);
            if (precut) {
                pieces = breakable_pieces(file, *state.meshes, false, notes, kind.why);
            } else if (m.mesh == nullptr) {
                kind.why = m.error;
            } else {
                // (What the entity says it is made of, else what its file's names say.)
                of = surface;
                // (Said by a person: a mesh placed has its file's already, and its glass is not its brick.)
                if (!of && e.material.surface != world::Surface::standard && !(m.mesh->material && m.mesh->material->surface == e.material.surface)) of = e.material.surface;
                // (A mirror or glass of one look whose file does not say: glass. One in a frame goes by its files' names.)
                if (!of && (e.mirror.on || e.material.glass) && m.mesh->parts.empty() && (!m.mesh->material || m.mesh->material->surface == world::Surface::standard)) of = world::Surface::glass;
                ask.file = file;
                ask.style = break_style_for(of ? *of : m.mesh->material ? m.mesh->material->surface : world::Surface::standard);
                geometry::default_cut_counts(ask.style, m.mesh->box_max - m.mesh->box_min, ask.pieces, ask.under);
                ask.seed = 1;
                pieces = cut_kit_pieces(*state.meshes, ask, of, false, notes, kind.why);
                if (!pieces && ask.under > 0) {
                    ask.under = 0; // (many loose things in one file: the first level alone)
                    pieces = cut_kit_pieces(*state.meshes, ask, of, false, notes, kind.why);
                }
            }
            if (!pieces) return;
            if (precut && surface) {
                for (world::KitPiece& p : *pieces) p.material.surface = *surface;
            }
            for (const Json& n : notes) problems.push_back(file + ": " + n.get<std::string>());
            // A look of its own, not the file's: on every piece of what the file's look is of (the rest, a
            // window in a wall, as the file has it), each still made of what it is.
            const MeshLibrary::Mesh* drawn = precut ? looked[file] : m.mesh;
            world::Material as_file;
            if (drawn != nullptr) {
                take_file_look(*drawn, as_file, Json::object());
                kit.own_look = give_look(*pieces, as_file, e.material);
            }
            if (!precut) {
                other_ways = [&state, &kind, &e, ask, of, as_file, looks = drawn != nullptr](u32 n) {
                    Json notes_of_it = Json::array(); // (as the first's)
                    std::optional<std::vector<world::KitPiece>> made = cut_kit_pieces(*state.meshes, another_way(ask, n), of, false, notes_of_it, kind.why);
                    if (made && looks) (void)give_look(*made, as_file, e.material);
                    return made;
                };
            }
            if (!e.parts.empty()) problems.push_back(file + ": its parts' own looks are not kept (its pieces show the file's)");
            kit.pieces = std::move(*pieces);
            const usize slash = file.find_last_of("/\\"), start = slash == std::string::npos ? 0 : slash + 1;
            const usize bar = file.find('|', start), dot = file.find_last_of('.', bar);
            std::string name = bar != std::string::npos ? file.substr(bar + 1) : file.substr(start, dot == std::string::npos || dot <= start ? std::string::npos : dot - start);
            kit.name = free_name(name.empty() ? "Breakable" : name);
        }
        // (Made in another call: the same one.)
        const auto same = std::find_if(kits.begin(), kits.end(), [&](const world::Kit& k) {
            return k.breakable && k.pieces == kit.pieces && (!args.contains("cut_ways") || !other_ways || k.other_cuts.size() + 1 == args["cut_ways"].get<usize>());
        });
        if (same != kits.end()) {
            kind.kit = same->name;
            kits_json.push_back({{"name", same->name}, {"pieces", same->pieces.size()}, {"cuts", same->other_cuts.size() + 1}});
            return;
        }
        kit.cuts = args.value("cut_ways", 0u);
        // (Not a box's: panes are cut anew at each start of play, and a saved game's damage goes by the way each took.)
        kit.in_turn = other_ways && !kit.pieces.empty() && kit.pieces.front().shape == world::Shape::mesh;
        if (other_ways) cut_other_ways(kit, other_ways);
        kind.kit = kit.name;
        kits_json.push_back({{"name", kit.name}, {"pieces", kit.pieces.size()}, {"cuts", kit.other_cuts.size() + 1}});
        kits.push_back(std::move(kit));
    };
    for (const EntityId id : ids) {
        const Entity* e = state.scene.find(id);
        if (e == nullptr) return CommandResult::failure("no entity with id " + std::to_string(id));
        const auto skip = [&skipped](const char* why) { ++skipped[why]; };
        if (e->shape == world::Shape::kit) {
            const auto k = std::find_if(kits.begin(), kits.end(), [e](const world::Kit& kit) { return kit.name == e->kit; });
            // (With `all`, a kit someone made stays as it is: a lamp post, a tree.)
            if (k == kits.end() || k->breakable) skip("breaks already");
            else if (all) skip("a kit (set_kit_breakable, or its id here)");
            else k->breakable = true, world::match_cuts(*k), made_breakable.insert(k->name);
            continue;
        }
        if (e->shape != world::Shape::mesh && e->shape != world::Shape::cube) { skip("not a mesh or a cube"); continue; }
        if (e->person != 0) { skip("a person"); continue; }
        if (e->body == world::BodyKind::dynamic || e->swing.on || driven.contains(id)) { skip("moves"); continue; }
        if (e->hair.on) { skip("wears hair"); continue; }
        if (e->body == world::BodyKind::none) { skip("does not collide"); continue; }
        if (e->material.sway > 0.0f || e->material.surface == world::Surface::foliage) { skip("a plant"); continue; }
        if (e->material.surface == world::Surface::flesh) { skip("flesh"); continue; }
        const std::string mesh = e->shape == world::Shape::mesh ? MeshLibrary::normalize(e->mesh) : std::string();
        Vec3 size{1.0f, 1.0f, 1.0f};
        if (e->shape == world::Shape::mesh) {
            const auto seen = looked.find(mesh);
            const MeshLibrary::Mesh* m = seen != looked.end() ? seen->second : looked.emplace(mesh, state.meshes->load(e->mesh).mesh).first->second;
            if (m != nullptr && m->skinned != nullptr) { skip("moves"); continue; }
            if (m != nullptr && m->material && m->material->surface == world::Surface::foliage) { skip("a plant"); continue; }
            size = m != nullptr ? m->box_max - m->box_min : Vec3{};
        }
        size = {size.x * std::abs(e->transform.scale.x), size.y * std::abs(e->transform.scale.y), size.z * std::abs(e->transform.scale.z)};
        if (all && std::max({size.x, size.y, size.z}) > 60.0f) { skip("over 60 m"); continue; }
        // (A floor every house of a street stands on would make them one building.)
        if (all && std::min(size.x, size.z) > 20.0f && size.y < 0.25f * std::min(size.x, size.z)) { skip("the ground"); continue; }
        std::vector<usize>& like = by_mesh[mesh];
        // (However abandoned each is: its placement's, not its kit's.)
        const auto alike = [](world::Material a, const world::Material& b) {
            a.grime.abandoned = b.grime.abandoned;
            return a == b;
        };
        const auto same = std::find_if(like.begin(), like.end(), [&](usize k) {
            const Entity& first = *kinds[k].first;
            return first.shape == e->shape && alike(first.material, e->material) && first.mirror.on == e->mirror.on && first.parts == e->parts && (e->shape == world::Shape::mesh || first.transform.scale == e->transform.scale);
        });
        usize at = 0;
        if (same != like.end()) {
            at = *same;
        } else {
            if (tried >= most) {
                ++left;
                continue;
            }
            at = kinds.size();
            like.push_back(at);
            ++tried;
            kinds.push_back({e, {}, {}, 0});
            make(*e, kinds[at]);
            if (kinds[at].kit.empty()) --tried; // (what cannot be cut keeps nothing else waiting)
        }
        Kind& kind = kinds[at];
        if (kind.kit.empty()) {
            if (kind.placed++ == 0) problems.push_back((mesh.empty() ? std::string("a cube") : mesh) + ": " + kind.why);
            skip("could not be cut");
            continue;
        }
        ++kind.placed;
        places.push_back({id, kind.kit});
    }
    for (Json& k : kits_json) {
        for (const Kind& kind : kinds) {
            if (kind.kit == k["name"].get<std::string>()) k["placed"] = kind.placed;
        }
    }
    Json result = {{"made", places.size()}, {"kits", kits_json}, {"skipped", skipped}, {"left", left}, {"problems", problems}};
    if (!made_breakable.empty()) result["breakable_now"] = made_breakable;
    if (places.empty() && made_breakable.empty()) return CommandResult::success(result);
    // (Their shape and kit alone change: what else they are, and are changed to since, stays.)
    const bool joins = context.merging() && last != nullptr && last->group == context.merge_group();
    if (!joins) {
        last = std::make_shared<MakeBreakableStep>();
        last->group = context.merge_group();
        last->kits_before = state.scene.kits;
    }
    const auto put = [&state](const std::pair<EntityId, std::string>& to) {
        if (Entity* e = state.scene.modify(to.first)) {
            e->shape = world::Shape::kit;
            e->kit = to.second;
        }
    };
    for (const auto& to : places) {
        const Entity* e = state.scene.find(to.first);
        last->before.push_back({to.first, e->shape, e->kit});
        put(to);
        last->after.push_back(to);
    }
    last->kits_after = std::move(kits);
    state.scene.kits = last->kits_after;
    if (joins) return CommandResult::success(result);
    context.record(scene_change(
        state,
        [&state, step = last] {
            state.scene.kits = step->kits_before;
            // (Where the camera has gone from, a cell saved with them is not here to change: their kits stay.)
            for (const auto& [id, kit] : step->after) {
                if (state.scene.find(id) != nullptr || state.scene.find_kit(kit) != nullptr) continue;
                const auto k = std::find_if(step->kits_after.begin(), step->kits_after.end(), [&name = kit](const world::Kit& one) { return one.name == name; });
                if (k != step->kits_after.end()) state.scene.kits.push_back(*k);
            }
            for (const auto& [id, shape, kit] : step->before) {
                if (Entity* e = state.scene.modify(id)) {
                    e->shape = shape;
                    e->kit = kit;
                }
            }
        },
        [&state, put, step = last] {
            state.scene.kits = step->kits_after;
            for (const auto& to : step->after) put(to);
        }));
    return CommandResult::success(result);
}

} // namespace

// (see editor_commands.h)
usize shatter_glass_by_default(EditorState& state, CommandContext* context) {
    if (!state.scene.destruction.glass_shatters || state.meshes == nullptr) return 0;
    if (state.play != nullptr && state.play->playing()) return 0;
    // (In the editor only a command cuts, as a step of its own: a change no step knows of would be lost, or
    // half undone, by the steps before it. A game has none.)
    if (context == nullptr && !state.game_mode) return 0;
    CommandContext unkept;
    CommandContext& into = context != nullptr ? *context : unkept;
    usize made = 0;
    std::set<world::EntityId> driven; // (a door a cutscene opens: make_breakable leaves it too)
    for (const world::Cutscene& c : state.scene.cutscenes) {
        for (const world::EntityTrack& t : c.tracks) driven.insert(t.entity);
    }
    // Plain boxes of glass that stand still and collide: as make_breakable makes them, shards of their size.
    Json ids = Json::array();
    const std::span<const Entity> own(state.scene.entities().data(), state.scene.authored());
    for (const Entity& e : own) {
        if (e.shape != world::Shape::cube || e.body != world::BodyKind::fixed || !of_glass(e.material, e.mirror.on)) continue;
        if (e.person != 0 || e.swing.on || e.hair.on || e.material.sway > 0.0f) continue;
        // (Not what is hidden, a barrier or a trigger's box; nor a part of a prefab, which its prefab makes again.)
        if (!e.visible || !e.prefab.name.empty() || driven.contains(e.id)) continue;
        const Vec3 size{std::abs(e.transform.scale.x), std::abs(e.transform.scale.y), std::abs(e.transform.scale.z)};
        const float longest = std::max({size.x, size.y, size.z});
        // (Not a bead; not a sheet of ice or a glass floor, as make_breakable's `all` leaves the ground.)
        if (!(longest >= k_least_pane) || longest > k_most_pane) continue;
        if (std::min(size.x, size.z) > 20.0f && size.y < 0.25f * std::min(size.x, size.z)) continue;
        ids.push_back(e.id);
    }
    if (!ids.empty()) {
        std::shared_ptr<MakeBreakableStep> step;
        const CommandResult cut = make_breakable({{"ids", std::move(ids)}, {"most_kits", 1000}}, state, into, step);
        if (cut.ok) {
            made += cut.value.value("made", usize{0});
        } else {
            log_warning("editor", "glass left whole: " + cut.error);
        }
    }
    // A breakable kit's own boxes of glass (a window written into a wall by hand): each gets the shards it
    // breaks into, cut from it (KitPiece::parent), and stands as the one box it is till it is struck.
    // (Which of a kit's pieces: none in a kit cut from a file or made by make_breakable, whose pieces are its cut.)
    const auto panes = [](const world::Kit& kit) {
        std::vector<u32> out;
        if (!kit.breakable || !kit.other_cuts.empty()) return out;
        if (std::any_of(kit.pieces.begin(), kit.pieces.end(), [](const world::KitPiece& p) { return p.whole; })) return out;
        std::vector<bool> cut_already(kit.pieces.size(), false);
        for (const world::KitPiece& p : kit.pieces) {
            if (p.parent < cut_already.size()) cut_already[p.parent] = true;
        }
        for (u32 i = 0; i < kit.pieces.size(); ++i) {
            const world::KitPiece& p = kit.pieces[i];
            if (p.shape != world::Shape::cube || cut_already[i] || p.parent != world::k_no_parent || !of_glass(p.material, false)) continue;
            if (p.lamp.on || p.material.sway > 0.0f) continue;
            // (A bead comes loose as it is.)
            const float longest = std::max({std::abs(p.transform.scale.x), std::abs(p.transform.scale.y), std::abs(p.transform.scale.z)});
            if (!(longest >= k_least_pane) || longest > k_most_pane) continue;
            out.push_back(i);
        }
        return out;
    };
    std::vector<world::Kit> kits; // (the scene's, copied once one of them has a pane to cut)
    bool changed = false;
    const ForgetCuts forget;
    for (usize at = 0; at < state.scene.kits.size(); ++at) {
        const std::vector<u32> to_cut = panes(state.scene.kits[at]);
        if (to_cut.empty()) continue;
        if (kits.empty()) kits = state.scene.kits;
        world::Kit& kit = kits[at];
        // Its pieces with those panes' shards, cut one way.
        usize cut = 0;
        const auto with_shards = [&](u32 seed, std::vector<world::KitPiece> pieces) {
            cut = 0;
            for (const u32 i : to_cut) {
                const world::KitPiece p = pieces[i]; // (a copy: the kit grows)
                const Vec3 size{std::abs(p.transform.scale.x), std::abs(p.transform.scale.y), std::abs(p.transform.scale.z)};
                MeshLibrary::CutAsk ask;
                ask.file = MeshLibrary::box_path(size);
                ask.style = break_style_for(world::Surface::glass);
                // (No more than may be cut from one piece: a scene with more does not load.)
                ask.pieces = std::min(glass_shards(size), static_cast<u32>(world::k_max_piece_children));
                ask.seed = seed;
                Json notes = Json::array();
                std::string why;
                std::optional<std::vector<world::KitPiece>> shards = cut_kit_pieces(*state.meshes, ask, std::nullopt, false, notes, why);
                if (!shards || shards->size() < 3 || shards->size() - 1 > world::k_max_piece_children) {
                    if (!shards && seed == 1) log_warning("editor", "kit \"" + kit.name + "\": its glass \"" + p.name + "\" is left whole: " + why);
                    continue;
                }
                if (pieces.size() + shards->size() - 1 > world::k_max_kit_pieces) {
                    log_warning("editor", "kit \"" + kit.name + "\": its glass \"" + p.name + "\" is left whole: the kit would hold more than " +
                                              std::to_string(world::k_max_kit_pieces) + " pieces");
                    continue;
                }
                const world::Material plain = shards->front().material;
                (void)give_look(*shards, plain, p.material);
                // (Cut at the size it is: put where it stands and turned as it is, mirrored where it is.)
                world::Transform fit = p.transform;
                fit.scale = {std::copysign(1.0f, fit.scale.x), std::copysign(1.0f, fit.scale.y), std::copysign(1.0f, fit.scale.z)};
                place_cut_pieces(*shards, fit);
                for (usize k = 1; k < shards->size(); ++k) {
                    world::KitPiece& shard = (*shards)[k];
                    shard.material.surface = world::Surface::glass;
                    shard.name = (p.name.empty() ? std::string("glass") : p.name) + " " + std::to_string(k);
                    if (shard.name.size() > world::k_max_name_bytes) shard.name = "shard " + std::to_string(k);
                    shard.parent = i;
                    shard.level = p.level != 0 && p.level < world::k_max_piece_level ? p.level + 1 : 0;
                    shard.strength = p.strength;
                    pieces.push_back(std::move(shard));
                }
                ++cut;
            }
            return pieces;
        };
        const std::vector<world::KitPiece> as_made = kit.pieces;
        kit.pieces = with_shards(1, as_made);
        const usize here = cut;
        if (here == 0) continue;
        changed = true;
        made += here;
        // (And in other ways, so two walls of it side by side do not break alike.)
        cut_other_ways(kit, [&](u32 n) -> std::optional<std::vector<world::KitPiece>> {
            std::vector<world::KitPiece> other = with_shards(1 + n * 7919u, as_made);
            if (cut != here) return std::nullopt;
            return other;
        });
    }
    if (made > 0) log_info("editor", "glass shatters by itself: " + std::to_string(made) + " boxes of glass cut into their shards");
    if (changed) {
        const auto put = [&state](const std::vector<world::Kit>& to) { state.scene.kits = to; };
        std::vector<world::Kit> before = state.scene.kits;
        state.scene.kits = kits;
        into.record(scene_change(state, [put, before = std::move(before)] { put(before); }, [put, kits] { put(kits); }));
    }
    return made;
}

namespace {

world::KitPiece piece_from(const Entity& e) {
    world::KitPiece p;
    p.name = e.name;
    p.shape = e.shape;
    p.mesh = e.shape == world::Shape::mesh ? e.mesh : std::string();
    p.transform = e.transform;
    p.material = e.material;
    p.decal = e.decal;
    p.lamp = e.lamp;
    return p;
}

// Asks the texture library for every map the scene's drawn things name, as
// drawing them would (built-in shapes, and meshes whose file has uvs).
void request_scene_textures(EditorState& state) {
    if (state.textures == nullptr) return;
    // Skin's own maps: its detail normals, its displacement when it has relief to push and
    // its transmission map when it lets light through (as scene_render's material_index asks).
    const auto skin_maps = [](const world::Material& m) {
        return m.skin && !m.eye &&
               (!m.skin->detail_normal.empty() ||
                (!m.skin->displacement.empty() && m.skin->relief_levels > 0 && m.skin->displacement_depth > 0.0f) ||
                (!m.skin->transmission_map.empty() && m.skin->transmission > 0.0f) || !m.skin->detail_mask.empty() ||
                !m.skin->spread_mask.empty());
    };
    const auto ask_skin = [&](const world::SkinLook& s) {
        if (!s.detail_normal.empty()) state.textures->request(s);
        if (!s.displacement.empty() && s.relief_levels > 0 && s.displacement_depth > 0.0f) {
            state.textures->request_displacement(s);
        }
        if (!s.transmission_map.empty() && s.transmission > 0.0f) state.textures->request_transmission(s);
        state.textures->request_masks(s);
    };
    // Hair cards' own maps (Character Creator's flow, root and ID maps), the same way.
    const auto hair_maps = [](const world::Material& m) {
        return m.hair_cards && !m.skin && !m.eye &&
               (!m.hair_cards->flow_map.empty() || !m.hair_cards->root_map.empty() || !m.hair_cards->id_map.empty() ||
                !m.hair_cards->shine_mask.empty());
    };
    const auto ask = [&](world::Shape shape, const std::string& mesh, const world::Material& m) {
        // An eye is never skin too, so its skin (only code can set both) asks for nothing.
        const bool detail = skin_maps(m);
        const bool hair = hair_maps(m);
        if (m.maps.empty() && !detail && !hair) return;
        bool uvs = shape == world::Shape::cube || shape == world::Shape::sphere || shape == world::Shape::plane;
        if (shape == world::Shape::mesh && state.meshes != nullptr) {
            const MeshLibrary::Mesh* found = state.meshes->find_normalized(mesh);
            uvs = found != nullptr && found->has_uvs;
        }
        if (!uvs) return;
        if (!m.maps.empty()) state.textures->request(m.maps, m.eye || !m.skin ? nullptr : &*m.skin, m.through_color.has_value());
        if (detail) ask_skin(*m.skin);
        if (hair) state.textures->request(*m.hair_cards, m.maps);
    };
    // The other parts of a mesh drawn in parts: the file's looks (entities and placed kits' pieces).
    // (`looks`: an entity's own for the parts it names, in place of the file's.)
    const auto ask_parts = [&](world::Shape shape, const std::string& mesh, const std::vector<world::PartLook>* looks) {
        if (shape != world::Shape::mesh || state.meshes == nullptr) return;
        const MeshLibrary::Mesh* found = state.meshes->find_normalized(mesh);
        if (found == nullptr || !found->has_uvs) return;
        for (usize p = 1; p < found->parts.size(); ++p) {
            const world::Material* look = found->parts[p].material ? &*found->parts[p].material : nullptr;
            if (looks != nullptr) {
                for (const world::PartLook& named : *looks) {
                    if (named.name == found->parts[p].name) look = &named.material;
                }
            }
            if (look == nullptr) continue;
            if (found->parts[p].hidden && look == &*found->parts[p].material) continue; // not drawn
            if (!look->maps.empty()) state.textures->request(look->maps, look->eye || !look->skin ? nullptr : &*look->skin, look->through_color.has_value());
            if (skin_maps(*look)) ask_skin(*look->skin);
            if (hair_maps(*look)) state.textures->request(*look->hair_cards, look->maps);
        }
    };
    for (const Entity& e : state.scene.entities()) {
        if (!e.visible) continue;
        ask(e.shape, e.mesh, e.material);
        ask_parts(e.shape, e.mesh, &e.parts);
    }
    for (const world::Kit& k : state.scene.kits) {
        world::each_piece(k, [&](const world::KitPiece& p) {
            ask(p.shape, p.mesh, p.material);
            ask_parts(p.shape, p.mesh, nullptr);
        });
    }
    for (const world::ScatterLayer& l : state.scene.scatter) {
        for (const world::ScatterItem& i : l.items) {
            ask(i.shape, i.mesh, i.material);
            const MeshLibrary::Mesh* file = i.shape == world::Shape::mesh && state.meshes != nullptr ? state.meshes->find_normalized(i.mesh) : nullptr;
            if (file != nullptr && file->scattered_parts > 0) ask_parts(i.shape, i.mesh, nullptr);
        }
    }
}

Json piece_json(const world::KitPiece& p) {
    Entity e;
    e.name = p.name;
    e.shape = p.shape;
    e.mesh = p.mesh;
    e.transform = p.transform;
    e.material = p.material;
    e.decal = p.decal;
    e.lamp = p.lamp;
    Json j = entity_json(e);
    j.erase("id");
    j.erase("visible");
    return j;
}

usize placements(const world::Scene& scene, const std::string& kit) {
    usize n = 0;
    for (const Entity& e : scene.entities()) {
        if (e.shape == world::Shape::kit && e.kit == kit) ++n;
    }
    return n;
}

void register_kit_commands(ai::CommandRegistry& registry, EditorState& state, const Json& entity_props) {
    Json piece = entity_props;
    piece.erase("kit");
    piece.erase("visible");
    piece.erase("cloth");
    piece.erase("rope");
    piece.erase("parts"); // (pieces draw their file's parts with the file's looks)
    piece.erase("swing"); // the kit entity swings, whole
    piece.erase("effect"); // the kit entity runs one, whole
    piece["shape"]["enum"] = {"cube", "sphere", "plane", "mesh", "decal"};
    piece["shape"]["description"] = "As for entities; kits do not nest.";
    piece["position"]["description"] = "Relative to the kit's origin, metres.";

    add(registry,
        {"create_kit",
         "Makes a kit: a reusable group of pieces (a modular wall, a house, a tree with its "
         "rocks) that kit entities place any number of times, sharing its meshes and materials "
         "(create_entities with {\"kit\": name} places it). Give the pieces, or take them "
         "from_entities (their positions become relative to origin, by default the first "
         "entity's; their swing and effect are not kept: give the kit entity those; nor are their parts' looks: pieces draw "
         "their files' own). replace_entities swaps "
         "those entities for one placement of the new kit. "
         "replace: true changes an existing kit, and so every placement. breakable makes it a building "
         "that breaks while simulating. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"pieces",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", world::k_max_kit_pieces},
                  {"items", {{"type", "object"}, {"additionalProperties", false}, {"properties", piece}}}}},
                {"from_entities",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", world::k_max_kit_pieces},
                  {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}}}},
                {"from_file",
                 {{"type", "string"},
                  {"minLength", 1},
                  {"maxLength", world::k_max_mesh_path_bytes},
                  {"description", "A mesh file to make the kit of, whole: a plant's .assembly file (as the Unreal "
                                  "export writes) gives a piece for each material its parts name, bark and leaves "
                                  "each with its file's look; a pre-cut breakable glTF (docs/breakable-files.md: a root "
                                  "with giant_breakable, L1_ to L4_ pieces nested by parenting) a breakable kit of its "
                                  "pieces and levels, the result counting `levels` and listing `problems`; any other "
                                  "mesh file one piece. Imports them."}}},
                {"sway",
                 {{"type", "number"},
                  {"minimum", 0},
                  {"maximum", 1},
                  {"description", "With from_file: every piece's sway in the wind (default 0)."}}},
                {"background",
                 {{"type", "boolean"},
                  {"description", "With from_file: read the file in the background while the editor goes on (a tree of "
                                  "millions of triangles takes seconds). Until its meshes are there the answer is "
                                  "loading: true with how far they are, and no kit is made: ask again, the same way."}}},
                {"cut",
                 {{"type", "boolean"},
                  {"description", "With from_file (an ordinary mesh file): cut it into pieces that break the way "
                                  "what it is made of breaks (its material's surface, guessed from its names: wood "
                                  "splinters along its length, brick in courses, glass in shards from the middle, "
                                  "plaster and drywall crumble, metal in few pieces, the rest in chunks), each piece "
                                  "cut again a level below, drawn uncut until something comes loose. Default: when "
                                  "the kit is breakable. The result says `cut` (how) and `levels`."}}},
                {"surface",
                 {{"type", "string"},
                  {"enum", {"standard", "flesh", "wood", "glass", "dirt", "foliage", "brick", "concrete", "metal", "stone", "plaster", "drywall"}},
                  {"description", "With from_file: what it is made of (its weight, sound, how it breaks), over what "
                                  "the file's names say (import_mesh's material.surface is the guess)."}}},
                {"break_style",
                 {{"type", "string"},
                  {"enum", {"chunks", "courses", "grain", "shards", "crumbs", "few"}},
                  {"description", "With cut: how it breaks, over what it is made of."}}},
                {"cut_pieces",
                 {{"type", "integer"},
                  {"minimum", 2},
                  {"maximum", geometry::k_most_cut_pieces},
                  {"description", "With cut: first-level pieces (default by break_style and size: 24 for a brick wall, 200 for a block of flats; fewer for a small mesh)."}}},
                {"cut_under",
                 {{"type", "integer"},
                  {"minimum", 0},
                  {"maximum", geometry::k_most_cut_under},
                  {"description", "With cut: pieces each first-level piece is cut into again (0: none; not 1)."}}},
                {"cut_seed",
                 {{"type", "integer"},
                  {"minimum", 0},
                  {"maximum", 4294967295.0},
                  {"description", "With cut: another seed cuts it differently (default 1)."}}},
                {"cut_ways",
                 {{"type", "integer"},
                  {"minimum", 1},
                  {"maximum", world::k_most_kit_cuts},
                  {"description", "With cut: how many ways it is cut (default 4, down to 2 for a kit of hundreds of pieces). Each placement breaks by one of them, always the same one, so copies side by side do not break alike; 1: all alike."}}},
                {"origin", triple(-1e8, 1e8, "With from_entities: the kit's origin in the world.")},
                {"replace_entities",
                 {{"type", "boolean"},
                  {"description", "With from_entities: delete them and place the kit where they were."}}},
                {"replace", {{"type", "boolean"}, {"description", "Overwrite a kit of this name."}}},
                {"breakable",
                 {{"type", "boolean"},
                  {"description", "A building: while simulating, pieces struck hard enough come loose, and what "
                                  "they held up falls (see set_kit_breakable)."}}},
                {"strength",
                 {{"type", "number"},
                  {"minimum", 0},
                  {"maximum", world::k_max_kit_strength},
                  {"description", "The blow (N s, about mass times speed) a piece takes before it comes loose; "
                                  "0: 1500."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const bool replace = args.value("replace", false);
             if (!world::kit_name_ok(name)) return CommandResult::failure("a kit's name has no control characters");
             if (state.scene.find_kit(name) != nullptr && !replace) {
                 return CommandResult::failure("a kit named \"" + name +
                                               "\" exists; give replace: true to change it");
             }
             if (int{args.contains("pieces")} + int{args.contains("from_entities")} + int{args.contains("from_file")} != 1) {
                 return CommandResult::failure("give one of pieces, from_entities and from_file");
             }
             if (args.contains("sway") && !args.contains("from_file")) {
                 return CommandResult::failure("sway goes with from_file (a piece has its own)");
             }
             if (args.contains("background") && !args.contains("from_file")) {
                 return CommandResult::failure("background goes with from_file");
             }
             // A file whole: its pieces as if given, each imported now (so what is wrong with the
             // file is said here, not by a kit that draws nothing).
             if (!args.contains("from_entities") &&
                 (args.contains("origin") || args.contains("replace_entities"))) {
                 return CommandResult::failure("origin and replace_entities go with from_entities");
             }
             Json file_pieces = Json::array();
             Json cut_result;
             std::optional<MeshLibrary::CutAsk> cut_how; // (an ordinary file cut here, and of what)
             std::optional<world::Surface> cut_surface;
             const bool cut_settings = args.contains("break_style") || args.contains("cut_pieces") ||
                                       args.contains("cut_under") || args.contains("cut_seed") || args.contains("cut_ways");
             if ((args.contains("cut") || cut_settings) && !args.contains("from_file")) {
                 return CommandResult::failure("cut and its settings go with from_file");
             }
             if (args.contains("surface") && !args.contains("from_file")) {
                 return CommandResult::failure("surface goes with from_file (a piece has its own)");
             }
             if (cut_settings && !args.value("cut", true)) return CommandResult::failure("cut: false takes no cut settings");
             std::chrono::steady_clock::time_point file_started;
             ClusterCache::Stats file_kept;
             float file_seconds = 0.0f; // (read in the background: what it took there)
             // A pre-cut breakable file (breakable.h): its pieces, levels and hulls as the file says.
             std::optional<std::vector<world::KitPiece>> precut;
             Json precut_problems = Json::array();
             if (args.contains("from_file") && state.meshes != nullptr &&
                 geometry::is_breakable_gltf(utf8_path(MeshLibrary::normalize(args["from_file"].get<std::string>())))) {
                 if (state.play != nullptr && state.play->playing()) {
                     return CommandResult::failure("playing: a file is imported while editing (play off first)");
                 }
                 const std::string file = MeshLibrary::normalize(args["from_file"].get<std::string>());
                 std::string why;
                 precut = breakable_pieces(file, *state.meshes, replace, precut_problems, why);
                 if (!precut) return CommandResult::failure(file + ": " + why);
                 if (args.contains("surface")) {
                     for (world::KitPiece& p : *precut) p.material.surface = world::surface_from_string(args["surface"].get<std::string>()).value_or(p.material.surface);
                 }
                 file_started = std::chrono::steady_clock::now();
                 file_kept = state.meshes->cluster_cache().stats();
             }
             if (args.contains("from_file") && !precut) {
                 // (Its meshes are imported on this thread, a far crown a second or more each.)
                 if (state.play != nullptr && state.play->playing()) {
                     return CommandResult::failure("playing: a file is imported while editing (play off first)");
                 }
                 if (state.meshes == nullptr) return CommandResult::failure("meshes cannot be imported in this editor");
                 const std::string file = args["from_file"].get<std::string>();
                 std::string why;
                 const std::vector<std::string> paths = MeshLibrary::whole_file_paths(file, why);
                 if (paths.empty()) return CommandResult::failure(MeshLibrary::normalize(file) + ": " + why);
                 if (paths.size() > world::k_max_kit_pieces) {
                     return CommandResult::failure(MeshLibrary::normalize(file) + ": names " + std::to_string(paths.size()) +
                                                   " materials, more than a kit's " + std::to_string(world::k_max_kit_pieces) +
                                                   " pieces");
                 }
                 file_started = std::chrono::steady_clock::now();
                 file_kept = state.meshes->cluster_cache().stats();
                 const ForgetCuts forget;
                 // What the file as it was says it is made of, before it is read again.
                 const MeshLibrary::Mesh* read_before = state.meshes->find(paths[0]);
                 const world::Surface guessed_before =
                     read_before != nullptr && read_before->material ? read_before->material->surface : world::Surface::standard;
                 const bool background = args.value("background", false);
                 if (background) {
                     Json on_the_way = Json::array();
                     std::string failed;
                     for (const std::string& path : paths) {
                         const MeshLibrary::Loading l = state.meshes->load_later(path, replace);
                         if (!l.done) on_the_way.push_back(loading_json(MeshLibrary::normalize(path), l));
                         if (l.done && l.loaded.mesh == nullptr && failed.empty()) failed = l.loaded.error;
                     }
                     if (failed.empty() && !on_the_way.empty()) {
                         return CommandResult::success({{"name", name}, {"loading", true}, {"meshes", std::move(on_the_way)}});
                     }
                     for (const std::string& path : paths) {
                         file_seconds = std::max(file_seconds, state.meshes->load_later(path, false).seconds);
                         state.meshes->forget_loading(path);
                     }
                     if (!failed.empty()) return CommandResult::failure(failed);
                 }
                 for (const std::string& path : paths) {
                     // (Replacing a kit reads its file again: an export made anew is what it shows.)
                     const MeshLibrary::Loaded m = replace && !background ? state.meshes->reload(path) : state.meshes->load(path);
                     if (m.mesh == nullptr) return CommandResult::failure(m.error);
                 }
                 file_pieces = pieces_of_file(paths, args.value("sway", 0.0f));
                 if (args.contains("surface")) {
                     for (Json& of_file : file_pieces) of_file["surface"] = args["surface"];
                 }
                 // A breakable kit of an ordinary mesh file is cut to break by what it is made of
                 // (geometry/fracture.h), the cut asked for kept apart: cut: false keeps it whole. Made
                 // again (replace), a kit stays cut as it was, or uncut, unless told otherwise.
                 const world::Kit* existing = state.scene.find_kit(name);
                 const std::optional<MeshLibrary::CutAsk> was = existing != nullptr ? cut_of(*existing) : std::nullopt;
                 const bool asked = args.value("cut", cut_settings);
                 // (This file whole, breaking in one piece: someone wanted it so.)
                 const bool left_whole = existing != nullptr && existing->breakable && !was && existing->pieces.size() == 1 &&
                                         MeshLibrary::normalize(existing->pieces[0].mesh) == MeshLibrary::normalize(paths[0]);
                 const bool breaks = was ? args.value("breakable", true) || !existing->breakable
                                         : !left_whole && args.value("breakable", existing != nullptr && existing->breakable);
                 if (left_whole && !asked && args.value("breakable", false) && !args.contains("cut")) {
                     precut_problems.push_back("kept in one piece, as the kit was (cut: true cuts it to break)");
                 }
                 if (args.value("cut", breaks || asked)) {
                     const MeshLibrary::Mesh* whole = state.meshes->find(paths[0]);
                     std::optional<world::Surface> surface;
                     if (args.contains("surface")) surface = world::surface_from_string(args["surface"].get<std::string>());
                     // (Made again: what a person said it is made of stays, over what its names say.
                     // Every piece of one surface that the file as it was did not say.)
                     if (was && !surface && was->file == MeshLibrary::normalize(paths[0])) {
                         const world::Surface first = existing->pieces.front().material.surface;
                         if (first != guessed_before && std::all_of(existing->pieces.begin(), existing->pieces.end(),
                                                                    [&](const world::KitPiece& p) { return p.material.surface == first; })) {
                             surface = first;
                         }
                     }
                     const world::Surface made_of = surface ? *surface
                                                    : whole != nullptr && whole->material ? whole->material->surface
                                                                                          : world::Surface::standard;
                     const bool as_before = was && was->file == MeshLibrary::normalize(paths[0]) && !args.contains("surface");
                     MeshLibrary::CutAsk ask;
                     ask.file = paths[0];
                     ask.style = as_before ? was->style : break_style_for(made_of);
                     const geometry::BreakStyle style_before = ask.style;
                     if (args.contains("break_style")) geometry::break_style_from_string(args["break_style"].get<std::string>(), ask.style);
                     geometry::default_cut_counts(ask.style, whole != nullptr ? whole->box_max - whole->box_min : Vec3{}, ask.pieces, ask.under);
                     if (as_before && ask.style == style_before) ask.pieces = was->pieces, ask.under = was->under;
                     ask.pieces = args.value("cut_pieces", ask.pieces);
                     ask.under = args.value("cut_under", ask.under);
                     ask.seed = args.value("cut_seed", as_before ? was->seed : 1u);
                     std::string not_cut;
                     if (paths.size() != 1) {
                         not_cut = "a file of several materials' parts (an assembly) is not cut";
                     } else {
                         precut = cut_kit_pieces(*state.meshes, ask, surface, replace, precut_problems, not_cut);
                         // (Many loose things in one file, each cut again: too many by default, so the
                         // first level alone.)
                         if (!precut && !asked && ask.under > 0) {
                             ask.under = 0;
                             std::string again;
                             precut = cut_kit_pieces(*state.meshes, ask, surface, replace, precut_problems, again);
                         }
                     }
                     if (precut) {
                         cut_how = ask;
                         cut_surface = surface;
                         cut_result = {{"break_style", geometry::to_string(ask.style)}, {"pieces", ask.pieces},
                                       {"under", ask.under}, {"seed", ask.seed}, {"made_of", world::to_string(made_of)}};
                         file_pieces = Json::array();
                     } else if (asked) {
                         return CommandResult::failure(MeshLibrary::normalize(file) + ": " + not_cut + " (cut: false makes the kit without cutting it)");
                     } else {
                         // (Only the default: the kit is made all the same, in one piece, and says so.)
                         precut_problems.push_back("not cut, breaks whole: " + not_cut);
                     }
                 }
             }
             const bool given = args.contains("pieces") || (args.contains("from_file") && !precut);
             const Json& pieces_given = args.contains("pieces") ? args["pieces"] : file_pieces;
             world::Kit kit;
             kit.name = name;
             // Replacing keeps how it breaks unless given.
             if (const world::Kit* existing = state.scene.find_kit(name)) {
                 kit.breakable = existing->breakable;
                 kit.strength = existing->strength;
                 kit.hold = existing->hold;
                 kit.break_effects = existing->break_effects;
                 kit.bend = existing->bend;
                 kit.burns = existing->burns;
                 kit.joins = existing->joins;
             }
             const world::Kit* cut_before = state.scene.find_kit(name);
             if (precut && (cut_before == nullptr || !cut_of(*cut_before))) kit.breakable = true; // (a pre-cut file is made to break; breakable: false says otherwise)
             kit.breakable = args.value("breakable", kit.breakable);
             kit.strength = args.value("strength", kit.strength);
             if (cut_before != nullptr) kit.cuts = cut_before->cuts;
             kit.cuts = args.value("cut_ways", kit.cuts);
             kit.in_turn = cut_before != nullptr ? cut_before->in_turn : cut_how.has_value();
             std::vector<EntityId> sources;
             std::optional<float> abandoned; // (the placement's, of the sources' own)
             DVec3 origin{};
             if (precut) {
                 kit.pieces = std::move(*precut);
                 const auto sway = [&args](std::vector<world::KitPiece>& pieces) {
                     if (!args.contains("sway")) return;
                     for (world::KitPiece& p : pieces) p.material.sway = args["sway"].get<float>();
                 };
                 sway(kit.pieces);
                 if (cut_how) {
                     cut_other_ways(kit, [&](u32 n) {
                         Json notes = Json::array(); // (as the first's)
                         std::string why;
                         std::optional<std::vector<world::KitPiece>> made = cut_kit_pieces(*state.meshes, another_way(*cut_how, n), cut_surface, false, notes, why, false, replace);
                         if (made) sway(*made);
                         return made;
                     });
                     cut_result["ways"] = kit.other_cuts.size() + 1;
                 }
             } else if (given) {
                 usize index = 0;
                 for (const Json& item : pieces_given) {
                     Entity e;
                     e.name = "";
                     if (std::string error = apply_fields(item, e, state); !error.empty()) {
                         return CommandResult::failure("pieces[" + std::to_string(index) + "]: " + error);
                     }
                     kit.pieces.push_back(piece_from(e));
                     ++index;
                 }
             } else {
                 for (const Json& id_json : args["from_entities"]) {
                     const EntityId id = id_json.get<EntityId>();
                     const Entity* e = state.scene.find(id);
                     if (e == nullptr) {
                         return CommandResult::failure("no entity with id " + std::to_string(id));
                     }
                     if (e->shape == world::Shape::kit) {
                         return CommandResult::failure("entity " + std::to_string(id) +
                                                       " is a kit placement; kits do not nest");
                     }
                     if (e->shape == world::Shape::cloth) {
                         return CommandResult::failure("entity " + std::to_string(id) +
                                                       " is cloth, which hangs from entities alone");
                     }
                     if (e->shape == world::Shape::rope) {
                         return CommandResult::failure("entity " + std::to_string(id) +
                                                       " is a rope, which hangs from entities alone");
                     }
                     if (std::find(sources.begin(), sources.end(), id) == sources.end()) {
                         sources.push_back(id);
                     }
                 }
                 origin = args.contains("origin") ? dvec3_from(args["origin"])
                                                  : state.scene.find(sources[0])->transform.position;
                 for (const EntityId id : sources) {
                     world::KitPiece p = piece_from(*state.scene.find(id));
                     p.transform.position = p.transform.position - origin;
                     kit.pieces.push_back(std::move(p));
                 }
                 // How abandoned they all are is the placement's to say and to change: in its pieces, theirs would win.
                 // (Where they differ each keeps its own.)
                 abandoned = kit.pieces.front().material.grime.abandoned;
                 if (std::all_of(kit.pieces.begin(), kit.pieces.end(), [&](const world::KitPiece& p) { return p.material.grime.abandoned == abandoned; })) {
                     for (world::KitPiece& p : kit.pieces) p.material.grime.abandoned.reset();
                 } else {
                     abandoned.reset();
                 }
             }
             auto change = std::make_shared<KitChange>();
             change->name = name;
             change->before = kit_copy(state.scene, name);
             change->after = kit;
             change->at = state.scene.kits.size();
             change->apply(state.scene, true);
             // Swap the source entities for one placement.
             auto removed = std::make_shared<std::vector<world::Scene::Removed>>();
             auto placed = std::make_shared<Entity>();
             if (args.value("replace_entities", false)) {
                 placed->name = name + " " + std::to_string(state.scene.next_id());
                 placed->shape = world::Shape::kit;
                 placed->kit = name;
                 placed->transform.position = origin;
                 placed->material.grime.abandoned = abandoned;
                 const EntityId id = state.scene.add(*placed);
                 if (id == 0) {
                     change->apply(state.scene, false);
                     return CommandResult::failure(k_ids_exhausted);
                 }
                 *placed = *state.scene.find(id);
                 forget_building_pieces(state, context, std::vector<EntityId>(sources.begin(), sources.end()));
                 *removed = state.scene.remove_many(sources);
                 if (state.scene.find(state.selected) == nullptr) state.selected = 0;
             }
             context.record(scene_change(
                 state,
                 [&state, change, removed, placed] {
                     if (placed->id != 0) {
                         state.scene.remove(placed->id);
                         std::vector<world::Scene::Removed> back;
                         for (const auto& r : *removed) {
                             if (state.scene.find(r.entity.id) == nullptr) back.push_back(r);
                         }
                         state.scene.restore_many(std::move(back));
                         if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                     }
                     change->apply(state.scene, false);
                 },
                 [&state, change, removed, placed] {
                     change->apply(state.scene, true);
                     if (placed->id != 0) {
                         std::vector<EntityId> ids;
                         for (const auto& r : *removed) ids.push_back(r.entity.id);
                         state.scene.remove_many(ids);
                         if (state.scene.find(placed->id) == nullptr) state.scene.add(*placed);
                         if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                     }
                 }));
             Json result = {{"name", name}, {"pieces", kit.pieces.size()},
                            {"placements", placements(state.scene, name)}};
             if (placed->id != 0) result["placed"] = placed->id;
             if (args.contains("from_file")) {
                 result["made_of"] = file_pieces;
                 if (kit.pieces.size() > 0 && file_pieces.empty()) {
                     // (A pre-cut file: its pieces by level, and what was left out or is off.)
                     std::array<u32, world::k_max_piece_level + 1> levels{};
                     for (const world::KitPiece& p : kit.pieces) {
                         if (!p.whole) ++levels[std::min(p.level, world::k_max_piece_level)];
                     }
                     result["levels"] = Json::array({levels[1], levels[2], levels[3], levels[4]});
                     result["whole"] = world::has_whole(kit);
                     result["problems"] = precut_problems;
                     if (!cut_result.is_null()) result["cut"] = cut_result;
                 }
                 if (!file_pieces.empty() && !precut_problems.empty()) result["problems"] = precut_problems;
                 // How long its meshes took, and how many big ones were made now (kept on disk for
                 // the next time) or read back from an earlier time.
                 const ClusterCache::Stats now = state.meshes->cluster_cache().stats();
                 result["import_seconds"] = static_cast<double>(file_seconds) + std::chrono::duration<double>(std::chrono::steady_clock::now() - file_started).count();
                 result["big_meshes_built"] = now.built - file_kept.built;
                 result["big_meshes_read"] = now.read - file_kept.read;
             }
             return CommandResult::success(std::move(result));
         }});

    add(registry,
        {"delete_kit",
         "Removes a kit. Refused while entities, scatter layers or roadside props place it (delete or change those first). Undoable.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["name"],
             "properties": {"name": {"type": "string", "minLength": 1, "maxLength": 128}}})"),
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             if (state.scene.find_kit(name) == nullptr) {
                 return CommandResult::failure("no kit named \"" + name + "\"");
             }
             if (const usize n = placements(state.scene, name); n > 0) {
                 return CommandResult::failure(std::to_string(n) + " entities place \"" + name +
                                               "\"; delete them first");
             }
             for (const world::ScatterLayer& l : state.scene.scatter) {
                 for (const world::ScatterItem& i : l.items) {
                     if (i.shape == world::Shape::kit && i.kit == name) {
                         return CommandResult::failure("scatter layer \"" + l.name + "\" places \"" + name +
                                                       "\"; change or remove it first");
                     }
                 }
             }
             for (const world::Prefab& p : state.scene.prefabs) {
                 for (const Entity& part : p.parts) {
                     if (part.shape == world::Shape::kit && part.kit == name) {
                         return CommandResult::failure("prefab \"" + p.name + "\" places \"" + name +
                                                       "\"; change or remove it first");
                     }
                 }
             }
             for (usize k = 0; k < state.scene.recipe.steps.size(); ++k) {
                 const world::RecipeStep& s = state.scene.recipe.steps[k];
                 if (std::any_of(s.props.begin(), s.props.end(), [&](const world::RoadPropRule& r) { return r.kit == name; }) ||
                     std::any_of(s.prop_changes.begin(), s.prop_changes.end(), [&](const world::RoadPropChange& p) { return p.kit == name; })) {
                     return CommandResult::failure("the ground recipe's step " + std::to_string(k) + " stands \"" + name +
                                                   "\" along its path; change its props first (dress_road, set_ground_recipe)");
                 }
             }
             if (state.world != nullptr && state.world->active(state.scene_generation) &&
                 !state.world->all_loaded()) {
                 return CommandResult::failure("cells of the open world not loaded now may place \"" + name +
                                               "\": load them all (set_world_streaming load_radius) first");
             }
             auto change = std::make_shared<KitChange>();
             change->name = name;
             change->before = kit_copy(state.scene, name);
             change->at = static_cast<usize>(state.scene.find_kit(name) - state.scene.kits.data());
             change->apply(state.scene, true);
             context.record(scene_change(
                 state, [&state, change] { change->apply(state.scene, false); },
                 [&state, change] { change->apply(state.scene, true); }));
             return CommandResult::success({{"deleted", name}});
         }});

    add(registry,
        {"list_kits", "Lists the scene's kits: name, piece count and how many entities place each.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             Json list = Json::array();
             for (const world::Kit& k : state.scene.kits) {
                 list.push_back({{"name", k.name}, {"pieces", k.pieces.size()},
                                 {"placements", placements(state.scene, k.name)}, {"breakable", k.breakable}});
             }
             return CommandResult::success({{"kits", std::move(list)}});
         }});

    add(registry,
        {"get_kit", "Returns a kit's pieces, every field (positions relative to the kit's origin). `cut_ways`: how many ways it is cut to break (these pieces are the first's).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["name"],
             "properties": {"name": {"type": "string", "minLength": 1, "maxLength": 128}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             const std::string name = args["name"].get<std::string>();
             const world::Kit* k = state.scene.find_kit(name);
             if (k == nullptr) {
                 return CommandResult::failure("no kit named \"" + name + "\"; list_kits shows them");
             }
             Json pieces = Json::array();
             for (const world::KitPiece& p : k->pieces) pieces.push_back(piece_json(p));
             return CommandResult::success({{"name", k->name}, {"pieces", std::move(pieces)},
                                            {"placements", placements(state.scene, k->name)},
                                            {"breakable", k->breakable},
                                            {"strength", k->strength > 0.0f ? k->strength : world::k_default_kit_strength},
                                            {"hold", k->hold},
                                            {"break_effects", k->break_effects},
                                            {"bend", k->bend},
                                            {"burns", k->burns},
                                            {"joins", k->joins},
                                            {"cut_ways", k->other_cuts.size() + 1}});
         }});

    add(registry,
        {"set_kit_breakable",
         "Makes a kit a building that breaks, or not: while simulating, a piece struck hard enough (a "
         "falling or thrown dynamic entity, or `impact`) comes loose and falls, and so does whatever no "
         "longer stands on the ground through touching pieces (those at the kit's bottom stand on it). "
         "`strength`: the blow (N s, about mass times speed) a piece takes, 0 for 1500 (a glass piece 2% of "
         "it: a pane goes at a touch). With pieces gone, what is left is weighed: joints left carrying far more than they do in the whole building give one after "
         "another and what they held comes down, so a wall out is borne and most of a storey gone is not. "
         "`hold`: how much more they take, by 1 as a rule (by its material: brick least, steel most), under 1 "
         "shoddy, over 1 a fort, 0 never weighed (it stands while its pieces touch). `break_effects`: how much dust and chips it throws "
         "up as it breaks and how loud it is, times what its materials make by themselves (default 1, 0 none, 4 at most). `bend`: how well what breaks off hangs on "
         "where its material does by itself (steel bends and stays bent, concrete hangs from the steel in it, wood sags on its fibres and "
         "snaps, plasterboard on its paper; brick, stone, plaster and glass come clean off), times that (default 1, 0 it all comes clean off, "
         "10 at most). `burns`: how readily it takes light where its material does (wood, foliage; see ignite), times that (default 1, 0 never, "
         "10 at most). `joins` (default true): placements that touch or nearly (within 30 cm), of this kit and others that break, are one building once "
         "something breaks: a house snapped together from walls, floors and roofs carries itself and comes down as one; false: each "
         "placement stands on its own lowest pieces, whatever is under it. Stopping the "
         "simulation puts every piece back. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "breakable"}},
              {"properties",
               {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"breakable", {{"type", "boolean"}}},
                {"strength", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_kit_strength}}},
                {"hold", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_kit_hold}}},
                {"break_effects", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_kit_break_effects}}},
                {"bend", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_kit_bend}}},
                {"burns", {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_kit_burns}}},
                {"joins", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             world::Kit* kit = state.scene.find_kit(name);
             if (kit == nullptr) return CommandResult::failure("no kit named \"" + name + "\"; list_kits shows them");
             // (Its settings alone, not its pieces: a drag in the editor sets them every frame.)
             struct Settings {
                 bool breakable = false;
                 float strength = 0.0f, hold = 1.0f, break_effects = 1.0f, bend = 1.0f, burns = 1.0f;
                 bool joins = true;
                 bool operator==(const Settings&) const = default;
             };
             const Settings before{kit->breakable, kit->strength, kit->hold, kit->break_effects, kit->bend, kit->burns, kit->joins};
             const Settings after{args["breakable"].get<bool>(), args.value("strength", before.strength), args.value("hold", before.hold),
                                  args.value("break_effects", before.break_effects), args.value("bend", before.bend), args.value("burns", before.burns),
                                  args.value("joins", before.joins)};
             if (!(after == before)) {
                 const auto put = [&state, name](const Settings& s) {
                     world::Kit* to = state.scene.find_kit(name);
                     if (to == nullptr) return;
                     to->breakable = s.breakable;
                     to->strength = s.strength;
                     to->hold = s.hold;
                     to->break_effects = s.break_effects;
                     to->bend = s.bend;
                     to->burns = s.burns;
                     to->joins = s.joins;
                     world::match_cuts(*to);
                 };
                 put(after);
                 context.record(scene_change(state, [put, before] { put(before); }, [put, after] { put(after); }));
             }
             return CommandResult::success({{"name", name}, {"breakable", kit->breakable},
                                            {"strength", kit->strength > 0.0f ? kit->strength : world::k_default_kit_strength},
                                            {"hold", kit->hold},
                                            {"break_effects", kit->break_effects},
                                            {"bend", kit->bend},
                                            {"burns", kit->burns},
                                            {"joins", kit->joins}});
         }});

    add(registry,
        {"make_breakable",
         "Makes placed things break: each mesh entity (a wall, a floor, a roof of a modular set) and each cube becomes "
         "a placement of a breakable kit cut from it, where it stands, with its look, name and id. Things of the same "
         "file and look share one kit, so a street of a thousand walls is cut a few times. A mesh is cut by what it is "
         "made of (create_kit's from_file and `cut`), a cube into blocks of about a metre, one of glass into shards. "
         "A `mirror` is glass unless its material's surface says otherwise: it shows its image till it breaks, then its "
         "shards reflect by themselves. What touches breaks as one "
         "building (set_kit_breakable's `joins`). `ids`: these; `all`: true, everything in the scene that a building "
         "is made of (that is loaded, in an open world), or with `ids` too, those of them that are. Left as they are, and counted by why: what moves (dynamic bodies, "
         "animated or skinned files, what swings or a cutscene moves), what does not collide, plants (what sways or is of "
         "foliage), flesh, what wears hair, and, with `all`, what is over 60 m and slabs over 20 m each way (the "
         "ground, cliffs). A placement of a kit given by id has its kit set breakable, for all its placements "
         "(`breakable_now`). `surface`: what they are made of, over what the "
         "files' names say. Each kit is cut in several ways and each thing breaks by one of them, always the same, so "
         "neighbours do not break alike: `cut_ways` (default 4, down to 2 for a kit of hundreds of pieces; 1: all alike). `most_kits` new kits a call (default 32; a file takes up to seconds): `left` says how many "
         "things wait for the next. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"ids",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", 100000},
                  {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}}}},
                {"all", {{"type", "boolean"}}},
                {"surface",
                 {{"type", "string"},
                  {"enum", {"standard", "flesh", "wood", "glass", "dirt", "foliage", "brick", "concrete", "metal", "stone", "plaster", "drywall"}}}},
                {"cut_ways", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_most_kit_cuts}}},
                {"most_kits", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}}}},
         false,
         [&state, step = std::make_shared<std::shared_ptr<MakeBreakableStep>>()](const Json& args, CommandContext& context) {
             return make_breakable(args, state, context, *step);
         }});
}

} // namespace

void cut_other_ways(world::Kit& kit, const std::function<std::optional<std::vector<world::KitPiece>>(u32 way)>& make) {
    const u32 ways = kit.cuts != 0 ? std::min(kit.cuts, world::k_most_kit_cuts) : world::default_kit_cuts(kit.pieces.size());
    std::vector<world::Kit> others;
    for (u32 n = 1; n < ways; ++n) {
        std::optional<std::vector<world::KitPiece>> pieces = make(n);
        if (!pieces) break; // (the kit breaks all the same, less varied)
        others.emplace_back().pieces = std::move(*pieces);
    }
    kit.other_cuts.set(std::move(others));
    world::match_cuts(kit);
}

MeshLibrary::CutAsk building_piece_cut(const MeshLibrary::Mesh& whole, u32 way) {
    MeshLibrary::CutAsk ask;
    ask.file = whole.path;
    ask.style = break_style_for(whole.material ? whole.material->surface : world::Surface::standard);
    geometry::default_cut_counts(ask.style, whole.box_max - whole.box_min, ask.pieces, ask.under);
    // (A dozen at most and one level, as a grey box's wall of blocks: a building is hundreds of pieces, and
    // what joins as one building is weighed by its pieces.)
    ask.pieces = std::min<u32>(ask.pieces, 12);
    ask.under = 0;
    ask.seed = 1;
    return another_way(std::move(ask), way);
}

std::optional<std::vector<world::KitPiece>> cut_building_piece(MeshLibrary& meshes, const std::string& file, const world::Transform& fit,
                                                               std::string& why, u32 way) {
    const MeshLibrary::Loaded whole = meshes.load(file);
    if (whole.mesh == nullptr) {
        why = whole.error;
        return std::nullopt;
    }
    const MeshLibrary::CutAsk ask = building_piece_cut(*whole.mesh, way);
    Json problems = Json::array();
    std::optional<std::vector<world::KitPiece>> pieces = cut_kit_pieces(meshes, ask, std::nullopt, false, problems, why);
    if (!pieces) return std::nullopt;
    // (A piece with no hull would fall through the world: the file is then placed uncut.)
    for (const world::KitPiece& p : *pieces) {
        if (!p.whole && p.hull.empty()) {
            why = "a cut piece has no collision hull";
            return std::nullopt;
        }
    }
    place_cut_pieces(*pieces, fit);
    return pieces;
}

void KitChange::apply(world::Scene& scene, bool forward) const {
    const std::optional<world::Kit>& to = forward ? after : before;
    world::Kit* const there = scene.find_kit(name);
    if (there != nullptr && to) {
        *there = *to;
    } else if (there != nullptr) {
        scene.kits.erase(scene.kits.begin() + (there - scene.kits.data()));
    } else if (to) {
        scene.kits.insert(scene.kits.begin() + static_cast<std::ptrdiff_t>(std::min(at, scene.kits.size())), *to);
    }
}

namespace {

// The meshes it waits for: an .assembly is read for its materials on a thread of its own.
void begin_reading(Placing& p) {
    if (!MeshLibrary::is_assembly_file(p.file)) {
        p.paths = {p.file};
        return;
    }
    p.reading = std::async(std::launch::async, [file = p.file] {
        defer_this_thread();
        std::string why;
        std::vector<std::string> paths = MeshLibrary::whole_file_paths(file, why);
        return std::pair(std::move(paths), std::move(why));
    });
}

// Puts it in the scene, its meshes being there: what is wrong, or "".
std::string land(EditorState& state, Placing& p) {
    if (p.paths.size() > world::k_max_kit_pieces) {
        return p.file + ": names " + std::to_string(p.paths.size()) + " materials, more than a kit's " +
               std::to_string(world::k_max_kit_pieces) + " pieces";
    }
    bool tree = false;
    for (const std::string& path : p.paths) {
        const MeshLibrary::Mesh* const m = state.meshes->find(path);
        if (m == nullptr) return path + ": not loaded";
        tree |= m->chop != nullptr;
    }
    std::vector<const MeshLibrary::Mesh*> meshes;
    for (const std::string& path : p.paths) meshes.push_back(state.meshes->find(path));
    Json fields{{"name", file_stem(p.file) + " " + std::to_string(state.scene.next_id())}};
    if (p.args.contains("position")) fields["position"] = p.args["position"];
    std::shared_ptr<KitChange> made;
    if (MeshLibrary::is_assembly_file(p.file)) {
        std::string name = kit_of_file(state.scene, p.paths);
        if (name.empty()) {
            world::Kit kit;
            kit.name = file_stem(p.file);
            for (u32 n = 2; state.scene.find_kit(kit.name) != nullptr; ++n) kit.name = file_stem(p.file) + " " + std::to_string(n);
            name = kit.name;
            // (A tree moves in the wind by itself: its cut meshes say it is one.)
            for (const Json& item : pieces_of_file(p.paths, tree ? k_placed_tree_sway : 0.0f)) {
                Entity e;
                e.name = "";
                if (std::string error = apply_fields(item, e, state); !error.empty()) return error;
                kit.pieces.push_back(piece_from(e));
            }
            made = std::make_shared<KitChange>();
            made->name = name;
            made->after = std::move(kit);
            made->at = state.scene.kits.size();
            made->apply(state.scene, true);
        }
        fields["shape"] = "kit";
        fields["kit"] = name;
    } else {
        fields["shape"] = "mesh";
        fields["mesh"] = p.file;
    }
    if (p.scatter) {
        ScatterAdded added;
        added.item.shape = made || fields.contains("kit") ? world::Shape::kit : world::Shape::mesh;
        if (added.item.shape == world::Shape::kit) {
            added.item.kit = fields["kit"];
        } else {
            added.item.mesh = p.file;
            take_file_look(*meshes[0], added.item.material, Json::object(), true);
        }
        if (p.args.contains("layer")) {
            added.layer = p.args["layer"];
            scatter_by_kind(meshes, added.item, nullptr);
        } else {
            world::ScatterLayer layer;
            const auto taken = [&state](const std::string& name) {
                return std::any_of(state.scene.scatter.begin(), state.scene.scatter.end(),
                                   [&](const world::ScatterLayer& l) { return l.name == name; });
            };
            const std::string stem = file_stem(p.file);
            layer.name = stem;
            for (u32 n = 2; taken(layer.name); ++n) layer.name = stem + " " + std::to_string(n);
            added.layer = layer.name;
            scatter_by_kind(meshes, added.item, &layer);
            added.made = std::move(layer);
        }
        if (std::string error = added.apply(state.scene, true); !error.empty()) {
            if (made) made->apply(state.scene, false);
            return error;
        }
        p.strewn = std::move(added);
        p.kit = std::move(made);
        p.landed = true;
        return {};
    }
    Entity e;
    std::string error = new_entity(fields, state, e);
    EntityId id = 0;
    if (error.empty() && e.shape == world::Shape::mesh) {
        // A plant moves in the wind by itself, as one strewn from the same file does (scatter_by_kind says which files
        // are plants and how they move); set_entity or the Foliage card changes it for this one.
        world::ScatterItem as_strewn;
        as_strewn.shape = world::Shape::mesh;
        as_strewn.material = e.material;
        as_strewn.material.sway = as_strewn.material.flutter = 0.0f;
        scatter_by_kind(meshes, as_strewn, nullptr);
        // (Not what is cut out as leaves are but made of metal or glass: a grate, a fence, a window's bars.)
        // (A metallic factor beside a metal map only scales the map: exporters write 1 there for leaves too.)
        const world::Material* const file_look = meshes[0]->material ? &*meshes[0]->material : nullptr;
        const bool metal_map = file_look != nullptr && (!file_look->maps.roughness_metal.empty() || !file_look->maps.metallic.empty());
        const bool hard = (e.material.metallic >= 0.5f && !metal_map) || e.material.surface == world::Surface::metal || e.material.surface == world::Surface::glass;
        if (!hard && e.material.sway == 0.0f && e.material.flutter == 0.0f) {
            e.material.sway = as_strewn.material.sway;
            e.material.flutter = as_strewn.material.flutter;
        }
    }
    if (error.empty()) {
        if (p.args.value("stand", false)) e.transform.position.y += standing_lift(e, state);
        id = state.scene.add(e);
        if (id == 0) error = k_ids_exhausted;
    }
    if (!error.empty()) {
        if (made) made->apply(state.scene, false);
        return error;
    }
    p.entity = *state.scene.find(id);
    p.kit = std::move(made);
    p.landed = true;
    return {};
}

// Whether anything of the scene places kit `name`.
bool kit_placed(const world::Scene& scene, const std::string& name) {
    const auto places = [&](const auto& thing) { return thing.shape == world::Shape::kit && thing.kit == name; };
    if (placements(scene, name) > 0) return true;
    for (const world::ScatterLayer& l : scene.scatter) {
        if (std::any_of(l.items.begin(), l.items.end(), places)) return true;
    }
    return std::any_of(scene.prefabs.begin(), scene.prefabs.end(),
                       [&](const world::Prefab& p) { return std::any_of(p.parts.begin(), p.parts.end(), places); });
}

// place_asset, and scatter_asset (`scatter`): a file read (in the background when it is not there yet) and put in
// the world, or in a scatter layer.
CommandResult place_file(const Json& args, bool scatter, EditorState& state, CommandContext& context) {
    if (state.meshes == nullptr) return CommandResult::failure("meshes cannot be imported in this editor");
    auto placing = std::make_shared<Placing>();
    Placing& p = *placing;
    p.args = args;
    p.scatter = scatter;
    p.file = MeshLibrary::normalize(args["path"].get<std::string>());
    p.scene = state.scene_generation;
    const bool assembly = MeshLibrary::is_assembly_file(p.file);
    if (std::error_code none; !p.file.starts_with('@') && !std::filesystem::exists(path_from_utf8(p.file), none)) {
        return CommandResult::failure(p.file + ": no such file");
    }
    // (An .assembly is read to know its materials: not on this thread, unless asked to wait.)
    const bool wait = args.value("wait", false);
    const MeshLibrary::Mesh* there = assembly ? nullptr : state.meshes->find(p.file);
    bool now = wait || (there != nullptr && !there->resting); // (resting: woken in the background, as one not read yet)
    if (!now || wait) {
        if (state.play != nullptr && state.play->playing()) {
            return CommandResult::failure("playing: a file is imported while editing (play off first)");
        }
    }
    if (now) {
        p.paths = MeshLibrary::whole_file_paths(p.file, p.failed);
        for (const std::string& path : p.paths) {
            if (const MeshLibrary::Loaded m = state.meshes->load(path); m.mesh == nullptr) return CommandResult::failure(m.error);
        }
        if (p.failed.empty()) p.failed = land(state, p);
        if (!p.failed.empty()) return CommandResult::failure(p.failed);
    } else {
        if (state.placing.size() >= k_max_placing) {
            return CommandResult::failure("already " + std::to_string(k_max_placing) + " things wait for their files");
        }
        begin_reading(p);
        state.placing.push_back(placing);
        if (!scatter) state.selected = 0; // (what lands is picked, unless something else was meanwhile)
    }
    // One step, whether it stands there yet or not: undone before it does, it never comes.
    context.record(scene_change(
        state,
        [&state, placing] {
            std::erase(state.placing, placing);
            if (!placing->landed) return;
            if (placing->strewn) {
                placing->strewn->apply(state.scene, false);
            } else {
                state.scene.remove(placing->entity.id);
                if (state.selected == placing->entity.id) state.selected = 0;
            }
            // (Another of the same file, read at the same time, may stand of its kit.)
            if (placing->kit && !kit_placed(state.scene, placing->kit->name)) placing->kit->apply(state.scene, false);
        },
        [&state, placing] {
            if (placing->landed) {
                if (placing->kit) placing->kit->apply(state.scene, true);
                if (placing->strewn) {
                    placing->strewn->apply(state.scene, true);
                    return;
                }
                if (state.scene.find(placing->entity.id) == nullptr) state.scene.add(placing->entity);
            } else {
                placing->failed.clear();
                placing->next = 0;
                if (placing->paths.empty()) begin_reading(*placing);
                state.placing.push_back(placing);
            }
        }));
    if (!p.landed) return CommandResult::success({{"loading", true}, {"path", p.file}});
    if (p.strewn) {
        return CommandResult::success({{"layer", p.strewn->layer},
                                       {"new_layer", p.strewn->made.has_value()},
                                       {"shape", world::to_string(p.strewn->item.shape)},
                                       {"tree", p.strewn->item.tree.has_value()}});
    }
    return CommandResult::success(entity_json(p.entity));
}

} // namespace

void place_loaded(ai::CommandRegistry& registry, EditorState& state) {
    if (state.placing.empty() || state.meshes == nullptr) return;
    std::unordered_map<std::string, MeshLibrary::Loading> answers; // (many of one file: asked once)
    u32 landed = 0;
    std::vector<std::shared_ptr<Placing>> waiting;
    std::unordered_set<std::string> awaited; // files one asked for earlier still waits for: theirs land in the order asked
    for (const std::shared_ptr<Placing>& placing : state.placing) {
        Placing& p = *placing;
        if (p.scene != state.scene_generation) {
            log_info("editor", "not placed: " + p.file + " (another scene was opened while it was read)");
            continue;
        }
        if (awaited.contains(p.file)) {
            waiting.push_back(placing);
            continue;
        }
        if (p.reading.valid()) {
            if (p.reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                waiting.push_back(placing);
                awaited.insert(p.file);
                continue;
            }
            std::tie(p.paths, p.failed) = p.reading.get();
            if (!p.failed.empty()) p.failed = p.file + ": " + p.failed;
        }
        while (p.failed.empty() && p.next < p.paths.size()) {
            const std::string& path = p.paths[p.next];
            auto known = answers.find(path);
            if (known == answers.end()) known = answers.emplace(path, state.meshes->load_later(path)).first;
            if (!known->second.done) break;
            if (known->second.loaded.mesh == nullptr) p.failed = known->second.loaded.error;
            ++p.next;
        }
        if (p.failed.empty() && (p.next < p.paths.size() || landed == k_placed_a_frame)) {
            waiting.push_back(placing);
            continue;
        }
        if (p.failed.empty()) p.failed = land(state, p);
        if (!p.failed.empty()) {
            if (p.scatter) state.strew_failed = p.failed;
            log_warning("editor", (p.scatter ? "scatter_asset: " : "place_asset: ") + p.failed);
            continue;
        }
        ++landed;
        // (Never out of the hand of a drag, which moves what is selected.)
        if (state.selected == 0 && !state.placed_pick && !p.scatter) state.selected = p.entity.id;
    }
    state.placing = std::move(waiting);
    for (const auto& [path, answer] : answers) {
        if (answer.done) state.meshes->forget_loading(path);
    }
    if (landed > 0) registry.note_change();
}

ai::Change scene_change(EditorState& state, std::function<void()> undo,
                        std::function<void()> redo) {
    const u64 generation = state.scene_generation;
    // Undone and redone on the ground as authored (the dents of simulating
    // lifted meanwhile): a snapshot never holds a dent, nor brings one back.
    return {[&state, generation, undo = std::move(undo)] {
                if (state.scene_generation != generation) return;
                const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
                undo();
            },
            [&state, generation, redo = std::move(redo)] {
                if (state.scene_generation != generation) return;
                const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
                redo();
            }};
}

void register_scene_commands(ai::CommandRegistry& registry, EditorState& state) {
    add_grime_card(state);
    const Json properties = entity_properties();
    Json create_properties = properties;
    create_properties["stand"] = {{"type", "boolean"},
                                  {"description", "Lift it so its lowest point rests at position's height. Default false."}};

    add(registry,
        {"create_entity",
         "Adds one entity (a shape with a transform and material) to the scene and returns it "
         "with its id. Every field is optional. Undoable. For many entities use "
         "create_entities. stand true lifts it so its lowest point rests at position's height (dropped on the "
         "ground or a thing: a mesh by its file's box, a built-in shape by its form, scaled).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", create_properties}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Entity e;
             Json fields = args;
             fields.erase("stand");
             if (std::string error = new_entity(fields, state, e); !error.empty()) {
                 return CommandResult::failure(error);
             }
             if (args.value("stand", false)) e.transform.position.y += standing_lift(e, state);
             const EntityId id = state.scene.add(e);
             if (id == 0) {
                 return CommandResult::failure(k_ids_exhausted);
             }
             Entity stored = *state.scene.find(id);
             context.record(scene_change(
                 state,
                 [&state, id] {
                     state.scene.remove(id);
                     if (state.selected == id) state.selected = 0;
                 },
                 [&state, stored] {
                     if (state.scene.find(stored.id) == nullptr) state.scene.add(stored);
                 }));
             return CommandResult::success(entity_json(stored));
         }});

    add(registry,
        {"place_asset",
         "Puts a file in the world as it is meant to be used: a model (.glb, .gltf, .fbx) as an entity, a tree or plant "
         "made of parts (.assembly, as tools/unreal exports them) as a kit of its materials, made the first time and "
         "used again after. A file not read yet is read in the background while the editor goes on: the answer is "
         "`loading`: true, and it is placed (and selected, if nothing else was by then) by itself once it is there, unless it is undone or another "
         "scene is opened first. wait true reads it now and returns the entity. stand true rests a model's lowest point at position's "
         "height (an .assembly stands on its own foot, where its file has it). Undoable, one step, also before it is there.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"position", create_properties["position"]},
                {"stand", {{"type", "boolean"}}},
                {"wait", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) { return place_file(args, false, state, context); }});

    add(registry,
        {"scatter_asset",
         "Strews a file over the ground: a model (.glb, .gltf, .fbx) or a tree or plant made of parts (.assembly) becomes "
         "an item of scatter layer `layer`, or a new layer named after the file when none is given. How it is placed is "
         "worked out from the file: its spacing by its width, a tree with a trunk an axe can cut falls when struck, "
         "leaves move in the wind, small things stop being drawn far off. set_scatter_item and set_scatter_layer change "
         "any of it. A file not read yet is read in the background (`loading`: true) and strewn once it is there; wait "
         "true reads it now. Undoable, one step.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1023}}},
                {"layer", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                {"wait", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (args.contains("layer")) {
                 const std::string name = args["layer"].get<std::string>();
                 const auto l = std::find_if(state.scene.scatter.begin(), state.scene.scatter.end(),
                                             [&](const world::ScatterLayer& s) { return s.name == name; });
                 if (l == state.scene.scatter.end()) return CommandResult::failure("no scatter layer named \"" + name + "\"");
                 if (l->dense && MeshLibrary::is_assembly_file(MeshLibrary::normalize(args["path"].get<std::string>()))) {
                     return CommandResult::failure("layer \"" + name + "\" is dense (grown by the GPU): it takes models, not a tree or "
                                                   "plant made of parts. Give that a layer of its own");
                 }
                 if (l->items.size() >= world::k_max_scatter_items) {
                     return CommandResult::failure("layer \"" + name + "\" has " + std::to_string(l->items.size()) + " items, the most one holds");
                 }
             }
             state.strew_failed.clear();
             return place_file(args, true, state, context);
         }});

    add(registry,
        {"create_entities",
         "Adds many entities in one step (one undo), e.g. a whole street or forest. Each item "
         "takes the same fields as create_entity. Returns their ids in order.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"entities"}},
              {"properties",
               {{"entities",
                 {{"type", "array"},
                  {"minItems", 1},
                  {"maxItems", k_max_batch},
                  {"items",
                   {{"type", "object"}, {"additionalProperties", false},
                    {"properties", properties}}}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             auto created = std::make_shared<std::vector<Entity>>();
             Json ids = Json::array();
             const auto undo_added = [&state, &created] {
                 std::vector<EntityId> added;
                 for (const Entity& e : *created) added.push_back(e.id);
                 state.scene.remove_many(added); // all or nothing
             };
             usize item_index = 0;
             for (const Json& item : args["entities"]) {
                 Entity e;
                 if (std::string error = new_entity(item, state, e); !error.empty()) {
                     undo_added();
                     return CommandResult::failure("entities[" + std::to_string(item_index) +
                                                   "]: " + error);
                 }
                 ++item_index;
                 const EntityId id = state.scene.add(std::move(e));
                 if (id == 0) {
                     undo_added();
                     return CommandResult::failure(k_ids_exhausted);
                 }
                 created->push_back(*state.scene.find(id));
                 ids.push_back(id);
             }
             auto created_ids = std::make_shared<std::vector<EntityId>>();
             for (const Entity& e : *created) {
                 created_ids->push_back(e.id);
             }
             context.record(scene_change(
                 state,
                 [&state, created_ids] {
                     state.scene.remove_many(*created_ids);
                     state.selected = state.scene.find(state.selected) ? state.selected : 0;
                 },
                 [&state, created] {
                     for (const Entity& e : *created) {
                         if (state.scene.find(e.id) == nullptr) state.scene.add(e);
                     }
                 }));
             return CommandResult::success({{"ids", std::move(ids)}});
         }});

    Json set_properties = properties;
    set_properties["id"] = {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}};
    add(registry,
        {"set_entity",
         "Changes fields of one entity; fields left out stay as they are (for rotation, each "
         "of pitch, yaw and roll). Returns the entity. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties", set_properties}},
         false,
         // A drag (the move handles, a Details field) runs this every frame in
         // one merge group: the runs joining the step's change for the same
         // entity update what it redoes to, instead of adding one a frame.
         [&state, step = std::make_shared<std::shared_ptr<SetEntityStep>>()](const Json& args,
                                                                            CommandContext& context) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* found = state.scene.find(id);
             if (found == nullptr) {
                 return CommandResult::failure("no entity with id " + std::to_string(id) +
                                               "; list_entities shows them");
             }
             if (found->person != 0) {
                 return CommandResult::failure("entity " + std::to_string(id) + " stands for person " +
                                               std::to_string(found->person) +
                                               " (made from the person and its look as the camera nears): "
                                               "set_person or set_person_look changes it");
             }
             const Entity before = *found;
             Entity after = before; // a refused change leaves the entity alone
             if (std::string error = apply_fields(args, after, state); !error.empty()) {
                 return CommandResult::failure(error);
             }
             *state.scene.modify(id) = after;
             std::shared_ptr<SetEntityStep>& last = *step;
             if (context.merging() && last != nullptr && last->group == context.merge_group() &&
                 last->after.id == id) {
                 last->after = after; // (the step's undo still puts back where the drag began)
                 return CommandResult::success(entity_json(after));
             }
             const auto set = [&state](const Entity& value) {
                 if (Entity* target = state.scene.modify(value.id)) {
                     *target = value;
                 }
             };
             last = std::make_shared<SetEntityStep>(SetEntityStep{context.merge_group(), after});
             context.record(scene_change(state, [set, before] { set(before); },
                                         [set, made = last] { set(made->after); }));
             return CommandResult::success(entity_json(after));
         }});

    add(registry,
        {"delete_entities", "Removes entities by id, in one undo step.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["ids"],
             "properties": {"ids": {"type": "array", "minItems": 1, "maxItems": 10000,
                 "items": {"type": "integer", "minimum": 1, "maximum": 9007199254740991}}}})"),
         false,
         [&state](const Json& args, CommandContext& context) {
             // All or nothing: every id must exist (listing one twice is fine).
             auto ids = std::make_shared<std::vector<EntityId>>();
             for (const Json& id_json : args["ids"]) {
                 const EntityId id = id_json.get<EntityId>();
                 if (state.scene.find(id) == nullptr) {
                     return CommandResult::failure("no entity with id " + std::to_string(id));
                 }
                 ids->push_back(id);
             }
             // (A living building remembers the places left empty.)
             forget_building_pieces(state, context, *ids);
             auto removed = std::make_shared<std::vector<world::Scene::Removed>>(
                 state.scene.remove_many(*ids)); // one pass, even for a whole forest
             if (state.scene.find(state.selected) == nullptr) {
                 state.selected = 0;
             }
             context.record(scene_change(
                 state,
                 [&state, removed] {
                     std::vector<world::Scene::Removed> back;
                     for (const auto& r : *removed) {
                         if (state.scene.find(r.entity.id) == nullptr) back.push_back(r);
                     }
                     state.scene.restore_many(std::move(back));
                 },
                 [&state, ids] {
                     state.scene.remove_many(*ids);
                     if (state.scene.find(state.selected) == nullptr) state.selected = 0;
                 }));
             return CommandResult::success({{"deleted", removed->size()}});
         }});

    add(registry,
        {"get_entity",
         "Returns every field of one entity; while simulating has moved it, also `simulated`: its "
         "position and rotation now (the fields are where the scene puts it, and where it goes back to).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["id"],
             "properties": {"id": {"type": "integer", "minimum": 1, "maximum": 9007199254740991}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             const EntityId id = args["id"].get<EntityId>();
             const Entity* e = state.scene.find_here(id);
             if (e == nullptr) {
                 return CommandResult::failure("no entity with id " + std::to_string(id));
             }
             Json out = entity_json(*e);
             out["grime_drawn"] = grime_drawn_json(e->material);
             if (state.physics != nullptr) {
                 // Not after an edit the physics has yet to see (it puts it there).
                 const auto pose = state.physics->poses().find(id);
                 const world::Transform* placed = state.physics->bodies().placed(id);
                 if (pose != state.physics->poses().end() && placed != nullptr &&
                     placed->position == e->transform.position && placed->rotation == e->transform.rotation) {
                     const EulerDegrees r = euler_from_quat(pose->second.rotation);
                     out["simulated"] = {{"position", dvec3_json(pose->second.position)},
                                         {"rotation", {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}}}};
                 }
             }
             return CommandResult::success(out);
         }});

    add(registry,
        {"list_entities",
         "Lists the scene's entities in outliner order: id, name, shape and position (all "
         "fields with full: true).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "full": {"type": "boolean"},
             "offset": {"type": "integer", "minimum": 0, "maximum": 100000000},
             "limit": {"type": "integer", "minimum": 1, "maximum": 10000,
                       "description": "At most this many (default 500)."}}})"),
         true,
         [&state](const Json& args, CommandContext&) {
             const bool full = args.value("full", false);
             const usize offset = args.value("offset", usize{0});
             const usize limit = args.value("limit", usize{500});
             const auto& all = state.scene.entities();
             Json list = Json::array();
             for (usize i = offset; i < all.size() && list.size() < limit; ++i) {
                 const Entity& e = all[i];
                 list.push_back(full ? entity_json(e)
                                     : Json{{"id", e.id},
                                            {"name", e.name},
                                            {"shape", world::to_string(e.shape)},
                                            {"position", dvec3_json(e.transform.position)}});
             }
             return CommandResult::success({{"count", all.size()}, {"entities", std::move(list)}});
         }});

    add(registry,
        {"get_lighting", "Returns the scene's sun, sky and ground light and exposure.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             return CommandResult::success(lighting_json(state.scene.lighting));
         }});

    add(registry,
        {"set_lighting",
         "Changes the scene lighting; fields left out stay as they are. The sun is placed by "
         "elevation (0 horizon, 90 overhead, below 0 is night) and compass azimuth (0 north = "
         "-Z, 90 east = +X). sky_color is also the background. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"sun_elevation_degrees", number(-90, 90, "Height of the sun.")},
                {"sun_azimuth_degrees", number(-360, 360, "Compass direction of the sun.")},
                {"sun_color", triple(0, 1, "Linear RGB.")},
                {"sun_intensity", number(0, 100, "Multiplies sun_color; about 3 is daylight.")},
                {"sky_color", triple(0, 1, "Linear RGB: the background and light from above.")},
                {"ground_color", triple(0, 1, "Linear RGB light bounced from below.")},
                {"ambient_intensity", number(0, 100, "Multiplies sky and ground light.")},
                {"exposure", number(0.01, 100, "Camera brightness before tone mapping.")},
                {"eclipse", number(-1, 1, "How far the moon covers the sun, by day: 0 clear of it, 1 total. "
                                          "Negative: from the other side (0 to 1, then -1 to 0: it crosses).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const world::Lighting before = state.scene.lighting;
             world::Lighting& l = state.scene.lighting;
             l.sun_elevation_degrees = args.value("sun_elevation_degrees", l.sun_elevation_degrees);
             l.sun_azimuth_degrees = args.value("sun_azimuth_degrees", l.sun_azimuth_degrees);
             if (args.contains("sun_color")) l.sun_color = vec3_from(args["sun_color"]);
             l.sun_intensity = args.value("sun_intensity", l.sun_intensity);
             if (args.contains("sky_color")) l.sky_color = vec3_from(args["sky_color"]);
             if (args.contains("ground_color")) l.ground_color = vec3_from(args["ground_color"]);
             l.ambient_intensity = args.value("ambient_intensity", l.ambient_intensity);
             l.exposure = args.value("exposure", l.exposure);
             l.eclipse = args.value("eclipse", l.eclipse);
             const world::Lighting after = l;
             context.record(
                 scene_change(state, [&state, before] { state.scene.lighting = before; },
                              [&state, after] { state.scene.lighting = after; }));
             return CommandResult::success(lighting_json(after));
         }});

    add(registry,
        {"new_scene",
         "Replaces the scene with an empty one with default lighting. Undoable (undo brings "
         "the old scene back).",
         Json{{"type", "object"}, {"additionalProperties", false}}, false,
         [&state](const Json&, CommandContext& context) {
             world::Scene empty;
             // Ids keep counting up, so undo history never confuses two entities.
             empty.reserve_ids_below(state.scene.next_id());
             swap_scene(state, std::move(empty), context);
             return CommandResult::success({{"entities", 0}});
         }});

    add(registry,
        {"save_scene",
         "Saves the scene (entities and lighting) as a JSON text file, by convention "
         "<name>.scene.json. Relative paths are from the editor's working folder. Overwrites.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["path"],
             "properties": {"path": {"type": "string", "minLength": 1, "maxLength": 1024}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             const std::filesystem::path path = utf8_path(args["path"].get<std::string>());
             std::string text;
             {
                 const PhysicsState::GroundAsSaved as_saved(state.physics, state.scene); // not the dents of simulating
                 text = world::save_scene(state.scene);
             }
             std::ofstream file(path, std::ios::binary);
             file.write(text.data(), static_cast<std::streamsize>(text.size()));
             file.close();
             if (!file) {
                 return CommandResult::failure("could not write " + path_to_utf8(path));
             }
             std::error_code error;
             return CommandResult::success(
                 {{"saved_to", path_to_utf8(std::filesystem::absolute(path, error))},
                  {"entities", state.scene.authored()}});
         }});

    add(registry,
        {"load_scene",
         "Replaces the scene with one saved by save_scene. Undoable. Entity ids are the ones "
         "saved in the file, so ids from before the load may now name other entities. Fails, "
         "changing nothing, if the file is missing or not a valid scene (the error says where).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["path"],
             "properties": {"path": {"type": "string", "minLength": 1, "maxLength": 1024}}})"),
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::filesystem::path path = utf8_path(args["path"].get<std::string>());
             std::ifstream file(path, std::ios::binary);
             if (!file) {
                 return CommandResult::failure("could not open " + path_to_utf8(path));
             }
             std::stringstream text;
             text << file.rdbuf();
             world::Scene loaded;
             if (const auto error = world::load_scene(text.str(), loaded)) {
                 return CommandResult::failure(path_to_utf8(path) + ": " + error->message);
             }
             normalize_meshes(loaded);
             // Meshes it uses are imported now, with their characters' animation files; one that
             // fails leaves its entities invisible until it is fixed, but the scene loads.
             if (state.meshes != nullptr) state.meshes->follow_animations(loaded);
             const ForgetCuts forget;
             const Recut recut = state.meshes != nullptr ? recut_kits(*state.meshes, loaded.kits) : Recut{};
             // (Models are made from the scene that has them: once it is there.)
             models_as_now(loaded);
             std::vector<std::string> files = meshes_used(loaded);
             const auto made = std::stable_partition(files.begin(), files.end(), [](const std::string& m) { return !is_model_path(m); });
             const std::vector<std::string> models(made, files.end());
             files.erase(made, files.end());
             Json mesh_errors = import_meshes(state, files);
             const usize count = loaded.size();
             swap_scene(state, std::move(loaded), context);
             for (Json& e : import_meshes(state, models)) mesh_errors.push_back(std::move(e));
             Json result = {{"entities", count}};
             recut.add_to(result);
             if (!mesh_errors.empty()) result["mesh_errors"] = std::move(mesh_errors);
             return CommandResult::success(std::move(result));
         }});

    const Json folder_schema = Json::parse(R"({"type": "object", "additionalProperties": false,
        "required": ["folder"],
        "properties": {"folder": {"type": "string", "minLength": 1, "maxLength": 1024}}})");
    add(registry,
        {"open_world",
         "Opens a world saved by save_world (a folder with world.json and a file per 64 m cell). "
         "The scene becomes the world: cells near the camera load in the background and far "
         "ones unload (get_world shows progress; set_world_streaming sets the radius). Undoable "
         "(undo brings the old scene back, unstreamed). Refused while the open world has unsaved "
         "edits, unless discard_unsaved is true. Imports the meshes its kits, prefabs, scatter and person looks use, and those of the person looks and kits its mods bring; "
         "the other meshes the world lists are read in the background as the cells that use them come in (get_world's `meshes`: `waiting`), and rest again "
         "once nothing uses them (set_world_streaming's mesh_rest_seconds).",
         Json::parse(R"({"type": "object", "additionalProperties": false, "required": ["folder"],
             "properties": {"folder": {"type": "string", "minLength": 1, "maxLength": 1024},
                            "discard_unsaved": {"type": "boolean"}}})"),
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.world == nullptr) {
                 return CommandResult::failure("worlds are not available in this editor");
             }
             WorldStreaming& w = *state.world;
             // The dents of simulating are not edits (back as they were for the check).
             const PhysicsState::GroundAsSaved as_saved(state.physics, state.scene);
             if (!args.value("discard_unsaved", false)) {
                 if (w.active(state.scene_generation)) {
                     if (const u32 n = w.unsaved_cells(state.scene); n > 0) {
                         return CommandResult::failure(
                             "the open world has " + std::to_string(n) +
                             " cells with unsaved edits: save_world first, or pass discard_unsaved: true");
                     }
                     if (w.unsaved_settings(state.scene)) {
                         return CommandResult::failure(
                             "the open world's lighting, how much breaking makes, how it runs (autosave, loading distances), kits, scatter, weather, clock, player start, key binds, characters' animation files, water, people, routes, sound emitters or reverb zones have unsaved changes: "
                             "save_world first, or pass discard_unsaved: true");
                     }
                 } else if (w.is_open()) {
                     return CommandResult::failure(
                         "the world in " + path_to_utf8(w.folder()) +
                         " is open, its scene replaced (undo brings it back): save it, close_world, or pass "
                         "discard_unsaved: true");
                 }
             }
             const std::filesystem::path folder = utf8_path(args["folder"].get<std::string>());
             world::Scene next;
             const u64 generation = state.next_scene_generation;
             if (const auto error = w.open(folder, next, generation)) {
                 return CommandResult::failure(*error);
             }
             // Kits whose files were exported anew are cut again before the scene is shown.
             const ForgetCuts forget;
             const Recut recut = state.meshes != nullptr
                                     ? recut_kits(*state.meshes, next.kits, [&w](const world::Kit& was, const world::Kit& now) { w.mods_kit_cut_again(was, now); })
                                     : Recut{};
             // swap_scene takes the next generation: the one open() was given.
             models_as_now(next);
             auto memo = w.memo(next);
             swap_scene(state, std::move(next), context, std::move(memo));
             // The world's meshes, and those of the looks and kits its mods brought (not in its list: they are not its own).
             // With a keeper (mesh_keeper.h), only what the scene holds whatever is near (kits, prefabs, scatter,
             // looks): the rest is read in the background as the cells that use it come in.
             std::vector<std::string> meshes = state.world->index().meshes;
             if (state.keeper != nullptr) {
                 // (Those saved as plain wait for their cells; whatever the scene holds whatever is near does not.)
                 const std::vector<std::string>& later = state.world->index().meshes_later;
                 const std::unordered_set<std::string> waits(later.begin(), later.end());
                 std::erase_if(meshes, [&](const std::string& m) { return waits.contains(m); });
                 for (std::string& m : meshes_used(state.scene)) meshes.push_back(std::move(m));
                 state.keeper->world_opened();
             }
             for (const world::PersonLook& look : state.world->mods_laid().person_looks) {
                 meshes.push_back(look.mesh);
             }
             for (const world::Kit& kit : state.world->mods_laid().kits) {
                 world::each_piece(kit, [&meshes](const world::KitPiece& piece) {
                     if (piece.shape == world::Shape::mesh) meshes.push_back(piece.mesh);
                 });
             }
             if (state.meshes != nullptr) state.meshes->follow_animations(state.scene);
             // (The world's list still names the old cuts' pieces: the new ones instead.)
             if (!recut.gone.empty()) {
                 std::erase_if(meshes, [&](const std::string& path) { return recut.gone.contains(path); });
                 for (const std::string& path : meshes_used(state.scene))
                     if (MeshLibrary::cut_ask(path)) meshes.push_back(path);
             }
             // (Models of its unloaded parts are made as those come: follow_made_meshes.)
             std::erase_if(meshes, [](const std::string& path) { return is_model_path(path); });
             for (const std::string& path : meshes_used(state.scene)) {
                 if (is_model_path(path)) meshes.push_back(path);
             }
             Json mesh_errors = import_meshes(state, meshes);
             // The mods' scripts that run with this opening (the main loop loads them after this frame).
             state.mods_scripts = mods_scripts(folder, state.world->mods_laid(),
                                               state.mods_scripts_allowed_file.empty() ? std::filesystem::path()
                                                                                       : path_from_utf8(state.mods_scripts_allowed_file));
             state.mods_scripts.session = state.world->session();
             std::error_code error;
             Json result = {{"folder", path_to_utf8(std::filesystem::absolute(folder, error))},
                            {"cells", state.world->index().cells.size()}};
             recut.add_to(result);
             if (!mesh_errors.empty()) result["mesh_errors"] = std::move(mesh_errors);
             return CommandResult::success(std::move(result));
         }});

    add(registry,
        {"save_world",
         "Saves the open world: world.json and each 64 m cell whose entities or terrain tile changed (only "
         "those files are written; a cell left empty loses its file). With a folder and no "
         "world open, makes a new world there from the scene and opens it (the folder must "
         "not hold one). Cells with unsaved edits never unload, so nothing is lost by "
         "flying away; saving lets them go. Making a new world is refused while one is open "
         "(close_world first); when the scene is no longer the open world's (new_scene replaced it), `replace_open` true closes "
         "that world once the new folder is found fit, and what was not saved in it is lost. With mods on (list_mods), the places, person looks, routines, behaviours, kits and people mods "
         "brought are not written (the world's files stay its own, and its own thing of a name a mod replaced is kept "
         "as it was); a change made to one of those is not saved (nor one made anew under such a name), and they are named in "
         "`mods_things_not_saved` (names only, at most 32; `mods_things_not_saved_count` is how many there are). "
         "Refused when the world's people would need what only a mod brings, or its entities or scatter place a kit only a mod brings. "
         "With `snapshot` (default true) the view as it is now (no editor panels) is kept as the world's picture in the Assets "
         "panel (snapshot.png in its folder; not when it has a picture of its own, set_asset_picture, while playing or "
         "simulating, or when nothing changed and it has one); `snapshot` in the result says whether one was taken.",
         Json::parse(R"({"type": "object", "additionalProperties": false,
             "properties": {"folder": {"type": "string", "minLength": 1, "maxLength": 1024},
                            "replace_open": {"type": "boolean"},
                            "snapshot": {"type": "boolean"}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.world == nullptr) {
                 return CommandResult::failure("worlds are not available in this editor");
             }
             WorldStreaming& w = *state.world;
             const bool active = w.active(state.scene_generation);
             const PhysicsState::GroundAsSaved as_saved(state.physics, state.scene); // not the dents of simulating
             WorldStreaming::Saved saved;
             if (args.contains("folder")) {
                 const std::filesystem::path folder = utf8_path(args["folder"].get<std::string>());
                 std::error_code a;
                 if (active && std::filesystem::equivalent(folder, w.folder(), a) && !a) {
                     if (state.far_ground != nullptr) state.far_ground->wait_reads(); // a file read stays open (Windows)
                     saved = w.save(state.scene, meshes_used(state.scene, false));
                 } else if (active) {
                     return CommandResult::failure(
                         "the open world is saved in " + path_to_utf8(w.folder()) +
                         "; saving it to another folder is not supported yet (copy the folder)");
                 } else {
                     saved = w.create(folder, state.scene, state.scene_generation, meshes_used(state.scene, false), args.value("replace_open", false));
                 }
             } else if (active) {
                 if (state.far_ground != nullptr) state.far_ground->wait_reads(); // a file read stays open (Windows)
                 saved = w.save(state.scene, meshes_used(state.scene, false));
             } else {
                 return CommandResult::failure(
                     w.is_open() ? "the scene is no longer the open world's (new_scene or load_scene "
                                   "replaced it; undo brings it back); give a folder to make a new world"
                                 : "no world is open: give a folder to make one from the scene");
             }
             // Chunks written before a failure are on disk: the far ground takes them either way.
             if (state.far_ground != nullptr) state.far_ground->saved(saved);
             if (state.saves != nullptr) state.saves->world_saved();
             if (!saved.error.empty()) {
                 return CommandResult::failure(saved.error);
             }
             std::error_code error;
             // Not while a game is played or simulated (a script's save there must not stop the frame for a
             // picture), nor when nothing changed and it has one already.
             const bool in_game = (state.play != nullptr && state.play->playing()) || (state.physics != nullptr && state.physics->simulating());
             const bool unchanged = saved.cells_written == 0 && saved.cells_removed == 0 &&
                                    std::filesystem::exists(w.folder() / path_from_utf8(std::string(k_folder_snapshot)), error);
             const bool snapshot = args.value("snapshot", true) && !in_game && !unchanged && write_world_snapshot(state, w.folder()).empty();
             Json result = {{"folder", path_to_utf8(std::filesystem::absolute(w.folder(), error))},
                            {"snapshot", snapshot},
                            {"cells_written", saved.cells_written},
                            {"cells_removed", saved.cells_removed},
                            {"cells", saved.cells},
                            {"chunks_written", saved.chunks_written}};
             if (!saved.mods_not_kept.empty()) {
                 // (Named, at most a few: they are what the person may think was saved.)
                 Json names = Json::array();
                 for (usize i = 0; i < saved.mods_not_kept.size() && i < 32; ++i) {
                     names.push_back(saved.mods_not_kept[i]);
                 }
                 result["mods_things_not_saved"] = std::move(names);
                 result["mods_things_not_saved_count"] = saved.mods_not_kept.size();
             }
             return CommandResult::success(std::move(result));
         }});

    add(registry,
        {"close_world",
         "Stops streaming the open world. The scene stays as it is (the cells loaded now), as a "
         "plain scene; edits not saved with save_world are no longer saved to the world. Not "
         "undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.world == nullptr || !state.world->is_open()) {
                 return CommandResult::failure("no world is open");
             }
             state.world->close();
             return CommandResult::success({{"closed", true}});
         }});

    add(registry,
        {"get_world",
         "The open world's streaming: cells with a file, loaded, being read, parsed and waiting, "
         "failed (see the log), cells with unsaved edits, entities in the scene, cells whose file "
         "holds terrain (ground) and tiles loaded and unloaded, cells that load from farther than the rest "
         "because a giant character stands in them (seen_far), cells play keeps loaded however far the camera "
         "goes because something live is in them (held: a walker, a knocked body, a ragdoll), the far ground (coarse chunks of "
         "the terrain past the loaded cells: files, loaded, with a mesh, drawing, by level), and the "
         "streaming settings.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             if (state.world == nullptr || !state.world->is_open()) {
                 return CommandResult::success({{"open", false}});
             }
             WorldStreaming& w = *state.world;
             const StreamingStats s = w.stats();
             return CommandResult::success(
                 {{"open", true},
                  {"active", w.active(state.scene_generation)},
                  {"folder", path_to_utf8(w.folder())},
                  {"cells", s.cells},
                  {"loaded", s.loaded},
                  {"reading", s.reading},
                  {"waiting", s.waiting},
                  {"failed", s.failed},
                  {"unsaved_cells", w.active(state.scene_generation) ? w.unsaved_cells(state.scene) : 0},
                  {"unsaved_settings", w.active(state.scene_generation) && w.unsaved_settings(state.scene)},
                  {"entities", state.scene.size()},
                  {"entities_loaded", s.entities_loaded},
                  {"entities_unloaded", s.entities_unloaded},
                  {"ids_changed", s.ids_changed},
                  {"ground", s.ground},
                  {"tiles_loaded", s.tiles_loaded},
                  {"tiles_unloaded", s.tiles_unloaded},
                  {"seen_far", s.seen_far},
                  {"held", s.held},
                  {"far_ground", state.far_ground != nullptr ? far_ground_json(*state.far_ground) : Json(nullptr)},
                  {"meshes", meshes_kept_json(state)},
                  {"streaming", streaming_json(*state.world, state.far_ground, state.scatter, state.keeper)}});
         }});

    add(registry,
        {"set_world_streaming",
         "Sets how far around the camera world cells load (load_radius, metres on the ground), "
         "how much further they unload (unload_margin), how many entities join the scene per "
         "frame (entities_per_frame; more loads faster, fewer keeps frames even), how many cell "
         "files are read at once (reads_in_flight), how many frames pass between looks for "
         "cells to unload (unload_every), how many cells may unload in one frame (unloads_per_frame; "
         "the rest go in the next frames), and how far the far ground's level-1 (512 m) and level-2 "
         "(4096 m) chunks load (far_radius_1, far_radius_2; level 1 should reach past load_radius by "
         "about 5800 m), and how far the scatter layers' plants are placed as instances (scatter_radius, "
         "metres, 2048 as it comes; past it their far tiles stand for them: less for trees of many "
         "triangles, a few hundred metres), and how long a mesh of the world's list that nothing in the scene uses waits before it rests: out of the renderer and memory, read again in the background as soon as a cell or an edit uses it (mesh_rest_seconds, 30 as it comes; 0: meshes stay as imported). For this session only, each till the world's own is changed or a world with another is opened: set_run_settings keeps the distances with the world. Not undoable: a view setting.",
         Json::parse(R"({"type": "object", "additionalProperties": false, "properties": {
             "load_radius": {"type": "number", "minimum": 64, "maximum": 8192},
             "unload_margin": {"type": "number", "minimum": 0, "maximum": 10000},
             "entities_per_frame": {"type": "integer", "minimum": 1, "maximum": 1000000},
             "reads_in_flight": {"type": "integer", "minimum": 1, "maximum": 256},
             "unload_every": {"type": "integer", "minimum": 1, "maximum": 10000},
             "unloads_per_frame": {"type": "integer", "minimum": 1, "maximum": 1000000},
             "scatter_radius": {"type": "number", "minimum": 128, "maximum": 16384},
             "far_radius_1": {"type": "number", "minimum": 0, "maximum": 65536},
             "far_radius_2": {"type": "number", "minimum": 0, "maximum": 131072},
             "mesh_rest_seconds": {"type": "number", "minimum": 0, "maximum": 86400}}})"),
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.world == nullptr) {
                 return CommandResult::failure("worlds are not available in this editor");
             }
             StreamingSettings& k = state.world->settings;
             k.load_radius = args.value("load_radius", k.load_radius);
             k.unload_margin = args.value("unload_margin", k.unload_margin);
             k.entities_per_frame = args.value("entities_per_frame", k.entities_per_frame);
             k.reads_in_flight = args.value("reads_in_flight", k.reads_in_flight);
             k.unload_every = args.value("unload_every", k.unload_every);
             k.unloads_per_frame = args.value("unloads_per_frame", k.unloads_per_frame);
             if (state.far_ground != nullptr) {
                 FarGroundSettings& f = state.far_ground->settings;
                 f.radius[0] = args.value("far_radius_1", f.radius[0]);
                 f.radius[1] = args.value("far_radius_2", f.radius[1]);
             }
             if (state.scatter != nullptr) {
                 state.scatter->radius = args.value("scatter_radius", state.scatter->radius);
             }
             if (state.keeper != nullptr && args.contains("mesh_rest_seconds")) {
                 const double rest = args["mesh_rest_seconds"].get<double>();
                 state.keeper->settings.on = rest > 0.0;
                 if (rest > 0.0) state.keeper->settings.rest_seconds = rest;
             }
             return CommandResult::success(streaming_json(*state.world, state.far_ground, state.scatter, state.keeper));
         }});

    add(registry,
        {"import_mesh",
         "Imports a glTF (.gltf with its buffers), .glb or .fbx file (FBX: any units and up axis, read in metres with Y up; "
         "skins, blend shapes, clips and the colour and normal maps that are files in its folder) and builds its cluster LOD, so "
         "entities can draw it (create_entity with mesh). Returns its triangle and cluster "
         "counts. Already-imported files return at once unless reload is true (to pick up "
         "changes). Large files take a few seconds. Returns the file's own look too (material: "
         "the material with the most triangles: its values and maps; images inside the file named "
         "\"file.glb#image2\"), which entities given this mesh take, under any base_color, roughness, metallic, "
         "emissive or maps given with it. A file using 2 to 32 materials is drawn in parts (parts: each "
         "material's name and triangles, most first): the first part takes the entity's look, the others "
         "the file's own looks under the entity's sway, flutter, sides and cut-out (or a look the entity gives "
         "it by name: parts on create_entity and set_entity). A character's hairstyle comes in as hair cards by "
         "itself: a part whose material is a cut-out or blended one with a base colour map and hair, lash, brow or "
         "beard as a word of its name (\"Hair_Cards\", \"EyeLashes\"; English names only) is hair_cards, two-sided "
         "and cut out at the file's cutoff (0.4 when blended) whatever the entity's sides and cut-out, is never the "
         "first part, and is listed with hair_cards true; tune it or take it off with parts. Any other part whose "
         "material is a cut-out or blended one with a base colour map (a dress with holes, a fence; the file needs "
         "uvs) is cut out by the map at the file's cutoff (0.4 when blended, warned of: soft edges turn hard) while "
         "the entity has no alpha_cutoff of its own, two-sided if the file or the entity says so (listed with cut_out "
         "true); on the first part (or the only material) entities, kits and scatter given the file take its cutoff and sides, "
         "and leaves (a cut-out named so, or a material whose extras say giant_leaves) their translucency, canopy and both "
         "sides, under any given with it, and the solid parts keep the file's sides; a map with nothing under the cutoff costs nothing, it draws as a solid. A clear shell (blended, its "
         "base colour's alpha under 0.4: a cornea over an eye, a window pane) is not drawn on entities (hidden "
         "true) unless the entity gives the part a look, which draws it solid; scatter items and kit pieces cannot. "
         "A glow map (emissive) that cannot be read leaves the "
         "part without its glow, warned of: give maps.emissive or emissive on the entity or part. Cut-out materials with no map, a character's first part, and hair alone in its file "
         "draw solid and are warned of. (More than 32, or more than 8 scattered: drawn whole with "
         "the busiest material, its maps only if it covers three quarters of the triangles.) `reload` of a character "
         "reads its animation files (add_animations) again too, and `reload` of an animation file alone reads it again "
         "and gives its characters their clips anew (returning `animation_file` true and its `characters`). Not "
         "undoable: it loads an asset and changes no entity.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"reload", {{"type", "boolean"}}},
                {"background",
                 {{"type", "boolean"},
                  {"description", "Read it in the background while the editor goes on: the answer is loading: true with "
                                  "how far it is until it is there. Ask again, the same way."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.meshes == nullptr) {
                 return CommandResult::failure("meshes cannot be imported in this editor");
             }
             const std::string path = args["path"].get<std::string>();
             // An animation file a character's clips came from (add_animations): read again, and its
             // characters given their clips anew. (Not a mesh of its own unless it is imported as one.)
             if (args.value("reload", false) && state.meshes->is_animation_file(path)) {
                 std::string error;
                 const std::vector<std::string> characters = state.meshes->reload_animations(path, error);
                 if (!error.empty()) return CommandResult::failure(MeshLibrary::normalize(path) + ": " + error);
                 if (state.meshes->find(path) == nullptr) {
                     return CommandResult::success({{"path", MeshLibrary::normalize(path)}, {"animation_file", true},
                                                    {"characters", characters}});
                 }
             }
             if (args.value("background", false)) {
                 if (state.play != nullptr && state.play->playing()) {
                     return CommandResult::failure("playing: a file is imported in the background while editing (play off first)");
                 }
                 const MeshLibrary::Loading l = state.meshes->load_later(path, args.value("reload", false));
                 if (!l.done) {
                     Json far = loading_json(MeshLibrary::normalize(path), l);
                     far["loading"] = true;
                     return CommandResult::success(std::move(far));
                 }
                 state.meshes->forget_loading(path);
                 if (l.loaded.mesh == nullptr) return CommandResult::failure(l.loaded.error);
                 return CommandResult::success(mesh_json(*l.loaded.mesh));
             }
             const MeshLibrary::Loaded m = args.value("reload", false) ? state.meshes->reload(path)
                                                                        : state.meshes->load(path);
             if (m.mesh == nullptr) {
                 return CommandResult::failure(m.error);
             }
             return CommandResult::success(mesh_json(*m.mesh));
         }});

    add(registry,
        {"list_meshes", "Lists the imported meshes with their triangle and cluster counts.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             Json list = Json::array();
             if (state.meshes != nullptr) {
                 for (const auto& m : state.meshes->meshes()) {
                     // (A choppable tree's own cut meshes are part of it: not listed.)
                     if (m->path.find(MeshLibrary::k_chop_marker) == std::string::npos && m->path.find(MeshLibrary::k_cut_marker) == std::string::npos && m->path.find(MeshLibrary::k_stretch_marker) == std::string::npos && !m->path.starts_with(MeshLibrary::k_box_prefix) && !m->path.starts_with(MeshLibrary::k_wedge_prefix)) list.push_back(mesh_json(*m));
                 }
             }
             Json on_the_way = Json::array();
             if (state.meshes != nullptr) {
                 for (const auto& [path, l] : state.meshes->loading()) on_the_way.push_back(loading_json(path, l));
             }
             return CommandResult::success({{"meshes", std::move(list)}, {"loading", std::move(on_the_way)}});
         }});

    add(registry,
        {"get_textures",
         "Lists the material textures (image files that drawn materials' maps name), each with "
         "its status: cooking (in the background, two at a time; materials draw their plain "
         "values meanwhile), ready (with its size, mips, the bytes on the GPU now, full_bytes "
         "with every level, and whether it came from the cache in giant_cache/textures), failed "
         "(with why) or unloaded (no drawn material used it for about 10 s, so it left the GPU; "
         "it loads again from the cache when used). Ready textures stream: first_mip is the "
         "sharpest level on the GPU (0 = full size), tail_mip the level kept at least (256 "
         "texels a side for sizes that halve evenly, put up first), wanted_mip the sharpest level the screen asked for "
         "lately (null: not drawn lately) and reading whether finer levels are on their way. "
         "Sharper levels load where drawn up close and leave again when no longer needed, "
         "within a GPU memory budget. Cooked at most 4096 texels a side. wait: true asks for "
         "every map the scene names and blocks until all are cooked and wholly on the GPU "
         "(before a screenshot that must show them sharp, e.g. straight after moving the camera "
         "close: streaming takes a few frames).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"wait", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             Json list = Json::array();
             usize pending = 0;
             if (state.textures != nullptr) {
                 if (args.value("wait", false)) {
                     request_scene_textures(state); // what was given since the last frame drew
                     state.textures->finish();
                 }
                 pending = state.textures->pending();
                 for (const TextureLibrary::Entry& e : state.textures->entries()) {
                     Json j = {{"path", e.key.path},
                               {"slot", TextureLibrary::to_string(e.key.slot)},
                               {"status", TextureLibrary::to_string(e.status)}};
                     if (e.key.green_down) j["normal_green_down"] = true;
                     if (!e.key.normal.empty()) j["normal"] = e.key.normal;
                     // (Cooked with a shade worked in, or a second normal map: not the plain one of that file.)
                     if (!e.key.shade.empty()) j["shaded"] = true;
                     if (e.key.slot == TextureLibrary::Slot::normal && !e.key.second.empty()) {
                         j["normal_second"] = e.key.second;
                         j["normal_second_strength"] = e.key.strength;
                     }
                     // (A ground layer's: occlusion beside the roughness, or alone.)
                     if (!e.key.occlusion.empty()) j["occlusion"] = e.key.occlusion;
                     if (e.key.slot == TextureLibrary::Slot::roughness_metal && e.key.grey == 3) j["occlusion"] = e.key.path;
                     if (e.status == TextureLibrary::Status::ready) {
                         j["width"] = e.width;
                         j["height"] = e.height;
                         j["mips"] = e.mips;
                         j["bytes"] = e.bytes;
                         j["full_bytes"] = e.full_bytes;
                         j["first_mip"] = e.first_mip;
                         j["tail_mip"] = e.tail_mip;
                         if (e.wanted_mip == render::TextureResidency::k_not_seen) {
                             j["wanted_mip"] = nullptr;
                         } else {
                             j["wanted_mip"] = e.wanted_mip;
                         }
                         j["reading"] = e.reading;
                         j["from_cache"] = e.from_cache;
                         j["seconds"] = e.seconds;
                         if (e.key.slot == TextureLibrary::Slot::base_color) {
                             const Vec3 a = e.summary.average_at(0.0f);
                             j["average_color"] = {a.x, a.y, a.z};
                             j["coverage_half"] = e.summary.coverage_at(0.5f);
                         }
                     }
                     if (!e.error.empty()) j["error"] = e.error;
                     if (!e.warning.empty()) j["warning"] = e.warning;
                     list.push_back(std::move(j));
                 }
             }
             return CommandResult::success({{"textures", std::move(list)}, {"pending", pending}});
         }});

    add(registry,
        {"reload_textures",
         "Cooks every material texture again from its file (after editing the images; "
         "unchanged ones come back from the cache at once). Each keeps drawing its old version "
         "until the new one is ready. Not undoable: it reloads assets and changes no entity.",
         Json{{"type", "object"}, {"additionalProperties", false}}, false,
         [&state](const Json&, CommandContext&) {
             if (state.textures == nullptr) return CommandResult::failure("textures are not available in this editor");
             state.textures->reload();
             return CommandResult::success({{"pending", state.textures->pending()}});
         }});

    add(registry,
        {"get_render_settings",
         "Returns the LOD error (pixels), debug view and culling switches, plus last frame's "
         "counts of instances, draws, clusters and triangles. With gpu_culling the counts come "
         "from the GPU a frame or two late (from_gpu true); occluded_* count what the first "
         "occlusion pass hid; overflow means a GPU list was full and geometry was dropped. "
         "streaming: GPU memory for cluster geometry (pool) and how many cluster groups are "
         "loaded; detail loads over a few frames as the camera moves (waiting > 0 meanwhile). "
         "voxels: the voxel copy of the scene around the camera (bricks of 8x8x8 voxels in the "
         "GPU pool, of capacity; pending counts work still to do, a little CPU time each frame; "
         "missing bricks did not fit in the pool and overflow means it is full).",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             return CommandResult::success(render_settings_json(state));
         }});

    add(registry,
        {"set_render_settings",
         "Changes how the viewport draws. lod_error_pixels: how much simplification may show "
         "(1 = under a pixel; lower is sharper and slower). debug_view: lit (normal), clusters "
         "(each cluster coloured), lod_levels (red = full detail, then yellow, green, cyan, "
         "blue...), triangles, or voxels (the voxel copy of the scene: 0.25 m voxels near the "
         "camera, doubling with each level out to about 30 km). gpu_culling: pick clusters on the GPU (default) or the CPU. "
         "occlusion_culling: skip what is hidden behind nearer geometry (GPU culling only). "
         "mesh_shaders: draw with mesh shaders when the GPU has them, else vertex shaders. "
         "antialiasing: smooth jagged edges (SMAA, no blur in motion; lit view only). "
         "specular_antialiasing: keep fine shiny detail from sparkling. "
         "voxel_world: keep the voxel copy of the scene up to date (default on). "
         "voxel_ms_per_frame: CPU time each frame may spend building it (default 1). "
         "voxel_far_field: past far_field_distance metres (default 3000) the voxel world stands in "
         "for instances whose bounding radius is at most far_field_max_radius metres (default 50); "
         "they are not drawn as meshes (lit view, voxel_world on; last_frame.far_field.culled counts them); "
         "far_field_shadows: how dark the shadows are that those far small things cast on the ground and buildings "
         "drawn there, from their voxels (0 to 1, default 0.7; 0: none; needs shadows). "
         "planar_reflections: mirrors (entities with `mirror` on; default on; lit view with GPU culling): the "
         "world is drawn again as the mirror facing the camera shows it, and the mirror's smooth surface shows "
         "that image (last_frame.planar_reflection says whether one was drawn). planar_reflection_scale: the "
         "image's size, of the frame's (0.25 to 1, default 1; smaller is cheaper and softer). "
         "planar_reflection_distance: metres from the camera within which a mirror gets its image, fading out "
         "over the last fifth (default 60). planar_reflection_far: metres from the mirrored camera past which "
         "nothing is drawn into the image but what is big (32 m in radius or more, the ground's tiles, while 12 pixels "
         "across), the sky showing there (default 250; 0: no limit, dearer); within it, nothing under 3 pixels across. "
         "planar_water: lakes and seas mirror the world the same way (default on; needs planar_reflections and "
         "water): still water shows what stands over it sharp, off screen too, waves bend it; one reflector a "
         "frame, a mirror or a water, the one covering most of the screen (last_frame.planar_water says water's "
         "was drawn). planar_water_scale: its image's size, of the frame's (0.25 to 1, default 0.5: waves blur it). "
         "planar_water_distance: metres from the camera within which water gets its image (default 150; for a sea, "
         "the camera's height over it). planar_water_far: metres from the mirrored camera past which nothing is "
         "drawn into water's image but what is big, as for a mirror (default 500; 0: no limit; planar_reflection_far "
         "is a mirror's): further "
         "things show by the screen's reflections (within 200 m), and by the voxels' where planar_water_cone is on (default off: "
         "water with the image leaves the voxels' reflection out, its costliest part, which lay on a choppy sea as "
         "murky patches; water without the image, a river, and water past planar_water_far always trace it). Water gets a view only while the "
         "frame draws some of it, and the image has no ground textures (terrain shows its flat colour). "
         "planar_water_foliage: metres from the mirrored camera within which water's image shows the GPU grass and "
         "bushes grown for the frame (default 60; 0: none; a mirror's image never does). "
         "shadows: sun shadows from virtual shadow pages (default on; lit view with GPU culling): pages "
         "are drawn when shading first needs them and again when what casts onto them changes, at most "
         "shadow_pages_per_frame a frame (default 64); last_frame.shadows has the pool and this frame's work. "
         "gi: global illumination (default on; lit views and the voxel view, voxel_world on): bounce and "
         "sky light from the lit voxel world; up to gi_bricks_per_frame voxel bricks (default 256) are lit "
         "again a frame, new and rebuilt ones first; gi_ms_per_frame (default 1.5): fewer are lit where each "
         "costs more GPU time, to hold the pass near that many milliseconds (never under 32 bricks; 0: always "
         "gi_bricks_per_frame); last_frame.gi has this frame's work. "
         "gi_smooth_cones (default true): the cones a voxel gathers its light with take coarser voxels "
         "eight at a time, weighted by distance, so bounce light changes smoothly from voxel to voxel; "
         "false: the nearest voxel alone, cheaper, with voxel-sized squares of light on shaded ground. "
         "smooth_reflections (default true): voxel reflections take the eight voxels round each sample, "
         "weighted by distance, and a rough surface's reach ends where its cone is tens of metres wide; "
         "false: the nearest voxel alone, with voxel-sized squares of light in a rough road's reflections. "
         "reflections: glossy surfaces reflect along the mirror direction (default on; lit views): a cone "
         "through the lit voxel world as wide as the highlight (needs gi), and with screen_space_reflections "
         "(default on) a sharp reflection from the image itself where what it meets is on screen; with "
         "glossy_reflections (default on) that one is blurred as wide as a rougher surface's highlight (from "
         "this frame's light halved six times, nothing from earlier frames) and reaches roughness 0.5 instead "
         "of 0.4; off, every screen reflection is mirror sharp; glass_reflections (default on; Medium "
         "and Low graphics turn it off; needs planar_reflections): large flat panes of glass mirror by "
         "themselves, the panes of one plane sharing the frame's mirrored view (set_entity's mirror.glass "
         "false opts a pane out), a soft copy elsewhere; "
         "glass_back_walls (default on, Medium and Low graphics turn it off): a small glass thing's far wall (a cup, a "
         "bottle: under 0.6 m in radius) shows through its near one, glass drawn a second time for its last "
         "surface in each pixel (last_frame.reflections.glass_back_walls: it was); "
         "last_frame.reflections says which are on. "
         "ambient_occlusion: creases, corners and contact darken the ambient light and reflections, found "
         "in this frame's depth out to ambient_occlusion_radius metres (default 1), and the ambient light "
         "comes from the open direction there (default on; lit views; last_frame.ambient_occlusion). "
         "near_light: light bounced between things nearer than ambient_occlusion_radius, too close for the "
         "voxel bounce light (a red rug tints a wall's foot), from this frame's lit picture, times "
         "near_light_strength (0 to 4, default 1); needs ambient_occlusion (default on; the lit view; "
         "last_frame.near_light). "
         "half_size_bounce: the bounce light (gi) worked out in a pass of its own, once for each 2 x 2 pixels, and "
         "taken up by the pixels round it that show the same surface; any other works its own out (default on; "
         "lit views with gi; last_frame.half_size_bounce). "
         "(With multisampling an edge pixel's other surfaces are listed and shaded in a pass of their own, GPU timing "
         "\"edge surfaces\", then mixed in by shading: last_frame.edge_pass, edge_room, the surfaces it has room for; past "
         "it each pixel's largest other alone.) "
         "contact_shadows: the small shadows the sun's shadow maps are too coarse for (a cup on a table, "
         "the crease under a rock), from this frame's depth marched towards the sun for "
         "contact_shadow_length metres (default 0.3, never past 48 pixels; default on; lit views; "
         "last_frame.contact_shadows). "
         "shadow_softness: the sun's shadows have edges that widen with the distance to what casts them "
         "(sharp at a post's foot, soft at its top's; 1: the real sun; 0.5: the default; 0: hard edges "
         "everywhere, the cheapest; up to 4: a hazier sun; nothing is blended over frames). "
         "shadow_edge_pixels: a sun shadow's slanted edge is drawn as a straight line where its texels cover "
         "more pixels than this (default 2.5; more is cheaper). "
         "subsurface_scattering: skin (set_entity's skin) spreads its light under the surface in a pass of "
         "its own after shading, red furthest (default on; lit views; last_frame.subsurface_scattering: it "
         "ran); off, skin takes its light where it lands (its two-lobe highlight and light through thin "
         "parts stay). "
         "skin_relief: characters' skin near the camera (a character whose skin has relief is posed even "
         "with nothing to play while near and relief is on, after those with something to play: "
         "get_animation) is cut finer where its triangle edges pass "
         "4 pixels on screen, rounded and pushed out by its displacement map (set_entity's skin "
         "displacement, displacement_depth, relief_levels), so a giant's outline and pores keep real depth "
         "(default on; GPU culling, the main view; at most 262144 refined triangles a frame, past that "
         "every edge is cut coarser alike; last_frame.skin_relief: refined triangles, clusters drawn as "
         "relief, clusters left plain for want of room, and the budget step used, each 2^(1/2) coarser, "
         "8: none). "
         "glow_light: what glows (a material's emissive) lights what is round it, as bounce light (default on; with "
         "gi): screens, signs, lava, tubes, by their size, colour and brightness, with no lamps to place; set_entity's "
         "glow_light false leaves one out, as does a lamp in it (last_frame.gi.glowing: things that glow, glow_lights: "
         "the lights made of them). "
         "gi_characters: characters in the bounce light (default on; with gi): their bodies (the same capsules) "
         "shade the voxel world's light from the sun, so the ground in a character's shadow bounces none, hide "
         "their share of its sky, and send on the sunlight that falls on them in their colour, so a sunlit "
         "character tints what is near; character_occlusion keeps the shade within 4 radii of a capsule, this "
         "adds what lies past it, out to 8; bricks near bodies that moved are lit again ahead of the rest, with "
         "up to a quarter of gi_bricks_per_frame (last_frame.gi.bodies: capsules the bricks lit this frame "
         "took). "
         "character_occlusion: characters' bodies (their hit capsules) shut the sky's and bounced light out "
         "round them, a person darkening the ground about their feet, and give some back in their own colour "
         "(default on; lit views; last_frame.occluders: capsules used, 1024 in view at most, within 150 m, a giant's "
         "thicker limbs from as much farther as they are thicker; last_frame.shadows.soft_reach: the widest soft "
         "shadow edge, 0.5 m, up to 4 m under a giant; last_frame.sky.cover_bodies: big bodies stopping the rain "
         "that falls under them). "
         "water: the scene's lakes, rivers and sea drawn (waves from the wind, the bed seen through shallow "
         "water, reflections, foam at the shore; default on; the lit view; last_frame.water: triangles drawn, "
         "dropped bad ones, overflow past the caps, broken_lakes: lakes not drawn as their shore crosses itself, "
         "underwater: some of the view under the water the camera is in, seen dimmed by it, the surface from "
         "below and caustics on the bed; caustics show from above too; swell: the most the sea's swell "
         "rises over its still level now, metres, times a sea's waves: longer and higher the stronger the "
         "wind, floating bodies and swimmers ride it). "
         "particles: smoke, sparks and the like drawn, lit like the scene round them (default on; the lit "
         "view; off, they are still born and age, unseen; last_frame.particles.drawn says when they were). "
         "local_lights: the lamps entities and kit pieces carry (their lamp settings) light the scene "
         "(default on; lit views; last_frame.lights says how many were in view, light_overflow when the "
         "furthest were left out). "
         "light_occlusion: lamps whose whole reach a recent frame's depth hid (behind walls, floors, hills) are "
         "left out of shading and shadows (default on; needs gpu_culling and occlusion_culling; "
         "last_frame.lights_hidden counts them). "
         "local_shadows: lamps with shadows on cast them (the nearest 128 in view; needs shadows; default on); "
         "their shadow tiles are kept and drawn again only when the lamp or something near it changes, at "
         "most local_shadow_faces_per_frame faces a frame (a spot is one, a point lamp six; default 24); "
         "a lamp far enough that a texel of a small tile (a quarter of the room) covers no more than "
         "local_shadow_small_texels pixels takes small tiles (default 1; 0: never; up to 4: sooner, coarser), and when "
         "the room runs out the furthest lamps take small tiles so the nearest keep large ones; "
         "last_frame.lamp_shadows has the lamps shaded with shadows, faces drawn (and the GPU cullings they took, one a light) and waiting, tiles in use, how many of the lamps are on small tiles and how many found no room. "
         "physical_sky: with a weather set, the air's light scattered many times (a deeper sky, the glow "
         "after sunset), the clear air between the camera and what it sees (far land fades blue, out to "
         "aerial_distance metres, default 32000) and the ambient light taken from the sky itself all round "
         "instead of the flat sky and ground colours (default on). "
         "glass: glass materials are seen through (default on; lit views): drawn after the solid world into a "
         "buffer of their own and lit over what is behind, tinted, bent and (rough glass) blurred, in one pass "
         "with nothing blended over frames; off, or in a debug view, glass is drawn solid (last_frame.glass says "
         "its pass ran: glass with its bounds in the view; the GPU pass \"glass\"). "
         "air_light: light shafts, and lamps lit in fog (default on; with a weather set; lit views): the fog within "
         "air_light_distance metres (default 300) is darker where the sun's shadows fall through it, lamps light "
         "the fog and dust round them with their shadows, and air_dust (what the dust in the air scatters per "
         "metre, default 0.0001; 0: none) shows shafts and lamps' glow on a clear day too; in froxels over the "
         "view every frame, nothing blended over frames (last_frame.air_light says it was worked out; the GPU "
         "timing is \"air light\"). "
         "auto_exposure: the image's brightness follows the scene's as eyes adapt (default on; lit views): "
         "measured every frame (read back a frame or two later), its middle brought to middle grey, raised "
         "by exposure_compensation stops (default 0), kept within exposure_min to exposure_max stops "
         "(default -16 to 3.6: a dark place is brightened no further, unless that leaves it more than exposure_dark stops, default 2.5, under: a moonless night is not left black; with exposure_bright, default on, the view's bright part by day is kept from burning under a dark wood's crowns), eased at exposure_speed_up stops a second brightening (default 3) and "
         "exposure_speed_down darkening (default 1.5); set_lighting's exposure multiplies it (alone when "
         "off). bloom: light spread round bright things (default on), bloom_strength of each pixel's light "
         "(default 0.04). night_vision: light too dim for colour (moonlight, starlight) goes a cool grey as eyes see it in the dark, lamplit and daylit things keep theirs (0 to 1, default 1). tone_mapper, changed freely while the game runs at no cost: pbr_neutral (default: base colours true), agx (Blender's: "
         "bright colours go gently to white), agx_punchy (more contrast and colour), agx_golden (warm, soft), aces (film-like, "
         "Godot's and Unity's), aces_fast (the quick ACES fit most games used), filmic (Hable's, Uncharted 2), gran_turismo "
         "(Uchimura's), lottes (AMD's), reinhard, reinhard_luminance (hue kept), unreal_classic (Unreal Engine 3's), linear "
         "(none, clipped) or exposure_bands (an exposure check: one-stop colour bands, cyan middle grey). tone_white: the "
         "exposed light that comes out white with aces, filmic, lottes and both reinhards (default 6). tone_contrast: stops from middle "
         "grey scaled before the curve (default 1: none). tone_saturation: colour after it (default 1; 0 grey). tone_toe: how much "
         "pbr_neutral darkens dim places and strengthens their colours (default 0.5; 1: its own curve; 0: not at all, and all a little lighter). "
         "The picture's look (Unity's and Godot's colour adjustments; in the image's last pass, free when all are their "
         "defaults): grade_temperature (-1 cool to 1 warm) and grade_tint (-1 green to 1 magenta), the white balance before the "
         "tone mapper; grade_lift ([r, g, b], -0.5 to 0.5: added to the darks), grade_gamma ([r, g, b], 0.25 to 4: the "
         "middle, over 1 brighter) and grade_gain ([r, g, b], 0 to 4: times all) after it; vignette (0 to 1: the corners "
         "darkened) from vignette_start of the way out to the corner (0 to 0.95, default 0.4); film_grain (0 to 1: fine "
         "noise anew each frame, nothing blended between frames). depth_of_field (default off; for cutscenes, photos and "
         "close-ups): what is dof_range metres either side of dof_focus metres from the camera stays sharp (defaults 1 and "
         "10); past that it blurs, fully so dof_falloff metres further on (default 10; nearer than the focus over the same "
         "or what room there is), by dof_blur at most (0 to 1, default 0.5: of 1.5% of the picture's height in radius). One "
         "pass at half size from this frame alone; off, it costs nothing. Particles and other see-through things blur as "
         "what is behind them. hdr_output (default on): HDR10 output where the window's screen is in "
         "HDR mode (Windows' Use HDR): the picture as on an SDR screen up to the middle of the curve, highlights carried on to "
         "the screen's peak; hdr_paper_white_nits how bright white paper and the UI are (80 to 1000, default 200), "
         "hdr_peak_nits the brightest shown (400 to 10000; 0, the default: the screen's own). last_frame.hdr says if it is on "
         "and what the screen is. last_frame.exposure has this frame's multiplier and the scene's measured "
         "brightness in stops. "
         "clouds: with a weather set (set_weather), its clouds marched at half resolution, cloud_steps "
         "steps a ray (default 48; fewer is faster and grainier), and cloud_shadows their shadows on the "
         "ground (both default on; last_frame.sky says what drew). "
         "precipitation: the weather's rain or snow drawn falling; wet_surfaces: the ground wet (darker, "
         "glossier, puddles) and snow on what faces up; weather_cover: a map from above made from the voxel "
         "world keeps both off what is sheltered (all default on). "
         "wet_shores: the ground under the water and in a band over its edge wet, darker and glossier by what "
         "it is made of (default on; last_frame.sky.wet_shores says whether a shore map was read). "
         "water_shoaling: the sea's swell dies away over shallows and on dry ground within 192 m of the camera "
         "(default on; off: the swell as over deep water everywhere; last_frame.sky.water_bed says whether the "
         "ground's heights were read, water_lips whether breakers' lips were drawn). "
         "water_breakers: the sea's waves run in to its shores as breakers of its own surface there too "
         "(rising, a lip curling over, a bore, a sheet up the beach; default on; off: bands of foam on a flat sea). "
         "water_chop: the wind's thousands of shorter waves over the sea's swell, from a wind sea's spectrum: "
         "crests pinch, the surface glitters with their slopes, whitecaps where they fold (default on; off: the "
         "swell's few long waves alone; last_frame.sky.water_chop says whether seas were drawn with it). "
         "water_ripples: lakes, ponds and rivers take their fine waves from a real sea's slopes, sliding over still "
         "water and carried down running water (default on; off: a few made-up waves alone; "
         "last_frame.sky.water_ripples says whether water was drawn with them). "
         "water_wakes: rings round what falls or bobs in the water and wakes behind who wades or swims and what "
         "floats by, with foam behind what is fast (default on; last_frame.sky.water_wakes says whether any were drawn). "
         "water_shafts, water_specks: under water, how strong the shafts of sunlight are (0: none, 1: as real, default, to 3) and "
         "how many specks drift in it (0: none, 1: by its turbidity, default, to 3). "
         "water_line: with the view half under, how broad the band of water clinging to the lens is (0: a hard edge, 1: as real, "
         "default, to 3; last_frame.sky.water_line says whether it was drawn). "
         "water_foam_pictures: foam is drawn through built-in pictures of real foam, a sea's lace and a river's white "
         "water (default on; off: through a pattern of cells worked out, which read as a honeycomb where foam lay thin). "
         "water_parts_off: for measuring what the water's shading costs, the parts of it left out, bits added: 1 what "
         "stands in the water, 2 the made-up waves, 4 the chop's slopes, 8 shadows on it, 16 caustics, 32 the water's "
         "own colour, 64 lumps of froth, 128 the chop's whitecaps, 256 the sky in the mirror, 512 lamps, 1024 the air "
         "in front of it (the picture is wrong with any of these set), 2048 the leaving out of the sea under other water "
         "(the picture is the same; default 0). "
         "debug_view lighting shows the lit view in plain white (the light alone); shadow_search and "
         "shadow_filter show how the sun's soft shadow edge was found and filtered (see docs). "
         "View state: not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"lod_error_pixels", number(0.1, 64, "Pixels of error allowed. Default 1.")},
                {"debug_view", {{"enum", {"lit", "clusters", "lod_levels", "triangles", "voxels", "lighting", "far_woods", "diffuse_light", "specular_light", "bounce_light", "shadow_search", "shadow_filter"}}}},
                {"gpu_culling", {{"type", "boolean"}}},
                {"occlusion_culling", {{"type", "boolean"}}},
                {"mesh_shaders", {{"type", "boolean"}}},
                {"antialiasing", {{"type", "boolean"}}},
                {"specular_antialiasing", {{"type", "boolean"}}},
                {"voxel_world", {{"type", "boolean"}}},
                {"voxel_ms_per_frame", number(0, 100, "Milliseconds. Default 1.")},
                {"voxel_far_field", {{"type", "boolean"}}},
                {"far_field_distance", number(0, 1e6, "Metres from the camera. Default 3000.")},
                {"far_field_max_radius", number(0, 1e6, "Metres. Default 50.")},
                {"far_field_shadows", number(0, 1, "How dark far small things' shadows are on what is drawn past far_field_distance. Default 0.7; 0: none.")},
                {"planar_reflections", {{"type", "boolean"}}},
                {"planar_reflection_scale", number(0.25, 1, "A mirror's image, of the frame's size. Default 1.")},
                {"planar_reflection_distance", number(0, 10000, "Metres within which a mirror gets its image. Default 60.")},
                {"planar_reflection_far",
                 number(0, 100000, "Metres past which nothing is drawn into a mirror's image. Default 250; 0: no limit.")},
                {"planar_water", {{"type", "boolean"}}},
                {"planar_water_cone", {{"type", "boolean"}}},
                {"planar_water_scale", number(0.25, 1, "Water's mirror image, of the frame's size. Default 0.5.")},
                {"planar_water_distance", number(0, 10000, "Metres within which water gets its mirror image. Default 150.")},
                {"planar_water_far", number(0, 100000, "Metres past which nothing but big things is drawn into water's image. Default 500; 0: no limit.")},
                {"planar_water_foliage", number(0, 1000, "Metres within which water's image shows the GPU grass and bushes. Default 60; 0: none.")},
                {"shadows", {{"type", "boolean"}}},
                {"shadow_pages_per_frame", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4096},
                                            {"description", "Pages drawn a frame at most. Default 64."}}},
                {"gi", {{"type", "boolean"}}},
                {"gi_bricks_per_frame", {{"type", "integer"}, {"minimum", 1}, {"maximum", 4096},
                                         {"description", "Voxel bricks lit a frame at most. Default 256."}}},
                {"gi_ms_per_frame", number(0, 100, "GPU milliseconds the gi pass is held near. Default 1.5; 0: no cap.")},
                {"gi_smooth_cones", {{"type", "boolean"}}},
                {"smooth_reflections", {{"type", "boolean"}}},
                {"reflections", {{"type", "boolean"}}},
                {"screen_space_reflections", {{"type", "boolean"}}},
                {"glossy_reflections", {{"type", "boolean"}}},
                {"glass_reflections", {{"type", "boolean"}}},
                {"glass_back_walls", {{"type", "boolean"}}},
                {"ambient_occlusion", {{"type", "boolean"}}},
                {"ambient_occlusion_radius", number(0.1, 4, "Metres creases and contact are looked for out to. Default 1.")},
                {"near_light", {{"type", "boolean"}}},
                {"near_light_strength", number(0, 4, "How much of the near bounce light is added. Default 1.")},
                {"half_size_bounce", {{"type", "boolean"}}},
                {"contact_shadows", {{"type", "boolean"}}},
                {"contact_shadow_length", number(0.05, 2, "Metres contact shadows are looked for towards the sun. Default 0.3.")},
                {"shadow_softness", number(0, 4, "How soft the sun's shadows get with distance from what casts them. 1: the real sun; 0.5: the default; 0: hard.")},
                {"shadow_edge_pixels", number(1, 60, "A sun shadow's slanted edge is drawn straight where its texels cover more pixels than this. More is cheaper. Default 2.5.")},
                {"foliage", {{"type", "boolean"}, {"description", "Dense scatter layers (grass, twigs, pebbles) grown by the GPU about the camera. Default on."}}},
                {"foliage_distance", number(0.25, 2, "Times each dense layer's reach it grows out to. Default 1.")},
                {"assemblies", {{"type", "boolean"}, {"description", "Plants made as assemblies (a trunk and parts placed many times) drawn near as their parts, far as one merged mesh. Default on; off: always the merged mesh."}}},
                {"assembly_reach", number(0, 100000, "Metres out to which assemblies may be drawn as their parts (where their merged mesh would show). Default 400.")},
                {"far_grass", number(0, 1, "Past where dense grass grows (the last third of its reach, and on), the ground takes its colour by how thick it stands there, times this. Default 1; 0: bare ground past the grass.")},
                {"grass_shade", number(0, 4, "How dark dense grass makes the ground and its own lower blades (the sun and sky through its leaf). Default 1; 0: none.")},
                {"character_occlusion", {{"type", "boolean"}}},
                {"gi_characters", {{"type", "boolean"}}},
                {"glow_light", {{"type", "boolean"}}},
                {"subsurface_scattering", {{"type", "boolean"}}},
                {"skin_relief", {{"type", "boolean"}}},
                {"local_lights", {{"type", "boolean"}}},
                {"light_occlusion", {{"type", "boolean"}}},
                {"local_shadows", {{"type", "boolean"}}},
                {"local_shadow_faces_per_frame", {{"type", "integer"}, {"minimum", 1}, {"maximum", 384},
                                                  {"description", "Lamp shadow faces drawn a frame at most. Default 24."}}},
                {"local_shadow_small_texels", number(0, 4, "Pixels a small lamp shadow tile's texel may cover before a far lamp takes small tiles. Default 1; 0: never.")},
                {"water", {{"type", "boolean"}}},
                {"particles", {{"type", "boolean"}}},
                {"physical_sky", {{"type", "boolean"}}},
                {"aerial_distance", number(1000, 100000, "Metres the air over the view is worked out to. Default 32000.")},
                {"glass", {{"type", "boolean"}}},
                {"air_light", {{"type", "boolean"}}},
                {"air_light_distance", number(50, 2000, "Metres from the camera light shafts and lamps in fog are worked out to. Default 300.")},
                {"air_dust", number(0, 0.01, "What the dust in the air scatters, per metre. Default 0.0001; 0: none.")},
                {"auto_exposure", {{"type", "boolean"}}},
                {"exposure_compensation", number(-10, 10, "Stops brighter than middle grey. Default 0.")},
                {"exposure_min", number(-20, 20, "Stops: the least auto exposure goes to. Default -16.")},
                {"exposure_max", number(-20, 20, "Stops: the most auto exposure goes to. Default 3.6: deep shade and night stay darker than day.")},
                {"exposure_dark", number(-1, 20, "Stops under middle grey a place that asks for more than exposure_max is left at most. Default 2.5; negative: exposure_max is the end.")},
                {"exposure_bright", {{"type", "boolean"}, {"description", "By day the view's bright part, where it is daylight (about as bright as open ground), is kept from burning though most of the view is shade: sunlit ground under a wood's crowns stays ground coloured. A room's walls by a window and a lamp's light, far under the open, change nothing. Default on."}}},
                {"exposure_speed_up", number(0, 100, "Stops a second brightening. Default 3.")},
                {"exposure_speed_down", number(0, 100, "Stops a second darkening. Default 1.5.")},
                {"local_exposure", {{"type", "boolean"}, {"description", "Bright places in the view (a window or door seen from inside) brought down and dark ones up, each by its own mean brightness, the detail inside each kept; made each frame, no history. Default off."}}},
                {"local_exposure_highlights", number(0, 1, "Of each stop a place is over middle grey, how much local exposure takes back. Default 0.25.")},
                {"local_exposure_shadows", number(0, 1, "Of each stop a place is under middle grey, how much local exposure gives. Default 0.1.")},
                {"bloom", {{"type", "boolean"}}},
                {"bloom_strength", number(0, 1, "Share of each pixel's light spread round. Default 0.04.")},
                {"grime", {{"type", "boolean"}, {"description", "Materials' grime (copies' brightness, blotches, dirt from the ground, the ground's creep, rain streaks, algae) as each asks. Default true; false to compare or measure."}}},
                {"night_vision", number(0, 1, "How much light too dim for colour (moon, stars) goes a cool grey, as eyes see in the dark. Default 1; 0 off.")},
                {"tone_mapper", {{"enum", std::vector<std::string>(std::begin(render::k_tone_mapper_names),
                                                                  std::end(render::k_tone_mapper_names))}}},
                {"colour_filter", {{"enum", std::vector<std::string>(std::begin(render::k_colour_filter_names),
                                                                    std::end(render::k_colour_filter_names))},
                                   {"description", "A colour-blind filter over the shown picture: colours such eyes confuse pushed apart, greys untouched, in the last pass (no extra one). Default none. A player's own is set_game_settings'."}}},
                {"colour_filter_strength", number(0, 1, "How much of the filter. Default 1.")},
                {"tone_white", number(0.5, 64, "Exposed light that comes out white with aces, filmic, lottes and both reinhards. Default 6.")},
                {"tone_contrast", number(0.5, 2, "Contrast around middle grey before the tone mapper. Default 1: none.")},
                {"tone_saturation", number(0, 2, "Colour after the tone mapper. Default 1; 0 grey.")},
                {"tone_toe", number(0, 1, "How much pbr_neutral darkens dim places and strengthens their colours. Default 0.5; 1: its own curve, whole; 0: none.")},
                {"grade_temperature", number(-1, 1, "White balance: -1 cool (blue) to 1 warm (orange). Default 0.")},
                {"grade_tint", number(-1, 1, "White balance: -1 green to 1 magenta. Default 0.")},
                {"grade_lift", triple(-0.5, 0.5, "[r, g, b] added to the darks of the tone mapped image, none at white. Default 0.")},
                {"grade_gamma", triple(0.25, 4, "[r, g, b] the middle of the tone mapped image; over 1 brighter. Default 1.")},
                {"grade_gain", triple(0, 4, "[r, g, b] times the tone mapped image. Default 1.")},
                {"vignette", number(0, 1, "How dark the picture's corners go. Default 0: none.")},
                {"vignette_start", number(0, 0.95, "Where the vignette begins, of the way from the middle to a corner. Default 0.4.")},
                {"film_grain", number(0, 1, "Fine noise over the picture, anew each frame. Default 0: none.")},
                {"depth_of_field", {{"type", "boolean"}}},
                {"dof_focus", number(0.05, 100000, "Depth of field: metres from the camera to what is sharp. Default 10.")},
                {"dof_range", number(0, 100000, "Depth of field: metres either side of the focus that stay sharp. Default 1.")},
                {"dof_falloff", number(0.01, 100000, "Depth of field: metres past the sharp band to full blur. Default 10.")},
                {"dof_blur", number(0, 1, "Depth of field: the most blur. Default 0.5.")},
                {"hdr_output", {{"type", "boolean"}}},
                {"hdr_paper_white_nits", number(80, 1000, "HDR: how bright white paper (SDR white, the UI) is, nits. Default 200.")},
                {"hdr_peak_nits", number(0, 10000, "HDR: the brightest shown, nits (400 to 10000); 0, the default: the screen's own.")},
                {"clouds", {{"type", "boolean"}}},
                {"cloud_steps", {{"type", "integer"}, {"minimum", 8}, {"maximum", 256},
                                 {"description", "Steps a cloud ray. Default 48."}}},
                {"cloud_shadows", {{"type", "boolean"}}},
                {"lightning", {{"type", "boolean"}, {"description", "Bolts to the ground drawn, and their flash on the land. Default on."}}},
                {"precipitation", {{"type", "boolean"}}},
                {"wet_surfaces", {{"type", "boolean"}}},
                {"weather_cover", {{"type", "boolean"}}},
                {"wet_shores", {{"type", "boolean"}}},
                {"water_shoaling", {{"type", "boolean"}}},
                {"water_breakers", {{"type", "boolean"}}},
                {"water_chop", {{"type", "boolean"}}},
                {"water_ripples", {{"type", "boolean"}}},
                {"water_wakes", {{"type", "boolean"}}},
                {"water_shafts", {{"type", "number"}, {"minimum", 0}, {"maximum", 3}}},
                {"water_specks", {{"type", "number"}, {"minimum", 0}, {"maximum", 3}}},
                {"water_line", {{"type", "number"}, {"minimum", 0}, {"maximum", 3}}},
                {"water_foam_pictures", {{"type", "boolean"}}},
                {"water_parts_off", number(0, render::k_water_parts, "Bits. Default 0.")},
                {"wind_distance", number(0, 100000, "Metres from the camera that swaying materials move in the "
                                                    "wind, fading out over the last third. 0: nothing sways. "
                                                    "Default 150.")},
                {"grow_pixels", number(0, 2, "Pixels every mesh vertex is drawn further out (texels in the sun's "
                                             "shadows). At 0.5 the thinnest thing is a pixel wide, so far "
                                             "trunks, railings and their shadows do not blink in and out as "
                                             "the camera moves. 0: off. Default 0.5.")},
                {"supersampling", number(1, 2, "The frame is drawn this many times the viewport's size each way and "
                                               "averaged down, so each pixel is the mean of several looks at the "
                                               "scene (four at 2): the edges of small far things (a forest's trees "
                                               "and their shadows) shimmer less as the camera moves. Costs GPU time with "
                                               "the pixels drawn (its square). 1: off. Default 1.")},
                {"multisampling",
                 {{"type", "boolean"},
                  {"description", "Edges drawn with several samples a pixel (multisampling_samples): a pixel an edge crosses is shaded for "
                                  "its main surfaces (multisampling_surfaces), mixed by their shares, so edges are smooth and small "
                                  "far things (a forest's crowns) shimmer much less as the camera moves, without "
                                  "blending frames. Pixels inside a surface are shaded once, as without. Default on."}}},
                {"multisampling_surfaces",
                 {{"type", "integer"}, {"minimum", 2}, {"maximum", 4},
                  {"description", "Of the surfaces an edge pixel's samples see, how many are shaded (its "
                                  "own with them, the ones with the most samples first). 2: an edge between "
                                  "two things is smooth. 3 or 4: pixels that hold more (the inside of a far "
                                  "forest) are smooth too, each costing as many shadings. Default 3."}}},
                {"multisampling_samples",
                 {{"type", "integer"}, {"enum", Json::array({4, 8})},
                  {"description", "Samples a pixel that multisampling draws edges with: 4 or 8. An edge "
                                  "crossing a pixel fades in by that many steps, so with 8 thin far things "
                                  "change half as much from frame to frame; 8 takes twice the memory and "
                                  "raster work for the samples. Default 4."}}},
                {"multisampling_hair_layers",
                 {{"type", "boolean"},
                  {"description", "Hair on cards in layers, as leaves are: a hairstyle's cards near each other in depth are one "
                                  "surface to multisampling, and a pixel of hair shades one other surface at most. The hair's "
                                  "edge against a face or the sky stays smooth; strands over strands are as sharp as the "
                                  "cut-out. Off: every layer an edge pixel sees is shaded apart (up to multisampling_surfaces), "
                                  "dearer where hair fills the screen. Default on."}}},
                {"wind_shadow_pages_per_frame",
                 {{"type", "integer"}, {"minimum", 0}, {"maximum", 4096},
                  {"description", "Shadow pages under swaying things drawn again a frame at most, so their "
                                  "shadows sway too (besides shadow_pages_per_frame). Default 32."}}},
                {"giant_shadow_pages_per_frame",
                 {{"type", "integer"}, {"minimum", 0}, {"maximum", 4096},
                  {"description", "Shadow pages under a giant whose joints moved (walking, turning, growing) "
                                  "drawn past shadow_pages_per_frame a frame at most, finest levels (nearest "
                                  "the camera) first, so her shadow keeps up with her near the player. 0: "
                                  "none past the budget. Default 96."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             // (Checked before anything changes: a refused call leaves every setting as it was.)
             if (const float peak = args.value("hdr_peak_nits", 0.0f); peak > 0.0f && peak < 400.0f) {
                 return CommandResult::failure("hdr_peak_nits: 0 (the screen's own) or 400 to 10000");
             }
             if (args.contains("tone_mapper") &&
                 std::find(std::begin(render::k_tone_mapper_names), std::end(render::k_tone_mapper_names),
                           args["tone_mapper"].get<std::string>()) == std::end(render::k_tone_mapper_names)) {
                 return CommandResult::failure("unknown tone_mapper: " + args["tone_mapper"].get<std::string>());
             }
             if (args.contains("colour_filter") &&
                 std::find(std::begin(render::k_colour_filter_names), std::end(render::k_colour_filter_names),
                           args["colour_filter"].get<std::string>()) == std::end(render::k_colour_filter_names)) {
                 return CommandResult::failure("unknown colour_filter: " + args["colour_filter"].get<std::string>());
             }
             render::RenderSettings& r = state.render_settings;
             r.lod_error_pixels = args.value("lod_error_pixels", r.lod_error_pixels);
             if (args.contains("debug_view")) {
                 r.debug_view = debug_view_from(args["debug_view"].get<std::string>());
             }
             r.gpu_culling = args.value("gpu_culling", r.gpu_culling);
             r.occlusion_culling = args.value("occlusion_culling", r.occlusion_culling);
             r.mesh_shaders = args.value("mesh_shaders", r.mesh_shaders);
             r.antialiasing = args.value("antialiasing", r.antialiasing);
             r.specular_antialiasing = args.value("specular_antialiasing", r.specular_antialiasing);
             r.voxel_world = args.value("voxel_world", r.voxel_world);
             r.voxel_ms_per_frame = args.value("voxel_ms_per_frame", r.voxel_ms_per_frame);
             r.voxel_far_field = args.value("voxel_far_field", r.voxel_far_field);
             r.far_field_distance = args.value("far_field_distance", r.far_field_distance);
             r.far_field_max_radius = args.value("far_field_max_radius", r.far_field_max_radius);
             r.far_field_shadows = args.value("far_field_shadows", r.far_field_shadows);
             r.planar_reflections = args.value("planar_reflections", r.planar_reflections);
             r.planar_reflection_scale = args.value("planar_reflection_scale", r.planar_reflection_scale);
             r.planar_reflection_distance = args.value("planar_reflection_distance", r.planar_reflection_distance);
             r.planar_reflection_far = args.value("planar_reflection_far", r.planar_reflection_far);
             r.planar_water = args.value("planar_water", r.planar_water);
             r.planar_water_scale = args.value("planar_water_scale", r.planar_water_scale);
             r.planar_water_distance = args.value("planar_water_distance", r.planar_water_distance);
             r.planar_water_far = args.value("planar_water_far", r.planar_water_far);
             r.planar_water_cone = args.value("planar_water_cone", r.planar_water_cone);
             r.planar_water_foliage = args.value("planar_water_foliage", r.planar_water_foliage);
             r.shadows = args.value("shadows", r.shadows);
             r.shadow_pages_per_frame = args.value("shadow_pages_per_frame", r.shadow_pages_per_frame);
             r.gi = args.value("gi", r.gi);
             r.gi_bricks_per_frame = args.value("gi_bricks_per_frame", r.gi_bricks_per_frame);
             r.gi_ms_per_frame = args.value("gi_ms_per_frame", r.gi_ms_per_frame);
             r.gi_smooth_cones = args.value("gi_smooth_cones", r.gi_smooth_cones);
             r.smooth_reflections = args.value("smooth_reflections", r.smooth_reflections);
             r.reflections = args.value("reflections", r.reflections);
             r.screen_space_reflections = args.value("screen_space_reflections", r.screen_space_reflections);
             r.glossy_reflections = args.value("glossy_reflections", r.glossy_reflections);
             r.glass_reflections = args.value("glass_reflections", r.glass_reflections);
             r.glass_back_walls = args.value("glass_back_walls", r.glass_back_walls);
             r.ambient_occlusion = args.value("ambient_occlusion", r.ambient_occlusion);
             r.ambient_occlusion_radius = args.value("ambient_occlusion_radius", r.ambient_occlusion_radius);
             r.near_light = args.value("near_light", r.near_light);
             r.near_light_strength = args.value("near_light_strength", r.near_light_strength);
             r.half_size_bounce = args.value("half_size_bounce", r.half_size_bounce);
             r.contact_shadows = args.value("contact_shadows", r.contact_shadows);
             r.contact_shadow_length = args.value("contact_shadow_length", r.contact_shadow_length);
             r.shadow_softness = args.value("shadow_softness", r.shadow_softness);
             r.shadow_edge_pixels = args.value("shadow_edge_pixels", r.shadow_edge_pixels);
             r.foliage = args.value("foliage", r.foliage);
             r.foliage_distance = args.value("foliage_distance", r.foliage_distance);
             r.assemblies = args.value("assemblies", r.assemblies);
             r.assembly_reach = args.value("assembly_reach", r.assembly_reach);
             r.grass_shade = args.value("grass_shade", r.grass_shade);
             r.far_grass = args.value("far_grass", r.far_grass);
             r.character_occlusion = args.value("character_occlusion", r.character_occlusion);
             r.glow_light = args.value("glow_light", r.glow_light);
             r.gi_characters = args.value("gi_characters", r.gi_characters);
             r.subsurface_scattering = args.value("subsurface_scattering", r.subsurface_scattering);
             r.skin_relief = args.value("skin_relief", r.skin_relief);
             r.local_lights = args.value("local_lights", r.local_lights);
             r.light_occlusion = args.value("light_occlusion", r.light_occlusion);
             r.local_shadows = args.value("local_shadows", r.local_shadows);
             r.local_shadow_faces_per_frame = args.value("local_shadow_faces_per_frame", r.local_shadow_faces_per_frame);
             r.local_shadow_small_texels = args.value("local_shadow_small_texels", r.local_shadow_small_texels);
             r.water = args.value("water", r.water);
             r.particles = args.value("particles", r.particles);
             r.physical_sky = args.value("physical_sky", r.physical_sky);
             r.aerial_distance = args.value("aerial_distance", r.aerial_distance);
             r.glass = args.value("glass", r.glass);
             r.air_light = args.value("air_light", r.air_light);
             r.air_light_distance = args.value("air_light_distance", r.air_light_distance);
             r.air_dust = args.value("air_dust", r.air_dust);
             r.auto_exposure = args.value("auto_exposure", r.auto_exposure);
             r.exposure_compensation = args.value("exposure_compensation", r.exposure_compensation);
             r.exposure_min = args.value("exposure_min", r.exposure_min);
             r.exposure_max = args.value("exposure_max", r.exposure_max);
             r.exposure_dark = args.value("exposure_dark", r.exposure_dark);
             r.exposure_bright = args.value("exposure_bright", r.exposure_bright);
             r.exposure_speed_up = args.value("exposure_speed_up", r.exposure_speed_up);
             r.exposure_speed_down = args.value("exposure_speed_down", r.exposure_speed_down);
             r.local_exposure = args.value("local_exposure", r.local_exposure);
             r.local_exposure_highlights = args.value("local_exposure_highlights", r.local_exposure_highlights);
             r.local_exposure_shadows = args.value("local_exposure_shadows", r.local_exposure_shadows);
             r.bloom = args.value("bloom", r.bloom);
             r.bloom_strength = args.value("bloom_strength", r.bloom_strength);
             r.grime = args.value("grime", r.grime);
             r.night_vision = args.value("night_vision", r.night_vision);
             if (args.contains("tone_mapper")) {
                 const auto* const names = std::begin(render::k_tone_mapper_names);
                 r.tone_mapper = static_cast<render::ToneMapper>(
                     std::find(names, std::end(render::k_tone_mapper_names), args["tone_mapper"].get<std::string>()) - names);
             }
             if (args.contains("colour_filter")) {
                 const auto* const names = std::begin(render::k_colour_filter_names);
                 r.colour_filter = static_cast<render::ColourFilter>(
                     std::find(names, std::end(render::k_colour_filter_names), args["colour_filter"].get<std::string>()) - names);
             }
             r.colour_filter_strength = args.value("colour_filter_strength", r.colour_filter_strength);
             r.tone_white = args.value("tone_white", r.tone_white);
             r.tone_contrast = args.value("tone_contrast", r.tone_contrast);
             r.tone_saturation = args.value("tone_saturation", r.tone_saturation);
             r.tone_toe = args.value("tone_toe", r.tone_toe);
             r.grade_temperature = args.value("grade_temperature", r.grade_temperature);
             r.grade_tint = args.value("grade_tint", r.grade_tint);
             if (args.contains("grade_lift")) r.grade_lift = vec3_from(args["grade_lift"]);
             if (args.contains("grade_gamma")) r.grade_gamma = vec3_from(args["grade_gamma"]);
             if (args.contains("grade_gain")) r.grade_gain = vec3_from(args["grade_gain"]);
             r.vignette = args.value("vignette", r.vignette);
             r.vignette_start = args.value("vignette_start", r.vignette_start);
             r.film_grain = args.value("film_grain", r.film_grain);
             r.depth_of_field = args.value("depth_of_field", r.depth_of_field);
             r.dof_focus = args.value("dof_focus", r.dof_focus);
             r.dof_range = args.value("dof_range", r.dof_range);
             r.dof_falloff = args.value("dof_falloff", r.dof_falloff);
             r.dof_blur = args.value("dof_blur", r.dof_blur);
             r.hdr_output = args.value("hdr_output", r.hdr_output);
             r.hdr_paper_white_nits = args.value("hdr_paper_white_nits", r.hdr_paper_white_nits);
             r.hdr_peak_nits = args.value("hdr_peak_nits", r.hdr_peak_nits);
             r.clouds = args.value("clouds", r.clouds);
             r.cloud_steps = args.value("cloud_steps", r.cloud_steps);
             r.cloud_shadows = args.value("cloud_shadows", r.cloud_shadows);
             r.lightning = args.value("lightning", r.lightning);
             r.precipitation = args.value("precipitation", r.precipitation);
             r.wet_surfaces = args.value("wet_surfaces", r.wet_surfaces);
             r.weather_cover = args.value("weather_cover", r.weather_cover);
             r.wet_shores = args.value("wet_shores", r.wet_shores);
             r.water_shoaling = args.value("water_shoaling", r.water_shoaling);
             r.water_breakers = args.value("water_breakers", r.water_breakers);
             r.water_chop = args.value("water_chop", r.water_chop);
             r.water_ripples = args.value("water_ripples", r.water_ripples);
             r.water_wakes = args.value("water_wakes", r.water_wakes);
             r.water_shafts = std::clamp(args.value("water_shafts", r.water_shafts), 0.0f, 3.0f);
             r.water_specks = std::clamp(args.value("water_specks", r.water_specks), 0.0f, 3.0f);
             r.water_line = std::clamp(args.value("water_line", r.water_line), 0.0f, 3.0f);
             r.water_foam_pictures = args.value("water_foam_pictures", r.water_foam_pictures);
             r.water_parts_off = static_cast<u32>(std::clamp(args.value("water_parts_off", static_cast<double>(r.water_parts_off)), 0.0, static_cast<double>(render::k_water_parts)));
             r.wind_distance = args.value("wind_distance", r.wind_distance);
             r.grow_pixels = args.value("grow_pixels", r.grow_pixels);
             r.supersampling = args.value("supersampling", r.supersampling);
             r.multisampling = args.value("multisampling", r.multisampling);
             r.multisampling_surfaces = args.value("multisampling_surfaces", r.multisampling_surfaces);
             r.multisampling_samples = args.value("multisampling_samples", r.multisampling_samples);
             r.multisampling_hair_layers = args.value("multisampling_hair_layers", r.multisampling_hair_layers);
             r.wind_shadow_pages_per_frame = args.value("wind_shadow_pages_per_frame", r.wind_shadow_pages_per_frame);
             r.giant_shadow_pages_per_frame = args.value("giant_shadow_pages_per_frame", r.giant_shadow_pages_per_frame);
             return CommandResult::success(render_settings_json(state));
         }});

    add(registry,
        {"probe_voxels",
         "What the voxel world holds at a world position, per clipmap level (finest first): "
         "outside (beyond the level's window), building (not built yet; the next coarser level "
         "stands in), empty or solid. Wait for last_frame.voxels.pending to reach 0 (see "
         "get_render_settings) for settled answers.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"position"}},
              {"properties", {{"position", triple(-1e8, 1e8, "Metres [x, y, z].")}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (!state.probe_voxels) {
                 return CommandResult::failure("no voxel world in this editor");
             }
             Json levels = Json::array();
             for (const render::VoxelProbeLevel& l : state.probe_voxels(dvec3_from(args["position"]))) {
                 levels.push_back({{"level", l.level}, {"voxel_size", l.voxel_size}, {"state", l.state}});
             }
             return CommandResult::success({{"levels", std::move(levels)}});
         }});

    add(registry,
        {"get_camera",
         "Returns the viewport camera: position, yaw (0 looks north along -Z, 90 west), pitch "
         "(up positive) and field of view; `following`: the person it follows (follow_person), else null.",
         Json{{"type", "object"}, {"additionalProperties", false}}, true,
         [&state](const Json&, CommandContext&) {
             Json out = camera_json(state.camera);
             out["following"] = state.follow.person != 0 ? Json(state.follow.person) : Json(nullptr);
             return CommandResult::success(std::move(out));
         }});

    add(registry,
        {"set_camera",
         "Moves the viewport camera. Give look_at to aim it at a point (easiest), or yaw and "
         "pitch. Fields left out stay as they are. Refused while playing (the camera is the player's eyes). "
         "View state, like scrolling: not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"position", triple(-1e8, 1e8, "Metres [x, y, z].")},
                {"look_at", triple(-1e8, 1e8, "Aim at this point [x, y, z], after moving.")},
                {"yaw", number(-360, 360, "Degrees; 0 looks along -Z, 90 along -X.")},
                {"pitch", number(-89, 89, "Degrees; up is positive.")},
                {"vertical_fov_degrees", number(10, 120, "Field of view.")},
                {"fly_speed", number(0.1, 10000, "Metres per second when flying.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.play != nullptr && state.play->playing()) {
                 return CommandResult::failure("playing: the camera is the player's eyes (play off first, or "
                                               "set_player_input to look)");
             }
             // Worked out on a copy: a failure leaves the camera untouched.
             EditorCamera c = state.camera;
             if (args.contains("position")) c.position = dvec3_from(args["position"]);
             c.yaw_degrees = args.value("yaw", c.yaw_degrees);
             c.pitch_degrees = args.value("pitch", c.pitch_degrees);
             c.vertical_fov_degrees = args.value("vertical_fov_degrees", c.vertical_fov_degrees);
             c.speed = args.value("fly_speed", c.speed);
             if (args.contains("look_at")) {
                 const DVec3 d = dvec3_from(args["look_at"]) - c.position;
                 const double flat = std::sqrt(d.x * d.x + d.z * d.z);
                 if (flat < 1e-9 && std::fabs(d.y) < 1e-9) {
                     return CommandResult::failure("look_at is the camera position");
                 }
                 c.yaw_degrees = radians_to_degrees(static_cast<float>(std::atan2(-d.x, -d.z)));
                 c.pitch_degrees = std::clamp(
                     radians_to_degrees(static_cast<float>(std::atan2(d.y, flat))), -89.0f, 89.0f);
             }
             state.camera = c;
             return CommandResult::success(camera_json(c));
         }});

    register_kit_commands(registry, state, properties);
}

} // namespace giant::editor
