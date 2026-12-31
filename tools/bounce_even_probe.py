#!/usr/bin/env python3
"""How even the bounce light is on a house's plain walls and ceilings: the grey-box building (0.2 m walls, small
windows), two rooms, set three heights on the voxel grid, one after another; then pictures to look at, a dim room
lit by one window and a town's street at night (where the patches were seen first). At 4K.

  python tools/bounce_even_probe.py <giant_editor.exe> [--muted --background]    writes even_*, dim_* and
                                                                                 night_*.png, prints the
                                                                                 light's passes' cost
  python tools/bounce_even_probe.py --score <pictures> <pictures of a reference> compares two runs' pictures

The reference: the same build with `k_cones` of voxel_gi.slang at 45 instead of 5, and in
voxel_light.slang `k_average_alone` at 0 and `k_average_times` at 1 (cs_clear and cs_light compiled into a folder named by GIANT_SHADER_DIR; about 14 ms a
frame on an RTX 5090). A score per surface, from the pictures as shown (exposure and tone curve in them: for
ranking): `uneven`, the spread against the reference's in stops (0: the same but for a factor), and `level`, its
mean over the reference's. What to hold a change to: less uneven than before on every surface, none further
below the reference. It shows settled light only: look at a sudden change too (noon to midnight). (Judged by eye, pictures passed that these numbers did not, 2026-12-30.)"""
import os
import sys
import time

HEIGHTS = [0.0, 0.07, 0.17]  # metres up (moved along the ground, its rooms are laid out anew)
VIEWS = {"inside": ([-3.0, 1.7, -14.5], [4.0, 2.0, -18.0]), "upstairs": ([-3.0, 4.7, -14.5], [4.0, 4.0, -18.0])}
SHOWN = (830, 110, 3050, 1590)  # the view in a 4K picture of the editor
SURFACES = {  # in SHOWN, clear of windows and sunlight
    "inside": {"ceiling": [[(0, 20), (2200, 20), (2200, 660), (720, 770), (0, 640)]],
               "left wall": [[(20, 700), (690, 815), (690, 1380), (20, 1470)]],
               "far wall": [[(1300, 830), (1880, 830), (1880, 1400), (1300, 1400)],
                            [(740, 830), (890, 830), (890, 1380), (740, 1380)]]},
    "upstairs": {"sloped ceiling": [[(0, 20), (1150, 20), (700, 500), (0, 400)]],
                 "left wall": [[(20, 460), (690, 570), (690, 1130), (20, 1300)]],
                 "gable": [[(1300, 100), (1880, 100), (1880, 1150), (1300, 1150)],
                           [(740, 650), (890, 650), (890, 1100), (740, 1100)]]}}


def shoot(exe, args):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from gate_common import Editor
    from n2_gate import ALL_ON, set_resolution
    ed = Editor(os.path.abspath(exe), args, "even", timeout=900)
    t = ed.tool
    try:
        for k, up in enumerate(HEIGHTS):
            size = set_resolution(ed, 3840, 2160)
            if tuple(size[:2]) != (3840, 2160):
                print(f"even: the window is {size}, not 3840 x 2160: --score takes no other size", flush=True)
            t("new_scene")
            t("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
            t("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
            t("set_render_settings", ALL_ON)
            t("add_grey_box_building", {"position": [0.0, 6.0 + up, -16.0]})
            for name, (eye, at) in VIEWS.items():
                t("set_camera", {"position": [eye[0], eye[1] + up, eye[2]], "look_at": [at[0], at[1] + up, at[2]]})
                time.sleep(12.0 if name == "inside" else 4.0)  # (the light settles; the reference takes longest)
                t("capture_screenshot", {"max_width": 3840, "file_name": f"even_{name}_{k}"})
        print("even: passes", {a: round(b, 3) for a, b in ed.gpu_passes(60).items() if "gi" in a or "light" in a}, flush=True)
        print("even: gi", ed.last_frame().get("gi"), flush=True)
        look(ed)
    finally:
        ed.close()
    print("DONE", flush=True)


def look(ed):
    """The dim room at 15:00 and the town's street at 23:00: plain walls and house fronts, for the eye."""
    import sandbox
    t = ed.tool
    set_time = lambda hours, weather: (t("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0}),
                                       t("set_weather", {"preset": weather, "wind_speed": 0}))
    ground = sandbox.build_town(t, 0)
    x0, z0 = -40.0, -50.0
    walls = {"floor": (0, .05, 0, 5, .1, 6), "roof": (0, 2.95, 0, 5.4, .2, 6.4), "west": (-2.6, 1.5, 0, .2, 3, 6.2),
             "north": (0, 1.5, 3.1, 5.4, 3, .2), "south": (0, 1.5, -3.1, 5.4, 3, .2), "sill": (2.6, .5, 0, .2, 1, 6.2),
             "lintel": (2.6, 2.6, 0, .2, .8, 6.2), "east a": (2.6, 1.5, -2, .2, 3, 2.2), "east b": (2.6, 1.5, 2, .2, 3, 2.2)}
    t("create_entities", {"entities": [
        {"name": name, "shape": "cube", "position": [x0 + x, ground + y, z0 + z], "scale": [w, h, d],
         "base_color": [0.7, 0.68, 0.62], "roughness": 0.9, "body": "none"} for name, (x, y, z, w, h, d) in walls.items()]})
    t("set_render_settings", {"hdr_output": False, "auto_exposure": True})
    shots = [("dim_room", 15.0, "fair", [x0 + 1.6, ground + 1.7, z0 - 2.6], [x0 - .8, ground + 1.0, z0 + 2]),
             ("dim_room_back", 15.0, "fair", [x0 - 1.6, ground + 1.6, z0 + 2.6], [x0 - .5, ground + 2.0, z0 - 3]),
             ("night_street", 23.0, "clear", [2.5, ground + 1.7, -20], [0, ground + 1.6, 30]),
             ("night_right", 23.0, "clear", [2.5, ground + 1.7, -8], [9, ground + 2.0, 4]),
             ("night_left", 23.0, "clear", [2.5, ground + 1.7, -8], [-9, ground + 2.0, 4])]
    for name, hours, weather, eye, at in shots:
        set_time(hours, weather)
        t("set_camera", {"position": eye, "look_at": at, "vertical_fov_degrees": 60})
        t("get_textures", {"wait": True})
        time.sleep(12.0)
        t("capture_screenshot", {"max_width": 3840, "file_name": name})


def score(pictures, reference):
    import numpy as np
    from PIL import Image, ImageDraw
    small = ((SHOWN[2] - SHOWN[0]) // 4, (SHOWN[3] - SHOWN[1]) // 4)

    def light(folder, name, k):
        picture = Image.open(os.path.join(folder, f"even_{name}_{k}.png")).convert("RGB")
        if picture.size != (3840, 2160):
            sys.exit(f"even_{name}_{k}.png in {folder} is {picture.size}, not 3840 x 2160")
        c = np.asarray(picture.crop(SHOWN).resize(small, Image.BOX), float) / 255.0
        return np.where(c < 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4) @ [0.2126, 0.7152, 0.0722]

    for name, surfaces in SURFACES.items():
        pairs = [(light(pictures, name, k), light(reference, name, k)) for k in range(len(HEIGHTS))]
        for surface, outlines in surfaces.items():
            mask = Image.new("L", small)
            for outline in outlines:
                ImageDraw.Draw(mask).polygon([(x / 4, y / 4) for x, y in outline], fill=1)
            on = np.asarray(mask) > 0
            uneven = [np.log2((a[on] + 1e-3) / (b[on] + 1e-3)).std() for a, b in pairs]
            level = [a[on].mean() / b[on].mean() for a, b in pairs]
            print(f"{name:9} {surface:15} uneven {np.mean(uneven):.2f}  level {np.mean(level):.2f}")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--score":
        score(sys.argv[2], sys.argv[3])
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("--"):
        shoot(sys.argv[1], sys.argv[2:])
    else:
        sys.exit(__doc__)
