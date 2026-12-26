"""Checks the valley gate's own arithmetic (no editor needed): python test_valley_gate.py"""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from valley_gate import (BASIN, CLIMB_STOPS, CLIMB_TO, HALF, LAKE_DEPTH, LOW_OVER, LOW_STOPS, MAP_HIGH, MAP_LOW,  # noqa: E402
                         MAP_TEXELS, RIVER_X, ROAD_FLAT, band, basin_share, centre, flight_path, leg_of, recipe,
                         recipe_failures, river_path, road_failures, road_line, road_path, scatter_failures,
                         stone_band, valley_height, water_failures, write_map)
from valley_gate import RECIPE_SECONDS, SLOW_RECIPE_SECONDS, over_basin, stop_trouble  # noqa: E402


def inside(polygon, x, z):
    hit = False
    for (ax, az), (bx, bz) in zip(polygon, polygon[1:] + polygon[:1]):
        if (az > z) != (bz > z) and x < ax + (z - az) * (bx - ax) / (bz - az):
            hit = not hit
    return hit


def main():
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    # The map: square, 16-bit, the valley's heights within its range, its first row at z = -HALF.
    folder = tempfile.mkdtemp()
    path = os.path.join(folder, "valley.r16")
    write_map(path)
    data = open(path, "rb").read()
    os.remove(path)
    os.rmdir(folder)
    check(len(data) == MAP_TEXELS * MAP_TEXELS * 2, "a square 16-bit map")

    def texel(row, col):
        return MAP_LOW + (MAP_HIGH - MAP_LOW) * struct.unpack_from("<H", data, 2 * (row * MAP_TEXELS + col))[0] / 65535.0

    step = 2.0 * HALF / (MAP_TEXELS - 1)
    for row, col in ((0, 0), (300, 700), (512, 512), (MAP_TEXELS - 1, 17)):
        want = valley_height(-HALF + col * step, -HALF + row * step)
        check(abs(texel(row, col) - want) < 0.01, f"texel {row}, {col} is the valley's height")
    heights = [valley_height(x, z) for x in range(-1024, 1025, 32) for z in range(-1024, 1025, 32)]
    check(MAP_LOW < min(heights) and max(heights) < MAP_HIGH, "the valley within the map's range")

    # The valley: falls east along its middle, but for a basin lower than the shelf below it; hills either side.
    floor = [valley_height(x, centre(x)) for x in RIVER_X]
    check(floor[0] > floor[-1] + 40.0, "the valley falls east")
    basin = min(valley_height(x, centre(x)) for x in range(int(BASIN[0]), int(BASIN[1])))
    shelf = min(valley_height(x, centre(x)) for x in range(110, 300))
    check(shelf > basin + 8.0, f"a basin {shelf - basin:.1f} m under the shelf that holds it")
    check(basin_share(-120) == 1.0 and basin_share(-700) == 0.0 and basin_share(500) == 0.0, "the basin's extent")
    for x in (-800.0, -120.0, 600.0):
        check(valley_height(x, centre(x) + 400.0) > valley_height(x, centre(x)) + 40.0, f"hills either side at x {x}")

    # The recipe: every kind of step but stamp, raise and flatten, in order; the river and road within the ground.
    steps = recipe("valley.r16")
    kinds = [s["kind"] for s in steps]
    check(kinds == ["import", "noise", "noise", "terrace", "erode", "river", "path"], f"the steps, got {kinds}")
    erode = steps[4]["outline"]
    check(max(p[0] for p in erode) - min(p[0] for p in erode) <= 512 and
          max(p[1] for p in erode) - min(p[1] for p in erode) <= 512, "rain over 512 m at most each way")
    river = river_path()
    check(len(river) <= 1024 and river[0]["x"] < river[-1]["x"], "the river's points, upstream first")
    check(all(abs(p["x"]) < HALF and abs(p["z"]) < HALF for p in river + road_path()), "the river and road on the ground")
    check(all(abs(road_line(x) - centre(x)) > 150.0 for x in range(-900, 901, 10)), "the road well clear of the river")
    check(not inside(erode, -300.0, centre(-300.0)), "no rain on the river")
    # The stones' strip holds the river and its basin, not the road.
    stones = band(river, stone_band)
    check(len(stones) <= 256, "the stones' outline within the scatter's limit")
    check(inside(stones, -120.0, centre(-120.0) + 100.0), "the stones' strip holds the basin's shore")
    check(not inside(stones, 0.0, road_line(0.0)) and not inside(stones, -700.0, centre(-700.0) + 40.0),
          "the strip is the banks alone up the valley")

    # The checks on what set_ground_recipe made.
    good = {"water": ["beck", "beck 2", "beck pool 1"]}
    check(recipe_failures(good, 3.0, True) == [], f"a recipe with river and lake passes, got {recipe_failures(good, 3.0, True)}")
    check(len(recipe_failures({"water": ["beck"]}, 3.0, True)) == 1, "no lake fails")
    check(len(recipe_failures({"water": ["beck pool 1"]}, 3.0, True)) == 1, "no river fails")
    check(len(recipe_failures(dict(good, rivers_running_uphill=["beck"]), 3.0, True)) == 1, "uphill fails")
    check(len(recipe_failures(dict(good, water_left_out=["beck pool 2: too shallow"]), 3.0, True)) == 1, "left out fails")
    check(len(recipe_failures(good, RECIPE_SECONDS + 1, True)) == 1, "too slow fails")
    check(recipe_failures(good, RECIPE_SECONDS + 1, False) == [] and
          len(recipe_failures(good, SLOW_RECIPE_SECONDS + 1, False)) == 1, "on the null device, given longer")
    bodies = [{"name": "beck", "kind": "river", "from_recipe": True}, {"name": "beck pool 1", "kind": "lake", "from_recipe": True},
              {"name": "pond", "kind": "lake", "from_recipe": False}]
    check(water_failures(bodies, 3.0) == [], "the water passes")
    check(len(water_failures(bodies, LAKE_DEPTH / 2)) == 1 and len(water_failures(bodies, None)) == 1, "a shallow lake fails")
    check(len(water_failures([dict(bodies[0], from_recipe=False), bodies[1]], 3.0)) == 1, "water not the recipe's fails")
    check(len(water_failures(bodies[:1], 3.0)) == 1, "no lake body fails")
    check(road_failures([[10.0, 10.1, 10.2, 10.1, 10.0]]) == [], "a flat road passes")
    check(len(road_failures([[10.0, 10.1, 10.0 + ROAD_FLAT + 0.1, 10.1, 10.0], [1.0, None, 1, 1, 1]])) == 2, "a tilted or missing road fails")
    layers = {"layers": [{"name": n, "points": 5} for n in ("stones", "trees", "bushes")] +
              [{"name": "road side", "points": 0, "visible": False}],
              "cells_cut_short": 0, "far": {"left_out": 0}}
    check(scatter_failures(layers) == [], "the scatter passes, the hidden layer placing nothing drawn")
    check(len(scatter_failures(dict(layers, cells_cut_short=3))) == 1, "cells cut short fail")
    check(len(scatter_failures(dict(layers, far={"left_out": 2}))) == 1, "far tiles left out fail")
    layers["layers"][1]["points"] = 0
    check(len(scatter_failures(layers)) == 1, "a layer with nothing placed fails")

    # The flight: down the river low, over the water and ground, then up to its height looking back.
    for low, climb in ((LOW_STOPS, CLIMB_STOPS), (LOW_STOPS // 2, CLIMB_STOPS // 2)):
        path = flight_path(low, climb, lambda pts: [10.0] * len(pts),
                           lambda pts: [12.0 if -200 < p[0] < 0 else None for p in pts])
        check(len(path) == low + climb, "a stop for each of the flight's")
        check(all(b[0][0] > a[0][0] for a, b in zip(path, path[1:])), "it flies on, never back")
        check(all(p[1] >= 10.0 + LOW_OVER - 1e-9 for p, _ in path[:low]), "low over the ground")
        check(all(p[1] >= 12.0 + LOW_OVER - 1e-9 for p, _ in path[:low] if -200 < p[0] < 0), "and over the lake")
        check(all(abs(p[2] - centre(p[0])) < 1e-9 for p, _ in path[:low]), "down the river's middle")
        check(abs(path[-1][0][1] - CLIMB_TO) < 1e-6, "then up to its height")
        check(path[-1][1][0] < path[-1][0][0] - 500.0 and path[-1][1][1] < path[-1][0][1] - 100.0, "looking back and down")
        check(all(abs(p[0]) < HALF and abs(p[2]) < HALF for p, _ in path), "over the ground all the way")
    check(leg_of(0) == "low" and leg_of(LOW_STOPS) == "climb", "the legs' stops")
    check(leg_of(LOW_STOPS // 2, LOW_STOPS // 2) == "climb" and leg_of(LOW_STOPS // 2 - 1, LOW_STOPS // 2) == "low",
          "the legs' stops on the null device")
    # What a stop's frame says went wrong.
    def frame(**changed):
        f = {"overflow": False, "voxels": {"overflow": False}, "decal_overflow": False,
             "water": {"overflow": False, "dropped": 0, "broken_lakes": 0}}
        for key, value in changed.items():
            if key in f["water"]:
                f["water"][key] = value
            else:
                f[key] = value
        return f

    check(stop_trouble(frame()) == (False, False), "a clean frame")
    check(stop_trouble(frame(dropped=3)) == (True, False) and stop_trouble(frame(overflow=True)) == (True, False),
          "water dropped or a list overflowed")
    check(stop_trouble(frame(broken_lakes=1)) == (False, True), "a lake broken")
    check(over_basin([-120.0, 30.0, 0.0]) and not over_basin([-420.0, 50.0, 0.0]), "over the basin")
    # A rise ahead: the camera climbs before it meets it, never into it.
    rise_x = 0.0
    path = flight_path(LOW_STOPS, CLIMB_STOPS, lambda pts: [40.0 if p[0] >= rise_x else 10.0 for p in pts],
                       lambda pts: [None] * len(pts))
    before = [p for p, _ in path[:LOW_STOPS] if rise_x - 30.0 <= p[0] < rise_x]
    check(before and all(p[1] >= 40.0 + LOW_OVER for p in before), "over a rise before it reaches it")
    for failure in failures:
        print(f"test_valley_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("test_valley_gate: all checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
