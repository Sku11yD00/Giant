import os, sys, json, time, tempfile, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-diag1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
ed = Editor(sys.argv[1], [], "diag2", timeout=2400); tool = ed.tool
out = {}
def log(*a): print("d2:", *a, flush=True)
try:
    tl = ed.call("tools/list")["tools"]
    ft = [t for t in tl if "resources created" in (t.get("description") or "")]
    out["ft_tools"] = [[t["name"], t.get("description"), t.get("inputSchema")] for t in ft]
    name = ft[0]["name"]; log("frame tool", name, json.dumps(ft[0].get("inputSchema"))[:600]); log("desc", (ft[0].get("description") or "")[:900])
    set_resolution(ed, 1920, 1080)
    with tempfile.TemporaryDirectory() as folder:
        town_h = sb.build_town(tool, 6.0)
        her, body, notes = sb.place_characters(tool, town_h, None, None, folder)
        sb.begin_play(tool, town_h, her, body, sb.key_plan(her))
        for _ in range(100):
            if not tool("get_player").get("waiting_for_ground"): break
            ed.hover(30)
        ed.hover(600)
        first = tool(name); log("sample", json.dumps(first)[:1500]); out["sample"] = first
        def ph():
            rcd = tool("get_engine_info")["frame_times"]["recorded"]
            e = tool("get_engine_info", {"phases_since": max(0, rcd - 30), "phases_over_ms": 20})
            return {"frame_times": e["frame_times"]}
        out["pre"] = [ph() for _ in range(3) if ed.hover(30) or True]
        def rd(t0):
            g = tool("get_engine_info").get("gpu", {}); lf = tool("get_render_settings")["last_frame"]
            return {"t": round(time.time() - t0, 2), "gpu": g.get("frame_ms"), "uploads_ms": sum(p["ms"] for p in g.get("passes", []) if p["name"].startswith("uploads")),
                    "voxels": {k: (lf.get("voxels") or {}).get(k) for k in ("building", "built", "pending")}, "cells": (lf.get("cells") or {}).get("changed"), "ft": ph()}
        t0 = time.time(); tool("grow", {"id": her, "size": 30.0, "seconds": 0}); tool("set_world_streaming", {"scatter_radius": sb.tree_reach(30.0)})
        rows = []
        while time.time() - t0 < 15: ed.hover(30); rows.append(rd(t0))
        while time.time() - t0 < 45: ed.hover(60)
        settled = []
        for _ in range(12): ed.hover(30); settled.append(rd(t0))
        out.update(rows=rows, settled=settled)
finally:
    json.dump(out, open("diag2b.json", "w"), default=str); ed.close()
