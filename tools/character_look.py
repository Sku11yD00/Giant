"""Quick reflections on a character of one's own (CHARACTER: its file), before and after, 1x and 100x (LOCAL ONLY, never commit). usage: python her.py <build> <out>"""
import os, sys, json, traceback
BUILD, OUT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
sys.path[:0] = [BUILD, os.path.join(BUILD, "tools")]
from gate_common import Editor
from PIL import Image, ImageDraw
CHAR = os.environ["CHARACTER"]
os.makedirs(OUT, exist_ok=True)
e = Editor(os.path.join(BUILD, "giant_editor.exe"), ["--muted", "--background"], "her", timeout=780, cwd=OUT, env=dict(os.environ, SDL_AUDIO_DRIVER="dummy"))
T = e.tool; log = {}
def say(*a): print(*a, flush=True)
BOX = (484, 98, 1476, 700)
def shot(name):
    assert "." not in name
    e.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": name}})
    p = os.path.join(OUT, "screenshots", name + ".png")
    return Image.open(p if os.path.exists(p) else os.path.join(OUT, name + ".png")).convert("RGB").crop(BOX)
def mean(im): d = list(im.resize((248, 150)).getdata()); return [round(sum(p[k] for p in d) / len(d), 1) for k in range(3)]
def sheet(name, ims, cols):
    w, h = ims[0][1].size; rows = (len(ims) + cols - 1) // cols; s = Image.new("RGB", (cols * (w + 4), rows * (h + 4)))
    for i, (t, im) in enumerate(ims):
        im = im.copy(); ImageDraw.Draw(im).text((8, h - 16), t, fill=(255, 255, 0)); s.paste(im, ((i % cols) * (w + 4), (i // cols) * (h + 4)))
    s.save(os.path.join(OUT, "sheet_%s.jpg" % name), quality=92)
def gpu():
    try: return T("get_engine_info", {}).get("gpu")
    except Exception as x: return str(x)[:80]
try:
    T("set_window_size", {"width": 1920, "height": 1080}); T("set_render_settings", {"auto_exposure": False})
    T("set_weather", {"preset": "clear", "wind_speed": 0})
    imp = T("import_mesh", {"path": CHAR}); parts = [p["name"] for p in imp.get("parts", [])]
    say("NOTES", json.dumps({k: v for k, v in imp.items() if k in ("notes", "warnings", "messages")}, default=str)[:2500])
    her = T("create_entity", {"name": "Her", "shape": "mesh", "mesh": CHAR, "position": [0, 0, 0], "body": "fixed"})["id"]
    T("simulate", {"on": True}); T("set_growth_pulse", {"sound": 0, "shake": 0}); e.hover(60); T("get_textures", {"wait": True})
    c = [c for c in T("get_hit_zones", {"id": her})["capsules"] if "head" in c["bone"].lower()][0]; hd = [(c["a"][k] + c["b"][k]) / 2 for k in range(3)]; say("HEAD", hd, "PARTS", parts)
    at = lambda *a: [hd[k] + a[k] for k in range(3)]
    eyes = [p for p in parts if "cornea" in p.lower()] or [p for p in parts if "eye" in p.lower() and "lash" not in p.lower() and "occl" not in p.lower()]
    hair = [p for p in parts if any(w in p.lower() for w in ("hair", "braid", "bang", "scalp", "strand"))]; say("EYES", eyes, "HAIR", hair)
    def each(names, key, look):
        a = {"id": her, "parts": {n: {key: look} for n in names if n != parts[0]}}
        if parts[0] in names: a[key] = look
        return a
    def back(names): T("set_entity", {"id": her, "parts": {n: None for n in names if n != parts[0]}}); e.hover(10)
    T("set_time", {"on": False}); scale = 1
    from glass_probe import cube
    walls = []
    def room(k):
        """Things to be mirrored, all round her at her size: the first run had nothing there, so nothing to differ."""
        if walls: T("delete_entities", {"ids": list(walls)})
        walls.clear()
        for what in (cube("floor", (0, -0.1 * k, 0), (9 * k, 0.2 * k, 9 * k), [0.55, 0.5, 0.45], 0.45),
                     cube("red", (-1.7 * k, 1.3 * k, 0.4 * k), (0.2 * k, 2.6 * k, 3.2 * k), [0.8, 0.06, 0.04], 0.9),
                     cube("blue", (2.4 * k, 1.3 * k, 0.4 * k), (0.2 * k, 2.6 * k, 3.2 * k), [0.06, 0.12, 0.8], 0.9),
                     cube("white", (0.5 * k, 0.7 * k, 2.6 * k), (2.6 * k, 1.4 * k, 0.2 * k), [0.9, 0.9, 0.88], 0.9),
                     cube("back", (0, 1.3 * k, -2.2 * k), (4.0 * k, 2.6 * k, 0.2 * k), [0.1, 0.5, 0.12], 0.9)):
            walls.append(T("create_entity", dict(what, body="none"))["id"])
    from PIL import ImageChops, ImageStat
    LIGHTS = (("front", 180, 10), ("side", 90, 25), ("high", 200, 60), ("behind", 0, 10))
    VIEWS = (("eye", (0.034, -0.008, 0.42), (0.034, -0.008, 0.07), 14), ("face", (0, -0.03, 1.2), (0, -0.03, 0.07), 24), ("hair", (1.0, 0.02, 0.5), (0.0, 0.02, 0.0), 24))
    for size in (1, 100):
        room(size)
        if size != 1:
            T("simulate", {"on": False}); T("set_entity", {"id": her, "scale": [size] * 3}); T("simulate", {"on": True}); T("set_growth_pulse", {"sound": 0, "shake": 0}); e.hover(90); T("get_textures", {"wait": True})
            c = [c for c in T("get_hit_zones", {"id": her})["capsules"] if "head" in c["bone"].lower()][0]; hd = [(c["a"][k] + c["b"][k]) / 2 for k in range(3)]; say("HEAD", size, hd)
        e.hover(600)
        say("SETTLED", size, "voxel passes", {k: v for k, v in e.gpu_passes(10).items() if k in ("gi", "voxels", "shading")})
        ims = []
        for view, cam, look, fov in VIEWS:
            T("set_camera", {"position": [hd[k] + cam[k] * size for k in range(3)], "look_at": [hd[k] + look[k] * size for k in range(3)], "vertical_fov_degrees": fov})
            for lname, az, el in LIGHTS:
                T("set_lighting", {"sun_elevation_degrees": el, "sun_azimuth_degrees": az}); e.hover(150); pair = []
                for q in (False, True, False):
                    T("set_render_settings", {"quick_reflections": q}); e.hover(15); pair.append(shot("%s_%s_%d_%d_%d" % (view, lname, size, q, len(pair))))
                T("set_render_settings", {"reflections": False}); e.hover(15); none = shot("%s_%s_%d_none" % (view, lname, size))
                T("set_render_settings", {"reflections": True, "quick_reflections": True}); e.hover(5)
                far = lambda a, b: (lambda d: [round(sum(ImageStat.Stat(d).mean) / 3, 3), max(x[1] for x in d.getextrema())])(ImageChops.difference(a, b))
                log["%s_%s_x%d" % (view, lname, size)] = {"before_after": far(pair[0], pair[1]), "before_again": far(pair[0], pair[2]), "no_reflections": far(pair[0], none)}
                ims += [("%s %s x%d: before" % (view, lname, size), pair[0]), ("after", pair[1])]
        sheet("her_x%d" % size, ims, 4); say("OK", size)
    ent = T("get_entity", {"id": her}); json.dump({"entity": ent, "import": imp}, open(os.path.join(OUT, "entity.json"), "w"), indent=1, default=str)
    say("GPU", str(gpu())[:300]); say("DONE")
except Exception: say("ERR", traceback.format_exc()[-1500:])
finally:
    json.dump(log, open(os.path.join(OUT, "tear.json"), "w"), indent=1); say(json.dumps(log)); e.close(); say("closed")
