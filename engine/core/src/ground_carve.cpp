#include "giant/core/ground_carve.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>

namespace giant {

double carve_ground(u32 width, u32 height, float spacing, float seconds, std::span<float> bed,
                    std::span<const float> depth, std::span<const float> speed_x,
                    std::span<const float> speed_z, std::span<u8> loose, u32 border,
                    const GroundCarveSettings& settings, std::span<float> sum, std::vector<float>& moved,
                    GroundCarveScratch& scratch, GroundSlumpBox box) {
    const usize cells = static_cast<usize>(width) * height;
    GIANT_ASSERT(bed.size() == cells && loose.size() == cells && depth.size() == cells &&
                     speed_x.size() == cells && speed_z.size() == cells && sum.size() == cells,
                 "carve_ground: a cell each");
    if (!(spacing > 0.0f) || !std::isfinite(spacing) || !(seconds > 0.0f) || !std::isfinite(seconds) ||
        border >= width / 2 || border >= height / 2 || border == 0) {
        return 0.0; // (a cell's sides are looked at across: the outermost ring is never a cell's own)
    }
    seconds = std::min(seconds, 4.0f);
    const GroundCarveSettings usual;
    const auto number = [](float v, float or_else) { return std::isfinite(v) ? v : or_else; };
    const float still = std::max(number(settings.still_speed, usual.still_speed), 0.05f);
    const float carry = std::clamp(number(settings.carry, usual.carry), 0.0f, 1.0f);
    const float wet_depth = std::max(number(settings.wet_depth, usual.wet_depth), 0.0f);
    const float deepest = std::clamp(number(settings.deepest, usual.deepest), 0.0f, 100.0f);
    // (No more a pass than a cell may lose in all: the river beyond gives up the same as the
    // pass's own cells, so even water stays even.)
    const float most = std::min(std::clamp(number(settings.most, usual.most), 0.001f, 1.0f) * seconds, deepest);
    const float least = std::clamp(number(settings.least, usual.least), 0.0f, 1.0f) * seconds;
    const float no_ground = number(settings.no_ground, usual.no_ground);
    const u32 i0 = std::max(box.i0, border), j0 = std::max(box.j0, border);
    const u32 i1 = std::min(box.i1, width - border - 1), j1 = std::min(box.j1, height - border - 1);
    if (i1 < i0 || j1 < j0 || carry == 0.0f || least >= most) {
        return 0.0;
    }
    scratch.load_x.resize(cells);
    scratch.load_z.resize(cells);
    scratch.takes.resize(cells);
    moved.resize(cells);
    const float per = seconds / spacing; // (a load to the metres of bed it is across a side)
    if (!std::isfinite(per)) {
        return 0.0;
    }
    const auto own = [&](u32 i, u32 j, usize c) { // (a cell the pass may change)
        return i >= i0 && i <= i1 && j >= j0 && j <= j1 && loose[c] != k_ground_fixed &&
               std::isfinite(bed[c]) && bed[c] < no_ground;
    };
    // What the water over each cell drags along, as metres of its bed over the pass, along x
    // and along z (the box and the ring round it: border >= 1, so inside the grid).
    for (u32 j = j0 - 1; j <= j1 + 1; ++j) {
        for (u32 i = i0 - 1; i <= i1 + 1; ++i) {
            const usize c = static_cast<usize>(j) * width + i;
            float lx = 0.0f, lz = 0.0f;
            const bool ground = std::isfinite(bed[c]) && bed[c] < no_ground;
            const bool wet = ground && depth[c] > wet_depth; // (no number: not wet)
            if (wet && std::isfinite(speed_x[c]) && std::isfinite(speed_z[c])) {
                const float speed = std::sqrt(speed_x[c] * speed_x[c] + speed_z[c] * speed_z[c]); // (too fast to square: no number, none)
                if (speed > still && std::isfinite(speed)) {
                    // (Faster than 100 m/s is no water's speed: as 100.)
                    const float over = std::min(speed, 100.0f) - still;
                    const float drags = carry * over * over / speed * per;
                    lx = drags * speed_x[c];
                    lz = drags * speed_z[c];
                    // It gives up `most` at most (every cell alike, the river beyond too, so water
                    // running evenly brings what it takes), and its own no more than is left it.
                    float may = most;
                    if (own(i, j, c)) {
                        may = std::min(may, std::max(deepest + sum[c], 0.0f));
                    }
                    const float all = std::abs(lx) + std::abs(lz);
                    if (all > may) {
                        lx *= may / all;
                        lz *= may / all;
                    }
                }
            }
            scratch.load_x[c] = lx;
            scratch.load_z[c] = lz;
            // A cell takes what comes if its water can carry it (dry ground and banks, the river
            // beyond's too, are not built on and swallow nothing), one of the pass's own until
            // it has been built on `deepest`.
            scratch.takes[c] = wet && (!own(i, j, c) || sum[c] < deepest) ? 1 : 0;
        }
    }
    // Across the side between a cell and the next along an axis: the load of the one the water
    // comes from, if the other takes it (+: on along the axis); the same for both its cells.
    const auto across = [&](usize a, usize b, const std::vector<float>& load) {
        const float f = std::max(load[a], 0.0f) * static_cast<float>(scratch.takes[b]) +
                        std::min(load[b], 0.0f) * static_cast<float>(scratch.takes[a]);
        // (Less by `least` either way, none under it: no step where a load just reaches it.)
        return f > least ? f - least : f < -least ? f + least : 0.0f;
    };
    double volume = 0.0;
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const usize c = static_cast<usize>(j) * width + i;
            moved[c] = 0.0f;
            if (!own(i, j, c)) {
                continue;
            }
            const float rise = across(c - 1, c, scratch.load_x) - across(c, c + 1, scratch.load_x) +
                               across(c - width, c, scratch.load_z) - across(c, c + width, scratch.load_z);
            if (rise != 0.0f) {
                moved[c] = rise;
                volume += static_cast<double>(std::abs(rise));
            }
        }
    }
    if (volume == 0.0) {
        return 0.0;
    }
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const usize c = static_cast<usize>(j) * width + i;
            if (moved[c] != 0.0f) {
                bed[c] += moved[c];
                sum[c] += moved[c];
                loose[c] = k_ground_loose;
            }
        }
    }
    return volume * static_cast<double>(spacing) * static_cast<double>(spacing);
}

} // namespace giant
