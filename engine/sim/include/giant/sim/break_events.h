// What breaking makes of itself for the eye and ear: seams torn open, joints
// giving way, broken things landing. Told by ScenePhysics as it happens and
// taken each frame by what draws and sounds it (the editor's break_effects).
// Near ones of a kind and material are told as one, so a tower coming down
// is a few dozen a step, not thousands.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <unordered_map>
#include <vector>

namespace giant::sim {

enum class BreakKind : u8 {
    torn,   // a seam open: what was joined came apart
    gave,   // a joint gave way under its load; what it joined may stand yet
    landed, // something broken off struck something, or came to lie
};

struct BreakEvent {
    BreakKind kind = BreakKind::torn;
    world::Surface surface = world::Surface::standard; // the weaker side's, or what landed
    world::EntityId entity = 0;                        // the placement it is of
    DVec3 at{};           // the middle of it
    Vec3 out{0, 1, 0};    // through the seam (unit; either way), or off what was struck
    float spread = 0.0f;  // metres from the middle it reaches
    float area = 0.0f;    // torn, gave: square metres of seam
    float size = 0.0f;    // metres across the biggest piece of it
    float impulse = 0.0f; // landed: N s, of all of it
    u32 count = 1;        // how many are told as this one
};

// The events since they were last taken: at most k_most, the ones past it told with the nearest of
// their kind and material there is room for (else counted in `lost`).
class BreakEvents {
public:
    static constexpr usize k_most = 256;
    static constexpr double k_cell = 2.0; // metres: those of a kind in one are one
    static constexpr double k_far_cell = 16.0; // the same, once there is no room for more

    void add(const BreakEvent& event);
    const std::vector<BreakEvent>& events() const { return m_events; }
    void clear();
    u64 told() const { return m_told; } // ever
    u64 lost() const { return m_lost; }

private:
    struct Key {
        world::EntityId entity = 0;
        i64 x = 0, y = 0, z = 0;
        u32 what = 0;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        usize operator()(const Key& k) const;
    };
    std::vector<BreakEvent> m_events;
    std::unordered_map<Key, u32, KeyHash> m_near; // by k_cell
    std::unordered_map<Key, u32, KeyHash> m_far;  // by k_far_cell
    u32 m_searched = 0; // the places looked for past k_most since clear()
    u64 m_told = 0;
    u64 m_lost = 0;
};

} // namespace giant::sim
