#!/usr/bin/env python3
"""Destruction light probe: how the voxel bounce light keeps up when the world breaks. Fixed exposure,
linear tone mapper, sun 35 deg from the east, flat grey ground, the bounce light alone in the pictures
(debug view bounce_light: no sun, no shadow edge crossing the box); breakable rooms built as kits.
Sections (each alone: python destruction_light_probe.py giant_editor.exe H C):
  H  a hole: a sealed 8 x 8 m room; from inside, the north wall (no sun on it) is watched while a blow from
     inside knocks four panels (about 4 x 3 m) out of the east wall. Pictures as fast as they come for
     15 s: how long the bounce light takes to come in (settle: the last moment it is more than 10 % of
     the change off its final value), whether it flickers or goes dark first. Then the hole shut again
     (simulation off puts every piece back): how long the light takes to go.
  C  a collapse: a house knocked down next to a wall; the wall watched from outside: settle, voxel bricks
     pending/missing/overflow, light jobs waiting.
  R  rubble: 500 loose cubes (0.5 m) dropped in a heap by a wall; the wall beside the heap watched while
     they fall and once they rest (does moving rubble flicker the light).
  T  a street of 12 rooms, 24 blows 0.2 s apart down it, no pictures taken: frames (worst, p99, hitches),
     voxel queue, pool use, light jobs. (The others' pictures are slow frames themselves.)
A problem: a room not sealed, a blow that loosens nothing or opens no way out, a hole that lights nothing,
a full voxel pool or one that never catches up. One row a picture or step to
destruction_light_out/rows.jsonl, the results at the end and in summary.json. Silent.

    python destruction_light_probe.py giant_editor.exe [sections] [--background ...]"""
import json
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import LIN, Editor, decode_png, frame_stats  # noqa: E402

ROOM, HEIGHT, WALL = 8.0, 3.0, 0.3  # inside width/depth, inside height, wall thickness (m)
PANELS, PANEL_H = 4, 1.5  # panels along a wall, and their height (m): what a blow knocks out
WATCH = 15.0  # seconds a hole or a collapse is watched
SETTLE_OFF = 0.10  # settled once it stays within 10 % of the change of its final value
BLACK = 1e-4  # linear luminance taken for none (an 8-bit step is 3e-4)


def box_lum(width, height, pixels, box):
    """Mean linear luminance of `box` (fractions of the whole picture)."""
    x0, y0, x1, y1 = (int(box[0] * width), int(box[1] * height), int(box[2] * width), int(box[3] * height))
    n = lum = 0
    for y in range(y0, y1, 2):
        row = y * width * 4
        for x in range(x0, x1, 2):
            i = row + x * 4
            lum += 0.2126 * LIN[pixels[i]] + 0.7152 * LIN[pixels[i + 1]] + 0.0722 * LIN[pixels[i + 2]]
            n += 1
    return lum / n if n else 0.0


def room_pieces(hole=False):
    """A sealed room: floor, roof, four walls of about 2 x 1.5 m panels (0.3 m thick). `hole`: without the
    panels round the middle of its east wall."""
    c = [0.7, 0.68, 0.62]
    half, t = ROOM / 2, WALL
    pieces = [{"name": "floor", "shape": "cube", "position": [0, 0.1, 0], "scale": [ROOM + 2 * t, 0.2, ROOM + 2 * t],
               "base_color": [0.45, 0.4, 0.35]},
              {"name": "roof", "shape": "cube", "position": [0, 0.2 + HEIGHT + 0.15, 0],
               "scale": [ROOM + 2 * t + 0.4, 0.3, ROOM + 2 * t + 0.4], "base_color": [0.4, 0.2, 0.15]}]
    for side, (nx, nz) in enumerate(((1, 0), (-1, 0), (0, 1), (0, -1))):
        length = ROOM + 2 * t if nx else ROOM  # the corners belong to the east and west walls
        wide = length / PANELS
        for k in range(PANELS):
            along = -length / 2 + wide * (k + 0.5)
            for r in range(int(HEIGHT / PANEL_H)):
                y = 0.2 + PANEL_H * (r + 0.5)
                if nx:
                    pos, scale = [nx * (half + t / 2), y, along], [t, PANEL_H, wide]
                else:
                    pos, scale = [along, y, nz * (half + t / 2)], [wide, PANEL_H, t]
                if hole and nx == 1 and abs(along) < wide:
                    continue
                pieces.append({"name": f"w{side}_{k}_{r}", "shape": "cube", "position": pos, "scale": scale,
                               "base_color": c, "surface": "concrete"})
    return pieces


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, letters, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--") or (i > 0 and args[i - 1] in ("--backend", "--frames")):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("HCRT")
    here = os.path.dirname(os.path.abspath(exe))
    out = os.path.join(here, "destruction_light_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "destruction_light_probe", timeout=3600, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    summary, problems = {}, []
    state = {"n": 0}

    def say(*a):
        print("destruct_light:", *a, flush=True)

    def row(r):
        log.write(json.dumps(r) + "\n")
        log.flush()

    def gi_state():
        lf = editor.last_frame()
        v, gi = lf.get("voxels", {}), lf.get("gi", {})
        return {"pending": v.get("pending"), "missing": v.get("missing"), "overflow": v.get("overflow"),
                "bricks": v.get("bricks"), "capacity": v.get("capacity"), "rebuilds": v.get("rebuilds"),
                "voxel_cpu_ms": v.get("cpu_ms"), "gi_lit": gi.get("lit"), "gi_waiting": gi.get("waiting")}

    def look(pos, at):
        tool("set_camera", {"position": [round(x, 3) for x in pos], "look_at": [round(x, 3) for x in at],
                            "vertical_fov_degrees": 70.0})

    def picture(box):
        state["n"] += 1
        r = tool("capture_screenshot", {"max_width": 320, "file_name": f"dl_{state['n']}"})
        path = r.get("saved_to")
        for _ in range(50):
            if path and os.path.exists(path):
                break
            time.sleep(0.05)
        with open(path, "rb") as f:
            w, h, px = decode_png(f.read())
        os.remove(path)
        return box_lum(w, h, px, box)

    def watch(label, box, seconds=WATCH, keep=None):
        """Pictures as fast as they come for `seconds`: (t, lum, gi state) rows and the settle time."""
        t0 = time.perf_counter()
        rows = []
        while True:
            t = time.perf_counter() - t0
            if t > seconds:
                break
            lum = picture(box)
            g = gi_state()
            rows.append({"t": round(t, 3), "lum": round(lum, 5), **g})
            if keep and len(rows) in keep:
                tool("capture_screenshot", {"max_width": 800, "file_name": f"dl_{label}_{len(rows)}"})
        end = [r["lum"] for r in rows if r["t"] > seconds - 2.0] or [rows[-1]["lum"]]
        final = sum(end) / len(end)
        change = max(abs(r["lum"] - final) for r in rows)
        # (Of the change, not of the final value: a room gone dark ends at nothing.)
        off = [r for r in rows if abs(r["lum"] - final) > max(SETTLE_OFF * change, 4 * BLACK)]
        settle = off[-1]["t"] if off else 0.0
        lums = [r["lum"] for r in rows]
        flicker = (max(end) - min(end)) / max(final, BLACK)
        res = {"label": label, "first": rows[0]["lum"] if rows else None, "final": round(final, 5),
               "settle_s": settle, "lowest": round(min(lums), 5), "highest": round(max(lums), 5),
               "flicker_last2s": round(flicker, 3),
               "pending_most": max((r["pending"] or 0) for r in rows), "missing_most": max((r["missing"] or 0) for r in rows),
               "overflow_most": max((r["overflow"] or 0) for r in rows),
               "gi_waiting_most": max((r["gi_waiting"] or 0) for r in rows), "pictures": len(rows)}
        for r in rows:
            row({"label": label, **r})
        if res["overflow_most"]:
            problems.append(f"{label}: the voxel pool overflowed")
        say(label, json.dumps(res))
        summary[label] = res
        return res

    def open_ways(origin, dirs, far):
        """How many of the rays from `origin` go `far` metres without meeting anything."""
        return sum(0 if tool("raycast", {"origin": origin, "direction": d, "max_distance": far}).get("hit") else 1 for d in dirs)

    def wait_bodies():
        for _ in range(300):
            p = tool("get_physics")
            if p["waiting"] == 0 and p.get("ground_waiting", 0) == 0:
                return
            editor.hover(5)

    try:
        say(tool("get_engine_info").get("adapter"))
        tool("set_window_size", {"width": 1600, "height": 900})
        tool("new_scene")
        tool("create_terrain", {"from": [-400, -400], "to": [399, 399], "samples": 128})
        tool("set_terrain_material", {"base_color": [0.3, 0.3, 0.3], "roughness": 1.0})
        ground = round(tool("get_terrain", {"points": [[0, 0]]})["heights"][0], 3)
        try:
            tool("set_time", {"on": False})
        except Exception:  # noqa: BLE001
            pass
        tool("set_weather", {"ground_level": ground, "weather_seconds": 5000.0, "preset": "fair", "cloud_cover": 0.0})
        tool("set_lighting", {"sun_elevation_degrees": 35.0, "sun_azimuth_degrees": 90.0, "exposure": 1.0})
        tool("set_render_settings", {"auto_exposure": False, "bloom": False, "tone_mapper": "linear",
                                     "debug_view": "bounce_light"})
        tool("create_kit", {"name": "room", "pieces": room_pieces(), "breakable": True})
        tool("create_kit", {"name": "room with a hole", "pieces": room_pieces(hole=True), "breakable": True})
        half = ROOM / 2
        eye = 1.6 + 0.2
        north_box = (0.3, 0.3, 0.7, 0.6)  # the middle of the picture: the north wall's inside

        if "H" in sections:
            room = tool("create_entity", {"kit": "room", "position": [0.0, ground, 0.0]})["id"]
            tool("simulate", {"on": True})
            wait_bodies()
            middle = [0.0, ground + 1.7, 0.0]
            level = [[math.cos(a * math.pi / 60), 0.0, math.sin(a * math.pi / 60)] for a in range(120)]
            dirs = level + [[d[0], u, d[2]] for d in level for u in (-0.6, 0.6)]
            if open_ways(middle, dirs, 8.0):
                problems.append("H: the sealed room is not sealed")
            look([0.0, ground + eye, 1.0], [0.0, ground + eye, -half])
            time.sleep(4.0)
            sealed = watch("H_sealed", north_box, seconds=4.0)
            # The four panels round the middle of the east wall (+x), pushed out of the room: thrown in, they
            # would cross the view. (Short of the floor and the roof: without them the whole room falls.)
            # (Panels knocked loose may rock back into their places, on a real GPU's clock: then again, harder.)
            impulse, loosened = 4.0e4, 0
            for blow in range(3):
                hit = tool("impact", {"point": [half - 0.6, ground + 0.2 + PANEL_H, 0.0], "radius": 1.3, "impulse": impulse})
                loosened = max(loosened, hit.get("loosened") or 0)
                say("hole loosened", hit.get("loosened"), "impulse", impulse)
                res = watch("H_hole", north_box, keep={1, 5, 20, 40, 100})
                res["open_ways"] = open_ways(middle, dirs, 8.0)  # (rays out of the room: 0, no hole)
                res["blows"] = blow + 1
                if res["open_ways"]:
                    break
                impulse *= 3.0
            hit["loosened"] = loosened
            res["knocked_out"] = bool(res["open_ways"])
            if not res["open_ways"]:
                # (The loose panels stayed wedged. The light's part does not wait on that: the same room with
                # the panels gone, in its place in one frame.)
                problems.append(f"H: {res['blows']} blows left the wall shut ({loosened} panels loosened)")
                tool("simulate", {"on": False})
                tool("delete_entities", {"ids": [room]})
                room = tool("create_entity", {"kit": "room with a hole", "position": [0.0, ground, 0.0]})["id"]
                res = {**watch("H_gone", north_box, keep={1, 5, 20, 40, 100}), "knocked_out": False,
                       "open_ways": open_ways(middle, dirs, 8.0)}
            tool("set_render_settings", {"debug_view": "lit"})
            look([-3.0, ground + eye, 2.5], [half, ground + 1.2, -0.5])
            time.sleep(1.0)
            tool("capture_screenshot", {"max_width": 800, "file_name": "dl_H_the_hole"})
            tool("set_render_settings", {"debug_view": "bounce_light"})
            look([0.0, ground + eye, 1.0], [0.0, ground + eye, -half])
            res["loosened"] = hit.get("loosened")
            res["stops_over_sealed"] = round(math.log2(max(res["final"], BLACK) / max(sealed["final"], BLACK)), 2)
            if not res["open_ways"]:
                problems.append("H: no hole to see light through")
            elif hit["loosened"] > 8:
                problems.append(f"H: the blow took the room down ({hit['loosened']} pieces), not a hole")
            elif res["stops_over_sealed"] < 0.5:
                problems.append(f"H: a hole hardly lights the wall across from it ({res['stops_over_sealed']} stops)")
            if res["knocked_out"]:
                tool("simulate", {"on": False})  # every piece back: the hole shuts
            else:
                tool("delete_entities", {"ids": [room]})
                tool("create_entity", {"kit": "room", "position": [0.0, ground, 0.0]})
            watch("H_shut", north_box)

        if "C" in sections:
            ox = 60.0
            tool("create_entity", {"name": "shaded wall", "shape": "cube", "position": [ox - 9.0, ground + 4.0, 0.0],
                                          "scale": [1.0, 8.0, 16.0], "base_color": [0.6, 0.6, 0.6], "roughness": 1.0})
            tool("create_entity", {"kit": "room", "position": [ox, ground, 0.0]})
            tool("simulate", {"on": True})
            wait_bodies()
            # the wall's east face (toward the house and the sun), seen from the north-east
            look([ox - 2.0, ground + 2.0, 12.0], [ox - 8.5, ground + 2.0, 0.0])
            time.sleep(4.0)
            watch("C_before", (0.30, 0.32, 0.52, 0.5), seconds=4.0)
            hit = tool("impact", {"point": [ox, ground + 1.0, 0.0], "radius": 8.0, "impulse": 3.0e5})
            res = watch("C_collapse", (0.30, 0.32, 0.52, 0.5), keep={1, 10, 30, 60})
            res["loosened"] = hit.get("loosened")
            if not hit.get("loosened"):
                problems.append("C: the blow loosened nothing")

        if "R" in sections:
            rx = -60.0
            tool("create_entity", {"name": "rubble wall", "shape": "cube", "position": [rx, ground + 3.0, -6.0],
                                   "scale": [16.0, 6.0, 1.0], "base_color": [0.6, 0.6, 0.6], "roughness": 1.0})
            tool("simulate", {"on": True})
            look([rx, ground + 2.0, 8.0], [rx, ground + 1.0, -6.0])
            time.sleep(3.0)
            watch("R_before", (0.28, 0.25, 0.46, 0.55), seconds=4.0)
            crates = [{"name": f"rubble{i}", "shape": "cube", "body": "dynamic", "scale": [0.5, 0.5, 0.5],
                       "base_color": [0.55, 0.5, 0.45],
                       "position": [rx + 1.0 + (i % 10) * 0.7, ground + 3.0 + (i // 100) * 0.8, -4.5 + ((i // 10) % 10) * 0.45]}
                      for i in range(500)]
            tool("create_entities", {"entities": crates})
            watch("R_falling", (0.28, 0.25, 0.46, 0.55), keep={1, 10, 40})

        if "T" in sections:
            tx = 0.0
            ids = [tool("create_entity", {"kit": "room", "position": [tx + 12.0 * (k % 6) - 30.0, ground, 120.0 + 14.0 * (k // 6)]})
                   for k in range(12)]
            tool("simulate", {"on": True})
            wait_bodies()
            look([tx, ground + 30.0, 80.0], [tx, ground, 127.0])
            time.sleep(4.0)
            times, recorded = [], editor.begin_frames()
            t0 = time.perf_counter()
            rows = []
            for k in range(24):
                p = [tx + 12.0 * (k % 6) - 30.0 + (k % 2) * 3.0, ground + 1.0, 120.0 + 14.0 * ((k // 6) % 2)]
                hit = tool("impact", {"point": p, "radius": 5.0, "impulse": 2.0e5})
                time.sleep(0.2)
                rows.append({"k": k, "t": round(time.perf_counter() - t0, 2), "loosened": hit.get("loosened"), **gi_state()})
                times, recorded = editor.read_frames(times, recorded, k)
            for _ in range(40):
                time.sleep(0.25)
                rows.append({"t": round(time.perf_counter() - t0, 2), **gi_state()})
                times, recorded = editor.read_frames(times, recorded, 24)
            editor.end_frames(times)
            fs = {name: round(v, 2) for name, v in frame_stats(times).items()}
            for r in rows:
                row({"label": "T_street", **r})
            res = {"rooms": len(ids), **fs, "pending_most": max((r["pending"] or 0) for r in rows),
                   "missing_most": max((r["missing"] or 0) for r in rows),
                   "overflow_most": max((r["overflow"] or 0) for r in rows),
                   "bricks_most": max((r["bricks"] or 0) for r in rows), "capacity": rows[-1]["capacity"],
                   "gi_waiting_most": max((r["gi_waiting"] or 0) for r in rows),
                   "pending_clear_s": next((r["t"] for r in rows if r["t"] > rows[23]["t"] and not r["pending"]), None)}
            if sum(r.get("loosened") or 0 for r in rows) == 0:
                problems.append("T: the blows loosened nothing")
            if res["overflow_most"]:
                problems.append("T: the voxel pool overflowed")
            if res["pending_clear_s"] is None:
                problems.append("T: the voxel world never caught up")
            say("T_street", json.dumps(res))
            summary["T_street"] = res
            tool("capture_screenshot", {"max_width": 800, "file_name": "dl_T_after"})
    except Exception as e:  # noqa: BLE001
        problems.append(f"error: {e}")
        say("ERROR", e)
    finally:
        for label, res in summary.items():
            row({"label": label, "result": res})
        summary["problems"] = problems
        json.dump(summary, open(os.path.join(out, "summary.json"), "w", encoding="utf-8"), indent=1)
        say("summary", json.dumps(summary))
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            pass
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
