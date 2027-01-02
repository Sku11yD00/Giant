#!/usr/bin/env python3
"""Bounce light among leaves, to time and to compare: not a gate (it fails nothing).

    python leaf_bounce_probe.py giant_editor.exe [width height] [editor options...]

Builds the sandbox's town and its wood (sandbox.py's build_town), then at a wood's edge, deep in the
wood and on the town's street times the "bounce light" pass with RenderSettings::bounce_shared at 1
(the default: leaves' and blades' pixels share lookups), 0 (each its own, as before) and 2 (for timing
alone: no such pixel looks its own up), each against the one before, measured next to each other so
drift cancels. Pictures in the "lighting" view with sharing on and off (the same light, or nearly) and
four frames in a row with wind, on and off (no shimmer: frame to frame the same change either way) are
saved as screenshots/leafbounce_<place>_<what>.png next to the editor. Times: leafbounce.txt beside them.
"""
import os
import sys
import tempfile

from gate_common import Editor
from n2_gate import set_resolution, settle
import sandbox

PLACES = {
    # (position over the ground, looked at over the ground): metres from the town's middle (woods_probe's).
    "edge": ((0.0, 1.7, 135.0), (0.0, 2.0, 60.0)),
    "deep": ((0.0, 1.7, 180.0), (30.0, 4.0, 230.0)),
    "into": ((0.0, 1.7, 120.0), (0.0, 3.0, 200.0)),  # from the open field into the wood's edge
    "street": ((0.0, 1.7, 30.0), (0.0, 1.5, -20.0)),
}
if os.environ.get("LEAF_PLACES"):
    PLACES = {k: v for k, v in PLACES.items() if k in os.environ["LEAF_PLACES"].split(",")}


def bounce_ms(editor, frames=40):
    passes = editor.gpu_passes(frames)
    return passes.get("bounce light"), passes.get("shading")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    sizes = [(1920, 1080), (3840, 2160)]
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        sizes = [(int(args[0]), int(args[1]))]
        args = args[2:]
    editor = Editor(sys.argv[1], args, "leaf_bounce_probe", timeout=3600)
    out = []

    def say(line):
        print("leaf_bounce_probe: " + line)
        out.append(line)

    try:
        tool = editor.tool
        info = tool("get_engine_info")
        say(f"{info['adapter']} ({info['backend']})")
        town_h = sandbox.build_town(tool)
        with tempfile.TemporaryDirectory() as folder:
            sandbox.place_characters(tool, town_h, None, None, folder)
        base = tool("get_render_settings")
        if "bounce_shared" not in base:
            say("this build has no bounce_shared setting")
        for size in sizes:
            width, height = set_resolution(editor, *size)
            say(f"{width}x{height}")
            for name, (at, look) in PLACES.items():
                heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
                position = [at[0], heights[0] + at[1], at[2]]
                look_at = [look[0], heights[1] + look[1], look[2]]
                tool("set_camera", {"position": position, "look_at": look_at})
                tool("set_render_settings", {"voxel_ms_per_frame": 8.0, "bounce_shared": 1})
                settle(editor, 6000)
                tool("set_render_settings", {"voxel_ms_per_frame": base.get("voxel_ms_per_frame", 1.0)})
                editor.hover(30)
                times = {}
                for round_ in range(3):
                    for mode in (1, 0, 2):
                        tool("set_render_settings", {"bounce_shared": mode})
                        editor.hover(15)
                        ms, shade = bounce_ms(editor)
                        times.setdefault(mode, []).append((ms or 0.0, shade or 0.0))
                line = f"{width}x{height} {name}: bounce light ms"
                for mode, label in ((0, "each its own"), (1, "shared"), (2, "none looked up")):
                    b = sorted(t[0] for t in times[mode])[1]
                    s = sorted(t[1] for t in times[mode])[1]
                    line += f" | {label} {b:.3f} (shading {s:.2f})"
                say(line)
                if width == sizes[0][0]:
                    for mode in (1, 0):
                        tool("set_render_settings", {"bounce_shared": mode, "debug_view": "lighting"})
                        editor.hover(20)
                        tool("capture_screenshot", {"max_width": 3840, "file_name": f"leafbounce_{name}_lighting_{mode}"})
                        tool("set_render_settings", {"debug_view": "lit"})
                        editor.hover(20)
                        tool("capture_screenshot", {"max_width": 3840, "file_name": f"leafbounce_{name}_lit_{mode}"})
                    if name in ("edge", "into"):
                        tool("set_weather", {"preset": "fair", "wind_speed": 8})
                        editor.hover(30)
                        for mode in (1, 0):
                            tool("set_render_settings", {"bounce_shared": mode, "debug_view": "lighting"})
                            editor.hover(20)
                            for k in range(4):
                                editor.hover(1)
                                tool("capture_screenshot", {"max_width": 3840, "file_name": f"leafbounce_{name}_wind{mode}_{k}"})
                        tool("set_render_settings", {"debug_view": "lit"})
                        tool("set_weather", {"preset": "fair", "wind_speed": 0})
                tool("set_render_settings", {"bounce_shared": 1})
        shot = tool("capture_screenshot", {"max_width": 64, "file_name": "leafbounce_last"})
        folder = os.path.dirname(shot.get("saved_to", "")) or "."
        with open(os.path.join(folder, "leafbounce.txt"), "w") as file:
            file.write("\n".join(out) + "\n")
        say("done")
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
