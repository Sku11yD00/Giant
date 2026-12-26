#!/usr/bin/env python3
"""Destruction and physics stress probe: tries to break the breakable buildings, the giant's blows,
tree felling, bullets, rubble, dust and kept damage, and to find where they stall a frame.
Sections (each can be run alone: python destruction_stress_probe.py exe A C):
  A  a city: GRID x GRID breakable towers of 48 pieces (3 storeys of wall panels, floors, a roof) on flat
     ground, placed in batches; then simulating on and every body made (flush), timed
  B  a giant's walk: 60 footsteps (12 m, a hard blow) down the city's middle a frame or two apart, each
     impact timed and the frames after it (bodies falling) with the step's cost
  C  the biggest blows: a 1 km blow over the whole city (every piece loose: the max_loose cap and rubble
     rays), then 20 blows on the same spot (rubble struck again), the frames after each
  D  bullets: 2,000 rifle shots resolved into the towers (wear, pieces shot out), then 200 fired with the
     steps in one frame
  E  a forest: 4 km2 of scatter trees with trunks, a 300 m blow fells them, a walk of 40 blows through it,
     the frames while thousands fall
  F  keeping and putting back: keep_damage of the wrecked world, save and load, clear_damage, stopping the
     simulation (every piece and tree put back), 10 on/off rounds with blows (memory each round)
  G  extremes: a blow 90,000 km out, the smallest and biggest radius, a blow at the ground's edge, a blow
     while every body is still waiting, 3,000 dynamic crates dropped into one pile (the step's cost)
One row a step to destruction_stress_out/steps.jsonl: the command's time (ms, on the main thread), the
frames after it (count, worst, p99, over 25 ms), the physics' state (bodies, loose, rubble, trees,
last step ms) and the editor's memory (RSS, where the platform tells it).

    python destruction_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import math
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

# Silent on a real machine: these probes play test tones at extreme loudness and rates, fell towers and
# walk crowds. The mixer still runs (SDL's dummy device pulls it); only the speakers are left out.
# PROBE_SOUND=1 lets it be heard.
if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

GRID = int(os.environ.get("DESTRUCT_GRID", "30"))  # towers a side (30: 900 towers, 43,200 pieces)
SPACING = 18.0
GROUND = 1024.0  # the flat ground's half side


def tower_pieces():
    """A three-storey tower, 8 x 8 m: each storey four walls of two panels, a floor slab; a roof."""
    pieces = []
    for s in range(3):
        y = s * 3.2
        pieces.append({"name": f"floor{s}", "shape": "cube", "position": [0, y + 0.1, 0], "scale": [8, 0.2, 8],
                       "base_color": [0.5, 0.5, 0.5]})
        for side, (dx, dz, sx, sz) in enumerate(((0, 3.9, 4, 0.2), (0, -3.9, 4, 0.2), (3.9, 0, 0.2, 4), (-3.9, 0, 0.2, 4))):
            for half in (-1, 1):
                ox = dx + (half * 2.0 if sx > 1 else 0)
                oz = dz + (half * 2.0 if sz > 1 else 0)
                for row in range(2):
                    pieces.append({"name": f"w{s}{side}{half}{row}", "shape": "cube",
                                   "position": [ox, y + 0.2 + 0.75 + row * 1.5, oz],
                                   "scale": [sx, 1.5, sz], "base_color": [0.75, 0.7, 0.6]})
    pieces.append({"name": "roof", "shape": "cube", "position": [0, 9.8, 0], "scale": [8.4, 0.4, 8.4],
                   "base_color": [0.5, 0.15, 0.1]})
    return pieces  # 3 * (1 + 16) + 1 = 52


def towers():
    half = (GRID - 1) * SPACING / 2
    return [[round(-half + i * SPACING, 2), round(-half + j * SPACING, 2)] for i in range(GRID) for j in range(GRID)]


def rss_mb(pid):
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return round(int(line.split()[1]) / 1024)
    except OSError:
        pass
    try:  # Windows: psutil if there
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
    sections = set("".join(letters).upper()) or set("ABCDEFG")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "destruction_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "destruction_stress_probe", timeout=7200, cwd=here)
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
        t = p.get("trees", {})
        return {"bodies": p["bodies"], "active": p["active"], "step_ms": round(p["last_step_ms"], 2),
                "dropped_steps": p["dropped_steps"], "waiting": p["waiting"], "broken": p["broken_kits"],
                "loose": p["loose_pieces"], "rubble": p["rubble"], "refused": p["refused"],
                "trunks": t.get("trunks"), "falling": t.get("falling"), "fallen": t.get("fallen"),
                "laid": t.get("laid"), "dust": p["dust"]["puffs"], "dust_dropped": p["dust"]["dropped"]}

    def row(step, cmd_ms=None, times=None, extra=None, physics=True):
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
        if physics:
            try:
                r.update(phys())
            except Exception:  # noqa: BLE001
                pass
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("destruct:", json.dumps(r), flush=True)
        return r

    def timed(step, name, arguments=None, expect_fail=False, frames=0, extra=None):
        frames_since()
        t0 = time.perf_counter()
        result, err = None, None
        try:
            result = tool(name, arguments)
        except Exception as e:  # noqa: BLE001
            err = str(e)
        ms = (time.perf_counter() - t0) * 1000
        if err and not expect_fail:
            failures.append(f"{step}: {err}")
        if not err and expect_fail:
            failures.append(f"{step}: not refused")
        editor.hover(frames)
        e = dict(extra or {})
        if err:
            e["error"] = err[:300]
        if result and isinstance(result, dict):
            for k in ("loosened", "felled"):
                if k in result:
                    e[k] = result[k]
        row(step, ms, frames_since(), e)
        return result

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("destruct: FAILED", label, e, flush=True)

    def sim(on):
        tool("simulate", {"on": on})

    built = {"city": False, "forest": False}

    def need_ground():
        if tool("get_terrain")["tiles"] > 0:
            return
        timed("ground", "create_terrain", {"from": [-GROUND, -GROUND], "to": [GROUND, GROUND], "samples": 64})

    def need_city():
        if built["city"]:
            return
        need_ground()
        kits = [k["name"] for k in tool("list_kits").get("kits", [])] if True else []
        if "tower" not in kits:
            timed("kit", "create_kit", {"name": "tower", "pieces": tower_pieces(), "breakable": True})
        spots = towers()
        for k in range(0, len(spots), 2000):
            batch = [{"kit": "tower", "position": [x, 0.0, z]} for x, z in spots[k:k + 2000]]
            timed(f"place_{k}", "create_entities", {"entities": batch})
        built["city"] = True

    tool("set_camera", {"position": [0, 60, -300], "look_at": [0, 0, 0]})
    info = tool("get_engine_info")
    print("destruct: backend", info["backend"], "gpu", info.get("adapter"), "towers", GRID * GRID, flush=True)

    if "A" in sections:
        def a():
            need_city()
            frames_since()
            t0 = time.perf_counter()
            sim(True)
            ms = (time.perf_counter() - t0) * 1000
            row("simulate_on", ms, frames_since())
            # The bodies follow the scene a share a frame: frames until none wait.
            frames_since()
            t0 = time.perf_counter()
            for _ in range(600):
                editor.hover(10)
                p = tool("get_physics")
                if p["waiting"] == 0 and p["ground_waiting"] == 0:
                    break
            row("bodies_made", (time.perf_counter() - t0) * 1000, frames_since())
            timed("step_1s_at_rest", "step_physics", {"seconds": 1.0}, frames=60)
        safe("A", a)

    half = (GRID - 1) * SPACING / 2

    if "B" in sections:
        def b():
            need_city()
            sim(True)
            tool("set_camera", {"position": [0, 40, -half - 60], "look_at": [0, 0, 0]})
            for k in range(60):
                z = -half + k * (2 * half / 59)
                x = (-1) ** k * 4.0
                timed(f"step_{k}", "impact", {"point": [x, 0.5, z], "radius": 12, "impulse": 2.0e5},
                      frames=2 if k % 10 else 120)
            timed("walk_settle_5s", "step_physics", {"seconds": 5.0}, frames=120)
            # One more step once the heaps have settled: its pieces fall as bodies (those at rest give
            # theirs up), not laid at once as rubble.
            before = tool("get_physics")
            hit = timed("step_after_rest", "impact", {"point": [-half + 18 * SPACING, 0.5, -half + 15 * SPACING], "radius": 12, "impulse": 2.0e5},
                        frames=2)
            after = tool("get_physics")
            row("after_rest_counts", None, None, {"loosened": hit.get("loosened") if hit else None,
                                                 "new_rubble": after["rubble"] - before["rubble"]})
        safe("B", b)

    if "C" in sections:
        def c():
            need_city()
            sim(True)
            tool("set_camera", {"position": [0, 200, -half - 200], "look_at": [0, 0, 0]})
            timed("blow_1km", "impact", {"point": [0, 0, 0], "radius": 1000, "impulse": 1.0e9}, frames=240)
            timed("blow_1km_settle", "step_physics", {"seconds": 5.0}, frames=60)
            for k in range(20):
                timed(f"same_spot_{k}", "impact", {"point": [0, 1, 0], "radius": 60, "impulse": 5.0e6}, frames=30)
        safe("C", c)

    if "D" in sections:
        def d():
            need_city()
            sim(False)
            sim(True)
            rng = random.Random(3)
            t0 = time.perf_counter()
            frames_since()
            worst = 0.0
            for k in range(2000):
                tx, tz = rng.uniform(-half, half), rng.uniform(-half, half)
                o = [tx + rng.uniform(-30, 30), 1.7, tz - 40]
                t1 = time.perf_counter()
                tool("fire", {"origin": o, "direction": [tx - o[0], rng.uniform(0, 8) - 1.7, tz - o[2]],
                              "resolve": True})
                worst = max(worst, (time.perf_counter() - t1) * 1000)
                if k % 50 == 49:
                    editor.hover(2)
            row("shots_2000_resolved", (time.perf_counter() - t0) * 1000, frames_since(), {"worst_shot_ms": round(worst, 2)})
            t0 = time.perf_counter()
            for k in range(200):
                tx, tz = rng.uniform(-half, half), rng.uniform(-half, half)
                tool("fire", {"origin": [tx, 1.7, tz - 40], "direction": [0, 0.05, 1], "speed": 900})
            row("shots_200_queued", (time.perf_counter() - t0) * 1000, None)
            editor.hover(240)
            row("shots_200_flown", None, frames_since())
        safe("D", d)

    if "E" in sections:
        def e():
            need_ground()
            sim(False)
            if not built["forest"]:
                timed("forest_layer", "add_scatter_layer", {
                    "name": "stress_forest", "spacing": 6, "density": 0.9, "seed": 11,
                    "area": {"from": [-1000, 200], "to": [1000, 1000]},
                    "items": [{"shape": "cube", "scale": [0.8, 1.3], "base_color": [0.3, 0.22, 0.12],
                               "tree": {"trunk_radius": 0.3, "height": 14}}]})
                built["forest"] = True
            tool("set_camera", {"position": [0, 30, 150], "look_at": [0, 0, 600]})
            frames_since()
            t0 = time.perf_counter()
            for _ in range(300):
                editor.hover(10)
                s = tool("get_scatter")
                if not s.get("building") and s.get("instances", 0) > 0:
                    break
            row("forest_scattered", (time.perf_counter() - t0) * 1000, frames_since(), physics=False)
            sim(True)
            editor.hover(120)
            row("forest_trunks", None, frames_since())
            timed("fell_300m", "impact", {"point": [0, 0, 600], "radius": 300, "impulse": 1.0e8}, frames=240)
            for k in range(40):
                timed(f"forest_step_{k}", "impact", {"point": [-800 + k * 40, 0, 400 + (k % 2) * 30], "radius": 14,
                                                     "impulse": 5.0e5}, frames=3 if k % 10 else 90)
            timed("forest_settle_10s", "step_physics", {"seconds": 10.0}, frames=60)
        safe("E", e)

    if "F" in sections:
        def f():
            need_city()
            sim(True)
            tool("impact", {"point": [0, 0, 0], "radius": 120, "impulse": 5.0e6})
            tool("step_physics", {"seconds": 2.0})
            timed("keep_damage", "keep_damage", {}, frames=30)
            path = os.path.join(out, "wrecked.giantscene")
            timed("save_scene", "save_scene", {"path": path})
            timed("sim_off_kept", "simulate", {"on": False}, frames=30)
            timed("load_scene", "load_scene", {"path": path}, frames=60)
            built["city"] = True
            timed("sim_on_kept", "simulate", {"on": True}, frames=120)
            timed("clear_damage", "clear_damage", {}, frames=60)
            for k in range(10):
                timed(f"round_{k}_blow", "impact", {"point": [0, 0, 0], "radius": 200, "impulse": 5.0e6}, frames=30)
                timed(f"round_{k}_off", "simulate", {"on": False}, frames=10)
                timed(f"round_{k}_on", "simulate", {"on": True}, frames=60)
        safe("F", f)

    if "G" in sections:
        def g():
            need_city()
            sim(True)
            timed("far_out", "impact", {"point": [9.0e7, 0, 9.0e7], "radius": 50, "impulse": 1e6})
            timed("tiny_radius", "impact", {"point": [0, 1, 0], "radius": 1e-6, "impulse": 1e9})
            timed("edge_of_ground", "impact", {"point": [GROUND, 0, GROUND], "radius": 1000, "impulse": 1e9}, frames=60)
            sim(False)
            # A blow straight after simulating starts (every body waiting).
            sim(True)
            timed("blow_while_waiting", "impact", {"point": [0, 0, 0], "radius": 100, "impulse": 1e6}, frames=60)
            sim(False)
            crates = [{"name": f"crate{i}", "shape": "cube", "body": "dynamic", "scale": [1, 1, 1],
                       "position": [half + 60 + (i % 15) * 1.1, 20 + (i // 225) * 1.1, ((i // 15) % 15) * 1.1]}
                      for i in range(3000)]
            timed("crates", "create_entities", {"entities": crates})
            sim(True)
            frames_since()
            for _ in range(60):
                editor.hover(10)
                if tool("get_physics")["waiting"] == 0:
                    break
            row("crates_made", None, frames_since())
            for k in range(6):
                editor.hover(60)
                row(f"crates_falling_{k}", None, frames_since())
        safe("G", g)

    try:
        tool("simulate", {"on": False})
    except Exception:  # noqa: BLE001
        pass
    editor.close()
    print("destruct: failures", len(failures), flush=True)
    for f in failures:
        print("  -", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
