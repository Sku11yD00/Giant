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
import os
import sys
import tempfile

from gate_common import Editor, decode_png, describe, frame_stats
from n2_gate import set_resolution, settle
import sandbox

PLACES = {
    # (position over the ground, looked at over the ground): metres from the town's middle.
    "deep": ((0.0, 1.7, 180.0), (30.0, 4.0, 230.0)),
    "edge": ((0.0, 1.7, 135.0), (0.0, 2.0, 60.0)),
    "floor": ((-40.0, 1.7, -170.0), (-36.0, 0.0, -164.0)),
    "west": ((-170.0, 1.7, 20.0), (-230.0, 6.0, 40.0)),
    # Looking down at the ground under the crowns, as in the owner's pictures of the shadows.
    "down": ((10.0, 1.7, 200.0), (12.0, 0.0, 203.0)),
    # From up high (a giant's eyes, or the player on her), out over the woods to the far field.
    "high": ((0.0, 28.0, 150.0), (0.0, 22.0, 700.0)),
    "high_west": ((-120.0, 32.0, 0.0), (-700.0, 24.0, 40.0)),
}
# WOODS_PLACES=high,high_west: only those places; WOODS_QUICK=1: no walk and no settings changed one by one.
if os.environ.get("WOODS_PLACES"):
    PLACES = {k: v for k, v in PLACES.items() if k in os.environ["WOODS_PLACES"].split(",")}
QUICK = os.environ.get("WOODS_QUICK") == "1"
CHANGES = (
    ("multisampling off", {"multisampling": False}),
    ("surfaces 2", {"multisampling_surfaces": 2}),
    ("gi off", {"gi": False}),
    ("sun shadows off", {"shadows": False}),
    ("softness 0", {"shadow_softness": 0.0}),
    ("softness 1", {"shadow_softness": 1.0}),
    ("reflections off", {"reflections": False, "screen_space_reflections": False}),
    ("ao off", {"ambient_occlusion": False}),
    ("contact shadows off", {"contact_shadows": False}),
    ("local lights off", {"local_lights": False}),
)


def black_pixels(shot):
    """How many pixels of a saved screenshot are (near) black: all three channels under 3. Shading that
    loses a surface's light (a NaN, a lost mix) shows as black specks along edges, which a time does not."""
    try:
        with open(shot["saved_to"], "rb") as file:
            _, _, pixels = decode_png(file.read())
    except (KeyError, OSError, RuntimeError):
        return None
    view = memoryview(pixels)
    return sum(1 for i in range(0, len(view), 4) if view[i] < 3 and view[i + 1] < 3 and view[i + 2] < 3)


def shading(editor):
    """The shading pass's time plus the bounce light, sun shadow and edge surface passes ahead of it,
    where there are some (those parts of shading's work moved there)."""
    passes = editor.gpu_passes(30)
    ms = passes.get("shading")
    if ms is not None:
        ms += passes.get("bounce light", 0.0) + passes.get("sun shadows", 0.0) + passes.get("edge surfaces", 0.0)
    return ms, passes


def walk(editor, town_h):
    """Stands at points 4 m apart along a line through the wood at eye height, looking along it: the shading
    pass's time at each, and pictures where it is most."""
    tool = editor.tool
    xs = [(-60.0 + 4.0 * k, 150.0 + 3.0 * k) for k in range(31)]
    points = [(x, z) for x, z in xs] + [(x, z + 2.0) for x, z in xs]
    heights = tool("get_terrain", {"points": [list(p) for p in points]})["heights"]
    rows = []
    for k, (x, z) in enumerate(xs):
        position = [x, heights[k] + 1.7, z]
        look_at = [x + 4.0, heights[len(xs) + k] + 1.6, z + 5.0]
        tool("set_camera", {"position": position, "look_at": look_at})
        editor.hover(25)
        ms, passes = shading(editor)
        frame = editor.last_frame()
        rows.append((ms or 0.0, k, position, look_at, frame.get("multisampled"), frame.get("samples"),
                     passes.get("shadows"), passes.get("gi")))
        print(f"woods_probe: walk {k} at ({x:.0f}, {z:.0f}): shading {ms if ms is None else round(ms, 2)} ms, "
              f"multisampled {frame.get('multisampled')}, samples {frame.get('samples')}, "
              f"shadows {passes.get('shadows')}, frame {frame.get('frame_ms', frame.get('ms'))}")
    rows.sort(key=lambda r: -r[0])
    for rank, (ms, k, position, look_at, *_rest) in enumerate(rows[:2]):
        tool("set_camera", {"position": position, "look_at": look_at})
        editor.hover(25)
        print(f"woods_probe: walk most {rank}: point {k}, shading {ms:.2f} ms")
        tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_walk{rank}_lit"})
        for view in ("lighting", "shadow_filter"):
            tool("set_render_settings", {"debug_view": view})
            editor.hover(20)
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_walk{rank}_{view}"})
        tool("set_render_settings", {"debug_view": "lit"})
        editor.hover(10)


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
        with tempfile.TemporaryDirectory() as folder:
            _, _, notes = sandbox.place_characters(tool, town_h, None, None, folder)
        for note in notes:
            print(f"woods_probe: {note}")
        base = tool("get_render_settings")
        print("woods_probe: settings: " + ", ".join(
            f"{k} {base.get(k)}" for k in ("lod_error_pixels", "multisampling", "multisampling_surfaces",
                                          "multisampling_samples", "shadow_softness", "gi", "shadows",
                                          "supersampling", "grow_pixels")))
        if not QUICK:
            walk(editor, town_h)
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
            black = black_pixels(tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_lit"}))
            print(f"woods_probe: {name}: black pixels {black}")
            for view in ("lighting", "shadow_search", "shadow_filter", "far_woods"):
                tool("set_render_settings", {"debug_view": view})
                editor.hover(20)
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_{view}"})
            tool("set_render_settings", {"debug_view": "lit"})
            editor.hover(20)
            changes = CHANGES
            if "half_size_bounce" in base:
                changes = changes + (("bounce pass off", {"half_size_bounce": False}),)
            if "sun_pass" in base:
                changes = changes + (("sun pass off", {"sun_pass": False}),)
            if "edge_pass" in base:
                changes = changes + (("edge pass off", {"edge_pass": False}),)
            for label, change in (() if QUICK else changes):
                on, _ = shading(editor)
                undo = {key: base.get(key) for key in change}
                tool("set_render_settings", change)
                editor.hover(20)
                off, _ = shading(editor)
                if label.startswith("softness"):
                    tag = label.replace(" ", "")
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_{tag}"})
                    tool("set_render_settings", {"debug_view": "lighting"})
                    editor.hover(20)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_{tag}_lighting"})
                    tool("set_render_settings", {"debug_view": "lit"})
                if label == "bounce pass off":
                    # (Against the pictures above: the same light looked up in shading itself.)
                    tool("set_render_settings", {"debug_view": "lighting"})
                    editor.hover(20)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_nobounce_lighting"})
                    tool("set_render_settings", {"debug_view": "lit"})
                    editor.hover(20)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_nobounce_lit"})
                if label == "multisampling off":
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_nomsaa"})
                if label in ("multisampling off", "gi off", "edge pass off"):
                    # (Black specks that come and go with a setting point at that setting's path.)
                    shot = tool("capture_screenshot", {"max_width": 3840, "file_name": f"woods_{name}_black_check"})
                    print(f"woods_probe: {name}: {label}: black pixels {black_pixels(shot)}")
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
