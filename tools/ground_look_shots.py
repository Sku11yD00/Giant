"""Pictures of ground texture sets (scans) in Giant, to lay beside the same sets in the engine
they were made for (tools/unreal_ground_ref.py takes those, same views and sun).

    python ground_look_shots.py <path to giant_editor.exe> [editor options]

Env: GROUND_SETS: a folder with one folder a surface (unpacked texture sets: local test files,
never committed), GROUND_TILING metres a repeat (default 2), GROUND_RELIEF metres (default 0.3;
0: none), GROUND_ONLY: surface names to take, comma separated (default all, at most 8),
GROUND_WEATHER: the weather preset the sky comes from (default clear; none: the flat sky colours),
GROUND_SCAN=1: also as set_terrain_layer_scan lays the folder (the scan's own size and height: the "scan" pictures),
GROUND_PATCH_EDGES: with GROUND_SCAN, the scan again with its patches' edges that wide (repeats, comma
separated: 0.06,0.12), views down, stand and graze,
GROUND_DIAG=1: after the plain views, the same with one light or setting changed at a time.
Run beside gate_common.py. Pictures go to screenshots/ground_<surface>_<view>[_<variant>].png;
the views and the sun are printed, and written to ground_views.json for the other engine."""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

# (name, eye, look at): metres, y up, the ground at y = 0.
BLOCK = ([20.0, 2.0, 0.0], [4.0, 4.0, 4.0])  # (where, how big: metres)
VIEWS = [
    ("down", [0.0, 3.0, 0.0], [0.0, 0.0, 0.05]),        # straight down from 3 m: colour and sharpness
    ("stand", [0.0, 1.7, -6.0], [0.0, 0.0, 4.0]),       # a standing eye looking at the ground ahead
    ("graze", [3.0, 0.4, -2.0], [0.0, 0.1, 3.0]),       # a low eye along the ground: relief, gloss
    ("far", [0.0, 1.7, -6.0], [0.0, 1.0, 200.0]),       # a standing eye to the horizon: the repeat
    ("sun", [0.0, 1.2, 5.0], [0.0, 0.0, -3.0]),         # against the sun: highlights
    # A 4 m block at x 20 throws its shadow here: how dark and what colour the sky alone leaves the ground.
    ("shade", [19.0, 3.0, -4.5], [19.0, 0.0, -4.45]),
]
SUN = {"sun_elevation_degrees": 40.0, "sun_azimuth_degrees": 150.0}
FOV = 60.0  # the editor camera's vertical field of view, degrees


def find(folder, words, here):
    for root, _, names in os.walk(folder):
        for name in sorted(names):
            low = name.lower()
            if low.endswith((".png", ".jpg", ".jpeg")) and any(w in low for w in words):
                return os.path.relpath(os.path.join(root, name), here).replace("\\", "/")
    return ""


def main() -> int:
    here = os.getcwd()
    base = os.path.abspath(os.environ["GROUND_SETS"])
    tiling = float(os.environ.get("GROUND_TILING", "2"))
    relief = float(os.environ.get("GROUND_RELIEF", "0.3"))
    only = [s for s in os.environ.get("GROUND_ONLY", "").split(",") if s]
    surfaces = sorted(d for d in os.listdir(base) if os.path.isdir(os.path.join(base, d)))
    surfaces = [s for s in surfaces if not only or s in only][:8]
    editor = Editor(sys.argv[1], sys.argv[2:], "ground_look_shots", timeout=1800, cwd=here)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"ground: {info['adapter']} ({info['backend']})", flush=True)
        tool("new_scene")
        tool("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64,
                                "hills": {"base": 0, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 1}})
        tool("set_lighting", SUN)
        weather = os.environ.get("GROUND_WEATHER", "clear")
        if weather != "none":  # (none: the flat sky colours of set_lighting, as a scene without weather has)
            tool("set_weather", {"preset": weather, "changes": 0})
        tool("create_entity", {"name": "shade block", "shape": "cube", "position": BLOCK[0], "scale": BLOCK[1]})
        light = tool("get_lighting")
        y = tool("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0] or 0.0
        with open(os.path.join(here, "ground_views.json"), "w") as f:
            json.dump({"views": VIEWS, "fov_vertical_degrees": FOV, "tiling": tiling, "relief": relief,
                       "lighting": light, "ground_y": y, "block": BLOCK, "weather": weather}, f, indent=1)
        print(f"ground: lighting {json.dumps(light)}", flush=True)

        def wait():
            t0 = time.monotonic()
            while time.monotonic() - t0 < 240:
                editor.hover(60)
                try:
                    pending = tool("get_textures").get("pending")
                    r = tool("get_terrain").get("relief") or {}
                except Exception:  # noqa: BLE001
                    return
                if not pending and not r.get("building"):
                    return

        def shots(surface, variant, only=()):
            for name, eye, look in VIEWS:
                if only and name not in only:
                    continue
                tool("set_camera", {"position": [eye[0], y + eye[1], eye[2]], "look_at": [look[0], y + look[1], look[2]]})
                editor.hover(240)
                file = f"ground_{surface}_{name}" + (f"_{variant}" if variant else "")
                tool("capture_screenshot", {"max_width": 3840, "file_name": file})
                print(f"ground: took {file}", flush=True)

        def diagnose(surface, plain):
            """Where the look comes from (GROUND_DIAG=1): the plain views again with one thing changed
            at a time, each put back after its pictures."""
            def step(name, change, back):
                try:
                    change()
                    editor.hover(120)
                    shots(surface, "diag_" + name, ("down", "stand", "graze", "shade"))
                except Exception as e:  # noqa: BLE001
                    print(f"ground: diag {name}: {e}", flush=True)
                finally:
                    back()
                    editor.hover(60)

            def render(name, on, off):
                step(name, lambda: tool("set_render_settings", on), lambda: tool("set_render_settings", off))

            now = tool("get_render_settings")
            print(f"ground: render settings {json.dumps(now)}", flush=True)
            for view in ("diffuse_light", "specular_light", "bounce_light", "lighting"):
                render(view, {"debug_view": view}, {"debug_view": "lit"})
            render("linear", {"tone_mapper": "linear"}, {"tone_mapper": "pbr_neutral"})
            for off in ("reflections", "gi", "ambient_occlusion", "physical_sky", "bloom", "auto_exposure",
                        "contact_shadows"):
                if now.get(off, True):
                    render("no_" + off, {off: False}, {off: True})
            step("no_ambient", lambda: tool("set_lighting", {"ambient_intensity": 0.0}),
                 lambda: tool("set_lighting", {"ambient_intensity": light.get("ambient_intensity", 0.6)}))
            maps = plain["maps"]
            for name, without in (("no_rough_ao", ("roughness", "roughness_metal", "occlusion")), ("no_normal", ("normal",))):
                less = dict(plain, maps={k: v for k, v in maps.items() if k not in without})

                def put(layer=less):
                    tool("set_terrain_layers", {"layers": [layer]})
                    wait()

                def put_back():
                    tool("set_terrain_layers", {"layers": [plain]})
                    wait()

                step(name, put, put_back)

        for surface in surfaces:
            folder = os.path.join(base, surface)
            col = find(folder, ("basecolor", "albedo", "diffuse"), here)
            if not col:
                print(f"ground: {surface}: no colour image, left out", flush=True)
                continue
            maps = {"base_color": col}
            nor = find(folder, ("normal",), here)
            orm = find(folder, ("_orm", "_arm"), here)
            rgh = find(folder, ("_roughness.",), here)
            amb = find(folder, ("_ao", "occlusion"), here)
            rel = find(folder, ("displacement", "height"), here)
            if nor:
                maps["normal"] = nor
            if orm:
                maps["roughness_metal"] = orm
            elif rgh:
                maps["roughness"] = rgh
            if amb:
                maps["occlusion"] = amb
            layer = {"base_color": [1, 1, 1], "tiling": tiling, "maps": maps, "min_slope": 0, "max_slope": 90}
            print(f"ground: {surface}: {json.dumps(maps)} relief image {rel or 'none'}", flush=True)
            # As it ships: patches and far tiling on, relief where the set has a height image.
            full = dict(layer)
            if rel and relief > 0.0:
                full.update({"relief": relief, "relief_map": rel})
                tool("set_terrain_relief", {"on": True, "detail": 6, "reach": 1})
            tool("set_terrain_layers", {"layers": [full]})
            wait()
            shots(surface, "")
            # Against the other engine's plain tiled plane: no relief, images one way everywhere.
            tool("set_terrain_relief", {"on": False})
            plain = dict(layer, patches=False, far_tiling=1)
            tool("set_terrain_layers", {"layers": [plain]})
            wait()
            shots(surface, "plain")
            if os.environ.get("GROUND_SCAN"):
                # As set_terrain_layer_scan lays it: the size and height the scan's own json says.
                tool("set_terrain_relief", {"on": True, "detail": 6, "reach": 1})
                tool("set_terrain_layers", {"layers": []})
                laid = tool("set_terrain_layer_scan", {"folder": os.path.relpath(folder, here).replace("\\", "/")})
                print(f"ground: {surface}: scan {json.dumps(laid['scan'])}", flush=True)
                wait()
                shots(surface, "scan")
                # The same with the patches' edges at other widths (repeats): "scan_edge060" for 0.06.
                for edge in [float(e) for e in os.environ.get("GROUND_PATCH_EDGES", "").split(",") if e]:
                    layers = tool("get_terrain")["material"]["layers"]
                    layers[-1]["patch_edge"] = edge
                    tool("set_terrain_layers", {"layers": layers})
                    wait()
                    shots(surface, f"scan_edge{round(edge * 1000):03d}", only=("down", "stand", "graze"))
                tool("set_terrain_relief", {"on": False})
                tool("set_terrain_layers", {"layers": [plain]})
                wait()
            if os.environ.get("GROUND_DIAG"):
                diagnose(surface, plain)
                continue
            # The other engine's tone curve is nearer ACES than ours: the same plain views with it.
            tool("set_render_settings", {"tone_mapper": "aces"})
            shots(surface, "plain_aces")
            tool("set_render_settings", {"tone_mapper": "pbr_neutral"})
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
