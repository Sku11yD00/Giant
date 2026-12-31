// The engine's own kinds of placed things (placed_things.h): each its list in the scene, what its `set`
// command takes, and its outline. The settings are named as the command's arguments, so Details draws them.
#include "placed_things.h"

#include "editor_commands.h"
#include "ui/icons.h"

#include "giant/world/look_zone.h"
#include "giant/world/scene.h"
#include "giant/world/soundscape.h"

#include <cmath>

namespace giant::editor {

namespace {

using ai::Json;

Json triple(const DVec3& p) { return Json::array({p.x, p.y, p.z}); }
Json triple(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

Json actions(const std::vector<world::TriggerAction>& list) {
    Json out = Json::array();
    for (const world::TriggerAction& a : list) {
        Json args = Json::parse(a.args, nullptr, false);
        out.push_back({{"command", a.command}, {"args", args.is_object() ? std::move(args) : Json::object()}});
    }
    return out;
}

// A box standing on the ground at `at`.
Json box_on(const DVec3& at, float x, float y, float z) {
    return {{"position", triple(DVec3{at.x, at.y + static_cast<double>(y) * 0.5, at.z})}, {"size", Json::array({x, y, z})}};
}

// Where an entity is, as the scene puts it (none: not here).
std::optional<world::Transform> stands_on(const EditorState& state, u64 entity) {
    const world::Entity* e = state.scene.find(entity);
    return e != nullptr ? std::optional(e->transform) : std::nullopt;
}

constexpr Rgb k_zone{0xf5, 0xa5, 0x24}, k_sound{0x7a, 0xc7, 0xff}, k_look{0xc7, 0x9b, 0xff}, k_camera{0x8a, 0xb4, 0xf8},
    k_walk{0x5a, 0xd4, 0x6a}, k_people{0xff, 0x9e, 0x80};

PlacedKind triggers(EditorState& state) {
    const auto& list = state.scene.triggers;
    PlacedKind k;
    k.kind = "trigger";
    k.title = "Trigger";
    k.group = "Zones";
    k.order = 100;
    k.icon = icons::zap;
    k.hue = k_zone;
    k.about = "A box or ball that runs commands when something goes in or comes out while playing: a door that opens, a cutscene, a checkpoint.";
    k.count = [&list] { return list.size(); };
    k.row = [&list](usize i) { return PlacedRow{list[i].name, list[i].position, list[i].enabled}; };
    k.fields = [&list](usize i) {
        const world::TriggerZone& z = list[i];
        return Json{{"shape", world::to_string(z.shape)}, {"position", triple(z.position)}, {"size", triple(z.size)}, {"yaw", z.yaw_degrees},
                    {"who", world::to_string(z.who)}, {"entities", z.entities}, {"on_enter", actions(z.on_enter)}, {"on_exit", actions(z.on_exit)},
                    {"enabled", z.enabled}, {"once", z.once}, {"cooldown", z.cooldown}, {"each", z.each}};
    };
    k.shape = [&list](usize i) {
        const world::TriggerZone& z = list[i];
        return z.shape == world::TriggerShape::box ? PlacedShape::box(z.position, z.size, z.yaw_degrees) : PlacedShape::ball(z.position, z.size.x);
    };
    k.set = "set_trigger";
    k.remove = "remove_trigger";
    k.fresh = [](const DVec3& at) { return box_on(at, 2.0f, 2.0f, 2.0f); };
    k.ready.push_back({"Checkpoint", icons::map, "A zone that keeps the place the player comes back to after falling or dying.", [](const DVec3& at) {
                           Json z = box_on(at, 4.0f, 3.0f, 4.0f);
                           z["on_enter"] = Json::array({{{"command", "set_checkpoint"}, {"args", Json::object()}}});
                           return z;
                       }});
    k.turns = k.sizes = true;
    return k;
}

PlacedKind uses(EditorState& state) {
    const auto& list = state.scene.uses;
    PlacedKind k;
    k.kind = "use";
    k.title = "Use point";
    k.group = "Zones";
    k.order = 110;
    k.icon = icons::hand;
    k.hue = k_zone;
    k.about = "A spot the player looks at and presses the use key: a door handle, a lever, a sign to read. Can ride on a thing.";
    const auto at = [&state, &list](usize i) -> std::optional<DVec3> {
        const world::UsePoint& u = list[i];
        if (u.entity == 0) return u.position;
        const std::optional<world::Transform> t = stands_on(state, u.entity);
        if (!t) return std::nullopt;
        const Vec3 p = rotate(t->rotation, Vec3{static_cast<float>(u.position.x) * t->scale.x, static_cast<float>(u.position.y) * t->scale.y,
                                                static_cast<float>(u.position.z) * t->scale.z});
        return t->position + DVec3{static_cast<double>(p.x), static_cast<double>(p.y), static_cast<double>(p.z)};
    };
    k.count = [&list] { return list.size(); };
    k.row = [&list, at](usize i) { return PlacedRow{list[i].name, at(i), list[i].enabled}; };
    k.fields = [&list](usize i) {
        const world::UsePoint& u = list[i];
        return Json{{"position", triple(u.position)}, {"entity", u.entity}, {"reach", u.reach}, {"label", u.label}, {"actions", actions(u.actions)},
                    {"enabled", u.enabled}, {"once", u.once}, {"cooldown", u.cooldown}, {"look", u.look}, {"through_walls", u.through_walls}};
    };
    k.local = [&state, &list](usize i, const DVec3& to) {
        const std::optional<world::Transform> t = list[i].entity != 0 ? stands_on(state, list[i].entity) : std::nullopt;
        if (!t) return to;
        const DVec3 d = to - t->position;
        const Vec3 p = rotate(conjugate(t->rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        const auto part = [](float v, float s) { return std::abs(s) > 1e-6f ? static_cast<double>(v / s) : 0.0; };
        return DVec3{part(p.x, t->scale.x), part(p.y, t->scale.y), part(p.z, t->scale.z)};
    };
    k.shape = [&list, at](usize i) {
        const std::optional<DVec3> p = at(i);
        return p ? PlacedShape::ball(*p, list[i].reach * 2.0f) : PlacedShape{};
    };
    k.set = "set_use";
    k.remove = "remove_use";
    k.fresh = [](const DVec3& p) { return Json{{"position", triple(DVec3{p.x, p.y + 1.2, p.z})}, {"label", "use"}}; };
    return k;
}

PlacedKind sounds(EditorState& state) {
    const auto& list = state.scene.sound_emitters;
    PlacedKind k;
    k.kind = "sound";
    k.title = "Sound";
    k.group = "Sounds";
    k.order = 200;
    k.icon = icons::volume_2;
    k.hue = k_sound;
    k.about = "A sound played round and round from a place, quieter with distance and muffled behind walls: a stream, a fire, a radio.";
    const auto at = [&state, &list](usize i) -> std::optional<DVec3> {
        const world::SoundEmitter& e = list[i];
        if (e.entity == 0) return e.position;
        const std::optional<world::Transform> t = stands_on(state, e.entity);
        return t ? std::optional(t->position + e.position) : std::nullopt;
    };
    k.count = [&list] { return list.size(); };
    k.row = [&list, at](usize i) { return PlacedRow{list[i].name, at(i), list[i].playing}; };
    k.fields = [&list](usize i) {
        const world::SoundEmitter& e = list[i];
        return Json{{"sound", e.sound}, {"position", triple(e.position)}, {"entity", e.entity}, {"loudness", e.loudness}, {"reach", e.reach},
                    {"size", e.size}, {"occlude", e.occlude}, {"through", e.through}, {"playing", e.playing}};
    };
    k.local = [&state, &list](usize i, const DVec3& to) {
        const std::optional<world::Transform> t = list[i].entity != 0 ? stands_on(state, list[i].entity) : std::nullopt;
        return t ? to - t->position : to;
    };
    k.shape = [&list, at](usize i) {
        const std::optional<DVec3> p = at(i);
        return p ? PlacedShape::ball(*p, list[i].reach * 2.0f) : PlacedShape{};
    };
    k.set = "set_sound_emitter";
    k.remove = "remove_sound_emitter";
    k.fresh = [](const DVec3& p) { return Json{{"position", triple(DVec3{p.x, p.y + 1.0, p.z})}, {"sound", "river"}, {"reach", 20.0}}; };
    return k;
}

PlacedKind reverbs(EditorState& state) {
    const auto& list = state.scene.reverb_zones;
    PlacedKind k;
    k.kind = "reverb_zone";
    k.title = "Echo zone";
    k.group = "Sounds";
    k.order = 210;
    k.icon = icons::audio_waveform;
    k.hue = k_sound;
    k.about = "A box or ball with a room's echo: a cave's long one, a small room's short one.";
    k.count = [&list] { return list.size(); };
    k.row = [&list](usize i) { return PlacedRow{list[i].name, list[i].position, list[i].enabled}; };
    k.fields = [&list](usize i) {
        const world::ReverbZone& z = list[i];
        return Json{{"shape", world::to_string(z.shape)}, {"position", triple(z.position)}, {"size", triple(z.size)}, {"yaw", z.yaw_degrees},
                    {"seconds", z.seconds}, {"wet", z.wet}, {"blend", z.blend}, {"enabled", z.enabled}};
    };
    k.shape = [&list](usize i) {
        const world::ReverbZone& z = list[i];
        return z.shape == world::ReverbShape::box ? PlacedShape::box(z.position, z.size, z.yaw_degrees) : PlacedShape::ball(z.position, z.size.x);
    };
    k.set = "set_reverb_zone";
    k.remove = "remove_reverb_zone";
    k.fresh = [](const DVec3& at) { return box_on(at, 10.0f, 4.0f, 10.0f); };
    k.turns = k.sizes = true;
    return k;
}

PlacedKind looks(EditorState& state) {
    const auto& list = state.scene.look_zones;
    PlacedKind k;
    k.kind = "look_zone";
    k.title = "Look zone";
    k.group = "Zones";
    k.order = 120;
    k.icon = icons::palette;
    k.hue = k_look;
    k.about = "A box or ball the picture looks different in: a cave cool and dim, a desert warm, a dream with dark corners.";
    k.count = [&list] { return list.size(); };
    k.row = [&list](usize i) { return PlacedRow{list[i].name, list[i].position, list[i].enabled}; };
    k.fields = [&list](usize i) {
        const world::LookZone& z = list[i];
        const world::ZoneLook& l = z.look;
        return Json{{"shape", world::to_string(z.shape)}, {"position", triple(z.position)}, {"size", triple(z.size)}, {"yaw", z.yaw_degrees},
                    {"blend", z.blend}, {"strength", z.strength}, {"enabled", z.enabled}, {"temperature", l.temperature}, {"tint", l.tint},
                    {"lift", triple(l.lift)}, {"gamma", triple(l.gamma)}, {"gain", triple(l.gain)}, {"vignette", l.vignette},
                    {"vignette_start", l.vignette_start}, {"film_grain", l.film_grain}, {"exposure", l.exposure}, {"saturation", l.saturation},
                    {"contrast", l.contrast}};
    };
    k.shape = [&list](usize i) {
        const world::LookZone& z = list[i];
        return z.shape == world::ReverbShape::box ? PlacedShape::box(z.position, z.size, z.yaw_degrees) : PlacedShape::ball(z.position, z.size.x);
    };
    k.set = "set_look_zone";
    k.remove = "remove_look_zone";
    k.fresh = [](const DVec3& at) { return box_on(at, 10.0f, 4.0f, 10.0f); };
    k.turns = k.sizes = true;
    return k;
}

PlacedKind cameras(EditorState& state) {
    const auto& list = state.scene.camera_rigs;
    PlacedKind k;
    k.kind = "camera_rig";
    k.title = "Camera rig";
    k.group = "Cameras";
    k.order = 300;
    k.icon = icons::camera;
    k.hue = k_camera;
    k.about = "A view the game can turn to in place of the player's eyes: one that follows, one that circles, or one fixed in its spot.";
    k.count = [&list] { return list.size(); };
    // (One that follows or circles has no place of its own.)
    k.row = [&list](usize i) {
        const world::CameraRig& r = list[i];
        return PlacedRow{r.name, r.kind == world::CameraRigKind::fixed ? std::optional(r.position) : std::nullopt, true};
    };
    k.fields = [&list](usize i) {
        const world::CameraRig& r = list[i];
        return Json{{"kind", world::to_string(r.kind)}, {"target", r.target}, {"offset", triple(r.offset)}, {"distance", r.distance},
                    {"yaw", r.yaw_degrees}, {"pitch", r.pitch_degrees}, {"orbit_speed", r.orbit_speed}, {"position", triple(r.position)},
                    {"look_at", r.look_at}, {"look_offset", triple(r.look_offset)}, {"damping", r.damping}, {"look_damping", r.look_damping},
                    {"collide", r.collide}, {"scale_with_target", r.scale_with_target}, {"fov", r.fov_degrees}, {"sway", r.sway}};
    };
    k.shape = [&list](usize i) {
        const world::CameraRig& r = list[i];
        PlacedShape s;
        s.at = r.position;
        s.yaw_degrees = r.yaw_degrees;
        s.pitch_degrees = r.pitch_degrees;
        s.faces = r.kind == world::CameraRigKind::fixed && !r.look_at;
        return s;
    };
    k.set = "set_camera_rig";
    k.remove = "remove_camera_rig";
    k.fresh = [](const DVec3& at) { return Json{{"kind", "fixed"}, {"position", triple(DVec3{at.x, at.y + 2.0, at.z})}}; };
    k.turns = true;
    return k;
}

PlacedKind links(EditorState& state) {
    const auto& list = state.scene.nav_links;
    PlacedKind k;
    k.kind = "nav_link";
    k.title = "Walking link";
    k.group = "Walking";
    k.order = 400;
    k.icon = icons::spline;
    k.hue = k_walk;
    k.about = "A way for people the ground does not give: a jump over a gap, a drop off a ledge, a climb. Drag its two ends.";
    k.count = [&list] { return list.size(); };
    k.row = [&list](usize i) { return PlacedRow{list[i].name, list[i].from + (list[i].to - list[i].from) * 0.5, list[i].enabled}; };
    k.fields = [&list](usize i) {
        const world::NavLink& l = list[i];
        return Json{{"from", triple(l.from)}, {"to", triple(l.to)}, {"kind", world::to_string(l.kind)}, {"both_ways", l.both_ways},
                    {"together", l.together}, {"clip", l.clip}, {"cost", l.cost}, {"enabled", l.enabled}};
    };
    k.shape = [&list](usize i) { return PlacedShape::line({list[i].from, list[i].to}); };
    k.set = "set_nav_link";
    k.remove = "remove_nav_link";
    k.fresh = [](const DVec3& at) { return Json{{"from", triple(at)}, {"to", triple(DVec3{at.x + 3.0, at.y, at.z})}}; };
    k.parts = [&list](usize i) { return std::vector<DVec3>{list[i].from, list[i].to}; };
    k.move_part = [&list](usize i, usize part, const DVec3& to) {
        return PlacedCommand{"set_nav_link", {{"name", list[i].name}, {part == 0 ? "from" : "to", triple(to)}}};
    };
    k.move_all = [&list](usize i, const DVec3& by) {
        return PlacedCommand{"set_nav_link", {{"name", list[i].name}, {"from", triple(list[i].from + by)}, {"to", triple(list[i].to + by)}}};
    };
    return k;
}

PlacedKind places(EditorState& state) {
    const auto& list = state.scene.places;
    PlacedKind k;
    k.kind = "place";
    k.title = "Place";
    k.group = "People";
    k.order = 500;
    k.icon = icons::house;
    k.hue = k_people;
    k.about = "A spot people go to: a home, a workplace, a bench. Its tags say what it is for; routines send people to a tag.";
    k.count = [&list] { return list.size(); };
    k.row = [&list](usize i) { return PlacedRow{list[i].name, list[i].position, true}; };
    k.fields = [&list](usize i) {
        const world::Place& p = list[i];
        return Json{{"position", triple(p.position)}, {"radius", p.radius}, {"yaw", p.yaw}, {"tags", p.tags}};
    };
    k.shape = [&list](usize i) {
        const world::Place& p = list[i];
        PlacedShape s = PlacedShape::ring(p.position, p.radius * 2.0f);
        s.faces = true;
        s.yaw_degrees = p.yaw + 180.0f; // (a person faces +Z at yaw 0, a camera -Z)
        return s;
    };
    k.set = "set_place";
    k.rename_field = "new_name";
    k.create = "create_place";
    k.remove = "remove_place";
    k.fresh = [](const DVec3& at) { return Json{{"position", triple(at)}, {"tags", Json::array({"rest"})}}; };
    k.turns = true;
    return k;
}

} // namespace

void add_engine_placed_kinds(EditorState& state) {
    // (Again on another registry over the same state, as tests do: the kinds are there already.)
    for (auto* make : {triggers, uses, looks, sounds, reverbs, cameras, links, places}) (void)state.placed.add(make(state));
}

} // namespace giant::editor
