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
    log = open(os.path.join(out, "street_frames.jsonl"), "w", encoding="utf-8")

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
        cam = {"position": [0, h + 1.7, -60], "look_at": [0, h + 1, 0]}
        for label, hours, preset in (("day_14_cloudy_street", 14.0, "cloudy"), ("night_225_clear_d172_street", 22.5, "clear"),
                                     ("night_10_clear_d172_street", 1.0, "clear"), ("night_10_cloudy_d172_street", 1.0, "cloudy")):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})
            tool("set_weather", {"preset": preset})
            tool("set_camera", cam)
            time.sleep(3)
            sample(label)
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
