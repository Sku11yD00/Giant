#include "../src/cc_character.h"

#include "../src/material_maps.h"
#include "../src/mesh_library.h"
#include "cc_face_test_files.h"
#include "fbx_test_files.h"
#include "giant/render/renderer.h"
#include "giant_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace giant;
using namespace giant::editor;
using giant::editor::testing::face_fbx;
using giant::editor::testing::k_face_json;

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
                  "AO": {"Texture Path": "textures/body_AO.png"},
                  "Displacement": {"Texture Path": "textures/body_Displacement.png", "Strength": 50}
                },
                "Custom Shader": {
                  "Shader Name": "RLSkin",
                  "Image": {"MicroNormal": {"Texture Path": "textures/pores.png"},
                            "Transmission Map": {"Texture Path": "textures/body_TransMap.png"},
                            "Cavity Map": {"Texture Path": "textures/body_Cavity.png"},
                            "RGBA Area Mask": {"Texture Path": "textures/body_Areas.tga"}},
                  "Variable": {"MicroNormal Tiling": 25, "MicroNormal Strength": 0.4, "Skin Color": [255, 200, 180], "Odd": "text",
                               "_Specular": 0.6, "Micro Roughness Scale": 0.166, "Unmasked Roughness Scale": -0.11,
                               "Cavity Strength": 0.1, "R Channel Roughness Scale": 0.0, "B Channel Roughness Scale": -0.216}
                },
                "Subsurface Scatter": {"Falloff": [255, 94, 66], "Radius": 1.5}
              },
              "Std_Nails": {"Custom Shader": {"Shader Name": "RLSkin", "Variable": {"_Specular": 0.3}}}
            }
          },
          "CC_Base_Eye": {
            "Materials": {
              "Std_Eye_L": {"Textures": {"Base Color": {"Texture Path": "textures/eye.png"},
                                         "Displacement": {"Texture Path": "textures/eye_Displacement.png"}},
                            "Custom Shader": {"Shader Name": "RLEye", "Variable": {"Iris UV Radius": 0.16}}},
              "Std_Cornea_L": {"Textures": {"Base Color": {"Texture Path": "textures/eye.png"},
                                            "Normal": {"Texture Path": "textures/eye_n.png"}},
                               "Custom Shader": {"Shader Name": "RLEye", "Variable": {"Iris UV Radius": 0.16, "Limbus Dark Scale": 8,
                                 "Limbus UV Width Color": 0.04, "ScleraBrightness": 0.65, "Iris Color Brightness": 0.8,
                                 "Eye Corner Darkness Color": [134, 121, 109], "Sclera Roughness": 0.04, "_Iris Roughness": 0.05}}},
              "Std_Skin_Body": {"Custom Shader": {"Shader Name": "RLHair"}}
            }
          },
          "CC_Base_EyeOcclusion": {"Materials": {"Std_Eye_Occlusion_L": {"Custom Shader": {"Shader Name": "RLEyeOcclusion_Plus", "Variable": {"Shadow Top Range": [0.6, 0.2]}}}}},
          "CC_Base_Tearline": {"Materials": {"Std_Tearline_L": {"Custom Shader": {"Shader Name": "RLEyeTearline"}}}},
          "CC_Base_Teeth": {"Materials": {"Std_Upper_Teeth": {"Custom Shader": {"Shader Name": "RLTeethGum"}}}},
          "CC_Base_Tongue": {"Materials": {"Std_Tongue": {"Custom Shader": {"Shader Name": "RLTongue", "Variable": {"Front Specular": 0.259, "Micro Roughness Scale": 0.5}}}}},
          "Hair": {"Materials": {
            "Hair_Transparency": {"Two Side": true,
              "Textures": {"Base Color": {"Texture Path": "textures/hair.png"}, "Opacity": {"Texture Path": "textures/hair_Opacity.png"}},
              "Custom Shader": {"Shader Name": "RLHair"}},
            "Scalp_Base": {"Material Type": "Tra", "Node Type": "Hair"},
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
    GIANT_CHECK(cc->generation == "G3Plus" && cc->materials.size() == 12);
    const auto body = cc->materials.find("Std_Skin_Body");
    GIANT_CHECK(body != cc->materials.end());
    if (body == cc->materials.end()) return;
    const CcMaterial& skin = body->second; // (the first of the name: the body's, not the eye mesh's)
    GIANT_CHECK(skin.shader == CcShader::skin && skin.shader_name == "RLSkin" && !skin.two_sided);
    GIANT_CHECK(skin.base_color == "textures/body_Diffuse.png" && skin.normal == "textures/body_Normal.png");
    GIANT_CHECK(skin.roughness == "textures/body_Roughness.png" && skin.metallic == "textures/body_Metallic.png");
    GIANT_CHECK(skin.occlusion == "textures/body_AO.png" && skin.opacity.empty() && skin.micro_normal == "textures/pores.png");
    GIANT_CHECK(skin.number("MicroNormal Tiling", 0.0) == 25.0 && skin.number("Odd", -1.0) == -1.0 && skin.numbers.size() == 8);
    GIANT_CHECK(skin.scatter_radius && *skin.scatter_radius == 1.5);
    GIANT_CHECK(skin.displacement == "textures/body_Displacement.png" && skin.displacement_strength == 50.0);
    GIANT_CHECK(skin.transmission == "textures/body_TransMap.png");
    // A game's files take skin's displacement and transmission maps along, and no other's (only
    // skin's relief reads one, only skin lets light through by the other).
    const std::vector<std::string> images = cc_image_names(*cc);
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/body_Displacement.png") != images.end());
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/body_TransMap.png") != images.end());
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/body_Cavity.png") != images.end());
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/body_Areas.tga") != images.end());
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/eye_Displacement.png") == images.end());
    // Flesh and a tongue take a skin look too (with its relief): their maps go along as well.
    {
        CcCharacter mouth;
        mouth.materials["Std_Gums"].shader = CcShader::flesh;
        mouth.materials["Std_Gums"].displacement = "textures/gums_Displacement.png";
        mouth.materials["Std_Tongue"].shader = CcShader::tongue;
        mouth.materials["Std_Tongue"].displacement = "textures/tongue_Displacement.png";
        mouth.materials["Std_Upper_Teeth"].shader = CcShader::teeth;
        mouth.materials["Std_Upper_Teeth"].displacement = "textures/teeth_Displacement.png";
        mouth.materials["Std_Upper_Teeth"].transmission = "textures/teeth_TransMap.png";
        const std::vector<std::string> named = cc_image_names(mouth);
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/teeth_TransMap.png") == named.end());
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/gums_Displacement.png") != named.end());
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/tongue_Displacement.png") != named.end());
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/teeth_Displacement.png") == named.end());
    }
    const auto shader = [&](const char* name) {
        const auto at = cc->materials.find(name);
        return at == cc->materials.end() ? CcShader::plain : at->second.shader;
    };
    GIANT_CHECK(shader("Std_Eye_L") == CcShader::eye && shader("Std_Cornea_L") == CcShader::eye);
    GIANT_CHECK(shader("Std_Eye_Occlusion_L") == CcShader::eye_occlusion && shader("Std_Tearline_L") == CcShader::tearline);
    GIANT_CHECK(shader("Std_Upper_Teeth") == CcShader::teeth && shader("Std_Tongue") == CcShader::tongue);
    GIANT_CHECK(shader("Hair_Transparency") == CcShader::hair && shader("Std_Eyelash") == CcShader::plain);
    GIANT_CHECK(cc->materials.find("Hair_Transparency")->second.two_sided);
    // ("Node Type" marks a hairstyle's scalp and base layers, which no shader or name does.)
    GIANT_CHECK(cc->find("Scalp_Base") != nullptr && cc->find("Scalp_Base")->hair_node && !cc->find("Shirt")->hair_node);
    // Paths that leave the folder, name a drive or are no text: left out.
    const CcMaterial& shirt = cc->materials.find("Shirt")->second;
    GIANT_CHECK(shirt.base_color.empty() && shirt.normal.empty() && shirt.roughness.empty() && shirt.occlusion.empty());

    // What is not one.
    GIANT_CHECK(!read_cc_character("not json", error) && error == "not JSON");
    GIANT_CHECK(!read_cc_character("[1, 2]", error));
    GIANT_CHECK(!read_cc_character(R"({"a": {"Object": {"a": {}}}})", error) && error.find("Character Creator") != std::string::npos);
    GIANT_CHECK(read_cc_character(R"({"a": {"Object": {"a": {"Meshes": {"m": {"Materials": {"x": 3, "y": {}}}}}}}})", error).has_value());
    // Found by name, whatever its letters' case; read past a byte order mark.
    GIANT_CHECK(cc->find("Std_Tongue") != nullptr && cc->find("std_tongue") == cc->find("Std_Tongue") && cc->find("Tongue") == nullptr);
    GIANT_CHECK(read_cc_character(std::string("\xEF\xBB\xBF") + k_json, error).has_value());
    GIANT_CHECK(cc_is_cornea("Std_Cornea_R") && !cc_is_cornea("Std_Eye_R") && cc_eyeball_of("Std_Cornea_R") == "Std_Eye_R");
}

GIANT_TEST("character creator: skin, eyes, teeth, tongue and hair take the engine's looks; shells the eye's look gives are not drawn") {
    const Folder folder("giant_cc_looks");
    for (const char* file : {"body_Normal.png", "body_Roughness.png", "body_AO.png", "pores.png", "eye.png", "eye_n.png", "hair.png",
                             "hair_Opacity.png", "lash.png", "lash_Opacity.png", "body_Displacement.png", "body_TransMap.png",
                             "body_Cavity.png", "body_Areas.tga"}) {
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
        GIANT_CHECK(std::abs(body.skin->detail_strength - 0.4f) < 1e-6f); // (Character Creator's MicroNormal Strength)
        // Gloss as Reallusion's Unity importer: Specular 0.6^0.157 (at most 0.897), times
        // 1 - 0.166 + 0.11 for its roughness scales.
        GIANT_CHECK(std::abs(body.skin->gloss - 0.897f * 0.944f) < 1e-4f);
        GIANT_CHECK(std::abs(body.skin->scatter - 0.015f) < 1e-6f);
        // Skin relief's heights: the Displacement channel, its Strength (50 of 100) of 2 mm.
        GIANT_CHECK(body.skin->displacement == folder.at("body_Displacement.png"));
        GIANT_CHECK(std::abs(body.skin->displacement_depth - 0.001f) < 1e-7f && body.skin->relief_levels == 5);
        // Where it is thin: its Transmission Map, the light through her ears and fingers.
        GIANT_CHECK(body.skin->transmission_map == folder.at("body_TransMap.png") && body.skin->transmission == 1.0f);
        // Its shine over it: the cavity map, and each masked area's gloss against the rest's
        // (1 - 0.166 less its own scale, over 0.944); a channel whose scale is left out as 0.
        const world::SkinShine& shine = body.skin->shine;
        GIANT_CHECK(shine.mask.empty() && shine.cavity_map == folder.at("body_Cavity.png") && std::abs(shine.cavity - 0.1f) < 1e-6f);
        GIANT_CHECK(shine.areas.size() == 1 && shine.areas[0].mask == folder.at("body_Areas.tga"));
        if (shine.areas.size() == 1) {
            const float* const g = shine.areas[0].gloss;
            GIANT_CHECK(std::abs(g[0] - 0.834f / 0.944f) < 1e-4f && g[1] == g[0] && std::abs(g[2] - 1.05f / 0.944f) < 1e-4f && g[3] == g[0]);
        }
    }
    GIANT_CHECK(warnings.size() == 1 && warned(warnings, "body_Metallic.png") && warned(warnings, "Std_Skin_Body"));
    warnings.clear();
    // Nails are skin with nothing more said.
    world::Material nails;
    apply_cc_material(of("Std_Nails"), "Std_Nails", folder.name, false, false, nails, warnings);
    GIANT_CHECK(nails.skin.has_value() && nails.skin->detail_normal.empty() && nails.skin->detail_tiling == 20.0f &&
                nails.skin->detail_strength == 1.0f && std::abs(nails.skin->gloss - 0.82795f) < 1e-4f &&
                nails.skin->displacement.empty() && nails.skin->transmission_map.empty() &&
                nails.skin->displacement_depth == 0.0f && nails.skin->shine == world::SkinShine{} && warnings.empty());

    // The cornea with a colour map is the eye; the eyeball under it is then not drawn.
    world::Material cornea;
    cornea.alpha_cutoff = 0.4f;
    cornea.maps.normal = folder.at("eye_n.png"); // (as the FBX names it too)
    part = apply_cc_material(of("Std_Cornea_L"), "Std_Cornea_L", folder.name, false, false, cornea, warnings);
    GIANT_CHECK(!part.hidden && !part.cut_out && cornea.eye.has_value() && cornea.alpha_cutoff == 0.0f);
    if (cornea.eye) {
        // (Painted: where the iris lies in the image, 0.147 of the sclera's 0.93, not the eye's own size.)
        GIANT_CHECK(cornea.eye->painted && std::abs(cornea.eye->iris_radius - 0.147f / 0.93f) < 1e-5f);
        // (Its map not to be read here: its iris's edge as painted.)
        GIANT_CHECK(cornea.eye->white_to == 0.0f && cornea.eye->white_from == 0.0f);
        // (The darkening as Reallusion's Unity importer has it for a Limbus Dark Scale of 8: whole,
        // from 0.01^0.2 / 8 / 0.15 = 0.332 iris radii out to 0.332 + 2 (0.5^0.2 - 0.01^0.2) / 8 /
        // 0.15 = 1.119.)
        GIANT_CHECK(cornea.eye->limbal_darkness == 1.0f && cornea.eye->bulge == 0.1f);
        GIANT_CHECK(std::abs(cornea.eye->limbal_from - 0.3318f) < 1e-3f && std::abs(cornea.eye->limbal_to - 1.1193f) < 1e-3f);
        // As Character Creator draws it: the ring 0.04 of its 0.15 iris wide, the white and iris
        // dimmer, the corners darkening toward a warm grey wholly from 0.279 (its Shadow Radius'
        // default) x 0.93 (Sclera UV Radius') of the uv out, fading in from half that, wet at the
        // iris's 0.05.
        GIANT_CHECK(std::abs(cornea.eye->limbal - 0.04f / 0.15f) < 1e-6f);
        GIANT_CHECK(cornea.eye->shade == 1.0f && std::abs(cornea.eye->shade_to - 0.279f * 0.93f) < 1e-5f &&
                    std::abs(cornea.eye->shade_from - 0.5f * 0.279f * 0.93f) < 1e-5f);
        GIANT_CHECK(std::abs(cornea.eye->white_brightness - static_cast<float>(1.25 * std::pow(0.65, 0.65))) < 1e-6f &&
                    std::abs(cornea.eye->iris_brightness - 1.2f) < 1e-6f);
        GIANT_CHECK(std::abs(cornea.eye->shade_color.x - 134.0f / 255.0f) < 1e-6f &&
                    std::abs(cornea.eye->shade_color.z - 109.0f / 255.0f) < 1e-6f);
        GIANT_CHECK(std::abs(cornea.eye->cornea_roughness - 0.05f) < 1e-6f);
    }
    GIANT_CHECK(cornea.maps.base_color == folder.at("eye.png"));
    GIANT_CHECK(cornea.maps.normal.empty()); // (an eye's baked normals are no use: left out)
    {
        // An eye's own images: its second colour layer is worked into its colour by half its
        // strength (none at 0); bumps on its white and an inner iris colour are said only where
        // its numbers would show them.
        CcMaterial eye = of("Std_Cornea_L");
        folder.put("eye_BCBMap.png");
        eye.eye_blend = "textures/eye_BCBMap.png";
        eye.sclera_normal = "textures/eye_ScleraN.png";
        eye.inner_iris_mask = "textures/eye_IrisMask.png";
        eye.numbers["Sclera Flatten Normal"] = 1.0;
        eye.numbers["Iris Inner Scale"] = 0.0;
        std::vector<std::string> said;
        world::Material quiet;
        apply_cc_material(eye, "Std_Cornea_L", folder.name, false, false, quiet, said);
        GIANT_CHECK(said.empty() && quiet.maps.shade.empty() && !quiet.maps.shade.kept());
        eye.numbers["BlendMap2 Strength"] = 0.6;
        eye.numbers["Sclera Flatten Normal"] = 0.25;
        eye.numbers["Iris Inner Scale"] = 0.5;
        world::Material layered;
        apply_cc_material(eye, "Std_Cornea_L", folder.name, false, false, layered, said);
        GIANT_CHECK(layered.maps.shade.overlay == folder.at("eye_BCBMap.png") && std::abs(layered.maps.shade.overlay_strength - 0.3f) < 1e-6f &&
                    !layered.maps.shade.overlay_multiplies);
        GIANT_CHECK(said.size() == 2 && said[0].find("Sclera Flatten Normal") != std::string::npos &&
                    said[1].find("Iris Inner Scale") != std::string::npos);
        CcCharacter one;
        one.materials["Std_Cornea_L"] = eye;
        const std::vector<std::string> named = cc_image_names(one);
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/eye_BCBMap.png") != named.end());
    }
    world::Material eyeball;
    GIANT_CHECK(apply_cc_material(of("Std_Eye_L"), "Std_Eye_L", folder.name, true, false, eyeball, warnings).hidden);
    // With no cornea drawn the eyeball is the eye; a cornea with no colour map is not drawn.
    world::Material lone;
    part = apply_cc_material(of("Std_Eye_L"), "Std_Eye_L", folder.name, false, false, lone, warnings);
    GIANT_CHECK(!part.hidden && lone.eye.has_value() && lone.eye->bulge == world::EyeLook{}.bulge);
    // (And with no numbers of its own, the engine's look.)
    GIANT_CHECK(lone.eye && lone.eye->white_brightness == 1.0f && lone.eye->iris_brightness == 1.0f &&
                lone.eye->shade_color == world::EyeLook{}.shade_color && lone.eye->shade_to == 0.0f &&
                lone.eye->limbal == world::EyeLook{}.limbal && lone.eye->cornea_roughness == world::EyeLook{}.cornea_roughness);
    world::Material bare;
    CcMaterial no_map = of("Std_Cornea_L");
    no_map.base_color.clear();
    GIANT_CHECK(apply_cc_material(no_map, "Std_Cornea_L", folder.name, false, false, bare, warnings).hidden);
    // The upper lid's shade: from the shell on its own side, none for a side with no shell.
    if (cornea.eye) {
        world::EyeLook left = *cornea.eye;
        constexpr float unknown_open = std::numeric_limits<float>::quiet_NaN();
        cc_lid_shade(*cc, "Std_Cornea_L", -90.0f, unknown_open, unknown_open, left);
        GIANT_CHECK(std::abs(left.lid_shade - 0.312f) < 1e-6f && left.lid_angle == -90.0f &&
                    left.lid_from == 0.0f && std::abs(left.lid_to - left.iris_radius) < 1e-6f);
        // Its opening known (0.125 up, 0.185 down: her eye's): whole from the lid down the shell's
        // Shadow Top Range's first share of its height, none past the second (below the centre
        // here).
        world::EyeLook open = *cornea.eye;
        cc_lid_shade(*cc, "Std_Cornea_L", 180.0f, 0.125f, -0.185f, open);
        GIANT_CHECK(std::abs(open.lid_to - (0.125f - 0.2f * 0.31f)) < 1e-5f && std::abs(open.lid_from - (0.125f - 0.6f * 0.31f)) < 1e-5f &&
                    open.lid_angle == 180.0f);
        // (An opening too small to say anything: as unknown.)
        world::EyeLook shut = *cornea.eye;
        cc_lid_shade(*cc, "Std_Cornea_L", 180.0f, 0.01f, 0.0f, shut);
        GIANT_CHECK(shut.lid_from == 0.0f && std::abs(shut.lid_to - shut.iris_radius) < 1e-6f);
        GIANT_CHECK(cc_lid_shell(*cc, "Std_Cornea_L") == cc->find("Std_Eye_Occlusion_L") && cc_lid_shell(*cc, "Std_Cornea_R") == nullptr);
        world::EyeLook right = *cornea.eye;
        cc_lid_shade(*cc, "Std_Cornea_R", 0.0f, unknown_open, unknown_open, right);
        GIANT_CHECK(right == *cornea.eye && right.lid_shade == 0.0f);
        world::EyeLook unknown = *cornea.eye;
        cc_lid_shade(*cc, "Std_Cornea_L", std::numeric_limits<float>::quiet_NaN(), 0.1f, -0.1f, unknown);
        GIANT_CHECK(unknown == *cornea.eye);
    }
    // The tear line: from the shell on its own side, as strong as its Opacity is of 0.1.
    if (cornea.eye) {
        world::EyeLook wet = *cornea.eye;
        cc_tear_line(*cc, "Std_Cornea_L", -90.0f, wet);
        GIANT_CHECK(wet.tear_line == 1.0f && wet.lid_angle == -90.0f && wet.tear_width == world::EyeLook{}.tear_width);
        CcCharacter changed = *cc;
        for (const double opacity : {0.05, 0.0, 5.0, -1.0}) {
            changed.materials.at("Std_Tearline_L").numbers["Opacity"] = opacity;
            world::EyeLook look = *cornea.eye;
            cc_tear_line(changed, "Std_Cornea_L", 180.0f, look);
            GIANT_CHECK(std::abs(look.tear_line - static_cast<float>(std::clamp(opacity / 0.1, 0.0, 1.0))) < 1e-6f);
        }
        world::EyeLook none = *cornea.eye;
        cc_tear_line(*cc, "Std_Cornea_R", 0.0f, none); // (no shell on that side)
        cc_tear_line(*cc, "Std_Cornea_L", std::numeric_limits<float>::quiet_NaN(), none);
        GIANT_CHECK(none == *cornea.eye && none.tear_line == 0.0f);
    }
    // The lids' shade and the tear line: the eye's look gives them.
    world::Material shell;
    GIANT_CHECK(apply_cc_material(of("Std_Eye_Occlusion_L"), "Std_Eye_Occlusion_L", folder.name, false, false, shell, warnings).hidden);
    GIANT_CHECK(apply_cc_material(of("Std_Tearline_L"), "Std_Tearline_L", folder.name, false, false, shell, warnings).hidden);

    // Teeth are wet and no metal; a tongue is flesh.
    world::Material teeth;
    teeth.metallic = 0.5f;
    apply_cc_material(of("Std_Upper_Teeth"), "Std_Upper_Teeth", folder.name, false, false, teeth, warnings);
    GIANT_CHECK(teeth.roughness == 0.4f && teeth.metallic == 0.0f && !teeth.skin);
    GIANT_CHECK(std::abs(teeth.base_color.x - world::Material{}.base_color.x * 0.7f) < 1e-6f); // (dimmed as its shader dims it)
    // With a colour map its shader's shading is worked into that: teeth and gums apart, darker to
    // the back (the upper teeth by the gradient's green), and the plain colour left alone.
    {
        for (const char* file : {"teeth.png", "gums.png", "grad.png", "head.png", "head_MNAO.png"}) folder.put(file);
        std::vector<std::string> said; // (the body's own missing maps are said again: not this check's)
        CcMaterial upper = of("Std_Upper_Teeth");
        upper.base_color = "textures/teeth.png";
        upper.gums_mask = "textures/gums.png";
        upper.gradient_ao = "textures/grad.png";
        upper.numbers = {{"Is Upper Teeth", 1.0}, {"Teeth Brightness", 0.659}, {"Teeth Desaturation", -0.213}, {"Gums Brightness", 0.616},
                         {"Gums Desaturation", 0.25},  {"Front AO", 1.5},          {"Back AO", 0.5}};
        world::Material shaded;
        apply_cc_material(upper, "Std_Upper_Teeth", folder.name, false, false, shaded, said);
        const world::ColourShade& s = shaded.maps.shade;
        GIANT_CHECK(shaded.base_color.x == 1.0f && s.kinds.ends_with("textures/gums.png") && s.gradient.ends_with("textures/grad.png"));
        GIANT_CHECK(s.gradient_channel == 1 && s.front == 1.5f && s.back == 0.5f);
        // (A saturation is 1 less its desaturation: over 1 for one under 0.)
        GIANT_CHECK(std::abs(s.brightness[0] - 0.659f) < 1e-6f && std::abs(s.saturation[0] - 1.213f) < 1e-6f && std::abs(s.brightness[1] - 0.616f) < 1e-6f &&
                    s.saturation[1] == 0.75f);
        // The lower teeth by its red; without the gradient image the front all over, and no gums.
        upper.numbers["Is Upper Teeth"] = 0.0;
        upper.gradient_ao.clear();
        upper.gums_mask.clear();
        world::Material lower;
        apply_cc_material(upper, "Std_Lower_Teeth", folder.name, false, false, lower, said);
        GIANT_CHECK(lower.maps.shade.gradient_channel == 0 && lower.maps.shade.back == 1.5f && lower.maps.shade.kinds.empty() &&
                    lower.maps.shade.brightness[1] == lower.maps.shade.brightness[0]);
        // A tongue by the gradient's blue; a head's mouth, nostrils and lips by their numbers.
        CcMaterial wet = of("Std_Tongue");
        wet.base_color = "textures/teeth.png";
        wet.gradient_ao = "textures/grad.png";
        wet.numbers["_Desaturation"] = 0.05;
        wet.numbers["Front AO"] = 1.0;
        wet.numbers["Back AO"] = 0.0;
        world::Material licked;
        apply_cc_material(wet, "Std_Tongue", folder.name, false, false, licked, said);
        GIANT_CHECK(licked.maps.shade.gradient_channel == 2 && licked.maps.shade.back == 0.0f && licked.maps.shade.front == 1.0f &&
                    std::abs(licked.maps.shade.saturation[0] - 0.95f) < 1e-6f && licked.skin.has_value());
        CcMaterial head = of("Std_Skin_Body");
        head.shader = CcShader::skin;
        head.base_color = "textures/head.png";
        head.mouth_cavity = "textures/head_MNAO.png";
        head.numbers = {{"Inner Mouth Ao", 2.5}, {"Nostril Ao", 3.5}, {"Lips Gap Ao", 0.0}};
        world::Material face;
        apply_cc_material(head, "Std_Skin_Head", folder.name, false, false, face, said);
        GIANT_CHECK(face.maps.shade.hollows.ends_with("textures/head_MNAO.png") && face.maps.shade.hollow_power[0] == 2.5f &&
                    face.maps.shade.hollow_power[1] == 3.5f && face.maps.shade.hollow_power[2] == 0.0f);
        // Its second layers: the colour's kept though its strength is 0 (the card can turn it up),
        // the normal's only over a normal map.
        folder.put("head_BCB.png");
        folder.put("head_NB.png");
        head.color_blend = "textures/head_BCB.png";
        head.normal_blend = "textures/head_NB.png";
        head.numbers["NormalMap Blend Strength"] = 0.5;
        world::Material layered;
        layered.maps.normal = "from_the_fbx_N.png";
        apply_cc_material(head, "Std_Skin_Head", folder.name, false, false, layered, said);
        GIANT_CHECK(layered.maps.shade.overlay.ends_with("textures/head_BCB.png") && layered.maps.shade.overlay_strength == 0.0f &&
                    layered.maps.normal_second.ends_with("textures/head_NB.png") && layered.maps.normal_second_strength == 0.5f);
        // Where its pores show and its light spreads: the skin look's masks (the pores' only with a pore map).
        folder.put("head_MicroNMask.png");
        folder.put("head_SSSMap.png");
        head.micro_normal_mask = "textures/head_MicroNMask.png";
        head.sss_map = "textures/head_SSSMap.png";
        world::Material masked;
        apply_cc_material(head, "Std_Skin_Head", folder.name, false, false, masked, said);
        GIANT_CHECK(masked.skin && masked.skin->spread_mask.ends_with("textures/head_SSSMap.png") &&
                    masked.skin->detail_mask.empty() == masked.skin->detail_normal.empty());
        {
            // With no pore map, no pore mask: not set, not said, and not in a game's package.
            CcMaterial smooth = head;
            smooth.micro_normal.clear();
            std::vector<std::string> quiet; // (the body's missing files are said here too: only what names these counts)
            const auto says = [&quiet](const char* what) {
                return std::count_if(quiet.begin(), quiet.end(), [what](const std::string& w) { return w.find(what) != std::string::npos; });
            };
            world::Material bare_skin;
            apply_cc_material(smooth, "Std_Skin_Head", folder.name, false, false, bare_skin, quiet);
            GIANT_CHECK(bare_skin.skin && bare_skin.skin->detail_mask.empty() && bare_skin.skin->detail_normal.empty() && says("MicroNMask") == 0);
            CcCharacter one;
            one.materials["Std_Skin_Head"] = smooth;
            const std::vector<std::string> named = cc_image_names(one);
            GIANT_CHECK(std::find(named.begin(), named.end(), "textures/head_MicroNMask.png") == named.end() &&
                        std::find(named.begin(), named.end(), "textures/head_SSSMap.png") != named.end());
            // A head's Blend layer takes the place of a second colour layer of no strength; one of
            // some strength keeps it, and that is said.
            folder.put("head_blend.png");
            smooth.blend = "textures/head_blend.png";
            smooth.blend_mode = "Overlay";
            smooth.blend_strength = 40.0;
            world::Material blended;
            apply_cc_material(smooth, "Std_Skin_Head", folder.name, false, false, blended, quiet);
            GIANT_CHECK(says("Blend layer") == 0 && blended.maps.shade.overlay.ends_with("textures/head_blend.png") &&
                        std::abs(blended.maps.shade.overlay_strength - 0.4f) < 1e-6f && !blended.maps.shade.overlay_multiplies);
            smooth.numbers["BaseColor Blend2 Strength"] = 0.5;
            world::Material kept_layer;
            apply_cc_material(smooth, "Std_Skin_Head", folder.name, false, false, kept_layer, quiet);
            GIANT_CHECK(says("already has a second colour layer") == 1 &&
                        kept_layer.maps.shade.overlay.ends_with("textures/head_BCB.png") && kept_layer.maps.shade.overlay_strength == 0.5f);
        }
        head.micro_normal = "textures/pores.png";
        world::Material pored;
        apply_cc_material(head, "Std_Skin_Head", folder.name, false, false, pored, said);
        GIANT_CHECK(pored.skin && pored.skin->detail_mask.ends_with("textures/head_MicroNMask.png"));
        {
            CcCharacter with_masks;
            with_masks.materials["Std_Skin_Head"] = head;
            const std::vector<std::string> named_masks = cc_image_names(with_masks);
            GIANT_CHECK(std::find(named_masks.begin(), named_masks.end(), "textures/head_SSSMap.png") != named_masks.end());
        }
        head.color_blend.clear();
        head.normal_blend.clear();
        // (All three at 0: nothing to work in, so no shade and the image not asked for.)
        head.numbers = {{"Inner Mouth Ao", 0.0}, {"Nostril Ao", 0.0}, {"Lips Gap Ao", 0.0}};
        world::Material unshaded;
        apply_cc_material(head, "Std_Skin_Head", folder.name, false, false, unshaded, said);
        GIANT_CHECK(!unshaded.maps.shade.kept());
        // The export's images are copied along with the character.
        CcCharacter mouth;
        mouth.materials["Std_Upper_Teeth"] = upper;
        mouth.materials["Std_Upper_Teeth"].gums_mask = "textures/gums.png";
        mouth.materials["Std_Skin_Head"] = head;
        const std::vector<std::string> named = cc_image_names(mouth);
        GIANT_CHECK(std::find(named.begin(), named.end(), "textures/gums.png") != named.end() &&
                    std::find(named.begin(), named.end(), "textures/head_MNAO.png") != named.end());
    }
    world::Material tongue;
    apply_cc_material(of("Std_Tongue"), "Std_Tongue", folder.name, false, false, tongue, warnings);
    GIANT_CHECK(tongue.skin.has_value() && tongue.skin->strength == 0.6f && tongue.roughness == 0.3f);
    // (Its gloss from its Front Specular, 0.259^0.157, no roughness scales.)
    GIANT_CHECK(tongue.skin && std::abs(tongue.skin->gloss - 0.80908f) < 1e-4f);

    // Hair: cards cut out by the opacity map, lit as hair, from both sides.
    world::Material hair;
    part = apply_cc_material(of("Hair_Transparency"), "Hair_Transparency", folder.name, false, true, hair, warnings);
    GIANT_CHECK(part.cut_out && !part.hidden && hair.hair_cards.has_value() && hair.two_sided && hair.alpha_cutoff == 0.3f);
    GIANT_CHECK(hair.maps.base_color == folder.at("hair.png") && hair.maps.opacity == folder.at("hair_Opacity.png"));
    // Lashes have no shader of their own: cut out by their opacity map, hair by their name.
    world::Material lash;
    part = apply_cc_material(of("Std_Eyelash"), "Std_Eyelash", folder.name, false, true, lash, warnings);
    GIANT_CHECK(part.cut_out && lash.hair_cards.has_value() && lash.maps.opacity == folder.at("lash_Opacity.png"));
    GIANT_CHECK(lash.alpha_cutoff == 0.2f); // (thin strokes painted to be blended)
    // An opacity image that is the colour image is that image's own alpha; a huge number is held in range.
    CcMaterial same = of("Std_Eyelash");
    same.opacity = same.base_color;
    same.numbers["Iris UV Radius"] = 1e300;
    world::Material one;
    part = apply_cc_material(same, "Std_Eyelash", folder.name, false, true, one, warnings);
    GIANT_CHECK(one.maps.opacity.empty() && !part.cut_out);
    // A plain metal with no metalness map keeps the file's value; skin by its name alone is skin.
    world::Material buckle;
    buckle.metallic = 1.0f;
    apply_cc_material(of("Shirt"), "Buckle", folder.name, false, false, buckle, warnings);
    GIANT_CHECK(buckle.metallic == 1.0f && !buckle.skin);
    world::Material game_skin;
    part = apply_cc_material(of("Shirt"), "Ga_Skin_Body", folder.name, false, false, game_skin, warnings);
    GIANT_CHECK(game_skin.skin.has_value() && part.solid);
    // A plain material with nothing to cut it by stays solid.
    world::Material shirt;
    part = apply_cc_material(of("Shirt"), "Shirt", folder.name, false, false, shirt, warnings);
    GIANT_CHECK(!part.cut_out && !part.hidden && shirt.alpha_cutoff == 0.0f && shirt.maps.empty() && !shirt.skin);
    GIANT_CHECK(warnings.empty());
}

// RLHair as a Character Creator 5 export writes it (the keys are the export's; the numbers made up).
const char* k_hair_json = R"({
  "Doll": {
    "Object": {
      "Doll": {
        "Meshes": {
          "Long_Hair": {
            "Materials": {
              "Hair_Transparency": {
                "Node Type": "Hair", "Two Side": true,
                "Textures": {
                  "Base Color": {"Texture Path": "./textures/hair_Diffuse.png"},
                  "Opacity": {"Texture Path": "./textures/hair_Opacity.png"},
                  "Roughness": {"Texture Path": "./textures/hair_roughness.png"},
                  "Blend": {"Texture Path": "./textures/hair_blend_multiply.png", "Strength": 80.0, "Blend Mode": "Multiply"},
                  "AO": {"Texture Path": "./textures/hair_ao.png"}
                },
                "Custom Shader": {
                  "Shader Name": "RLHair",
                  "Image": {
                    "Hair Specular Mask Map": {"Texture Path": "./textures/hair_HSpecMap.png"},
                    "Hair Root Map": {"Texture Path": "./textures/hair_Hair Root Map.png"},
                    "Hair ID Map": {"Texture Path": "./textures/hair_Hair ID Map.png"},
                    "Hair Flow Map": {"Texture Path": "./textures/hair_Hair Flow Map.png"}
                  },
                  "Variable": {
                    "TangentVectorColor": [255.0, 0.0, 0.0], "TangentMapFlipGreen": 1.0,
                    "AO Map Occlude All Lighting": 0.75, "Diffuse Strength": 0.9,
                    "Hair Roughness Map Strength": 0.64, "Hair Specular Map Strength": 0.5,
                    "Specular Strength": 1.25, "Secondary Specular Strength": 0.5, "Transmission Strength": 0.1,
                    "VertexGrayToColor": [20.0, 10.0, 5.0], "VertexColorStrength": 0.5,
                    "ActiveChangeHairColor": 1.0, "BaseColorMapStrength": 1.0,
                    "RootColor": [51.0, 102.0, 204.0], "TipColor": [255.0, 0.0, 0.0],
                    "RootTipBlendMode": 0.0, "UseRootTipColor": 0.5,
                    "RootColorStrength": 1.0, "TipColorStrength": 0.5, "InvertRootTip": 0.0,
                    "_1st Dye Color": [0.0, 255.0, 0.0], "_1st Dye Strength": 0.25,
                    "_1st Dye Distribution from Grayscale": [204.0, 51.0, 102.0], "_1st BlendMode": 0.0,
                    "Mask 1st Dye by RootMap": 0.5, "Invert 1st Dye RootMap Mask": 0.25, "_1st Dye add Specular": 0.0,
                    "_2nd Dye Color": [0.0, 0.0, 255.0], "_2nd Dye Strength": 3.0,
                    "_2nd Dye Distribution from Grayscale": [0.0, 25.5, 51.0],
                    "Mask 2nd Dye by RootMap": 0.0, "Invert 2nd Dye RootMap Mask": 0.0,
                    "BlackColor Reflection Offset X": 0.5, "BlackColor Reflection Offset Z": -0.125,
                    "WhiteColor Reflection Offset Z": 0.75, "padding c5w": 0.0
                  }
                }
              },
              "Hair_Plain": {
                "Textures": {"Base Color": {"Texture Path": "./textures/hair_Diffuse.png"}},
                "Custom Shader": {"Shader Name": "RLHair",
                                  "Image": {"Hair Flow Map": {"Texture Path": "../outside/flow.png"}},
                                  "Variable": {"InvertRootTip": 1.0, "RootColor": [255.0, 0.0, 0.0], "TipColor": [0.0, 0.0, 255.0],
                                               "Invert 1st Dye RootMap Mask": 0.25}}
              }
            }
          }
        }
      }
    }
  }
})";

GIANT_TEST("character creator: the eyes' pink inner corners are found under the tear line's shells") {
    // Quads of four corners each: position about (x, y), uv box (u, v) to (u + du, v + dv).
    geometry::TriangleMesh mesh;
    std::vector<u16> materials;
    const auto quad = [&](u16 material, float x, float y, float size, float u, float v, float du, bool split = false) {
        const auto corner = [&](float cx, float cy) {
            geometry::Vertex k{};
            k.position = {x + cx * size, y + cy * size, 0.0f};
            k.uv = {u + cx * du, v + cy * du};
            mesh.vertices.push_back(k);
            return static_cast<u32>(mesh.vertices.size() - 1);
        };
        const u32 a = corner(0, 0), b = corner(1, 0), c = corner(1, 1);
        // (split: the second triangle's shared corners are vertices of their own, as a hard edge makes them.)
        const u32 a2 = split ? corner(0, 0) : a, c2 = split ? corner(1, 1) : c, d = corner(0, 1);
        for (const u32 i : {a, b, c, a2, c2, d}) mesh.indices.push_back(i);
        materials.insert(materials.end(), {material, material});
    };
    constexpr u16 skin = 0, left = 1, right = 2, other = 3;
    quad(left, 1.0f, 0.0f, 1.0f, 0, 0, 1);
    quad(right, -2.0f, 0.0f, 1.0f, 0, 0, 1);
    quad(skin, 0.95f, 0.0f, 0.1f, 0.875f, 0.5f, 0.0625f, true); // her left corner, in two triangles parted in the mesh alone
    quad(skin, -1.05f, 0.0f, 0.1f, 1.0625f, 0.5f, 0.0625f);     // her right: its uvs one along
    quad(skin, 1.0f, 0.0f, 3.0f, 0.25f, 0.25f, 0.25f);          // a cheek: touches the shell, and reaches away
    quad(other, 1.0f, 0.0f, 0.1f, 0.0f, 0.0f, 0.1f);            // not skin
    const std::vector<u16> shells{left, right};
    const auto found = cc_eye_corners(mesh, materials, skin, shells);
    GIANT_CHECK(found.size() == 2);
    if (found.size() == 2) {
        GIANT_CHECK((found[0] == std::array<float, 4>{0.875f, 0.5f, 0.9375f, 0.5625f}));
        GIANT_CHECK((found[1] == std::array<float, 4>{0.0625f, 0.5f, 0.125f, 0.5625f}));
    }
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, std::span(shells).first(1)).size() == 1);
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, {}).empty() && cc_eye_corners(mesh, materials, 9, shells).empty());
    // One material with both eyes' shells in it: each measured by itself, not by the gap between them.
    std::vector<u16> joined = materials;
    std::replace(joined.begin(), joined.end(), right, left);
    quad(skin, 1.9f, 0.9f, 0.5f, 0.75f, 0.0f, 0.0625f); // (a socket: past a fifth of one shell, within one of both)
    joined.insert(joined.end(), {skin, skin});
    GIANT_CHECK(cc_eye_corners(mesh, joined, skin, std::span(shells).first(1)) == found);
    // Other skin painted in part among a corner: it is left alone.
    quad(skin, 5.0f, 5.0f, 0.5f, 0.90625f, 0.53125f, 0.0625f);
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, shells).size() == 1);
    mesh.indices.resize(mesh.indices.size() - 6);
    materials.resize(materials.size() - 2);
    const std::vector<u16> nowhere{7};
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, nowhere).empty() && cc_eye_corners({}, {}, skin, shells).empty());
    // At another size the same; a broken corner says nothing rather than something wrong.
    for (geometry::Vertex& v : mesh.vertices) v.position = {v.position.x * 0.01f, v.position.y * 0.01f, v.position.z * 0.01f};
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, shells) == found);
    mesh.vertices[8].uv.u = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(cc_eye_corners(mesh, materials, skin, shells).empty());
}

GIANT_TEST("character creator: hair takes its own maps and numbers: flow, root and ID maps, shine, light through it, "
           "root to tip colours and dyes") {
    const Folder folder("giant_cc_hair");
    for (const char* file : {"hair_Diffuse.png", "hair_Opacity.png", "hair_roughness.png", "hair_ao.png", "hair_Hair Root Map.png",
                             "hair_Hair ID Map.png", "hair_Hair Flow Map.png", "hair_HSpecMap.png", "hair_blend_multiply.png"}) {
        folder.put(file);
    }
    std::string error;
    const std::optional<CcCharacter> cc = read_cc_character(k_hair_json, error);
    GIANT_CHECK(cc.has_value() && error.empty());
    if (!cc) return;
    const CcMaterial* read = cc->find("Hair_Transparency");
    GIANT_CHECK(read != nullptr && read->shader == CcShader::hair && read->hair_node);
    if (read == nullptr) return;
    GIANT_CHECK(read->hair_flow == "textures/hair_Hair Flow Map.png" && read->hair_root == "textures/hair_Hair Root Map.png" &&
                read->hair_id == "textures/hair_Hair ID Map.png");
    GIANT_CHECK(read->triple("RootColor", {}) == (std::array<double, 3>{51.0, 102.0, 204.0}) &&
                read->triple("Nothing", {1.0, 2.0, 3.0}) == (std::array<double, 3>{1.0, 2.0, 3.0}) &&
                read->number("Specular Strength", 0.0) == 1.25);
    // A flow map outside the folder is no map at all.
    GIANT_CHECK(cc->find("Hair_Plain") != nullptr && cc->find("Hair_Plain")->hair_flow.empty());
    // A game's package takes hair's own maps along.
    const std::vector<std::string> images = cc_image_names(*cc);
    for (const char* named : {"textures/hair_Hair Flow Map.png", "textures/hair_Hair Root Map.png", "textures/hair_Hair ID Map.png",
                              "textures/hair_HSpecMap.png", "textures/hair_blend_multiply.png"}) {
        GIANT_CHECK(std::find(images.begin(), images.end(), named) != images.end());
    }

    std::vector<std::string> warnings;
    world::Material hair;
    const CcPart part = apply_cc_material(*read, "Hair_Transparency", folder.name, false, true, hair, warnings);
    GIANT_CHECK(part.cut_out && hair.hair_cards.has_value() && hair.two_sided && warnings.empty());
    if (!hair.hair_cards) return;
    const world::HairCardLook& h = *hair.hair_cards;
    GIANT_CHECK(h.flow_map == folder.at("hair_Hair Flow Map.png") && h.flow_green_down &&
                h.root_map == folder.at("hair_Hair Root Map.png") && h.id_map == folder.at("hair_Hair ID Map.png"));
    // Where it shines, and its Blend layer: multiplied into its colour by its strength.
    GIANT_CHECK(h.shine_mask == folder.at("hair_HSpecMap.png") && read->blend == "textures/hair_blend_multiply.png" &&
                hair.maps.shade.overlay == folder.at("hair_blend_multiply.png") && hair.maps.shade.overlay_multiplies &&
                std::abs(hair.maps.shade.overlay_strength - 0.8f) < 1e-6f);
    {
        // A Blend layer of the Overlay mode is laid as one; of a mode that is not drawn, left out and said;
        // of no strength, nothing; with no colour image to work it into, said.
        CcMaterial other = *read;
        std::vector<std::string> said;
        world::Material m;
        other.blend_mode = "Overlay";
        apply_cc_material(other, "Hair_Transparency", folder.name, false, true, m, said);
        GIANT_CHECK(said.empty() && !m.maps.shade.overlay.empty() && !m.maps.shade.overlay_multiplies);
        other.blend_mode.clear(); // (no mode given: Character Creator's usual, Multiply)
        m = {};
        apply_cc_material(other, "Hair_Transparency", folder.name, false, true, m, said);
        GIANT_CHECK(said.empty() && m.maps.shade.overlay_multiplies);
        {
            // A game's package takes it along where it is drawn (its colour image the model's own too), and not otherwise.
            CcCharacter one;
            CcMaterial packed = other;
            packed.base_color.clear();
            one.materials["Hair_Transparency"] = packed;
            std::vector<std::string> named = cc_image_names(one);
            GIANT_CHECK(std::find(named.begin(), named.end(), "textures/hair_blend_multiply.png") != named.end());
            one.materials["Hair_Transparency"].blend_mode = "Addition";
            named = cc_image_names(one);
            GIANT_CHECK(std::find(named.begin(), named.end(), "textures/hair_blend_multiply.png") == named.end());
        }
        other.blend_mode = "Addition";
        m = {};
        apply_cc_material(other, "Hair_Transparency", folder.name, false, true, m, said);
        GIANT_CHECK(said.size() == 1 && said[0].find("Addition") != std::string::npos && m.maps.shade.overlay.empty());
        said.clear();
        other.blend_mode = "Multiply";
        other.blend_strength = 0.0;
        m = {};
        apply_cc_material(other, "Hair_Transparency", folder.name, false, true, m, said);
        GIANT_CHECK(said.empty() && m.maps.shade.empty() && !m.maps.shade.kept());
        other.blend_strength = 100.0;
        other.base_color.clear();
        m = {};
        apply_cc_material(other, "Hair_Transparency", folder.name, false, true, m, said);
        GIANT_CHECK(said.size() == 1 && said[0].find("no colour image") != std::string::npos && m.maps.shade.overlay.empty());
    }
    // Its shine, as Character Creator's: specular, secondary, transmission (twice, the engine's scale), occlusion.
    GIANT_CHECK(h.shine == 1.25f && h.second_shine == 0.5f && std::abs(h.backlight - 0.2f) < 1e-6f && h.depth_shade == 0.75f);
    GIANT_CHECK(h.id_shift_dark == -0.125f && h.id_shift_light == 0.5f); // (the light's 0.75 within range)
    GIANT_CHECK(h.root_darkness == 0.0f); // (its roots are painted)
    // Colours in bytes, by their strengths; "change hair colour" on.
    GIANT_CHECK(h.recolor == 1.0f && h.root_tip == 0.5f);
    GIANT_CHECK(std::abs(h.root_color.x - 0.2f) < 1e-6f && std::abs(h.root_color.y - 0.4f) < 1e-6f &&
                std::abs(h.root_color.z - 0.8f) < 1e-6f);
    GIANT_CHECK(std::abs(h.tip_color.x - 0.5f) < 1e-6f && h.tip_color.y == 0.0f && h.tip_color.z == 0.0f);
    // The shade painted on its vertices: how strong, and its colour in bytes.
    GIANT_CHECK(h.painted == 0.5f && std::abs(h.painted_color.x - 20.0f / 255.0f) < 1e-6f &&
                std::abs(h.painted_color.y - 10.0f / 255.0f) < 1e-6f && std::abs(h.painted_color.z - 5.0f / 255.0f) < 1e-6f);
    // A dye's range in order, in the ID map's 0 to 1; its strength in range.
    const world::HairDye& first = h.dyes[0];
    GIANT_CHECK((first.color == Vec3{0.0f, 1.0f, 0.0f}) && first.strength == 0.25f && std::abs(first.from - 0.2f) < 1e-6f &&
                std::abs(first.peak - 0.4f) < 1e-6f && std::abs(first.to - 0.8f) < 1e-6f && first.root_mask == 0.5f &&
                first.root_mask_invert == 0.25f);
    GIANT_CHECK(h.dyes[1].strength == 1.0f && h.dyes[1].from == 0.0f && std::abs(h.dyes[1].to - 0.2f) < 1e-6f);
    // The roughness map's strength by its square root; the colour by its diffuse strength.
    GIANT_CHECK(std::abs(hair.roughness - 0.8f) < 1e-6f && std::abs(hair.base_color.x - 0.9f) < 1e-6f);
    // Saved and loaded as the look it is.
    world::Scene scene;
    world::Entity e;
    e.name = "Hair";
    e.material = hair;
    scene.add(e);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.find(1) != nullptr && loaded.find(1)->material.hair_cards == hair.hair_cards);

    // Without the maps or the numbers: the engine's own look, but for the root to tip colours read the
    // other way round (InvertRootTip) and the flow map left out (outside the folder).
    world::Material plain;
    apply_cc_material(*cc->find("Hair_Plain"), "Hair_Plain", folder.name, false, true, plain, warnings);
    GIANT_CHECK(plain.hair_cards.has_value());
    if (!plain.hair_cards) return;
    world::HairCardLook expected;
    expected.root_color = {0.0f, 0.0f, 1.0f};
    expected.tip_color = {1.0f, 0.0f, 0.0f};
    expected.dyes[0].root_mask_invert = 0.75f;
    expected.dyes[1].root_mask_invert = 1.0f;
    GIANT_CHECK(*plain.hair_cards == expected && plain.hair_cards->flow_map.empty() && !plain.hair_cards->flow_green_down);
}

GIANT_TEST("character creator: hair standing with nothing to play keeps the shade painted on its vertices, and says so only when it is not drawn") {
    using geometry::testing::fbx_with;
    // The strip's first quad the body, its second hair painted black but for its two far corners.
    std::string text = testing::face_fbx();
    text = fbx_with(text, "Material::Std_Skin_Head", "Material::Hair_Transparency");
    text = fbx_with(text, "LayerElementMaterial: 0 {",
                    "LayerElementColor: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"Col\"\n\t\t\tMappingInformationType: \"ByPolygonVertex\"\n"
                    "\t\t\tReferenceInformationType: \"Direct\"\n\t\t\tColors: *32 {\n\t\t\t\ta: 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,"
                    "0,0,0,1,1,1,1,1,1,1,1,1,0,0,0,1\n\t\t\t}\n\t\t}\n\t\tLayerElementMaterial: 0 {");
    text = fbx_with(text, "LayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"",
                    "LayerElement:  {\n\t\t\t\tType: \"LayerElementColor\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n\t\t\tLayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"");
    const Folder folder("giant_cc_painted_hair");
    for (const char* file : {"hair_Diffuse.png", "hair_Opacity.png"}) folder.put(file);
    { std::ofstream(folder.dir / "Doll.fbx", std::ios::binary) << text; }
    { std::ofstream(folder.dir / "Doll.json", std::ios::binary) << k_hair_json; }
    rhi::DeviceDesc desc;
    desc.backend = rhi::Backend::null;
    auto device = rhi::create_device(desc);
    auto renderer = render::Renderer::create(*device);
    GIANT_CHECK(renderer != nullptr);
    if (renderer == nullptr) return;
    MeshLibrary meshes{renderer.get()};
    const std::string file = (folder.dir / "Doll.fbx").generic_string();
    const MeshLibrary::Loaded loaded = meshes.load(file);
    GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->parts.size() == 2);
    if (loaded.mesh == nullptr || loaded.mesh->parts.size() != 2) {
        std::fprintf(stderr, "    %s\n", loaded.error.c_str());
        return;
    }
    usize hairs = 0;
    for (const MeshLibrary::Part& part : loaded.mesh->parts) {
        const geometry::ClusterMesh* mesh = renderer->mesh(part.id);
        GIANT_CHECK(mesh != nullptr);
        if (mesh == nullptr) continue;
        if (part.name != "Hair_Transparency") {
            GIANT_CHECK(mesh->paint == 0); // (grows as before)
            continue;
        }
        ++hairs;
        GIANT_CHECK(part.material && part.material->hair_cards && part.material->hair_cards->painted == 0.5f);
        GIANT_CHECK(mesh->paint == geometry::k_paint_in_words && mesh->grow.size() == mesh->vertices.size());
        usize black = 0, white = 0;
        for (const u32 word : mesh->grow) {
            black += geometry::unpack_paint(word) == 0xFF000000u ? 1u : 0u;
            white += geometry::unpack_paint(word) == geometry::k_no_paint ? 1u : 0u;
        }
        GIANT_CHECK(black == 2 && white == 2);
    }
    GIANT_CHECK(hairs == 1 && !warned(loaded.mesh->warnings, "painted on its vertices"));
    // Without the JSON it is no hair card: said, and the mesh grows as any.
    std::filesystem::remove(folder.dir / "Doll.json");
    const MeshLibrary::Loaded plain = meshes.reload(file);
    GIANT_CHECK(plain.mesh != nullptr && warned(plain.mesh->warnings, "only drawn on hair cards"));
    for (usize p = 0; plain.mesh != nullptr && p < plain.mesh->parts.size(); ++p) {
        const geometry::ClusterMesh* mesh = renderer->mesh(plain.mesh->parts[p].id);
        GIANT_CHECK(mesh != nullptr && mesh->paint == 0);
    }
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

namespace {

// A flat mesh of quads in a row, each run of them a material of its own (name, quads), with uvs.
std::string parts_fbx(const std::vector<std::pair<const char*, int>>& materials) {
    int quads = 0;
    for (const auto& m : materials) quads += m.second;
    std::string vertices, indices, uvs, of;
    for (int q = 0; q < quads; ++q) {
        const std::string x0 = std::to_string(q * 10), x1 = std::to_string(q * 10 + 10);
        vertices += std::string(q ? "," : "") + x0 + ",0,0," + x1 + ",0,0," + x1 + ",0,10," + x0 + ",0,10";
        const int v = q * 4;
        indices += std::string(q ? "," : "") + std::to_string(v) + "," + std::to_string(v + 1) + "," + std::to_string(v + 2) + "," +
                   std::to_string(-(v + 3) - 1);
        uvs += std::string(q ? "," : "") + "0,0,1,0,1,1,0,1";
    }
    std::string objects, links;
    int quad = 0;
    for (usize m = 0; m < materials.size(); ++m) {
        for (int q = 0; q < materials[m].second; ++q, ++quad) of += std::string(quad ? "," : "") + std::to_string(m);
        const std::string id = std::to_string(400 + m);
        objects += "\tMaterial: " + id + ", \"Material::" + materials[m].first + "\", \"\" {\n\t\tVersion: 102\n\t\tShadingModel: \"phong\"\n\t}\n";
        links += "\tC: \"OO\"," + id + ",200\n";
    }
    return "; FBX 7.4.0 project file\nFBXHeaderExtension:  {\n\tFBXHeaderVersion: 1003\n\tFBXVersion: 7400\n}\n"
           "GlobalSettings:  {\n\tVersion: 1000\n\tProperties70:  {\n\t\tP: \"UpAxis\", \"int\", \"Integer\", \"\",2\n"
           "\t\tP: \"UnitScaleFactor\", \"double\", \"Number\", \"\",1\n\t}\n}\n"
           "Objects:  {\n\tGeometry: 100, \"Geometry::Body\", \"Mesh\" {\n\t\tVertices: *" + std::to_string(quads * 12) + " {\n\t\t\ta: " + vertices +
           "\n\t\t}\n\t\tPolygonVertexIndex: *" + std::to_string(quads * 4) + " {\n\t\t\ta: " + indices +
           "\n\t\t}\n\t\tLayerElementUV: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"map1\"\n\t\t\tMappingInformationType: \"ByPolygonVertex\"\n"
           "\t\t\tReferenceInformationType: \"Direct\"\n\t\t\tUV: *" + std::to_string(quads * 8) + " {\n\t\t\t\ta: " + uvs +
           "\n\t\t\t}\n\t\t}\n\t\tLayerElementMaterial: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"\"\n"
           "\t\t\tMappingInformationType: \"ByPolygon\"\n\t\t\tReferenceInformationType: \"IndexToDirect\"\n\t\t\tMaterials: *" +
           std::to_string(quads) + " {\n\t\t\t\ta: " + of +
           "\n\t\t\t}\n\t\t}\n\t\tLayer: 0 {\n\t\t\tVersion: 100\n\t\t\tLayerElement:  {\n\t\t\t\tType: \"LayerElementUV\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n"
           "\t\t\tLayerElement:  {\n\t\t\t\tType: \"LayerElementMaterial\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n\t\t}\n\t}\n"
           "\tModel: 200, \"Model::Body\", \"Mesh\" {\n\t\tVersion: 232\n\t}\n" + objects +
           "}\nConnections:  {\n\tC: \"OO\",200,0\n\tC: \"OO\",100,200\n" + links + "}\n";
}

} // namespace

GIANT_TEST("character creator: a character's parts: skin first, the eye's shells and the eyeball under its cornea no parts at all") {
    const Folder folder("giant_cc_parts");
    for (const char* file : {"eye.png", "hair.png", "hair_Opacity.png", "lash.png", "lash_Opacity.png", "body_Normal.png",
                             "body_Roughness.png", "body_Metallic.png", "body_AO.png", "pores.png"}) {
        folder.put(file);
    }
    // The hair has the most triangles, as a head of it does.
    const std::vector<std::pair<const char*, int>> materials = {
        {"Hair_Transparency", 6}, {"Std_Skin_Body", 3}, {"Std_Nails", 1},       {"Std_Eye_L", 1},      {"Std_Cornea_L", 1},
        {"Std_Eye_Occlusion_L", 1}, {"Std_Tearline_L", 1}, {"Std_Upper_Teeth", 1}, {"Std_Tongue", 1}, {"Std_Eyelash", 1},
        {"Shirt", 2}};
    { std::ofstream(folder.dir / "Hero.fbx", std::ios::binary) << parts_fbx(materials); }
    { std::ofstream(folder.dir / "Hero.json", std::ios::binary) << k_json; }
    MeshLibrary meshes{nullptr};
    const MeshLibrary::Loaded loaded = meshes.load((folder.dir / "Hero.fbx").generic_string());
    GIANT_CHECK(loaded.mesh != nullptr);
    if (loaded.mesh == nullptr) {
        std::fprintf(stderr, "    %s\n", loaded.error.c_str());
        return;
    }
    const MeshLibrary::Mesh& mesh = *loaded.mesh;
    GIANT_CHECK(mesh.character_creator == "G3Plus" && mesh.file_materials == 11);
    const auto part = [&](const char* name) -> const MeshLibrary::Part* {
        for (const MeshLibrary::Part& p : mesh.parts) {
            if (p.name == name) return &p;
        }
        return nullptr;
    };
    // Eight parts of the eleven materials: the lids' shade, the tear line and the eyeball are none.
    GIANT_CHECK(mesh.parts.size() == 8 && part("Std_Eye_Occlusion_L") == nullptr && part("Std_Tearline_L") == nullptr &&
                part("Std_Eye_L") == nullptr);
    if (mesh.parts.size() != 8) return;
    // The body's skin is the entity's own look, though the hair has more triangles.
    GIANT_CHECK(mesh.parts[0].name == "Std_Skin_Body" && !mesh.parts[0].hidden && !mesh.parts[0].cut_out);
    GIANT_CHECK(mesh.material && mesh.material->skin.has_value() && mesh.material->maps.normal == folder.at("body_Normal.png"));
    const MeshLibrary::Part* cornea = part("Std_Cornea_L");
    GIANT_CHECK(cornea != nullptr && !cornea->hidden && !cornea->cut_out && cornea->material && cornea->material->eye.has_value());
    if (cornea != nullptr && cornea->material && cornea->material->eye) {
        // (Its quad lies flat: its uvs say nothing of which way its upper lid is, so it takes no
        // lid shade; cc_lid_shade and uv_up_angle are tested on their own.)
        GIANT_CHECK(cornea->material->eye->lid_shade == 0.0f);
    }
    const MeshLibrary::Part* hair = part("Hair_Transparency");
    GIANT_CHECK(hair != nullptr && hair->cut_out && hair->material && hair->material->hair_cards.has_value() &&
                hair->material->alpha_cutoff == 0.3f && hair->material->maps.opacity == folder.at("hair_Opacity.png"));
    const MeshLibrary::Part* lash = part("Std_Eyelash");
    GIANT_CHECK(lash != nullptr && lash->cut_out && lash->material && lash->material->hair_cards.has_value());
    const MeshLibrary::Part* nails = part("Std_Nails");
    GIANT_CHECK(nails != nullptr && nails->material && nails->material->skin.has_value());
    const MeshLibrary::Part* shirt = part("Shirt");
    GIANT_CHECK(shirt != nullptr && !shirt->cut_out && !shirt->hidden && shirt->material && !shirt->material->skin);
    GIANT_CHECK(!warned(mesh.warnings, "clear shell"));

    // An entity given the file takes the skin with its look, unless it gives its own.
    world::Material own;
    take_file_look(mesh, own, ai::Json::object());
    GIANT_CHECK(own.skin.has_value() && own.maps.roughness == folder.at("body_Roughness.png"));
    world::Material eyed;
    eyed.eye = world::EyeLook{};
    take_file_look(mesh, eyed, {{"eye", ai::Json::object()}});
    GIANT_CHECK(eyed.eye.has_value() && !eyed.skin);

    // With no colour map for the cornea the eyeball is the eye, and the cornea no part.
    std::filesystem::remove(folder.dir / "textures" / "eye.png");
    const MeshLibrary::Loaded again = meshes.reload((folder.dir / "Hero.fbx").generic_string());
    GIANT_CHECK(again.mesh != nullptr);
    if (again.mesh == nullptr) return;
    bool has_cornea = false, eyeball_eye = false;
    for (const MeshLibrary::Part& p : again.mesh->parts) {
        has_cornea = has_cornea || p.name == "Std_Cornea_L";
        eyeball_eye = eyeball_eye || (p.name == "Std_Eye_L" && p.material && p.material->eye.has_value() && !p.material->eye->painted);
    }
    GIANT_CHECK(!has_cornea && eyeball_eye && again.mesh->parts.size() == 8);
}

GIANT_TEST("character creator: a head's wrinkle block: three sets of maps, and rules that name their set and crease") {
    std::string error;
    const std::optional<CcCharacter> cc = read_cc_character(k_face_json, error);
    GIANT_CHECK(cc.has_value());
    if (!cc) return;
    const CcMaterial* body = cc->find("Std_Skin_Body");
    const CcMaterial* head = cc->find("Std_Skin_Head");
    GIANT_CHECK(body != nullptr && !body->wrinkles && head != nullptr && head->wrinkles.has_value());
    if (head == nullptr || !head->wrinkles) return;
    const CcWrinkles& w = *head->wrinkles;
    GIANT_CHECK(w.base_color[0] == "textures/wr_c1.png" && w.normal[0] == "textures/wr_n1.png" && w.roughness[0] == "textures/wr_r1.png");
    // (Paths out of the export's folder and what is no path are not followed.)
    GIANT_CHECK(w.normal[1] == "textures/wr_n2.png" && w.roughness[1].empty() && w.normal[2].empty() && w.roughness[2].empty());
    // A rule's first "wm" is its set, what follows its last the crease; its weight times the
    // whole's, 0 to 1 (1 where none is given). Names that say neither are left out.
    GIANT_CHECK(w.rules.size() == 5);
    if (w.rules.size() != 5) return;
    GIANT_CHECK(w.rules[0].set == 0 && w.rules[0].crease == "browRaiseInner_L" && w.rules[0].weight == 0.25f);
    GIANT_CHECK(w.rules[1].set == 1 && w.rules[1].crease == "browsDown_R" && w.rules[1].weight == 0.5f);
    GIANT_CHECK(w.rules[2].set == 2 && w.rules[2].crease == "lips_DL" && w.rules[2].weight == 1.0f);
    GIANT_CHECK(w.rules[3].set == 0 && w.rules[3].crease == "lips_DL" && w.rules[3].weight == 0.5f);
    GIANT_CHECK(w.rules[4].set == 1 && w.rules[4].crease == "jawOpen" && w.rules[4].weight == 0.5f);

    // The blend shapes that bring a crease on, by the extended face's names; none for what is not known.
    using Names = std::vector<std::string>;
    GIANT_CHECK(cc_crease_shapes("browRaiseInner_L") == Names{"Brow_Raise_In_L"} && cc_crease_shapes("blink_R") == Names{"Eye_Blink_R"});
    GIANT_CHECK((cc_crease_shapes("smile_R") == Names{"Mouth_Corner_Up_R", "Mouth_Corner_Pull_R"}));
    GIANT_CHECK((cc_crease_shapes("chinRaise_L") == Names{"Jaw_Chin_Raise_DL", "Jaw_Chin_Raise_UL"}));
    GIANT_CHECK(cc_crease_shapes("purse_UR") == Names{"Mouth_Lips_Purse_UR"} && cc_crease_shapes("jawOpen") == Names{"Jaw_Open"});
    GIANT_CHECK(cc_crease_shapes("jawOpen_L").empty() && cc_crease_shapes("smile").empty() && cc_crease_shapes("").empty() &&
                cc_crease_shapes("frown_L").empty() && cc_crease_shapes("_L").empty());

    // A game's files take the wrinkle maps along.
    const std::vector<std::string> images = cc_image_names(*cc);
    for (const char* image : {"textures/wr_c1.png", "textures/wr_n1.png", "textures/wr_r1.png", "textures/wr_n2.png"}) {
        GIANT_CHECK(std::find(images.begin(), images.end(), image) != images.end());
    }
    GIANT_CHECK(std::find(images.begin(), images.end(), "textures/wr_f1.png") == images.end()); // (flow maps are not used)

    // No maps at all, or no rule that can be read: no wrinkles.
    std::string text = k_face_json;
    const auto cut = [&](const char* from, const char* to) {
        const usize a = text.find(from);
        const usize b = text.find(to, a);
        if (a != std::string::npos && b != std::string::npos) text.erase(a, b - a);
    };
    cut("\"WrinkleRules\"", "\"WrinkleEaseStrength\"");
    auto none = read_cc_character(text, error);
    GIANT_CHECK(none.has_value() && none->find("Std_Skin_Head") != nullptr && !none->find("Std_Skin_Head")->wrinkles);
    text = k_face_json;
    cut("\"Diffuse_1\"", "\"Roughness_3\"");
    none = read_cc_character(text, error);
    GIANT_CHECK(none.has_value() && none->find("Std_Skin_Head") != nullptr && !none->find("Std_Skin_Head")->wrinkles);
}

GIANT_TEST("character creator: a face's wrinkles come in with the mesh: each rule its shapes and the region they strain") {
    const Folder folder("giant_cc_face");
    { std::ofstream(folder.dir / "Hero.fbx", std::ios::binary) << face_fbx(); }
    { std::ofstream(folder.dir / "Hero.json", std::ios::binary) << k_face_json; }
    for (const char* file : {"wr_c1.png", "wr_n1.png", "wr_r1.png"}) folder.put(file);
    MeshLibrary meshes{nullptr};
    const std::string path = (folder.dir / "Hero.fbx").generic_string();
    const MeshLibrary::Loaded loaded = meshes.load(path);
    GIANT_CHECK(loaded.mesh != nullptr && loaded.mesh->skinned != nullptr);
    if (loaded.mesh == nullptr || loaded.mesh->skinned == nullptr) {
        std::fprintf(stderr, "    %s\n", loaded.error.c_str());
        return;
    }
    const MeshLibrary::Mesh& mesh = *loaded.mesh;
    GIANT_CHECK(mesh.parts.size() == 2 && mesh.skinned->wrinkles != nullptr);
    if (mesh.skinned->wrinkles == nullptr) {
        for (const std::string& w : mesh.warnings) std::fprintf(stderr, "    %s\n", w.c_str());
        return;
    }
    const FaceWrinkles& face = *mesh.skinned->wrinkles;
    // Its maps: those in the folder (set 2's normal map is not there).
    GIANT_CHECK(face.part == "Std_Skin_Head" && face.normal[0] == folder.at("wr_n1.png") && face.roughness[0] == folder.at("wr_r1.png") &&
                face.base_color[0] == folder.at("wr_c1.png") && face.normal[1].empty() && face.normal[2].empty());
    // Of its rules the one whose shape the file has, and strains the head: where that shape's vertex is on the uvs.
    GIANT_CHECK(face.rules.size() == 1 && warned(mesh.warnings, "4 of the face's 5 wrinkle rules were left out"));
    if (face.rules.size() != 1) return;
    const FaceWrinkles::Rule& rule = face.rules[0];
    const auto& morphs = mesh.skinned->clusters().morphs;
    GIANT_CHECK(rule.name == "head_wm1_normal_head_wm1_browRaiseInner_L" && rule.set == 0 && rule.weight == 0.25f &&
                rule.shapes.size() == 1 && rule.shapes[0] < morphs.size() && morphs[rule.shapes[0]].name == "Brow_Raise_In_L");
    const usize n = FaceWrinkles::k_grid;
    GIANT_CHECK(rule.region.size() == n * n);
    if (rule.region.size() != n * n) return;
    usize on_head = 0, on_body = 0;
    for (usize y = 0; y < n; ++y) {
        for (usize x = 0; x < n; ++x) (x >= n / 2 ? on_head : on_body) += rule.region[y * n + x] > 64 ? usize{1} : usize{0};
    }
    GIANT_CHECK(on_head > 16 && on_body == 0); // (the head's half of the uvs)

    // Without the maps: said, and no wrinkles.
    for (const char* file : {"wr_c1.png", "wr_n1.png", "wr_r1.png"}) std::filesystem::remove(folder.dir / "textures" / file);
    const MeshLibrary::Loaded bare = meshes.reload(path);
    GIANT_CHECK(bare.mesh != nullptr && bare.mesh->skinned != nullptr && bare.mesh->skinned->wrinkles == nullptr &&
                warned(bare.mesh->warnings, "wrinkle maps are missing"));
}

GIANT_TEST("character creator: an eye's upper lid is found in its uvs from which way its mesh stands up") {
    // A grid whose height grows along a direction in its uvs; another material's triangles,
    // leaning the other way, are not counted.
    const auto grid = [](float degrees, float other_degrees) {
        geometry::TriangleMesh mesh;
        std::vector<u16> materials;
        for (u16 m = 0; m < 2; ++m) {
            const float a = (m == 0 ? degrees : other_degrees) * 3.14159265f / 180.0f;
            const u32 base = static_cast<u32>(mesh.vertices.size());
            for (int j = 0; j < 4; ++j) {
                for (int i = 0; i < 4; ++i) {
                    geometry::Vertex v;
                    v.uv = {static_cast<float>(i) / 3.0f, static_cast<float>(j) / 3.0f};
                    v.position = {static_cast<float>(i), std::sin(a) * v.uv.u + std::cos(a) * v.uv.v, static_cast<float>(j)};
                    mesh.vertices.push_back(v);
                }
            }
            for (u32 j = 0; j < 3; ++j) {
                for (u32 i = 0; i < 3; ++i) {
                    const u32 c = base + j * 4 + i;
                    mesh.indices.insert(mesh.indices.end(), {c, c + 1, c + 5, c, c + 5, c + 4});
                    materials.push_back(m);
                    materials.push_back(m);
                }
            }
        }
        return std::pair{mesh, materials};
    };
    for (const float degrees : {0.0f, 90.0f, -135.0f, 180.0f}) {
        const auto [mesh, materials] = grid(degrees, degrees + 90.0f);
        const float found = uv_up_angle(mesh, materials, 0);
        float off = std::abs(found - degrees);
        off = std::min(off, 360.0f - off);
        GIANT_CHECK(off < 0.01f);
    }
    // Flat, or a material with no triangles: it says nothing.
    auto [flat, flat_materials] = grid(0.0f, 0.0f);
    for (geometry::Vertex& v : flat.vertices) v.position.y = 170.3f;
    GIANT_CHECK(std::isnan(uv_up_angle(flat, flat_materials, 0)));
    const auto [mesh, materials] = grid(0.0f, 0.0f);
    GIANT_CHECK(std::isnan(uv_up_angle(mesh, materials, 7)));
}

GIANT_TEST("character creator: an eye's opening is measured in its uvs from the shell over it") {
    // An eye whose uvs lie on its mesh as (2u, -2v, 0) (its lid toward -v: 180 degrees), and a
    // shell over it, a little in front, from uv v 0.4 (0.1 toward the lid) to 0.65 (0.15 away).
    geometry::TriangleMesh mesh;
    std::vector<u16> materials;
    const auto put = [&](float u, float v, float z, u16 material) {
        geometry::Vertex vertex;
        vertex.uv = {u, v};
        vertex.position = {2.0f * u, -2.0f * v, z};
        mesh.indices.push_back(static_cast<u32>(mesh.vertices.size()));
        mesh.vertices.push_back(vertex);
        if (mesh.indices.size() % 3 == 0) materials.push_back(material);
    };
    for (const auto& [u, v] : std::array<std::pair<float, float>, 6>{{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}}) put(u, v, 0.0f, 0);
    for (const auto& [u, v] : std::array<std::pair<float, float>, 3>{{{0.4f, 0.4f}, {0.6f, 0.4f}, {0.5f, 0.6f}}}) put(u, v, 0.0f, 0);
    for (const auto& [u, v] : std::array<std::pair<float, float>, 3>{{{0.3f, 0.4f}, {0.7f, 0.5f}, {0.5f, 0.65f}}}) put(u, v, 0.01f, 1);
    // (And a back, far out in its uvs, curling away: not fitted.)
    for (const auto& [u, v] : std::array<std::pair<float, float>, 3>{{{0.0f, 0.0f}, {0.02f, 0.5f}, {0.0f, 1.0f}}}) {
        put(u, v, 0.0f, 0);
        mesh.vertices.back().position = {0.3f, -1.0f + v, -1.0f};
    }
    const auto [top, bottom] = uv_opening(mesh, materials, 0, 1, 180.0f);
    GIANT_CHECK(std::abs(top - 0.1f) < 1e-4f && std::abs(bottom + 0.15f) < 1e-4f);
    // The lid the other way round: up and down swap.
    const auto [flipped_top, flipped_bottom] = uv_opening(mesh, materials, 0, 1, 0.0f);
    GIANT_CHECK(std::abs(flipped_top - 0.15f) < 1e-4f && std::abs(flipped_bottom + 0.1f) < 1e-4f);
    // No shell, no angle, or an eye with no triangles: nothing.
    GIANT_CHECK(std::isnan(uv_opening(mesh, materials, 0, 5, 180.0f)[0]));
    GIANT_CHECK(std::isnan(uv_opening(mesh, materials, 0, 1, std::numeric_limits<float>::quiet_NaN())[0]));
    GIANT_CHECK(std::isnan(uv_opening(mesh, materials, 7, 1, 180.0f)[1]));
}

GIANT_TEST("character creator: the body's own lashes are not drawn while sets worn over them reach over them all") {
    const Folder folder("giant_cc_lashes");
    for (const char* file : {"lash.png", "lash_Opacity.png", "eye.png"}) folder.put(file);
    std::string json = k_json;
    const std::string shirt = "\"Shirt\": {";
    const usize at = json.find(shirt);
    GIANT_CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    for (const char* set : {"Lash_Up", "Lash_Low"}) {
        json.insert(at, std::string("\"") + set + R"(": {"Node Type": "Eyelash", "Custom Shader": {"Shader Name": "RLHair"},
              "Textures": {"Base Color": {"Texture Path": "textures/lash.png"}, "Opacity": {"Texture Path": "textures/lash_Opacity.png"}}},
            )");
    }
    { std::ofstream(folder.dir / "Hero.json", std::ios::binary) << json; }
    // Whether the body's own are drawn, with these materials in the file.
    const auto drawn = [&](const std::vector<std::pair<const char*, int>>& materials) {
        { std::ofstream(folder.dir / "Hero.fbx", std::ios::binary) << parts_fbx(materials); }
        MeshLibrary meshes{nullptr};
        const MeshLibrary::Loaded loaded = meshes.load((folder.dir / "Hero.fbx").generic_string());
        GIANT_CHECK(loaded.mesh != nullptr);
        if (loaded.mesh == nullptr) return false;
        bool shown = false, found = false;
        for (const MeshLibrary::Part& p : loaded.mesh->parts) {
            if (p.name == "Std_Eyelash") {
                // (A part all the same, its look whole for when it is asked for.)
                found = p.cut_out && p.material && p.material->hair_cards && p.material->alpha_cutoff >= 0.2f;
                shown = !p.hidden;
            }
            if (std::string_view(p.name).starts_with("Lash_")) GIANT_CHECK(p.cut_out && !p.hidden);
        }
        GIANT_CHECK(found && warned(loaded.mesh->warnings, "the body's own lashes") == !shown);
        return shown;
    };
    // (The file's quads lie in a row along x, in the order given: the worn ones to either side reach over hers.)
    GIANT_CHECK(!drawn({{"Std_Skin_Body", 3}, {"Lash_Up", 1}, {"Std_Eyelash", 1}, {"Lash_Low", 1}}));
    GIANT_CHECK(drawn({{"Std_Skin_Body", 3}, {"Std_Eyelash", 1}}));
    // Sets that leave some of hers bare, however many.
    GIANT_CHECK(drawn({{"Std_Skin_Body", 3}, {"Lash_Up", 1}, {"Lash_Low", 1}, {"Std_Eyelash", 1}}));
}

GIANT_TEST("character creator: strands painted to be blended are cut where they cover as much") {
    // Soft strands: a ramp in every column of 32, black between.
    std::vector<u8> soft(64u * 64u * 4u, 0);
    u64 sum = 0;
    for (usize i = 0; i < 64u * 64u; ++i) {
        const u32 x = static_cast<u32>(i % 32u);
        soft[i * 4] = static_cast<u8>(x < 16u ? x * 12u : 0u); // up to 180
        soft[i * 4 + 3] = 255;
        sum += soft[i * 4];
    }
    const float cut = cc_fair_cutoff(64, 64, soft, false, 0.2f);
    u64 over = 0;
    for (usize i = 0; i < soft.size(); i += 4) over += static_cast<float>(soft[i]) >= cut * 255.0f - 0.01f ? 255u : 0u;
    GIANT_CHECK(cut > 0.3f && cut < 0.5f && over <= sum && over + 255u * 128u > sum); // (to a column's texels)
    GIANT_CHECK(cc_fair_cutoff(64, 64, soft, true, 0.25f) == 0.25f);                  // (alpha: all covered)
    // Flat paint, no strands: kept, never lost whole.
    std::vector<u8> flat(64u, 0);
    for (usize i = 0; i < 8; ++i) flat[i * 4] = 77;
    GIANT_CHECK(cc_fair_cutoff(4, 4, flat, false, 0.3f) < 77.0f / 255.0f);
    // Held to its range: faint all over, and hard-edged.
    std::vector<u8> faint(64u, 10), hard(64u, 0);
    faint[0] = 200;
    for (usize i = 0; i < 8; ++i) hard[i * 4] = 255;
    GIANT_CHECK(cc_fair_cutoff(4, 4, faint, false, 0.3f) == 0.2f);
    const float hard_cut = cc_fair_cutoff(4, 4, hard, false, 0.3f);
    GIANT_CHECK(hard_cut >= 0.2f && hard_cut <= 0.5f);
    // Bare, empty or of the wrong size: as told.
    GIANT_CHECK(cc_fair_cutoff(4, 4, std::vector<u8>(64u, 0), false, 0.3f) == 0.3f);
    GIANT_CHECK(cc_fair_cutoff(0, 0, {}, false, 0.3f) == 0.3f && cc_fair_cutoff(9, 4, hard, false, 0.3f) == 0.3f);
}

GIANT_TEST("character creator: a painted eye's iris is measured where its map's iris ends") {
    // An eye map: a black pupil (0.05) in an iris, a dark ring fading into the white over 0.015
    // past the iris's edge (0.12), thin veins in the white, a little noise; any size, square or not.
    const auto eye = [](u32 width, u32 height, float iris_level, float centre_u) {
        std::vector<u8> rgba(static_cast<usize>(width) * height * 4);
        for (u32 y = 0; y < height; ++y) {
            for (u32 x = 0; x < width; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width) - centre_u;
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height) - 0.5f;
                const float r = std::sqrt(u * u + v * v);
                float level = r < 0.05f ? 8.0f : r < 0.12f ? iris_level : 210.0f - 150.0f * std::max(0.0f, 1.0f - (r - 0.12f) / 0.015f);
                if (r > 0.18f && std::abs(std::fmod(std::atan2(v, u) * 7.0f, 1.0f)) < 0.01f) level -= 60.0f; // veins
                level += static_cast<float>(static_cast<int>((x * 7 + y * 13) % 9) - 4);
                u8* p = &rgba[(static_cast<usize>(y) * width + x) * 4];
                p[0] = p[1] = p[2] = static_cast<u8>(std::clamp(level, 0.0f, 255.0f));
                p[3] = 255;
            }
        }
        return rgba;
    };
    for (const float iris : {60.0f, 140.0f}) { // (brown, then blue: its pupil's edge rises as much)
        // (Where the ring fades into the white, 0.12 to 0.135: about its middle.)
        GIANT_CHECK(std::abs(cc_painted_iris_radius(512, 512, eye(512, 512, iris, 0.5f)) - 0.1275f) < 0.008f);
        GIANT_CHECK(std::abs(cc_painted_iris_radius(1024, 512, eye(1024, 512, iris, 0.5f)) - 0.1275f) < 0.008f);
    }
    // Off its centre, all one colour, or too small: it can't be told.
    GIANT_CHECK(std::isnan(cc_painted_iris_radius(512, 512, eye(512, 512, 60.0f, 0.53f))));
    std::vector<u8> flat(static_cast<usize>(256) * 256 * 4, 200);
    GIANT_CHECK(std::isnan(cc_painted_iris_radius(256, 256, flat)));
    GIANT_CHECK(std::isnan(cc_painted_iris_radius(16, 16, eye(16, 16, 60.0f, 0.5f))));
    // The white right by it, linear: 210 (0.644), its veins and noise averaged away; nothing told
    // of an image too small or an iris of none.
    const Vec3 white = cc_painted_white(512, 512, eye(512, 512, 60.0f, 0.5f), 0.1275f);
    const float want = std::pow((210.0f / 255.0f + 0.055f) / 1.055f, 2.4f);
    GIANT_CHECK(std::abs(white.x - want) < 0.02f && white.x == white.y && white.y == white.z);
    GIANT_CHECK(std::isnan(cc_painted_white(16, 16, eye(16, 16, 60.0f, 0.5f), 0.12f).x));
    GIANT_CHECK(std::isnan(cc_painted_white(512, 512, eye(512, 512, 60.0f, 0.5f), 0.0f).x));
    GIANT_CHECK(std::isnan(cc_painted_white(512, 512, eye(512, 512, 60.0f, 0.5f), std::numeric_limits<float>::quiet_NaN()).x));
}
