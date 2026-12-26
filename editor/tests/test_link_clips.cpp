// Crossing clips (link_clips.h): a walker's character leaps, drops or climbs while it is over a nav
// link, by its file's clip of that name or the link's own, fitted to the crossing; its own
// animation shows again after; nothing plays on one not animated, one a command plays, or one
// whose file has no such clip; and a crowd going to and fro with everything changed under it
// leaves nobody playing a crossing's clip after.
#include "../src/animation_state.h"
#include "../src/editor_commands.h"
#include "../src/link_clips.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include "giant/core/text_files.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

void write(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// A floor 40 m a side round (32, 32) with a wall right across it at x = 32 (test_nav_links' ground),
// and characters of the two-joint arm: its own clips bend, hop and bend (2), each 1 s, and from
// files added to it `jump` and `climb` (1 s each). No clip named drop.
struct Fixture {
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    LinkClips clips;
    ai::CommandRegistry commands;
    EditorState state;
    std::filesystem::path dir;
    std::string arm, face;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.meshes = &meshes;
        state.animation = &animation;
        state.link_clips = &clips;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_animation_commands(commands, state);
        connect_walkers(state);
        create({{"shape", "plane"}, {"position", {32.0, 0.0, 32.0}}, {"scale", {40.0, 1.0, 40.0}}});
        create({{"shape", "cube"}, {"position", {32.0, 1.5, 32.0}}, {"scale", {0.5, 3.0, 44.0}}});
        // (A folder of this fixture's own: tests run side by side do not write each other's files.)
        dir = std::filesystem::temp_directory_path() /
              ("giant_link_clip_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
               std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(dir);
        arm = (dir / "arm.glb").generic_string();
        write(arm, geometry::testing::skinned_arm());
        write(dir / "jump.glb", geometry::testing::arm_motion("jump"));
        write(dir / "climb.glb", geometry::testing::arm_motion("climb"));
        GIANT_CHECK(run("add_animations", {{"path", arm}, {"files", {(dir / "jump.glb").generic_string(), (dir / "climb.glb").generic_string()}}}).ok);
        // (And the arm with a face: morph targets smile and blink, and the added jump.)
        face = (dir / "face.glb").generic_string();
        geometry::testing::SkinOptions with_morphs;
        with_morphs.morphs = true;
        write(face, geometry::testing::skinned_arm(with_morphs));
        GIANT_CHECK(run("add_animations", {{"path", face}, {"files", {(dir / "jump.glb").generic_string()}}}).ok);
    }
    ~Fixture() {
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::ExecuteOptions options;
        options.record_history = true;
        return commands.execute(name, args, options);
    }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // One of the arm, playing its `saved` clip round ("": nothing: not animated).
    world::EntityId person(double x, double z, const char* saved = "bend", bool with_face = false) {
        const world::EntityId id = create({{"shape", "mesh"}, {"mesh", with_face ? face : arm}, {"position", {x, 0.0, z}}, {"body", "none"}});
        if (saved[0] != '\0') GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", saved}}).ok);
        return id;
    }
    // A frame as main runs one: the map kept up, the walkers stepped, crossings' clips, then the animation.
    void frame(double seconds = 0.05) {
        nav.follow(state.scene, state.scene.untaken_changes());
        nav.update(state.scene);
        GIANT_CHECK(run("step_physics", {{"seconds", seconds}}).ok);
        clips.update(state.scene, meshes, walkers, animation);
        animation.update(state.scene, meshes, state.scene.take_changes(), seconds);
    }
    Json walker(world::EntityId id) { return run("get_walker", {{"id", id}}).value["walker"]; }
    Json playing(world::EntityId id) { return run("get_animation", {{"id", id}}).value; }
    bool by_command(world::EntityId id) const {
        const AnimationState::Animated* a = animation.find(id);
        return a != nullptr && a->by_command;
    }
};

} // namespace

GIANT_TEST("link clips: a clip is fitted to its crossing: once from as far in as the crossing is, or round a whole number of times") {
    // A 1 s leap over a 2 s crossing: at half speed from its start; taken up 1.5 s in, from three quarters through.
    LinkClips::Fit f = LinkClips::fit(1.0f, 2.0, 0.0, false);
    GIANT_CHECK(std::fabs(f.speed - 0.5f) < 1e-6f && f.start == 0.0f);
    f = LinkClips::fit(1.0f, 2.0, 1.5, false);
    GIANT_CHECK(std::fabs(f.speed - 0.5f) < 1e-6f && std::fabs(f.start - 0.75f) < 1e-6f);
    // A 0.8 s climbing round over a 10.2 s ladder: 12 or 13 rounds, whichever is nearer its own speed (12.75: 13).
    f = LinkClips::fit(0.8f, 10.2, 0.0, true);
    GIANT_CHECK(std::fabs(f.speed - 13.0f * 0.8f / 10.2f) < 1e-5f && f.start == 0.0f);
    // Taken up 3 s in: from its start, a whole number of rounds over the 7.2 s left (9, at its own speed).
    f = LinkClips::fit(0.8f, 10.2, 3.0, true);
    GIANT_CHECK(std::fabs(f.speed - 1.0f) < 1e-5f && f.start == 0.0f);
    // One grown, whose clips play at half the clock's pace: the clip's own speed doubled, so it still ends with the crossing.
    f = LinkClips::fit(1.0f, 2.0, 1.0, false, 0.5f);
    GIANT_CHECK(std::fabs(f.speed - 1.0f) < 1e-6f && std::fabs(f.start - 0.5f) < 1e-6f);
    GIANT_CHECK(std::fabs(LinkClips::fit(0.8f, 10.2, 0.0, true, 0.25f).speed - 4.0f * 13.0f * 0.8f / 10.2f) < 1e-4f);
    GIANT_CHECK(LinkClips::fit(1.0f, 2.0, 0.0, false, 0.0f).speed == 1.0f && LinkClips::fit(1.0f, 2.0, 0.0, false, -1.0f).speed == 1.0f);
    // A crossing not begun (or a time that is none): from the clip's start.
    GIANT_CHECK(LinkClips::fit(1.0f, 2.0, -3.0, false).start == 0.0f && LinkClips::fit(1.0f, 2.0, static_cast<double>(std::nanf("")), false).start == 0.0f);
    // A ladder shorter than half a round: one round, hurried.
    f = LinkClips::fit(2.0f, 0.5, 0.0, true);
    GIANT_CHECK(std::fabs(f.speed - 4.0f) < 1e-6f);
    // Within bounds whatever is asked; a still pose or no time is held as it is.
    GIANT_CHECK(LinkClips::fit(30.0f, 0.2, 0.0, false).speed == LinkClips::k_max_speed);
    GIANT_CHECK(LinkClips::fit(0.01f, 30.0, 0.0, false).speed == LinkClips::k_min_speed);
    GIANT_CHECK(LinkClips::fit(0.0f, 2.0, 1.0, false).speed == 1.0f && LinkClips::fit(1.0f, 0.0, 0.0, true).speed == 1.0f);
    f = LinkClips::fit(1.0f, 2.0, 5.0, false); // (past its end: held at the end)
    GIANT_CHECK(std::fabs(f.start - 1.0f) < 1e-6f);
    const float nan = std::nanf("");
    GIANT_CHECK(LinkClips::fit(nan, 2.0, 0.0, true).speed == 1.0f && LinkClips::fit(1.0f, static_cast<double>(nan), 0.0, false).speed == 1.0f);
}

GIANT_TEST("link clips: a walker's character plays its file's jump clip over a jump link, fitted to the crossing, then its own animation again") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(26.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frame();
    GIANT_CHECK(f.animation.find(p) != nullptr && !f.by_command(p));
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {38.0, 0.0, 32.0}}}).ok);
    int crossing = 0, played = 0;
    for (int k = 0; k < 600 && f.walker(p)["phase"] == "walking"; ++k) {
        f.frame();
        const Json w = f.walker(p);
        if (!w.contains("crossing")) {
            GIANT_CHECK(!f.by_command(p) && f.clips.stats().playing == 0); // (before and after: its own)
            continue;
        }
        ++crossing;
        GIANT_CHECK(w["crossing"]["clip"] == "jump" && f.by_command(p) && f.clips.stats().playing == 1 && f.clips.stats().crossing == 1);
        const Json a = f.playing(p);
        GIANT_CHECK(a["main"]["clip"] == "jump" && a["main"]["loop"] == false);
        const AnimationState::Animated* an = f.animation.find(p);
        const double seconds = w["crossing"]["seconds"].get<double>();
        GIANT_CHECK(std::fabs(static_cast<double>(an->player.speed()) - 1.0 / seconds) < 1e-4); // (a 1 s clip over the crossing)
        ++played;
    }
    GIANT_CHECK(f.walker(p)["phase"] == "arrived" && crossing > 3 && played == crossing);
    GIANT_CHECK(f.clips.stats().begun == 1 && f.clips.stats().ended == 1 && f.clips.stats().playing == 0 && !f.by_command(p));
    GIANT_CHECK(f.playing(p)["saved"]["clip"] == "bend");
}

GIANT_TEST("link clips: the link's own clip is played instead; a climb goes round; a file with no such clip, one not animated and one a command plays are left as they are") {
    Fixture f;
    // Three ways over the wall, far apart: a leap that names the file's hop, a ladder, and a drop (the file has no drop).
    GIANT_CHECK(f.run("set_nav_link", {{"name", "named"}, {"from", {30.5, 0.0, 20.0}}, {"to", {33.5, 0.0, 20.0}}, {"clip", "hop"}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"kind", "climb"}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ledge"}, {"from", {30.5, 0.0, 44.0}}, {"to", {33.5, 0.0, 44.0}}, {"kind", "drop"}}).ok);
    GIANT_CHECK(f.run("get_nav_links").value["links"][0]["clip"] == "hop" && f.run("get_nav_links").value["links"][1]["clip"] == "");
    const world::EntityId named = f.person(27.0, 20.0), ladder = f.person(27.0, 32.0), ledge = f.person(27.0, 44.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frame();
    GIANT_CHECK(f.run("walk_to", {{"id", named}, {"to", {37.0, 0.0, 20.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", ladder}, {"to", {37.0, 0.0, 32.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", ledge}, {"to", {37.0, 0.0, 44.0}}}).ok);
    int hops = 0, climbs = 0, drops = 0;
    const auto walking = [&] {
        return f.walker(named)["phase"] == "walking" || f.walker(ladder)["phase"] == "walking" || f.walker(ledge)["phase"] == "walking";
    };
    for (int k = 0; k < 1200 && walking(); ++k) {
        f.frame();
        Json w = f.walker(named);
        if (w.contains("crossing")) {
            ++hops;
            GIANT_CHECK(w["crossing"]["clip"] == "hop" && f.by_command(named));
            GIANT_CHECK(f.playing(named)["main"]["loop"] == false);
        }
        w = f.walker(ladder);
        if (w.contains("crossing")) {
            ++climbs;
            GIANT_CHECK(w["crossing"]["clip"] == "climb" && f.by_command(ladder));
            // Round a whole number of times over the crossing (a 1 s clip).
            const double seconds = w["crossing"]["seconds"].get<double>();
            const double rounds = static_cast<double>(f.animation.find(ladder)->player.speed()) * seconds;
            GIANT_CHECK(rounds >= 2.0 && std::fabs(rounds - std::round(seconds)) < 1e-3 && f.playing(ladder)["main"]["loop"] == true);
        }
        w = f.walker(ledge);
        if (w.contains("crossing")) {
            ++drops;
            GIANT_CHECK(!w["crossing"].contains("clip") && !f.by_command(ledge)); // (moved as it stood, its own clip going on)
        }
    }
    GIANT_CHECK(hops > 3 && climbs > 3 && drops > 3 && !walking());
    GIANT_CHECK(f.clips.stats().begun == 2 && f.clips.stats().ended == 2 && f.clips.stats().playing == 0);
    GIANT_CHECK(!f.by_command(named) && !f.by_command(ladder) && !f.by_command(ledge));

    // One with nothing to play is not animated: moved as it stands, never made animated for the crossing.
    const world::EntityId still = f.person(27.0, 32.0, "");
    // One a command plays keeps that over the link, and after.
    const world::EntityId told = f.person(27.0, 20.0);
    f.frame();
    GIANT_CHECK(f.run("play_animation", {{"id", told}, {"clip", "bend (2)"}}).ok);
    GIANT_CHECK(f.animation.find(still) == nullptr && f.by_command(told));
    GIANT_CHECK(f.run("walk_to", {{"id", still}, {"to", {37.0, 0.0, 34.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", told}, {"to", {37.0, 0.0, 22.0}}}).ok);
    int crossed_still = 0, crossed_told = 0;
    for (int k = 0; k < 1200 && (f.walker(still)["phase"] == "walking" || f.walker(told)["phase"] == "walking"); ++k) {
        f.frame();
        if (const Json w = f.walker(still); w.contains("crossing")) {
            ++crossed_still;
            GIANT_CHECK(!w["crossing"].contains("clip") && f.animation.find(still) == nullptr);
        }
        if (const Json w = f.walker(told); w.contains("crossing")) {
            ++crossed_told;
            GIANT_CHECK(!w["crossing"].contains("clip") && f.by_command(told));
        }
    }
    GIANT_CHECK(crossed_still > 3 && crossed_told > 3 && f.clips.stats().begun == 2 && f.by_command(told));
    GIANT_CHECK(f.playing(told)["main"]["clip"] == "bend (2)");
}

GIANT_TEST("link clips: a character that becomes animated part way over takes the clip up as far in as the crossing is; a link's clip is checked, saved and undone") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"clip", "jump"}}).ok);
    const world::EntityId p = f.person(29.0, 32.0, "");
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {37.0, 0.0, 32.0}}}).ok);
    bool taken_up = false;
    for (int k = 0; k < 600 && f.walker(p)["phase"] == "walking"; ++k) {
        f.frame(0.02);
        const Json w = f.walker(p);
        if (!w.contains("crossing") || taken_up) continue;
        const double seconds = w["crossing"]["seconds"].get<double>(), done = w["crossing"]["done"].get<double>();
        if (done < 0.5 * seconds) continue;
        // Half way over: given something to play (as one coming near enough to be animated).
        GIANT_CHECK(!w["crossing"].contains("clip"));
        GIANT_CHECK(f.run("set_animation", {{"id", p}, {"clip", "bend"}}).ok);
        f.animation.update(f.state.scene, f.meshes, f.state.scene.take_changes(), 0.0);
        f.clips.update(f.state.scene, f.meshes, f.walkers, f.animation);
        GIANT_CHECK(f.walker(p)["crossing"]["clip"] == "jump" && f.by_command(p));
        const Json a = f.playing(p);
        GIANT_CHECK(a["main"]["clip"] == "jump");
        GIANT_CHECK(std::fabs(a["main"]["time"].get<double>() - done / seconds) < 0.05); // (a 1 s clip: as far through as the crossing)
        taken_up = true;
    }
    GIANT_CHECK(taken_up && f.walker(p)["phase"] == "arrived" && !f.by_command(p) && f.clips.stats().begun == 1 && f.clips.stats().ended == 1);

    // The link's clip: a name on one line of at most 128 bytes; left out of a change it stays; "" is the kind's own again.
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "ladder"}, {"clip", "two\nlines"}}).ok);
    GIANT_CHECK(!f.run("set_nav_link", {{"name", "ladder"}, {"clip", std::string(129, 'a')}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"cost", 2.0}}).value["clip"] == "jump");
    GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"clip", ""}}).value["clip"] == "");
    GIANT_CHECK(f.run("undo").ok && f.state.scene.nav_links[0].clip == "jump");
    GIANT_CHECK(f.run("redo").ok && f.state.scene.nav_links[0].clip.empty());
}

GIANT_TEST("link clips: what a command asks for over a link stays: another clip, a saved animation set, morphs held; the crossing's clip is not begun again") {
    Fixture f;
    GIANT_CHECK(f.run("set_nav_link", {{"name", "a"}, {"from", {30.5, 0.0, 20.0}}, {"to", {33.5, 0.0, 20.0}}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "b"}, {"from", {30.5, 0.0, 30.0}}, {"to", {33.5, 0.0, 30.0}}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "c"}, {"from", {30.5, 0.0, 40.0}}, {"to", {33.5, 0.0, 40.0}}}).ok);
    GIANT_CHECK(f.run("set_nav_link", {{"name", "d"}, {"from", {30.5, 0.0, 48.0}}, {"to", {33.5, 0.0, 48.0}}}).ok);
    const world::EntityId played = f.person(28.0, 20.0), set = f.person(28.0, 30.0), smiling = f.person(28.0, 40.0, "bend", true);
    const world::EntityId same = f.person(28.0, 48.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frame();
    GIANT_CHECK(f.run("set_morphs", {{"id", smiling}, {"weights", {{"blink", 0.9}}}}).ok);
    const auto held = [&] { return f.playing(smiling)["held_morphs"].value("blink", 0.0); };
    GIANT_CHECK(std::fabs(held() - 0.9) < 1e-6);
    const world::EntityId all[] = {played, set, smiling, same};
    const double rows[] = {20.0, 30.0, 40.0, 48.0};
    for (int k = 0; k < 4; ++k) GIANT_CHECK(f.run("walk_to", {{"id", all[k]}, {"to", {38.0, 0.0, rows[k]}}}).ok);
    bool told_played = false, told_set = false, told_same = false, smiled_over = false;
    const auto walking = [&] {
        return std::any_of(std::begin(all), std::end(all), [&](world::EntityId id) { return f.walker(id)["phase"] == "walking"; });
    };
    for (int k = 0; k < 800 && walking(); ++k) {
        f.frame(0.02);
        // Another clip by command, a few frames into the leap: it shows from then on, and the leap's is not begun again.
        if (Json w = f.walker(played); w.contains("crossing")) {
            if (!told_played && w["crossing"]["done"].get<double>() > 0.2) {
                GIANT_CHECK(w["crossing"]["clip"] == "jump");
                GIANT_CHECK(f.run("play_animation", {{"id", played}, {"clip", "bend (2)"}}).ok);
                told_played = true;
            } else if (told_played) {
                GIANT_CHECK(!w["crossing"].contains("clip") && f.playing(played)["main"]["clip"] == "bend (2)" && f.by_command(played));
            }
        }
        // Its saved animation set: that shows, for the rest of the crossing too.
        if (Json w = f.walker(set); w.contains("crossing")) {
            if (!told_set && w["crossing"]["done"].get<double>() > 0.2) {
                GIANT_CHECK(f.run("set_animation", {{"id", set}, {"clip", "hop"}}).ok);
                told_set = true;
            } else if (told_set) {
                GIANT_CHECK(!w["crossing"].contains("clip") && f.playing(set)["main"]["clip"] == "hop" && !f.by_command(set));
            }
        }
        // The very clip the crossing plays, by command: the crossing's still (it cannot tell), and ends with it.
        if (Json w = f.walker(same); w.contains("crossing") && !told_same && w["crossing"]["done"].get<double>() > 0.2) {
            GIANT_CHECK(f.run("play_animation", {{"id", same}, {"clip", "jump"}}).ok);
            told_same = true;
        }
        // A face held by command keeps its weight over the leap.
        if (Json w = f.walker(smiling); w.contains("crossing")) {
            smiled_over = smiled_over || w["crossing"].value("clip", "") == "jump";
            GIANT_CHECK(std::fabs(held() - 0.9) < 1e-6);
        }
    }
    GIANT_CHECK(told_played && told_set && told_same && smiled_over && !walking());
    f.frame();
    GIANT_CHECK(f.by_command(played) && f.playing(played)["main"]["clip"] == "bend (2)");
    GIANT_CHECK(!f.by_command(set) && f.playing(set)["main"]["clip"] == "hop");
    GIANT_CHECK(!f.by_command(same) && f.playing(same)["main"]["clip"] == "bend");
    GIANT_CHECK(!f.by_command(smiling) && std::fabs(held() - 0.9) < 1e-6 && f.playing(smiling)["main"]["clip"] == "bend"); // (and after it)
    const LinkClips::Stats s = f.clips.stats();
    GIANT_CHECK(s.begun == 4 && s.ended == 4 && s.playing == 0);
    // Let go by command, the face is as its clips have it: the hold was the command's, not the crossing's.
    GIANT_CHECK(f.run("set_morphs", {{"id", smiling}, {"weights", {{"blink", nullptr}}}}).ok && !f.playing(smiling)["held_morphs"].contains("blink"));
}

GIANT_TEST("link clips: a grown character's leap still ends with its crossing; a pose held from outside is not played over; with no room to animate nothing begins") {
    Fixture f;
    // All play at half the clock's pace (as one grown: main's tempo_of).
    f.animation.tempo_of = [](world::EntityId) { return 0.5f; };
    GIANT_CHECK(f.run("set_nav_link", {{"name", "over"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}}).ok);
    const world::EntityId p = f.person(28.0, 32.0);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frame();
    GIANT_CHECK(f.run("walk_to", {{"id", p}, {"to", {38.0, 0.0, 32.0}}}).ok);
    double last_time = 0.0, last_done = 0.0, seconds = 0.0;
    for (int k = 0; k < 800 && f.walker(p)["phase"] == "walking"; ++k) {
        f.frame(1.0 / 60.0); // (a physics step a frame: the crossing's clock and the animation's together)
        const Json w = f.walker(p);
        if (!w.contains("crossing")) continue;
        last_time = f.playing(p)["main"]["time"].get<double>();
        last_done = w["crossing"]["done"].get<double>();
        seconds = w["crossing"]["seconds"].get<double>();
        // As far through its 1 s clip as through its crossing, all the way over (a frame or two ahead).
        GIANT_CHECK(std::fabs(last_time - last_done / seconds) < 0.05);
    }
    GIANT_CHECK(seconds > 0.5 && last_done > 0.95 * seconds && last_time > 0.93);
    f.animation.tempo_of = nullptr;

    // A pose held from outside (a ragdoll's bones): shown instead of any clip, so none is begun.
    const world::EntityId held = f.person(28.0, 30.0);
    f.frame();
    GIANT_CHECK(f.animation.hold_pose(f.state.scene, f.meshes, held).empty());
    GIANT_CHECK(f.run("walk_to", {{"id", held}, {"to", {38.0, 0.0, 30.0}}}).ok);
    int over = 0;
    for (int k = 0; k < 800 && f.walker(held)["phase"] == "walking"; ++k) {
        f.frame(0.02);
        if (const Json w = f.walker(held); w.contains("crossing")) {
            ++over;
            GIANT_CHECK(!w["crossing"].contains("clip") && !f.by_command(held) && f.animation.holds_pose(held));
        }
    }
    GIANT_CHECK(over > 3 && f.clips.stats().begun == 1 && f.animation.holds_pose(held));
    f.animation.release_pose(f.state.scene, f.meshes, held);

    // No room to animate one more: one with nothing of its own to play is not made animated for a link.
    const world::EntityId late = f.person(28.0, 34.0, "");
    f.frame();
    f.animation.max_animated = 0;
    GIANT_CHECK(f.run("walk_to", {{"id", late}, {"to", {38.0, 0.0, 34.0}}}).ok);
    over = 0;
    for (int k = 0; k < 800 && f.walker(late)["phase"] == "walking"; ++k) {
        f.frame(0.02);
        if (const Json w = f.walker(late); w.contains("crossing")) {
            ++over;
            GIANT_CHECK(!w["crossing"].contains("clip") && f.animation.find(late) == nullptr);
        }
    }
    GIANT_CHECK(over > 3 && f.clips.stats().begun == 1 && f.clips.stats().playing == 0);
}

GIANT_TEST("link clips: the link is told by its ends when the list changes; back over it the same clip; a named clip goes round on a ladder only; a crowd leaping together begins a few a frame") {
    Fixture f;
    // Twelve gaps side by side, each with a clip of its own kind; one walker at each, none with anything to play yet.
    const char* clips[] = {"hop", "bend (2)", "jump"};
    std::vector<world::EntityId> crowd;
    for (int k = 0; k < 12; ++k) {
        const double z = 15.0 + 3.0 * k;
        GIANT_CHECK(f.run("set_nav_link", {{"name", "gap " + std::to_string(k)}, {"from", {30.5, 0.0, z}}, {"to", {33.5, 0.0, z}},
                                           {"both_ways", true}, {"clip", clips[k % 3]}, {"kind", k % 2 == 0 ? "jump" : "climb"}}).ok);
        crowd.push_back(f.person(29.0, z, ""));
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    for (int k = 0; k < 12; ++k) GIANT_CHECK(f.run("walk_to", {{"id", crowd[static_cast<usize>(k)]}, {"to", {37.0, 0.0, 15.0 + 3.0 * k}}}).ok);
    const auto crossing = [&] {
        u32 n = 0;
        for (const world::EntityId id : crowd) n += f.walker(id).contains("crossing") ? 1u : 0u;
        return n;
    };
    int frames = 0;
    for (; frames < 400 && crossing() < 12; ++frames) f.frame(0.02);
    GIANT_CHECK(crossing() == 12 && f.clips.stats().begun == 0 && f.clips.stats().crossing == 12);
    // The first link taken out of the list (every other moves up a place), then all given something to play at once.
    GIANT_CHECK(f.run("remove_nav_link", {{"name", "gap 0"}}).ok);
    for (const world::EntityId id : crowd) GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
    f.animation.update(f.state.scene, f.meshes, f.state.scene.take_changes(), 0.0);
    f.clips.update(f.state.scene, f.meshes, f.walkers, f.animation);
    GIANT_CHECK(f.clips.stats().begun == LinkClips::k_begun_a_frame && f.clips.stats().playing == LinkClips::k_begun_a_frame);
    f.clips.update(f.state.scene, f.meshes, f.walkers, f.animation);
    // All but the one whose link is gone (it lands with the kind's own clip: a jump): each its own link's clip, round on the ladders only.
    GIANT_CHECK(f.clips.stats().begun == 12 && f.clips.stats().playing == 12);
    GIANT_CHECK(f.walker(crowd[0])["crossing"]["clip"] == "jump");
    for (int k = 1; k < 12; ++k) {
        const world::EntityId id = crowd[static_cast<usize>(k)];
        GIANT_CHECK(f.walker(id)["crossing"]["clip"] == clips[k % 3]);
        GIANT_CHECK(f.playing(id)["main"]["loop"] == (k % 2 == 1));
    }
    for (int k = 0; k < 600 && crossing() > 0; ++k) f.frame(0.02);
    for (int k = 0; k < 400; ++k) f.frame(0.05);
    GIANT_CHECK(f.clips.stats().ended == 12 && f.clips.stats().playing == 0);
    // Back the other way over the second gap (a ladder that names bend (2)): the same clip, round, and ended again.
    const world::EntityId back = crowd[1];
    GIANT_CHECK(f.walker(back)["phase"] == "arrived" && !f.by_command(back));
    GIANT_CHECK(f.run("walk_to", {{"id", back}, {"to", {27.0, 0.0, 18.0}}}).ok);
    int over = 0;
    for (int k = 0; k < 1500 && f.walker(back)["phase"] == "walking"; ++k) {
        f.frame(0.02);
        if (const Json w = f.walker(back); w.contains("crossing")) {
            ++over;
            GIANT_CHECK(w["crossing"]["clip"] == "bend (2)" && f.playing(back)["main"]["loop"] == true && w["crossing"]["to"][0].get<double>() < 31.0);
        }
    }
    GIANT_CHECK(over > 3 && f.walker(back)["phase"] == "arrived" && !f.by_command(back) && f.clips.stats().begun == 13 && f.clips.stats().ended == 13);
}

// GIANT_LINK_CLIP_SEED: another crowd and other things done to it (the three below are always run).
GIANT_TEST("link clips stress: a crowd to and fro over a ladder, a plank and a gap while clips are taken, links go, characters are hidden, deleted and stopped: nobody is left playing a crossing's clip") {
#ifdef NDEBUG
    std::vector<u32> seeds = {4242, 7, 19};
    constexpr int k_frames = 6000; // five simulated minutes
#else
    std::vector<u32> seeds = {4242}; // (with every access checked it takes 20 times as long)
    constexpr int k_frames = 1500;
#endif
    if (const std::string more = giant::environment_path("GIANT_LINK_CLIP_SEED").string(); !more.empty()) {
        seeds = {static_cast<u32>(std::strtoul(more.c_str(), nullptr, 10))};
    }
    u64 begun_all = 0, crossings_all = 0;
    double worst_update = 0.0, sum_update = 0.0;
    u64 updates = 0;
    for (const u32 seed : seeds) {
        Fixture f;
        std::mt19937 rng(seed);
        const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<u32>(n)); };
        const auto links = [&] {
            GIANT_CHECK(f.run("set_nav_link", {{"name", "ladder"}, {"from", {30.5, 0.0, 22.0}}, {"to", {33.5, 0.0, 22.0}}, {"kind", "climb"}, {"both_ways", true}}).ok);
            GIANT_CHECK(f.run("set_nav_link", {{"name", "plank"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"both_ways", true}, {"clip", "hop"}}).ok);
            GIANT_CHECK(f.run("set_nav_link", {{"name", "gap"}, {"from", {30.5, 0.0, 42.0}}, {"to", {33.5, 0.0, 42.0}}, {"both_ways", true}, {"together", true}}).ok);
        };
        links();
        // (Fenced: a crowd pressed on the wall is not shoved off the floor's edge.)
        f.create({{"shape", "cube"}, {"position", {32.0, 1.0, 11.5}}, {"scale", {41.0, 2.0, 0.5}}});
        f.create({{"shape", "cube"}, {"position", {32.0, 1.0, 52.5}}, {"scale", {41.0, 2.0, 0.5}}});
        f.create({{"shape", "cube"}, {"position", {11.5, 1.0, 32.0}}, {"scale", {0.5, 2.0, 41.0}}});
        f.create({{"shape", "cube"}, {"position", {52.5, 1.0, 32.0}}, {"scale", {0.5, 2.0, 41.0}}});
        std::vector<world::EntityId> crowd;
        std::vector<u8> told; // (a command's play on it, by the test: left alone by the crossings)
        const auto add = [&] {
            const bool west = pick(2) == 0;
            const char* saved[] = {"bend", "bend", "hop", ""};
            crowd.push_back(f.person((west ? 16.0 : 37.0) + pick(110) * 0.1, 14.0 + pick(360) * 0.1, saved[pick(4)]));
            told.push_back(0);
        };
        for (int k = 0; k < 48; ++k) add();
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        const auto send = [&](usize k) {
            const world::Entity* e = f.state.scene.find(crowd[k]);
            if (e == nullptr) return;
            const bool west = e->transform.position.x < 32.0;
            (void)f.run("walk_to", {{"id", crowd[k]}, {"to", {(west ? 37.0 : 16.0) + pick(110) * 0.1, 0.0, 14.0 + pick(360) * 0.1}}});
        };
        for (usize k = 0; k < crowd.size(); ++k) send(k);
        u32 most_playing = 0;
        for (int frame = 0; frame < k_frames; ++frame) {
            f.nav.follow(f.state.scene, f.state.scene.untaken_changes());
            f.nav.update(f.state.scene);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.05}}).ok);
            const auto t0 = std::chrono::steady_clock::now();
            f.clips.update(f.state.scene, f.meshes, f.walkers, f.animation);
            const double took = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            worst_update = std::max(worst_update, took);
            sum_update += took;
            ++updates;
            f.animation.update(f.state.scene, f.meshes, f.state.scene.take_changes(), 0.05);
            // Every frame: the counts agree, and whoever plays a crossing's clip is over a link.
            const LinkClips::Stats s = f.clips.stats();
            GIANT_CHECK(s.playing <= s.crossing && s.begun == s.ended + s.playing);
            most_playing = std::max(most_playing, s.playing);
            u32 crossing = 0, named = 0;
            for (usize k = 0; k < crowd.size(); ++k) {
                const auto at = f.walkers.walkers().find(crowd[k]);
                const bool over = at != f.walkers.walkers().end() && at->second.crossing.has_value();
                crossing += over ? 1u : 0u;
                const std::string clip = f.clips.playing(f.state.scene, f.meshes, crowd[k]);
                named += clip.empty() ? 0u : 1u;
                if (!clip.empty()) GIANT_CHECK(over && f.by_command(crowd[k]) && (clip == "climb" || clip == "hop" || clip == "jump"));
                // One not over a link plays by command only what the test told it to.
                if (!over && told[k] == 0) GIANT_CHECK(!f.by_command(crowd[k]));
                // What a command played stays, over a link and after it.
                if (told[k] != 0 && f.animation.find(crowd[k]) != nullptr) {
                    GIANT_CHECK(f.by_command(crowd[k]) && f.playing(crowd[k])["main"]["clip"] == "bend (2)");
                }
            }
            GIANT_CHECK(crossing == s.crossing && named == s.playing);
            if (frame % 7 != 0) continue;
            // Things done to it.
            const usize k = static_cast<usize>(pick(static_cast<int>(crowd.size())));
            switch (pick(14)) {
            case 0: // a command's play (over a link or not): its own from then on
                if (f.run("play_animation", {{"id", crowd[k]}, {"clip", "bend (2)"}}).ok) told[k] = 1;
                break;
            case 1: // its saved animation set again: the command's play ends (a crossing's clip with it, begun again next frame)
                if (f.run("set_animation", {{"id", crowd[k]}, {"clip", pick(3) == 0 ? "" : "bend"}}).ok) told[k] = 0;
                break;
            case 2: // hidden and shown
                if (pick(2) == 0) {
                    if (f.run("set_entity", {{"id", crowd[k]}, {"visible", false}}).ok) told[k] = 0; // (hidden: animated no more)
                } else {
                    (void)f.run("set_entity", {{"id", crowd[k]}, {"visible", true}});
                }
                break;
            case 3: // deleted in mid-stride or mid-air; another made in its stead
                if (f.run("delete_entities", {{"ids", {crowd[k]}}}).ok) {
                    crowd.erase(crowd.begin() + static_cast<std::ptrdiff_t>(k));
                    told.erase(told.begin() + static_cast<std::ptrdiff_t>(k));
                    add();
                    send(crowd.size() - 1);
                }
                break;
            case 4: // a link gone, changed or back under those over it
                (void)f.run("remove_nav_link", {{"name", pick(2) == 0 ? "ladder" : "plank"}});
                break;
            case 5: links(); break;
            case 6: (void)f.run("set_nav_link", {{"name", "plank"}, {"from", {30.5, 0.0, 32.0}}, {"to", {33.5, 0.0, 32.0}}, {"clip", pick(2) == 0 ? "no such clip" : "jump"}}); break;
            case 7: // stopped where it is (over a link: it lands)
                (void)f.run("stop_walker", {{"id", crowd[k]}});
                break;
            case 8: // the simulation off for a moment, then on again
                if (pick(4) == 0) {
                    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
                    // Off: nobody walks, so nobody is over a link, and nobody plays a crossing's clip.
                    f.walkers.before_step(f.state.scene, 0.05); // (as main's frame: the walkers let go)
                    f.clips.update(f.state.scene, f.meshes, f.walkers, f.animation);
                    f.animation.update(f.state.scene, f.meshes, f.state.scene.take_changes(), 0.05);
                    GIANT_CHECK(f.clips.stats().playing == 0 && f.clips.stats().crossing == 0);
                    GIANT_CHECK(f.clips.stats().begun == f.clips.stats().ended);
                    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
                    for (usize i = 0; i < crowd.size(); ++i) {
                        told[i] = f.by_command(crowd[i]) ? 1 : 0; // (what a command played before may play on)
                        send(i);
                    }
                }
                break;
            default: send(k); break;
            }
        }
        // Left alone until all have stopped: nobody over a link, nobody playing one's clip.
        for (int frame = 0; frame < 4000; ++frame) {
            f.frame();
            if (f.clips.stats().crossing == 0 && frame > 200) break;
        }
        const LinkClips::Stats s = f.clips.stats();
        std::printf("    seed %u: %llu clips begun, %llu ended, most at once %u, links crossed %llu\n", seed,
                    static_cast<unsigned long long>(s.begun), static_cast<unsigned long long>(s.ended), most_playing,
                    static_cast<unsigned long long>(f.walkers.crossed()));
        GIANT_CHECK(s.crossing == 0 && s.playing == 0 && s.begun == s.ended && s.begun >= static_cast<u64>(k_frames / 60) && most_playing >= 4);
        for (usize k = 0; k < crowd.size(); ++k) {
            if (told[k] == 0) GIANT_CHECK(!f.by_command(crowd[k]));
        }
        begun_all += s.begun;
        crossings_all += f.walkers.crossed();
    }
    std::printf("    update: %.2f us mean, %.1f us worst over %llu frames of 48 walkers; %llu clips over %llu crossings\n",
                sum_update / static_cast<double>(std::max<u64>(updates, 1)), worst_update, static_cast<unsigned long long>(updates),
                static_cast<unsigned long long>(begun_all), static_cast<unsigned long long>(crossings_all));
}
