#include "character_cards.h"

#include "../animation_state.h"
#include "../audio_state.h"
#include "../details_cards.h"
#include "../hit_targets.h"
#include "../limb_state.h"
#include "../mesh_library.h"
#include "../physics_state.h"
#include "../ragdoll_state.h"
#include "asset_browser.h"
#include "cards.h"
#include "icons.h"
#include "look.h"

#include "giant/core/text.h"
#include "giant/platform/window.h"
#include "giant/sim/hit_shapes.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace giant::editor {
namespace {

using ai::Json;

// A number being dragged or typed: shown as it moves, handed on when it is let go.
struct HeldNumber {
    ImGuiID id = 0;
    float value = 0.0f;

    // The new value, once.
    std::optional<float> drag(const char* label, float saved, float speed, float min, float max, const char* format) {
        const ImGuiID mine = ImGui::GetID(label);
        float shown = id == mine ? value : saved;
        const bool moved = ImGui::DragFloat(label, &shown, speed, min, max, format, ImGuiSliderFlags_AlwaysClamp);
        if (moved) {
            id = mine;
            value = shown;
        }
        const bool done = ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::IsItemDeactivated() && id == mine) id = 0;
        if (done && shown != saved) return shown;
        return std::nullopt;
    }
};

// A line of text, handed on when the box is left or Enter pressed (ImGui keeps what is typed until then).
template <usize N>
std::optional<std::string> text_box(const char* label, const char* hint, std::string_view saved) {
    std::array<char, N> text{};
    (void)saved.copy(text.data(), text.size() - 1);
    ImGui::InputTextWithHint(label, hint, text.data(), text.size());
    if (ImGui::IsItemDeactivatedAfterEdit() && saved != text.data()) return std::string(text.data());
    return std::nullopt;
}

// The path of an asset dropped on the last control, when its name ends in one of `endings`.
std::optional<std::string> dropped_asset(std::initializer_list<std::string_view> endings) {
    std::optional<std::string> out;
    if (!ImGui::BeginDragDropTarget()) return out;
    const ImGuiPayload* p = ImGui::GetDragDropPayload();
    if (p != nullptr && p->IsDataType(k_asset_payload) && p->DataSize == static_cast<int>(sizeof(AssetPayload))) {
        AssetPayload asset{};
        std::memcpy(&asset, p->Data, sizeof asset);
        asset.path[sizeof asset.path - 1] = '\0';
        std::string path = asset.path;
        const bool fits = std::any_of(endings.begin(), endings.end(), [&](std::string_view e) {
            return path.size() > e.size() && std::equal(e.begin(), e.end(), path.end() - static_cast<std::ptrdiff_t>(e.size()),
                                                        [](char a, char b) { return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b); });
        });
        if (fits && ImGui::AcceptDragDropPayload(k_asset_payload) != nullptr) out = std::move(path);
    }
    ImGui::EndDragDropTarget();
    return out;
}

// A file chosen in the system's Open dialog, which answers later and maybe from another thread; the
// box it was asked for, on the thing it was asked for, takes it.
struct Chosen {
    struct Box {
        std::mutex mutex;
        std::string file;
        std::string for_what;
    };
    std::shared_ptr<Box> box = std::make_shared<Box>();

    // The button at the end of a box's row.
    void button(const EditorState& state, const char* name, const char* endings, const std::string& for_what) {
        ImGui::BeginDisabled(state.window == nullptr);
        if (ImGui::Button(icons::folder_open, ImVec2(ImGui::GetFrameHeight(), 0.0f))) {
            platform::choose_file(state.window, {{name, endings}}, [to = box, for_what](std::optional<std::filesystem::path> file) {
                if (!file) return;
                const std::lock_guard lock(to->mutex);
                to->file = path_to_utf8(*file);
                to->for_what = for_what;
            });
        }
        ImGui::EndDisabled();
        item_help("Choose a file", "Opens a window to find it on this PC.");
    }
    std::optional<std::string> take(const std::string& for_what) {
        const std::lock_guard lock(box->mutex);
        if (box->file.empty()) return std::nullopt;
        std::string file = std::exchange(box->file, {});
        if (box->for_what != for_what) return std::nullopt; // (another is picked by now: not put on that one)
        return file;
    }
};

// A box to drop or type a file's path in, and the button to choose one.
template <usize N>
std::optional<std::string> file_box(const EditorState& state, Chosen& chosen, const char* label, const char* hint, const char* title,
                                    const char* about, const char* kind, const char* endings, std::initializer_list<std::string_view> drops,
                                    const std::string& for_what) {
    ImGui::PushID(label);
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - gap, 1.0f));
    std::optional<std::string> file = text_box<N>(label, hint, {});
    item_help(title, about);
    if (auto dropped = dropped_asset(drops)) file = std::move(dropped);
    ImGui::SameLine(0.0f, gap);
    chosen.button(state, kind, endings, for_what);
    if (auto picked = chosen.take(for_what)) file = std::move(picked);
    ImGui::PopID();
    return file;
}

const MeshLibrary::Mesh* character_of(const EditorState& state, const world::Entity& e) {
    if (state.meshes == nullptr || e.shape != world::Shape::mesh) return nullptr;
    const MeshLibrary::Mesh* mesh = state.meshes->find_normalized(e.mesh);
    return mesh != nullptr && mesh->skinned != nullptr ? mesh : nullptr;
}

// A note over the whole width, in the hint's colour or a warning's.
void note(const std::string& text, bool warn = false) {
    ImGui::PushStyleColor(ImGuiCol_Text, warn ? to_imvec(k_warn) : look().text3);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

// One of the file's clips; `none` (when not null) is offered first and chosen as "".
std::optional<std::string> clip_combo(const char* label, const MeshLibrary::Skinned& skinned, const std::string& now, const char* none) {
    std::optional<std::string> out;
    const char* shown = !now.empty() ? now.c_str() : none != nullptr ? none : "Pick a clip";
    if (!ImGui::BeginCombo(label, shown)) return out;
    if (none != nullptr && ImGui::Selectable(none, now.empty())) out = std::string();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(skinned.clips.size()));
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const anim::Clip& clip = skinned.clips[static_cast<usize>(i)];
            ImGui::PushID(i);
            if (ImGui::Selectable(clip.name.c_str(), clip.name == now)) out = clip.name;
            const std::string& file = skinned.clip_file(static_cast<u32>(i));
            char length[48];
            std::snprintf(length, sizeof length, "%.2f s", static_cast<double>(clip.duration));
            item_note(file.empty() ? std::string(length) : std::string(length) + ", from " + file);
            ImGui::PopID();
        }
    }
    ImGui::EndCombo();
    return out;
}

struct AnimationCard {
    EditorState& state;
    world::EntityId of = 0; // whose the choices below are
    std::string mesh;
    HeldNumber speed;
    Chosen add_file, add_voice;
    std::string try_a, try_b, sound, words;
    float weight = 0.5f;
    bool in_step = true;

    explicit AnimationCard(EditorState& s) : state(s) {}

    void draw(const world::Entity& e, DetailsEdit& edit) {
        const MeshLibrary::Mesh* m = character_of(state, e);
        if (m == nullptr || state.animation == nullptr) return;
        // (Held for this call: a command may read the file again.)
        const std::shared_ptr<const MeshLibrary::Skinned> skinned = m->skinned;
        if (of != e.id || mesh != e.mesh) {
            of = e.id;
            mesh = e.mesh;
            speed = {};
            try_a.clear();
            try_b.clear();
        }
        // (Copied: a command changes the entity it is read from.)
        const world::EntityAnimation saved = e.animation;
        const std::string name = e.name;
        const auto set = [&](Json more) {
            Json args{{"id", of}, {"clip", saved.clip}, {"speed", saved.speed}, {"loop", saved.loop}};
            args.update(more);
            edit.run("set_animation", std::move(args));
        };

        if (skinned->clips.empty()) note("This model has no animations of its own. Add animation files below.");
        const bool lost = !saved.clip.empty() && skinned->find_clip(saved.clip) == anim::k_no_clip;
        if (const auto clip = clip_combo("Plays", *skinned, saved.clip, "Nothing (rest pose)")) set({{"clip", *clip}});
        item_help("Plays", "The animation it plays, saved with the scene.");
        if (lost) note("Its model has no animation named \"" + saved.clip + "\": pick another.", true);
        ImGui::BeginDisabled(saved.clip.empty() || lost);
        if (Cards::reset_dot(saved.speed != 1.0f, "Speed")) set({{"speed", 1.0f}});
        if (const auto v = speed.drag("Speed", saved.speed, 0.01f, -world::k_max_animation_speed, world::k_max_animation_speed, "x%.2f")) {
            set({{"speed", *v}});
        }
        item_help("Speed", "How fast it plays: 1 as made, 0 holds it still, below 0 plays it backwards.");
        bool loop = saved.loop;
        if (Cards::reset_dot(!saved.loop, "Repeats")) set({{"loop", true}});
        if (ImGui::Checkbox("Repeats", &loop)) set({{"loop", loop}});
        item_help("Repeats", "Over and over. Off: once, then it holds the end.");
        ImGui::EndDisabled();

        bool matched = !saved.matched.empty();
        ImGui::BeginDisabled(skinned->clips.empty() && !matched);
        if (ImGui::Checkbox("Matches its movement", &matched)) {
            Json args{{"matched", matched ? Json::array({"*"}) : Json::array()}};
            if (lost) args["clip"] = "";
            set(std::move(args));
        }
        ImGui::EndDisabled();
        item_help("Matches its movement", "Stands, walks, runs and turns by itself as it is moved, picking among its animations every frame. "
                                          "Plays is used only until it is ready.");
        if (!saved.matched.empty()) {
            const world::Entity* now = state.scene.find(of); // (a control above may have changed it)
            if (const std::string problem = now != nullptr ? state.animation->motion_problem(*now, *state.meshes) : std::string();
                !problem.empty()) {
                note("It cannot match its movement: " + problem, true);
            } else if (saved.matched.size() > 1 || saved.matched.front() != "*") {
                note("Among " + std::to_string(saved.matched.size()) + " chosen animations.");
            }
        }

        const bool visible = e.visible;
        draw_files(edit);
        draw_try(visible, edit, *skinned, set);
        draw_line(edit, name);
    }

    void draw_files(DetailsEdit& edit) {
        ImGui::SeparatorText("Animation files");
        const world::CharacterAnimations* list = nullptr;
        for (const world::CharacterAnimations& c : state.scene.character_animations()) {
            if (c.mesh == mesh) list = &c;
        }
        std::optional<std::string> gone;
        const float x = ImGui::GetFrameHeight();
        for (usize i = 0; list != nullptr && i < list->files.size(); ++i) {
            const std::string& file = list->files[i];
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Button(icons::x, ImVec2(x, 0.0f))) gone = file;
            item_help("Take it off", "Its animations leave this model. Undo brings them back.");
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::AlignTextToFramePadding();
            const usize slash = file.find_last_of('/');
            ImGui::TextUnformatted(file.c_str() + (slash == std::string::npos ? 0 : slash + 1));
            item_note(file);
            ImGui::PopID();
        }
        if (gone) edit.run("remove_animations", {{"path", mesh}, {"files", Json::array({*gone})}});
        const auto file = file_box<world::k_max_mesh_path_bytes>(
            state, add_file, "##add file", "Drop a file, or type its path", "Add an animation file",
            "An .fbx, .glb or .gltf made for the same skeleton (Character Creator's Motion export, a walk from elsewhere). Its "
            "animations join this model's, for everyone using it. Drag one here from Assets, or type its path and press Enter.",
            "Animations", "fbx;glb;gltf", {".fbx", ".glb", ".gltf"}, mesh);
        if (file) edit.run("add_animations", {{"path", mesh}, {"files", Json::array({*file})}});
    }

    template <typename Set>
    void draw_try(bool visible, DetailsEdit& edit, const MeshLibrary::Skinned& skinned, const Set& set) {
        ImGui::SeparatorText("Try in the view");
        if (skinned.find_clip(try_a) == anim::k_no_clip) try_a.clear();
        if (skinned.find_clip(try_b) == anim::k_no_clip) try_b.clear();
        // What it plays now (looked up here: a command above may have let it go, and one below may).
        const AnimationState::Animated* playing = state.animation->find(of);
        const bool by_command = playing != nullptr && playing->by_command;
        if (playing != nullptr && !playing->held_pose && !playing->matching && playing->player.main().clip < playing->skinned->clips.size()) {
            const anim::ClipState& main = playing->player.main();
            const anim::Clip& clip = playing->skinned->clips[main.clip];
            ImGui::PushStyleColor(ImGuiCol_Text, look().text3);
            ImGui::Text("%s: %.2f of %.2f s", clip.name.c_str(), static_cast<double>(main.time), static_cast<double>(clip.duration));
            ImGui::PopStyleColor();
        } else if (!visible) {
            note("Hidden: nothing plays.");
        }
        ImGui::BeginDisabled(skinned.clips.empty() || !visible);
        if (const auto clip = clip_combo("Clip", skinned, try_a, nullptr)) {
            try_a = *clip;
            edit.run("play_animation", {{"id", of}, {"clip", try_a}});
        }
        item_help("Clip", "Plays it now, to look at. Nothing is saved.");
        ImGui::BeginDisabled(try_a.empty());
        const auto blend = [&] {
            edit.run("blend_animations", {{"id", of}, {"a", try_a}, {"b", try_b}, {"weight", weight}, {"sync", in_step}});
        };
        if (const auto clip = clip_combo("Mixed with", skinned, try_b, "Nothing")) {
            try_b = *clip;
            if (try_b.empty()) {
                edit.run("play_animation", {{"id", of}, {"clip", try_a}});
            } else {
                blend();
            }
        }
        item_help("Mixed with", "A second animation held together with the first: a walk with a run, a stand with a wave.");
        if (!try_b.empty()) {
            if (ImGui::SliderFloat("Mix", &weight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) blend();
            item_help("Mix", "0 is all of the first, 1 all of the second.");
            if (ImGui::Checkbox("In step", &in_step)) blend();
            item_help("In step", "Both at the same part of their length, so the feet of a walk and a run land together.");
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!by_command);
        if (ImGui::Button("Back to its own")) {
            set(Json::object());
            try_a.clear();
            try_b.clear();
        }
        ImGui::EndDisabled();
        item_help("Back to its own", "Ends the try: it plays what is saved again.");
        const bool paused = state.animation->paused();
        const char* hold = paused ? "Go on" : "Hold all";
        beside(button_width("Hold all"));
        if (ImGui::Button(hold)) edit.run("step_animation", {{"paused", !paused}});
        item_help(paused ? "Go on" : "Hold all", paused ? "Every animation moves on again." : "Every animation in the view stands still, to look at a pose.");
        beside(ImGui::GetFrameHeight());
        ImGui::BeginDisabled(!paused);
        if (ImGui::Button(icons::step_forward)) edit.run("step_animation", {{"seconds", 1.0 / 30.0}});
        ImGui::EndDisabled();
        item_help("Step", "Moves every held animation on by a thirtieth of a second.");
    }

    void draw_line(DetailsEdit& edit, const std::string& name) {
        if (state.audio == nullptr) return;
        ImGui::SeparatorText("Say a line");
        if (!sound.empty() && state.audio->path_of(sound).empty()) sound.clear();
        if (ImGui::BeginCombo("Line", sound.empty() ? "Pick a sound" : sound.c_str())) {
            for (const std::string& s : state.audio->names()) {
                if (state.audio->path_of(s).empty()) continue; // (made here: nobody's voice)
                if (ImGui::Selectable(s.c_str(), s == sound)) sound = s;
            }
            ImGui::EndCombo();
        }
        item_help("Line", "A voice recording loaded from a file.");
        const auto file = file_box<1024>(state, add_voice, "##add voice", "Drop a .wav, or type its path", "Add a recording",
                                         "A .wav of the line being said. Its lips are worked out by themselves.", "Recordings", "wav",
                                         {".wav"}, "");
        if (file) {
            const std::vector<std::string> taken = state.audio->names();
            // (One loaded already is picked again.)
            const auto had = std::find_if(taken.begin(), taken.end(), [&](const std::string& s) { return state.audio->path_of(s) == *file; });
            sound = had != taken.end() ? *had : sound_name_for(*file, taken);
            if (had == taken.end() && !sound.empty()) edit.run("load_sound", {{"name", sound}, {"path", *file}});
        }
        ImGui::BeginDisabled(sound.empty());
        if (ImGui::Button("Say it")) edit.run("speak", {{"id", of}, {"sound", sound}});
        ImGui::EndDisabled();
        item_help("Say it", "Says the line from its mouth now, its lips moving, with subtitles when it has words.");
        if (sound.empty()) return;
        const AudioState::Lips lips = state.audio->lips(sound);
        beside(ImGui::CalcTextSize("No lip movement").x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(look().text3, "%s", lips == AudioState::Lips::ready ? "Lips ready" : lips == AudioState::Lips::baking ? "Working out lips" : "No lip movement");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (const auto typed = text_box<4096>("##words", "What is said, for subtitles", words)) words = *typed;
        item_help("Words", "The line as text. Written beside the recording with its lips, so it keeps them.");
        if (ImGui::Button("Make subtitles")) {
            edit.run("bake_lip_sync", {{"path", state.audio->path_of(sound)}, {"text", words}, {"speaker", name}});
        }
        item_help("Make subtitles", "Works out the lips and times the words to the voice, and saves both beside the recording.");
    }
};

struct BodyCard {
    EditorState& state;
    HeldNumber held;
    // How many bones each zone takes, worked out again when the model or its zones change.
    std::shared_ptr<const MeshLibrary::Skinned> counted;
    sim::HitZoneMap counted_zones;
    std::vector<u32> bones;
    u32 in_none = 0;

    explicit BodyCard(EditorState& s) : state(s) {}

    void draw(const world::Entity& e, DetailsEdit& edit) {
        const MeshLibrary::Mesh* m = character_of(state, e);
        if (m == nullptr) return;
        const std::shared_ptr<const MeshLibrary::Skinned> skinned = m->skinned;
        const world::EntityId id = e.id;
        const std::string mesh = e.mesh;
        const bool can_walk = e.body == world::BodyKind::none, visible = e.visible;
        if (state.ragdolls != nullptr) draw_limp(id, can_walk, visible, *skinned, edit);
        if (state.limbs != nullptr) draw_limbs(id, edit);
        if (state.hits != nullptr) draw_zones(mesh, skinned, edit);
    }

    void draw_limp(world::EntityId id, bool can_walk, bool visible, const MeshLibrary::Skinned& skinned, DetailsEdit& edit) {
        const bool simulating = state.physics != nullptr && state.physics->simulating();
        const RagdollState::Ragdoll* limp = state.ragdolls->current(state.scene) ? state.ragdolls->find(id) : nullptr;
        const bool is_limp = limp != nullptr;
        const bool has_bones = !skinned.capsules.empty();
        ImGui::BeginDisabled(!simulating || is_limp || !visible || !has_bones);
        if (ImGui::Button("Go limp")) edit.run("ragdoll_entity", {{"id", id}});
        ImGui::EndDisabled();
        item_help("Go limp", !simulating  ? "It falls as its bones would. Press Play or Simulate first."
                             : !has_bones ? "Its model has no bones to fall with."
                             : !visible   ? "Hidden: show it first."
                                          : "It falls from the pose it is in, as its bones would.");
        beside(button_width("Get up"));
        ImGui::BeginDisabled(!is_limp || !can_walk);
        if (ImGui::Button("Get up")) edit.run("get_up", {{"id", id}});
        ImGui::EndDisabled();
        item_help("Get up", can_walk ? "Rises from where it lies." : "Only a character whose Physics body is None can get up and walk.");
        beside(button_width("Put back"));
        ImGui::BeginDisabled(!is_limp);
        if (ImGui::Button("Put back")) edit.run("stop_ragdoll", {{"id", id}});
        ImGui::EndDisabled();
        item_help("Put back", "Stands where the scene has it again, at once.");
    }

    // The number as a person reads it: 0.01, not the float a hair under it (which the command's least refuses).
    static double as_shown(float v) { return std::round(static_cast<double>(v) * 1e4) / 1e4; }
    // A setting of `command`'s, set when let go; its dot puts `usual` back.
    void number(DetailsEdit& edit, const char* command, const char* field, const char* label, float now, float usual, float speed, float min,
                float max, const char* format, const char* about) {
        if (Cards::reset_dot(now != usual, label)) edit.run(command, {{field, as_shown(usual)}});
        if (const auto v = held.drag(label, now, speed, min, max, format)) edit.run(command, {{field, as_shown(*v)}});
        item_help(label, about);
    }
    void whole(DetailsEdit& edit, const char* command, const char* field, const char* label, u32 now, u32 usual, float speed, u32 min, u32 max,
               const char* about) {
        if (Cards::reset_dot(now != usual, label)) edit.run(command, {{field, usual}});
        const auto v = held.drag(label, static_cast<float>(now), speed, static_cast<float>(min), static_cast<float>(max), "%.0f");
        item_help(label, about);
        if (!v) return;
        const u32 to = static_cast<u32>(std::clamp(*v + 0.5f, static_cast<float>(min), static_cast<float>(max)));
        if (to != now) edit.run(command, {{field, to}});
    }

    void draw_limbs(world::EntityId id, DetailsEdit& edit) {
        ImGui::SeparatorText("Giants are solid (every giant)");
        const LimbState::Settings s = state.limbs->settings(), usual;
        bool on = s.on;
        if (Cards::reset_dot(s.on != usual.on, "Solid limbs")) edit.run("set_limbs", {{"on", usual.on}});
        if (ImGui::Checkbox("Solid limbs", &on)) edit.run("set_limbs", {{"on", on}});
        item_help("Solid limbs", "Each limb of a giant is solid as it moves: people climb her and are carried, and what she kicks breaks. "
                                 "Lasts until the editor closes.");
        ImGui::BeginDisabled(!s.on);
        constexpr const char* k_set = "set_limbs";
        number(edit, k_set, "from_radius", "From thickness", s.from_radius, usual.from_radius, 0.01f, 0.01f, 1000.0f, "%.2f m",
               "A character counts as a giant once its thickest part has this radius: 0.5 m is about three times a person. "
               "Lasts until the editor closes.");
        number(edit, k_set, "least_radius", "Thinnest limb", s.least_radius, usual.least_radius, 0.005f, 0.01f, 1000.0f, "%.2f m",
               "Limbs thinner than this are left out (fingers of a smaller giant). Lasts until the editor closes.");
        number(edit, k_set, "within", "Within", s.within, usual.within, 1.0f, 0.0f, 1000000.0f, "%.0f m",
               "How near a giant must be to the player, or the camera, to be solid. Lasts until the editor closes.");
        whole(edit, k_set, "most", "Most limbs", s.most, usual.most, 1.0f, 0, 1024,
              "Solid limbs in all, the nearest giants first. Lasts until the editor closes.");
        ImGui::EndDisabled();
        if (const u32 bodies = state.limbs->bodies_of(id); bodies > 0) note("This one has " + std::to_string(bodies) + " solid limbs now.");
    }

    void count_bones(const std::shared_ptr<const MeshLibrary::Skinned>& skinned, const sim::HitZoneMap& map) {
        if (counted == skinned && counted_zones == map) return;
        counted = skinned;
        counted_zones = map;
        bones.assign(map.rules.size(), 0);
        in_none = 0;
        for (const anim::BoneCapsule& c : skinned->capsules) {
            const u16 zone = c.joint < skinned->skeleton.names.size() ? map.zone_of(skinned->skeleton.names[c.joint]) : sim::k_no_zone;
            if (zone < bones.size()) {
                ++bones[zone];
            } else {
                ++in_none;
            }
        }
    }

    void draw_zones(const std::string& mesh, const std::shared_ptr<const MeshLibrary::Skinned>& skinned, DetailsEdit& edit) {
        ImGui::SeparatorText("Hit zones (this model)");
        const sim::HitZoneMap map = state.hits->zones(mesh); // (copied: a command changes it)
        count_bones(skinned, map);
        std::optional<sim::HitZoneMap> changed;
        const float x = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemInnerSpacing.x;
        for (usize i = 0; i < map.rules.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const float room = ImGui::GetContentRegionAvail().x - x - gap * 2.0f;
            ImGui::SetNextItemWidth(room * 0.35f);
            if (const auto zone = text_box<world::k_max_name_bytes + 1>("##zone", "Zone", map.rules[i].zone); zone && !zone->empty()) {
                if (!changed) changed = map;
                changed->rules[i].zone = *zone;
            }
            item_help("Zone", "Its name, as a hit reports it (\"head\"). It has " + std::to_string(bones[i]) + " of this model's bones.");
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(room * 0.65f);
            if (const auto words = text_box<1024>("##words", "Words in a bone's name", words_line(map.rules[i].match))) {
                if (std::vector<std::string> list = words_of(*words); !list.empty()) {
                    if (!changed) changed = map;
                    changed->rules[i].match = std::move(list);
                }
            }
            item_help("Words in a bone's name", "A bone whose name holds one of these is in this zone; the first zone that fits takes it. "
                                                "Commas between them.");
            ImGui::SameLine(0.0f, gap);
            if (ImGui::Button(icons::x, ImVec2(x, 0.0f))) {
                if (!changed) changed = map;
                changed->rules.erase(changed->rules.begin() + static_cast<std::ptrdiff_t>(i));
                ImGui::PopID();
                break; // (the rest next frame: their places moved)
            }
            item_help("Take it out", "Its bones fall to the zones below, or to none.");
            ImGui::PopID();
        }
        ImGui::BeginDisabled(map.rules.size() >= 256);
        if (ImGui::Button("Add a zone")) {
            if (!changed) changed = map;
            changed->rules.push_back({"new zone", {"bone name"}});
        }
        ImGui::EndDisabled();
        item_help("Add a zone", "Another named part of the body, at the end of the list.");
        beside(button_width("Usual zones"));
        bool reset = false;
        ImGui::BeginDisabled(map == sim::default_hit_zones());
        reset = ImGui::Button("Usual zones");
        ImGui::EndDisabled();
        item_help("Usual zones", "Head, neck, torso, arms and legs again. Zones last until the editor closes.");
        if (in_none > 0) note(std::to_string(in_none) + " bones are in no zone.");
        if (reset) {
            edit.run("set_hit_zones", {{"mesh", mesh}, {"reset", true}});
        } else if (changed) {
            Json zones = Json::array();
            for (const sim::HitZoneRule& r : changed->rules) zones.push_back({{"zone", r.zone}, {"match", r.match}});
            edit.run("set_hit_zones", {{"mesh", mesh}, {"zones", std::move(zones)}});
        }
    }
};

} // namespace

std::vector<std::string> words_of(std::string_view typed) {
    std::vector<std::string> out;
    while (!typed.empty()) {
        const usize comma = std::min(typed.find(','), typed.size());
        std::string_view word = typed.substr(0, comma);
        typed.remove_prefix(std::min(comma + 1, typed.size()));
        const usize from = word.find_first_not_of(" \t");
        if (from == std::string_view::npos) continue;
        word = word.substr(from, word.find_last_not_of(" \t") - from + 1);
        if (std::find(out.begin(), out.end(), word) == out.end()) out.emplace_back(word);
    }
    return out;
}

std::string words_line(const std::vector<std::string>& words) {
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out += ", ";
        out += w;
    }
    return out;
}

std::string sound_name_for(std::string_view path, const std::vector<std::string>& taken) {
    constexpr usize k_most = 64;
    const auto cut = [](std::string_view s, usize most) {
        if (s.size() <= most) return s;
        while (most > 0 && (static_cast<unsigned char>(s[most]) & 0xC0u) == 0x80u) --most;
        return s.substr(0, most);
    };
    if (const usize slash = path.find_last_of("/\\"); slash != std::string_view::npos) path.remove_prefix(slash + 1);
    if (const usize dot = path.find_last_of('.'); dot != std::string_view::npos && dot > 0) path = path.substr(0, dot);
    if (path.empty()) return {};
    std::string name(cut(path, k_most));
    for (u32 n = 2; std::find(taken.begin(), taken.end(), name) != taken.end(); ++n) {
        const std::string end = " " + std::to_string(n);
        name = std::string(cut(path, k_most - end.size())) + end;
    }
    return name;
}

bool register_character_cards(EditorState& state) {
    const auto shows = [&state](const world::Entity& e) { return character_of(state, e) != nullptr; };
    DetailsCardSpec animation;
    animation.title = "Animation";
    animation.icon = icons::film;
    animation.about = "What it plays, its animation files, and saying a line with its lips moving.";
    animation.settings = {"Plays", "Clip", "Speed", "Repeats", "Matches its movement", "Animation files", "Try in the view", "Mixed with",
                          "Mix", "In step", "Hold all", "Say a line", "Lip sync", "Subtitles", "Voice"};
    animation.order = 130;
    animation.shows = [&state, shows](const world::Entity& e) { return state.animation != nullptr && shows(e); };
    animation.draw = [card = std::make_shared<AnimationCard>(state)](const world::Entity& e, DetailsEdit& edit) { card->draw(e, edit); };
    DetailsCardSpec body;
    body.title = "Body";
    body.icon = icons::bone;
    body.about = "Going limp and getting up, a giant's solid limbs, and hit zones.";
    body.settings = {"Go limp", "Ragdoll", "Get up", "Put back", "Solid limbs", "From thickness", "Thinnest limb", "Within", "Most limbs", "Hit zones"};
    body.order = 135;
    body.shows = shows;
    body.draw = [card = std::make_shared<BodyCard>(state)](const world::Entity& e, DetailsEdit& edit) { card->draw(e, edit); };
    const bool first = state.details_cards.add(std::move(animation));
    return state.details_cards.add(std::move(body)) && first;
}

} // namespace giant::editor
