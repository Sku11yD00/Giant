"""Lamps' shadow edges at night: wires and rails by a lamp, a slanted plate, a post's long shadow, wall feet, a lamp shut in a room, 4K."""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import set_resolution
G = 10.0
e = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "lamps", timeout=200); T = e.tool
def box(n, at, size, rot=None, shape="cube", **more):
    d = {"name": n, "shape": shape, "position": [at[0], G + at[1], at[2]], "scale": list(size), "base_color": [.7, .68, .62], "roughness": .9, "body": "none"}
    if rot: d["rotation"] = rot
    d.update(more); return d
def lamp(n, at, reach=9.0, power=3.0):
    return box(n, at, (.04, .04, .04), None, "sphere", lamp={"on": True, "intensity": power, "range": reach, "color": [1.0, .9, .75]})
def shot(n, eye, at):
    T("set_camera", {"position": [eye[0], G + eye[1], eye[2]], "look_at": [at[0], G + at[1], at[2]]}); time.sleep(1.5)
    T("capture_screenshot", {"max_width": 3840, "file_name": "lamps_" + n})
    print("AB", json.dumps({"view": n, "passes": {a: round(b, 3) for a, b in e.gpu_passes(20).items()}}), flush=True)
try:
    set_resolution(e, 3840, 2160); T("new_scene")
    T("create_terrain", {"from": [-64, -64], "to": [64, 64], "samples": 32, "height": G})
    T("set_terrain_material", {"base_color": [.4, .38, .33], "roughness": .95}); T("set_render_settings", {"grime": False, "hdr_output": False, "auto_exposure": True})
    T("set_time", {"on": True, "hours": 0.0, "day": 172, "latitude": 45, "speed": 0}); T("set_weather", {"preset": "clear", "wind_speed": 0})
    things = [box("wall", (0, 1.5, 0), (8, 3, .2)), lamp("lamp_a", (0, 1.6, 1.6))]
    for i, r in enumerate((.004, .01, .02, .03, .06)): things.append(box("wire%d" % i, (-1.2 + .35 * i, 1.5, .7), (r, 2.6, r), {"roll": 6}))
    things += [box("plate", (1.2, 1.7, .5), (.8, .8, .03), {"roll": 20}), box("post", (2.2, .6, 2.4), (.06, 1.2, .06), {"yaw": 20})]
    for i in range(8): things.append(box("rail%d" % i, (-2.6 + .12 * i, .5, 2.2), (.015, 1.0, .015)))
    things.append(box("railtop", (-2.2, 1.0, 2.2), (1.0, .03, .03)))
    # A shut room, its lamp on, walls .2 and .06 thick: nothing outside may be lit by it.
    X = 20.0
    things += [box("r_floor", (X, .05, 0), (4, .1, 4)), box("r_roof", (X, 2.55, 0), (4, .1, 4)), box("r_n", (X, 1.3, -2), (4.06, 2.5, .06)), box("r_s", (X, 1.3, 2), (4.2, 2.5, .2)),
               box("r_w", (X - 2, 1.3, 0), (.2, 2.5, 4.2)), box("r_e", (X + 2, 1.3, 0), (.06, 2.5, 4.06)), lamp("lamp_r", (X + .7, 1.0, .5), 9.0, 6.0)]
    T("create_entities", {"entities": things}); time.sleep(3)
    shot("wires", (-.3, 1.6, 2.9), (-.4, 1.5, 0)); shot("plate", (1.0, 1.6, 2.2), (1.5, 1.6, 0)); shot("foot", (.6, .7, 1.5), (.6, 0, .1)); shot("rails", (-2.4, 1.7, 1.0), (-3.2, 0, 3.2)); shot("post", (1.6, 1.6, 1.6), (4.0, 0, 3.4))
    T("set_render_settings", {"auto_exposure": False}); T("set_lighting", {"exposure": 6.0}); shot("room_se", (X + 5, 1.7, 5), (X, .6, 0)); shot("room_ne", (X + 5, 1.7, -5), (X, .6, 0))
finally: e.close()
print("DONE", flush=True)
