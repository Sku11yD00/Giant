#!/usr/bin/env python3
"""Grime probe: pictures and cost of grime (copies of one material differing in brightness, by
surface), on and off. Not a gate: it fails nothing, but says what it saw.

    python grime_probe.py giant_editor.exe [width height] [editor options...]

On flat ground, by a clear mid-morning sun: a row of twelve brick wall pieces, a stack of wooden
crates, a field of rocks (placed and scattered) and a meadow of grass clumps. Each view is pictured
with grime on and off (set_render_settings grime), then the GPU's passes are timed with it on and off
in turns (GRIME_ROUNDS rounds, default 3, 40 frames each).

Pictures go to screenshots/grime_<view>_<on|off>.png next to the editor; the window is sized to
width x height (default 3840 2160). Last, the same feet under snow (grime_<view>_snow<percent>.png).
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from n2_gate import set_resolution  # noqa: E402
from foliage_probe import grass_clump  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GROUND = 10.0
VIEWS = {
    # (eye, looked at): metres
    "walls": ((0.0, GROUND + 1.7, 14.0), (0.0, GROUND + 1.5, -2.0)),
    "walls_along": ((-26.0, GROUND + 1.8, 4.0), (10.0, GROUND + 1.5, 0.0)),
    "crates": ((22.0, GROUND + 2.2, 10.0), (30.0, GROUND + 1.0, 0.0)),
    "rocks": ((-30.0, GROUND + 3.0, 18.0), (-30.0, GROUND, 0.0)),
    "grass": ((0.0, GROUND + 1.6, 40.0), (0.0, GROUND + 0.3, 60.0)),
    "pavement": ((-120.0, GROUND + 1.8, -20.0), (0.0, GROUND + 0.5, -20.0)),
    "face_on": ((0.0, GROUND + 1.5, 3.0), (0.0, GROUND + 1.5, 0.0)),
    "seam": ((-20.0, GROUND + 0.7, 2.2), (-22.0, GROUND + 0.2, 0.0)),
    "seam_rocks": ((-31.0, GROUND + 1.0, 8.5), (-31.0, GROUND + 0.1, 3.0)),
    "all_high": ((0.0, GROUND + 40.0, 60.0), (0.0, GROUND, 0.0)),
}


def cube(name, at, size, color, surface, roughness=0.85, yaw=0.0):
    return {"name": name, "shape": "cube", "position": [round(v, 3) for v in at],
            "scale": [round(v, 3) for v in size], "rotation": {"yaw": yaw},
            "base_color": color, "roughness": roughness, "surface": surface}


def build(tool, folder):
    tool("new_scene")
    tool("create_terrain", {"from": [-128, -128], "to": [127, 127], "samples": 64, "height": GROUND})
    tool("set_terrain_material", {"base_color": [0.3, 0.27, 0.2], "roughness": 0.95})
    tool("set_time", {"on": False})
    things = []
    # A row of brick wall pieces, 4 m each, end to end.
    for k in range(12):
        things.append(cube(f"wall{k}", (-24.0 + 4.0 * k + 2.0, GROUND + 1.5, 0.0), (4.0, 3.0, 0.3),
                           [0.45, 0.22, 0.16], "brick"))
    # Concrete kerb blocks before them.
    for k in range(16):
        things.append(cube(f"kerb{k}", (-24.0 + 3.0 * k + 1.5, GROUND + 0.15, 3.0), (3.0, 0.3, 0.5),
                           [0.55, 0.55, 0.52], "concrete"))
    # A stack of crates: 5 x 4, two high, a few turned.
    for i in range(5):
        for j in range(4):
            for level in range(2):
                yaw = ((i * 7 + j * 3 + level * 5) % 9 - 4) * 2.5
                things.append(cube(f"crate{i}_{j}_{level}", (26.0 + 1.1 * i, GROUND + 0.5 + level, -1.0 + 1.1 * j),
                                   (1.0, 1.0, 1.0), [0.42, 0.3, 0.18], "wood", 0.8, yaw))
    # A long pavement of slabs, seen along it: large blotches running on across them, calm far off.
    for k in range(60):
        things.append(cube(f"slab{k}", (-118.0 + 4.0 * k, GROUND + 0.05, -20.0), (4.0, 0.1, 6.0),
                           [0.5, 0.5, 0.48], "concrete"))
    # Rocks: squashed spheres.
    for k in range(40):
        x = -38.0 + (k % 8) * 2.2 + ((k * 37) % 10) * 0.08
        z = -4.0 + (k // 8) * 2.4 + ((k * 53) % 10) * 0.1
        s = 0.6 + ((k * 29) % 10) * 0.12
        # (Every other one half buried: its sides stand steep at the ground, where the ground's creep shows;
        # the others overhang their own foot and hide it.)
        things.append({"name": f"rock{k}", "shape": "sphere", "position": [x, GROUND + s * (0.25 if k % 2 else 0.03), z],
                       "scale": [s * 1.2, s * 0.6, s], "base_color": [0.4, 0.39, 0.36], "roughness": 0.9,
                       "surface": "stone"})
    tool("create_entities", {"entities": things})
    # Scattered: grass clumps over the far field, rocks among them (their tones come from where they stand).
    clump = os.path.join(folder, "clump.glb").replace("\\", "/")
    grass_clump(clump, blades=9)
    tool("import_mesh", {"path": clump})
    tool("add_scatter_layer", {"name": "grime_grass", "dense": True, "reach": 120, "spacing": 0.35, "density": 0.9,
                               "jitter": 1.0, "seed": 5, "area": {"from": [-60, 30], "to": [60, 120]},
                               "items": [{"shape": "mesh", "mesh": clump, "scale": [0.6, 1.0],
                                          "base_color": [0.2, 0.32, 0.09], "roughness": 0.8, "sway": 2.0,
                                          "two_sided": True, "translucency": 0.4}]})
    tool("add_scatter_layer", {"name": "grime_rocks", "spacing": 3.0, "density": 0.5, "jitter": 1.0, "seed": 9,
                               "area": {"from": [-60, 30], "to": [60, 120]},
                               "items": [{"shape": "sphere", "scale": [0.4, 1.2], "base_color": [0.4, 0.39, 0.36],
                                          "roughness": 0.9, "surface": "stone"}]})


def gpu(editor, frames=40):
    passes = editor.gpu_passes(frames)
    total = sum(v for v in passes.values() if isinstance(v, (int, float)))
    return total, passes.get("shading", 0.0)


def snow_pictures(editor):
    """Under snow: the foot of the walls, kerbs, rocks and crates at a dusting, half and deep snow
    (grime_<view>_snow<percent>.png), and deep snow with grime off."""
    tool = editor.tool
    for cover in (0.15, 0.5, 1.0):
        tool("set_weather", {"preset": "clear", "temperature": -5, "snow_cover": cover})
        editor.hover(120)
        for name in ("walls", "seam", "seam_rocks", "crates"):
            eye, look = VIEWS[name]
            tool("set_camera", {"position": list(eye), "look_at": list(look)})
            editor.hover(40)
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"grime_{name}_snow{round(cover * 100)}"})
    tool("set_render_settings", {"grime": False})
    for name in ("walls", "seam"):
        eye, look = VIEWS[name]
        tool("set_camera", {"position": list(eye), "look_at": list(look)})
        editor.hover(40)
        tool("capture_screenshot", {"max_width": 3840, "file_name": f"grime_{name}_snow100_off"})
    tool("set_render_settings", {"grime": True})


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
    rounds = max(1, int(os.environ.get("GRIME_ROUNDS", "3")))
    editor = Editor(exe, rest, "grime_probe", timeout=1800)
    try:
        tool = editor.tool
        width, height = set_resolution(editor, *size)
        print(f"grime_probe: {width}x{height} pixels, {tool('get_engine_info')['adapter']}")
        with tempfile.TemporaryDirectory() as folder:
            try:
                build(tool, folder)
            except RuntimeError as e:
                print(f"grime_probe: the scene would not build: {e}")
                return 1
            # (A fixed exposure: auto exposure still settling after the build would read as grime.)
            tool("set_render_settings", {"auto_exposure": False})
            editor.hover(400)
            for name, (eye, look) in VIEWS.items():
                tool("set_camera", {"position": list(eye), "look_at": list(look)})
                for on in (True, False):
                    tool("set_render_settings", {"grime": on})
                    editor.hover(60)
                    tool("capture_screenshot", {"max_width": 3840,
                                                "file_name": f"grime_{name}_{'on' if on else 'off'}"})
                tool("set_render_settings", {"grime": True})
            # Shimmer: the pavement a centimetre on, grime on, to compare with its first picture.
            eye, look = VIEWS["pavement"]
            tool("set_camera", {"position": [eye[0] + 0.01, eye[1], eye[2]], "look_at": [look[0] + 0.01, look[1], look[2]]})
            editor.hover(60)
            tool("capture_screenshot", {"max_width": 3840, "file_name": "grime_pavement_on_1cm"})
            # The cost: GPU passes with grime on and off in turns, the screen full of brick (the most it costs).
            eye, look = VIEWS["face_on"]
            tool("set_camera", {"position": list(eye), "look_at": list(look)})
            editor.hover(120)
            totals = {True: [], False: []}
            shading = {True: [], False: []}
            for _ in range(rounds):
                for on in (True, False):
                    tool("set_render_settings", {"grime": on})
                    editor.hover(20)
                    t, s = gpu(editor)
                    totals[on].append(t)
                    shading[on].append(s)
            tool("set_render_settings", {"grime": True})

            def mid(v):
                return sorted(v)[len(v) // 2]
            # What each part of it costs: the walls with one part at 0, in turns with all of it.
            walls = [e["id"] for e in tool("list_entities")["entities"] if e["name"].startswith("wall")]
            parts = {"all": {}, "no ground dirt": {"ground": 0}, "no blotches": {"noise": 0}, "no ground creep": {"seam": 0},
                     "no streaks": {"streaks": 0}, "no algae": {"algae": 0},
                     "none": {"ground": 0, "noise": 0, "seam": 0, "copy_tone": 0, "streaks": 0, "algae": 0}}
            cost = {name: [] for name in parts}
            for _ in range(rounds):
                for name, given in parts.items():
                    grime = {k: given.get(k) for k in ("ground", "noise", "seam", "copy_tone", "streaks", "algae")}
                    for wall in walls:
                        tool("set_entity", {"id": wall, "grime": grime})
                    editor.hover(30)
                    cost[name].append(gpu(editor)[0])
            print("grime_probe: GPU total by part, ms: " + ", ".join(f"{k} {mid(v):.3f}" for k, v in cost.items()))
            print(f"grime_probe: GPU total on {mid(totals[True]):.3f} ms, off {mid(totals[False]):.3f} ms "
                  f"(difference {mid(totals[True]) - mid(totals[False]):+.3f}); shading on "
                  f"{mid(shading[True]):.3f}, off {mid(shading[False]):.3f} "
                  f"({mid(shading[True]) - mid(shading[False]):+.3f}); rounds {totals}")
            for wall in walls:  # (automatic again: the snow's pictures are of the walls as they come)
                tool("set_entity", {"id": wall, "grime": {"ground": None, "noise": None, "seam": None, "copy_tone": None, "streaks": None, "algae": None}})
            lf = editor.last_frame()
            print(f"grime_probe: instances {lf.get('instances')}, triangles {lf.get('triangles')}")
            snow_pictures(editor)
        print("grime_probe: pictures in screenshots/grime_*.png")
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
