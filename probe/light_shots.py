"""Lighting pictures of the water sandbox for the comparison with real photos: the falls, the river, the lake's
shore, the boulders and the sea, each at midday, in the late afternoon, at a low sun and under overcast.
Run from the folder with water_sandbox.py:
    python light_shots.py <full path>\\giant_editor.exe [--muted]
Pictures: screenshots/li_<place>_<light>.png (the viewport's part of the window is cut out afterwards by the
caller); cameras and GPU times in li_shots.txt."""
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

LIGHTS = [("noon", 12.5, "fair"), ("afternoon", 16.5, "fair"), ("low", 18.6, "fair"), ("overcast", 12.5, "overcast")]
PLACES = [(0, "fall"), (1, "fall2"), (2, "mouth"), (3, "lake"), (4, "rocks"), (5, "seamouth"), (6, "sea")]


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "li_shots", timeout=4000)
    tool = editor.tool
    lines = []

    def say(text):
        lines.append(text)
        with open("li_shots.txt", "w") as out:
            out.write("\n".join(lines) + "\n")
        print("li_shots: " + text, flush=True)

    try:
        set_resolution(editor, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            places = water.places(falls)
            if not hasattr(water, "clear_view"):
                # (Sandboxes before clear_view: each eye raised until its sight line clears the ground by a metre.)
                def clear(eye, look):
                    eye = list(eye)
                    spots = [(k + 1) / 25.0 for k in range(23)]
                    points = [[eye[0] + (look[0] - eye[0]) * t, eye[2] + (look[2] - eye[2]) * t] for t in spots]
                    heights = tool("get_terrain", {"points": points})["heights"]
                    for _ in range(16):
                        if all(h is None or h + 1.0 <= eye[1] + (look[1] - eye[1]) * t for h, t in zip(heights, spots)):
                            break
                        eye[1] += 1.5
                    return eye, look
                places = [clear(eye, look) for eye, look in places]
            ws.open_views(tool, places)
            ws.begin(tool, ws.key_plan())
            tool("ui_set_values", {"values": {"keys_shown": False}})
            show = ws.Show(editor, places, water.boulders())
            for name, hours, preset in LIGHTS:
                try:
                    tool("set_weather", {"preset": preset})
                except Exception as error:
                    say(f"{name}: weather {preset} refused ({error!r}); fair kept")
                tool("set_time", {"on": True, "hours": hours, "speed": 0})
                for i, place in PLACES:
                    show.go(i)
                    tool("play", {"on": False})
                    eye, look = places[i]
                    tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})
                    tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
                    wait_scatter(editor, 3000)
                    settle(editor, 6000)
                    hold = time.monotonic()
                    while time.monotonic() - hold < 4.0:  # (auto exposure and the weather's change settle)
                        editor.hover(5)
                    editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"li_{place}_{name}"}})
                    gpu = tool("get_engine_info").get("gpu", {})
                    say(f"li_{place}_{name}.png GPU {gpu.get('frame_ms', 0):.2f} ms, eye {[round(v, 1) for v in eye]} look {[round(v, 1) for v in look]}")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()


if __name__ == "__main__":
    main()
