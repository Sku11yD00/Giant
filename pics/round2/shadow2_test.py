"""Shadow round 2: 100x / 300x walking, and grows 100x -> 300x, 4K 3840x2054 window, shadow counters + GPU passes.
usage: python shadow2_test.py <build dir> <out dir>"""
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
log = {"build": BUILD, "sequences": []}
def P(*a):
    print(*a, flush=True)

e = Editor(BUILD + "/giant_editor.exe", ["--background"], "shadows2", timeout=5400, cwd=BUILD)
T = e.tool
try:
    T("set_window_size", {"width": 3840, "height": 2054})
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
    H1 = 1.75

    def views(size):
        H = H1 * size
        return {"ground": ([0.12 * H, 1.7, 0.5 * H], [0, 0.05 * H, 0]),
                "high": ([0.3 * H, 25.0, 0.9 * H], [0, 0.3 * H, 0])}

    def gpu():
        g = (T("get_engine_info").get("gpu") or {})
        passes = g.get("passes") or []
        sh = {}
        if isinstance(passes, dict):
            sh = {k: v for k, v in passes.items() if "shadow" in k.lower()}
        else:
            for p in passes:
                n = str(p.get("name", ""))
                if "shadow" in n.lower():
                    sh[n] = p.get("ms", p.get("time_ms"))
        return g.get("frame_ms"), sh, passes

    def shoot(tag):
        t0 = time.monotonic()
        e.call("tools/call", {"name": "capture_screenshot", "arguments": {"file_name": tag, "max_width": 3840}})
        lf = T("get_render_settings")["last_frame"]
        fm, sh, passes = gpu()
        growth = T("get_growth", {"id": her}).get("growing", [])
        return {"file": tag + ".png", "t": round(t0, 3), "capture_s": round(time.monotonic() - t0, 3),
                "shadows": lf.get("shadows"), "size": growth[0]["size"] if growth else None,
                "gpu_frame_ms": fm, "gpu_shadow_ms": sh, "gpu_passes": passes}

    def seq(name, size, view, count=8, interval=0.5, during=None, settle=90):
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
            P(f"{name} {i} size {r['size']} cap {r['capture_s']}s gpu {r['gpu_frame_ms']} sh {r['gpu_shadow_ms']}",
              {k: sh.get(k) for k in ("drawn", "waiting", "behind", "giants", "giant_joints_moved", "budget")})
        log["sequences"].append({"name": name, "size": size, "view": view, "camera": [pos, at], "rows": rows})
        json.dump(log, open(os.path.join(OUT, "shadow_log.json"), "w"), indent=1)

    T("set_animation", {"id": her, "clip": walk})
    for size in (100, 300):
        T("grow", {"id": her, "size": size, "seconds": 0})
        e.hover(60)
        for view in ("ground", "high"):
            seq(f"s{size}_walk_{view}", size, view)
    for clip in (idle, walk):
        T("set_animation", {"id": her, "clip": clip})
        for view in ("ground", "high"):
            T("grow", {"id": her, "size": 100, "seconds": 0})
            e.hover(60)
            seq(f"grow_{'walk' if clip == walk else 'idle'}_{view}", 300, view, count=21, interval=0.5,
                during=lambda: T("grow", {"id": her, "size": 300, "seconds": 10}), settle=60)
    for s in log["sequences"]:
        for r in s["rows"]:
            src = os.path.join(SHOTS, r["file"])
            if os.path.exists(src):
                shutil.move(src, os.path.join(OUT, r["file"]))
finally:
    json.dump(log, open(os.path.join(OUT, "shadow_log.json"), "w"), indent=1)
    e.kill()
