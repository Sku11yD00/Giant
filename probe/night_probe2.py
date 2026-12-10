#!/usr/bin/env python3
"""Night probe (PR #333 night vision): the sandbox town at 22:30 and 1:00 (fair and cloudy), from the street,
by a lantern and from 300 m, with night_vision 1 and 0; and at 14:00 in a house's shade (must not change).
Shots to screenshots/, GPU passes to night_probe2_out/frames.jsonl.

    python night_probe.py giant_editor.exe"""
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
    out = os.path.join(here, "night_probe2_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, [], "night_probe", timeout=1500, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "w", encoding="utf-8")

    def shot(name, settle=8.0):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        log.write(json.dumps({"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes")}) + "\n")
        log.flush()
        tool("capture_screenshot", {"max_width": 1600, "file_name": "night2_" + name})
        print("night_probe2:", name, g.get("frame_ms"))

    try:
        h = sandbox.build_town(tool)
        views = {
            "street": ([0, h + 1.7, -40], [0, h + 1.0, 40]),
            "lantern": ([3, h + 1.7, 10], [0, h + 0.5, 20]),
            "air300": ([0, h + 300, -300], [0, h, 200]),
        }
        for weather in ("fair", "cloudy"):
            tool("set_weather", {"preset": weather})
            for hours in (22.5, 1.0):
                tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})
                for vname in ("street",):
                    pos, look = views[vname]
                    tool("set_camera", {"position": pos, "look_at": look})
                    for nv in (0, 1, 0):
                        tool("set_render_settings", {"night_vision": nv})
                        shot(f"{weather}_h{int(hours * 10)}_{vname}_nv{nv}_{time.time() % 1000:.0f}")
        # Day: must be the same with it on and off.
        tool("set_weather", {"preset": "fair"})
        tool("set_time", {"on": True, "hours": 14.0, "day": 172, "latitude": 45, "speed": 0})
        for vname in ("street",):
            pos, look = views[vname]
            tool("set_camera", {"position": pos, "look_at": look})
            for nv in (0, 1, 0):
                tool("set_render_settings", {"night_vision": nv})
                shot(f"day_{vname}_nv{nv}_{time.time() % 1000:.0f}")
        tool("set_render_settings", {"night_vision": 1})
        print("night_probe: done")
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
