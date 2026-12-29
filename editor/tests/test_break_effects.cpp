// What breaking looks and sounds like: out of the seams, by the material, within its budgets.
#include "../src/audio_state.h"
#include "../src/break_effects.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include "giant/world/effects.h"

#include <cmath>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

constexpr world::Surface k_all[] = {world::Surface::standard, world::Surface::metal, world::Surface::concrete, world::Surface::brick,
                                    world::Surface::glass,    world::Surface::wood,  world::Surface::foliage,  world::Surface::dirt,
                                    world::Surface::flesh,    world::Surface::stone, world::Surface::plaster,  world::Surface::drywall};

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    EffectsState effects;
    AudioState audio;
    BreakEffects breaking;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        state.effects = &effects;
        state.audio = &audio;
        state.break_effects = &breaking;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        state.camera.position = {0.0, 2.0, 12.0};
        (void)run("create_entity", {{"shape", "plane"}, {"scale", {600, 1, 600}}});
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A wall of 4 x 3 panels of `surface` a metre square, standing.
    world::EntityId wall(const char* kit, const char* surface) {
        Json pieces = Json::array();
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 4; ++x) {
                pieces.push_back({{"shape", "cube"}, {"position", {x - 1.5, y + 0.5, 0.0}}, {"scale", {1.0, 1.0, 0.2}}, {"surface", surface}});
            }
        }
        const ai::CommandResult made = run("create_kit", {{"name", kit}, {"pieces", pieces}, {"breakable", true}, {"strength", 50.0}});
        if (!made.ok) std::printf("  create_kit: %s\n", made.error.c_str());
        GIANT_CHECK(made.ok);
        const ai::CommandResult placed = run("create_entity", {{"kit", kit}, {"position", {0.0, 0.0, 0.0}}});
        if (!placed.ok) std::printf("  create_entity: %s\n", placed.error.c_str());
        return placed.ok ? placed.value["id"].get<world::EntityId>() : 0;
    }
    // A frame as main runs it: a step, the effects, what broke; the looks thrown, by name.
    std::map<std::string, u32> frame() {
        (void)run("step_physics", {{"seconds", 1.0 / 60.0}});
        audio.update(state.camera, 1.0 / 60.0);
        effects.update(state.scene, state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
        breaking.update(state, 1.0 / 60.0);
        std::map<std::string, u32> thrown;
        for (const render::ParticleBurst& b : effects.take()) {
            for (const char* look : {"break_dust", "brick_dust", "plaster_dust", "debris_chips", "brick_chips", "plaster_chips", "splinters", "glass_shards", "sparks"}) {
                if (effects.style_index(look) == b.style) thrown[look] += b.count;
            }
            GIANT_CHECK(std::isfinite(b.position.y) && std::isfinite(b.size_scale) && b.count > 0);
        }
        return thrown;
    }
};

} // namespace

GIANT_TEST("breaking: every material's looks and sounds are there") {
    AudioState audio;
    for (const world::Surface s : k_all) {
        const BreakLook& l = break_look(s);
        for (const char* look : {l.chips, l.dust}) GIANT_CHECK(look == nullptr || world::find_particle_look({}, look) != nullptr);
        for (const char* sound : {l.tears, l.gives, l.lands}) GIANT_CHECK(sound == nullptr || audio.find(sound).has_value());
    }
    GIANT_CHECK(break_look(world::Surface::flesh).chips == nullptr && break_look(world::Surface::flesh).tears == nullptr);
}

GIANT_TEST("breaking: a wall struck throws its own material's dust and chips and is heard; its kit, and the settings, turn that down") {
    const auto struck = [](const char* surface, float kit_amount, const Json& settings) {
        Fixture f;
        (void)f.wall("wall", surface);
        if (kit_amount != 1.0f) GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"break_effects", kit_amount}}).ok);
        if (!settings.empty()) GIANT_CHECK(f.run("set_break_effects", settings).ok);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        (void)f.frame();
        GIANT_CHECK(f.breaking.counts().told == 0);
        GIANT_CHECK(f.run("impact", {{"point", {0.0, 1.5, 0.5}}, {"radius", 1.2}, {"impulse", 4000.0}}).ok);
        std::map<std::string, u32> all;
        for (int i = 0; i < 90; ++i) {
            for (const auto& [look, n] : f.frame()) all[look] += n;
        }
        all["heard"] = static_cast<u32>(f.breaking.counts().heard);
        all["told"] = static_cast<u32>(f.breaking.counts().told);
        GIANT_CHECK(f.physics.breaks_told().events().empty()); // (taken)
        return all;
    };
    const auto show = [](const char* of, const std::map<std::string, u32>& all) {
        std::printf("  %s:", of);
        for (const auto& [look, n] : all) std::printf(" %s %u", look.c_str(), n);
        std::printf("\n");
    };
    auto brick = struck("brick", 1.0f, Json::object());
    show("brick", brick);
    GIANT_CHECK(brick["brick_chips"] > 40 && brick["brick_dust"] > 10 && brick["glass_shards"] == 0 && brick["debris_chips"] == 0 && brick["heard"] > 1);
    auto glass = struck("glass", 1.0f, Json::object());
    show("glass", glass);
    GIANT_CHECK(glass["glass_shards"] > 80 && glass["break_dust"] == 0 && glass["heard"] > 1);
    auto wood = struck("wood", 1.0f, Json::object());
    GIANT_CHECK(wood["splinters"] > 40 && wood["brick_dust"] == 0);
    auto more = struck("brick", 2.0f, Json::object());
    GIANT_CHECK(more["brick_chips"] > brick["brick_chips"] * 3 / 2);
    auto none = struck("brick", 0.0f, Json::object());
    GIANT_CHECK(none["told"] > 0 && none["brick_chips"] == 0 && none["brick_dust"] == 0 && none["heard"] == 0);
    auto quiet = struck("brick", 1.0f, {{"dust", 0}, {"sound", 0}});
    GIANT_CHECK(quiet["brick_dust"] == 0 && quiet["heard"] == 0 && quiet["brick_chips"] == brick["brick_chips"]);
    auto still = struck("brick", 1.0f, {{"chips", 0}});
    GIANT_CHECK(still["brick_chips"] == 0 && still["brick_dust"] > 0);
}

GIANT_TEST("breaking: a town coming down keeps to its budgets, few sounds at once, and costs the frame little") {
    Fixture f;
    world::Kit town;
    town.name = "town";
    town.breakable = true;
    // Forty towers of 12 storeys in panels, a street apart.
    for (int s = 0; s < 12; ++s) {
        for (int x = 0; x < 4; ++x) {
            for (int z = 0; z < 4; ++z) {
                world::KitPiece p;
                p.shape = world::Shape::cube;
                p.transform.position = {x * 2.0 - 3.0, s * 2.0 + 1.0, z * 2.0 - 3.0};
                p.transform.scale = {2.0f, 2.0f, 2.0f};
                p.material.surface = k_all[static_cast<usize>(s) % 5];
                town.pieces.push_back(p);
            }
        }
    }
    f.state.scene.kits.push_back(town);
    for (int k = 0; k < 40; ++k) {
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = "town";
        e.transform.position = {(k % 8) * 20.0 - 70.0, 0.0, (k / 8) * -20.0};
        (void)f.state.scene.add(e);
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    (void)f.frame();
    GIANT_CHECK(f.run("impact", {{"point", {0.0, 0.0, -40.0}}, {"radius", 200.0}, {"impulse", 1.0e8}}).ok);
    double worst = 0.0;
    u64 heard = 0;
    u32 most_born = 0, voices = 0;
    for (int i = 0; i < 240; ++i) {
        (void)f.run("step_physics", {{"seconds", 1.0 / 60.0}});
        f.audio.update(f.state.camera, 1.0 / 60.0);
        f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
        const giant::test::Work work;
        f.breaking.update(f.state, 1.0 / 60.0);
        worst = std::max(worst, work.ms());
        most_born = std::max(most_born, f.effects.stats().breaks);
        GIANT_CHECK(f.breaking.counts().heard - heard <= BreakEffects::k_heard_a_frame);
        heard = f.breaking.counts().heard;
        voices = std::max(voices, f.audio.mixer().stats().voices);
        GIANT_CHECK(f.audio.breaking_now() <= AudioState::k_most_breaking + AudioState::k_loud_breaking);
        (void)f.effects.take();
    }
    const BreakEffects::Counts& c = f.breaking.counts();
    std::printf("  told %llu, drawn %llu, heard %llu (%u voices at once), %u particles a frame at most, worst %.2f ms\n",
                static_cast<unsigned long long>(c.told), static_cast<unsigned long long>(c.drawn), static_cast<unsigned long long>(c.heard), voices,
                most_born, worst);
    GIANT_CHECK(c.told > 1000 && c.heard > 20 && c.heard < 240 && voices <= AudioState::k_most_breaking + AudioState::k_loud_breaking);
    GIANT_CHECK(most_born <= f.effects.break_births_per_frame && giant::test::in_time(worst < 8.0));
}

GIANT_TEST("breaking: other sounds by material, and by what happens; what is not one is refused") {
    Fixture f;
    GIANT_CHECK(!f.run("set_break_effects", {{"sounds", {{"cheese", "snap"}}}}).ok);
    GIANT_CHECK(!f.run("set_break_effects", {{"sounds", {{"brick/eaten", "snap"}}}}).ok);
    GIANT_CHECK(!f.run("set_break_effects", {{"sounds", {{"brick", "no such sound"}}}}).ok);
    GIANT_CHECK(!f.run("set_break_effects", {{"dust", 5}}).ok && !f.run("set_break_effects", {{"dust", -1}}).ok);
    GIANT_CHECK(f.breaking.settings == BreakEffects::Settings{});
    const ai::CommandResult r = f.run("set_break_effects", {{"sounds", {{"brick/torn", "clang"}, {"wood", "thud"}}}});
    GIANT_CHECK(r.ok && r.value["sounds"].size() == 2);
    GIANT_CHECK(f.run("set_break_effects", {{"sounds", {{"wood", ""}}}}).value["sounds"].size() == 1);
}

GIANT_TEST("breaking: the more dust hangs in a place the less more of it adds; it clears") {
    Fixture f;
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    (void)f.frame();
    const DVec3 at{0.0, 1.0, -8.0}, elsewhere{60.0, 1.0, -8.0};
    float all = 0.0f, last = 100.0f;
    for (int k = 0; k < 100; ++k) { // a building's worth in one place
        const float given = f.breaking.thinned(at, 40.0f);
        GIANT_CHECK(given > 0.0f && given <= last && given <= 40.0f);
        last = given;
        all += given;
    }
    std::printf("  dust: %.0f puffs of 4000, the last %.1f of 40\n", static_cast<double>(all), static_cast<double>(last));
    GIANT_CHECK(all < 1000.0f && last < 6.0f && f.breaking.thinned(elsewhere, 40.0f) == 40.0f);
    for (int k = 0; k < 1200; ++k) (void)f.frame();
    GIANT_CHECK(f.breaking.thinned(at, 40.0f) == 40.0f);
    // (Far off, beside a cell's edge, or no place at all: still a number.)
    for (const DVec3& far_off : {DVec3{1.0e300, -1.0e300, 0.0}, DVec3{-6.0, 0.0, 6.0}}) GIANT_CHECK(f.breaking.thinned(far_off, 1.0f) > 0.0f);
}
