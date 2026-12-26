#!/usr/bin/env python3
"""Characters stress probe: tries to break animated characters, walkers, ragdolls, hair, cloth and
growth, and to find where they stall a frame. Sections (each can be run alone):
  A  MANY (default 600) animated characters (the gates' person, ~44k triangles) motion matched in a
     30 m square near the camera, 200 of them with strand hair; frames timed
  B  walkers: 300 sent at once to points 50-400 m away, 30 of them to a point walled in (no way), the
     frames while they search and walk; how many failed, how many reached
  C  ragdolls: 300 made ragdolls in one frame, a blast among them, all told to get up at once, then
     stopped; frames timed (ragdolls waiting, made, risen)
  D  growth: one character grown from 1x to 1000x in 5 s, ragdolled at 1000x, walked at 100x, shrunk
     back to 0.01x in 1 s; frames timed
  E  cloth and swings: 400 banners pushed by a blast in one frame, 400 lanterns swung
  F  extremes: a character 90,000 km out, animation stepped by 10 s, ragdoll of one with no skeleton
     (refused), growth to the most and back at once, 4,096 hair strands on one head
One row a step to characters_stress_out/steps.jsonl, as the other stress probes.

    python characters_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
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

MANY = int(os.environ.get("CHAR_MANY", "600"))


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
    out = os.path.join(here, "characters_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "characters_stress_probe", timeout=7200, cwd=here)
    tool = editor.tool
    pid = editor.process.pid
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    failures = []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}
    rng = random.Random(4)

    def frames_since():
        ft = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": 20.0})["frame_times"]
        new = ft["recorded"] - state["recorded"]
        for frame in (ft.get("phases") or {}).get("slow", []):
            if state.get("slow") is None or frame["ms"] > state["slow"]["ms"]:
                state["slow"] = frame
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        state["cut"] = new > len(recent)
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

    def row(step, cmd_ms=None, times=None, extra=None):
        r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
        if times:
            s = sorted(times)
            r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                      "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                      "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
            if state.get("cut"):
                r["frames_cut"] = True  # (more frames than the editor keeps: the last 240)
        slow, state["slow"] = state.get("slow"), None
        if slow and times:
            top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:7]
            r["slowest"] = {"ms": round(slow["ms"], 1), "phases": {k: round(v, 1) for k, v in top if v >= 0.3}}
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("chars:", json.dumps(r), flush=True)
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
            print("chars: FAILED", label, e, flush=True)

    def ragdolls():
        r = tool("get_ragdoll")
        return {k: r.get(k) for k in ("ragdolls", "waiting", "dropped", "risen")}

    info = tool("get_engine_info")
    print("chars: backend", info["backend"], "characters", MANY, flush=True)
    timed("ground", "create_terrain", {"from": [-512, -512], "to": [512, 512], "samples": 64})
    tool("set_camera", {"position": [0, 8, -25], "look_at": [0, 1, 0]})
    mesh = os.path.join(tempfile.mkdtemp(prefix="chars_stress_"), "person.glb")
    write_person(mesh)
    side = max(1, int(math.ceil(math.sqrt(MANY))))
    spots = [(-15 + 30.0 * (i % side) / side, -15 + 30.0 * (i // side) / side) for i in range(MANY)]
    frames_since()
    t0 = time.perf_counter()
    ids = []
    for k in range(0, MANY, 200):
        batch = []
        for i in range(k, min(MANY, k + 200)):
            x, z = spots[i]
            e = {"name": f"c{i}", "shape": "mesh", "mesh": mesh, "position": [x, 0, z], "body": "none",
                 "rotation": {"yaw": (i * 37) % 360}, "base_color": [0.3, 0.25, 0.2], "roughness": 0.8}
            if i % 3 == 0:
                e["hair"] = {"on": True, "strands": 600, "guides": 16, "length": 0.12, "top": 0.3, "moves": i % 6 == 0}
            batch.append(e)
        ids += tool("create_entities", {"entities": batch})["ids"]
    for id_ in ids:
        tool("set_animation", {"id": id_, "clip": "idle", "matched": ["*"]})
    row("characters_made", (time.perf_counter() - t0) * 1000, frames_since(), {"characters": len(ids)})
    timed("simulate_on", "simulate", {"on": True}, frames=120)

    if "A" in sections:
        def a():
            editor.hover(240)
            row("crowd_close", None, frames_since())
            tool("set_camera", {"position": [0, 1.7, -2], "look_at": [0, 1.5, 5]})
            editor.hover(240)
            row("crowd_inside", None, frames_since())
            tool("set_camera", {"position": [0, 120, -300], "look_at": [0, 0, 0]})
            editor.hover(120)
            row("crowd_far", None, frames_since())
            tool("set_camera", {"position": [0, 8, -25], "look_at": [0, 1, 0]})
        safe("A", a)

    if "B" in sections:
        def b():
            walkers = ids[:300]
            pen = [200.0, 200.0]
            tool("create_entities", {"entities": [
                {"name": f"pen{k}", "shape": "cube", "body": "fixed",
                 "position": [pen[0] + 6 * math.cos(k * math.pi / 2), 1.5, pen[1] + 6 * math.sin(k * math.pi / 2)],
                 "rotation": {"yaw": math.degrees(k * math.pi / 2)}, "scale": [0.5, 3, 13]} for k in range(4)]})
            frames_since()
            t0 = time.perf_counter()
            refused = 0
            for k, id_ in enumerate(walkers):
                if k % 10 == 0:
                    to = [pen[0], 0, pen[1]]
                else:
                    d, a_ = rng.uniform(50, 400), rng.uniform(0, 2 * math.pi)
                    to = [max(-500, min(500, d * math.cos(a_))), 0, max(-500, min(500, d * math.sin(a_)))]
                try:
                    tool("walk_to", {"id": id_, "to": to})
                except RuntimeError:
                    refused += 1
            row("walkers_sent", (time.perf_counter() - t0) * 1000, frames_since(), {"refused": refused})
            for k in range(8):
                editor.hover(150)
                states = {}
                for id_ in walkers[::10]:
                    try:
                        st = tool("get_walker", {"id": id_})["walker"]["phase"]
                    except (RuntimeError, KeyError):
                        st = "gone"  # stopped, or never sent
                    states[str(st)] = states.get(str(st), 0) + 1
                counts = tool("get_walker")
                nav = tool("get_nav")
                row(f"walkers_{k}", None, frames_since(),
                    {"sample": states, **{n: counts.get(n) for n in ("searching", "walking", "arrived", "failed")},
                     **{"nav_" + n: nav.get(n) for n in ("tiles", "building", "tiles_built", "searches", "searches_waiting")}})
            # Let them go (the walkers' cap is shared with ragdolls getting up).
            for id_ in walkers:
                try:
                    tool("stop_walker", {"id": id_})
                except RuntimeError:
                    pass
        safe("B", b)

    if "C" in sections:
        def c():
            group = ids[300:600] if len(ids) >= 600 else ids[:300]
            frames_since()
            t0 = time.perf_counter()
            refused = 0
            for id_ in group:
                try:
                    tool("ragdoll_entity", {"id": id_, "velocity": [rng.uniform(-3, 3), rng.uniform(0, 4), rng.uniform(-3, 3)]})
                except RuntimeError:
                    refused += 1
            row("ragdolls_300", (time.perf_counter() - t0) * 1000, frames_since(), dict(ragdolls(), refused=refused))
            editor.hover(120)
            row("ragdolls_300_falling", None, frames_since(), ragdolls())
            timed("ragdolls_blast", "impact", {"point": [0, 0.5, 5], "radius": 30, "impulse": 2e5}, frames=120)
            frames_since()
            t0 = time.perf_counter()
            for id_ in group:
                try:
                    tool("get_up", {"id": id_})
                except RuntimeError:
                    pass
            row("ragdolls_get_up", (time.perf_counter() - t0) * 1000, frames_since(), ragdolls())
            editor.hover(240)
            row("ragdolls_after", None, frames_since(), ragdolls())
        safe("C", c)

    if "D" in sections:
        def d():
            g = ids[-1]
            tool("set_camera", {"position": [0, 300, -1500], "look_at": [0, 300, 0]})
            timed("grow_1000x", "grow", {"id": g, "size": 1000, "seconds": 5}, frames=330, keep=("size",))
            timed("ragdoll_giant", "ragdoll_entity", {"id": g}, frames=180)
            timed("giant_get_up", "get_up", {"id": g}, frames=120)
            timed("shrink_to_100x", "grow", {"id": g, "size": 100, "seconds": 1}, frames=90)
            timed("giant_walk", "walk_to", {"id": g, "to": [300, 0, 300]}, frames=240)
            timed("shrink_to_tiny", "grow", {"id": g, "size": 0.01, "seconds": 1}, frames=90)
            timed("grow_at_once", "grow", {"id": g, "size": 1000, "seconds": 0}, frames=30)
            timed("shrink_at_once", "grow", {"id": g, "size": 0.01, "seconds": 0}, frames=30)
        safe("D", d)

    if "E" in sections:
        def e():
            banners = [{"name": f"Banner {i}", "shape": "cloth", "position": [-40 + (i % 20) * 4, 4, 40 + (i // 20) * 4],
                        "cloth": {"width": 1.0, "height": 2.0, "weight": 0.3}, "base_color": [0.5, 0.1, 0.1]}
                       for i in range(400)]
            lanterns = [{"name": f"Lantern {i}", "shape": "cube", "position": [-40 + (i % 20) * 4, 3.5, 130 + (i // 20) * 4],
                         "scale": [0.25, 0.35, 0.25], "swing": {"on": True, "length": 0.5, "weight": 1.5}}
                        for i in range(400)]
            timed("cloth_made", "create_entities", {"entities": banners}, frames=60)
            timed("swings_made", "create_entities", {"entities": lanterns}, frames=60)
            tool("set_camera", {"position": [0, 20, 20], "look_at": [0, 0, 100]})
            editor.hover(120)
            row("cloth_swings_wind", None, frames_since())
            timed("cloth_blast", "impact", {"point": [0, 2, 80], "radius": 100, "impulse": 1e5}, frames=120)
            timed("cloth_info", "get_cloth", {}, keep=("cloths", "simulated", "moving"))
        safe("E", e)

    if "F" in sections:
        def f():
            far = tool("create_entity", {"name": "far", "shape": "mesh", "mesh": mesh, "position": [9e7, 0, 9e7],
                                         "body": "none"})["id"]
            tool("set_animation", {"id": far, "clip": "idle", "matched": ["*"]})
            tool("set_camera", {"position": [9e7, 2, 9e7 - 5], "look_at": [9e7, 1, 9e7]})
            editor.hover(60)
            row("far_out_animated", None, frames_since())
            timed("far_out_ragdoll", "ragdoll_entity", {"id": far}, frames=60)
            tool("set_camera", {"position": [0, 8, -25], "look_at": [0, 1, 0]})
            box = tool("create_entity", {"name": "box", "shape": "cube", "position": [0, 1, 0]})["id"]
            timed("ragdoll_a_box", "ragdoll_entity", {"id": box}, expect_fail=True)
            timed("step_10s", "step_animation", {"seconds": 10}, frames=10)
            heavy = tool("create_entity", {"name": "hairy", "shape": "mesh", "mesh": mesh, "position": [2, 0, -10],
                                           "body": "none",
                                           "hair": {"on": True, "strands": 4096, "guides": 128, "length": 0.4,
                                                    "top": 0.3, "moves": True}})["id"]
            tool("set_camera", {"position": [2, 1.7, -11], "look_at": [2, 1.6, -10]})
            editor.hover(120)
            row("hair_4096_close", None, frames_since())
        safe("F", f)

    try:
        tool("simulate", {"on": False})
    except Exception:  # noqa: BLE001
        pass
    editor.close()
    print("chars: failures", len(failures), flush=True)
    for f in failures:
        print("  -", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
