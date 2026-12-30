"""The ready-made waters put down by place_water on bare hills: each seen from its shore and from above, how long its
water moves before it bakes, and whether baking leaves lakes nobody asked for; then a river dragged and taken away.
Run as ocean_shots.py. Pictures: screenshots/pl_<preset>_<view>.png; notes in pl_shots.txt."""
import math
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
from gate_common import Editor
from n2_gate import set_resolution

LAND = ["mountain_lake", "calm_pond", "swamp", "glacier_lake", "mountain_brook", "wide_river", "muddy_river"]
SEAS = ["open_ocean", "tropical_sea", "northern_sea"]
if os.environ.get("PL_ONLY"):  # (a short run: these alone)
    LAND = [n for n in LAND if n in os.environ["PL_ONLY"].split(",")]
    SEAS = [n for n in SEAS if n in os.environ["PL_ONLY"].split(",")]


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "pl_shots", timeout=1500)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("pl_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("pl_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(5)

    def settle(tag, most=float(os.environ.get("PL_MOST", 25.0))):
        begun = time.monotonic()
        wait(0.6)
        while tool("get_live_water")["moving"] and time.monotonic() - begun < most:
            editor.hover(10)
        names = [w["name"] for w in tool("get_water")["water"]]
        say(f"{tag}: still after {time.monotonic() - begun:.1f} s, moving {tool('get_live_water')['moving']}, water {names}")

    def views(name, x, z, level, size):
        far = max(12.0, 0.75 * size)
        tool("set_camera", {"position": [x + far, level + 2.5 + 0.06 * size, z + 0.5 * far], "look_at": [x, level, z]})
        wait(1.2)
        shot(f"pl_{name}_shore")
        tool("set_camera", {"position": [x + 0.6 * far, level + 1.1 * far, z + 0.6 * far], "look_at": [x, level, z]})
        wait(1.2)
        shot(f"pl_{name}_above")

    try:
        set_resolution(editor, 1920, 1080)
        tool("new_scene")
        tool("create_terrain", {"from": [-512, -512], "to": [500, 500], "hills": {"amplitude": 14.0, "size": 220.0}})
        tool("set_terrain_layers", {"layers": [{"base_color": [0.10, 0.16, 0.05], "roughness": 0.95},
                                               {"base_color": [0.28, 0.24, 0.18], "roughness": 0.9, "min_slope": 24, "max_slope": 90}]})
        for name in LAND:
            put = tool("place_water", {"name": name, "preset": name, "x": 0.0, "z": 0.0})
            if put["kind"] == "river":
                mid = put["path"][2]
                x, z, level, size = mid["x"], mid["z"], mid["level"], 4.0 * mid["width"]
            else:
                x, z, level = 0.0, 0.0, put["level"]
                size = max(p[0] for p in put["outline"]) - min(p[0] for p in put["outline"])
            views(name + "_new", x, z, level, size)
            settle(name)
            views(name, x, z, level, size)
            if name == "wide_river":
                for step in range(20):
                    tool("edit_water_points", {"name": name, "op": "move", "point": 2, "x": x + step, "z": z + 2.0 * step})
                    editor.hover(1)
                settle("dragged")
                # (Still moving: what the live water says of itself for 40 s more, and where the river lies.)
                if tool("get_live_water")["moving"]:
                    import json
                    for _ in range(8):
                        wait(5.0)
                        say("  dragged, later: " + json.dumps(tool("get_live_water")))
                    say("  dragged river: " + json.dumps([w for w in tool("get_water")["water"] if w["name"] == name])[:1500])
                views("dragged", x, z, level, size)
            tool("remove_water", {"name": name})
            settle(name + " gone")
            if name in ("wide_river", "mountain_lake"):
                views(name + "_gone", x, z, level, size)
            for w in tool("get_water")["water"]:
                say(f"  LEFT BEHIND: {w['name']} level {w['level']:.2f}")
                tool("remove_water", {"name": w["name"]})
        for name in SEAS:
            put = tool("place_water", {"name": name, "preset": name, "x": 0.0, "z": 0.0})
            settle(name, 5.0)
            wait(3.0)
            views(name, 0.0, 0.0, put["level"], 60.0)
            tool("remove_water", {"name": name})
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
