#!/usr/bin/env python3
"""Skyscraper culling stress probe: a tower of FLOORS storeys, each a ring of furnished rooms round a
corridor and an open stair shaft, props everywhere, a lamp in every room; tries to make the culling draw
what walls and floors hide, and the lamps light what walls should shade. Sections (each can be run alone:
python skyscraper_cull_probe.py exe B I):
  B  building it: the floor kit (walls with doorways, props, lamps, facade solid or glass) placed FLOORS
     times, plus one lone floor far off (the yardstick: what a view inside one storey can at most need);
     the placing timed, the frames after it
  I  inside, still views (an office facing its inner wall, the corridor's long side, up the stair shaft,
     down at the floor, out of a window): what was drawn (instances, clusters, triangles), what the
     occlusion hid, the lamps shaded and casting; occlusion culling on and off; the same view in the lone
     floor beside it (drawn here / drawn there says how much the walls fail to hide); the GPU's passes
  F  each floor alone: on floors 1, the middle and the top but one, the inside views with the whole tower
     shown and with only that floor shown (the others hidden): what other floors add behind the slabs
  W  walking: through the rooms, the corridor, up the stair shaft ten floors and back, frame times
  O  outside: from the street, 300 m and 1.5 km, solid facade and glass windows, by day and at night with
     every room lit; occlusion on and off
  L  light through walls: at night, one room's lamp off and its neighbours on (lamps without shadows,
     with shadows, and as many casting lamps as the tower has): any light in the dark room leaked
  E  weather: in at the street door, through an office to the corridor and out again, walking (1.4 m/s) and
     running (6 m/s), in every weather preset (clear, fair, cloudy, overcast, rain, storm, thunderheads, snow,
     blizzard, fog) at noon, and clear morning, evening and night, and a storm at night: the eye's
     exposure, the pictures' light and the frame times (the house's in/out light is the lighting thread's)
  P  popping: at night, a run (0.2 m every two frames) along the corridor, through a doorway and round an
     office, pictured every stop with lamps hidden by the depth and without (and without twice: the noise);
     a picture that differs says a lamp was hidden that lit something showing
  C  a complex: COMPLEX x COMPLEX towers, the inside views and a walk again
One row a view to skyscraper_out/rows.jsonl, pictures to screenshots/sky_*.png, a summary at the end.

    python skyscraper_cull_probe.py giant_editor.exe [sections] [--backend null --hidden ...]"""
import json
import math
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, decode_png, frame_stats, worst_frame  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

FLOORS = int(os.environ.get("SKY_FLOORS", "40"))
# Modular tiles: every wall, slab and facade piece longer than this many metres is cut into pieces no
# longer (as a game's modular kit builds a floor), so each has bounds of its own (0: whole pieces).
TILE = float(os.environ.get("SKY_TILE", "0"))
COMPLEX = int(os.environ.get("SKY_COMPLEX", "3"))
STOREY = 3.6          # floor to floor
SLAB = 0.3
SIDE = 36.0           # the footprint's side (a square tower)
CORE = 8.0            # the stair shaft's side, open top to bottom
RING = 2.4            # the corridor round the core
ROOMS_A_SIDE = 4      # rooms along each face: 16 a floor
WALL = 0.2
GROUND = 2048.0
LONE = (1500.0, 0.0)  # the lone floor's place
DOOR_X = -13.5        # the street door, in the south face of the ground floor (into the first office)
EYE = 1.6


def srgb_to_linear(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


LIN = [srgb_to_linear(float(i)) for i in range(256)]


def mean_light(w, h, px, box):
    x0, y0, x1, y1 = int(box[0] * w), int(box[1] * h), int(box[2] * w), int(box[3] * h)
    total, n = 0.0, 0
    for y in range(y0, y1, 2):
        row = y * w * 4
        for x in range(x0, x1, 2):
            i = row + x * 4
            total += 0.2126 * LIN[px[i]] + 0.7152 * LIN[px[i + 1]] + 0.0722 * LIN[px[i + 2]]
            n += 1
    return total / max(n, 1)


def cube(name, x, y, z, sx, sy, sz, color, **extra):
    return {"name": name, "shape": "cube", "position": [round(x, 3), round(y, 3), round(z, 3)],
            "scale": [round(sx, 3), round(sy, 3), round(sz, 3)], "base_color": color, "roughness": 0.8, **extra}


def sphere(name, x, y, z, s, color):
    return {"name": name, "shape": "sphere", "position": [round(x, 3), round(y, 3), round(z, 3)],
            "scale": [s, s, s], "base_color": color, "roughness": 0.5}


def rooms():
    """The 16 rooms of a floor: (x0, z0, x1, z1, door side x or z, door coordinate on the corridor)."""
    half, inner = SIDE / 2, CORE / 2 + RING
    out = []
    step = SIDE / ROOMS_A_SIDE
    for i in range(ROOMS_A_SIDE):
        a0, a1 = -half + i * step, -half + (i + 1) * step
        out.append((a0, inner, a1, half, "z", inner))      # south face (+z)
        out.append((a0, -half, a1, -inner, "z", -inner))   # north face
    for i in range(1, ROOMS_A_SIDE - 1):
        a0, a1 = -half + i * step, -half + (i + 1) * step
        out.append((inner, a0, half, a1, "x", inner))      # east face, between the corners
        out.append((-half, a0, -inner, a1, "x", -inner))   # west
    return out  # 8 + 4 = 12 rooms (the corners belong to the south and north rows)


def floor_kit(glass, lamps_cast=True, lamp_on=True, door_x=None):
    """One storey, its origin at the slab's foot in the middle. Walls with doorways, props, lamps."""
    half = SIDE / 2
    inner = CORE / 2 + RING
    concrete, plaster, wood, metal = [0.5, 0.5, 0.48], [0.75, 0.72, 0.66], [0.38, 0.27, 0.17], [0.3, 0.32, 0.35]
    p = []
    f = SLAB
    h = STOREY - SLAB
    # the slab, holed by the stair shaft (four pieces round it)
    c = CORE / 2
    p.append(cube("slab n", 0, SLAB / 2, -(half + c) / 2, SIDE, SLAB, half - c, concrete))
    p.append(cube("slab s", 0, SLAB / 2, (half + c) / 2, SIDE, SLAB, half - c, concrete))
    p.append(cube("slab w", -(half + c) / 2, SLAB / 2, 0, half - c, SLAB, CORE, concrete))
    p.append(cube("slab e", (half + c) / 2, SLAB / 2, 0, half - c, SLAB, CORE, concrete))
    # the stair: a flight of steps up one side of the shaft, a landing
    for s in range(12):
        p.append(cube(f"step{s}", -c + 0.6, f + (s + 0.5) * h / 12 - 0.1, -c + 0.5 + s * (CORE - 1.0) / 12, 1.2, 0.2,
                      (CORE - 1.0) / 12, concrete))
    # the core's walls (a doorway on each side so the shaft opens to the corridor)
    for k, (dx, dz, along_x) in enumerate(((0, -c, True), (0, c, True), (-c, 0, False), (c, 0, False))):
        for side in (-1, 1):
            off = side * (c + 0.75) / 2
            if along_x:
                p.append(cube(f"core{k}{side}", dx + off, f + h / 2, dz, c - 0.75, h, WALL, concrete))
            else:
                p.append(cube(f"core{k}{side}", dx, f + h / 2, dz + off, WALL, h, c - 0.75, concrete))
    # the facade: a sill and a band over it, and between them glass or a solid wall
    for k, (dx, dz, along_x) in enumerate(((0, -half, True), (0, half, True), (-half, 0, False), (half, 0, False))):
        sx, sz = (SIDE, WALL) if along_x else (WALL, SIDE)
        mid = dict(glass=True, base_color=[0.8, 0.85, 0.9], roughness=0.05) if glass else {}
        # the street door (the south face, `door_x`): 2.4 m wide, 2.6 m tall, sill and pane split round it
        spans = [(-half, half)]
        if door_x is not None and k == 1:
            spans = [(-half, door_x - 1.2), (door_x + 1.2, half)]
            p.append(cube("over door", door_x, f + 2.6 + (h - 2.6) / 2, dz, 2.4, h - 2.6, sz, concrete))
        for j, (a0, a1) in enumerate(spans):
            ln, mc = a1 - a0, (a0 + a1) / 2
            p.append(cube(f"sill{k}{j}", mc if along_x else dx, f + 0.45, dz if along_x else mc,
                          ln if along_x else sx, 0.9, sz if along_x else ln, concrete))
            p.append(cube(f"band{k}{j}", mc if along_x else dx, f + h - 0.3, dz if along_x else mc,
                          ln if along_x else sx, 0.6, sz if along_x else ln, concrete))
            pane = cube(f"pane{k}{j}", mc if along_x else dx, f + 0.9 + (h - 1.5) / 2, dz if along_x else mc,
                        ln if along_x else sx * (0.25 if glass else 1), h - 1.5,
                        sz * (0.25 if glass else 1) if along_x else ln, concrete)
            pane.update(mid)
            p.append(pane)
        # mullions every 3 m
        for m in range(13):
            a = -half + m * 3.0
            mx, mz = (a, dz) if along_x else (dx, a)
            p.append(cube(f"mull{k}_{m}", mx, f + h / 2, mz, 0.15, h, 0.15, metal))
    # corridor walls (the rooms' inner walls) with a doorway per room, and the walls between rooms
    lamps = 0
    for r, (x0, z0, x1, z1, door_axis, door_at) in enumerate(rooms()):
        cx, cz = (x0 + x1) / 2, (z0 + z1) / 2
        w, d = x1 - x0, z1 - z0
        if door_axis == "z":  # door wall along x at z = door_at
            for side in (-1, 1):
                seg = (w - 1.0) / 2
                p.append(cube(f"r{r}door{side}", cx + side * (0.5 + seg / 2), f + h / 2, door_at, seg, h, WALL, plaster))
            p.append(cube(f"r{r}lintel", cx, f + 2.2 + (h - 2.2) / 2, door_at, 1.0, h - 2.2, WALL, plaster))
            p.append(cube(f"r{r}sidea", x0, f + h / 2, cz, WALL, h, d, plaster))
        else:
            for side in (-1, 1):
                seg = (d - 1.0) / 2
                p.append(cube(f"r{r}door{side}", door_at, f + h / 2, cz + side * (0.5 + seg / 2), WALL, h, seg, plaster))
            p.append(cube(f"r{r}lintel", door_at, f + 2.2 + (h - 2.2) / 2, cz, WALL, h - 2.2, 1.0, plaster))
            p.append(cube(f"r{r}sidea", cx, f + h / 2, z0, w, h, WALL, plaster))
        # props: desks with a chair and a monitor, shelves of boxes, round things (lamps' globes, bins, plants)
        for i in range(4):
            for j in range(2):
                px = x0 + (i + 0.5) * w / 4
                pz = z0 + (j + 0.5) * d / 2
                p.append(cube(f"r{r}desk{i}{j}", px, f + 0.38, pz, 1.4, 0.05, 0.7, wood))
                p.append(cube(f"r{r}leg{i}{j}", px, f + 0.18, pz, 1.3, 0.36, 0.05, metal))
                p.append(cube(f"r{r}mon{i}{j}", px, f + 0.62, pz - 0.15, 0.55, 0.35, 0.04, [0.05, 0.05, 0.06]))
                p.append(cube(f"r{r}chair{i}{j}", px, f + 0.25, pz + 0.55, 0.45, 0.5, 0.45, metal))
                p.append(sphere(f"r{r}ball{i}{j}", px + 0.5, f + 0.55, pz, 0.3, [0.6, 0.2, 0.15]))
        for i in range(3):
            sx = x0 + 0.6 + i * 1.2
            p.append(cube(f"r{r}shelf{i}", sx, f + 1.0, z0 + 0.4 if door_axis == "z" and door_at > 0 else z1 - 0.4,
                          1.0, 2.0, 0.4, wood))
            for b in range(4):
                p.append(cube(f"r{r}box{i}{b}", sx - 0.3 + (b % 2) * 0.6, f + 0.35 + (b // 2) * 0.9,
                              z0 + 0.4 if door_axis == "z" and door_at > 0 else z1 - 0.4, 0.35, 0.3, 0.3, [0.6, 0.5, 0.35]))
        p.append(sphere(f"r{r}plant", x1 - 0.6, f + 0.5, z1 - 0.6, 0.9, [0.15, 0.4, 0.12]))
        p.append(cube(f"r{r}lamp", cx, f + h - 0.15, cz, 0.6, 0.06, 0.6, [0.9, 0.9, 0.85],
                      emissive=[4.0, 3.8, 3.4] if lamp_on else [0, 0, 0],
                      lamp={"kind": "point", "on": lamp_on, "intensity": 4.0, "range": 9.0, "color": [1.0, 0.9, 0.8],
                            "offset": [0, -1.5, 0], "source_radius": 0.2, "shadows": lamps_cast}))
        lamps += 1
    # corridor lamps, one a side
    for k, (lx, lz) in enumerate(((0, -(c + RING / 2)), (0, c + RING / 2), (-(c + RING / 2), 0), (c + RING / 2, 0))):
        p.append(cube(f"clamp{k}", lx, f + h - 0.1, lz, 0.4, 0.05, 0.4, [0.9, 0.9, 0.85],
                      emissive=[3.0, 3.0, 3.0] if lamp_on else [0, 0, 0],
                      lamp={"kind": "point", "on": lamp_on, "intensity": 2.5, "range": 10.0, "color": [1, 1, 1],
                            "offset": [0, -0.5, 0], "source_radius": 0.1, "shadows": lamps_cast}))
        lamps += 1
    return tiled(p), lamps


def tiled(pieces):
    """Cuts cubes longer than TILE metres along x and z into equal pieces no longer (TILE 0: as they are)."""
    if TILE <= 0:
        return pieces
    out = []
    for q in pieces:
        if q.get("shape") != "cube" or "lamp" in q:
            out.append(q)
            continue
        sx, sy, sz = q["scale"]
        nx, nz = max(1, math.ceil(sx / TILE - 1e-6)), max(1, math.ceil(sz / TILE - 1e-6))
        if nx == 1 and nz == 1:
            out.append(q)
            continue
        x0, y0, z0 = q["position"]
        for i in range(nx):
            for k in range(nz):
                t = dict(q)
                t["name"] = f"{q['name']}_{i}_{k}"
                t["position"] = [round(x0 - sx / 2 + (i + 0.5) * sx / nx, 3), y0, round(z0 - sz / 2 + (k + 0.5) * sz / nz, 3)]
                t["scale"] = [round(sx / nx, 3), sy, round(sz / nz, 3)]
                out.append(t)
    return out


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, letters, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("BIFWOLEPC")
    sections.add("B")  # everything stands on the tower
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "skyscraper_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "skyscraper_cull_probe", timeout=5400, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    summary, problems = [], []
    real = False

    def row(r):
        r["t"] = round(time.time(), 1)
        log.write(json.dumps(r) + "\n")
        log.flush()

    def note(line):
        print("skyscraper:", line, flush=True)
        summary.append(line)

    def problem(line):
        print("skyscraper: PROBLEM", line, flush=True)
        problems.append(line)

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            problem(f"{label} failed: {e}")
            row({"section": label, "error": str(e)})

    def frames_after(n):
        rec = editor.begin_frames()
        t0 = time.perf_counter()
        editor.hover(n)
        times, _ = editor.read_frames([], rec)
        return times, (time.perf_counter() - t0) * 1000.0

    def cam(pos, look):
        tool("set_camera", {"position": [round(v, 3) for v in pos], "look_at": [round(v, 3) for v in look]})

    def counts():
        lf = editor.last_frame()
        ls = lf.get("lamp_shadows", {})
        return {"instances": lf.get("instances"), "clusters": lf.get("clusters"), "triangles": lf.get("triangles"),
                "occ_inst": lf.get("occluded_instances"), "occ_clusters": lf.get("occluded_clusters"),
                "overflow": lf.get("overflow"), "lights": lf.get("lights"), "lamps_in_view": lf.get("lamps_in_view"),
                "light_overflow": lf.get("light_overflow"), "hidden": lf.get("lights_hidden"), "casting": ls.get("lights"), "shadow_faces": ls.get("drawn"),
                "shadow_culls": ls.get("culls"), "shadow_no_room": ls.get("no_room"), "shadow_waiting": ls.get("waiting"),
                "glass": lf.get("glass"), "from_gpu": lf.get("from_gpu"), "boxes": lf.get("lamp_boxes"), "voxels": {k: (lf.get("voxels") or {}).get(k) for k in ("bricks", "capacity", "missing", "overflow")},
                "shadow_small": ls.get("small"), "shadow_tiles": ls.get("tiles")}

    def settle(frames=90):
        editor.hover(frames)

    def measure(label, pos, look, shot=True, extra=None, settle_frames=120, passes=True):
        cam(pos, look)
        settle(settle_frames)
        c = counts()
        times, _ = frames_after(60)
        fs = frame_stats(times) if times else {}
        g = tool("get_engine_info").get("gpu", {})
        r = {"view": label, **c, "frame_median_ms": fs.get("median_ms"), "frame_worst_ms": fs.get("worst_ms"),
             "gpu_ms": g.get("frame_ms"), **(extra or {})}
        if editor.typicals:  # the typical frame's phases (CPU, ms): where a slow frame goes
            _, phases, cpu_ms = editor.typicals[-1]
            if isinstance(phases, dict):
                r["cpu_ms"] = cpu_ms
                r["phases"] = dict(sorted(((k, v) for k, v in phases.items() if isinstance(v, (int, float))),
                                          key=lambda kv: -kv[1])[:8])
        if passes and real:
            pm = editor.gpu_passes(20)
            r["passes"] = {k: round(v, 3) for k, v in sorted(pm.items(), key=lambda kv: -kv[1])[:14]}
        if shot:
            res = tool("capture_screenshot", {"max_width": 800, "file_name": "sky_" + label})
            r["picture"] = res.get("saved_to")
        row(r)
        if r.get("phases"):
            print("skyscraper:", label, "cpu_ms", r.get("cpu_ms"), "phases", r["phases"], flush=True)
        print("skyscraper:", label, {k: r.get(k) for k in ("instances", "clusters", "triangles", "occ_inst", "occ_clusters",
                                                          "lights", "casting", "shadow_no_room", "gpu_ms",
                                                          "frame_median_ms")}, flush=True)
        return r

    def with_occlusion(on):
        tool("set_render_settings", {"occlusion_culling": on})

    def with_light_occlusion(on):
        try:
            tool("set_render_settings", {"light_occlusion": on})
            return True
        except Exception:  # noqa: BLE001  (an editor from before lights part L6)
            return False

    def time_at(hours):
        tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})

    tower_ids = []
    lone_id = [None]
    state = {"glass": False, "cast": True, "on": True}

    def make_kit(glass, cast=True, on=True, replace=True):
        pieces, lamps = floor_kit(glass, cast, on)
        t0 = time.perf_counter()
        tool("create_kit", {"name": "sky_floor", "pieces": pieces, "replace": replace})
        lobby, _ = floor_kit(glass, cast, on, door_x=DOOR_X)
        tool("create_kit", {"name": "sky_lobby", "pieces": lobby, "replace": replace})
        ms = (time.perf_counter() - t0) * 1000
        times, _ = frames_after(30)
        state.update(glass=glass, cast=cast, on=on)
        return len(pieces), lamps, ms, times

    def floor_y(k):
        return k * STOREY

    try:
        info = tool("get_engine_info")
        real = editor.real_gpu()
        print("skyscraper:", info.get("adapter"), "real gpu" if real else "no real gpu", flush=True)
        try:
            tool("set_window_size", {"width": 1600, "height": 900})
        except Exception as e:  # noqa: BLE001
            print("skyscraper: window size", e)
        tool("new_scene")
        tool("create_terrain", {"from": [-GROUND, -GROUND], "to": [GROUND, GROUND], "samples": 64})
        tool("set_terrain_material", {"base_color": [0.3, 0.3, 0.28], "roughness": 0.9})
        tool("set_weather", {"preset": "clear", "weather_seconds": 1000})
        time_at(12.0)

        # ---- B: the tower ----------------------------------------------------------------------------------
        n_pieces, n_lamps, kit_ms, kt = make_kit(False, replace=False)
        note(f"floor kit: {n_pieces} pieces, {n_lamps} lamps, made in {kit_ms:.0f} ms")
        placements = [{"name": f"floor{k}", "kit": "sky_lobby" if k == 0 else "sky_floor",
                       "position": [0, round(floor_y(k), 3), 0]} for k in range(FLOORS)]
        placements.append(cube("roof", 0, floor_y(FLOORS) + SLAB / 2, 0, SIDE, SLAB, SIDE, [0.4, 0.4, 0.4]))
        t0 = time.perf_counter()
        made = tool("create_entities", {"entities": placements})
        place_ms = (time.perf_counter() - t0) * 1000
        tower_ids[:] = made.get("ids", [])[:FLOORS]
        times, wall = frames_after(120)
        fs = frame_stats(times)
        note(f"tower: {FLOORS} floors, {FLOORS * n_pieces} pieces, {FLOORS * n_lamps} lamps; placed in {place_ms:.0f} ms; "
             f"next 120 frames worst {fs.get('worst_ms')} ms, median {fs.get('median_ms')} ms")
        slowest = worst_frame(editor.slow, editor.typicals)
        if slowest:
            note(f"tower placed: {slowest}")
        row({"section": "B", "floors": FLOORS, "pieces": FLOORS * n_pieces, "lamps": FLOORS * n_lamps,
             "kit_ms": kit_ms, "place_ms": place_ms, **{f"after_{k}": v for k, v in fs.items()}})
        lone_id[0] = tool("create_entity", {"name": "lone floor", "kit": "sky_floor",
                                            "position": [LONE[0], 0.0, LONE[1]]})["id"]
        frames_after(60)

        mid = FLOORS // 2
        y = floor_y(mid) + SLAB + EYE
        r0 = rooms()[0]  # a south-west office
        rx, rz = (r0[0] + r0[2]) / 2, (r0[1] + r0[3]) / 2
        c = CORE / 2
        inside_views = {
            # name: (position, look) relative to the tower's middle at the eye height of floor `mid`
            "office_wall": ((rx, 0, r0[3] - 1.5), (rx, 0, r0[1])),                 # facing its corridor wall
            "office_window": ((rx, 0, r0[1] + 1.0), (rx, -0.3, r0[3] + 5)),         # out of the window
            "office_floor": ((rx, 0, rz), (rx + 0.3, -1.6, rz + 0.5)),              # down at the floor
            "corridor": ((-SIDE / 2 + RING + 1, 0, c + RING / 2), (SIDE / 2, 0, c + RING / 2)),
            "stair_up": ((0.5, 0, 0.5), (0.6, 40, 0.7)),                            # up the open shaft
            "stair_down": ((0.5, 0, 0.5), (0.6, -40, 0.7)),
            "core_door": ((c + RING / 2, 0, 0), (-c, 0, 0)),                        # into the shaft from the corridor
        }

        def at(rel, base_x=0.0, base_z=0.0, yy=None):
            return [base_x + rel[0], (y if yy is None else yy) + rel[1], base_z + rel[2]]

        # ---- I: inside ----------------------------------------------------------------------------------
        if "I" in sections:
            def inside():
                ratios = []
                for name, (p, lk) in inside_views.items():
                    with_occlusion(True)
                    tower = measure(f"in_{name}", at(p), at(lk))
                    lamps_all = None
                    if with_light_occlusion(False):
                        lamps_all = measure(f"in_{name}_every_lamp", at(p), at(lk), shot=False, passes=True)
                        with_light_occlusion(True)
                    with_occlusion(False)
                    off = measure(f"in_{name}_no_occlusion", at(p), at(lk), shot=False)
                    with_occlusion(True)
                    if lamps_all:
                        note(f"inside {name}: lamps shaded {tower.get('lights')} (hidden {tower.get('hidden')}), casting "
                             f"{tower.get('casting')}, no room {tower.get('shadow_no_room')}; without hiding lamps "
                             f"{lamps_all.get('lights')}, casting {lamps_all.get('casting')}, no room "
                             f"{lamps_all.get('shadow_no_room')}; gpu {tower.get('gpu_ms')} vs {lamps_all.get('gpu_ms')} ms; lit boxes "
                             f"{tower.get('boxes')}, small tiles {tower.get('shadow_small')}, tiles {tower.get('shadow_tiles')}, "
                             f"waiting {tower.get('shadow_waiting')}")
                    lone = measure(f"in_{name}_lone", at(p, LONE[0], LONE[1], SLAB + EYE),
                                   at(lk, LONE[0], LONE[1], SLAB + EYE), shot=False, passes=False)
                    if tower.get("clusters") and lone.get("clusters"):
                        ratio = tower["clusters"] / max(lone["clusters"], 1)
                        ratios.append((name, ratio))
                        note(f"inside {name}: clusters {tower['clusters']} in the tower vs {lone['clusters']} on one "
                             f"floor ({ratio:.1f}x); occlusion off {off.get('clusters')}; occluded "
                             f"{tower.get('occ_clusters')}; lamps shaded {tower.get('lights')} (lone {lone.get('lights')}),"
                             f" casting {tower.get('casting')}, no room {tower.get('shadow_no_room')}; gpu "
                             f"{tower.get('gpu_ms')} ms vs {lone.get('gpu_ms')} ms (off {off.get('gpu_ms')})")
                        if tower.get("from_gpu") and ratio > 3 and name not in ("stair_up", "stair_down", "office_window"):
                            problem(f"inside {name}: the tower draws {ratio:.1f}x what one floor does: walls hide too little")
                    if (tower.get("lights") or 0) > 3 * max(lone.get("lights") or 0, 1) and name not in ("stair_up", "stair_down"):
                        problem(f"inside {name}: {tower.get('lights')} lamps shaded vs {lone.get('lights')} on one floor: "
                                "lamps behind walls and floors are shaded")
            safe("inside", inside)

        # ---- F: each floor alone ------------------------------------------------------------------------
        if "F" in sections:
            def floors_alone():
                def show_only(k):
                    # floor k and the one over it (its slab is k's ceiling: rightly drawn)
                    for j, eid in enumerate(tower_ids):
                        tool("set_entity", {"id": eid, "visible": k is None or j in (k, k + 1)})
                worst = []
                for k in sorted({1, mid, FLOORS - 2}):
                    yk = floor_y(k) + SLAB + EYE
                    for name, (p, lk) in inside_views.items():
                        if name.startswith("stair"):
                            continue  # (the open shaft shows the other floors: rightly drawn)
                        pos, look = at(p, yy=yk), at(lk, yy=yk)
                        show_only(None)
                        whole = measure(f"floor{k}_{name}", pos, look, shot=False, passes=False)
                        show_only(k)
                        alone = measure(f"floor{k}_{name}_alone", pos, look, shot=False, passes=False)
                        extra = (whole.get("clusters") or 0) - (alone.get("clusters") or 0)
                        extra_tri = (whole.get("triangles") or 0) - (alone.get("triangles") or 0)
                        extra_lamps = (whole.get("lights") or 0) - (alone.get("lights") or 0)
                        share = extra / max(whole.get("clusters") or 1, 1)
                        row({"section": "F", "floor": k, "view": name, "extra_clusters": extra, "extra_triangles": extra_tri,
                             "extra_lamps": extra_lamps, "share": share})
                        worst.append((share, k, name, extra, extra_tri, extra_lamps, whole.get("gpu_ms"), alone.get("gpu_ms")))
                        if whole.get("from_gpu") and share > 0.4 and extra > 200:
                            problem(f"floor {k} {name}: {extra} clusters ({share:.0%}) of other floors drawn behind slabs")
                        if extra_lamps > 2:
                            problem(f"floor {k} {name}: {extra_lamps} lamps of other floors shaded behind slabs")
                show_only(None)
                worst.sort(reverse=True)
                for share, k, name, extra, tri, lamps, g1, g2 in worst[:6]:
                    note(f"floor {k} {name}: other floors add {extra} clusters ({share:.0%}), {tri} triangles, {lamps} "
                         f"lamps; gpu {g1} ms vs {g2} ms alone")
            safe("floors", floors_alone)

        # ---- W: walking ---------------------------------------------------------------------------------
        if "W" in sections:
            def walk():
                path = []
                # office -> corridor -> along the corridor -> shaft -> up ten floors -> back down
                pts = [at((rx, 0, rz)), at((rx, 0, r0[1] + 0.2)), at((rx, 0, c + RING / 2)),
                       at((c + RING / 2, 0, c + RING / 2)), at((c + RING / 2, 0, 0)), at((0.5, 0, 0.5)),
                       at((0.5, 10 * STOREY, 0.5)), at((0.5, 0, 0.5)), at((-SIDE / 2 + RING + 1, 0, c + RING / 2))]
                speed = 6.0  # m/s (a run); fly takes two frames a stop: a stop per 1/30 s at 60 frames a second
                for a, b in zip(pts, pts[1:]):
                    d = math.dist(a, b)
                    n = max(2, int(d / speed * 30))
                    dirv = [(b[i] - a[i]) / d for i in range(3)]
                    flat = [dirv[0], 0.0, dirv[2]] if abs(dirv[1]) < 0.9 else [0.3, 0.0, 1.0]
                    for s in range(n):
                        t = s / n
                        p = [a[i] + (b[i] - a[i]) * t for i in range(3)]
                        path.append((p, [p[0] + flat[0] * 5, p[1] + 0.2 * math.sin(s / 20), p[2] + flat[2] * 5]))
                peaks = {"clusters": 0, "lights": 0}

                def each(stop, lf):
                    peaks["clusters"] = max(peaks["clusters"], lf.get("clusters") or 0)
                    peaks["lights"] = max(peaks["lights"], lf.get("lights") or 0)
                times = editor.fly(path, each)
                fs = frame_stats(times)
                row({"section": "W", "stops": len(path), **fs, **peaks})
                note(f"walk ({len(path)} frames, up ten floors): median {fs.get('median_ms')} ms, p99 {fs.get('p99_ms')}, "
                     f"worst {fs.get('worst_ms')}; most clusters {peaks['clusters']}, most lamps {peaks['lights']}")
            safe("walk", walk)

        # ---- O: outside ---------------------------------------------------------------------------------
        if "O" in sections:
            def outside():
                top = floor_y(FLOORS)
                views = {
                    "street": ([12, 1.7, SIDE / 2 + 30], [0, top * 0.45, 0]),
                    "block": ([150, 60, 260], [0, top * 0.5, 0]),
                    "far": ([900, 120, 1200], [0, top * 0.5, 0]),
                }
                for glass in (False, True):
                    if state["glass"] != glass:
                        make_kit(glass, state["cast"], state["on"])
                        settle(120)
                    for hours in (12.0, 23.0):
                        time_at(hours)
                        for name, (p, lk) in views.items():
                            tag = f"out_{name}_{'glass' if glass else 'solid'}_{'night' if hours > 20 else 'day'}"
                            with_occlusion(True)
                            on = measure(tag, p, lk)
                            if with_light_occlusion(False):
                                every = measure(tag + "_every_lamp", p, lk, shot=False, passes=False)
                                with_light_occlusion(True)
                                note(f"outside {tag}: lamps {on.get('lights')} (hidden {on.get('hidden')}) vs "
                                     f"{every.get('lights')} without hiding; gpu {on.get('gpu_ms')} vs {every.get('gpu_ms')} ms")
                            with_occlusion(False)
                            off = measure(tag + "_no_occlusion", p, lk, shot=False, passes=False)
                            with_occlusion(True)
                            note(f"outside {tag}: clusters {on.get('clusters')} (occlusion off {off.get('clusters')}), "
                                 f"triangles {on.get('triangles')}, lamps {on.get('lights')} casting {on.get('casting')}, "
                                 f"gpu {on.get('gpu_ms')} ms (off {off.get('gpu_ms')}), frame median "
                                 f"{on.get('frame_median_ms')}")
                time_at(12.0)
                # a glass tower walked round at 30 m, a frame a stop
                path = []
                top = floor_y(FLOORS)
                for s in range(600):
                    a = s / 600 * 2 * math.pi
                    path.append(([math.cos(a) * 50, 1.7 + 40 * s / 600, math.sin(a) * 50], [0, top * 0.4, 0]))
                times = editor.fly(path, lambda s, lf: None)
                fs = frame_stats(times)
                row({"section": "O", "orbit": True, "glass": state["glass"], **fs})
                note(f"orbit round the {'glass' if state['glass'] else 'solid'} tower: median {fs.get('median_ms')} ms, "
                     f"p99 {fs.get('p99_ms')}, worst {fs.get('worst_ms')}")
            safe("outside", outside)

        # ---- L: light through walls ---------------------------------------------------------------------
        if "L" in sections:
            def leak():
                time_at(23.0)
                tool("set_weather", {"preset": "clear", "weather_seconds": 1000})
                r = rooms()[1]  # a north office; its neighbour rooms()[3] shares the wall at x
                dark = (r[0] + r[2]) / 2, (r[1] + r[3]) / 2
                p = [dark[0], y, dark[1]]
                lk = [dark[0] + 0.01, y - 0.6, r[1]]  # its outer wall and floor
                box = (0.25, 0.25, 0.75, 0.75)

                def light_in_dark(label):
                    # every lamp on but the dark room's: its own lamp sits in the kit, so a dark-room blocker is
                    # a cover over the lamp: an opaque box round it, shading it to nothing
                    rr = measure(label, p, lk, settle_frames=180)
                    path = rr.get("picture")
                    v = None
                    if path and os.path.exists(path):
                        with open(path, "rb") as f:
                            w, h_, px = decode_png(f.read())
                        v = mean_light(w, h_, px, box)
                    rr["dark_room_light"] = v
                    row({"leak": label, "dark_room_light": v, "lights": rr.get("lights"), "casting": rr.get("casting"),
                         "no_room": rr.get("shadow_no_room")})
                    return v, rr

                cover = tool("create_entity", cube("lamp cover", dark[0], floor_y(mid) + STOREY - 0.6, dark[1], 1.6, 0.9,
                                                   1.6, [0.02, 0.02, 0.02]))["id"]
                tool("create_entity", cube("cover floor", dark[0], floor_y(mid) + STOREY - 1.06, dark[1], 1.6, 0.04, 1.6,
                                           [0.02, 0.02, 0.02]))
                # (The eye held: a dark room's own picture brightened by the eye would read as light let in. With
                # bounce light, and without it: light through a wall straight from a lamp, or bounced through.)
                tool("set_render_settings", {"auto_exposure": False})
                results = {}
                for cast in (False, True):
                    make_kit(state["glass"], cast, True)
                    settle(120)
                    v, rr = light_in_dark(f"leak_{'cast' if cast else 'nocast'}")
                    results[cast] = (v, rr)
                tool("set_render_settings", {"gi": False})
                settle(60)
                direct, rr_direct = light_in_dark("leak_cast_no_bounce")
                make_kit(state["glass"], True, False)  # every lamp off: the room's own floor at night
                settle(120)
                base_direct, _ = light_in_dark("leak_all_off_no_bounce")
                tool("set_render_settings", {"gi": True})
                settle(60)
                base, _ = light_in_dark("leak_all_off")
                tool("set_render_settings", {"auto_exposure": True})
                note(f"light in a dark room, every other lamp on (eye held): lamps without shadows {results[False][0]}, with "
                     f"shadows {results[True][0]} (casting {results[True][1].get('casting')}, no room "
                     f"{results[True][1].get('shadow_no_room')}, lit boxes {results[True][1].get('boxes')}), all lamps off "
                     f"{base}; without bounce light: casting {direct} vs all off {base_direct} (casting "
                     f"{rr_direct.get('casting')}, lamps {rr_direct.get('lights')}, lit boxes {rr_direct.get('boxes')})")
                if base is not None:
                    for cast in (False, True):
                        v = results[cast][0]
                        if v is not None and v > base * 1.5 + 0.002:
                            problem(f"light leaks into a dark room through walls/floors with lamps "
                                    f"{'casting shadows' if cast else 'without shadows'}: {v:.4f} vs {base:.4f} all off")
                if base_direct is not None and direct is not None and direct > base_direct * 1.5 + 0.002:
                    problem(f"direct lamp light leaks into a dark room through walls/floors (no bounce light, lamps "
                            f"casting): {direct:.4f} vs {base_direct:.4f} all off")
                make_kit(state["glass"], True, True)
                tool("delete_entities", {"ids": [cover]})
                time_at(12.0)
            safe("leak", leak)

        # ---- E: in and out of the street door in every weather -------------------------------------------
        if "E" in sections:
            def weathers():
                r0_ = rooms()[0]
                ground = SLAB + EYE
                outside = [DOOR_X, ground, SIDE / 2 + 14.0]
                door = [DOOR_X, ground, SIDE / 2 + 0.4]
                office = [DOOR_X, ground, (r0_[1] + r0_[3]) / 2]
                corridor = [DOOR_X, ground, c + RING / 2]
                legs = [(outside, door), (door, office), (office, [DOOR_X, ground, r0_[1] + 0.3]),
                        ([DOOR_X, ground, r0_[1] + 0.3], corridor)]

                def eye():
                    lf = editor.last_frame()
                    e = lf.get("exposure", {})
                    return e.get("scene_stops"), e.get("multiplier")

                def walk(speed):
                    pts = []
                    for a, b in legs + [(bb, aa) for aa, bb in reversed(legs)]:
                        d = math.dist(a, b)
                        n = max(2, int(d / speed * 30))
                        for k in range(n):
                            t = k / n
                            p_ = [a[i] + (b[i] - a[i]) * t for i in range(3)]
                            fwd = [(b[i] - a[i]) / d for i in range(3)]
                            pts.append((p_, [p_[0] + fwd[0] * 5 + 0.01, p_[1] - 0.15, p_[2] + fwd[2] * 5 + 0.01]))
                    trace = []
                    times = editor.fly(pts, lambda stop, lf: trace.append(
                        (lf.get("exposure", {}).get("scene_stops"), lf.get("lights"), lf.get("lights_hidden"))))
                    return frame_stats(times), trace

                conditions = [(name, 12.0, {"preset": name}) for name in
                              ("clear", "fair", "cloudy", "overcast", "rain", "storm", "thunderheads", "snow", "blizzard",
                               "arctic", "fog", "sandstorm")]
                conditions += [("morning", 7.0, {"preset": "clear"}), ("evening", 18.5, {"preset": "clear"}),
                               ("night", 23.0, {"preset": "clear"}), ("storm_night", 23.0, {"preset": "storm"})]
                only = [c for c in os.environ.get("E_ONLY", "").split(",") if c]
                for name, hours, weather in conditions:
                    if only and name not in only:
                        continue
                    try:
                        tool("set_weather", {**weather, "weather_seconds": 1000})
                    except Exception as e:  # noqa: BLE001
                        problem(f"weather {name}: {e}")
                        continue
                    time_at(hours)
                    settle(120)
                    stills = {}
                    for label, (p_, lk) in {"outside": (outside, door), "door": (door, office), "office": (office, corridor),
                                            "corridor": (corridor, [DOOR_X + 8, ground, c + RING / 2])}.items():
                        rr = measure(f"weather_{name}_{label}", p_, lk, settle_frames=200, passes=False)
                        st, mult = eye()
                        lum = None
                        if rr.get("picture") and os.path.exists(rr["picture"]):
                            with open(rr["picture"], "rb") as f:
                                w, h_, px = decode_png(f.read())
                            lum = mean_light(w, h_, px, (0.0, 0.0, 1.0, 1.0))
                        stills[label] = (st, lum, rr.get("frame_median_ms"))
                    fs, trace = walk(1.4)
                    fr, _ = walk(6.0)
                    stops = [t[0] for t in trace if t[0] is not None]
                    row({"section": "E", "weather": name, "stills": stills, "walk": fs, "run": fr})
                    note(f"weather {name}: scene stops outside {stills['outside'][0]}, office {stills['office'][0]}, corridor "
                         f"{stills['corridor'][0]}; picture light outside {stills['outside'][1]}, office {stills['office'][1]}; "
                         f"walk in/out median {fs.get('median_ms')} p99 {fs.get('p99_ms')} worst {fs.get('worst_ms')} ms; run "
                         f"p99 {fr.get('p99_ms')} worst {fr.get('worst_ms')} ms; stops ranged {min(stops, default=None)} to "
                         f"{max(stops, default=None)}")
                    if real and (fs.get("p99_ms") or 0) > 12.0:
                        problem(f"weather {name}: walking in and out, p99 {fs.get('p99_ms')} ms")
                tool("set_weather", {"preset": "clear", "weather_seconds": 1000})
                time_at(12.0)
            safe("weathers", weathers)

        # ---- P: popping (lamps hidden from an old frame's depth, the camera moving on) ---------------------
        if "P" in sections:
            def popping():
                time_at(23.0)
                r = rooms()[0]
                dx = (r[0] + r[2]) / 2
                pts = [(dx - 6.0, c + RING / 2), (dx - 0.3, c + RING / 2), (dx, r[1] - 0.2), (dx, r[1] + 1.5),
                       (dx + 1.5, r[1] + 3.0)]
                step = 0.2  # metres a stop (two frames a stop: a run at 6 m/s)
                stops = []
                for (ax, az), (bx, bz) in zip(pts, pts[1:]):
                    n = max(1, int(math.dist((ax, az), (bx, bz)) / step))
                    for k in range(n):
                        t = k / n
                        px, pz = ax + (bx - ax) * t, az + (bz - az) * t
                        stops.append(([px, y, pz], [px + (bx - ax) * 5 + 0.01, y - 0.2, pz + (bz - az) * 5 + 0.01]))

                def walk(label, hide):
                    with_light_occlusion(hide)
                    cam(*stops[0])
                    settle(120)
                    pics, hidden = [], []
                    for k, (pos, lk) in enumerate(stops):
                        cam(pos, lk)
                        res = tool("capture_screenshot", {"max_width": 400, "file_name": f"sky_pop_{label}_{k:03d}"})
                        path = res.get("saved_to")
                        if path and os.path.exists(path):
                            with open(path, "rb") as f:
                                pics.append(decode_png(f.read()))
                        else:
                            pics.append(None)
                        hidden.append(editor.last_frame().get("lights_hidden"))
                    return pics, hidden

                def diff(a, b):
                    if a is None or b is None or a[0] != b[0] or a[1] != b[1]:
                        return None
                    w, h_, pa = a
                    pb = b[2]
                    total, worst, n = 0, 0, 0
                    for i in range(0, w * h_ * 4, 16):
                        d = abs(pa[i] - pb[i]) + abs(pa[i + 1] - pb[i + 1]) + abs(pa[i + 2] - pb[i + 2])
                        total += d
                        worst = max(worst, d)
                        n += 1
                    return total / max(n, 1) / 3, worst

                if not with_light_occlusion(True):
                    note("popping: this editor has no light_occlusion setting")
                    return
                # Pictures compared frame for frame: nothing that settles over time (the eye, bounce light).
                tool("set_render_settings", {"auto_exposure": False, "gi": False})
                every, _ = walk("every", False)
                again, _ = walk("again", False)
                hid, counts = walk("hide", True)
                noise = [diff(a, b) for a, b in zip(every, again)]
                change = [diff(a, b) for a, b in zip(every, hid)]
                floor_ = max((d[0] for d in noise if d), default=0.0)
                worst_stop = max(range(len(change)), key=lambda k: change[k][0] if change[k] else -1)
                row({"section": "P", "stops": len(stops), "noise": noise, "change": change, "hidden": counts})
                worst_mean = change[worst_stop][0] if change[worst_stop] else None
                note(f"popping walk ({len(stops)} stops at 6 m/s through a doorway, night): lamps hidden "
                     f"{min(x or 0 for x in counts)}-{max(x or 0 for x in counts)}; picture change hiding vs not: worst "
                     f"stop {worst_stop} mean {'none' if worst_mean is None else f'{worst_mean:.3f}'}/255 (same run "
                     f"twice: up to {floor_:.3f}/255)")
                if change[worst_stop] and change[worst_stop][0] > floor_ + 0.5:
                    problem(f"hiding lamps changes the picture while moving: stop {worst_stop}, "
                            f"{change[worst_stop][0]:.2f}/255 on average (noise {floor_:.2f})")
                with_light_occlusion(True)
                tool("set_render_settings", {"auto_exposure": True, "gi": True})
                time_at(12.0)
            safe("popping", popping)

        # ---- C: a complex -------------------------------------------------------------------------------
        if "C" in sections and COMPLEX > 1:
            def complex_():
                gap = SIDE + 24
                more = []
                for i in range(COMPLEX):
                    for j in range(COMPLEX):
                        if i == COMPLEX // 2 and j == COMPLEX // 2:
                            continue
                        ox, oz = (i - COMPLEX // 2) * gap, (j - COMPLEX // 2) * gap
                        for k in range(FLOORS):
                            more.append({"name": f"t{i}{j}f{k}", "kit": "sky_floor", "position": [ox, floor_y(k), oz]})
                t0 = time.perf_counter()
                for k in range(0, len(more), 512):
                    tool("create_entities", {"entities": more[k:k + 512]})
                ms = (time.perf_counter() - t0) * 1000
                times, _ = frames_after(120)
                fs = frame_stats(times)
                note(f"complex: {COMPLEX * COMPLEX} towers ({COMPLEX * COMPLEX * FLOORS} floor placements) placed in "
                     f"{ms:.0f} ms; next frames worst {fs.get('worst_ms')} ms")
                slowest = worst_frame(editor.slow, editor.typicals)
                if slowest:
                    note(f"complex placed: {slowest}")
                for name in ("office_wall", "office_window", "corridor", "stair_up"):
                    p, lk = inside_views[name]
                    measure(f"complex_{name}", at(p), at(lk))
                measure("complex_street", [SIDE / 2 + 12, 1.7, SIDE / 2 + 12], [0, floor_y(FLOORS) * 0.4, -200])
                measure("complex_far", [900, 200, 1200], [0, floor_y(FLOORS) * 0.5, 0])
            safe("complex", complex_)
    except Exception as e:  # noqa: BLE001
        problem(f"probe stopped: {e}")
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print("skyscraper: ==== SUMMARY ====", flush=True)
    for line in summary:
        print("  ", line, flush=True)
    for line in problems:
        print("  PROBLEM", line, flush=True)
    print(f"skyscraper: RESULT {'PROBLEMS ' + str(len(problems)) if problems else 'ok'}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
