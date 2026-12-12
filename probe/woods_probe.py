#!/usr/bin/env python3
"""The sandbox's woods, to look at and to time: not a gate (it fails nothing).

    python woods_probe.py giant_editor.exe [width height] [editor options...]

Builds the sandbox's town and the wood of made trees round it (sandbox.py's
build_town: the same trees, settings and time of day), then stands still at
a few places in the wood. At each: frame times and the GPU's passes, a
picture lit and in the lighting, shadow_search and shadow_filter views, and
the shading pass's time with one setting changed at a time (each against
all on, measured next to it, so drift cancels). Pictures are saved as
screenshots/woods_<place>_<view>.png next to the editor.
"""
import sys

from gate_common import Editor, describe, frame_stats
from n2_gate import set_resolution, settle
import sandbox

PLACES = {
    # (position over the ground, looked at over the ground): metres from the town's middle.
    "deep": ((0.0, 1.7, 180.0), (30.0, 4.0, 230.0)),
    "edge": ((0.0, 1.7, 135.0), (0.0, 2.0, 60.0)),
    "floor": ((-40.0, 1.7, -170.0), (-36.0, 0.0, -164.0)),
    "west": ((-170.0, 1.7, 20.0), (-230.0, 6.0, 40.0)),
}
CHANGES = (
    ("multisampling off", {"multisampling": False}),
    ("surfaces 2", {"multisampling_surfaces": 2}),
    ("gi off", {"gi": False}),
    ("sun shadows off", {"shadows": False}),
    ("softness 0", {"shadow_softness": 0.0}),
    ("reflections off", {"reflections": False, "screen_space_reflections": False}),
    ("ao off", {"ambient_occlusion": False}),
    ("contact shadows off", {"contact_shadows": False}),
    ("local lights off", {"local_lights": False}),
)


def shading(editor):
    passes = editor.gpu_passes(30)
    return passes.get("shading"), passes


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "woods_probe", timeout=3600)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"woods_probe: {info['adapter']} ({info['backend']})")
        width, height = set_resolution(editor, *size)
        print(f"woods_probe: {width}x{height} pixels")
        town_h = sandbox.build_town(tool)
        base = tool("get_render_settings")
        print("woods_probe: settings: " + ", ".join(
            f"{k} {base.get(k)}" for k in ("lod_error_pixels", "multisampling", "multisampling_surfaces",
                                          "multisampling_samples", "shadow_softness", "gi", "shadows",
                                          "supersampling", "grow_pixels")))
        for name, (at, look) in PLACES.items():
            heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
            position = [at[0], heights[0] + at[1], at[2]]
            look_at = [look[0], heights[1] + look[1], look[2]]
            tool("set_camera", {"position": position, "look_at": look_at})
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            last, settled = settle(editor, 6000)
            tool("set_render_settings", {"voxel_ms_per_frame": base.get("voxel_ms_per_frame", 1.0)})
            recorded = editor.begin_frames()
            times = []
            for _ in range(6):
                editor.hover(30)
                times, recorded = editor.read_frames(times, recorded)
            editor.end_frames(times)
            passes = editor.gpu_passes(40)
            most = sorted(passes.items(), key=lambda item: -item[1])[:10]
            frame = editor.last_frame()
            print(f"woods_probe: {name}: settled {settled}; {describe(frame_stats(times))}; GPU ms: "
                  + ", ".join(f"{n} {ms:.2f}" for n, ms in most)
                  + f"; triangles {frame.get('triangles')}, multisampled {frame.get('multisampled')}, "
                    f"samples {frame.get('samples')}, overflow {frame.get('overflow')}")
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_lit"})
            for view in ("lighting", "shadow_search", "shadow_filter"):
                tool("set_render_settings", {"debug_view": view})
                editor.hover(20)
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_{view}"})
            tool("set_render_settings", {"debug_view": "lit"})
            editor.hover(20)
            for label, change in CHANGES:
                on, _ = shading(editor)
                undo = {key: base.get(key) for key in change}
                tool("set_render_settings", change)
                editor.hover(20)
                off, _ = shading(editor)
                if label == "softness 0":
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_softness0"})
                if label == "multisampling off":
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_nomsaa"})
                tool("set_render_settings", undo)
                editor.hover(20)
                again, _ = shading(editor)
                if on is None or off is None:
                    print(f"woods_probe: {name}: {label}: shading not timed")
                    continue
                print(f"woods_probe: {name}: {label}: shading {off:.2f} ms against {on:.2f} / {again:.2f} all on")
        log = tool("get_log")
        lines = [entry for entry in log.get("entries", []) if entry.get("level") in ("warning", "error")]
        for entry in lines[-12:]:
            print(f"woods_probe: log {entry.get('level')}: {entry.get('text')}")
        print(f"woods_probe: done (town ground {town_h} m)")
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
