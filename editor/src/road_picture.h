// A road's images as pictures of a road (world/road_image.h) and the colour texture they are told by.
#pragma once

#include "giant/texture/texture.h"
#include "giant/world/ground_recipe.h"

namespace giant::editor {

// How a road wears its images (its step's road_image and the rest).
struct RoadImageLook {
    world::RoadImageKind kind = world::RoadImageKind::automatic;
    world::RoadImageWay way = world::RoadImageWay::automatic;
    bool flipped = false;
    float length = 0.0f;
    bool clear_crossings = true;
    float width = 0.0f; // the road's (its mean, metres; 0: no images), what a picture's own length is found from
    bool operator==(const RoadImageLook&) const = default;
};
// (Without its width.)
RoadImageLook road_image_look(const world::RecipeStep& step);

// How a road's picture lies, by its colour texture's slices, and its bare surface's own colour
// (linear; of all of the road in it where none of it is bare), what is broken off it or laid on it
// matches. A tile: `fit.strip` false, and the whole image's average.
struct RoadPicture {
    world::RoadImageFit fit{};
    Vec3 color{1.0f, 1.0f, 1.0f};
};
// `normal`: its normal map's (texture::summarize_normal; null: none, or not here yet).
RoadPicture road_picture(const texture::ColorSummary& color, const texture::ColorSummary* normal, const RoadImageLook& look);

} // namespace giant::editor
