#include "cutscene_state.h"

#include "editor_commands.h"

#include "giant/ai/commands.h"
#include "giant/core/log.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

// The first event at or after `t`.
template <typename Event>
usize first_at(const std::vector<Event>& events, double t) {
    return static_cast<usize>(std::lower_bound(events.begin(), events.end(), t,
                                               [](const Event& e, double v) { return e.t < v; }) -
                              events.begin());
}

} // namespace

CutsceneState::CutsceneState() {
    m_fired.reserve(k_max_fired);
    m_moved.reserve(2 * world::k_max_cutscene_tracks);
    m_redraw.reserve(2 * world::k_max_cutscene_tracks);
    m_poses.reserve(world::k_max_cutscene_tracks);
}

std::string CutsceneState::play(const world::Scene& scene, std::string_view name, double from, float speed) {
    const auto it = std::find_if(scene.cutscenes.begin(), scene.cutscenes.end(),
                                 [&](const world::Cutscene& c) { return c.name == name; });
    if (it == scene.cutscenes.end()) return "no cutscene named \"" + std::string(name) + "\" (get_cutscenes lists them)";
    if (!std::isfinite(from) || from < 0.0 || from > it->seconds) {
        return "from must be from 0 to its seconds (" + std::to_string(it->seconds) + ")";
    }
    if (!std::isfinite(speed) || speed < 0.0f || speed > k_max_speed) return "speed must be from 0 to 16";
    let_go();
    m_cutscene = *it;
    m_scene = scene.identity();
    m_playing = true;
    m_held = false;
    m_speed = speed;
    m_passes = 0;
    m_fired.clear();
    m_clips_fired = m_sounds_fired = m_dropped = m_failed = 0;
    m_last_error.clear();
    seek(from);
    pose(scene);
    return {};
}

void CutsceneState::refresh(const world::Cutscene& cutscene) {
    if (!m_playing || cutscene.name != m_cutscene.name) return;
    // (Events put by name places in the old copy: dropped, counted.)
    m_dropped += m_fired.size();
    m_fired.clear();
    const double time = std::min(m_time, cutscene.seconds);
    m_cutscene = cutscene;
    seek(time);
    if (m_cutscene.end == world::CutsceneEnd::hold && m_time >= m_cutscene.seconds) m_held = true;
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

void CutsceneState::stop() {
    m_playing = false;
    m_held = false;
    let_go();
}

void CutsceneState::seek(double seconds) {
    m_time = std::clamp(seconds, 0.0, m_cutscene.seconds);
    m_held = false;
    m_next_clip = first_at(m_cutscene.clips, m_time);
    m_next_sound = first_at(m_cutscene.sounds, m_time);
}

void CutsceneState::update(const world::Scene& scene, double frame_seconds) {
    if (!m_playing) return;
    const double s = frame_seconds * static_cast<double>(m_speed);
    advance(scene, std::isfinite(s) ? s : 0.0);
}

void CutsceneState::advance(const world::Scene& scene, double seconds) {
    if (!m_playing) return;
    if (scene.identity() != m_scene) {
        stop();
        return;
    }
    if (seconds > 0.0 && std::isfinite(seconds) && !m_held) step(seconds);
    if (m_playing) pose(scene);
}

void CutsceneState::step(double seconds) {
    const double length = m_cutscene.seconds;
    const double to = m_time + seconds;
    if (to < length) {
        fire_until(to, false);
        m_time = to;
        return;
    }
    fire_until(length, true); // (an event at its very end too)
    switch (m_cutscene.end) {
    case world::CutsceneEnd::stop:
        m_time = length;
        stop();
        return;
    case world::CutsceneEnd::hold:
        m_time = length;
        m_held = true;
        return;
    case world::CutsceneEnd::loop: {
        // Round again. Whole passes a step went over fire nothing (each
        // event fires once a step at most); the pass it ends in, up to its time.
        double rest = to - length;
        ++m_passes;
        if (rest >= length) {
            const double whole = std::floor(rest / length);
            m_passes += static_cast<u32>(std::min(whole, 1e9));
            rest -= whole * length;
        }
        m_next_clip = 0;
        m_next_sound = 0;
        rest = std::clamp(rest, 0.0, length);
        fire_until(rest, false);
        m_time = rest;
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
    if (!m_cutscene.camera.empty()) m_camera = world::sample_camera(m_cutscene.camera, m_time);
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
        world::sample_track(track, m_time, p);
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
}

void CutsceneState::let_go() {
    for (const auto& [id, t] : m_poses) note(m_redraw, id);
    m_poses.clear();
}

void CutsceneState::note(std::vector<world::EntityId>& list, world::EntityId id) {
    // (Kept within what was made for it: one not cleared, by tests, stops growing.)
    if (list.size() < list.capacity()) list.push_back(id);
}

void CutsceneState::apply_camera(EditorCamera& camera) {
    const View now{camera.position, camera.yaw_degrees, camera.pitch_degrees, camera.vertical_fov_degrees};
    if (drives_camera()) {
        // The first frame, or someone else set the camera since (play's eyes,
        // set_camera): theirs is the one handed back.
        if (!m_saved || !(now == m_written)) m_saved = now;
        camera.position = m_camera.position;
        camera.yaw_degrees = m_camera.yaw_degrees;
        camera.pitch_degrees = m_camera.pitch_degrees;
        if (m_camera.fov_degrees > 0.0f) camera.vertical_fov_degrees = m_camera.fov_degrees;
        m_written = {camera.position, camera.yaw_degrees, camera.pitch_degrees, camera.vertical_fov_degrees};
        return;
    }
    if (m_saved) {
        // Handed back, unless someone set it since.
        if (now == m_written) {
            camera.position = m_saved->position;
            camera.yaw_degrees = m_saved->yaw;
            camera.pitch_degrees = m_saved->pitch;
            camera.vertical_fov_degrees = m_saved->fov;
        }
        m_saved.reset();
    }
}

u32 CutsceneState::run_fired(ai::CommandRegistry& commands) {
    if (m_fired.empty()) return 0;
    u32 ran = 0;
    ai::ExecuteOptions options;
    options.record_history = false;
    for (const Fired& f : m_fired) {
        const char* command = nullptr;
        ai::Json args;
        double t = 0.0;
        if (f.kind == Fired::Kind::clip) {
            if (f.index >= m_cutscene.clips.size()) continue;
            const world::ClipEvent& e = m_cutscene.clips[f.index];
            command = "play_animation";
            args = {{"id", e.entity}, {"clip", e.clip}, {"blend_seconds", e.blend_seconds}, {"loop", e.loop}};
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
    m_fired.clear();
    return ran;
}

} // namespace giant::editor
