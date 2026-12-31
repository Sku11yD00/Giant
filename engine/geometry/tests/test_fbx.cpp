#include "giant/geometry/clusters.h"
#include "giant/geometry/fbx.h"
#include "giant/geometry/gltf.h"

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
    GIANT_CHECK(warned(r, "morph targets are imported for skinned meshes only"));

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

GIANT_TEST("fbx: a node above the skeleton's root is a joint too, so what moves it moves the character") {
    std::string text = fbx_with(skinned_strip_fbx(), "\tModel: 201,", "\tModel: 203, \"Model::Armature\", \"Null\" {\n\t\tVersion: 232\n\t}\n\tModel: 201,");
    text = fbx_with(text, "\tC: \"OO\",201,0", "\tC: \"OO\",203,0\n\tC: \"OO\",201,203");
    const ImportResult r = import_fbx_memory(bytes_of(text));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.skinned.has_value());
    if (!r.ok() || !r.skinned) return;
    const anim::Skeleton& skeleton = r.skinned->skeleton;
    GIANT_CHECK(skeleton.size() == 3 && anim::validate(skeleton).empty());
    if (skeleton.size() != 3) return;
    const auto joint = [&skeleton](const char* name) {
        const auto at = std::find(skeleton.names.begin(), skeleton.names.end(), name);
        return at == skeleton.names.end() ? -1 : static_cast<int>(at - skeleton.names.begin());
    };
    const int armature = joint("Armature"), root = joint("Root"), tip = joint("Tip");
    GIANT_CHECK(armature >= 0 && root >= 0 && tip >= 0);
    if (armature < 0 || root < 0 || tip < 0) return;
    GIANT_CHECK(skeleton.parents[static_cast<usize>(armature)] == -1 && skeleton.parents[static_cast<usize>(root)] == armature &&
                skeleton.parents[static_cast<usize>(tip)] == root);
    GIANT_CHECK(vertex_at(r.skinned->mesh.mesh, {2, 0.5f, 0}) != ~0u);
}

GIANT_TEST("fbx: a second mesh bound in another pose is set on the one skeleton where its bones put it") {
    // A second strip a metre higher, bound with Tip 150 cm along X (the first's was 100): its far
    // end, 50 cm past that Tip, rests 50 cm past the skeleton's, at 1.5 m.
    const std::string objects = R"fbx(	Geometry: 110, "Geometry::Coat", "Mesh" {
		Vertices: *18 {
			a: 0,0,100,100,0,100,200,0,100,0,0,150,100,0,150,200,0,150
		}
		PolygonVertexIndex: *8 {
			a: 0,1,4,-4,1,2,5,-5
		}
	}
	Model: 210, "Model::Coat", "Mesh" {
		Version: 232
	}
	Deformer: 320, "Deformer::CoatSkin", "Skin" {
		Version: 101
	}
	Deformer: 321, "SubDeformer::CoatRoot", "Cluster" {
		Version: 100
		Indexes: *2 {
			a: 0,3
		}
		Weights: *2 {
			a: 1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1
		}
	}
	Deformer: 322, "SubDeformer::CoatTip", "Cluster" {
		Version: 100
		Indexes: *4 {
			a: 1,4,2,5
		}
		Weights: *4 {
			a: 1,1,1,1
		}
		Transform: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,-150,0,0,1
		}
		TransformLink: *16 {
			a: 1,0,0,0,0,1,0,0,0,0,1,0,150,0,0,1
		}
	}
)fbx";
    const std::string links = "\tC: \"OO\",210,0\n\tC: \"OO\",110,210\n\tC: \"OO\",320,110\n\tC: \"OO\",321,320\n\tC: \"OO\",322,320\n"
                              "\tC: \"OO\",201,321\n\tC: \"OO\",202,322\n";
    std::string text = fbx_with(skinned_strip_fbx(), "\tModel: 200,", objects + "\tModel: 200,");
    text = fbx_with(text, "\tC: \"OO\",601,600", links + "\tC: \"OO\",601,600");
    const ImportResult r = import_fbx_memory(bytes_of(text));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.skinned.has_value());
    if (!r.ok() || !r.skinned) return;
    const SkinnedImport& s = *r.skinned;
    const TriangleMesh& mesh = s.mesh.mesh;
    GIANT_CHECK(s.skeleton.size() == 2 && mesh.vertices.size() == 12 && mesh.indices.size() == 24);
    // The first strip as before; the coat's Root end where it was, its Tip's vertices 50 cm back.
    GIANT_CHECK(vertex_at(mesh, {2, 0.5f, 0}) != ~0u && vertex_at(mesh, {0, 1, 0}) != ~0u && vertex_at(mesh, {0, 1.5f, 0}) != ~0u);
    GIANT_CHECK(vertex_at(mesh, {1.5f, 1, 0}) != ~0u && vertex_at(mesh, {1.5f, 1.5f, 0}) != ~0u && vertex_at(mesh, {0.5f, 1, 0}) != ~0u);
    GIANT_CHECK(vertex_at(mesh, {2, 1, 0}) == ~0u);
    // Skinned at rest it stays there (the skeleton's own bind, not the coat's).
    const u32 end = vertex_at(mesh, {1.5f, 1.5f, 0});
    if (end == ~0u || s.skeleton.size() != 2) return;
    std::vector<anim::JointTransform> local(s.skeleton.rest.begin(), s.skeleton.rest.end());
    std::vector<Mat4> model(2), skin(2);
    anim::model_matrices(s.skeleton, local, model);
    anim::skin_matrices(s.skeleton, model, skin);
    GIANT_CHECK(close3(anim::skin_point(skin, s.mesh.weights[end].joints, s.mesh.weights[end].weights, mesh.vertices[end].position),
                       {1.5f, 1.5f, 0}, 1e-4f));
}

GIANT_TEST("fbx: an opacity map of its own is handed on beside the colour map; a second uv set is said only when a map is on it") {
    // An opacity map in a file that is not the colour map's: the part is blended, the map named.
    std::string text = fbx_with(skinned_strip_fbx(), "\tAnimationStack: 600,",
                                "\tTexture: 502, \"Texture::Holes\", \"\" {\n\t\tType: \"TextureVideoClip\"\n\t\tVersion: 202\n"
                                "\t\tFileName: \"C:\\Art\\Hero\\textures\\holes.png\"\n\t\tRelativeFilename: \"textures\\holes.png\"\n\t}\n"
                                "\tAnimationStack: 600,");
    text = fbx_with(text, "\tC: \"OP\",501,400, \"NormalMap\"", "\tC: \"OP\",501,400, \"NormalMap\"\n\tC: \"OP\",502,400, \"TransparentColor\"");
    ImportResult r = import_fbx_memory(bytes_of(text));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.materials.size() == 1);
    if (!r.ok() || r.materials.size() != 1) return;
    GIANT_CHECK(r.materials[0].blended && r.materials[0].opacity_image.path == "textures/holes.png");
    GIANT_CHECK(r.materials[0].roughness_image.empty() && r.materials[0].metallic_image.empty());
    // The plain file: solid, no opacity map, nothing said of uv sets.
    r = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    GIANT_CHECK(r.ok() && r.materials.size() == 1 && !r.materials[0].blended && r.materials[0].opacity_image.empty() &&
                !warned(r, "texture coordinates"));

    // A second uv set: the first is read.
    text = fbx_with(skinned_strip_fbx(), "\t\tLayerElementMaterial: 0 {",
                    "\t\tLayerElementUV: 1 {\n\t\t\tVersion: 101\n\t\t\tName: \"map2\"\n\t\t\tMappingInformationType: \"ByPolygonVertex\"\n"
                    "\t\t\tReferenceInformationType: \"Direct\"\n\t\t\tUV: *16 {\n\t\t\t\ta: 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\n\t\t\t}\n\t\t}\n"
                    "\t\tLayerElementMaterial: 0 {");
    text = fbx_with(text, "\t}\n\tGeometry: 101,",
                    "\t\tLayer: 1 {\n\t\t\tVersion: 100\n\t\t\tLayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"\n\t\t\t\tTypedIndex: 1\n"
                    "\t\t\t}\n\t\t}\n\t}\n\tGeometry: 101,");
    r = import_fbx_memory(bytes_of(text));
    // (No map is laid on it, as a lightmap's set: nothing is lost, nothing said.)
    GIANT_CHECK(r.ok() && r.skinned.has_value() && !warned(r, "texture coordinates"));
    if (!r.ok() || !r.skinned) return;
    const u32 corner = vertex_at(r.skinned->mesh.mesh, {2, 0.5f, 0});
    GIANT_CHECK(corner != ~0u && std::fabs(r.skinned->mesh.mesh.vertices[corner].uv.u - 1.0f) < 1e-5f);
    // The colour map laid on it: said.
    text = fbx_with(text, "\t\tTextureName: \"Texture::Colour\"\n",
                    "\t\tTextureName: \"Texture::Colour\"\n\t\tProperties70:  {\n\t\t\tP: \"UVSet\", \"KString\", \"\", \"\", \"map2\"\n\t\t}\n");
    r = import_fbx_memory(bytes_of(text));
    // The colour map laid on it: the part's uvs are that set's (all 0 here; v runs down). The
    // normal map is still on the first: said.
    GIANT_CHECK(r.ok() && r.skinned.has_value() && warned(r, "another set of texture coordinates"));
    if (!r.ok() || !r.skinned) return;
    const u32 on_second = vertex_at(r.skinned->mesh.mesh, {2, 0.5f, 0});
    GIANT_CHECK(on_second != ~0u && std::fabs(r.skinned->mesh.mesh.vertices[on_second].uv.u) < 1e-5f &&
                std::fabs(r.skinned->mesh.mesh.vertices[on_second].uv.v - 1.0f) < 1e-5f);

    // The colour map's texture moved and scaled (Maya's frame offset and repeat): worked into the uvs. The normal map is not tiled so: said.
    text = fbx_with(skinned_strip_fbx(), "\t\tTextureName: \"Texture::Colour\"\n",
                    "\t\tTextureName: \"Texture::Colour\"\n\t\tProperties70:  {\n\t\t\tP: \"Scaling\", \"Vector\", \"\", \"A\",4,2,1\n"
                    "\t\t\tP: \"Translation\", \"Vector\", \"\", \"A\",0.5,0,0\n\t\t}\n");
    r = import_fbx_memory(bytes_of(text));
    GIANT_CHECK(r.ok() && r.skinned.has_value() && warned(r, "tiled"));
    // (Before the tiling, with every map on the first set, nothing was said: the plain file above.)
    if (!r.ok() || !r.skinned) return;
    const u32 tiled = vertex_at(r.skinned->mesh.mesh, {2, 0.5f, 0});
    GIANT_CHECK(tiled != ~0u);
    if (tiled == ~0u) return;
    // (The corner's uv is (1, 1) in the file, v up: (1 - 0.5) * 4 along u, 1 * 2 along v.)
    GIANT_CHECK(std::fabs(r.skinned->mesh.mesh.vertices[tiled].uv.u - 2.0f) < 1e-5f &&
                std::fabs(r.skinned->mesh.mesh.vertices[tiled].uv.v - (1.0f - 2.0f)) < 1e-5f);
}

GIANT_TEST("fbx: an image kept inside the file is its map, read back from the file; its glow is kept") {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_fbx_embedded";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    // The colour map's file is not beside it: its image is inside ("PNGDATA"). The material glows
    // orange at twice its colour, as an emission map paints it.
    std::string text = fbx_with(skinned_strip_fbx(), "\tAnimationStack: 600,",
                                "\tVideo: 700, \"Video::Colour\", \"Clip\" {\n\t\tType: \"Clip\"\n"
                                "\t\tFileName: \"C:\\Art\\Hero\\textures\\skin colour.png\"\n"
                                "\t\tRelativeFilename: \"textures\\skin colour.png\"\n\t\tContent: , \"UE5HREFUQQ==\"\n\t}\n"
                                "\tTexture: 503, \"Texture::Glow\", \"\" {\n\t\tType: \"TextureVideoClip\"\n\t\tVersion: 202\n"
                                "\t\tFileName: \"C:\\Art\\Hero\\glow.png\"\n\t\tRelativeFilename: \"glow.png\"\n\t}\n"
                                "\tAnimationStack: 600,");
    text = fbx_with(text, "\t\t\tP: \"DiffuseColor\", \"Color\", \"\", \"A\",0.5,0.25,1\n",
                    "\t\t\tP: \"DiffuseColor\", \"Color\", \"\", \"A\",0.5,0.25,1\n"
                    "\t\t\tP: \"EmissiveColor\", \"Color\", \"\", \"A\",1,0.5,0\n"
                    "\t\t\tP: \"EmissiveFactor\", \"Number\", \"\", \"A\",2\n");
    text = fbx_with(text, "\tC: \"OP\",501,400, \"NormalMap\"",
                    "\tC: \"OP\",501,400, \"NormalMap\"\n\tC: \"OO\",700,500\n\tC: \"OP\",503,400, \"EmissiveColor\"");
    { std::ofstream(dir / "hero.fbx", std::ios::binary) << text; }
    { std::ofstream(dir / "glow.png", std::ios::binary) << "png"; }
    const ImportResult r = import_fbx_file(dir / "hero.fbx");
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.materials.size() == 1);
    if (r.ok() && r.materials.size() == 1) {
        const ImportedMaterial& m = r.materials[0];
        GIANT_CHECK(m.base_color_image.path.empty() && m.base_color_image.embedded >= 0);
        std::vector<u8> bytes;
        std::string error;
        GIANT_CHECK(read_gltf_image(dir / "hero.fbx", static_cast<u32>(std::max(m.base_color_image.embedded, 0)), bytes, error));
        GIANT_CHECK(std::string(bytes.begin(), bytes.end()) == "PNGDATA");
        GIANT_CHECK(!read_gltf_image(dir / "hero.fbx", 99, bytes, error) && bytes.empty());
        GIANT_CHECK(!warned(r, "skin colour.png")); // (only the normal map, which is nowhere, is left out)
        // Its glow: with a map, the map is the colour (times the factor), and the map is kept.
        GIANT_CHECK(close3(m.emissive, {2.0f, 2.0f, 2.0f}));
        GIANT_CHECK(m.names_emissive && m.emissive_image.path == "glow.png");
    }
    // The colour left black under the map (as exporters leave it): the map still glows.
    {
        const std::string black = fbx_with(text, "\t\t\tP: \"EmissiveColor\", \"Color\", \"\", \"A\",1,0.5,0\n",
                                           "\t\t\tP: \"EmissiveColor\", \"Color\", \"\", \"A\",0,0,0\n");
        { std::ofstream(dir / "black.fbx", std::ios::binary) << black; }
        const ImportResult b = import_fbx_file(dir / "black.fbx");
        GIANT_CHECK(b.ok() && b.materials.size() == 1 && close3(b.materials[0].emissive, {2.0f, 2.0f, 2.0f}) &&
                    b.materials[0].emissive_image.path == "glow.png");
    }
    // Read again and again (a cook's maps, a thumbnail later): the same bytes each time.
    for (int i = 0; i < 3; ++i) {
        std::vector<u8> again;
        std::string error;
        GIANT_CHECK(r.materials.size() == 1 && read_gltf_image(dir / "hero.fbx", static_cast<u32>(std::max(r.materials[0].base_color_image.embedded, 0)), again, error) &&
                    std::string(again.begin(), again.end()) == "PNGDATA");
    }
    // The plain file (no emission said): no glow.
    const ImportResult plain = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    GIANT_CHECK(plain.ok() && plain.materials.size() == 1 && close3(plain.materials[0].emissive, {0, 0, 0}) && !plain.materials[0].names_emissive);
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("fbx: a physically based material's own maps (occlusion, roughness, metalness) are kept, also when two materials share its name") {
    // As 3ds Max's PBR (metal/rough) material: its maps by its own property names. The strip's two
    // quads each get one of two such materials of one name, each with maps of its own.
    const auto material = [](const char* id, const char* name) {
        return std::string("\tMaterial: ") + id + ", \"Material::" + name + "\", \"\" {\n\t\tVersion: 102\n\t\tShadingModel: \"unknown\"\n"
               "\t\tProperties70:  {\n\t\t\tP: \"3dsMax|ClassIDa\", \"int\", \"Integer\", \"\",-804315648\n"
               "\t\t\tP: \"3dsMax|ClassIDb\", \"int\", \"Integer\", \"\",-1099438848\n\t\t}\n\t}\n";
    };
    const auto texture = [](const char* id, const char* file) {
        return std::string("\tTexture: ") + id + ", \"Texture::" + file + "\", \"\" {\n\t\tType: \"TextureVideoClip\"\n\t\tVersion: 202\n"
               "\t\tFileName: \"" + file + "\"\n\t\tRelativeFilename: \"" + file + "\"\n\t}\n";
    };
    std::string text = fbx_with(skinned_strip_fbx(), "\tAnimationStack: 600,",
                                material("410", "Metal") + material("411", "Metal") + texture("510", "ao_a.png") + texture("511", "rough_a.png") +
                                    texture("512", "metal_a.png") + texture("513", "rough_b.png") + "\tAnimationStack: 600,");
    text = fbx_with(text, "\t\t\tMappingInformationType: \"AllSame\"\n\t\t\tReferenceInformationType: \"IndexToDirect\"\n\t\t\tMaterials: *1 {\n\t\t\t\ta: 0\n",
                    "\t\t\tMappingInformationType: \"ByPolygon\"\n\t\t\tReferenceInformationType: \"IndexToDirect\"\n\t\t\tMaterials: *2 {\n\t\t\t\ta: 0,1\n");
    text = fbx_with(text, "\tC: \"OO\",400,200\n\tC: \"OP\",500,400, \"DiffuseColor\"\n\tC: \"OP\",501,400, \"NormalMap\"\n",
                    "\tC: \"OO\",410,200\n\tC: \"OO\",411,200\n\tC: \"OP\",510,410, \"3dsMax|main|ao_map\"\n"
                    "\tC: \"OP\",511,410, \"3dsMax|main|roughness_map\"\n\tC: \"OP\",512,410, \"3dsMax|main|metalness_map\"\n"
                    "\tC: \"OP\",513,411, \"3dsMax|main|roughness_map\"\n");
    const ImportResult r = import_fbx_memory(bytes_of(text));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.materials.size() == 2);
    if (!r.ok() || r.materials.size() != 2) return;
    const ImportedMaterial* a = nullptr;
    const ImportedMaterial* b = nullptr;
    for (const ImportedMaterial& m : r.materials) (m.occlusion_image.empty() ? b : a) = &m;
    GIANT_CHECK(a != nullptr && b != nullptr);
    if (a == nullptr || b == nullptr) return;
    GIANT_CHECK(a->name == "Metal" && b->name == "Metal");
    GIANT_CHECK(a->occlusion_image.path == "ao_a.png" && a->roughness_image.path == "rough_a.png" && a->metallic_image.path == "metal_a.png");
    GIANT_CHECK(b->roughness_image.path == "rough_b.png" && b->metallic_image.empty() && b->occlusion_image.empty());
    GIANT_CHECK(!warned(r, "sharing a name"));
}

GIANT_TEST("fbx: a blend shape repeating a name is kept as \"name (2)\" with its own animation; an exact copy is passed over") {
    // Two more Smile shapes on the strip's face: one moving vertex 4 (animated 0 to 0.5), one an
    // exact copy of the first.
    std::string text = fbx_with(skinned_strip_fbx(), "\tModel: 200,",
                                "\tGeometry: 102, \"Geometry::Smile\", \"Shape\" {\n\t\tVersion: 100\n\t\tIndexes: *1 {\n\t\t\ta: 4\n\t\t}\n"
                                "\t\tVertices: *3 {\n\t\t\ta: 0,-10,0\n\t\t}\n\t}\n"
                                "\tGeometry: 103, \"Geometry::Smile\", \"Shape\" {\n\t\tVersion: 100\n\t\tIndexes: *1 {\n\t\t\ta: 5\n\t\t}\n"
                                "\t\tVertices: *3 {\n\t\t\ta: 0,-20,0\n\t\t}\n\t}\n\tModel: 200,");
    text = fbx_with(text, "\tAnimationStack: 600,",
                    "\tDeformer: 312, \"SubDeformer::Face.Smile2\", \"BlendShapeChannel\" {\n\t\tVersion: 100\n\t\tDeformPercent: 0\n"
                    "\t\tFullWeights: *1 {\n\t\t\ta: 100\n\t\t}\n\t}\n"
                    "\tDeformer: 313, \"SubDeformer::Face.Smile3\", \"BlendShapeChannel\" {\n\t\tVersion: 100\n\t\tDeformPercent: 0\n"
                    "\t\tFullWeights: *1 {\n\t\t\ta: 100\n\t\t}\n\t}\n"
                    "\tAnimationCurveNode: 614, \"AnimCurveNode::DeformPercent\", \"\" {\n\t\tProperties70:  {\n"
                    "\t\t\tP: \"d|DeformPercent\", \"Number\", \"\", \"A\",0\n\t\t}\n\t}\n"
                    "\tAnimationCurve: 615, \"AnimCurve::\", \"\" {\n\t\tDefault: 0\n\t\tKeyVer: 4008\n\t\tKeyTime: *2 {\n\t\t\ta: 0,46186158000\n\t\t}\n"
                    "\t\tKeyValueFloat: *2 {\n\t\t\ta: 0,50\n\t\t}\n\t\tKeyAttrFlags: *1 {\n\t\t\ta: 4\n\t\t}\n"
                    "\t\tKeyAttrDataFloat: *4 {\n\t\t\ta: 0,0,0,0\n\t\t}\n\t\tKeyAttrRefCount: *1 {\n\t\t\ta: 2\n\t\t}\n\t}\n\tAnimationStack: 600,");
    text = fbx_with(text, "\tC: \"OO\",101,311\n",
                    "\tC: \"OO\",101,311\n\tC: \"OO\",312,310\n\tC: \"OO\",102,312\n\tC: \"OO\",313,310\n\tC: \"OO\",103,313\n"
                    "\tC: \"OO\",614,611\n\tC: \"OP\",614,312, \"DeformPercent\"\n\tC: \"OP\",615,614, \"d|DeformPercent\"\n");
    const ImportResult r = import_fbx_memory(bytes_of(text));
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.skinned.has_value());
    if (!r.ok() || !r.skinned) return;
    const std::vector<MorphTarget>& morphs = r.skinned->mesh.morphs;
    GIANT_CHECK(morphs.size() == 2 && morphs[0].name == "Smile" && morphs[1].name == "Smile (2)");
    GIANT_CHECK(warned(r, "exactly were passed over") && warned(r, "kept as \"name (2)\""));
    if (morphs.size() != 2) return;
    // Its own curve drives it: half way at the clip's end.
    const auto grin = std::find_if(r.skinned->clips.begin(), r.skinned->clips.end(), [](const anim::Clip& c) { return c.name == "Grin"; });
    GIANT_CHECK(grin != r.skinned->clips.end() && grin->channels.size() == 2);
    if (grin == r.skinned->clips.end()) return;
    std::vector<float> w(morphs.size(), 0.0f);
    anim::sample_morphs(*grin, 1.0f, w);
    GIANT_CHECK(std::fabs(w[0] - 1.0f) < 1e-3f && std::fabs(w[1] - 0.5f) < 1e-3f);
}

GIANT_TEST("fbx: the image files a file names are listed for packing, and a file that cannot be read says so") {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_fbx_names";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "textures");
    { std::ofstream(dir / "hero.fbx", std::ios::binary) << skinned_strip_fbx(); }
    { std::ofstream(dir / "junk.fbx", std::ios::binary) << "not an fbx at all"; }
    { std::ofstream(dir / "textures" / "skin colour.png", std::ios::binary) << "png"; }
    std::vector<std::string> names;
    GIANT_CHECK(fbx_image_names(dir / "hero.fbx", names));
    GIANT_CHECK(names == std::vector<std::string>({"textures/skin colour.png"})); // (the normal map is not there)
    { std::ofstream(dir / "skin_normal.png", std::ios::binary) << "png"; }
    names.clear();
    GIANT_CHECK(fbx_image_names(dir / "hero.fbx", names) && names.size() == 2);
    GIANT_CHECK(std::find(names.begin(), names.end(), "skin_normal.png") != names.end());
    names.clear();
    GIANT_CHECK(!fbx_image_names(dir / "junk.fbx", names) && names.empty());
    GIANT_CHECK(!fbx_image_names(dir / "none.fbx", names) && names.empty());
    std::filesystem::remove_all(dir, ec);
}

GIANT_TEST("fbx: a file of a skeleton and its clips alone gives them for a character's animations, in metres") {
    // As Character Creator's "Motion" export: bones and a clip, no mesh. Read as a character's file it is
    // refused (nothing to draw); read for its animations it gives its bones and clips.
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_fbx_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path motion = dir / "strip motion.fbx";
    std::ofstream(motion, std::ios::binary) << strip_motion_fbx();
    GIANT_CHECK(!import_fbx_file(motion).ok());
    const ImportResult r = import_fbx_animations(motion);
    if (!r.ok()) std::fprintf(stderr, "    %s\n", r.error.c_str());
    GIANT_CHECK(r.ok() && r.skinned.has_value() && r.mesh.indices.empty());
    if (!r.ok() || !r.skinned) return;
    const anim::Skeleton& skeleton = r.skinned->skeleton;
    GIANT_CHECK(skeleton.size() == 3 && anim::validate(skeleton).empty() && r.skinned->mesh.mesh.indices.empty());
    const auto joint = [&skeleton](const char* name) {
        const auto at = std::find(skeleton.names.begin(), skeleton.names.end(), name);
        return at == skeleton.names.end() ? -1 : static_cast<int>(at - skeleton.names.begin());
    };
    const int root = joint("Root"), tip = joint("Tip"), prop = joint("Prop");
    GIANT_CHECK(root >= 0 && tip >= 0 && prop >= 0);
    if (root < 0 || tip < 0 || prop < 0) return;
    GIANT_CHECK(skeleton.parents[static_cast<usize>(tip)] == root && skeleton.parents[static_cast<usize>(prop)] == tip);
    // The same units and axes as the character's own file: Tip a metre along X at rest, as the strip's.
    GIANT_CHECK(close3(skeleton.rest[static_cast<usize>(tip)].translation, {1, 0, 0}));
    GIANT_CHECK(close3(skeleton.rest[static_cast<usize>(prop)].translation, {0.3f, 0, 0}));
    GIANT_CHECK(r.skinned->clips.size() == 1);
    if (r.skinned->clips.size() != 1) return;
    const anim::Clip& reach = r.skinned->clips[0];
    GIANT_CHECK(reach.name == "Reach" && std::fabs(reach.duration - 1.0f) < 1e-3f && anim::validate(reach, skeleton).empty());
    std::vector<anim::JointTransform> local(skeleton.size());
    anim::sample(skeleton, reach, 1.0f, local);
    GIANT_CHECK(close3(local[static_cast<usize>(tip)].translation, {1.5f, 0, 0}, 1e-3f));

    // Joined to the strip's skeleton (read as a character), by name: the two joints it has; the Tip's
    // slide is a translation of a joint not the hips, so the strip keeps its own metre (anim::retarget).
    const ImportResult character = import_fbx_memory(bytes_of(skinned_strip_fbx()));
    GIANT_CHECK(character.ok() && character.skinned.has_value());
    if (!character.ok() || !character.skinned) return;
    const anim::Skeleton& strip = character.skinned->skeleton;
    GIANT_CHECK(anim::map_joints_by_name(skeleton, strip).shared == 2);
    const anim::Retargeted made = anim::retarget_by_name(reach, skeleton, strip);
    GIANT_CHECK(anim::validate(made.clip, strip).empty());
    std::vector<anim::JointTransform> posed(strip.size());
    anim::sample(strip, made.clip, 1.0f, posed);
    GIANT_CHECK(close3(posed[1].translation, {1, 0, 0}, 1e-3f));
    GIANT_CHECK(close3(strip.rest[1].translation, {1, 0, 0}));
    std::filesystem::remove(motion);
}

GIANT_TEST("fbx: colours painted on a skinned mesh's vertices are kept, by corner, through its parts and every level of detail") {
    // Corners in polygon order: the left quad dark red but for the seam's two corners, the right quad white.
    const std::string layer = R"(LayerElementColor: 0 {
			Version: 101
			Name: "Col"
			MappingInformationType: "ByPolygonVertex"
			ReferenceInformationType: "Direct"
			Colors: *32 {
				a: @
			}
		}
		LayerElementMaterial: 0 {)";
    const auto painted = [&layer](const std::string& colors) {
        std::string l = layer;
        l.replace(l.find('@'), 1, colors);
        std::string f = fbx_with(skinned_strip_fbx(), "LayerElementMaterial: 0 {", l);
        return fbx_with(f, "LayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"",
                        "LayerElement:  {\n\t\t\t\tType: \"LayerElementColor\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n\t\t\tLayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"");
    };
    const std::string white = "1,1,1,1", red = "0.4,0.2,0,1";
    const std::string half = red + "," + red + "," + red + "," + red + "," + white + "," + white + "," + white + "," + white;
    const ImportResult r = import_fbx_memory(bytes_of(painted(half)));
    GIANT_CHECK(r.ok() && r.skinned.has_value() && r.painted);
    if (!r.ok() || !r.skinned) return;
    const SkinnedTriangleMesh& m = r.skinned->mesh;
    GIANT_CHECK(m.colors.size() == m.mesh.vertices.size() && m.weights.size() == m.mesh.vertices.size());
    GIANT_CHECK(m.mesh.vertices.size() == 8); // (the seam's two places have a vertex of each colour)
    if (m.colors.size() != m.mesh.vertices.size()) return;
    const u32 dark = 102u | 51u << 8 | 0u << 16 | 0xFFu << 24;
    usize dark_ones = 0;
    for (usize v = 0; v < m.colors.size(); ++v) {
        GIANT_CHECK(m.colors[v] == dark || m.colors[v] == k_no_paint);
        dark_ones += m.colors[v] == dark ? 1u : 0u;
        if (m.mesh.vertices[v].position.x < 0.5f) GIANT_CHECK(m.colors[v] == dark);
        if (m.mesh.vertices[v].position.x > 1.5f) GIANT_CHECK(m.colors[v] == k_no_paint);
    }
    GIANT_CHECK(dark_ones == 4);
    // A part's vertices take theirs along, in the part's own order.
    const std::vector<u16> parts(m.mesh.indices.size() / 3, 3);
    const SkinnedTriangleMesh part = part_of(m, parts, 3);
    GIANT_CHECK(part.colors.size() == part.mesh.vertices.size());
    const std::vector<u16> halves{0, 0, 1, 1};
    const SkinnedTriangleMesh right = part_of(m, halves, 1);
    GIANT_CHECK(right.colors.size() == 4 && std::all_of(right.colors.begin(), right.colors.end(), [](u32 c) { return c == k_no_paint; }));
    // Shades that are one in the word do not keep a vertex apart.
    SkinnedTriangleMesh near = m;
    for (usize v = 0; v < near.colors.size(); ++v) near.colors[v] = 0x00FFFFFFu | static_cast<u32>(v) << 24;
    GIANT_CHECK(build_skinned_clusters(near).mesh.vertices.size() == 6);
    for (const bool levels : {false, true}) {
        const SkinnedClusterMesh built = build_skinned_clusters(part, levels);
        GIANT_CHECK(!built.mesh.empty() && built.mesh.grow.size() == built.mesh.vertices.size());
        // (The seam's places keep a vertex of each colour.)
        GIANT_CHECK(built.mesh.vertices.size() == 8);
        GIANT_CHECK(std::count_if(built.mesh.grow.begin(), built.mesh.grow.end(), [](u32 w) { return unpack_paint(w) == k_no_paint; }) == 4);
        for (usize v = 0; v < built.mesh.grow.size(); ++v) {
            const u32 word = built.mesh.grow[v];
            const float x = built.mesh.vertices[v].position.x;
            // (Still a vertex skin relief may read: marked as one, and of no length.)
            GIANT_CHECK((word & k_relief_vertex) != 0 && (word >> 24) == 0);
            const u32 c = unpack_paint(word);
            for (u32 k = 0; k < 24 && x < 0.5f; k += 8) {
                GIANT_CHECK(std::abs(static_cast<int>((c >> k) & 0xFFu) - static_cast<int>((dark >> k) & 0xFFu)) <= 1);
            }
            if (x > 1.5f) GIANT_CHECK(c == k_no_paint);
        }
    }
    // Painted white all over is as not painted: no colours kept, no vertex split.
    const ImportResult plain = import_fbx_memory(bytes_of(painted(white + "," + white + "," + white + "," + white + "," + white + "," + white + "," + white + "," + white)));
    GIANT_CHECK(plain.ok() && plain.skinned.has_value() && !plain.painted);
    if (plain.skinned) GIANT_CHECK(plain.skinned->mesh.colors.empty() && plain.skinned->mesh.mesh.vertices.size() == 6);
    // Without bones it says the colours are there, and has nowhere to keep them.
    const ImportResult still = import_fbx_memory(bytes_of(fbx_with(painted(half), "C: \"OO\",300,100", "")));
    GIANT_CHECK(still.ok() && !still.skinned.has_value() && still.painted && still.mesh.vertices.size() == 6);
}

GIANT_TEST("fbx: a painted colour in a vertex's word comes back within a step of what it was, and white costs nothing") {
    GIANT_CHECK(pack_paint(k_no_paint) == 0 && unpack_paint(0) == k_no_paint && unpack_paint(k_relief_vertex | k_relief_fixed | k_relief_flat) == k_no_paint);
    for (u32 c = 0; c < 256; ++c) {
        const u32 rgba = c | (255u - c) << 8 | (c ^ 0x55u) << 16;
        const u32 word = pack_paint(rgba);
        GIANT_CHECK((word >> 24) == 0 && (word & 7u) == 0);
        const u32 back = unpack_paint(word | 7u);
        for (u32 k = 0; k < 24; k += 8) {
            GIANT_CHECK(std::abs(static_cast<int>((back >> k) & 0xFFu) - static_cast<int>((rgba >> k) & 0xFFu)) <= 1);
        }
        GIANT_CHECK((back >> 24) == 255u);
    }
}
