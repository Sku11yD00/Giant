// How wet each character is: the water that touched it, rain, snow and frost (wet_characters.h).
#include "../src/wet_characters.h"

#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"

#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"
#include "giant_test.h"
#include "gltf_test_files.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_map>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// A file with two joints, 2 m tall, playing its clip (geometry tests' arm), on a null device when `gpu`.
struct Crowd {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    std::unique_ptr<AnimationState> animation;
    ai::CommandRegistry commands;
    EditorState state;
    PhysicsState physics;
    WetCharacters wet;
    std::string file;
    double level = -1000.0; // the water's, everywhere x < shore
    double shore = 1e9;
    double bank = -1e9;
    DVec3 asked_over{};
    std::unordered_map<world::EntityId, DVec3> walked; // where one is drawn, not where the scene has it
    WetCharacters::Sky sky;
    bool roof = false;
    float dry = 90.0f;
    u32 looks = 0;

    explicit Crowd(bool gpu = false) {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_wet_tests";
        std::filesystem::create_directories(dir);
        const std::filesystem::path path = dir / (gpu ? "arm_gpu.glb" : "arm.glb");
        const std::vector<u8> bytes = geometry::testing::skinned_arm();
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file = path.generic_string();
        if (gpu) {
            rhi::DeviceDesc desc;
            desc.backend = rhi::Backend::null;
            device = rhi::create_device(desc);
            renderer = render::Renderer::create(*device);
        }
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        animation = std::make_unique<AnimationState>(renderer.get());
        state.meshes = meshes.get();
        state.animation = animation.get();
        state.physics = &physics;
        state.wet_characters = &wet;
        register_scene_commands(commands, state);
        register_animation_commands(commands, state);
        register_physics_commands(commands, state);
    }
    ~Crowd() {
        animation.reset();
        meshes.reset();
    }
    ai::CommandResult run(const char* name, const Json& args) { return commands.execute(name, args, {}); }
    world::EntityId add(DVec3 at, double scale = 1.0) {
        auto r = run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {at.x, at.y, at.z}}, {"scale", {scale, scale, scale}}});
        GIANT_CHECK(r.ok);
        const world::EntityId id = r.ok ? r.value["id"].get<world::EntityId>() : 0;
        GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
        return id;
    }
    void step(double seconds) {
        animation->update(state.scene, *meshes, state.scene.take_changes(), seconds);
        wet.update(
            *animation, renderer.get(), seconds, dry,
            [&](double x, double, double) {
                ++looks;
                return x < shore && x > bank && level > -999.0 ? std::optional<double>(level) : std::nullopt;
            },
            [&](const DVec3&) { return sky; },
            [&](world::EntityId, const DVec3& over) {
                asked_over = over;
                return roof;
            },
            [&](const AnimationState::Animated& a) {
                world::Transform t = WetCharacters::placed(a);
                if (const auto w = walked.find(a.id); w != walked.end()) t.position = w->second;
                return t;
            });
    }
    void run_for(double seconds, double frame = 1.0 / 30.0) {
        for (double t = 0.0; t < seconds; t += frame) step(frame);
    }
};

bool about(double a, double b, double by) { return std::fabs(a - b) <= by; }

} // namespace

GIANT_TEST("wet characters: wet to the highest the water came, dry from when it left") {
    Crowd c(true);
    if (c.renderer == nullptr) return;
    const world::EntityId id = c.add({0.0, 0.0, 0.0});
    c.step(0.1);
    GIANT_CHECK(c.wet.has(id) && c.wet.find(id) != nullptr && c.wet.find(id)->dry(c.dry) && c.wet.all(c.dry).empty());
    c.level = 0.6;
    c.run_for(0.5);
    GIANT_CHECK(c.wet.find(id)->in_water && about(static_cast<double>(c.wet.find(id)->line), 0.6, 1e-3));
    c.level = 1.0; // deeper
    c.run_for(0.5);
    c.level = 0.3; // and shallower: the line stays
    c.run_for(0.5);
    GIANT_CHECK(about(static_cast<double>(c.wet.find(id)->line), 1.0, 1e-3));
    const render::MeshId copy = c.animation->find(id)->copy;
    GIANT_CHECK(c.renderer->skinned(copy));
    c.level = -5.0;
    c.run_for(10.0);
    const WetCharacters::Wet w = *c.wet.find(id);
    GIANT_CHECK(!w.in_water && about(static_cast<double>(w.since), 10.0, 0.5) && about(static_cast<double>(w.line), 1.0, 1e-3));
    // Paused: nothing dries.
    for (int i = 0; i < 50; ++i) c.step(0.0);
    GIANT_CHECK(c.wet.find(id)->since == w.since);
    c.run_for(90.0 * 4.0, 1.0);
    GIANT_CHECK(c.wet.find(id)->dry(c.dry) && c.wet.all(c.dry).empty());
}

GIANT_TEST("wet characters: the line is of its own size, a person's or a giant's") {
    Crowd c;
    const world::EntityId small = c.add({0.0, 0.0, 0.0});
    const world::EntityId giant = c.add({1000.0, 0.0, 0.0}, 100.0);
    c.level = 50.0;
    c.step(0.1);
    c.run_for(0.5);
    (void)small;
    GIANT_CHECK(c.wet.find(giant) != nullptr);
    if (c.wet.find(giant) == nullptr) return;
    GIANT_CHECK(about(static_cast<double>(c.wet.find(giant)->line), 0.5, 1e-3));
    // A lake beside her, however high, does not touch her; a river 4 m wide under her foot does.
    c.wet.clear();
    c.shore = 950.0;
    c.step(0.1);
    c.run_for(0.5);
    GIANT_CHECK(!c.wet.find(giant)->in_water && c.wet.find(giant)->line == 0.0f);
    c.level = 3.0;
    c.bank = 998.0;
    c.shore = 1002.0;
    c.run_for(0.5);
    GIANT_CHECK(c.wet.find(giant)->in_water && about(static_cast<double>(c.wet.find(giant)->line), 0.03, 1e-3));
}

GIANT_TEST("wet characters: rain soaks in, stays on indoors and dries; snow settles and melts into it; frost") {
    Crowd c;
    const world::EntityId id = c.add({0.0, 0.0, 0.0});
    c.step(0.1);
    c.sky.rain = 1.0f;
    c.run_for(10.0);
    const float some = c.wet.find(id)->rain;
    GIANT_CHECK(some > 0.1f && some < 0.5f);
    c.run_for(40.0);
    GIANT_CHECK(c.wet.find(id)->rain == 1.0f && c.wet.find(id)->rain_since == 0.0f);
    c.roof = true; // indoors, still raining
    c.run_for(11.0);
    GIANT_CHECK(c.wet.find(id)->rain == 1.0f && about(static_cast<double>(c.wet.find(id)->rain_since), 10.7, 0.6));
    c.run_for(400.0, 1.0);
    GIANT_CHECK(c.wet.find(id)->dry(c.dry));
    c.roof = false;
    c.sky = {0.0f, 1.0f, -8.0f, 0.0f};
    c.run_for(200.0, 0.5);
    GIANT_CHECK(c.wet.find(id)->snow == 1.0f && c.wet.find(id)->frost == 1.0f && c.wet.find(id)->rain == 0.0f);
    c.sky = {0.0f, 0.0f, 10.0f, 0.0f};
    c.run_for(40.0, 0.5);
    const WetCharacters::Wet w = *c.wet.find(id);
    GIANT_CHECK(w.snow == 0.0f && w.frost == 0.0f && w.rain > 0.3f && !w.dry(c.dry));
}

GIANT_TEST("wet characters: first seen in rain, as wet as the ground; under a roof, dry") {
    Crowd c;
    c.sky = {0.6f, 0.0f, 12.0f, 1.0f};
    const world::EntityId a = c.add({0.0, 0.0, 0.0});
    c.step(0.01);
    GIANT_CHECK(c.wet.find(a) != nullptr && c.wet.find(a)->rain == 1.0f);
    Crowd d;
    d.sky = c.sky;
    d.roof = true;
    const world::EntityId b = d.add({0.0, 0.0, 0.0});
    d.step(0.01);
    GIANT_CHECK(d.wet.find(b) != nullptr && d.wet.find(b)->rain == 0.0f);
}

GIANT_TEST("wet characters: wet_character sets it, refuses what it cannot, and a cleared game is dry") {
    Crowd c;
    const world::EntityId id = c.add({0.0, 0.0, 0.0});
    GIANT_CHECK(!c.run("wet_character", {{"entity", id}, {"water", 1.0}}).ok); // (not drawn yet)
    c.step(0.1);
    const auto r = c.run("wet_character", {{"entity", id}, {"water", 1.0}, {"rain", 0.5}, {"snow", 0.25}});
    GIANT_CHECK(r.ok && r.value["characters"].size() == 1 && r.value["characters"][0]["line"] == 1.0 && r.value["characters"][0]["rain"] == 0.5);
    GIANT_CHECK(!c.run("wet_character", {{"entity", id}, {"rain", 2.0}}).ok && !c.run("wet_character", {{"entity", 99999}}).ok);
    c.step(0.1);
    GIANT_CHECK(about(static_cast<double>(c.wet.find(id)->line), 1.0, 1e-6));
    GIANT_CHECK(c.run("wet_character", {{"entity", id}, {"dry", true}}).ok && c.wet.find(id)->dry(c.dry));
    GIANT_CHECK(c.run("wet_character", {{"entity", id}, {"water", 1.0}}).ok);
    c.wet.clear();
    c.step(0.1);
    GIANT_CHECK(c.wet.all(c.dry).empty());
    // Numbers no one should give.
    WetCharacters::Wet bad;
    bad.line = std::numeric_limits<float>::quiet_NaN();
    bad.rain = std::numeric_limits<float>::infinity();
    bad.snow = -3.0f;
    c.wet.set(id, bad);
    GIANT_CHECK(c.wet.find(id)->dry(c.dry));
}

GIANT_TEST("wet characters: a crowd in a river: each in turn, none left waiting, at little cost") {
    Crowd c(true);
    if (c.renderer == nullptr) return;
    c.animation->max_animated = 300;
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 300; ++i) ids.push_back(c.add({i * 1.5, 0.0, 0.0}));
    c.level = 1.0;
    c.step(1.0 / 60.0);
    double longest = 0.0;
    u32 most = 0;
    for (int i = 0; i < 60; ++i) {
        c.animation->update(c.state.scene, *c.meshes, c.state.scene.take_changes(), 1.0 / 60.0);
        const auto from = std::chrono::steady_clock::now();
        c.step(0.0);
        c.step(1.0 / 60.0);
        longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        most = std::max(most, c.wet.soaks());
    }
    usize wet = 0;
    for (const world::EntityId id : ids) wet += c.wet.find(id) != nullptr && c.wet.find(id)->line > 0.9f ? 1u : 0u;
    GIANT_CHECK(wet == c.animation->animated() && wet > 50);
    GIANT_CHECK(most <= WetCharacters::k_soaks_a_frame);
    std::printf("    300 in a river: %.2f ms the worst two updates, %u marked at most, %u lookups in the last\n", longest, most, c.wet.lookups());
    // No one waits longer than the others: with everyone due every frame, each is marked again within a second.
    for (const world::EntityId id : ids) GIANT_CHECK(c.wet.find(id)->since < 1.0f);
    GIANT_CHECK(longest < 200.0); // (any machine, debug build)
}

GIANT_TEST("wet characters: one that walks is wet where it walks, not where the scene has it") {
    Crowd c;
    c.level = 1.0;
    c.bank = 50.0; // water only past x 50
    const world::EntityId id = c.add({0.0, 0.0, 0.0});
    c.step(0.1);
    c.run_for(0.5);
    GIANT_CHECK(!c.wet.find(id)->in_water);
    c.walked[id] = {60.0, 0.0, 0.0};
    c.run_for(0.5);
    GIANT_CHECK(c.wet.find(id)->in_water && about(static_cast<double>(c.wet.find(id)->line), 1.0, 1e-3));
    // And its roof is looked for over it there, from its own height and no higher.
    c.sky.rain = 1.0f;
    c.run_for(1.0);
    GIANT_CHECK(about(c.asked_over.x, 60.0, 1.5) && c.asked_over.y < 2.1);
}

GIANT_TEST("wet characters: wet stays through a copy made anew, and one out of sight dries") {
    Crowd c(true);
    if (c.renderer == nullptr) return;
    const world::EntityId id = c.add({0.0, 0.0, 0.0});
    c.level = 1.0;
    c.step(0.1);
    c.run_for(0.5);
    c.level = -50.0;
    c.run_for(5.0);
    GIANT_CHECK(c.run("set_animation", {{"id", id}, {"clip", nullptr}}).ok || c.run("set_animation", {{"id", id}, {"remove", true}}).ok);
    c.step(0.1);
    c.step(0.1);
    GIANT_CHECK(c.animation->find(id) == nullptr && !c.wet.has(id) && c.wet.find(id) != nullptr && c.wet.find(id)->line > 0.9f);
    GIANT_CHECK(c.run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
    bool laid = false;
    for (int i = 0; i < 4; ++i) {
        c.step(0.02);
        laid = laid || c.wet.soaks() == 1; // (out of the water: only what it was)
    }
    GIANT_CHECK(c.wet.has(id) && laid && c.wet.find(id)->line > 0.9f && about(static_cast<double>(c.wet.find(id)->since), 5.2, 0.5));
    GIANT_CHECK(c.run("remove_entity", {{"id", id}}).ok || c.run("delete_entity", {{"id", id}}).ok);
    c.run_for(400.0, 1.0);
    GIANT_CHECK(c.wet.find(id) == nullptr && c.wet.size() == 0);
}
