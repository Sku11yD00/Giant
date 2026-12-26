#!/usr/bin/env python3
"""Tree chopping under load, to look at, time and try to break: not a gate (it fails nothing, but
says what looks wrong).

    python chop_probe.py giant_editor.exe [spacing metres, default 5] [half the wood's side, default 120]

A dense wood of assembly trees (kits of wood and leaves) as falling trees. CHOP_ASSEMBLY=<file.assembly>
with CHOP_MATERIALS=<wood material>,<leaf material> (left out: the file whole, by create_kit's from_file)
plants a tree exported from elsewhere among them
(tools/unreal/export_meshes.py; such files stay on your machine), CHOP_HEIGHT and CHOP_RADIUS its
size in metres (default 12 and 0.25).

  one    an axe at one tree, blow by blow: each blow's command time and the slowest frame after it,
         pictures of the notch at stages 4 and 8, the stump and top, then the top cut into logs
  many   a line of blows fells every tree across the wood at once, then blows from above cut the
         fallen tops into logs: frame times while they fall and roll, what the forest counts
  import the file's tree read in the background, first as the scene is made and then again in the
         standing wood: every frame's time while it loads, then the same with the editor waiting
         for it (needs CHOP_ASSEMBLY, and no CHOP_MATERIALS)
  drop   the file dropped in the empty scene as the asset browser does it (place_asset): one while it
         is not read yet, one undone on its way, then 240 more, one a frame; every frame's time until they
         stand. Runs alone, with no wood (needs CHOP_ASSEMBLY)
  keep   the damage kept with the scene and the simulation stopped: stumps and tops must stay

CHOP_STEPS: the steps to run (default one,many,keep). CHOP_EDITOR_OPTIONS: more options for the editor ("--backend null --hidden" to run with no GPU).

Pictures go to screenshots/chop_<step>.png next to the editor.
"""
import math
import os
import sys
import time

from gate_common import Editor, describe, frame_stats
from n2_gate import ALL_ON, set_resolution, settle

RESOLUTION = (3840, 2160)
TREES = [("broadleaf", 1), ("broadleaf", 2), ("conifer", 1)]


def import_behind(editor, own, replace, label):
    """The file's kit made in the background, with every frame's time until it is there."""
    began = time.perf_counter()
    recorded = editor.begin_frames()
    times, asks, slow_ask = [], 0, 0.0
    while True:
        asked = time.perf_counter()
        made = editor.tool("create_kit", {"name": "chop_own", "from_file": own, "sway": 0.1, "replace": replace, "background": True})
        slow_ask = max(slow_ask, (time.perf_counter() - asked) * 1000.0)
        asks += 1
        if not made.get("loading"):
            break
        if time.perf_counter() - began > 300.0:
            raise RuntimeError(f"still loading after 300 s: {made}")
        editor.hover(10)
        times, recorded = editor.read_frames(times, recorded)
    took = time.perf_counter() - began
    editor.hover(20)  # (the frames that make the scene anew)
    times, recorded = editor.read_frames(times, recorded)
    editor.end_frames(times)
    print(f"chop_probe: import {label}: {took:.1f} s in the background ({asks} asks, the slowest answered in {slow_ask:.1f} ms): "
          f"{describe(frame_stats(times))}")
    for frame in sorted(editor.slow, key=lambda f: -f["ms"])[:5]:
        longest = sorted(frame["phases"].items(), key=lambda x: -x[1])[:4]
        print(f"chop_probe: import {label}: a {frame['ms']:.1f} ms frame: " + ", ".join(f"{k} {v:.1f}" for k, v in longest))
    return made


def warnings_said(tool):
    lines = [entry for entry in tool("get_log").get("entries", []) if entry.get("level") in ("warning", "error")]
    for entry in lines[-12:]:
        print(f"chop_probe: log {entry.get('level')}: {entry.get('text')}")


def drop_step(editor, tool, own, y):
    """An exported tree dropped in the world, as a person does it, and then far more of them."""
    def standing():
        return tool("list_entities", {"limit": 1})["count"]

    def drop(label, places, undo=0):
        before = standing()
        began = time.perf_counter()
        recorded = editor.begin_frames()
        times, slow_ask = [], 0.0
        for k, (x, z) in enumerate(places):
            asked = time.perf_counter()
            tool("place_asset", {"path": own, "position": [x, y, z], "stand": True})
            slow_ask = max(slow_ask, (time.perf_counter() - asked) * 1000.0)
            if k % 20 == 19:  # (a frame goes by for each)
                times, recorded = editor.read_frames(times, recorded)
        for _ in range(undo):
            tool("undo")
        wanted = before + len(places) - undo
        while standing() < wanted:
            if time.perf_counter() - began > 300.0:
                raise RuntimeError(f"{label}: {standing()} of {wanted} stand after 300 s")
            editor.hover(10)
            times, recorded = editor.read_frames(times, recorded)
        took = time.perf_counter() - began
        for _ in range(4):
            editor.hover(20)  # (the frames that draw them first)
            times, recorded = editor.read_frames(times, recorded)
        editor.end_frames(times)
        wrong = "" if standing() == wanted else f" WRONG: {standing()} stand, not {wanted}"
        print(f"chop_probe: drop {label}: {took:.2f} s until they stand (the slowest answer {slow_ask:.1f} ms): "
              f"{describe(frame_stats(times))}{wrong}")
        for frame in sorted(editor.slow, key=lambda f: -f["ms"])[:5]:
            longest = sorted(frame["phases"].items(), key=lambda x: -x[1])[:4]
            print(f"chop_probe: drop {label}: a {frame['ms']:.1f} ms frame: " + ", ".join(f"{k} {v:.1f}" for k, v in longest))

    tool("set_camera", {"position": [-22.0, y + 5.0, 0.0], "look_at": [0.0, y + 7.0, 0.0]})
    settle(editor, 600)
    print(f"chop_probe: drop: the empty scene: {describe(frames(editor))}")
    drop("first", [(0.0, 0.0), (6.0, 8.0)], undo=1)
    settle(editor, 1500)
    tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_drop_one"})
    drop("240 more", [(10.0 + 7.0 * (k % 16), -52.0 + 7.0 * (k // 16)) for k in range(240)])
    settle(editor, 3000)
    tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_drop_many"})
    print(f"chop_probe: drop: with 241 standing: {describe(frames(editor))}")
    kits = [k["name"] for k in tool("list_kits")["kits"]]
    print(f"chop_probe: drop: kits {kits}" + ("" if len(kits) == 1 else " WRONG: one file, one kit"))
    for _ in range(241):
        tool("undo")
    print(f"chop_probe: drop: all undone, {standing()} stand" + ("" if standing() == 0 else " WRONG"))


def plant(editor, tool, spacing, half):
    items = []
    for kind, seed in TREES:
        name = f"chop_{kind}{seed}"
        began = time.perf_counter()
        for part in ("wood", "leaves"):
            tool("import_mesh", {"path": f"@assembly/{kind}/{seed}/{part}"})
        print(f"chop_probe: {name} made in {time.perf_counter() - began:.1f} s (with its chop meshes)")
        tool("create_kit", {"name": name, "pieces": [
            {"name": "wood", "mesh": f"@assembly/{kind}/{seed}/wood", "sway": 0.15},
            {"name": "leaves", "mesh": f"@assembly/{kind}/{seed}/leaves", "sway": 0.15},
        ]})
        items.append({"kit": name, "scale": [0.8, 1.25], "tree": {"trunk_radius": 0.25, "height": 12}})
    own = os.environ.get("CHOP_ASSEMBLY")
    if own:
        materials = [m for m in os.environ.get("CHOP_MATERIALS", "").split(",") if m]
        pieces = []
        began = time.perf_counter()
        if not materials:
            # The file whole, as an export arrives: a piece for each material its parts name.
            if "import" in os.environ.get("CHOP_STEPS", "").split(","):
                made = import_behind(editor, own, False, "first")
            else:
                made = tool("create_kit", {"name": "chop_own", "from_file": own, "sway": 0.1})
            for piece in made.get("made_of", []):
                print(f"chop_probe: piece {piece.get('name')}: {piece.get('mesh')}")
        for k, material in enumerate(materials):
            path = own + ("|" + material if material else "")
            mesh = tool("import_mesh", {"path": path})
            a = mesh.get("assembly") or {}
            print(f"chop_probe: {path}: {mesh.get('triangles', '?')} triangles far, placed {a.get('placements', '?')}, "
                  f"stored {a.get('stored_triangles', '?')}, drawn near {a.get('drawn_triangles', '?')}")
            pieces.append({"name": f"part{k}", "mesh": path, "sway": 0.1})
        print(f"chop_probe: the file's tree made in {time.perf_counter() - began:.1f} s")
        if materials:
            tool("create_kit", {"name": "chop_own", "pieces": pieces})
        items.append({"kit": "chop_own", "weight": 2.0, "scale": [0.9, 1.1],
                      "tree": {"trunk_radius": float(os.environ.get("CHOP_RADIUS", "0.25")),
                               "height": float(os.environ.get("CHOP_HEIGHT", "12"))}})
    tool("add_scatter_layer", {"name": "wood", "items": items, "spacing": spacing, "density": 1, "jitter": 0.3,
                               "area": {"from": [-half, -half], "to": [half, half]}, "seed": 3})


def frames(editor, count=6):
    recorded = editor.begin_frames()
    times = []
    for _ in range(count):
        editor.hover(20)
        times, recorded = editor.read_frames(times, recorded)
    editor.end_frames(times)
    return frame_stats(times)


def measure(editor, label):
    """Frame times at the view as it stands, with where they went: the GPU's passes (medians, the
    six longest), the main thread's phases of a typical frame, what the frame drew, and the
    slowest frames' longest phases when any ran over."""
    recorded = editor.begin_frames()
    times = []
    for _ in range(8):
        editor.hover(20)
        times, recorded = editor.read_frames(times, recorded)
    editor.end_frames(times)
    print(f"chop_probe: {label}: {describe(frame_stats(times))}")
    passes = {k: v for k, v in editor.gpu_passes(30).items() if isinstance(v, (int, float))}
    if passes:
        longest = sorted(passes.items(), key=lambda x: -x[1])[:6]
        print(f"chop_probe: {label}: GPU {sum(passes.values()):.2f} ms: " + ", ".join(f"{k} {v:.2f}" for k, v in longest))
    if editor.typicals:
        typical = editor.typicals[-1][1]
        longest = sorted(typical.items(), key=lambda x: -x[1])[:6]
        print(f"chop_probe: {label}: main thread: " + ", ".join(f"{k} {v:.2f}" for k, v in longest))
    last = editor.last_frame()
    drawn = {k: last[k] for k in ("instances", "triangles", "clusters", "shadow_pages_drawn") if k in last}
    for k in ("assemblies", "scatter", "multisampled", "edge_pass", "samples"):
        if isinstance(last.get(k), (dict, int, float)):
            drawn[k] = last[k]
    print(f"chop_probe: {label}: drew {drawn}")
    voxels = last.get("voxels") or {}
    print(f"chop_probe: {label}: voxels " + ", ".join(
        f"{k} {voxels[k]:.2f}" if isinstance(voxels[k], float) else f"{k} {voxels[k]}"
        for k in ("cpu_ms", "changes_ms", "find_ms", "bricks_ms", "stalled_ms", "begun_here", "begun_rescued", "changes",
                  "marked", "pending", "rebuilds", "missing") if k in voxels))
    for frame in sorted(editor.slow, key=lambda f: -f["ms"])[:3]:
        longest = sorted(frame["phases"].items(), key=lambda x: -x[1])[:4]
        print(f"chop_probe: {label}: a {frame['ms']:.1f} ms frame: " + ", ".join(f"{k} {v:.1f}" for k, v in longest))
    return frame_stats(times)


def shade_parts(editor, tool, label):
    """Where the shading of the view as it stands goes: the GPU's passes with one render setting
    after another turned off (each put back), so the dear part of a wood of leaves names itself."""
    base = tool("get_render_settings")
    tries = [("as it is", {}), ("no multisampling", {"multisampling": False}),
             ("two surfaces a pixel", {"multisampling_surfaces": 2}), ("no shadows", {"shadows": False}),
             ("no contact shadows", {"contact_shadows": False}), ("no bounce light", {"gi": False}),
             ("no reflections", {"reflections": False}), ("no ambient occlusion", {"ambient_occlusion": False}),
             ("no air light", {"air_light": False}), ("plain white", {"debug_view": "lighting"})]
    for name, change in tries:
        back = {k: base[k] for k in change if k in base}
        if change and len(back) != len(change):
            print(f"chop_probe: {label}: {name}: no such setting")
            continue
        try:
            if change:
                tool("set_render_settings", change)
            editor.hover(40)
            passes = {k: v for k, v in editor.gpu_passes(30).items() if isinstance(v, (int, float))}
            last = editor.last_frame()
            longest = sorted(passes.items(), key=lambda x: -x[1])[:4]
            print(f"chop_probe: {label}: {name}: GPU {sum(passes.values()):.2f} ms: " +
                  ", ".join(f"{k} {v:.2f}" for k, v in longest) +
                  f"; multisampled {last.get('multisampled')}, edge pass {last.get('edge_pass')}, samples {last.get('samples')}")
        except RuntimeError as error:
            print(f"chop_probe: {label}: {name}: refused: {error}")
        finally:
            if back:
                tool("set_render_settings", back)


def forest(tool):
    try:
        return tool("get_physics").get("trees", {})
    except RuntimeError:
        return {}


def timed(tool, name, arguments):
    began = time.perf_counter()
    result = tool(name, arguments)
    return result, (time.perf_counter() - began) * 1000.0


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if not args:
        print(__doc__)
        return 2
    spacing = float(args[1]) if len(args) > 1 else 5.0
    half = float(args[2]) if len(args) > 2 else 120.0
    editor = Editor(args[0], os.environ.get("CHOP_EDITOR_OPTIONS", "").split(), "chop_probe", timeout=2400)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"chop_probe: {info['adapter']} ({info['backend']})")
        width, height = set_resolution(editor, *RESOLUTION)
        print(f"chop_probe: {width}x{height} pixels")
        tool("new_scene")
        ground = half + 200.0
        tool("create_terrain", {"from": [-ground, -ground], "to": [ground - 1, ground - 1], "samples": 32,
                                "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
        tool("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
        if "drop" in os.environ.get("CHOP_STEPS", "").split(","):
            tool("set_render_settings", ALL_ON)
            drop_step(editor, tool, os.environ["CHOP_ASSEMBLY"], tool("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0])
            warnings_said(tool)
            return 0
        plant(editor, tool, spacing, half)
        tool("set_render_settings", ALL_ON)
        y = tool("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
        tool("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [10.0, y + 1.7, 0.0]})
        settle(editor, 6000)
        scatter = tool("get_scatter")
        print(f"chop_probe: the scatter placed {scatter['points']} trees ({scatter['instances']} instances)")
        print(f"chop_probe: standing: {describe(frames(editor))}")
        own = os.environ.get("CHOP_ASSEMBLY")
        if own and not os.environ.get("CHOP_MATERIALS") and "import" in os.environ.get("CHOP_STEPS", "").split(","):
            import_behind(editor, own, True, "again in the wood")
            _, ms = timed(tool, "create_kit", {"name": "chop_own", "from_file": own, "sway": 0.1, "replace": True})
            print(f"chop_probe: import again in the wood, the editor waiting for it: {ms / 1000.0:.1f} s")
            settle(editor, 6000)
            print(f"chop_probe: standing after the imports: {describe(frames(editor))}")
        tool("simulate", {"on": True})
        settle(editor, 600)

        # --- one: find a trunk ahead by turning, then chop it blow by blow.
        aim = None
        for k in range(72):
            a = 2.0 * math.pi * k / 72.0
            d = [math.cos(a), 0.0, math.sin(a)]
            hit = tool("chop_tree", {"origin": [0.0, y + 1.1, 0.0], "direction": d, "reach": max(12.0, 2.0 * spacing), "damage": 0.001})
            if hit.get("tree"):
                aim = d
                break
        if "one" not in os.environ.get("CHOP_STEPS", "one").split(","):
            pass
        elif aim is None:
            print(f"chop_probe: WRONG: no trunk within {max(12.0, 2.0 * spacing):.0f} m of the camera to chop")
        else:
            at = hit["at"]
            tool("set_camera", {"position": [at[0] - aim[0] * 3.0 - aim[2] * 1.5, y + 1.7, at[2] - aim[2] * 3.0 + aim[0] * 1.5],
                                "look_at": [at[0], y + 1.1, at[2]]})
            blows, slow_command, slow_frame, felled = 0, 0.0, 0.0, False
            shots = {4: "stage4", 8: "stage8"}
            while blows < 200 and not felled:
                hit, ms = timed(tool, "chop_tree", {"origin": [0.0, y + 1.1, 0.0], "direction": aim, "reach": max(12.0, 2.0 * spacing)})
                blows += 1
                stats = frames(editor, 1)
                slow_command = max(slow_command, ms)
                slow_frame = max(slow_frame, stats["worst_ms"])
                if not hit.get("tree"):
                    print(f"chop_probe: WRONG: blow {blows} missed the tree it was notching")
                    break
                felled = hit.get("felled", False)
                if hit.get("stage") in shots:
                    name = shots.pop(hit["stage"])
                    tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_" + name})
                    if name == "stage8":
                        # The notch's wood from close by, on the side the blows come from.
                        tool("set_camera", {"position": [at[0] - aim[0] * 1.1, y + 1.6, at[2] - aim[2] * 1.1], "look_at": [at[0], y + 1.0, at[2]]})
                        editor.hover(3)
                        tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_notch_close"})
                        tool("set_camera", {"position": [at[0] - aim[0] * 3.0 - aim[2] * 1.5, y + 1.7, at[2] - aim[2] * 3.0 + aim[0] * 1.5],
                                            "look_at": [at[0], y + 1.1, at[2]]})
                if felled:
                    print(f"chop_probe: one: the felling blow took {ms:.1f} ms, the frames after {describe(stats)}")
            print(f"chop_probe: one: {blows} blows to fell it; slowest blow {slow_command:.1f} ms, "
                  f"slowest frame after a blow {slow_frame:.1f} ms")
            # The fall as a run of pictures from further back (a tree spinning about its own length
            # as it goes down shows in them: the crown's shape turns from one to the next).
            tool("set_camera", {"position": [at[0] - aim[0] * 14.0 - aim[2] * 9.0, y + 5.0, at[2] - aim[2] * 14.0 + aim[0] * 9.0],
                                "look_at": [at[0], y + 5.0, at[2]]})
            spins = []
            for k in range(12):
                editor.hover(6)
                spins.append(forest(tool).get("spin"))
                tool("capture_screenshot", {"max_width": 1920, "file_name": f"chop_fall{k:02d}"})
            print(f"chop_probe: one: the falling tree's turn about its own length, radians a second, picture by picture: "
                  f"{[round(v, 2) if isinstance(v, (int, float)) else v for v in spins]}; fastest ever "
                  f"{forest(tool).get('spin_peak')}")
            tool("set_camera", {"position": [at[0] - aim[0] * 3.0 - aim[2] * 1.5, y + 1.7, at[2] - aim[2] * 3.0 + aim[0] * 1.5],
                                "look_at": [at[0], y + 1.1, at[2]]})
            print(f"chop_probe: one: falling: {describe(frames(editor, 8))}")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_felled"})
            # The stump's cut wood from above it, and from a walker's eye beside it.
            tool("set_camera", {"position": [at[0] + 0.05, y + 2.6, at[2]], "look_at": [at[0], y + 1.0, at[2]]})
            editor.hover(3)
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_stump_top"})
            tool("set_camera", {"position": [at[0] + aim[2] * 1.6, y + 1.7, at[2] - aim[0] * 1.6], "look_at": [at[0], y + 1.0, at[2]]})
            editor.hover(3)
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_stump_side"})
            # The top lies toward the first blow: strike down along where it fell.
            logged = False
            # (Where it lies is the simulation's business: looked for all round the stump.)
            misses = []
            where = None
            spots = [(r, 2.0 * math.pi * k / 24.0) for r in range(2, 12) for k in range(24)]
            for r, turn in spots:
                origin = [at[0] + r * math.cos(turn), y + 6.0, at[2] + r * math.sin(turn)]
                where = [round(origin[0] - at[0], 1), round(origin[2] - at[2], 1)]
                for _ in range(4):
                    hit, ms = timed(tool, "chop_tree", {"origin": origin, "direction": [0.0, -1.0, 0.0], "reach": 8.0})
                    if not hit.get("tree"):
                        if hit.get("hit") and abs(hit["at"][1] - y) > 0.05:
                            misses.append([round(v, 2) for v in hit["at"]])
                        break
                    if hit.get("logged"):
                        logged = True
                        stats = frames(editor, 1)
                        print(f"chop_probe: one: the blow that cut it into logs took {ms:.1f} ms, the frames after "
                              f"{describe(stats)}; struck {where} m from the stump (the blows came along "
                              f"{[round(aim[0], 2), round(aim[2], 2)]})")
                        break
                if logged:
                    break
            if not logged:
                print("chop_probe: WRONG: the fallen top was not cut into logs (not found by the blows from above?); "
                      f"struck above the ground but no tree: {misses[:8]}")
            print(f"chop_probe: one: logs rolling: {describe(frames(editor, 8))}; forest {forest(tool)}")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_logs"})
            # The logs' ends: from four sides of where the top was struck, low and near.
            if logged and where is not None:
                for k in range(4):
                    turn = 0.5 * math.pi * k + 0.4
                    sx, sz = at[0] + where[0], at[2] + where[1]
                    tool("set_camera", {"position": [sx + 3.0 * math.cos(turn), y + 1.0, sz + 3.0 * math.sin(turn)], "look_at": [sx, y + 0.4, sz]})
                    editor.hover(3)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"chop_log_ends{k}"})

        # --- many: lines of blows across the wood fell every tree they meet.
        steps = os.environ.get("CHOP_STEPS", "one,many,keep").split(",")
        if "many" in steps:
            # The two views the felled wood is timed from, timed first with every tree standing.
            tool("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [10.0, y + 1.0, 4.0]})
            settle(editor, 600)
            measure(editor, "many: on the ground, before")
            tool("set_camera", {"position": [-half * 0.5, y + 40.0, -half * 0.5], "look_at": [0.0, y, 0.0]})
            settle(editor, 1500)
            measure(editor, "many: from above, before")
            if "shade" in steps:
                shade_parts(editor, tool, "shade: from above")
            began = time.perf_counter()
            felled, blows, slowest = 0, 0, 0.0
            recorded = editor.begin_frames()
            times = []
            reach = min(half, 60.0)
            z = -reach
            while z <= reach:
                x = -reach
                while x < reach:
                    hit, ms = timed(tool, "chop_tree", {"origin": [x, y + 1.1, z], "direction": [1.0, 0.0, 0.0],
                                                        "reach": 8.0, "damage": 1.0e6})
                    blows += 1
                    slowest = max(slowest, ms)
                    if hit.get("tree") and hit.get("felled"):
                        felled += 1
                        x = hit["at"][0] + 0.6
                    elif hit.get("hit"):
                        x = hit["at"][0] + 0.6
                    else:
                        x += 8.0
                times, recorded = editor.read_frames(times, recorded)
                z += 1.0
            editor.end_frames(times)
            print(f"chop_probe: many: {felled} trees chopped down by {blows} blows in {time.perf_counter() - began:.0f} s; "
                  f"slowest blow {slowest:.1f} ms; frames meanwhile {describe(frame_stats(times))}")
            for frame in sorted(editor.slow, key=lambda f: -f["ms"])[:5]:
                longest = sorted(frame["phases"].items(), key=lambda v: -v[1])[:5]
                print(f"chop_probe: many: chopping: a {frame['ms']:.1f} ms frame: " + ", ".join(f"{k} {v:.1f}" for k, v in longest))
            print(f"chop_probe: many: the falling trees' fastest turn about their own length: {forest(tool).get('spin_peak')} "
                  f"radians a second")
            print(f"chop_probe: many: falling: {describe(frames(editor, 12))}; forest {forest(tool)}")
            measure(editor, "many: from above, felled")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_many_felled"})
            began = time.perf_counter()
            logged, slowest = 0, 0.0
            recorded = editor.begin_frames()
            times = []
            z = -reach
            while z <= reach:
                x = -reach
                while x <= reach:
                    hit, ms = timed(tool, "chop_tree", {"origin": [x, y + 6.0, z], "direction": [0.0, -1.0, 0.0],
                                                        "reach": 8.0, "damage": 1000.0})
                    slowest = max(slowest, ms)
                    logged += 1 if hit.get("logged") else 0
                    x += 1.5
                times, recorded = editor.read_frames(times, recorded)
                z += 1.5
            editor.end_frames(times)
            print(f"chop_probe: many: {logged} tops cut into logs in {time.perf_counter() - began:.0f} s; slowest blow "
                  f"{slowest:.1f} ms; frames meanwhile {describe(frame_stats(times))}")
            print(f"chop_probe: many: logs rolling: {describe(frames(editor, 12))}; forest {forest(tool)}")
            measure(editor, "many: from above, logs")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_many_logs"})
            tool("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [10.0, y + 1.0, 4.0]})
            settle(editor, 600)
            measure(editor, "many: on the ground, among the stumps")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_many_ground"})

        # --- keep: the damage kept, the simulation stopped: stumps and tops stay.
        if "keep" in steps:
            before = forest(tool)
            kept, ms = timed(tool, "keep_damage", {})
            tool("simulate", {"on": False})
            settle(editor, 600)
            after = forest(tool)
            print(f"chop_probe: keep: keep_damage took {ms:.0f} ms; chopped before {before.get('chopped')}, "
                  f"after stopping {after.get('chopped')}, fallen {after.get('fallen')}")
            if before.get("chopped") and not after.get("chopped"):
                print("chop_probe: WRONG: kept damage lost the chopped trees' stumps")
            tool("capture_screenshot", {"max_width": 3840, "file_name": "chop_kept"})
        warnings_said(tool)
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
