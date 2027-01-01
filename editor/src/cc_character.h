// Characters from Reallusion Character Creator: what its FBX export's JSON
// (the "<name>.json" written beside "<name>.fbx") says of each material,
// and the engine's look for it. The FBX itself carries only a colour and a
// normal map a material; the JSON names the rest (roughness, metalness,
// occlusion and opacity images, the skin's fine normal map) and which of
// Character Creator's shaders draws it (skin, eye, teeth, tongue, hair):
// docs/architecture.md "Character Creator characters".
#pragma once

#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/world/scene.h"

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// The JSON's shader for a material, as the engine tells them apart.
enum class CcShader : u8 {
    plain,         // "Pbr", "Tra", or one this does not know: the maps and values alone
    skin,          // RLSkin, RLHead: the body, the head, the nails (and "Std_Skin_", "Ga_Skin_" by name)
    flesh,         // RLSSS: what light passes into a little (scatter at half strength)
    eye,           // RLEye: the eyeball and the cornea over it
    eye_occlusion, // RLEyeOcclusion: the shade of the lids, a blended shell
    tearline,      // RLEyeTearline: the wet line at the lid, a blended shell
    teeth,         // RLTeethGum
    tongue,        // RLTongue
    hair,          // RLHair: hair on cards
};

// A head's expression wrinkles as the JSON gives them ("Wrinkle"): three sets of maps and
// the rules that bring them on. A rule's name ("head_wm1_normal_head_wm1_blink_L") says its
// set (wm1: the first) and its crease ("blink_L").
struct CcWrinkles {
    std::string normal[3], roughness[3], base_color[3]; // image files, as CcMaterial's
    struct Rule {
        std::string name;
        std::string crease;
        u8 set = 0;          // 0 to 2
        float weight = 1.0f; // the rule's own times the overall weight, 0 to 1
    };
    std::vector<Rule> rules;
};

// The blend shapes of a Character Creator face that bring a crease on ("blink_L": the left
// eye's blink), by their names in its FBX; none for a crease this does not know.
std::vector<std::string> cc_crease_shapes(std::string_view crease);

struct CcMaterial {
    CcShader shader = CcShader::plain;
    std::string shader_name; // as the file gives it
    // Image files, as the JSON names them (from its folder, '/'; "" for none).
    std::string base_color, normal, roughness, metallic, occlusion, opacity;
    std::string micro_normal; // the skin's (teeth's, tongue's) fine normal map
    std::string transmission; // "Custom Shader"."Image"."Transmission Map": where skin is thin (white)
    std::string specular_mask; // "Specular Mask": how much of its highlights skin keeps
    std::string cavity;       // "Cavity Map": dark in the pores and creases
    // A mouth's and a head's shading maps: "Gradient AO" (teeth, tongue: front to back),
    // "Gums Mask" (teeth: green white on the teeth), "Mouth Cavity Mask and AO" (a head: its
    // mouth, nostrils and lips' gap in green, blue and alpha).
    std::string gradient_ao, gums_mask, mouth_cavity;
    // A head's second layers: "BaseColor Blend2" (laid over its colour) and "NormalMap Blend"
    // (added to its normal map).
    std::string color_blend, normal_blend;
    // Skin's "MicroNormalMask" (where its pores show) and "SSS Map" (where its light spreads).
    std::string micro_normal_mask, sss_map;
    // Masks of the skin's areas with roughness scales of their own (a head's three, then a body's one).
    std::array<std::string, 4> areas;
    // "Textures"."Displacement" (exports with Bake Normal to Displacement): its height map, and
    // its "Strength" (0 to 100; 100 when the file gives none).
    std::string displacement;
    double displacement_strength = 100.0;
    // Hair's own maps ("Custom Shader"."Image": "Hair Flow Map", "Hair Root Map", "Hair ID Map").
    std::string hair_flow, hair_root, hair_id;
    // An eye's own images: "EyeBlendMap2" (a second colour layer), "Sclera Normal", "Iris Normal",
    // "Inner Iris Mask".
    std::string eye_blend, sclera_normal, iris_normal, inner_iris_mask;
    // Hair's "Hair Specular Mask Map": where it shines.
    std::string hair_shine_mask;
    // "Textures"."Blend": a second colour layer over the colour, its "Strength" (0 to 100) and
    // its "Blend Mode" ("Multiply", "Overlay"; others are not drawn, and said).
    std::string blend, blend_mode;
    double blend_strength = 100.0;
    // The shader's numbers by their names in the file ("MicroNormal Tiling",
    // "Iris UV Radius"): the finite ones.
    std::map<std::string, double, std::less<>> numbers;
    // And its triples ("RootColor": [26, 13, 8], colours in bytes): the finite ones.
    std::map<std::string, std::array<double, 3>, std::less<>> triples;
    // And its pairs ("Shadow Top Range": [0.26, 0.58]): the finite ones.
    std::map<std::string, std::array<double, 2>, std::less<>> pairs;
    std::optional<double> scatter_radius; // "Subsurface Scatter"."Radius", centimetres
    bool two_sided = false;
    std::optional<CcWrinkles> wrinkles; // a head's ("Wrinkle"), when it has rules and a map
    bool hair_node = false; // "Node Type" says hair, a lash, a brow or a beard (their scalp and base layers too)
    bool lash_node = false; // "Node Type" says a lash
    double number(std::string_view name, double otherwise) const;
    std::array<double, 3> triple(std::string_view name, std::array<double, 3> otherwise) const;
    std::array<double, 2> pair(std::string_view name, std::array<double, 2> otherwise) const;
};

struct CcCharacter {
    std::string generation; // "Generation" of the first character in the file
    // By material name (the FBX's). A name two of the character's meshes share keeps one
    // entry (the first by the meshes' names): both then draw alike.
    std::map<std::string, CcMaterial, std::less<>> materials;
    // The material of this name, or of this name but for its letters' case; null: none.
    const CcMaterial* find(std::string_view name) const;
};

// Reads the JSON text. None (with why in `error`) if it is not JSON or not
// a Character Creator export; unknown keys are passed over. A texture path
// that is absolute or leaves the folder ("..", a drive) is left out.
std::optional<CcCharacter> read_cc_character(std::string_view text, std::string& error);

// The JSON beside an FBX ("<stem>.json" in its folder), read (at most 16 MiB):
// none if there is none or it is not one (`error` then says why when a file
// was there).
std::optional<CcCharacter> read_cc_character_beside(const std::filesystem::path& fbx, std::string& error);

// What a material of the character is drawn as, onto `material` (the look
// the FBX gave: its values and maps are kept, and the JSON's maps added
// where it has none). `folder`: the FBX's, as the mesh's path names it (""
// or "people/hero"); an image is taken only if it is a file there.
// `cornea_drawn`: for an eyeball, its cornea is drawn as the eye (corneas
// are applied first). `hair_named`: the material's name or node type says hair, lashes
// or brows. `hidden`: the part is not to be drawn at all (the lids' shade
// and the tear line, which the eye's look gives; the eyeball under a cornea
// drawn as the eye; a cornea with no colour map over an eyeball that is).
struct CcPart {
    bool hidden = false;
    bool cut_out = false; // by its colour map's alpha (hair, lashes)
    bool solid = false;   // drawn solid whatever the FBX said of its opacity (skin, an eye, teeth)
};
CcPart apply_cc_material(const CcMaterial& cc, std::string_view name, const std::string& folder, bool cornea_drawn,
                         bool hair_named, world::Material& material, std::vector<std::string>& warnings);

// The character's eye occlusion shell on an eye's side ("Std_Eye_Occlusion_L"
// for "Std_Cornea_L"; the only one when the names have no side), or null for
// none.
const CcMaterial* cc_lid_shell(const CcCharacter& cc, std::string_view eye_name);

// An eye's upper-lid shade (world::EyeLook::lid_*) from its eye occlusion shell
// (cc_lid_shell): its Shadow Strength and Shadow Color, the lid `lid_angle`
// degrees round its uvs (from its mesh). Where the eye's opening reaches up to
// `open_top` and down to `open_bottom` (uv from the eye's centre toward the lid:
// mesh_library's uv_opening), whole down its Shadow Top Range's first share of
// the opening's height from the lid and gone by its second, as the shell lays it;
// unknown (NaN), from the eye's middle up to the iris's top. No shell, no change.
void cc_lid_shade(const CcCharacter& cc, std::string_view eye_name, float lid_angle, float open_top, float open_bottom,
                  world::EyeLook& eye);

// An eye's tear line (world::EyeLook::tear_line) from the tear line shell on its side, found as
// cc_lid_shell finds the other: as strong as its Opacity is of the 0.1 they all come with. No
// shell, or a lid whose way is not known (NaN), no change.
void cc_tear_line(const CcCharacter& cc, std::string_view eye_name, float lid_angle, world::EyeLook& eye);

// The pink inner corners of the eyes, which the tear line's shells (`shells`, materials as
// `triangle_materials` numbers them) lie over: the pieces of `skin`'s uvs whose every corner is within a
// fifth of a shell's size of it (the lids' rims and the sockets reach further), with no other skin painted
// among it. As boxes of the uvs,
// world::SkinShine::wet_spots; at most k_max_skin_wet_spots.
std::vector<std::array<float, 4>> cc_eye_corners(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 skin,
                                                 std::span<const u16> shells);

// How wet what a tear line's shell lies over is, 0 to 1: its Opacity of the 0.1 they all come with.
float cc_tear_strength(const CcMaterial& shell);

// True if `named` (a path the JSON or the FBX gives, from `folder`) is a file.
bool cc_is_file(const std::string& folder, const std::string& named);

// The painted iris's radius in an eye's colour map (uv from the image's centre):
// going out from the centre (0.06 to 0.4), the outermost place where the mean
// over 0.02 past it is brighter than over 0.02 before it by half the most
// (the iris's edge into the white, not its pupil's), alike all round (12 of
// 16 ways within 0.012 of their middle, by 12 levels at least); NaN when it
// can't be told (a light iris on a darker white too).
float cc_painted_iris_radius(u32 width, u32 height, const std::vector<u8>& rgba);

// The painted white right by an iris `iris` (uv) wide in an eye's colour map
// (sRGB bytes): its linear mean from 1.1 to 1.3 iris radii out, all round; NaN
// when the image or radius can't be read.
Vec3 cc_painted_white(u32 width, u32 height, const std::vector<u8>& rgba, float iris);

// Where to cut out what an image's coverage (its alpha, or its red channel) was painted to be blended
// by, so that as much is covered as blending would cover in all: the least cutoff that covers no
// more than the image's mean, held to 0.2 to 0.5. `otherwise` when it can't be read, or is all
// covered or bare.
float cc_fair_cutoff(u32 width, u32 height, const std::vector<u8>& rgba, bool of_alpha, float otherwise);

// Whether lash sets worn over the body stand in for the material `own`, the body's own lashes: together
// they reach over nearly all of its triangles' box, on every axis (so both lids of both eyes; a set for
// the upper lids alone leaves the lower ones bare). `worn` are material indices, as `triangle_materials`.
bool cc_lashes_worn_over(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 own, std::span<const u16> worn);

// Every image file the JSON names that the import may read (each once), from its folder.
std::vector<std::string> cc_image_names(const CcCharacter& character);

// True for a cornea's material name ("Std_Cornea_L"); the eyeball's under it
// ("Std_Eye_L") by `eyeball_of`.
bool cc_is_cornea(std::string_view name);
std::string cc_eyeball_of(std::string_view cornea);

} // namespace giant::editor
