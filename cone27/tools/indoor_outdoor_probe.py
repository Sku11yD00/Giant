#!/usr/bin/env python3
"""Indoor/outdoor lighting stress probe (thread "Check lighting going indoors and outdoors", 12-24): walks
in and out of a house in the sandbox town and tries to break the light on the way. Sections (each can be
run alone: python indoor_outdoor_probe.py exe L W):
  L  sealed boxes (walls 0.1, 0.25, 0.5 and 1 m; eaves; a thin ceiling under a thick roof; no openings) at noon and with a low sun on one wall:
     any light inside is a leak (scene_stops against the open ground beside them; lit, light-only and bounce views)
  W  walks: from 12 m out, through the doorway, into the windowless back room and out again at 1.4 m/s
     (and a 6 m/s run at noon), the eye's exposure and the measured scene every frame, frame times;
     then still views (outside at the door, the threshold, the room, the room looking out, the back room,
     the ceiling joint over the sunlit wall, the window's sun patch) in every weather and the day's
     hours (CONDITIONS; IO_ONLY=name,name runs some). Rain or snow inside, sky colour in rooms, flicker.
  F  outdoors (the street, the house's sunny and shaded walls, under the grove, looking up into it, the
     forest's edge, the town from 40 m) at noon and 6 PM: what a change to the light inside must not move
  D  changes: the door shut and opened, a wall knocked out, while looking at the room (how long the
     bounce light takes, does it pop); teleports in and out (the eye's catch-up, pictures through it);
     standing in the doorway turning in and out every second (pumping)
  O  the light inside, seen from outside (the owner, 12-25), at a held exposure, the lamp on less the lamp off:
     closed boxes with a lamp in them, at night and at noon (the outside of a wall, the ground at its foot, the
     roof: any of the lamp's light there is a leak); then the house's open doorway, the light on the floor and
     the ground every half metre from the room to 8 m out, at night, dusk and noon: does the lamp's light run
     out over the threshold and mix with the evening's without a step, a line or a change of colour
  S  settling: the clock set on (dusk to noon, morning to evening), the weather cut (clear to overcast) and a wall
     knocked out, at a held exposure, seen from outside and from the room: how far the picture is from where it
     ends up, picture after picture, and how long until it is within 10%, 5% and 2% of it
Pictures to screenshots/io_*.png; every row to indoor_outdoor_out/rows.jsonl; a summary at the end.

    python indoor_outdoor_probe.py giant_editor.exe [sections] [--background]"""
import json
import math
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import LIN, Editor, decode_png, frame_stats  # noqa: E402
import sandbox  # noqa: E402

HX, HZ = -35.0, -10.0      # the house's middle (west of the street, clear of the town's houses and grove)
WALL = 0.25                # its walls (the finest voxels near the camera are 0.25 m)
HALF_X, HALF_Z = 3.0, 4.0  # the inside: 6 m along x, 8 m along z
FLOOR = 0.15               # the floor slab's top over the ground
ROOM_H = 3.0               # floor to ceiling
PARTITION_X = -1.0         # the back room: x from -3 to -1, no window
EYE = 1.6
WALK = 1.4                 # m/s
# The viewport panel's part of the 1600 x 900 window (the 3D view is drawn for the whole window).
CROP = (321 / 1600, 57 / 900, 1264 / 1600, 638 / 900)

CONDITIONS = [
    # name, hours, weather, lamp
    ("noon", 12.0, {"preset": "clear"}, False),
    ("morning", 7.0, {"preset": "clear"}, False),     # the sun low in the east: in through the door
    ("evening", 18.0, {"preset": "clear"}, False),    # low in the west: behind the house
    ("overcast", 12.0, {"preset": "overcast"}, False),
    ("storm", 14.0, {"preset": "storm", "precipitation": 0.9, "temperature": 14}, False),
    ("blizzard", 12.0, {"preset": "blizzard"}, False),
    ("fog", 8.0, {"preset": "fog"}, False),
    ("night_lamp", 23.0, {"preset": "clear"}, True),
    ("night_dark", 23.0, {"preset": "clear"}, False),
    # (the owner, 12-24: every weather going in and out)
    ("fair", 12.0, {"preset": "fair"}, False),
    ("cloudy", 12.0, {"preset": "cloudy"}, False),
    ("rain", 12.0, {"preset": "rain"}, False),
    ("thunderheads", 15.0, {"preset": "thunderheads"}, False),
    ("snow", 12.0, {"preset": "snow"}, False),
    ("dawn", 4.6, {"preset": "clear"}, False),        # twilight before sunrise (45 N, midsummer)
    ("sunset", 19.6, {"preset": "fair"}, False),
    ("dusk_lamp", 20.6, {"preset": "clear"}, True),
    ("night_rain_lamp", 23.0, {"preset": "rain"}, True),
    ("night_snow", 2.0, {"preset": "snow"}, False),
]


def picture_stats(width, height, pixels, box=(0.0, 0.0, 1.0, 1.0)):
    """Mean linear luminance, clipped and crushed shares, blue over red in the mid-tones, of the viewport
    crop's `box` (fractions of the crop)."""
    x0, y0, x1, y1 = (int(CROP[0] * width), int(CROP[1] * height), int(CROP[2] * width), int(CROP[3] * height))
    bx0, by0 = x0 + int(box[0] * (x1 - x0)), y0 + int(box[1] * (y1 - y0))
    bx1, by1 = x0 + int(box[2] * (x1 - x0)), y0 + int(box[3] * (y1 - y0))
    n = lum = clipped = crushed = 0
    br_b = br_r = 0.0
    step = 2
    for y in range(by0, by1, step):
        row = y * width * 4
        for x in range(bx0, bx1, step):
            i = row + x * 4
            r, g, b = pixels[i], pixels[i + 1], pixels[i + 2]
            lr, lg, lb = LIN[r], LIN[g], LIN[b]
            y_ = 0.2126 * lr + 0.7152 * lg + 0.0722 * lb
            lum += y_
            n += 1
            if max(r, g, b) >= 250:
                clipped += 1
            if max(r, g, b) <= 6:
                crushed += 1
            if 0.02 < y_ < 0.6:
                br_b += lb
                br_r += lr
    if n == 0:
        return {}
    return {"lum": round(lum / n, 4), "clipped": round(clipped / n, 3), "crushed": round(crushed / n, 3),
            "blue_red": round(br_b / br_r, 3) if br_r > 0 else None}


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
    sections = set("".join(letters).upper()) or set("LWDF")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "indoor_outdoor_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "indoor_outdoor_probe", timeout=3600, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    summary = []
    problems = []

    def row(r):
        log.write(json.dumps(r) + "\n")
        log.flush()

    def note(line):
        print("indoor_outdoor:", line, flush=True)
        summary.append(line)

    def problem(line):
        print("indoor_outdoor: PROBLEM", line, flush=True)
        problems.append(line)

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            problem(f"{label} failed: {e}")
            row({"section": label, "error": str(e)})

    def eye_state():
        lf = editor.last_frame()
        e = lf.get("exposure", {})
        gi = lf.get("gi", {})
        return {"mult": e.get("multiplier"), "stops": e.get("scene_stops"), "measured": e.get("measured"),
                "gi_lit": gi.get("lit"), "gi_waiting": gi.get("waiting")}

    def shot(name, settle=3.0, boxes=None):
        time.sleep(settle)
        state = eye_state()
        g = tool("get_engine_info").get("gpu", {})
        safe_name = name.replace(".", "p").replace("-", "m")
        r = tool("capture_screenshot", {"max_width": 800, "file_name": "io_" + safe_name})
        stats = {}
        path = r.get("saved_to")
        if path and os.path.exists(path):
            with open(path, "rb") as f:
                w, h_, px = decode_png(f.read())
            stats = picture_stats(w, h_, px)
            for bname, box in (boxes or {}).items():
                stats[bname] = picture_stats(w, h_, px, box)
        r = {"shot": name, "gpu_ms": g.get("frame_ms"), "passes": g.get("passes"), **state, **stats}
        row(r)
        print("indoor_outdoor:", name, {k: r.get(k) for k in ("mult", "stops", "lum", "clipped", "crushed", "blue_red")},
              flush=True)
        return r

    def cam(pos, look):
        tool("set_camera", {"position": [round(v, 4) for v in pos], "look_at": [round(v, 4) for v in look]})

    def time_at(hours):
        tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "north_degrees": 0, "speed": 0})

    def cube(name, cx, cy, cz, sx, sy, sz, color, **extra):
        return {"name": name, "shape": "cube", "position": [round(cx, 4), round(cy, 4), round(cz, 4)],
                "scale": [round(sx, 4), round(sy, 4), round(sz, 4)], "base_color": color, "roughness": 0.85,
                **extra}

    try:
        print("indoor_outdoor:", tool("get_engine_info").get("adapter"), flush=True)
        try:
            tool("set_window_size", {"width": 1600, "height": 900})
        except Exception as e:  # noqa: BLE001
            print("indoor_outdoor: window size", e)
        h = sandbox.build_town(tool)
        tool("set_weather", {"preset": "clear", "ground_level": round(float(h), 2), "weather_seconds": 1000})
        time_at(12.0)
        f0 = h + FLOOR
        plaster, wood, roof = [0.75, 0.72, 0.65], [0.36, 0.25, 0.15], [0.35, 0.18, 0.12]
        # --- the house: doorway in the east wall (+x), window in the south (+z), back room to the west ------
        T, X, Z = WALL, HALF_X, HALF_Z
        top = f0 + ROOM_H
        parts = [
            cube("floor", HX, h + FLOOR / 2, HZ, 2 * (X + T), FLOOR, 2 * (Z + T), wood),
            cube("roof", HX, top + 0.15, HZ, 2 * (X + T) + 0.6, 0.3, 2 * (Z + T) + 0.6, roof),
            cube("wall west", HX - X - T / 2, f0 + ROOM_H / 2, HZ, T, ROOM_H, 2 * (Z + T), plaster),
            cube("wall north", HX, f0 + ROOM_H / 2, HZ - Z - T / 2, 2 * X, ROOM_H, T, plaster),
            # east: doorway 1.2 m wide, 2.2 m tall, round z = HZ
            cube("wall east a", HX + X + T / 2, f0 + ROOM_H / 2, HZ - (Z + T + 0.6) / 2 - 0.0, T, ROOM_H, Z + T - 0.6, plaster),
            cube("wall east b", HX + X + T / 2, f0 + ROOM_H / 2, HZ + (Z + T + 0.6) / 2, T, ROOM_H, Z + T - 0.6, plaster),
            cube("lintel", HX + X + T / 2, f0 + 2.2 + (ROOM_H - 2.2) / 2, HZ, T, ROOM_H - 2.2, 1.2, plaster),
            # south: window 1.2 m wide, 1 m to 2 m over the floor, round x = HX + 1
            cube("wall south a", HX - X + (X + 1.0 - 0.6) / 2 - 0.0, f0 + ROOM_H / 2, HZ + Z + T / 2, X + 1.0 - 0.6, ROOM_H, T, plaster),
            cube("wall south b", HX + 1.6 + (X - 1.6) / 2, f0 + ROOM_H / 2, HZ + Z + T / 2, X - 1.6, ROOM_H, T, plaster),
            cube("sill", HX + 1.0, f0 + 0.5, HZ + Z + T / 2, 1.2, 1.0, T, plaster),
            cube("over window", HX + 1.0, f0 + 2.0 + (ROOM_H - 2.0) / 2, HZ + Z + T / 2, 1.2, ROOM_H - 2.0, T, plaster),
            # the back room's wall, its doorway 1 m wide round z = HZ
            cube("partition a", HX + PARTITION_X, f0 + ROOM_H / 2, HZ - (Z + 0.5) / 2, 0.15, ROOM_H, Z - 0.5, plaster),
            cube("partition b", HX + PARTITION_X, f0 + ROOM_H / 2, HZ + (Z + 0.5) / 2, 0.15, ROOM_H, Z - 0.5, plaster),
            cube("partition top", HX + PARTITION_X, f0 + 2.1 + (ROOM_H - 2.1) / 2, HZ, 0.15, ROOM_H - 2.1, 1.0, plaster),
            cube("table", HX + 1.2, f0 + 0.4, HZ - 2.0, 1.6, 0.8, 0.9, wood),
            cube("chest", HX - 2.4, f0 + 0.35, HZ + 2.5, 0.8, 0.7, 1.2, wood),
        ]
        made = tool("create_entities", {"entities": parts})
        ids = dict(zip([p["name"] for p in parts], made.get("ids", [])))
        door_open = [HX + X + T + 0.06, f0 + 1.1, HZ + 1.3]
        door_shut = [HX + X + T / 2, f0 + 1.1, HZ]
        door = tool("create_entity", {**cube("door", *door_open, 0.08, 2.2, 1.2, wood)})["id"]
        lamp = tool("create_entity", {**cube("ceiling lamp", HX + 0.8, top - 0.25, HZ, 0.25, 0.25, 0.25, [0.9, 0.85, 0.7],
                                             emissive=[0.0, 0.0, 0.0]),
                                      "lamp": {"on": False, "intensity": 3.0, "range": 9.0, "color": [1.0, 0.75, 0.45],
                                               "source_radius": 0.1}})["id"]

        def lamp_on(on):
            tool("set_entity", {"id": lamp, "emissive": [3.0, 2.1, 1.0] if on else [0.0, 0.0, 0.0],
                                "lamp": {"on": on, "intensity": 3.0, "range": 9.0, "color": [1.0, 0.75, 0.45],
                                         "source_radius": 0.1}})

        def at(dx, dz, dy=EYE):
            return [HX + dx, f0 + dy, HZ + dz]

        out_far = at(12.0, 0.0)
        views = {
            "out_door": (at(8.0, 0.0), at(0.0, 0.0, 1.2)),
            "threshold": (at(X + 0.4, 0.0), at(-X, 0.0, 1.0)),
            "room": (at(2.0, 2.5), at(-1.0, -3.8, 0.8)),
            "room_out": (at(-0.3, -0.5), at(X + 4.0, 0.3, 1.2)),
            "back_room": (at(-2.0, 0.0), at(-2.6, -3.5, 0.5)),
            "ceiling_joint": (at(1.0, 1.5), at(1.0, Z, ROOM_H - 0.1)),
            "window_patch": (at(0.0, -1.0), at(1.0, Z - 1.6, 0.0)),
            "corner_floor": (at(0.0, 0.0), at(-0.9, -Z + 0.1, 0.0)),
        }
        # (window, doorway areas within the crop for the views that look at them)
        boxes = {"room_out": {"door": (0.4, 0.25, 0.6, 0.8), "wall": (0.02, 0.1, 0.2, 0.9)}}

        # ---------------------------------------------------------------------------------------- L ---
        if "L" in sections:
            def leak():
                boxes_made = []
                for i, t in enumerate((0.1, 0.25, 0.5, 1.0)):
                    bx, bz, ih = -60.0 + i * 9.0, -45.0, 2.6
                    fb = h + t
                    pieces = [
                        cube(f"sealed {t} floor", bx, h + t / 2, bz, 3 + 2 * t, t, 3 + 2 * t, plaster),
                        cube(f"sealed {t} roof", bx, fb + ih + t / 2, bz, 3 + 2 * t, t, 3 + 2 * t, roof),
                        cube(f"sealed {t} w", bx - 1.5 - t / 2, fb + ih / 2, bz, t, ih, 3 + 2 * t, plaster),
                        cube(f"sealed {t} e", bx + 1.5 + t / 2, fb + ih / 2, bz, t, ih, 3 + 2 * t, plaster),
                        cube(f"sealed {t} n", bx, fb + ih / 2, bz - 1.5 - t / 2, 3, ih, t, plaster),
                        cube(f"sealed {t} s", bx, fb + ih / 2, bz + 1.5 + t / 2, 3, ih, t, plaster),
                    ]
                    tool("create_entities", {"entities": pieces})
                    boxes_made.append((t, bx, bz, fb))
                # Roofs whose two faces do not cancel in a coarse voxel: 0.25 m walls under a 0.3 m roof
                # overhanging 2 m all round (eaves), and a 0.1 m ceiling with a 0.4 m roof on it
                # overhanging 1.5 m (more roof than ceiling in one voxel): sealed all the same.
                for i, (kind, wall, roof_t, over, ceiling) in enumerate((("eaves", 0.25, 0.3, 2.0, 0.0),
                                                                         ("attic", 0.5, 0.4, 1.5, 0.1))):
                    bx, bz, ih = -60.0 + (4 + i) * 9.0, -45.0, 2.6
                    fb = h + wall
                    top = fb + ih
                    pieces = [
                        cube(f"sealed {kind} floor", bx, h + wall / 2, bz, 3 + 2 * wall, wall, 3 + 2 * wall, plaster),
                        cube(f"sealed {kind} w", bx - 1.5 - wall / 2, fb + ih / 2, bz, wall, ih, 3 + 2 * wall, plaster),
                        cube(f"sealed {kind} e", bx + 1.5 + wall / 2, fb + ih / 2, bz, wall, ih, 3 + 2 * wall, plaster),
                        cube(f"sealed {kind} n", bx, fb + ih / 2, bz - 1.5 - wall / 2, 3, ih, wall, plaster),
                        cube(f"sealed {kind} s", bx, fb + ih / 2, bz + 1.5 + wall / 2, 3, ih, wall, plaster),
                    ]
                    if ceiling > 0.0:
                        pieces.append(cube(f"sealed {kind} ceiling", bx, top + ceiling / 2, bz, 3 + 2 * wall, ceiling,
                                           3 + 2 * wall, plaster))
                    span = 3 + 2 * wall + 2 * over
                    pieces.append(cube(f"sealed {kind} roof", bx, top + ceiling + roof_t / 2, bz, span, roof_t, span, roof))
                    tool("create_entities", {"entities": pieces})
                    boxes_made.append((kind, bx, bz, fb))
                editor.hover(120)
                results = {}
                for sun_name, hours in (("noon", 12.0), ("low_east", 6.0), ("low_south_west", 16.5)):
                    time_at(hours)
                    for t, bx, bz, fb in boxes_made:
                        for vname, look in (("south", [bx, fb + 1.0, bz + 1.5]), ("corner", [bx + 1.5, fb + 2.6, bz + 1.5]),
                                            ("east", [bx + 1.5, fb + 0.3, bz])):
                            cam([bx - 0.6, fb + 1.5, bz - 0.6], look)
                            r = shot(f"L_{sun_name}_t{t}_{vname}", settle=2.5)
                            results[(sun_name, t, vname)] = r
                    for t, bx, bz, fb in boxes_made:
                        cam([bx - 0.6, fb + 1.5, bz - 0.6], [bx + 1.5, fb + 2.6, bz + 1.5])
                        for view in ("lighting", "bounce_light"):
                            tool("set_render_settings", {"debug_view": view})
                            shot(f"L_{sun_name}_t{t}_{view}", settle=2.0)
                        tool("set_render_settings", {"debug_view": "lit"})
                    # The open ground beside them, which every box should be far darker than (compared with
                    # each other, a box that leaks less than the rest would pass for one that shuts out all).
                    t, bx, bz, fb = boxes_made[0]
                    cam([bx, fb + 1.5, bz + 6.0], [bx, fb - 1.0, bz + 7.5])
                    out = shot(f"L_{sun_name}_outside", settle=2.5)
                    for t, *_ in boxes_made:
                        r = results[(sun_name, t, "corner")]
                        if r.get("stops") is None or out.get("stops") is None:
                            problem(f"no scene brightness for the sealed box ({t}, {sun_name})")
                        elif r.get("lum") is not None and r["lum"] < 1e-3:
                            # (A black picture leaves the eye's last scene standing: outside's.)
                            note(f"L {sun_name} sealed {t}: black")
                        else:
                            d = r["stops"] - out["stops"]
                            note(f"L {sun_name} sealed {t}: scene {r['stops']:.2f} stops "
                                 f"({d:+.2f} vs the open ground), picture lum {r.get('lum')}")
                            if d > -3.0:
                                problem(f"light leaks into a sealed box ({t}, {sun_name}): only {-d:.2f} stops under outside")
                time_at(12.0)
            safe("L", leak)

        # ---------------------------------------------------------------------------------------- W ---
        def walk_path(speed):
            """(seconds, list of (t, pos, look)) for in to the back room, a turn, and out."""
            legs = [((12.0, 0.0), (X + 0.5, 0.0)), ((X + 0.5, 0.0), (-2.4, 0.0))]
            pts = []
            t = 0.0
            for (ax, az), (bx, bz) in legs:
                d = math.hypot(bx - ax, bz - az)
                n = max(2, int(d / speed * 30))
                for k in range(n):
                    s = k / n
                    x = ax + (bx - ax) * s
                    pts.append((t + s * d / speed, at(x, 0.0), at(x - 5.0, 0.0, EYE - 0.15)))
                t += d / speed
            for k in range(30):  # a turn in one second
                a = math.pi * k / 30
                pts.append((t + k / 30, at(-2.4, 0.0), at(-2.4 - 5 * math.cos(a), 5 * math.sin(a), EYE - 0.15)))
            t += 1.0
            pts.append((t, at(-2.4, 0.0), at(2.6, 0.0, EYE - 0.15)))
            t += 1.5  # stand a moment
            d = 12.0 + 2.4
            n = int(d / speed * 30)
            for k in range(n + 1):
                x = -2.4 + d * k / n
                pts.append((t + k / n * d / speed, at(x, 0.0), at(x + 5.0, 0.0, EYE - 0.15)))
            t += d / speed + 4.0  # and 4 s outside, then turned back to look at the house as at the start
            pts.append((t, out_far, at(17.0, 0.0, EYE - 0.15)))
            t += 4.0
            pts.append((t, out_far, at(7.0, 0.0, EYE - 0.15)))
            return t, pts

        def run_walk(label, speed):
            total, pts = walk_path(speed)
            cam(pts[0][1], pts[0][2])
            editor.hover(60)
            time.sleep(6.0)  # (the eye: after 2 it was still easing over from the last weather's rooms)
            trace = []
            times, recorded = [], editor.begin_frames()
            start = time.perf_counter()
            i = 0
            stops = 0
            while True:
                now = time.perf_counter() - start
                if now > total:
                    break
                while i + 1 < len(pts) and pts[i + 1][0] <= now:
                    i += 1
                _, pos, look = pts[i]
                cam(pos, look)
                st = eye_state()
                trace.append({"t": round(now, 3), "x": round(pos[0] - HX, 2), **st})
                stops += 1
                if stops % 100 == 0:
                    times, recorded = editor.read_frames(times, recorded, stops)
            times, recorded = editor.read_frames(times, recorded, stops)
            editor.end_frames(times)
            fs = frame_stats(times)
            row({"walk": label, "trace": trace, "frames": fs})
            return trace, fs

        def judge_walk(label, trace, fs):
            def stops_of(e):
                return math.log2(e["mult"]) if e.get("mult") else None
            inside = [e for e in trace if e["x"] < -1.5]
            outside_end = [e for e in trace if e["t"] > trace[-1]["t"] - 1.0]
            outside_start = [e for e in trace if e["t"] < 1.0]
            if not inside or not outside_end:
                problem(f"{label}: walk trace too short")
                return
            ein = stops_of(inside[len(inside) // 2])
            eout = stops_of(outside_end[-1])
            eout0 = stops_of(outside_start[0])
            sin = inside[len(inside) // 2]["stops"]
            sout = outside_end[-1]["stops"]
            # Time to settle after crossing the threshold each way (within 0.25 stop of where it ends up).
            cross_in = next((e["t"] for e in trace if e["x"] < X), None)
            back = [e for e in trace if e["t"] > (cross_in or 0) and e["x"] > X + 0.3]
            cross_out = back[0]["t"] if back else None

            turned_back = trace[-1]["t"] - 3.9

            def settle_after(t0, final, t1):
                if t0 is None or final is None:
                    return None
                last_off = t0
                for e in trace:
                    if t0 <= e["t"] < t1 and e.get("mult"):
                        if abs(stops_of(e) - final) > 0.25:
                            last_off = e["t"]
                return round(last_off - t0, 2)
            back_room = [e for e in trace if e["x"] <= -2.3 and (cross_out is None or e["t"] < cross_out)]
            settle_in = settle_after(cross_in, stops_of(back_room[-1]) if back_room else ein, cross_out or 1e9)
            before_turn = [e for e in trace if e["t"] < turned_back]
            eend = eout  # (the last frame: looking at the house again, as at the start)
            eout = stops_of(before_turn[-1]) if before_turn else eout
            sout = before_turn[-1]["stops"] if before_turn else sout
            settle_out = settle_after(cross_out, eout, turned_back)
            # Overshoot: the exposure past where it ends up after coming out (pumping).
            after_out = [stops_of(e) for e in trace if cross_out and e["t"] > cross_out and e.get("mult")]
            overshoot = round(min(after_out) - eout, 2) if after_out else None
            note(f"W {label}: outside scene {sout} stops, inside {sin}: {(sout or 0) - (sin or 0):.2f} stops apart; "
                 f"eye {eout:+.2f} out / {ein:+.2f} in ({ein - eout:+.2f}); settles {settle_in} s going in, "
                 f"{settle_out} s coming out; under-shoot coming out {overshoot}; start/end outside differ "
                 f"{eend - eout0:+.2f}; frames median {fs['median_ms']:.2f} p99 {fs['p99_ms']:.2f} worst "
                 f"{fs['worst_ms']:.1f} hitches {fs['hitches']}")
            if fs["hitches"] > 1:
                problem(f"{label}: {fs['hitches']} hitches walking in and out (worst {fs['worst_ms']:.1f} ms)")
            if settle_out is not None and settle_out > 3.0:
                problem(f"{label}: coming out, the eye takes {settle_out} s to settle (blown out meanwhile)")
            if abs(eend - eout0) > 0.3:
                problem(f"{label}: the same outside view ends {eend - eout0:+.2f} stops off where it began")

        only = [c for c in os.environ.get("IO_ONLY", "").split(",") if c]
        if "W" in sections:
            for name, hours, weather, lamp_state in CONDITIONS:
                if only and name not in only:
                    continue
                def w(name=name, hours=hours, weather=weather, lamp_state=lamp_state):
                    tool("set_weather", dict(weather, weather_seconds=1000))
                    time_at(hours)
                    lamp_on(lamp_state)
                    tool("set_entity", {"id": door, "position": door_open})
                    editor.hover(30)
                    trace, fs = run_walk(name, WALK)
                    judge_walk(name, trace, fs)
                    if name == "noon":
                        trace, fs = run_walk("noon_run", 6.0)
                        judge_walk("noon_run", trace, fs)
                    rs = {}
                    for vname, (pos, look) in views.items():
                        cam(pos, look)
                        rs[vname] = shot(f"W_{name}_{vname}", settle=3.0, boxes=boxes.get(vname))
                    # Still inside: does the measured scene flicker (bounce noise, sparkle)?
                    cam(*views["room"])
                    time.sleep(1.0)
                    samples = []
                    for _ in range(60):
                        samples.append(eye_state()["stops"])
                    good = [s for s in samples if s is not None]
                    if len(good) > 5:
                        sd = statistics.pstdev(good)
                        note(f"W {name}: room still for 60 frames, scene stops spread {sd:.3f}")
                        if sd > 0.1:
                            problem(f"{name}: the room's measured light wavers {sd:.3f} stops standing still")
                    try:
                        wx = tool("get_weather")
                        row({"weather": name, "get_weather": wx})
                    except Exception as e:  # noqa: BLE001
                        print("indoor_outdoor: get_weather", e)
                    ro, rr = rs.get("room_out", {}), rs.get("room", {})
                    door_box = ro.get("door") or {}
                    note(f"W {name}: room lum {rr.get('lum')} clipped {rr.get('clipped')} crushed {rr.get('crushed')} "
                         f"blue/red {rr.get('blue_red')}; looking out: doorway clipped {door_box.get('clipped')}, "
                         f"wall lum {(ro.get('wall') or {}).get('lum')}; back room lum {rs.get('back_room', {}).get('lum')}")
                    if rr.get("blue_red") and rr["blue_red"] > 1.6 and not name.startswith("night"):
                        problem(f"{name}: the room is tinted blue (blue/red {rr['blue_red']})")
                safe(f"W_{name}", w)
            lamp_on(False)

        # ---------------------------------------------------------------------------------------- F ---
        if "F" in sections:
            def f():
                tool("set_weather", {"preset": "clear", "weather_seconds": 1000, "wetness": 0})
                outdoor = {
                    "street": ([0.0, h + 1.7, -20.0], [0.0, h + 1.5, 20.0]),
                    "house_sunny_wall": ([HX + 2.0, h + 1.7, HZ + 12.0], [HX, h + 1.5, HZ + Z]),
                    "house_shade_wall": ([HX + 2.0, h + 1.7, HZ - 12.0], [HX, h + 1.5, HZ - Z]),
                    "grove_under": ([0.0, h + 1.7, -95.0], [10.0, h + 2.5, -110.0]),
                    "grove_up": ([0.0, h + 1.7, -95.0], [2.0, h + 12.0, -100.0]),
                    "forest_edge": ([-60.0, h + 1.7, -60.0], [-110.0, h + 4.0, -120.0]),
                    "town_above": ([30.0, h + 40.0, 40.0], [0.0, h, 0.0]),
                }
                for hours in (12.0, 18.0):
                    time_at(hours)
                    for vname, (pos, look) in outdoor.items():
                        cam(pos, look)
                        shot(f"F_{hours:04.1f}_{vname}", settle=3.0)
            safe("F", f)

        # ---------------------------------------------------------------------------------------- S ---
        if "S" in sections:
            def linear(name, width=400):
                r = tool("capture_screenshot", {"max_width": width, "file_name": "io_" + name})
                with open(r["saved_to"], "rb") as f:
                    w, h_, px = decode_png(f.read())
                got = []  # (means of 8 x 8 pixels: a dark patch counts, a leaf moving little)
                for y in range(int(CROP[1] * h_), int(CROP[3] * h_) - 7, 8):
                    for x in range(int(CROP[0] * w), int(CROP[2] * w) - 7, 8):
                        got.append(sum(LIN[px[((y + j) * w + x + i) * 4 + 1]] for j in (1, 4, 6) for i in (1, 4, 6)) / 9)
                return got

            def settle(name, view, exposure, before, change, seconds=8.0):
                before()
                cam(*view)
                tool("set_lighting", {"exposure": exposure})
                time.sleep(10.0)
                shots = []
                t0 = time.time()
                change()
                while time.time() - t0 < seconds:
                    t = time.time() - t0
                    shots.append((t, linear("S_now")))
                time.sleep(12.0)
                last = linear("S_end_" + name)
                end = statistics.mean(last) or 1e-6
                off = [(t, statistics.mean(abs(a - b) for a, b in zip(px, last)) / end) for t, px in shots]
                # (Off by its worst tenth too: patches along the bricks' edges.)
                worst = [sorted(abs(a - b) for a, b in zip(px, last))[-len(last) // 10] / end for _, px in shots]
                until = {}
                for share in (0.1, 0.05, 0.02):
                    late = [t for t, d in off if d > share]
                    until[share] = round(max(late), 2) if late else 0.0
                row({"settle": name, "off": [[round(t, 3), round(d, 4)] for t, d in off], "worst": [round(w, 4) for w in worst],
                     "until": until, "light": end})
                at_ = {t: round(min(zip(off, worst), key=lambda o: abs(o[0][0] - t))[0][1], 3) for t in (0.25, 0.5, 1.0, 2.0, 4.0)}
                worst_ = {t: round(min(zip(off, worst), key=lambda o: abs(o[0][0] - t))[1], 3) for t in (0.25, 0.5, 1.0, 2.0, 4.0)}
                note(f"S {name}: within 10% after {until[0.1]} s, 5% {until[0.05]} s, 2% {until[0.02]} s; off by {at_}, "
                     f"its worst tenth {worst_} ({len(shots)} pictures)")

            def s():
                outside = (at(9.0, -3.0), at(2.0, 0.0, 1.4))
                room = views["room"]
                tool("set_render_settings", {"auto_exposure": False})
                wall = parts[[p["name"] for p in parts].index("wall north")]
                try:
                    for vname, view, light in (("outside", outside, 1.0), ("room", room, 8.0)):
                        settle(f"dusk_to_noon_{vname}", view, light, lambda: time_at(20.3), lambda: time_at(12.0))
                        settle(f"morning_to_evening_{vname}", view, light, lambda: time_at(7.0), lambda: time_at(18.0))
                        settle(f"clear_to_overcast_{vname}", view, light,
                               lambda: (time_at(12.0), tool("set_weather", {"preset": "clear"})),
                               lambda: tool("set_weather", {"preset": "overcast"}))
                        tool("set_weather", {"preset": "clear"})
                    settle("wall_out_room", (at(2.0, -2.5), at(-0.9, 3.5, 1.2)), 3.0, lambda: time_at(12.0),
                           lambda: tool("delete_entities", {"ids": [ids["wall north"]]}))
                    ids["wall north"] = tool("create_entity", wall)["id"]
                finally:
                    tool("set_lighting", {"exposure": 1.0})
                    tool("set_render_settings", {"auto_exposure": True})
                    time_at(12.0)
            safe("S", s)

        # ---------------------------------------------------------------------------------------- O ---
        if "O" in sections:
            level = {"exposure": 1.0}

            def patch(pos, look, settle=0.12):
                """Linear light (r, g, b) of the middle of the view, at exposure 1, whatever its brightness."""
                cam(pos, look)
                time.sleep(settle)
                for _ in range(6):
                    tool("set_lighting", {"exposure": level["exposure"]})
                    editor.hover(3)
                    path = tool("capture_screenshot", {"max_width": 320, "file_name": "io_O_patch"}).get("saved_to")
                    with open(path, "rb") as f:
                        w, h_, px = decode_png(f.read())
                    rgb, n = [0.0, 0.0, 0.0], 0
                    for y in range(int(h_ * 0.47), int(h_ * 0.53) + 1):
                        for x in range(int(w * 0.48), int(w * 0.52) + 1):
                            i = (y * w + x) * 4
                            for c in range(3):
                                rgb[c] += LIN[px[i + c]]
                            n += 1
                    rgb = [v / n for v in rgb]
                    top, was = max(rgb), level["exposure"]
                    if top > 0.7 and was > 0.02:
                        level["exposure"] = max(was / 8.0, 0.02)
                    elif top < 0.05 and was < 90.0:
                        level["exposure"] = min(was * 8.0, 90.0)
                    else:
                        break
                return [v / was for v in rgb]

            def bright(rgb):
                return 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]

            def inside_out():
                tool("set_weather", {"preset": "clear", "weather_seconds": 1000, "wetness": 0})
                tool("set_render_settings", {"auto_exposure": False, "bloom": False, "tone_mapper": "linear"})
                lamp_on(False)
                boxes_made = []
                bz, ih = -58.0, 2.6
                for i, (kind, t, over) in enumerate((("0.1", 0.1, 0.0), ("0.25", 0.25, 0.0), ("0.5", 0.5, 0.0),
                                                     ("eaves", 0.25, 1.0))):
                    bx, fb = -60.0 + i * 9.0, h + t
                    span = 3 + 2 * t
                    tool("create_entities", {"entities": [
                        cube(f"lamplit {kind} floor", bx, h + t / 2, bz, span, t, span, plaster),
                        cube(f"lamplit {kind} roof", bx, fb + ih + t / 2, bz, span + 2 * over, t, span + 2 * over, plaster),
                        cube(f"lamplit {kind} w", bx - 1.5 - t / 2, fb + ih / 2, bz, t, ih, span, plaster),
                        cube(f"lamplit {kind} e", bx + 1.5 + t / 2, fb + ih / 2, bz, t, ih, span, plaster),
                        cube(f"lamplit {kind} n", bx, fb + ih / 2, bz - 1.5 - t / 2, 3, ih, t, plaster),
                        cube(f"lamplit {kind} s", bx, fb + ih / 2, bz + 1.5 + t / 2, 3, ih, t, plaster)]})
                    glow = {"intensity": 3.0, "range": 9.0, "color": [1.0, 0.75, 0.45], "source_radius": 0.1}
                    inner = tool("create_entity", {**cube(f"lamplit {kind} lamp", bx, fb + ih - 0.5, bz, 0.2, 0.2, 0.2,
                                                          [0.9, 0.85, 0.7]), "lamp": {"on": False, **glow}})["id"]
                    boxes_made.append((kind, t, bx, fb, inner, glow))
                for hours, when in ((23.0, "night"), (12.0, "noon")):
                    time_at(hours)
                    for kind, t, bx, fb, inner, glow in boxes_made:
                        face = bz - 1.5 - t  # its north side: in the shade at noon
                        places = {
                            "wall": ([bx, fb + 1.6, face - 2.5], [bx, fb + 1.3, face]),
                            "wall top": ([bx, fb + 1.6, face - 2.0], [bx + 0.6, fb + ih - 0.15, face]),
                            "wall corner": ([bx + 1.5, fb + 1.6, face - 2.0], [bx + 1.45, fb + 1.3, face]),
                            "foot": ([bx, fb + 1.6, face - 1.8], [bx, h, face - 0.15]),
                            "roof": ([bx, fb + ih + 3.0, bz - 1.5], [bx, fb + ih + t, bz]),
                        }
                        got = {}
                        for on in (False, True):
                            tool("set_entity", {"id": inner, "lamp": {"on": on, **glow}})
                            cam(*places["wall"])
                            time.sleep(2.5)
                            got[on] = {k: patch(*v) for k, v in places.items()}
                        room = bright(patch([bx, fb + 1.5, bz + 0.8], [bx, fb + 1.3, bz - 1.5], settle=0.5))
                        tool("set_entity", {"id": inner, "lamp": {"on": False, **glow}})
                        leaks = {k: bright(got[True][k]) - bright(got[False][k]) for k in places}
                        row({"inside_out": kind, "when": when, "room": room, "off": got[False], "on": got[True]})
                        note(f"O {when} closed box {kind}, lamp on: inside wall {room:.4f}; outside it adds "
                             + ", ".join(f"{k} {v:.5f} ({100 * v / max(room, 1e-6):.2f}% of inside, "
                                         f"{bright(got[False][k]):.5f} before)" for k, v in leaks.items()))
                        if room < 0.01:
                            problem(f"O {when} box {kind}: the lamp hardly lights its own room ({room:.4f}): nothing tested")
                        for k, v in leaks.items():
                            # (By day a picture's steps are coarser than a hundredth of the lamp's light.)
                            if v > max(0.01 * room, 0.03 * bright(got[False][k])):
                                problem(f"O {when}: lamplight comes through a closed box ({kind}) onto its {k}: "
                                        f"{100 * v / max(room, 1e-6):.1f}% of the wall inside")
                # The doorway, open: light only, so that wood and grass read alike.
                tool("set_entity", {"id": door, "position": door_open})
                tool("set_render_settings", {"debug_view": "lighting"})
                steps = [-0.5 + 0.5 * i for i in range(18)]
                for hours, when in ((23.0, "night"), (20.2, "dusk"), (12.0, "noon")):
                    time_at(hours)
                    got = {}
                    for on in (False, True):
                        lamp_on(on)
                        cam(at(2.0, 0.0), at(5.0, 0.0, 0.0))
                        time.sleep(3.0)
                        line = []
                        for dx in steps:
                            ground = 0.0 if dx <= X + T else -FLOOR
                            line.append(patch(at(dx - 0.9, 0.0, 1.5), at(dx, 0.0, ground)))
                        got[on] = line
                    lamp_part = [[a - b for a, b in zip(p, q)] for p, q in zip(got[True], got[False])]
                    row({"doorway": when, "x": steps, "off": got[False], "on": got[True]})
                    for name, line in (("without the lamp", got[False]), ("with it", got[True]), ("the lamp's", lamp_part)):
                        note(f"O {when} doorway, {name}, by metres from the room's middle (door at {X}): "
                             + " ".join(f"{dx:g}:{bright(c):.4f}" for dx, c in zip(steps, line)))
                    if when != "noon":  # (by day the lamp's part is lost in the steps of the picture)
                        for (x0, a), (x1, b) in zip(zip(steps, lamp_part), zip(steps[1:], lamp_part[1:])):
                            ya, yb = bright(a), bright(b)
                            if x0 >= 1.5 and ya > 0.002 and not 0.45 < yb / ya < 1.25:
                                problem(f"O {when}: the lamp's light steps x{yb / ya:.2f} from {x0:g} to {x1:g} m")
                        tint = [c[2] / max(c[0], 1e-6) for c in lamp_part]
                        inner, outer = tint[steps.index(2.0)], tint[steps.index(4.5)]
                        note(f"O {when} doorway: the lamp's blue/red {inner:.3f} inside, {outer:.3f} outside")
                # And to look at: the house from the door's and the window's side, the eye free.
                tool("set_render_settings", {"debug_view": "lit", "auto_exposure": True})
                tool("set_lighting", {"exposure": 1.0})
                lamp_on(True)
                for hours, when in ((23.0, "night"), (20.2, "dusk"), (12.0, "noon")):
                    time_at(hours)
                    for name, pos, look in (("door", at(9.0, 3.0), at(X, 0.0, 1.0)), ("window", at(3.0, 11.0), at(1.0, Z, 1.2)),
                                            ("over_sill", at(1.0, Z + 1.5, 1.7), at(1.0, 0.0, 0.8)),
                                            ("threshold", at(0.5, 0.0), at(6.0, 0.0, 0.0))):
                        cam(pos, look)
                        shot(f"O_{when}_{name}", settle=2.5)
                lamp_on(False)

            def back_to_normal():
                tool("set_render_settings", {"debug_view": "lit", "auto_exposure": True, "bloom": True,
                                             "tone_mapper": "pbr_neutral"})
                tool("set_lighting", {"exposure": 1.0})
                time_at(12.0)
            safe("O", inside_out)
            safe("O (after)", back_to_normal)

        # ---------------------------------------------------------------------------------------- D ---
        if "D" in sections:
            def d():
                tool("set_weather", {"preset": "clear", "weather_seconds": 1000})
                time_at(9.0)  # the sun in the east: the open doorway lets it in
                cam(*views["room"])
                tool("set_entity", {"id": door, "position": door_open})
                time.sleep(4.0)

                def track(label, change):
                    base = eye_state()
                    change()
                    t0 = time.perf_counter()
                    rows = []
                    pics = {0.0: None, 0.5: None, 2.0: None, 5.0: None}
                    while time.perf_counter() - t0 < 6.0:
                        now = time.perf_counter() - t0
                        st = eye_state()
                        rows.append({"t": round(now, 3), **st})
                        for p in list(pics):
                            if pics[p] is None and now >= p:
                                pics[p] = shot(f"D_{label}_{p:.1f}s", settle=0.0)
                    row({"change": label, "base": base, "trace": rows})
                    final = rows[-1]["stops"]
                    last_off = 0.0
                    for e in rows:
                        if e["stops"] is not None and final is not None and abs(e["stops"] - final) > 0.15:
                            last_off = e["t"]
                    jumps = [abs(b["stops"] - a["stops"]) for a, b in zip(rows, rows[1:])
                             if a["stops"] is not None and b["stops"] is not None]
                    note(f"D {label}: scene {base['stops']} -> {final} stops, settled after {last_off:.2f} s, "
                         f"biggest frame-to-frame jump {max(jumps) if jumps else 0:.2f} stops")
                    if last_off > 3.0:
                        problem(f"{label}: the room's light takes {last_off:.2f} s to settle")
                track("door_shut", lambda: tool("set_entity", {"id": door, "position": door_shut}))
                track("door_open", lambda: tool("set_entity", {"id": door, "position": door_open}))
                lamp_on(True)
                time_at(23.0)
                time.sleep(3.0)
                track("lamp_off", lambda: lamp_on(False))
                track("lamp_on", lambda: lamp_on(True))
                lamp_on(False)
                time_at(13.0)
                time.sleep(3.0)
                track("wall_out", lambda: tool("delete_entities", {"ids": [ids["wall south a"]]}))

                # Teleports: settled in the back room, then straight out into the sun, and back.
                def teleport(label, src, dst):
                    cam(*src)
                    time.sleep(4.0)
                    cam(*dst)
                    t0 = time.perf_counter()
                    rows, pics = [], [0.0, 0.3, 0.7, 1.5, 3.0]
                    while time.perf_counter() - t0 < 5.0:
                        now = time.perf_counter() - t0
                        rows.append({"t": round(now, 3), **eye_state()})
                        if pics and now >= pics[0]:
                            shot(f"D_{label}_{pics.pop(0):.1f}s", settle=0.0)
                    row({"teleport": label, "trace": rows})
                    final = math.log2(rows[-1]["mult"])
                    last_off = max((e["t"] for e in rows if e.get("mult") and abs(math.log2(e["mult"]) - final) > 0.25),
                                   default=0.0)
                    note(f"D {label}: eye {math.log2(rows[0]['mult']):+.2f} -> {final:+.2f} stops, within 0.25 after {last_off:.2f} s")
                outside_view = (out_far, at(20.0, -6.0, 1.0))
                teleport("out_of_back_room", views["back_room"], outside_view)
                teleport("into_back_room", outside_view, views["back_room"])

                # Pumping: in the doorway, turning to look in and out every second.
                cam(at(X + 0.1, 0.0), at(-X, 0.0, 1.0))
                time.sleep(3.0)
                t0 = time.perf_counter()
                rows = []
                facing = "in"
                while time.perf_counter() - t0 < 10.0:
                    now = time.perf_counter() - t0
                    want = "in" if int(now) % 2 == 0 else "out"
                    if want != facing:
                        facing = want
                        cam(at(X + 0.1, 0.0), at(-X, 0.0, 1.0) if facing == "in" else at(X + 8.0, 0.0, 1.2))
                    rows.append({"t": round(now, 3), "facing": facing, **eye_state()})
                row({"pumping": rows})
                ex = [math.log2(e["mult"]) for e in rows if e.get("mult")]
                note(f"D doorway turning every second: eye swings {min(ex):+.2f} to {max(ex):+.2f} stops")
            safe("D", d)

        # (A last look: anything the log complained of.)
        try:
            for line in tool("get_log", {"count": 200}).get("lines", []):
                text = line if isinstance(line, str) else json.dumps(line)
                if "error" in text.lower() or "warn" in text.lower():
                    row({"log": text})
        except Exception as e:  # noqa: BLE001
            print("indoor_outdoor: get_log", e)
    finally:
        with open(os.path.join(out, "summary.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(summary + ["", "PROBLEMS:"] + problems) + "\n")
        print("indoor_outdoor: SUMMARY", flush=True)
        for s in summary:
            print("  ", s)
        print("indoor_outdoor: PROBLEMS", len(problems))
        for p in problems:
            print("  ", p)
        log.close()
        editor.close()
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
