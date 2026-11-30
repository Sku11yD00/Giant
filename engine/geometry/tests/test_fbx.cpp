#include "giant/geometry/fbx.h"

#include "fbx_test_files.h"
#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::geometry;
using namespace giant::geometry::testing;

namespace {

bool close3(const Vec3& a, const Vec3& b, float tolerance = 1e-4f) {
    return std::fabs(a.x - b.x) < tolerance && std::fabs(a.y - b.y) < tolerance && std::fabs(a.z - b.z) < tolerance;
}

std::span<const u8> bytes_of(const std::string& text) {
    return {reinterpret_cast<const u8*>(text.data()), text.size()};
}

// The vertex of `mesh` at `at` (~0u: none).
u32 vertex_at(const TriangleMesh& mesh, const Vec3& at) {
    for (u32 i = 0; i < mesh.vertices.size(); ++i) {
        if (close3(mesh.vertices[i].position, at)) return i;
    }
    return ~0u;
}

bool warned(const ImportResult& r, const char* part) {
    return std::any_of(r.warnings.begin(), r.warnings.end(), [part](const std::string& w) { return w.find(part) != std::string::npos; });
}

} // namespace

GIANT_TEST("fbx: a skinned strip in centimetres with Z up is read in metres with Y up, on its skeleton") {
    const ImportResult r = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.skinned.has_value() && r.has_uvs);
    if (!r.ok() || !r.skinned) return;
    const SkinnedImport& s = *r.skinned;
    const TriangleMesh& mesh = s.mesh.mesh;
    GIANT_CHECK(mesh.vertices.size() == 6 && mesh.indices.size() == 12 && r.mesh.vertices.size() == 6);
    // 200 cm along X and 50 cm up Z: 2 m along X, half a metre up Y, facing +Z.
    const u32 corners[6] = {vertex_at(mesh, {0, 0, 0}),    vertex_at(mesh, {1, 0, 0}),    vertex_at(mesh, {2, 0, 0}),
                            vertex_at(mesh, {0, 0.5f, 0}), vertex_at(mesh, {1, 0.5f, 0}), vertex_at(mesh, {2, 0.5f, 0})};
    for (const u32 c : corners) GIANT_CHECK(c != ~0u);
    if (std::any_of(std::begin(corners), std::end(corners), [](u32 c) { return c == ~0u; })) return;
    for (const Vertex& v : mesh.vertices) GIANT_CHECK(close3(v.normal, {0, 0, 1}));
    for (usize t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const Vec3 a = mesh.vertices[mesh.indices[t]].position, b = mesh.vertices[mesh.indices[t + 1]].position,
                   c = mesh.vertices[mesh.indices[t + 2]].position;
        GIANT_CHECK(cross(b - a, c - a).z > 0.0f); // (wound to face the way its normals do)
    }
    // FBX's v runs up, the engine's down.
    GIANT_CHECK(std::fabs(mesh.vertices[corners[5]].uv.u - 1.0f) < 1e-5f && std::fabs(mesh.vertices[corners[5]].uv.v) < 1e-5f);
    GIANT_CHECK(std::fabs(mesh.vertices[corners[0]].uv.u) < 1e-5f && std::fabs(mesh.vertices[corners[0]].uv.v - 1.0f) < 1e-5f);

    // Two joints, the tip a metre along X under the root.
    GIANT_CHECK(s.skeleton.size() == 2 && anim::validate(s.skeleton).empty());
    if (s.skeleton.size() != 2) return;
    GIANT_CHECK(s.skeleton.names[0] == "Root" && s.skeleton.names[1] == "Tip" && s.skeleton.parents[0] == -1 && s.skeleton.parents[1] == 0);
    GIANT_CHECK(close3(s.skeleton.rest[1].translation, {1, 0, 0}));
    const auto weight_of = [&s](u32 vertex, u16 joint) {
        int sum = 0;
        for (usize k = 0; k < 4; ++k) sum += s.mesh.weights[vertex].joints[k] == joint ? s.mesh.weights[vertex].weights[k] : 0;
        return sum;
    };
    GIANT_CHECK(weight_of(corners[0], 0) == 255 && weight_of(corners[3], 0) == 255);
    GIANT_CHECK(weight_of(corners[2], 1) == 255 && weight_of(corners[5], 1) == 255);
    GIANT_CHECK(std::abs(weight_of(corners[1], 0) - 127) <= 1 && weight_of(corners[1], 0) + weight_of(corners[1], 1) == 255);

    // "Wave" turns the tip 90 degrees about the file's Y (the engine's -Z): the far end swings from
    // (2, 0, 0) down to (1, -1, 0), the root's end stays.
    GIANT_CHECK(s.clips.size() == 2);
    const auto clip = std::find_if(s.clips.begin(), s.clips.end(), [](const anim::Clip& c) { return c.name == "Wave"; });
    GIANT_CHECK(clip != s.clips.end());
    if (clip == s.clips.end()) return;
    GIANT_CHECK(std::fabs(clip->duration - 1.0f) < 1e-3f && anim::validate(*clip, s.skeleton, s.mesh.morphs.size()).empty());
    std::vector<anim::JointTransform> local(2);
    std::vector<Mat4> model(2), skin(2);
    const auto posed = [&](float time, u32 vertex) {
        anim::sample(s.skeleton, *clip, time, local);
        anim::model_matrices(s.skeleton, local, model);
        anim::skin_matrices(s.skeleton, model, skin);
        return anim::skin_point(skin, s.mesh.weights[vertex].joints, s.mesh.weights[vertex].weights, mesh.vertices[vertex].position);
    };
    GIANT_CHECK(close3(posed(0.0f, corners[2]), {2, 0, 0}, 1e-3f));
    GIANT_CHECK(close3(posed(1.0f, corners[2]), {1, -1, 0}, 1e-3f));
    const float half = std::sqrt(0.5f);
    GIANT_CHECK(close3(posed(0.5f, corners[2]), {1 + half, -half, 0}, 2e-2f)); // (sampled keys, blended straight)
    GIANT_CHECK(close3(posed(1.0f, corners[0]), {0, 0, 0}, 1e-4f));
}

GIANT_TEST("fbx: blend shapes become morph targets with the surface's turn, and their weights' curves morph channels") {
    const ImportResult r = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    GIANT_CHECK(r.ok() && r.skinned.has_value());
    if (!r.ok() || !r.skinned) return;
    const SkinnedImport& s = *r.skinned;
    GIANT_CHECK(s.mesh.morphs.size() == 1);
    if (s.mesh.morphs.size() != 1) return;
    const MorphTarget& smile = s.mesh.morphs[0];
    // Named by its shape, not its channel ("Face.Smile"); at rest it weighs nothing.
    GIANT_CHECK(smile.name == "Smile" && smile.weight == 0.0f);
    const u32 moved = vertex_at(s.mesh.mesh, {2, 0.5f, 0});
    const u32 shared = vertex_at(s.mesh.mesh, {1, 0.5f, 0});
    const u32 still = vertex_at(s.mesh.mesh, {0, 0.5f, 0});
    // 20 cm toward the viewer (the file's -Y) is 0.2 m along +Z. Its quad's four corners turn (the
    // normals lean away from the raised corner, toward -X and -Y), the other quad's own two do not.
    GIANT_CHECK(smile.deltas.size() == 4);
    for (const MorphDelta& d : smile.deltas) {
        GIANT_CHECK(d.vertex != still);
        GIANT_CHECK(close3(d.position, d.vertex == moved ? Vec3{0, 0, 0.2f} : Vec3{0, 0, 0}, 1e-5f));
        GIANT_CHECK(d.normal.x < -0.02f && d.normal.y < -0.04f && std::fabs(d.normal.z) < 0.1f);
    }
    const auto turn_of = [&smile](u32 vertex) {
        for (const MorphDelta& d : smile.deltas) {
            if (d.vertex == vertex) return length(d.normal);
        }
        return 0.0f;
    };
    // (A vertex the flat quad shares turns less than one all the bent quad's.)
    GIANT_CHECK(turn_of(moved) > turn_of(shared) * 1.5f && turn_of(shared) > 0.05f);

    // "Grin" moves no bone: a clip of the one morph channel, the weight in hundredths made 0 to 1.
    const auto clip = std::find_if(s.clips.begin(), s.clips.end(), [](const anim::Clip& c) { return c.name == "Grin"; });
    GIANT_CHECK(clip != s.clips.end());
    if (clip == s.clips.end()) return;
    GIANT_CHECK(clip->channels.size() == 1 && std::fabs(clip->duration - 1.0f) < 1e-3f && anim::validate(*clip, s.skeleton, 1).empty());
    if (clip->channels.size() != 1) return;
    GIANT_CHECK(clip->channels[0].path == anim::Path::morph && clip->channels[0].joint == 0);
    float weights[1] = {0.25f};
    anim::sample_morphs(*clip, 0.5f, weights);
    GIANT_CHECK(std::fabs(weights[0] - 0.5f) < 1e-3f);
    anim::sample_morphs(*clip, 1.0f, weights);
    GIANT_CHECK(std::fabs(weights[0] - 1.0f) < 1e-4f);
    // "Wave" moves bones only.
    for (const anim::Clip& c : s.clips) {
        if (c.name != "Wave") continue;
        for (const anim::Channel& channel : c.channels) GIANT_CHECK(channel.path != anim::Path::morph);
    }
}

GIANT_TEST("fbx: a material's maps are the image files in the FBX's folder, never outside it") {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_fbx_materials";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "textures");
    { std::ofstream(dir / "hero.fbx", std::ios::binary) << skinned_strip_fbx(); }
    // No images there yet: the maps are left out, said once each, and the colour is the file's.
    ImportResult r = import_fbx_file(dir / "hero.fbx");
    GIANT_CHECK(r.ok() && r.materials.size() == 1);
    if (!r.ok() || r.materials.size() != 1) return;
    GIANT_CHECK(r.materials[0].name == "Std_Skin_Body" && r.materials[0].triangles == 4);
    GIANT_CHECK(r.materials[0].base_color_image.empty() && r.materials[0].normal_image.empty());
    GIANT_CHECK(close3(r.materials[0].base_color, {0.5f, 0.25f, 1.0f}) && !r.materials[0].cut_out);
    GIANT_CHECK(warned(r, "skin colour.png") && warned(r, "skin_normal.png"));
    GIANT_CHECK(r.triangle_materials.size() == 4 && r.triangle_materials[0] == 0);

    // The colour map by the file's relative name (its backslashes turned); the normal map, named
    // in a folder beside the FBX's ("..\Elsewhere"), only by its name in the FBX's own.
    { std::ofstream(dir / "textures" / "skin colour.png", std::ios::binary) << "png"; }
    { std::ofstream(dir / "skin_normal.png", std::ios::binary) << "png"; }
    r = import_fbx_file(dir / "hero.fbx");
    GIANT_CHECK(r.ok() && r.materials.size() == 1);
    if (!r.ok() || r.materials.size() != 1) return;
    GIANT_CHECK(r.materials[0].base_color_image.path == "textures/skin colour.png" && r.materials[0].base_color_image.embedded < 0);
    GIANT_CHECK(r.materials[0].normal_image.path == "skin_normal.png");
    GIANT_CHECK(close3(r.materials[0].base_color, {1, 1, 1})); // (the map is the colour)
    GIANT_CHECK(!warned(r, "left out"));
    // In "textures", or "<file>.fbm", when the file only names it somewhere else.
    std::filesystem::rename(dir / "skin_normal.png", dir / "textures" / "skin_normal.png");
    r = import_fbx_file(dir / "hero.fbx");
    GIANT_CHECK(r.ok() && r.materials.size() == 1 && r.materials[0].normal_image.path == "textures/skin_normal.png");
    std::filesystem::create_directories(dir / "hero.fbm");
    std::filesystem::rename(dir / "textures" / "skin_normal.png", dir / "hero.fbm" / "skin_normal.png");
    r = import_fbx_file(dir / "hero.fbx");
    GIANT_CHECK(r.ok() && r.materials.size() == 1 && r.materials[0].normal_image.path == "hero.fbm/skin_normal.png");
    // From memory nothing is looked for: the names are listed as they can be.
    r = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    GIANT_CHECK(r.ok() && r.materials.size() == 1 && r.materials[0].base_color_image.path == "textures/skin colour.png" &&
                r.materials[0].normal_image.path == "skin_normal.png");
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("fbx: a file with no skin is one mesh in metres; what is not FBX is refused") {
    // The skin unhooked from the mesh: the strip as it stands, no skeleton, its shapes skipped.
    const std::string plain = fbx_with(skinned_strip_fbx(), "C: \"OO\",300,100", "");
    const ImportResult r = import_fbx_memory(bytes_of(plain));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && !r.skinned.has_value() && r.mesh.vertices.size() == 6 && r.mesh.indices.size() == 12);
    GIANT_CHECK(vertex_at(r.mesh, {2, 0.5f, 0}) != ~0u && vertex_at(r.mesh, {0, 0, 0}) != ~0u);
    for (const Vertex& v : r.mesh.vertices) GIANT_CHECK(close3(v.normal, {0, 0, 1}));

    const std::string junk = "not an fbx at all";
    ImportResult bad = import_fbx_memory(bytes_of(junk));
    GIANT_CHECK(!bad.ok() && bad.error.find("FBX") != std::string::npos);
    bad = import_fbx_memory({});
    GIANT_CHECK(!bad.ok());
    // Cut short: refused or read as far as it goes, never a crash.
    const std::string whole = skinned_strip_fbx();
    for (const usize size : {whole.size() / 4, whole.size() / 2, whole.size() - 40}) {
        const ImportResult cut = import_fbx_memory(bytes_of(whole.substr(0, size)));
        GIANT_CHECK(!cut.ok() || !cut.mesh.indices.empty());
    }
    GIANT_CHECK(!import_fbx_file(std::filesystem::temp_directory_path() / "giant_no_such_file.fbx").ok());
    GIANT_CHECK(is_fbx_path("people/Hero.FBX") && is_fbx_path("a.fbx") && !is_fbx_path("a.glb") && !is_fbx_path("fbx"));
}
