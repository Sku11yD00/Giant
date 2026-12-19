// Prefabs' pure part: places relative to an instance's origin and back,
// overrides found by comparison, and a prefab's change reaching instances.
#include "giant/world/prefab.h"

#include "giant_test.h"

#include <cmath>

using namespace giant;
using namespace giant::world;

GIANT_TEST("prefab: a place relative to a turned, scaled origin and back is the same place") {
    Transform origin;
    origin.position = {20000.0, 5.0, -3000.0};
    origin.rotation = quat_from_euler({10.0f, 70.0f, -5.0f});
    origin.scale = {2.0f, 0.5f, 2.0f};
    Transform local;
    local.position = {1.5, 3.0, -2.0};
    local.rotation = quat_from_euler({0.0f, 30.0f, 0.0f});
    local.scale = {1.0f, 2.0f, 3.0f};
    const Transform placed = place_at(origin, local);
    GIANT_CHECK(same_place(relative_to(origin, placed), local));
    GIANT_CHECK(!same_place(placed, local));
    // Far from its origin (50 km), still the same to the millimetre's tenth, and a tenth of a degree is seen.
    Transform far = local;
    far.position = {50000.0, 0.0, 0.0};
    GIANT_CHECK(same_place(relative_to(origin, place_at(origin, far)), far));
    Transform turned = placed;
    turned.rotation = normalize(placed.rotation * quat_from_euler({0.0f, 0.1f, 0.0f}));
    GIANT_CHECK(!same_place(turned, placed));
    Transform tiny = placed;
    tiny.scale = {0.001f, 0.001f, 0.001f};
    Transform tiny2 = tiny;
    tiny2.scale.x = 0.00101f;
    GIANT_CHECK(!same_place(tiny, tiny2));
    Transform nudged = placed;
    nudged.position.x += 0.001;
    GIANT_CHECK(!same_place(nudged, placed));
}

GIANT_TEST("prefab: a change reaches members but for what each made its own; parts gone and new follow") {
    Scene scene;
    Prefab before;
    before.name = "camp";
    Entity tent;
    tent.id = 1;
    tent.name = "tent";
    Entity fire;
    fire.id = 2;
    fire.name = "fire";
    fire.transform.position = {2.0, 0.0, 0.0};
    before.parts = {tent, fire};
    PrefabLink link{"camp", 0, 0, {}};
    link.origin.position = {100.0, 0.0, 0.0};
    const EntityId t = scene.add(prefab_member(tent, link));
    const EntityId f = scene.add(prefab_member(fire, link));
    for (const EntityId id : {t, f}) scene.modify(id)->prefab.instance = t;
    scene.modify(f)->visible = false; // its own
    GIANT_CHECK(prefab_overrides(*scene.find(f), fire) == prefab_bit(PrefabField::visible));
    GIANT_CHECK(prefab_overrides(*scene.find(t), tent) == 0);
    GIANT_CHECK(std::abs(scene.find(f)->transform.position.x - 102.0) < 1e-9);

    Prefab after = before;
    after.parts[1].visible = true;
    after.parts[1].material.roughness = 0.1f;
    after.parts[0].name = "big tent";
    Entity log;
    log.id = 3;
    log.name = "log";
    after.parts.push_back(log);
    PrefabUpdate u = update_instances(scene, before, after);
    GIANT_CHECK(u.changed.size() == 2 && u.removed.empty() && u.added.size() == 1);
    for (const Entity& e : u.changed) {
        if (e.id == f) GIANT_CHECK(!e.visible && e.material.roughness == 0.1f); // kept hidden, rougher
        if (e.id == t) GIANT_CHECK(e.name == "big tent");
    }
    GIANT_CHECK(u.added[0].prefab.part == 3 && u.added[0].prefab.instance == t && u.added[0].transform.position.x == 100.0);
    // The fire gone from the prefab: gone from the instance.
    Prefab fewer = before;
    fewer.parts.pop_back();
    u = update_instances(scene, before, fewer);
    GIANT_CHECK(u.removed.size() == 1 && u.removed[0] == f && u.changed.empty());
    // Nothing changed: nothing to do.
    GIANT_CHECK(update_instances(scene, before, before).empty());
}

GIANT_TEST("prefab: a world index keeps its prefabs; bad ones are refused") {
    WorldIndex index;
    Prefab p;
    p.name = "post";
    Entity part;
    part.id = 7;
    part.name = "post";
    part.lamp.on = true;
    p.parts.push_back(part);
    p.next_key = 9; // (one used and removed past 7: kept)
    index.prefabs.push_back(p);
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(index), back).has_value());
    GIANT_CHECK(back.prefabs == index.prefabs);
    // An older file with no next_key: past the largest key.
    WorldIndex old_index = index;
    old_index.prefabs[0].next_key = 1;
    GIANT_CHECK(!load_world_index(save_world_index(old_index), back).has_value() && back.prefabs[0].next_key == 8);
    Scene scene;
    GIANT_CHECK(load_scene(R"({"format": "giant-scene", "version": 1, "prefabs": [{"name": "a", "parts": [{"id": 1}, {"id": 1}]}]})", scene).has_value());
    GIANT_CHECK(load_scene(R"({"format": "giant-scene", "version": 1, "prefabs": [{"name": "a", "parts": [{"id": 1, "prefab": {"name": "b", "part": 1, "instance": 2}}]}]})", scene).has_value());
    GIANT_CHECK(!load_scene(R"({"format": "giant-scene", "version": 1, "prefabs": [{"name": "a", "parts": [{"id": 1, "name": "x"}]}]})", scene).has_value());
    GIANT_CHECK(scene.prefabs.size() == 1 && scene.prefabs[0].parts[0].name == "x");
}
