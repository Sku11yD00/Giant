#!/usr/bin/env python3
"""What people on the screen cost shading, to look at and to time: not a gate (it fails nothing).

    python people_probe.py giant_editor.exe [width height] [editor options...]

A crowd of the gates' person (skin, clothes, eyes; the file is written here) on open ground, standing still:
filling the screen, a face close up, one person far away, and all of them behind the eye. At each: the GPU's
passes (the median of five readings) and a picture, screenshots/people_<place>.png next to the editor.
PEOPLE_PARTS=1: at the first two also shading's time with one thing at a time turned off, each between two
readings with everything on.
"""
import os
import sys
import tempfile

from gate_common import Editor
from gate_person import write_person
from glass_probe import GROUND, cube, fresh
from n2_gate import set_resolution, settle

PARTS = ("character_occlusion", "gi_characters", "gi", "reflections", "screen_space_reflections", "ambient_occlusion",
         "contact_shadows", "shadows", "subsurface_scattering", "skin_relief", "grime", "local_lights", "multisampling",
         "physical_sky", "clouds", "wet_surfaces", "air_light")
ROWS, ACROSS = int(os.environ.get("PEOPLE_ROWS", "6")), int(os.environ.get("PEOPLE_ACROSS", "12"))


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (3840, 2160)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    os.environ.setdefault("SDL_AUDIO_DRIVER", "dummy")
    editor = Editor(sys.argv[1], args, "people_probe", timeout=1800)
    tool = editor.tool
    try:
        width, height = set_resolution(editor, *size)
        print(f"people_probe: {width}x{height} pixels, {tool('get_engine_info')['adapter']}", flush=True)
        with tempfile.TemporaryDirectory() as folder:
            whole = os.path.join(folder, "person.glb")
            write_person(whole)
            fresh(tool, 11.0)
            tool("create_entities", {"entities": [
                cube("floor", (0.0, GROUND + 0.05, 0.0), (60.0, 0.1, 160.0), [0.35, 0.33, 0.3], 0.8, "stone")]})
            first = tool("import_mesh", {"path": whole})["parts"][0]["name"]
            feet = GROUND + 0.1
            spots = [((a - (ACROSS - 1) / 2) * 0.62 + 0.2 * (r % 2), -r * 0.7) for r in range(ROWS) for a in range(ACROSS)]
            for i, (x, z) in enumerate(spots + [(0.0, -70.0)]):
                looks = {"skin": {"base_color": [0.78 - 0.05 * (i % 6), 0.57 - 0.05 * (i % 6), 0.46 - 0.05 * (i % 6)], "roughness": 0.5,
                                  "skin": {"scatter": 0.012}},
                         "clothes": {"base_color": [0.15 + 0.07 * (i % 5), 0.12 + 0.05 * (i % 4), 0.3 - 0.04 * (i % 6)], "roughness": 0.85},
                         "eye": {"base_color": [0.9, 0.9, 0.88], "roughness": 0.1,
                                 "eye": {"iris_radius": 0.3, "iris_color": [0.1, 0.3, 0.5], "tear_line": 1.0}}}
                own = looks.pop(first)
                tool("create_entity", {"name": f"Person {i}", "shape": "mesh", "mesh": whole, "position": [x, feet, z],
                                       "body": "none", **own, "parts": looks})
            editor.hover(200)
            places = {
                "crowd": ((0.0, feet + 1.55, 1.6), (0.0, feet + 1.35, 0.0)),
                "face": ((0.31, feet + 1.7, 0.45), (0.31, feet + 1.68, 0.0)),
                "far": ((0.0, feet + 1.6, -12.0), (0.0, feet + 1.0, -70.0)),
                "behind": ((0.0, feet + 1.6, 3.0), (0.0, feet + 1.0, 60.0)),
            }
            for name, (eye, look) in places.items():
                tool("set_camera", {"position": list(eye), "look_at": list(look)})
                _, settled = settle(editor, 2000)
                editor.hover(60)
                rounds = [editor.gpu_passes(30) for _ in range(5)]
                names = ("shading", "edge surfaces", "subsurface scattering", "screen reflections")

                def mid(values):
                    return sorted(values)[len(values) // 2]
                parts = {n: mid([r.get(n, 0.0) for r in rounds]) for n in names}
                total = mid([sum(v for v in r.values() if isinstance(v, (int, float))) for r in rounds])
                frame = editor.last_frame()
                print(f"people_probe: {name}: settled {settled}; " + ", ".join(f"{n} {v:.3f}" for n, v in parts.items()) +
                      f"; total {total:.2f}; people pass {frame.get('people_pass')}, {frame.get('people_pixels')} pixels", flush=True)
                tool("capture_screenshot", {"max_width": 3840, "file_name": f"people_{name}"})
                if os.environ.get("PEOPLE_PARTS") and name in ("crowd", "face"):
                    def shading():
                        editor.hover(20)
                        return mid([editor.gpu_passes(30).get("shading", 0.0) for _ in range(3)])
                    before = shading()
                    for part in PARTS:
                        tool("set_render_settings", {part: False})
                        without = shading()
                        tool("set_render_settings", {part: True})
                        after = shading()
                        print(f"people_probe: {name}: without {part}: shading {without:.3f}, {without - (before + after) / 2:+.3f} "
                              f"(with it {before:.3f}, {after:.3f})", flush=True)
                        before = after
            for line in tool("get_log", {"min_level": "warning", "count": 500}).get("lines", [])[-20:]:
                print(f"people_probe: log {line}")
        print("people_probe: done", flush=True)
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
