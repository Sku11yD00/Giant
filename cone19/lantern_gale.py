#!/usr/bin/env python3
"""What lamps' shadows cost where every lamp casts them: the sandbox town at night with a hundred lit rooms
(open to one side, a lamp in each) beside it. GPU ms of the lamps' passes and of the frame with the lamps'
shadows off and on (local_shadows), standing still and walking through at 1.4 m/s.
    python lantern_gale_probe.py giant_editor.exe [--muted]"""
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
editor = Editor(exe, sys.argv[2:], "lantern_gale_probe", timeout=900, cwd=here)
tool = editor.tool
out = {}
try:
    try:
        tool("set_window_size", {"width": 2560, "height": 1440})
    except Exception as e:  # noqa: BLE001
        print("lantern_gale: window size", e)
    h = sandbox.build_town(tool)
    tool("set_weather", {"preset": "clear", "ground_level": round(float(h), 2), "weather_seconds": 1000})
    tool("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    # The street's twelve lanterns swing in a gale, each with six shadowed faces to draw again.
    lanterns = sandbox.lanterns() if hasattr(sandbox, "lanterns") else []
    print("lantern_gale: lanterns", len(lanterns), flush=True)
    tool("set_camera", {"position": [0.0, h + 1.7, -30.0], "look_at": [0.0, h + 2.5, 10.0]})
    for wind in (0.0, 25.0):
        tool("set_weather", {"preset": "clear", "wind_speed": wind, "ground_level": round(float(h), 2), "weather_seconds": 1000})
        time.sleep(8.0)
        for on in (False, True, False, True):
            tool("set_render_settings", {"local_shadows": on})
            time.sleep(1.5)
            rows, waits, drawn, unshadowed = [], [], [], []
            for _ in range(60):
                editor.hover(2)
                g = tool("get_engine_info").get("gpu", {})
                p = {q["name"]: q["ms"] for q in g.get("passes") or []}
                rows.append((g.get("frame_ms") or 0.0, p.get("lamp shadows", 0.0), p.get("shading", 0.0)))
                ls = editor.last_frame().get("lamp_shadows") or {}
                waits.append(ls.get("waiting", 0)); drawn.append(ls.get("drawn", 0)); unshadowed.append(ls.get("lights", 0))
            med = [round(statistics.median(c), 3) for c in zip(*rows)]
            out.setdefault(f"wind {wind} {'on' if on else 'off'}", []).append([med, max(waits), max(drawn)])
            print("lantern_gale: wind", wind, "shadows", on, "frame, lamp shadows, shading ms", med, "most lamp shadows",
                  round(max(r[1] for r in rows), 3), "faces waiting at most", max(waits), "drawn at most", max(drawn),
                  "casting", min(unshadowed), max(unshadowed), flush=True)
    for k in range(6):  # (six frames one after another: does any lamp's shadow blink)
        tool("capture_screenshot", {"max_width": 1600, "file_name": f"io_G_gale_{k}"})
finally:
    with open(os.path.join(here, "lantern_gale.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1)
    editor.close()
