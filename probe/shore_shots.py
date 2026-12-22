"""Shore pictures in the water sandbox: the lake's shore, a river's bank and the sea's shore, each from a
standing height and from close over the waterline, with wet_shores on and then off (the same view). Run from
the folder with water_sandbox.py:
    python shore_shots.py <full path>\\giant_editor.exe [--muted]
Pictures: screenshots/sh_*.png; cameras, GPU times and whether a shore map was read in sh_shots.txt."""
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


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "sh_shots", timeout=4000)
    tool = editor.tool
    out = open("sh_shots.txt", "w")

    def say(text):
        out.write(text + "\n")
        out.flush()
        print("sh_shots: " + text, flush=True)

    def capture(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"sh_{name}"}})
        info = tool("get_engine_info")
        gpu = info.get("gpu", {})
        passes = ", ".join(f"{p['name']} {p['ms']:.2f}" for p in gpu.get("passes", []) if p["ms"] >= 0.05)
        sky = tool("get_render_settings").get("last_frame", {}).get("sky", {})
        say(f"sh_{name}.png GPU {gpu.get('frame_ms', 0):.2f} ms, shore map read: {sky.get('wet_shores')} ({passes})")

    def pair(name, eye, look):
        tool("play", {"on": False})
        tool("set_render_settings", {"wet_shores": True})
        tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        wait_scatter(editor, 3000)
        settle(editor, 6000)
        hold = time.monotonic()
        while time.monotonic() - hold < 3.0:
            editor.hover(5)
        say(f"{name}: eye {[round(v, 1) for v in eye]} look at {[round(v, 1) for v in look]}")
        capture(f"{name}_on")
        tool("set_render_settings", {"wet_shores": False})
        editor.hover(30)
        capture(f"{name}_off")
        tool("set_render_settings", {"wet_shores": True})
        editor.hover(30)

    try:
        set_resolution(editor, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            boulders = water.boulders()
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            places = water.places(falls)
            bodies = tool("get_water")["water"]
            say("water: " + ", ".join(f"{b['name']} ({b.get('kind')}, level {b.get('level')})" for b in bodies))
            views = {}

            def at_points(points):
                result = tool("get_water", {"points": points})
                for key in ("points", "at", "samples", "water_at"):
                    if isinstance(result.get(key), list) and len(result[key]) == len(points):
                        return result[key]
                raise RuntimeError(f"get_water with points gave {sorted(result)}")

            def under(p, level):
                # Water over the place, and the ground under its level (a body's outline may reach past its waterline).
                here = at_points([[p[0], p[1]]])[0]
                if not here:
                    return False
                top = here.get("level", level) if isinstance(here, dict) else level
                return (water.ground(p[0], p[1]) or 0.0) < (top if top is not None else level)

            def waterline(wet, dry, level):
                # The place between a wet point and a dry one where the water ends (bisected, 12 times).
                for _ in range(12):
                    mid = ((wet[0] + dry[0]) / 2, (wet[1] + dry[1]) / 2)
                    if under(mid, level):
                        wet = mid
                    else:
                        dry = mid
                return wet

            def shore_views(tag, wet, dry, level):
                # From the land looking at the waterline: standing (1.7 m up, 6 m back) and close (0.6 m up, 2 m back).
                edge = waterline(wet, dry, level)
                dx, dz = dry[0] - wet[0], dry[1] - wet[1]
                n = math.hypot(dx, dz) or 1.0
                dx, dz = dx / n, dz / n
                for name, back, up in (("stand", 6.0, 1.7), ("close", 2.0, 0.6)):
                    ex, ez = edge[0] + dx * back, edge[1] + dz * back
                    ey = max(water.ground(ex, ez) or level, level) + up
                    views[f"{tag}_{name}"] = ((ex, ey, ez), (edge[0] - dx * 1.0, level, edge[1] - dz * 1.0))
                # Along the shore, the waterline down the middle of the picture.
                ax, az = edge[0] + dx * 0.5 - dz * 5.0, edge[1] + dz * 0.5 + dx * 5.0
                ay = max(water.ground(ax, az) or level, level) + 1.2
                views[f"{tag}_along"] = ((ax, ay, az), (edge[0] + dz * 6.0, level, edge[1] - dx * 6.0))
                say(f"{tag}: waterline at ({edge[0]:.1f}, {edge[1]:.1f}), level {level:.2f}, land towards ({dx:.2f}, {dz:.2f})")

            # The lake: from its middle out towards the place's eye.
            lake = water.lake()
            outline = lake["outline"]
            cx = sum(p[0] if isinstance(p, list) else p["x"] for p in outline) / len(outline)
            cz = sum(p[1] if isinstance(p, list) else p["z"] for p in outline) / len(outline)
            eye, _ = places[3]
            dx, dz = eye[0] - cx, eye[2] - cz
            n = math.hypot(dx, dz) or 1.0
            far = 1.0
            while under((cx + dx / n * far, cz + dz / n * far), lake["level"]) and far < 4000.0:
                far *= 1.5
            shore_views("lake", (cx, cz), (cx + dx / n * far, cz + dz / n * far), lake["level"])

            # A river's bank: the first river, a point a tenth of the way down, out past its left bank.
            river = water.rivers()[0]
            path = river["path"]
            q = path[max(2, len(path) // 10)]
            (_, (rdx, rdz)) = water.at(river, q["x"])
            out_m = q["width"] / 2.0 + 6.0
            shore_views("river", (q["x"], q["z"]), (q["x"] - rdz * out_m, q["z"] + rdx * out_m), q["level"])

            # The sea: from the open sea place's look-at point towards its eye, if the look-at is in the sea.
            sea = next((b for b in bodies if b.get("kind") == "sea"), None)
            if sea:
                eye, look = places[6]
                here = [under((look[0], look[2]), sea["level"]), under((eye[0], eye[2]), sea["level"])]
                say(f"sea: look-at wet {here[0]}, eye wet {here[1]}")
                if here[0] and not here[1]:
                    shore_views("sea", (look[0], look[2]), (eye[0], eye[2]), sea["level"])
                else:
                    # Walk from the look-at point away from the sea's side until dry.
                    dx, dz = eye[0] - look[0], eye[2] - look[2]
                    n = math.hypot(dx, dz) or 1.0
                    wet = (look[0], look[2]) if here[0] else None
                    step, dry = 0.0, None
                    while step < 3000.0 and dry is None:
                        step += 5.0
                        for sign in (1.0, -1.0):
                            p = (look[0] + sign * dx / n * step, look[2] + sign * dz / n * step)
                            if under(p, sea["level"]):
                                wet = wet or p
                            elif wet:
                                dry = p
                                break
                    if wet and dry:
                        shore_views("sea", wet, dry, sea["level"])
                    else:
                        say("sea: no shore found")

            ws.open_views(tool, places + [(list(e), list(l)) for e, l in views.values()])
            ws.begin(tool, ws.key_plan())
            tool("ui_set_values", {"values": {"keys_shown": False}})
            show = ws.Show(editor, places, boulders)
            show.go(3)
            tool("play", {"on": False})
            editor.hover(360)  # auto exposure settles
            for name, (eye, look) in views.items():
                pair(name, eye, look)
            # Rain on, the same lake views: the band should not stand out on ground that is wet all over.
            try:
                show.go(3)
                say(show.press("y"))
                say(show.press("y"))
                editor.hover(300)
                for name in ("lake_stand", "lake_close"):
                    if name in views:
                        pair(name + "_storm", *views[name])
            except Exception as error:
                say(f"storm views FAILED: {error!r}")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()
