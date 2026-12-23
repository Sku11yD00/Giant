"""Pictures of the sea's breakers in the water sandbox for the comparison with real videos: a beach south of
the river's mouth, seen from the sand, from the side along a breaking wave, from above and from a height, each
as a run of frames a second apart (a wave comes in every six), with the breakers on and off, in a light wind
and a fresh one, and the low morning sun over the sea (its glitter path).
Run from the folder with water_sandbox.py:
    python ocean_shots.py <full path>\\giant_editor.exe [--muted]
Pictures: screenshots/oc_<view>_<wind>_<n>.png; cameras, the beach found and GPU times in oc_shots.txt."""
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
    editor = Editor(sys.argv[1], sys.argv[2:], "oc_shots", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("oc_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("oc_shots: " + text, flush=True)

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
            for wind_name, speed in (("light", 2.0), ("fresh", 18.0), ("gale", 32.0)):  # (the sea feels half the wind set: PC water_ocean12)
                try:
                    tool("set_weather", {"preset": "fair"})
                    tool("set_weather", {"wind_speed": speed, "wind_direction_degrees": 270.0})
                    # (The weather and then the chop ease into a new wind: whitecaps need it arrived, and seconds to lie.)
                    wait(22.0)
                    try:
                        w = tool('get_weather'); say(f"{wind_name}: wind now {w.get('wind')} shown {w.get('shown', {}).get('wind') if isinstance(w.get('shown'), dict) else None}")
                    except Exception as error:
                        say(f"{wind_name}: no weather read ({error!r})")
                except Exception as error:
                    say(f"{wind_name}: wind refused ({error!r})")
                tool("set_render_settings", {"water_breakers": True, "water_shoaling": True})
                for name, eye, look in views:
                    if wind_name == "gale" and not name.startswith("open") and name != "beach":
                        continue
                    tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                    tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
                    wait_scatter(editor, 3000)
                    settle(editor, 6000)
                    wait(3.0)
                    frames = 4 if name in ("beach", "side") else 2
                    for n in range(frames):
                        shot(f"oc_{name}_{wind_name}_{n}")
                        wait(0.75)
                    on = gpu_ms()
                    stats = tool("get_engine_info").get("last_frame", {})
                    say(f"oc_{name}_{wind_name}: GPU {on:.2f} ms, eye {[round(v, 1) for v in eye]} look {[round(v, 1) for v in look]}")
                    try:
                        surf = tool("get_water_falls").get("surf")
                        if surf is not None:
                            say(f"oc_{name}_{wind_name}: surf spray {surf}, particles alive {tool('get_engine_info').get('particles', {})}")
                    except Exception as error:  # an older build
                        say(f"oc_{name}_{wind_name}: no surf stats ({error})")
                    # The wind's chop off: the same view on the swell alone.
                    try:
                        tool("set_render_settings", {"water_chop": False})
                        wait(1.0)
                        shot(f"oc_{name}_{wind_name}_nochop")
                        without = gpu_ms()
                        tool("set_render_settings", {"water_chop": True})
                        say(f"oc_{name}_{wind_name}: GPU chop off {without:.2f} ms (on {on:.2f}); last frame {stats.get('sky', {}).get('water_chop')}")
                    except Exception as error:  # an older build
                        say(f"oc_{name}_{wind_name}: no chop setting ({error})")
                    if name in ("beach", "side", "top") and wind_name != "gale":
                        tool("set_render_settings", {"water_breakers": False})
                        wait(1.5)
                        shot(f"oc_{name}_{wind_name}_off")
                        off = gpu_ms()
                        tool("set_render_settings", {"water_breakers": False, "water_shoaling": False})
                        wait(1.5)
                        if name == "beach":
                            shot(f"oc_{name}_{wind_name}_offboth")
                        both = gpu_ms()
                        tool("set_render_settings", {"water_breakers": True, "water_shoaling": True})
                        say(f"oc_{name}_{wind_name}: GPU breakers off {off:.2f} ms, shoaling off too {both:.2f} ms (on {on:.2f})")
            # The low morning sun over the sea, from the sand and from a height.
            best = None
            for tenth in range(40, 110):
                tool("set_time", {"on": True, "hours": tenth / 10.0, "speed": 0})
                got = tool("get_time")["sun"]
                off = abs(got["elevation_degrees"] - 7.0)
                if best is None or off < best[0]:
                    best = (off, tenth / 10.0, got)
            tool("set_time", {"on": True, "hours": best[1], "speed": 0})
            d = best[2]["direction"]
            say(f"morning: hours {best[1]}, sun {best[2]}")
            for tag, up in (("sand", 1.7), ("high", 9.0)):
                eye = [wx - 6.0, max(ground, level) + up, wz]
                look = [eye[0] + 300.0 * d[0], eye[1] - 0.05 * 300.0, eye[2] + 300.0 * d[2]]
                tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                wait_scatter(editor, 3000)
                settle(editor, 6000)
                wait(4.0)
                for n in range(2):
                    shot(f"oc_sun{tag}_{n}")
                    wait(1.5)
                say(f"oc_sun{tag}: GPU {gpu_ms():.2f} ms, eye {[round(v, 1) for v in eye]} look {[round(v, 1) for v in look]}")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
