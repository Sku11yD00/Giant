#include "animation_state.h"

#include "giant/core/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace giant::editor {

namespace {

// Working out a pose is a few microseconds a character: two workers are plenty.
constexpr u32 k_workers = 2;
// A saved animation changing fades into the new one (no pop), once posed.
constexpr float k_saved_fade_seconds = 0.2f;
// How fast the velocity a matched entity is taken to move at follows its goal's (halving the gap).
constexpr float k_goal_half_seconds = 0.2f;

// Where in its pose interval an entity's poses fall, in [0, 1): by its id,
// so a crowd started at once (or come into a tier at once) is spread over
// the frames, not all posed on the same ones.
double phase_of(world::EntityId id) {
    return static_cast<double>((static_cast<u64>(id) * 0x9E3779B97F4A7C15ull) >> 11) * 0x1.0p-53;
}

// A number that is one, within `most` either way; else 0.
float goal_number(float v, float most) { return std::isfinite(v) ? std::clamp(v, -most, most) : 0.0f; }

// The database of `m`'s clips (a build job's whole work).
void build_motion(AnimationState::Motion& m) {
    const MeshLibrary::Skinned& s = *m.skinned;
    const anim::MotionJoints joints = anim::find_motion_joints(s.skeleton);
    std::vector<anim::MotionClip> chosen;
    if (m.names.size() == 1 && m.names.front() == "*") {
        for (u32 c = 0; c < s.clips.size(); ++c) chosen.push_back({c, false});
    } else {
        for (const std::string& name : m.names) {
            const u32 c = s.find_clip(name);
            if (c == anim::k_no_clip) {
                m.missing.push_back(name);
            } else if (std::none_of(chosen.begin(), chosen.end(),
                                    [c](const anim::MotionClip& had) { return had.clip == c; })) {
                chosen.push_back({c, false});
            }
        }
    }
    if (!joints.found()) {
        m.problem = "its hips and feet were not found by their names (Hips or pelvis, LeftFoot, RightFoot, CC_Base_Hip, CC_Base_L_Foot or the like)";
    } else if (chosen.empty()) {
        m.problem = "it has none of the clips to match among";
    } else {
        for (anim::MotionClip& c : chosen) c.loop = anim::clip_loops(s.skeleton, s.clips[c.clip], joints);
        m.problem = anim::build_motion_database(s.skeleton, s.clips, chosen, joints, anim::MotionSettings{}, m.db);
    }
    m.ready.store(true, std::memory_order_release);
}

} // namespace

AnimationState::AnimationState(render::Renderer* renderer)
    : m_renderer(renderer), m_jobs(k_workers), m_build_jobs(1) {}

void AnimationState::set_goal(world::EntityId id, const MotionGoal& goal) {
    // (Faster than anything walks; more than a turn right round.)
    const auto it = m_animated.find(id);
    if (it == m_animated.end()) return; // (not animated: nothing to steer)
    it->second->goal = {goal_number(goal.across, 100.0f), goal_number(goal.along, 100.0f),
                        goal_number(goal.turn, 6.2831853f)};
    it->second->goal_set = true;
}

AnimationState::MotionGoal AnimationState::goal_of(const Vec3& velocity, float yaw) {
    const float s = std::sin(yaw);
    const float c = std::cos(yaw);
    return {velocity.x * c - velocity.z * s, velocity.x * s + velocity.z * c, 0.0f};
}

void AnimationState::finish_motions() {
    hold_builds(false);
    m_build_jobs.wait(m_building);
}

std::string AnimationState::motion_problem(const world::Entity& e, const MeshLibrary& meshes) const {
    // (Hidden or not.)
    const MeshLibrary::Mesh* mesh = e.shape == world::Shape::mesh ? meshes.find_normalized(e.mesh) : nullptr;
    if (mesh == nullptr || mesh->skinned == nullptr || e.animation.matched.empty()) return {};
    const auto it = m_motions.find({mesh->skinned.get(), e.animation.matched});
    if (it == m_motions.end() || !it->second->ready.load(std::memory_order_acquire)) return {};
    return it->second->problem;
}

const char* AnimationState::motion_state(const Animated& a) {
    if (a.motion == nullptr) return "";
    if (!a.motion->ready.load(std::memory_order_acquire)) return "building";
    if (!a.motion->problem.empty()) return "problem";
    if (a.by_command) return "command";
    return a.matching ? "matching" : "ready"; // (built: matching from a coming update, a few a frame)
}

void AnimationState::release_motion(Animated& a) {
    a.matching = false;
    a.cut = true;
    if (a.motion == nullptr) return;
    // (A build not yet begun is then skipped; one running keeps its own hold and ends unseen.)
    const bool unmatchable = a.motion->ready.load(std::memory_order_acquire) && !a.motion->problem.empty();
    if (--a.motion->users == 0 && !unmatchable) m_motions.erase({a.motion->skinned.get(), a.motion->names});
    a.motion.reset();
}

void AnimationState::match() {
    u32 begun = 0;
    m_unmatched.clear();
    for (const auto& [id, a] : m_animated) {
        Motion* m = a->motion.get();
        const bool ready = m != nullptr && m->ready.load(std::memory_order_acquire);
        if (ready && !m->reported) {
            m->reported = true;
            if (!m->problem.empty()) {
                log_warning("editor", "animation: " + a->mesh->path + " cannot be matched: " + m->problem);
            }
        }
        if (ready && !m->problem.empty() && !m_commanded.contains(id) && !m_held.contains(id) &&
            !m_reaching.contains(id) && !m_kicking.contains(id) && (a->saved.clip.empty() || a->skinned->find_clip(a->saved.clip) == anim::k_no_clip)) {
            // Nothing to play after all: its place goes to another, unless its skin's relief
            // keeps it (wanted all the same: it stands posed at rest).
            if (!relief_wanted(id) && !wears_shapes(*a)) {
                m_unmatched.push_back(id);
                continue;
            }
        }
        const bool can = ready && m->problem.empty() && !a->by_command;
        if (can == a->matching) continue;
        if (!can) {
            a->matching = false;
            a->cut = true;
            a->dirty = true;
            continue;
        }
        // From the saved clip (or a command's play) to the matcher: a first
        // frame picked afresh, posed now. A few a frame: a crowd whose
        // database arrives is not all searched on one.
        if (begun >= matches_per_frame) continue;
        ++begun;
        a->matching = true;
        a->cut = true;
        a->dirty = true;
        a->matcher.reset();
        a->going = {a->goal.across, a->goal.along};
        a->match_seconds = 0.0;
        a->player.stop();
    }
    for (const world::EntityId id : m_unmatched) {
        m_wanted.erase(id);
        stop(id);
    }
}

double AnimationState::pose_interval(float pixels) {
    if (!(pixels < 100.0f)) return 0.0; // (NaN too) every frame
    if (pixels >= 40.0f) return 1.0 / 30.0;
    if (pixels >= 15.0f) return 1.0 / 15.0;
    if (pixels >= 5.0f) return 1.0 / 8.0;
    return 1.0 / 4.0;
}

void AnimationState::set_view(const render::View& view, u32 height_pixels) {
    const float fov = std::clamp(view.vertical_fov_degrees, 1.0f, 170.0f) * 0.017453292f;
    m_view_set = height_pixels > 0;
    m_eye = view.position;
    m_pixels_per_unit = 0.5f / std::tan(fov * 0.5f) * static_cast<float>(height_pixels);
}

void AnimationState::lod(const world::Scene& scene) {
    for (const auto& [id, a] : m_animated) {
        const world::Entity* e = scene.find(id);
        if (e != nullptr) {
            const world::Transform was = a->at;
            a->at = drawn_transform(*e); // (where its soft parts spring from: jiggle)
            if (a->drawn_at) a->at.position = *a->drawn_at;
            // A body with soft parts moved or turned (carried, put, walked by no clip): posed, so they swing.
            if (jiggle_settings.on && a->character.jiggle.value_or(true) && (!a->jiggles.empty() || (a->skinned != nullptr && !a->skinned->soft_parts.empty())) &&
                (a->at.position != was.position || !(a->at.rotation == was.rotation))) {
                a->changed = true;
            }
        }
        if (!m_view_set || e == nullptr) {
            a->interval = 0.0;
            a->pixels = 0.0f;
            continue;
        }
        // (At the size it is drawn: one grown is posed as often as its size on screen asks.)
        const world::Transform& t = drawn_transform(*e);
        const float s = std::max({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)});
        const Vec3 c = rotate(t.rotation, Vec3{a->bounds.center.x * t.scale.x, a->bounds.center.y * t.scale.y,
                                               a->bounds.center.z * t.scale.z});
        const DVec3 centre = (a->drawn_at ? *a->drawn_at : t.position) + DVec3{c.x, c.y, c.z};
        a->pixels = pixels_at(centre, static_cast<double>(a->bounds.radius * s));
        const double was = a->interval;
        a->interval = pose_interval(a->pixels);
        // Come in from every frame: its next pose from its own phase.
        if (was <= 0.0 && a->interval > 0.0) a->since_pose = phase_of(id) * a->interval;
    }
}

float AnimationState::pixels_at(const DVec3& centre, double r) const {
    const double d = std::max(length(centre - m_eye) - r, 0.1);
    return static_cast<float>(r / d) * m_pixels_per_unit;
}

const world::Transform& AnimationState::drawn_transform(const world::Entity& e) const {
    if (grown != nullptr) {
        if (const auto big = grown->find(e.id); big != grown->end()) return big->second;
    }
    return e.transform;
}

bool AnimationState::relief_near(const world::Entity& e, const MeshLibrary::Mesh& mesh, bool was) const {
    if (!m_view_set) return true;
    // (Its rest sphere round its origin: as lod's pose sphere, at the size it is drawn, before
    // any pose; a frame's difference is within the hysteresis.)
    const world::Transform& t = drawn_transform(e);
    const float s = std::max({std::fabs(t.scale.x), std::fabs(t.scale.y), std::fabs(t.scale.z)});
    const float pixels = pixels_at(t.position, static_cast<double>(mesh.skinned->rest_radius * s));
    return pixels >= (was ? k_relief_far_pixels : k_relief_near_pixels); // (NaN: not near)
}

bool AnimationState::relief_wanted(world::EntityId id) const {
    const auto it = m_relief.find(id);
    return it != m_relief.end() && it->second.wanted;
}

void AnimationState::follow_relief(const world::Scene& scene, const MeshLibrary& meshes) {
    m_relief_scratch.clear();
    for (auto& [id, r] : m_relief) {
        const world::Entity* e = scene.find(id);
        const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
        if (mesh == nullptr) continue; // (follow lets it go with the change that did it)
        r.near = relief_near(*e, *mesh, r.near);
        const bool wanted = skin_relief && r.near;
        if (wanted == r.wanted) continue;
        r.wanted = wanted;
        m_relief_scratch.push_back(id);
    }
    std::sort(m_relief_scratch.begin(), m_relief_scratch.end()); // (the same order every run)
    for (const world::EntityId id : m_relief_scratch) want_or_stop(scene, meshes, id);
}

AnimationState::~AnimationState() {
    // Builds not begun are skipped (no one holds them); one running ends first (it holds its own data).
    for (const auto& [id, a] : m_animated) a->motion.reset();
    m_motions.clear();
    finish_motions();
    if (m_renderer != nullptr) {
        for (const auto& [id, a] : m_animated) {
            m_renderer->remove_mesh(a->copy);
            for (const render::MeshId part : a->part_copies) m_renderer->remove_mesh(part);
        }
    }
}

render::MeshId AnimationState::make_copy(const geometry::SkinnedClusterMesh& clusters, u32 joints,
                                         render::MeshId source) {
    // A copy of what the library sent with the import (MeshLibrary::Mesh::skin_sources): the
    // file's geometry does not go up in a frame, only the copy's own small buffers. Without one, the first of a file's part uploads its geometry
    // and the rest share it.
    std::vector<render::MeshId>& same = m_copies_of[&clusters];
    const render::MeshId copy = source != render::k_no_mesh ? m_renderer->add_skinned_copy(source)
                                : same.empty()              ? m_renderer->add_skinned_mesh(clusters, joints)
                                                            : m_renderer->add_skinned_copy(same.front());
    if (copy != render::k_no_mesh) same.push_back(copy);
    if (same.empty()) m_copies_of.erase(&clusters);
    return copy;
}

void AnimationState::drop_copy(const geometry::SkinnedClusterMesh& clusters, render::MeshId copy) {
    if (copy == render::k_no_mesh) return;
    m_renderer->remove_mesh(copy);
    const auto same = m_copies_of.find(&clusters);
    if (same != m_copies_of.end()) {
        std::erase(same->second, copy);
        if (same->second.empty()) m_copies_of.erase(same);
    }
}

// (Its skinned file is the one its copies were made from: `skinned` is kept as copied.)
void AnimationState::drop_copies(Animated& a) {
    if (m_renderer == nullptr) return;
    const bool in_parts = !a.skinned->parts().empty();
    drop_copy(in_parts ? a.skinned->parts().front() : a.skinned->clusters(), a.copy);
    for (usize p = 0; p < a.part_copies.size(); ++p) drop_copy(a.skinned->parts()[p + 1], a.part_copies[p]);
    a.copy = render::k_no_mesh;
    a.part_copies.clear();
}

const MeshLibrary::Mesh* AnimationState::skinned_mesh(const world::Entity& e, const MeshLibrary& meshes) {
    if (e.shape != world::Shape::mesh || !e.visible) return nullptr;
    const MeshLibrary::Mesh* mesh = meshes.find_normalized(e.mesh);
    return mesh != nullptr && mesh->skinned != nullptr ? mesh : nullptr;
}

bool AnimationState::wants(const world::Entity& e, const MeshLibrary& meshes) const {
    return plays(e, meshes) || (relief_wanted(e.id) && skinned_mesh(e, meshes) != nullptr);
}

bool AnimationState::plays(const world::Entity& e, const MeshLibrary& meshes) const {
    const MeshLibrary::Mesh* mesh = skinned_mesh(e, meshes);
    if (mesh == nullptr) return false;
    if (m_commanded.contains(e.id) || m_held.contains(e.id) || m_reaching.contains(e.id) || m_kicking.contains(e.id)) return true;
    // Matched: unless its file is known not to be (then by its clip, as any other).
    if (!e.animation.matched.empty()) {
        const auto motion = m_motions.find({mesh->skinned.get(), e.animation.matched});
        if (motion == m_motions.end() || !motion->second->ready.load(std::memory_order_acquire) ||
            motion->second->problem.empty()) {
            return true;
        }
    }
    if (!e.animation.clip.empty() && mesh->skinned->find_clip(e.animation.clip) != anim::k_no_clip) return true;
    // Its own shapes: posed to wear them, if any is off its rest weight.
    if (e.character.shapes.empty()) return false;
    for (const geometry::MorphTarget& t : mesh->skinned->clusters().morphs) {
        const auto own = std::lower_bound(e.character.shapes.begin(), e.character.shapes.end(), t.name,
                                          [](const world::ShapeWeight& s, const std::string& name) { return s.name < name; });
        if (own != e.character.shapes.end() && own->name == t.name && own->weight != t.weight) return true;
    }
    return false;
}

bool AnimationState::wears_shapes(const Animated& a) {
    const std::vector<geometry::MorphTarget>& targets = a.skinned->clusters().morphs;
    for (usize t = 0; t < a.shaped.size() && t < targets.size(); ++t) {
        if (a.shaped[t] != 0 && a.shape[t] != targets[t].weight) return true;
    }
    return false;
}

JiggleSettings AnimationState::jiggle_of(const JiggleSettings& all, const world::EntityCharacter& own) {
    JiggleSettings out = all;
    out.on = all.on && own.jiggle.value_or(true);
    out.hz = own.jiggle_hz.value_or(all.hz);
    out.damping = own.jiggle_damping.value_or(all.damping);
    out.amount = own.jiggle_amount.value_or(all.amount);
    return out;
}

void AnimationState::take_character(Animated& a, const world::EntityCharacter& character) {
    a.character = character;
    const std::vector<geometry::MorphTarget>& targets = a.skinned->clusters().morphs;
    a.shape.assign(targets.size(), 0.0f);
    a.shaped.assign(targets.size(), 0);
    // (By name, sorted: a face with a thousand targets is looked through once, in no time.)
    for (usize t = 0; !character.shapes.empty() && t < targets.size(); ++t) {
        const auto own = std::lower_bound(character.shapes.begin(), character.shapes.end(), targets[t].name,
                                          [](const world::ShapeWeight& s, const std::string& name) { return s.name < name; });
        if (own == character.shapes.end() || own->name != targets[t].name) continue;
        a.shape[t] = own->weight;
        a.shaped[t] = 1;
    }
    a.dirty = true;
}

bool AnimationState::draws_skin_relief(const world::Entity& e, const MeshLibrary::Mesh& mesh) {
    // (As scene_render's material_index takes a look: skin that is not an eye; and as the
    // renderer refines it: not two-sided, cut out or glass. A cutoff counts as cut out here
    // whether or not its base colour map has come: relief is not wanted for it either way.)
    const auto relief = [](const world::Material& m) {
        return m.skin.has_value() && !m.eye.has_value() && m.skin->relief_levels > 0 && !m.two_sided &&
               !(m.alpha_cutoff > 0.0f) && !m.glass;
    };
    if (relief(e.material)) return true;
    for (usize p = 1; p < mesh.parts.size(); ++p) {
        const MeshLibrary::Part& part = mesh.parts[p];
        const world::PartLook* own = nullptr;
        for (const world::PartLook& named : e.parts) {
            if (named.name == part.name) own = &named;
        }
        if (own != nullptr ? relief(own->material) : !part.hidden && part.material && relief(*part.material)) return true;
    }
    return false;
}

void AnimationState::follow(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                            bool changed) {
    const world::Entity* e = scene.find(id);
    // Every entity drawing a skinned file, animated or not (its hit shapes).
    if (e != nullptr && skinned_mesh(*e, meshes) != nullptr) {
        m_skinned[id] = ++m_serial;
        ++m_followed;
    } else if (m_skinned.erase(id) != 0) {
        ++m_serial;
        ++m_followed;
    }
    if (const auto r = m_refused.find(id); r != m_refused.end()) {
        const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
        if (changed || mesh == nullptr || mesh->skinned != r->second.skinned) m_refused.erase(r);
    }
    const auto it = m_animated.find(id);
    if (e != nullptr && it != m_animated.end()) {
        Animated& a = *it->second;
        const MeshLibrary::Mesh* mesh = skinned_mesh(*e, meshes);
        if (mesh != a.mesh || (mesh != nullptr && mesh->skinned != a.skinned)) {
            // Another file, or the same one imported again: copied again (if still wanted).
            m_commanded.erase(id);
            stop(id);
        } else if (!(e->animation == a.saved)) {
            // Its own animation changed: that plays now, whatever a command played.
            a.saved = e->animation;
            a.by_command = false;
            m_commanded.erase(id);
            std::fill(a.holding.begin(), a.holding.end(), u8{0}); // (held morphs go with commands)
            play_saved(a, a.posed ? k_saved_fade_seconds : 0.0f);
        }
        if (const auto still = m_animated.find(id); still != m_animated.end() && !(e->character == still->second->character)) {
            take_character(*still->second, e->character);
        }
    }
    // Skin relief's: one with relief skin is wanted for it while near and relief runs.
    const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
    if (mesh != nullptr && draws_skin_relief(*e, *mesh)) {
        ReliefSkin& r = m_relief[id];
        r.near = relief_near(*e, *mesh, r.near);
        r.wanted = skin_relief && r.near;
    } else {
        m_relief.erase(id);
    }
    want_or_stop(scene, meshes, id);
}

void AnimationState::want_or_stop(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) {
    const world::Entity* e = scene.find(id);
    if (e != nullptr && wants(*e, meshes) && !m_refused.contains(id)) {
        m_wanted.insert(id);
        return;
    }
    m_wanted.erase(id);
    m_commanded.erase(id);
    stop(id);
}

void AnimationState::follow_all(const world::Scene& scene, const MeshLibrary& meshes) {
    std::vector<world::EntityId> ids(m_wanted.begin(), m_wanted.end());
    for (const auto& [id, a] : m_animated) ids.push_back(id);
    for (const auto& [id, serial] : m_skinned) ids.push_back(id);
    for (const world::Entity& e : scene.entities()) {
        if (e.shape == world::Shape::mesh) ids.push_back(e.id);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (const world::EntityId id : ids) follow(scene, meshes, id, false);
}

void AnimationState::follow_now(const world::Scene& scene, const MeshLibrary& meshes,
                                const world::SceneChanges& changed) {
    run(scene, meshes, changed, 0.0, false);
}

void AnimationState::restart_saved(const world::Scene& scene, world::EntityId id) {
    m_commanded.erase(id);
    const world::Entity* e = scene.find(id);
    const auto it = m_animated.find(id);
    if (e == nullptr || it == m_animated.end()) return;
    Animated& a = *it->second;
    a.saved = e->animation;
    a.by_command = false;
    std::fill(a.holding.begin(), a.holding.end(), u8{0});
    play_saved(a, a.posed ? k_saved_fade_seconds : 0.0f);
    a.fresh = false;
}

void AnimationState::end_play(const world::Scene& scene, world::EntityId id) {
    const world::Entity* e = scene.find(id);
    const auto it = m_animated.find(id);
    if (e == nullptr || it == m_animated.end()) {
        m_commanded.erase(id);
        return;
    }
    Animated& a = *it->second;
    const bool holds = std::any_of(a.holding.begin(), a.holding.end(), [](u8 h) { return h != 0; });
    if (!holds && !speaking(id)) m_commanded.erase(id);
    a.saved = e->animation;
    a.by_command = false;
    play_saved(a, a.posed ? k_saved_fade_seconds : 0.0f);
    a.fresh = false;
}

float AnimationState::tempo(world::EntityId id) const {
    if (!tempo_of) return 1.0f;
    const float tempo = tempo_of(id);
    return std::isfinite(tempo) ? std::clamp(tempo, 0.01f, 100.0f) : 1.0f;
}

AnimationState::Animated* AnimationState::start(const world::Scene& scene, const MeshLibrary& meshes,
                                                world::EntityId id, std::string& error) {
    const world::Entity* e = scene.find(id);
    const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
    if (mesh == nullptr) {
        error = "entity " + std::to_string(id) + " does not draw a skinned mesh";
        return nullptr;
    }
    auto a = std::make_unique<Animated>();
    a->id = id;
    a->mesh = mesh;
    a->skinned = mesh->skinned;
    if (m_renderer != nullptr) {
        // Whole, or a copy of each of its parts (all of them, or none).
        const u32 joint_count = static_cast<u32>(a->skinned->skeleton.size());
        const std::vector<geometry::SkinnedClusterMesh>& parts = a->skinned->parts();
        // (Sources of this very file: one a part, or one for the whole.)
        const std::vector<render::MeshId>& sources = mesh->skin_sources;
        const bool sent = sources.size() == std::max<usize>(parts.size(), 1);
        const auto source = [&](usize p) { return sent ? sources[p] : render::k_no_mesh; };
        a->copy = make_copy(parts.empty() ? a->skinned->clusters() : parts.front(), joint_count, source(0));
        bool made = a->copy != render::k_no_mesh;
        for (usize p = 1; made && p < parts.size(); ++p) {
            const render::MeshId part = make_copy(parts[p], joint_count, source(p));
            if (part == render::k_no_mesh) {
                made = false;
            } else {
                a->part_copies.push_back(part);
            }
        }
        if (!made) {
            drop_copies(*a);
            error = mesh->path + ": the renderer refused its skinned mesh (see the log)";
            m_refused[id] = {mesh->skinned, error};
            return nullptr;
        }
    }
    const usize joints = a->skinned->skeleton.size();
    a->local.resize(joints);
    a->model.resize(joints);
    a->before.resize(joints);
    a->skin.resize(joints);
    a->saved = e->animation;
    a->sent.assign(joints, Mat4{});
    // Its morph targets: at their rest weights where nothing animates them.
    const std::vector<geometry::MorphTarget>& targets = a->skinned->clusters().morphs;
    a->morphs.resize(targets.size());
    for (usize t = 0; t < targets.size(); ++t) a->morphs[t] = targets[t].weight;
    a->player.set_morph_rest(a->morphs);
    a->held.assign(targets.size(), 0.0f);
    a->holding.assign(targets.size(), 0);
    take_character(*a, e->character);
    play_saved(*a, 0.0f);
    Animated* out = a.get();
    m_animated[id] = std::move(a);
    return out;
}

void AnimationState::stop(world::EntityId id) {
    const auto it = m_animated.find(id);
    if (it == m_animated.end()) return;
    if (it->second->drawn) {
        m_copies.erase(id);
        m_part_copies.erase(id);
        m_redraw.push_back(id);
    }
    release_motion(*it->second);
    m_held.erase(id); // (a pose held on it goes with it)
    m_reaching.erase(id);
    m_kicking.erase(id);
    drop_copies(*it->second);
    m_animated.erase(it);
}

float AnimationState::start_of(const anim::Clip& clip, bool loop, float speed) {
    return !loop && speed < 0.0f ? clip.duration : 0.0f;
}

void AnimationState::play_saved(Animated& a, float fade) {
    const MeshLibrary::Skinned& s = *a.skinned;
    const u32 clip = a.saved.clip.empty() ? anim::k_no_clip : s.find_clip(a.saved.clip);
    if (clip == anim::k_no_clip) {
        a.player.stop();
    } else {
        a.player.play(s.skeleton, s.clips, clip, fade, a.saved.loop, start_of(s.clips[clip], a.saved.loop, a.saved.speed));
    }
    a.player.set_speed(a.saved.speed);
    a.dirty = true;
    a.fresh = true;
    a.cut = true;
    // Its database: kept when it is matched among the same clips still.
    a.matching = false; // (match() takes it up again, from a first frame)
    if (a.motion != nullptr && a.motion->names == a.saved.matched) return;
    release_motion(a);
    if (a.saved.matched.empty()) return;
    std::shared_ptr<Motion>& held = m_motions[{a.skinned.get(), a.saved.matched}];
    if (held == nullptr) {
        held = std::make_shared<Motion>();
        held->skinned = a.skinned;
        held->names = a.saved.matched;
        m_build_jobs.submit(m_building, [motion = held, hold = m_hold] {
            while (hold->load(std::memory_order_acquire)) std::this_thread::yield(); // (tests)
            if (motion.use_count() > 1) build_motion(*motion); // (else no one waits for it any more)
        });
    }
    ++held->users;
    a.motion = held;
}

AnimationState::Animated* AnimationState::animate_now(const world::Scene& scene, const MeshLibrary& meshes,
                                                      world::EntityId id, std::string& error) {
    if (scene.identity() != m_scene || meshes.version() != m_meshes_version) {
        run(scene, meshes, {}, 0.0, false); // a new scene or meshes first
    }
    const auto it = m_animated.find(id);
    if (it != m_animated.end()) return it->second.get();
    if (m_animated.size() >= max_animated) {
        error = "at most " + std::to_string(max_animated) + " entities animate at once";
        return nullptr;
    }
    return start(scene, meshes, id, error);
}

AnimationState::Playable AnimationState::playable(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                                  const std::string& clip) {
    const world::Entity* e = scene.find(id);
    const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
    if (mesh == nullptr) return Playable::not_ready;
    return mesh->skinned->find_clip(clip) == anim::k_no_clip ? Playable::no_clip : Playable::yes;
}

std::string AnimationState::play(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                 const std::string& clip, float blend_seconds, bool loop, float speed, float start) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    const MeshLibrary::Mesh* mesh = skinned_mesh(*e, meshes);
    if (mesh == nullptr) return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    const u32 index = mesh->skinned->find_clip(clip);
    if (index == anim::k_no_clip) return mesh->path + " has no clip named \"" + clip + "\"";
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    m_commanded.insert(id);
    m_wanted.insert(id);
    a->by_command = true;
    a->matching = false; // the command's play shows, not the matcher's
    a->cut = true;
    const float from = start >= 0.0f ? start : start_of(a->skinned->clips[index], loop, speed);
    a->player.play(a->skinned->skeleton, a->skinned->clips, index, blend_seconds, loop, from);
    a->player.set_speed(speed);
    a->dirty = true;
    a->fresh = false; // between frames: the next frame's time counts
    pose(Timed::none);
    return {};
}

std::string AnimationState::blend(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                  const std::string& a_name, const std::string& b_name, float weight, bool sync) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    const MeshLibrary::Mesh* mesh = skinned_mesh(*e, meshes);
    if (mesh == nullptr) return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    const u32 ia = mesh->skinned->find_clip(a_name);
    const u32 ib = mesh->skinned->find_clip(b_name);
    if (ia == anim::k_no_clip) return mesh->path + " has no clip named \"" + a_name + "\"";
    if (ib == anim::k_no_clip) return mesh->path + " has no clip named \"" + b_name + "\"";
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    m_commanded.insert(id);
    m_wanted.insert(id);
    a->by_command = true;
    a->matching = false;
    a->cut = true;
    a->player.set_blend(a->skinned->clips, ia, ib, weight, sync);
    a->dirty = true;
    a->fresh = false;
    pose(Timed::none);
    return {};
}

std::string AnimationState::set_morphs(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                       std::span<const std::pair<std::string, std::optional<float>>> weights,
                                       bool release_all) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    const MeshLibrary::Mesh* mesh = skinned_mesh(*e, meshes);
    if (mesh == nullptr) return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    const std::vector<geometry::MorphTarget>& targets = mesh->skinned->clusters().morphs;
    // All checked before anything changes.
    // (By name: a map once many are asked of many, as a face with grafts has, up to
    // geometry::k_max_morph_targets; the first of a name, as the search finds.)
    std::unordered_map<std::string_view, u32> by_name;
    if (weights.size() > 8 && targets.size() > 64) {
        by_name.reserve(targets.size());
        for (u32 t = 0; t < targets.size(); ++t) by_name.emplace(targets[t].name, t);
    }
    std::vector<u32> index(weights.size());
    for (usize i = 0; i < weights.size(); ++i) {
        const auto& [name, weight] = weights[i];
        u32 found = static_cast<u32>(targets.size());
        if (!by_name.empty()) {
            if (const auto it = by_name.find(name); it != by_name.end()) found = it->second;
        } else {
            const auto it = std::find_if(targets.begin(), targets.end(),
                                         [&name](const geometry::MorphTarget& t) { return t.name == name; });
            found = static_cast<u32>(it - targets.begin());
        }
        if (found == targets.size()) return mesh->path + " has no morph target named \"" + name + "\"";
        if (weight && !(std::fabs(*weight) <= k_max_morph_set)) {
            return "a morph weight must be a number within +-" + std::to_string(static_cast<int>(k_max_morph_set));
        }
        index[i] = found;
    }
    // Nothing to hold on one not animating: nothing to start.
    const bool holds = std::any_of(weights.begin(), weights.end(), [](const auto& w) { return w.second.has_value(); });
    if (!holds && m_animated.find(id) == m_animated.end()) return {};
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    m_commanded.insert(id);
    m_wanted.insert(id);
    if (release_all) std::fill(a->holding.begin(), a->holding.end(), u8{0});
    for (usize i = 0; i < weights.size(); ++i) {
        a->holding[index[i]] = weights[i].second ? 1 : 0;
        a->held[index[i]] = weights[i].second.value_or(0.0f);
    }
    a->dirty = true;
    a->fresh = false;
    pose(Timed::none);
    return {};
}

bool AnimationState::set_swell(world::EntityId id, std::span<const std::pair<std::string_view, float>> swell) {
    const auto it = m_animated.find(id);
    if (it == m_animated.end() || it->second->skinned == nullptr) return false;
    Animated& a = *it->second;
    const std::vector<std::string>& names = a.skinned->skeleton.names;
    bool same = a.swell_rig == a.skinned.get() && a.swell_names.size() == swell.size();
    for (usize i = 0; same && i < swell.size(); ++i) {
        same = a.swell_names[i].data() == swell[i].first.data() && a.swell_names[i].size() == swell[i].first.size();
    }
    if (!same) {
        a.swell_rig = a.skinned.get();
        a.swell_names.clear();
        a.swell_found.clear();
        a.swell_morph_found.clear();
        const std::vector<geometry::MorphTarget>& targets = a.skinned->clusters().morphs;
        std::string morph_name;
        for (const auto& [name, factor] : swell) {
            const auto at = std::find(names.begin(), names.end(), name);
            a.swell_names.push_back(name);
            a.swell_found.push_back(at != names.end() ? static_cast<u32>(at - names.begin()) : anim::k_no_joint);
            // A joint with a swell morph (a breast) fills out by it, round, not by its scale.
            morph_name.assign(geometry::k_swell_morph_prefix).append(name);
            const auto t = std::find_if(targets.begin(), targets.end(), [&](const geometry::MorphTarget& m) { return m.name == morph_name; });
            a.swell_morph_found.push_back(at != names.end() && t != targets.end() ? static_cast<u32>(t - targets.begin())
                                              : k_no_swell_morph);
        }
    }
    m_swell_scratch.clear();
    m_swell_morph_scratch.clear();
    for (usize i = 0; i < swell.size(); ++i) {
        const float factor = swell[i].second;
        if (!std::isfinite(factor) || factor == 1.0f || a.swell_found[i] == anim::k_no_joint) continue;
        if (a.swell_morph_found[i] != k_no_swell_morph) {
            // (Weight 1: about its own radius further out all round, as a scale of 2 would.)
            m_swell_morph_scratch.emplace_back(a.swell_morph_found[i], std::clamp(factor, 0.25f, 4.0f) - 1.0f);
            continue;
        }
        m_swell_scratch.emplace_back(a.swell_found[i], std::clamp(factor, 0.25f, 4.0f));
    }
    if (m_swell_scratch == a.swell && m_swell_morph_scratch == a.swell_morphs) return true;
    a.swell.assign(m_swell_scratch.begin(), m_swell_scratch.end());
    a.swell_morphs.assign(m_swell_morph_scratch.begin(), m_swell_morph_scratch.end());
    a.dirty = true;
    return true;
}

bool AnimationState::kick_jiggle(world::EntityId id, JiggleKick kick) {
    const auto it = m_animated.find(id);
    if (it == m_animated.end() || it->second->skinned == nullptr) return false;
    if (!std::isfinite(kick.out) || !std::isfinite(kick.up)) return true;
    Animated& a = *it->second;
    a.jiggle_kick.out = std::clamp(a.jiggle_kick.out + kick.out, -4.0f, 4.0f);
    a.jiggle_kick.up = std::clamp(a.jiggle_kick.up + kick.up, -4.0f, 4.0f);
    a.changed = true;
    return true;
}

std::string AnimationState::speak(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                  std::shared_ptr<const audio::LipSync> sync, float rate, LipRig* rig) {
    if (sync == nullptr) return "no lip sync";
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    const MeshLibrary::Mesh* mesh = skinned_mesh(*e, meshes);
    if (mesh == nullptr) return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    LipRig found = LipRig::none;
    std::vector<LipShape> shapes = lip_shapes(mesh->skinned->clusters().morphs, &found);
    LipJaw jaw;
    if (shapes.empty()) {
        jaw = find_jaw(mesh->skinned->skeleton);
        if (jaw.joint != k_no_jaw) found = LipRig::jaw;
    }
    if (rig != nullptr) *rig = found;
    if (found == LipRig::none) {
        return mesh->path + " has no mouth shapes (Character Creator's V_Open, V_Wide ... or ARKit's jawOpen, mouthFunnel ...) "
                            "and no jaw joint (CC_Base_JawRoot, jaw, mixamorig:Jaw, DEF-jaw ...)";
    }
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    m_commanded.insert(id);
    m_wanted.insert(id);
    a->lips = std::move(shapes);
    a->jaw = jaw;
    a->rig = found;
    a->lips_found = true;
    a->speech = std::move(sync);
    a->speech_seconds = 0.0;
    a->speech_rate = std::isfinite(rate) && rate > 0.0f ? std::clamp(rate, 0.1f, 4.0f) : 1.0f;
    a->dirty = true;
    return {};
}

bool AnimationState::speaking(world::EntityId id) const {
    const auto it = m_animated.find(id);
    return it != m_animated.end() && it->second->speech != nullptr;
}

void AnimationState::stop_speech() {
    for (const auto& [id, a] : m_animated) {
        if (a->speech == nullptr) continue;
        a->speech.reset();
        a->dirty = true;
    }
}

std::string AnimationState::hold_pose(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    if (skinned_mesh(*e, meshes) == nullptr) {
        return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    }
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    if (a->held_pose) return {};
    a->fresh = false;
    if (!a->posed || a->dirty) pose(Timed::none); // what it shows now, to hold
    m_held.insert(id);
    m_wanted.insert(id);
    a->held_pose = true;
    a->rise_left = 0.0f;
    a->given = a->model;
    a->pose_serial = ++m_serial; // (what follows poses sees it held)
    ++m_followed;
    return {};
}

bool AnimationState::set_held_pose(world::EntityId id, std::span<const Mat4> model, const DVec3* drawn_at) {
    const auto it = m_animated.find(id);
    if (it == m_animated.end() || !it->second->held_pose || model.size() != it->second->given.size()) return false;
    Animated& a = *it->second;
    if (drawn_at != nullptr) a.drawn_at = *drawn_at;
    if (std::memcmp(a.given.data(), model.data(), model.size_bytes()) == 0) return true;
    std::copy(model.begin(), model.end(), a.given.begin());
    a.changed = true; // posed when due
    return true;
}

void AnimationState::release_pose(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                  std::span<const Mat4> from, float fade) {
    if (m_held.erase(id) == 0) return;
    const auto it = m_animated.find(id);
    if (it == m_animated.end()) return;
    it->second->held_pose = false;
    // Faded from a pose given: each joint as it lies in its parent's space.
    Animated& let = *it->second;
    let.rise_left = 0.0f;
    // (Its matcher stood still meanwhile: it is taken to move as its goal has it now, not as when it was held.)
    let.going = {let.goal.across, let.goal.along};
    const anim::Skeleton& skeleton = let.skinned->skeleton;
    if (from.size() == skeleton.size() && std::isfinite(fade) && fade > 0.0f) {
        let.rise_from.resize(from.size());
        bool sound = true;
        for (usize j = 0; j < from.size() && sound; ++j) {
            const i32 p = skeleton.parents[j];
            // (A first joint hangs from the skeleton's root, as model_matrices has it.)
            const Mat4 local = anim::affine_inverse(p >= 0 ? from[static_cast<usize>(p)] : skeleton.root) * from[j];
            const anim::JointTransform t = anim::decompose(local);
            sound = std::isfinite(t.translation.x) && std::isfinite(t.translation.y) && std::isfinite(t.translation.z) &&
                    std::isfinite(t.rotation.x) && std::isfinite(t.rotation.y) && std::isfinite(t.rotation.z) &&
                    std::isfinite(t.rotation.w) && std::isfinite(t.scale.x) && std::isfinite(t.scale.y) && std::isfinite(t.scale.z);
            let.rise_from[j] = t;
        }
        if (sound) {
            let.rise_seconds = std::min(fade, 10.0f);
            let.rise_left = let.rise_seconds;
        }
    }
    it->second->cut = true; // (its clips' pose does not follow from a ragdoll's)
    it->second->moved_seconds = 0.0;
    it->second->drawn_at.reset();
    it->second->dirty = true;
    it->second->pose_serial = ++m_serial;
    ++m_followed;
    // Nothing of its own to play: its place goes (a new scene or meshes: the next update sees to all).
    if (scene.identity() == m_scene && meshes.version() == m_meshes_version) follow(scene, meshes, id, false);
}

std::shared_ptr<const MeshLibrary::Skinned> AnimationState::skinned_of(const world::Scene& scene, const MeshLibrary& meshes,
                                                                       world::EntityId id) {
    const world::Entity* e = scene.find(id);
    const MeshLibrary::Mesh* mesh = e != nullptr ? skinned_mesh(*e, meshes) : nullptr;
    return mesh != nullptr ? mesh->skinned : nullptr;
}

std::string AnimationState::set_reach(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                      const anim::ReachJoints& joints, const anim::ReachGoal& goal) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    if (skinned_mesh(*e, meshes) == nullptr) {
        return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    }
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    const usize n = a->skinned->skeleton.size();
    const auto sound = [n](u32 j) { return j == anim::k_no_reach_joint || j < n; };
    bool fits = goal.side < 2 && joints.arm(goal.side) && sound(joints.hips);
    for (usize s = 0; s < 2 && fits; ++s) {
        fits = sound(joints.upper_arm[s]) && sound(joints.forearm[s]) && sound(joints.hand[s]) && sound(joints.index[s]) &&
               sound(joints.pinky[s]) && sound(joints.thigh[s]) && sound(joints.calf[s]) && sound(joints.foot[s]);
    }
    if (!fits) return "entity " + std::to_string(id) + " has no such arm to reach with";
    if (a->reaching && a->reach == goal) return {};
    m_reaching.insert(id);
    m_wanted.insert(id);
    a->reaching = true;
    a->reach_joints = joints;
    a->reach = goal;
    a->dirty = true; // posed by the next update
    return {};
}

void AnimationState::clear_reach(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) {
    if (m_reaching.erase(id) == 0) return;
    const auto it = m_animated.find(id);
    if (it == m_animated.end()) return;
    it->second->reaching = false;
    it->second->dirty = true;
    // Nothing of its own to play: its place goes (a new scene or meshes: the next update sees to all).
    if (scene.identity() == m_scene && meshes.version() == m_meshes_version) follow(scene, meshes, id, false);
}

std::string AnimationState::set_kick(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id,
                                     const anim::ReachJoints& joints, const anim::KickBuild& build, const anim::KickGoal& goal) {
    const world::Entity* e = scene.find(id);
    if (e == nullptr) return "no entity " + std::to_string(id);
    if (skinned_mesh(*e, meshes) == nullptr) {
        return "entity " + std::to_string(id) + " does not draw a skinned mesh (or is hidden)";
    }
    std::string error;
    Animated* a = animate_now(scene, meshes, id, error);
    if (a == nullptr) return error;
    const usize n = a->skinned->skeleton.size();
    bool fits = goal.side < 2 && build.valid() && joints.legs() && joints.hips < n;
    for (usize s = 0; s < 2 && fits; ++s) fits = joints.thigh[s] < n && joints.calf[s] < n && joints.foot[s] < n;
    if (!fits) return "entity " + std::to_string(id) + " has no legs to kick with";
    if (a->kicking && a->kick == goal) return {};
    m_kicking.insert(id);
    m_wanted.insert(id);
    a->kicking = true;
    a->kick_joints = joints;
    a->kick_build = build;
    a->kick = goal;
    a->dirty = true; // posed by the next update
    return {};
}

void AnimationState::clear_kick(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) {
    if (m_kicking.erase(id) == 0) return;
    const auto it = m_animated.find(id);
    if (it == m_animated.end()) return;
    it->second->kicking = false;
    it->second->dirty = true;
    if (scene.identity() == m_scene && meshes.version() == m_meshes_version) follow(scene, meshes, id, false);
}

void AnimationState::fill(const world::Scene& scene, const MeshLibrary& meshes) {
    if (m_wanted.size() <= m_animated.size()) return;
    u32 made = 0;
    std::vector<world::EntityId> failed;
    // Started (a copy made), counted by what went up: a mesh in parts is a copy a part.
    const auto start_one = [&](world::EntityId id) {
        std::string error;
        const Animated* started = start(scene, meshes, id, error);
        if (started == nullptr) {
            log_warning("editor", "animation: " + error);
            failed.push_back(id); // tried again when the entity changes
        }
        made += 1 + (started != nullptr ? static_cast<u32>(started->part_copies.size()) : 0u);
    };
    // (Wanted while its database was built, which then could not be: not started to be stopped again.)
    const auto wanted_now = [&](world::EntityId id) -> const world::Entity* {
        const world::Entity* e = scene.find(id);
        return e != nullptr && wants(*e, meshes) ? e : nullptr;
    };
    if (m_animated.size() >= max_animated) {
        // Full: those with something to play waiting take the places of those posed for relief
        // alone (the highest ids give theirs first), a few a frame.
        std::vector<world::EntityId>& giving = m_relief_scratch;
        giving.clear();
        for (const auto& [id, r] : m_relief) {
            const world::Entity* e = r.wanted && m_animated.contains(id) ? scene.find(id) : nullptr;
            if (e != nullptr && !plays(*e, meshes)) giving.push_back(id);
        }
        if (giving.empty()) return;
        std::sort(giving.begin(), giving.end());
        for (const world::EntityId id : m_wanted) {
            if (giving.empty() || made >= copies_per_frame) break;
            if (m_animated.contains(id) || m_refused.contains(id)) continue;
            const world::Entity* e = wanted_now(id);
            if (e == nullptr || !plays(*e, meshes)) continue;
            stop(giving.back()); // (still wanted: it stands in the file's mesh, frozen)
            giving.pop_back();
            start_one(id);
        }
    } else {
        // Those with something to play first, then those posed for relief alone; each by id.
        for (const bool playing : {true, false}) {
            for (const world::EntityId id : m_wanted) {
                if (m_animated.size() >= max_animated || made >= copies_per_frame) break;
                if (m_animated.contains(id) || m_refused.contains(id)) continue;
                const world::Entity* e = wanted_now(id);
                if (e == nullptr) {
                    if (playing) failed.push_back(id);
                    continue;
                }
                if (plays(*e, meshes) == playing) start_one(id);
            }
        }
    }
    for (const world::EntityId id : failed) {
        m_wanted.erase(id);
        m_commanded.erase(id);
    }
}

void AnimationState::advance_speech(double seconds) {
    if (!(seconds > 0.0)) return;
    for (const auto& [id, a] : m_animated) {
        if (a->speech != nullptr) { // a line said: its lips move on with its sound, paused or not
            a->speech_seconds += seconds * static_cast<double>(a->speech_rate);
            if (a->speech_seconds >= a->speech->seconds()) a->speech.reset();
            a->changed = true;
        }
    }
}

void AnimationState::advance(double seconds) {
    if (seconds <= 0.0) return;
    for (const auto& [id, a] : m_animated) {
        a->since_pose += seconds;
        a->since_model += seconds;
        a->jiggle_seconds += seconds;
        if (a->rise_left > 0.0f && !a->held_pose) { // fading from the pose it was let go with
            a->rise_left = std::max(0.0f, a->rise_left - static_cast<float>(seconds));
            a->changed = true;
        }
        if (a->fresh) continue; // started this update: from its start
        // (Its own time: one grown plays slower.)
        double own = seconds;
        if (tempo_of) {
            const float tempo = tempo_of(id);
            if (std::isfinite(tempo)) own *= static_cast<double>(std::clamp(tempo, 0.01f, 100.0f));
        }
        {
            const float speed = std::fabs(a->player.speed());
            const float played = static_cast<float>(own / seconds) * (a->matching || !std::isfinite(speed) ? 1.0f : speed);
            a->jiggle_tempo = std::isfinite(played) ? played : 1.0f;
        }
        if (a->held_pose) {
            // Its clip's time moves on underneath, but that changes nothing shown: no pose to work out.
            if (!a->matching) a->player.advance(static_cast<float>(own), a->skinned->clips);
            continue;
        }
        if (a->jiggling) a->changed = true;
        if (a->matching) {
            a->match_seconds += own; // the matcher is moved on when it is posed
            a->changed = true;
            continue;
        }
        const anim::ClipState main = a->player.main();
        const anim::ClipState other = a->player.other();
        const float weight = a->player.other_weight();
        a->player.advance(static_cast<float>(own), a->skinned->clips);
        const anim::ClipState& m = a->player.main();
        const anim::ClipState& o = a->player.other();
        if (m.clip != main.clip || m.time != main.time || o.clip != other.clip || o.time != other.time ||
            a->player.other_weight() != weight) {
            a->changed = true; // posed when due
        }
    }
}

void AnimationState::step(double seconds) {
    match();
    for (const auto& [id, a] : m_animated) a->fresh = false; // by hand: all of them
    advance(seconds);
    for (const auto& [id, a] : m_animated) a->dirty = a->dirty || a->changed; // by hand: posed now
    pose(Timed::none);
}

void AnimationState::pose(Timed timed) {
    // Asked for now (a command, a start) or posed every frame: always;
    // the rest when due, most overdue first, within the budget, and only
    // once a frame (a command's or follow_now's pose leaves them be).
    m_work.clear();
    m_due.clear();
    for (const auto& [id, a] : m_animated) {
        if (a->dirty || (a->changed && a->interval <= 0.0)) {
            // (Asked for now: its next due time from its own phase.)
            a->since_pose = a->dirty ? phase_of(id) * a->interval : 0.0;
            m_work.push_back(a.get());
        } else if (timed != Timed::none && a->changed &&
                   (timed == Timed::still || a->since_pose >= a->interval)) {
            // (Time stood still this frame (paused, a menu): what moved
            // since its last pose catches up now, budget allowing.)
            m_due.push_back(a.get());
        }
    }
    if (timed == Timed::none) {
        m_due.clear();
    } else {
        // At least a quarter of the budget always goes to them, however many
        // are posed every frame: none waits forever.
        const usize floor = std::max<usize>(poses_per_frame / 4, 1);
        const usize budget = std::max(poses_per_frame > m_work.size() ? poses_per_frame - m_work.size() : 0, floor);
        m_overdue = 0;
        if (m_due.size() > budget) {
            const auto later_first = [](const Animated* x, const Animated* y) {
                return x->since_pose / x->interval > y->since_pose / y->interval;
            };
            std::nth_element(m_due.begin(), m_due.begin() + static_cast<std::ptrdiff_t>(budget), m_due.end(),
                             later_first);
            m_overdue = static_cast<u32>(m_due.size() - budget);
            m_due.resize(budget);
        }
        for (Animated* a : m_due) {
            // Keeps its phase; one held back past a whole interval goes
            // back to its own (else all the held back line up).
            a->since_pose -= a->interval;
            if (!(a->since_pose >= 0.0 && a->since_pose < a->interval)) {
                a->since_pose = phase_of(a->id) * a->interval;
            }
        }
    }
    m_work.insert(m_work.end(), m_due.begin(), m_due.end());
    if (timed != Timed::none) m_posed_last = static_cast<u32>(m_work.size());
    if (!m_work.empty()) {
        m_jobs.parallel_for(m_work.size(), 4, [this](usize begin, usize end) {
            for (usize i = begin; i < end; ++i) {
                Animated& a = *m_work[i];
                const MeshLibrary::Skinned& s = *a.skinned;
                // The pose it had kept beside the new one (when time has moved: one worked out
                // again at the same moment stands for the same pose).
                if (!a.held_pose && a.since_model > 0.0 && a.before.size() == a.model.size()) {
                    std::swap(a.model, a.before);
                    a.moved_seconds = a.posed && !a.cut ? a.since_model : 0.0;
                    a.since_model = 0.0;
                    a.cut = false;
                }
                if (a.held_pose) {
                    a.model = a.given; // (as many as its joints: nothing allocated)
                } else if (a.matching) {
                    // Moved on by the time since it was last posed. The way ahead is its goal's:
                    // whoever moves the entity moves it so already (a walker's body does not wait
                    // for its clip), and the clips are to catch up with it, not it with them.
                    const anim::MotionDatabase& db = a.motion->db;
                    // The velocity it eases on from follows the goal with a half-life of
                    // k_goal_half_seconds (by the time posed, so at any frame rate and pose
                    // interval alike): a goal that jitters, as one jostled in a crowd's does,
                    // does not flap between clips, and one that stops at once still plays a
                    // stop clip, as if slowing.
                    const float moved = static_cast<float>(std::min(a.match_seconds, 1.0));
                    const float k = 1.0f - std::exp(-0.69314718f * moved / k_goal_half_seconds);
                    const std::array<float, 2> wanted{std::isfinite(a.goal.across) ? a.goal.across : 0.0f,
                                                      std::isfinite(a.goal.along) ? a.goal.along : 0.0f};
                    for (usize way = 0; way < 2; ++way) {
                        a.going[way] = std::isfinite(a.going[way]) ? a.going[way] + (wanted[way] - a.going[way]) * k : wanted[way];
                    }
                    const anim::MotionAhead ahead = anim::motion_ahead(db.settings, a.going, wanted, a.goal.turn);
                    a.matcher.update(db, s.skeleton, s.clips, ahead, moved);
                    a.match_seconds = 0.0;
                    a.matcher.evaluate(db, s.skeleton, s.clips, a.local);
                } else {
                    a.player.evaluate(s.skeleton, s.clips, a.scratch, a.local);
                }
                if (!a.held_pose && a.rise_left > 0.0f && a.rise_from.size() == a.local.size()) {
                    const float t = 1.0f - a.rise_left / a.rise_seconds;
                    anim::blend(a.rise_from, a.local, t * t * (3.0f - 2.0f * t), a.local); // eased at both ends
                }
                for (const auto& [joint, factor] : a.swell) {
                    if (!a.held_pose && joint < a.local.size()) a.local[joint].scale = a.local[joint].scale * factor;
                }
                // A line said by a face with no mouth shapes: its jaw turned open over the clip's
                // pose, before the model matrices (its teeth and tongue go with it, and a reach
                // works from it; the soft parts' jiggle, after, never hangs from a jaw).
                if (!a.held_pose && a.speech != nullptr && a.rig == LipRig::jaw) {
                    open_jaw(a.jaw, jaw_openness(audio::sample_visemes(*a.speech, a.speech_seconds)), a.local);
                }
                // The mouth shapes (and the rest) set before the bones: a Character Creator jaw turns by them.
                if (!a.morphs.empty()) {
                    a.player.evaluate_morphs(s.clips, a.scratch, a.morphs);
                    // Within what the renderer takes (a file's weight or a
                    // cubic key's overshoot past it would lose the whole pose).
                    for (usize t = 0; t < a.morphs.size(); ++t) {
                        if (a.holding[t] != 0) a.morphs[t] = a.held[t];
                        else if (a.shaped[t] != 0) a.morphs[t] = a.shape[t];
                        a.morphs[t] = !std::isnan(a.morphs[t]) ? std::clamp(a.morphs[t], -render::k_max_morph_weight,
                                                                               render::k_max_morph_weight)
                                                                 : 0.0f;
                    }
                    // Swelled by a growth pulse (set_swell): its swell morphs over the clip's (not those held).
                    if (!a.held_pose) {
                        for (const auto& [t, w] : a.swell_morphs) {
                            if (t < a.morphs.size() && a.holding[t] == 0) {
                                a.morphs[t] = std::clamp(a.morphs[t] + w, -render::k_max_morph_weight, render::k_max_morph_weight);
                            }
                        }
                    }
                    if (a.speech != nullptr) apply_lips(a.lips, audio::sample_visemes(*a.speech, a.speech_seconds), a.morphs);
                }
                // A Character Creator face's mouth shapes open its lips; its jaw joint opens the
                // jaw itself (teeth, tongue and chin): turned by how far they are set.
                if (!a.cc_jaw_found) {
                    a.cc_jaw_found = true;
                    a.cc_jaw = find_jaw(s.skeleton);
                    a.cc_jaw_morphs = cc_jaw_morphs(s.clusters().morphs, s.skeleton, a.cc_jaw);
                }
                if (!a.held_pose && !a.cc_jaw_morphs.empty()) {
                    float open = 0.0f;
                    for (const auto& [t, share] : a.cc_jaw_morphs) {
                        if (t < a.morphs.size() && a.morphs[t] > 0.0f) open += a.morphs[t] * share;
                    }
                    open_jaw(a.cc_jaw, std::isfinite(open) ? std::clamp(open, 0.0f, 1.0f) : 0.0f, a.local, k_cc_jaw_open_degrees);
                }
                // Swelling (a growth pulse): the pose without it too, for the soft parts' springs to
                // follow (the swell is no motion to them; jiggle.h). (Copied before a reach bends
                // `local`: bent again, the hips would lean twice.)
                a.unswelled.clear();
                const bool unswell = !a.held_pose && !a.swell.empty() && a.interval <= k_jiggle_most_interval;
                if (unswell) {
                    a.unswelled_local = a.local;
                    for (const auto& [joint, factor] : a.swell) {
                        if (joint < a.unswelled_local.size()) a.unswelled_local[joint].scale = a.unswelled_local[joint].scale * (1.0f / factor);
                    }
                }
                if (!a.held_pose) {
                    if (a.reaching) {
                        anim::apply_reach(s.skeleton, a.reach_joints, a.reach, a.local, a.model);
                    } else {
                        anim::model_matrices(s.skeleton, a.local, a.model);
                    }
                    if (a.kicking) anim::apply_kick(s.skeleton, a.kick_joints, a.kick_build, a.kick, a.local, a.model);
                }
                if (unswell) {
                    a.unswelled.resize(a.model.size());
                    if (a.reaching) {
                        anim::apply_reach(s.skeleton, a.reach_joints, a.reach, a.unswelled_local, a.unswelled);
                    } else {
                        anim::model_matrices(s.skeleton, a.unswelled_local, a.unswelled);
                    }
                    if (a.kicking) anim::apply_kick(s.skeleton, a.kick_joints, a.kick_build, a.kick, a.unswelled_local, a.unswelled);
                }
                // Jiggle (jiggle.h) only for one posed often (near: not small on screen) and its own pose;
                // held (a ragdoll) or far, its springs start again at rest.
                const bool jiggles = !a.held_pose && a.interval <= k_jiggle_most_interval;
                const JiggleSettings springs = jiggle_of(jiggle_settings, a.character);
                if (!jiggles) {
                    a.jiggle.clear();
                    a.soft.clear();
                }
                if (jiggles) {
                    // The soft parts spring after the body: its breasts, and any joint named for one.
                    if (!a.jiggles_found) {
                        a.jiggles_found = true;
                        std::vector<Mat4> rest(s.skeleton.size());
                        anim::model_matrices(s.skeleton, s.skeleton.rest, rest);
                        a.jiggles = jiggle_joints(s.skeleton, rest);
                    }
                    if (!a.jiggles.empty()) {
                        jiggle_step(springs, a.jiggles, a.jiggle, a.at, a.model, a.jiggle_seconds, a.jiggle_kick,
                                    a.jiggle_tempo, a.unswelled);
                    }
                }
                const double sprung = a.jiggle_seconds; // (the soft parts' morphs spring by it too, below)
                a.jiggle_seconds = 0.0;
                const JiggleKick kick = jiggles ? a.jiggle_kick : JiggleKick{}; // (taken: theirs too)
                a.jiggle_kick = {};
                // Posed again while a spring is out, until it comes to rest (a clip that ended, a body moved).
                a.jiggling = jiggle_out(a.jiggle) || jiggle_out(a.soft);
                anim::skin_matrices(s.skeleton, a.model, a.skin);
                const anim::Bounds b = anim::pose_bounds(a.model, a.skin, s.joint_radius);
                a.bounds = {b.center, b.radius};
                if (!a.morphs.empty()) {
                    // Its soft parts without bones spring by their morphs (jiggle.h), over the clip's.
                    if (jiggles && !s.soft_parts.empty()) {
                        jiggle_soft_parts(springs, s.skeleton, s.soft_parts, a.soft, a.at, a.model, a.morphs, a.holding, sprung,
                                          kick, a.jiggle_tempo, a.unswelled);
                    }
                    if (jiggles && jiggle_out(a.soft)) a.jiggling = true; // (kicked or swinging now: posed again)
                }
            }
        });
        for (Animated* a : m_work) {
            a->dirty = false;
            a->changed = false;
            const bool same = a->posed && a->sent.size() == a->skin.size() &&
                              std::memcmp(a->sent.data(), a->skin.data(), a->skin.size() * sizeof(Mat4)) == 0 &&
                              a->sent_bounds.center == a->bounds.center &&
                              a->sent_bounds.radius == a->bounds.radius && a->sent_morphs == a->morphs;
            a->posed = true;
            if (same) continue; // a clip that moves nothing (or time that moved within one key)
            if (m_renderer != nullptr && !m_renderer->set_pose(a->copy, a->skin, a->bounds, a->morphs)) {
                continue; // a pose the renderer refuses (not finite): the last one stays
            }
            // (What it took for the first part it takes for the rest: the same joints and targets.)
            for (const render::MeshId part : a->part_copies) m_renderer->set_pose(part, a->skin, a->bounds, a->morphs);
            a->sent = a->skin;
            a->sent_bounds = a->bounds;
            a->sent_morphs = a->morphs;
            ++a->poses;
            ++m_poses;
            a->pose_serial = ++m_serial;
        }
    }
    // Copies loaded and posed are drawn instead of the file's mesh.
    if (m_renderer != nullptr) {
        for (const auto& [id, a] : m_animated) {
            if (!a->drawn && a->posed && m_renderer->mesh_ready(a->copy) &&
                std::all_of(a->part_copies.begin(), a->part_copies.end(),
                            [this](render::MeshId part) { return m_renderer->mesh_ready(part); })) {
                a->drawn = true;
                a->pose_serial = ++m_serial; // drawn posed from now: what is hit
                m_copies[id] = a->copy;
                if (!a->part_copies.empty()) m_part_copies[id] = a->part_copies;
                m_redraw.push_back(id);
            }
        }
    }
}

void AnimationState::update(const world::Scene& scene, const MeshLibrary& meshes,
                            const world::SceneChanges& changed, double seconds) {
    run(scene, meshes, changed, seconds, true);
}

void AnimationState::run(const world::Scene& scene, const MeshLibrary& meshes, const world::SceneChanges& changed,
                         double seconds, bool by_frame) {
    if (scene.identity() != m_scene) {
        // A new scene: what commands played goes with the old one.
        m_scene = scene.identity();
        m_meshes_version = meshes.version();
        m_commanded.clear();
        m_held.clear();
        m_reaching.clear();
        m_kicking.clear();
        std::vector<world::EntityId> ids;
        for (const auto& [id, a] : m_animated) ids.push_back(id);
        for (const world::EntityId id : ids) stop(id);
        m_wanted.clear();
        m_relief.clear();
        m_motions.clear(); // (those kept for what they could not do)
        m_refused.clear();
        m_skinned.clear();
        follow_all(scene, meshes);
    } else if (changed.all || meshes.version() != m_meshes_version) {
        m_meshes_version = meshes.version();
        // What was kept for a file since imported again (or dropped) goes: it holds the old file.
        std::erase_if(m_motions, [](const auto& held) { return held.second->users == 0; });
        follow_all(scene, meshes);
    } else {
        for (const world::EntityId id : changed.ids) follow(scene, meshes, id, true);
    }
    if (by_frame) follow_relief(scene, meshes); // (as the view and skin_relief have it this frame)
    fill(scene, meshes);
    match();
    if (by_frame) {
        // This frame's goals; one with none stands.
        for (const auto& [id, a] : m_animated) {
            if (!a->goal_set) a->goal = {};
            a->goal_set = false;
        }
    }
    const bool moves = !m_paused && seconds > 0.0;
    advance_speech(seconds); // (the voice plays on while animation is paused)
    if (moves) advance(seconds);
    if (by_frame) lod(scene); // (screen sizes: once a frame)
    pose(by_frame ? (moves ? Timed::frame : Timed::still) : Timed::none);
    for (const auto& [id, a] : m_animated) a->fresh = false;
}

std::string AnimationState::refused(world::EntityId id) const {
    const auto it = m_refused.find(id);
    return it == m_refused.end() ? std::string() : it->second.error;
}

const AnimationState::Animated* AnimationState::find(world::EntityId id) const {
    const auto it = m_animated.find(id);
    return it == m_animated.end() ? nullptr : it->second.get();
}

std::vector<world::EntityId> AnimationState::take_redraw() {
    std::vector<world::EntityId> out = std::move(m_redraw);
    m_redraw.clear();
    return out;
}

usize AnimationState::frozen() const { return m_wanted.size() - m_animated.size() - waiting(); }

usize AnimationState::waiting() const {
    const usize rest = m_wanted.size() - m_animated.size();
    return std::min(rest, max_animated > m_animated.size() ? max_animated - m_animated.size() : 0);
}

} // namespace giant::editor
