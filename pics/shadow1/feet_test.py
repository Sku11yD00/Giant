"""Feet test: walk into her toes, stand on her instep/toes, climb onto her foot.
usage: python feet_test.py <build dir> <out json>"""
import json, os, sys, time, math
BUILD = sys.argv[1]
OUT = sys.argv[2]
sys.path.insert(0, BUILD)
from gate_common import Editor

DIR = os.environ["GIANT_CHAR_DIR"] + "/"
CHAR = DIR + "Test 2 Displacement.Fbx"
ANIMS = [DIR + "Animation Test_Female Idle_1_Motion.Fbx", DIR + "Animation Test_Walk Relaxed_2Loop_Motion.Fbx"]

log = {"build": BUILD, "sizes": {}}
def P(*a):
    print(*a, flush=True)

e = Editor(BUILD + "/giant_editor.exe", ["--background"], "feet", timeout=3000, cwd=BUILD)
T = e.tool
try:
    T("new_scene")
    T("create_terrain", {"from": [-1024, -1024], "to": [1023, 1023], "samples": 16, "height": 0})
    T("set_lighting", {"sun_elevation_degrees": 40, "sun_azimuth_degrees": 120})
    added = T("add_animations", {"path": CHAR, "files": ANIMS})
    T("import_mesh", {"path": CHAR})
    her = T("create_entity", {"name": "Giantess", "shape": "mesh", "mesh": CHAR, "position": [0, 0, 0],
                              "rotation": {"yaw": 0}, "body": "none"})["id"]
    clips = [c["name"] for c in T("list_animations", {"id": her})["clips"]]
    idle = [c for c in clips if "idle" in c.lower()][0]
    log["clips"] = clips
    T("set_animation", {"id": her, "clip": idle})
    P("clips", clips, "idle", idle)
    T("set_camera", {"position": [0, 1.7, 60], "look_at": [0, 1.0, 0]})
    T("play", {"on": True})
    e.hover(30)

    def toes():
        """Her feet as her collision bodies give them (rays): per foot (+x / -x) the front-most z hit by
        level rays at low heights, the x there, and a top profile from rays straight down."""
        sz = SIZE[0]
        feet = {}
        for sign in (1, -1):
            best = None
            for i in range(0, 41):
                x = sign * (0.005 + i * 0.005) * sz
                for y in (0.004 * sz, 0.012 * sz, 0.025 * sz):
                    r = T("raycast", {"origin": [x, y, 0.5 * sz], "direction": [0, 0, -1], "max_distance": 0.5 * sz})
                    if r.get("hit") and r.get("entity") == her:
                        if best is None or r["point"][2] > best[2]:
                            best = (x, y, r["point"][2])
            if best is None:
                continue
            x, y, tip = best
            # refine x round the tip
            top = []
            for k in range(0, 31):
                z = tip - k * 0.005 * sz
                d = T("raycast", {"origin": [x, 0.2 * sz, z], "direction": [0, -1, 0], "max_distance": 0.2 * sz + 1})
                if d.get("hit") and d.get("entity") == her:
                    top.append([round(z, 3), round(d["point"][1], 3), [round(v, 3) for v in d["normal"]]])
            feet["+x" if sign > 0 else "-x"] = {"xc": x, "tip_y": y, "tip_z": tip, "top": top,
                                                 "top_y": max([t[1] for t in top] or [0])}
        return feet, None

    def ray_front(x, z0, ys):
        out = []
        for y in ys:
            r = T("raycast", {"origin": [x, y, z0], "direction": [0, 0, -1], "max_distance": z0 + 50})
            out.append({"y": round(y, 3), "hit": r.get("hit"), "z": round(r["point"][2], 3) if r.get("hit") else None,
                        "entity": r.get("entity"), "normal": r.get("normal")})
        return out

    def ray_down(x, z, y0):
        r = T("raycast", {"origin": [x, y0, z], "direction": [0, -1, 0], "max_distance": y0 + 5})
        return {"x": x, "z": z, "hit": r.get("hit"), "y": round(r["point"][1], 3) if r.get("hit") else None,
                "entity": r.get("entity"), "normal": [round(v, 3) for v in r.get("normal", [0, 0, 0])]}

    def rec(p, t):
        return {"t": round(t, 2), "pos": [round(v, 3) for v in p.get("position", [0, 0, 0])],
                "on_ground": p.get("on_ground"), "standing_on": p.get("standing_on"),
                "sliding": p.get("sliding"), "climbing": p.get("climbing"), "mantling": p.get("mantling"),
                "vel": [round(v, 2) for v in p.get("velocity", [0, 0, 0])]}

    def run(seconds, step=0.25):
        rows, t = [], 0.0
        while t < seconds - 1e-6:
            p = T("step_player", {"seconds": step})
            t += step
            rows.append(rec(p, t))
        return rows

    SIZE = [1]
    for size in (30, 100):
        SIZE[0] = size
        T("grow", {"id": her, "size": size, "seconds": 0})
        T("set_player_input", {"forward": 0, "right": 0, "climb": True, "yaw": 0, "pitch": 0})
        T("travel_player", {"position": [0, 1.7, 0.6 * size + 30], "yaw": 0})
        e.hover(90)
        feet, caps = toes()
        S = {"feet": feet}
        S["limbs"] = T("get_limbs", {"id": her})
        side = "+x" if "+x" in feet else list(feet)[0]
        f = feet[side]
        x, tip = f["xc"], f["tip_z"]
        S["side"] = side
        S["ray_front"] = ray_front(x, tip + 40, [0.1, 0.3, 0.6, 1.0, 1.5, 2.0, 3.0, 5.0])
        S["ray_down"] = [ray_down(x + dx * size, tip - dz * size, 0.2 * size)
                         for dz in (0.02, 0.05, 0.08, 0.11) for dx in (-0.02, -0.01, 0, 0.01, 0.02)]
        P(size, "foot", side, "x", round(x, 2), "tip_z", round(tip, 2), "top_y", round(f["top_y"], 2))

        # a) walk at toes, climb off
        T("set_player_input", {"forward": 0, "climb": False})
        T("travel_player", {"position": [x, 1.7, tip + 15], "yaw": 0})
        e.hover(10)
        T("set_player_input", {"forward": 1, "climb": False, "yaw": 0})
        rows = run(7.0)
        T("set_player_input", {"forward": 0})
        T("travel_player", {"position": [0, 1.7, 0.6 * size + 30], "yaw": 0})
        e.hover(5)
        feet2, _ = toes()
        S["a"] = {"start_z": tip + 15, "tip_z_after": feet2[side]["tip_z"], "rows": rows,
                  "final_z": rows[-1]["pos"][2], "min_z": min(r["pos"][2] for r in rows)}
        P(" a) final", rows[-1], "tip", round(feet2[side]["tip_z"], 2))

        # b) stand on instep and on toes
        S["b"] = {}
        for name, back in (("instep", 0.085), ("toes", 0.02)):
            z = tip - back * size
            T("set_player_input", {"forward": 0, "climb": True})
            here = ray_down(x, z, 0.2 * size)
            yput = (here["y"] or 0) + 1.7
            p0 = T("travel_player", {"position": [x, yput, z], "yaw": 0})
            rows = [rec(p0, 0.0)] + run(5.0)
            S["b"][name] = {"put": [x, yput, z], "surface": here, "rows": rows}
            dz = rows[-1]["pos"][2] - rows[0]["pos"][2]
            P(f" b) {name}: start", rows[0], "end", rows[-1], "dz", round(dz, 2))

        # c) 10 m in front, walk forward climbing
        T("set_player_input", {"forward": 0, "climb": True})
        T("travel_player", {"position": [x, 1.7, tip + 10], "yaw": 0})
        e.hover(10)
        T("set_player_input", {"forward": 1, "climb": True, "yaw": 0})
        rows = run(20.0)
        T("set_player_input", {"forward": 0})
        rows += run(3.0)
        S["c"] = {"rows": rows}
        P(" c) end", rows[-1])
        log["sizes"][size] = S
        json.dump(log, open(OUT, "w"), indent=1)
    T("play", {"on": False})
finally:
    json.dump(log, open(OUT, "w"), indent=1)
    e.kill()
