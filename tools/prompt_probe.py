#!/usr/bin/env python3
"""Pictures of a use point's prompt in play, and what the gamepad reads: not a gate (it fails nothing).

    python prompt_probe.py <full path to giant_editor.exe> [width height] [editor options...]

Builds the sandbox's town, puts a use point 1.5 m in front of the camera,
plays, and takes pictures with the prompt shown (screenshots/prompt_*.png and a
take_photo with the game's UI). Prints a JSON summary with get_uses' playing
part and get_gamepad last. A step that fails is noted and the rest go on.
"""
import json
import math
import sys

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

AT = (-18.0, 1.7, 26.0)   # over the ground there
LOOK = (6.0, 1.7, -4.0)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "prompt_probe", timeout=1800)
    summary = {}
    tool = editor.tool

    def attempt(what, call):
        try:
            summary[what] = call()
        except Exception as error:  # noqa: BLE001 (a probe: the rest is still wanted)
            summary[what] = {"error": str(error)}

    def picture(what):
        return tool("capture_screenshot", {"max_width": 3840, "file_name": f"prompt_{what}"}).get("saved_to")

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
        d = [look[i] - eye[i] for i in range(3)]
        far = math.sqrt(sum(v * v for v in d))
        point = [eye[i] + d[i] / far * 1.5 for i in range(3)]
        attempt("set_use", lambda: tool("set_use", {"name": "probe_gate", "position": point, "reach": 4.0,
                                                    "label": "open the gate", "through_walls": True}))
        editor.hover(120)
        attempt("play", lambda: tool("play", {"on": True}))
        editor.hover(180)
        attempt("uses_playing", lambda: tool("get_uses").get("playing"))
        attempt("picture_prompt", lambda: picture("shown"))
        attempt("photo_with_ui", lambda: tool("take_photo", {"name": "prompt_ui", "ui": True, "preview": False}))
        attempt("gamepad", lambda: tool("get_gamepad"))
        attempt("use", lambda: tool("use"))
        editor.hover(30)
        attempt("uses_after_use", lambda: tool("get_uses").get("playing"))
        attempt("stop", lambda: tool("play", {"on": False}))
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
