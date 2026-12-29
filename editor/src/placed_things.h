// Things that have a place in the world but are not entities: trigger zones,
// sounds, reverb and look zones, use points, camera rigs, ways for walkers,
// people's places, roads, weather zones. Each kind of them is registered once
// and then has everything an entity has: rows in the Outliner under its group,
// an entry in + Add, a marker in the viewport that can be clicked, its outline
// and the move, turn and size handles while picked, its settings in Details,
// and Delete, F and Ctrl+D. A system never makes a list of placed things on a
// panel of its own.
//
//   PlacedKind k;
//   k.kind = "sound";  k.title = "Sound";  k.group = "Sounds";  k.icon = icons::volume_2;
//   k.about = "A sound played round and round from a place.";
//   k.count = [&state] { return state.scene.sound_emitters.size(); };
//   k.row = [&state](usize i) { ... return PlacedRow{e.name, e.position, e.playing}; };
//   k.fields = [&state](usize i) { return ai::Json{{"position", ...}, {"loudness", ...}}; };
//   k.shape = [&state](usize i) { return PlacedShape::ball(e.position, 2.0f * e.reach); };
//   k.set = "set_sound_emitter";  k.remove = "remove_sound_emitter";
//   k.fresh = [](const DVec3& at) { return ai::Json{{"position", ...}, {"sound", "tone"}}; };
//   state.placed.add(std::move(k));
//
// Its settings are the `set` command's own arguments, drawn by themselves
// from its schema (ui/command_form.h). A system that wants them its own way
// adds cards (add_card), naming in `covers` the fields they show, and the rest
// stay in the automatic one:
//
//   state.placed.add_card("road", {.title = "Wear and weather", .icon = icons::droplet, .settings = {"Wetness"},
//                                  .covers = {"wetness"}, .draw = [](const PlacedItem& road, DetailsEdit& edit) {...}});
//
// A thing is known by its name, unique in its kind (what its commands take).
// A thing made of points (a road, a link between two spots) gives them as
// `parts`: each has a handle of its own, picked with a click, moved by
// `move_part`, taken out by `remove_part`. What is picked is view state
// (EditorState::placed_pick, select_placed): not undoable, and never at the
// same time as an entity. Everything changes only through commands (rule 7).
#pragma once

#include "details_cards.h"
#include "ui/theme_settings.h"

#include "giant/ai/json.h"
#include "giant/core/math.h"
#include "giant/core/types.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

struct EditorState;
struct Ray; // viewport_pick.h

// One thing's line in the Outliner. Asked for the rows in sight each frame: cheap.
struct PlacedRow {
    std::string_view name{};    // (alive until the scene changes)
    std::optional<DVec3> at{};  // where its marker stands; none for one with no place of its own (a camera that follows)
    bool on = true;           // false: dimmed (kept but off)
};

// What the viewport draws round a picked (or pointed at) thing.
struct PlacedShape {
    enum class Form : u8 { none, box, ball, line, ring };
    Form form = Form::none;
    DVec3 at{};
    Vec3 size{};               // a box's sides; a ball's or a ring's width in x
    float yaw_degrees = 0.0f;  // a box turned about up; with `faces`, the way it looks
    bool faces = false;        // an arrow from its middle along its yaw (a place's front, a camera)
    float pitch_degrees = 0.0f;
    std::vector<DVec3> points{}; // a line's

    static PlacedShape box(const DVec3& at, const Vec3& size, float yaw_degrees = 0.0f) { return {Form::box, at, size, yaw_degrees}; }
    static PlacedShape ball(const DVec3& at, float across) { return {Form::ball, at, Vec3{across, across, across}}; }
    static PlacedShape ring(const DVec3& at, float across) { return {Form::ring, at, Vec3{across, across, across}}; }
    static PlacedShape line(std::vector<DVec3> points) {
        PlacedShape s;
        s.form = Form::line;
        s.points = std::move(points);
        return s;
    }
};

// The size of a round thing (a ball, a ring: one width) whose scale handle was dragged from `from` to `to`:
// all three sides as the side that changed most, so its command never has to guess which was meant.
Vec3 sized_alike(const Vec3& from, const Vec3& to);

// What a click met of a kind's things (PlacedKind::hit).
struct PlacedHit {
    usize index = 0;
    std::optional<usize> part{}; // the point of it nearest the click, when that one should take the handle
    double distance = 0.0;       // along the ray, metres
};

// A command to run, with its arguments.
struct PlacedCommand {
    std::string command;
    ai::Json args = ai::Json::object();
};

// The thing a card draws.
struct PlacedItem {
    std::string_view kind;
    const std::string& name;
    usize index;            // in its kind (count, row, fields)
    const ai::Json& fields; // its settings now (PlacedKind::fields)
    std::optional<usize> part; // the picked point of it, for settings of a point's own (a river's width there)
};

// A card of a kind's settings. DetailsEdit::set runs the kind's `set` command
// on the thing with one field; run, any command. A control dragged is one undo step.
struct PlacedCard {
    std::string title{}; // unique in its kind
    const char* icon = "";
    std::string about{};
    std::vector<std::string> settings{}; // its settings' names, for Find a setting
    std::vector<std::string> covers{};   // the `set` command's fields it shows (left out of the automatic card)
    i32 order = 1000;
    std::function<bool(const PlacedItem&)> shows{}; // none: always
    std::function<void(const PlacedItem&, DetailsEdit&)> draw{};
};

struct PlacedKind {
    std::string kind;  // its name in commands ("trigger"), unique
    std::string title; // one of them ("Trigger"): + Add, a new one's name, the row's card
    std::string group; // its heading in the Outliner and in + Add ("Zones"); kinds may share one
    const char* icon = "";
    Rgb hue{0x8a, 0xb4, 0xf8}; // of its icon and marker (fitted to the theme)
    std::string about;
    i32 order = 1000; // of its group and in it

    std::function<usize()> count;
    std::function<PlacedRow(usize)> row;
    // Its settings now, named as the `set` command's arguments (with "position", "yaw" and "size"
    // where it takes them: the handles read those).
    std::function<ai::Json(usize)> fields;
    std::function<PlacedShape(usize)> shape; // optional
    // The nearest of them a ray meets within `max_distance`, for things picked by a click on themselves (a road's
    // surface, a pole) as well as on their marker. Asked once a click, not each frame. An entity in front of it
    // is picked instead; what else hides it (a hill) is this function's to see. Optional.
    std::function<std::optional<PlacedHit>(const Ray& ray, double max_distance)> hit;
    // False: far too many to list (the poles and signs along every road). No rows, no markers, not in + Add:
    // one is picked by a click on it (`hit`) or by select_placed, and then has its card and handles as any.
    bool listed = true;
    // Where the one of this name is, faster than going through every row (asked each frame for the picked one). Optional.
    std::function<std::optional<usize>(std::string_view name)> index_by_name;

    // The commands that change one and take one away; each takes the thing's name as `name`.
    std::string set;
    std::string remove;
    // Another's name for it, when they are called something else ("road" in set_road).
    std::string name_field = "name";
    // What `create` (empty: `set`) is given for a new one put at a point on the ground (the name is added).
    std::function<ai::Json(const DVec3&)> fresh;
    std::string create;
    // More entries of it in + Add, ready for one use (a trigger that is a checkpoint): "Checkpoint 1"...
    struct Ready {
        std::string title;
        const char* icon = "";
        std::string about;
        std::function<ai::Json(const DVec3&)> fresh;
    };
    std::vector<Ready> ready;
    // Whether something else than one of this kind has the name, where names are shared by several kinds (a lake
    // and a river are both water): a new one's and a copy's skip it. Optional.
    std::function<bool(std::string_view name)> name_taken;
    // Or: + Add starts something instead (a road's pen). Such a kind can be renamed with a `rename_field` and
    // copied with a `copy` only: without them its name is not written in and "Copy it" is greyed.
    std::function<void()> start;
    // Why another cannot be added now (a scene has one sea): its entry is greyed and says so. "": it can. Optional.
    std::function<std::string()> refuses;
    // The `set` command's field that gives it another name ("new_name"). None: it is made again under the
    // new name and the old one taken away (two undo steps).
    std::string rename_field;

    // The handles it takes: position (`fields`' "position"; one with parts has its handle on the picked
    // part), rotation ("yaw") and scale ("size").
    bool moves = true;
    bool turns = false;
    bool sizes = false;
    // False: this one has no handles though its kind has (a river that the ground's own steps make). Optional: all do.
    std::function<bool(usize)> movable;
    // For one that stands on an entity: what its "position" is when it should be at `at` (none: `at` itself).
    std::function<DVec3(usize, const DVec3& at)> local;

    // The points it is made of, if any, each with a handle.
    // A command given back empty runs nothing (a point that cannot go there).
    std::function<std::vector<DVec3>(usize)> parts;
    std::function<PlacedCommand(usize index, usize part, const DVec3& to)> move_part;
    std::function<PlacedCommand(usize index, usize part)> remove_part; // optional
    // A new point between two that follow each other (after `part`), at a place on the line: a small + there. Optional.
    std::function<PlacedCommand(usize index, usize part, const DVec3& at)> insert_part;
    // Its last point leads on to its first (a lake's shore): a + there too.
    bool closed = false;
    // Moves all of it by so many metres, for one with parts and no "position": the handle while no part is picked. Optional.
    std::function<PlacedCommand(usize index, const DVec3& by)> move_all;
    // For one too costly to change on every frame of a drag (a road presses the ground under it): its command runs
    // once, when the handle is let go. Meanwhile `moving` gives the shape to draw, for the thing (or its point
    // `part`) being at `to`; none: only the handle moves.
    bool on_release = false;
    std::function<PlacedShape(usize index, std::optional<usize> part, const DVec3& to)> moving;
    // Makes a copy `by` metres along, when its fields moved are not one (the name is filled in after). Optional; none given back: it cannot be copied.
    std::function<std::optional<PlacedCommand>(usize index, const DVec3& by)> copy;

    // The automatic card shows none of these.
    std::vector<std::string> hidden;
};

class PlacedThings {
public:
    // False (nothing added) for an empty or taken name, or one that cannot be listed or changed.
    bool add(PlacedKind kind);
    bool remove(std::string_view kind);
    // False when there is no such kind (cards may be added before their kind: kept), or the title is taken in it.
    bool add_card(std::string_view kind, PlacedCard card);

    const std::vector<PlacedKind>& kinds() const { return m_kinds; }
    const PlacedKind* find(std::string_view kind) const;
    // A kind's cards, by order then as added.
    std::vector<const PlacedCard*> cards(std::string_view kind) const;
    // The groups, by their first kind's order.
    std::vector<std::string> groups() const;
    usize total() const; // things of every listed kind

    static std::optional<usize> index_of(const PlacedKind& kind, std::string_view name);
    // "Trigger 3": the first free one (`title`: in place of the kind's).
    static std::string new_name(const PlacedKind& kind, std::string_view title = {}, usize first = 1);
    // A copy's: "Castle gate 2" of "Castle gate", "Trigger 4" of "Trigger 3".
    static std::string copy_name(const PlacedKind& kind, std::string_view name);
    // The command that makes a new one at `at`, or one of its `ready` ones (none: the kind starts something
    // of its own, or makes none).
    static std::optional<PlacedCommand> make_new(const PlacedKind& kind, const DVec3& at, const PlacedKind::Ready* ready = nullptr);
    // The command that makes a copy of one `by` metres along (none: it cannot be copied).
    // (Needs `fresh`, or a `copy` of its own.)
    static bool may_copy(const PlacedKind& kind) { return kind.fresh != nullptr || kind.copy != nullptr; }
    static std::optional<PlacedCommand> copy_of(const PlacedKind& kind, usize index, const DVec3& by);
    static PlacedCommand change(const PlacedKind& kind, std::string_view name, std::string_view field, ai::Json value);
    static PlacedCommand take_away(const PlacedKind& kind, std::string_view name);

private:
    struct Card {
        std::string kind;
        PlacedCard card;
    };
    std::vector<PlacedKind> m_kinds; // by order, then as added
    std::vector<Card> m_cards;
};

// What is picked, when it is not an entity.
struct PlacedPick {
    std::string kind{};
    std::string name{};
    std::optional<usize> part{}; // the point of it that has the handle
    mutable usize index = 0;     // where it was found last: looked at first (picked_placed is asked several times a frame)
    bool operator==(const PlacedPick& o) const { return kind == o.kind && name == o.name && part == o.part; }
};

// The picked thing's kind and where it is in it: none when nothing of the kind is there any more, or an
// entity is picked.
struct PlacedFound {
    const PlacedKind* kind = nullptr;
    usize index = 0;
};
std::optional<PlacedFound> picked_placed(const EditorState& state);
// A ball round a thing's shape, for the camera (none: it has no place).
struct PlacedReach {
    DVec3 centre;
    double radius = 1.0;
};
std::optional<PlacedReach> placed_reach(const PlacedKind& kind, usize index);
// The nearest thing of any kind a ray meets by its `hit`, within `max_distance`.
struct PlacedClick {
    PlacedPick pick{};
    double distance = 0.0;
};
std::optional<PlacedClick> hit_placed(const PlacedThings& placed, const Ray& ray, double max_distance);
// The points of a shape's outline as lines (pairs of points), at most a few hundred.
std::vector<std::pair<DVec3, DVec3>> outline_of(const PlacedShape& shape);

// The engine's own kinds (placed_kinds.cpp): triggers, use points, sounds, reverb and look zones, camera
// rigs, ways for walkers, people's places.
void add_engine_placed_kinds(EditorState& state);

} // namespace giant::editor
