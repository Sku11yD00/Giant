"""Shaded and open outdoor walls at fixed exposure (GI bounce light). python -I tools/shade_wall_probe.py <unzipped editor folder> <outdir> <tag>
Scene as shade1 (60 m grey cube x -60..0, z -30..30 on grey 0.3 ground, sun from the west).
Views of the shaded +X face straight on; vertical brightness profile up the wall per debug view and toggle."""
import json, math, os, sys, time
from PIL import Image
PKG = os.path.abspath(sys.argv[1]); OUTD = os.path.abspath(sys.argv[2]); TAG = sys.argv[3]
sys.path.insert(0, PKG)
from gate_common import Editor  # noqa
os.makedirs(OUTD, exist_ok=True)
SHOTS = os.path.join(PKG, "screenshots"); OUT = os.path.join(OUTD, f"{TAG}.json")
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
ed = Editor(os.path.join(PKG, "giant_editor.exe"), ["--background", "--muted"], "shade2_" + TAG, timeout=330, cwd=PKG, env=env)
t = ed.tool
V = {"tag": TAG, "shader_dir": os.environ.get("GIANT_SHADER_DIR"), "errors": [], "rows": []}
T0 = time.time()
save = lambda: json.dump(V, open(OUT, "w", encoding="utf-8"), indent=1, default=str)
def lin(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
def find_png(fn):
    for _ in range(150):
        c = [f for f in os.listdir(SHOTS) if f.startswith(fn) and f.endswith(".png")] if os.path.isdir(SHOTS) else []
        if c: time.sleep(0.15); return os.path.join(SHOTS, sorted(c)[-1])
        time.sleep(0.1)
N = [0]
def grab(name):
    N[0] += 1; fn = f"shade2_{TAG}_{N[0]}_"; t("capture_screenshot", {"max_width": 1600, "file_name": fn}); p = find_png(fn)
    dst = os.path.join(OUTD, f"{name}.png"); os.replace(p, dst)
    return Image.open(dst).convert("RGB")
def px(im, u, v, r=6):
    u, v = int(u), int(v); W, Hh = im.size
    pts = [im.getpixel((min(W-1, max(0, x)), min(Hh-1, max(0, y)))) for x in range(u - r, u + r + 1) for y in range(v - r, v + r + 1)]
    s = [sum(p[i] for p in pts) / len(pts) for i in range(3)]
    l = [lin(c) for c in s]
    return {"srgb": [round(c, 1) for c in s], "Y": round(0.2126*l[0] + 0.7152*l[1] + 0.0722*l[2], 4), "b_r": round(l[2] / max(l[0], 1e-5), 2)}
try:
    t("set_window_size", {"width": 1600, "height": 900})
    t("new_scene")
    t("create_terrain", {"from": [-300, -300], "to": [299, 299], "samples": 128})
    t("set_terrain_material", {"base_color": [0.3, 0.3, 0.3], "roughness": 1.0})
    H = round(t("get_terrain", {"points": [[0, 0]]})["heights"][0], 3); V["ground_h"] = H
    try: t("set_time", {"on": False})
    except Exception as ex: V["errors"].append(repr(ex))
    t("create_entity", {"name": "Shade cube", "shape": "cube", "position": [-30.0, H + 30.0, 0.0], "scale": [60.0, 60.0, 60.0],
                        "base_color": [0.5, 0.5, 0.5], "roughness": 1.0})
    t("create_entity", {"name": "Small box", "shape": "cube", "position": [-30.0, H + 1.5, 120.0], "scale": [6.0, 3.0, 6.0],
                        "base_color": [0.5, 0.5, 0.5], "roughness": 1.0})
    try: t("select", {"ids": []})
    except Exception: pass
    t("set_weather", {"ground_level": H, "weather_seconds": 5000.0, "preset": "fair", "cloud_cover": 0.0})
    t("set_render_settings", {"auto_exposure": False, "bloom": False, "tone_mapper": "linear"}); t("set_lighting", {"exposure": 1.0})
    FOV = 60.0; F = 450 / math.tan(math.radians(FOV / 2))
    def look(pos, at): t("set_camera", {"position": pos, "look_at": at, "vertical_fov_degrees": FOV})
    def profile(im, cam, d, heights, x_off=0.0):
        out = {}
        for h in heights:   # wall point at height h straight ahead d m away; camera looks horizontally
            v = 450 - F * (h - (cam[1] - H)) / d
            if 0 <= v < 900: out[str(h)] = px(im, 800 + F * x_off / d, v)
        return out
    def shoot(label, el, view="lit", extra=None):
        t("set_lighting", {"sun_elevation_degrees": el, "sun_azimuth_degrees": 270.0})
        t("set_render_settings", dict({"debug_view": view}, **(extra or {})))
        time.sleep(3.0)
        row = {"label": label, "sun": el, "view": view, "extra": extra}
        # big cube, shaded +X face straight on from 45 m: heights 0.1 .. 25 m
        cam = [45.0, H + 1.7, 0.0]; look(cam, [0.0, H + 1.7, 0.0]); time.sleep(1.5); im = grab(f"{label}_far")
        row["far"] = profile(im, cam, 45.0, [0.1, 0.3, 0.6, 1, 2, 4, 7, 10, 15, 20, 25])
        row["far_ground"] = {str(x): px(im, 800, 450 + F * 1.7 / x) for x in (2, 5, 10, 20, 30)}
        cam = [8.0, H + 1.7, 0.0]; look(cam, [0.0, H + 1.7, 0.0]); time.sleep(1.5); im = grab(f"{label}_near")
        row["near"] = profile(im, cam, 8.0, [0.1, 0.3, 0.6, 1, 2, 3, 4, 5])
        # small box (3 m): its shaded +X face from 10 m
        cam = [-27.0 + 10.0, H + 1.5, 120.0]; look(cam, [-27.0, H + 1.5, 120.0]); time.sleep(1.5); im = grab(f"{label}_small")
        row["small"] = profile(im, cam, 10.0, [0.1, 0.3, 0.6, 1, 1.5, 2, 2.5, 2.9])
        # a wall lit by open sky only for scale: the cube's sunlit-free +Z face? use north face -Z (side on to the sun)
        cam = [-30.0, H + 1.7, -45.0]; look(cam, [-30.0, H + 1.7, 0.0]); time.sleep(1.5); im = grab(f"{label}_north")
        row["north"] = profile(im, cam, 15.0, [0.1, 0.6, 2, 7, 15])
        V["rows"].append(row); save(); print(label, round(time.time() - T0), flush=True)
    for el in (60, 30):
        for view in ("lit", "lighting", "bounce_light"):
            shoot(f"s{el}_{view}", el, view)
    shoot("s60_noao", 60, "lighting", {"ambient_occlusion": False})
    shoot("s60_nosmooth", 60, "lighting", {"ambient_occlusion": True, "gi_smooth_cones": False})
    shoot("s60_nogi", 60, "lighting", {"gi_smooth_cones": True, "gi": False})
    t("set_render_settings", {"gi": True, "debug_view": "lit"})
except Exception as ex:
    V["errors"].append(repr(ex)); print("ERROR", ex, flush=True)
finally:
    V["total_seconds"] = round(time.time() - T0); save()
    try: ed.close()
    except Exception as ex: print("close", ex)
    print("done", V["total_seconds"], flush=True)
