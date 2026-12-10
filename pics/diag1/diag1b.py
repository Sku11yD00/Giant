import os, sys, json, time, re, tempfile, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-diag1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
PART = sys.argv[2]
ed = Editor(sys.argv[1], [], "diag1", timeout=2400); tool = ed.tool
out = {}
def log(*a): print(f"d1[{PART}]:", *a, flush=True)
try:
    if PART == "A":
        set_resolution(ed, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            town_h = sb.build_town(tool, 6.0)
            her, body, notes = sb.place_characters(tool, town_h, None, None, folder)
            sb.begin_play(tool, town_h, her, body, sb.key_plan(her))
            for _ in range(100):
                if not tool("get_player").get("waiting_for_ground"): break
                ed.hover(30)
            ed.hover(600)
            def rd(t0):
                g = tool("get_engine_info").get("gpu", {}); lf = tool("get_render_settings")["last_frame"]
                up = [(p["name"], p["ms"]) for p in g.get("passes", []) if p["name"].startswith("uploads")]
                mib = None
                if up:
                    m = re.findall(r"[\d.]+", up[0][0]); mib = float(m[-1]) if m else None
                return {"t": round(time.time() - t0, 2), "gpu": g.get("frame_ms"), "uploads_ms": sum(u[1] for u in up), "uploads_name": up[0][0] if up else None, "uploads_mib": mib,
                        "others": round(sum(p["ms"] for p in g.get("passes", []) if not p["name"].startswith("uploads")), 3),
                        "textures": lf.get("textures"), "streaming": lf.get("streaming"), "cells": lf.get("cells"),
                        "voxels": {k: (lf.get("voxels") or {}).get(k) for k in ("built", "pending", "building", "changes")}}
            t0 = time.time()
            tool("grow", {"id": her, "size": 30.0, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(30.0)})
            rows = []; rec = ed.begin_frames(); times = []
            while time.time() - t0 < 15:
                ed.hover(30); rows.append(rd(t0))     # 30 frames at 120 Hz = 0.25 s
            try: times, rec = ed.read_frames(times, rec)
            except RuntimeError as e: log("frames gap", e)
            while time.time() - t0 < 45: ed.hover(60)
            settled = []
            for _ in range(12): ed.hover(30); settled.append(rd(t0))
            out.update(rows=rows, settled=settled, frames=times)
            for r in rows: log(r["t"], "gpu", round(r["gpu"] or 0, 1), "uploads", round(r["uploads_ms"], 2), r["uploads_name"], "others", r["others"], "vox", r["voxels"])
            log("settled", [(round(r["gpu"] or 0, 1), round(r["uploads_ms"], 2), r["uploads_mib"], r["others"]) for r in settled])
            if times: log("frames", len(times), "median", round(st.median(times), 2), "worst", round(max(times), 1), ">25", sum(1 for x in times if x > 25))
    else:
        set_resolution(ed, 3840, 2054)
        town_h = sb.build_town(tool, 6.0)
        tool("set_time", {"on": True, "hours": 17.0, "day": 172, "latitude": 45, "speed": 0})
        tool("set_weather", {"wind_speed": 0.0, "over_seconds": 0}); tool("set_world_streaming", {"scatter_radius": 400})
        out["soft"] = tool("get_render_settings").get("shadow_softness"); log("softness", out["soft"])
        for _ in range(60):
            if tool("get_scatter").get("building", 1) == 0: break
            ed.hover(10)
        def H(x, z): return tool("get_terrain", {"points": [[x, z]]})["heights"][0]
        views = {"grove_edge": ([-60, H(-60, 10) + 1.7, 10], [-110, H(-110, 10) + 1.0, 10]),
                 "in_forest": ([-180, H(-180, 30) + 1.7, 30], [-230, H(-230, 30) + 1.0, 30])}
        for vn, (pos, look) in views.items():
            tool("set_camera", {"position": pos, "look_at": look, "vertical_fov_degrees": 60})
            for _ in range(40):
                ed.hover(30); g = tool("get_engine_info").get("gpu", {}); sh = (tool("get_render_settings")["last_frame"].get("shadows") or {})
                if not any(p["name"].startswith("uploads") for p in g.get("passes", [])) and (sh.get("waiting") or 0) == 0: break
            ed.hover(240)
            for v in (0, 1, 2, 4, 8, 16, 31):
                tool("set_render_settings", {"diag_shade": v}); tool("set_camera", {"position": pos, "look_at": look, "vertical_fov_degrees": 60}); ed.hover(90)
                sh = []; tot = []
                for _ in range(16):
                    ed.hover(6); ps = tool("get_engine_info").get("gpu", {}).get("passes", [])
                    sh.append(sum(p["ms"] for p in ps if p["name"] == "shading")); tot.append(sum(p["ms"] for p in ps))
                out[f"{vn}/{v}"] = [round(st.median(sh), 2), round(st.median(tot), 2)]; log(vn, v, out[f"{vn}/{v}"])
                tool("capture_screenshot", {"file_name": f"d1b_{vn}_{v}", "max_width": 3840})
            tool("set_render_settings", {"diag_shade": 0})
finally:
    json.dump(out, open(f"diag1_{PART}2.json", "w"), default=str); ed.close()
