"""Rings and wakes (PR 753): crates dropped in a pond, the player wading and swimming in it, a crate in a river; each with
the wakes on and off, and what they cost. Run as place_shots.py. Pictures: screenshots/mv_<what>.png; notes in mv_shots.txt."""
import json
import math
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
from gate_common import Editor
from n2_gate import set_resolution

WIDE = int(os.environ.get("MV_WIDE", 1920))


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "mv_shots", timeout=900)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("mv_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("mv_shots: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(2)

    def look(eye, at):
        tool("set_camera", {"position": eye, "look_at": at})

    def cost(tag, count=10):
        water = frame = 0.0
        wakes = None
        for _ in range(count):
            info = tool("get_engine_info")
            gpu = info.get("gpu", {})
            frame += gpu.get("frame_ms", 0.0) / count
            water += sum(p.get("ms", 0.0) for p in gpu.get("passes", []) if "water" in p.get("name", "").lower()) / count
            editor.hover(2)
        wakes = tool("get_render_settings").get("last_frame", {}).get("sky", {}).get("water_wakes")
        say(f"{tag}: gpu frame {frame:.2f} ms, water {water:.2f} ms, wakes {wakes}")

    def crate(name, at, size, mass):
        return tool("create_entity", {"shape": "cube", "name": name, "position": at, "scale": size, "body": "dynamic", "mass": mass,
                                      "base_color": [0.45, 0.30, 0.16], "roughness": 0.8})["id"]

    try:
        set_resolution(editor, WIDE, WIDE * 9 // 16)
        tool("new_scene")
        tool("create_terrain", {"from": [-256, -256], "to": [244, 244], "hills": {"amplitude": 1.0, "size": 220.0}})
        tool("set_terrain_layers", {"layers": [{"base_color": [0.10, 0.16, 0.05], "roughness": 0.95},
                                               {"base_color": [0.28, 0.24, 0.18], "roughness": 0.9, "min_slope": 24, "max_slope": 90}]})
        pond = tool("place_water", {"name": "pond", "preset": "calm_pond", "x": 0.0, "z": 0.0})
        level = pond["level"]
        say("pond " + json.dumps(pond)[:300])
        if os.environ.get("MV_SKY", "1") == "1": # (a sky to mirror: against one flat colour a ring hardly shows)
            for name, args in (("set_weather", {"preset": "fair"}), ("set_weather", {"preset": "clear"})):
                try:
                    tool(name, args)
                    break
                except RuntimeError as problem:
                    say(f"{name}: {str(problem)[:300]}")
            tool("set_time", {"on": True, "hours": 15.5, "speed": 0})
        wait(2.0)
        say("sky " + json.dumps(tool("get_weather").get("sky", {})))
        look([7.0, level + 2.6, 7.0], [0.0, level, 0.0])
        wait(1.0)
        cost("pond still")
        shot("mv_pond_still")
        tool("simulate", {"on": True})
        crate("one", [0.0, level + 3.0, 0.0], [0.6, 0.6, 0.6], 80.0)
        crate("two", [2.5, level + 5.0, -2.0], [0.4, 0.4, 0.4], 25.0)
        for k in range(6):
            wait(0.5)
            shot(f"mv_drop_{k}")
        cost("crates just in")
        tool("set_render_settings", {"water_wakes": False})
        wait(0.2)
        cost("the same, wakes off")
        tool("set_render_settings", {"water_wakes": True})
        wait(8.0)
        shot("mv_drop_later")
        tool("simulate", {"on": False})
        # Wading out from the shore, then swimming: seen from behind and over the shoulder.
        look([0.0, level + 1.8, 13.0], [0.0, level + 1.0, 0.0])
        wait(0.5)
        tool("set_player_view", {"view": "third", "distance": 9.0})
        tool("play", {"on": True})
        wait(1.0)
        tool("set_player_input", {"forward": 1.0, "yaw": 0.0, "pitch": -35.0})
        for k in range(8):
            wait(0.7)
            shot(f"mv_wade_{k}")
        say("player " + json.dumps(tool("get_player"))[:400])
        cost("swimming")
        tool("set_player_input", {"forward": 0.0})
        tool("play", {"on": False})
        tool("set_player_view", {"view": "first"})
        # A crate let into a river, and one asleep on its bank.
        river = tool("place_water", {"name": "river", "preset": "muddy_river", "x": 90.0, "z": 0.0})
        wait(6.0)
        path = river["path"]
        mid = path[len(path) // 2]
        nxt = path[len(path) // 2 + 1]
        dx, dz = nxt["x"] - mid["x"], nxt["z"] - mid["z"]
        n = math.hypot(dx, dz) or 1.0
        dx, dz = dx / n, dz / n
        lv = mid["level"]
        look([mid["x"] - dz * 6.0 - dx * 2.0, lv + 4.0, mid["z"] + dx * 6.0 - dz * 2.0], [mid["x"] + dx * 4.0, lv, mid["z"] + dz * 4.0])
        wait(1.0)
        cost("river")
        for k in range(3):
            wait(1.5)
            shot(f"mv_strands_{k}")
        tool("simulate", {"on": True})
        crate("three", [mid["x"], lv + 2.0, mid["z"]], [0.8, 0.5, 0.8], 90.0)
        for k in range(4):
            wait(0.7)
            shot(f"mv_river_crate_{k}")
        tool("simulate", {"on": False})
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
