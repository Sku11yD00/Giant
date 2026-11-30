// A Character Creator face small enough to read: an FBX and the export's JSON for it.
#pragma once

#include "fbx_test_files.h"

#include <string>

namespace giant::editor::testing {

// A character whose head has the export's wrinkle block (the materials of fbx_test_files'
// strip given a head: face_fbx below).
inline const char* const k_face_json = R"({
  "Hero": {"Object": {"Hero": {"Generation": "G3Plus", "Meshes": {"CC_Base_Body": {"Materials": {
    "Std_Skin_Body": {"Custom Shader": {"Shader Name": "RLSkin"}},
    "Std_Skin_Head": {
      "Custom Shader": {"Shader Name": "RLSkin"},
      "Wrinkle": {
        "Textures": {
          "Diffuse_1": {"Texture Path": "textures/wr_c1.png"}, "Normal_1": {"Texture Path": "textures/wr_n1.png"},
          "Roughness_1": {"Texture Path": "textures/wr_r1.png"}, "Flow_1": {"Texture Path": "textures/wr_f1.png"},
          "Normal_2": {"Texture Path": "textures/wr_n2.png"}, "Normal_3": {"Texture Path": "C:/Elsewhere/wr_n3.png"},
          "Roughness_3": {"Texture Path": 3}
        },
        "WrinkleRules": ["head_wm1_normal_head_wm1_browRaiseInner_L", "head_wm2_normal_head_wm2_browsDown_R",
                         "head_wm3_normal_head_wm13_lips_DL", "head_wm1_normal_head_wm13_lips_DL", "head_wm4_normal_head_wm4_blink_L",
                         "no sets here", 7, "head_wm1_normal_head_wm1", "head_wm2_normal_head_wm2_jawOpen"],
        "WrinkleRuleWeights": [0.5, 1.0, 3.0, "much", 1.0, 1.0, 1.0, 1.0],
        "WrinkleEaseStrength": [50, 50],
        "WrinkleOverallWeight": 0.5
      }
    }
  }}}}}}
})";

// fbx_test_files' skinned strip as a face: its second quad the head's (a material of its
// own, the right half of the uvs), its one shape the left brow's inner raise.
inline std::string face_fbx() {
    using geometry::testing::fbx_with;
    std::string text = geometry::testing::skinned_strip_fbx();
    text = fbx_with(text, "MappingInformationType: \"AllSame\"", "MappingInformationType: \"ByPolygon\"");
    text = fbx_with(text, "Materials: *1 {\n\t\t\t\ta: 0", "Materials: *2 {\n\t\t\t\ta: 0,1");
    text = fbx_with(text, "Geometry::Smile", "Geometry::Brow_Raise_In_L");
    text = fbx_with(text, "SubDeformer::Face.Smile", "SubDeformer::Face.Brow_Raise_In_L");
    text = fbx_with(text, "\tTexture: 500,", "\tMaterial: 401, \"Material::Std_Skin_Head\", \"\" {\n\t\tVersion: 102\n\t\tShadingModel: \"phong\"\n\t}\n\tTexture: 500,");
    text = fbx_with(text, "\tC: \"OO\",400,200\n", "\tC: \"OO\",400,200\n\tC: \"OO\",401,200\n");
    return text;
}

} // namespace giant::editor::testing
