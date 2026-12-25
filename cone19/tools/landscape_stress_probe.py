#!/usr/bin/env python3
"""Landscape stress probe (thread "Stress test the landscape", 12-18): tries to break the ground (the
height field terrain, its meshes, physics, far ground, sculpting, painting and stomps) and to find
where it stalls a frame. Sections (each can be run alone: python landscape_stress_probe.py exe A C):
  A  the biggest ground there may be: 8 km x 8 km of hills (16,384 tiles of 64 m, 1 m apart) made in
     four commands, then waited on until every mesh is built; each command and the frames while the
     meshes build are timed
  B  flights over it: 90 m/s at 20 m over the hills, 300 m/s at 600 m, a dive from 3 km to the ground
  C  stomps while simulating: 60 of the biggest craters (200 m, 100 m deep) one after another on the
     same spot and spread out, 400 footprints in a fast walk (a giant's strides), then stopping (the
     ground put back) timed
  D  sculpting: the biggest dabs (2 km raise, smooth, flatten), a long fast drag, undo and redo of them
  E  painting: eight layers, a 1 km dab of each of the seven painted ones, erase, undo
  F  extremes: a tile of +-10 km spikes (cliffs 20 km tall), a 10 km cliff edge, ground 90,000 km out
     (precision), 8 and 128 samples a side, a 8192 x 8192 16-bit height map imported over 4 km,
     removing and undoing everything
  G  textured ground: eight layers with colour, normal and roughness images and relief (displacement)
     images at the most relief (2 m), overlapping slope and height bands, painted blends; relief at its
     default, its most detail and reach (16 vertices a sample, 25 tiles) and off; flights at walking pace,
     90 m/s and 300 m/s over it (relief building behind), close-ups; odd images (8192 a side, 3 x 5,
     the smallest tiling), a missing file
Pictures to screenshots/ (land_*), one row a step to landscape_stress_out/steps.jsonl: the command's
time (ms, on the main thread: a frame waits on it), the frames after it (count, worst, p99, over 25 ms)
and the terrain's state (tiles, meshes building).

A section run alone makes the ground it needs. LAND_QUARTERS=1: 4 km x 4 km of ground in A's place (under
32 GB of memory: the biggest takes some 16 GB). The flights' speeds are per frame: metres a stop, a frame
or two a stop. Exits 1 when a step failed (a refusal not expected, a mesh never built, ...).

    python landscape_stress_probe.py giant_editor.exe [sections] [--background]"""
import json
import math
import os
import random
import struct
import sys
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, frame_stats  # noqa: E402

HALF = 4096.0      # the biggest ground: 8,192 m a side (4 x 4096 tiles at 64 samples)
QUARTERS = [((-HALF, -HALF), (0.0, 0.0)), ((0.0, -HALF), (HALF, 0.0)),
            ((-HALF, 0.0), (0.0, HALF)), ((0.0, 0.0), (HALF, HALF))]
HILLS = {"base": 0, "amplitude": 150, "size": 1500, "octaves": 6, "seed": 7}


def write_png(path, width, height, channels, pixel):
    """An 8-bit PNG (grey or RGB) of pixel(i, j) -> tuple of `channels` bytes."""
    raw = bytearray()
    for j in range(height):
        raw.append(0)
        for i in range(width):
            raw.extend(pixel(i, j))
    def chunk(kind, data):
        c = struct.pack(">I", len(data)) + kind + data
        return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    colour = {1: 0, 3: 2}[channels]
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, colour, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b""))


def stones(side, seed):
    """A stony relief: round-topped stones on a low ground (grey levels, `side` a side, wrapping)."""
    rng = random.Random(seed)
    h = [[40] * side for _ in range(side)]
    for _ in range(side * side // 900):
        cx, cz, r = rng.randrange(side), rng.randrange(side), rng.uniform(side / 60, side / 14)
        top = rng.uniform(140, 255)
        ri = int(r) + 1
        for dz in range(-ri, ri + 1):
            for dx in range(-ri, ri + 1):
                d2 = (dx * dx + dz * dz) / (r * r)
                if d2 < 1.0:
                    v = top * math.sqrt(1.0 - d2)
                    row = h[(cz + dz) % side]
                    x = (cx + dx) % side
                    if v > row[x]:
                        row[x] = int(v)
    return h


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
    sections = set("".join(letters).upper()) or set("ABCDEFG")  # (H, round two: by name)
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "landscape_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "landscape_stress_probe", timeout=5400, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    real = editor.real_gpu()
    failures = []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}

    def frames_since():
        """Frame times since the last call (the editor keeps its last 240)."""
        ft = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": 20.0})["frame_times"]
        new = ft["recorded"] - state["recorded"]
        # The slow frames' phases: the slowest since the last row is written with it (where its time went).
        for frame in (ft.get("phases") or {}).get("slow", []):
            less = frame["ms"] - frame["phases"].get("mcp", 0.0)
            if state.get("slow") is None or less > state["slow"]["ms"] - state["slow"]["phases"].get("mcp", 0.0):
                state["slow"] = frame
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else []), new > len(recent)

    def terrain_state():
        t = tool("get_terrain")
        m = t.get("meshes", {})
        return {"tiles": t["tiles"], "drawn": m.get("tiles"), "building": m.get("building"),
                "triangles": m.get("triangles"), "coarse": m.get("coarse"), "restriding": m.get("restriding"),
                "memory_mb": t.get("memory_mb")}

    def row(step, cmd_ms=None, times=None, lost=False, extra=None):
        r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
        if times:
            s = sorted(times)
            r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                      "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                      "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
        if lost:
            r["frames_lost"] = True
        slow, state["slow"] = state.get("slow"), None
        if slow and times:
            top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:5]
            # (mcp: the command itself, or the editor waiting on this script between two of its
            # calls: `less_mcp` is the frame without it.)
            r["slowest"] = {"ms": round(slow["ms"], 1), "less_mcp": round(slow["ms"] - slow["phases"].get("mcp", 0.0), 1),
                            "phases": {k: round(v, 1) for k, v in top if v >= 0.5}}
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("land:", json.dumps(r), flush=True)
        return r

    def timed(step, name, arguments=None, hover=20, expect_fail=False, may_fail=False):
        """Runs a command, times it, then hovers `hover` frames and reads their times."""
        frames_since()
        t0 = time.perf_counter()
        error = None
        result = None
        try:
            result = tool(name, arguments)
        except Exception as e:  # noqa: BLE001
            error = str(e)
        ms = (time.perf_counter() - t0) * 1000.0
        editor.hover(hover)
        times, lost = frames_since()
        extra = {"error": error[:300]} if error else {}
        if error and not expect_fail and not may_fail:
            failures.append(f"{step}: {error[:300]}")
        if not error and expect_fail:
            failures.append(f"{step}: was taken (expected a refusal)")
        row(step, ms, times, lost, extra)
        return result

    def wait_built(step, limit_s=600):
        """Hovers until no terrain mesh is building; the frames meanwhile, read every 100."""
        t0 = time.monotonic()
        times, lost = [], False
        frames_since()
        while True:
            editor.hover(100)
            more, l2 = frames_since()
            times += more
            lost = lost or l2
            s = terrain_state()
            if not s["building"] or time.monotonic() - t0 > limit_s:
                break
        took = time.monotonic() - t0
        if s["building"]:
            failures.append(f"{step}: still {s['building']} tiles building after {limit_s} s")
        row(step, None, times, lost, dict(s, wait_s=round(took, 1)))

    def cam(pos, look):
        tool("set_camera", {"position": pos, "look_at": look})

    def ground(x, z):
        h = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
        return 0.0 if h is None else h

    def shot(name, settle=60):
        editor.hover(settle)
        try:
            tool("capture_screenshot", {"max_width": 3840 if real else 640, "file_name": "land_" + name})
        except Exception as e:  # noqa: BLE001
            failures.append(f"shot {name}: {e}")

    def fly(step, path):
        """Flies (position, look_at) stops, one set_camera a stop; the frames read every 100."""
        frames_since()
        times, lost = [], False
        t0 = time.perf_counter()
        for k, (p, l) in enumerate(path):
            cam(p, l)
            if k % 100 == 99:
                more, l2 = frames_since()
                times += more
                lost = lost or l2
        more, l2 = frames_since()
        times += more
        row(step, None, times, lost or l2, dict(terrain_state(), wall_s=round(time.perf_counter() - t0, 1)))
        return times

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("land: FAILED", label, e, flush=True)

    small = os.environ.get("LAND_QUARTERS", "4") != "4"
    half = 2048.0 if small else HALF  # the ground's half side
    S = half / HALF                   # places and lengths below are the big ground's, scaled to it

    def need_ground():
        """A section run alone: the ground A makes (quickly: no pictures)."""
        if terrain_state()["tiles"] > 0:
            return
        quarters = [((-2048.0, -2048.0), (2048.0, 2048.0))] if small else QUARTERS
        for k, (a, b) in enumerate(quarters):
            timed(f"ground_q{k}", "create_terrain", {"from": list(a), "to": list(b), "hills": HILLS, "samples": 64})
        wait_built("ground_built", 1800)

    info = tool("get_engine_info")
    print("land: backend", info["backend"], "gpu", info.get("adapter"), flush=True)
    timed("clear", "remove_terrain", {"all": True}, expect_fail=False)
    tool("set_camera", {"position": [0, 400, -600], "look_at": [0, 0, 0]})

    def biggest_ground():
        # LAND_QUARTERS=1: a quarter of it (4 km x 4 km), for machines with under 32 GB.
        nonlocal small, half, S
        quarters = [((-2048.0, -2048.0), (2048.0, 2048.0))] if small else QUARTERS
        for k, (a, b) in enumerate(quarters):
            made = timed(f"A_create_q{k}", "create_terrain",
                         {"from": list(a), "to": list(b), "hills": HILLS, "samples": 64}, may_fail=not small)
            if made is None and not small:
                # Refused: more than half this machine's memory (the editor says so). 4 km in its place.
                print("land: the biggest ground does not fit this machine's memory: 4 km x 4 km in its place", flush=True)
                small, half, S = True, 2048.0, 0.5
                timed("A_clear_refused", "remove_terrain", {"all": True})
                timed("A_create_4km", "create_terrain",
                      {"from": [-2048, -2048], "to": [2048, 2048], "hills": HILLS, "samples": 64})
                break
        if not small:
            timed("A_create_17th_refused", "create_terrain",
                  {"from": [HALF, 0], "to": [HALF + 64, 64], "hills": HILLS}, expect_fail=True)
        wait_built("A_meshes_built", 1800)
        cam([0, 1500, -3000], [0, 0, 0])
        shot("A_overview")
        cam([0, 4000, -9000], [0, 0, 0])
        shot("A_far_overview")

    def flights():
        need_ground()
        gy = ground(-3000 * S, 0)
        path = []
        for k in range(1500):  # 1.5 m a stop (a frame or two each: 90 m/s and more at 60 frames a second)
            x = -3000 * S + 1.5 * k
            path.append(([x, None, 0.0], [x + 100, None, 0.0]))
        # Heights along the path, read in batches (get_terrain takes 4096 points).
        hs = tool("get_terrain", {"points": [[p[0][0], 0.0] for p in path]})["heights"]
        hs = [gy if h is None else h for h in hs]
        low = [([p[0], h + 20.0, 0.0], [l[0], h + 15.0, 0.0]) for (p, l), h in zip(path, hs)]
        fly("B_low_90ms", low)
        high = [([-3500 * S + 5.0 * k, 600.0, -2000 * S + 2.0 * k], [-3400 * S + 5.0 * k, 450.0, -1900 * S + 2.0 * k])
                for k in range(int(1400 * S))]
        fly("B_high_300ms", high)
        dive = [([1000.0, 3000.0 - 2.0 * k, 1000.0], [1000.0 + 50, 0.0, 1050.0]) for k in range(1490)]
        gy = ground(1000, 1000)
        dive = [d for d in dive if d[0][1] > gy + 2.0]
        fly("B_dive_3km", dive)
        cam([0, ground(0, 0) - 30.0, 0], [100, ground(0, 0) - 30.0, 0])
        shot("B_under_ground")

    def stomps():
        need_ground()
        timed("C_simulate_on", "simulate", {"on": True})
        try:
            stomp_storm()
        finally:
            timed("C_simulate_off_restore", "simulate", {"on": False}, hover=60)
        wait_built("C_rebuilt_after_restore")

    def stomp_storm():
        x0, z0 = 500.0, 500.0
        cam([x0 - 500, ground(x0, z0) + 300, z0 - 500], [x0, ground(x0, z0), z0])
        # (The camera was put here in one frame: the editor brings the world in with a loading
        # screen's shares of a frame until nothing comes for a while (view_jump.h). Stomps in a
        # game are at play's shares: waited out first, and the slow craters a second apart.)
        wait_built("C_view_settled")
        editor.hover(240)
        for k in range(30):
            timed(f"C_crater_same_{k}", "dent_ground",
                  {"point": [x0, 0, z0], "radius": 200, "depth": 100, "rim": 1.0}, hover=4)
        shot("C_crater_stack")
        rng = random.Random(3)
        for k in range(30):
            x, z = rng.uniform(-3800, 3800) * S, rng.uniform(-3800, 3800) * S
            timed(f"C_crater_spread_{k}", "dent_ground", {"point": [x, 0, z], "radius": 200, "depth": 100}, hover=4)
        # A giant walking 40 m/s: a 12 m long footprint every 0.3 s (stride 12 m), 400 of them.
        # (The cut to the walk's start is a view jump: its loading shares are waited out first.)
        x0 = -0.9 * half
        cam([x0 - 30, ground(x0, 0) + 25, 30], [x0, ground(x0, 0), 0])
        wait_built("C_walk_view_settled")
        editor.hover(240)
        frames_since()
        t0 = time.perf_counter()
        worst_cmd = 0.0
        times = []
        for k in range(400):
            x = -0.9 * half + (12.0 * k) % (1.8 * half)
            side = 4.0 if k % 2 else -4.0
            c0 = time.perf_counter()
            tool("dent_ground", {"point": [x, 0, side], "radius": 2.5, "depth": 0.8, "stretch": 2.4, "yaw": 0})
            worst_cmd = max(worst_cmd, (time.perf_counter() - c0) * 1000.0)
            cam([x - 30, ground(x, 0) + 25, 30], [x, ground(x, 0), 0])
            if k % 50 == 49:
                more, _ = frames_since()
                times += more
        row("C_footprints_400", worst_cmd, times, False, {"wall_s": round(time.perf_counter() - t0, 1)})
        x = -0.9 * half + 12.0 * 100
        cam([x - 30, ground(x, 0) + 25, 30], [x, ground(x, 0), 0])
        shot("C_footprints")

    def sculpting():
        need_ground()
        timed("D_raise_2km", "sculpt_terrain", {"op": "raise", "points": [[0, 0]], "radius": 2000, "strength": 300})
        timed("D_smooth_2km", "sculpt_terrain", {"op": "smooth", "points": [[0, 0]], "radius": 2000, "strength": 1})
        timed("D_flatten_2km", "sculpt_terrain",
              {"op": "flatten", "points": [[1000, 1000]], "radius": 2000, "strength": 1, "height": 50})
        timed("D_too_big_refused", "sculpt_terrain",
              {"op": "raise", "points": [[0, 0], [4000, 0]], "radius": 2000, "strength": 1}, expect_fail=True)
        # A fast drag: one call a frame, 25 m a frame, radius 30 (the editor's brush tool's way).
        frames_since()
        worst = 0.0
        times = []
        for k in range(240):
            x = (-3000 + 25.0 * k) * S
            c0 = time.perf_counter()
            tool("sculpt_terrain", {"op": "raise", "points": [[x - 25 * S, 300], [x, 300]], "radius": 30, "strength": 2,
                                    "continues": k > 0})
            worst = max(worst, (time.perf_counter() - c0) * 1000.0)
            if k % 60 == 59:
                more, _ = frames_since()
                times += more
        row("D_drag_240_calls", worst, times)
        wait_built("D_meshes_after_sculpt")
        cam([-200, 700, -1600], [0, 200, 0])
        shot("D_sculpted")
        for k in range(4):
            timed(f"D_undo_{k}", "undo", hover=10)
        for k in range(4):
            timed(f"D_redo_{k}", "redo", hover=10)
        for k in range(4):
            timed(f"D_undo_again_{k}", "undo", hover=10)
        wait_built("D_meshes_after_undo")

    def painting():
        need_ground()
        colours = [[0.2, 0.3, 0.1], [0.4, 0.35, 0.25], [0.5, 0.5, 0.5], [0.15, 0.25, 0.1],
                   [0.6, 0.55, 0.4], [0.3, 0.2, 0.15], [0.8, 0.8, 0.85], [0.1, 0.1, 0.1]]
        layers = [{"base_color": c, "tiling": 4.0 + k} for k, c in enumerate(colours)]
        timed("E_layers_8", "set_terrain_layers", {"layers": layers})
        rng = random.Random(5)
        for layer in range(1, 8):
            pts = [[rng.uniform(-3000, 3000) * S, rng.uniform(-3000, 3000) * S]]
            timed(f"E_paint_1km_l{layer}", "paint_terrain", {"layer": layer, "points": pts, "radius": 1000, "strength": 1})
        timed("E_erase_1km", "paint_terrain", {"op": "erase", "layer": 3, "points": [[0, 0]], "radius": 1000, "strength": 1})
        cam([0, 2500, -4500], [0, 0, 0])
        shot("E_painted")
        for k in range(3):
            timed(f"E_undo_{k}", "undo", hover=10)

    def extremes():
        need_ground()
        n = tool("get_terrain")["samples"]
        spikes = [10000.0 if (i + j) % 2 else -10000.0 for j in range(n) for i in range(n)]
        timed("F_spike_tile", "set_terrain_heights", {"cell": [2, 2], "heights": spikes})
        cliff = [10000.0 if i >= n // 2 else 0.0 for j in range(n) for i in range(n)]
        timed("F_cliff_tile", "set_terrain_heights", {"cell": [4, 2], "heights": cliff})
        wait_built("F_spikes_built", 120)
        cam([200, 400, -300], [200, 100, 160])
        shot("F_spikes")
        cam([200, 12000, -3000], [260, 5000, 160])
        shot("F_spikes_high")
        timed("F_heights_out", "get_terrain", {"points": [[160.5, 160.5], [300.25, 160.0], [288.0, 160.0]]})
        # A height map: 8192 x 8192 16-bit (128 MB) over 4 km.
        path = os.path.join(here, "land_stress_8k.r16")
        if not os.path.exists(path):
            side = 8192
            print("land: writing a 128 MB height map (a few seconds)", flush=True)
            wave = [math.sin(i * 0.002) for i in range(side)]
            # (512 rows worked out, each written 16 times: steps a metre high, quick to write.)
            with open(path, "wb") as f:
                for band in range(512):
                    c = 30000 * math.cos(band * 16 * 0.0017)
                    f.write(struct.pack(f"<{side}H", *[int(32767 + c * w) for w in wave]) * 16)
        timed("F_import_8k_map", "import_height_map",
              {"file": os.path.basename(path), "from": [-half, -half], "to": [-half + 4096, -half + 4096], "low": -50, "high": 400}, hover=10)
        wait_built("F_import_built")
        timed("F_remove_all", "remove_terrain", {"all": True}, hover=30)
        timed("F_undo_remove_all", "undo", hover=30)
        wait_built("F_undo_remove_built")
        timed("F_remove_all_2", "remove_terrain", {"all": True}, hover=30)
        # Far away: 90,000 km out on x (float precision near the camera).
        far = 9.0e7
        timed("F_far_ground", "create_terrain", {"from": [far, far], "to": [far + 640, far + 640],
                                                  "hills": {"amplitude": 30, "size": 200}})
        wait_built("F_far_built", 120)
        cam([far + 300, ground(far + 320, far + 320) + 4, far + 260], [far + 340, ground(far + 340, far + 340), far + 340])
        shot("F_far_out_close", 90)
        timed("F_far_remove", "remove_terrain", {"all": True})
        for s in (8, 128):  # (128 samples: 1,024 tiles a command at most, 2 km)
            e = 2048 if s == 8 else 1024
            timed(f"F_samples_{s}", "create_terrain",
                  {"from": [-e, -e], "to": [e, e], "hills": HILLS, "samples": s}, hover=10)
            wait_built(f"F_samples_{s}_built")
            cam([0, ground(0, 0) + 3, 0], [60, ground(60, 0), 30])
            shot(f"F_samples_{s}_close")
            timed(f"F_samples_{s}_remove", "remove_terrain", {"all": True})

    def textured():
        # Images in the editor's folder (the probe's), written once.
        side = 512
        files = {}
        for k in range(8):
            rel = os.path.join(here, f"land_relief_{k}.png")
            col = os.path.join(here, f"land_color_{k}.png")
            nor = os.path.join(here, f"land_normal_{k}.png")
            rgh = os.path.join(here, f"land_rough_{k}.png")
            if not os.path.exists(rel):
                h = stones(side, k)
                write_png(rel, side, side, 1, lambda i, j: (h[j][i],))
                tint = [(120, 110, 90), (90, 120, 60), (130, 130, 130), (70, 60, 50),
                        (200, 190, 160), (110, 80, 60), (230, 230, 240), (40, 40, 40)][k]
                write_png(col, side, side, 3, lambda i, j: tuple(min(255, int(c * (0.6 + h[j][i] / 640))) for c in tint))
                def normal(i, j):
                    dx = h[j][(i + 1) % side] - h[j][i - 1]
                    dz = h[(j + 1) % side][i] - h[j - 1][i]
                    n = (-dx / 64.0, -dz / 64.0, 1.0)
                    m = math.sqrt(sum(c * c for c in n))
                    return tuple(int(127.5 + 127.5 * c / m) for c in n)
                write_png(nor, side, side, 3, normal)
                write_png(rgh, side, side, 3, lambda i, j: (255, 255 - h[j][i] // 2, 0))
            files[k] = (rel, col, nor, rgh)
        bands = [(0, 90, 0, 0), (0, 25, 0, 0), (30, 90, 0, 0), (0, 90, 80, 10000), (0, 40, -10000, 20),
                 (45, 90, 100, 10000), (0, 90, 140, 10000), (60, 90, -10000, 10000)]
        layers = []
        for k in range(8):
            lo, hi, hlo, hhi = bands[k]
            rel, col, nor, rgh = files[k]
            layer = {"base_color": [1, 1, 1], "tiling": 3.0 + k, "relief": 2.0, "relief_map": os.path.basename(rel),
                     "maps": {"base_color": os.path.basename(col), "normal": os.path.basename(nor),
                              "roughness_metal": os.path.basename(rgh)},
                     "min_slope": lo, "max_slope": hi, "slope_blend": 8}
            if hhi:
                layer.update({"min_height": hlo, "max_height": hhi, "height_blend": 15})
            layers.append(layer)
        # Real scans in place of the made-up images: LAND_FAB names a folder beside the probe
        # with one folder a surface (unpacked texture sets; local test files, never committed).
        # Maps are found by name: a packed ORM image, or the separate roughness and occlusion
        # images scans ship with.
        fab = os.environ.get("LAND_FAB", "")
        if fab:
            def find(folder, words):
                for root, _, names in os.walk(folder):
                    for name in sorted(names):
                        low = name.lower()
                        if low.endswith((".png", ".jpg", ".jpeg")) and any(w in low for w in words):
                            return os.path.relpath(os.path.join(root, name), here).replace("\\", "/")
                return ""
            base = os.path.join(here, fab)
            surfaces = sorted(d for d in os.listdir(base) if os.path.isdir(os.path.join(base, d)))
            used = []
            for k, name in enumerate(surfaces[:8]):
                folder = os.path.join(base, name)
                col = find(folder, ("basecolor", "albedo", "diffuse"))
                nor = find(folder, ("normal",))
                rel = find(folder, ("displacement", "height"))
                orm = find(folder, ("_orm", "_arm"))
                if not col:
                    continue
                maps = {"base_color": col}
                if nor:
                    maps["normal"] = nor
                    # LAND_FAB_GREEN_DOWN=1: the scans' normal maps are DirectX ones (green down).
                    if os.environ.get("LAND_FAB_GREEN_DOWN", "") == "1":
                        maps["normal_green_down"] = True
                rgh = find(folder, ("_roughness.",))  # (not a packed ...MetallicRoughness image)
                amb = find(folder, ("_ao", "occlusion"))
                if orm:
                    maps["roughness_metal"] = orm
                elif rgh:
                    maps["roughness"] = rgh
                if amb:
                    maps["occlusion"] = amb
                layers[k]["maps"] = maps
                layers[k]["tiling"] = 2.0  # (2 m scans)
                layers[k]["relief"] = 0.3  # (a scan's stones, not the made-up boulders)
                if rel:
                    layers[k]["relief_map"] = rel
                else:
                    layers[k].pop("relief_map", None)
                    layers[k]["relief"] = 0.0
                used.append({"layer": k, "surface": name, "relief": bool(rel), "normal": bool(nor), "orm": bool(orm),
                             "roughness": bool(rgh), "occlusion": bool(amb)})
            row("G_fab_surfaces", extra={"used": used})
        if terrain_state()["tiles"] == 0:  # (after F: 2 km is plenty here)
            timed("G_ground", "create_terrain", {"from": [-1024, -1024], "to": [1024, 1024], "hills": HILLS, "samples": 64})
            wait_built("G_ground_built")
        timed("G_layers_8_relief", "set_terrain_layers", {"layers": layers}, hover=60)
        for layer in range(1, 8):
            timed(f"G_paint_l{layer}", "paint_terrain",
                  {"layer": layer, "points": [[-40 + 12 * layer, -30], [40 - 12 * layer, 30]], "radius": 25, "strength": 0.6})

        def relief_state(step, limit_s=180, want_tiles=False):
            t0 = time.monotonic()
            frames_since()
            times = []
            while True:
                editor.hover(30)
                more, _ = frames_since()
                times += more
                r = tool("get_terrain").get("relief")
                if r is None:
                    failures.append(f"{step}: the ground has no relief here")
                    r = {}
                    break
                if time.monotonic() - t0 > limit_s:
                    break
                # (Held: the camera flew here fast, so nothing is built until its speed has fallen away.)
                if not r.get("building") and not r.get("held") and (r.get("tiles") or not want_tiles):
                    break
            row(step, None, times, False, {"relief": r, "wait_s": round(time.monotonic() - t0, 1)})
            return r

        def wait_textures(step, limit_s=240):
            # The layers' images are cooked in the background the first time (from the cache
            # after): pictures wait for them, and the row says how long that took.
            if not real:
                return
            t0 = time.monotonic()
            got = {}
            while time.monotonic() - t0 < limit_s:
                try:
                    got = tool("get_textures")
                except Exception:
                    return
                if not got.get("pending"):
                    break
                editor.hover(30)
            slow = sorted(((t.get("seconds") or 0, t.get("name") or t.get("path") or "?") for t in got.get("textures", [])),
                          reverse=True)[:4]
            row(step, None, None, False, {"wait_s": round(time.monotonic() - t0, 1), "pending": got.get("pending"),
                                          "slowest_cooks_s": [[round(sec, 2), name] for sec, name in slow]})

        gy = ground(0, 0)
        cam([0, gy + 1.7, -6], [0, gy, 4])
        wait_textures("G_textures_ready")
        if fab:
            # Each scan alone over the whole ground (the eight together are painted over one
            # another where the pictures are taken): what a scan looks like, close and grazing.
            timed("G_fab_relief_on", "set_terrain_relief", {"on": True, "detail": 6, "reach": 1}, hover=10)
            for u in used:
                one = dict(layers[u["layer"]])
                one.update({"min_slope": 0, "max_slope": 90})
                # (Snow and sand have wind ripples: a direction a quarter turn would break.)
                if any(word in u["surface"].lower() for word in ("snow", "sand")):
                    one["patches"] = False
                one.pop("min_height", None)
                one.pop("max_height", None)
                one.pop("height_blend", None)
                timed(f"G_fab_{u['surface']}", "set_terrain_layers", {"layers": [one]}, hover=30)
                relief_state(f"G_fab_{u['surface']}_built", 60, want_tiles=real)
                wait_textures(f"G_fab_{u['surface']}_textures")
                cam([0, gy + 1.7, -6], [0, gy, 4])
                shot(f"G_fab_close_{u['surface']}")
                cam([3, gy + 0.4, -2], [0, gy + 0.1, 3])
                shot(f"G_fab_grazing_{u['surface']}")
                # Far tiling: a hillside of the scan from above, its images at one size (1: off, the
                # grid of repeats shows) and going sizes up with distance (5, the default); the
                # terrain pass's GPU time for each.
                for far in (1, 5):
                    timed(f"G_fab_far{far}_{u['surface']}", "set_terrain_layers",
                          {"layers": [dict(one, far_tiling=far)]}, hover=30)
                    for view, pos, look in (("hill", [0, gy + 25, -60], [0, gy, 300]),
                                            ("low", [0, gy + 1.7, -6], [0, gy + 1.0, 200])):
                        cam(pos, look)
                        shot(f"G_fab_far{far}_{view}_{u['surface']}")
                        row(f"G_fab_far{far}_{view}_{u['surface']}_gpu", extra={"gpu": editor.gpu_passes(60)})
            timed("G_fab_layers_back", "set_terrain_layers", {"layers": layers}, hover=30)
            cam([0, gy + 1.7, -6], [0, gy, 4])
        for name, settings in [("default", {"on": True, "detail": 6, "reach": 1}),
                               ("most", {"on": True, "detail": 16, "reach": 2}),
                               ("weak", {"on": True, "detail": 4, "reach": 1})]:
            timed(f"G_relief_{name}", "set_terrain_relief", settings, hover=10)
            built = relief_state(f"G_relief_{name}_built", 60, want_tiles=real)
            if real and not built.get("triangles"):
                failures.append(f"G_relief_{name}: no relief was built by the camera")
            if built.get("failed_images"):
                failures.append(f"G_relief_{name}: {built['failed_images']} relief images failed to load")
            cam([0, gy + 1.7, -6], [0, gy, 4])
            shot(f"G_close_{name}")
            cam([3, gy + 0.4, -2], [0, gy + 0.1, 3])
            shot(f"G_grazing_{name}")
            for speed, step_m in (("walk", 0.05), ("run90", 1.5), ("fly300", 5.0)):
                path = []
                for k in range(min(600, int(1800 / step_m))):
                    x = -900 + step_m * k
                    path.append((x, None))
                hs = tool("get_terrain", {"points": [[p[0], 0.0] for p in path]})["heights"]
                hs = [0.0 if h is None else h for h in hs]
                legs = [([x, h + 2.0, 0.0], [x + 30, h, 0.0]) for (x, _), h in zip(path, hs)]
                fly(f"G_{name}_{speed}", legs)
                relief_state(f"G_{name}_{speed}_caught_up", 60)
        timed("G_relief_off", "set_terrain_relief", {"on": False}, hover=30)
        cam([0, gy + 1.7, -6], [0, gy, 4])
        shot("G_close_off")
        timed("G_relief_on_again", "set_terrain_relief", {"on": True, "detail": 6, "reach": 1}, hover=10)
        relief_state("G_relief_on_again_built")
        # Odd images: an 8192 x 8192 relief (cut to its 1024 level), a 3 x 5 one, the smallest tiling.
        big = os.path.join(here, "land_relief_8k.png")
        if not os.path.exists(big):
            row_bytes = bytes([0] + [((i * 37) ^ (i >> 3)) & 255 for i in range(8192)])
            with open(big, "wb") as f:
                def chunk(kind, data):
                    c = struct.pack(">I", len(data)) + kind + data
                    return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
                f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 8192, 8192, 8, 0, 0, 0, 0))
                        + chunk(b"IDAT", zlib.compress(row_bytes * 8192, 6)) + chunk(b"IEND", b""))
        tiny = os.path.join(here, "land_relief_tiny.png")
        write_png(tiny, 3, 5, 1, lambda i, j: (255 if (i + j) % 2 else 0,))
        odd = [dict(layers[0], relief_map=os.path.basename(big)),
               dict(layers[1], relief_map=os.path.basename(tiny), min_slope=0, max_slope=90, tiling=0.05)]
        timed("G_odd_images", "set_terrain_layers", {"layers": odd}, hover=10)
        relief_state("G_odd_built")
        cam([0, gy + 1.7, -6], [0, gy, 4])
        shot("G_odd_close")
        timed("G_missing_file_refused", "set_terrain_layers",
              {"layers": [dict(layers[0], relief_map="no_such_relief.png")]}, expect_fail=True)
        timed("G_layers_back", "set_terrain_layers", {"layers": layers}, hover=10)

    def round_two():
        """Stomps where more is going on: on relief ground, in dense scatter, across painted
        seams, on ground whose meshes still build, and one crater over hundreds of tiles."""
        need_ground()

        def relief_wait(step, limit_s=60):
            t0 = time.monotonic()
            frames_since()
            times, r = [], {}
            while time.monotonic() - t0 < limit_s:
                editor.hover(30)
                more, _ = frames_since()
                times += more
                r = tool("get_terrain").get("relief", {})
                if not r.get("building") and not r.get("held"):
                    break
            row(step, None, times, False, {"relief": r, "wait_s": round(time.monotonic() - t0, 1)})

        gy = ground(0, 0)
        cam([0, gy + 1.7, -6], [0, gy, 30])
        wait_built("H_view_settled")
        editor.hover(240)
        timed("H_relief_on", "set_terrain_relief", {"on": True, "detail": 6, "reach": 1}, hover=10)
        relief_wait("H_relief_built")
        timed("H_simulate_on", "simulate", {"on": True})
        try:
            # (1) Footprints and craters in the relief ring by the camera: its dense tiles rebuild.
            for k in range(20):
                timed(f"H_relief_step_{k}", "dent_ground",
                      {"point": [(-1) ** k * 3.0, 0, 6.0 + 2.5 * k], "radius": 2.5, "depth": 0.8, "stretch": 2.4, "yaw": 0}, hover=18)
            relief_wait("H_relief_after_steps")
            for k in range(5):
                timed(f"H_relief_crater_{k}", "dent_ground", {"point": [20.0 * k - 40, 0, 70], "radius": 30, "depth": 12, "rim": 1.0}, hover=30)
            relief_wait("H_relief_after_craters")
            shot("H_relief_stomped")
            # (2) Dense scatter round the camera, then the same.
            timed("H_scatter_dense", "add_scatter_layer",
                  {"name": "probe blades", "dense": True, "reach": 40, "spacing": 0.4, "density": 0.85, "jitter": 1.0, "seed": 3,
                   "items": [{"shape": "cube", "scale": [0.05, 0.4], "base_color": [0.16, 0.3, 0.07], "roughness": 0.8}]},
                  hover=240, may_fail=True)
            for k in range(20):
                timed(f"H_scatter_step_{k}", "dent_ground",
                      {"point": [(-1) ** k * 3.0 + 12, 0, 6.0 + 2.5 * k], "radius": 2.5, "depth": 0.8, "stretch": 2.4, "yaw": 0}, hover=18)
            timed("H_scatter_crater", "dent_ground", {"point": [30, 0, 25], "radius": 20, "depth": 8, "rim": 1.0}, hover=120)
            shot("H_scatter_stomped")
            # (3) Painted seams: three layers in stripes, stomps along the seam.
            colours = [[0.3, 0.3, 0.25], [0.2, 0.3, 0.1], [0.45, 0.4, 0.3], [0.5, 0.5, 0.5]]
            timed("H_layers", "set_terrain_layers", {"layers": [{"base_color": c, "tiling": 4.0} for c in colours]}, hover=30)
            for layer in range(1, 4):
                timed(f"H_paint_{layer}", "paint_terrain",
                      {"layer": layer, "points": [[-60 + 40 * layer, -20], [-60 + 40 * layer, 120]], "radius": 20, "strength": 1})
            for k in range(20):
                timed(f"H_seam_step_{k}", "dent_ground", {"point": [-40 + 4.0 * k, 0, 20 + 3.0 * k], "radius": 4, "depth": 1.5}, hover=18)
            shot("H_seams_stomped")
            # (4) Craters over hundreds of tiles (more than 256 crush tiles), with the scatter standing.
            # The biggest crater a command takes is 200 m, so nine of them side by side, one a frame or so.
            for k in range(9):
                timed(f"H_big_crater_{k}", "dent_ground",
                      {"point": [-350 + 350 * (k % 3), 0, 600 + 350 * (k // 3)], "radius": 200, "depth": 100, "rim": 1.0},
                      hover=2 if k < 8 else 240)
            wait_built("H_big_craters_rebuilt")
        finally:
            timed("H_simulate_off_restore", "simulate", {"on": False}, hover=120)
        wait_built("H_rebuilt_after_restore")
        timed("H_simulate_on_again", "simulate", {"on": True}, hover=60)
        timed("H_simulate_off_again", "simulate", {"on": False}, hover=60)
        # (5) Edits on ground whose meshes still build: sculpt, paint and dents straight after a create.
        timed("H_new_ground", "create_terrain", {"from": [6000, 6000], "to": [7023, 7023], "hills": HILLS, "samples": 64}, hover=2, may_fail=True)
        timed("H_sculpt_while_building", "sculpt_terrain", {"op": "raise", "points": [[6500, 6500]], "radius": 300, "strength": 40}, hover=2, may_fail=True)
        timed("H_paint_while_building", "paint_terrain", {"layer": 1, "points": [[6500, 6500]], "radius": 300, "strength": 1}, hover=2, may_fail=True)
        timed("H_undo_while_building", "undo", hover=2)
        timed("H_remove_while_building", "remove_terrain", {"from": [6000, 6000], "to": [7023, 7023]}, hover=60, may_fail=True)
        wait_built("H_after_edits_built")
        timed("H_scatter_removed", "undo", hover=30, may_fail=True)
        timed("H_relief_off", "set_terrain_relief", {"on": False}, hover=10)

    plan = [("A", biggest_ground), ("B", flights), ("C", stomps), ("D", sculpting), ("E", painting), ("F", extremes), ("G", textured),
            ("H", round_two)]
    for letter, fn in plan:
        if letter in sections:
            safe(letter, fn)
    row("failures", None, None, False, {"failures": failures})
    editor.close()
    print("land: done,", len(failures), "failures", flush=True)
    for f in failures:
        print("  ", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
