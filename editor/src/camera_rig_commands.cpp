// set_camera_rig, remove_camera_rig, get_camera_rigs, use_camera_rig,
// shake_camera: rigs that set the view while playing (camera_rigs.h; kept
// with the scene as world::CameraRig).
#include "camera_rigs.h"
#include "editor_commands.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a camera rig command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }

Json vec3_schema(double lo, double hi) {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}}};
}

Json number(double lo, double hi) { return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}; }

Json rig_json(const world::CameraRig& r) {
    return {{"name", r.name},
            {"kind", world::to_string(r.kind)},
            {"target", r.target},
            {"offset", Json::array({r.offset.x, r.offset.y, r.offset.z})},
            {"distance", r.distance},
            {"yaw", r.yaw_degrees},
            {"pitch", r.pitch_degrees},
            {"orbit_speed", r.orbit_speed},
            {"position", Json::array({r.position.x, r.position.y, r.position.z})},
            {"look_at", r.look_at},
            {"look_offset", Json::array({r.look_offset.x, r.look_offset.y, r.look_offset.z})},
            {"damping", r.damping},
            {"look_damping", r.look_damping},
            {"collide", r.collide},
            {"scale_with_target", r.scale_with_target},
            {"fov", r.fov_degrees},
            {"sway", r.sway}};
}

Json report(const EditorState& state) {
    Json rigs = Json::array();
    for (const world::CameraRig& r : state.scene.camera_rigs) rigs.push_back(rig_json(r));
    Json out{{"rigs", std::move(rigs)}, {"most", world::k_max_camera_rigs}};
    if (state.camera_rigs != nullptr) {
        const CameraRigs& c = *state.camera_rigs;
        Json now{{"active", c.active()}, {"blended", c.blended()}, {"drives", c.drives()}, {"trauma", c.trauma()}};
        if (const auto& last = c.last()) {
            now["view"] = {{"position", Json::array({last->position.x, last->position.y, last->position.z})},
                           {"yaw", last->yaw},
                           {"pitch", last->pitch},
                           {"fov", last->fov}};
        }
        out["playing"] = std::move(now);
    }
    return out;
}

void put(EditorState& state, CommandContext& context, std::vector<world::CameraRig> to) {
    std::vector<world::CameraRig> before = state.scene.camera_rigs;
    state.scene.camera_rigs = to;
    context.record(whole_change(
        state, "camera rigs", [&state, before = std::move(before)] { state.scene.camera_rigs = before; },
        [&state, to = std::move(to)] { state.scene.camera_rigs = to; }));
}

std::string playing_refusal(const EditorState& state) {
    if (state.camera_rigs == nullptr) return "camera rigs are not available here";
    if (state.play == nullptr || !state.play->playing()) return "not playing (rigs set the view while the world is played)";
    return {};
}

Vec3 vec3_of(const Json& v) { return {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()}; }

} // namespace

void register_camera_rig_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_camera_rig",
         "Makes or changes a camera rig (Cinemachine's virtual cameras): how the view is set while the world is "
         "played once use_camera_rig turns to it, in place of the player's eyes. `name` names it; only the fields "
         "given change. `kind`: `follow` (default: `offset` [right, up, ahead] metres from what it follows, turned "
         "with it, default [0, 2.5, -6]: behind and above; looking at it), `orbit` (`distance` metres out, at `yaw` "
         "degrees round and `pitch` above, turning `orbit_speed` degrees a second; looking at it) or `fixed` "
         "(standing at `position`; looking at what it follows with `look_at` true, else along `yaw` and `pitch`). "
         "`target`: the entity it follows (0, default: the player), where it is drawn; held where it was while that "
         "is gone. `look_offset`: the point looked at, from its origin (default [0, 1.5, 0]). `damping` and "
         "`look_damping`: seconds it lags where it would stand and look (0 to 10; default 0.15 and 0.08). `collide` "
         "(default true; follow and orbit, a fixed rig stands where it is put): kept out of the ground and walls between "
         "what it looks at and itself, not its target's own bodies (one ray a frame; pulled in at once, easing back out). "
         "`scale_with_target` (default true): `offset`, `look_offset` and `distance` grow with what it follows' size (a "
         "giant 50 times a person's is framed as a person is). "
         "`fov`: its field of view (0: the view's own; 10 to 150). `sway`: degrees of steady handheld wobble (0 to "
         "10). At most 256 rigs. Saved with the scene or world. Undoable. Returns the rig.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"kind", {{"type", "string"}, {"enum", {"follow", "orbit", "fixed"}}}},
                {"target", {{"type", "integer"}, {"minimum", 0}}},
                {"offset", vec3_schema(-10000, 10000)},
                {"distance", number(0.5, 10000)},
                {"yaw", number(-360, 360)},
                {"pitch", number(-89, 89)},
                {"orbit_speed", number(-720, 720)},
                {"position", vec3_schema(-1e8, 1e8)},
                {"look_at", {{"type", "boolean"}}},
                {"look_offset", vec3_schema(-10000, 10000)},
                {"damping", number(0, 10)},
                {"look_damping", number(0, 10)},
                {"collide", {{"type", "boolean"}}},
                {"scale_with_target", {{"type", "boolean"}}},
                {"fov", number(0, 150)},
                {"sway", number(0, 10)}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::CameraRig> to = state.scene.camera_rigs;
             auto at = std::find_if(to.begin(), to.end(), [&](const world::CameraRig& r) { return r.name == name; });
             if (at == to.end()) {
                 if (to.size() >= world::k_max_camera_rigs) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_camera_rigs) + " rigs already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::CameraRig& r = *at;
             if (args.contains("kind")) r.kind = *world::camera_rig_kind_from_string(args["kind"].get<std::string>());
             if (args.contains("target")) r.target = args["target"].get<u64>();
             if (args.contains("offset")) r.offset = vec3_of(args["offset"]);
             if (args.contains("distance")) r.distance = args["distance"].get<float>();
             if (args.contains("yaw")) r.yaw_degrees = args["yaw"].get<float>();
             if (args.contains("pitch")) r.pitch_degrees = args["pitch"].get<float>();
             if (args.contains("orbit_speed")) r.orbit_speed = args["orbit_speed"].get<float>();
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 r.position = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("look_at")) r.look_at = args["look_at"].get<bool>();
             if (args.contains("look_offset")) r.look_offset = vec3_of(args["look_offset"]);
             if (args.contains("damping")) r.damping = args["damping"].get<float>();
             if (args.contains("look_damping")) r.look_damping = args["look_damping"].get<float>();
             if (args.contains("collide")) r.collide = args["collide"].get<bool>();
             if (args.contains("scale_with_target")) r.scale_with_target = args["scale_with_target"].get<bool>();
             if (args.contains("fov")) r.fov_degrees = args["fov"].get<float>();
             if (args.contains("sway")) r.sway = args["sway"].get<float>();
             if (std::string problem = world::camera_rig_problem(r); !problem.empty()) return CommandResult::failure(std::move(problem));
             const world::CameraRig made = r;
             if (to != state.scene.camera_rigs) put(state, context, std::move(to));
             return CommandResult::success(rig_json(made));
         }});

    add(registry,
        {"remove_camera_rig",
         "Takes a camera rig away (set_camera_rig) by `name`, or all with `all` true (one in use lets the view go "
         "back to the player's eyes over half a second). Undoable. Returns get_camera_rigs's report.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::CameraRig> to;
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the rig's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 to = state.scene.camera_rigs;
                 const auto at = std::find_if(to.begin(), to.end(), [&](const world::CameraRig& r) { return r.name == name; });
                 if (at == to.end()) return CommandResult::failure("there is no rig '" + name + "'");
                 to.erase(at);
             }
             if (to != state.scene.camera_rigs) put(state, context, std::move(to));
             return CommandResult::success(report(state));
         }});

    add(registry,
        {"get_camera_rigs",
         "The camera rigs (set_camera_rig) in the order made, `most`, and while play is possible `playing`: "
         "`active` (the rig in use; empty: the player's eyes), `blended` (how far the blend to it has come, 0 to 1), "
         "`drives` (a rig sets the view now), `trauma` (shake_camera's left, 0 to 1) and `view` (where the rigs last "
         "put the view, unshaken).",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) { return CommandResult::success(report(state)); }});

    add(registry,
        {"use_camera_rig",
         "While playing, turns the view to camera rig `name` (set_camera_rig), or back to the player's eyes with no "
         "`name` (or \"\"), blended over `blend` seconds (0 to 30, default 1: eased, angles the short way round; 0: a "
         "cut). A game's logic: a key or a trigger zone may run it (a cutaway as she steps into the square). The "
         "player still walks and looks as ever (a follow rig of the player turns as it does); a cutscene playing has "
         "the view over any rig. Play stopping forgets it. Returns {active, blended}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", {{"type", "string"}, {"maxLength", world::k_max_name_bytes}}}, {"blend", number(0, 30)}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (std::string why = playing_refusal(state); !why.empty()) return CommandResult::failure(std::move(why));
             const std::string name = args.value("name", std::string());
             if (!state.camera_rigs->use(state.scene, name, args.value("blend", 1.0f))) {
                 return CommandResult::failure("there is no rig '" + name + "'");
             }
             // (Small: a key or a zone may run it often.)
             return CommandResult::success(Json{{"active", state.camera_rigs->active()}, {"blended", state.camera_rigs->blended()}});
         }});

    add(registry,
        {"shake_camera",
         "While playing, shakes the view (a blast, a stomp near, a door slammed): `strength` (0 to 1, default 0.5) "
         "is added to the trauma left (at most 1), which fades over `seconds` (0.05 to 10, default 0.6); `frequency` "
         "how fast it shakes (1 to 60 times a second, default 10; a stronger shake while one goes on keeps the slower fade). Felt as trauma squared, up to 4 degrees in where it "
         "looks and 12 cm in where it stands, smooth noise (no jumps); on the player's eyes or the rig in use, not a "
         "cutscene. A game's logic: a key or a trigger zone may run it. Returns {trauma}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"strength", number(0, 1)}, {"seconds", number(0.05, 10)}, {"frequency", number(1, 60)}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (std::string why = playing_refusal(state); !why.empty()) return CommandResult::failure(std::move(why));
             state.camera_rigs->shake(args.value("strength", 0.5f), args.value("seconds", 0.6f), args.value("frequency", 10.0f));
             return CommandResult::success(Json{{"trauma", state.camera_rigs->trauma()}});
         }});
}

} // namespace giant::editor
