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
#include "giant/world/road_prop_rules.h"
#include "giant/world/roads.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace giant::world {

struct RoadPropPlace {
    u32 rule = 0;
    u32 slot = 0;
    double x = 0.0, z = 0.0;
    float yaw = 0.0f;   // radians about up (0: the kit's +x along world +x; as a decal's)
    float along = 0.0f; // metres along the path
    float aside = 0.0f; // metres from its middle, as its rule has it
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

// Whether a place `along` metres along the path is taken (another road runs there).
using RoadPropTaken = std::function<bool(double x, double z, double along)>;

// The trails and roads of a recipe, to ask whether a spot lies on one (a prop is never stood on
// another road, nor on its own where that comes back past itself).
class RoadPropRoads {
public:
    explicit RoadPropRoads(std::span<const SurfacedPath> paths);
    // The list after `change` (follow_surfaced_paths'), told of the paths that differ alone.
    void follow(std::span<const SurfacedPath> paths, const PathsChange& change);
    // Whether (x, z), a place `along` metres along the path through `own`, lies on another road or
    // within `margin` metres of its edge, or on its own where that comes back past the place.
    bool taken(const std::vector<RecipePathPoint>& own, double x, double z, double along, double margin = 0.6) const;

private:
    void add(u32 path);
    struct Piece {
        double ax, az, bx, bz, half, along;
        u32 path;
    };
    std::span<const SurfacedPath> m_paths; // (the caller's, kept while this is asked)
    std::unordered_map<CellCoord, std::vector<Piece>, CellCoordHash> m_squares; // 32 m
};

// Which places to work out: those whose spot on the rule's grid lies in [from, to) metres along
// the path (each comes out as it does in the whole), of one rule or all.
struct RoadPropSpan {
    double from = 0.0, to = 1e30;
    u32 only_rule = ~0u;
};

// The places of `rules` along `line` (a path's spline samples, as SurfacedPath::line or
// recipe_path_spline give them), in the rules' order and along the path, with `changes`
// taken (those naming no place of now are passed over). `ground` is read only by drops
// rules (null: they place nothing). `taken` (null: nowhere): a spaced prop there moves along
// the path to the nearest free spot (under half its spacing, 30 m at most) or is left out, a
// guard is left out; one changed by hand is moved from where its rule would have it stand so,
// and is never left out. The same line, rules and
// changes: the same places.
std::vector<RoadPropPlace> road_prop_places(std::span<const RecipePathSample> line, std::span<const RoadPropRule> rules,
                                            std::span<const RoadPropChange> changes = {},
                                            const RoadPropGround& ground = {}, const RoadPropTaken& taken = {},
                                            const RoadPropSpan& span = {});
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
