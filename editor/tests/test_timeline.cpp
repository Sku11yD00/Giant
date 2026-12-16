// The Timeline panel's logic (cutscene piece 2): a cutscene laid out as rows,
// the ruler mapping seconds to pixels, the markers drawn (culled to the view,
// one a pixel column) and hit, the edits it runs as commands (one undo step
// each), show_timeline, and a preview ended with its panel or another scene.
// At the caps, how long laying out the rows and a frame's markers take.
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/timeline_rows.h"

#include "giant_test.h"

#include "giant/world/cutscene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    CutsceneState cutscenes;
    Fixture() {
        state.meshes = &meshes;
        state.cutscenes = &cutscenes;
        register_scene_commands(commands, state);
        register_cutscene_commands(commands, state);
        for (const char* name : {"play_animation", "speak", "play_sound"}) {
            const bool added = commands.add({name, "stand-in", Json{{"type", "object"}}, false,
                                             [](const Json&, ai::CommandContext&) { return ai::CommandResult::success(Json::object()); }});
            GIANT_CHECK(added);
        }
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    ai::CommandResult run(const TimelineEdit& edit) { return commands.execute(edit.command, edit.args, {}); }
    world::EntityId entity(const DVec3& at, const char* name = nullptr) {
        Json args = {{"position", {at.x, at.y, at.z}}};
        if (name != nullptr) args["name"] = name;
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.value["id"].get<world::EntityId>();
    }
    const world::Cutscene& cutscene(usize i = 0) const { return state.scene.cutscenes[i]; }
};

Json scene_cut(world::EntityId a, world::EntityId b) {
    Json c = Json::parse(R"({"name": "intro", "seconds": 10,
        "camera": [{"t": 0, "position": [0, 2, 10]}, {"t": 4, "position": [4, 2, 10]}, {"t": 10, "position": [10, 2, 10]}],
        "tracks": [{"keys": [{"t": 1, "position": [0, 0, 0]}, {"t": 9, "position": [9, 0, 0]}]},
                   {"keys": [{"t": 2, "position": [0, 0, 5]}]}],
        "clips": [{"t": 2, "clip": "wave"}, {"t": 6, "clip": "sit"}],
        "sounds": [{"t": 3, "sound": "hello"}, {"t": 5, "sound": "boom", "at": [1, 2, 3]}]})");
    c["tracks"][0]["entity"] = a;
    c["tracks"][1]["entity"] = b;
    c["clips"][0]["entity"] = a;
    c["clips"][1]["entity"] = a;
    c["sounds"][0]["entity"] = b;
    return c;
}

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

std::vector<double> times(const world::Cutscene& c, TimelineRowKind kind, usize track = 0) {
    std::vector<double> out;
    const auto add = [&](const auto& items) {
        for (const auto& i : items) out.push_back(i.t);
    };
    if (kind == TimelineRowKind::camera) add(c.camera);
    if (kind == TimelineRowKind::track) add(c.tracks[track].keys);
    if (kind == TimelineRowKind::clips) add(c.clips);
    if (kind == TimelineRowKind::sounds) add(c.sounds);
    return out;
}

} // namespace

GIANT_TEST("timeline rows: the camera, a row a track named for its entity, clips and sounds; built again in place") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    TimelineRows rows;
    build_timeline_rows(f.cutscene(), f.state.scene, rows);
    GIANT_CHECK(rows.rows.size() == 5 && rows.seconds == 10.0 && rows.markers == 3 + 2 + 1 + 2 + 2);
    GIANT_CHECK(rows.rows[0].kind == TimelineRowKind::camera && rows.rows[0].label == "Camera" &&
                rows.rows[0].times == std::vector<double>({0, 4, 10}));
    GIANT_CHECK(rows.rows[1].kind == TimelineRowKind::track && rows.rows[1].track == 0 && rows.rows[1].entity == a &&
                rows.rows[1].label == "hero #" + std::to_string(a) && rows.rows[1].times == std::vector<double>({1, 9}));
    const std::string& b_name = f.state.scene.find(b)->name;
    GIANT_CHECK(rows.rows[2].track == 1 && rows.rows[2].label == (b_name.empty() ? std::string("Entity") : b_name) + " #" + std::to_string(b));
    GIANT_CHECK(rows.rows[3].kind == TimelineRowKind::clips && rows.rows[3].times == std::vector<double>({2, 6}));
    GIANT_CHECK(rows.rows[4].kind == TimelineRowKind::sounds && rows.rows[4].times == std::vector<double>({3, 5}));

    // Renamed and deleted entities: the labels again, the times untouched.
    GIANT_CHECK(f.run("set_entity", {{"id", a}, {"name", "villain"}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {b}}}).ok);
    label_timeline_rows(rows, f.state.scene);
    GIANT_CHECK(rows.rows[1].label == "villain #" + std::to_string(a) && rows.rows[2].label == "(missing) #" + std::to_string(b));

    // Built again from another (fewer tracks) in the same storage: nothing left over.
    const double* camera_times = rows.rows[0].times.data();
    world::Cutscene smaller = f.cutscene();
    smaller.tracks.pop_back();
    smaller.camera.pop_back();
    build_timeline_rows(smaller, f.state.scene, rows);
    GIANT_CHECK(rows.rows.size() == 4 && rows.rows[0].times.data() == camera_times && rows.rows[0].times.size() == 2 &&
                rows.rows[2].kind == TimelineRowKind::clips && rows.markers == 2 + 2 + 2 + 2);
    // An empty cutscene: the three fixed rows, empty.
    build_timeline_rows(world::Cutscene{}, f.state.scene, rows);
    GIANT_CHECK(rows.rows.size() == 3 && rows.markers == 0);
}

GIANT_TEST("timeline ruler: seconds and pixels map both ways, zoom keeps the time under the pointer, ticks are round") {
    TimeRuler r;
    r.left = 100.0f;
    r.width = 1000.0f;
    r.fit(10.0);
    // The whole cutscene in view, a little room either side.
    GIANT_CHECK(r.start < 0.0 && r.end() > 10.0 && r.end() - r.start < 11.0);
    GIANT_CHECK(r.x_of(0.0) > r.left && r.x_of(10.0) < r.left + r.width);
    for (const double t : {0.0, 2.5, 7.25, 10.0}) GIANT_CHECK(near(r.t_of(r.x_of(t)), t, 1e-4));
    // Zoomed in about a point: the time there stays there.
    const float x = 600.0f;
    const double t = r.t_of(x);
    r.zoom_at(x, 4.0, 10.0);
    GIANT_CHECK(near(r.t_of(x), t, 1e-4) && near(r.pixels_per_second, 1000.0 / 10.4 * 4.0, 1e-3));
    // Never further in than the cap; never further out than the cutscene twice over.
    for (int i = 0; i < 100; ++i) r.zoom_at(x, 2.0, 10.0);
    GIANT_CHECK(r.pixels_per_second == TimeRuler::k_most_pixels_per_second && near(r.t_of(x), t, 1e-3));
    for (int i = 0; i < 100; ++i) r.zoom_at(x, 0.5, 10.0);
    GIANT_CHECK(near(r.pixels_per_second, 1000.0 / 20.0) && r.start <= 0.0 && r.end() >= 10.0);
    // Panned, but some of the cutscene always in view.
    r.fit(10.0);
    r.zoom_at(x, 10.0, 10.0);
    r.pan(1e7f, 10.0);
    GIANT_CHECK(r.start < 10.0 && r.end() > 10.0);
    r.pan(-1e7f, 10.0);
    GIANT_CHECK(r.start < 0.0 && r.end() > 0.0);
    // Bad numbers do not stick.
    r.zoom_at(x, std::nan(""), 10.0);
    r.zoom_at(x, -1.0, 10.0);
    GIANT_CHECK(std::isfinite(r.start) && r.pixels_per_second > 0.0);
    // Ticks: 1, 2 or 5 times a power of ten, the smallest at least so far apart.
    GIANT_CHECK(near(timeline_tick_step(100.0, 50.0f), 0.5));
    GIANT_CHECK(near(timeline_tick_step(100.0, 60.0f), 1.0));
    GIANT_CHECK(near(timeline_tick_step(100.0, 100.0f), 1.0));
    GIANT_CHECK(near(timeline_tick_step(10.0, 150.0f), 20.0));
    GIANT_CHECK(near(timeline_tick_step(20000.0, 60.0f), 0.005));
}

GIANT_TEST("timeline markers: only those in view are drawn, one a pixel column; the pointer hits the nearest") {
    TimelineRow row;
    row.kind = TimelineRowKind::clips;
    for (int i = 0; i < 1000; ++i) row.times.push_back(i * 0.01); // 0 to 9.99 s, every 10 ms
    TimeRuler r;
    r.left = 0.0f;
    r.width = 100.0f;
    r.start = 0.0;
    r.pixels_per_second = 10.0; // 10 s across 100 px: ten markers a column
    std::vector<u32> shown;
    shown.reserve(256);
    visible_timeline_markers(row, r, 0.0f, shown);
    GIANT_CHECK(shown.size() == 100 && shown[0] == 0 && shown[1] == 10 && shown.back() == 990);
    // Each in its own column.
    for (usize i = 1; i < shown.size(); ++i) {
        GIANT_CHECK(std::floor(r.x_of(row.times[shown[i]])) > std::floor(r.x_of(row.times[shown[i - 1]])));
    }
    // Zoomed in on 2 to 3 s (1000 px a second): those and no more (a few px of slack each side).
    r.pixels_per_second = 100.0;
    r.start = 2.0;
    r.width = 100.0f;
    visible_timeline_markers(row, r, 0.0f, shown);
    GIANT_CHECK(shown.size() == 101 && near(row.times[shown.front()], 2.0) && near(row.times[shown.back()], 3.0));
    visible_timeline_markers(row, r, 5.0f, shown);
    // (5 px is 50 ms: 1.95 and 3.05 s, give or take the rounding of i * 0.01.)
    GIANT_CHECK(near(row.times[shown.front()], 1.95, 0.011) && near(row.times[shown.back()], 3.05, 0.011) && shown.size() >= 110);
    // Off the view altogether: none.
    r.start = 20.0;
    visible_timeline_markers(row, r, 5.0f, shown);
    GIANT_CHECK(shown.empty());
    // No more than it reserved: a frame allocates nothing.
    GIANT_CHECK(shown.capacity() == 256);

    // The pointer's hit: the nearest within the radius, none beyond it.
    TimelineRow keys;
    keys.times = {1.0, 1.05, 2.0, 5.0};
    r.start = 0.0;
    r.pixels_per_second = 100.0;
    r.width = 1000.0f;
    GIANT_CHECK(timeline_marker_at(keys, r, r.x_of(1.0) + 1.0f, 6.0f) == 0u);
    GIANT_CHECK(timeline_marker_at(keys, r, r.x_of(1.05) - 1.0f, 6.0f) == 1u);
    GIANT_CHECK(timeline_marker_at(keys, r, r.x_of(2.0) + 5.9f, 6.0f) == 2u);
    GIANT_CHECK(!timeline_marker_at(keys, r, r.x_of(2.0) + 7.0f, 6.0f));
    GIANT_CHECK(!timeline_marker_at(TimelineRow{}, r, 10.0f, 6.0f));
}

GIANT_TEST("timeline edits: a marker moved or taken out is one small command (one undo step), never the cutscene whole") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    const usize history = f.commands.undo_names().size();
    std::string why;

    // The camera's middle key moved past the last-but-none: back in time order, the new place to pick.
    std::optional<TimelineEdit> edit = move_timeline_marker(f.cutscene(), {TimelineRowKind::camera, 0, 1}, 7.5, why);
    GIANT_CHECK(edit && std::string(edit->command) == "move_cutscene_key" && edit->select && edit->select->index == 1 &&
                !edit->args.contains("camera"));
    GIANT_CHECK(f.run(*edit).ok && times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 7.5, 10}));
    GIANT_CHECK(f.cutscene().camera[1].position == DVec3(4, 2, 10)); // (the same key, moved)
    GIANT_CHECK(f.commands.undo_names().size() == history + 1);
    GIANT_CHECK(f.run("undo").ok && times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 4, 10}));
    // A track's first key moved after its second: the order put right.
    edit = move_timeline_marker(f.cutscene(), {TimelineRowKind::track, 0, 0}, 9.5, why);
    GIANT_CHECK(edit && edit->select->index == 1 && f.run(*edit).ok &&
                times(f.cutscene(), TimelineRowKind::track, 0) == std::vector<double>({9, 9.5}) &&
                f.cutscene().tracks[0].keys[1].position == DVec3(0, 0, 0));
    // Onto another key: refused. Past the end: kept within it.
    GIANT_CHECK(!move_timeline_marker(f.cutscene(), {TimelineRowKind::camera, 0, 0}, 4.0, why) && why.find("already") != std::string::npos);
    edit = move_timeline_marker(f.cutscene(), {TimelineRowKind::camera, 0, 1}, 50.0, why);
    GIANT_CHECK(!edit); // (onto the last key, at 10)
    edit = move_timeline_marker(f.cutscene(), {TimelineRowKind::clips, 0, 0}, 50.0, why);
    GIANT_CHECK(edit && f.run(*edit).ok && times(f.cutscene(), TimelineRowKind::clips) == std::vector<double>({6, 10}) &&
                f.cutscene().clips[1].clip == "wave" && edit->select->index == 1);
    // An event moved onto another's time goes after it.
    edit = move_timeline_marker(f.cutscene(), {TimelineRowKind::sounds, 0, 0}, 5.0, why);
    GIANT_CHECK(edit && f.run(*edit).ok && f.cutscene().sounds[1].sound == "hello" && f.cutscene().sounds[0].sound == "boom");
    // No such marker.
    GIANT_CHECK(!move_timeline_marker(f.cutscene(), {TimelineRowKind::track, 7, 0}, 1.0, why) && !why.empty());
    GIANT_CHECK(!move_timeline_marker(f.cutscene(), {TimelineRowKind::clips, 0, 9}, 1.0, why));

    // Taken out: a camera key and a track's by remove_cutscene_key (a track left empty goes), an event by remove_cutscene_event.
    edit = remove_timeline_marker(f.cutscene(), {TimelineRowKind::camera, 0, 0}, why);
    GIANT_CHECK(edit && std::string(edit->command) == "remove_cutscene_key" && f.run(*edit).ok && f.cutscene().camera.size() == 2);
    edit = remove_timeline_marker(f.cutscene(), {TimelineRowKind::track, 1, 0}, why);
    GIANT_CHECK(edit && f.run(*edit).ok && f.cutscene().tracks.size() == 1);
    edit = remove_timeline_marker(f.cutscene(), {TimelineRowKind::clips, 0, 0}, why);
    GIANT_CHECK(edit && std::string(edit->command) == "remove_cutscene_event" && f.run(*edit).ok && f.cutscene().clips.size() == 1 &&
                f.cutscene().clips[0].clip == "wave");
    edit = remove_timeline_marker(f.cutscene(), {TimelineRowKind::sounds, 0, 1}, why);
    GIANT_CHECK(edit && f.run(*edit).ok && f.cutscene().sounds.size() == 1 && f.cutscene().sounds[0].sound == "boom");
    GIANT_CHECK(!remove_timeline_marker(f.cutscene(), {TimelineRowKind::sounds, 0, 1}, why));
    GIANT_CHECK(f.run("undo").ok && f.cutscene().sounds.size() == 2);

    // The selected entity keyed where the scene has it: a new track made; a track that turns keys its rotation too.
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"position", {3, 0, 3}}}).ok);
    GIANT_CHECK(f.run("set_cutscene_key", key_entity_args(f.cutscene(), *f.state.scene.find(b), 2.5)).ok);
    GIANT_CHECK(f.cutscene().tracks.size() == 2 && f.cutscene().tracks[1].entity == b &&
                f.cutscene().tracks[1].keys[0].position == f.state.scene.find(b)->transform.position);
    Json turned = key_entity_args(f.cutscene(), *f.state.scene.find(a), 3.0);
    GIANT_CHECK(!turned.contains("rotation") && turned["position"] == Json::array({0.0, 0.0, 0.0}));
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "intro"}, {"entity", a}, {"t", 9}, {"rotation", {{"yaw", 90}}}}).ok);
    turned = key_entity_args(f.cutscene(), *f.state.scene.find(a), 3.0);
    GIANT_CHECK(turned.contains("rotation") && turned["rotation"].size() == 4 && !turned.contains("scale"));
    GIANT_CHECK(f.run("set_cutscene_key", turned).ok);
}

GIANT_TEST("show_timeline: the cutscene and the playhead set and reported headless; a preview held there and let go") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    // Nothing shown yet: reported; a time with no cutscene refused.
    ai::CommandResult r = f.run("show_timeline");
    GIANT_CHECK(r.ok && r.value["name"].is_null() && r.value["open"] == false && r.value["previewing"] == false);
    GIANT_CHECK(!f.run("show_timeline", {{"time", 1}}).ok);
    GIANT_CHECK(!f.run("show_timeline", {{"name", "intro"}}).ok); // (none of that name yet)
    const u64 edits = f.state.cutscene_edits;
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok && f.state.cutscene_edits == edits + 1);
    GIANT_CHECK(f.run("undo").ok && f.run("redo").ok && f.state.cutscene_edits == edits + 3);

    r = f.run("show_timeline", {{"name", "intro"}, {"time", 2.5}});
    GIANT_CHECK(r.ok && r.value["name"] == "intro" && r.value["time"] == 2.5 && r.value["seconds"] == 10.0 &&
                r.value["counts"]["camera_keys"] == 3 && r.value["counts"]["tracks"] == 2 && r.value["playing"] == false);
    GIANT_CHECK(f.state.timeline_view.cutscene == "intro" && f.state.timeline_view.playhead == 2.5 && !f.cutscenes.playing());
    // Past its end, or not a number: refused, nothing changed.
    GIANT_CHECK(!f.run("show_timeline", {{"time", 11}}).ok && !f.run("show_timeline", {{"time", -1}}).ok);
    GIANT_CHECK(f.state.timeline_view.playhead == 2.5);
    GIANT_CHECK(!f.run("show_timeline", {{"name", "nope"}}).ok && f.state.timeline_view.cutscene == "intro");

    // Previewed: held at the playhead (speed 0), the camera and the entities there; no events fire.
    f.state.camera.position = {100, 50, 100};
    r = f.run("show_timeline", {{"preview", true}});
    GIANT_CHECK(r.ok && r.value["previewing"] == true && r.value["playing"] == true);
    GIANT_CHECK(f.cutscenes.playing() && f.cutscenes.speed() == 0.0f && near(f.cutscenes.time(), 2.5));
    GIANT_CHECK(near(f.state.camera.position.x, world::sample_camera(f.cutscene().camera, 2.5).position.x) &&
                f.cutscenes.poses().contains(a) && near(f.cutscenes.poses().at(a).position.x, 1.5 * 9.0 / 8.0, 0.1));
    f.cutscenes.update(f.state.scene, 1.0); // (a frame: held)
    GIANT_CHECK(near(f.cutscenes.time(), 2.5) && f.cutscenes.fired().empty());
    // The playhead moved: the preview follows it (backwards too).
    GIANT_CHECK(f.run("show_timeline", {{"time", 0.5}}).ok && near(f.cutscenes.time(), 0.5) &&
                near(f.state.camera.position.x, world::sample_camera(f.cutscene().camera, 0.5).position.x));
    GIANT_CHECK(f.cutscenes.fired().empty());
    // Let go: the view handed back.
    r = f.run("show_timeline", {{"preview", false}});
    GIANT_CHECK(r.ok && r.value["previewing"] == false && !f.cutscenes.playing() && f.state.camera.position == DVec3(100, 50, 100));
    // Moving the playhead without a preview leaves the view alone.
    GIANT_CHECK(f.run("show_timeline", {{"time", 3}}).ok && !f.cutscenes.playing());
    // Another cutscene: its playhead from 0 unless given.
    GIANT_CHECK(f.run("set_cutscene", {{"name", "short"}, {"seconds", 2}}).ok);
    r = f.run("show_timeline", {{"name", "short"}});
    GIANT_CHECK(r.ok && r.value["time"] == 0.0 && r.value["counts"]["camera_keys"] == 0);
    GIANT_CHECK(!f.run("show_timeline", {{"time", 3}}).ok);
    // Not undoable: view state.
    GIANT_CHECK(f.commands.undo_names().back() == "set_cutscene");
}

GIANT_TEST("timeline preview: ended when its panel closes or another scene comes; one played on is let go of") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    u64 seen = f.state.scene_generation;
    f.state.camera.position = {100, 50, 100};
    GIANT_CHECK(f.run("show_timeline", {{"name", "intro"}, {"time", 4}, {"preview", true}}).ok);
    GIANT_CHECK(timeline_holds_preview(f.state));
    // Open: kept, frame after frame.
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, true, seen) && f.cutscenes.playing() && f.state.timeline_view.previewing);
    // Closed: stopped, the view handed back.
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, false, seen));
    GIANT_CHECK(!f.cutscenes.playing() && !f.state.timeline_view.previewing && f.state.camera.position == DVec3(100, 50, 100));
    GIANT_CHECK(f.cutscenes.poses().empty());

    // Another scene: stopped though the panel is open.
    GIANT_CHECK(f.run("show_timeline", {{"preview", true}}).ok && f.cutscenes.playing());
    ++f.state.scene_generation;
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, true, seen) && !f.cutscenes.playing() && seen == f.state.scene_generation);

    // Played on (speed 1): no longer the timeline's; closing the panel leaves it playing.
    GIANT_CHECK(f.run("show_timeline", {{"preview", true}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 4}}).ok);
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, seen) && f.cutscenes.playing() && !f.state.timeline_view.previewing);
    // A play at speed 0 the AI made itself is not the timeline's either.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 4}, {"speed", 0}}).ok);
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, seen) && f.cutscenes.playing());
    GIANT_CHECK(f.run("stop_cutscene").ok);
}

GIANT_TEST("timeline at the caps: rows laid out and a frame's markers within budget, culled to the view") {
    Fixture f;
    // 64 tracks x 128 keys (8192, the cap), 1024 camera keys, 1024 clips, 1024 sounds over 600 s.
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 64; ++i) ids.push_back(f.entity({static_cast<double>(i), 0, 0}));
    world::Cutscene c;
    c.name = "huge";
    c.seconds = world::k_max_cutscene_seconds;
    for (usize k = 0; k < world::k_max_cutscene_keys; ++k) c.camera.push_back({static_cast<double>(k) * 0.5, {0, 2, 0}});
    for (usize t = 0; t < world::k_max_cutscene_tracks; ++t) {
        world::EntityTrack track;
        track.entity = ids[t];
        for (usize k = 0; k < 128; ++k) track.keys.push_back({static_cast<double>(k) * 4.0 + static_cast<double>(t) * 0.01, {0, 0, 0}});
        c.tracks.push_back(std::move(track));
    }
    for (usize e = 0; e < world::k_max_cutscene_events; ++e) {
        c.clips.push_back({static_cast<double>(e) * 0.5, ids[e % 64], "walk"});
        world::SoundEvent s;
        s.t = static_cast<double>(e) * 0.5 + 0.25;
        s.sound = "step";
        s.at = {0, 0, 0};
        c.sounds.push_back(s);
    }
    GIANT_CHECK(!world::check_cutscene(c));
    f.state.scene.cutscenes.push_back(c); // (set_cutscene would take seconds here, in a debug build, for the JSON)
    const world::Cutscene& huge = f.cutscene();

    using Clock = std::chrono::steady_clock;
    const auto micros = [](Clock::duration d) { return std::chrono::duration<double, std::micro>(d).count(); };
    // Laying out the rows (on a change only).
    TimelineRows rows;
    build_timeline_rows(huge, f.state.scene, rows); // (grown once)
    GIANT_CHECK(rows.rows.size() == 67 && rows.markers == 1024 + 8192 + 1024 + 1024);
    constexpr int k_builds = 50;
    Clock::time_point t0 = Clock::now();
    for (int i = 0; i < k_builds; ++i) build_timeline_rows(huge, f.state.scene, rows);
    const double build_us = micros(Clock::now() - t0) / k_builds;

    // A frame's markers over every row (all 67 drawn: more than the panel shows at once), 1600 px wide.
    TimeRuler r;
    r.left = 200.0f;
    r.width = 1600.0f;
    r.fit(huge.seconds);
    std::vector<u32> shown;
    shown.reserve(4096);
    usize drawn = 0;
    const auto frame = [&] {
        drawn = 0;
        for (const TimelineRow& row : rows.rows) {
            visible_timeline_markers(row, r, 5.0f, shown);
            drawn += shown.size();
        }
    };
    constexpr int k_frames = 200;
    t0 = Clock::now();
    for (int i = 0; i < k_frames; ++i) frame();
    const double out_us = micros(Clock::now() - t0) / k_frames;
    const usize drawn_out = drawn;
    // Zoomed in on 10 s: only those near it looked at.
    r.pixels_per_second = 160.0;
    r.start = 300.0;
    t0 = Clock::now();
    for (int i = 0; i < k_frames; ++i) frame();
    const double in_us = micros(Clock::now() - t0) / k_frames;
    const usize drawn_in = drawn;
    // The whole cutscene in view at 1600 px: markers 1.28 px apart or more, so each in its own column (all drawn).
    GIANT_CHECK(drawn_out == rows.markers);
    // 10 s in view: about 1/60 of each row (+ the slack): camera 20, clips 20, sounds 20, tracks 64 x 3.
    GIANT_CHECK(drawn_in <= 20 + 20 + 20 + 64 * 4 + 67 * 2);
    // Narrower than a row has markers: one a pixel column (1024 camera keys over 400 px).
    r.width = 400.0f;
    r.fit(huge.seconds);
    visible_timeline_markers(rows.rows[0], r, 5.0f, shown);
    GIANT_CHECK(shown.size() <= 411 && shown.size() > 300);
    GIANT_CHECK(shown.capacity() == 4096); // (nothing grown on a frame)
    // A scrub frame: the cutscene held at a time (play_cutscene at speed 0 copies it whole).
    constexpr int k_scrubs = 20;
    t0 = Clock::now();
    for (int i = 0; i < k_scrubs; ++i) GIANT_CHECK(f.run("play_cutscene", {{"name", "huge"}, {"from", i * 10.0}, {"speed", 0}}).ok);
    const double scrub_us = micros(Clock::now() - t0) / k_scrubs;
    // A drag's release: one key moved (move_cutscene_key: the cutscene copied, checked and kept for undo).
    std::string why;
    t0 = Clock::now();
    const std::optional<TimelineEdit> edit = move_timeline_marker(huge, {TimelineRowKind::camera, 0, 3}, 1.75, why);
    GIANT_CHECK(edit && f.run(*edit).ok);
    const double move_us = micros(Clock::now() - t0);
    GIANT_CHECK(f.cutscene().camera[3].t == 1.75 && f.commands.undo_names().back() == "move_cutscene_key");
    GIANT_CHECK(f.run("stop_cutscene").ok);
    std::fprintf(stderr,
                 "    timeline at the caps (%zu markers, 67 rows): rows built %.1f us; a frame's markers, all rows: "
                 "whole cutscene %.1f us (%zu drawn), 10 s in view %.1f us (%zu drawn); a scrub (play at speed 0) %.0f us; "
                 "a drag's release (move_cutscene_key) %.0f us\n",
                 rows.markers, build_us, out_us, drawn_out, in_us, drawn_in, scrub_us, move_us);
}

GIANT_TEST("cutscene small edits: keys and events moved and taken out, length and end changed, each one undo step") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    const usize history = f.commands.undo_names().size();

    // A camera key moved: all it holds kept, back in order.
    ai::CommandResult r = f.run("move_cutscene_key", {{"name", "intro"}, {"t", 4}, {"to", 0.5}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 1 && f.cutscene().camera[1].t == 0.5 && f.cutscene().camera[1].position == DVec3(4, 2, 10));
    r = f.run("move_cutscene_key", {{"name", "intro"}, {"t", 0}, {"to", 7}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 1 && times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0.5, 7, 10}));
    // A track's, by entity or place.
    r = f.run("move_cutscene_key", {{"name", "intro"}, {"entity", a}, {"t", 9}, {"to", 0.25}});
    GIANT_CHECK(r.ok && r.value["track"] == 0 && r.value["track_key"] == 0 && f.cutscene().tracks[0].keys[0].position == DVec3(9, 0, 0));
    GIANT_CHECK(f.run("move_cutscene_key", {{"name", "intro"}, {"track", 1}, {"t", 2}, {"to", 3}}).ok && f.cutscene().tracks[1].keys[0].t == 3.0);
    // Refused: onto another key, past its end, no key there, no such track or cutscene; nothing changed.
    const world::Cutscene before = f.cutscene();
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"t", 7}, {"to", 10}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"t", 7}, {"to", 10.5}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"t", 6}, {"to", 8}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"track", 5}, {"t", 3}, {"to", 8}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"track", 1}, {"entity", a}, {"t", 3}, {"to", 8}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "nope"}, {"t", 7}, {"to", 8}}).ok);
    GIANT_CHECK(f.cutscene() == before);

    // Events moved (after those at the time they go to) and taken out by their place.
    r = f.run("move_cutscene_event", {{"name", "intro"}, {"sound", 0}, {"to", 5}});
    GIANT_CHECK(r.ok && r.value["sound"] == 1 && f.cutscene().sounds[1].sound == "hello" && f.cutscene().sounds[1].t == 5.0);
    r = f.run("move_cutscene_event", {{"name", "intro"}, {"clip", 1}, {"to", 0}});
    GIANT_CHECK(r.ok && r.value["clip"] == 0 && f.cutscene().clips[0].clip == "sit");
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip", 2}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip", 0}, {"sound", 0}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip", 0}, {"to", 11}}).ok);
    GIANT_CHECK(f.run("remove_cutscene_event", {{"name", "intro"}, {"sound", 0}}).ok && f.cutscene().sounds.size() == 1 &&
                f.cutscene().sounds[0].sound == "hello");
    GIANT_CHECK(!f.run("remove_cutscene_event", {{"name", "intro"}, {"sound", 1}}).ok);

    // Length and end, without sending it whole; a length cutting keys off refused.
    GIANT_CHECK(f.run("change_cutscene", {{"name", "intro"}, {"end", "loop"}, {"seconds", 12}}).ok);
    GIANT_CHECK(f.cutscene().end == world::CutsceneEnd::loop && f.cutscene().seconds == 12.0);
    GIANT_CHECK(!f.run("change_cutscene", {{"name", "intro"}, {"seconds", 5}}).ok && f.cutscene().seconds == 12.0);

    // Each one undo step: all undone, back to as it was made.
    const usize steps = f.commands.undo_names().size() - history;
    GIANT_CHECK(steps == 8);
    for (usize i = 0; i < steps; ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 4, 10}) && f.cutscene().sounds.size() == 2 &&
                f.cutscene().clips[0].clip == "wave" && f.cutscene().end == world::CutsceneEnd::stop && f.cutscene().seconds == 10.0);
    // The one playing follows a move at its time.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 2}, {"speed", 0}}).ok);
    GIANT_CHECK(f.run("move_cutscene_key", {{"name", "intro"}, {"t", 4}, {"to", 2}}).ok);
    GIANT_CHECK(f.cutscenes.cutscene().camera[1].t == 2.0 && near(f.cutscenes.time(), 2.0));
}
