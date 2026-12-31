#!/usr/bin/env python3
"""Kick stress probe: characters of every size kick what stands (the kick command), and the player runs into it.

Buildings snapped together from parts first (modular_stress_probe's library), then ones of one kit. Sections (each can
be run alone: python kick_stress_probe.py exe A C):
  A  a building of each kind, its ground storey kicked by one of each size (1 to 50 times a person): a person breaks at
     most glass and boards, a giantess brings some of it down, the building beside it stands; none of it hangs in the air
  B  the same with one-piece kits, and one kicked down: kicked round its ground storey until it falls
  C  a street of buildings and KICKERS (default 32) giants of 2 to 25 kicking it at once, over and over: the frames
  D  extremes: 0.1 and 300 times a person, `power` 0.125 and 4, grown while kicking, taken a kilometre away, its target
     deleted, the simulation off, kicks at other giants, at people, at the ground, at the sky, at places far away
  E  KICK_ROUNDS (default 60; KICK_SEED) of everything at random: nothing fails, nothing is left kicking
  F  the player walks (4 m/s) and runs into windows and walls: windows go, walls stand, however often
  G  a wood: a person's kick fells no tree and stops at it, a giantess's fells the one she kicks, each kick, and none is flung about

One JSON object a step is printed; a failed check makes the exit code 1.
    python kick_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import math
import os
import random
import sys
import tempfile
import time

from gate_common import Editor
from gate_person import write_person
from giant_hits_stress_probe import rss_mb, tower_pieces
from modular_stress_probe import STOREY, layout, library

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

KICKERS = int(os.environ.get("KICKERS", "32"))
ROUNDS = int(os.environ.get("KICK_ROUNDS", "60"))
SEED = int(os.environ.get("KICK_SEED", "1"))


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options, letters = [], []
    for a in sys.argv[2:]:
        if a.startswith("--") or (options and options[-1] == "--backend"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCDEFGH")
    folder = tempfile.mkdtemp(prefix="giant_kicks_")
    editor = Editor(sys.argv[1], options, "kick_stress_probe", timeout=3600, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []
    rng = random.Random(SEED)
    person = os.path.join(folder, "person.glb")
    write_person(person, detail=0.1)
    seen = {"frames": tool("get_engine_info")["frame_times"]["recorded"]}

    def report(row):
        print("kick:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("kick: CHECK FAILED", what, flush=True)

    def frame_times():
        ft = tool("get_engine_info")["frame_times"]
        new = ft["recorded"] - seen["frames"]
        seen["frames"] = ft["recorded"]
        s = sorted(ft["recent_ms"][-new:]) if new > 0 else [0.0]
        return {"frames": len(s), "middle_ms": round(s[len(s) // 2], 1), "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 1), "worst_ms": round(s[-1], 1)}

    def fresh():
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_terrain", {"from": [-1024, -1024], "to": [1024, 1024], "samples": 64})
        for name, pieces in library().items():
            tool("create_kit", {"name": name, "breakable": True, "pieces": pieces, "replace": True})
        tool("create_kit", {"name": "tower", "breakable": True, "pieces": tower_pieces(), "replace": True})
        tool("set_footfalls", {"on": False})  # (what breaks is the kick's doing)
        tool("set_camera", {"position": [-30, 25, -60], "look_at": [0, 5, 0]})

    def settle():
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return
        check(False, "bodies still waiting to be made")

    def rest(limit=25):
        for _ in range(limit):
            tool("step_physics", {"seconds": 1})
            p = tool("get_physics")
            if p["active"] <= 3 and p["straining"] == 0 and p["rubble_flying"] == 0:
                break
        return p

    def building(kind, storeys, at, seed=5):
        return tool("create_entities", {"entities": [
            {"kit": kit, "position": [at[0] + x, y, at[1] + z], "rotation": {"yaw": turn}} for kit, x, y, z, turn, _ in layout(kind, storeys, random.Random(seed))]})["ids"]

    def giant(at, size, yaw=0.0):
        it = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [at[0], 0, at[1]], "rotation": {"yaw": yaw}, "body": "none"})["id"]
        if size != 1:
            tool("grow", {"id": it, "size": size, "seconds": 0})
        return it

    def look(at):
        out = []
        for dx, dz in ((0.3, 0.3), (2.6, 1.2), (-1.2, 2.4), (-2.6, -2.3), (1.4, -2.7)):
            hit = tool("raycast", {"origin": [at[0] + dx, 200, at[1] + dz], "direction": [0, -1, 0]})
            out.append(200 - hit["distance"] if hit["hit"] else 0.0)
        return max(out)

    def kick(it, seconds=90, **args):
        """One kick, to its end: what came of it."""
        first = tool("kick", {"id": it, **args})
        until = time.time() + seconds
        while time.time() < until:
            editor.hover(4)
            for k in tool("get_kicks")["done"]:
                if k["number"] == first["number"]:
                    return k
        check(False, f"a kick of {it} did not end: {[k for k in tool('get_kicks')['kicks'] if k['id'] == it]}")
        return first

    def down():
        p = tool("get_physics")
        return p["loose_pieces"] + p["rubble"]

    if "A" in sections or "B" in sections:
        for of in ("A", "B"):
            if of not in sections:
                continue
            kinds = (("brick", 3), ("concrete", 5), ("wood", 2), ("frame", 4)) if of == "A" else (("tower", 3),)
            for kind, storeys in kinds:
                fresh()
                sizes = (1, 2.5, 5, 10, 20, 50)
                spots = [(80 * n, 0) for n in range(len(sizes))]
                for at in spots:
                    for z in (0, 14):
                        building(kind, storeys, (at[0], z)) if of == "A" else tool("create_entity", {"kit": "tower", "position": [at[0], 0, z]})
                tool("simulate", {"on": True})
                kickers = [giant((at[0] + 1.8, -5.5 - 0.62 * size), size) for at, size in zip(spots, sizes)]
                settle()
                for at, size, it in zip(spots, sizes, kickers):
                    tool("set_camera", {"position": [at[0] - 25, 12, -40], "look_at": [at[0], 4, 0]})
                    editor.hover(20)
                    before, high, beside = down(), look(at), look((at[0], 14))
                    frame_times()
                    k = kick(it, at=[at[0] + (1.8 if kind != "frame" else 3.8), min(1.4, 0.45 * size), -4.0 if kind != "frame" else -3.8])
                    times = frame_times()
                    p = rest()
                    row = {"step": of, "of": kind, "size": size, "hit": k["hit"], "held": k.get("held"), "surface": k.get("surface"), "speed": round(k.get("speed", 0), 1),
                           "impulse": round(k.get("impulse", 0)), "by_foot": k.get("loosened"), "down": down() - before, "stood": round(high, 1), "stands": round(look(at), 1),
                           "why": k.get("why"), **times}
                    report(row)
                    check(k["hit"], f"{of} {kind} {size}: the kick met nothing ({k.get('why')})")
                    if size == 1 and k.get("surface") not in ("glass", "wood"):
                        check(row["down"] == 0, f"{of} {kind}: a person's kick brought {row['down']} pieces of {k.get('surface')} down")
                    if size >= 5:
                        check(row["down"] > 0, f"{of} {kind} {size}: a giant's kick broke nothing")
                    if size <= (10 if of == "A" else 2.5):  # (a tower as tall as the gap falls on the next)
                        check(look((at[0], 14)) > beside - 0.5, f"{of} {kind} {size}: the one beside came down")
                    check(p["refused"] == 0, f"{of} {kind} {size}: {p['refused']} refused")
                if of == "B":
                    at, it = (spots[3][0], 0), kickers[3]
                    high = look(at)
                    for n in range(10):
                        a = n * 1.3
                        kick(it, at=[at[0] + 3.9 * math.sin(a), 1.5, 3.9 * math.cos(a)])
                    rest()
                    tool("delete_entities", {"ids": [it]})  # (not her own height looked at)
                    editor.hover(5)
                    report({"step": "B_kicked_round", "stood": round(high, 1), "stands": round(look(at), 1)})
                    check(look(at) < 6.5, f"B: kicked round its foot ten times by a giant of 10 it stands {look(at):.1f} m")

    if "C" in sections:
        fresh()
        for n in range(12):
            building(("brick", "concrete", "wood", "frame")[n % 4], (3, 5, 2, 4)[n % 4], (-66 + 12 * n, 0), n)
        tool("simulate", {"on": True})
        who = [giant((-66 + 132 * n / max(KICKERS - 1, 1), -30 if n % 2 else 30), 2 + 23 * (n % 8) / 7, 0 if n % 2 else 180) for n in range(KICKERS)]
        tool("set_camera", {"position": [0, 60, -120], "look_at": [0, 0, 0]})
        settle()
        editor.hover(60)
        frame_times()
        editor.hover(60)
        report({"step": "C_standing", **frame_times()})
        begun = refused = 0
        floored = set()
        until = time.time() + 45
        while time.time() < until:
            busy = {k["id"] for k in tool("get_kicks")["kicks"]}
            for it in who:
                if it in busy:
                    continue
                try:
                    tool("kick", {"id": it, "at": [rng.uniform(-68, 68), rng.uniform(0.5, 8), rng.uniform(-3, 3)]})
                    begun += 1
                except Exception as e:  # noqa: BLE001
                    if "held in a pose" in str(e):  # (kicked over by a bigger one)
                        floored.add(it)
                    else:
                        refused += 1
            editor.hover(10)
        p = tool("get_physics")
        report({"step": "C", "kickers": KICKERS, "begun": begun, "refused": refused, "floored": len(floored), **frame_times(), "step_ms": round(p["last_step_ms"], 1), "loose": p["loose_pieces"], "rubble": p["rubble"],
                "strikers": p["strikers"], "marks": p["marks"]["count"], "rss_mb": rss_mb(editor.process.pid)})
        check(begun > KICKERS and refused <= begun // 10, f"C: {begun} begun, {refused} refused")
        check(p["loose_pieces"] + p["rubble"] > 200, "C: a street kicked by a crowd stands")

    if "D" in sections:
        fresh()
        building("concrete", 4, (0, 0))
        tool("simulate", {"on": True})
        settle()
        tiny, huge = giant((1.8, -4.3), 0.1), giant((0, -260), 300)
        editor.hover(30)
        before = down()
        k = kick(tiny, at=[1.8, 0.03, -4.0])
        report({"step": "D_tiny", **{n: k.get(n) for n in ("hit", "held", "speed", "impulse", "why")}})
        check(down() == before, "D: one 18 cm tall broke a wall")
        for power in (0.125, 4):
            k = kick(huge, power=power, at=[0, 6, 0])
            report({"step": "D_huge", "power": power, **{n: k.get(n) for n in ("hit", "held", "speed", "impulse", "loosened", "why")}, **frame_times()})
        tool("delete_entities", {"ids": [tiny, huge]})
        building("brick", 3, (60, 0))
        it, other, folk = giant((60, -20), 8), giant((60, -45), 12), giant((61, -26), 1)
        settle()
        tool("kick", {"id": it, "at": [60, 2, -4]})
        tool("grow", {"id": it, "size": 30, "seconds": 0.5})
        editor.hover(200)
        tool("grow", {"id": it, "size": 8, "seconds": 0})
        for wait in (2, 15, 40):  # as it draws back, strikes, sets its foot down
            for how in ("far", "off", "gone"):
                editor.hover(30)
                try:
                    tool("kick", {"id": it, "at": [60, 2, -4]})
                except Exception:  # noqa: BLE001 (one still under way)
                    pass
                editor.hover(wait)
                if how == "far":
                    tool("set_entity", {"id": it, "position": [900, 0, 900]})
                    editor.hover(5)
                    tool("set_entity", {"id": it, "position": [60, 0, -20]})
                elif how == "off":
                    tool("simulate", {"on": False})
                    check(not tool("get_kicks")["kicks"], "D: kicking with the simulation off")
                    tool("simulate", {"on": True})
                    settle()
                else:
                    tool("delete_entities", {"ids": [it]})
                    editor.hover(3)
                    check(not tool("get_kicks")["kicks"], "D: one deleted still kicks")
                    it = giant((60, -20), 8)
                    editor.hover(10)
        for target in (other, folk):
            k = kick(it, target=target)
            floored = tool("get_ragdoll")
            report({"step": "D_target", "of": "giant" if target == other else "person", "down": floored["dropped"], **{n: k.get(n) for n in ("hit", "held", "entity", "surface", "why")}})
        tool("ragdoll_entity", {"id": folk})
        editor.hover(30)
        kick(it, target=folk)
        for at in ([60, -50, -10], [60, 5000, -10], [60, 0, -20], [60, 0.0, -14]):
            k = kick(it, at=at)
            check(k["at"][1] < 20 and k["at"][1] > -1, f"D: aimed at {k['at']} for {at}")
        for bad in ({"at": [1e9, 0, 0]}, {"at": [0, 0]}, {"power": 0}, {"power": "x"}, {"foot": 3}, {"target": -1}, {"walk": 1}):
            try:
                tool("kick", {"id": it, **bad})
                check(False, f"D: {bad} was taken")
            except Exception:  # noqa: BLE001
                pass
        # Up and down a hill: a crate 25 m off, 6 m higher or lower, is what is kicked.
        for name, cell, tilt in (("up", 5, 0.25), ("down", 7, -0.25)):
            samples = tool("get_terrain")["samples"]
            tool("set_terrain_heights", {"cell": [cell, 0], "heights": [20 + tilt * 64 * j / samples for j in range(samples) for _ in range(samples)]})
            settle()
            base = 64 * cell + 32
            hill = [tool("raycast", {"origin": [base, 90, z], "direction": [0, -1, 0]})["point"][1] for z in (20, 45)]
            crate = tool("create_entity", {"shape": "cube", "position": [base, hill[1] + 0.5, 45], "scale": [0.9, 0.9, 0.9], "body": "dynamic"})["id"]
            who = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [base, hill[0], 20], "body": "none"})["id"]
            settle()
            k = kick(who, target=crate)
            report({"step": "D_hill", "way": name, "heights": [round(h, 1) for h in hill], **{n: k.get(n) for n in ("hit", "held", "entity", "why")}})
            check(k["hit"] and k.get("entity") == crate, f"D: a crate {name} a hill was not kicked ({k.get('why')})")
        report({"step": "D", **frame_times()})

    if "E" in sections:
        fresh()
        for n in range(6):
            building(("brick", "concrete", "wood")[n % 3], (3, 4, 2)[n % 3], (-40 + 16 * n, 0), n)
        for n in range(6):
            tool("create_entity", {"kit": "tower", "position": [-40 + 16 * n, 0, 25]})
        tool("simulate", {"on": True})
        who = [giant((rng.uniform(-50, 50), rng.uniform(-40, -15)), rng.choice((1, 2, 4, 9, 20))) for _ in range(12)]
        settle()
        refused = {}
        for n in range(ROUNDS):
            for _ in range(4):
                it, what = rng.choice(who), rng.random()
                try:
                    if what < 0.6:
                        tool("kick", {"id": it, "at": [rng.uniform(-45, 45), rng.uniform(0, 12), rng.uniform(-5, 30)], "power": rng.uniform(0.125, 4)})
                    elif what < 0.7:
                        tool("grow", {"id": it, "size": rng.choice((0.5, 1, 3, 8, 25)), "seconds": rng.choice((0, 0.3, 2))})
                    elif what < 0.8:
                        tool("walk_to", {"id": it, "to": [rng.uniform(-50, 50), 0, rng.uniform(-40, 40)], "speed": rng.uniform(1, 6)})
                    elif what < 0.85:
                        tool("stop_walker", {"id": it})
                    elif what < 0.9:
                        tool("ragdoll_entity", {"id": it})
                    elif what < 0.95:
                        tool("get_up", {"id": it})
                    else:
                        tool("undo" if rng.random() < 0.5 else "redo", {})
                except Exception as e:  # noqa: BLE001
                    refused[str(e)[:60]] = refused.get(str(e)[:60], 0) + 1
            editor.hover(rng.choice((3, 10, 25)))
        for _ in range(100):
            editor.hover(30)
            if not tool("get_kicks")["kicks"]:
                break
        left = tool("get_kicks")["kicks"]
        p = rest(40)
        report({"step": "E", "rounds": ROUNDS, "refused": refused, "left": len(left), **frame_times(), "loose": p["loose_pieces"], "rubble": p["rubble"], "rss_mb": rss_mb(editor.process.pid)})
        check(not left, f"E: still kicking: {left}")

    if "F" in sections:
        fresh()
        for n, kit in enumerate(("window_brick", "wall_brick", "wall_concrete", "wall_wood")):
            tool("create_entity", {"kit": kit, "position": [20 * n, 0, 0]})
        # (A shop's front: panes to the ground.)
        tool("create_kit", {"name": "front", "breakable": True, "pieces": [
            {"shape": "cube", "position": [x - 1.5, 1.5, 0], "scale": [1, 3, 0.02], "surface": "glass"} for x in range(4)]})
        for x in (80, 100):
            tool("create_entity", {"kit": "front", "position": [x, 0, 0]})
        tool("simulate", {"on": True})
        settle()
        for x, name, sprint in ((20, "wall_brick", True), (40, "wall_concrete", True), (60, "wall_wood", True), (80, "front", False), (100, "front", True)):
            tool("set_camera", {"position": [x + 0.5, 1.7, -9], "look_at": [x + 0.5, 1.7, 0]})
            before = down()
            tool("play", {"on": True})
            for _ in range(200):
                editor.hover(3)
                if not tool("get_player").get("waiting_for_ground"):
                    break
            for _ in range(3 if name != "front" else 1):
                tool("set_player_input", {"forward": 1, "sprint": sprint, "climb": False})
                tool("step_physics", {"seconds": 1.6 if sprint else 3.5})
                tool("set_player_input", {"forward": -1, "sprint": True, "climb": False})
                tool("step_physics", {"seconds": 0.8})
            z = tool("get_player")["position"][2]
            broke = down() - before
            tool("play", {"on": False})
            report({"step": "F", "into": name, "run": sprint, "broke": broke, "z": round(z, 1)})
            tool("simulate", {"on": True})
            check((broke > 0) == (name == "front"), f"F: {'running' if sprint else 'walking'} into {name} broke {broke}")

    if "G" in sections:
        fresh()
        tool("add_scatter_layer", {"name": "kicked_wood", "spacing": 5, "density": 0.9, "seed": 3, "area": {"from": [-60, 0], "to": [60, 80]},
                                   "items": [{"shape": "cube", "scale": [0.8, 1.3], "base_color": [0.3, 0.22, 0.12], "tree": {"trunk_radius": 0.3, "height": 14}}]})
        tool("set_camera", {"position": [0, 30, -50], "look_at": [0, 0, 30]})
        for _ in range(300):
            editor.hover(10)
            sc = tool("get_scatter")
            if not sc.get("building") and sc.get("instances", 0) > 0:
                break
        tool("simulate", {"on": True})
        settle()
        editor.hover(120)

        def trees():
            return tool("get_physics").get("trees", {})

        def nearest(x, z, y, clear):
            """The nearest trunk round a place, looked for from `clear` metres out (past whoever stands there)."""
            best = None
            for n in range(72):
                a = n * math.tau / 72
                hit = tool("raycast", {"origin": [x + clear * math.sin(a), y, z + clear * math.cos(a)], "direction": [math.sin(a), 0, math.cos(a)]})
                if hit["hit"] and hit.get("surface") != "flesh" and (best is None or hit["distance"] < best["distance"]):
                    best = hit
            return best

        check(trees().get("trunks", 0) > 20, f"G: no wood to kick ({trees()})")
        small, big = giant((-20, -6), 1), giant((20, -14), 10)
        editor.hover(30)
        for who, size, at in ((small, 1, (-20, -6)), (big, 10, (20, -14))):
            for n in range(1 if size == 1 else 6):
                before = trees().get("fallen", 0)
                feet = tool("get_walker", {"id": who}).get("walker", {}).get("feet") if n else None
                here = (feet[0], feet[2]) if feet else at
                trunk = nearest(here[0], here[1], 0.3 * size, 0.6 * size)
                check(trunk is not None, f"G: no trunk near the one of {size}")
                if trunk is None:
                    break
                k = kick(who, at=trunk["point"])
                rest(8)
                fell = trees().get("fallen", 0) - before
                report({"step": "G", "size": size, "kick": n, "fell": fell, **{f: k.get(f) for f in ("hit", "held", "speed", "why")}})
                check(k["hit"], f"G: one of {size} missed a trunk ({k.get('why')})")
                check(fell == 0 and k.get("held") if size == 1 else fell >= 1, f"G: one of {size} kicking a tree felled {fell}")
        p = rest()
        report({"step": "G_wood", **{n: round(v, 2) if isinstance(v, float) else v for n, v in trees().items()}, **frame_times()})
        # (A trunk struck again at her foot's height as it tips spins at 12 rad/s and more; one her leg knocks as it falls at up to 7.)
        check(p["refused"] == 0 and trees().get("spin_peak", 0) < 10 and trees().get("falling", 0) <= 2, f"G: trees flung about, or bodies refused ({trees()})")

    if "H" in sections:
        # What a kick broke is still broken after a game is saved and loaded, and after the scene is.
        fresh()
        building("brick", 3, (0, 0))
        tool("save_world", {"folder": os.path.join(folder, "kicked_world")})
        tool("simulate", {"on": True})
        settle()
        big = giant((1.8, -5.5 - 6.2), 10)
        editor.hover(30)
        places = [(x, z) for x in range(-9, 10, 2) for z in range(-9, 10, 2)]

        def heights():
            out = []
            for x, z in places:
                hit = tool("raycast", {"origin": [x + 0.13, 200, z + 0.17], "direction": [0, -1, 0]})
                out.append(200 - hit["distance"] if hit["hit"] and hit.get("surface") != "flesh" else 0.0)
            return out

        whole = heights()
        for n in range(3):
            # (Where two walls and a floor meet: more comes down than of the middle of one wall.)
            check(kick(big, at=[2.5, 4.0, -4.0 + n])["hit"], "H: a kick missed the building")
            rest(10)
        tool("delete_entities", {"ids": [big]})  # (she is not what is measured)
        p = rest()
        broken = heights()
        went = sum(1 for a, b in zip(whole, broken) if abs(a - b) > 1.0)
        report({"step": "H_kicked", "broken_kits": p["broken_kits"], "loose": p["loose_pieces"], "rubble": p["rubble"], "places_changed": went, "highest": round(max(broken), 1)})
        check(p["broken_kits"] > 0 and went >= 3, f"H: three kicks of a giant broke little ({went} places, {p['broken_kits']} kits)")
        tool("save_game", {"slot": "kicked", "wait": True})
        # More comes down after the save: the load must bring back the save's, not this.
        tool("impact", {"point": [0, 3, 0], "radius": 30, "impulse": 3e6})
        rest(10)
        flat = heights()
        tool("load_game", {"slot": "kicked", "wait": True})
        editor.hover(120)
        settle()
        tool("step_physics", {"seconds": 0.5})
        p = tool("get_physics")
        loaded = heights()
        other = [(places[i], round(a, 1), round(b, 1)) for i, (a, b) in enumerate(zip(broken, loaded)) if abs(a - b) > 1.0]
        mended = sum(1 for a, b, c in zip(whole, broken, loaded) if abs(a - b) > 1.0 and abs(c - a) < 0.5)
        report({"step": "H_loaded", "broken_kits": p["broken_kits"], "places": len(places), "otherwise": len(other), "mended": mended,
                "flattened_between": sum(1 for a, b in zip(broken, flat) if abs(a - b) > 1.0), "which": other[:6]})
        check(p["broken_kits"] > 0, "H: nothing is broken after loading the save")
        check(mended <= 1, f"H: {mended} places a kick broke stand whole again after loading")
        check(len(other) <= 2, f"H: {len(other)} of {len(places)} places stand otherwise after loading: {other[:5]}")
        check(sum(1 for a, b in zip(broken, flat) if abs(a - b) > 1.0) >= 5, "H: the blow after the save changed little, so the load proves little")
        # And kept with the scene (a scene of its own: a loaded game's damage is not the scene's to keep).
        tool("close_game")
        fresh()
        building("brick", 3, (0, 0))
        tool("simulate", {"on": True})
        settle()
        big = giant((1.8, -5.5 - 6.2), 10)
        editor.hover(30)
        for n in range(3):
            kick(big, at=[2.5, 4.0, -4.0 + n])
            rest(10)
        tool("delete_entities", {"ids": [big]})
        rest()
        loaded = heights()
        check(sum(1 for a, b in zip(whole, loaded) if abs(a - b) > 1.0) >= 3, "H: the second three kicks broke little")
        tool("keep_damage")
        editor.hover(5)
        path = os.path.join(folder, "kicked.giantscene")
        tool("save_scene", {"path": path})
        tool("simulate", {"on": False})
        tool("new_scene", {})  # (nothing of it left in memory: what comes back comes from the file)
        check(max(heights()) < 0.5, "H: the new scene is not empty")
        tool("load_scene", {"path": path})
        settle()
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})
        again = heights()
        other = [(places[i], round(a, 1), round(b, 1)) for i, (a, b) in enumerate(zip(loaded, again)) if abs(a - b) > 1.0]
        report({"step": "H_scene", "otherwise": len(other), "broken_kits": tool("get_physics")["broken_kits"], "which": other[:6]})
        mended = sum(1 for a, b, c in zip(whole, loaded, again) if abs(a - b) > 1.0 and abs(c - a) < 0.5)
        check(mended <= 1, f"H: {mended} places a kick broke stand whole again in the loaded scene")
        check(tool("get_physics")["broken_kits"] > 0 and len(other) <= 2, f"H: {len(other)} places stand otherwise after the scene was saved and loaded: {other[:5]}")

    print("kick:", "FAILED " + "; ".join(failures) if failures else "0 failures", flush=True)
    editor.close()
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
