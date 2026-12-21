// Look zones: made, changed, listed and removed by command with undo; the
// look where the view stands laid over the frame's render settings and held
// to their ranges; and 256 of them looked through each frame for next to
// nothing.
#include "../src/editor_commands.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        register_scene_commands(commands, state);
        register_look_zone_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, ai::ExecuteOptions{});
    }
};

} // namespace

GIANT_TEST("look zones: set, changed, listed and removed by command, with undo; what the view stands in is reported") {
    Fixture f;
    // A new one needs a position; then only what is given changes.
    GIANT_CHECK(!f.run("set_look_zone", {{"name", "cave"}}).ok);
    const auto made = f.run("set_look_zone", {{"name", "cave"}, {"position", Json::array({0.0, 0.0, 0.0})}, {"size", 20.0}, {"blend", 5.0},
                                              {"temperature", -0.5}, {"exposure", -2.0}, {"gain", Json::array({0.5, 1.0, 1.0})}});
    GIANT_CHECK(made.ok && made.value["size"] == Json::array({20.0, 20.0, 20.0}) && made.value["temperature"] == -0.5 &&
                made.value["saturation"] == 1.0 && made.value["enabled"] == true);
    GIANT_CHECK(f.state.scene.look_zones.size() == 1 && f.state.scene.look_zones[0].look.exposure == -2.0f);
    const auto changed = f.run("set_look_zone", {{"name", "cave"}, {"vignette", 0.5}, {"shape", "sphere"}});
    GIANT_CHECK(changed.ok && changed.value["vignette"] == 0.5 && changed.value["temperature"] == -0.5 && changed.value["shape"] == "sphere");
    // Refused: out of range by the schema, a bad size, a name that is none.
    GIANT_CHECK(!f.run("set_look_zone", {{"name", "cave"}, {"temperature", 3}}).ok);
    GIANT_CHECK(!f.run("set_look_zone", {{"name", "cave"}, {"size", Json::array({1.0, 2.0})}}).ok);
    GIANT_CHECK(!f.run("set_look_zone", {{"name", "cave"}, {"gamma", Json::array({1.0, 0.0, 1.0})}}).ok);
    GIANT_CHECK(!f.run("get_look_zones", {{"name", "nowhere"}}).ok && !f.run("remove_look_zone", {{"name", "nowhere"}}).ok);
    GIANT_CHECK(f.state.scene.look_zones[0].look.temperature == -0.5f && f.state.scene.look_zones[0].look.gamma.y == 1.0f);
    // Where the view is: outside, nothing; at its middle, all of it; 2.5 m in of 5, half.
    f.state.camera.position = {50.0, 0.0, 0.0};
    auto report = f.run("get_look_zones");
    GIANT_CHECK(report.ok && report.value["count"] == 1 && report.value["view_in"] == 0 && report.value["look"].is_null() &&
                report.value["zones"][0]["view_in"] == 0.0);
    f.state.camera.position = {0.0, 0.0, 0.0};
    report = f.run("get_look_zones");
    GIANT_CHECK(report.value["view_in"] == 1 && report.value["look"]["exposure"] == -2.0 && report.value["zones"][0]["view_in"] == 1.0);
    f.state.camera.position = {7.5, 0.0, 0.0};
    report = f.run("get_look_zones");
    GIANT_CHECK(std::abs(report.value["look"]["exposure"].get<double>() + 1.0) < 1e-4 &&
                std::abs(report.value["look"]["gain"][0].get<double>() - 0.75) < 1e-4);
    // Undo and redo; remove; all.
    GIANT_CHECK(f.run("undo").ok && f.state.scene.look_zones[0].look.vignette == 0.0f);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.look_zones.empty());
    GIANT_CHECK(f.run("redo").ok && f.run("redo").ok && f.state.scene.look_zones[0].look.vignette == 0.5f);
    GIANT_CHECK(f.run("set_look_zone", {{"name", "hall"}, {"position", Json::array({100.0, 0.0, 0.0})}}).ok);
    GIANT_CHECK(f.run("remove_look_zone", {{"name", "cave"}}).value["count"] == 1);
    GIANT_CHECK(!f.run("remove_look_zone", {{"name", "hall"}, {"all", true}}).ok);
    GIANT_CHECK(f.run("remove_look_zone", {{"all", true}}).value["count"] == 0 && f.run("undo").ok && f.state.scene.look_zones.size() == 1);
    // Saved with the scene.
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), back) && back.look_zones == f.state.scene.look_zones);
}

GIANT_TEST("look zones: a look is laid over the render settings, held to their ranges; a default look changes nothing") {
    render::RenderSettings base;
    base.grade_temperature = 0.25f;
    base.tone_saturation = 1.5f;
    base.exposure_compensation = 1.0f;
    base.vignette = 0.5f;
    base.vignette_start = 0.6f;
    render::RenderSettings s = base;
    lay_zone_look(s, world::ZoneLook{});
    GIANT_CHECK(s.grade_temperature == base.grade_temperature && s.tone_saturation == base.tone_saturation &&
                s.exposure_compensation == base.exposure_compensation && s.vignette == base.vignette &&
                s.vignette_start == base.vignette_start && s.grade_gain.x == 1.0f && s.film_grain == 0.0f && s.tone_contrast == 1.0f);
    world::ZoneLook look;
    look.temperature = 0.5f;
    look.tint = -0.25f;
    look.lift = {0.0f, 0.0f, 0.25f};
    look.gamma = {2.0f, 1.0f, 1.0f};
    look.gain = {0.5f, 1.0f, 1.0f};
    look.vignette = 0.5f;
    look.vignette_start = 0.2f;
    look.film_grain = 0.25f;
    look.exposure = -2.0f;
    look.saturation = 0.5f;
    look.contrast = 1.5f;
    lay_zone_look(s, look);
    GIANT_CHECK(s.grade_temperature == 0.75f && s.grade_tint == -0.25f && s.grade_lift.z == 0.25f && s.grade_gamma.x == 2.0f &&
                s.grade_gain.x == 0.5f && s.vignette == 0.75f && std::abs(s.vignette_start - 0.4f) < 1e-6f && s.film_grain == 0.25f &&
                s.exposure_compensation == 1.0f && s.tone_saturation == 0.75f && s.tone_contrast == 1.5f);
    // Its exposure is on the frame's light, not a setting: two stops down a quarter, at once; held to 8 stops; never not a number.
    world::ZoneLook wild = look;
    GIANT_CHECK(zone_exposure(look) == 0.25f && zone_exposure(world::ZoneLook{}) == 1.0f);
    wild.exposure = 50.0f;
    GIANT_CHECK(zone_exposure(wild) == 256.0f);
    wild.exposure = NAN;
    GIANT_CHECK(zone_exposure(wild) == 1.0f);
    GIANT_CHECK(!render::picture_look(s).neutral);
    // Laid on again and again, and over bad numbers: held in range, never not a number.
    for (int i = 0; i < 20; ++i) lay_zone_look(s, look);
    GIANT_CHECK(s.grade_temperature == 1.0f && s.grade_gamma.x == 4.0f && s.grade_gain.x >= 0.0f && s.vignette <= 1.0f &&
                s.film_grain <= 1.0f && s.exposure_compensation == 1.0f && s.tone_contrast == 2.0f && s.tone_saturation >= 0.0f);
    render::RenderSettings bad;
    bad.grade_temperature = NAN;
    bad.vignette = NAN;
    bad.film_grain = NAN;
    bad.tone_saturation = NAN;
    bad.grade_gain = {NAN, 1.0f, 1.0f};
    lay_zone_look(bad, look);
    GIANT_CHECK(std::isfinite(bad.grade_temperature) && std::isfinite(bad.vignette) && std::isfinite(bad.film_grain) &&
                std::isfinite(bad.tone_saturation) && std::isfinite(bad.grade_gain.x) && std::isfinite(bad.vignette_start));
}

GIANT_TEST("look zones: 256 overlapping zones are looked through each frame for next to nothing") {
    Fixture f;
    for (int i = 0; i < 256; ++i) {
        const auto made = f.run("set_look_zone", {{"name", "zone " + std::to_string(i)},
                                                  {"position", Json::array({static_cast<double>(i % 16), 0.0, static_cast<double>(i / 16)})},
                                                  {"size", 200.0},
                                                  {"yaw", static_cast<double>(i % 90)},
                                                  {"shape", i % 2 ? "box" : "sphere"},
                                                  {"temperature", i % 2 ? 0.01 : -0.01},
                                                  {"vignette", 0.01},
                                                  {"film_grain", 0.01},
                                                  {"gain", Json::array({1.01, 0.99, 1.0})}});
        GIANT_CHECK(made.ok);
    }
    GIANT_CHECK(!f.run("set_look_zone", {{"name", "one more"}, {"position", Json::array({0.0, 0.0, 0.0})}}).ok);
    usize inside = 0;
    world::ZoneLook look;
    const int rounds = 2000;
    const auto began = std::chrono::steady_clock::now();
    render::RenderSettings settings;
    for (int i = 0; i < rounds; ++i) {
        look = world::look_at(f.state.scene.look_zones, {static_cast<double>(i % 16), 0.0, 8.0}, &inside);
        settings = f.state.render_settings;
        lay_zone_look(settings, look);
    }
    const double each_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - began).count() / rounds;
    std::printf("[info] look zones: 256 overlapping looked through and laid in %.2f us a frame\n", each_us);
    GIANT_CHECK(inside == 256 && look.vignette > 0.9f && look.vignette <= 1.0f && look.gain.x == 4.0f && look.gain.y > 0.0f);
    // (What get_look_zones says they lay is what is laid: held to a zone's ranges.)
    f.state.camera.position = {8.0, 0.0, 8.0};
    const auto said = f.run("get_look_zones", {{"limit", 1}});
    GIANT_CHECK(said.ok && said.value["view_in"] == 256 && said.value["look"]["gain"][0] == 4.0 && said.value["zones"].size() == 1);
    GIANT_CHECK(settings.vignette <= 1.0f && settings.film_grain <= 1.0f && settings.grade_gain.x <= 4.0f);
    GIANT_CHECK(each_us < 2000.0); // (a debug build with sanitizers: far under a frame even so)
    // (And from far outside them all, as most zones are from most places: less still.)
    const auto far_began = std::chrono::steady_clock::now();
    for (int i = 0; i < rounds; ++i) look = world::look_at(f.state.scene.look_zones, {5000.0 + i, 0.0, 8.0}, &inside);
    const double far_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - far_began).count() / rounds;
    std::printf("[info] look zones: 256 far ones passed over in %.2f us a frame\n", far_us);
    GIANT_CHECK(inside == 0 && look == world::ZoneLook{});
}
