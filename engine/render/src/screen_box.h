#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

// Where on the screen spheres in the view can be, to keep a draw to there.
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

    // In pixels: x and y from and up to, `wider` more each way; all 0 when empty.
    std::array<u32, 4> pixels(u32 width, u32 height, float wider = 1.0f) const {
        if (empty()) return {};
        const auto at = [](float v, u32 size, float more) {
            return static_cast<u32>(std::clamp((v * 0.5f + 0.5f) * static_cast<float>(size) + more, 0.0f, static_cast<float>(size)));
        };
        return {at(x0, width, -wider), at(-y1, height, -wider), at(x1, width, wider + 1.0f), at(-y0, height, wider + 1.0f)};
    }
};

// The screen in squares, at most 32 each way (of 8 pixels' multiples: no quad and no 8 x 8 tile is in
// two), each marked or not, for two shaders to share it out between them.
class ScreenCells {
public:
    static constexpr u32 k_across = 32;
    static constexpr u32 k_down = 32;

    using Rect = std::array<u32, 4>; // in pixels: x, y, width, height

    ScreenCells() = default;
    ScreenCells(u32 width, u32 height) : m_width(width), m_height(height) {
        const u32 longest = std::max({width, height, 1u});
        m_size = ((longest + k_across - 1) / k_across + 7) / 8 * 8;
        m_columns = (width + m_size - 1) / m_size;
        m_lines = (height + m_size - 1) / m_size;
    }

    void mark(const ScreenBox& box, float wider = 1.0f) {
        const std::array<u32, 4> p = box.pixels(m_width, m_height, wider);
        if (p[2] <= p[0] || p[3] <= p[1]) return;
        const u32 bits = run(p[0] / m_size, (p[2] - 1) / m_size + 1);
        for (u32 y = p[1] / m_size; y <= (p[3] - 1) / m_size; ++y) m_marked[y] |= bits;
    }
    void mark_all() { mark(ScreenBox::all()); }
    bool any() const {
        return std::any_of(m_marked.begin(), m_marked.end(), [](u32 line) { return line != 0; });
    }
    bool all() const {
        return std::all_of(m_marked.begin(), m_marked.begin() + m_lines, [&](u32 line) { return line == run(0, m_columns); });
    }

    // The marked squares, or the others, as rectangles that hold each once: a line's runs, joined
    // down the screen with the line over it where that has the very same one.
    void rects(bool marked, std::vector<Rect>& out) const {
        out.clear();
        for (u32 y = 0; y < m_lines; ++y) {
            const u32 line = marked ? m_marked[y] : ~m_marked[y];
            const std::size_t above = out.size();
            for (u32 x = 0; x < m_columns;) {
                if ((line >> x & 1u) == 0) {
                    ++x;
                    continue;
                }
                u32 to = x;
                while (to < m_columns && (line >> to & 1u) != 0) ++to;
                const Rect r{x * m_size, y * m_size, std::min(to * m_size, m_width) - x * m_size, std::min((y + 1) * m_size, m_height) - y * m_size};
                const auto over = std::find_if(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(above), [&](const Rect& o) {
                    return o[0] == r[0] && o[2] == r[2] && o[1] + o[3] == r[1];
                });
                if (over != out.begin() + static_cast<std::ptrdiff_t>(above)) {
                    (*over)[3] += r[3];
                } else {
                    out.push_back(r);
                }
                x = to;
            }
        }
    }

private:
    static u32 run(u32 from, u32 to) { // bits from, up to
        return static_cast<u32>((u64{1} << to) - (u64{1} << from));
    }

    u32 m_width = 0, m_height = 0;
    u32 m_size = 8;
    u32 m_columns = 0, m_lines = 0;
    std::array<u32, k_down> m_marked{};
};

} // namespace giant::render
