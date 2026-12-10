#include "giant/core/ground_slump.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>

namespace giant {

double slump_ground(u32 width, u32 height, float spacing, std::span<float> bed,
                    std::span<const float> depth, std::span<u8> loose, u32 border,
                    const GroundSlumpSettings& settings, std::vector<float>& moved,
                    GroundSlumpBox box, std::span<const float> rest) {
    const usize cells = static_cast<usize>(width) * height;
    GIANT_ASSERT(bed.size() == cells && loose.size() == cells && (depth.empty() || depth.size() == cells),
                 "slump_ground: a cell each");
    if (!(spacing > 0.0f) || border >= width / 2 || border >= height / 2) {
        return 0.0;
    }
    const GroundSlumpSettings usual;
    const auto number = [](float v, float or_else) { return std::isfinite(v) ? v : or_else; };
    const float share = std::clamp(number(settings.share, usual.share), 0.01f, 1.0f);
    const float least = std::max(number(settings.least, usual.least), 0.0f);
    const float dry = std::max(number(settings.dry_slope, usual.dry_slope), 0.0f) * spacing;
    const float wet = std::max(number(settings.wet_slope, usual.wet_slope), 0.0f) * spacing;
    const float wet_depth = std::max(number(settings.wet_depth, usual.wet_depth), 0.0f);
    const auto ground = [&](usize c) { return std::isfinite(bed[c]) && bed[c] < settings.no_ground; };
    const auto is_wet = [&](usize c) { return !depth.empty() && depth[c] > wet_depth; };
    const u32 i0 = std::max(box.i0, border), j0 = std::max(box.j0, border);
    const u32 i1 = std::min(box.i1, width - border - 1), j1 = std::min(box.j1, height - border - 1);
    if (i1 < i0 || j1 < j0) {
        return 0.0;
    }
    moved.resize(cells);
    for (u32 j = j0; j <= j1; ++j) {
        std::fill_n(moved.begin() + static_cast<std::ptrdiff_t>(static_cast<usize>(j) * width + i0), i1 - i0 + 1, 0.0f);
    }
    double volume = 0.0;
    // Each pair once (a cell with the one east of it and the one north of it), from the bed
    // as the pass found it; a cell gives each of its four sides a quarter of the share of what
    // is too much there, so giving all four ways at once it gives no more than the share of
    // its steepest side's (a pass may leave it a little under a neighbour's slope; the next
    // brings that back: it settles, never rings).
    const auto pair = [&](usize a, usize b) {
        if (!ground(a) || !ground(b) || loose[a] == k_ground_fixed || loose[b] == k_ground_fixed ||
            (loose[a] != k_ground_loose && loose[b] != k_ground_loose)) {
            return;
        }
        float holds = is_wet(a) || is_wet(b) ? wet : dry;
        if (rest.size() == cells && std::isfinite(rest[a]) && std::isfinite(rest[b])) {
            holds = std::max(holds, std::abs(rest[a] - rest[b]));
        }
        const float over = std::abs(bed[a] - bed[b]) - holds;
        if (!(over > least)) {
            return;
        }
        const float give = 0.25f * share * over;
        const usize high = bed[a] > bed[b] ? a : b, low = high == a ? b : a;
        moved[high] -= give;
        moved[low] += give;
        loose[a] = loose[b] = k_ground_loose;
        volume += static_cast<double>(give);
    };
    for (u32 j = j0; j <= j1; ++j) {
        for (u32 i = i0; i <= i1; ++i) {
            const usize c = static_cast<usize>(j) * width + i;
            if (i < i1) {
                pair(c, c + 1);
            }
            if (j < j1) {
                pair(c, c + width);
            }
        }
    }
    if (volume > 0.0) {
        for (u32 j = j0; j <= j1; ++j) {
            for (u32 i = i0; i <= i1; ++i) {
                const usize c = static_cast<usize>(j) * width + i;
                bed[c] += moved[c];
            }
        }
    }
    return volume * static_cast<double>(spacing) * static_cast<double>(spacing);
}

} // namespace giant
