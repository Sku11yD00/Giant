"""GI lighting cost: the sandbox town at noon, every brick lit again (256 a frame, no ms cap), GPU "gi" pass ms
and the fitted ms a brick, from three views. python -I gi_cost_probe.py <unzipped editor folder> <out json> <tag>"""
import json, os, statistics, sys, time
PKG = os.path.abspath(sys.argv[1]); OUT = os.path.abspath(sys.argv[2]); TAG = sys.argv[3]
sys.path.insert(0, PKG)
from gate_common import Editor  # noqa
import sandbox  # noqa
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
ed = Editor(os.path.join(PKG, "giant_editor.exe"), ["--background", "--muted"], "gi_cost_" + TAG, timeout=900, cwd=PKG, env=env)
t = ed.tool
R = {"tag": TAG, "shader_dir": os.environ.get("GIANT_SHADER_DIR"), "views": {}, "errors": []}
try:
    t("set_window_size", {"width": 1600, "height": 900})
    h = sandbox.build_town(t)
    t("set_weather", {"preset": "clear", "ground_level": round(float(h), 2), "weather_seconds": 1000})
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    info = t("get_engine_info"); R["engine_info"] = info
    for name, settings in (("capped", {"gi_bricks_per_frame": 256, "gi_ms_per_frame": 1.5}),
                           ("uncapped", {"gi_bricks_per_frame": 256, "gi_ms_per_frame": 0.0})):
        t("set_render_settings", settings)
        for view, pos, at in (("street", [-20, h + 1.7, -10], [-50, h + 2.0, -10]), ("houses", [-35, h + 15, 10], [-35, h, -10]),
                              ("over", [0, h + 60, 40], [-30, h, -20])):
            t("set_camera", {"position": pos, "look_at": at})
            time.sleep(4.0)
            gi_ms, per_brick, lit, frame = [], [], [], []
            t_end = time.time() + 12.0
            while time.time() < t_end:
                g = t("get_engine_info").get("gpu", {})
                p = g.get("passes") or {}
                if "gi" in p: gi_ms.append(p["gi"])
                if g.get("frame_ms") is not None: frame.append(g["frame_ms"])
                lf = ed.last_frame().get("gi", {})
                if lf.get("ms_per_brick") is not None: per_brick.append(lf["ms_per_brick"])
                if lf.get("lit") is not None: lit.append(lf["lit"])
                time.sleep(0.25)
            med = lambda a: round(statistics.median(a), 4) if a else None
            R["views"][f"{name}_{view}"] = {"gi_ms": med(gi_ms), "gi_ms_max": max(gi_ms) if gi_ms else None, "ms_per_brick": med(per_brick),
                                            "lit": med(lit), "gpu_frame_ms": med(frame), "samples": len(gi_ms)}
            print(TAG, name, view, R["views"][f"{name}_{view}"], flush=True)
except Exception as ex:
    R["errors"].append(repr(ex)); print("ERROR", repr(ex), flush=True)
finally:
    json.dump(R, open(OUT, "w", encoding="utf-8"), indent=1, default=str)
    try: ed.close()
    except Exception: pass
