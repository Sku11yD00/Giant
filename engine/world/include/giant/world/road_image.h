// How a road wears an image (RecipeStep::road_image): as a tile repeated over it, or a picture of
// the road itself, its verges and painted lines in it, as most road packs ship theirs. Such a
// picture is a whole road wide, or half a road that its other side mirrors, and runs along the
// road either way of the image. Found from the picture where nobody says (fit_road_image).
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <optional>
#include <string_view>

namespace giant::world {

// What a road's image is. automatic: a picture of a road where its alpha (its opacity) fades out
// along one side of it or two opposite ones, all the way along; anything else is a tile.
enum class RoadImageKind : u8 { automatic, tile, whole, half };
// Which way the road runs in its picture. automatic: across the way it changes most.
enum class RoadImageWay : u8 { automatic, up, right };
const char* road_image_kind_name(RoadImageKind kind);
std::optional<RoadImageKind> road_image_kind_of(std::string_view name);
const char* road_image_way_name(RoadImageWay way);
std::optional<RoadImageWay> road_image_way_of(std::string_view name);

constexpr float k_max_road_image_length = 1000.0f; // metres

// An image's mean colour (as stored: sRGB) and alpha along its width and down its height, in even
// slices: what texture::ColorSummary measures.
constexpr usize k_image_slices = 64;
struct ImageSlice {
    Vec3 color{1.0f, 1.0f, 1.0f};
    float alpha = 1.0f;
    float lean = 0.0f; // its normal map's mean slope across the slice (the sine; 0: upright, or no normal map)
};
using ImageProfile = std::array<ImageSlice, k_image_slices>;

// How a road takes its picture.
struct RoadImageFit {
    bool strip = false;  // a picture of a road (false: a tile, and the rest says nothing)
    bool half = false;   // of half of one: `from` its middle, `to` its edge, the other side mirrored
    bool turned = false; // the road runs along the image's width (else its height)
    // Where the road lies across the image (0 to 1): its left edge and right, or half's above
    // (then, or flipped, `to` may be the lower).
    float from = 0.0f, to = 1.0f;
    // The part of that which is bare road, with no painted line or verge and as even as can be, for
    // where two roads cross; from under to. Both 0: none found.
    float plain_from = 0.0f, plain_to = 0.0f;
    bool operator==(const RoadImageFit&) const = default;
};
// `flipped`: the other way round across the road from what is found (a half's middle at its other
// side, a whole road's left on its right).
// `across` the slices along the image's width, `down` those down its height.
RoadImageFit fit_road_image(RoadImageKind kind, RoadImageWay way, bool flipped, const ImageProfile& across, const ImageProfile& down);
// Metres of road one length of the picture covers so it is not stretched: `width` the road's,
// `aspect` the image's width over its height.
float road_image_length(const RoadImageFit& fit, float width, float aspect);

} // namespace giant::world
