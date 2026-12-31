"""The two scenes of the Shade depth picture: a dim room lit by one window (15:00) and the town's street at night (23:00), 4K."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor
from n2_gate import set_resolution
import sandbox as S
W = float(os.environ.get("PATCH_WAIT", "6"))
e = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "patch", timeout=300); T = e.tool
def shot(n):
    """Each view at the default look and with Shade depth 0.5 (tone_toe)."""
    T("capture_screenshot", {"max_width": 3840, "file_name": "patch_" + n})
    T("set_render_settings", {"tone_toe": 0.5}); time.sleep(0.3)
    T("capture_screenshot", {"max_width": 3840, "file_name": "patch_" + n + "_toe05"}); T("set_render_settings", {"tone_toe": 1.0}); time.sleep(0.3)
def when(h, w): T("set_time", {"on": True, "hours": h, "day": 172, "latitude": 45, "speed": 0}); T("set_weather", {"preset": w, "wind_speed": 0})
try:
    set_resolution(e, 3840, 2160); th = S.build_town(T, 0); rx, rz = -40.0, -50.0
    col = {"base_color": [0.7, 0.68, 0.62], "roughness": 0.9, "body": "none"}
    def box(n, x, y, z, w, h, d): return dict(col, name=n, shape="cube", position=[rx+x, th+y, rz+z], scale=[w, h, d])
    T("create_entities", {"entities": [box("floor", 0, .05, 0, 5, .1, 6), box("roof", 0, 2.95, 0, 5.4, .2, 6.4), box("w1", -2.6, 1.5, 0, .2, 3, 6.2), box("w2", 0, 1.5, 3.1, 5.4, 3, .2), box("w3", 0, 1.5, -3.1, 5.4, 3, .2),
        box("w4a", 2.6, .5, 0, .2, 1, 6.2), box("w4b", 2.6, 2.6, 0, .2, .8, 6.2), box("w4c", 2.6, 1.5, -2, .2, 3, 2.2), box("w4d", 2.6, 1.5, 2, .2, 3, 2.2),
        {"name": "t", "shape": "cube", "position": [rx-1, th+.5, rz+1], "scale": [1.4, .8, .9], "base_color": [.25, .12, .05], "body": "none"},
        {"name": "s", "shape": "sphere", "position": [rx-1, th+1.2, rz+1], "scale": [.5, .5, .5], "base_color": [.1, .2, .5], "body": "none"},
        {"name": "c", "shape": "cube", "position": [rx+.8, th+.5, rz+2.2], "scale": [.8, .8, .8], "base_color": [.5, .08, .05], "body": "none"}]})
    T("set_render_settings", {"hdr_output": False, "auto_exposure": True})
    when(15.0, "fair"); T("set_camera", {"position": [rx+1.6, th+1.7, rz-2.6], "look_at": [rx-.8, th+1.0, rz+2], "vertical_fov_degrees": 60}); T("get_textures", {"wait": True})
    time.sleep(W * 2); shot("room")
    T("set_camera", {"position": [rx-1.6, th+1.6, rz+2.6], "look_at": [rx-.5, th+2.0, rz-3], "vertical_fov_degrees": 70}); time.sleep(W); shot("room_back")
    when(23.0, "clear"); T("set_camera", {"position": [2.5, th+1.7, -20], "look_at": [0, th+1.6, 30], "vertical_fov_degrees": 60}); time.sleep(W * 2); shot("night")
    T("set_camera", {"position": [2.5, th+1.7, -8], "look_at": [9, th+2.0, 4], "vertical_fov_degrees": 60}); time.sleep(W); shot("night_right")
    T("set_camera", {"position": [2.5, th+1.7, -8], "look_at": [-9, th+2.0, 4], "vertical_fov_degrees": 60}); time.sleep(W); shot("night_left")
    print("patch: passes", {a: round(b, 3) for a, b in e.gpu_passes(60).items() if "gi" in a or "light" in a}, e.last_frame().get("gi"), e.last_frame().get("voxels"), flush=True)
    if os.environ.get("PATCH_OFF"):
        T("set_render_settings", {"gi": False}); time.sleep(3); shot("night_left_nogi")
finally: e.close()
print("DONE", flush=True)
