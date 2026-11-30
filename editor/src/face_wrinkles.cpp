#include "face_wrinkles.h"

#include "giant/core/math.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr u32 k_n = FaceWrinkles::k_grid;

} // namespace

std::vector<u8> strain_region(const geometry::SkinnedTriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part,
                              std::span<const u32> shapes) {
    std::vector<u8> out(usize{k_n} * k_n, 0);
    const std::vector<geometry::Vertex>& vertices = mesh.mesh.vertices;
    const std::vector<u32>& indices = mesh.mesh.indices;
    if (triangle_parts.size() != indices.size() / 3 || vertices.empty()) return out;
    // Each vertex's strain: the most any of its edges changes length by, as a share of the
    // edge, under any one of the shapes at full weight.
    std::vector<float> strain(vertices.size(), 0.0f);
    std::vector<Vec3> moved(vertices.size(), Vec3{});
    std::vector<u8> touched(vertices.size(), 0);
    for (const u32 shape : shapes) {
        if (shape >= mesh.morphs.size()) continue;
        const geometry::MorphTarget& target = mesh.morphs[shape];
        bool any = false;
        for (const geometry::MorphDelta& d : target.deltas) {
            if (d.vertex >= vertices.size()) continue;
            moved[d.vertex] = d.position;
            touched[d.vertex] = 1;
            any = true;
        }
        if (any) {
            for (usize t = 0; t < triangle_parts.size(); ++t) {
                if (triangle_parts[t] != part) continue;
                const u32 corners[3] = {indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2]};
                if (corners[0] >= vertices.size() || corners[1] >= vertices.size() || corners[2] >= vertices.size()) continue;
                for (u32 e = 0; e < 3; ++e) {
                    const u32 a = corners[e];
                    const u32 b = corners[(e + 1) % 3];
                    if (touched[a] == 0 && touched[b] == 0) continue;
                    const float rest = length(vertices[a].position - vertices[b].position);
                    if (!(rest > 1e-6f)) continue;
                    const float now = length((vertices[a].position + moved[a]) - (vertices[b].position + moved[b]));
                    // (An edge doubled or folded to nothing is as strained as it gets.)
                    const float s = std::min(std::fabs(now - rest) / rest, 1.0f);
                    if (!std::isfinite(s)) continue;
                    strain[a] = std::max(strain[a], s);
                    strain[b] = std::max(strain[b], s);
                }
            }
        }
        for (const geometry::MorphDelta& d : target.deltas) {
            if (d.vertex >= vertices.size()) continue;
            moved[d.vertex] = Vec3{};
            touched[d.vertex] = 0;
        }
    }
    // Scaled so the most strained twentieth is full: one odd edge does not dim the rest.
    std::vector<float> ranked;
    for (const float s : strain) {
        if (s > 0.0f) ranked.push_back(s);
    }
    if (ranked.empty()) return out;
    const usize at = ranked.size() - 1 - (ranked.size() - 1) / 20;
    std::nth_element(ranked.begin(), ranked.begin() + static_cast<std::ptrdiff_t>(at), ranked.end());
    const float full = ranked[at];
    if (!(full > 1e-4f)) return out; // (nothing strains it: the shapes move the part as one piece, or not at all)
    // Onto the grid over the uvs: each triangle where it covers a texel's middle, and at its
    // corners (triangles smaller than a texel cover no middle).
    std::vector<float> grid(usize{k_n} * k_n, 0.0f);
    const float n = static_cast<float>(k_n);
    const auto put = [&](int x, int y, float v) {
        if (x < 0 || y < 0 || x >= static_cast<int>(k_n) || y >= static_cast<int>(k_n)) return;
        float& texel = grid[static_cast<usize>(y) * k_n + static_cast<usize>(x)];
        texel = std::max(texel, v);
    };
    i64 budget = i64{4} << 20; // texels looked at inside triangles
    for (usize t = 0; t < triangle_parts.size(); ++t) {
        if (triangle_parts[t] != part) continue;
        const u32 corners[3] = {indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2]};
        if (corners[0] >= vertices.size() || corners[1] >= vertices.size() || corners[2] >= vertices.size()) continue;
        float x[3];
        float y[3];
        float v[3];
        bool sound = true;
        for (u32 c = 0; c < 3; ++c) {
            x[c] = vertices[corners[c]].uv.u * n;
            y[c] = vertices[corners[c]].uv.v * n;
            // (By the root: creases reach past where the skin is squeezed most, the lines of a
            // raised brow well up the forehead.)
            v[c] = std::sqrt(std::min(strain[corners[c]] / full, 1.0f));
            sound = sound && std::isfinite(x[c]) && std::isfinite(y[c]) && std::fabs(x[c]) < 4.0f * n && std::fabs(y[c]) < 4.0f * n;
        }
        if (!sound || (v[0] <= 0.0f && v[1] <= 0.0f && v[2] <= 0.0f)) continue;
        for (u32 c = 0; c < 3; ++c) put(static_cast<int>(std::floor(x[c])), static_cast<int>(std::floor(y[c])), v[c]);
        const float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (!(std::fabs(area) > 1e-9f)) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({x[0], x[1], x[2]}))));
        const int x1 = std::min(static_cast<int>(k_n) - 1, static_cast<int>(std::floor(std::max({x[0], x[1], x[2]}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({y[0], y[1], y[2]}))));
        const int y1 = std::min(static_cast<int>(k_n) - 1, static_cast<int>(std::floor(std::max({y[0], y[1], y[2]}))));
        // (A real face's triangles are small on the grid. A file of huge ones folded over each
        // other is cut short: past the budget, corners only.)
        if (x1 < x0 || y1 < y0) continue;
        const i64 tests = i64{x1 - x0 + 1} * i64{y1 - y0 + 1};
        if (tests > budget) continue;
        budget -= tests;
        for (int py = y0; py <= y1; ++py) {
            for (int px = x0; px <= x1; ++px) {
                const float cx = static_cast<float>(px) + 0.5f;
                const float cy = static_cast<float>(py) + 0.5f;
                const float w1 = ((cx - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (cy - y[0])) / area;
                const float w2 = ((x[1] - x[0]) * (cy - y[0]) - (cx - x[0]) * (y[1] - y[0])) / area;
                const float w0 = 1.0f - w1 - w2;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
                put(px, py, w0 * v[0] + w1 * v[1] + w2 * v[2]);
            }
        }
    }
    // Smoothed a texel each way (1 2 1), so a region has no hard rim.
    std::vector<float> pass(grid.size(), 0.0f);
    const auto at_of = [](int x, int y) {
        return static_cast<usize>(std::clamp(y, 0, static_cast<int>(k_n) - 1)) * k_n +
               static_cast<usize>(std::clamp(x, 0, static_cast<int>(k_n) - 1));
    };
    for (int y = 0; y < static_cast<int>(k_n); ++y) {
        for (int x = 0; x < static_cast<int>(k_n); ++x) {
            pass[at_of(x, y)] = 0.25f * grid[at_of(x - 1, y)] + 0.5f * grid[at_of(x, y)] + 0.25f * grid[at_of(x + 1, y)];
        }
    }
    for (int y = 0; y < static_cast<int>(k_n); ++y) {
        for (int x = 0; x < static_cast<int>(k_n); ++x) {
            const float v = 0.25f * pass[at_of(x, y - 1)] + 0.5f * pass[at_of(x, y)] + 0.25f * pass[at_of(x, y + 1)];
            out[at_of(x, y)] = static_cast<u8>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
        }
    }
    return out;
}

void fit_box(FaceWrinkles::Rule& rule) {
    if (rule.region.size() != usize{k_n} * k_n) return;
    u32 lo_x = k_n, lo_y = k_n, hi_x = 0, hi_y = 0;
    for (u32 y = 0; y < k_n; ++y) {
        for (u32 x = 0; x < k_n; ++x) {
            if (rule.region[usize{y} * k_n + x] == 0) continue;
            lo_x = std::min(lo_x, x);
            lo_y = std::min(lo_y, y);
            hi_x = std::max(hi_x, x);
            hi_y = std::max(hi_y, y);
        }
    }
    if (lo_x > hi_x) lo_x = lo_y = hi_x = hi_y = 0;
    rule.box[0] = static_cast<u8>(lo_x);
    rule.box[1] = static_cast<u8>(lo_y);
    rule.box[2] = static_cast<u8>(hi_x);
    rule.box[3] = static_cast<u8>(hi_y);
}

bool wrinkle_grid(const FaceWrinkles& face, std::span<const float> weights, std::vector<float>& shown,
                  std::vector<u32>& grid, float scale) {
    const usize texels = usize{k_n} * k_n;
    const usize rules = std::min(face.rules.size(), FaceWrinkles::k_max_rules);
    const float fade = std::isfinite(scale) ? std::clamp(scale, 0.0f, 1.0f) : 0.0f;
    float now[FaceWrinkles::k_max_rules];
    bool same = grid.size() == texels && shown.size() == face.rules.size();
    for (usize r = 0; r < rules; ++r) {
        const FaceWrinkles::Rule& rule = face.rules[r];
        float most = 0.0f;
        for (const u32 shape : rule.shapes) {
            if (shape < weights.size() && std::isfinite(weights[shape])) most = std::max(most, weights[shape]);
        }
        const float own = std::isfinite(rule.weight) ? std::clamp(rule.weight, 0.0f, 1.0f) : 0.0f;
        const float value = std::clamp(most, 0.0f, 1.0f) * own * fade;
        // (In 255ths: a pose that moves a shape by less changes nothing shown.)
        now[r] = rule.set < render::k_wrinkle_sets && rule.region.size() == texels ? std::round(value * 255.0f) / 255.0f : 0.0f;
        same = same && shown[r] == now[r];
    }
    if (same) return false;
    shown.assign(face.rules.size(), 0.0f);
    std::copy(now, now + rules, shown.begin());
    grid.assign(texels, 0u);
    std::vector<float> sums(texels * render::k_wrinkle_sets, 0.0f);
    bool any = false;
    for (usize r = 0; r < rules; ++r) {
        if (now[r] <= 0.0f) continue;
        any = true;
        const FaceWrinkles::Rule& rule = face.rules[r];
        float* set = sums.data() + usize{rule.set} * texels;
        const u32 x1 = std::min<u32>(rule.box[2], k_n - 1);
        const u32 y1 = std::min<u32>(rule.box[3], k_n - 1);
        for (u32 y = rule.box[1]; y <= y1; ++y) {
            for (u32 x = rule.box[0]; x <= x1; ++x) {
                const usize t = usize{y} * k_n + x;
                set[t] += now[r] * static_cast<float>(rule.region[t]);
            }
        }
    }
    if (any) {
        for (usize t = 0; t < texels; ++t) {
            u32 packed = 0;
            for (u32 s = 0; s < render::k_wrinkle_sets; ++s) {
                packed |= static_cast<u32>(std::lround(std::min(sums[usize{s} * texels + t], 255.0f))) << (s * 8);
            }
            grid[t] = packed;
        }
    }
    return true;
}

} // namespace giant::editor
