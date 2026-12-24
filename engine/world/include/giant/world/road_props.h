// Roadside props: what stands beside a road or trail by rule (power poles
// with wires, signs, guard rails), worked out from the path's own line so
// a road moved takes its props with it. Each rule places one kit:
//
// - `spaced`: one every `spacing` metres (poles, lamps, signs, markers);
// - `bends`: posts every `spacing` metres along the outside of each bend
//   too tight for `speed` (a guard rail where a car at that speed would
//   leave the road), led in and out by `lead` metres;
// - `drops`: posts along each side where the ground falls `drop` metres or
//   more within `drop_reach` metres past the road's edge.
//
// Every place has a slot that stays the same while the path's line and the
// rule's spacing do (its place on the rule's grid of spacings along the
// path, and its side), so one prop can be changed by hand (moved, turned,
// given another kit, or taken away: RoadPropChange) and keep that through
// everything made again around it.
//
// Pure placement: no ground is changed and nothing is drawn here. The
// editor stands a kit at each place.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/ground_recipe.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

enum class RoadPropPlacing : u8 { spaced, bends, drops };
// `alternate`: left, right, left... `outside`: the outside of the bend it stands on (the right
// where the path runs straight).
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
    // than one and a half spacings (a prop taken away).
    bool wires = false;
    float wire_height = 8.0f;
    float wire_sag = 0.03f;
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

struct RoadPropPlace {
    u32 rule = 0;
    u32 slot = 0;
    double x = 0.0, z = 0.0;
    float yaw = 0.0f;   // radians about up (0: the kit's +x along world +x; as a decal's)
    float along = 0.0f; // metres along the path
    bool left = false;
    bool changed = false; // by a RoadPropChange
    std::string_view kit; // the rule's, or its change's (views into the rules and changes given)
};

// A wire's two ends (indices into the places), of rule `rule`.
struct RoadPropWire {
    u32 rule = 0;
    u32 from = 0, to = 0;
};

// The ground's height at (x, z) (none: no ground there).
using RoadPropGround = std::function<std::optional<double>(double x, double z)>;

// The places of `rules` along `line` (a path's spline samples, as SurfacedPath::line or
// recipe_path_spline give them), in the rules' order and along the path, with `changes`
// taken (those naming no place of now are passed over). `ground` is read only by drops
// rules (null: they place nothing). The same line, rules and changes: the same places.
std::vector<RoadPropPlace> road_prop_places(std::span<const RecipePathSample> line, std::span<const RoadPropRule> rules,
                                            std::span<const RoadPropChange> changes = {},
                                            const RoadPropGround& ground = {});
// The wires between them.
std::vector<RoadPropWire> road_prop_wires(std::span<const RoadPropPlace> places, std::span<const RoadPropRule> rules);
// A wire's line from `a` to `b` (its ends, where it hangs from): `points` of them (at least 2),
// sagging `sag` of the span in the middle (a parabola, as a taut wire's hang is to the eye).
std::vector<DVec3> road_prop_wire_line(const DVec3& a, const DVec3& b, float sag, u32 points);

// The radius (metres) under which a bend is guarded at `speed` km/h.
constexpr float road_bend_radius(float speed) { return speed * speed / 25.4f; }
// The radius the line bends at around metre `along` (smoothed over 10 m either side; a huge
// number where it is straight), and which way: `left` true where it turns left.
double road_line_radius(std::span<const RecipePathSample> line, double along, bool& left);

} // namespace giant::world
