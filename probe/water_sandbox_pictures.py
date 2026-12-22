"""Pictures of the water sandbox: every place, then crates, mist x4, snow and ice, a crater, and live water's bake.
Run from the unzipped giant-editor-windows folder (it imports water_sandbox.py there):
    python probe/water_sandbox_pictures.py giant_editor.exe     (or copy this file next to water_sandbox.py)
Pictures go to screenshots/ws_*.png; notes and GPU times to ws_pictures.txt."""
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


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "ws_pictures", timeout=4000)
    tool = editor.tool
    out = open("ws_pictures.txt", "w")

    def say(text):
        out.write(text + "\n")
        out.flush()
        print("ws_pictures: " + text)

    def shot(name):
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        wait_scatter(editor, 3000)
        settle(editor, 6000)
        editor.hover(60)
        gpu = tool("get_engine_info").get("gpu", {})
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"ws_{name}"}})
        passes = ", ".join(f"{p['name']} {p['ms']:.2f}" for p in gpu.get("passes", []) if p['ms'] >= 0.05)
        say(f"ws_{name}.png GPU {gpu.get('frame_ms', 0):.2f} ms ({passes})")

    try:
        set_resolution(editor, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            t = time.monotonic()
            ws.build(tool, folder)
            say(f"built in {time.monotonic() - t:.0f} s")
            water = ws.Valley(tool)
            boulders = water.boulders()
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            say(f"{len(falls)} falls, {len(boulders)} boulders, water: {', '.join(water.water)}")
            plan = ws.key_plan()
            ws.begin(tool, plan)
            places = water.places(falls)
            ws.open_views(tool, places)  # (as the sandbox itself does: without it the woods stand in the views)
            show = ws.Show(editor, places, boulders)
            for i, place in enumerate(ws.PLACES):
                show.go(i)
                editor.hover(360)  # auto exposure settles before the first shot
                shot(f"{i + 1}_{place.split(' (')[0].replace(' ', '_').replace(chr(39), '')}")
            # The two falls again from closer and further: along the line from the fall's foot to the place's eye,
            # 12 m and 40 m out, looking at the face.
            for i, f in enumerate((falls + falls)[:2] if falls else []):
                eye, _ = show.places[i]
                fx, fy, fz = f["at"]
                dx, dz = eye[0] - fx, eye[2] - fz
                n = math.hypot(dx, dz) or 1.0
                for metres, up, name in ((12.0, 2.5, "close"), (40.0, 5.0, "far")):
                    ex, ez = fx + dx / n * metres, fz + dz / n * metres
                    ey = max(water.ground(ex, ez) or 0.0, fy) + up
                    tool("play", {"on": False})
                    tool("set_camera", {"position": [ex, ey, ez], "look_at": [fx, fy + 0.4 * f["drop"], fz]})
                    tool("play", {"on": True})
                    editor.hover(360)
                    shot(f"{i + 1}_{name}")
            show.go(4)
            say(show.press("f"))
            editor.hover(240)
            shot("5_crates")
            show.go(0)
            for _ in range(2):
                say(show.press("m"))
            editor.hover(240)
            shot("1_mist_x4")
            show.go(3)
            say(show.press("g"))
            editor.hover(300)
            shot("4_crater")
            for _ in range(2):
                say(show.press("y"))
            editor.hover(300)
            shot("4_storm")
            say(show.press("y"))
            editor.hover(600)
            shot("4_snow_ice")
            say(show.press("y"))
            show.go(7)
            before = tool("get_live_water")
            show.live_wait = 120.0
            t = time.monotonic()
            say(show.press("l"))
            after = tool("get_live_water")
            say(f"live water: woken {before['woken']} -> {after['woken']}, baked {before['baked']} -> {after['baked']} "
                f"in {time.monotonic() - t:.0f} s")
            shot("8_pond_after_live")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()
