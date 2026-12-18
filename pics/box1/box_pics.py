"""Pictures of the ground round the town's crates and stalls after rain and snow. Run with cwd = a build folder."""
import json, os, sys, time
sys.path[:0] = [os.getcwd()]
from gate_common import Editor
from n2_gate import settle, set_resolution
import sandbox

def main():
    editor = Editor(os.path.abspath("giant_editor.exe"), ["--background"], "box_pics", timeout=3000)
    tool = editor.tool
    out = open("box_pics.txt", "w")
    def say(t):
        out.write(t + "\n"); out.flush(); print("box_pics: " + t, flush=True)
    def shot(name, pos, look):
        tool("set_camera", {"position": pos, "look_at": look})
        editor.hover(30)
        settle(editor, 2000)
        editor.hover(60)
        gpu = tool("get_engine_info").get("gpu", {})
        tool("capture_screenshot", {"max_width": 1920, "file_name": f"box1_{name}"})
        say(f"box1_{name}.png GPU {gpu.get('frame_ms', 0):.2f} ms")
    try:
        set_resolution(editor, 1920, 1080)
        h = sandbox.build_town(tool, clock=0.0)
        tool("set_weather", {"preset": "fair", "ground_level": round(float(h), 2)})
        tool("set_time", {"hours": 12.0, "on": True, "speed": 0})
        sq = sandbox.SQUARE
        places = []
        for i, (sx, sz) in enumerate(sandbox.stalls()):
            toward = -1.0 if sx > sq[0] else 1.0
            cx, cz = sx + toward * 2.4, sz + 0.45
            places.append((f"crates{i}", [cx + toward * 3.0, h + 3.5, cz + 2.0], [cx, h, cz]))
        sx, sz = sandbox.stalls()[0]
        awning = ("awning", [sx - 3.5, h + 1.3, sz + 2.5], [sx, h, sz])
        hx, hz, _ = sandbox.houses()[0]
        wall = ("wallfoot", [(1.0 if hx > 0 else -1.0), h + 3.0, hz + 4.0], [hx, h, hz])
        say(f"town {h}; stalls {sandbox.stalls()}; house0 {(hx, hz)}")

        def ground(): return json.dumps(tool("get_weather").get("ground"))
        shot("0dry_" + places[0][0], *places[0][1:])
        tool("set_weather", {"preset": "rain", "wetness": 1.0, "ground_level": round(float(h), 2)})
        editor.hover(400)
        say("rain: ground " + ground())
        shot("rain_" + awning[0], *awning[1:])
        shot("rain_" + wall[0], *wall[1:])
        shot("rain_" + places[0][0], *places[0][1:])
        tool("set_weather", {"preset": "clear", "wetness": 1.0, "ground_level": round(float(h), 2)})
        editor.hover(300)
        say("wet clear: ground " + ground())
        for p in places + [wall]:
            shot("wet_" + p[0], *p[1:])
        say("after wet shots: ground " + ground())
        tool("set_weather", {"preset": "snow", "snow_cover": 1.0, "ground_level": round(float(h), 2)})
        editor.hover(400)
        say("snow: ground " + ground())
        for p in places + [awning, wall]:
            shot("snow_" + p[0], *p[1:])
        say("after snow shots: ground " + ground())
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()
    finally:
        out.close()

main()
