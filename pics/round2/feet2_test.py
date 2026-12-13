"""Feet round 2: walk into her toes (solid?), climb onto the foot top from the toe front, stand 10 s (drift).
usage: python feet2_test.py <build dir> <out json>"""
import json, sys, math
BUILD = sys.argv[1]
OUT = sys.argv[2]
sys.path.insert(0, BUILD)
from gate_common import Editor

DIR = "D:/GamePropsUnderConstruction/Giantess Game/Test 2/"
CHAR = DIR + "Test 2 Displacement.Fbx"
ANIMS = [DIR + "Animation Test_Female Idle_1_Motion.Fbx", DIR + "Animation Test_Walk Relaxed_2Loop_Motion.Fbx"]

log = {"build": BUILD, "sizes": {}}
def P(*a):
    print(*a, flush=True)

e = Editor(BUILD + "/giant_editor.exe", ["--background"], "feet2", timeout=3000, cwd=BUILD)
T = e.tool
try:
    T("new_scene")
    T("create_terrain", {"from": [-1024, -1024], "to": [1023, 1023], "samples": 16, "height": 0})
    T("set_lighting", {"sun_elevation_degrees": 40, "sun_azimuth_degrees": 120})
    T("add_animations", {"path": CHAR, "files": ANIMS})
    T("import_mesh", {"path": CHAR})
    her = T("create_entity", {"name": "Giantess", "shape": "mesh", "mesh": CHAR, "position": [0, 0, 0],
                              "rotation": {"yaw": 0}, "body": "none"})["id"]
    clips = [c["name"] for c in T("list_animations", {"id": her})["clips"]]
    idle = [c for c in clips if "idle" in c.lower()][0]
    T("set_animation", {"id": her, "clip": idle})
    T("set_camera", {"position": [0, 1.7, 60], "look_at": [0, 1.0, 0]})
    T("play", {"on": True})
    e.hover(30)

    def rc(o, d, m):
        r = T("raycast", {"origin": o, "direction": d, "max_distance": m})
        return r if r.get("hit") and r.get("entity") == her else None

    def foot(sz):
        """+x foot: toe tip (front-most z of level rays low down), and the top profile behind it."""
        best = None
        for i in range(0, 41):
            x = (0.005 + i * 0.005) * sz
            for y in (0.004 * sz, 0.012 * sz, 0.025 * sz):
                r = rc([x, y, 0.5 * sz], [0, 0, -1], 0.5 * sz)
                if r and (best is None or r["point"][2] > best[2]):
                    best = (x, y, r["point"][2])
        x, y, tip = best
        top = []
        for k in range(0, 41):
            z = tip - k * 0.005 * sz
            d = rc([x, 0.2 * sz, z], [0, -1, 0], 0.2 * sz + 1)
            if d:
                top.append([round(z, 3), round(d["point"][1], 3), [round(v, 3) for v in d["normal"]]])
        return {"x": x, "tip_y": y, "tip_z": tip, "top": top}

    def rec(p, t):
        return {"t": round(t, 2), "pos": [round(v, 3) for v in p.get("position", [0, 0, 0])],
                "on_ground": p.get("on_ground"), "standing_on": p.get("standing_on"),
                "sliding": p.get("sliding"), "climbing": p.get("climbing"), "mantling": p.get("mantling"),
                "vel": [round(v, 3) for v in p.get("velocity", [0, 0, 0])]}

    def run(seconds, step=0.25):
        rows, t = [], 0.0
        while t < seconds - 1e-6:
            rows.append(rec(T("step_player", {"seconds": step}), t + step))
            t += step
        return rows

    def drift(rows):
        a, b = rows[0], rows[-1]
        dt = b["t"] - a["t"]
        d = [b["pos"][i] - a["pos"][i] for i in range(3)]
        dist = math.sqrt(sum(v * v for v in d))
        return {"seconds": round(dt, 2), "delta": [round(v, 3) for v in d], "dist_m": round(dist, 3),
                "m_per_s": round(dist / dt, 4) if dt else None,
                "horiz_m_per_s": round(math.hypot(d[0], d[2]) / dt, 4) if dt else None,
                "all_on_her": all(r["standing_on"] == her for r in rows),
                "any_sliding": any(r["sliding"] for r in rows)}

    for size in (30, 100):
        T("grow", {"id": her, "size": size, "seconds": 0})
        T("set_player_input", {"forward": 0, "right": 0, "climb": True, "yaw": 0, "pitch": 0})
        T("travel_player", {"position": [0, 1.7, 0.6 * size + 30], "yaw": 0})
        e.hover(90)
        f = foot(size)
        x, tip = f["x"], f["tip_z"]
        top_y = max([t[1] for t in f["top"]] or [0])
        S = {"foot": f, "top_y": top_y}
        P(size, "foot x", round(x, 2), "tip_z", round(tip, 2), "top_y", round(top_y, 2))

        # 1) walk into her toes, climb off, 8 s, at the foot centre and 0.3 m either side
        S["walk_in"] = {}
        for dx in (0.0, -0.3, 0.3):
            T("set_player_input", {"forward": 0, "climb": False})
            T("travel_player", {"position": [x + dx, 1.7, tip + 8], "yaw": 0})
            e.hover(10)
            T("set_player_input", {"forward": 1, "climb": False, "yaw": 0})
            rows = run(8.0)
            T("set_player_input", {"forward": 0})
            low = [r for r in rows if r["pos"][1] < 0.3]
            pen = [round(tip - r["pos"][2], 3) for r in low if r["pos"][2] < tip]
            S["walk_in"][str(dx)] = {"rows": rows, "min_z_low": min([r["pos"][2] for r in low] or [None]),
                                     "max_penetration_low": max(pen or [0]), "final": rows[-1]}
            P(f" walk_in dx {dx}: final", rows[-1]["pos"], "on", rows[-1]["standing_on"],
              "min z low", S["walk_in"][str(dx)]["min_z_low"], "tip", round(tip, 2), "pen", max(pen or [0]))

        # 2) climb from the toe front: climb on, walk forward 25 s, then hold 1 s
        T("set_player_input", {"forward": 0, "climb": True})
        T("travel_player", {"position": [x, 1.7, tip + 3], "yaw": 0})
        e.hover(10)
        T("set_player_input", {"forward": 1, "climb": True, "yaw": 0})
        rows = run(25.0)
        T("set_player_input", {"forward": 0, "climb": True})
        rows += [dict(r, t=r["t"] + 25) for r in run(1.0)]
        maxy = max(r["pos"][1] for r in rows)
        on_top = [r for r in rows if r["standing_on"] == her and r["pos"][1] > 0.6 * top_y]
        S["climb"] = {"rows": rows, "max_y": maxy, "first_on_top_t": on_top[0]["t"] if on_top else None,
                      "final": rows[-1]}
        P(" climb: max y", round(maxy, 2), "top_y", round(top_y, 2), "first on top t",
          S["climb"]["first_on_top_t"], "final", rows[-1])

        # 3) stand still 10 s where the climb left it (if on her), and placed on the instep
        S["stand"] = {}
        if rows[-1]["standing_on"] == her:
            r0 = rec(T("get_player"), 0.0)
            st = [r0] + run(10.0)
            S["stand"]["after_climb"] = {"rows": st, "drift": drift(st)}
            P(" stand after climb:", S["stand"]["after_climb"]["drift"])
        for name, back in (("instep", 0.085), ("mid", 0.05)):
            z = tip - back * size
            d = rc([x, 0.2 * size, z], [0, -1, 0], 0.2 * size + 1)
            yput = (d["point"][1] if d else 0) + 0.05
            T("set_player_input", {"forward": 0, "climb": True})
            T("travel_player", {"position": [x, yput, z], "yaw": 0})
            st = [rec(T("step_player", {"seconds": 1.0}), 0.0)] + [dict(r) for r in run(10.0)]
            S["stand"][name] = {"put": [x, yput, z], "rows": st, "drift": drift(st)}
            P(f" stand {name}:", S["stand"][name]["drift"])
        log["sizes"][size] = S
        json.dump(log, open(OUT, "w"), indent=1)
    T("play", {"on": False})
finally:
    json.dump(log, open(OUT, "w"), indent=1)
    e.kill()
