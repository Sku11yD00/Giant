#!/usr/bin/env python3
"""fargrass7b: the far-grass ground's light against the blades', on one view, settled.

    python fargrass7b_probe.py giant_editor.exe [width height] [editor options...]

Builds grass_stress_probe's scene (the sandbox town and its meadow), goes to its `high` view with
foliage_distance 0.25 (the blades end inside the clearing; far grass on), lets auto exposure settle, and shoots:
baseline (twice, a few seconds apart, for flicker), far_grass 0, grass_shade 0, and the debug views lighting,
diffuse_light and specular_light, each restored after. Pictures: screenshots/fargrass7b_<n>_<what>.png.
"""
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from gate_common import Editor
from n2_gate import set_resolution
import sandbox
from grass_stress_probe import meadow, VIEWS

SHOTS = [
    ("baseline", {}),
    ("baseline_repeat", {}),
    ("far_grass_0", {"far_grass": 0}),
    ("grass_shade_0", {"grass_shade": 0}),
    ("debug_lighting", {"debug_view": "lighting"}),
    ("debug_diffuse_light", {"debug_view": "diffuse_light"}),
    ("debug_specular_light", {"debug_view": "specular_light"}),
    ("baseline_again", {}),
]


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (3840, 2054)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    room = int(os.environ.get("GRASS_ROOMS", "524288").split(",")[0])
    editor = Editor(sys.argv[1], args + ["--foliage-instances", str(room)], "fargrass7b", timeout=3600)
    try:
        tool = editor.tool
        set_resolution(editor, *size)
        sandbox.build_town(tool)
        tool("set_time", {"on": False})
        with tempfile.TemporaryDirectory() as folder:
            meadow(tool, folder)
            editor.hover(120)
            at, look = VIEWS["high"]
            h = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
            tool("set_camera", {"position": [at[0], h[0] + at[1], at[2]], "look_at": [look[0], h[1] + look[1], look[2]]})
            tool("set_render_settings", {"far_grass": 1, "foliage_distance": 0.25})
            editor.hover(300)  # (auto exposure settled: 5 s)
            before = tool("get_render_settings", {})
            for n, (what, change) in enumerate(SHOTS):
                if change:
                    tool("set_render_settings", change)
                editor.hover(240 if change else 180)
                name = f"fargrass7b_{n:02d}_{what}"
                tool("capture_screenshot", {"max_width": size[0], "file_name": name})
                exposure = editor.last_frame().get("exposure", {})
                print("fargrass7b_shot", json.dumps({"n": n, "what": what, "file": name, "exposure": exposure}))
                if change:
                    tool("set_render_settings", {k: before[k] for k in change})
                    editor.hover(120)
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
