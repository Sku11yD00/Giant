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
  R  realism (the owner's 12-18 video): rain, snow, blizzard close by day, at dusk and by a lamp at night;
     the sun seen through overcast; thin fair-weather cloud edges; puddles after rain at noon and sunset
  M  odd movement: jumps (frames at 0, 0.4, 0.9, 0.4, 0 m) in a blizzard and rain, a climb at 40 m/s
     through a deck, a 300 m/s flight, 5 km teleports, spins, straight up / down, under the ground,
     at the cloud base and top, 10,000 km out, and the weather changed every frame
  S  sounds and ground: every preset's rain, roof and wind beds, heights from under the ground to space,
     300 random weathers and teleports, ten minutes of thunder, bad values (no pictures; PROBLEM lines)
  O  fog: six densities (0 to 1) at noon, sunset and night by the lamps, thin (5 m) to tall (500 m)
     layers, from above it, looking up through it, with snow, walking into a bank
Shots to screenshots/ (sky_*), per-shot weather + GPU passes to sky_stress_out/frames.jsonl.

    python sky_stress_probe.py giant_editor.exe [sections] [--background]"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402

PRESETS = ["clear", "fair", "cloudy", "overcast", "rain", "storm", "thunderheads", "snow", "blizzard", "arctic", "fog", "sandstorm"]


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    # Editor options (--background; --backend null and the like take the word after them).
    options, letters, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCDEFGNTRMO")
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
        tool("set_weather", {"preset": "fair", "ground_level": round(float(h), 2)})  # (fog and clouds from the town's ground)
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
        if "R" in sections:
            lx, lz = sandbox.lanterns()[3]
            lamp = ([lx + 3, h + 1.7, lz + 5], [lx, h + 2.5, lz])
            close = ([0, h + 1.7, 0], [0, h + 2.2, -30])
            for preset in ("rain", "storm", "snow", "blizzard"):
                for hours, vname, view in ((12.0, "noon", close), (20.4, "dusk", close), (23.0, "lamp", lamp)):
                    def r(preset=preset, hours=hours, vname=vname, view=view):
                        tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                        time_at(hours)
                        cam(*view)
                        shot(f"R_{preset}_{vname}", settle=2.0)
                    safe(f"R_{preset}_{vname}", r)

            def r_sun():
                time_at(9.0)
                sun = (tool("get_time").get("sun") or {}).get("direction") or [0.3, 0.5, -0.8]
                for preset in ("overcast", "rain", "snow", "cloudy", "fog"):
                    tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                    cam([0, h + 1.7, 0], [sun[0] * 1000, h + 1.7 + sun[1] * 1000, sun[2] * 1000])
                    shot(f"R_sun_through_{preset}", settle=2.0)
            safe("R_sun", r_sun)

            def r_thin():
                time_at(15.0)
                tool("set_weather", {"preset": "fair", "weather_seconds": 1000})
                for k, yaw in enumerate((0, 60, 120, 180)):
                    import math
                    dx, dz = math.sin(math.radians(yaw)), -math.cos(math.radians(yaw))
                    cam([0, h + 1.7, 0], [dx * 3000, h + 900, dz * 3000])
                    shot(f"R_thin_cloud_{k}", settle=1.5)
                    shot(f"R_thin_cloud_{k}_later", settle=0.5)  # (half a second on: do the edges crawl?)
            safe("R_thin", r_thin)

            def r_puddles():
                for hours, name in ((12.0, "noon"), (19.7, "sunset"), (23.0, "night")):
                    time_at(hours)
                    tool("set_weather", {"preset": "rain", "wetness": 1.0, "weather_seconds": 1000})
                    cam([0, h + 1.7, 0], [0, h + 0.2, -40])
                    shot(f"R_puddles_raining_{name}", settle=2.0)
                    tool("set_weather", {"preset": "fair", "wetness": 0.8, "weather_seconds": 1000})
                    shot(f"R_puddles_after_{name}", settle=2.0)
                    cam([0, h + 1.7, 0], [0, h + 1.0, -400])
                    shot(f"R_puddles_far_{name}", settle=1.0)
            safe("R_puddles", r_puddles)

        if "M" in sections:
            def m_jump():
                time_at(12.0)
                for preset in ("blizzard", "rain"):
                    tool("set_weather", {"preset": preset, "wind_speed": 14, "weather_seconds": 1000})
                    for k, lift in enumerate((0.0, 0.4, 0.9, 0.4, 0.0)):
                        cam([0, h + 1.7 + lift, 0], [0, h + 1.7 + lift + 0.3, -30])
                        shot(f"M_jump_{preset}_{k}", settle=0.12)
            safe("M_jump", m_jump)

            def m_climb():
                tool("set_weather", {"preset": "overcast", "precipitation": 0.6, "weather_seconds": 1000})
                for k in range(16):
                    y = h + 2 + k * 160.0
                    cam([0, y, 0], [0, y + 20, -400])
                    shot(f"M_climb_{k:02d}", settle=0.25, picture=(k % 3 == 0))
            safe("M_climb", m_climb)

            def m_fly():
                tool("set_weather", {"preset": "snow", "weather_seconds": 1000})
                for k in range(10):
                    x = k * 5.0  # (300 m/s at 60 frames a second: shots are a few frames apart)
                    cam([x, h + 30, 0], [x + 500, h + 25, 0])
                    shot(f"M_fly_{k}", settle=0.05, picture=(k in (0, 5, 9)))
                for k, (x, z) in enumerate(((5000, 0), (-5000, 5000), (0, -5000), (0, 0))):
                    cam([x, h + 1.7, z], [x, h + 2, z - 30])
                    shot(f"M_teleport_{k}", settle=0.1)
            safe("M_fly", m_fly)

            def m_spin():
                import math
                tool("set_weather", {"preset": "blizzard", "weather_seconds": 1000})
                for k in range(8):
                    a = math.radians(k * 45.0)
                    cam([0, h + 1.7, 0], [math.sin(a) * 30, h + 1.7, -math.cos(a) * 30])
                    shot(f"M_spin_{k}", settle=0.05, picture=(k % 2 == 0))
                cam([0, h + 1.7, 0], [0.01, h + 100, 0])
                shot("M_straight_up_blizzard", settle=1.0)
                cam([0, h + 1.7, 0], [0.01, h - 100, 0])
                shot("M_straight_down_blizzard", settle=1.0)
                cam([0, h - 5, 0], [0, h - 4, -30])
                shot("M_under_ground", settle=1.0)
                w = tool("get_weather").get("shown") or tool("get_weather").get("weather") or {}
                base = float(w.get("cloud_base", 1500.0))
                thick = float(w.get("cloud_thickness", 1500.0))
                for name, y in (("cloud_base", base), ("cloud_top", base + thick)):
                    cam([0, h + y, 0], [0, h + y, -1000])
                    shot(f"M_at_{name}", settle=1.0)
                cam([1.0e7, h + 50, -1.0e7], [1.0e7, h + 50, -1.0e7 - 100])
                shot("M_far_out_10000km", settle=1.5)
                cam(*street)
            safe("M_spin", m_spin)

            def m_flip():
                cam([0, h + 1.7, 0], [0, h + 4, -30])
                for k, preset in enumerate(PRESETS * 2):
                    tool("set_weather", {"preset": preset, "over_seconds": 0.0})
                    shot(f"M_flip_{k:02d}_{preset}", settle=0.03, picture=False)
                tool("set_weather", {"preset": "rain", "over_seconds": 0.5})
                shot("M_flip_end", settle=1.0)
            safe("M_flip", m_flip)

        if "O" in sections:
            lx, lz = sandbox.lanterns()[3]
            lamp = ([lx + 6, h + 1.7, lz + 10], [lx, h + 2.5, lz])
            for density in (0.0, 0.15, 0.35, 0.6, 0.8, 1.0):
                for hours, name in ((12.0, "noon"), (19.7, "sunset"), (23.0, "night")):
                    def o(density=density, hours=hours, name=name):
                        time_at(hours)
                        tool("set_weather", {"preset": "fog", "fog_density": density, "weather_seconds": 1000})
                        views = (("street", street), ("lamp", lamp)) if name == "night" else (("street", street), ("air300", air))
                        for vname, (pos, look) in views:
                            cam(pos, look)
                            shot(f"O_{density:.2f}_{name}_{vname}", settle=1.5)
                    safe(f"O_{density}_{name}", o)
            time_at(12.0)
            for height in (5, 50, 500):
                def oh(height=height):
                    tool("set_weather", {"preset": "fog", "fog_density": 0.8, "fog_height": height, "weather_seconds": 1000})
                    cam(*street)
                    shot(f"O_height{height}_street", settle=1.5)
                    cam([0, h + 120, 0], [0, h + 60, -800])
                    shot(f"O_height{height}_above", settle=1.5)
                    cam([0, h + 1.7, 0], [0.01, h + 500, 0])
                    shot(f"O_height{height}_up", settle=1.5)
                safe(f"O_height{height}", oh)

            def o_snow():
                tool("set_weather", {"preset": "snow", "fog_density": 0.8, "weather_seconds": 1000})
                cam(*street)
                shot("O_snow_fog_street", settle=1.5)
                tool("set_weather", {"preset": "fog", "fog_density": 1.0, "fog_height": 30, "weather_seconds": 1000})
                for k, y in enumerate((150, 80, 40, 20, 5)):
                    cam([0, h + y, 200], [0, h + y * 0.8, -400])
                    shot(f"O_into_bank_{k}", settle=0.8)
            safe("O_snow", o_snow)

        if "S" in sections:
            # Sounds and the ground under the weather: no pictures, every reading checked.
            import math
            import random
            problems = []

            def heard(label):
                # (Commands are answered a frame each: the third reading is of frames after the last change,
                # however slow the frames are.)
                tool("get_audio")
                tool("get_audio")
                a = tool("get_audio")
                for key in ("rain_heard", "roof_heard", "wind_heard", "peak"):
                    v = a.get(key)
                    if not isinstance(v, (int, float)) or not math.isfinite(v) or v < 0.0 or v > 1.5:
                        problems.append(f"{label}: {key} = {v}")
                if a.get("peak", 0.0) > 0.99:
                    problems.append(f"{label}: the mix clips (peak {a.get('peak')})")
                if a.get("dropped", 0) or a.get("voices", 0) > 64 or a.get("thunders_waiting", 0) > 8:
                    problems.append(f"{label}: voices {a.get('voices')}, dropped {a.get('dropped')}, "
                                    f"thunder waiting {a.get('thunders_waiting')}")
                log.write(json.dumps({"shot": label, "audio": {k: a.get(k) for k in (
                    "rain_heard", "roof_heard", "wind_heard", "thunders", "thunders_waiting", "voices", "stolen",
                    "dropped", "peak")}}) + "\n")
                return a

            def s_presets():
                time_at(12.0)
                cam(*street)
                for preset in PRESETS:
                    tool("set_weather", {"preset": preset, "weather_seconds": 1000})
                    time.sleep(1.5)
                    a = heard(f"S_preset_{preset}")
                    f = tool("get_weather").get("falling") or {}
                    if (f.get("rain", 0.0) > 0.05) != (a.get("rain_heard", 0.0) > 0.0):
                        problems.append(f"S_preset_{preset}: rain falling {f.get('rain')} but heard {a.get('rain_heard')}")
            safe("S_presets", s_presets)

            def s_heights():
                tool("set_weather", {"preset": "storm", "weather_seconds": 1000})
                for y in (-5.0, 1.7, 300.0, 5000.0, 20000.0, 150000.0):
                    cam([0, h + y, 0], [0, h + y, -100])
                    time.sleep(1.5)
                    a = heard(f"S_height_{int(y)}")
                    if y >= 20000.0 and a.get("rain_heard", 0.0) > 0.0:
                        problems.append(f"S_height_{int(y)}: rain heard {a.get('rain_heard')} above the clouds")
                    if y >= 150000.0 and a.get("wind_heard", 0.0) > 0.01:
                        problems.append(f"S_height_{int(y)}: wind heard {a.get('wind_heard')} above the air")
            safe("S_heights", s_heights)

            def s_churn():
                rng = random.Random(7)
                for k in range(300):
                    args = {"preset": rng.choice(PRESETS), "weather_seconds": rng.uniform(0.0, 1e6),
                            "wind_speed": rng.choice((0.0, 3.0, 30.0, 200.0)),
                            "precipitation": rng.choice((0.0, 0.2, 1.0)), "temperature": rng.uniform(-30.0, 40.0)}
                    tool("set_weather", args)
                    x, z = rng.uniform(-5000, 5000), rng.uniform(-5000, 5000)
                    y = h + rng.choice((-3.0, 1.7, 1.7, 1.7, 40.0, 900.0, 12000.0))
                    cam([x, y, z], [x + 1, y, z - 30])
                    if k % 25 == 0:
                        heard(f"S_churn_{k:03d}")
                cam(*street)
                time.sleep(1.0)
                heard("S_churn_end")
            safe("S_churn", s_churn)

            def s_thunder():
                # Ten minutes of a thunderstorm in half-second steps of the weather's clock.
                cam(*street)
                before = tool("get_audio").get("thunders", 0)
                for k in range(1200):
                    tool("set_weather", {"preset": "thunderheads", "storms": 1.0, "weather_seconds": 5000.0 + k * 0.5})
                    if k % 100 == 0:
                        heard(f"S_thunder_{k:04d}")
                after = heard("S_thunder_end").get("thunders", 0)
                if after <= before:
                    problems.append(f"S_thunder: no thunder in ten minutes of storms ({before} -> {after})")
            safe("S_thunder", s_thunder)

            def s_bad():
                for bad in ({"wind_speed": -1e30}, {"precipitation": 1e30}, {"temperature": "hot"},
                            {"cloud_cover": None}, {"preset": "no such weather"}, {"weather_seconds": -5},
                            {"fog_density": 1e309}, {"storms": -3}, {"ground_level": 1e12}):
                    try:
                        tool("set_weather", dict({"preset": "rain"}, **bad) if "preset" not in bad else bad)
                    except Exception:  # noqa: BLE001 (refused: as it should be)
                        pass
                    heard("S_bad_" + next(iter(bad)))
                g = tool("get_weather").get("ground") or {}
                for key, v in g.items():
                    if isinstance(v, (int, float)) and not (0.0 <= v <= 1.0):
                        problems.append(f"S_bad: ground {key} = {v}")
            safe("S_bad", s_bad)

            for line in problems:
                print("sky_stress: PROBLEM", line, flush=True)
            print(f"sky_stress: S found {len(problems)} problems", flush=True)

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
