"""Map her +x foot's collision by rays: side profile (down rays along z) and from-behind level rays.
usage: python feet_probe.py <build dir> <out json>"""
import json, sys
BUILD = sys.argv[1]; OUT = sys.argv[2]
sys.path.insert(0, BUILD)
from gate_common import Editor
DIR = "D:/GamePropsUnderConstruction/Giantess Game/Test 2/"
CHAR = DIR + "Test 2 Displacement.Fbx"
ANIMS = [DIR + "Animation Test_Female Idle_1_Motion.Fbx"]
e = Editor(BUILD + "/giant_editor.exe", ["--background"], "feetprobe", timeout=1200, cwd=BUILD)
T = e.tool
log = {}
try:
    T("new_scene")
    T("create_terrain", {"from": [-1024, -1024], "to": [1023, 1023], "samples": 16, "height": 0})
    T("add_animations", {"path": CHAR, "files": ANIMS})
    T("import_mesh", {"path": CHAR})
    her = T("create_entity", {"name": "G", "shape": "mesh", "mesh": CHAR, "position": [0, 0, 0], "body": "none"})["id"]
    T("set_animation", {"id": her, "clip": [c["name"] for c in T("list_animations", {"id": her})["clips"]][0]})
    T("play", {"on": True})
    e.hover(30)
    def rc(o, d, m):
        r = T("raycast", {"origin": o, "direction": d, "max_distance": m})
        return (round(r["point"][0], 2), round(r["point"][1], 2), round(r["point"][2], 2)) if r.get("hit") and r.get("entity") == her else None
    for size in (30, 100):
        T("grow", {"id": her, "size": size, "seconds": 0})
        T("travel_player", {"position": [0, 1.7, 0.6 * size + 30], "yaw": 0})
        e.hover(90)
        x = 0.15 * size
        S = {"x": x}
        # down rays from high above, along z: the top surface (first hit) of anything of hers
        S["down"] = [[round(z, 2), rc([x, 0.6 * size, z], [0, -1, 0], 0.6 * size + 1)]
                     for z in [0.25 * size - k * 0.01 * size for k in range(0, 45)]]
        # down rays starting just above the ground's height band 0.02*size (under the shin?)
        S["down_low"] = [[round(z, 2), rc([x, 0.03 * size, z], [0, -1, 0], 0.03 * size + 1)]
                         for z in [0.25 * size - k * 0.01 * size for k in range(0, 45)]]
        # level rays from behind (+z direction) and from in front (-z), by height
        S["from_back"] = [[round(y, 2), rc([x, y, -0.4 * size], [0, 0, 1], 0.8 * size)] for y in
                          [0.003 * size * k for k in range(1, 15)]]
        S["from_front"] = [[round(y, 2), rc([x, y, 0.5 * size], [0, 0, -1], 0.9 * size)] for y in
                           [0.003 * size * k for k in range(1, 15)]]
        # from the side (-x direction from outside) along z at 1% height
        S["from_side"] = [[round(z, 2), rc([0.4 * size, 0.01 * size, z], [-1, 0, 0], 0.4 * size)]
                          for z in [0.25 * size - k * 0.01 * size for k in range(0, 45)]]
        log[size] = S
        print(size, json.dumps(S), flush=True)
finally:
    json.dump(log, open(OUT, "w"), indent=1)
    e.kill()
