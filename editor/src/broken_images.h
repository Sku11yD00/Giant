// What broken things show inside: images the editor makes itself, no file behind them, for the cut faces of
// a mesh cut to break. Each lies a metre a repeat (geometry::cut_mesh's uvs) and repeats without a seam.
//   concrete: gravel of many sizes and colours set in sand and cement, some of it torn out
//   brick:    baked clay, grainy, pitted and streaked, pale mortar sticking to it here and there
//   stone:    a split face: facets and ledges, veins, crystals
//   plaster:  a soft, crumbly white
//   wood:     torn along the grain: long fibres standing up at different heights
// The colour is a tint of the material's own (broken_look). A kit that breaks has its images asked for as it is
// first drawn, whole (scene_render.cpp), so they are there when it breaks; one not cooked yet shows a paler plain colour.
#pragma once

#include "giant/geometry/fracture.h"
#include "giant/geometry/gltf.h"
#include "giant/texture/texture.h"
#include "giant/world/scene.h"

#include <optional>
#include <string>
#include <string_view>

namespace giant::editor {

// The image named "@image/broken_<what>[_normal]" (wood: "..._across" lies the grain along u): false for any other.
bool broken_image(std::string_view path, texture::Image& out);
bool broken_image_there(std::string_view path); // whether that is one's name (nothing made)

// The look of the inside of a thing whose outside is `m`, of `surface` (standard: not known, told by `style`, how it was cut).
// False, and nothing changed: what is the same all through (glass, metal, a plant, flesh). `grain_up`: the thing is longest up.
bool broken_look(geometry::ImportedMaterial& m, world::Surface surface, std::optional<geometry::BreakStyle> style, bool grain_up);

} // namespace giant::editor
