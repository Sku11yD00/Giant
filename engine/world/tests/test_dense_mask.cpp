// Grass masks (dense_mask.h): where dense scatter layers may grow.
#include "giant/world/dense_mask.h"
#include "giant/world/scatter.h"
#include "giant/world/water.h"

#include "giant_test.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

using namespace giant;
using namespace giant::world;

namespace {

Terrain flat(i32 x0, i32 z0, i32 x1, i32 z1, float height, u32 samples = 16) {
    Terrain t;
    t.set_samples(samples);
    for (i32 z = z0; z <= z1; ++z) {
        for (i32 x = x0; x <= x1; ++x) t.set({x, z}, Terrain::Heights(usize{samples} * samples, height));
    }
    return t;
}

ScatterLayer grass(const char* name = "grass") {
    ScatterLayer l;
    l.name = name;
    l.dense = true;
    l.spacing = 0.5f;
    ScatterItem i;
    i.shape = Shape::plane;
    l.items = {i};
    return l;
}

Water lake(float level, double x0, double z0, double x1, double z1) {
    Water w;
    w.name = "lake";
    w.kind = WaterKind::lake;
    w.level = level;
    w.outline = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
    return w;
}

Water river(float level) {
    Water w;
    w.name = "river";
    w.kind = WaterKind::river;
    w.path = {{-10.0, 40.0, 6.0f, level}, {70.0, 56.0, 6.0f, level}};
    return w;
}

bool bit_at(const std::vector<u16>& texels, u32 bit, CellCoord tile, double x, double z) {
    const auto i = static_cast<u32>(std::floor((x / 64.0 - tile.x) * k_dense_mask_side));
    const auto j = static_cast<u32>(std::floor((z / 64.0 - tile.z) * k_dense_mask_side));
    return ((static_cast<u32>(texels[usize{j} * k_dense_mask_side + i]) >> bit) & 1u) != 0;
}

} // namespace

GIANT_TEST("dense layers: area, outline and erased dabs allowed, graph and avoid still refused; saved as text") {
    ScatterLayer l = grass();
    GIANT_CHECK(l.keep_out_of_water);
    l.area = ScatterArea{0.0, 0.0, 30.0, 30.0};
    l.outline = {{0.0, 0.0}, {40.0, 0.0}, {0.0, 40.0}};
    l.erase = {{5.0, 5.0, 2.0f}};
    GIANT_CHECK(!check_scatter_layer(l).has_value());
    ScatterLayer graphed = l;
    graphed.graph = ScatterGraph{};
    GIANT_CHECK(check_scatter_layer(graphed).has_value());
    ScatterLayer avoiding = l;
    avoiding.avoid = {{"rocks", 1.0f}};
    GIANT_CHECK(check_scatter_layer(avoiding).has_value());
    // JSON: the fields come back, keep_out_of_water only written when off.
    Scene scene;
    scene.scatter = {l};
    scene.scatter[0].keep_out_of_water = false;
    Scene back;
    GIANT_CHECK(!load_scene(save_scene(scene), back).has_value());
    GIANT_CHECK(back.scatter.size() == 1 && back.scatter[0] == scene.scatter[0]);
    scene.scatter[0].keep_out_of_water = true;
    GIANT_CHECK(save_scene(scene).find("keep_out_of_water") == std::string::npos);
    GIANT_CHECK(!load_scene(save_scene(scene), back).has_value() && back.scatter[0].keep_out_of_water);
    // Changing only a dense layer's mask places nothing again (dense layers are never placed).
    const std::vector<ScatterLayer> placed = placed_layers(scene.scatter, {});
    GIANT_CHECK(same_placed_layers(scene.scatter, {}, placed));
}

GIANT_TEST("dense masks: bits for the visible masked dense layers, in order; kept out of water only with water") {
    ScatterLayer plain = grass("plain");
    plain.keep_out_of_water = false; // (nothing holds it)
    ScatterLayer hidden = grass("hidden");
    hidden.visible = false;
    ScatterLayer rocks = grass("rocks");
    rocks.dense = false;
    ScatterLayer held = grass("b");
    held.area = ScatterArea{0.0, 0.0, 10.0, 10.0};
    const std::vector<ScatterLayer> layers{grass("a"), plain, hidden, rocks, held};
    GIANT_CHECK(!dense_layer_masked(plain, true) && dense_layer_masked(layers[0], true) && !dense_layer_masked(rocks, true));
    // With no water, only kept out of it: not masked (grows everywhere, no tiles to make).
    GIANT_CHECK(!dense_layer_masked(layers[0], false) && dense_layer_masked(held, false));
    std::vector<Water> water{lake(2.0f, 10.0, 10.0, 20.0, 20.0)};
    GIANT_CHECK(has_water(water));
    water[0].visible = false;
    GIANT_CHECK(!has_water(water));
    const DenseMask dry = dense_mask(layers, water);
    GIANT_CHECK(dry.rules.size() == 1 && dry.rules[0].bit == 0 && dry.water().empty());
    water[0].visible = true;
    DenseMaskBits bits;
    GIANT_CHECK(bits.update(layers, true) && !bits.update(layers, true));
    GIANT_CHECK(bits.bit_of("a") == 0 && bits.bit_of("b") == 1 && bits.bit_of("plain") == -1 && bits.bit_of("hidden") == -1);
    const DenseMask m = dense_mask(layers, water);
    GIANT_CHECK(m.rules.size() == 2 && m.rules[1].bit == 1 && m.water().size() == 1);
    std::vector<ScatterLayer> many(20, grass());
    for (usize k = 0; k < many.size(); ++k) many[k].name = "g" + std::to_string(k);
    DenseMaskBits capped;
    capped.update(many, true);
    GIANT_CHECK(capped.size() == k_max_dense_masks && capped.bit_of("g15") == 15 && capped.bit_of("g16") == -1);
}

GIANT_TEST("dense masks: a layer keeps its bit when an earlier one is hidden; a bit let go waits to be given again") {
    std::vector<ScatterLayer> layers{grass("a"), grass("b"), grass("c")};
    const std::vector<Water> water{lake(2.0f, 10.0, 10.0, 20.0, 20.0)};
    DenseMaskBits bits;
    bits.update(layers, true);
    GIANT_CHECK(bits.bit_of("a") == 0 && bits.bit_of("b") == 1 && bits.bit_of("c") == 2);
    // a hidden: b and c keep theirs; a's is held.
    layers[0].visible = false;
    GIANT_CHECK(bits.update(layers, true));
    GIANT_CHECK(bits.bit_of("a") == -1 && bits.bit_of("b") == 1 && bits.bit_of("c") == 2 && bits.held() == 1u);
    const DenseMask m = dense_mask(layers, water, bits);
    GIANT_CHECK(m.rules.size() == 2 && m.rules[0].bit == 1 && m.rules[1].bit == 2);
    GIANT_CHECK(same_dense_mask(m, layers, water, bits));
    // A new layer meanwhile: not the held bit.
    layers.push_back(grass("d"));
    GIANT_CHECK(bits.update(layers, true) && bits.bit_of("d") == 3);
    // Let go (no tile shows it any more): given again, to a shown again.
    bits.release_held();
    layers[0].visible = true;
    GIANT_CHECK(bits.update(layers, true) && bits.bit_of("a") == 0 && bits.held() == 0u);
    // Emptied counts as gone; unmasked too (no water, only kept out of it).
    layers[1].items.clear();
    bits.update(layers, true);
    GIANT_CHECK(bits.bit_of("b") == -1 && bits.held() == 2u);
    bits.update(layers, false);
    GIANT_CHECK(bits.size() == 0 && bits.held() == 15u);
}

GIANT_TEST("dense masks: a tile's texels are the reference's: area, outline, erased dab, lake, river") {
    const Terrain t = flat(-1, -1, 1, 1, 1.0f);
    std::vector<Water> water{lake(2.0f, 10.0, 10.0, 20.0, 20.0), river(2.0f), lake(0.5f, 40.0, 5.0, 50.0, 15.0)};
    water.push_back(lake(3.0f, 2.0, 2.0, 4.0, 4.0));
    water.back().visible = false; // (hidden: not there)
    ScatterLayer wet = grass("everywhere_dry"); // only kept out of water
    ScatterLayer held = grass("held");
    held.keep_out_of_water = false;
    held.area = ScatterArea{0.0, 0.0, 32.0, 64.0};
    held.outline = {{0.0, 0.0}, {64.0, 0.0}, {0.0, 64.0}};
    held.erase = {{8.0, 8.0, 2.0f}};
    const std::vector<ScatterLayer> layers{wet, held};
    const DenseMask mask = dense_mask(layers, water);
    GIANT_CHECK(mask.water().size() == 3);
    const CellCoord tile{0, 0};
    const std::vector<u16> texels = dense_mask_tile(mask, t, tile);
    GIANT_CHECK(texels.size() == usize{k_dense_mask_side} * k_dense_mask_side);
    usize differ = 0, set0 = 0, set1 = 0;
    for (u32 j = 0; j < k_dense_mask_side; ++j) {
        for (u32 i = 0; i < k_dense_mask_side; ++i) {
            const double x = dense_mask_texel(0, i, 64.0), z = dense_mask_texel(0, j, 64.0);
            const std::optional<double> g = t.height_at(x, z);
            const u32 v = texels[usize{j} * k_dense_mask_side + i];
            for (const DenseMaskRule& r : mask.rules) {
                const bool want = dense_mask_allows(r, mask.water(), x, z, g);
                if (want != (((v >> r.bit) & 1u) != 0)) ++differ;
            }
            set0 += v & 1u;
            set1 += (v >> 1) & 1u;
        }
    }
    GIANT_CHECK(differ == 0);
    GIANT_CHECK(set0 > 10000 && set1 > 3000 && set1 < 8192);
    // Where each is: in the lake and the river none of the dry one; the low lake's ground is over
    // its water; the held one inside its area and outline, not its dab.
    GIANT_CHECK(!bit_at(texels, 0, tile, 15.0, 15.0) && bit_at(texels, 0, tile, 25.0, 15.0));
    GIANT_CHECK(!bit_at(texels, 0, tile, 30.0, 47.5) && bit_at(texels, 0, tile, 30.0, 58.0));
    GIANT_CHECK(bit_at(texels, 0, tile, 45.0, 10.0) && bit_at(texels, 0, tile, 3.0, 3.0));
    GIANT_CHECK(bit_at(texels, 1, tile, 15.0, 15.0) && bit_at(texels, 1, tile, 20.0, 30.0));
    GIANT_CHECK(!bit_at(texels, 1, tile, 8.2, 8.3) && !bit_at(texels, 1, tile, 40.0, 10.0));
    GIANT_CHECK(!bit_at(texels, 1, tile, 30.0, 40.0)); // (outside the outline, inside the area)
    // The reference: under water as water_at says.
    GIANT_CHECK(under_water(water, 15.0, 15.0, 1.0) && !under_water(water, 45.0, 10.0, 1.0));
    // A tile with no rule reaching it: the held layer's bit nowhere, the dry one's everywhere.
    const std::vector<u16> far = dense_mask_tile(mask, t, {1, 1});
    for (const u16 v : far) GIANT_CHECK(v == 1u);
    // The sea over low ground: everything under it.
    std::vector<Water> sea(1);
    sea[0].kind = WaterKind::sea;
    sea[0].level = 5.0f;
    const std::vector<u16> drowned = dense_mask_tile(dense_mask(layers, sea), t, tile);
    for (u32 k = 0; k < drowned.size(); ++k) GIANT_CHECK((drowned[k] & 1u) == 0);
}

GIANT_TEST("dense masks: what changed says which areas to make again; same_dense_mask allocates nothing") {
    ScatterLayer l = grass();
    std::vector<ScatterLayer> layers{l};
    std::vector<Water> water{lake(2.0f, 10.0, 10.0, 20.0, 20.0)};
    DenseMaskBits bits;
    bits.update(layers, true);
    const DenseMask a = dense_mask(layers, water, bits);
    GIANT_CHECK(same_dense_mask(a, layers, water, bits));
    // An erased stroke: its dabs' boxes.
    layers[0].erase = {{100.0, 100.0, 2.0f}, {101.0, 100.0, 2.0f}};
    GIANT_CHECK(!same_dense_mask(a, layers, water, bits));
    const DenseMask b = dense_mask(layers, water, bits);
    const auto erased = dense_mask_changes(a, b);
    GIANT_CHECK(erased && erased->size() == 2 && (*erased)[0].area.from_x == 98.0 && !(*erased)[0].lake);
    // A lake's level: its bounds, once, marked as its level alone.
    water[0].level = 2.5f;
    water[0].color = {1.0f, 0.0f, 0.0f};
    const DenseMask c = dense_mask(layers, water, bits);
    const auto filled = dense_mask_changes(b, c);
    GIANT_CHECK(filled && filled->size() == 1 && (*filled)[0].area.from_x == 10.0 && (*filled)[0].area.to_z == 20.0);
    GIANT_CHECK((*filled)[0].lake == usize{0} && (*filled)[0].level_before == 2.0f);
    // Its shape: old and new bounds.
    water[0].outline[2].x = 30.0;
    const auto moved = dense_mask_changes(c, dense_mask(layers, water, bits));
    GIANT_CHECK(moved && moved->size() == 2 && !(*moved)[0].lake && (*moved)[1].area.to_x == 30.0);
    water[0].outline[2].x = 20.0;
    // Its colour alone is no change.
    water[0].color = {0.0f, 1.0f, 0.0f};
    GIANT_CHECK(same_dense_mask(c, layers, water, bits));
    // Anything else: everywhere.
    layers[0].area = ScatterArea{0.0, 0.0, 1.0, 1.0};
    GIANT_CHECK(!dense_mask_changes(c, dense_mask(layers, water, bits)).has_value());
    layers[0].area.reset();
    layers[0].keep_out_of_water = false;
    bits.update(layers, true);
    GIANT_CHECK(!dense_mask_changes(c, dense_mask(layers, water, bits)).has_value());
    // Water ignored when no layer keeps out of it.
    layers[0].erase.clear();
    layers[0].outline = {{0.0, 0.0}, {9.0, 0.0}, {0.0, 9.0}};
    bits.update(layers, true);
    const DenseMask d = dense_mask(layers, water, bits);
    GIANT_CHECK(d.water().empty());
    water[0].level = 9.0f;
    GIANT_CHECK(same_dense_mask(d, layers, water, bits));
}

GIANT_TEST("dense masks: a stroke going on extends the mask by its new dabs alone") {
    std::vector<ScatterLayer> layers{grass("a"), grass("b")};
    layers[1].area = ScatterArea{0.0, 0.0, 50.0, 50.0};
    const std::vector<Water> water{lake(2.0f, 10.0, 10.0, 20.0, 20.0)};
    DenseMaskBits bits;
    bits.update(layers, true);
    DenseMask mask = dense_mask(layers, water, bits);
    const DenseMask before = mask;
    std::vector<ScatterArea> added;
    GIANT_CHECK(extend_dense_mask(mask, layers, water, bits, added) && added.empty() && mask == before); // (nothing new)
    layers[1].erase = {{5.0, 5.0, 1.0f}};
    GIANT_CHECK(extend_dense_mask(mask, layers, water, bits, added));
    layers[1].erase.push_back({7.0, 5.0, 1.0f});
    layers[1].erase.push_back({9.0, 5.0, 1.0f});
    GIANT_CHECK(extend_dense_mask(mask, layers, water, bits, added));
    GIANT_CHECK(added.size() == 3 && added[2].from_x == 8.0 && mask == dense_mask(layers, water, bits));
    GIANT_CHECK(mask.water_held == before.water_held); // (the water shared, not copied)
    // Not a prefix (an undo took one away), or anything else changed: false, the mask untouched.
    const DenseMask kept = mask;
    layers[1].erase.erase(layers[1].erase.begin());
    GIANT_CHECK(!extend_dense_mask(mask, layers, water, bits, added) && mask == kept);
    layers[1].erase = kept.rules[1].erase;
    layers[1].erase.push_back({1.0, 1.0, 1.0f});
    layers[1].area->to_x = 40.0;
    GIANT_CHECK(!extend_dense_mask(mask, layers, water, bits, added) && mask == kept && added.size() == 3);
}

namespace {

// A terrain sloping along x from `low` to `high` over tiles -1 to 1 (so some texels of a tile are
// under a level and some over), with a hole or two in tile (1, 1).
Terrain slope(float low, float high) {
    Terrain t(64.0, true);
    t.set_samples(16);
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) {
            Terrain::Heights h(256);
            for (u32 j = 0; j < 16; ++j) {
                for (u32 i = 0; i < 16; ++i) {
                    const double wx = (x * 16 + static_cast<i32>(i) + 16) / 48.0;
                    h[j * 16 + i] = static_cast<float>(low + (high - low) * wx + 0.3 * std::sin(0.7 * (static_cast<i32>(j) + z * 16)));
                }
            }
            if (x == 1 && z == 1) h[5 * 16 + 5] = std::numeric_limits<float>::quiet_NaN();
            t.set({x, z}, std::move(h));
        }
    }
    return t;
}

// Texels that differ from the reference (dense_mask_allows with water_at and height_at a texel).
usize off_reference(const DenseMask& mask, const Terrain& t, CellCoord tile, usize* wet = nullptr) {
    const std::vector<u16> texels = dense_mask_tile(mask, t, tile);
    usize differ = 0;
    for (u32 j = 0; j < k_dense_mask_side; ++j) {
        for (u32 i = 0; i < k_dense_mask_side; ++i) {
            const double x = dense_mask_texel(tile.x, i, 64.0), z = dense_mask_texel(tile.z, j, 64.0);
            std::optional<double> g = t.height_at(x, z);
            if (g && std::isnan(*g)) g.reset();
            const bool want = dense_mask_allows(mask.rules[0], mask.water(), x, z, g);
            const bool got = (texels[usize{j} * k_dense_mask_side + i] & 1u) != 0;
            differ += want != got ? 1 : 0;
            if (wet != nullptr) *wet += got ? 0 : 1;
        }
    }
    return differ;
}

} // namespace

GIANT_TEST("dense masks: a tile at a time through water (wholly in a lake, partly, not at all; the sea) is the reference") {
    const Terrain t = slope(0.0f, 6.0f);
    const std::vector<ScatterLayer> layers{grass()};
    struct Case {
        const char* name;
        std::vector<Water> water;
        CellCoord tile;
        usize wet_min, wet_max; // texels under water
    };
    Water big = lake(3.0f, -80.0, -80.0, 150.0, 150.0); // holds tile (0, 0) whole
    Water slanted = big;
    slanted.outline = {{-80.0, -80.0}, {150.0, -80.0}, {150.0, 150.0}, {-80.0, 150.0}, {30.0, 30.0}}; // a notch into it
    std::vector<Water> sea(1);
    sea[0].kind = WaterKind::sea;
    sea[0].level = 2.5f;
    const usize all = usize{k_dense_mask_side} * k_dense_mask_side;
    const std::vector<Case> cases{
        {"inside, partly under its level", {big}, {0, 0}, 1, all - 1},
        {"inside, wholly under", {lake(9.0f, -80.0, -80.0, 150.0, 150.0)}, {0, 0}, all, all},
        {"inside, wholly over", {lake(-1.0f, -80.0, -80.0, 150.0, 150.0)}, {0, 0}, 0, 0},
        {"the shore across it", {lake(9.0f, 10.0, 10.0, 40.0, 30.0)}, {0, 0}, 1, all - 1},
        {"a notched shore", {slanted}, {0, 0}, 1, all - 1},
        {"none of it", {lake(9.0f, 100.0, 100.0, 120.0, 120.0)}, {0, 0}, 0, 0},
        {"a lake round a hole", {lake(9.0f, -80.0, -80.0, 200.0, 200.0)}, {1, 1}, all - 400, all - 1},
        {"the sea", sea, {0, 0}, 1, all - 1},
        {"the sea, a lake in it", {sea[0], lake(9.0f, 10.0, 10.0, 40.0, 30.0)}, {0, 0}, 1, all - 1},
        {"a river", {river(4.0f)}, {0, 0}, 1, all - 1},
    };
    for (const Case& c : cases) {
        const DenseMask mask = dense_mask(layers, c.water);
        usize wet = 0;
        const usize differ = off_reference(mask, t, c.tile, &wet);
        if (differ != 0 || wet < c.wet_min || wet > c.wet_max) std::printf("    %s: %zu differ, %zu wet\n", c.name, differ, wet);
        GIANT_CHECK(differ == 0);
        GIANT_CHECK(wet >= c.wet_min && wet <= c.wet_max);
    }
}

GIANT_TEST("dense masks: a lake's level moving keeps the tiles over or under both levels") {
    const Terrain t = slope(0.0f, 6.0f); // tile -1 about 0 to 2 m, 0 about 2 to 4, 1 about 4 to 6
    const std::vector<ScatterLayer> layers{grass()};
    std::vector<Water> water{lake(1.0f, -80.0, -80.0, 150.0, 70.0)};
    const DenseMask before = dense_mask(layers, water);
    water[0].level = 1.5f;
    const DenseMask after = dense_mask(layers, water);
    const auto changes = dense_mask_changes(before, after);
    GIANT_CHECK(changes && changes->size() == 1 && (*changes)[0].lake);
    if (!changes || changes->size() != 1) return;
    const DenseMaskChange& ch = (*changes)[0];
    // Over both: kept. Crossing them: made again. A tile beyond the shore: kept.
    GIANT_CHECK(dense_mask_keeps_tile(after, ch, t, {1, 0}) && dense_mask_keeps_tile(after, ch, t, {0, 0}));
    GIANT_CHECK(!dense_mask_keeps_tile(after, ch, t, {-1, 0}));
    // Under both, wholly inside: kept; the same ground with the shore across it: made again.
    water[0].level = 12.0f;
    const DenseMask high = dense_mask(layers, water);
    const auto raised = dense_mask_changes(after, high);
    GIANT_CHECK(raised && raised->size() == 1);
    water[0].level = 13.0f;
    const DenseMask higher = dense_mask(layers, water);
    const auto again = dense_mask_changes(high, higher);
    GIANT_CHECK(again && dense_mask_keeps_tile(higher, (*again)[0], t, {0, 0}));
    GIANT_CHECK(!dense_mask_keeps_tile(higher, (*again)[0], t, {0, 1})); // (the shore at z 70 crosses it)
    // Each kept tile is the same made before and after.
    for (const CellCoord tile : {CellCoord{1, 0}, CellCoord{0, 0}}) {
        GIANT_CHECK(dense_mask_tile(before, t, tile) == dense_mask_tile(after, t, tile));
    }
    GIANT_CHECK(dense_mask_tile(high, t, {0, 0}) == dense_mask_tile(higher, t, {0, 0}));
    // Anything but a level: never kept.
    DenseMaskChange plain = (*again)[0];
    plain.lake.reset();
    GIANT_CHECK(!dense_mask_keeps_tile(higher, plain, t, {1, 0}));
}

GIANT_TEST("dense masks: a hole (a cave's mouth) on the next tile's first row and column is read as no ground") {
    Terrain t = slope(0.0f, 6.0f);
    // Tile (1, 1)'s first sample is tile (0, 0)'s far corner, (1, 0)'s far row and (0, 1)'s far column.
    (*t.modify({1, 1}))[0] = std::numeric_limits<float>::quiet_NaN();
    (*t.modify({1, 1}))[3] = std::numeric_limits<float>::quiet_NaN(); // (and (1, 0)'s far row)
    const std::vector<ScatterLayer> layers{grass()};
    const std::vector<Water> water{lake(3.0f, -80.0, -80.0, 150.0, 150.0)};
    const DenseMask mask = dense_mask(layers, water);
    for (const CellCoord tile : {CellCoord{0, 0}, CellCoord{1, 0}, CellCoord{0, 1}, CellCoord{1, 1}}) {
        GIANT_CHECK(off_reference(mask, t, tile) == 0);
    }
}

GIANT_TEST("dense mask: nothing grows where a sea's high tide comes") {
    Water sea;
    sea.name = "sea";
    sea.kind = WaterKind::sea;
    sea.level = 2.0f;
    const std::vector<Water> still{sea};
    GIANT_CHECK(under_water(still, 0.0, 0.0, 1.9) && !under_water(still, 0.0, 0.0, 2.1));
    sea.tide = 3.0f;
    std::vector<Water> tidal{sea};
    GIANT_CHECK(under_water(tidal, 0.0, 0.0, 3.4) && !under_water(tidal, 0.0, 0.0, 3.6));
    tidal[0].visible = false;
    GIANT_CHECK(!under_water(tidal, 0.0, 0.0, 1.0));
}
