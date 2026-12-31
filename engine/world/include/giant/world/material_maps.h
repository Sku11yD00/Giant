// A material's image files (world::Material::maps, TerrainLayer::maps).
#pragma once

#include "giant/core/types.h"

#include <string>

namespace giant::world {

// Longest path a scene stores for a file (a mesh, a map).
constexpr usize k_max_mesh_path_bytes = 1024;

// Image files a material draws over its mesh's uvs (paths as Entity::mesh,
// k_max_mesh_path_bytes each; empty for none), cooked into textures by the
// editor (giant/texture) and combined as glTF combines its maps:
// base_color (sRGB) multiplies Material::base_color; normal is a tangent-
// space normal map, green up unless normal_green_down (DirectX-authored);
// roughness_metal is a glTF metallic-roughness image (roughness in G,
// metallic in B) multiplying roughness and metallic, filtered with the
// normal map's detail; occlusion is a glTF occlusion image (R), dimming
// ambient and reflected light. `roughness` and `metallic` are grey images
// of one each (as FBX exporters and Character Creator write them),
// multiplying as roughness_metal's two channels do and cooked into one
// texture with them: read only where there is no roughness_metal.
// `opacity` is a grey image (white: there) that becomes the colour map's
// alpha (times its own), for cut-outs whose file keeps it apart: read only
// with a base_color map. The ground's layers have none of the three.
// `emissive` (sRGB) is where it glows: Material::emissive times its colour
// (none: emissive all over). `through` (sRGB) is the colour of the light
// through a thin surface, times Material::through_color: read only where
// that is given. The ground's layers have neither. Drawn on built-in
// shapes and on meshes whose file has uvs; others draw the plain values.
// `shade` (ColourShade) is worked into the base_color texture as it is cooked.
// Shading worked into the colour texture where it is cooked (so drawing it costs nothing more):
// what Character Creator's teeth, tongue and head shaders do to the colour map, and of use to
// any mouth. All over the colour map's uvs; read only with a base_color map.
struct ColourShade {
    // Front to back (an image, one channel of it: 0 red, 1 green, 2 blue; white the front): the
    // colour times `front` there and `back` at the black end (0 to 4). "" for none: `front` all over.
    std::string gradient;
    u32 gradient_channel = 0;
    float front = 1.0f;
    float back = 1.0f;
    // Two kinds of surface by an image's green (white: the first, as teeth; black: the second,
    // as gums), each with its own brightness (0 to 4) and saturation (0 to 4, 1 as painted).
    // "" for none: the first's all over.
    std::string kinds;
    float brightness[2] = {1.0f, 1.0f};
    float saturation[2] = {1.0f, 1.0f};
    // Hollows (an image: its green, blue and alpha a hollow each, as a head's mouth, nostrils and
    // lips' gap; white outside them): the colour times each raised to its power (0 to 8; 0: none).
    std::string hollows;
    float hollow_power[3] = {0.0f, 0.0f, 0.0f};
    // A second colour layer (an image, sRGB) laid over the colour as an overlay (dark darkens,
    // light lightens, mid grey leaves it; on the colours as painted), by `overlay_strength` (0 to 1): a head's "BaseColor
    // Blend2". Before the rest. "" or 0 for none.
    // `overlay_multiplies`: the layer multiplies the colour instead (white leaves it, dark
    // darkens): Character Creator's "Blend" map of the Multiply mode, as on hair, where it
    // darkens the strands lying deep.
    std::string overlay;
    float overlay_strength = 0.0f;
    bool overlay_multiplies = false;
    bool empty() const {
        return (overlay.empty() || overlay_strength == 0.0f) && (gradient.empty() || (front == 1.0f && back == 1.0f)) && front == 1.0f && brightness[0] == 1.0f && saturation[0] == 1.0f &&
               (kinds.empty() || (brightness[1] == 1.0f && saturation[1] == 1.0f)) &&
               (hollows.empty() || (hollow_power[0] == 0.0f && hollow_power[1] == 0.0f && hollow_power[2] == 0.0f));
    }
    // Worth keeping: it changes the colour, or names the images it would with other numbers.
    bool kept() const { return !empty() || !gradient.empty() || !kinds.empty() || !hollows.empty() || !overlay.empty(); }
    // As it is worked in: nothing at all when empty(), and what says nothing (a back with no
    // gradient, a second kind with no image of them, an overlay of no strength) at its default, so
    // that two shades drawn alike are equal.
    ColourShade drawn() const {
        if (empty()) return {};
        ColourShade s = *this;
        if (s.gradient.empty() || s.front == s.back) s.gradient.clear(), s.gradient_channel = 0, s.back = 1.0f;
        if (s.kinds.empty()) s.brightness[1] = s.saturation[1] = 1.0f;
        if (s.hollows.empty() || (s.hollow_power[0] == 0.0f && s.hollow_power[1] == 0.0f && s.hollow_power[2] == 0.0f)) {
            s.hollows.clear();
            s.hollow_power[0] = s.hollow_power[1] = s.hollow_power[2] = 0.0f;
        }
        if (s.overlay.empty() || s.overlay_strength == 0.0f) s.overlay.clear(), s.overlay_strength = 0.0f, s.overlay_multiplies = false;
        return s;
    }
    bool operator==(const ColourShade&) const = default;
};

struct MaterialMaps {
    std::string base_color;
    std::string normal;
    std::string roughness_metal;
    std::string occlusion;
    std::string roughness;
    std::string metallic;
    std::string opacity;
    std::string emissive;
    std::string through;
    bool normal_green_down = false;
    ColourShade shade; // (worked into base_color's texture; nothing without that map)
    // A second normal map over `normal`'s (the same uvs and green as it): its slopes times
    // `normal_second_strength` (0 to 2) added to the first's, worked into the normal texture as
    // it is cooked (a head's "NormalMap Blend"). Nothing without `normal`.
    std::string normal_second;
    float normal_second_strength = 1.0f;
    bool empty() const {
        return base_color.empty() && normal.empty() && roughness_metal.empty() && occlusion.empty() && roughness.empty() &&
               metallic.empty() && opacity.empty() && emissive.empty() && through.empty();
    }
    bool operator==(const MaterialMaps&) const = default;
};

} // namespace giant::world
