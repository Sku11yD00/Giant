#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <algorithm>
#include <array>
#include <cmath>

// A box of the screen round spheres in the view, to keep a draw to where they can be.
namespace giant::render {

struct ScreenBox {
    // -1 to 1 across and up the screen; empty while from is past to.
    float x0 = 1.0f, y0 = 1.0f, x1 = -1.0f, y1 = -1.0f;

    static ScreenBox all() { return {-1.0f, -1.0f, 1.0f, 1.0f}; }
    bool empty() const { return !(x0 < x1 && y0 < y1); }
    bool whole() const { return x0 <= -1.0f && y0 <= -1.0f && x1 >= 1.0f && y1 >= 1.0f; }

    // A sphere by its centre from the eye (view space: x right, y up, -z ahead) and the projection's
    // two scales: the box round the cube that holds it, all of the screen where that comes nearer than `near_plane`.
    void add(Vec3 c, float radius, float scale_x, float scale_y, float near_plane) {
        const float nearest = -c.z - radius;
        if (!(nearest > near_plane)) {
            *this = all();
            return;
        }
        const float furthest = -c.z + radius;
        const auto span = [&](float at, float scale, float& from, float& to) {
            const float low = at - radius;
            const float high = at + radius;
            from = std::min(from, std::max(-1.0f, scale * low / (low < 0.0f ? nearest : furthest)));
            to = std::max(to, std::min(1.0f, scale * high / (high > 0.0f ? nearest : furthest)));
        };
        span(c.x, scale_x, x0, x1);
        span(c.y, scale_y, y0, y1);
    }

    // In pixels: x and y from and up to, a pixel wider each way; all 0 when empty.
    std::array<u32, 4> pixels(u32 width, u32 height) const {
        if (empty()) return {};
        const auto at = [](float v, u32 size, float more) {
            return static_cast<u32>(std::clamp((v * 0.5f + 0.5f) * static_cast<float>(size) + more, 0.0f, static_cast<float>(size)));
        };
        return {at(x0, width, -1.0f), at(-y1, height, -1.0f), at(x1, width, 2.0f), at(-y0, height, 2.0f)};
    }
};

} // namespace giant::render
