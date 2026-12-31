// Kicks: a leg swung at any size, by the pose alone; a pane breaks and brick
// holds for a person, a wall gives for one twice as tall, a building snapped
// together from parts comes down for a giantess; one too far off walks up and
// turns first.
#include "../src/animation_state.h"
#include "../src/audio_state.h"
#include "../src/editor_commands.h"
#include "../src/growth_state.h"
#include "../src/hand_state.h"
#include "../src/kick_state.h"
#include "../src/limb_state.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::string figure_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_kick_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "kicker.glb";
    const std::vector<u8> bytes = geometry::testing::skinned_creator_reacher();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

constexpr double k_frame = 1.0 / 60.0;

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    GrowthState growth;
    HandState hands;
    KickState kicks;
    LimbState limbs;
    EditorState state;
    std::string file = figure_file();
    Fixture() {
        state.meshes = &meshes;
        state.animation = &animation;
        state.physics = &physics;
        state.play = &play;
        state.nav = &nav;
        state.walkers = &walkers;
        state.growth = &growth;
        state.hands = &hands;
        state.kicks = &kicks;
        state.limbs = &limbs;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_growth_commands(commands, state);
        register_hand_commands(commands, state);
        register_kick_commands(commands, state);
        register_limb_commands(commands, state);
        connect_walkers(state);
        connect_growth(state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {240, 1, 240}}}).ok);
        // Parts to build with: a wall panel of concrete, one of glass, a floor.
        const auto part = [&](const char* name, const Json& scale, const char* surface, double y) {
            Json piece{{"name", name}, {"shape", "cube"}, {"position", {0, y, 0}}, {"scale", scale}, {"surface", surface}};
            if (std::string(surface) == "glass") piece["glass"] = true;
            GIANT_CHECK(run("create_kit", {{"name", name}, {"pieces", Json::array({piece})}, {"breakable", true}}).ok);
        };
        part("panel", {2, 3, 0.2}, "concrete", 1.5);
        part("pane", {2, 3, 0.03}, "glass", 1.5);
        part("slab", {4, 0.2, 4}, "concrete", 0.1);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId figure(double x = 0.0, double z = 0.0, float size = 1.0f) {
        const ai::CommandResult r =
            run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}, {"scale", {size, size, size}}, {"body", "none"}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    world::EntityId kit(const char* name, double x, double y, double z, float turn = 0.0f) {
        const ai::CommandResult r = run("create_entity", {{"shape", "kit"}, {"kit", name}, {"position", {x, y, z}}, {"rotation", {{"yaw", turn}}}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    HandState::Around around() { return {state.scene, physics, animation, meshes, &growth, &walkers, &play}; }
    void frame(double seconds = k_frame) {
        nav.follow(state.scene, state.scene.untaken_changes());
        nav.update(state.scene);
        const world::SceneChanges changes = state.scene.take_changes();
        walkers.before_step(state.scene, seconds);
        physics.update(state.scene, changes, seconds);
        walkers.after_step();
        growth.place(state.scene, {&physics.poses()}, &walkers.poses());
        hands.update(around(), seconds);
        kicks.update({around(), &walkers}, seconds);
        animation.update(state.scene, meshes, changes, seconds);
        hands.follow(around(), seconds);
        limbs.update({state.scene, physics, animation, meshes, &growth, &walkers, &hands, state.camera.position, seconds});
        growth.update(state.scene, physics.simulating(), physics.runs(), seconds);
    }
    void frames(double seconds, double each = k_frame) {
        for (int i = 0; i < static_cast<int>(seconds / each + 0.5); ++i) frame(each);
    }
    void simulate() {
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        growth.follow(state.scene, true, physics.runs());
        frames(0.3);
    }
    // One kick from its start to its end: what came of it.
    KickState::Kick kick(world::EntityId id, Json args = Json::object(), double each = k_frame, double most = 60.0) {
        args["id"] = id;
        const ai::CommandResult r = run("kick", args);
        if (!r.ok) std::fprintf(stderr, "kick refused: %s\n", r.error.c_str());
        GIANT_CHECK(r.ok);
        for (double t = 0.0; t < most && kicks.find(id) != nullptr; t += each) {
            const KickState::Kick* k = kicks.find(id);
            // (The map is made on other threads: they get their time as it walks up.)
            if (k->stage == KickState::Stage::approaching) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            frame(each);
        }
        GIANT_CHECK(kicks.find(id) == nullptr && !kicks.done().empty() && !animation.kicks(id));
        return kicks.done().empty() ? KickState::Kick{} : kicks.done().back();
    }
    DVec3 joint(world::EntityId id, const char* name) {
        const AnimationState::Animated* a = animation.find(id);
        GIANT_CHECK(a != nullptr);
        if (a == nullptr) return {};
        for (usize j = 0; j < a->skinned->skeleton.size(); ++j) {
            if (a->skinned->skeleton.names[j] != name) continue;
            const Mat4& m = a->model[j];
            const world::Entity* e = state.scene.find(id);
            return e->transform.position + DVec3{static_cast<double>(m.at(0, 3)), static_cast<double>(m.at(1, 3)), static_cast<double>(m.at(2, 3))};
        }
        GIANT_CHECK(false);
        return {};
    }
};

} // namespace

GIANT_TEST("kicks: a person's kick breaks a pane; brick and concrete hold however often, unmarked; the foot stops there") {
    Fixture f;
    const world::EntityId glazier = f.figure(-10.0, 0.0);
    const world::EntityId mason = f.figure(10.0, 0.0);
    const world::EntityId pane = f.kit("pane", -10.0, 0.0, 0.75);
    const world::EntityId panel = f.kit("panel", 10.0, 0.0, 0.85);
    f.simulate();
    for (int i = 0; i < 12; ++i) {
        const KickState::Kick held = f.kick(mason);
        GIANT_CHECK(held.hit && held.held && held.loosened == 0 && held.entity_hit == panel);
        GIANT_CHECK(held.point.z > 0.7 && held.point.z < 0.8);
    }
    GIANT_CHECK(f.run("get_physics").value["marks"]["count"] == 0);
    // Its ankle never comes nearer the wall than its foot is long: the toe on the wall, not in it.
    // And its leg's rush is told once, before its foot is there.
    f.kicks.clear_sounds();
    GIANT_CHECK(f.run("kick", {{"id", mason}}).ok);
    double nearest = 1e9;
    bool told_before = false;
    for (int i = 0; i < 2000 && f.kicks.find(mason) != nullptr; ++i) {
        f.frame();
        const KickState::Kick* k = f.kicks.find(mason);
        if (k == nullptr) break;
        nearest = std::min(nearest, 0.75 - f.joint(mason, "CC_Base_R_Foot").z);
        if (!k->hit && !f.kicks.sounds().empty()) told_before = true;
    }
    GIANT_CHECK(f.kicks.find(mason) == nullptr);
    std::printf("    ankle came to %.3f m of the wall\n", nearest);
    GIANT_CHECK(nearest > 0.11 && nearest < 0.2); // (0.098 when it stopped a look late)
    GIANT_CHECK(told_before && f.kicks.sounds().size() == 1);
    if (f.kicks.sounds().size() == 1) {
        const KickState::Sound heard = f.kicks.sounds()[0];
        GIANT_CHECK(heard.speed > 8.0f && heard.tall > 0.8f && heard.tall < 1.2f && std::fabs(heard.at.x - 10.0) < 1.0);
    }
    // Played: heard from where the camera is, once, and not again.
    AudioState audio;
    f.state.audio = &audio;
    GIANT_CHECK(audio.find("swing").has_value());
    GIANT_CHECK(sound_kicks(f.state) == 1);
    GIANT_CHECK(f.kicks.sounds().empty() && sound_kicks(f.state) == 0);
    f.state.audio = nullptr;
    // As loud as a step at a person's size, a gust at a giant's, never past what the mixer is given; as slow as her steps are.
    GIANT_CHECK(swing_loudness(1.0f, 12.0f) > 0.15f && swing_loudness(1.0f, 12.0f) < 0.6f);
    GIANT_CHECK(swing_loudness(10.0f, 38.0f) > 10.0f * swing_loudness(1.0f, 12.0f) && swing_loudness(1000.0f, 400.0f) <= 120.0f);
    GIANT_CHECK(swing_loudness(NAN, 1.0f) == 0.0f && swing_loudness(-1.0f, 1.0f) == 0.0f);
    for (const float tall : {0.5f, 1.0f, 10.0f, 100.0f, 1000.0f}) GIANT_CHECK(std::fabs(KickState::swing_rate(tall) - AudioState::size_rate(tall)) < 1e-4f);
    // Through a pane to the wall behind it: the foot stops at the wall, not where the pane was.
    const world::EntityId both = f.figure(30.0, 0.0);
    f.kit("pane", 30.0, 0.0, 0.75);
    const world::EntityId back = f.kit("panel", 30.0, 0.0, 0.95);
    f.frames(0.3);
    GIANT_CHECK(f.run("kick", {{"id", both}}).ok);
    double to_wall = 1e9;
    for (int i = 0; i < 2000 && f.kicks.find(both) != nullptr; ++i) {
        f.frame();
        if (f.kicks.find(both) != nullptr) to_wall = std::min(to_wall, 0.85 - f.joint(both, "CC_Base_R_Foot").z);
    }
    const KickState::Kick stopped = f.kicks.done().back();
    std::printf("    through a pane: ankle came to %.3f m of the wall behind it (held %d, loosened %zu)\n", to_wall, stopped.held ? 1 : 0, stopped.loosened);
    (void)back;
    GIANT_CHECK(stopped.hit && stopped.held && stopped.loosened >= 1);
    // (Its toes on the wall at the far end of its reach, where the foot rises more than it goes on: 0.042 when only
    // what lay on the foot's way was looked for.)
    GIANT_CHECK(to_wall > 0.11 && to_wall < 0.16);
    f.kicks.clear_sounds();
    const KickState::Kick through = f.kick(glazier);
    GIANT_CHECK(f.kicks.sounds().size() == 1);
    GIANT_CHECK(through.hit && !through.held && through.loosened >= 1 && through.entity_hit == pane);
    GIANT_CHECK(through.surface == world::Surface::glass);
    GIANT_CHECK(through.speed > 8.0f && through.speed < 25.0f && through.impulse > 60.0f && through.impulse < 300.0f);
    GIANT_CHECK(f.physics.bodies().stats().loose_pieces + f.physics.bodies().stats().rubble >= 1);
}

GIANT_TEST("kicks: a wall that holds, near or at the far end of a swing, low or high: the toes stop on it, not in it") {
    Fixture f;
    struct Case {
        float size;
        double wall; // its near side, of the figure's size before it
        double high; // where it aims, of its size
        double turn; // degrees the wall is turned
        world::EntityId id = 0;
    };
    std::vector<Case> cases;
    for (const float size : {0.5f, 1.0f, 3.0f, 10.0f}) {
        for (const double wall : {0.45, 0.6, 0.75, 0.85, 0.95}) {
            for (const double high : {0.3, 0.6, 0.9}) cases.push_back({size, wall, high, 0.0});
        }
        cases.push_back({size, 0.7, 0.6, 25.0});
        cases.push_back({size, 0.7, 0.6, -25.0});
    }
    double x = 0.0;
    for (usize i = 0; i < cases.size(); ++i) {
        Case& c = cases[i];
        const double s = static_cast<double>(c.size);
        const DVec3 at{x, 0.0, -100.0};
        x += 6.0 * s;
        c.id = f.figure(at.x, at.z, c.size);
        // (Fixed, and no kit: it holds whoever kicks it. Its near face goes through (0, wall) however it is turned.)
        const double yaw = c.turn * 3.14159265358979 / 180.0;
        const double half = 0.1 * s;
        GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {at.x + std::sin(yaw) * half, 1.5 * s, at.z + c.wall * s + std::cos(yaw) * half}},
                                            {"scale", {4.0 * s, 3.0 * s, 2.0 * half}}, {"rotation", {{"yaw", c.turn}}}, {"body", "fixed"}}).ok);
    }
    f.simulate();
    for (const double each : {1.0 / 60.0, 1.0 / 20.0}) {
        double worst = 1e9, loosest = -1e9;
        usize met = 0;
        for (const Case& c : cases) {
            const double s = static_cast<double>(c.size);
            const DVec3 feet = f.state.scene.find(c.id)->transform.position;
            // (Too far for so low a kick: refused, as it should be.)
            const bool far = c.wall > 0.9 || (c.wall > 0.8 && c.high < 0.8) || (c.wall > 0.72 && c.high < 0.4);
            const bool goes = f.run("kick", {{"id", c.id}, {"at", {feet.x, c.high * s, feet.z + c.wall * s}}, {"walk", false}}).ok;
            GIANT_CHECK(goes != far);
            if (!goes) continue;
            const double yaw = c.turn * 3.14159265358979 / 180.0;
            double nearest = 1e9;
            for (int i = 0; i < 4000 && f.kicks.find(c.id) != nullptr; ++i) {
                f.frame(each);
                const KickState::Kick* k = f.kicks.find(c.id);
                const AnimationState::Animated* a = f.animation.find(c.id);
                if (k == nullptr || a == nullptr) break;
                // The tip of its toes as it is drawn: as its foot is at rest, turned as that joint is.
                const u32 joint = k->joints.foot[k->side];
                // (This figure's joints have no turn of their own at rest.)
                const Vec4 tip = a->model[joint] * Vec4{0.0f, -k->build.ankle, k->build.foot, 1.0f};
                const double off = (c.wall - static_cast<double>(tip.z)) * std::cos(yaw) - static_cast<double>(tip.x) * std::sin(yaw);
                nearest = std::min(nearest, off);
            }
            const KickState::Kick& k = f.kicks.done().back();
            GIANT_CHECK(k.held);
            if (!k.held) continue;
            ++met;
            worst = std::min(worst, nearest);
            loosest = std::max(loosest, nearest);
        }
        std::printf("    at %.0f a second: %zu of %zu met their wall, toes %.3f to %.3f of a person's metre before it\n", 1.0 / each, met, cases.size(), worst, loosest);
        GIANT_CHECK(met == 44);
        GIANT_CHECK(worst > -0.005 && loosest < 0.04);
    }
}

GIANT_TEST("kicks: a thin post is hit where it is aimed at; a wall behind is not kicked; a kerb before the wall is gone over") {
    Fixture f;
    const auto box = [&](double x, double y, double z, const Json& scale, const char* body) {
        const ai::CommandResult r = f.run("create_entity", {{"shape", "cube"}, {"position", {x, y, z}}, {"scale", scale}, {"body", body}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    };
    struct Post {
        world::EntityId id, post;
        DVec3 at;
    };
    std::vector<Post> posts;
    double x = 0.0;
    for (const float size : {1.0f, 1.6f, 4.0f}) {
        const double s = static_cast<double>(size);
        for (const double beside : {-0.25, -0.1, 0.0, 0.2}) {
            for (const double off : {0.5, 0.7}) {
                x += 4.0 * s;
                const world::EntityId id = f.figure(x, 0.0, size);
                const world::EntityId post = box(x + beside * s, 1.0 * s, off * s, {0.06 * s, 2.0 * s, 0.06 * s}, "fixed");
                posts.push_back({id, post, {x + beside * s, 0.5 * s, (off - 0.03) * s}});
            }
        }
    }
    // A wall close behind one, a pane behind another, and what each kicks before it.
    const world::EntityId backed = f.figure(-10.0, 0.0);
    const world::EntityId behind = box(-10.0, 1.5, -0.55, {3.0, 3.0, 0.2}, "fixed");
    const world::EntityId front = box(-10.0, 1.5, 0.75, {3.0, 3.0, 0.2}, "fixed");
    const world::EntityId glazed = f.figure(-20.0, 0.0);
    const world::EntityId pane = f.kit("pane", -20.0, 0.0, -0.53); // (where her toes are drawn back to, not her ankle)
    // A kerb no higher than its shin on the way to the wall.
    const world::EntityId curbed = f.figure(-30.0, 0.0);
    const world::EntityId kerb = box(-30.0, 0.09, 0.42, {3.0, 0.18, 0.1}, "fixed");
    const world::EntityId wall = box(-30.0, 1.5, 0.8, {3.0, 3.0, 0.2}, "fixed");
    f.simulate();
    for (const Post& p : posts) {
        const KickState::Kick k = f.kick(p.id, {{"at", {p.at.x, p.at.y, p.at.z}}, {"walk", false}});
        GIANT_CHECK(k.hit && k.held && k.entity_hit == p.post);
    }
    const KickState::Kick b = f.kick(backed, {{"at", {-10.0, 0.5, 0.65}}, {"walk", false}});
    GIANT_CHECK(b.held && b.entity_hit == front && b.entity_hit != behind && b.speed > 5.0f);
    const KickState::Kick g = f.kick(glazed, {{"at", {-20.0, 0.5, 0.6}}, {"walk", false}});
    GIANT_CHECK(!g.hit && g.loosened == 0 && f.physics.bodies().stats().loose_pieces == 0);
    (void)pane;
    const KickState::Kick c = f.kick(curbed, {{"at", {-30.0, 0.5, 0.7}}, {"walk", false}});
    GIANT_CHECK(c.held && c.entity_hit == wall && c.entity_hit != kerb);
}

GIANT_TEST("kicks: one whose clip stands with a foot before the other stops with its toes on the wall as well") {
    Fixture f;
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_kick_tests" / "walk.glb";
    const std::vector<u8> bytes = geometry::testing::creator_walk_in_place();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const auto added = f.run("add_animations", {{"path", f.file}, {"files", {path.generic_string()}}});
    GIANT_CHECK(added.ok);
    if (!added.ok) std::fprintf(stderr, "%s\n", added.error.c_str());
    const world::EntityId id = f.figure(0.0, 0.0);
    GIANT_CHECK(f.run("create_entity", {{"shape", "cube"}, {"position", {0, 1.5, 0.8}}, {"scale", {3, 3, 0.2}}, {"body", "fixed"}}).ok);
    f.simulate();
    double worst = 1e9, loosest = -1e9;
    for (const double at : {0.0, 0.12, 0.25, 0.5, 0.75, 0.9}) { // (of its round: either foot first, or lifted)
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "walk"}, {"speed", 1.0}}).ok);
        f.frames(1.0 + at);
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "walk"}, {"speed", 0.0}}).ok);
        f.frames(0.3);
        GIANT_CHECK(f.run("kick", {{"id", id}, {"at", {0.0, 0.6, 0.7}}, {"walk", false}}).ok);
        double nearest = 1e9;
        for (int i = 0; i < 2000 && f.kicks.find(id) != nullptr; ++i) {
            f.frame();
            const KickState::Kick* k = f.kicks.find(id);
            const AnimationState::Animated* a = f.animation.find(id);
            if (k == nullptr || a == nullptr) break;
            if (k->stage != KickState::Stage::striking && k->stage != KickState::Stage::recovering) continue;
            const Vec4 tip = a->model[k->joints.foot[k->side]] * Vec4{0.0f, -k->build.ankle, k->build.foot, 1.0f};
            nearest = std::min(nearest, 0.7 - static_cast<double>(tip.z));
        }
        GIANT_CHECK(f.kicks.done().back().held);
        std::printf("    standing as %.2f s into a walk: toes %.3f from the wall\n", at, nearest);
        worst = std::min(worst, nearest);
        loosest = std::max(loosest, nearest);
    }
    GIANT_CHECK(worst > -0.02 && loosest < 0.08);
}

GIANT_TEST("kicks: glass an earlier blow left in a wall's window goes out before the foot, and does not stop it") {
    Fixture f;
    const Json brick{{"shape", "cube"}, {"surface", "brick"}};
    const auto piece = [&](const Json& at, const Json& scale) {
        Json p = brick;
        p["position"] = at, p["scale"] = scale;
        return p;
    };
    GIANT_CHECK(f.run("create_kit", {{"name", "window"},
                                     {"breakable", true},
                                     {"pieces", {piece({0, 0.05, 0}, {3, 0.1, 0.2}), piece({-1.25, 1.6, 0}, {0.5, 3, 0.2}), piece({1.25, 1.6, 0}, {0.5, 3, 0.2}),
                                                 {{"shape", "cube"}, {"surface", "glass"}, {"glass", true}, {"position", {0, 1.6, 0}}, {"scale", {2, 3, 0.012}}}}}})
                    .ok);
    const world::EntityId id = f.figure();
    const world::EntityId wall = f.kit("window", 0.0, 0.0, 0.75);
    f.simulate();
    // A hole high up; the glass by the foot stays in the frame.
    const ai::CommandResult high = f.run("swing", {{"origin", {0, 2.4, 0}}, {"direction", {0, 0, 1}}, {"reach", 2}});
    GIANT_CHECK(high.ok && high.value["loosened"].get<usize>() >= 1);
    f.frames(2.0);
    const auto left = [&] {
        const auto hit = f.physics.world().raycast({0.0, 0.6, 0.0}, {0.0f, 0.0f, 1.0f}, 2.0);
        return hit && f.physics.bodies().owner_of(hit->body, hit->part).entity == wall && !f.physics.bodies().breaks(hit->body) && f.physics.bodies().breaks(hit->body, hit->part);
    };
    GIANT_CHECK(left());
    const KickState::Kick k = f.kick(id);
    GIANT_CHECK(k.hit && !k.held && k.loosened >= 1 && k.entity_hit == wall && k.surface == world::Surface::glass);
    f.frames(1.0);
    GIANT_CHECK(!left());
}

GIANT_TEST("kicks: the leg goes back, then through, its foot over the ground, the other planted, and all is as it was after") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.run("kick", {{"id", id}, {"foot", "right"}}).ok);
    f.frame();
    const DVec3 stands = f.joint(id, "CC_Base_L_Foot");
    double back = 0.0, ahead = 0.0, low = 1.0, moved = 0.0, high = 0.0;
    while (f.kicks.find(id) != nullptr) {
        f.frame();
        if (!f.animation.kicks(id)) break;
        const DVec3 foot = f.joint(id, "CC_Base_R_Foot"), other = f.joint(id, "CC_Base_L_Foot");
        back = std::min(back, foot.z);
        ahead = std::max(ahead, foot.z);
        low = std::min(low, foot.y);
        high = std::max(high, foot.y);
        const DVec3 d = other - stands;
        moved = std::max(moved, std::sqrt(dot(d, d)));
    }
    GIANT_CHECK(back < -0.3 && ahead > 0.6 && low > 0.045 && high > 0.3 && moved < 0.01);
    const KickState::Kick& done = f.kicks.done().back();
    GIANT_CHECK(!done.hit && done.why.empty() && done.side == 1);
    const ai::CommandResult r = f.run("get_kicks");
    GIANT_CHECK(r.ok && r.value["kicks"].empty() && r.value["done"].size() == 1 && r.value["done"][0]["stage"] == "done" &&
                r.value["done"][0]["hit"] == false);
}

GIANT_TEST("kicks: one twice as tall puts a foot through a panel in a few, one three times in one, at any frame rate") {
    for (const double each : {1.0 / 240.0, 1.0 / 60.0, 1.0 / 15.0, 0.25}) {
        Fixture f;
        const world::EntityId tall = f.figure(-10.0, 0.0, 2.2f);
        const world::EntityId taller = f.figure(10.0, 0.0, 3.2f);
        f.kit("panel", -10.0, 0.0, 1.7);
        f.kit("panel", 10.0, 0.0, 2.4);
        f.simulate();
        usize loosened = 0;
        for (int i = 0; i < 4 && loosened == 0; ++i) loosened = f.kick(tall, Json::object(), each).loosened;
        GIANT_CHECK(loosened >= 1);
        const KickState::Kick once = f.kick(taller, Json::object(), each);
        GIANT_CHECK(once.hit && once.loosened >= 1);
    }
}

GIANT_TEST("kicks: a giantess kicks the foot of a building snapped together from parts, and it comes down") {
    Fixture f;
    // Four storeys of placed panels and slabs, 4 m square: each its own placement.
    const auto building = [&](double x, double z) {
        for (int s = 0; s < 4; ++s) {
            const double y = s * 3.2;
            for (const double side : {-1.0, 1.0}) {
                f.kit("panel", x + side, y, z - 1.9);
                f.kit("panel", x + side, y, z + 1.9);
                f.kit("panel", x - 1.9, y, z + side, 90.0f);
                f.kit(s == 1 ? "pane" : "panel", x + 1.9, y, z + side, 90.0f);
            }
            f.kit("slab", x, y + 3.0, z);
        }
    };
    building(0.0, 12.0);
    building(60.0, 12.0); // (one beside, nobody near it)
    const world::EntityId her = f.figure(0.0, 0.0);
    f.simulate();
    GIANT_CHECK(f.run("grow", {{"id", her}, {"size", 10.0}, {"seconds", 0.0}}).ok);
    f.frames(1.0);
    const usize before = f.physics.bodies().stats().loose_pieces + f.physics.bodies().stats().rubble;
    GIANT_CHECK(before == 0);
    const KickState::Kick k = f.kick(her, {{"at", {0.0, 3.0, 10.0}}});
    GIANT_CHECK(k.hit && k.loosened >= 1 && k.speed > 25.0f && k.impulse > 10000.0f);
    f.frames(4.0);
    const usize after = f.physics.bodies().stats().loose_pieces + f.physics.bodies().stats().rubble;
    GIANT_CHECK(after >= 12);
    // What stood 60 m off stands: a ray down on its roof.
    const auto roof = f.physics.world().raycast({60.0, 30.0, 12.0}, {0.0f, -1.0f, 0.0f}, 40.0);
    GIANT_CHECK(roof && roof->point.y > 12.5);
}

GIANT_TEST("kicks: too far off or facing away it walks up and turns first; told not to walk it says how far it reaches") {
    Fixture f;
    const world::EntityId id = f.figure(0.0, 0.0);
    const world::EntityId pane = f.kit("pane", 0.0, 0.0, -6.0);
    f.simulate();
    ai::CommandResult r = f.run("kick", {{"id", id}, {"target", pane}, {"walk", false}});
    GIANT_CHECK(!r.ok && r.error.find("too far") != std::string::npos);
    r = f.run("kick", {{"id", id}, {"at", {0.0, 0.4, -0.6}}, {"walk", false}});
    GIANT_CHECK(!r.ok && r.error.find("face") != std::string::npos);
    const KickState::Kick k = f.kick(id, {{"target", pane}});
    GIANT_CHECK(k.why.empty() && k.hit && k.entity_hit == pane && k.loosened >= 1);
    const auto feet = f.walkers.feet_of(f.state.scene, id);
    GIANT_CHECK(feet && feet->z < -4.5 && feet->z > -6.0);
}

GIANT_TEST("kicks: what it refuses; hidden, removed, stopped or another scene, it ends") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId cube = f.run("create_entity", {{"shape", "cube"}, {"position", {30, 1, 0}}}).value["id"];
    GIANT_CHECK(!f.run("kick", {{"id", id}}).ok); // not simulating
    f.simulate();
    GIANT_CHECK(!f.run("kick", {{"id", 9999}}).ok && !f.run("kick", {{"id", cube}}).ok && !f.run("kick", {{"id", id}, {"target", id}}).ok);
    GIANT_CHECK(!f.run("kick", {{"id", id}, {"target", 9999}}).ok && !f.run("kick", {{"id", id}, {"power", 9}}).ok);
    GIANT_CHECK(!f.run("kick", {{"id", id}, {"at", {0, 1, 1}}, {"target", cube}}).ok && !f.run("kick", {{"id", id}, {"foot", "both"}}).ok);
    GIANT_CHECK(f.run("kick", {{"id", id}}).ok && !f.run("kick", {{"id", id}}).ok); // one at a time
    f.frames(0.2);
    // The game's time standing still, it does too.
    const float t = f.kicks.find(id)->t;
    for (int i = 0; i < 10; ++i) f.frame(0.0);
    GIANT_CHECK(f.kicks.find(id) != nullptr && f.kicks.find(id)->t == t);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", false}}).ok);
    f.frame();
    f.frame();
    GIANT_CHECK(f.kicks.kicks().empty() && !f.animation.kicks(id) && !f.kicks.done().back().why.empty());
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", true}}).ok);
    f.frame();
    GIANT_CHECK(f.run("kick", {{"id", id}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(f.kicks.kicks().empty() && !f.animation.kicks(id));
    f.simulate();
    GIANT_CHECK(f.run("kick", {{"id", id}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {id}}}).ok);
    f.frame();
    f.frame();
    GIANT_CHECK(f.kicks.kicks().empty());
}

GIANT_TEST("kicks: one blow a thing whatever the frame rate; heavy things stop the foot, light ones are gone through") {
    float car_speed[2] = {};
    int n = 0;
    for (const double each : {1.0 / 240.0, 1.0 / 20.0}) {
        Fixture f;
        const world::EntityId id = f.figure(0.0, 0.0, 6.0f);
        const auto block = [&](double x, double z, double side, double mass) {
            return f.run("create_entity", {{"shape", "cube"}, {"position", {x, 0.5 * side, z}}, {"scale", {side, side, side}}, {"body", "dynamic"}, {"mass", mass}});
        };
        const ai::CommandResult car = block(-0.5, 5.0, 2.5, 60000.0);
        GIANT_CHECK(car.ok);
        if (!car.ok) return;
        const DVec3 was = f.state.scene.find(car.value["id"].get<world::EntityId>())->transform.position;
        f.simulate();
        const KickState::Kick k = f.kick(id, {{"at", {-0.5, 1.5, 3.7}}}, each);
        GIANT_CHECK(k.hit && k.entity_hit == car.value["id"].get<world::EntityId>());
        f.frames(0.5, each);
        const auto at = f.physics.poses().find(car.value["id"].get<world::EntityId>());
        GIANT_CHECK(at != f.physics.poses().end());
        if (at != f.physics.poses().end()) car_speed[n] = static_cast<float>(at->second.position.z - was.z);
        ++n;
    }
    GIANT_CHECK(car_speed[0] > 0.0f && car_speed[1] > 0.0f && std::fabs(car_speed[0] - car_speed[1]) < 0.35f * std::max(car_speed[0], car_speed[1]));
}

GIANT_TEST("kicks: what is heavy stops a giant's foot though her sole met it first; one coming to meet her is not walked past") {
    Fixture f;
    const world::EntityId id = f.figure(0.0, 0.0, 6.0f);
    // A low heavy step before a heavy block: the sole's looks meet the step first.
    const auto block = [&](double y, double z, double high, double deep) {
        const ai::CommandResult r =
            f.run("create_entity", {{"shape", "cube"}, {"position", {-0.5, y, z}}, {"scale", {3.0, high, deep}}, {"body", "dynamic"}, {"mass", 60000.0}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    };
    const world::EntityId step = block(0.1, 4.2, 0.2, 1.6);
    const world::EntityId above = block(1.5, 5.2, 2.6, 1.6);
    static_cast<void>(step);
    f.simulate();
    const KickState::Kick k = f.kick(id, {{"at", {-0.5, 1.5, 4.4}}});
    GIANT_CHECK(k.hit && k.held && k.entity_hit != 0);
    static_cast<void>(above);
    // Somebody walking to her: she waits where she is and kicks when they are in reach.
    const world::EntityId small = f.figure(40.0, 0.0);
    const world::EntityId other = f.figure(40.0, 12.0);
    f.frames(0.2);
    GIANT_CHECK(f.run("walk_to", {{"id", other}, {"to", {40.0, 0.0, 1.0}}}).ok);
    const KickState::Kick met = f.kick(small, {{"target", other}});
    const DVec3 stood = f.walkers.find(small) != nullptr ? f.walkers.find(small)->feet : DVec3{40.0, 0.0, 99.0};
    GIANT_CHECK(met.why.empty() && stood.z < 9.0);
}

GIANT_TEST("kicks: a walk under way stops for it; one who has walked off is gone after, not where they were put") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId other = f.figure(3.0, -3.0);
    f.simulate();
    GIANT_CHECK(f.run("walk_to", {{"id", id}, {"to", {0.0, 0.0, 9.0}}}).ok);
    f.frames(1.5);
    GIANT_CHECK(f.run("kick", {{"id", id}}).ok);
    f.frames(0.1);
    const DVec3 stood = f.walkers.find(id)->feet;
    f.frames(2.0);
    GIANT_CHECK(length(f.walkers.find(id)->feet - stood) < 0.1);
    GIANT_CHECK(f.run("walk_to", {{"id", other}, {"to", {12.0, 0.0, -3.0}}}).ok);
    f.frames(4.0);
    const KickState::Kick k = f.kick(id, {{"target", other}});
    const DVec3 there = f.walkers.find(other)->feet;
    GIANT_CHECK(there.x > 8.0 && k.why.empty() && std::hypot(k.at.x - there.x, k.at.z - there.z) < 0.5);
}

GIANT_TEST("kicks: where it lands is told once, as its own, to people and what hangs there; not when it never lands") {
    Fixture f;
    const world::EntityId id = f.figure(0.0, 0.0, 3.0f);
    std::vector<std::pair<world::EntityId, float>> told;
    f.physics.on_impact = [&](const DVec3& point, float radius, float impulse) {
        GIANT_CHECK(point.z > 0.5 && point.z < 4.0 && radius > 1.0f);
        told.push_back({f.physics.blow_from(), impulse});
    };
    f.simulate();
    const KickState::Kick k = f.kick(id);
    GIANT_CHECK(!k.hit && told.size() == 1 && told.front().first == id && told.front().second > 1000.0f);
    GIANT_CHECK(f.physics.blow_from() == 0);
    GIANT_CHECK(f.run("kick", {{"id", id}}).ok);
    f.frame();
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frames(0.5);
    GIANT_CHECK(told.size() == 1);
}

GIANT_TEST("kicks: a crate flies off no faster than the foot; many at once are capped") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId crate =
        f.run("create_entity", {{"shape", "cube"}, {"position", {-0.09, 0.2, 0.85}}, {"scale", {0.4, 0.4, 0.4}}, {"body", "dynamic"}}).value["id"];
    std::vector<world::EntityId> crowd;
    for (int i = 0; i < 40; ++i) crowd.push_back(f.figure(-60.0 + 3.0 * i, -40.0));
    f.simulate();
    const KickState::Kick k = f.kick(id);
    GIANT_CHECK(k.hit && !k.held);
    f.frames(1.0);
    const DVec3 at = f.physics.poses().at(crate).position;
    GIANT_CHECK(at.z > 1.2 && at.z < 1.0 + 2.5 * static_cast<double>(k.speed));
    usize began = 0;
    for (const world::EntityId c : crowd) began += f.run("kick", {{"id", c}}).ok ? 1u : 0u;
    GIANT_CHECK(began == KickState::k_max_kicks);
    f.frames(3.0);
    GIANT_CHECK(f.kicks.kicks().empty() && f.kicks.done().size() == KickState::k_most_done);
}
