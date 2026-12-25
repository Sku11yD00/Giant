"""What each part of the water costs on the GPU: the sandbox's sea from five views in a fresh wind, the water
passes' time with one render setting after another turned off (each the mean of 12 readings).
    python water_cost.py <full path>\\giant_editor.exe [--muted]
Numbers: water_cost.txt; one picture a view and setting in screenshots/wc_<view>_<setting>.png."""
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
    editor = Editor(sys.argv[1], sys.argv[2:], "water_cost", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("water_cost.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("water_cost: " + text, flush=True)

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
            tool("set_weather", {"preset": "fair"})
            tool("set_weather", {"wind_speed": 18.0, "wind_direction_degrees": 270.0})
            wait(22.0)
            tool("set_render_settings", {"water_breakers": True, "water_shoaling": True})
            offs = [
                ("screen_ray", {"screen_space_reflections": False}),
                ("voxel_cone", {"reflections": False}),
                ("ray_and_cone", {"screen_space_reflections": False, "reflections": False}),
                ("glossy", {"glossy_reflections": False}),
                ("planar_water", {"planar_water": False}),
                ("planar_all", {"planar_reflections": False}),
                ("chop", {"water_chop": False}),
                ("ripples", {"water_ripples": False}),
                ("breakers", {"water_breakers": False}),
                ("breakers_shoaling", {"water_breakers": False, "water_shoaling": False}),
                ("wet_shores", {"wet_shores": False}),
                ("particles", {"particles": False}),
                ("clouds", {"clouds": False}),
            ]
            # (The parts of the shading itself: RenderSettings::water_parts_off's bits, from PR 595's builds on.)
            parts = [("obstacles", 1), ("made_up_waves", 2), ("chop_slopes", 4), ("shadows", 8), ("caustics", 16), ("own_colour", 32),
                     ("froth", 64), ("whitecaps", 128), ("sky_mirror", 256), ("lamps", 512), ("air", 1024), ("all_parts", 2047)]
            for name, eye, look in views:
                if name not in ("beach", "side", "top", "sea", "opendown"):
                    continue
                tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
                wait_scatter(editor, 3000)
                settle(editor, 6000)
                wait(3.0)
                on = gpu_ms()
                gpu = tool("get_engine_info").get("gpu", {})
                say(f"{name}: all on {on:.2f} ms; passes " + ", ".join(f"{p.get('name')} {p.get('ms', 0.0):.2f}" for p in gpu.get("passes", []) if p.get("ms", 0.0) >= 0.05))
                shot(f"wc_{name}_on")
                for tag, change in offs:
                    try:
                        tool("set_render_settings", change)
                        wait(1.2)
                        got = gpu_ms()
                        shot(f"wc_{name}_{tag}")
                        say(f"{name}: {tag} off: water {got.water:.2f} (saves {on.water - got.water:+.2f}), all passes {got.passes:.2f} (saves {on.passes - got.passes:+.2f})")
                    except Exception as error:
                        say(f"{name}: {tag} refused ({error!r})")
                    finally:
                        tool("set_render_settings", {k: True for k in change})
                        wait(0.6)
                for tag, bits in parts:
                    try:
                        tool("set_render_settings", {"water_parts_off": bits})
                        wait(1.2)
                        got = gpu_ms()
                        say(f"{name}: part {tag} off: water {got.water:.2f} (saves {on.water - got.water:+.2f}), all passes {got.passes:.2f} (saves {on.passes - got.passes:+.2f})")
                    except Exception as error:
                        say(f"{name}: part {tag} refused ({error!r})")
                        break
                    finally:
                        try:
                            tool("set_render_settings", {"water_parts_off": 0})
                        except Exception:
                            pass
                        wait(0.6)
                # (The voxels' reflection in water that has the mirrored view, by turns: PR 615 leaves it out.)
                pairs = []
                for turn in range(4):
                    try:
                        tool("set_render_settings", {"planar_water_cone": True})
                        wait(1.2)
                        with_cone = gpu_ms()
                        shot(f"wc_{name}_cone_in_{turn}")
                        tool("set_render_settings", {"planar_water_cone": False})
                        wait(1.2)
                        without = gpu_ms()
                        shot(f"wc_{name}_cone_out_{turn}")
                        pairs.append((with_cone.water, without.water))
                    except Exception as error:
                        say(f"{name}: planar_water_cone refused ({error!r})")
                        break
                if pairs:
                    say(f"{name}: cone by turns: with " + " ".join(f"{a:.2f}" for a, _ in pairs) + ", without " + " ".join(f"{b:.2f}" for _, b in pairs)
                        + f"; saves {sum(a - b for a, b in pairs) / len(pairs):+.2f}")
                again = gpu_ms()
                say(f"{name}: all on again {again:.2f} ms")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
