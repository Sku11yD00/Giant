#!/usr/bin/env python3
"""Pictures of the picture look, depth of field and photo mode, to look at: not a gate (it fails nothing).

    python looks_probe.py giant_editor.exe [width height] [editor options...]

Builds the sandbox's town (sandbox.py's build_town) and takes pictures from one
place in it: plain, with a warm grade, vignette and film grain, with depth of
field focused near and far, then played, in photo mode (tilted, zoomed, its own
focus) with take_photo. Pictures are saved as screenshots/looks_<what>.png next
to the editor (take_photo's go to photos/); a JSON summary with frame times is
printed last. A step that fails is noted in the summary and the rest go on.
"""
import json
import sys

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

CAMERA = ((-18.0, 2.2, 26.0), (6.0, 2.0, -4.0))  # over the ground there, looked at over it


def frame_times(editor, frames=240):
    editor.hover(frames)
    times = sorted(editor.tool("get_engine_info")["frame_times"]["recent_ms"][-frames:])
    return {"median_ms": round(times[len(times) // 2], 2), "worst_ms": round(times[-1], 2)}


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "looks_probe", timeout=1800)
    summary = {"steps": {}}
    tool = editor.tool

    def step(what, settings=None, call=None):
        try:
            if settings is not None:
                tool("set_render_settings", settings)
            if call is not None:
                call()
            times = frame_times(editor)
            saved = tool("capture_screenshot", {"max_width": 3840, "file_name": f"looks_{what}"}).get("saved_to")
            summary["steps"][what] = {"frames": times, "saved_to": saved}
        except Exception as error:  # noqa: BLE001 (a probe: the rest of the pictures are still wanted)
            summary["steps"][what] = {"error": str(error)}

    try:
        info = tool("get_engine_info")
        summary["adapter"] = f"{info['adapter']} ({info['backend']})"
        summary["pixels"] = list(set_resolution(editor, *size))
        sandbox.build_town(tool, clock=16.5)
        tool("set_time", {"on": False})
        (at, look) = CAMERA
        heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
        eye = [at[0], heights[0] + at[1], at[2]]
        tool("set_camera", {"position": eye, "look_at": [look[0], heights[1] + look[1], look[2]]})
        editor.hover(180)

        step("plain")
        step("warm_vignette_grain", {"grade_temperature": 0.35, "grade_gain": [1.05, 1.0, 0.95], "vignette": 0.5,
                                     "film_grain": 0.35})
        step("cool_flat", {"grade_temperature": -0.4, "vignette": 0.0, "film_grain": 0.0, "grade_gain": [1, 1, 1]})
        step("look_off", {"grade_temperature": 0.0})
        step("dof_near", {"depth_of_field": True, "dof_focus": 6.0, "dof_range": 1.5, "dof_falloff": 8.0, "dof_blur": 0.8})
        step("dof_far", {"dof_focus": 60.0, "dof_range": 10.0, "dof_falloff": 20.0})
        step("dof_off", {"depth_of_field": False})

        def photo(name, fields):
            def run():
                tool("set_photo_mode", dict({"on": True}, **fields))
                editor.hover(60)
                summary.setdefault("photos", {})[name] = tool("take_photo", {"name": f"looks_{name}", "preview": False})
            return run

        try:
            tool("play", {"on": True})
            editor.hover(120)
        except Exception as error:  # noqa: BLE001
            summary["play_error"] = str(error)
        step("photo_wide", call=photo("wide", {"fov": 90.0, "tilt": 0.0, "hide_ui": True}))
        step("photo_tilt_zoom", call=photo("tilt_zoom", {"fov": 30.0, "tilt": 20.0}))
        step("photo_focus", call=photo("focus", {"fov": 45.0, "tilt": 0.0, "focus": 5.0, "focus_blur": 0.9}))
        try:
            summary["photo_mode"] = tool("get_photo_mode")
            tool("set_photo_mode", {"on": False})
            tool("play", {"on": False})
        except Exception as error:  # noqa: BLE001
            summary["leave_error"] = str(error)
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
