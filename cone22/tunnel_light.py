"""The unlit tunnel (dungeon_walk_probe's: 360 m, its floor 15 m under level ground): how much light is on its walls,
arriving at once, over ten seconds standing still, and flying along it at a sprinter's 8 m/s."""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
G, D, H, L = 30.0, 15.0, 3.5, 360.0
ed = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "tunnel_light", timeout=1200, cwd=os.path.dirname(os.path.abspath(__file__)))
t = ed.tool
def stops():
    e = ed.last_frame()
    x = e.get("exposure", {}); g = e.get("gi", {})
    return {"stops": round(x.get("scene_stops") or 0, 2), "mult": round(x.get("multiplier") or 0, 2), "lit": g.get("lit"), "waiting": g.get("waiting")}
def say(*a): print("tunnel:", *a, flush=True)
def cam(x, ahead=10.0): t("set_camera", {"position": [x, G - D + 1.7, 0.0], "look_at": [x + ahead, G - D + 2.2, 0.0]})
def shot(n): t("capture_screenshot", {"max_width": 1600, "file_name": "io_tunnel_" + n})
try:
    t("new_scene")
    t("create_terrain", {"from": [-256, -256], "to": [511, 255], "samples": 64, "hills": {"base": G, "amplitude": 0.0, "size": 300, "octaves": 1, "seed": 11}})
    cubes = []
    def cube(n, c, s, col=(0.42, 0.4, 0.37)): cubes.append({"name": n, "shape": "cube", "position": list(c), "scale": list(s), "base_color": list(col), "roughness": 0.85})
    f = G - D
    for k in range(18):
        cx = 20.0 * (k + 0.5)
        cube(f"f{k}", (cx, f - 0.5, 0), (20, 1, 8.2), (0.3, 0.28, 0.25))
        for s in (-1, 1): cube(f"w{k}{s}", (cx, f + 2.5, s * 3.8), (20, 5, 0.6))
        cube(f"r{k}", (cx, f + 5.3, 0), (20, 0.6, 8.2))
    for x in (-0.3, L + 0.3): cube(f"e{x}", (x, f + 2.5, 0), (0.6, 5, 8.2))
    t("create_entities", {"entities": cubes})
    t("set_weather", {"preset": "clear", "ground_level": G, "weather_seconds": 1000})
    t("set_time", {"on": True, "hours": 12.0, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})
    t("set_camera", {"position": [180.0, G + 1.7, 30.0], "look_at": [190.0, G + 1.7, 30.0]}); time.sleep(5)
    say("outside", stops())
    t0 = time.perf_counter(); cam(60.0); seen = []
    for at in (0.1, 0.25, 0.5, 1, 2, 4, 8, 12):
        time.sleep(max(0, t0 + at - time.perf_counter())); seen.append((at, stops()))
        if at in (0.5,): shot("arrive")
    for s in seen: say("arrived from the ground above", *s)
    shot("still"); say("still, picture taken", stops())
    t0 = time.perf_counter(); n = 0
    while (d := (time.perf_counter() - t0) * 8.0) < 160.0:
        cam(60.0 + d); time.sleep(0.008); n += 1
        if n % 150 == 0: say("walking", round(d), stops())
    say("walked", stops()); shot("walked"); t0 = time.perf_counter()
    for at in (0.5, 1, 2, 4, 8):
        time.sleep(max(0, t0 + at - time.perf_counter())); say("stopped", at, stops())
    shot("stopped")
    for name, off in (("no gi", {"gi": False}), ("no reflections", {"reflections": False, "screen_space_reflections": False}), ("no air", {"air_light": False})):
        t("set_render_settings", off); time.sleep(4); say(name, stops()); shot(name.replace(" ", "_"))
        t("set_render_settings", {k: True for k in off}); time.sleep(3)
    say("back", stops())
    t("set_weather", {"preset": "storm", "ground_level": G, "weather_seconds": 1000}); time.sleep(8); say("storm", stops()); shot("storm")
finally:
    ed.close()
