// The sea's chop: the thousands of shorter waves the wind raises under the
// swell's few long ones (water.h's Swell), worked out the way oceans are in
// films and games (Tessendorf 2001): a wind sea's spectrum sampled on a grid
// of wave numbers, each wave turned by its own speed, the surface built from
// them by an inverse Fourier transform. Three squares of k_chop_size samples
// that repeat (cascades), each for its own band of wave lengths, so the eye
// finds little repeat and the detail runs from tens of metres down to a few
// centimetres. Every wave also moves the water sideways toward its crest
// (the circles water moves in), which pinches crests and flattens troughs:
// where it would fold the surface over itself the water breaks (whitecaps).
//
// The spectrum is a fully grown sea's (Pierson-Moskowitz) under the wind,
// its waves spread about the wind's direction, less the long waves the
// swell already draws. The same wind and seconds give the same surface, on
// every machine's own floating point to within rounding.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"

#include <algorithm>
#include <array>
#include <complex>
#include <span>
#include <vector>

namespace giant::world {

inline constexpr u32 k_chop_cascades = 3;
inline constexpr u32 k_chop_size = 128; // samples a side (a power of two)
// Metres a side each cascade repeats over (no two a whole multiple of each
// other), and the wave lengths it holds: from its `longest` down to four of
// its samples, where the next takes over.
inline constexpr std::array<float, k_chop_cascades> k_chop_tiles{97.0f, 17.0f, 3.1f};
inline constexpr float k_chop_longest = 26.0f; // metres: the first cascade's longest waves (longer: the swell's)
inline constexpr float k_chop_pinch = 1.0f;    // how far the water moves sideways, of the circles' full radius
// Whitecaps: a cascade's surface drawn together to under `fold` of its still area breaks (all foam
// k_chop_fold_soft further). The fold rises with the wind, 0.70 + 0.006 a m/s (to 0.86), so a breeze leaves
// the sea dark, a fresh wind about a two-hundredth of it white, a gale (20 m/s) about a fifteenth and a storm a quarter.
// (The cascades are as steep in any wind over a breeze, so the fold alone makes the wind's difference.).
// The longest cascade's waves break, and the next's a little; ripples do not.
inline constexpr float k_chop_fold_calm = 0.70f;
inline constexpr float k_chop_fold_wind = 0.006f;
inline constexpr float k_chop_fold_most = 0.86f;
inline constexpr float k_chop_fold_soft = 0.06f;
inline constexpr double k_chop_foam_life = 5.0; // seconds foam takes to fade to about a third
inline constexpr double k_chop_ease = 8.0;     // seconds the chop takes to come most of the way to a new wind

// One cascade's surface at one moment, k_chop_size squared samples, row by
// row (z), four numbers a sample.
//   move: metres the water there is moved along x, up, along z, and the foam lying there (0 to 1): laid
//         where this cascade's waves draw the surface together to under the wind's fold of its still area
//         (they fold and break), then fading over k_chop_foam_life seconds where it was left.
//   lean: the height's rise a metre along x and along z, how far x's move grows a metre along x plus
//         z's along z (under 0 where the surface is pinched), and how steep the cascade is over all
//         (the root mean square of its slopes, the same number in every sample).
struct ChopField {
    std::vector<float> move;
    std::vector<float> lean;
    float tile = 0.0f; // metres a side
};

// The radix-2 transform the chop is built with: `data` (size * size, row by
// row) to its inverse discrete Fourier transform, not divided by anything:
// out[z][x] = sum over (j, i) of in[j][i] e^(+2 pi i (i x + j z) / size).
// `size` a power of two, at least 2.
void chop_transform(std::span<std::complex<float>> data, u32 size);

// Ripples for water that is not a wind sea (lakes, ponds, rivers): the slopes of the chop's two finer
// cascades (index 0: k_chop_tiles[1], 1: k_chop_tiles[2]) under a k_ripple_wind wind, made once, two seas
// from winds at right angles laid over each other so they run no one way. Four floats a sample as a field's
// `lean`: the rise a metre along x, along z, 0, and their root mean square (the same in every sample:
// whoever reads them scales them to the ripples wanted). The same every time.
inline constexpr u32 k_ripple_fields = 2;
inline constexpr float k_ripple_wind = 6.0f;
std::array<ChopField, k_ripple_fields> chop_ripples();

class Chop {
public:
    Chop();
    // The surface at `seconds` (the water's clock) under wind `velocity`
    // (m/s, its level part): the wind eases in over k_chop_ease, each wave's
    // height following it while its phase only ever moves by its own speed,
    // so nothing jumps. A bad number: as it was.
    // The same seconds again: nothing is made and the version stands.
    void update(const Vec3& velocity, double seconds);
    // The same, made on `jobs`' threads: begin() starts it (a cascade a job) and comes straight back;
    // finish() waits for what is left. Between the two nothing else of the chop may be called.
    void begin(const Vec3& velocity, double seconds, JobSystem& jobs);
    void finish(JobSystem& jobs);
    const ChopField& field(u32 cascade) const { return m_fields[cascade]; }
    // Counts up whenever the fields change.
    u64 version() const { return m_version; }
    // The wind the spectrum stands at now (eased).
    Vec3 wind() const { return {m_wind_x, 0.0f, m_wind_z}; }
    // The chop's height over the still level at (x, z), metres: the three
    // cascades summed, each read between its samples, where the water there
    // came to rest ignored (as the renderer's lookup for what is under it).
    float height(double x, double z) const;
    // How rough it is: the standard deviation of its height (metres).
    float roughness() const { return m_rough; }
    // How steep a cascade is: the root mean square of its slopes.
    float steepness(u32 cascade) const { return m_steep[cascade]; }
    // The most foam lying anywhere in the fields (0 to 1): it outlasts the wind that laid it.
    float foam() const { return std::max({m_foam[0], m_foam[1], m_foam[2]}); }

private:
    bool ready(const Vec3& velocity, double seconds, double& passed);
    void spectrum();
    void build(u32 cascade, double seconds, double passed);

    std::array<std::vector<std::complex<float>>, k_chop_cascades> m_seed;  // each wave's fixed random part
    std::array<std::vector<std::complex<float>>, k_chop_cascades> m_start; // its height at 0 seconds
    std::array<std::vector<float>, k_chop_cascades> m_turn;                // radians a second it turns by
    std::array<std::vector<u32>, k_chop_cascades> m_waves;                 // the samples of its band (the rest stay 0)
    std::array<std::vector<std::complex<float>>, k_chop_cascades> m_work;
    std::array<std::vector<std::complex<float>>, k_chop_cascades> m_work2;
    std::array<ChopField, k_chop_cascades> m_fields;
    float m_wind_x = 0.0f;
    float m_wind_z = 0.0f;
    float m_spectrum_x = 0.0f; // the wind m_start was made for
    float m_spectrum_z = 0.0f;
    float m_rough = 0.0f;
    float m_fold = 0.0f; // the fold at the wind the spectrum stands at
    std::array<float, k_chop_cascades> m_foam{};  // each cascade's most foam, by its last build
    std::array<float, k_chop_cascades> m_steep{}; // each cascade's slopes' root mean square, by the spectrum
    double m_seconds = 0.0;
    bool m_started = false;
    u64 m_version = 0;
    WaitGroup m_making;
};

} // namespace giant::world
