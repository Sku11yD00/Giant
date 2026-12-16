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

VIEWS = [
    ("down759", [758.7, 38.0, 35.3], [758.7, 8.0, 34.8]),
    ("above100", [100.0, 88.0, 57.9], [100.0, 28.0, 56.9]),
    ("lake3", [700.0, 10.5, 40.0], [790.0, 8.0, 30.0]),        # low over pool 3, looking across at the woods
    ("lake3_far", [690.0, 16.0, 60.0], [800.0, 8.0, 20.0]),
]
OFFS = [
    ("all", {}),
    ("planar_off", {"planar_water": False}),
    ("screen_off", {"screen_space_reflections": False}),
    ("gi_off", {"gi": False}),
    ("reflections_off", {"reflections": False}),
    ("shadows_off", {"shadows": False}),
    ("msaa_off", {"multisampling": False}),
    ("water_off", {"water": False}),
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
                out.write(f"line_{view}_{name}.png camera {pos} looking at {look} change {change}\n")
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
