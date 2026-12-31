#!/usr/bin/env python3
"""What the bounce light pass costs in a wood of maples at 4K, three views.
python wood_cost_probe.py <giant_editor.exe> <tree.assembly>"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import ALL_ON, set_resolution

ed = Editor(os.path.abspath(sys.argv[1]), ["--muted", "--background"], "woodcost", timeout=900)
t = ed.tool
try:
    set_resolution(ed, 3840, 2160)
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 32,
                         "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
    t("set_render_settings", ALL_ON)
    y = t("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
    print("woodcost: strewn", json.dumps(t("scatter_asset", {"path": sys.argv[2].replace("\\", "/"), "wait": True}))[:200], flush=True)
    until = time.time() + 40.0
    while t("get_textures").get("pending") and time.time() < until:
        time.sleep(1.0)
    time.sleep(8.0)
    for name, eye, at in (("ground", [0.0, y + 1.7, 0.0], [8.0, y + 0.4, 8.0]), ("level", [0.0, y + 1.7, 0.0], [20.0, y + 1.7, 20.0]),
                          ("trunk", [0.0, y + 1.0, 0.0], [3.0, y + 0.2, 3.0]), ("above", [0.0, y + 60.0, 0.0], [20.0, y, 20.0])):
        t("set_camera", {"position": eye, "look_at": at})
        time.sleep(4.0)
        for k in range(2):
            p = ed.gpu_passes(40)
            print("woodcost:", name, {a: round(b, 3) for a, b in p.items() if "gi" in a or "bounce" in a or "resolve" in a or a == "frame"}, {a: b for a, b in (ed.last_frame().get('gi') or {}).items() if a in ('lit', 'allowed', 'ms_per_brick', 'fixed_ms', 'waiting')}, flush=True)
        print("woodcost: voxels", ed.last_frame().get('voxels'), flush=True)
        t("capture_screenshot", {"max_width": 3840, "file_name": "woodcost_" + name})
    print("DONE", flush=True)
finally:
    ed.close()
