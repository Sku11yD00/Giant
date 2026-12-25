"""crate_probe.py <package folder> <out folder> <tag>: the grime probe's stacked crates, each light by itself
(GIANT_SHADER_DIR in the environment picks the shaders)."""
import glob, os, shutil, sys
pkg, out, tag = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
extra = sys.argv[4:]
sys.path.insert(0, pkg)
os.environ["SDL_AUDIO_DRIVER"] = "dummy"
from gate_common import Editor  # noqa: E402
exe = os.path.join(pkg, "giant_editor.exe")
if not os.path.exists(exe):
    exe = os.path.join(pkg, "giant_editor")
os.makedirs(out, exist_ok=True)
ed = Editor(exe, extra, "crate_probe", timeout=900, cwd=pkg)
tool = ed.tool
G = 10.0
OFF = {"debug_view": "lit", "gi": True, "ambient_occlusion": True, "contact_shadows": True}
MODES = {"lit": {}, "lighting": {"debug_view": "lighting"}, "bounce": {"debug_view": "bounce_light"},
         "filter": {"debug_view": "shadow_filter"}, "no_ao": {"debug_view": "lighting", "ambient_occlusion": False},
         "no_contact": {"debug_view": "lighting", "contact_shadows": False}, "no_gi": {"debug_view": "lighting", "gi": False}}
try:
    tool("set_window_size", {"width": 1600, "height": 900})
    tool("new_scene")
    tool("create_terrain", {"from": [-128, -128], "to": [127, 127], "samples": 64, "height": G})
    tool("set_terrain_material", {"base_color": [0.3, 0.27, 0.2], "roughness": 0.95})
    tool("set_time", {"on": False})
    things = []
    for i in range(5):
        for j in range(4):
            for level in range(2):
                yaw = ((i * 7 + j * 3 + level * 5) % 9 - 4) * 2.5
                things.append({"name": f"crate{i}_{j}_{level}", "shape": "cube", "scale": [1.0, 1.0, 1.0],
                               "position": [26.0 + 1.1 * i, G + 0.5 + level, -1.0 + 1.1 * j],
                               "rotation": {"yaw": yaw}, "base_color": [0.42, 0.3, 0.18], "roughness": 0.8, "surface": "wood"})
    tool("create_entities", {"entities": things})
    ed.hover(240)
    for view, (eye, look) in {"crates": ((22.0, G + 2.2, 10.0), (30.0, G + 1.0, 0.0)),
                              "close": ((26.5, G + 1.6, 6.0), (28.0, G + 1.0, 2.0))}.items():
        tool("set_camera", {"position": list(eye), "look_at": list(look)})
        ed.hover(120)
        for name, change in MODES.items():
            tool("set_render_settings", {**OFF, **change})
            ed.hover(60)
            tool("capture_screenshot", {"max_width": 1600, "file_name": f"crate_{tag}_{view}_{name}"})
    tool("set_render_settings", OFF)
finally:
    ed.close()
for f in glob.glob(os.path.join(pkg, "screenshots", f"crate_{tag}_*.png")):
    shutil.move(f, os.path.join(out, os.path.basename(f)))
print("crate_probe: done", tag)
