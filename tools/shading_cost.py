"""What the shading pass spends its time on: each feature off in turn, at 1920 x 1080 (and 2560 x 1440 for the
base alone). usage: python shading_cost.py <build folder> <out folder> [editor options]. About 5 minutes."""
import os, sys, tempfile, traceback
BUILD, OUT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
sys.path[:0] = [BUILD, os.path.join(BUILD, "tools")]
os.environ.setdefault("SDL_AUDIO_DRIVER", "dummy")
import sandbox
from foliage_probe import foliage_layers
from gate_common import Editor
from gate_person import write_person
from graphics_cost_probe import PLACES
from n2_gate import set_resolution
KNOBS = {
    "nothing (noise)": {},
    "reflections off": {"reflections": False}, "reflections nearest voxel": {"smooth_reflections": False},
    "blurry screen reflections off": {"glossy_reflections": False}, "screen reflections off": {"screen_space_reflections": False},
    "planar mirrors off": {"planar_reflections": False},
    "sun shadows off": {"shadows": False}, "hard sun edges": {"shadow_softness": 0.0}, "contact shadows off": {"contact_shadows": False},
    "lamps off": {"local_lights": False}, "lamp shadows off": {"local_shadows": False}, "lamp occlusion off": {"light_occlusion": False},
    "bounce light off": {"gi": False}, "bounce at full size": {"half_size_bounce": False}, "bounce nearest": {"gi_smooth_cones": False},
    "near light off": {"near_light": False}, "occlusion off": {"ambient_occlusion": False}, "character occlusion off": {"character_occlusion": False},
    "multisampling off": {"multisampling": False}, "edge smoothing off": {"antialiasing": False}, "specular smoothing off": {"specular_antialiasing": False},
    "skin scatter off": {"subsurface_scattering": False}, "skin relief off": {"skin_relief": False},
    "grime off": {"grime": False}, "clouds' shadows off": {"cloud_shadows": False}, "air light off": {"air_light": False},
    "foliage off": {"foliage": False}, "far field near": {"far_field_distance": 1500.0}, "sky plain": {"physical_sky": False},
}
SHADE = ("shading", "edge surfaces")
def main():
    os.makedirs(OUT, exist_ok=True)
    e = Editor(os.path.join(BUILD, "giant_editor.exe" if os.name == "nt" else "giant_editor"), ["--no-vsync", "--muted", *sys.argv[3:]], "shading_cost", timeout=1500, cwd=OUT)
    tool = e.tool; real = e.real_gpu(); wait, count = (15, 15) if real else (1, 1)
    def passes(n=count):
        e.hover(wait); return e.gpu_passes(n)
    shade = lambda p: sum(p.get(k, 0.0) for k in SHADE)
    try:
        with tempfile.TemporaryDirectory() as folder:
            print("adapter", tool("get_engine_info")["adapter"], flush=True)
            sandbox.build_town(tool); tool("set_render_settings", {"lod_error_pixels": 1.0, "auto_exposure": False}); foliage_layers(tool, folder)
            person = os.path.join(folder, "person.glb"); write_person(person)
            ground = tool("get_terrain", {"points": [[1.5, 30.0]]})["heights"][0] or 0.0
            looks = {"skin": {"base_color": [0.78, 0.57, 0.46], "roughness": 0.5, "skin": {"scatter": 0.012}}, "clothes": {"base_color": [0.1, 0.12, 0.3], "roughness": 0.5},
                     "eye": {"base_color": [0.9, 0.9, 0.88], "roughness": 0.1, "eye": {"iris_radius": 0.3, "iris_color": [0.1, 0.3, 0.5]}}}
            first = tool("import_mesh", {"path": person})["parts"][0]["name"]; own = looks.pop(first)
            tool("create_entity", {"name": "Person", "shape": "mesh", "mesh": person, "position": [1.5, ground, 30.0], "body": "none", **own, "parts": looks})
            places = [*PLACES.items(), ("face close", ((1.5, 1.68, 30.55), (1.5, 1.64, 30.0), 14.0, "fair"))]
            e.hover(300 if real else 3)
            knobs = KNOBS if real else dict(list(KNOBS.items())[:3])
            usual = tool("get_render_settings")
            for name, change in list(knobs.items()):
                for k in change:
                    if k not in usual: print("UNKNOWN", name, k, flush=True); knobs.pop(name, None)
            for size in ((2560, 1440), (1920, 1080)) if real else ((640, 360),):
                print("SIZE", set_resolution(e, *size), flush=True)
                for place, (at, look, hour, weather) in places:
                    h = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
                    tool("set_time", {"on": True, "hours": hour}); tool("set_weather", {"preset": weather, "changes": 0})
                    tool("set_camera", {"position": [at[0], (h[0] or 0.0) + at[1], at[2]], "look_at": [look[0], (h[1] or 0.0) + look[1], look[2]]})
                    e.hover(400 if real else 2)
                    base = passes(25 if real else 1)
                    print(f"\nPLACE {place} shading {shade(base):.3f} of {sum(base.values()):.2f} ms", flush=True)
                    print("  passes: " + ", ".join(f"{k} {v:.2f}" for k, v in sorted(base.items(), key=lambda p: -p[1]) if v >= 0.03), flush=True)
                    if size[0] == 2560: continue
                    try: e.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": "shade_" + place.replace(" ", "_").replace("'", "")}})
                    except Exception as x: print("no picture:", x)
                    for name, change in knobs.items():
                        if change: tool("set_render_settings", change)
                        off = passes()
                        if change: tool("set_render_settings", {k: usual[k] for k in change})
                        again = passes()
                        print(f"  {name}: shading {(shade(base) + shade(again)) / 2 - shade(off):+.3f}, frame {(sum(base.values()) + sum(again.values())) / 2 - sum(off.values()):+.3f}", flush=True)
                        base = again
        print("DONE", flush=True)
    except Exception: print("ERR", traceback.format_exc()[-1500:], flush=True)
    finally: e.close(); print("closed", flush=True)
main()
