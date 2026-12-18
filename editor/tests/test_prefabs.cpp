// Prefabs through the commands: made from entities, placed, changed through
// one instance and so every instance (each keeping its own changes),
// reverted, moved, unpacked, renamed, deleted, saved, undone; and a stress.
#include "../src/editor_commands.h"
#include "../src/asset_files.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include "giant/world/prefab.h"

#include <chrono>
#include <cmath>
#include <cstdio>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {
struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        register_scene_commands(commands, state);
        register_prefab_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    u64 make(const Json& args) {
        const auto r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<u64>() : 0;
    }
    const world::Entity& at(u64 id) const { return *state.scene.find(id); }
};

bool near(const DVec3& a, const DVec3& b, double within = 1e-4) {
    return std::abs(a.x - b.x) <= within && std::abs(a.y - b.y) <= within && std::abs(a.z - b.z) <= within;
}
} // namespace

GIANT_TEST("prefabs: made from entities, placed, a change through one instance reaches all but what each made its own") {
    Fixture f;
    const u64 post = f.make({{"name", "post"}, {"position", {10, 0, 0}}, {"scale", {0.2, 3, 0.2}}});
    const u64 lamp = f.make({{"name", "lamp"}, {"shape", "sphere"}, {"position", {10, 3, 0}},
                             {"lamp", {{"on", true}, {"intensity", 50}}}});
    const auto made = f.run("create_prefab", {{"name", "lamp post"}, {"from_entities", {post, lamp}}});
    GIANT_CHECK(made.ok && made.value["parts"] == 2 && made.value["instance"] == post);
    const world::Prefab* p = f.state.scene.find_prefab("lamp post");
    GIANT_CHECK(p != nullptr && p->parts.size() == 2 && p->parts[1].transform.position.y == 3.0 && p->parts[1].transform.position.x == 0.0);
    GIANT_CHECK(f.at(lamp).prefab.name == "lamp post" && f.at(lamp).prefab.instance == post && f.at(lamp).prefab.part == 2);
    // Refused: no nesting, a name used twice, no such entity.
    GIANT_CHECK(!f.run("create_prefab", {{"name", "again"}, {"from_entities", {post}}}).ok);
    GIANT_CHECK(!f.run("create_prefab", {{"name", "lamp post"}, {"from_entities", {f.make({{"name", "x"}})}}}).ok);
    GIANT_CHECK(!f.run("create_prefab", {{"name", "y"}, {"from_entities", {999999}}}).ok);

    // Two more, turned and scaled.
    const auto a = f.run("place_prefab", {{"name", "lamp post"}, {"position", {0, 0, 20}}});
    const auto b = f.run("place_prefab", {{"name", "lamp post"}, {"position", {0, 0, 40}}, {"rotation", {{"yaw", 90}}}, {"scale", {2, 2, 2}}});
    GIANT_CHECK(a.ok && b.ok && a.value["ids"].size() == 2);
    const u64 a_post = a.value["ids"][0].get<u64>();
    const u64 a_lamp = a.value["ids"][1].get<u64>();
    const u64 b_lamp = b.value["ids"][1].get<u64>();
    GIANT_CHECK(a.value["instance"] == a_post && f.state.selected == b.value["instance"].get<u64>());
    GIANT_CHECK(near(f.at(a_lamp).transform.position, {0, 3, 20}) && f.at(a_lamp).lamp.on && f.at(a_lamp).lamp.intensity == 50.0f);
    GIANT_CHECK(near(f.at(b_lamp).transform.position, {0, 6, 40}) && std::abs(f.at(b_lamp).transform.scale.x - 2.0f) < 1e-5f);
    GIANT_CHECK(f.run("get_prefabs").value["prefabs"][0]["instances"] == 3);

    // Instance b's lamp made red by hand: its own.
    GIANT_CHECK(f.run("set_entity", {{"id", b_lamp}, {"base_color", {1, 0, 0}}}).ok);
    auto info = f.run("get_prefabs", {{"id", b_lamp}});
    GIANT_CHECK(info.ok && info.value["members"][1]["overrides"] == Json::array({"material"}));
    // Instance a's lamp dimmed and its colour blue, then applied: every instance dims, but b stays red; the
    // blue reaches the original and b... b's colour was its own, so it stays red.
    GIANT_CHECK(f.run("set_entity", {{"id", a_lamp}, {"lamp", {{"intensity", 5}}}, {"base_color", {0, 0, 1}}}).ok);
    const auto applied = f.run("apply_prefab", {{"id", a_lamp}});
    GIANT_CHECK(applied.ok && applied.value["applied"] == true);
    GIANT_CHECK(f.at(lamp).lamp.intensity == 5.0f && f.at(b_lamp).lamp.intensity == 5.0f);
    GIANT_CHECK(f.at(lamp).material.base_color.z == 1.0f && f.at(b_lamp).material.base_color.x == 1.0f && f.at(b_lamp).material.base_color.z == 0.0f);
    GIANT_CHECK(f.run("get_prefabs", {{"id", a_lamp}}).value["members"][1]["overrides"].empty());
    // Undo puts every instance back, redo again.
    GIANT_CHECK(f.commands.undo());
    GIANT_CHECK(f.at(lamp).lamp.intensity == 50.0f && f.at(b_lamp).lamp.intensity == 50.0f && f.at(a_lamp).lamp.intensity == 5.0f);
    GIANT_CHECK(f.commands.redo());
    GIANT_CHECK(f.at(lamp).lamp.intensity == 5.0f && f.at(b_lamp).lamp.intensity == 5.0f);

    // Only some fields applied: a's post moved up and hidden, only the transform applied.
    GIANT_CHECK(f.run("set_entity", {{"id", a_post}, {"position", {0, 1, 20}}, {"visible", false}}).ok);
    GIANT_CHECK(f.run("apply_prefab", {{"id", a_post}, {"fields", {"transform"}}}).ok);
    GIANT_CHECK(near(f.at(post).transform.position, {10, 1, 0}) && f.at(post).visible);
    GIANT_CHECK(near(f.at(b.value["ids"][0].get<u64>()).transform.position, {0, 2, 40})); // (scaled by 2)
    GIANT_CHECK(!f.at(a_post).visible);
    // Reverted: visible again.
    GIANT_CHECK(f.run("revert_prefab", {{"id", a_post}}).ok && f.at(a_post).visible);
    // b's red reverted.
    GIANT_CHECK(f.run("revert_prefab", {{"id", b_lamp}, {"fields", {"material"}}}).ok && f.at(b_lamp).material.base_color.z == 1.0f);
}

GIANT_TEST("prefabs: parts added and removed reach every instance; a part deleted in one instance comes back on revert") {
    Fixture f;
    const u64 post = f.make({{"name", "post"}, {"position", {0, 0, 0}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "p"}, {"from_entities", {post}}}).ok);
    const auto two = f.run("place_prefab", {{"name", "p"}, {"position", {5, 0, 0}}});
    const u64 sign = f.make({{"name", "sign"}, {"position", {0, 2, 0}}});
    // The sign joins the prefab through the first instance: the second gains one at its own place.
    GIANT_CHECK(f.run("apply_prefab", {{"id", post}, {"add", {sign}}}).ok);
    GIANT_CHECK(f.state.scene.find_prefab("p")->parts.size() == 2 && f.at(sign).prefab.instance == post);
    auto got = f.run("get_prefabs", {{"id", two.value["instance"]}});
    GIANT_CHECK(got.value["members"].size() == 2);
    const u64 their_sign = got.value["members"][1]["id"].get<u64>();
    GIANT_CHECK(near(f.at(their_sign).transform.position, {5, 2, 0}));
    // Deleted from the second alone: stays deleted when the prefab changes, back on revert.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {their_sign}}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", post}, {"name", "tall post"}}).ok);
    GIANT_CHECK(f.run("apply_prefab", {{"id", post}}).ok);
    got = f.run("get_prefabs", {{"id", two.value["instance"]}});
    GIANT_CHECK(got.value["members"].size() == 1 && got.value["missing_parts"] == Json::array({2}) && got.value["members"][0]["name"] == "tall post");
    GIANT_CHECK(f.run("revert_prefab", {{"id", two.value["instance"]}, {"instance", true}}).ok);
    GIANT_CHECK(f.run("get_prefabs", {{"id", two.value["instance"]}}).value["members"].size() == 2);
    // Removed from the first and applied with remove_missing: gone from every instance.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {sign}}}).ok);
    GIANT_CHECK(f.run("apply_prefab", {{"id", post}, {"remove_missing", true}}).ok);
    GIANT_CHECK(f.state.scene.find_prefab("p")->parts.size() == 1 && f.state.scene.size() == 2);
    // Not to no parts.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {post}}}).ok);
    GIANT_CHECK(!f.run("apply_prefab", {{"id", two.value["instance"]}, {"remove_missing", true}}).ok || f.state.scene.find_prefab("p")->parts.size() == 1);
}

GIANT_TEST("prefabs: moved whole (a hand-moved entity keeps its place in it), unpacked, renamed, deleted, saved") {
    Fixture f;
    const u64 a = f.make({{"name", "a"}, {"position", {0, 0, 0}}});
    const u64 b = f.make({{"name", "b"}, {"position", {1, 0, 0}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "pair"}, {"from_entities", {a, b}}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"position", {1, 0, 1}}}).ok); // its own place now
    const auto moved = f.run("move_prefab", {{"id", b}, {"position", {10, 0, 0}}, {"rotation", {{"yaw", 180}}}});
    GIANT_CHECK(moved.ok && moved.value["moved"] == 2);
    GIANT_CHECK(near(f.at(a).transform.position, {10, 0, 0}));
    GIANT_CHECK(near(f.at(b).transform.position, {9, 0, -1}, 1e-3)); // turned half round with the group
    GIANT_CHECK(f.run("get_prefabs", {{"id", a}}).value["members"][0]["overrides"].empty());
    GIANT_CHECK(f.commands.undo() && near(f.at(a).transform.position, {0, 0, 0}) && near(f.at(b).transform.position, {1, 0, 1}));
    GIANT_CHECK(f.commands.redo());

    // Saved and loaded: the prefab and the links come back the same.
    const std::string text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.prefabs == f.state.scene.prefabs && loaded.find(b)->prefab == f.at(b).prefab);

    // Renamed: links follow. Deleted: refused while instances stand, then unpacked.
    GIANT_CHECK(f.run("rename_prefab", {{"name", "pair"}, {"new_name", "twins"}}).ok && f.at(a).prefab.name == "twins");
    GIANT_CHECK(!f.run("delete_prefab", {{"name", "twins"}}).ok);
    GIANT_CHECK(f.run("delete_prefab", {{"name", "twins"}, {"unpack", true}}).ok);
    GIANT_CHECK(f.state.scene.prefabs.empty() && f.at(a).prefab.name.empty() && f.state.scene.size() == 2);
    GIANT_CHECK(f.commands.undo() && f.at(a).prefab.name == "twins");
    GIANT_CHECK(f.run("unpack_prefab", {{"id", a}}).ok && f.at(b).prefab.name.empty() && f.state.scene.prefabs.size() == 1);
    // Bad saved prefabs are refused.
    world::Scene bad;
    GIANT_CHECK(world::load_scene(R"({"format": "giant-scene", "version": 1, "prefabs": [{"name": "x", "parts": []}]})", bad).has_value());
}

GIANT_TEST("prefabs stress: a change to a 64-part prefab reaches 300 instances (19,200 entities) in one step") {
    Fixture f;
    Json parts = Json::array();
    std::vector<u64> ids;
    for (int i = 0; i < 64; ++i) ids.push_back(f.make({{"name", "piece " + std::to_string(i)}, {"position", {i * 0.5, 0, 0}}}));
    GIANT_CHECK(f.run("create_prefab", {{"name", "camp"}, {"from_entities", ids}}).ok);
    for (int k = 1; k < 300; ++k) {
        GIANT_CHECK(f.run("place_prefab", {{"name", "camp"}, {"position", {0, 0, k * 10.0}}}).ok);
    }
    GIANT_CHECK(f.state.scene.size() == 64 * 300);
    // Every tenth instance's piece 3 made its own (hidden).
    const auto all = world::prefab_instances(f.state.scene, "camp");
    for (usize k = 0; k < all.size(); k += 10) GIANT_CHECK(f.run("set_entity", {{"id", all[k].members[3]}, {"visible", false}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", ids[3]}, {"base_color", {0.2, 0.9, 0.2}}, {"visible", true}}).ok);
    const Vec3 was = f.at(all[5].members[3]).material.base_color;
    const auto start = std::chrono::steady_clock::now();
    const auto applied = f.run("apply_prefab", {{"id", ids[3]}});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("[stress] apply to 300 instances x 64 parts: %zu changed, %.1f ms\n", applied.value["changed"].get<usize>(), ms);
    GIANT_CHECK(applied.ok && applied.value["changed"] == 299);
    usize hidden = 0;
    for (const auto& in : all) {
        const world::Entity& e = f.at(in.members[3]);
        GIANT_CHECK(e.material.base_color.y == 0.9f);
        if (!e.visible) ++hidden;
    }
    GIANT_CHECK(hidden == 29); // (the first instance's own was put back by hand, applied visible)
    const auto undo_start = std::chrono::steady_clock::now();
    GIANT_CHECK(f.commands.undo());
    const double undo_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - undo_start).count();
    std::printf("[stress] its undo: %.1f ms\n", undo_ms);
    GIANT_CHECK(f.at(all[5].members[3]).material.base_color == was);
}

GIANT_TEST("prefabs: a whole instance copied is a new instance; one entity copied alone is plain; kits a prefab places stay") {
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    const u64 a = f.make({{"name", "a"}, {"position", {0, 0, 0}}});
    const u64 b = f.make({{"name", "b"}, {"position", {1, 0, 0}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "pair"}, {"from_entities", {a, b}}}).ok);
    const auto whole = f.run("duplicate_entities", {{"ids", {a, b}}, {"offset", {0, 0, 5}}});
    GIANT_CHECK(whole.ok);
    const u64 a2 = whole.value["ids"][0].get<u64>();
    const u64 b2 = whole.value["ids"][1].get<u64>();
    GIANT_CHECK(f.at(a2).prefab.instance == a2 && f.at(b2).prefab.instance == a2 && near(f.at(a2).prefab.origin.position, {0, 0, 5}));
    GIANT_CHECK(world::prefab_instances(f.state.scene, "pair").size() == 2);
    GIANT_CHECK(f.run("get_prefabs", {{"id", b2}}).value["members"][1]["overrides"].empty());
    const auto lone = f.run("duplicate_entities", {{"ids", {b}}});
    GIANT_CHECK(lone.ok && f.at(lone.value["ids"][0].get<u64>()).prefab.name.empty());
    // A kit a prefab's part places cannot be deleted.
    GIANT_CHECK(f.run("create_kit", {{"name", "k"}, {"pieces", {Json::object()}}}).ok);
    const u64 k = f.make({{"name", "kit"}, {"kit", "k"}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "with kit"}, {"from_entities", {k}}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {k}}}).ok);
    GIANT_CHECK(!f.run("delete_kit", {{"name", "k"}}).ok);
}

GIANT_TEST("prefabs: review cases: keys never reused, one entity applied alone, stale names refused, a repeated copy, renamed files") {
    Fixture f;
    register_viewport_commands(f.commands, f.state);
    const u64 a = f.make({{"name", "a"}, {"position", {0, 0, 0}}});
    const u64 b = f.make({{"name", "b"}, {"position", {1, 0, 0}}});
    const u64 c = f.make({{"name", "c"}, {"position", {2, 0, 0}}});
    GIANT_CHECK(f.run("create_prefab", {{"name", "row"}, {"from_entities", {a, b, c}}}).ok);
    const auto other = f.run("place_prefab", {{"name", "row"}, {"position", {0, 0, 10}}});
    // Part 3 removed through the first instance, a new part added in the same step: a new key, so the other
    // instance loses its c and gains the new one, not its c turned into it.
    const u64 x = f.make({{"name", "x"}, {"position", {0, 5, 0}}});
    GIANT_CHECK(f.run("delete_entities", {{"ids", {c}}}).ok);
    GIANT_CHECK(f.run("apply_prefab", {{"id", a}, {"remove_missing", true}, {"add", {x}}}).ok);
    const world::Prefab* row = f.state.scene.find_prefab("row");
    GIANT_CHECK(row->parts.size() == 3 && row->parts[2].id == 4 && row->next_key == 5 && f.at(x).prefab.part == 4);
    auto got = f.run("get_prefabs", {{"id", other.value["instance"]}});
    GIANT_CHECK(got.value["members"].size() == 3 && got.value["members"][2]["name"] == "x" && got.value["members"][2]["part"] == 4);
    // Redo of that step again the same.
    GIANT_CHECK(f.commands.undo() && f.state.scene.find_prefab("row")->parts.size() == 3 && f.state.scene.find_prefab("row")->next_key == 4);
    GIANT_CHECK(f.commands.redo() && f.state.scene.find_prefab("row")->next_key == 5);

    // Two entities changed in the first instance; only one applied (the panel's button): the other stays its own.
    GIANT_CHECK(f.run("set_entity", {{"id", a}, {"name", "A"}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", b}, {"name", "B"}}).ok);
    GIANT_CHECK(f.run("apply_prefab", {{"id", a}, {"ids", {a}}}).ok);
    got = f.run("get_prefabs", {{"id", other.value["instance"]}});
    GIANT_CHECK(got.value["members"][0]["name"] == "A" && got.value["members"][1]["name"] == "b");
    GIANT_CHECK(f.run("get_prefabs", {{"id", b}}).value["members"][1]["overrides"] == Json::array({"name"}));
    GIANT_CHECK(!f.run("apply_prefab", {{"id", a}, {"ids", {other.value["instance"]}}}).ok); // not of this instance

    // A prefab undone away leaves no links behind here, but a stale link (a hand-edited file) blocks its name.
    world::Entity stale;
    stale.name = "old";
    stale.prefab = {"ghost", 1, 1, {}};
    f.state.scene.add(stale);
    const u64 y = f.make({{"name", "y"}});
    GIANT_CHECK(!f.run("create_prefab", {{"name", "ghost"}, {"from_entities", {y}}}).ok);
    GIANT_CHECK(!f.run("rename_prefab", {{"name", "row"}, {"new_name", "ghost"}}).ok);
    const u64 ghost = f.state.scene.entities().back().id == y ? f.state.scene.entities()[f.state.scene.size() - 2].id : 0;
    GIANT_CHECK(ghost != 0 && f.run("unpack_prefab", {{"id", ghost}}).ok && f.run("create_prefab", {{"name", "ghost"}, {"from_entities", {y}}}).ok);
    // Moving with nothing to move is refused; a part gone has nothing to revert to.
    GIANT_CHECK(!f.run("move_prefab", {{"id", a}}).ok);

    // An id listed twice: the copy of the whole instance is new, the second copy of `a` plain.
    const auto copied = f.run("duplicate_entities", {{"ids", {a, a, b, x}}});
    GIANT_CHECK(copied.ok && copied.value["ids"].size() == 4);
    GIANT_CHECK(!f.at(copied.value["ids"][0].get<u64>()).prefab.name.empty() && f.at(copied.value["ids"][1].get<u64>()).prefab.name.empty());
    // A whole instance listed with a repeat but missing one: plain.
    const auto part_only = f.run("duplicate_entities", {{"ids", {a, a, b}}});
    GIANT_CHECK(part_only.ok && f.at(part_only.value["ids"][0].get<u64>()).prefab.name.empty());
}

GIANT_TEST("prefabs: a renamed file is renamed in the prefab's parts too: no override, and new instances find it") {
    Fixture f;
    world::Entity rock;
    rock.name = "rock";
    rock.shape = world::Shape::mesh;
    rock.mesh = "assets/rock.glb";
    const u64 id = f.state.scene.add(rock);
    GIANT_CHECK(f.run("create_prefab", {{"name", "rocks"}, {"from_entities", {id}}}).ok);
    GIANT_CHECK(rename_asset_paths(f.state.scene, "assets/rock.glb", "assets/stone.glb") == 2);
    GIANT_CHECK(f.state.scene.find_prefab("rocks")->parts[0].mesh == "assets/stone.glb");
    GIANT_CHECK(f.run("get_prefabs", {{"id", id}}).value["members"][0]["overrides"].empty());
}
