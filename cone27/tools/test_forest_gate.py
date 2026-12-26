"""Checks the forest gate's own arithmetic (no editor needed): python test_forest_gate.py"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from forest_gate import (BUDGET, CLIMB_STOPS, CLIMB_TO, FOREST_HALF, HALF, LEAST_SHARE, LOW_OVER, LOW_STOPS, PIECES,  # noqa: E402
                         REACH_SLACK, SMALL_FOREST_HALF, SMALL_HALF, SPACING, budget_reach, expected_trees, flight_path, forest_failures, leg_of)


def main():
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    # Ten million trees on fifteen square kilometres; the small forest at the same density.
    trees = expected_trees(FOREST_HALF)
    area = (2 * FOREST_HALF) ** 2
    check(10_000_000 <= trees <= 10_200_000, f"ten million trees, got {trees}")
    check(14.9e6 <= area <= 15.1e6, f"on fifteen square kilometres, got {area / 1e6:.2f}")
    small = expected_trees(SMALL_FOREST_HALF)
    check(abs(small / (2 * SMALL_FOREST_HALF) ** 2 - trees / area) < 0.01, "the small forest is as dense")
    check(abs(trees / area - 1.0 / SPACING ** 2) < 0.01, "a tree to each square of the spacing")
    check(FOREST_HALF < HALF and SMALL_FOREST_HALF < SMALL_HALF, "the forests are on their ground")
    # Far more than the budget draws, in both: the budget ends before the scatter's radius.
    check(trees * PIECES > 30 * BUDGET and small * PIECES > 2 * BUDGET, "far more trees than the budget draws")
    # The flight: over the forest all the way, low then climbing, never back.
    for half, forest_half in ((HALF, FOREST_HALF), (SMALL_HALF, SMALL_FOREST_HALF)):
        path = flight_path(forest_half, lambda points: [10.0] * len(points))
        check(len(path) == LOW_STOPS + CLIMB_STOPS, "a stop for each of the flight's")
        check(all(abs(p[0]) < forest_half and abs(p[2]) < forest_half for p, _ in path), "the flight stays over the forest")
        check(all(b[0][0] > a[0][0] for a, b in zip(path, path[1:])), "it flies on, never back")
        check(all(abs(p[1] - 10.0 - LOW_OVER) < 1e-9 for p, _ in path[:LOW_STOPS]), "low over the tree tops first")
        check(all(b[0][1] >= a[0][1] for a, b in zip(path[LOW_STOPS:], path[LOW_STOPS + 1:])) and
              abs(path[-1][0][1] - 10.0 - CLIMB_TO) < 1e-6, "then up to its height")
        check(all(look[1] < p[1] and look[0] > p[0] for p, look in path), "looking ahead and down")
    check(leg_of(0) == "low" and leg_of(LOW_STOPS - 1) == "low" and leg_of(LOW_STOPS) == "climb", "the legs' stops")

    # The checks on what get_scatter reports.
    def report(points, far_points, instances=BUDGET, tiles=100, left_out=0, edge=390.0, reach=344.0):
        return {"points": points, "instances": instances,
                "far": {"points": far_points, "tiles": tiles, "left_out": left_out, "budget_edge": edge, "far_field_from": reach}}

    good = report(262144, trees - 262144 - 1000)
    check(forest_failures(good, trees) == [], f"a forest drawn and stood for passes, got {forest_failures(good, trees)}")
    check(len(forest_failures(report(262144, int(trees * (LEAST_SHARE - 0.02)) - 262144), trees)) == 1, "too few trees stood for fails")
    check(len(forest_failures(report(262144, trees), trees)) == 1, "more trees than the rules place fails")
    check(len(forest_failures(report(262144, trees - 262144, instances=BUDGET + 1), trees)) == 1, "over the budget fails")
    check(len(forest_failures(report(262144, trees - 262144, left_out=3), trees)) == 1, "tiles left out fail")
    check(len(forest_failures(report(262144, trees - 262144, tiles=0), trees)) == 1, "no tiles fails")
    check(len(forest_failures(report(262144, trees - 262144, reach=None), trees)) == 1, "no far field limit fails")
    check(len(forest_failures(report(262144, trees - 262144, edge=None, reach=2001.7), trees)) == 1, "no cell left to the tiles fails")
    check(forest_failures(report(262144, trees - 262144, reach=705.0), trees, 600.0) == [], "from high up the far field begins farther")
    check(len(forest_failures(report(262144, trees - 262144, reach=705.0), trees)) == 1, "but not from low over the trees")
    check(len(forest_failures(report(262144, trees - 262144, reach=1200.0), trees, 600.0)) == 1, "nor farther than the tiles are below")
    check(340.0 < budget_reach() < 365.0, f"the budget's trees reach about 350 m, got {budget_reach():.0f}")
    for edge in (2001.7, 1843.0, budget_reach() + REACH_SLACK + 1.0, budget_reach() - REACH_SLACK - 1.0, 0.0):
        check(len(forest_failures(report(262144, trees - 262144, edge=edge, reach=edge - 46.0), trees)) == 1,
              f"tiles from {edge:.0f} m (not where the budget's trees end) fail")
    for reach in (0.0, 300.0, 5000.0):
        check(len(forest_failures(report(262144, trees - 262144, reach=reach), trees)) == 1,
              f"a far field that begins at {reach:.0f} m with the nearest tile 390 m off fails")
    for failure in failures:
        print(f"test_forest_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("test_forest_gate: all checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
