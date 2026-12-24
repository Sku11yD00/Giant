// The ground's relief: dense meshes near the camera lifted by the layers' relief images.
#include "../src/ground_relief.h"

#include "giant_test.h"

#include "giant/core/png.h"
#include "giant/texture/texture.h"

#include "giant/rhi/rhi.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace giant;
using namespace giant::editor;
using world::CellCoord;
using world::Terrain;

namespace {

// An image `w` wide whose red is `of(x, y)`.
template <typename F>
texture::Image image_of(u32 w, u32 h, F of) {
    texture::Image image;
    image.width = w;
    image.height = h;
    image.rgba.resize(usize{w} * h * 4, 255);
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) image.rgba[(usize{y} * w + x) * 4] = of(x, y);
    }
    return image;
}

std::shared_ptr<const ReliefImage> shared(const texture::Image& image) {
    return std::make_shared<ReliefImage>(relief_image(image));
}

ReliefInput flat_input(u32 samples, u32 detail, float height = 0.0f) {
    Terrain t;
    t.set_samples(samples);
    for (i32 z = -1; z <= 1; ++z) {
        for (i32 x = -1; x <= 1; ++x) t.set({x, z}, Terrain::Heights(usize{samples} * samples, height));
    }
    ReliefInput in;
    in.cell = {0, 0};
    in.heights = tile_heights(t, {0, 0});
    in.detail = detail;
    return in;
}

} // namespace

GIANT_TEST("ground relief: an image's heights are read between its texels, wrap, and average in its smaller levels") {
    // Left half black, right half white, 8 wide.
    const ReliefImage r = relief_image(image_of(8, 4, [](u32 x, u32) { return static_cast<u8>(x < 4 ? 0 : 255); }));
    GIANT_CHECK(r.levels.size() == 4 && r.levels[1].width == 4 && r.levels[3].width == 1 && r.levels[3].height == 1);
    GIANT_CHECK(r.at(0.25, 0.5, 0.0) == 0.0f && r.at(0.75, 0.5, 0.0) == 1.0f);
    GIANT_CHECK(std::abs(r.at(0.5, 0.5, 0.0) - 0.5f) < 1e-5f); // between the two texels at the middle
    GIANT_CHECK(std::abs(r.at(0.0, 0.5, 0.0) - 0.5f) < 1e-5f); // and across the wrap
    GIANT_CHECK(r.at(1.25, -3.5, 0.0) == 0.0f && r.at(-0.25, 7.5, 0.0) == 1.0f);
    // A mesh too coarse for the image reads a smaller level: all of it, its average.
    GIANT_CHECK(std::abs(r.at(0.25, 0.5, 1.0) - 0.5f) < 1e-5f);
    GIANT_CHECK(r.at(0.25, 0.5, 0.2) == 0.0f); // (texels a quarter wide still tell the halves apart)
    GIANT_CHECK(ReliefImage{}.at(0.3, 0.3, 0.0) == 0.5f);
    GIANT_CHECK(relief_image(texture::Image{}).levels.empty());
}

GIANT_TEST("ground relief: an image's heights worth the name leave out its darkest and brightest fiftieth") {
    // A scan's heights between 100 and 150 of 255, with a few stray texels at both ends.
    const ReliefImage scan = relief_image(image_of(100, 100, [](u32 x, u32 y) {
        if (y == 0 && x < 50) return u8{0};
        if (y == 1 && x < 50) return u8{255};
        return static_cast<u8>(100 + x / 2);
    }));
    GIANT_CHECK(std::abs(scan.low - 101.0f / 255.0f) < 1.5f / 255.0f && std::abs(scan.high - 149.0f / 255.0f) < 1.5f / 255.0f);
    GIANT_CHECK(scan.stands(0.0f) == 0.0f && scan.stands(1.0f) == 1.0f && std::abs(scan.stands(125.0f / 255.0f) - 0.5f) < 0.03f);
    // The whole range; one grey (nothing stands over anything: 0 everywhere, never a division by nothing).
    const ReliefImage whole = relief_image(image_of(256, 4, [](u32 x, u32) { return static_cast<u8>(x); }));
    GIANT_CHECK(whole.low < 0.03f && whole.high > 0.97f);
    // One grey, or a few levels of it (flat sand): not stretched into stones. 16 levels at least, about
    // its middle, held inside the range at its ends.
    const ReliefImage flat = relief_image(image_of(8, 8, [](u32, u32) { return u8{90}; }));
    GIANT_CHECK(std::abs(flat.low - 82.0f / 255.0f) < 1e-5f && std::abs(flat.high - 98.0f / 255.0f) < 1e-5f &&
                std::abs(flat.stands(90.0f / 255.0f) - 0.5f) < 1e-5f);
    const ReliefImage sand = relief_image(image_of(64, 64, [](u32 x, u32) { return static_cast<u8>(120 + x % 5); }));
    GIANT_CHECK(std::abs((sand.high - sand.low) - 16.0f / 255.0f) < 1e-5f && sand.low < 120.0f / 255.0f && sand.high > 124.0f / 255.0f);
    const ReliefImage white = relief_image(image_of(8, 8, [](u32, u32) { return u8{255}; }));
    const ReliefImage black = relief_image(image_of(8, 8, [](u32, u32) { return u8{0}; }));
    GIANT_CHECK(white.high == 1.0f && std::abs(white.low - 239.0f / 255.0f) < 1e-5f && black.low == 0.0f &&
                std::abs(black.high - 16.0f / 255.0f) < 1e-5f);
    const ReliefImage none = relief_image(texture::Image{});
    GIANT_CHECK(none.low == 0.0f && none.high == 1.0f);
}

GIANT_TEST("ground relief: each layer lifts the ground by its image where it shows") {
    ReliefInput in = flat_input(8, 4);
    ReliefInput::Layer rocks;
    rocks.layer.relief = 0.2f;
    rocks.layer.tiling = 4.0f;
    rocks.image = shared(image_of(2, 2, [](u32, u32) { return u8{255}; }));
    in.layers.push_back(rocks);
    GIANT_CHECK(std::abs(relief_at(in, 3.0, 5.0, 0.0f, 0.0f) - 0.1f) < 1e-6f); // white: half the relief up
    // A layer over it on steep ground, with no relief: flat there, and half way at its band's edge.
    ReliefInput::Layer cliff;
    cliff.layer.min_slope = 30.0f;
    cliff.layer.slope_blend = 10.0f;
    in.layers.push_back(cliff);
    GIANT_CHECK(std::abs(relief_at(in, 3.0, 5.0, 0.0f, 10.0f) - 0.1f) < 1e-6f);
    GIANT_CHECK(relief_at(in, 3.0, 5.0, 0.0f, 60.0f) == 0.0f);
    GIANT_CHECK(std::abs(relief_at(in, 3.0, 5.0, 0.0f, 30.0f) - 0.05f) < 1e-6f);
    // Painted on level ground: it covers as far as it is painted, between the samples.
    in.paint.assign(usize{9} * 9 * world::k_paint_channels, 0);
    in.paint[(usize{2} * 9 + 2) * world::k_paint_channels] = 255; // sample (2, 2) at (16 m, 16 m): layer 1
    GIANT_CHECK(relief_at(in, 16.0, 16.0, 0.0f, 0.0f) == 0.0f);
    GIANT_CHECK(std::abs(relief_at(in, 20.0, 16.0, 0.0f, 0.0f) - 0.05f) < 1e-6f);
    GIANT_CHECK(std::abs(relief_at(in, 24.0, 16.0, 0.0f, 0.0f) - 0.1f) < 1e-6f);
    // Black digs as far as white lifts; no image, or no relief, does nothing.
    in.layers.resize(1);
    in.layers[0].image = shared(image_of(2, 2, [](u32, u32) { return u8{0}; }));
    GIANT_CHECK(std::abs(relief_at(in, 3.0, 5.0, 0.0f, 0.0f) + 0.1f) < 1e-6f);
    in.layers[0].image = nullptr;
    GIANT_CHECK(relief_at(in, 3.0, 5.0, 0.0f, 0.0f) == 0.0f);
}

GIANT_TEST("ground relief: a tile's surface is the ground's, finer, lifted, with the ground's normals") {
    // Without relief and at detail 1: tile_surface's own.
    ReliefInput plain = flat_input(8, 1, 2.0f);
    const TileSurface a = tile_surface(plain.heights);
    const TileSurface b = relief_surface(plain);
    GIANT_CHECK(a.mesh.vertices.size() == b.mesh.vertices.size() && a.mesh.indices == b.mesh.indices && a.edge == b.edge);
    bool same = a.mesh.vertices.size() == b.mesh.vertices.size();
    for (usize i = 0; same && i < a.mesh.vertices.size(); ++i) {
        same = a.mesh.vertices[i].position == b.mesh.vertices[i].position && a.mesh.vertices[i].normal == b.mesh.vertices[i].normal;
    }
    GIANT_CHECK(same);

    // Stripes 4 m wide along x (tiling 8 m, an image 2 wide), 8 samples of 8 m, 4 vertices a sample.
    ReliefInput in = flat_input(8, 4, 2.0f);
    ReliefInput::Layer stripes;
    stripes.layer.relief = 0.5f;
    stripes.layer.tiling = 8.0f;
    stripes.layer.far_tiling = 1.0f; // (stripes may not be turned: no patches)
    stripes.image = shared(image_of(2, 1, [](u32 x, u32) { return static_cast<u8>(x == 0 ? 0 : 255); }));
    in.layers.push_back(stripes);
    const TileSurface s = relief_surface(in);
    const u32 row = 8 * 4 + 1;
    GIANT_CHECK(s.mesh.vertices.size() == usize{row} * row && s.mesh.indices.size() == usize{32} * 32 * 6);
    float lowest = 1e9f, highest = -1e9f;
    bool up = true, placed = true, edges = true;
    for (u32 j = 0; j < row; ++j) {
        for (u32 i = 0; i < row; ++i) {
            const geometry::Vertex& v = s.mesh.vertices[usize{j} * row + i];
            lowest = std::min(lowest, v.position.y);
            highest = std::max(highest, v.position.y);
            up = up && v.normal == Vec3{0.0f, 1.0f, 0.0f};
            placed = placed && v.position.x == static_cast<float>(i) * 2.0f && v.position.z == static_cast<float>(j) * 2.0f;
            edges = edges && (s.edge[usize{j} * row + i] != 0) == (i == 0 || j == 0 || i == row - 1 || j == row - 1);
        }
    }
    GIANT_CHECK(up && placed && edges);
    GIANT_CHECK(std::abs(lowest - 1.75f) < 1e-5f && std::abs(highest - 2.25f) < 1e-5f);
    // (x = 2 m is the middle of the black stripe, x = 6 m of the white.)
    GIANT_CHECK(std::abs(s.mesh.vertices[1].position.y - 1.75f) < 1e-5f && std::abs(s.mesh.vertices[3].position.y - 2.25f) < 1e-5f);

    // A skirt hangs from the relief's own edge.
    in.heights.skirt = 8.0f;
    const TileSurface skirted = relief_surface(in);
    GIANT_CHECK(skirted.mesh.vertices.size() == usize{row} * row + 4u * row &&
                skirted.mesh.indices.size() == usize{32} * 32 * 6 + 4u * 32u * 12u);
    GIANT_CHECK(skirted.mesh.vertices[usize{row} * row + 1].position.y == s.mesh.vertices[1].position.y - 8.0f);

    // Positions are told from whole counts: far from the origin, the same stripes.
    ReliefInput off = in;
    off.cell = {4000, -4000};
    off.heights.skirt = 0.0f;
    const TileSurface there = relief_surface(off);
    bool as_here = there.mesh.vertices.size() == s.mesh.vertices.size();
    for (usize i = 0; as_here && i < s.mesh.vertices.size(); ++i) {
        as_here = std::abs(there.mesh.vertices[i].position.y - s.mesh.vertices[i].position.y) < 1e-4f;
    }
    GIANT_CHECK(as_here);
}

GIANT_TEST("ground relief: an image larger than any mesh reads keeps its first level of 1024 a side or less") {
    const ReliefImage big = relief_image(image_of(4096, 2048, [](u32 x, u32) { return static_cast<u8>(x < 2048 ? 0 : 255); }));
    GIANT_CHECK(!big.levels.empty() && big.levels[0].width == 1024 && big.levels[0].height == 512);
    GIANT_CHECK(big.levels.back().width == 1 && big.levels.back().height == 1);
    GIANT_CHECK(big.at(0.25, 0.5, 0.0) == 0.0f && big.at(0.75, 0.5, 0.0) == 1.0f);
    const ReliefImage small = relief_image(image_of(1024, 1024, [](u32, u32) { return u8{255}; }));
    GIANT_CHECK(small.levels[0].width == 1024);
}

GIANT_TEST("ground relief: none is built while flying fast or high, nor when off, and a loading screen builds whatever") {
    Terrain t;
    t.set_samples(8);
    for (i32 z = -2; z <= 2; ++z) {
        for (i32 x = -2; x <= 2; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    TerrainMeshes ground(nullptr);
    ground.finish(t);
    GroundRelief relief(nullptr, ground);
    relief.detail = 2;
    relief.reach = 0;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_ground_relief_held";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const texture::Image image = image_of(4, 4, [](u32 x, u32) { return static_cast<u8>(x % 2 == 0 ? 0 : 255); });
    const std::string png = encode_png_rgba(4, 4, image.rgba);
    std::ofstream(dir / "h.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    world::TerrainLayer rocks;
    rocks.relief_map = (dir / "h.png").generic_string();
    rocks.relief = 0.2f;
    t.material.layers = {rocks};
    // Frames until `until` (the workers are given time between them), `limit` at most.
    const auto frames = [&](DVec3 camera, auto until, u32 limit = 1000) {
        for (u32 i = 0; i < limit && !until(); ++i) {
            relief.update(t, camera);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    // High over the ground: the image is read, nothing is built, and nothing waits.
    const DVec3 high{10.0, 1.0 + 500.0, 10.0};
    relief.max_height = 120.0;
    frames(high, [&] { return relief.stats().images == 1; });
    frames(high, [] { return false; }, 60);
    GIANT_CHECK(relief.stats().images == 1 && relief.stats().built == 0 && relief.stats().tiles == 0 && relief.settled());
    // A loading screen's end builds it all the same.
    relief.finish(t, high);
    GIANT_CHECK(relief.stats().built == 1 && relief.stats().tiles == 1);
    // Off: the tile goes back to its own mesh and none is built; on again: built again.
    relief.on = false;
    relief.finish(t, {10.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 0 && relief.stats().built == 1 && relief.settled());
    relief.on = true;
    // Down on the ground and still: built.
    frames({10.0, 2.0, 10.0}, [&] { return relief.stats().tiles == 1; });
    GIANT_CHECK(relief.stats().tiles == 1 && relief.stats().built == 2);
    // Fast over it (a tile a frame): the next tiles get none while it lasts.
    relief.max_speed = 25.0;
    double x = 10.0;
    for (u32 i = 0; i < 40; ++i) {
        x += 3.0; // (at 5 ms a frame: 600 m/s)
        relief.update(t, {x, 2.0, 10.0});
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    GIANT_CHECK(relief.stats().built == 2);
    // Stopped: the speed falls away and the tile under the camera is built.
    frames({x, 2.0, 10.0}, [&] { return relief.stats().built == 3; });
    GIANT_CHECK(relief.stats().built == 3);
    GIANT_CHECK(!relief.stats().held);
    // A cut (the camera put kilometres off in one frame, and back): not flight. The tile, let go
    // while away, is built again at once and not seconds later.
    relief.update(t, {x + 5000.0, 2.0, 10.0});
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    GIANT_CHECK(relief.stats().tiles == 0);
    frames({x, 2.0, 10.0}, [&] { return relief.stats().built == 4; }, 60);
    GIANT_CHECK(relief.stats().built == 4 && !relief.stats().held);
    std::filesystem::remove_all(dir);
}

GIANT_TEST("ground relief: tiles meet along their edges, and there is none where there is no ground") {
    Terrain t;
    t.set_samples(8);
    const auto bumpy = [&](CellCoord c) {
        Terrain::Heights h(64);
        for (usize j = 0; j < 8; ++j) {
            for (usize i = 0; i < 8; ++i) {
                h[j * 8 + i] = std::sin(0.05f * static_cast<float>(c.x * 64 + static_cast<i32>(i) * 8)) * 3.0f +
                               std::cos(0.07f * static_cast<float>(c.z * 64 + static_cast<i32>(j) * 8)) * 2.0f;
            }
        }
        return h;
    };
    for (i32 z = 0; z < 2; ++z) {
        for (i32 x = 0; x < 3; ++x) t.set({x, z}, bumpy({x, z}));
    }
    ReliefInput::Layer rocks;
    rocks.layer.relief = 0.3f;
    rocks.layer.tiling = 48.0f; // (does not divide a tile: the image runs on across the edge)
    rocks.image = shared(image_of(16, 16, [](u32 x, u32 y) { return static_cast<u8>((x * 37 + y * 91) % 256); }));
    const auto surface = [&](CellCoord c) {
        ReliefInput in;
        in.cell = c;
        in.heights = tile_heights(t, c);
        in.detail = 4;
        in.layers.push_back(rocks);
        return relief_surface(in);
    };
    const TileSurface a = surface({0, 0});
    const TileSurface b = surface({1, 0});
    const u32 row = 33;
    bool meet = true;
    float lifted = 0.0f;
    for (u32 j = 0; j < row; ++j) {
        const geometry::Vertex& va = a.mesh.vertices[usize{j} * row + 32];
        const geometry::Vertex& vb = b.mesh.vertices[usize{j} * row];
        meet = meet && std::abs(va.position.y - vb.position.y) < 1e-4f && va.position.z == vb.position.z &&
               std::abs(va.normal.x - vb.normal.x) < 1e-5f && std::abs(va.normal.y - vb.normal.y) < 1e-5f;
        lifted = std::max(lifted, std::abs(va.position.y - static_cast<float>(*t.height_at(64.0, j * 2.0))));
    }
    GIANT_CHECK(meet);
    GIANT_CHECK(lifted > 0.05f && lifted <= 0.15f + 1e-4f);
    // {2, 0}'s +x neighbour is missing: its last column of squares has no ground past the edge
    // sample, as tile_surface leaves it (no triangles there), and nothing reads what is not set.
    const TileSurface plain = tile_surface(tile_heights(t, {2, 0}));
    const TileSurface edge = surface({2, 0});
    GIANT_CHECK(edge.mesh.indices.size() == plain.mesh.indices.size() * 16);
    bool finite = true;
    for (const u32 i : edge.mesh.indices) finite = finite && std::isfinite(edge.mesh.vertices[i].position.y);
    GIANT_CHECK(finite);
}

GIANT_TEST("ground relief: tiles round the camera are built off the main thread, follow it, and follow changes") {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_ground_relief";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const texture::Image image = image_of(8, 8, [](u32 x, u32 y) { return static_cast<u8>((x + y) % 2 == 0 ? 40 : 220); });
    const std::string png = encode_png_rgba(image.width, image.height, image.rgba);
    const std::string path = (dir / "rocks.png").generic_string();
    std::ofstream(dir / "rocks.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));

    Terrain t;
    t.set_samples(8);
    for (i32 z = -3; z <= 3; ++z) {
        for (i32 x = -3; x <= 3; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    TerrainMeshes ground(nullptr);
    ground.finish(t);
    GroundRelief relief(nullptr, ground);
    relief.detail = 4;
    const DVec3 camera{10.0, 2.0, 10.0};
    // No layer with relief: nothing is built.
    relief.finish(t, camera);
    GIANT_CHECK(relief.stats().tiles == 0 && relief.stats().built == 0 && relief.settled());
    world::TerrainLayer rocks;
    rocks.relief_map = path;
    rocks.relief = 0.2f;
    t.material.layers = {rocks};
    relief.update(t, camera);
    GIANT_CHECK(!relief.settled()); // (the image is read on a worker first)
    // The renderer's layers: a height image is not read where patches meet until the relief's own
    // is read (the colour goes by its brightness till then; it stays named, so it stays wanted),
    // then between the image's low and high.
    std::vector<render::TerrainLayer> drawn(2);
    const auto name = [&] {
        for (render::TerrainLayer& d : drawn) {
            d.height_texture = render::TextureId{7};
            d.height_read = true;
        }
    };
    name();
    {
        GroundRelief unread(nullptr, ground);
        unread.height_ranges(t.material.layers, drawn);
        GIANT_CHECK(!drawn[0].height_read && !drawn[1].height_read && drawn[0].height_texture == render::TextureId{7});
    }
    relief.finish(t, camera);
    name();
    relief.height_ranges(t.material.layers, drawn);
    GIANT_CHECK(drawn[0].height_read && drawn[0].height_texture == render::TextureId{7} &&
                std::abs(drawn[0].height_low - 40.0f / 255.0f) < 1e-4f && std::abs(drawn[0].height_high - 220.0f / 255.0f) < 1e-4f);
    GIANT_CHECK(!drawn[1].height_read); // (a layer the scene does not have)
    GroundReliefStats s = relief.stats();
    GIANT_CHECK(s.tiles == 9 && s.building == 0 && s.built == 9 && s.images == 1 && s.failed == 0 && relief.settled());
    GIANT_CHECK(s.triangles == 9u * 32u * 32u * 2u);
    // Nothing changed: nothing is built again.
    relief.finish(t, camera);
    GIANT_CHECK(relief.stats().built == 9);
    // A tile on: three new tiles come into reach; those just behind are kept (within `keep` metres).
    relief.finish(t, {70.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().built == 12 && relief.stats().tiles == 12);
    // Further into it: they go back to their own meshes. Stepping back builds them again.
    relief.finish(t, {90.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().built == 12 && relief.stats().tiles == 9);
    // Two tiles on (the ground ends a tile further): one new column, and the one just out of reach kept.
    relief.finish(t, {200.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 9 && relief.stats().built == 15);
    // The ground sculpted: that tile and those whose meshes reach into it.
    const u64 before = relief.stats().built;
    t.modify({3, 0})->at(9) = 2.0f;
    ground.finish(t);
    relief.finish(t, {200.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().built > before && relief.stats().built <= before + 9);
    // The relief's height changed: every tile in reach again; taken off: none are drawn.
    const u64 sculpted = relief.stats().built;
    t.material.layers[0].relief = 0.1f;
    relief.finish(t, {200.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().built == sculpted + 6 && relief.stats().tiles == 6);
    // (One kept beyond reach is not built again: it goes back to its own.)
    relief.finish(t, {130.0, 2.0, 10.0});
    relief.finish(t, {194.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 9 && relief.stats().built == sculpted + 9);
    t.material.layers[0].relief = 0.15f;
    relief.finish(t, {194.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 6 && relief.stats().built == sculpted + 15);
    t.material.layers[0].relief = 0.0f;
    relief.finish(t, {200.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 0 && relief.settled());
    // An image that cannot be read: said so, nothing built, and nothing waits for it.
    t.material.layers[0].relief = 0.2f;
    t.material.layers[0].relief_map = (dir / "none.png").generic_string();
    relief.finish(t, {200.0, 2.0, 10.0});
    GIANT_CHECK(relief.stats().tiles == 0 && relief.stats().failed == 1 && relief.settled());
    std::filesystem::remove_all(dir);
}

GIANT_TEST("ground relief: a built tile is drawn in its tile's place once the renderer can draw it, and given back") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    Terrain t;
    t.set_samples(8);
    t.set({0, 0}, Terrain::Heights(64, 1.0f));
    t.set({1, 0}, Terrain::Heights(64, 1.0f));
    TerrainMeshes ground(renderer.get());
    GroundRelief relief(renderer.get(), ground);
    relief.detail = 2;
    relief.reach = 0; // the camera's tile alone
    const DVec3 camera{10.0, 2.0, 10.0};
    const auto frames = [&](auto until) {
        for (u32 i = 0; i < 4 && !until(); ++i) {
            ground.finish(t);
            relief.finish(t, camera);
        }
    };
    frames([&] { return ground.mesh({0, 0}) != render::k_no_mesh && ground.mesh({1, 0}) != render::k_no_mesh; });
    const render::MeshId own = ground.mesh({0, 0});
    const render::MeshId other = ground.mesh({1, 0});
    GIANT_CHECK(own != render::k_no_mesh && other != render::k_no_mesh && relief.stats().tiles == 0);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_ground_relief_drawn";
    std::filesystem::create_directories(dir);
    const texture::Image pixels = image_of(4, 4, [](u32 x, u32 y) { return static_cast<u8>((x + y) % 2 == 0 ? 0 : 255); });
    const std::string png = encode_png_rgba(4, 4, pixels.rgba);
    std::ofstream(dir / "h.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    world::TerrainLayer rocks;
    rocks.relief_map = (dir / "h.png").generic_string();
    rocks.relief = 0.2f;
    t.material.layers = {rocks};
    ground.take_changed();
    frames([&] { return relief.stats().tiles == 1 && relief.settled(); });
    GIANT_CHECK(relief.stats().tiles == 1 && relief.stats().triangles == 16u * 16u * 2u);
    // The camera's tile draws the relief's mesh; the other keeps its own; the tile counts as changed.
    GIANT_CHECK(ground.mesh({0, 0}) != own && ground.mesh({0, 0}) != render::k_no_mesh && ground.mesh({1, 0}) == other);
    const std::vector<CellCoord> changed = ground.take_changed();
    GIANT_CHECK(std::find(changed.begin(), changed.end(), CellCoord{0, 0}) != changed.end());
    // The ground sculpted under it: its own mesh, which follows at once, shows until the new
    // relief is built (stale relief would hide the brush's work for most of a second).
    const render::MeshId with_relief = ground.mesh({0, 0});
    t.modify({0, 0})->at(9) = 3.0f;
    relief.update(t, camera);
    GIANT_CHECK(ground.mesh({0, 0}) != with_relief && relief.stats().tiles == 0 && !relief.settled());
    // Sculpted again while that one is built: what was made from the stroke before is not drawn.
    t.modify({0, 0})->at(9) = 4.0f;
    const u64 built = relief.stats().built;
    for (u32 i = 0; i < 400 && relief.stats().built == built; ++i) {
        relief.update(t, camera);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    GIANT_CHECK(relief.stats().built == built + 1 && relief.stats().tiles == 0 && !relief.settled());
    frames([&] { return relief.stats().tiles == 1 && relief.settled(); });
    GIANT_CHECK(relief.stats().tiles == 1 && relief.stats().built == built + 2);
    ground.take_changed();
    // Relief taken off: its own mesh again (the sculpted ground's).
    const render::MeshId lifted = ground.mesh({0, 0});
    t.material.layers[0].relief = 0.0f;
    frames([&] { return relief.stats().tiles == 0; });
    GIANT_CHECK(ground.mesh({0, 0}) != lifted && ground.mesh({0, 0}) != render::k_no_mesh && ground.take_changed().size() == 1);
    std::filesystem::remove_all(dir);
}

GIANT_TEST("ground relief: a big tile's hierarchy is built as four quarters at once and joined, whole at every level") {
    ReliefInput in = flat_input(32, 4, 1.0f); // 128 squares a side: 32,768 triangles and the skirts
    in.heights.skirt = 0.5f;
    ReliefInput::Layer rocks;
    rocks.layer.relief = 0.3f;
    rocks.layer.tiling = 2.0f;
    rocks.image = shared(image_of(64, 64, [](u32 x, u32 y) { return static_cast<u8>((x * 2654435761u ^ y * 40503u) >> 13); }));
    in.layers.push_back(rocks);
    const TileSurface s = relief_surface(in);
    GIANT_CHECK(s.mesh.indices.size() / 3 < k_relief_cut_triangles);
    JobSystem jobs(3);
    // Under the cut size: the plain build.
    const geometry::ClusterMesh plain = relief_clusters(s, jobs);
    const geometry::ClusterMesh whole = geometry::build_clusters(s.mesh, s.edge, geometry::Growing{false, {}});
    GIANT_CHECK(plain.indices == whole.indices && plain.groups.size() == whole.groups.size());
    // Cut (the four quarters as relief_clusters makes them, by hand here: each built, then joined).
    std::vector<geometry::ClusterMesh> quarters;
    std::vector<u8> owner(s.mesh.vertices.size(), 0xFF);
    std::vector<u8> locked = s.edge;
    locked.resize(s.mesh.vertices.size(), 0);
    const usize triangles = s.mesh.indices.size() / 3;
    std::vector<u8> part_of(triangles);
    for (usize t = 0; t < triangles; ++t) {
        const u32* tri = &s.mesh.indices[t * 3];
        const Vec3 sum = s.mesh.vertices[tri[0]].position + s.mesh.vertices[tri[1]].position + s.mesh.vertices[tri[2]].position;
        part_of[t] = static_cast<u8>((sum.x >= 96.0f ? 1 : 0) + (sum.z >= 96.0f ? 2 : 0)); // the tile is 64 m: its middle x 3
        for (u32 k = 0; k < 3; ++k) {
            if (owner[tri[k]] == 0xFF) owner[tri[k]] = part_of[t];
            else if (owner[tri[k]] != part_of[t]) locked[tri[k]] = geometry::k_vertex_locked;
        }
    }
    usize source = 0;
    for (u8 part = 0; part < 4; ++part) {
        geometry::TriangleMesh own;
        std::vector<u8> own_locked;
        std::vector<u32> place(s.mesh.vertices.size(), ~0u);
        for (usize t = 0; t < triangles; ++t) {
            if (part_of[t] != part) continue;
            for (u32 k = 0; k < 3; ++k) {
                const u32 v = s.mesh.indices[t * 3 + k];
                if (place[v] == ~0u) {
                    place[v] = static_cast<u32>(own.vertices.size());
                    own.vertices.push_back(s.mesh.vertices[v]);
                    own_locked.push_back(locked[v]);
                }
                own.indices.push_back(place[v]);
            }
        }
        GIANT_CHECK(!own.indices.empty());
        source += own.indices.size() / 3;
        quarters.push_back(geometry::build_clusters(own, own_locked, geometry::Growing{false, {}}));
    }
    GIANT_CHECK(source == triangles);
    const geometry::ClusterMesh joined = geometry::merge_clusters(std::move(quarters));
    GIANT_CHECK(!joined.empty() && joined.source_triangles == triangles && joined.grow.empty());
    // Groups in increasing depth, their clusters following one another; every cluster's numbers in range.
    usize next_cluster = 0, depth0 = 0;
    bool ordered = true, in_range = true;
    for (usize g = 0; g < joined.groups.size(); ++g) {
        const geometry::ClusterGroup& group = joined.groups[g];
        ordered = ordered && (g == 0 || joined.groups[g - 1].depth <= group.depth) && group.first_cluster == next_cluster;
        next_cluster += group.cluster_count;
        for (u32 c = 0; c < group.cluster_count; ++c) {
            const geometry::Cluster& cluster = joined.clusters[group.first_cluster + c];
            in_range = in_range && cluster.group == g && cluster.refined < static_cast<i32>(g) &&
                       (cluster.refined >= 0) == (group.depth > 0) &&
                       usize{cluster.first_index} + cluster.triangle_count * 3 <= joined.indices.size();
            if (cluster.refined >= 0) in_range = in_range && joined.groups[static_cast<usize>(cluster.refined)].depth < group.depth;
            if (group.depth == 0) depth0 += cluster.triangle_count;
            for (u32 i = 0; i < cluster.triangle_count * 3; ++i) {
                in_range = in_range && joined.indices[cluster.first_index + i] < joined.vertices.size();
            }
        }
    }
    GIANT_CHECK(ordered && in_range && next_cluster == joined.clusters.size());
    GIANT_CHECK(depth0 == triangles); // the finest level is every triangle of the surface
    GIANT_CHECK(joined.levels == joined.groups.back().depth + 1 && joined.nodes.size() >= joined.levels);
    // relief_clusters' own cut (asked for at this size) gives the same mesh, each time, also from
    // inside a job of the pool it uses (as a tile's build runs).
    const geometry::ClusterMesh cut = relief_clusters(s, jobs, 1000);
    GIANT_CHECK(cut.indices == joined.indices && cut.groups.size() == joined.groups.size() &&
                cut.clusters.size() == joined.clusters.size() && cut.nodes.size() == joined.nodes.size());
    geometry::ClusterMesh inside;
    WaitGroup group;
    jobs.submit(group, [&] { inside = relief_clusters(s, jobs, 1000); });
    jobs.wait(group);
    GIANT_CHECK(inside.indices == cut.indices && inside.vertices.size() == cut.vertices.size());
    // Whole at every level: the coarsest clusters alone (each quarter's last) close along the cuts,
    // every edge not on the surface's own border used by two triangles, by place.
    std::map<std::pair<std::array<u32, 3>, std::array<u32, 3>>, int> edges;
    const auto place = [&](u32 v) {
        const Vec3& q = cut.vertices[v].position;
        std::array<u32, 3> bits{};
        std::memcpy(bits.data(), &q.x, 12);
        return bits;
    };
    usize coarsest = 0;
    for (const geometry::Cluster& cluster : cut.clusters) {
        if (cut.groups[cluster.group].simplified.error < geometry::k_terminal_error) continue;
        coarsest += cluster.triangle_count;
        for (u32 tri = 0; tri < cluster.triangle_count; ++tri) {
            for (u32 e = 0; e < 3; ++e) {
                const auto a = place(cut.indices[cluster.first_index + tri * 3 + e]);
                const auto b = place(cut.indices[cluster.first_index + tri * 3 + (e + 1) % 3]);
                ++edges[{std::min(a, b), std::max(a, b)}];
            }
        }
    }
    GIANT_CHECK(coarsest > 0 && coarsest < triangles / 4);
    usize open = 0;
    for (const auto& [edge, uses] : edges) {
        if (uses == 2) continue;
        // (The skirts' walls are two-sided, and hang from the border: their edges are used more or less.)
        Vec3 a, b;
        std::memcpy(&a.x, edge.first.data(), 12);
        std::memcpy(&b.x, edge.second.data(), 12);
        const auto on_border = [](const Vec3& q) { return q.x == 0.0f || q.z == 0.0f || q.x == 64.0f || q.z == 64.0f; };
        if (!(on_border(a) && on_border(b))) ++open;
    }
    GIANT_CHECK(open == 0);
    // Nothing to join, and one part: as they are.
    GIANT_CHECK(geometry::merge_clusters({}).empty());
    std::vector<geometry::ClusterMesh> one;
    one.push_back(whole);
    GIANT_CHECK(geometry::merge_clusters(std::move(one)).indices == whole.indices);
}

GIANT_TEST("ground relief: a tile takes the whole detail only by the camera, half and a quarter farther, never under 6") {
    GIANT_CHECK(relief_detail_at(16, 0.0) == 16 && relief_detail_at(16, 24.0) == 16 && relief_detail_at(16, 25.0) == 8 &&
                relief_detail_at(16, 88.0) == 8 && relief_detail_at(16, 89.0) == 6);
    GIANT_CHECK(relief_detail_at(12, 50.0) == 6 && relief_detail_at(8, 500.0) == 6);
    GIANT_CHECK(relief_detail_at(6, 500.0) == 6 && relief_detail_at(4, 500.0) == 4 && relief_detail_at(1, 0.0) == 1 &&
                relief_detail_at(99, 0.0) == 16);
    // Memory: the default takes well under a gigabyte, the most at reach 2 some three (not the
    // eight every tile at 16 would).
    GIANT_CHECK(relief_memory(6, 1, 64) < (u64{1} << 30) && relief_memory(16, 2, 64) > (u64{2} << 30) &&
                relief_memory(16, 2, 64) < (u64{4} << 30) && relief_memory(16, 2, 64) > relief_memory(8, 2, 64));

    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_ground_relief_distance";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const texture::Image image = image_of(8, 8, [](u32 x, u32 y) { return static_cast<u8>((x + y) % 2 == 0 ? 40 : 220); });
    const std::string png = encode_png_rgba(image.width, image.height, image.rgba);
    std::ofstream(dir / "rocks.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    Terrain t;
    t.set_samples(8);
    for (i32 z = -3; z <= 3; ++z) {
        for (i32 x = -3; x <= 3; ++x) t.set({x, z}, Terrain::Heights(64, 1.0f));
    }
    world::TerrainLayer rocks;
    rocks.relief_map = (dir / "rocks.png").generic_string();
    rocks.relief = 0.2f;
    t.material.layers = {rocks};
    TerrainMeshes ground(nullptr);
    ground.finish(t);
    GroundRelief relief(nullptr, ground);
    relief.detail = 12;
    const auto tile = [](u32 d) { return u64{8} * d * 8 * d * 2; }; // triangles of a tile at a detail
    // In the middle of its tile (32 m from the eight about it): that one whole, the others half.
    relief.finish(t, {32.0, 2.0, 32.0});
    GroundReliefStats s = relief.stats();
    GIANT_CHECK(s.tiles == 9 && s.built == 9 && s.finest == 12 && s.triangles == tile(12) + 8 * tile(6));
    // By its east edge: the tile east of it is built again, whole (drawn as it was meanwhile).
    relief.finish(t, {60.0, 2.0, 32.0});
    s = relief.stats();
    GIANT_CHECK(s.tiles == 9 && s.built == 10 && s.triangles == 2 * tile(12) + 7 * tile(6));
    // Back in the middle: nothing is built for less.
    relief.finish(t, {32.0, 2.0, 32.0});
    GIANT_CHECK(relief.stats().built == 10 && relief.stats().triangles == 2 * tile(12) + 7 * tile(6));
    // The setting lowered: what is finer than it goes, built again at it.
    relief.detail = 6;
    relief.finish(t, {32.0, 2.0, 32.0});
    s = relief.stats();
    GIANT_CHECK(s.tiles == 9 && s.built == 12 && s.finest == 6 && s.triangles == 9 * tile(6));
}

GIANT_TEST("ground relief: an image lies in the ground's patches (turned, moved), as the renderer colours it; not without far tiling") {
    ReliefInput in = flat_input(8, 4);
    ReliefInput::Layer rocks;
    rocks.layer.relief = 1.0f;
    rocks.layer.tiling = 4.0f;
    // Brighter along u, so a turned or moved image reads another height.
    const auto image = shared(image_of(64, 64, [](u32 x, u32) { return static_cast<u8>(x * 4); }));
    rocks.image = image;
    in.layers.push_back(rocks);
    const double grid = in.heights.spacing / in.detail;
    usize lying[world::k_terrain_patch_ways] = {};
    for (double x = 0.3; x < 60.0; x += 0.7) {
        const double z = 20.0;
        const world::TerrainPatch patch = world::terrain_patch(x, z, 4.0f, world::k_terrain_patch_edge_default);
        u32 way = world::k_terrain_patch_ways;
        for (u32 w = 0; w < world::k_terrain_patch_ways; ++w) way = patch.weight(w) == 1.0f ? w : way;
        if (way == world::k_terrain_patch_ways) continue; // (on an edge)
        ++lying[way];
        double u = 0.0, v = 0.0;
        world::terrain_patch_uv(way, x, z, 4.0, u, v);
        GIANT_CHECK(std::abs(relief_at(in, x, z, 0.0f, 0.0f) - (image->at(u, v, grid / 4.0) - 0.5f)) < 1e-6f);
    }
    usize kinds = 0;
    for (const usize l : lying) kinds += l > 0 ? 1 : 0;
    GIANT_CHECK(kinds >= 8 && (lying[4] + lying[5] + lying[6] + lying[7]) > 0 && (lying[8] + lying[9] + lying[10] + lying[11]) > 0);
    // On a patch's edge the ways share the place by the patch's weights, and where the mesh is fine enough
    // to show it (an edge four vertices wide and more: world::terrain_patch_sharp) by their heights too:
    // the higher wins, as the colour is shared out. Far from the origin and under zero too.
    struct Seen {
        usize mixed = 0;   // places on an edge
        usize crossed = 0; // two rules' edges at once: four ways mixed
        usize lifted = 0;  // places where the higher way's win shows in the mesh
        double gained = 0.0; // over all places: how far the edges stand over a plain mix of their ways
        float sharp = 0.0f;
    };
    const auto edges = [&](float tiling, std::initializer_list<world::CellCoord> cells, double step) {
        Seen seen;
        in.layers[0].layer.tiling = tiling;
        seen.sharp = world::terrain_patch_sharp(world::k_terrain_patch_edge_default * tiling / static_cast<float>(grid));
        for (const world::CellCoord cell : cells) {
            in.cell = cell;
            for (double x = 0.05; x < 60.0; x += step) {
                const double wx = cell.x * world::k_cell_size + x;
                const double wz = cell.z * world::k_cell_size + 20.0;
                const world::TerrainPatch patch = world::terrain_patch(wx, wz, tiling, world::k_terrain_patch_edge_default);
                // (The ways that have any of the place, each with its share and the height it reads.)
                std::array<float, 4> share{}, read{}, stands{};
                usize ways = 0;
                float plain = 0.0f;
                for (u32 way = 0; way < world::k_terrain_patch_ways; ++way) {
                    const float w = patch.weight(way);
                    if (w <= 0.0f) continue;
                    double u = 0.0, v = 0.0;
                    world::terrain_patch_uv(way, wx, wz, static_cast<double>(tiling), u, v);
                    GIANT_CHECK(ways < 4);
                    if (ways >= 4) break;
                    share[ways] = w;
                    read[ways] = image->at(u, v, grid / static_cast<double>(tiling));
                    stands[ways] = image->stands(read[ways]);
                    plain += w * read[ways];
                    ++ways;
                }
                if (ways > 1 && seen.sharp > 0.0f) share = world::terrain_patch_shares(share, stands, seen.sharp);
                float expected = 0.0f;
                for (usize k = 0; k < ways; ++k) expected += share[k] * read[k];
                seen.gained += static_cast<double>(expected - plain);
                if (expected > plain + 0.02f) ++seen.lifted;
                if (patch.turn > 0.0f && patch.turn < 1.0f) ++seen.mixed;
                u32 between = 0;
                for (const float v : {patch.turn, patch.shift, patch.shift2, patch.half}) between += v > 0.0f && v < 1.0f ? 1u : 0u;
                if (between == 2) ++seen.crossed;
                GIANT_CHECK(std::abs(relief_at(in, x, 20.0, 0.0f, 0.0f) - (expected - 0.5f)) < 1e-5f);
            }
        }
        return seen;
    };
    {
        // The usual mesh (vertices 2 m apart here, an edge 12 cm wide): the plain mix, no teeth.
        const Seen seen = edges(4.0f, {world::CellCoord{0, 0}, world::CellCoord{-70, 1000}}, 0.011);
        GIANT_CHECK(seen.sharp == 0.0f && seen.mixed > 0 && seen.crossed > 0 && seen.lifted == 0 && seen.gained == 0.0);
    }
    {
        // Images 300 m a repeat: an edge 9 m wide over vertices 2 m apart is shared by height in part,
        // and stands higher than a plain mix of its ways.
        const Seen seen = edges(300.0f,
                                {world::CellCoord{0, 0}, world::CellCoord{3, 1}, world::CellCoord{7, -2}, world::CellCoord{11, 5},
                                 world::CellCoord{16, 9}, world::CellCoord{22, -8}, world::CellCoord{29, 3}, world::CellCoord{-70, 1000},
                                 world::CellCoord{37, 14}, world::CellCoord{45, -20}, world::CellCoord{54, 30}, world::CellCoord{64, 41}},
                                0.25);
        std::printf("    edges of 300 m images: sharp %.2f, %zu places on an edge, %zu lifted, gained %.3f\n",
                    static_cast<double>(seen.sharp), seen.mixed, seen.lifted, seen.gained);
        GIANT_CHECK(seen.sharp > 0.0f && seen.sharp < 1.0f && seen.lifted > 0 && seen.gained > 0.0);
    }
    in.layers[0].layer.tiling = 4.0f;
    in.cell = {0, 0};
    // Tiles are made again when a layer's far tiling goes on or off (its image lies otherwise), not when it only changes.
    std::vector<world::TerrainLayer> layers = {in.layers[0].layer};
    const u64 on = relief_layers_key(layers);
    layers[0].far_tiling = 6.0f;
    GIANT_CHECK(relief_layers_key(layers) == on);
    layers[0].far_tiling = 1.0f;
    GIANT_CHECK(relief_layers_key(layers) != on);
    layers[0].far_tiling = 5.0f;
    layers[0].patches = false;
    GIANT_CHECK(relief_layers_key(layers) != on);
    // Far tiling off (a pattern that may not be turned): the image lies one way everywhere.
    in.layers[0].layer.far_tiling = 1.0f;
    for (double x = 0.3; x < 60.0; x += 0.7) {
        GIANT_CHECK(std::abs(relief_at(in, x, 20.0, 0.0f, 0.0f) - (image->at(x / 4.0, 5.0, grid / 4.0) - 0.5f)) < 1e-6f);
    }
}
