// Groups of people (world/people.h, scene.h Group): checking them, how one
// feels about another, picking by weight, spawning members by rule, and
// saving them with the scene and the world.
#include "giant/world/mods.h"
#include "giant/world/people.h"

#include "giant_test.h"

#include <array>
#include <cmath>
#include <string>
#include <variant>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {

PersonLook look(const char* name) {
    PersonLook l;
    l.name = name;
    l.mesh = "people/" + std::string(name) + ".glb";
    return l;
}

Routine routine(const char* name) {
    Routine r;
    r.name = name;
    r.entries = {{0.0f, "idle", RoutineAt::stay, {}, 1.4f}};
    return r;
}

Behaviour behaviour(const char* name) {
    Behaviour b;
    b.name = name;
    b.states.push_back({"day", false, {}, {}});
    return b;
}

Group gang(const char* name) {
    Group g;
    g.name = name;
    g.looks = {{"thug", 3.0f}, {"boss", 1.0f}};
    g.routines = {{"guard", 1.0f}};
    g.behaviours = {{"fights", 1.0f}};
    return g;
}

Place post(const char* name, double x, double z, const char* tag) {
    Place p;
    p.name = name;
    p.position = {x, 2.0, z};
    p.radius = 2.0f;
    p.yaw = 45.0f;
    p.tags = {tag};
    return p;
}

std::vector<Person> spawned(const Group& g, const GroupSpawn& s, std::span<const Place> places, PersonId first, u32 seed, u32 count) {
    auto made = group_spawn_people(g, s, places, first, 1, seed, count);
    GIANT_CHECK(std::holds_alternative<std::vector<Person>>(made));
    return std::holds_alternative<std::vector<Person>>(made) ? std::get<std::vector<Person>>(made) : std::vector<Person>{};
}

} // namespace

GIANT_TEST("groups: a group is checked field by field") {
    GIANT_CHECK(!check_group(gang("Red")).has_value());
    const auto bad = [](auto change) {
        Group g = gang("Red");
        change(g);
        return check_group(g).has_value();
    };
    GIANT_CHECK(bad([](Group& g) { g.name.clear(); }));
    GIANT_CHECK(bad([](Group& g) { g.name = std::string(k_max_name_bytes + 1, 'a'); }));
    GIANT_CHECK(bad([](Group& g) { g.color.y = 1.5f; }));
    GIANT_CHECK(bad([](Group& g) { g.color.x = std::nanf(""); }));
    GIANT_CHECK(bad([](Group& g) { g.player = 101.0f; }));
    GIANT_CHECK(bad([](Group& g) { g.looks.clear(); })); // a member needs a look
    GIANT_CHECK(bad([](Group& g) { g.looks[1].name = "thug"; }));
    GIANT_CHECK(bad([](Group& g) { g.looks[0].weight = 0.0f; }));
    GIANT_CHECK(bad([](Group& g) { g.routines[0].weight = 1001.0f; }));
    GIANT_CHECK(bad([](Group& g) { g.behaviours[0].weight = std::nanf(""); }));
    GIANT_CHECK(bad([](Group& g) { g.relations = {{"Red", 50.0f}}; })); // never itself
    GIANT_CHECK(bad([](Group& g) { g.relations = {{"Blue", 50.0f}, {"Blue", 10.0f}}; }));
    GIANT_CHECK(bad([](Group& g) { g.relations = {{"Blue", -100.5f}}; }));
    GIANT_CHECK(!bad([](Group& g) { g.relations = {{"Blue", -100.0f}, {"Green", 100.0f}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"Camp", 10, {}, 5.0f, {}, {}, {}}}; })); // a word: small letters
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 0, {}, 5.0f, {}, {}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", k_max_spawned + 1, {}, 5.0f, {}, {}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 10, {}, -1.0f, {}, {}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 10, {1e9, 0, 0}, 5.0f, {}, {}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 10, {}, 5.0f, "Bed!", {}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 10, {}, 5.0f, {}, {}, {}}, {"camp", 3, {}, 5.0f, {}, {}, {}}}; }));
    GIANT_CHECK(!bad([](Group& g) { g.spawns = {{"camp", 10, {}, 0.0f, "bed", {{"sleep", 2.0f}}, {}}}; }));
    GIANT_CHECK(bad([](Group& g) { g.spawns = {{"camp", 10, {}, 0.0f, "bed", {{"sleep", 0.0f}}, {}}}; }));
}

GIANT_TEST("groups: together, names are unique and all they name is there") {
    const std::vector<PersonLook> looks = {look("thug"), look("boss")};
    const std::vector<Routine> routines = {routine("guard")};
    const std::vector<Behaviour> behaviours = {behaviour("fights")};
    std::vector<Group> groups = {gang("Red"), gang("Blue")};
    groups[0].relations = {{"Blue", -80.0f}};
    Person member;
    member.id = 1;
    member.look = "thug";
    member.group = "Red";
    const std::vector<Person> people = {member};
    GIANT_CHECK(!check_groups(groups, looks, routines, behaviours, people).has_value());
    const auto bad = [&](auto change) {
        std::vector<Group> g = groups;
        std::vector<Person> p = people;
        change(g, p);
        return check_groups(g, looks, routines, behaviours, p).has_value();
    };
    GIANT_CHECK(bad([](auto& g, auto&) { g[1].name = "Red"; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].relations = {{"Green", 1.0f}}; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].looks[0].name = "elf"; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].routines[0].name = "sleep"; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].behaviours[0].name = "flees"; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].spawns = {{"camp", 1, {}, 1.0f, {}, {{"nap", 1.0f}}, {}}}; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g[0].spawns = {{"camp", 1, {}, 1.0f, {}, {}, {{"runs", 1.0f}}}}; }));
    GIANT_CHECK(bad([](auto&, auto& p) { p[0].group = "Green"; }));
    GIANT_CHECK(bad([](auto& g, auto&) { g.resize(k_max_groups + 1, gang("x")); }));
}

GIANT_TEST("groups: how one feels about another") {
    std::vector<Group> groups = {gang("Red"), gang("Blue"), gang("Green")};
    groups[0].relations = {{"Blue", -80.0f}};
    groups[1].relations = {{"Red", 20.0f}};
    GIANT_CHECK(group_relation(groups, "Red", "Blue") == -80.0f);
    GIANT_CHECK(group_relation(groups, "Blue", "Red") == 20.0f); // not the same both ways unless set so
    GIANT_CHECK(group_relation(groups, "Red", "Red") == 100.0f);
    GIANT_CHECK(group_relation(groups, "Red", "Green") == 0.0f);
    GIANT_CHECK(group_relation(groups, "Purple", "Red") == 0.0f);
    GIANT_CHECK(group_relation(groups, "", "") == 0.0f);
    GIANT_CHECK(group_stance(-80.0f) == GroupStance::enemy && group_stance(-50.0f) == GroupStance::enemy);
    GIANT_CHECK(group_stance(0.0f) == GroupStance::neutral && group_stance(20.0f) == GroupStance::neutral);
    GIANT_CHECK(group_stance(100.0f) == GroupStance::ally);
}

GIANT_TEST("groups: shares are picked by weight, the same roll the same pick") {
    const std::vector<GroupShare> shares = {{"a", 1.0f}, {"b", 3.0f}, {"c", 0.5f}};
    std::array<int, 3> counts{};
    constexpr int k_rolls = 90000;
    for (int i = 0; i < k_rolls; ++i) {
        const GroupShare* s = pick_share(shares, person_seed(static_cast<PersonId>(i + 1)));
        GIANT_CHECK(s != nullptr);
        ++counts[static_cast<usize>(s - shares.data())];
    }
    // Within 3 % of a = 1/4.5, b = 3/4.5, c = 0.5/4.5 of the rolls.
    GIANT_CHECK_NEAR(counts[0] / double(k_rolls), 1.0 / 4.5, 0.03);
    GIANT_CHECK_NEAR(counts[1] / double(k_rolls), 3.0 / 4.5, 0.03);
    GIANT_CHECK_NEAR(counts[2] / double(k_rolls), 0.5 / 4.5, 0.03);
    GIANT_CHECK(pick_share(shares, 12345u) == pick_share(shares, 12345u));
    GIANT_CHECK(pick_share(std::vector<GroupShare>{}, 7u) == nullptr);
    GIANT_CHECK(pick_share(shares, 0xffffffffu) != nullptr && pick_share(shares, 0u) != nullptr);
    GIANT_CHECK(group_member_name("Red Gang", 12) == "Red Gang 12");
    GIANT_CHECK(group_member_name(std::string(k_max_name_bytes, 'x'), 4096).size() == k_max_name_bytes);
}

GIANT_TEST("groups: a spawn in a disc makes members on the ground, the same each time") {
    Group g = gang("Red");
    g.routines = {{"guard", 1.0f}, {"roam", 1.0f}};
    GroupSpawn s;
    s.name = "street";
    s.centre = {100.0, 5.0, -50.0};
    s.radius = 20.0f;
    const auto made = spawned(g, s, {}, 10, 77u, 500);
    GIANT_CHECK(made.size() == 500);
    int guards = 0;
    for (usize i = 0; i < made.size(); ++i) {
        const Person& p = made[i];
        GIANT_CHECK(p.id == 10 + i && p.group == "Red" && p.seed == person_seed(p.id));
        GIANT_CHECK(p.look == "thug" || p.look == "boss");
        GIANT_CHECK(p.behaviour == "fights" && p.home.empty() && !check_person(p).has_value());
        GIANT_CHECK(p.name == "Red " + std::to_string(i + 1));
        const double dx = p.position.x - s.centre.x, dz = p.position.z - s.centre.z;
        GIANT_CHECK(std::sqrt(dx * dx + dz * dz) <= s.radius + 1e-9 && p.position.y == 5.0);
        guards += p.routine == "guard" ? 1 : 0;
    }
    GIANT_CHECK(guards > 200 && guards < 300);
    // The same again: every field; another seed: other places, the same picks (they go by the person).
    GIANT_CHECK(spawned(g, s, {}, 10, 77u, 500) == made);
    const auto moved = spawned(g, s, {}, 10, 78u, 500);
    GIANT_CHECK(moved[0].position != made[0].position && moved[0].look == made[0].look && moved[0].routine == made[0].routine);
    // On the ground where there is ground.
    auto grounded = group_spawn_people(g, s, {}, 10, 1, 77u, 8, [](double x, double) -> std::optional<double> {
        if (x < 100.0) return std::nullopt;
        return 42.0;
    });
    for (const Person& p : std::get<std::vector<Person>>(grounded)) GIANT_CHECK(p.position.y == (p.position.x < 100.0 ? 5.0 : 42.0));
    // A spawn's own routines win over the group's.
    s.routines = {{"sleep", 1.0f}};
    for (const Person& p : spawned(g, s, {}, 10, 77u, 20)) GIANT_CHECK(p.routine == "sleep");
    // No routines or behaviours anywhere: none.
    g.routines.clear();
    g.behaviours.clear();
    s.routines.clear();
    for (const Person& p : spawned(g, s, {}, 10, 77u, 20)) GIANT_CHECK(p.routine.empty() && p.behaviour.empty());
}

GIANT_TEST("groups: a spawn at tagged places shares members out in turn, each living there") {
    const std::vector<Place> places = {post("gate", 0, 0, "post"), post("inn", 5, 5, "bed"), post("tower", 30, 0, "post"),
                                       post("far post", 5000, 0, "post")};
    Group g = gang("Guard");
    GroupSpawn s;
    s.name = "posts";
    s.tag = "post";
    s.radius = 0.0f; // any
    const auto made = spawned(g, s, places, 1, 5u, 7);
    const char* homes[] = {"gate", "tower", "far post", "gate", "tower", "far post", "gate"};
    for (usize i = 0; i < made.size(); ++i) {
        GIANT_CHECK(made[i].home == homes[i] && made[i].yaw == 45.0f);
        const Place& at = *find_place(places, made[i].home);
        const double dx = made[i].position.x - at.position.x, dz = made[i].position.z - at.position.z;
        GIANT_CHECK(std::sqrt(dx * dx + dz * dz) <= at.radius * 0.8 + 1e-9 && made[i].position.y == 2.0);
    }
    // Within the radius of the centre only.
    s.radius = 100.0f;
    for (const Person& p : spawned(g, s, places, 1, 5u, 6)) GIANT_CHECK(p.home == "gate" || p.home == "tower");
    // None with the tag there: what is wrong, not people.
    s.tag = "barracks";
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(g, s, places, 1, 1, 5u, 3)));
    s.tag.clear();
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(g, s, places, 1, 1, 5u, 0)));
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(g, s, places, 1, 1, 5u, k_max_spawned + 1)));
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(g, s, places, k_mod_person_base - 2, 1, 5u, 3)));
}

GIANT_TEST("groups: saved and loaded with the scene and the world, every field; older files load") {
    Scene scene;
    scene.person_looks = {look("thug"), look("boss")};
    scene.routines = {routine("guard"), routine("sleep")};
    scene.behaviours = {behaviour("fights")};
    scene.places = {post("gate", 0, 0, "post")};
    scene.groups = {gang("Red Gang"), gang("Blue")};
    Group& red = scene.groups[0];
    red.color = {0.9f, 0.05f, 0.1f};
    red.player = -35.5f;
    red.relations = {{"Blue", -90.0f}};
    red.spawns = {{"posts", 12, {1.5, 2.0, -3.25}, 0.0f, "post", {{"guard", 2.0f}, {"sleep", 1.0f}}, {}},
                  {"street", 30, {100.0, 0.0, 100.0}, 25.0f, {}, {}, {{"fights", 1.0f}}}};
    scene.groups[1].routines.clear();
    Person a;
    a.id = 1;
    a.look = "thug";
    a.group = "Red Gang"; // a group but no routine or behaviour: they are written as ""
    Person b = a;
    b.id = 2;
    b.routine = "guard";
    b.group.clear();
    Person c = a;
    c.id = 3;
    c.behaviour = "fights";
    scene.people = {a, b, c};
    scene.next_person_id = 4;
    const std::string text = save_scene(scene);
    Scene loaded;
    GIANT_CHECK(!load_scene(text, loaded).has_value());
    GIANT_CHECK(loaded.groups == scene.groups && loaded.people == scene.people);
    GIANT_CHECK(save_scene(loaded) == text);
    Scene copy(loaded);
    GIANT_CHECK(copy.groups == scene.groups);
    Scene moved(std::move(copy));
    GIANT_CHECK(moved.groups == scene.groups);
    Scene assigned;
    assigned = moved;
    GIANT_CHECK(assigned.groups == scene.groups);
    assigned = std::move(moved);
    GIANT_CHECK(assigned.groups == scene.groups);
    GIANT_CHECK(save_scene(Scene{}).find("groups") == std::string::npos);

    WorldIndex world;
    world.person_looks = scene.person_looks;
    world.routines = scene.routines;
    world.behaviours = scene.behaviours;
    world.places = scene.places;
    world.groups = scene.groups;
    world.people = scene.people;
    world.next_person_id = 4;
    WorldIndex world_loaded;
    GIANT_CHECK(!load_world_index(save_world_index(world), world_loaded).has_value());
    GIANT_CHECK(world_loaded.groups == world.groups && world_loaded.people == world.people);

    // Wrong ones are refused, saying where.
    const auto refused = [&](auto change, const char* where) {
        Scene s = scene;
        change(s);
        Scene l;
        const auto error = load_scene(save_scene(s), l);
        GIANT_CHECK(error.has_value() && error->message.find(where) != std::string::npos);
    };
    refused([](Scene& s) { s.people[0].group = "Green"; }, "group \"Green\" is not there");
    refused([](Scene& s) { s.groups[0].relations = {{"Green", 1.0f}}; }, "relations names a group \"Green\"");
    refused([](Scene& s) { s.groups[0].looks[0].name = "elf"; }, "no person look named \"elf\"");
    refused([](Scene& s) { s.groups[1].name = "Red Gang"; }, "two groups are named");
    refused([](Scene& s) { s.groups[0].spawns[0].count = 0; }, "groups[0].spawns[0]");
}

GIANT_TEST("groups: spawning never makes what cannot be saved or loaded") {
    // A name cut to fit is never cut within a character (the save would refuse the text).
    std::string long_name = "a";
    for (int i = 0; i < 63; ++i) long_name += "\xc3\xa9"; // é: 127 bytes
    for (u64 number : {1ull, 12ull, 4096ull}) {
        const std::string name = group_member_name(long_name, number);
        GIANT_CHECK(name.size() <= k_max_name_bytes && name.ends_with(" " + std::to_string(number)));
        const std::string kept = name.substr(0, name.rfind(' '));
        GIANT_CHECK(kept.size() % 2 == 1); // "a" and whole é's only
    }
    Scene scene;
    scene.person_looks = {look("thug"), look("boss")};
    scene.routines = {routine("guard")};
    scene.behaviours = {behaviour("fights")};
    Group g = gang("x");
    g.name = long_name;
    scene.groups = {g};
    GroupSpawn s;
    s.name = "here";
    s.radius = 3.0f;
    scene.people = spawned(g, s, {}, 1, 3u, 20);
    scene.next_person_id = 21;
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value() && loaded.people == scene.people);
    // Past the world's edge: refused, not made.
    s.centre = {1e8, 0.0, 0.0};
    s.radius = 1000.0f;
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(g, s, {}, 1, 1, 3u, 50)));
    // A group check_group refuses (no weight to pick a look by): refused, not a crash.
    Group none = gang("none");
    for (GroupShare& l : none.looks) l.weight = 0.0f;
    s.centre = {};
    GIANT_CHECK(std::holds_alternative<std::string>(group_spawn_people(none, s, {}, 1, 1, 3u, 5)));
}

GIANT_TEST("groups: at tagged places members keep the place's height, in the open they stand on the ground") {
    std::vector<Place> places = {post("roof", 0, 0, "post")};
    places[0].position.y = 12.0; // a post on a roof
    Group g = gang("Guard");
    GroupSpawn s;
    s.name = "posts";
    s.tag = "post";
    const auto ground = [](double, double) -> std::optional<double> { return 1.0; };
    auto made = group_spawn_people(g, s, places, 1, 1, 9u, 4, ground);
    for (const Person& p : std::get<std::vector<Person>>(made)) GIANT_CHECK(p.position.y == 12.0);
    s.tag.clear();
    s.radius = 5.0f;
    made = group_spawn_people(g, s, places, 1, 1, 9u, 4, ground);
    for (const Person& p : std::get<std::vector<Person>>(made)) GIANT_CHECK(p.position.y == 1.0);
    // How a group missing feels: 0, even about itself.
    GIANT_CHECK(group_relation({}, "Ghost", "Ghost") == 0.0f);
}

GIANT_TEST("groups: people rows old and new load; wrong ones and too many are refused") {
    Scene with;
    with.person_looks = {look("v")};
    with.routines = {routine("r")};
    std::string base = save_scene(with);
    base = base.substr(0, base.rfind('}'));
    const auto error = [&](const std::string& more) {
        Scene out;
        const auto e = load_scene(base + more + "}", out);
        return e ? e->message : std::string();
    };
    const std::string red = R"(,"groups":[{"name":"Red","color":[1,0,0],"looks":[{"name":"v","weight":1}]}])";
    // 9, 10 and 11 columns (older files) and 12 with a group.
    GIANT_CHECK(error(R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5]]})") == "");
    GIANT_CHECK(error(R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5,"r"]]})") == "");
    GIANT_CHECK(error(R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5,"",""]]})").find("people.list[0]") != std::string::npos);
    GIANT_CHECK(error(red + R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5,"","","Red"]]})") == "");
    GIANT_CHECK(error(red + R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5,"","",""]]})").find("people.list[0]") != std::string::npos);
    GIANT_CHECK(error(R"(,"people":{"next_id":3,"list":[[2,"a","v","",0,0,0,0,5,"","","Red"]]})").find("Red") != std::string::npos);
    // Too many: groups, looks in one, spawns, a spawn's count, relations.
    const auto group = [](const std::string& name, const std::string& looks_list, const std::string& spawns, const std::string& relations) {
        return R"({"name":")" + name + R"(","color":[1,0,0],"relations":[)" + relations + R"(],"looks":[)" + looks_list +
               R"(],"spawns":[)" + spawns + "]}";
    };
    std::string many;
    for (usize i = 0; i <= k_max_groups; ++i) many += std::string(i ? "," : "") + group("g" + std::to_string(i), R"({"name":"v","weight":1})", "", "");
    GIANT_CHECK(error(R"(,"groups":[)" + many + "]") != "");
    std::string shares;
    for (usize i = 0; i <= k_max_group_shares; ++i) shares += (i ? "," : "") + std::string(R"({"name":"v","weight":1})");
    GIANT_CHECK(error(R"(,"groups":[)" + group("g", shares, "", "") + "]") != "");
    const auto spawn = [](usize i, u32 count) {
        return R"({"name":"s)" + std::to_string(i) + R"(","count":)" + std::to_string(count) + R"(,"centre":[0,0,0],"radius":1})";
    };
    std::string spawns;
    for (usize i = 0; i <= k_max_group_spawns; ++i) spawns += std::string(i ? "," : "") + spawn(i, 1);
    GIANT_CHECK(error(R"(,"groups":[)" + group("g", R"({"name":"v","weight":1})", spawns, "") + "]") != "");
    GIANT_CHECK(error(R"(,"groups":[)" + group("g", R"({"name":"v","weight":1})", spawn(0, 1), "") + "]") == "");
    GIANT_CHECK(error(R"(,"groups":[)" + group("g", R"({"name":"v","weight":1})", spawn(0, k_max_spawned + 1), "") + "]") != "");
    std::string relations;
    for (usize i = 0; i < k_max_groups; ++i) relations += std::string(i ? "," : "") + R"({"group":"o)" + std::to_string(i) + R"(","value":1})";
    GIANT_CHECK(error(R"(,"groups":[)" + group("g", R"({"name":"v","weight":1})", "", relations) + "]") != "");
    // A mod keeps no groups: its people name none.
    ModWorld mod;
    GIANT_CHECK(load_mod_world(R"({"format":"giant-mod-world","version":1,"people":{"list":[[1,"a","v","",0,0,0,0,5,"","","Red"]]}})", mod).has_value());
}
