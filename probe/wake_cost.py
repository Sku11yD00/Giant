"""What the wakes cost (PR 753): the same crates dropped in the same pond, by turns with the wakes on and off, then the
player swimming likewise. Medians of the whole frame and of every pass. Notes in wc_cost.txt."""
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
    editor = Editor(sys.argv[1], sys.argv[2:], "wake_cost", timeout=900)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("wc_cost.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("wake_cost: " + text, flush=True)

    def shot(name):
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})

    def wait(seconds):
        hold = time.monotonic()
        while time.monotonic() - hold < seconds:
            editor.hover(2)

    def look(eye, at):
        tool("set_camera", {"position": eye, "look_at": at})

    def crate(name, at, size, mass):
        return tool("create_entity", {"shape": "cube", "name": name, "position": at, "scale": size, "body": "dynamic", "mass": mass,
                                      "base_color": [0.45, 0.30, 0.16], "roughness": 0.8})["id"]

    def sample(count=24):
        frames, passes = [], {}
        seen = tool("get_render_settings").get("last_frame", {}).get("sky", {}).get("water_wakes")
        for _ in range(count):
            gpu = tool("get_engine_info").get("gpu", {})
            frames.append(gpu.get("frame_ms", 0.0))
            passes.setdefault("(all passes added up)", []).append(sum(p.get("ms", 0.0) for p in gpu.get("passes", [])))
            for p in gpu.get("passes", []):
                passes.setdefault(p.get("name", ""), []).append(p.get("ms", 0.0))
            editor.hover(1)
        return frames, passes, seen

    def middle(v):
        v = sorted(v)
        return v[len(v) // 2] if v else 0.0

    def compare(tag, runs):
        for on in (True, False):
            mine = [r for r in runs if r[0] == on]
            say(f"{tag}, wakes {'on' if on else 'off'}: gpu frame {middle([f for r in mine for f in r[1]]):.2f} ms, runs "
                + " ".join(f"{middle(r[1]):.2f}" for r in mine) + f", drawn {[r[3] for r in mine]}, lows " + " ".join(f"{min(r[1]):.2f}" for r in mine) + ", highs " + " ".join(f"{max(r[1]):.2f}" for r in mine))
        names = sorted({n for r in runs for n in r[2]})
        cost = {n: [middle([m for r in runs if r[0] == on for m in r[2].get(n, [])]) for on in (True, False)] for n in names}
        for n, (a, b) in sorted(cost.items(), key=lambda c: -abs(c[1][0] - c[1][1]))[:8]:
            say(f"    {n}: on {a:.3f}, off {b:.3f}")

    try:
        set_resolution(editor, WIDE, WIDE * 9 // 16)
        tool("new_scene")
        tool("create_terrain", {"from": [-256, -256], "to": [244, 244], "hills": {"amplitude": 1.0, "size": 220.0}})
        pond = tool("place_water", {"name": "pond", "preset": "calm_pond", "x": 0.0, "z": 0.0})
        level = pond["level"]
        wait(2.0)
        look([7.0, level + 2.6, 7.0], [0.0, level, 0.0])
        wait(1.0)
        runs = []
        for k in range(8):
            on = k % 2 == 0
            tool("set_render_settings", {"water_wakes": on})
            tool("simulate", {"on": True})
            one = crate("one", [0.0, level + 3.0, 0.0], [0.6, 0.6, 0.6], 80.0)
            two = crate("two", [2.5, level + 5.0, -2.0], [0.4, 0.4, 0.4], 25.0)
            wait(1.6)
            runs.append((on, *sample()))
            tool("simulate", {"on": False})
            tool("delete_entities", {"ids": [one, two]})
            wait(0.5)
        compare("crates dropped", runs)
        look([0.0, level + 1.8, 13.0], [0.0, level + 1.0, 0.0])
        tool("set_player_view", {"view": "third", "distance": 5.0})
        runs = []
        for k in range(4):
            on = k % 2 == 0
            tool("set_render_settings", {"water_wakes": on})
            tool("play", {"on": True})
            wait(0.5)
            tool("set_player_input", {"forward": 1.0, "yaw": 0.0, "pitch": -25.0})
            wait(3.0)
            runs.append((on, *sample()))
            tool("set_player_input", {"forward": 0.0})
            tool("play", {"on": False})
            wait(0.3)
        compare("wading and swimming", runs)
        tool("set_player_view", {"view": "first"})
        log = str(tool("get_log"))
        say("errors: " + str([l for l in log.split("\\n") if "[error" in l][:5]))
        say("done")
    finally:
        editor.close()


if __name__ == "__main__":
    main()
