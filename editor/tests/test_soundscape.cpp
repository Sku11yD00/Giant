// Sound emitters and reverb zones: made, changed, removed, undone; an
// emitter heard by distance, faded at its reach, muffled through a wall,
// following an entity; the loudest twelve heard, each keeping its slot,
// rays bounded a frame; a game turning one on and off; the reverb zone the
// listener is in shaping what is played and the tail; many of both kept cheap.
#include "../src/audio_state.h"
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include "giant/audio/propagation.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    AudioState audio;
    PlayState play{physics};
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        state.physics = &physics;
        state.audio = &audio;
        state.play = &play;
        register_scene_commands(commands, state);
        register_sound_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, ai::ExecuteOptions{});
    }
    // A frame heard from `at`.
    void hear(const DVec3& at, const AudioState::EntityPlace& where = {}) {
        state.camera.position = at;
        audio.set_soundscape(state.scene, &physics, at, where);
        audio.update(state.camera, 0.0);
    }
    const AudioState::EmitterHeard* heard(const std::string& name) const {
        for (const AudioState::EmitterHeard& h : audio.emitters_heard())
            if (h.name == name) return &h;
        return nullptr;
    }
};

} // namespace

GIANT_TEST("sound emitters and reverb zones: made, changed, refused, removed, undone; play_sound_emitter only while playing") {
    Fixture f;
    ai::CommandResult r = f.run("set_sound_emitter", {{"name", "hum"}, {"sound", "tone"}});
    GIANT_CHECK(!r.ok); // (a new one needs a position)
    r = f.run("set_sound_emitter", {{"name", "hum"}, {"sound", "tone"}, {"position", {1.0, 2.0, 3.0}}, {"reach", 25.0}});
    GIANT_CHECK(r.ok && r.value["reach"] == 25.0 && r.value["loudness"] == 1.0 && !r.value.contains("missing"));
    r = f.run("set_sound_emitter", {{"name", "ghost"}, {"sound", "not_loaded"}, {"position", {0.0, 0.0, 0.0}}});
    GIANT_CHECK(r.ok && r.value["missing"] == true);
    r = f.run("set_sound_emitter", {{"name", "ghost"}, {"entity", 99}}); // (not here: kept, silent till it is)
    GIANT_CHECK(r.ok && r.value["entity_missing"] == true);
    GIANT_CHECK(!f.run("set_sound_emitter", {{"name", "hum"}, {"sound", std::string(65, 'a')}}).ok);
    GIANT_CHECK(!f.run("set_sound_emitter", {{"name", "hum"}, {"reach", 0.5}}).ok);
    r = f.run("set_sound_emitter", {{"name", "hum"}, {"loudness", 3.0}});
    GIANT_CHECK(r.ok && f.state.scene.sound_emitters[0].loudness == 3.0f && f.state.scene.sound_emitters[0].reach == 25.0f);
    r = f.run("get_sound_emitters");
    GIANT_CHECK(r.ok && r.value["count"] == 2 && r.value["emitters"].size() == 2 && r.value["slots"] == 12);
    GIANT_CHECK(!f.run("get_sound_emitters", {{"name", "nobody"}}).ok);
    f.commands.undo(); // the loudness
    GIANT_CHECK(f.state.scene.sound_emitters[0].loudness == 1.0f);
    f.commands.redo();
    GIANT_CHECK(f.state.scene.sound_emitters[0].loudness == 3.0f);
    GIANT_CHECK(f.run("remove_sound_emitter", {{"name", "ghost"}}).ok && f.state.scene.sound_emitters.size() == 1);
    GIANT_CHECK(!f.run("remove_sound_emitter", {{"name", "ghost"}}).ok);
    GIANT_CHECK(!f.run("remove_sound_emitter", {{"name", "hum"}, {"all", true}}).ok);
    // Zones: one number for the size; a sphere; refused past 12 s.
    r = f.run("set_reverb_zone", {{"name", "cave"}, {"position", {0.0, 0.0, 0.0}}, {"size", 20.0}, {"seconds", 5.0}});
    GIANT_CHECK(r.ok && r.value["size"][1] == 20.0 && r.value["seconds"] == 5.0 && r.value["shape"] == "box");
    GIANT_CHECK(!f.run("set_reverb_zone", {{"name", "cave"}, {"seconds", 13.0}}).ok);
    GIANT_CHECK(!f.run("set_reverb_zone", {{"name", "cave"}, {"size", {1.0, 2.0}}}).ok);
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "cave"}, {"shape", "sphere"}}).ok);
    GIANT_CHECK(f.state.scene.reverb_zones[0].shape == world::ReverbShape::sphere);
    r = f.run("get_reverb_zones");
    GIANT_CHECK(r.ok && r.value["count"] == 1 && r.value["room"].is_null());
    GIANT_CHECK(f.run("remove_reverb_zone", {{"all", true}}).ok && f.state.scene.reverb_zones.empty());
    f.commands.undo();
    GIANT_CHECK(f.state.scene.reverb_zones.size() == 1);
    // A game's switch: only while playing; a key may run it.
    GIANT_CHECK(!f.run("play_sound_emitter", {{"name", "hum"}, {"playing", false}}).ok);
    GIANT_CHECK(key_may_run("play_sound_emitter"));
}

GIANT_TEST("sound emitters: heard by distance, faded at their reach, muffled through a wall, following an entity") {
    Fixture f;
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "hum"}, {"sound", "tone"}, {"position", {20.0, 2.0, 0.0}}, {"reach", 40.0}}).ok);
    f.hear({0.0, 2.0, 0.0});
    const AudioState::EmitterHeard* h = f.heard("hum");
    GIANT_CHECK(h != nullptr && !h->occluded && std::fabs(h->distance - 20.0) < 1e-9);
    const float open = h != nullptr ? h->gain : 0.0f;
    GIANT_CHECK(std::fabs(open - audio::distance_gain(20.0, 1.0, 1.0f)) < 1e-6f);
    GIANT_CHECK(h != nullptr && h->slot == AudioState::k_first_emitter_slot && h->lowpass > 5000.0f);
    // At 36 m (the last fifth of 40, from 32 m): half faded; past 40 m: not heard.
    f.hear({-16.0, 2.0, 0.0});
    h = f.heard("hum");
    GIANT_CHECK(h != nullptr && std::fabs(h->gain - 0.5f * audio::distance_gain(36.0, 1.0, 1.0f)) < 1e-6f);
    f.hear({-21.0, 2.0, 0.0});
    GIANT_CHECK(f.heard("hum") == nullptr && f.audio.emitters_heard().empty());
    // A wall between: through it at 0.15, its highs gone.
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {10.0, 2.0, 0.0}}, {"scale", {1.0, 4.0, 10.0}}, {"body", "fixed"}}).ok);
    f.physics.flush(f.state.scene);
    f.hear({0.0, 2.0, 0.0});
    h = f.heard("hum");
    GIANT_CHECK(h != nullptr && h->occluded && std::fabs(h->gain - 0.15f * open) < 1e-6f && h->lowpass <= 900.0f);
    std::printf("    open %.4f, through the wall %.4f at %.0f Hz\n", open, h != nullptr ? h->gain : 0.0f, h != nullptr ? h->lowpass : 0.0f);
    // Not occluding: heard as in the open.
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "hum"}, {"occlude", false}}).ok);
    f.hear({0.0, 2.0, 0.0});
    h = f.heard("hum");
    GIANT_CHECK(h != nullptr && !h->occluded && std::fabs(h->gain - open) < 1e-6f);
    // On an entity: where it is, plus the offset; gone: silent.
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "hum"}, {"entity", 1}, {"position", {0.0, 1.0, 0.0}}, {"occlude", true}}).ok);
    DVec3 cart{-5.0, 1.0, 0.0};
    bool there = true;
    const AudioState::EntityPlace where = [&](u64 id) -> std::optional<DVec3> {
        if (id == 1 && there) return cart;
        return std::nullopt;
    };
    f.hear({0.0, 2.0, 0.0}, where);
    h = f.heard("hum");
    GIANT_CHECK(h != nullptr && std::fabs(h->distance - 5.0) < 1e-9 && !h->occluded);
    cart = {-15.0, 1.0, 0.0};
    f.hear({0.0, 2.0, 0.0}, where);
    h = f.heard("hum");
    GIANT_CHECK(h != nullptr && std::fabs(h->distance - 15.0) < 1e-9);
    there = false;
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum") == nullptr);
    // Turned off in the scene: silent; a game's switch wins for its play and is forgotten after.
    there = true;
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "hum"}, {"playing", false}}).ok);
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum") == nullptr);
    f.audio.set_emitter_playing("hum", true);
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum") != nullptr);
    f.audio.clear_emitter_overrides();
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum") == nullptr);
}

GIANT_TEST("sound emitters: the twelve loudest are heard, each keeping its slot; rays bounded a frame") {
    Fixture f;
    for (int k = 0; k < 20; ++k) {
        GIANT_CHECK(f.run("set_sound_emitter", {{"name", "e" + std::to_string(k)},
                                                {"sound", "tone"},
                                                {"position", {2.0 + 3.0 * k, 1.0, 0.0}},
                                                {"reach", 200.0}})
                        .ok);
    }
    f.hear({0.0, 1.0, 0.0});
    GIANT_CHECK(f.audio.emitters_heard().size() == AudioState::k_emitter_slots);
    for (int k = 0; k < 12; ++k) GIANT_CHECK(f.heard("e" + std::to_string(k)) != nullptr);
    GIANT_CHECK(f.heard("e12") == nullptr);
    std::vector<u32> slots;
    for (int k = 0; k < 12; ++k) slots.push_back(f.heard("e" + std::to_string(k))->slot);
    std::vector<u32> sorted = slots;
    std::sort(sorted.begin(), sorted.end());
    GIANT_CHECK(std::unique(sorted.begin(), sorted.end()) == sorted.end()); // each its own
    // Moved a little: the same ones in the same slots. Moved on: those that stay keep theirs.
    f.hear({0.5, 1.0, 0.0});
    for (int k = 0; k < 12; ++k) GIANT_CHECK(f.heard("e" + std::to_string(k))->slot == slots[static_cast<usize>(k)]);
    f.hear({15.0, 1.0, 0.0}); // nearest now e2..e7 and e0, ... : e4 (at 14) still heard
    const AudioState::EmitterHeard* e4 = f.heard("e4");
    GIANT_CHECK(e4 != nullptr && e4->slot == slots[4]);
    // Rays: at most k_emitter_casts a frame, however many there are.
    for (int k = 20; k < 200; ++k) {
        GIANT_CHECK(f.run("set_sound_emitter", {{"name", "e" + std::to_string(k)}, {"sound", "tone"}, {"position", {0.0, 1.0, 2.0 + k}}, {"reach", 500.0}}).ok);
    }
    const u64 before = f.audio.emitter_casts();
    f.hear({0.0, 1.0, 0.0});
    GIANT_CHECK(f.audio.emitter_casts() - before <= AudioState::k_emitter_casts);
    GIANT_CHECK(f.audio.emitters_heard().size() == AudioState::k_emitter_slots);
}

GIANT_TEST("reverb zones: the one the listener is most in shapes what is played; outside, as traced") {
    Fixture f;
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "hall"}, {"position", {0.0, 0.0, 0.0}}, {"size", 40.0}, {"seconds", 3.0}, {"wet", 0.5}, {"blend", 2.0}}).ok);
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "closet"}, {"position", {0.0, 0.0, 0.0}}, {"size", 4.0}, {"seconds", 0.4}, {"wet", 0.2}, {"blend", 0.0}}).ok);
    f.hear({0.0, 0.0, 0.0}); // in both, fully: the smaller wins
    GIANT_CHECK(f.audio.room() && f.audio.room()->zone == "closet" && f.audio.room()->weight == 1.0f);
    f.hear({10.0, 0.0, 0.0}); // in the hall only, deep
    GIANT_CHECK(f.audio.room() && f.audio.room()->zone == "hall" && f.audio.room()->weight == 1.0f);
    // Played: the hall's tail, its wet of the direct level.
    const std::optional<audio::SoundId> tone = f.audio.find("tone");
    GIANT_CHECK(tone.has_value());
    audio::EchoSettings none;
    none.rays = 0;
    const audio::Heard heard = f.audio.play(f.state.scene, nullptr, *tone, {12.0, 0.0, 0.0}, 1.0f, none);
    GIANT_CHECK(f.audio.last_sent().reverb_seconds == 3.0f);
    GIANT_CHECK(std::fabs(f.audio.last_sent().reverb_send - 0.5f * heard.taps[0].gain) < 1e-5f);
    // At its edge, half way through its blend: half of it.
    f.hear({19.0, 0.0, 0.0});
    GIANT_CHECK(f.audio.room() && std::fabs(f.audio.room()->weight - 0.5f) < 1e-5f);
    const audio::Heard edge = f.audio.play(f.state.scene, nullptr, *tone, {12.0, 0.0, 0.0}, 1.0f, none);
    GIANT_CHECK(std::fabs(f.audio.last_sent().reverb_seconds - 0.5f * (edge.reverb_seconds + 3.0f)) < 1e-4f);
    Json r = f.run("get_reverb_zones").value;
    GIANT_CHECK(r["room"]["zone"] == "hall" && r["zones"][0]["listener_in"].get<double>() > 0.49);
    // Outside: none, plays as traced.
    f.hear({30.0, 0.0, 0.0});
    GIANT_CHECK(!f.audio.room());
    const audio::Heard out = f.audio.play(f.state.scene, nullptr, *tone, {32.0, 0.0, 0.0}, 1.0f, none);
    GIANT_CHECK(f.audio.last_sent().reverb_seconds == out.reverb_seconds);
    // Turned off: not heard.
    f.hear({0.0, 0.0, 0.0});
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "closet"}, {"enabled", false}}).ok);
    f.hear({0.0, 0.0, 0.0});
    GIANT_CHECK(f.audio.room() && f.audio.room()->zone == "hall");
    // Ties go to the smaller by volume: a sphere 6 m across (113 m3) over a 5 m box (125 m3).
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "ball"}, {"shape", "sphere"}, {"position", {50.0, 0.0, 0.0}}, {"size", 6.0}, {"blend", 0.0}}).ok);
    GIANT_CHECK(f.run("set_reverb_zone", {{"name", "cube"}, {"position", {50.0, 0.0, 0.0}}, {"size", 5.0}, {"blend", 0.0}}).ok);
    f.hear({50.0, 0.0, 0.0});
    GIANT_CHECK(f.audio.room() && f.audio.room()->zone == "ball");
    GIANT_CHECK(f.run("remove_reverb_zone", {{"name", "ball"}}).ok && f.run("remove_reverb_zone", {{"name", "cube"}}).ok);
    // The tail's length follows the room (eased): heard with no plays at all.
    f.hear({0.0, 0.0, 0.0});
    for (int k = 0; k < 20; ++k) f.audio.update(f.state.camera, 0.1);
    GIANT_CHECK(std::fabs(f.audio.mixer().stats().reverb_seconds - 3.0f) < 0.1f);
}

GIANT_TEST("sound emitters: one found muffled is heard again when the wall goes; its own entity does not muffle it; a missing sound takes no slot; slots kept by name") {
    Fixture f;
    // Heard through nothing at all (through 0) behind a wall: dropped, but looked at again once the wall is gone.
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "hum"}, {"sound", "tone"}, {"position", {20.0, 2.0, 0.0}}, {"through", 0.0}}).ok);
    const ai::CommandResult wall = f.run("create_entity", {{"shape", "cube"}, {"position", {10.0, 2.0, 0.0}}, {"scale", {1.0, 4.0, 10.0}}, {"body", "fixed"}});
    GIANT_CHECK(wall.ok);
    f.physics.flush(f.state.scene);
    f.hear({0.0, 2.0, 0.0});
    f.hear({0.0, 2.0, 0.0});
    GIANT_CHECK(f.heard("hum") == nullptr || f.heard("hum")->gain == 0.0f);
    GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({wall.value["id"]})}}).ok);
    f.physics.flush(f.state.scene);
    f.hear({0.0, 2.0, 0.0});
    f.hear({0.0, 2.0, 0.0});
    const AudioState::EmitterHeard* h = f.heard("hum");
    GIANT_CHECK(h != nullptr && !h->occluded && h->gain > 0.04f);
    // On a crate 2 m across: its own body does not muffle it; another crate between does.
    const ai::CommandResult crate = f.run("create_entity", {{"shape", "cube"}, {"position", {30.0, 2.0, 0.0}}, {"scale", {2.0, 2.0, 2.0}}, {"body", "fixed"}});
    GIANT_CHECK(crate.ok);
    const u64 id = crate.value["id"].get<u64>();
    f.physics.flush(f.state.scene);
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "radio"}, {"sound", "tone"}, {"entity", id}, {"position", {0.0, 0.0, 0.0}}}).ok);
    const AudioState::EntityPlace where = [&](u64 e) -> std::optional<DVec3> {
        if (const world::Entity* en = f.state.scene.find(e)) return en->transform.position;
        return std::nullopt;
    };
    f.hear({24.0, 2.0, 0.0}, where);
    h = f.heard("radio");
    GIANT_CHECK(h != nullptr && !h->occluded);
    // A sound not loaded: kept but takes no slot (the twelve go to those heard).
    for (int k = 0; k < 12; ++k) {
        GIANT_CHECK(f.run("set_sound_emitter", {{"name", "mute" + std::to_string(k)}, {"sound", "not_loaded"}, {"position", {0.0, 2.0, 1.0}}, {"loudness", 50.0}}).ok);
    }
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum") != nullptr && f.heard("radio") != nullptr && f.audio.emitters_heard().size() == 2);
    // Taking away one made before them leaves their slots as they were.
    const u32 hum_slot = f.heard("hum")->slot, radio_slot = f.heard("radio")->slot;
    GIANT_CHECK(hum_slot != radio_slot);
    GIANT_CHECK(f.run("set_sound_emitter", {{"name", "first"}, {"sound", "tone"}, {"position", {0.0, 2.0, 5.0}}}).ok);
    std::rotate(f.state.scene.sound_emitters.rbegin(), f.state.scene.sound_emitters.rbegin() + 1, f.state.scene.sound_emitters.rend()); // (now first)
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum")->slot == hum_slot && f.heard("radio")->slot == radio_slot && f.heard("first") != nullptr);
    GIANT_CHECK(f.run("remove_sound_emitter", {{"name", "first"}}).ok);
    f.hear({0.0, 2.0, 0.0}, where);
    GIANT_CHECK(f.heard("hum")->slot == hum_slot && f.heard("radio")->slot == radio_slot);
}

GIANT_TEST("sound emitters and reverb zones: 1024 emitters and 256 zones heard among walls, a frame kept cheap") {
    Fixture f;
    // Walls in a grid, emitters and zones all over 400 m.
    for (int k = 0; k < 40; ++k) {
        GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {-200.0 + 10.0 * k, 2.0, (k % 7) * 20.0 - 60.0}},
                                            {"scale", {1.0, 4.0, 12.0}}, {"body", "fixed"}})
                        .ok);
    }
    f.physics.flush(f.state.scene);
    std::vector<world::SoundEmitter> emitters;
    for (u32 k = 0; k < world::k_max_sound_emitters; ++k) {
        world::SoundEmitter e;
        e.name = "e" + std::to_string(k);
        e.sound = k % 3 == 0 ? "tone" : (k % 3 == 1 ? "river" : "lapping");
        e.position = {-200.0 + static_cast<double>((k * 37) % 400), 1.0 + (k % 5), -200.0 + static_cast<double>((k * 91) % 400)};
        e.reach = 30.0f + static_cast<float>(k % 100);
        e.size = (k % 4 == 0) ? 3.0f : 0.0f;
        emitters.push_back(std::move(e));
    }
    f.state.scene.sound_emitters = emitters;
    for (u32 k = 0; k < world::k_max_reverb_zones; ++k) {
        world::ReverbZone z;
        z.name = "z" + std::to_string(k);
        z.shape = k % 2 == 0 ? world::ReverbShape::box : world::ReverbShape::sphere;
        z.position = {-200.0 + static_cast<double>((k * 53) % 400), 0.0, -200.0 + static_cast<double>((k * 29) % 400)};
        z.size = {20.0f, 10.0f, 30.0f};
        z.yaw_degrees = static_cast<float>(k % 90);
        f.state.scene.reverb_zones.push_back(std::move(z));
    }
    const auto start = std::chrono::steady_clock::now();
    const int frames = 300;
    u64 casts = f.audio.emitter_casts();
    usize most_heard = 0;
    for (int k = 0; k < frames; ++k) {
        const double t = k / 60.0;
        f.hear({150.0 * std::cos(t), 1.7, 150.0 * std::sin(t)}); // walking round, 2.5 m a frame
        most_heard = std::max(most_heard, f.audio.emitters_heard().size());
        GIANT_CHECK(f.audio.emitter_casts() - casts <= AudioState::k_emitter_casts);
        casts = f.audio.emitter_casts();
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / frames;
    std::printf("    1024 emitters, 256 zones, 40 walls: %.1f us a frame (heard at most %zu)\n", us, most_heard);
    GIANT_CHECK(most_heard == AudioState::k_emitter_slots);
    GIANT_CHECK(us < 3000.0); // (debug and sanitizers: a release build is far under)
}
