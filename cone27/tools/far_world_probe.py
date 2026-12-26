#!/usr/bin/env python3
"""Far-from-the-centre stress probe: builds the same small world at the centre and far out, plays it, and
compares. Anything that loses precision far out shows as a difference from the centre's run.

Each place gets: hilly ground 512 m a side, a lake, a stack of 6 dynamic crates and a floating crate, a
giant (the stand-in person grown 40 times) walking past, and the player walking. Read back each time:
  ground   heights (finite, in the hills' range), a raycast down onto it
  crates   where the stack settles (relative to its place), how still it rests (mm per frame), the
           floating crate's height over the lake
  player   metres walked in 2 s, how even its steps are (spread of per-frame steps), on the ground
  giant    where she walks to, her footfalls
  frames   frame times while all of that runs
  pictures one wide and one close (0.6 m from a crate), and a camera moved 1 mm between two pictures (what
           shakes: the pictures differ more than the centre's do)
  save     save_scene and load_scene: the crates' and her places in the scene come back the same to the millimetre
Then the edges: a place past the world's reach (k_world_reach, 100,000 km) is refused, not taken wrongly.

    python far_world_probe.py giant_editor [distances km ...] [--backend null --hidden ...]
Distances default to 0 100 1000 9000 30000 90000 (the world reaches 100,000 km: core/math.h k_world_reach); 0 always runs first, as the reference.
Rows to far_world_out/rows.jsonl, pictures to the editor's screenshot folder (far_<km>_*)."""
import json
import math
import os
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor, decode_png  # noqa: E402
from gate_person import write_person  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

HALF = 256.0
LAKE = (40.0, 0.0, 14.0)  # (dx, dz, half side): a square lake east of the middle
STACK = (0.0, 12.0)       # the crates' stack
HER = (-60.0, -40.0)      # where the giant starts; she walks to HER_TO
HER_TO = (-60.0, 60.0)
HER_SIZE = 40.0
STACK_N = 6  # (taller stacks can sway forever wherever they stand: a separate finding)


def place_of(km):
    """The world point a distance's world is built round: along x, and 0.7 of it along -z (both axes far)."""
    d = km * 1000.0
    return d, -0.7 * d


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, kms, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            kms.append(float(a))
    kms = [0.0] + [k for k in (kms or [100.0, 1000.0, 9000.0, 30000.0, 90000.0]) if k != 0.0]
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "far_world_out")
    os.makedirs(out, exist_ok=True)
    folder = tempfile.mkdtemp(prefix="far_world_")
    person = os.path.join(folder, "person.glb").replace("\\", "/")
    write_person(person, detail=1.0)
    editor = Editor(exe, options, "far_world_probe", timeout=3600, cwd=here)
    tool = editor.tool
    real = editor.real_gpu()
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    failures, notes = [], []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}

    def frames_since():
        ft = tool("get_engine_info")["frame_times"]
        new = ft["recorded"] - state["recorded"]
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

    def row(r):
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("far:", json.dumps(r), flush=True)

    def try_tool(name, arguments=None):
        try:
            return tool(name, arguments), None
        except Exception as e:  # noqa: BLE001
            return None, str(e)[:300]

    def shot(name, settle=30):
        """A picture, decoded (None where the backend draws none)."""
        editor.hover(settle)
        r, err = try_tool("capture_screenshot", {"max_width": 1920 if real else 320, "file_name": name})
        if err:
            notes.append(f"{name}: {err}")
            return None
        path = r.get("saved_to")
        if not path or not os.path.exists(path):
            notes.append(f"{name}: no picture file to compare ({path})")
            return None
        with open(path, "rb") as f:
            return decode_png(f.read())

    def picture_diff(a, b):
        """Mean absolute difference of two pictures' colour, 0-255 (None: not comparable)."""
        if a is None or b is None or a[:2] != b[:2]:
            return None
        pa, pb = a[2], b[2]
        step = max(1, len(pa) // 4 // 200000) * 4
        total, n = 0, 0
        for i in range(0, len(pa) - 3, step):
            total += abs(pa[i] - pb[i]) + abs(pa[i + 1] - pb[i + 1]) + abs(pa[i + 2] - pb[i + 2])
            n += 3
        return round(total / max(1, n), 3)

    reference = {}
    pictures = {}
    try:
        for km in kms:
            ox, oz = place_of(km)
            r = {"km": km, "x": ox, "z": oz}
            t_start = time.perf_counter()
            tool("simulate", {"on": False})
            tool("new_scene")
            # --- ground --------------------------------------------------------------------------------------
            _, err = try_tool("create_terrain", {"from": [ox - HALF, oz - HALF], "to": [ox + HALF - 1, oz + HALF - 1],
                                                 "samples": 64, "hills": {"base": 20, "amplitude": 6, "size": 200,
                                                                           "octaves": 4, "seed": 7}})
            if err:
                failures.append(f"{km} km: create_terrain: {err}")
                row(dict(r, error=err))
                continue
            tool("sculpt_terrain", {"op": "flatten", "points": [[ox - 30, oz]], "radius": 120, "strength": 1, "height": 20})
            lake_x, lake_z = ox + LAKE[0], oz + LAKE[1]
            tool("sculpt_terrain", {"op": "flatten", "points": [[lake_x, lake_z]], "radius": LAKE[2] + 6, "strength": 1,
                                    "height": 17})
            heights = tool("get_terrain", {"points": [[ox + dx, oz + dz] for dx in (-200, -50, 0, 50, 200)
                                                      for dz in (-200, 0, 200)]})["heights"]
            good = [h for h in heights if h is not None and math.isfinite(h)]
            r["ground"] = {"min": round(min(good), 3) if good else None, "max": round(max(good), 3) if good else None,
                           "missing": len(heights) - len(good)}
            if len(good) != len(heights) or not all(8.0 <= h <= 32.0 for h in good):
                failures.append(f"{km} km: ground heights wrong: {heights}")
            centre_h = tool("get_terrain", {"points": [[ox, oz]]})["heights"][0] or 20.0
            # --- water and things ----------------------------------------------------------------------------
            s = LAKE[2]
            _, err = try_tool("create_water", {"name": "Lake", "kind": "lake", "level": 18.0, "waves": 0.2,
                                               "outline": [[lake_x - s, lake_z - s], [lake_x + s, lake_z - s],
                                                           [lake_x + s, lake_z + s], [lake_x - s, lake_z + s]]})
            if err:
                failures.append(f"{km} km: create_water: {err}")
            stack_h = tool("get_terrain", {"points": [[ox + STACK[0], oz + STACK[1]]]})["heights"][0]
            r["stack_ground_over_centre_m"] = round(stack_h - centre_h, 3)
            crates = []
            for i in range(STACK_N):
                crates.append({"name": f"crate{i}", "shape": "cube", "body": "dynamic",
                               "position": [ox + STACK[0] + (i % 2) * 0.02, centre_h + 0.5 + i * 1.02, oz + STACK[1]],
                               "base_color": [0.6, 0.45, 0.3]})
            crates.append({"name": "floater", "shape": "cube", "body": "dynamic", "mass": 300.0,
                           "position": [lake_x, 19.5, lake_z], "base_color": [0.8, 0.2, 0.2]})
            made, err = try_tool("create_entities", {"entities": crates})
            ids = list((made or {}).get("ids", []))
            if err or len(ids) != len(crates):
                failures.append(f"{km} km: create_entities: {err or made}")
            tool("import_mesh", {"path": person})
            her = tool("create_entity", {"name": "Giant", "shape": "mesh", "mesh": person, "body": "none",
                                         "position": [ox + HER[0], centre_h, oz + HER[1]]})["id"]
            # --- simulate: crates settle, she grows and walks ------------------------------------------------
            tool("simulate", {"on": True})
            try_tool("set_footfalls", {"on": True})
            tool("grow", {"id": her, "size": HER_SIZE, "seconds": 0})
            _, err = try_tool("walk_to", {"id": her, "to": [ox + HER_TO[0], centre_h, oz + HER_TO[1]], "speed": 1.4})
            if err:
                failures.append(f"{km} km: walk_to: {err}")
            tool("set_camera", {"position": [ox - 45, centre_h + 25, oz - 45], "look_at": [ox, centre_h + 4, oz + 10]})
            frames_since()
            editor.hover(240)  # the stack settles, she walks
            times = frames_since()

            def where(i):
                e = tool("get_entity", {"id": i})
                p = (e.get("simulated") or {}).get("position") or e["position"]
                return [p[0] - ox, p[1], p[2] - oz]

            stack = [where(i) for i in ids[:STACK_N]]
            editor.hover(10)
            stack2 = [where(i) for i in ids[:STACK_N]]
            rest_mm = max(math.dist(a, b) for a, b in zip(stack, stack2)) * 1000.0 if stack else None
            floater = where(ids[STACK_N])[1] if len(ids) > STACK_N else None
            walker, _ = try_tool("get_walker", {"id": her})
            feet = (walker or {}).get("feet") or (walker or {}).get("walker", {}).get("feet")
            her_at = [feet[0] - ox, feet[1], feet[2] - oz] if feet else where(her)
            # Her steps: she strides 40 times as long, a footfall every few seconds; up to 10 s for two.
            counted = (tool("get_footfalls") or {}).get("count", 0)
            for _ in range(10):
                footfalls, _ = try_tool("get_footfalls")
                if (footfalls or {}).get("count", 0) >= counted + 2:
                    break
                editor.hover(60)
            footfalls = {"count": (footfalls or {}).get("count", 0) - state.setdefault("footfalls", 0)}
            state["footfalls"] += footfalls["count"]
            r["crates"] = {"top": [round(v, 3) for v in stack[-1]] if stack else None,
                           "rest_mm_per_10_frames": None if rest_mm is None else round(rest_mm, 3),
                           "floater_y": None if floater is None else round(floater, 3)}
            under = tool("get_terrain", {"points": [[her_at[0] + ox, her_at[2] + oz]]})["heights"][0]
            r["giant"] = {"at": [round(v, 2) for v in her_at], "footfalls": (footfalls or {}).get("count"),
                          "over_ground_m": None if under is None else round(her_at[1] - under, 3)}
            # Down onto the ground through nothing: the raycast's distance against the height read.
            ray, err = try_tool("raycast", {"origin": [ox + 100.5, 60.0, oz - 100.5], "direction": [0, -1, 0]})
            h = tool("get_terrain", {"points": [[ox + 100.5, oz - 100.5]]})["heights"][0]
            if ray and ray.get("hit") and h is not None:
                r["raycast_error_mm"] = round(abs((60.0 - ray["distance"]) - h) * 1000.0, 3)
            else:
                failures.append(f"{km} km: raycast down: {err or ray}")
            # --- pictures ------------------------------------------------------------------------------------
            name = f"far_{km:g}"
            wide = shot(name + "_wide")
            cpos = [ox + STACK[0] - 0.6 - 0.5, centre_h + 0.9, oz + STACK[1] - 0.4]
            tool("simulate", {"on": False})  # still crates for the close pair (the scene's places: exact)
            tool("set_camera", {"position": cpos, "look_at": [ox + STACK[0], centre_h + 0.6, oz + STACK[1]]})
            close = shot(name + "_close")
            tool("set_camera", {"position": [cpos[0] + 0.001, cpos[1], cpos[2]],
                                "look_at": [ox + STACK[0] + 0.001, centre_h + 0.6, oz + STACK[1]]})
            close2 = shot(name + "_close_1mm")
            r["shake_1mm"] = picture_diff(close, close2)
            if km == 0.0:
                pictures["wide"], pictures["close"] = wide, close
            else:
                r["vs_centre"] = {"wide": picture_diff(wide, pictures.get("wide")),
                                  "close": picture_diff(close, pictures.get("close"))}
            # --- the player ----------------------------------------------------------------------------------
            # (Play puts the player under the view: a view on open ground, looking away from the crates.)
            eyes = [ox - 20, centre_h + 1.7, oz - 20]
            tool("set_camera", {"position": eyes, "look_at": [eyes[0], eyes[1], eyes[2] - 60]})
            _, err = try_tool("play", {"on": True})
            if not err and km == 0.0:
                # (The first play of a run warms up: walked once untimed so the centre compares fairly.)
                tool("set_player_input", {"forward": 1.0})
                editor.hover(120)
                tool("set_player_input", {"forward": 0.0})
                try_tool("play", {"on": False})
                tool("set_camera", {"position": eyes, "look_at": [eyes[0], eyes[1], eyes[2] - 60]})
                _, err = try_tool("play", {"on": True})
            if err:
                failures.append(f"{km} km: play: {err}")
            else:
                editor.hover(30)
                start = tool("get_player")["position"]
                tool("set_player_input", {"forward": 1.0})
                steps, last, speeds = [], start, []
                for _ in range(40):
                    editor.hover(3)
                    p = tool("get_player")
                    steps.append(math.dist(p["position"], last))
                    last = p["position"]
                    speeds.append(math.hypot(p["velocity"][0], p["velocity"][2]))
                tool("set_player_input", {"forward": 0.0})
                mean = sum(steps) / len(steps)
                spread = math.sqrt(sum((x - mean) ** 2 for x in steps) / len(steps))
                under = tool("get_terrain", {"points": [[last[0], last[2]]]})["heights"][0]
                # (Unevenness, the spread of its steps against their mean, hangs on the frames' times: written, not judged.)
                r["player"] = {"walked_m": round(math.hypot(last[0] - start[0], last[2] - start[2]), 3),
                               "speed_m_s": round(sum(speeds[10:]) / len(speeds[10:]), 3),
                               "unevenness": round(spread / mean, 3) if mean else None,
                               "feet_over_ground_m": None if under is None else round(last[1] - under, 3),
                               "on_ground": p.get("on_ground")}
                try_tool("play", {"on": False})
            # --- save and load -------------------------------------------------------------------------------
            scene = os.path.join(folder, f"far_{km:g}.scene").replace("\\", "/")
            _, err = try_tool("save_scene", {"path": scene})
            if err:
                failures.append(f"{km} km: save_scene: {err}")
            else:
                def placed():
                    return {e["name"]: e["position"] for e in tool("list_entities").get("entities", [])
                            if e.get("name", "").startswith("crate") or e.get("name") in ("floater", "Giant")}

                before = placed()
                _, err = try_tool("load_scene", {"path": scene})
                if err:
                    failures.append(f"{km} km: load_scene: {err}")
                else:
                    after = placed()
                    r["save_error_mm"] = round(max(math.dist(before[n], after[n]) for n in before) * 1000.0, 4) \
                        if before and before.keys() == after.keys() else None
                    if r["save_error_mm"] is None:
                        failures.append(f"{km} km: load_scene brought back other things: {sorted(after)}")
            if times:
                s2 = sorted(times)
                r["frames"] = {"n": len(s2), "median_ms": round(s2[len(s2) // 2], 2),
                               "p99_ms": round(s2[min(len(s2) - 1, int(len(s2) * 0.99))], 2), "worst_ms": round(s2[-1], 2)}
            r["took_s"] = round(time.perf_counter() - t_start, 1)
            row(r)
            def off(label, a, b, limit):
                if a is None or b is None:
                    return
                if abs(a - b) > limit:
                    failures.append(f"{km:g} km: {label} {a} against {b} (limit {limit})")

            # --- what holds anywhere ---------------------------------------------------------------------------
            off("raycast (mm)", r.get("raycast_error_mm"), 0.0, 5.0)
            off("saved places (mm)", r.get("save_error_mm"), 0.0, 1.0)
            off("stack's rest (mm)", r["crates"]["rest_mm_per_10_frames"], 0.0, 2.0)
            # (She strides: her feet follow the ground under her to within a step's rise.)
            off("her feet over the ground", r["giant"]["over_ground_m"], 0.0, 0.5)
            if not r["giant"]["footfalls"]:
                failures.append(f"{km:g} km: her steps made no footfalls")
            if r.get("player"):
                off("player's feet over the ground", r["player"]["feet_over_ground_m"], 0.0, 0.3)
                if not r["player"]["on_ground"]:
                    failures.append(f"{km:g} km: the player is not on the ground")
            if km == 0.0:
                reference = r
                continue
            # --- against the centre ----------------------------------------------------------------------------
            ref = reference
            if ref["crates"]["top"] and r["crates"]["top"]:
                off("stack top's height", r["crates"]["top"][1], ref["crates"]["top"][1], 0.05)
                off("stack top across", math.hypot(r["crates"]["top"][0], r["crates"]["top"][2] - STACK[1]),
                    math.hypot(ref["crates"]["top"][0], ref["crates"]["top"][2] - STACK[1]), 0.1)
                off("floater's height", r["crates"]["floater_y"], ref["crates"]["floater_y"], 0.1)
            if ref.get("player") and r.get("player"):
                off("player's speed", r["player"]["speed_m_s"], ref["player"]["speed_m_s"], 0.5)
                off("player's walk (m)", r["player"]["walked_m"], ref["player"]["walked_m"],
                    max(1.0, 0.15 * ref["player"]["walked_m"]))
            if r.get("shake_1mm") is not None and ref.get("shake_1mm") is not None:
                off("1 mm camera move's picture change", r["shake_1mm"], ref["shake_1mm"], max(1.0, ref["shake_1mm"] * 2))

        # --- past the limits: refused cleanly, not taken wrongly ----------------------------------------------
        edge = {}
        for label, call, arguments in (
                ("water at 200,000 km", "create_water",
                 {"name": "Far", "kind": "lake", "level": 0, "outline": [[2e8, 0], [2e8 + 10, 0], [2e8, 10]]}),
                ("player's start at 200,000 km", "set_player_start", {"position": [2e8, 30, 0]}),
                ("entity a metre past the reach", "create_entity", {"name": "x", "shape": "cube", "position": [1e8 + 1, 0, 0]}),
                ("ground at 200,000 km", "create_terrain", {"from": [2e8, 0], "to": [2e8 + 63, 63], "samples": 64})):
            res, err = try_tool(call, arguments)
            edge[label] = "refused" if err else "TAKEN"
            if not err:
                failures.append(f"edge: {label} was taken")
        row({"edges": edge})
    except Exception as problem:  # noqa: BLE001 (a step that threw: said, the editor still closed)
        failures.append(f"the probe stopped: {problem}")
    finally:
        log.close()
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
        shutil.rmtree(folder, ignore_errors=True)
    print("\nfar world probe:", "PASS" if not failures else "FAIL")
    for f in failures:
        print("  -", f)
    for n in notes:
        print("  note:", n)
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
