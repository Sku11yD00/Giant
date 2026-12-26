#include "soft_ui.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::editor {

namespace {

// Corners on a grid of 1/256 pixel: whole numbers, so two triangles that share an edge agree on
// which of them has each pixel on it, and none is blended twice.
constexpr i64 k_sub = 256;
constexpr float k_far = 32768.0f;

struct Corner {
    i64 x = 0, y = 0;
    float u = 0.0f, v = 0.0f;
    std::array<float, 4> color{};
};

Corner corner(const rhi::UiVertex& v) {
    Corner c;
    const auto grid = [](float a) { return static_cast<i64>(std::lround(std::clamp(a, -k_far, k_far) * static_cast<float>(k_sub))); };
    c.x = grid(v.x);
    c.y = grid(v.y);
    c.u = v.u;
    c.v = v.v;
    for (u32 i = 0; i < 4; ++i) c.color[i] = static_cast<float>((v.color >> (8 * i)) & 255u) / 255.0f;
    return c;
}

i64 side(const Corner& a, const Corner& b, i64 x, i64 y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); }

// Of a pixel exactly on the edge, the triangle whose top or left edge it is has it.
bool owns_edge(const Corner& a, const Corner& b) { return (a.y == b.y && b.x > a.x) || b.y < a.y; }

std::array<float, 4> read(const SoftTexture& t, float u, float v) {
    // (Between the four texels round it, clamped at the edges: the shader's sampler.)
    const float x = std::clamp(u * static_cast<float>(t.width) - 0.5f, 0.0f, static_cast<float>(t.width - 1));
    const float y = std::clamp(v * static_cast<float>(t.height) - 0.5f, 0.0f, static_cast<float>(t.height - 1));
    const u32 x0 = static_cast<u32>(x), y0 = static_cast<u32>(y);
    const u32 x1 = std::min(x0 + 1, t.width - 1), y1 = std::min(y0 + 1, t.height - 1);
    const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    const auto at = [&](u32 tx, u32 ty, u32 i) { return static_cast<float>(t.rgba[(usize{ty} * t.width + tx) * 4 + i]); };
    std::array<float, 4> out{};
    for (u32 i = 0; i < 4; ++i) {
        const float top = at(x0, y0, i) + (at(x1, y0, i) - at(x0, y0, i)) * fx;
        const float low = at(x0, y1, i) + (at(x1, y1, i) - at(x0, y1, i)) * fx;
        out[i] = (top + (low - top) * fy) / 255.0f;
    }
    return out;
}

} // namespace

void draw_ui_soft(const rhi::UiFrame& ui, const std::function<SoftTexture(rhi::TextureId)>& texture,
                  std::span<u32> pixels, u32 width, u32 height) {
    if (pixels.size() < usize{width} * height) return;
    for (const rhi::UiDrawList& list : ui.lists) {
        for (const rhi::UiDrawCommand& cmd : list.commands) {
            const SoftTexture tex = texture(cmd.texture);
            if (tex.width == 0 || tex.height == 0 || tex.rgba.size() < usize{tex.width} * tex.height * 4) continue;
            const auto whole = [](float a, u32 most) { return static_cast<i64>(std::clamp(a, 0.0f, static_cast<float>(most))); };
            const i64 clip_x0 = whole(cmd.clip_min_x, width), clip_x1 = whole(std::ceil(cmd.clip_max_x), width);
            const i64 clip_y0 = whole(cmd.clip_min_y, height), clip_y1 = whole(std::ceil(cmd.clip_max_y), height);
            for (u32 t = 0; t + 2 < cmd.index_count; t += 3) {
                std::array<Corner, 3> c;
                bool there = usize{cmd.first_index} + t + 2 < list.indices.size();
                for (u32 k = 0; k < 3 && there; ++k) {
                    const usize at = usize{cmd.vertex_offset} + list.indices[usize{cmd.first_index} + t + k];
                    there = at < list.vertices.size();
                    if (there) c[k] = corner(list.vertices[at]);
                }
                if (!there) continue;
                i64 area = side(c[0], c[1], c[2].x, c[2].y);
                if (area == 0) continue;
                if (area < 0) {
                    std::swap(c[1], c[2]);
                    area = -area;
                }
                const auto [min_x, max_x] = std::minmax({c[0].x, c[1].x, c[2].x});
                const auto [min_y, max_y] = std::minmax({c[0].y, c[1].y, c[2].y});
                const i64 x0 = std::max(clip_x0, min_x / k_sub - 1), x1 = std::min(clip_x1, max_x / k_sub + 1);
                const i64 y0 = std::max(clip_y0, min_y / k_sub - 1), y1 = std::min(clip_y1, max_y / k_sub + 1);
                for (i64 y = y0; y < y1; ++y) {
                    for (i64 x = x0; x < x1; ++x) {
                        const i64 px = x * k_sub + k_sub / 2, py = y * k_sub + k_sub / 2;
                        std::array<i64, 3> w{side(c[1], c[2], px, py), side(c[2], c[0], px, py), side(c[0], c[1], px, py)};
                        bool in = true;
                        for (u32 k = 0; k < 3 && in; ++k) {
                            in = w[k] > 0 || (w[k] == 0 && owns_edge(c[(k + 1) % 3], c[(k + 2) % 3]));
                        }
                        if (!in) continue;
                        std::array<float, 3> part{};
                        for (u32 k = 0; k < 3; ++k) part[k] = static_cast<float>(static_cast<double>(w[k]) / static_cast<double>(area));
                        const auto mix = [&](float a, float b, float d) { return a * part[0] + b * part[1] + d * part[2]; };
                        const std::array<float, 4> tx = read(tex, mix(c[0].u, c[1].u, c[2].u), mix(c[0].v, c[1].v, c[2].v));
                        std::array<float, 4> src{};
                        for (u32 i = 0; i < 4; ++i) src[i] = mix(c[0].color[i], c[1].color[i], c[2].color[i]) * tx[i];
                        u32& to = pixels[static_cast<usize>(y) * width + static_cast<usize>(x)];
                        u32 out = 0;
                        for (u32 i = 0; i < 3; ++i) { // (red, the lowest byte of a colour, is the highest here)
                            const u32 shift = 16 - 8 * i;
                            const float was = static_cast<float>((to >> shift) & 255u) / 255.0f;
                            const float now = std::clamp(src[i] * src[3] + was * (1.0f - src[3]), 0.0f, 1.0f);
                            out |= static_cast<u32>(std::lround(now * 255.0f)) << shift;
                        }
                        to = out;
                    }
                }
            }
        }
    }
}

} // namespace giant::editor
