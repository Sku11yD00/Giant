#!/usr/bin/env python3
"""Pictures of ropes and chains lying over fixed cubes and balls: not a gate (it fails nothing).

    python rope_roof_probe.py <full path to giant_editor.exe> [width height] [editor options...]

Builds the sandbox's town, stands a shed with a pitched roof, a table and a ball
in front of the camera, and lets ropes and chains fall over them: a loose rope
and chain onto the roof's slopes, a rope held either side of the ridge, a chain
held at both ends that sags onto the table, a loose rope onto the ball and a
rope spawned straight through the shed. Takes pictures
from two sides, pushes the ropes, moves the table away and takes more. Prints a
JSON summary (get_ropes, frame times) last. A step that fails is noted and the
rest go on.
"""
import json
import sys

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

AT = (-18.0, 3.5, 26.0)   # over the ground there
LOOK = (-8.0, 2.0, 13.5)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "rope_roof_probe", timeout=1800)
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
        saved = tool("capture_screenshot", {"max_width": 3840, "file_name": f"rope_roof_{what}"}).get("saved_to")
        return {"saved_to": saved, "median_ms": round(times[len(times) // 2], 2), "worst_ms": round(times[-1], 2)}

    def brief():
        got = tool("get_ropes")
        return {key: got.get(key) for key in ("ropes", "simulated", "asleep", "grounded", "solids", "touching", "resets")}

    try:
        info = tool("get_engine_info")
        summary["adapter"] = f"{info['adapter']} ({info['backend']})"
        summary["pixels"] = list(set_resolution(editor, *size))
        sandbox.build_town(tool, clock=16.5)
        tool("set_time", {"on": False})
        x, z = LOOK[0], LOOK[2]
        spots = [[AT[0], AT[2]], [x, z], [x + 1.5, z + 5.0], [x - 3.0, z + 5.0]]
        heights = tool("get_terrain", {"points": spots})["heights"]
        ground = heights[1]
        eye = [AT[0], heights[0] + AT[1], AT[2]]
        tool("set_camera", {"position": eye, "look_at": [x, ground + LOOK[1], z + 2.0]})
        ids = {}

        def make(name, body):
            body["name"] = name
            ids[name] = tool("create_entity", body).get("id")
            return ids[name]

        # A shed 4 x 2.5 x 3 m with two roof slabs leaning together, a table and a ball.
        attempt("shed", lambda: make("probe shed", {"shape": "cube", "position": [x, ground + 1.25, z],
                                                    "scale": [4.0, 2.5, 3.0]}))
        for (side, lean) in (("near", 30.0), ("far", -30.0)):
            attempt("roof " + side, lambda side=side, lean=lean: make(
                "probe roof " + side, {"shape": "cube",
                                       "position": [x, ground + 3.0, z + (0.8 if lean > 0 else -0.8)],
                                       "rotation": {"pitch": lean}, "scale": [4.4, 0.2, 2.0]}))
        attempt("table", lambda: make("probe table", {"shape": "cube", "position": [x + 1.5, heights[2] + 0.5, z + 5.0],
                                                      "scale": [2.0, 1.0, 1.2]}))
        attempt("ball", lambda: make("probe ball", {"shape": "sphere", "position": [x - 3.0, heights[3] + 0.9, z + 5.0],
                                                    "scale": [1.8, 1.8, 1.8]}))
        ropes = [
            # A rope with a free end starts hanging straight down from where it is held: these two are held
            # above the roof's slopes, so they fall onto them and slide down over the eaves.
            ("probe roof rope", [x - 1.0, ground + 5.5, z + 0.5], [0.0, -6.0, 0.0], False, 1.0, 0.05, "rope"),
            ("probe roof chain", [x + 1.0, ground + 5.5, z - 0.4], [0.0, -6.0, 0.0], False, 1.0, 0.08, "chain"),
            # Held at both ends either side of the roof, high enough that it starts clear of it.
            ("probe ridge rope", [x, ground + 5.2, z + 2.6], [0.0, 0.0, -5.2], True, 1.25, 0.05, "rope"),
            # Held at both ends either side of the table, long enough to lie on it.
            ("probe table chain", [x - 0.5, heights[2] + 2.4, z + 5.0], [4.0, 0.0, 0.0], True, 1.3, 0.08, "chain"),
            # Held above the ball, the rest falls over it.
            ("probe ball rope", [x - 2.8, heights[3] + 3.2, z + 5.0], [0.0, -3.0, 0.0], False, 1.0, 0.05, "rope"),
            # Spawned straight through the shed's walls: it is threaded and hangs still.
            ("probe through rope", [x - 3.0, ground + 1.2, z - 0.5], [6.0, 0.0, 0.0], True, 1.2, 0.05, "rope"),
        ]
        for (name, at, end, held, slack, thick, look_of) in ropes:
            attempt("create " + name, lambda name=name, at=at, end=end, held=held, slack=slack, thick=thick,
                    look_of=look_of: make(name, {"shape": "rope", "position": at,
                                                 "rope": {"end": end, "hold_end": held, "slack": slack,
                                                          "thickness": thick, "look": look_of}}))
        editor.hover(360)  # they fall and settle
        attempt("ropes_settled", brief)
        for name in [r[0] for r in ropes]:
            if isinstance(ids.get(name), int):
                attempt("line " + name, lambda name=name: {
                    key: value for key, value in tool("get_ropes", {"id": ids[name]})["line"].items() if key != "points"})
        attempt("picture_front", lambda: picture("front"))
        attempt("camera_side", lambda: tool("set_camera", {"position": [x + 9.0, ground + 4.5, z + 7.0],
                                                           "look_at": [x, ground + 2.0, z + 1.5]}))
        attempt("picture_side", lambda: picture("side"))
        attempt("camera_top", lambda: tool("set_camera", {"position": [x - 2.0, ground + 11.0, z + 9.0],
                                                          "look_at": [x, ground + 2.0, z + 1.0]}))
        attempt("picture_top", lambda: picture("top"))
        attempt("camera_back", lambda: tool("set_camera", {"position": eye, "look_at": [x, ground + LOOK[1], z + 2.0]}))
        attempt("push", lambda: tool("push_ropes", {"position": [x, ground + 3.0, z + 2.0], "radius": 9.0,
                                                    "velocity": [2.0, 2.0, -5.0]}))
        editor.hover(25)
        attempt("picture_pushed", lambda: picture("pushed"))
        editor.hover(300)
        attempt("ropes_after_push", brief)
        # The table taken away: the chain that lay on it wakes and hangs.
        if isinstance(ids.get("probe table"), int):
            attempt("table_moved", lambda: tool("set_entity", {"id": ids["probe table"],
                                                               "position": [x + 1.5, heights[2] + 0.5, z + 9.0]}))
        editor.hover(240)
        attempt("picture_table_gone", lambda: picture("table_gone"))
        attempt("ropes_last", brief)
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
