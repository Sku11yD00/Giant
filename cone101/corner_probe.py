"""The corner cure's pixel lookup, timed: a street of flat walls and crates near the eye, and a room's corner."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), ["--background"], "corner", timeout=300, cwd=os.path.dirname(os.path.abspath(__file__))); t = ed.tool
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64, "hills": {"base": 10.0, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    def box(x, y, z, a, b, c): return {"shape": "cube", "position": [x, 10.0 + y, z], "scale": [a, b, c], "base_color": [.7, .68, .62], "roughness": .8, "body": "none"}
    R = -2.0357  # (10 + R = 7.9643, the height the blue corner showed at; over no ground)
    room = [(0, -.1, 0, 6.4, .2, 6.4), (0, 3.1, 0, 6.4, .2, 6.4), (3.1, 1.5, 0, .2, 3, 6.4), (0, 1.5, 3.1, 6.4, 3, .2), (0, 1.5, -3.1, 6.4, 3, .2), (-3.1, .5, 0, .2, 1, 6.4),
            (-3.1, 2.7, 0, .2, .6, 6.4), (-3.1, 1.5, 2.1, .2, 3, 2.2), (-3.1, 1.5, -2.1, .2, 3, 2.2)]
    t("create_entities", {"entities": [box(262 + x, R + y, z, a, b, c) for x, y, z, a, b, c in room] + [box(6.0 * i, 3, s * 7.0, 5.9, 6, .3) for i in range(-6, 7) for s in (-1, 1)]
                          + [box(2.5 * i, .5, (i % 3 - 1) * 3.0, 1, 1, 1) for i in range(-8, 9)]})
    for name, p, a in (("street", (-20, 1.7, -2), (0, 1.0, 1)), ("wall", (0, 1.7, 2), (3, 1.0, 7)), ("corner", (261, R + 1.6, -1), (265, R, 3)), ("window_wall", (264.5, R + 1.5, 2), (259, R + 2.6, -2))):
        t("set_camera", {"position": [p[0], 10 + p[1], p[2]], "look_at": [a[0], 10 + a[1], a[2]]}); time.sleep(7.0 if name in ("street", "corner") else 2.0)
        t("capture_screenshot", {"max_width": 1920, "file_name": "co_" + name})
        g = ed.gpu_passes(60); print("corner:", name, "gpu %.3f" % sum(g.values()), {k: round(v, 3) for k, v in g.items() if v > .05}, flush=True)
finally:
    ed.close()
