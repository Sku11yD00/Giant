#!/usr/bin/env python3
"""What lamps' shadows cost where every lamp casts them: the sandbox town at night with a hundred lit rooms
(open to one side, a lamp in each) beside it. GPU ms of the lamps' passes and of the frame with the lamps'
shadows off and on (local_shadows), standing still and walking through at 1.4 m/s.
    python lamp_cost_probe.py giant_editor.exe [--muted]"""
import json
import math
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, frame_stats  # noqa: E402
import sandbox  # noqa: E402

exe = os.path.abspath(sys.argv[1])
here = os.path.dirname(os.path.abspath(__file__))
editor = Editor(exe, sys.argv[2:], "lamp_cost_probe", timeout=900, cwd=here)
tool = editor.tool
out = {}
try:
    try:
        tool("set_window_size", {"width": 2560, "height": 1440})
    except Exception as e:  # noqa: BLE001
        print("lamp_cost: window size", e)
    h = sandbox.build_town(tool)
    tool("set_weather", {"preset": "clear", "ground_level": round(float(h), 2), "weather_seconds": 1000})
    tool("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    X0, Z0, N, GAP = -110.0, -60.0, 10, 7.0

    def cube(cx, cy, cz, sx, sy, sz, **extra):
        return {"shape": "cube", "position": [round(cx, 3), round(cy, 3), round(cz, 3)], "scale": [sx, sy, sz],
                "base_color": [0.7, 0.68, 0.6], "roughness": 0.85, **extra}
    pieces = []
    for i in range(N * N):
        x, z = X0 + GAP * (i % N), Z0 + GAP * (i // N)
        pieces += [cube(x - 2, h + 1.5, z, 0.25, 3, 4), cube(x, h + 1.5, z - 2, 4, 3, 0.25), cube(x, h + 1.5, z + 2, 4, 3, 0.25),
                   cube(x, h + 3.1, z, 4.6, 0.25, 4.6),
                   cube(x, h + 2.7, z, 0.2, 0.2, 0.2, emissive=[3.0, 2.1, 1.0],
                        lamp={"on": True, "intensity": 3.0, "range": 9.0, "color": [1.0, 0.75, 0.45], "source_radius": 0.08,
                              "shadows": True, "shadow_near": 0.25})]
    for i in range(0, len(pieces), 100):
        tool("create_entities", {"entities": pieces[i:i + 100]})
    mid = X0 + GAP * N / 2 - 1.5
    start = [X0 + GAP * N + 6.0, h + 1.7, Z0 + GAP * 4.5]
    ahead = [X0, h + 1.5, Z0 + GAP * 4.5]
    high = [mid + 45.0, h + 30.0, Z0 + 80.0]
    for name, pos, look in (("lane", start, ahead), ("above", high, [mid, h, Z0 + 30.0])):
        tool("set_camera", {"position": pos, "look_at": look})
        time.sleep(4.0)
        for on in (False, True, False, True):
            tool("set_render_settings", {"local_shadows": on})
            time.sleep(1.5)
            rows = []
            for _ in range(24):
                editor.hover(4)
                g = tool("get_engine_info").get("gpu", {})
                p = {q["name"]: q["ms"] for q in g.get("passes") or []}
                rows.append((g.get("frame_ms") or 0.0, p.get("lamp shadows", 0.0), p.get("shading", 0.0)))
            lf = editor.last_frame()
            med = [round(statistics.median(c), 3) for c in zip(*rows)]
            out.setdefault(f"{name} {'on' if on else 'off'}", []).append(med)
            print("lamp_cost:", name, "shadows", on, "frame, lamp shadows, shading ms", med, "lights", lf.get("lights"),
                  "shadowed", json.dumps(lf.get("lamp_shadows") or lf.get("local_shadows"))[:300], flush=True)
    for on in (False, True):
        tool("set_render_settings", {"local_shadows": on})
        n = 600
        path = []
        for k in range(n + 1):
            x = start[0] - (GAP * N + 8.0) * k / n
            z = start[2] + 3.0 * math.sin(k / n * 6.0)
            path.append(([x, h + 1.7, z], [x - 5.0, h + 1.5, z + math.sin(k / 40.0)]))
        times = editor.fly(path, lambda i, lf: None)
        fs = frame_stats(times)
        out[f"walk {'on' if on else 'off'}"] = fs
        print("lamp_cost: walk, shadows", on, {k: (round(v, 2) if isinstance(v, float) else v) for k, v in fs.items()}, flush=True)
    tool("set_render_settings", {"local_shadows": True})
    tool("set_camera", {"position": start, "look_at": ahead})
    time.sleep(2.0)
    tool("capture_screenshot", {"max_width": 1200, "file_name": "io_O_lamp_rooms"})
finally:
    with open(os.path.join(here, "lamp_cost.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1)
    editor.close()
