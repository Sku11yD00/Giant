// Skinned entities playing their clips: the saved animation, the view's
// commands, the limit on how many animate, and their own posed copies drawn.
#include "../src/animation_state.h"
#include "../src/audio_state.h"
#include "../src/game_ui.h"
#include "../src/editor_commands.h"
#include "../src/footfall_state.h"
#include "../src/footprint_trail.h"
#include "../src/growth_state.h"
#include "../src/hit_targets.h"
#include "../src/lip_shapes.h"
#include "../src/physics_state.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/scene_render.h"
#include "../src/world_streaming.h"

#include "giant_test.h"
#include "cc_face_test_files.h"
#include "fbx_test_files.h"
#include "gltf_test_files.h"

#include <cstring>
#include <span>

#include "giant/rhi/rhi.h"
#include "giant/world/scene.h"
#include "giant/audio/lipsync.h"
#include "giant/audio/sounds.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <random>
#include <filesystem>
#include <fstream>
#include <utility>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// The two-joint arm (geometry tests): clips "bend" (the elbow a quarter
// turn about z over 1 s, its top swinging to x = -1), "hop", "bend (2)".
std::string arm_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "arm.glb";
    const std::vector<u8> bytes = geometry::testing::skinned_arm();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

std::string ball_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "triangle.glb";
    // One triangle, not skinned.
    std::vector<u8> bin;
    geometry::testing::append(bin, std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0});
    geometry::testing::append(bin, std::vector<u32>{0, 1, 2});
    const std::string json =
        R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"buffers":[{"byteLength":48}],)"
        R"("bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12}],)"
        R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},)"
        R"({"bufferView":1,"componentType":5125,"count":3,"type":"SCALAR"}]})";
    const std::vector<u8> bytes = geometry::testing::make_glb(json, bin);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// The commands over a scene; a null-device renderer when `gpu`.
struct Fixture {
    std::unique_ptr<rhi::Device> device;
    std::unique_ptr<render::Renderer> renderer;
    std::unique_ptr<MeshLibrary> meshes;
    std::unique_ptr<AnimationState> animation;
    ai::CommandRegistry commands;
    EditorState state;
    SceneFrame frame;
    rhi::TextureHandle target;
    std::string arm = arm_file();
    explicit Fixture(bool gpu = false) {
        if (gpu) {
            rhi::DeviceDesc desc;
            desc.backend = rhi::Backend::null;
            device = rhi::create_device(desc);
            renderer = render::Renderer::create(*device);
            rhi::TextureDesc t;
            t.width = 160;
            t.height = 90;
            t.format = rhi::Format::rgba8_srgb;
            t.usage = rhi::TextureUsage::render_target;
            target = device->create_texture(t);
        }
        meshes = std::make_unique<MeshLibrary>(renderer.get());
        animation = std::make_unique<AnimationState>(renderer.get());
        state.meshes = meshes.get();
        state.animation = animation.get();
        register_scene_commands(commands, state);
        register_animation_commands(commands, state);
    }
    ~Fixture() {
        animation.reset(); // copies leave the renderer first
        meshes.reset();
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        ai::ExecuteOptions options;
        options.record_history = true;
        return commands.execute(name, args, options);
    }
    world::EntityId add_arm(double x = 0.0) {
        const auto r = run("create_entity", {{"shape", "mesh"}, {"mesh", arm}, {"position", {x, 0.0, 0.0}}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // A frame as main runs one: the animation follows, then the scene is drawn.
    // (Without a renderer, the scene's changes go to the animation directly.)
    void frame_step(double seconds) {
        animation->skin_relief = state.render_settings.skin_relief && state.render_settings.gpu_culling; // (as main)
        if (renderer == nullptr) {
            animation->update(state.scene, *meshes, state.scene.take_changes(), seconds);
            return;
        }
        animation->update(state.scene, *meshes, frame.take_for_animation(), seconds);
        animation->follow_now(state.scene, *meshes, state.scene.untaken_changes()); // as main, before the cells
        const std::vector<world::EntityId> redraw = animation->take_redraw();
        scene_frame(state.scene, *renderer, *meshes, frame, nullptr, nullptr, nullptr, nullptr, redraw, nullptr,
                    nullptr, {}, &animation->copies(), nullptr, {}, nullptr, nullptr, nullptr, nullptr,
                    &animation->part_copies());
        frame.take_for_followers();
        render::FrameInput input;
        input.view.position = {0.0, 1.0, 6.0};
        input.instances = frame.instances;
        input.cells = frame.cells;
        input.materials = frame.materials;
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        renderer->render(*cmd, target, input);
        device->end_frame();
    }
    Json get(world::EntityId id) {
        const auto r = run("get_animation", {{"id", id}});
        GIANT_CHECK(r.ok);
        return r.value;
    }
};

bool near(double a, double b, double tolerance = 1e-3) { return std::fabs(a - b) <= tolerance; }

} // namespace

GIANT_TEST("animation: an FBX character imports as a glTF one does: its skeleton, clips, face shapes and maps") {
    Fixture f;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_fbx_editor";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "textures");
    { std::ofstream(dir / "Hero.FBX", std::ios::binary) << geometry::testing::skinned_strip_fbx(); }
    { std::ofstream(dir / "textures" / "skin colour.png", std::ios::binary) << "png"; }
    const std::string fbx = (dir / "Hero.FBX").generic_string();
    const auto imported = f.run("import_mesh", {{"path", fbx}});
    GIANT_CHECK(imported.ok);
    if (!imported.ok) {
        std::fprintf(stderr, "    %s\n", imported.error.c_str());
        return;
    }
    GIANT_CHECK(imported.value["triangles"].get<u32>() == 4 && imported.value["uvs"].get<bool>());
    // The colour map is the file in the FBX's folder; the normal map it names elsewhere is warned of.
    GIANT_CHECK(imported.value["material"]["maps"]["base_color"].get<std::string>() == (dir / "textures" / "skin colour.png").generic_string());
    const auto listed = f.run("list_animations", {{"path", fbx}});
    GIANT_CHECK(listed.ok && listed.value["skinned"].get<bool>() && listed.value["joints"].get<u32>() == 2);
    if (!listed.ok) return;
    const Json& clips = listed.value["clips"];
    GIANT_CHECK(clips.size() == 2 && clips[0]["name"] == "Wave" && clips[1]["name"] == "Grin");
    GIANT_CHECK(near(clips[0]["seconds"].get<double>(), 1.0) && near(clips[1]["seconds"].get<double>(), 1.0));
    GIANT_CHECK(listed.value["morph_targets"].size() == 1 && listed.value["morph_targets"][0]["name"] == "Smile");
    // An entity draws it, skinned.
    const auto made = f.run("create_entity", {{"mesh", fbx}});
    GIANT_CHECK(made.ok && made.value["shape"] == "mesh");
    const MeshLibrary::Mesh* mesh = f.meshes->find(fbx);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && mesh->skinned->find_clip("Grin") == 1);
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("animation: a character is seen from a hundred times its height, by its scale") {
    Fixture f;
    world::Entity e;
    GIANT_CHECK(character_seen_from(*f.meshes, e) == 0.0f); // a cube
    e.shape = world::Shape::mesh;
    e.mesh = MeshLibrary::normalize(f.arm);
    GIANT_CHECK(!character_seen_from(*f.meshes, e).has_value()); // not imported: cannot be told
    GIANT_CHECK(f.run("list_animations", {{"path", f.arm}}).ok);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr);
    if (mesh == nullptr || mesh->skinned == nullptr) return;
    e.mesh = mesh->path;
    const float height = 2.0f * mesh->skinned->rest_radius;
    GIANT_CHECK(height > 0.5f && height < 10.0f && near(*character_seen_from(*f.meshes, e) / (height * k_seen_heights), 1.0));
    e.transform.scale = {10.0f, -25.0f, 10.0f};
    GIANT_CHECK(near(*character_seen_from(*f.meshes, e) / (height * 25.0f * k_seen_heights), 1.0));
    e.transform.scale = {1.0e5f, 1.0e5f, 1.0e5f};
    GIANT_CHECK(*character_seen_from(*f.meshes, e) == world::k_max_seen_far);
    // Her size is as drawn, not as her vertices are kept: an armature scaled to a hundredth
    // (a file in centimetres) is a hundredth the size.
    {
        geometry::testing::SkinOptions o;
        o.small_root = true;
        const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_animation_tests" / "small_arm.glb";
        const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                    static_cast<std::streamsize>(bytes.size()));
        GIANT_CHECK(f.run("list_animations", {{"path", path.generic_string()}}).ok);
        const MeshLibrary::Mesh* small = f.meshes->find(path.generic_string());
        GIANT_CHECK(small != nullptr && small->skinned != nullptr);
        if (small != nullptr && small->skinned != nullptr) {
            GIANT_CHECK(near(small->skinned->clusters().mesh.bounds.radius / mesh->skinned->clusters().mesh.bounds.radius, 1.0));
            GIANT_CHECK(near(small->skinned->rest_radius / mesh->skinned->rest_radius, 0.01, 1e-4));
            e.mesh = small->path;
            e.transform.scale = {1.0f, 1.0f, 1.0f};
            GIANT_CHECK(near(*character_seen_from(*f.meshes, e) / (height * k_seen_heights), 0.01, 1e-4));
        }
    }
    // A file that is not skinned is not a character.
    const std::string plain = ball_file();
    GIANT_CHECK(f.run("list_animations", {{"path", plain}}).ok);
    const MeshLibrary::Mesh* ball = f.meshes->find(plain);
    GIANT_CHECK(ball != nullptr);
    if (ball != nullptr) {
        e.mesh = ball->path;
        GIANT_CHECK(*character_seen_from(*f.meshes, e) == 0.0f);
    }
}

GIANT_TEST("animation: a giant's skin spreads light as far across her as a person's does") {
    // By the size each is drawn at (render::Material::skin_sized): one look serves every size.
    Fixture f(true);
    if (f.renderer == nullptr) return;
    GIANT_CHECK(f.run("list_animations", {{"path", f.arm}}).ok);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr);
    if (mesh == nullptr) return;
    world::Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = mesh->path;
    world::SkinLook skin;
    skin.scatter = 0.01f;
    e.material.skin = skin;
    f.state.scene.add(e); // a person
    e.transform.position = {3.0, 0.0, 0.0};
    e.transform.scale = {1.05f, 1.05f, 1.05f};
    f.state.scene.add(e); // a tall one
    e.transform.position = {500.0, 0.0, 0.0};
    e.transform.scale = {64.0f, 64.0f, 64.0f};
    f.state.scene.add(e); // a giant
    world::Entity ball;
    ball.shape = world::Shape::sphere;
    ball.material.skin = skin;
    ball.transform.position = {0.0, 0.0, 900.0};
    ball.transform.scale = {16.0f, 16.0f, 16.0f};
    f.state.scene.add(ball); // a shape's skin is as given, whatever its size
    scene_frame(f.state.scene, *f.renderer, *f.meshes, f.frame);
    GIANT_CHECK(f.frame.skin_looks.size() == 1 && f.frame.skin_looks[0].scatter == 0.01f);
    usize sized = 0;
    usize plain = 0;
    for (usize i = 0; i < f.frame.materials.size(); ++i) {
        if (f.frame.users[i] == 0 || f.frame.materials[i].skin_look != 0) continue;
        (f.frame.materials[i].skin_sized ? sized : plain) += 1;
    }
    GIANT_CHECK(sized == 1 && plain == 1); // the three characters share one; the ball's is as given
}

GIANT_TEST("animation: a skinned file lists its clips and joints; others have none") {
    Fixture f;
    const auto listed = f.run("list_animations", {{"path", f.arm}});
    GIANT_CHECK(listed.ok);
    if (!listed.ok) {
        std::fprintf(stderr, "    %s\n", listed.error.c_str());
        return;
    }
    GIANT_CHECK(listed.value["skinned"].get<bool>() && listed.value["joints"].get<u32>() == 2);
    const Json& clips = listed.value["clips"];
    GIANT_CHECK(clips.size() == 3 && clips[0]["name"] == "bend" && clips[1]["name"] == "hop" &&
                clips[2]["name"] == "bend (2)");
    GIANT_CHECK(near(clips[0]["seconds"].get<double>(), 1.0) && near(clips[1]["seconds"].get<double>(), 0.5));
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && !mesh->skinned->clusters().mesh.empty() &&
                mesh->skinned->find_clip("hop") == 1 && mesh->skinned->find_clip("walk") == anim::k_no_clip);

    const std::string plain = ball_file();
    const auto none = f.run("list_animations", {{"path", plain}});
    GIANT_CHECK(none.ok && !none.value["skinned"].get<bool>() && none.value["clips"].empty());
    GIANT_CHECK(!f.run("list_animations", Json::object()).ok); // one of path or id
    const world::EntityId arm = f.add_arm();
    const auto by_id = f.run("list_animations", {{"id", arm}});
    GIANT_CHECK(by_id.ok && by_id.value["clips"].size() == 3);
}

GIANT_TEST("animation: set_animation saves the clip, undoes, and refuses what cannot play") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    const world::EntityId cube = f.run("create_entity").value["id"].get<world::EntityId>();
    const auto set = f.run("set_animation", {{"id", arm}, {"clip", "bend"}, {"speed", 0.5}, {"loop", false}});
    GIANT_CHECK(set.ok && set.value["animated"].get<bool>());
    GIANT_CHECK(f.state.scene.find(arm)->animation == (world::EntityAnimation{"bend", 0.5f, false, {}}));
    const auto entity = f.run("get_entity", {{"id", arm}});
    GIANT_CHECK(entity.ok && entity.value["animation"]["clip"] == "bend");
    // Saved with the scene.
    const std::string text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded).has_value() && loaded.find(arm)->animation.clip == "bend");

    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.state.scene.find(arm)->animation == world::EntityAnimation{});
    f.frame_step(0.0); // followed: nothing to play
    GIANT_CHECK(f.animation->find(arm) == nullptr && f.animation->animated() == 0);
    GIANT_CHECK(f.commands.redo());
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) != nullptr);

    const auto missing = f.run("set_animation", {{"id", arm}, {"clip", "walk"}});
    GIANT_CHECK(!missing.ok && missing.error.find("no clip named") != std::string::npos);
    GIANT_CHECK(!f.run("set_animation", {{"id", cube}, {"clip", "bend"}}).ok); // not a mesh
    GIANT_CHECK(!f.run("set_animation", {{"id", 999}, {"clip", "bend"}}).ok);
    GIANT_CHECK(!f.run("set_animation", {{"id", arm}, {"clip", "bend"}, {"speed", 1000}}).ok); // schema
    GIANT_CHECK(f.run("set_animation", {{"id", cube}, {"clip", ""}}).ok); // clearing is always fine
}

GIANT_TEST("animation: time moves the pose, pausing holds it, step moves it by hand") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "hop"}, {"loop", false}}).ok);
    Json a = f.get(arm);
    GIANT_CHECK(a["animated"].get<bool>() && a["main"]["clip"] == "hop" && near(a["main"]["time"].get<double>(), 0.0));
    const double rest_x = a["bounds"]["center"][0].get<double>();
    f.frame_step(0.25);
    a = f.get(arm);
    GIANT_CHECK(near(a["main"]["time"].get<double>(), 0.25) && near(a["bounds"]["center"][0].get<double>(), rest_x));
    f.frame_step(0.5); // once: held at the end, the shoulder stepped 1 m along x
    a = f.get(arm);
    GIANT_CHECK(near(a["main"]["time"].get<double>(), 0.5));
    GIANT_CHECK(near(a["bounds"]["center"][0].get<double>(), rest_x + 1.0));
    const u64 poses = a["poses"].get<u64>();
    f.frame_step(0.5); // held: nothing new to pose
    GIANT_CHECK(f.get(arm)["poses"].get<u64>() == poses);

    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}, {"loop", true}}).ok); // another: from its start
    GIANT_CHECK(f.run("step_animation", {{"paused", true}}).ok);
    f.frame_step(0.25);
    a = f.get(arm);
    GIANT_CHECK(near(a["main"]["time"].get<double>(), 0.0)); // paused
    const auto stepped = f.run("step_animation", {{"seconds", 0.25}});
    GIANT_CHECK(stepped.ok && stepped.value["paused"].get<bool>() && stepped.value["animated"].get<u32>() == 1);
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.25));
    GIANT_CHECK(f.run("step_animation", {{"paused", false}}).ok);
    f.frame_step(1.0); // looping: wraps
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.25));
}

GIANT_TEST("animation: commands play and blend in the view until the saved animation changes") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    // Nothing saved: a command makes it animate anyway.
    auto played = f.run("play_animation", {{"id", arm}, {"clip", "hop"}, {"blend_seconds", 0}, {"start", 0.25}});
    GIANT_CHECK(played.ok && played.value["by_command"].get<bool>() && played.value["main"]["clip"] == "hop" &&
                near(played.value["main"]["time"].get<double>(), 0.25));
    GIANT_CHECK(f.state.scene.find(arm)->animation == world::EntityAnimation{}); // not saved
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) != nullptr); // kept though nothing is saved
    // A fade from it to bend.
    played = f.run("play_animation", {{"id", arm}, {"clip", "bend"}, {"blend_seconds", 0.5}});
    GIANT_CHECK(played.ok && played.value["fading"].get<bool>() && played.value["other"]["clip"] == "hop");
    f.frame_step(0.6);
    Json a = f.get(arm);
    GIANT_CHECK(!a["fading"].get<bool>() && a["other_weight"].get<double>() == 0.0);
    // Held blended, in step.
    const auto blended = f.run("blend_animations", {{"id", arm}, {"a", "bend"}, {"b", "hop"}, {"weight", 0.25}});
    GIANT_CHECK(blended.ok && blended.value["blending"].get<bool>() && blended.value["synced"].get<bool>() &&
                near(blended.value["other_weight"].get<double>(), 0.25));
    GIANT_CHECK(!f.run("blend_animations", {{"id", arm}, {"a", "bend"}, {"b", "nope"}, {"weight", 0.5}}).ok);
    GIANT_CHECK(!f.run("play_animation", {{"id", arm}, {"clip", "nope"}}).ok);

    // Its own animation saved: that plays now.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend (2)"}}).ok);
    a = f.get(arm);
    GIANT_CHECK(!a["by_command"].get<bool>() && a["main"]["clip"] == "bend (2)" && !a["blending"].get<bool>());
    // Cleared: it stands at rest, no longer animated.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}}).ok);
    GIANT_CHECK(f.animation->find(arm) == nullptr);
    a = f.get(arm);
    GIANT_CHECK(!a["animated"].get<bool>() && a["why"].get<std::string>().find("rest pose") != std::string::npos);

    // A command's play goes with the scene.
    GIANT_CHECK(f.run("play_animation", {{"id", arm}, {"clip", "hop"}}).ok);
    world::Scene other = f.state.scene; // the same entities, a new scene
    f.state.scene = std::move(other);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) == nullptr);
}

GIANT_TEST("animation: at most 64 animate (as set); the rest stand frozen until a place frees") {
    Fixture f;
    f.animation->max_animated = 64;
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 66; ++i) ids.push_back(f.add_arm(3.0 * i));
    for (const world::EntityId id : ids) {
        world::Entity* e = f.state.scene.modify(id);
        e->animation.clip = "bend"; // as a loaded scene has them
    }
    f.animation->copies_per_frame = 16;
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->animated() == 16 && f.animation->waiting() == 48 && f.animation->frozen() == 2);
    for (int i = 0; i < 4; ++i) f.frame_step(0.0);
    GIANT_CHECK(f.animation->animated() == 64 && f.animation->waiting() == 0 && f.animation->frozen() == 2);
    GIANT_CHECK(f.animation->find(ids[63]) != nullptr && f.animation->find(ids[64]) == nullptr); // lowest ids first
    const Json frozen = f.get(ids[65]);
    GIANT_CHECK(!frozen["animated"].get<bool>() && frozen["why"].get<std::string>().find("64") != std::string::npos);
    GIANT_CHECK(!f.run("play_animation", {{"id", ids[65]}, {"clip", "hop"}}).ok); // no place
    // One hidden: its place goes to the lowest waiting.
    GIANT_CHECK(f.run("set_entity", {{"id", ids[3]}, {"visible", false}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(ids[3]) == nullptr && f.animation->find(ids[64]) != nullptr &&
                f.animation->frozen() == 1);
    // Removed: likewise.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {ids[0]}}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(ids[0]) == nullptr && f.animation->find(ids[65]) != nullptr &&
                f.animation->frozen() == 0 && f.animation->animated() == 64);
    const auto summary = f.run("get_animation");
    GIANT_CHECK(summary.ok && summary.value["animated"].get<u32>() == 64 && summary.value["max_animated"] == 64);
}

GIANT_TEST("animation: an animated entity draws its own posed copy; frozen ones the file's rest pose") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    const world::EntityId arm = f.add_arm();
    const world::EntityId still = f.add_arm(5.0);
    f.frame_step(0.0);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->id != render::k_no_mesh);
    const auto mesh_of = [&](world::EntityId id) {
        const world::Entity* e = f.state.scene.find(id);
        for (const render::Instance& i : f.frame.instances) {
            if (i.mesh != render::k_no_mesh && i.position.x == e->transform.position.x) return i.mesh;
        }
        return render::k_no_mesh;
    };
    GIANT_CHECK(mesh_of(arm) == mesh->id && mesh_of(still) == mesh->id);

    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    const AnimationState::Animated* a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && a->copy != render::k_no_mesh && f.renderer->skinned(a->copy));
    for (int i = 0; i < 8 && !f.get(arm)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.get(arm)["drawn"].get<bool>());
    f.frame_step(1.0 / 60.0); // the cell drawn again with it
    a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && mesh_of(arm) == a->copy && mesh_of(still) == mesh->id);
    // Its geometry went up with the import (the file's source, never drawn): the copy shares it,
    // so the first one animated sends none in its frame.
    GIANT_CHECK(mesh->skin_sources.size() == 1 && f.renderer->skinned(mesh->skin_sources[0]) &&
                mesh->skin_sources[0] != a->copy);
    GIANT_CHECK(f.renderer->mesh(a->copy) == f.renderer->mesh(mesh->skin_sources[0]));
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 2); // the source and the copy

    // Stopped: back to the file's mesh, the copy gone from the renderer.
    const render::MeshId copy = a->copy;
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(mesh_of(arm) == mesh->id && !f.renderer->skinned(copy) && f.renderer->mesh(copy) == nullptr);
    GIANT_CHECK(f.renderer->skinned(mesh->skin_sources[0])); // the source stays for the next

    // Reimported: copied again from the new file.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    const std::shared_ptr<const MeshLibrary::Skinned> before = f.animation->find(arm)->skinned;
    const geometry::ClusterMesh* old_geometry = f.renderer->mesh(mesh->skin_sources[0]);
    GIANT_CHECK(f.meshes->reload(f.arm).mesh != nullptr);
    for (int i = 0; i < 4; ++i) f.frame_step(1.0 / 60.0);
    a = f.animation->find(arm);
    // (The old file's source went with it; the new one's is what the new copy shares.)
    GIANT_CHECK(a != nullptr && a->skinned != before && a->skinned == f.meshes->find(f.arm)->skinned &&
                f.renderer->skinned(a->copy) && f.renderer->last_stats().skinned_meshes == 2);
    const MeshLibrary::Mesh* again = f.meshes->find(f.arm);
    GIANT_CHECK(again->skin_sources.size() == 1 && f.renderer->mesh(a->copy) == f.renderer->mesh(again->skin_sources[0]) &&
                f.renderer->mesh(a->copy) != old_geometry);
}

GIANT_TEST("animation: set_animation always takes over from a command; once backwards starts at the end") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    GIANT_CHECK(f.run("play_animation", {{"id", arm}, {"clip", "hop"}}).ok);
    // The same value again: the saved clip plays, not the command's.
    const auto again = f.run("set_animation", {{"id", arm}, {"clip", "bend"}});
    GIANT_CHECK(again.ok && !again.value["by_command"].get<bool>() && again.value["main"]["clip"] == "bend");

    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "hop"}, {"speed", -1}, {"loop", false}}).ok);
    Json a = f.get(arm);
    GIANT_CHECK(a["main"]["clip"] == "hop" && near(a["main"]["time"].get<double>(), 0.5)); // from its end
    f.frame_step(0.1);
    f.frame_step(0.2);
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.2));
    f.frame_step(1.0);
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.0)); // held at its start
    const auto played = f.run("play_animation", {{"id", arm}, {"clip", "bend"}, {"speed", -2}, {"loop", false}});
    GIANT_CHECK(played.ok && near(played.value["main"]["time"].get<double>(), 1.0));

    // Clearing a field on what cannot animate leaves no animation at all.
    const world::EntityId cube = f.run("create_entity").value["id"].get<world::EntityId>();
    GIANT_CHECK(f.run("set_animation", {{"id", cube}, {"clip", ""}, {"speed", 3}}).ok);
    GIANT_CHECK(f.state.scene.find(cube)->animation == world::EntityAnimation{});
}

GIANT_TEST("animation: a clip started by a long frame starts at its start; a new scene is seen at once") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    f.state.scene.modify(arm)->animation.clip = "bend"; // as loaded, not by command
    f.frame_step(0.75); // a slow first frame
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.0));
    f.frame_step(0.25);
    GIANT_CHECK(near(f.get(arm)["main"]["time"].get<double>(), 0.25));
    // Another scene put in place (load_scene): asked before any frame, the answer is the new scene's.
    world::Scene other;
    world::Entity plain;
    plain.shape = world::Shape::mesh;
    plain.mesh = ball_file();
    GIANT_CHECK(f.meshes->load(plain.mesh).mesh != nullptr);
    other.add(plain);
    f.state.scene = std::move(other);
    const Json a = f.get(arm);
    GIANT_CHECK(!a["animated"].get<bool>() && a["why"].get<std::string>().find("not skinned") != std::string::npos);
    GIANT_CHECK(f.run("get_animation").value["animated"].get<u32>() == 0);
}

GIANT_TEST("animation: copies on the renderer: frozen ones draw the rest pose, edits never draw a stale copy") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 65; ++i) ids.push_back(f.add_arm(3.0 * i));
    for (const world::EntityId id : ids) f.state.scene.modify(id)->animation.clip = "bend";
    f.animation->copies_per_frame = 64;
    f.animation->max_animated = 64;
    const auto mesh_of = [&](world::EntityId id) {
        const world::Entity* e = f.state.scene.find(id);
        for (const render::Instance& i : f.frame.instances) {
            if (i.mesh != render::k_no_mesh && i.position.x == e->transform.position.x) return i.mesh;
        }
        return render::k_no_mesh;
    };
    for (int i = 0; i < 8; ++i) f.frame_step(1.0 / 60.0);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(f.animation->animated() == 64 && f.animation->frozen() == 1 && f.animation->copies().size() == 64);
    GIANT_CHECK(mesh_of(ids[64]) == mesh->id); // frozen: the file's rest pose
    GIANT_CHECK(mesh_of(ids[10]) == f.animation->find(ids[10])->copy);
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 65); // (and the file's source)

    // Held: a pose that does not change is not sent again (its shadows stay).
    GIANT_CHECK(f.run("set_animation", {{"id", ids[0]}, {"clip", "bend"}, {"loop", false}}).ok);
    for (int i = 0; i < 70; ++i) f.frame_step(1.0 / 60.0); // past its one second
    const u64 held = f.animation->find(ids[0])->poses;
    for (int i = 0; i < 4; ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.animation->find(ids[0])->poses == held);

    // Another file: the very next frame draws it, never the old copy.
    const std::string plain = ball_file();
    GIANT_CHECK(f.meshes->load(plain).mesh != nullptr);
    f.frame_step(0.0); // (the import rebuilds everything)
    GIANT_CHECK(f.run("set_entity", {{"id", ids[1]}, {"mesh", plain}}).ok);
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(mesh_of(ids[1]) == f.meshes->find(plain)->id && f.animation->find(ids[1]) == nullptr);

    // Imported again: drawn with a new copy once it is loaded.
    GIANT_CHECK(f.meshes->reload(f.arm).mesh != nullptr);
    for (int i = 0; i < 8; ++i) f.frame_step(1.0 / 60.0);
    const AnimationState::Animated* a = f.animation->find(ids[10]);
    GIANT_CHECK(a != nullptr && a->drawn && a->skinned == f.meshes->find(f.arm)->skinned &&
                mesh_of(ids[10]) == a->copy && f.renderer->skinned(a->copy));
}

GIANT_TEST("character light: capsules of characters near the camera, where they are drawn, in their colour") {
    Fixture f;
    const world::EntityId arm = f.add_arm(3.0);
    const world::EntityId decor = f.add_arm(-3.0); // no body (as walkers): still shades the light
    const world::EntityId far_arm = f.add_arm(3000.0);
    const world::EntityId hidden = f.add_arm(6.0);
    const world::EntityId gone = f.add_arm(9.0);
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"base_color", {1, 0, 0}}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", decor}, {"body", "none"}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", hidden}, {"visible", false}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {gone}}}).ok);
    GIANT_CHECK(f.run("play_animation", {{"id", arm}, {"clip", "bend"}, {"blend_seconds", 0}, {"loop", false}}).ok);
    GIANT_CHECK(f.run("step_animation", {{"seconds", 1.0}}).ok);
    f.frame_step(0.0);
    std::vector<render::Occluder> out(5); // (cleared first)
    const DVec3 camera{0.0, 1.0, 0.0};
    character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, nullptr, nullptr, camera, out);
    // The two near arms' two bones each; not the far, hidden or deleted ones.
    GIANT_CHECK(out.size() == 4);
    usize red = 0;
    for (const render::Occluder& o : out) {
        GIANT_CHECK(o.radius > 0.05f && (near(o.a.x, 3.0, 1.5) || near(o.a.x, -3.0, 0.5)));
        if (o.albedo.x == 1.0f && o.albedo.y == 0.0f) {
            ++red;
            GIANT_CHECK(near(o.a.x, 3.0, 1.5));
        } else {
            GIANT_CHECK(o.albedo.x == 0.8f && near(o.a.x, -3.0, 0.5));
        }
    }
    GIANT_CHECK(red == 2);
    // The bent arm's elbow capsule as posed: swung over toward x = 2 (as its hit shape).
    float lowest_x = 10.0f;
    for (const render::Occluder& o : out) {
        if (near(o.a.x, 3.0, 1.5)) lowest_x = std::min({lowest_x, static_cast<float>(o.a.x), static_cast<float>(o.b.x)});
    }
    GIANT_CHECK(lowest_x < 2.5f);
    // Drawn elsewhere (walking): placed there.
    std::unordered_map<world::EntityId, world::Transform> walking;
    walking[decor] = f.state.scene.find(decor)->transform;
    walking[decor].position = {-3.0, 0.0, -20.0};
    character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, &walking, nullptr, camera, out);
    usize moved = 0;
    for (const render::Occluder& o : out) moved += near(o.a.z, -20.0, 0.5) ? 1u : 0u;
    GIANT_CHECK(out.size() == 4 && moved == 2);
    // Moved by physics (or swinging): there; physics first, as drawn.
    std::unordered_map<world::EntityId, world::Transform> moving;
    moving[decor] = walking[decor];
    moving[decor].position = {-3.0, 0.0, -30.0};
    std::unordered_map<world::EntityId, world::Transform> swinging;
    swinging[arm] = f.state.scene.find(arm)->transform;
    swinging[arm].position = {3.0, 0.0, -40.0};
    character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, &moving, &walking, &swinging, camera, out);
    usize by_physics = 0;
    usize swung = 0;
    for (const render::Occluder& o : out) {
        by_physics += near(o.a.z, -30.0, 0.5) ? 1u : 0u;
        swung += near(o.a.z, -40.0, 1.5) ? 1u : 0u;
    }
    GIANT_CHECK(out.size() == 4 && by_physics == 2 && swung == 2);
    // By the far one: its two only; nobody near: none.
    character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, nullptr, nullptr, DVec3{3000.0, 1.0, 0.0}, out);
    GIANT_CHECK(out.size() == 2 && near(out[0].a.x, 3000.0, 0.5));
    character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, nullptr, nullptr, DVec3{1500.0, 1.0, 0.0}, out);
    GIANT_CHECK(out.empty());
    GIANT_CHECK(f.state.scene.find(far_arm) != nullptr);
    // The render setting and the frame's count over MCP.
    GIANT_CHECK(f.state.render_settings.gi_characters);
    GIANT_CHECK(f.run("set_render_settings", {{"gi_characters", false}}).value["gi_characters"] == false &&
                !f.state.render_settings.gi_characters);
    GIANT_CHECK(f.run("set_render_settings", {{"gi_characters", true}}).ok && f.state.render_settings.gi_characters);
    GIANT_CHECK(f.run("set_render_settings", {{"character_occlusion", false}}).ok);
    GIANT_CHECK(!f.state.render_settings.character_occlusion);
    const auto settings = f.run("get_render_settings");
    GIANT_CHECK(settings.ok && settings.value["character_occlusion"] == false &&
                settings.value["last_frame"].contains("occluders"));
    // Blurry reflections, the same way.
    GIANT_CHECK(settings.ok && settings.value["glossy_reflections"] == true &&
                settings.value["last_frame"]["reflections"].contains("glossy"));
    GIANT_CHECK(f.run("set_render_settings", {{"glossy_reflections", false}}).value["glossy_reflections"] == false &&
                !f.state.render_settings.glossy_reflections);
    GIANT_CHECK(f.run("set_render_settings", {{"glossy_reflections", true}}).ok && f.state.render_settings.glossy_reflections);
    // Glass's sharp reflections, the same way.
    GIANT_CHECK(settings.ok && settings.value["glass_reflections"] == true);
    GIANT_CHECK(f.run("set_render_settings", {{"glass_reflections", false}}).value["glass_reflections"] == false &&
                !f.state.render_settings.glass_reflections);
    GIANT_CHECK(f.run("set_render_settings", {{"glass_reflections", true}}).ok && f.state.render_settings.glass_reflections);
    GIANT_CHECK(settings.value["glass_back_walls"] == true && settings.value["last_frame"]["reflections"].contains("glass_back_walls"));
    GIANT_CHECK(f.run("set_render_settings", {{"glass_back_walls", false}}).value["glass_back_walls"] == false &&
                !f.state.render_settings.glass_back_walls);
    GIANT_CHECK(f.run("set_render_settings", {{"glass_back_walls", true}}).ok && f.state.render_settings.glass_back_walls);
    // Skin's spread, the same way.
    GIANT_CHECK(settings.ok && settings.value["subsurface_scattering"] == true &&
                settings.value["last_frame"].contains("subsurface_scattering"));
    GIANT_CHECK(f.run("set_render_settings", {{"subsurface_scattering", false}}).ok);
    GIANT_CHECK(!f.state.render_settings.subsurface_scattering);
    // Skin relief, the same way.
    GIANT_CHECK(settings.value["skin_relief"] == true && settings.value["last_frame"]["skin_relief"].contains("triangles") &&
                settings.value["last_frame"]["skin_relief"].contains("step"));
    GIANT_CHECK(f.run("set_render_settings", {{"skin_relief", false}}).value["skin_relief"] == false &&
                !f.state.render_settings.skin_relief);
}

GIANT_TEST("hit zones: a skinned arm's bones have capsules, named by zone, posed as drawn; bullets report them") {
    Fixture f;
    HitTargets hits;
    PhysicsState physics;
    physics.set_hit_targets(&hits);
    f.state.hits = &hits;
    f.state.physics = &physics;
    register_physics_commands(f.commands, f.state);
    const world::EntityId arm = f.add_arm(3.0);
    // Standing in the rest pose: the shoulder's capsule up from the origin, the elbow's above.
    ai::CommandResult r = f.run("get_hit_zones", {{"id", arm}});
    GIANT_CHECK(r.ok && r.value["default"] == true && r.value["capsules"].size() == 2);
    if (r.ok && r.value["capsules"].size() == 2) {
        const Json& c = r.value["capsules"];
        GIANT_CHECK(c[0]["bone"] == "shoulder" && c[0]["zone"] == "torso");
        GIANT_CHECK(c[1]["bone"] == "elbow" && c[1]["zone"] == "arm");
        GIANT_CHECK(near(c[0]["a"][0].get<double>(), 3.0, 0.01) && near(c[0]["radius"].get<double>(), 0.1, 0.01));
    }
    // A shot across the forearm (1.8 m up) meets the elbow's capsule: flesh, zone arm.
    r = f.run("fire", {{"origin", {0, 1.8, 0}}, {"direction", {1, 0, 0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && !r.value["hits"].empty());
    if (r.ok && !r.value["hits"].empty()) {
        const Json& h = r.value["hits"][0];
        GIANT_CHECK(h["entity"] == arm && h["character"] == true && h["zone"] == "arm" && h["bone"] == "elbow" &&
                    h["surface"] == "flesh" && h["outcome"] == "passed");
    }
    // Zones named otherwise for this file; reset back.
    r = f.run("set_hit_zones", {{"mesh", f.arm}, {"zones", {{{"zone", "limb"}, {"match", {"ELBOW", "shoulder"}}}}}});
    GIANT_CHECK(r.ok && r.value["zones"].size() == 1);
    r = f.run("fire", {{"origin", {0, 1.8, 0}}, {"direction", {1, 0, 0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && !r.value["hits"].empty() && r.value["hits"][0]["zone"] == "limb");
    GIANT_CHECK(f.run("set_hit_zones", {{"mesh", f.arm}, {"reset", true}}).ok);
    // The hits kept keep the names they had when they happened.
    r = f.run("get_ballistics", {{"hits", 1}});
    GIANT_CHECK(r.ok && r.value["recent_hits"].size() == 1 && r.value["recent_hits"][0]["zone"] == "limb");
    GIANT_CHECK(!f.run("set_hit_zones", {{"mesh", f.arm}}).ok);
    // Bent: the elbow's capsule swings over toward x = 2 (the top at -1 from the elbow, 1 m up).
    GIANT_CHECK(f.run("play_animation", {{"id", arm}, {"clip", "bend"}, {"blend_seconds", 0}, {"loop", false}}).ok);
    GIANT_CHECK(f.run("step_animation", {{"seconds", 1.0}}).ok);
    r = f.run("get_hit_zones", {{"id", arm}});
    GIANT_CHECK(r.ok && r.value["capsules"].size() == 2);
    if (r.ok && r.value["capsules"].size() == 2) {
        const Json& elbow = r.value["capsules"][1];
        GIANT_CHECK(elbow["a"][0].get<double>() < 2.5 && elbow["b"][0].get<double>() < 2.5);
        GIANT_CHECK(elbow["a"][1].get<double>() < 1.4 && elbow["b"][1].get<double>() < 1.4);
    }
    r = f.run("fire", {{"origin", {3, 5, 0}}, {"direction", {0, -1, 0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && !r.value["hits"].empty() && r.value["hits"][0]["bone"] == "shoulder");
    // Grown (GrowthState): met at the size it is drawn, about its origin; back at the scene's when let go.
    {
        GrowthState growth;
        f.state.growth = &growth;
        GIANT_CHECK(growth.grow(f.state.scene, arm, 10.0f, 0.0).empty());
        r = f.run("get_hit_zones", {{"id", arm}});
        GIANT_CHECK(r.ok && r.value["capsules"].size() == 2);
        if (r.ok && r.value["capsules"].size() == 2) {
            const Json& c = r.value["capsules"];
            GIANT_CHECK(near(c[0]["radius"].get<double>(), 1.0, 0.01) && near(c[0]["a"][0].get<double>(), 3.0, 0.01));
            double top = 0.0;
            for (const Json& capsule : c) top = std::max({top, capsule["a"][1].get<double>(), capsule["b"][1].get<double>()});
            GIANT_CHECK(top > 9.0);
        }
        r = f.run("fire", {{"origin", {-20, 6.0, 0}}, {"direction", {1, 0, 0}}, {"resolve", true}});
        GIANT_CHECK(r.ok && !r.value["hits"].empty() && r.value["hits"][0]["entity"] == arm);
        // And the capsules that shade the world round it, where GrowthState draws it.
        growth.place(f.state.scene, {}, nullptr);
        std::vector<render::Occluder> shade;
        character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, nullptr, nullptr, DVec3{3.0, 1.0, 5.0},
                            shade, nullptr, &growth.poses());
        float widest = 0.0f;
        for (const render::Occluder& o : shade) widest = std::max(widest, o.radius);
        std::vector<render::Occluder> plain;
        character_occluders(f.state.scene, *f.meshes, *f.animation, nullptr, nullptr, nullptr, nullptr, DVec3{3.0, 1.0, 5.0}, plain);
        float own = 0.0f;
        for (const render::Occluder& o : plain) own = std::max(own, o.radius);
        GIANT_CHECK(shade.size() == plain.size() && own > 0.0f && near(widest, 10.0 * static_cast<double>(own), 0.01));
        growth.clear();
        r = f.run("get_hit_zones", {{"id", arm}});
        GIANT_CHECK(r.ok && near(r.value["capsules"][0]["radius"].get<double>(), 0.1, 0.01));
        f.state.growth = nullptr;
    }
    // Decor (no body): not hit.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"body", "none"}}).ok);
    GIANT_CHECK(!f.run("get_hit_zones", {{"id", arm}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"body", "fixed"}}).ok);
    GIANT_CHECK(f.run("get_hit_zones", {{"id", arm}}).ok);
    // Hidden: no hit shapes.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"visible", false}}).ok);
    GIANT_CHECK(!f.run("get_hit_zones", {{"id", arm}}).ok);
    r = f.run("fire", {{"origin", {0, 1.0, 0}}, {"direction", {1, 0, 0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["hits"].empty());
}

GIANT_TEST("animation: copies of one file share its geometry, whichever uploaded it goes first") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 3; ++i) ids.push_back(f.add_arm(3.0 * i));
    for (const world::EntityId id : ids) GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    const auto copy_of = [&](world::EntityId id) {
        const AnimationState::Animated* a = f.animation->find(id);
        return a != nullptr ? a->copy : render::k_no_mesh;
    };
    const render::MeshId first = copy_of(ids[0]);
    GIANT_CHECK(first != render::k_no_mesh && copy_of(ids[1]) != first && copy_of(ids[2]) != first);
    // One CPU copy of the clusters for all three.
    GIANT_CHECK(f.renderer->mesh(first) == f.renderer->mesh(copy_of(ids[1])) &&
                f.renderer->mesh(first) == f.renderer->mesh(copy_of(ids[2])));
    // The one that uploaded stops; a new one still shares (copied from those left).
    GIANT_CHECK(f.run("set_animation", {{"id", ids[0]}, {"clip", ""}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(!f.renderer->skinned(first));
    const world::EntityId late = f.add_arm(20.0);
    GIANT_CHECK(f.run("set_animation", {{"id", late}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(copy_of(late) != render::k_no_mesh &&
                f.renderer->mesh(copy_of(late)) == f.renderer->mesh(copy_of(ids[1])));
    for (int i = 0; i < 8 && !f.get(late)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.get(late)["drawn"].get<bool>());
    // All stopped: only the file's source is left; then one again, a copy of it.
    for (const world::EntityId id : {ids[1], ids[2], late}) {
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", ""}}).ok);
    }
    f.frame_step(0.0);
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 1);
    GIANT_CHECK(f.run("set_animation", {{"id", ids[1]}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.renderer->skinned(copy_of(ids[1])));

    // A file whose source the renderer refused (none kept): the first one animated uploads its
    // geometry itself, the next shares that, and the last to stop takes it away.
    for (const world::EntityId id : {ids[1], ids[2], late}) {
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", ""}}).ok);
    }
    f.frame_step(0.0);
    MeshLibrary::Mesh* refused = const_cast<MeshLibrary::Mesh*>(f.meshes->find(f.arm));
    for (const render::MeshId source : refused->skin_sources) f.renderer->remove_mesh(source);
    refused->skin_sources.clear();
    f.frame_step(0.0);
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 0);
    GIANT_CHECK(f.run("set_animation", {{"id", ids[1]}, {"clip", "bend"}}).ok);
    GIANT_CHECK(f.run("set_animation", {{"id", ids[2]}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.renderer->skinned(copy_of(ids[1])) && f.renderer->skinned(copy_of(ids[2])) &&
                f.renderer->mesh(copy_of(ids[1])) == f.renderer->mesh(copy_of(ids[2])));
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 2);
    for (const world::EntityId id : {ids[1], ids[2]}) GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", ""}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 0);
}

GIANT_TEST("animation: LOD poses near characters every frame, far ones a few times a second, within a budget") {
    // By size on screen: every frame big, slower as it shrinks.
    GIANT_CHECK(AnimationState::pose_interval(500.0f) == 0.0 && AnimationState::pose_interval(100.0f) == 0.0);
    double last = 0.0;
    for (float px = 99.0f; px > 0.1f; px *= 0.8f) {
        const double i = AnimationState::pose_interval(px);
        GIANT_CHECK(i >= last && i <= 0.25);
        last = i;
    }
    GIANT_CHECK(AnimationState::pose_interval(1.0f) == 0.25);

    Fixture f;
    render::View view;
    view.position = {0.0, 1.0, 4.0};
    view.vertical_fov_degrees = 60.0f;
    // How big an arm is 400 m off, to place the rest by the size wanted.
    const world::EntityId probe = f.add_arm(400.0);
    GIANT_CHECK(f.run("set_animation", {{"id", probe}, {"clip", "bend"}}).ok);
    f.animation->set_view(view, 1080);
    f.frame_step(1.0 / 60.0);
    f.animation->set_view(view, 1080);
    f.frame_step(1.0 / 60.0);
    const float probe_pixels = f.animation->find(probe)->pixels;
    GIANT_CHECK(probe_pixels > 0.0f && probe_pixels < 100.0f);
    const auto at_pixels = [&](float px) { return 400.0 * static_cast<double>(probe_pixels / px); };
    // One arm by the camera; ten in each slower tier (1/15 s, 1/8 s, 1/4 s).
    std::vector<world::EntityId> ids;
    ids.push_back(f.add_arm(0.0));
    const double tiers[3] = {1.0 / 15.0, 1.0 / 8.0, 1.0 / 4.0};
    const float tier_pixels[3] = {25.0f, 9.0f, 2.0f};
    for (usize t = 0; t < 3; ++t) {
        for (usize i = 0; i < 10; ++i) ids.push_back(f.add_arm(at_pixels(tier_pixels[t]) + 0.01 * static_cast<double>(i)));
    }
    for (const world::EntityId id : ids) GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
    const auto frame = [&] {
        f.animation->set_view(view, 1080); // as main, each frame
        f.frame_step(1.0 / 60.0);
        // As main does after the update (before the cells): follows the
        // latest edits, posing only what is asked for now.
        f.animation->follow_now(f.state.scene, *f.meshes, world::SceneChanges{});
    };
    frame();
    frame();
    for (usize t = 0; t < 3; ++t) {
        for (usize i = 0; i < 10; ++i) GIANT_CHECK(f.get(ids[1 + 10 * t + i])["pose_interval"].get<double>() == tiers[t]);
    }
    std::vector<u64> before;
    for (const world::EntityId id : ids) before.push_back(f.animation->find(id)->poses);
    // A second: each posed about as often as its tier says, and no tier's
    // crowd posed all on the same frames (spread by id).
    u32 most[3] = {0, 0, 0};
    for (int frame_n = 0; frame_n < 60; ++frame_n) {
        std::vector<u64> was;
        for (const world::EntityId id : ids) was.push_back(f.animation->find(id)->poses);
        frame();
        for (usize t = 0; t < 3; ++t) {
            u32 n = 0;
            for (usize i = 0; i < 10; ++i) n += f.animation->find(ids[1 + 10 * t + i])->poses != was[1 + 10 * t + i];
            most[t] = std::max(most[t], n);
        }
    }
    const Json near_one = f.get(ids[0]);
    GIANT_CHECK(near_one["pose_interval"].get<double>() == 0.0 && near_one["pixels"].get<float>() >= 100.0f);
    GIANT_CHECK(f.animation->find(ids[0])->poses - before[0] >= 55); // every frame (bar a held key)
    for (usize t = 0; t < 3; ++t) {
        const double per_second = 1.0 / tiers[t];
        for (usize i = 0; i < 10; ++i) {
            const usize k = 1 + 10 * t + i;
            const double n = static_cast<double>(f.animation->find(ids[k])->poses - before[k]);
            GIANT_CHECK(n >= per_second * 0.7 - 1.0 && n <= per_second * 1.1 + 1.0);
        }
        GIANT_CHECK(most[t] <= 5); // 10 at once would be lock-step
    }
    // A crowd leaving the every-frame tier together (the camera walks away
    // from it) keeps its poses spread too.
    {
        render::View by_them = view;
        by_them.position = {at_pixels(2.0f), 1.0, 4.0};
        f.animation->set_view(by_them, 1080);
        f.frame_step(1.0 / 60.0);
        f.animation->follow_now(f.state.scene, *f.meshes, world::SceneChanges{});
        frame(); // back: far again
        frame();
        GIANT_CHECK(f.get(ids[21])["pose_interval"].get<double>() == tiers[2]);
        u32 most_far = 0;
        for (int frame_n = 0; frame_n < 30; ++frame_n) {
            std::vector<u64> was;
            for (usize i = 0; i < 10; ++i) was.push_back(f.animation->find(ids[21 + i])->poses);
            frame();
            u32 n = 0;
            for (usize i = 0; i < 10; ++i) n += f.animation->find(ids[21 + i])->poses != was[i];
            most_far = std::max(most_far, n);
        }
        GIANT_CHECK(most_far <= 5);
    }
    // The frame's stats are the frame's, not follow_now's (which posed nothing).
    GIANT_CHECK(f.animation->posed_last() >= 1);
    const auto stats = f.run("get_animation");
    GIANT_CHECK(stats.ok && stats.value["posed_last_frame"].get<u32>() == f.animation->posed_last());

    // A budget of 4 a frame, with more near ones than that: the near ones
    // still every frame; the far ones wait their turn (overdue), but a share
    // of the budget is always theirs, so all get posed over time.
    for (int i = 0; i < 5; ++i) {
        const world::EntityId id = f.add_arm(0.2 * (i + 1));
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "bend"}}).ok);
    }
    f.animation->poses_per_frame = 4;
    frame();
    for (usize k = 0; k < ids.size(); ++k) before[k] = f.animation->find(ids[k])->poses;
    u32 overdue = 0;
    for (int i = 0; i < 240; ++i) {
        frame();
        GIANT_CHECK(f.animation->posed_last() == 7); // 6 near + the 1 always theirs
        overdue = std::max(overdue, f.animation->overdue());
    }
    GIANT_CHECK(overdue > 0);
    GIANT_CHECK(f.animation->find(ids[0])->poses - before[0] >= 220);
    for (usize k = 1; k < ids.size(); ++k) GIANT_CHECK(f.animation->find(ids[k])->poses > before[k]);
    const auto summary = f.run("get_animation");
    GIANT_CHECK(summary.ok && summary.value["max_animated"].get<u32>() == AnimationState::k_max_animated &&
                summary.value["poses_per_frame"].get<u32>() == 4 && summary.value["overdue"].get<u32>() > 0);
    // A command's pose goes at once, whatever the LOD.
    const u64 far_poses = f.animation->find(ids[25])->poses;
    GIANT_CHECK(f.run("play_animation", {{"id", ids[25]}, {"clip", "hop"}, {"blend_seconds", 0.0}}).ok);
    GIANT_CHECK(f.animation->find(ids[25])->poses == far_poses + 1 && !f.animation->find(ids[25])->dirty);

    // Time standing still (paused): what moved since its last pose catches
    // up within the budget, then nothing more is posed.
    f.animation->poses_per_frame = 256;
    f.animation->set_paused(true);
    frame();
    for (int i = 0; i < 3; ++i) frame();
    for (const world::EntityId id : ids) GIANT_CHECK(!f.animation->find(id)->changed);
    frame();
    GIANT_CHECK(f.animation->posed_last() == 0);
}

namespace {

// The arm with morph targets ("smile" resting at 0.25, "blink" at 0) and
// clips animating them: "smile" (smile 0 to 1, blink 0 to 0.5 over 1 s)
// and "wink" (smile stepping 0.2 then 0.8).
std::string morph_arm_file(float smile_rest = 0.25f) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / (smile_rest == 0.25f ? "morph_arm.glb" : "big_morph_arm.glb");
    geometry::testing::SkinOptions o;
    o.morphs = true;
    o.morph_clip = true;
    o.smile_rest = smile_rest;
    const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// The arm again, its two targets named as ARKit's or Character Creator's mouth shapes.
std::string lip_arm_file(const char* names, const char* file) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / file;
    geometry::testing::SkinOptions o;
    o.morphs = true;
    o.smile_rest = 0.0f;
    o.arm_target_names = names;
    const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// A voice line: an open vowel (a 120 Hz pulse through resonators at 760 and 1300 Hz), silence round it.
std::string vowel_wav(const char* file) {
    std::vector<float> samples(static_cast<usize>(0.3 * audio::k_sample_rate), 0.0f);
    const float rate = static_cast<float>(audio::k_sample_rate);
    float y[2][2] = {};
    const float hz[2] = {760.0f, 1300.0f};
    for (usize i = 0; i < static_cast<usize>(0.8 * audio::k_sample_rate); ++i) {
        float x = i % (audio::k_sample_rate / 120) == 0 ? 1.0f : 0.0f;
        for (int k = 0; k < 2; ++k) {
            const float r = std::exp(-3.14159265f * 90.0f / rate);
            const float v = (1.0f - r) * x + 2.0f * r * std::cos(2.0f * 3.14159265f * hz[k] / rate) * y[k][0] - r * r * y[k][1];
            y[k][1] = y[k][0];
            y[k][0] = v;
            x = v;
        }
        samples.push_back(x * 20.0f);
    }
    samples.resize(samples.size() + static_cast<usize>(0.3 * audio::k_sample_rate), 0.0f);
    float peak = 0.0f;
    for (const float v : samples) peak = std::max(peak, std::fabs(v));
    for (float& v : samples) v *= 0.4f / std::max(peak, 1e-9f);
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_animation_tests" / file;
    GIANT_CHECK(audio::save_wav(path.generic_string(), samples, 1));
    return path.generic_string();
}

} // namespace

GIANT_TEST("animation: a line said with lip sync opens a face's mouth (ARKit or Character Creator shapes) and shows subtitles") {
    Fixture f;
    AudioState audio;
    GameUi ui(nullptr);
    f.state.audio = &audio;
    f.state.game_ui = &ui;
    register_audio_commands(f.commands, f.state);
    const std::string wav = vowel_wav("lip_line.wav");
    std::filesystem::remove(audio::lipsync_path_for(wav));
    // Baked: written beside it; a sound loaded from it then takes it.
    const auto baked = f.run("bake_lip_sync", {{"path", wav}, {"text", "Open the gate."}, {"speaker", "Guard"}});
    GIANT_CHECK(baked.ok && baked.value["lines"].size() == 1 && baked.value["shapes"]["aa"].get<double>() > 0.2);
    GIANT_CHECK(std::filesystem::exists(audio::lipsync_path_for(wav)));
    GIANT_CHECK(f.run("load_sound", {{"name", "line"}, {"path", wav}}).ok && audio.lipsync("line") != nullptr);
    GIANT_CHECK(!f.run("bake_lip_sync", {{"path", "no/such.wav"}}).ok);
    for (const bool character_creator : {false, true}) {
        f.arm = character_creator ? lip_arm_file(R"(["V_Open","V_Tight"])", "lip_arm_cc.glb")
                                  : lip_arm_file(R"(["jawOpen","mouthFunnel"])", "lip_arm_arkit.glb");
        const world::EntityId arm = f.add_arm(character_creator ? 4.0 : 0.0);
        f.frame_step(0.0);
        const auto said = f.run("speak", {{"id", arm}, {"sound", "line"}, {"rate", 1.0}});
        GIANT_CHECK(said.ok && said.value["lips"] == (character_creator ? "character_creator" : "arkit") &&
                    said.value["subtitles"] == 1);
        GIANT_CHECK(f.animation->speaking(arm));
        // Into the vowel: the jaw (or V_Open) open; the subtitle showing, by the baked speaker's name.
        f.frame_step(0.25);
        f.frame_step(0.25);
        ui.update(f.state, 0.5, 1920.0f, 1080.0f);
        const Json a = f.get(arm);
        const char* open = character_creator ? "V_Open" : "jawOpen";
        std::printf("    %s at 0.5 s: %.3f\n", open, a["morphs"][open].get<double>());
        GIANT_CHECK(a["morphs"][open].get<double>() > 0.2);
        const auto shown = f.run("get_subtitles");
        GIANT_CHECK(shown.ok && shown.value["lines"].size() == 1 && shown.value["lines"][0]["speaker"] == "Guard" &&
                    shown.value["lines"][0]["text"] == "Open the gate.");
        // The line over: the mouth back to rest, the subtitle gone.
        for (int i = 0; i < 6; ++i) f.frame_step(0.25);
        ui.update(f.state, 1.5, 1920.0f, 1080.0f);
        GIANT_CHECK(!f.animation->speaking(arm) && f.get(arm)["morphs"][open].get<double>() < 0.01);
        GIANT_CHECK(f.run("get_subtitles").value["lines"].empty());
    }
    // Stopped mid-line: lips and subtitles go with the sound.
    const world::EntityId again = f.add_arm(8.0);
    f.frame_step(0.0);
    GIANT_CHECK(f.run("speak", {{"id", again}, {"sound", "line"}}).ok && f.animation->speaking(again));
    GIANT_CHECK(f.run("stop_sounds").ok && !f.animation->speaking(again) && f.run("get_subtitles").value["lines"].empty());
    // A face with no mouth shapes: said, heard, but `lips` none and why.
    f.arm = morph_arm_file();
    const world::EntityId plain = f.add_arm(12.0);
    f.frame_step(0.0);
    const auto mute = f.run("speak", {{"id", plain}, {"sound", "line"}});
    GIANT_CHECK(mute.ok && mute.value["lips"] == "none" && mute.value.contains("lips_error"));
    // Settings.
    GIANT_CHECK(f.run("set_subtitles", {{"on", false}, {"size", 1.5}}).ok && !ui.subtitles.on && ui.subtitles.size == 1.5f);
    GIANT_CHECK(!f.run("set_subtitles", {{"size", 3.0}}).ok);
}

GIANT_TEST("animation: drop-in lip sync: a sound loaded with no .lipsync is baked in the background and moves a face's mouth") {
    Fixture f;
    const std::filesystem::path cache =
        std::filesystem::temp_directory_path() / "giant_animation_tests" / ("lip_cache_" + std::to_string(std::random_device{}()));
    std::filesystem::remove_all(cache);
    AudioState audio(cache);
    GameUi ui(nullptr);
    f.state.audio = &audio;
    f.state.game_ui = &ui;
    register_audio_commands(f.commands, f.state);
    const std::string wav = vowel_wav("drop_in_line.wav");
    std::filesystem::remove(audio::lipsync_path_for(wav));
    // Loaded while the bake is held: being baked, and a line said meanwhile has no lips yet.
    audio.hold_lip_bakes(true);
    const auto loaded = f.run("load_sound", {{"name", "line"}, {"path", wav}});
    GIANT_CHECK(loaded.ok && loaded.value["lip_sync"] == "baking");
    f.arm = lip_arm_file(R"(["jawOpen","mouthFunnel"])", "lip_arm_arkit.glb");
    const world::EntityId arm = f.add_arm();
    f.frame_step(0.0);
    const auto early = f.run("speak", {{"id", arm}, {"sound", "line"}, {"rate", 1.0}});
    GIANT_CHECK(early.ok && early.value["lip_sync"] == "baking" && !early.value.contains("lips") && !early.value.contains("subtitles"));
    GIANT_CHECK(!f.animation->speaking(arm));
    // Baked: taken on, kept in the cache and not beside the sound.
    audio.hold_lip_bakes(false);
    audio.finish_lip_bakes();
    GIANT_CHECK(audio.lips("line") == AudioState::Lips::ready && audio.lips_baked() == 1 && audio.lips_cached() == 0);
    GIANT_CHECK(!std::filesystem::exists(audio::lipsync_path_for(wav)));
    usize kept = 0;
    for (const auto& entry : std::filesystem::directory_iterator(cache)) kept += entry.path().extension() == ".lipsync" ? 1u : 0u;
    GIANT_CHECK(kept == 1);
    // Said now: the mouth opens with the vowel; no text, so no subtitles.
    const auto said = f.run("speak", {{"id", arm}, {"sound", "line"}, {"rate", 1.0}});
    GIANT_CHECK(said.ok && said.value["lips"] == "arkit" && said.value["subtitles"] == 0);
    f.frame_step(0.25);
    f.frame_step(0.25);
    const double open = f.get(arm)["morphs"]["jawOpen"].get<double>();
    std::printf("    jawOpen at 0.5 s, baked by itself: %.3f\n", open);
    GIANT_CHECK(open > 0.2);
    // Turned off: none.
    const auto off = f.run("load_sound", {{"name", "line_off"}, {"path", wav}, {"auto_lips", false}});
    GIANT_CHECK(off.ok && off.value["lip_sync"] == "none" && audio.lips("line_off") == AudioState::Lips::none);
    std::error_code ignored;
    std::filesystem::remove_all(cache, ignored);
}

GIANT_TEST("animation: a jaw joint opens downward whichever way the face looks") {
    // head -> jaw -> chin, the chin ahead of the jaw and below it: ahead is +z, or -z for a face
    // looking the other way (VRoid's), or +z under a mirrored head.
    struct Case {
        float ahead;
        float mirror;
        bool chin;
    };
    for (const Case c : {Case{1.0f, 1.0f, true}, Case{-1.0f, 1.0f, true}, Case{1.0f, -1.0f, true}, Case{1.0f, 1.0f, false}, Case{-1.0f, 1.0f, false}}) {
        anim::Skeleton s;
        s.names = {"head", "Jaw"};
        s.parents = {-1, 0};
        s.rest.resize(2);
        s.rest[0].translation = {0.0f, 1.6f, 0.0f};
        s.rest[0].scale = {c.mirror, 1.0f, 1.0f};
        s.rest[1].translation = {0.0f, -0.03f, 0.02f * c.ahead};
        if (c.chin) {
            s.names.push_back("chin");
            s.parents.push_back(1);
            anim::JointTransform chin;
            chin.translation = {0.0f, -0.04f, 0.09f * c.ahead};
            s.rest.push_back(chin);
        }
        s.inverse_bind.assign(s.size(), Mat4{});
        s.root = Mat4{};
        const LipJaw jaw = find_jaw(s);
        GIANT_CHECK(jaw.joint == 1);
        if (jaw.joint != 1) continue;
        std::vector<anim::JointTransform> local = s.rest;
        open_jaw(jaw, 1.0f, local);
        std::vector<Mat4> before(s.size()), after(s.size());
        anim::model_matrices(s, s.rest, before);
        anim::model_matrices(s, local, after);
        // The chin (or, with none, a point ahead of the jaw, the way it lies from the head) drops.
        const Vec4 tip{0.0f, 0.0f, c.chin ? 0.0f : 0.1f * c.ahead, 1.0f};
        const usize at = c.chin ? 2u : 1u;
        const float dropped = (before[at] * tip).y - (after[at] * tip).y;
        std::printf("    ahead %+.0f, mirror %+.0f, chin %d: dropped %.4f\n", c.ahead, c.mirror, c.chin ? 1 : 0, dropped);
        GIANT_CHECK(dropped > 0.005f);
    }
}

GIANT_TEST("animation: a Character Creator face's mouth-opening shapes turn its jaw root") {
    anim::Skeleton s;
    s.names = {"CC_Base_Head", "CC_Base_JawRoot"};
    s.parents = {-1, 0};
    s.rest.resize(2);
    s.rest[1].translation = {0.0f, -0.03f, 0.02f};
    s.inverse_bind.assign(s.size(), Mat4{});
    s.root = Mat4{};
    std::vector<geometry::MorphTarget> targets(4);
    targets[0].name = "Eye_Blink_L";
    targets[1].name = "Jaw_Open";
    targets[2].name = "V_Open";
    targets[3].name = "Mouth_Smile_L";
    const LipJaw jaw = find_jaw(s);
    GIANT_CHECK(jaw.joint == 1);
    const auto opening = cc_jaw_morphs(targets, s, jaw);
    GIANT_CHECK(opening.size() == 2);
    if (opening.size() == 2) {
        GIANT_CHECK(opening[0].first == 1 && opening[0].second == 1.0f); // Jaw_Open: the whole way
        GIANT_CHECK(opening[1].first == 2 && opening[1].second > 0.0f && opening[1].second < 1.0f);
    }
    // Another rig's jaw (not CC's root) is left to its own shapes: nothing turned.
    s.names[1] = "jaw";
    GIANT_CHECK(cc_jaw_morphs(targets, s, find_jaw(s)).empty());
    // Opened further than a speaking jaw.
    std::vector<anim::JointTransform> local = s.rest, wide = s.rest;
    open_jaw(jaw, 1.0f, local);
    open_jaw(jaw, 1.0f, wide, k_cc_jaw_open_degrees);
    const auto from_rest = [&](const Quat& q) {
        const Quat& r = s.rest[1].rotation;
        return std::abs(q.x * r.x + q.y * r.y + q.z * r.z + q.w * r.w);
    };
    static_assert(k_cc_jaw_open_degrees > k_jaw_open_degrees);
    GIANT_CHECK(from_rest(wide[1].rotation) < from_rest(local[1].rotation) && from_rest(local[1].rotation) < 0.99999f);
}

GIANT_TEST("animation: a face with no mouth shapes speaks with its jaw joint") {
    GIANT_CHECK(jaw_joint_name("CC_Base_JawRoot") && jaw_joint_name("jaw") && jaw_joint_name("mixamorig:Jaw") &&
                jaw_joint_name("DEF-jaw") && jaw_joint_name("Armature|jaw_bone") && jaw_joint_name("head_jaw"));
    GIANT_CHECK(jaw_joint_name("FACIAL_C_Jaw") && jaw_joint_name("jawbone.x") && jaw_joint_name("Jaw_01") &&
                jaw_joint_name("jaw.001") && jaw_joint_name("ValveBiped.Bip01_Jaw") && jaw_joint_name("DEF-jaw.002"));
    GIANT_CHECK(!jaw_joint_name("jaw.L") && !jaw_joint_name("teeth.001") && !jaw_joint_name("_01") && !jaw_joint_name(".x"));
    GIANT_CHECK(!jaw_joint_name("jawOpen") && !jaw_joint_name("elbow") && !jaw_joint_name("Jaw_upper") && !jaw_joint_name(""));
    Fixture f;
    AudioState audio;
    GameUi ui(nullptr);
    f.state.audio = &audio;
    f.state.game_ui = &ui;
    register_audio_commands(f.commands, f.state);
    const std::string wav = vowel_wav("jaw_line.wav");
    std::filesystem::remove(audio::lipsync_path_for(wav));
    GIANT_CHECK(f.run("bake_lip_sync", {{"path", wav}}).ok);
    GIANT_CHECK(f.run("load_sound", {{"name", "line"}, {"path", wav}}).ok && audio.lips("line") == AudioState::Lips::ready);
    // An arm whose elbow is named as Mixamo's jaw, with no morph targets at all.
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_animation_tests" / "jaw_arm.glb";
    geometry::testing::SkinOptions o;
    o.elbow_name = "mixamorig:Jaw";
    const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    f.arm = path.generic_string();
    const world::EntityId arm = f.add_arm();
    f.frame_step(0.0);
    const auto said = f.run("speak", {{"id", arm}, {"sound", "line"}, {"rate", 1.0}});
    GIANT_CHECK(said.ok && said.value["lips"] == "jaw" && !said.value.contains("lips_error"));
    GIANT_CHECK(f.animation->speaking(arm));
    const auto skinned = AnimationState::skinned_of(f.state.scene, *f.meshes, arm);
    GIANT_CHECK(skinned != nullptr);
    if (skinned == nullptr) return;
    const anim::Skeleton& skeleton = skinned->skeleton;
    const LipJaw jaw = find_jaw(skeleton);
    GIANT_CHECK(jaw.joint < skeleton.size() && skeleton.names[jaw.joint] == "mixamorig:Jaw");
    if (jaw.joint >= skeleton.size()) return;
    // How far the jaw's own y axis has turned from rest, degrees, and toward +z (the chin down).
    std::vector<Mat4> rest(skeleton.size());
    anim::model_matrices(skeleton, skeleton.rest, rest);
    const auto turned = [&](float* toward_z) {
        const AnimationState::Animated* a = f.animation->find(arm);
        if (a == nullptr || a->model.size() != skeleton.size()) return -1.0;
        const Vec4 now = a->model[jaw.joint].column(1), was = rest[jaw.joint].column(1);
        const Vec3 n = normalize_or_zero(Vec3{now.x, now.y, now.z}), w = normalize_or_zero(Vec3{was.x, was.y, was.z});
        if (toward_z != nullptr) *toward_z = n.z - w.z;
        return static_cast<double>(std::acos(std::clamp(dot(n, w), -1.0f, 1.0f))) * 180.0 / 3.14159265358979;
    };
    // Into the vowel: open, by most of k_jaw_open_degrees and never past it, the chin going down.
    f.frame_step(0.25);
    f.frame_step(0.25);
    float toward_z = 0.0f;
    const double open = turned(&toward_z);
    std::printf("    the jaw at 0.5 s: %.2f degrees open\n", open);
    GIANT_CHECK(open > 0.5 * k_jaw_open_degrees && open <= k_jaw_open_degrees + 0.01 && toward_z > 0.0f);
    // The line over: shut again.
    for (int i = 0; i < 6; ++i) f.frame_step(0.25);
    GIANT_CHECK(!f.animation->speaking(arm) && turned(nullptr) >= 0.0 && turned(nullptr) < 0.05);
}

GIANT_TEST("animation: morph targets: listed, played by clips, held by set_morphs and let go") {
    for (const bool gpu : {false, true}) {
        Fixture f(gpu);
        f.arm = morph_arm_file();
        const auto listed = f.run("list_animations", {{"path", f.arm}});
        GIANT_CHECK(listed.ok);
        if (!listed.ok) return;
        const Json& targets = listed.value["morph_targets"];
        GIANT_CHECK(targets.size() == 2 && targets[0]["name"] == "smile" && targets[1]["name"] == "blink");
        GIANT_CHECK(near(targets[0]["rest_weight"].get<double>(), 0.25) && targets[1]["vertices"].get<u32>() == 1);
        const Json& clips = listed.value["clips"];
        GIANT_CHECK(clips.size() == 6 && clips[3]["name"] == "smile" && clips[3]["morph_channels"].get<u32>() == 2 &&
                    clips[3]["channels"].get<u32>() == 0 && clips[0]["morph_channels"].get<u32>() == 0);
        // A plain arm lists none.
        const auto plain = f.run("list_animations", {{"path", arm_file()}});
        GIANT_CHECK(plain.ok && plain.value["morph_targets"].empty());

        const world::EntityId arm = f.add_arm();
        // Bending: no morph channels, so the rest weights.
        GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
        f.frame_step(0.0);
        Json a = f.get(arm);
        GIANT_CHECK(near(a["morphs"]["smile"].get<double>(), 0.25) && near(a["morphs"]["blink"].get<double>(), 0.0));
        GIANT_CHECK(a["held_morphs"].empty());
        // Smiling: halfway in, half of each.
        GIANT_CHECK(f.run("play_animation", {{"id", arm}, {"clip", "smile"}, {"blend_seconds", 0}, {"start", 0.5}}).ok);
        a = f.get(arm);
        GIANT_CHECK(near(a["morphs"]["smile"].get<double>(), 0.5) && near(a["morphs"]["blink"].get<double>(), 0.25));
        // Held: blink stays where it is put while the clip runs; smile keeps playing.
        auto held = f.run("set_morphs", {{"id", arm}, {"weights", {{"blink", 0.9}}}});
        GIANT_CHECK(held.ok && near(held.value["morphs"]["blink"].get<double>(), 0.9) &&
                    near(held.value["held_morphs"]["blink"].get<double>(), 0.9));
        f.frame_step(0.25);
        a = f.get(arm);
        GIANT_CHECK(near(a["morphs"]["blink"].get<double>(), 0.9) && near(a["morphs"]["smile"].get<double>(), 0.75));
        // Let go (null): back to its clip.
        held = f.run("set_morphs", {{"id", arm}, {"weights", {{"blink", nullptr}, {"smile", -2.0}}}});
        GIANT_CHECK(held.ok && near(held.value["morphs"]["blink"].get<double>(), 0.375) &&
                    near(held.value["morphs"]["smile"].get<double>(), -2.0) && held.value["held_morphs"].size() == 1);
        GIANT_CHECK(f.run("set_morphs", {{"id", arm}, {"release_all", true}}).ok);
        GIANT_CHECK(f.get(arm)["held_morphs"].empty());
        // Refused, with nothing changed: a name it lacks, a weight past +-10, not a skinned mesh.
        GIANT_CHECK(f.run("set_morphs", {{"id", arm}, {"weights", {{"smile", 1.0}}}}).ok);
        const auto missing = f.run("set_morphs", {{"id", arm}, {"weights", {{"blink", 0.5}, {"frown", 1.0}}}});
        GIANT_CHECK(!missing.ok && missing.error.find("frown") != std::string::npos);
        GIANT_CHECK(!f.run("set_morphs", {{"id", arm}, {"weights", {{"blink", 11.0}}}}).ok);
        GIANT_CHECK(!f.run("set_morphs", {{"id", arm}, {"weights", {{"blink", "x"}}}}).ok);
        a = f.get(arm);
        GIANT_CHECK(a["held_morphs"].size() == 1 && near(a["held_morphs"]["smile"].get<double>(), 1.0));
        const world::EntityId cube = f.run("create_entity").value["id"].get<world::EntityId>();
        GIANT_CHECK(!f.run("set_morphs", {{"id", cube}, {"weights", {{"smile", 1.0}}}}).ok);
        GIANT_CHECK(!f.run("set_morphs", {{"id", 999}}).ok);
        // A new saved animation lets the held ones go.
        GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "wink"}}).ok);
        f.frame_step(0.0);
        GIANT_CHECK(f.get(arm)["held_morphs"].empty());
        f.frame_step(0.5); // past its fade in, before the step
        a = f.get(arm);
        GIANT_CHECK(a["held_morphs"].empty() && near(a["morphs"]["smile"].get<double>(), 0.2));
        // A plain arm: no morphs, and set_morphs names none.
        f.arm = arm_file();
        const world::EntityId plain_arm = f.add_arm(3.0);
        GIANT_CHECK(f.run("set_animation", {{"id", plain_arm}, {"clip", "bend"}}).ok);
        GIANT_CHECK(f.get(plain_arm)["morphs"].empty());
        GIANT_CHECK(!f.run("set_morphs", {{"id", plain_arm}, {"weights", {{"smile", 1.0}}}}).ok);
        GIANT_CHECK(f.run("set_morphs", {{"id", plain_arm}}).ok); // nothing to hold: fine
        f.frame_step(0.1);
        // Nothing held on one not animating: it is not started for it.
        const world::EntityId idle = f.add_arm(6.0);
        GIANT_CHECK(f.run("set_morphs", {{"id", idle}, {"release_all", true}}).ok);
        GIANT_CHECK(f.animation->find(idle) == nullptr);
        // A hold on one not animating starts it, at its rest pose with the hold.
        f.arm = morph_arm_file();
        const world::EntityId still = f.add_arm(12.0);
        const auto started = f.run("set_morphs", {{"id", still}, {"weights", {{"blink", 0.5}}}});
        GIANT_CHECK(started.ok && started.value["animated"].get<bool>() &&
                    near(started.value["morphs"]["blink"].get<double>(), 0.5) &&
                    near(started.value["morphs"]["smile"].get<double>(), 0.25));
        // A file's weight past what the renderer takes (2000): held to its
        // limit, so the joints still pose.
        f.arm = morph_arm_file(2000.0f);
        const world::EntityId big = f.add_arm(9.0);
        GIANT_CHECK(f.run("set_animation", {{"id", big}, {"clip", "bend"}}).ok);
        f.frame_step(0.25);
        a = f.get(big);
        GIANT_CHECK(near(a["morphs"]["smile"].get<double>(), render::k_max_morph_weight));
        const u64 poses = a["poses"].get<u64>();
        f.frame_step(0.25);
        GIANT_CHECK(f.get(big)["poses"].get<u64>() > poses); // handed to the renderer
    }
}

namespace {

// The walker (geometry tests): Hips, LeftFoot and RightFoot; clips "idle",
// "walk" (1.4 m/s), "run" (4 m/s) and "wave" (once).
std::string walker_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "walker.glb";
    const std::vector<u8> bytes = geometry::testing::skinned_walker();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// Frames of a thirtieth of a second for `seconds`, going `along` m/s (0: no goal set, which stands).
void go(Fixture& f, world::EntityId id, float along, double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 30.0 + 0.5); ++i) {
        if (along != 0.0f) f.animation->set_goal(id, {0.0f, along, 0.0f});
        f.frame_step(1.0 / 30.0);
    }
}

} // namespace

GIANT_TEST("animation: an entity matched among its clips stands, walks and runs as its goal has it") {
    Fixture f;
    f.arm = walker_file();
    const world::EntityId id = f.add_arm();
    const auto set = f.run("set_animation", {{"id", id}, {"clip", "idle"}, {"matched", {"idle", "walk", "run"}}});
    GIANT_CHECK(set.ok && set.value["animated"].get<bool>());
    if (!set.ok) return;
    GIANT_CHECK(set.value["saved"]["matched"] == Json({"idle", "walk", "run"}));
    // (Whichever the build's worker has got to: being built, built since the command looked, or taken up.)
    const std::string began = set.value["matching"]["state"].get<std::string>();
    GIANT_CHECK(began == "building" || began == "ready" || began == "matching");
    f.animation->finish_motions();
    f.frame_step(1.0 / 30.0);
    Json a = f.get(id);
    GIANT_CHECK(a["matching"]["state"] == "matching" && a["matching"]["clip"] == "idle");
    GIANT_CHECK(a["main"].is_null()); // the saved clip plays no more
    GIANT_CHECK(a["matching"]["clips"].size() == 3 && a["matching"]["clips"][1]["clip"] == "walk" &&
                a["matching"]["clips"][1]["loop"].get<bool>() && a["matching"]["clips"][1]["frames"].get<u32>() == 30);
    GIANT_CHECK(a["matching"]["frames"].get<u32>() == 30 + 30 + 15 && !a["matching"].contains("problem"));

    const AnimationState::Animated* walker = f.animation->find(id);
    GIANT_CHECK(walker != nullptr && walker->matching);
    if (walker == nullptr) return;
    const auto hips = [walker] { return walker->model[0].column(3); };
    const auto left = [walker] { return walker->model[1].column(3); };

    // Sent walking: the walk plays, its travel taken out (the hips stay over the origin) while the feet swing.
    // (The velocity it is taken to move at eases toward its goal's: half the gap in a fifth of a second.)
    go(f, id, 1.4f, 1.0 / 30.0);
    GIANT_CHECK(walker->going[1] > 0.05f && walker->going[1] < 0.5f);
    go(f, id, 1.4f, 1.0);
    GIANT_CHECK(near(walker->going[1], 1.4f, 0.05) && walker->going[0] == 0.0f);
    a = f.get(id);
    GIANT_CHECK(a["matching"]["clip"] == "walk" && near(a["matching"]["goal"]["along"].get<double>(), 1.4));
    GIANT_CHECK(near(a["matching"]["root_motion"]["along"].get<double>(), 1.4, 0.05));
    float reach = 0.0f;
    float drift = 0.0f;
    const u64 poses = walker->poses;
    for (int i = 0; i < 30; ++i) {
        go(f, id, 1.4f, 1.0 / 30.0);
        reach = std::max(reach, std::fabs(left().z));
        drift = std::max(drift, std::fabs(hips().z) + std::fabs(hips().x));
    }
    GIANT_CHECK(reach > 0.25f && reach < 0.35f);
    GIANT_CHECK(drift < 0.02f && near(hips().y, 1.0));
    GIANT_CHECK(walker->poses > poses + 20);
    GIANT_CHECK(f.get(id)["matching"]["clip"] == "walk");

    // Faster: the run. No goal: it stands again.
    go(f, id, 4.0f, 1.0);
    a = f.get(id);
    GIANT_CHECK(a["matching"]["clip"] == "run" && a["matching"]["jumps"].get<u64>() >= 2);
    go(f, id, 0.0f, 1.0);
    a = f.get(id);
    GIANT_CHECK(a["matching"]["clip"] == "idle" && near(a["matching"]["goal"]["along"].get<double>(), 0.0));
    // A goal that is no number stands too.
    f.animation->set_goal(id, {std::nanf(""), std::nanf(""), std::nanf("")});
    f.frame_step(1.0 / 30.0);
    GIANT_CHECK(near(f.get(id)["matching"]["goal"]["along"].get<double>(), 0.0) && std::isfinite(hips().y));

    // Goals are kept within what moves and turns.
    f.animation->set_goal(id, {-1000.0f, 1000.0f, 50.0f});
    f.frame_step(0.0);
    a = f.get(id);
    GIANT_CHECK(near(a["matching"]["goal"]["across"].get<double>(), -100.0) &&
                near(a["matching"]["goal"]["along"].get<double>(), 100.0) &&
                near(a["matching"]["goal"]["turn"].get<double>(), 6.2831853, 1e-4));
    // A walker's goal is its velocity seen from where it faces.
    const AnimationState::MotionGoal ahead = AnimationState::goal_of({1.0f, 0.3f, 1.0f}, 0.7853982f);
    GIANT_CHECK(near(ahead.along, std::sqrt(2.0)) && near(ahead.across, 0.0) && ahead.turn == 0.0f);
    const AnimationState::MotionGoal side = AnimationState::goal_of({2.0f, 0.0f, 0.0f}, 0.0f); // facing +z, pushed to +x
    GIANT_CHECK(near(side.across, 2.0) && near(side.along, 0.0));
    const AnimationState::MotionGoal behind = AnimationState::goal_of({2.0f, 0.0f, 0.0f}, -1.5707963f); // facing -x
    GIANT_CHECK(near(behind.along, -2.0) && near(behind.across, 0.0));

    // Paused, nothing moves; a step by hand moves the matcher.
    go(f, id, 1.4f, 1.0);
    GIANT_CHECK(f.run("step_animation", {{"paused", true}}).ok);
    const double before = f.get(id)["matching"]["time"].get<double>();
    go(f, id, 1.4f, 0.2);
    GIANT_CHECK(near(f.get(id)["matching"]["time"].get<double>(), before, 1e-6));
    GIANT_CHECK(f.run("step_animation", {{"seconds", 0.1}}).ok);
    const double after = f.get(id)["matching"]["time"].get<double>();
    GIANT_CHECK(near(std::fmod(after - before + 1.0, 1.0), 0.1, 0.035));
    GIANT_CHECK(f.run("step_animation", {{"paused", false}}).ok);

    // Held from outside while going (struck down mid-stride), then let go standing: it is taken to stand,
    // not to be slowing from the walk it was in when held.
    go(f, id, 1.4f, 0.5);
    GIANT_CHECK(walker->going[1] > 1.0f);
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, id).empty());
    go(f, id, 0.0f, 0.2);
    GIANT_CHECK(walker->going[1] > 1.0f); // (its matcher stands still while held)
    f.animation->release_pose(f.state.scene, *f.meshes, id);
    GIANT_CHECK(walker->going[1] == 0.0f && walker->going[0] == 0.0f);
    go(f, id, 0.0f, 0.5);
    GIANT_CHECK(f.get(id)["matching"]["clip"] == "idle");

    // A command's play takes over; set_animation hands it back to the matcher.
    const auto played = f.run("play_animation", {{"id", id}, {"clip", "wave"}, {"blend_seconds", 0.0}});
    GIANT_CHECK(played.ok && played.value["matching"]["state"] == "command" && played.value["main"]["clip"] == "wave");
    GIANT_CHECK(!walker->matching && near(left().y, 0.0, 1e-4) && near(left().z, 0.0, 1e-4)); // the wave's start, at once
    go(f, id, 1.4f, 0.5);
    GIANT_CHECK(near(left().y, 0.5, 0.01) && f.get(id)["matching"]["state"] == "command");
    const auto back = f.run("set_animation", {{"id", id}, {"clip", "idle"}});
    GIANT_CHECK(back.ok && back.value["matching"]["state"] == "matching" && back.value["saved"]["matched"].size() == 3);
    go(f, id, 1.4f, 0.5);
    GIANT_CHECK(f.get(id)["matching"]["clip"] == "walk" && near(left().y, 0.0, 0.02));

    // An empty list: the plain clip again, its database let go.
    GIANT_CHECK(f.animation->motions() == 1);
    const auto plain = f.run("set_animation", {{"id", id}, {"clip", "walk"}, {"matched", Json::array()}});
    GIANT_CHECK(plain.ok && !plain.value.contains("matching") && plain.value["main"]["clip"] == "walk");
    GIANT_CHECK(f.animation->motions() == 0 && !walker->matching);
    GIANT_CHECK(f.commands.undo()); // matched again
    f.frame_step(0.0);
    f.animation->finish_motions();
    go(f, id, 0.0f, 0.2);
    GIANT_CHECK(f.get(id)["matching"]["state"] == "matching" && f.get(id)["matching"]["clip"] == "idle");
}

GIANT_TEST("animation: a file that cannot be matched plays its saved clip, and says why") {
    Fixture f;
    // No hips or feet by name: the arm.
    const world::EntityId arm = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}, {"matched", {"*"}}}).ok);
    f.animation->finish_motions();
    f.frame_step(0.25);
    f.frame_step(0.25);
    Json a = f.get(arm);
    GIANT_CHECK(a["matching"]["state"] == "problem" && a["main"]["clip"] == "bend" && a["main"]["time"].get<double>() > 0.2);
    GIANT_CHECK(a["matching"]["problem"].get<std::string>().find("hips and feet") != std::string::npos);
    GIANT_CHECK(!f.animation->find(arm)->matching);

    // Only a clip played once, as long as the look ahead: no frame to start from.
    f.arm = walker_file();
    const world::EntityId waver = f.add_arm(3.0);
    GIANT_CHECK(f.run("set_animation", {{"id", waver}, {"clip", "wave"}, {"loop", false}, {"matched", {"wave"}}}).ok);
    f.animation->finish_motions();
    f.frame_step(0.25);
    a = f.get(waver);
    GIANT_CHECK(a["matching"]["state"] == "problem" && !a["matching"]["problem"].get<std::string>().empty() &&
                a["main"]["clip"] == "wave");

    // No clip to fall back on: it is animated all the same, and stands at rest until matched.
    const world::EntityId bare = f.add_arm(6.0);
    const auto set = f.run("set_animation", {{"id", bare}, {"clip", ""}, {"matched", {"*"}}});
    GIANT_CHECK(set.ok && set.value["animated"].get<bool>());
    f.animation->finish_motions();
    f.frame_step(0.1);
    a = f.get(bare);
    GIANT_CHECK(a["matching"]["state"] == "matching" && a["matching"]["clips"].size() == 4 &&
                !a["matching"]["clips"][3]["loop"].get<bool>() && a["matching"]["clip"] == "idle");
}

GIANT_TEST("animation: set_animation checks the clips to match among; entities of a file and list share a database") {
    Fixture f;
    f.arm = walker_file();
    const world::EntityId one = f.add_arm();
    const world::EntityId two = f.add_arm(2.0);
    const world::EntityId three = f.add_arm(4.0);
    const world::EntityId cube = f.run("create_entity").value["id"].get<world::EntityId>();
    const auto refused = [&f](world::EntityId id, const Json& matched, const char* expected) {
        const auto r = f.run("set_animation", {{"id", id}, {"clip", ""}, {"matched", matched}});
        GIANT_CHECK(!r.ok && r.error.find(expected) != std::string::npos);
        if (r.ok || r.error.find(expected) == std::string::npos) std::fprintf(stderr, "    %s\n", r.error.c_str());
    };
    refused(one, {"idle", "trot"}, "has no clip named \"trot\"");
    refused(one, {"idle", "*"}, "goes alone");
    refused(one, {"idle", "walk", "idle"}, "\"idle\" is in `matched` twice");
    refused(cube, {"idle"}, "is not a mesh");
    GIANT_CHECK(!f.run("set_animation", {{"id", one}, {"clip", ""}, {"matched", {""}}}).ok);
    GIANT_CHECK(!f.run("set_animation", {{"id", one}, {"clip", ""}, {"matched", "idle"}}).ok);
    GIANT_CHECK(f.state.scene.find(one)->animation == world::EntityAnimation{} && f.animation->motions() == 0);
    // Nothing to clear on one that cannot animate.
    GIANT_CHECK(f.run("set_animation", {{"id", cube}, {"clip", ""}, {"matched", Json::array()}}).ok);

    const Json list{"idle", "walk"};
    GIANT_CHECK(f.run("set_animation", {{"id", one}, {"clip", ""}, {"matched", list}}).ok);
    GIANT_CHECK(f.run("set_animation", {{"id", two}, {"clip", "idle"}, {"matched", list}}).ok);
    GIANT_CHECK(f.animation->motions() == 1);
    GIANT_CHECK(f.animation->find(one)->motion == f.animation->find(two)->motion);
    GIANT_CHECK(f.run("set_animation", {{"id", three}, {"clip", ""}, {"matched", {"*"}}}).ok);
    GIANT_CHECK(f.animation->motions() == 2);
    // Saved with the scene, and shown on the entity.
    const auto entity = f.run("get_entity", {{"id", one}});
    GIANT_CHECK(entity.ok && entity.value["animation"]["matched"] == list);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value() &&
                loaded.find(one)->animation.matched == std::vector<std::string>({"idle", "walk"}));
    // Only speed changed: the same database, kept.
    const auto* motion = f.animation->find(one)->motion.get();
    GIANT_CHECK(f.run("set_animation", {{"id", one}, {"clip", ""}, {"speed", 2.0}}).ok);
    GIANT_CHECK(f.animation->find(one)->motion.get() == motion);
    // Let go with its last entity (hidden, removed, or matched no more).
    GIANT_CHECK(f.run("delete_entities", {{"ids", {one}}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->motions() == 2 && f.animation->find(one) == nullptr);
    GIANT_CHECK(f.run("set_entity", {{"id", two}, {"visible", false}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->motions() == 1);
    GIANT_CHECK(f.commands.undo());
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->motions() == 2);
    f.animation->finish_motions();
    f.frame_step(0.1);
    GIANT_CHECK(f.get(two)["matching"]["state"] == "matching" && f.get(two)["matching"]["frames"].get<u32>() == 60);
    // A new scene lets all go (builds still running end unseen).
    GIANT_CHECK(f.run("new_scene").ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->motions() == 0 && f.animation->animated() == 0);
}

GIANT_TEST("animation: matched entities are posed for the renderer, far ones less often") {
    Fixture f(true);
    f.arm = walker_file();
    const world::EntityId id = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}, {"matched", {"*"}}}).ok);
    f.animation->finish_motions();
    go(f, id, 1.4f, 1.0);
    const AnimationState::Animated* a = f.animation->find(id);
    GIANT_CHECK(a != nullptr && a->matching && a->drawn && f.get(id)["matching"]["clip"] == "walk");
    if (a == nullptr) return;
    const u64 poses = a->poses;
    go(f, id, 1.4f, 1.0);
    GIANT_CHECK(a->poses >= poses + 25);
    // Small on screen: four poses a second, the matcher moved on by the time between.
    render::View view;
    view.position = {0.0, 1.0, 2000.0};
    f.animation->set_view(view, 1080);
    go(f, id, 1.4f, 0.5);
    const u64 far_poses = a->poses;
    const double time = f.get(id)["matching"]["time"].get<double>();
    go(f, id, 1.4f, 1.0);
    GIANT_CHECK(a->poses - far_poses >= 3 && a->poses - far_poses <= 5);
    GIANT_CHECK(near(f.get(id)["matching"]["time"].get<double>(), time, 0.3)); // a second on: round the walk once
    GIANT_CHECK(f.get(id)["matching"]["clip"] == "walk");
}

GIANT_TEST("animation: the saved clip plays while a database is built; a crowd comes to matching a few a frame") {
    Fixture f;
    f.arm = walker_file();
    f.animation->hold_builds(true);
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 5; ++i) ids.push_back(f.add_arm(2.0 * i));
    for (const world::EntityId id : ids) {
        GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "walk"}, {"matched", {"idle", "walk", "run"}}}).ok);
    }
    for (int i = 0; i < 6; ++i) f.frame_step(0.1);
    Json a = f.get(ids[0]);
    GIANT_CHECK(a["matching"]["state"] == "building" && !a["matching"].contains("frames"));
    GIANT_CHECK(a["main"]["clip"] == "walk" && near(a["main"]["time"].get<double>(), 0.5, 0.11));
    GIANT_CHECK(!f.animation->find(ids[0])->matching && f.animation->motions() == 1);
    // A step by hand takes a database that has arrived up at once.
    f.animation->matches_per_frame = 2;
    f.animation->finish_motions();
    const auto matching = [&f, &ids] {
        usize n = 0;
        for (const world::EntityId id : ids) n += f.animation->find(id)->matching ? usize{1} : usize{0};
        return n;
    };
    GIANT_CHECK(matching() == 0);
    f.frame_step(0.1);
    GIANT_CHECK(matching() == 2 && f.animation->find(ids[0])->matching && !f.animation->find(ids[4])->matching &&
                f.animation->find(ids[4])->player.main().clip == 1); // the walk still
    f.frame_step(0.1);
    GIANT_CHECK(matching() == 4);
    GIANT_CHECK(f.run("step_animation", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(matching() == 5 && f.get(ids[4])["matching"]["clip"] == "idle" && f.get(ids[4])["main"].is_null());

    // One let go before its build began is not built at all.
    f.animation->hold_builds(true);
    const world::EntityId late = f.add_arm(20.0);
    GIANT_CHECK(f.run("set_animation", {{"id", late}, {"clip", "walk"}, {"matched", {"run"}}}).ok);
    const std::weak_ptr<AnimationState::Motion> motion = f.animation->find(late)->motion;
    const AnimationState::Motion* raw = f.animation->find(late)->motion.get();
    GIANT_CHECK(f.run("set_animation", {{"id", late}, {"clip", "walk"}, {"matched", Json::array()}}).ok);
    GIANT_CHECK(f.animation->motions() == 1 && motion.use_count() == 1); // the job's alone
    GIANT_CHECK(!raw->ready.load() && raw->db.frames() == 0);
    f.animation->finish_motions();
    GIANT_CHECK(motion.expired());
}

GIANT_TEST("animation: one that cannot be matched and has no clip takes no place") {
    Fixture f;
    f.animation->max_animated = 1;
    f.animation->hold_builds(true);
    const world::EntityId arm = f.add_arm(); // no hips or feet by name
    const auto set = f.run("set_animation", {{"id", arm}, {"clip", ""}, {"matched", {"*"}}});
    GIANT_CHECK(set.ok && set.value["animated"].get<bool>()); // until that is known
    f.arm = walker_file();
    const world::EntityId walker = f.add_arm(3.0);
    GIANT_CHECK(f.run("set_animation", {{"id", walker}, {"clip", ""}, {"matched", {"*"}}}).ok);
    Json waiting = f.get(walker);
    GIANT_CHECK(!waiting["animated"].get<bool>() && waiting["why"].get<std::string>().find("waiting for a place") == 0);
    f.animation->finish_motions();
    f.frame_step(0.1);
    f.frame_step(0.1);
    Json a = f.get(arm);
    GIANT_CHECK(!a["animated"].get<bool>() && a["why"].get<std::string>().find("cannot be matched (its hips and feet") !=
                                                   std::string::npos);
    GIANT_CHECK(f.animation->find(arm) == nullptr && f.animation->frozen() == 0 && f.animation->waiting() == 0);
    f.animation->finish_motions(); // (the walker's, begun when it got the place)
    f.frame_step(0.1);
    GIANT_CHECK(f.get(walker)["matching"]["state"] == "matching"); // its place went to the one that can
    // Not built again each time it is asked for: what could not be done is kept (until a new scene).
    GIANT_CHECK(f.animation->motions() == 2);
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}, {"matched", {"*"}}}).ok);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) == nullptr && f.animation->motions() == 2);
    // A crowd of them, wanted while that was not yet known, is not started to be stopped again.
    {
        Fixture crowd;
        crowd.animation->max_animated = 2;
        crowd.animation->hold_builds(true);
        std::vector<world::EntityId> ids;
        for (int i = 0; i < 12; ++i) {
            ids.push_back(crowd.add_arm(2.0 * i));
            crowd.state.scene.modify(ids.back())->animation.matched = {"*"}; // as loaded
        }
        crowd.frame_step(0.1);
        GIANT_CHECK(crowd.animation->animated() == 2 && crowd.animation->frozen() == 10);
        crowd.animation->finish_motions();
        crowd.frame_step(0.1); // the two stopped
        crowd.frame_step(0.1); // the rest let go, none started
        GIANT_CHECK(crowd.animation->animated() == 0 && crowd.animation->frozen() == 0 && crowd.animation->waiting() == 0);
        GIANT_CHECK(crowd.animation->motions() == 1);
        // Meshes imported again: what was kept for the old file goes.
        GIANT_CHECK(crowd.run("import_mesh", {{"path", crowd.arm}, {"reload", true}}).ok);
        crowd.animation->hold_builds(true);
        crowd.frame_step(0.1);
        GIANT_CHECK(crowd.animation->motions() == 1 && crowd.animation->animated() == 2); // the new file's, asked afresh
        crowd.animation->finish_motions();
    }
    // A hidden one says so only when it would have played.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"visible", false}}).ok);
    GIANT_CHECK(f.get(arm)["why"] == "nothing to play: it stands in its rest pose");
    GIANT_CHECK(f.run("set_entity", {{"id", walker}, {"visible", false}}).ok);
    GIANT_CHECK(f.get(walker)["why"] == "hidden");
    GIANT_CHECK(f.run("new_scene").ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->motions() == 0);
}

GIANT_TEST("animation: a grown character's foot is put down as its clips have it, where it is drawn") {
    Fixture f;
    f.arm = walker_file();
    const world::EntityId id = f.add_arm(40.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    PhysicsState physics;
    GrowthState growth;
    FootfallState footfalls;
    physics.set_simulating(true);
    growth.follow(f.state.scene, true, physics.runs());
    GIANT_CHECK(growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    // Flat ground under it (1 m between its heights: a foot 2 m wide shows).
    f.state.scene.terrain.set_samples(64);
    for (i32 z = -1; z <= 0; ++z) f.state.scene.terrain.set({0, z}, world::Terrain::Heights(64 * 64, 0.0f));
    const auto frames = [&](double seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 30.0 + 0.5); ++i) {
            f.frame_step(1.0 / 30.0);
            growth.place(f.state.scene, {}, nullptr);
            growth.update(f.state.scene, true, physics.runs(), 1.0 / 30.0);
            footfalls.update(f.state.scene, physics, growth, nullptr, f.animation.get(), 1.0 / 30.0);
        }
    };
    // Standing: none.
    frames(2.0);
    GIANT_CHECK(footfalls.count() == 0);
    // Its left foot lifted (half a metre, at a person's size) and held up: none yet.
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(2.0);
    GIANT_CHECK(footfalls.count() == 0);
    // Put down again: one footfall, its left, where that foot is drawn (0.1 m to its side, twenty times over).
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    frames(1.0);
    GIANT_CHECK(footfalls.count() == 1 && footfalls.worked() == 1 && footfalls.recent().size() == 1);
    if (footfalls.recent().size() == 1) {
        const FootfallState::Footfall& fall = footfalls.recent().front();
        GIANT_CHECK(fall.entity == id && fall.left && fall.size == 20.0f && fall.serial == 1);
        GIANT_CHECK(std::fabs(fall.at.x - 42.0) < 0.05 && std::fabs(fall.at.z) < 0.05 && std::fabs(fall.at.y) < 1e-6);
        GIANT_CHECK(std::fabs(fall.yaw) < 1e-4f); // facing +z
        GIANT_CHECK(fall.printed && fall.tiles >= 1); // a foot 2 m wide, 0.24 m deep
    }
    const world::Terrain& terrain = f.state.scene.terrain;
    const double pressed = terrain.height_at(42.0, 1.0).value();
    GIANT_CHECK(pressed < -0.15 && pressed > -0.3 && footfalls.printed() == 1);
    // Stamped again where it stands: another footfall and blow, the print no deeper (a stamp does not dig).
    const usize dented = physics.ground().tiles();
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(2.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    frames(1.0);
    GIANT_CHECK(footfalls.count() == 2 && footfalls.worked() == 2 && footfalls.printed() == 1);
    GIANT_CHECK(terrain.height_at(42.0, 1.0).value() == pressed && physics.ground().tiles() == dented);
    // The game's time standing still: its foot comes down and nothing lands.
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(2.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    for (int i = 0; i < 30; ++i) {
        f.frame_step(1.0 / 30.0);
        growth.place(f.state.scene, {}, nullptr);
        growth.update(f.state.scene, true, physics.runs(), 1.0 / 30.0);
        footfalls.update(f.state.scene, physics, growth, nullptr, f.animation.get(), 0.0);
    }
    GIANT_CHECK(footfalls.count() == 2);
    frames(0.5); // (time moves on: it is seen to have landed)
    GIANT_CHECK(footfalls.count() == 3 && footfalls.printed() == 1);
    // Held in a pose from outside (a ragdoll's): none, whatever its clips do underneath.
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, id).empty());
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(1.5);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    frames(1.0);
    GIANT_CHECK(footfalls.count() == 3);
    // Under the size that counts: none.
    f.animation->release_pose(f.state.scene, *f.meshes, id);
    GIANT_CHECK(growth.grow(f.state.scene, id, 2.0f, 0.0).empty());
    frames(0.5);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(1.5);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    frames(1.0);
    GIANT_CHECK(footfalls.count() == 3);
}

GIANT_TEST("animation: a matched character is no obstacle to walk round, as one playing a clip is none") {
    Fixture f;
    f.arm = walker_file();
    const world::EntityId id = f.add_arm();
    std::vector<nav::Obstacle> out;
    nav_obstacles(f.state.scene, *f.state.scene.find(id), nullptr, f.meshes.get(), out);
    GIANT_CHECK(!out.empty()); // standing at rest: a thing in the way
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", ""}, {"matched", {"*"}}}).ok);
    out.clear();
    nav_obstacles(f.state.scene, *f.state.scene.find(id), nullptr, f.meshes.get(), out);
    GIANT_CHECK(out.empty());
}

GIANT_TEST("animation: one's own tempo moves its clip on slower or faster than the game's time") {
    Fixture f;
    const world::EntityId slow = f.add_arm();
    const world::EntityId plain = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", slow}, {"clip", "bend"}}).ok);
    GIANT_CHECK(f.run("set_animation", {{"id", plain}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    const AnimationState::Animated* a = f.animation->find(slow);
    const AnimationState::Animated* b = f.animation->find(plain);
    GIANT_CHECK(a != nullptr && b != nullptr);
    if (a == nullptr || b == nullptr) return;
    u32 asked = 0;
    f.animation->tempo_of = [&](world::EntityId id) {
        ++asked;
        return id == slow ? 0.25f : 1.0f;
    };
    const float a0 = a->player.main().time, b0 = b->player.main().time;
    f.frame_step(0.2);
    GIANT_CHECK(std::fabs((b->player.main().time - b0) - 0.2f) < 1e-4f);
    GIANT_CHECK(std::fabs((a->player.main().time - a0) - 0.05f) < 1e-4f);
    GIANT_CHECK(asked == 2); // once a frame each
    // Not a number: the game's time.
    f.animation->tempo_of = [](world::EntityId) { return std::nanf(""); };
    const float a1 = a->player.main().time;
    f.frame_step(0.1);
    GIANT_CHECK(std::fabs((a->player.main().time - a1) - 0.1f) < 1e-4f);
}

GIANT_TEST("animation: a pose held from outside shows instead of the clips', until released") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    f.frame_step(0.1);
    const AnimationState::Animated* a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && !a->held_pose && !f.animation->holds_pose(arm));
    if (a == nullptr) return;
    // Held: what it showed stays, while its clip's time moves on underneath.
    const u64 serial = f.animation->serial();
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
    GIANT_CHECK(a->held_pose && f.animation->holds_pose(arm) && f.animation->serial() != serial);
    GIANT_CHECK(f.get(arm)["held"].get<bool>());
    const std::vector<Mat4> held = a->model;
    const u64 poses = a->poses;
    const float time = a->player.main().time;
    f.frame_step(0.2);
    GIANT_CHECK(a->player.main().time != time);
    GIANT_CHECK(std::memcmp(a->model.data(), held.data(), held.size() * sizeof(Mat4)) == 0 && a->poses == poses);
    // A pose given: shown from the next frame; the same again is no new pose; not one a joint is none.
    std::vector<Mat4> given = held;
    given[1].at(1, 3) += 0.25f;
    GIANT_CHECK(!f.animation->set_held_pose(arm, std::span<const Mat4>(given).first(1)));
    GIANT_CHECK(f.animation->set_held_pose(arm, given));
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(std::memcmp(a->model.data(), given.data(), given.size() * sizeof(Mat4)) == 0 && a->poses == poses + 1);
    GIANT_CHECK(f.animation->set_held_pose(arm, given));
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(a->poses == poses + 1);
    // Its size on screen is told from where it is drawn when that is given (a ragdoll far from where the scene has it).
    {
        render::View view;
        view.position = {0.0, 1.0, 4.0};
        view.vertical_fov_degrees = 60.0f;
        const DVec3 far_off{2000.0, 0.0, 0.0}, here{0.0, 0.0, 0.0};
        f.animation->set_view(view, 1080);
        f.frame_step(1.0 / 60.0);
        GIANT_CHECK(a->interval == 0.0); // near: every frame
        GIANT_CHECK(f.animation->set_held_pose(arm, given, &far_off));
        f.animation->set_view(view, 1080);
        f.frame_step(1.0 / 60.0);
        GIANT_CHECK(a->interval > 0.1);
        GIANT_CHECK(f.animation->set_held_pose(arm, given, &here));
        f.animation->set_view(view, 1080);
        f.frame_step(1.0 / 60.0);
        GIANT_CHECK(a->interval == 0.0 && a->poses == poses + 1);
    }
    // Its own animation set meanwhile plays underneath: still held.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "hop"}}).ok);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) == a && a->held_pose && std::memcmp(a->model.data(), given.data(), given.size() * sizeof(Mat4)) == 0);
    // Released: its clips pose it again.
    f.animation->release_pose(f.state.scene, *f.meshes, arm);
    GIANT_CHECK(!f.animation->holds_pose(arm) && f.animation->find(arm) == a && !a->held_pose);
    f.frame_step(0.1);
    GIANT_CHECK(std::memcmp(a->model.data(), given.data(), given.size() * sizeof(Mat4)) != 0);
    GIANT_CHECK(!f.animation->set_held_pose(arm, given)); // (held no more)
    // Let go with a fade from a pose: it shows that pose first, its clip's at the end, between them between.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}, {"speed", 0.0}}).ok);
    f.frame_step(0.1);
    const std::vector<Mat4> clips = a->model;
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
    std::vector<Mat4> lay = clips;
    for (Mat4& m : lay) m.at(0, 3) += 0.5f; // (every joint half a metre aside: only the first one's own place changes)
    f.animation->release_pose(f.state.scene, *f.meshes, arm, lay, 1.0f);
    GIANT_CHECK(!a->held_pose && a->rise_left == 1.0f);
    const auto aside = [&](usize j) { return a->model[j].at(0, 3) - clips[j].at(0, 3); };
    f.frame_step(1e-4);
    GIANT_CHECK(std::fabs(aside(0) - 0.5f) < 1e-3f && std::fabs(aside(1) - 0.5f) < 1e-3f);
    f.frame_step(0.5);
    GIANT_CHECK(std::fabs(aside(0) - 0.25f) < 0.01f && std::fabs(aside(1) - 0.25f) < 0.01f); // (eased: half way at half time)
    f.frame_step(0.25);
    GIANT_CHECK(aside(0) > 0.02f && aside(0) < 0.15f);
    f.frame_step(0.3);
    GIANT_CHECK(a->rise_left == 0.0f && std::fabs(aside(0)) < 1e-5f && std::fabs(aside(1)) < 1e-5f);
    const u64 settled = a->poses;
    f.frame_step(0.1);
    GIANT_CHECK(a->poses == settled); // (the fade over, a clip standing still asks no pose)
    // Held again mid-fade, the fade is over; a pose not one a joint, or no time, is a cut.
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
    f.animation->release_pose(f.state.scene, *f.meshes, arm, lay, 1.0f);
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty() && a->rise_left == 0.0f);
    f.animation->release_pose(f.state.scene, *f.meshes, arm, std::span<const Mat4>(lay).first(1), 1.0f);
    GIANT_CHECK(a->rise_left == 0.0f);
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
    f.animation->release_pose(f.state.scene, *f.meshes, arm, lay, 0.0f);
    GIANT_CHECK(a->rise_left == 0.0f);
    // A skeleton hung from a turned, shrunk root (an armature node: Blender's, Mixamo's) fades from the pose given all the same.
    {
        anim::Skeleton& skeleton = const_cast<anim::Skeleton&>(a->skinned->skeleton); // (the test's own file, loaded just now)
        const Mat4 root = skeleton.root;
        skeleton.root = mat4_from_transform({0.1f, 0.2f, 0.3f}, quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.5707963f), {0.5f, 0.5f, 0.5f});
        GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
        f.animation->release_pose(f.state.scene, *f.meshes, arm, lay, 1.0f);
        f.frame_step(1e-4);
        for (usize j = 0; j < lay.size(); ++j) {
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 4; ++col) GIANT_CHECK(std::fabs(a->model[j].at(row, col) - lay[j].at(row, col)) < 2e-3f);
            }
        }
        skeleton.root = root;
        GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, arm).empty());
        f.animation->release_pose(f.state.scene, *f.meshes, arm);
    }
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "hop"}}).ok);
    f.frame_step(0.1);

    // One with nothing to play is animated only while held.
    const world::EntityId bare = f.add_arm(3.0);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(bare) == nullptr && f.animation->animated() == 1);
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, bare).empty());
    GIANT_CHECK(f.animation->find(bare) != nullptr && f.animation->animated() == 2);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(bare) != nullptr && f.animation->holds_pose(bare)); // (kept, with nothing of its own to play)
    f.animation->release_pose(f.state.scene, *f.meshes, bare);
    GIANT_CHECK(f.animation->find(bare) == nullptr && f.animation->animated() == 1);
    // Hidden, the hold goes with its copy. Not a skinned mesh, no room: refused.
    GIANT_CHECK(f.animation->hold_pose(f.state.scene, *f.meshes, bare).empty());
    GIANT_CHECK(f.run("set_entity", {{"id", bare}, {"visible", false}}).ok);
    f.frame_step(0.1);
    GIANT_CHECK(!f.animation->holds_pose(bare) && f.animation->find(bare) == nullptr);
    GIANT_CHECK(!f.animation->hold_pose(f.state.scene, *f.meshes, bare).empty());
    GIANT_CHECK(!f.animation->hold_pose(f.state.scene, *f.meshes, 987654).empty());
    const world::EntityId more = f.add_arm(6.0);
    f.animation->max_animated = 1;
    GIANT_CHECK(!f.animation->hold_pose(f.state.scene, *f.meshes, more).empty() && !f.animation->holds_pose(more));
}

namespace {

// The arm in material "sleeve" and its sword in "steel" (geometry tests), with the arm's morph targets.
std::string two_material_arm_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "two_material_arm.glb";
    geometry::testing::SkinOptions o;
    o.materials = true;
    o.morphs = true;
    const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

} // namespace

GIANT_TEST("mesh parts: a file with two materials is drawn part by part, each with its look, still and animated") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    f.arm = two_material_arm_file();
    const world::EntityId arm = f.add_arm();
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->skinned != nullptr && mesh->skinned->parts().size() == 2);
    if (mesh == nullptr || mesh->parts.size() != 2 || mesh->skinned == nullptr || mesh->skinned->parts().size() != 2) return;
    // Most triangles first: the arm's sleeve, then the sword's steel; the whole is there too.
    GIANT_CHECK(mesh->parts[0].name == "sleeve" && mesh->parts[1].name == "steel" && mesh->parts[1].triangles == 1 &&
                mesh->parts[0].triangles + mesh->parts[1].triangles == mesh->triangles);
    GIANT_CHECK(mesh->id != render::k_no_mesh && mesh->parts[0].id != render::k_no_mesh &&
                mesh->parts[1].id != render::k_no_mesh && mesh->parts[0].id != mesh->parts[1].id);
    GIANT_CHECK(mesh->material && mesh->material->base_color == Vec3(0.2f, 0.4f, 0.6f));
    // Every part has every morph target, by name, in the whole's order.
    const auto& whole = mesh->skinned->clusters().morphs;
    for (const geometry::SkinnedClusterMesh& part : mesh->skinned->parts()) {
        GIANT_CHECK(part.morphs.size() == whole.size());
        for (usize t = 0; t < whole.size() && t < part.morphs.size(); ++t) {
            GIANT_CHECK(part.morphs[t].name == whole[t].name && part.morphs[t].weight == whole[t].weight);
        }
    }
    // The entity took the first part's look for its own; told to be red, its first part is, the sword stays steel.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"base_color", {1.0, 0.0, 0.0}}}).ok);
    f.frame_step(0.0);
    const auto drawn = [&] {
        std::vector<std::pair<render::MeshId, render::Material>> out;
        for (const render::Instance& i : f.frame.instances) {
            if (i.mesh != render::k_no_mesh) out.emplace_back(i.mesh, f.frame.materials[i.material]);
        }
        return out;
    };
    auto now = drawn();
    GIANT_CHECK(now.size() == 2);
    if (now.size() != 2) return;
    GIANT_CHECK(now[0].first == mesh->parts[0].id && now[0].second.base_color == Vec3(1.0f, 0.0f, 0.0f));
    GIANT_CHECK(now[1].first == mesh->parts[1].id && now[1].second.base_color == Vec3(0.8f, 0.8f, 0.8f) &&
                now[1].second.metallic == 1.0f && now[1].second.roughness == 0.25f);

    // Animated: a posed copy of each part, drawn once all are ready, both given the one pose.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    const AnimationState::Animated* a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && a->copy != render::k_no_mesh && a->part_copies.size() == 1);
    if (a == nullptr || a->part_copies.size() != 1) return;
    GIANT_CHECK(f.renderer->skinned(a->copy) && f.renderer->skinned(a->part_copies[0]) && a->copy != a->part_copies[0]);
    for (int i = 0; i < 8 && !f.get(arm)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.get(arm)["drawn"].get<bool>());
    f.frame_step(1.0 / 60.0);
    a = f.animation->find(arm);
    now = drawn();
    GIANT_CHECK(a != nullptr && now.size() == 2);
    if (a == nullptr || now.size() != 2) return;
    GIANT_CHECK(now[0].first == a->copy && now[0].second.base_color == Vec3(1.0f, 0.0f, 0.0f));
    GIANT_CHECK(now[1].first == a->part_copies[0] && now[1].second.base_color == Vec3(0.8f, 0.8f, 0.8f));
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 4); // a source and a copy a part
    GIANT_CHECK(f.meshes->find(f.arm)->skin_sources.size() == 2);
    GIANT_CHECK(f.animation->part_copies().count(arm) == 1);
    // Each part's copy takes the whole's morph targets (the one set of weights fits them all).
    GIANT_CHECK(f.renderer->morph_targets(a->copy) == whole.size() && f.renderer->morph_targets(a->part_copies[0]) == whole.size());

    // A second one shares each part's geometry; stopped, both of its copies leave the renderer.
    const world::EntityId other = f.add_arm(5.0);
    GIANT_CHECK(f.run("set_animation", {{"id", other}, {"clip", "bend"}}).ok);
    for (int i = 0; i < 8 && !f.get(other)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(drawn().size() == 4 && f.renderer->last_stats().skinned_meshes == 6);
    const render::MeshId first = a->copy;
    const render::MeshId second = a->part_copies[0];
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(!f.renderer->skinned(first) && !f.renderer->skinned(second) && f.animation->part_copies().count(arm) == 0);
    now = drawn();
    GIANT_CHECK(now.size() == 4);
    usize rest_parts = 0;
    for (const auto& [id, material] : now) rest_parts += id == mesh->parts[0].id || id == mesh->parts[1].id ? usize{1} : usize{0};
    GIANT_CHECK(rest_parts == 2);
    // The other still animates, with what the first uploaded.
    const AnimationState::Animated* b = f.animation->find(other);
    GIANT_CHECK(b != nullptr && f.renderer->skinned(b->copy) && b->part_copies.size() == 1 &&
                f.renderer->skinned(b->part_copies[0]));
    if (b == nullptr || b->part_copies.size() != 1) return;

    // The file changed to one material while one animates: loaded again, both draw it whole, the
    // parts and their copies gone from the renderer.
    const render::MeshId old_copy = b->copy;
    const render::MeshId old_part_copy = b->part_copies[0];
    const render::MeshId old_parts[2] = {mesh->parts[0].id, mesh->parts[1].id};
    const auto write = [&](bool materials) {
        geometry::testing::SkinOptions o;
        o.materials = materials;
        o.morphs = true;
        const std::vector<u8> bytes = geometry::testing::skinned_arm(o);
        std::ofstream(f.arm, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                     static_cast<std::streamsize>(bytes.size()));
    };
    write(false);
    GIANT_CHECK(f.run("import_mesh", {{"path", f.arm}, {"reload", true}}).ok);
    mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->parts.empty() && mesh->skinned != nullptr && mesh->skinned->parts().empty());
    for (int i = 0; i < 8 && !f.get(other)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    b = f.animation->find(other);
    now = drawn();
    GIANT_CHECK(b != nullptr && now.size() == 2 && f.animation->part_copies().count(other) == 0);
    if (b == nullptr || mesh == nullptr || now.size() != 2) return;
    GIANT_CHECK(b->part_copies.empty() && now[0].first == mesh->id && now[1].first == b->copy);
    // (Mesh ids are used again: the old copies and sources are gone when nothing but the new
    // file's one source and its one copy is skinned.)
    GIANT_CHECK(f.renderer->last_stats().skinned_meshes == 2 && mesh->skin_sources.size() == 1);
    for (const render::MeshId old : {old_copy, old_part_copy}) GIANT_CHECK(old == b->copy || !f.renderer->skinned(old));
    for (const auto& [id, material] : now) GIANT_CHECK(id != old_parts[0] && id != old_parts[1]);
    // And back to two: in parts again, a copy a part.
    write(true);
    GIANT_CHECK(f.run("import_mesh", {{"path", f.arm}, {"reload", true}}).ok);
    mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2);
    for (int i = 0; i < 8 && !f.get(other)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    b = f.animation->find(other);
    now = drawn();
    GIANT_CHECK(b != nullptr && b->part_copies.size() == 1 && now.size() == 4);
    if (b == nullptr || mesh == nullptr || mesh->parts.size() != 2 || b->part_copies.size() != 1 || now.size() != 4) return;
    GIANT_CHECK(now[0].first == mesh->parts[0].id && now[1].first == mesh->parts[1].id && now[2].first == b->copy &&
                now[3].first == b->part_copies[0]);
}

GIANT_TEST("mesh parts: a frame's budget of copies counts every part's") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    f.arm = two_material_arm_file();
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 9; ++i) ids.push_back(f.add_arm(3.0 * i));
    for (const world::EntityId id : ids) f.state.scene.modify(id)->animation.clip = "bend"; // as a loaded scene has them
    GIANT_CHECK(f.animation->copies_per_frame == 4);
    // Two copies a character: a pass over the waiting starts two characters, not four (a step
    // here passes twice, as the editor's frame does: its update, then following the scene).
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->animated() == 4);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->animated() == 8);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->animated() == 9);
}

GIANT_TEST("mesh parts: an entity gives a part a look of its own, by name; the rest stay the file's") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    f.arm = two_material_arm_file();
    const world::EntityId arm = f.add_arm();
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->parts[1].name == "steel");
    if (mesh == nullptr || mesh->parts.size() != 2) return;
    const auto second = [&] { // the second part's material as drawn
        f.frame_step(0.0);
        std::vector<render::Material> out;
        for (const render::Instance& i : f.frame.instances) {
            if (i.mesh != render::k_no_mesh) out.push_back(f.frame.materials[i.material]);
        }
        GIANT_CHECK(out.size() == 2);
        return out.size() == 2 ? out[1] : render::Material{};
    };
    // The entity sways and is drawn from both sides: the file's look for the sword takes both.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"sway", 0.5}, {"two_sided", true}}).ok);
    render::Material steel = second();
    GIANT_CHECK(steel.metallic == 1.0f && steel.sway == 0.5f && steel.two_sided);

    // A look of its own: it starts as the part draws (the file's values, the entity's sides),
    // what is given changes it.
    const auto set = f.run("set_entity", {{"id", arm}, {"parts", {{"steel", {{"base_color", {0.0, 1.0, 0.0}}, {"eye", Json::object()}}}}}});
    GIANT_CHECK(set.ok);
    if (!set.ok) {
        std::fprintf(stderr, "    %s\n", set.error.c_str());
        return;
    }
    GIANT_CHECK(set.value["parts"]["steel"]["roughness"] == 0.25f && set.value["parts"]["steel"]["two_sided"] == true &&
                set.value["parts"]["steel"].contains("eye"));
    steel = second();
    GIANT_CHECK(steel.base_color == Vec3(0.0f, 1.0f, 0.0f) && steel.metallic == 1.0f && steel.roughness == 0.25f &&
                steel.eye_look != render::k_no_eye_look && steel.two_sided);
    // Its surface is now its own; how it bends is always the entity's.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"sway", 1.5}, {"two_sided", false}}).ok);
    steel = second();
    GIANT_CHECK(steel.sway == 1.5f && steel.two_sided);
    // Fields left out keep their value; the entity's own look is untouched.
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"parts", {{"steel", {{"two_sided", false}}}}}}).ok);
    steel = second();
    GIANT_CHECK(!steel.two_sided && steel.base_color == Vec3(0.0f, 1.0f, 0.0f) && steel.eye_look != render::k_no_eye_look);
    GIANT_CHECK(f.state.scene.find(arm)->material.base_color == Vec3(0.2f, 0.4f, 0.6f) && !f.state.scene.find(arm)->material.eye);
    // Undone and done again as one step.
    GIANT_CHECK(f.run("undo", Json::object()).ok);
    GIANT_CHECK(second().two_sided);
    GIANT_CHECK(f.run("redo", Json::object()).ok);
    GIANT_CHECK(!second().two_sided);
    // Saved with the scene.
    {
        world::Scene loaded;
        GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded).has_value());
        GIANT_CHECK(loaded.find(arm) != nullptr && loaded.find(arm)->parts == f.state.scene.find(arm)->parts &&
                    loaded.find(arm)->parts.size() == 1);
    }
    // Animated, the part's copy draws with it too.
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    for (int i = 0; i < 8 && !f.get(arm)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(second().base_color == Vec3(0.0f, 1.0f, 0.0f));

    // What cannot be: the first part (the entity's own look), a name the file lacks, a thing that is no mesh.
    const auto refused = [&](const Json& args, const char* expected) {
        const auto r = f.run("set_entity", args);
        GIANT_CHECK(!r.ok && r.error.find(expected) != std::string::npos);
        if (r.ok || r.error.find(expected) == std::string::npos) std::fprintf(stderr, "    %s\n", r.error.c_str());
    };
    refused({{"id", arm}, {"parts", {{"sleeve", {{"roughness", 0.1}}}}}}, "is the mesh's first part");
    refused({{"id", arm}, {"parts", {{"blade", {{"roughness", 0.1}}}}}}, "has no part named \"blade\"; it has \"sleeve\", \"steel\"");
    refused({{"id", arm}, {"parts", {{"steel", {{"sway", 1.0}}}}}}, "sway");
    GIANT_CHECK(f.state.scene.find(arm)->parts.size() == 1); // (refusals changed nothing)
    // null: the file's look again (under the entity's surface, now one-sided).
    const auto off = f.run("set_entity", {{"id", arm}, {"parts", {{"steel", nullptr}, {"never", nullptr}}}});
    GIANT_CHECK(off.ok && !off.value.contains("parts"));
    steel = second();
    GIANT_CHECK(steel.base_color == Vec3(0.8f, 0.8f, 0.8f) && steel.eye_look == render::k_no_eye_look && !steel.two_sided);
    const auto cube = f.run("create_entity", {{"shape", "cube"}});
    GIANT_CHECK(cube.ok);
    if (cube.ok) refused({{"id", cube.value["id"]}, {"parts", {{"steel", Json::object()}}}}, "only a mesh has parts");
    // Given when made, with the mesh.
    const auto made = f.run("create_entity", {{"mesh", f.arm}, {"parts", {{"steel", {{"metallic", 0.0}}}}}});
    GIANT_CHECK(made.ok && made.value["parts"]["steel"]["metallic"] == 0.0f);
    // Several at once: one that cannot be takes the whole batch back.
    const usize before = f.state.scene.entities().size();
    const auto batch = f.run("create_entities", {{"entities", {{{"mesh", f.arm}, {"parts", {{"steel", {{"roughness", 0.9}}}}}},
                                                               {{"mesh", f.arm}, {"parts", {{"blade", Json::object()}}}}}}});
    GIANT_CHECK(!batch.ok && f.state.scene.entities().size() == before);
    const auto both = f.run("create_entities", {{"entities", {{{"mesh", f.arm}, {"parts", {{"steel", {{"roughness", 0.9}}}}}},
                                                              {{"mesh", f.arm}}}}});
    GIANT_CHECK(both.ok && f.state.scene.entities().size() == before + 2);
    // More looks than an entity keeps, and a kit's piece (which takes none): refused as arguments.
    Json many = Json::object();
    for (int i = 0; i < 33; ++i) many["p" + std::to_string(i)] = nullptr;
    refused({{"id", arm}, {"parts", many}}, "parts: allows at most 32 keys");
    const Json with_parts = {{"mesh", f.arm}, {"parts", {{"steel", Json::object()}}}};
    const auto piece = f.run("create_kit", {{"name", "k"}, {"pieces", Json::array({with_parts})}});
    GIANT_CHECK(!piece.ok && piece.error.find("parts") != std::string::npos);

    // Kept when the shape or the file changes: a name the new file lacks does nothing, and comes
    // back with the file; while not a mesh a look can still be taken off, not given.
    const world::EntityId kept = made.value["id"].get<u64>();
    GIANT_CHECK(f.run("set_entity", {{"id", kept}, {"shape", "cube"}}).ok);
    GIANT_CHECK(f.state.scene.find(kept)->parts.size() == 1);
    GIANT_CHECK(f.run("set_entity", {{"id", kept}, {"shape", "mesh"}}).ok);
    GIANT_CHECK(f.state.scene.find(kept)->parts.size() == 1 && f.state.scene.find(kept)->parts[0].material.metallic == 0.0f);
    GIANT_CHECK(f.run("set_entity", {{"id", kept}, {"shape", "cube"}, {"parts", {{"steel", nullptr}}}}).ok);
    GIANT_CHECK(f.state.scene.find(kept)->parts.empty());
    // A kit made from an entity with looks: its piece draws the file's (said in the command's words).
    GIANT_CHECK(f.state.scene.find(both.value["ids"][0].get<u64>())->parts.size() == 1);
    const auto kit = f.run("create_kit", {{"name", "arms"}, {"from_entities", Json::array({both.value["ids"][0]})}});
    GIANT_CHECK(kit.ok);
    const auto pieces = f.run("get_kit", {{"name", "arms"}});
    GIANT_CHECK(pieces.ok && pieces.value["pieces"].size() == 1 && !pieces.value["pieces"][0].contains("parts"));

    // Another file, of one material: the look is kept and does nothing; back, it draws again.
    for (const world::Entity& e : std::vector<world::Entity>(f.state.scene.entities().begin(), f.state.scene.entities().end())) {
        if (e.id != arm) GIANT_CHECK(f.run("delete_entities", {{"ids", {e.id}}}).ok);
    }
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"parts", {{"steel", {{"base_color", {0.0, 0.0, 1.0}}}}}}}).ok);
    GIANT_CHECK(second().base_color == Vec3(0.0f, 0.0f, 1.0f));
    const std::string plain_arm = arm_file();
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"mesh", plain_arm}}).ok);
    GIANT_CHECK(f.state.scene.find(arm)->parts.size() == 1);
    f.frame_step(0.0);
    usize drawn_whole = 0;
    for (const render::Instance& i : f.frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        ++drawn_whole;
        GIANT_CHECK(f.frame.materials[i.material].base_color != Vec3(0.0f, 0.0f, 1.0f));
    }
    GIANT_CHECK(drawn_whole == 1);
    GIANT_CHECK(f.run("set_entity", {{"id", arm}, {"mesh", f.arm}}).ok);
    GIANT_CHECK(second().base_color == Vec3(0.0f, 0.0f, 1.0f));
}

GIANT_TEST("expression wrinkles: an animated Character Creator face takes a slot, and creases as its shapes move it") {
    Fixture f(true);
    if (f.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_face_editor";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "textures");
    { std::ofstream(dir / "Hero.fbx", std::ios::binary) << testing::face_fbx(); }
    { std::ofstream(dir / "Hero.json", std::ios::binary) << testing::k_face_json; }
    for (const char* file : {"wr_c1.png", "wr_n1.png", "wr_r1.png"}) std::ofstream(dir / "textures" / file, std::ios::binary) << "png";
    f.arm = (dir / "Hero.fbx").generic_string();
    const world::EntityId hero = f.add_arm();
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && mesh->skinned->wrinkles != nullptr);
    if (mesh == nullptr || mesh->skinned == nullptr || mesh->skinned->wrinkles == nullptr) return;
    // (As main, but for the size on screen, which is `scale` here.)
    float scale = 1.0f;
    const auto pose = [&] {
        pose_faces(f.frame, f.state.scene, [&](world::EntityId id, const FaceWrinkles& face) {
            FacePose out;
            const AnimationState::Animated* a = f.animation->find(id);
            if (a != nullptr && a->drawn && a->skinned != nullptr && a->skinned->wrinkles.get() == &face) {
                out.weights = &a->morphs;
                out.scale = scale;
            }
            return out;
        });
    };
    // Standing still (its file's own mesh drawn): no face, and no skin look that names one.
    f.frame_step(0.0);
    pose();
    GIANT_CHECK(f.frame.faces.empty() && f.frame.skin_wrinkles.empty());
    for (const render::SkinLook& look : f.frame.skin_looks) GIANT_CHECK(look.wrinkles == render::k_no_skin_wrinkles);

    // Animated: the head's look names the face's slot, the body's none.
    GIANT_CHECK(f.run("set_animation", {{"id", hero}, {"clip", "Wave"}}).ok);
    for (int i = 0; i < 8 && !f.get(hero)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.get(hero)["drawn"].get<bool>() && f.frame.faces.size() == 1);
    if (f.frame.faces.size() != 1) return;
    GIANT_CHECK(f.frame.faces[0].entity == hero && f.frame.faces[0].wrinkles == mesh->skinned->wrinkles);
    u32 with = 0, without = 0;
    for (const render::Instance& i : f.frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        const u32 look = f.frame.materials[i.material].skin_look;
        GIANT_CHECK(look < f.frame.skin_looks.size());
        if (look >= f.frame.skin_looks.size()) continue;
        (f.frame.skin_looks[look].wrinkles == 0 ? with : without) += 1;
        GIANT_CHECK(f.frame.skin_looks[look].wrinkles == 0 || f.frame.skin_looks[look].wrinkles == render::k_no_skin_wrinkles);
    }
    GIANT_CHECK(with == 1 && without == 1);

    // At rest its grid is empty; with the brow raised, set 1's weights are there, by the rule's weight (a quarter).
    const auto most = [&](u32 shift) {
        u32 out = 0;
        if (f.frame.skin_wrinkles.empty()) return out;
        for (const u32 texel : f.frame.skin_wrinkles[0].weights) out = std::max(out, (texel >> shift) & 0xFFu);
        return out;
    };
    pose();
    GIANT_CHECK(f.frame.skin_wrinkles.size() == 1 && f.frame.skin_wrinkles[0].weights.size() == usize{render::k_wrinkle_grid} * render::k_wrinkle_grid);
    GIANT_CHECK(most(0) == 0 && most(8) == 0 && most(16) == 0);
    GIANT_CHECK(f.run("set_morphs", {{"id", hero}, {"weights", {{"Brow_Raise_In_L", 1.0}}}}).ok);
    f.frame_step(1.0 / 60.0);
    pose();
    GIANT_CHECK(most(0) > 32 && most(0) <= 64 && most(8) == 0 && most(16) == 0 && most(24) == 0);
    GIANT_CHECK(f.run("set_morphs", {{"id", hero}, {"weights", {{"Brow_Raise_In_L", 0.5}}}}).ok);
    f.frame_step(1.0 / 60.0);
    const u32 full = most(0);
    pose();
    GIANT_CHECK(most(0) > 16 && most(0) < full);
    // Small on screen its creases fade out (and its slot stays its own); none under 100 pixels, all from 140.
    const u32 half = most(0);
    scale = 0.5f;
    pose();
    GIANT_CHECK(most(0) > 4 && most(0) < half && f.frame.faces[0].entity == hero);
    scale = 0.0f;
    pose();
    GIANT_CHECK(most(0) == 0 && f.frame.faces[0].entity == hero);
    scale = 1.0f;
    GIANT_CHECK(face_wrinkle_scale(0.0f) == 0.0f && face_wrinkle_scale(100.0f) == 0.0f && face_wrinkle_scale(140.0f) == 1.0f &&
                face_wrinkle_scale(4000.0f) == 1.0f && face_wrinkle_scale(120.0f) == 0.5f &&
                face_wrinkle_scale(std::numeric_limits<float>::quiet_NaN()) == 0.0f);

    // A second of them has a slot of its own; gone, the first's is free again for the next.
    const world::EntityId other = f.add_arm(3.0);
    GIANT_CHECK(f.run("set_animation", {{"id", other}, {"clip", "Wave"}}).ok);
    for (int i = 0; i < 8 && !f.get(other)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    pose();
    GIANT_CHECK(f.frame.faces.size() == 2 && f.frame.faces[1].entity == other && f.frame.skin_wrinkles.size() == 2);
    if (f.frame.skin_wrinkles.size() != 2) return;
    GIANT_CHECK(most(0) > 16 && f.frame.skin_wrinkles[1].weights.size() == f.frame.skin_wrinkles[0].weights.size());
    GIANT_CHECK(std::all_of(f.frame.skin_wrinkles[1].weights.begin(), f.frame.skin_wrinkles[1].weights.end(), [](u32 v) { return v == 0; }));
    GIANT_CHECK(f.run("delete_entities", {{"ids", {hero}}}).ok);
    f.frame_step(1.0 / 60.0);
    pose();
    GIANT_CHECK(f.frame.faces.size() == 2 && f.frame.faces[0].entity == 0 && f.frame.skin_wrinkles[0].weights.empty() &&
                f.frame.faces[1].entity == other);
    const world::EntityId third = f.add_arm(6.0);
    GIANT_CHECK(f.run("set_animation", {{"id", third}, {"clip", "Wave"}}).ok);
    for (int i = 0; i < 8 && !f.get(third)["drawn"].get<bool>(); ++i) f.frame_step(1.0 / 60.0);
    f.frame_step(1.0 / 60.0);
    pose();
    GIANT_CHECK(f.frame.faces.size() == 2 && f.frame.faces[0].entity == third && f.frame.faces[1].entity == other);

    // The wet corners of its eyes stay wet as it creases: in the creases' roughness too, by the same slider.
    if (mesh->parts[1].material->skin) {
        world::Material head = *mesh->parts[1].material;
        head.skin->shine.wet_spots = {{0.0f, 0.0f, 0.25f, 0.25f}};
        for (const float wet : {1.0f, 0.5f}) {
            head.skin->shine.wet = wet;
            f.state.scene.modify(third)->parts = {world::PartLook{mesh->parts[1].name, head}};
            f.frame_step(1.0 / 60.0);
            GIANT_CHECK(f.frame.faces[0].entity == third && f.frame.faces[0].shine.wet_spots == head.skin->shine.wet_spots &&
                        f.frame.faces[0].shine.wet == wet);
        }
        f.state.scene.modify(third)->parts.clear();
        f.frame_step(1.0 / 60.0);
        pose();
        GIANT_CHECK(f.frame.faces[0].entity == third && f.frame.faces[0].shine.wet_spots.empty());
    }

    // One that stops being animated is drawn from the file's mesh again, plain: its slot is given
    // up, and no look drawn names it. (Its skin without relief: with it, it would stand posed.)
    {
        world::Entity* e = f.state.scene.modify(other);
        world::Material head = *mesh->parts[1].material;
        GIANT_CHECK(e->material.skin.has_value() && head.skin.has_value());
        if (!e->material.skin.has_value() || !head.skin.has_value()) return;
        e->material.skin->relief_levels = 0;
        head.skin->relief_levels = 0;
        e->parts = {world::PartLook{mesh->parts[1].name, head}};
    }
    GIANT_CHECK(f.run("set_animation", {{"id", other}, {"clip", ""}}).ok);
    f.frame_step(1.0 / 60.0);
    pose();
    GIANT_CHECK(f.animation->find(other) == nullptr && f.frame.faces.size() == 2 && f.frame.faces[1].entity == 0 &&
                f.frame.faces[0].entity == third);
    u32 named = 0;
    for (const render::Instance& i : f.frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        const u32 look = f.frame.materials[i.material].skin_look;
        if (look < f.frame.skin_looks.size() && f.frame.skin_looks[look].wrinkles != render::k_no_skin_wrinkles) {
            ++named;
            GIANT_CHECK(f.frame.skin_looks[look].wrinkles == 0);
        }
    }
    GIANT_CHECK(named == 1);
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("skin relief: a Character Creator character standing with nothing to play is drawn posed, so relief can refine her skin") {
    // The editor's path to skin relief, as a real import has it: Character Creator skin parts
    // (RLSkin, relief_levels 5 by default) on an entity create_entity made, no clip saved. Relief
    // refines only a skinned mesh's posed vertices (relief_build.slang's cs_pick reads the relief
    // word build_skinned_clusters gives each one); the file's rest-pose parts carry grow
    // directions there instead, so drawn from them nothing was ever refined.
    Fixture f(true);
    if (f.renderer == nullptr) return;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_relief_editor";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "textures");
    { std::ofstream(dir / "Hero.fbx", std::ios::binary) << testing::face_fbx(); }
    { std::ofstream(dir / "Hero.json", std::ios::binary) << testing::k_face_json; }
    f.arm = (dir / "Hero.fbx").generic_string();
    const world::EntityId hero = f.add_arm();
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && mesh->parts.size() == 2 &&
                mesh->skin_sources.size() == 2);
    if (mesh == nullptr || mesh->skinned == nullptr || mesh->parts.size() != 2 || mesh->skin_sources.size() != 2) return;
    const world::Entity* e = f.state.scene.find(hero);
    GIANT_CHECK(e != nullptr && e->animation.clip.empty() && e->material.skin.has_value() &&
                e->material.skin->relief_levels == 5);
    GIANT_CHECK(AnimationState::draws_skin_relief(*e, *mesh));
    for (int i = 0; i < 8 && !f.get(hero).value("drawn", false); ++i) f.frame_step(0.0);
    f.frame_step(0.0); // the cell drawn again with its copies
    const AnimationState::Animated* a = f.animation->find(hero);
    GIANT_CHECK(a != nullptr && a->drawn && a->part_copies.size() == 1 && a->player.main().clip == anim::k_no_clip);
    if (a == nullptr || a->part_copies.size() != 1) return;
    // Both parts drawn from their posed copies (in the rest pose), as skin with relief: opaque,
    // one-sided, a look with levels; every vertex there refinable (k_relief_vertex).
    const std::array<render::MeshId, 2> copies{a->copy, a->part_copies[0]};
    u32 drawn = 0;
    for (const render::Instance& i : f.frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        ++drawn;
        GIANT_CHECK(i.mesh == copies[0] || i.mesh == copies[1]);
        GIANT_CHECK(i.mesh != mesh->parts[0].id && i.mesh != mesh->parts[1].id);
        GIANT_CHECK(f.renderer->skinned(i.mesh));
        const render::Material& m = f.frame.materials[i.material];
        GIANT_CHECK(!m.two_sided && m.alpha_cutoff == 0.0f && !m.glass);
        GIANT_CHECK(m.skin_look < f.frame.skin_looks.size());
        if (m.skin_look >= f.frame.skin_looks.size()) continue;
        GIANT_CHECK(f.frame.skin_looks[m.skin_look].relief_levels == 5);
        const geometry::ClusterMesh* geometry = f.renderer->mesh(i.mesh);
        GIANT_CHECK(geometry != nullptr && geometry->grow.size() == geometry->vertices.size());
        if (geometry == nullptr) continue;
        GIANT_CHECK(std::all_of(geometry->grow.begin(), geometry->grow.end(), [](u32 w) {
            return (w & geometry::k_relief_vertex) != 0u && (w >> 24) == 0u;
        }));
    }
    GIANT_CHECK(drawn == 2);
    // What relief needs of it is above: posed copies whose vertices carry relief words, and skin
    // the renderer refines (one-sided, not cut out, not glass, levels). The renderer's own say
    // (data.relief) is seen only as its passes running, so that is taken with and without the
    // setting: they run for this frame's skin only when it is on.
    render::FrameInput input;
    input.view.position = {0.0, 1.0, 1.0};
    input.instances = f.frame.instances;
    input.cells = f.frame.cells;
    input.materials = f.frame.materials;
    input.skin_looks = f.frame.skin_looks;
    const auto relief_passes = [&] {
        u32 n = 0;
        for (const rhi::GpuTiming& t : f.device->gpu_timings()) n += t.name == std::string("skin relief") ? 1u : 0u;
        return n;
    };
    const auto render_frames = [&] {
        for (int i = 0; i < 3; ++i) {
            rhi::CommandList* cmd = f.device->begin_frame(nullptr);
            f.renderer->render(*cmd, f.target, input);
            f.device->end_frame();
        }
    };
    input.settings.skin_relief = false;
    render_frames();
    GIANT_CHECK(relief_passes() == 0);
    input.settings.skin_relief = true;
    render_frames();
    GIANT_CHECK(relief_passes() >= 1);
    // Its looks without relief (the entity's and the head part's own, levels 0): it stands in
    // the file's rest-pose mesh again, as any skinned file with nothing to play.
    world::Material flat = e->material;
    flat.skin->relief_levels = 0;
    world::Material head = *mesh->parts[1].material;
    GIANT_CHECK(head.skin.has_value());
    if (!head.skin.has_value()) return;
    head.skin->relief_levels = 0;
    world::Entity* changed = f.state.scene.modify(hero);
    changed->material = flat;
    changed->parts = {world::PartLook{mesh->parts[1].name, head}};
    GIANT_CHECK(!AnimationState::draws_skin_relief(*changed, *mesh));
    f.frame_step(0.0);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(hero) == nullptr);
    for (const render::Instance& i : f.frame.instances) {
        if (i.mesh != render::k_no_mesh) GIANT_CHECK(i.mesh == mesh->parts[0].id || i.mesh == mesh->parts[1].id);
    }
    std::filesystem::remove_all(dir, ec);
}

namespace {

// The arm's entity given skin with relief (levels 5, the default), as a Character Creator
// import's skin has it: draws_skin_relief.
void give_relief_skin(Fixture& f, world::EntityId id) {
    world::Entity* e = f.state.scene.modify(id);
    GIANT_CHECK(e != nullptr);
    if (e != nullptr) e->material.skin = world::SkinLook{};
}

} // namespace

GIANT_TEST("skin relief: one posed for relief alone stands in the file's mesh again when relief is off, or far") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    give_relief_skin(f, arm);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && mesh->skinned->rest_radius > 0.0f);
    if (mesh == nullptr || mesh->skinned == nullptr) return;
    GIANT_CHECK(AnimationState::draws_skin_relief(*f.state.scene.find(arm), *mesh));
    f.frame_step(0.0);
    const AnimationState::Animated* posed = f.animation->find(arm);
    GIANT_CHECK(posed != nullptr && f.animation->relief_wanted(arm) && posed->player.main().clip == anim::k_no_clip);
    // Relief off (the setting, or GPU culling, which it needs): not posed for it.
    GIANT_CHECK(f.run("set_render_settings", {{"skin_relief", false}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) == nullptr && !f.animation->relief_wanted(arm) && f.animation->frozen() == 0 &&
                f.animation->waiting() == 0);
    GIANT_CHECK(f.get(arm)["why"].get<std::string>().find("relief does not run or it is too far") != std::string::npos);
    GIANT_CHECK(f.run("set_render_settings", {{"skin_relief", true}, {"gpu_culling", false}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) == nullptr);
    GIANT_CHECK(f.run("set_render_settings", {{"gpu_culling", true}}).ok);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) != nullptr);
    // By its size on screen (its rest sphere's radius), with room between coming and going.
    render::View view;
    view.vertical_fov_degrees = 60.0f;
    const double per_unit = 0.5 / std::tan(30.0 * 0.017453292519943295) * 1080.0;
    const double r = mesh->skinned->rest_radius;
    const auto at_pixels = [&](double px) {
        view.position = {0.0, 0.0, r + r * per_unit / px};
        f.animation->set_view(view, 1080);
        f.frame_step(1.0 / 60.0);
        return f.animation->find(arm) != nullptr;
    };
    GIANT_CHECK(at_pixels(400.0));
    GIANT_CHECK(at_pixels(AnimationState::k_relief_far_pixels * 1.1)); // (between: as it was)
    GIANT_CHECK(!at_pixels(AnimationState::k_relief_far_pixels * 0.9));
    GIANT_CHECK(!f.animation->relief_wanted(arm) && f.animation->frozen() == 0);
    GIANT_CHECK(!at_pixels(AnimationState::k_relief_near_pixels * 0.9)); // (between: as it was)
    GIANT_CHECK(at_pixels(AnimationState::k_relief_near_pixels * 1.1));
    // One with a clip is animated however far (relief has nothing to do with it).
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    GIANT_CHECK(at_pixels(5.0));
}

GIANT_TEST("skin relief: one with a clip to play takes a place ahead of those posed for relief alone") {
    Fixture f;
    f.animation->max_animated = 2;
    const world::EntityId first = f.add_arm(0.0);
    const world::EntityId second = f.add_arm(2.0);
    give_relief_skin(f, first);
    give_relief_skin(f, second);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(first) != nullptr && f.animation->find(second) != nullptr);
    // A later one with nothing but relief waits; one with a clip takes the highest id's place.
    const world::EntityId standing = f.add_arm(4.0);
    give_relief_skin(f, standing);
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(standing) == nullptr && f.animation->frozen() == 1);
    GIANT_CHECK(f.get(standing)["why"].get<std::string>().find("those with something to play first") != std::string::npos);
    const world::EntityId player = f.add_arm(6.0);
    GIANT_CHECK(f.run("set_animation", {{"id", player}, {"clip", "bend"}}).ok);
    f.frame_step(1.0 / 60.0);
    const AnimationState::Animated* playing = f.animation->find(player);
    GIANT_CHECK(playing != nullptr && playing->player.main().clip != anim::k_no_clip);
    GIANT_CHECK(f.animation->find(first) != nullptr && f.animation->find(second) == nullptr &&
                f.animation->animated() == 2 && f.animation->frozen() == 2);
    // Those posed for relief do not take places from each other, nor from it.
    for (int i = 0; i < 3; ++i) f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.animation->find(player) == playing && f.animation->find(first) != nullptr &&
                f.animation->find(second) == nullptr && f.animation->find(standing) == nullptr);
    // A place let go goes to one posed for relief, the lowest id waiting.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {first}}}).ok);
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.animation->find(second) != nullptr && f.animation->find(standing) == nullptr);
}

GIANT_TEST("skin relief: one whose clip goes, or whose file cannot be matched, stays posed for its skin") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    give_relief_skin(f, arm);
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    f.frame_step(1.0 / 60.0);
    const AnimationState::Animated* a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && a->player.main().clip != anim::k_no_clip);
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}}).ok);
    f.frame_step(1.0 / 60.0);
    GIANT_CHECK(f.animation->find(arm) == a && a->player.main().clip == anim::k_no_clip); // the same copy, at rest
    // Matched among its clips, which this file cannot be (no hips or feet): kept, not dropped
    // and wanted again with each change.
    f.animation->hold_builds(true);
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", ""}, {"matched", {"*"}}}).ok);
    f.animation->finish_motions();
    f.frame_step(0.1);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) == a && std::string(AnimationState::motion_state(*a)) == "problem" &&
                !a->matching);
    GIANT_CHECK(f.animation->frozen() == 0 && f.animation->waiting() == 0);
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) == a);
    // Without relief skin, as before: no place.
    world::Entity* e = f.state.scene.modify(arm);
    if (e != nullptr) e->material.skin.reset();
    f.frame_step(0.1);
    GIANT_CHECK(f.animation->find(arm) == nullptr && f.animation->frozen() == 0);
}

GIANT_TEST("skin relief: skin the renderer does not refine (two-sided, cut out, glass) does not pose one") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    give_relief_skin(f, arm);
    const MeshLibrary::Mesh* mesh = f.meshes->find(f.arm);
    GIANT_CHECK(mesh != nullptr);
    if (mesh == nullptr) return;
    world::Entity e = *f.state.scene.find(arm);
    GIANT_CHECK(AnimationState::draws_skin_relief(e, *mesh));
    e.material.two_sided = true;
    GIANT_CHECK(!AnimationState::draws_skin_relief(e, *mesh));
    e.material.two_sided = false;
    e.material.alpha_cutoff = 0.5f;
    GIANT_CHECK(!AnimationState::draws_skin_relief(e, *mesh));
    e.material.alpha_cutoff = 0.0f;
    e.material.glass = true;
    GIANT_CHECK(!AnimationState::draws_skin_relief(e, *mesh));
    e.material.glass = false;
    e.material.skin->relief_levels = 0;
    GIANT_CHECK(!AnimationState::draws_skin_relief(e, *mesh));
    f.state.scene.modify(arm)->material.two_sided = true;
    f.frame_step(0.0);
    GIANT_CHECK(f.animation->find(arm) == nullptr);
}

namespace {

// `bytes` written to the animation tests' folder as `name`: its path.
std::string written(const char* name, const std::vector<u8>& bytes) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / name;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

// A .glb with every `from` in its JSON made `to` (the walker's joints named another rig's way).
std::vector<u8> renamed(const std::vector<u8>& glb, const std::vector<std::pair<std::string, std::string>>& names) {
    const auto u32_at = [&glb](usize at) {
        u32 v = 0;
        std::memcpy(&v, glb.data() + at, 4);
        return v;
    };
    const u32 json_bytes = u32_at(12);
    std::string json(reinterpret_cast<const char*>(glb.data()) + 20, json_bytes);
    for (const auto& [from, to] : names) {
        for (usize at = json.find(from); at != std::string::npos; at = json.find(from, at + to.size())) json.replace(at, from.size(), to);
    }
    while (!json.empty() && json.back() == ' ') json.pop_back();
    const usize bin_at = 20 + json_bytes;
    const std::vector<u8> bin(glb.begin() + static_cast<std::ptrdiff_t>(bin_at + 8),
                              glb.begin() + static_cast<std::ptrdiff_t>(bin_at + 8 + u32_at(bin_at)));
    return geometry::testing::make_glb(json, bin);
}

// The walker with Character Creator's joint names.
std::vector<u8> cc_walker() {
    return renamed(geometry::testing::skinned_walker(),
                   {{"\"Hips\"", "\"CC_Base_Hip\""}, {"\"LeftFoot\"", "\"CC_Base_L_Foot\""}, {"\"RightFoot\"", "\"CC_Base_R_Foot\""}});
}

const Json* clip_named(const Json& clips, const char* name) {
    for (const Json& c : clips) {
        if (c["name"] == name) return &c;
    }
    return nullptr;
}

} // namespace

GIANT_TEST("character animations: a file's clips are added to a character by joint name, undoably, and listed with their file") {
    Fixture f;
    const std::string motion = MeshLibrary::normalize(written("arm wave.glb", geometry::testing::arm_motion("wave")));
    const std::string bend = MeshLibrary::normalize(written("arm bend.glb", geometry::testing::arm_motion("bend")));
    const std::string foreign = written("other rig.glb", geometry::testing::arm_motion("wave", "mixamorig:"));
    const std::string arm = MeshLibrary::normalize(f.arm);
    const world::EntityId id = f.add_arm();

    const auto added = f.run("add_animations", {{"path", f.arm}, {"files", {motion, bend}}});
    GIANT_CHECK(added.ok);
    if (!added.ok) {
        std::fprintf(stderr, "    %s\n", added.error.c_str());
        return;
    }
    GIANT_CHECK(added.value["files"] == Json({motion, bend}));
    // The hand's channel has no joint to go to: dropped and said.
    const Json& wave = added.value["added"][0];
    GIANT_CHECK(wave["file"] == motion && wave["clips"] == Json({"wave"}) && wave["dropped_channels"].get<u32>() == 1 &&
                wave["warnings"].size() == 1);
    // A name the character has already ("bend") takes its file's.
    GIANT_CHECK(added.value["added"][1]["clips"] == Json({"bend (arm bend)"}));
    const Json& clips = added.value["clips"];
    GIANT_CHECK(clips.size() == 5 && !clips[0].contains("file") && clip_named(clips, "wave") != nullptr &&
                (*clip_named(clips, "wave"))["file"] == motion && (*clip_named(clips, "bend (arm bend)"))["file"] == bend);
    // The scene keeps the list, saved as text by the character's path.
    GIANT_CHECK(f.state.scene.character_animations() == (std::vector<world::CharacterAnimations>{{arm, {motion, bend}}}));
    const std::string text = world::save_scene(f.state.scene);
    GIANT_CHECK(text.find("\"character_animations\"") != std::string::npos);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded).has_value() && loaded.character_animations() == f.state.scene.character_animations());

    // An entity drawing it plays the added clip, its elbow turned a quarter about z as the file has it.
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    f.frame_step(1.0);
    const Json played = f.get(id);
    GIANT_CHECK(played["main"]["clip"] == "wave");
    const MeshLibrary::Skinned& s = *f.meshes->find(f.arm)->skinned;
    const std::shared_ptr<const MeshLibrary::SkinnedBody> body = s.body;
    const auto elbow = std::find(s.skeleton.names.begin(), s.skeleton.names.end(), "elbow");
    const AnimationState::Animated* a = f.animation->find(id);
    GIANT_CHECK(elbow != s.skeleton.names.end() && a != nullptr);
    if (elbow != s.skeleton.names.end() && a != nullptr) {
        const Quat& turned = a->local[static_cast<usize>(elbow - s.skeleton.names.begin())].rotation;
        GIANT_CHECK(near(std::fabs(turned.z), std::sqrt(0.5)) && near(std::fabs(turned.w), std::sqrt(0.5)) &&
                    near(turned.x, 0.0) && near(turned.y, 0.0));
    }
    const auto listed = f.run("list_animations", {{"id", id}});
    GIANT_CHECK(listed.ok && listed.value["animation_files"].size() == 2 && listed.value["clips"].size() == 5 &&
                listed.value["animation_files"][0]["file"] == motion);

    // Adding one listed already changes nothing; one of another rig, or a file that is no animation, is refused.
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {motion}}}).ok);
    GIANT_CHECK(f.state.scene.character_animations()[0].files.size() == 2);
    const auto other = f.run("add_animations", {{"path", f.arm}, {"files", {foreign}}});
    GIANT_CHECK(!other.ok && other.error.find("is not an animation of") != std::string::npos);
    const auto none = f.run("add_animations", {{"path", f.arm}, {"files", {ball_file()}}});
    GIANT_CHECK(!none.ok);
    const auto flat = f.run("add_animations", {{"path", ball_file()}, {"files", {motion}}}); // not skinned
    GIANT_CHECK(!flat.ok && flat.error == MeshLibrary::not_skinned(MeshLibrary::normalize(ball_file())));
    GIANT_CHECK(!f.run("add_animations", {{"path", f.arm}, {"files", {f.arm}}}).ok); // itself
    GIANT_CHECK(f.state.scene.character_animations()[0].files.size() == 2);

    // Undone, the clips go (the entity's clip with them: it stands); redone, they come back.
    GIANT_CHECK(f.commands.undo()); // set_animation
    GIANT_CHECK(f.commands.undo()); // add_animations
    GIANT_CHECK(f.state.scene.character_animations().empty());
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->clips.size() == 3);
    f.frame_step(0.1);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("wave") == 3);

    // Taken off one by one, or all at once.
    const auto removed = f.run("remove_animations", {{"path", f.arm}, {"files", {motion}}});
    GIANT_CHECK(removed.ok && removed.value["files"] == Json({bend}) && removed.value["clips"].size() == 4);
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("wave") == anim::k_no_clip);
    GIANT_CHECK(!f.run("remove_animations", {{"path", f.arm}, {"files", {motion}}}).ok); // not on its list
    GIANT_CHECK(f.run("remove_animations", {{"path", f.arm}}).ok);
    GIANT_CHECK(f.state.scene.character_animations().empty() && f.meshes->find(f.arm)->skinned->clips.size() == 3);
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("bend (arm bend)") == 3);
    // A character given new clips shares its body (clusters, parts) with the one it had: only its
    // skeleton and clips are copied.
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->body == body);
}

GIANT_TEST("character animations: an added clip keeps its name when another file is taken off") {
    // Two files with a "walk" each: the first keeps the name, the second's takes its file's. An
    // entity set to the second's plays it still once the first is taken off.
    Fixture f;
    const std::string first = MeshLibrary::normalize(written("walk_01.glb", geometry::testing::arm_motion("walk")));
    const std::string second = MeshLibrary::normalize(written("walk_02.glb", geometry::testing::arm_motion("walk")));
    const world::EntityId id = f.add_arm();
    const auto added = f.run("add_animations", {{"path", f.arm}, {"files", {first, second}}});
    GIANT_CHECK(added.ok && added.value["added"][0]["clips"] == Json({"walk"}) &&
                added.value["added"][1]["clips"] == Json({"walk (walk_02)"}));
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "walk (walk_02)"}}).ok);
    f.frame_step(0.1);
    GIANT_CHECK(f.run("remove_animations", {{"path", f.arm}, {"files", {first}}}).ok);
    const MeshLibrary::Skinned& s = *f.meshes->find(f.arm)->skinned;
    const u32 found = s.find_clip("walk (walk_02)");
    GIANT_CHECK(found != anim::k_no_clip && s.clip_file(found) == second);
    f.frame_step(0.1);
    const Json playing = f.get(id);
    GIANT_CHECK(f.state.scene.find(id)->animation.clip == "walk (walk_02)" && playing["main"].is_object());
    // The first file added again (after it now): the names change, each clip still answers to its own.
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {first}}}).ok);
    const MeshLibrary::Skinned& again = *f.meshes->find(f.arm)->skinned;
    GIANT_CHECK(again.clip_file(again.find_clip("walk (walk_02)")) == second &&
                again.clip_file(again.find_clip("walk (walk_01)")) == first);
}

GIANT_TEST("character animations: a file sharing only a name like Armature with the character is refused") {
    // The arm with its shoulder named "Armature"; a file whose bones are another rig's under an
    // "Armature" of its own. Every channel it has would be dropped: refused, and nothing changes.
    Fixture f;
    f.arm = written("armature arm.glb", renamed(geometry::testing::skinned_arm(), {{"\"shoulder\"", "\"Armature\""}}));
    const std::string other =
        written("armature motion.glb", renamed(geometry::testing::arm_motion("wave", "rig:"), {{"\"rig:shoulder\"", "\"Armature\""}}));
    const auto refused = f.run("add_animations", {{"path", f.arm}, {"files", {other}}});
    GIANT_CHECK(!refused.ok && refused.error.find("is not an animation of") != std::string::npos);
    GIANT_CHECK(f.state.scene.character_animations().empty() && f.meshes->find(f.arm)->skinned->clips.size() == 3);
    // The arm's own rig under the same "Armature" is taken.
    const std::string own =
        written("armature own motion.glb", renamed(geometry::testing::arm_motion("wave"), {{"\"shoulder\"", "\"Armature\""}}));
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {own}}}).ok);
}

GIANT_TEST("character animations: another rig's clips, other names and a T pose, play on a Character Creator woman") {
    Fixture f;
    f.arm = written("cc woman.glb", geometry::testing::skinned_creator_reacher());
    const std::string moves = written("mixamo moves.glb", geometry::testing::skinned_reacher());
    const auto added = f.run("add_animations", {{"path", f.arm}, {"files", {moves}}});
    GIANT_CHECK(added.ok && added.value["added"][0]["by_body"] == true && added.value["added"][0]["clips"].size() == 2);
    const auto& woman = *f.meshes->find(f.arm)->skinned;
    const u32 raise = woman.find_clip("raise (mixamo moves)");
    GIANT_CHECK(raise < woman.clips.size());
    if (raise >= woman.clips.size()) return;
    // Her arm is raised 60 degrees over level, from her A pose as from the file's T; the other is out level.
    std::vector<anim::JointTransform> local(woman.skeleton.size());
    std::vector<Mat4> model(woman.skeleton.size());
    anim::sample(woman.skeleton, woman.clips[raise], 0.5f, local);
    anim::model_matrices(woman.skeleton, local, model);
    const auto way = [&](const char* from, const char* to) {
        const auto at = [&](const char* name) {
            const auto& names = woman.skeleton.names;
            const Mat4& m = model[static_cast<usize>(std::find(names.begin(), names.end(), name) - names.begin())];
            return Vec3{m.at(0, 3), m.at(1, 3), m.at(2, 3)};
        };
        return normalize_or_zero(at(to) - at(from));
    };
    GIANT_CHECK(dot(way("CC_Base_L_Upperarm", "CC_Base_L_Forearm"), Vec3{0.5f, 0.8660254f, 0.0f}) > 0.999f);
    GIANT_CHECK(dot(way("CC_Base_L_Forearm", "CC_Base_L_Hand"), Vec3{0.5f, 0.8660254f, 0.0f}) > 0.999f);
    GIANT_CHECK(dot(way("CC_Base_R_Upperarm", "CC_Base_R_Forearm"), Vec3{-1.0f, 0.0f, 0.0f}) > 0.999f);
    // It plays as her own do, comes back on a reload.
    const world::EntityId id = f.add_arm();
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "raise (mixamo moves)"}}).ok);
    GIANT_CHECK(f.run("import_mesh", {{"path", f.arm}, {"reload", true}}).ok);
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("raise (mixamo moves)") < f.meshes->find(f.arm)->skinned->clips.size());
    const auto listed = f.run("list_animations", {{"path", f.arm}});
    GIANT_CHECK(listed.ok && listed.value["animation_files"][0]["by_body"] == true);
    // Her own rig's file goes by name.
    const std::string own = written("cc woman moves.glb", geometry::testing::skinned_creator_reacher());
    const auto by_name = f.run("add_animations", {{"path", f.arm}, {"files", {own}}});
    GIANT_CHECK(by_name.ok && by_name.value["added"][1]["by_body"] == false && by_name.value["added"][1]["dropped_channels"] == 0);
}

GIANT_TEST("character animations: a file whose clips none fit is refused, and nothing changes") {
    // The arm with as many clips as a character may have: an added file could give none.
    Fixture f;
    geometry::testing::SkinOptions full;
    full.clip_copies = anim::k_max_clips - 3;
    f.arm = written("full arm.glb", geometry::testing::skinned_arm(full));
    const std::string motion = written("full arm wave.glb", geometry::testing::arm_motion("wave"));
    const auto refused = f.run("add_animations", {{"path", f.arm}, {"files", {motion}}});
    GIANT_CHECK(!refused.ok && refused.error.find("none of its clips") != std::string::npos);
    GIANT_CHECK(f.state.scene.character_animations().empty() &&
                f.meshes->find(f.arm)->skinned->clips.size() == anim::k_max_clips);
    GIANT_CHECK(!f.commands.undo()); // nothing was done to undo
}

GIANT_TEST("character animations: a file is kept once added (undo and redo read nothing), never when refused") {
    Fixture f;
    const std::string motion = MeshLibrary::normalize(written("kept wave.glb", geometry::testing::arm_motion("wave")));
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {motion}}}).ok);
    // The file spoiled on disk: undone and redone, the clip comes back as read.
    written("kept wave.glb", {1, 2, 3});
    GIANT_CHECK(f.commands.undo() && f.meshes->find(f.arm)->skinned->find_clip("wave") == anim::k_no_clip);
    GIANT_CHECK(f.commands.redo() && f.meshes->find(f.arm)->skinned->find_clip("wave") == 3);
    GIANT_CHECK(f.run("remove_animations", {{"path", f.arm}}).ok);
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {motion}}}).ok); // (kept, though no list names it)
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("wave") == 3);
    // A file refused is not kept: put right on disk, it is read again and taken.
    const std::string later = MeshLibrary::normalize(written("later wave.glb", geometry::testing::arm_motion("wave", "rig:")));
    GIANT_CHECK(!f.run("add_animations", {{"path", f.arm}, {"files", {later}}}).ok);
    written("later wave.glb", geometry::testing::arm_motion("later"));
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {later}}}).ok);
    GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("later") != anim::k_no_clip);
}

GIANT_TEST("character animations: a joint named twice in a file: the first is used, the rest said in the warning") {
    // The arm's motion with its hand named "elbow" too: the second elbow's channel is left out.
    Fixture f;
    const std::string twice = written("twice wave.glb", renamed(geometry::testing::arm_motion("wave"), {{"\"hand\"", "\"elbow\""}}));
    const auto added = f.run("add_animations", {{"path", f.arm}, {"files", {twice}}});
    GIANT_CHECK(added.ok);
    if (!added.ok) return;
    const Json& report = added.value["added"][0];
    GIANT_CHECK(report["dropped_channels"].get<u32>() == 1 && report["warnings"].size() == 1 &&
                report["warnings"][0].get<std::string>().find("named as one before them") != std::string::npos);
    // The elbow turns as the first "elbow" has it.
    const MeshLibrary::Skinned& s = *f.meshes->find(f.arm)->skinned;
    std::vector<anim::JointTransform> pose(s.skeleton.size());
    anim::sample(s.skeleton, s.clips[s.find_clip("wave")], 1.0f, pose);
    const usize elbow = static_cast<usize>(std::find(s.skeleton.names.begin(), s.skeleton.names.end(), "elbow") - s.skeleton.names.begin());
    GIANT_CHECK(elbow < pose.size() && near(std::fabs(pose[elbow].rotation.z), std::sqrt(0.5)));
}

GIANT_TEST("character animations: reloading the file or the character reads it again; a loaded scene brings them back") {
    const std::string motion = MeshLibrary::normalize(written("arm moves.glb", geometry::testing::arm_motion("wave")));
    const std::filesystem::path saved = std::filesystem::temp_directory_path() / "giant_animation_tests" / "with moves.scene.json";
    {
        Fixture f;
        GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {motion}}}).ok);
        // A second character (the arm again, by another name) with the same file.
        const std::string twin = MeshLibrary::normalize(written("arm twin.glb", geometry::testing::skinned_arm()));
        GIANT_CHECK(f.run("add_animations", {{"path", twin}, {"files", {motion}}}).ok);
        // The file edited (its clip renamed): reloaded, the characters have the new clip without being imported again.
        written("arm moves.glb", geometry::testing::arm_motion("wave better"));
        const auto again = f.run("import_mesh", {{"path", motion}, {"reload", true}});
        GIANT_CHECK(again.ok && again.value["animation_file"].get<bool>() &&
                    again.value["characters"] == Json({twin, MeshLibrary::normalize(f.arm)})); // (by path)
        const MeshLibrary::Skinned* s = f.meshes->find(f.arm)->skinned.get();
        GIANT_CHECK(s->find_clip("wave better") == 3 && s->find_clip("wave") == anim::k_no_clip);
        GIANT_CHECK(f.meshes->find(twin)->skinned->find_clip("wave better") == 3);
        // The character reloaded reads its animation files again too, and the other character
        // sharing the file is given it as read now.
        written("arm moves.glb", geometry::testing::arm_motion("wave best"));
        GIANT_CHECK(f.run("import_mesh", {{"path", f.arm}, {"reload", true}}).ok);
        s = f.meshes->find(f.arm)->skinned.get();
        GIANT_CHECK(s->clips.size() == 4 && s->find_clip("wave best") == 3 && s->clip_file(3) == motion);
        GIANT_CHECK(f.meshes->find(twin)->skinned->find_clip("wave best") == 3 &&
                    f.meshes->find(twin)->skinned->find_clip("wave better") == anim::k_no_clip);
        // A file gone bad: the reload says so, and what was read stays.
        written("arm moves.glb", {1, 2, 3});
        GIANT_CHECK(!f.run("import_mesh", {{"path", motion}, {"reload", true}}).ok);
        GIANT_CHECK(f.meshes->find(f.arm)->skinned->find_clip("wave best") == 3);
        written("arm moves.glb", geometry::testing::arm_motion("wave best"));
        GIANT_CHECK(f.run("save_scene", {{"path", saved.generic_string()}}).ok);
    }
    // Another editor: the scene loaded, the character comes with its clips.
    Fixture g;
    GIANT_CHECK(g.run("load_scene", {{"path", saved.generic_string()}}).ok);
    const auto listed = g.run("list_animations", {{"path", g.arm}});
    GIANT_CHECK(listed.ok && listed.value["clips"].size() == 4 && clip_named(listed.value["clips"], "wave best") != nullptr);
    std::filesystem::remove(saved);
}

GIANT_TEST("character animations: a world saved and opened again brings its characters' animation files") {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "giant_animation_tests" / "animated world";
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    const std::string motion = MeshLibrary::normalize(written("world wave.glb", geometry::testing::arm_motion("wave")));
    const std::string bend = MeshLibrary::normalize(written("world bend.glb", geometry::testing::arm_motion("lean")));
    {
        Fixture f;
        WorldStreaming streaming;
        f.state.world = &streaming;
        f.add_arm();
        GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {motion}}}).ok);
        GIANT_CHECK(f.run("save_world", {{"folder", folder.generic_string()}}).ok);
        // A change to the list is an unsaved change of the world's, saved with it.
        GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {bend}}}).ok);
        GIANT_CHECK(streaming.unsaved_settings(f.state.scene));
        GIANT_CHECK(f.run("save_world").ok && !streaming.unsaved_settings(f.state.scene));
        f.state.world = nullptr;
    }
    Fixture g;
    WorldStreaming streaming;
    g.state.world = &streaming;
    GIANT_CHECK(g.run("open_world", {{"folder", folder.generic_string()}}).ok);
    GIANT_CHECK(g.state.scene.character_animations() ==
                (std::vector<world::CharacterAnimations>{{MeshLibrary::normalize(g.arm), {motion, bend}}}));
    const MeshLibrary::Mesh* arm = g.meshes->find(g.arm);
    GIANT_CHECK(arm != nullptr && arm->skinned != nullptr && arm->skinned->find_clip("wave") == 3 &&
                arm->skinned->find_clip("lean") == 4);
    g.state.world = nullptr;
    std::filesystem::remove_all(folder, ec);
}

GIANT_TEST("character animations: an FBX of motions alone lands in the character's own units") {
    // The strip (centimetres, Z up) with its root bone named "Hips", and its skeleton's "Reach"
    // exported alone: the hips from 100 to 150 cm. The hips' travel is kept (at no height to scale
    // by), in her metres.
    Fixture f;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_animation_tests";
    std::filesystem::create_directories(dir);
    using geometry::testing::fbx_with;
    { std::ofstream(dir / "Strip.fbx", std::ios::binary) << fbx_with(geometry::testing::skinned_strip_fbx(), "Model::Tip", "Model::Hips"); }
    { std::ofstream(dir / "Strip Reach.fbx", std::ios::binary) << fbx_with(geometry::testing::strip_motion_fbx(), "Model::Tip", "Model::Hips"); }
    const std::string strip = (dir / "Strip.fbx").generic_string();
    const auto added = f.run("add_animations", {{"path", strip}, {"files", {(dir / "Strip Reach.fbx").generic_string()}}});
    GIANT_CHECK(added.ok);
    if (!added.ok) {
        std::fprintf(stderr, "    %s\n", added.error.c_str());
        return;
    }
    const MeshLibrary::Skinned& s = *f.meshes->find(strip)->skinned;
    const u32 reach = s.find_clip("Reach");
    GIANT_CHECK(reach == 2 && s.clips.size() == 3);
    if (reach != 2) return;
    std::vector<anim::JointTransform> local(s.skeleton.size());
    anim::sample(s.skeleton, s.clips[reach], 1.0f, local);
    GIANT_CHECK(std::fabs(local[1].translation.x - 1.5f) < 1e-3f && std::fabs(local[1].translation.y) < 1e-3f &&
                std::fabs(s.skeleton.rest[1].translation.x - 1.0f) < 1e-4f);
}

GIANT_TEST("character animations: Character Creator's rig is matched and puts its feet down, its clips from another file") {
    // The walker with Character Creator's joint names, its clips in a file of their own too (named
    // with the file's, as the walker has its own of the same names).
    const std::string walker = written("cc walker.glb", cc_walker());
    const std::string moves = written("cc walker moves.glb", cc_walker());
    {
        Fixture f;
        f.arm = walker;
        const MeshLibrary::Loaded loaded = f.meshes->load(f.arm);
        GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->skinned != nullptr);
        if (loaded.mesh == nullptr || loaded.mesh->skinned == nullptr) return;
        GIANT_CHECK(anim::find_motion_joints(loaded.mesh->skinned->skeleton).found());
        GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {moves}}}).ok);
        const world::EntityId id = f.add_arm();
        GIANT_CHECK(f.run("set_animation", {{"id", id},
                                            {"clip", "idle (cc walker moves)"},
                                            {"matched", {"idle (cc walker moves)", "walk (cc walker moves)", "run (cc walker moves)"}}})
                        .ok);
        f.animation->finish_motions();
        f.frame_step(1.0 / 30.0);
        const Json a = f.get(id);
        GIANT_CHECK(a["matching"]["state"] == "matching" && !a["matching"].contains("problem") &&
                    a["matching"]["clip"] == "idle (cc walker moves)");
    }
    // Grown, its left foot lifted by its wave and put down: a footfall, the foot found by its CC_Base
    // name. (Its own wave: an added clip keeps her build, and the walker's lift is a translation.)
    Fixture f;
    f.arm = walker;
    GIANT_CHECK(f.run("add_animations", {{"path", f.arm}, {"files", {moves}}}).ok);
    const world::EntityId id = f.add_arm(40.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle (cc walker moves)"}}).ok);
    PhysicsState physics;
    GrowthState growth;
    FootfallState footfalls;
    physics.set_simulating(true);
    growth.follow(f.state.scene, true, physics.runs());
    GIANT_CHECK(growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.state.scene.terrain.set_samples(64);
    for (i32 z = -1; z <= 0; ++z) f.state.scene.terrain.set({0, z}, world::Terrain::Heights(64 * 64, 0.0f));
    const auto frames = [&](double seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 30.0 + 0.5); ++i) {
            f.frame_step(1.0 / 30.0);
            growth.place(f.state.scene, {}, nullptr);
            growth.update(f.state.scene, true, physics.runs(), 1.0 / 30.0);
            footfalls.update(f.state.scene, physics, growth, nullptr, f.animation.get(), 1.0 / 30.0);
        }
    };
    frames(2.0);
    GIANT_CHECK(footfalls.count() == 0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "wave"}, {"loop", false}}).ok);
    frames(2.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle (cc walker moves)"}}).ok);
    frames(1.0);
    GIANT_CHECK(footfalls.count() == 1 && !footfalls.recent().empty() && footfalls.recent().front().left);
}

GIANT_TEST("character animations: a walk exported in place walks her when matched: it is given the travel its feet show") {
    // A Character Creator woman given a walk whose hips stay put (as her rig's motion exports often
    // are). Read as it was, it went nowhere: matched and sent walking she kept to her idle, glided
    // with her feet still, and put none down.
    Fixture f;
    f.arm = written("creator.glb", geometry::testing::skinned_creator_reacher());
    const std::string motion = written("creator walk in place.glb", geometry::testing::creator_walk_in_place());
    const world::EntityId id = f.add_arm();
    const auto added = f.run("add_animations", {{"path", f.arm}, {"files", {motion}}});
    GIANT_CHECK(added.ok && added.value["added"][0]["clips"] == Json({"walk"}));
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}, {"matched", {"idle", "walk"}}}).ok);
    f.animation->finish_motions();
    f.frame_step(1.0 / 30.0);
    Json a = f.get(id);
    GIANT_CHECK(a["matching"]["state"] == "matching" && a["matching"]["clip"] == "idle");
    // It still loops (all of her goes with the hips).
    GIANT_CHECK(a["matching"]["clips"].size() == 2 && a["matching"]["clips"][1]["clip"] == "walk" &&
                a["matching"]["clips"][1]["loop"].get<bool>());
    go(f, id, 1.0f, 1.0);
    a = f.get(id);
    GIANT_CHECK(a["matching"]["clip"] == "walk");
    GIANT_CHECK(near(a["matching"]["root_motion"]["along"].get<double>(), 1.0, 0.15));
    // Its feet step: one lifted, then the other, as it walks.
    const AnimationState::Animated* her = f.animation->find(id);
    const MeshLibrary::Skinned& s = *f.meshes->find(f.arm)->skinned;
    const anim::MotionJoints feet = anim::find_motion_joints(s.skeleton);
    GIANT_CHECK(her != nullptr && feet.found());
    if (her == nullptr || !feet.found()) return;
    float left = 0.0f, right = 0.0f;
    for (int i = 0; i < 30; ++i) {
        go(f, id, 1.0f, 1.0 / 30.0);
        left = std::max(left, her->model[feet.left_foot].column(3).y);
        right = std::max(right, her->model[feet.right_foot].column(3).y);
    }
    GIANT_CHECK(left > 0.12f && right > 0.12f);
}

GIANT_TEST("animation: set_swell scales named joints over the pose, passes over others, and lets go") {
    Fixture f;
    const world::EntityId arm = f.add_arm();
    // Not animated yet: nothing to swell.
    static constexpr std::pair<std::string_view, float> k_elbow[] = {{"elbow", 1.5f}, {"no_such_joint", 2.0f}};
    GIANT_CHECK(!f.animation->set_swell(arm, k_elbow));
    GIANT_CHECK(f.run("set_animation", {{"id", arm}, {"clip", "bend"}}).ok);
    f.frame_step(0.0);
    const AnimationState::Animated* a = f.animation->find(arm);
    GIANT_CHECK(a != nullptr && a->model.size() == 2);
    if (a == nullptr || a->model.size() != 2) return;
    const auto column = [](const Mat4& m) { return std::sqrt(m.m[0] * m.m[0] + m.m[1] * m.m[1] + m.m[2] * m.m[2]); };
    const float before = column(a->model[1]);
    const u64 poses = a->poses;
    // The elbow half again as big (and its children); the joint it lacks passed over.
    GIANT_CHECK(f.animation->set_swell(arm, k_elbow) && a->swell.size() == 1 && a->swell[0].first == 1u);
    f.frame_step(0.0);
    const float shoulder = column(a->model[0]);
    GIANT_CHECK(near(column(a->model[1]), before * 1.5) && near(shoulder, 1.0) && a->poses > poses);
    // The same names again: nothing looked up, nothing posed again; then let go.
    const u64 swelled = a->poses;
    GIANT_CHECK(f.animation->set_swell(arm, k_elbow));
    f.frame_step(0.0);
    GIANT_CHECK(a->poses == swelled);
    GIANT_CHECK(f.animation->set_swell(arm, {}) && a->swell.empty());
    f.frame_step(0.0);
    GIANT_CHECK(near(column(a->model[1]), before));
}

GIANT_TEST("animation: footprints follow the characters with soles near the camera, and only those") {
    Fixture f;
    // The reacher (feet and their soles), standing on ground at its feet.
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_animation_tests" / "reacher.glb";
    std::filesystem::create_directories(path.parent_path());
    const std::vector<u8> bytes = geometry::testing::skinned_reacher();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    f.arm = path.generic_string();
    f.state.scene.terrain.set_samples(64);
    for (i32 z = -1; z <= 0; ++z) {
        for (i32 x = -1; x <= 0; ++x) f.state.scene.terrain.set({x, z}, world::Terrain::Heights(64 * 64, 0.0f));
    }
    const world::EntityId id = f.add_arm();
    f.arm = walker_file(); // (no soles: never followed)
    const world::EntityId plain = f.add_arm(2.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    GIANT_CHECK(f.run("set_animation", {{"id", plain}, {"clip", "walk"}}).ok);
    FootprintTrail trail;
    const auto frames = [&](const DVec3& eye, int count) {
        for (int i = 0; i < count; ++i) {
            f.frame_step(1.0 / 30.0);
            trail.update(f.state.scene, f.animation.get(), nullptr, nullptr, std::nullopt, eye, {}, true, 1, 1.0 / 30.0);
        }
    };
    frames({0.0, 2.0, 5.0}, 10);
    const AnimationState::Animated* reacher = f.animation->find(id);
    GIANT_CHECK(reacher != nullptr && reacher->skinned != nullptr && reacher->skinned->soles.size() == 2);
    // Shown to the editor (the character's Animation card): its soles found, the plain walker's none.
    GIANT_CHECK(f.run("get_animation", {{"id", id}}).value["soles"].get<int>() == 2);
    GIANT_CHECK(f.run("get_animation", {{"id", plain}}).value["soles"].get<int>() == 0);
    GIANT_CHECK(trail.tracked() == 1);
    // Standing (its feet never lifted): none put down.
    GIANT_CHECK(trail.prints().empty());
    // Far off: followed no more.
    frames({200.0, 2.0, 200.0}, 2);
    GIANT_CHECK(trail.tracked() == 0);
    // Walked off while simulating (its walker's pose; the scene keeps where it started): followed
    // where it is drawn, not where the scene has it.
    DrawnPoseMaps::Map walked;
    world::Transform there = f.state.scene.find(id)->transform;
    there.position = {200.0, 0.0, 200.0};
    walked[id] = there;
    trail.drawn.walkers = &walked;
    frames({200.0, 2.0, 200.0}, 2);
    GIANT_CHECK(trail.tracked() == 1);
    frames({0.0, 2.0, 5.0}, 2);
    GIANT_CHECK(trail.tracked() == 0);
}
