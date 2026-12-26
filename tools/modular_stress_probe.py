#!/usr/bin/env python3
"""Modular buildings stress probe: what is snapped together from walls, floors, windows, posts and roofs
breaks as the one building it is.

A small library of kits of 2 to 4 m, and out of it: houses with roofs, towers, open frames, terraces up a
hill, streets of them at every angle. Sections (each can be run alone: python modular_stress_probe.py exe A C):
  A  one house at a time, every way there is to take its ground storey out (charges, a sledgehammer, a lorry,
     a giant, fire, blows): what stood on it comes down, the house beside it stands, and `joins` false keeps
     each part standing by itself
  B  a town of MODULAR_LOTS buildings (default 49, some 2,500 placements): a frame at rest, one in which a building
     is joined, a blow every frame and one on all of it; stopped, it stands as it was built
  C  ROUNDS rounds (MODULAR_ROUNDS, default 10; MODULAR_SEED) of everything at random, with parts moved, deleted,
     put back and undone, kits remade and the simulation stopped and begun: nothing fails, nothing hangs in the air
  D  kept, saved and loaded: it stands as it did; blown on it falls; mended it is whole
  E  a house and a street of plain mesh files and cubes, dragged in and never made kits: make_breakable, then as A

One JSON object a step is printed; a failed check makes the exit code 1.
    python modular_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import json
import math
import os
import random
import sys
import tempfile
import time

from gate_common import Editor
from gate_person import write_person
from giant_hits_stress_probe import rss_mb
from precut_stress_probe import grid_box, plain_glb

ROUNDS = int(os.environ.get("MODULAR_ROUNDS", "10"))
SEED = int(os.environ.get("MODULAR_SEED", "1"))
LOTS = int(os.environ.get("MODULAR_LOTS", "49"))
STOREY = 3.2
LOT = 15.0


def piece(at, size, surface, **more):
    return {"shape": "cube", "position": [round(v, 3) for v in at], "scale": [round(v, 3) for v in size], "surface": surface, **more}


def library():
    """Each part stands on its own origin; walls run along x."""
    def wall(surface, thick=0.2, hole=None):
        out = []
        for y in range(3):
            for x in range(4):
                if hole and hole(x, y):
                    continue
                out.append(piece((x - 1.5, y + 0.5, 0), (1, 1, thick), surface))
        return out

    def window(x, y):
        return y == 1 and x in (1, 2)

    parts = {}
    for name in ("brick", "concrete", "wood"):
        parts[f"wall_{name}"] = wall(name)
        parts[f"window_{name}"] = wall(name, hole=window) + [piece((x - 1.5, 1.5, 0), (1, 1, 0.02), "glass") for x in (1, 2)]
        parts[f"door_{name}"] = wall(name, hole=lambda x, y: y < 2 and x == 1)
    parts["floor"] = [piece((x - 1.5, 0.1, z - 1.5), (1, 0.2, 1), "concrete") for x in range(4) for z in range(4)]
    parts["boards"] = [piece((0, 0.1, z * 0.5 - 1.75), (4, 0.2, 0.5), "wood") for z in range(8)]
    parts["post"] = [piece((0, 0.75 + 1.5 * y, 0), (0.4, 1.5, 0.4), "concrete") for y in range(2)]
    parts["post_steel"] = [piece((0, 1.5, 0), (0.3, 3, 0.3), "metal")]
    parts["roof"] = [piece((x - 1.5, 0.3 - 0.45 * z + 0.45, z * 0.95 + 0.5), (1, 0.12, 1.06), "wood", rotation={"pitch": 25}) for x in range(4) for z in range(2)]
    parts["gable"] = [piece((x - 1.5, 0.25, 0), (1, 0.5, 0.2), "brick") for x in range(4)]
    return parts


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
    sections = set("".join(letters).upper()) or set("ABCDE")
    folder = tempfile.mkdtemp(prefix="giant_modular_")
    editor = Editor(sys.argv[1], options, "modular_stress_probe", timeout=3600, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []
    rng = random.Random(SEED)
    person = os.path.join(folder, "person.glb")
    write_person(person, detail=0.3)

    def report(row):
        print("modular:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("modular: CHECK FAILED", what, flush=True)

    def height(x, z):
        hit = tool("raycast", {"origin": [x, 200, z], "direction": [0, -1, 0]})
        return 200 - hit["distance"] if hit["hit"] else 0.0

    def settle():
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return
        check(False, "bodies still waiting to be made")

    def play(seconds):
        while seconds > 0:
            tool("step_physics", {"seconds": min(seconds, 1)})
            seconds -= 1

    def rest(limit=40):
        for _ in range(limit):
            tool("step_physics", {"seconds": 1})
            p = tool("get_physics")
            if p["active"] <= 3 and p["straining"] == 0 and p["rubble_flying"] == 0:
                break
        return p

    kits = library()

    def make_kits(**more):
        for name, pieces in kits.items():
            made = tool("create_kit", {"name": name, "breakable": True, "pieces": pieces, "replace": True})
            if more:
                tool("set_kit_breakable", {"name": name, "breakable": True, **more})
            check(not made.get("problems"), f"{name}: {made.get('problems')}")

    def fresh():
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_terrain", {"from": [-512, -512], "to": [512, 512], "samples": 64})
        make_kits()

    def layout(kind, storeys, rnd):
        """What a building is of: (kit, x, y, z, turned about y in degrees, storey)."""
        out = []
        if kind == "frame":
            for s in range(storeys):
                y = s * STOREY
                for x in (-3.8, 0, 3.8):
                    for z in (-3.8, 0, 3.8):
                        out.append((rnd.choice(("post", "post_steel")) if s else "post", x, y, z, 0, s))
                out += [("floor", x, y + 3, z, 0, s) for x in (-2, 2) for z in (-2, 2)]
            return out
        for s in range(storeys):
            y = s * STOREY
            for u in (-2, 2):
                for x, z, turn in ((u, 3.9, 0), (u, -3.9, 180), (3.9, u, 90), (-3.9, u, 270)):
                    form = "door" if s == 0 and u < 0 and turn == 0 else rnd.choice(("wall", "window", "window"))
                    out.append((f"{form}_{kind}", x, y, z, turn, s))
            out += [("boards" if kind == "wood" else "floor", x, y + 3, z, 0, s) for x in (-2, 2) for z in (-2, 2)]
        if storeys <= 3:
            y = storeys * STOREY + (0.2 if kind == "brick" else 0)  # (some roofs set a little over the walls, by eye)
            out += [("roof", x, y, z, turn, storeys) for x in (-2, 2) for z, turn in ((0.3, 0), (-0.3, 180))]
        return out

    def raise_building(kind, storeys, at, turned=0.0, rnd=None):
        """The placements, storey by storey."""
        c, s = math.cos(math.radians(turned)), math.sin(math.radians(turned))
        parts = layout(kind, storeys, rnd or rng)
        made = tool("create_entities", {"entities": [
            {"kit": kit, "position": [at[0] + c * x + s * z, at[1] + y, at[2] - s * x + c * z], "rotation": {"yaw": (turn + turned) % 360}}
            for kit, x, y, z, turn, _ in parts]})["ids"]
        ids = {}
        for id_, part in zip(made, parts):
            ids.setdefault(part[5], []).append(id_)
        return ids

    def look(at, spots=((0.3, 0.3), (2.6, 1.2), (-1.2, 2.4), (-2.6, -2.3), (1.4, -2.7))):
        return [height(at[0] + dx, at[2] + dz) - at[1] for dx, dz in spots]

    if "A" in sections:
        def charges(at):
            for x in (-3.4, 0, 3.4):
                for z in (-3.4, 0, 3.4):
                    tool("plant_explosive", {"position": [at[0] + x, 1.4, at[2] + z], "kilograms": 2})
            tool("detonate")

        def sledge(at):
            for _ in range(6):
                for k in range(48):
                    a = 2 * math.pi * k / 48
                    for y in (0.5, 1.5, 2.5):
                        tool("swing", {"origin": [at[0] + 7 * math.cos(a), y, at[2] + 7 * math.sin(a)], "direction": [-math.cos(a), 0, -math.sin(a)], "impulse": 3000, "reach": 6})
                tool("step_physics", {"seconds": 0.5})

        def lorry(at):
            for z in (-3.2, 0.5, 3.2):
                # (Through the ground storey and on; a box has no wheels: high enough to clear the edge of the floor.)
                it = tool("create_entity", {"shape": "cube", "scale": [9, 2.6, 2.5], "position": [at[0] - 16, 2.1, at[2] + z], "body": "dynamic", "mass": 30000})["id"]
                tool("step_physics", {"seconds": 0.05})
                tool("swing", {"origin": [at[0] - 21.5, 1.3, at[2] + z], "direction": [1, 0, 0], "impulse": 30000 * 30})
                play(3)
                tool("delete_entities", {"ids": [it]})

        def giant(at):
            it = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [at[0], 0, at[2] - 40], "body": "none"})["id"]
            tool("grow", {"id": it, "size": 20, "seconds": 0})
            tool("walk_to", {"id": it, "to": [at[0], 0, at[2] + 40], "speed": 1.4})
            # (Frame by frame: in one long frame she would be past a wall between two looks at it.)
            for _ in range(14 * 60):
                tool("step_physics", {"seconds": 1 / 60})
            tool("delete_entities", {"ids": [it]})

        def blow(at):
            tool("impact", {"point": [at[0], 1.4, at[2]], "radius": 5.8, "impulse": 3e6})

        def fire(at):
            tool("ignite", {"position": [at[0], 1.0, at[2]], "radius": 5})
            play(75)

        ways = (("charges", charges), ("sledge", sledge), ("lorry", lorry), ("giant", giant), ("blow", blow), ("fire", fire))
        for name, way in ways:
            for kind, storeys in ((("wood", 2),) if name == "fire" else (("brick", 3), ("concrete", 5), ("wood", 2), ("frame", 4))):
                fresh()
                for turned in ((0,) if name != "blow" else (0, 33)):
                    at, beside = (60 * (turned > 0), 0, 0), (60 * (turned > 0), 0, 14)
                    one = raise_building(kind, storeys, at, turned, random.Random(5))
                    raise_building(kind, storeys, beside, turned, random.Random(6))
                    tool("simulate", {"on": True})
                    settle()
                    play(1)
                    before, near = look(at), look(beside)
                    check(tool("get_physics")["joined"] == 0 or turned, f"A {name} {kind}: joined before anything struck it")
                    way(at)
                    p = rest()
                    after, near_after = look(at), look(beside)
                    report({"step": "A", "way": name, "of": kind, "turned": turned, "joined": p["joined"], "stood": round(max(before), 1), "stands": round(max(after), 1),
                            "beside": [round(max(near), 1), round(max(near_after), 1)], "loose": p["loose_pieces"], "rubble": p["rubble"]})
                    check(max(before) > storeys * STOREY - 0.5, f"A {kind}: not built")
                    check(p["refused"] == 0, f"A {name} {kind}: {p['refused']} refused")
                    # (She walks through the middle: a corner may stand on its own walls. Half of it is down.)
                    high = sorted(after)[len(after) // 2] if name == "giant" else max(after)
                    # (Three holes from front to back: about one brick house in five stands on its side walls.)
                    through = name == "lorry" and kind == "brick" and p["loose_pieces"] > 40
                    check(high < max(before) - 2.0 or through, f"A {name} {kind} {turned}: stands {high:.1f} m of {max(before):.1f} with its ground storey out")
                    if name in ("charges", "blow", "sledge", "lorry"):
                        check(max(near_after) > max(near) - 1.0, f"A {name} {kind} {turned}: the house beside came down too ({max(near):.1f} to {max(near_after):.1f} m)")
        # One not to be joined.
        fresh()
        make_kits(joins=False)
        raise_building("brick", 3, (0, 0, 0), 0, random.Random(5))
        tool("simulate", {"on": True})
        settle()
        before = look((0, 0, 0))
        blow((0, 0, 0))
        rest()
        after = look((0, 0, 0))
        check(max(after) > max(before) - 0.5, f"A joins false: came down, {max(before):.1f} to {max(after):.1f} m")

    side = math.ceil(math.sqrt(LOTS))
    lots = [(LOT * (i % side - (side - 1) / 2), 0, LOT * (i // side - (side - 1) / 2)) for i in range(LOTS)]
    kinds = ("brick", "concrete", "wood", "frame", "concrete", "brick")
    town = {}
    touched = set()  # lots whose parts were moved or taken: those may stand on nothing, as when any building is edited

    def build(k):
        rnd = random.Random(1000 + k)
        kind = kinds[k % len(kinds)]
        town[k] = raise_building(kind, {"brick": 3, "concrete": 6, "wood": 2, "frame": 4}[kind], lots[k], rnd.choice((0, 0, 90, 12, 45)), rnd)
        touched.discard(k)

    def build_town():
        fresh()
        for k in range(LOTS):
            build(k)
        tool("set_camera", {"position": [-60, 30, -90], "look_at": [0, 5, 0]})
        tool("simulate", {"on": True})
        settle()

    def steps(n):
        took, inner = [], 0.0
        for _ in range(n):
            t = time.time()
            p = tool("step_physics", {"seconds": 1 / 60})
            took.append(1000 * (time.time() - t))
            inner = max(inner, p["last_step_ms"])
        took.sort()
        return round(took[len(took) // 2], 1), round(took[-1], 1), round(inner, 1)

    if "B" in sections:
        build_town()
        placed = sum(len(ids) for t in town.values() for ids in t.values())
        built = [look(at) for at in lots]
        still = steps(60)
        report({"step": "B_at_rest", "placed": placed, "frame_ms": still, "rss_mb": rss_mb(editor.process.pid)})
        x, _, z = lots[LOTS // 2]
        t = time.time()
        tool("impact", {"point": [x + 3.9, 1, z], "radius": 0.8, "impulse": 9000})
        first = 1000 * (time.time() - t)
        one = steps(60)
        p = tool("get_physics")
        report({"step": "B_one_struck", "blow_ms": round(first, 1), "frame_ms": one, "joined": p["joined"]})
        check(p["joined"] > 1, f"B: struck, {p['joined']} placements joined")
        check(one[0] < 1.5 * still[0] + 2, f"B: one building broken, a frame {one[0]} ms, {still[0]} at rest before")
        check(first - still[0] < 50, f"B: the blow that joins a building took {first:.0f} ms, a frame at rest {still[0]}")
        # Every frame one more blow, all over town.
        took = []
        for _ in range(120):
            x, _, z = rng.choice(lots)
            t = time.time()
            tool("impact", {"point": [x + rng.uniform(-4, 4), rng.uniform(0.5, 9), z + rng.uniform(-4, 4)], "radius": 0.8, "impulse": 9000})
            tool("step_physics", {"seconds": 1 / 60})
            took.append(1000 * (time.time() - t))
        took.sort()
        report({"step": "B_a_blow_a_frame", "middle_ms": round(took[60], 1), "worst_ms": round(took[-1], 1), "joined": tool("get_physics")["joined"]})
        t = time.time()
        tool("impact", {"point": [0, 0, 0], "radius": 200, "impulse": 9e6})
        all_ = 1000 * (time.time() - t)
        frames = steps(240)
        p = rest(60)
        stands = max(max(look(at)) for at in lots)
        report({"step": "B_all_struck", "blow_ms": round(all_, 1), "frame_ms": frames, "joined": p["joined"], "stands": round(stands, 1), "loose": p["loose_pieces"],
                "rubble": p["rubble"], "active": p["active"], "rss_mb": rss_mb(editor.process.pid)})
        check(stands < 8, f"B: something stands {stands:.1f} m after a blow over all of it")
        t = time.time()
        tool("simulate", {"on": False})
        editor.hover(2)
        report({"step": "B_mended", "ms": round(1000 * (time.time() - t), 1)})
        p = tool("get_physics")
        check(p["joined"] == 0 and p["broken_kits"] == 0 and p["loose_pieces"] == 0, f"B: not mended: {p['joined']} joined")
        tool("simulate", {"on": True})
        settle()
        otherwise = [k for k, at in enumerate(lots) if any(abs(a - b) > 0.05 for a, b in zip(built[k], look(at)))]
        check(not otherwise, f"B: mended, not as built: lots {otherwise}")

    def hanging():
        """Lots where something stands over an empty ground storey."""
        out = []
        for k, at in enumerate(lots):
            if k in touched or k not in town:
                continue
            high = look(at)
            if max(high) < 2 * STOREY:
                continue
            # Rays through the ground storey, low, every 30 cm (a post is 40), both ways: something must carry it, more
            # than one brick met by one ray.
            met = 0
            for u in range(-15, 16):
                for origin, way in (([at[0] - 7, 1.2, at[2] + u * 0.3], [1, 0, 0]), ([at[0] + u * 0.3, 1.2, at[2] - 7], [0, 0, 1])):
                    met += tool("raycast", {"origin": origin, "direction": way, "max_distance": 14})["hit"]
            if met < 3:
                out.append((k, round(max(high), 1)))
        return out

    if "C" in sections or "D" in sections:
        build_town()
        counts = {}
        giants = []

        def spot(low=0.3, high=8.0):
            x, _, z = rng.choice(lots)
            return [x + rng.uniform(-4.5, 4.5), rng.uniform(low, high), z + rng.uniform(-4.5, 4.5)]

        def some_part():
            k = rng.choice([k for k in town if town[k]])
            s = rng.choice(list(town[k]))
            touched.add(k)
            return k, s, rng.randrange(len(town[k][s]))

        def act():
            what = rng.choice(("charges", "charges", "swings", "swings", "bullets", "blow", "blow", "fire", "giant", "level", "move", "move", "delete",
                               "delete_undo", "rebuild", "raze", "add", "kit", "paint", "keep", "stop"))
            if what in ("stop", "kit", "keep") and rng.random() < 0.6:
                return
            counts[what] = counts.get(what, 0) + 1
            if what == "charges":
                for _ in range(rng.randint(1, 6)):
                    tool("plant_explosive", {"position": spot(0.3, 4), "kilograms": rng.choice((0.5, 2, 10, 40))})
                tool("detonate")
            elif what == "swings":
                x, _, z = rng.choice(lots)
                for _ in range(16):
                    a = rng.uniform(0, 2 * math.pi)
                    tool("swing", {"origin": [x + 6 * math.cos(a), 1.2, z + 6 * math.sin(a)], "direction": [-math.cos(a), 0, -math.sin(a)], "impulse": rng.choice((400, 3000)), "reach": 6})
            elif what == "bullets":
                at = spot()
                for _ in range(40):
                    tool("fire", {"origin": [at[0] - 20, at[1], at[2] - 20], "direction": [1, rng.uniform(-0.1, 0.1), 1 + rng.uniform(-0.1, 0.1)]})
            elif what == "blow":
                tool("impact", {"point": spot(0, 12), "radius": rng.choice((1, 3, 12)), "impulse": rng.choice((3000, 60000, 5e6))})
            elif what == "fire":
                try:
                    tool("ignite", {"position": spot(0.5, 5), "radius": 4})
                except RuntimeError:  # (nothing there that burns)
                    pass
            elif what == "giant":
                x = rng.choice(lots)[0] + 3
                size = rng.choice((5, 12, 30))
                far = LOT * side / 2 + 20
                id_ = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [x, 0, -far - size], "body": "none"})["id"]
                tool("grow", {"id": id_, "size": size, "seconds": 0})
                tool("walk_to", {"id": id_, "to": [x, 0, far + 30], "speed": 1.4})
                giants.append(id_)
                if len(giants) > 2:
                    tool("delete_entities", {"ids": [giants.pop(0)]})
            elif what == "level":
                tool("set_destruction_quality", {"level": rng.choice(("low", "medium", "high", "ultra", "auto"))})
            elif what == "move":
                k, s, i = some_part()
                e = tool("get_entity", {"id": town[k][s][i]})
                at = e["position"]
                far = rng.choice((0.005, 0.5, 30))
                tool("set_entity", {"id": town[k][s][i], "position": [at[0] + rng.uniform(-far, far), at[1], at[2] + rng.uniform(-far, far)]})
            elif what == "delete":
                k, s, i = some_part()
                tool("delete_entities", {"ids": [town[k][s].pop(i)]})
                if not town[k][s]:
                    del town[k][s]
            elif what == "delete_undo":
                k, s, i = some_part()
                tool("delete_entities", {"ids": [town[k][s][i]]})
                if rng.random() < 0.5:
                    tool("step_physics", {"seconds": 0.2})
                tool("undo")
            elif what in ("raze", "rebuild"):
                k = rng.choice(list(town))
                tool("delete_entities", {"ids": [i for ids in town.pop(k).values() for i in ids]})
                if what == "rebuild":
                    build(k)
            elif what == "add":
                x, y, z = spot(0, 0)
                k = min(range(LOTS), key=lambda n: abs(lots[n][0] - x) + abs(lots[n][2] - z))
                touched.add(k)
                if k in town:
                    id_ = tool("create_entity", {"kit": rng.choice(list(kits)), "position": [x, STOREY * rng.randint(0, 3), z], "rotation": {"yaw": rng.choice((0, 90, 30))}})["id"]
                    town[k].setdefault(0, []).append(id_)
            elif what == "kit":
                name = rng.choice(list(kits))
                form = rng.choice(("breakable", "joins", "remade"))
                if form == "remade":
                    tool("create_kit", {"name": name, "breakable": True, "pieces": kits[name], "replace": True})
                else:
                    tool("set_kit_breakable", {"name": name, "breakable": form != "breakable", "joins": form != "joins"})
                    tool("step_physics", {"seconds": 0.1})
                    tool("set_kit_breakable", {"name": name, "breakable": True, "joins": True})
            elif what == "paint":
                k = rng.choice(list(town))
                s = rng.choice(list(town[k]))
                tool("set_entity", {"id": rng.choice(town[k][s]), "base_color": [rng.random(), rng.random(), rng.random()]})
            elif what == "keep":
                tool("keep_damage")
            elif what == "stop":
                tool("simulate", {"on": False})
                editor.hover(2)
                p = tool("get_physics")
                check(p["joined"] == 0, f"C: {p['joined']} joined with nothing simulated")
                tool("simulate", {"on": True})

        worst = 0.0
        for r in range(ROUNDS if "C" in sections else 3):
            took = []
            for _ in range(rng.randint(4, 8)):
                act()
                for _ in range(rng.randint(3, 15)):
                    t = time.time()
                    p = tool("step_physics", {"seconds": 1 / 60})
                    took.append(1000 * (time.time() - t))
                    worst = max(worst, p["last_step_ms"])
            tool("step_physics", {"seconds": 1})
            p = tool("get_physics")
            check(p["refused"] == 0, f"C{r}: {p['refused']} bodies refused")
            took.sort()
            report({"step": f"C{r}", "joined": p["joined"], "broken": p["broken_kits"], "loose": p["loose_pieces"], "rubble": p["rubble"], "straining": p["straining"],
                    "active": p["active"], "frame_middle_ms": round(took[len(took) // 2], 1), "frame_worst_ms": round(took[-1], 1), "physics_worst_ms": round(worst, 1),
                    "rss_mb": rss_mb(editor.process.pid)})
        if giants:
            tool("delete_entities", {"ids": giants})
        tool("extinguish")
        p = rest(60)
        left = hanging()
        report({"step": "C_at_rest", "did": counts, "active": p["active"], "straining": p["straining"], "looked_at": LOTS - len(touched), "hanging": left})
        check("C" not in sections or LOTS - len(touched) > 0, "C: every lot was touched by hand: none looked at (fewer rounds, or more lots)")
        check(not left, f"C: standing on nothing: {left}")
        check(p["active"] <= 20 and p["straining"] == 0, f"C: never at rest: {p['active']} moving, {p['straining']} straining")

    if "D" in sections:
        before = [look(at) for at in lots]
        tool("keep_damage")
        editor.hover(5)
        path = os.path.join(folder, "wrecked.giantscene")
        tool("save_scene", {"path": path})
        tool("load_scene", {"path": path})
        settle()
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})
        after = [look(at) for at in lots]
        pairs = [(k, round(a, 1), round(b, 1)) for k in range(LOTS) for a, b in zip(before[k], after[k])]
        other = [q for q in pairs if abs(q[1] - q[2]) > 1.0]
        lower = [q for q in other if q[2] < q[1]]
        report({"step": "D_loaded", "looks": len(pairs), "otherwise": len(other), "lower": len(lower), "which": other[:6]})
        check(len(lower) <= len(pairs) // 40 and len(other) <= len(pairs) // 8, f"D: {len(other)} of {len(pairs)} places stand otherwise after loading, {len(lower)} lower: {lower[:5]}")
        tool("impact", {"point": [0, 0, 0], "radius": 200, "impulse": 9e6})
        rest(60)
        stands = max(max(look(at)) for at in lots)
        report({"step": "D_struck", "stands": round(stands, 1)})
        check(stands < 9, f"D: something stands {stands:.1f} m after a blow over all of it")
        tool("clear_damage")
        tool("simulate", {"on": False})
        settle()
        p = tool("get_physics")
        check(p["joined"] == 0 and p["broken_kits"] == 0 and p["loose_pieces"] == 0 and p["rubble"] == 0, f"D: not mended: {p['broken_kits']} still broken")

    if "E" in sections:
        fresh()
        files = {}
        for name, look_, boxes in (("SM_Wall", "M_RedBrick", [((-2, 0, -0.1), (2, 3, 0.1))]),
                                   # (Round its window: under, over and beside it.)
                                   ("SM_WallWindow", "M_RedBrick", [((-2, 0, -0.1), (2, 1, 0.1)), ((-2, 2, -0.1), (2, 3, 0.1)), ((-2, 1, -0.1), (-1, 2, 0.1)), ((1, 1, -0.1), (2, 2, 0.1))]),
                                   ("SM_Floor", "M_Concrete", [((-2, 0, -2), (2, 0.2, 2))])):
            files[name] = os.path.join(folder, name + ".glb")
            with open(files[name], "wb") as f:
                pos, tris = [], []
                for lo, hi in boxes:
                    p, t = grid_box(lo, hi, 4)
                    tris += [tuple(i + len(pos) for i in q) for q in t]
                    pos += p
                f.write(plain_glb([(look_, pos, tris)], name))
        entities = []
        homes = [(x, 0, z) for x in (-30, -10, 10, 30) for z in (-20, 0, 20)]
        for hx, _, hz in homes:
            for s in range(3):
                y = s * STOREY
                for u in (-2, 2):
                    for x, z, turn in ((u, 3.9, 0), (u, -3.9, 180), (3.9, u, 90), (-3.9, u, 270)):
                        entities.append({"mesh": files["SM_WallWindow" if u > 0 else "SM_Wall"], "position": [hx + x, y, hz + z], "rotation": {"yaw": turn}})
                if hx < 0:
                    entities += [{"mesh": files["SM_Floor"], "position": [hx + x, y + 3, hz + z]} for x in (-2, 2) for z in (-2, 2)]
                else:
                    entities += [{"shape": "cube", "scale": [4, 0.2, 4], "surface": "concrete", "position": [hx + x, y + 3.1, hz + z]} for x in (-2, 2) for z in (-2, 2)]
        tool("create_entities", {"entities": entities})
        t = time.time()
        made = tool("make_breakable", {"all": True})
        report({"step": "E_made", "seconds": round(time.time() - t, 1), "made": made["made"], "kits": made["kits"], "skipped": made["skipped"], "problems": made["problems"][:4]})
        check(made["made"] == len(entities) and made["left"] == 0, f"E: {made['made']} of {len(entities)} made breakable")
        tool("simulate", {"on": True})
        settle()
        before = [max(look(at)) for at in homes]
        check(min(before) > 9, f"E: not built: {before}")
        for at in homes[::2]:
            tool("impact", {"point": [at[0], 1.4, at[2]], "radius": 5.6, "impulse": 3e6})
        p = rest(60)
        after = [max(look(at)) for at in homes]
        report({"step": "E_struck", "stands": [round(a, 1) for a in after], "joined": p["joined"], "loose": p["loose_pieces"], "rubble": p["rubble"]})
        check(max(after[::2]) < 7, f"E: stands with its ground storey out: {after}")
        check(min(after[1::2]) > 9, f"E: a house not struck came down: {after}")
        tool("simulate", {"on": False})
        for _ in range(1):
            tool("undo")
        kinds_ = {e.get("shape") for e in tool("list_entities", {})["entities"]}
        check("kit" not in kinds_, f"E: undone, still kits: {kinds_}")

    editor.close()
    print(f"modular: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
