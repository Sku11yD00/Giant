#!/usr/bin/env python3
"""Fog thickness probe (owner 12-18: "I couldn't get the fog to get thicker").
Checks what the set_weather fog fields actually do and where the ceiling is:
  1  fog_density 0..1 in fine steps at noon, read back from get_weather (is what was set what is kept?)
  2  fog_density 1 with fog_height 1, 5, 20, 100, 1000, 10000 (does a taller layer read thicker?)
  3  values past the limits (1.5, 2, 5, 10, -1; fog_height 0, 20000): refused, clamped or taken?
  4  fog field set on its own after a preset, and a preset set after it (does a preset wipe it?)
  5  fog plus haze 10, plus a 100 m overcast deck, plus snow / rain: the thickest look reachable
  6  a blend 0 -> 1 over 10 s (shots every 2 s), and night by the lamps at 1.0
Shots to screenshots/fog_*, rows to fog_out/frames.jsonl.

    python fog_thick_probe.py giant_editor.exe [--background]"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options = [a for a in sys.argv[2:] if a.startswith("--")]
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "fog_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "fog_thick_probe", timeout=3600, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "a", encoding="utf-8")

    def fog_fields():
        try:
            w = tool("get_weather")
        except Exception as e:  # noqa: BLE001
            return {"error": str(e)}
        keep = {}
        for part in ("weather", "shown", "target", "last_frame"):
            v = w.get(part)
            if isinstance(v, dict):
                keep[part] = {k: v[k] for k in v if "fog" in k or k in ("haze", "preset", "visibility")}
        keep["top_fog"] = {k: w[k] for k in w if "fog" in k or k == "visibility"}
        return keep

    def shot(name, settle=1.5, picture=True, extra=None):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        row = {"shot": name, "gpu_ms": g.get("frame_ms"), "fog": fog_fields()}
        if extra:
            row.update(extra)
        log.write(json.dumps(row) + "\n")
        log.flush()
        if picture:
            safe_name = name.replace(".", "p").replace("+", "plus").replace("-", "minus")
            tool("capture_screenshot", {"max_width": 1600, "file_name": "fog_" + safe_name})
        print("fog:", name, g.get("frame_ms"), json.dumps(row["fog"].get("top_fog")), flush=True)

    def try_set(label, args):
        try:
            r = tool("set_weather", args)
            print("fog: set", label, "ok", json.dumps(r)[:300], flush=True)
            return True
        except Exception as e:  # noqa: BLE001
            print("fog: set", label, "REFUSED", str(e)[:300], flush=True)
            log.write(json.dumps({"shot": label, "refused": str(e)}) + "\n")
            return False

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            print("fog: FAILED", label, e, flush=True)
            log.write(json.dumps({"shot": label, "error": str(e)}) + "\n")

    try:
        print("fog:", tool("get_engine_info").get("adapter"), flush=True)
        h = sandbox.build_town(tool)
        street = ([0, h + 1.7, 0], [0, h + 1.7, -2000])
        air = ([0, h + 300, 0], [0, h + 250, -10000])

        def cam(pos, look):
            tool("set_camera", {"position": pos, "look_at": look})

        def time_at(hours):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})

        time_at(12.0)
        cam(*street)

        def s1():
            for d in (0.0, 0.05, 0.1, 0.2, 0.3, 0.5, 0.7, 0.9, 1.0):
                try_set(f"1_d{d}", {"preset": "fair", "fog_density": d, "fog_height": 50, "weather_seconds": 1000})
                shot(f"1_density_{d:.2f}", picture=d in (0.0, 0.1, 0.3, 0.5, 0.7, 1.0))
        safe("1", s1)

        def s2():
            for fh in (1, 5, 20, 100, 1000, 10000):
                try_set(f"2_h{fh}", {"preset": "fair", "fog_density": 1.0, "fog_height": fh, "weather_seconds": 1000})
                cam(*street)
                shot(f"2_d1_height{fh}_street")
                cam(*air)
                shot(f"2_d1_height{fh}_air300")
        safe("2", s2)

        def s3():
            cam(*street)
            for label, args in (("d1p5", {"fog_density": 1.5}), ("d2", {"fog_density": 2}), ("d5", {"fog_density": 5}),
                                ("d10", {"fog_density": 10}), ("dminus1", {"fog_density": -1}),
                                ("h0", {"fog_height": 0}), ("h20000", {"fog_height": 20000})):
                try_set("3_" + label, dict({"preset": "fog"}, **args))
                shot(f"3_{label}", picture=label in ("d2", "d10"))
        safe("3", s3)

        def s4():
            cam(*street)
            try_set("4_fogpreset", {"preset": "fog", "weather_seconds": 1000})
            shot("4_fog_preset_alone")
            try_set("4_field_only", {"fog_density": 1.0})
            shot("4_fog_preset_then_density1")
            try_set("4_preset_after", {"preset": "fog"})
            shot("4_density1_then_preset_again")
            try_set("4_overcast_d1", {"preset": "overcast", "fog_density": 1.0, "fog_height": 200})
            shot("4_overcast_density1_h200")
        safe("4", s4)

        def s5():
            combos = [
                ("haze10", {"preset": "fog", "fog_density": 1.0, "fog_height": 200, "haze": 10}),
                ("deck100", {"preset": "overcast", "fog_density": 1.0, "fog_height": 200, "cloud_base": 100,
                             "cloud_thickness": 2000}),
                ("snow", {"preset": "snow", "fog_density": 1.0, "fog_height": 200}),
                ("blizzard", {"preset": "blizzard", "fog_density": 1.0, "fog_height": 200}),
                ("rain", {"preset": "rain", "fog_density": 1.0, "fog_height": 200}),
                ("all", {"preset": "blizzard", "fog_density": 1.0, "fog_height": 10000, "haze": 10,
                         "cloud_base": 100, "cloud_thickness": 2000}),
            ]
            for hours, tn in ((12.0, "noon"), (19.7, "sunset")):
                time_at(hours)
                for name, args in combos:
                    try_set("5_" + name, dict(args, weather_seconds=1000))
                    cam(*street)
                    shot(f"5_{name}_{tn}_street")
        safe("5", s5)

        def s6():
            time_at(12.0)
            cam(*street)
            try_set("6_start", {"preset": "fair", "fog_density": 0.0, "fog_height": 100, "weather_seconds": 1000})
            time.sleep(2)
            try_set("6_blend", {"preset": "fog", "fog_density": 1.0, "fog_height": 100, "over_seconds": 10})
            for k in range(6):
                shot(f"6_blend_{k * 2:02d}s", settle=0.0 if k == 0 else 1.6)
                time.sleep(0.4)
            time_at(23.0)
            lx, lz = sandbox.lanterns()[3]
            cam([lx + 6, h + 1.7, lz + 10], [lx, h + 2.5, lz])
            for d in (0.3, 1.0):
                try_set(f"6_night_{d}", {"preset": "fog", "fog_density": d, "fog_height": 100, "weather_seconds": 1000})
                shot(f"6_night_lamp_{d:.1f}")
        safe("6", s6)

        print("fog: done", flush=True)
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
