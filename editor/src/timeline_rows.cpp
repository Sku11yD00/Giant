#include "timeline_rows.h"

#include "cutscene_export.h"
#include "cutscene_state.h"
#include "editor_commands.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <limits>

namespace giant::editor {

namespace {

template <typename Item>
void copy_times(const std::vector<Item>& items, std::vector<double>& out) {
    out.resize(items.size());
    for (usize i = 0; i < items.size(); ++i) out[i] = items[i].t;
}

void label_track(TimelineRow& row, const world::Scene& scene) {
    const world::Entity* e = scene.find(row.entity);
    char id[32];
    std::snprintf(id, sizeof id, " #%llu", static_cast<unsigned long long>(row.entity));
    if (e == nullptr) {
        row.label = "(missing)";
    } else if (e->name.empty()) {
        row.label = "Entity";
    } else {
        row.label = e->name;
    }
    row.label += id;
}

void set_label(TimelineRow& row, const char* label) {
    if (row.label != label) row.label = label;
}

// Where items[self] lands once moved to `t`: after those earlier (a key; `after_equal`: an event,
// after those at `t` too), not counting itself.
template <typename Item>
u32 place_after_move(const std::vector<Item>& items, usize self, double t, bool after_equal) {
    u32 before = 0;
    for (usize i = 0; i < items.size(); ++i) {
        if (i != self && (items[i].t < t || (after_equal && items[i].t <= t))) ++before;
    }
    return before;
}

const world::Cutscene* shown_cutscene(const EditorState& state) {
    for (const world::Cutscene& c : state.scene.cutscenes) {
        if (c.name == state.timeline_view.cutscene) return &c;
    }
    return nullptr;
}

} // namespace

void build_timeline_rows(const world::Cutscene& cutscene, const world::Scene& scene, TimelineRows& out) {
    const usize count = 3 + cutscene.tracks.size();
    out.rows.resize(count);
    out.seconds = cutscene.seconds;
    out.markers = 0;
    usize r = 0;
    TimelineRow& camera = out.rows[r++];
    camera.kind = TimelineRowKind::camera;
    camera.track = 0;
    camera.entity = 0;
    set_label(camera, "Camera");
    copy_times(cutscene.camera, camera.times);
    for (usize i = 0; i < cutscene.tracks.size(); ++i) {
        TimelineRow& row = out.rows[r++];
        row.kind = TimelineRowKind::track;
        row.track = static_cast<u32>(i);
        row.entity = cutscene.tracks[i].entity;
        label_track(row, scene);
        copy_times(cutscene.tracks[i].keys, row.times);
    }
    TimelineRow& clips = out.rows[r++];
    clips.kind = TimelineRowKind::clips;
    clips.track = 0;
    clips.entity = 0;
    set_label(clips, "Clips");
    copy_times(cutscene.clips, clips.times);
    TimelineRow& sounds = out.rows[r++];
    sounds.kind = TimelineRowKind::sounds;
    sounds.track = 0;
    sounds.entity = 0;
    set_label(sounds, "Sounds");
    copy_times(cutscene.sounds, sounds.times);
    for (const TimelineRow& row : out.rows) out.markers += row.times.size();
}

void label_timeline_rows(TimelineRows& rows, const world::Scene& scene) {
    for (TimelineRow& row : rows.rows) {
        if (row.kind == TimelineRowKind::track) label_track(row, scene);
    }
}

void TimeRuler::fit(double seconds) {
    const double w = std::max(static_cast<double>(width), 1.0);
    const double s = std::max(seconds, world::k_min_cutscene_seconds);
    pixels_per_second = w / (s * 1.04);
    start = -s * 0.02;
    clamp(seconds);
}

void TimeRuler::zoom_at(float x, double factor, double seconds) {
    if (!(factor > 0.0) || !std::isfinite(factor)) return;
    const double t = t_of(x);
    pixels_per_second *= factor;
    clamp(seconds);
    start = t - static_cast<double>(x - left) / pixels_per_second;
    clamp(seconds);
}

void TimeRuler::pan(float pixels, double seconds) {
    start += static_cast<double>(pixels) / pixels_per_second;
    clamp(seconds);
}

void TimeRuler::clamp(double seconds) {
    const double w = std::max(static_cast<double>(width), 1.0);
    const double s = std::max(seconds, world::k_min_cutscene_seconds);
    const double fewest = w / (s * 2.0);
    if (!std::isfinite(pixels_per_second)) pixels_per_second = fewest;
    pixels_per_second = std::clamp(pixels_per_second, std::min(fewest, k_most_pixels_per_second), k_most_pixels_per_second);
    if (!std::isfinite(start)) start = 0.0;
    const double shown = w / pixels_per_second;
    // (A tenth of the view's width of slack each side: some of the cutscene stays in view.)
    const double lo = -shown * 0.5;
    const double hi = std::max(lo, s - shown * 0.1);
    start = std::clamp(start, lo, hi);
}

double timeline_tick_step(double pixels_per_second, float min_pixels) {
    const double want = static_cast<double>(std::max(min_pixels, 1.0f)) / std::max(pixels_per_second, 1e-9);
    if (!std::isfinite(want)) return 1.0;
    const double power = std::pow(10.0, std::floor(std::log10(want)));
    for (const double m : {1.0, 2.0, 5.0}) {
        if (power * m >= want * (1.0 - 1e-9)) return power * m;
    }
    return power * 10.0;
}

void visible_timeline_markers(const TimelineRow& row, const TimeRuler& ruler, float radius, std::vector<u32>& out) {
    out.clear();
    const std::vector<double>& times = row.times;
    if (times.empty() || !(ruler.pixels_per_second > 0.0)) return;
    const double from = ruler.t_of(ruler.left - radius);
    const double to = ruler.t_of(ruler.left + ruler.width + radius);
    auto it = std::lower_bound(times.begin(), times.end(), from);
    // (Never past what the caller made room for: a strip wider than that leaves its far end bare
    // rather than grow the list on a frame.)
    const usize most = out.capacity();
    while (it != times.end() && *it <= to && out.size() < most) {
        out.push_back(static_cast<u32>(it - times.begin()));
        // The next column: those falling in this one are skipped by a binary search.
        const float column = std::floor(ruler.x_of(*it)) + 1.0f;
        const double next = ruler.t_of(column);
        ++it;
        if (it != times.end() && *it < next) it = std::lower_bound(it, times.end(), next);
    }
}

std::optional<u32> timeline_marker_at(const TimelineRow& row, const TimeRuler& ruler, float x, float radius) {
    const std::vector<double>& times = row.times;
    if (times.empty() || !(ruler.pixels_per_second > 0.0)) return std::nullopt;
    const double from = ruler.t_of(x - radius);
    const double to = ruler.t_of(x + radius);
    std::optional<u32> best;
    float nearest = radius;
    for (auto it = std::lower_bound(times.begin(), times.end(), from); it != times.end() && *it <= to; ++it) {
        const float d = std::fabs(ruler.x_of(*it) - x);
        if (d <= nearest) {
            // (Ties: the first, as drawn on top of those after it in its column.)
            if (!best || d < nearest) best = static_cast<u32>(it - times.begin());
            nearest = d;
        }
    }
    return best;
}

std::optional<double> timeline_marker_time(const world::Cutscene& c, const TimelineMarker& m) {
    switch (m.kind) {
    case TimelineRowKind::camera:
        if (m.index < c.camera.size()) return c.camera[m.index].t;
        return std::nullopt;
    case TimelineRowKind::track:
        if (m.track < c.tracks.size() && m.index < c.tracks[m.track].keys.size()) return c.tracks[m.track].keys[m.index].t;
        return std::nullopt;
    case TimelineRowKind::clips:
        if (m.index < c.clips.size()) return c.clips[m.index].t;
        return std::nullopt;
    case TimelineRowKind::sounds:
        if (m.index < c.sounds.size()) return c.sounds[m.index].t;
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<TimelineEdit> remove_timeline_marker(const world::Cutscene& c, const TimelineMarker& m, std::string& why) {
    const std::optional<double> t = timeline_marker_time(c, m);
    if (!t) {
        why = "that key or event is gone (changed since)";
        return std::nullopt;
    }
    TimelineEdit edit;
    switch (m.kind) {
    case TimelineRowKind::camera:
        edit.command = "remove_cutscene_key";
        edit.args = {{"name", c.name}, {"t", *t}};
        break;
    case TimelineRowKind::track:
        edit.command = "remove_cutscene_key";
        edit.args = {{"name", c.name}, {"t", *t}, {"track", m.track}};
        break;
    case TimelineRowKind::clips:
        edit.command = "remove_cutscene_event";
        edit.args = {{"name", c.name}, {"clip_event", m.index}};
        break;
    case TimelineRowKind::sounds:
        edit.command = "remove_cutscene_event";
        edit.args = {{"name", c.name}, {"sound_event", m.index}};
        break;
    }
    return edit;
}

ai::Json timeline_marker_json(const TimelineMarker& m) {
    switch (m.kind) {
    case TimelineRowKind::camera: return {{"camera_key", m.index}};
    case TimelineRowKind::track: return {{"track", m.track}, {"track_key", m.index}};
    case TimelineRowKind::clips: return {{"clip_event", m.index}};
    case TimelineRowKind::sounds: return {{"sound_event", m.index}};
    }
    return ai::Json::object();
}

std::optional<TimelineMarker> timeline_marker_from(const ai::Json& j) {
    if (!j.is_object()) return std::nullopt;
    const auto place = [&](const char* key) -> std::optional<u32> {
        if (!j.contains(key) || !j[key].is_number_unsigned()) return std::nullopt;
        return static_cast<u32>(std::min<u64>(j[key].get<u64>(), std::numeric_limits<u32>::max()));
    };
    if (const auto i = place("camera_key")) return TimelineMarker{TimelineRowKind::camera, 0, *i};
    if (const auto i = place("clip_event")) return TimelineMarker{TimelineRowKind::clips, 0, *i};
    if (const auto i = place("sound_event")) return TimelineMarker{TimelineRowKind::sounds, 0, *i};
    const auto track = place("track"), key = place("track_key");
    if (track && key) return TimelineMarker{TimelineRowKind::track, *track, *key};
    return std::nullopt;
}

namespace {

std::optional<ai::Json> markers_json(const world::Cutscene& c, const std::vector<TimelineMarker>& markers, std::string& why) {
    if (markers.empty()) {
        why = "no markers picked";
        return std::nullopt;
    }
    ai::Json list = ai::Json::array();
    for (const TimelineMarker& m : markers) {
        if (!timeline_marker_time(c, m)) {
            why = "a picked key or event is gone (changed since)";
            return std::nullopt;
        }
        list.push_back(timeline_marker_json(m));
    }
    return list;
}

} // namespace

std::optional<TimelineEdit> shift_timeline_markers(const world::Cutscene& c, const std::vector<TimelineMarker>& markers, double by,
                                                   std::string& why) {
    if (!std::isfinite(by)) {
        why = "not a time";
        return std::nullopt;
    }
    std::optional<ai::Json> list = markers_json(c, markers, why);
    if (!list) return std::nullopt;
    TimelineEdit edit;
    edit.command = "edit_cutscene_markers";
    edit.args = {{"name", c.name}, {"markers", std::move(*list)}, {"shift", by}};
    return edit;
}

std::optional<TimelineEdit> remove_timeline_markers(const world::Cutscene& c, const std::vector<TimelineMarker>& markers, std::string& why) {
    std::optional<ai::Json> list = markers_json(c, markers, why);
    if (!list) return std::nullopt;
    TimelineEdit edit;
    edit.command = "edit_cutscene_markers";
    edit.args = {{"name", c.name}, {"markers", std::move(*list)}, {"remove", true}};
    return edit;
}

std::vector<TimelineMarker> all_timeline_markers(const TimelineRows& rows) {
    std::vector<TimelineMarker> out;
    out.reserve(rows.markers);
    for (const TimelineRow& row : rows.rows) {
        for (usize i = 0; i < row.times.size(); ++i) out.push_back({row.kind, row.track, static_cast<u32>(i)});
    }
    return out;
}

std::vector<TimelineMarker> timeline_markers_within(const TimelineRows& rows, usize first, usize last, double from, double to) {
    std::vector<TimelineMarker> out;
    if (from > to) std::swap(from, to);
    for (usize r = first; r <= last && r < rows.rows.size(); ++r) {
        const TimelineRow& row = rows.rows[r];
        const auto begin = std::lower_bound(row.times.begin(), row.times.end(), from);
        const auto end = std::upper_bound(begin, row.times.end(), to);
        for (auto it = begin; it != end; ++it) out.push_back({row.kind, row.track, static_cast<u32>(it - row.times.begin())});
    }
    return out;
}

std::optional<TimelineEdit> move_timeline_marker(const world::Cutscene& c, const TimelineMarker& m, double t, std::string& why) {
    const std::optional<double> from = timeline_marker_time(c, m);
    if (!from) {
        why = "that key or event is gone (changed since)";
        return std::nullopt;
    }
    if (!std::isfinite(t)) {
        why = "not a time";
        return std::nullopt;
    }
    t = std::clamp(t, 0.0, c.seconds);
    TimelineEdit edit;
    TimelineMarker moved = m;
    const char* taken = "a key is already there (within a microsecond)";
    switch (m.kind) {
    case TimelineRowKind::camera:
        if (world::cutscene_key_at(c.camera, t, m.index)) {
            why = taken;
            return std::nullopt;
        }
        moved.index = place_after_move(c.camera, m.index, t, false);
        edit.command = "move_cutscene_key";
        edit.args = {{"name", c.name}, {"t", *from}, {"to", t}};
        break;
    case TimelineRowKind::track:
        if (world::cutscene_key_at(c.tracks[m.track].keys, t, m.index)) {
            why = taken;
            return std::nullopt;
        }
        moved.index = place_after_move(c.tracks[m.track].keys, m.index, t, false);
        edit.command = "move_cutscene_key";
        edit.args = {{"name", c.name}, {"t", *from}, {"to", t}, {"track", m.track}};
        break;
    case TimelineRowKind::clips:
        moved.index = place_after_move(c.clips, m.index, t, true);
        edit.command = "move_cutscene_event";
        edit.args = {{"name", c.name}, {"clip_event", m.index}, {"to", t}};
        break;
    case TimelineRowKind::sounds:
        moved.index = place_after_move(c.sounds, m.index, t, true);
        edit.command = "move_cutscene_event";
        edit.args = {{"name", c.name}, {"sound_event", m.index}, {"to", t}};
        break;
    }
    edit.select = moved;
    return edit;
}

ai::Json camera_look_args(const world::CameraLook& l) {
    switch (l.kind) {
    case world::CameraLook::Kind::entity:
        if (l.offset) return {{"entity", l.entity}, {"offset", {l.offset->x, l.offset->y, l.offset->z}}};
        return l.entity;
    case world::CameraLook::Kind::point: return {l.point.x, l.point.y, l.point.z};
    case world::CameraLook::Kind::own: return "own";
    case world::CameraLook::Kind::none: break;
    }
    return nullptr;
}

std::optional<TimelineEdit> change_timeline_key(const world::Cutscene& c, const TimelineMarker& m, const TimelineKeyChange& change,
                                                std::string& why) {
    if (m.kind != TimelineRowKind::camera && m.kind != TimelineRowKind::track) {
        why = "only a key has a position and an ease";
        return std::nullopt;
    }
    if (!change.position && !change.ease && !change.look_at) {
        why = "nothing to change";
        return std::nullopt;
    }
    if (change.look_at && m.kind != TimelineRowKind::camera) {
        why = "only a camera key looks at something";
        return std::nullopt;
    }
    const std::optional<double> t = timeline_marker_time(c, m);
    if (!t) {
        why = "that key is gone (changed since)";
        return std::nullopt;
    }
    TimelineEdit edit;
    edit.command = "set_cutscene_key";
    edit.args = {{"name", c.name}, {"t", *t}};
    if (m.kind == TimelineRowKind::track) edit.args["track"] = m.track;
    if (change.position) edit.args["position"] = {change.position->x, change.position->y, change.position->z};
    if (change.ease) edit.args["ease"] = world::to_string(*change.ease);
    if (change.look_at) edit.args["look_at"] = camera_look_args(*change.look_at);
    edit.select = m; // (a key changed in place stays where it is)
    return edit;
}

double snap_timeline_time(double t, const TimelineRows& rows, usize row, u32 self, const TimelineSnap& snap, double seconds) {
    if (!std::isfinite(t)) return 0.0;
    t = std::clamp(t, 0.0, seconds);
    if (!snap.on) return timeline_frame_time(t, 0.0, false, seconds); // (to the millisecond: reads back plainly)
    // The playhead or another marker within reach (the nearest), else the nearest frame.
    const double reach = snap.pixels_per_second > 0.0 ? static_cast<double>(snap.reach_pixels) / snap.pixels_per_second : 0.0;
    double best = reach;
    std::optional<double> to;
    const auto consider = [&](double target) {
        const double d = std::fabs(target - t);
        if (d <= best) {
            best = d;
            to = target;
        }
    };
    // (Not the playhead where the dragged marker starts: a press puts it there, and it would hold the drag.)
    const bool from_playhead = row < rows.rows.size() && self < rows.rows[row].times.size() &&
                               std::fabs(rows.rows[row].times[self] - snap.playhead) <= world::k_cutscene_same_time;
    if (snap.playhead >= 0.0 && !from_playhead) consider(snap.playhead);
    for (usize r = 0; r < rows.rows.size(); ++r) {
        const TimelineRow& other = rows.rows[r];
        const bool keys = other.kind == TimelineRowKind::camera || other.kind == TimelineRowKind::track;
        if (r == row && keys) continue; // (a key cannot go onto another key of its row: that move is refused)
        const std::vector<double>& times = other.times;
        const usize at = static_cast<usize>(std::lower_bound(times.begin(), times.end(), t) - times.begin());
        // (The nearest either side, not the dragged marker itself.)
        for (usize i = at; i < times.size(); ++i) {
            if (r == row && i == self) continue;
            consider(times[i]);
            break;
        }
        for (usize i = at; i-- > 0;) {
            if (r == row && i == self) continue;
            consider(times[i]);
            break;
        }
    }
    if (to) return std::clamp(*to, 0.0, seconds);
    return timeline_frame_time(t, snap.fps, true, seconds);
}

double timeline_frame_time(double t, double fps, bool snap, double seconds) {
    if (!std::isfinite(t)) return 0.0;
    const double step = snap && fps > 0.0 ? fps : 1000.0; // (no frames: the millisecond)
    t = std::clamp(t, 0.0, seconds);
    const double on = std::clamp(std::round(t * step) / step, 0.0, seconds);
    // (A length not whole frames: its end is the last place, nearer than the frame before it.)
    return seconds - t < std::fabs(t - on) ? seconds : on;
}

double timeline_step_frame(double t, double fps, int direction, double seconds) {
    if (!(fps > 0.0) || !std::isfinite(t)) return std::clamp(std::isfinite(t) ? t : 0.0, 0.0, seconds);
    const double f = t * fps;
    // (A time within a millionth of a frame of one is on it.)
    const double frame = direction >= 0 ? std::floor(f + 1e-6) + 1.0 : std::ceil(f - 1e-6) - 1.0;
    return std::clamp(frame / fps, 0.0, seconds);
}

ai::Json timeline_export_args(const std::string& cutscene, const TimelineExport& e) {
    ai::Json args = {{"name", cutscene}, {"fps", e.fps}, {"video", e.video}};
    if (e.png) args["frames"] = "png";
    if (e.preroll > 0.0f) args["preroll"] = std::min(static_cast<double>(e.preroll), k_export_most_preroll);
    if (!e.settle) args["settle"] = false;
    if (e.width > 0 && e.height > 0) {
        args["width"] = e.width;
        args["height"] = e.height;
    }
    const usize first = e.folder.find_first_not_of(" \t");
    if (first != std::string::npos) {
        const usize last = e.folder.find_last_not_of(" \t");
        args["folder"] = e.folder.substr(first, last - first + 1);
    }
    return args;
}

u32 export_side(int typed, u32 most) {
    const i64 within = std::clamp<i64>(typed, k_export_least_side, most);
    return static_cast<u32>(within) & ~1u; // (the bounds are even: still within them)
}

ExportProgress export_progress(const CutsceneExport& e) {
    ExportProgress p;
    const double frames = static_cast<double>(std::max<u64>(e.frames(), 1));
    char* words = p.words.data();
    const usize size = p.words.size();
    switch (e.phase()) {
    case CutsceneExport::Phase::idle: return p;
    case CutsceneExport::Phase::frames:
        if (e.prerolled() < e.preroll_frames()) {
            // (Before frame 0: the pre-roll's steps, or the world at `from` waited for before them.)
            p.done = static_cast<float>(static_cast<double>(e.prerolled()) / static_cast<double>(e.preroll_frames()));
            std::snprintf(words, size, "pre-roll: %llu of %llu steps", static_cast<unsigned long long>(e.prerolled()),
                          static_cast<unsigned long long>(e.preroll_frames()));
            break;
        }
        p.done = static_cast<float>(static_cast<double>(e.taken()) / frames);
        std::snprintf(words, size, "frame %llu of %llu", static_cast<unsigned long long>(e.taken()),
                      static_cast<unsigned long long>(e.frames()));
        break;
    case CutsceneExport::Phase::finishing:
        if (e.video() == CutsceneExport::Video::running) {
            p.done = 1.0f;
            std::snprintf(words, size, "making the video (ffmpeg)");
        } else {
            p.done = static_cast<float>(static_cast<double>(e.written()) / frames);
            std::snprintf(words, size, "writing: %llu of %llu frames%s", static_cast<unsigned long long>(e.written()),
                          static_cast<unsigned long long>(e.frames()), e.sound_written() ? "" : ", the sound");
        }
        break;
    case CutsceneExport::Phase::done:
        p.done = 1.0f;
        std::snprintf(words, size, "%s", e.video() == CutsceneExport::Video::made      ? "done: the video made"
                                                 : e.video() == CutsceneExport::Video::missing ? "done: frames and sound.wav (no ffmpeg on PATH)"
                                                                                                : "done: frames and sound.wav");
        break;
    case CutsceneExport::Phase::failed: std::snprintf(words, size, "failed"); break;
    case CutsceneExport::Phase::cancelled: std::snprintf(words, size, "cancelled"); break;
    }
    return p;
}

ai::Json key_entity_args(const world::Cutscene& c, const world::Entity& e, double t) {
    const DVec3& p = e.transform.position;
    ai::Json args = {{"name", c.name}, {"t", t}, {"entity", e.id}, {"position", {p.x, p.y, p.z}}};
    for (const world::EntityTrack& track : c.tracks) {
        if (track.entity != e.id) continue;
        if (track.turns) {
            const Quat& q = e.transform.rotation;
            args["rotation"] = {q.x, q.y, q.z, q.w};
        }
        if (track.scales) {
            const Vec3& s = e.transform.scale;
            args["scale"] = {s.x, s.y, s.z};
        }
    }
    return args;
}

// The play the timeline started for its preview, still held: no other play since (its serial), speed 0.
bool preview_still_held(const EditorState& state) {
    const CutsceneState* s = state.cutscenes;
    const TimelineView& view = state.timeline_view;
    return s != nullptr && s->playing() && s->speed() == 0.0f && s->serial() == view.preview_serial && !view.cutscene.empty() &&
           s->cutscene().name == view.cutscene;
}

bool timeline_holds_preview(const EditorState& state) {
    return state.timeline_view.previewing && preview_still_held(state) && shown_cutscene(state) != nullptr;
}

bool adopt_timeline_preview(EditorState& state, bool in_play) {
    TimelineView& view = state.timeline_view;
    const CutsceneState* s = state.cutscenes;
    view.previewing = !in_play && s != nullptr && s->playing() && !s->lock_player();
    view.preview_serial = view.previewing ? s->serial() : 0;
    return view.previewing;
}

bool settle_timeline_preview(EditorState& state, ai::CommandRegistry& commands, bool panel_open, bool in_play, u64& seen_generation) {
    const bool new_scene = seen_generation != state.scene_generation;
    seen_generation = state.scene_generation;
    TimelineView& view = state.timeline_view;
    if (!view.previewing) return false;
    if (!preview_still_held(state)) {
        view.previewing = false; // (played on, stopped or replaced, also by a play at speed 0 of the AI's: no longer the timeline's)
        return false;
    }
    if (panel_open && !new_scene && !in_play) return false;
    view.previewing = false;
    const ai::CommandResult r = commands.execute("stop_cutscene", ai::Json::object(), {});
    return r.ok;
}

} // namespace giant::editor
