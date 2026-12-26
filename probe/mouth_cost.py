"""What the water costs at 4K where the sandbox's river runs into the sea (its place 6, and close views of the mouth), full
screen: every pass, then the water passes with one part of the shading or one render setting off at a time.
    python mouth_cost.py <full path>\\giant_editor.exe [--muted]
Numbers: mouth_cost.txt; one picture a view."""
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

SIZE = (3840, 2160)
VIEWS_ONLY = os.environ.get("MO_VIEWS", "place6 sea_down sea_above").split()


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "mouth_cost", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("mouth_cost.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("mouth_cost: " + text, flush=True)

    try:
        full = False
        try:
            got = tool("set_game_settings", {"fullscreen": True})
            editor.hover(5)
            full = tool("get_engine_info")["window"]["pixel_width"] >= SIZE[0]
            say(f"fullscreen: {got.get('settings', {}).get('fullscreen_now')}")
        except Exception as error:
            say(f"fullscreen refused ({error!r})")
        if not full:
            set_resolution(editor, *SIZE)
        editor.hover(20)
        window = tool("get_engine_info")["window"]
        say(f"window {window['pixel_width']} x {window['pixel_height']}")
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            into_lake, into_sea = water.mouths()
            tool("set_weather", {"preset": "fair"})
            tool("set_time", {"on": True, "hours": 13.0, "speed": 0})
            views = []
            for name, river in (("sea", into_sea), ("lake", into_lake)):
                path = river["path"]
                level = path[-1]["level"]
                # The mouth: the first point at the still water's level.
                m = next((k for k, q in enumerate(path) if abs(q["level"] - level) < 0.03), len(path) - 1)
                q = path[m]
                p = path[max(m - 1, 0)]
                dx, dz = q["x"] - p["x"], q["z"] - p["z"]
                n = math.hypot(dx, dz) or 1.0
                dx, dz = dx / n, dz / n
                w = q["width"]
                say(f"{name}: mouth at {q}, end {path[-1]}, way {dx:.2f} {dz:.2f}, points {[(round(a['x'],1), round(a['z'],1), round(a['level'],2), round(a['width'],1)) for a in path[-6:]]}, flow {river.get('flow')}")

                def at(along, across, up):
                    x, z = q["x"] + dx * along - dz * across, q["z"] + dz * along + dx * across
                    ground = water.ground(x, z)
                    return [x, max(level + up, (ground if ground is not None else level) + 1.6), z]
                low = lambda along, across: [q["x"] + dx * along - dz * across, level, q["z"] + dz * along + dx * across]
                views += [(f"{name}_bankl", at(-0.6 * w, -0.9 * w, 3.0), low(0.5 * w, 0.0)),
                          (f"{name}_bankr", at(-0.6 * w, 0.9 * w, 3.0), low(0.5 * w, 0.0)),
                          (f"{name}_down", at(-1.6 * w, 0.0, 4.0), low(1.0 * w, 0.0)),
                          (f"{name}_back", at(2.2 * w, 0.4 * w, 4.0), low(-0.5 * w, 0.0)),
                          (f"{name}_edge", at(0.3 * w, -1.1 * w, 2.2), low(0.9 * w, -0.2 * w)),
                          (f"{name}_above", at(-0.4 * w, 0.0, 1.6 * w), low(0.5 * w, 0.0)),
                          (f"{name}_high", at(-1.0 * w, 0.0, 4.0 * w), low(1.2 * w, 0.0))]
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            place = water.places(falls)[6]
            views.insert(0, ("place6", place[0], place[1]))
            if VIEWS_ONLY:
                views = [v for v in views if v[0] in VIEWS_ONLY]
            ws.open_views(tool, [(eye, look) for _, eye, look in views])
            def read(count=8):
                gpus = []
                for _ in range(count):
                    gpus.append(tool("get_engine_info").get("gpu", {}))
                    editor.hover(3)
                passes = {}
                for gpu in gpus:
                    for p in gpu.get("passes", []):
                        passes[p.get("name", "")] = passes.get(p.get("name", ""), 0.0) + p.get("ms", 0.0) / count
                return sorted(g.get("frame_ms", 0.0) for g in gpus)[count // 2], passes

            def wait(seconds):
                hold = time.monotonic()
                while time.monotonic() - hold < seconds:
                    editor.hover(5)

            wet = lambda passes: sum(ms for name, ms in passes.items() if "water" in name.lower())
            parts = [("obstacles", 1), ("made_up_waves", 2), ("chop_slopes", 4), ("shadows", 8), ("caustics", 16), ("own_colour", 32), ("froth", 64),
                     ("whitecaps", 128), ("sky_mirror", 256), ("lamps", 512), ("air", 1024), ("all_parts", 2047), ("hiding", 2048)]
            if os.environ.get("MC_PARTS"):  # (only these)
                parts = [p for p in parts if p[0] in os.environ["MC_PARTS"].split()]
            offs = [("screen_ray", "screen_space_reflections"), ("voxel_cone", "reflections"), ("glossy", "glossy_reflections"),
                    ("planar_water", "planar_water"), ("planar_all", "planar_reflections"), ("chop", "water_chop"), ("ripples", "water_ripples"),
                    ("breakers", "water_breakers"), ("shoaling", "water_shoaling"), ("wet_shores", "wet_shores"), ("particles", "particles"), ("clouds", "clouds")]
            if os.environ.get("MC_PARTS"):
                offs = [p for p in offs if p[0] in os.environ["MC_PARTS"].split()]
            for name, eye, look in views:
                tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                if not os.environ.get("MC_QUICK"):  # (to try the script out)
                    wait_scatter(editor, 3000)
                    settle(editor, 3000)
                wait(2.0)
                frame, on = read(16)
                say(f"{name}: frame {frame:.2f}, water {wet(on):.2f}; " + ", ".join(f"{k} {ms:.2f}" for k, ms in sorted(on.items(), key=lambda x: -x[1]) if ms >= 0.05))
                editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 3840, "file_name": f"mc_{name}"}})
                # (Bodies left out one kind at a time: what lies drawn over what.)
                kinds = {}
                for body in water.water.values():
                    kinds.setdefault(body["kind"], []).append(body["name"])
                for kind, names in kinds.items():
                    try:
                        for body in names:
                            tool("set_water", {"name": body, "visible": False})
                        wait(1.0)
                        _, off = read()
                        say(f"{name}: no {kind}: water {wet(off):.2f} (of {wet(on):.2f})")
                    except Exception as error:
                        say(f"{name}: no {kind} refused ({error!r})")
                    for body in names:
                        try:
                            tool("set_water", {"name": body, "visible": True})
                        except Exception as error:
                            say(f"{body} not shown again ({error!r})")
                    wait(1.0)
                tries = [(tag, {"water_parts_off": bits}, {"water_parts_off": 0}) for tag, bits in parts]
                tries += [(tag, {key: False}, {key: True}) for tag, key in offs]
                for tag, change, back in tries:
                    try:
                        tool("set_render_settings", change)
                        wait(0.6)
                        _, off = read()
                        tool("set_render_settings", back)
                        wait(0.4)
                        _, now = read(4)
                        say(f"{name}: {tag} off: water {wet(off):.2f} (saves {wet(now) - wet(off):+.2f}), all passes save {sum(now.values()) - sum(off.values()):+.2f}")
                    except Exception as error:
                        say(f"{name}: {tag} refused ({error!r})")
                        try:
                            tool("set_render_settings", back)
                        except Exception:
                            pass
        if full:
            tool("set_game_settings", {"fullscreen": False})
        say("DONE")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
