#include "cutscene_state.h"

#include "editor_commands.h"
#include "live_snapshot.h"
#include "mesh_library.h"

#include "giant/ai/commands.h"
#include "giant/core/log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace giant::editor {

namespace {

// The middle of a skinned character's box (its mesh's own space), placed by `at`; none: not one.
std::optional<DVec3> body_middle(const world::Entity& e, const world::Transform& at, const MeshLibrary* meshes) {
    if (meshes == nullptr || e.shape != world::Shape::mesh || e.mesh.empty()) return std::nullopt;
    const MeshLibrary::Mesh* m = meshes->find_normalized(e.mesh);
    if (m == nullptr || m->skinned == nullptr || !(m->box_min.x <= m->box_max.x)) return std::nullopt;
    const Vec3 middle = (m->box_min + m->box_max) * 0.5f;
    const Vec3 scaled{middle.x * at.scale.x, middle.y * at.scale.y, middle.z * at.scale.z};
    return to_world(rotate(at.rotation, scaled), at.position);
}

// The first event at or after `t`.
template <typename Event>
usize first_at(const std::vector<Event>& events, double t) {
    return static_cast<usize>(std::lower_bound(events.begin(), events.end(), t,
                                               [](const Event& e, double v) { return e.t < v; }) -
                              events.begin());
}

// The first event after `t`.
template <typename Event>
usize first_after(const std::vector<Event>& events, double t) {
    return static_cast<usize>(std::upper_bound(events.begin(), events.end(), t,
                                               [](double v, const Event& e) { return v < e.t; }) -
                              events.begin());
}

} // namespace

std::optional<DVec3> CutsceneLookTargets::look_target(u64 entity, double t, bool centre) const {
    const world::Entity* e = m_scene.find(entity);
    if (e == nullptr) return std::nullopt; // (a tracked entity not in the scene has no pose: missing, as its track)
    world::Transform at = e->transform;
    DrawnPoseMaps drawn = m_drawn;
    const world::EntityTrack* track = nullptr;
    if (m_tracks != nullptr) {
        drawn.cutscene = nullptr;
        for (const world::EntityTrack& o : m_tracks->tracks) {
            if (o.entity == entity && !o.keys.empty()) track = &o;
        }
    }
    if (track != nullptr) {
        // (Grown first, as the renderer has it; else its track at `t`.)
        DrawnPoseMaps grown_only;
        grown_only.grown = m_drawn.grown;
        if (const world::Transform* grown = drawn_pose(grown_only, entity)) {
            at = *grown;
        } else {
            world::TrackPose p{at.position, at.rotation, at.scale};
            world::sample_track(*track, t, p);
            at = {p.position, p.rotation, p.scale};
        }
    } else if (const world::Transform* p = drawn_pose(drawn, entity)) {
        at = *p;
    }
    if (centre) {
        if (const std::optional<DVec3> middle = body_middle(*e, at, m_meshes)) return middle;
    }
    return at.position;
}

CutsceneState::CutsceneState() {
    m_fired.reserve(k_max_fired);
    m_moved.reserve(k_max_noted);
    m_redraw.reserve(k_max_noted);
    m_poses.reserve(world::k_max_cutscene_tracks);
}

std::string CutsceneState::play(const world::Scene& scene, std::string_view name, double from, float speed,
                                bool lock_player, bool skippable) {
    const auto it = std::find_if(scene.cutscenes.begin(), scene.cutscenes.end(),
                                 [&](const world::Cutscene& c) { return c.name == name; });
    if (it == scene.cutscenes.end()) return "no cutscene named \"" + std::string(name) + "\" (get_cutscenes lists them)";
    if (!std::isfinite(from) || from < 0.0 || from > it->seconds) {
        return "from must be from 0 to its seconds (" + std::to_string(it->seconds) + ")";
    }
    if (!std::isfinite(speed) || speed < 0.0f || speed > k_max_speed) return "speed must be from 0 to 16";
    // The same one again (a scrub): its copy is current (refresh follows every edit), its entities stay posed.
    const bool again = m_playing && m_scene == scene.identity() && m_cutscene.name == name;
    if (!again) let_go();
    // (The one before's events still waiting name places in its copy: dropped, and counted as this one's.)
    const u64 left = m_fired.size();
    m_fired.clear();
    if (!again) m_cutscene = *it;
    m_scene = scene.identity();
    ++m_serial;
    m_camera_given_up = false;
    m_playing = true;
    m_held = false;
    m_lock_player = lock_player;
    m_skippable = skippable;
    m_speed = speed;
    m_passes = 0;
    m_frozen = false;
    m_clips_fired = m_sounds_fired = m_failed = 0;
    m_dropped = left;
    m_last_error.clear();
    seek(from);
    pose(scene);
    return {};
}

void CutsceneState::refresh(const world::Cutscene& cutscene) {
    if (!m_playing || cutscene.name != m_cutscene.name) return;
    // (Events put by name places in the old copy: dropped, counted.)
    drop_fired();
    const double time = std::min(m_time, cutscene.seconds);
    m_cutscene = cutscene;
    seek(time);
    if (m_time >= m_cutscene.seconds) {
        // At its end: those there were passed (as the end was reached, or held at) and do not fire again.
        m_next_clip = first_after(m_cutscene.clips, m_time);
        m_next_sound = first_after(m_cutscene.sounds, m_time);
        if (m_cutscene.end == world::CutsceneEnd::hold) m_held = true;
    }
    // Tracks gone from it: their entities let go (those left are posed again on the next update).
    for (auto it = m_poses.begin(); it != m_poses.end();) {
        const bool kept = std::any_of(m_cutscene.tracks.begin(), m_cutscene.tracks.end(),
                                      [&](const world::EntityTrack& t) { return t.entity == it->first; });
        if (kept) {
            ++it;
        } else {
            note(m_redraw, it->first);
            it = m_poses.erase(it);
        }
    }
}

void CutsceneState::give_up_camera() {
    if (!camera_yields()) return;
    m_camera_given_up = true;
    // (Where the person flies it is theirs: nothing handed back for the position and look.)
    m_saved_position.reset();
    m_saved_look.reset();
}

void CutsceneState::stop() {
    m_playing = false;
    m_held = false;
    let_go();
}

void CutsceneState::cancel() {
    drop_fired();
    stop();
}

void CutsceneState::drop_fired() {
    m_dropped += m_fired.size();
    m_fired.clear();
}

void CutsceneState::seek(double seconds) {
    m_time = std::clamp(seconds, 0.0, m_cutscene.seconds);
    m_shown = m_time;
    m_held = false;
    m_next_clip = first_at(m_cutscene.clips, m_time);
    m_next_sound = first_at(m_cutscene.sounds, m_time);
}

void CutsceneState::follow(const world::Scene& scene) {
    if (scene.identity() == m_scene || (!m_playing && m_fired.empty())) return;
    cancel();
}

void CutsceneState::update(const world::Scene& scene, double frame_seconds) {
    if (!m_playing) return;
    double s = frame_seconds * static_cast<double>(m_speed);
    if (!std::isfinite(s)) s = 0.0;
    // A loop whose frames step over half of it or more: the moment a frame ends at is a point
    // of the loop picked by the frame's length (to the microsecond, wavering), so its view and
    // entities would be thrown about their whole path every frame (the voxel world following the
    // camera, the entities' cells redrawn), a strobe costing a frame many times a cutscene's. They
    // stay where they were shown (m_shown kept); time, passes and events go on. Entered from half
    // a loop a frame, left below 0.4 of it, so frames wavering about half do not flip it each frame.
    const double length = m_cutscene.seconds;
    if (m_cutscene.end != world::CutsceneEnd::loop || !(length > 0.0) || s <= 0.0) {
        m_frozen = false;
    } else {
        m_frozen = m_frozen ? s >= k_unfreeze_share * length : s >= k_freeze_share * length;
    }
    move_on(scene, s, m_frozen);
}

void CutsceneState::advance(const world::Scene& scene, double seconds) {
    move_on(scene, seconds, false); // (exactly the time: frames exported one by one, step_cutscene)
}

void CutsceneState::move_on(const world::Scene& scene, double seconds, bool keep_shown) {
    if (!m_playing) return;
    if (scene.identity() != m_scene) {
        cancel();
        return;
    }
    const double shown = m_shown;
    if (seconds > 0.0 && std::isfinite(seconds) && !m_held) step(seconds);
    if (keep_shown) m_shown = shown;
    if (m_playing) pose(scene);
}

void CutsceneState::step(double seconds) {
    const double length = m_cutscene.seconds;
    const double start = m_time;
    const double to = start + seconds;
    if (to < length) {
        fire_until(to, false);
        m_time = m_shown = to;
        return;
    }
    fire_until(length, true); // (an event at its very end too)
    switch (m_cutscene.end) {
    case world::CutsceneEnd::stop:
        m_time = m_shown = length;
        stop();
        return;
    case world::CutsceneEnd::hold:
        m_time = m_shown = length;
        m_held = true;
        return;
    case world::CutsceneEnd::loop: {
        // Round again. Whole passes a step went over fire nothing; the pass
        // it ends in fires up to its time, but not from where the step
        // started on (fired already in the pass before): so each event
        // fires once a step at most, whatever its size.
        double rest = to - length;
        ++m_passes;
        if (rest >= length) {
            const double whole = std::floor(rest / length);
            m_passes += static_cast<u32>(std::min(whole, 1e9));
            rest -= whole * length;
        }
        rest = std::clamp(rest, 0.0, length);
        m_next_clip = 0;
        m_next_sound = 0;
        fire_until(std::min(rest, start), false);
        // (What lies from the step's start to its end was fired before: passed.)
        m_next_clip = std::max(m_next_clip, first_at(m_cutscene.clips, rest));
        m_next_sound = std::max(m_next_sound, first_at(m_cutscene.sounds, rest));
        m_time = m_shown = rest; // (update keeps what was shown for frames over half a loop)
        return;
    }
    }
}

void CutsceneState::fire_until(double to, bool inclusive) {
    const auto due = [&](double t) { return t < to || (inclusive && t <= to); };
    const std::vector<world::ClipEvent>& clips = m_cutscene.clips;
    const std::vector<world::SoundEvent>& sounds = m_cutscene.sounds;
    // In time order across both (a clip first at one time).
    for (;;) {
        const bool clip = m_next_clip < clips.size() && due(clips[m_next_clip].t);
        const bool sound = m_next_sound < sounds.size() && due(sounds[m_next_sound].t);
        if (!clip && !sound) return;
        Fired f;
        if (clip && (!sound || clips[m_next_clip].t <= sounds[m_next_sound].t)) {
            f = {Fired::Kind::clip, static_cast<u32>(m_next_clip++)};
            ++m_clips_fired;
        } else {
            f = {Fired::Kind::sound, static_cast<u32>(m_next_sound++)};
            ++m_sounds_fired;
        }
        if (m_fired.size() < k_max_fired) {
            m_fired.push_back(f);
        } else {
            ++m_dropped;
        }
    }
}

void CutsceneState::pose(const world::Scene& scene) {
    m_posed = 0;
    m_missing = 0;
    for (const world::EntityTrack& track : m_cutscene.tracks) {
        const world::Entity* e = scene.find(track.entity);
        if (e == nullptr) {
            ++m_missing;
            if (m_poses.erase(track.entity) > 0) note(m_redraw, track.entity);
            continue;
        }
        world::TrackPose p{e->transform.position, e->transform.rotation, e->transform.scale};
        world::sample_track(track, m_shown, p);
        const world::Transform t{p.position, p.rotation, p.scale};
        auto [at, made] = m_poses.try_emplace(track.entity, t);
        if (made) {
            note(m_redraw, track.entity);
        } else if (!(at->second == t)) {
            at->second = t;
            note(m_moved, track.entity);
        }
        ++m_posed;
    }
    // The camera after its tracks: a key looking at a tracked entity faces where it is drawn now.
    aim(scene);
}

CutsceneLookTargets CutsceneState::look_targets(const world::Scene& scene) const {
    DrawnPoseMaps drawn = drawn_poses;
    drawn.cutscene = &m_poses;
    return CutsceneLookTargets(scene, drawn, meshes);
}

void CutsceneState::aim(const world::Scene& scene) {
    m_look_missing = false;
    if (!m_playing || m_cutscene.camera.empty()) return;
    const CutsceneLookTargets targets = look_targets(scene);
    m_camera = world::sample_camera(m_cutscene, m_shown, &targets, &m_look_missing);
}

void CutsceneState::let_go() {
    for (const auto& [id, t] : m_poses) note(m_redraw, id);
    m_poses.clear();
}

void CutsceneState::note(std::vector<world::EntityId>& list, world::EntityId id) {
    // Each once (a short list: a linear search). Past what was made for it
    // (more cutscenes played between two frames than it holds), every cell
    // is drawn again rather than one left where it was.
    if (m_redraw_all || std::find(list.begin(), list.end(), id) != list.end()) return;
    if (list.size() < k_max_noted) {
        list.push_back(id);
    } else {
        m_redraw_all = true;
    }
}

void CutsceneState::apply_camera(EditorCamera& camera) {
    // Each part taken on its first frame, or again when someone else set it
    // since (play's eyes rewrite position and look each frame, set_camera):
    // theirs is the one handed back.
    const auto take = [](auto& saved, const auto& written, const auto& now) {
        if (!saved || !(now == written)) saved = now;
    };
    const auto give_back = [](auto& saved, const auto& written, auto& now) {
        if (saved && now == written) now = *saved;
        saved.reset();
    };
    // The field of view while it keys one (handed back once its keys have none: an edit took it away).
    const auto drive_fov = [&](bool keyed) {
        if (keyed && m_camera.fov_degrees > 0.0f) {
            take(m_saved_fov, m_written_fov, camera.vertical_fov_degrees);
            camera.vertical_fov_degrees = m_camera.fov_degrees;
            m_written_fov = camera.vertical_fov_degrees;
        } else {
            give_back(m_saved_fov, m_written_fov, camera.vertical_fov_degrees);
        }
    };
    Look look{camera.yaw_degrees, camera.pitch_degrees};
    if (m_playing && m_camera_given_up) {
        drive_fov(!m_cutscene.camera.empty()); // (given up: the person flies it; where it is and looks are theirs)
        return;
    }
    if (drives_camera()) {
        take(m_saved_position, m_written_position, camera.position);
        take(m_saved_look, m_written_look, look);
        camera.position = m_camera.position;
        camera.yaw_degrees = m_camera.yaw_degrees;
        camera.pitch_degrees = m_camera.pitch_degrees;
        m_written_position = camera.position;
        m_written_look = {camera.yaw_degrees, camera.pitch_degrees};
        drive_fov(true);
        return;
    }
    // Handed back, each part unless someone set it since.
    give_back(m_saved_position, m_written_position, camera.position);
    if (m_saved_look) {
        give_back(m_saved_look, m_written_look, look);
        camera.yaw_degrees = look.yaw;
        camera.pitch_degrees = look.pitch;
    }
    give_back(m_saved_fov, m_written_fov, camera.vertical_fov_degrees);
}

u32 CutsceneState::run_fired(ai::CommandRegistry& commands) {
    if (m_fired.empty()) return 0;
    u32 ran = 0;
    ai::ExecuteOptions options;
    options.record_history = false;
    const usize count = std::min(m_fired.size(), k_events_per_frame);
    for (usize i = 0; i < count && i < m_fired.size(); ++i) {
        const Fired f = m_fired[i];
        const char* command = nullptr;
        ai::Json args;
        double t = 0.0;
        if (f.kind == Fired::Kind::clip) {
            if (f.index >= m_cutscene.clips.size()) continue;
            const world::ClipEvent& e = m_cutscene.clips[f.index];
            command = "play_animation";
            args = {{"id", e.entity}, {"clip", e.clip}, {"blend_seconds", e.blend_seconds}, {"loop", e.loop}, {"speed", e.speed}};
            t = e.t;
        } else {
            if (f.index >= m_cutscene.sounds.size()) continue;
            const world::SoundEvent& e = m_cutscene.sounds[f.index];
            if (e.entity != 0) {
                command = "speak";
                args = {{"id", e.entity}, {"sound", e.sound}, {"loudness", e.loudness}};
            } else {
                command = "play_sound";
                args = {{"at", {e.at.x, e.at.y, e.at.z}}, {"sound", e.sound}, {"loudness", e.loudness}};
            }
            if (e.rate > 0.0f) args["rate"] = e.rate;
            t = e.t;
        }
        const ai::CommandResult result = commands.execute(command, args, options);
        ++ran;
        if (!result.ok) {
            ++m_failed;
            char at[32];
            std::snprintf(at, sizeof(at), "%.3f", t);
            m_last_error = std::string(command) + " at " + at + " s: " + result.error;
            log_warning("editor", "cutscene " + m_cutscene.name + ": " + m_last_error);
        }
    }
    // (The rest wait for the next frame, in order: moved down within what was made.)
    m_fired.erase(m_fired.begin(), m_fired.begin() + static_cast<std::ptrdiff_t>(std::min(count, m_fired.size())));
    return ran;
}

void CutsceneState::report_live(LiveReport& report) const {
    report.container("cutscene poses", m_poses);
    report.container("cutscene events waiting", m_fired);
    report.container("cutscene entities moved", m_moved);
    report.container("cutscene entities redrawn", m_redraw);
    report.add_by_design("cutscene keys playing", world::cutscene_keys(m_cutscene)); // (the copy playing, or last played)
}

} // namespace giant::editor
