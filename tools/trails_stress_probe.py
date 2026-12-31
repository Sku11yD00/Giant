#!/usr/bin/env python3
"""Trails stress probe (thread "Build spline roads and stompable trails", 12-18): tries to break the ground
recipe's trail surface (roads piece 1). Sections (each can be run alone: python trails_stress_probe.py exe A C):
  A  scale: 1, 8, 32 and 64 trails of 1024 points each, crossing, over 2 km of hills: time to make, frames after
  B  live edits: one point of one trail moved 100 times, a width and a dip slid, then undone to the first ground
  C  extremes: widest, deepest, widest edge, every layer, a hairpin, a loop over itself, two points a metre
     apart, off the terrain's edge, up a cliff; bad values must be refused and leave the recipe as it was
  D  dense grass: four dense layers kept off 16 trails; a trail moved through the meadow 40 times
  E  stomps: 300 footprints and craters along trails while simulating, kept, then undone; stopping gives the
     ground back
  F  save and load: the recipe and the ground come back the same; 40 undos and redos
  G  pictures (a real GPU): a trail on a slope, a crossing, a hairpin, the widest, at noon and low sun
  H  pictures of roads (a real GPU): a road over hills, a crossing, a trail joining, then stomps on them
Rows to trails_stress_out/rows.jsonl.

    python trails_stress_probe.py giant_editor.exe [sections] [--backend null]"""
import json
import math
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

HALF = 1024


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, letters, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCDEFG")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "trails_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "trails_stress_probe", timeout=3000, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    problems = []
    real = editor.real_gpu()

    def row(name, **fields):
        fields["row"] = name
        log.write(json.dumps(fields) + "\n")
        log.flush()
        print("trails_stress:", name, json.dumps(fields)[:300], flush=True)

    def problem(text):
        problems.append(text)
        row("PROBLEM", text=text)

    def timed(name, arguments):
        start = time.monotonic()
        result = tool(name, arguments)
        return result, (time.monotonic() - start) * 1000.0

    def frames(count=120):
        """The frame times (ms) of `count` frames standing still."""
        recorded = editor.begin_frames()
        times = []
        editor.hover(count)
        times, recorded = editor.read_frames(times, recorded, 0)
        editor.end_frames(times)
        times = sorted(times[-count:]) or [0.0]
        return {"median": round(times[len(times) // 2], 3), "p99": round(times[int(len(times) * 0.99) - 1], 3),
                "max": round(times[-1], 3)}

    def gpu():
        g = tool("get_engine_info").get("gpu", {})
        return g.get("frame_ms")

    def heights(points):
        got = []
        for i in range(0, len(points), 4096):
            got += tool("get_terrain", {"points": points[i:i + 4096]})["heights"]
        return got

    def ground(size=HALF, hills=True, samples=64):
        tool("new_scene")
        how = {"from": [-size, -size], "to": [size - 1, size - 1], "samples": samples}
        if hills:
            how["hills"] = {"base": 20, "amplitude": 30, "size": 400, "octaves": 4, "seed": 7}
        else:
            how["height"] = 10
        tool("create_terrain", how)

    def wander(seed, count=1024, step=None, size=HALF, width=3.0):
        """A wandering trail of `count` points from one side toward the other."""
        r = random.Random(seed)
        step = step or (2.0 * size * 0.9) / count * 1.6
        angle = r.uniform(0, math.tau)
        x, z = -math.cos(angle) * size * 0.85, -math.sin(angle) * size * 0.85
        heading = angle
        points = []
        for _ in range(count):
            points.append({"x": round(x, 2), "z": round(z, 2), "width": width})
            heading += r.uniform(-0.25, 0.25)
            # (Pulled back toward the middle so it stays on the ground.)
            home = math.atan2(-z, -x)
            turn = (home - heading + math.pi) % math.tau - math.pi
            heading += turn * 0.02 * (math.hypot(x, z) / size) ** 2 * 4
            x += math.cos(heading) * step
            z += math.sin(heading) * step
            x, z = max(-size + 4, min(size - 5, x)), max(-size + 4, min(size - 5, z))
        # (No two points in a row at the same place.)
        kept = [points[0]]
        for p in points[1:]:
            if math.hypot(p["x"] - kept[-1]["x"], p["z"] - kept[-1]["z"]) > 0.5:
                kept.append(p)
        return kept

    def trail(name, path, **more):
        step = {"kind": "path", "name": name, "path": path, "surface": "trail", "layer": 1, "falloff": 4}
        step.update(more)
        return step

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            problem(f"section {label} stopped: {e}")

    def section_a():
        for count in (1, 8, 32, 64):
            ground()
            cam_h = heights([[0, 0]])[0] or 0
            tool("set_camera", {"position": [0, cam_h + 40, 0], "look_at": [200, cam_h, 200]})
            before = frames() if real else None
            steps = [trail(f"trail {k}", wander(k)) for k in range(count)]
            metres = sum(math.hypot(b["x"] - a["x"], b["z"] - a["z"]) for s in steps
                         for a, b in zip(s["path"], s["path"][1:]))
            made, ms = timed("set_ground_recipe", {"steps": steps})
            editor.hover(30)
            after = frames() if real else None
            again, again_ms = timed("set_ground_recipe", {"steps": steps})  # (nothing changed: should be near free)
            row(f"A {count} trails", metres=round(metres), make_ms=round(ms), same_again_ms=round(again_ms, 1),
                frames_before=before, frames_after=after, gpu_ms=gpu())
            # (A command's answer waits for a frame, and the list itself is sent and read again:
            # only what it costs past a command that does nothing counts.)
            idle = min(timed("get_engine_info", {})[1] for _ in range(5))
            if again_ms - idle > max(50.0, ms * 0.2):
                problem(f"A: giving the same {count} trails again took {again_ms:.0f} ms (first time {ms:.0f})")
            saved, save_ms = timed("save_scene", {"path": os.path.join(out, f"a{count}.json").replace("\\", "/")})
            row(f"A {count} trails saved", save_ms=round(save_ms),
                bytes=os.path.getsize(os.path.join(out, f"a{count}.json")))

    def section_b():
        ground(size=512)
        base = wander(3, count=256, size=512)
        others = [trail(f"other {k}", wander(20 + k, count=256, size=512)) for k in range(7)]
        tool("set_ground_recipe", {"steps": others + [trail("moved", base)]})
        watch = [[p["x"], p["z"]] for p in base[::8]]
        first = heights(watch)
        costs = []
        for k in range(100):
            path = [dict(p) for p in base]
            path[128]["x"] += math.sin(k * 0.3) * 20
            path[128]["z"] += math.cos(k * 0.3) * 20
            _, ms = timed("set_ground_recipe", {"steps": others + [trail("moved", path)]})
            costs.append(ms)
            editor.hover(1)
        costs.sort()
        row("B point moved 100 times", median_ms=round(costs[50], 1), p99_ms=round(costs[98], 1), max_ms=round(costs[-1], 1))
        slid = []
        for k in range(40):
            _, ms = timed("set_ground_recipe", {"steps": others + [trail("moved", base, dip=0.05 * k, edge=0.4 * k)]})
            slid.append(ms)
        slid.sort()
        row("B dip and edge slid 40 times", median_ms=round(slid[20], 1), max_ms=round(slid[-1], 1))
        tool("set_ground_recipe", {"steps": others + [trail("moved", base)]})
        back = heights(watch)
        worst = max(abs(a - b) for a, b in zip(first, back) if a is not None and b is not None)
        row("B ground after edits", worst_difference_m=round(worst, 5))
        if worst > 0.01:
            problem(f"B: after 140 edits and the first recipe again the ground differs by {worst:.3f} m")
        for _ in range(141):
            tool("undo")
        gone = tool("get_ground_recipe")["steps"]
        row("B undone", steps_left=len(gone))

    def section_c():
        ground(size=256)
        line = [{"x": -200 + 10 * k, "z": 0.0, "width": 3.0} for k in range(41)]
        cases = {
            "widest 64 m": trail("t", [dict(p, width=64.0) for p in line]),
            "deepest dip 2 m": trail("t", line, dip=2.0),
            "edge 16 m": trail("t", line, edge=16.0),
            "edge 0": trail("t", line, edge=0.0),
            "layer 7": trail("t", line, layer=7),
            "layer 0": trail("t", line, layer=0),
            "grade 0.01": trail("t", line, amount=0.01),
            "grade 1": trail("t", line, amount=1.0),
            "falloff 256": trail("t", line, falloff=256),
            "falloff 0": trail("t", line, falloff=0),
            "hairpin": trail("t", [{"x": 0, "z": 0, "width": 4}, {"x": 100, "z": 0, "width": 4},
                                   {"x": 101, "z": 1, "width": 4}, {"x": 0, "z": 2, "width": 4}]),
            "loop over itself": trail("t", [{"x": 60 * math.cos(a * 0.2), "z": 60 * math.sin(a * 0.2), "width": 5}
                                            for a in range(80)]),
            "figure of eight": trail("t", [{"x": 80 * math.sin(a * 0.1), "z": 50 * math.sin(a * 0.2), "width": 6}
                                           for a in range(126)]),
            "two points 1 m apart": trail("t", [{"x": 0, "z": 0, "width": 3}, {"x": 1, "z": 0, "width": 3}]),
            "wider than long": trail("t", [{"x": 0, "z": 0, "width": 64}, {"x": 2, "z": 0, "width": 64}]),
            "off the edge": trail("t", [{"x": -400 + 20 * k, "z": 100, "width": 4} for k in range(41)]),
            "widths 0.1 to 64": trail("t", [dict(p, width=0.1 if k % 2 else 64.0) for k, p in enumerate(line)]),
            "1024 points 0.6 m apart": trail("t", [{"x": -250 + 0.6 * k, "z": 30 * math.sin(k * 0.05), "width": 2}
                                                   for k in range(800)]),
            "same point twice": trail("t", [line[0], dict(line[0]), line[1]]),
            "strength 0.5": trail("t", line, strength=0.5),
            "turned off": trail("t", line, enabled=False),
        }
        for name, step in cases.items():
            try:
                _, ms = timed("set_ground_recipe", {"steps": [step]})
                at = heights([[p["x"], p["z"]] for p in step["path"]])
                bad = [h for h in at if h is not None and not (-1000 < h < 1000)]
                paint = tool("get_terrain", {"points": [[step["path"][0]["x"], step["path"][0]["z"]]]}).get("paint")
                row(f"C {name}", ms=round(ms), saved_paint=paint)
                if bad:
                    problem(f"C {name}: wild heights {bad[:3]}")
                editor.hover(5)
            except Exception as e:  # noqa: BLE001
                row(f"C {name}", refused=str(e)[:200])
        # (The saved paint must stay untouched: a trail's paint is drawn over, never stored.)
        if tool("get_terrain").get("painted_tiles"):
            problem("C: trails left paint stored in the terrain")
        good = [trail("good", line)]
        tool("set_ground_recipe", {"steps": good})
        kept = json.dumps(tool("get_ground_recipe")["steps"], sort_keys=True)
        wrong = {
            "width 65": trail("t", [dict(p, width=65.0) for p in line]),
            "width 0": trail("t", [dict(p, width=0.0) for p in line]),
            "width -3": trail("t", [dict(p, width=-3.0) for p in line]),
            "dip 3": trail("t", line, dip=3.0),
            "dip -1": trail("t", line, dip=-1.0),
            "edge 17": trail("t", line, edge=17.0),
            "layer 8": trail("t", line, layer=8),
            "layer -1": trail("t", line, layer=-1),
            "layer 1.5": trail("t", line, layer=1.5),
            "surface lava": trail("t", line, surface="lava"),
            "one point": trail("t", line[:1]),
            "no points": trail("t", []),
            "1025 points": trail("t", [{"x": -250 + 0.4 * k, "z": 0, "width": 2} for k in range(1025)]),
            "x a string": trail("t", [{"x": "a", "z": 0, "width": 3}, line[1]]),
            "x huge": trail("t", [{"x": 1e30, "z": 0, "width": 3}, line[1]]),
            "longer than 65536 m": trail("t", [{"x": -40000.0, "z": 0, "width": 3}, {"x": 40000.0, "z": 0, "width": 3}]),
            "trail on a river": dict(trail("t", line), kind="river"),
        }
        for name, step in wrong.items():
            try:
                tool("set_ground_recipe", {"steps": good + [step]})
                now = tool("get_ground_recipe")["steps"]
                row(f"C bad: {name}", taken=True, step=json.dumps(now[-1])[:160] if len(now) > 1 else None)
                problem(f"C: a trail with {name} was taken")
                tool("set_ground_recipe", {"steps": good})
            except Exception as e:  # noqa: BLE001
                row(f"C bad: {name}", refused=str(e)[-140:])
                if json.dumps(tool("get_ground_recipe")["steps"], sort_keys=True) != kept:
                    problem(f"C: the refused trail with {name} changed the recipe")

    def section_d():
        ground(size=256, hills=False)
        for k, (name, spacing, reach) in enumerate((("short", 0.25, 160), ("tall", 0.3, 200),
                                                    ("flowers", 0.7, 120), ("shrubs", 2.0, 256))):
            tool("add_scatter_layer", {"name": name, "dense": True, "reach": reach, "spacing": spacing,
                                       "density": 0.8, "seed": 11 + k,
                                       "items": [{"shape": "cube", "scale": [0.2, 0.5], "base_color": [0.2, 0.4, 0.1]}]})
        tool("set_camera", {"position": [0, 13, 0], "look_at": [60, 10, 60]})
        editor.hover(60)
        before = frames() if real else None
        steps = [trail(f"trail {k}", wander(40 + k, count=128, size=256)) for k in range(16)]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        editor.hover(60)
        row("D 16 trails through four dense layers", make_ms=round(ms), frames_before=before,
            frames_after=frames() if real else None, gpu_ms=gpu())
        costs = []
        spikes = []
        for k in range(40):
            path = [{"x": -200 + 10 * j, "z": -100 + 5 * k + 10 * math.sin(j * 0.4), "width": 4} for j in range(41)]
            _, ms = timed("set_ground_recipe", {"steps": steps + [trail("moving", path)]})
            costs.append(ms)
            editor.hover(2)
            if real:
                spikes.append(tool("get_render_settings")["last_frame"].get("frame_ms"))
        costs.sort()
        row("D a trail moved through the meadow 40 times", median_ms=round(costs[20], 1), max_ms=round(costs[-1], 1),
            worst_frame_ms=max([s for s in spikes if s] or [0]))
        scatter = tool("get_scatter")
        row("D scatter after", layers=len(scatter.get("layers", [])),
            keys=[k for k in scatter if "mask" in k or "dense" in k][:8])

    def section_e():
        ground(size=256, hills=False)
        steps = [trail(f"trail {k}", wander(60 + k, count=128, size=256), dip=0.3) for k in range(8)]
        tool("set_ground_recipe", {"steps": steps})
        watch = [[p["x"], p["z"]] for s in steps for p in s["path"][::4]]
        first = heights(watch)
        tool("set_camera", {"position": [0, 60, 0], "look_at": [50, 10, 50]})
        tool("simulate", {"on": True})
        editor.hover(30)
        r = random.Random(5)
        costs = []
        for k in range(300):
            p = r.choice(r.choice(steps)["path"])
            how = {"point": [p["x"] + r.uniform(-2, 2), 0, p["z"] + r.uniform(-2, 2)]}
            if k % 3:
                how.update(radius=r.uniform(0.3, 2.5), depth=r.uniform(0.05, 0.8), stretch=2.5, yaw=r.uniform(0, 360))
            else:
                how.update(radius=r.uniform(3, 40), depth=r.uniform(0.5, 12))
            _, ms = timed("dent_ground", how)
            costs.append(ms)
            if k % 10 == 0:
                editor.hover(1)
        costs.sort()
        row("E 300 dents on trails", median_ms=round(costs[150], 1), p99_ms=round(costs[296], 1), max_ms=round(costs[-1], 1),
            frames=frames() if real else None)
        # (A recipe edit while dented and simulating.)
        try:
            _, ms = timed("set_ground_recipe", {"steps": steps[:4]})
            row("E recipe changed while dented", ms=round(ms))
            tool("undo")
        except Exception as e:  # noqa: BLE001
            row("E recipe changed while dented", refused=str(e)[-160:])
        kept, ms = timed("keep_damage", {})
        row("E kept", ms=round(ms), tiles=kept.get("tiles"))
        dented = heights(watch)
        moved = sum(1 for a, b in zip(first, dented) if a is not None and b is not None and abs(a - b) > 0.01)
        tool("undo")
        tool("simulate", {"on": False})
        editor.hover(10)
        back = heights(watch)
        worst = max(abs(a - b) for a, b in zip(first, back) if a is not None and b is not None)
        row("E after undo and stop", watched=len(watch), dented=moved, worst_difference_m=round(worst, 5))
        if worst > 0.001:
            problem(f"E: the ground did not come back after keeping, undoing and stopping: {worst:.3f} m off")
        # (Trails made again over kept dents.)
        tool("simulate", {"on": True})
        for k in range(20):
            p = steps[0]["path"][k * 5]
            tool("dent_ground", {"point": [p["x"], 0, p["z"]], "radius": 6, "depth": 3})
        tool("keep_damage", {})
        tool("simulate", {"on": False})
        _, ms = timed("set_ground_recipe", {"steps": [trail("trail 0", steps[0]["path"], dip=0.5)] + steps[1:]})
        at = heights([[steps[0]["path"][k * 5]["x"], steps[0]["path"][k * 5]["z"]] for k in range(20)])
        row("E trail edited over kept craters", ms=round(ms), heights=[round(h, 2) for h in at[:6] if h is not None])

    def section_f():
        ground(size=512)
        steps = [trail(f"trail {k}", wander(80 + k, count=512, size=512), dip=0.1 + 0.05 * k, edge=0.5 + k,
                       layer=1 + k % 7) for k in range(12)]
        tool("set_ground_recipe", {"steps": steps})
        watch = [[p["x"], p["z"]] for s in steps for p in s["path"][::16]]
        first = heights(watch)
        told = json.dumps(tool("get_ground_recipe")["steps"], sort_keys=True)
        path = os.path.join(out, "f.json").replace("\\", "/")
        _, save_ms = timed("save_scene", {"path": path})
        tool("new_scene")
        _, load_ms = timed("load_scene", {"path": path})
        editor.hover(20)
        again = json.dumps(tool("get_ground_recipe")["steps"], sort_keys=True)
        back = heights(watch)
        worst = max((abs(a - b) for a, b in zip(first, back) if a is not None and b is not None), default=None)
        row("F saved and loaded", save_ms=round(save_ms), load_ms=round(load_ms), bytes=os.path.getsize(path),
            same_recipe=again == told, worst_difference_m=worst)
        if again != told:
            problem("F: the recipe read back differs from the one saved")
        if worst is None or worst > 0.001:
            problem(f"F: the ground read back differs by {worst} m")
        # (A second save must be the same bytes.)
        second = os.path.join(out, "f2.json").replace("\\", "/")
        tool("save_scene", {"path": second})
        if open(path, "rb").read() != open(second, "rb").read():
            problem("F: saving the loaded scene gives different bytes")
        costs = []
        tool("set_ground_recipe", {"steps": steps[:6]})
        for _ in range(20):
            _, a = timed("undo", {})
            _, b = timed("redo", {})
            costs += [a, b]
        costs.sort()
        row("F 40 undos and redos of six trails", median_ms=round(costs[20], 1), max_ms=round(costs[-1], 1))
        tool("undo")
        back = heights(watch)
        worst = max(abs(a - b) for a, b in zip(first, back) if a is not None and b is not None)
        if worst > 0.001:
            problem(f"F: after the undos the ground differs by {worst:.4f} m")

    def section_g():
        if not real:
            row("G skipped", why="no real GPU")
            return
        ground(size=256)
        steps = [
            trail("slope", [{"x": -200 + 10 * k, "z": 40 * math.sin(k * 0.3), "width": 3} for k in range(41)], dip=0.2),
            trail("cross", [{"x": 30 * math.sin(k * 0.3), "z": -200 + 10 * k, "width": 4} for k in range(41)], layer=2),
            trail("hairpin", [{"x": 100, "z": 100, "width": 3}, {"x": 180, "z": 100, "width": 3},
                              {"x": 182, "z": 103, "width": 3}, {"x": 100, "z": 106, "width": 3}]),
            trail("widest", [{"x": -200, "z": -150, "width": 64}, {"x": 0, "z": -150, "width": 64},
                             {"x": 200, "z": -180, "width": 8}], edge=16),
        ]
        tool("set_ground_recipe", {"steps": steps})
        tool("add_scatter_layer", {"name": "grass", "dense": True, "reach": 160, "spacing": 0.3, "density": 0.9,
                                   "items": [{"shape": "cube", "scale": [0.1, 0.5], "base_color": [0.2, 0.45, 0.1]}]})
        # (Eyes well over the grass: from 2 m a 3 m trail hides behind it.)
        views = {"slope": ([-60, 9, 30], [40, 0, -20]), "crossing": ([15, 7, 25], [-10, 0, -20]),
                 "hairpin": ([150, 0, 120], [185, 0, 102]), "widest": ([-100, 0, -100], [0, 0, -160]),
                 "above": ([0, 220, 0], [1, 0, 0])}
        for hour in (12, 18.3):
            tool("set_time", {"on": True, "hours": hour, "day": 172, "latitude": 48, "speed": 1.0})
            for name, (position, look) in views.items():
                h = heights([[position[0], position[2]], [look[0], look[2]]])
                eye = [position[0], (h[0] or 0) + (position[1] or 2.0), position[2]]
                tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.5, look[2]]})
                time.sleep(1.5)
                editor.hover(30)
                tool("capture_screenshot", {"max_width": 1920, "file_name": f"trails_{name}_{str(hour).replace('.', 'p')}"})
                row(f"G {name} at {hour}", gpu_ms=gpu(), frames=frames(60))

    def section_h():
        """Pictures of roads (a real GPU): a road over hills, a crossing, a trail joining, then stomps on them."""
        if not real:
            row("H skipped", why="no real GPU")
            return
        ground(size=256)

        def road(name, path, **more):
            step = {"kind": "path", "name": name, "path": path, "surface": "road", "layer": 1, "falloff": 6}
            step.update(more)
            return step

        steps = [
            road("main road", [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]),
            road("side road", [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)],
                 road={"color": [0.16, 0.15, 0.14]}),
            trail("path", [{"x": -150 + 6 * k, "z": -120 + 5 * k + 12 * math.sin(k * 0.5), "width": 2.5} for k in range(30)]),
        ]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        row("H roads made", ms=round(ms))
        tool("add_scatter_layer", {"name": "grass", "dense": True, "reach": 160, "spacing": 0.3, "density": 0.9,
                                   "items": [{"shape": "cube", "scale": [0.1, 0.5], "base_color": [0.2, 0.45, 0.1]}]})
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        main_road = steps[0]["path"]

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.5, look[2]]})
            time.sleep(1.5)
            editor.hover(30)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"roads_{name}"})
            row(f"H {name}", gpu_ms=gpu(), frames=frames(60), roads=tool("get_terrain").get("roads"))

        a, b, c = main_road[10], main_road[14], main_road[20]
        shot("along", [a["x"], 1.7, a["z"]], [b["x"], 0, b["z"]])
        shot("bend_high", [b["x"] - 30, 25, b["z"] - 40], [c["x"], 0, c["z"]])
        shot("crossing", [steps[1]["path"][18]["x"] + 25, 8, steps[1]["path"][18]["z"] - 25],
             [steps[1]["path"][20]["x"], 0, steps[1]["path"][20]["z"]])
        shot("above", [0, 200, 0], [1, 0, 0])
        # (Stomps: footprints along the road, a crater across it, one on the trail.)
        tool("simulate", {"on": True})
        editor.hover(30)
        for k in range(6):
            p = main_road[11 + k // 2]
            q = main_road[12 + k // 2]
            t = (k % 2) * 0.5
            x, z = p["x"] + (q["x"] - p["x"]) * t, p["z"] + (q["z"] - p["z"]) * t
            _, ms = timed("dent_ground", {"point": [x + (1.5 if k % 2 else -1.5), 0, z], "radius": 1.2, "depth": 0.45,
                                         "stretch": 2.5, "yaw": 80})
            row(f"H footprint {k}", ms=round(ms, 1))
            editor.hover(5)
        shot("footprints", [a["x"], 3.0, a["z"]], [b["x"], 0, b["z"]])
        _, ms = timed("dent_ground", {"point": [c["x"], 0, c["z"]], "radius": 7, "depth": 2.5})
        row("H crater on the road", ms=round(ms, 1))
        editor.hover(30)
        shot("crater", [c["x"] - 16, 6, c["z"] - 12], [c["x"], 0, c["z"]])
        shot("crater_close", [c["x"] - 9, 2.2, c["z"] + 3], [c["x"], 0, c["z"]])
        t = steps[2]["path"][12]
        tool("dent_ground", {"point": [t["x"], 0, t["z"]], "radius": 1.2, "depth": 0.4, "stretch": 2.5, "yaw": 40})
        tool("dent_ground", {"point": [t["x"] + 5, 0, t["z"] + 4], "radius": 3, "depth": 1.2})
        editor.hover(30)
        shot("trail_mud", [t["x"] - 8, 4, t["z"] - 8], [t["x"] + 3, 0, t["z"] + 2])
        tool("simulate", {"on": False})
        editor.hover(20)
        shot("after_stop", [c["x"] - 16, 6, c["z"] - 12], [c["x"], 0, c["z"]])

    def section_i():
        """Pictures of everything together (a real GPU): worn roads and a trail with trailside scatter, a baked
        stretch that stays while the rest changes, then stomps on live and baked parts."""
        if not real:
            row("I skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        steps = [
            {"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1, "falloff": 6,
             "wear": 0.7},
            {"kind": "path", "name": "side road", "surface": "road", "layer": 1, "falloff": 6, "wear": 0.3,
             "path": [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]},
            trail("path", [{"x": -150 + 6 * k, "z": -120 + 5 * k + 12 * math.sin(k * 0.5), "width": 2.5}
                           for k in range(30)], wear=0.8),
        ]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        row("I roads made", ms=round(ms))
        tool("add_scatter_layer", {"name": "grass", "dense": True, "reach": 160, "spacing": 0.3, "density": 0.9,
                                   "items": [{"shape": "cube", "scale": [0.1, 0.5], "base_color": [0.2, 0.45, 0.1]}]})
        grey, brown = [0.42, 0.41, 0.4], [0.3, 0.2, 0.12]
        _, ms = timed("add_scatter_biome", {"preset": "trailside", "items": {
            "rocks": [{"shape": "sphere", "scale": [0.3, 0.9], "base_color": grey}],
            "roots": [{"shape": "cube", "scale": [0.2, 0.5], "base_color": brown}],
            "sticks": [{"shape": "cube", "scale": [0.08, 0.2], "base_color": brown}],
            "pebbles": [{"shape": "sphere", "scale": [0.05, 0.15], "base_color": grey}]}})
        row("I trailside made", ms=round(ms))
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.5, look[2]]})
            time.sleep(1.5)
            editor.hover(60)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"all_{name}"})
            row(f"I {name}", gpu_ms=gpu(), frames=frames(60), roads=tool("get_terrain").get("roads"))

        a, b, c = main_path[10], main_path[14], main_path[20]
        t = steps[2]["path"][12]
        shot("road_along", [a["x"], 1.7, a["z"]], [b["x"], 0, b["z"]])
        shot("road_edge", [b["x"] + 2, 1.2, b["z"] - 7], [b["x"] + 8, 0, b["z"] + 1])
        shot("road_high", [b["x"] - 30, 25, b["z"] - 40], [c["x"], 0, c["z"]])
        shot("trail", [t["x"] - 8, 2.0, t["z"] - 8], [t["x"] + 3, 0, t["z"] + 2])
        shot("above", [0, 200, 0], [1, 0, 0])
        # (Bake the main road's first half, then change the rules and the path: the baked half stays.)
        baked, ms = timed("bake_path", {"name": "main road", "mode": "stretch", "from": 0, "to": 250})
        row("I bake 250 m", ms=round(ms), decals=baked.get("decals"), items=baked.get("items"), length=baked.get("length"))
        nxt, ms = timed("bake_path", {"name": "main road", "mode": "next", "length": 64})
        row("I bake next 64 m", ms=round(ms), decals=nxt.get("decals"), items=nxt.get("items"))
        recipe = tool("get_ground_recipe")["steps"]
        recipe[0]["wear"] = 0.1
        for p in recipe[0]["path"][30:]:
            p["z"] += 12
        _, ms = timed("set_ground_recipe", {"steps": recipe})
        row("I rules changed with a baked stretch", ms=round(ms))
        shot("baked_along", [a["x"], 1.7, a["z"]], [b["x"], 0, b["z"]])
        shot("baked_high", [b["x"] - 30, 25, b["z"] - 40], [c["x"], 0, c["z"]])
        # (Stomps: footprints and a crater on the baked road, a footprint and a crater on the live trail.)
        tool("simulate", {"on": True})
        editor.hover(30)
        for k in range(6):
            p, q = main_path[11 + k // 2], main_path[12 + k // 2]
            f = (k % 2) * 0.5
            x, z = p["x"] + (q["x"] - p["x"]) * f, p["z"] + (q["z"] - p["z"]) * f
            _, ms = timed("dent_ground", {"point": [x + (3.5 if k % 2 else -3.5), 0, z], "radius": 1.2, "depth": 0.45,
                                         "stretch": 2.5, "yaw": 80})
            row(f"I footprint {k}", ms=round(ms, 1))
            editor.hover(5)
        shot("footprints", [a["x"], 3.0, a["z"]], [b["x"], 0, b["z"]])
        _, ms = timed("dent_ground", {"point": [c["x"], 0, c["z"] + 3], "radius": 7, "depth": 2.5})
        row("I crater on the baked road", ms=round(ms, 1))
        editor.hover(30)
        shot("crater", [c["x"] - 16, 6, c["z"] - 12], [c["x"], 0, c["z"]])
        shot("crater_close", [c["x"] - 9, 2.2, c["z"] + 3], [c["x"], 0, c["z"]])
        shot("crater_steep", [c["x"] + 3, 1.5, c["z"] - 9], [c["x"] + 1, -1.5, c["z"] + 1])
        tool("dent_ground", {"point": [t["x"], 0, t["z"]], "radius": 1.2, "depth": 0.4, "stretch": 2.5, "yaw": 40})
        tool("dent_ground", {"point": [t["x"] + 5, 0, t["z"] + 4], "radius": 3, "depth": 1.2})
        editor.hover(30)
        shot("trail_stomped", [t["x"] - 8, 4, t["z"] - 8], [t["x"] + 3, 0, t["z"] + 2])
        tool("simulate", {"on": False})
        editor.hover(20)
        shot("after_stop", [c["x"] - 16, 6, c["z"] - 12], [c["x"], 0, c["z"]])
        gone, ms = timed("unbake_path", {"name": "main road"})
        row("I unbake", ms=round(ms), removed=gone.get("removed"))
        shot("unbaked_along", [a["x"], 1.7, a["z"]], [b["x"], 0, b["z"]])

    def section_j():
        """Pictures of a road's soft edge and of roads joining (a real GPU): the edge close, a crossing, from far,
        then the same edge hard (soft_edge 0)."""
        if not real:
            row("J skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]

        def steps(soft):
            return [
                {"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1, "falloff": 6,
                 "road": {"soft_edge": soft}},
                {"kind": "path", "name": "side road", "surface": "road", "layer": 1, "falloff": 6,
                 "road": {"soft_edge": soft, "color": [0.2, 0.19, 0.18]},
                 "path": [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]},
            ]
        # (A soft edge frays into the ground's layers: the ground needs some.)
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.32, 0.08], "tiling": 4.0},
                                               {"base_color": [0.45, 0.36, 0.24], "tiling": 4.0}]})
        _, ms = timed("set_ground_recipe", {"steps": steps(1.0)})
        row("J roads made", ms=round(ms), layers=len(tool("get_terrain").get("layers", [])))
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(1.5)
            editor.hover(60)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"soft_{name}"})
            row(f"J {name}", gpu_ms=gpu(), frames=frames(60))

        b = main_path[14]

        def views(tag):
            shot(f"edge_close_{tag}", [b["x"] - 1, 1.0, b["z"] - 6.5], [b["x"] + 3, 0, b["z"] - 3.5])
            shot(f"edge_above_{tag}", [b["x"], 6, b["z"] - 3.6], [b["x"] + 0.5, 0, b["z"] - 3.5])
            shot(f"edge_along_{tag}", [main_path[10]["x"], 1.7, main_path[10]["z"] - 3], [b["x"], 0, b["z"] - 3])
            shot(f"cross_close_{tag}", [-6, 3, -62], [5, 0, -49])
            shot(f"cross_above_{tag}", [5, 22, -50], [5.5, 0, -49])
            shot(f"far_{tag}", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
        views("soft")
        _, ms = timed("set_ground_recipe", {"steps": steps(0.5)})
        row("J half soft", ms=round(ms))
        shot("edge_close_half", [b["x"] - 1, 1.0, b["z"] - 6.5], [b["x"] + 3, 0, b["z"] - 3.5])
        _, ms = timed("set_ground_recipe", {"steps": steps(0.0)})
        row("J hard", ms=round(ms))
        views("hard")

    def section_k():
        """What a dark streak on a road's surface is made by (a real GPU): the same view with shadows, occlusion,
        bounce light and edge samples off in turn, and each debug view."""
        if not real:
            row("K skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.32, 0.08], "tiling": 4.0},
                                               {"base_color": [0.45, 0.36, 0.24], "tiling": 4.0}]})
        tool("set_ground_recipe", {"steps": [{"kind": "path", "name": "main road", "path": main_path,
                                              "surface": "road", "layer": 1, "falloff": 6}]})
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        b = main_path[14]

        def shot(name, position=None, look=None):
            position = position or [b["x"] - 1, 1.0, b["z"] - 6.5]
            look = look or [b["x"] + 3, 0, b["z"] - 3.5]
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(1.0)
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"streak_{name}"})
            row(f"K {name}")
        shot("base")
        shot("nearer", [b["x"] - 0.5, 0.6, b["z"] - 4.5], [b["x"] + 2, 0, b["z"] - 1.5])
        shot("above", [b["x"] + 1, 5, b["z"] - 2.1], [b["x"] + 1.3, 0, b["z"] - 2])
        for key in ("shadows", "ambient_occlusion", "gi", "multisampling", "reflections", "screen_space_reflections"):
            try:
                tool("set_render_settings", {key: False})
                shot(f"no_{key}")
                tool("set_render_settings", {key: True})
            except Exception as error:  # (a setting this build does not know)
                row(f"K {key} refused", why=str(error)[:120])
        for hours in (9, 12):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 48, "speed": 1.0})
            shot(f"hour_{hours}")

    def section_l():
        """More on the dark streak (a real GPU): the view in each debug view, from other heights, and with the
        road's far part left out."""
        if not real:
            row("L skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.32, 0.08], "tiling": 4.0},
                                               {"base_color": [0.45, 0.36, 0.24], "tiling": 4.0}]})

        def road(path):
            tool("set_ground_recipe", {"steps": [{"kind": "path", "name": "main road", "path": path,
                                                  "surface": "road", "layer": 1, "falloff": 6}]})
        road(main_path)
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        b = main_path[14]

        def shot(name, up=1.0):
            position = [b["x"] - 1, up, b["z"] - 6.5]
            look = [b["x"] + 3, 0, b["z"] - 3.5]
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(1.0)
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"streak2_{name}"})
            row(f"L {name}", eye=eye, ground=h)
        shot("base")
        for view in ("clusters", "triangles", "lod_levels", "lighting"):
            tool("set_render_settings", {"debug_view": view})
            shot(view)
        tool("set_render_settings", {"debug_view": "lit"})
        for up in (0.7, 1.3, 1.6, 2.5):
            shot(f"up_{str(up).replace('.', 'p')}", up)
        road(main_path[:19])
        shot("near_part_only")
        road(main_path[8:19])
        shot("short")
        road(main_path)
        tool("set_water", {"on": False}) if False else None
        row("L terrain", terrain={k: v for k, v in tool("get_terrain").items() if k in ("roads", "water", "tiles", "spacing")})

    def section_m():
        """The dark streak with every on/off render setting flipped in turn (a real GPU)."""
        if not real:
            row("M skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(8, 19)]
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.32, 0.08], "tiling": 4.0},
                                               {"base_color": [0.45, 0.36, 0.24], "tiling": 4.0}]})
        tool("set_ground_recipe", {"steps": [{"kind": "path", "name": "main road", "path": main_path,
                                              "surface": "road", "layer": 1, "falloff": 6}]})
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        b = main_path[6]
        position = [b["x"] - 1, 1.0, b["z"] - 6.5]
        look = [b["x"] + 3, 0, b["z"] - 3.5]
        h = heights([[position[0], position[2]], [look[0], look[2]]])
        eye = [position[0], (h[0] or 0) + position[1], position[2]]
        tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})

        def shot(name):
            time.sleep(0.8)
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"streak3_{name}"})
        shot("base")
        settings = tool("get_render_settings")
        flags = sorted(k for k, v in settings.items() if isinstance(v, bool))
        row("M flags", flags=flags)
        for key in flags:
            try:
                tool("set_render_settings", {key: not settings[key]})
                shot(key)
                tool("set_render_settings", {key: settings[key]})
            except Exception as error:
                row(f"M {key} refused", why=str(error)[:120])
        shot("base_again")

    def section_o():
        """The thin dark line across a crossing, from above, with every on/off render setting flipped in turn,
        then with the roads' edges hard and with the roads given the other way round (a real GPU)."""
        if not real:
            row("O skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        side_path = [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]

        def steps(soft, swapped=False):
            roads = [{"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1,
                      "falloff": 6, "road": {"soft_edge": soft}},
                     {"kind": "path", "name": "side road", "path": side_path, "surface": "road", "layer": 1,
                      "falloff": 6, "road": {"soft_edge": soft}}]
            return roads[::-1] if swapped else roads
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.32, 0.08], "tiling": 4.0},
                                               {"base_color": [0.45, 0.36, 0.24], "tiling": 4.0}]})
        tool("set_ground_recipe", {"steps": steps(1.0)})
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        h = heights([[5, -50], [5.5, -49]])
        tool("set_camera", {"position": [5, (h[0] or 0) + 22, -50], "look_at": [5.5, (h[1] or 0) + 0.2, -49]})

        def shot(name):
            time.sleep(0.8)
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"line_{name}"})
        shot("base")
        settings = tool("get_render_settings")
        flags = sorted(k for k, v in settings.items() if isinstance(v, bool))
        row("O flags", flags=flags)
        for key in flags:
            try:
                tool("set_render_settings", {key: not settings[key]})
                shot(key)
                tool("set_render_settings", {key: settings[key]})
            except Exception as error:
                row(f"O {key} refused", why=str(error)[:120])
        for name, hours in (("hour_9", 9), ("hour_12", 12)):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 48, "speed": 1.0})
            shot(name)
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        tool("set_ground_recipe", {"steps": steps(0.0)})
        shot("hard_edges")
        tool("set_ground_recipe", {"steps": steps(1.0, swapped=True)})
        shot("swapped")
        tool("set_ground_recipe", {"steps": steps(1.0)[:1]})
        shot("one_road")
        tool("set_ground_recipe", {"steps": steps(1.0)})
        shot("base_again")

    def section_n():
        """Pictures of soft road edges on a ground of real scans (a real GPU): TRAILS_FAB names a folder beside
        the probe with one folder a surface (unpacked texture sets; local test files, never committed)."""
        fab = os.environ.get("TRAILS_FAB", "")
        if not real or not fab:
            row("N skipped", why="no real GPU" if not real else "TRAILS_FAB not set")
            return
        here = os.path.dirname(os.path.abspath(__file__))

        def find(folder, words):
            for root, _, names in os.walk(folder):
                for name in sorted(names):
                    low = name.lower()
                    if low.endswith((".png", ".jpg", ".jpeg")) and any(w in low for w in words):
                        return os.path.relpath(os.path.join(root, name), here).replace("\\", "/")
            return ""
        base = os.path.join(here, fab)
        surfaces = sorted(d for d in os.listdir(base) if os.path.isdir(os.path.join(base, d)))
        scans = {}
        for name in surfaces:
            folder = os.path.join(base, name)
            col = find(folder, ("basecolor", "albedo", "diffuse"))
            if not col:
                continue
            maps = {"base_color": col}
            nor = find(folder, ("normal",))
            rgh = find(folder, ("_roughness.",))
            amb = find(folder, ("_ao", "occlusion"))
            if nor:
                maps["normal"] = nor
            if rgh:
                maps["roughness"] = rgh
            if amb:
                maps["occlusion"] = amb
            scans[name] = {"base_color": [1, 1, 1], "tiling": 2.0, "maps": maps,
                           "relief_map": find(folder, ("displacement", "height"))}
        row("N scans", found=sorted(scans))
        if len(scans) < 2:
            problems.append("N: fewer than two scans found")
            return

        def pick(words, other):
            for name in scans:
                if any(w in name.lower() for w in words) and name != other:
                    return name
            return next(n for n in scans if n != other)
        under = pick(("forest", "dirt"), "")
        shoulder = pick(("gravel", "desert"), under)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        steps = [
            {"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1, "falloff": 6},
            {"kind": "path", "name": "side road", "surface": "road", "layer": 1, "falloff": 6,
             "path": [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]},
        ]
        b = main_path[14]

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(2.0)
            editor.hover(90)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"scan_{name}"})
            row(f"N {name}", gpu_ms=gpu(), frames=frames(60))

        def views(tag):
            shot(f"edge_close_{tag}", [b["x"] - 1, 1.0, b["z"] - 6.5], [b["x"] + 3, 0, b["z"] - 3.5])
            shot(f"edge_walk_{tag}", [b["x"] - 4, 1.7, b["z"] - 1], [b["x"] + 6, 0, b["z"] - 9])
            shot(f"edge_above_{tag}", [b["x"], 6, b["z"] - 3.6], [b["x"] + 0.5, 0, b["z"] - 3.5])
            shot(f"edge_along_{tag}", [main_path[10]["x"], 1.7, main_path[10]["z"] - 3], [b["x"], 0, b["z"] - 3])
            shot(f"cross_close_{tag}", [-6, 3, -62], [5, 0, -49])
            shot(f"cross_above_{tag}", [5, 22, -50], [5.5, 0, -49])
            shot(f"far_{tag}", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
        for tag, relief in (("flat", 0.0), ("relief", 0.3)):
            ground(size=256)
            layers = []
            for name in (under, shoulder):
                layer = {k: v for k, v in scans[name].items() if k != "relief_map"}
                if relief > 0.0 and scans[name]["relief_map"]:
                    layer["relief"] = relief
                    layer["relief_map"] = scans[name]["relief_map"]
                layers.append(layer)
            _, ms = timed("set_terrain_layers", {"layers": layers})
            row(f"N layers {tag}", ms=round(ms), under=under, shoulder=shoulder)
            tool("set_terrain_relief", {"on": relief > 0.0, "detail": 6, "reach": 1})
            _, ms = timed("set_ground_recipe", {"steps": steps})
            row(f"N roads {tag}", ms=round(ms))
            tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
            time.sleep(6.0)  # (the scans' images arrive)
            views(tag)
            if tag == "flat":
                hard = [dict(s, road={"soft_edge": 0.0}) for s in steps]
                tool("set_ground_recipe", {"steps": hard})
                shot("edge_close_hard", [b["x"] - 1, 1.0, b["z"] - 6.5], [b["x"] + 3, 0, b["z"] - 3.5])
                shot("edge_above_hard", [b["x"], 6, b["z"] - 3.6], [b["x"] + 0.5, 0, b["z"] - 3.5])

    def section_p():
        """Pictures of roads wearing real road textures, where they cross (a real GPU): TRAILS_ROADS names a
        folder beside the probe with one folder a road surface, TRAILS_FAB the ground scans as in N (all local
        test files, never committed)."""
        fab = os.environ.get("TRAILS_FAB", "")
        roads_dir = os.environ.get("TRAILS_ROADS", "")
        if not real or not roads_dir:
            row("P skipped", why="no real GPU" if not real else "TRAILS_ROADS not set")
            return
        here = os.path.dirname(os.path.abspath(__file__))

        def find(folder, words, never=()):
            for root, _, names in os.walk(folder):
                for name in sorted(names):
                    low = name.lower()
                    if (low.endswith((".png", ".jpg", ".jpeg", ".tga")) and any(w in low for w in words)
                            and not any(w in low for w in never)):
                        return os.path.relpath(os.path.join(root, name), here).replace("\\", "/")
            return ""

        def maps_of(folder):
            col = find(folder, ("basecolor", "base_color", "albedo", "diffuse", "_color", "_bc.", "_d."))
            if not col:
                return None
            maps = {"base_color": col}
            packed = find(folder, ("ormh", "_orm", "_arm", "occlusionroughnessmetal"))
            for key, words, never in (("normal", ("normal", "_n.", "_nrm"), ()),
                                      ("roughness", ("roughness", "_r."), ("ormh", "_orm")),
                                      ("occlusion", ("_ao", "ambient", "occlusion"), ("ormh", "_orm", "roughnessmetal")),
                                      ("metallic", ("metallic", "metalness"), ("ormh", "_orm", "roughnessmetal"))):
                got = find(folder, words, never)
                if got:
                    maps[key] = got
            if packed and "roughness" not in maps:
                maps["roughness_metal"] = packed
                maps.setdefault("occlusion", packed)
            # (A set made for Unreal has its normal map's green pointing down: TRAILS_GREEN_DOWN names
            # the folders, by a word each, comma separated; "all" for every one.)
            down = [w for w in os.environ.get("TRAILS_GREEN_DOWN", "").lower().split(",") if w]
            if "normal" in maps and any(w == "all" or w in os.path.basename(folder).lower() for w in down):
                maps["normal_green_down"] = True
            return maps
        base = os.path.join(here, roads_dir)
        looks = {}
        pictures = os.environ.get("TRAILS_P") == "picture"  # (the exporter's images as they are: NAME_D_cut.png + NAME_N.png)
        if pictures:
            for file in sorted(os.listdir(base)):
                if file.endswith("_D_cut.png"):
                    name = file[:-len("_D_cut.png")]
                    looks[name] = {"base_color": f"{roads_dir}/{file}"}
                    if os.path.isfile(os.path.join(base, name + "_N.png")):
                        looks[name].update(normal=f"{roads_dir}/{name}_N.png", normal_green_down=True)
                    row(f"P maps {name}", maps=looks[name])
        for name in [] if pictures else sorted(os.listdir(base)):
            if os.path.isdir(os.path.join(base, name)):
                maps = maps_of(os.path.join(base, name))
                row(f"P maps {name}", maps=maps)
                if maps:
                    looks[name] = maps
        if not looks:
            problems.append("P: no road textures found")
            return
        ground(size=256)
        layers = []
        if fab and os.path.isdir(os.path.join(here, fab)):
            for name in sorted(os.listdir(os.path.join(here, fab))):
                folder = os.path.join(here, fab, name)
                if os.path.isdir(folder) and any(w in name.lower() for w in ("forest", "gravel")):
                    got = maps_of(folder)
                    if got:
                        layers.append({"base_color": [1, 1, 1], "tiling": 2.0,
                                       "maps": {k: v for k, v in got.items() if k in ("base_color", "normal", "roughness", "occlusion")}})
        if len(layers) >= 2:
            try:
                tool("set_terrain_layers", {"layers": layers[:2]})
            except Exception as error:
                row("P ground scans refused", why=str(error)[:160])
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        side_path = [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]
        slant_path = [{"x": -150 + 6 * k, "z": -120 + 5.0 * k, "width": 6} for k in range(41)]
        b = main_path[14]

        def roads(first, second, tiling=4.0, soft=1.0, third=None):
            def look(name):
                return {"color": [1, 1, 1], "roughness": 0.8, "tiling": tiling, "maps": looks[name], "soft_edge": soft}
            out = [{"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1,
                    "falloff": 6, "road": look(first)},
                   {"kind": "path", "name": "side road", "path": side_path, "surface": "road", "layer": 1,
                    "falloff": 6, "road": look(second)}]
            if third:
                out.append({"kind": "path", "name": "slant road", "path": slant_path, "surface": "road", "layer": 1,
                            "falloff": 6, "road": look(third)})
            return out

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(2.0)
            editor.hover(90)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"tex_{name}"})
            row(f"P {name}", gpu_ms=gpu(), frames=frames(60))
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        # (The real sky is only drawn once the weather is set: without this the roads mirror a flat blue.)
        tool("set_weather", {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15, "cloud_cover": 0.2})
        names = sorted(looks)
        first_set = True
        if pictures:
            clear = {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15, "cloud_cover": 0.2}
            tee_path = [{"x": 66 + 4 * k, "z": 50 * math.sin(26 * 0.22) - 8 * k, "width": 6} for k in range(12)]
            t = tee_path[0]
            for name in names:
                steps = roads(name, name, third=name)
                steps.append({"kind": "path", "name": "tee road", "path": tee_path, "surface": "road", "layer": 1,
                              "falloff": 6, "road": dict(steps[0]["road"])})
                tool("set_ground_recipe", {"steps": steps})
                time.sleep(8.0)
                # (Blocks of a known grey and of asphalt's own dark grey beside the road: is the road as bright as its image?)
                h = heights([[b["x"], b["z"] - 6], [b["x"] + 2, b["z"] - 6]])
                blocks = [tool("create_entity", {"shape": "cube", "position": [b["x"] + 2 * i, (h[i] or 0) + 0.1, b["z"] - 6], "scale": [1.5, 0.4, 1.5],
                                                 "base_color": [c, c, c], "roughness": 0.8})["id"] for i, c in enumerate((0.2, 0.1))]
                # (The view's middle lies over the panels: aimed so both blocks and the road's edge stand in what is seen of it.)
                shot(f"{name}_pic_grey", [b["x"] + 1, 10, b["z"] - 12], [b["x"] + 1, 0, b["z"] - 7])
                if not name.endswith("_01"):  # (a pack's other images: how each lies, and one crossing)
                    shot(f"{name}_pic_above", [b["x"], 16, b["z"] - 12], [b["x"], 0, b["z"]])
                    shot(f"{name}_pic_cross_above", [5, 22, -50], [5.5, 0, -49])
                    tool("delete_entities", {"ids": blocks})
                    continue
                shot(f"{name}_pic_along", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
                shot(f"{name}_pic_above", [b["x"], 16, b["z"] - 12], [b["x"], 0, b["z"]])
                shot(f"{name}_pic_cross_close", [-6, 3, -62], [5, 0, -49])
                shot(f"{name}_pic_cross_above", [5, 22, -50], [5.5, 0, -49])
                shot(f"{name}_pic_cross_far", [-60, 14, -100], [5, 0, -49])
                shot(f"{name}_pic_tee_above", [t["x"] + 2, 20, t["z"] - 6], [t["x"] + 2, 0, t["z"] - 3])
                tool("delete_entities", {"ids": blocks})
            tool("set_weather", {**clear, "precipitation": 0.8, "wetness": 1.0, "cloud_cover": 1.0})
            time.sleep(8.0)
            shot(f"{names[-1]}_pic_wet_cross", [5, 22, -50], [5.5, 0, -49])
            return
        if os.environ.get("TRAILS_P") == "strip":  # images a whole road wide (turned and rolled: roadtex_strip)
            clear = {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15, "cloud_cover": 0.2}
            for name in names:
                steps = roads(name, name, third=name)
                for s in steps:
                    s["road"] = dict(s["road"], tiling=s["path"][0]["width"])
                tool("set_ground_recipe", {"steps": steps})
                time.sleep(8.0)
                shot(f"{name}_strip_along", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
                shot(f"{name}_strip_close", [b["x"] - 1, 1.3, b["z"] - 5.5], [b["x"] + 3, 0, b["z"] - 1.5])
                shot(f"{name}_strip_above", [b["x"], 16, b["z"] - 12], [b["x"], 0, b["z"]])
                shot(f"{name}_strip_cross_close", [-6, 3, -62], [5, 0, -49])
                shot(f"{name}_strip_cross_above", [5, 22, -50], [5.5, 0, -49])
                tool("set_weather", {**clear, "precipitation": 0.8, "wetness": 1.0, "cloud_cover": 1.0})
                time.sleep(8.0)
                shot(f"{name}_strip_wet", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
                tool("set_weather", clear)
                time.sleep(4.0)
            return
        if os.environ.get("TRAILS_P") == "dry":  # a short look: dry (automatic), as the image has it, and wet
            dry = {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15, "cloud_cover": 0.2}

            def three(tag):
                shot(f"{tag}_along", [main_path[10]["x"], 1.7, main_path[10]["z"] - 3], [b["x"], 0, b["z"] - 3])
                shot(f"{tag}_cross_close", [-6, 3, -62], [5, 0, -49])
                shot(f"{tag}_cross_above", [5, 22, -50], [5.5, 0, -49])
            for name in names:
                tool("set_ground_recipe", {"steps": roads(name, name, third=name)})
                time.sleep(8.0)
                three(f"{name}_dry")
                steps = roads(name, name, third=name)
                for s in steps:
                    s["road"] = dict(s["road"], dry_roughness=0)
                tool("set_ground_recipe", {"steps": steps})
                time.sleep(3.0)
                three(f"{name}_asimage")
                tool("set_ground_recipe", {"steps": roads(name, name, third=name)})
                tool("set_weather", {**dry, "precipitation": 0.8, "wetness": 1.0, "cloud_cover": 1.0})
                time.sleep(8.0)
                three(f"{name}_wet")
                tool("set_weather", dry)
                time.sleep(4.0)
            return
        for at, name in enumerate(names):
            try:
                _, ms = timed("set_ground_recipe", {"steps": roads(name, name, third=name)})
            except Exception as error:
                problems.append(f"P: {name} refused: {str(error)[:160]}")
                continue
            row(f"P roads {name}", ms=round(ms))
            time.sleep(8.0 if first_set else 5.0)  # (the images arrive)
            first_set = False
            shot(f"{name}_cross_above", [5, 22, -50], [5.5, 0, -49])
            shot(f"{name}_cross_close", [-6, 3, -62], [5, 0, -49])
            shot(f"{name}_cross_walk", [-22, 1.7, -46.5], [10, 0, -49])
            shot(f"{name}_cross_feet", [1, 1.2, -55], [6, 0, -49])
            shot(f"{name}_edge_close", [b["x"] - 1, 1.0, b["z"] - 6.5], [b["x"] + 3, 0, b["z"] - 3.5])
            shot(f"{name}_along", [main_path[10]["x"], 1.7, main_path[10]["z"] - 3], [b["x"], 0, b["z"] - 3])
            shot(f"{name}_far", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
            if at == 0:
                tool("set_ground_recipe", {"steps": roads(name, name, soft=0.0, third=name)})
                time.sleep(2.0)
                shot(f"{name}_cross_above_hard", [5, 22, -50], [5.5, 0, -49])
                tool("set_ground_recipe", {"steps": roads(name, name, tiling=1.5, third=name)})
                time.sleep(2.0)
                shot(f"{name}_cross_above_tiling1p5", [5, 22, -50], [5.5, 0, -49])
                shot(f"{name}_cross_feet_tiling1p5", [1, 1.2, -55], [6, 0, -49])
        if len(names) >= 2:  # two different surfaces meeting
            for first, second in ((names[0], names[-1]), (names[-1], names[0])):
                tool("set_ground_recipe", {"steps": roads(first, second, third=second)})
                time.sleep(5.0)
                shot(f"mix_{first}_x_{second}_above", [5, 22, -50], [5.5, 0, -49])
                shot(f"mix_{first}_x_{second}_close", [-6, 3, -62], [5, 0, -49])
        # where the slanted road meets the main one (a crossing at an angle): found by the nearest points
        best = min(((p["x"] - q["x"]) ** 2 + (p["z"] - q["z"]) ** 2, p) for p in slant_path for q in main_path)[1]
        tool("set_ground_recipe", {"steps": roads(names[0], names[0], third=names[0])})
        time.sleep(4.0)
        shot("slant_cross_above", [best["x"], 24, best["z"] - 1], [best["x"] + 0.5, 0, best["z"]])
        shot("slant_cross_close", [best["x"] - 12, 3, best["z"] - 10], [best["x"], 0, best["z"]])
        # the wear (cracks, patches, potholes) spawned along the textured roads, then stomps on them
        for at, name in enumerate(names[:2]):
            worn = [dict(s, wear=1.0) for s in roads(name, name, third=name)]
            _, ms = timed("set_ground_recipe", {"steps": worn})
            time.sleep(6.0)
            row(f"P wear {name}", ms=round(ms), roads=tool("get_terrain").get("roads"))
            shot(f"wear_{name}_cross_above", [5, 22, -50], [5.5, 0, -49])
            shot(f"wear_{name}_cross_close", [-6, 3, -62], [5, 0, -49])
            shot(f"wear_{name}_cross_feet", [1, 1.2, -55], [6, 0, -49])
            shot(f"wear_{name}_along", [main_path[10]["x"], 1.7, main_path[10]["z"] - 3], [b["x"], 0, b["z"] - 3])
            shot(f"wear_{name}_above_road", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
        tool("simulate", {"on": True})
        time.sleep(1.0)
        worst = 0.0
        for k in range(24):  # footprints up the main road, through the crossing
            q = main_path[16 + k % 8]
            _, ms = timed("dent_ground", {"point": [q["x"] + (1.5 if k % 2 else -1.5) + 0.4 * k, 0, q["z"]],
                                          "radius": 1.2, "depth": 0.45, "stretch": 2.5, "yaw": 20})
            worst = max(worst, ms)
        _, big = timed("dent_ground", {"point": [5, 0, -49], "radius": 7, "depth": 2.5})
        time.sleep(3.0)
        row("P stomps", worst_footprint_ms=round(worst, 1), crater_ms=round(big, 1), frames=frames(120),
            roads=tool("get_terrain").get("roads"))
        shot("stomp_cross_above", [5, 26, -50], [5.5, 0, -49])
        shot("stomp_cross_close", [-8, 4, -64], [5, 0, -49])
        shot("stomp_cross_rim", [-3, 1.7, -58], [5, -1, -49])
        tool("simulate", {"on": False})

    def section_q():
        """Long roads thick with picture decals (a real GPU): the probe draws its own pothole and crack pictures
        (colour with an outline, and a height image) beside itself, adds any in TRAILS_DECALS (a folder beside the
        probe, one folder a decal; local test files, never committed), lays them every few metres along 5 km of
        roads, and looks: does a pothole sink, how many are drawn, what a flight along them costs, and whether
        any pops in on the way to it."""
        if not real:
            row("Q skipped", why="no real GPU")
            return
        import struct
        import zlib
        here = os.path.dirname(os.path.abspath(__file__))
        made = os.path.join(here, "trails_decals_made")
        os.makedirs(made, exist_ok=True)

        def png(path, size, channels, pixel):
            raw = bytearray()
            for y in range(size):
                raw.append(0)
                for x in range(size):
                    raw.extend(pixel(x, y))
            def chunk(kind, data):
                return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
            head = struct.pack(">IIBBBBB", size, size, 8, {1: 0, 4: 6}[channels], 0, 0, 0)
            with open(path, "wb") as f:
                f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))
        r = random.Random(5)
        size = 256
        noise = [[r.random() for _ in range(size)] for _ in range(size)]
        lobes = [(r.uniform(0, math.tau), r.uniform(0.04, 0.12), k) for k in range(2, 7)]

        def hole(x, y):  # 0 outside to 1 at the middle, a ragged rim
            dx, dz = (x + 0.5) / size * 2 - 1, (y + 0.5) / size * 2 - 1
            a = math.atan2(dz, dx)
            rim = 0.72 + sum(amp * math.sin(k * a + ph) for ph, amp, k in lobes)
            return max(0.0, min(1.0, (rim - math.hypot(dx, dz)) / 0.25))
        png(os.path.join(made, "pothole_color.png"), size, 4,
            lambda x, y: (int(40 + 50 * noise[y][x]), int(36 + 45 * noise[y][x]), int(32 + 40 * noise[y][x]),
                          int(255 * min(1.0, hole(x, y) * 3))))
        png(os.path.join(made, "pothole_height.png"), size, 1,
            lambda x, y: (int(204 * (1 - hole(x, y) ** 0.7) + 10 * noise[y][x] * hole(x, y)),))
        line = [0.5 + 0.18 * math.sin(k * 0.05) + 0.05 * math.sin(k * 0.31 + 1) for k in range(size)]

        def crack(x, y):
            return max(0.0, 1 - abs((y + 0.5) / size - line[x]) / 0.02) * min(1.0, x / 20, (size - 1 - x) / 20)
        png(os.path.join(made, "crack_color.png"), size, 4,
            lambda x, y: (18, 17, 16, int(255 * crack(x, y))))
        png(os.path.join(made, "crack_height.png"), size, 1, lambda x, y: (int(204 * (1 - crack(x, y))),))
        rel = "trails_decals_made/"
        pictures = [
            {"maps": {"base_color": rel + "pothole_color.png"}, "height_map": rel + "pothole_height.png",
             "height_surface": 0.8, "depth": 0.15, "size": 1.6, "spread": 0.5, "every": 4, "turn": 1},
            {"maps": {"base_color": rel + "crack_color.png"}, "height_map": rel + "crack_height.png",
             "height_surface": 0.8, "depth": 0.04, "size": 3.0, "spread": 0.4, "every": 3, "turn": 0.3},
        ]

        def find(folder, words, never=()):
            for root, _, names in os.walk(folder):
                for name in sorted(names):
                    low = name.lower()
                    if (low.endswith((".png", ".jpg", ".jpeg", ".tga")) and any(w in low for w in words)
                            and not any(w in low for w in never)):
                        return os.path.relpath(os.path.join(root, name), here).replace("\\", "/")
            return ""
        extra = os.environ.get("TRAILS_DECALS", "")
        if extra and os.path.isdir(os.path.join(here, extra)):
            for name in sorted(os.listdir(os.path.join(here, extra))):
                folder = os.path.join(here, extra, name)
                if not os.path.isdir(folder):
                    continue
                col = find(folder, ("basecolor", "base_color", "albedo", "diffuse", "_color", "_bc.", "_d."))
                if not col:
                    continue
                maps = {"base_color": col}
                for key, words in (("normal", ("normal", "_n.", "_nrm")), ("roughness", ("roughness", "_r.")),
                                   ("opacity", ("opacity", "alpha", "mask"))):
                    got = find(folder, words)
                    if got:
                        maps[key] = got
                picture = {"maps": maps, "size": 2.0, "spread": 0.4, "every": 6, "turn": 1}
                high = find(folder, ("height", "displacement", "_h.", "_disp"))
                if high:
                    picture.update(height_map=high, height_surface=0.5, depth=0.08)
                row(f"Q decal {name}", picture=picture)
                pictures.append(picture)
        ground(size=1024)
        long_road = [{"x": -950 + 19 * k, "z": 120 * math.sin(k * 0.11), "width": 8} for k in range(101)]
        second = [{"x": -950 + 19 * k, "z": 300 + 90 * math.sin(k * 0.13 + 1), "width": 7} for k in range(101)]
        third = [{"x": 200 * math.sin(k * 0.09), "z": -950 + 19 * k, "width": 6} for k in range(101)]

        def steps(pics, wear=1.0):
            return [{"kind": "path", "name": f"road {i}", "path": path, "surface": "road", "layer": 1, "falloff": 6,
                     "wear": wear, "wear_pictures": pics} for i, path in enumerate((long_road, second, third))]

        def stats():
            info = tool("get_engine_info")
            return {"gpu_ms": info.get("gpu", {}).get("frame_ms"), "decals": editor.last_frame().get("decals"),
                    "roads": tool("get_terrain").get("roads")}

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(2.0)
            editor.hover(90)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"dec_{name}"})
            row(f"Q {name}", frames=frames(60), **stats())
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        a = long_road[50]
        tool("set_camera", {"position": [a["x"], 60, a["z"] - 20], "look_at": [a["x"], 20, a["z"]]})
        try:
            _, ms = timed("set_ground_recipe", {"steps": steps([])})
        except Exception as error:
            problem(f"Q: plain worn roads refused: {str(error)[:200]}")
            return
        time.sleep(8.0)
        row("Q no pictures", ms=round(ms), frames=frames(120), **stats())
        try:
            _, ms = timed("set_ground_recipe", {"steps": steps(pictures)})
        except Exception as error:
            problem(f"Q: wear pictures refused: {str(error)[:200]}")
            return
        time.sleep(10.0)
        row("Q with pictures", ms=round(ms), kinds=len(pictures), frames=frames(120), **stats())
        b = long_road[51]
        mid = [(a["x"] + b["x"]) / 2, 0, (a["z"] + b["z"]) / 2]
        shot("above", [mid[0], 7, mid[2]], [mid[0] + 0.3, 0, mid[2] + 0.1])
        shot("above_high", [mid[0], 40, mid[2]], [mid[0] + 0.3, 0, mid[2] + 0.1])
        shot("walk", [a["x"], 1.7, a["z"]], [b["x"], 0, b["z"]])
        shot("feet", [a["x"], 0.5, a["z"]], [b["x"], 0, b["z"]])
        shot("along_far", [a["x"], 6, a["z"]], [long_road[60]["x"], 0, long_road[60]["z"]])
        # the way to one spot on the road, from past the wear's reach to it: nothing may jump into view
        for metres in (340, 300, 270, 250, 230, 200, 150, 80):
            shot(f"approach_{metres}", [mid[0] - metres, 12, mid[2]], [mid[0], 0, mid[2]])
        # flights along the whole road: a car's speed and a far faster one
        for speed in (30.0, 90.0, 300.0):
            hop = speed / 120.0
            path = []
            x = long_road[2]["x"]
            while x < long_road[98]["x"] and len(path) < 6000:
                z = 120 * math.sin((x + 950) / 19 * 0.11)
                path.append(([x, 0, z], [x + 30, 0, 120 * math.sin((x + 980) / 19 * 0.11)]))
                x += hop
            hs = heights([[p[0][0], p[0][2]] for p in path[::40]])
            flight = []
            for k, (position, look) in enumerate(path):
                y = (hs[min(k // 40, len(hs) - 1)] or 0)
                flight.append(([position[0], y + 2.0, position[2]], [look[0], y + 0.5, look[2]]))
            most = {"decals": 0, "wear": 0}

            def each(stop, last):
                most["decals"] = max(most["decals"], last.get("decals") or 0)
                if stop % 200 == 0:
                    wear = ((tool("get_terrain").get("roads") or {}).get("wear") or {})
                    most["wear"] = max(most["wear"], wear.get("decals", 0))
            times = sorted(editor.fly(flight, each)) or [0.0]
            over = sum(1 for t in times if t > 2 * times[len(times) // 2])
            row(f"Q flight {int(speed)} m/s", stops=len(flight), median=round(times[len(times) // 2], 3),
                p99=round(times[int(len(times) * 0.99) - 1], 3), worst=round(times[-1], 3), frames_over_twice_median=over,
                most_drawn=most["decals"], most_wear=most["wear"])
        # stomps through the pictures
        tool("set_camera", {"position": [mid[0] - 14, 6, mid[2] - 14], "look_at": mid})
        time.sleep(3.0)
        tool("simulate", {"on": True})
        time.sleep(1.0)
        before = stats()
        _, big = timed("dent_ground", {"point": mid, "radius": 6, "depth": 2.0})
        time.sleep(3.0)
        row("Q crater", ms=round(big, 1), before=before, after=stats(), frames=frames(120))
        shot("crater", [mid[0] - 12, 5, mid[2] - 12], mid)
        tool("simulate", {"on": False})

    def section_r():
        """Roads and trails in the weather (a real GPU): the worn roads and a rutted trail dry, in light rain,
        in a downpour, drying after it, under snow and with ice: pictures and costs, to see what rain and snow
        do on them today and where it looks wrong."""
        if not real:
            row("R skipped", why="no real GPU")
            return
        ground(size=256)
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 7} for k in range(41)]
        side_path = [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]
        cart = [{"x": -200 + 10 * k, "z": 120 + 30 * math.sin(k * 0.3), "width": 3} for k in range(41)]
        steps = [{"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1, "falloff": 6, "wear": 1.0},
                 {"kind": "path", "name": "side road", "path": side_path, "surface": "road", "layer": 1, "falloff": 6, "wear": 0.5},
                 trail("cart track", cart, wear=1.0)]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        row("R roads", ms=round(ms))
        time.sleep(6.0)
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 1.0})
        b = main_path[14]
        c = cart[20]

        def shot(name, position, look):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + 0.2, look[2]]})
            time.sleep(1.5)
            editor.hover(90)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"rain_{name}"})
            row(f"R {name}", gpu_ms=gpu(), frames=frames(60))

        def looks(tag):
            shot(f"{tag}_cross_close", [-6, 3, -62], [5, 0, -49])
            shot(f"{tag}_cross_feet", [1, 1.2, -55], [6, 0, -49])
            shot(f"{tag}_road_walk", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
            shot(f"{tag}_road_above", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
            shot(f"{tag}_road_far", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
            shot(f"{tag}_trail_walk", [cart[16]["x"], 1.7, cart[16]["z"]], [c["x"], 0, c["z"]])
            shot(f"{tag}_trail_above", [c["x"], 7, c["z"]], [c["x"] + 0.5, 0, c["z"] + 0.2])
        for tag, weather in (("dry", {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15}),
                             ("light", {"precipitation": 0.3, "wetness": 0.4, "temperature": 12, "cloud_cover": 0.8}),
                             ("downpour", {"precipitation": 1.0, "wetness": 1.0, "temperature": 12, "cloud_cover": 1.0}),
                             ("after", {"precipitation": 0, "wetness": 0.6, "temperature": 15, "cloud_cover": 0.3}),
                             ("snow", {"precipitation": 0.6, "wetness": 0, "snow_cover": 0.6, "temperature": -5, "cloud_cover": 1.0}),
                             ("ice", {"precipitation": 0, "wetness": 0.3, "snow_cover": 0, "ice": 0.7, "temperature": -8, "cloud_cover": 0.3})):
            try:
                tool("set_weather", weather)
            except Exception as error:
                # (A field this build does not take: the rest without it.)
                row(f"R {tag} refused", why=str(error)[:200])
                try:
                    tool("set_weather", {k: v for k, v in weather.items() if k in ("precipitation", "wetness", "snow_cover", "temperature")})
                except Exception as again:
                    problem(f"R: weather {tag} refused: {str(again)[:160]}")
                    continue
            time.sleep(6.0)
            got = tool("get_weather")
            row(f"R weather {tag}", ground=got.get("ground"), falling=got.get("falling"))
            looks(tag)
        # stomps in the rain: a footprint and a crater on the wet road
        tool("set_weather", {"precipitation": 0.8, "wetness": 1.0, "snow_cover": 0, "ice": 0, "temperature": 12})
        time.sleep(4.0)
        tool("simulate", {"on": True})
        time.sleep(1.0)
        q = main_path[16]
        _, foot = timed("dent_ground", {"point": [q["x"], 0, q["z"]], "radius": 1.2, "depth": 0.45, "stretch": 2.5, "yaw": 20})
        _, big = timed("dent_ground", {"point": [5, 0, -49], "radius": 7, "depth": 2.5})
        time.sleep(3.0)
        row("R stomps in rain", footprint_ms=round(foot, 1), crater_ms=round(big, 1), frames=frames(120))
        shot("stomp_crater", [-8, 4, -64], [5, 0, -49])
        shot("stomp_footprint", [q["x"] - 5, 2, q["z"] - 5], [q["x"], 0, q["z"]])
        tool("simulate", {"on": False})
        tool("set_weather", {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15})

    def section_s():
        """Roadside props (dress_road): one road of every style with bends, drops and a crossing, looked at
        close in sun, rain, snow and at night; then a 15 km net of dressed roads timed standing, flying and
        while one prop is changed by hand. Without a real GPU: everything but the pictures."""
        ground(size=256)
        # A bend tight enough to guard, a crossing, and a road along a cut (its drop guarded).
        country = [{"x": -230 + 12 * k, "z": -60 + (0 if k < 18 else 9 * (k - 18)) , "width": 7} for k in range(20)]
        x, z, a = country[-1]["x"], country[-1]["z"], math.atan2(9, 12)
        for _ in range(26):
            a += 0.2 if a < 1.9 else 0.0
            x, z = x + 9 * math.cos(a), z + 9 * math.sin(a)
            if abs(x) < 245 and abs(z) < 245:
                country.append({"x": round(x, 2), "z": round(z, 2), "width": 7})
        town = [{"x": -150, "z": -230 + 11.5 * k, "width": 8} for k in range(40)]
        highway = [{"x": -230 + 12 * k, "z": 120 + 25 * math.sin(k * 0.12), "width": 12} for k in range(39)]
        cart = [{"x": 100 + 20 * math.sin(k * 0.3), "z": -220 + 9 * k, "width": 3} for k in range(20)]
        steps = [{"kind": "path", "name": n, "path": p, "surface": "road", "layer": 1, "falloff": 6, "wear": 0.4}
                 for n, p in (("country", country), ("town", town), ("highway", highway))] + [trail("cart track", cart, wear=0.5)]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        row("S roads", ms=round(ms))
        for k, style in enumerate(("country", "town", "highway", "trail")):
            got, ms = timed("dress_road", {"step": k, "style": style})
            listed = tool("get_road_props", {"step": k, "limit": 1})
            row(f"S dressed {style}", ms=round(ms, 1), count=got["count"], made=got["kits_made"], wires=listed["wires"],
                rules=listed["rules"])
            if listed["missing_kits"]:
                problem(f"S: {style} misses kits {listed['missing_kits']}")
        time.sleep(4.0)
        # Every prop on the ground's own spot, none on another road.
        roads = [country, town, highway, cart]
        for k in range(4):
            props = tool("get_road_props", {"step": k, "limit": 2000})["props"]
            bad = 0
            for p in props:
                for j, other in enumerate(roads):
                    if j == k:
                        continue
                    for q, r in zip(other, other[1:]):
                        dx, dz = r["x"] - q["x"], r["z"] - q["z"]
                        t = max(0.0, min(1.0, ((p["x"] - q["x"]) * dx + (p["z"] - q["z"]) * dz) / (dx * dx + dz * dz)))
                        if math.hypot(p["x"] - q["x"] - t * dx, p["z"] - q["z"] - t * dz) < 0.5 * q["width"] - 0.3:
                            bad += 1
                            break
            row(f"S on other roads {k}", props=len(props), bad=bad)
            if bad:
                problem(f"S: {bad} props of road {k} stand on another road")

        def props_of(k, kit):
            return [p for p in tool("get_road_props", {"step": k, "limit": 2000})["props"] if kit in p["kit"]]

        def shot(name, position, look, up=1.0):
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + up, look[2]]})
            time.sleep(1.0)
            editor.hover(60)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"props_{name}"})
            row(f"S {name}", gpu_ms=gpu(), frames=frames(60))

        if real:
            tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 0.0})
            rail, chev = props_of(0, "guard rail"), props_of(0, "chevron")
            pole, sign, lamp = props_of(0, "power pole"), props_of(0, "speed sign"), props_of(1, "street lamp")
            c = country[10]
            mid = rail[len(rail) // 2] if rail else {"x": c["x"], "z": c["z"]}

            def looks(tag, all_of_them=False):
                shot(f"{tag}_country_walk", [country[4]["x"], 1.7, country[4]["z"]], [country[12]["x"], 0, country[12]["z"]], 3.0)
                shot(f"{tag}_bend", [country[17]["x"], 1.7, country[17]["z"]], [mid["x"], 0, mid["z"]])
                shot(f"{tag}_rail_close", [mid["x"] - 3.5, 1.3, mid["z"] - 3.5], [mid["x"], 0, mid["z"]], 0.5)
                shot(f"{tag}_town_walk", [town[6]["x"], 1.7, town[6]["z"]], [town[14]["x"], 0, town[14]["z"]], 3.0)
                if not all_of_them:
                    return
                shot(f"{tag}_above", [mid["x"] - 40, 35, mid["z"] - 40], [mid["x"], 0, mid["z"]])
                shot(f"{tag}_highway_walk", [highway[5]["x"], 1.7, highway[5]["z"]], [highway[14]["x"], 0, highway[14]["z"]], 2.0)
                shot(f"{tag}_trail_walk", [cart[4]["x"], 1.7, cart[4]["z"]], [cart[9]["x"], 0, cart[9]["z"]], 1.0)
                for name, p, back, high in (("pole", pole, 11, 6.0), ("chevron", chev, 4, 1.2), ("sign", sign, 4, 2.2), ("lamp", lamp, 9, 5.0)):
                    if p:
                        one = p[len(p) // 2]
                        shot(f"{tag}_{name}_close", [one["x"] - back, 1.7, one["z"] - 2], [one["x"], 0, one["z"]], high)
                shot(f"{tag}_crossing", [-165, 4, -80], [-150, 0, -60], 1.0)
            looks("sun", True)
            for tag, weather in (("rain", {"precipitation": 1.0, "wetness": 1.0, "temperature": 12, "cloud_cover": 1.0}),
                                 ("after", {"precipitation": 0, "wetness": 0.8, "temperature": 15, "cloud_cover": 0.3}),
                                 ("snow", {"precipitation": 0.6, "wetness": 0, "snow_cover": 0.8, "temperature": -5, "cloud_cover": 1.0})):
                tool("set_weather", weather)
                time.sleep(6.0)
                looks(tag)
            tool("set_weather", {"precipitation": 0, "wetness": 0, "snow_cover": 0, "temperature": 15, "cloud_cover": 0.2})
            tool("set_time", {"on": True, "hours": 23, "day": 172, "latitude": 48, "speed": 0.0})
            time.sleep(4.0)
            shot("night_town", [town[6]["x"], 1.7, town[6]["z"]], [town[14]["x"], 0, town[14]["z"]], 3.0)
            tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 0.0})
        # --- many: a net of dressed roads
        ground(size=1024, samples=32)
        lines = []
        for k in range(4):
            along = [{"x": -980 + 40 * j, "z": -750 + 500 * k + 40 * math.sin(j * 0.5 + k), "width": 7} for j in range(50)]
            lines.append(along)
            lines.append([{"x": p["z"] + 13, "z": p["x"], "width": 7} for p in along])
        tool("set_ground_recipe", {"steps": [{"kind": "path", "name": f"net {k}", "path": p, "surface": "road", "falloff": 6}
                                             for k, p in enumerate(lines)]})
        before = frames(120)
        total = wires = 0
        worst = 0.0
        for k in range(len(lines)):
            got, ms = timed("dress_road", {"step": k, "style": ("country", "town", "highway")[k % 3]})
            worst = max(worst, ms)
            listed = tool("get_road_props", {"step": k, "limit": 1})
            total, wires = total + got["count"], wires + listed["wires"]
        time.sleep(4.0)
        tool("set_camera", {"position": [-600, 60, -900], "look_at": [0, 0, 0]})
        stats = tool("get_terrain", {"points": [[0, 0]]}).get("roads", {}).get("props")
        row("S net", props=total, wires=wires, dress_worst_ms=round(worst, 1), frames_before=before, frames=frames(120), gpu_ms=gpu(),
            stats=stats)
        spot = tool("get_road_props", {"step": 0, "limit": 40})["props"]
        slow = []
        for k, p in enumerate(spot[:20]):
            recorded = editor.begin_frames()
            _, ms = timed("change_road_prop", {"step": 0, "rule": p["rule"], "slot": p["slot"], "dx": 0.5 + 0.1 * k})
            editor.hover(10)
            times, recorded = editor.read_frames([], recorded, 0)
            editor.end_frames(times)
            slow.append(max(times or [0.0]))
        row("S one changed", frame_ms=[round(t, 1) for t in slow])
        if real:
            for speed in (30, 90):
                # (The way's start first: a jump there is not part of the flight.)
                start = heights([[-980, -750]])[0] or 0
                tool("set_camera", {"position": [-980, start + 6, -745], "look_at": [-920, start + 2, -745]})
                editor.hover(240)
                recorded = editor.begin_frames()
                times = []
                x = -980.0
                last = time.monotonic()
                while x < 980:
                    now = time.monotonic()
                    x += speed * (now - last)
                    last = now
                    h = heights([[x, -750]])[0] or 0
                    tool("set_camera", {"position": [x, h + 6, -745], "look_at": [x + 60, h + 2, -745]})
                    times, recorded = editor.read_frames(times, recorded, 0)
                editor.end_frames(times)
                times = sorted(times) or [0.0]
                row(f"S flight {speed}", median=round(times[len(times) // 2], 2), p99=round(times[int(len(times) * 0.99) - 1], 2),
                    max=round(times[-1], 2), count=len(times))
            shot("net_above", [-600, 160, -900], [-300, 0, -500])

    def section_t():
        """Roads and trails in the weather: a worn road that widens, one crossing it, a town road with lamps and a
        rutted trail on layered ground, dry, in rain, drying step by step, under snow, with ice, and through
        dusk: pictures (a real GPU) and costs, then stomps in the wet and the settings changed by hand."""
        ground(size=256)
        tool("set_terrain_layers", {"layers": [{"base_color": [0.16, 0.24, 0.08], "roughness": 0.95},
                                               {"base_color": [0.36, 0.28, 0.18], "roughness": 0.9, "min_slope": 40}]})
        main_path = [{"x": -220 + 11 * k, "z": 50 * math.sin(k * 0.22), "width": 5 + 0.2 * k} for k in range(41)]
        side_path = [{"x": 20 + 25 * math.sin(k * 0.25), "z": -210 + 10.5 * k, "width": 5} for k in range(41)]
        cart = [{"x": -200 + 10 * k, "z": 120 + 30 * math.sin(k * 0.3), "width": 3} for k in range(41)]
        town = [{"x": -150, "z": -230 + 11.5 * k, "width": 8} for k in range(16)]
        steps = [{"kind": "path", "name": "main road", "path": main_path, "surface": "road", "layer": 1, "falloff": 6, "wear": 1.0},
                 {"kind": "path", "name": "side road", "path": side_path, "surface": "road", "layer": 1, "falloff": 6, "wear": 0.5},
                 trail("cart track", cart, wear=1.0),
                 {"kind": "path", "name": "town road", "path": town, "surface": "road", "layer": 1, "falloff": 6, "wear": 0.4}]
        _, ms = timed("set_ground_recipe", {"steps": steps})
        tool("dress_road", {"step": 3, "style": "town"})
        row("T roads", ms=round(ms))
        time.sleep(6.0)
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 0.0})
        b, c, wide = main_path[14], cart[20], main_path[36]

        def shot(name, position, look, up=0.2):
            if not real:
                return
            h = heights([[position[0], position[2]], [look[0], look[2]]])
            eye = [position[0], (h[0] or 0) + position[1], position[2]]
            tool("set_camera", {"position": eye, "look_at": [look[0], (h[1] or 0) + up, look[2]]})
            time.sleep(1.2)
            editor.hover(60)
            tool("capture_screenshot", {"max_width": 1920, "file_name": f"wet_{name}"})
            row(f"T {name}", gpu_ms=gpu(), frames=frames(60))

        def looks(tag):
            shot(f"{tag}_cross_close", [-6, 3, -62], [5, 0, -49])
            shot(f"{tag}_road_walk", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
            shot(f"{tag}_road_above", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
            shot(f"{tag}_wide_above", [wide["x"], 14, wide["z"]], [wide["x"] + 0.5, 0, wide["z"] + 0.2])
            shot(f"{tag}_road_far", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
            shot(f"{tag}_trail_walk", [cart[16]["x"], 1.7, cart[16]["z"]], [c["x"], 0, c["z"]])
            shot(f"{tag}_trail_above", [c["x"], 7, c["z"]], [c["x"] + 0.5, 0, c["z"] + 0.2])
        dry = {"precipitation": 0, "wetness": 0, "snow_cover": 0, "ice": 0, "temperature": 15, "cloud_cover": 0.3}
        if os.environ.get("TRAILS_T") == "snow":
            # (Only tyre tracks in snow, from its first dusting to deep, in a low winter sun and under cloud,
            # to lay beside photographs; and what the tracks cost.)
            tool("set_time", {"on": True, "hours": 11, "day": 20, "latitude": 48, "speed": 0.0})
            near = main_path[12]
            for sky, cloud in (("sun", 0.0), ("dull", 1.0)):
                for cover in (0.1, 0.3, 0.6, 1.0):
                    tool("set_weather", {**dry, "snow_cover": cover, "temperature": -5, "cloud_cover": cloud})
                    time.sleep(4.0)
                    tag = f"tracks_{sky}_{int(cover * 100):03d}"
                    shot(f"{tag}_walk", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
                    shot(f"{tag}_feet", [near["x"], 1.6, near["z"]], [near["x"] + 2.0, 0, near["z"] + 0.3], 0.0)
                    shot(f"{tag}_side", [b["x"], 1.7, b["z"] + 16], [b["x"], 0, b["z"]])
                    shot(f"{tag}_above", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
                    shot(f"{tag}_cross", [-6, 3, -62], [5, 0, -49])
                    shot(f"{tag}_far", [b["x"] - 60, 30, b["z"] - 150], [b["x"] + 40, 0, b["z"]])
            # (A short dark dash ahead on the road in every snow, 2026-12-25: what draws it, a part off at a time.)
            for part in (None, "shadows", "ambient_occlusion", "gi", "multisampling", "screen_space_reflections"):
                was = tool("get_render_settings").get(part, True) if part else None
                if part:
                    tool("set_render_settings", {part: False})
                shot(f"tracks_dash_{part or 'whole'}", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
                if part:
                    tool("set_render_settings", {part: was})
            shot("tracks_dash_ahead", [main_path[11]["x"], 1.7, main_path[11]["z"]], [b["x"], 0, b["z"]])
            steps[0]["wear"] = 0.0
            tool("set_ground_recipe", {"steps": steps})
            time.sleep(3.0)
            shot("tracks_dash_no_wear", [main_path[10]["x"], 1.7, main_path[10]["z"]], [b["x"], 0, b["z"]])
            steps[0]["wear"] = 1.0
            for tracks in (1.0, 0.0, 1.0, 0.0):
                steps[0]["road"] = {"snow_tracks": tracks}
                tool("set_ground_recipe", {"steps": steps})
                time.sleep(3.0)
                shot(f"tracks_cost_{int(tracks)}", [near["x"], 1.6, near["z"]], [near["x"] + 2.0, 0, near["z"] + 0.3], 0.0)
            return
        for tag, weather in (("dry", {}), ("light", {"precipitation": 0.3, "wetness": 0.4, "cloud_cover": 0.8}),
                             ("downpour", {"precipitation": 1.0, "wetness": 1.0, "cloud_cover": 1.0}),
                             ("snow", {"precipitation": 0.6, "snow_cover": 0.6, "temperature": -5, "cloud_cover": 1.0}),
                             ("deep_snow", {"snow_cover": 1.0, "temperature": -5}),
                             ("ice", {"wetness": 0.7, "ice": 0.8, "temperature": -8})):
            tool("set_weather", {**dry, **weather})
            time.sleep(4.0)
            got = tool("get_weather")
            row(f"T weather {tag}", ground=got.get("ground"), falling=got.get("falling"))
            looks(tag)
        if os.environ.get("TRAILS_T") == "looks":
            # (Only the pictures that name a look's cause: less snow, and dull light with a part off at a time.)
            tool("set_weather", {**dry, "snow_cover": 0.3, "temperature": -5, "cloud_cover": 1.0})
            time.sleep(4.0)
            looks("thin_snow")
            tool("set_weather", {**dry, "precipitation": 1.0, "wetness": 1.0, "cloud_cover": 1.0})
            time.sleep(4.0)
            for part in ("ambient_occlusion", "multisampling", "gi", "screen_space_reflections", "shadows"):
                was = tool("get_render_settings").get(part, True)
                tool("set_render_settings", {part: False})
                time.sleep(1.0)
                shot(f"no_{part}_cross_close", [-6, 3, -62], [5, 0, -49])
                shot(f"no_{part}_road_above", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
                tool("set_render_settings", {part: was})
            return
        # Drying after the rain: the same two views as the wetness falls (the deep holes last, nothing at once).
        for wet in (0.8, 0.5, 0.35, 0.3, 0.2, 0.1, 0.05, 0.02):
            tool("set_weather", {**dry, "wetness": wet})
            time.sleep(1.5)
            shot(f"dry_{int(wet * 100):02d}_road", [b["x"], 5, b["z"]], [b["x"] + 4, 0, b["z"] + 1])
            shot(f"dry_{int(wet * 100):02d}_trail", [c["x"], 4, c["z"]], [c["x"] + 4, 0, c["z"] + 1])
        # Street lamps through dusk: dark by day, all up together.
        tool("set_weather", dry)
        for hours in (18.0, 19.5, 20.0, 20.25, 20.5, 21.0, 23.0):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 48, "speed": 0.0})
            time.sleep(2.0)
            shot(f"dusk_{int(hours * 100)}", [town[3]["x"], 1.7, town[3]["z"]], [town[10]["x"], 0, town[10]["z"]], 3.0)
        tool("set_weather", {**dry, "precipitation": 1.0, "wetness": 1.0, "cloud_cover": 1.0})
        time.sleep(3.0)
        shot("night_rain_town", [town[3]["x"], 1.7, town[3]["z"]], [town[10]["x"], 0, town[10]["z"]], 1.0)
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 0.0})
        # Overrides on the road alone: no mesh made again, no stall.
        for name, road in (("no_puddles", {"puddles": 0.0, "snow_tracks": 0.0}), ("flooded", {"puddles": 2.0})):
            steps[0]["road"] = road
            _, ms = timed("set_ground_recipe", {"steps": steps})
            if ms > 200:
                problem(f"T: the main road's {name} took {ms:.0f} ms")
            time.sleep(2.0)
            row(f"T {name}", ms=round(ms, 1), frames=frames(60))
            shot(f"set_{name}", [b["x"], 9, b["z"]], [b["x"] + 0.5, 0, b["z"] + 0.2])
        # The weather swung hard, every few frames.
        for k in range(60):
            tool("set_weather", {**dry, "wetness": (k % 7) / 6.0, "snow_cover": (k % 5) / 4.0, "ice": (k % 3) / 2.0})
            if k % 20 == 19:
                row(f"T swung {k + 1}", frames=frames(60))
        # Stomps in the rain.
        tool("set_weather", {**dry, "precipitation": 0.8, "wetness": 1.0, "cloud_cover": 1.0})
        time.sleep(3.0)
        tool("simulate", {"on": True})
        time.sleep(1.0)
        q = main_path[16]
        _, foot = timed("dent_ground", {"point": [q["x"], 0, q["z"]], "radius": 1.2, "depth": 0.45, "stretch": 2.5, "yaw": 20})
        _, big = timed("dent_ground", {"point": [5, 0, -49], "radius": 7, "depth": 2.5})
        time.sleep(3.0)
        row("T stomps in rain", footprint_ms=round(foot, 1), crater_ms=round(big, 1), frames=frames(120))
        shot("stomp_crater", [-8, 4, -64], [5, 0, -49])
        shot("stomp_footprint", [q["x"] - 5, 2, q["z"] - 5], [q["x"], 0, q["z"]])
        tool("simulate", {"on": False})
        tool("set_weather", dry)

    try:
        info = tool("get_engine_info")
        row("start", adapter=info.get("adapter"), backend=info.get("backend"), version=info.get("version"))
        for letter, fn in (("A", section_a), ("B", section_b), ("C", section_c), ("D", section_d),
                           ("E", section_e), ("F", section_f), ("G", section_g), ("H", section_h),
                           ("I", section_i), ("J", section_j), ("K", section_k), ("L", section_l), ("M", section_m), ("N", section_n), ("O", section_o), ("P", section_p), ("Q", section_q), ("R", section_r),
                           ("S", section_s), ("T", section_t)):
            if letter in sections:
                safe(letter, fn)
        errors = [line for line in tool("get_log").get("lines", []) if "error" in str(line).lower()][:20]
        row("log", errors=errors)
    finally:
        editor.close()
    print(f"trails_stress: {len(problems)} problems")
    for p in problems:
        print("trails_stress: PROBLEM:", p)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
