"""Water look probe: the water sandbox's places shot with reflections switched off one by one, to tell which
part draws what. Run from the folder with water_sandbox.py (copy it there):
    python water_look_probe.py <full path>\\giant_editor.exe
Pictures: screenshots/wl_*.png; GPU times in wl_probe.txt."""
import os
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
import water_sandbox as ws
from gate_common import Editor
from n2_gate import settle, set_resolution
from valley_gate import wait_scatter

VARIANTS = [("base", {}),
            ("noplanar", {"planar_water": False}),
            ("noscreen", {"screen_space_reflections": False}),
            ("nomirror", {"planar_water": False, "screen_space_reflections": False, "reflections": False})]
ALL_BACK = {"planar_water": True, "screen_space_reflections": True, "reflections": True}


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "wl_probe", timeout=4000)
    tool = editor.tool
    out = open("wl_probe.txt", "w")

    def say(text):
        out.write(text + "\n")
        out.flush()
        print("wl_probe: " + text)

    def shot(name):
        tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
        wait_scatter(editor, 3000)
        settle(editor, 6000)
        editor.hover(60)
        gpu = tool("get_engine_info").get("gpu", {})
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"wl_{name}"}})
        say(f"wl_{name}.png GPU {gpu.get('frame_ms', 0):.2f} ms")

    try:
        set_resolution(editor, 1920, 1080)
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            boulders = water.boulders()
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            places = water.places(falls)
            if hasattr(ws, "open_views"):
                ws.open_views(tool, places)
            ws.begin(tool, ws.key_plan())
            tool("ui_set_values", {"values": {"keys_shown": False}})
            show = ws.Show(editor, places, boulders)
            # The lake's shore (4), the river's mouth (3), the boulders (5), both falls' feet (1, 2).
            for i in (3, 2, 4, 0, 1):
                show.go(i)
                editor.hover(360)  # auto exposure settles before the first shot
                for name, settings in VARIANTS:
                    tool("set_render_settings", dict(ALL_BACK, **settings))
                    shot(f"{i + 1}_{name}")
                tool("set_render_settings", ALL_BACK)
            # The shore close up: standing on the sand, looking along the water's edge.
            show.go(3)
            p = tool("get_player")
            say(f"player at {[round(v, 1) for v in p['position']]} yaw {p.get('yaw')}")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()
