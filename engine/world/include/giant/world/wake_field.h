// The waves what moves in the water makes: rings from what falls in or bobs, the V of what wades, swims or
// sails (its own waves crossing it, Kelvin's 19.5 degrees either side), the wake standing below what stands in
// a current. Two squares of height samples round the view, the finer inside the coarser, each a real water
// surface: every wave runs at its own speed for its length (deep water: sqrt(g / k)), which a plain wave
// equation, all waves one speed, can't show, and which is what makes rings spread into trains and wakes a V.
//
// Each step the square is turned into its waves (a Fourier transform), each wave turned on by exactly how far
// it runs in the step (so any step holds, and nothing rings or blows up), carried with the current, dimmed a
// little, and turned back. What is in the water is a dent as deep as it stands in it: where it was, water runs
// back in; where it is now, it is pushed out. What falls in also opens a hole wider than itself, by its speed as
// it goes in, which closes again a quarter of a second on and sends the big rings out. One lying still in still
// water makes none.
//
// Lengths from two samples of the finer square up; about k_wake_split they pass from it to the coarser. Made on the
// CPU, off the frame (begin/finish), only while something moves in the water or waves are left.
#pragma once

#include "giant/core/jobs.h"
#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <span>
#include <utility>
#include <vector>

namespace giant::world {

inline constexpr u32 k_wake_size = 256; // samples a side
inline constexpr u32 k_wake_fields = 2;
inline constexpr std::array<float, k_wake_fields> k_wake_cells = {0.1f, 0.4f}; // metres a sample: 25.6 and 102.4 m squares
inline constexpr float k_wake_split = 1.1f; // metres a dent is smoothed over in the coarser square; the finer holds the rest
inline constexpr double k_wake_step = 1.0 / 60.0; // seconds
inline constexpr u32 k_wake_most_steps = 6;       // in one update (a longer frame: the waves lag)
inline constexpr usize k_wake_sources = 64;       // the nearest the view, at most
inline constexpr float k_wake_foam_life = 2.5f;   // seconds foam churned up fades over (to 1/e)

// Something in the water: an oval at the surface.
struct WakeSource {
    u64 key = 0;           // the same thing from update to update
    double x = 0.0;        // its middle
    double z = 0.0;
    float half_along = 0.0f; // metres, half its length along (sin yaw, cos yaw) and half its width across
    float half_across = 0.0f;
    float yaw = 0.0f;
    float depth = 0.0f; // metres it reaches under the surface
    float under = 0.0f; // metres its top lies under it (0: it stands out of it): the deeper, the less shows
    float fall = 0.0f;  // m/s it falls at: read as it goes in, for the hole it opens in the water (0: let in gently)
    // Lies as `o` does (whatever its fall, which moves no water once it is in).
    bool operator==(const WakeSource& o) const {
        return key == o.key && x == o.x && z == o.z && half_along == o.half_along && half_across == o.half_across && yaw == o.yaw &&
               depth == o.depth && under == o.under;
    }
};

class WakeField {
public:
    WakeField();
    // `steps` steps on (none: nothing is looked at), the squares round (x, z), the water running at current
    // (m/s). A source not among those given the last time went in now; one no longer given was taken out. (Those
    // given the first time, or the first after clear(), were in it all along.) Any number may be given: the
    // nearest k_wake_sources in reach of the squares are followed. Bad numbers: the source left out.
    void update(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps);
    // The same on `jobs`' threads, a square a job; between the two nothing else here may be called.
    void begin(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps,
               JobSystem& jobs);
    void finish(JobSystem& jobs);
    void clear();

    // Waves or foam are left to see.
    bool awake() const { return m_awake; }
    // Counts up as the squares change.
    u64 version() const { return m_version; }
    // Four half floats a sample and all its smaller levels after it (each half a side, to one sample): the
    // height's rise a metre along x and z, the foam (0 to 1), the height. Laid so sample (i, j) stands at every
    // place whose x is i and z is j samples on from a whole number of squares (a texture read wrapped).
    std::span<const u16> field(u32 square) const { return m_squares[square].out; }
    static float side(u32 square) { return k_wake_cells[square] * static_cast<float>(k_wake_size); }
    // The squares' middle (each no farther than one of its samples from it).
    double centre_x() const { return m_x; }
    double centre_z() const { return m_z; }
    // The height at a place, both squares' summed (metres; outside them 0). For tests.
    float height(double x, double z) const;

private:
    struct Square {
        std::vector<float> re, im;     // the height, and its partner a quarter turn on
        std::vector<float> turned;     // (scratch: a square turned over)
        std::vector<float> turn_re, turn_im; // a step's turn of each wave, in the order the transform leaves them
        std::vector<float> foam;       // in the water's own frame: a place less m_drift
        std::vector<u16> out;
        std::vector<float> levels;     // (scratch: what `out` is made from)
        long long low_x = 0, low_z = 0; // the first sample's place, in samples
        long long foam_x = 0, foam_z = 0; // and the foam's
        bool placed = false;
        float most = 0.0f;             // the highest wave and thickest foam left
        float most_foam = 0.0f;
    };
    struct Work {
        double x = 0.0, z = 0.0;
        double drift_x = 0.0, drift_z = 0.0; // the foam's
        float current_x = 0.0f, current_z = 0.0f;
        u32 steps = 0;
        double moved_in = 0.0; // seconds what is in the water took to get where it is (steps left out counted)
    };
    // The hole a thing opened as it fell in: opening and closing over `lasts` seconds, lying in the water.
    struct Hole {
        WakeSource by;
        float deep = 0.0f;  // metres, at its most
        float speed = 0.0f; // m/s it was opened at
        float reached = 0.0f; // metres down what opened it has been since (a hole is no deeper than its water)
        double age = 0.0, lasts = 0.0; // seconds
        float was = 0.0f, now = 0.0f; // metres deep before this update and after it
    };
    bool ready(double x, double z, float current_x, float current_z, std::span<const WakeSource> sources, u32 steps);
    void build(u32 square);
    void settle();

    std::array<Square, k_wake_fields> m_squares;
    std::vector<WakeSource> m_before; // by key
    std::vector<WakeSource> m_now;
    std::vector<WakeSource> m_known; // all given the last time, followed or not (by key)
    std::vector<WakeSource> m_given; // (kept: no allocation each update)
    std::vector<std::pair<double, u32>> m_ranked;
    std::vector<Hole> m_holes;
    bool m_first = true;
    std::vector<float> m_cos, m_sin; // a full circle in k_wake_size steps
    Work m_work;
    double m_x = 0.0, m_z = 0.0;
    double m_drift_x = 0.0, m_drift_z = 0.0;
    bool m_awake = false;
    bool m_building = false;
    u64 m_version = 0;
    WaitGroup m_making;
};

} // namespace giant::world
