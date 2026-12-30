"""Why a placed river's foam (and a placed sea's surf) is drawn as a grid of dots: the same river and sea as
place_shots.py, each seen from above with one part of the water's shading left out at a time, near and far, on
steep, gentle and level ground. Run as place_shots.py. Pictures: screenshots/pd_<what>.png; notes in pd_shots.txt."""
import json
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
from gate_common import Editor
from n2_gate import set_resolution

PARTS = {"all": 0, "no_obstacles": 1, "no_waves": 2, "no_chop": 4, "no_froth": 64, "no_whitecaps": 128}


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "pd_shots", timeout=1500)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("pd_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("pd_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(5)

    def settle(tag, most=25.0):
        begun = time.monotonic()
        wait(0.6)
        while tool("get_live_water")["moving"] and time.monotonic() - begun < most:
            editor.hover(10)
        say(f"{tag}: still after {time.monotonic() - begun:.1f} s, live {json.dumps(tool('get_live_water'))}")

    def above(name, x, z, level, far):
        tool("set_camera", {"position": [x + 0.6 * far, level + 1.1 * far, z + 0.6 * far], "look_at": [x, level, z]})
        wait(1.0)
        shot(name)

    def land(amplitude):
        tool("new_scene")
        tool("create_terrain", {"from": [-512, -512], "to": [500, 500], "hills": {"amplitude": amplitude, "size": 220.0}})
        tool("set_terrain_layers", {"layers": [{"base_color": [0.10, 0.16, 0.05], "roughness": 0.95},
                                               {"base_color": [0.28, 0.24, 0.18], "roughness": 0.9, "min_slope": 24, "max_slope": 90}]})

    def pictures(name, x, z, level, fars):
        """The same views with the foam drawn through its pictures and through the pattern worked out (builds
        from PR 704's textures on; an older build has no such setting and says so)."""
        try:
            for way, on in (("pictures", True), ("pattern", False)):
                tool("set_render_settings", {"water_foam_pictures": on})
                for far in fars:
                    above(f"{name}_{way}_{int(far)}", x, z, level, far)
            tool("set_render_settings", {"water_foam_pictures": True})
        except Exception as error:  # noqa: BLE001
            say(f"{name}: no foam pictures in this build ({str(error)[:120]})")

    try:
        set_resolution(editor, 1920, 1080)
        for ground, amplitude in (("steep", 14.0), ("gentle", 2.0), ("level", 0.0)):
            land(amplitude)
            put = tool("place_water", {"name": "wide_river", "preset": "wide_river", "x": 0.0, "z": 0.0})
            path = put["path"]
            falls = []
            for a, b in zip(path, path[1:]):
                run = ((a["x"] - b["x"]) ** 2 + (a["z"] - b["z"]) ** 2) ** 0.5
                falls.append(round((a["level"] - b["level"]) / max(run, 1e-6), 3))
            say(f"{ground}: river falls a metre {falls}, path {json.dumps(path)}")
            mid = path[2]
            x, z, level, far = mid["x"], mid["z"], mid["level"], 72.0
            above(f"pd_{ground}_river_live", x, z, level, far)
            settle(f"{ground} river")
            wait(2.0)
            above(f"pd_{ground}_river_all", x, z, level, far)
            if ground == "steep":
                for part, bits in PARTS.items():
                    if bits:
                        tool("set_render_settings", {"water_parts_off": bits})
                        above(f"pd_steep_river_{part}", x, z, level, far)
                tool("set_render_settings", {"water_parts_off": 0})
                above("pd_steep_river_near", x, z, level, 14.0)
                above("pd_steep_river_far", x, z, level, 200.0)
                tool("set_camera", {"position": [x, level + 30.0, z + 0.01], "look_at": [x, level, z]})
                wait(1.0)
                shot("pd_steep_river_down")
                wait(4.0)
                above("pd_steep_river_later", x, z, level, far)
                pictures("pd_steep_river", x, z, level, (14.0, 40.0))
                say("render settings: " + json.dumps(tool("get_render_settings"))[:1500])
            tool("remove_water", {"name": "wide_river"})
            settle(f"{ground} river gone")
        land(14.0)
        put = tool("place_water", {"name": "mountain_brook", "preset": "mountain_brook", "x": 0.0, "z": 0.0})
        path = put["path"]
        say(f"brook: path {json.dumps(path)}")
        settle("brook")
        wait(2.0)
        mid = path[min(2, len(path) - 1)]
        pictures("pd_brook", mid["x"], mid["z"], mid["level"], (6.0, 20.0))
        tool("remove_water", {"name": "mountain_brook"})
        settle("brook gone")
        land(14.0)
        put = tool("place_water", {"name": "open_ocean", "preset": "open_ocean", "x": 0.0, "z": 0.0})
        settle("sea", 5.0)
        wait(3.0)
        level = put["level"]
        for part, bits in PARTS.items():
            tool("set_render_settings", {"water_parts_off": bits})
            above(f"pd_sea_{part}", 0.0, 0.0, level, 45.0)
        tool("set_render_settings", {"water_parts_off": 0})
        above("pd_sea_near", 0.0, 0.0, level, 12.0)
        above("pd_sea_far", 0.0, 0.0, level, 160.0)
        pictures("pd_sea", 0.0, 0.0, level, (12.0, 45.0))
        for name in ("water_breakers", "water_shoaling"):
            tool("set_render_settings", {name: False})
            above(f"pd_sea_no_{name}", 0.0, 0.0, level, 45.0)
            tool("set_render_settings", {name: True})
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
