// A sea's breakers throw up spray (water realism: the current water): where
// a wave's lip lands on the water ahead of it, a veil of fine spray and drops are
// thrown up and on toward the shore, made by itself from the sea and the
// ground under it, nothing placed by hand.
//
// The breakers are drawn by water.slang's `breaking` from the bed under the
// sea: crests lie along the bed's contours, a depth of `spacing` apart, and
// run in (render::water_breakers gives the same numbers here). A lip lands
// where its crest's water is about `lands` of the breaking depth deep, over
// a bed that shelves enough for the wave to stand up (k_shelving; over a
// flatter bed waves spill and throw nothing). Each frame a few places round
// the camera are tried (k_tries a second, evenly over the ground); one in that
// band of depths with a crest on it now gives a burst. The crests' wavering
// (a few centimetres of depth, by a noise the shader alone has) is not
// followed: the spray is born within a few tenths of a second of the lip.
// None where the shader throws no lip: where the sea's triangles are too
// coarse for the wave (far off, sooner over a steep bed).
//
// Within k_reach of the camera, on the game clock (paused: none),
// deterministic (each from a hash of a count), within the water's share of
// the particles' births (add_burst, Share::water).
#pragma once

#include "effects_state.h"

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/render/renderer.h"

#include <functional>
#include <optional>

namespace giant::editor {

class WaterSurf {
public:
    static constexpr double k_reach = 60.0;     // metres from the camera (past it the sea's mesh carries no lip)
    // (2,400 a second gave a handful of bursts a second along a whole beach, a few stray puffs: PC water_ocean7.)
    static constexpr double k_tries = 9600.0;   // places tried a second
    static constexpr u32 k_most_tries = 320;    // a frame
    static constexpr double k_shelving = 0.02;  // metres a metre the bed rises, at least (water.slang: a wave 40 m long)
    static constexpr double k_steep = 0.5;      // and at most (an edge: no surf)
    static constexpr double k_band = 0.3;       // of the breaking depth: a lip lands on water from WaterBreakers::lands of it deep to this much deeper
    static constexpr double k_coarse = 0.2;     // water.slang's `coarse`: no lip where the sea's triangles are this much of a wave
    static constexpr double k_room[5] = {10.5, 20.0, 32.5, 48.0, 66.0}; // metres out to sea looked at for ground a wave could not have come over (water.slang's k_breaker_room)
    static constexpr double k_shore = 24.0;     // metres either way, and twice that, the shore as a whole is looked at (water.slang's k_breaker_shore)
    static constexpr double k_turn = 0.55;      // the cosine between it and the bed's own rise here, at least (the middle of k_breaker_turn)
    static constexpr double k_steepest = 0.14;  // a wave's height of its length, at most (water.slang's k_breaker_steep)
    static constexpr double k_lean = 0.081;     // of a wave: how far on the crest is pushed (k_breaker_lean x k_breaker_width)
    static constexpr double k_throw = 1.6;      // heights the lip is thrown on past it (k_lip_throw)
    static constexpr double k_crest = 0.06;     // of a wave: this near a crest
    static constexpr double k_least = 0.25;     // metres a breaker stands, at least, to throw spray

    using Ground = std::function<std::optional<double>(double x, double z)>;

    struct Stats {
        u32 tried = 0;  // places this frame
        u32 bursts = 0; // given
        u32 spray = 0;  // particles given
        u32 cut = 0;    // left out by the budgets
        u64 given = 0;  // bursts given since the start (a frame's are few: most frames none)
    };

    // `level`: the sea's still level. `breakers`: as drawn (render::water_breakers; depth 0: none).
    // `seconds` of the game clock (0: paused, none).
    void update(EffectsState& effects, const Ground& ground, double level, const render::WaterBreakers& breakers,
                const DVec3& camera, double seconds);
    const Stats& stats() const { return m_stats; }

private:
    double m_carry = 0.0;
    u64 m_count = 0;
    Stats m_stats;
};

} // namespace giant::editor
