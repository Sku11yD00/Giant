// What comes out of the water drips a while (WetThings knows what is wet):
// drops run off it and fall, many at first and fewer by the second, and it
// leaves wet marks on what it stands on: a person walking a trail of wet
// footprints that thin out, one standing still a patch that spreads under
// them, a crate the same. The marks are wet decals (render::Decal::patch) and dry by themselves.
//
// Bounded: the k_most_things nearest the eye within k_reach metres drip, one
// spawned effect each a frame at most; k_most_marks marks are kept, the
// oldest go; a ray down a mark laid, none otherwise.
//
// View state: not undone, not saved; stopping the simulation dries it all.
#pragma once

#include "wet_things.h"

#include "giant/core/types.h"
#include "giant/render/renderer.h"
#include "giant/render/wet_soles.h"
#include "giant/sim/physics.h"

#include <array>
#include <deque>
#include <functional>
#include <unordered_map>
#include <vector>

namespace giant::editor {

class WaterDrips {
public:
    static constexpr usize k_most_things = 16;
    static constexpr usize k_most_marks = 128;
    static constexpr double k_reach = 40.0;       // metres from the eye to the nearest of a person (a giant: times its size)
    static constexpr double k_drip_seconds = 40.0; // out of the water, till no more falls
    static constexpr double k_mark_seconds = 60.0; // a soaked mark, till dry
    static constexpr double k_stride = 0.7;        // metres between a person's prints

    bool on = true;
    // What people's prints look like, and their pictures (main: made once as the renderer starts; none: a plain sole's
    // outline).
    render::WetSole sole = render::WetSole::shoe;
    std::array<render::TextureId, render::k_wet_soles> pictures{render::k_no_texture, render::k_no_texture, render::k_no_texture};

    // A few drops let go at `at` by something `size` times a person's (1 at least).
    using Drop = std::function<void(const DVec3& at, float size)>;
    // `seconds` of the game (0: nothing).
    void update(const sim::PhysicsWorld& physics, const WetThings& wet, const DVec3& eye, double seconds, const Drop& drop);
    // `who` is told of step by step (below), so its wet prints lie where its feet come down, as its footprints
    // do; none (k_no_character): everyone leaves one each k_stride they walk.
    void steps_of(sim::CharacterId who) { m_stepper = who; }
    // Its foot, `length` metres long, came down at `at`, pointing along `way`: a wet print there at the next
    // update, if it is wet.
    void step(const DVec3& at, const Vec3& way, double length, bool left);
    // The marks on the ground, oldest first (to the frame's decals).
    void decals(std::vector<render::Decal>& out) const;
    void clear();

    usize marks() const { return m_marks.size(); }
    usize dripping() const { return m_runs.size(); }
    u64 drops() const { return m_drops; } // let go, ever (each a few)

private:
    // One thing dripping.
    struct Run {
        double owed = 0.0;   // drops to let go
        double walked = 0.0; // metres since the last mark
        double stood = 0.0;  // seconds it has stood still
        float most_across = 0.0f, most_along = 0.0f; // it spreads to
        DVec3 last{};
        bool placed = false; // `last` is known
        bool left = false;
        u64 patch = 0; // the mark spreading under it (0: none)
        u64 seen = 0;
    };
    struct Mark {
        u64 id = 0;
        render::Decal decal;
        float wet = 0.0f;
    };
    float next(); // 0 to 1
    // A mark on the fixed ground `down` metres or less under `at` (none: no ground there, or under water),
    // left by something `size` times a person's: its id.
    u64 lay(const sim::PhysicsWorld& physics, const DVec3& at, double down, double yaw, float across, float along, float wet, double size,
            i8 foot = 0);

    struct Step {
        DVec3 at;
        Vec3 way;
        double length = 0.0;
        bool left = false;
    };
    static constexpr usize k_most_steps = 8;
    sim::CharacterId m_stepper = sim::k_no_character;
    std::vector<Step> m_steps; // since the last update
    std::unordered_map<u64, Run> m_runs; // by WetThings' key
    std::deque<Mark> m_marks;
    std::vector<std::pair<double, u64>> m_near; // (kept: no allocation each frame)
    u64 m_ids = 0;
    u64 m_calls = 0;
    u64 m_drops = 0;
    u32 m_random = 0x9e3779b9u;
};

} // namespace giant::editor
