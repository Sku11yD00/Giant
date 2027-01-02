"""The water pieces after PR 753, each with a before and after or a close look, and what it costs: PC_ONLY=<names> of
under, splash, wet, stripe, float, plants, fish, tides, giants, rain. Run as place_shots.py. Pictures: screenshots/pc_<piece>_<what>.png; notes
in pc_shots.txt."""
import json
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
from gate_common import Editor
from n2_gate import set_resolution

WIDE = int(os.environ.get("PC_WIDE", 1920))
QUICK = float(os.environ.get("PC_QUICK", 1.0))  # (waits times this: to try the script out)
PIECES = os.environ.get("PC_ONLY", "under splash wet float plants fish tides giants").split()


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "pc_shots", timeout=1800)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("pc_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("pc_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": "pc_" + name}})

    def wait(seconds):
        hold = time.monotonic()
        while True:
            editor.hover(2)
            if time.monotonic() - hold >= seconds * QUICK:
                return

    def look(eye, at):
        tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in at]})

    def cost(tag, count=10):
        water = frame = 0.0
        for _ in range(count):
            gpu = tool("get_engine_info").get("gpu", {})
            frame += gpu.get("frame_ms", 0.0) / count
            water += sum(p.get("ms", 0.0) for p in gpu.get("passes", []) if "water" in p.get("name", "").lower()) / count
            editor.hover(2)
        say(f"{tag}: gpu frame {frame:.2f} ms, water {water:.2f} ms")

    def passes(tag, count=24):
        """The passes drops, prints and patches are drawn in: the middle and the worst of some frames."""
        seen, frames = {}, []
        for _ in range(count):
            gpu = tool("get_engine_info").get("gpu", {})
            frames.append(gpu.get("frame_ms", 0.0))
            for q in gpu.get("passes", []):
                if any(w in q.get("name", "").lower() for w in ("water", "particle", "shading")):
                    seen.setdefault(q["name"], []).append(q.get("ms", 0.0))
            editor.hover(1)
        say(f"{tag}: gpu frame middle {sorted(frames)[count // 2]:.2f}, worst {max(frames):.2f} ms; " +
            ", ".join(f"{n} {sorted(v)[len(v) // 2]:.3f} (worst {max(v):.3f})" for n, v in seen.items()))

    def frame_ms(count):
        took = []
        for _ in range(count):
            took.append(tool("get_engine_info").get("gpu", {}).get("frame_ms", 0.0))
            editor.hover(2)
        return sorted(took)[len(took) // 2]

    def land(amplitude=1.0, size=220.0):
        tool("new_scene")
        tool("create_terrain", {"from": [-512, -512], "to": [500, 500], "hills": {"amplitude": amplitude, "size": size}})
        tool("set_terrain_layers", {"layers": [{"base_color": [0.10, 0.16, 0.05], "roughness": 0.95},
                                               {"base_color": [0.28, 0.24, 0.18], "roughness": 0.9, "min_slope": 24, "max_slope": 90}]})
        tool("set_weather", {"preset": "fair"})
        tool("set_time", {"on": True, "hours": 14.0, "speed": 0})

    def place(name, preset, x=0.0, z=0.0, **more):
        put = tool("place_water", {"name": name, "preset": preset, "x": x, "z": z, **more})
        wait(3.0)
        return put

    def crate(name, at, size, mass):
        return tool("create_entity", {"shape": "cube", "name": name, "position": at, "scale": size, "body": "dynamic", "mass": mass,
                                      "base_color": [0.45, 0.30, 0.16], "roughness": 0.8})["id"]

    def attempt(name, run):
        """One piece's pictures; what one refuses is told and the rest goes on."""
        if name not in PIECES:
            return
        begun = time.monotonic()
        try:
            run()
        except Exception as error:  # noqa: BLE001
            say(f"{name}: STOPPED {error!r}")
        for name_, args in (("play", {"on": False}), ("simulate", {"on": False})):
            try:
                tool(name_, args)
            except Exception:  # noqa: BLE001
                pass
        say(f"{name}: {time.monotonic() - begun:.0f} s")

    def under():
        land()
        lake = place("lake", "mountain_lake")
        lv = lake["level"]
        sun = [30.0, lv + 4.0, 20.0]
        for tag, y, at in (("sun", lv - 2.5, sun), ("along", lv - 1.8, [20.0, lv - 2.4, 0.0]), ("half", lv, [20.0, lv + 0.3, 3.0]), ("half_down", lv + 0.02, [6.0, lv - 1.2, 2.0])):
            look([0.0, y, 0.0], at)
            wait(1.5)
            shot(f"under_{tag}")
            cost(f"under {tag}")
            # Each part off and on by turns, the same view: what it costs, and what it looked like without.
            part = "water_line" if tag.startswith("half") else None
            for name in ([part] if part else ["water_shafts", "water_specks"]):
                on, off = [], []
                for k in range(4):
                    for value, into in ((0.0, off), (1.0, on)):
                        tool("set_render_settings", {name: value})
                        wait(0.4)
                        if k == 0 and value == 0.0:
                            shot(f"under_{tag}_no_{name}")
                        into.append(frame_ms(16))
                say(f"under {tag}, {name}: on {sum(on) / 4:.2f} ms, off {sum(off) / 4:.2f} ms, runs {[round(v, 2) for v in on + off]}")
        tool("simulate", {"on": True})
        look([4.0, lv - 1.2, 4.0], [0.0, lv - 1.0, 0.0])
        crate("falls", [0.0, lv + 5.0, 0.0], [0.6, 0.6, 0.6], 400.0)
        for k in range(4):
            wait(0.5)
            shot(f"under_bubbles_{k}")
        cost("under bubbles")

    def splash():
        land()
        lake = place("lake", "mountain_lake")
        lv = lake["level"]
        tool("simulate", {"on": True})
        for tag, size, mass, back in (("small", 0.3, 20.0, 3.0), ("crate", 0.8, 300.0, 5.0), ("great", 5.0, 60000.0, 24.0)):
            look([0.0, lv + 0.3 * back, back], [0.0, lv + 0.1 * back, 0.0])
            wait(0.5)
            passes(f"splash {tag} before")
            crate(tag, [0.0, lv + 3.0 * size ** 0.5 + 0.5 * size, 0.0], [size, size, size], mass)
            for k in range(14):
                editor.hover(3)
                shot(f"splash_{tag}_{k}")
            wait(2.0)
            # Once more with no pictures taken: what the splash itself costs while it is in the air.
            crate(tag, [0.0, lv + 3.0 * size ** 0.5 + 0.5 * size, 1.2 * size], [size, size, size], mass)
            passes(f"splash {tag}", 90)
            wait(2.0)
            tool("delete_entities", {"ids": [e["id"] for e in tool("list_entities").get("entities", []) if e.get("name") == tag]})

    def wet():
        land()
        pond = place("pond", "calm_pond")
        lv = pond["level"]
        # A concrete path from behind the pond's bank on: no pressed prints there, only the wet ones.
        ground = [lv if h is None else h for h in tool("get_terrain", {"points": [[0.0, z] for z in (16.0, 20.0, 24.0, 28.0, 32.0)]})["heights"]]
        say(f"wet: level {lv:.2f}, ground {[round(g, 2) for g in ground]}")
        tool("create_entity", {"shape": "cube", "name": "path", "position": [0.0, max(ground) - 0.45, 24.0], "scale": [5.0, 1.0, 14.0],
                               "base_color": [0.42, 0.40, 0.37], "roughness": 0.9})
        look([0.0, lv + 1.5, 6.0], [0.0, lv + 1.0, 12.0])
        wait(0.5)
        tool("play", {"on": True})
        wait(1.0)
        passes("wet, in the water")
        tool("set_player_input", {"forward": 0.5, "yaw": 180.0, "pitch": -10.0})
        for k in range(40):
            wait(0.5)
            at = tool("get_player").get("position", [0, 0, 0])
            if at[2] > 26.0:
                break
        tool("set_player_input", {"forward": 0.0, "yaw": 0.0, "pitch": -62.0})
        wait(0.4)
        say(f"wet: player {at}, { {k: v for k, v in tool('get_physics').get('wet', {}).items() if k in ('drips', 'dripping', 'drops', 'marks')} }")
        shot("wet_near")
        tool("set_player_input", {"pitch": -80.0})
        wait(0.3)
        for whose in ("shoe", "boot", "bare"):
            tool("set_wet_things", {"footprints": whose})
            wait(0.2)
            shot(f"wet_close_{whose}")
        tool("set_wet_things", {"footprints": "shoe"})
        tool("set_player_input", {"pitch": -38.0})
        wait(0.3)
        shot("wet_trail")
        passes("wet prints")
        tool("set_player_view", {"view": "third", "distance": 3.0})
        tool("set_player_input", {"pitch": -50.0})
        wait(1.0)
        shot("wet_third")
        tool("set_player_view", {"view": "first"})
        tool("set_player_input", {"pitch": -62.0})
        wait(18.0)
        shot("wet_drying")
        tool("play", {"on": False})

    def stripe():
        """What draws the pale band on a crate's side at the water: each part of the picture off in turn."""
        land()
        lake = place("lake", "mountain_lake")
        lv = lake["level"]
        tool("create_entity", {"shape": "cube", "name": "post", "position": [0.0, lv, 0.0], "scale": [1.0, 1.0, 1.0],
                               "base_color": [0.45, 0.30, 0.16], "roughness": 0.8})
        look([2.2, lv + 1.0, 2.2], [0.0, lv + 0.1, 0.0])
        wait(1.0)
        shot("stripe_all")
        for name in ("wet_shores",):
            tool("set_render_settings", {name: False})
            wait(0.4)
            shot(f"stripe_no_{name}")
            tool("set_render_settings", {name: True})
        tool("set_water", {"name": "lake", "waves": 0.0})
        wait(0.6)
        shot("stripe_no_waves")

    def floats():
        land()
        lake = place("lake", "mountain_lake")
        lv = lake["level"]
        tool("simulate", {"on": True})
        crate("still", [0.0, lv + 0.3, 0.0], [1.0, 0.6, 1.0], 200.0)
        wait(5.0)
        look([3.5, lv + 1.6, 3.5], [0.0, lv, 0.0])
        crate("splash", [2.0, lv + 5.0, -1.5], [0.7, 0.7, 0.7], 150.0)
        for k in range(6):
            wait(0.4)
            shot(f"float_rock_{k}")
        tool("simulate", {"on": False})
        river = place("river", "muddy_river", 160.0, 0.0)
        mid = river["path"][len(river["path"]) // 2]
        for tag, d in (("near", 4.0), ("mid", 12.0), ("far", 40.0)):
            look([mid["x"] + d, mid["level"] + 0.7 * d, mid["z"] + 0.6 * d], [mid["x"], mid["level"], mid["z"]])
            wait(1.5)
            shot(f"float_leaves_{tag}")
            cost(f"leaves {tag}")
            tool("set_water", {"name": "river", "litter": 0.0})
            wait(0.5)
            cost(f"no leaves {tag}")
            tool("set_water", {"name": "river", "litter": 0.3})
        wait(1.0)

    def plants():
        land()
        pond = place("pond", "calm_pond")
        lv = pond["level"]
        for tag, eye, at in (("near", [8.0, lv + 1.7, 9.0], [4.0, lv, 5.0]), ("above", [10.0, lv + 14.0, 10.0], [0.0, lv, 0.0])):
            look(eye, at)
            wait(1.5)
            shot(f"plants_pads_{tag}")
            cost(f"pads {tag}")
            tool("set_water", {"name": "pond", "lilies": 0.0})
            wait(0.5)
            cost(f"no pads {tag}")
            tool("set_water", {"name": "pond", "lilies": 0.6})
        tool("set_water", {"name": "pond", "plankton": 1.0})
        tool("set_time", {"on": True, "hours": 0.5, "speed": 0})
        look([5.0, lv + 2.2, 5.0], [0.0, lv, 0.0])
        wait(8.0)  # (the eye and the bounce light to the night)
        tool("simulate", {"on": True})
        crate("stir", [0.0, lv + 4.0, 0.0], [0.7, 0.7, 0.7], 120.0)
        for k in range(5):
            wait(0.5)
            shot(f"plants_glow_{k}")

    def fish():
        land()
        lake = place("lake", "mountain_lake")
        lv = lake["level"]
        tool("set_water", {"name": "lake", "fish": 1.0})
        look([6.0, lv + 2.5, 6.0], [0.0, lv - 1.0, 0.0])
        wait(12.0)
        for k in range(3):
            wait(1.0)
            shot(f"fish_above_{k}")
        look([0.0, lv - 1.2, 0.0], [8.0, lv - 1.5, 4.0])
        for k in range(4):
            wait(1.5)
            shot(f"fish_under_{k}")
        cost("fish")
        tool("set_water", {"name": "lake", "fish": 0.0})
        wait(6.0)
        cost("no fish")

    def coast():
        """Land that falls into a sea round it, with a river down to it."""
        land(14.0)
        sea = place("sea", "open_ocean")
        return sea["level"]

    def tides():
        lv = coast()
        tool("set_water", {"name": "sea", "tide": 6.0})
        for hours in (0.0, 3.0, 6.2):
            tool("set_time", {"on": True, "hours": hours + 12.4 if hours < 11 else hours, "speed": 0, "day": 1})
            wait(14.0)
            look([30.0, lv + 14.0, 40.0], [0.0, lv, 0.0])
            wait(1.0)
            shot(f"tides_{hours:.0f}h_above")
            look([8.0, lv + 5.0, 12.0], [-20.0, lv, -20.0])
            wait(1.0)
            shot(f"tides_{hours:.0f}h_shore")
        cost("tide")

    def giants():
        lv = coast()
        put = tool("place_giant_wave", {"name": "wave", "position": [0.0, lv, 0.0], "height": 12.0, "yaw": 0.0})
        say("wave " + json.dumps(put))
        tool("set_giant_wave", {"name": "wave", "visible": False})
        eye, at = [70.0, lv + 9.0, -80.0], [0.0, lv + 3.0, 20.0]  # (ahead of it: it breaks before the camera, then runs by)
        look(eye, at)
        wait(1.0)
        cost("no wave")
        tool("set_giant_wave", {"name": "wave", "visible": True})
        for k in range(18):
            wait(3.0)
            shot(f"giants_{k:02d}")
            if k in (6, 9, 12):
                cost(f"wave {k}")
        say("frame " + json.dumps(tool("get_render_settings").get("last_frame", {}).get("sky", {}))[:600])

    def school():
        """Fish where they are (fish_schools.cpp's own squares worked out here), pads from among them, and a splash by night."""
        m64 = (1 << 64) - 1

        def mixed(v):
            v &= m64
            v ^= v >> 30
            v = v * 0xBF58476D1CE4E5B9 & m64
            v ^= v >> 27
            v = v * 0x94D049BB133111EB & m64
            return v ^ (v >> 31)

        def home(sx, sz):
            key = mixed(((sx & m64) * 0x1F123BB5 & m64) ^ mixed(sz & m64))
            part = [(mixed(key + n * 0x9E3779B97F4A7C15) >> 40) / 16777216.0 for n in (1, 2)]
            return [(sx + 0.2 + 0.6 * part[0]) * 20.0, (sz + 0.2 + 0.6 * part[1]) * 20.0]

        land()
        lv = place("lake", "mountain_lake")["level"]
        tool("set_water", {"name": "lake", "fish": 1.0})
        look([0.0, lv + 3.0, 0.0], [0.0, lv - 1.0, -4.0])
        wait(6.0)
        for tag, square in (("silver", (0, -1)), ("olive", (-1, -1))):
            x, z = home(*square)
            look([x + 1.0, lv + 2.2, z + 2.2], [x, lv - 0.8, z])
            wait(1.5)
            shot(f"school_{tag}_above")
            look([x + 0.6, lv - 0.7, z + 2.0], [x, lv - 0.9, z])
            wait(1.5)
            shot(f"school_{tag}_under")
        tool("simulate", {"on": True})
        for k in range(4):
            wait(1.5)
            shot(f"school_swims_{k}")
        tool("simulate", {"on": False})
        land()
        lv = place("pond", "calm_pond")["level"]
        for k, at in enumerate(([12.0, lv, 0.0], [-8.0, lv, 8.0], [0.0, lv, -12.0])):
            look([0.0, lv + 1.6, 0.0], at)
            wait(1.5)
            shot(f"school_pads_{k}")
        tool("set_time", {"on": True, "hours": 0.5, "speed": 0})
        tool("simulate", {"on": True})
        look([5.0, lv + 2.2, 5.0], [0.0, lv, 0.0])
        crate("stir", [0.0, lv + 4.0, 0.0], [0.7, 0.7, 0.7], 120.0)
        for k in range(8):
            wait(0.25)
            shot(f"school_night_{k}")
        # (Is the splash bright from noon's bounce light, left over? Later in the night, then with none.)
        wait(8.0)
        for tag, gi in (("late", True), ("no_bounce", False)):
            tool("set_render_settings", {"gi": gi})
            wait(1.0)
            crate("stir_" + tag, [0.0, lv + 4.0, 0.0], [0.7, 0.7, 0.7], 120.0)
            wait(1.0)
            for k in range(3):
                shot(f"school_{tag}_{k}")
                wait(0.15)
            wait(3.0)
        tool("set_render_settings", {"gi": True})

    def disc():
        """The pale disc with a crisp edge seen on a lake's bed from above (place17, school_silver_above): what draws it."""
        land()
        lv = place("lake", "mountain_lake")["level"]
        x, z = 4.482, -11.276
        look([0.0, lv + 3.0, 0.0], [0.0, lv - 1.0, -4.0])
        wait(6.0)
        look([x + 1.0, lv + 2.2, z + 2.2], [x, lv - 0.8, z])
        for k in range(3):
            wait(1.5)
            shot(f"disc_same_{k}")
        look([x, lv + 12.0, z + 1.0], [x, lv - 1.0, z])
        wait(1.5)
        shot("disc_high")
        for bit in range(12):
            tool("set_render_settings", {"water_parts_off": 1 << bit})
            wait(0.3)
            shot(f"disc_part_{bit}")
        tool("set_render_settings", {"water_parts_off": 0})
        for name in ("gi", "water"):
            tool("set_render_settings", {name: False})
            wait(0.7)
            shot(f"disc_no_{name}")
            tool("set_render_settings", {name: True})

    def rain():
        """Rain and snow before clear water, ground and sky, at noon: the picture and the cost (shaders with what falls in loops)."""
        land()
        lv = place("pond", "calm_pond")["level"]
        tool("set_time", {"on": True, "hours": 12.0, "speed": 0})
        for weather in ("fair", "storm", "blizzard", "sandstorm"):
            tool("set_weather", {"preset": weather, "over_seconds": 0, "advance_seconds": 30})
            wait(3.0)
            for tag, eye, at in (("down", [0.0, lv + 1.7, 3.0], [0.0, lv - 0.3, 0.5]), ("along", [0.0, lv + 1.7, 6.0], [0.0, lv + 0.4, -12.0]), ("up", [0.0, lv + 1.7, 6.0], [0.0, lv + 9.0, -2.0])):
                look(eye, at)
                wait(1.0)
                shot(f"rain_{weather}_{tag}")
                passes(f"rain {weather} {tag}")

    try:
        set_resolution(editor, WIDE, WIDE * 9 // 16)
        for name, run in (("under", under), ("splash", splash), ("wet", wet), ("stripe", stripe), ("float", floats), ("plants", plants), ("fish", fish), ("tides", tides), ("giants", giants), ("rain", rain), ("school", school), ("disc", disc)):
            attempt(name, run)
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:8]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
