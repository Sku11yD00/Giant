#!/usr/bin/env python3
"""Grime stress scene: every surface kind under dirt and under snow, in odd sizes and at odd angles.
Not a gate: it fails nothing; its pictures are looked through for mistakes.

    python grime_stress.py giant_editor.exe [width height] [editor options...]

A booth per surface kind, 10 m apart: a tall wall, a leaning wall, a ramp, a thin post, a tiny cube, a
cube sunk half into the ground, one floating 5 cm over it, a ball, a slab on four posts with a cube under
it (a roof), and a wall 0.02 m thick. Each booth is pictured from the front, close at its foot and from
behind, bare (grime off), with dirt, and under a dusting and deep snow:
screenshots/stress_<surface>_<far|foot|back>_<bare|dirt|snow15|snow100>.png. North of them stands a plaster house
of kit-sized pieces with a flat roof over half of it and its other half open (a ruin), pictured from outside, inside
under the roof (no streaks, algae, soil or snow is to show there) and in the open half: stress_house_<view>_<state>.png, and
once more abandoned (stress_house_<view>_dirt_abandoned.png: dust on its floor, stained walls);
then the GPU's time for a view of
all of them under deep snow with grime on and off (stress_all_snow100.png).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import set_resolution  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GROUND = 10.0
SURFACES = ["standard", "flesh", "wood", "glass", "dirt", "foliage", "brick", "concrete", "metal", "stone", "plaster",
            "drywall"]
COLORS = {"standard": [0.5, 0.5, 0.5], "flesh": [0.7, 0.5, 0.42], "wood": [0.42, 0.3, 0.18], "glass": [0.8, 0.9, 0.9],
          "dirt": [0.3, 0.24, 0.17], "foliage": [0.2, 0.32, 0.09], "brick": [0.45, 0.22, 0.16],
          "concrete": [0.55, 0.55, 0.52], "metal": [0.6, 0.6, 0.62], "stone": [0.4, 0.39, 0.36],
          "plaster": [0.8, 0.77, 0.7], "drywall": [0.85, 0.85, 0.83]}
STEP = 10.0


def booth(k, surface):
    x = STEP * k
    color = COLORS[surface]

    def thing(name, shape, at, size, rotation=None, rough=0.85):
        made = {"name": f"{surface}_{name}", "shape": shape, "position": [round(x + at[0], 3), round(GROUND + at[1], 3), at[2]],
                "scale": list(size), "base_color": color, "roughness": 0.3 if surface in ("metal", "glass") else rough,
                "surface": surface}
        if surface == "metal":
            made["metallic"] = 1.0
        if rotation:
            made["rotation"] = rotation
        return made

    things = [
        thing("tall", "cube", (-2.5, 3.0, 0.0), (3.0, 6.0, 0.3)),
        thing("lean", "cube", (0.5, 1.2, 0.0), (2.0, 2.6, 0.2), {"pitch": 20}),
        thing("ramp", "cube", (2.8, 0.4, 0.5), (1.5, 0.15, 3.0), {"pitch": -25}),
        thing("post", "cube", (-3.0, 1.0, 2.5), (0.05, 2.0, 0.05)),
        thing("tiny", "cube", (-2.2, 0.05, 2.5), (0.1, 0.1, 0.1), {"yaw": 30}),
        thing("sunk", "cube", (-1.0, 0.0, 2.5), (1.0, 1.0, 1.0), {"yaw": 15}),
        thing("floats", "cube", (0.5, 0.55, 2.5), (1.0, 1.0, 1.0)),
        thing("ball", "sphere", (2.0, 0.35, 3.2), (1.0, 1.0, 1.0)),
        thing("thin", "cube", (3.6, 1.0, 2.5), (1.2, 2.0, 0.02), {"yaw": 40}),
        thing("roof", "cube", (-0.5, 2.2, 5.5), (4.0, 0.15, 2.5)),
        thing("under", "cube", (-0.5, 0.4, 5.5), (0.8, 0.8, 0.8), {"yaw": 20}),
    ]
    for n, (px, pz) in enumerate(((-2.4, 4.35), (1.4, 4.35), (-2.4, 6.65), (1.4, 6.65))):
        things.append(thing(f"leg{n}", "cube", (px, 1.1, pz), (0.15, 2.2, 0.15)))
    return things


HOUSE = (30.0, -30.0)
HOUSE_VIEWS = {
    "outside": ((38.0, GROUND + 2.0, -18.0), (30.0, GROUND + 1.6, -26.0)),
    "north": ((38.0, GROUND + 2.0, -44.0), (30.0, GROUND + 1.6, -34.0)),
    "roofed": ((29.0, GROUND + 1.6, -30.0), (22.5, GROUND + 0.8, -33.0)),
    "open_half": ((31.0, GROUND + 1.6, -30.0), (37.5, GROUND + 0.8, -33.0)),
}


def house():
    """16 x 8 m of 2 m wall pieces 3 m high on floor slabs; the west half roofed."""
    def piece(name, at, size):
        return {"name": f"house_{name}", "shape": "cube", "scale": list(size), "base_color": COLORS["plaster"],
                "position": [HOUSE[0] + at[0], GROUND + at[1], HOUSE[1] + at[2]], "roughness": 0.85, "surface": "plaster"}
    things = []
    for k in range(8):
        for z in (-4.0, 4.0):
            things.append(piece(f"long{k}_{int(z)}", (-7.0 + 2.0 * k, 1.5, z), (2.0, 3.0, 0.3)))
    for k in range(4):
        for x in (-8.0, 8.0):
            things.append(piece(f"end{k}_{int(x)}", (x, 1.5, -3.0 + 2.0 * k), (0.3, 3.0, 2.0)))
    for i in range(4):
        for k in range(4):
            things.append(piece(f"floor{i}_{k}", (-7.0 + 2.0 * i, 0.03, -3.0 + 2.0 * k), (2.0, 0.1, 2.0)))
            things.append(piece(f"roof{i}_{k}", (-7.0 + 2.0 * i, 3.1, -3.0 + 2.0 * k), (2.0, 0.2, 2.0)))
    return things


def house_pictures(editor, state):
    for name, (eye, look) in HOUSE_VIEWS.items():
        editor.tool("set_camera", {"position": list(eye), "look_at": list(look)})
        editor.hover(60)
        editor.tool("capture_screenshot", {"max_width": 3840, "file_name": f"stress_house_{name}_{state}"})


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
    editor = Editor(exe, rest, "grime_stress", timeout=1800)
    try:
        tool = editor.tool
        set_resolution(editor, *size)
        tool("new_scene")
        tool("create_terrain", {"from": [-64, -64], "to": [191, 63], "samples": 64, "height": GROUND})
        tool("set_terrain_material", {"base_color": [0.3, 0.27, 0.2], "roughness": 0.95})
        tool("set_time", {"on": False})
        for k, surface in enumerate(SURFACES):
            tool("create_entities", {"entities": booth(k, surface)})
        tool("create_entities", {"entities": house()})
        editor.hover(120)
        states = (("bare", None, False), ("dirt", None, True), ("snow15", 0.15, True), ("snow100", 1.0, True))
        for state, cover, grime in states:
            tool("set_render_settings", {"grime": grime})
            if cover is not None:
                tool("set_weather", {"preset": "clear", "temperature": -5, "snow_cover": cover})
                editor.hover(120)
            for k, surface in enumerate(SURFACES):
                x = STEP * k
                for name, eye, look in (("far", (x + 0.5, GROUND + 2.2, 13.0), (x + 0.3, GROUND + 1.6, 2.0)),
                                        ("foot", (x - 0.6, GROUND + 0.6, 5.0), (x - 1.0, GROUND + 0.2, 0.0)),
                                        ("back", (x + 1.0, GROUND + 1.8, -6.0), (x + 0.0, GROUND + 0.8, 1.0))):
                    tool("set_camera", {"position": list(eye), "look_at": list(look)})
                    editor.hover(30)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"stress_{surface}_{name}_{state}"})
            for left in ((0.0, 1.0) if state == "dirt" else (0.0,)):
                for thing in tool("list_entities")["entities"]:
                    if thing["name"].startswith("house_"):
                        tool("set_entity", {"id": thing["id"], "grime": {"abandoned": left}})
                house_pictures(editor, state + ("_abandoned" if left else ""))
        # (Its cost over all of them at once, in deep snow: the most any of it does.)
        tool("set_camera", {"position": [55.0, GROUND + 12.0, 40.0], "look_at": [55.0, GROUND, 2.0]})
        for on in (True, False, True, False):
            tool("set_render_settings", {"grime": on})
            editor.hover(40)
            passes = editor.gpu_passes(40)
            total = sum(v for v in passes.values() if isinstance(v, (int, float)))
            print(f"grime {'on ' if on else 'off'}: gpu {total:.2f} ms, shading {passes.get('shading', 0.0):.2f} ms")
        tool("set_render_settings", {"grime": True})
        editor.hover(40)
        tool("capture_screenshot", {"max_width": 3840, "file_name": "stress_all_snow100"})
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
