#!/usr/bin/env python3
"""Pre-cut breakable files stress probe (docs/breakable-files.md): tries to break the reading of
files cut in Blender, the kits made of them, and their pieces coming apart level by level.
Sections (each can be run alone: python precut_stress_probe.py exe A C):
  A  import: a file of PRECUT_SIDE^3 first-level blocks each cut into 8 (about 2,000 pieces, the
     limit), made a kit (timed: the file read once, not once a piece), then made again (replace)
  B  a town: TOWN x TOWN placements of it, simulating on and every body made (timed)
  C  blows: 30 small blows on different placements (pieces split into their 8 each), the frames
     after each; then a 1 km blow over the whole town (every first-level piece split at once: the
     max_loose cap and rubble), the frames while it falls
  D  bad files: cut short, no root, 2,001 pieces, 70 children under one piece, five levels deep,
     a 1 cm piece, a material no one knows, a hull of one point; each said, none takes the editor down
  E  rounds: 8 rounds of a blow, simulating off (every piece put back) and on (memory each round)
  F  cut at import: an ordinary (not pre-cut) hollow brick house of about AUTOCUT_TRIANGLES triangles
     made a breakable kit (cut by its guessed material, timed), again (replace), every break style,
     the most pieces (refused past a kit's limit, said why), an open sheet (its open cuts said);
     then TOWN x TOWN placements of it simulating, 30 blows and a 1 km blow, as C
One row a step to precut_stress_out/steps.jsonl (as destruction_stress_probe.py's).

    python precut_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

SIDE = int(os.environ.get("PRECUT_SIDE", "6"))  # first-level blocks a side (6: 216 + 1,728 = 1,944 pieces)
TOWN = int(os.environ.get("PRECUT_TOWN", "10"))  # placements a side
BLOCK = 1.5  # a first-level block's size (m)
SPACING = 16.0
AUTOCUT_TRIANGLES = int(os.environ.get("AUTOCUT_TRIANGLES", "20000"))


def cube_buffer():
    """A unit cube (8 corners, 12 triangles) as positions then u16 indices."""
    corners = [(x, y, z) for x in (-0.5, 0.5) for y in (-0.5, 0.5) for z in (-0.5, 0.5)]
    faces = [(0, 1, 3), (0, 3, 2), (4, 6, 7), (4, 7, 5), (0, 4, 5), (0, 5, 1),
             (2, 3, 7), (2, 7, 6), (0, 2, 6), (0, 6, 4), (1, 5, 7), (1, 7, 3)]
    pos = b"".join(struct.pack("<3f", *c) for c in corners)
    idx = b"".join(struct.pack("<3H", *f) for f in faces)
    return pos, idx


def glb(nodes, root_children, breakable=True):
    """A GLB of a root empty (giant_breakable) over `nodes` (dicts of glTF node fields, children by
    index into `nodes`), each mesh 0 (an outside cube) or 1 (a cut one)."""
    pos, idx = cube_buffer()
    bin_chunk = pos + idx
    gltf = {
        "asset": {"version": "2.0"},
        "buffers": [{"byteLength": len(bin_chunk)}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(pos)},
                        {"buffer": 0, "byteOffset": len(pos), "byteLength": len(idx)}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 8, "type": "VEC3",
                       "min": [-0.5] * 3, "max": [0.5] * 3},
                      {"bufferView": 1, "componentType": 5123, "count": 36, "type": "SCALAR"}],
        "materials": [{"name": "Concrete"}, {"name": "Inside_Concrete"}],
        "meshes": [{"name": "outside", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]},
                   {"name": "cut", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 1}]}],
        "nodes": [{"name": "Building", "children": [c + 1 for c in root_children],
                   "extras": {"giant_breakable": 1, "giant_material": "concrete"} if breakable else {}}]
        + [dict(n, children=[c + 1 for c in n["children"]]) if n.get("children") else n for n in nodes],
        "scenes": [{"nodes": [0]}],
        "scene": 0,
    }
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    bin_chunk += b"\0" * (-len(bin_chunk) % 4)
    total = 12 + 8 + len(text) + 8 + len(bin_chunk)
    return (struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
            + struct.pack("<2I", len(bin_chunk), 0x004E4942) + bin_chunk)


def building(side=SIDE, eighths=True, breakable=True):
    """A solid block of side^3 first-level blocks, each cut into its 8 corners, with a _whole."""
    nodes = [{"name": "Building_whole", "mesh": 0, "translation": [0, side * BLOCK / 2, 0], "scale": [side * BLOCK] * 3}]
    roots = [0]
    for i in range(side):
        for j in range(side):
            for k in range(side):
                at = [(i - (side - 1) / 2) * BLOCK, (j + 0.5) * BLOCK, (k - (side - 1) / 2) * BLOCK]
                me = len(nodes)
                roots.append(me)
                node = {"name": f"L1_{i}_{j}_{k}", "mesh": 1, "translation": at, "scale": [BLOCK] * 3, "children": []}
                if j == 0:
                    node["extras"] = {"giant_support": 1}
                nodes.append(node)
                if not eighths:
                    continue
                for c in range(8):
                    nodes[me]["children"].append(len(nodes))
                    off = [((c >> 0) & 1) - 0.5, ((c >> 1) & 1) - 0.5, ((c >> 2) & 1) - 0.5]
                    # (Children in the parent's frame: half its size, a quarter out.)
                    nodes.append({"name": f"L2_{i}_{j}_{k}_{c}", "mesh": 1,
                                  "translation": [o * 0.5 for o in off], "scale": [0.5] * 3})
    return glb(nodes, roots, breakable)


def grid_box(low, high, n, inward=False):
    """A box from `low` to `high`, each face n x n quads: positions and triangles."""
    pos, tris = [], []
    for axis in range(3):
        for side in (0, 1):
            u, v = (axis + 1) % 3, (axis + 2) % 3
            base = len(pos)
            for i in range(n + 1):
                for j in range(n + 1):
                    p = [0.0, 0.0, 0.0]
                    p[axis] = high[axis] if side else low[axis]
                    p[u] = low[u] + (high[u] - low[u]) * i / n
                    p[v] = low[v] + (high[v] - low[v]) * j / n
                    pos.append(p)
            for i in range(n):
                for j in range(n):
                    a, b, c, d = base + i * (n + 1) + j, base + (i + 1) * (n + 1) + j, base + (i + 1) * (n + 1) + j + 1, base + i * (n + 1) + j + 1
                    out = (side == 1) != inward
                    tris += [(a, b, c), (a, c, d)] if out else [(a, c, b), (a, d, c)]
    return pos, tris


def plain_glb(parts, name="House"):
    """A GLB of one node, one mesh of `parts` (material name, positions, triangles): an ordinary file."""
    bin_chunk, views, accessors, prims, materials = b"", [], [], [], []
    for material, pos, tris in parts:
        p = b"".join(struct.pack("<3f", *q) for q in pos)
        t = b"".join(struct.pack("<3I", *q) for q in tris)
        for data, kind in ((p, "VEC3"), (t, "SCALAR")):
            views.append({"buffer": 0, "byteOffset": len(bin_chunk), "byteLength": len(data)})
            acc = {"bufferView": len(views) - 1, "componentType": 5126 if kind == "VEC3" else 5125,
                   "count": len(pos) if kind == "VEC3" else len(tris) * 3, "type": kind}
            if kind == "VEC3":
                acc["min"] = [min(q[k] for q in pos) for k in range(3)]
                acc["max"] = [max(q[k] for q in pos) for k in range(3)]
            accessors.append(acc)
            bin_chunk += data
        materials.append({"name": material})
        prims.append({"attributes": {"POSITION": len(accessors) - 2}, "indices": len(accessors) - 1,
                      "material": len(materials) - 1})
    gltf = {"asset": {"version": "2.0"}, "buffers": [{"byteLength": len(bin_chunk)}], "bufferViews": views,
            "accessors": accessors, "materials": materials, "meshes": [{"name": name, "primitives": prims}],
            "nodes": [{"name": name, "mesh": 0}], "scenes": [{"nodes": [0]}], "scene": 0}
    text = json.dumps(gltf, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    bin_chunk += b"\0" * (-len(bin_chunk) % 4)
    total = 12 + 8 + len(text) + 8 + len(bin_chunk)
    return (struct.pack("<3I", 0x46546C67, 2, total) + struct.pack("<2I", len(text), 0x4E4F534A) + text
            + struct.pack("<2I", len(bin_chunk), 0x004E4942) + bin_chunk)


def hollow_house(triangles):
    """A brick house 8 x 6 x 6 m, walls 25 cm, hollow, with a glass pane: about `triangles` triangles."""
    n = max(2, int((triangles / 24) ** 0.5))
    outer = grid_box([-4, 0, -3], [4, 6, 3], n)
    inner = grid_box([-3.75, 0.25, -2.75], [3.75, 5.75, 2.75], n, inward=True)
    pos = outer[0] + inner[0]
    tris = outer[1] + [(a + len(outer[0]), b + len(outer[0]), c + len(outer[0])) for a, b, c in inner[1]]
    pane = grid_box([-1, 2, 3.02], [1, 4, 3.04], 2)
    return plain_glb([("M_RedBrick_Wall", pos, tris), ("Window_Glass", pane[0], pane[1])])


def chain(depth):
    """One piece cut `depth` levels deep (L1 > L2 > ... ), each half its parent."""
    nodes = []
    for d in range(depth):
        n = {"name": f"L{d + 1}_deep", "mesh": 1, "translation": [0, 0.5 if d == 0 else 0.25, 0],
             "scale": [1 if d == 0 else 0.5] * 3, "children": []}
        if d > 0:
            nodes[-1]["children"].append(len(nodes))
        nodes.append(n)
    return glb(nodes, [0])


def flat(count, prefix="L1_", scale=0.2, extras=None):
    nodes = [{"name": f"{prefix}{n}", "mesh": 1, "translation": [n % 50 * 0.3, n // 50 * 0.3, 0], "scale": [scale] * 3}
             for n in range(count)]
    if extras:
        nodes[0]["extras"] = extras
    return glb(nodes, list(range(count)))


def wide(children):
    nodes = [{"name": "L1_hub", "mesh": 1, "scale": [4, 4, 4], "children": list(range(1, children + 1))}]
    nodes += [{"name": f"L2_{n}", "mesh": 1, "translation": [n * 0.01, 0, 0], "scale": [0.1] * 3} for n in range(children)]
    return glb(nodes, [0])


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
    out = os.path.join(here, "precut_stress_out")
    os.makedirs(out, exist_ok=True)
    files = os.path.join(out, "files")
    os.makedirs(files, exist_ok=True)
    editor = Editor(exe, options, "precut_stress_probe", timeout=7200, cwd=here)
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
        return {"bodies": p["bodies"], "active": p["active"], "step_ms": round(p["last_step_ms"], 2),
                "dropped_steps": p["dropped_steps"], "waiting": p["waiting"], "broken": p["broken_kits"],
                "loose": p["loose_pieces"], "rubble": p["rubble"], "refused": p["refused"]}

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
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("precut:", json.dumps(r), flush=True)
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
            for k in ("loosened", "pieces", "levels", "whole"):
                if k in result:
                    e[k] = result[k]
            if "problems" in result:
                e["problems"] = len(result["problems"])
                e["first_problem"] = (result["problems"] or [""])[0][:160]
        row(step, ms, frames_since(), e)
        return result

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("precut: FAILED", label, e, flush=True)

    def write(name, data):
        path = os.path.join(files, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    built = {"kit": False, "town": False}
    house = write("building.glb", building())

    def need_kit():
        if built["kit"]:
            return
        made = timed("import", "create_kit", {"name": "building", "from_file": house, "replace": True})
        if made:
            want = SIDE ** 3 * 9 + 1
            if made.get("pieces") != want:
                failures.append(f"import: {made.get('pieces')} pieces, not {want}")
            if made.get("problems"):
                failures.append(f"import: problems {made['problems'][:3]}")
            if made.get("levels") != [SIDE ** 3, SIDE ** 3 * 8, 0, 0]:
                failures.append(f"import: levels {made.get('levels')}")
        built["kit"] = True

    def need_town():
        if built["town"]:
            return
        need_kit()
        if tool("get_terrain")["tiles"] == 0:
            g = TOWN * SPACING
            timed("ground", "create_terrain", {"from": [-g, -g], "to": [g, g], "samples": 64})
        half = (TOWN - 1) * SPACING / 2
        spots = [[-half + i * SPACING, 0.0, -half + j * SPACING] for i in range(TOWN) for j in range(TOWN)]
        timed("place", "create_entities", {"entities": [{"kit": "building", "position": p} for p in spots]}, frames=30)
        built["town"] = True
        built["spots"] = spots

    tool("set_camera", {"position": [0, 60, -TOWN * SPACING], "look_at": [0, 0, 0]})
    info = tool("get_engine_info")
    print("precut: backend", info["backend"], "pieces a file", SIDE ** 3 * 9 + 1, "placements", TOWN * TOWN, flush=True)

    if "A" in sections:
        def a():
            need_kit()
            timed("import_again", "create_kit", {"name": "building", "from_file": house, "replace": True})
            timed("import_second_kit", "create_kit", {"name": "building2", "from_file": house})
            plain = write("plain.glb", building(side=4, eighths=False))
            made = timed("import_l1_only", "create_kit", {"name": "plain", "from_file": plain})
            if made and made.get("levels") != [64, 0, 0, 0]:
                failures.append(f"import_l1_only: levels {made.get('levels')}")
        safe("A", a)

    def settle(step, limit=600):
        frames_since()
        t0 = time.perf_counter()
        for _ in range(limit):
            editor.hover(10)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                break
        row(step, (time.perf_counter() - t0) * 1000, frames_since())

    if "B" in sections:
        def b():
            need_town()
            frames_since()
            t0 = time.perf_counter()
            tool("simulate", {"on": True})
            row("simulate_on", (time.perf_counter() - t0) * 1000, frames_since())
            settle("bodies_made")
            timed("step_1s_at_rest", "step_physics", {"seconds": 1.0}, frames=60)
        safe("B", b)

    if "C" in sections:
        def c():
            need_town()
            tool("simulate", {"on": True})
            settle("bodies_made_c")
            spots = built["spots"]
            top = SIDE * BLOCK
            for k in range(30):
                x, _, z = spots[(k * 7) % len(spots)]
                # At the side of the block, a storey up: a few first-level blocks split into eighths.
                timed(f"blow_{k}", "impact", {"point": [x + SIDE * BLOCK / 2 + 0.3, top * 0.4, z], "radius": 1.6,
                                              "impulse": 2.0e4}, frames=2 if k % 10 else 120)
            timed("blows_settle_5s", "step_physics", {"seconds": 5.0}, frames=120)
            timed("blow_1km", "impact", {"point": [0, 0, 0], "radius": 1000, "impulse": 1.0e8}, frames=30)
            for k in range(6):
                editor.hover(60)
                row(f"1km_falling_{k}", None, frames_since())
            timed("1km_settle_5s", "step_physics", {"seconds": 5.0}, frames=120)
            timed("again_on_rubble", "impact", {"point": [0, 0, 0], "radius": 1000, "impulse": 1.0e8}, frames=60)
        safe("C", c)

    if "D" in sections:
        def d():
            house_bytes = open(house, "rb").read()
            bad = {
                "cut_short": (house_bytes[: len(house_bytes) // 2], True),
                "two_thousand_and_one": (flat(2001), False),
                "seventy_children": (wide(70), False),
                "five_deep": (chain(5), False),
                "tiny": (flat(3, scale=0.01), False),
                "jelly": (flat(3, extras={"giant_material": "jelly"}), False),
                "unnamed": (flat(3, prefix="Wall_"), True),  # (no L1_ pieces at all: refused, said why)
            }
            for name, (data, fails) in bad.items():
                path = write(name + ".glb", data)
                made = timed(f"bad_{name}", "create_kit", {"name": f"bad_{name}", "from_file": path}, expect_fail=fails)
                if not fails and made is not None and not made.get("problems") and name != "unnamed":
                    failures.append(f"bad_{name}: no problem said")
            # Not breakable at all (no root extra): an ordinary mesh file, one piece.
            plain = building(side=2, breakable=False)
            made = timed("no_root", "create_kit", {"name": "no_root", "from_file": write("no_root.glb", plain)})
            if made and made.get("pieces") != 1:
                failures.append(f"no_root: {made.get('pieces')} pieces")
            timed("missing_file", "create_kit", {"name": "missing", "from_file": os.path.join(files, "nowhere.glb")},
                  expect_fail=True)
        safe("D", d)

    if "E" in sections:
        def e():
            need_town()
            for k in range(8):
                tool("simulate", {"on": True})
                settle(f"round_{k}_made", 200)
                timed(f"round_{k}_blow", "impact", {"point": [0, 2, 0], "radius": 40, "impulse": 1.0e6}, frames=30)
                timed(f"round_{k}_off", "simulate", {"on": False}, frames=10)
        safe("E", e)

    if "F" in sections:
        def f():
            tool("simulate", {"on": False})
            auto = write("plain_house.glb", hollow_house(AUTOCUT_TRIANGLES))
            made = timed("autocut_import", "create_kit", {"name": "auto", "from_file": auto, "breakable": True,
                                                          "replace": True}, extra={"triangles": AUTOCUT_TRIANGLES})
            if made:
                cut = made.get("cut") or {}
                if cut.get("break_style") != "courses" or cut.get("made_of") != "brick":
                    failures.append(f"autocut_import: cut {cut}")
                if made.get("problems"):
                    failures.append(f"autocut_import: problems {made['problems'][:3]}")
                if not made.get("whole") or (made.get("levels") or [0])[0] < 8:
                    failures.append(f"autocut_import: levels {made.get('levels')} whole {made.get('whole')}")
            timed("autocut_again", "create_kit", {"name": "auto", "from_file": auto, "breakable": True, "replace": True})
            for style in ("chunks", "grain", "shards", "crumbs", "few"):
                timed(f"autocut_{style}", "create_kit", {"name": f"auto_{style}", "from_file": auto, "breakable": True,
                                                         "break_style": style, "replace": True})
            # 200 first-level pieces, 32 under each: past a kit's 4,096 pieces, refused and said.
            timed("autocut_most", "create_kit", {"name": "auto_most", "from_file": auto, "breakable": True,
                                                 "cut_pieces": 200, "cut_under": 32}, expect_fail=True)
            timed("autocut_200", "create_kit", {"name": "auto_200", "from_file": auto, "breakable": True,
                                                "cut_pieces": 200, "cut_under": 0, "replace": True})
            # An open flat sheet is cut (a pane, a poster), its pieces left open said.
            sheet = write("sheet.glb", plain_glb([("Concrete", [[-2, 0, 0], [2, 0, 0], [2, 3, 0], [-2, 3, 0]],
                                                   [(0, 1, 2), (0, 2, 3)])], "Sheet"))
            made = timed("autocut_sheet", "create_kit", {"name": "sheet", "from_file": sheet, "breakable": True, "replace": True})
            if made and not any("could not be closed" in p for p in made.get("problems", [])):
                failures.append(f"autocut_sheet: open pieces not said {str(made)[:200]}")
            # A box of no thickness cannot be cut: made whole, and said; asked for, refused.
            flat = write("flat.glb", plain_glb([("Concrete", *grid_box([-2, 0, 0], [2, 3, 0], 1))], "Flat"))
            made = timed("autocut_flat", "create_kit", {"name": "flat", "from_file": flat, "breakable": True, "replace": True})
            if made and (made.get("cut") or not any("not cut" in p for p in made.get("problems", []))):
                failures.append(f"autocut_flat: {str(made)[:300]}")
            timed("autocut_flat_asked", "create_kit", {"name": "flat2", "from_file": flat, "breakable": True, "cut": True},
                  expect_fail=True)
            # A box with no lid: cut, its pieces left open said.
            box = [[x, y, z] for x in (-2, 2) for y in (0, 3) for z in (-2, 2)]
            sides = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (0, 2, 6, 4), (1, 5, 7, 3)]
            lidless = plain_glb([("Concrete", box, [t for a, b, c, d in sides for t in ((a, b, c), (a, c, d))])], "Bin")
            made = timed("autocut_lidless", "create_kit", {"name": "bin", "from_file": write("bin.glb", lidless),
                                                           "breakable": True, "replace": True})
            if made and not any("could not be closed" in p for p in made.get("problems", [])):
                failures.append(f"autocut_lidless: open pieces not said {str(made)[:200]}")
            # A town of them, broken as C breaks the pre-cut one.
            half = (TOWN - 1) * SPACING / 2
            spots = [[-half + i * SPACING + 1000, 0.0, -half + j * SPACING] for i in range(TOWN) for j in range(TOWN)]
            if tool("get_terrain")["tiles"] == 0:
                g = TOWN * SPACING
                timed("ground_f", "create_terrain", {"from": [-g + 1000, -g], "to": [g + 1000, g], "samples": 64})
            timed("autocut_place", "create_entities", {"entities": [{"kit": "auto", "position": p} for p in spots]}, frames=30)
            tool("set_camera", {"position": [1000, 60, -TOWN * SPACING], "look_at": [1000, 0, 0]})
            # Saved and loaded again: every piece from its name; then its file exported anew: cut again.
            town = os.path.join(os.path.dirname(auto), "autocut_town.json")
            timed("autocut_save", "save_scene", {"path": town})
            made = timed("autocut_load", "load_scene", {"path": town}, frames=30)
            if made and (made.get("mesh_errors") or made.get("kits_cut_again")):
                failures.append(f"autocut_load: {str(made)[:300]}")
            write("plain_house.glb", hollow_house(AUTOCUT_TRIANGLES * 3 // 4))
            made = timed("autocut_load_changed", "load_scene", {"path": town}, frames=30)
            if made and (made.get("mesh_errors") or "auto" not in (made.get("kits_cut_again") or [])):
                failures.append(f"autocut_load_changed: {str(made)[:300]}")
            tool("simulate", {"on": True})
            settle("autocut_bodies_made")
            for k in range(30):
                x, _, z = spots[(k * 7) % len(spots)]
                timed(f"autocut_blow_{k}", "impact", {"point": [x + 4.3, 2.0, z], "radius": 1.6, "impulse": 2.0e4},
                      frames=2 if k % 10 else 120)
            if tool("get_physics")["loose_pieces"] == 0:
                failures.append("autocut: 30 blows loosened nothing")
            timed("autocut_blows_settle_5s", "step_physics", {"seconds": 5.0}, frames=120)
            timed("autocut_blow_1km", "impact", {"point": [1000, 0, 0], "radius": 1000, "impulse": 1.0e8}, frames=30)
            for k in range(6):
                editor.hover(60)
                row(f"autocut_1km_falling_{k}", None, frames_since())
            timed("autocut_1km_settle_5s", "step_physics", {"seconds": 5.0}, frames=120)
            tool("simulate", {"on": False})
        safe("F", f)

    try:
        tool("simulate", {"on": False})
    except Exception:  # noqa: BLE001
        pass
    editor.close()
    print("precut: failures", len(failures), flush=True)
    for f in failures:
        print("  -", f, flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
