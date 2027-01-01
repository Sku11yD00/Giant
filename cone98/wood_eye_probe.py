"""Inside a dense maple wood at eye level: lit, by its bounce light alone, and what the light and shading passes cost."""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "woodeye", timeout=200); t = ed.tool; tag = sys.argv[3]
def height(x, z): return t("get_terrain", {"points": [[x, z]]})["heights"][0]
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32, "hills": {"base": 10, "amplitude": 6.0, "size": 160, "octaves": 2, "seed": 5}})
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9}); t("set_render_settings", ALL_ON)
    t("scatter_asset", {"path": sys.argv[2].replace("\\", "/"), "wait": True})
    R = height(255.0, 0.0) # a room just past the wood's edge, its window to the wood
    def box(n, at, size): return {"name": n, "shape": "cube", "position": [262.0 + at[0], R + at[1], at[2]], "scale": size, "base_color": [.7, .68, .62], "roughness": .9, "body": "none"}
    t("create_entities", {"entities": [box("yard", [68.0, -.5, 0.0], [60.0, 1.0, 60.0]), box("fl", [0, -.1, 0], [6.4, .2, 6.4]), box("ce", [0, 3.1, 0], [6.4, .2, 6.4]), box("e", [3.1, 1.5, 0], [.2, 3, 6.4]), box("n", [0, 1.5, 3.1], [6.4, 3, .2]), box("s", [0, 1.5, -3.1], [6.4, 3, .2]),
        dict(box("hall", [0, 0, 0], [110.0, 1.0, 110.0]), position=[-120.0, height(-120.0, 60.0) + 26.0, 60.0]),
        box("w1", [-3.1, .5, 0], [.2, 1, 6.4]), box("w2", [-3.1, 2.7, 0], [.2, .6, 6.4]), box("w3", [-3.1, 1.5, 2.1], [.2, 3, 2.2]), box("w4", [-3.1, 1.5, -2.1], [.2, 3, 2.2])]})
    layer = t("get_scatter")["layers"][-1]["name"]
    print("LAYER", tag, json.dumps(t("get_scatter")["layers"][-1])[:600], flush=True)
    for dense, spacing in (("dense", 5.0), ("open", 10.0)):
        t("set_scatter_layer", {"name": layer, "spacing": spacing, "density": 1.0})
        g = height(20.0, -60.0)
        views = {"eye": ([20.0, g + 1.8, -60.0], [0.0, g + 4.0, -20.0]), "floor": ([20.0, g + 1.8, -60.0], [14.0, g - 0.5, -52.0]), "up": ([20.0, g + 1.8, -60.0], [12.0, g + 14.0, -50.0])}
        if dense == "dense": views["edge"] = ([0.0, height(0.0, -250.0) + 12.0, -310.0], [0.0, height(0.0, -250.0) + 6.0, -250.0])
        if dense == "dense": h = height(-120.0, 60.0); views["hall"] = ([-120.0, h + 1.8, 60.0], [-140.0, h + 3.0, 100.0]) # under a roof as wide as the wood is high
        if dense == "open": views["out"] = ([330.0, R + 1.8, 0.0], [335.0, R, 4.0]); views["room"] = ([264.6, R + 1.7, 2.4], [259.0, R + 1.2, -2.0])
        t("set_camera", {"position": views["eye"][0], "look_at": views["eye"][1]})
        until = time.time() + 15.0
        while t("get_textures").get("pending") and time.time() < until: time.sleep(0.5)
        FAST = {"gi_ms_per_frame": 0, "gi_bricks_per_frame": 2048}; t("set_render_settings", FAST); time.sleep(6.0)
        for name, (eye, at) in views.items():
            t("set_camera", {"position": eye, "look_at": at}); t("set_render_settings", FAST); time.sleep(5.0 if name in ("edge", "room", "hall") else 2.5); t("set_render_settings", {"gi_ms_per_frame": 1.5, "gi_bricks_per_frame": 256}); time.sleep(0.7)
            p = ed.gpu_passes(20); last = ed.last_frame()
            print("EYE", tag, json.dumps({"wood": dense, "view": name, "exposure": {k: v for k, v in last["exposure"].items() if k != "bins"}, "gi": last.get("gi"), "passes": {a: round(b, 3) for a, b in p.items()}}), flush=True)
            t("capture_screenshot", {"max_width": 1920, "file_name": "we_%s_%s_%s" % (tag, dense, name)})
            if name in ("eye", "floor", "room", "out"):
                t("set_render_settings", {"debug_view": "bounce_light", "auto_exposure": False}); time.sleep(0.5)
                t("capture_screenshot", {"max_width": 1920, "file_name": "we_%s_%s_%s_bounce" % (tag, dense, name)})
                print("BOUNCE", tag, dense, name, ed.last_frame()["exposure"]["multiplier"], flush=True)
                t("set_render_settings", {"debug_view": "lit", "auto_exposure": True}); time.sleep(1.5)
        if dense == "dense" and tag in "JN": # the walk in from the edge, at the editor's own light budget: any step or pop?
            t("set_camera", {"position": [20.0, height(20.0, -254.0) + 1.8, -266.0], "look_at": [20.0, height(20.0, -254.0) + 1.5, -226.0]}); time.sleep(2.5)
            for i in range(26):
                z = -266.0 + 2.5 * i; h = height(20.0, max(z, -254.0)) + 1.8
                t("set_camera", {"position": [20.0, h, z], "look_at": [20.0, h - 0.3, z + 40.0]}); time.sleep(0.25)
                t("capture_screenshot", {"max_width": 480, "file_name": "we_%s_walk_%02d" % (tag, i)})
                print("WALK", tag, i, z, json.dumps({k: v for k, v in ed.last_frame()["exposure"].items() if k != "bins"}), flush=True)
    print("DONE", flush=True)
finally: ed.close()
