#!/usr/bin/env python3
"""Sky and weather stress probe (thread "Stress test sky and weather", 12-17): tries to break the sky,
clouds, storms, fog, rain and snow. Sections (each can be run alone: python sky_stress_probe.py exe A C):
  A  every preset x 5 hours (dawn, noon, sunset, twilight, night), street + 300 m views
  B  camera altitudes 2 m .. 150 km over cloudy / overcast / thunderheads (horizon and straight down)
  C  a 1000x giantess (1.8 km) poking out of a low deck: cloud shadow on her upper body, from above + beside
  D  blends: fair -> rain over 20 s (cloud_scale + cover cross 0.81), shots every 2 s; sleet 0.4 / 0.6 C close up
  E  extremes: wind 200, haze 0 / 10, fog 1 @ 1 m / 10000 m, scale 0.25 / 4, base 100 + 10 km thick, steps 8 / 256
  F  thunderstorm costs: 15 km off, under the base, inside the tower, above the anvil, from 20 km over a deck
  G  polar summer midnight, moonless night storm, rain from 20 km up
  N  night: every preset at 23:00 and 02:00 on a full moon and a new one (street, 300 m, a lamp close up,
     looking up), plus lightning in rain and a blizzard by the lamps; the moon's light and phase per shot
  T  dawn and dusk: eight weathers through twilight, sunrise, early morning, late afternoon, sunset and dusk
     (45 N at midsummer: the sun rises about 4:15 and sets about 19:45), street + 300 m views
Shots to screenshots/ (sky_*), per-shot weather + GPU passes to sky_stress_out/frames.jsonl.

    python sky_stress_probe.py giant_editor.exe [sections] [--background]"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402

PRESETS = ["clear", "fair", "cloudy", "overcast", "rain", "storm", "thunderheads", "snow", "blizzard", "fog"]


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options = [a for a in sys.argv[2:] if a.startswith("--")]  # editor options (--background)
    sections = set("".join(a for a in sys.argv[2:] if not a.startswith("--")).upper()) or set("ABCDEFGNT")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "sky_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "sky_stress_probe", timeout=3600, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "frames.jsonl"), "a", encoding="utf-8")

    def shot(name, settle=2.0, picture=True):
        time.sleep(settle)
        g = tool("get_engine_info").get("gpu", {})
        try:
            w = tool("get_weather")
        except Exception as e:  # noqa: BLE001
            w = {"error": str(e)}
        row = {"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes"),
               "shown": w.get("shown"), "falling": w.get("falling"), "ground": w.get("ground"),
               "sky": w.get("last_frame") or w.get("sky")}
        log.write(json.dumps(row) + "\n")
        log.flush()
        if picture:
            # (File names take letters, digits, - and _ only.)
            safe_name = name.replace(".", "p").replace("+", "plus").replace("-", "minus")
            tool("capture_screenshot", {"max_width": 1600, "file_name": "sky_" + safe_name})
        print("sky_stress:", name, g.get("frame_ms"), flush=True)

    def cam(pos, look):
        tool("set_camera", {"position": pos, "look_at": look})

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            print("sky_stress: FAILED", label, e, flush=True)
            log.write(json.dumps({"shot": label, "error": str(e)}) + "\n")

    try:
        print("sky_stress:", tool("get_engine_info").get("adapter"), flush=True)
        h = sandbox.build_town(tool)
        street = ([0, h + 1.7, 0], [0, h + 120, -2000])
        air = ([0, h + 300, 0], [0, h + 250, -10000])

        def time_at(hours, lat=45, day=172):
            tool("set_time", {"on": True, "hours": hours, "day": day, "latitude": lat, "speed": 0})

        if "A" in sections:
            for preset in PRESETS:
                for hours in (5.0, 12.0, 19.8, 21.2, 1.0):
                    def a(preset=preset, hours=hours):
                        tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                        time_at(hours)
                        for vname, (pos, look) in (("street", street), ("air300", air)):
                            cam(pos, look)
                            shot(f"A_{preset}_{hours:04.1f}_{vname}", settle=1.5)
                    safe(f"A_{preset}_{hours}", a)

        if "B" in sections:
            time_at(13.0)
            for preset in ("cloudy", "overcast", "thunderheads"):
                tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                for alt in (2, 300, 1700, 3800, 10000, 20000, 45000, 70000, 150000):
                    def b(alt=alt, preset=preset):
                        cam([0, h + alt, 0], [0, h + alt * 0.65, -max(alt, 200) * 2.5])
                        shot(f"B_{preset}_{alt}_horizon", settle=1.5)
                        if alt >= 1700:
                            cam([0, h + alt, 0], [1, 0, 2])
                            shot(f"B_{preset}_{alt}_down", settle=1.5)
                    safe(f"B_{preset}_{alt}", b)

        if "C" in sections:
            def c():
                her, _body, notes = sandbox.place_characters(tool, h, None, None, out)
                for n in notes:
                    print("sky_stress: note:", n)
                time_at(14.0)
                tool("set_weather", {"preset": "overcast", "weather_seconds": 1000})
                tool("set_weather", {"cloud_base": 300, "cloud_thickness": 900})
                try:
                    tool("simulate", {"on": True})
                except Exception as e:  # noqa: BLE001
                    print("sky_stress: simulate", e)
                tool("grow", {"id": her, "size": 1000, "seconds": 0})
                time.sleep(4)
                hx, hz = sandbox.HER_START
                cam([hx + 1400, h + 1900, hz - 1400], [hx, h + 1500, hz])
                shot("C_giant_above_deck", settle=3)
                cam([hx + 900, h + 1500, hz - 900], [hx, h + 1450, hz])
                shot("C_giant_side_upper", settle=2)
                tool("set_weather", {"cloud_cover": 0.0})
                shot("C_giant_side_upper_nocloud", settle=3)
                tool("set_weather", {"preset": "overcast", "cloud_base": 300, "cloud_thickness": 900})
                cam([hx + 120, h + 1.7, hz - 150], [hx, h + 900, hz])
                shot("C_giant_street_up", settle=3)
                tool("simulate", {"on": False})
                tool("set_entity", {"id": her, "visible": False})
            safe("C", c)

        if "D" in sections:
            def d():
                time_at(12.0)
                tool("set_weather", {"preset": "fair", "weather_seconds": 1000})
                cam(*air)
                time.sleep(3)
                tool("set_weather", {"preset": "rain", "over_seconds": 20})
                for k in range(11):
                    shot(f"D_blend_{k * 2:02d}s", settle=0.0 if k == 0 else 1.6)
                    time.sleep(0.4)
                cam(*street)
                for temp in (-2.0, 0.4, 0.6, 3.0):
                    tool("set_weather", {"preset": "rain", "temperature": temp, "weather_seconds": 1000})
                    cam([0, h + 1.7, 0], [0, h + 4, -40])
                    shot(f"D_sleet_{temp:+.1f}", settle=2)
            safe("D", d)

        if "E" in sections:
            extremes = [
                ("wind200_rain", {"preset": "rain", "wind_speed": 200}),
                ("wind200_storm", {"preset": "storm", "wind_speed": 200}),
                ("wind200_blizzard", {"preset": "blizzard", "wind_speed": 200}),
                ("haze0", {"preset": "fair", "haze": 0}),
                ("haze10", {"preset": "fair", "haze": 10}),
                ("fog1_h1", {"preset": "fair", "fog_density": 1, "fog_height": 1}),
                ("fog1_h10000", {"preset": "fair", "fog_density": 1, "fog_height": 10000}),
                ("fog1_h1_snow", {"preset": "snow", "fog_density": 1, "fog_height": 1}),
                ("scale025", {"preset": "cloudy", "cloud_scale": 0.25}),
                ("scale4", {"preset": "cloudy", "cloud_scale": 4}),
                ("base100_thick10k", {"preset": "overcast", "cloud_base": 100, "cloud_thickness": 10000}),
                ("base10k_thick10k", {"preset": "cloudy", "cloud_base": 10000, "cloud_thickness": 10000}),
                ("cover081", {"preset": "cloudy", "cloud_cover": 0.80}),
                ("cover082", {"preset": "cloudy", "cloud_cover": 0.82}),
            ]
            for hours in (12.0, 19.8):
                time_at(hours)
                for name, args in extremes:
                    def e(name=name, args=args, hours=hours):
                        tool("set_weather", dict(args, weather_seconds=1000))
                        cam(*street)
                        shot(f"E_{name}_{hours:04.1f}_street", settle=1.5)
                        cam(*air)
                        shot(f"E_{name}_{hours:04.1f}_air300", settle=1.5)
                    safe(f"E_{name}", e)
            time_at(12.0)
            tool("set_weather", {"preset": "cloudy", "weather_seconds": 1000})
            for steps in (8, 48, 128, 256):
                def st(steps=steps):
                    tool("set_render_settings", {"cloud_steps": steps})
                    cam(*air)
                    shot(f"E_steps{steps}_air300", settle=2)
                    cam([0, h + 1700, 0], [0, h + 1600, -10000])
                    shot(f"E_steps{steps}_inside", settle=2)
                safe(f"E_steps{steps}", st)
            tool("set_render_settings", {"cloud_steps": 48})

        if "F" in sections:
            def f():
                time_at(15.0)
                tool("set_weather", {"preset": "thunderheads", "weather_seconds": 1000})
                storms = tool("get_weather").get("storms") or []
                print("sky_stress: storms", json.dumps(storms[:3]))
                if not storms:
                    return
                c = max(storms, key=lambda s: s["strength"])
                x, z, r = c["x"], c["z"], c["radius"]
                views = {
                    "15km": ([x + 15000, h + 2, z], [x, h + 4000, z]),
                    "under_base": ([x + r * 0.3, h + 2, z], [x + r * 2, h + 600, z]),
                    "inside_tower": ([x, 5000, z], [x + 5000, 5000, z]),
                    "above_anvil": ([x + 3000, c["top"] + 3000, z], [x - 20000, c["top"] - 2000, z]),
                }
                for name, (pos, look) in views.items():
                    cam(pos, look)
                    shot(f"F_{name}", settle=2.5)
                tool("set_weather", {"preset": "overcast", "storms": 1, "cloud_base": 1500, "weather_seconds": 1000})
                cam([x + 25000, 20000, z], [x, 6000, z])
                shot("F_20km_over_deck_storms", settle=2.5)
                tool("set_weather", {"preset": "storm", "weather_seconds": 1000})
                time_at(23.0)
                cam(*street)
                for k in range(6):
                    shot(f"F_night_storm_{k}", settle=1.0)
            safe("F", f)

        if "G" in sections:
            def g():
                tool("set_weather", {"preset": "fair", "weather_seconds": 1000})
                tool("set_time", {"on": True, "hours": 0.0, "day": 172, "latitude": 80, "speed": 0})
                cam(*street)
                shot("G_polar_midnight_street", settle=2)
                cam([0, h + 1.7, 0], [0, h + 60, 2000])
                shot("G_polar_midnight_south", settle=2)
                tool("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "speed": 0})
                tool("set_weather", {"preset": "rain", "weather_seconds": 1000})
                cam([0, 20000, 0], [0, 15000, -30000])
                shot("G_rain_20km", settle=2)
                tool("set_weather", {"preset": "snow", "weather_seconds": 1000})
                shot("G_snow_20km", settle=2)
                cam([0, h + 1.7, 0], [0, h + 1.2, -30])
                tool("set_weather", {"preset": "rain", "weather_seconds": 1000})
                shot("G_rain_close", settle=2)
                tool("set_weather", {"preset": "blizzard", "weather_seconds": 1000})
                shot("G_blizzard_close", settle=2)
                # Moving fast through the 4096 m wrap in a gale with blown snow (GPU ms; pops need eyes).
                tool("set_weather", {"preset": "blizzard", "temperature": -15, "wind_speed": 25})
                for k in range(8):
                    cam([4090.0 + k * 2.0, h + 1.7, 0], [4090.0 + k * 2.0, h + 1.0, -60])
                    shot(f"G_wrap_{k}", settle=0.6, picture=(k in (2, 3, 4)))
            safe("G", g)
        if "T" in sections:
            for preset in ("clear", "fair", "cloudy", "overcast", "rain", "fog", "snow", "storm"):
                for hours in (3.6, 4.25, 5.0, 6.0, 18.5, 19.4, 19.8, 20.4):
                    def t(preset=preset, hours=hours):
                        tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                        time_at(hours)
                        for vname, (pos, look) in (("street", street), ("air300", air)):
                            cam(pos, look)
                            shot(f"T_{preset}_{hours:05.2f}_{vname}", settle=1.5)
                    safe(f"T_{preset}_{hours}", t)

        if "N" in sections:
            lx, lz = sandbox.lanterns()[3]
            lamp = ([0, h + 1.7, lz + 6], [lx, h + 3.0, lz])
            up = ([0, h + 1.7, 0], [0, h + 2000, -300])
            for day in (168, 183):  # (a full moon, a new one)
                for preset in PRESETS:
                    for hours in (23.0, 2.0):
                        def n(preset=preset, hours=hours, day=day):
                            tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                            time_at(hours, day=day)
                            try:
                                # (get_time has the moon; get_lighting is the scene's authored lighting)
                                l = tool("get_time")
                                log.write(json.dumps({"shot": f"N_{preset}_{hours}_d{day}_time", "time": l}) + "\n")
                            except Exception:  # noqa: BLE001
                                pass
                            views = (("street", street), ("air300", air), ("lamp", lamp), ("up", up))
                            for vname, (pos, look) in views:
                                if hours == 2.0 and vname in ("lamp", "up"):
                                    continue
                                cam(pos, look)
                                shot(f"N_{preset}_{hours:04.1f}_d{day}_{vname}", settle=1.5)
                        safe(f"N_{preset}_{hours}_{day}", n)
            def n2():
                time_at(23.0)
                tool("set_weather", {"preset": "storm", "weather_seconds": 1000})
                cam(*lamp)
                for k in range(4):
                    shot(f"N_lightning_lamp_{k}", settle=0.7)
            safe("N lightning", n2)
        print("sky_stress: done", flush=True)
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
