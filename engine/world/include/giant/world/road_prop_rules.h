// Roadside prop rules as a path step keeps them (road_props.h places them).
#pragma once

#include "giant/core/types.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

// `alternate`: left, right, left... `outside`: the outside of the bend it stands on (the right
// where the path runs straight).
// `guards`: bends and drops together, one rail where a place is both.
enum class RoadPropPlacing : u8 { spaced, bends, drops, guards };
enum class RoadPropSide : u8 { left, right, both, alternate, outside };
const char* to_string(RoadPropPlacing placing);
const char* to_string(RoadPropSide side);
std::optional<RoadPropPlacing> road_prop_placing_from_string(std::string_view name);
std::optional<RoadPropSide> road_prop_side_from_string(std::string_view name);

constexpr usize k_max_road_prop_rules = 16;
constexpr usize k_max_road_prop_changes = 4096;

struct RoadPropRule {
    std::string kit; // the kit stood at each place (a scene's kit, by name)
    RoadPropPlacing placing = RoadPropPlacing::spaced;
    RoadPropSide side = RoadPropSide::right; // (bends: always the outside)
    float spacing = 40.0f; // metres from one to the next along the path, 0.5 to 1000
    float offset = 1.5f;   // metres past the path's edge, -32 (onto it) to 64
    // Radians about up from its facing: +x of the kit along the path the way traffic on its side
    // runs (keeping right: forward on the right side, backward on the left), so a sign whose
    // face is its +x side is given pi to face the traffic coming to it.
    float turn = 0.0f;
    float start = 0.0f;  // metres along the path where the rule's grid begins, 0 to 1000
    float jitter = 0.0f; // 0 to 0.45 of the spacing each one strays along the path (spaced; by `seed`)
    u32 seed = 0;
    // bends: the speed the road is driven at (km/h, 10 to 300). A bend is guarded where its
    // radius is under what that speed takes with a 6 % bank and 0.14 side friction
    // (v * v / 25.4 metres: 252 m at 80 km/h, 39 m at 30), for `lead` metres before and after.
    float speed = 80.0f;
    float lead = 10.0f; // metres, 0 to 100 (bends and drops)
    // drops: the fall (metres, 0.25 to 100) within `drop_reach` (metres past the edge, 1 to 32).
    float drop = 2.0f;
    float drop_reach = 4.0f;
    // Wires from each one to the next on its side (spaced): hung `wire_height` metres up (0.5 to
    // 60), sagging `wire_sag` of the span (0 to 0.2) in its middle; none past a gap of more
    // than nearly two spacings (a prop taken away).
    bool wires = false;
    float wire_height = 8.0f;
    float wire_sag = 0.03f;
    u32 wire_count = 1;        // 1 to 6 side by side (a pole's cross-arm)
    float wire_spread = 0.0f;  // metres across them all, 0 to 10, along the kit's z
    bool operator==(const RoadPropRule&) const = default;
};
// What is wrong with it ("" nothing): its numbers.
std::string road_prop_rule_problem(const RoadPropRule& rule);

// One prop changed by hand: the place `slot` of rule `rule`. `removed`: none stands there.
// Otherwise it is moved by (dx, dz) metres, turned by `turn` radians more, and stands `kit`
// instead where that is not empty.
struct RoadPropChange {
    u32 rule = 0;
    u32 slot = 0;
    bool removed = false;
    float dx = 0.0f, dz = 0.0f;
    float turn = 0.0f;
    std::string kit;
    bool operator==(const RoadPropChange&) const = default;
};

// What is wrong with a step's rules and changes together ("" nothing): their counts, each
// rule, and each change (its rule there, its place named once, its numbers).
std::string road_props_problem(const std::vector<RoadPropRule>& rules, const std::vector<RoadPropChange>& changes);

} // namespace giant::world
