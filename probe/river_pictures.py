#!/usr/bin/env python3
"""Pictures of the valley gate's river, close: where it meets each lake, and along it low.
Put it next to valley_gate.py in the editor's folder:  python river_pictures.py giant_editor.exe
Pictures go to screenshots/river_*.png; a list of them to river_pictures.txt."""
import math
import os
import sys
import tempfile

from gate_common import Editor
from n2_gate import ALL_ON, set_resolution, settle
from valley_gate import build_valley, centre, wait_scatter, write_map


def main():
    folder = tempfile.mkdtemp(prefix="river_pictures_")
    map_file = os.path.join(folder, "valley.r16")
    write_map(map_file)
    editor = Editor(sys.argv[1], sys.argv[2:], "river_pictures", timeout=3000)
    tool = editor.tool
    out = open("river_pictures.txt", "w")
    try:
        set_resolution(editor, 1920, 1080)
        build_valley(tool, map_file)
        tool("set_render_settings", ALL_ON)
        bodies = tool("get_water")["water"]
        shots = []
        # Each place a river meets a lake: from 25 m up and 40 m back along the river, looking at the mouth; and straight down from 30 m.
        for b in bodies:
            if b["kind"] != "river":
                continue
            p = b["path"]
            for end, nxt in ((p[0], p[1]), (p[-1], p[-2])):
                dx, dz = end["x"] - nxt["x"], end["z"] - nxt["z"]
                length = math.hypot(dx, dz) or 1.0
                ux, uz = dx / length, dz / length
                y = end["level"]
                shots.append((f"mouth_{b['name'].replace(' ', '_')}_{round(end['x'])}",
                              [end["x"] - ux * 40, y + 25, end["z"] - uz * 40], [end["x"] + ux * 10, y, end["z"] + uz * 10]))
                shots.append((f"mouth_down_{b['name'].replace(' ', '_')}_{round(end['x'])}",
                              [end["x"], y + 30, end["z"] + 0.5], [end["x"], y, end["z"]]))
        # Along the river, every 150 m, 8 m over the water, looking downstream; and from 60 m up looking down on it.
        for x in range(-950, 1000, 150):
            z = centre(x)
            level = tool("get_water", {"points": [[x, z]]})["at"][0]
            ground = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
            y = level["level"] if level else ground
            shots.append((f"along_{x}", [x - 30, y + 8, centre(x - 30)], [x + 40, y, centre(x + 40)]))
            shots.append((f"above_{x}", [x, y + 60, z + 1], [x, y, z]))
        for name, pos, look in shots:
            tool("set_camera", {"position": pos, "look_at": look})
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            wait_scatter(editor, 3000)
            settle(editor, 6000)
            editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"river_{name}"}})
            out.write(f"river_{name}.png camera {[round(v, 1) for v in pos]} looking at {[round(v, 1) for v in look]}\n")
            out.flush()
            print(f"river_pictures: {name}")
        editor.close()
    except Exception as error:
        out.write(f"FAILED: {error}\n")
        print(f"river_pictures: FAILED: {error}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()
