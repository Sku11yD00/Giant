#!/usr/bin/env python3
"""Crowds and pathfinding stress probe: tries to break the people (many at once, many sent at once,
noise floods) and the walkable ground's paths (long, impossible, through a wrecked town), and to find
where they stall a frame. Sections (each can be run alone: python crowd_stress_probe.py exe A C):
  A  PEOPLE (default 30,000) spread over 2 km x 2 km of hills, made 4,096 a call, simulating; then more
     than a scene keeps (refused), frames timed with the people's phases
  B  5,000 of them sent at once to points 300-1,500 m away (no roads): frames until every trip has its
     way or failed; then all 5,000 sent again at once while still on their way
  C  find_path: across 2 km of hills (up to 1,024 tiles), to a point walled in (no way), into a lake
     ring, from and to the same point, 90,000 km out; each timed (the command builds tiles now)
  D  a town of 400 breakable houses: a path across it, the houses knocked down, the same path again
     (does the way change, and how long until the tiles catch up)
  E  noise: 500 loud noises in one frame beside the crowd, 50 frames of a noise each
  F  saving the world with the crowd and opening it again
One row a step to crowd_stress_out/steps.jsonl: the command's time (ms, on the main thread), the frames
after it (count, worst, p99, over 25 ms, the slowest frame's phases) and the people's state.

    python crowd_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import math
import os
import random
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

# Silent on a real machine: these probes play test tones at extreme loudness and rates, fell towers and
# walk crowds. The mixer still runs (SDL's dummy device pulls it); only the speakers are left out.
# PROBE_SOUND=1 lets it be heard.
if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

PEOPLE = int(os.environ.get("CROWD_PEOPLE", "30000"))
HALF = 1024.0
HILLS = {"base": 0, "amplitude": 25, "size": 400, "octaves": 4, "seed": 5}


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
    sections = set("".join(letters).upper()) or set("ABCDEF")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "crowd_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "crowd_stress_probe", timeout=7200, cwd=here)
    tool = editor.tool
    pid = editor.process.pid
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    failures = []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}
    rng = random.Random(9)

    def frames_since():
        ft = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": 20.0})["frame_times"]
        new = ft["recorded"] - state["recorded"]
        for frame in (ft.get("phases") or {}).get("slow", []):
            if state.get("slow") is None or frame["ms"] > state["slow"]["ms"]:
                state["slow"] = frame
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

    def row(step, cmd_ms=None, times=None, extra=None):
        r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
        if times:
            s = sorted(times)
            r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                      "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                      "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
        slow, state["slow"] = state.get("slow"), None
        if slow and times:
            top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:7]
            r["slowest"] = {"ms": round(slow["ms"], 1), "phases": {k: round(v, 1) for k, v in top if v >= 0.3}}
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("crowd:", json.dumps(r), flush=True)
        return r

    def timed(step, name, arguments=None, expect_fail=False, frames=0, keep=()):
        frames_since()
        t0 = time.perf_counter()
        result, err = None, None
        try:
            result = tool(name, arguments)
        except Exception as e:  # noqa: BLE001
            err = str(e)
        ms = (time.perf_counter() - t0) * 1000
        if err and not expect_fail:
            failures.append(f"{step}: {err[:300]}")
        if not err and expect_fail:
            failures.append(f"{step}: not refused")
        editor.hover(frames)
        e = {}
        if err:
            e["error"] = err[:300]
        if isinstance(result, dict):
            for k in keep:
                if k in result:
                    e[k] = result[k]
        row(step, ms, frames_since(), e)
        return result

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("crowd: FAILED", label, e, flush=True)

    info = tool("get_engine_info")
    print("crowd: backend", info["backend"], "people", PEOPLE, flush=True)
    timed("ground", "create_terrain", {"from": [-HALF, -HALF], "to": [HALF, HALF], "hills": HILLS, "samples": 64})
    tool("set_camera", {"position": [0, 60, -200], "look_at": [0, 0, 0]})
    mesh = os.path.join(tempfile.mkdtemp(prefix="crowd_stress_"), "person.glb")
    write_person(mesh)
    pid_ = tool("create_entity", {"name": "walker", "shape": "mesh", "mesh": mesh, "body": "none",
                                  "position": [0, 0, 0], "base_color": [0.6, 0.4, 0.3]})["id"]
    tool("set_animation", {"id": pid_, "clip": "idle", "matched": ["*"]})
    tool("set_person_look", {"name": "walker", "entity": pid_})
    tool("delete_entities", {"ids": [pid_]})
    ids = []
    spots = [(rng.uniform(-HALF + 20, HALF - 20), rng.uniform(-HALF + 20, HALF - 20)) for _ in range(PEOPLE)]
    heights = []
    for i in range(0, len(spots), 4096):
        heights += tool("get_terrain", {"points": [[x, z] for x, z in spots[i:i + 4096]]})["heights"]

    if True:  # (every section needs the crowd)
        frames_since()
        t0 = time.perf_counter()
        worst = 0.0
        for i in range(0, PEOPLE, 4096):
            t1 = time.perf_counter()
            ids += tool("create_people", {"people": [{"look": "walker", "position": [x, h, z]}
                                                     for (x, z), h in zip(spots[i:i + 4096], heights[i:i + 4096])]})["ids"]
            worst = max(worst, (time.perf_counter() - t1) * 1000)
        row("people_made", (time.perf_counter() - t0) * 1000, frames_since(), {"people": len(ids), "worst_call_ms": round(worst, 1)})
        timed("simulate_on", "simulate", {"on": True}, frames=240)
        editor.hover(240)
        row("crowd_idle", None, frames_since())

    if "A" in sections:
        def a():
            # Up to the most a scene keeps (65,536), then one more: refused.
            made = len(ids)
            while made < 65536:
                n = min(4096, 65536 - made)
                tool("create_people", {"people": [{"look": "walker", "position": [x, h, z]}
                                                  for (x, z), h in zip(spots[:n], heights[:n])]})
                made += n
            editor.hover(60)
            row("people_most", None, frames_since(), {"people": made})
            timed("over_the_most", "create_people", {"people": [{"look": "walker", "position": [0, heights[0], 0]}]},
                  expect_fail=True)
            for spot in ([0, 2, 0], [900, 2, 900], [0, 400, 0]):
                tool("set_camera", {"position": spot, "look_at": [spot[0] + 10, 0, spot[2] + 50]})
                editor.hover(120)
                row(f"view_{spot[0]}_{spot[1]}", None, frames_since())
        safe("A", a)

    if "B" in sections:
        def b():
            tool("set_camera", {"position": [0, 60, -200], "look_at": [0, 0, 0]})
            sent = ids[:5000]
            frames_since()
            t0 = time.perf_counter()
            for k, i in enumerate(sent):
                x, z = spots[k]
                d, a_ = rng.uniform(300, 1500), rng.uniform(0, 2 * math.pi)
                tx = max(-HALF + 5, min(HALF - 5, x + d * math.cos(a_)))
                tz = max(-HALF + 5, min(HALF - 5, z + d * math.sin(a_)))
                tool("send_person", {"id": i, "to": [tx, 0, tz], "within": 4096})
            row("sent_5000", (time.perf_counter() - t0) * 1000, frames_since())
            t0 = time.perf_counter()
            for rounds in range(400):
                editor.hover(30)
                phases = {}
                for i in sent[::50]:
                    ph = (tool("get_travel", {"id": i}).get("trip") or {}).get("phase", "none")
                    phases[ph] = phases.get(ph, 0) + 1
                if tool("get_travel").get("searching", 0) == 0:
                    break
            row("sent_5000_ways", (time.perf_counter() - t0) * 1000, frames_since(), {"sample_phases": phases})
            t0 = time.perf_counter()
            for k, i in enumerate(sent):
                tool("send_person", {"id": i, "to": [rng.uniform(-HALF, HALF), 0, rng.uniform(-HALF, HALF)],
                                     "within": 4096})
            row("resent_5000", (time.perf_counter() - t0) * 1000, frames_since())
            editor.hover(600)
            row("resent_5000_frames", None, frames_since())
        safe("B", b)

    if "C" in sections:
        def c():
            keep = ("state", "length", "nodes", "tiles_built", "reason", "stale")
            timed("path_2km", "find_path", {"from": [-HALF + 10, 0, -HALF + 10], "to": [HALF - 10, 0, HALF - 10],
                                             "max_tiles": 512}, keep=keep)
            timed("path_2km_again", "find_path", {"from": [-HALF + 10, 0, -HALF + 10], "to": [HALF - 10, 0, HALF - 10],
                                                   "max_tiles": 512}, keep=keep)
            # A pen of walls 3 m high round (400, 400): no way in.
            walls = []
            pen_h = tool("get_terrain", {"points": [[400, 400]]})["heights"][0]
            for k in range(4):
                ang = k * math.pi / 2
                walls.append({"name": f"pen{k}", "shape": "cube", "body": "fixed",
                              "position": [400 + 6 * math.cos(ang), pen_h + 1.5, 400 + 6 * math.sin(ang)],
                              "rotation": {"yaw": math.degrees(ang)}, "scale": [0.5, 3, 13]})  # 3 m high
            tool("create_entities", {"entities": walls})
            timed("path_into_pen", "find_path", {"from": [-HALF + 10, 0, -HALF + 10], "to": [400, 0, 400],
                                                  "max_tiles": 512}, keep=keep)
            timed("path_same_point", "find_path", {"from": [5, 0, 5], "to": [5, 0, 5]}, keep=keep)
            timed("path_far_out", "find_path", {"from": [9e7, 0, 9e7], "to": [9e7 + 30, 0, 9e7]}, keep=keep)
            timed("path_off_ground", "find_path", {"from": [0, 0, 0], "to": [5000, 0, 0], "max_tiles": 512}, keep=keep)
            frames_since()
            editor.hover(120)
            row("after_paths", None, frames_since())
        safe("C", c)

    if "D" in sections:
        def d():
            tool("create_kit", {"name": "hut", "breakable": True, "pieces": [
                {"name": "n", "shape": "cube", "position": [0, 1.5, -2], "scale": [4, 3, 0.2]},
                {"name": "s", "shape": "cube", "position": [0, 1.5, 2], "scale": [4, 3, 0.2]},
                {"name": "w", "shape": "cube", "position": [-2, 1.5, 0], "scale": [0.2, 3, 4]},
                {"name": "e", "shape": "cube", "position": [2, 1.5, 0], "scale": [0.2, 3, 4]},
                {"name": "r", "shape": "cube", "position": [0, 3.1, 0], "scale": [4.4, 0.2, 4.4]}]})
            town = []
            for i in range(20):
                for j in range(20):
                    x, z = -300 + i * 6.0, -300 + j * 6.0  # 2 m lanes between 4 m huts
                    h = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
                    town.append({"kit": "hut", "position": [x, h, z]})
            tool("create_entities", {"entities": town})
            keep = ("state", "length", "nodes", "tiles_built", "reason", "stale")
            ends = {"from": [-320, 0, -320], "to": [-300 + 19 * 6 + 20, 0, -300 + 19 * 6 + 20], "max_tiles": 64}
            before = timed("town_path", "find_path", ends, keep=keep) or {}
            tool("set_camera", {"position": [-250, 40, -360], "look_at": [-250, 0, -250]})
            timed("town_flattened", "impact", {"point": [-243, 0, -243], "radius": 120, "impulse": 1e7}, frames=60)
            timed("town_path_after", "find_path", ends, keep=keep)
            frames_since()
            t0 = time.perf_counter()
            for k in range(30):
                editor.hover(30)
            row("town_after_900_frames", (time.perf_counter() - t0) * 1000, frames_since())
            later = timed("town_path_later", "find_path", ends, keep=keep) or {}
            timed("town_stop_sim", "simulate", {"on": False}, frames=60)
            mended = timed("town_path_mended", "find_path", ends, keep=keep) or {}
            # Through the flattened town: shorter; whole again: as long as before.
            if not later.get("length", 1e9) < before.get("length", 0) - 10:
                failures.append(f"the path did not go through the flattened town ({later.get('length')} m, "
                                f"{before.get('length')} m before)")
            if abs(mended.get("length", 0) - before.get("length", 0)) > 1.0:
                failures.append(f"the path round the town mended is {mended.get('length')} m, not {before.get('length')} m")
            tool("simulate", {"on": True})
        safe("D", d)

    if "E" in sections:
        def e():
            tool("set_camera", {"position": [0, 60, -200], "look_at": [0, 0, 0]})
            frames_since()
            t0 = time.perf_counter()
            refused = 0
            for k in range(500):
                try:
                    tool("make_noise", {"at": [rng.uniform(-200, 200), 1, rng.uniform(-200, 200)], "loudness": 140,
                                        "kind": "blast"})
                except RuntimeError:
                    refused += 1  # (as many spreading as are kept: refused, as it says)
            row("noises_500", (time.perf_counter() - t0) * 1000, frames_since(), {"refused": refused})
            editor.hover(240)
            row("noises_500_after", None, frames_since())
        safe("E", e)

    if "F" in sections:
        def f():
            path = os.path.join(out, "crowd_world")
            timed("save_world", "save_world", {"folder": path}, frames=10)
            timed("open_world", "open_world", {"folder": path}, frames=120)
            editor.hover(240)
            row("opened_frames", None, frames_since())
        safe("F", f)

    try:
        tool("simulate", {"on": False})
    except Exception:  # noqa: BLE001
        pass
    editor.close()
    print("crowd: failures", len(failures), flush=True)
    for f in failures:
        print("  -", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
