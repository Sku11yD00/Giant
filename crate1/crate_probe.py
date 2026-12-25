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
    # A sealed box where the in and out probe stands its 0.25 m one, on ground of the same height in the voxels.
    t, bx, bz, fb, ih = 0.25, -51.0, -45.0, G + 0.33 + 0.25, 2.6
    def cube(name, x, y, z, sx, sy, sz, c):
        return {"name": name, "shape": "cube", "position": [round(x, 4), round(y, 4), round(z, 4)],
                "scale": [round(sx, 4), round(sy, 4), round(sz, 4)], "base_color": c, "roughness": 0.85}
    pl, ro = [0.75, 0.72, 0.65], [0.35, 0.18, 0.12]
    tool("create_entities", {"entities": [
        cube("floor", bx, fb - t / 2 - 0.05, bz, 3 + 2 * t, t + 0.1, 3 + 2 * t, pl), cube("roof", bx, fb + ih + t / 2, bz, 3 + 2 * t, t, 3 + 2 * t, ro),
        cube("w", bx - 1.5 - t / 2, fb + ih / 2, bz, t, ih, 3 + 2 * t, pl), cube("e", bx + 1.5 + t / 2, fb + ih / 2, bz, t, ih, 3 + 2 * t, pl),
        cube("n", bx, fb + ih / 2, bz - 1.5 - t / 2, 3, ih, t, pl), cube("s", bx, fb + ih / 2, bz + 1.5 + t / 2, 3, ih, t, pl)]})
    tool("set_render_settings", {"auto_exposure": False, "bloom": False, "tone_mapper": "linear"})
    ed.hover(240)
    for view, (eye, look) in {"crates": ((22.0, G + 2.2, 10.0), (30.0, G + 1.0, 0.0)),
                              "close": ((26.5, G + 1.6, 6.0), (28.0, G + 1.0, 2.0)),
                              "box": ((bx - 0.6, fb + 1.5, bz - 0.6), (bx + 1.5, fb + 2.6, bz + 1.5)),
                              "foot": ((bx - 0.6, fb + 1.5, bz - 0.6), (bx + 1.5, fb + 0.3, bz))}.items():
        tool("set_camera", {"position": list(eye), "look_at": list(look)})
        ed.hover(150)
        modes = MODES if tag in ("N", "X1", "X5") and view in ("crates", "close") else {"bounce": MODES["bounce"]}
        for name, change in modes.items():
            tool("set_render_settings", {**OFF, **change})
            ed.hover(60)
            tool("capture_screenshot", {"max_width": 1600, "file_name": f"crate_{tag}_{view}_{name}"})
    tool("set_render_settings", OFF)
finally:
    ed.close()
for f in glob.glob(os.path.join(pkg, "screenshots", f"crate_{tag}_*.png")):
    shutil.move(f, os.path.join(out, os.path.basename(f)))
print("crate_probe: done", tag)
