// Roadside props (road_props.h): where a path's rules stand poles, signs
// and guard rails, and what a change by hand does to one of them.
#include "giant/world/road_props.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {

// A straight road east for `straight` metres, a quarter turn of `radius` (to the left as it
// runs when `left`), then straight on for `straight` more; `width` wide.
std::vector<RecipePathSample> bent_line(double straight, double radius, bool left, float width = 8.0f) {
    std::vector<RecipePathPoint> points;
    for (double x = 0.0; x <= straight; x += 20.0) points.push_back({x, 0.0, width});
    // (Running +x, its left is -z: right of the way it runs is (-tz, tx) = (0, 1).)
    const double turn = left ? -1.0 : 1.0;
    for (int k = 1; k <= 9; ++k) {
        const double a = static_cast<double>(k) * (std::numbers::pi / 18.0);
        points.push_back({straight + radius * std::sin(a), turn * radius * (1.0 - std::cos(a)), width});
    }
    for (double d = 20.0; d <= straight; d += 20.0) points.push_back({straight + radius, turn * (radius + d), width});
    return recipe_path_spline(points);
}

std::vector<RecipePathSample> straight_line(double length, float width = 8.0f) {
    return recipe_path_spline({{0.0, 0.0, width}, {length * 0.5, 0.0, width}, {length, 0.0, width}});
}

RoadPropRule poles() {
    RoadPropRule r;
    r.kit = "pole";
    r.spacing = 40.0f;
    r.offset = 2.0f;
    r.wires = true;
    return r;
}

} // namespace

GIANT_TEST("road props: spaced props stand every spacing along the path, past its edge on their side, facing the way their traffic runs") {
    const std::vector<RecipePathSample> line = straight_line(400.0);
    std::vector<RoadPropRule> rules = {poles()};
    std::vector<RoadPropPlace> places = road_prop_places(line, rules);
    GIANT_CHECK(places.size() == 11); // 0, 40, ... 400
    for (usize k = 0; k < places.size(); ++k) {
        const RoadPropPlace& p = places[k];
        GIANT_CHECK(p.rule == 0 && p.slot == k * 2 && !p.left && !p.changed && p.kit == "pole");
        GIANT_CHECK(std::abs(p.x - 40.0 * static_cast<double>(k)) < 0.05);
        GIANT_CHECK(std::abs(p.z - 6.0) < 0.05); // (the right of a road running +x is +z: half its 8 m and 2 m more)
        GIANT_CHECK(std::abs(p.yaw) < 1e-3f);
    }
    // The same again: the same places.
    const std::vector<RoadPropPlace> again = road_prop_places(line, rules);
    GIANT_CHECK(again.size() == places.size() && again[5].x == places[5].x && again[5].slot == places[5].slot);
    // The left side: across the road, facing back down it; both: a pair at each; alternate: by turns.
    rules[0].side = RoadPropSide::left;
    places = road_prop_places(line, rules);
    GIANT_CHECK(places.size() == 11 && places[3].left && places[3].slot == 7 && std::abs(places[3].z + 6.0) < 0.05 &&
                std::abs(std::abs(places[3].yaw) - std::numbers::pi_v<float>) < 1e-3f);
    rules[0].side = RoadPropSide::both;
    GIANT_CHECK(road_prop_places(line, rules).size() == 22);
    rules[0].side = RoadPropSide::alternate;
    places = road_prop_places(line, rules);
    GIANT_CHECK(places.size() == 11 && places[0].left && !places[1].left && places[2].left);
    // A sign turned to face the traffic coming to it; a start and a jitter move them along only.
    rules[0].side = RoadPropSide::right;
    rules[0].turn = std::numbers::pi_v<float>;
    rules[0].start = 15.0f;
    rules[0].jitter = 0.25f;
    rules[0].seed = 9;
    places = road_prop_places(line, rules);
    GIANT_CHECK(places.size() == 10);
    bool strayed = false;
    for (usize k = 0; k < places.size(); ++k) {
        const double grid = 15.0 + 40.0 * static_cast<double>(k);
        GIANT_CHECK(std::abs(places[k].x - grid) <= 10.0 + 0.05 && std::abs(places[k].z - 6.0) < 0.05);
        strayed = strayed || std::abs(places[k].x - grid) > 1.0;
        GIANT_CHECK(std::abs(std::abs(places[k].yaw) - std::numbers::pi_v<float>) < 1e-3f);
    }
    GIANT_CHECK(strayed);
    // No kit, or a line too short: nothing.
    rules[0].kit.clear();
    GIANT_CHECK(road_prop_places(line, rules).empty());
    GIANT_CHECK(road_prop_places({}, std::vector<RoadPropRule>{poles()}).empty());
}

GIANT_TEST("road props: one prop moved, turned, given another kit or taken away keeps that; the rest stand as they did") {
    const std::vector<RecipePathSample> line = straight_line(400.0);
    const std::vector<RoadPropRule> rules = {poles()};
    const std::vector<RoadPropPlace> plain = road_prop_places(line, rules);
    std::vector<RoadPropChange> changes(3);
    changes[0].slot = 4; // the third pole: moved 3 m out and turned a quarter
    changes[0].dz = 3.0f;
    changes[0].turn = 0.5f * std::numbers::pi_v<float>;
    changes[1].slot = 8; // the fifth: another kit
    changes[1].kit = "broken pole";
    changes[2].slot = 12; // the seventh: gone
    changes[2].removed = true;
    const std::vector<RoadPropPlace> places = road_prop_places(line, rules, changes);
    GIANT_CHECK(places.size() == plain.size() - 1);
    usize same = 0;
    for (const RoadPropPlace& p : places) {
        GIANT_CHECK(p.slot != 12);
        if (p.slot == 4) {
            GIANT_CHECK(p.changed && std::abs(p.z - 9.0) < 0.05 && std::abs(p.yaw - 0.5f * std::numbers::pi_v<float>) < 1e-3f);
        } else if (p.slot == 8) {
            GIANT_CHECK(p.changed && p.kit == "broken pole" && std::abs(p.z - 6.0) < 0.05);
        } else {
            GIANT_CHECK(!p.changed && p.kit == "pole");
            ++same;
        }
    }
    GIANT_CHECK(same == plain.size() - 3);
    // Wires run from each to the next, but not across the gap of the one taken away.
    const std::vector<RoadPropWire> wires = road_prop_wires(places, rules);
    GIANT_CHECK(road_prop_wires(plain, rules).size() == plain.size() - 1);
    GIANT_CHECK(wires.size() == places.size() - 2);
    for (const RoadPropWire& w : wires) {
        GIANT_CHECK(w.rule == 0 && w.to == w.from + 1 && places[w.to].along - places[w.from].along < 41.0f);
    }
    // A change naming no place of now: passed over. A rule without wires: none.
    std::vector<RoadPropChange> stray(1);
    stray[0].rule = 3;
    stray[0].slot = 99;
    stray[0].removed = true;
    GIANT_CHECK(road_prop_places(line, rules, stray).size() == plain.size());
    std::vector<RoadPropRule> bare = rules;
    bare[0].wires = false;
    GIANT_CHECK(road_prop_wires(plain, bare).empty());
    // On both sides: a run down each, none across.
    std::vector<RoadPropRule> two = rules;
    two[0].side = RoadPropSide::both;
    const std::vector<RoadPropPlace> pairs = road_prop_places(line, two);
    const std::vector<RoadPropWire> runs = road_prop_wires(pairs, two);
    GIANT_CHECK(runs.size() == pairs.size() - 2);
    for (const RoadPropWire& w : runs) GIANT_CHECK(pairs[w.from].left == pairs[w.to].left);
}

GIANT_TEST("road props: a wire hangs between its ends, lowest in its middle by its sag of the span") {
    const std::vector<DVec3> wire = road_prop_wire_line({0.0, 10.0, 0.0}, {40.0, 12.0, 0.0}, 0.05f, 9);
    GIANT_CHECK(wire.size() == 9 && wire.front().y == 10.0 && std::abs(wire.back().y - 12.0) < 1e-9 && wire.back().x == 40.0);
    GIANT_CHECK(std::abs(wire[4].y - (11.0 - 0.05 * 40.0)) < 1e-6 && std::abs(wire[4].x - 20.0) < 1e-9);
    for (usize i = 1; i + 1 < wire.size(); ++i) {
        const double straight = 10.0 + 2.0 * static_cast<double>(i) / 8.0;
        GIANT_CHECK(wire[i].y < straight);
    }
    GIANT_CHECK(road_prop_wire_line({}, {1.0, 0.0, 0.0}, 0.0f, 0).size() == 2);
}

GIANT_TEST("road props: guard rails stand along the outside of a bend too tight for the road's speed, led in and out, and nowhere else") {
    // A 60 m bend: tight at 80 km/h (252 m), fine at 30 km/h (35 m).
    GIANT_CHECK(std::abs(road_bend_radius(80.0f) - 251.97f) < 0.1f && road_bend_radius(30.0f) < 36.0f);
    for (const bool left : {true, false}) {
        const std::vector<RecipePathSample> line = bent_line(200.0, 60.0, left);
        bool turns_left = false;
        const double mid = 200.0 + 0.25 * std::numbers::pi * 60.0;
        const double radius = road_line_radius(line, mid, turns_left);
        GIANT_CHECK(radius > 45.0 && radius < 80.0 && turns_left == left);
        bool any = false;
        GIANT_CHECK(road_line_radius(line, 60.0, any) > 2000.0);
        RoadPropRule rail;
        rail.kit = "guard rail";
        rail.placing = RoadPropPlacing::bends;
        rail.spacing = 4.0f;
        rail.offset = 0.5f;
        rail.speed = 80.0f;
        rail.lead = 12.0f;
        const std::vector<RoadPropRule> rules = {rail};
        const std::vector<RoadPropPlace> places = road_prop_places(line, rules);
        const double bend_from = 200.0, bend_to = 200.0 + 0.5 * std::numbers::pi * 60.0;
        GIANT_CHECK(places.size() >= 24 && places.size() <= 40);
        float first = 1e9f, last = -1e9f;
        for (const RoadPropPlace& p : places) {
            GIANT_CHECK(p.left == !left); // the outside
            first = std::min(first, p.along);
            last = std::max(last, p.along);
            // Outside the bend: further from its centre than the road's middle.
            const double cx = 200.0, cz = (left ? -1.0 : 1.0) * 60.0;
            if (p.along > bend_from + 12.0 && p.along < bend_to - 12.0) {
                GIANT_CHECK(std::hypot(p.x - cx, p.z - cz) > 60.0 + 3.5);
            }
        }
        // (Led in and out: begun before the bend and ended after it, by about the lead and the
        // 10 m the bend's radius is read over, not all down the straights.)
        GIANT_CHECK(first < bend_from && first > bend_from - 40.0 && last > bend_to && last < bend_to + 40.0);
        // No two posts further apart than the spacing: one unbroken rail.
        for (usize i = 1; i < places.size(); ++i) GIANT_CHECK(std::abs(places[i].along - places[i - 1].along - 4.0f) < 1e-3f);
        // Driven slowly, the same bend needs none.
        std::vector<RoadPropRule> slow = rules;
        slow[0].speed = 30.0f;
        GIANT_CHECK(road_prop_places(line, slow).empty());
        // A sign on the outside of the bend, the right along the straights.
        RoadPropRule chevrons;
        chevrons.kit = "chevron";
        chevrons.side = RoadPropSide::outside;
        chevrons.spacing = 20.0f;
        for (const RoadPropPlace& p : road_prop_places(line, std::vector<RoadPropRule>{chevrons})) {
            if (p.along > bend_from + 12.0 && p.along < bend_to - 12.0) GIANT_CHECK(p.left == !left);
            if (p.along < 150.0) GIANT_CHECK(!p.left);
        }
    }
    // A straight road: none.
    RoadPropRule rail;
    rail.kit = "guard rail";
    rail.placing = RoadPropPlacing::bends;
    rail.spacing = 4.0f;
    GIANT_CHECK(road_prop_places(straight_line(400.0), std::vector<RoadPropRule>{rail}).empty());
}

GIANT_TEST("road props: guard rails stand along the side the ground drops away from, and need the ground to know") {
    const std::vector<RecipePathSample> line = straight_line(400.0);
    RoadPropRule rail;
    rail.kit = "guard rail";
    rail.placing = RoadPropPlacing::drops;
    rail.side = RoadPropSide::both;
    rail.spacing = 4.0f;
    rail.offset = 0.5f;
    rail.drop = 2.0f;
    rail.drop_reach = 4.0f;
    rail.lead = 8.0f;
    const std::vector<RoadPropRule> rules = {rail};
    // A cliff along the right (+z) side from x 100 to 200: 5 m down from 1 m past the edge.
    const RoadPropGround cliff = [](double x, double z) -> std::optional<double> {
        return x >= 100.0 && x <= 200.0 && z > 5.0 ? 5.0 : 10.0;
    };
    const std::vector<RoadPropPlace> places = road_prop_places(line, rules, {}, cliff);
    GIANT_CHECK(places.size() >= 26 && places.size() <= 32); // 100 m and a lead each end, every 4 m
    for (const RoadPropPlace& p : places) {
        GIANT_CHECK(!p.left && p.x >= 100.0 - 8.0 - 0.05 && p.x <= 200.0 + 8.0 + 0.05 && std::abs(p.z - 4.5) < 0.05);
    }
    // A shallow bank is no drop; no ground known: none; one side asked for: only that.
    const RoadPropGround bank = [](double, double z) -> std::optional<double> { return z > 5.0 ? 9.0 : 10.0; };
    GIANT_CHECK(road_prop_places(line, rules, {}, bank).empty());
    GIANT_CHECK(road_prop_places(line, rules).empty());
    std::vector<RoadPropRule> lefts = rules;
    lefts[0].side = RoadPropSide::left;
    GIANT_CHECK(road_prop_places(line, lefts, {}, cliff).empty());
    const RoadPropGround nowhere = [](double, double) -> std::optional<double> { return std::nullopt; };
    GIANT_CHECK(road_prop_places(line, rules, {}, nowhere).empty());
}

GIANT_TEST("road props: a rule's numbers are checked, and its words read back") {
    RoadPropRule r = poles();
    GIANT_CHECK(road_prop_rule_problem(r).empty());
    for (const RoadPropPlacing p : {RoadPropPlacing::spaced, RoadPropPlacing::bends, RoadPropPlacing::drops}) {
        GIANT_CHECK(road_prop_placing_from_string(to_string(p)) == p);
    }
    for (const RoadPropSide s : {RoadPropSide::left, RoadPropSide::right, RoadPropSide::both, RoadPropSide::alternate,
                                 RoadPropSide::outside}) {
        GIANT_CHECK(road_prop_side_from_string(to_string(s)) == s);
    }
    GIANT_CHECK(!road_prop_placing_from_string("everywhere") && !road_prop_side_from_string("up"));
    const auto bad = [&](auto&& change, const char* word) {
        RoadPropRule b = poles();
        change(b);
        const std::string why = road_prop_rule_problem(b);
        GIANT_CHECK(why.find(word) != std::string::npos);
    };
    bad([](RoadPropRule& b) { b.kit.clear(); }, "kit");
    bad([](RoadPropRule& b) { b.spacing = 0.1f; }, "spacing");
    bad([](RoadPropRule& b) { b.offset = 100.0f; }, "offset");
    bad([](RoadPropRule& b) { b.turn = NAN; }, "turn");
    bad([](RoadPropRule& b) { b.start = -1.0f; }, "start");
    bad([](RoadPropRule& b) { b.jitter = 0.6f; }, "jitter");
    bad([](RoadPropRule& b) { b.speed = 5.0f; }, "speed");
    bad([](RoadPropRule& b) { b.lead = 500.0f; }, "lead");
    bad([](RoadPropRule& b) { b.drop = 0.0f; }, "drop");
    bad([](RoadPropRule& b) { b.drop_reach = 0.5f; }, "drop_reach");
    bad([](RoadPropRule& b) { b.wire_height = 0.0f; }, "wire_height");
    bad([](RoadPropRule& b) { b.wire_sag = 0.5f; }, "wire_sag");
}

GIANT_TEST("road props: none stands on another road: a pole moves along to clear it, a rail opens for it, one put there by hand stays") {
    SurfacedPath a, b;
    a.surface = b.surface = PathSurface::road;
    a.points = {{0.0, 0.0, 8.0f}, {200.0, 0.0, 8.0f}, {400.0, 0.0, 8.0f}};
    b.points = {{200.0, -100.0, 10.0f}, {200.0, 0.0, 10.0f}, {200.0, 100.0, 10.0f}}; // (over the pole at 200)
    GroundRecipe recipe;
    for (const SurfacedPath* p : {&a, &b}) {
        RecipeStep s;
        s.kind = RecipeStepKind::path;
        s.surface = PathSurface::road;
        s.path = p->points;
        recipe.steps.push_back(s);
    }
    const std::vector<SurfacedPath> paths = surfaced_paths(recipe);
    const RoadPropRoads roads(paths);
    GIANT_CHECK(roads.taken(a.points, 200.0, 6.0, 200.0) && roads.taken(a.points, 205.4, 6.0, 205.0));
    GIANT_CHECK(!roads.taken(a.points, 206.0, 6.0, 206.0) && !roads.taken(a.points, 100.0, 2.0, 100.0)); // (its own road)
    const std::vector<RecipePathSample> line = recipe_path_spline(a.points);
    RoadPropRule rail;
    rail.kit = "rail";
    rail.spacing = 2.0f;
    rail.offset = 0.9f;
    const std::vector<RoadPropRule> rules = {poles(), rail};
    const RoadPropTaken taken = [&](double x, double z, double along) { return roads.taken(a.points, x, z, along); };
    const std::vector<RoadPropPlace> places = road_prop_places(line, rules, {}, {}, taken);
    usize pole_count = 0;
    for (const RoadPropPlace& p : places) {
        GIANT_CHECK(std::abs(p.x - 200.0) >= 5.59);
        pole_count += p.rule == 0;
    }
    GIANT_CHECK(pole_count == 11); // every pole still there, the one at 200 beside the crossing...
    GIANT_CHECK(road_prop_wires(places, rules).size() == 10); // ...and the wire over it unbroken
    // By hand: moved from where it stands so (turned alone, it stays there), left out by nothing.
    double stood = 0.0;
    for (const RoadPropPlace& p : places) stood = p.rule == 0 && p.slot == 10 ? p.x : stood;
    for (const float dx : {0.0f, static_cast<float>(200.0 - stood)}) {
        const std::vector<RoadPropChange> put = {{0, 10, false, dx, 0.0f, 0.5f, {}}, {1, 200, false, 0.0f, 0.0f, 0.5f, {}}};
        usize there = 0;
        for (const RoadPropPlace& p : road_prop_places(line, rules, put, {}, taken)) {
            there += p.changed && std::abs(p.x - (p.rule == 0 ? stood + static_cast<double>(dx) : 200.0 * 2.0)) < 0.05;
        }
        GIANT_CHECK(there >= 1);
    }
    // Asked for in stretches, the places are those of the whole.
    std::vector<RoadPropPlace> parts;
    for (u32 r = 0; r < 2; ++r) {
        for (double from = 0.0; from < 400.5; from += 64.0) {
            for (const RoadPropPlace& p : road_prop_places(line, rules, {}, {}, taken, {from, from + 64.0, r})) parts.push_back(p);
        }
    }
    GIANT_CHECK(parts.size() == places.size());
    for (usize k = 0; k < std::min(parts.size(), places.size()); ++k) {
        GIANT_CHECK(parts[k].rule == places[k].rule && parts[k].slot == places[k].slot && parts[k].x == places[k].x);
    }
}

GIANT_TEST("road props: guards stand on bends and drops both, once where a place is both") {
    const std::vector<RecipePathSample> line = bent_line(100.0, 40.0, false);
    RoadPropRule r;
    r.kit = "rail";
    r.spacing = 2.0f;
    r.offset = 0.9f;
    r.lead = 0.0f;
    r.side = RoadPropSide::both;
    const RoadPropGround cliff = [](double x, double z) { return std::optional<double>(z < -4.5 && x > 60.0 ? -10.0 : 0.0); };
    const auto count = [&](RoadPropPlacing placing) {
        r.placing = placing;
        const std::vector<RoadPropRule> rules = {r};
        return road_prop_places(line, rules, {}, cliff).size();
    };
    const usize bends = count(RoadPropPlacing::bends), drops = count(RoadPropPlacing::drops), both = count(RoadPropPlacing::guards);
    GIANT_CHECK(bends > 0 && drops > 0 && both >= std::max(bends, drops) && both <= bends + drops);
    r.placing = RoadPropPlacing::guards;
    const std::vector<RoadPropRule> rules = {r};
    std::vector<u32> slots;
    for (const RoadPropPlace& p : road_prop_places(line, rules, {}, cliff)) slots.push_back(p.slot);
    // (In stretches the same ones: each looks as far past its ends as the lead reaches.)
    r.lead = 12.0f;
    const std::vector<RoadPropRule> led = {r};
    std::vector<u32> whole, parts;
    for (const RoadPropPlace& p : road_prop_places(line, led, {}, cliff)) whole.push_back(p.slot);
    for (double from = 0.0; from < line.back().along + 1.0; from += 30.0) {
        for (const RoadPropPlace& p : road_prop_places(line, led, {}, cliff, {}, {from, from + 30.0, ~0u})) parts.push_back(p.slot);
    }
    GIANT_CHECK(whole == parts && whole.size() > slots.size());
    std::sort(slots.begin(), slots.end());
    GIANT_CHECK(std::adjacent_find(slots.begin(), slots.end()) == slots.end());
}
