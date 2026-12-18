// Camera rigs: made, changed, removed, undone, refused; follow, orbit and
// fixed rigs set the view where they should, lag as told, stay out of walls;
// blends in and out (field of view handed back); the shake fades; and many
// rigs switched every frame stay cheap.
#include "../src/camera_rigs.h"
#include "../src/editor_commands.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant/sim/physics.h"

#include "giant_test.h"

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
    CameraRigs rigs;
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    RigTargets targets;
    Fixture() {
        state.camera_rigs = &rigs;
        state.play = &play;
        register_camera_rig_commands(commands, state);
        targets.player_feet = DVec3{0.0, 0.0, 0.0};
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A frame: the player's eyes put the camera at `eye` first (as play does), then the rigs.
    void frame(double seconds = 1.0 / 60.0, DVec3 eye = {0.0, 1.7, 0.0}) {
        state.camera.position = eye;
        state.camera.yaw_degrees = targets.player_yaw;
        state.camera.pitch_degrees = 0.0f;
        rigs.apply(state.scene, targets, state.camera, seconds);
    }
    world::CameraRig& add(world::CameraRig r) {
        state.scene.camera_rigs.push_back(std::move(r));
        return state.scene.camera_rigs.back();
    }
};

bool near(double a, double b, double within = 1e-3) { return std::abs(a - b) <= within; }
bool near(const DVec3& a, const DVec3& b, double within = 1e-3) {
    return near(a.x, b.x, within) && near(a.y, b.y, within) && near(a.z, b.z, within);
}

world::CameraRig rig(const char* name, world::CameraRigKind kind) {
    world::CameraRig r;
    r.name = name;
    r.kind = kind;
    r.damping = 0.0f;
    r.look_damping = 0.0f;
    r.collide = false;
    return r;
}

} // namespace

GIANT_TEST("camera rig commands: made, changed field by field, removed, undone, refused; use and shake only in play") {
    Fixture f;
    ai::CommandResult r = f.run("set_camera_rig", {{"name", "behind"}});
    GIANT_CHECK(r.ok && r.value["kind"] == "follow" && r.value["offset"][2] == -6.0 && f.state.scene.camera_rigs.size() == 1);
    r = f.run("set_camera_rig", {{"name", "behind"}, {"kind", "orbit"}, {"distance", 12}, {"fov", 40}});
    GIANT_CHECK(r.ok && f.state.scene.camera_rigs[0].kind == world::CameraRigKind::orbit && f.state.scene.camera_rigs[0].distance == 12.0f &&
                f.state.scene.camera_rigs[0].offset.z == -6.0f);
    GIANT_CHECK(f.commands.undo() && f.state.scene.camera_rigs[0].kind == world::CameraRigKind::follow && f.commands.redo());
    const usize steps = f.commands.undo_names().size();
    GIANT_CHECK(f.run("set_camera_rig", {{"name", "behind"}, {"distance", 12}}).ok && f.commands.undo_names().size() == steps);
    GIANT_CHECK(!f.run("set_camera_rig", {{"name", "x"}, {"fov", 5}}).ok && !f.run("set_camera_rig", {{"name", "x"}, {"pitch", 90}}).ok);
    GIANT_CHECK(!f.run("set_camera_rig", {{"name", "two\nlines"}}).ok && f.state.scene.camera_rigs.size() == 1);
    GIANT_CHECK(f.run("get_camera_rigs").value["rigs"].size() == 1);
    // Not playing: refused.
    GIANT_CHECK(!f.run("use_camera_rig", {{"name", "behind"}}).ok && !f.run("shake_camera").ok);
    GIANT_CHECK(f.play.start(f.state.scene, f.state.camera, f.state.scene_generation));
    GIANT_CHECK(!f.run("use_camera_rig", {{"name", "nope"}}).ok);
    r = f.run("use_camera_rig", {{"name", "behind"}, {"blend", 0}});
    GIANT_CHECK(r.ok && r.value["active"] == "behind" && f.run("get_camera_rigs").value["playing"]["active"] == "behind");
    GIANT_CHECK(f.run("shake_camera", {{"strength", 0.3}}).value["trauma"].get<double>() > 0.29);
    GIANT_CHECK(f.run("remove_camera_rig", {{"name", "behind"}}).ok && f.state.scene.camera_rigs.empty());
    GIANT_CHECK(!f.run("remove_camera_rig", {{"name", "behind"}}).ok && f.commands.undo() && f.state.scene.camera_rigs.size() == 1);
}

GIANT_TEST("camera rigs: follow stands behind what it follows, turned with it; orbit goes round; fixed looks at it or along its own way") {
    Fixture f;
    world::Entity cart;
    cart.name = "cart";
    cart.transform.position = {100.0, 0.0, 50.0};
    const world::EntityId id = f.state.scene.add(cart);
    world::CameraRig follow = rig("follow", world::CameraRigKind::follow);
    follow.target = id;
    follow.offset = {0.0f, 2.0f, -6.0f};
    f.add(follow);
    GIANT_CHECK(f.rigs.use(f.state.scene, "follow", 0.0f));
    f.frame();
    // The cart faces +z: 6 m behind it is -z, looking at its middle (1.5 m up).
    GIANT_CHECK(near(f.state.camera.position, {100.0, 2.0, 44.0}));
    GIANT_CHECK(near(f.state.camera.yaw_degrees, 180.0, 1e-2) || near(f.state.camera.yaw_degrees, -180.0, 1e-2));
    GIANT_CHECK(f.state.camera.pitch_degrees < 0.0f && f.rigs.drives());
    // Turned a quarter (its front now +x): the camera swings behind it, to -x.
    f.state.scene.modify(id)->transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 1.5707963f);
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {94.0, 2.0, 50.0}));
    // The player as target: behind where it looks.
    world::CameraRig& mine = f.add(rig("mine", world::CameraRigKind::follow));
    mine.offset = {1.0f, 2.0f, -4.0f};
    f.targets.player_yaw = 90.0f; // (looking down -x)
    GIANT_CHECK(f.rigs.use(f.state.scene, "mine", 0.0f));
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {4.0, 2.0, -1.0}) && near(f.state.camera.yaw_degrees, 90.0 - std::atan2(1.0, 4.0) * 0.0, 20.0));
    // Orbit: 10 m out, 30 degrees above, going round 90 degrees a second.
    world::CameraRig& orbit = f.add(rig("orbit", world::CameraRigKind::orbit));
    orbit.distance = 10.0f;
    orbit.pitch_degrees = 30.0f;
    orbit.orbit_speed = 90.0f;
    orbit.look_offset = {0.0f, 0.0f, 0.0f};
    GIANT_CHECK(f.rigs.use(f.state.scene, "orbit", 0.0f));
    f.frame(0.0);
    GIANT_CHECK(near(f.state.camera.position, {0.0, 5.0, 10.0 * std::cos(30.0 * 3.14159265 / 180.0)}) && near(f.state.camera.pitch_degrees, -30.0, 1e-2));
    for (int i = 0; i < 60; ++i) f.frame(1.0 / 60.0);
    const DVec3 p = f.state.camera.position;
    GIANT_CHECK(near(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z), 10.0) && p.x > 8.0); // (a quarter round)
    // Fixed: looking at what it follows, or along its own yaw and pitch.
    world::CameraRig& fixed = f.add(rig("fixed", world::CameraRigKind::fixed));
    fixed.position = {0.0, 1.5, 20.0};
    GIANT_CHECK(f.rigs.use(f.state.scene, "fixed", 0.0f));
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {0.0, 1.5, 20.0}) && near(f.state.camera.yaw_degrees, 0.0, 1e-2) && near(f.state.camera.pitch_degrees, 0.0, 1e-2));
    f.state.scene.camera_rigs.back().look_at = false;
    f.state.scene.camera_rigs.back().yaw_degrees = 45.0f;
    f.state.scene.camera_rigs.back().pitch_degrees = -10.0f;
    f.frame();
    GIANT_CHECK(near(f.state.camera.yaw_degrees, 45.0, 1e-2) && near(f.state.camera.pitch_degrees, -10.0, 1e-2));
    // What it follows gone: held where it was.
    GIANT_CHECK(f.rigs.use(f.state.scene, "follow", 0.0f));
    f.frame();
    const DVec3 was = f.state.camera.position;
    (void)f.state.scene.remove(id);
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, was));
}

GIANT_TEST("camera rigs: damping lags, blends ease in and out the short way round, the field of view handed back") {
    Fixture f;
    world::CameraRig high = rig("high", world::CameraRigKind::fixed);
    high.position = {0.0, 50.0, 0.0};
    high.look_at = false;
    high.yaw_degrees = 170.0f;
    high.pitch_degrees = -60.0f;
    high.fov_degrees = 30.0f;
    f.add(high);
    f.state.camera.vertical_fov_degrees = 70.0f;
    f.targets.player_yaw = -170.0f;
    f.frame();
    GIANT_CHECK(!f.rigs.drives() && near(f.state.camera.position, {0.0, 1.7, 0.0}) && f.state.camera.vertical_fov_degrees == 70.0f);
    GIANT_CHECK(f.rigs.use(f.state.scene, "high", 1.0f));
    for (int i = 0; i < 30; ++i) f.frame(1.0 / 60.0);
    // Halfway (eased: half at half time), the yaw the short way (through 180, not through 0), fov between.
    GIANT_CHECK(near(f.state.camera.position.y, 25.85, 0.05) && std::abs(f.state.camera.yaw_degrees) > 170.0f);
    GIANT_CHECK(near(f.state.camera.vertical_fov_degrees, 50.0, 0.5) && near(f.rigs.blended(), 0.5, 0.02));
    for (int i = 0; i < 40; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(near(f.state.camera.position, {0.0, 50.0, 0.0}) && f.state.camera.vertical_fov_degrees == 30.0f && f.rigs.blended() == 1.0f);
    // Back to the player's eyes: blended, then let go, its own field of view again.
    GIANT_CHECK(f.rigs.use(f.state.scene, "", 0.5f));
    f.frame(0.25);
    GIANT_CHECK(f.rigs.drives() && f.state.camera.position.y > 2.0);
    for (int i = 0; i < 20; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(!f.rigs.drives() && near(f.state.camera.position, {0.0, 1.7, 0.0}) && f.state.camera.vertical_fov_degrees == 70.0f);
    // Damping: a follow rig 0.5 s behind; what it follows jumps 10 m: after 0.5 s it has come about 63% of the way.
    world::CameraRig lag = rig("lag", world::CameraRigKind::follow);
    lag.damping = 0.5f;
    f.add(lag);
    f.targets.player_yaw = 0.0f;
    GIANT_CHECK(f.rigs.use(f.state.scene, "lag", 0.0f));
    f.frame();
    const double z0 = f.state.camera.position.z;
    f.targets.player_feet = DVec3{0.0, 0.0, -10.0};
    for (int i = 0; i < 30; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(near(z0 - f.state.camera.position.z, 6.32, 0.1));
    // Removed while in use: back to the player's eyes.
    f.state.scene.camera_rigs.clear();
    f.frame();
    GIANT_CHECK(f.rigs.active().empty());
}

GIANT_TEST("camera rigs: a colliding rig stops short of a wall between it and what it looks at, at once") {
    Fixture f;
    sim::BodyDesc wall;
    wall.parts.push_back({sim::BoxShape{{5.0f, 5.0f, 0.25f}}});
    wall.position = {0.0, 2.0, 4.0};
    (void)f.physics.world().add(wall);
    f.targets.physics = &f.physics.world();
    world::CameraRig back = rig("back", world::CameraRigKind::follow);
    back.offset = {0.0f, 1.5f, -8.0f}; // (player looks down -z: behind it is +z, past the wall)
    back.collide = true;
    back.damping = 0.3f;
    f.add(back);
    GIANT_CHECK(f.rigs.use(f.state.scene, "back", 0.0f));
    f.frame();
    // In front of the wall's face (z 3.75), 0.3 m off it along the line.
    GIANT_CHECK(f.state.camera.position.z < 3.75 && f.state.camera.position.z > 3.0);
    f.state.scene.camera_rigs[0].collide = false;
    for (int i = 0; i < 60; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(f.state.camera.position.z > 7.9);
}

GIANT_TEST("camera rigs: the shake is felt as trauma squared, smooth, bounded, and fades over its seconds") {
    Fixture f;
    f.frame();
    f.rigs.shake(1.0f, 1.0f, 2.0f); // (slow, to see it is smooth: no step past what its rate allows)
    double most = 0.0;
    float last_yaw = 0.0f;
    float biggest_step = 0.0f;
    for (int i = 0; i < 30; ++i) {
        f.frame(1.0 / 60.0);
        most = std::max(most, std::abs(static_cast<double>(f.state.camera.yaw_degrees)));
        if (i > 0) biggest_step = std::max(biggest_step, std::abs(f.state.camera.yaw_degrees - last_yaw));
        last_yaw = f.state.camera.yaw_degrees;
        GIANT_CHECK(std::abs(f.state.camera.pitch_degrees) <= CameraRigs::k_shake_degrees + 1e-3f);
        GIANT_CHECK(near(f.state.camera.position, {0.0, 1.7, 0.0}, CameraRigs::k_shake_metres * 1.8));
    }
    GIANT_CHECK(most > 0.3 && most <= CameraRigs::k_shake_degrees && biggest_step < 2.0f);
    for (int i = 0; i < 40; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(f.rigs.trauma() == 0.0f && f.state.camera.yaw_degrees == 0.0f);
    // A small knock barely moves it (0.2 -> 4%).
    f.rigs.shake(0.2f, 1.0f, 15.0f);
    double small = 0.0;
    for (int i = 0; i < 30; ++i) {
        f.frame(1.0 / 60.0);
        small = std::max(small, std::abs(static_cast<double>(f.state.camera.yaw_degrees)));
    }
    GIANT_CHECK(small < 0.2);
    // Play stopped: gone.
    f.rigs.shake(1.0f, 5.0f, 15.0f);
    f.rigs.stop();
    GIANT_CHECK(f.rigs.trauma() == 0.0f && f.rigs.active().empty());
}

GIANT_TEST("camera rigs: a blend to a view behind keeps its way round, a quick turn swings round the player, a giant is framed at her size") {
    Fixture f;
    // A fixed rig looking back at the player (yaw about 180 from the player's): the player's feet wobbling a
    // centimetre each way must not flip the blend from one way round to the other.
    world::CameraRig back = rig("back", world::CameraRigKind::fixed);
    back.position = {0.0, 1.7, -20.0};
    f.add(back);
    f.frame();
    GIANT_CHECK(f.rigs.use(f.state.scene, "back", 1.0f));
    float last = f.state.camera.yaw_degrees;
    float biggest = 0.0f;
    for (int i = 0; i < 70; ++i) {
        f.targets.player_feet = DVec3{(i % 2 == 0 ? 0.01 : -0.01), 0.0, 0.0};
        f.frame(1.0 / 60.0);
        biggest = std::max(biggest, std::abs(std::remainder(f.state.camera.yaw_degrees - last, 360.0f)));
        last = f.state.camera.yaw_degrees;
    }
    GIANT_CHECK(biggest < 10.0f);
    // A follow rig 6 m behind with lag; the player flicks round 180 degrees: the camera goes round, not through.
    world::CameraRig behind = rig("behind", world::CameraRigKind::follow);
    behind.damping = 0.3f;
    behind.look_offset = {0.0f, 0.0f, 0.0f};
    behind.offset = {0.0f, 0.0f, -6.0f};
    f.add(behind);
    f.targets.player_feet = DVec3{0.0, 0.0, 0.0};
    f.targets.player_yaw = 0.0f;
    GIANT_CHECK(f.rigs.use(f.state.scene, "behind", 0.0f));
    f.frame();
    f.targets.player_yaw = 180.0f;
    double nearest = 1e9;
    for (int i = 0; i < 120; ++i) {
        f.frame(1.0 / 60.0);
        const DVec3 p = f.state.camera.position;
        nearest = std::min(nearest, std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z));
    }
    GIANT_CHECK(nearest > 5.9 && near(f.state.camera.position, {0.0, 0.0, -6.0}, 0.05));
    // A giant 50 times a person's size: her offset and look point 50 times as far (unless told not to).
    world::Entity giant;
    giant.name = "her";
    giant.transform.scale = {50.0f, 50.0f, 50.0f};
    const world::EntityId her = f.state.scene.add(giant);
    world::CameraRig hers = rig("hers", world::CameraRigKind::follow);
    hers.target = her;
    f.add(hers);
    GIANT_CHECK(f.rigs.use(f.state.scene, "hers", 0.0f));
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {0.0, 125.0, -300.0}));
    f.state.scene.camera_rigs.back().scale_with_target = false;
    GIANT_CHECK(f.rigs.use(f.state.scene, "", 0.0f) && f.rigs.use(f.state.scene, "hers", 0.0f));
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {0.0, 2.5, -6.0}));
}

GIANT_TEST("camera rigs: what it looks at inside its target's own body does not pull it in; nothing shown, nothing driven; first use blends") {
    Fixture f;
    world::Entity statue;
    statue.name = "statue";
    statue.transform.position = {0.0, 0.0, 0.0};
    const world::EntityId id = f.state.scene.add(statue);
    sim::BodyDesc body;
    body.parts.push_back({sim::BoxShape{{1.0f, 3.0f, 1.0f}}});
    body.position = {0.0, 3.0, 0.0};
    body.user = id;
    (void)f.physics.world().add(body);
    f.targets.physics = &f.physics.world();
    world::CameraRig round = rig("round", world::CameraRigKind::orbit);
    round.target = id;
    round.distance = 10.0f;
    round.collide = true;
    f.add(round);
    // Used before any frame: it blends in from the first frame's view, not a cut.
    GIANT_CHECK(f.rigs.use(f.state.scene, "round", 1.0f));
    f.frame();
    GIANT_CHECK(near(f.state.camera.position, {0.0, 1.7, 0.0}, 0.05));
    for (int i = 0; i < 70; ++i) f.frame(1.0 / 60.0);
    const DVec3 p = f.state.camera.position - DVec3{0.0, 1.5, 0.0};
    GIANT_CHECK(near(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z), 10.0, 0.05));
    // Following one not there yet: the player's eyes stay, and nothing counts as driving (no figure shown).
    world::CameraRig ghost = rig("ghost", world::CameraRigKind::follow);
    ghost.target = 999999;
    ghost.sway = 5.0f;
    f.add(ghost);
    GIANT_CHECK(f.rigs.use(f.state.scene, "", 0.0f) && f.rigs.use(f.state.scene, "ghost", 0.0f));
    f.frame();
    GIANT_CHECK(!f.rigs.drives() && near(f.state.camera.position, {0.0, 1.7, 0.0}) && f.state.camera.pitch_degrees == 0.0f);
    // (Nor while blending into it.)
    GIANT_CHECK(f.rigs.use(f.state.scene, "", 0.0f));
    f.frame();
    GIANT_CHECK(f.rigs.use(f.state.scene, "ghost", 1.0f));
    f.frame();
    GIANT_CHECK(!f.rigs.drives());
    // A short knock after a long shake nearly over lasts its own seconds.
    f.rigs.stop();
    f.rigs.shake(1.0f, 10.0f, 10.0f);
    for (int i = 0; i < 36; ++i) f.frame(0.25); // (9 s: 0.1 left, a second more)
    f.rigs.shake(1.0f, 0.2f, 10.0f);            // (over when that would be: a second, not ten)
    for (int i = 0; i < 66; ++i) f.frame(1.0 / 60.0);
    GIANT_CHECK(f.rigs.trauma() == 0.0f);
}

GIANT_TEST("camera rigs stress: 256 rigs switched every frame over 256 entities, blended, colliding, shaken, stay cheap") {
    Fixture f;
    sim::BodyDesc ground;
    ground.parts.push_back({sim::BoxShape{{500.0f, 0.5f, 500.0f}}});
    ground.position = {0.0, -0.5, 0.0};
    (void)f.physics.world().add(ground);
    f.targets.physics = &f.physics.world();
    for (int i = 0; i < 256; ++i) {
        world::Entity e;
        e.name = "e" + std::to_string(i);
        e.transform.position = {static_cast<double>(i), 0.0, static_cast<double>(i % 16)};
        const world::EntityId id = f.state.scene.add(e);
        world::CameraRig r = rig(("r" + std::to_string(i)).c_str(), static_cast<world::CameraRigKind>(i % 3));
        r.target = id;
        r.collide = true;
        r.damping = 0.2f;
        r.sway = 1.0f;
        r.orbit_speed = 30.0f;
        r.position = {static_cast<double>(i), 5.0, 30.0};
        f.add(r);
    }
    constexpr int k_frames = 2000;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < k_frames; ++i) {
        if (i % 7 == 0) (void)f.rigs.use(f.state.scene, "r" + std::to_string((i * 37) % 256), 0.3f);
        if (i % 50 == 0) f.rigs.shake(0.5f, 0.5f, 20.0f);
        f.frame(1.0 / 60.0);
        GIANT_CHECK(std::isfinite(f.state.camera.position.x) && std::isfinite(f.state.camera.yaw_degrees) &&
                    f.state.camera.pitch_degrees >= -89.0f && f.state.camera.pitch_degrees <= 89.0f);
    }
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / k_frames;
    std::printf("    256 rigs switched every 7 frames, blended, colliding, shaken: %.2f us a frame\n", us);
    GIANT_CHECK(us < 5000.0); // (debug + sanitizers; a release frame is a few microseconds)
}
