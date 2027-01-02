// A material's image files over MCP (world::MaterialMaps): the "maps"
// argument entities and scatter items share, and how it reads back.
#pragma once

#include "mesh_library.h"
#include "texture_library.h"

#include "giant/ai/commands.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace giant::editor {

inline ai::Json maps_schema() {
    const auto path = [](const char* description) {
        return ai::Json{{"type", "string"},
                        {"maxLength", world::k_max_mesh_path_bytes},
                        {"description", description}};
    };
    ai::Json j = {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"base_color", path("Colour image (PNG, JPEG, TGA or BMP), multiplying base_color: set "
                                  "base_color to [1, 1, 1] to show it as painted.")},
              {"normal", path("Tangent-space normal map, green up (OpenGL/glTF) unless normal_green_down.")},
              {"roughness_metal", path("glTF metallic-roughness image: roughness in green, metallic in blue, "
                                       "multiplying roughness and metallic (set both to 1 to use it as "
                                       "painted). Filtered with the normal map's detail, so distant "
                                       "bumps do not sparkle.")},
              {"occlusion", path("Ambient occlusion image (red): dims sky, bounce and reflected light in "
                                 "creases, not the sun.")},
              {"roughness", path("A grey roughness image of its own (as FBX exporters and Character Creator "
                                 "write them), multiplying roughness. Read where there is no roughness_metal.")},
              {"metallic", path("A grey metalness image of its own, multiplying metallic. Read where there "
                                "is no roughness_metal.")},
              {"opacity", path("A grey opacity image of its own (white: there), for cut-outs whose file keeps "
                               "it apart from the colour: it becomes the base_color map's alpha. Read only "
                               "with a base_color map.")},
              {"normal_green_down", {{"type", "boolean"},
                                     {"description", "The normal map was made for DirectX (green "
                                                     "pointing down the image). Default false."}}}}},
            {"description",
             "Image files drawn over the uvs (paths from the editor's working folder, or an image "
             "inside a glTF as \"file.glb#image2\"; \"\" "
             "removes one; fields left out are kept). Built-in shapes and meshes whose file has "
             "uvs (list_meshes: uvs) show them; others draw the plain values. Cooked in the "
             "background the first time they are drawn (at most 4096 texels a side; sharp levels "
             "stream in where drawn up close) and kept "
             "cooked in giant_cache/textures under the working folder; the plain values show "
             "until then, a cut-out not at all (get_textures)."}};
    // (Added one at a time: a longer nested list costs MSVC much more to read.)
    j["properties"]["emissive"] = path("Glow image (colour), multiplying emissive: where and in what colour it "
                                       "glows (set emissive to the brightness, e.g. [1, 1, 1], to show it as "
                                       "painted).");
    j["properties"]["through"] = path("Colour image of the sun's light through a thin surface (a leaf's, "
                                      "yellower than its face), multiplying through_color. Read only where "
                                      "through_color is given.");
    // The colour's shading (world::ColourShade), built a level at a time for the same reason.
    const auto number = [](double least, double most, const char* about) {
        ai::Json n = ai::Json::object();
        n["type"] = "number";
        n["minimum"] = least;
        n["maximum"] = most;
        n["description"] = about;
        return n;
    };
    ai::Json shade = ai::Json::object();
    shade["type"] = "object";
    shade["additionalProperties"] = false;
    shade["description"] = "Shading worked into the base_color texture as it is cooked, so drawing it costs nothing more "
                           "(a mouth's teeth, gums and tongue, a head's nostrils and mouth). Fields left out are kept; "
                           "read only with a base_color map.";
    shade["properties"]["gradient"] = path("Image running from the front (white) to the back (black), as a mouth's; \"\" for none.");
    ai::Json channel = ai::Json::object();
    channel["type"] = "integer";
    channel["minimum"] = 0;
    channel["maximum"] = 2;
    channel["description"] = "Which channel of gradient is read: 0 red, 1 green, 2 blue. Default 0.";
    shade["properties"]["gradient_channel"] = std::move(channel);
    shade["properties"]["front"] = number(0, 4, "The colour times this at the front (all over without a gradient). Default 1.");
    shade["properties"]["back"] = number(0, 4, "The colour times this at the gradient's black end. Default 1.");
    shade["properties"]["kinds"] = path("Image whose green tells two kinds of surface apart (white the first, as teeth; black "
                                        "the second, as gums); \"\" for none: the first all over.");
    shade["properties"]["brightness"] = number(0, 4, "The first kind's brightness. Default 1.");
    shade["properties"]["saturation"] = number(0, 4, "The first kind's saturation (1 as painted, 0 grey). Default 1.");
    shade["properties"]["second_brightness"] = number(0, 4, "The second kind's brightness. Default 1.");
    shade["properties"]["second_saturation"] = number(0, 4, "The second kind's saturation. Default 1.");
    shade["properties"]["hollows"] = path("Image whose green, blue and alpha are white outside a hollow each and darker in it "
                                          "(a head's mouth, nostrils and the gap of its lips); \"\" for none.");
    shade["properties"]["hollow_green"] = number(0, 8, "How dark the hollow in green (a mouth) is drawn: the colour times that "
                                                        "channel raised to this. Default 0: not darkened.");
    shade["properties"]["hollow_blue"] = number(0, 8, "The same for the hollow in blue (nostrils). Default 0.");
    shade["properties"]["hollow_alpha"] = number(0, 8, "The same for the hollow in alpha (the gap of the lips). Default 0.");
    shade["properties"]["overlay"] = path("A second colour layer laid over the colour as an overlay (dark darkens, light lightens, mid "
                                          "grey leaves it); \"\" for none.");
    shade["properties"]["overlay_strength"] = number(0, 1, "How much of the overlay is laid on. Default 0: none.");
    shade["properties"]["overlay_multiplies"] = {{"type", "boolean"},
                                                 {"description", "The layer multiplies the colour instead (white leaves it, dark darkens): "
                                                                 "Character Creator's Blend map of the Multiply mode. Default false."}};
    j["properties"]["shade"] = std::move(shade);
    j["properties"]["normal_second"] = path("A second normal map over normal's (the same uvs and green): its slopes are added, worked "
                                            "into the normal texture as it is cooked. Nothing without normal. \"\" for none.");
    j["properties"]["normal_second_strength"] = number(0, 2, "How deep the second normal map's bumps are. Default 1.");
    return j;
}

// Applies `json` (maps_schema) to `maps`; returns what is wrong (a file
// that does not exist), or "".
inline std::string apply_maps(const ai::Json& json, world::MaterialMaps& maps) {
    const auto field = [&](const char* key, std::string& out) -> std::string {
        if (!json.contains(key)) return {};
        const std::string given = json[key].get<std::string>();
        if (given.empty()) {
            out.clear();
            return {};
        }
        if (given.starts_with(TextureLibrary::k_built_in_prefix)) { // (an image the editor makes: no file)
            if (!TextureLibrary::built_in_image_there(given)) return std::string("maps.") + key + ": no built-in image " + given;
            out = given;
            return {};
        }
        const std::string path = MeshLibrary::normalize(given);
        std::string file = path; // an image inside a glTF ("x.glb#image2"): the glTF
        u32 image = 0;
        TextureLibrary::split_image_ref(path, file, image);
        std::error_code ec;
        const std::u8string utf8(file.begin(), file.end());
        if (!std::filesystem::is_regular_file(std::filesystem::path(utf8), ec)) {
            return std::string("maps.") + key + ": no file " + path;
        }
        out = path;
        return {};
    };
    for (const auto& [key, out] : {std::pair<const char*, std::string*>{"base_color", &maps.base_color},
                                   {"normal", &maps.normal},
                                   {"roughness_metal", &maps.roughness_metal},
                                   {"occlusion", &maps.occlusion},
                                   {"roughness", &maps.roughness},
                                   {"metallic", &maps.metallic},
                                   {"opacity", &maps.opacity},
                                   {"emissive", &maps.emissive},
                                   {"through", &maps.through},
                                   {"normal_second", &maps.normal_second}}) {
        if (std::string bad = field(key, *out); !bad.empty()) return bad;
    }
    maps.normal_second_strength = json.value("normal_second_strength", maps.normal_second_strength);
    maps.normal_green_down = json.value("normal_green_down", maps.normal_green_down);
    if (const auto shade = json.find("shade"); shade != json.end()) {
        world::ColourShade& s = maps.shade;
        // (The same checks, reading from the shade's own keys.)
        const auto image = [&](const char* key, std::string& out) -> std::string {
            if (!shade->contains(key)) return {};
            world::MaterialMaps probe;
            ai::Json as_base = ai::Json::object();
            as_base["base_color"] = (*shade)[key];
            if (std::string bad = apply_maps(as_base, probe); !bad.empty()) {
                return "maps.shade." + std::string(key) + bad.substr(std::string("maps.base_color").size());
            }
            out = probe.base_color;
            return {};
        };
        if (std::string bad = image("gradient", s.gradient); !bad.empty()) return bad;
        if (std::string bad = image("kinds", s.kinds); !bad.empty()) return bad;
        if (std::string bad = image("hollows", s.hollows); !bad.empty()) return bad;
        if (std::string bad = image("overlay", s.overlay); !bad.empty()) return bad;
        s.overlay_strength = shade->value("overlay_strength", s.overlay_strength);
        s.overlay_multiplies = shade->value("overlay_multiplies", s.overlay_multiplies);
        if (s.overlay.empty()) s.overlay_multiplies = false; // (no layer: nothing to say how it is laid)
        s.gradient_channel = shade->value("gradient_channel", s.gradient_channel);
        s.front = shade->value("front", s.front);
        s.back = shade->value("back", s.back);
        s.brightness[0] = shade->value("brightness", s.brightness[0]);
        s.saturation[0] = shade->value("saturation", s.saturation[0]);
        s.brightness[1] = shade->value("second_brightness", s.brightness[1]);
        s.saturation[1] = shade->value("second_saturation", s.saturation[1]);
        s.hollow_power[0] = shade->value("hollow_green", s.hollow_power[0]);
        s.hollow_power[1] = shade->value("hollow_blue", s.hollow_power[1]);
        s.hollow_power[2] = shade->value("hollow_alpha", s.hollow_power[2]);
    }
    return {};
}

// The "shine" of a skin (world::SkinShine). Built a level at a time: written as one nested list
// inside skin_schema, MSVC ran out of memory trying every way its braces could be read (C1060).
inline ai::Json skin_shine_schema() {
    const auto image = [](const char* description) {
        ai::Json j = ai::Json::object();
        j["type"] = "string";
        j["maxLength"] = world::k_max_mesh_path_bytes;
        j["description"] = description;
        return j;
    };
    ai::Json one = ai::Json::object();
    one["type"] = "number";
    one["minimum"] = 0;
    one["maximum"] = 2;
    ai::Json gloss = ai::Json::object();
    gloss["type"] = "array";
    gloss["items"] = std::move(one);
    gloss["minItems"] = 4;
    gloss["maxItems"] = 4;
    gloss["description"] = "Each part's smoothness times this (over 1 shinier).";
    ai::Json area = ai::Json::object();
    area["type"] = "object";
    area["additionalProperties"] = false;
    area["required"] = std::vector<std::string>{"mask", "gloss"};
    area["properties"]["mask"] = image("Image with a part of the skin in each of its four channels.");
    area["properties"]["mask"]["minLength"] = 1;
    area["properties"]["gloss"] = std::move(gloss);
    ai::Json areas = ai::Json::object();
    areas["type"] = "array";
    areas["maxItems"] = world::k_max_skin_shine_areas;
    areas["items"] = std::move(area);
    areas["description"] = "Parts of the skin shinier or duller than the rest (nose, cheeks, lips); replaces the list.";
    ai::Json cavity = ai::Json::object();
    cavity["type"] = "number";
    cavity["minimum"] = 0;
    cavity["maximum"] = 1;
    cavity["description"] = "How much the cavity map counts. Default 0.5.";
    ai::Json shine = ai::Json::object();
    shine["type"] = "object";
    shine["additionalProperties"] = false;
    shine["description"] = "How its shine varies over it, so it does not look like wax: cooked into the roughness "
                           "texture (needs a roughness map), free to draw. Character Creator characters come with "
                           "theirs.";
    shine["properties"]["mask"] =
        image("Image whose red says how much of its highlights and reflections the skin keeps; \"\" for none.");
    shine["properties"]["cavity_map"] = image("Likewise, dark in the pores and creases; \"\" for none.");
    shine["properties"]["cavity"] = std::move(cavity);
    shine["properties"]["areas"] = std::move(areas);
    ai::Json share = ai::Json::object();
    share["type"] = "number";
    share["minimum"] = 0;
    share["maximum"] = 1;
    ai::Json spot = ai::Json::object();
    spot["type"] = "array";
    spot["items"] = share;
    spot["minItems"] = 4;
    spot["maxItems"] = 4;
    ai::Json spots = ai::Json::object();
    spots["type"] = "array";
    spots["maxItems"] = world::k_max_skin_wet_spots;
    spots["items"] = std::move(spot);
    spots["description"] = "Boxes of its uvs, each [least u, least v, most u, most v], that are wet: the inner corners of the eyes; "
                           "replaces the list.";
    share["description"] = "How wet wet_spots are: 1 a clear film of water, 0 as the skin beside. Default 1.";
    shine["properties"]["wet_spots"] = std::move(spots);
    shine["properties"]["wet"] = std::move(share);
    return shine;
}

// A material's skin over MCP (world::SkinLook): the "skin" argument
// entities and scatter items share, and how it reads back.
inline ai::Json skin_schema() {
    const auto number = [](double lo, double hi, const char* description) {
        return ai::Json{{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
    };
    ai::Json j = {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"on", {{"type", "boolean"},
                      {"description", "false: not skin any more (its values dropped). Default true."}}},
              {"scatter", number(0.0005, 0.1, "How far light spreads under it at its widest, metres (red "
                                              "furthest, blue least). Default 0.012: a face.")},
              {"strength", number(0, 1, "How much of its diffuse light spreads. Default 1.")},
              {"lobe_roughness",
               {{"type", "array"},
                {"items", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 4}}},
                {"minItems", 2},
                {"maxItems", 2},
                {"description", "Its highlight's two lobes, each the roughness times this: a sharp sheen "
                                "and a broad soft one. Default [0.75, 1.3]."}}},
              {"lobe_mix", number(0, 1, "How much of the highlight the second (broad) lobe is. Default 0.15.")},
              {"transmission", number(0, 1, "How much light from the sun or a lamp casting shadows passes "
                                            "through its thin parts (ears, fingers), reddened. Default 1.")},
              {"transmission_map", {{"type", "string"},
                                    {"maxLength", world::k_max_mesh_path_bytes},
                                    {"description", "Where it is thin, over the uvs (Character Creator's "
                                                    "Transmission Map: white ear rims and nostrils): light "
                                                    "from behind glows through by it (from 0.75, whole "
                                                    "from 0.9), the same at any size; \"\" for none (the "
                                                    "default: how far the "
                                                    "light goes through, by its shadow depths, decides)."}}},
              {"detail_normal", {{"type", "string"},
                                 {"maxLength", world::k_max_mesh_path_bytes},
                                 {"description", "A fine normal map (pores, wrinkles; green up unless "
                                                 "detail_green_down) tiled over the uvs on top of the "
                                                 "material's own normal map; \"\" for none (the default)."}}},
              {"detail_tiling", number(1, 256, "How many times the detail map repeats across the uvs. "
                                               "Default 16.")},
              {"detail_strength", number(0, 1, "How deep the detail map's bumps are, of the map's own "
                                                "(Character Creator's MicroNormal Strength). Seen so close "
                                                "its texels grow past a pixel (a giant's skin), finer copies "
                                                "fade in below. Default 1.")},
              {"gloss", number(0, 1, "How glossy the skin is: its roughness is 1 - gloss times "
                                     "(1 - the material's), so 1 keeps the material's and less is "
                                     "rougher. Character Creator skin imports about 0.85. Default 1.")},
              {"detail_green_down", {{"type", "boolean"},
                                     {"description", "The detail map was made for DirectX. Default false."}}},
              {"displacement", {{"type", "string"},
                                {"maxLength", world::k_max_mesh_path_bytes},
                                {"description", "Skin relief's height map over the mesh's uvs (red: 0 low, 1 "
                                                "high; Character Creator's Displacement channel): near the "
                                                "camera an animated character's triangles are cut finer and "
                                                "pushed out by it; \"\" for none (the default: rounded "
                                                "alone)."}}},
              {"displacement_depth", number(0, 0.05, "Metres the displacement map's whole range spans at "
                                                     "the character's own size (a giant's grows with her). "
                                                     "Default 0 (none).")},
              {"relief_levels", {{"type", "integer"},
                                 {"minimum", 0},
                                 {"maximum", 6},
                                 {"description", "How finely skin relief may cut each triangle edge near "
                                                 "the camera: up to 2^levels pieces (0: no relief; render "
                                                 "setting skin_relief turns it off for all). Default 5."}}},
              {"shine", skin_shine_schema()}}},
            {"description",
             "Skin (characters): its light spreads under the surface and passes through thin parts, "
             "with a two-lobe highlight (render setting subsurface_scattering spreads it). Fields "
             "left out keep their value (the defaults when it was not skin). Not on the ground."}};
    // (Added a step at a time: a longer nested list ran MSVC out of memory.)
    ai::Json mask = ai::Json::object();
    mask["type"] = "string";
    mask["maxLength"] = world::k_max_mesh_path_bytes;
    mask["description"] = "Where the detail normals show, over the uvs (an image's red: white all of them, black none, as "
                          "lips and lids have no pores; Character Creator's MicroNormalMask); \"\" for none: everywhere.";
    j["properties"]["detail_mask"] = mask;
    mask["description"] = "Where the light spreads, over the uvs (an image's red: mid grey as strength says, black not at "
                          "all, white twice it, kept to 1; Character Creator's SSS Map); \"\" for none: strength everywhere.";
    j["properties"]["spread_mask"] = std::move(mask);
    return j;
}

// An image file a look names over MCP (`given`, any spelling) into `to`: "" clears it;
// otherwise returns what is wrong (`what`: no such file), or "".
inline std::string look_image(const std::string& given, const char* what, std::string& to) {
    if (given.empty()) {
        to.clear();
        return {};
    }
    const std::string path = MeshLibrary::normalize(given);
    std::string file = path;
    u32 image = 0;
    TextureLibrary::split_image_ref(path, file, image);
    std::error_code ec;
    const std::u8string utf8(file.begin(), file.end());
    if (!std::filesystem::is_regular_file(std::filesystem::path(utf8), ec)) {
        return std::string(what) + ": no file " + path;
    }
    to = path;
    return {};
}

// Applies `json` (skin_schema) to `skin`; returns what is wrong (a detail
// map file that does not exist), or "".
inline std::string apply_skin(const ai::Json& json, std::optional<world::SkinLook>& skin) {
    if (!json.value("on", true)) {
        skin.reset();
        return {};
    }
    world::SkinLook s = skin.value_or(world::SkinLook{});
    s.scatter = json.value("scatter", s.scatter);
    s.strength = json.value("strength", s.strength);
    if (const auto lobes = json.find("lobe_roughness"); lobes != json.end()) {
        s.lobe_roughness[0] = (*lobes)[0].get<float>();
        s.lobe_roughness[1] = (*lobes)[1].get<float>();
    }
    s.lobe_mix = json.value("lobe_mix", s.lobe_mix);
    s.transmission = json.value("transmission", s.transmission);
    s.detail_tiling = json.value("detail_tiling", s.detail_tiling);
    s.detail_strength = json.value("detail_strength", s.detail_strength);
    s.gloss = json.value("gloss", s.gloss);
    s.detail_green_down = json.value("detail_green_down", s.detail_green_down);
    s.displacement_depth = json.value("displacement_depth", s.displacement_depth);
    s.relief_levels = json.value("relief_levels", s.relief_levels);
    if (const auto detail = json.find("detail_normal"); detail != json.end()) {
        if (std::string bad = look_image(detail->get<std::string>(), "skin.detail_normal", s.detail_normal); !bad.empty()) {
            return bad;
        }
    }
    if (const auto map = json.find("transmission_map"); map != json.end()) {
        if (std::string bad = look_image(map->get<std::string>(), "skin.transmission_map", s.transmission_map); !bad.empty()) {
            return bad;
        }
    }
    if (const auto map = json.find("detail_mask"); map != json.end()) {
        if (std::string bad = look_image(map->get<std::string>(), "skin.detail_mask", s.detail_mask); !bad.empty()) return bad;
    }
    if (const auto map = json.find("spread_mask"); map != json.end()) {
        if (std::string bad = look_image(map->get<std::string>(), "skin.spread_mask", s.spread_mask); !bad.empty()) return bad;
    }
    if (const auto map = json.find("displacement"); map != json.end()) {
        if (std::string bad = look_image(map->get<std::string>(), "skin.displacement", s.displacement); !bad.empty()) {
            return bad;
        }
    }
    if (const auto shine = json.find("shine"); shine != json.end()) {
        if (const auto map = shine->find("mask"); map != shine->end()) {
            if (std::string bad = look_image(map->get<std::string>(), "skin.shine.mask", s.shine.mask); !bad.empty()) return bad;
        }
        if (const auto map = shine->find("cavity_map"); map != shine->end()) {
            if (std::string bad = look_image(map->get<std::string>(), "skin.shine.cavity_map", s.shine.cavity_map); !bad.empty()) return bad;
        }
        s.shine.cavity = shine->value("cavity", s.shine.cavity);
        if (const auto areas = shine->find("areas"); areas != shine->end()) {
            s.shine.areas.clear();
            for (const ai::Json& given : *areas) {
                world::SkinShineArea a;
                if (std::string bad = look_image(given["mask"].get<std::string>(), "skin.shine.areas.mask", a.mask); !bad.empty()) return bad;
                for (usize c = 0; c < 4; ++c) a.gloss[c] = given["gloss"][c].get<float>();
                s.shine.areas.push_back(std::move(a));
            }
        }
        s.shine.wet = shine->value("wet", s.shine.wet);
        if (const auto spots = shine->find("wet_spots"); spots != shine->end()) {
            s.shine.wet_spots.clear();
            for (const ai::Json& given : *spots) {
                std::array<float, 4> w{};
                for (usize c = 0; c < 4; ++c) w[c] = given[c].get<float>();
                s.shine.wet_spots.push_back(w);
            }
        }
        if (s.shine.empty()) s.shine = {};
    }
    skin = std::move(s);
    return {};
}

inline ai::Json skin_json(const world::SkinLook& s) {
    ai::Json j = {{"scatter", s.scatter},
                  {"strength", s.strength},
                  {"lobe_roughness", ai::Json::array({s.lobe_roughness[0], s.lobe_roughness[1]})},
                  {"lobe_mix", s.lobe_mix},
                  {"transmission", s.transmission},
                  {"detail_tiling", s.detail_tiling},
                  {"detail_strength", s.detail_strength},
                  {"gloss", s.gloss},
                  {"displacement_depth", s.displacement_depth},
                  {"relief_levels", s.relief_levels}};
    if (!s.displacement.empty()) j["displacement"] = s.displacement;
    if (!s.transmission_map.empty()) j["transmission_map"] = s.transmission_map;
    if (!s.detail_mask.empty()) j["detail_mask"] = s.detail_mask;
    if (!s.spread_mask.empty()) j["spread_mask"] = s.spread_mask;
    if (!s.detail_normal.empty()) j["detail_normal"] = s.detail_normal;
    if (s.detail_green_down) j["detail_green_down"] = true;
    if (!s.shine.empty()) {
        ai::Json shine = {{"cavity", s.shine.cavity}};
        if (!s.shine.mask.empty()) shine["mask"] = s.shine.mask;
        if (!s.shine.cavity_map.empty()) shine["cavity_map"] = s.shine.cavity_map;
        if (!s.shine.areas.empty()) {
            shine["areas"] = ai::Json::array();
            for (const world::SkinShineArea& a : s.shine.areas) {
                shine["areas"].push_back({{"mask", a.mask}, {"gloss", {a.gloss[0], a.gloss[1], a.gloss[2], a.gloss[3]}}});
            }
        }
        if (!s.shine.wet_spots.empty()) {
            shine["wet"] = s.shine.wet;
            shine["wet_spots"] = ai::Json::array();
            for (const std::array<float, 4>& w : s.shine.wet_spots) shine["wet_spots"].push_back(std::vector<float>(w.begin(), w.end()));
        }
        j["shine"] = std::move(shine);
    }
    return j;
}

// A material's eye over MCP (world::EyeLook): the "eye" argument entities
// and scatter items share, and how it reads back.
inline ai::Json eye_schema() {
    const auto number = [](double lo, double hi, const char* description) {
        return ai::Json{{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
    };
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"on", {{"type", "boolean"}, {"description", "false: not an eye any more. Default true."}}},
              {"iris_radius", number(0.02, 0.5, "The iris's radius in uv, about (0.5, 0.5). Default 0.15.")},
              {"pupil_radius", number(0, 0.95, "The drawn pupil's radius, of the iris's. Default 0.3.")},
              {"iris_depth", number(0, 0.45, "How far the iris lies under the cornea, of its radius: it "
                                             "shifts as the eye turns. Default 0.35.")},
              {"limbal", number(0, 0.5, "The dark ring round the iris: its width, of the iris radius. "
                                        "Default 0.15.")},
              {"limbal_darkness", number(0, 1, "How dark that ring is. Default 0.7.")},
              {"limbal_to", number(0, 4, "Instead of that ring: the iris darkens limbal_darkness deep, "
                                         "smoothly from limbal_from out to here (of the iris radius). "
                                         "0, the default: the ring (a Character Creator import: from "
                                         "its Limbus Dark Scale).")},
              {"limbal_from", number(0, 4, "Where that darkening starts, of the iris radius (up to "
                                           "limbal_to). Default 0.")},
              {"white_to", number(0, 4, "A painted iris (painted true) gives way softly to white_color "
                                        "from white_from out to here (of the iris radius), then back to "
                                        "its painted white as far past it: its edge soft, as Character "
                                        "Creator draws it. 0, the default: as painted.")},
              {"white_from", number(0, 4, "Where that starts, of the iris radius (up to white_to). Default 0.")},
              {"white_color", {{"type", "array"},
                               {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                               {"minItems", 3},
                               {"maxItems", 3},
                               {"description", "The white the painted iris gives way to, linear RGB (an "
                                               "import: the painted white by the iris)."}}},
              {"iris_color", {{"type", "array"},
                              {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                              {"minItems", 3},
                              {"maxItems", 3},
                              {"description", "The drawn iris, linear RGB. Default a grey blue."}}},
              {"painted", {{"type", "boolean"},
                           {"description", "The base_color map holds the iris and pupil (an eye texture): "
                                           "none are drawn. Default false."}}},
              {"cornea_roughness", number(0.045, 1, "The wet highlight's roughness. Default 0.06.")},
              {"bulge", number(0, 1, "How far the cornea bulges over the iris. Default 0.3.")},
              {"shade", number(0, 1, "Darkens the white toward its edge, where the lids shade it. "
                                     "Default 0.5.")},
              {"shade_color", {{"type", "array"},
                               {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                               {"minItems", 3},
                               {"maxItems", 3},
                               {"description", "The colour the shade darkens the white toward, linear RGB "
                                               "(Character Creator's Eye Corner Darkness Color). Default "
                                               "black."}}},
              {"white_brightness", number(0, 2, "How bright the white is drawn, of its colour "
                                                "(a Character Creator import: 1.25 x its ScleraBrightness^0.65). Default 1.")},
              {"iris_brightness", number(0, 2, "How bright the iris is drawn, of its colour "
                                               "(a Character Creator import: 1.5 x its Iris Color Brightness). Default 1.")},
              {"shade_to", number(0, 1, "Where the shade is whole: uv from the eye's centre (0.02 "
                                        "and up), fading in from shade_from. 0 (default): from 1.5 "
                                        "iris radii out to the edge.")},
              {"shade_from", number(0, 1, "Where the shade starts fading in, uv from the centre (up to "
                                          "shade_to). Default 0.")},
              {"lid_shade", number(0, 1, "How far the upper lid shades the white under it toward "
                                         "lid_color (Character Creator's eye occlusion Shadow "
                                         "Strength). Default 0: none.")},
              {"lid_color", {{"type", "array"},
                             {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                             {"minItems", 3},
                             {"maxItems", 3},
                             {"description", "The colour the lid's shade darkens the white toward, linear "
                                             "RGB. Default grey 0.5."}}},
              {"lid_from", number(-1, 1, "Where the lid's shade starts, uv from the eye's centre toward "
                                         "the upper lid (negative: below the centre). Default 0.05.")},
              {"lid_to", number(-1, 1, "Where the lid's shade is whole, uv toward the upper lid (from "
                                       "lid_from). Default 0.3.")},
              {"lid_angle", number(-180, 180, "Which way the upper lid lies in the uvs: degrees from +v "
                                              "toward +u. Default 0 (imports work it out from the "
                                              "mesh).")},
              {"tear_line", number(0, 1, "How high tears stand along the lower lid: a thin wet line "
                                         "that catches the light where skin meets the eye there "
                                         "(opposite lid_angle). Default 0: none.")},
              {"tear_width", number(0.002, 0.1, "How wide the tear line is, in uv. Default 0.02.")}}},
            {"description",
             "An eye (characters): a mesh with uvs whose iris is centred at uv (0.5, 0.5). The iris and "
             "pupil show through a clear, wet cornea and shift under it as the eye turns; base_color is "
             "the white. Fields left out keep their value (the defaults when it was not an eye). A "
             "material is skin or an eye: setting one takes the other off. Not on the ground."}};
}

// Nothing here can fail: eye_schema's ranges are the only check, and the
// renderer clamps again (render::to_gpu).
inline void apply_eye(const ai::Json& json, std::optional<world::EyeLook>& eye) {
    if (!json.value("on", true)) {
        eye.reset();
        return;
    }
    world::EyeLook e = eye.value_or(world::EyeLook{});
    e.iris_radius = json.value("iris_radius", e.iris_radius);
    e.pupil_radius = json.value("pupil_radius", e.pupil_radius);
    e.iris_depth = json.value("iris_depth", e.iris_depth);
    e.limbal = json.value("limbal", e.limbal);
    e.limbal_darkness = json.value("limbal_darkness", e.limbal_darkness);
    e.limbal_from = json.value("limbal_from", e.limbal_from);
    e.limbal_to = json.value("limbal_to", e.limbal_to);
    e.white_from = json.value("white_from", e.white_from);
    e.white_to = json.value("white_to", e.white_to);
    if (const auto c = json.find("white_color"); c != json.end()) {
        e.white_color = {(*c)[0].get<float>(), (*c)[1].get<float>(), (*c)[2].get<float>()};
    }
    if (const auto c = json.find("iris_color"); c != json.end()) {
        e.iris_color = {(*c)[0].get<float>(), (*c)[1].get<float>(), (*c)[2].get<float>()};
    }
    e.painted = json.value("painted", e.painted);
    e.cornea_roughness = json.value("cornea_roughness", e.cornea_roughness);
    e.bulge = json.value("bulge", e.bulge);
    e.shade = json.value("shade", e.shade);
    if (const auto c = json.find("shade_color"); c != json.end()) {
        e.shade_color = {(*c)[0].get<float>(), (*c)[1].get<float>(), (*c)[2].get<float>()};
    }
    e.white_brightness = json.value("white_brightness", e.white_brightness);
    e.iris_brightness = json.value("iris_brightness", e.iris_brightness);
    e.shade_to = json.value("shade_to", e.shade_to);
    e.shade_from = json.value("shade_from", e.shade_from);
    e.lid_shade = json.value("lid_shade", e.lid_shade);
    if (const auto c = json.find("lid_color"); c != json.end()) {
        e.lid_color = {(*c)[0].get<float>(), (*c)[1].get<float>(), (*c)[2].get<float>()};
    }
    e.lid_from = json.value("lid_from", e.lid_from);
    e.lid_to = json.value("lid_to", e.lid_to);
    e.lid_angle = json.value("lid_angle", e.lid_angle);
    e.tear_line = json.value("tear_line", e.tear_line);
    e.tear_width = json.value("tear_width", e.tear_width);
    // (Each reach's start never past its end, which scene files refuse.)
    e.shade_from = std::min(e.shade_from, e.shade_to);
    e.lid_from = std::min(e.lid_from, e.lid_to);
    e.limbal_from = std::min(e.limbal_from, e.limbal_to);
    e.white_from = std::min(e.white_from, e.white_to);
    eye = e;
}

inline ai::Json eye_json(const world::EyeLook& e) {
    ai::Json j = {{"iris_radius", e.iris_radius},
                  {"pupil_radius", e.pupil_radius},
                  {"iris_depth", e.iris_depth},
                  {"limbal", e.limbal},
                  {"limbal_darkness", e.limbal_darkness},
                  {"limbal_from", e.limbal_from},
                  {"limbal_to", e.limbal_to},
                  {"white_from", e.white_from},
                  {"white_to", e.white_to},
                  {"white_color", ai::Json::array({e.white_color.x, e.white_color.y, e.white_color.z})},
                  {"iris_color", ai::Json::array({e.iris_color.x, e.iris_color.y, e.iris_color.z})},
                  {"cornea_roughness", e.cornea_roughness},
                  {"bulge", e.bulge},
                  {"shade", e.shade},
                  {"shade_color", ai::Json::array({e.shade_color.x, e.shade_color.y, e.shade_color.z})},
                  {"white_brightness", e.white_brightness},
                  {"iris_brightness", e.iris_brightness},
                  {"shade_from", e.shade_from},
                  {"shade_to", e.shade_to},
                  {"lid_shade", e.lid_shade},
                  {"lid_color", ai::Json::array({e.lid_color.x, e.lid_color.y, e.lid_color.z})},
                  {"lid_from", e.lid_from},
                  {"lid_to", e.lid_to},
                  {"lid_angle", e.lid_angle},
                  {"tear_line", e.tear_line},
                  {"tear_width", e.tear_width}};
    if (e.painted) j["painted"] = true;
    return j;
}

// A material's hair cards over MCP (world::HairCardLook): the
// "hair_cards" argument entities and scatter items share, and how it
// reads back.
inline ai::Json hair_cards_schema() {
    const auto number = [](double lo, double hi, const char* description) {
        return ai::Json{{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
    };
    const auto path = [](const char* description) {
        return ai::Json{{"type", "string"}, {"maxLength", world::k_max_mesh_path_bytes}, {"description", description}};
    };
    const auto color = [](const char* description) {
        return ai::Json{{"type", "array"},
                        {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                        {"minItems", 3},
                        {"maxItems", 3},
                        {"description", description}};
    };
    const ai::Json dye = {
        {"type", "object"},
        {"additionalProperties", false},
        {"properties",
         {{"color", color("The dye, linear RGB. Default white.")},
          {"strength", number(0, 1, "How much of it shows at its peak. Default 0 (none).")},
          {"from", number(0, 1, "The lowest strand ID it dyes. Default 0.1.")},
          {"peak", number(0, 1, "The ID it dyes wholly (from <= peak <= to). Default 0.2.")},
          {"to", number(0, 1, "The highest strand ID it dyes. Default 0.3.")},
          {"root_mask", number(0, 1, "How much of it is kept to the tips by the root map (none at the "
                                     "roots). Default 0.")},
          {"root_mask_invert", number(0, 1, "Turns that toward the roots instead. Default 0.")}}}};
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"on", {{"type", "boolean"}, {"description", "false: not hair cards any more. Default true."}}},
              {"shine", number(0, 4, "The white highlight across the strands. Default 1.")},
              {"second_shine", number(0, 4, "The second highlight, in the hair's colour and twice as wide. "
                                            "Default 0.6.")},
              {"shift", number(-0.5, 0.5, "How far the white highlight sits toward the roots and the second "
                                          "toward the tips. Default 0.1.")},
              {"backlight", number(0, 1, "Light from behind glowing through the hair. Default 0.4.")},
              {"root_darkness", number(0, 1, "How much darker the roots are. Default 0.3.")},
              {"strands", number(1, 1024, "Strands across the whole width of the uvs: each catches the light "
                                          "a little apart. Default 96.")},
              {"variation", number(0, 1, "How much the strands differ, in lightness and in where their "
                                         "highlights sit. Default 0.3.")},
              {"depth_shade", number(0, 1, "How much less of the lights the deep strands take (the "
                                           "occlusion map: white on top). Default 0.5.")},
              {"along_u", {{"type", "boolean"},
                           {"description", "The strands run along the uvs' u, not v. Default false."}}},
              {"flip", {{"type", "boolean"},
                        {"description", "The roots are at 1 of the uvs, not 0. Default false."}}},
              {"flow_map", path("Character Creator's Hair Flow Map: each texel's strand direction (red along "
                                "+u, green up the image, as a normal map's slopes; linear), turning both "
                                "highlights with the strands. \"\" for none (the default: the cards' uvs).")},
              {"flow_green_down", {{"type", "boolean"},
                                   {"description", "The flow map's green points down the image "
                                                   "(Character Creator's TangentMapFlipGreen). Default false."}}},
              {"root_map", path("Character Creator's Hair Root Map: grey, 0 at a strand's root to 1 at its "
                                "tip (linear), in the uvs' place for root_darkness, root_tip and the dyes. "
                                "\"\" for none.")},
              {"id_map", path("Character Creator's Hair ID Map: grey, each strand's own number (linear), in "
                              "place of the hashed strands for variation, the ID shifts and the dyes. \"\" "
                              "for none.")},
              {"shine_mask", path("Where it shines: grey (linear), both highlights times it; Character Creator's "
                                  "Hair Specular Mask Map. \"\" for none: everywhere.")},
              {"id_shift_dark", number(-0.5, 0.5, "With an id_map: how far the highlights of strands of ID "
                                                  "0 move on top of shift. Default 0.")},
              {"id_shift_light", number(-0.5, 0.5, "The same for strands of ID 1 (between: blended). "
                                                   "Default 0.")},
              {"recolor", number(0, 1, "How much of the colour map gives way to a colour made from its "
                                       "lightness (root_tip and the dyes): 0 the map as painted (the "
                                       "default), 1 all of it.")},
              {"root_tip", number(0, 1, "Of that colour, how much is the blend from root_color to "
                                        "tip_color. Default 1.")},
              {"root_color", color("The roots' colour, linear RGB.")},
              {"tip_color", color("The tips' colour, linear RGB.")},
              {"painted", number(0, 1, "How far the colours painted on the mesh's vertices (black whole, white "
                                       "none) take the hair to painted_color: Character Creator darkens hair "
                                       "at the scalp by it. Only a mesh with bones keeps them. Default 0.")},
              {"painted_color", color("The colour they take it to, linear RGB. Default black.")},
              {"dyes", {{"type", "array"},
                        {"maxItems", 2},
                        {"items", dye},
                        {"description", "Up to two dyes over the recoloured strands, by the id_map (none "
                                        "without one). Given, the list replaces both (one: the second "
                                        "is none)."}}}}},
            {"description",
             "Hair on cards (characters): strips of mesh with the hair painted on them, lit as hair (two "
             "highlights across the strands, soft wrapped light, light glowing through from behind), not as "
             "flat sheets. Far cheaper than strands and the same at every distance: for open worlds and "
             "crowds. Give the material a base_color map with alpha, alpha_cutoff (0.3 to 0.5) and two_sided; "
             "each card's strands run along the uvs' v from the roots at 0 to the tips at 1. Flat cards want "
             "bent normals or a normal map. Roughness is the highlights' width (0.3 "
             "to 0.5 usual), metallic is not used. Fields left out keep their value (the defaults when it "
             "was not hair cards). A material is skin, an eye or hair cards: setting one takes the others "
             "off. Not on the ground."}};
}

// Returns what is wrong (a map file that does not exist, a dye whose peak is out of its
// range), or "".
inline std::string apply_hair_cards(const ai::Json& json, std::optional<world::HairCardLook>& cards) {
    if (!json.value("on", true)) {
        cards.reset();
        return {};
    }
    world::HairCardLook h = cards.value_or(world::HairCardLook{});
    h.shine = json.value("shine", h.shine);
    h.second_shine = json.value("second_shine", h.second_shine);
    h.shift = json.value("shift", h.shift);
    h.backlight = json.value("backlight", h.backlight);
    h.root_darkness = json.value("root_darkness", h.root_darkness);
    h.strands = json.value("strands", h.strands);
    h.variation = json.value("variation", h.variation);
    h.depth_shade = json.value("depth_shade", h.depth_shade);
    h.along_u = json.value("along_u", h.along_u);
    h.flip = json.value("flip", h.flip);
    const struct {
        const char* key;
        std::string* to;
    } images[] = {{"flow_map", &h.flow_map}, {"root_map", &h.root_map}, {"id_map", &h.id_map}, {"shine_mask", &h.shine_mask}};
    for (const auto& image : images) {
        if (const auto given = json.find(image.key); given != json.end()) {
            const std::string what = std::string("hair_cards.") + image.key;
            if (std::string bad = look_image(given->get<std::string>(), what.c_str(), *image.to); !bad.empty()) return bad;
        }
    }
    h.flow_green_down = json.value("flow_green_down", h.flow_green_down);
    h.id_shift_dark = json.value("id_shift_dark", h.id_shift_dark);
    h.id_shift_light = json.value("id_shift_light", h.id_shift_light);
    h.recolor = json.value("recolor", h.recolor);
    h.root_tip = json.value("root_tip", h.root_tip);
    const auto vec3 = [](const ai::Json& c) { return Vec3{c[0].get<float>(), c[1].get<float>(), c[2].get<float>()}; };
    if (const auto c = json.find("root_color"); c != json.end()) h.root_color = vec3(*c);
    if (const auto c = json.find("tip_color"); c != json.end()) h.tip_color = vec3(*c);
    h.painted = json.value("painted", h.painted);
    if (const auto c = json.find("painted_color"); c != json.end()) h.painted_color = vec3(*c);
    if (const auto dyes = json.find("dyes"); dyes != json.end()) {
        for (usize i = 0; i < 2; ++i) {
            world::HairDye dye;
            if (i < dyes->size()) {
                const ai::Json& d = (*dyes)[i];
                if (const auto c = d.find("color"); c != d.end()) dye.color = vec3(*c);
                dye.strength = d.value("strength", dye.strength);
                dye.from = d.value("from", dye.from);
                dye.peak = d.value("peak", dye.peak);
                dye.to = d.value("to", dye.to);
                dye.root_mask = d.value("root_mask", dye.root_mask);
                dye.root_mask_invert = d.value("root_mask_invert", dye.root_mask_invert);
                if (!(dye.from <= dye.peak && dye.peak <= dye.to)) {
                    return "hair_cards.dyes[" + std::to_string(i) + "]: peak must lie from `from` to `to`";
                }
            }
            h.dyes[i] = dye;
        }
    }
    cards = h;
    return {};
}

inline ai::Json hair_cards_json(const world::HairCardLook& h) {
    ai::Json j = {{"shine", h.shine},
                  {"second_shine", h.second_shine},
                  {"shift", h.shift},
                  {"backlight", h.backlight},
                  {"root_darkness", h.root_darkness},
                  {"strands", h.strands},
                  {"variation", h.variation},
                  {"depth_shade", h.depth_shade}};
    if (h.along_u) j["along_u"] = true;
    if (h.flip) j["flip"] = true;
    // (Character Creator's maps and colours: only when set, as in scene files.)
    const world::HairCardLook d;
    const auto vec3 = [](const Vec3& v) { return ai::Json::array({v.x, v.y, v.z}); };
    if (!h.flow_map.empty()) j["flow_map"] = h.flow_map;
    if (h.flow_green_down) j["flow_green_down"] = true;
    if (!h.root_map.empty()) j["root_map"] = h.root_map;
    if (!h.id_map.empty()) j["id_map"] = h.id_map;
    if (!h.shine_mask.empty()) j["shine_mask"] = h.shine_mask;
    if (h.id_shift_dark != d.id_shift_dark) j["id_shift_dark"] = h.id_shift_dark;
    if (h.id_shift_light != d.id_shift_light) j["id_shift_light"] = h.id_shift_light;
    if (h.recolor != d.recolor) j["recolor"] = h.recolor;
    if (h.root_tip != d.root_tip) j["root_tip"] = h.root_tip;
    if (h.root_color != d.root_color) j["root_color"] = vec3(h.root_color);
    if (h.tip_color != d.tip_color) j["tip_color"] = vec3(h.tip_color);
    if (h.painted != d.painted) j["painted"] = h.painted;
    if (h.painted_color != d.painted_color) j["painted_color"] = vec3(h.painted_color);
    if (h.dyes[0] != d.dyes[0] || h.dyes[1] != d.dyes[1]) {
        ai::Json dyes = ai::Json::array();
        for (const world::HairDye& dye : h.dyes) {
            dyes.push_back({{"color", vec3(dye.color)},
                            {"strength", dye.strength},
                            {"from", dye.from},
                            {"peak", dye.peak},
                            {"to", dye.to},
                            {"root_mask", dye.root_mask},
                            {"root_mask_invert", dye.root_mask_invert}});
        }
        j["dyes"] = std::move(dyes);
    }
    return j;
}

// Skin, eye and hair card arguments onto a material: a material is one
// of them, the one given last here (hair cards, then the eye, given
// several) taking the others off. Returns what is wrong, or "".
inline std::string apply_skin_and_eye(const ai::Json& args, world::Material& material) {
    if (args.contains("skin")) {
        if (std::string bad = apply_skin(args["skin"], material.skin); !bad.empty()) return bad;
        if (material.skin) {
            material.eye.reset();
            material.hair_cards.reset();
        }
    }
    if (args.contains("eye")) {
        apply_eye(args["eye"], material.eye);
        if (material.eye) {
            material.skin.reset();
            material.hair_cards.reset();
        }
    }
    if (args.contains("hair_cards")) {
        if (std::string bad = apply_hair_cards(args["hair_cards"], material.hair_cards); !bad.empty()) return bad;
        if (material.hair_cards) {
            material.skin.reset();
            material.eye.reset();
        }
    }
    return {};
}

// A mesh's file's own look (its material's values and maps, what it is made of when its names
// say) onto `material`, keeping what files do not say (wind), then what
// `args` give over it (base colour, roughness, metallic, emissive, maps:
// already applied to `material`, kept). The default look if the file has
// none (so a look taken from another file does not stay). `whole`: for
// what is scattered (Mesh::whole_material).
inline void take_file_look(const MeshLibrary::Mesh& mesh, world::Material& material, const ai::Json& args,
                           bool whole = false) {
    const world::Material given = material;
    const world::Material file = (whole ? mesh.whole_material : mesh.material).value_or(world::Material{});
    material.base_color = args.contains("base_color") ? given.base_color : file.base_color;
    material.roughness = args.contains("roughness") ? given.roughness : file.roughness;
    material.metallic = args.contains("metallic") ? given.metallic : file.metallic;
    material.emissive = args.contains("emissive") ? given.emissive : file.emissive;
    material.through_color = args.contains("through_color") ? given.through_color : file.through_color;
    // What it is made of, as the file's look says it (guessed from its names: world::guess_surface),
    // where nothing has said yet.
    if (!args.contains("surface") && material.surface == world::Surface::standard) material.surface = file.surface;
    // (Glass is the file's too: a file whose own look is glass makes it glass, another takes it off.)
    if (!args.contains("glass")) material.glass = file.glass;
    // (Skin and an eye too, where the file says so: a Character Creator character's own look is its
    // biggest part's, its body's skin. A file that says neither leaves the entity's as it is.)
    if (!whole && !args.contains("skin") && !args.contains("eye")) {
        if (file.skin) {
            material.skin = file.skin;
            material.eye.reset();
        } else if (file.eye) {
            material.eye = file.eye;
            material.skin.reset();
        }
    }
    // A tree made from rules says the rest of a leaf's look too (a file cannot): two-sided, the
    // sun through it, lit as a crown, fluttering. Without these its leaves are drawn from above
    // only, dark from below, and the voxel world does not take them for leaves.
    // An assembly's leaf parts say it the same way (read_assembly, by their material's name): taken
    // only for rule-made trees, a Fab maple's leaves were drawn from their upper sides alone, so its
    // crown showed a third of the leaves Unreal draws, fewer still from below (the owner's machine,
    // 2026-12-23).
    const bool leaf = file.two_sided && (file.canopy > 0.0f || file.translucency > 0.0f);
    if (mesh.path.starts_with(MeshLibrary::k_tree_prefix) || leaf) {
        if (!args.contains("two_sided")) material.two_sided = file.two_sided;
        if (!args.contains("translucency")) material.translucency = file.translucency;
        if (!args.contains("canopy")) material.canopy = file.canopy;
        // (Only a rule-made tree says how it flutters.)
        if (!args.contains("flutter") && mesh.path.starts_with(MeshLibrary::k_tree_prefix)) material.flutter = file.flutter;
    }
    // A cut-out (grass on cards, a fence) is cut out as its file says.
    if (file.alpha_cutoff > 0.0f) {
        if (!args.contains("alpha_cutoff")) material.alpha_cutoff = file.alpha_cutoff;
        if (!args.contains("two_sided")) material.two_sided = file.two_sided;
    }
    material.maps = file.maps;
    if (const auto maps = args.find("maps"); maps != args.end()) {
        apply_maps(*maps, material.maps); // (checked when first applied)
    }
}

// Before another file's look comes: the surface `material` had only from the file it leaves
// (`had`; null: none, or not known) goes with it, or a rock put in a fern's place would be cut
// out and lit as its leaves. What was set by hand (not as the file says) stays.
inline void leave_file_surface(const MeshLibrary::Mesh* had, world::Material& material, const ai::Json& args) {
    if (had == nullptr || !had->material) return;
    const world::Material& file = *had->material;
    const world::Material none{};
    if (!args.contains("alpha_cutoff") && material.alpha_cutoff == file.alpha_cutoff) material.alpha_cutoff = none.alpha_cutoff;
    if (!args.contains("two_sided") && material.two_sided == file.two_sided) material.two_sided = none.two_sided;
    if (!args.contains("translucency") && material.translucency == file.translucency) material.translucency = none.translucency;
    if (!args.contains("canopy") && material.canopy == file.canopy) material.canopy = none.canopy;
    if (!args.contains("surface") && file.canopy > 0.0f && file.surface == world::Surface::foliage && material.surface == file.surface) {
        material.surface = none.surface;
    }
}

inline ai::Json maps_json(const world::MaterialMaps& maps) {
    ai::Json j = ai::Json::object();
    if (!maps.base_color.empty()) j["base_color"] = maps.base_color;
    if (!maps.normal.empty()) j["normal"] = maps.normal;
    if (!maps.roughness_metal.empty()) j["roughness_metal"] = maps.roughness_metal;
    if (!maps.occlusion.empty()) j["occlusion"] = maps.occlusion;
    if (!maps.roughness.empty()) j["roughness"] = maps.roughness;
    if (!maps.metallic.empty()) j["metallic"] = maps.metallic;
    if (!maps.opacity.empty()) j["opacity"] = maps.opacity;
    if (!maps.emissive.empty()) j["emissive"] = maps.emissive;
    if (!maps.through.empty()) j["through"] = maps.through;
    if (maps.normal_green_down) j["normal_green_down"] = true;
    if (const world::ColourShade& s = maps.shade; s.kept()) {
        ai::Json shade = ai::Json::object();
        if (!s.gradient.empty()) shade["gradient"] = s.gradient;
        shade["gradient_channel"] = s.gradient_channel;
        shade["front"] = s.front;
        shade["back"] = s.back;
        if (!s.kinds.empty()) shade["kinds"] = s.kinds;
        shade["brightness"] = s.brightness[0];
        shade["saturation"] = s.saturation[0];
        shade["second_brightness"] = s.brightness[1];
        shade["second_saturation"] = s.saturation[1];
        if (!s.hollows.empty()) shade["hollows"] = s.hollows;
        shade["hollow_green"] = s.hollow_power[0];
        shade["hollow_blue"] = s.hollow_power[1];
        shade["hollow_alpha"] = s.hollow_power[2];
        if (!s.overlay.empty()) shade["overlay"] = s.overlay;
        shade["overlay_strength"] = s.overlay_strength;
        shade["overlay_multiplies"] = s.overlay_multiplies;
        j["shade"] = std::move(shade);
    }
    if (!maps.normal_second.empty()) j["normal_second"] = maps.normal_second;
    if (!maps.normal_second.empty() || maps.normal_second_strength != 1.0f) j["normal_second_strength"] = maps.normal_second_strength;
    return j;
}

// A material's grime over MCP (world::Grime): the "grime" argument entities and scatter items
// share. Each value is automatic (its surface's, world::grime_of) until given; null makes it
// automatic again.
inline ai::Json grime_schema() {
    const auto glass_wear = [](const char* about) {
        return ai::Json{{"type", {"number", "null"}}, {"minimum", 0}, {"maximum", 1}, {"description", about}};
    };
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"copy_tone",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "How much copies of it differ in brightness: each placed copy (entity, kit "
                                "piece, scattered item) keeps a tone of its own, its colour times 1 - v/2 to "
                                "1 + v/2, so repeated walls, curbs, crates and rocks do not look cloned. "
                                "Automatic by surface (metal 0.08, stone 0.1, wood 0.14; what is laid edge "
                                "to edge little: brick and concrete 0.03, plaster and drywall 0.02; dirt "
                                "0.22, foliage 0.16, standard 0.1, flesh 0; skin, eyes, hair cards and glass "
                                "none); 0 turns it off; null: automatic again. On a mesh in parts, every part "
                                "takes the entity's."}}},
              {"noise",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "Large soft blotches of dirt and wear laid in the world, so a row of walls or "
                                "a pavement runs on across its pieces with no seam or repeat: darker and a "
                                "little rougher where dirtier, colour times 1 - 0.6v to 1 + 0.6v at the "
                                "extremes. Things that can move (not a fixed body, or swinging) carry theirs "
                                "with them; characters, cloth, ropes and very smooth things (roughness under 0.1) "
                                "take none. Automatic by surface (stone and dirt 0.3, concrete and brick 0.25, metal, "
                                "plaster and standard 0.2, drywall 0.08, wood 0.15, foliage 0.1, flesh 0); 0 turns it off; null: automatic again."}}},
              {"noise_size",
               {{"type", {"number", "null"}},
                {"minimum", world::k_grime_noise_size_min},
                {"maximum", world::k_grime_noise_size_max},
                {"description", "Metres across the largest blotches (a finer layer half as large over them). "
                                "Automatic by surface (concrete, dirt, stone and plaster 4, brick, drywall and "
                                "standard 3, metal and "
                                "foliage 2, wood 1.5); null: automatic again."}}},
              {"ground",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "Dirt splashed up from the terrain: the foot of what stands on it is browner, darker "
                                "and rougher, fading out ground_height metres up with a ragged edge. On sides, "
                                "not tops or undersides; not on what can move, characters, cloth, ropes, roads or very "
                                "smooth things, nor under a roof. "
                                "Automatic by surface (brick, concrete and stone 0.5, wood and plaster 0.4, standard 0.3, "
                                "metal 0.25, dirt, foliage, drywall and flesh 0); 0 turns it off; null: automatic again."}}},
              {"ground_height",
               {{"type", {"number", "null"}},
                {"minimum", world::k_grime_ground_height_min},
                {"maximum", world::k_grime_ground_height_max},
                {"description", "How far up that dirt reaches, metres. Automatic by surface (brick, concrete, "
                                "stone and plaster 0.8, wood and standard 0.6, metal 0.4); null: automatic again."}}},
              {"seam",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", world::k_grime_seam_max},
                {"description", "How far up it the ground reaches, metres, as dirt does at a real wall's foot, not as a band (under snow: "
                                "a drift banked against it, up to three times as high in deep snow): "
                                "the terrain's own look as soil against it (a crust a few centimetres high at most), specks "
                                "of earth splashed higher and a film under them, gone by this height (the height the specks "
                                "end at, not the soil's), so nothing meets the ground in a hard line; a rock's shoulders too, "
                                "not flat tops, nor what stands on a road, nor under a roof. "
                                "Automatic by surface (dirt 0.25, brick, concrete, "
                                "stone and plaster 0.22, wood and standard 0.18, metal 0.12, foliage, drywall and flesh 0); 0 turns it off; null: automatic again."}}},
              {"streaks",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "Rain streaks: dark runs that rainwater leaves down outside walls, strongest under their tops. "
                                "None indoors or under a roof, nor on what can move. Automatic by surface (concrete and plaster 0.5, "
                                "brick and stone 0.35, metal 0.3, wood 0.2, the rest, standard too, 0); 0 turns it off; null: automatic again."}}},
              {"algae",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "Algae: green patches at the damp foot of outside walls, up to 0.7 m, more on sides turned north (-z). "
                                "Where streaks show. Automatic by surface (stone 0.5, brick and concrete 0.35, plaster and wood 0.3, "
                                "the rest 0); 0 turns it off; null: automatic again."}}},
              {"abandoned",
               {{"type", {"number", "null"}},
                {"minimum", 0},
                {"maximum", 1},
                {"description", "How long it has stood empty: grime comes indoors. Dust on floors and ledges under a roof, earth where "
                                "the outdoors is a step away, stains down the inside walls, dirt and algae at their foot, dirtier glass; "
                                "more of all of it outside too. 0 by itself (null). On a kit entity: for all its pieces but those with a "
                                "value of their own. For a whole building at once: set_building_abandoned."}}},
              {"smudges", glass_wear("Glass only: greasy wipes and smears that haze its reflections and a little of "
                                     "what shows through. Automatic 0.3; 0 turns it off; null: automatic again.")},
              {"prints", glass_wear("Glass only: fingerprints, ridged up close, a faint oval haze further off; many "
                                    "more on what is held (under a metre across: cups, bottles) than on windows. "
                                    "Automatic 0.25; 0 turns it off; null: automatic again.")},
              {"dust", glass_wear("Glass only: a pale dry film, heaviest on faces turned up, dimming what shows "
                                  "through. Automatic 0.15; 0 turns it off; null: automatic again.")},
              {"spots", glass_wear("Glass only: dried water drops, chalky rings a few millimetres across. Automatic "
                                   "0.15; 0 turns it off; null: automatic again.")}}},
            {"description", "Grime laid over the material where it is drawn, automatic by its surface "
                            "until a value is given. Under decals; not on the ground (its layers have "
                            "their own drift), skin, eyes or hair cards. Glass takes its own wear alone "
                            "(smudges, prints, dust, spots), the rest none."}};
}

// Applies `json` (grime_schema) to `grime`.
inline void apply_grime(const ai::Json& json, world::Grime& grime) {
    const auto apply = [&json](const char* key, std::optional<float>& value) {
        if (json.contains(key)) {
            const ai::Json& v = json[key];
            value = v.is_null() ? std::optional<float>{} : std::optional<float>{v.get<float>()};
        }
    };
    apply("copy_tone", grime.copy_tone);
    apply("noise", grime.noise);
    apply("noise_size", grime.noise_size);
    apply("ground", grime.ground);
    apply("seam", grime.seam);
    apply("streaks", grime.streaks);
    apply("algae", grime.algae);
    apply("abandoned", grime.abandoned);
    apply("ground_height", grime.ground_height);
    apply("smudges", grime.smudges);
    apply("prints", grime.prints);
    apply("dust", grime.dust);
    apply("spots", grime.spots);
}

// How it reads back (grime_schema's shape, so it can be given back as it is): the values given, null
// for those left automatic.
inline ai::Json grime_json(const world::Grime& grime) {
    const auto value = [](const std::optional<float>& v) { return v ? ai::Json(*v) : ai::Json(nullptr); };
    return {{"copy_tone", value(grime.copy_tone)}, {"noise", value(grime.noise)}, {"noise_size", value(grime.noise_size)},
            {"ground", value(grime.ground)}, {"ground_height", value(grime.ground_height)}, {"seam", value(grime.seam)},
            {"streaks", value(grime.streaks)}, {"algae", value(grime.algae)}, {"abandoned", value(grime.abandoned)},
            {"smudges", value(grime.smudges)}, {"prints", value(grime.prints)}, {"dust", value(grime.dust)},
            {"spots", value(grime.spots)}};
}

// What is drawn, automatic values and all (get_entity's `grime_drawn`).
inline ai::Json grime_drawn_json(const world::Material& m) {
    const world::GrimeValues drawn = world::grime_of(m);
    return {{"copy_tone", drawn.copy_tone}, {"noise", drawn.noise}, {"noise_size", drawn.noise_size},
            {"ground", drawn.ground}, {"ground_height", drawn.ground_height}, {"seam", drawn.seam},
            {"streaks", drawn.streaks}, {"algae", drawn.algae}, {"abandoned", drawn.abandoned},
            {"smudges", drawn.smudges}, {"prints", drawn.prints}, {"dust", drawn.dust}, {"spots", drawn.spots}};
}

} // namespace giant::editor
