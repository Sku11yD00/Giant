"""Jiggle round 1: parts listed, each part's `out` while walking and after stopping, at 1x and 30x.
usage: python jiggle1_test.py <build dir> <out dir>"""
import json, os, sys, time, shutil
BUILD = sys.argv[1]
OUT = sys.argv[2]
sys.path.insert(0, BUILD)
from gate_common import Editor

DIR = "D:/GamePropsUnderConstruction/Giantess Game/Test 2/"
CHAR = DIR + "Test 2 Displacement.Fbx"
ANIMS = [DIR + "Animation Test_Female Idle_1_Motion.Fbx", DIR + "Animation Test_Walk Relaxed_2Loop_Motion.Fbx"]
SHOTS = os.path.join(BUILD, "screenshots")
os.makedirs(OUT, exist_ok=True)
log = {"build": BUILD, "runs": []}
def P(*a):
    print(*a, flush=True)

e = Editor(BUILD + "/giant_editor.exe", ["--background"], "jiggle1", timeout=3000, cwd=BUILD)
T = e.tool
shots = []
def shot(name):
    e.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1600, "file_name": name}})
    shots.append(name + ".png")

def parts_now():
    j = T("get_jiggle")
    out = {}
    for c in j.get("characters", []):
        for x in c.get("joints", []):
            out["joint:" + str(x.get("name", x.get("joint")))] = (x.get("out"), x.get("reach"))
        for x in c.get("parts", []):
            out["part:" + str(x.get("name", x.get("part")))] = (x.get("out"), x.get("reach"))
    return j, out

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
    walk = [c for c in clips if "walk" in c.lower()][0]
    T("set_animation", {"id": her, "clip": idle})
    T("set_camera", {"position": [1.2, 1.3, 2.2], "look_at": [0, 1.0, 0]})
    T("simulate", {"on": True})
    e.hover(60)
    j0, _ = parts_now()
    log["get_jiggle_start"] = j0
    P("get_jiggle:", json.dumps(j0)[:3000])

    for size in (1, 30):
        T("grow", {"id": her, "size": size, "seconds": 0})
        T("set_animation", {"id": her, "clip": idle})
        h = 1.7 * size
        T("set_camera", {"position": [0.55 * h, 0.7 * h, 0.75 * h], "look_at": [0, 0.55 * h, 0]})
        e.hover(120)
        run = {"size": size, "samples": []}
        t0 = time.monotonic()
        def sample(phase, n, dt, shot_at=()):
            for k in range(n):
                j, o = parts_now()
                pos = T("get_entity", {"id": her}).get("position") if k % 10 == 0 else None
                run["samples"].append({"t": round(time.monotonic() - t0, 3), "phase": phase,
                                       "out": {kk: v[0] for kk, v in o.items()},
                                       "reach": {kk: v[1] for kk, v in o.items()}, "her_pos": pos})
                if k in shot_at:
                    shot(f"j{size}_{phase}_{k:03d}")
                time.sleep(dt)
        sample("idle_before", 30, 0.1, (0,))
        T("set_animation", {"id": her, "clip": walk})
        sample("walk", 100, 0.1, (20, 45, 70, 95))
        T("set_animation", {"id": her, "clip": idle})
        sample("after_stop", 100, 0.1, (0, 5, 15, 40, 99))
        log["runs"].append(run)
        # summary per part
        keys = sorted({k for s in run["samples"] for k in s["out"]})
        summ = {}
        for k in keys:
            def st(ph, sl=slice(None)):
                v = [s["out"].get(k) for s in run["samples"] if s["phase"] == ph][sl]
                v = [x for x in v if x is not None]
                return {"max": round(max(v), 4), "mean": round(sum(v) / len(v), 4)} if v else None
            summ[k] = {"idle_before": st("idle_before"), "walk": st("walk"),
                       "after_stop_first2s": st("after_stop", slice(0, 20)),
                       "after_stop_last3s": st("after_stop", slice(70, 100)),
                       "reach": run["samples"][-1]["reach"].get(k)}
        run["summary"] = summ
        P(size, json.dumps(summ, indent=0))
        json.dump(log, open(os.path.join(OUT, "jiggle_log.json"), "w"), indent=1)
    log["get_jiggle_end"] = T("get_jiggle")
    for f in shots:
        src = os.path.join(SHOTS, f)
        if os.path.exists(src):
            shutil.move(src, os.path.join(OUT, f))
finally:
    json.dump(log, open(os.path.join(OUT, "jiggle_log.json"), "w"), indent=1)
    e.kill()
