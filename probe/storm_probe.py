#!/usr/bin/env python3
"""Storm probe (PR4: thunderstorms seen from afar): the sandbox town under the `thunderheads` preset at
15:00, 19:30 and 23:00, looking at the horizon N/E/S/W from the street and from 300 m, from 3 km up,
and under the `storm` preset; at night a burst of shots to catch lightning; and each view again with
storms 0 for the clouds pass's cost. Shots to screenshots/, GPU passes to storm_probe_out/frames.jsonl.

    python storm_probe.py giant_editor.exe"""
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
    out = os.path.join(here, "storm_probe_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, [], "storm_probe", timeout=2400, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "w", encoding="utf-8")

    def shot(name, settle=2.5):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        log.write(json.dumps({"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes")}) + "\n")
        log.flush()
        tool("capture_screenshot", {"max_width": 1600, "file_name": "storm_" + name})
        print("storm_probe:", name, g.get("frame_ms"))

    try:
        h = sandbox.build_town(tool)
        far = 10000
        views = {
            "north": ([0, h + 1.7, 0], [0, h + 400, -far]),
            "east": ([0, h + 1.7, 0], [far, h + 400, 0]),
            "south": ([0, h + 1.7, 0], [0, h + 400, far]),
            "west": ([0, h + 1.7, 0], [-far, h + 400, 0]),
            "air300_north": ([0, h + 300, 0], [0, h + 300, -far]),
            "air3000_north": ([0, h + 3000, 0], [0, h + 2000, -far]),
        }
        tool("set_weather", {"preset": "thunderheads"})
        info = tool("get_weather")
        print("storm_probe: weather", json.dumps(info.get("shown")))
        for hours in (15.0, 19.5, 23.0):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})
            for vname, (pos, look) in views.items():
                tool("set_camera", {"position": pos, "look_at": look})
                shot(f"h{int(hours * 10)}_{vname}")
                if hours == 15.0:
                    tool("set_weather", {"storms": 0})
                    shot(f"h{int(hours * 10)}_{vname}_none")
                    tool("set_weather", {"storms": 0.9})
        # Night: a burst toward the north and the east to catch lightning.
        tool("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 45, "speed": 0})
        for vname in ("north", "east", "south", "west"):
            pos, look = views[vname]
            tool("set_camera", {"position": pos, "look_at": look})
            time.sleep(2.0)
            for k in range(40):
                shot(f"flash_{vname}_{k:02d}", settle=0.05)
        # Near the nearest storm: 15 km off its middle, from the ground and 500 m up, at 15:00 and 23:00.
        tool("set_weather", {"preset": "thunderheads"})
        storms = tool("get_weather").get("storms") or []
        print("storm_probe: storms", json.dumps(storms))
        if storms:
            c = max(storms, key=lambda s: s["strength"] - s["distance"] / 200000.0)
            cam = tool("get_weather")
            import math
            dx, dz = c["x"], c["z"]
            d = math.hypot(dx, dz) or 1.0
            ux, uz = dx / d, dz / d
            px, pz = c["x"] - ux * 15000.0, c["z"] - uz * 15000.0
            for hours in (15.0, 23.0):
                tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})
                for name, up in (("near_ground", 2.0), ("near_500", 500.0)):
                    tool("set_camera", {"position": [px, h + up, pz], "look_at": [c["x"], h + up + 2500.0, c["z"]]})
                    if hours == 15.0:
                        shot(f"h150_{name}", settle=6.0)
                    else:
                        time.sleep(6.0)
                        for k in range(30):
                            shot(f"h230_{name}_{k:02d}", settle=0.05)
        # Under a storm.
        tool("set_weather", {"preset": "storm"})
        tool("set_time", {"on": True, "hours": 15.0, "day": 172, "latitude": 45, "speed": 0})
        for vname in ("north", "air3000_north"):
            pos, look = views[vname]
            tool("set_camera", {"position": pos, "look_at": look})
            shot(f"stormpreset_{vname}")
        print("storm_probe: done")
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
