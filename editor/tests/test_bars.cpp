// The editor's bars (redesign piece 2): the toolbar's groups as the window
// narrows, the status bar's numbers, the viewport's tool and Pause / Step as
// commands (set_viewport_tool, pause_game).
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/ui/bars.h"
#include "../src/ui/theme.h"

#include "giant_test.h"

#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_viewport_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
};

} // namespace

GIANT_TEST("editor bars: the middle group stays centred, and no group overlaps another however narrow the window") {
    // Wide: centred, the right group against the end.
    BarPlaces p = place_bar_groups(800.0f, 1600.0f, 400.0f, 300.0f, 250.0f, 12.0f);
    GIANT_CHECK(p.middle == 650.0f);
    GIANT_CHECK(p.right == 1350.0f);
    // Ever narrower: each group at least `gap` past the one before.
    for (float width = 1600.0f; width >= 100.0f; width -= 7.0f) {
        p = place_bar_groups(width * 0.5f, width - 10.0f, 400.0f, 300.0f, 250.0f, 12.0f);
        GIANT_CHECK(p.middle >= 400.0f + 12.0f);
        GIANT_CHECK(p.right >= p.middle + 300.0f + 12.0f);
        GIANT_CHECK(p.middle <= (width - 300.0f) * 0.5f || p.middle == 412.0f);
    }
    // A middle group added to (a new button): still centred while it fits.
    p = place_bar_groups(1920.0f, 3830.0f, 400.0f, 600.0f, 250.0f, 12.0f);
    GIANT_CHECK(p.middle == 1620.0f);
}

GIANT_TEST("editor bars: the status bar's numbers leave out what the device does not know") {
    FrameNumbers n;
    n.frame_ms = 8.333f;
    n.ui_ms = 0.31f;
    GIANT_CHECK(frame_numbers_text(n) == "UI 0.31 ms   8.33 ms  120 fps");
    n.gpu_ms = 6.2f;
    n.vram_used = 3ull * 1024 * 1024 * 1024 + 100ull * 1024 * 1024;
    n.vram_budget = 12ull * 1024 * 1024 * 1024;
    GIANT_CHECK(frame_numbers_text(n) == "UI 0.31 ms   GPU 6.2 ms   VRAM 3.1 / 12.0 GB   8.33 ms  120 fps");
    GIANT_CHECK(frame_numbers_text(FrameNumbers{}) == "UI 0.00 ms   0.00 ms"); // (no frame yet: no fps from a 0)
}

GIANT_TEST("editor bars: set_viewport_tool sets any part, checks all first, and pick shows no handles") {
    Fixture f;
    GIANT_CHECK(f.state.tool.kind == ViewportTool::Kind::position);
    ai::CommandResult r = f.run("set_viewport_tool", {{"tool", "pick"}, {"snap", true}, {"snap_rotation", 45.0}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.state.tool.kind == ViewportTool::Kind::pick);
    GIANT_CHECK(f.state.tool.snap);
    GIANT_CHECK(f.state.tool.snap_rotation == 45.0f);
    GIANT_CHECK(r.value["tool"] == "pick");
    // A bad part changes nothing.
    r = f.run("set_viewport_tool", {{"tool", "scale"}, {"snap_position", 0.0}});
    GIANT_CHECK(!r.ok);
    GIANT_CHECK(f.state.tool.kind == ViewportTool::Kind::pick);
    GIANT_CHECK(!f.run("set_viewport_tool", {{"tool", "size"}}).ok); // (old names gone: one name each)
    GIANT_CHECK(f.run("set_viewport_tool", {{"tool", "scale"}, {"local", true}}).ok);
    GIANT_CHECK(f.state.tool.kind == ViewportTool::Kind::scale && f.state.tool.local);
    // The toolbar's smallest step, a float (0.0099999998 as a double), is taken.
    GIANT_CHECK(f.run("set_viewport_tool", {{"snap_position", 0.01f}, {"snap_scale", 0.01f}}).ok);
    for (const char* name : {"pick", "position", "rotation", "scale"}) {
        GIANT_CHECK(f.run("set_viewport_tool", {{"tool", name}}).ok);
        GIANT_CHECK(std::string(tool_name(f.state.tool.kind)) == name);
    }
}

GIANT_TEST("editor bars: pause_game holds simulating still, a step lets one 1/60 s frame through, and it needs something running") {
    Fixture f;
    // Nothing running: refused.
    GIANT_CHECK(!f.run("pause_game", {{"on", true}}).ok);
    GIANT_CHECK(!f.state.pause.on);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    ai::CommandResult r = f.run("pause_game", {{"on", true}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(r.value["paused"] == true && r.value["simulating"] == true);
    GIANT_CHECK(f.state.pause.take(0.016f) == 0.0f); // held
    GIANT_CHECK(f.state.pause.holds());
    // Steps add up, and each frame takes one.
    GIANT_CHECK(f.run("pause_game", {{"step", 2}}).ok);
    GIANT_CHECK(f.run("pause_game", {{"step", 1}}).ok);
    GIANT_CHECK(f.state.pause.steps == 3);
    GIANT_CHECK(!f.state.pause.holds());
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.state.pause.take(0.033f) == GamePause::k_step_seconds);
    GIANT_CHECK(f.state.pause.take(0.033f) == 0.0f);
    // Steps never pile up past 600.
    for (int i = 0; i < 3; ++i) GIANT_CHECK(f.run("pause_game", {{"step", 600}}).ok);
    GIANT_CHECK(f.state.pause.steps == 600);
    GIANT_CHECK(!f.run("pause_game", {{"on", false}, {"step", 1}}).ok);
    // Resuming drops what steps were left; the game's time goes as the frame's.
    GIANT_CHECK(f.run("pause_game", {{"on", false}}).ok);
    GIANT_CHECK(!f.state.pause.on && f.state.pause.steps == 0);
    GIANT_CHECK(f.state.pause.take(0.02f) == 0.02f);
    // A step while running pauses first.
    GIANT_CHECK(f.run("pause_game", {{"step", 1}}).ok);
    GIANT_CHECK(f.state.pause.on && f.state.pause.steps == 1);
}

GIANT_TEST("editor bars: Play's green and the play banner's amber keep their text readable, hovered and held too") {
    for (const Rgb fill : {k_ok, mix(k_ok, Rgb{255, 255, 255}, 0.15f), mix(k_ok, Rgb{0, 0, 0}, 0.15f)}) {
        GIANT_CHECK(contrast(text_on(k_ok), fill) >= 4.5f); // (the text colour picked once, for the fill at rest)
    }
    GIANT_CHECK(contrast(text_on(k_warn), k_warn) >= 4.5f);
}
