#!/usr/bin/env python3
"""Footprints probe: pictures and cost of the small footprints (set_footprints) left by people walking
near the camera. Not a gate: it fails nothing, but says what it saw.

    python footprints_probe.py giant_editor.exe [width height] [editor options...]

Flat ground (dirt, then snow), PROBE_WALKERS people (default 24) walking back and forth along a few
lanes in front of the camera, so their prints pile into trodden paths. Pictures from eye height and
from above, on dirt and on snow; then the most prints kept (PROBE_MOST, default 512, within PROBE_REACH
metres, default 30; 4096 and 60 for the worst case, thousands in view; PROBE_SECONDS of walking, default 60)
and the GPU's passes timed with them and with prints off (set_footprints on false clears them).

Pictures go to screenshots/footprints_<view>.png next to the editor; the window is sized to
width x height (default 3840 2160). Counts and timings are printed.
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402
from n2_gate import set_resolution  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GROUND = 10.0
WALKERS = int(os.environ.get("PROBE_WALKERS", "24"))
SECONDS = float(os.environ.get("PROBE_SECONDS", "60"))
MOST = int(os.environ.get("PROBE_MOST", "512"))
REACH = float(os.environ.get("PROBE_REACH", "30"))  # (60 with PROBE_MOST=4096: the worst case, thousands in view)
VIEWS = {
    "eye": ((0.0, GROUND + 1.7, -4.0), (0.0, GROUND, 8.0)),
    "low": ((1.5, GROUND + 0.6, 2.0), (0.0, GROUND, 6.0)),
    "above": ((0.0, GROUND + 6.0, 4.0), (0.0, GROUND, 10.0)),
    "far": ((0.0, GROUND + 2.0, -25.0), (0.0, GROUND, 10.0)),
}


def gpu(editor, frames=40):
    passes = editor.gpu_passes(frames)
    total = sum(v for v in passes.values() if isinstance(v, (int, float)))
    return total, passes.get("shading", 0.0)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    exe = sys.argv[1]
    rest = sys.argv[2:]
    size = (3840, 2160)
    if len(rest) >= 2 and rest[0].isdigit() and rest[1].isdigit():
        size = (int(rest[0]), int(rest[1]))
        rest = rest[2:]
    editor = Editor(exe, rest, "footprints_probe", timeout=3600)
    try:
        tool = editor.tool
        width, height = set_resolution(editor, *size)
        print(f"footprints_probe: {width}x{height} pixels, {tool('get_engine_info')['adapter']}")
        with tempfile.TemporaryDirectory() as folder:
            tool("new_scene")
            tool("create_terrain", {"from": [-128, -128], "to": [127, 127], "samples": 64, "height": GROUND})
            tool("set_terrain_material", {"base_color": [0.32, 0.26, 0.19], "roughness": 0.95})
            tool("set_time", {"on": False})
            tool("set_render_settings", {"auto_exposure": False})
            person = os.path.join(folder, "person.glb")
            write_person(person, detail=0.3)
            ids = []
            lanes = []
            for k in range(WALKERS):
                x = -3.0 + 6.0 * (k % 6) / 5.0
                z = 4.0 + 1.5 * (k // 6)
                e = tool("create_entity", {"name": f"walker{k}", "shape": "mesh", "mesh": person, "body": "none",
                                           "position": [x, GROUND, z]})
                ids.append(e["id"])
                tool("set_animation", {"id": e["id"], "clip": "idle", "matched": ["*"]})
                lanes.append((x, z))
            tool("set_footprints", {"on": True, "most": MOST, "reach": REACH})
            tool("simulate", {"on": True})
            editor.hover(120)

            def walk(seconds):
                # Back and forth along each lane, 12 m a leg (the same strip: prints pile up).
                legs = max(1, int(seconds / 9.0))
                for leg in range(legs):
                    for i, (x, z) in enumerate(lanes):
                        to = z + 12.0 if leg % 2 == 0 else z
                        tool("walk_to", {"id": ids[i], "to": [x + 0.2 * (leg % 3), GROUND, to]})
                    editor.hover(int(9.0 * 60))

            def shots(ground):
                for name, (eye, look) in VIEWS.items():
                    tool("set_camera", {"position": list(eye), "look_at": list(look)})
                    editor.hover(30)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"footprints_{ground}_{name}"})

            walk(18.0)
            print("footprints_probe: dirt", tool("get_footprints"))
            shots("dirt")
            # Snow: the same ground, its layer read as snow (deeper, bluer, crisp).
            try:
                tool("set_terrain_layers", {"layers": [{"base_color": [0.86, 0.88, 0.92], "roughness": 0.7, "ground": "snow"}]})
                tool("set_footprints", {"on": False})
                tool("set_footprints", {"on": True})
                walk(18.0)
                print("footprints_probe: snow", tool("get_footprints"))
                shots("snow")
            except RuntimeError as e:
                print(f"footprints_probe: no snow layer ({e})")
            # The most: a long walk, then the cost with them and without.
            walk(SECONDS)
            got = tool("get_footprints")
            print("footprints_probe: after the long walk", got)
            eye, look = VIEWS["eye"]
            tool("set_camera", {"position": list(eye), "look_at": list(look)})
            tool("capture_screenshot", {"max_width": 3840, "file_name": "footprints_most_eye"})
            for i in ids:
                tool("stop_walker", {"id": i})
            editor.hover(120)
            on_total, on_shading = gpu(editor)
            tool("set_footprints", {"on": False})
            editor.hover(30)
            off_total, off_shading = gpu(editor)
            print(f"footprints_probe: {got['prints']} prints in view; GPU total {on_total:.3f} ms with them, "
                  f"{off_total:.3f} without ({on_total - off_total:+.3f}); shading {on_shading:.3f} vs "
                  f"{off_shading:.3f} ({on_shading - off_shading:+.3f})")
            lf = editor.last_frame()
            print(f"footprints_probe: last frame {lf}")
        print("footprints_probe: pictures in screenshots/footprints_*.png")
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
