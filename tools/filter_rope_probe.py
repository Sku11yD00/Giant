#!/usr/bin/env python3
"""Pictures of the colour-blind filter and of ropes and chains: not a gate (it fails nothing).

    python filter_rope_probe.py <full path to giant_editor.exe> [width height] [editor options...]

Builds the sandbox's town, hangs two ropes and two chains between points in
front of the camera (one of each with a free end), pushes them, and takes
pictures: the ropes, then the same view under each colour filter. Prints a JSON
summary (get_ropes, frame times) last. A step that fails is noted and the rest
go on.
"""
import json
import sys

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

AT = (-18.0, 3.0, 26.0)   # over the ground there
LOOK = (-8.0, 2.5, 13.5)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "filter_rope_probe", timeout=1800)
    summary = {}
    tool = editor.tool

    def attempt(what, call):
        try:
            summary[what] = call()
        except Exception as error:  # noqa: BLE001 (a probe: the rest is still wanted)
            summary[what] = {"error": str(error)}

    def picture(what):
        editor.hover(90)
        times = sorted(tool("get_engine_info")["frame_times"]["recent_ms"][-90:])
        saved = tool("capture_screenshot", {"max_width": 3840, "file_name": f"filter_rope_{what}"}).get("saved_to")
        return {"saved_to": saved, "median_ms": round(times[len(times) // 2], 2), "worst_ms": round(times[-1], 2)}

    try:
        info = tool("get_engine_info")
        summary["adapter"] = f"{info['adapter']} ({info['backend']})"
        summary["pixels"] = list(set_resolution(editor, *size))
        sandbox.build_town(tool, clock=16.5)
        tool("set_time", {"on": False})
        heights = tool("get_terrain", {"points": [[AT[0], AT[2]], [LOOK[0], LOOK[2]]]})["heights"]
        eye = [AT[0], heights[0] + AT[1], AT[2]]
        look = [LOOK[0], heights[1] + LOOK[1], LOOK[2]]
        tool("set_camera", {"position": eye, "look_at": look})
        ground = heights[1]
        lines = [("probe rope", "rope", True, 0.0, 0.04), ("probe chain", "chain", True, 1.5, 0.08),
                 ("probe loose rope", "rope", False, 3.0, 0.04), ("probe loose chain", "chain", False, 4.5, 0.08)]
        for (name, look_of, held, off, thick) in lines:
            attempt("create " + name, lambda name=name, look_of=look_of, held=held, off=off, thick=thick: tool(
                "create_entity", {"name": name, "shape": "rope",
                                  "position": [LOOK[0] - 3.0, ground + 4.0, LOOK[2] + off],
                                  "rope": {"end": [6.0, 0.0, 0.0], "hold_end": held, "slack": 1.25, "thickness": thick,
                                           "look": look_of}}).get("id"))
        editor.hover(240)  # they fall and settle
        attempt("ropes_settled", lambda: tool("get_ropes"))
        attempt("picture_ropes", lambda: picture("ropes"))
        attempt("push", lambda: tool("push_ropes", {"position": [LOOK[0], ground + 3.0, LOOK[2] + 2.0], "radius": 6.0,
                                                    "velocity": [0.0, 1.0, 6.0]}))
        editor.hover(20)
        attempt("picture_pushed", lambda: picture("pushed"))
        attempt("ropes_pushed", lambda: tool("get_ropes"))
        for kind in ("protanopia", "deuteranopia", "tritanopia"):
            attempt("filter_" + kind, lambda kind=kind: (tool("set_render_settings", {"colour_filter": kind,
                                                                                    "colour_filter_strength": 1.0}),
                                                         picture(kind))[1])
        attempt("filter_none", lambda: (tool("set_render_settings", {"colour_filter": "none"}), picture("none"))[1])
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
