#!/usr/bin/env python3
"""Stir probe (PR #327): the sandbox town with the giantess grown to 1000x (1.8 km tall) under a low overcast
deck (base 300 m, 1200 m thick). Screenshots: from the street looking up past her leg, from 300 m across the
square, from above the deck looking down at the hole round her; then she is hidden and the hole is watched
closing (5 s, 20 s, 45 s, 90 s). Also with her walking a little (moved 150 m) for the trail behind her.
Frame times with the 'sky: cloud stir' pass to stir_probe_out/frames.jsonl.

    python stir_probe.py giant_editor.exe"""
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
    out = os.path.join(here, "stir_probe_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, [], "stir_probe", timeout=1500, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "w", encoding="utf-8")

    def shot(name, settle=1.5):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        log.write(json.dumps({"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes")}) + "\n")
        log.flush()
        tool("capture_screenshot", {"max_width": 1600, "file_name": "stir_" + name})
        print("stir_probe:", name, g.get("frame_ms"))

    try:
        print("stir_probe:", tool("get_engine_info").get("adapter"))
        h = sandbox.build_town(tool)
        her, _body, notes = sandbox.place_characters(tool, h, None, None, out)
        for n in notes:
            print("stir_probe: note:", n)
        tool("set_time", {"on": True, "hours": 14.0, "day": 172, "latitude": 45, "speed": 0})
        tool("set_weather", {"preset": "overcast"})
        tool("set_weather", {"cloud_base": 300, "cloud_thickness": 1200})
        hx, hz = sandbox.HER_START
        views = {
            "street_up": ([hx + 120, h + 1.7, hz - 150], [hx, h + 900, hz]),
            "street_far": ([hx + 1500, h + 2, hz - 1500], [hx, h + 600, hz]),
            "air250": ([hx + 1200, h + 250, hz - 1200], [hx, h + 500, hz]),
            "above": ([hx + 1500, 2600, hz - 1500], [hx, 1200, hz]),
            "down": ([hx + 200, 4000, hz - 200], [hx, 0, hz]),
        }

        def views_at(tag, names=None):
            for vname, (pos, look) in views.items():
                if names and vname not in names:
                    continue
                tool("set_camera", {"position": pos, "look_at": look})
                shot(f"{tag}_{vname}")

        views_at("before")  # no giant yet: the plain deck
        tool("simulate", {"on": True})  # grow needs the simulation running (not play)
        tool("grow", {"id": her, "size": 1000, "seconds": 1})
        time.sleep(3)
        views_at("giant")
        # She walks 150 m (moved in steps): a trail behind her should close slower than the hole round her.
        for i in range(1, 6):
            tool("set_entity", {"id": her, "position": [hx + 30 * i, h, hz]})
            time.sleep(0.5)
        views_at("moved", ["above", "down", "street_up"])
        tool("set_entity", {"id": her, "visible": False})
        for secs, wait in ((5, 5), (20, 15), (45, 25), (90, 45)):
            time.sleep(wait)
            views_at(f"gone{secs}s", ["above", "street_up"])
        print("stir_probe: done")
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
