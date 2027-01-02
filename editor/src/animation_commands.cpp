// Animation commands: the clips of skinned files, what a skinned entity
// plays (saved and undoable: set_animation) and playing them in the view
// (play_animation, blend_animations, step_animation: view state, as the
// physics' play button).
#include "animation_state.h"
#include "editor_commands.h"
#include "mesh_library.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "animation command could not be registered");
}

CommandResult no_animation() { return CommandResult::failure("animation is not available"); }

Json id_schema() { return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}}; }
Json clip_schema(const char* description) {
    return {{"type", "string"}, {"maxLength", world::k_max_name_bytes}, {"description", description}};
}
Json speed_schema() {
    return {{"type", "number"},
            {"minimum", -world::k_max_animation_speed},
            {"maximum", world::k_max_animation_speed},
            {"description", "1 normal speed (the default), 2 twice as fast, negative plays it backwards."}};
}

// The skinned file an entity draws (imported), or an error.
const MeshLibrary::Mesh* skinned_of(const EditorState& state, world::EntityId id, std::string& error) {
    const world::Entity* e = state.scene.find(id);
    if (e == nullptr) {
        error = "no entity with id " + std::to_string(id) + "; list_entities shows them";
        return nullptr;
    }
    if (e->shape != world::Shape::mesh) {
        error = "entity " + std::to_string(id) + " is not a mesh";
        return nullptr;
    }
    const MeshLibrary::Mesh* mesh = state.meshes != nullptr ? state.meshes->find_normalized(e->mesh) : nullptr;
    if (mesh == nullptr) {
        error = e->mesh + " is not imported (import_mesh)";
        return nullptr;
    }
    if (mesh->skinned == nullptr) {
        error = e->mesh + " is not skinned: it has no animation";
        return nullptr;
    }
    return mesh;
}

Json clips_json(const MeshLibrary::Skinned& s) {
    Json clips = Json::array();
    for (u32 i = 0; i < s.clips.size(); ++i) {
        const anim::Clip& c = s.clips[i];
        const usize morphs = static_cast<usize>(std::count_if(
            c.channels.begin(), c.channels.end(), [](const anim::Channel& ch) { return ch.path == anim::Path::morph; }));
        Json clip{{"name", c.name},
                  {"seconds", c.duration},
                  {"channels", c.channels.size() - morphs},
                  {"morph_channels", morphs}};
        // (Added from an animation file of its own: which.)
        if (const std::string& file = s.clip_file(i); !file.empty()) clip["file"] = file;
        clips.push_back(std::move(clip));
    }
    return clips;
}

// What each of a character's animation files gave it (add_animations).
Json added_animations_json(const MeshLibrary::Mesh& mesh) {
    Json files = Json::array();
    for (const MeshLibrary::AddedAnimations& a : mesh.added_animations) {
        Json one{{"file", a.file}, {"clips", a.clips}, {"dropped_channels", a.dropped}, {"by_body", a.by_body}};
        if (!a.error.empty()) one["error"] = a.error;
        if (!a.warnings.empty()) one["warnings"] = a.warnings;
        files.push_back(std::move(one));
    }
    return files;
}

// The scene's list of `mesh`'s animation files (empty: none).
std::vector<std::string> animation_files_of(const world::Scene& scene, const std::string& mesh) {
    for (const world::CharacterAnimations& c : scene.character_animations()) {
        if (c.mesh == mesh) return c.files;
    }
    return {};
}

// Puts the scene's list of `mesh`'s animation files to `files` (empty: off the list), undoably,
// and gives the character its clips anew.
void put_animation_files(EditorState& state, CommandContext& context, const std::string& mesh, std::vector<std::string> files) {
    const std::vector<world::CharacterAnimations> before = state.scene.character_animations();
    std::vector<world::CharacterAnimations> to = before;
    const auto at = std::find_if(to.begin(), to.end(), [&](const world::CharacterAnimations& c) { return c.mesh == mesh; });
    if (files.empty()) {
        if (at != to.end()) to.erase(at);
    } else if (at != to.end()) {
        at->files = std::move(files);
    } else {
        // (By mesh, as the scene keeps them.)
        const auto after = std::find_if(to.begin(), to.end(), [&](const world::CharacterAnimations& c) { return mesh < c.mesh; });
        to.insert(after, world::CharacterAnimations{mesh, std::move(files)});
    }
    const auto put = [&state](const std::vector<world::CharacterAnimations>& lists) {
        state.scene.set_character_animations(lists);
        if (state.meshes != nullptr) state.meshes->follow_animations(state.scene);
    };
    put(to);
    context.record(scene_change(state, [put, before] { put(before); }, [put, to] { put(to); }));
}

// The character a command names by `path` (imported if need be, and skinned), or why not.
const MeshLibrary::Mesh* character_of(EditorState& state, const Json& args, std::string& error) {
    if (state.meshes == nullptr) {
        error = "meshes are not available";
        return nullptr;
    }
    const MeshLibrary::Loaded loaded = state.meshes->load(args["path"].get<std::string>());
    if (loaded.mesh == nullptr) {
        error = loaded.error;
        return nullptr;
    }
    if (loaded.mesh->skinned == nullptr) {
        error = MeshLibrary::not_skinned(loaded.mesh->path);
        return nullptr;
    }
    return loaded.mesh;
}

// What add_animations and remove_animations return: the character's list of files, what each gave
// and its clips.
Json character_animations_json(const EditorState& state, const MeshLibrary::Mesh& mesh) {
    Json out{{"path", mesh.path},
             {"files", animation_files_of(state.scene, mesh.path)},
             {"added", added_animations_json(mesh)}};
    if (mesh.skinned != nullptr) out["clips"] = clips_json(*mesh.skinned);
    return out;
}

Json clip_state_json(const MeshLibrary::Skinned& s, const anim::ClipState& c) {
    if (c.clip == anim::k_no_clip || c.clip >= s.clips.size()) return nullptr;
    return {{"clip", s.clips[c.clip].name}, {"time", c.time}, {"loop", c.loop}};
}

Json animation_json(const EditorState& state, world::EntityId id) {
    const world::Entity* e = state.scene.find(id);
    Json out{{"id", id}};
    if (e == nullptr) return out;
    out["saved"] = {{"clip", e->animation.clip},
                    {"speed", e->animation.speed},
                    {"loop", e->animation.loop},
                    {"matched", e->animation.matched}};
    const AnimationState::Animated* a = state.animation->find(id);
    out["animated"] = a != nullptr;
    if (a == nullptr) {
        // Why not: frozen past the limit, waiting to be copied, or nothing to play.
        std::string error;
        const MeshLibrary::Mesh* mesh = skinned_of(state, id, error);
        if (mesh == nullptr) {
            out["why"] = error;
        } else if (const std::string refused = state.animation->refused(id); !refused.empty()) {
            out["why"] = refused;
        } else if (const std::string problem = state.animation->motion_problem(*e, *state.meshes);
                   e->visible && !e->animation.matched.empty() && problem.empty()) {
            out["why"] = "waiting for a place (at most " + std::to_string(state.animation->max_animated) +
                         " animate at once): it stands in its rest pose";
        } else if (e->visible && !problem.empty() &&
                   (e->animation.clip.empty() || mesh->skinned->find_clip(e->animation.clip) == anim::k_no_clip)) {
            out["why"] = mesh->path + " cannot be matched (" + problem + ") and has no clip to play instead: it " +
                         (state.animation->relief_wanted(id) ? "waits for a place to stand posed for its skin's relief"
                                                             : "stands in its rest pose");
        } else if (state.animation->relief_wanted(id)) {
            out["why"] = "waiting for a place (at most " + std::to_string(state.animation->max_animated) +
                         " animate at once, those with something to play first; its skin's relief is drawn on a "
                         "posed copy): it stands in its rest pose";
        } else if (const bool matchable = !e->animation.matched.empty() && problem.empty();
                   !matchable && e->animation.clip.empty() && !state.animation->would_play(*e, *state.meshes)) {
            out["why"] = e->visible && AnimationState::draws_skin_relief(*e, *mesh)
                             ? "nothing to play, and its skin's relief does not run or it is too far for it to "
                               "matter: it stands in its rest pose"
                             : "nothing to play: it stands in its rest pose";
        } else if (!matchable && !e->animation.clip.empty() && mesh->skinned->find_clip(e->animation.clip) == anim::k_no_clip) {
            out["why"] = mesh->path + " has no clip named \"" + e->animation.clip + "\": it stands in its rest pose";
        } else if (!e->visible) {
            out["why"] = "hidden";
        } else {
            out["why"] = "waiting for a place (at most " + std::to_string(state.animation->max_animated) +
                         " animate at once): it stands in its rest pose";
        }
        return out;
    }
    const MeshLibrary::Skinned& s = *a->skinned;
    out["by_command"] = a->by_command;
    out["held"] = a->held_pose; // posed from outside (a ragdoll), not by its clips
    // Matched among its saved clips: how that stands, and what the matcher plays.
    if (a->motion != nullptr) {
        const AnimationState::Motion& m = *a->motion;
        Json matching{{"state", AnimationState::motion_state(*a)}};
        if (m.ready.load(std::memory_order_acquire)) {
            if (!m.problem.empty()) matching["problem"] = m.problem;
            if (!m.missing.empty()) matching["missing"] = m.missing; // names the file has no clip for
            matching["frames"] = m.db.frames();
            Json clips = Json::array();
            for (const anim::MotionRange& r : m.db.ranges) {
                clips.push_back({{"clip", s.clips[r.clip].name}, {"loop", r.loop}, {"frames", r.count}});
            }
            matching["clips"] = clips;
        }
        if (a->matching) {
            matching["goal"] = {{"across", a->goal.across}, {"along", a->goal.along}, {"turn", a->goal.turn}};
            if (a->matcher.playing() && a->matcher.frame() < m.db.frames()) {
                matching["clip"] = s.clips[m.db.range_of(a->matcher.frame()).clip].name;
                matching["time"] = a->matcher.seconds();
                matching["frame"] = a->matcher.frame();
                matching["cost"] = a->matcher.last_cost();
                const anim::RootMotion root = a->matcher.root_motion(m.db);
                matching["root_motion"] = {{"across", root.x}, {"along", root.z}, {"turn", root.yaw}};
            }
            matching["jumps"] = a->matcher.jumps();
        }
        out["matching"] = matching;
    }
    out["main"] = clip_state_json(s, a->player.main());
    out["other"] = clip_state_json(s, a->player.other());
    out["other_weight"] = a->player.other_weight();
    out["blending"] = a->player.blending();
    out["fading"] = a->player.fading();
    out["synced"] = a->player.synced();
    out["speed"] = a->player.speed();
    out["drawn"] = a->drawn; // its own posed copy drawn (loaded), not the rest pose
    out["poses"] = a->poses;
    out["pixels"] = a->pixels;               // its size on screen (pose sphere radius)
    out["pose_interval"] = a->interval;      // seconds between poses (0: every frame)
    // Foot soles found in its file on import (footprints take their shape): 0 none, 2 both feet.
    out["soles"] = a->skinned != nullptr ? a->skinned->soles.size() : usize{0};
    out["bounds"] = {{"center", Json::array({a->bounds.center.x, a->bounds.center.y, a->bounds.center.z})},
                     {"radius", a->bounds.radius}};
    // Its morph targets' weights as last worked out, and those held.
    Json morphs = Json::object();
    Json held = Json::object();
    for (usize t = 0; t < s.clusters().morphs.size() && t < a->morphs.size(); ++t) {
        morphs[s.clusters().morphs[t].name] = a->morphs[t];
        if (a->holding[t] != 0) held[s.clusters().morphs[t].name] = a->held[t];
    }
    out["morphs"] = morphs;
    out["held_morphs"] = held;
    return out;
}

Json summary_json(const AnimationState& a) {
    return {{"animated", a.animated()},
            {"waiting", a.waiting()},
            {"frozen", a.frozen()},
            {"paused", a.paused()},
            {"poses", a.poses()},
            {"max_animated", a.max_animated},
            {"posed_last_frame", a.posed_last()},
            {"overdue", a.overdue()},
            {"poses_per_frame", a.poses_per_frame}};
}

} // namespace

void register_animation_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"list_animations",
         "Lists a skinned glTF/GLB or FBX file's animation clips (name, seconds long, joint channels, morph "
         "weight channels, and `file`: the animation file a clip added by add_animations came from), what each "
         "of its animation files gave it (`animation_files`: file, clips, dropped_channels, by_body, error, warnings), its "
         "morph targets (blend shapes: name, rest weight, vertices moved) and its "
         "skeleton's joints: by `path` (imported first if need be) or by the mesh entity `id` draws. "
         "A file that is not skinned has none.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"id", id_schema()}}}},
         false, // may import
         [&state](const Json& args, CommandContext&) {
             if (state.meshes == nullptr) return CommandResult::failure("meshes are not available");
             const MeshLibrary::Mesh* mesh = nullptr;
             if (args.contains("path") == args.contains("id")) {
                 return CommandResult::failure("give one of path or id");
             }
             if (args.contains("path")) {
                 const MeshLibrary::Loaded loaded = state.meshes->load(args["path"].get<std::string>());
                 if (loaded.mesh == nullptr) return CommandResult::failure(loaded.error);
                 mesh = loaded.mesh;
             } else {
                 const world::Entity* e = state.scene.find(args["id"].get<world::EntityId>());
                 if (e == nullptr) return CommandResult::failure("no such entity; list_entities shows them");
                 if (e->mesh.empty()) return CommandResult::failure("the entity names no mesh file");
                 const MeshLibrary::Loaded loaded = state.meshes->load(e->mesh);
                 if (loaded.mesh == nullptr) return CommandResult::failure(loaded.error);
                 mesh = loaded.mesh;
             }
             Json out{{"path", mesh->path}, {"skinned", mesh->skinned != nullptr}};
             if (mesh->skinned == nullptr) {
                 out["clips"] = Json::array();
                 out["morph_targets"] = Json::array();
                 out["joints"] = 0;
                 return CommandResult::success(out);
             }
             out["clips"] = clips_json(*mesh->skinned);
             out["animation_files"] = added_animations_json(*mesh);
             Json targets = Json::array();
             for (const geometry::MorphTarget& t : mesh->skinned->clusters().morphs) {
                 targets.push_back({{"name", t.name}, {"rest_weight", t.weight}, {"vertices", t.deltas.size()}});
             }
             out["morph_targets"] = targets;
             out["joints"] = mesh->skinned->skeleton.size();
             out["joint_names"] = mesh->skinned->skeleton.names;
             return CommandResult::success(out);
         }});

    const Json files_schema = {{"type", "array"},
                               {"minItems", 1},
                               {"maxItems", world::k_max_character_animation_files},
                               {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}}};
    add(registry,
        {"add_animations",
         "Adds the clips of animation files made apart from a character (Character Creator's \"Motion\" FBX export, "
         "a walk from elsewhere: .fbx, .glb or .gltf with a skeleton; no mesh needed) to the character's own, so a new "
         "animation needs no new import of the character. `path`: the character's skinned file (imported first if "
         "need be); `files`: the animation files, added in order after any it has already (one listed already is "
         "left where it is). A file may be of her own rig or of any other person's (Mixamo, Unreal, Blender, 3ds Max, "
         "Character Creator...; `by_body` in what it gave). Of her own (the same joint names, or half of them, and bones "
         "along the same axes) its rotations are taken joint by joint by name. Of another, each joint is known by what it "
         "is (hips, left forearm...) from its name and place, T and A poses are lined up, and planted feet stay planted. "
         "Either way she keeps her build: her own bone lengths and scales, her hips' travel scaled to her legs. Channels "
         "of joints (and blend shapes) the character lacks, that are no part of a body, or of a joint name the file has "
         "twice (the first is used), are left out, counted in `dropped_channels` and a warning. A file is refused, and "
         "nothing changes, when it cannot be read, is neither of her rig nor one whose hips, thighs, calves, feet, upper "
         "arms, forearms and head can be told (the error names the first that cannot), or "
         "gives no clip (none it has fits). An added clip keeps its name unless the character's own or an earlier "
         "file's clips have it: then it is named with its file's (\"walk (walk_02)\" for walk_02.fbx; numbered on only "
         "if that is taken too), and that name always finds it, so taking other files off never loses an entity's "
         "clip. Saved with the scene (`character_animations`, by the character's path), so loading the scene or "
         "importing the character again brings the clips back; import_mesh's `reload` of an animation file or of the "
         "character reads the files again. Entities animating the character pick the clips up at once (their motion "
         "matching is worked out again). Undoable; undo and redo read nothing from disk. A file is read the first "
         "time it is added, on the main thread, as import_mesh reads a mesh (a large FBX takes a few seconds). Returns "
         "the character's `files` (its list), what each gave (`added`: `file`, `clips`, `dropped_channels`, "
         "`by_body`, `warnings`, and `error` for one that gave nothing now) and its `clips` (each added one with its `file`).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path", "files"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"files", files_schema}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string error;
             const MeshLibrary::Mesh* character = character_of(state, args, error);
             if (character == nullptr) return CommandResult::failure(error);
             // (Files read for the try and not added are let go however this ends.)
             struct Forget {
                 MeshLibrary& meshes;
                 ~Forget() { meshes.forget_tried(); }
             } forget{*state.meshes};
             const std::string mesh = character->path;
             const std::vector<std::string> had = animation_files_of(state.scene, mesh);
             std::vector<std::string> files = had;
             for (const Json& f : args["files"]) {
                 const std::string file = MeshLibrary::normalize(f.get<std::string>());
                 if (file == mesh) return CommandResult::failure(file + " is the character itself: its clips are its own already");
                 if (std::find(files.begin(), files.end(), file) != files.end()) continue;
                 if (files.size() >= world::k_max_character_animation_files) {
                     return CommandResult::failure("a character has at most " +
                                                   std::to_string(world::k_max_character_animation_files) + " animation files");
                 }
                 files.push_back(file);
             }
             if (files.size() > had.size()) {
                 if (had.empty() && state.scene.character_animations().size() >= world::k_max_animated_characters) {
                     return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_animated_characters) +
                                                   " characters with animation files");
                 }
                 // Each new file must give the character a clip: one that cannot be read, is of
                 // another rig, or has no clip that fits (all left out) is refused, and nothing changes.
                 const std::vector<MeshLibrary::AddedAnimations> tried = state.meshes->try_animations(*character, files);
                 for (usize i = had.size(); i < tried.size(); ++i) {
                     const MeshLibrary::AddedAnimations& t = tried[i];
                     if (!t.error.empty()) return CommandResult::failure(t.file + ": " + t.error);
                     if (t.clips.empty()) {
                         std::string why;
                         for (const std::string& w : t.warnings) why += (why.empty() ? "" : "; ") + w;
                         return CommandResult::failure(t.file + ": none of its clips could be added (" + why + ")");
                     }
                 }
                 put_animation_files(state, context, mesh, std::move(files));
             }
             const MeshLibrary::Mesh* now = state.meshes->find_normalized(mesh);
             return now != nullptr ? CommandResult::success(character_animations_json(state, *now))
                                   : CommandResult::failure(mesh + " is no longer imported");
         }});

    add(registry,
        {"remove_animations",
         "Takes animation files added by add_animations off a character, and their clips with them: `path` the "
         "character's file, `files` those to take off (left out: all of them; one not on its list is refused). "
         "Entities playing a clip that goes stand in their rest pose. Undoable. Returns as add_animations (`path`, "
         "`files`, `added`, `clips`); a character not imported returns `path` and `files` alone.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"path"}},
              {"properties",
               {{"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_mesh_path_bytes}}},
                {"files", files_schema}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (state.meshes == nullptr) return CommandResult::failure("meshes are not available");
             const std::string mesh = MeshLibrary::normalize(args["path"].get<std::string>());
             std::vector<std::string> files = animation_files_of(state.scene, mesh);
             if (files.empty()) return CommandResult::failure(mesh + " has no animation files (add_animations)");
             std::vector<std::string> kept;
             if (args.contains("files")) {
                 for (const Json& f : args["files"]) {
                     const std::string file = MeshLibrary::normalize(f.get<std::string>());
                     if (std::find(files.begin(), files.end(), file) == files.end()) {
                         return CommandResult::failure(file + " is not one of " + mesh + "'s animation files");
                     }
                 }
                 for (const std::string& file : files) {
                     const bool going = std::any_of(args["files"].begin(), args["files"].end(),
                                                    [&](const Json& f) { return MeshLibrary::normalize(f.get<std::string>()) == file; });
                     if (!going) kept.push_back(file);
                 }
             }
             put_animation_files(state, context, mesh, std::move(kept));
             const MeshLibrary::Mesh* now = state.meshes->find_normalized(mesh);
             // (Not imported: its list alone.)
             if (now == nullptr) return CommandResult::success({{"path", mesh}, {"files", animation_files_of(state.scene, mesh)}});
             return CommandResult::success(character_animations_json(state, *now));
         }});

    add(registry,
        {"set_animation",
         "Sets the animation a skinned mesh entity plays, saved with the scene: a clip of its file "
         "(list_animations), looping or once, at a speed. An empty clip stands it in its rest pose (on an "
         "entity that cannot animate it clears the field). It starts playing at once, even when that is "
         "already what is saved (fading from what showed, if it was animated), replacing whatever "
         "play_animation or blend_animations played (the same again only starts it over: nothing to undo). With `matched` it is motion matched instead: given "
         "clips of the file that move its hips through model space (an idle, walks, runs, turns, stops), "
         "the editor plays whichever fits the way the entity is being moved, frame by frame, with no clip "
         "named for each case (one sent walking by walk_to stands, walks and runs by itself; anything "
         "else stands); `clip` then plays only until the clips are "
         "read, or when the file cannot be matched (its joints must be named Hips or pelvis, LeftFoot, CC_Base_L_Foot, "
         "RightFoot or the like): get_animation's `matching` says. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id", "clip"}},
              {"properties",
               {{"id", id_schema()},
                {"clip", clip_schema("The clip's name; empty for none.")},
                {"speed", speed_schema()},
                {"loop", {{"type", "boolean"}, {"description", "Default true; false plays it once and holds the end."}}},
                {"matched",
                 {{"type", "array"},
                  {"maxItems", world::k_max_matched_clips},
                  {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}},
                  {"description", "Clips of the file to match among, or [\"*\"] for all of them; [] for none "
                                  "(plain `clip` again). Left out: as it was."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const world::EntityId id = args["id"].get<world::EntityId>();
             const world::Entity* found = state.scene.find(id);
             if (found == nullptr) {
                 return CommandResult::failure("no entity with id " + std::to_string(id) + "; list_entities shows them");
             }
             world::EntityAnimation after = found->animation;
             after.clip = args["clip"].get<std::string>();
             if (args.contains("speed")) after.speed = args["speed"].get<float>();
             if (args.contains("loop")) after.loop = args["loop"].get<bool>();
             const bool matched_given = args.contains("matched");
             if (matched_given) after.matched = args["matched"].get<std::vector<std::string>>();
             std::string error;
             const MeshLibrary::Mesh* mesh = skinned_of(state, id, error);
             if (after.clip.empty() && mesh == nullptr && (!matched_given || after.matched.empty())) {
                 after = {}; // clearing what an entity that cannot animate has: back to none at all
             } else if (!after.clip.empty() || (matched_given && !after.matched.empty())) {
                 if (mesh == nullptr) return CommandResult::failure(error);
                 // (The one saved already may stay though its file lost it: it stands at rest, as it did.)
                 if (!after.clip.empty() && after.clip != found->animation.clip && mesh->skinned->find_clip(after.clip) == anim::k_no_clip) {
                     return CommandResult::failure(mesh->path + " has no clip named \"" + after.clip +
                                                   "\"; list_animations shows them");
                 }
                 // (Checked when given; a list kept from before may name clips a new file lacks: left out.)
                 const bool all = after.matched.size() == 1 && after.matched.front() == "*";
                 for (usize i = 0; matched_given && !all && i < after.matched.size(); ++i) {
                     const std::string& name = after.matched[i];
                     if (name == "*") return CommandResult::failure("\"*\" (every clip) goes alone in `matched`");
                     if (mesh->skinned->find_clip(name) == anim::k_no_clip) {
                         return CommandResult::failure(mesh->path + " has no clip named \"" + name +
                                                       "\"; list_animations shows them");
                     }
                     if (std::find(after.matched.begin(), after.matched.begin() + static_cast<std::ptrdiff_t>(i), name) !=
                         after.matched.begin() + static_cast<std::ptrdiff_t>(i)) {
                         return CommandResult::failure("\"" + name + "\" is in `matched` twice");
                     }
                 }
             }
             const world::EntityAnimation before = found->animation;
             const auto set = [&state, id](const world::EntityAnimation& value) {
                 if (world::Entity* target = state.scene.modify(id)) target->animation = value;
             };
             set(after);
             // (The same again only starts it over: nothing to undo.)
             if (before != after) {
                 context.record(scene_change(state, [set, before] { set(before); }, [set, after] { set(after); }));
             }
             if (state.animation != nullptr && state.meshes != nullptr) {
                 state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
                 state.animation->restart_saved(state.scene, id); // even when the value was already saved
                 state.animation->follow_now(state.scene, *state.meshes, world::SceneChanges{{id}, false});
                 return CommandResult::success(animation_json(state, id));
             }
             return CommandResult::success(Json{{"id", id}});
         }});

    add(registry,
        {"play_animation",
         "Plays a clip on a skinned mesh entity now, in the view: from `start` seconds, fading from what "
         "showed over `blend_seconds` (0 cuts at once), looping or once, at a speed. View state, not "
         "saved or undoable (set_animation saves one): it plays until set_animation is used on the "
         "entity, the entity is hidden or draws another file (or its file is imported again), or the "
         "scene is replaced. At most 64 entities animate at once. Returns get_animation's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id", "clip"}},
              {"properties",
               {{"id", id_schema()},
                {"clip", clip_schema("The clip's name (list_animations).")},
                {"blend_seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 60}, {"description", "Default 0.2."}}},
                {"loop", {{"type", "boolean"}, {"description", "Default true."}}},
                {"speed", speed_schema()},
                {"start", {{"type", "number"}, {"minimum", 0}, {"maximum", anim::k_max_clip_seconds},
                           {"description", "Seconds into the clip. Default its start (its end when played once "
                                           "backwards)."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.animation == nullptr || state.meshes == nullptr) return no_animation();
             const world::EntityId id = args["id"].get<world::EntityId>();
             state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
             const std::string error = state.animation->play(
                 state.scene, *state.meshes, id, args["clip"].get<std::string>(), args.value("blend_seconds", 0.2f),
                 args.value("loop", true), args.value("speed", 1.0f), args.value("start", -1.0f));
             if (!error.empty()) return CommandResult::failure(error);
             return CommandResult::success(animation_json(state, id));
         }});

    add(registry,
        {"blend_animations",
         "Holds two clips of a skinned mesh entity blended, in the view: `weight` 0 is all of `a`, 1 all "
         "of `b` (a walk and a run by speed). Both loop; with `sync` (the default) b's time follows a's at "
         "the same fraction of its length, so feet stay in step. Call again to change the weight. View "
         "state, as play_animation. Returns get_animation's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id", "a", "b", "weight"}},
              {"properties",
               {{"id", id_schema()},
                {"a", clip_schema("A clip's name.")},
                {"b", clip_schema("Another (or the same) clip's name.")},
                {"weight", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                {"sync", {{"type", "boolean"}, {"description", "Default true."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.animation == nullptr || state.meshes == nullptr) return no_animation();
             const world::EntityId id = args["id"].get<world::EntityId>();
             state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
             const std::string error = state.animation->blend(state.scene, *state.meshes, id, args["a"].get<std::string>(),
                                                              args["b"].get<std::string>(), args["weight"].get<float>(),
                                                              args.value("sync", true));
             if (!error.empty()) return CommandResult::failure(error);
             return CommandResult::success(animation_json(state, id));
         }});

    add(registry,
        {"set_morphs",
         "Holds morph targets (blend shapes: list_animations names them) of a skinned mesh entity at "
         "weights of its own, in the view, over what its clips and rest weights give: a face held "
         "smiling while it walks. `weights` maps a target's name to a weight (usually 0 to 1; within "
         "+-10), or null to let it go back to its clips; `release_all` lets every held one go first. "
         "View state, as play_animation (set_animation on the entity lets them go too). Returns "
         "get_animation's report (morphs: every target's weight now; held_morphs).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"id"}},
              {"properties",
               {{"id", id_schema()},
                {"weights", {{"type", "object"},
                             {"maxProperties", geometry::k_max_morph_targets},
                             {"additionalProperties",
                              {{"type", {"number", "null"}},
                               {"minimum", -AnimationState::k_max_morph_set},
                               {"maximum", AnimationState::k_max_morph_set}}}}},
                {"release_all", {{"type", "boolean"}, {"description", "Default false."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.animation == nullptr || state.meshes == nullptr) return no_animation();
             const world::EntityId id = args["id"].get<world::EntityId>();
             std::vector<std::pair<std::string, std::optional<float>>> weights;
             if (args.contains("weights")) {
                 if (args["weights"].size() > geometry::k_max_morph_targets) {
                     return CommandResult::failure("at most " + std::to_string(geometry::k_max_morph_targets) +
                                                   " morph targets at once");
                 }
                 for (const auto& [name, value] : args["weights"].items()) {
                     if (!value.is_null() && !value.is_number()) {
                         return CommandResult::failure("weights." + name + ": must be a number or null");
                     }
                     weights.emplace_back(name, value.is_null() ? std::nullopt : std::optional<float>(value.get<float>()));
                 }
             }
             state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
             const std::string error =
                 state.animation->set_morphs(state.scene, *state.meshes, id, weights, args.value("release_all", false));
             if (!error.empty()) return CommandResult::failure(error);
             return CommandResult::success(animation_json(state, id));
         }});

    add(registry,
        {"step_animation",
         "Pauses or resumes every animation (`paused`; starting play resumes them), and moves every animated entity's time on by "
         "`seconds` now, paused or not (for checking a pose, or a screenshot at an exact moment). View "
         "state. Returns how many animate, wait for a place or stand frozen past the limit.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"paused", {{"type", "boolean"}}},
                {"seconds", {{"type", "number"}, {"minimum", 0}, {"maximum", 3600}, {"description", "Default 0."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.animation == nullptr || state.meshes == nullptr) return no_animation();
             if (args.contains("paused")) state.animation->set_paused(args["paused"].get<bool>());
             state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
             state.animation->step(args.value("seconds", 0.0));
             return CommandResult::success(summary_json(*state.animation));
         }});

    const auto jiggle_json = [&state] {
        const JiggleSettings& j = state.animation->jiggle_settings;
        Json soft = Json::array();
        if (state.meshes != nullptr) {
            for (const auto& [id, copy] : state.animation->copies()) {
                const AnimationState::Animated* a = state.animation->find(id);
                if (a == nullptr || a->skinned == nullptr || (a->jiggles.empty() && a->skinned->soft_parts.empty())) continue;
                const JiggleSettings own = AnimationState::jiggle_of(j, a->character); // (its entity's `character`)
                // Each soft joint, the most it strays and how far it is out now (metres, at its size).
                Json joints = Json::array();
                for (usize i = 0; i < a->jiggles.size(); ++i) {
                    const JiggleJoint& jj = a->jiggles[i];
                    const float size = std::max({std::fabs(a->at.scale.x), std::fabs(a->at.scale.y), std::fabs(a->at.scale.z)});
                    const float out = i < a->jiggle.size() ? length(a->jiggle[i].offset) : 0.0f;
                    joints.push_back({{"joint", a->skinned->skeleton.names[jj.joint]},
                                      {"reach", jj.reach * size * own.amount},
                                      {"out", out}});
                }
                // Its soft parts without bones (buttocks, belly, thighs: sprung by morphs), as far out now.
                Json parts = Json::array();
                const float size = std::max({std::fabs(a->at.scale.x), std::fabs(a->at.scale.y), std::fabs(a->at.scale.z)});
                for (usize i = 0; i < a->skinned->soft_parts.size(); ++i) {
                    const geometry::SoftPart& p = a->skinned->soft_parts[i];
                    const float out = i < a->soft.size() ? length(a->soft[i].offset) : 0.0f;
                    parts.push_back({{"part", p.name}, {"reach", p.unit * size * own.amount}, {"out", out}});
                }
                soft.push_back({{"id", id}, {"on", own.on}, {"hz", own.hz}, {"damping", own.damping}, {"amount", own.amount},
                                {"joints", joints}, {"parts", parts}});
            }
        }
        return Json{{"on", j.on}, {"hz", j.hz}, {"damping", j.damping}, {"amount", j.amount}, {"characters", soft}};
    };
    add(registry,
        {"get_jiggle",
         "Reports jiggle: the soft parts of animated characters (breasts, and any joint named for "
         "buttocks, belly or jiggle) lagging behind the body and springing back as it moves. `on`, "
         "`hz` (how often a person-sized one swings; a giant's slower by the square root of her size), "
         "`damping`, `amount`, and `characters`: each animated one with soft parts, its `joints` and its "
         "`parts` without bones (buttocks, belly and thighs found on the body at import, moved by morphs), "
         "each with the most it strays and how far it is `out` now (metres).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state, jiggle_json](const Json&, CommandContext&) {
             if (state.animation == nullptr) return no_animation();
             return CommandResult::success(jiggle_json());
         }});

    add(registry,
        {"set_jiggle",
         "Sets jiggle (get_jiggle): `on`, `hz` 0.5 to 8 (default 2.2), `damping` 0.05 to 1 (default 0.2: "
         "1 does not bounce), `amount` 0 to 3 (default 1: how far a soft part strays, times 1.8% of the body's "
         "height, 3 cm on a 1.7 m one, at the character's size), for every character without its own (set_entity's "
         "`character`, saved with the scene); off here is off for all. View state, not saved. Returns get_jiggle.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"hz", {{"type", "number"}, {"minimum", 0.5}, {"maximum", 8}}},
                {"damping", {{"type", "number"}, {"minimum", 0.05}, {"maximum", 1}}},
                {"amount", {{"type", "number"}, {"minimum", 0}, {"maximum", 3}}}}}},
         false,
         [&state, jiggle_json](const Json& args, CommandContext&) {
             if (state.animation == nullptr) return no_animation();
             JiggleSettings& j = state.animation->jiggle_settings;
             if (args.contains("on")) j.on = args["on"].get<bool>();
             if (args.contains("hz")) j.hz = args["hz"].get<float>();
             if (args.contains("damping")) j.damping = args["damping"].get<float>();
             if (args.contains("amount")) j.amount = args["amount"].get<float>();
             return CommandResult::success(jiggle_json());
         }});

    add(registry,
        {"get_animation",
         "Reports animation: with `id`, that entity's saved animation and what plays now (the main clip "
         "and its time, the clip fading out or held blended and its weight, whether its own posed copy "
         "is drawn yet, the pose's bounding sphere; or why it is not animated); without, how many "
         "entities animate, wait for a place or stand frozen past the limit, and whether paused.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"id", id_schema()}}}},
         false, // follows the scene's latest edits first (a scene just loaded)
         [&state](const Json& args, CommandContext&) {
             if (state.animation == nullptr || state.meshes == nullptr) return no_animation();
             state.animation->follow_now(state.scene, *state.meshes, state.scene.untaken_changes());
             if (!args.contains("id")) return CommandResult::success(summary_json(*state.animation));
             const world::EntityId id = args["id"].get<world::EntityId>();
             if (state.scene.find(id) == nullptr) {
                 return CommandResult::failure("no entity with id " + std::to_string(id) + "; list_entities shows them");
             }
             return CommandResult::success(animation_json(state, id));
         }});
}

} // namespace giant::editor
