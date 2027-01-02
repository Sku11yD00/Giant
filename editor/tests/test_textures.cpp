// Material textures: image files cooked in the background, kept in a disk
// cache, uploaded under a budget, and drawn by the materials naming them.
#include "../src/editor_commands.h"
#include "../src/material_maps.h"
#include "../src/mesh_library.h"
#include "../src/scatter_placer.h"
#include "../src/scene_render.h"
#include "../src/texture_library.h"

#include "giant_test.h"

#include "giant/core/png.h"
#include "giant/geometry/mesh.h"
#include "giant/rhi/rhi.h"

#include "gltf_test_files.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::filesystem::path fresh_dir(const char* name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}

// A width x height PNG of one colour.
std::string write_png(const std::filesystem::path& path, u32 width, u32 height, u8 r, u8 g, u8 b) {
    std::vector<u8> rgba(usize{width} * height * 4);
    for (usize i = 0; i < rgba.size(); i += 4) {
        rgba[i] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = 255;
    }
    const std::string png = encode_png_rgba(width, height, rgba);
    std::ofstream(path, std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    return path.generic_string();
}

// Writes a mesh as a GLB (positions, normals, uvs if `uvs`, 32-bit indices).
// `look`: glTF's "materials", "textures" and "images" keys (with their trailing comma) for a
// material 0 the mesh is drawn with ("": none).
void write_glb(const std::filesystem::path& path, const geometry::TriangleMesh& mesh, bool uvs,
               const std::string& look = {}) {
    std::vector<u8> bin(mesh.vertices.size() * sizeof(geometry::Vertex) + mesh.indices.size() * 4);
    std::memcpy(bin.data(), mesh.vertices.data(), mesh.vertices.size() * sizeof(geometry::Vertex));
    std::memcpy(bin.data() + mesh.vertices.size() * sizeof(geometry::Vertex), mesh.indices.data(),
                mesh.indices.size() * 4);
    const usize vbytes = mesh.vertices.size() * sizeof(geometry::Vertex);
    std::string json = R"({"asset":{"version":"2.0"},"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)" + look +
                       R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1)" +
                       std::string(uvs ? R"(,"TEXCOORD_0":3)" : "") + R"(},"indices":2)" +
                       std::string(look.empty() ? "" : R"(,"material":0)") + R"(}]}],)"
                       R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) + "}]," +
                       R"("bufferViews":[{"buffer":0,"byteLength":)" + std::to_string(vbytes) +
                       R"(,"byteStride":)" + std::to_string(sizeof(geometry::Vertex)) +
                       R"(},{"buffer":0,"byteOffset":)" + std::to_string(vbytes) +
                       R"(,"byteLength":)" + std::to_string(mesh.indices.size() * 4) + "}]," +
                       R"("accessors":[{"bufferView":0,"componentType":5126,"count":)" +
                       std::to_string(mesh.vertices.size()) +
                       R"(,"type":"VEC3","min":[-1,-1,-1],"max":[1,1,1]},{"bufferView":0,"byteOffset":12,"componentType":5126,"count":)" +
                       std::to_string(mesh.vertices.size()) +
                       R"(,"type":"VEC3"},{"bufferView":1,"componentType":5125,"count":)" +
                       std::to_string(mesh.indices.size()) + R"(,"type":"SCALAR"})" +
                       (uvs ? R"(,{"bufferView":0,"byteOffset":24,"componentType":5126,"count":)" +
                                  std::to_string(mesh.vertices.size()) + R"(,"type":"VEC2"})"
                            : std::string()) +
                       "]}";
    while (json.size() % 4 != 0) json += ' ';
    while (bin.size() % 4 != 0) bin.push_back(0);
    std::vector<u8> out;
    const auto u32le = [&out](u32 v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
    };
    u32le(0x46546C67);
    u32le(2);
    u32le(static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
    u32le(static_cast<u32>(json.size()));
    u32le(0x4E4F534A);
    out.insert(out.end(), json.begin(), json.end());
    u32le(static_cast<u32>(bin.size()));
    u32le(0x004E4942);
    out.insert(out.end(), bin.begin(), bin.end());
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
}

usize files_in(const std::filesystem::path& dir) {
    usize n = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) n += entry.is_regular_file() ? 1u : 0u;
    return n;
}

} // namespace

GIANT_TEST("textures: cooked in the background, cached on disk, read back from the cache") {
    const std::filesystem::path dir = fresh_dir("giant_texture_library");
    const std::filesystem::path cache = dir / "cache";
    const std::string albedo = write_png(dir / "albedo.png", 64, 32, 200, 100, 50);
    const TextureLibrary::Key key{albedo, TextureLibrary::Slot::base_color, false, {}};
    {
        TextureLibrary textures(nullptr, cache);
        GIANT_CHECK(textures.request({"", TextureLibrary::Slot::normal, false, {}}) == TextureLibrary::k_no_ref);
        const TextureLibrary::Ref ref = textures.request(key);
        GIANT_CHECK(ref != TextureLibrary::k_no_ref);
        GIANT_CHECK(textures.request(key) == ref); // one texture per key
        GIANT_CHECK(textures.pending() == 1);
        const u64 version = textures.version();
        textures.finish();
        GIANT_CHECK(textures.pending() == 0 && textures.version() != version);
        const TextureLibrary::Entry* e = textures.entry(ref);
        GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready);
        GIANT_CHECK(e->width == 64 && e->height == 32 && e->mips == 7 && e->bytes > 0 && !e->from_cache);
        GIANT_CHECK(textures.id(ref) == render::k_no_texture); // no renderer
        GIANT_CHECK(files_in(cache) == 1);
        GIANT_CHECK(std::filesystem::exists(textures.cache_file(key)));
        // The same file as a normal map is another texture.
        const TextureLibrary::Ref normal = textures.request({albedo, TextureLibrary::Slot::normal, false, {}});
        GIANT_CHECK(normal != ref);
        textures.finish();
        GIANT_CHECK(textures.entry(normal)->status == TextureLibrary::Status::ready);
        GIANT_CHECK(files_in(cache) == 2);
    }
    {
        // A later session reads it back.
        TextureLibrary textures(nullptr, cache);
        const TextureLibrary::Ref ref = textures.request(key);
        textures.finish();
        const TextureLibrary::Entry* e = textures.entry(ref);
        GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready && e->from_cache);
        GIANT_CHECK(e->width == 64 && e->height == 32);
        // An edited file cooks again (its size changed, so its cache name).
        write_png(dir / "albedo.png", 128, 32, 10, 20, 30);
        textures.reload();
        GIANT_CHECK(textures.pending() == 1);
        textures.finish();
        GIANT_CHECK(e->status == TextureLibrary::Status::ready && !e->from_cache && e->width == 128);
        GIANT_CHECK(files_in(cache) == 2); // the edited file's older version went
        GIANT_CHECK(std::filesystem::exists(textures.cache_file(key)));
    }
}

GIANT_TEST("textures: an opacity map finer than its colour keeps its detail (the colour drawn up to it)") {
    texture::Image colour;
    colour.width = 2;
    colour.height = 2;
    colour.rgba.assign(2 * 2 * 4, 0);
    for (usize i = 0; i < colour.rgba.size(); i += 4) {
        colour.rgba[i] = 90;
        colour.rgba[i + 1] = 60;
        colour.rgba[i + 2] = 40;
        colour.rgba[i + 3] = 255;
    }
    // One-texel strands every other column, 8 x 8: averaged into 2 x 2 they were a grey half.
    texture::Image strands;
    strands.width = 8;
    strands.height = 8;
    strands.rgba.assign(8 * 8 * 4, 0);
    for (u32 y = 0; y < 8; ++y) {
        for (u32 x = 0; x < 8; x += 2) strands.rgba[(y * 8 + x) * 4] = 255;
    }
    TextureLibrary::take_opacity(colour, strands);
    GIANT_CHECK(colour.width == 8 && colour.height == 8 && colour.rgba.size() == 8 * 8 * 4);
    if (colour.rgba.size() != 8 * 8 * 4) return;
    for (u32 x = 0; x < 8; ++x) {
        const u8* t = &colour.rgba[(3 * 8 + x) * 4];
        GIANT_CHECK(t[3] == (x % 2 == 0 ? 255 : 0)); // each strand cut as drawn
        GIANT_CHECK(t[0] == 90 && t[1] == 60 && t[2] == 40);
    }
    // A coarser opacity map leaves the colour's size alone.
    texture::Image coarse;
    coarse.width = 2;
    coarse.height = 2;
    coarse.rgba.assign(2 * 2 * 4, 255);
    texture::Image fine = strands;
    TextureLibrary::take_opacity(fine, coarse);
    GIANT_CHECK(fine.width == 8 && fine.height == 8);
    // Not square, and no finer than twice what the cook keeps.
    texture::Image tall;
    tall.width = 4;
    tall.height = 2;
    tall.rgba.assign(4 * 2 * 4, 200);
    texture::Image mask;
    mask.width = 2;
    mask.height = 64;
    mask.rgba.assign(2 * 64 * 4, 255);
    TextureLibrary::take_opacity(tall, mask, 16);
    GIANT_CHECK(tall.width == 4 && tall.height == 32);
    GIANT_CHECK(tall.rgba.size() == 4 * 32 * 4 && tall.rgba[3] == 200); // (its own alpha carried, times the mask's 1)
}

GIANT_TEST("textures: a ground layer's roughness and occlusion images cook into one texture of their own") {
    const std::filesystem::path dir = fresh_dir("giant_texture_ground");
    const std::filesystem::path cache = dir / "cache";
    world::MaterialMaps maps;
    maps.roughness = write_png(dir / "dirt_Roughness.png", 32, 32, 180, 180, 180);
    maps.occlusion = write_png(dir / "dirt_AO.png", 16, 16, 90, 90, 90); // (another size: resampled)
    TextureLibrary textures(nullptr, cache);
    bool packed = false;
    const std::array<TextureLibrary::Ref, 4> ground = textures.request_ground(maps, packed);
    GIANT_CHECK(packed && ground[2] != TextureLibrary::k_no_ref && ground[3] == TextureLibrary::k_no_ref &&
                ground[0] == TextureLibrary::k_no_ref && ground[1] == TextureLibrary::k_no_ref);
    // An entity's texture from the same roughness image is another (metal beside it, not occlusion).
    const TextureLibrary::MaterialRefs entity = textures.request(maps);
    GIANT_CHECK(entity[2] != TextureLibrary::k_no_ref && entity[2] != ground[2]);
    // Asked again, and by another spelling of the occlusion image: the same one.
    world::MaterialMaps again = maps;
    again.occlusion = (dir / "." / "dirt_AO.png").generic_string();
    bool packed_again = false;
    GIANT_CHECK(textures.request_ground(again, packed_again)[2] == ground[2] && packed_again);
    // Without occlusion the ground shares the entity's.
    world::MaterialMaps plain = maps;
    plain.occlusion.clear();
    bool packed_plain = true;
    GIANT_CHECK(textures.request_ground(plain, packed_plain)[2] == entity[2] && !packed_plain);
    // Occlusion alone: a texture of its own, packed.
    world::MaterialMaps alone;
    alone.occlusion = maps.occlusion;
    bool packed_alone = false;
    const TextureLibrary::Ref only = textures.request_ground(alone, packed_alone)[2];
    GIANT_CHECK(packed_alone && only != TextureLibrary::k_no_ref && only != ground[2]);
    textures.finish();
    const TextureLibrary::Entry* e = textures.entry(ground[2]);
    GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready && e->width == 32 && e->warning.empty());
    GIANT_CHECK(textures.entry(only)->status == TextureLibrary::Status::ready);
    // The occlusion image edited: the ground's texture is another version (cooks again), the entity's is not.
    const std::filesystem::path before = textures.cache_file(e->key);
    const std::filesystem::path entity_before = textures.cache_file(textures.entry(entity[2])->key);
    write_png(dir / "dirt_AO.png", 64, 16, 10, 10, 10);
    GIANT_CHECK(!before.empty() && textures.cache_file(e->key) != before);
    GIANT_CHECK(textures.cache_file(textures.entry(entity[2])->key) == entity_before);
    // The occlusion image gone: cooked as open ground, with a warning saying so.
    std::filesystem::remove(dir / "dirt_AO.png");
    textures.reload();
    textures.finish();
    GIANT_CHECK(e->status == TextureLibrary::Status::ready && e->warning.find("occlusion map") != std::string::npos);
}

GIANT_TEST("textures: a ground layer's height image is a one-channel texture of its own, asked for by its path") {
    const std::filesystem::path dir = fresh_dir("giant_texture_height");
    const std::string path = write_png(dir / "dirt_Displacement.png", 32, 32, 140, 140, 140);
    TextureLibrary textures(nullptr, dir / "cache");
    GIANT_CHECK(textures.request_height("") == TextureLibrary::k_no_ref);
    const TextureLibrary::Ref height = textures.request_height(path);
    GIANT_CHECK(height != TextureLibrary::k_no_ref);
    // Asked again, and by another spelling: the same one. Not the ground's other textures of that image.
    GIANT_CHECK(textures.request_height(path) == height && textures.request_height((dir / "." / "dirt_Displacement.png").generic_string()) == height);
    world::MaterialMaps maps;
    maps.base_color = path;
    bool packed = false;
    GIANT_CHECK(textures.request_ground(maps, packed)[0] != height && textures.request_ground(maps, packed)[3] == TextureLibrary::k_no_ref);
    textures.finish();
    const TextureLibrary::Entry* e = textures.entry(height);
    GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready && e->width == 32 && e->warning.empty() &&
                e->key.slot == TextureLibrary::Slot::occlusion);
}

GIANT_TEST("textures: a trunk's end grain is an image the library makes: rings round a darker heart") {
    texture::Image image;
    GIANT_CHECK(!TextureLibrary::built_in_image("@image/nothing", image) && !TextureLibrary::built_in_image("end_grain.png", image));
    GIANT_CHECK(TextureLibrary::built_in_image(TextureLibrary::k_end_grain, image));
    GIANT_CHECK(image.width == 512 && image.height == 512 && image.rgba.size() == 512u * 512u * 4u);
    const auto grey = [&](float u, float v) {
        const u32 x = std::min<u32>(static_cast<u32>(u * 512.0f), 511), y = std::min<u32>(static_cast<u32>(v * 512.0f), 511);
        const u8* t = &image.rgba[(static_cast<usize>(y) * 512 + x) * 4];
        GIANT_CHECK(t[3] == 255); // all there (a tint of the cut's plain brown: greys about 1)
        return (static_cast<float>(t[0]) + static_cast<float>(t[1]) + static_cast<float>(t[2])) / 3.0f;
    };
    // Along four radii: many rings (dark lines crossed, each darker than the wood about it), and
    // the heart darker than the sapwood.
    const float edge = 0.5f / 1.1f;
    for (const auto& [dx, dy] : {std::pair{1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{-0.7071f, 0.7071f}, std::pair{-0.6f, -0.8f}}) {
        std::vector<float> along(400);
        for (u32 k = 0; k < 400; ++k) {
            const float r = (0.08f + 0.9f * (static_cast<float>(k) + 0.5f) / 400.0f) * edge;
            along[k] = grey(0.5f + dx * r, 0.5f + dy * r);
        }
        u32 lines = 0;
        bool dark = false;
        double heart = 0.0, sap = 0.0;
        for (u32 k = 0; k < 400; ++k) {
            float about = 0.0f;
            u32 n = 0;
            for (u32 o = k >= 8 ? k - 8 : 0; o < std::min<u32>(k + 9, 400); ++o, ++n) about += along[o];
            const bool now = along[k] < 0.95f * about / static_cast<float>(n);
            if (now && !dark) ++lines;
            dark = now;
            if (k < 100) heart += along[k] / 100.0;
            if (k >= 250) sap += along[k] / 150.0;
        }
        GIANT_CHECK(lines >= 8 && lines <= 30);
        GIANT_CHECK(heart < 0.97 * sap);
        // The cambium's line at the rim, darker than the wood inside it.
        GIANT_CHECK(static_cast<double>(grey(0.5f + dx * 0.995f * edge, 0.5f + dy * 0.995f * edge)) < 0.75 * sap);
    }
    // It cooks like any image a material names, by its name as it is (no file is looked for).
    const std::filesystem::path dir = fresh_dir("giant_texture_end_grain");
    for (int round = 0; round < 2; ++round) {
        TextureLibrary textures(nullptr, dir / "cache");
        const TextureLibrary::Key key{std::string(TextureLibrary::k_end_grain), TextureLibrary::Slot::base_color, false, {}};
        const TextureLibrary::Ref ref = textures.request(key);
        GIANT_CHECK(ref != TextureLibrary::k_no_ref && textures.request(key) == ref);
        textures.finish();
        const TextureLibrary::Entry* e = textures.entry(ref);
        GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready);
        GIANT_CHECK(e != nullptr && e->from_cache == (round == 1)); // (made once, then read back)
    }
}

GIANT_TEST("textures: a missing or bad file fails with why; a texture that was good keeps drawing") {
    const std::filesystem::path dir = fresh_dir("giant_texture_failures");
    TextureLibrary textures(nullptr, {}); // no cache: always cooked
    const TextureLibrary::Ref missing =
        textures.request({(dir / "nope.png").generic_string(), TextureLibrary::Slot::base_color, false, {}});
    std::ofstream(dir / "junk.png", std::ios::binary) << "not a png";
    const TextureLibrary::Ref junk =
        textures.request({(dir / "junk.png").generic_string(), TextureLibrary::Slot::occlusion, false, {}});
    // Roughness with a normal map that cannot be read: cooked without it.
    const std::string orm = write_png(dir / "orm.png", 16, 16, 255, 128, 0);
    const TextureLibrary::Ref rough = textures.request(
        {orm, TextureLibrary::Slot::roughness_metal, false, (dir / "gone.png").generic_string()});
    textures.finish();
    GIANT_CHECK(textures.entry(missing)->status == TextureLibrary::Status::failed);
    GIANT_CHECK(textures.entry(missing)->error.find("nope.png") != std::string::npos);
    GIANT_CHECK(textures.entry(junk)->status == TextureLibrary::Status::failed && !textures.entry(junk)->error.empty());
    GIANT_CHECK(textures.entry(rough)->status == TextureLibrary::Status::ready);
    GIANT_CHECK(textures.entry(rough)->warning.find("gone.png") != std::string::npos);
    // A good file broken and reloaded: still ready (its last good version), with the error.
    std::ofstream(dir / "orm.png", std::ios::binary | std::ios::trunc) << "broken";
    textures.reload();
    textures.finish();
    GIANT_CHECK(textures.entry(rough)->status == TextureLibrary::Status::ready);
    GIANT_CHECK(!textures.entry(rough)->error.empty());
    // A fixed file is tried again on reload.
    write_png(dir / "nope.png", 8, 8, 1, 2, 3);
    textures.reload();
    textures.finish();
    GIANT_CHECK(textures.entry(missing)->status == TextureLibrary::Status::ready);
    GIANT_CHECK(textures.entry(missing)->error.empty());
}

GIANT_TEST("textures: uploads keep to the budget, at least one a frame") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_budget");
    TextureLibrary textures(renderer.get(), {});
    std::vector<TextureLibrary::Ref> refs;
    for (int i = 0; i < 5; ++i) {
        const std::string path =
            write_png(dir / ("t" + std::to_string(i) + ".png"), 64, 64, static_cast<u8>(i * 50), 0, 0);
        refs.push_back(textures.request({path, TextureLibrary::Slot::base_color, false, {}}));
    }
    // Two cook at once (one a worker), the rest wait.
    GIANT_CHECK(textures.pending() == 5);
    textures.wait_cooked();
    GIANT_CHECK(textures.pending() == 5); // all cooked, none uploaded
    const auto uploaded = [&] {
        usize n = 0;
        for (const auto ref : refs) n += textures.id(ref) != render::k_no_texture ? 1u : 0u;
        return n;
    };
    GIANT_CHECK(uploaded() == 0);
    textures.upload_bytes_per_update = 1; // less than one: still one a call
    textures.update();
    GIANT_CHECK(uploaded() == 1);
    u64 one = 0; // all are the same size: the one uploaded (whichever finished first)
    for (const auto ref : refs) one = std::max(one, textures.entry(ref)->bytes);
    GIANT_CHECK(one > 0);
    textures.upload_bytes_per_update = 2 * one; // exactly two
    textures.update();
    GIANT_CHECK(uploaded() == 3);
    textures.update();
    GIANT_CHECK(uploaded() == 5 && textures.pending() == 0);
    for (const auto ref : refs) {
        const rhi::TextureDesc* d = renderer->texture(textures.id(ref));
        GIANT_CHECK(d != nullptr && d->width == 64 && d->format == rhi::Format::bc7_srgb);
    }
    // A reload replaces each texture: a new id, the old one gone.
    const render::TextureId before = textures.id(refs[0]);
    textures.reload();
    textures.finish();
    GIANT_CHECK(textures.id(refs[0]) != render::k_no_texture && textures.id(refs[0]) != before);
    GIANT_CHECK(renderer->texture(before) == nullptr);
    // A reload superseded by another while cooking: only the newer answer uploads.
    textures.reload();
    textures.reload();
    textures.finish();
    GIANT_CHECK(textures.pending() == 0 && uploaded() == 5);
}

GIANT_TEST("textures: unused ones leave the GPU after a while and come back when used") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_unload");
    TextureLibrary textures(renderer.get(), dir / "cache");
    textures.unload_after_updates = 3;
    const std::string path = write_png(dir / "a.png", 16, 16, 9, 9, 9);
    const TextureLibrary::Ref a = textures.request({path, TextureLibrary::Slot::base_color, false, {}});
    textures.finish();
    const render::TextureId first = textures.id(a);
    GIANT_CHECK(first != render::k_no_texture);
    textures.set_used(std::vector<TextureLibrary::Ref>{a});
    for (int i = 0; i < 5; ++i) textures.update();
    GIANT_CHECK(textures.id(a) == first); // used: kept
    textures.set_used({});
    textures.update();
    textures.update();
    GIANT_CHECK(textures.id(a) == first); // not yet
    textures.update();
    GIANT_CHECK(textures.id(a) == render::k_no_texture && textures.entry(a)->status == TextureLibrary::Status::unloaded);
    GIANT_CHECK(renderer->texture(first) == nullptr);
    // Used again: loads from the cache.
    textures.set_used(std::vector<TextureLibrary::Ref>{a});
    GIANT_CHECK(textures.entry(a)->status == TextureLibrary::Status::cooking);
    textures.finish();
    GIANT_CHECK(textures.id(a) != render::k_no_texture && textures.entry(a)->from_cache);
    // Kept (a cut-out's): it stays though unused, but for textures over their budget.
    textures.keep(a);
    const render::TextureId stays = textures.id(a);
    textures.set_used({});
    for (int i = 0; i < 8; ++i) textures.update();
    GIANT_CHECK(textures.id(a) == stays);
    textures.reload(); // (read again with the rest: it is not on its way out)
    textures.finish();
    GIANT_CHECK(textures.id(a) != render::k_no_texture && textures.id(a) != stays);
    const u64 budget = std::exchange(textures.gpu_budget_bytes, 1);
    for (int i = 0; i < 4; ++i) textures.update();
    GIANT_CHECK(textures.id(a) == render::k_no_texture);
    textures.gpu_budget_bytes = budget;
    // Another spelling of the path finds the same texture.
    const std::string spelled = (dir / "." / "a.png").string();
    GIANT_CHECK(textures.request({spelled, TextureLibrary::Slot::base_color, false, {}}) == a);
}

GIANT_TEST("textures: many left unused go a few a call, not all in one frame") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_unload_spread");
    TextureLibrary textures(renderer.get(), dir / "cache");
    textures.unload_after_updates = 2;
    textures.unloads_per_update = 16;
    std::vector<TextureLibrary::Ref> refs;
    for (int i = 0; i < 40; ++i) {
        const std::string path = write_png(dir / ("t" + std::to_string(i) + ".png"), 8, 8, static_cast<u8>(i), 0, 0);
        refs.push_back(textures.request({path, TextureLibrary::Slot::base_color, false, {}}));
    }
    textures.finish();
    textures.set_used({});
    const auto on_gpu = [&] {
        usize n = 0;
        for (const auto ref : refs) n += textures.id(ref) != render::k_no_texture ? 1u : 0u;
        return n;
    };
    GIANT_CHECK(on_gpu() == 40);
    textures.update();
    GIANT_CHECK(on_gpu() == 40); // not yet
    textures.update();
    GIANT_CHECK(on_gpu() == 24); // (leaving a town let 1,125 go in one 18 ms frame)
    textures.update();
    GIANT_CHECK(on_gpu() == 8);
    textures.update();
    GIANT_CHECK(on_gpu() == 0);
}

GIANT_TEST("textures: a map whose sides do not halve evenly is cooked to a size that streams from its tail") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_odd_stream");
    // (508 as 4092: 254, 127 are no multiples of 4, so it could only go up whole.)
    const std::string path = write_png(dir / "odd.png", 508, 508, 40, 80, 120);
    for (const bool again : {false, true}) { // cooked, then read back from the cache
        TextureLibrary textures(renderer.get(), dir / "cache");
        textures.tail_size = 64;
        const TextureLibrary::Ref a = textures.request({path, TextureLibrary::Slot::base_color, false, {}});
        textures.wait_cooked();
        textures.update();
        const TextureLibrary::Entry* e = textures.entry(a);
        GIANT_CHECK(e->status == TextureLibrary::Status::ready && e->from_cache == again);
        GIANT_CHECK(e->width == 512 && e->height == 512 && e->tail_mip == 3 && e->first_mip == 3);
        GIANT_CHECK(e->bytes < e->full_bytes / 32);
    }
    // A cache file of the old size (cooked whole at 508) is cooked again, not put up whole.
    {
        TextureLibrary textures(renderer.get(), dir / "cache");
        textures.tail_size = 64;
        const TextureLibrary::Key key{path, TextureLibrary::Slot::base_color, false, {}};
        texture::Image image;
        image.width = image.height = 508;
        image.rgba.assign(usize{508} * 508 * 4, 200);
        texture::Cooked old;
        std::string error;
        GIANT_CHECK(texture::cook(image, {}, old, error) && old.desc.width == 508);
        const std::vector<u8> file = texture::write_file(old);
        std::ofstream(textures.cache_file(key), std::ios::binary | std::ios::trunc)
            .write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        const TextureLibrary::Ref a = textures.request(key);
        textures.wait_cooked();
        textures.update();
        GIANT_CHECK(!textures.entry(a)->from_cache && textures.entry(a)->width == 512 && textures.entry(a)->tail_mip == 3);
    }
}

GIANT_TEST("textures: more wanted than the budget holds, every texture gets an even share") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc t;
    t.width = 16;
    t.height = 16;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle image = device->create_texture(t);
    const auto draw = [&] {
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        render::FrameInput frame;
        renderer->render(*cmd, image, frame);
        device->end_frame();
    };
    const std::filesystem::path dir = fresh_dir("giant_texture_even_share");
    TextureLibrary textures(renderer.get(), dir / "cache");
    textures.tail_size = 32; // 256 -> 128 -> 64 -> 32: level 3
    u32 wanted = render::TextureResidency::k_not_seen;
    textures.wanted_override = [&wanted](TextureLibrary::Ref) { return wanted; };
    std::vector<TextureLibrary::Ref> refs;
    for (int i = 0; i < 8; ++i) {
        const std::string path = write_png(dir / ("t" + std::to_string(i) + ".png"), 256, 256, static_cast<u8>(30 * i), 9, 9);
        refs.push_back(textures.request({path, TextureLibrary::Slot::base_color, false, {}}));
    }
    textures.set_used(refs);
    textures.wait_cooked();
    // Until nothing moves: no cook, read or level change under way, and every texture's
    // levels as they were a while ago (the feedback's and trims' waits pass in updates).
    const auto settle = [&] {
        std::vector<u32> last;
        int still = 0;
        const auto start = std::chrono::steady_clock::now();
        while (still < 300 && std::chrono::steady_clock::now() - start < std::chrono::seconds(60)) {
            textures.update();
            draw();
            std::vector<u32> now;
            for (const auto ref : refs) now.push_back(textures.entry(ref)->first_mip);
            const bool moving = textures.pending() > 0 || renderer->last_stats().textures_changing > 0 || now != last;
            still = moving ? 0 : still + 1;
            last = std::move(now);
            if (moving) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        GIANT_CHECK(still >= 300);
    };
    settle();
    const TextureLibrary::Entry* first = textures.entry(refs[0]);
    GIANT_CHECK(first->status == TextureLibrary::Status::ready && first->tail_mip == 3);
    const rhi::TextureDesc whole = first->desc;
    const auto bytes_from = [&](u32 mip) { return rhi::texture_bytes(render::texture_from_mip(whole, mip)); };
    // Room for all eight at 128 (level 1) and three of them at 256: not all at 256.
    textures.gpu_budget_bytes = 8 * bytes_from(1) + 3 * (bytes_from(0) - bytes_from(1));
    wanted = 0;
    settle();
    u64 held = 0;
    usize sharp = 0;
    for (const auto ref : refs) {
        const TextureLibrary::Entry* e = textures.entry(ref);
        GIANT_CHECK(e->first_mip <= 1); // (before: the first reads took it all, some stayed at their tails)
        sharp += e->first_mip == 0 ? 1u : 0u;
        held += e->bytes;
    }
    GIANT_CHECK(sharp == 3);
    GIANT_CHECK(held <= textures.gpu_budget_bytes);
    // Steady: nothing more moves.
    u64 streamed = 0;
    for (int i = 0; i < 60; ++i) {
        textures.update();
        draw();
        streamed += renderer->last_stats().texture_stream_bytes;
    }
    GIANT_CHECK(streamed == 0);
    // Half the budget: still even, each at 64 or 128.
    textures.gpu_budget_bytes /= 2;
    settle();
    held = 0;
    for (const auto ref : refs) {
        const TextureLibrary::Entry* e = textures.entry(ref);
        GIANT_CHECK(e->first_mip >= 1 && e->first_mip <= 2);
        held += e->bytes;
    }
    GIANT_CHECK(held <= textures.gpu_budget_bytes);
}

GIANT_TEST("textures: the budget follows the card's own memory") {
    constexpr u64 gib = u64{1} << 30;
    GIANT_CHECK(TextureLibrary::budget_for(0) == gib);          // not known: as before
    GIANT_CHECK(TextureLibrary::budget_for(2 * gib) == 384ull << 20);
    GIANT_CHECK(TextureLibrary::budget_for(6 * gib) == 768ull << 20);
    GIANT_CHECK(TextureLibrary::budget_for(8 * gib) == gib);
    GIANT_CHECK(TextureLibrary::budget_for(12 * gib) == gib + gib / 2); // an RTX 3060
    GIANT_CHECK(TextureLibrary::budget_for(16 * gib) == 2 * gib);
    GIANT_CHECK(TextureLibrary::budget_for(32 * gib) == 3 * gib);
}

GIANT_TEST("textures: a ground layer's height image streams in to the size it is read at, and is read only from then on") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc t;
    t.width = 16;
    t.height = 16;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle image = device->create_texture(t);
    const std::filesystem::path dir = fresh_dir("giant_texture_height_stream");
    const std::string colour = write_png(dir / "dirt_Color.png", 64, 64, 120, 100, 80);
    const std::string heights = write_png(dir / "dirt_Displacement.png", 2048, 2048, 140, 140, 140);
    MeshLibrary meshes(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    textures.tail_size = 256; // (as the editor's: 2048 -> 1024 -> 512 -> 256, level 3)
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    world::TerrainLayer layer;
    layer.maps.base_color = colour;
    layer.relief_map = heights;
    layer.relief = 0.1f;
    scene.terrain.material.layers.push_back(layer);
    // As the editor's frame: the scene's layers for the renderer, the textures' turn, a frame drawn.
    bool read_early = false;
    u32 first_mip = 99;
    const auto turn = [&] {
        scene_frame(scene, *renderer, meshes, frame);
        textures.update();
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return false;
        render::FrameInput input;
        input.terrain_layers = frame.terrain_layers;
        renderer->render(*cmd, image, input);
        device->end_frame();
        if (frame.terrain_layers.size() != 1) return false;
        const render::TerrainLayer& l = frame.terrain_layers[0];
        const auto r = l.height_texture != render::k_no_texture ? renderer->texture_residency(l.height_texture) : std::nullopt;
        if (r) first_mip = r->first_mip;
        // (Read before it is 1024 a side, level 1 of this image: the edges would change hands again.)
        if (l.height_read && (!r || r->first_mip > 1)) read_early = true;
        return l.height_read;
    };
    const auto start = std::chrono::steady_clock::now();
    bool read = false;
    bool tail_seen = false;
    while (!read && std::chrono::steady_clock::now() - start < std::chrono::seconds(30)) {
        read = turn();
        tail_seen = tail_seen || first_mip == 3;
        if (!read) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // It went up small first, was wanted without being read, came in to 1024 a side (not to the
    // whole 2048), and only then was read. (Left unwanted until read, it stayed small for good.)
    GIANT_CHECK(read && !read_early && tail_seen);
    GIANT_CHECK(first_mip == 1);
    for (int i = 0; i < 20; ++i) GIANT_CHECK(turn());
    GIANT_CHECK(first_mip == 1 && !read_early);
    device->destroy(image);
}

GIANT_TEST("textures: the small levels go up first, sharper ones stream in where wanted and leave again") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    rhi::TextureDesc t;
    t.width = 16;
    t.height = 16;
    t.format = rhi::Format::rgba8_srgb;
    t.usage = rhi::TextureUsage::render_target;
    const rhi::TextureHandle image = device->create_texture(t);
    const auto draw = [&] { // (queued level changes reach the GPU in a frame)
        rhi::CommandList* cmd = device->begin_frame(nullptr);
        GIANT_CHECK(cmd != nullptr);
        if (cmd == nullptr) return;
        render::FrameInput frame;
        renderer->render(*cmd, image, frame);
        device->end_frame();
    };
    const std::filesystem::path dir = fresh_dir("giant_texture_stream");
    const std::string path = write_png(dir / "big.png", 512, 512, 90, 120, 30);
    constexpr u32 not_seen = render::TextureResidency::k_not_seen;

    for (const bool cached : {true, false}) { // levels read from the .gtex, or kept in memory
        TextureLibrary textures(renderer.get(), cached ? dir / "cache" : std::filesystem::path{});
        textures.tail_size = 64; // 512 -> 256 -> 128 -> 64: level 3
        textures.trim_after_updates = 3;
        u32 wanted = not_seen;
        textures.wanted_override = [&wanted](TextureLibrary::Ref) { return wanted; };
        const TextureLibrary::Ref a = textures.request({path, TextureLibrary::Slot::base_color, false, {}});
        textures.set_used(std::vector<TextureLibrary::Ref>{a});
        const auto e = [&] { return textures.entry(a); };
        const auto until = [&](auto done) {
            const auto start = std::chrono::steady_clock::now();
            while (!done() && std::chrono::steady_clock::now() - start < std::chrono::seconds(60)) {
                textures.update();
                draw();
                if (!done()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return done();
        };
        const auto at = [&](u32 mip) {
            const auto r = renderer->texture_residency(textures.id(a));
            return r && r->first_mip == mip && r->target_mip == mip && e()->first_mip == mip && !e()->reading;
        };
        textures.wait_cooked();
        textures.update();
        draw();
        // Only its tail went up.
        GIANT_CHECK(e()->status == TextureLibrary::Status::ready && e()->tail_mip == 3 && e()->mips == 10);
        const render::TextureId id = textures.id(a);
        GIANT_CHECK(id != render::k_no_texture);
        GIANT_CHECK(until([&] { return at(3); }));
        const rhi::TextureDesc* whole = renderer->texture(id);
        GIANT_CHECK(whole != nullptr && whole->width == 512 && whole->mips == 10);
        if (whole == nullptr) return;
        const rhi::TextureDesc full = *whole;
        const auto bytes_from = [&](u32 mip) { return rhi::texture_bytes(render::texture_from_mip(full, mip)); };
        GIANT_CHECK(e()->full_bytes == rhi::texture_bytes(full));
        GIANT_CHECK(e()->bytes == bytes_from(3) && e()->bytes < e()->full_bytes);
        // Not drawn: it stays at its tail.
        for (int i = 0; i < 5; ++i) {
            textures.update();
            draw();
        }
        GIANT_CHECK(at(3) && e()->wanted_mip == not_seen);
        // Drawn close up: finer levels stream in, the same texture id throughout.
        wanted = 0;
        GIANT_CHECK(until([&] { return at(0); }));
        GIANT_CHECK(textures.id(a) == id && e()->bytes == e()->full_bytes && e()->wanted_mip == 0);
        // Wanted less: kept a while, then trimmed to what is wanted.
        wanted = 2;
        textures.update();
        draw();
        GIANT_CHECK(at(0)); // not yet
        GIANT_CHECK(until([&] { return at(2); }));
        GIANT_CHECK(e()->bytes == bytes_from(2));
        // Not drawn at all: back to its tail, never coarser.
        wanted = 9;
        GIANT_CHECK(until([&] { return at(3); }));
        // A budget: finer levels only as far as they fit.
        textures.gpu_budget_bytes = bytes_from(1);
        wanted = 0;
        GIANT_CHECK(until([&] { return at(1); }));
        for (int i = 0; i < 10; ++i) {
            textures.update();
            draw();
        }
        GIANT_CHECK(at(1) && textures.id(a) == id);
        // The budget lowered under what it holds: trimmed at once, wanted or not.
        textures.trim_after_updates = 1000000;
        textures.gpu_budget_bytes = bytes_from(2);
        GIANT_CHECK(until([&] { return at(2); }));
        textures.gpu_budget_bytes = u64{1} << 30;
        textures.trim_after_updates = 3;
        // finish() puts it up whole at once, wanted or not (a screenshot
        // that must be sharp), and it stays so a while.
        wanted = not_seen;
        GIANT_CHECK(until([&] { return at(3); }));
        textures.finish();
        GIANT_CHECK(at(0) && textures.pending() == 0 && e()->bytes == e()->full_bytes);
        const render::TextureId sharp = textures.id(a);
        GIANT_CHECK(sharp != id && renderer->texture(id) == nullptr);
        textures.update();
        draw();
        GIANT_CHECK(at(0));
        // A reload's new version is as sharp as the one it replaces.
        wanted = 0;
        textures.reload();
        textures.wait_cooked();
        textures.update();
        draw();
        GIANT_CHECK(textures.id(a) != sharp && at(0));
        const render::TextureId reloaded = textures.id(a);
        if (cached) {
            // Its cooked file gone: the finer read fails, it is cooked again
            // and draws what it has meanwhile.
            wanted = 9;
            GIANT_CHECK(until([&] { return at(3); }));
            std::error_code ec;
            std::filesystem::remove_all(dir / "cache", ec);
            wanted = 0;
            GIANT_CHECK(until([&] { return textures.id(a) != reloaded; }));
            GIANT_CHECK(e()->status == TextureLibrary::Status::ready && !e()->from_cache);
            GIANT_CHECK(renderer->texture(reloaded) == nullptr);
            GIANT_CHECK(until([&] { return at(0); }));
        }
    }
}

GIANT_TEST("textures: closing with cooks queued returns without cooking them") {
    const std::filesystem::path dir = fresh_dir("giant_texture_close");
    const std::string path = write_png(dir / "big.png", 512, 512, 1, 2, 3);
    {
        TextureLibrary textures(nullptr, {}, 1);
        for (int i = 0; i < 64; ++i) {
            textures.request({path, i % 2 == 0 ? TextureLibrary::Slot::base_color : TextureLibrary::Slot::normal,
                              (i / 2) % 2 == 1, std::to_string(i)}); // distinct keys
        }
        GIANT_CHECK(textures.pending() == 64);
    } // at most the one cooking finishes
    GIANT_CHECK(true);
}

GIANT_TEST("textures: a mesh's material draws its maps once they are ready; a file without uvs never does") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_scene");
    const std::string glb = (dir / "ball.glb").generic_string();
    write_glb(glb, geometry::make_sphere(16, 8), true);
    const std::string bare = (dir / "bare.glb").generic_string();
    write_glb(bare, geometry::make_sphere(16, 8), false);
    const std::string albedo = write_png(dir / "albedo.png", 32, 32, 200, 100, 50);
    const std::string normal = write_png(dir / "normal.png", 32, 32, 128, 128, 255);
    const std::string orm = write_png(dir / "orm.png", 32, 32, 255, 200, 0);
    MeshLibrary meshes(renderer.get());
    GIANT_CHECK(meshes.load(glb).mesh != nullptr && meshes.find(glb)->has_uvs);
    GIANT_CHECK(meshes.load(bare).mesh != nullptr && !meshes.find(bare)->has_uvs);
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    world::Entity ball;
    ball.shape = world::Shape::mesh;
    ball.mesh = glb;
    ball.material.maps.base_color = albedo;
    ball.material.maps.normal = normal;
    ball.material.maps.roughness_metal = orm;
    ball.material.maps.normal_green_down = true;
    scene.add(ball);
    world::Entity plain = ball; // the same look on a file without uvs: no textures
    plain.mesh = bare;
    plain.transform.position = {3.0, 0.0, 0.0};
    scene.add(plain);
    // A kit placed twice whose piece is a cube (built-in shapes have uvs)
    // with the ball's base colour alone.
    world::Kit kit;
    kit.name = "crate";
    world::KitPiece piece;
    piece.shape = world::Shape::cube;
    piece.material.maps.base_color = albedo;
    kit.pieces.push_back(piece);
    scene.kits.push_back(kit);
    for (double x : {10.0, 12.0}) {
        world::Entity placed;
        placed.shape = world::Shape::kit;
        placed.kit = "crate";
        placed.transform.position = {x, 0.0, 0.0};
        scene.add(placed);
    }
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 3); // the ball's, the bare file's, the crate's
    GIANT_CHECK(textures.entries().size() == 3);
    for (const render::Material& m : frame.materials) {
        GIANT_CHECK(m.base_color_texture == render::k_no_texture); // cooking still
    }
    // Requested with the normal map's settings.
    bool rough_found = false;
    for (const TextureLibrary::Entry& e : textures.entries()) {
        if (e.key.slot == TextureLibrary::Slot::roughness_metal) {
            rough_found = e.key.normal == normal && e.key.green_down;
        }
        if (e.key.slot == TextureLibrary::Slot::normal) GIANT_CHECK(e.key.green_down);
    }
    GIANT_CHECK(rough_found);
    textures.finish();
    scene_frame(scene, *renderer, meshes, frame); // nothing in the scene changed
    GIANT_CHECK(frame.cells_rebuilt == 0);
    usize textured = 0;
    for (const render::Material& m : frame.materials) {
        if (m.base_color_texture != render::k_no_texture) {
            ++textured;
            GIANT_CHECK((m.normal_texture != render::k_no_texture) == (m.roughness_metal_texture != render::k_no_texture));
            GIANT_CHECK(m.occlusion_texture == render::k_no_texture);
            GIANT_CHECK(renderer->texture(m.base_color_texture) != nullptr);
        }
    }
    GIANT_CHECK(textured == 2); // the ball's material and the crate's
    // The voxel world's colour: the texture's average (sRGB 200, 100, 50
    // in linear light), solid; untextured ones white.
    for (const render::Material& m : frame.materials) {
        GIANT_CHECK(m.coverage == 1.0f);
        if (m.base_color_texture == render::k_no_texture) {
            GIANT_CHECK(m.base_color_average.x == 1.0f && m.base_color_average.y == 1.0f);
        } else {
            GIANT_CHECK(std::abs(m.base_color_average.x - 0.578f) < 0.03f);
            GIANT_CHECK(std::abs(m.base_color_average.y - 0.127f) < 0.02f);
            GIANT_CHECK(std::abs(m.base_color_average.z - 0.032f) < 0.02f);
        }
    }
    usize crate = 0;
    for (const render::Material& m : frame.materials) {
        crate += m.base_color_texture != render::k_no_texture && m.normal_texture == render::k_no_texture ? 1u : 0u;
    }
    GIANT_CHECK(crate == 1);
    // Another mesh entity with the same maps shares the material.
    world::Entity twin = ball;
    twin.transform.position = {0.0, 0.0, 3.0};
    scene.add(twin);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 3);
}

GIANT_TEST("textures: a file's glow map and the colour of the light through it are kept, saved and drawn") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_glow");
    const std::string glow_png = write_png(dir / "glow.png", 32, 32, 255, 200, 0);
    const std::string through_png = write_png(dir / "through.png", 32, 32, 220, 230, 60);
    const std::string albedo = write_png(dir / "albedo.png", 32, 32, 60, 120, 30);
    // A leaf as the Unreal exporter writes one (tools/unreal/export_meshes.py: half of Unreal's
    // subsurface colour in KHR_materials_diffuse_transmission), glowing too (a firefly's).
    const std::string look =
        R"("materials":[{"name":"leaf","pbrMetallicRoughness":{"baseColorTexture":{"index":0}},)"
        R"("emissiveFactor":[1,1,1],"emissiveTexture":{"index":1},"doubleSided":true,)"
        R"("extras":{"giant_leaves":true,"giant_through":0.35},)"
        R"("extensions":{"KHR_materials_diffuse_transmission":{"diffuseTransmissionFactor":0.5,)"
        R"("diffuseTransmissionColorFactor":[1,0.8,0.4],"diffuseTransmissionColorTexture":{"index":2}}}}],)"
        R"("textures":[{"source":0},{"source":1},{"source":2}],)"
        R"("images":[{"uri":"albedo.png"},{"uri":"glow.png"},{"uri":"through.png"}],)";
    const std::string glb = (dir / "leaf.glb").generic_string();
    write_glb(glb, geometry::make_sphere(16, 8), true, look);
    MeshLibrary meshes(renderer.get());
    GIANT_CHECK(meshes.load(glb).mesh != nullptr);
    const MeshLibrary::Mesh* file = meshes.find(glb);
    GIANT_CHECK(file != nullptr && file->material);
    if (file == nullptr || !file->material) return;
    const world::Material& m = *file->material;
    // The glow's factor stays with its map (it was dropped when the map was not drawn).
    GIANT_CHECK(m.emissive.x == 1.0f && m.maps.emissive == glow_png);
    GIANT_CHECK(m.through_color && std::abs(m.through_color->x - 1.0f) < 1e-6f &&
                std::abs(m.through_color->y - 0.8f) < 1e-6f && std::abs(m.through_color->z - 0.4f) < 1e-6f);
    // (Its colour says how much comes through: the exporter's plain amount beside it does not dim it.)
    GIANT_CHECK(m.maps.through == through_png && m.translucency == 1.0f && m.canopy > 0.0f);
    // Saved and read back with the scene.
    world::Scene scene;
    world::Entity leaf;
    leaf.shape = world::Shape::mesh;
    leaf.mesh = glb;
    leaf.material = m;
    const world::EntityId id = scene.add(leaf);
    world::Scene back;
    GIANT_CHECK(!world::load_scene(world::save_scene(scene), back));
    const world::Entity* saved = back.find(id);
    GIANT_CHECK(saved != nullptr && saved->material == m);
    // Drawn: the glow and light-through maps go to the renderer with the colour.
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    // The same look, its through colour taken off: its through map is not asked for (read only
    // with a colour), and it is another material (tinted by its base colour).
    world::Entity untinted = leaf;
    untinted.material.through_color.reset();
    untinted.transform.position = {3.0, 0.0, 0.0};
    scene.add(untinted);
    // And with another glow map: another material too.
    world::Entity other = leaf;
    other.material.maps.emissive = albedo;
    other.transform.position = {6.0, 0.0, 0.0};
    scene.add(other);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 3);
    // (Cooking still: each knows it has a glow map, so it gives off no light until it comes.)
    for (const render::Material& r : frame.materials) {
        GIANT_CHECK(r.emissive_mapped && r.emissive_texture == render::k_no_texture);
    }
    textures.finish();
    scene_frame(scene, *renderer, meshes, frame);
    usize tinted = 0;
    for (const render::Material& r : frame.materials) {
        GIANT_CHECK(r.base_color_texture != render::k_no_texture && r.emissive_texture != render::k_no_texture &&
                    r.emissive_mapped);
        if (r.through_tinted) {
            ++tinted;
            GIANT_CHECK(r.through_texture != render::k_no_texture && std::abs(r.through_color.y - 0.8f) < 1e-6f);
        } else {
            GIANT_CHECK(r.through_texture == render::k_no_texture);
        }
    }
    GIANT_CHECK(tinted == 2);
    // A part with its own light-through colour lets its light through where the entity says
    // none (a tree's leaves after its bark); where the entity says how much, the entity's.
    MeshLibrary::Part part;
    part.material = m;
    part.material->canopy = 0.0f; // (not said to be leaves, which keep their own anyway: the colour alone does it)
    world::Material surface;
    world::Material bark;
    GIANT_CHECK(part.surface_on(bark, surface) && surface.translucency == 1.0f);
    bark.translucency = 0.25f;
    GIANT_CHECK(part.surface_on(bark, surface) && surface.translucency == 0.25f);
    part.material->through_color.reset();
    bark.translucency = 0.0f;
    GIANT_CHECK(part.surface_on(bark, surface) && surface.translucency == 0.0f);
    usize through_entries = 0;
    for (const TextureLibrary::Entry& e : textures.entries()) {
        through_entries += e.key.path == through_png ? 1u : 0u;
        if (e.key.path == glow_png || e.key.path == through_png) GIANT_CHECK(e.key.slot == TextureLibrary::Slot::base_color);
    }
    GIANT_CHECK(through_entries == 1);
}

GIANT_TEST("textures: hair cards' Character Creator maps are asked for (the flow map linear slopes weighted by the "
           "opacity map; root and ID maps one linear channel) and go to the renderer with the look") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_hair_maps_scene");
    const std::string flow = write_png(dir / "flow.png", 16, 16, 128, 0, 128);
    const std::string root = write_png(dir / "root.png", 16, 16, 100, 100, 100);
    const std::string id = write_png(dir / "id.png", 16, 16, 30, 30, 30);
    MeshLibrary meshes(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    const std::string opacity = write_png(dir / "opacity.png", 16, 16, 255, 255, 255);
    world::Entity hair;
    hair.shape = world::Shape::plane;
    hair.material.maps.opacity = opacity; // (no colour map: not drawn, but what weighs the flow)
    world::HairCardLook look;
    look.flow_map = flow;
    look.flow_green_down = true;
    look.root_map = root;
    look.id_map = id;
    look.recolor = 1.0f;
    look.dyes[1].strength = 0.5f;
    hair.material.hair_cards = look;
    scene.add(hair);
    world::Entity plain = hair; // the same numbers without the maps: a look of its own
    plain.material.hair_cards->flow_map.clear();
    plain.material.hair_cards->root_map.clear();
    plain.material.hair_cards->id_map.clear();
    plain.transform.position = {2.0, 0.0, 0.0};
    scene.add(plain);
    world::Entity dyed = hair; // another dye: a look of its own too
    dyed.material.hair_cards->dyes[1].strength = 0.25f;
    dyed.transform.position = {4.0, 0.0, 0.0};
    scene.add(dyed);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.hair_card_looks.size() == 3);
    // Asked for once each, by its kind (the flow map with what says where its strands are).
    GIANT_CHECK(textures.entries().size() == 3);
    for (const TextureLibrary::Entry& e : textures.entries()) {
        if (e.key.path == flow) {
            GIANT_CHECK(e.key.slot == TextureLibrary::Slot::flow && e.key.green_down && e.key.second == opacity && e.key.grey == 1);
        } else {
            GIANT_CHECK(e.key.slot == TextureLibrary::Slot::occlusion && (e.key.path == root || e.key.path == id));
        }
    }
    GIANT_CHECK(!frame.hair_card_looks.empty() && frame.hair_card_looks[0].flow_map == render::k_no_texture); // cooking
    textures.finish();
    scene_frame(scene, *renderer, meshes, frame);
    usize mapped = 0;
    for (const render::HairCardLook& l : frame.hair_card_looks) {
        GIANT_CHECK(l.recolor == 1.0f);
        if (l.flow_map == render::k_no_texture) {
            GIANT_CHECK(l.root_map == render::k_no_texture && l.id_map == render::k_no_texture);
            continue;
        }
        ++mapped;
        GIANT_CHECK(renderer->texture(l.flow_map) != nullptr && renderer->texture(l.root_map) != nullptr &&
                    renderer->texture(l.id_map) != nullptr && l.root_map != l.id_map);
        GIANT_CHECK(l.dyes[1].strength == 0.5f || l.dyes[1].strength == 0.25f);
    }
    GIANT_CHECK(mapped == 2);
    {
        // Where it shines: a map of its own, one more texture and a look of its own by it.
        const std::string shine = write_png(dir / "shine.png", 16, 16, 40, 40, 40);
        world::Entity masked = hair;
        masked.material.hair_cards->shine_mask = shine;
        masked.transform.position = {6.0, 0.0, 0.0};
        scene.add(masked);
        world::Entity only = plain; // (and with no other map)
        only.material.hair_cards->shine_mask = shine;
        only.transform.position = {8.0, 0.0, 0.0};
        scene.add(only);
        scene_frame(scene, *renderer, meshes, frame);
        textures.finish();
        scene_frame(scene, *renderer, meshes, frame);
        GIANT_CHECK(frame.hair_card_looks.size() == 5 && textures.entries().size() == 4);
        usize shining = 0;
        render::TextureId mask = render::k_no_texture;
        for (const render::HairCardLook& l : frame.hair_card_looks) {
            if (l.shine_mask == render::k_no_texture) continue;
            ++shining;
            GIANT_CHECK(renderer->texture(l.shine_mask) != nullptr && (mask == render::k_no_texture || mask == l.shine_mask));
            mask = l.shine_mask;
        }
        GIANT_CHECK(shining == 2);
        const std::array<TextureLibrary::Ref, 4> refs = textures.request(*masked.material.hair_cards, masked.material.maps);
        GIANT_CHECK(refs[3] != TextureLibrary::k_no_ref && textures.entry(refs[3])->key.path == shine &&
                    textures.entry(refs[3])->key.slot == TextureLibrary::Slot::occlusion &&
                    textures.request(look, hair.material.maps)[3] == TextureLibrary::k_no_ref);
        // Set, read back, refused for a file that is not there, saved.
        std::optional<world::HairCardLook> set;
        GIANT_CHECK(apply_hair_cards(Json{{"shine_mask", shine}}, set).empty() && set && set->shine_mask == shine &&
                    hair_cards_json(*set)["shine_mask"] == shine);
        GIANT_CHECK(!apply_hair_cards(Json{{"shine_mask", (dir / "none.png").generic_string()}}, set).empty());
        GIANT_CHECK(apply_hair_cards(Json{{"shine_mask", ""}}, set).empty() && set->shine_mask.empty());
        world::Scene saved;
        const world::EntityId kept = saved.add(masked);
        world::Scene loaded;
        GIANT_CHECK(!world::load_scene(world::save_scene(saved), loaded) && loaded.find(kept) != nullptr &&
                    loaded.find(kept)->material.hair_cards == masked.material.hair_cards);
    }
    // A colour map that is its own opacity image: its alpha says where the strands are; with no
    // opacity image, the colour map's alpha too; with neither, nothing (all of it).
    world::MaterialMaps maps;
    maps.base_color = opacity;
    maps.opacity = opacity;
    const auto flow_key = [&](const world::MaterialMaps& m) { return textures.entry(textures.request(look, m)[0])->key; };
    GIANT_CHECK(flow_key(maps).second == opacity && flow_key(maps).grey == 2);
    maps.opacity.clear();
    GIANT_CHECK(flow_key(maps).second == opacity && flow_key(maps).grey == 2);
    GIANT_CHECK(flow_key(world::MaterialMaps{}).second.empty() && flow_key(world::MaterialMaps{}).grey == 0);
}

GIANT_TEST("textures: skin looks go to the renderer, one per skin material; their detail maps cooked as normal maps") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_skin_scene");
    const std::string pores = write_png(dir / "pores.png", 32, 32, 128, 140, 255);
    MeshLibrary meshes(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    world::Entity face;
    face.shape = world::Shape::sphere;
    world::SkinLook look;
    look.scatter = 0.02f;
    look.transmission = 0.4f;
    look.detail_normal = pores;
    look.detail_tiling = 8.0f;
    look.detail_green_down = true;
    face.material.skin = look;
    scene.add(face);
    world::Entity twin = face; // the same skin: the same material and look
    twin.transform.position = {2.0, 0.0, 0.0};
    scene.add(twin);
    world::Entity arm = face; // another skin
    arm.transform.position = {4.0, 0.0, 0.0};
    arm.material.skin->scatter = 0.03f;
    arm.material.skin->detail_normal.clear();
    scene.add(arm);
    world::Entity rock;
    rock.transform.position = {6.0, 0.0, 0.0};
    scene.add(rock);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 3 && frame.skin_looks.size() == 2);
    usize skins = 0;
    for (const render::Material& m : frame.materials) {
        if (m.skin_look == render::k_no_skin_look) continue;
        ++skins;
        GIANT_CHECK(m.skin_look < frame.skin_looks.size());
    }
    GIANT_CHECK(skins == 2);
    const auto find_look = [&](float scatter) -> const render::SkinLook* {
        for (const render::SkinLook& l : frame.skin_looks) {
            if (l.scatter == scatter) return &l;
        }
        return nullptr;
    };
    const render::SkinLook* face_look = find_look(0.02f);
    GIANT_CHECK(face_look != nullptr && face_look->transmission == 0.4f && face_look->detail_tiling == 8.0f &&
                face_look->strength == 1.0f && face_look->lobe_roughness[1] == 1.3f);
    GIANT_CHECK(face_look != nullptr && face_look->detail_normal == render::k_no_texture); // cooking still
    // Asked for once, as a DirectX-authored normal map.
    GIANT_CHECK(textures.entries().size() == 1);
    if (!textures.entries().empty()) {
        const TextureLibrary::Entry& e = textures.entries()[0];
        GIANT_CHECK(e.key.slot == TextureLibrary::Slot::normal && e.key.green_down && e.key.path == pores);
    }
    textures.finish();
    scene_frame(scene, *renderer, meshes, frame);
    face_look = find_look(0.02f);
    GIANT_CHECK(face_look != nullptr && face_look->detail_normal != render::k_no_texture &&
                renderer->texture(face_look->detail_normal) != nullptr);
    const render::SkinLook* arm_look = find_look(0.03f);
    GIANT_CHECK(arm_look != nullptr && arm_look->detail_normal == render::k_no_texture);
    // The same skin in another colour: its own material, the same look.
    world::Entity tinted = arm;
    tinted.material.base_color = {0.5f, 0.3f, 0.2f};
    tinted.transform.position = {8.0, 0.0, 0.0};
    const world::EntityId tinted_id = scene.add(tinted);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 4 && frame.skin_looks.size() == 2);
    {
        // Shallower detail alone is a look of its own (and carries its strength).
        world::Scene depths;
        depths.add(face);
        world::Entity shallow = face;
        shallow.material.skin->detail_strength = 0.4f;
        shallow.transform.position = {2.0, 0.0, 0.0};
        depths.add(shallow);
        SceneFrame depth_frame;
        depth_frame.textures = &textures;
        scene_frame(depths, *renderer, meshes, depth_frame);
        GIANT_CHECK(depth_frame.materials.size() == 2 && depth_frame.skin_looks.size() == 2);
        usize shallow_looks = 0;
        for (const render::SkinLook& l : depth_frame.skin_looks) shallow_looks += l.detail_strength == 0.4f ? 1 : 0;
        GIANT_CHECK(shallow_looks == 1);
    }
    {
        // So is a glossier or rougher skin (and it carries its gloss).
        world::Scene glosses;
        glosses.add(face);
        world::Entity matte = face;
        matte.material.skin->gloss = 0.85f;
        matte.transform.position = {2.0, 0.0, 0.0};
        glosses.add(matte);
        SceneFrame gloss_frame;
        gloss_frame.textures = &textures;
        scene_frame(glosses, *renderer, meshes, gloss_frame);
        GIANT_CHECK(gloss_frame.materials.size() == 2 && gloss_frame.skin_looks.size() == 2);
        usize matte_looks = 0;
        for (const render::SkinLook& l : gloss_frame.skin_looks) matte_looks += l.gloss == 0.85f ? 1 : 0;
        GIANT_CHECK(matte_looks == 1);
    }
    {
        // Relief: a displacement map (asked for as one channel), its depth and levels make a
        // look of their own; without depth or levels the map is not asked for (each of those
        // alone in a scene first: the library's keys outlive a scene, so a scene that asks
        // for the map would hide one that wrongly asks too).
        const auto map_asked = [&] {
            usize n = 0;
            for (const TextureLibrary::Entry& e : textures.entries()) {
                n += e.key.path == pores && e.key.slot == TextureLibrary::Slot::occlusion ? 1u : 0u;
            }
            return n;
        };
        GIANT_CHECK(map_asked() == 0);
        world::Entity deep = face;
        deep.material.skin->displacement = pores;
        deep.material.skin->displacement_depth = 0.002f;
        deep.material.skin->relief_levels = 3;
        deep.transform.position = {2.0, 0.0, 0.0};
        world::Entity flat = deep;
        flat.material.skin->displacement_depth = 0.0f;
        flat.transform.position = {4.0, 0.0, 0.0};
        world::Entity level = deep;
        level.material.skin->relief_levels = 0;
        level.transform.position = {6.0, 0.0, 0.0};
        for (const world::Entity& unasked : {flat, level}) {
            world::Scene alone;
            alone.add(unasked);
            SceneFrame alone_frame;
            alone_frame.textures = &textures;
            scene_frame(alone, *renderer, meshes, alone_frame);
            textures.finish();
            scene_frame(alone, *renderer, meshes, alone_frame);
            GIANT_CHECK(alone_frame.skin_looks.size() == 1 && alone_frame.skin_looks[0].displacement == render::k_no_texture);
            GIANT_CHECK(map_asked() == 0);
        }
        world::Scene reliefs;
        reliefs.add(face);
        reliefs.add(deep);
        reliefs.add(flat);
        SceneFrame relief_frame;
        relief_frame.textures = &textures;
        scene_frame(reliefs, *renderer, meshes, relief_frame);
        textures.finish();
        scene_frame(reliefs, *renderer, meshes, relief_frame);
        GIANT_CHECK(relief_frame.skin_looks.size() == 3);
        usize displaced = 0;
        for (const render::SkinLook& l : relief_frame.skin_looks) {
            if (l.displacement == render::k_no_texture) continue;
            ++displaced;
            GIANT_CHECK(l.displacement_depth == 0.002f && l.relief_levels == 3 && renderer->texture(l.displacement) != nullptr);
        }
        GIANT_CHECK(displaced == 1);
        GIANT_CHECK(map_asked() == 1);
    }
    {
        // A transmission map makes a look of its own (the face's alike but for it is another),
        // resolved to the renderer's texture; with no transmission it is not asked for.
        world::Entity thin = face;
        thin.material.skin->transmission_map = pores;
        thin.transform.position = {8.0, 0.0, 0.0};
        world::Entity shut = thin;
        shut.material.skin->transmission = 0.0f;
        world::Scene alone;
        alone.add(shut);
        SceneFrame alone_frame;
        alone_frame.textures = &textures;
        scene_frame(alone, *renderer, meshes, alone_frame);
        textures.finish();
        scene_frame(alone, *renderer, meshes, alone_frame);
        GIANT_CHECK(alone_frame.skin_looks.size() == 1 && alone_frame.skin_looks[0].transmission_map == render::k_no_texture);
        world::Scene ears;
        ears.add(face);
        ears.add(thin);
        SceneFrame ears_frame;
        ears_frame.textures = &textures;
        scene_frame(ears, *renderer, meshes, ears_frame);
        textures.finish();
        scene_frame(ears, *renderer, meshes, ears_frame);
        GIANT_CHECK(ears_frame.skin_looks.size() == 2);
        usize mapped = 0;
        for (const render::SkinLook& l : ears_frame.skin_looks) {
            if (l.transmission_map == render::k_no_texture) continue;
            ++mapped;
            GIANT_CHECK(renderer->texture(l.transmission_map) != nullptr);
        }
        GIANT_CHECK(mapped == 1);
    }
    {
        // Its masks (where pores show, where light spreads) are one texture of two channels, a
        // look of its own by it; either alone is that texture with the other white; a face with
        // a transmission map and masks keeps both apart from one with either.
        const std::string albedo_for_masks = write_png(dir / "spread.png", 16, 16, 128, 128, 128);
        world::Entity mk_masked = face;
        mk_masked.material.skin->detail_mask = pores;
        mk_masked.material.skin->spread_mask = albedo_for_masks;
        world::Entity mk_pores_only = face;
        mk_pores_only.material.skin->detail_mask = pores;
        world::Entity mk_spread_only = face;
        mk_spread_only.material.skin->spread_mask = albedo_for_masks;
        world::Entity mk_both = mk_masked;
        mk_both.material.skin->transmission_map = pores;
        const TextureLibrary::Ref mk_two = textures.request_masks(*mk_masked.material.skin);
        const TextureLibrary::Ref mk_first = textures.request_masks(*mk_pores_only.material.skin);
        const TextureLibrary::Ref mk_second = textures.request_masks(*mk_spread_only.material.skin);
        GIANT_CHECK(mk_two != TextureLibrary::k_no_ref && mk_first != mk_two && mk_second != mk_two && mk_first != mk_second &&
                    textures.request_masks(*face.material.skin) == TextureLibrary::k_no_ref &&
                    textures.request_masks(*mk_both.material.skin) == mk_two);
        world::Scene mk_faces;
        for (const world::Entity* e : {&face, &mk_masked, &mk_pores_only, &mk_spread_only, &mk_both}) mk_faces.add(*e);
        SceneFrame masks_frame;
        masks_frame.textures = &textures;
        scene_frame(mk_faces, *renderer, meshes, masks_frame);
        textures.finish();
        scene_frame(mk_faces, *renderer, meshes, masks_frame);
        GIANT_CHECK(masks_frame.skin_looks.size() == 5);
        usize mk_with_masks = 0, mk_with_both = 0;
        for (const render::SkinLook& l : masks_frame.skin_looks) {
            if (l.masks == render::k_no_texture) continue;
            ++mk_with_masks;
            GIANT_CHECK(renderer->texture(l.masks) != nullptr);
            if (l.transmission_map != render::k_no_texture) ++mk_with_both;
        }
        GIANT_CHECK(mk_with_masks == 4 && mk_with_both == 1);
        for (const TextureLibrary::Ref ref : {mk_two, mk_first, mk_second}) {
            const TextureLibrary::Entry* e = textures.entry(ref);
            GIANT_CHECK(e != nullptr && e->status == TextureLibrary::Status::ready && e->warning.empty() &&
                        e->key.slot == TextureLibrary::Slot::roughness_metal);
        }
        // A small flat pore mask beside a painted spread mask: the texture is the larger's size.
        {
            world::SkinLook small = *mk_masked.material.skin;
            small.detail_mask = write_png(dir / "flat_mask.png", 4, 4, 255, 255, 255);
            small.spread_mask = write_png(dir / "wide_spread.png", 64, 32, 90, 90, 90);
            const TextureLibrary::Ref wide = textures.request_masks(small);
            textures.finish();
            GIANT_CHECK(textures.entry(wide)->status == TextureLibrary::Status::ready && textures.entry(wide)->width == 64 &&
                        textures.entry(wide)->height == 32);
        }
        // What is cooked: the pore mask's fourth root in green (so that smaller levels average the
        // mask itself), the spread in blue; with no spread mask mid grey, the strength as it is
        // (white would double it), at the larger image's size.
        {
            texture::Image pore;
            pore.width = 2, pore.height = 1;
            pore.rgba = {0, 9, 9, 255, 255, 9, 9, 255};
            texture::Image packed = pore;
            TextureLibrary::pack_masks(packed, nullptr);
            GIANT_CHECK(packed.width == 2 && packed.rgba[1] == 0 && packed.rgba[5] == 255 && packed.rgba[2] == 128 && packed.rgba[6] == 128);
            texture::Image half = pore;
            half.rgba[0] = 16; // (a sixteenth, about: its fourth root a half)
            TextureLibrary::pack_masks(half, nullptr);
            GIANT_CHECK(std::abs(int{half.rgba[1]} - 128) <= 1);
            texture::Image spread;
            spread.width = 4, spread.height = 2;
            spread.rgba.assign(4 * 2 * 4, 255);
            for (usize i = 0; i < 8; ++i) spread.rgba[i * 4] = static_cast<u8>(i * 30);
            packed = pore;
            TextureLibrary::pack_masks(packed, &spread);
            GIANT_CHECK(packed.width == 4 && packed.height == 2 && packed.rgba[0 * 4 + 1] == 0 && packed.rgba[3 * 4 + 1] == 255);
            for (usize i = 0; i < 8; ++i) GIANT_CHECK(packed.rgba[i * 4 + 2] == i * 30);
            // Larger than the masks are ever drawn: averaged down to k_masks_side a side.
            texture::Image big;
            big.width = 4096, big.height = 2048;
            big.rgba.assign(usize{4096} * 2048 * 4, 255);
            for (usize i = 0; i < usize{4096} * 2048; ++i) big.rgba[i * 4] = (i % 4096) % 4 < 2 ? u8{0} : u8{200}; // (stripes two texels wide)
            packed = pore;
            TextureLibrary::pack_masks(packed, &big);
            GIANT_CHECK(packed.width == TextureLibrary::k_masks_side && packed.height == TextureLibrary::k_masks_side / 2 &&
                        packed.rgba[2] == 100 && packed.rgba[(usize{511} * 1024 + 777) * 4 + 2] == 100);
        }
        // A spread mask that cannot be read is mid grey (the strength as it is), and said: never black.
        world::SkinLook mk_lost = *mk_masked.material.skin;
        mk_lost.spread_mask = (dir / "no_such_mask.png").generic_string();
        const TextureLibrary::Ref mk_lacking = textures.request_masks(mk_lost);
        textures.finish();
        GIANT_CHECK(textures.entry(mk_lacking)->status == TextureLibrary::Status::ready &&
                    textures.entry(mk_lacking)->warning.find("no_such_mask.png") != std::string::npos);
        // Set, read back, mk_saved.
        std::optional<world::SkinLook> mk_set;
        GIANT_CHECK(apply_skin(Json{{"detail_mask", pores}, {"spread_mask", albedo_for_masks}}, mk_set).empty() && mk_set &&
                    mk_set->detail_mask == mk_masked.material.skin->detail_mask && mk_set->spread_mask == mk_masked.material.skin->spread_mask);
        GIANT_CHECK(skin_json(*mk_set)["detail_mask"] == mk_set->detail_mask && skin_json(*mk_set)["spread_mask"] == mk_set->spread_mask);
        GIANT_CHECK(apply_skin(Json{{"detail_mask", ""}}, mk_set).empty() && mk_set->detail_mask.empty() && !mk_set->spread_mask.empty());
        GIANT_CHECK(!apply_skin(Json{{"spread_mask", (dir / "no_such_mask.png").generic_string()}}, mk_set).empty());
        world::Scene mk_saved;
        const world::EntityId mk_id = mk_saved.add(mk_masked);
        world::Scene mk_loaded;
        GIANT_CHECK(!world::load_scene(world::save_scene(mk_saved), mk_loaded) && mk_loaded.find(mk_id) != nullptr &&
                    mk_loaded.find(mk_id)->material.skin == mk_masked.material.skin);
    }
    // Unused, its material is not skin for the renderer (skin's pass would
    // run for it); used again, it is.
    const auto skin_materials = [&] {
        usize n = 0;
        for (const render::Material& m : frame.materials) n += m.skin_look != render::k_no_skin_look ? 1u : 0u;
        return n;
    };
    GIANT_CHECK(skin_materials() == 3);
    scene.remove(tinted_id);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 4 && skin_materials() == 2);
    const world::EntityId tinted_again = scene.add(tinted);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(skin_materials() == 3);
    scene.remove(tinted_again);
    // A full table: later skin draws as plain, until a look is freed (its
    // last user gone) and the table made again.
    std::vector<world::EntityId> crowd;
    for (u32 i = 0; i < render::k_max_skin_looks + 4; ++i) {
        world::Entity e = arm;
        e.material.skin->scatter = 0.001f + 0.0001f * static_cast<float>(i);
        e.transform.position = {10.0 + i, 0.0, 0.0};
        crowd.push_back(scene.add(e));
    }
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.skin_looks.size() == render::k_max_skin_looks);
    const auto plain = [&] {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            n += frame.materials[i].skin_look == render::k_no_skin_look && frame.users[i] > 0 ? 1u : 0u;
        }
        return n;
    };
    GIANT_CHECK(plain() == 7); // the rock's and the six skins past the table's end (two looks were there)
    for (usize i = 0; i < 8; ++i) scene.remove(crowd[i]);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(plain() == 1); // the rock's alone
    // Full again, with a look two materials share: one of them going frees
    // no look, so the table stays as it is (no cell is drawn again for it).
    world::Entity shared = arm;
    shared.material.skin->scatter = 0.001f + 0.0001f * 20.0f; // crowd[20]'s look
    shared.material.base_color = {0.1f, 0.2f, 0.3f};
    const world::EntityId tint = scene.add(shared);
    for (u32 i = 0; i < 4; ++i) {
        world::Entity e = arm;
        e.material.skin->scatter = 0.05f + 0.001f * static_cast<float>(i);
        crowd.push_back(scene.add(e));
    }
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.skin_looks.size() == render::k_max_skin_looks && plain() == 3);
    const usize rows = frame.materials.size();
    scene.remove(tint);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == rows && plain() == 3); // (its row lingers, unused)
    scene.remove(crowd[20]); // the look's last user: one refused skin takes its place
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() < rows && plain() == 2);
}

GIANT_TEST("textures: eyes alike but for their tear line have looks of their own") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    world::Scene scene;
    world::Entity eye;
    eye.shape = world::Shape::sphere;
    eye.material.eye = world::EyeLook{};
    scene.add(eye);
    eye.material.eye->tear_line = 0.5f;
    scene.add(eye);
    eye.material.eye->tear_width = 0.05f;
    scene.add(eye);
    scene.add(eye); // (and one alike)
    scene_frame(scene, *renderer, meshes, frame);
    usize none = 0, line = 0, wide = 0;
    for (const render::EyeLook& l : frame.eye_looks) {
        none += l.tear_line == 0.0f && l.tear_width == 0.02f ? 1u : 0u;
        line += l.tear_line == 0.5f && l.tear_width == 0.02f ? 1u : 0u;
        wide += l.tear_line == 0.5f && l.tear_width == 0.05f ? 1u : 0u;
    }
    GIANT_CHECK(frame.eye_looks.size() == 3 && none == 1 && line == 1 && wide == 1);
}

GIANT_TEST("textures: eye looks go to the renderer, shared by eyes alike; an eye is not skin; a full table draws plain") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    world::Scene scene;
    world::Entity left;
    left.shape = world::Shape::sphere;
    world::EyeLook look;
    look.iris_radius = 0.2f;
    look.iris_color = {0.1f, 0.3f, 0.9f};
    look.painted = true;
    left.material.eye = look;
    left.material.skin = world::SkinLook{}; // (an eye all the same)
    const world::EntityId left_id = scene.add(left);
    world::Entity right = left; // the same eye: the same material and look
    right.transform.position = {0.07, 0.0, 0.0};
    scene.add(right);
    world::Entity bloodshot = left; // the same look on another white: its own material
    bloodshot.transform.position = {2.0, 0.0, 0.0};
    bloodshot.material.base_color = {0.9f, 0.6f, 0.6f};
    const world::EntityId bloodshot_id = scene.add(bloodshot);
    world::Entity brown = left; // another look
    brown.transform.position = {4.0, 0.0, 0.0};
    brown.material.eye->iris_color = {0.3f, 0.2f, 0.1f};
    scene.add(brown);
    world::Entity rock;
    rock.transform.position = {6.0, 0.0, 0.0};
    scene.add(rock);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 4 && frame.eye_looks.size() == 2 && frame.skin_looks.empty());
    const auto eyes = [&] {
        usize n = 0;
        for (const render::Material& m : frame.materials) {
            if (m.eye_look == render::k_no_eye_look) continue;
            ++n;
            GIANT_CHECK(m.eye_look < frame.eye_looks.size() && m.skin_look == render::k_no_skin_look);
        }
        return n;
    };
    GIANT_CHECK(eyes() == 3);
    bool found = false;
    for (const render::EyeLook& l : frame.eye_looks) {
        if (l.iris_color.z != 0.9f) continue;
        found = true;
        GIANT_CHECK(l.iris_radius == 0.2f && l.painted && l.iris_depth == 0.35f && l.cornea_roughness == 0.06f);
    }
    GIANT_CHECK(found);
    // Unused, a material is not an eye for the renderer; used again, it is.
    scene.remove(bloodshot_id);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 4 && eyes() == 2);
    scene.add(bloodshot);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(eyes() == 3 && frame.eye_looks.size() == 2);
    // A full table: later eyes draw plain until a look is freed.
    std::vector<world::EntityId> crowd;
    for (u32 i = 0; i < render::k_max_eye_looks; ++i) {
        world::Entity e = brown;
        e.material.eye->bulge = 0.001f * static_cast<float>(i + 1);
        e.transform.position = {10.0 + i, 0.0, 0.0};
        crowd.push_back(scene.add(e));
    }
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.eye_looks.size() == render::k_max_eye_looks);
    const auto plain = [&] {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            n += frame.materials[i].eye_look == render::k_no_eye_look && frame.users[i] > 0 ? 1u : 0u;
        }
        return n;
    };
    GIANT_CHECK(plain() == 3); // the rock's and the two eyes past the table's end
    scene.remove(crowd[0]);
    scene.remove(crowd[1]);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(plain() == 1); // the rock's alone
    eyes(); // every look still in the table
    (void)left_id;
    // A kit's piece is an eye too, and a change to its eye alone is drawn.
    scene.remove(crowd[2]);
    scene.remove(crowd[3]);
    world::Kit kit;
    kit.name = "head";
    world::KitPiece ball;
    ball.shape = world::Shape::sphere;
    ball.material.eye = world::EyeLook{};
    ball.material.eye->shade = 0.875f;
    kit.pieces.push_back(ball);
    scene.kits.push_back(kit);
    world::Entity placed;
    placed.shape = world::Shape::kit;
    placed.kit = "head";
    placed.transform.position = {-20.0, 0.0, 0.0};
    scene.add(placed);
    scene_frame(scene, *renderer, meshes, frame);
    const auto shaded = [&](float shade) {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            const u32 at = frame.materials[i].eye_look;
            n += frame.users[i] > 0 && at != render::k_no_eye_look && frame.eye_looks[at].shade == shade ? 1u : 0u;
        }
        return n;
    };
    GIANT_CHECK(shaded(0.875f) == 1 && shaded(0.625f) == 0);
    scene.kits[0].pieces[0].material.eye->shade = 0.625f;
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(shaded(0.875f) == 0 && shaded(0.625f) == 1);
    eyes();
}

GIANT_TEST("textures: hair card looks go to the renderer, shared by hair alike; never with skin or an eye; a full "
           "table draws plain") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes(renderer.get());
    SceneFrame frame;
    world::Scene scene;
    world::Entity hair;
    hair.shape = world::Shape::plane;
    world::HairCardLook look;
    look.shine = 2.0f;
    look.strands = 48.0f;
    look.along_u = true;
    hair.material.hair_cards = look;
    hair.material.two_sided = true;
    const world::EntityId first = scene.add(hair);
    world::Entity red = hair; // another colour, the same look
    red.material.base_color = {0.6f, 0.1f, 0.05f};
    red.transform.position = {2.0, 0.0, 0.0};
    scene.add(red);
    world::Entity straight = hair; // another look
    straight.material.hair_cards->flip = true;
    straight.transform.position = {4.0, 0.0, 0.0};
    scene.add(straight);
    world::Entity face = hair; // skin too (only code can): skin, not hair cards
    face.material.skin = world::SkinLook{};
    face.transform.position = {6.0, 0.0, 0.0};
    scene.add(face);
    world::Entity ball = hair; // and an eye too: an eye
    ball.material.eye = world::EyeLook{};
    ball.transform.position = {8.0, 0.0, 0.0};
    scene.add(ball);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 5 && frame.hair_card_looks.size() == 2);
    GIANT_CHECK(frame.skin_looks.size() == 1 && frame.eye_looks.size() == 1);
    const auto cards = [&] {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            const render::Material& m = frame.materials[i];
            if (m.hair_card_look == render::k_no_hair_card_look) continue;
            ++n;
            GIANT_CHECK(m.hair_card_look < frame.hair_card_looks.size() && m.skin_look == render::k_no_skin_look &&
                        m.eye_look == render::k_no_eye_look && m.two_sided);
        }
        return n;
    };
    GIANT_CHECK(cards() == 3);
    GIANT_CHECK(frame.hair_card_looks[0].shine == 2.0f && frame.hair_card_looks[0].strands == 48.0f &&
                frame.hair_card_looks[0].along_u && !frame.hair_card_looks[0].flip && frame.hair_card_looks[1].flip);
    // Unused, a material is not hair cards for the renderer; used again, it is.
    scene.remove(first);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 5 && cards() == 2);
    scene.add(hair);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(cards() == 3 && frame.hair_card_looks.size() == 2);
    // A full table: later hair draws plain until a look is freed.
    std::vector<world::EntityId> crowd;
    for (u32 i = 0; i < render::k_max_hair_card_looks; ++i) {
        world::Entity e = hair;
        e.material.hair_cards->variation = 0.001f * static_cast<float>(i + 1);
        e.transform.position = {0.0, 0.0, 2.0 * static_cast<double>(i + 1)};
        crowd.push_back(scene.add(e));
    }
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.hair_card_looks.size() == render::k_max_hair_card_looks);
    const auto plain = [&] {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            n += frame.materials[i].hair_card_look == render::k_no_hair_card_look && frame.users[i] > 0 ? 1u : 0u;
        }
        return n;
    };
    GIANT_CHECK(plain() == 4); // the skin's, the eye's and the two past the table's end
    scene.remove(crowd[0]); // its look's last user: one refused takes its place
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(plain() == 3);
    cards(); // every look still in the table
    // A kit's piece is hair cards too, and a change to its look alone is drawn.
    world::Kit kit;
    kit.name = "wig";
    world::KitPiece piece;
    piece.shape = world::Shape::plane;
    piece.material.hair_cards = world::HairCardLook{};
    piece.material.hair_cards->backlight = 0.875f;
    kit.pieces.push_back(piece);
    scene.kits.push_back(kit);
    scene.remove(crowd[1]); // (room for the other refused look, and for its own)
    scene.remove(crowd[2]);
    world::Entity placed;
    placed.shape = world::Shape::kit;
    placed.kit = "wig";
    placed.transform.position = {-20.0, 0.0, 0.0};
    scene.add(placed);
    scene_frame(scene, *renderer, meshes, frame);
    const auto lit = [&](float backlight) {
        usize n = 0;
        for (usize i = 0; i < frame.materials.size(); ++i) {
            const u32 at = frame.materials[i].hair_card_look;
            n += frame.users[i] > 0 && at != render::k_no_hair_card_look && frame.hair_card_looks[at].backlight == backlight
                     ? 1u
                     : 0u;
        }
        return n;
    };
    GIANT_CHECK(lit(0.875f) == 1 && lit(0.625f) == 0);
    scene.kits[0].pieces[0].material.hair_cards->backlight = 0.625f;
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(lit(0.875f) == 0 && lit(0.625f) == 1);
}

GIANT_TEST("textures: set_entity takes maps, refuses missing files, and get_textures reports them") {
    const std::filesystem::path dir = fresh_dir("giant_texture_commands");
    const std::string albedo = write_png(dir / "albedo.png", 16, 16, 255, 0, 0);
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TextureLibrary textures(nullptr, {});
    EditorState state;
    state.meshes = &meshes;
    state.textures = &textures;
    register_scene_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };
    const auto made = run("create_entity", {{"name", "crate"}, {"maps", {{"base_color", albedo}}}});
    GIANT_CHECK(made.ok);
    if (!made.ok) {
        std::fprintf(stderr, "    %s\n", made.error.c_str());
        return;
    }
    const u64 id = made.value["id"].get<u64>();
    GIANT_CHECK(made.value["maps"]["base_color"] == albedo);
    const world::Entity* e = state.scene.find(id);
    GIANT_CHECK(e != nullptr && e->material.maps.base_color == albedo);
    const auto missing = run("set_entity", {{"id", id}, {"maps", {{"normal", (dir / "none.png").generic_string()}}}});
    GIANT_CHECK(!missing.ok && missing.error.find("none.png") != std::string::npos);
    const auto green = run("set_entity", {{"id", id}, {"maps", {{"normal_green_down", true}}}});
    GIANT_CHECK(green.ok && green.value["maps"]["base_color"] == albedo && green.value["maps"]["normal_green_down"] == true);
    // Undo puts the maps back as they were.
    GIANT_CHECK(commands.undo());
    GIANT_CHECK(!state.scene.find(id)->material.maps.normal_green_down);
    const auto cleared = run("set_entity", {{"id", id}, {"maps", {{"base_color", ""}}}});
    GIANT_CHECK(cleared.ok && !cleared.value.contains("maps"));
    // Skin: fields left out keep theirs (the defaults when new), a missing
    // detail map is refused, "on": false takes it off; undoable.
    const auto skinned = run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}, {"lobe_roughness", {0.6, 1.5}}}}});
    GIANT_CHECK(skinned.ok && skinned.value["skin"]["scatter"].get<float>() == 0.02f &&
                skinned.value["skin"]["lobe_roughness"][1].get<float>() == 1.5f &&
                skinned.value["skin"]["transmission"].get<float>() == 1.0f);
    const auto detail = run("set_entity", {{"id", id}, {"skin", {{"detail_normal", albedo}, {"detail_tiling", 8}, {"detail_strength", 0.4}}}});
    GIANT_CHECK(detail.ok && detail.value["skin"]["detail_normal"] == albedo &&
                detail.value["skin"]["scatter"].get<float>() == 0.02f &&
                detail.value["skin"]["detail_strength"].get<float>() == 0.4f);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"detail_strength", 2}}}}).ok);
    // Relief: its height map, depth and levels; read back; checked.
    const auto relief = run("set_entity", {{"id", id}, {"skin", {{"displacement", albedo}, {"displacement_depth", 0.002}, {"relief_levels", 3}}}});
    GIANT_CHECK(relief.ok && relief.value["skin"]["displacement"] == albedo &&
                relief.value["skin"]["displacement_depth"].get<float>() == 0.002f &&
                relief.value["skin"]["relief_levels"].get<u32>() == 3 && relief.value["skin"]["detail_strength"].get<float>() == 0.4f);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"displacement_depth", 0.1}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"relief_levels", 7}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"displacement", (dir / "none.png").generic_string()}}}}).ok);
    const auto unmapped = run("set_entity", {{"id", id}, {"skin", {{"displacement", ""}}}});
    GIANT_CHECK(unmapped.ok && !unmapped.value["skin"].contains("displacement") &&
                state.scene.find(id)->material.skin->relief_levels == 3);
    // Where it is thin (a transmission map): set, read back, a missing file refused, "" takes it off.
    const auto thin = run("set_entity", {{"id", id}, {"skin", {{"transmission_map", albedo}}}});
    GIANT_CHECK(thin.ok && thin.value["skin"]["transmission_map"] == albedo &&
                state.scene.find(id)->material.skin->transmission_map == albedo &&
                thin.value["skin"]["detail_strength"].get<float>() == 0.4f);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"transmission_map", (dir / "none.png").generic_string()}}}}).ok);
    GIANT_CHECK(state.scene.find(id)->material.skin->transmission_map == albedo);
    const auto unthin = run("set_entity", {{"id", id}, {"skin", {{"transmission_map", ""}}}});
    GIANT_CHECK(unthin.ok && !unthin.value["skin"].contains("transmission_map") &&
                state.scene.find(id)->material.skin->transmission_map.empty());
    const auto no_file = run("set_entity", {{"id", id}, {"skin", {{"detail_normal", (dir / "none.png").generic_string()}}}});
    GIANT_CHECK(!no_file.ok && no_file.error.find("none.png") != std::string::npos);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.5}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"skin", {{"lobe_roughness", {1.0}}}}}).ok);
    const auto off = run("set_entity", {{"id", id}, {"skin", {{"on", false}}}});
    GIANT_CHECK(off.ok && !off.value.contains("skin") && !state.scene.find(id)->material.skin);
    GIANT_CHECK(commands.undo());
    GIANT_CHECK(state.scene.find(id)->material.skin && state.scene.find(id)->material.skin->detail_tiling == 8.0f);
    GIANT_CHECK(run("set_entity", {{"id", id}, {"skin", {{"on", false}}}}).ok);
    // An eye: fields left out keep theirs; it takes skin off, and skin it.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}}}}).ok);
    const auto eyed = run("set_entity", {{"id", id}, {"eye", {{"iris_radius", 0.2}, {"iris_color", {0.1, 0.3, 0.9}}}}});
    GIANT_CHECK(eyed.ok && !eyed.value.contains("skin") && eyed.value["eye"]["iris_radius"].get<float>() == 0.2f &&
                eyed.value["eye"]["iris_color"][2].get<float>() == 0.9f &&
                eyed.value["eye"]["iris_depth"].get<float>() == 0.35f && !eyed.value["eye"].contains("painted"));
    const auto painted = run("set_entity", {{"id", id}, {"eye", {{"painted", true}}}});
    GIANT_CHECK(painted.ok && painted.value["eye"]["painted"] == true &&
                painted.value["eye"]["iris_radius"].get<float>() == 0.2f);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"eye", {{"iris_depth", 0.9}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"eye", {{"iris_color", {1.0, 1.0}}}}}).ok);
    const auto back = run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}}}});
    GIANT_CHECK(back.ok && back.value.contains("skin") && !back.value.contains("eye"));
    GIANT_CHECK(commands.undo());
    GIANT_CHECK(state.scene.find(id)->material.eye && state.scene.find(id)->material.eye->painted &&
                !state.scene.find(id)->material.skin);
    const auto eye_off = run("set_entity", {{"id", id}, {"eye", {{"on", false}}}});
    GIANT_CHECK(eye_off.ok && !eye_off.value.contains("eye") && !eye_off.value.contains("skin"));
    // Skin given with the eye taken off is skin; skin taken off leaves an eye be.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"eye", {{"bulge", 0.5}}}}).ok);
    const auto swapped = run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}}}, {"eye", {{"on", false}}}});
    GIANT_CHECK(swapped.ok && swapped.value.contains("skin") && !swapped.value.contains("eye"));
    GIANT_CHECK(run("set_entity", {{"id", id}, {"eye", {{"bulge", 0.5}}}}).ok);
    const auto kept = run("set_entity", {{"id", id}, {"skin", {{"on", false}}}});
    GIANT_CHECK(kept.ok && !kept.value.contains("skin") && kept.value["eye"]["bulge"].get<float>() == 0.5f);
    GIANT_CHECK(run("set_entity", {{"id", id}, {"eye", {{"on", false}}}}).ok);
    // Hair cards: fields left out keep theirs; they take skin and an eye off, and those them.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}}}}).ok);
    const auto carded = run("set_entity", {{"id", id}, {"hair_cards", {{"shine", 2.0}, {"along_u", true}}}});
    GIANT_CHECK(carded.ok && !carded.value.contains("skin") && carded.value["hair_cards"]["shine"].get<float>() == 2.0f &&
                carded.value["hair_cards"]["along_u"] == true && carded.value["hair_cards"]["strands"].get<float>() == 96.0f &&
                !carded.value["hair_cards"].contains("flip"));
    const auto more = run("set_entity", {{"id", id}, {"hair_cards", {{"backlight", 0.75}}}});
    GIANT_CHECK(more.ok && more.value["hair_cards"]["backlight"].get<float>() == 0.75f &&
                more.value["hair_cards"]["shine"].get<float>() == 2.0f);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"hair_cards", {{"shine", 9.0}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"hair_cards", {{"curls", 1.0}}}}).ok);
    const auto to_eye = run("set_entity", {{"id", id}, {"eye", {{"bulge", 0.5}}}});
    GIANT_CHECK(to_eye.ok && to_eye.value.contains("eye") && !to_eye.value.contains("hair_cards"));
    GIANT_CHECK(commands.undo());
    GIANT_CHECK(state.scene.find(id)->material.hair_cards && !state.scene.find(id)->material.eye &&
                state.scene.find(id)->material.hair_cards->backlight == 0.75f);
    // Character Creator's maps, ID shifts, colours and dyes: read back as given, only when set; a missing
    // map or a dye's peak out of its range refused; undoable.
    GIANT_CHECK(!more.value["hair_cards"].contains("flow_map") && !more.value["hair_cards"].contains("dyes"));
    const Json cc_look = {{"flow_map", albedo},
                          {"flow_green_down", true},
                          {"root_map", albedo},
                          {"id_map", albedo},
                          {"id_shift_dark", -0.125},
                          {"id_shift_light", 0.25},
                          {"recolor", 1.0},
                          {"root_tip", 0.5},
                          {"root_color", {0.25, 0.125, 0.0625}},
                          {"tip_color", {0.5, 0.25, 0.125}},
                          {"painted", 0.75},
                          {"painted_color", {0.25, 0.5, 0.125}},
                          {"dyes", Json::array({Json{{"color", {0.0, 1.0, 0.0}}, {"strength", 0.5}, {"from", 0.25},
                                                     {"peak", 0.5}, {"to", 0.75}, {"root_mask", 0.5},
                                                     {"root_mask_invert", 0.25}}})}};
    const auto cc_cards = run("set_entity", {{"id", id}, {"hair_cards", cc_look}});
    GIANT_CHECK(cc_cards.ok);
    if (cc_cards.ok) {
        const Json& h = cc_cards.value["hair_cards"];
        GIANT_CHECK(h["flow_map"] == albedo && h["flow_green_down"] == true && h["root_map"] == albedo && h["id_map"] == albedo &&
                    h["id_shift_dark"].get<float>() == -0.125f && h["id_shift_light"].get<float>() == 0.25f &&
                    h["recolor"].get<float>() == 1.0f && h["root_tip"].get<float>() == 0.5f &&
                    h["root_color"][1].get<float>() == 0.125f && h["tip_color"][2].get<float>() == 0.125f &&
                    h["painted"].get<float>() == 0.75f && h["painted_color"][1].get<float>() == 0.5f &&
                    h["backlight"].get<float>() == 0.75f);
        GIANT_CHECK(h["dyes"].size() == 2 && h["dyes"][0]["peak"].get<float>() == 0.5f &&
                    h["dyes"][0]["root_mask_invert"].get<float>() == 0.25f && h["dyes"][1]["strength"].get<float>() == 0.0f);
        // What it reads back, given again, is the same look.
        const world::HairCardLook before = *state.scene.find(id)->material.hair_cards;
        GIANT_CHECK(run("set_entity", {{"id", id}, {"hair_cards", h}}).ok && *state.scene.find(id)->material.hair_cards == before);
    }
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"hair_cards", {{"flow_map", (dir / "none.png").generic_string()}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"hair_cards", {{"id_shift_dark", 0.75}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"hair_cards", {{"dyes", Json::array({Json{{"from", 0.5}, {"peak", 0.25}}})}}}}).ok);
    GIANT_CHECK(state.scene.find(id)->material.hair_cards->flow_map == albedo);
    const auto unflowed = run("set_entity", {{"id", id}, {"hair_cards", {{"flow_map", ""}, {"dyes", Json::array()}}}});
    GIANT_CHECK(unflowed.ok && !unflowed.value["hair_cards"].contains("flow_map") && !unflowed.value["hair_cards"].contains("dyes") &&
                unflowed.value["hair_cards"]["id_map"] == albedo);
    GIANT_CHECK(commands.undo() && state.scene.find(id)->material.hair_cards->flow_map == albedo);
    const auto all = run("set_entity", {{"id", id}, {"skin", {{"scatter", 0.02}}}, {"eye", {{"bulge", 0.5}}}, {"hair_cards", {{"shine", 1.5}}}});
    GIANT_CHECK(all.ok && all.value.contains("hair_cards") && !all.value.contains("skin") && !all.value.contains("eye"));
    const auto cards_off = run("set_entity", {{"id", id}, {"hair_cards", {{"on", false}}}});
    GIANT_CHECK(cards_off.ok && !cards_off.value.contains("hair_cards") && !cards_off.value.contains("skin"));

    // Waiting asks for what the scene names, before any frame has drawn it.
    GIANT_CHECK(run("create_entity", {{"name", "ball"}, {"shape", "sphere"}, {"maps", {{"base_color", albedo}}}}).ok);
    GIANT_CHECK(textures.entries().empty());
    const auto listed = run("get_textures", {{"wait", true}});
    GIANT_CHECK(listed.ok && listed.value["pending"] == 0 && listed.value["textures"].size() == 1);
    if (listed.ok && listed.value["textures"].size() == 1) {
        const Json& t = listed.value["textures"][0];
        GIANT_CHECK(t["status"] == "ready" && t["slot"] == "base_color" && t["width"] == 16 && t["mips"] == 5);
    }
    GIANT_CHECK(run("reload_textures", Json::object()).ok);
}

GIANT_TEST("textures: a file whose own look is a cut-out is drawn cut out with nothing set by hand: a grass card, a "
           "fence, a bush whose stem keeps its own surface") {
    const std::filesystem::path dir = fresh_dir("giant_gltf_own_cut");
    std::vector<u8> rgba(16 * 16 * 4, 200);
    for (usize i = 0; i < 16 * 8; ++i) rgba[i * 4 + 3] = 0; // half of it is holes
    const std::string png = encode_png_rgba(16, 16, rgba);
    const auto write = [&](const char* name, const std::string& most, bool alone, const std::string& other = R"({"name":"stem"})") {
        const std::vector<u8> glb = geometry::testing::two_material_quad("n.png", png, other, most, alone);
        std::ofstream(dir / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        return (dir / name).generic_string();
    };
    const std::string leaf = R"({"name":"MI_Lavender","alphaMode":"MASK","alphaCutoff":0.33,"doubleSided":true,)"
                             R"("extras":{"giant_leaves":true,"giant_through":0.25},)"
                             R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0},"roughnessFactor":0.4,"metallicFactor":0}})";
    const std::string grass = write("grass.glb", leaf, true);
    const std::string bush = write("bush.glb", leaf, false);
    const std::string shrub = write("shrub.glb", R"({"name":"wood"})", false, leaf);
    const std::string fence = write("fence.glb", R"({"name":"fence","alphaMode":"MASK",)"
                                                 R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})", true);
    const std::string hair = write("hair.glb", R"({"name":"hair","alphaMode":"MASK",)"
                                               R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})", true);
    const std::string water = write("water.glb", R"({"name":"water","alphaMode":"BLEND","pbrMetallicRoughness":)"
                                                 R"({"baseColorFactor":[1,1,1,0.2],"baseColorTexture":{"index":0}}})", true);
    const std::string rock = write("rock.glb", R"({"name":"rock","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})", true);

    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    ai::CommandRegistry commands;
    MeshLibrary meshes(renderer.get());
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    register_scatter_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };
    const auto put = [&](const Json& args) -> const world::Entity* {
        const auto r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? state.scene.find(r.value["id"].get<world::EntityId>()) : nullptr;
    };
    const auto leaves = [](const world::Material& m) {
        return m.alpha_cutoff == 0.33f && m.two_sided && m.translucency == 0.25f && m.canopy == 0.05f && m.roughness == 0.6f &&
               m.surface == world::Surface::foliage;
    };
    const auto solid = [](const world::Material& m) {
        return m.alpha_cutoff == 0.0f && !m.two_sided && m.translucency == 0.0f && m.canopy == 0.0f;
    };
    const world::Entity* e = put({{"name", "grass"}, {"mesh", grass}});
    GIANT_CHECK(e != nullptr && leaves(e->material));
    if (e == nullptr) return;
    const world::EntityId id = e->id;
    GIANT_CHECK(meshes.find(grass)->parts.empty() && meshes.find(grass)->whole_material && leaves(*meshes.find(grass)->whole_material));
    for (const std::string& w : meshes.find(grass)->warnings) GIANT_CHECK(w.find("drawn solid") == std::string::npos);
    // (How it flutters is not the file's to say.)
    GIANT_CHECK(run("set_entity", {{"id", id}, {"mesh", rock}}).ok && run("set_entity", {{"id", id}, {"flutter", 0.5}}).ok &&
                run("set_entity", {{"id", id}, {"mesh", grass}}).ok && state.scene.find(id)->material.flutter == 0.5f);
    // What is given by hand wins, 0 too.
    e = put({{"name", "by hand"}, {"mesh", grass}, {"alpha_cutoff", 0}, {"two_sided", false}, {"translucency", 0.1}});
    GIANT_CHECK(e != nullptr && e->material.alpha_cutoff == 0.0f && !e->material.two_sided && e->material.translucency == 0.1f);
    // Another file in its place takes the leaves' surface off; a value set by hand stays.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"mesh", rock}}).ok && solid(state.scene.find(id)->material) &&
                state.scene.find(id)->material.surface != world::Surface::foliage);
    GIANT_CHECK(run("set_entity", {{"id", id}, {"translucency", 0.7}}).ok && run("set_entity", {{"id", id}, {"mesh", grass}}).ok &&
                run("set_entity", {{"id", id}, {"translucency", 0.7}}).ok && run("set_entity", {{"id", id}, {"mesh", rock}}).ok);
    GIANT_CHECK(state.scene.find(id)->material.translucency == 0.7f && state.scene.find(id)->material.alpha_cutoff == 0.0f);
    // A fence is cut out from its one side, and is no leaf.
    e = put({{"name", "fence"}, {"mesh", fence}});
    GIANT_CHECK(e != nullptr && e->material.alpha_cutoff == 0.5f && !e->material.two_sided && e->material.canopy == 0.0f &&
                e->material.surface != world::Surface::foliage);
    // Nearly all clear with a map (water, smoke): solid, not cut away whole.
    e = put({{"name", "water"}, {"mesh", water}});
    GIANT_CHECK(e != nullptr && solid(e->material));
    // Hair alone in its file still asks for the entity's settings.
    e = put({{"name", "hair"}, {"mesh", hair}});
    GIANT_CHECK(e != nullptr && solid(e->material) && !e->material.hair_cards && !meshes.find(hair)->warnings.empty());
    // Scattered, the same.
    GIANT_CHECK(run("add_scatter_layer", {{"name", "meadow"}, {"items", {{{"shape", "mesh"}, {"mesh", grass}}}}}).ok);
    GIANT_CHECK(state.scene.scatter.size() == 1 && leaves(state.scene.scatter[0].items[0].material));
    // A bush: most of it leaves (the entity's look), its stem solid and one-sided; one with more wood: the other way round.
    for (const std::string& file : {bush, shrub}) {
        const bool leaves_first = file == bush;
        world::Scene one;
        e = put({{"name", "plant"}, {"mesh", file}});
        const MeshLibrary::Mesh* mesh = meshes.find(file);
        GIANT_CHECK(e != nullptr && mesh != nullptr && mesh->parts.size() == 2);
        if (e == nullptr || mesh == nullptr || mesh->parts.size() != 2) return;
        GIANT_CHECK(leaves_first ? leaves(e->material) : solid(e->material));
        GIANT_CHECK(mesh->parts[1].own_surface == leaves_first && mesh->parts[1].cut_out == !leaves_first);
        SceneFrame frame;
        scene_frame(state.scene, *renderer, meshes, frame);
        int seen = 0;
        for (const render::Instance& i : frame.instances) {
            for (usize p = 0; p < 2; ++p) {
                if (i.mesh != mesh->parts[p].id) continue;
                ++seen;
                const render::Material& m = frame.materials[i.material];
                const bool leafy = (p == 0) == leaves_first;
                GIANT_CHECK(m.two_sided == leafy && m.translucency == (leafy ? 0.25f : 0.0f) && m.canopy == (leafy ? 0.05f : 0.0f) &&
                            m.alpha_cutoff == (leafy ? 0.33f : 0.0f));
            }
        }
        GIANT_CHECK(seen == 2);
    }
}

GIANT_TEST("textures: a character file's hair comes in as hair cards: a cut-out part named as hair, drawn two-sided "
           "and cut out whatever the entity's surface") {
    const std::filesystem::path dir = fresh_dir("giant_gltf_hair");
    std::vector<u8> rgba(16 * 16 * 4, 200);
    const std::string png = encode_png_rgba(16, 16, rgba);
    const auto write = [&](const char* name, const std::string& material) {
        const std::vector<u8> glb = geometry::testing::two_material_quad("n.png", png, material);
        std::ofstream(dir / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        return (dir / name).generic_string();
    };
    const std::string head = write(
        "head.glb", R"({"name":"Hair_Cards","alphaMode":"MASK","alphaCutoff":0.3,"doubleSided":true,)"
                    R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0},"roughnessFactor":0.4,"metallicFactor":0.5}})");
    // Blended lashes: cut out at 0.4. A cut-out fence, and hair with no map: not hair cards, and said so.
    const std::string lashes = write("lashes.glb", R"({"name":"EyeLashes","alphaMode":"BLEND",)"
                                                   R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
    const std::string fence = write("fence.glb", R"({"name":"fence","alphaMode":"MASK",)"
                                                 R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
    const std::string bald = write("bald.glb", R"({"name":"hair","alphaMode":"MASK","pbrMetallicRoughness":{}})");
    const std::string shell = write("shell.glb", R"({"name":"Cornea","alphaMode":"BLEND",)"
                                                 R"("pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.1]}})");
    // (a shell with a map whose own alpha is solid: the factor's alpha makes it clear all the same)
    const std::string mapped_shell = write("mapped_shell.glb", R"({"name":"Tearline","alphaMode":"BLEND",)"
        R"("pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.1],"baseColorTexture":{"index":0}}})");
    // (a cut-out whose factor halves the map's alpha: the map is cut at twice the cutoff)
    const std::string faded = write("faded.glb", R"({"name":"net","alphaMode":"MASK","alphaCutoff":0.3,)"
        R"("pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.5],"baseColorTexture":{"index":0}}})");
    const std::string tinted = write("tinted.glb", R"({"name":"glass","alphaMode":"BLEND",)"
                                                   R"("pbrMetallicRoughness":{"baseColorFactor":[1,1,1,0.8]}})");
    // (a clear shell named as glass: see-through glass, tinted as far as it is not clear)
    const std::string pane = write("pane.glb", R"({"name":"Window_Glass","alphaMode":"BLEND",)"
        R"("pbrMetallicRoughness":{"baseColorFactor":[0.2,0.8,0.2,0.2],"roughnessFactor":0.1,"metallicFactor":0.5}})");
    // (glass by the file's own word, opaque and not named so, as Blender writes it: 1 cm thick (bends 0.2), a sheet)
    const std::string tumbler = write("tumbler.glb", R"({"name":"Material.003","pbrMetallicRoughness":{"baseColorFactor":[0.9,1,0.9,1],)"
        R"("roughnessFactor":0.05,"metallicFactor":0},"extensions":{"KHR_materials_transmission":{"transmissionFactor":1},)"
        R"("KHR_materials_volume":{"thicknessFactor":0.01}}})");
    const std::string sheet = write("sheet.glb", R"({"name":"Material.004","pbrMetallicRoughness":{"roughnessFactor":0.2},)"
        R"("extensions":{"KHR_materials_transmission":{"transmissionFactor":0.95}}})");
    // (and one blended nearly clear, as Blender may write it, not named as glass: drawn as glass, not hidden)
    const std::string faint = write("faint.glb", R"({"name":"Material.006","alphaMode":"BLEND","pbrMetallicRoughness":)"
        R"({"baseColorFactor":[1,1,1,0.1]},"extensions":{"KHR_materials_transmission":{"transmissionFactor":1}}})");
    const std::string murky = write("murky.glb", R"({"name":"Material.005","pbrMetallicRoughness":{},)"
        R"("extensions":{"KHR_materials_transmission":{"transmissionFactor":0.2}}})");
    const std::string glow = write("glow.glb", R"({"name":"glow","emissiveFactor":[1,1,1],"emissiveTexture":{"index":0},)"
                                               R"("pbrMetallicRoughness":{}})");
    // (Its map the missing n.png: the map is left out.)
    const std::string lost_glow = write("lost_glow.glb", R"({"name":"glow","emissiveFactor":[1,1,1],"emissiveTexture":{"index":1},)"
                                                         R"("pbrMetallicRoughness":{}})");
    const std::string solid = write("solid.glb", R"({"name":"hair","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");

    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    ai::CommandRegistry commands;
    MeshLibrary meshes(renderer.get());
    EditorState state;
    state.meshes = &meshes;
    register_scene_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };

    const auto imported = run("import_mesh", {{"path", head}});
    GIANT_CHECK(imported.ok && imported.value["parts"].size() == 2 && imported.value["parts"][1]["name"] == "Hair_Cards" &&
                imported.value["parts"][1]["hair_cards"] == true && !imported.value["parts"][0].contains("hair_cards"));
    if (!imported.ok) return;
    const MeshLibrary::Mesh* mesh = meshes.find(head);
    GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->parts[1].material);
    if (mesh == nullptr || mesh->parts.size() != 2 || !mesh->parts[1].material) return;
    const world::Material& hair = *mesh->parts[1].material;
    GIANT_CHECK(hair.hair_cards == world::HairCardLook{} && hair.two_sided && hair.alpha_cutoff == 0.3f &&
                hair.metallic == 0.0f && hair.roughness == 0.4f && hair.maps.base_color == head + "#image0");
    GIANT_CHECK(!mesh->parts[0].material->hair_cards && !mesh->material->hair_cards);
    const auto part_of = [&](const std::string& path) -> const world::Material* {
        const auto r = run("import_mesh", {{"path", path}});
        const MeshLibrary::Mesh* m = r.ok ? meshes.find(path) : nullptr;
        return m != nullptr && m->parts.size() == 2 && m->parts[1].material ? &*m->parts[1].material : nullptr;
    };
    const world::Material* lash = part_of(lashes);
    GIANT_CHECK(lash != nullptr && lash->hair_cards && lash->two_sided && lash->alpha_cutoff == 0.4f);
    const auto warned = [&](const std::string& path) {
        const MeshLibrary::Mesh* m = meshes.find(path);
        if (m == nullptr) return false;
        for (const std::string& w : m->warnings) {
            if (w.find("cut-out or blended") != std::string::npos) return true;
        }
        return false;
    };
    // The fence is cut out as its file says (the default cutoff, one side), with nothing to tell.
    const world::Material* cut = part_of(fence);
    GIANT_CHECK(cut != nullptr && !cut->hair_cards && !cut->two_sided && cut->alpha_cutoff == 0.5f && !warned(fence));
    {
        const MeshLibrary::Mesh* m = meshes.find(fence);
        GIANT_CHECK(m != nullptr && m->parts.size() == 2 && m->parts[1].cut_out && !m->parts[1].hidden && !m->parts[0].cut_out);
    }
    const world::Material* plain = part_of(bald);
    GIANT_CHECK(plain != nullptr && !plain->hair_cards && !plain->two_sided && plain->alpha_cutoff == 0.0f && warned(bald));
    // A clear shell (blended, no map, nearly all clear) is not drawn; a blended one that is mostly there is, solid.
    {
        const auto r = run("import_mesh", {{"path", shell}});
        const MeshLibrary::Mesh* m = r.ok ? meshes.find(shell) : nullptr;
        GIANT_CHECK(m != nullptr && m->parts.size() == 2 && m->parts[1].hidden && !m->parts[1].cut_out && !m->parts[0].hidden &&
                    r.value["parts"][1]["hidden"] == true && !r.value["parts"][0].contains("hidden") && !warned(shell));
        bool told = false;
        if (m != nullptr) {
            for (const std::string& w : m->warnings) told = told || w.find("clear shell") != std::string::npos;
        }
        GIANT_CHECK(told);
        const world::Material* tear = part_of(mapped_shell);
        const MeshLibrary::Mesh* tm = meshes.find(mapped_shell);
        GIANT_CHECK(tear != nullptr && tm != nullptr && tm->parts[1].hidden && !tm->parts[1].cut_out && tear->alpha_cutoff == 0.0f);
        const world::Material* net = part_of(faded);
        GIANT_CHECK(net != nullptr && net->alpha_cutoff == 0.6f);
        const auto fence_json = run("import_mesh", {{"path", fence}});
        GIANT_CHECK(fence_json.ok && fence_json.value["parts"][1]["cut_out"] == true &&
                    !fence_json.value["parts"][1].contains("hidden") && !fence_json.value["parts"][0].contains("cut_out"));
        const world::Material* tint = part_of(tinted);
        const MeshLibrary::Mesh* t = meshes.find(tinted);
        GIANT_CHECK(tint != nullptr && t != nullptr && !t->parts[1].hidden && warned(tinted));
    }
    // Glass by KHR_materials_transmission, whatever its name or alpha mode: a solid one bends what is behind
    // as a bottle, a thin one as a pane; a little light through is not glass. On the renderer with glass's wear.
    {
        const world::Material* cup = part_of(tumbler);
        GIANT_CHECK(cup != nullptr && cup->glass && cup->two_sided && std::abs(cup->refraction - 0.2f) < 1e-6f && cup->roughness == 0.05f &&
                    cup->surface == world::Surface::glass && cup->metallic == 0.0f);
        if (cup != nullptr) GIANT_CHECK(std::abs(cup->base_color.x - 0.9f) < 1e-5f && cup->base_color.y == 1.0f);
        const world::Material* thin = part_of(sheet);
        GIANT_CHECK(thin != nullptr && thin->glass && thin->refraction == 0.05f && thin->roughness == 0.2f);
        const world::Material* clear_glass = part_of(faint);
        const MeshLibrary::Mesh* faint_mesh = meshes.find(faint);
        GIANT_CHECK(clear_glass != nullptr && clear_glass->glass && faint_mesh != nullptr && !faint_mesh->parts[1].hidden);
        const world::Material* not_glass = part_of(murky);
        GIANT_CHECK(not_glass != nullptr && !not_glass->glass);
        const MeshLibrary::Mesh* m = meshes.find(tumbler);
        const auto placed = run("create_entity", {{"mesh", tumbler}});
        GIANT_CHECK(placed.ok && m != nullptr);
        if (placed.ok && m != nullptr) {
            SceneFrame glazed;
            scene_frame(state.scene, *renderer, meshes, glazed);
            const render::Material* drawn = nullptr;
            for (const render::Instance& i : glazed.instances) {
                if (i.mesh == m->parts[1].id) drawn = &glazed.materials[i.material];
            }
            GIANT_CHECK(drawn != nullptr && drawn->glass && std::abs(drawn->refraction - 0.2f) < 1e-6f && drawn->glass_prints == world::k_glass_prints &&
                        drawn->glass_spots == world::k_glass_spots && drawn->copy_tone == 0.0f);
            GIANT_CHECK(run("delete_entities", {{"ids", {placed.value["id"]}}}).ok);
        }
    }
    // A clear shell named as glass is glass: drawn, seen through, tinted half as far as a fifth clear says.
    {
        const auto r = run("import_mesh", {{"path", pane}});
        const world::Material* glass = part_of(pane);
        const MeshLibrary::Mesh* m = meshes.find(pane);
        GIANT_CHECK(r.ok && r.value["parts"][1]["glass"] == true && !r.value["parts"][1].contains("hidden") &&
                    !r.value["parts"][0].contains("glass"));
        GIANT_CHECK(glass != nullptr && m != nullptr && !m->parts[1].hidden && glass->glass && glass->two_sided &&
                    glass->metallic == 0.0f && glass->roughness == 0.1f && glass->maps.base_color.empty());
        if (glass != nullptr) {
            GIANT_CHECK(std::abs(glass->base_color.x - 0.6f) < 1e-5f && std::abs(glass->base_color.y - 0.9f) < 1e-5f);
        }
        const auto placed = run("create_entity", {{"mesh", pane}});
        GIANT_CHECK(placed.ok);
        if (placed.ok && m != nullptr) {
            SceneFrame glazed;
            scene_frame(state.scene, *renderer, meshes, glazed);
            const render::Material* drawn = nullptr;
            for (const render::Instance& i : glazed.instances) {
                if (i.mesh == m->parts[1].id) drawn = &glazed.materials[i.material];
            }
            GIANT_CHECK(drawn != nullptr && drawn->glass && drawn->refraction == 0.05f);
            GIANT_CHECK(run("delete_entities", {{"ids", {placed.value["id"]}}}).ok);
            // With nothing drawing it, no material is glass to the renderer (its pass would stay on).
            scene_frame(state.scene, *renderer, meshes, glazed);
            GIANT_CHECK(std::none_of(glazed.materials.begin(), glazed.materials.end(),
                                     [](const render::Material& mat) { return mat.glass; }));
        }
        // A file whose own look is glass makes what is given it glass, unless it says; another file leaves it.
        MeshLibrary::Mesh whole;
        whole.material = world::Material{};
        whole.material->glass = true;
        world::Material taken;
        take_file_look(whole, taken, Json::object());
        GIANT_CHECK(taken.glass);
        taken.glass = false;
        take_file_look(whole, taken, Json{{"glass", false}});
        GIANT_CHECK(!taken.glass);
        taken.glass = true;
        take_file_look(MeshLibrary::Mesh{}, taken, Json::object());
        GIANT_CHECK(!taken.glass);
    }
    // A glow placed by its map: the map kept (drawn), its factor with it. One whose map cannot be
    // had is no glow (all over would be wrong), and said so.
    {
        const auto told = [&](const std::string& path) {
            const MeshLibrary::Mesh* m = meshes.find(path);
            bool said = false;
            if (m != nullptr) {
                for (const std::string& w : m->warnings) said = said || w.find("gives off no light") != std::string::npos;
            }
            return said;
        };
        const world::Material* lit = part_of(glow);
        GIANT_CHECK(lit != nullptr && lit->emissive.x == 1.0f && lit->maps.emissive == glow + "#image0" && !told(glow));
        const world::Material* lost = part_of(lost_glow);
        GIANT_CHECK(lost != nullptr && lost->emissive.x == 0.0f && lost->emissive.y == 0.0f && lost->emissive.z == 0.0f &&
                    lost->maps.emissive.empty() && told(lost_glow));
    }
    const world::Material* opaque = part_of(solid);
    GIANT_CHECK(opaque != nullptr && !opaque->hair_cards && !warned(solid) && !warned(head) && !warned(lashes));

    // Names: a word of the name, not letters inside another word.
    for (const char* name : {"chair", "Brown_Jacket", "splash", "browser"}) {
        const std::string path = write("not.glb", std::string(R"({"name":")") + name +
                                                      R"(","alphaMode":"MASK","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
        GIANT_CHECK(run("import_mesh", {{"path", path}, {"reload", true}}).ok);
        const MeshLibrary::Mesh* m = meshes.find(path);
        GIANT_CHECK(m != nullptr && m->parts.size() == 2 && m->parts[1].material && !m->parts[1].material->hair_cards);
    }
    for (const char* name : {"HairCards", "long hair 02", "Eyebrows", "eye_lashes", "Beard.001", "hairstyle"}) {
        const std::string path = write("is.glb", std::string(R"({"name":")") + name +
                                                     R"(","alphaMode":"MASK","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})");
        GIANT_CHECK(run("import_mesh", {{"path", path}, {"reload", true}}).ok);
        const MeshLibrary::Mesh* m = meshes.find(path);
        GIANT_CHECK(m != nullptr && m->parts.size() == 2 && m->parts[1].material && m->parts[1].material->hair_cards);
    }
    // A hairstyle with more triangles than the rest: still not the first part (which takes the entity's look).
    {
        std::vector<u8> glb = geometry::testing::two_material_quad(
            "n.png", png, R"({"name":"skin","pbrMetallicRoughness":{"roughnessFactor":0.5,"metallicFactor":0}})");
        std::string text(glb.begin(), glb.end());
        const std::string from = R"({"name":"rust",)";
        const usize at = text.find(from);
        GIANT_CHECK(at != std::string::npos);
        if (at == std::string::npos) return;
        text.replace(at, from.size(), R"({"name":"hair",)"); // (the same length)
        const std::string from_mode = R"("emissiveFactor":[1,0.5,0],)";
        const usize mode = text.find(from_mode);
        GIANT_CHECK(mode != std::string::npos);
        if (mode == std::string::npos) return;
        text.replace(mode, from_mode.size(), R"("alphaMode":"BLEND"       ,)"); // (and here)
        std::ofstream(dir / "big.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
        const std::string big = (dir / "big.glb").generic_string();
        const auto r = run("import_mesh", {{"path", big}});
        GIANT_CHECK(r.ok && r.value["parts"].size() == 2 && r.value["parts"][0]["name"] == "skin" &&
                    r.value["parts"][0]["triangles"] == 1 && r.value["parts"][1]["name"] == "hair" &&
                    r.value["parts"][1]["triangles"] == 2 && r.value["parts"][1]["hair_cards"] == true);
        const MeshLibrary::Mesh* m = meshes.find(big);
        GIANT_CHECK(m != nullptr && m->material && !m->material->hair_cards && m->material->roughness == 0.5f);
    }

    // Drawn: the hair part is hair cards, two-sided and cut out, though the entity is neither.
    const auto made = run("create_entity", {{"mesh", head}});
    GIANT_CHECK(made.ok);
    if (!made.ok) return;
    const u64 id = made.value["id"].get<u64>();
    SceneFrame frame;
    scene_frame(state.scene, *renderer, meshes, frame);
    const auto cards = [&] {
        const render::Material* found = nullptr;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == mesh->parts[1].id) found = &frame.materials[i.material];
        }
        return found;
    };
    const render::Material* drawn = cards();
    GIANT_CHECK(frame.hair_card_looks.size() == 1 && drawn != nullptr && drawn->hair_card_look == 0 && drawn->two_sided &&
                drawn->alpha_cutoff == 0.3f);
    // Whatever the entity's surface: the hair keeps its own, the first part takes the entity's.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"alpha_cutoff", 0.75}, {"translucency", 0.5}}).ok);
    scene_frame(state.scene, *renderer, meshes, frame);
    drawn = cards();
    GIANT_CHECK(drawn != nullptr && drawn->alpha_cutoff == 0.3f && drawn->translucency == 0.0f && drawn->two_sided);
    for (const render::Instance& i : frame.instances) {
        if (i.mesh == mesh->parts[0].id) {
            GIANT_CHECK(frame.materials[i.material].alpha_cutoff == 0.75f && !frame.materials[i.material].two_sided &&
                        frame.materials[i.material].hair_card_look == render::k_no_hair_card_look);
        }
    }
    GIANT_CHECK(run("set_entity", {{"id", id}, {"alpha_cutoff", 0.0}, {"translucency", 0.0}}).ok);
    // Given a look of its own, the part starts from the file's: still hair cards with its sides and cut-out.
    const auto tuned = run("set_entity", {{"id", id}, {"parts", {{"Hair_Cards", {{"hair_cards", {{"shine", 2.0}}}}}}}});
    GIANT_CHECK(tuned.ok && tuned.value["parts"]["Hair_Cards"]["hair_cards"]["shine"].get<float>() == 2.0f &&
                tuned.value["parts"]["Hair_Cards"]["two_sided"] == true &&
                tuned.value["parts"]["Hair_Cards"]["alpha_cutoff"].get<float>() == 0.3f);
    scene_frame(state.scene, *renderer, meshes, frame);
    drawn = cards();
    GIANT_CHECK(drawn != nullptr && drawn->hair_card_look < frame.hair_card_looks.size() &&
                frame.hair_card_looks[drawn->hair_card_look].shine == 2.0f && drawn->two_sided);
    // And it can be taken off: a plain cut-out then.
    const auto off = run("set_entity", {{"id", id}, {"parts", {{"Hair_Cards", {{"hair_cards", {{"on", false}}}}}}}});
    GIANT_CHECK(off.ok && !off.value["parts"]["Hair_Cards"].contains("hair_cards"));

    // A cut-out part that is not hair keeps the file's cut-out while the entity has none, and takes the
    // entity's when it has; a clear shell is not drawn at all.
    const auto fenced = run("create_entity", {{"mesh", fence}});
    const auto shelled = run("create_entity", {{"mesh", shell}});
    GIANT_CHECK(fenced.ok && shelled.ok);
    if (!fenced.ok || !shelled.ok) return;
    const MeshLibrary::Mesh* fence_mesh = meshes.find(fence);
    const MeshLibrary::Mesh* shell_mesh = meshes.find(shell);
    GIANT_CHECK(fence_mesh != nullptr && shell_mesh != nullptr);
    if (fence_mesh == nullptr || shell_mesh == nullptr) return;
    const auto drawn_part = [&](const MeshLibrary::Mesh& of) {
        const render::Material* found = nullptr;
        for (const render::Instance& i : frame.instances) {
            if (i.mesh == of.parts[1].id) found = &frame.materials[i.material];
        }
        return found;
    };
    scene_frame(state.scene, *renderer, meshes, frame);
    const render::Material* rails = drawn_part(*fence_mesh);
    GIANT_CHECK(rails != nullptr && rails->alpha_cutoff == 0.5f && !rails->two_sided &&
                rails->hair_card_look == render::k_no_hair_card_look);
    GIANT_CHECK(drawn_part(*shell_mesh) == nullptr);
    bool first_drawn = false;
    for (const render::Instance& i : frame.instances) first_drawn = first_drawn || i.mesh == shell_mesh->parts[0].id;
    GIANT_CHECK(first_drawn);
    // The entity's sides, translucency and canopy still reach it; its cut-out too once it has one.
    GIANT_CHECK(run("set_entity", {{"id", fenced.value["id"]}, {"two_sided", true}, {"translucency", 0.5}}).ok);
    scene_frame(state.scene, *renderer, meshes, frame);
    rails = drawn_part(*fence_mesh);
    GIANT_CHECK(rails != nullptr && rails->alpha_cutoff == 0.5f && rails->two_sided && rails->translucency == 0.5f);
    // A look of its own starts from what it drew with.
    const auto own = run("set_entity", {{"id", fenced.value["id"]}, {"parts", {{"fence", {{"roughness", 0.2}}}}}});
    GIANT_CHECK(own.ok && own.value["parts"]["fence"]["alpha_cutoff"].get<float>() == 0.5f &&
                own.value["parts"]["fence"]["two_sided"] == true &&
                own.value["parts"]["fence"]["translucency"].get<float>() == 0.5f);
    GIANT_CHECK(run("set_entity", {{"id", fenced.value["id"]}, {"parts", {{"fence", nullptr}}}}).ok);
    GIANT_CHECK(run("set_entity", {{"id", fenced.value["id"]}, {"alpha_cutoff", 0.75}}).ok);
    scene_frame(state.scene, *renderer, meshes, frame);
    rails = drawn_part(*fence_mesh);
    GIANT_CHECK(rails != nullptr && rails->alpha_cutoff == 0.75f && rails->two_sided);
    // A shell given a look is drawn (solid: nothing is blended), and hidden again when it is taken back.
    GIANT_CHECK(run("set_entity", {{"id", shelled.value["id"]}, {"parts", {{"Cornea", {{"roughness", 0.1}}}}}}).ok);
    scene_frame(state.scene, *renderer, meshes, frame);
    GIANT_CHECK(drawn_part(*shell_mesh) != nullptr);
    GIANT_CHECK(run("set_entity", {{"id", shelled.value["id"]}, {"parts", {{"Cornea", nullptr}}}}).ok);
    scene_frame(state.scene, *renderer, meshes, frame);
    GIANT_CHECK(drawn_part(*shell_mesh) == nullptr);
}

namespace {
// two_material_quad with "paint" naming no map.
std::vector<u8> mapless_paint_quad(const std::string& normal, const std::string& png) {
    return geometry::testing::two_material_quad(normal, png, R"({"name":"paint","pbrMetallicRoughness":{"metallicFactor":0}})");
}
} // namespace

GIANT_TEST("textures: a glTF's own look comes with it, its images named inside it and cooked from there") {
    const std::filesystem::path dir = fresh_dir("giant_gltf_look");
    std::filesystem::create_directories(dir / "maps");
    write_png(dir / "maps" / "rust normal.png", 8, 8, 128, 128, 255);
    // A real PNG inside the file.
    std::vector<u8> rgba(16 * 16 * 4, 200);
    const std::string png = encode_png_rgba(16, 16, rgba);
    const std::vector<u8> glb = mapless_paint_quad("maps/rust%20normal.png", png);
    std::ofstream(dir / "quad.glb", std::ios::binary)
        .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    const std::string quad = (dir / "quad.glb").generic_string();
    // A file with no materials (the bare sphere).
    const std::string bare = (dir / "bare.glb").generic_string();
    write_glb(bare, geometry::make_sphere(16, 8), true);

    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    TextureLibrary textures(nullptr, dir / "cache");
    EditorState state;
    state.meshes = &meshes;
    state.textures = &textures;
    register_scene_commands(commands, state);
    register_scatter_commands(commands, state);
    const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };

    const auto imported = run("import_mesh", {{"path", quad}});
    GIANT_CHECK(imported.ok);
    if (!imported.ok) {
        std::fprintf(stderr, "    %s\n", imported.error.c_str());
        return;
    }
    GIANT_CHECK(imported.value["materials"] == 2 && imported.value["uvs"] == true);
    const Json& look = imported.value["material"];
    GIANT_CHECK(std::fabs(look["roughness"].get<float>() - 0.3f) < 1e-6f && look["emissive"][0] == 4.0f);
    // Two materials: drawn in parts, rust (two of three triangles) first, each with its own look and maps.
    GIANT_CHECK(imported.value["parts"].size() == 2 && imported.value["parts"][0]["name"] == "rust" &&
                imported.value["parts"][0]["triangles"] == 2 && imported.value["parts"][1]["name"] == "paint" &&
                imported.value["parts"][1]["triangles"] == 1);
    GIANT_CHECK(look["maps"]["base_color"] == quad + "#image0");
    {
        const MeshLibrary::Mesh* mesh = meshes.find(quad);
        GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->parts[1].material &&
                    mesh->parts[1].material->metallic == 0.0f && mesh->parts[1].material->maps.empty());
        // A metal map it names but whose image is lost (a texture with no image) leaves it no metal.
        {
            const std::vector<u8> named = geometry::testing::two_material_quad("maps/rust%20normal.png", png);
            std::string text(named.begin(), named.end());
            const std::string map = R"("metallicRoughnessTexture":{"index":0,"texCoord":1})", texture = R"({"source":2}])";
            const usize at_map = text.find(map), at_texture = text.find(texture);
            GIANT_CHECK(at_map != std::string::npos && at_texture != std::string::npos);
            if (at_map != std::string::npos && at_texture != std::string::npos) {
                text.replace(at_map, map.size(), R"("metallicRoughnessTexture":{"index":2,"texCoord":1})");
                text.replace(at_texture, texture.size(), R"({"sourcX":2}])");
                std::ofstream(dir / "lost.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
                MeshLibrary other{nullptr};
                const MeshLibrary::Mesh* lost = other.load((dir / "lost.glb").generic_string()).mesh;
                GIANT_CHECK(lost != nullptr && lost->parts.size() == 2 && lost->parts[1].material &&
                            lost->parts[1].material->metallic == 0.0f && lost->parts[1].material->maps.empty());
            }
        }
        // Scattered in parts too, rust the item's own look: with its maps, though under three quarters is rust.
        GIANT_CHECK(mesh != nullptr && mesh->scattered_parts == 2 && mesh->whole_material && !mesh->whole_material->maps.empty() &&
                    std::fabs(mesh->whole_material->roughness - 0.3f) < 1e-6f);
    }
    // The quad without "paint": rust alone, with its maps.
    const std::string only = (dir / "only.glb").generic_string();
    {
        const std::string json_from = R"("indices":2,"material":0})";
        std::string text(glb.begin(), glb.end());
        const usize at = text.find(json_from);
        text.replace(at, json_from.size(), R"("indices":3,"material":1})"); // the same length
        std::ofstream(dir / "only.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    const auto rust = run("import_mesh", {{"path", only}});
    GIANT_CHECK(rust.ok && rust.value["materials"] == 1);
    if (!rust.ok) return;
    const Json& maps = rust.value["material"]["maps"];
    GIANT_CHECK(maps["base_color"] == only + "#image0" && maps["occlusion"] == only + "#image2");
    GIANT_CHECK(maps["normal"].get<std::string>().ends_with("giant_gltf_look/maps/rust normal.png"));
    GIANT_CHECK(!std::filesystem::exists("giant_cache/gltf_images")); // nothing copied out

    // An entity given the mesh alone takes the file's look; look fields given lie over it.
    const auto made = run("create_entity", {{"mesh", only}, {"surface", "metal"}, {"sway", 1.0}});
    GIANT_CHECK(made.ok);
    if (!made.ok) return;
    const u64 id = made.value["id"].get<u64>();
    {
        const world::Entity* e = state.scene.find(id);
        GIANT_CHECK(e != nullptr && e->material.maps.base_color == only + "#image0" &&
                    std::fabs(e->material.metallic - 0.7f) < 1e-6f);
        GIANT_CHECK(e != nullptr && e->material.surface == world::Surface::metal && e->material.sway == 1.0f);
    }
    const auto own = run("create_entity", {{"mesh", only}, {"base_color", {0.1, 0.2, 0.3}}});
    const world::Entity* o = own.ok ? state.scene.find(own.value["id"].get<u64>()) : nullptr;
    GIANT_CHECK(o != nullptr && o->material.base_color.x == 0.1f && o->material.maps.base_color == only + "#image0" &&
                std::fabs(o->material.roughness - 0.3f) < 1e-6f);
    // A flag alone is not a look: the file's maps come, the flag kept.
    const auto flagged = run("create_entity", {{"mesh", only}, {"maps", {{"normal_green_down", true}}}});
    const world::Entity* f = flagged.ok ? state.scene.find(flagged.value["id"].get<u64>()) : nullptr;
    GIANT_CHECK(f != nullptr && !f->material.maps.base_color.empty() && f->material.maps.normal_green_down);
    // Edits and moves keep the look; the same file again keeps it too.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"roughness", 0.9}}).ok);
    GIANT_CHECK(run("set_entity", {{"id", id}, {"position", {1, 2, 3}}, {"mesh", only}}).ok);
    GIANT_CHECK(std::fabs(state.scene.find(id)->material.roughness - 0.9f) < 1e-6f);
    // Another file given with a colour: its look (its first part's, with its maps) under the colour, the
    // old file's maps gone.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"mesh", quad}, {"base_color", {1, 0, 0}}}).ok);
    GIANT_CHECK(state.scene.find(id)->material.maps.base_color == quad + "#image0" &&
                state.scene.find(id)->material.maps.occlusion != only + "#image2" &&
                state.scene.find(id)->material.base_color.x == 1.0f &&
                std::fabs(state.scene.find(id)->material.roughness - 0.3f) < 1e-6f);
    // Another file without materials: the default look comes.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"mesh", bare}}).ok);
    GIANT_CHECK(state.scene.find(id)->material.maps.empty() && state.scene.find(id)->material.roughness == 0.5f &&
                state.scene.find(id)->material.surface == world::Surface::metal);
    // A scatter item given the mesh takes the look too.
    const auto layer = run("add_scatter_layer", {{"name", "crates"}, {"items", {{{"mesh", only}}}}});
    GIANT_CHECK(layer.ok && state.scene.scatter.size() == 1 &&
                state.scene.scatter[0].items[0].material.maps.occlusion == only + "#image2");
    // One given the file with two materials draws it in parts: rust's values and maps on rust alone.
    const auto mixed = run("add_scatter_layer", {{"name", "quads"}, {"items", {{{"mesh", quad}}}}});
    GIANT_CHECK(mixed.ok && state.scene.scatter.size() == 2 && !state.scene.scatter[1].items[0].material.maps.empty() &&
                std::fabs(state.scene.scatter[1].items[0].material.roughness - 0.3f) < 1e-6f);
    // Maps may name an image inside a glTF directly.
    GIANT_CHECK(run("set_entity", {{"id", id}, {"maps", {{"base_color", only + "#image0"}}}}).ok);
    GIANT_CHECK(!run("set_entity", {{"id", id}, {"maps", {{"base_color", (dir / "none.glb#image0").generic_string()}}}}).ok);

    // The textures cook from inside the file (and come back from the cache).
    const TextureLibrary::Ref base = textures.request({only + "#image0", TextureLibrary::Slot::base_color, false, {}});
    const TextureLibrary::Ref missing = textures.request({only + "#image1", TextureLibrary::Slot::occlusion, false, {}});
    textures.finish();
    GIANT_CHECK(textures.entry(base)->status == TextureLibrary::Status::ready && textures.entry(base)->width == 16);
    GIANT_CHECK(textures.entry(missing)->status == TextureLibrary::Status::failed); // image 1 is beside, not inside
    GIANT_CHECK(std::filesystem::exists(textures.cache_file(textures.entry(base)->key)));
    // A GLB by another name (a .vrm avatar): its images are named and cook the same way.
    std::filesystem::copy_file(dir / "only.glb", dir / "avatar.vrm");
    const std::string avatar = (dir / "avatar.vrm").generic_string();
    const auto vrm = run("import_mesh", {{"path", avatar}});
    GIANT_CHECK(vrm.ok && vrm.value["material"]["maps"]["base_color"] == avatar + "#image0");
    GIANT_CHECK(run("set_entity", {{"id", id}, {"maps", {{"base_color", avatar + "#image0"}}}}).ok);
    const TextureLibrary::Ref vrm_base = textures.request({avatar + "#image0", TextureLibrary::Slot::base_color, false, {}});
    textures.finish();
    GIANT_CHECK(textures.entry(vrm_base)->status == TextureLibrary::Status::ready);
}

GIANT_TEST("mesh parts: waiting for textures asks for every part's maps; a scattered kit's piece and a scattered file are drawn in parts, each with its maps") {
    const std::filesystem::path dir = fresh_dir("giant_parts_maps");
    std::vector<u8> rgba(16 * 16 * 4, 200);
    const std::string png = encode_png_rgba(16, 16, rgba);
    const std::vector<u8> glb = mapless_paint_quad("n.png", png);
    std::ofstream(dir / "quad.glb", std::ios::binary)
        .write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
    const std::string quad = (dir / "quad.glb").generic_string(); // "rust" (with maps) first, "paint" second
    // The same with the materials' triangles swapped: "paint" first, "rust" and its maps the second part.
    const std::string flipped = (dir / "flipped.glb").generic_string();
    {
        std::string text(glb.begin(), glb.end());
        const std::string a = R"("indices":2,"material":0})";
        const std::string b = R"("indices":3,"material":1})";
        const usize at_a = text.find(a);
        const usize at_b = text.find(b);
        GIANT_CHECK(at_a != std::string::npos && at_b != std::string::npos);
        if (at_a == std::string::npos || at_b == std::string::npos) return;
        text.replace(at_a, a.size(), R"("indices":3,"material":0})");
        text.replace(at_b, b.size(), R"("indices":2,"material":1})");
        std::ofstream(dir / "flipped.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    {
        // "paint" given its metal map on the first uvs: its part keeps it, scattered too (in parts).
        const std::vector<u8> mapped = geometry::testing::two_material_quad("n.png", png);
        std::string text(mapped.begin(), mapped.end());
        const std::string a = R"("indices":2,"material":0})";
        const std::string b = R"("indices":3,"material":1})";
        const std::string uv = R"("texCoord":1)";
        const usize at_a = text.find(a);
        const usize at_b = text.find(b);
        const usize at_uv = text.find(uv);
        GIANT_CHECK(at_a != std::string::npos && at_b != std::string::npos && at_uv != std::string::npos);
        if (at_a == std::string::npos || at_b == std::string::npos || at_uv == std::string::npos) return;
        text.replace(at_a, a.size(), R"("indices":3,"material":0})");
        text.replace(at_b, b.size(), R"("indices":2,"material":1})");
        text.replace(at_uv, uv.size(), R"("texCoord":0)");
        std::ofstream(dir / "metal.glb", std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
        MeshLibrary meshes{nullptr};
        const MeshLibrary::Mesh* mesh = meshes.load((dir / "metal.glb").generic_string()).mesh;
        GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->parts[0].material && mesh->whole_material);
        if (mesh == nullptr || mesh->parts.size() != 2 || !mesh->parts[0].material || !mesh->whole_material) return;
        GIANT_CHECK(!mesh->parts[0].material->maps.roughness_metal.empty() && mesh->parts[0].material->metallic == 1.0f);
        GIANT_CHECK(mesh->scattered_parts == 2 && mesh->whole_material == mesh->material);
        for (const std::string& w : mesh->warnings) GIANT_CHECK(!w.starts_with("drawn whole (scattered): "));
    }
    {
        ai::CommandRegistry commands;
        MeshLibrary meshes{nullptr};
        TextureLibrary textures(nullptr, dir / "cache");
        EditorState state;
        state.meshes = &meshes;
        state.textures = &textures;
        register_scene_commands(commands, state);
        const auto run = [&](const char* name, const Json& args) { return commands.execute(name, args, {}); };
        const auto made = run("create_entity", {{"mesh", flipped}});
        GIANT_CHECK(made.ok);
        const MeshLibrary::Mesh* mesh = meshes.find(flipped);
        GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->parts[0].name == "paint" &&
                    mesh->parts[1].material && mesh->parts[1].material->maps.base_color == flipped + "#image0");
        // The entity's own look ("paint") names no map: the second part's are asked for all the same.
        const world::Entity* e = made.ok ? state.scene.find(made.value["id"].get<u64>()) : nullptr;
        GIANT_CHECK(e != nullptr && e->material.maps.empty() && textures.entries().empty());
        const auto listed = run("get_textures", {{"wait", true}});
        GIANT_CHECK(listed.ok);
        bool base = false;
        if (listed.ok) {
            for (const Json& t : listed.value["textures"]) base = base || (t["path"] == flipped + "#image0" && t["status"] == "ready");
        }
        GIANT_CHECK(base);
        // A look of its own for that part: its maps and its skin's detail map are waited for.
        const std::string albedo = write_png(dir / "own.png", 32, 32, 200, 100, 50);
        const std::string pores = write_png(dir / "pores.png", 32, 32, 128, 128, 255);
        const auto own = run("set_entity", {{"id", made.value["id"]},
                                            {"parts", {{"rust", {{"maps", {{"base_color", albedo}, {"normal", ""}, {"occlusion", ""}}},
                                                                {"skin", {{"detail_normal", pores}}}}}}}});
        GIANT_CHECK(own.ok);
        if (!own.ok) std::fprintf(stderr, "    %s\n", own.error.c_str());
        const auto again = run("get_textures", {{"wait", true}});
        bool own_base = false, own_detail = false;
        if (again.ok) {
            for (const Json& t : again.value["textures"]) {
                own_base = own_base || (t["path"] == albedo && t["status"] == "ready");
                own_detail = own_detail || (t["path"] == pores && t["status"] == "ready");
            }
        }
        GIANT_CHECK(own_base && own_detail);
    }

    // Scattered: a kit whose pieces are the quad with the look it took from the file (its first
    // part's, maps and all), and the quad given a map of its own.
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::string albedo = write_png(dir / "albedo.png", 32, 32, 200, 100, 50);
    MeshLibrary meshes(renderer.get());
    const MeshLibrary::Mesh* mesh = meshes.load(quad).mesh;
    GIANT_CHECK(mesh != nullptr && mesh->parts.size() == 2 && mesh->material && !mesh->material->maps.empty() &&
                mesh->scattered_parts == 2 && mesh->whole_material == mesh->material);
    if (mesh == nullptr || !mesh->material || mesh->parts.size() != 2) return;
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    scene.terrain.set_samples(16);
    scene.terrain.set({0, 0}, world::Terrain::Heights(256, 3.0f));
    world::Kit kit;
    kit.name = "pair";
    kit.pieces.resize(2);
    kit.pieces[0].shape = world::Shape::mesh;
    kit.pieces[0].mesh = mesh->path;
    kit.pieces[0].material = *mesh->material;
    kit.pieces[1] = kit.pieces[0];
    kit.pieces[1].material.maps = {};
    kit.pieces[1].material.maps.base_color = albedo;
    kit.pieces[1].material.roughness = 0.9f; // (told apart below)
    scene.kits.push_back(kit);
    world::ScatterLayer layer;
    layer.name = "pairs";
    layer.spacing = 8.0f;
    world::ScatterItem item;
    item.shape = world::Shape::kit;
    item.kit = "pair";
    layer.items = {item};
    scene.scatter.push_back(layer);
    ScatterPlacer placer;
    placer.meshes = &meshes;
    placer.finish(scene, scene.terrain.take_changes());
    GIANT_CHECK(placer.stats().instances == placer.stats().points * 4); // two pieces of two parts
    scene_frame(scene, *renderer, meshes, frame, nullptr, nullptr, &placer);
    usize from_file = 0, own = 0, rest = 0;
    for (const render::Instance& i : frame.instances) {
        if (i.mesh == render::k_no_mesh) continue;
        if (i.mesh == mesh->parts[1].id) {
            ++rest; // "paint" as the file has it: no maps
            GIANT_CHECK(frame.material_textures[i.material][0] == TextureLibrary::k_no_ref);
            continue;
        }
        GIANT_CHECK(i.mesh == mesh->parts[0].id);
        const TextureLibrary::MaterialRefs& refs = frame.material_textures[i.material];
        if (frame.materials[i.material].roughness == 0.9f) {
            ++own;
            GIANT_CHECK(refs[0] != TextureLibrary::k_no_ref); // a map given to the piece itself stays
        } else {
            ++from_file;
            GIANT_CHECK(refs[0] != TextureLibrary::k_no_ref); // rust's maps, on rust's triangles alone
        }
    }
    GIANT_CHECK(from_file > 0 && own == from_file && rest == 2 * own);

    // A scatter item given the file itself: the same, and a cell placed before the file came is
    // placed again, counting its parts, when it does.
    scene.scatter[0].items[0] = {};
    scene.scatter[0].items[0].shape = world::Shape::mesh;
    scene.scatter[0].items[0].mesh = mesh->path;
    scene.scatter[0].items[0].material = *mesh->whole_material;
    ScatterPlacer early;
    MeshLibrary empty(renderer.get());
    early.meshes = &empty;
    early.finish(scene, scene.terrain.take_changes());
    const u64 points = early.stats().points;
    GIANT_CHECK(points > 0 && early.stats().instances == points);
    {
        // Until then a point draws what it was counted as: the file whole (nothing of the cell left
        // out), without the first part's maps, which would lie over the other's triangles.
        SceneFrame before;
        before.textures = &textures;
        scene_frame(scene, *renderer, meshes, before, nullptr, nullptr, &early);
        usize whole = 0;
        for (const render::Instance& i : before.instances) {
            if (i.mesh == render::k_no_mesh) continue;
            GIANT_CHECK(i.mesh == mesh->id && before.material_textures[i.material][0] == TextureLibrary::k_no_ref);
            ++whole;
        }
        GIANT_CHECK(whole == points && !mesh->whole_maps);
    }
    // The parts bend in the wind as the whole does: by the same height.
    GIANT_CHECK(renderer->mesh_top(mesh->id) > 0.0f && renderer->mesh_top(mesh->parts[0].id) == renderer->mesh_top(mesh->id) &&
                renderer->mesh_top(mesh->parts[1].id) == renderer->mesh_top(mesh->id));
    early.meshes = &meshes;
    early.finish(scene, scene.terrain.take_changes());
    GIANT_CHECK(early.stats().points == points && early.stats().instances == points * 2);
    {
        SceneFrame item_frame;
        item_frame.textures = &textures;
        scene_frame(scene, *renderer, meshes, item_frame, nullptr, nullptr, &early);
        std::array<usize, 2> drawn{};
        for (const render::Instance& i : item_frame.instances) {
            for (usize p = 0; p < 2; ++p) drawn[p] += i.mesh == mesh->parts[p].id ? 1u : 0u;
        }
        GIANT_CHECK(drawn[0] == points && drawn[1] == points);

        // Dense: a kind a part, alike but for mesh and look (so they grow in the same places), one of
        // them counted for shade; with no room for all of a file's parts it is drawn whole.
        scene.scatter[0].dense = true;
        scene.scatter[0].spacing = 0.5f;
        scene_frame(scene, *renderer, meshes, item_frame, nullptr, nullptr, &early);
        GIANT_CHECK(item_frame.foliage.size() == 2);
        if (item_frame.foliage.size() == 2) {
            const render::FoliageKind& a = item_frame.foliage[0];
            const render::FoliageKind& b = item_frame.foliage[1];
            GIANT_CHECK(a.mesh == mesh->parts[0].id && b.mesh == mesh->parts[1].id && a.material != b.material);
            GIANT_CHECK(a.seed == b.seed && a.density == b.density && a.spacing == b.spacing && a.jitter == b.jitter);
            GIANT_CHECK(a.counts != b.counts);
            GIANT_CHECK(mesh->parts[0].area > 0.0f && mesh->parts[1].area > 0.0f && std::fabs(a.share + b.share - 1.0f) < 1e-5f &&
                        a.share > 0.0f && b.share > 0.0f);
        }
        const world::ScatterItem again = scene.scatter[0].items[0];
        scene.scatter[0].items.assign(12, again);
        scene_frame(scene, *renderer, meshes, item_frame, nullptr, nullptr, &early);
        std::array<usize, 3> kinds{};
        usize counted = 0;
        for (const render::FoliageKind& f : item_frame.foliage) {
            kinds[0] += f.mesh == mesh->parts[0].id ? 1u : 0u;
            kinds[1] += f.mesh == mesh->parts[1].id ? 1u : 0u;
            kinds[2] += f.mesh == mesh->id ? 1u : 0u;
            counted += f.counts ? 1u : 0u;
        }
        GIANT_CHECK(item_frame.foliage.size() == render::k_max_foliage_kinds && kinds[0] == 4 && kinds[1] == 4 && kinds[2] == 8 &&
                    counted == 12);
    }
    {
        // A cell of trees, each a kit of six pieces of two parts, all knocked down at once: every one
        // is drawn where it lies, however many things it is made of.
        world::Kit big = scene.kits[0];
        big.name = "tree";
        big.pieces.resize(1);
        big.pieces.resize(6, big.pieces[0]);
        scene.kits.push_back(big);
        world::ScatterItem tree;
        tree.shape = world::Shape::kit;
        tree.kit = "tree";
        scene.scatter[0].dense = false;
        scene.scatter[0].spacing = 8.0f;
        scene.scatter[0].items = {tree};
        ScatterPlacer wood;
        wood.meshes = &meshes;
        wood.finish(scene, scene.terrain.take_changes());
        const ScatterPlacer::Cell* cell = wood.find({0, 0});
        GIANT_CHECK(cell != nullptr && cell->points.size() > 10 && cell->instances == cell->points.size() * 12);
        if (cell == nullptr) return;
        sim::FallenTrees fallen;
        fallen[{0, 0}].serial = cell->serial;
        for (u32 k = 0; k < cell->points.size(); ++k) {
            sim::FallenTree t;
            t.point = k;
            t.at = cell->points[k].transform;
            t.at.rotation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, 1.57f);
            fallen[{0, 0}].trees.push_back(t);
        }
        SceneFrame wood_frame;
        wood_frame.textures = &textures;
        scene_frame(scene, *renderer, meshes, wood_frame, nullptr, nullptr, &wood, nullptr, {}, nullptr, &fallen);
        usize lying = 0;
        for (const render::Instance& i : wood_frame.instances) {
            lying += i.mesh != render::k_no_mesh && std::fabs(i.rotation.x) > 0.5f ? 1u : 0u;
        }
        GIANT_CHECK(lying == cell->points.size() * 12);
    }
    textures.finish();
}

GIANT_TEST("textures: a cut-out material tells the voxel world how much of it its cutoff leaves") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_coverage");
    // Left quarter opaque green, the rest see-through at alpha 64 (a
    // quarter): a cutoff of 0.5 leaves 25%, of 0.2 all of it.
    std::vector<u8> rgba(usize{32} * 32 * 4);
    for (u32 y = 0; y < 32; ++y) {
        for (u32 x = 0; x < 32; ++x) {
            u8* t = &rgba[(usize{y} * 32 + x) * 4];
            t[0] = 20;
            t[1] = 180;
            t[2] = 20;
            t[3] = x < 8 ? 255 : 64;
        }
    }
    const std::string png = encode_png_rgba(32, 32, rgba);
    const std::filesystem::path leaf = dir / "leaf.png";
    std::ofstream(leaf, std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
    MeshLibrary meshes(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    world::Scene scene;
    world::Entity card;
    card.shape = world::Shape::plane;
    card.material.maps.base_color = leaf.generic_string();
    card.material.alpha_cutoff = 0.5f;
    const world::EntityId id = scene.add(card);
    scene_frame(scene, *renderer, meshes, frame);
    // Cooking: nothing of it, in the image (a clear texel under its cutoff) or the voxels.
    GIANT_CHECK(frame.materials.size() == 1 && frame.materials[0].coverage == 0.0f && frame.materials[0].alpha_cutoff == 0.5f);
    const render::TextureId clear = frame.materials[0].base_color_texture;
    GIANT_CHECK(clear != render::k_no_texture);
    textures.finish();
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials[0].base_color_texture != clear);
    GIANT_CHECK(frame.materials[0].base_color_texture != render::k_no_texture);
    GIANT_CHECK(std::abs(frame.materials[0].coverage - 0.25f) < 0.03f);
    GIANT_CHECK(frame.materials[0].base_color_average.y > 0.3f);
    GIANT_CHECK(frame.materials[0].alpha_cutoff == 0.5f); // holes: a cut-out for the renderer
    // A lower cutoff leaves more (a new material row, its texture ready).
    scene.modify(id)->material.alpha_cutoff = 0.2f;
    scene_frame(scene, *renderer, meshes, frame);
    bool found = false;
    for (usize i = 0; i < frame.materials.size(); ++i) {
        if (frame.users[i] > 0) {
            found = true;
            GIANT_CHECK(frame.materials[i].coverage > 0.97f);
        }
    }
    GIANT_CHECK(found);
    // A cutoff no texel is under leaves no holes: solid for the renderer (early depth, no
    // alpha test in shadows), though the material is a cut-out by its fields.
    scene.modify(id)->material.alpha_cutoff = 0.1f;
    scene_frame(scene, *renderer, meshes, frame);
    found = false;
    for (usize i = 0; i < frame.materials.size(); ++i) {
        if (frame.users[i] > 0) {
            found = true;
            GIANT_CHECK(frame.materials[i].coverage == 1.0f && frame.materials[i].alpha_cutoff == 0.0f &&
                        frame.materials[i].base_color_texture != render::k_no_texture);
        }
    }
    GIANT_CHECK(found);
}

GIANT_TEST("textures: a cut-out draws nothing while its image is on its way; whole if it fails, or it is solid or glass") {
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    const std::filesystem::path dir = fresh_dir("giant_texture_clear");
    { std::ofstream(dir / "bad.png", std::ios::binary) << "no image"; }
    MeshLibrary meshes(renderer.get());
    TextureLibrary textures(renderer.get(), {});
    SceneFrame frame;
    frame.textures = &textures;
    // The material drawn by a card of this cutoff, before and after its (broken) image is read.
    const auto drawn = [&](float cutoff, bool glass, bool wait) {
        world::Scene scene;
        world::Entity card;
        card.shape = world::Shape::plane;
        card.material.maps.base_color = (dir / "bad.png").generic_string();
        card.material.alpha_cutoff = cutoff;
        card.material.glass = glass;
        scene.add(card);
        SceneFrame one;
        one.textures = &textures;
        scene_frame(scene, *renderer, meshes, one);
        if (wait) {
            textures.finish();
            scene_frame(scene, *renderer, meshes, one);
        }
        GIANT_CHECK(one.materials.size() == 1);
        return one.materials.empty() ? render::Material{} : one.materials[0];
    };
    GIANT_CHECK(drawn(0.5f, false, false).coverage == 0.0f);
    GIANT_CHECK(drawn(0.0f, false, false).base_color_texture == render::k_no_texture);
    GIANT_CHECK(drawn(0.5f, true, false).base_color_texture == render::k_no_texture);
    const render::Material failed = drawn(0.5f, false, true);
    GIANT_CHECK(failed.base_color_texture == render::k_no_texture && failed.coverage == 1.0f);
    // No image at all: whole, as it was.
    world::Scene scene;
    world::Entity plain;
    plain.shape = world::Shape::plane;
    plain.material.alpha_cutoff = 0.5f;
    scene.add(plain);
    scene_frame(scene, *renderer, meshes, frame);
    GIANT_CHECK(frame.materials.size() == 1 && frame.materials[0].base_color_texture == render::k_no_texture &&
                frame.materials[0].coverage == 1.0f);
}

GIANT_TEST("textures: skin's shine cooks into its roughness: areas glossier or duller, pores and masked parts mirroring less") {
    const auto flat = [](u32 w, u32 h, std::array<u8, 4> c) {
        texture::Image image;
        image.width = w;
        image.height = h;
        for (u32 i = 0; i < w * h; ++i) image.rgba.insert(image.rgba.end(), c.begin(), c.end());
        return image;
    };
    // Roughness 155 (smoothness 100 of 255) over 4 x 2; an area over the right half, another over the bottom row.
    const texture::Image plain = flat(4, 2, {255, 155, 255, 255});
    texture::Image right = flat(4, 2, {0, 0, 0, 0});
    for (u32 y = 0; y < 2; ++y) {
        for (u32 x = 2; x < 4; ++x) right.rgba[(y * 4 + x) * 4 + 3] = 255; // (its alpha)
    }
    texture::Image bottom = flat(4, 2, {0, 0, 0, 255});
    for (u32 x = 0; x < 4; ++x) bottom.rgba[(4 + x) * 4 + 1] = 255; // (its green)
    world::SkinShine shine;
    shine.areas = {{"right", {1.0f, 1.0f, 1.0f, 1.5f}}, {"bottom", {1.0f, 0.5f, 1.0f, 1.0f}}};
    shine.cavity = 0.5f;
    const texture::Image mask = flat(2, 1, {204, 0, 0, 255});  // 0.8
    const texture::Image cavity = flat(1, 1, {51, 0, 0, 255}); // 0.2: by half of it, 0.6
    texture::Image out = plain;
    const std::array<const texture::Image*, 2> areas{&right, &bottom};
    TextureLibrary::pack_shine(out, shine, &mask, &cavity, areas);
    const auto green = [&](u32 x, u32 y) { return static_cast<int>(out.rgba[(y * 4 + x) * 4 + 1]); };
    GIANT_CHECK(green(0, 0) == 155 && green(3, 0) == 105 && green(0, 1) == 205 && green(3, 1) == 155);
    for (usize i = 0; i < 8; ++i) GIANT_CHECK(std::abs(int{out.rgba[i * 4 + 2]} - 122) <= 1 && out.rgba[i * 4] == 255);
    // None of its images to be had: whole shine (never the metal that was there), roughness as painted.
    out = flat(4, 2, {255, 155, 0, 255});
    const std::array<const texture::Image*, 2> lost{nullptr, nullptr};
    TextureLibrary::pack_shine(out, shine, nullptr, nullptr, lost);
    GIANT_CHECK(green(3, 0) == 155 && out.rgba[2] == 255);
    // An area image with no alpha of its own (255 all over): its fourth number is of nothing.
    out = plain;
    const texture::Image opaque = flat(2, 2, {0, 0, 0, 255});
    const std::array<const texture::Image*, 1> only{&opaque};
    TextureLibrary::pack_shine(out, shine, nullptr, nullptr, only);
    GIANT_CHECK(green(0, 0) == 155 && green(3, 1) == 155);
    // Odd numbers, areas over each other and images cut short: in range, nothing read past an end.
    shine.areas = {{"a", {2.0f, 2.0f, 2.0f, 2.0f}}, {"b", {std::nanf(""), -5.0f, 1e9f, 0.0f}}};
    shine.cavity = std::nanf("");
    const texture::Image all = flat(3, 5, {255, 255, 255, 255});
    texture::Image cut = all;
    cut.rgba.resize(7);
    for (const texture::Image* first : {&all, static_cast<const texture::Image*>(&cut)}) {
        out = plain;
        const std::array<const texture::Image*, 3> odd{first, &all, &all}; // (more than the shine names)
        TextureLibrary::pack_shine(out, shine, first, first, odd);
        GIANT_CHECK(out.rgba.size() == plain.rgba.size());
    }
    // Wet spots: smooth and whole where water lies, by how wet; nothing outside them, nor at 0.
    world::SkinShine damp;
    damp.wet_spots = {{0.0f, 0.0f, 0.25f, 0.5f}, {0.75f, 0.5f, 1.0f, 1.0f}};
    out = plain;
    TextureLibrary::pack_shine(out, damp, &mask, nullptr, {});
    GIANT_CHECK(green(0, 0) == 0 && green(3, 1) == 0 && green(1, 0) == 155 && green(0, 1) == 155 && green(3, 0) == 155);
    GIANT_CHECK(out.rgba[2] == 255 && std::abs(int{out.rgba[6]} - 204) <= 1);
    damp.wet = 0.5f;
    out = plain;
    TextureLibrary::pack_shine(out, damp, &mask, nullptr, {});
    GIANT_CHECK(green(0, 0) == 78 && std::abs(int{out.rgba[2]} - 230) <= 1);
    damp.wet = 0.0f;
    out = plain;
    TextureLibrary::pack_shine(out, damp, nullptr, nullptr, {});
    GIANT_CHECK(green(0, 0) == 155);
    damp.wet = std::nanf("");
    damp.wet_spots = {{std::nanf(""), 0.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 0.0f, 0.0f}}; // (odd ones: of nothing)
    out = plain;
    TextureLibrary::pack_shine(out, damp, nullptr, nullptr, {});
    GIANT_CHECK(green(0, 0) == 155 && green(3, 1) == 155);
    // Its bumps are levelled there for the roughening alone: whole, by half, and nowhere else.
    damp.wet = 1.0f;
    damp.wet_spots = {{0.0f, 0.0f, 0.25f, 0.25f}};
    const texture::Image bumps = flat(64, 64, {28, 228, 155, 255});
    texture::Image smooth = bumps;
    TextureLibrary::level_under_water(smooth, damp);
    const auto texel = [&](u32 x, u32 y) { return std::array<int, 3>{smooth.rgba[(y * 64 + x) * 4], smooth.rgba[(y * 64 + x) * 4 + 1], smooth.rgba[(y * 64 + x) * 4 + 2]}; };
    GIANT_CHECK((texel(0, 0) == std::array<int, 3>{128, 128, 255} && texel(15, 15) == texel(0, 0)));
    GIANT_CHECK((texel(20, 5) == std::array<int, 3>{28, 228, 155} && texel(5, 20) == texel(20, 5)));
    damp.wet = 0.5f;
    smooth = bumps;
    TextureLibrary::level_under_water(smooth, damp);
    GIANT_CHECK((texel(3, 3) == std::array<int, 3>{78, 178, 205}));
    damp.wet = 1.0f;
    damp.wet_spots = {{std::nanf(""), 0.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}};
    smooth = bumps;
    TextureLibrary::level_under_water(smooth, damp); // (odd spots, and one at the very edge: in range)
    GIANT_CHECK(texel(0, 0)[0] == 28 && texel(63, 63)[0] == 128);
    texture::Image none;
    TextureLibrary::level_under_water(none, damp);
    TextureLibrary::pack_shine(none, shine, &all, &all, {});
    GIANT_CHECK(none.rgba.empty());

    // Through the library: a texture of its own by its skin, cooked again when a mask or number changes;
    // the same maps without the skin as before.
    const std::filesystem::path dir = fresh_dir("giant_texture_shine");
    world::MaterialMaps maps;
    maps.roughness = write_png(dir / "rough.png", 16, 16, 128, 128, 128);
    world::SkinLook skin;
    TextureLibrary textures(nullptr, dir / "cache");
    const TextureLibrary::Ref bare = textures.request(maps)[2];
    GIANT_CHECK(textures.request(maps, &skin)[2] == bare);
    skin.shine.mask = write_png(dir / "mask.png", 8, 8, 100, 0, 0);
    skin.shine.areas = {{write_png(dir / "areas.png", 8, 8, 255, 0, 0), {1.5f, 1.0f, 1.0f, 1.0f}}};
    const TextureLibrary::Ref shiny = textures.request(maps, &skin)[2];
    GIANT_CHECK(shiny != bare && textures.request(maps, &skin)[2] == shiny);
    world::SkinLook other = skin;
    other.shine.areas[0].gloss[0] = 0.5f;
    GIANT_CHECK(textures.request(maps, &other)[2] != shiny);
    world::SkinLook teary = skin;
    teary.shine.wet_spots = {{0.0f, 0.0f, 0.5f, 0.5f}};
    const TextureLibrary::Ref tears = textures.request(maps, &teary)[2];
    teary.shine.wet = 0.5f;
    GIANT_CHECK(tears != shiny && textures.request(maps, &teary)[2] != tears);
    textures.finish();
    const TextureLibrary::Entry* entry = textures.entry(shiny);
    GIANT_CHECK(entry != nullptr && entry->status == TextureLibrary::Status::ready && entry->warning.empty());
    const std::filesystem::path before = textures.cache_file(entry->key);
    GIANT_CHECK(before != textures.cache_file(textures.entry(bare)->key));
    write_png(dir / "mask.png", 32, 32, 9, 0, 0);
    GIANT_CHECK(textures.cache_file(textures.entry(shiny)->key) != before);
    // A missing one is left out and said; with no roughness map there is nothing to cook it into.
    other.shine.mask = (dir / "gone.png").generic_string();
    const TextureLibrary::Ref lacking = textures.request(maps, &other)[2];
    textures.finish();
    GIANT_CHECK(textures.entry(lacking)->status == TextureLibrary::Status::ready &&
                textures.entry(lacking)->warning.find("gone.png") != std::string::npos);
    GIANT_CHECK(textures.request(world::MaterialMaps{}, &skin)[2] == TextureLibrary::k_no_ref);
    // Cooked with a bump map four times finer, as a head's is: wet skin comes out smooth all the same. (Its bumps
    // roughened it again, and her eyes' corners looked dry: the owner's PC, 2027-01-01.)
    {
        texture::Image rough_bumps = flat(64, 64, {128, 128, 255, 255});
        for (u32 i = 0; i < 64 * 64; ++i) {
            const u8 lean = (i + i / 64) % 2 == 0 ? u8{200} : u8{56};
            rough_bumps.rgba[i * 4] = lean;
            rough_bumps.rgba[i * 4 + 2] = 230;
        }
        world::MaterialMaps bumpy = maps;
        bumpy.normal = (dir / "bumps.png").generic_string();
        const std::string png = encode_png_rgba(64, 64, rough_bumps.rgba);
        std::ofstream(dir / "bumps.png", std::ios::binary).write(png.data(), static_cast<std::streamsize>(png.size()));
        world::SkinLook face;
        face.shine.wet_spots = {{0.0f, 0.0f, 1.0f, 1.0f}};
        face.shine.wet = 0.0f;
        const TextureLibrary::Ref dry = textures.request(bumpy, &face)[2];
        face.shine.wet = 1.0f;
        const TextureLibrary::Ref damp_skin = textures.request(bumpy, &face)[2];
        textures.finish();
        GIANT_CHECK(textures.entry(dry)->roughness_mean > 0.5f);
        GIANT_CHECK(textures.entry(damp_skin)->roughness_mean >= 0.0f && textures.entry(damp_skin)->roughness_mean < 0.05f);
    }
    // Set, read back and cleared as set_entity takes it.
    std::optional<world::SkinLook> set;
    Json given = Json::object();
    given["shine"]["mask"] = skin.shine.mask;
    given["shine"]["cavity"] = 0.25;
    given["shine"]["areas"][0]["mask"] = skin.shine.areas[0].mask;
    given["shine"]["areas"][0]["gloss"] = std::vector<float>{1.5f, 1.0f, 1.0f, 1.0f};
    GIANT_CHECK(apply_skin(given, set).empty());
    GIANT_CHECK(set && set->shine.areas == skin.shine.areas && set->shine.mask == skin.shine.mask && set->shine.cavity == 0.25f);
    const Json shown = skin_json(*set);
    std::optional<world::SkinLook> again;
    GIANT_CHECK(shown.contains("shine") && apply_skin(Json{{"shine", shown["shine"]}}, again).empty() && again->shine == set->shine);
    GIANT_CHECK(!apply_skin(Json{{"shine", {{"mask", (dir / "gone.png").generic_string()}}}}, again).empty() && again->shine == set->shine);
    GIANT_CHECK(apply_skin(Json{{"shine", {{"mask", ""}, {"areas", Json::array()}}}}, again).empty() && again->shine == world::SkinShine{});
    GIANT_CHECK(!skin_json(*again).contains("shine"));
    given = Json::object();
    given["shine"]["wet"] = 0.25;
    given["shine"]["wet_spots"][0] = std::vector<float>{0.0f, 0.5f, 0.25f, 1.0f};
    GIANT_CHECK(apply_skin(given, again).empty() && again->shine.wet == 0.25f && again->shine.wet_spots.size() == 1);
    GIANT_CHECK((again->shine.wet_spots == std::vector<std::array<float, 4>>{{0.0f, 0.5f, 0.25f, 1.0f}}));
    std::optional<world::SkinLook> third;
    GIANT_CHECK(apply_skin(Json{{"shine", skin_json(*again)["shine"]}}, third).empty() && third->shine == again->shine);
}

GIANT_TEST("textures: a colour's shade is worked into its texture: kinds apart, front to back, hollows; cooked again "
           "when a number or an image changes; set and read back") {
    const auto flat = [](u32 w, u32 h, std::array<u8, 4> c) {
        texture::Image image;
        image.width = w, image.height = h;
        image.rgba.resize(static_cast<usize>(w) * h * 4);
        for (usize i = 0; i < image.rgba.size(); ++i) image.rgba[i] = c[i % 4];
        return image;
    };
    const auto to_linear = [](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const auto to_srgb = [](double c) {
        c = std::clamp(c, 0.0, 1.0);
        return static_cast<int>(std::lround((c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055) * 255.0));
    };
    // What Character Creator's teeth shader gives for a texel (in linear light).
    const auto expect = [&](std::array<u8, 3> c, double saturation, double brightness, double light) {
        const double l[3] = {to_linear(c[0] / 255.0), to_linear(c[1] / 255.0), to_linear(c[2] / 255.0)};
        const double grey = 0.2126729 * l[0] + 0.7151522 * l[1] + 0.0721750 * l[2];
        std::array<int, 3> out{};
        for (usize i = 0; i < 3; ++i) out[i] = to_srgb((grey + (l[i] - grey) * saturation) * brightness * light);
        return out;
    };
    const auto is = [](const texture::Image& image, usize texel, std::array<int, 3> want) {
        for (usize i = 0; i < 3; ++i) {
            if (std::abs(int{image.rgba[texel * 4 + i]} - want[i]) > 1) return false;
        }
        return image.rgba[texel * 4 + 3] == 77; // (its alpha as it was)
    };
    const std::array<u8, 3> paint{200, 120, 90};
    const texture::Image plain = flat(2, 1, {200, 120, 90, 77});
    // Teeth on the left, gums on the right (the kinds' green); the front at the green channel's 0.5.
    texture::Image kinds = flat(2, 1, {0, 255, 0, 255});
    kinds.rgba[4 + 1] = 0;
    const texture::Image gradient = flat(1, 1, {255, 128, 0, 255});
    world::ColourShade shade;
    shade.brightness[0] = 0.66f, shade.saturation[0] = 1.2f;
    shade.brightness[1] = 0.62f, shade.saturation[1] = 0.5f;
    shade.gradient_channel = 1;
    shade.front = 1.5f, shade.back = 0.5f;
    texture::Image out = plain;
    TextureLibrary::pack_shade(out, shade, &gradient, &kinds, nullptr);
    const double light = 0.5 + (1.5 - 0.5) * (128.0 / 255.0);
    GIANT_CHECK(is(out, 0, expect(paint, 1.2, 0.66, light)) && is(out, 1, expect(paint, 0.5, 0.62, light)));
    // Its images not to be had: the first kind all over, at the front.
    out = plain;
    TextureLibrary::pack_shade(out, shade, nullptr, nullptr, nullptr);
    GIANT_CHECK(is(out, 0, expect(paint, 1.2, 0.66, 1.5)) && is(out, 1, expect(paint, 1.2, 0.66, 1.5)));
    // A head's hollows: its colour times each channel to its power; a power of 0 leaves that one out.
    world::ColourShade head;
    head.hollow_power[0] = 2.5f, head.hollow_power[1] = 3.5f;
    const texture::Image hollows = flat(1, 1, {0, 204, 128, 0}); // (alpha 0: its power is 0, nothing of it)
    out = plain;
    TextureLibrary::pack_shade(out, head, nullptr, nullptr, &hollows);
    GIANT_CHECK(is(out, 0, expect(paint, 1.0, 1.0, std::pow(204.0 / 255.0, 2.5) * std::pow(128.0 / 255.0, 3.5))));
    // Nothing set: not a bit of it changes.
    out = plain;
    TextureLibrary::pack_shade(out, world::ColourShade{}, &gradient, &kinds, &hollows, &hollows);
    GIANT_CHECK(out.rgba == plain.rgba);
    // A second colour layer, laid over by half: an overlay on the colours as painted (a dark colour
    // times twice the layer's, a light one screened), mid grey (byte 128) changing next to nothing.
    {
        world::ColourShade layered;
        layered.overlay_strength = 0.5f;
        const texture::Image layer = flat(1, 1, {64, 230, 128, 255});
        out = plain;
        TextureLibrary::pack_shade(out, layered, nullptr, nullptr, nullptr, &layer);
        std::array<int, 3> want{};
        for (usize i = 0; i < 3; ++i) {
            const double b = paint[i] / 255.0, o = layer.rgba[i] / 255.0;
            const double blended = b <= 0.5 ? 2.0 * b * o : 1.0 - 2.0 * (1.0 - b) * (1.0 - o);
            want[i] = static_cast<int>(std::lround((b + (blended - b) * 0.5) * 255.0));
        }
        GIANT_CHECK(is(out, 0, want) && std::abs(int{out.rgba[2]} - int{paint[2]}) <= 1 && out.rgba[0] < paint[0] && out.rgba[1] > paint[1]);
        // The layer multiplying instead: the colour times it, white leaving it, by the strength.
        layered.overlay_multiplies = true;
        out = plain;
        TextureLibrary::pack_shade(out, layered, nullptr, nullptr, nullptr, &layer);
        for (usize i = 0; i < 3; ++i) {
            const double b = paint[i] / 255.0, o = layer.rgba[i] / 255.0;
            want[i] = static_cast<int>(std::lround((b + (b * o - b) * 0.5) * 255.0));
        }
        GIANT_CHECK(is(out, 0, want) && out.rgba[0] < paint[0] && out.rgba[1] <= paint[1]);
        const texture::Image white = flat(1, 1, {255, 255, 255, 255});
        out = plain;
        TextureLibrary::pack_shade(out, layered, nullptr, nullptr, nullptr, &white);
        GIANT_CHECK(out.rgba == plain.rgba);
        {
            world::ColourShade other = layered;
            other.overlay = layered.overlay = "x";
            other.overlay_multiplies = false;
            GIANT_CHECK(!(other.drawn() == layered.drawn()) && TextureLibrary::colour_key("c.png", other) != TextureLibrary::colour_key("c.png", layered));
            // Saved, read back, set and shown.
            world::Scene saved;
            world::Entity darkened;
            darkened.material.maps.base_color = "c.png";
            darkened.material.maps.shade = layered;
            const world::EntityId kept = saved.add(darkened);
            world::Scene loaded;
            GIANT_CHECK(!world::load_scene(world::save_scene(saved), loaded) && loaded.find(kept) != nullptr &&
                        loaded.find(kept)->material.maps.shade == layered && loaded.find(kept)->material.maps.shade.overlay_multiplies);
            GIANT_CHECK(maps_json(darkened.material.maps)["shade"]["overlay_multiplies"] == true);
            // Of no strength, how it would blend says nothing (beside something that is drawn).
            other.brightness[0] = layered.brightness[0] = 0.5f;
            other.overlay_strength = layered.overlay_strength = 0.0f;
            GIANT_CHECK(!other.empty() && other.drawn() == layered.drawn() && !other.drawn().overlay_multiplies && !layered.drawn().overlay_multiplies);
            layered.brightness[0] = 1.0f;
            layered.overlay.clear();
            layered.overlay_strength = 0.5f;
        }
        layered.overlay_multiplies = false;
        layered.overlay_strength = 0.0f; // (none of it: as painted, and nothing to cook)
        GIANT_CHECK(layered.empty() && !layered.kept());
        layered.overlay = "x";
        GIANT_CHECK(layered.empty() && layered.kept());
    }
    // A second normal map added to the first: its slopes times the strength, the length put right.
    {
        const auto normal_of = [](float x, float y) {
            const float z = std::sqrt(1.0f - x * x - y * y);
            return std::array<u8, 4>{static_cast<u8>(x * 127.5f + 128.0f), static_cast<u8>(y * 127.5f + 128.0f), static_cast<u8>(z * 127.5f + 128.0f), 255};
        };
        texture::Image first = flat(2, 2, normal_of(0.3f, 0.0f));
        const texture::Image second = flat(1, 1, normal_of(0.0f, 0.4f));
        TextureLibrary::add_normals(first, second, 0.5f);
        // (0.3, 0.2, z) made a unit: z = sqrt(0.91) * (1 + (sqrt(0.84) - 1) * 0.5).
        const float z = std::sqrt(0.91f) * (1.0f + (std::sqrt(0.84f) - 1.0f) * 0.5f);
        const float length = std::sqrt(0.09f + 0.04f + z * z);
        for (usize i = 0; i < 4; ++i) {
            GIANT_CHECK(std::abs(int{first.rgba[i * 4]} - static_cast<int>(0.3f / length * 127.5f + 128.0f)) <= 1 &&
                        std::abs(int{first.rgba[i * 4 + 1]} - static_cast<int>(0.2f / length * 127.5f + 128.0f)) <= 1 &&
                        std::abs(int{first.rgba[i * 4 + 2]} - static_cast<int>(z / length * 127.5f + 128.0f)) <= 1);
        }
        // Texels that are no direction (the white outside a map's islands), in either: left alone.
        texture::Image white = flat(2, 2, {255, 255, 255, 255});
        TextureLibrary::add_normals(white, second, 1.0f);
        GIANT_CHECK(white.rgba[0] == 255 && white.rgba[1] == 255 && white.rgba[2] == 255);
        texture::Image kept = flat(2, 2, normal_of(0.3f, 0.0f));
        const texture::Image as_was = kept;
        TextureLibrary::add_normals(kept, flat(1, 1, {255, 255, 255, 255}), 1.0f);
        GIANT_CHECK(kept.rgba == as_was.rgba);
        // A flat second map, or none of it: as it was. Odd ones: nothing read past an end.
        texture::Image same = flat(2, 2, normal_of(0.3f, 0.0f));
        const texture::Image before = same;
        TextureLibrary::add_normals(same, second, 0.0f);
        TextureLibrary::add_normals(same, second, std::nanf(""));
        GIANT_CHECK(same.rgba == before.rgba);
        TextureLibrary::add_normals(same, flat(3, 1, {128, 128, 255, 255}), 2.0f);
        for (usize i = 0; i < same.rgba.size(); ++i) GIANT_CHECK(std::abs(int{same.rgba[i]} - int{before.rgba[i]}) <= 1);
        texture::Image short_one = flat(3, 5, {255, 255, 255, 255});
        short_one.rgba.resize(7);
        TextureLibrary::add_normals(same, short_one, 1e9f);
        TextureLibrary::add_normals(short_one, second, 1.0f);
        GIANT_CHECK(short_one.rgba.size() == 7);
    }
    // Odd numbers and images cut short: in range, nothing read past an end.
    world::ColourShade odd;
    odd.front = std::nanf(""), odd.back = -3.0f, odd.brightness[0] = 1e9f, odd.saturation[1] = -1e9f, odd.gradient_channel = 99;
    odd.hollow_power[2] = std::nanf(""), odd.hollow_power[0] = 1e9f;
    texture::Image cut = flat(3, 5, {255, 255, 255, 255});
    cut.rgba.resize(7);
    const texture::Image all = flat(3, 5, {9, 9, 9, 9});
    for (const texture::Image* image : {&all, static_cast<const texture::Image*>(&cut)}) {
        out = flat(7, 3, {200, 120, 90, 77});
        TextureLibrary::pack_shade(out, odd, image, image, image);
        GIANT_CHECK(out.rgba.size() == 7u * 3 * 4 && out.rgba[3] == 77);
    }
    texture::Image none;
    TextureLibrary::pack_shade(none, shade, &gradient, &kinds, &hollows);
    GIANT_CHECK(none.rgba.empty());

    // Through the library: a texture of its own by its shade, cooked again when a number or an image
    // changes; the same map without one as before.
    const std::filesystem::path dir = fresh_dir("giant_texture_shade");
    world::MaterialMaps maps;
    maps.base_color = write_png(dir / "teeth.png", 16, 16, 200, 120, 90);
    TextureLibrary textures(nullptr, dir / "cache");
    const TextureLibrary::Ref bare = textures.request(maps)[0];
    world::MaterialMaps shaded = maps;
    shaded.shade = shade;
    shaded.shade.kinds = write_png(dir / "gums.png", 8, 8, 0, 255, 0);
    shaded.shade.gradient = write_png(dir / "grad.png", 4, 4, 255, 128, 0);
    const TextureLibrary::Ref teeth = textures.request(shaded)[0];
    GIANT_CHECK(teeth != bare && textures.request(shaded)[0] == teeth && textures.request(maps)[0] == bare);
    world::MaterialMaps other = shaded;
    other.shade.back = 0.25f;
    GIANT_CHECK(textures.request(other)[0] != teeth);
    textures.finish();
    const TextureLibrary::Entry* entry = textures.entry(teeth);
    GIANT_CHECK(entry != nullptr && entry->status == TextureLibrary::Status::ready && entry->warning.empty());
    // (Its average colour is the shaded one's: the cook saw the shade.)
    const std::array<int, 3> want = expect(paint, 1.2, 0.66, light);
    const TextureLibrary::Entry* plain_entry = textures.entry(bare);
    GIANT_CHECK(plain_entry != nullptr && plain_entry->status == TextureLibrary::Status::ready);
    if (entry != nullptr && plain_entry != nullptr) {
        GIANT_CHECK(entry->summary.average[0].x < plain_entry->summary.average[0].x * 0.95f);
        GIANT_CHECK(std::abs(entry->summary.average[0].x - static_cast<float>(to_linear(want[0] / 255.0))) < 0.02f);
    }
    const std::filesystem::path before = textures.cache_file(entry->key);
    GIANT_CHECK(before != textures.cache_file(textures.entry(bare)->key));
    write_png(dir / "grad.png", 8, 8, 9, 9, 9);
    GIANT_CHECK(textures.cache_file(textures.entry(teeth)->key) != before);
    // A second normal map: a normal texture of its own by it and its strength; none of it, the
    // plain one; a missing one left out and said.
    {
        world::MaterialMaps bumpy;
        bumpy.normal = write_png(dir / "normal.png", 16, 16, 128, 128, 255);
        const TextureLibrary::Ref one = textures.request(bumpy)[1];
        bumpy.normal_second = write_png(dir / "blend.png", 8, 8, 160, 128, 250);
        const TextureLibrary::Ref two = textures.request(bumpy)[1];
        GIANT_CHECK(two != one && textures.request(bumpy)[1] == two);
        bumpy.normal_second_strength = 0.5f;
        const TextureLibrary::Ref half = textures.request(bumpy)[1];
        GIANT_CHECK(half != two && half != one);
        bumpy.normal_second_strength = 0.0f;
        GIANT_CHECK(textures.request(bumpy)[1] == one);
        bumpy.normal_second_strength = 1.0f;
        bumpy.normal_second = (dir / "gone_normal.png").generic_string();
        const TextureLibrary::Ref lost = textures.request(bumpy)[1];
        textures.finish();
        GIANT_CHECK(textures.entry(two)->status == TextureLibrary::Status::ready && textures.entry(two)->warning.empty());
        GIANT_CHECK(textures.entry(lost)->status == TextureLibrary::Status::ready &&
                    textures.entry(lost)->warning.find("gone_normal.png") != std::string::npos);
    }
    // Shades drawn alike are one texture: a back with no gradient, a second kind with no image,
    // an overlay of no strength and a second normal map's strength with no map say nothing.
    {
        world::MaterialMaps idle = maps;
        idle.shade.overlay = shaded.shade.kinds;
        idle.shade.back = 0.3f;
        idle.shade.brightness[1] = 0.2f;
        idle.shade.hollow_power[1] = 3.0f;
        idle.normal_second_strength = 0.5f;
        GIANT_CHECK(idle.shade.kept() && textures.request(idle)[0] == bare && textures.request(idle)[1] == textures.request(maps)[1]);
        world::MaterialMaps level = shaded;
        level.shade.back = level.shade.front; // (a gradient between two alike: none)
        world::MaterialMaps no_gradient = level;
        no_gradient.shade.gradient.clear();
        no_gradient.shade.gradient_channel = 0;
        GIANT_CHECK(textures.request(level)[0] == textures.request(no_gradient)[0] && textures.request(level)[0] != teeth);
        world::MaterialMaps minus = shaded;
        minus.shade.hollow_power[0] = -0.0f; // (-0 is 0: the same texture, found again)
        GIANT_CHECK(textures.request(minus)[0] == teeth);
    }
    // A missing image leaves its part out and says so.
    other.shade.kinds = (dir / "gone.png").generic_string();
    const TextureLibrary::Ref lacking = textures.request(other)[0];
    textures.finish();
    GIANT_CHECK(textures.entry(lacking)->status == TextureLibrary::Status::ready &&
                textures.entry(lacking)->warning.find("gone.png") != std::string::npos);
    // Set, read back and kept as set_entity takes it; a missing file refused by its name.
    world::MaterialMaps set;
    Json given = Json::object();
    given["base_color"] = maps.base_color;
    given["shade"] = maps_json(shaded)["shade"];
    GIANT_CHECK(apply_maps(given, set).empty() && set.shade == shaded.shade);
    Json part = Json::object();
    part["shade"]["hollow_blue"] = 3.5;
    GIANT_CHECK(apply_maps(part, set).empty() && set.shade.hollow_power[1] == 3.5f && set.shade.kinds == shaded.shade.kinds);
    Json bad = Json::object();
    bad["shade"]["hollows"] = (dir / "gone.png").generic_string();
    GIANT_CHECK(apply_maps(bad, set).starts_with("maps.shade.hollows: no file"));
    // Saved with the scene and read back.
    world::Scene scene;
    world::Entity e;
    e.material.maps = shaded;
    e.material.maps.shade.hollows = shaded.shade.kinds;
    e.material.maps.shade.hollow_power[2] = 1.25f;
    e.material.maps.shade.overlay = shaded.shade.kinds;
    e.material.maps.shade.overlay_strength = 0.75f;
    e.material.maps.normal = shaded.shade.kinds;
    e.material.maps.normal_second = shaded.shade.gradient;
    e.material.maps.normal_second_strength = 0.5f;
    const world::EntityId id = scene.add(e);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(scene), loaded));
    const world::Entity* back = loaded.find(id);
    GIANT_CHECK(back != nullptr && back->material.maps.shade == e.material.maps.shade &&
                back->material.maps.normal_second == e.material.maps.normal_second && back->material.maps.normal_second_strength == 0.5f);
    // (With no image named, as an import whose images were missing leaves it: every number still.)
    {
        world::Scene bare_scene;
        world::Entity plain_teeth;
        plain_teeth.material.maps.base_color = maps.base_color;
        plain_teeth.material.maps.shade.brightness[0] = 0.66f;
        plain_teeth.material.maps.shade.brightness[1] = 0.66f;
        plain_teeth.material.maps.shade.front = plain_teeth.material.maps.shade.back = 1.5f;
        plain_teeth.material.maps.shade.gradient_channel = 1;
        plain_teeth.material.maps.shade.hollow_power[0] = 2.0f;
        plain_teeth.material.maps.normal_second_strength = 0.5f;
        const world::EntityId plain_id = bare_scene.add(plain_teeth);
        world::Scene read_back;
        GIANT_CHECK(!world::load_scene(world::save_scene(bare_scene), read_back));
        GIANT_CHECK(read_back.find(plain_id) != nullptr && read_back.find(plain_id)->material.maps == plain_teeth.material.maps);
        world::MaterialMaps through_json;
        GIANT_CHECK(apply_maps(maps_json(plain_teeth.material.maps), through_json).empty() && through_json == plain_teeth.material.maps);
    }
    // (And as set_entity reads the whole of it back.)
    world::MaterialMaps again;
    GIANT_CHECK(apply_maps(maps_json(e.material.maps), again).empty() && again.shade == e.material.maps.shade &&
                again.normal_second == e.material.maps.normal_second && again.normal_second_strength == 0.5f);
}

GIANT_TEST("textures: grey roughness and metalness images cook as one; an opacity image becomes the colour's alpha") {
    // Packed by hand: roughness to green, metalness to blue (read where the texel lies when the sizes differ).
    texture::Image rough;
    rough.width = 4;
    rough.height = 2;
    rough.rgba.assign(4 * 2 * 4, 0);
    for (usize i = 0; i < 8; ++i) rough.rgba[i * 4] = static_cast<u8>(i * 30);
    texture::Image metal;
    metal.width = 2;
    metal.height = 1;
    metal.rgba = {0, 9, 9, 9, 200, 9, 9, 9};
    texture::Image packed = rough;
    TextureLibrary::pack_grey(packed, false, &metal, true);
    for (usize i = 0; i < 8; ++i) GIANT_CHECK(packed.rgba[i * 4] == 255 && packed.rgba[i * 4 + 1] == i * 30 && packed.rgba[i * 4 + 3] == 255);
    GIANT_CHECK(packed.rgba[2] == 0 && packed.rgba[3 * 4 + 2] == 200 && packed.rgba[1 * 4 + 2] > 0 && packed.rgba[1 * 4 + 2] < 200);
    GIANT_CHECK(packed.rgba[4 * 4 + 2] == 0 && packed.rgba[7 * 4 + 2] == 200);
    // No metalness image: the material's value rules (all 1); one named that could not be had: no metal.
    packed = rough;
    TextureLibrary::pack_grey(packed, false, nullptr, false);
    GIANT_CHECK(packed.rgba[2] == 255 && packed.rgba[5 * 4 + 1] == 150);
    packed = rough;
    TextureLibrary::pack_grey(packed, false, nullptr, true);
    GIANT_CHECK(packed.rgba[2] == 0);
    // A ground layer's occlusion: beside the roughness (in metal's place), or alone with full roughness;
    // one named that could not be had: open.
    packed = rough;
    TextureLibrary::pack_grey(packed, false, nullptr, false);
    TextureLibrary::pack_occlusion(packed, &metal, true);
    GIANT_CHECK(packed.rgba[0] == 255 && packed.rgba[5 * 4 + 1] == 150 && packed.rgba[2] == 0 && packed.rgba[3 * 4 + 2] == 200);
    TextureLibrary::pack_occlusion(packed, nullptr, true);
    GIANT_CHECK(packed.rgba[2] == 255 && packed.rgba[5 * 4 + 1] == 150);
    packed = rough;
    TextureLibrary::pack_occlusion(packed, nullptr);
    GIANT_CHECK(packed.rgba[3 * 4] == 255 && packed.rgba[3 * 4 + 1] == 255 && packed.rgba[3 * 4 + 2] == 90);
    // A metalness image alone: roughness all 1.
    packed = rough;
    TextureLibrary::pack_grey(packed, true, nullptr, false);
    GIANT_CHECK(packed.rgba[3 * 4 + 1] == 255 && packed.rgba[3 * 4 + 2] == 90);
    // Opacity times the colour's own alpha.
    texture::Image color = rough;
    for (usize i = 0; i < 8; ++i) color.rgba[i * 4 + 3] = 200;
    TextureLibrary::take_opacity(color, metal);
    GIANT_CHECK(color.rgba[3] == 0 && color.rgba[3 * 4 + 3] == 157 && color.rgba[3 * 4] == 90);
    // Or another image's alpha (a flow map weighted by its colour map's).
    texture::Image flow = rough;
    for (usize i = 0; i < 8; ++i) flow.rgba[i * 4 + 3] = 255;
    texture::Image covered = rough;
    for (usize i = 0; i < 8; ++i) covered.rgba[i * 4 + 3] = i < 4 ? u8{0} : u8{255};
    TextureLibrary::take_coverage(flow, covered, true);
    GIANT_CHECK(flow.rgba[3] == 0 && flow.rgba[5 * 4 + 3] == 255 && flow.rgba[5 * 4] == rough.rgba[5 * 4]);

    // Through the library: a material's maps ask for one texture of the two images.
    const std::filesystem::path dir = fresh_dir("giant_texture_grey");
    world::MaterialMaps maps;
    maps.roughness = write_png(dir / "rough.png", 16, 16, 128, 128, 128);
    maps.metallic = write_png(dir / "metal.png", 8, 8, 255, 255, 255);
    maps.base_color = write_png(dir / "colour.png", 16, 16, 200, 100, 50);
    maps.opacity = write_png(dir / "holes.png", 16, 16, 0, 0, 0);
    TextureLibrary textures(nullptr, dir / "cache");
    const TextureLibrary::MaterialRefs refs = textures.request(maps);
    GIANT_CHECK(refs[0] != TextureLibrary::k_no_ref && refs[2] != TextureLibrary::k_no_ref && refs[1] == TextureLibrary::k_no_ref);
    GIANT_CHECK(textures.request(maps) == refs);
    textures.finish();
    const TextureLibrary::Entry* surface = textures.entry(refs[2]);
    GIANT_CHECK(surface != nullptr && surface->status == TextureLibrary::Status::ready && surface->warning.empty());
    GIANT_CHECK(surface->key.grey == 1 && surface->key.second == maps.metallic && surface->width == 16);
    // Its roughness's plain mean is measured (what a dry road goes by); a colour has none.
    GIANT_CHECK(std::abs(surface->roughness_mean - 128.0f / 255.0f) < 0.02f && textures.entry(refs[0])->roughness_mean < 0.0f);
    // The colour with its opacity image: nothing of it is there (the image is black).
    const TextureLibrary::Entry* color_entry = textures.entry(refs[0]);
    GIANT_CHECK(color_entry != nullptr && color_entry->status == TextureLibrary::Status::ready);
    GIANT_CHECK(color_entry->summary.coverage[8] < 0.01f);
    // (Another cache file than the colour alone has; a key with no second image is named as before.)
    GIANT_CHECK(textures.cache_file(color_entry->key) !=
                textures.cache_file(TextureLibrary::Key{maps.base_color, TextureLibrary::Slot::base_color}));
    // Images of no size or cut short are left as they are.
    texture::Image none;
    TextureLibrary::pack_grey(none, false, nullptr, false);
    texture::Image cut = rough;
    cut.rgba.resize(5);
    TextureLibrary::take_opacity(cut, metal);
    TextureLibrary::take_opacity(color, none);
    GIANT_CHECK(none.rgba.empty() && cut.rgba.size() == 5 && color.rgba[3 * 4 + 3] == 157);
    // Without it, all of it; and that is another texture.
    world::MaterialMaps solid = maps;
    solid.opacity.clear();
    const TextureLibrary::MaterialRefs plain = textures.request(solid);
    textures.finish();
    GIANT_CHECK(plain[0] != refs[0] && plain[2] == refs[2] && textures.entry(plain[0])->summary.coverage[8] > 0.99f);
    // A packed image wins over the two; a metalness image alone is taken; one that is missing is said.
    world::MaterialMaps both = maps;
    both.roughness_metal = write_png(dir / "orm.png", 16, 16, 255, 128, 0);
    const TextureLibrary::Ref packed_ref = textures.request(both)[2];
    world::MaterialMaps metal_only;
    metal_only.metallic = maps.metallic;
    const TextureLibrary::Ref metal_ref = textures.request(metal_only)[2];
    world::MaterialMaps gone = maps;
    gone.metallic = (dir / "gone.png").generic_string();
    const TextureLibrary::Ref gone_ref = textures.request(gone)[2];
    textures.finish();
    GIANT_CHECK(packed_ref != refs[2] && textures.entry(packed_ref)->key.grey == 0);
    GIANT_CHECK(metal_ref != TextureLibrary::k_no_ref && textures.entry(metal_ref)->key.grey == 2 &&
                textures.entry(metal_ref)->status == TextureLibrary::Status::ready);
    GIANT_CHECK(textures.entry(gone_ref)->status == TextureLibrary::Status::ready &&
                textures.entry(gone_ref)->warning.find("gone.png") != std::string::npos);
}

GIANT_TEST("textures: what broken things show inside: every image repeats without a seam, is not flat, and tints no colour") {
    for (const char* what : {"concrete", "brick", "stone", "plaster", "wood", "wood_across"}) {
        for (const bool normal : {false, true}) {
            const std::string path = std::string("@image/broken_") + what + (normal ? "_normal" : "");
            texture::Image image;
            GIANT_CHECK(TextureLibrary::built_in_image_there(path) && TextureLibrary::built_in_image(path, image));
            GIANT_CHECK(image.width == 1024 && image.height == 1024 && image.rgba.size() == 1024u * 1024u * 4u);
            if (image.rgba.size() != 1024u * 1024u * 4u) continue;
            // (A normal of wood leans across the grain alone: red one way it lies, green the other.)
            const usize channel = normal && std::string_view(what) == "wood" ? 0 : 1;
            const auto green = [&](u32 x, u32 y) { return static_cast<int>(image.rgba[(usize{y} * 1024 + x) * 4 + channel]); };
            // Its edges meet as well as any two rows and columns inside it do.
            double across = 0.0, along = 0.0, inside_x = 0.0, inside_y = 0.0, mean = 0.0, square = 0.0;
            for (u32 k = 0; k < 1024; ++k) {
                across += std::abs(green(1023, k) - green(0, k));
                along += std::abs(green(k, 1023) - green(k, 0));
                for (u32 at = 100; at < 1000; at += 100) {
                    inside_x += std::abs(green(at, k) - green(at + 1, k)) / 9.0;
                    inside_y += std::abs(green(k, at) - green(k, at + 1)) / 9.0;
                }
                for (u32 x = 0; x < 1024; x += 8) {
                    mean += green(x, k) / (128.0 * 1024.0);
                    square += green(x, k) * static_cast<double>(green(x, k)) / (128.0 * 1024.0);
                }
            }
            const double spread = std::sqrt(std::max(square - mean * mean, 0.0));
            std::printf("  %s: seams %.1f and %.1f of %.1f and %.1f, mean %.0f, spread %.1f\n", path.c_str(), across / 1024.0, along / 1024.0,
                        inside_x / 1024.0, inside_y / 1024.0, mean, spread);
            GIANT_CHECK(across < 2.0 * inside_x + 2048.0 && along < 2.0 * inside_y + 2048.0 && spread > 2.5);
            if (normal) GIANT_CHECK(mean > 118.0 && mean < 137.0); // (it leans no way)
        }
    }
    texture::Image image;
    for (const char* none : {"@image/broken_", "@image/broken_glass", "@image/broken_brick_", "broken_brick", "@image/broken_brick_normal_normal"}) {
        GIANT_CHECK(!TextureLibrary::built_in_image_there(none) && !TextureLibrary::built_in_image(none, image));
    }
}
