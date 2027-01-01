"""The band across the wide river where the foam changes with a hard edge (PC water_place11, pl_wide_river_above): the same view
with each part of the water's shader off by turns, and from 6 m further on. Pictures: screenshots/bd_<what>.png."""
import json
import math
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
from gate_common import Editor
from n2_gate import set_resolution

WIDE = int(os.environ.get("MV_WIDE", 1920))


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "band_shots", timeout=900)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("bd_band.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("band_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(2)

    try:
        set_resolution(editor, WIDE, WIDE * 9 // 16)
        tool("new_scene")
        tool("create_terrain", {"from": [-512, -512], "to": [500, 500], "hills": {"amplitude": 14.0, "size": 220.0}})
        put = tool("place_water", {"name": "wide_river", "preset": "wide_river", "x": 0.0, "z": 0.0})
        mid = put["path"][2]
        level = mid["level"]
        far = 3.0 * mid["width"]
        wait(4.0)
        eye = [mid["x"] + 0.6 * far, level + 1.1 * far, mid["z"] + 0.6 * far]
        at = [mid["x"], level, mid["z"]]

        def view(name, dx=0.0):
            tool("set_camera", {"position": [eye[0] + dx, eye[1], eye[2]], "look_at": [at[0] + dx, at[1], at[2]]})
            wait(0.4)
            shot("bd_" + name)

        view("all")
        view("moved_x6", 6.0)
        # Nearer the band itself (about x 32, z -65).
        for k, high in enumerate((30.0, 12.0)):
            tool("set_camera", {"position": [32.0, level + high, -65.0 + 0.7 * high], "look_at": [32.0, level - 1.0, -65.0]})
            wait(0.4)
            shot(f"bd_near_{k}")
        if os.environ.get("BD_PARTS") == "0":  # (the views alone)
            view("again")
            log = str(tool("get_log"))
            say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
            say("done")
            return
        for bit in range(12):
            tool("set_render_settings", {"water_parts_off": 1 << bit})
            view(f"off_{bit}")
        tool("set_render_settings", {"water_parts_off": 0})
        for name in ("water_wakes", "water_ripples", "water_chop", "water_foam_pictures", "gi"):
            try:
                tool("set_render_settings", {name: False})
            except RuntimeError as problem:
                say(f"{name}: {str(problem)[:120]}")
                continue
            view("no_" + name)
            tool("set_render_settings", {name: True})
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
