// Lakes, rivers and the sea as things of the editor (ui/water_things.h): whatever a handle, + Add, a card's
// field or a copy asks for is a command the engine takes, and one undo step.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/ui/water_things.h"
#include "../src/viewport_pick.h"
#include "../src/water_place.h"

#include "giant/world/water.h"
#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <string>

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
        register_terrain_commands(commands, state);
        register_water_commands(commands, state);
        register_placed_commands(commands, state);
        add_water_things(state);
        GIANT_CHECK(commands.execute("create_terrain", {{"from", {-250, -250}}, {"to", {250, 250}}, {"hills", {{"amplitude", 6.0}, {"size", 150.0}}}}, {}).ok);
    }
    bool run(const PlacedCommand& c) {
        const auto r = commands.execute(c.command, c.args, ai::ExecuteOptions{});
        if (!r.ok) std::printf("%s: %s\n", c.command.c_str(), r.error.c_str());
        return r.ok;
    }
    const PlacedKind& kind(const char* name) const { return *state.placed.find(name); }
};

} // namespace

GIANT_TEST("water things: each kind and each ready one is added, changed, copied and taken away, one undo step each") {
    Fixture f;
    usize ready = 0;
    for (const char* name : {"lake", "river", "sea"}) {
        const PlacedKind& k = f.kind(name);
        GIANT_CHECK(k.group == "Water" && k.count() == 0 && f.commands.find(k.create) != nullptr);
        const auto make = PlacedThings::make_new(k, DVec3{20.0, 0.0, -30.0});
        GIANT_CHECK(make && f.run(*make) && k.count() == 1);
        const std::string first(k.row(0).name);
        GIANT_CHECK(first == k.title + " 1" && k.index_by_name(first) == usize{0} && !k.index_by_name("none"));
        // Its settings are its command's own, and put back as they read they change nothing.
        const ai::CommandDesc* set = f.commands.find(k.set);
        GIANT_CHECK(set != nullptr);
        const Json fields = k.fields(0);
        for (const auto& [field, value] : fields.items()) {
            GIANT_CHECK(set->input_schema["properties"].contains(field));
            GIANT_CHECK(f.run(PlacedThings::change(k, first, field, value)));
        }
        GIANT_CHECK(k.fields(0) == fields);
        // Every setting is on a card or on the automatic one.
        GIANT_CHECK(f.state.placed.cards(name).size() == 2);

        const auto copy = PlacedThings::copy_of(k, 0, DVec3{60.0, 0.0, 0.0});
        if (std::string(name) == "sea") {
            GIANT_CHECK(!copy && !k.refuses().empty() && !k.moves);
        } else {
            GIANT_CHECK(copy && f.run(*copy) && k.count() == 2 && k.row(1).name == k.title + " 2");
            GIANT_CHECK(f.commands.undo() && k.count() == 1);
        }
        GIANT_CHECK(f.run(PlacedThings::take_away(k, first)) && k.count() == 0);
        GIANT_CHECK(!k.refuses || k.refuses().empty());
        for (const PlacedKind::Ready& r : k.ready) {
            const auto one = PlacedThings::make_new(k, DVec3{0.0, 0.0, 0.0}, &r);
            GIANT_CHECK(one && f.run(*one) && k.count() == 1 && k.row(0).name == r.title + " 1");
            GIANT_CHECK(f.commands.undo() && k.count() == 0);
            ++ready;
        }
    }
    GIANT_CHECK(ready == water_presets().size());
}

GIANT_TEST("water things: random drags of points and of the whole, new points and points taken out, all undone") {
    Fixture f;
    std::mt19937 rng(71);
    std::uniform_real_distribution<double> step(-25.0, 25.0);
    for (const char* name : {"lake", "river"}) {
        const PlacedKind& k = f.kind(name);
        const auto make = PlacedThings::make_new(k, DVec3{10.0, 0.0, 10.0});
        GIANT_CHECK(make && f.run(*make));
        const std::vector<DVec3> before = k.parts(0);
        GIANT_CHECK(before.size() >= 2 && k.shape(0).points.size() == before.size() + (k.closed ? 1 : 0));
        int done = 0;
        for (int i = 0; i < 40; ++i) {
            const std::vector<DVec3> parts = k.parts(0);
            const usize part = rng() % parts.size();
            const DVec3 to{parts[part].x + step(rng), parts[part].y, parts[part].z + step(rng)};
            PlacedCommand c;
            const usize what = rng() % 5;
            if (what == 0) c = k.move_part(0, part, to);
            if (what == 1) c = k.move_part(0, part, DVec3{parts[part].x, parts[part].y + 0.5, parts[part].z});
            if (what == 2) c = k.move_all(0, DVec3{step(rng), 0.0, step(rng)});
            if (what == 3) {
                const usize at = parts.size() < 2 ? 0 : rng() % (parts.size() - (k.closed ? 0 : 1));
                const DVec3 next = parts[(at + 1) % parts.size()];
                c = k.insert_part(0, at, DVec3{(parts[at].x + next.x) / 2, parts[at].y, (parts[at].z + next.z) / 2});
            }
            if (what == 4) c = k.remove_part(0, part);
            // (While it is dragged: a shape as long as it is.)
            GIANT_CHECK(k.moving(0, part, to).points.size() == parts.size() + (k.closed ? 1 : 0));
            // A point may be refused (a shore across itself, too few left), and then nothing is changed.
            const std::vector<DVec3> was = k.parts(0);
            if (!c.command.empty() && f.commands.execute(c.command, c.args, {}).ok) {
                ++done;
                GIANT_CHECK(k.count() == 1);
                const usize wanted = was.size() + (what == 3 ? 1 : 0) - (what == 4 ? 1 : 0);
                GIANT_CHECK(k.parts(0).size() == wanted);
            } else {
                GIANT_CHECK(k.parts(0) == was);
            }
        }
        GIANT_CHECK(done > 20);
        for (int i = 0; i < done; ++i) GIANT_CHECK(f.commands.undo());
        GIANT_CHECK(k.parts(0) == before);
        GIANT_CHECK(f.run(PlacedThings::take_away(k, k.row(0).name)));
    }
}

GIANT_TEST("water things: a click on water finds it, ground in front hides it, and a recipe's has no handles") {
    Fixture f;
    const PlacedKind& k = f.kind("lake");
    const auto make = PlacedThings::make_new(k, DVec3{0.0, 0.0, 0.0});
    GIANT_CHECK(make && f.run(*make));
    const DVec3 at = *k.row(0).at;
    const Ray down{at + DVec3{0.0, 50.0, 0.0}, Vec3{0.0f, -1.0f, 0.0f}};
    const auto met = k.hit(down, 1000.0);
    GIANT_CHECK(met && met->index == 0 && std::abs(met->distance - 50.0) < 0.5);
    GIANT_CHECK(!k.hit(down, 10.0).has_value()); // (past what was asked)
    // A rock seen through it is what was clicked; one out of sight in the deep is not.
    world::Water& w = f.state.scene.water[0];
    w.absorption = {0.3f, 0.1f, 0.05f};
    w.turbidity = 0.0f;
    GIANT_CHECK(!k.hit(down, 53.0).has_value() && k.hit(down, 120.0).has_value());
    w.turbidity = 1.0f;
    GIANT_CHECK(k.hit(down, 53.0).has_value() && !k.hit(down, 51.0).has_value());
    f.state.render_settings.water = false;
    GIANT_CHECK(!k.hit(down, 1000.0).has_value());
    f.state.render_settings.water = true;
    GIANT_CHECK(!k.hit(Ray{at + DVec3{0.0, -40.0, 0.0}, Vec3{0.0f, -1.0f, 0.0f}}, 1000.0).has_value());
    GIANT_CHECK(k.movable(0));
    f.state.scene.water[0].from_recipe = true;
    GIANT_CHECK(!k.movable(0) && k.parts(0).empty());
}

GIANT_TEST("water things: a new one's and a copy's name is free among all water, and a handle let go where it was does nothing") {
    Fixture f;
    const PlacedKind &lake = f.kind("lake"), &river = f.kind("river");
    const auto make = [&](const PlacedKind& k, double x) {
        const auto c = PlacedThings::make_new(k, DVec3{x, 0.0, 0.0});
        return c && f.run(*c);
    };
    const auto rename = [&](const std::string& from, const char* to) { return f.run({"set_water", {{"name", from}, {"new_name", to}}}); };
    GIANT_CHECK(make(river, -80.0) && rename("River 1", "Lake 1"));
    GIANT_CHECK(make(lake, 80.0) && lake.row(0).name == "Lake 2");
    GIANT_CHECK(rename("Lake 2", "Valley") && rename("Lake 1", "Valley 2"));
    const auto copy = PlacedThings::copy_of(lake, 0, DVec3{30.0, 0.0, 0.0});
    GIANT_CHECK(copy && f.run(*copy) && lake.count() == 2 && lake.index_by_name("Valley 3"));

    for (const PlacedKind* k : {&lake, &river}) {
        const std::vector<DVec3> parts = k->parts(0);
        for (usize p = 0; p < parts.size(); ++p) {
            GIANT_CHECK(k->move_part(0, p, parts[p]).command.empty());
            GIANT_CHECK(!k->move_part(0, p, parts[p] + DVec3{0.0, 0.5, 0.0}).command.empty());
        }
        GIANT_CHECK(k->move_all(0, DVec3{}).command.empty());
    }
}
