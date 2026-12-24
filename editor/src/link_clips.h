#pragma once

// What walkers' characters play while they cross nav links (world::NavLink::clip): a leap over a
// gap, a step off a ledge, hand over hand up a ladder, instead of sliding across as they stood.
// A jump or a drop plays its clip once, drawn out or hurried to last the crossing; a climb's clip
// goes round a whole number of times. Only characters animated now are played (one too small on
// screen or over the animation's budget is moved as it stands, and takes the clip up part way
// through if it comes near), and none whose animation a command plays. When the crossing ends the
// entity's own animation shows again (AnimationState::restart_saved); a clip a command played over
// the crossing's meanwhile stays (unless it is the very clip the crossing played).
//
// View state, as AnimationState: not saved, nothing a save or a command's result depends on.
// Nothing is made per frame (the list grows to the most ever crossing at once and stays).

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <string>
#include <vector>

namespace giant::editor {

class AnimationState;
class MeshLibrary;
class WalkerState;

class LinkClips {
public:
    LinkClips();
    // Each frame, after the walkers have stepped and before the animation's update.
    void update(const world::Scene& scene, const MeshLibrary& meshes, const WalkerState& walkers, AnimationState& animation);
    // The clip the entity's crossing plays now ("": none).
    std::string playing(const world::Scene& scene, const MeshLibrary& meshes, world::EntityId id) const;

    struct Stats {
        u32 crossing = 0; // walkers over a link now
        u32 playing = 0;  // of them, playing a clip for it
        u64 begun = 0;    // clips begun since made
        u64 ended = 0;    // and ended (crossing done, walker gone)
    };
    const Stats& stats() const { return m_stats; }

    static constexpr float k_fade = 0.12f;      // seconds a crossing's clip fades in over
    static constexpr float k_min_speed = 0.05f; // how slow and how fast a clip is played to fit
    static constexpr float k_max_speed = 20.0f;

    // How a clip `duration` seconds long is played over a crossing of `seconds`, `done` of them
    // gone: once (not `loop`) at the speed that ends it with the crossing, begun as far in as the
    // crossing is; or round a whole number of times. Speeds within k_min_speed to k_max_speed.
    struct Fit {
        float speed = 1.0f;
        float start = 0.0f;
    };
    static Fit fit(float duration, double seconds, double done, bool loop);

private:
    struct Held {
        world::EntityId id = 0;
        DVec3 from{}, to{}; // the crossing's own ends (another crossing: another clip)
        u32 clip = 0;       // in its file, while `playing`
        bool playing = false;
        bool none = false; // its file has no clip for this crossing: not asked again
        bool seen = false; // (this update)
    };
    std::vector<Held> m_held;
    Stats m_stats;
};

} // namespace giant::editor
