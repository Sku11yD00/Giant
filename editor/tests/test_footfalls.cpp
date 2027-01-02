// Footfalls: each foot something grown puts down presses a footprint into
// the terrain and strikes what stands there, a few a frame.
#include "../src/audio_state.h"
#include "../src/editor_commands.h"
#include "../src/play_state.h"
#include "../src/footfall_state.h"
#include "../src/footprint.h"
#include "../src/footprint_trail.h"
#include "../src/growth_state.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    GrowthState growth;
    FootfallState footfalls;
    ai::CommandRegistry commands;
    EditorState state;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.growth = &growth;
        state.footfalls = &footfalls;
        walkers.size_of = [this](world::EntityId id) { return growth.size(id); };
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_growth_commands(commands, state);
        register_footfall_commands(commands, state);
        connect_walkers(state);
        connect_growth(state);
        // Flat ground at 2 m, four tiles of it.
        state.scene.terrain.set_samples(64);
        for (i32 z = 0; z <= 1; ++z) {
            for (i32 x = 0; x <= 1; ++x) state.scene.terrain.set({x, z}, world::Terrain::Heights(64 * 64, 2.0f));
        }
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // The ground's bodies are made on workers: in before anything walks (so what is counted here is the same each run).
    void ground() {
        for (int i = 0; i < 5000 && (i < 2 || physics.bodies().ground_waiting(state.scene.terrain, {64.0, 2.0, 64.0})); ++i) {
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    world::EntityId giant(double x, double z, float size) {
        ground();
        const ai::CommandResult r = run("create_entity", {{"shape", "cube"},
                                                          {"position", {x, 2.0 + 0.9 * static_cast<double>(size), z}},
                                                          {"scale", {0.5, 1.8, 0.5}},
                                                          {"body", "none"}});
        GIANT_CHECK(r.ok);
        const world::EntityId id = r.ok ? r.value["id"].get<world::EntityId>() : 0;
        GIANT_CHECK(run("grow", {{"id", id}, {"size", size}, {"seconds", 0.0}}).ok);
        return id;
    }
    double footfall_seconds = 1.0 / 60.0; // (0: the game's time stands still)
    // A frame as main has them.
    void frame() {
        walkers.before_step(state.scene, 1.0 / 60.0);
        physics.update(state.scene, state.scene.take_changes(), 1.0 / 60.0);
        walkers.after_step();
        growth.place(state.scene, {&physics.poses(), &walkers.poses()}, nullptr);
        growth.update(state.scene, physics.simulating(), physics.runs(), 1.0 / 60.0);
        footfalls.update(state.scene, physics, growth, &walkers, nullptr, footfall_seconds);
    }
};

} // namespace

GIANT_TEST("footfalls: a foot's print and blow by its size; a foot is put down when it comes down after being lifted") {
    const FootfallState::Settings s;
    const FootfallState::Blow person = FootfallState::blow(s, 1.0f);
    GIANT_CHECK(person.depth == 0.0f && person.dust == 0.0f); // (under 2 cm: none)
    GIANT_CHECK(std::fabs(person.impulse - 35.0f) < 1e-3f && std::fabs(person.reach - 0.3f) < 1e-6f);
    const FootfallState::Blow big = FootfallState::blow(s, 100.0f);
    GIANT_CHECK(std::fabs(big.half_width - 5.0) < 1e-4 && big.stretch == 2.6f && std::fabs(big.depth - 1.2f) < 1e-5f);
    GIANT_CHECK(std::fabs(big.reach - 30.0f) < 1e-4f && std::fabs(big.impulse - 3.5e8f) < 1e5f && std::fabs(big.dust - 30.0f) < 1e-4f);
    // Within what a dent and a blow take, whatever the size; not a size: a person's.
    const FootfallState::Blow most = FootfallState::blow(s, 1000.0f);
    GIANT_CHECK(most.half_width * static_cast<double>(most.stretch) <= 200.0 + 1e-6 && most.impulse <= 1.0e9f && most.depth <= 100.0f);
    GIANT_CHECK(FootfallState::blow(s, std::nanf("")).impulse == person.impulse);
    FootfallState::Settings off = s;
    off.depth = 0.0f;
    off.force = 0.0f;
    GIANT_CHECK(FootfallState::blow(off, 100.0f).depth == 0.0f && FootfallState::blow(off, 100.0f).impulse == 0.0f);

    FootfallState::Foot foot;
    const float dt = 1.0f / 60.0f;
    const auto put = [&](float h) { return FootfallState::put_down(foot, h, dt); };
    GIANT_CHECK(!put(0.08f)); // first seen: standing
    GIANT_CHECK(!put(0.10f)); // shifted, not lifted
    GIANT_CHECK(!put(0.09f));
    GIANT_CHECK(!put(0.20f)); // lifted
    GIANT_CHECK(!put(0.15f)); // coming down (3 m/s)
    GIANT_CHECK(!put(0.09f)); // still coming down
    GIANT_CHECK(put(0.089f)); // slowed to a stop: down
    GIANT_CHECK(!put(0.088f)); // once
    GIANT_CHECK(!put(std::nanf("")));
    // And again, onto something higher than it stood on (a step up): where it stops counts, not how low it once was.
    GIANT_CHECK(!put(0.5f) && !put(0.3f) && put(0.2995f));
    // Standing there, shifting: none. Lifted a little over where it stands now and set down: one.
    GIANT_CHECK(!put(0.33f) && !put(0.30f));
    GIANT_CHECK(!put(0.40f) && !put(0.31f) && put(0.3095f));
    // Lifted and held up: none while it is up, however long.
    for (int i = 0; i < 100; ++i) GIANT_CHECK(!put(0.6f));
    // A giant's step, played ten times slower (a hundred times the size): 1 mm a frame is still coming down
    // (0.6 m/s in its clips' time), a tenth of that has stopped.
    FootfallState::Foot slow;
    GIANT_CHECK(!FootfallState::put_down(slow, 0.0f, dt, 0.1f) && !FootfallState::put_down(slow, 0.5f, dt, 0.1f));
    float h = 0.5f;
    for (int i = 0; i < 400; ++i) GIANT_CHECK(!FootfallState::put_down(slow, h -= 0.001f, dt, 0.1f));
    GIANT_CHECK(FootfallState::put_down(slow, h - 0.0001f, dt, 0.1f));
    // A pose not made again (the same height, frame after frame, on its way down) is not a foot stopped, until it
    // has stayed so longer than any pose is kept.
    FootfallState::Foot rare;
    GIANT_CHECK(!FootfallState::put_down(rare, 0.0f, dt) && !FootfallState::put_down(rare, 0.5f, dt));
    for (int pose = 0; pose < 3; ++pose) {
        for (int i = 0; i < 15; ++i) GIANT_CHECK(!FootfallState::put_down(rare, 0.4f - 0.15f * static_cast<float>(pose), dt)); // posed 4 times a second
    }
    GIANT_CHECK(!FootfallState::put_down(rare, 0.0f, dt)); // (0.1 m in a quarter second: coming down)
    int landed = 0;
    for (int i = 0; i < 30; ++i) landed += FootfallState::put_down(rare, 0.0f, dt) ? 1 : 0;
    GIANT_CHECK(landed == 1);
    // A blow reaches 60 m at most.
    GIANT_CHECK(most.reach == FootfallState::k_most_reach);
}

GIANT_TEST("footfalls: a giant walking presses a print each stride's half, left and right, one worked a frame") {
    Fixture f;
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const world::EntityId g = f.giant(20.0, 64.0, 50.0f); // a 35 m stride's half, feet 5 m wide and 13 m long
    const world::EntityId small = f.giant(20.0, 20.0, 2.0f); // under least_size
    f.frame();
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {110.0, 2.0, 64.0}}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", small}, {"to", {60.0, 2.0, 20.0}}}).ok);
    for (int i = 0; i < 60 * 12; ++i) f.frame(); // 12 s at 9.9 m/s
    GIANT_CHECK(f.walkers.find(g) != nullptr && f.walkers.find(g)->striding);
    const double x = f.walkers.find(g)->feet.x;
    GIANT_CHECK(x > 90.0);
    // One each 35 m walked, all the giant's.
    GIANT_CHECK(f.footfalls.count() == static_cast<u64>((x - 20.0) / 35.0) && f.footfalls.count() >= 2);
    GIANT_CHECK(f.footfalls.worked() == f.footfalls.count() && f.footfalls.waiting() == 0 && f.footfalls.dropped() == 0);
    const std::deque<FootfallState::Footfall>& recent = f.footfalls.recent();
    GIANT_CHECK(recent.size() == f.footfalls.count());
    GIANT_CHECK(recent[0].entity == g && recent[0].serial == 1 && recent[1].serial == 2 && recent[0].left != recent[1].left);
    GIANT_CHECK(recent[0].size == 50.0f && std::fabs(recent[0].yaw - 1.5707963f) < 0.01f); // walking along +x
    // To either side of its way, by half its radius (12.5 m round).
    GIANT_CHECK(std::fabs(std::fabs(recent[0].at.z - 64.0) - 6.25) < 0.01 && (recent[0].at.z - 64.0) * (recent[1].at.z - 64.0) < 0.0);
    GIANT_CHECK((recent[0].at.z < 64.0) == recent[0].left); // facing +x, its left is toward -z
    GIANT_CHECK(recent[0].tiles >= 1 && recent[0].printed && f.footfalls.printed() == f.footfalls.count());
    // The ground there is pressed in (0.6 m at the middle), along its way and not far to the side.
    const DVec3 at = recent[0].at;
    const world::Terrain& terrain = f.state.scene.terrain;
    GIANT_CHECK(std::fabs(terrain.height_at(at.x, at.z).value() - 1.4) < 0.1);
    GIANT_CHECK(terrain.height_at(at.x + 4.0, at.z).value() < 1.8); // along the foot
    GIANT_CHECK(terrain.height_at(at.x, at.z + 6.0).value() >= 2.0); // beside it: not pressed (the rim at most)
    GIANT_CHECK(terrain.height_at(20.0, 20.0).value() == 2.0 && terrain.height_at(40.0, 20.0).value() == 2.0); // the small one's way
    // Dust thrown up; the command tells the same.
    GIANT_CHECK(f.run("get_physics").value["dust"]["puffs"].get<int>() >= 1);
    const ai::CommandResult got = f.run("get_footfalls");
    GIANT_CHECK(got.ok && got.value["count"] == f.footfalls.count() && got.value["recent"].size() == recent.size());
    GIANT_CHECK(got.value["recent"][0]["id"] == g && got.value["recent"][0]["tiles"].get<int>() >= 1 &&
                (got.value["recent"][0]["foot"] == "left" || got.value["recent"][0]["foot"] == "right"));
    // Stopping the simulation: the ground is back (the dents are the simulation's), nothing waits.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(f.state.scene.terrain.height_at(at.x, at.z).value() == 2.0 && f.footfalls.waiting() == 0);
}

GIANT_TEST("footfalls: settings; off puts none down; each is told as it is worked; an entity gone puts none down") {
    Fixture f;
    ai::CommandResult r = f.run("set_footfalls", {{"least_size", 10.0}, {"depth", 0.5}, {"force", 2.0}, {"per_frame", 4},
                                                   {"print_seconds", 2.0}, {"most_tiles", 8}});
    GIANT_CHECK(r.ok && r.value["least_size"] == 10.0f && r.value["depth"] == 0.5f && r.value["force"] == 2.0f &&
                r.value["per_frame"] == 4 && r.value["on"] == true && r.value["print_seconds"] == 2.0f &&
                r.value["most_tiles"] == 8 && r.value["printed"] == 0);
    GIANT_CHECK(!f.run("set_footfalls", {{"depth", 5.0}}).ok && !f.run("set_footfalls", {{"per_frame", 0}}).ok &&
                !f.run("set_footfalls", {{"per_frame", 5}}).ok && !f.run("set_footfalls", {{"print_seconds", -1.0}}).ok);
    // Numbers that are none are put within range.
    FootfallState::Settings bad;
    bad.least_size = std::nanf("");
    bad.depth = -1.0f;
    bad.per_frame = 100;
    bad.print_seconds = std::nanf("");
    bad.most_tiles = 1u << 30;
    f.footfalls.set_settings(bad);
    GIANT_CHECK(f.footfalls.settings().least_size == 3.0f && f.footfalls.settings().depth == 0.0f &&
                f.footfalls.settings().per_frame == 4 && f.footfalls.settings().print_seconds == 0.5f &&
                f.footfalls.settings().most_tiles == 4096);
    f.footfalls.set_settings({});
    // Off: a giant walks and puts nothing down.
    GIANT_CHECK(f.run("set_footfalls", {{"on", false}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const world::EntityId g = f.giant(20.0, 64.0, 20.0f); // 14 m a stride's half, 6.3 m/s
    f.frame();
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {110.0, 2.0, 64.0}}}).ok);
    for (int i = 0; i < 300; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() == 0 && f.state.scene.terrain.height_at(30.0, 64.0).value() == 2.0);
    GIANT_CHECK(f.run("set_footfalls", {{"on", true}}).ok);
    for (int i = 0; i < 300; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() >= 1);
    // Told of each as it is worked.
    u64 told = 0;
    f.footfalls.on_footfall = [&](const FootfallState::Footfall& fall) {
        ++told;
        GIANT_CHECK(fall.entity == g && fall.serial == f.footfalls.worked());
    };
    const u64 before = f.footfalls.worked();
    for (int i = 0; i < 200; ++i) f.frame();
    GIANT_CHECK(told == f.footfalls.worked() - before && told >= 1);
    // Its entity gone: nothing more, nothing kept of it.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {g}}}).ok);
    const u64 count = f.footfalls.count();
    for (int i = 0; i < 60; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() == count);
}

GIANT_TEST("footfalls: no print by a foot too narrow to show, too soon, or once enough is dented; the blow still lands, and is her own") {
    Fixture f;
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    // Ten times: a foot 1 m wide, half the terrain's spacing here short of showing (half its width 0.5 m, spacing 1 m).
    const world::EntityId g = f.giant(20.0, 64.0, 10.0f); // 7 m a stride's half
    f.frame();
    // Whose blow it is, as each is told.
    std::vector<world::EntityId> whose;
    f.physics.on_impact = [&](const DVec3&, float, float) { whose.push_back(f.physics.blow_from()); };
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {110.0, 2.0, 64.0}}}).ok);
    for (int i = 0; i < 60 * 6; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() >= 2 && f.footfalls.worked() == f.footfalls.count() && f.footfalls.printed() == 0);
    GIANT_CHECK(!f.footfalls.recent()[0].printed && f.footfalls.recent()[0].tiles == 0 && f.physics.ground().tiles() == 0);
    GIANT_CHECK(whose.size() == f.footfalls.worked());
    for (const world::EntityId id : whose) GIANT_CHECK(id == g);
    GIANT_CHECK(f.physics.blow_from() == 0); // only while it is told
    // The game's time standing still: nothing is put down, though it is moved.
    const u64 count = f.footfalls.count();
    f.footfall_seconds = 0.0;
    for (int i = 0; i < 60 * 4; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() == count);
    f.footfall_seconds = 1.0 / 60.0;
    GIANT_CHECK(f.run("delete_entities", {{"ids", {g}}}).ok);
    // Thirty times, feet 3 m wide, a foot down each 21 m (2.7 s): with ten seconds asked between prints, one of two.
    GIANT_CHECK(f.run("set_footfalls", {{"print_seconds", 10.0}}).ok);
    const world::EntityId big = f.giant(8.0, 64.0, 30.0f);
    f.frame();
    GIANT_CHECK(f.run("walk_to", {{"id", big}, {"to", {125.0, 2.0, 64.0}}}).ok);
    const u64 before = f.footfalls.count();
    for (int i = 0; i < 60 * 9 && f.footfalls.count() < before + 2; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() == before + 2 && f.footfalls.printed() == 1);
    const usize tiles = f.physics.ground().tiles();
    GIANT_CHECK(tiles >= 1);
    // Enough dented already: no more prints, whatever the time between.
    GIANT_CHECK(f.run("set_footfalls", {{"print_seconds", 0.0}, {"most_tiles", static_cast<int>(tiles)}}).ok);
    for (int i = 0; i < 60 * 9 && f.footfalls.count() < before + 3; ++i) f.frame();
    GIANT_CHECK(f.footfalls.count() == before + 3 && f.footfalls.printed() == 1 && f.physics.ground().tiles() == tiles);
    GIANT_CHECK(!f.footfalls.recent().back().printed);
}

GIANT_TEST("footfalls: each is heard, lower and louder by its size, and shakes the player's view; her voice by her size") {
    // By size: how slowed, how loud, how far the view rides.
    GIANT_CHECK(AudioState::size_rate(1.0f) == 1.0f && std::fabs(AudioState::size_rate(10.0f) - 0.631f) < 0.001f);
    GIANT_CHECK(AudioState::size_rate(1000.0f) == 0.4f && AudioState::size_rate(0.0f) == 1.0f && AudioState::size_rate(std::nanf("")) == 1.0f);
    GIANT_CHECK(AudioState::size_rate(0.5f) > 1.1f && AudioState::size_rate(1e-9f) == audio::k_max_rate);
    GIANT_CHECK(AudioState::voice_rate(1.0f) == 1.0f && std::fabs(AudioState::voice_rate(10.0f) - 0.708f) < 0.001f);
    GIANT_CHECK(AudioState::voice_rate(1000.0f) == 0.5f && AudioState::voice_rate(-1.0f) == 1.0f);
    // (A game may raise it as she grows instead.)
    GIANT_CHECK(std::fabs(AudioState::voice_rate(10.0f, 0.07f) - 1.175f) < 0.001f && AudioState::voice_rate(1000.0f, 0.07f) == 1.5f);
    // Her voice's echoes: a person's few and near; huge, many, kilometres off and bent over ridges.
    const audio::EchoSettings near = AudioState::voice_echoes(1.0f), huge = AudioState::voice_echoes(100.0f);
    GIANT_CHECK(near.rays == 16 && near.max_distance == 300.0 && !near.diffract);
    GIANT_CHECK(huge.rays == 96 && huge.max_distance == 8000.0 && huge.diffract);
    GIANT_CHECK(AudioState::voice_echoes(10.0f).rays > 16 && AudioState::voice_echoes(10.0f).max_distance > 1600.0);
    GIANT_CHECK(AudioState::voice_echoes(std::nanf("")).rays == 16 && AudioState::voice_echoes(1000.0f).rays == 96);
    const FootfallState::Settings defaults;
    const float person = FootfallState::blow(defaults, 1.0f).impulse, ten = FootfallState::blow(defaults, 10.0f).impulse;
    GIANT_CHECK(std::fabs(AudioState::footfall_loudness(person) - 0.207f) < 0.01f);
    GIANT_CHECK(AudioState::footfall_loudness(ten) > 4.5f && AudioState::footfall_loudness(ten) < 6.0f);
    GIANT_CHECK(std::fabs(AudioState::footfall_loudness(1e9f) - 199.05f) < 0.1f && AudioState::footfall_loudness(1e12f) == 200.0f);
    GIANT_CHECK(AudioState::footfall_loudness(0.0f) == 0.0f && AudioState::footfall_loudness(std::nanf("")) == 0.0f);
    GIANT_CHECK(AudioState::voice_gain(10.0f) == 10.0f && AudioState::voice_gain(1e6f) == 1000.0f && AudioState::voice_gain(-1.0f) == 1.0f);
    GIANT_CHECK(std::fabs(FootfallState::shake(defaults, 10.0f, 0.0) - 0.0169f) < 0.0005f);
    GIANT_CHECK(std::fabs(FootfallState::shake(defaults, 10.0f, 40.0) - 0.0169f / 4.0f) < 0.0005f);
    GIANT_CHECK(FootfallState::shake(defaults, 1000.0f, 1999.0) == 0.06f && FootfallState::shake(defaults, 1000.0f, 2001.0) == 0.0f);
    GIANT_CHECK(FootfallState::shake(defaults, 100.0f, 0.0) == 0.06f && FootfallState::shake(defaults, 1.0f, 0.0) == 0.003f);
    GIANT_CHECK(FootfallState::shake(defaults, 10.0f, 200.0) == 0.0f && FootfallState::shake(defaults, 10.0f, std::nan("")) == 0.0f);
    FootfallState::Settings still = defaults;
    still.shake = 0.0f;
    GIANT_CHECK(FootfallState::shake(still, 100.0f, 0.0) == 0.0f);

    Fixture f;
    AudioState audio;
    PlayState play{f.physics};
    f.state.audio = &audio;
    f.state.play = &play;
    register_audio_commands(f.commands, f.state);
    connect_sounds(f.state);
    connect_sounds(f.state); // (once only)
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    const world::EntityId g = f.giant(20.0, 64.0, 50.0f);
    // The player stands 12 m off her way.
    f.state.camera.position = {60.0, 3.65, 76.0};
    GIANT_CHECK(play.start(f.state.scene, f.state.camera, f.state.scene_generation));
    float most_shake = 0.0f;
    double most_ride = 0.0, most_jump = 0.0, rode = 0.0;
    const auto frame = [&] {
        const bool playing = play.before_step(f.state.scene, f.state.camera, f.state.scene_generation, 1.0 / 60.0);
        audio.update(f.state.camera, 1.0 / 60.0);
        f.frame();
        if (!playing) return;
        const float pitch = f.state.camera.pitch_degrees, yaw = f.state.camera.yaw_degrees;
        play.after_step(f.state.camera, 1.0 / 60.0);
        GIANT_CHECK(f.state.camera.pitch_degrees == pitch && f.state.camera.yaw_degrees == yaw); // (where it looks: never)
        most_shake = std::max(most_shake, play.shaking());
        if (const auto p = play.player(); p && p->on_ground) {
            const double ride = f.state.camera.position.y - (p->position.y + 1.65);
            most_ride = std::max(most_ride, std::fabs(ride));
            most_jump = std::max(most_jump, std::fabs(ride - rode));
            rode = ride;
        }
    };
    for (int i = 0; i < 240 && play.waiting_for_ground(); ++i) frame();
    for (int i = 0; i < 60; ++i) frame();
    GIANT_CHECK(play.playing() && !play.waiting_for_ground() && play.shaking() == 0.0f && audio.footfalls() == 0);
    most_ride = most_jump = 0.0;
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {110.0, 2.0, 64.0}}}).ok);
    for (int i = 0; i < 60 * 12; ++i) frame();
    // Each footfall worked was heard: the thud at her size's rate, as loud as her blow.
    GIANT_CHECK(f.footfalls.worked() >= 2 && audio.footfalls() == f.footfalls.worked());
    GIANT_CHECK(audio.last_footfall_rate() == AudioState::size_rate(50.0f) && std::fabs(audio.last_footfall_rate() - 0.457f) < 0.001f);
    // Beside the player it is held to the sound's own level (the mix is not flat-topped by it).
    GIANT_CHECK(audio.last_footfall_heard() > 0.5f && audio.last_footfall_heard() <= AudioState::k_footfall_most);
    const float blow = FootfallState::blow(f.footfalls.settings(), 50.0f).impulse;
    GIANT_CHECK(audio.last_footfall_loudness() == AudioState::footfall_loudness(blow) && audio.last_footfall_loudness() > 40.0f);
    ai::CommandResult r = f.run("get_audio");
    GIANT_CHECK(r.ok && r.value["footfalls"] == audio.footfalls() && r.value["sounds"].dump().find("footfall") != std::string::npos);
    // And shook the view: by centimetres at 12 m from a foot fifty times a person's, coming in over
    // frames (no jump of more than a frame's ride), then still again.
    GIANT_CHECK(most_shake > 0.03f && most_shake <= PlayState::k_most_shake && most_ride > 0.01 && most_ride <= 0.08);
    GIANT_CHECK(most_jump < 0.04);
    for (int i = 0; i < 60 * 4 && play.shaking() > 0.0f; ++i) frame();
    GIANT_CHECK(play.shaking() == 0.0f);
    // Stopped while it shakes: gone, and not there again when play starts.
    play.shake(0.05f);
    frame();
    GIANT_CHECK(play.shaking() > 0.0f);
    play.stop(f.state.camera);
    GIANT_CHECK(play.shaking() == 0.0f);
    play.shake(0.05f); // (not playing: nothing)
    GIANT_CHECK(play.shaking() == 0.0f);
    f.state.camera.position = {60.0, 3.65, 76.0};
    GIANT_CHECK(play.start(f.state.scene, f.state.camera, f.state.scene_generation));
    for (int i = 0; i < 240 && play.waiting_for_ground(); ++i) frame();
    for (int i = 0; i < 30; ++i) frame();
    GIANT_CHECK(play.shaking() == 0.0f);
    // In the air nothing under the player shakes; the game's time standing still, what there is stays.
    play.jump();
    bool in_air = false;
    for (int i = 0; i < 30 && !in_air; ++i) {
        frame();
        const auto p = play.player();
        in_air = p && !p->on_ground;
    }
    GIANT_CHECK(in_air);
    play.shake(0.05f);
    GIANT_CHECK(play.shaking() == 0.0f);
    for (int i = 0; i < 120; ++i) frame();
    play.shake(0.05f);
    play.shake(0.05f); // (one on another: never over the most, in what is told either)
    GIANT_CHECK(play.shaking() == PlayState::k_most_shake);
    frame();
    const float left = play.shaking();
    GIANT_CHECK(f.run("get_footfalls").value["shaking"].get<float>() == left);
    play.after_step(f.state.camera, 0.0);
    GIANT_CHECK(left > 0.0f && play.shaking() == left);
    for (int i = 0; i < 60 * 4 && play.shaking() > 0.0f; ++i) frame();
    // Silent and still when set so; the blow still lands.
    r = f.run("set_footfalls", {{"sound", 0.0}, {"shake", 0.0}});
    GIANT_CHECK(r.ok && r.value["sound"] == 0.0 && r.value["shake"] == 0.0);
    const u64 heard = audio.footfalls(), worked = f.footfalls.worked();
    most_shake = 0.0f;
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {25.0, 2.0, 64.0}}}).ok);
    for (int i = 0; i < 60 * 10; ++i) frame();
    GIANT_CHECK(f.footfalls.worked() > worked && audio.footfalls() == heard && most_shake == 0.0f);
    GIANT_CHECK(!f.run("set_footfalls", {{"sound", 11.0}}).ok && !f.run("set_footfalls", {{"shake", -1.0}}).ok);
    // Twice as loud a setting: 5.7 times the impulse's worth (to the power 0.4: twice).
    GIANT_CHECK(f.run("set_footfalls", {{"sound", 2.0}, {"shake", 1.0}}).ok);
    GIANT_CHECK(f.run("walk_to", {{"id", g}, {"to", {110.0, 2.0, 64.0}}}).ok);
    for (int i = 0; i < 60 * 10 && audio.footfalls() == heard; ++i) frame();
    GIANT_CHECK(audio.footfalls() > heard);
    GIANT_CHECK(std::fabs(audio.last_footfall_loudness() - 2.0f * AudioState::footfall_loudness(blow)) < 0.5f);
    // Turned down, it is quieter beside the player too.
    audio.update(f.state.camera, 1.0 / 60.0);
    GIANT_CHECK(audio.footfall(f.state.scene, &f.physics, f.state.camera.position + DVec3{10.0, 0.0, 0.0}, 50.0f, blow, 0.25f));
    GIANT_CHECK(std::fabs(audio.last_footfall_heard() - 0.25f) < 1e-4f);
    // Her blow set to nothing: her weight is heard all the same.
    GIANT_CHECK(f.run("set_footfalls", {{"sound", 1.0}, {"force", 0.0}}).ok);
    const u64 so_far = audio.footfalls();
    for (int i = 0; i < 60 * 10 && audio.footfalls() == so_far; ++i) frame();
    GIANT_CHECK(audio.footfalls() > so_far && audio.last_footfall_loudness() == AudioState::footfall_loudness(blow));
    // More than four in a frame: four heard. One from past 5 km, or too quiet for its distance: not heard.
    audio.update(f.state.camera, 1.0 / 60.0);
    const DVec3 ear = f.state.camera.position;
    u32 played = 0;
    for (int i = 0; i < 6; ++i) played += audio.footfall(f.state.scene, &f.physics, ear + DVec3{20.0, 0.0, 0.0}, 10.0f, 1e5f) ? 1u : 0u;
    GIANT_CHECK(played == AudioState::k_max_footfalls);
    audio.update(f.state.camera, 1.0 / 60.0);
    GIANT_CHECK(!audio.footfall(f.state.scene, &f.physics, ear + DVec3{5100.0, 0.0, 0.0}, 100.0f, 1e9f));
    GIANT_CHECK(!audio.footfall(f.state.scene, &f.physics, ear + DVec3{500.0, 0.0, 0.0}, 1.0f, 35.0f));
    GIANT_CHECK(!audio.footfall(f.state.scene, &f.physics, ear + DVec3{20.0, 0.0, 0.0}, 10.0f, 1e5f, 0.0f));
    GIANT_CHECK(audio.footfall(f.state.scene, &f.physics, ear + DVec3{4000.0, 0.0, 0.0}, 100.0f, 1e9f));

    // Her voice: from over her, slowed and louder by how much she has grown (as her footfalls: 50 times).
    r = f.run("speak", {{"id", g}, {"sound", "tone"}, {"loudness", 0.5}});
    GIANT_CHECK(r.ok && r.value["size"] == 50.0 && r.value["rate"] == AudioState::voice_rate(50.0f));
    GIANT_CHECK(std::fabs(r.value["rate"].get<double>() - 0.556) < 0.001);
    GIANT_CHECK(std::fabs(r.value["loudness"].get<double>() - 25.0) < 0.01 && r.value["taps"].size() >= 1);
    GIANT_CHECK(r.value["at"][1].get<double>() > 100.0 && audio.last().has_value());
    // A line made for her size: at the rate given.
    r = f.run("speak", {{"id", g}, {"rate", 1.0}});
    GIANT_CHECK(r.ok && r.value["rate"] == 1.0 && r.value["loudness"] == 50.0);
    // One not grown speaks as it is; no such entity or sound: refused.
    const ai::CommandResult made = f.run("create_entity", {{"shape", "cube"}, {"position", {30.0, 2.5, 30.0}}, {"body", "none"}});
    GIANT_CHECK(made.ok);
    r = f.run("speak", {{"id", made.value["id"]}});
    GIANT_CHECK(r.ok && r.value["rate"] == 1.0 && r.value["size"] == 1.0 && r.value["loudness"] == 1.0);
    GIANT_CHECK(std::fabs(r.value["at"][1].get<double>() - 4.05) < 1e-6);
    GIANT_CHECK(!f.run("speak", {{"id", 999999}}).ok && !f.run("speak", {{"id", g}, {"sound", "no_such"}}).ok);
    GIANT_CHECK(!f.run("speak", Json::object()).ok && !f.run("speak", {{"id", g}, {"at", {0.0, 0.0, 0.0}}}).ok);
    // play_sound's rate.
    GIANT_CHECK(f.run("play_sound", {{"sound", "footfall"}, {"at", {30.0, 3.0, 30.0}}, {"rate", 0.5}}).ok);
    GIANT_CHECK(!f.run("play_sound", {{"at", {30.0, 3.0, 30.0}}, {"rate", 0.01}}).ok);
    play.stop(f.state.camera);
}

namespace {

// A shoe's sole 26 cm long (toes along +x) and 8 cm wide, a point every centimetre, each `height(u, v)`
// metres up (u from 0 at the heel to 0.26 at the toes, v from -0.04 to 0.04).
template <typename Height>
PosedSole test_sole(Height height, Vec3 forward = {1.0f, 0.0f, 0.0f}) {
    PosedSole sole;
    sole.forward = forward;
    sole.cell = 0.01f;
    const Vec3 side{-forward.z, 0.0f, forward.x};
    for (int i = 0; i <= 26; ++i) {
        for (int k = 0; k <= 8; ++k) {
            const float u = 0.01f * static_cast<float>(i), v = -0.04f + 0.01f * static_cast<float>(k);
            const float along = u - 0.13f;
            sole.points.push_back(Vec3{forward.x * along + side.x * v, height(u, v), forward.z * along + side.z * v});
        }
    }
    return sole;
}

float print_at(const world::Dent& dent, double along, double across) { return world::dent_offset(dent, along, across); }

} // namespace

GIANT_TEST("footprints: a flat sole presses its whole outline, as deep as the ground gives, with a rim round it") {
    const PosedSole flat = test_sole([](float, float) { return 0.0f; });
    const auto dirt = press_sole(flat, 0.03f, world::GroundGive{});
    GIANT_CHECK(dirt.has_value() && dirt->stamp != nullptr);
    if (!dirt) return;
    GIANT_CHECK(std::fabs(dirt->yaw) < 1e-4f && std::fabs(dirt->radius - 0.04) < 1e-3 && std::fabs(dirt->stretch - 3.25f) < 0.05f);
    GIANT_CHECK(std::fabs(dirt->depth - 0.03f) < 1e-3f);
    // Its middle sunk the whole 3 cm, heel and toes too; past the rim nothing.
    GIANT_CHECK(std::fabs(print_at(*dirt, 0.0, 0.0) + 0.03f) < 1e-3f);
    GIANT_CHECK(print_at(*dirt, -0.1, 0.0) < -0.025f && print_at(*dirt, 0.1, 0.0) < -0.025f);
    GIANT_CHECK(print_at(*dirt, 0.0, 0.3) == 0.0f && print_at(*dirt, 0.5, 0.0) == 0.0f);
    // Beside it, the ground pushed up (dirt: some; mud more; snow, which packs down, hardly).
    float dirt_rim = 0.0f;
    for (double v = 0.04; v < 0.09; v += 0.005) dirt_rim = std::max(dirt_rim, print_at(*dirt, 0.0, v));
    GIANT_CHECK(dirt_rim > 0.0f);
    const auto mud = press_sole(flat, 0.03f, world::ground_give(world::GroundKind::mud));
    const auto snow = press_sole(flat, 0.03f, world::ground_give(world::GroundKind::snow));
    GIANT_CHECK(mud && snow);
    if (!mud || !snow) return;
    GIANT_CHECK(print_at(*mud, 0.0, 0.0) < -0.045f); // mud gives more
    GIANT_CHECK(print_at(*snow, 0.0, 0.0) < -0.07f); // snow most
    float mud_rim = 0.0f, snow_rim = 0.0f;
    for (double v = 0.04; v < 0.09; v += 0.005) {
        mud_rim = std::max(mud_rim, print_at(*mud, 0.0, v));
        snow_rim = std::max(snow_rim, print_at(*snow, 0.0, v));
    }
    GIANT_CHECK(mud_rim > 2.0f * dirt_rim && mud_rim > 0.2f * 0.048f && snow_rim < 0.1f * 0.075f);
    // Rock hardly gives at all.
    const auto rock = press_sole(flat, 0.03f, world::ground_give(world::GroundKind::rock));
    GIANT_CHECK(rock && print_at(*rock, 0.0, 0.0) > -0.002f);
    // Nothing to press: none.
    GIANT_CHECK(!press_sole(flat, 0.0f, world::GroundGive{}).has_value());
    GIANT_CHECK(!press_sole(PosedSole{}, 0.03f, world::GroundGive{}).has_value());
}

GIANT_TEST("footprints: a high heel leaves its tip and ball, not its arch; a heel that lands first digs deeper; bare toes apart") {
    const world::GroundGive crisp{1.0f, 0.0f, 0.0f};
    // Heel tip (u under 2 cm) and ball and toes (u from 15 cm) on the ground; the arch 5 cm up.
    const PosedSole heeled = test_sole([](float u, float) { return u < 0.025f || u > 0.145f ? 0.0f : 0.05f; });
    const auto heel = press_sole(heeled, 0.03f, crisp);
    GIANT_CHECK(heel.has_value());
    if (!heel) return;
    GIANT_CHECK(print_at(*heel, -0.12, 0.0) < -0.025f); // the tip
    GIANT_CHECK(print_at(*heel, 0.08, 0.0) < -0.025f);  // the ball
    GIANT_CHECK(print_at(*heel, -0.03, 0.0) == 0.0f);   // under the arch
    // Deep snow: the arch presses too, less than the rest.
    const auto snow = press_sole(heeled, 0.03f, world::GroundGive{2.5f, 0.0f, 0.0f});
    GIANT_CHECK(snow && print_at(*snow, -0.03, 0.0) < -0.02f && print_at(*snow, -0.03, 0.0) > print_at(*snow, 0.08, 0.0) + 0.04f);
    // Tilted, the heel 2 cm lower than the toes: deeper at the heel.
    const PosedSole tilted = test_sole([](float u, float) { return 0.02f * u / 0.26f; });
    const auto tilt = press_sole(tilted, 0.03f, crisp);
    GIANT_CHECK(tilt && print_at(*tilt, -0.12, 0.0) < print_at(*tilt, 0.12, 0.0) - 0.015f);
    // Bare toes (from 22 cm), apart: between them the skin is a centimetre up, so shallower.
    const PosedSole bare = test_sole([](float u, float v) {
        if (u < 0.215f) return 0.0f;
        const float k = (v + 0.04f) / 0.02f; // a toe every 2 cm across
        return std::fabs(k - std::round(k)) > 0.4f ? 0.01f : 0.0f;
    });
    const auto toes = press_sole(bare, 0.015f, crisp);
    GIANT_CHECK(toes && print_at(*toes, 0.11, 0.0) < -0.012f && print_at(*toes, 0.11, 0.01) > -0.008f);
    // The way its toes point is its length's: toes along +z, a dent turned a quarter.
    const PosedSole turned = test_sole([](float, float) { return 0.0f; }, Vec3{0.0f, 0.0f, 1.0f});
    const auto quarter = press_sole(turned, 0.03f, crisp);
    GIANT_CHECK(quarter && std::fabs(quarter->yaw - 1.5707963f) < 1e-4f && std::fabs(quarter->stretch - 3.25f) < 0.05f);
    // Sand slumps: its edge is softer than a crisp ground's.
    const PosedSole flat = test_sole([](float, float) { return 0.0f; });
    const auto sand = press_sole(flat, 0.03f, world::ground_give(world::GroundKind::sand));
    const auto sharp = press_sole(flat, 0.03f * 1.3f, crisp);
    GIANT_CHECK(sand && sharp && print_at(*sand, 0.0, 0.035) > print_at(*sharp, 0.0, 0.035) + 0.002f);
}

GIANT_TEST("footprints: a sole posed through its joints and its entity, and the middle of its outline") {
    anim::FootSole sole;
    sole.joint = 0;
    sole.cell = 0.01f;
    sole.forward = {1.0f, 0.0f, 0.0f};
    for (int i = 0; i < 5; ++i) sole.points.push_back({0, Vec3{0.05f * static_cast<float>(i), -0.1f, 0.0f}});
    sole.points.push_back({1, Vec3{0.0f, 0.0f, 0.02f}});
    std::vector<Mat4> model = {mat4_from_transform({0.0f, 0.1f, 0.0f}, {}, {1.0f, 1.0f, 1.0f}),
                               mat4_from_transform({0.2f, 0.0f, 0.0f}, {}, {1.0f, 1.0f, 1.0f})};
    world::Transform at;
    at.position = {100.0, 5.0, 200.0};
    at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -1.5707963f); // +x turned to +z
    at.scale = {10.0f, 10.0f, 10.0f};
    const auto posed = pose_sole(sole, model, at);
    GIANT_CHECK(posed.has_value());
    if (!posed) return;
    GIANT_CHECK(std::fabs(posed->cell - 0.1f) < 1e-5f);
    GIANT_CHECK(std::fabs(posed->forward.z - 10.0f) < 1e-3f && std::fabs(posed->forward.x) < 1e-3f);
    const DVec3 middle = sole_middle(*posed);
    // Along +z from 0 to 2 m (and the toe's point at 2 m along, 0.2 m to the side), lowest at the ground.
    GIANT_CHECK(std::fabs(middle.z - 201.0) < 1e-3 && std::fabs(middle.y - 5.0) < 1e-4);
    // A joint past the matrices: none.
    sole.points.push_back({5, Vec3{}});
    GIANT_CHECK(!pose_sole(sole, model, at).has_value());
}

GIANT_TEST("footprints stress: broken soles, huge and tiny sizes, every ground, a thousand prints in budget") {
    // Broken input never makes a print or a bad number.
    PosedSole broken = test_sole([](float, float) { return 0.0f; });
    broken.forward = {0.0f, 1.0f, 0.0f}; // straight up: no way along the ground
    GIANT_CHECK(!press_sole(broken, 0.03f, world::GroundGive{}).has_value());
    PosedSole nan_ground = test_sole([](float, float) { return 0.0f; });
    GIANT_CHECK(!press_sole(nan_ground, NAN, world::GroundGive{}).has_value());
    GIANT_CHECK(!press_sole(nan_ground, 0.03f, world::GroundGive{NAN, NAN, NAN}).has_value() ||
                press_sole(nan_ground, 0.03f, world::GroundGive{NAN, NAN, NAN})->depth >= 0.0f);
    PosedSole line; // all on one line: no width
    line.forward = {1.0f, 0.0f, 0.0f};
    line.cell = 0.01f;
    for (int i = 0; i < 30; ++i) line.points.push_back({0.01f * static_cast<float>(i), 0.0f, 0.0f});
    GIANT_CHECK(!press_sole(line, 0.03f, world::GroundGive{}).has_value());
    // Every size from a person to a thousand times: the grid stays within its limit and the print as deep as asked.
    const world::GroundKind kinds[] = {world::GroundKind::rock, world::GroundKind::gravel, world::GroundKind::dirt, world::GroundKind::grass,
                                       world::GroundKind::sand, world::GroundKind::mud,    world::GroundKind::snow};
    for (const float size : {1.0f, 3.0f, 10.0f, 100.0f, 1000.0f}) {
        PosedSole big = test_sole([](float u, float) { return u < 0.025f || u > 0.145f ? 0.0f : 0.05f; });
        for (Vec3& p : big.points) p = p * size;
        big.cell *= size;
        for (const world::GroundKind k : kinds) {
            const world::GroundGive g = world::ground_give(k);
            const auto dent = press_sole(big, 0.012f * size, g);
            GIANT_CHECK(dent.has_value());
            if (!dent) continue;
            GIANT_CHECK(dent->stamp->along <= k_max_print_side && dent->stamp->across <= k_max_print_side);
            GIANT_CHECK(std::fabs(dent->depth - 0.012f * size * g.give) < 1e-3f * size);
            float lowest = 0.0f, highest = 0.0f;
            for (const float o : dent->stamp->offsets) {
                GIANT_CHECK(std::isfinite(o));
                lowest = std::min(lowest, o);
                highest = std::max(highest, o);
            }
            GIANT_CHECK(highest <= g.rim * 0.012f * size * g.give + 1e-5f && lowest >= -0.012f * size * g.give - 1e-5f);
            GIANT_CHECK(world::dent_reach(*dent) > 0.0 && world::dent_reach(*dent) < 0.5 * size);
        }
    }
    // A thousand prints of a sole of 1,600 points (a dense shoe), each pressed into the ground: in budget.
    PosedSole dense;
    dense.forward = {0.6f, 0.0f, 0.8f};
    dense.cell = 0.0065f;
    for (int i = 0; i < 40; ++i) {
        for (int k = 0; k < 40; ++k) dense.points.push_back({0.0065f * static_cast<float>(i), 0.0f, 0.002f * static_cast<float>(k)});
    }
    for (Vec3& p : dense.points) p = p * 30.0f;
    dense.cell *= 30.0f;
    world::Terrain t;
    t.set_samples(64);
    for (i32 z = 0; z <= 1; ++z) {
        for (i32 x = 0; x <= 1; ++x) t.set({x, z}, world::Terrain::Heights(64 * 64, 2.0f));
    }
    const giant::test::Work start;
    std::vector<world::CellCoord> changed;
    for (int n = 0; n < 1000; ++n) {
        const auto dent = press_sole(dense, 0.36f, world::ground_give(kinds[n % 7]));
        if (dent) world::apply_dent(t, *dent, 20.0 + static_cast<double>(n % 80), 20.0 + static_cast<double>((n / 80) * 7), changed);
    }
    const double ms = start.ms();
    // (A footfall is worked at most once a frame. With every access checked it takes several times as long,
    // on a slow machine 3 ms each.)
#ifdef NDEBUG
    constexpr double most_each = 1.5;
#else
    constexpr double most_each = 9.0;
#endif
    std::printf("    a dense sole's print: %.3f ms\n", ms / 1000.0);
    GIANT_CHECK(ms < 1000.0 * most_each);
    for (i32 z = 0; z <= 1; ++z) {
        for (i32 x = 0; x <= 1; ++x) {
            for (const float h : *t.find({x, z})) GIANT_CHECK(std::isfinite(h));
        }
    }
}

namespace {

// Flat ground 2 m up, four tiles, and a trail whose pictures are kept here (as main's renderer would).
struct Trail {
    world::Scene scene;
    FootprintTrail trail;
    struct Picture {
        rhi::TextureDesc desc;
        std::vector<u8> bytes;
        bool dropped = false;
    };
    std::vector<Picture> pictures;
    world::Ground weather{};
    DVec3 eye{40.0, 4.0, 40.0};
    Trail() {
        scene.terrain.set_samples(64);
        for (i32 z = 0; z <= 1; ++z) {
            for (i32 x = 0; x <= 1; ++x) scene.terrain.set({x, z}, world::Terrain::Heights(64 * 64, 2.0f));
        }
        trail.make_texture = [this](const rhi::TextureDesc& desc, std::span<const u8> bytes) {
            pictures.push_back({desc, std::vector<u8>(bytes.begin(), bytes.end())});
            return static_cast<render::TextureId>(pictures.size() - 1);
        };
        trail.drop_texture = [this](render::TextureId id) { pictures.at(id).dropped = true; };
        frame(); // (the first sees the scene and run: from here on the same)
    }
    void frame(std::optional<FootprintTrail::Player> player = std::nullopt, double seconds = 1.0 / 60.0, bool simulating = true) {
        trail.update(scene, nullptr, nullptr, nullptr, player, eye, weather, simulating, 1, seconds);
    }
    bool land(double x, double z, Vec3 forward = {1.0f, 0.0f, 0.0f}, double y = 2.0, bool left = true) {
        return trail.land(scene, FootprintTrail::shoe({x, y, z}, forward, left), nullptr, nullptr, weather, left);
    }
    // What a frame draws (its pictures sent first, as main does inside the frame).
    std::vector<render::Decal> drawn() {
        trail.make_pictures();
        std::vector<render::Decal> out;
        trail.decals(out);
        return out;
    }
    // The height picture's value (0 deepest, 255 level) at a point of the print's box (-0.5 to 0.5 each way).
    int height(const render::Decal& d, float bx, float bz) const {
        const Picture& p = pictures.at(d.height_map);
        const u32 i = std::min(p.desc.width - 1, static_cast<u32>((bx + 0.5f) * static_cast<float>(p.desc.width)));
        const u32 j = std::min(p.desc.height - 1, static_cast<u32>((bz + 0.5f) * static_cast<float>(p.desc.height)));
        return p.bytes.at(4u * (j * p.desc.width + i));
    }
};

} // namespace

GIANT_TEST("footprint trail: a shoe on the ground leaves a pressed print, its shape the sole's, as deep as the ground gives") {
    Trail t;
    GIANT_CHECK(t.land(30.0, 30.0));
    // Its picture reaches the GPU inside a frame, not when it is made.
    GIANT_CHECK(t.trail.prints().size() == 1 && t.pictures.empty() && t.trail.prints()[0].height_map == render::k_no_texture);
    std::vector<render::Decal> drawn = t.drawn();
    GIANT_CHECK(drawn.size() == 1 && t.pictures.size() == 1);
    if (drawn.size() != 1) return;
    const render::Decal d = drawn[0];
    GIANT_CHECK(d.press && d.shape == render::DecalShape::image && d.height_map == 0 && d.height_surface == 1.0f);
    // A whole chain of levels, each the last's halves averaged (calm far off).
    const Trail::Picture& pic = t.pictures[0];
    GIANT_CHECK(pic.desc.format == rhi::Format::rgba8_unorm && pic.desc.mips == rhi::full_mip_count(pic.desc.width, pic.desc.height));
    GIANT_CHECK(pic.bytes.size() == rhi::texture_bytes(pic.desc));
    const u8* last = pic.bytes.data() + rhi::level_offset(pic.desc, pic.desc.mips - 1);
    GIANT_CHECK(last[0] > 40 && last[0] < 255); // (the whole print averaged: some pressed, some level)
    // Dirt (no layers): a person's foot 1.5 cm deep.
    GIANT_CHECK(std::fabs(d.depth - 0.015f) < 1e-4f);
    GIANT_CHECK(d.reach == t.trail.settings().reach);
    // Its box: along the toes (+x) a little longer than the shoe, across a little wider, centred on it, on the ground.
    GIANT_CHECK(d.size.x > 0.26f && d.size.x < 0.34f);
    GIANT_CHECK(d.size.z > 0.1f && d.size.z < 0.17f);
    GIANT_CHECK(std::fabs(d.position.x - 30.0) < 0.02 && std::fabs(d.position.z - 30.0) < 0.02 && std::fabs(d.position.y - 2.0) < 1e-6);
    const Vec3 along = rotate(d.rotation, {1.0f, 0.0f, 0.0f});
    GIANT_CHECK(along.x > 0.999f);
    // Its picture: the heel and ball pressed (dark), the margin level (white), the arch's inner side shallower than its outer.
    GIANT_CHECK(t.height(d, -0.3f, 0.0f) < 40);
    GIANT_CHECK(t.height(d, 0.25f, 0.0f) < 40);
    GIANT_CHECK(t.height(d, -0.49f, -0.49f) == 255 && t.height(d, 0.49f, 0.49f) == 255);
    GIANT_CHECK(t.height(d, 0.0f, 0.25f) > t.height(d, 0.0f, -0.25f));
    // Turned: the box turns with the toes; the same sole, depth and edge: the same picture.
    GIANT_CHECK(t.land(40.0, 40.0, {0.0f, 0.0f, 1.0f}));
    drawn = t.drawn();
    GIANT_CHECK(rotate(drawn.back().rotation, {1.0f, 0.0f, 0.0f}).z > 0.999f);
    GIANT_CHECK(t.pictures.size() == 1);
    // Snow lying: deeper (2.5 times), bluer; a new picture for the new depth, one a frame.
    t.weather.snow_cover = 1.0f;
    t.frame();
    GIANT_CHECK(t.land(50.0, 50.0));
    drawn = t.drawn();
    const render::Decal snow = drawn.back();
    GIANT_CHECK(snow.depth > 0.03f && snow.base_color.z > snow.base_color.x);
    GIANT_CHECK(t.pictures.size() == 2);
    // A second new picture in the same frame waits its turn, then is printed.
    t.weather = {};
    t.weather.wetness = 1.0f;
    GIANT_CHECK(t.land(52.0, 50.0));
    GIANT_CHECK(t.trail.waiting() == 1 && t.trail.prints().size() == 3);
    t.frame();
    GIANT_CHECK(t.trail.waiting() == 0 && t.trail.prints().size() == 4);
    // Wet ground: darker and glossier than dry.
    drawn = t.drawn();
    GIANT_CHECK(drawn.back().base_color.x < d.base_color.x && drawn.back().roughness < d.roughness);
}

GIANT_TEST("footprint trail: a foot coming down heel first or on its toes still prints its whole sole") {
    for (const float tilt : {0.35f, -0.35f}) { // (its toes 9 cm under its heel, or over it)
        Trail t;
        PosedSole sole = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
        for (Vec3& p : sole.points) p.y -= tilt * p.x; // (along +x from the middle)
        GIANT_CHECK(t.trail.land(t.scene, sole, nullptr, nullptr, t.weather, true));
        const std::vector<render::Decal> drawn = t.drawn();
        GIANT_CHECK(drawn.size() == 1);
        // Heel, waist's outer side and ball all pressed (0 deepest, 255 level), as a level foot's.
        for (const float along : {-0.3f, 0.0f, 0.25f}) GIANT_CHECK(t.height(drawn.at(0), along, 0.0f) < 128);
        // Beside the sole: the ground as it was.
        GIANT_CHECK(t.height(drawn.at(0), 0.0f, 0.48f) > 200);
    }
}

GIANT_TEST("footprint trail: a coarse mesh's sole, curved up at heel and toes, still prints whole and smooth") {
    for (const float yaw : {0.0f, 0.52f}) { // (along x, and turned 30 degrees)
        Trail t;
        const PosedSole shoe = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
        // Every third point of the shoe's 1 cm lattice (a coarse mesh: points 3 cm apart, the
        // picture's cells 1 cm), its heel and toes curving up 3 cm (more than a print on dirt is deep).
        PosedSole sole = shoe;
        sole.points.clear();
        for (const Vec3& p : shoe.points) {
            const int i = static_cast<int>(std::lround((p.x + 0.13f) * 100.0f)), j = static_cast<int>(std::lround(p.z * 100.0f));
            if (((i % 3) + 3) % 3 != 0 || ((j % 3) + 3) % 3 != 0) continue;
            const float curve = 0.03f * (p.x / 0.13f) * (p.x / 0.13f);
            const float c = std::cos(yaw), sn = std::sin(yaw);
            sole.points.push_back(Vec3{p.x * c - p.z * sn, p.y + curve, p.x * sn + p.z * c});
        }
        sole.forward = Vec3{std::cos(yaw), 0.0f, std::sin(yaw)};
        GIANT_CHECK(sole.points.size() > 20);
        GIANT_CHECK(t.trail.land(t.scene, sole, nullptr, nullptr, t.weather, true));
        const std::vector<render::Decal> drawn = t.drawn();
        GIANT_CHECK(drawn.size() == 1);
        // Heel to toe pressed (0 deepest, 255 level), and no level ground between the points
        // along its middle: no grid of pits.
        int worst = 0;
        for (float along = -0.3f; along <= 0.3f; along += 0.02f) worst = std::max(worst, t.height(drawn.at(0), along, 0.0f));
        GIANT_CHECK(worst < 180);
        GIANT_CHECK(t.height(drawn.at(0), 0.0f, 0.0f) < 100);
    }
}

GIANT_TEST("footprint trail: a sole of rings of points far apart, with points up its sides, leaves no unpressed band across the print") {
    for (const float yaw : {0.0f, 0.52f}) {
        Trail t;
        const PosedSole shoe = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
        // A low-detail foot: a ring of vertices every 4 cm along it (1 cm apart round the ring: the
        // nearest point is close, the next ring far), and between the rings only the points up
        // its sides, 6 cm over the sole (further than a print is deep).
        PosedSole sole = shoe;
        sole.points.clear();
        const float c = std::cos(yaw), sn = std::sin(yaw);
        for (const Vec3& p : shoe.points) {
            const int i = static_cast<int>(std::lround((p.x + 0.13f) * 100.0f));
            const int ring = ((i % 4) + 4) % 4;
            if (ring == 0) sole.points.push_back(Vec3{p.x * c - p.z * sn, p.y, p.x * sn + p.z * c});
            if (ring == 2) sole.points.push_back(Vec3{p.x * c - p.z * sn, p.y + 0.06f, p.x * sn + p.z * c});
        }
        sole.forward = Vec3{c, 0.0f, sn};
        GIANT_CHECK(sole.points.size() > 20);
        GIANT_CHECK(t.trail.land(t.scene, sole, nullptr, nullptr, t.weather, true));
        const std::vector<render::Decal> drawn = t.drawn();
        GIANT_CHECK(drawn.size() == 1);
        // Pressed all the way along its middle (0 deepest, 255 level): no band of level ground
        // between two rings, and as deep between them as on them (within a tenth).
        int worst = 0, best = 255;
        for (float along = -0.3f; along <= 0.3f; along += 0.01f) {
            worst = std::max(worst, t.height(drawn.at(0), along, 0.0f));
            best = std::min(best, t.height(drawn.at(0), along, 0.0f));
        }
        GIANT_CHECK(worst - best < 26);
        // And no wider for it: level ground at its edge, as the shoe's own print has.
        GIANT_CHECK(t.height(drawn.at(0), 0.0f, 0.49f) > 200);
    }
}

GIANT_TEST("footprint trail: a print's wall is a smooth curve in its picture, not a flat facet a cell of its sole") {
    Trail t;
    GIANT_CHECK(t.land(30.0, 30.0));
    const std::vector<render::Decal> drawn = t.drawn();
    GIANT_CHECK(drawn.size() == 1);
    const auto& pic = t.pictures.at(drawn.at(0).height_map);
    // Across its middle, edge to floor: the picture has more texels than the shoe's 1 cm cells,
    // and down the wall no step between two texels is more than a third of its depth (cell for
    // cell, a wall two cells wide fell half of it a step).
    GIANT_CHECK(static_cast<double>(pic.desc.width) * 0.006 > static_cast<double>(drawn.at(0).size.x));
    const u32 mid = pic.desc.width / 2;
    int steepest = 0, deepest = 255;
    for (u32 j = 1; j < pic.desc.height; ++j) {
        const int here = pic.bytes.at(4u * (j * pic.desc.width + mid)), last = pic.bytes.at(4u * ((j - 1) * pic.desc.width + mid));
        steepest = std::max(steepest, std::abs(here - last));
        deepest = std::min(deepest, here);
    }
    GIANT_CHECK(deepest < 60);
    GIANT_CHECK(steepest * 3 < 255 - deepest);
    GIANT_CHECK(pic.desc.width <= k_max_print_side && pic.desc.height <= k_max_print_side);
}

GIANT_TEST("footprint trail: none off the ground, off the terrain, too shallow, paused, out of reach, or with nothing to draw them") {
    Trail t;
    GIANT_CHECK(!t.land(30.0, 30.0, {1.0f, 0.0f, 0.0f}, 3.0));   // a metre up: in the air, or on a floor
    GIANT_CHECK(!t.land(300.0, 300.0, {1.0f, 0.0f, 0.0f}, 2.0)); // no terrain there
    PosedSole up = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
    up.forward = {0.0f, 1.0f, 0.0f}; // pointing straight up: no way along the ground
    GIANT_CHECK(!t.trail.land(t.scene, up, nullptr, nullptr, {}));
    FootprintTrail::Settings s = t.trail.settings();
    s.depth = 0.001f; // under 2 mm
    t.trail.set_settings(s);
    GIANT_CHECK(!t.land(30.0, 30.0));
    s.depth = NAN; // (put within range: the default)
    s.reach = 1000.0f;
    t.trail.set_settings(s);
    GIANT_CHECK(t.trail.settings().depth == 0.015f && t.trail.settings().reach == 150.0f);
    s.reach = 40.0f;
    t.trail.set_settings(s);
    GIANT_CHECK(t.land(30.0, 30.0));
    // Those left past reach are dropped (now and then); the rest kept.
    GIANT_CHECK(t.land(45.0, 45.0));
    t.eye = {70.0, 4.0, 70.0};
    for (u64 i = 0; i < FootprintTrail::k_cull_frames; ++i) t.frame();
    GIANT_CHECK(t.trail.prints().size() == 1 && std::fabs(t.trail.prints()[0].position.x - 45.0) < 0.05);
    t.eye = {40.0, 4.0, 40.0};
    // Stopping the simulation clears them; paused, the player's walking leaves none.
    t.frame(std::nullopt, 1.0 / 60.0, false);
    GIANT_CHECK(t.trail.prints().empty());
    t.frame();
    for (int i = 0; i < 60; ++i) t.frame(FootprintTrail::Player{0, {30.0, 2.0, 30.0 + 0.1 * i}}, 0.0);
    GIANT_CHECK(t.trail.prints().empty());
    // Nor the player out of reach.
    for (int i = 0; i < 60; ++i) t.frame(FootprintTrail::Player{0, {100.0, 2.0, 100.0 + 0.1 * i}});
    GIANT_CHECK(t.trail.prints().empty());
    // Off: none, and none kept.
    s = t.trail.settings();
    s.on = false;
    t.trail.set_settings(s);
    GIANT_CHECK(!t.land(30.0, 30.0));
    // Nothing to make pictures with: dropped, counted.
    s.on = true;
    t.trail.set_settings(s);
    FootprintTrail bare;
    bare.update(t.scene, nullptr, nullptr, nullptr, std::nullopt, {}, {}, true, 1, 1.0 / 60.0);
    GIANT_CHECK(!bare.land(t.scene, FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true), nullptr, nullptr, {}));
    GIANT_CHECK(bare.dropped() == 1 && bare.prints().empty());
}

GIANT_TEST("footprint trail: the player leaves a print each stride, left and right in turn, the way they walk") {
    Trail t;
    struct Step {
        DVec3 at;
        Vec3 way;
        double length;
        bool left;
    };
    std::vector<Step> steps;
    t.trail.on_player_step = [&steps](const DVec3& at, const Vec3& way, double length, bool left) { steps.push_back({at, way, length, left}); };
    // Walking toward +z, 6 m at 6 cm a frame.
    for (int i = 0; i <= 100; ++i) t.frame(FootprintTrail::Player{0, {30.0, 2.0, 30.0 + 0.06 * i}});
    const auto prints = t.trail.prints();
    GIANT_CHECK(prints.size() == 8);
    for (usize k = 0; k < prints.size(); ++k) {
        const render::Decal& d = prints[k];
        GIANT_CHECK(rotate(d.rotation, {1.0f, 0.0f, 0.0f}).z > 0.999f);
        // Left (toward +x walking +z) first, then right.
        const double aside = (k % 2 == 0 ? 1.0 : -1.0) * FootprintTrail::k_player_aside;
        GIANT_CHECK(std::fabs(d.position.x - 30.0 - aside) < 0.03);
        if (k > 0) GIANT_CHECK(std::fabs(d.position.z - prints[k - 1].position.z - FootprintTrail::k_player_stride) < 0.07);
    }
    // Each told of as it came down, where its print lies.
    GIANT_CHECK(t.trail.follows_player() && steps.size() == prints.size());
    for (usize k = 0; k < std::min(steps.size(), prints.size()); ++k) {
        GIANT_CHECK(steps[k].left == (k % 2 == 0) && steps[k].way.z > 0.999f && std::fabs(steps[k].length - 0.26) < 1e-3);
        GIANT_CHECK(std::fabs(steps[k].at.x - prints[k].position.x) < 0.03 && std::fabs(steps[k].at.z - prints[k].position.z) < 0.03);
    }
    // A left and a right picture (their arches on their own inner sides).
    t.drawn();
    GIANT_CHECK(t.pictures.size() == 2);
    // Put somewhere else: no step.
    t.frame(FootprintTrail::Player{0, {35.0, 2.0, 35.0}});
    GIANT_CHECK(t.trail.prints().size() == 8);
    // Out of reach, nobody playing, or off: their feet are not followed (and it says so), until they are again.
    const DVec3 eye = t.eye;
    t.eye = {500.0, 4.0, 500.0};
    for (int i = 0; i < 40; ++i) t.frame(FootprintTrail::Player{0, {35.0, 2.0, 35.0 + 0.06 * i}});
    GIANT_CHECK(!t.trail.follows_player() && steps.size() == 8);
    t.eye = eye;
    t.frame();
    GIANT_CHECK(!t.trail.follows_player());
    t.frame(FootprintTrail::Player{0, {35.0, 2.0, 35.0}});
    GIANT_CHECK(t.trail.follows_player());
    FootprintTrail::Settings s = t.trail.settings();
    s.on = false;
    t.trail.set_settings(s);
    t.frame(FootprintTrail::Player{0, {35.0, 2.0, 35.1}});
    GIANT_CHECK(!t.trail.follows_player());
}

GIANT_TEST("footprint trail: pictures are bounded; one no print uses goes first; another scene's go with their files") {
    Trail t;
    // 60 soles (keys only: each is its own picture), one a frame: once 48 are each drawn by a print, more are dropped.
    std::vector<anim::FootSole> soles(60);
    for (usize i = 0; i < soles.size(); ++i) {
        t.frame();
        t.trail.land(t.scene, FootprintTrail::shoe({30.0 + 0.3 * static_cast<double>(i), 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true), &soles[i],
                     nullptr, {});
        t.drawn();
    }
    GIANT_CHECK(t.trail.pictures() == FootprintTrail::k_max_looks && t.trail.prints().size() == FootprintTrail::k_max_looks);
    GIANT_CHECK(t.trail.dropped() == soles.size() - FootprintTrail::k_max_looks);
    // The oldest prints gone: their pictures free, the least lately used replaced (and dropped from the GPU).
    FootprintTrail::Settings s = t.trail.settings();
    s.most = 40;
    t.trail.set_settings(s);
    t.frame();
    GIANT_CHECK(t.trail.land(t.scene, FootprintTrail::shoe({35.0, 2.0, 35.0}, {1.0f, 0.0f, 0.0f}, true), &soles[59], nullptr, {}));
    t.drawn();
    GIANT_CHECK(t.trail.pictures() == FootprintTrail::k_max_looks && t.pictures[0].dropped);
    for (const render::Decal& d : t.drawn()) GIANT_CHECK(!t.pictures.at(d.height_map).dropped);
    // A file nothing else holds, after another scene: its picture goes with it.
    auto file = std::make_shared<int>(1);
    t.frame();
    GIANT_CHECK(t.trail.land(t.scene, FootprintTrail::shoe({36.0, 2.0, 36.0}, {1.0f, 0.0f, 0.0f}, true), &soles[0], file, {}));
    t.drawn();
    const usize before = t.trail.pictures();
    const std::weak_ptr<int> held = file;
    file.reset();
    t.scene = world::Scene{};
    t.frame();
    GIANT_CHECK(t.trail.pictures() == before - 1 && held.expired());
}

GIANT_TEST("footprint trail stress: a crowd's thousands of prints kept to `most`, pictures bounded, one made a frame, in budget") {
    Trail t;
    t.eye = {60.0, 4.0, 60.0};
    FootprintTrail::Settings s = t.trail.settings();
    s.most = 3;
    t.trail.set_settings(s);
    for (int i = 0; i < 5; ++i) GIANT_CHECK(t.land(20.0 + i, 20.0));
    GIANT_CHECK(t.trail.prints().size() == 3 && std::fabs(t.trail.prints()[0].position.x - 22.0) < 0.05);
    s.most = 4096;
    s.reach = 150.0f;
    t.trail.set_settings(s);
    // Feet of every size and many grounds (each a new depth: a new picture, one a frame, the rest wait).
    const auto start = std::chrono::steady_clock::now();
    usize most_waiting = 0;
    for (int n = 0; n < 20000; ++n) {
        if (n % 20 == 0) {
            t.weather.snow_cover = static_cast<float>((n / 20) % 5) * 0.25f;
            t.weather.wetness = static_cast<float>((n / 100) % 3) * 0.5f;
            t.frame();
            t.drawn();
        }
        const float size = 0.3f + static_cast<float>(n % 37) * 0.1f; // a child's to a 4x giant's (too narrow for the terrain)
        const double a = 0.37 * n;
        PosedSole shoe = FootprintTrail::shoe({10.0 + std::fmod(n * 0.731, 100.0), 2.0, 10.0 + std::fmod(n * 0.377, 100.0)},
                                              {static_cast<float>(std::cos(a)), 0.0f, static_cast<float>(std::sin(a))}, n % 2 == 0);
        for (Vec3& p : shoe.points) p = p * size;
        shoe.cell *= size;
        t.trail.land(t.scene, shoe, nullptr, nullptr, t.weather, n % 2 == 0);
        most_waiting = std::max(most_waiting, t.trail.waiting());
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    GIANT_CHECK(t.trail.prints().size() == 4096);
    GIANT_CHECK(t.trail.pictures() <= FootprintTrail::k_max_looks);
    GIANT_CHECK(most_waiting <= FootprintTrail::k_max_waiting);
    // One picture a frame at most: 1000 frames.
    GIANT_CHECK(t.trail.pictures_made() <= 1000 + 2);
    const std::vector<render::Decal> drawn = t.drawn();
    usize live = 0;
    for (const auto& p : t.pictures) {
        live += p.dropped ? 0 : 1;
        GIANT_CHECK(p.desc.width <= k_max_print_side && p.desc.height <= k_max_print_side);
    }
    GIANT_CHECK(live == t.trail.pictures());
    // Every print draws a picture still kept, with good numbers.
    GIANT_CHECK(drawn.size() == 4096);
    for (const render::Decal& d : drawn) {
        GIANT_CHECK(d.height_map < t.pictures.size() && !t.pictures[d.height_map].dropped);
        GIANT_CHECK(std::isfinite(d.depth) && d.depth > 0.0f && d.depth <= render::k_max_press_depth);
        GIANT_CHECK(std::isfinite(d.size.x) && d.size.x > 0.0f && std::isfinite(d.position.x));
    }
    // (Sanitizers on: several times slower than a release build; a crowd lands a few dozen feet a second.)
    GIANT_CHECK(ms < 20000.0 * 1.0);
    // A frame at the most kept: what main does each frame (send pictures, gather the decals) in budget.
    // (The best of three runs of 20: a loaded runner's other work is not the trail's.)
    double frame_ms = 1e300;
    for (int run = 0; run < 3; ++run) {
        const auto frame_start = std::chrono::steady_clock::now();
        for (int f = 0; f < 20; ++f) {
            t.frame();
            t.drawn();
        }
        frame_ms = std::min(frame_ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame_start).count() / 20.0);
    }
    // (A release build takes 0.07 ms. A debug build with every access checked is held to 5 ms. Under the
    // thread sanitizer, which times nothing as it runs elsewhere, only that it has not gone wild: 5.19 ms
    // was seen on a runner.)
#ifdef NDEBUG
    double frame_limit_ms = 1.0;
#else
    double frame_limit_ms = 5.0;
#endif
#if defined(__SANITIZE_THREAD__)
    frame_limit_ms = 20.0;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
    frame_limit_ms = 20.0;
#endif
#endif
    std::printf("footprint trail: a frame at 4096 prints %.3f ms (limit %.0f ms)\n", frame_ms, frame_limit_ms);
    GIANT_CHECK(frame_ms < frame_limit_ms);
    // Broken soles: none, no bad numbers.
    PosedSole nan_sole = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
    nan_sole.points[3].x = NAN;
    nan_sole.cell = NAN;
    GIANT_CHECK(!t.trail.land(t.scene, nan_sole, nullptr, nullptr, {}));
    PosedSole huge = FootprintTrail::shoe({30.0, 2.0, 30.0}, {1.0f, 0.0f, 0.0f}, true);
    for (Vec3& p : huge.points) p = p * 1000.0f;
    GIANT_CHECK(!t.trail.land(t.scene, huge, nullptr, nullptr, {}));
}

GIANT_TEST("footprint trail: set_footprints and get_footprints") {
    Trail t;
    ai::CommandRegistry commands;
    EditorState state;
    state.footprints = &t.trail;
    register_footfall_commands(commands, state);
    const ai::CommandResult set = commands.execute("set_footprints", {{"depth", 0.03}, {"reach", 60.0}, {"most", 100}}, {});
    GIANT_CHECK(set.ok);
    GIANT_CHECK(t.trail.settings().most == 100 && std::fabs(t.trail.settings().reach - 60.0f) < 1e-6f);
    GIANT_CHECK(t.land(30.0, 30.0));
    // A reach set later reaches the prints already made.
    GIANT_CHECK(commands.execute("set_footprints", {{"reach", 80.0}}, {}).ok);
    GIANT_CHECK(t.drawn().at(0).reach == 80.0f);
    const ai::CommandResult got = commands.execute("get_footprints", Json::object(), {});
    GIANT_CHECK(got.ok && got.value["prints"].get<int>() == 1 && got.value["pictures"].get<int>() == 1);
    GIANT_CHECK(std::fabs(got.value["depth"].get<double>() - 0.03) < 1e-6);
    GIANT_CHECK(!commands.execute("set_footprints", {{"most", 5000}}, {}).ok);
    GIANT_CHECK(!commands.execute("set_footprints", {{"reach", 200}}, {}).ok);
    GIANT_CHECK(got.value["newest"].size() == 1 && got.value["most_now"].get<int>() == 100);
    // Played at a lower graphics level: fewer prints, nearer; the settings stay.
    t.trail.set_level(render::GraphicsQuality::low);
    GIANT_CHECK(t.trail.most_now() == 25 && t.trail.reach_now() == 40.0f && t.trail.settings().most == 100);
    GIANT_CHECK(t.drawn().at(0).reach == 40.0f);
    t.trail.set_level(render::GraphicsQuality::medium);
    GIANT_CHECK(t.trail.most_now() == 50 && t.trail.reach_now() == 60.0f);
    t.trail.set_level(render::GraphicsQuality::ultra);
    GIANT_CHECK(t.trail.most_now() == 100 && t.trail.reach_now() == 80.0f);
    // Kept to the level's most as more are made.
    t.trail.set_level(render::GraphicsQuality::low);
    for (int k = 0; k < 60; ++k) t.land(30.0 + 0.5 * k, 30.0);
    GIANT_CHECK(t.trail.prints().size() <= 25);
}
