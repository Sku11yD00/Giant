#include <limits>
// Auto exposure's arithmetic (src/exposure.h): the histogram's middle in
// stops, the exposure that brings it to middle grey, and the easing.
#include "exposure.h"
#include "giant_test.h"

#include <array>
#include <cmath>

using namespace giant;
using namespace giant::render;

GIANT_TEST("exposure: the histogram's middle is the brightness of the bins it falls in") {
    std::array<u32, k_exposure_bins> bins{};
    float stops = 123.0f;
    GIANT_CHECK(!histogram_stops(bins, 0.1f, 0.9f, stops)); // nothing counted
    GIANT_CHECK(stops == 123.0f);
    bins[20] = 1000;
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(20)) < 1e-4f);
    // Bins are even in stops from k_exposure_low; bin 0 stands for black.
    const float width = (k_exposure_high - k_exposure_low) / static_cast<float>(k_exposure_bins - 1);
    GIANT_CHECK(exposure_bin_stops(0) == k_exposure_low);
    GIANT_CHECK(std::abs(exposure_bin_stops(1) - (k_exposure_low + 0.5f * width)) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_bin_stops(k_exposure_bins - 1) - (k_exposure_high - 0.5f * width)) < 1e-4f);
    // Half the pixels in each of two bins: the average between them.
    bins[40] = 1000;
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops));
    GIANT_CHECK(std::abs(stops - 0.5f * (exposure_bin_stops(20) + exposure_bin_stops(40))) < 1e-3f);
}

GIANT_TEST("exposure: the darkest and brightest tenth are left out") {
    std::array<u32, k_exposure_bins> bins{};
    bins[1] = 100;   // a tenth near black
    bins[30] = 800;  // the middle
    bins[63] = 100;  // a tenth blazing (the sun)
    float stops = 0.0f;
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(30)) < 1e-3f);
    // Taken whole, they pull it.
    GIANT_CHECK(histogram_stops(bins, 0.0f, 1.0f, stops));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(30)) > 0.1f);
    // Nonsense fractions are kept sane; an empty slice gives its bin.
    GIANT_CHECK(histogram_stops(bins, std::nanf(""), 2.0f, stops));
    GIANT_CHECK(std::isfinite(stops));
    GIANT_CHECK(histogram_stops(bins, 0.5f, 0.5f, stops));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(30)) < 1e-3f);
}

GIANT_TEST("exposure: black pixels do not count; all black holds the exposure") {
    std::array<u32, k_exposure_bins> bins{};
    bins[0] = 3000; // most of the screen black (shadow, no ambient)
    float stops = 0.0f;
    GIANT_CHECK(!histogram_stops(bins, 0.1f, 0.9f, stops));
    bins[30] = 100; // the sunlit rest
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(30)) < 1e-3f);
}

GIANT_TEST("exposure: the target brings the scene to middle grey, compensated, within its limits") {
    // A scene at middle grey needs no change; one a stop brighter, a stop less.
    GIANT_CHECK(std::abs(exposure_target(std::log2(k_middle_grey), 0.0f, -16.0f, 16.0f, -1.0f)) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(std::log2(k_middle_grey) + 1.0f, 0.0f, -16.0f, 16.0f, -1.0f) + 1.0f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(std::log2(k_middle_grey), 1.5f, -16.0f, 16.0f, -1.0f) - 1.5f) < 1e-5f);
    // A lift (snow): whole under the limit, none past it, none for a view the limit holds back.
    GIANT_CHECK(std::abs(exposure_lifted(0.0f, 1.0f, 3.6f) - 1.0f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_lifted(3.0f, 1.0f, 3.6f) - 3.6f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_lifted(4.2f, 1.0f, 3.6f) - 4.2f) < 1e-5f);
    GIANT_CHECK(exposure_lifted(0.5f, -1.0f, 3.6f) == 0.5f);
    GIANT_CHECK(exposure_lifted(0.5f, std::numeric_limits<float>::quiet_NaN(), 3.6f) == 0.5f);
    GIANT_CHECK(exposure_lifted(0.5f, 1.0f, std::numeric_limits<float>::quiet_NaN()) == 1.5f);
    // A black scene is not brightened past the limit, nor the sun darkened.
    GIANT_CHECK(exposure_target(-40.0f, 0.0f, -4.0f, 6.0f, -1.0f) == 6.0f);
    GIANT_CHECK(exposure_target(40.0f, 0.0f, -4.0f, 6.0f, -1.0f) == -4.0f);
    GIANT_CHECK(std::isfinite(exposure_target(std::nanf(""), std::nanf(""), std::nanf(""), std::nanf(""), std::nanf(""))));
    GIANT_CHECK(exposure_target(0.0f, 0.0f, 3.0f, 1.0f, -1.0f) == 3.0f); // max under min: min wins
    // A dark place is brightened to the limit and left dark; one that asks for far more than the
    // limit is left only so dark (a wood's shade 5.7 stops under day, a moonless night 10.7).
    const float day = std::log2(k_middle_grey);
    GIANT_CHECK(std::abs(exposure_target(day - 3.0f, 0.0f, -16.0f, 3.6f, 2.5f) - 3.0f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(day - 5.7f, 0.0f, -16.0f, 3.6f, 2.5f) - 3.6f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(day - 6.1f, 0.0f, -16.0f, 3.6f, 2.5f) - 3.6f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(day - 10.7f, 0.0f, -16.0f, 3.6f, 2.5f) - 8.2f) < 1e-4f);
    GIANT_CHECK(std::abs(exposure_target(day - 10.7f, 0.0f, -16.0f, 3.6f, -1.0f) - 3.6f) < 1e-5f);
    GIANT_CHECK(std::abs(exposure_target(day - 10.7f, 0.0f, -16.0f, 3.6f, std::nanf("")) - 3.6f) < 1e-5f);
    GIANT_CHECK(exposure_target(-60.0f, 0.0f, -16.0f, 3.6f, 0.0f) == k_exposure_most);
    GIANT_CHECK(exposure_target(40.0f, 0.0f, -4.0f, 6.0f, 2.5f) == -4.0f); // (bright scenes: as without)
}

GIANT_TEST("exposure: a dark place is lifted past the limit only as far as the dark outside asks") {
    const float day = std::log2(k_middle_grey);
    const float none = -std::numeric_limits<float>::infinity();
    // An unlit tunnel, 9 stops under the day outside: held at the limit by day, black to eyes used to it.
    GIANT_CHECK(std::abs(exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, day - 0.5f) - 3.6f) < 1e-4f);
    // The same light by a moonless night: lifted as without knowing the outside, and so is the land.
    GIANT_CHECK(std::abs(exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, day - 10.7f) - 6.5f) < 1e-4f);
    GIANT_CHECK(std::abs(exposure_target(day - 10.7f, 0.0f, -16.0f, 3.6f, 2.5f, day - 10.7f) - 8.2f) < 1e-4f);
    // A place far darker still that night: as far as that night's land is and the limit more, no further.
    GIANT_CHECK(std::abs(exposure_target(day - 20.0f, 0.0f, -16.0f, 3.6f, 2.5f, day - 10.7f) - 11.8f) < 1e-4f);
    // Nothing known of the outside, or no light there at all: as before.
    GIANT_CHECK(exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, none) == exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f));
    GIANT_CHECK(exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, std::nanf("")) == exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f));
    // From dusk to night the place comes up without a step.
    float before = exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, day);
    for (float dusk = 0.0f; dusk <= 11.0f; dusk += 0.1f) {
        const float now = exposure_target(day - 9.0f, 0.0f, -16.0f, 3.6f, 2.5f, day - dusk);
        GIANT_CHECK(now >= before - 1e-4f && now - before < 0.11f);
        before = now;
    }
}

GIANT_TEST("exposure: the brightness outside follows the sun and the sky") {
    const float noon = outside_stops({0.0f, 0.77f, 0.64f}, {3.0f, 3.0f, 3.0f}, {0.2f, 0.3f, 0.5f});
    GIANT_CHECK(noon > -5.0f && noon < -2.5f); // (under the measured -2.57: the sun as through cloud)
    // A sun under the horizon gives nothing, however strong; half the light is a stop.
    GIANT_CHECK(outside_stops({0.0f, -0.5f, 0.8f}, {9.0f, 9.0f, 9.0f}, {}) == -std::numeric_limits<float>::infinity());
    GIANT_CHECK(std::abs(outside_stops({0.0f, 0.77f, 0.64f}, {1.5f, 1.5f, 1.5f}, {0.1f, 0.15f, 0.25f}) - (noon - 1.0f)) < 1e-4f);
    // A sun on the horizon: the ground is lit far less than sky_light says.
    GIANT_CHECK(outside_stops({1.0f, 0.0f, 0.0f}, {}, {0.2f, 0.3f, 0.5f}) < outside_stops({0.0f, 1.0f, 0.0f}, {}, {0.2f, 0.3f, 0.5f}) - 2.5f);
    GIANT_CHECK(!std::isfinite(outside_stops({}, {std::nanf(""), 0.0f, 0.0f}, {})));
}

GIANT_TEST("exposure: easing moves at most the speed given, faster brightening than darkening") {
    GIANT_CHECK(std::abs(ease_exposure(0.0f, 10.0f, 3.0f, 1.0f, 0.5f) - 1.5f) < 1e-5f);
    GIANT_CHECK(std::abs(ease_exposure(0.0f, -10.0f, 3.0f, 1.0f, 0.5f) + 0.5f) < 1e-5f);
    GIANT_CHECK(ease_exposure(0.0f, 0.2f, 3.0f, 1.0f, 0.5f) == 0.2f); // arrives, no overshoot
    GIANT_CHECK(ease_exposure(2.0f, 5.0f, 3.0f, 1.0f, 0.0f) == 2.0f); // no time: held
    GIANT_CHECK(std::abs(ease_exposure(0.0f, 10.0f, 3.0f, 1.0f, 30.0f) - 3.0f) < 1e-5f); // at most a second counts
    GIANT_CHECK(ease_exposure(1.0f, std::nanf(""), 3.0f, 1.0f, 0.5f) == 1.0f);
    GIANT_CHECK(ease_exposure(std::nanf(""), 4.0f, 3.0f, 1.0f, 0.5f) == 4.0f);
    GIANT_CHECK(ease_exposure(0.0f, 10.0f, std::nanf(""), -1.0f, std::nanf("")) == 0.0f);
}

GIANT_TEST("exposure: by day, the black of space far under the lit planet is not metered") {
    std::array<u32, k_exposure_bins> bins{};
    bins[10] = 600; // space: most of the view, about 13 stops under the planet
    bins[45] = 400; // the lit planet and its limb
    float stops = 0.0f;
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops));
    const float both = stops;
    GIANT_CHECK(both < exposure_bin_stops(40)); // metered with space: the planet burns
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops, 9.0f));
    GIANT_CHECK(std::abs(stops - exposure_bin_stops(45)) < 1e-3f);
    // A view whose dark is within 9 stops of its bright part is metered as it was.
    std::array<u32, k_exposure_bins> day{};
    day[30] = 500; // shade
    day[45] = 500; // sunlit
    float plain = 0.0f;
    GIANT_CHECK(histogram_stops(day, 0.1f, 0.9f, plain));
    GIANT_CHECK(histogram_stops(day, 0.1f, 0.9f, stops, 9.0f));
    GIANT_CHECK(std::abs(stops - plain) < 1e-4f);
    // Nonsense is kept sane: no drop, or a reference out of range.
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops, std::nanf("")));
    GIANT_CHECK(std::abs(stops - both) < 1e-4f);
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, stops, 9.0f, 7.0f));
    GIANT_CHECK(std::isfinite(stops));
}

GIANT_TEST("exposure: lightning is capped by the exposure, the land's flash and a bolt's glare alike") {
    // By day (a low exposure) a flash is what it is; at night it lights a white surface to 0.2 at most.
    GIANT_CHECK(flash_seen(0.06f, 0.25f) == 0.06f);
    GIANT_CHECK(std::abs(flash_seen(0.06f, 12.0f) * 12.0f - k_flash_most) < 1e-5f);
    GIANT_CHECK(std::abs(flash_seen(1e9f, 1.0f) - k_flash_most) < 1e-6f);
    GIANT_CHECK(flash_seen(1e9f, 1e-9f) <= 16.0f); // (an exposure of nothing: still a number)
    GIANT_CHECK(flash_seen(0.0f, 1.0f) == 0.0f && flash_seen(-1.0f, 1.0f) == 0.0f);
    GIANT_CHECK(flash_seen(std::nanf(""), 1.0f) == 0.0f && flash_seen(0.06f, std::nanf("")) == 0.06f);
    // A bolt or a lit cloud: whole up to exposure 1, then as bright on the screen as there.
    GIANT_CHECK(glare_seen(0.2f) == 1.0f && glare_seen(1.0f) == 1.0f);
    GIANT_CHECK(std::abs(glare_seen(8.0f) * 8.0f - 1.0f) < 1e-6f && std::abs(glare_seen(274.0f) * 274.0f - 1.0f) < 1e-5f);
    GIANT_CHECK(glare_seen(std::nanf("")) == 1.0f && glare_seen(0.0f) == 1.0f);
}

GIANT_TEST("exposure: a daylit bright part is kept from burning, a window's or a lamp's is not") {
    const float out = -3.5f; // open ground in this light
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // Nothing brighter than a stop over the mean: as metered.
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, -3.0f, out, 0.8f), -3.0f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, -2.0f, out, 0.8f), -3.0f, 1e-4f);
    // A wood: sunlit ground 2 and 2.6 stops over the mean is brought to one stop over, whatever the mean.
    GIANT_CHECK_NEAR(bright_part_kept(-4.2f, -2.2f, out, 0.8f), -3.2f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-4.7f, -2.1f, out, 0.8f), -3.1f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-5.0f, -2.1f, out, 0.8f), -3.1f, 1e-4f);
    // Never by more than k_bright_most (a dense wood).
    GIANT_CHECK_NEAR(bright_part_kept(-6.0f, -2.0f, out, 0.8f), -6.0f + k_bright_most, 1e-4f);
    // A room by day: the wall by the window and a lamp's pool are far under the open, and the room stays.
    GIANT_CHECK_NEAR(bright_part_kept(-8.3f, -5.4f, out, 0.8f), -8.3f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-6.5f, -5.0f, out, 0.8f), -6.5f, 1e-4f);
    // Between: by halves at the middle of the fade.
    GIANT_CHECK_NEAR(bright_part_kept(-6.0f, out - 0.5f * k_bright_under, out, 0.8f), -6.0f + 0.5f * (out - 0.5f * k_bright_under + 6.0f - k_bright_over), 1e-4f);
    // A low sun: none at dusk, in full from a sun well up.
    GIANT_CHECK_NEAR(bright_part_kept(-4.2f, -2.2f, out, 0.1f), -4.2f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-4.2f, -2.2f, out, 0.0f), -4.2f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-4.2f, -2.2f, out, 0.35f), -3.2f, 1e-4f);
    // It only ever lowers the exposure, never by more than the most, and steadily: more the brighter the bright
    // part, the darker the mean and the higher the sun; and it never steps.
    for (float scene = -9.0f; scene <= 0.0f; scene += 0.37f) {
        float last = scene;
        for (int i = 0; i <= 240; ++i) {
            const float b = scene - 1.0f + 0.05f * static_cast<float>(i);
            const float kept = bright_part_kept(scene, b, out, 0.8f);
            GIANT_CHECK(kept >= last - 1e-5f && kept <= last + 0.25f);
            GIANT_CHECK(kept >= scene && kept <= scene + k_bright_most + 1e-5f);
            GIANT_CHECK(bright_part_kept(scene, b, out, 0.2f) <= kept + 1e-5f);
            GIANT_CHECK(bright_part_kept(scene - 0.1f, b, out, 0.8f) <= kept + 1e-5f);
            // (The exposure it gives is never over the one without it.)
            GIANT_CHECK(exposure_target(kept, 0.0f, -16.0f, 3.6f, 2.5f, out) <= exposure_target(scene, 0.0f, -16.0f, 3.6f, 2.5f, out) + 1e-5f);
            last = kept;
        }
    }
    // No reading (by night, or nothing counted), no light outside: as metered.
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, nan, out, 0.8f), -3.0f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, -1.0f, -std::numeric_limits<float>::infinity(), 0.8f), -3.0f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, std::numeric_limits<float>::infinity(), out, 0.8f), -3.0f, 1e-4f);
    GIANT_CHECK_NEAR(bright_part_kept(-3.0f, -1.0f, out, nan), -3.0f, 1e-4f);
    GIANT_CHECK(std::isnan(bright_part_kept(nan, -1.0f, out, 0.8f)));
    // The bright part of a wood's two heaps of pixels is the sunlit heap; of one heap, the heap.
    std::array<u32, k_exposure_bins> bins{};
    bins[25] = 700; // shade
    bins[37] = 300; // sunlit ground
    float scene = 0.0f;
    float bright = 0.0f;
    GIANT_CHECK(histogram_stops(bins, 0.1f, 0.9f, scene, 9.0f) && histogram_stops(bins, k_bright_low, k_bright_high, bright, 9.0f));
    GIANT_CHECK_NEAR(bright, exposure_bin_stops(37), 1e-4f);
    GIANT_CHECK(scene < exposure_bin_stops(37) - 2.0f && scene > exposure_bin_stops(25));
    // Sunlit ground filling a twelfth of the view is still most of the bright part.
    bins[25] = 920;
    bins[37] = 80;
    GIANT_CHECK(histogram_stops(bins, k_bright_low, k_bright_high, bright, 9.0f));
    GIANT_CHECK(bright > exposure_bin_stops(25) + 0.7f * (exposure_bin_stops(37) - exposure_bin_stops(25)));
    bins[37] = 0;
    GIANT_CHECK(histogram_stops(bins, k_bright_low, k_bright_high, bright, 9.0f));
    GIANT_CHECK_NEAR(bright, exposure_bin_stops(25), 1e-4f);
}
