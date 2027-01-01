"""A city of 272 flat-walled houses, near and far: what the wider lookup on far walls costs."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), ["--background"], "city", timeout=300, cwd=os.path.dirname(os.path.abspath(__file__))); t = ed.tool
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64, "hills": {"base": 10.0, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    def box(x, y, z, a, b, c): return {"shape": "cube", "position": [x, 10.0 + y, z], "scale": [a, b, c], "base_color": [.7, .68, .62], "roughness": .8, "body": "none"}
    import random
    random.seed(5); houses = []
    for i in range(-8, 9):
        for k in range(-8, 9):
            if i == 0: continue
            h = random.choice((9, 12, 18, 30)); x, z = 29.0 * i + random.uniform(-2, 2), 29.0 * k + random.uniform(-2, 2)
            houses += [box(x, h / 2, z, 20, h, 14), box(x, h + .4, z, 20.6, .8, 14.6), box(x, 1.5, z - 7.2, 3, 3, .6)]
    for a in range(0, len(houses), 200): t("create_entities", {"entities": houses[a:a + 200]})
    for name, p, a in (("avenue", (0, 1.8, -230), (3, 8, 0)), ("over", (-240, 60, -240), (0, 0, 0)), ("across", (-15, 20, -150), (-120, 5, 100))):
        t("set_camera", {"position": [p[0], 10 + p[1], p[2]], "look_at": [a[0], 10 + a[1], a[2]]}); time.sleep(8.0 if name == "avenue" else 5.0)
        t("capture_screenshot", {"max_width": 1920, "file_name": "ci_" + name})
        g = ed.gpu_passes(60)
        if name == "over": time.sleep(8.0); t("capture_screenshot", {"max_width": 1920, "file_name": "ci_over_later"}); print("city:", name, "gpu %.3f" % sum(g.values()), {k: round(v, 3) for k, v in g.items() if v > .05}, flush=True)
finally:
    ed.close()
