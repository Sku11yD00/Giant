"""The wood of maples at 4K: the median of the bounce passes at four views, each looked at three times over."""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "abwood", timeout=200); t = ed.tool
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32, "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9}); t("set_render_settings", ALL_ON)
    y = t("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
    t("scatter_asset", {"path": sys.argv[2].replace("\\", "/"), "wait": True})
    until = time.time() + 20.0
    while t("get_textures").get("pending") and time.time() < until: time.sleep(0.5)
    time.sleep(5.0)
    for turn in range(3):
        for name, eye, at in (("ground", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0]), ("level", [0.0, y + 1.7, 0.0], [20.0, y + 1.7, 20.0]),
                              ("trunk", [0.0, y + 1.0, 0.0], [3.0, y + 0.2, 3.0]), ("above", [0.0, y + 60.0, 0.0], [20.0, y, 20.0])):
            t("set_camera", {"position": eye, "look_at": at}); time.sleep(1.0)
            p = ed.gpu_passes(25)
            print("AB", json.dumps({"view": name, "turn": turn, "passes": {a: round(b, 3) for a, b in p.items()}, "lit": (ed.last_frame().get("gi") or {}).get("lit")}), flush=True)
    print("DONE", flush=True)
finally: ed.close()
