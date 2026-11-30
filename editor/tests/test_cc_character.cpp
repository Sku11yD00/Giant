#include "../src/cc_character.h"

#include "../src/mesh_library.h"
#include "fbx_test_files.h"
#include "giant_test.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;

namespace {

// A Character Creator export's JSON, as far as the import reads it.
const char* k_json = R"({
  "Hero": {
    "Version": "1.10",
    "Object": {
      "Hero": {
        "Generation": "G3Plus",
        "Meshes": {
          "CC_Base_Body": {
            "Materials": {
              "Std_Skin_Body": {
                "Material Type": "Pbr", "Two Side": false,
                "Textures": {
                  "Base Color": {"Texture Path": "textures/body_Diffuse.png", "Strength": 100},
                  "Normal": {"Texture Path": "textures\\body_Normal.png"},
                  "Roughness": {"Texture Path": "textures/body_Roughness.png"},
                  "Metallic": {"Texture Path": "textures/body_Metallic.png"},
                  "AO": {"Texture Path": "textures/body_AO.png"}
                },
                "Custom Shader": {
                  "Shader Name": "RLSkin",
                  "Image": {"MicroNormal": {"Texture Path": "textures/pores.png"}},
                  "Variable": {"MicroNormal Tiling": 25, "Skin Color": [255, 200, 180], "Odd": "text"}
                },
                "Subsurface Scatter": {"Falloff": [255, 94, 66], "Radius": 1.5}
              },
              "Std_Nails": {"Custom Shader": {"Shader Name": "RLSkin"}}
            }
          },
          "CC_Base_Eye": {
            "Materials": {
              "Std_Eye_L": {"Textures": {"Base Color": {"Texture Path": "textures/eye.png"}},
                            "Custom Shader": {"Shader Name": "RLEye", "Variable": {"Iris UV Radius": 0.16}}},
              "Std_Cornea_L": {"Textures": {"Base Color": {"Texture Path": "textures/eye.png"}},
                               "Custom Shader": {"Shader Name": "RLEye", "Variable": {"Iris UV Radius": 0.16, "Limbus Dark Scale": 8}}},
              "Std_Skin_Body": {"Custom Shader": {"Shader Name": "RLHair"}}
            }
          },
          "CC_Base_EyeOcclusion": {"Materials": {"Std_Eye_Occlusion_L": {"Custom Shader": {"Shader Name": "RLEyeOcclusion_Plus"}}}},
          "CC_Base_Tearline": {"Materials": {"Std_Tearline_L": {"Custom Shader": {"Shader Name": "RLEyeTearline"}}}},
          "CC_Base_Teeth": {"Materials": {"Std_Upper_Teeth": {"Custom Shader": {"Shader Name": "RLTeethGum"}}}},
          "CC_Base_Tongue": {"Materials": {"Std_Tongue": {"Custom Shader": {"Shader Name": "RLTongue"}}}},
          "Hair": {"Materials": {
            "Hair_Transparency": {"Two Side": true,
              "Textures": {"Base Color": {"Texture Path": "textures/hair.png"}, "Opacity": {"Texture Path": "textures/hair_Opacity.png"}},
              "Custom Shader": {"Shader Name": "RLHair"}},
            "Std_Eyelash": {"Material Type": "Tra",
              "Textures": {"Base Color": {"Texture Path": "textures/lash.png"}, "Opacity": {"Texture Path": "textures/lash_Opacity.png"}}},
            "Shirt": {"Material Type": "Pbr",
              "Textures": {"Base Color": {"Texture Path": "C:/Elsewhere/shirt.png"}, "Normal": {"Texture Path": "../up/shirt_n.png"},
                           "Roughness": {"Texture Path": "/abs/rough.png"}, "AO": {"Texture Path": 7}}}
          }}
        }
      }
    }
  }
})";

bool warned(const std::vector<std::string>& warnings, const char* part) {
    return std::any_of(warnings.begin(), warnings.end(), [part](const std::string& w) { return w.find(part) != std::string::npos; });
}

struct Folder {
    std::filesystem::path dir;
    std::string name; // as a mesh's path names it
    explicit Folder(const char* leaf) : dir(std::filesystem::temp_directory_path() / leaf), name(dir.generic_string()) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "textures");
    }
    ~Folder() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void put(const char* file) const { std::ofstream(dir / "textures" / file, std::ios::binary) << "png"; }
    std::string at(const char* file) const { return MeshLibrary::normalize(name + "/textures/" + file); }
};

} // namespace

GIANT_TEST("character creator: the export's JSON is read by material: its maps, its shader and the shader's numbers") {
    std::string error;
    const std::optional<CcCharacter> cc = read_cc_character(k_json, error);
    GIANT_CHECK(cc.has_value() && error.empty());
    if (!cc) return;
    GIANT_CHECK(cc->generation == "G3Plus" && cc->materials.size() == 11);
    const auto body = cc->materials.find("Std_Skin_Body");
    GIANT_CHECK(body != cc->materials.end());
    if (body == cc->materials.end()) return;
    const CcMaterial& skin = body->second; // (the first of the name: the body's, not the eye mesh's)
    GIANT_CHECK(skin.shader == CcShader::skin && skin.shader_name == "RLSkin" && !skin.two_sided);
    GIANT_CHECK(skin.base_color == "textures/body_Diffuse.png" && skin.normal == "textures/body_Normal.png");
    GIANT_CHECK(skin.roughness == "textures/body_Roughness.png" && skin.metallic == "textures/body_Metallic.png");
    GIANT_CHECK(skin.occlusion == "textures/body_AO.png" && skin.opacity.empty() && skin.micro_normal == "textures/pores.png");
    GIANT_CHECK(skin.number("MicroNormal Tiling", 0.0) == 25.0 && skin.number("Odd", -1.0) == -1.0 && skin.numbers.size() == 1);
    GIANT_CHECK(skin.scatter_radius && *skin.scatter_radius == 1.5);
    const auto shader = [&](const char* name) {
        const auto at = cc->materials.find(name);
        return at == cc->materials.end() ? CcShader::plain : at->second.shader;
    };
    GIANT_CHECK(shader("Std_Eye_L") == CcShader::eye && shader("Std_Cornea_L") == CcShader::eye);
    GIANT_CHECK(shader("Std_Eye_Occlusion_L") == CcShader::eye_occlusion && shader("Std_Tearline_L") == CcShader::tearline);
    GIANT_CHECK(shader("Std_Upper_Teeth") == CcShader::teeth && shader("Std_Tongue") == CcShader::tongue);
    GIANT_CHECK(shader("Hair_Transparency") == CcShader::hair && shader("Std_Eyelash") == CcShader::plain);
    GIANT_CHECK(cc->materials.find("Hair_Transparency")->second.two_sided);
    // Paths that leave the folder, name a drive or are no text: left out.
    const CcMaterial& shirt = cc->materials.find("Shirt")->second;
    GIANT_CHECK(shirt.base_color.empty() && shirt.normal.empty() && shirt.roughness.empty() && shirt.occlusion.empty());

    // What is not one.
    GIANT_CHECK(!read_cc_character("not json", error) && error == "not JSON");
    GIANT_CHECK(!read_cc_character("[1, 2]", error));
    GIANT_CHECK(!read_cc_character(R"({"a": {"Object": {"a": {}}}})", error) && error.find("Character Creator") != std::string::npos);
    GIANT_CHECK(read_cc_character(R"({"a": {"Object": {"a": {"Meshes": {"m": {"Materials": {"x": 3, "y": {}}}}}}}})", error).has_value());
    GIANT_CHECK(cc_is_cornea("Std_Cornea_R") && !cc_is_cornea("Std_Eye_R") && cc_eyeball_of("Std_Cornea_R") == "Std_Eye_R");
}

GIANT_TEST("character creator: skin, eyes, teeth, tongue and hair take the engine's looks; shells the eye's look gives are not drawn") {
    const Folder folder("giant_cc_looks");
    for (const char* file : {"body_Normal.png", "body_Roughness.png", "body_AO.png", "pores.png", "eye.png", "hair.png",
                             "hair_Opacity.png", "lash.png", "lash_Opacity.png"}) {
        folder.put(file);
    }
    std::string error;
    const std::optional<CcCharacter> cc = read_cc_character(k_json, error);
    GIANT_CHECK(cc.has_value());
    if (!cc) return;
    const auto of = [&](const char* name) -> const CcMaterial& { return cc->materials.find(name)->second; };
    std::vector<std::string> warnings;

    // Skin: the FBX gave the colour map; the JSON the rest. The missing files are said, once each.
    world::Material body;
    body.base_color = {1, 1, 1};
    body.roughness = 0.6f;
    body.metallic = 0.3f;
    body.maps.base_color = "from_the_fbx.png";
    CcPart part = apply_cc_material(of("Std_Skin_Body"), "Std_Skin_Body", folder.name, false, false, body, warnings);
    GIANT_CHECK(!part.hidden && !part.cut_out);
    GIANT_CHECK(body.maps.base_color == "from_the_fbx.png" && body.maps.normal == folder.at("body_Normal.png"));
    GIANT_CHECK(body.maps.roughness == folder.at("body_Roughness.png") && body.maps.metallic.empty());
    GIANT_CHECK(body.maps.occlusion == folder.at("body_AO.png") && body.maps.opacity.empty());
    GIANT_CHECK(body.roughness == 1.0f && body.metallic == 0.0f); // (the map as painted; no metal without its map)
    GIANT_CHECK(body.skin.has_value() && !body.eye && !body.hair_cards);
    if (body.skin) {
        GIANT_CHECK(body.skin->detail_normal == folder.at("pores.png") && body.skin->detail_tiling == 25.0f);
        GIANT_CHECK(std::abs(body.skin->scatter - 0.015f) < 1e-6f);
    }
    GIANT_CHECK(warnings.size() == 1 && warned(warnings, "body_Metallic.png") && warned(warnings, "Std_Skin_Body"));
    warnings.clear();
    // Nails are skin with nothing more said.
    world::Material nails;
    apply_cc_material(of("Std_Nails"), "Std_Nails", folder.name, false, false, nails, warnings);
    GIANT_CHECK(nails.skin.has_value() && nails.skin->detail_normal.empty() && nails.skin->detail_tiling == 20.0f && warnings.empty());

    // The cornea with a colour map is the eye; the eyeball under it is then not drawn.
    world::Material cornea;
    cornea.alpha_cutoff = 0.4f;
    part = apply_cc_material(of("Std_Cornea_L"), "Std_Cornea_L", folder.name, false, false, cornea, warnings);
    GIANT_CHECK(!part.hidden && !part.cut_out && cornea.eye.has_value() && cornea.alpha_cutoff == 0.0f);
    if (cornea.eye) {
        GIANT_CHECK(cornea.eye->painted && std::abs(cornea.eye->iris_radius - 0.16f) < 1e-6f);
        GIANT_CHECK(std::abs(cornea.eye->limbal_darkness - 0.8f) < 1e-6f && cornea.eye->bulge == 0.1f);
    }
    GIANT_CHECK(cornea.maps.base_color == folder.at("eye.png"));
    world::Material eyeball;
    GIANT_CHECK(apply_cc_material(of("Std_Eye_L"), "Std_Eye_L", folder.name, true, false, eyeball, warnings).hidden);
    // With no cornea drawn the eyeball is the eye; a cornea with no colour map is not drawn.
    world::Material lone;
    part = apply_cc_material(of("Std_Eye_L"), "Std_Eye_L", folder.name, false, false, lone, warnings);
    GIANT_CHECK(!part.hidden && lone.eye.has_value() && lone.eye->bulge == world::EyeLook{}.bulge);
    world::Material bare;
    CcMaterial no_map = of("Std_Cornea_L");
    no_map.base_color.clear();
    GIANT_CHECK(apply_cc_material(no_map, "Std_Cornea_L", folder.name, false, false, bare, warnings).hidden);
    // The lids' shade and the tear line: the eye's look gives them.
    world::Material shell;
    GIANT_CHECK(apply_cc_material(of("Std_Eye_Occlusion_L"), "Std_Eye_Occlusion_L", folder.name, false, false, shell, warnings).hidden);
    GIANT_CHECK(apply_cc_material(of("Std_Tearline_L"), "Std_Tearline_L", folder.name, false, false, shell, warnings).hidden);

    // Teeth are wet and no metal; a tongue is flesh.
    world::Material teeth;
    teeth.metallic = 0.5f;
    apply_cc_material(of("Std_Upper_Teeth"), "Std_Upper_Teeth", folder.name, false, false, teeth, warnings);
    GIANT_CHECK(teeth.roughness == 0.25f && teeth.metallic == 0.0f && !teeth.skin);
    world::Material tongue;
    apply_cc_material(of("Std_Tongue"), "Std_Tongue", folder.name, false, false, tongue, warnings);
    GIANT_CHECK(tongue.skin.has_value() && tongue.skin->strength == 0.6f && tongue.roughness == 0.3f);

    // Hair: cards cut out by the opacity map, lit as hair, from both sides.
    world::Material hair;
    part = apply_cc_material(of("Hair_Transparency"), "Hair_Transparency", folder.name, false, true, hair, warnings);
    GIANT_CHECK(part.cut_out && !part.hidden && hair.hair_cards.has_value() && hair.two_sided && hair.alpha_cutoff == 0.4f);
    GIANT_CHECK(hair.maps.base_color == folder.at("hair.png") && hair.maps.opacity == folder.at("hair_Opacity.png"));
    // Lashes have no shader of their own: cut out by their opacity map, hair by their name.
    world::Material lash;
    part = apply_cc_material(of("Std_Eyelash"), "Std_Eyelash", folder.name, false, true, lash, warnings);
    GIANT_CHECK(part.cut_out && lash.hair_cards.has_value() && lash.maps.opacity == folder.at("lash_Opacity.png"));
    // A plain material with nothing to cut it by stays solid.
    world::Material shirt;
    part = apply_cc_material(of("Shirt"), "Shirt", folder.name, false, false, shirt, warnings);
    GIANT_CHECK(!part.cut_out && !part.hidden && shirt.alpha_cutoff == 0.0f && shirt.maps.empty() && !shirt.skin);
    GIANT_CHECK(warnings.empty());
}

GIANT_TEST("character creator: an FBX with the export's JSON beside it comes in with its skin and the JSON's maps") {
    const Folder folder("giant_cc_import");
    { std::ofstream(folder.dir / "Hero.fbx", std::ios::binary) << geometry::testing::skinned_strip_fbx(); }
    { std::ofstream(folder.dir / "Hero.json", std::ios::binary) << k_json; }
    { std::ofstream(folder.dir / "textures" / "skin colour.png", std::ios::binary) << "png"; }
    for (const char* file : {"body_Normal.png", "body_Roughness.png", "body_Metallic.png", "body_AO.png", "pores.png"}) folder.put(file);
    MeshLibrary meshes{nullptr};
    const MeshLibrary::Loaded loaded = meshes.load((folder.dir / "Hero.fbx").generic_string());
    GIANT_CHECK(loaded.mesh != nullptr);
    if (loaded.mesh == nullptr) {
        std::fprintf(stderr, "    %s\n", loaded.error.c_str());
        return;
    }
    const MeshLibrary::Mesh& mesh = *loaded.mesh;
    GIANT_CHECK(mesh.character_creator == "G3Plus" && mesh.material.has_value());
    if (!mesh.material) return;
    const world::Material& m = *mesh.material;
    // The colour map is the FBX's own; its normal map (named outside the folder) the JSON's.
    GIANT_CHECK(m.maps.base_color == folder.at("skin colour.png") && m.maps.normal == folder.at("body_Normal.png"));
    GIANT_CHECK(m.maps.roughness == folder.at("body_Roughness.png") && m.maps.metallic == folder.at("body_Metallic.png"));
    GIANT_CHECK(m.maps.occlusion == folder.at("body_AO.png") && m.roughness == 1.0f && m.metallic == 0.0f);
    GIANT_CHECK(m.skin.has_value() && m.skin->detail_normal == folder.at("pores.png") && m.alpha_cutoff == 0.0f);

    // No JSON: a plain FBX. One that is not an export's: said, and read plain.
    std::filesystem::remove(folder.dir / "Hero.json");
    const MeshLibrary::Loaded plain = meshes.reload((folder.dir / "Hero.fbx").generic_string());
    GIANT_CHECK(plain.mesh != nullptr && plain.mesh->character_creator.empty() && plain.mesh->material && !plain.mesh->material->skin);
    { std::ofstream(folder.dir / "Hero.json", std::ios::binary) << "{\"settings\": 1}"; }
    const MeshLibrary::Loaded other = meshes.reload((folder.dir / "Hero.fbx").generic_string());
    GIANT_CHECK(other.mesh != nullptr && other.mesh->character_creator.empty() && warned(other.mesh->warnings, "the JSON beside it"));
}
