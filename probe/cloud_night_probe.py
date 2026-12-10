#!/usr/bin/env python3
"""Clouds on/off GPU cost at the town street (hours 14, cloudy) and night sky shots (22.5 h and 1 h,
clear and cloudy, day 172 and 187). Builds the sandbox town without play mode.

    python cloud_night_probe.py giant_editor.exe"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "cloud_probe_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, [], "cloud_night_probe", timeout=1500, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "night_frames.jsonl"), "w", encoding="utf-8")

    def sample(label, n=8):
        rows = []
        for _ in range(n):
            time.sleep(0.3)
            g = tool("get_engine_info").get("gpu", {})
            passes = {p["name"]: p["ms"] for p in (g.get("passes") or [])}
            rows.append((g.get("frame_ms"), passes))
        frames = sorted(r[0] for r in rows if r[0] is not None)
        med = frames[len(frames) // 2] if frames else None
        names = rows[-1][1].keys()
        avg = {k: sum(r[1].get(k, 0) for r in rows) / len(rows) for k in names}
        log.write(json.dumps({"label": label, "gpu_ms_median": med, "gpu_ms_all": frames,
                              "passes_avg": avg}) + "\n")
        log.flush()
        top = sorted(avg.items(), key=lambda x: -x[1])[:6]
        print(f"probe: {label} gpu median {med:.3f} ms, clouds {avg.get('clouds', 0):.3f}, sky {avg.get('sky', 0):.3f};"
              f" top {[(k, round(v, 3)) for k, v in top]}", flush=True)
        return med, avg

    def shot(name):
        tool("capture_screenshot", {"max_width": 1600, "file_name": name})
        print("probe: shot", name, flush=True)

    try:
        h = sandbox.build_town(tool)
        # 1. Clouds on/off at the street, hours 14, cloudy.
        tool("set_time", {"on": True, "hours": 14.0, "day": 172, "latitude": 45, "speed": 0})
        tool("set_weather", {"preset": "cloudy"})
        tool("set_camera", {"position": [0, h + 1.7, -60], "look_at": [0, h + 40, 2000]})
        time.sleep(3)
        sample("clouds_on_1")
        tool("set_render_settings", {"clouds": False})
        time.sleep(2)
        sample("clouds_off")
        tool("set_render_settings", {"clouds": True})
        time.sleep(2)
        sample("clouds_on_2")

        # 2. Night shots.
        clear = "clear"
        try:
            tool("set_weather", {"preset": "clear"})
        except RuntimeError as e:
            print("probe: preset clear refused, using fair:", e, flush=True)
            clear = "fair"
        views = {
            "up": ([0, h + 1.7, -60], [300, h + 500, 600]),
            "street": ([0, h + 1.7, -60], [0, h + 1, 0]),
            "air300": ([0, h + 300, -300], [0, h + 300, 3000]),
        }
        sampled = False
        for day in (172, 187):
            for hours in (22.5, 1.0):
                tool("set_time", {"on": True, "hours": hours, "day": day, "latitude": 45, "speed": 0})
                for wname, preset in (("clear", clear), ("cloudy", "cloudy")):
                    tool("set_weather", {"preset": preset})
                    for vname, (pos, look) in views.items():
                        tool("set_camera", {"position": pos, "look_at": look})
                        time.sleep(1.5)
                        name = f"night_{int(hours * 10)}_{wname}_d{day}_{vname}"
                        if not sampled and wname == "cloudy" and vname == "up":
                            sample(name)
                            sampled = True
                        shot(name)
        print("probe: done", flush=True)
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
