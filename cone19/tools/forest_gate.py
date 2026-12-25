#!/usr/bin/env python3
"""The forest gate: ten million trees on fifteen square kilometres, flown
over low and looked across from above.

    python3 tools/forest_gate.py <path to giant_editor> [editor options...]

Run it on a real GPU (the owner's PC), in a visible window (not --hidden,
which idles between frames). It builds four kilometres of rolling hills
and one scatter layer that places a tree every 1.22 m over a square of
3,872 m (15 km2: 10.07 million of them). That is far more than can be
drawn one by one: the scatter's budget (524,288 instances; a tree is two)
draws the trees nearest the camera, and every cell past where the budget
ends is a far tile (one block of data a 64 m cell, shown by the voxel far
field: docs/architecture.md, "Far scatter"). At 1920x1080, the most common
screen, with every feature on, it flies 1.2 km over the tree tops (about
90 m/s), then climbs to 600 m and looks across the whole forest. It passes
when:
- trees and tiles together stand for nearly all the trees the rules
  place (99 of 100 at least: the cells where the budget ends are drawn in
  part), before the flight and after it;
- no more instances are drawn than the budget, no tile was left out, and
  the far field begins where the trees drawn end (about 350 m off: past
  that everything small and still is voxels; looking down from high up
  the trees under the camera stay trees);
- the flight holds 60 fps without micro stutter (as the other gates:
  average under 16.7 ms, 99th percentile under 20.8 ms, at most one
  hitch), over the whole flight and over each leg;
- the scatter, the far tiles and the voxel world catch up after the
  flight, and nothing overflowed.
How far behind the far tiles and the voxel world fall is printed for each
leg, and the GPU's time by pass at the end. It saves two pictures
(screenshots/forest_gate_high.png and forest_gate_low.png) for a person to
judge how the forest looks where the trees drawn give way to tiles: the
gate measures speed and counts, not looks. No pass reads an earlier frame
(AGENTS.md rule 2).

The frame budget is the most common card's (an RTX 3060 class GPU): a
faster card passing says the forest is drawn and streamed without hitches,
not that the 3060 holds 60 fps. The GPU time printed at the end is the
number to judge that by.

On CI (the null device) the forest is one square kilometre at the same
density (the same paths at half the length and speed, a sixteenth of the work) and all is checked but
the speed.
"""
import math
import statistics
import os
import sys

from gate_common import Editor, describe, frame_stats, slow_frames, speed_failures
from n2_gate import ALL_ON, set_resolution, settle

RESOLUTION = (1920, 1080)
# GIANT_FOREST_TREES=made: trees made from rules (docs/architecture.md, "Trees made from rules")
# in the plain kit's place, to measure before they are the gate's own: 12 to 20 m trees 6 m
# apart over the same ground (some 420,000 of them), placed as instances to MADE_REACH and as
# far tiles past it, flown over higher.
MADE = os.environ.get("GIANT_FOREST_TREES") == "made"
MADE_REACH = 384.0
SPACING = 6.0 if MADE else 1.22  # metres between trees
HALF = 2048.0             # the ground: 4,096 m a side
FOREST_HALF = 1936.0      # the forest: 3,872 m a side, 15 km2
SMALL_HALF = 512.0        # (the null device: 1,024 m of ground,
SMALL_FOREST_HALF = 480.0  # 960 m of forest)
SAMPLES = 32
BUDGET = 524288           # ScatterPlacer::max_instances
PIECES = 2                # instances a tree draws (trunk, crown)
LOW_STOPS, CLIMB_STOPS = 400, 200
LOW_STEP = 3.0            # metres a stop on the low leg (two frames a stop: about 90 m/s)
LOW_OVER = 30.0 if MADE else 16.0  # metres over the ground (the trees are 8 m at most; made ones 23 m)
CLIMB_TO = 600.0
RELIEF = 120.0           # metres the hills' ground may lie under the ground below the camera, at most
LEAST_SHARE = 0.99        # of the trees the rules place, drawn or stood for
REACH_SLACK = 150.0       # metres the far field's start may be from where the budget's trees reach


def expected_trees(forest_half):
    """The trees the layer places: its grid's squares whose middle is in the area (jitter 0)."""
    side = 0
    k = math.floor(-forest_half / SPACING)
    while (k + 0.5) * SPACING <= forest_half:
        if (k + 0.5) * SPACING >= -forest_half:
            side += 1
        k += 1
    return side * side


def leg_of(stop):
    return "low" if stop < LOW_STOPS else "climb"


def flight_path(forest_half, ground):
    """Along x over the tree tops, then on and up, looking across the forest.
    `ground(points)` gives the ground's height at [x, z]. Returns (position, look_at) a stop."""
    x0 = -min(900.0, forest_half * 0.75)
    step = min(LOW_STEP, forest_half * 1.25 / LOW_STOPS)  # (a small forest: flown slower, within it)
    xs = []
    for i in range(LOW_STOPS + CLIMB_STOPS):
        xs.append(x0 + step * min(i, LOW_STOPS) + step / 3.0 * max(i - LOW_STOPS, 0))
    heights = ground([[x, 0.0] for x in xs])
    path = []
    for i, (x, h) in enumerate(zip(xs, heights)):
        if i < LOW_STOPS:
            y = h + LOW_OVER
            path.append(([x, y, 0.0], [x + 100.0, y - 6.0, 0.0]))
        else:
            u = (i - LOW_STOPS + 1) / CLIMB_STOPS
            u = u * u * (3.0 - 2.0 * u)
            y = h + LOW_OVER + (CLIMB_TO - LOW_OVER) * u
            # (Looking ahead and down, more as it rises: the whole forest to its far edge.)
            path.append(([x, y, 0.0], [x + 100.0, y - 6.0 - 30.0 * u, 20.0 * u]))
    return path


def build_forest(tool, half, forest_half):
    tool("new_scene")
    tool("create_terrain", {"from": [-half, -half], "to": [half - 1, half - 1], "samples": SAMPLES,
                            "hills": {"base": 20, "amplitude": 30, "size": 700, "octaves": 4, "seed": 5}})
    tool("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
    tool("create_kit", {"name": "tree", "pieces": [
        {"name": "trunk", "shape": "cube", "position": [0, 1.5, 0], "scale": [0.35, 3, 0.35],
         "base_color": [0.35, 0.25, 0.15], "roughness": 0.9},
        {"name": "crown", "shape": "sphere", "position": [0, 4.2, 0], "scale": [3, 3.4, 3],
         "base_color": [0.15, 0.4, 0.12], "roughness": 0.8, "sway": 0.3, "flutter": 1.5},
    ]})
    items = [{"kit": "tree", "scale": [0.8, 1.3]}]
    if MADE:
        tool("set_world_streaming", {"scatter_radius": MADE_REACH})
        items = []
        for kind, seed in (("broadleaf", 1), ("broadleaf", 2), ("broadleaf", 3), ("conifer", 1), ("conifer", 2)):
            name = f"{kind}{seed}"
            for part in ("wood", "leaves"):
                tool("import_mesh", {"path": f"@tree/{kind}/{seed}/{part}"})
            tool("create_kit", {"name": name, "pieces": [
                {"name": "wood", "mesh": f"@tree/{kind}/{seed}/wood", "sway": 0.15},
                {"name": "leaves", "mesh": f"@tree/{kind}/{seed}/leaves", "sway": 0.15},
            ]})
            items.append({"kit": name, "scale": [0.8, 1.25]})
    tool("add_scatter_layer", {"name": "forest", "items": items,
                               "spacing": SPACING, "density": 1, "jitter": 0,
                               "area": {"from": [-forest_half, -forest_half], "to": [forest_half, forest_half]},
                               "seed": 11})


def wait_forest(editor, frames):
    """Up to `frames` frames until the scatter and the far tiles have caught up.
    Returns (get_scatter, whether they did)."""
    scatter = None
    for _ in range(max(frames // 10, 1)):
        scatter = editor.tool("get_scatter")
        if scatter["building"] == 0 and scatter["far"]["building"] == 0 and scatter["far"]["tiles"] > 0:
            return scatter, True
        editor.hover(10)
    return scatter, False


def budget_reach():
    """How far from the camera (metres) the budget's trees reach in this forest: the disc that holds them."""
    return math.sqrt(BUDGET / PIECES * SPACING ** 2 / math.pi)


def forest_failures(scatter, expected, above=0.0):
    """What is wrong with the forest as get_scatter reports it, caught up."""
    failures = []
    far = scatter["far"]
    stood_for = scatter["points"] + far["points"]
    if stood_for < LEAST_SHARE * expected:
        failures.append(f"trees drawn ({scatter['points']}) and stood for by tiles ({far['points']}) are "
                        f"{stood_for} of the {expected} the rules place: under {LEAST_SHARE:.0%}")
    # (Made trees end at the scatter distance, where tiles are made a little ahead of the cells they
    # will stand for: counted twice there, under a hundredth of them.)
    if stood_for > expected * (1.01 if MADE else 1.0):
        failures.append(f"more trees drawn and stood for ({stood_for}) than the rules place ({expected})")
    if scatter["instances"] > BUDGET:
        failures.append(f"{scatter['instances']} instances drawn: over the budget of {BUDGET}")
    if far["left_out"]:
        failures.append(f"{far['left_out']} far tiles left out")
    if far["tiles"] == 0:
        failures.append("no far tiles held")
    edge, begins = far["budget_edge"], far["far_field_from"]
    if MADE:
        # (The scatter distance ends them, not the budget: no cell is cut short.)
        if begins is None or begins < MADE_REACH - 100.0 or begins > math.hypot(MADE_REACH, above):
            failures.append(f"the far field begins at {begins} m: not just before the scatter distance ({MADE_REACH:.0f} m)")
    elif edge is None or abs(edge - budget_reach()) > REACH_SLACK:
        failures.append(f"the nearest cell left to the tiles is {edge} m off: not where the budget's trees end, "
                        f"about {budget_reach():.0f} m (within {REACH_SLACK:.0f} m of it)")
    elif begins is None or begins < edge - 50.0 or begins > math.hypot(edge, above):
        # (Level with the forest it begins just before that cell; from `above` metres over the ground, at
        # most that far below as well.)
        failures.append(f"the far field begins at {begins} m: not just before the nearest tile ({edge:.0f} m off)")
    return failures


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    failures = []
    real_gpu = False
    editor = None
    try:
        editor = Editor(sys.argv[1], sys.argv[2:], "forest_gate", timeout=1700)
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"forest_gate: {info['adapter']} ({info['backend']})")
        real_gpu = editor.real_gpu()
        if not real_gpu:
            print("forest_gate: warning: not a real GPU, the timings mean nothing; a forest of one square kilometre")
        half, forest_half = (HALF, FOREST_HALF) if real_gpu else (SMALL_HALF, SMALL_FOREST_HALF)
        expected = expected_trees(forest_half)
        width, height = set_resolution(editor, *RESOLUTION)
        print(f"forest_gate: {width}x{height} pixels")
        if real_gpu and (width, height) != RESOLUTION:
            print(f"forest_gate: warning: the budget is for {RESOLUTION[0]}x{RESOLUTION[1]}")
        build_forest(tool, half, forest_half)
        print(f"forest_gate: the rules place {expected} trees on {(2 * forest_half) ** 2 / 1e6:.2f} km2")

        def ground(points):
            heights = []
            for i in range(0, len(points), 4096):
                heights += tool("get_terrain", {"points": points[i:i + 4096]})["heights"]
            return heights

        path = flight_path(forest_half, ground)
        tool("set_camera", {"position": path[0][0], "look_at": path[0][1]})
        tool("set_render_settings", ALL_ON)
        # Loading: more time a frame than the flight has (a loading screen would), then the flight's own.
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        scatter, caught_up = wait_forest(editor, 12000)
        last, settled = settle(editor, 12000)
        scatter, caught_up = wait_forest(editor, 3000)
        tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
        if not (caught_up and settled):
            failures.append(f"loading did not catch up: scatter building {scatter['building']}, far tiles "
                            f"building {scatter['far']['building']}, voxels {last['voxels']['pending']} pending")
        far = scatter["far"]
        print(f"forest_gate: loaded: {scatter['points']} trees placed ({scatter['instances']} instances, "
              f"{scatter['cells']} cells, {scatter['cells_cut_short']} cut short or left out), {far['tiles']} far "
              f"tiles standing for {far['points']} trees from {far['budget_edge']} m off; the far field begins at {far['far_field_from']} m; "
              f"{last['far_field']['culled']} of the instances placed are past that and shown as voxels; {last['voxels']['bricks']} voxel bricks")
        failures += [f"before the flight: {f}" for f in forest_failures(scatter, expected, LOW_OVER + RELIEF)]
        overflow = []
        legs = {name: {"tiles_building": 0, "pending": 0, "fewest_tiles": far["tiles"]} for name in ("low", "climb")}

        def each_stop(stop, frame):
            leg = legs[leg_of(stop)]
            leg["pending"] = max(leg["pending"], frame["voxels"]["pending"])
            if stop % 25 == 0:
                # (set_far_scatter with nothing to set: its report alone, where get_scatter counts every tree.)
                now = tool("set_far_scatter", {})
                leg["tiles_building"] = max(leg["tiles_building"], now["building"])
                leg["fewest_tiles"] = min(leg["fewest_tiles"], now["tiles"])
            if frame["overflow"] or frame["voxels"]["overflow"] or frame["decal_overflow"]:
                overflow.append(stop)

        flown = editor.fly(path, each_stop, marks=(LOW_STOPS - 1,))
        times = frame_stats(flown)
        slow = slow_frames(flown, editor.slow, editor.typicals, editor.slow_over_ms, leg=leg_of)
        if slow:
            print(f"forest_gate: {slow}")
        print(f"forest_gate: frame time over the flight ({times['frames']} frames sampled): {describe(times)}")
        # The main thread's time in a typical frame, by phase: with the budget full it is what to watch (a
        # mainstream CPU has less of it than the PC this runs on).
        if editor.typicals:
            names = sorted({n for _, phases, _ in editor.typicals for n in phases})
            typical = {n: statistics.median(phases.get(n, 0.0) for _, phases, _ in editor.typicals) for n in names}
            cpu = statistics.median(c for _, _, c in editor.typicals)
            most = sorted(typical.items(), key=lambda item: -item[1])[:8]
            print(f"forest_gate: the main thread's work in a typical frame: {cpu:.2f} ms (60 fps leaves 16.7 ms for it "
                  "and the GPU together); the parts that take most, in ms: " + ", ".join(f"{n} {ms:.2f}" for n, ms in most))
        cuts = [0, editor.marked[LOW_STOPS - 1], len(flown)]
        leg_times = {}
        for i, name in enumerate(("low", "climb")):
            leg = legs[name]
            leg_times[name] = frame_stats(flown[cuts[i]:cuts[i + 1]])
            print(f"forest_gate: flying {name}: {describe(leg_times[name])}; at most {leg['tiles_building']} groups "
                  f"of far tiles building, {leg['pending']} voxel work; never under {leg['fewest_tiles']} tiles")
            if leg["fewest_tiles"] == 0:
                failures.append(f"no far tile was held at some stop of the {name} leg")
        if overflow:
            failures.append(f"a list or pool overflowed at stops {overflow[:5]}")
        # What the flight left behind, given the loading budget to catch up.
        behind = editor.last_frame()
        print(f"forest_gate: behind when the flight ended: {behind['voxels']['pending']} voxel work, "
              f"{behind['gi']['waiting']} bricks to light, {behind['shadows']['waiting']} shadow pages")
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        scatter, caught_up = wait_forest(editor, 6000)
        last, settled = settle(editor, 12000)
        scatter, caught_up = wait_forest(editor, 3000)
        tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
        if not (caught_up and settled):
            failures.append(f"the forest did not catch up after the flight: scatter building {scatter['building']}, "
                            f"far tiles building {scatter['far']['building']}, voxels {last['voxels']}")
        far = scatter["far"]
        print(f"forest_gate: at the end: {scatter['points']} trees placed ({scatter['instances']} instances), "
              f"{far['tiles']} far tiles standing for {far['points']} trees; the far field begins at "
              f"{far['far_field_from']} m, {last['far_field']['culled']} of the instances placed past that and shown as voxels")
        failures += [f"after the flight: {f}" for f in forest_failures(scatter, expected, CLIMB_TO + RELIEF)]
        if not last["far_field"]["on"]:
            failures.append("the far field is not on")
        # Two pictures for a person to judge (the forest from above, and from over the tree tops where
        # the trees drawn give way to tiles): screenshots/forest_gate_high.png and forest_gate_low.png.
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": "forest_gate_high"}})
        low = path[LOW_STOPS // 2]
        tool("set_camera", {"position": low[0], "look_at": low[1]})
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        wait_forest(editor, 6000)
        settle(editor, 12000)
        tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": "forest_gate_low"}})
        print("forest_gate: pictures saved: screenshots/forest_gate_high.png, screenshots/forest_gate_low.png")
        gpu = tool("get_engine_info").get("gpu", {})
        if gpu.get("passes"):
            passes = ", ".join(f"{p['name']} {p['ms']:.2f}" for p in gpu["passes"])
            print(f"forest_gate: GPU time at the end {gpu['frame_ms']:.2f} ms ({passes} ms)")
        gi = editor.last_frame()["gi"]
        if gi["on"]:
            # The bounce light's time cap (gi_ms_per_frame): bricks lit a frame, the most allowed, and the
            # time a brick took as measured.
            print(f"forest_gate: bounce light: {gi['lit']} bricks lit a frame of {gi['allowed']} allowed; "
                  f"its time fitted as {gi['fixed_ms']:.2f} ms however few and {gi['ms_per_brick']:.4f} ms a brick; "
                  f"{gi['waiting']} waiting")
        if real_gpu:
            failures += speed_failures(times)
            failures += [f"{name} leg: {f}" for name, t in leg_times.items() for f in speed_failures(t)]
        editor.close()
    except Exception as error:
        failures.append(str(error))
        if editor is not None:
            editor.kill()
    for failure in failures:
        print(f"forest_gate: FAIL: {failure}", file=sys.stderr)
    if not failures:
        print("forest_gate: PASS" if real_gpu else "forest_gate: PASS (everything but speed: that needs a real GPU)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
