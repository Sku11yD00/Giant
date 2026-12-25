// The Outliner's icon and colour for each kind of thing (editor redesign, piece 4).
#include "../src/ui/entity_kinds.h"

#include "giant_test.h"

#include <set>
#include <string>

using namespace giant;
using namespace giant::editor;

GIANT_TEST("editor entity kinds: each thing gets the kind that says most about it") {
    world::Entity e;
    GIANT_CHECK(entity_kind(e).name == "Cube");
    e.shape = world::Shape::mesh;
    GIANT_CHECK(entity_kind(e).name == "Model");
    e.effect.on = true;
    GIANT_CHECK(entity_kind(e).name == "Effect"); // (what it does says more than its shape)
    e.lamp.on = true;
    GIANT_CHECK(entity_kind(e).name == "Light");
    e.person = 7;
    GIANT_CHECK(entity_kind(e).name == "Person");
    world::Entity s;
    for (const auto& [shape, name] : {std::pair{world::Shape::sphere, "Sphere"}, {world::Shape::plane, "Plane"}, {world::Shape::kit, "Kit"},
                                      {world::Shape::decal, "Decal"}, {world::Shape::cloth, "Cloth"}, {world::Shape::rope, "Rope"},
                                      {world::Shape::mesh, "Model"}, {world::Shape::cube, "Cube"}}) {
        s.shape = shape;
        GIANT_CHECK(entity_kind(s).name == name);
        // A prefab's part is a Prefab whatever its shape; a light in one is still a Light.
        world::Entity p = s;
        p.prefab.name = "lamp post";
        GIANT_CHECK(entity_kind(p).name == "Prefab");
        p.lamp.on = true;
        GIANT_CHECK(entity_kind(p).name == "Light");
    }
}

GIANT_TEST("editor entity kinds: every kind's colour stands off every theme's surfaces and a picked row, in every accent") {
    std::set<std::string> names;
    for (const EntityKind& k : entity_kinds()) {
        GIANT_CHECK(k.icon != nullptr && k.icon[0] != '\0' && k.fits != nullptr);
        GIANT_CHECK(names.insert(std::string(k.name)).second);
    }
    for (const ThemeColors& t : themes()) {
        for (const AccentChoice& a : accent_choices()) {
            const auto colours = entity_kind_colours(t, a.rgb);
            GIANT_CHECK(colours.size() == entity_kinds().size());
            for (const Rgb c : colours) {
                GIANT_CHECK(contrast(c, t.panel) >= 3.0f && contrast(c, t.field) >= 3.0f && contrast(c, t.raised) >= 3.0f);
                GIANT_CHECK(contrast(c, picked_row(t, a.rgb)) >= 3.0f);
            }
        }
    }
}

GIANT_TEST("editor entity kinds: a feature adds its own kind, tried before the plain shapes") {
    const usize before = entity_kinds().size();
    const EntityKind vehicle{"Test vehicle", "v", {0x80, 0x80, 0x80}, [](const world::Entity& e) { return e.name == "cart"; }};
    GIANT_CHECK(add_entity_kind(vehicle));
    GIANT_CHECK(!add_entity_kind(vehicle)); // (a name once)
    GIANT_CHECK(!add_entity_kind({"No test", "x", {}, nullptr}));
    GIANT_CHECK(entity_kinds().size() == before + 1);
    world::Entity cart;
    cart.name = "cart";
    GIANT_CHECK(entity_kind(cart).name == "Test vehicle");
    cart.lamp.on = true;
    GIANT_CHECK(entity_kind(cart).name == "Light");
    // Colours made again for the longer list.
    GIANT_CHECK(entity_kind_colours(themes()[0], accent_choices()[0].rgb).size() == before + 1);
}
