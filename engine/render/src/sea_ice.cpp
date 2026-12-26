#include "sea_ice.h"

#include <algorithm>
#include <cmath>

namespace giant::render {

namespace {

float unit(int x, int y, u32 seed) {
    u32 h = static_cast<u32>(x) * 0x8da6b343u ^ static_cast<u32>(y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

int wrapped(int v, int n) { return ((v % n) + n) % n; }

// Smooth noise over the square (u, v: any), `nx` by `ny` cells of it, 0 to 1.
float noise(float u, float v, int nx, int ny, u32 seed) {
    const float x = u * static_cast<float>(nx);
    const float y = v * static_cast<float>(ny);
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    float fx = x - static_cast<float>(ix);
    float fy = y - static_cast<float>(iy);
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    const int x0 = wrapped(ix, nx), x1 = wrapped(ix + 1, nx);
    const int y0 = wrapped(iy, ny), y1 = wrapped(iy + 1, ny);
    const float low = unit(x0, y0, seed) + (unit(x1, y0, seed) - unit(x0, y0, seed)) * fx;
    const float high = unit(x0, y1, seed) + (unit(x1, y1, seed) - unit(x0, y1, seed)) * fx;
    return low + (high - low) * fy;
}

struct Cell {
    float share; // the cell's own number, 0 to 1
    float edge;  // to its edge, in cells
};

// The cell (u, v) lies in, of `n` by `n` in the square: cells about points scattered one to a square of the
// grid, each with a weight of its own (`uneven`: how much bigger the big ones are than the small, 0 all
// alike), their corners rounded.
Cell cell_at(float u, float v, int n, float uneven, u32 seed) {
    const float x = u * static_cast<float>(n);
    const float y = v * static_cast<float>(n);
    const int cx = static_cast<int>(std::floor(x));
    const int cy = static_cast<int>(std::floor(y));
    struct Point {
        float x, y, w;
    };
    Point points[25];
    int count = 0;
    int own = 0;
    float nearest = 1.0e9f;
    float share = 0.0f;
    for (int j = -2; j <= 2; ++j) {
        for (int i = -2; i <= 2; ++i) {
            const int wx = wrapped(cx + i, n);
            const int wy = wrapped(cy + j, n);
            Point& p = points[count];
            p.x = static_cast<float>(cx + i) + 0.1f + 0.8f * unit(wx, wy, seed) - x;
            p.y = static_cast<float>(cy + j) + 0.1f + 0.8f * unit(wx, wy, seed + 1u) - y;
            const float big = unit(wx, wy, seed + 2u);
            p.w = uneven * big * big;
            const float d = p.x * p.x + p.y * p.y - p.w;
            if (d < nearest) {
                nearest = d;
                own = count;
                share = unit(wx, wy, seed + 3u);
            }
            ++count;
        }
    }
    float edge = 1.0e9f;
    for (int i = 0; i < count; ++i) {
        if (i == own) continue;
        const float dx = points[i].x - points[own].x;
        const float dy = points[i].y - points[own].y;
        const float apart = std::sqrt(dx * dx + dy * dy);
        if (apart < 1.0e-4f) continue;
        // (How far past here the other point's pull is as strong: a straight line between the two.)
        const float t = (points[i].x * points[i].x + points[i].y * points[i].y - points[i].w - nearest) / (2.0f * apart);
        if (edge > 1.0e8f) {
            edge = t;
            continue;
        }
        // (The lesser of the two, the corner between them rounded.)
        constexpr float k_round = 0.12f;
        const float h = std::clamp(0.5f + 0.5f * (edge - t) / k_round, 0.0f, 1.0f);
        edge = edge * (1.0f - h) + t * h - k_round * h * (1.0f - h);
    }
    return {share, std::max(edge, 0.0f)};
}

u8 byte(float v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

} // namespace

std::vector<u8> sea_ice_floes() {
    const u32 n = k_sea_ice_size;
    std::vector<u8> out(static_cast<usize>(n) * n * 4);
    constexpr int k_wide = 8;   // to the square's side: 32 m
    constexpr int k_middle = 24; // 10.7 m
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(n);
            const float v = (static_cast<float>(j) + 0.5f) / static_cast<float>(n);
            // (The edges wander: metres over tens of metres, and a metre over a few.)
            const float du = ((noise(u, v, 32, 32, 1u) - 0.5f) * 6.0f + (noise(u, v, 100, 100, 2u) - 0.5f) * 1.8f) / k_sea_ice_floe_tile;
            const float dv = ((noise(u, v, 32, 32, 3u) - 0.5f) * 6.0f + (noise(u, v, 100, 100, 4u) - 0.5f) * 1.8f) / k_sea_ice_floe_tile;
            const Cell wide = cell_at(u + du, v + dv, k_wide, 0.45f, 10u);
            const Cell middle = cell_at(u + du, v + dv, k_middle, 0.55f, 20u);
            u8* o = out.data() + (static_cast<usize>(j) * n + i) * 4;
            o[0] = byte(wide.share);
            o[1] = byte(wide.edge * (k_sea_ice_floe_tile / static_cast<float>(k_wide)) / k_sea_ice_floe_edge);
            o[2] = byte(middle.share);
            o[3] = byte(middle.edge * (k_sea_ice_floe_tile / static_cast<float>(k_middle)) / k_sea_ice_block_edge);
        }
    }
    return out;
}

std::vector<u8> sea_ice_cakes() {
    const u32 n = k_sea_ice_size;
    std::vector<u8> out(static_cast<usize>(n) * n * 4);
    constexpr int k_cakes = 14; // to the square's side: 2.3 m
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(n);
            const float v = (static_cast<float>(j) + 0.5f) / static_cast<float>(n);
            const float du = (noise(u, v, 36, 36, 31u) - 0.5f) * 0.45f / k_sea_ice_cake_tile;
            const float dv = (noise(u, v, 36, 36, 32u) - 0.5f) * 0.45f / k_sea_ice_cake_tile;
            const Cell cake = cell_at(u + du, v + dv, k_cakes, 0.6f, 40u);
            // (Snow drifted by one wind: long hummocks, bent, smaller ones on them.)
            const float bent = v + (noise(u, v, 5, 5, 50u) - 0.5f) * 0.12f;
            const float drift = 0.6f * noise(u, bent, 5, 14, 51u) + 0.28f * noise(u, bent, 12, 34, 52u) + 0.12f * noise(u, bent, 40, 80, 53u);
            const float rubble = 0.55f * noise(u, v, 24, 24, 54u) + 0.45f * noise(u, v, 70, 70, 55u);
            u8* o = out.data() + (static_cast<usize>(j) * n + i) * 4;
            o[0] = byte(cake.share);
            o[1] = byte(cake.edge * (k_sea_ice_cake_tile / static_cast<float>(k_cakes)) / k_sea_ice_cake_edge);
            o[2] = byte(drift);
            o[3] = byte(rubble);
        }
    }
    return out;
}

std::vector<u8> sea_ice_levels(std::vector<u8> picture) {
    usize from = 0;
    for (u32 side = k_sea_ice_size; side > 1; side /= 2) {
        const usize next = from + static_cast<usize>(side) * side * 4;
        const u32 half = side / 2;
        picture.resize(next + static_cast<usize>(half) * half * 4);
        for (u32 j = 0; j < half; ++j) {
            for (u32 i = 0; i < half; ++i) {
                const usize a = from + (static_cast<usize>(2 * j) * side + 2 * i) * 4;
                const usize b = a + static_cast<usize>(side) * 4;
                const usize o = next + (static_cast<usize>(j) * half + i) * 4;
                for (usize c = 0; c < 4; ++c) {
                    picture[o + c] = static_cast<u8>((picture[a + c] + picture[a + c + 4] + picture[b + c] + picture[b + c + 4] + 2) / 4);
                }
            }
        }
        from = next;
    }
    return picture;
}

} // namespace giant::render
