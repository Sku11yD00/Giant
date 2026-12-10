#!/usr/bin/env python3
"""Cloud probe: builds the sandbox town (no play), then takes screenshots of the sky under each weather
preset and time of day, from the street, from 300 m, inside the cloud layer and above it, and a short
time-lapse to see the clouds drift. Shots go to screenshots/ next to the editor; frame times to
cloud_probe_out/frames.jsonl.

    python cloud_probe.py giant_editor.exe"""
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
    editor = Editor(exe, [], "cloud_probe", timeout=1500, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "w", encoding="utf-8")

    def shot(name, settle=1.5):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        f = {"gpu_ms": g.get("frame_ms")}
        log.write(json.dumps({"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes")}) + "\n")
        log.flush()
        tool("capture_screenshot", {"max_width": 1600, "file_name": "cloud_" + name})
        print("cloud_probe:", name, f.get("gpu_ms"))

    try:
        print("cloud_probe:", tool("get_engine_info").get("adapter"))
        h = sandbox.build_town(tool)
        tool("set_time", {"on": True, "hours": 14.0, "day": 172, "latitude": 45, "speed": 0})
        views = {
            "street_up": ([0, h + 1.7, -60], [300, h + 500, 600]),
            "street_horizon": ([0, h + 1.7, -60], [0, h + 40, 2000]),
            "air300": ([0, h + 300, -300], [0, h + 300, 3000]),
            "in_layer": ([0, 1700, 0], [0, 1700, 3000]),
            "above": ([0, 6000, 0], [0, 3000, 12000]),
            "down_from_above": ([0, 9000, 0], [3000, 0, 6000]),
        }
        only = os.environ.get("CLOUD_PRESETS", "fair,cloudy,overcast,rain,storm").split(",")
        for preset in [p for p in only if p]:
            tool("set_weather", {"preset": preset})
            for vname, (pos, look) in views.items():
                if preset in ("overcast", "rain") and vname in ("in_layer", "down_from_above"):
                    continue
                tool("set_camera", {"position": pos, "look_at": look})
                shot(f"{preset}_{vname}")
        tool("set_weather", {"preset": "cloudy"})
        for hours in (7.0, 19.3, 20.5):
            tool("set_time", {"hours": hours})
            for vname in ("street_up", "street_horizon", "air300"):
                pos, look = views[vname]
                tool("set_camera", {"position": pos, "look_at": look})
                shot(f"cloudy_h{int(hours*10)}_{vname}")
        # Drift: clock running, ten frames a second apart.
        tool("set_time", {"hours": 14.0, "speed": 60})
        tool("set_camera", {"position": views["street_up"][0], "look_at": views["street_up"][1]})
        for i in range(8):
            shot(f"drift_{i}", settle=1.0)
        print("cloud_probe: done")
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
