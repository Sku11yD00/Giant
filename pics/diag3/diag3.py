import os, sys, json, time, tempfile, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-diag1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
MODE = sys.argv[2]
ed = Editor(sys.argv[1], [], "diag3", timeout=2400); tool = ed.tool
out = {"mode": MODE}
def log(*a): print(f"d3[{MODE}]:", *a, flush=True)
def ph():
    rcd = tool("get_engine_info")["frame_times"]["recorded"]
    e = tool("get_engine_info", {"phases_since": max(0, rcd - 30), "phases_over_ms": 20})
    g = e.get("gpu", {})
    return {"ft": e["frame_times"], "gpu": g.get("frame_ms"), "uploads": sum(p["ms"] for p in g.get("passes", []) if p["name"].startswith("uploads")), "window": e.get("window")}
def sample(label, secs=10):
    rows = []; t0 = time.time()
    while time.time() - t0 < secs: ed.hover(30); rows.append(ph())
    rm = rows[-1]["ft"]["recent_ms"]; slow = [s for r in rows for s in (r["ft"].get("phases") or {}).get("slow", [])]
    res = {"median": round(st.median(rm), 2), "over20": round(sum(x > 20 for x in rm) / len(rm), 2), "gpu": round(st.median(r["gpu"] or 0 for r in rows), 2),
           "end_frame_slow": round(st.median(s["phases"].get("end_frame", 0) for s in slow), 1) if slow else None, "wait_slow": round(st.median(s["device"]["wait_ms"] for s in slow), 1) if slow else None,
           "window": rows[-1]["window"]}
    out[label] = {"summary": res, "rows": rows}; log(label, res)
    return rows
try:
    set_resolution(ed, 1920, 1080)
    town_h = sb.build_town(tool, 6.0)
    ed.hover(300)
    tool("set_camera", {"position": [0, town_h + 1.7, 40], "look_at": [-40, town_h + 1.0, 40], "vertical_fov_degrees": 60}); ed.hover(240)
    sample("edit_settled")
    if MODE == "full":
        with tempfile.TemporaryDirectory() as folder:
            her, body, notes = sb.place_characters(tool, town_h, None, None, folder)
            sb.begin_play(tool, town_h, her, body, sb.key_plan(her))
            for _ in range(100):
                if not tool("get_player").get("waiting_for_ground"): break
                ed.hover(30)
            ed.hover(600)
            sample("play_settled")
            t0 = time.time(); tool("grow", {"id": her, "size": 30.0, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(30.0)})
            rows = []
            while time.time() - t0 < 15: ed.hover(30); r = ph(); r["t"] = round(time.time() - t0, 2); rows.append(r)
            out["grow"] = rows
finally:
    json.dump(out, open(f"diag3_{MODE}.json", "w"), default=str); ed.close()
