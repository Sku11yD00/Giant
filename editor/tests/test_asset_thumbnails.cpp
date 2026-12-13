// The asset browser's tile pictures (asset_thumbnails.h).
#include "../src/asset_thumbnails.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>

using namespace giant;
using namespace giant::editor;

namespace {

std::filesystem::path test_folder() {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("giant_thumb_tests_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    return dir;
}

void write(const std::filesystem::path& file, const std::vector<u8>& bytes) {
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// A 1 m cube's 12 triangles, its corners at +-0.5.
geometry::TriangleMesh cube() {
    geometry::TriangleMesh m;
    for (int i = 0; i < 8; ++i) {
        geometry::Vertex v;
        v.position = {(i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f};
        m.vertices.push_back(v);
    }
    m.indices = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
    return m;
}

// An uncompressed 24-bit TGA, `w` by `h`, left half red and right half blue (rows bottom up, BGR).
std::vector<u8> tga(u16 w, u16 h) {
    std::vector<u8> out(18, 0);
    out[2] = 2;
    out[12] = static_cast<u8>(w & 0xff);
    out[13] = static_cast<u8>(w >> 8);
    out[14] = static_cast<u8>(h & 0xff);
    out[15] = static_cast<u8>(h >> 8);
    out[16] = 24;
    for (u16 y = 0; y < h; ++y) {
        for (u16 x = 0; x < w; ++x) {
            const bool left = x < w / 2;
            out.push_back(left ? 0 : 255); // B
            out.push_back(0);              // G
            out.push_back(left ? 255 : 0); // R
        }
    }
    return out;
}

const u8* texel(const Thumbnail& t, u32 x, u32 y) { return &t.rgba[(static_cast<usize>(y) * t.side + x) * 4]; }

} // namespace

GIANT_TEST("thumbnails: a model is drawn filling the middle, lit, on nothing; a picture is shrunk keeping its shape") {
    const Thumbnail t = draw_mesh_thumbnail(cube(), std::vector<Vec3>(12, Vec3{0.2f, 0.6f, 0.9f}), 64);
    GIANT_CHECK(t.side == 64 && t.rgba.size() == 64u * 64u * 4u);
    GIANT_CHECK(texel(t, 32, 32)[3] == 255);                       // the cube in the middle
    GIANT_CHECK(texel(t, 0, 0)[3] == 0 && texel(t, 63, 63)[3] == 0); // nothing in the corners
    GIANT_CHECK(texel(t, 32, 32)[2] > texel(t, 32, 32)[0]);         // its colour: blue over red
    // Lit: the top (seen above the middle) is not the shade of a side.
    u8 top = 0, low = 255;
    for (u32 y = 4; y < 60; ++y) {
        const u8* p = texel(t, 32, y);
        if (p[3] == 255) {
            top = std::max(top, p[2]);
            low = std::min(low, p[2]);
        }
    }
    GIANT_CHECK(top > low + 10);
    GIANT_CHECK(draw_mesh_thumbnail({}, {}, 32).rgba.size() == 32u * 32u * 4u); // nothing: an empty picture

    // 8 by 4, half red, half blue: 16 wide, 8 high in the middle of 16.
    std::vector<u8> rgba;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 8; ++x) {
            const bool left = x < 4;
            rgba.insert(rgba.end(), {static_cast<u8>(left ? 255 : 0), 0, static_cast<u8>(left ? 0 : 255), 255});
        }
    }
    const Thumbnail s = shrink_image(8, 4, rgba, 16);
    GIANT_CHECK(texel(s, 2, 8)[0] == 255 && texel(s, 13, 8)[2] == 255);
    GIANT_CHECK(texel(s, 8, 1)[3] == 0 && texel(s, 8, 14)[3] == 0); // above and below it: nothing
    const Thumbnail down = shrink_image(8, 4, rgba, 2);                // averaged: no texel skipped
    GIANT_CHECK(texel(down, 0, 0)[0] == 255 && texel(down, 1, 0)[2] == 255);

    // The cache file and back; a bad one is refused.
    const std::optional<Thumbnail> back = read_thumbnail_file(thumbnail_file(t));
    GIANT_CHECK(back && back->side == 64 && back->rgba == t.rgba);
    std::vector<u8> bad = thumbnail_file(t);
    bad.pop_back();
    GIANT_CHECK(!read_thumbnail_file(bad));
    AssetEntry a{"assets/oak.glb", 7, 0, 0, 10, 5};
    AssetEntry b = a;
    b.modified = 6;
    GIANT_CHECK(thumbnail_file_name(a) != thumbnail_file_name(b) && thumbnail_file_name(a) == thumbnail_file_name(a));
}

GIANT_TEST("thumbnails: made on the worker for models and images, kept on disk and read back, none for other kinds") {
    const std::filesystem::path dir = test_folder();
    write(dir / "quad.glb", geometry::testing::two_material_quad("normal.png"));
    write(dir / "flag.tga", tga(8, 4));
    write(dir / "broken.glb", {1, 2, 3});
    const std::filesystem::path cache = dir / "cache";
    const AssetEntry quad{"quad.glb", 0, 0, 0, 100, 1};
    const AssetEntry flag{"flag.tga", 0, 0, 1, 66, 1};
    const AssetEntry broken{"broken.glb", 0, 0, 0, 3, 1};
    const AssetEntry sound{"wind.wav", 0, 0, 2, 3, 1};
    {
        Thumbnails thumbs(nullptr, cache);
        GIANT_CHECK(thumbs.has_maker("model") && thumbs.has_maker("texture") && !thumbs.has_maker("sound"));
        GIANT_CHECK(thumbs.get(dir, quad, "model") == 0); // not yet: asked for
        GIANT_CHECK(thumbs.get(dir, flag, "texture") == 0);
        GIANT_CHECK(thumbs.get(dir, broken, "model") == 0);
        GIANT_CHECK(thumbs.get(dir, sound, "sound") == 0); // no maker: never asked
        GIANT_CHECK(!thumbs.add_maker("sound", [](const std::filesystem::path&, std::string&) { return std::optional<Thumbnail>{}; }));
        thumbs.finish();
        GIANT_CHECK(thumbs.made() == 2);
        const Thumbnail* q = thumbs.picture(quad);
        GIANT_CHECK(q != nullptr && q->side == k_thumbnail_side && texel(*q, 64, 64)[3] == 255);
        const Thumbnail* f = thumbs.picture(flag);
        GIANT_CHECK(f != nullptr && texel(*f, 10, 64)[0] > 200 && texel(*f, 118, 64)[2] > 200);
        GIANT_CHECK(thumbs.picture(broken) == nullptr && thumbs.picture(sound) == nullptr);
        GIANT_CHECK(std::filesystem::exists(cache / thumbnail_file_name(quad)));
    }
    {
        // The next session reads them back: none made again.
        Thumbnails thumbs(nullptr, cache);
        (void)thumbs.get(dir, quad, "model");
        (void)thumbs.get(dir, flag, "texture");
        thumbs.finish();
        GIANT_CHECK(thumbs.made() == 0 && thumbs.from_disk() == 2 && thumbs.picture(quad) != nullptr);
    }
    {
        // Many asked for at once: only the newest k_max_wanted are kept waiting; a forgotten one is asked again when seen.
        Thumbnails thumbs(nullptr, {});
        for (usize i = 0; i < Thumbnails::k_max_wanted + 40; ++i) {
            AssetEntry e{"nothing" + std::to_string(i) + ".png", 0, 0, 1, 1, 1};
            (void)thumbs.get(dir, e, "texture");
        }
        thumbs.finish(); // (none can be read: all fail, nothing hangs)
        GIANT_CHECK(thumbs.made() == 0);
    }
    std::filesystem::remove_all(dir);
}
