"""Dark blotches on the ground at a dense maple wood's edge, from 60 to 170 m: lit, and by the bounce light alone."""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution
ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "blotch", timeout=200); t = ed.tool; tag = sys.argv[3]
try:
    set_resolution(ed, 3840, 2160); t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32, "hills": {"base": 10, "amplitude": 6.0, "size": 160, "octaves": 2, "seed": 5}})
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9}); t("set_render_settings", ALL_ON)
    t("scatter_asset", {"path": sys.argv[2].replace("\\", "/"), "wait": True})
    layer = t("get_scatter")["layers"][-1]["name"]; t("set_scatter_layer", {"name": layer, "spacing": 5.0, "density": 1.0})
    edge = t("get_terrain", {"points": [[0.0, -250.0]]})["heights"][0]
    FAST = {"gi_ms_per_frame": 0, "gi_bricks_per_frame": 2048}; t("set_render_settings", FAST)
    def view(away): t("set_camera", {"position": [0.0, edge + 20.0, -250.0 - away], "look_at": [0.0, edge + 8.0, -250.0]})
    view(130)
    until = time.time() + 15.0
    while t("get_textures").get("pending") and time.time() < until: time.sleep(0.5)
    time.sleep(6.0)
    for away in (60, 130, 170):
        view(away); time.sleep(5.0); t("capture_screenshot", {"max_width": 2560, "file_name": "bl_%s_%d" % (tag, away)})
        for debug in ("bounce_light", "voxels"):
            try:
                t("set_render_settings", {"debug_view": debug}); time.sleep(0.5); t("capture_screenshot", {"max_width": 2560, "file_name": "bl_%s_%d_%s" % (tag, away, debug)})
            except Exception as e: print("no", debug, e, flush=True)
        t("set_render_settings", {"debug_view": "lit"})
    print("DONE", flush=True)
finally: ed.close()
