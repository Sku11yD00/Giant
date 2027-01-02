#include "cc_character.h"

#include "giant/ai/json.h"
#include "giant/core/text_files.h"
#include "giant/geometry/gltf.h"
#include "giant/texture/texture.h"
#include "mesh_library.h"
#include "texture_library.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <system_error>

namespace giant::editor {

namespace {

using ai::Json;

constexpr u64 k_max_cc_json_bytes = u64{16} << 20;
constexpr usize k_max_cc_materials = 4096;
// The depth a Character Creator displacement map's whole range spans at Strength 100, metres:
// a person's pores and fine wrinkles (its own scale is not in the export; a guess to tune).
constexpr double k_cc_displacement_metres = 0.002;
// Skin's gloss from Character Creator's Specular (Reallusion's Unity importer's
// CombineSpecularToSmoothness): Specular^power, at most `most`.
constexpr double k_cc_gloss_most = 0.897; // (its MAX_SMOOTHNESS)
constexpr double k_cc_gloss_power = 0.1568201; // ln(0.897) / ln(0.5): Specular 0.5 reaches the most

std::filesystem::path from_utf8(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

const Json* member(const Json& of, const char* key) {
    if (!of.is_object()) return nullptr;
    const auto at = of.find(key);
    return at == of.end() ? nullptr : &*at;
}

// A path the JSON names, as one inside its folder with '/': "" if it is not one.
std::string inside(const Json* texture) {
    if (texture == nullptr) return {};
    const Json* named = member(*texture, "Texture Path");
    if (named == nullptr || !named->is_string()) return {};
    std::string path = named->get<std::string>();
    if (path.empty() || path.size() > world::k_max_mesh_path_bytes) return {};
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.starts_with("./")) path.erase(0, 2);
    if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos) return {};
    for (usize at = 0; at < path.size();) {
        const usize end = std::min(path.find('/', at), path.size());
        if (path.compare(at, end - at, "..") == 0) return {};
        at = end + 1;
    }
    for (const char c : path) {
        if (static_cast<unsigned char>(c) < 0x20) return {};
    }
    return path;
}

// A material Character Creator names as skin (drawn as skin whatever its plain shader says).
bool skin_name(std::string_view name) { return name.starts_with("Std_Skin_") || name.starts_with("Ga_Skin_"); }

// The shader a material is drawn with: its own, but skin for a plain one named as skin.
CcShader drawn_as(CcShader shader, std::string_view name) {
    return shader == CcShader::plain && skin_name(name) ? CcShader::skin : shader;
}

// Whether a material drawn with `shader` (drawn_as) takes a skin look, and with it skin
// relief's displacement map: apply_cc_material's cases that call skin_of. cc_image_names
// asks the same, so a game's files hold every map a look reads.
bool takes_skin_look(CcShader shader) {
    return shader == CcShader::skin || shader == CcShader::flesh || shader == CcShader::tongue;
}

CcShader shader_of(std::string_view name) {
    if (name == "RLSkin" || name == "RLHead") return CcShader::skin;
    if (name == "RLEye") return CcShader::eye;
    if (name.starts_with("RLEyeOcclusion")) return CcShader::eye_occlusion;
    if (name.starts_with("RLEyeTearline") || name.starts_with("RLTearline")) return CcShader::tearline;
    if (name.starts_with("RLTeethGum")) return CcShader::teeth;
    if (name == "RLTongue") return CcShader::tongue;
    if (name == "RLSSS" || name == "SSS") return CcShader::flesh;
    if (name == "RLHair") return CcShader::hair;
    return CcShader::plain;
}

// The masks of a skin's areas with their channels' roughness scales: a head's three, a body's one.
struct ShineAreaNames {
    const char* image;
    const char* scales[4]; // red to alpha; null: nothing there
};
constexpr std::array<ShineAreaNames, 4> k_shine_areas{{
    {"Nose Mouth UpperInnerLid Mask",
     {"Nose Roughness Scale", "Mouth Roughness Scale", "UpperLid Roughness Scale", "InnerLid Roughness Scale"}},
    {"Cheek Fore UpperLip Chin Mask",
     {"Cheek Roughness Scale", "Forehead Roughness Scale", "UpperLip Roughness Scale", "Chin Roughness Scale"}},
    {"Ear Neck Mask", {"Neck Roughness Scale", "Ear Roughness Scale", nullptr, nullptr}},
    {"RGBA Area Mask",
     {"R Channel Roughness Scale", "G Channel Roughness Scale", "B Channel Roughness Scale", "A Channel Roughness Scale"}},
}};

CcMaterial read_material(const Json& m) {
    CcMaterial out;
    if (const Json* two = member(m, "Two Side"); two != nullptr && two->is_boolean()) out.two_sided = two->get<bool>();
    if (const Json* node = member(m, "Node Type"); node != nullptr && node->is_string()) {
        const std::string type = node->get<std::string>();
        out.hair_node = type == "Hair" || type == "Eyelash" || type == "Brow" || type == "Beard";
        out.lash_node = type == "Eyelash";
    }
    if (const Json* textures = member(m, "Textures")) {
        out.base_color = inside(member(*textures, "Base Color"));
        out.normal = inside(member(*textures, "Normal"));
        out.roughness = inside(member(*textures, "Roughness"));
        out.metallic = inside(member(*textures, "Metallic"));
        out.occlusion = inside(member(*textures, "AO"));
        out.opacity = inside(member(*textures, "Opacity"));
        if (const Json* blend = member(*textures, "Blend")) {
            out.blend = inside(blend);
            if (const Json* strength = member(*blend, "Strength"); strength != nullptr && strength->is_number() &&
                                                                  std::isfinite(strength->get<double>())) {
                out.blend_strength = std::clamp(strength->get<double>(), 0.0, 100.0);
            }
            if (const Json* mode = member(*blend, "Blend Mode"); mode != nullptr && mode->is_string()) out.blend_mode = mode->get<std::string>();
        }
        if (const Json* displacement = member(*textures, "Displacement")) {
            out.displacement = inside(displacement);
            if (const Json* strength = member(*displacement, "Strength"); strength != nullptr && strength->is_number() &&
                                                                         std::isfinite(strength->get<double>())) {
                out.displacement_strength = std::clamp(strength->get<double>(), 0.0, 100.0);
            }
        }
    }
    if (const Json* custom = member(m, "Custom Shader")) {
        if (const Json* name = member(*custom, "Shader Name"); name != nullptr && name->is_string()) {
            out.shader_name = name->get<std::string>();
            out.shader = shader_of(out.shader_name);
        }
        if (const Json* images = member(*custom, "Image")) {
            out.micro_normal = inside(member(*images, "MicroNormal"));
            out.transmission = inside(member(*images, "Transmission Map"));
            out.specular_mask = inside(member(*images, "Specular Mask"));
            out.cavity = inside(member(*images, "Cavity Map"));
            out.gradient_ao = inside(member(*images, "Gradient AO"));
            out.gums_mask = inside(member(*images, "Gums Mask"));
            out.mouth_cavity = inside(member(*images, "Mouth Cavity Mask and AO"));
            out.color_blend = inside(member(*images, "BaseColor Blend2"));
            out.normal_blend = inside(member(*images, "NormalMap Blend"));
            out.micro_normal_mask = inside(member(*images, "MicroNormalMask"));
            out.sss_map = inside(member(*images, "SSS Map"));
            for (usize i = 0; i < k_shine_areas.size(); ++i) out.areas[i] = inside(member(*images, k_shine_areas[i].image));
            out.hair_flow = inside(member(*images, "Hair Flow Map"));
            out.hair_root = inside(member(*images, "Hair Root Map"));
            out.hair_id = inside(member(*images, "Hair ID Map"));
            out.hair_shine_mask = inside(member(*images, "Hair Specular Mask Map"));
            out.eye_blend = inside(member(*images, "EyeBlendMap2"));
            out.sclera_normal = inside(member(*images, "Sclera Normal"));
            out.iris_normal = inside(member(*images, "Iris Normal"));
            out.inner_iris_mask = inside(member(*images, "Inner Iris Mask"));
        }
        if (const Json* variables = member(*custom, "Variable"); variables != nullptr && variables->is_object()) {
            for (auto it = variables->begin(); it != variables->end() && out.numbers.size() + out.triples.size() + out.pairs.size() < 512; ++it) {
                if (it->is_number()) {
                    const double value = it->get<double>();
                    if (std::isfinite(value)) out.numbers.emplace(it.key(), value);
                } else if (it->is_array() && it->size() == 3 && (*it)[0].is_number() && (*it)[1].is_number() &&
                           (*it)[2].is_number()) {
                    const std::array<double, 3> v{(*it)[0].get<double>(), (*it)[1].get<double>(), (*it)[2].get<double>()};
                    if (std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2])) out.triples.emplace(it.key(), v);
                } else if (it->is_array() && it->size() == 2 && (*it)[0].is_number() && (*it)[1].is_number()) {
                    const std::array<double, 2> v{(*it)[0].get<double>(), (*it)[1].get<double>()};
                    if (std::isfinite(v[0]) && std::isfinite(v[1])) out.pairs.emplace(it.key(), v);
                }
            }
        }
    }
    if (const Json* wrinkle = member(m, "Wrinkle")) {
        CcWrinkles w;
        bool mapped = false;
        if (const Json* textures = member(*wrinkle, "Textures")) {
            for (u32 set = 0; set < 3; ++set) {
                const std::string n = std::to_string(set + 1);
                w.normal[set] = inside(member(*textures, ("Normal_" + n).c_str()));
                w.roughness[set] = inside(member(*textures, ("Roughness_" + n).c_str()));
                w.base_color[set] = inside(member(*textures, ("Diffuse_" + n).c_str()));
                mapped = mapped || !w.normal[set].empty() || !w.roughness[set].empty() || !w.base_color[set].empty();
            }
        }
        double overall = 1.0;
        if (const Json* all = member(*wrinkle, "WrinkleOverallWeight"); all != nullptr && all->is_number()) {
            overall = all->get<double>();
        }
        const Json* weights = member(*wrinkle, "WrinkleRuleWeights");
        if (const Json* rules = member(*wrinkle, "WrinkleRules"); rules != nullptr && rules->is_array() && std::isfinite(overall)) {
            for (usize r = 0; r < rules->size() && w.rules.size() < 96; ++r) {
                const Json& named = (*rules)[r];
                if (!named.is_string()) continue;
                CcWrinkles::Rule rule;
                rule.name = named.get<std::string>();
                if (rule.name.size() > 128) continue;
                // "head_wm1_normal_head_wm13_lips_DL": the first "wm" says the set, what follows the last the crease.
                const usize first = rule.name.find("_wm");
                const usize last = rule.name.rfind("_wm");
                if (first == std::string::npos || first + 4 >= rule.name.size()) continue;
                const char digit = rule.name[first + 3];
                if (digit < '1' || digit > '3' || rule.name[first + 4] != '_') continue; // ("wm13": no one set)
                rule.set = static_cast<u8>(digit - '1');
                usize at = last + 3;
                while (at < rule.name.size() && rule.name[at] >= '0' && rule.name[at] <= '9') ++at;
                if (at >= rule.name.size() || rule.name[at] != '_') continue;
                rule.crease = rule.name.substr(at + 1);
                double weight = 1.0;
                if (weights != nullptr && weights->is_array() && r < weights->size() && (*weights)[r].is_number()) {
                    weight = (*weights)[r].get<double>();
                }
                if (!std::isfinite(weight)) continue;
                rule.weight = static_cast<float>(std::clamp(weight * overall, 0.0, 1.0));
                w.rules.push_back(std::move(rule));
            }
        }
        if (mapped && !w.rules.empty()) out.wrinkles = std::move(w);
    }
    if (const Json* scatter = member(m, "Subsurface Scatter")) {
        if (const Json* radius = member(*scatter, "Radius"); radius != nullptr && radius->is_number()) {
            const double value = radius->get<double>();
            if (std::isfinite(value)) out.scatter_radius = value;
        }
    }
    return out;
}

// Hair's look from RLHair's numbers and maps (`file`: an image the JSON names as a file of
// the folder, "" when missing). What the JSON leaves out keeps the engine's default.
template <class File>
world::HairCardLook cc_hair_look(const CcMaterial& cc, const File& file) {
    world::HairCardLook h;
    const auto unit = [](double v, double lo, double hi) { return static_cast<float>(std::clamp(v, lo, hi)); };
    // (Colours in bytes, taken as linear as the Blender importer takes them.)
    const auto color = [&](std::string_view name, const Vec3& otherwise, double strength) {
        const std::array<double, 3> c = cc.triple(name, {otherwise.x * 255.0, otherwise.y * 255.0, otherwise.z * 255.0});
        const double s = std::clamp(strength, 0.0, 1.0) / 255.0;
        return Vec3{unit(c[0] * s, 0.0, 1.0), unit(c[1] * s, 0.0, 1.0), unit(c[2] * s, 0.0, 1.0)};
    };
    h.flow_map = file(cc.hair_flow);
    h.flow_green_down = !h.flow_map.empty() && cc.number("TangentMapFlipGreen", 1.0) > 0.5;
    h.root_map = file(cc.hair_root);
    h.id_map = file(cc.hair_id);
    // (Its "Hair Specular Map Strength" is not taken: the highlights' strengths below were
    // matched by eye to Character Creator 5 without it.)
    h.shine_mask = file(cc.hair_shine_mask);
    // Its shine: the white highlight, the coloured one, the light through it (the engine's
    // backlight of 0.4 is Character Creator's usual 0.2), and whether its occlusion map
    // shades the lights too.
    h.shine = unit(cc.number("Specular Strength", h.shine), 0.0, 4.0);
    h.second_shine = unit(cc.number("Secondary Specular Strength", h.second_shine), 0.0, 4.0);
    h.backlight = unit(cc.number("Transmission Strength", h.backlight / 2.0) * 2.0, 0.0, 1.0);
    h.depth_shade = unit(cc.number("AO Map Occlude All Lighting", h.depth_shade), 0.0, 1.0);
    // Each strand's highlights moved by its ID, from the darkest's to the lightest's.
    h.id_shift_dark = unit(cc.number("BlackColor Reflection Offset Z", 0.0), -0.5, 0.5);
    h.id_shift_light = unit(cc.number("WhiteColor Reflection Offset Z", 0.0), -0.5, 0.5);
    // (Its roots are painted: the engine's own darkening is for hair that has no root map.)
    if (!h.root_map.empty()) h.root_darkness = 0.0f;
    // Colour: only when its "change hair colour" is on.
    h.recolor = unit(cc.number("ActiveChangeHairColor", 0.0), 0.0, 1.0);
    h.root_tip = unit(cc.number("UseRootTipColor", h.root_tip), 0.0, 1.0);
    h.root_color = color("RootColor", h.root_color, cc.number("RootColorStrength", 1.0));
    h.tip_color = color("TipColor", h.tip_color, cc.number("TipColorStrength", 1.0));
    // The shade painted on its vertices, and the colour it stands for (bytes, taken as linear too).
    h.painted = unit(cc.number("VertexColorStrength", 0.0), 0.0, 1.0);
    h.painted_color = color("VertexGrayToColor", h.painted_color, 1.0);
    const bool inverted = cc.number("InvertRootTip", 0.0) > 0.5;
    if (inverted) std::swap(h.root_color, h.tip_color);
    const char* const names[2] = {"_1st", "_2nd"};
    const char* const words[2] = {"1st", "2nd"};
    for (u32 i = 0; i < 2; ++i) {
        world::HairDye& dye = h.dyes[i];
        const std::string at(names[i]);
        const std::string word(words[i]);
        dye.color = color(at + " Dye Color", dye.color, 1.0);
        dye.strength = unit(cc.number(at + " Dye Strength", 0.0), 0.0, 1.0);
        // (The IDs it dyes, in bytes of the ID map: start, middle, end.)
        std::array<double, 3> range = cc.triple(at + " Dye Distribution from Grayscale",
                                                {dye.from * 255.0, dye.peak * 255.0, dye.to * 255.0});
        for (double& r : range) r = std::clamp(r / 255.0, 0.0, 1.0);
        std::sort(range.begin(), range.end());
        dye.from = static_cast<float>(range[0]);
        dye.peak = static_cast<float>(range[1]);
        dye.to = static_cast<float>(range[2]);
        dye.root_mask = unit(cc.number("Mask " + word + " Dye by RootMap", 0.0), 0.0, 1.0);
        dye.root_mask_invert = unit(cc.number("Invert " + word + " Dye RootMap Mask", 0.0), 0.0, 1.0);
        // (Its root map read the other way round: the same strands, from the other end.)
        if (inverted) dye.root_mask_invert = 1.0f - dye.root_mask_invert;
    }
    return h;
}

} // namespace

std::vector<std::string> cc_crease_shapes(std::string_view crease) {
    // A crease's side is its last word: L or R, or a lip's quarter (DL, DR, UL, UR).
    std::string stem(crease);
    std::string side;
    if (const usize under = stem.rfind('_'); under != std::string::npos) {
        const std::string tail = stem.substr(under + 1);
        if (tail == "L" || tail == "R" || tail == "DL" || tail == "DR" || tail == "UL" || tail == "UR") {
            side = tail;
            stem.erase(under);
        }
    }
    // The shapes of Character Creator's extended face by the crease they fold, `*` the side.
    struct Entry {
        std::string_view stem;
        bool sided;
        std::string_view shapes[2];
    };
    static const Entry k_table[] = {
        {"blink", true, {"Eye_Blink_*", ""}},
        {"squintInner", true, {"Eye_Squint_Inner_*", ""}},
        {"browRaiseInner", true, {"Brow_Raise_In_*", ""}},
        {"browRaiseOuter", true, {"Brow_Raise_Outer_*", ""}},
        {"browsDown", true, {"Brow_Down_*", ""}},
        {"browsLateral", true, {"Brow_Lateral_*", ""}},
        {"noseWrinkler", true, {"Nose_Wrinkle_*", "Nose_Wrinkle_Upper_*"}},
        {"noseCrease", true, {"Nose_Nasolabial_Deepen_*", ""}},
        {"cheekRaiseInner", true, {"Eye_Cheek_Raise_*", ""}},
        {"cheekRaiseOuter", true, {"Eye_Cheek_Raise_*", ""}},
        {"cheekRaiseUpper", true, {"Eye_Cheek_Raise_*", ""}},
        {"smile", true, {"Mouth_Corner_Up_*", "Mouth_Corner_Pull_*"}},
        {"mouthStretch", true, {"Mouth_Stretch_*", ""}},
        {"neckStretch", true, {"Neck_Stretch_*", ""}},
        {"chinRaise", true, {"Jaw_Chin_Raise_D*", "Jaw_Chin_Raise_U*"}},
        {"purse", true, {"Mouth_Lips_Purse_*", ""}},
        {"lips", true, {"Mouth_Lips_Tighten_*", "Mouth_Mouth_Press_*"}},
        {"jawOpen", false, {"Jaw_Open", ""}},
    };
    std::vector<std::string> out;
    for (const Entry& e : k_table) {
        if (e.stem != stem || e.sided == side.empty()) continue;
        for (const std::string_view shape : e.shapes) {
            if (shape.empty()) continue;
            std::string name(shape);
            if (const usize star = name.find('*'); star != std::string::npos) name.replace(star, 1, side);
            out.push_back(std::move(name));
        }
    }
    return out;
}

double CcMaterial::number(std::string_view name, double otherwise) const {
    const auto at = numbers.find(name);
    return at == numbers.end() ? otherwise : at->second;
}

std::array<double, 3> CcMaterial::triple(std::string_view name, std::array<double, 3> otherwise) const {
    const auto at = triples.find(name);
    return at == triples.end() ? otherwise : at->second;
}

std::array<double, 2> CcMaterial::pair(std::string_view name, std::array<double, 2> otherwise) const {
    const auto at = pairs.find(name);
    return at == pairs.end() ? otherwise : at->second;
}

std::optional<CcCharacter> read_cc_character(std::string_view text, std::string& error) {
    const Json root = Json::parse(text.begin(), text.end(), nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = "not JSON";
        return std::nullopt;
    }
    CcCharacter out;
    bool found = false;
    // {"<name>": {"Object": {"<name>": {"Generation": .., "Meshes": {"<mesh>": {"Materials": {"<material>": ..}}}}}}}
    for (auto top = root.begin(); top != root.end(); ++top) {
        const Json* objects = member(*top, "Object");
        if (objects == nullptr || !objects->is_object()) continue;
        for (auto object = objects->begin(); object != objects->end(); ++object) {
            const Json* meshes = member(*object, "Meshes");
            if (meshes == nullptr || !meshes->is_object()) continue;
            found = true;
            if (out.generation.empty()) {
                if (const Json* generation = member(*object, "Generation"); generation != nullptr && generation->is_string()) {
                    out.generation = generation->get<std::string>();
                }
            }
            for (auto mesh = meshes->begin(); mesh != meshes->end(); ++mesh) {
                const Json* materials = member(*mesh, "Materials");
                if (materials == nullptr || !materials->is_object()) continue;
                for (auto material = materials->begin(); material != materials->end(); ++material) {
                    if (!material->is_object() || out.materials.size() >= k_max_cc_materials) continue;
                    out.materials.emplace(material.key(), read_material(*material)); // (the first of a name is kept)
                }
            }
        }
    }
    if (!found) {
        error = "not a Character Creator export's JSON (no \"Object\" with \"Meshes\")";
        return std::nullopt;
    }
    return out;
}

std::optional<CcCharacter> read_cc_character_beside(const std::filesystem::path& fbx, std::string& error) {
    error.clear();
    std::filesystem::path json = fbx;
    json.replace_extension(".json");
    std::error_code ec;
    if (!std::filesystem::is_regular_file(json, ec)) return std::nullopt;
    const auto size = std::filesystem::file_size(json, ec);
    if (ec) {
        error = "the JSON beside it could not be read";
        return std::nullopt;
    }
    if (size > k_max_cc_json_bytes) {
        error = "the JSON beside it is over 16 MiB: not read";
        return std::nullopt;
    }
    std::ifstream in(json, std::ios::binary);
    std::string text(static_cast<usize>(size), '\0');
    if (!in || (size > 0 && !in.read(text.data(), static_cast<std::streamsize>(size)))) {
        error = "the JSON beside it could not be read";
        return std::nullopt;
    }
    std::string why;
    auto read = read_cc_character(text, why);
    if (!read) error = "the JSON beside it is " + why;
    return read;
}

namespace {
// Whether its "Blend" layer is one that is worked into a colour image: of some strength, and of a mode that is drawn.
bool blend_drawn(const CcMaterial& m) {
    return !m.blend.empty() && m.blend_strength > 0.0 && (m.blend_mode.empty() || m.blend_mode == "Multiply" || m.blend_mode == "Overlay");
}
} // namespace

std::vector<std::string> cc_image_names(const CcCharacter& character) {
    std::vector<std::string> names;
    for (const auto& [name, m] : character.materials) {
        for (const std::string* image : {&m.base_color, &m.normal, &m.roughness, &m.metallic, &m.occlusion, &m.opacity, &m.micro_normal}) {
            if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
        }
        // (Hair's own maps only where they are used: hair cards by its shader.)
        // (A Blend layer wherever it is worked into a colour image: the JSON's or the model's own.)
        if (blend_drawn(m) && std::find(names.begin(), names.end(), m.blend) == names.end()) names.push_back(m.blend);
        if (m.shader == CcShader::hair) {
            for (const std::string* image : {&m.hair_flow, &m.hair_root, &m.hair_id, &m.hair_shine_mask}) {
                if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
            }
        }
        // (A displacement or transmission map only where it is used: a skin look's relief, the
        // light through its thin parts.)
        if (takes_skin_look(drawn_as(m.shader, name))) {
            for (const std::string* image : {&m.displacement, &m.transmission}) {
                if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
            }
        }
        if (drawn_as(m.shader, name) == CcShader::skin) {
            for (const std::string* image : {&m.specular_mask, &m.cavity, &m.areas[0], &m.areas[1], &m.areas[2], &m.areas[3], &m.micro_normal_mask,
                                             &m.sss_map}) {
                if (image == &m.micro_normal_mask && m.micro_normal.empty()) continue; // (a mask of pores it does not have)
                if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
            }
        }
        // (A mouth's and a head's shading maps where they are worked into the colour.)
        if (const CcShader as = drawn_as(m.shader, name); as == CcShader::teeth || as == CcShader::tongue || as == CcShader::skin) {
            for (const std::string* image : {&m.gradient_ao, &m.gums_mask, &m.mouth_cavity, &m.color_blend, &m.normal_blend}) {
                if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
            }
        }
        if (m.shader == CcShader::eye && !m.eye_blend.empty() && m.number("BlendMap2 Strength", 0.0) > 0.0) {
            for (const std::string* image : {&m.eye_blend}) {
                if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
            }
        }
        if (m.wrinkles) {
            for (u32 set = 0; set < 3; ++set) {
                for (const std::string* image : {&m.wrinkles->normal[set], &m.wrinkles->roughness[set], &m.wrinkles->base_color[set]}) {
                    if (!image->empty() && std::find(names.begin(), names.end(), *image) == names.end()) names.push_back(*image);
                }
            }
        }
    }
    return names;
}

const CcMaterial* CcCharacter::find(std::string_view name) const {
    if (const auto at = materials.find(name); at != materials.end()) return &at->second;
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    for (const auto& [key, material] : materials) {
        if (key.size() == name.size() &&
            std::equal(key.begin(), key.end(), name.begin(), [&](char a, char b) { return lower(a) == lower(b); })) {
            return &material;
        }
    }
    return nullptr;
}

bool cc_is_file(const std::string& folder, const std::string& named) {
    if (named.empty()) return false;
    const std::string path = MeshLibrary::normalize(folder.empty() ? named : folder + "/" + named);
    std::error_code ec;
    return path.size() <= world::k_max_mesh_path_bytes && std::filesystem::is_regular_file(from_utf8(path), ec);
}

float cc_painted_iris_radius(u32 width, u32 height, const std::vector<u8>& rgba) {
    constexpr float none = std::numeric_limits<float>::quiet_NaN();
    if (width < 32 || height < 32 || rgba.size() < static_cast<usize>(width) * height * 4) return none;
    const auto level = [&](double u, double v) {
        const usize x = static_cast<usize>(std::clamp(u * width, 0.0, width - 1.0));
        const usize y = static_cast<usize>(std::clamp(v * height, 0.0, height - 1.0));
        const u8* p = &rgba[(y * width + x) * 4];
        return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
    };
    constexpr usize k_ways = 16;
    const double step = 1.0 / static_cast<double>(std::min(width, height));
    // Each way's levels a texel apart from 0.03 to 0.44, summed as they go: the rise at r is the
    // mean over a band of 0.02 just past it less the mean over one just before (the step's whole
    // size, not how steep it is, and alike at any image size).
    const usize band = std::max<usize>(2, static_cast<usize>(std::lround(0.02 / step)));
    const usize gap = std::max<usize>(1, static_cast<usize>(std::lround(0.003 / step)));
    const usize count = static_cast<usize>((0.44 - 0.03) / step) + 1;
    std::vector<double> sums(count + 1);
    std::array<double, k_ways> found{}, rises{};
    for (usize w = 0; w < k_ways; ++w) {
        const double a = 2.0 * 3.14159265358979323846 * (static_cast<double>(w) + 0.5) / k_ways;
        const double du = std::cos(a), dv = std::sin(a);
        for (usize i = 0; i < count; ++i) {
            const double r = 0.03 + static_cast<double>(i) * step;
            sums[i + 1] = sums[i] + level(0.5 + r * du, 0.5 + r * dv);
        }
        const auto mean = [&](usize from, usize to) { return (sums[to] - sums[from]) / static_cast<double>(to - from); };
        const usize first = std::max(static_cast<usize>((0.06 - 0.03) / step), band + gap);
        const usize last = std::min(static_cast<usize>((0.4 - 0.03) / step), count - band - gap - 1);
        if (first + 2 > last) return none;
        std::vector<double> rise(last - first + 1);
        double most = 0.0;
        for (usize i = first; i <= last; ++i) {
            rise[i - first] = mean(i + gap, i + gap + band) - mean(i - gap - band, i - gap);
            most = std::max(most, rise[i - first]);
        }
        // (The outermost rise of half the most at least, a peak: the iris's edge, not its pupil's,
        // whose sharper edge into a light iris can rise as much.)
        found[w] = -1.0;
        for (usize k = rise.size() - 2; k >= 1; --k) {
            if (rise[k] >= 0.5 * most && rise[k] >= rise[k - 1] && rise[k] >= rise[k + 1]) {
                found[w] = 0.03 + static_cast<double>(first + k) * step;
                rises[w] = rise[k];
                break;
            }
        }
    }
    std::array<double, k_ways> sorted = found;
    std::sort(sorted.begin(), sorted.end());
    const double middle = 0.5 * (sorted[k_ways / 2 - 1] + sorted[k_ways / 2]);
    std::vector<double> agreeing;
    for (usize w = 0; w < k_ways; ++w) {
        if (found[w] > 0.0 && std::abs(found[w] - middle) <= 0.012) agreeing.push_back(rises[w]);
    }
    if (agreeing.size() < 12) return none;
    std::sort(agreeing.begin(), agreeing.end());
    if (agreeing[agreeing.size() / 2] < 12.0) return none; // (as strong in the most of them that agree)
    return static_cast<float>(middle);
}

Vec3 cc_painted_white(u32 width, u32 height, const std::vector<u8>& rgba, float iris) {
    constexpr float none = std::numeric_limits<float>::quiet_NaN();
    if (width < 32 || height < 32 || rgba.size() < static_cast<usize>(width) * height * 4 || !(iris > 0.0f) || !(iris < 0.4f)) {
        return {none, none, none};
    }
    const auto linear = [](u8 c) {
        const double v = c / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    // (Round the whole eye, 1.1 to 1.3 iris radii out: the white right by the iris, its veins
    // averaged away.)
    double sum[3] = {0.0, 0.0, 0.0};
    usize count = 0;
    for (usize ring = 0; ring < 5; ++ring) {
        const double r = iris * (1.1 + 0.05 * static_cast<double>(ring));
        for (usize w = 0; w < 256; ++w) {
            const double a = 2.0 * 3.14159265358979323846 * (static_cast<double>(w) + 0.5) / 256.0;
            const usize x = static_cast<usize>(std::clamp((0.5 + r * std::cos(a)) * width, 0.0, width - 1.0));
            const usize y = static_cast<usize>(std::clamp((0.5 + r * std::sin(a)) * height, 0.0, height - 1.0));
            const u8* p = &rgba[(y * width + x) * 4];
            for (usize c = 0; c < 3; ++c) sum[c] += linear(p[c]);
            ++count;
        }
    }
    const double n = static_cast<double>(count);
    return {static_cast<float>(sum[0] / n), static_cast<float>(sum[1] / n), static_cast<float>(sum[2] / n)};
}

namespace {

// The character's shell of `shader` on an eye's side (cc_lid_shell).
const CcMaterial* shell_of(const CcCharacter& cc, std::string_view eye_name, CcShader shader) {
    const auto side = [](std::string_view name) -> char {
        if (name.size() < 2 || name[name.size() - 2] != '_') return '\0';
        const char c = name.back();
        return c == 'L' || c == 'l' ? 'L' : c == 'R' || c == 'r' ? 'R' : '\0';
    };
    const char want = side(eye_name);
    const CcMaterial* shell = nullptr;
    usize shells = 0;
    for (const auto& [name, material] : cc.materials) {
        if (material.shader != shader) continue;
        ++shells;
        if (want != '\0' && side(name) == want) return &material;
        if (want == '\0' || side(name) == '\0') shell = &material;
    }
    return want == '\0' && shells != 1 ? nullptr : shell;
}

} // namespace

const CcMaterial* cc_lid_shell(const CcCharacter& cc, std::string_view eye_name) {
    return shell_of(cc, eye_name, CcShader::eye_occlusion);
}

float cc_tear_strength(const CcMaterial& shell) {
    return static_cast<float>(std::clamp(shell.number("Opacity", 0.1) / 0.1, 0.0, 1.0));
}

void cc_tear_line(const CcCharacter& cc, std::string_view eye_name, float lid_angle, world::EyeLook& eye) {
    const CcMaterial* shell = shell_of(cc, eye_name, CcShader::tearline);
    if (shell == nullptr || !std::isfinite(lid_angle)) return;
    // (Whole at the 0.1 Character Creator gives every tear line. A share of it, so one turned down
    // is fainter here too; more than whole says nothing here, the shell being see-through.)
    eye.tear_line = cc_tear_strength(*shell);
    eye.lid_angle = std::clamp(lid_angle, -180.0f, 180.0f);
}

void cc_lid_shade(const CcCharacter& cc, std::string_view eye_name, float lid_angle, float open_top, float open_bottom,
                  world::EyeLook& eye) {
    const CcMaterial* shell = cc_lid_shell(cc, eye_name);
    if (shell == nullptr || !std::isfinite(lid_angle)) return;
    const auto unit = [](double v, double lo, double hi) { return static_cast<float>(std::clamp(v, lo, hi)); };
    eye.lid_shade = unit(shell->number("Shadow Strength", 0.312), 0.0, 1.0);
    const auto color = shell->triple("Shadow Color", {127.5, 127.5, 127.5});
    eye.lid_color = {unit(color[0] / 255.0, 0.0, 1.0), unit(color[1] / 255.0, 0.0, 1.0), unit(color[2] / 255.0, 0.0, 1.0)};
    const double height = static_cast<double>(open_top) - static_cast<double>(open_bottom);
    if (std::isfinite(height) && height > 0.02 && height <= 2.0) {
        // (The shell's Shadow Top Range: shares of the opening's height down from the upper lid,
        // whole to the first, gone by the second. Measured from the eye's centre instead, a
        // range of a few hundredths shaded half her eye: the owner's PC, 2026-12-22.)
        auto range = shell->pair("Shadow Top Range", {0.2624, 0.5785});
        range = {std::clamp(std::min(range[0], range[1]), 0.0, 1.0), std::clamp(std::max(range[0], range[1]), 0.0, 1.0)};
        eye.lid_to = unit(open_top - range[0] * height, -0.98, 1.0);
        eye.lid_from = unit(std::min<double>(open_top - range[1] * height, eye.lid_to - 0.02), -1.0, 1.0);
    } else {
        // (Unknown: an open eye shows about an iris's height between its lids.)
        eye.lid_from = 0.0f;
        eye.lid_to = unit(eye.iris_radius, 0.02, 1.0);
    }
    eye.lid_angle = unit(lid_angle, -180.0, 180.0);
}

float cc_fair_cutoff(u32 width, u32 height, const std::vector<u8>& rgba, bool of_alpha, float otherwise) {
    const u64 texels = u64{width} * height;
    if (texels == 0 || rgba.size() != texels * 4) return otherwise;
    std::array<u64, 256> held{};
    u64 sum = 0;
    for (usize i = of_alpha ? 3 : 0; i < rgba.size(); i += 4) {
        ++held[rgba[i]];
        sum += rgba[i];
    }
    if (sum == 0 || sum == texels * 255) return otherwise;
    // (Texels at or over a value, times 255, against the sum of them all.)
    u64 over = texels;
    u32 cut = 0;
    while (cut < 255 && over * 255 > sum) {
        // (Flat paint, a step taking most of what is left: kept, not lost whole.)
        if ((over - held[cut]) * 510 < sum) break;
        over -= held[cut++];
    }
    return std::clamp((static_cast<float>(cut) - 0.5f) / 255.0f, 0.2f, 0.5f);
}

bool cc_lashes_worn_over(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 own, std::span<const u16> worn) {
    constexpr float k_far = std::numeric_limits<float>::max();
    std::array<float, 3> own_low{k_far, k_far, k_far}, own_high{-k_far, -k_far, -k_far}, low = own_low, high = own_high;
    for (usize t = 0; t < triangle_materials.size() && t * 3 + 2 < mesh.indices.size(); ++t) {
        const bool is_own = triangle_materials[t] == own;
        if (!is_own && std::find(worn.begin(), worn.end(), triangle_materials[t]) == worn.end()) continue;
        for (usize c = 0; c < 3; ++c) {
            const auto& at = mesh.vertices[mesh.indices[t * 3 + c]].position;
            const std::array<float, 3> v{at.x, at.y, at.z};
            for (usize axis = 0; axis < 3; ++axis) {
                float& l = is_own ? own_low[axis] : low[axis];
                float& h = is_own ? own_high[axis] : high[axis];
                l = std::min(l, v[axis]);
                h = std::max(h, v[axis]);
            }
        }
    }
    for (usize axis = 0; axis < 3; ++axis) {
        if (own_low[axis] > own_high[axis] || low[axis] > high[axis]) return false; // (one of them has no triangles)
        const float size = own_high[axis] - own_low[axis];
        const float shared = std::min(high[axis], own_high[axis]) - std::max(low[axis], own_low[axis]);
        if (shared < 0.8f * size) return false;
    }
    return true;
}

namespace {

// A material's triangles in connected pieces: joined where corners share a place and, `by_uv`, a uv (a seam in
// the uvs parts them then). One vertex for each place, by piece. Nothing for a mesh with a broken number in it.
std::vector<std::vector<u32>> connected_pieces(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 material,
                                               bool by_uv) {
    std::map<std::array<float, 5>, u32> places;
    std::vector<u32> of_vertex(mesh.vertices.size(), ~0u), parent, example;
    const auto root = [&](u32 i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    for (usize t = 0; t < triangle_materials.size() && t * 3 + 2 < mesh.indices.size(); ++t) {
        if (triangle_materials[t] != material) continue;
        u32 first = ~0u;
        for (usize c = 0; c < 3; ++c) {
            const u32 v = mesh.indices[t * 3 + c];
            if (of_vertex[v] == ~0u) {
                const geometry::Vertex& k = mesh.vertices[v];
                const std::array<float, 5> key{k.position.x, k.position.y, k.position.z, by_uv ? k.uv.u : 0.0f, by_uv ? k.uv.v : 0.0f};
                if (!std::all_of(key.begin(), key.end(), [](float f) { return std::isfinite(f); })) return {};
                const auto [found, added] = places.try_emplace(key, static_cast<u32>(parent.size()));
                if (added) {
                    parent.push_back(found->second);
                    example.push_back(v);
                }
                of_vertex[v] = found->second;
            }
            const u32 here = root(of_vertex[v]);
            if (first == ~0u) {
                first = here;
            } else {
                parent[here] = first;
            }
        }
    }
    std::vector<std::vector<u32>> out;
    std::vector<u32> piece(parent.size(), ~0u);
    for (u32 i = 0; i < parent.size(); ++i) {
        const u32 r = root(i);
        if (piece[r] == ~0u) {
            piece[r] = static_cast<u32>(out.size());
            out.emplace_back();
        }
        out[piece[r]].push_back(example[i]);
    }
    return out;
}

} // namespace

std::vector<std::array<float, 4>> cc_eye_corners(const geometry::TriangleMesh& mesh, std::span<const u16> triangle_materials, u16 skin,
                                                 std::span<const u16> shells) {
    std::vector<std::array<float, 4>> out;
    const auto at = [&](u32 v) { return std::array<float, 3>{mesh.vertices[v].position.x, mesh.vertices[v].position.y, mesh.vertices[v].position.z}; };
    // Each shell (one material may have both eyes' in it), and how far from its points still counts.
    struct Shell {
        std::vector<std::array<float, 3>> points;
        float reach = 0.0f; // squared
    };
    std::vector<Shell> over;
    for (const u16 material : shells) {
        for (const std::vector<u32>& piece : connected_pieces(mesh, triangle_materials, material, false)) {
            Shell s;
            std::array<float, 3> low = at(piece[0]), high = low;
            for (const u32 v : piece) {
                s.points.push_back(at(v));
                for (usize a = 0; a < 3; ++a) {
                    low[a] = std::min(low[a], s.points.back()[a]);
                    high[a] = std::max(high[a], s.points.back()[a]);
                }
            }
            const float x = high[0] - low[0], y = high[1] - low[1], z = high[2] - low[2];
            s.reach = 0.2f * 0.2f * (x * x + y * y + z * z);
            if (s.reach > 0.0f && std::isfinite(s.reach)) over.push_back(std::move(s));
        }
    }
    if (over.empty()) return out;
    const std::vector<std::vector<u32>> pieces = connected_pieces(mesh, triangle_materials, skin, true);
    for (usize i = 0; i < pieces.size() && out.size() < world::k_max_skin_wet_spots; ++i) {
        const bool under = std::any_of(over.begin(), over.end(), [&](const Shell& s) {
            return std::all_of(pieces[i].begin(), pieces[i].end(), [&](u32 v) {
                const std::array<float, 3> p = at(v);
                return std::any_of(s.points.begin(), s.points.end(), [&](const std::array<float, 3>& q) {
                    const float x = p[0] - q[0], y = p[1] - q[1], z = p[2] - q[2];
                    return x * x + y * y + z * z <= s.reach;
                });
            });
        });
        if (!under) continue;
        // (In the image's own square: a head's uvs may be a whole number along.)
        std::array<float, 4> box{2.0f, 2.0f, -2.0f, -2.0f};
        const geometry::Vertex& one = mesh.vertices[pieces[i][0]];
        const float u = std::floor(one.uv.u), v = std::floor(one.uv.v);
        for (const u32 k : pieces[i]) {
            const geometry::Vertex& c = mesh.vertices[k];
            box = {std::min(box[0], c.uv.u - u), std::min(box[1], c.uv.v - v), std::max(box[2], c.uv.u - u), std::max(box[3], c.uv.v - v)};
        }
        if (!(box[2] > box[0] && box[3] > box[1] && box[0] >= 0.0f && box[1] >= 0.0f && box[2] <= 1.0f && box[3] <= 1.0f)) continue;
        // Other skin painted within the box would turn wet with it: that corner stays as it is. (The two corners
        // painted in one place are one.)
        bool shared = false;
        for (usize other = 0; other < pieces.size() && !shared; ++other) {
            if (other == i) continue;
            usize within = 0;
            for (const u32 k : pieces[other]) {
                const float x = mesh.vertices[k].uv.u - std::floor(mesh.vertices[k].uv.u), y = mesh.vertices[k].uv.v - std::floor(mesh.vertices[k].uv.v);
                within += x >= box[0] && y >= box[1] && x <= box[2] && y <= box[3] ? 1u : 0u;
            }
            shared = within != 0 && within != pieces[other].size();
        }
        if (!shared && std::find(out.begin(), out.end(), box) == out.end()) out.push_back(box);
    }
    return out;
}

bool cc_is_cornea(std::string_view name) {
    return name.find("Cornea") != std::string_view::npos;
}

std::string cc_eyeball_of(std::string_view cornea) {
    std::string out(cornea);
    const usize at = out.find("Cornea");
    if (at != std::string::npos) out.replace(at, 6, "Eye");
    return out;
}

CcPart apply_cc_material(const CcMaterial& cc, std::string_view name, const std::string& folder, bool cornea_drawn,
                         bool hair_named, world::Material& material, std::vector<std::string>& warnings) {
    CcPart part;
    const auto file = [&](const std::string& named) -> std::string {
        if (named.empty()) return {};
        const std::string path = MeshLibrary::normalize(folder.empty() ? named : folder + "/" + named);
        std::error_code ec;
        if (path.size() > world::k_max_mesh_path_bytes || !std::filesystem::is_regular_file(from_utf8(path), ec)) {
            warnings.push_back("the image " + path + " the character's JSON names for \"" + std::string(name) +
                               "\" is missing; that map was left out");
            return {};
        }
        return path;
    };
    const auto read_image = [](const std::string& path, texture::Image& image) {
        std::vector<u8> bytes;
        std::string error, holder;
        u32 index = 0;
        if (TextureLibrary::split_image_ref(path, holder, index)) {
            if (!geometry::read_gltf_image(from_utf8(holder), index, bytes, error)) bytes.clear();
        } else if (auto read = read_binary_file(from_utf8(path))) {
            bytes = std::move(*read);
        }
        return !bytes.empty() && texture::decode_image(bytes, image, error);
    };
    world::MaterialMaps& maps = material.maps;
    if (maps.base_color.empty()) {
        maps.base_color = file(cc.base_color);
        if (!maps.base_color.empty()) material.base_color = {1.0f, 1.0f, 1.0f}; // (the map is the colour)
    }
    if (maps.normal.empty()) maps.normal = file(cc.normal);
    if (maps.occlusion.empty()) maps.occlusion = file(cc.occlusion);
    if (maps.roughness_metal.empty()) {
        if (maps.roughness.empty()) maps.roughness = file(cc.roughness);
        if (maps.metallic.empty()) maps.metallic = file(cc.metallic);
        // (As painted: the FBX's own values are a Phong material's, not these maps' scale.)
        if (!maps.roughness.empty()) material.roughness = 1.0f;
        if (!maps.metallic.empty()) material.metallic = 1.0f;
    }
    if (maps.opacity.empty() && !maps.base_color.empty() && !cc.opacity.empty()) {
        maps.opacity = file(cc.opacity);
        if (maps.opacity == maps.base_color) maps.opacity.clear(); // (the colour map's own alpha)
    }
    const bool cut = !maps.opacity.empty() || (material.alpha_cutoff > 0.0f && !maps.base_color.empty());
    // (Their opacity is painted to be blended: a low cutoff keeps the thin strokes.)
    // (Hair's own cutoff whatever the import gave: an FBX has none, only the usual one for
    // what its file blends, which eats thin strands.)
    const auto cut_out = [&](float cutoff, bool hair) {
        part.cut_out = true;
        if (hair || material.alpha_cutoff <= 0.0f) material.alpha_cutoff = cutoff;
    };
    const auto solid = [&] {
        part.solid = true;
        material.alpha_cutoff = 0.0f;
        material.glass = false;
        material.hair_cards.reset();
        maps.opacity.clear();
    };
    const auto unit = [](double v, double lo, double hi) { return static_cast<float>(std::clamp(v, lo, hi)); };
    // How glossy skin is, as Reallusion's own Unity importer makes it: its Specular as a ceiling
    // on the smoothness (Specular^0.157, at most 0.897, which Specular 0.5 reaches), times 1 less
    // its roughness scales (Micro Roughness Scale and Unmasked Roughness Scale; the importer's
    // shader takes the unmasked one only outside the areas its masks mark, which have scales of
    // their own: here both over the whole skin, the areas' as a share of that, skin_shine). Taken plainly, the
    // roughness map left skin wet and oily (the owner's PC, 2026-12-14). A Specular of 0 (a head
    // exported with baked skin, which the importer gives the body's) or none: 0.5, the most.
    const auto skin_gloss = [&](std::string_view specular_name, bool scales) {
        const double specular = cc.number(specular_name, 0.5);
        const double ceiling = std::min(std::pow(specular > 0.0 ? specular : 0.5, k_cc_gloss_power), k_cc_gloss_most);
        const double by = scales ? 1.0 - cc.number("Micro Roughness Scale", 0.0) - cc.number("Unmasked Roughness Scale", 0.0) : 1.0;
        return unit(ceiling * by, 0.0, 1.0);
    };
    // How that shine varies over it: its areas' own roughness scales, its Specular Mask and its
    // Cavity Map by Cavity Strength. (Left out, one even gloss over nose, cheeks, lips and pores
    // alike: much of what makes skin look like wax.)
    const auto skin_shine = [&] {
        world::SkinShine shine;
        shine.mask = file(cc.specular_mask);
        shine.cavity_map = file(cc.cavity);
        shine.cavity = unit(cc.number("Cavity Strength", 0.5), 0.0, 1.0);
        const double micro = cc.number("Micro Roughness Scale", 0.0);
        const double plain = 1.0 - micro - cc.number("Unmasked Roughness Scale", 0.0);
        for (usize i = 0; plain > 0.01 && i < k_shine_areas.size() && shine.areas.size() < world::k_max_skin_shine_areas; ++i) {
            world::SkinShineArea area;
            bool differs = false;
            for (usize c = 0; c < 4; ++c) {
                const char* const scale = k_shine_areas[i].scales[c];
                if (scale == nullptr) continue;
                area.gloss[c] = unit((1.0 - micro - cc.number(scale, 0.0)) / plain, 0.0, 2.0);
                differs = differs || std::abs(area.gloss[c] - 1.0f) > 0.005f;
            }
            if (!differs || cc.areas[i].empty()) continue;
            area.mask = file(cc.areas[i]);
            if (!area.mask.empty()) shine.areas.push_back(std::move(area));
        }
        return shine.empty() ? world::SkinShine{} : shine;
    };
    const auto skin_of = [&](double tiling, float strength, float gloss) {
        world::SkinLook skin;
        skin.detail_normal = file(cc.micro_normal);
        // Where it is thin (ears, nostrils, fingers): its Transmission Map, as Character
        // Creator and its importers light a backlit ear by (src/subsurface.h).
        skin.transmission_map = file(cc.transmission);
        skin.detail_tiling = unit(tiling, 1.0, 256.0);
        // (Character Creator's own depth for its fine normals: 0.4 on a face, 0.8 on a body.)
        skin.detail_strength = unit(cc.number("MicroNormal Strength", 1.0), 0.0, 1.0);
        skin.gloss = gloss;
        if (cc.scatter_radius) skin.scatter = unit(*cc.scatter_radius * 0.01, 0.0005, 0.1); // (centimetres)
        skin.strength = strength;
        // Skin relief's heights: Character Creator's Displacement channel, its Strength (0 to
        // 100) of k_cc_displacement_metres.
        skin.displacement = file(cc.displacement);
        if (!skin.displacement.empty()) {
            skin.displacement_depth = static_cast<float>(k_cc_displacement_metres * cc.displacement_strength / 100.0);
        }
        material.metallic = 0.0f;
        material.eye.reset();
        material.skin = skin;
    };
    switch (drawn_as(cc.shader, name)) {
    case CcShader::skin:
        solid();
        skin_of(cc.number("MicroNormal Tiling", 20.0), 1.0f, skin_gloss("_Specular", true));
        material.skin->shine = skin_shine();
        // Where its pores show and where its light spreads: its MicroNormalMask and SSS Map.
        if (!material.skin->detail_normal.empty()) material.skin->detail_mask = file(cc.micro_normal_mask);
        material.skin->spread_mask = file(cc.sss_map);
        // A head's mouth, nostrils and the gap of its lips, darkened as Character Creator's shader
        // does (its colour times each channel raised to "Inner Mouth Ao", "Nostril Ao", "Lips Gap
        // Ao"): worked into the colour texture.
        // And its second layers: "BaseColor Blend2" laid over the colour by its strength (kept
        // at 0 too, so its card can turn it up), "NormalMap Blend" added to the normal map.
        if (!maps.base_color.empty()) {
            world::ColourShade shade;
            if (!cc.mouth_cavity.empty()) {
                shade.hollow_power[0] = unit(cc.number("Inner Mouth Ao", 2.5), 0.0, 8.0);
                shade.hollow_power[1] = unit(cc.number("Nostril Ao", 2.5), 0.0, 8.0);
                shade.hollow_power[2] = unit(cc.number("Lips Gap Ao", 2.5), 0.0, 8.0);
                if (shade.hollow_power[0] > 0.0f || shade.hollow_power[1] > 0.0f || shade.hollow_power[2] > 0.0f) {
                    shade.hollows = file(cc.mouth_cavity);
                }
            }
            if (!cc.color_blend.empty()) {
                shade.overlay = file(cc.color_blend);
                if (!shade.overlay.empty()) shade.overlay_strength = unit(cc.number("BaseColor Blend2 Strength", 0.0), 0.0, 1.0);
            }
            if (shade.kept()) maps.shade = shade;
        }
        if (!maps.normal.empty() && maps.normal_second.empty() && !cc.normal_blend.empty()) {
            maps.normal_second = file(cc.normal_blend);
            if (!maps.normal_second.empty()) maps.normal_second_strength = unit(cc.number("NormalMap Blend Strength", 0.0), 0.0, 2.0);
        }
        break;
    case CcShader::flesh:
        solid();
        skin_of(cc.number("MicroNormal Tiling", 20.0), 0.5f, 1.0f); // (its roughness as painted)
        break;
    case CcShader::eye: {
        const bool cornea = cc_is_cornea(name);
        if (cornea ? maps.base_color.empty() : cornea_drawn) {
            part.hidden = true;
            break;
        }
        solid();
        // (Its "Normal" image is left out, as Reallusion's Unity importer does for an eye and
        // Character Creator shows no sign of it: as baked it holds
        // a ring of slivers with normals tipped flat, and one drew as a black wedge at the outer
        // corner of her eye: the owner's PC against Character Creator 5, 2026-12-31.)
        maps.normal.clear();
        world::EyeLook eye;
        eye.painted = !maps.base_color.empty();
        // Painted, the iris fills a fixed share of the image whatever the eye's own iris size
        // (Character Creator scales the image to it): 0.147 of the sclera's share of the uv.
        eye.iris_radius = eye.painted ? unit(0.147 / std::clamp(cc.number("Sclera UV Radius", 0.93), 0.3, 1.0), 0.02, 0.5)
                                      : unit(cc.number("Iris UV Radius", 0.15), 0.02, 0.5);
        // Its ring's width: Character Creator's Limbus UV Width Color, in the uvs as its Iris UV
        // Radius is.
        // Reallusion's Unity importer scales both by its Iris Scale, so the ring is the width of
        // its 0.15 iris.
        if (const double width = cc.number("Limbus UV Width Color", -1.0); width >= 0.0) {
            eye.limbal = unit(width / 0.15, 0.0, 0.5);
        }
        // Painted, its edge soft as Character Creator draws it: the iris gives way to the white by
        // it from half the limbus's width (Limbus UV Width Color) inside the painted edge out to a
        // fifth past it, and the painted white comes back as far past that. (Its iris drawn
        // sharp, the thin dark outline painted round her iris drew as a dark rim; Character
        // Creator 5 shows a soft blue-grey band there. Across her iris's edge against the owner's
        // Character Creator 5 close-up, this 0.27 off in all, sharp 0.70, 2026-12-24.) (The cornea's
        // map alone: the eyeball under a painted cornea is not drawn.) The edge and
        // white measured from the map; one that can't be read or told: as painted.
        if (eye.painted && cornea) {
            texture::Image image;
            if (read_image(maps.base_color, image)) {
                const float edge = cc_painted_iris_radius(image.width, image.height, image.rgba);
                constexpr float none = std::numeric_limits<float>::quiet_NaN();
                const Vec3 white = std::isfinite(edge) ? cc_painted_white(image.width, image.height, image.rgba, edge) : Vec3{none, none, none};
                const double read_width = cc.number("Limbus UV Width Color", 0.055);
                const double width = std::isfinite(read_width) ? std::clamp(read_width, 0.005, 0.1) : 0.055;
                if (std::isfinite(edge) && edge >= 0.6f * eye.iris_radius && edge <= 1.4f * eye.iris_radius &&
                    std::isfinite(white.x) && std::isfinite(white.y) && std::isfinite(white.z)) {
                    eye.white_to = unit((edge + 0.2 * width) / eye.iris_radius, 0.02, 4.0);
                    eye.white_from = unit(std::min((edge - 0.5 * width) / eye.iris_radius, double{eye.white_to} - 0.02), 0.0, 4.0);
                    eye.white_color = {unit(white.x, 0.0, 1.0), unit(white.y, 0.0, 1.0), unit(white.z, 0.0, 1.0)};
                }
            }
        }
        // How dark: as Reallusion's Unity importer reads Limbus Dark Scale, the iris darkening wholly
        // (toward its black Limbus Color), smoothly from 0.01^0.2 / scale of its 0.15 iris out over
        // 2 (0.5^0.2 - 0.01^0.2) / scale. (Taken as one depth where the engine's ring is whole, her
        // scale 5 drew 0.02 deep and no dark edge inside her iris, which Character Creator 5 shows:
        // the owner's PC, 2026-12-23.)
        {
            const double read_scale = cc.number("Limbus Dark Scale", 9.0);
            const double dark_scale = std::isfinite(read_scale) ? std::max(read_scale, 0.1) : 9.0;
            const double from = std::pow(0.01, 0.2) / dark_scale / 0.15; // iris radii
            const double over = 2.0 * (std::pow(0.5, 0.2) - std::pow(0.01, 0.2)) / dark_scale / 0.15;
            eye.limbal_darkness = 1.0f;
            eye.limbal_to = unit(from + over, 0.02, 4.0);
            eye.limbal_from = unit(std::min(from, double{eye.limbal_to} - 0.02), 0.0, 4.0);
        }
        // Character Creator draws the white and the iris by their ScleraBrightness and Iris Color
        // Brightness as Reallusion's Unity importer reads them (the white ^0.65, the iris x1.5: taken
        // as they are, her 0.65 and 0.8 drew both darker than Character Creator 5 does), the white
        // darkening toward the corners toward its Eye Corner Darkness Color (bytes, taken as linear as
        // hair's colours are), and the whole eye wet at its sclera's and iris's roughness.
        // (The white x1.25 over that: her white against her iris then matches the owner's Character
        // Creator 5 close-up best, of 0.756 to 0.95 tried with the iris at 1.2, 1 and 0.9, measured
        // across the eye on his PC, 2026-12-23.)
        // (A file with no ScleraBrightness: the engine's 1.)
        if (const double sclera = cc.number("ScleraBrightness", -1.0); sclera >= 0.0) {
            eye.white_brightness = unit(1.25 * std::pow(sclera, 0.65), 0.0, 2.0);
        }
        // (A file with no Iris Color Brightness: the engine's 1, not Character Creator's default 1 x 1.5.)
        eye.iris_brightness = unit(1.5 * cc.number("Iris Color Brightness", 1.0 / 1.5), 0.0, 2.0);
        // The corners' shade as its shader masks it: wholly that colour from Shadow Radius x
        // Sclera UV Radius out from the eye's centre (uv), fading in from Shadow Hardness of that.
        if (const auto corner = cc.triple("Eye Corner Darkness Color", {-1.0, -1.0, -1.0}); corner[0] >= 0.0) {
            eye.shade_color = {unit(corner[0] / 255.0, 0.0, 1.0), unit(corner[1] / 255.0, 0.0, 1.0), unit(corner[2] / 255.0, 0.0, 1.0)};
            eye.shade = 1.0f;
            const double to = std::clamp(cc.number("Shadow Radius", 0.279) * cc.number("Sclera UV Radius", 0.93), 0.02, 1.0);
            eye.shade_to = unit(to, 0.02, 1.0);
            eye.shade_from = unit(to * std::clamp(cc.number("Shadow Hardness", 0.5), 0.0, 0.99), 0.0, 1.0);
        }
        // (The cornea's: its iris's roughness, as the Blender importer's cornea.)
        if (const double wet = cc.number("_Iris Roughness", -1.0); wet >= 0.0) eye.cornea_roughness = unit(wet, 0.045, 1.0);
        // (A cornea's mesh bulges over the iris itself: the look's own bulge only a little on top.)
        if (cornea) eye.bulge = 0.1f;
        material.metallic = 0.0f;
        material.skin.reset();
        material.eye = eye;
        // Its second colour layer ("EyeBlendMap2", by half its "BlendMap2 Strength" as Reallusion's
        // Unity importer reads it): worked into the colour texture, as a head's is.
        if (const double laid = 0.5 * cc.number("BlendMap2 Strength", 0.0); laid > 0.0 && !cc.eye_blend.empty()) {
            if (eye.painted) {
                maps.shade.overlay = file(cc.eye_blend);
                if (!maps.shade.overlay.empty()) maps.shade.overlay_strength = unit(laid, 0.0, 1.0);
            } else {
                warnings.push_back("the second colour layer of the eye \"" + std::string(name) +
                                   "\" is not drawn: the eye has no colour image for it to be painted into");
            }
        }
        // Its other images change the picture only by these numbers, and are not drawn: said
        // where they would. (Flat, the white's bumps are none; with no inner scale, the iris has
        // no inner colour. The iris's own bump map: Reallusion's own importers leave it out too.)
        if (!cc.sclera_normal.empty() && cc.number("Sclera Flatten Normal", 1.0) < 1.0) {
            warnings.push_back("the eye \"" + std::string(name) + "\" has bumps on its white (Sclera Flatten Normal under 1), which are not drawn");
        }
        if (!cc.inner_iris_mask.empty() && cc.number("Iris Inner Scale", 0.0) > 0.0) {
            warnings.push_back("the eye \"" + std::string(name) + "\" has an inner iris colour (Iris Inner Scale over 0), which is not drawn");
        }
        break;
    }
    case CcShader::eye_occlusion:
    // (The tear line: a blended wet shell CC draws as a highlight alone. As glass it would turn on
    // the glass passes, a full-screen pass and its targets, for every character, and blur the
    // lid's edge: the eye draws it instead, cc_tear_line.)
    case CcShader::tearline: part.hidden = true; break;
    case CcShader::teeth: {
        solid();
        material.metallic = 0.0f;
        // Character Creator's teeth shader: teeth and gums (told apart by "Gums Mask") each with a
        // brightness and saturation, darker to the back of the mouth ("Gradient AO": red for the
        // lower teeth, green for the upper). Worked into the colour texture where there is one;
        // a plain colour takes the teeth's brightness alone. (A saturation is 1 less its
        // "Desaturation", which may be under 0: more colour than painted.)
        if (!maps.base_color.empty()) {
            world::ColourShade shade;
            shade.brightness[0] = unit(cc.number("Teeth Brightness", 0.7), 0.0, 2.0);
            shade.saturation[0] = unit(1.0 - cc.number("Teeth Desaturation", 0.1), 0.0, 2.0);
            shade.brightness[1] = unit(cc.number("Gums Brightness", 0.9), 0.0, 2.0);
            shade.saturation[1] = unit(1.0 - cc.number("Gums Desaturation", 0.0), 0.0, 2.0);
            shade.kinds = file(cc.gums_mask);
            if (shade.kinds.empty()) shade.brightness[1] = shade.brightness[0], shade.saturation[1] = shade.saturation[0];
            shade.gradient = file(cc.gradient_ao);
            shade.gradient_channel = cc.number("Is Upper Teeth", 0.0) > 0.5 ? 1 : 0;
            shade.front = unit(cc.number("Front AO", 1.0), 0.0, 1.5);
            shade.back = shade.gradient.empty() ? shade.front : unit(cc.number("Back AO", 0.0), 0.0, 1.5);
            maps.shade = shade;
        } else {
            const float bright = unit(cc.number("Teeth Brightness", 0.7), 0.05, 1.0);
            material.base_color = {material.base_color.x * bright, material.base_color.y * bright, material.base_color.z * bright};
        }
        if (maps.roughness.empty() && maps.roughness_metal.empty()) material.roughness = unit(cc.number("Front Roughness", 0.4), 0.05, 1.0);
        break;
    }
    case CcShader::tongue: {
        solid();
        // (Its Front Specular, as the importer's tongue.)
        skin_of(cc.number("MicroNormal Tiling", 4.0), 0.6f, skin_gloss("Front Specular", false));
        material.skin->scatter = 0.008f;
        // Its colour as Character Creator's tongue shader: "_Brightness", "_Desaturation", and
        // darker to the back ("Gradient AO"'s blue), worked into the colour texture.
        if (!maps.base_color.empty()) {
            world::ColourShade shade;
            shade.brightness[0] = shade.brightness[1] = unit(cc.number("_Brightness", 1.0), 0.0, 2.0);
            shade.saturation[0] = shade.saturation[1] = unit(1.0 - cc.number("_Desaturation", 0.0), 0.0, 2.0);
            shade.gradient = file(cc.gradient_ao);
            shade.gradient_channel = 2;
            shade.front = unit(cc.number("Front AO", 1.0), 0.0, 1.5);
            shade.back = shade.gradient.empty() ? shade.front : unit(cc.number("Back AO", 0.0), 0.0, 1.5);
            if (shade.kept()) maps.shade = shade;
        }
        if (maps.roughness.empty() && maps.roughness_metal.empty()) material.roughness = unit(cc.number("Front Roughness", 0.3), 0.05, 1.0);
        break;
    }
    case CcShader::hair:
        if (!maps.base_color.empty()) {
            cut_out(0.3f, true);
            material.hair_cards = cc_hair_look(cc, file);
            material.two_sided = true;
            material.metallic = 0.0f;
            // (Its roughness map's strength, as the public Blender importer reads it: by its
            // square root; and its colour map's.)
            if (!maps.roughness.empty()) material.roughness = unit(std::sqrt(unit(cc.number("Hair Roughness Map Strength", 1.0), 0.0, 1.0)), 0.0, 1.0);
            const float diffuse = unit(cc.number("Diffuse Strength", 1.0), 0.0, 1.0);
            material.base_color = {material.base_color.x * diffuse, material.base_color.y * diffuse, material.base_color.z * diffuse};
        }
        break;
    case CcShader::plain:
        if (cut) {
            // (Lashes and brows on soft maps, painted to be blended: cut where they cover as much as
            // they would blended. Cut at 0.2, a body's own lashes covered twice that, and filled the
            // finer set worn over them into solid clumps: the owner's PC against Character Creator 5,
            // 2026-12-31.)
            float cutoff = 0.4f;
            if (hair_named) {
                cutoff = 0.2f;
                texture::Image cover;
                const bool own = maps.opacity.empty(); // (the colour map's own alpha)
                if (read_image(own ? maps.base_color : maps.opacity, cover)) {
                    cutoff = cc_fair_cutoff(cover.width, cover.height, cover.rgba, own, cutoff);
                }
            }
            cut_out(cutoff, hair_named);
            material.two_sided = material.two_sided || cc.two_sided;
            if (hair_named) {
                material.hair_cards = world::HairCardLook{};
                material.two_sided = true;
                material.metallic = 0.0f;
            }
        }
        break;
    }
    // Its "Blend" layer (any material may carry one; hair's darkens the strands lying deep):
    // worked into the colour texture as the head's second layer is, where that has not taken
    // the place, by its mode. (A mode that is not drawn, or no colour image to work it into: said.)
    // (A second colour layer of no strength, kept only for its card, gives its place up.)
    if (!cc.blend.empty() && cc.blend_strength > 0.0 && !part.hidden) {
        const bool multiplies = cc.blend_mode.empty() || cc.blend_mode == "Multiply";
        if (!blend_drawn(cc)) {
            warnings.push_back("the Blend layer of \"" + std::string(name) + "\" is of the mode " + cc.blend_mode +
                               ", which is not drawn (Multiply and Overlay are)");
        } else if (maps.base_color.empty()) {
            warnings.push_back("the Blend layer of \"" + std::string(name) + "\" is not drawn: the part has no colour image for it to be painted into");
        } else if (!maps.shade.overlay.empty() && maps.shade.overlay_strength > 0.0f) {
            warnings.push_back("the Blend layer of \"" + std::string(name) +
                               "\" is not drawn: this part already has a second colour layer (BaseColor Blend2 or EyeBlendMap2), and one is drawn");
        } else if (std::string layer = file(cc.blend); !layer.empty()) {
            maps.shade.overlay = std::move(layer);
            maps.shade.overlay_strength = unit(cc.blend_strength / 100.0, 0.0, 1.0);
            maps.shade.overlay_multiplies = multiplies;
        }
    }
    return part;
}

} // namespace giant::editor
