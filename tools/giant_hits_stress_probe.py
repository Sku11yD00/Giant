#!/usr/bin/env python3
"""Giant hits stress probe: tries to break what a giant's body does to buildings, by her limbs (kicks,
a shin or a shoulder walked into a wall) rather than her footfalls, and to find where it stalls a frame.
Sections (each can be run alone: python giant_hits_stress_probe.py exe A C):
  A  a city block: GRID x GRID breakable three-storey towers (walls of panels, every fourth panel a glass
     window), simulating on and every body made; a giant 20 times a person's size walks straight through
     it (her limbs strike what she meets), then back; the frames, pieces loose, limb blows
  B  smaller: one 4 times a person (7 m) walks into a tower and leans on it (walk_to past it): does she
     wear through it, and only by her limbs; then one 2 times (no limb bodies: nothing should break)
  C  many: 8 giants of 15 walking across the city at once (hundreds of limb bodies striking: the
     k_most_strikes cap a step), the frames
  D  extremes: one 300 times (her limbs as big as the block: thousands of parts overlapped a step), one
     grown inside a tower while it stands, simulation off and on while walking through, a giant moved
     a kilometre in a frame (no sweep through what lies between), 0 limbs (set_limbs most 0)
  E  glass: a tower all of glass; a giant of 3 brushes past it at a walk (panes give, walls of the next
     tower do not)
One row a step to giant_hits_stress_out/steps.jsonl: the command's time (ms), the frames after it (count,
worst, p99, over 25 ms), the physics' state (bodies, strikers, limb and footfall blows, loose, rubble,
last step ms) and the editor's memory (RSS, where the platform tells it).

    python giant_hits_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import math
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

# Silent on a real machine (towers falling, footfalls): the mixer still runs on SDL's dummy device.
if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GRID = int(os.environ.get("GIANT_HITS_GRID", "8"))  # towers a side
SPACING = 14.0


def tower_pieces(all_glass=False):
    """A three-storey tower, 8 x 8 m: each storey a floor and four walls of two by two panels (every
    fourth a glass window); a roof. 3 * (1 + 16) + 1 = 52 pieces."""
    pieces = []
    n = 0
    for s in range(3):
        y = s * 3.2
        pieces.append({"name": f"floor{s}", "shape": "cube", "position": [0, y + 0.1, 0], "scale": [8, 0.2, 8],
                       "base_color": [0.5, 0.5, 0.5], "surface": "concrete"})
        for side, (dx, dz, sx, sz) in enumerate(((0, 3.9, 4, 0.2), (0, -3.9, 4, 0.2), (3.9, 0, 0.2, 4), (-3.9, 0, 0.2, 4))):
            for half in (-1, 1):
                ox = dx + (half * 2.0 if sx > 1 else 0)
                oz = dz + (half * 2.0 if sz > 1 else 0)
                for row in range(2):
                    p = {"name": f"w{s}{side}{half}{row}", "shape": "cube",
                         "position": [ox, y + 0.2 + 0.75 + row * 1.5, oz], "scale": [sx, 1.5, sz],
                         "base_color": [0.75, 0.7, 0.6], "surface": "concrete"}
                    if all_glass or n % 4 == 3:
                        p.update({"glass": True, "base_color": [0.9, 0.95, 1.0], "roughness": 0.05, "surface": "glass"})
                    pieces.append(p)
                    n += 1
    pieces.append({"name": "roof", "shape": "cube", "position": [0, 9.8, 0], "scale": [8.4, 0.4, 8.4],
                   "base_color": [0.5, 0.15, 0.1], "surface": "concrete"})
    return pieces


def rss_mb(pid):
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return round(int(line.split()[1]) / 1024)
    except OSError:
        pass
    try:
        import psutil  # type: ignore
        return round(psutil.Process(pid).memory_info().rss / 2**20)
    except Exception:  # noqa: BLE001
        return None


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
    sections = set("".join(letters).upper()) or set("ABCDE")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "giant_hits_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "giant_hits_stress_probe", timeout=7200, cwd=here)
    tool = editor.tool
    pid = editor.process.pid
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    failures = []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}

    def frames_since():
        ft = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": 20.0})["frame_times"]
        new = ft["recorded"] - state["recorded"]
        for frame in (ft.get("phases") or {}).get("slow", []):
            if state.get("slow") is None or frame["ms"] > state["slow"]["ms"]:
                state["slow"] = frame
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

    def phys():
        p = tool("get_physics")
        blows = p.get("blows", {})
        return {"bodies": p["bodies"], "step_ms": round(p["last_step_ms"], 2), "dropped_steps": p["dropped_steps"],
                "waiting": p["waiting"], "broken": p["broken_kits"], "loose": p["loose_pieces"], "rubble": p["rubble"],
                "strikers": p.get("strikers"), "limb_blows": blows.get("limb"), "footfalls": blows.get("footfall")}

    def row(step, cmd_ms=None, times=None, extra=None):
        r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
        if times:
            s = sorted(times)
            r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                      "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                      "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
        slow, state["slow"] = state.get("slow"), None
        if slow and times:
            top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:6]
            r["slowest"] = {"ms": round(slow["ms"], 1), "phases": {k: round(v, 1) for k, v in top if v >= 0.5}}
        try:
            r.update(phys())
        except Exception:  # noqa: BLE001
            pass
        try:
            lm = tool("get_limbs")
            r["limb_bodies"] = lm.get("bodies")
            r["limbs_left_out"] = lm.get("left_out")
        except Exception:  # noqa: BLE001
            pass
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("hits:", json.dumps(r), flush=True)
        return r

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("hits: FAILED", label, e, flush=True)

    def check(cond, what):
        if not cond:
            failures.append(what)
            print("hits: CHECK FAILED", what, flush=True)

    def sim(on):
        tool("simulate", {"on": on})

    def settle():
        for _ in range(600):
            editor.hover(10)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return

    mesh = os.path.join(tempfile.mkdtemp(prefix="giant_hits_"), "person.glb")
    write_person(mesh, detail=0.3)
    tool("create_terrain", {"from": [-1024, -1024], "to": [1024, 1024], "samples": 64})
    tool("create_kit", {"name": "tower", "pieces": tower_pieces(), "breakable": True})
    tool("create_kit", {"name": "glass_tower", "pieces": tower_pieces(all_glass=True), "breakable": True})
    half = (GRID - 1) * SPACING / 2
    spots = [[round(-half + i * SPACING, 2), round(-half + j * SPACING, 2)] for i in range(GRID) for j in range(GRID)]
    tool("create_entities", {"entities": [{"kit": "tower", "position": [x, 0.0, z]} for x, z in spots]})
    # A footfall's blow is not what is measured here: off, so what breaks is her limbs' doing.
    tool("set_footfalls", {"on": False})
    info = tool("get_engine_info")
    print("hits: backend", info["backend"], "towers", GRID * GRID, flush=True)

    def giant(name, at, size):
        e = tool("create_entity", {"name": name, "shape": "mesh", "mesh": mesh, "position": at, "body": "none"})
        id_ = e["id"]
        tool("grow", {"id": id_, "size": size, "seconds": 0})
        return id_

    def walk(id_, to, speed, frames, label):
        frames_since()
        t0 = time.perf_counter()
        tool("walk_to", {"id": id_, "to": to, "speed": speed})
        editor.hover(frames)
        return row(label, (time.perf_counter() - t0) * 1000, frames_since(), {"walker": tool("get_walker", {"id": id_}).get("walker", {}).get("phase")})

    sim(True)
    settle()
    row("city_made", None, frames_since())

    if "A" in sections:
        def a():
            tool("set_camera", {"position": [0, 80, -half - 120], "look_at": [0, 0, 0]})
            g = giant("big", [3.0, 0.0, -half - 40], 20.0)
            editor.hover(120)
            before = phys()
            r = walk(g, [3.0, 0.0, half + 40], 1.4, 900, "A_walk_through")
            check(r["limb_blows"] > before["limb_blows"], "A: her limbs struck nothing walking through the city")
            check(r["broken"] > before["broken"], "A: nothing broke as a 36 m giant walked through")
            walk(g, [3.0, 0.0, -half - 40], 1.4, 900, "A_walk_back")
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
        safe("A", a)

    if "B" in sections:
        def b():
            x, z = spots[0]
            tool("set_camera", {"position": [x - 30, 15, z - 30], "look_at": [x, 4, z]})
            g = giant("mid", [x, 0.0, z - 20], 4.0)
            editor.hover(120)
            before = phys()
            r = walk(g, [x, 0.0, z + 20], 1.4, 1200, "B_size4_into_tower")
            row("B_size4_after", None, frames_since(), {"broken_by_her": r["broken"] - before["broken"],
                                                       "blows": r["limb_blows"] - before["limb_blows"]})
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
            g = giant("small", [x, 0.0, z - 10], 2.0)
            editor.hover(60)
            before = phys()
            r = walk(g, [x, 0.0, z + 10], 1.4, 600, "B_size2_into_tower")
            check(r["broken"] == before["broken"], "B: a giant of 2 (no limb bodies) broke a wall")
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
        safe("B", b)

    if "C" in sections:
        def c():
            tool("set_camera", {"position": [0, 120, -half - 160], "look_at": [0, 0, 0]})
            tool("set_limbs", {"most": 1024, "within": 1000})
            ids = [giant(f"g{k}", [-half + k * (2 * half / 7), 0.0, -half - 40], 15.0) for k in range(8)]
            editor.hover(120)
            frames_since()
            t0 = time.perf_counter()
            for k, id_ in enumerate(ids):
                tool("walk_to", {"id": id_, "to": [half - k * (2 * half / 7), 0.0, half + 40], "speed": 1.4})
            editor.hover(900)
            row("C_eight_giants", (time.perf_counter() - t0) * 1000, frames_since())
            tool("delete_entities", {"ids": ids})
            tool("set_limbs", {"most": 512, "within": 150})
            sim(False)
            sim(True)
            settle()
        safe("C", c)

    if "D" in sections:
        def d():
            tool("set_camera", {"position": [0, 600, -half - 900], "look_at": [0, 0, 0]})
            g = giant("huge", [0.0, 0.0, -half - 300], 300.0)
            editor.hover(240)
            walk(g, [0.0, 0.0, half + 300], 1.4, 600, "D_size300")
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
            # Grown inside a standing tower.
            x, z = spots[len(spots) // 2]
            tool("set_camera", {"position": [x - 40, 30, z - 40], "look_at": [x, 4, z]})
            g = giant("inside", [x, 0.0, z], 1.0)
            frames_since()
            t0 = time.perf_counter()
            tool("grow", {"id": g, "size": 12.0, "seconds": 2})
            editor.hover(240)
            row("D_grown_inside", (time.perf_counter() - t0) * 1000, frames_since())
            # Moved a kilometre in a frame: put there, nothing swept through on the way.
            before = phys()
            tool("set_entity", {"id": g, "position": [x + 900, 0.0, z]})
            editor.hover(30)
            r = row("D_moved_far", None, frames_since())
            check(r["broken"] - before["broken"] <= 2, "D: moved a kilometre, she broke what lay between")
            # Off and on while she walks through.
            tool("set_entity", {"id": g, "position": [x, 0.0, z - 30]})
            tool("walk_to", {"id": g, "to": [x, 0.0, z + 30]})
            for k in range(6):
                editor.hover(40)
                sim(False)
                sim(True)
            row("D_off_on_walking", None, frames_since())
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
            # No limb bodies at all: nothing strikes.
            tool("set_limbs", {"most": 0})
            g = giant("nolimbs", [3.0, 0.0, -half - 40], 20.0)
            editor.hover(60)
            before = phys()
            r = walk(g, [3.0, 0.0, half + 40], 1.4, 400, "D_no_limbs")
            check(r["limb_blows"] == before["limb_blows"], "D: limbs off, yet limb blows")
            tool("set_limbs", {"most": 512})
            tool("delete_entities", {"ids": [g]})
            sim(False)
            sim(True)
            settle()
        safe("D", d)

    if "E" in sections:
        def e():
            gx, gz = half + 60, 0.0
            glass = tool("create_entity", {"kit": "glass_tower", "position": [gx, 0.0, gz]})["id"]
            settle()
            tool("set_camera", {"position": [gx - 30, 10, gz - 30], "look_at": [gx, 4, gz]})
            g = giant("brush", [gx - 5.5, 0.0, gz - 30], 3.0)
            editor.hover(60)
            before = phys()
            r = walk(g, [gx - 5.5, 0.0, gz + 30], 1.4, 900, "E_brush_glass")
            row("E_after", None, frames_since(), {"glass_tower": glass, "loose_new": r["loose"] - before["loose"]})
            tool("delete_entities", {"ids": [g, glass]})
        safe("E", e)

    editor.close()
    print("hits: failures", json.dumps(failures), flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
