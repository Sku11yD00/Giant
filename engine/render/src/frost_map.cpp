#include "frost_map.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

// Lengths are in texels of a 1024 tile and scaled to `size`.
struct Grower {
    u32 size;
    float scale;
    std::vector<float> at;
    u32 seed = 12345u;

    float random() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    }
    // A soft dot, the brightest kept (a barb over a stem does not add up), wrapped.
    void dot(float x, float y, float radius, float value) {
        const int reach = static_cast<int>(std::ceil(radius + 1.0f));
        const int cx = static_cast<int>(std::floor(x));
        const int cy = static_cast<int>(std::floor(y));
        const int n = static_cast<int>(size);
        for (int dy = -reach; dy <= reach; ++dy) {
            for (int dx = -reach; dx <= reach; ++dx) {
                const int px = cx + dx;
                const int py = cy + dy;
                const float d = std::hypot(static_cast<float>(px) + 0.5f - x, static_cast<float>(py) + 0.5f - y);
                const float a = value * std::clamp(radius + 0.7f - d, 0.0f, 1.0f);
                float& texel = at[static_cast<usize>(((py % n) + n) % n) * size + static_cast<usize>(((px % n) + n) % n)];
                texel = std::max(texel, a);
            }
        }
    }
    // A stem from (x, y) along `angle`, bending by `curl` over its length, thinner and fainter to its tip,
    // with barbs to both sides (a barb's own to one side in turn) that grow the same way, twice over.
    void grow(float x, float y, float angle, float length, float width, u32 depth, float curl) {
        const int steps = static_cast<int>(length * scale);
        if (steps <= 0) return;
        const float gap = std::max(3.0f, length * 0.055f + (depth > 0 ? 2.5f : 4.0f));
        float next = gap * 0.6f;
        float side = random() < 0.5f ? 1.0f : -1.0f;
        for (int i = 0; i < steps; ++i) {
            const float along = static_cast<float>(i) / scale; // (in the 1024 tile's texels)
            const float t = along / length;
            const float w = width * (1.0f - 0.75f * t);
            dot(x, y, std::max(w * scale, 0.35f), depth == 0 ? 0.55f + 0.45f * (1.0f - t) : 0.45f + 0.4f * (1.0f - t));
            angle += (curl / length + (random() - 0.5f) * 0.03f) / scale;
            x += std::cos(angle);
            y += std::sin(angle);
            if (depth < 2 && along >= next) {
                next += gap * (0.8f + 0.4f * random());
                const float barb = length * (depth == 0 ? 0.42f : 0.35f) * std::pow(1.0f - t, 0.8f) * (0.7f + 0.5f * random());
                if (barb > 4.0f) {
                    const bool both = depth == 0 && random() >= 0.15f;
                    for (int k = 0; k < (both ? 2 : 1); ++k) {
                        const float to = both ? (k == 0 ? 1.0f : -1.0f) : side;
                        grow(x, y, angle + to * (1.0f + 0.15f * (random() - 0.5f)), barb, std::max(0.45f, w * 0.6f), depth + 1,
                             curl * 0.3f * to);
                    }
                    side = -side;
                }
            }
        }
    }
};

} // namespace

std::vector<u8> frost_feathers(u32 size, u32& levels) {
    Grower g{size, static_cast<float>(size) / 1024.0f, std::vector<float>(usize{size} * size, 0.0f)};
    // A seed in each cell of a 6 x 6 grid, anywhere in it (seeds thrown anywhere left bare patches a
    // hand wide), one feather from most and two from some.
    constexpr u32 k_cells = 6;
    const float cell = static_cast<float>(size) / static_cast<float>(k_cells);
    for (u32 j = 0; j < k_cells; ++j) {
        for (u32 i = 0; i < k_cells; ++i) {
            const float x = (static_cast<float>(i) + g.random()) * cell;
            const float y = (static_cast<float>(j) + g.random()) * cell;
            const float angle = g.random() * 6.2831853f;
            const u32 arms = g.random() < 0.6f ? 1u : 2u;
            for (u32 k = 0; k < arms; ++k) {
                g.grow(x, y, angle + static_cast<float>(k) * (2.2f + g.random()), 150.0f + 170.0f * g.random(), 1.5f, 0,
                       (g.random() - 0.5f) * 1.6f);
            }
        }
    }
    levels = 0;
    for (u32 s = size; s > 0; s /= 2) ++levels;
    std::vector<u8> out;
    out.reserve(usize{size} * size * 4 / 3 + 8);
    std::vector<float> level = std::move(g.at);
    for (u32 s = size; s > 0; s /= 2) {
        for (const float v : level) out.push_back(static_cast<u8>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)));
        if (s == 1) break;
        const u32 half = s / 2;
        std::vector<float> smaller(usize{half} * half);
        for (u32 y = 0; y < half; ++y) {
            for (u32 x = 0; x < half; ++x) {
                const usize a = usize{2 * y} * s + 2 * x;
                smaller[usize{y} * half + x] = 0.25f * (level[a] + level[a + 1] + level[a + s] + level[a + s + 1]);
            }
        }
        level = std::move(smaller);
    }
    return out;
}

} // namespace giant::render
