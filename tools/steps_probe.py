#!/usr/bin/env python3
"""TRIAL, never merge: times and pictures of shorter reflection traces (RenderSettings::steps_trial).

    python steps_probe.py giant_editor.exe [width height] [editor options...]
"""
import os, sys, tempfile
from gate_common import Editor
from gate_person import write_person
from glass_probe import GROUND, cube, fresh
from n2_gate import set_resolution, settle
from reflection_probe import stand

VARIANTS = (("base", {}), ("none", {"steps_trial": 64}), ("nolamp", {"steps_trial": 32}), ("nearest", {"smooth_reflections": False}),
            ("w125", {"steps_trial": 128}), ("w150", {"steps_trial": 1}), ("w200", {"steps_trial": 2}), ("step160", {"steps_trial": 4}),
            ("half", {"steps_trial": 8}), ("stop80", {"steps_trial": 16}), ("w150step", {"steps_trial": 5}), ("w150stepstop", {"steps_trial": 21}),
            ("off", {"reflections": False}), ("noscreen", {"screen_space_reflections": False}))
BASE = {"faint_reflections": True, "steps_trial": 0, "smooth_reflections": True, "reflections": True, "screen_space_reflections": True}


def main():
    args = sys.argv[2:]
    size = (3840, 2160)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    wait = float(os.environ.get("REFLECT_WAIT", "600"))
    os.environ.setdefault("SDL_AUDIO_DRIVER", "dummy")
    editor = Editor(sys.argv[1], ["--no-vsync", *args], "steps_probe", timeout=1800)
    tool = editor.tool
    try:
        width, height = set_resolution(editor, *size)
        print(f"steps_probe: {width}x{height}, {tool('get_engine_info')['adapter']}", flush=True)
        with tempfile.TemporaryDirectory() as folder:
            whole = os.path.join(folder, "person.glb")
            write_person(whole)
            fresh(tool, 10.0)
            feet = GROUND + 0.1
            x = 60.0
            pale = [0.75, 0.73, 0.7]
            tool("create_entities", {"entities": [
                cube("floor", (0.0, GROUND + 0.05, 0.0), (12.0, 0.1, 12.0), [0.6, 0.58, 0.55], 0.5, "stone"),
                cube("floor", (20.0, GROUND + 0.05, 0.0), (12.0, 0.1, 12.0), [0.05, 0.05, 0.05], 0.5, "stone"),
                cube("floor", (x, GROUND + 0.05, 0.0), (8.0, 0.1, 10.0), [0.2, 0.15, 0.1], 0.45, "wood"),
                cube("roof", (x, GROUND + 3.2, 0.0), (8.4, 0.3, 10.4), pale, 0.9, "concrete"),
                cube("left", (x - 4.1, GROUND + 1.6, 0.0), (0.3, 3.2, 10.4), pale, 0.5, "concrete"),
                cube("right", (x + 4.1, GROUND + 1.6, 0.0), (0.3, 3.2, 10.4), pale, 0.5, "concrete"),
                cube("back", (x, GROUND + 1.6, -5.1), (8.4, 3.2, 0.3), pale, 0.5, "concrete"),
                cube("front left", (x - 2.4, GROUND + 1.6, 5.1), (3.6, 3.2, 0.3), pale, 0.9, "concrete"),
                cube("front right", (x + 2.4, GROUND + 1.6, 5.1), (3.6, 3.2, 0.3), pale, 0.9, "concrete")]})
            stand(tool, whole, 0.0, feet)
            stand(tool, whole, 20.0, feet, (0.17, 0.09, 0.06))
            stand(tool, whole, x, feet)

            def eye(at_x, close):
                if close:
                    return [at_x + 1.7, feet + 1.68, 0.55], [at_x + 1.7, feet + 1.64, 0.2]
                return [at_x, feet + 1.5, 2.9], [at_x + 0.2, feet + 0.6, -0.3]
            views = [("dark", eye(20.0, False)), ("dark_face", eye(20.0, True)), ("pale", eye(0.0, False)), ("face", eye(0.0, True)),
                     ("room", eye(x, False)), ("wet", eye(0.0, False))]
            for name, (at, look) in views:
                if name == "wet":
                    tool("set_weather", {"preset": "rain", "changes": 0, "wetness": 1})
                    editor.hover(int(wait))
                tool("set_camera", {"position": at, "look_at": look})
                settle(editor, 2000)
                editor.hover(int(min(wait, 150)))
                times = {v: [] for v, _ in VARIANTS}
                for turn in range(3):
                    for v, change in (VARIANTS if turn % 2 == 0 else VARIANTS[::-1]):
                        tool("set_render_settings", {**BASE, **change})
                        editor.hover(12)
                        times[v].append(editor.gpu_passes(40).get("shading", 0.0))
                for v, _ in VARIANTS:
                    print(f"steps_probe: {name:10} {v:13} {sorted(times[v])[1]:.3f} ({', '.join(f'{t:.3f}' for t in times[v])})", flush=True)
                for v, change in VARIANTS:
                    tool("set_render_settings", {**BASE, **change, "auto_exposure": False})
                    editor.hover(20)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"steps_{name}_{v}"})
                tool("set_render_settings", {**BASE, "auto_exposure": True})
            errors = tool("get_log", {"min_level": "error", "count": 500}).get("lines", [])
            for line in errors[-10:]:
                print(f"steps_probe: log {line}")
        print(f"steps_probe: done, {len(errors)} errors", flush=True)
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
