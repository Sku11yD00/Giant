import os, sys, json, statistics as st
B = "C:/Users/gagem/Downloads/giant-editor-windows-lend1"; sys.path.insert(0, B)
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as sb
ed = Editor(sys.argv[1], [], "lend1", timeout=2400); tool = ed.tool
out = {}
def log(*a): print("l1:", *a, flush=True)
try:
    set_resolution(ed, 3840, 2054)
    town_h = sb.build_town(tool, 6.0)
    tool("set_time", {"on": True, "hours": 17.0, "day": 172, "latitude": 45, "speed": 0})
    tool("set_weather", {"wind_speed": 0.0, "over_seconds": 0}); tool("set_world_streaming", {"scatter_radius": 400})
    out["soft"] = tool("get_render_settings").get("shadow_softness"); log("soft", out["soft"])
    def H(x, z): return tool("get_terrain", {"points": [[x, z]]})["heights"][0]
    tree = None
    for i in range(160):
        z = -10.0 + i * 0.5
        r = tool("raycast", {"origin": [-60.0, town_h + 1.0, z], "direction": [-1, 0, 0], "max_distance": 40})
        if r.get("hit") and r.get("tree"): tree = r; break
    tx, tz = tree["point"][0], tree["point"][2]
    views = {"grove_edge": ([-60, H(-60, 10) + 1.7, 10], [-110, H(-110, 10) + 1.0, 10]),
             "in_forest": ([-180, H(-180, 30) + 1.7, 30], [-230, H(-230, 30) + 1.0, 30]),
             "crown_up": ([tx + 2.5, H(tx + 2.5, tz + 1.0) + 1.7, tz + 1.0], [tx - 1.0, H(tx, tz) + 14.0, tz - 0.5])}
    for vn, (pos, look) in views.items():
        tool("set_camera", {"position": pos, "look_at": look, "vertical_fov_degrees": 60})
        for _ in range(40):
            ed.hover(30); g = tool("get_engine_info").get("gpu", {}); sh = (tool("get_render_settings")["last_frame"].get("shadows") or {})
            if not any(p["name"].startswith("uploads") for p in g.get("passes", [])) and (sh.get("waiting") or 0) == 0: break
        ed.hover(240)
        for v in (0, 32, 16):
            tool("set_render_settings", {"diag_shade": v}); tool("set_camera", {"position": pos, "look_at": look, "vertical_fov_degrees": 60}); ed.hover(120)
            sh = []; tot = []
            for _ in range(16):
                ed.hover(6); ps = tool("get_engine_info").get("gpu", {}).get("passes", [])
                sh.append(sum(p["ms"] for p in ps if p["name"] == "shading")); tot.append(sum(p["ms"] for p in ps))
            out[f"{vn}/{v}"] = [round(st.median(sh), 2), round(st.median(tot), 2)]; log(vn, v, out[f"{vn}/{v}"])
            tool("capture_screenshot", {"file_name": f"l1_{vn}_{v}", "max_width": 3840})
        tool("set_render_settings", {"diag_shade": 0})
finally:
    json.dump(out, open("lend1.json", "w")); ed.close()
