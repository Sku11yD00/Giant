import os, sys, json, time, tempfile, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-edge1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
MODE = sys.argv[2]
ed = Editor(sys.argv[1], [], "grow1", timeout=2400); tool = ed.tool
out = {"mode": MODE}
def log(*a): print(f"g1[{MODE}]:", *a, flush=True)
def snap(t0):
    ei = tool("get_engine_info"); lf = tool("get_render_settings")["last_frame"]
    g = ei.get("gpu", {})
    return {"t": round(time.time() - t0, 3), "gpu_frame": g.get("frame_ms"), "passes": {p["name"]: round(p["ms"], 3) for p in g.get("passes", [])},
            "shadows": {k: (lf.get("shadows") or {}).get(k) for k in ("drawn", "waiting", "behind", "missing", "swayed", "pages", "giant_joints_moved")},
            "voxels": lf.get("voxels"), "gi": {k: (lf.get("gi") or {}).get(k) for k in ("lit", "waiting", "allowed")}, "streaming": lf.get("streaming"),
            "cells": lf.get("cells"), "triangles": lf.get("triangles"), "clusters": lf.get("clusters"), "instances": lf.get("instances")}
def record(secs, t0):
    rows = []; rec = ed.begin_frames(); times = []; t1 = time.time()
    while time.time() - t1 < secs:
        ed.hover(2); rows.append(snap(t0))
        if len(rows) % 20 == 0:
            try: times, rec = ed.read_frames(times, rec)
            except RuntimeError: rec = tool("get_engine_info")["frame_times"]["recorded"]
    try: times, rec = ed.read_frames(times, rec)
    except RuntimeError: pass
    return rows, times
try:
    set_resolution(ed, 1920, 1080)
    with tempfile.TemporaryDirectory() as folder:
        town_h = sb.build_town(tool, 6.0)
        her, body, notes = sb.place_characters(tool, town_h, None, None, folder)
        sb.begin_play(tool, town_h, her, body, sb.key_plan(her))
        for _ in range(100):
            if not tool("get_player").get("waiting_for_ground"): break
            ed.hover(30)
        tool("set_time", {"on": True, "hours": 17.0, "speed": 0}) if False else None
        rs0 = tool("get_render_settings"); out["settings"] = {k: rs0.get(k) for k in rs0 if "shadow" in k or "wind" in k}
        ed.hover(600)
        if MODE.startswith("grow"):
            size = 100.0 if "100" in MODE else 30.0
            if "p256" in MODE: tool("set_render_settings", {"shadow_pages_per_frame": 256})
            if "wind0" in MODE: tool("set_render_settings", {"wind_shadow_pages_per_frame": 0})
            t0 = time.time()
            tool("grow", {"id": her, "size": size, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(size)})
            if "walk" in MODE:
                ed.hover(300); tool("order", {"id": her, "order": "follow"}); tool("set_player_input", {"forward": 1.0, "sprint": True, "yaw": 90.0, "pitch": -4.0})
            rows, times = record(25, t0)
            tool("set_player_input", {"forward": 0.0})
            while time.time() - t0 < 52: ed.hover(30)
            rows2, times2 = record(4, t0)
            out.update(rows=rows, frames=times, settled_rows=rows2, settled_frames=times2)
            log("frames", len(times), "worst", round(max(times), 1) if times else None, "over25", sum(1 for x in times if x > 25), "median", round(st.median(times), 2) if times else None)
        else:
            tool("grow", {"id": her, "size": 10.0, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(10.0)}); ed.hover(900)
            for pp, z in ((64, 40.0), (128, 0.0), (256, -40.0)):
                tool("set_render_settings", {"shadow_pages_per_frame": pp}); tool("set_player_input", {"forward": 0.0})
                h = tool("get_terrain", {"points": [[-20.0, z]]})["heights"][0]
                tool("travel_player", {"position": [-20.0, h + 1.7, z], "yaw": 90.0}); ed.hover(120)
                tool("order", {"id": her, "order": "follow"}); ed.hover(120)
                t0 = time.time(); tool("set_player_input", {"forward": 1.0, "sprint": True, "yaw": 90.0, "pitch": -4.0})
                rows, times = record(20, t0)
                out[f"walk_p{pp}"] = {"rows": rows, "frames": times}
                w = [r["shadows"]["waiting"] or 0 for r in rows]; b = [r["shadows"]["behind"] or 0 for r in rows]; s = [r["passes"].get("shadows", 0) for r in rows]
                ts = sorted(times)
                log("pages", pp, "waiting med/max", st.median(w), max(w), "behind med/max", st.median(b), max(b), "shadows ms med", round(st.median(s), 2), "frame p50/p99", round(ts[len(ts)//2], 2), round(ts[int(len(ts)*.99)], 2))
finally:
    json.dump(out, open(f"grow1_{MODE}.json", "w"), default=str); ed.close()
