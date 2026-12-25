#!/usr/bin/env python3
"""The valley gate: a valley made only by the ground recipe, flown down its
river and looked over from above.

    python3 tools/valley_gate.py <path to giant_editor> [editor options...]

Run it on a real GPU (the owner's PC), in a visible window (not --hidden,
which idles between frames). It writes a height map (a 16-bit .r16 file,
as World Machine and Gaea save them) of a valley two kilometres square
and makes the ground from it with one `set_ground_recipe` call and no
hand sculpting (docs/architecture.md, "The ground recipe"):
- the map imported (a valley falling east, a basin half way down, a long
  shelf below it and a steep fall past that), then rolling noise over all
  of it, ridged hills along the north, terraces on a south slope;
- rain (an erode step) wearing the north slope above the basin;
- a river down the valley floor: it falls into the basin, stands in it as
  a lake reaching back through the cut it makes in the shelf, and runs down
  the fall in steps and cascades (Montgomery and Buffington's channel types), its water made
  with it (river bodies and the lake);
- a road along the south side, flat across, cut into slopes and built up
  over dips.
Over it, by scatter rules alone: stones along the river's banks, trees
kept clear of them and of the road (overlap rules), and bushes.

At 1920x1080, the most common screen, with every feature on, it flies low
down the river from the top of the valley to its foot (about 90 m/s),
then climbs to 400 m looking back up the valley. It passes when:
- the recipe is taken, in under RECIPE_SECONDS (on the null device,
  CI's slower runners, SLOW_RECIPE_SECONDS),
  no river runs uphill, and its water is made: river bodies and a lake at
  least LAKE_DEPTH deep, all marked as made by the recipe, nothing left out;
- the river's bed is carved (under the ground the map gave there) and the
  road is flat across;
- the scatter catches up and every layer has things placed;
- the flight holds 60 fps without micro stutter (average under 16.7 ms,
  99th percentile under 20.8 ms, at most one hitch), over the whole flight
  and over each leg, nothing overflowed, no water was dropped and no lake
  broken, and the lake was mirrored (planar water) at some stop over it.
It prints how long the recipe took, how far behind the voxel world fell
and the GPU's time by pass in one frame at the end, looking down the
valley at the lake (the water's among them), and saves
three pictures (screenshots/valley_gate_river.png, valley_gate_lake.png,
valley_gate_high.png) for a person to judge the look: the gate measures
speed and what was made, not looks.

The frame budget is the most common card's (an RTX 3060 class GPU): a
faster card passing says the valley is drawn without hitches, not that
the 3060 holds 60 fps. The GPU time printed at the end is a hint of that,
one frame's.

Not covered: every cell of the scatter is placed before the flight (the
ground is no wider than the scatter's reach), so placing cells in flight
is the forest gate's to time; nothing checks the trees keep clear of the
stones and the road (the overlap rules), only that each layer has things.

On CI (the null device) the same valley is made and flown at half the
stops, and all is checked but the speed (the recipe given 20 s there).
"""
import math
import os
import struct
import sys
import tempfile
import time

from gate_common import Editor, describe, frame_stats, slow_frames, speed_failures
from n2_gate import ALL_ON, set_resolution, settle

RESOLUTION = (1920, 1080)
HALF = 1024.0              # the ground: 2,048 m a side, a sample a metre
MAP_TEXELS = 1025          # the height map: a texel every 2 m
MAP_LOW, MAP_HIGH = 0.0, 256.0  # metres at black and white
RECIPE_SECONDS = 8.0       # the most the recipe may take (about 2 s in a release build: docs/architecture.md)
SLOW_RECIPE_SECONDS = 20.0  # the same on the null device (CI's runners)
BED_CUT = 1.5              # metres the river's bed must lie under the map on average, at least
LAKE_DEPTH = 1.0           # metres the lake must be at its deepest, at least
ROAD_FLAT = 0.35           # metres the road may differ across (its 2% crown and the falloff's first metre)
LOW_STOPS, CLIMB_STOPS = 600, 200
LOW_OVER = 14.0            # metres over the river's water, at least
CLIMB_TO = 400.0

# The valley floor's height (metres) along x, east-west: falls east, a basin, a shelf, a steep fall.
FLOOR = [(-1024.0, 64.0), (-560.0, 50.0), (-330.0, 45.0), (-270.0, 33.0), (-150.0, 26.0), (-40.0, 27.0),
         (60.0, 33.0), (110.0, 37.0), (300.0, 35.5), (560.0, 12.0), (720.0, 8.0), (1024.0, 4.0)]
BASIN = (-300.0, 90.0)     # x where the floor widens round the basin
RIVER_X = [-1000.0 + 50.0 * k for k in range(41)]  # the river's spline points (upstream first): x -1000 to 1000


def lerp_table(table, x):
    if x <= table[0][0]:
        return table[0][1]
    for (x0, y0), (x1, y1) in zip(table, table[1:]):
        if x <= x1:
            return y0 + (y1 - y0) * (x - x0) / (x1 - x0)
    return table[-1][1]


def smoothstep(t):
    t = min(max(t, 0.0), 1.0)
    return t * t * (3.0 - 2.0 * t)


def centre(x):
    """The valley's middle (z) at x: it winds."""
    return 80.0 * math.sin(x / 260.0) + 30.0 * math.sin(x / 97.0 + 1.0)


def basin_share(x):
    """1 inside the basin, fading to 0 over 60 m either end."""
    a, b = BASIN
    return smoothstep((x - a) / 60.0) * smoothstep((b - x) / 60.0)


def valley_height(x, z):
    """The map's ground at (x, z): the floor, a bowl in the basin, hills either side."""
    d = abs(z - centre(x))
    share = basin_share(x)
    half_floor = 35.0 + 110.0 * share
    h = lerp_table(FLOOR, x)
    h -= 5.0 * share * max(0.0, 1.0 - (d / half_floor) ** 2)          # the basin's bowl
    h += 120.0 * smoothstep((d - half_floor) / 450.0)                 # the valley's sides
    h += 25.0 * smoothstep((d - 500.0) / 300.0)                       # the far hills
    return h


def write_map(path):
    """The valley as a square 16-bit little-endian map (.r16), its first row at z = -HALF."""
    step = 2.0 * HALF / (MAP_TEXELS - 1)
    scale = 65535.0 / (MAP_HIGH - MAP_LOW)
    out = bytearray(MAP_TEXELS * MAP_TEXELS * 2)
    i = 0
    for row in range(MAP_TEXELS):
        z = -HALF + row * step
        for col in range(MAP_TEXELS):
            v = int(round((valley_height(-HALF + col * step, z) - MAP_LOW) * scale))
            struct.pack_into("<H", out, i, min(max(v, 0), 65535))
            i += 2
    with open(path, "wb") as f:
        f.write(out)


def river_path():
    """The river's spline points, upstream first: down the valley's middle, wider as it goes."""
    return [{"x": x, "z": round(centre(x), 2), "width": round(10.0 + 8.0 * (x + 1000.0) / 2000.0, 2)} for x in RIVER_X]


def road_line(x):
    return centre(x) - 190.0


def road_path():
    return [{"x": x, "z": round(road_line(x), 2), "width": 6.0} for x in range(-900, 901, 60)]


def band(points, side):
    """A polygon `side(x)` metres either side of a line of {x, z} points: [x, z] round it."""
    left = [[p["x"], p["z"] + side(p)] for p in points]
    right = [[p["x"], p["z"] - side(p)] for p in reversed(points)]
    return left + right


def rect(x0, z0, x1, z1):
    return [[x0, z0], [x1, z0], [x1, z1], [x0, z1]]


def recipe(map_file):
    """The steps, in order: everything the valley is."""
    return [
        {"name": "valley map", "kind": "import", "file": map_file, "from": [-HALF, -HALF], "to": [HALF, HALF],
         "low": MAP_LOW, "high": MAP_HIGH},
        {"name": "rolling", "kind": "noise", "amount": 4, "wavelength": 260, "octaves": 5, "seed": 3},
        {"name": "north ridges", "kind": "noise", "amount": 30, "wavelength": 520, "octaves": 4, "seed": 9,
         "ridged": True, "outline": rect(-HALF, 520, HALF, HALF), "falloff": 160},
        {"name": "south terraces", "kind": "terrace", "amount": 5, "sharpness": 0.55, "strength": 0.7,
         "outline": rect(320, -700, 820, -380), "falloff": 40},
        {"name": "rain on the north slope", "kind": "erode", "amount": 1, "seed": 7,
         "outline": rect(-560, 70, -48, 582), "falloff": 24},
        {"name": "beck", "kind": "river", "path": river_path(), "amount": 1.2, "seed": 5, "falloff": 24},
        {"name": "valley road", "kind": "path", "path": road_path(), "amount": 0.08, "falloff": 14},
    ]


def stone_band(p):
    """The stones' strip either side of the river's middle: the banks, and the basin's shore."""
    return p["width"] / 2.0 + 10.0 + 120.0 * basin_share(p["x"])


def build_valley(tool, map_file):
    """The scene: flat ground, the recipe, the scatter. Returns (set_ground_recipe's result, seconds it took)."""
    tool("new_scene")
    tool("create_terrain", {"from": [-HALF, -HALF], "to": [HALF - 1, HALF - 1], "samples": 64, "height": 0})
    tool("set_terrain_material", {"base_color": [0.24, 0.27, 0.15], "roughness": 0.9})
    began = time.monotonic()
    made = tool("set_ground_recipe", {"steps": recipe(map_file)})
    seconds = time.monotonic() - began
    tool("create_kit", {"name": "tree", "pieces": [
        {"name": "trunk", "shape": "cube", "position": [0, 1.5, 0], "scale": [0.35, 3, 0.35],
         "base_color": [0.35, 0.25, 0.15], "roughness": 0.9},
        {"name": "crown", "shape": "sphere", "position": [0, 4.2, 0], "scale": [3, 3.4, 3],
         "base_color": [0.15, 0.4, 0.12], "roughness": 0.8, "sway": 0.3, "flutter": 1.5},
    ]})
    river = river_path()
    tool("add_scatter_layer", {"name": "stones", "items": [
        {"shape": "sphere", "scale": [0.4, 1.6], "base_color": [0.42, 0.4, 0.37], "roughness": 0.85, "sink": 0.3}],
        "spacing": 4, "density": 0.35, "outline": band(river, stone_band), "seed": 21})
    tool("add_scatter_layer", {"name": "road side", "items": [{"shape": "cube", "scale": [0.1, 0.1]}],
                               "spacing": 3, "density": 1, "outline": band(road_path(), lambda p: 4.0),
                               "seed": 22, "visible": False})
    tool("add_scatter_layer", {"name": "trees", "items": [{"kit": "tree", "scale": [0.8, 1.3]}],
                               "spacing": 5, "density": 0.75, "slope_max": 32, "seed": 23,
                               "avoid": [{"layer": "stones", "distance": 14}, {"layer": "road side", "distance": 8}]})
    tool("add_scatter_layer", {"name": "bushes", "items": [
        {"shape": "sphere", "scale": [0.6, 1.2], "base_color": [0.2, 0.33, 0.12], "roughness": 0.85, "sway": 0.2}],
        "spacing": 6, "density": 0.4, "slope_max": 30, "seed": 24,
        "avoid": [{"layer": "stones", "distance": 6}, {"layer": "road side", "distance": 5}]})
    return made, seconds


def recipe_failures(made, seconds, real_gpu):
    """What is wrong with what set_ground_recipe made, as it reports it."""
    failures = []
    if made.get("rivers_running_uphill"):
        failures.append(f"rivers run uphill: {made['rivers_running_uphill']}")
    if made.get("water_left_out"):
        failures.append(f"water left out: {made['water_left_out']}")
    water = made.get("water") or []
    if not any(name == "beck" or (name.startswith("beck ") and "pool" not in name) for name in water):
        failures.append(f"no river body made for the beck (water: {water})")
    if not any(name.startswith("beck pool") for name in water):
        failures.append(f"no lake made in the basin (water: {water})")
    most = RECIPE_SECONDS if real_gpu else SLOW_RECIPE_SECONDS
    if seconds > most:
        failures.append(f"the recipe took {seconds:.1f} s: over {most:.0f} s")
    return failures


def water_failures(bodies, lake_depth):
    """What is wrong with the water get_water lists (`bodies`), and the lake's deepest depth found."""
    failures = []
    ours = [w for w in bodies if w["name"].startswith("beck")]
    if any(not w.get("from_recipe") for w in ours):
        failures.append("water of the beck not marked as made by the recipe")
    if not any(w["kind"] == "lake" for w in ours):
        failures.append("no lake among the water")
    if not any(w["kind"] == "river" for w in ours):
        failures.append("no river among the water")
    if lake_depth is None or lake_depth < LAKE_DEPTH:
        failures.append(f"the lake is {lake_depth} m deep at most: under {LAKE_DEPTH} m")
    return failures


def road_failures(across):
    """`across`: lists of the ground's heights across the road at points along it."""
    failures = []
    for k, heights in enumerate(across):
        if None in heights:
            failures.append(f"no ground across the road at point {k}")
        elif max(heights) - min(heights) > ROAD_FLAT:
            failures.append(f"the road is not flat across at point {k}: "
                            f"{max(heights) - min(heights):.2f} m from side to side")
    return failures


def leg_of(stop, stops_low=LOW_STOPS):
    return "low" if stop < stops_low else "climb"


def flight_path(stops_low, stops_climb, ground, water):
    """Down the river low, then up and back, looking up the valley. `ground(points)` and `water(points)`
    give heights at [x, z] (water: None where there is none). Returns (position, look_at) a stop."""
    x0, x1 = RIVER_X[0] + 20.0, RIVER_X[-1] - 40.0
    xs = [x0 + (x1 - x0) * i / (stops_low - 1) for i in range(stops_low)]
    points = [[x, centre(x)] for x in xs]
    floor = [max(g if g is not None else 0.0, w if w is not None else -1e9)
             for g, w in zip(ground(points), water(points))]
    # (Held over what lies ahead: the camera never dives into a rise it is about to meet.)
    ahead = 12
    heights = [max(floor[i:i + ahead]) + LOW_OVER for i in range(len(floor))]
    path = []
    for (x, z), y in zip(points, heights):
        tx = x + 60.0
        path.append(([x, y, z], [tx, y - 8.0, centre(tx)]))
    last_x, last_y, last_z = path[-1][0]
    for i in range(stops_climb):
        u = smoothstep((i + 1) / stops_climb)
        x = last_x + 40.0 * u
        y = last_y + (CLIMB_TO - last_y) * u
        z = last_z + 150.0 * u
        # (Turning round as it rises: at the top it looks back up the valley, the lake below the shelf.)
        look_x = x + 60.0 - (x + 1000.0) * u
        path.append(([x, y, z], [look_x, y - 10.0 - 150.0 * u, centre(look_x)]))
    return path


def stop_trouble(frame):
    """What a frame read at a stop of the flight says went wrong: (overflowed or water dropped, a lake broken)."""
    water = frame["water"]
    overflowed = bool(frame["overflow"] or frame["voxels"]["overflow"] or frame["decal_overflow"] or
                      water["overflow"] or water["dropped"])
    return overflowed, bool(water["broken_lakes"])


def over_basin(position):
    return BASIN[0] <= position[0] <= BASIN[1]


def wait_scatter(editor, frames):
    scatter = None
    for _ in range(max(frames // 10, 1)):
        scatter = editor.tool("get_scatter")
        if scatter["building"] == 0 and scatter["far"]["building"] == 0:
            return scatter, True
        editor.hover(10)
    return scatter, False


def scatter_failures(scatter):
    failures = []
    # (The hidden layer, the road's side, places nothing drawn: it is there to be avoided, and not counted.)
    counts = {layer["name"]: layer.get("points", 0) for layer in scatter["layers"]}
    for name in ("stones", "trees", "bushes"):
        if not counts.get(name):
            failures.append(f"scatter layer {name}: nothing placed ({counts})")
    if scatter.get("cells_cut_short"):
        failures.append(f"{scatter['cells_cut_short']} scatter cells cut short or left out (the budget)")
    if scatter["far"].get("left_out"):
        failures.append(f"{scatter['far']['left_out']} far tiles left out")
    return failures


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    failures = []
    real_gpu = False
    editor = None
    folder = tempfile.mkdtemp(prefix="valley_gate_")
    map_file = os.path.join(folder, "valley.r16")
    try:
        began = time.monotonic()
        write_map(map_file)
        print(f"valley_gate: the height map written ({MAP_TEXELS}x{MAP_TEXELS}, {time.monotonic() - began:.1f} s)")
        editor = Editor(sys.argv[1], sys.argv[2:], "valley_gate", timeout=1100)
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"valley_gate: {info['adapter']} ({info['backend']})")
        real_gpu = editor.real_gpu()
        if not real_gpu:
            print("valley_gate: warning: not a real GPU, the timings mean nothing; the flight at half its stops")
        width, height = set_resolution(editor, *RESOLUTION)
        print(f"valley_gate: {width}x{height} pixels")
        if real_gpu and (width, height) != RESOLUTION:
            print(f"valley_gate: warning: the budget is for {RESOLUTION[0]}x{RESOLUTION[1]}")
        made, seconds = build_valley(tool, map_file)
        print(f"valley_gate: the recipe ({len(recipe(map_file))} steps over {(2 * HALF) ** 2 / 1e6:.1f} km2) took "
              f"{seconds:.1f} s; water made: {made.get('water')}")
        failures += recipe_failures(made, seconds, real_gpu)

        def ground(points):
            heights = []
            for i in range(0, len(points), 4096):
                heights += tool("get_terrain", {"points": points[i:i + 4096]})["heights"]
            return heights

        def water(points):
            levels = []
            for i in range(0, len(points), 4096):
                levels += [a["level"] if a else None for a in tool("get_water", {"points": points[i:i + 4096]})["at"]]
            return levels

        # The lake: its deepest water over the basin's middle.
        basin = [[x, centre(x)] for x in range(int(BASIN[0]), int(BASIN[1]), 5)]
        found = tool("get_water", {"points": basin})["at"]
        depths = [a["depth"] for a in found if a and a.get("depth") is not None and a["name"].startswith("beck pool")]
        lake_depth = max(depths) if depths else None
        print(f"valley_gate: the lake is {lake_depth} m deep at most along the basin's middle")
        failures += water_failures(tool("get_water")["water"], lake_depth)
        # The river's bed under what the map gave, and the road flat across.
        bed = [[x, centre(x)] for x in RIVER_X[1:-1]]
        cut = [valley_height(x, z) - h for (x, z), h in zip(bed, ground(bed)) if h is not None]
        if not cut or sum(cut) / len(cut) < BED_CUT:
            failures.append(f"the river's bed is not carved: {sum(cut) / max(len(cut), 1):.2f} m under the map on average")
        else:
            print(f"valley_gate: the river's bed lies {sum(cut) / len(cut):.2f} m under the map on average")
        across = []
        for x in (-600.0, -240.0, 120.0, 480.0):
            z = road_line(x)
            across.append(ground([[x, z + dz] for dz in (-2.0, -1.0, 0.0, 1.0, 2.0)]))
        failures += road_failures(across)

        stops_low = LOW_STOPS if real_gpu else LOW_STOPS // 2
        stops_climb = CLIMB_STOPS if real_gpu else CLIMB_STOPS // 2
        path = flight_path(stops_low, stops_climb, ground, water)
        tool("set_camera", {"position": path[0][0], "look_at": path[0][1]})
        tool("set_render_settings", ALL_ON)
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        scatter, caught_up = wait_scatter(editor, 12000)
        last, settled = settle(editor, 12000)
        scatter, caught_up = wait_scatter(editor, 3000)
        tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
        if not (caught_up and settled):
            failures.append(f"loading did not catch up: scatter building {scatter['building']}, "
                            f"voxels {last['voxels']['pending']} pending")
        print(f"valley_gate: loaded: " + ", ".join(f"{l['name']} {l.get('points', 0)}" for l in scatter["layers"]) +
              f" placed ({scatter['instances']} instances); {last['voxels']['bricks']} voxel bricks")
        failures += scatter_failures(scatter)
        overflow = []
        broken = []
        legs = {name: {"pending": 0} for name in ("low", "climb")}
        mirrored = []

        def each_stop(stop, frame):
            leg = legs[leg_of(stop, stops_low)]
            leg["pending"] = max(leg["pending"], frame["voxels"]["pending"])
            overflowed, lake_broken = stop_trouble(frame)
            if overflowed:
                overflow.append(stop)
            if lake_broken:
                broken.append(stop)
            if frame.get("planar_water") and stop < stops_low and over_basin(path[stop][0]):
                mirrored.append(stop)

        flown = editor.fly(path, each_stop, marks=(stops_low - 1,))
        times = frame_stats(flown)
        slow = slow_frames(flown, editor.slow, editor.typicals, editor.slow_over_ms,
                           leg=lambda stop: leg_of(stop, stops_low))
        if slow:
            print(f"valley_gate: {slow}")
        print(f"valley_gate: frame time over the flight ({times['frames']} frames sampled): {describe(times)}")
        cuts = [0, editor.marked[stops_low - 1], len(flown)]
        leg_times = {}
        for i, name in enumerate(("low", "climb")):
            leg_times[name] = frame_stats(flown[cuts[i]:cuts[i + 1]])
            print(f"valley_gate: flying {name}: {describe(leg_times[name])}; at most {legs[name]['pending']} voxel work")
        if overflow:
            failures.append(f"a list or pool overflowed or water was dropped at stops {overflow[:5]}")
        if broken:
            failures.append(f"a lake was broken (its shore crosses itself) at stops {broken[:5]}")
        print(f"valley_gate: the lake mirrored the valley at {len(mirrored)} stops over the basin")
        if not mirrored:
            failures.append("the lake was never mirrored (planar water) over the basin: the flight was timed without it")
        # Three pictures for a person to judge: down the river's fall, over the lake, and the valley from above.
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": "valley_gate_high"}})
        for name, x in (("river", 420.0), ("lake", -420.0)):
            stop = min(range(stops_low), key=lambda k: abs(path[k][0][0] - x))
            tool("set_camera", {"position": path[stop][0], "look_at": path[stop][1]})
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            settle(editor, 6000)
            tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
            editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"valley_gate_{name}"}})
        print("valley_gate: pictures saved: screenshots/valley_gate_river.png, valley_gate_lake.png, valley_gate_high.png")
        gpu = tool("get_engine_info").get("gpu", {})
        if gpu.get("passes"):
            passes = ", ".join(f"{p['name']} {p['ms']:.2f}" for p in gpu["passes"])
            print(f"valley_gate: GPU time in one frame at the end, looking down at the lake {gpu['frame_ms']:.2f} ms ({passes} ms)")
        if real_gpu:
            failures += speed_failures(times)
            failures += [f"{name} leg: {f}" for name, t in leg_times.items() for f in speed_failures(t)]
        editor.close()
    except Exception as error:
        failures.append(str(error))
        if editor is not None:
            editor.kill()
    finally:
        try:
            os.remove(map_file)
            os.rmdir(folder)
        except OSError:
            pass
    for failure in failures:
        print(f"valley_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("valley_gate: PASS" if real_gpu else "valley_gate: PASS (everything but speed: that needs a real GPU)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
