"""Shadow edges: the grime stress scene's booths and crates, a wire, a ball, hills under a low sun, close and far, 4K."""
import json, math, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import set_resolution
GROUND = 10.0; STEP = 10.0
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



e = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "teeth", timeout=200); T = e.tool
def shot(n, eye, at, timed=False):
    T("set_camera", {"position": list(eye), "look_at": list(at)}); time.sleep(1.2)
    T("capture_screenshot", {"max_width": 3840, "file_name": "teeth_" + n})
    if timed: print("AB", json.dumps({"view": n, "passes": {a: round(b, 3) for a, b in e.gpu_passes(25).items()}}), flush=True)
try:
    set_resolution(e, 3840, 2160); T("new_scene")
    T("create_terrain", {"from": [-64, -64], "to": [191, 63], "samples": 64, "height": GROUND})
    T("set_terrain_material", {"base_color": [0.3, 0.27, 0.2], "roughness": 0.95}); T("set_time", {"on": False}); T("set_render_settings", {"grime": False})
    for k in (0, 7): T("create_entities", {"entities": booth(k, SURFACES[k])})
    more = []
    for i in range(5):
        for j in range(4):
            for level in range(2):
                yaw = ((i * 7 + j * 3 + level * 5) % 9 - 4) * 2.5
                more.append({"name": f"crate{i}_{j}_{level}", "shape": "cube", "position": [26.0 + 1.1 * i, GROUND + 0.5 + level, -1.0 + 1.1 * j], "scale": [1, 1, 1], "base_color": [0.42, 0.3, 0.18], "roughness": 0.8, "rotation": {"yaw": yaw}})
    for n, r in enumerate((0.004, 0.01, 0.03)):
        more.append({"name": f"wire{n}", "shape": "cube", "position": [40 + n * 0.5, GROUND + 0.7, 0.5], "scale": [r, 1.4, r], "base_color": [.3, .3, .3]})
    for n in range(9): # a railing, and blades of grass
        more.append({"name": f"rail{n}", "shape": "cube", "position": [46 + n * 0.11, GROUND + 0.5, 0.6], "scale": [0.015, 1.0, 0.015], "base_color": [.2, .2, .2]})
    more.append({"name": "rail_top", "shape": "cube", "position": [46.44, GROUND + 1.0, 0.6], "scale": [1.0, 0.03, 0.03], "base_color": [.2, .2, .2]})
    for n in range(60):
        more.append({"name": f"blade{n}", "shape": "cube", "position": [47.6 + (n * 37 % 60) / 60.0, GROUND + 0.12, 0.2 + (n * 23 % 60) / 60.0], "scale": [0.006, 0.26, 0.002], "base_color": [.2, .35, .1], "rotation": {"yaw": n * 47 % 180, "pitch": (n * 13 % 40) - 20}})
    more += [{"name": "wire_wall", "shape": "cube", "position": [40.5, GROUND + 1, -0.6], "scale": [3, 2, 0.2], "base_color": [.7, .7, .7]},
             {"name": "ball", "shape": "sphere", "position": [43.5, GROUND + 0.6, 0], "scale": [1.4, 1.4, 1.4], "base_color": [.6, .6, .6]},
             {"name": "leaf", "shape": "cube", "position": [43.5, GROUND + 0.25, 1.6], "scale": [0.9, 0.02, 0.4], "base_color": [.6, .3, .3], "rotation": {"yaw": 25}}]
    try: T("create_entities", {"entities": more})
    except Exception as x: print("MORE", x, flush=True); raise
    time.sleep(3)
    shot("foot", (-0.6, GROUND + 0.6, 5.0), (-1.0, GROUND + 0.2, 0.0), True)
    shot("far", (70.5, GROUND + 2.2, 13.0), (70.3, GROUND + 1.6, 2.0))
    shot("near", (-0.8, GROUND + 0.5, 3.9), (-1.0, GROUND + 0.25, 2.9))
    shot("crates", (22.0, GROUND + 2.2, 10.0), (30.0, GROUND + 1.0, 0.0), True)
    shot("crates_near", (26.5, GROUND + 1.2, 4.6), (27.0, GROUND + 0.9, 2.5))
    shot("wires", (40.6, GROUND + 1.1, 3.2), (40.6, GROUND + 0.6, 0.0))
    shot("rails", (46.4, GROUND + 1.2, 3.0), (46.4, GROUND + 0.3, 0.2)); shot("grass", (48.1, GROUND + 0.8, 2.2), (48.1, GROUND + 0.1, 0.6))
    shot("ball", (43.0, GROUND + 1.2, 3.8), (43.5, GROUND + 0.4, 0.4))
    for h in (12.0, 25.0, 50.0): shot(f"above{int(h)}", (46.0, GROUND + h, h * 0.4), (38.0, GROUND, 0.0), True)
    for el, az in ((8.0, 135.0), (25.0, 100.0)):
        T("set_lighting", {"sun_elevation_degrees": el, "sun_azimuth_degrees": az}); time.sleep(2)
        shot(f"low{int(el)}_foot", (-0.6, GROUND + 0.6, 5.0), (-1.0, GROUND + 0.2, 0.0)); shot(f"low{int(el)}_ball", (43.0, GROUND + 1.2, 3.8), (43.5, GROUND + 0.4, 0.4))
        shot(f"low{int(el)}_crates", (22.0, GROUND + 2.2, 10.0), (30.0, GROUND + 1.0, 0.0))
    print("DONE", flush=True)
finally: e.close()
