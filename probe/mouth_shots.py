"""The river's mouths in the water sandbox, close: where the river runs into the sea and into the lake, from its bank,
from the water, from the far bank, low along each side and from above, each twice; full screen.
Run from the folder with water_sandbox.py:
    python mouth_shots.py <full path>\\giant_editor.exe [--muted]
Pictures: screenshots/mo_<view>_<wind>_<k>.png; cameras in mo_shots.txt."""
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

SIZE = (3840, 2160)
VIEWS_ONLY = os.environ.get("MO_VIEWS", "").split()


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "mo_shots", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("mo_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("mo_shots: " + text, flush=True)

    try:
        full = False
        try:
            got = tool("set_game_settings", {"fullscreen": True})
            editor.hover(5)
            full = tool("get_engine_info")["window"]["pixel_width"] >= SIZE[0]
            say(f"fullscreen: {got.get('settings', {}).get('fullscreen_now')}")
        except Exception as error:
            say(f"fullscreen refused ({error!r})")
        if not full:
            set_resolution(editor, *SIZE)
        editor.hover(20)
        window = tool("get_engine_info")["window"]
        say(f"window {window['pixel_width']} x {window['pixel_height']}")
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            into_lake, into_sea = water.mouths()
            tool("set_weather", {"preset": "fair"})
            tool("set_time", {"on": True, "hours": 13.0, "speed": 0})
            views = []
            for name, river in (("sea", into_sea), ("lake", into_lake)):
                path = river["path"]
                level = path[-1]["level"]
                # The mouth: the first point at the still water's level.
                m = next((k for k, q in enumerate(path) if abs(q["level"] - level) < 0.03), len(path) - 1)
                q = path[m]
                p = path[max(m - 1, 0)]
                dx, dz = q["x"] - p["x"], q["z"] - p["z"]
                n = math.hypot(dx, dz) or 1.0
                dx, dz = dx / n, dz / n
                w = q["width"]
                say(f"{name}: mouth at {q}, end {path[-1]}, way {dx:.2f} {dz:.2f}, points {[(round(a['x'],1), round(a['z'],1), round(a['level'],2), round(a['width'],1)) for a in path[-6:]]}, flow {river.get('flow')}")

                def at(along, across, up):
                    x, z = q["x"] + dx * along - dz * across, q["z"] + dz * along + dx * across
                    ground = water.ground(x, z)
                    return [x, max(level + up, (ground if ground is not None else level) + 1.6), z]
                low = lambda along, across: [q["x"] + dx * along - dz * across, level, q["z"] + dz * along + dx * across]
                views += [(f"{name}_bankl", at(-0.6 * w, -0.9 * w, 3.0), low(0.5 * w, 0.0)),
                          (f"{name}_bankr", at(-0.6 * w, 0.9 * w, 3.0), low(0.5 * w, 0.0)),
                          (f"{name}_down", at(-1.6 * w, 0.0, 4.0), low(1.0 * w, 0.0)),
                          (f"{name}_back", at(2.2 * w, 0.4 * w, 4.0), low(-0.5 * w, 0.0)),
                          (f"{name}_edge", at(0.3 * w, -1.1 * w, 2.2), low(0.9 * w, -0.2 * w)),
                          (f"{name}_above", at(-0.4 * w, 0.0, 1.6 * w), low(0.5 * w, 0.0)),
                          (f"{name}_high", at(-1.0 * w, 0.0, 4.0 * w), low(1.2 * w, 0.0))]
            if VIEWS_ONLY:
                views = [v for v in views if v[0] in VIEWS_ONLY]
            ws.open_views(tool, [(eye, look) for _, eye, look in views])
            for wind in ("fair", "fresh"):
                if wind == "fresh":
                    tool("set_weather", {"wind_speed": 18.0, "wind_direction_degrees": 270.0})
                for name, eye, look in views:
                    if wind == "fresh" and not name.startswith("sea"):
                        continue
                    tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                    wait_scatter(editor, 3000)
                    settle(editor, 3000)
                    for k in range(2 if name.startswith("sea") else 1):
                        hold = time.monotonic()
                        while time.monotonic() - hold < (2.5 if k == 0 else 3.3):
                            editor.hover(5)
                        editor.call("tools/call", {"name": "capture_screenshot",
                                                   "arguments": {"max_width": 3840, "file_name": f"mo_{name}_{wind}_{k}"}})
                    say(f"mo_{name}_{wind} eye {[round(v, 1) for v in eye]} look {[round(v, 1) for v in look]}")
        if full:
            tool("set_game_settings", {"fullscreen": False})
        say("DONE")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
