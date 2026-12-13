"""Shadow captures of her at 100x / 300x, idle / walk, and during a 10 s grow.
usage: python shadow_test.py <build dir> <out dir>"""
import json, os, sys, time, shutil
BUILD = sys.argv[1]
OUT = sys.argv[2]
sys.path.insert(0, BUILD)
from gate_common import Editor

DIR = os.environ["GIANT_CHAR_DIR"] + "/"
CHAR = DIR + "Test 2 Displacement.Fbx"
ANIMS = [DIR + "Animation Test_Female Idle_1_Motion.Fbx", DIR + "Animation Test_Walk Relaxed_2Loop_Motion.Fbx"]
SHOTS = os.path.join(BUILD, "screenshots")
os.makedirs(OUT, exist_ok=True)
N = int(os.environ.get("SHOTS_PER", "8"))

log = {"build": BUILD, "sequences": []}
def P(*a):
    print(*a, flush=True)

e = Editor(BUILD + "/giant_editor.exe", ["--background"], "shadows", timeout=5400, cwd=BUILD)
T = e.tool
try:
    T("set_window_size", {"width": 3840, "height": 2160})
    T("new_scene")
    T("create_terrain", {"from": [-2048, -2048], "to": [2047, 2047], "samples": 16, "height": 0})
    T("set_terrain_material", {"base_color": [0.26, 0.33, 0.17], "roughness": 0.9})
    T("set_lighting", {"sun_elevation_degrees": 30, "sun_azimuth_degrees": 70, "sun_intensity": 3})
    T("add_animations", {"path": CHAR, "files": ANIMS})
    T("import_mesh", {"path": CHAR})
    her = T("create_entity", {"name": "Giantess", "shape": "mesh", "mesh": CHAR, "position": [0, 0, 0],
                              "rotation": {"yaw": 0}, "body": "none"})["id"]
    clips = [c["name"] for c in T("list_animations", {"id": her})["clips"]]
    idle = [c for c in clips if "idle" in c.lower()][0]
    walk = [c for c in clips if "walk" in c.lower()][0]
    T("set_animation", {"id": her, "clip": idle})
    T("set_camera", {"position": [0, 1.7, 8], "look_at": [0, 1, 0]})
    T("simulate", {"on": True})
    e.hover(60)
    info = T("get_engine_info")
    log["engine"] = {k: info.get(k) for k in ("version", "backend", "adapter", "window", "background")}
    P("window", info.get("window"))
    HEIGHT1 = 1.75

    def views(size):
        H = HEIGHT1 * size
        return {"ground": ([0.12 * H, 1.7, 0.5 * H], [0, 0.05 * H, 0]),
                "high": ([0.3 * H, 25.0, 0.9 * H], [0, 0.3 * H, 0])}

    def shoot(tag):
        t0 = time.monotonic()
        res = e.call("tools/call", {"name": "capture_screenshot", "arguments": {"file_name": tag, "max_width": 3840}})
        lf = T("get_render_settings")["last_frame"]
        growth = T("get_growth", {"id": her}).get("growing", [])
        anim = T("get_animation", {"id": her})
        return {"file": tag + ".png", "t": round(t0, 3), "capture_s": round(time.monotonic() - t0, 3),
                "shadows": lf.get("shadows"), "size": growth[0]["size"] if growth else 1.0,
                "clip": anim.get("main", {}).get("clip"), "clip_time": anim.get("main", {}).get("time")}

    def seq(name, size, clip, view, count=N, interval=0.5, during=None, settle=90):
        pos, at = views(size)[view]
        T("set_camera", {"position": pos, "look_at": at})
        e.hover(settle)
        if during:
            during()
        rows, start = [], time.monotonic()
        for i in range(count):
            target = start + i * interval
            while time.monotonic() < target:
                time.sleep(0.01)
            r = shoot(f"{name}_{i:02d}")
            r["since_start"] = round(r["t"] - start, 3)
            rows.append(r)
            sh = r["shadows"] or {}
            P(f"{name} {i} size {r['size']:.1f} cap {r['capture_s']}s", {k: sh.get(k) for k in
              ("drawn", "waiting", "behind", "giants", "giant_joints_moved", "soft_reach")})
        log["sequences"].append({"name": name, "size": size, "clip": clip, "view": view, "camera": [pos, at],
                                 "rows": rows})
        json.dump(log, open(os.path.join(OUT, "shadow_log.json"), "w"), indent=1)

    QUICK = os.environ.get("QUICK")
    for size in ((100,) if QUICK else (100, 300)):
        T("grow", {"id": her, "size": size, "seconds": 0})
        e.hover(60)
        for clip in (idle, walk):
            T("set_animation", {"id": her, "clip": clip})
            for view in ("ground", "high"):
                seq(f"s{size}_{'walk' if clip == walk else 'idle'}_{view}", size, clip, view)

    # During a 10 s grow, 100x -> 300x, idle then walk, from each view (camera framed for 300x).
    for clip in (() if QUICK else (idle, walk)):
        T("set_animation", {"id": her, "clip": clip})
        for view in ("ground", "high"):
            T("grow", {"id": her, "size": 100, "seconds": 0})
            e.hover(60)
            seq(f"grow_{'walk' if clip == walk else 'idle'}_{view}", 300, clip, view, count=21, interval=0.5,
                during=lambda: T("grow", {"id": her, "size": 300, "seconds": 10}), settle=60)
    # Copy the pictures out
    for s in log["sequences"]:
        for r in s["rows"]:
            src = os.path.join(SHOTS, r["file"])
            if os.path.exists(src):
                shutil.move(src, os.path.join(OUT, r["file"]))
finally:
    json.dump(log, open(os.path.join(OUT, "shadow_log.json"), "w"), indent=1)
    e.kill()
