// The Timeline panel's logic (cutscene piece 2): a cutscene laid out as rows,
// the ruler mapping seconds to pixels, the markers drawn (culled to the view,
// one a pixel column) and hit, the edits it runs as commands (one undo step
// each), show_timeline, and a preview ended with its panel, another scene or
// Play. At the caps: markers drawn bounded by the strip, a scrub re-played in
// place (how long they take is printed, not checked).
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
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, true, false, seen) && f.cutscenes.playing() && f.state.timeline_view.previewing);
    // Closed: stopped, the view handed back.
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, false, false, seen));
    GIANT_CHECK(!f.cutscenes.playing() && !f.state.timeline_view.previewing && f.state.camera.position == DVec3(100, 50, 100));
    GIANT_CHECK(f.cutscenes.poses().empty());

    // Another scene: stopped though the panel is open.
    GIANT_CHECK(f.run("show_timeline", {{"preview", true}}).ok && f.cutscenes.playing());
    ++f.state.scene_generation;
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, true, false, seen) && !f.cutscenes.playing() && seen == f.state.scene_generation);

    // Played on (speed 1): no longer the timeline's; closing the panel leaves it playing.
    GIANT_CHECK(f.run("show_timeline", {{"preview", true}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 4}}).ok);
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, false, seen) && f.cutscenes.playing() && !f.state.timeline_view.previewing);
    // A play at speed 0 the AI made itself is not the timeline's either.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 4}, {"speed", 0}}).ok);
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, false, seen) && f.cutscenes.playing());
    GIANT_CHECK(f.run("stop_cutscene").ok);
}

GIANT_TEST("timeline at the caps: a row draws no more markers than the strip has pixel columns, never grows its list; a scrub re-plays in place") {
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
    // Narrower than a row has markers: one a pixel column at most, every row (1024 camera keys over 400 px).
    r.width = 400.0f;
    r.fit(huge.seconds);
    for (const TimelineRow& row : rows.rows) {
        visible_timeline_markers(row, r, 5.0f, shown);
        GIANT_CHECK(shown.size() <= static_cast<usize>(r.width) + 2 * 5 + 1);
        for (usize i = 1; i < shown.size(); ++i) GIANT_CHECK(std::floor(r.x_of(row.times[shown[i]])) > std::floor(r.x_of(row.times[shown[i - 1]])));
    }
    visible_timeline_markers(rows.rows[0], r, 5.0f, shown);
    GIANT_CHECK(shown.size() > 300);
    GIANT_CHECK(shown.capacity() == 4096); // (nothing grown on a frame)
    // A list with less room than the strip has columns (an 8K strip over a list made for less): filled
    // to its room, never grown.
    std::vector<u32> small;
    small.reserve(100);
    const usize room = small.capacity();
    r.width = 7680.0f;
    r.fit(huge.seconds);
    visible_timeline_markers(rows.rows[0], r, 5.0f, small);
    GIANT_CHECK(small.size() == room && small.capacity() == room && small.front() == 0);
    // Built again only when asked: the same storage (nothing allocated for the times).
    const double* camera_times = rows.rows[0].times.data();
    build_timeline_rows(huge, f.state.scene, rows);
    GIANT_CHECK(rows.rows[0].times.data() == camera_times && rows.rows.size() == 67);
    // A scrub: the cutscene held at a time a frame. The first play copies it and poses its 64
    // entities; each scrub after re-plays the copy in place (no copy, its entities never let go:
    // none to draw again, only moved).
    GIANT_CHECK(f.run("play_cutscene", {{"name", "huge"}, {"from", 0}, {"speed", 0}, {"lock_player", false}}).ok);
    GIANT_CHECK(f.cutscenes.redraw().size() == 64 && f.cutscenes.poses().size() == 64);
    f.cutscenes.clear_moved();
    const u64 serial = f.cutscenes.serial();
    constexpr int k_scrubs = 20;
    t0 = Clock::now();
    for (int i = 1; i <= k_scrubs; ++i) GIANT_CHECK(f.run("play_cutscene", {{"name", "huge"}, {"from", i * 10.0}, {"speed", 0}, {"lock_player", false}}).ok);
    const double scrub_us = micros(Clock::now() - t0) / k_scrubs;
    GIANT_CHECK(f.cutscenes.redraw().empty() && f.cutscenes.poses().size() == 64);
    GIANT_CHECK(f.cutscenes.serial() == serial + k_scrubs && near(f.cutscenes.time(), k_scrubs * 10.0) && !f.cutscenes.lock_player());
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
    r = f.run("move_cutscene_event", {{"name", "intro"}, {"sound_event", 0}, {"to", 5}});
    GIANT_CHECK(r.ok && r.value["sound_event"] == 1 && f.cutscene().sounds[1].sound == "hello" && f.cutscene().sounds[1].t == 5.0);
    r = f.run("move_cutscene_event", {{"name", "intro"}, {"clip_event", 1}, {"to", 0}});
    GIANT_CHECK(r.ok && r.value["clip_event"] == 0 && f.cutscene().clips[0].clip == "sit");
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip_event", 2}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip_event", 0}, {"sound_event", 0}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip_event", 0}, {"to", 11}}).ok);
    GIANT_CHECK(f.run("remove_cutscene_event", {{"name", "intro"}, {"sound_event", 0}}).ok && f.cutscene().sounds.size() == 1 &&
                f.cutscene().sounds[0].sound == "hello");
    GIANT_CHECK(!f.run("remove_cutscene_event", {{"name", "intro"}, {"sound_event", 1}}).ok);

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

GIANT_TEST("cutscene small edits undo by what changed: undo and redo exact, the one playing follows each, cutscene_edits counted") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    // Two events at one time, so an event's place among equals matters.
    GIANT_CHECK(f.run("add_cutscene_event", {{"name", "intro"}, {"t", 3}, {"sound", "later"}, {"at", {0, 0, 0}}}).ok);
    const world::Cutscene original = f.cutscene();
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 2}, {"speed", 0}}).ok);
    const usize history = f.commands.undo_names().size();
    const auto playing_matches = [&] { return f.cutscenes.playing() && f.cutscenes.cutscene() == f.cutscene(); };

    // Each edit, then undone and redone: the scene's cutscene exactly as before and after, the copy playing with it.
    struct Step {
        const char* command;
        Json args;
    };
    const std::vector<Step> steps = {
        {"move_cutscene_key", {{"name", "intro"}, {"t", 4}, {"to", 8.5}}},
        {"move_cutscene_key", {{"name", "intro"}, {"track", 0}, {"t", 1}, {"to", 9.5}}},
        {"move_cutscene_event", {{"name", "intro"}, {"sound_event", 1}, {"to", 0.5}}}, // ("later", after "hello" at 3: back there undone)
        {"move_cutscene_event", {{"name", "intro"}, {"clip_event", 0}, {"to", 6}}},     // (after "sit" at 6)
        {"remove_cutscene_event", {{"name", "intro"}, {"sound_event", 1}}},
        {"remove_cutscene_event", {{"name", "intro"}, {"clip_event", 0}}},
        {"change_cutscene", {{"name", "intro"}, {"seconds", 12}, {"end", "hold"}}},
        {"add_cutscene_event", {{"name", "intro"}, {"t", 11}, {"clip", "bow"}, {"entity", a}, {"loop", false}}},
    };
    std::vector<world::Cutscene> after;
    for (const Step& step : steps) {
        const world::Cutscene before = f.cutscene();
        const u64 edits = f.state.cutscene_edits;
        const ai::CommandResult r = f.run(step.command, step.args);
        GIANT_CHECK(r.ok);
        if (!r.ok) std::fprintf(stderr, "    %s: %s\n", step.command, r.error.c_str());
        GIANT_CHECK(!(f.cutscene() == before) && f.state.cutscene_edits == edits + 1 && playing_matches());
        const world::Cutscene done = f.cutscene();
        GIANT_CHECK(f.run("undo").ok && f.cutscene() == before && f.state.cutscene_edits == edits + 2 && playing_matches());
        GIANT_CHECK(f.run("redo").ok && f.cutscene() == done && f.state.cutscene_edits == edits + 3 && playing_matches());
        after.push_back(done);
    }
    GIANT_CHECK(f.commands.undo_names().size() == history + steps.size());
    GIANT_CHECK(f.cutscene().clips.back().clip == "bow" && !f.cutscene().clips.back().loop && f.cutscene().end == world::CutsceneEnd::hold);
    // All undone, newest first: back to where it started, step by step; all redone again.
    for (usize i = steps.size(); i-- > 0;) {
        GIANT_CHECK(f.cutscene() == after[i]);
        GIANT_CHECK(f.run("undo").ok);
    }
    GIANT_CHECK(f.cutscene() == original && playing_matches());
    for (usize i = 0; i < steps.size(); ++i) {
        GIANT_CHECK(f.run("redo").ok && f.cutscene() == after[i]);
    }
    // A length undone past the time it plays at: the one playing kept within it.
    GIANT_CHECK(f.run("show_timeline", {{"name", "intro"}, {"time", 11.5}, {"preview", true}}).ok && near(f.cutscenes.time(), 11.5));
    for (usize i = 0; i < steps.size(); ++i) GIANT_CHECK(f.run("undo").ok);
    GIANT_CHECK(f.cutscene() == original && f.cutscenes.time() <= 10.0 && playing_matches());
}

GIANT_TEST("cutscene small edits refuse doing nothing: no change_cutscene fields, a key or event moved onto its own time") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    const usize history = f.commands.undo_names().size();
    ai::CommandResult r = f.run("change_cutscene", {{"name", "intro"}});
    GIANT_CHECK(!r.ok && r.error.find("nothing") != std::string::npos);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"t", 4}, {"to", 4}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"t", 4}, {"to", 4.0000005}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_key", {{"name", "intro"}, {"entity", a}, {"t", 1}, {"to", 1}}).ok);
    GIANT_CHECK(!f.run("move_cutscene_event", {{"name", "intro"}, {"clip_event", 1}, {"to", 6}}).ok);
    // The same length and end again: done, nothing changed, no undo step.
    r = f.run("change_cutscene", {{"name", "intro"}, {"seconds", 10}, {"end", "stop"}});
    GIANT_CHECK(r.ok && r.value["changed"] == false);
    GIANT_CHECK(f.commands.undo_names().size() == history);
}

GIANT_TEST("add_cutscene_event: a clip or a sound at a time, checked as set_cutscene's, one undo step, the one playing follows") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 1}, {"speed", 0}}).ok);
    // A clip after those at its time; its place returned.
    ai::CommandResult r = f.run("add_cutscene_event", {{"name", "intro"}, {"t", 2}, {"clip", "jump"}, {"entity", a}, {"speed", 2}});
    GIANT_CHECK(r.ok && r.value["clip_event"] == 1 && r.value["clips"] == 3);
    GIANT_CHECK(f.cutscene().clips[1].clip == "jump" && f.cutscene().clips[1].speed == 2.0f && f.cutscene().clips[1].loop &&
                f.cutscene().clips[0].clip == "wave");
    GIANT_CHECK(f.cutscenes.cutscene().clips.size() == 3);
    // A sound said by an entity, or made at a point.
    r = f.run("add_cutscene_event", {{"name", "intro"}, {"t", 0}, {"sound", "hey"}, {"entity", b}, {"loudness", 2}, {"rate", 1.5}});
    GIANT_CHECK(r.ok && r.value["sound_event"] == 0 && f.cutscene().sounds[0].entity == b && f.cutscene().sounds[0].rate == 1.5f);
    r = f.run("add_cutscene_event", {{"name", "intro"}, {"t", 10}, {"sound", "end"}, {"at", {1, 2, 3}}});
    GIANT_CHECK(r.ok && r.value["sound_event"] == 3 && f.cutscene().sounds[3].at == DVec3(1, 2, 3));
    const world::Cutscene made = f.cutscene();
    // Refused, nothing changed: neither or both kinds, a clip with no entity, a missing entity, a sound with
    // both entity and at or neither, a clip's field on a sound and the other way, past its end, no such cutscene.
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"clip", "x"}, {"sound", "y"}, {"entity", a}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"clip", "x"}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"clip", "x"}, {"entity", 999999}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"sound", "x"}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"sound", "x"}, {"entity", a}, {"at", {0, 0, 0}}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"sound", "x"}, {"entity", a}, {"loop", true}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 1}, {"clip", "x"}, {"entity", a}, {"rate", 1}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "intro"}, {"t", 10.5}, {"clip", "x"}, {"entity", a}}).ok);
    GIANT_CHECK(!f.run("add_cutscene_event", {{"name", "nope"}, {"t", 1}, {"clip", "x"}, {"entity", a}}).ok);
    GIANT_CHECK(f.cutscene() == made);
    // Undone: out again (the copy playing too); redone: back in its place.
    GIANT_CHECK(f.run("undo").ok && f.cutscene().sounds.size() == 3 && f.cutscenes.cutscene().sounds.size() == 3);
    GIANT_CHECK(f.run("redo").ok && f.cutscene() == made && f.cutscenes.cutscene() == made);
    // At the cap: refused.
    world::Cutscene& full = f.state.scene.cutscenes[0];
    while (full.clips.size() < world::k_max_cutscene_events) full.clips.push_back({10.0, a, "pad"});
    ++f.state.cutscene_edits;
    r = f.run("add_cutscene_event", {{"name", "intro"}, {"t", 10}, {"clip", "x"}, {"entity", a}});
    GIANT_CHECK(!r.ok && r.error.find("at most") != std::string::npos);
}

GIANT_TEST("timeline preview: only the play it started is its own (serial); Play ends it; previews do not hold the player") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    u64 seen = f.state.scene_generation;
    // A preview neither locks the player (it would hold them still in Play) nor is anything to skip.
    const u64 serial = f.cutscenes.serial();
    GIANT_CHECK(f.run("show_timeline", {{"name", "intro"}, {"time", 2}, {"preview", true}}).ok);
    GIANT_CHECK(f.cutscenes.serial() == serial + 1 && f.state.timeline_view.preview_serial == f.cutscenes.serial());
    GIANT_CHECK(!f.cutscenes.lock_player() && !f.cutscenes.locks_player() && !f.cutscenes.skippable());
    GIANT_CHECK(timeline_holds_preview(f.state));
    // Editor Play starts: the preview ends, though the panel is open.
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, true, true, seen) && !f.cutscenes.playing() && !f.state.timeline_view.previewing);
    // The AI plays the same cutscene at speed 0 after the timeline's preview: a new play, not the timeline's.
    GIANT_CHECK(f.run("show_timeline", {{"preview", true}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 3}, {"speed", 0}}).ok);
    GIANT_CHECK(!timeline_holds_preview(f.state));
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, true, seen) && f.cutscenes.playing() && !f.state.timeline_view.previewing);
    GIANT_CHECK(f.cutscenes.lock_player()); // (the AI's own: play_cutscene's default)
    GIANT_CHECK(f.run("stop_cutscene").ok);
}

GIANT_TEST("timeline pause in Play: a game's play paused is not taken as the preview, so it is not stopped") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    u64 seen = f.state.scene_generation;
    f.state.timeline_view.cutscene = "intro";
    // In Play: a play paused by the timeline (speed 0, as it was played) stays the game's.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 2}, {"speed", 0}, {"lock_player", false}}).ok);
    GIANT_CHECK(!adopt_timeline_preview(f.state, true) && !f.state.timeline_view.previewing);
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, true, true, seen) && f.cutscenes.playing());
    // Holding the player still: not the timeline's either, in Play or not.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 2}, {"speed", 0}}).ok && f.cutscenes.lock_player());
    GIANT_CHECK(!adopt_timeline_preview(f.state, false) && !timeline_holds_preview(f.state));
    GIANT_CHECK(!settle_timeline_preview(f.state, f.commands, false, false, seen) && f.cutscenes.playing());
    // Out of Play, a scrub's hold (no lock) is the preview, ended with the panel.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 3}, {"speed", 0}, {"lock_player", false}}).ok);
    GIANT_CHECK(adopt_timeline_preview(f.state, false) && timeline_holds_preview(f.state));
    GIANT_CHECK(settle_timeline_preview(f.state, f.commands, false, false, seen) && !f.cutscenes.playing());
}

GIANT_TEST("cutscene held: flying the camera takes it from the preview (its entities still posed) until it is played again") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    Json cut = scene_cut(a, b);
    for (Json& k : cut["camera"]) k["vertical_fov_degrees"] = 40;
    GIANT_CHECK(f.run("set_cutscene", cut).ok);
    f.state.camera = {};
    f.state.camera.position = {100, 50, 100};
    f.state.camera.yaw_degrees = 33.0f;
    const float own_fov = f.state.camera.vertical_fov_degrees;
    // Playing on (speed 1): the camera is not given up.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "intro"}, {"from", 1}}).ok);
    GIANT_CHECK(!f.cutscenes.camera_yields());
    f.cutscenes.give_up_camera();
    GIANT_CHECK(!f.cutscenes.camera_given_up() && f.cutscenes.drives_camera());
    // Held (a scrub): the person flies, the camera is theirs; the entities stay posed; the fov still keyed.
    GIANT_CHECK(f.run("show_timeline", {{"name", "intro"}, {"time", 2.5}, {"preview", true}}).ok);
    GIANT_CHECK(f.cutscenes.camera_yields() && near(f.state.camera.position.x, world::sample_camera(f.cutscene().camera, 2.5).position.x));
    f.cutscenes.give_up_camera();
    GIANT_CHECK(f.cutscenes.camera_given_up() && !f.cutscenes.drives_camera() && !f.cutscenes.locks_player());
    f.state.camera.position = {7, 8, 9}; // (flown)
    f.state.camera.yaw_degrees = 12.0f;
    f.cutscenes.update(f.state.scene, 0.1);
    f.cutscenes.apply_camera(f.state.camera);
    GIANT_CHECK(f.state.camera.position == DVec3(7, 8, 9) && f.state.camera.yaw_degrees == 12.0f && f.state.camera.vertical_fov_degrees == 40.0f);
    GIANT_CHECK(f.cutscenes.poses().contains(a) && f.cutscenes.playing() && timeline_holds_preview(f.state));
    ai::CommandResult r = f.run("get_cutscene_state");
    GIANT_CHECK(r.ok && r.value["camera_given_up"] == true && r.value["drives_camera"] == false);
    // Key camera here: keyed from where it was flown to (the preview did not move it back).
    GIANT_CHECK(f.run("key_camera_here", {{"name", "intro"}, {"t", 2.5}}).ok);
    const world::CameraKey& keyed = f.cutscene().camera[1];
    GIANT_CHECK(keyed.t == 2.5 && keyed.position == DVec3(7, 8, 9) && keyed.yaw_degrees == 12.0f);
    f.cutscenes.apply_camera(f.state.camera);
    GIANT_CHECK(f.state.camera.position == DVec3(7, 8, 9) && f.cutscenes.camera_given_up()); // (an edit does not take it back)
    // Scrubbed again: the preview has the camera again.
    GIANT_CHECK(f.run("show_timeline", {{"time", 4}}).ok);
    GIANT_CHECK(!f.cutscenes.camera_given_up() && f.cutscenes.drives_camera() &&
                near(f.state.camera.position.x, world::sample_camera(f.cutscene().camera, 4.0).position.x));
    // Given up and stopped: the camera stays where it was flown (theirs), the fov handed back.
    f.cutscenes.give_up_camera();
    f.state.camera.position = {1, 1, 1};
    GIANT_CHECK(f.run("show_timeline", {{"preview", false}}).ok);
    GIANT_CHECK(f.state.camera.position == DVec3(1, 1, 1) && f.state.camera.vertical_fov_degrees == own_fov);
}

GIANT_TEST("timeline snapping: frames, the playhead and other markers within reach; Alt to the millisecond; frame steps") {
    TimelineRows rows;
    rows.rows.resize(3);
    rows.rows[0].kind = TimelineRowKind::camera;
    rows.rows[0].times = {0.0, 1.0, 2.0};
    rows.rows[1].kind = TimelineRowKind::clips;
    rows.rows[1].times = {0.5, 1.51, 3.0};
    rows.rows[2].kind = TimelineRowKind::sounds;
    rows.rows[2].times = {2.98};
    TimelineSnap snap;
    snap.fps = 30.0;
    snap.pixels_per_second = 100.0; // 6 px reach: 0.06 s
    snap.playhead = 4.0;
    // Nothing near: the nearest frame.
    GIANT_CHECK(near(snap_timeline_time(4.52, rows, 0, 1, snap, 10.0), 136.0 / 30.0));
    GIANT_CHECK(near(snap_timeline_time(0.3, rows, 2, 0, snap, 10.0), 0.3) && near(snap_timeline_time(0.31, rows, 2, 0, snap, 10.0), 9.0 / 30.0));
    // The playhead within reach.
    GIANT_CHECK(near(snap_timeline_time(4.04, rows, 0, 1, snap, 10.0), 4.0));
    // Another row's marker within reach (the camera key dragged near a clip): onto it, not a frame.
    GIANT_CHECK(near(snap_timeline_time(1.53, rows, 0, 1, snap, 10.0), 1.51));
    // Its own row's keys are not targets (a key cannot go onto another); its own row's events are.
    GIANT_CHECK(near(snap_timeline_time(1.97, rows, 0, 1, snap, 10.0), 59.0 / 30.0));
    GIANT_CHECK(near(snap_timeline_time(1.02, rows, 1, 1, snap, 10.0), 1.0)); // (the clip at 1.51 dragged near the camera key at 1)
    GIANT_CHECK(near(snap_timeline_time(0.53, rows, 1, 1, snap, 10.0), 0.5)); // (onto another clip)
    // The nearest of several within reach.
    GIANT_CHECK(near(snap_timeline_time(2.995, rows, 1, 0, snap, 10.0), 3.0) && near(snap_timeline_time(2.985, rows, 1, 0, snap, 10.0), 2.98));
    // The dragged marker itself is no target.
    GIANT_CHECK(near(snap_timeline_time(1.52, rows, 1, 1, snap, 10.0), 46.0 / 30.0));
    // The playhead where the dragged marker starts (a press puts it there) does not hold the drag.
    snap.playhead = 1.51;
    GIANT_CHECK(near(snap_timeline_time(1.56, rows, 1, 1, snap, 10.0), 47.0 / 30.0));
    snap.playhead = 4.0;
    // A length not whole frames: its end reached, snapped or scrubbed.
    GIANT_CHECK(snap_timeline_time(10.009, rows, 0, 1, snap, 10.01) == 10.01 && timeline_frame_time(10.01, 30.0, true, 10.01) == 10.01);
    GIANT_CHECK(timeline_frame_time(10.008, 30.0, true, 10.01) == 10.01 && near(timeline_frame_time(10.004, 30.0, true, 10.01), 10.0));
    // Off (Alt): the millisecond. Kept within the cutscene.
    snap.on = false;
    GIANT_CHECK(near(snap_timeline_time(4.0404, rows, 0, 1, snap, 10.0), 4.04, 1e-9));
    GIANT_CHECK(snap_timeline_time(12.0, rows, 0, 1, snap, 10.0) == 10.0 && snap_timeline_time(-1.0, rows, 0, 1, snap, 10.0) == 0.0);
    GIANT_CHECK(snap_timeline_time(std::nan(""), rows, 0, 1, snap, 10.0) == 0.0);
    // Frame times (the scrub's), and steps: a time on a frame goes a whole frame; between frames, to the next one.
    GIANT_CHECK(near(timeline_frame_time(1.01, 24.0, true, 10.0), 1.0) && near(timeline_frame_time(1.0123, 24.0, false, 10.0), 1.012, 1e-9));
    GIANT_CHECK(near(timeline_step_frame(1.0, 30.0, 1, 10.0), 31.0 / 30.0) && near(timeline_step_frame(1.0, 30.0, -1, 10.0), 29.0 / 30.0));
    GIANT_CHECK(near(timeline_step_frame(1.01, 30.0, 1, 10.0), 31.0 / 30.0) && near(timeline_step_frame(1.01, 30.0, -1, 10.0), 1.0));
    GIANT_CHECK(timeline_step_frame(0.0, 60.0, -1, 10.0) == 0.0 && timeline_step_frame(10.0, 60.0, 1, 10.0) == 10.0);
    // A time a hair off a frame (as summed steps leave it) is on it.
    double t = 0.0;
    for (int i = 0; i < 90; ++i) t = timeline_step_frame(t, 30.0, 1, 10.0);
    GIANT_CHECK(near(t, 3.0, 1e-9));
}

GIANT_TEST("timeline key inspector: a key's position and ease set by set_cutscene_key at its time; events and nothing refused") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    std::string why;
    TimelineKeyChange change;
    change.position = DVec3(1, 2, 3);
    std::optional<TimelineEdit> edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && std::string(edit->command) == "set_cutscene_key" && edit->args["t"] == 4.0 && !edit->args.contains("track"));
    GIANT_CHECK(f.run(*edit).ok && f.cutscene().camera[1].position == DVec3(1, 2, 3) && f.cutscene().camera.size() == 3);
    change = {};
    change.ease = world::CutsceneEase::smooth;
    edit = change_timeline_key(f.cutscene(), {TimelineRowKind::track, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["track"] == 0 && edit->args["t"] == 9.0 && !edit->args.contains("position"));
    GIANT_CHECK(f.run(*edit).ok && f.cutscene().tracks[0].keys[1].ease == world::CutsceneEase::smooth &&
                f.cutscene().tracks[0].keys[1].position == DVec3(9, 0, 0));
    GIANT_CHECK(!change_timeline_key(f.cutscene(), {TimelineRowKind::clips, 0, 0}, change, why) && !why.empty());
    GIANT_CHECK(!change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, TimelineKeyChange{}, why));
    GIANT_CHECK(!change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 9}, change, why));
    // Undoable, one step each.
    GIANT_CHECK(f.run("undo").ok && f.cutscene().tracks[0].keys[1].ease == world::CutsceneEase::linear);
}

GIANT_TEST("timeline key inspector: a camera key looks at the selected entity, or is cleared (set_cutscene_key look_at)") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    std::string why;
    TimelineKeyChange change;
    change.look_at = world::CameraLook{world::CameraLook::Kind::entity, b, {}, std::nullopt};
    std::optional<TimelineEdit> edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["look_at"] == b && !edit->args.contains("position") && !edit->args.contains("ease"));
    GIANT_CHECK(f.run(*edit).ok && f.cutscene().camera[1].look_at.entity == b);
    change.look_at = world::CameraLook{};
    edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["look_at"].is_null());
    GIANT_CHECK(f.run(*edit).ok && !f.cutscene().camera[1].look_at.on());
    change.look_at = world::CameraLook{world::CameraLook::Kind::point, 0, {1, 2, 3}, std::nullopt};
    edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["look_at"] == Json::array({1.0, 2.0, 3.0}) && f.run(*edit).ok);
    GIANT_CHECK(f.cutscene().camera[1].look_at.point == DVec3(1, 2, 3));
    // Only a camera key looks at something.
    GIANT_CHECK(!change_timeline_key(f.cutscene(), {TimelineRowKind::track, 0, 1}, change, why) && why.find("camera") != std::string::npos);
    GIANT_CHECK(f.run("undo").ok && !f.cutscene().camera[1].look_at.on());
    // Own view (the cutscene's look_at not turning it), and an entity with an offset, sent as the command takes them.
    change.look_at = world::CameraLook{world::CameraLook::Kind::own, 0, {}, std::nullopt};
    edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["look_at"] == "own" && f.run(*edit).ok);
    GIANT_CHECK(f.cutscene().camera[1].look_at.kind == world::CameraLook::Kind::own);
    change.look_at = world::CameraLook{world::CameraLook::Kind::entity, b, {}, DVec3{0, 1.5, 0}};
    edit = change_timeline_key(f.cutscene(), {TimelineRowKind::camera, 0, 1}, change, why);
    GIANT_CHECK(edit && edit->args["look_at"] == Json({{"entity", b}, {"offset", {0.0, 1.5, 0.0}}}) && f.run(*edit).ok);
    GIANT_CHECK(f.cutscene().camera[1].look_at == *change.look_at);
}

GIANT_TEST("timeline multi-select: markers named as the commands take them; many moved, taken out, boxed, copied and pasted") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0}, "hero");
    const world::EntityId b = f.entity({0, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", scene_cut(a, b)).ok);
    std::string why;
    // Named and read back, each of the four forms.
    for (const TimelineMarker m : {TimelineMarker{TimelineRowKind::camera, 0, 2}, TimelineMarker{TimelineRowKind::track, 1, 0},
                                   TimelineMarker{TimelineRowKind::clips, 0, 1}, TimelineMarker{TimelineRowKind::sounds, 0, 0}}) {
        GIANT_CHECK(timeline_marker_from(timeline_marker_json(m)) == m);
    }
    GIANT_CHECK(!timeline_marker_from(Json{{"track", 1}}) && !timeline_marker_from(Json::array()) && !timeline_marker_from(Json{{"camera_key", -1}}));

    TimelineRows rows;
    build_timeline_rows(f.cutscene(), f.state.scene, rows);
    GIANT_CHECK(all_timeline_markers(rows).size() == rows.markers && rows.markers == 3 + 2 + 1 + 2 + 2);
    // A box over the camera and the first track's rows from 0.5 to 4 s: camera keys at 0 left out, at 4 in; the track's key at 1.
    const std::vector<TimelineMarker> boxed = timeline_markers_within(rows, 0, 1, 4.0, 0.5);
    GIANT_CHECK(boxed.size() == 2 && boxed[0] == TimelineMarker({TimelineRowKind::camera, 0, 1}) &&
                boxed[1] == TimelineMarker({TimelineRowKind::track, 0, 0}));
    GIANT_CHECK(timeline_markers_within(rows, 2, 99, 0.0, 10.0).size() == 1 + 2 + 2); // (past the last row: kept within)

    // The boxed ones moved 2 s on, one undo step.
    std::optional<TimelineEdit> edit = shift_timeline_markers(f.cutscene(), boxed, 2.0, why);
    GIANT_CHECK(edit && std::string(edit->command) == "edit_cutscene_markers");
    ai::CommandResult r = f.run(*edit);
    GIANT_CHECK(r.ok && times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 6, 10}) &&
                times(f.cutscene(), TimelineRowKind::track, 0) == std::vector<double>({3, 9}));
    GIANT_CHECK(r.value["markers"].size() == 2 && timeline_marker_from(r.value["markers"][1]) == TimelineMarker({TimelineRowKind::track, 0, 0}));
    GIANT_CHECK(f.run("undo").ok && times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 4, 10}));
    // Gone, or none: refused before any command.
    GIANT_CHECK(!shift_timeline_markers(f.cutscene(), {}, 1.0, why) && !why.empty());
    GIANT_CHECK(!shift_timeline_markers(f.cutscene(), {{TimelineRowKind::camera, 0, 9}}, 1.0, why));
    GIANT_CHECK(!shift_timeline_markers(f.cutscene(), boxed, std::nan(""), why));
    // Taken out together: the second track's only key (its track goes) and both sounds.
    edit = remove_timeline_markers(f.cutscene(),
                                   {{TimelineRowKind::track, 1, 0}, {TimelineRowKind::sounds, 0, 0}, {TimelineRowKind::sounds, 0, 1}}, why);
    GIANT_CHECK(edit && f.run(*edit).ok && f.cutscene().tracks.size() == 1 && f.cutscene().sounds.empty());
    GIANT_CHECK(f.run("undo").ok && f.cutscene().tracks.size() == 2 && f.cutscene().sounds.size() == 2);

    // Copied as text (as the clipboard holds it) and pasted at 6 s: the keys and clip put in after.
    Json list = Json::array();
    for (const TimelineMarker& m : boxed) list.push_back(timeline_marker_json(m));
    list.push_back(timeline_marker_json({TimelineRowKind::clips, 0, 0}));
    r = f.run("copy_cutscene_markers", {{"name", "intro"}, {"markers", list}});
    GIANT_CHECK(r.ok);
    const Json text = Json::parse(r.value["copied"].dump()); // (through the clipboard)
    r = f.run("paste_cutscene_markers", {{"name", "intro"}, {"at", 6.0}, {"markers", text}});
    GIANT_CHECK(r.ok && r.value["markers"].size() == 3);
    // Camera key copied at 4 lands at 6 + 3 = 9; the track's at 1 lands at 6 (+0); the clip at 2 at 7.
    GIANT_CHECK(times(f.cutscene(), TimelineRowKind::camera) == std::vector<double>({0, 4, 9, 10}));
    GIANT_CHECK(times(f.cutscene(), TimelineRowKind::track, 0) == std::vector<double>({1, 6, 9}));
    GIANT_CHECK(times(f.cutscene(), TimelineRowKind::clips) == std::vector<double>({2, 6, 7}));
    for (const Json& j : r.value["markers"]) GIANT_CHECK(timeline_marker_from(j) && timeline_marker_time(f.cutscene(), *timeline_marker_from(j)));
}
