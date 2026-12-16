#!/usr/bin/env python3
"""Which feature draws the dark line across the river, and how lakes mirror the woods.
Put it next to valley_gate.py in the editor's folder:  python line_probe.py giant_editor.exe --background
Same views with one feature off at a time; pictures go to screenshots/line_*.png, a list to line_probe.txt."""
import os
import sys
import tempfile

from gate_common import Editor
from n2_gate import ALL_ON, set_resolution, settle
from valley_gate import build_valley, wait_scatter, write_map

# Round line2: the big lake at the basin's inlet (pool 2), where its reflections look blocky.
VIEWS = [
    ("inlet", [-271.4, 53.0, -101.5], [-222.9, 28.0, -89.5]),
    ("inlet_low", [-250.0, 31.0, -95.0], [-150.0, 28.0, -60.0]),
    ("basin_low", [-150.0, 30.0, -40.0], [0.0, 28.0, 60.0]),
]
OFFS = [
    ("all", {}),
    ("planar_off", {"planar_water": False}),
    ("far0", {"planar_water_far": 0.0}),
    ("far600", {"planar_water_far": 600.0}),
    ("gi_off", {"gi": False}),
    ("screen_off", {"screen_space_reflections": False}),
    ("reflections_off", {"reflections": False}),
]


def main():
    folder = tempfile.mkdtemp(prefix="line_probe_")
    map_file = os.path.join(folder, "valley.r16")
    write_map(map_file)
    editor = Editor(sys.argv[1], sys.argv[2:], "line_probe", timeout=3000)
    tool = editor.tool
    out = open("line_probe.txt", "w")
    try:
        set_resolution(editor, 1920, 1080)
        build_valley(tool, map_file)
        tool("set_render_settings", ALL_ON)
        for view, pos, look in VIEWS:
            tool("set_camera", {"position": pos, "look_at": look})
            for name, change in OFFS:
                tool("set_render_settings", ALL_ON)
                tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
                if change:
                    tool("set_render_settings", change)
                wait_scatter(editor, 3000)
                settle(editor, 4000)
                editor.call("tools/call", {"name": "capture_screenshot",
                                           "arguments": {"max_width": 1920, "file_name": f"line_{view}_{name}"}})
                frame = tool("get_render_settings").get("last_frame", {})
                out.write(f"line_{view}_{name}.png camera {pos} looking at {look} change {change} last_frame {frame}\n")
                out.flush()
                print(f"line_probe: {view} {name}")
        editor.close()
    except Exception as error:
        out.write(f"FAILED: {error}\n")
        print(f"line_probe: FAILED: {error}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()
