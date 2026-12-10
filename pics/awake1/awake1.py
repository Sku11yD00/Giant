import os, sys, json, time, tempfile, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-lend1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
MODE = sys.argv[2]
ed = Editor(sys.argv[1], [], "awake1", timeout=2400); tool = ed.tool
out = {"mode": MODE}
def log(*a): print(f"a1[{MODE}]:", *a, flush=True)
def ph():
    rcd = tool("get_engine_info")["frame_times"]["recorded"]
    e = tool("get_engine_info", {"phases_since": max(0, rcd - 30), "phases_over_ms": 20})
    g = e.get("gpu", {}); lf = tool("get_render_settings")["last_frame"]
    return {"ft": e["frame_times"], "gpu": g.get("frame_ms"), "passes": {p["name"]: round(p["ms"], 3) for p in g.get("passes", [])},
            "uploads": sum(p["ms"] for p in g.get("passes", []) if p["name"].startswith("uploads")),
            "voxels": {k: (lf.get("voxels") or {}).get(k) for k in ("building", "pending", "built")},
            "shadows": {k: (lf.get("shadows") or {}).get(k) for k in ("waiting", "behind", "drawn")}}
def summ(rows):
    rm = rows[-1]["ft"]["recent_ms"]; slow = [s for r in rows for s in (r["ft"].get("phases") or {}).get("slow", [])]
    return {"median": round(st.median(rm), 2), "over20": round(sum(x > 20 for x in rm) / len(rm), 3), "gpu": round(st.median(r["gpu"] or 0 for r in rows), 2),
            "slow_frames": len(slow), "end_frame_slow": round(st.median(s["phases"].get("end_frame", 0) for s in slow), 1) if slow else None,
            "wait_slow": round(st.median(s["device"]["wait_ms"] for s in slow), 1) if slow else None}
def rec(secs, t0=None):
    t0 = t0 or time.time(); rows = []; r0 = ed.begin_frames(); times = []
    while time.time() - t0 < secs:
        ed.hover(30); r = ph(); r["t"] = round(time.time() - t0, 2); rows.append(r)
        try: times, r0 = ed.read_frames(times, r0)
        except RuntimeError: r0 = tool("get_engine_info")["frame_times"]["recorded"]
    return rows, times
try:
    W, H = (3840, 2054) if MODE.endswith("4k") else (1920, 1080)
    set_resolution(ed, W, H)
    with tempfile.TemporaryDirectory() as folder:
        town_h = sb.build_town(tool, 6.0)
        her, body, notes = sb.place_characters(tool, town_h, None, None, folder)
        sb.begin_play(tool, town_h, her, body, sb.key_plan(her))
        for _ in range(100):
            if not tool("get_player").get("waiting_for_ground"): break
            ed.hover(30)
        ed.hover(600)
        rows, times = rec(10); out["base"] = summ(rows); log("base", out["base"])
        if MODE.startswith("grow"):
            size = 100.0 if "100" in MODE else 30.0
            t0 = time.time(); tool("grow", {"id": her, "size": size, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(size)})
            rows, times = rec(20, t0); out["rows"] = rows; out["frames"] = times
            for k in range(20):
                w = [r for r in rows if k <= r["t"] < k + 1]
                if not w: continue
                fm = [x for r in w for x in r["ft"]["recent_ms"][-8:]]
                sl = [s for r in w for s in (r["ft"].get("phases") or {}).get("slow", [])]
                log(k, "frame med/p99/worst", round(st.median(fm), 1), round(sorted(fm)[int(len(fm) * .99)], 1), round(max(fm), 1), "gpu", round(st.median(r["gpu"] or 0 for r in w), 1),
                    "uploads", round(st.median(r["uploads"] for r in w), 1), "wait", round(st.median(s["device"]["wait_ms"] for s in sl), 1) if sl else None,
                    "created/alloc", (max(s["device"]["created"] for s in sl), max(s["device"]["allocations"] for s in sl)) if sl else None, "vox", w[-1]["voxels"])
        elif MODE == "walk":
            tool("grow", {"id": her, "size": 10.0, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(10.0)}); ed.hover(1200)
            for pp, z in ((64, 40.0), (128, 0.0), (256, -40.0)):
                tool("set_render_settings", {"shadow_pages_per_frame": pp}); tool("set_player_input", {"forward": 0.0})
                h = tool("get_terrain", {"points": [[-20.0, z]]})["heights"][0]
                tool("travel_player", {"position": [-20.0, h + 1.7, z], "yaw": 90.0}); ed.hover(120)
                tool("order", {"id": her, "order": "follow"}); ed.hover(120)
                t0 = time.time(); tool("set_player_input", {"forward": 1.0, "sprint": True, "yaw": 90.0, "pitch": -4.0})
                rows = []; r0 = ed.begin_frames(); times = []; shot = False
                while time.time() - t0 < 20:
                    ed.hover(30); r = ph(); r["t"] = round(time.time() - t0, 2); rows.append(r)
                    try: times, r0 = ed.read_frames(times, r0)
                    except RuntimeError: r0 = tool("get_engine_info")["frame_times"]["recorded"]
                    if not shot and r["t"] > 10 and pp in (64, 128):
                        tool("set_player_input", {"forward": 0.0, "yaw": -90.0, "pitch": -8.0}); ed.hover(20)
                        tool("capture_screenshot", {"file_name": f"a1_walk_p{pp}", "max_width": 1920}); shot = True
                        r0 = tool("get_engine_info")["frame_times"]["recorded"]
                        tool("set_player_input", {"forward": 1.0, "sprint": True, "yaw": 90.0, "pitch": -4.0})
                ts = sorted(times) if times else [0]
                w = [r["shadows"]["waiting"] or 0 for r in rows]; b = [r["shadows"]["behind"] or 0 for r in rows]; s = [r["passes"].get("shadows", 0) for r in rows]
                res = {"p50": round(ts[len(ts) // 2], 2), "p99": round(ts[int(len(ts) * .99)], 2), "worst": round(ts[-1], 2), "frames": len(times), "shadows_ms": round(st.median(s), 2),
                       "waiting": [st.median(w), max(w)], "behind": [st.median(b), max(b)]}
                out[f"walk_p{pp}"] = {"summary": res, "rows": rows}; log("pages", pp, res)
finally:
    json.dump(out, open(f"awake1_{MODE}.json", "w"), default=str); ed.close()
