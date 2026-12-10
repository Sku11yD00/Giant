// A window's surface made by hand for tests of what reads it back
// (WaterWake::float_on, RiverBelow).
#pragma once

#include "../src/water_wake.h"

#include <algorithm>
#include <optional>

namespace giant::editor {

// The window's surface as the GPU would give it for `wake` (a corner
// every `stride` cells, as water_sim_mesh.slang writes it): `level_at` the
// water's level at a place, or none where it is dry. A corner stands at the
// level of the wet cells round it, or with none wet half a metre under the
// lowest of their ground. Its wet corners flow at (flow_x, flow_z).
template <typename LevelAt>
inline render::WaterSimSurface surface_of(const WaterWake& wake, const world::Scene& scene,
                                   LevelAt level_at, u32 stride = 1, float flow_x = 0.0f,
                                   float flow_z = 0.0f) {
    render::WaterSimSurface s;
    const u32 n = wake.grid()->width();
    const double spacing = static_cast<double>(wake.grid()->spacing());
    s.start = wake.input().start;
    s.across = s.down = n / stride + 1;
    s.spacing = wake.grid()->spacing() * static_cast<float>(stride);
    for (u32 j = 0; j < s.down; ++j) {
        for (u32 i = 0; i < s.across; ++i) {
            const u32 x = std::min(i * stride, n), z = std::min(j * stride, n);
            double wet_level = 0.0, wet = 0.0, lowest = 1.0e30;
            for (u32 k = 0; k < 4; ++k) {
                const u32 ci = std::min(k % 2 == 0 ? (x == 0 ? 0 : x - 1) : x, n - 1);
                const u32 cj = std::min(k < 2 ? (z == 0 ? 0 : z - 1) : z, n - 1);
                const double cx = wake.origin().x + (ci + 0.5) * spacing;
                const double cz = wake.origin().z + (cj + 0.5) * spacing;
                const double ground = scene.terrain.height_at(cx, cz).value_or(0.0);
                const std::optional<double> level = level_at(cx, cz);
                lowest = std::min(lowest, ground);
                if (level && *level > ground + 0.001) {
                    wet_level += *level;
                    wet += 1.0;
                }
            }
            s.level.push_back(
                static_cast<float>((wet > 0.0 ? wet_level / wet : lowest - 0.5) - wake.origin().y));
            s.flow_x.push_back(wet > 0.0 ? flow_x : 0.0f);
            s.flow_z.push_back(wet > 0.0 ? flow_z : 0.0f);
        }
    }
    return s;
}

// The surface of `grid` as the GPU would read it back (water_sim_mesh.slang:
// a corner every `stride` cells at the mean level and velocity of the wet
// cells round it, or half a metre under their lowest ground): what the
// CPU's solver, stepped in the GPU's place, gives float_on.
inline render::WaterSimSurface surface_of_grid(const ShallowWater& grid, u64 start, u32 stride = 1) {
    render::WaterSimSurface s;
    const u32 n = grid.width();
    s.start = start;
    s.across = s.down = n / stride + 1;
    s.spacing = grid.spacing() * static_cast<float>(stride);
    for (u32 j = 0; j < s.down; ++j) {
        for (u32 i = 0; i < s.across; ++i) {
            const u32 x = std::min(i * stride, n), z = std::min(j * stride, n);
            float level = 0.0f, vx = 0.0f, vz = 0.0f, wet = 0.0f, lowest = 1.0e30f;
            for (u32 k = 0; k < 4; ++k) {
                const u32 ci = std::min(k % 2 == 0 ? (x == 0 ? 0 : x - 1) : x, n - 1);
                const u32 cj = std::min(k < 2 ? (z == 0 ? 0 : z - 1) : z, n - 1);
                const usize c = grid.cell(ci, cj);
                lowest = std::min(lowest, grid.bed()[c] + grid.lift()[c]);
                if (grid.depth()[c] > grid.settings().min_depth) {
                    level += grid.level(c);
                    vx += grid.velocity_x(c);
                    vz += grid.velocity_z(c);
                    wet += 1.0f;
                }
            }
            s.level.push_back(wet > 0.0f ? level / wet : lowest - 0.5f);
            s.flow_x.push_back(wet > 0.0f ? vx / wet : 0.0f);
            s.flow_z.push_back(wet > 0.0f ? vz / wet : 0.0f);
        }
    }
    return s;
}

} // namespace giant::editor
