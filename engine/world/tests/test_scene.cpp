#include "giant/world/scene.h"
#include "giant/world/weather.h"

#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {
Entity named(const char* name, Shape shape = Shape::cube) {
    Entity e;
    e.name = name;
    e.shape = shape;
    return e;
}
bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
usize count(const std::string& text, const char* part) {
    usize n = 0;
    for (usize at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++n;
    return n;
}
} // namespace

GIANT_TEST("world: entities get stable, never reused ids") {
    Scene scene;
    const EntityId a = scene.add(named("a"));
    const EntityId b = scene.add(named("b"));
    const EntityId c = scene.add(named("c"));
    GIANT_CHECK(a == 1 && b == 2 && c == 3);
    GIANT_CHECK(scene.find(b) != nullptr && scene.find(b)->name == "b");

    const auto removed = scene.remove(b);
    GIANT_CHECK(removed.has_value() && removed->index == 1 && removed->entity.name == "b");
    GIANT_CHECK(scene.find(b) == nullptr && scene.find(c)->name == "c");
    GIANT_CHECK(!scene.remove(b).has_value());
    GIANT_CHECK(scene.add(named("d")) == 4); // 2 is not handed out again

    // Undo of a delete puts the entity back where it was, with its id.
    scene.add(removed->entity, removed->index);
    GIANT_CHECK(scene.size() == 4);
    GIANT_CHECK(scene.entities()[1].id == b && scene.entities()[2].id == c);
    GIANT_CHECK(scene.find(c)->name == "c" && scene.find(4)->name == "d");

    scene.clear();
    GIANT_CHECK(scene.size() == 0 && scene.find(a) == nullptr);
    GIANT_CHECK(scene.add(named("e")) == 5);
}

GIANT_TEST("world: the sun direction follows elevation and compass heading") {
    Lighting l;
    l.sun_elevation_degrees = 90.0f;
    Vec3 d = sun_direction(l);
    GIANT_CHECK_NEAR(d.y, 1.0, 1e-6);
    l.sun_elevation_degrees = 0.0f;
    l.sun_azimuth_degrees = 0.0f; // north: -Z
    d = sun_direction(l);
    GIANT_CHECK_NEAR(d.z, -1.0, 1e-6);
    l.sun_azimuth_degrees = 90.0f; // east: +X
    d = sun_direction(l);
    GIANT_CHECK_NEAR(d.x, 1.0, 1e-6);
    GIANT_CHECK_NEAR(d.z, 0.0, 1e-6);
}

GIANT_TEST("world: scenes save and load without losing anything") {
    Scene scene;
    scene.lighting.sun_elevation_degrees = 12.5f;
    scene.lighting.sky_color = {0.1f, 0.2f, 0.3f};
    scene.lighting.exposure = 1.5f;
    Entity ground = named("Ground", Shape::plane);
    ground.transform.scale = {100.0f, 1.0f, 100.0f};
    ground.material.base_color = {0.3f, 0.5f, 0.2f};
    ground.material.roughness = 0.9f;
    scene.add(ground);
    Entity ball = named("Ball \"quoted\" ünïcode", Shape::sphere);
    ball.transform.position = {1'000'000.125, 2.5, -3.0}; // doubles survive
    ball.transform.rotation = quat_from_euler({10.0f, 45.0f, 0.0f});
    ball.material.metallic = 1.0f;
    ball.material.emissive = {4.0f, 2.0f, 0.0f};
    ball.visible = false;
    scene.add(ball);
    scene.remove(scene.add(named("deleted")));

    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"format\": \"giant-scene\""));
    Scene loaded;
    const auto error = load_scene(text, loaded);
    GIANT_CHECK(!error.has_value());
    if (error) {
        std::fprintf(stderr, "    %s\n", error->message.c_str());
        return;
    }
    GIANT_CHECK(loaded.size() == 2);
    GIANT_CHECK(loaded.next_id() == 4); // the deleted entity's id stays used
    const Entity* b = loaded.find(2);
    GIANT_CHECK(b != nullptr);
    if (b != nullptr) {
        GIANT_CHECK(b->name == ball.name && b->shape == Shape::sphere && !b->visible);
        GIANT_CHECK(b->transform.position == ball.transform.position);
        GIANT_CHECK_NEAR(b->transform.rotation.y, ball.transform.rotation.y, 1e-6);
        GIANT_CHECK(b->material.emissive == ball.material.emissive);
    }
    GIANT_CHECK(loaded.lighting.sun_elevation_degrees == 12.5f);
    GIANT_CHECK(loaded.lighting.sky_color == scene.lighting.sky_color);
    // Saving again gives the same text: diffs only show real changes.
    GIANT_CHECK(save_scene(loaded) == text);
}

GIANT_TEST("world: loading reports what is wrong and changes nothing") {
    Scene scene;
    scene.add(named("keep me"));
    const auto check_error = [&scene](const char* text, const char* expected) {
        const auto error = load_scene(text, scene);
        GIANT_CHECK(error.has_value());
        if (error.has_value() && !contains(error->message, expected)) {
            std::fprintf(stderr, "    got: %s\n    want: %s\n", error->message.c_str(), expected);
            GIANT_CHECK(false);
        }
        GIANT_CHECK(scene.size() == 1 && scene.entities()[0].name == "keep me");
    };
    check_error("{", "not valid JSON");
    check_error("[]", "must be an object");
    check_error(R"({"version": 1})", "format is missing");
    check_error(R"({"format": "other", "version": 1})", "format must be");
    check_error(R"({"format": "giant-scene", "version": 2})", "version must be 1");
    check_error(R"({"format": "giant-scene", "version": 1, "colour": 1})", "colour is not a known key");
    check_error(R"({"format": "giant-scene", "version": 1, "entities": [{"name": "x"}]})",
                "entities[0].id is missing");
    check_error(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "cone"}]})",
                "entities[0].shape must be cube, sphere, plane, mesh, kit, decal, cloth or rope");
    check_error(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1}, {"id": 1}]})",
                "entities[1].id 1 is used twice");
    check_error(R"({"format": "giant-scene", "version": 1,
                    "entities": [{"id": 1, "position": [1, 2]}]})",
                "entities[0].position must be an array of 3 numbers");
    check_error(R"({"format": "giant-scene", "version": 1,
                    "entities": [{"id": 1, "material": {"roughnes": 1}}]})",
                "entities[0].material.roughnes is not a known key");
    check_error(R"({"format": "giant-scene", "version": 1, "lighting": {"exposure": "high"}})",
                "lighting.exposure must be a finite number");
    check_error(R"({"format": "giant-scene", "version": 1,
                    "entities": [{"id": 1, "rotation": [0, 0, 0, 0]}]})",
                "rotation must not be all zeros");
}

GIANT_TEST("world: many entities are removed and restored in one pass") {
    Scene scene;
    for (int i = 0; i < 20'000; ++i) {
        scene.add(named("tree"));
    }
    std::vector<EntityId> ids;
    for (EntityId id = 1; id <= 20'000; id += 2) {
        ids.push_back(id);
    }
    ids.push_back(3);      // listed twice
    ids.push_back(99'999); // not in the scene: skipped
    auto removed = scene.remove_many(ids);
    GIANT_CHECK(removed.size() == 10'000 && scene.size() == 10'000);
    GIANT_CHECK(scene.find(1) == nullptr && scene.find(2) != nullptr);
    GIANT_CHECK(scene.entities()[0].id == 2 && scene.find(20'000) == &scene.entities().back());
    scene.restore_many(std::move(removed));
    GIANT_CHECK(scene.size() == 20'000);
    bool in_order = true;
    for (usize i = 0; i < scene.size(); ++i) {
        in_order = in_order && scene.entities()[i].id == i + 1 && scene.find(i + 1) == &scene.entities()[i];
    }
    GIANT_CHECK(in_order);
}

GIANT_TEST("world: loading refuses values the editor could never make") {
    const auto refuses = [](const char* entity, const char* expected) {
        Scene scene;
        const std::string text = std::string(R"({"format": "giant-scene", "version": 1, "entities": [)") +
                                 entity + "]}";
        const auto error = load_scene(text, scene);
        GIANT_CHECK(error.has_value());
        if (error.has_value() && !contains(error->message, expected)) {
            std::fprintf(stderr, "    got: %s\n    want: %s\n", error->message.c_str(), expected);
            GIANT_CHECK(false);
        }
    };
    refuses(R"({"id": 1, "material": {"roughness": 1e300}})", "roughness must be from 0 to 1");
    refuses(R"({"id": 1, "scale": [1, -1, 1]})", "scale values must be from");
    refuses(R"({"id": 1, "scale": [1e300, 1, 1]})", "scale values must be from");
    refuses(R"({"id": 1, "material": {"base_color": [-0.1, 0, 0]}})", "base_color values");
    refuses(R"({"id": 1, "material": {"metallic": 2}})", "metallic must be from 0 to 1");
    refuses(R"({"id": 9007199254740992})", "id must be a whole number from 1 to 2^52 - 1");
    refuses(std::string(R"({"id": 1, "name": ")" + std::string(129, 'x') + R"("})").c_str(),
            "name must be at most 128 bytes");
    Scene scene;
    GIANT_CHECK(load_scene(R"({"format": "giant-scene", "version": 1, "next_id": 18446744073709551615})",
                           scene)
                    .has_value());
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1,
                                "lighting": {"exposure": 0.5, "sun_elevation_degrees": -10}})",
                            scene)
                     .has_value());
}

GIANT_TEST("world: a minimal scene file loads with defaults") {
    Scene scene;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "next_id": 1, "entities": [{"id": 7}]})", scene);
    GIANT_CHECK(!error.has_value());
    GIANT_CHECK(scene.size() == 1 && scene.find(7) != nullptr);
    GIANT_CHECK(scene.find(7)->shape == Shape::cube && scene.find(7)->visible);
    // next_id below the largest id is corrected, so new ids stay unique.
    GIANT_CHECK(scene.add(named("new")) == 8);
}

GIANT_TEST("world: values at every limit survive a save and load") {
    Scene scene;
    Lighting& l = scene.lighting;
    l.sun_elevation_degrees = -90.0f;
    l.sun_azimuth_degrees = 360.0f;
    l.sun_intensity = 100.0f;
    l.eclipse = -0.75f;
    l.ambient_intensity = 100.0f;
    l.exposure = 0.01f; // not exact in float: compared as stored
    l.sun_color = {1.0f, 0.0f, 1.0f};
    Entity tiny = named("tiny");
    tiny.transform.scale = {0.0001f, 1e6f, 0.0001f};
    tiny.transform.position = {-1e8, 1e8, 0.0};
    tiny.material.emissive = {1000.0f, 0.0f, 0.0f};
    tiny.material.roughness = 1.0f;
    scene.add(tiny);
    Entity last = named("last");
    last.id = k_max_entity_id;
    scene.add(last);

    const std::string text = save_scene(scene);
    Scene loaded;
    const auto error = load_scene(text, loaded);
    GIANT_CHECK(!error.has_value());
    if (error) {
        std::fprintf(stderr, "    %s\n", error->message.c_str());
        return;
    }
    GIANT_CHECK(loaded.find(k_max_entity_id) != nullptr);
    GIANT_CHECK(loaded.next_id() == k_max_entity_id + 1);
    GIANT_CHECK(loaded.lighting.exposure == 0.01f);
    GIANT_CHECK(loaded.find(1)->transform.scale.x == 0.0001f);
    GIANT_CHECK(save_scene(loaded) == text);
    // A full id space loads, but adding another entity reports it.
    GIANT_CHECK(loaded.add(named("one more")) == 0);
}

GIANT_TEST("world: imported meshes are saved by path") {
    Scene scene;
    Entity rock = named("Rock");
    rock.shape = Shape::mesh;
    rock.mesh = "assets/rocks/boulder é.glb";
    scene.add(rock);
    Entity was = named("Was a mesh", Shape::cube);
    was.mesh = "assets/tree.glb"; // kept so the shape can change back
    scene.add(was);
    const std::string text = save_scene(scene);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->shape == Shape::mesh && loaded.find(1)->mesh == rock.mesh);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->shape == Shape::cube && loaded.find(2)->mesh == was.mesh);
    GIANT_CHECK(save_scene(loaded) == text);
    // A mesh entity needs its file.
    const std::string bare = R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "mesh"}]})";
    Scene bad;
    const auto error = load_scene(bare, bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "mesh"));
    const std::string too_long = R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "mesh", "mesh": ")" +
                                 std::string(k_max_mesh_path_bytes + 1, 'a') + R"("}]})";
    GIANT_CHECK(load_scene(too_long, bad).has_value());
}

GIANT_TEST("world: a material's surface saves and loads by name, and only when set") {
    for (usize i = 0; i < k_surface_count; ++i) {
        const Surface s = static_cast<Surface>(i);
        GIANT_CHECK(surface_from_string(to_string(s)) == s);
    }
    GIANT_CHECK(!surface_from_string("steel").has_value());
    Scene scene;
    Entity crate = named("Crate");
    crate.material.surface = Surface::wood;
    scene.add(crate);
    scene.add(named("Plain"));
    Kit kit;
    kit.name = "wall";
    KitPiece pane;
    pane.material.surface = Surface::glass;
    kit.pieces.push_back(pane);
    scene.kits.push_back(kit);
    ScatterLayer layer;
    layer.name = "rocks";
    ScatterItem rock;
    rock.material.surface = Surface::concrete;
    layer.items.push_back(rock);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"wood\"") && contains(text, "\"glass\"") && contains(text, "\"concrete\""));
    GIANT_CHECK(!contains(text, "\"standard\"")); // the plain one writes none
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.surface == Surface::wood);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.surface == Surface::standard);
    GIANT_CHECK(loaded.find_kit("wall") && loaded.find_kit("wall")->pieces[0].material.surface == Surface::glass);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.surface == Surface::concrete);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"surface": "steel"}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "surface must be standard, flesh"));
}

GIANT_TEST("world: a material's wind saves and loads, and only when set") {
    Scene scene;
    Entity tree = named("Tree");
    tree.material.sway = 1.0f;
    tree.material.flutter = 2.5f;
    scene.add(tree);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "grass";
    ScatterItem blade;
    blade.material.sway = 3.0f;
    layer.items.push_back(blade);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"sway\"") != text.rfind("\"sway\"")); // the tree's and the grass's
    GIANT_CHECK(text.find("\"flutter\"") == text.rfind("\"flutter\"")); // the tree's alone
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.sway == 1.0f && loaded.find(1)->material.flutter == 2.5f);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.sway == 0.0f);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.sway == 3.0f);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"sway": 9}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "sway must be from 0 to 4"));
}

GIANT_TEST("world: a material's image files save and load, and only when set") {
    Scene scene;
    Entity crate = named("Crate");
    crate.shape = Shape::mesh;
    crate.mesh = "assets/crate.glb";
    crate.material.maps.base_color = "assets/crate_albedo.png";
    crate.material.maps.normal = "assets/crate_normal.png";
    crate.material.maps.roughness_metal = "assets/crate_orm.png";
    crate.material.maps.occlusion = "assets/crate_orm.png";
    crate.material.maps.normal_green_down = true;
    scene.add(crate);
    scene.add(named("Rock"));
    Kit kit;
    kit.name = "shed";
    KitPiece wall;
    wall.shape = Shape::mesh;
    wall.mesh = "assets/wall.glb";
    wall.material.maps.base_color = "assets/planks.png";
    // (Grey images of one thing each, as FBX exporters write them.)
    wall.material.maps.roughness = "assets/planks_roughness.png";
    wall.material.maps.metallic = "assets/planks_metallic.png";
    wall.material.maps.opacity = "assets/planks_opacity.png";
    kit.pieces.push_back(wall);
    scene.kits.push_back(kit);
    ScatterLayer layer;
    layer.name = "ferns";
    ScatterItem fern;
    fern.shape = Shape::mesh;
    fern.mesh = "assets/fern.glb";
    fern.material.maps.normal = "assets/fern_n.png";
    layer.items.push_back(fern);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"maps\"") != std::string::npos);
    GIANT_CHECK(text.find("crate_albedo") != std::string::npos);
    Scene loaded;
    const auto loaded_error = load_scene(text, loaded);
    GIANT_CHECK(!loaded_error.has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.maps == crate.material.maps);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.maps == MaterialMaps{});
    GIANT_CHECK(loaded.find_kit("shed") && loaded.find_kit("shed")->pieces[0].material.maps == wall.material.maps);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.maps == fern.material.maps);
    GIANT_CHECK(save_scene(loaded) == text);
    // The rock has none: no "maps" written for it (three: crate, wall, fern).
    usize count = 0;
    for (usize at = text.find("\"maps\""); at != std::string::npos; at = text.find("\"maps\"", at + 1)) ++count;
    GIANT_CHECK(count == 3);
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"maps": {"albedo": "a.png"}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"maps": {"normal": 3}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"maps": "a.png"}}]})"}) {
        Scene bad;
        const auto error = load_scene(bad_scene, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, "maps"));
    }
}

GIANT_TEST("world: cloth saves and loads, only when set, and hangs from entities alone") {
    Scene scene;
    Entity flag = named("Flag");
    flag.shape = Shape::cloth;
    flag.cloth.width = 2.0f;
    flag.cloth.height = 1.25f;
    flag.cloth.pin = ClothPin::left;
    flag.cloth.weight = 0.1f;
    flag.cloth.stiffness = 0.2f;
    scene.add(flag);
    Entity plain = named("Banner");
    plain.shape = Shape::cloth; // the default sheet: still written (it is cloth)
    scene.add(plain);
    scene.add(named("Rock"));
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"cloth\": {") != text.rfind("\"cloth\": {")); // the flag's and the banner's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->shape == Shape::cloth && loaded.find(1)->cloth == flag.cloth);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->cloth == ClothSettings{});
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->cloth == ClothSettings{});
    GIANT_CHECK(save_scene(loaded) == text);
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "cloth", "cloth": {"pin": "bottom"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "cloth", "cloth": {"width": 50}}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"shape": "cloth"}]}]})",
          R"({"format": "giant-scene", "version": 1, "scatter": [{"name": "s", "items": [{"shape": "cloth"}]}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: ropes save and load, only when set, within their ranges, and hang from entities alone") {
    Scene scene;
    Entity chain = named("Chain");
    chain.shape = Shape::rope;
    chain.rope.end = {0.0f, -3.0f, 4.0f};
    chain.rope.hold_end = false;
    chain.rope.slack = 1.5f;
    chain.rope.thickness = 0.08f;
    chain.rope.look = RopeLook::chain;
    chain.rope.weight = 4.0f;
    chain.rope.tie_start = {3, 0, {0.0f, -0.5f, 0.25f}};
    chain.rope.tie_end = {0, 7, {}}; // (a part of its prefab instance)
    scene.add(chain);
    Entity plain = named("Line");
    plain.shape = Shape::rope; // the default rope: still written (it is one)
    scene.add(plain);
    scene.add(named("Rock"));
    Entity cable = plain;
    cable.rope.look = RopeLook::cable;
    scene.add(cable);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"rope\": {") != text.rfind("\"rope\": {"));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->shape == Shape::rope && loaded.find(1)->rope == chain.rope);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->rope == RopeSettings{});
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->rope == RopeSettings{} && loaded.find(3)->shape == Shape::cube);
    GIANT_CHECK(loaded.find(4) && loaded.find(4)->rope.look == RopeLook::cable && rope_problem(cable.rope).empty());
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(rope_problem(RopeSettings{}).empty() && rope_problem(chain.rope).empty());
    RopeSettings odd;
    odd.end = {0.0f, 0.01f, 0.0f};
    GIANT_CHECK(!rope_problem(odd).empty());
    odd.end = {90.0f, 90.0f, 0.0f};
    GIANT_CHECK(!rope_problem(odd).empty());
    odd = {};
    odd.slack = 0.9f;
    GIANT_CHECK(!rope_problem(odd).empty());
    odd = {};
    odd.weight = NAN;
    GIANT_CHECK(!rope_problem(odd).empty());
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"tie_end": {"to": 1}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"tie_start": {}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"tie_start": {"to": 2, "part": 1}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"tie_start": {"to": 2, "at": [0, 2000, 0]}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"tie_start": 3}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"look": "wire"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"slack": 9}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"end": [0, 0, 0]}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shape": "rope", "rope": {"end": [90, 90, 0]}}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"shape": "rope"}]}]})",
          R"({"format": "giant-scene", "version": 1, "scatter": [{"name": "s", "items": [{"shape": "rope"}]}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: swing settings save and load, only when set, within their ranges") {
    Scene scene;
    Entity sign = named("Sign");
    sign.swing.on = true;
    sign.swing.length = 0.3f;
    sign.swing.hinge = SwingHinge::x;
    sign.swing.weight = 6.0f;
    sign.swing.limit = 45.0f;
    scene.add(sign);
    Entity off = named("Off");
    off.swing.length = 2.0f; // kept while off
    scene.add(off);
    scene.add(named("Rock"));
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"swing\": {") != text.rfind("\"swing\": {")); // the sign's and the off one's, not the rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->swing == sign.swing);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->swing == off.swing && !loaded.find(2)->swing.on);
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->swing == SwingSettings{});
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(swing_hinge_from_string("x") == SwingHinge::x && !swing_hinge_from_string("y"));
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "swing": {"hinge": "y"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "swing": {"length": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "swing": {"limit": 180}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "swing": {"on": 1}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "swing": {"spin": true}}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: hair on entities saves and loads, only when set, within its ranges") {
    Scene scene;
    Entity head = named("Head");
    head.shape = Shape::sphere;
    head.hair.on = true;
    head.hair.strands = 60000;
    head.hair.guides = 300;
    head.hair.top = 0.4f;
    head.hair.joint = "Head";
    head.hair.from_file = true;
    head.hair.file = "hair/long.abc";
    head.hair.file_scale = 0.01f;
    head.hair.file_axes = HairAxes::z_up_left;
    head.hair.length = 0.45f;
    head.hair.length_variation = 0.1f;
    head.hair.droop = 0.6f;
    head.hair.curl_radius = 0.01f;
    head.hair.curl_turns = 6.0f;
    head.hair.frizz = 0.004f;
    head.hair.clump = 0.3f;
    head.hair.seed = 77;
    head.hair.melanin = 0.85f;
    head.hair.redness = 0.4f;
    head.hair.tint = {0.9f, 0.5f, 0.7f};
    head.hair.roughness = 0.4f;
    head.hair.width = 0.0001f;
    head.hair.tip_width = 0.5f;
    head.hair.variation = 0.3f;
    head.hair.moves = false;
    head.hair.stiffness = 12.0f;
    head.hair.damping = 4.0f;
    scene.add(head);
    Entity off = named("Off");
    off.hair.length = 0.1f; // kept while off
    scene.add(off);
    scene.add(named("Rock"));
    const std::string text = save_scene(scene);
    usize hairs = 0;
    for (usize at = text.find("\"hair\": {"); at != std::string::npos; at = text.find("\"hair\": {", at + 1)) ++hairs;
    GIANT_CHECK(hairs == 2); // the head's and the off one's; not the rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->hair == head.hair);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->hair == off.hair && !loaded.find(2)->hair.on);
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->hair == Hair{});
    GIANT_CHECK(save_scene(loaded) == text);
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"strands": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"strands": 200001}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"file_axes": "x_up"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"file_scale": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"guides": 2000}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"length": 11}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"tint": [2, 1, 1]}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"width": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "hair": {"colour": 1}}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: lamps on entities and kit pieces save and load, only when set, within their ranges") {
    Scene scene;
    Entity lamp = named("Street lamp");
    lamp.lamp.on = true;
    lamp.lamp.kind = LampKind::spot;
    lamp.lamp.color = {0.9f, 0.7f, 0.4f};
    lamp.lamp.intensity = 40.0f;
    lamp.lamp.range = 18.0f;
    lamp.lamp.offset = {0.0f, 4.5f, 0.6f};
    lamp.lamp.inner_degrees = 20.0f;
    lamp.lamp.outer_degrees = 50.0f;
    lamp.lamp.source_radius = 0.1f;
    lamp.lamp.shadows = true;
    lamp.lamp.shadow_near = 0.35f;
    scene.add(lamp);
    Entity off = named("Off");
    off.lamp.range = 3.0f; // kept while off
    scene.add(off);
    scene.add(named("Rock"));
    Entity window = named("Window glow");
    window.lamp.on = true;
    window.lamp.kind = LampKind::rect;
    window.lamp.width = 2.5f;
    window.lamp.height = 1.25f;
    scene.add(window);
    Kit kit;
    kit.name = "Lamp post";
    KitPiece post;
    post.name = "post";
    KitPiece bulb;
    bulb.name = "bulb";
    bulb.shape = Shape::sphere;
    bulb.lamp.on = true;
    kit.pieces = {post, bulb};
    scene.kits.push_back(kit);
    const std::string text = save_scene(scene);
    usize lamps = 0;
    for (usize at = text.find("\"lamp\": {"); at != std::string::npos; at = text.find("\"lamp\": {", at + 1)) ++lamps;
    GIANT_CHECK(lamps == 4); // the lamp's, the off one's, the window's and the bulb's; not the rock's or the post's
    // A panel's size is written for a rect, left out of the others' (older scenes read the same).
    GIANT_CHECK(text.find("\"width\": 2.5") != std::string::npos && text.find("\"kind\": \"rect\"") != std::string::npos);
    GIANT_CHECK(text.find("\"height\": 1.0") == std::string::npos);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->lamp == lamp.lamp);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->lamp == off.lamp && !loaded.find(2)->lamp.on);
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->lamp == Lamp{});
    GIANT_CHECK(loaded.find(4) && loaded.find(4)->lamp == window.lamp);
    GIANT_CHECK(loaded.kits.size() == 1 && loaded.kits[0] == kit);
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(lamp_kind_from_string("spot") == LampKind::spot && lamp_kind_from_string("rect") == LampKind::rect &&
                !lamp_kind_from_string("area"));
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"kind": "area"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"range": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"color": [2, 1, 1]}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"outer_degrees": 90}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"intensity": -1}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"glow": true}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"shadow_near": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"width": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"height": 101}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "lamp": {"shadows": 1}}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"lamp": {"on": 1}}]}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: a mirror on an entity saves and loads, only when set, within its ranges") {
    Scene scene;
    Entity glass = named("Bathroom mirror");
    glass.mirror.on = true;
    glass.mirror.width = 1.2f;
    glass.mirror.height = 0.8f;
    glass.mirror.offset = {0.0f, 0.0f, 0.5f};
    scene.add(glass);
    Entity floor = named("Ballroom floor");
    floor.shape = Shape::plane;
    floor.mirror.facing = MirrorFacing::up; // kept while off
    scene.add(floor);
    scene.add(named("Rock"));
    const std::string text = save_scene(scene);
    usize mirrors = 0;
    for (usize at = text.find("\"mirror\": {"); at != std::string::npos; at = text.find("\"mirror\": {", at + 1)) ++mirrors;
    GIANT_CHECK(mirrors == 2); // not the rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->mirror == glass.mirror);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->mirror == floor.mirror && !loaded.find(2)->mirror.on);
    GIANT_CHECK(loaded.find(3) && loaded.find(3)->mirror == Mirror{});
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(mirror_facing_from_string("up") == MirrorFacing::up && !mirror_facing_from_string("down"));
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"facing": "down"}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"width": 0}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"height": 2000}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"offset": [0, 0, 200]}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"on": 1}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "mirror": {"tint": 1}}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: a mesh entity's animation saves and loads, and only when set") {
    Scene scene;
    Entity walker = named("Walker");
    walker.shape = Shape::mesh;
    walker.mesh = "assets/giantess.glb";
    walker.animation = {"walk", -2.5f, false, {}};
    scene.add(walker);
    Entity still = named("Still");
    still.shape = Shape::mesh;
    still.mesh = "assets/giantess.glb";
    scene.add(still);
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"walk\"") && text.find("animation") == text.rfind("animation")); // the still one writes none
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->animation == walker.animation);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->animation == EntityAnimation{});
    GIANT_CHECK(save_scene(loaded) == text);
    const auto refused = [](const std::string& animation, const char* expected) {
        const std::string json = R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "animation": )" +
                                 animation + "}]}";
        Scene bad;
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, expected));
    };
    refused(R"({"clip": "a", "speed": 101})", "speed must be from -100 to 100");
    refused(R"({"clip": "a", "pace": 1})", "pace is not a known key");
    refused(R"({"clip": 3})", "clip must be a string");
    refused(R"("walk")", "must be an object");
}

GIANT_TEST("world: the clips an entity is matched among save and load") {
    Scene scene;
    Entity walker = named("Walker");
    walker.shape = Shape::mesh;
    walker.mesh = "assets/giantess.glb";
    walker.animation.clip = "idle";
    walker.animation.matched = {"idle", "walk", "run"};
    scene.add(walker);
    Entity all = named("All");
    all.shape = Shape::mesh;
    all.mesh = "assets/giantess.glb";
    all.animation.matched = {"*"}; // (no clip to fall back on: still saved)
    scene.add(all);
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"matched\""));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->animation == walker.animation);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->animation == all.animation);
    GIANT_CHECK(save_scene(loaded) == text);
    // One with none writes no list.
    Scene plain;
    Entity one = named("One");
    one.animation.clip = "walk";
    plain.add(one);
    GIANT_CHECK(!contains(save_scene(plain), "matched"));
    const auto refused = [](const std::string& matched, const char* expected) {
        const std::string json =
            R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "animation": {"clip": "a", "matched": )" +
            matched + "}}]}";
        Scene bad;
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, expected));
    };
    refused(R"("walk")", "matched must be a list of at most 256 clip names");
    refused(R"(["walk", 3])", "matched must hold clip names of 1 to");
    refused(R"(["walk", ""])", "matched must hold clip names of 1 to");
    std::string many = "[";
    for (int i = 0; i < 257; ++i) many += std::string(i ? "," : "") + "\"c" + std::to_string(i) + "\"";
    refused(R"(["walk", "run", "walk"])", "matched names walk twice");
    refused(R"(["walk", "*"])", "matched must hold \"*\" (every clip) alone");
    refused(R"(["*", "walk"])", "matched must hold \"*\" (every clip) alone");
    refused(many + "]", "matched must be a list of at most 256 clip names");
    std::string full = "[";
    for (int i = 0; i < 256; ++i) full += std::string(i ? "," : "") + "\"c" + std::to_string(i) + "\"";
    Scene most;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "animation": {"matched": )" +
                                full + "]}}]}", most).has_value());
    GIANT_CHECK(most.find(1) && most.find(1)->animation.matched.size() == 256);
}

GIANT_TEST("world: an entity's looks for the parts of its mesh save and load, only when set, and are checked") {
    Scene scene;
    Entity person = named("Person");
    person.shape = Shape::mesh;
    person.mesh = "assets/person.glb";
    PartLook eyes;
    eyes.name = "eyes";
    eyes.material.eye = EyeLook{};
    eyes.material.eye->bulge = 0.5f;
    PartLook hair;
    hair.name = ""; // (triangles with no material)
    hair.material.base_color = {0.1f, 0.05f, 0.02f};
    hair.material.two_sided = true;
    hair.material.alpha_cutoff = 0.5f;
    hair.material.maps.base_color = "assets/hair.png";
    PartLook face;
    face.name = "face";
    face.material.skin = SkinLook{};
    person.parts = {eyes, hair, face};
    scene.add(person);
    scene.add(named("Plain"));
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"parts\""));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->parts == person.parts);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->parts.empty());
    GIANT_CHECK(save_scene(loaded) == text);
    Scene plain;
    plain.add(named("One"));
    GIANT_CHECK(!contains(save_scene(plain), "parts"));
    const auto refused = [](const std::string& parts, const char* expected) {
        const std::string json = R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "parts": )" + parts + "}]}";
        Scene bad;
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, expected));
        if (error.has_value() && !contains(error->message, expected)) std::fprintf(stderr, "    %s\n", error->message.c_str());
    };
    refused(R"({"eyes": {}})", "parts must be a list of at most 32 parts' looks");
    refused(R"([{"material": {}}])", "name is missing");
    refused(R"([{"name": "a"}])", "material is missing");
    refused(R"([{"name": "a", "material": {}}, {"name": "a", "material": {}}])", "parts names \"a\" twice");
    refused(R"([{"name": "a", "material": {"roughness": 2}}])", "parts[0].material");
    refused(R"([{"name": "a", "material": {}, "more": 1}])", "more is not a known key");
    refused(R"([{"name": "a", "material": {"skin": {}, "eye": {}}}])", "skin or an eye, not both");
    std::string many = "[";
    for (int i = 0; i < 33; ++i) many += std::string(i ? "," : "") + R"({"name": "p)" + std::to_string(i) + R"(", "material": {}})";
    refused(many + "]", "parts must be a list of at most 32 parts' looks");
}

GIANT_TEST("world: kits and decals save and load") {
    Scene scene;
    Kit kit;
    kit.name = "lamp";
    KitPiece pole;
    pole.name = "pole";
    pole.transform.scale = {0.1f, 3.0f, 0.1f};
    KitPiece mark;
    mark.shape = Shape::decal;
    mark.decal = {DecalShape::cracks, 0.5f, 0.25f, 77, 0.0f, {}, 0.5f, 0.0f};
    kit.pieces = {pole, mark};
    scene.kits.push_back(kit);
    Entity placed = named("lamp 1", Shape::kit);
    placed.kit = "lamp";
    scene.add(placed);
    Entity stamp = named("scorch", Shape::decal);
    stamp.decal.shape = DecalShape::splat;
    stamp.decal.seed = 4294967295u;
    scene.add(stamp);
    const std::string text = save_scene(scene);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(loaded.find_kit("lamp") != nullptr && loaded.find_kit("lamp")->pieces[1].decal.seed == 77);
    GIANT_CHECK(loaded.entities()[1].decal.shape == DecalShape::splat);
    GIANT_CHECK(loaded.entities()[1].decal.seed == 4294967295u);
    // One building with what it touches unless said otherwise, its look its file's: only then written.
    GIANT_CHECK(loaded.find_kit("lamp")->joins && !loaded.find_kit("lamp")->own_look && !contains(text, "joins") && !contains(text, "own_look") && !contains(text, "in_turn"));
    Scene alone = loaded, again;
    alone.kits[0].joins = false;
    alone.kits[0].own_look = true;
    alone.kits[0].in_turn = true;
    GIANT_CHECK(!load_scene(save_scene(alone), again).has_value() && !again.find_kit("lamp")->joins && again.find_kit("lamp")->own_look && again.find_kit("lamp")->in_turn && again.kits == alone.kits);

    // A placement of a kit the file does not have, and nested kits, are refused.
    std::string missing = text;
    missing.replace(missing.find("\"kit\": \"lamp\""), 13, "\"kit\": \"lump\"");
    const auto error = load_scene(missing, loaded);
    GIANT_CHECK(error.has_value() && contains(error->message, "not one of the scene's kits"));
    std::string nested = text;
    nested.replace(nested.find("\"shape\": \"cube\""), 15, "\"shape\": \"kit\"");
    const auto nest_error = load_scene(nested, loaded);
    GIANT_CHECK(nest_error.has_value() && contains(nest_error->message, "kits do not nest"));
}

GIANT_TEST("world: an image decal's height map, level and reach, and a path's wear pictures, save and load; bad ones are refused") {
    Scene scene;
    Entity stamp = named("pothole", Shape::decal);
    stamp.decal.shape = DecalShape::image;
    stamp.decal.depth = 0.12f;
    stamp.decal.height_map = "decals/pothole_height.png";
    stamp.decal.height_surface = 0.8f;
    stamp.decal.reach = 150.0f;
    stamp.material.maps.base_color = "decals/pothole_color.png";
    scene.add(stamp);
    RecipeStep road;
    road.kind = RecipeStepKind::path;
    road.surface = PathSurface::road;
    road.path = {{0.0, 0.0, 6.0f}, {100.0, 0.0, 6.0f}};
    road.wear = 0.5f;
    WearPicture crack;
    crack.maps.base_color = "decals/crack.png";
    crack.maps.normal = "decals/crack_n.png";
    crack.height_map = "decals/crack_h.png";
    crack.depth = 0.04f;
    crack.size = 2.5f;
    crack.aspect = 0.5f;
    crack.spread = 0.1f;
    crack.every = 8.0f;
    crack.turn = 0.25f;
    crack.color = {0.5f, 0.4f, 0.3f};
    crack.roughness = 0.9f;
    crack.opacity = 0.7f;
    crack.height_surface = 1.0f;
    road.wear_pictures = {crack, WearPicture{}};
    scene.recipe.steps.push_back(road);
    const std::string text = save_scene(scene);
    Scene loaded;
    const auto error = load_scene(text, loaded);
    GIANT_CHECK(!error.has_value());
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(loaded.entities()[0].decal == stamp.decal);
    GIANT_CHECK(loaded.recipe.steps.size() == 1 && loaded.recipe.steps[0].wear_pictures == road.wear_pictures);
    // Another picture: another step (so the ground's follow-up sees the change).
    RecipeStep other = road;
    other.wear_pictures[0].every = 9.0f;
    GIANT_CHECK(!(other == road));
    const auto refused = [&](const std::string& was, const std::string& now, const char* why) {
        std::string bad = text;
        const usize at = bad.find(was);
        GIANT_CHECK(at != std::string::npos);
        if (at == std::string::npos) return;
        bad.replace(at, was.size(), now);
        Scene none;
        const auto e = load_scene(bad, none);
        GIANT_CHECK(e.has_value() && contains(e->message, why));
    };
    refused("\"every\": 8.0", "\"every\": 0.5", "every");
    refused("\"turn\": 0.25", "\"turn\": 2", "turn");
    refused("\"reach\": 150.0", "\"reach\": -1", "reach");
    // (0.8 is written with more digits, so only its front is swapped.)
    refused("\"height_surface\": 0.8", "\"height_surface\": -0.8", "height_surface");
}

GIANT_TEST("world: decal settings are kept when the shape changes, and empty kits are refused") {
    Scene scene;
    Entity e = named("was a decal");
    e.decal = {DecalShape::ring, 1.0f, 0.1f, 7, 0.0f, {}, 0.5f, 0.0f};
    scene.add(e);
    const std::string text = save_scene(scene);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.entities()[0].decal.shape == DecalShape::ring && loaded.entities()[0].decal.seed == 7);
    // A hole's depth: saved when set, back as it was; past the most, refused.
    Scene holed;
    Entity pothole = named("pothole", Shape::decal);
    pothole.decal.shape = DecalShape::splat;
    pothole.decal.depth = 0.5f;
    holed.add(pothole);
    const std::string hole_text = save_scene(holed);
    GIANT_CHECK(contains(hole_text, "\"depth\": 0.5"));
    GIANT_CHECK(!load_scene(hole_text, loaded).has_value() && loaded.entities()[0].decal.depth == 0.5f);
    std::string too_deep = hole_text;
    too_deep.replace(too_deep.find("\"depth\": 0.5"), 12, "\"depth\": 500");
    GIANT_CHECK(load_scene(too_deep, loaded).has_value());
    GIANT_CHECK(!contains(text, "depth")); // (none: no depth written)
    // A kit piece's hole depth too.
    Scene with_kit;
    Kit pit;
    pit.name = "pit";
    KitPiece piece;
    piece.shape = Shape::decal;
    piece.decal.depth = 2.5f;
    pit.pieces = {piece};
    with_kit.kits.push_back(pit);
    GIANT_CHECK(!load_scene(save_scene(with_kit), loaded).has_value());
    GIANT_CHECK(loaded.kits.size() == 1 && loaded.kits[0].pieces[0].decal.depth == 2.5f);
    const char* empty_kit = R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": []}]})";
    GIANT_CHECK(load_scene(empty_kit, loaded).has_value());
    const char* empty_name = R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "kit": ""}]})";
    GIANT_CHECK(load_scene(empty_name, loaded).has_value());
}

GIANT_TEST("world: cells and what changed") {
    using world::cell_of;
    GIANT_CHECK((cell_of({0.0, 5.0, 63.9}) == world::CellCoord{0, 0}));
    GIANT_CHECK((cell_of({-0.1, 0.0, 64.0}) == world::CellCoord{-1, 1}));
    GIANT_CHECK((cell_of({1e300, 0.0, -1e300}) ==
                 world::CellCoord{std::numeric_limits<i32>::max(), std::numeric_limits<i32>::min()}));
    GIANT_CHECK(cell_of({std::nan(""), 0.0, 0.0}).x == std::numeric_limits<i32>::min());

    world::Scene scene;
    GIANT_CHECK(scene.take_changes().all); // a new scene: everything
    const world::EntityId a = scene.add({});
    const world::EntityId b = scene.add({});
    world::SceneChanges c = scene.take_changes();
    GIANT_CHECK(!c.all && (c.ids == std::vector<world::EntityId>{a, b}));
    GIANT_CHECK(scene.take_changes().ids.empty());
    const world::Scene& read = scene;
    GIANT_CHECK(read.find(a) != nullptr && scene.take_changes().ids.empty()); // looking changes nothing
    scene.modify(b)->name = "b";
    scene.remove(a);
    c = scene.take_changes();
    GIANT_CHECK((c.ids == std::vector<world::EntityId>{b, a}));
    std::vector<world::Scene::Removed> gone = scene.remove_many(std::vector<world::EntityId>{b});
    scene.restore_many(std::move(gone));
    GIANT_CHECK((scene.take_changes().ids == std::vector<world::EntityId>{b, b}));
    scene.clear();
    GIANT_CHECK(scene.take_changes().all);
    // Copies are new scenes.
    world::Scene copy = scene;
    GIANT_CHECK(copy.identity() != scene.identity() && copy.take_changes().all);
    // Nobody taking them: the list stops growing.
    for (int i = 0; i < 6000; ++i) {
        scene.modify(scene.add({}));
    }
    c = scene.take_changes();
    GIANT_CHECK(c.all && c.ids.empty());
}

GIANT_TEST("world: a world's index and cells save and load as text") {
    WorldIndex world;
    world.next_id = 42;
    world.lighting.exposure = 2.0f;
    KitPiece wall;
    wall.name = "wall";
    wall.shape = Shape::cube;
    world.kits.push_back({"house", {wall}});
    world.meshes = {"b.glb", "a.glb", "b.glb"};
    world.cells = {{3, 1}, {-2, 0}, {0, 1}};
    WorldIndex back;
    const std::string text = save_world_index(world);
    GIANT_CHECK(!load_world_index(text, back).has_value());
    GIANT_CHECK(back.next_id == 42 && back.lighting.exposure == 2.0f && back.kits.size() == 1);
    GIANT_CHECK(back.meshes.size() == 2 && back.meshes[0] == "a.glb");
    GIANT_CHECK(back.cells.size() == 3 && back.cells[0] == (CellCoord{-2, 0}) && back.cells[2] == (CellCoord{3, 1}));
    GIANT_CHECK(save_world_index(back) == text);
    GIANT_CHECK(cell_file_name({-3, 12}) == "-3_12.cell.json");

    Entity a = named("a");
    a.id = 9;
    a.transform.position = {70.0, 5.0, -1.0}; // cell (1, -1)
    Entity b = named("b", Shape::sphere);
    b.id = 4;
    b.transform.position = {127.5, 0.0, -63.0};
    const std::vector<Entity> both{a, b};
    const std::string cell = save_cell({1, -1}, both);
    GIANT_CHECK(cell.find("\"id\": 4") < cell.find("\"id\": 9")); // sorted by id
    std::vector<Entity> loaded;
    GIANT_CHECK(!load_cell(cell, {1, -1}, loaded).has_value());
    GIANT_CHECK(loaded.size() == 2 && loaded[0].id == 4 && loaded[1].name == "a");
    GIANT_CHECK(save_cell({1, -1}, loaded) == cell);
}

GIANT_TEST("world: a world's terrain settings and a cell's tile save and load as text") {
    WorldIndex world;
    world.cells = {{0, 0}, {5, -2}, {1, 0}};
    GIANT_CHECK(save_world_index(world).find("terrain") == std::string::npos); // none, default: not written
    world.terrain_samples = 16;
    world.terrain_material.roughness = 0.25f;
    world.terrain_cells = {{5, -2}, {0, 0}};
    WorldIndex back;
    const std::string text = save_world_index(world);
    GIANT_CHECK(!load_world_index(text, back).has_value());
    GIANT_CHECK(back.terrain_samples == 16 && back.terrain_material.roughness == 0.25f);
    GIANT_CHECK(back.terrain_cells.size() == 2 && back.terrain_cells[0] == (CellCoord{5, -2}));
    GIANT_CHECK(save_world_index(back) == text);
    GIANT_CHECK(contains(load_world_index(R"({"format": "giant-world", "version": 1, "cells": [[0, 0]],
        "terrain": {"samples": 16, "cells": [[1, 0]]}})", back)->message,
                         "terrain.cells[0] is not in the world's cells"));
    GIANT_CHECK(contains(load_world_index(R"({"format": "giant-world", "version": 1, "cells": [],
        "terrain": {"samples": 12}})", back)->message,
                         "terrain.samples must be 8, 16, 32, 64 or 128"));

    Terrain::Heights tile(64);
    for (usize k = 0; k < tile.size(); ++k) tile[k] = 0.1f * static_cast<float>(k) - 3.0f;
    Entity a = named("a");
    a.id = 2;
    const std::string cell = save_cell({0, 0}, std::vector<Entity>{a}, &tile);
    std::vector<Entity> entities;
    std::optional<Terrain::Heights> heights;
    GIANT_CHECK(!load_cell(cell, {0, 0}, 8, entities, heights).has_value());
    GIANT_CHECK(entities.size() == 1 && heights && *heights == tile); // exact
    GIANT_CHECK(save_cell({0, 0}, entities, &*heights) == cell);
    // Another spacing, and the reader with no terrain, refuse it.
    std::optional<Terrain::Heights> kept = Terrain::Heights{1.0f};
    const auto wrong = load_cell(cell, {0, 0}, 16, entities, kept);
    GIANT_CHECK(wrong && contains(wrong->message, "heights must be 16 rows"));
    GIANT_CHECK(kept && kept->size() == 1); // unchanged on failure
    GIANT_CHECK(contains(load_cell(cell, {0, 0}, entities)->message, "read without terrain"));
    // A file without heights has no tile.
    GIANT_CHECK(!load_cell(save_cell({0, 0}, std::vector<Entity>{a}), {0, 0}, 8, entities, heights).has_value());
    GIANT_CHECK(!heights);
}

GIANT_TEST("world: bad world and cell files say what is wrong") {
    WorldIndex world;
    GIANT_CHECK(contains(load_world_index(R"({"format": "giant-world", "version": 1})", world)->message,
                         "cells is missing"));
    GIANT_CHECK(contains(load_world_index(R"({"format": "giant-world", "version": 1, "cells": [[0, 0], [0, 0]]})",
                                          world)->message,
                         "cells[1] is listed twice"));
    GIANT_CHECK(contains(load_world_index(R"({"format": "giant-scene", "version": 1, "cells": []})", world)->message,
                         "format must be \"giant-world\""));
    Entity far = named("far");
    far.id = 1;
    far.transform.position = {200.0, 0.0, 0.0}; // cell (3, 0)
    const std::string text = save_cell({3, 0}, std::vector<Entity>{far});
    std::vector<Entity> out{named("kept")};
    const auto wrong = load_cell(text, {2, 0}, out);
    GIANT_CHECK(wrong && contains(wrong->message, "cell must be [2, 0]"));
    GIANT_CHECK(out.size() == 1 && out[0].name == "kept");
    const std::string moved = R"({"format": "giant-cell", "version": 1, "cell": [2, 0], "entities": [
        {"id": 1, "position": [200, 0, 0]}]})";
    GIANT_CHECK(contains(load_cell(moved, {2, 0}, out)->message, "entities[0].position is not in cell [2, 0]"));
    const std::string twice = R"({"format": "giant-cell", "version": 1, "cell": [0, 0], "entities": [
        {"id": 1}, {"id": 1}]})";
    GIANT_CHECK(contains(load_cell(twice, {0, 0}, out)->message, "entities[1].id 1 is used twice"));
}

GIANT_TEST("world index: the far ground a save still owes reads back") {
    WorldIndex index;
    index.cells = {{0, 0}};
    index.far_owed = {{3, -2}, {0, 0}};
    index.far_owed_2 = {{-1, 4}};
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(index), back).has_value());
    GIANT_CHECK(back.far_owed.size() == 2 && back.far_owed_2.size() == 1 && (back.far_owed_2[0] == CellCoord{-1, 4}));
    std::string text = save_world_index(index);
    text.replace(text.find("\"far_owed_2\""), 12, "\"far_owed_2\": 3, \"x\"");
    GIANT_CHECK(load_world_index(text, back).has_value());
}

GIANT_TEST("world index: the cells seen from afar read back, and bad ones are refused") {
    WorldIndex index;
    index.cells = {{0, 0}, {78, -3}, {5, 5}};
    GIANT_CHECK(save_world_index(index).find("seen_far") == std::string::npos); // none: not written
    index.seen_far = {{{78, -3}, 20000.0f}, {{0, 0}, 1500.5f}};
    const std::string text = save_world_index(index);
    WorldIndex back;
    GIANT_CHECK(!load_world_index(text, back).has_value());
    GIANT_CHECK(back.seen_far.size() == 2 && (back.seen_far[0] == WorldIndex::SeenFar{{78, -3}, 20000.0f}) &&
                (back.seen_far[1] == WorldIndex::SeenFar{{0, 0}, 1500.5f})); // by z, then x
    GIANT_CHECK(save_world_index(back) == text);
    const auto with = [&](const std::string& list) {
        std::string t = save_world_index(index);
        const usize at = t.find("\"seen_far\"");
        usize end = t.find('[', at); // the list's closing bracket
        for (int depth = 1; depth > 0;) {
            ++end;
            depth += t[end] == '[' ? 1 : (t[end] == ']' ? -1 : 0);
        }
        t.replace(at, end + 1 - at, "\"seen_far\": " + list);
        WorldIndex w;
        const auto error = load_world_index(t, w);
        return error ? error->message : std::string{};
    };
    GIANT_CHECK(with("[[0, 0, 2000]]").empty());
    GIANT_CHECK(contains(with("3"), "seen_far"));
    GIANT_CHECK(contains(with("[[0, 0]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[0, 0, 0]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[0, 0, -5]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[0, 0, 65537]]"), "seen_far[0]"));
    GIANT_CHECK(with("[[0, 0, 65536]]").empty());
    GIANT_CHECK(contains(with("[[0, 0, 1e-60]]"), "seen_far[0]")); // 0 as kept
    GIANT_CHECK(contains(with("[[0, 0, 1e60]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[0, 0, \"far\"]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[0.5, 0, 2000]]"), "seen_far[0]"));
    GIANT_CHECK(contains(with("[[9, 9, 2000]]"), "not in the world's cells"));
    GIANT_CHECK(contains(with("[[0, 0, 2000], [0, 0, 3000]]"), "listed twice"));
}

namespace {
CellDamage some_damage() {
    CellDamage d;
    KeptKit k;
    k.entity = 7;
    k.kit = "house";
    k.position = {70.5, 2.0, 10.25};
    k.rotation = normalize(Quat{0.0f, 0.38268343f, 0.0f, 0.92387953f});
    k.scale = {1.5f, 1.0f, 1.0f};
    k.pieces.push_back({3, {72.123456789, 0.1, 11.0}, normalize(Quat{0.1f, 0.2f, 0.3f, 0.9f}), {4.0f, 0.2f, 3.0f}});
    k.pieces.push_back({1, {69.0, 0.25, 9.0}, Quat{}, {0.2f, 3.0f, 3.6f}});
    d.kits.push_back(k);
    KeptTree t;
    t.x = 100.125;
    t.z = 33.3;
    t.height = 12.5f;
    t.trunk_radius = 0.3f;
    t.position = {100.125, 4.2, 33.3};
    t.rotation = normalize(Quat{0.0f, 0.0f, 0.70710677f, 0.70710677f});
    d.trees.push_back(t);
    KeptTree u = t;
    u.x = 90.0;
    u.cut = 1.1f;
    u.snapped = true;
    u.broken = 4.25f;
    u.butt_position = {90.5, 4.1, 33.1};
    u.butt_rotation = normalize(Quat{0.1f, 0.0f, 0.70710677f, 0.70710677f});
    d.trees.push_back(u);
    return d;
}
} // namespace

GIANT_TEST("world: kept damage saves and loads exactly in cells and scenes, sorted, and marks its placements changed") {
    const CellCoord c{1, 0};
    CellDamage d = some_damage();
    Entity house;
    house.id = 7;
    house.shape = Shape::kit;
    house.kit = "house";
    house.transform.position = {70.5, 2.0, 10.25};
    const std::string text = save_cell(c, std::vector<Entity>{house}, nullptr, &d);
    GIANT_CHECK(contains(text, "\"damage\""));
    std::vector<Entity> entities;
    std::optional<Terrain::Heights> heights;
    CellDamage loaded;
    GIANT_CHECK(!load_cell(text, c, 0, entities, heights, &loaded).has_value());
    sort_damage(d);
    GIANT_CHECK(loaded == d); // every number exact
    GIANT_CHECK(loaded.kits[0].pieces[0].piece == 1 && loaded.trees[0].x == 90.0);
    GIANT_CHECK(save_cell(c, entities, nullptr, &loaded) == text); // the same text again
    GIANT_CHECK(!contains(save_cell(c, entities, nullptr, nullptr), "damage"));
    const CellDamage none;
    GIANT_CHECK(!contains(save_cell(c, entities, nullptr, &none), "damage"));
    // A scene: set_damage keeps it sorted, finds kit records, marks them changed.
    Scene scene;
    Kit kit;
    kit.name = "house";
    kit.pieces.resize(4);
    scene.kits.push_back(kit);
    scene.add(house);
    (void)scene.take_changes();
    const u64 edits = scene.damage_edits();
    scene.set_damage(c, some_damage());
    GIANT_CHECK(scene.damage_edits() == edits + 1 && scene.damage_in(c) != nullptr && *scene.damage_in(c) == d);
    GIANT_CHECK(scene.kept_kit(7) != nullptr && scene.kept_kit(7)->pieces.size() == 2 && scene.kept_kit(8) == nullptr);
    const SceneChanges changed = scene.take_changes();
    GIANT_CHECK(!changed.all && changed.ids.size() == 1 && changed.ids[0] == 7);
    scene.set_damage(c, some_damage()); // the same: nothing
    GIANT_CHECK(scene.damage_edits() == edits + 1 && scene.take_changes().ids.empty());
    Scene loaded_scene;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded_scene).has_value());
    GIANT_CHECK(loaded_scene.damage().size() == 1 && *loaded_scene.damage_in(c) == d && loaded_scene.kept_kit(7) != nullptr);
    const Scene copy = scene;
    GIANT_CHECK(copy.damage() == scene.damage() && copy.kept_kit(7) != nullptr);
    // Two cells naming one placement (a stale record kept before it moved):
    // asked where it is placed, the record made there.
    CellDamage stale = some_damage();
    stale.trees.clear();
    stale.kits[0].position = {10.0, 0.0, 10.0};
    scene.set_damage({0, 0}, stale);
    Transform placed;
    placed.position = d.kits[0].position;
    placed.rotation = d.kits[0].rotation;
    placed.scale = d.kits[0].scale;
    GIANT_CHECK(scene.kept_kit(7, &placed) != nullptr && scene.kept_kit(7, &placed)->position == d.kits[0].position);
    placed.position = {10.0, 0.0, 10.0};
    GIANT_CHECK(scene.kept_kit(7, &placed) != nullptr && scene.kept_kit(7, &placed)->position.x == 10.0);
    placed.position.x = 11.0;
    GIANT_CHECK(scene.kept_kit(7, &placed) == nullptr);
    scene.set_damage({0, 0}, {});
    placed.position = d.kits[0].position;
    GIANT_CHECK(scene.kept_kit(7, &placed) != nullptr); // the other still found
    // An empty one held says "none here"; it is never saved.
    scene.set_damage({3, 3}, {}, true);
    GIANT_CHECK(scene.damage_in({3, 3}) != nullptr && scene.damage_in({3, 3})->empty());
    scene.set_damage({3, 3}, {});
    GIANT_CHECK(scene.damage_in({3, 3}) == nullptr);
    (void)scene.take_changes();
    scene.set_damage(c, {});
    GIANT_CHECK(scene.damage().empty() && scene.kept_kit(7) == nullptr && scene.take_changes().ids.size() == 1);
    GIANT_CHECK(!contains(save_scene(scene), "damage"));
}

GIANT_TEST("world: the game's damage shows over the kept, is never saved, and its text round trips") {
    const CellCoord c{1, 0};
    Scene scene;
    Entity house;
    house.id = 7;
    house.shape = Shape::kit;
    house.kit = "house";
    house.transform.position = {70.5, 2.0, 10.25};
    Kit kit;
    kit.name = "house";
    kit.pieces.resize(4);
    scene.kits.push_back(kit);
    scene.add(house);
    scene.set_damage(c, some_damage());
    (void)scene.take_changes();
    // The game's: one piece down more than kept, the trees standing again (as the game has them).
    CellDamage game = some_damage();
    game.kits[0].pieces.push_back({2, {71.0, 0.2, 10.0}, Quat{}, {1.0f, 1.0f, 1.0f}});
    game.trees.clear();
    const u64 edits = scene.damage_edits();
    scene.set_game_damage(c, game);
    sort_damage(game);
    GIANT_CHECK(scene.damage_edits() == edits + 1 && scene.take_changes().ids == std::vector<EntityId>{7});
    GIANT_CHECK(scene.shown_damage_in(c) != nullptr && *scene.shown_damage_in(c) == game);
    GIANT_CHECK(scene.kept_kit(7) != nullptr && scene.kept_kit(7)->pieces.size() == 3);
    CellDamage kept = some_damage();
    sort_damage(kept);
    GIANT_CHECK(*scene.damage_in(c) == kept); // the kept stays as it was
    GIANT_CHECK(scene.shown_damage_in({4, 4}) == nullptr);
    // Never in the scene's (or a cell's) file; copied and moved with the scene.
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.game_damage().empty() && loaded.kept_kit(7)->pieces.size() == 2);
    Scene copy = scene;
    GIANT_CHECK(copy.game_damage() == scene.game_damage() && copy.kept_kit(7)->pieces.size() == 3);
    const Scene moved = std::move(copy);
    GIANT_CHECK(moved.kept_kit(7)->pieces.size() == 3);
    // The game's emptied: the kept shows again. A game record in another cell is found first.
    (void)scene.take_changes();
    scene.set_game_damage(c, {});
    GIANT_CHECK(scene.game_damage().empty() && scene.kept_kit(7)->pieces.size() == 2);
    GIANT_CHECK(scene.take_changes().ids == std::vector<EntityId>{7});
    // Held with only trees: the kept house record is hidden, and its placement marked changed.
    CellDamage only_trees = some_damage();
    only_trees.kits.clear();
    scene.set_game_damage(c, only_trees);
    GIANT_CHECK(scene.kept_kit(7) == nullptr && scene.take_changes().ids == std::vector<EntityId>{7});
    scene.set_game_damage(c, {});
    GIANT_CHECK(scene.kept_kit(7) != nullptr && scene.take_changes().ids == std::vector<EntityId>{7});
    CellDamage elsewhere = game;
    elsewhere.trees.clear();
    elsewhere.kits[0].position = {10.0, 0.0, 10.0};
    scene.set_game_damage({0, 0}, elsewhere);
    GIANT_CHECK(scene.kept_kit(7)->position.x == 10.0);
    Transform placed;
    placed.position = kept.kits[0].position;
    placed.rotation = kept.kits[0].rotation;
    placed.scale = kept.kits[0].scale;
    GIANT_CHECK(scene.kept_kit(7, &placed) != nullptr && scene.kept_kit(7, &placed)->pieces.size() == 2);
    (void)scene.take_changes();
    scene.clear_game_damage();
    GIANT_CHECK(scene.game_damage().empty() && scene.take_changes().ids.size() == 1);
    scene.clear_game_damage(); // nothing
    GIANT_CHECK(scene.take_changes().ids.empty());

    // A cell's damage as text on its own, and the weather.
    CellDamage back;
    GIANT_CHECK(!load_cell_damage(save_cell_damage(some_damage()), c, back).has_value() && back == kept);
    GIANT_CHECK(load_cell_damage(save_cell_damage(some_damage()), {2, 0}, back).has_value() && back == kept);
    GIANT_CHECK(load_cell_damage("{\"kits\": [], \"oops\": 1}", c, back).has_value());
    // With a game's ground: its heights exactly, refused where not asked for or not whole.
    Terrain::Heights ground(64);
    for (usize i = 0; i < ground.size(); ++i) ground[i] = 0.1f * static_cast<float>(i) - 3.3f;
    const std::string with = save_cell_damage(some_damage(), &ground);
    std::optional<Terrain::Heights> heights;
    GIANT_CHECK(!load_cell_damage(with, c, back, &heights).has_value() && back == kept && heights == ground);
    GIANT_CHECK(load_cell_damage(with, c, back).has_value());
    GIANT_CHECK(!load_cell_damage(save_cell_damage(some_damage()), c, back, &heights).has_value() && !heights);
    GIANT_CHECK(load_cell_damage("{\"heights\": [\"1 2\"]}", c, back, &heights).has_value());
    GIANT_CHECK(load_cell_damage("{\"heights\": 3}", c, back, &heights).has_value());
    const auto rows = [](usize n, const std::string& row) {
        std::string t = "{\"heights\": [";
        for (usize j = 0; j < n; ++j) t += (j > 0 ? ",\"" : "\"") + row + "\"";
        return t + "]}";
    };
    std::string eight = "0 0 0 0 0 0 0 0";
    GIANT_CHECK(!load_cell_damage(rows(8, eight), c, back, &heights).has_value() && heights && heights->size() == 64);
    GIANT_CHECK(load_cell_damage(rows(8, "0 0 0 0 0 0 0"), c, back, &heights).has_value());     // a short row
    GIANT_CHECK(load_cell_damage(rows(8, eight + " 0"), c, back, &heights).has_value());        // a long one
    GIANT_CHECK(load_cell_damage(rows(12, eight), c, back, &heights).has_value());              // not a power of two
    GIANT_CHECK(!load_cell_damage(rows(8, "0 0 0 0 0 0 0 nan"), c, back, &heights).has_value() && heights &&
                std::isnan((*heights)[63])); // a hole (a cave's mouth) is kept by a game save's dented tile
    GIANT_CHECK(load_cell_damage(rows(8, "0 0 0 0 0 0 0 inf"), c, back, &heights).has_value());
    GIANT_CHECK(load_cell_damage(rows(8, "0 0 0 0 0 0 0 20000"), c, back, &heights).has_value());
    GIANT_CHECK(load_cell_damage("nope", c, back).has_value());
    GIANT_CHECK(!load_cell_damage("{}", c, back).has_value() && back.empty());
    const Weather rain = *weather_preset("rain");
    Weather w;
    GIANT_CHECK(!load_weather(save_weather(rain), w).has_value() && w == rain);
    GIANT_CHECK(load_weather("{\"cloud_cover\": 7}", w).has_value() && w == rain);
}

GIANT_TEST("world: bad kept damage says what is wrong") {
    const CellCoord c{1, 0};
    const auto error = [&](CellDamage d) {
        std::vector<Entity> entities;
        std::optional<Terrain::Heights> heights;
        CellDamage out;
        const auto bad = load_cell(save_cell(c, entities, nullptr, &d), c, 0, entities, heights, &out);
        return bad ? bad->message : std::string();
    };
    CellDamage d = some_damage();
    d.kits[0].position.x = 10.0; // the placement in another cell
    GIANT_CHECK(contains(error(d), "damage.kits[0].position is not in cell [1, 0]"));
    d = some_damage();
    d.trees[0].x = 200.0;
    GIANT_CHECK(contains(error(d), "is not in cell [1, 0]"));
    d = some_damage();
    d.kits[0].pieces[1].piece = 3; // twice
    GIANT_CHECK(contains(error(d), "piece is listed twice"));
    d = some_damage();
    d.kits.push_back(d.kits[0]);
    GIANT_CHECK(contains(error(d), "entity is listed twice"));
    d = some_damage();
    d.kits[0].pieces.clear();
    GIANT_CHECK(contains(error(d), "pieces must be an array of 1"));
    d = some_damage();
    d.trees[0].height = 0.0f;
    GIANT_CHECK(contains(error(d), "height must be from"));
    GIANT_CHECK(error(some_damage()).empty());
    // A scene's damage in the wrong cell is refused.
    Scene scene;
    scene.set_damage({5, 0}, some_damage());
    Scene out;
    const auto bad = load_scene(save_scene(scene), out);
    GIANT_CHECK(bad && contains(bad->message, "damage[0].kits[0].position is not in cell [5, 0]"));
}

GIANT_TEST("world: a cell's tile paint saves and loads exactly with its heights; paint without a tile is refused") {
    Terrain::Heights tile(64, 1.5f);
    Terrain::Paint paint(64 * k_paint_channels, 0);
    for (usize k = 0; k < paint.size(); k += 5) paint[k] = static_cast<u8>(255 - k % 256);
    const std::string cell = save_cell({2, -1}, std::vector<Entity>{}, &tile, nullptr, &paint);
    GIANT_CHECK(contains(cell, "\"paint\""));
    std::vector<Entity> entities;
    std::optional<Terrain::Heights> heights;
    Terrain::Paint back{1, 2, 3};
    GIANT_CHECK(!load_cell(cell, {2, -1}, 8, entities, heights, nullptr, &back).has_value());
    GIANT_CHECK(heights && *heights == tile && back == paint);
    GIANT_CHECK(save_cell({2, -1}, std::vector<Entity>{}, &*heights, nullptr, &back) == cell);
    // Empty paint is not written, and reads back empty.
    const Terrain::Paint none;
    const std::string plain = save_cell({2, -1}, std::vector<Entity>{}, &tile, nullptr, &none);
    GIANT_CHECK(!contains(plain, "paint"));
    GIANT_CHECK(!load_cell(plain, {2, -1}, 8, entities, heights, nullptr, &back).has_value() && back.empty());
    // Paint with no heights: refused, outputs unchanged.
    std::string orphan = cell;
    const usize from = orphan.find("\"heights\"");
    const usize to = orphan.find(']', from);
    GIANT_CHECK(from != std::string::npos && to != std::string::npos);
    // The key, its rows and the comma after them ("paint" follows).
    const usize comma = orphan.find(',', to);
    GIANT_CHECK(comma != std::string::npos);
    orphan.erase(from, comma + 1 - from);
    back = {7};
    const auto refused = load_cell(orphan, {2, -1}, 8, entities, heights, nullptr, &back);
    GIANT_CHECK(refused && contains(refused->message, "this cell has none"));
    GIANT_CHECK(back.size() == 1);
}

GIANT_TEST("world: glass materials save and load, only when set, and are checked") {
    Scene scene;
    Entity pane = named("Pane");
    pane.material.glass = true;
    pane.material.refraction = 0.25f;
    scene.add(pane);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "bottles";
    ScatterItem bottle;
    bottle.material.glass = true;
    layer.items.push_back(bottle);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"glass\"") != text.rfind("\"glass\""));            // the pane's and the bottles'
    GIANT_CHECK(text.find("\"refraction\"") == text.rfind("\"refraction\"")); // the pane's alone (the bottles' is the default)
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.glass && loaded.find(1)->material.refraction == 0.25f);
    GIANT_CHECK(loaded.find(2) && !loaded.find(2)->material.glass && loaded.find(2)->material.refraction == 0.05f);
    GIANT_CHECK(loaded.scatter[0].items[0].material.glass);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"glass": true, "refraction": 2}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "refraction"));
}

GIANT_TEST("world: a glow's motion stays between its dip and whole, whatever the clock") {
    const double odd[] = {0.0, 0.3, 0.7, 1.2, 77777.7, -3.3, 1e12, std::numeric_limits<double>::infinity()};
    for (const GlowMotion m : {GlowMotion::steady, GlowMotion::flicker, GlowMotion::pulse, GlowMotion::blink}) {
        GIANT_CHECK(glow_motion_from_string(to_string(m)) == m);
        for (const double t : odd) {
            const float s = glow_share(m, 0.4f, 1.0f, t, 3);
            GIANT_CHECK(s >= 0.6f - 1e-5f && s <= 1.0f);
        }
    }
    GIANT_CHECK(glow_share(GlowMotion::blink, 1.0f, 1.0f, 0.2, 0) == 1.0f && glow_share(GlowMotion::blink, 1.0f, 1.0f, 0.7, 0) == 0.0f);
    GIANT_CHECK(glow_share(GlowMotion::pulse, 1.0f, 1.0f, 1.0, 0) < 1e-5f && glow_share(GlowMotion::pulse, 1.0f, 2.0f, 1.0, 0) > 0.999f);
    GIANT_CHECK(glow_share(GlowMotion::flicker, 1.0f, 1.0f, 5.0, 1) != glow_share(GlowMotion::flicker, 1.0f, 1.0f, 5.0, 2));
}

GIANT_TEST("world: two-sided and translucent materials save and load, only when set, and are checked") {
    Scene scene;
    Entity leaf = named("Leaf");
    leaf.material.two_sided = true;
    leaf.material.translucency = 0.45f;
    leaf.material.casts_shadow = false;
    leaf.material.glow_light = false;
    leaf.material.glow_motion = GlowMotion::blink;
    leaf.material.glow_dip = 0.5f;
    leaf.material.glow_speed = 2.0f;
    leaf.material.glow_at_night = true;
    scene.add(leaf);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "grass";
    ScatterItem blade;
    blade.material.two_sided = true;
    layer.items.push_back(blade);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"two_sided\"") != text.rfind("\"two_sided\""));       // the leaf's and the grass's
    GIANT_CHECK(text.find("\"translucency\"") == text.rfind("\"translucency\"")); // the leaf's alone
    GIANT_CHECK(text.find("\"casts_shadow\"") != std::string::npos &&
                text.find("\"casts_shadow\"") == text.rfind("\"casts_shadow\"")); // the leaf's alone
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.two_sided && loaded.find(1)->material.translucency == 0.45f &&
                !loaded.find(1)->material.casts_shadow && !loaded.find(1)->material.glow_light);
    GIANT_CHECK(loaded.find(1)->material == leaf.material);
    GIANT_CHECK(text.find("\"glow_motion\"") == text.rfind("\"glow_motion\"")); // (only when set)
    std::string unknown = text;
    unknown.replace(unknown.find("blink"), 5, "blank");
    GIANT_CHECK(load_scene(unknown, loaded).has_value());
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(2) && !loaded.find(2)->material.two_sided && loaded.find(2)->material.translucency == 0.0f &&
                loaded.find(2)->material.casts_shadow && loaded.find(2)->material.glow_light);
    GIANT_CHECK(loaded.scatter[0].items[0].material.two_sided);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"translucency": 2}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "translucency"));
}

GIANT_TEST("world: cut-out materials save and load their alpha cutoff, only when set, and it is checked") {
    Scene scene;
    Entity card = named("Card");
    card.material.alpha_cutoff = 0.5f;
    scene.add(card);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "grass";
    ScatterItem blade;
    blade.material.alpha_cutoff = 0.3f;
    layer.items.push_back(blade);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"alpha_cutoff\"") != text.rfind("\"alpha_cutoff\"")); // the card's and the grass's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.alpha_cutoff == 0.5f);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.alpha_cutoff == 0.0f);
    GIANT_CHECK(loaded.scatter[0].items[0].material.alpha_cutoff == 0.3f);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"alpha_cutoff": -1}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "alpha_cutoff"));
}

GIANT_TEST("world: canopy normals save and load, only when set, and are checked") {
    Scene scene;
    Entity crown = named("Crown");
    crown.material.canopy = 0.7f;
    scene.add(crown);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "bushes";
    ScatterItem bush;
    bush.material.canopy = 0.4f;
    layer.items.push_back(bush);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"canopy\"") != text.rfind("\"canopy\"")); // the crown's and the bush's, not the rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.canopy == 0.7f);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.canopy == 0.0f);
    GIANT_CHECK(loaded.scatter[0].items[0].material.canopy == 0.4f);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"canopy": 2}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "canopy"));
}

GIANT_TEST("world: grime is automatic by surface, saves only what is given, and is checked") {
    // Automatic with nothing set: by surface, none on skin, eyes or glass.
    Material plain;
    GIANT_CHECK(grime_of(plain).copy_tone == 0.1f);
    Material brick;
    brick.surface = Surface::brick;
    GIANT_CHECK(grime_of(brick).copy_tone == 0.03f);
    Material metal;
    metal.surface = Surface::metal;
    GIANT_CHECK(grime_of(metal).copy_tone == 0.08f);
    Material glass;
    glass.glass = true;
    GIANT_CHECK(grime_of(glass).copy_tone == 0.0f);
    Material skin;
    skin.skin = SkinLook{};
    GIANT_CHECK(grime_of(skin).copy_tone == 0.0f);
    // Given: kept (0 turns it off), and never past 1.
    Material off = brick;
    off.grime.copy_tone = 0.0f;
    GIANT_CHECK(grime_of(off).copy_tone == 0.0f);
    off.grime.copy_tone = 7.0f;
    GIANT_CHECK(grime_of(off).copy_tone == 1.0f);

    Scene scene;
    Entity wall = named("Wall");
    wall.material.grime.copy_tone = 0.3f;
    scene.add(wall);
    Entity plain_wall = named("Off");
    plain_wall.material.grime.copy_tone = 0.0f;
    scene.add(plain_wall);
    scene.add(named("Rock")); // automatic: nothing saved
    ScatterLayer layer;
    layer.name = "rocks";
    ScatterItem rock;
    rock.material.grime.copy_tone = 0.25f;
    layer.items.push_back(rock);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    usize saved = 0;
    for (usize at = text.find("\"grime\""); at != std::string::npos; at = text.find("\"grime\"", at + 1)) ++saved;
    GIANT_CHECK(saved == 3); // the wall's, the one off and the rocks', not the automatic rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.grime.copy_tone == 0.3f);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.grime.copy_tone == 0.0f);
    GIANT_CHECK(loaded.find(3) && !loaded.find(3)->material.grime.copy_tone.has_value());
    GIANT_CHECK(loaded.scatter[0].items[0].material.grime.copy_tone == 0.25f);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"grime": {"copy_tone": 2}}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "copy_tone"));
    error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"grime": {"tone": 0.1}}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "tone"));
}

GIANT_TEST("world: grime's blotches are automatic by surface, kept in range, and saved only when given") {
    Material plain;
    GIANT_CHECK(grime_of(plain).noise == 0.2f && grime_of(plain).noise_size == 3.0f);
    Material concrete;
    concrete.surface = Surface::concrete;
    GIANT_CHECK(grime_of(concrete).noise == 0.25f && grime_of(concrete).noise_size == 4.0f);
    Material wood;
    wood.surface = Surface::wood;
    GIANT_CHECK(grime_of(wood).noise == 0.15f && grime_of(wood).noise_size == 1.5f);
    Material drywall;
    drywall.surface = Surface::drywall;
    GIANT_CHECK(grime_of(drywall).noise == 0.08f && grime_of(drywall).copy_tone == 0.02f);
    Material flesh;
    flesh.surface = Surface::flesh;
    GIANT_CHECK(grime_of(flesh).noise == 0.0f);
    Material glass;
    glass.glass = true;
    GIANT_CHECK(grime_of(glass).noise == 0.0f);
    // Given: kept, within range; what is not a number is automatic.
    Material given = concrete;
    given.grime.noise = 0.0f;
    given.grime.noise_size = 1000.0f;
    GIANT_CHECK(grime_of(given).noise == 0.0f && grime_of(given).noise_size == k_grime_noise_size_max);
    given.grime.noise = std::numeric_limits<float>::quiet_NaN();
    given.grime.noise_size = 0.01f;
    GIANT_CHECK(grime_of(given).noise == 0.25f && grime_of(given).noise_size == k_grime_noise_size_min);

    // Dirt from the ground: most on brick, none on dirt itself or leaves; given, within range.
    Material brick;
    brick.surface = Surface::brick;
    Material leaves;
    leaves.surface = Surface::foliage;
    GIANT_CHECK(grime_of(brick).ground == 0.5f && grime_of(brick).ground_height == 0.8f);
    GIANT_CHECK(grime_of(leaves).ground == 0.0f && grime_of(glass).ground == 0.0f);
    GIANT_CHECK(grime_of(brick).streaks == 0.35f && grime_of(brick).algae == 0.35f);
    GIANT_CHECK(grime_of(leaves).streaks == 0.0f && grime_of(leaves).algae == 0.0f && grime_of(glass).streaks == 0.0f);
    // Abandoned: never by itself; a kit placement's for a piece with none of its own; kept in range; glass dustier by it.
    GIANT_CHECK(grime_of(brick).abandoned == 0.0f && grime_of(brick, 0.7f).abandoned == 0.7f && grime_of(brick, 7.0f).abandoned == 1.0f);
    brick.grime.abandoned = 0.0f;
    GIANT_CHECK(grime_of(brick, 0.7f).abandoned == 0.0f);
    brick.grime.abandoned.reset();
    Material window;
    window.glass = true;
    GIANT_CHECK(grime_of(window).dust == k_glass_dust && grime_of(window, 1.0f).dust > 0.8f && grime_of(window, 1.0f).dust <= 1.0f);
    window.grime.dust = 0.0f;
    GIANT_CHECK(grime_of(window, 1.0f).dust == 0.0f);
    brick.grime.streaks = 3.0f;
    brick.grime.algae = -1.0f;
    GIANT_CHECK(grime_of(brick).streaks == 1.0f && grime_of(brick).algae == 0.0f);
    brick.grime.ground = 3.0f;
    brick.grime.ground_height = 0.0f;
    GIANT_CHECK(grime_of(brick).ground == 1.0f && grime_of(brick).ground_height == k_grime_ground_height_min);

    Scene scene;
    Entity wall = named("Wall");
    wall.material.grime.noise = 0.5f;
    wall.material.grime.noise_size = 8.0f;
    wall.material.grime.ground = 0.7f;
    wall.material.grime.ground_height = 1.5f;
    wall.material.grime.seam = 0.2f;
    wall.material.grime.streaks = 0.9f;
    wall.material.grime.algae = 0.1f;
    wall.material.grime.abandoned = 0.6f;
    scene.add(wall);
    scene.add(named("Rock"));
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"noise\"") && contains(text, "\"noise_size\""));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.grime.noise == 0.5f && loaded.find(1)->material.grime.noise_size == 8.0f);
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.grime == wall.material.grime);
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.grime == Grime{});
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"grime": {"noise_size": 0.1}}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "noise_size"));
    error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"grime": {"noise": -1}}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "noise"));
}

GIANT_TEST("world: glass's wear is automatic on glass alone, kept in range, and saved only when given") {
    Material glass;
    glass.glass = true;
    const GrimeValues automatic = grime_of(glass);
    GIANT_CHECK(automatic.smudges == k_glass_smudges && automatic.prints == k_glass_prints &&
                automatic.dust == k_glass_dust && automatic.spots == k_glass_spots);
    // None of the rest on glass, and none of glass's on anything else (a window's surface without glass is drawn solid).
    GIANT_CHECK(automatic.copy_tone == 0.0f && automatic.noise == 0.0f && automatic.ground == 0.0f && automatic.seam == 0.0f);
    Material pane;
    pane.surface = Surface::glass;
    GIANT_CHECK(grime_of(pane).smudges == 0.0f && grime_of(pane).prints == 0.0f);
    Material skin;
    skin.skin = SkinLook{};
    GIANT_CHECK(grime_of(skin).dust == 0.0f);
    // Given: kept, 0 turns it off, never past 1, not a number is automatic.
    glass.grime.prints = 0.0f;
    glass.grime.dust = 3.0f;
    glass.grime.spots = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(grime_of(glass).prints == 0.0f && grime_of(glass).dust == 1.0f && grime_of(glass).spots == k_glass_spots);

    Scene scene;
    Entity cup = named("Cup");
    cup.material.glass = true;
    cup.material.grime.prints = 0.75f;
    cup.material.grime.smudges = 0.0f;
    scene.add(cup);
    Entity window = named("Window");
    window.material.glass = true;
    scene.add(window); // automatic: nothing saved
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"prints\": 0.75") && contains(text, "\"smudges\": 0") && !contains(text, "\"dust\""));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.grime.prints == 0.75f && loaded.find(1)->material.grime.smudges == 0.0f &&
                !loaded.find(1)->material.grime.dust.has_value());
    GIANT_CHECK(loaded.find(2) && loaded.find(2)->material.grime == Grime{});
    GIANT_CHECK(save_scene(loaded) == text);
    Scene bad;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"grime": {"spots": 1.5}}}]})", bad);
    GIANT_CHECK(error.has_value() && contains(error->message, "spots"));
}

GIANT_TEST("world: skin saves and loads, only when set, and is checked") {
    Scene scene;
    Entity face = named("Face");
    SkinLook skin;
    skin.scatter = 0.02f;
    skin.strength = 0.8f;
    skin.lobe_roughness[0] = 0.6f;
    skin.lobe_roughness[1] = 1.5f;
    skin.lobe_mix = 0.2f;
    skin.transmission = 0.5f;
    skin.detail_normal = "maps/pores.png";
    skin.detail_tiling = 32.0f;
    skin.detail_strength = 0.4f;
    skin.gloss = 0.85f;
    skin.detail_green_down = true;
    skin.displacement = "maps/heights.png";
    skin.displacement_depth = 0.002f;
    skin.relief_levels = 3;
    skin.transmission_map = "maps/thin.png";
    skin.shine.mask = "maps/spec.png";
    skin.shine.cavity_map = "maps/cavity.png";
    skin.shine.cavity = 0.25f;
    skin.shine.areas = {{"maps/nose.png", {1.5f, 0.75f, 1.0f, 0.0f}}, {"maps/neck.png", {2.0f, 1.0f, 1.0f, 1.0f}}};
    skin.shine.wet = 0.5f;
    skin.shine.wet_spots = {{0.0f, 0.25f, 0.125f, 1.0f}, {0.875f, 0.25f, 1.0f, 1.0f}};
    face.material.skin = skin;
    scene.add(face);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "hands";
    ScatterItem hand;
    hand.material.skin = SkinLook{};
    layer.items.push_back(hand);
    scene.scatter.push_back(layer);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"skin\"") != text.rfind("\"skin\"")); // the face's and the hand's, not the rock's
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.skin == skin);
    GIANT_CHECK(loaded.find(2) && !loaded.find(2)->material.skin);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.skin == SkinLook{});
    GIANT_CHECK(save_scene(loaded) == text);
    // Fields left out take their defaults.
    Scene sparse;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"skin": {"scatter": 0.03}}}]})",
                            sparse)
                     .has_value());
    GIANT_CHECK(sparse.find(1) && sparse.find(1)->material.skin && sparse.find(1)->material.skin->scatter == 0.03f &&
                sparse.find(1)->material.skin->transmission == 1.0f && sparse.find(1)->material.skin->detail_tiling == 16.0f &&
                sparse.find(1)->material.skin->detail_strength == 1.0f && sparse.find(1)->material.skin->gloss == 1.0f);
    GIANT_CHECK(sparse.find(1)->material.skin->displacement.empty() &&
                sparse.find(1)->material.skin->displacement_depth == 0.0f && sparse.find(1)->material.skin->relief_levels == 5);
    // (Full strength, the default, is left out of the file: scenes saved before it read the same; so is relief's.)
    const std::string sparse_text = save_scene(sparse);
    GIANT_CHECK(sparse_text.find("detail_strength") == std::string::npos && sparse_text.find("gloss") == std::string::npos);
    GIANT_CHECK(sparse_text.find("displacement") == std::string::npos && sparse_text.find("relief_levels") == std::string::npos);
    GIANT_CHECK(sparse.find(1)->material.skin->transmission_map.empty() && sparse_text.find("transmission_map") == std::string::npos);
    GIANT_CHECK(sparse.find(1)->material.skin->shine.empty() && sparse_text.find("shine") == std::string::npos);
    for (const char* bad_skin : {R"({"scatter": 0.5})", R"({"lobe_roughness": [0.05, 1]})", R"({"lobe_roughness": [1]})",
                                 R"({"transmission": 2})", R"({"detail_tiling": 0.5})", R"({"detail_strength": 1.5})", R"({"gloss": -0.1})", R"({"glow": 1})",
                                 R"({"displacement_depth": 0.5})", R"({"displacement_depth": -0.001})", R"({"relief_levels": 7})",
                                 R"({"relief_levels": 2.5})", R"({"displacement": 3})",
                                 R"({"shine": {"cavity": 2}})", R"({"shine": {"wet": 2}})", R"({"shine": {"wet_spots": 1}})",
                                 R"({"shine": {"wet_spots": [[0, 0, 1]]}})", R"({"shine": {"wet_spots": [[0, 0, 1, 1.5]]}})",
                                 R"({"shine": {"wet_spots": [[0,0,1,1],[0,0,1,1],[0,0,1,1],[0,0,1,1],[0,0,1,1]]}})", R"({"shine": {"other": 1}})", R"({"shine": {"areas": 3}})",
                                 R"({"shine": {"areas": [{"gloss": [1, 1, 1, 1]}]}})", R"({"shine": {"areas": [{"mask": "a", "gloss": [1, 1, 1]}]}})",
                                 R"({"shine": {"areas": [{"mask": "a", "gloss": [1, 1, 1, 3]}]}})",
                                 R"({"shine": {"areas": [{"mask": "a", "gloss": [1, 1, 1, 1]}, {"mask": "a", "gloss": [1, 1, 1, 1]}, {"mask": "a", "gloss": [1, 1, 1, 1]}, {"mask": "a", "gloss": [1, 1, 1, 1]}]}})"}) {
        Scene bad;
        const std::string json = std::string(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"skin": )") +
                                 bad_skin + "}}]}";
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, "skin"));
    }
}

GIANT_TEST("world: an eye saves and loads, only when set, is checked, and is never skin too") {
    Scene scene;
    Entity ball = named("Eye");
    EyeLook eye;
    eye.iris_radius = 0.2f;
    eye.pupil_radius = 0.4f;
    eye.iris_depth = 0.25f;
    eye.limbal = 0.1f;
    eye.limbal_darkness = 0.5f;
    eye.iris_color = {0.5f, 0.25f, 0.125f};
    eye.painted = true;
    eye.cornea_roughness = 0.1f;
    eye.bulge = 0.5f;
    eye.shade = 0.25f;
    eye.shade_color = {0.5f, 0.45f, 0.4f};
    eye.white_brightness = 0.65f;
    eye.iris_brightness = 0.8f;
    eye.shade_from = 0.1f;
    eye.shade_to = 0.25f;
    eye.lid_shade = 0.3f;
    eye.lid_color = {0.5f, 0.4f, 0.4f};
    eye.lid_from = -0.1f; // (below the centre)
    eye.lid_to = 0.35f;
    eye.lid_angle = -90.0f;
    eye.tear_line = 0.75f;
    eye.tear_width = 0.03125f;
    eye.limbal_from = 0.5f;
    eye.limbal_to = 1.75f;
    eye.white_from = 0.6f;
    eye.white_to = 0.875f;
    eye.white_color = {0.75f, 0.625f, 0.5f};
    ball.material.eye = eye;
    scene.add(ball);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "eyes";
    ScatterItem item;
    item.material.eye = EyeLook{};
    layer.items.push_back(item);
    scene.scatter.push_back(layer);
    Kit kit;
    kit.name = "head";
    KitPiece piece;
    piece.material.eye = eye;
    piece.material.eye->bulge = 0.75f;
    kit.pieces.push_back(piece);
    scene.kits.push_back(kit);
    const std::string text = save_scene(scene);
    usize eyes = 0; // the ball's, the item's and the piece's, not the rock's
    for (usize at = text.find("\"eye\""); at != std::string::npos; at = text.find("\"eye\"", at + 1)) ++eyes;
    GIANT_CHECK(eyes == 3);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.eye == eye);
    GIANT_CHECK(loaded.find(2) && !loaded.find(2)->material.eye);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.eye == EyeLook{});
    GIANT_CHECK(loaded.kits.size() == 1 && loaded.kits[0].pieces[0].material.eye == piece.material.eye);
    GIANT_CHECK(save_scene(loaded) == text);
    // Fields left out take their defaults.
    Scene sparse;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"eye": {"bulge": 0.5}}}]})",
                            sparse)
                     .has_value());
    GIANT_CHECK(sparse.find(1) && sparse.find(1)->material.eye && sparse.find(1)->material.eye->bulge == 0.5f &&
                sparse.find(1)->material.eye->iris_radius == 0.15f && !sparse.find(1)->material.eye->painted &&
                sparse.find(1)->material.eye->white_brightness == 1.0f && sparse.find(1)->material.eye->shade_color == Vec3{});
    // (The colour and brightnesses at their defaults are left out of the file: scenes saved before them read the same.)
    GIANT_CHECK(save_scene(sparse).find("white_brightness") == std::string::npos && save_scene(sparse).find("shade_color") == std::string::npos &&
                save_scene(sparse).find("lid_") == std::string::npos && save_scene(sparse).find("tear_") == std::string::npos && save_scene(sparse).find("limbal_to") == std::string::npos &&
                save_scene(sparse).find("white_to") == std::string::npos);
    for (const char* bad_eye : {R"({"iris_radius": 0.9})", R"({"iris_depth": 0.8})", R"({"iris_color": [1, 2, 0]})",
                                R"({"iris_color": [1, 1]})", R"({"cornea_roughness": 0.01})", R"({"lashes": 1})",
                                R"({"white_brightness": 3})", R"({"shade_color": [0, 0, 2]})",
                                R"({"shade_from": 0.3, "shade_to": 0.2})", R"({"shade_to": 0.01})", R"({"lid_shade": 2})",
                                R"({"lid_from": 0.4, "lid_to": 0.2})", R"({"lid_from": -1.5})", R"({"lid_angle": 270})",
                                R"({"tear_line": 1.5})", R"({"tear_width": 0})", R"({"tear_width": 0.5})",
                                R"({"limbal_from": 1, "limbal_to": 0.5})", R"({"limbal_to": 5})",
                                R"({"white_from": 1, "white_to": 0.5})", R"({"white_to": 5})", R"({"white_color": [1, 1, 2]})"}) {
        Scene bad;
        const std::string json = std::string(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"eye": )") +
                                 bad_eye + "}}]}";
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, "eye"));
    }
    Scene both;
    const auto error = load_scene(
        R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"skin": {}, "eye": {}}}]})", both);
    GIANT_CHECK(error.has_value() && contains(error->message, "not both"));
    // Set both in code, the eye alone is saved, so the file still loads.
    Scene two;
    Entity twice = named("Both");
    twice.material.skin = SkinLook{};
    twice.material.eye = eye;
    two.add(twice);
    Scene one;
    GIANT_CHECK(!load_scene(save_scene(two), one).has_value());
    GIANT_CHECK(one.find(1) && one.find(1)->material.eye == eye && !one.find(1)->material.skin);
    for (const char* elsewhere :
         {R"({"format": "giant-scene", "version": 1, "scatter": [{"name": "s", "items": [{"material": {"skin": {}, "eye": {}}}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"material": {"skin": {}, "eye": {}}}]}]})"}) {
        Scene refused;
        const auto both_error = load_scene(elsewhere, refused);
        GIANT_CHECK(both_error.has_value() && contains(both_error->message, "not both"));
    }
}

GIANT_TEST("world: hair cards save and load with entities, scatter items and kit pieces, are checked, and are "
           "never skin or an eye too") {
    Scene scene;
    Entity hair = named("Hair");
    HairCardLook look;
    look.shine = 2.0f;
    look.second_shine = 0.25f;
    look.shift = -0.25f;
    look.backlight = 0.75f;
    look.root_darkness = 0.5f;
    look.strands = 48.0f;
    look.variation = 0.125f;
    look.depth_shade = 0.25f;
    look.along_u = true;
    look.flip = true;
    hair.material.hair_cards = look;
    scene.add(hair);
    scene.add(named("Rock"));
    ScatterLayer layer;
    layer.name = "wigs";
    ScatterItem item;
    item.material.hair_cards = HairCardLook{};
    layer.items.push_back(item);
    scene.scatter.push_back(layer);
    Kit kit;
    kit.name = "head";
    KitPiece piece;
    piece.material.hair_cards = look;
    piece.material.hair_cards->strands = 200.0f;
    kit.pieces.push_back(piece);
    scene.kits.push_back(kit);
    const std::string text = save_scene(scene);
    usize count = 0; // the hair's, the item's and the piece's, not the rock's
    for (usize at = text.find("\"hair_cards\""); at != std::string::npos; at = text.find("\"hair_cards\"", at + 1)) ++count;
    GIANT_CHECK(count == 3);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.hair_cards == look);
    GIANT_CHECK(loaded.find(2) && !loaded.find(2)->material.hair_cards);
    GIANT_CHECK(loaded.scatter.size() == 1 && loaded.scatter[0].items[0].material.hair_cards == HairCardLook{});
    GIANT_CHECK(loaded.kits.size() == 1 && loaded.kits[0].pieces[0].material.hair_cards == piece.material.hair_cards);
    GIANT_CHECK(save_scene(loaded) == text);
    // Fields left out take their defaults.
    Scene sparse;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"hair_cards": {"shine": 0.5}}}]})",
                            sparse)
                     .has_value());
    const Entity* e = sparse.find(1);
    GIANT_CHECK(e != nullptr && e->material.hair_cards && e->material.hair_cards->shine == 0.5f &&
                e->material.hair_cards->strands == 96.0f && !e->material.hair_cards->along_u &&
                !e->material.hair_cards->flip);
    for (const char* bad_look : {R"({"shine": 9})", R"({"shift": 0.75})", R"({"strands": 0})", R"({"backlight": -1})",
                                 R"({"along_u": 1})", R"({"curls": 1})"}) {
        Scene bad;
        const std::string json =
            std::string(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"hair_cards": )") +
            bad_look + "}}]}";
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, "hair_cards"));
    }
    for (const char* two :
         {R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"skin": {}, "hair_cards": {}}}]})",
          R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"eye": {}, "hair_cards": {}}}]})",
          R"({"format": "giant-scene", "version": 1, "scatter": [{"name": "s", "items": [{"material": {"eye": {}, "hair_cards": {}}}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"material": {"skin": {}, "hair_cards": {}}}]}]})"}) {
        Scene refused;
        const auto error = load_scene(two, refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "not two of them"));
    }
    // Set with skin or an eye in code, the other alone is saved, so the file still loads.
    Scene both;
    Entity skinned = named("Skin");
    skinned.material.skin = SkinLook{};
    skinned.material.hair_cards = look;
    both.add(skinned);
    Entity eyed = named("Eye");
    eyed.material.eye = EyeLook{};
    eyed.material.hair_cards = look;
    both.add(eyed);
    Scene one;
    GIANT_CHECK(!load_scene(save_scene(both), one).has_value());
    GIANT_CHECK(one.find(1) && one.find(1)->material.skin && !one.find(1)->material.hair_cards);
    GIANT_CHECK(one.find(2) && one.find(2)->material.eye && !one.find(2)->material.hair_cards);
}

GIANT_TEST("world: hair cards keep Character Creator's maps, ID shifts, root to tip colours and dyes, written only "
           "when set and checked on load") {
    // A plain look writes none of them (so other hair saves as before).
    Scene plain;
    Entity bare = named("Hair");
    bare.material.hair_cards = HairCardLook{};
    plain.add(bare);
    const std::string plain_text = save_scene(plain);
    for (const char* key : {"flow_map", "flow_green_down", "root_map", "id_map", "id_shift_dark", "id_shift_light", "recolor",
                            "root_tip", "root_color", "tip_color", "painted", "painted_color", "dyes"}) {
        GIANT_CHECK(plain_text.find(std::string("\"") + key + "\"") == std::string::npos);
    }
    Scene scene;
    Entity hair = named("Hair");
    HairCardLook look;
    look.flow_map = "hair/flow.png";
    look.flow_green_down = true;
    look.root_map = "hair/root.png";
    look.id_map = "hair/id.png";
    look.id_shift_dark = 0.125f;
    look.id_shift_light = -0.25f;
    look.recolor = 1.0f;
    look.root_tip = 0.5f;
    look.root_color = {0.1f, 0.05f, 0.025f};
    look.tip_color = {0.25f, 0.125f, 0.0625f};
    look.painted = 0.875f;
    look.painted_color = {0.125f, 0.0625f, 0.25f};
    look.dyes[0].color = {0.75f, 0.5f, 0.25f};
    look.dyes[0].strength = 0.5f;
    look.dyes[0].from = 0.25f;
    look.dyes[0].peak = 0.5f;
    look.dyes[0].to = 0.75f;
    look.dyes[0].root_mask = 0.875f;
    look.dyes[0].root_mask_invert = 0.125f;
    look.dyes[1].strength = 0.25f;
    hair.material.hair_cards = look;
    scene.add(hair);
    const std::string text = save_scene(scene);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.find(1) && loaded.find(1)->material.hair_cards == look);
    GIANT_CHECK(save_scene(loaded) == text);
    // One dye given: the second keeps its default (none).
    Scene one_dye;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"hair_cards": )"
                            R"({"dyes": [{"strength": 1, "from": 0, "peak": 0.5, "to": 1}]}}}]})",
                            one_dye)
                     .has_value());
    const Entity* e = one_dye.find(1);
    GIANT_CHECK(e != nullptr && e->material.hair_cards && e->material.hair_cards->dyes[0].strength == 1.0f &&
                e->material.hair_cards->dyes[0].peak == 0.5f && e->material.hair_cards->dyes[1] == HairDye{});
    for (const char* bad_look :
         {R"({"id_shift_dark": 0.75})", R"({"id_shift_light": -0.6})", R"({"recolor": 2})", R"({"root_tip": -0.5})",
          R"({"painted": 1.5})", R"({"painted_color": [0, 0]})", R"({"root_color": [2, 0, 0]})", R"({"tip_color": [0, 0]})", R"({"flow_map": 3})", R"({"flow_green_down": 1})",
          R"({"dyes": {}})", R"({"dyes": [{}, {}, {}]})", R"({"dyes": [{"strength": 2}]})",
          R"({"dyes": [{"from": 0.5, "peak": 0.25, "to": 0.75}]})", R"({"dyes": [{"hue": 1}]})",
          R"({"dyes": [{"root_mask_invert": 1.5}]})"}) {
        Scene bad;
        const std::string json =
            std::string(R"({"format": "giant-scene", "version": 1, "entities": [{"id": 1, "material": {"hair_cards": )") +
            bad_look + "}}]}";
        const auto error = load_scene(json, bad);
        GIANT_CHECK(error.has_value() && contains(error->message, "hair_cards"));
        if (!error.has_value()) std::printf("    loaded: %s\n", bad_look);
    }
}

GIANT_TEST("world: key binds save and load with a scene and a world, only when there are some, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "key_binds"));
    scene.key_binds = {{"f1", "get_scene", "{}", ""}, {"g", "grow", R"({"id":3,"to":20.5})", "she grows"}};
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "key_binds") && contains(text, "\"to\": 20.5") && contains(text, "\"label\": \"she grows\""));
    GIANT_CHECK(count(text, "\"label\"") == 1); // (none written for a bind with none)
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.key_binds == scene.key_binds);
    GIANT_CHECK(save_scene(loaded) == text);
    // A copy and a moved scene have them; a scene loaded without any has none.
    const Scene copy = scene;
    GIANT_CHECK(copy.key_binds == scene.key_binds);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.key_binds == scene.key_binds);
    Scene assigned;
    assigned = std::move(moved);
    GIANT_CHECK(assigned.key_binds == scene.key_binds);
    GIANT_CHECK(!load_scene(save_scene(Scene{}), assigned).has_value() && assigned.key_binds.empty());
    // The world's index, the same.
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "key_binds"));
    world.key_binds = scene.key_binds;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.key_binds == world.key_binds);
    // Checked: a key and a command by name, args an object, nothing else, no key twice.
    for (const char* bad : {R"({})", R"([{}])", R"([{"key": "g"}])", R"([{"command": "grow"}])", R"([{"key": "G", "command": "grow"}])",
                            R"([{"key": "", "command": "grow"}])", R"([{"key": "g", "command": "1grow"}])",
                            R"([{"key": "g", "command": "grow now"}])", R"([{"key": "g", "command": "grow", "args": [1]}])",
                            R"([{"key": "g", "command": "grow", "held": true}])", R"([{"key": "g", "command": "grow", "label": 1}])",
                            R"([{"key": "g", "command": "grow", "label": "two\nlines"}])",
                            R"([{"key": "g", "command": "grow"}, {"key": "g", "command": "speak"}])"}) {
        Scene refused;
        refused.key_binds = {{"k", "kept", "{}", ""}};
        const auto error =
            load_scene(std::string(R"({"format": "giant-scene", "version": 1, "key_binds": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "key_binds"));
    }
    // (Too many, and args too long.)
    std::string many = "[";
    for (usize i = 0; i <= k_max_key_binds; ++i) many += std::string(i == 0 ? "" : ",") + R"({"key": "k)" + std::to_string(i) + R"(", "command": "grow"})";
    Scene refused;
    GIANT_CHECK(load_scene(R"({"format": "giant-scene", "version": 1, "key_binds": )" + many + "]}", refused).has_value());
    const std::string long_args = R"({"format": "giant-scene", "version": 1, "key_binds": [{"key": "g", "command": "grow", "args": {"text": ")" +
                                  std::string(k_max_key_bind_args, 'x') + R"("}}]})";
    GIANT_CHECK(load_scene(long_args, refused).has_value());
    // Whatever order a file has them in, they are kept by key.
    Scene sorted;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "key_binds": [{"key": "g", "command": "grow"}, {"key": "f1", "command": "speak"}]})", sorted).has_value());
    GIANT_CHECK(sorted.key_binds.size() == 2 && sorted.key_binds[0].key == "f1" && sorted.key_binds[1].key == "g");
    // What is wrong with one.
    GIANT_CHECK(key_bind_problem({"g", "grow", "{}", ""}).empty() && key_bind_problem({"left_shift", "set_footfalls", R"({"sound":1})", ""}).empty());
    GIANT_CHECK(!key_bind_problem({"g", "grow", "[]", ""}).empty() && !key_bind_problem({"g", "", "{}", ""}).empty());
    GIANT_CHECK(!key_bind_problem({"g", "grow", "{nonsense", ""}).empty() && !key_bind_problem({"g", "grow", "", ""}).empty());
    GIANT_CHECK(!key_bind_problem({"a_key_name_too_long", "grow", "{}", ""}).empty() && !key_bind_problem({"g", "_grow", "{}", ""}).empty());
    GIANT_CHECK(key_bind_problem({"g", "grow", "{}", "she grows by half again"}).empty());
    GIANT_CHECK(!key_bind_problem({"g", "grow", "{}", std::string(k_max_key_bind_label + 1, 'x')}).empty() &&
                !key_bind_problem({"g", "grow", "{}", "tab\there"}).empty());
}

GIANT_TEST("world: a player start saves and loads with a scene and a world, only when set, and is checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "player_start"));
    scene.player_start = PlayerStart{{1234567.123456789, 31.1, -72000.987654321}, -135.5f}; // (doubles: no float holds these)
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.player_start == scene.player_start);
    // A copy has it; a scene loaded without one has none.
    const Scene copy = scene;
    GIANT_CHECK(copy.player_start == scene.player_start);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.player_start == scene.player_start);
    GIANT_CHECK(!load_scene(save_scene(Scene{}), moved).has_value() && !moved.player_start);
    // The world's index, the same.
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "player_start"));
    world.player_start = scene.player_start;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.player_start == world.player_start);
    // Checked: a position is needed, of numbers, a yaw within a turn, nothing else.
    for (const char* bad : {R"({})", R"({"position": [0, 1]})", R"({"position": [0, 1, "x"]})", R"({"position": [0, 1e9, 0]})",
                            R"({"position": [0, 1, 2], "yaw": 400})", R"({"position": [0, 1, 2], "pitch": 3})", R"([1, 2, 3])"}) {
        Scene refused;
        const auto error =
            load_scene(std::string(R"({"format": "giant-scene", "version": 1, "player_start": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "player_start") && !refused.player_start);
    }
    // (Half a turn either way is within it.)
    for (const float yaw : {180.0f, -180.0f}) {
        scene.player_start->yaw_degrees = yaw;
        Scene turned;
        GIANT_CHECK(!load_scene(save_scene(scene), turned).has_value() && turned.player_start == scene.player_start);
    }
    Scene plain;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "player_start": {"position": [4, 5, 6]}})", plain).has_value());
    GIANT_CHECK(plain.player_start && plain.player_start->position == DVec3(4.0, 5.0, 6.0) && plain.player_start->yaw_degrees == 0.0f);
}

GIANT_TEST("world: a fall limit saves and loads with a scene and a world, only when set, and is checked") {
    Scene scene;
    GIANT_CHECK(!scene.fall_limit && !contains(save_scene(scene), "fall_limit"));
    scene.fall_limit = FallLimit{-72000.987654321, 2.5f}; // (a double: no float holds it)
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.fall_limit == scene.fall_limit);
    const Scene copy = scene;
    GIANT_CHECK(copy.fall_limit == scene.fall_limit);
    Scene assigned;
    assigned = scene;
    GIANT_CHECK(assigned.fall_limit == scene.fall_limit);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.fall_limit == scene.fall_limit);
    Scene taken;
    taken = std::move(moved);
    GIANT_CHECK(taken.fall_limit == scene.fall_limit);
    GIANT_CHECK(!load_scene(save_scene(Scene{}), taken).has_value() && !taken.fall_limit);
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "fall_limit"));
    world.fall_limit = scene.fall_limit;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.fall_limit == world.fall_limit);
    // Checked: a height is needed, a number within the world; a fade of 0 to 10 seconds; nothing else.
    for (const char* bad : {R"({})", R"({"height": "low"})", R"({"height": -1e9})", R"({"height": -50, "fade": -1})",
                            R"({"height": -50, "fade": 11})", R"({"height": -50, "depth": 3})", R"(-50)", R"({"fade": 1})"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "fall_limit": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "fall_limit") && !refused.fall_limit);
        WorldIndex index;
        std::string text = save_world_index(WorldIndex{});
        text.insert(text.rfind('}'), std::string(R"(, "fall_limit": )") + bad);
        GIANT_CHECK(load_world_index(text, index).has_value() && !index.fall_limit);
    }
    Scene plain;
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "fall_limit": {"height": -30}})", plain).has_value());
    GIANT_CHECK(plain.fall_limit && plain.fall_limit->height == -30.0 && plain.fall_limit->fade_seconds == 0.6f);
}

GIANT_TEST("world: how much of a show breaking makes saves and loads with a scene and a world, only what is changed, and is checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "destruction"));
    scene.destruction.dust = 0.25f;
    scene.destruction.fire = false;
    scene.destruction.most_marks = 77;
    scene.destruction.glass_shatters = false;
    GIANT_CHECK(contains(save_scene(scene), "destruction") && !contains(save_scene(scene), "fire_spread"));
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.destruction == scene.destruction);
    const Scene copy = scene;
    Scene assigned;
    assigned = scene;
    const Scene moved = std::move(loaded);
    GIANT_CHECK(copy.destruction == scene.destruction && assigned.destruction == scene.destruction && moved.destruction == scene.destruction);
    WorldIndex world, back;
    GIANT_CHECK(!contains(save_world_index(world), "destruction"));
    world.destruction = scene.destruction;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.destruction == world.destruction);
    for (const char* bad : {R"({"dust": 5})", R"({"smoke": -1})", R"({"fire": 1})", R"({"most_marks": 1.5})", R"({"most_marks": 99999})", R"({"glass_shatters": 1})", R"({"rubble": 1})", R"(3)"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "destruction": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "destruction") && refused.destruction == Destruction{});
    }
}

GIANT_TEST("world: how it runs saves and loads with a scene and a world, only what is changed, and is checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "\"run\""));
    scene.run = {0.0, 512.0, 2048.0, 65536.0};
    GIANT_CHECK(contains(save_scene(scene), "\"run\"") && !contains(save_scene(scene), "plant_radius"));
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.run == scene.run);
    const Scene copy = scene;
    Scene assigned;
    assigned = scene;
    const Scene moved = std::move(loaded);
    GIANT_CHECK(copy.run == scene.run && assigned.run == scene.run && moved.run == scene.run);
    WorldIndex world, back;
    GIANT_CHECK(!contains(save_world_index(world), "\"run\""));
    world.run = scene.run;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.run == world.run);
    for (const char* bad : {R"({"autosave_seconds": -1})", R"({"load_radius": 9000})", R"({"plant_radius": "far"})", R"({"far_radius": 1e9})", R"({"walk": 1})", R"(3)"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "run": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "run") && refused.run == RunSettings{});
    }
}

GIANT_TEST("world: characters' animation files save and load by character, sorted, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "character_animations"));
    scene.set_character_animations({{"people/Hero.fbx", {"people/Hero walk.fbx", "people/Hero idle.fbx"}},
                                    {"people/Zed.glb", {"moves/wave.glb"}}});
    GIANT_CHECK(character_animations_problem(scene.character_animations()).empty());
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"character_animations\"") && contains(text, "Hero walk.fbx"));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.character_animations() == scene.character_animations());
    GIANT_CHECK(save_scene(loaded) == text);
    const Scene copy = scene;
    GIANT_CHECK(copy.character_animations() == scene.character_animations());
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.character_animations() == scene.character_animations());
    // The world's index, the same.
    WorldIndex world;
    world.character_animations = scene.character_animations();
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() &&
                back.character_animations == world.character_animations);
    // A file written by hand out of order is read sorted by character (the files' own order kept).
    const std::string head = R"({"format": "giant-scene", "version": 1, "character_animations": )";
    Scene read;
    GIANT_CHECK(!load_scene(head + R"([{"mesh": "b.glb", "files": ["y.glb", "x.glb"]}, {"mesh": "a.glb", "files": ["z.glb"]}]})", read)
                     .has_value());
    GIANT_CHECK(read.character_animations() ==
                (std::vector<CharacterAnimations>{{"a.glb", {"z.glb"}}, {"b.glb", {"y.glb", "x.glb"}}}));
    // Refused: a character twice, a file twice, none, a path that is not text, keys it does not know.
    for (const char* bad : {R"([{"mesh": "a.glb", "files": ["x.glb"]}, {"mesh": "a.glb", "files": ["y.glb"]}]})",
                            R"([{"mesh": "a.glb", "files": ["x.glb", "x.glb"]}]})", R"([{"mesh": "a.glb", "files": []}]})",
                            R"([{"mesh": "a.glb"}]})", R"([{"mesh": "", "files": ["x.glb"]}]})",
                            R"([{"mesh": "a.glb", "files": [3]}]})", R"([{"mesh": "a.glb", "files": ["x.glb"], "speed": 2}]})",
                            R"({"mesh": "a.glb"}})"}) {
        Scene refused;
        GIANT_CHECK(load_scene(head + bad, refused).has_value());
    }
}

GIANT_TEST("world: a scene's list of characters' animation files is stamped anew whenever it is set") {
    // What the editor's mesh library follows each frame by its stamp: a new one with every change
    // (an undo putting an old list back, a loaded scene), the same one in a copy.
    Scene scene;
    GIANT_CHECK(scene.character_animations_stamp() == 0);
    scene.set_character_animations({{"a.glb", {"x.glb"}}});
    const u64 first = scene.character_animations_stamp();
    GIANT_CHECK(first != 0);
    const Scene copy = scene;
    GIANT_CHECK(copy.character_animations_stamp() == first);
    scene.set_character_animations({});
    const u64 emptied = scene.character_animations_stamp();
    GIANT_CHECK(emptied != first && emptied != 0 && scene.character_animations().empty());
    scene.set_character_animations(copy.character_animations()); // the same list put back: still a new stamp
    GIANT_CHECK(scene.character_animations_stamp() != first && scene.character_animations_stamp() != emptied);
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.character_animations() == scene.character_animations() &&
                loaded.character_animations_stamp() != scene.character_animations_stamp() && loaded.character_animations_stamp() != 0);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.character_animations().size() == 1 && loaded.character_animations_stamp() == 0 &&
                loaded.character_animations().empty());
}

GIANT_TEST("scene: list_edits goes up when the entity list changes, not when an entity does") {
    world::Scene scene;
    const u64 start = scene.list_edits();
    const world::EntityId a = scene.add(world::Entity{});
    const world::EntityId b = scene.add(world::Entity{});
    GIANT_CHECK(scene.list_edits() == start + 2);
    scene.modify(a)->name = "renamed";
    GIANT_CHECK(scene.list_edits() == start + 2);
    std::optional<world::Scene::Removed> gone = scene.remove(a);
    GIANT_CHECK(gone && scene.list_edits() == start + 3);
    std::vector<world::Scene::Removed> many = scene.remove_many(std::vector<world::EntityId>{b});
    GIANT_CHECK(scene.list_edits() == start + 4);
    scene.restore_many(std::move(many));
    GIANT_CHECK(scene.list_edits() == start + 5);
    scene.clear();
    GIANT_CHECK(scene.list_edits() == start + 6);
}

GIANT_TEST("world: look zones are saved and read back, bad ones refused; their looks fade in by depth and lay one over the other") {
    Scene scene;
    LookZone cave;
    cave.name = "cave";
    cave.shape = ReverbShape::sphere;
    cave.position = {10.0, 0.0, -5.0};
    cave.size = {30.0f, 30.0f, 30.0f};
    cave.blend = 5.0f;
    cave.strength = 0.5f;
    cave.look.temperature = -0.5f;
    cave.look.exposure = -2.0f;
    cave.look.gain = {0.5f, 1.0f, 2.0f};
    cave.look.vignette = 0.5f;
    cave.look.vignette_start = 0.2f;
    LookZone room;
    room.name = "room";
    room.yaw_degrees = 30.0f;
    room.enabled = false;
    room.look.saturation = 0.5f;
    room.look.lift = {0.0f, 0.0f, 0.25f};
    room.look.film_grain = 0.5f;
    scene.look_zones = {cave, room};
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back));
    GIANT_CHECK(back.look_zones == scene.look_zones);
    // (Only what is not a default is written.)
    GIANT_CHECK(save_scene(scene).find("contrast") == std::string::npos && save_scene(scene).find("saturation") != std::string::npos);
    WorldIndex index;
    index.look_zones = scene.look_zones;
    WorldIndex index_back;
    GIANT_CHECK(!load_world_index(save_world_index(index), index_back));
    GIANT_CHECK(index_back.look_zones == index.look_zones);
    // Refused: values out of range, not a number, a second of the same name.
    LookZone bad = cave;
    bad.look.gamma = {1.0f, 0.0f, 1.0f};
    GIANT_CHECK(!look_zone_problem(bad).empty());
    bad = cave;
    bad.look.temperature = NAN;
    GIANT_CHECK(!look_zone_problem(bad).empty());
    bad = cave;
    bad.strength = 1.5f;
    GIANT_CHECK(!look_zone_problem(bad).empty() && look_zone_problem(cave).empty());
    bad = cave;
    bad.size = {0.0f, 1.0f, 1.0f};
    GIANT_CHECK(!look_zone_problem(bad).empty());
    Scene twice;
    twice.look_zones = {cave, cave};
    Scene none;
    GIANT_CHECK(load_scene(save_scene(twice), none).has_value());
    // The weight: 0 outside, by depth over the blend, its strength at most; not enabled: none.
    GIANT_CHECK(look_zone_weight(cave, {40.0, 0.0, -5.0}) == 0.0f);
    GIANT_CHECK(std::abs(look_zone_weight(cave, {22.5, 0.0, -5.0}) - 0.25f) < 1e-4f); // (2.5 m in of 5: half of its half)
    GIANT_CHECK(look_zone_weight(cave, {10.0, 0.0, -5.0}) == 0.5f);
    GIANT_CHECK(look_zone_weight(room, {0.0, 0.0, 0.0}) == 0.0f);
    GIANT_CHECK(look_zone_weight(cave, {NAN, 0.0, 0.0}) == 0.0f);
    // The looks at a point: none there, the default (which changes nothing); in one, its share.
    usize inside = 9;
    GIANT_CHECK(look_at(scene.look_zones, {100.0, 0.0, 0.0}, &inside) == ZoneLook{} && inside == 0);
    ZoneLook in_cave = look_at(scene.look_zones, {10.0, 0.0, -5.0}, &inside);
    GIANT_CHECK(inside == 1 && in_cave.temperature == -0.25f && in_cave.exposure == -1.0f && in_cave.gain.x == 0.75f &&
                in_cave.gain.z == 1.5f && in_cave.vignette == 0.25f && in_cave.vignette_start == 0.2f && in_cave.saturation == 1.0f);
    // Two together: sums and products, whichever comes first; vignettes and grain never pass 1.
    room.enabled = true;
    room.position = {10.0, 0.0, -5.0};
    room.blend = 0.0f;
    room.look.vignette = 0.5f;
    room.look.vignette_start = 0.6f;
    room.look.temperature = 0.75f;
    const std::vector<LookZone> ab{cave, room}, ba{room, cave};
    const ZoneLook one = look_at(ab, {10.0, 0.0, -5.0}, &inside), other = look_at(ba, {10.0, 0.0, -5.0});
    GIANT_CHECK(inside == 2 && one.temperature == 0.5f && one.saturation == 0.5f && one.lift.z == 0.25f && one.film_grain == 0.5f);
    GIANT_CHECK(std::abs(one.vignette - 0.625f) < 1e-6f && one.vignette_start > 0.2f && one.vignette_start < 0.6f);
    GIANT_CHECK(std::abs(one.vignette - other.vignette) < 1e-6f && std::abs(one.vignette_start - other.vignette_start) < 1e-5f &&
                one.temperature == other.temperature && one.gain == other.gain);
    GIANT_CHECK(std::abs(one.vignette_start - (0.25f * 0.2f + 0.5f * 0.6f) / 0.75f) < 1e-5f); // (by their vignettes' shares)
    // Three, in every order: the same look, the vignette's start too.
    LookZone third = room;
    third.name = "third";
    third.look = ZoneLook{};
    third.look.vignette = 0.25f;
    third.look.vignette_start = 0.9f;
    third.look.exposure = 1.5f;
    const LookZone* const each[3] = {&cave, &room, &third};
    const int orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    ZoneLook first;
    for (int o = 0; o < 6; ++o) {
        const std::vector<LookZone> in_order{*each[orders[o][0]], *each[orders[o][1]], *each[orders[o][2]]};
        const ZoneLook got = look_at(in_order, {10.0, 0.0, -5.0});
        if (o == 0) first = got;
        GIANT_CHECK(std::abs(got.vignette - first.vignette) < 1e-6f && std::abs(got.vignette_start - first.vignette_start) < 1e-5f &&
                    std::abs(got.exposure - first.exposure) < 1e-6f && std::abs(got.gain.z - first.gain.z) < 1e-6f);
    }
    // Many together: held to what one zone may ask; vignettes and grain never pass 1.
    LookZone heavy = room;
    heavy.look = ZoneLook{};
    heavy.look.vignette = 1.0f;
    heavy.look.film_grain = 1.0f;
    heavy.look.exposure = -8.0f;
    heavy.look.temperature = 1.0f;
    heavy.look.gain = {4.0f, 0.0f, 1.0f};
    heavy.look.gamma = {4.0f, 0.25f, 1.0f};
    heavy.look.saturation = 2.0f;
    heavy.look.contrast = 2.0f;
    heavy.look.lift = {0.5f, -0.5f, 0.0f};
    const std::vector<LookZone> many(8, heavy);
    const ZoneLook most = look_at(many, {10.0, 0.0, -5.0}, &inside);
    GIANT_CHECK(inside == 8 && most.vignette == 1.0f && most.film_grain == 1.0f && most.exposure == -8.0f && most.temperature == 1.0f &&
                most.gain.x == 4.0f && most.gain.y == 0.0f && most.gamma.x == 4.0f && most.gamma.y == 0.25f && most.saturation == 2.0f &&
                most.contrast == 2.0f && most.lift.x == 0.5f && most.lift.y == -0.5f);
}

GIANT_TEST("world: sound emitters and reverb zones are saved and read back; bad ones refused; a zone's weight by depth") {
    using namespace giant::world;
    Scene scene;
    SoundEmitter radio;
    radio.name = "radio";
    radio.sound = "tone";
    radio.position = {1.0, 2.0, 3.0};
    radio.entity = 7;
    radio.loudness = 2.5f;
    radio.reach = 60.0f;
    radio.size = 1.0f;
    radio.occlude = false;
    radio.through = 0.3f;
    radio.playing = false;
    SoundEmitter plain;
    plain.name = "stream";
    plain.sound = "river";
    scene.sound_emitters = {radio, plain};
    ReverbZone cave;
    cave.name = "cave";
    cave.shape = ReverbShape::sphere;
    cave.position = {10.0, 0.0, -5.0};
    cave.size = {30.0f, 30.0f, 30.0f};
    cave.seconds = 6.0f;
    cave.wet = 0.8f;
    cave.blend = 3.0f;
    cave.enabled = false;
    ReverbZone room;
    room.name = "room";
    room.yaw_degrees = 30.0f;
    scene.reverb_zones = {cave, room};
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back));
    GIANT_CHECK(back.sound_emitters == scene.sound_emitters && back.reverb_zones == scene.reverb_zones);
    WorldIndex index;
    index.sound_emitters = scene.sound_emitters;
    index.reverb_zones = scene.reverb_zones;
    WorldIndex index_back;
    GIANT_CHECK(!load_world_index(save_world_index(index), index_back));
    GIANT_CHECK(index_back.sound_emitters == index.sound_emitters && index_back.reverb_zones == index.reverb_zones);
    // Refused: no sound, a reach under 1, a second of the same name, a zone of no size, a tail past 12 s.
    const auto refused = [](const std::string& text) {
        Scene s;
        return load_scene(text, s).has_value();
    };
    SoundEmitter bad = plain;
    bad.sound.clear();
    GIANT_CHECK(!sound_emitter_problem(bad).empty());
    bad = plain;
    bad.reach = 0.5f;
    GIANT_CHECK(!sound_emitter_problem(bad).empty());
    bad = plain;
    bad.name = "two\nlines";
    GIANT_CHECK(!sound_emitter_problem(bad).empty());
    ReverbZone bad_zone = room;
    bad_zone.size = {0.0f, 1.0f, 1.0f};
    GIANT_CHECK(!reverb_zone_problem(bad_zone).empty());
    bad_zone = room;
    bad_zone.seconds = 13.0f;
    GIANT_CHECK(!reverb_zone_problem(bad_zone).empty());
    Scene twice = scene;
    twice.sound_emitters.push_back(plain);
    GIANT_CHECK(refused(save_scene(twice)));
    // Read from text: a bad shape, a key not known, a short reach, a size of two numbers, no position.
    std::string good;
    for (const char c : save_scene(scene)) // (compact: none of its strings hold spaces)
        if (c != ' ' && c != '\n') good += c;
    GIANT_CHECK(!refused(good));
    const auto with = [&](const std::string& from, const std::string& to) {
        std::string t = good;
        const usize at = t.find(from);
        GIANT_CHECK(at != std::string::npos);
        if (at != std::string::npos) t.replace(at, from.size(), to);
        return t;
    };
    GIANT_CHECK(refused(with("\"shape\":\"sphere\"", "\"shape\":\"cone\"")));
    GIANT_CHECK(refused(with("\"name\":\"stream\"", "\"name\":\"stream\",\"pitch\":2")));
    GIANT_CHECK(refused(with("\"reach\":60.0", "\"reach\":0.5")));
    GIANT_CHECK(refused(with("\"size\":[30.0,30.0,30.0]", "\"size\":[30.0,30.0]")));
    GIANT_CHECK(refused(with("\"sound\":\"river\"", "\"sound\":\"riv\\ner\"")));
    // Weight: 0 outside, rising over the blend, 1 deeper; a box turned by its yaw.
    ReverbZone box;
    box.size = {10.0f, 4.0f, 2.0f};
    box.blend = 1.0f;
    GIANT_CHECK(reverb_zone_weight(box, {6.0, 0.0, 0.0}) == 0.0f);
    GIANT_CHECK(std::fabs(reverb_zone_weight(box, {4.5, 0.0, 0.0}) - 0.5f) < 1e-5f);
    GIANT_CHECK(reverb_zone_weight(box, {0.0, 0.0, 0.0}) == 1.0f);
    box.yaw_degrees = 90.0f; // its long side now along z
    GIANT_CHECK(reverb_zone_weight(box, {0.0, 0.0, 4.5}) > 0.4f && reverb_zone_weight(box, {4.5, 0.0, 0.0}) == 0.0f);
    // The way it turns, as a camera's (+yaw turns -Z towards -X): a box 10 long along its own -Z end,
    // turned 30 degrees, reaches towards -X.
    ReverbZone arm;
    arm.size = {1.0f, 1.0f, 10.0f};
    arm.position = {0.0, 0.0, 0.0};
    arm.yaw_degrees = 30.0f;
    arm.blend = 0.0f;
    const double s30 = 0.5, c30 = 0.8660254;
    GIANT_CHECK(reverb_zone_weight(arm, {-4.0 * s30, 0.0, -4.0 * c30}) == 1.0f);
    GIANT_CHECK(reverb_zone_weight(arm, {4.0 * s30, 0.0, -4.0 * c30}) == 0.0f);
    // A blend past half the smallest side: full at the middle.
    ReverbZone small;
    small.size = {1.0f, 1.0f, 1.0f};
    small.blend = 1.0f;
    GIANT_CHECK(reverb_zone_weight(small, {0.0, 0.0, 0.0}) == 1.0f);
    ReverbZone ball;
    ball.shape = ReverbShape::sphere;
    ball.size = {10.0f, 10.0f, 10.0f};
    ball.blend = 0.0f;
    GIANT_CHECK(reverb_zone_weight(ball, {0.0, 4.9, 0.0}) == 1.0f && reverb_zone_weight(ball, {0.0, 5.1, 0.0}) == 0.0f);
}

GIANT_TEST("world: camera rigs save and load with a scene and a world, only when there are some, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "camera_rigs"));
    CameraRig a;
    a.name = "behind her";
    a.target = 42;
    a.offset = {1.0f, 3.0f, -9.0f};
    a.damping = 0.4f;
    a.fov_degrees = 50.0f;
    CameraRig b;
    b.name = "round";
    b.kind = CameraRigKind::orbit;
    b.distance = 30.0f;
    b.orbit_speed = -15.0f;
    b.collide = false;
    b.sway = 1.5f;
    CameraRig c;
    c.name = "tower";
    c.kind = CameraRigKind::fixed;
    c.position = {12.5, 40.0, -3e6};
    c.look_at = false;
    c.yaw_degrees = 30.0f;
    c.pitch_degrees = -45.0f;
    scene.camera_rigs = {a, b, c};
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"camera_rigs\"") && contains(text, "behind her") && contains(text, "\"orbit_speed\": -15"));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.camera_rigs == scene.camera_rigs);
    GIANT_CHECK(save_scene(loaded) == text);
    const Scene copy = scene;
    GIANT_CHECK(copy.camera_rigs == scene.camera_rigs);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.camera_rigs == scene.camera_rigs);
    Scene assigned;
    assigned = std::move(moved);
    GIANT_CHECK(assigned.camera_rigs == scene.camera_rigs);
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "camera_rigs"));
    world.camera_rigs = scene.camera_rigs;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.camera_rigs == world.camera_rigs);
    for (const char* bad : {R"({})", R"([{}])", R"([{"name": "x", "kind": "crane"}])", R"([{"name": "x", "distance": 0.1}])",
                            R"([{"name": "x", "pitch": 90}])", R"([{"name": "x", "fov": 5}])", R"([{"name": "x", "target": -1}])",
                            R"([{"name": "x"}, {"name": "x"}])", R"([{"name": "x", "zoom": 1}])", R"([{"name": "a\nb"}])"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "camera_rigs": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "camera_rigs"));
    }
}

GIANT_TEST("world: trigger zones hold what is inside them, turned by their yaw; a sphere by its size across") {
    TriggerZone box;
    box.name = "door";
    box.position = {100.0, 5.0, -20.0};
    box.size = {4.0f, 2.0f, 1.0f};
    GIANT_CHECK(trigger_problem(box).empty());
    GIANT_CHECK(trigger_contains(box, {100.0, 5.0, -20.0}) && trigger_contains(box, {101.9, 5.9, -19.6}));
    GIANT_CHECK(!trigger_contains(box, {102.1, 5.0, -20.0}) && !trigger_contains(box, {100.0, 6.1, -20.0}) &&
                !trigger_contains(box, {100.0, 5.0, -19.4}));
    // Turned a quarter: its long side runs along z.
    box.yaw_degrees = 90.0f;
    GIANT_CHECK(trigger_contains(box, {100.0, 5.0, -21.9}) && !trigger_contains(box, {101.9, 5.0, -20.0}));
    TriggerZone ball;
    ball.name = "pool";
    ball.shape = TriggerShape::sphere;
    ball.size = {10.0f, 1.0f, 1.0f};
    GIANT_CHECK(trigger_contains(ball, {3.0, 3.0, 2.0}) && !trigger_contains(ball, {3.0, 3.0, 3.0}));
    // Checked: a name, a size, a finite place, a cooldown, ids once, commands as a key's.
    for (int i = 0; i < 10; ++i) {
        TriggerZone bad = box;
        if (i == 0) bad.name.clear();
        if (i == 1) bad.size.y = 0.0f;
        if (i == 2) bad.position.x = std::numeric_limits<double>::infinity();
        if (i == 3) bad.cooldown = 4000.0f;
        if (i == 4) bad.entities = {3, 3};
        if (i == 5) bad.on_enter = {{"grow now", "{}"}};
        if (i == 6) bad.on_exit = {{"grow", "[1]"}};
        if (i == 7) bad.on_enter.assign(k_max_trigger_actions + 1, TriggerAction{"grow", "{}"});
        if (i == 8) bad.name = "two\nlines";
        if (i == 9) bad.who = TriggerWho::entities; // (with none listed)
        GIANT_CHECK(!trigger_problem(bad).empty());
    }
}

GIANT_TEST("world: use points save and load with a scene and a world, only when there are some, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "\"uses\""));
    UsePoint a;
    a.name = "gate lever";
    a.position = {1.5, 1.0, 3e6};
    a.label = "{#use.gate}";
    a.actions = {{"play_animation", R"({"id":"$other"})"}, {"show_toast", R"({"text":"it creaks"})"}};
    a.once = true;
    UsePoint b;
    b.name = "her hand";
    b.entity = 7;
    b.reach = 40.0f;
    b.enabled = false;
    b.cooldown = 2.5f;
    b.look = false;
    b.through_walls = true;
    scene.uses = {a, b};
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"uses\"") && contains(text, "it creaks") && contains(text, "\"once\": true") &&
                contains(text, "\"look\": false") && contains(text, "\"through_walls\": true") && contains(text, "\"entity\": 7"));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.uses == scene.uses);
    GIANT_CHECK(save_scene(loaded) == text);
    const Scene copy = scene;
    GIANT_CHECK(copy.uses == scene.uses);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.uses == scene.uses);
    Scene assigned;
    assigned = std::move(moved);
    GIANT_CHECK(assigned.uses == scene.uses);
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "\"uses\""));
    world.uses = scene.uses;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.uses == world.uses);
    const std::string p = R"("position": [0, 0, 0])";
    // (An empty scene's text with `uses` put in: all else about it is right.)
    const std::string empty_text = save_scene(Scene{});
    const auto with_uses = [&](const std::string& uses) { return "{\"uses\": " + uses + "," + empty_text.substr(empty_text.find('{') + 1); };
    for (const std::string& bad :
         {std::string(R"({})"), std::string(R"([{}])"), std::string(R"([{"name": "x"}])"), "[{\"name\": \"x\", " + p + "}, {\"name\": \"x\", " + p + "}]",
          "[{\"name\": \"x\", \"reach\": 0, " + p + "}]", "[{\"name\": \"x\", \"reach\": 5000, " + p + "}]",
          std::string(R"([{"name": "x", "entity": 0}])"), std::string(R"([{"name": "x", "entity": -3}])"),
          "[{\"name\": \"x\", \"label\": \"a\\nb\", " + p + "}]", "[{\"name\": \"x\", \"actions\": [{\"args\": {}}], " + p + "}]",
          "[{\"name\": \"x\", \"actions\": [{\"command\": \"grow\", \"when\": 1}], " + p + "}]",
          "[{\"name\": \"x\", \"cooldown\": -1, " + p + "}]", "[{\"name\": \"x\", \"colour\": 1, " + p + "}]", "[{\"name\": \"\", " + p + "}]"}) {
        Scene refused;
        GIANT_CHECK(load_scene(with_uses(bad), refused).has_value());
    }
    {
        Scene fine; // (the least a point needs: a name and a place, or an entity it is on)
        GIANT_CHECK(!load_scene(with_uses(R"([{"name": "x", "position": [0, 0, 0]}, {"name": "y", "entity": 4}])"), fine).has_value() &&
                    fine.uses.size() == 2);
    }
    UsePoint odd;
    odd.name = "x";
    GIANT_CHECK(use_problem(odd).empty());
    odd.reach = 0.01f;
    GIANT_CHECK(!use_problem(odd).empty());
    odd.reach = 2.0f;
    odd.label.assign(81, 'a');
    GIANT_CHECK(!use_problem(odd).empty());
    odd.label.clear();
    odd.actions.assign(9, {"grow", "{}"});
    GIANT_CHECK(!use_problem(odd).empty());
    odd.actions = {{"grow", "[]"}};
    GIANT_CHECK(!use_problem(odd).empty());
}

GIANT_TEST("world: nav links save and load with a scene and a world, only when there are some, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "nav_links"));
    NavLink a;
    a.name = "gap by the mill";
    a.from = {1.5, 12.0, 3e6};
    a.to = {7.5, 12.0, 3e6 + 2.0};
    NavLink b;
    b.name = "ledge";
    b.from = {10.0, 8.0, 0.0};
    b.to = {12.0, 2.0, 0.0};
    b.kind = NavLinkKind::drop;
    b.cost = 4.0f;
    b.enabled = false;
    NavLink c = a;
    c.name = "ladder";
    c.kind = NavLinkKind::climb;
    c.both_ways = true;
    c.together = true;
    c.clip = "hand over hand";
    scene.nav_links = {a, b, c};
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"nav_links\"") && contains(text, "gap by the mill") && contains(text, "\"kind\": \"drop\"") &&
                contains(text, "\"both_ways\": true") && contains(text, "\"together\": true") && contains(text, "\"enabled\": false") &&
                contains(text, "\"clip\": \"hand over hand\"") && text.find("\"clip\"") == text.rfind("\"clip\"")); // (only where one is named)
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.nav_links == scene.nav_links);
    Scene copy(scene);
    GIANT_CHECK(copy.nav_links == scene.nav_links);
    Scene moved(std::move(copy));
    GIANT_CHECK(moved.nav_links == scene.nav_links);
    Scene assigned;
    assigned = std::move(moved);
    GIANT_CHECK(assigned.nav_links == scene.nav_links);
    GIANT_CHECK(!load_scene(save_scene(Scene{}), assigned).has_value() && assigned.nav_links.empty());
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "nav_links"));
    world.nav_links = scene.nav_links;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.nav_links == world.nav_links);
    GIANT_CHECK(nav_link_problem(a).empty() && nav_link_kind_from_string("climb") == NavLinkKind::climb && !nav_link_kind_from_string("swim"));
    NavLink named = a;
    named.clip = std::string(k_max_name_bytes, 'c');
    GIANT_CHECK(nav_link_problem(named).empty());
    named.clip += 'c';
    GIANT_CHECK(contains(nav_link_problem(named), "clip must be at most"));
    named.clip = "two\nlines";
    GIANT_CHECK(contains(nav_link_problem(named), "one line"));
    scene.nav_links = {named};
    GIANT_CHECK(load_scene(save_scene(scene), loaded).has_value()); // (a file that names one is refused whole)
    scene.nav_links = {a, b, c};
    NavLink wrong = a;
    wrong.to = a.from + DVec3(0.0, 5.0, 0.1);
    GIANT_CHECK(contains(nav_link_problem(wrong), "a metre apart"));
    wrong.to = a.from + DVec3(65.0, 0.0, 0.0);
    GIANT_CHECK(contains(nav_link_problem(wrong), "64 m"));
    wrong = a;
    wrong.cost = std::nanf("");
    GIANT_CHECK(contains(nav_link_problem(wrong), "cost"));
    for (const char* bad : {R"({})", R"([{}])", R"([{"name": "x", "from": [0, 0, 0], "to": [0, 0, 0]}])",
                            R"([{"name": "x", "from": [0, 0, 0], "to": [3, 0, 0], "kind": "swim"}])",
                            R"([{"name": "x", "from": [0, 0, 0], "to": [3, 0, 0], "cost": -1}])",
                            R"([{"name": "x", "from": [0, 0, 0], "to": [3, 0, 0], "speed": 2}])",
                            R"([{"name": "x", "from": [0, 0, 0], "to": [300, 0, 0]}])",
                            R"([{"name": "x", "from": [0, 0, 0], "to": [3, 0, 0]}, {"name": "x", "from": [0, 0, 0], "to": [3, 0, 0]}])"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "nav_links": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "nav_links"));
    }
}

GIANT_TEST("world: trigger zones save and load with a scene and a world, only when there are some, and are checked") {
    Scene scene;
    GIANT_CHECK(!contains(save_scene(scene), "triggers"));
    TriggerZone a;
    a.name = "cave";
    a.position = {1.5, -2.0, 3e6};
    a.size = {6.0f, 3.0f, 8.0f};
    a.yaw_degrees = 30.0f;
    a.on_enter = {{"show_toast", R"({"text":"dark in here"})"}, {"play_sound", "{}"}};
    a.on_exit = {{"stop_sounds", "{}"}};
    a.once = true;
    TriggerZone b;
    b.name = "her square";
    b.shape = TriggerShape::sphere;
    b.who = TriggerWho::entities;
    b.entities = {7, 12};
    b.enabled = false;
    b.cooldown = 2.5f;
    b.each = false;
    b.on_enter = {{"growth_pulse", "{}"}};
    scene.triggers = {a, b};
    const std::string text = save_scene(scene);
    GIANT_CHECK(contains(text, "\"triggers\"") && contains(text, "dark in here") && contains(text, "\"once\": true") &&
                contains(text, "\"each\": false"));
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value() && loaded.triggers == scene.triggers);
    GIANT_CHECK(save_scene(loaded) == text);
    const Scene copy = scene;
    GIANT_CHECK(copy.triggers == scene.triggers);
    Scene moved = std::move(loaded);
    GIANT_CHECK(moved.triggers == scene.triggers);
    Scene assigned;
    assigned = std::move(moved);
    GIANT_CHECK(assigned.triggers == scene.triggers);
    GIANT_CHECK(!load_scene(save_scene(Scene{}), assigned).has_value() && assigned.triggers.empty());
    WorldIndex world;
    GIANT_CHECK(!contains(save_world_index(world), "triggers"));
    world.triggers = scene.triggers;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(world), back).has_value() && back.triggers == world.triggers);
    for (const char* bad : {R"({})", R"([{}])", R"([{"name": "x", "shape": "cone"}])", R"([{"name": "x", "who": "birds"}])",
                            R"([{"name": "x", "size": [0, 1, 1]}])", R"([{"name": "x", "on_enter": [{"command": "grow", "when": 1}]}])",
                            R"([{"name": "x", "on_enter": [{"args": {}}]}])", R"([{"name": "x", "entities": [-1]}])",
                            R"([{"name": "x"}, {"name": "x"}])", R"([{"name": "x", "sound": 1}])"}) {
        Scene refused;
        const auto error = load_scene(std::string(R"({"format": "giant-scene", "version": 1, "triggers": )") + bad + "}", refused);
        GIANT_CHECK(error.has_value() && contains(error->message, "triggers"));
    }
}

GIANT_TEST("world: a pre-cut kit's levels, hulls and what each piece is made of save and load, and bad ones are refused") {
    Scene scene;
    Kit kit;
    kit.name = "Pillar";
    kit.breakable = true;
    KitPiece whole;
    whole.name = "Pillar_whole";
    whole.shape = Shape::mesh;
    whole.mesh = "pillar.glb|Pillar_whole";
    whole.whole = true;
    KitPiece top;
    top.name = "L1_top";
    top.shape = Shape::mesh;
    top.mesh = "pillar.glb|L1_top";
    top.level = 1;
    top.hull = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.0f, 0.5f, -0.5f}, {0.125f, 0.1f, 0.5f},
                {1.5f, -0.5f, -0.5f},  {2.5f, -0.5f, -0.5f}, {2.0f, 0.5f, -0.5f}, {2.125f, 0.1f, 0.5f}, {2.0f, 0.0f, 0.75f}};
    top.hull_parts = {4, 5}; // two hulls
    top.material.surface = Surface::concrete;
    top.strength = 2500.0f;
    top.support = true;
    top.anchor = true;
    KitPiece half = top;
    half.name = "L2_top_a";
    half.mesh = "pillar.glb|L2_top_a";
    half.parent = 1;
    half.level = 2;
    half.material.surface = Surface::drywall;
    half.strength = 0.0f;
    half.support = false;
    half.anchor = false;
    kit.pieces = {whole, top, half};
    KitPiece plain; // a hand-made piece writes none of it
    plain.name = "plain";
    kit.pieces.push_back(plain);
    scene.kits.push_back(kit);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"surface\": \"drywall\"") != std::string::npos && text.find("\"whole\": true") != std::string::npos);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.kits.size() == 1 && loaded.kits[0] == kit);
    GIANT_CHECK(save_scene(loaded) == text);
    GIANT_CHECK(has_whole(kit) && !has_whole(Kit{}));
    // Drawn: the whole look while standing, the pieces once broken, a split piece's children only.
    GIANT_CHECK(piece_drawn(whole, true, false, false, false) && !piece_drawn(whole, true, true, false, false));
    GIANT_CHECK(!piece_drawn(top, true, false, false, false) && piece_drawn(top, true, true, false, false));
    GIANT_CHECK(piece_drawn(top, false, false, false, false)); // (no whole look: the pieces stand drawn)
    GIANT_CHECK(!piece_drawn(top, true, true, true, true) && piece_drawn(top, true, true, true, false));
    GIANT_CHECK(!piece_drawn(half, true, true, false, false) && piece_drawn(half, true, true, true, false));
    GIANT_CHECK(surface_from_string("plaster") == Surface::plaster && !surface_from_string("jelly"));
    GIANT_CHECK(surface_density(Surface::concrete) > surface_density(Surface::wood));
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"parent": 0}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{}, {"parent": 1}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"level": 5}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{}, {"parent": 0, "whole": true}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0]]}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0],[0,0]]}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0],[0,0,1]], "hull_parts": [5]}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0],[0,0,1]], "hull_parts": [2, 2]}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0],[0,0,1]], "hull_parts": []}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"strength": -1}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"anchor": 1}]}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
}

GIANT_TEST("world: a pre-cut piece is cut from a piece that can come loose, a level below it, 64 at most") {
    for (const char* bad_scene :
         {R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"whole": true}, {"parent": 0}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"level": 1}, {"parent": 0, "level": 3}]}]})",
          R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"hull": [[0,0,0],[1,0,0],[0,1,0],[0,0,1e300]]}]}]})"}) {
        Scene bad;
        GIANT_CHECK(load_scene(bad_scene, bad).has_value());
    }
    std::string many = R"({"format": "giant-scene", "version": 1, "kits": [{"name": "k", "pieces": [{"level": 1})";
    for (int i = 0; i < 64; ++i) many += R"(, {"parent": 0, "level": 2})";
    Scene ok;
    GIANT_CHECK(!load_scene(many + "]}]}", ok).has_value());
    Scene bad;
    GIANT_CHECK(load_scene(many + R"(, {"parent": 0, "level": 2}]}]})", bad).has_value());
}

GIANT_TEST("living buildings are kept in a scene's and a world's text with their pieces' links, and checked") {
    Building b;
    b.id = 7;
    b.name = "Mill";
    b.position = {12.5, 1.25, -3.0};
    b.yaw = 30.0f;
    b.points = {{0, 0, 1}, {12, 0, 4}, {12, 8, 2}, {0, 8, 9}};
    b.storeys = 3;
    b.look.set = "town";
    b.look.roof = "hip";
    b.look.pitch = 42.5f;
    b.look.overhang = 0.0f;
    b.look.windows = 0;
    b.look.door = b.look.stairs = b.look.floors = b.look.roof_edges = false;
    b.seed = 99;
    b.pieces = 1;
    b.gone = {3, k_max_building_key};
    Scene scene;
    scene.buildings = {b};
    Entity e;
    e.building = {7, k_max_building_key, 12345, {1.5f, 0.0f, -2.25f}, quat_from_euler({0.0f, 90.0f, 0.0f})};
    scene.add(e);
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back));
    GIANT_CHECK(back.buildings == scene.buildings && back.entities().size() == usize{1} && back.entities()[0].building == scene.entities()[0].building);
    WorldIndex index, index_back;
    index.buildings = scene.buildings;
    GIANT_CHECK(!load_world_index(save_world_index(index), index_back) && index_back.buildings == index.buildings);
    Scene copied = scene, moved;
    moved = std::move(copied);
    GIANT_CHECK(moved.buildings == scene.buildings);
    // Refused: too few points, a side's number twice or none, an unknown roof, no set, an id or a name twice.
    const auto refused = [&](auto&& change) {
        Building bad = b;
        change(bad);
        Scene s, into;
        s.buildings = {bad};
        return !building_problem(bad).empty() && load_scene(save_scene(s), into).has_value();
    };
    GIANT_CHECK(building_problem(b).empty());
    GIANT_CHECK(refused([](Building& x) { x.points.resize(2); }));
    GIANT_CHECK(refused([](Building& x) { x.points[1].side = 1; }));
    GIANT_CHECK(refused([](Building& x) { x.points[1].side = 0; }));
    GIANT_CHECK(refused([](Building& x) { x.look.roof = "dome"; }));
    GIANT_CHECK(refused([](Building& x) { x.look.set.clear(); }));
    GIANT_CHECK(refused([](Building& x) { x.storeys = 51; }));
    GIANT_CHECK(refused([](Building& x) { x.gone = {5, 4}; }));
    Scene twice, into;
    twice.buildings = {b, b};
    GIANT_CHECK(load_scene(save_scene(twice), into).has_value());
    twice.buildings[1].name = "Other";
    GIANT_CHECK(load_scene(save_scene(twice), into).has_value());
    twice.buildings[1].id = 8;
    GIANT_CHECK(!load_scene(save_scene(twice), into).has_value());
}

GIANT_TEST("building sets are kept in a scene's and a world's text, checked, and refused twice by name") {
    BuildingSet set;
    set.name = "town";
    set.width = 3.5f;
    set.thickness = 0.3f;
    set.breakable = false;
    set.pieces = {{BuildingRole::window, "packs/town/SM_Wall_Window.glb", "", 2.0f}, {BuildingRole::floor, "", "town: floor", 1.0f}};
    Scene scene;
    scene.building_sets = {set};
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back));
    GIANT_CHECK(back.building_sets == scene.building_sets);
    WorldIndex index;
    index.building_sets = scene.building_sets;
    WorldIndex index_back;
    GIANT_CHECK(!load_world_index(save_world_index(index), index_back));
    GIANT_CHECK(index_back.building_sets == index.building_sets);
    // Refused: a piece with both a mesh and a kit, or neither; a module out of range; two of one name.
    BuildingSet bad = set;
    bad.pieces[0].kit = "k";
    GIANT_CHECK(!building_set_problem(bad).empty());
    bad = set;
    bad.pieces[0].mesh.clear();
    GIANT_CHECK(!building_set_problem(bad).empty());
    bad = set;
    bad.width = 0.0f;
    GIANT_CHECK(!building_set_problem(bad).empty() && building_set_problem(set).empty());
    Scene twice;
    twice.building_sets = {set, set};
    Scene none;
    GIANT_CHECK(load_scene(save_scene(twice), none).has_value());
    // A role not known is refused in text.
    std::string text = save_scene(scene);
    const usize role = text.find("\"window\"");
    GIANT_CHECK(role != std::string::npos);
    text.replace(role, 8, "\"turret\"");
    GIANT_CHECK(load_scene(text, none).has_value());
}

GIANT_TEST("what a material is made of is guessed from its name, its images' names, then its look") {
    const auto guess = [](std::string_view name, std::initializer_list<std::string_view> images = {}, float metallic = 0.0f, bool glass = false) {
        return guess_surface(name, std::span<const std::string_view>(images.begin(), images.size()), metallic, glass);
    };
    GIANT_CHECK(guess("M_RedBrick_01") == Surface::brick);
    GIANT_CHECK(guess("T_Wood_Oak") == Surface::wood);
    GIANT_CHECK(guess("oak_bark") == Surface::wood);
    GIANT_CHECK(guess("Concrete_Wall") == Surface::concrete);
    GIANT_CHECK(guess("plasterboard") == Surface::drywall); // not plaster
    GIANT_CHECK(guess("Plaster_White") == Surface::plaster);
    GIANT_CHECK(guess("stone_brick") == Surface::stone); // the first of the words as sure
    GIANT_CHECK(guess("WindowGlass") == Surface::glass);
    GIANT_CHECK(guess("RustySteelBeam") == Surface::metal);
    GIANT_CHECK(guess("Material.001") == Surface::standard);
    // The surest word wins: what it is built of over what lies on it, leaves over their tree.
    const std::pair<std::string_view, Surface> names[] = {
        {"Mossy_Rock", Surface::stone}, {"Moss_Rock_02", Surface::stone}, {"Grass_Rock", Surface::stone}, {"Dirty_Concrete", Surface::concrete},
        {"Dirt_Brick_Wall", Surface::brick}, {"Rust_Concrete", Surface::concrete}, {"Rusty_Wood", Surface::wood}, {"Rusty_Panel", Surface::metal},
        {"Muddy_Boots", Surface::standard}, {"Sandstone", Surface::stone}, {"Limestone_Wall", Surface::stone}, {"Flagstones", Surface::stone},
        {"Sandbag", Surface::standard}, {"Sandpaper", Surface::standard}, {"Rustic_Wood_Planks", Surface::wood}, {"Window_Frame_Wood", Surface::wood},
        {"MI_Window_Trim_Metal", Surface::metal}, {"Window_Frame", Surface::standard}, {"Mirror_Frame_Oak", Surface::wood}, {"Window", Surface::glass},
        {"MI_Maple_Leaf_Master", Surface::foliage}, {"OakLeaves", Surface::foliage}, {"Birch_Leaves", Surface::foliage}, {"PineNeedles", Surface::foliage},
        {"Rocket_Body", Surface::standard}, {"Rocking_Chair", Surface::standard}, {"SkinnedMesh_Mat", Surface::standard}, {"Std_Skin_Body", Surface::flesh},
        {"Beam_Steel", Surface::metal}, {"LightBeam", Surface::standard}, {"Car_Trunk", Surface::standard}, {"Pineapple", Surface::standard},
        {"Driftwood", Surface::wood}, {"MI_OLDWOOD", Surface::wood}, {"Hardwood_Floor", Surface::wood}, {"Fiberglass", Surface::standard},
        {"redbrick", Surface::brick}, {"stonewall", Surface::stone}, {"PBRStone", Surface::stone}, {"T_Bricks_D", Surface::brick},
        {"MI_Tree_Bark", Surface::wood}, {"Grass_01", Surface::foliage}, {"Ground_Sand", Surface::dirt}, {"ironwork", Surface::metal},
        {"CinderBlock", Surface::concrete}, {"Metallic_Paint", Surface::metal}};
    for (const auto& [name, surface] : names) {
        if (guess(name) != surface) std::printf("  %.*s: %s, not %s\n", static_cast<int>(name.size()), name.data(), to_string(guess(name)), to_string(surface));
        GIANT_CHECK(guess(name) == surface);
    }
    // A word inside another is no word: no iron in the environment, no slate in translate.
    GIANT_CHECK(guess("environment") == Surface::standard);
    GIANT_CHECK(guess("translate") == Surface::standard);
    // The images say when the name does not; their folders do not.
    GIANT_CHECK(guess("Material.001", {"Textures/Wood/T_Granite_D.png"}) == Surface::stone);
    GIANT_CHECK(guess("Material.001", {"tex/basecolor.png", "tex/oak_planks_normal.png"}) == Surface::wood);
    // Else the look.
    GIANT_CHECK(guess("Material.001", {}, 1.0f) == Surface::metal);
    GIANT_CHECK(guess("Material.001", {}, 0.2f, true) == Surface::glass);
    GIANT_CHECK(guess("Brick", {}, 1.0f) == Surface::brick); // the name wins over the look
}

GIANT_TEST("world: a guest is there for what looks for it, and for nothing that lists, changes, copies or saves entities") {
    Scene scene;
    const EntityId own = scene.add(named("box"));
    (void)scene.take_changes();
    Entity post = named("post");
    post.id = k_guest_entity_base + 77;
    GIANT_CHECK(is_guest(post.id) && !is_guest(own) && !is_guest(person_entity_id(5)) && !is_guest(k_max_any_entity_id + 1));
    scene.put_guest(post);
    GIANT_CHECK(scene.find_here(post.id) != nullptr && scene.find_here(post.id)->name == "post" && scene.find_here(own) == scene.find(own));
    GIANT_CHECK(scene.find(post.id) == nullptr && scene.modify(post.id) == nullptr && scene.entities().size() == 1);
    GIANT_CHECK(scene.take_changes().ids == std::vector<EntityId>{post.id});
    // Put again it is changed; a copy has none, and a scene copied or moved over it has none left.
    post.transform.position.x = 3.0;
    scene.put_guest(post);
    GIANT_CHECK(scene.guests().size() == 1 && scene.find_here(post.id)->transform.position.x == 3.0);
    GIANT_CHECK(Scene(scene).guests().empty());
    GIANT_CHECK(count(save_scene(scene), "post") == 0);
    Scene other, third;
    other.put_guest(post);
    other = scene;
    third.put_guest(post);
    third = Scene();
    GIANT_CHECK(other.guests().empty() && third.guests().empty() && other.entities().size() == 1);
    (void)scene.take_changes();
    GIANT_CHECK(scene.remove_guest(post.id) && !scene.remove_guest(post.id) && scene.find_here(post.id) == nullptr);
    GIANT_CHECK(scene.take_changes().ids == std::vector<EntityId>{post.id});
    scene.put_guest(post);
    scene.clear();
    GIANT_CHECK(scene.guests().empty());
    // What is kept of one is told, there or not.
    KeptKit kept;
    kept.entity = post.id;
    kept.kit = "post";
    CellDamage damage;
    damage.kits.push_back(kept);
    scene.set_damage({2, 3}, damage);
    std::vector<EntityId> told;
    scene.each_kept_guest([&](CellCoord c, EntityId id) {
        GIANT_CHECK((c == CellCoord{2, 3}));
        told.push_back(id);
    });
    GIANT_CHECK(told == std::vector<EntityId>{post.id});
}

// A play's entities taken back: whatever a game added, changed, took away or put back, in any order, every
// entity is as it was and in its place, with one copy kept for each however often it was touched.
GIANT_TEST("world: what a game did to the entities is taken back, all in their places") {
    u32 seed = 7;
    const auto draw = [&seed](usize n) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<usize>(seed >> 8) % n;
    };
    bool same = true, few = true;
    for (int round = 0; round < 400; ++round) {
        Scene scene;
        for (usize i = 0, n = 1 + draw(40); i < n; ++i) scene.add(named("made"));
        if (draw(2) == 0) scene.remove(1 + draw(scene.size()));
        const std::string before = save_scene(scene);
        const usize there = scene.size();
        scene.keep_entities(true);
        std::vector<Scene::Removed> out;
        usize made = 0;
        for (usize i = 0, n = draw(60); i < n; ++i) {
            const EntityId some = scene.size() == 0 ? 0 : scene.entities()[draw(scene.size())].id;
            switch (draw(6)) {
            case 0: scene.add(named("game's")); ++made; break;
            case 1:
            case 2: if (Entity* e = scene.modify(some)) e->transform.position.x += 1.0; break;
            case 3: if (auto r = scene.remove(some)) out.push_back(std::move(*r)); break;
            case 4: {
                std::vector<EntityId> ids;
                for (usize k = 0; k < 5 && scene.size() != 0; ++k) ids.push_back(scene.entities()[draw(scene.size())].id);
                (void)scene.remove_many(ids);
                break;
            }
            default:
                if (!out.empty()) {
                    scene.add(out.back().entity, out.back().index);
                    out.pop_back();
                }
            }
        }
        few = few && scene.entities_kept() <= there + made;
        scene.take_back_entities();
        // (Ids are never handed out again: only the next one may differ.)
        const auto entities_of = [](const std::string& text) { return text.substr(text.find("\"entities\"")); };
        same = same && entities_of(save_scene(scene)) == entities_of(before) && scene.entities_kept() == 0;
        for (usize i = 0; i < scene.size(); ++i) same = same && scene.find(scene.entities()[i].id) == &scene.entities()[i];
    }
    GIANT_CHECK(same && few);
}

GIANT_TEST("world: only the game's own changes are taken back, and a door moved all day keeps one copy") {
    Scene scene;
    const EntityId door = scene.add(named("door")), lamp = scene.add(named("lamp"));
    scene.keep_entities(true);
    for (int i = 0; i < 100'000; ++i) scene.modify(door)->transform.position.y += 0.1;
    GIANT_CHECK(scene.entities_kept() == 1);
    scene.keep_entities(false); // a person's
    scene.modify(lamp)->name = "street lamp";
    const EntityId bench = scene.add(named("bench"));
    scene.take_back_entities();
    GIANT_CHECK(scene.find(door)->transform.position.y == 0.0 && scene.find(lamp)->name == "street lamp" && scene.find(bench) != nullptr);
    // Thousands made and taken away by the game leave nothing; another scene put here forgets what was kept.
    scene.keep_entities(true);
    const EntityId next = scene.next_id();
    for (int i = 0; i < 10'000; ++i) scene.remove(scene.add(named("shot")));
    GIANT_CHECK(scene.entities_kept() == 0 && scene.next_id() == next);
    GIANT_CHECK(scene.add(named("box")) >= k_made_entity_base && scene.next_number() > next);
    for (int i = 0; i < 10'000; ++i) scene.add(named("crate"));
    scene.take_back_entities();
    GIANT_CHECK(scene.size() == 3);
    scene.keep_entities(true);
    scene.remove(door);
    scene = Scene();
    scene.take_back_entities();
    GIANT_CHECK(scene.size() == 0);
}

GIANT_TEST("scene: the game a world is (its rules) is kept in its text; the usual ones are left out; bad ones are refused") {
    Scene scene;
    GIANT_CHECK(scene.game_rules == GameRules{} && save_scene(scene).find("\"game\"") == std::string::npos);
    scene.game_rules = {.name = "Lanterns", .version = "1.2", .scripts = "scripts/L.dll", .include = {"assets/a b", "x"}, .sounds = {{"alarm", "assets/alarm.wav"}}, .climb = false, .walk_speed = 2.5, .run_speed = 6.25, .jump_height = 0.0};
    GIANT_CHECK(!game_rules_problem(scene.game_rules));
    const std::string text = save_scene(scene);
    Scene back;
    GIANT_CHECK(!load_scene(text, back) && back.game_rules == scene.game_rules && save_scene(back) == text);
    const auto refused = [&scene](auto&& change) {
        GameRules r = scene.game_rules;
        change(r);
        return game_rules_problem(r).has_value();
    };
    GIANT_CHECK(refused([](GameRules& r) { r.walk_speed = -1.0; }) && refused([](GameRules& r) { r.run_speed = k_max_player_speed + 1.0; }));
    GIANT_CHECK(refused([](GameRules& r) { r.jump_height = std::numeric_limits<double>::quiet_NaN(); }));
    GIANT_CHECK(refused([](GameRules& r) { r.sounds.push_back({"alarm", "other.wav"}); }) && refused([](GameRules& r) { r.sounds.push_back({"", "other.wav"}); }));
    GIANT_CHECK(refused([](GameRules& r) { r.include.assign(k_max_game_includes + 1, "a"); }) && refused([](GameRules& r) { r.scripts.assign(k_max_game_path + 1, 'a'); }));
    // Nothing outside the working folder is named, here or on another machine.
    for (const char* path : {"/etc/x", "//server/share/x", "\\\\server\\x", "C:/x", "C:x", "..", "../x", "a/../../x", "a/..", "a\\b"}) {
        GIANT_CHECK(refused([path](GameRules& r) { r.scripts = path; }) && refused([path](GameRules& r) { r.include = {path}; }));
        GIANT_CHECK(refused([path](GameRules& r) { r.sounds = {{"a", path}}; }));
    }
    GIANT_CHECK(!refused([](GameRules& r) { r.scripts = "a..b/c...dll"; }));
    // Every cut and every changed letter of the text is read whole or refused, never half taken.
    u32 read = 0;
    for (usize i = text.find("\"game\""); i < text.size(); i += 3) {
        Scene cut;
        cut.game_rules.name = "before";
        if (load_scene(text.substr(0, i), cut)) GIANT_CHECK(cut.game_rules.name == "before");
        std::string other = text;
        other[i] = other[i] == '1' ? '-' : '1';
        Scene changed;
        if (!load_scene(other, changed)) {
            ++read;
            GIANT_CHECK(!game_rules_problem(changed.game_rules));
        }
    }
    GIANT_CHECK(read > 0);
}
