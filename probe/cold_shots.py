"""Pictures of the sea in the cold: open, scattered floes, half frozen, the arctic, closed; from the beach, the
waterline, a boat, a cliff and 70 m up, with the water's GPU time; then the extreme-cold switch thrown.
Run as ocean_shots.py. Pictures: screenshots/co_<view>_<case>.png; notes in co_shots.txt."""
import math
import os
import sys
import tempfile
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
import water_sandbox as ws
from gate_common import Editor
from n2_gate import settle, set_resolution
from valley_gate import wait_scatter


class Both(float):
    """A frame's GPU time, printing with the water passes' share."""
    def __new__(cls, frame, water, passes=0.0, least=0.0, most=0.0):
        v = super().__new__(cls, frame)
        v.water = water
        v.passes = passes
        v.least = least
        v.most = most
        return v

    def __format__(self, spec):
        return (f"{float(self):{spec}} (water {self.water:{spec}}, all passes {self.passes:{spec}}, "
                f"frame {self.least:{spec}}-{self.most:{spec}})")


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "co_shots", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("co_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("co_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def gpu_ms():
        # (The frame's and the water passes' GPU time, each the mean of 12 readings over a second and a half.)
        # (Also every pass summed, and the least and most frame read: the frame's own number spans from the
        # first upload to the frame's end, and read a steady 8.2 ms with the chop's uploads, PC water_ocean8.)
        frame, water, passes, least, most = 0.0, 0.0, 0.0, 1e9, 0.0
        for _ in range(12):
            gpu = tool("get_engine_info").get("gpu", {})
            ms = gpu.get("frame_ms", 0.0)
            frame += ms
            least, most = min(least, ms), max(most, ms)
            water += sum(p.get("ms", 0.0) for p in gpu.get("passes", []) if "water" in p.get("name", "").lower())
            passes += sum(p.get("ms", 0.0) for p in gpu.get("passes", []))
            editor.hover(4)
        return Both(frame / 12.0, water / 12.0, passes / 12.0, least, most)

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(5)

    try:
        set_resolution(editor, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            places = water.places(falls)
            ws.open_views(tool, places)
            ws.begin(tool, ws.key_plan())
            tool("ui_set_values", {"values": {"keys_shown": False}})
            show = ws.Show(editor, places, water.boulders())
            show.go(6)
            tool("play", {"on": False})
            level = ws.SEA_LEVEL
            # The beach: along lines running east at a few places south of the mouth, where the ground goes
            # under the sea's level and how fast it falls from there; the gentlest 1 in 8 to 1 in 40 wins.
            base = places[6][0]
            best = None
            for dz in (0.0, -40.0, -80.0, -120.0, 40.0, 80.0):
                z = base[2] + dz
                xs = [base[0] - 60.0 + k * 2.0 for k in range(200)]
                heights = tool("get_terrain", {"points": [[x, z] for x in xs]})["heights"]
                edge = next((k for k in range(1, len(xs)) if heights[k] is not None and heights[k - 1] is not None and
                             heights[k - 1] >= level > heights[k]), None)
                if edge is None:
                    continue
                far = min(edge + 20, len(xs) - 1)  # 40 m out
                if heights[far] is None:
                    continue
                slope = (level - heights[far]) / (xs[far] - xs[edge])
                say(f"beach at z {z:.0f}: waterline x {xs[edge]:.0f}, falls {slope:.3f} a metre over 40 m "
                    f"(depth 10 m out {level - (heights[edge + 5] or 0):.2f}, 20 m {level - (heights[edge + 10] or 0):.2f}, 40 m {level - heights[far]:.2f})")
                score = abs(math.log(max(slope, 1e-4) / 0.05))
                if best is None or score < best[0]:
                    best = (score, xs[edge], z, slope)
            if best is None:
                say("FAILED: no beach found")
                editor.kill()
                return
            _, wx, wz, slope = best
            say(f"beach chosen: waterline ({wx:.0f}, {wz:.0f}), slope {slope:.3f}")
            out = min(1.2 / max(slope, 0.01), 60.0)  # metres out to about where a wave breaks
            ground = tool("get_terrain", {"points": [[wx - 6.0, wz]]})["heights"][0] or level
            # The way out to sea here (down the bed's slope) and the way along the shore: the coast bends, and
            # views laid along the map's axes looked at the land (PC water_ocean2).
            g = tool("get_terrain", {"points": [[wx + 6.0, wz], [wx - 6.0, wz], [wx, wz + 6.0], [wx, wz - 6.0]]})["heights"]
            g = [level if h is None else h for h in g]
            sx, sz = g[1] - g[0], g[3] - g[2]
            n = math.hypot(sx, sz) or 1.0
            sx, sz = sx / n, sz / n
            tx, tz = -sz, sx

            def at(sea, along, up):
                return [wx + sea * sx + along * tx, level + up, wz + sea * sz + along * tz]

            back = tool("get_terrain", {"points": [at(-14.0, 0.0, 0.0)[0::2]]})["heights"][0] or level
            views = [
                ("beach", at(-14.0, 0.0, max(back - level, 0.0) + 2.0), at(40.0, 6.0, -2.0)),
                # (Standing in the surf looking along the waves: their profile, the fold if there is one.)
                ("side", at(0.8 * out, -10.0, 0.9), at(0.8 * out, 30.0, 0.3)),
                ("sidein", at(0.45 * out, -8.0, 1.1), at(0.6 * out, 30.0, 0.2)),
                ("top", at(0.5 * out, -1.0, 24.0), at(0.5 * out + 0.5, 0.0, 0.0)),
                # (A gull's view down the surf from over the water.)
                ("over", at(1.3 * out, -40.0, 9.0), at(0.5 * out, 15.0, 0.0)),
                ("sea", at(2.2 * out, -5.0, 2.5), at(0.0, 10.0, 0.0)),
                # (Open water: out past the surf looking along the coast and out to sea, at head height in a
                # boat and from a cliff's height.)
                ("open", at(6.0 * out, 0.0, 1.8), at(14.0 * out, 60.0, 0.0)),
                ("openhigh", at(6.0 * out, 0.0, 12.0), at(20.0 * out, 40.0, 0.0)),
                ("opendown", at(6.0 * out, 0.0, 3.0), at(6.0 * out + 3.0, 2.0, 0.0)),
            ]
            tool("set_time", {"on": True, "hours": 12.5, "speed": 0})
            views.append(("shore", at(-5.0, -3.0, max(back - level, 0.0) * 0.4 + 1.6), at(4.0, 5.0, 0.0)))
            views.append(("high", at(3.0 * out, 0.0, 70.0), at(12.0 * out, 30.0, 0.0)))
            cases = [("open", {"preset": "clear", "sea_ice": 0, "ice": 0, "snow_cover": 0}),
                     ("scatter", {"preset": "clear", "temperature": -12, "sea_ice": 0.25, "ice": 1, "snow_cover": 1}),
                     ("half", {"preset": "arctic", "sea_ice": 0.5}),
                     ("arctic", {"preset": "arctic", "sea_ice": 0.8, "ice": 1, "snow_cover": 1}),
                     ("closed", {"preset": "arctic", "wind_speed": 2, "sea_ice": 1})]
            for case, weather in cases:
                tool("set_weather", {"extreme_cold": 0, **weather})
                wait(12.0)
                say(f"{case}: {tool('get_weather')['ground']}, drawn {tool('get_render_settings')['last_frame']['sky'].get('water_sea_ice')}")
                for name, eye, look in views:
                    if name not in ("beach", "shore", "open", "openhigh", "opendown", "high", "top"):
                        continue
                    tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                    wait_scatter(editor, 3000)
                    settle(editor, 6000)
                    wait(1.5)
                    shot(f"co_{name}_{case}")
                    say(f"co_{name}_{case}: GPU {gpu_ms():.2f} ms")
            # The low sun over the floes, and the switch thrown on a rainy day: the same view as it freezes.
            tool("set_time", {"on": True, "hours": 7.5, "speed": 0})
            tool("set_weather", {"preset": "arctic", "sea_ice": 0.6})
            name, eye, look = next(v for v in views if v[0] == "openhigh")
            tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
            wait(8.0)
            shot("co_openhigh_lowsun")
            tool("set_time", {"on": True, "hours": 12.5, "speed": 0})
            tool("set_weather", {"preset": "rain", "wind_speed": 3, "sea_ice": 0, "ice": 0, "snow_cover": 0})
            wait(6.0)
            tool("set_weather", {"extreme_cold": 1, "over_seconds": 5})
            for n in range(5):
                shot(f"co_switch_{n}")
                say(f"switch {n}: {tool('get_weather')['ground']}")
                wait(28.0)
            tool("set_weather", {"extreme_cold": 0})
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
