#include "exposure.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace giant::render {

float exposure_bin_stops(u32 bin) {
    if (bin == 0) {
        return k_exposure_low;
    }
    const float width = (k_exposure_high - k_exposure_low) / static_cast<float>(k_exposure_bins - 1);
    return k_exposure_low + (static_cast<float>(std::min(bin, k_exposure_bins - 1)) - 0.5f) * width;
}

bool histogram_stops(std::span<const u32> bins, float low, float high, float& stops, float drop_below, float reference) {
    // Bin 0 (black: the unlit, shadows without ambient light, black
    // materials) is left out: it says nothing of how bright the rest is.
    if (bins.size() > 0) {
        bins = bins.subspan(1);
    }
    std::array<u32, k_exposure_bins> kept{};
    if (std::isfinite(drop_below) && drop_below > 0.0f && bins.size() <= kept.size()) {
        // The bins far under the reference's left out too (see exposure.h).
        double all = 0.0;
        for (const u32 b : bins) {
            all += b;
        }
        const double at = all * (std::isfinite(reference) ? std::clamp(reference, 0.0f, 1.0f) : 0.85f);
        double seen = 0.0;
        usize ref = bins.size();
        for (usize i = 0; i < bins.size(); ++i) {
            seen += bins[i];
            if (bins[i] != 0 && seen >= at) {
                ref = i;
                break;
            }
        }
        if (ref < bins.size()) {
            const float floor_stops = exposure_bin_stops(static_cast<u32>(ref + 1)) - drop_below;
            for (usize i = 0; i < bins.size(); ++i) {
                kept[i] = exposure_bin_stops(static_cast<u32>(i + 1)) < floor_stops ? 0u : bins[i];
            }
            bins = std::span<const u32>(kept.data(), bins.size());
        }
    }
    double total = 0.0;
    for (const u32 b : bins) {
        total += b;
    }
    if (!(total > 0.0)) {
        return false;
    }
    low = std::isfinite(low) ? std::clamp(low, 0.0f, 1.0f) : 0.0f;
    high = std::isfinite(high) ? std::clamp(high, low, 1.0f) : 1.0f;
    const double from = total * low;
    const double to = total * high;
    double sum = 0.0;
    double weight = 0.0;
    double before = 0.0;
    for (usize i = 0; i < bins.size(); ++i) {
        const double after = before + bins[i];
        const double inside = std::min(after, to) - std::max(before, from);
        if (inside > 0.0) {
            sum += inside * exposure_bin_stops(static_cast<u32>(i + 1));
            weight += inside;
        }
        before = after;
    }
    if (!(weight > 0.0)) {
        // An empty slice (low == high): the bin it falls in.
        before = 0.0;
        for (usize i = 0; i < bins.size(); ++i) {
            before += bins[i];
            if (bins[i] != 0 && before >= from) {
                stops = exposure_bin_stops(static_cast<u32>(i + 1));
                return true;
            }
        }
        return false;
    }
    stops = static_cast<float>(sum / weight);
    return true;
}

float bright_part_kept(float scene_stops, float bright_stops, float outside, float sun_height) {
    if (!std::isfinite(scene_stops) || !std::isfinite(bright_stops) || !std::isfinite(outside) || !std::isfinite(sun_height)) {
        return scene_stops;
    }
    const float over = bright_stops - scene_stops - k_bright_over;
    if (!(over > 0.0f)) return scene_stops;
    const auto smooth = [](float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    const float daylight = smooth((bright_stops - outside) / k_bright_under + 1.0f);
    const float day = smooth((sun_height - 0.1f) / 0.25f);
    return scene_stops + std::min(over, k_bright_most) * daylight * day;
}

float exposure_lifted(float target, float lift, float max_stops) {
    if (!std::isfinite(target) || !std::isfinite(lift) || lift <= 0.0f) return target;
    const float hi = std::isfinite(max_stops) ? max_stops : 16.0f;
    return std::max(target, std::min(target + lift, hi));
}

float exposure_target(float scene_stops, float compensation, float min_stops, float max_stops, float dark_stops,
                      float outside_stops) {
    const float lo = std::isfinite(min_stops) ? min_stops : -16.0f;
    const float hi = std::isfinite(max_stops) ? std::max(max_stops, lo) : std::max(16.0f, lo);
    const float c = std::isfinite(compensation) ? compensation : 0.0f;
    const float s = std::isfinite(scene_stops) ? scene_stops : 0.0f;
    const float asked = std::log2(k_middle_grey) - s + c;
    const float limited = std::clamp(asked, lo, hi);
    if (asked > hi && std::isfinite(dark_stops) && dark_stops >= 0.0f) {
        float most = k_exposure_most;
        if (std::isfinite(outside_stops)) {
            // (At most what lifts open ground to dark_stops under middle grey, and as much on as the limit gives.)
            const float outside = std::log2(k_middle_grey) - outside_stops + c;
            most = std::min(most, std::max(hi, outside - dark_stops + std::max(hi, 0.0f)));
        }
        return std::clamp(asked - dark_stops, limited, std::max(most, limited));
    }
    return limited;
}

float outside_stops(const Vec3& sun_direction, const Vec3& sun_light, const Vec3& sky_light) {
    const auto luma = [](const Vec3& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
    const float sun = luma(sun_light) * std::max(sun_direction.y, 0.0f) * (k_outside_cloud / 3.14159265f);
    // (A low sun's sky lights the ground far less than sky_light says, down to an eighth at the horizon.)
    const float up = std::clamp((sun_direction.y - 0.1f) / 0.25f, 0.0f, 1.0f);
    const float high = k_outside_low + (1.0f - k_outside_low) * up * up * (3.0f - 2.0f * up);
    const float light = 0.2f * high * (std::max(sun, 0.0f) + std::max(luma(sky_light), 0.0f));
    return std::isfinite(light) && light > 0.0f ? std::log2(light) : -std::numeric_limits<float>::infinity();
}

float ease_exposure(float current, float target, float up, float down, float seconds) {
    if (!std::isfinite(target)) {
        return current;
    }
    if (!std::isfinite(current)) {
        return target;
    }
    const float t = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, 1.0f) : 0.0f;
    const float rise = std::isfinite(up) ? std::max(up, 0.0f) * t : 0.0f;
    const float fall = std::isfinite(down) ? std::max(down, 0.0f) * t : 0.0f;
    return current + std::clamp(target - current, -fall, rise);
}

float flash_seen(float flash, float exposure) {
    if (!std::isfinite(flash) || flash <= 0.0f) return 0.0f;
    const float e = std::isfinite(exposure) && exposure > 1e-6f ? exposure : 1.0f;
    return std::min({flash, k_flash_most / e, 16.0f});
}

float glare_seen(float exposure) {
    if (!std::isfinite(exposure) || exposure <= 1.0f) return 1.0f;
    return 1.0f / exposure;
}

} // namespace giant::render
