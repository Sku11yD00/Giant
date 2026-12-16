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

# Round line4: why the lake's planar mirror shows nothing. Posts standing 15 m out of the water
# (near, middle, far) across the big lake at the basin inlet; the mirror alone ("planar_only": the voxel
# cone and the screen ray off) with one thing changed at a time.
VIEWS = [
    ("posts", [-250.0, 31.0, -95.0], [-150.0, 28.0, -60.0]),
]
POSTS = [([-235.0, 35.5, -90.0], [1.0, 0.1, 0.1]), ([-193.4, 35.5, -75.1], [1.0, 0.9, 0.1]), ([-137.0, 35.5, -55.4], [1.0, 0.1, 1.0])]
ONLY = {"gi": False, "screen_space_reflections": False}
OFFS = [
    ("all", {}),
    ("planar_only", dict(ONLY)),
    ("planar_only_vertex", dict(ONLY, mesh_shaders=False)),
    ("planar_only_scale1", dict(ONLY, planar_water_scale=1.0)),
    ("planar_only_lod", dict(ONLY, lod_error_pixels=4.0)),
    ("planar_only_nofoliage_far0", dict(ONLY, planar_water_far=0.0)),
    ("nothing", dict(ONLY, planar_water=False)),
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
        for at, color in POSTS:
            made = tool("create_entity", {"shape": "cube", "position": at, "scale": [3.0, 15.0, 3.0],
                                          "base_color": color})
            out.write(f"post {made.get('id')} at {made.get('position')}\n")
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
