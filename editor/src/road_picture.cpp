#include "road_picture.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

RoadImageLook road_image_look(const world::RecipeStep& step) {
    return {step.road_image, step.road_image_way, step.road_image_flipped, step.road_image_length, step.road_clear_crossings, 0.0f};
}

RoadPicture road_picture(const texture::ColorSummary& color, const texture::ColorSummary* normal, const RoadImageLook& look) {
    RoadPicture out;
    out.color = color.average[0];
    if (look.kind == world::RoadImageKind::tile) return out;
    const auto slices = [](const std::array<Vec4, texture::ColorSummary::k_slices>& from) {
        static_assert(texture::ColorSummary::k_slices == world::k_image_slices);
        world::ImageProfile to;
        for (usize k = 0; k < to.size(); ++k) to[k] = {{from[k].x, from[k].y, from[k].z}, from[k].w};
        return to;
    };
    world::ImageProfile across = slices(color.across), down = slices(color.down);
    if (normal != nullptr && normal->across[0].x < 1.0f) { // (white: not a normal map's)
        for (usize k = 0; k < across.size(); ++k) {
            across[k].lean = normal->across[k].x * 2.0f - 1.0f;
            down[k].lean = normal->down[k].y * 2.0f - 1.0f;
        }
    }
    out.fit = world::fit_road_image(look.kind, look.way, look.flipped, across, down);
    if (!out.fit.strip) return out;
    const bool bare = out.fit.plain_to > out.fit.plain_from;
    const float from = bare ? out.fit.plain_from : std::min(out.fit.from, out.fit.to);
    const float to = bare ? out.fit.plain_to : std::max(out.fit.from, out.fit.to);
    const auto& light = out.fit.turned ? color.down_light : color.across_light;
    Vec3 sum{};
    float n = 0.0f;
    for (usize k = 0; k < light.size(); ++k) {
        const float middle = (static_cast<float>(k) + 0.5f) / static_cast<float>(light.size());
        if (middle < from || middle > to) continue;
        sum = sum + light[k];
        n += 1.0f;
    }
    if (n > 0.0f) out.color = sum * (1.0f / n);
    return out;
}

} // namespace giant::editor
