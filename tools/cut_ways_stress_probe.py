#!/usr/bin/env python3
"""Cut ways stress probe: copies of one part do not all break alike, and each breaks the same way every time.

  A  a row of one wall, of one slab, of one window and of one mirror: each struck the same blow at the same place.
     Several different holes come of it; struck again after stopping, after saving and loading, each the same as before.
     With `cut_ways` 1 they all break alike
  B  what it costs: the same town of plain files made breakable with one way and with the ways it gets by itself:
     time to cut, memory, a frame at rest and one of a big blow, the saved file's size
  C  rounds at random in a town of parts of many ways (CUT_WAYS_ROUNDS, default 8; CUT_WAYS_SEED): blows, charges, copies,
     deletions, undo, the simulation stopped and begun, a part cut in more or fewer ways, saved and loaded wrecked:
     nothing fails, and it stands after loading as it stood before
  D  a building set of CUT_WAYS_SET (default 30) wall files of 5,000 triangles each (CUT_WAYS_GRID: 65 for 50,000), no two alike, read and cut in the
     background as the editor does: a tall house of them and a row of one wall. How long it takes, its longest frame and
     its memory; each file in two ways at least; the row struck alike breaks in different holes, never three in a row
     the same; light blows on lower houses' walls leave their roofs; the house blown open; the frames timed all the while (CUT_WAYS_PICTURES=1: pictures too)

One JSON object a step is printed; a failed check makes the exit code 1.
    python cut_ways_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""

import collections
import json
import os
import random
import sys
import tempfile
import time

from gate_common import Editor, frame_stats
from giant_hits_stress_probe import rss_mb
from precut_stress_probe import grid_box, plain_glb

ROUNDS = int(os.environ.get("CUT_WAYS_ROUNDS", "8"))
SEED = int(os.environ.get("CUT_WAYS_SEED", "1"))
GRID = int(os.environ.get("CUT_WAYS_GRID", "20"))  # quads along each side of a face of D's walls
BLOW = float(os.environ.get("CUT_WAYS_BLOW", "3000"))  # at D's lone walls of a dozen pieces, in N s (30,000, a car at 70 km/h, fells them whole)
STOREY = 3.2
FRAME = 1 / 60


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
    sections = set("".join(letters).upper()) or set("ABCD")
    folder = tempfile.mkdtemp(prefix="giant_cut_ways_")
    editor = Editor(sys.argv[1], options, "cut_ways_stress_probe", timeout=3600, cwd=os.path.dirname(os.path.abspath(__file__)))
    tool = editor.tool
    failures = []
    rng = random.Random(SEED)

    def report(row):
        print("cut ways:", json.dumps(row), flush=True)

    def check(good, what):
        if not good:
            failures.append(what)
            print("cut ways: CHECK FAILED", what, flush=True)

    def settle():
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                return
        check(False, "bodies still waiting to be made")

    def rest(limit=30):
        for _ in range(limit):
            tool("step_physics", {"seconds": 1})
            p = tool("get_physics")
            if p["active"] <= 3 and p["straining"] == 0 and p["rubble_flying"] == 0:
                break
        return p

    def fresh():
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_terrain", {"from": [-256, -256], "to": [256, 256], "samples": 64})

    def pieces_down(path):
        """Of a scene saved with its damage: each placement's pieces that are down."""
        with open(path, encoding="utf-8") as f:
            kept = json.load(f)
        down = {}

        def walk(node):
            if isinstance(node, dict):
                if "entity" in node and "kit" in node and "pieces" in node:
                    down[node["entity"]] = frozenset(p["piece"] for p in node["pieces"])
                for v in node.values():
                    walk(v)
            elif isinstance(node, list):
                for v in node:
                    walk(v)
        walk(kept)
        return down

    files, others = {}, {}
    for name, look, boxes in (("SM_Wall", "M_RedBrick", [((-2, 0, -0.1), (2, 3, 0.1))]),
                              ("SM_WallWindow", "M_RedBrick", [((-2, 0, -0.1), (2, 1, 0.1)), ((-2, 2, -0.1), (2, 3, 0.1)), ((-2, 1, -0.1), (-1, 2, 0.1)), ((1, 1, -0.1), (2, 2, 0.1))]),
                              ("SM_Panel", "M_Concrete", [((-2, 0, -0.1), (2, 3, 0.1))]),
                              ("SM_Floor", "M_Concrete", [((-2, 0, -2), (2, 0.2, 2))])):
        files[name] = os.path.join(folder, name + ".glb")
        with open(files[name], "wb") as f:
            pos, tris = [], []
            for lo, hi in boxes:
                p, t = grid_box(lo, hi, 4)
                tris += [tuple(i + len(pos) for i in q) for q in t]
                pos += p
            f.write(plain_glb([(look, pos, tris)], name))
        others[name] = os.path.join(folder, "Other_" + name + ".glb") # (as good as the same, and cut by itself)
        with open(others[name], "wb") as f:
            f.write(plain_glb([(look, [[1.0001 * c for c in p] for p in pos], tris)], name))

    if "A" in sections:
        rows = {"wall": {"mesh": files["SM_Wall"]}, "panel": {"mesh": files["SM_Panel"]},
                "blocks": {"shape": "cube", "scale": [4, 3, 0.2], "surface": "concrete"},
                "mirror": {"shape": "cube", "scale": [4, 3, 0.04], "surface": "glass", "mirror": {"on": True}}}
        row_of = 14
        made_ids = []
        impulse = {"wall": 30000, "panel": 3000, "blocks": 3000, "mirror": 30}

        def build(**how):
            fresh()
            entities = []
            for r, look in enumerate(rows.values()):
                for i in range(row_of):
                    entities.append({**look, "position": [(i - row_of / 2) * 9, 1.5 if look.get("shape") else 0, r * 12 - 20]})
            made_ids[:] = tool("create_entities", {"entities": entities})["ids"]
            return tool("make_breakable", {"all": True, **how})

        def struck(whole):
            """Of the scene saved in `whole`, every part struck alike: which of its pieces are down, by row."""
            tool("load_scene", {"path": whole})
            tool("simulate", {"on": True})
            settle()
            for r, name in enumerate(rows):
                for i in range(row_of):
                    tool("impact", {"point": [(i - row_of / 2) * 9 + 0.4, 1.6, r * 12 - 20], "radius": 0.7, "impulse": impulse[name]})
            tool("step_physics", {"seconds": 1.5})
            tool("keep_damage")
            path = os.path.join(folder, "struck.giantscene")
            tool("save_scene", {"path": path})
            tool("simulate", {"on": False})
            down = pieces_down(path)
            return {name: [down.get(id_, frozenset()) for id_ in made_ids[r * row_of:(r + 1) * row_of]] for r, name in enumerate(rows)}

        def whole(name):
            path = os.path.join(folder, name + ".giantscene")
            tool("save_scene", {"path": path})
            return path

        def off(a, b):
            """The most pieces of one part that fell in one and not in the other."""
            return {n: max(len(x ^ y) for x, y in zip(a[n], b[n])) for n in a}

        made = build()
        check(all(k["cuts"] > 1 for k in made["kits"]) and not made["problems"], f"A: {made['kits']} {made['problems']}")
        ways = whole("ways")
        first = struck(ways)
        kinds = {name: len(set(m)) for name, m in first.items()}
        report({"step": "A_struck", "kits": made["kits"], "different_holes": kinds, "pieces_down": {n: round(sum(map(len, m)) / len(m), 1) for n, m in first.items()}})
        for name, m in first.items():
            check(all(m), f"A: {sum(not q for q in m)} of {name} lost nothing")
            common = collections.Counter(m).most_common(1)[0][1]
            check(len(set(m)) >= 2 and common <= 0.7 * row_of, f"A: {common} of {row_of} of {name} break alike")
        again = off(first, struck(ways))
        report({"step": "A_again", "pieces_otherwise": again})
        check(max(again.values()) <= 3, f"A: loaded and struck again it breaks otherwise: {again}")
        made = build(cut_ways=1)
        alike = struck(whole("one"))
        worst = {n: max(len(m[0] ^ x) for x in m) for n, m in alike.items()}
        report({"step": "A_one_way", "kits": made["kits"], "pieces_otherwise": worst})
        check(max(worst.values()) <= 3, f"A: cut one way, parts still break differently: {worst}")

    def town(across, storeys=3, files=files):
        homes = [((i - (across - 1) / 2) * 16, (k - (across - 1) / 2) * 16) for i in range(across) for k in range(across)]
        entities = []
        for hx, hz in homes:
            wall = rng.choice(("SM_Wall", "SM_Panel"))
            for s in range(storeys):
                y = s * STOREY
                for u in (-2, 2):
                    for x, z, turn in ((u, 3.9, 0), (u, -3.9, 180), (3.9, u, 90), (-3.9, u, 270)):
                        entities.append({"mesh": files["SM_WallWindow" if rng.random() < 0.4 else wall], "position": [hx + x, y, hz + z], "rotation": {"yaw": turn}})
                if hx < 0:
                    entities += [{"mesh": files["SM_Floor"], "position": [hx + x, y + 3, hz + z]} for x in (-2, 2) for z in (-2, 2)]
                else:
                    entities += [{"shape": "cube", "scale": [4, 0.2, 4], "surface": "concrete", "position": [hx + x, y + 3.1, hz + z]} for x in (-2, 2) for z in (-2, 2)]
        tool("create_entities", {"entities": entities})
        return homes, len(entities)

    def top(at):
        hits = [tool("raycast", {"origin": [at[0] + dx, 100, at[1] + dz], "direction": [0, -1, 0]}) for dx, dz in ((0.3, 0.3), (2.6, 1.2), (-1.2, 2.4), (-2.6, -2.3), (1.4, -2.7))]
        return [100 - h["distance"] if h["hit"] else 0.0 for h in hits]

    if "B" in sections:
        costs = {}
        for ways in (1, 0):
            rng.seed(SEED)
            fresh()
            editor.hover(10)
            _, parts = town(8, files=others if ways else files)
            before = rss_mb(editor.process.pid)
            t = time.time()
            made = tool("make_breakable", {"all": True, "surface": "brick", **({"cut_ways": 1} if ways else {})})
            cut_s = time.time() - t
            tool("simulate", {"on": True})
            settle()
            path = os.path.join(folder, f"town{ways}.giantscene")
            tool("save_scene", {"path": path})
            still, blow = [], []
            for _ in range(40):
                t = time.time()
                tool("step_physics", {"seconds": FRAME})
                still.append(1000 * (time.time() - t))
            tool("impact", {"point": [0, 1.5, 0], "radius": 30, "impulse": 3e6})
            for _ in range(60):
                t = time.time()
                tool("step_physics", {"seconds": FRAME})
                blow.append(1000 * (time.time() - t))
            p = tool("get_physics")
            costs[ways] = {"parts": parts, "kits": made["kits"], "cut_s": round(cut_s, 2), "memory_mb": rss_mb(editor.process.pid) - before, "file_mb": round(os.path.getsize(path) / 1e6, 2),
                           "still_ms": round(sorted(still)[20], 2), "blow_middle_ms": round(sorted(blow)[30], 1), "blow_worst_ms": round(max(blow), 1), "loose": p["loose_pieces"], "rubble": p["rubble"]}
            report({"step": "B_one_way" if ways else "B_by_itself", **costs[ways]})
        one, more = costs[1], costs[0]
        check(more["cut_s"] < 6 * one["cut_s"] + 1, f"B: cutting took {more['cut_s']} s against {one['cut_s']}")
        check(more["memory_mb"] < one["memory_mb"] + 300, f"B: {more['memory_mb']} MB against {one['memory_mb']}")
        check(more["still_ms"] < 1.3 * one["still_ms"] + 1, f"B: a frame at rest {more['still_ms']} ms against {one['still_ms']}")

    if "C" in sections:
        fresh()
        homes, parts = town(5)
        made = tool("make_breakable", {"all": True})
        check(made["made"] == parts and not made["problems"], f"C: {made['made']} of {parts}: {made['problems'][:3]}")
        kits = {k["name"] for k in made["kits"]}
        whole = {e["id"] for e in tool("list_entities", {"limit": 5000}).get("entities", []) if e.get("shape") == "kit"}
        tool("simulate", {"on": True})
        settle()
        did = collections.Counter()
        for r in range(ROUNDS):
            for _ in range(rng.randint(4, 7)):
                at = rng.choice(homes)
                what = rng.choice(("blow", "blow", "charge", "copy", "delete", "undo", "stop", "ways", "big"))
                did[what] += 1
                if what == "blow":
                    tool("impact", {"point": [at[0] + rng.uniform(-4, 4), rng.uniform(0.5, 8), at[1] + 3.9], "radius": rng.uniform(0.5, 2), "impulse": 10 ** rng.uniform(3, 6)})
                elif what == "big":
                    tool("impact", {"point": [at[0], 1.4, at[1]], "radius": 5.6, "impulse": 3e6})
                elif what == "charge":
                    tool("explode", {"position": [at[0], 1.0, at[1]], "kilograms": rng.uniform(1, 8)})
                elif what == "copy" and whole:
                    tool("create_entity", {"kit": rng.choice(sorted(kits)), "position": [at[0] + rng.uniform(5, 7), 0, at[1]]})
                elif what == "delete" and whole:
                    tool("delete_entities", {"ids": [whole.pop()]})
                elif what == "undo":
                    tool("undo")
                    whole = {e["id"] for e in tool("list_entities", {"limit": 5000}).get("entities", []) if e.get("shape") == "kit"}
                elif what == "stop":
                    tool("simulate", {"on": False})
                    editor.hover(3)
                    tool("simulate", {"on": True})
                elif what == "ways":
                    # The wall cut anew into other ways while its street lies broken.
                    name = "SM_Wall" if "SM_Wall" in kits else None
                    if name:
                        n = rng.randint(1, 8)
                        got = tool("create_kit", {"name": name, "from_file": files["SM_Wall"], "replace": True, "cut_ways": n})
                        check(got["cut"]["ways"] == n, f"C: asked for {n} ways, got {got['cut']}")
                tool("step_physics", {"seconds": rng.choice((FRAME, 0.2, 0.5))})
            p = tool("get_physics")
            check(p["refused"] == 0, f"C{r}: {p['refused']} bodies refused")
            report({"step": f"C{r}", "joined": p["joined"], "broken": p["broken_kits"], "loose": p["loose_pieces"], "rubble": p["rubble"], "rss_mb": rss_mb(editor.process.pid)})
        p = rest(40)
        check(p["active"] <= 20 and p["straining"] == 0, f"C: never at rest: {p['active']} moving, {p['straining']} straining")
        before = [top(at) for at in homes]
        tool("keep_damage")
        editor.hover(5)
        path = os.path.join(folder, "wrecked.giantscene")
        tool("save_scene", {"path": path})
        tool("load_scene", {"path": path})
        settle()
        tool("simulate", {"on": True})
        settle()
        tool("step_physics", {"seconds": 0.5})
        after = [top(at) for at in homes]
        other = [(k, round(a, 1), round(b, 1)) for k in range(len(homes)) for a, b in zip(before[k], after[k]) if abs(a - b) > 1.0]
        report({"step": "C_loaded", "did": did, "otherwise": other[:8], "of": 5 * len(homes)})
        check(len(other) <= 6, f"C: loaded, it stands otherwise: {other[:8]}")
        for x, z in homes:
            tool("impact", {"point": [x, 1.4, z], "radius": 8, "impulse": 3e6})
        rest(60)
        stands = max(max(top(at)) for at in homes)
        report({"step": "C_struck", "stands": round(stands, 1)})
        check(stands < 9, f"C: {stands:.1f} m stand after a blow over all of it")

    if "D" in sections:
        count = int(os.environ.get("CUT_WAYS_SET", "30"))
        sets = os.path.join(folder, "set")
        os.makedirs(sets)
        for n in range(count):
            pos, tris = grid_box((0, 0, -0.1), (4, 3 - 1e-4 * n, 0.1), GRID)
            with open(os.path.join(sets, f"SM_Wall_{n:03d}.glb"), "wb") as f:
                f.write(plain_glb([("M_RedBrick", pos, tris)], f"SM_Wall_{n:03d}"))
        for name, lo, hi in (("SM_Floor", (0, -0.2, 0), (4, 0, 4)), ("SM_Roof", (0, 0, 0), (4, 0.15, 4))):
            pos, tris = grid_box(lo, hi, 4)
            with open(os.path.join(sets, name + ".glb"), "wb") as f:
                f.write(plain_glb([("M_Concrete", pos, tris)], name))
        fresh()
        editor.hover(20)
        before = rss_mb(editor.process.pid) or 0

        def behind(name, args):
            """A building command as the editor's own: asked again each few frames until its files are there."""
            began, times, asks = time.time(), [], 0
            recorded = editor.begin_frames()
            while True:
                value = tool(name, {**args, "background": True})
                asks += 1
                editor.hover(4)
                times, recorded = editor.read_frames(times, recorded)
                if not value.get("loading") or time.time() - began > 900:
                    break
            editor.end_frames(times)
            check(not value.get("loading"), f"D: {name} still loads after {time.time() - began:.0f} s")
            stats = frame_stats(times)
            report({"step": "D_" + name, "seconds": round(time.time() - began, 1), "asks": asks, "frame_ms": round(stats["median_ms"], 1), "worst_ms": round(stats["worst_ms"], 1),
                    "memory_mb": (rss_mb(editor.process.pid) or 0) - before})
            return value

        behind("make_building_set", {"name": "set", "folder": sets.replace("\\", "/")})
        house = behind("build_building", {"set": "set", "points": [[40, 0, 0], [72, 0, 0], [72, 0, 16], [40, 0, 16]], "storeys": 4})
        small = [tool("build_building", {"set": "set", "points": [[x, 0, 60], [x + 32, 0, 60], [x + 32, 0, 76], [x, 0, 76]], "storeys": n})["ids"] for n, x in ((2, 40), (3, 100), (1, 160))]
        row = behind("place_building_pieces", {"set": "set", "pieces": [{"role": "wall", "at": [-9.0 * n, 0, 0], "variant": 0} for n in range(1, 21)]})["ids"]
        path = os.path.join(folder, "set.giantscene")
        tool("save_scene", {"path": path})
        with open(path, encoding="utf-8") as f:
            kits = [k for k in json.load(f)["kits"] if k["pieces"][0].get("whole") and not k["pieces"][0].get("mesh", "@").startswith("@")]
        ways = collections.Counter(len(k.get("other_cuts", [])) + 1 for k in kits)
        report({"step": "D_set", "pieces": len(house["ids"]), "kits": len(kits), "ways": dict(ways), "file_mb": round(os.path.getsize(path) / 1e6, 2)})
        # (Heavy files take the room for more ways before all have two: WaysPlan.)
        check(max(ways) == 4 and (count > 30 or GRID > 20 or min(ways) >= 2), f"D: ways {dict(ways)}")
        tool("simulate", {"on": True})
        settle()
        tool("set_camera", {"position": [-38.0, 4.0, 26.0], "look_at": [-38.0, 1.5, 0.0]})
        editor.hover(60)

        def live(name, does, rounds, frames):
            """Frames timed as they come while `does(round)` is done every so many."""
            recorded, times = editor.begin_frames(), []
            for n in range(rounds):
                does(n)
                editor.hover(frames)
                times, recorded = editor.read_frames(times, recorded)
            editor.end_frames(times)
            stats = frame_stats(times)
            report({"step": name, "frames": stats["frames"], "frame_ms": round(stats["median_ms"], 2), "p99_ms": round(stats["p99_ms"], 2), "worst_ms": round(stats["worst_ms"], 2),
                    "hitches": stats["hitches"]})

        def picture(name):
            if os.environ.get("CUT_WAYS_PICTURES"):
                tool("capture_screenshot", {"max_width": 3840, "file_name": "cut_ways_" + name})

        live("D_still", lambda n: None, 6, 20)
        picture("row_whole")
        live("D_striking", lambda n: tool("impact", {"point": [-9.0 * (n + 1) + 2.4, 1.6, 0], "radius": 0.7, "impulse": BLOW}), 20, 8)
        tool("step_physics", {"seconds": 1.5})
        editor.hover(10)
        picture("row_struck")
        tool("keep_damage")
        tool("save_scene", {"path": path})
        kept = pieces_down(path)
        down = [kept.get(i, frozenset()) for i in row]
        report({"step": "D_struck", "different_holes": len(set(down)), "pieces_down": [len(d) for d in down]})
        check(all(down), f"D: {sum(not d for d in down)} walls lost nothing")
        check(sum(len(d) < 12 for d in down) > len(down) / 2, f"D: most walls fell whole: {[len(d) for d in down]}")
        # (The row is of one file, which gets two ways in a large set: at least a hole for each.)
        check(len(set(down)) >= 2, f"D: only {len(set(down))} kinds of hole in the row")
        check(not any(down[i] == down[i - 1] == down[i - 2] for i in range(2, len(down))), "D: three walls in a row broke alike")
        # Light blows along three lower houses' fronts: a piece or two of each wall, and nothing of the roof nobody touched.
        for x in (40.0, 100.0, 160.0):
            for n in range(8):
                tool("impact", {"point": [x + 4.0 * n + 2.4, 1.6, 60.0], "radius": 0.7, "impulse": 1500.0})
        for _ in range(180):
            tool("step_physics", {"seconds": FRAME})
        tool("keep_damage")
        tool("save_scene", {"path": path})
        kept = pieces_down(path)
        with open(path, encoding="utf-8") as f:
            kit_of = {e["id"]: e.get("kit", "") for e in json.load(f)["entities"]}
        hit = {i: len(kept[i]) for ids in small for i in ids if kept.get(i)}
        roof = sum(n for i, n in hit.items() if "roof" in kit_of.get(i, "").lower())
        report({"step": "D_tapped", "placements": len(hit), "pieces_down": sum(hit.values()), "of_the_roof": roof})
        check(roof == 0 and 0 < sum(hit.values()) <= 36, f"D: light blows at 24 walls took {sum(hit.values())} pieces of their houses, {roof} of the roofs")
        tool("set_camera", {"position": [18.0, 12.0, -26.0], "look_at": [52.0, 5.0, 6.0]})
        editor.hover(60)
        live("D_blast_frames", lambda n: tool("explode", {"position": [44.0, 1.0, 2.0], "kilograms": 30.0}) if n == 0 else None, 12, 20)
        picture("house_blown")
        p = tool("get_physics")
        report({"step": "D_blast", "broken": p["broken_kits"], "loose": p["loose_pieces"], "memory_mb": (rss_mb(editor.process.pid) or 0) - before})
        check(p["loose_pieces"] > 20 and p["refused"] == 0, f"D: {p['loose_pieces']} loose, {p['refused']} refused")

    editor.close()
    print(f"cut ways: {len(failures)} failures", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
