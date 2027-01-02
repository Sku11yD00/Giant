// The sun's light on the high clouds (src/high_sun.h).
#include "high_sun.h"

#include "giant_test.h"

#include <cmath>
#include <numbers>

using namespace giant;
using namespace giant::render;

namespace {
std::array<float, 3> at(double degrees, double haze = 1.0) {
    return sun_transmittance(k_high_cloud_height, std::sin(degrees * std::numbers::pi / 180.0), haze);
}
} // namespace

GIANT_TEST("high sun: white over the air, redder the lower it stands, and gone once the earth is before it") {
    const auto noon = at(90.0), low = at(2.0), level = at(0.0), set = at(-2.0), gone = at(-4.0);
    // Straight up from 9 km there are 8000 e^(-9/8) = 2597 m of air as dense as the ground's: less than a tenth of the blue lost.
    GIANT_CHECK(std::abs(noon[2] - std::exp(-33.1e-6 * 2597.0)) < 0.02);
    GIANT_CHECK(noon[0] > noon[1] && noon[1] > noon[2]);
    // The ground's horizon from 9 km lies 3.05 degrees down: the clouds are lit until then, red last.
    for (usize c = 0; c < 3; ++c) GIANT_CHECK(noon[c] > low[c] && low[c] > level[c] && level[c] > set[c] && set[c] > 0.0f);
    GIANT_CHECK(set[2] / set[0] < 0.1f * noon[2] / noon[0]);
    GIANT_CHECK(gone[0] == 0.0f && gone[1] == 0.0f && gone[2] == 0.0f);
    // Haze lies under them: it takes from a set sun's light, which comes through it, not from noon's.
    GIANT_CHECK(at(90.0, 10.0)[1] > 0.999f * noon[1] && at(-2.5, 10.0)[0] < 0.9f * at(-2.5)[0]);
    // No step: a hundredth of a degree moves it by little all the way down.
    for (double d = 90.0; d > -3.0; d -= 0.01) {
        const auto a = at(d), b = at(d - 0.01);
        for (usize c = 0; c < 3; ++c) GIANT_CHECK(b[c] >= 0.0f && b[c] <= 1.0f && std::abs(a[c] - b[c]) < 0.01f);
    }
    for (const double haze : {0.0, 10.0}) {
        for (const float v : at(-90.0, haze)) GIANT_CHECK(v == 0.0f);
        for (const float v : at(0.0, haze)) GIANT_CHECK(std::isfinite(v));
    }
}
