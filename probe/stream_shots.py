"""Two mountain streams in the water sandbox's valley: brooks laid down its sides (recipe rivers, 5 and 9 m wide),
looked at from the bank, up along them, close by a step and from above. Pictures: screenshots/st_*.png; levels,
drops and water pass times in st_shots.txt. Run from the folder with water_sandbox.py:
    python stream_shots.py <full path>\\giant_editor.exe [--background]"""
import math
import os
import sys
import tempfile
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
import water_sandbox as ws
from gate_common import Editor
from n2_gate import settle, set_resolution
from valley_gate import wait_scatter

DRY = "ST_DRY" in os.environ  # only the streams' levels, no pictures (a run without a screen)


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "st_shots", timeout=4000)
    tool = editor.tool
    out = open("st_shots.txt", "w")

    def say(text):
        out.write(text + "\n")
        out.flush()
        print("st_shots: " + text, flush=True)

    def ground(points):
        return tool("get_terrain", {"points": points})["heights"]

    with tempfile.TemporaryDirectory() as folder:
        ws.build(tool, folder)
        set_resolution(editor, 1920, 1080)
        steps = tool("get_ground_recipe")["steps"]
        main_river = ws.Valley(tool)
        made = []
        for name, side, width in (("north brook", 1.0, 5.0), ("south brook", -1.0, 9.0)):
            best = None
            for x, off_bank in [(x, o) for x in range(-900, 500, 50) for o in (12.0, 60.0, 110.0, 160.0)]:
                # (The line down the side that falls most evenly at about 14 %.)
                p, _ = main_river.at(main_river.river_at(x), x)
                line = [[x + 14.0 * math.sin(k * 0.9), p["z"] + side * (p["width"] / 2 + off_bank + 20.0 * (11 - k))]
                        for k in range(12)]
                h = ground(line)
                if any(v is None for v in h):
                    continue
                slopes = [(a - b) / 20.0 for a, b in zip(h, h[1:])]
                off = sum(abs(s - 0.14) for s in slopes)
                if best is None or off < best[0]:
                    best = (off, line, h, slopes)
            _, line, h, slopes = best
            say(f"{name}: ground {h[0]:.1f} to {h[-1]:.1f} m, slopes {[round(s, 2) for s in slopes]}")
            steps.append({"name": name, "kind": "river", "amount": 0.4, "seed": 3, "falloff": 10,
                          "path": [{"x": round(a, 2), "z": round(b, 2), "width": width} for a, b in line]})
            made.append((name, line))
        tool("set_ground_recipe", {"steps": steps})
        for _ in range(10):
            editor.call("ping")
        if not DRY:
            settle(editor, 6000)
        views = []
        for name, line in made:
            near = [b for b in tool("get_water")["water"] if b["kind"] == "river" and len(b["path"]) > 3 and
                    all(min(math.hypot(q["x"] - a, q["z"] - c) for a, c in line) < 25.0 for q in b["path"])]
            if not near:
                say(f"{name}: NO WATER FOUND")
                continue
            river = max(near, key=lambda b: b["path"][0]["level"] - b["path"][-1]["level"])
            path = river["path"]
            say(f"{name}: {river['name']}, {len(near)} pieces, {len(path)} points, flow {river.get('flow')}, "
                f"levels {[round(q['level'], 2) for q in path]}")
            run = [0.0]
            for a, b in zip(path, path[1:]):
                run.append(run[-1] + math.hypot(b["x"] - a["x"], b["z"] - a["z"]))
            say(f"  runs {[round(r, 1) for r in run]}")

            def spot(s):
                k = max(i for i in range(len(path) - 1) if run[i] <= s or i == 0)
                a, b, t = path[k], path[k + 1], (s - run[k]) / max(run[k + 1] - run[k], 1e-6)
                n = math.hypot(b["x"] - a["x"], b["z"] - a["z"]) or 1.0
                return ([a["x"] + (b["x"] - a["x"]) * t, a["level"] + (b["level"] - a["level"]) * t,
                         a["z"] + (b["z"] - a["z"]) * t], (b["x"] - a["x"]) / n, (b["z"] - a["z"]) / n, a["width"])

            short = name.split()[0]
            mid = run[-1] * 0.5
            # The steepest metre near the middle: a step's lip.
            step = max((s for s in [mid - 15 + 0.5 * k for k in range(61)] if 0 < s < run[-1] - 1),
                       key=lambda s: spot(s)[0][1] - spot(s + 1.0)[0][1], default=mid)
            p, dx, dz, w = spot(step)
            low, *_ = spot(min(step + 14.0, run[-1] - 0.5))
            far, *_ = spot(max(step - 25.0, 0.5))
            views += [(f"{short}_up", [low[0], low[1] + 1.7, low[2]], far),
                      (f"{short}_step", [p[0] + dx * 4 - dz * (w * 0.5 + 1), p[1] + 1.5, p[2] + dz * 4 + dx * (w * 0.5 + 1)], p),
                      (f"{short}_bank", [p[0] + dx * 8 - dz * (w + 10), p[1] + 6.0, p[2] + dz * 8 + dx * (w + 10)], p),
                      (f"{short}_top", [p[0] + dx * 3, p[1] + 22.0, p[2] + dz * 3], p)]
        if DRY:
            say(f"dry run, no pictures: {[(n, [round(v, 1) for v in e]) for n, e, _ in views]}")
            views = []
        ws.open_views(tool, [(list(e), list(l)) for _, e, l in views])
        # (After the views are cleared of scatter: cleared with them, no boulder showed, PC water_streams2.)
        # (Boulders across each step, where the build knows them: along's sides "steps".)
        try:
            tool("add_scatter_layer", {"name": "step boulders", "items": [
                {"shape": "sphere", "scale": [1.1, 2.0], "base_color": [0.3, 0.29, 0.27], "sink": 0.1, "roughness": 0.85}], "graph": {"nodes": [
                    {"id": "steps", "op": "along", "feature": "rivers", "sides": "steps", "spacing": 1.3, "jitter": 0.8, "offset": 0.3},
                    {"id": "wedged", "op": "keep", "inputs": ["steps"], "share": 0.8}]}})
            tool("set_water_rocks", {"on": True})
            say("boulders at the steps")
        except Exception as e:
            say(f"no boulders: {e}")
        for name, eye, look in views:
            g = ground([[eye[0], eye[2]]])[0] or eye[1]
            eye = [eye[0], max(eye[1], g + 1.2), eye[2]]
            eye, look = main_river.clear_view(eye, list(look), 0.3)
            tool("play", {"on": False})
            tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            wait_scatter(editor, 3000)
            settle(editor, 6000)
            hold = time.monotonic()
            while time.monotonic() - hold < 3.0:
                editor.hover(5)
            editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"st_{name}"}})
            passes = tool("get_engine_info").get("gpu", {}).get("passes", [])
            say(f"st_{name}.png eye {[round(v, 1) for v in eye]} water passes "
                f"{sum(q['ms'] for q in passes if 'water' in q['name'].lower()):.2f} ms")
    editor.close()
    say("DONE")


if __name__ == "__main__":
    main()
