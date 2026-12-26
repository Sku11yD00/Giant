#pragma once

// Play's live cells: those the outside must keep loaded however far the camera goes (deep in a
// dungeon, up a tower), so what goes on out there goes on and is still there on the way out.
//
// Walking, falling and knocking things over do not change the scene: walkers, physics and
// ragdolls keep where things are now as poses over it. A cell streamed out drops those and comes
// back as its file has it (a giant back at its start, a knocked crate back on its stack, a broken
// house whole). So a cell holding a live thing, where it is now or where its entity is kept, stays
// (WorldStreaming::set_held). Stopping play drops the poses, and with them the hold. (Growth needs
// none: a grown one unloaded keeps its size for when it is back.)

#include "giant/sim/scene_physics.h"
#include "giant/world/scene.h"

#include <functional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace giant::editor {

using LivePoses = std::unordered_map<world::EntityId, world::Transform>;
using LivePieces = std::unordered_map<world::EntityId, std::vector<sim::PiecePose>>;

struct LiveSource {
    const LivePoses* poses = nullptr;
    // Goes places (a walker, a ragdoll): the cells round where it is now are held too, so the
    // ground it steps onto next is in before it gets there.
    bool travels = false;
};

// A pose this near its entity's transform holds nothing (a body that settled a hair after it came
// in, one bobbing in place): it would come back the same.
inline constexpr double k_live_moved = 0.25;     // metres
inline constexpr float k_live_turned_dot = 0.999f; // |dot| of the rotations: ~5 degrees

// Every cell holding one of the sources' entities (in the scene, not a person's: those are not
// kept in cells) that moved off where its entity is, both where its entity is kept and where it
// is posed now, and the cells of broken kits' loose pieces with their kits', into `out` (cleared
// first; kept to reuse its storage). A kit that `as_kept` says is down just as its save has it
// holds nothing: a city wrecked in an earlier session streams out as a whole one does.
void live_cells(const world::Scene& scene, std::span<const LiveSource> sources, const LivePieces* pieces,
                std::unordered_set<world::CellCoord, world::CellCoordHash>& out,
                const std::function<bool(world::EntityId)>& as_kept = {});

// Something going on that is no pose (a charge planted, a piece alight): what it is on (0: nothing)
// and where. Their cells, added to `out`: the wall a charge is on is there when it goes off, and a
// house burns on behind the player's back.
struct LivePlace {
    world::EntityId on = 0;
    DVec3 at{};
};
void hold_places(const world::Scene& scene, std::span<const LivePlace> places,
                 std::unordered_set<world::CellCoord, world::CellCoordHash>& out);

} // namespace giant::editor
