#!/usr/bin/env python3
"""Drives the editor over MCP the way Claude Code does, and checks the answers.

    python3 tools/mcp_smoke.py <path to giant_editor> [editor options...]

Starts the editor with --mcp, then: initialize, tools/list, change the
background colour, undo it, read the log, and quit. Then starts it again and
closes the connection, which must close the editor too, and once more as a
client that crashes with requests in flight. Fails (exit 1) on any
wrong answer, or if the editor does not exit cleanly.
"""
import base64
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

from gate_common import decode_png
from gate_person import write_person
from n1_gate import ENTITIES, STREET_X, build_gate_scene, flight_path

TIMEOUT = 6000  # seconds for the whole run (the gates are heavy on the software renderer with GPU validation: 1400 s on the faster Windows CI runners and 2900 s on the slower by 2026-11-28, edge multisampling in; 4480 to 4540 s on Windows CI by 2026-12-24; each gate prints its time)
LATE_READ_SECONDS = 2.0  # how late late_reader_gate reads a reply


def build_scene(tool, call, check):
    """N0's gate: build and light a scene through MCP alone, then save, load and undo."""
    tool("new_scene")
    check(tool("list_entities")["count"] == 0, "new scene is empty")
    made = tool("create_entities", {"entities": [
        {"name": "Ground", "shape": "plane", "scale": [200, 1, 200],
         "base_color": [0.3, 0.45, 0.25], "roughness": 0.95},
        {"name": "Tower", "shape": "cube", "position": [0, 2, 0], "scale": [2, 4, 2],
         "base_color": [0.8, 0.3, 0.2]},
        {"name": "Ball", "shape": "sphere", "position": [3, 1, 0], "scale": [2, 2, 2],
         "base_color": [0.9, 0.8, 0.5], "metallic": 1, "roughness": 0.2},
    ]})
    ids = made["ids"]
    check(len(ids) == 3 and len(set(ids)) == 3, "three entities with their own ids")
    listed = tool("list_entities")
    check([e["name"] for e in listed["entities"]] == ["Ground", "Tower", "Ball"], "outliner order")

    lighting = tool("set_lighting", {"sun_elevation_degrees": 35, "sun_azimuth_degrees": 220,
                                     "sun_intensity": 4})
    check(lighting["sun_intensity"] == 4 and lighting["exposure"] == 1, "lighting set, rest kept")
    camera = tool("set_camera", {"position": [8, 5, 10], "look_at": [0, 1.5, 0]})
    check(abs(camera["yaw"] - 38.66) < 0.1 and camera["pitch"] < -10, f"camera aimed, got {camera}")

    tower = tool("set_entity", {"id": ids[1], "base_color": [0.2, 0.3, 0.8],
                                "rotation": {"yaw": 30}})
    check(tower["base_color"] == [0.2, 0.30000001192092896, 0.800000011920929]
          or abs(tower["base_color"][2] - 0.8) < 1e-6, "colour changed")
    check(abs(tower["rotation"]["yaw"] - 30) < 1e-3, "rotated")
    check(tower["position"] == [0, 2, 0], "untouched fields stay")
    tool("undo")
    check(abs(tool("get_entity", {"id": ids[1]})["base_color"][0] - 0.8) < 1e-6, "undo set_entity")
    tool("redo")
    before_camera = tool("get_camera")
    refused = call("tools/call", {"name": "set_camera", "arguments": {
        "position": [1, 1, 1], "look_at": [1, 1, 1], "vertical_fov_degrees": 20}})
    check(refused.get("isError") is True and tool("get_camera") == before_camera,
          "a refused set_camera leaves the camera alone")
    missing = call("tools/call", {"name": "set_entity", "arguments": {"id": 999999}})
    check(missing.get("isError") is True, "unknown id is a tool error")

    # CPU culling gives exact counts on the frame itself (GPU counts arrive
    # late, and the null backend runs no shaders).
    tool("set_render_settings", {"gpu_culling": False})
    for _ in range(3):
        call("ping")  # let a frame render the scene
    info = tool("get_engine_info")
    check(info["last_frame"]["scene_instances"] == 3, f"3 instances drawn, got {info['last_frame']}")
    check(info["window"]["background"] is ("--background" in sys.argv[2:]),
          f"the window says whether it was opened with --background, got {info['window']}")
    check(info["last_frame"]["scene_draws"] == 3, "one raster pass, multisampling's sorting and one shading pass")
    gpu_passes = [p["name"] for p in info["gpu"]["passes"]]
    check(all(name in gpu_passes for name in ("raster", "shading", "UI")),
          f"GPU passes timed, got {info['gpu']}")
    check(info["gpu"]["frame_ms"] >= 0 and all(p["ms"] >= 0 for p in info["gpu"]["passes"]),
          "GPU times are not negative")
    # Each frame's main-thread time by phase: the last 10 frames in full.
    recorded = info["frame_times"]["recorded"]
    check("phases" not in info["frame_times"], "phases only when asked")
    timed = tool("get_engine_info", {"phases_since": recorded - 10, "phases_over_ms": 0})["frame_times"]
    phases = timed["phases"]
    check(phases["since"] == recorded - 10 and phases["frames"] >= 10, f"the frames asked for: {phases}")
    check(all(name in phases["typical"] for name in ("mcp", "ui", "physics", "scene", "render", "ui_draw",
                                                     "render/voxels", "render/shading", "end_frame",
                                                     "streaming", "tail", "terrain", "terrain/changes",
                                                     "terrain/uploads", "terrain/swaps", "terrain/starts",
                                                     "terrain/paint")),
          f"the frame's phases, got {sorted(phases['typical'])}")
    check(len(phases["slow"]) == phases["frames"], "every frame over 0 ms is given in full")
    check(phases["typical"]["render"] > 0, "rendering a scene takes time")
    for frame in phases["slow"]:
        p = frame["phases"]
        check(all(t >= 0 for t in p.values()) and frame["cpu_ms"] >= 0, f"no negative times: {frame}")
        # The renderer's parts lie within render (rounding and parts under
        # 0.05 ms left out: a little slack).
        parts = sum(t for n, t in p.items() if n.startswith("render/"))
        check(parts <= p.get("render", 0) + 0.1, f"the renderer's parts fit within render: {frame}")
        ground = sum(t for n, t in p.items() if n.startswith("terrain/"))
        check(ground <= p.get("terrain", 0) + 0.1, f"the terrain's parts fit within terrain: {frame}")
        # The phases cover the frame: together close to its wall-clock time.
        whole = sum(t for n, t in p.items() if "/" not in n)
        check(abs(whole - frame["ms"]) <= 1.0 + 0.02 * frame["ms"],
              f"the phases add up to the frame time: {whole} vs {frame}")
        check(frame["cpu_ms"] <= 1.1 * frame["ms"] + 1.0, f"no more CPU than wall time: {frame}")
    tool("set_render_settings", {"gpu_culling": True})
    shot = call("tools/call", {"name": "capture_screenshot",
                               "arguments": {"max_width": 800, "file_name": "mcp_scene"}})
    check(not shot.get("isError"), "scene screenshot taken")
    if info["backend"] != "null":
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height // 2  # the tower, in the middle of the view
        r, g, b, _ = pixels[(y * width + x) * 4:(y * width + x) * 4 + 4]
        check(b > r and (r, g, b) != (108, 157, 219), f"the tower is drawn, got {(r, g, b)}")

    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "town.scene.json")
        saved = tool("save_scene", {"path": path})
        check(saved["entities"] == 3 and os.path.isfile(path), "scene saved")
        tool("delete_entities", {"ids": [ids[0], ids[0]]})  # listed twice is fine
        check(tool("list_entities")["count"] == 2, "deleted")
        tool("undo")
        check(tool("list_entities")["entities"][0]["id"] == ids[0], "undo puts it back in place")
        tool("new_scene")
        check(tool("list_entities")["count"] == 0, "cleared")
        check(tool("load_scene", {"path": path})["entities"] == 3, "scene loaded")
        check(tool("get_lighting")["sun_intensity"] == 4, "lighting loaded")
        tool("undo")
        check(tool("list_entities")["count"] == 0, "undo the load")
        tool("undo")
        check(tool("list_entities")["count"] == 3, "undo the new scene")
        bad_path = os.path.join(folder, "bad.scene.json")
        with open(bad_path, "w", encoding="utf-8") as bad:
            bad.write('{"format": "giant-scene", "version": 1, "entities": [{"id": 1, "shap": 2}]}')
        bad = call("tools/call", {"name": "load_scene", "arguments": {"path": bad_path}})
        check(bad.get("isError") is True and "shap is not a known key" in bad["content"][0]["text"],
              "a broken scene file is refused with the reason")
        check(tool("list_entities")["count"] == 3, "a failed load changes nothing")
    # Hair: put on a ball it grows on a worker and is handed to the renderer.
    tool("new_scene")
    head = tool("create_entity", {"shape": "sphere", "position": [0, 1, 0], "scale": [0.2, 0.2, 0.2],
                                  "hair": {"on": True, "strands": 400, "guides": 16, "length": 0.2}})["id"]
    hair = tool("get_hair", {"id": head, "wait": True})
    check(hair["wearing"] == 1 and hair["grown"] == 1 and hair["hair"]["strands"] == 400
          and hair["hair"]["guides"] == 16 and hair["hair"]["problem"] == "", "hair grows on an entity")
    check(abs(tool("get_entity", {"id": head})["hair"]["length"] - 0.2) < 1e-6, "an entity keeps its hair's settings")
    tool("undo")
    check(tool("get_hair")["wearing"] == 0, "undo takes the hair with its entity")
    # People: places and people are world data made by command (a look needs a character's file).
    tool("create_place", {"name": "inn", "position": [4, 0, 4], "tags": ["home"]})
    check(tool("get_places", {"tag": "home"})["count"] == 1, "a place is made and found by its tag")
    nobody = call("tools/call", {"name": "create_people", "arguments": {"people": [{"look": "villager", "home": "inn"}]}})
    check(nobody.get("isError") is True and "no person look" in nobody["content"][0]["text"],
          "people of a look that is not there are refused")
    check(tool("get_people")["total"] == 0 and tool("get_person_looks")["person_looks"] == [], "nobody yet")
    near = tool("set_people_settings", {"embody_distance": 40})
    check(near["on"] is True and near["embody_distance"] == 40 and near["release_distance"] == 80
          and near["embodied"] == 0, "the people near the camera: settings kept, nobody to embody")
    tool("set_people_settings", {"embody_distance": 60})
    # Routines: what people do through the day, made by command and found by the hour.
    day = tool("set_routine", {"name": "day", "entries": [
        {"from": 7, "activity": "work", "at": "tag", "name": "work", "speed": 1.6},
        {"from": 12, "activity": "eat", "at": "place", "name": "inn"},
        {"from": 21, "activity": "sleep", "at": "home"}]})
    check(len(day["entries"]) == 3 and day["people"] == 0, "a routine is made")
    hours = tool("get_routines", {"hour": 3})["routines"]
    check(len(hours) == 1 and hours[0]["now"] == 2, "before the first entry begins the last still holds")
    lost = call("tools/call", {"name": "set_routine", "arguments": {"name": "bad", "entries": [
        {"from": 9, "activity": "eat", "at": "place", "name": "nowhere"}]}})
    check(lost.get("isError") is True and "no place" in lost["content"][0]["text"], "a routine naming a place not there is refused")
    # Behaviours: what people do as things happen, a small state machine made by command.
    wary = tool("set_behaviour", {"name": "wary", "states": [
        {"name": "day", "transitions": [{"to": "flee", "when": [{"is": "sensed", "kind": "shot"}]}]},
        {"name": "flee", "activity": "flee", "at": "home", "speed": 5,
         "transitions": [{"to": "day", "when": [{"is": "after", "value": 60}, {"is": "alarm_under", "value": 0.1}]}]}]})
    check(len(wary["states"]) == 2 and wary["people"] == 0, "a behaviour is made")
    stuck = call("tools/call", {"name": "set_behaviour", "arguments": {"name": "bad", "states": [
        {"name": "a", "transitions": [{"to": "b", "when": [{"is": "arrived"}]}]}]}})
    check(stuck.get("isError") is True and "state of the behaviour" in stuck["content"][0]["text"],
          "a transition to a state not there is refused")
    check(tool("get_behaviours")["behaviours"][0]["states"][1]["at"] == "home", "the behaviour is listed")
    events = tool("get_person_events", {"limit": 8})
    check(events["events"] == [] or events["events"][0]["serial"] >= events["oldest"], "what people did is listed")
    tool("undo")
    check(tool("get_behaviours")["behaviours"] == [], "undo takes the behaviour")
    tool("undo")
    check(tool("get_routines")["routines"] == [], "undo takes the routine")
    tool("undo")
    check(tool("get_places")["total"] == 0, "undo takes the place")
    # Routes: a road laid, a path branching from it, and the way found along them.
    road = tool("create_route", {"points": [[0, 0, 0], [80, 0, 0], [160, 0, 0]], "kind": "road"})["nodes"]
    lane = tool("create_route", {"points": [[80, 0, 0.5], [80, 0, 90]]})["nodes"]
    check(lane[0] == road[1] and tool("get_routes", {"limit": 0})["links"] == 3, "a path joins the road where they meet")
    way = tool("get_route", {"from": [1, 0, 1], "to": [81, 0, 88]})
    check(way["found"] and way["nodes"] == [road[0], road[1], lane[1]] and abs(way["length"] - 170) < 0.01,
          "the way is found along the road and up the path")
    # Travel: nobody travels unless the physics simulates, and only people there are sent.
    travel = tool("get_travel")
    check(travel["running"] is False and travel["trips"] == 0, "nobody travels while the simulation is off")
    stay = call("tools/call", {"name": "send_person", "arguments": {"id": 1, "to": [80, 0, 90]}})
    check(stay.get("isError") is True and "not simulating" in stay["content"][0]["text"],
          "a person is only sent while simulating")
    tool("undo")
    tool("undo")
    check(tool("get_routes", {"limit": 0})["nodes"] == 0, "undo takes the routes")
    tool("new_scene")  # leave the default empty scene for the checks after this


def unseen_frames_gate(tool, call, check):
    """Minimised with this client driving it, the editor's frames go on unseen: they are counted, ground
    made meanwhile is built, a screenshot is taken, and the window is drawn to again once restored. (It
    once idled there: the world never streamed in and whatever waited on frames hung.)"""

    def counts():
        info = tool("get_engine_info")
        return info["frame_times"]["recorded"], info["window"]["unseen_frames"], info["window"]["minimized"]

    before = counts()
    check(not before[2], f"the window starts restored, got {before}")
    check(tool("set_window_minimized", {"on": True})["requested"] is True, "asked to minimise")
    for _ in range(10):
        call("ping")
    if not counts()[2]:
        # (A hidden window on a real desktop may not minimise; SDL's dummy driver, which the tests
        # run on elsewhere, keeps the state itself.)
        print("mcp_smoke: the window did not minimise here; unseen frames not tried")
        tool("set_window_minimized", {"on": False})
        return
    tool("new_scene")
    tool("create_terrain", {"from": [-128, -128], "to": [127, 127], "samples": 64})
    built = {}
    for _ in range(400):
        call("ping")
        built = tool("get_terrain").get("meshes", {})
        if built.get("built", 0) >= 16 and not built.get("building"):
            break
    during = counts()
    check(during[2], f"still minimised, got {during}")
    check(during[0] >= before[0] + 10 and during[1] >= before[1] + 10, f"frames go on unseen, got {before} then {during}")
    check(built.get("built", 0) >= 16 and not built.get("building"), f"the ground is built behind a minimised window, got {built}")
    tool("capture_screenshot", {"max_width": 64})
    check(tool("set_window_minimized", {"on": False})["requested"] is False, "asked to restore")
    for _ in range(10):
        call("ping")
    restored = counts()
    for _ in range(10):
        call("ping")
    after = counts()
    check(not after[2] and after[0] >= restored[0] + 5 and after[1] == restored[1],
          f"drawn to the window again, got {restored} then {after}")
    tool("new_scene")


def world_gate(tool, call, check):
    """A world streamed by cell: saved, opened, loaded around the camera, let go far off.
    Terrain tiles are saved in their cell's file and stream with it."""
    with tempfile.TemporaryDirectory() as folder:
        world = os.path.join(folder, "valley")
        tool("create_entities", {"entities": [{"name": "near", "position": [5, 0.5, 5]},
                                              {"name": "near", "position": [70, 0.5, 5]},
                                              {"name": "far", "position": [6000, 0.5, 5]}]})
        tool("create_terrain", {"from": [0, 0], "to": [10, 10], "samples": 8, "height": 1})
        tool("create_terrain", {"from": [6000, 0], "to": [6010, 10], "height": 2})
        made = tool("save_world", {"folder": world})
        check(made["cells_written"] == 3 and made["cells"] == 3, f"world saved, got {made}")
        # The far ground: a level-1 chunk over each tile, and the level-2 chunk at the origin
        # (the far tile is not at one of level 2's sample points, 128 m apart).
        check(made["chunks_written"] == 3, f"far ground chunks written, got {made}")
        check(tool("get_world")["ground"] == 2, "two cells' files hold ground")
        tool("set_camera", {"position": [10, 5, 30], "look_at": [10, 0, 0]})
        opened = tool("open_world", {"folder": world})
        check(opened["cells"] == 3 and tool("list_entities")["count"] == 0, "world opened, nothing loaded yet")
        info = {}
        for _ in range(200):
            info = tool("get_world")
            if info["loaded"] == 2 and info["reading"] == 0 and info["waiting"] == 0:
                break
        check(info["loaded"] == 2 and info["entities"] == 2, f"the near cells load, got {info}")
        ground = tool("get_terrain", {"points": [[5, 5], [6005, 5]]})
        check(ground["tiles"] == 1 and ground["samples"] == 8 and ground["heights"] == [1, None],
              f"the near tile loads with its cell, got {ground}")
        saved = tool("save_game", {"slot": "smoke", "wait": True})
        check(saved["saves"] == 1 and saved["error"] == "", f"a game saved beside the world, got {saved}")
        slots = tool("list_saves")["slots"]
        check(len(slots) == 1 and slots[0]["name"] == "smoke" and slots[0]["of_this_world"], f"listed, got {slots}")
        loaded = tool("load_game", {"slot": "smoke", "wait": True})
        check(loaded["loads"] == 1 and loaded["doing"] == "", f"the game loaded, got {loaded}")
        auto = tool("set_autosave", {"seconds": 0})
        check(auto["autosave_seconds"] == 0 and auto["autosaves"] == 0, f"autosave off, got {auto}")
        tool("close_game")
        tool("delete_save", {"slot": "smoke", "wait": True})
        check(tool("list_saves")["slots"] == [], "the save deleted")
        far = {}
        for _ in range(300):
            far = tool("get_world")["far_ground"]
            if far["levels"][0]["drawn"] == 1:
                break
        check(far["levels"][0]["files"] == 2 and far["levels"][0]["loaded"] == 2 and far["levels"][1]["files"] == 1
              and far["levels"][0]["drawn"] == 1 and far["failed"] == 0,
              f"the far tile's chunk draws as far ground, the near one as its full tile, got {far}")
        tool("set_camera", {"position": [6000, 5, 30], "look_at": [6000, 0, 0]})
        for _ in range(200):
            info = tool("get_world")
            if info["loaded"] == 1 and info["entities"] == 1:
                break
        check(info["loaded"] == 1 and info["entities"] == 1 and info["unsaved_cells"] == 0,
              f"far off, the far cell loads and the near ones go, got {info}")
        ground = tool("get_terrain", {"points": [[5, 5], [6005, 5]]})
        check(ground["tiles"] == 1 and ground["heights"] == [None, 2] and info["tiles_unloaded"] == 1,
              f"the far tile comes, the near one goes, got {ground} and {info}")
    tool("new_scene")


def write_bumpy_sphere_glb(path, segments=256, rings=128):
    """A 1 m wide sphere with bumps, about 65 000 triangles: dense enough for LOD."""
    import math
    positions, normals, indices = [], [], []
    for r in range(rings + 1):
        theta = math.pi * r / rings
        for s in range(segments + 1):
            phi = 2 * math.pi * s / segments
            n = (math.sin(theta) * math.cos(phi), math.cos(theta), -math.sin(theta) * math.sin(phi))
            bump = 0.5 + 0.02 * math.sin(phi * 12) * math.sin(theta * 9)
            positions.append(tuple(c * bump for c in n))
            normals.append(n)
    row = segments + 1
    for r in range(rings):
        for s in range(segments):
            a = r * row + s
            b, c, d = a + row, a + row + 1, a + 1
            if r != 0:
                indices += [a, b, d]
            if r != rings - 1:
                indices += [d, b, c]
    vertex_bytes = b"".join(struct.pack("<6f", *p, *n) for p, n in zip(positions, normals))
    index_bytes = struct.pack(f"<{len(indices)}I", *indices)
    gltf = {
        "asset": {"version": "2.0"}, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2}]}],
        "buffers": [{"byteLength": len(vertex_bytes) + len(index_bytes)}],
        "bufferViews": [{"buffer": 0, "byteLength": len(vertex_bytes), "byteStride": 24},
                        {"buffer": 0, "byteOffset": len(vertex_bytes), "byteLength": len(index_bytes)}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": len(positions), "type": "VEC3",
             "min": [-0.52, -0.52, -0.52], "max": [0.52, 0.52, 0.52]},
            {"bufferView": 0, "byteOffset": 12, "componentType": 5126, "count": len(positions),
             "type": "VEC3"},
            {"bufferView": 1, "componentType": 5125, "count": len(indices), "type": "SCALAR"}],
    }
    text = json.dumps(gltf).encode()
    text += b" " * (-len(text) % 4)
    binary = vertex_bytes + index_bytes
    binary += b"\0" * (-len(binary) % 4)
    with open(path, "wb") as out:
        out.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(binary)))
        out.write(struct.pack("<II", len(text), 0x4E4F534A) + text)
        out.write(struct.pack("<II", len(binary), 0x004E4942) + binary)
    return len(indices) // 3


def lod_gate(tool, call, check):
    """N1 part 2: import a dense mesh and see its detail follow distance."""
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "bumpy.glb").replace("\\", "/")
        triangles = write_bumpy_sphere_glb(path)
        mesh = tool("import_mesh", {"path": path})
        check(mesh["triangles"] == triangles and mesh["levels"] >= 4,
              f"mesh imported with a LOD hierarchy, got {mesh}")
        check(mesh["coarsest_triangles"] < triangles // 50, "the coarsest level is small")
        tool("new_scene")
        rock = tool("create_entity", {"mesh": path, "scale": [10, 10, 10]})
        check(rock["shape"] == "mesh", "entity draws the mesh")

        def triangles_from(distance, frames=6):  # streaming loads detail over frames
            tool("set_camera", {"position": [0, 0, distance], "look_at": [0, 0, 0]})
            for _ in range(frames):
                call("ping")  # let a frame render
            return tool("get_render_settings")["last_frame"]

        backend = tool("get_engine_info")["backend"]
        if backend != "null":
            # GPU culling (the default): the same cut, counted on the GPU a
            # few frames late. Occlusion off, so it matches the CPU's cut.
            tool("set_render_settings", {"occlusion_culling": False})
            gpu = triangles_from(9, frames=16)
            tool("set_render_settings", {"gpu_culling": False})
            cpu = triangles_from(9)
            check(gpu["from_gpu"] and not gpu["overflow"], f"GPU counts arrive: {gpu}")
            check(abs(gpu["triangles"] - cpu["triangles"]) <= cpu["triangles"] // 20,
                  f"the GPU cut matches the CPU's: {gpu} vs {cpu}")
            tool("set_render_settings", {"gpu_culling": True, "occlusion_culling": True})
            occluded = triangles_from(9, frames=16)
            check(0 < occluded["triangles"] <= gpu["triangles"],
                  f"occlusion culling only removes: {occluded} vs {gpu}")
        tool("set_render_settings", {"gpu_culling": False})  # exact counts, every backend
        near = triangles_from(9)
        mid = triangles_from(60)
        far = triangles_from(3000)
        check(near["triangles"] > mid["triangles"] > far["triangles"] > 0,
              f"detail drops with distance: {near}, {mid}, {far}")
        check(near["triangles"] <= triangles, "never more than the file has")
        tool("set_camera", {"position": [0, 0, 60], "look_at": [0, 0, 0]})
        tool("set_render_settings", {"debug_view": "lod_levels", "gpu_culling": True})
        shot = call("tools/call", {"name": "capture_screenshot",
                                   "arguments": {"max_width": 800, "file_name": "mcp_lod_levels"}})
        check(not shot.get("isError"), "LOD view screenshot taken")
        tool("set_render_settings", {"debug_view": "lit", "lod_error_pixels": 1,
                                     "gpu_culling": True})
        scene_path = os.path.join(folder, "rock.scene.json")
        tool("save_scene", {"path": scene_path})
        tool("new_scene")
        check(tool("load_scene", {"path": scene_path})["entities"] == 1, "mesh scene loads")
        check(tool("list_entities", {"full": True})["entities"][0]["mesh"] == path, "path kept")
        missing = call("tools/call", {"name": "create_entity",
                                      "arguments": {"mesh": os.path.join(folder, "nope.glb")}})
        check(missing.get("isError") is True, "a missing file is a tool error")
    tool("new_scene")


def kit_gate(tool, call, check):
    """N1 part 5: a kit placed hundreds of times, and a decal, in a fixed number of draws."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [400, 1, 400],
                           "base_color": [0.3, 0.3, 0.3], "roughness": 0.9})
    kit = tool("create_kit", {"name": "house", "pieces": [
        {"name": "walls", "shape": "cube", "position": [0, 1.5, 0], "scale": [4, 3, 5],
         "base_color": [0.8, 0.75, 0.6]},
        {"name": "roof", "shape": "cube", "position": [0, 3.3, 0], "scale": [4.4, 0.6, 5.4],
         "base_color": [0.5, 0.15, 0.1]},
        {"name": "door", "shape": "cube", "position": [0, 1, 2.51], "scale": [1, 2, 0.05],
         "base_color": [0.3, 0.2, 0.1]},
        {"name": "dirt", "shape": "decal", "position": [0, 0, 3.5], "scale": [3, 1, 2],
         "base_color": [0.1, 0.08, 0.05], "decal": {"shape": "splat", "seed": 3}},
    ]})
    check(kit["pieces"] == 4 and kit["placements"] == 0, f"kit made, got {kit}")
    town = [{"kit": "house", "position": [x * 9.0 - 90, 0, -z * 9.0 - 10]} for x in range(20) for z in range(10)]
    placed = tool("create_entities", {"entities": town})
    check(len(placed["ids"]) == 200, "200 houses placed")
    check(tool("list_kits")["kits"][0]["placements"] == 200, "the kit knows its placements")
    tool("create_entity", {"name": "Glow", "shape": "decal", "position": [0, 0, -6], "scale": [8, 1, 8],
                           "base_color": [0, 0, 0], "emissive": [1, 0, 0], "decal": {"shape": "disc"}})
    tool("set_camera", {"position": [0, 6, 2], "look_at": [0, 0, -6]})
    tool("set_render_settings", {"gpu_culling": False})
    for _ in range(4):
        call("ping")
    frame = tool("get_render_settings")["last_frame"]
    check(frame["draws"] == 3, f"600 cubes still take one raster pass, multisampling's sorting and one shading pass, got {frame}")
    check(frame["materials"] == 4, f"the town shares 4 materials, got {frame['materials']}")
    check(frame["decals"] >= 2 and not frame["decal_overflow"], f"decals in view, got {frame}")
    tool("set_render_settings", {"gpu_culling": True})
    shot = call("tools/call", {"name": "capture_screenshot",
                               "arguments": {"max_width": 800, "file_name": "mcp_kits"}})
    check(not shot.get("isError"), "town screenshot taken")
    if tool("get_engine_info")["backend"] != "null":
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        # The glowing decal is where the camera looks (as the tower check).
        x, y = width // 2, height // 2
        r, g, b, _ = pixels[(y * width + x) * 4:(y * width + x) * 4 + 4]
        # Red well above the rest (the tone mapper whitens bright highlights).
        check(r > 150 and r - g > 60 and r - b > 60, f"the decal glows red on the ground, got {(r, g, b)}")
    tool("undo")  # the decal
    check(tool("list_entities")["count"] == 201, "undo removes the decal")
    tool("new_scene")


def voxel_gate(tool, call, check):
    """N2 part 2: the voxel copy of the scene builds around the camera, follows edits and
    shows in the voxel view."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [400, 1, 400],
                           "base_color": [0.3, 0.3, 0.3], "roughness": 0.9})
    block = tool("create_entity", {"name": "Block", "shape": "cube", "position": [0, 2, -10],
                                   "scale": [4, 4, 4], "base_color": [0.9, 0.05, 0.05]})["id"]
    tool("set_camera", {"position": [0, 3, 2], "look_at": [0, 2, -10]})
    # Sanitizer builds build bricks some 30x slower: a bigger budget settles them in time.
    # The voxel view is only shown for the screenshots: on the software GPU its ray march
    # takes long, and the voxel world builds whatever the view.
    tool("set_render_settings", {"voxel_ms_per_frame": 50})

    def settle():
        for _ in range(60):
            for _ in range(10):
                call("ping")
            voxels = tool("get_render_settings")["last_frame"]["voxels"]
            if voxels["pending"] == 0:
                return voxels
        return voxels

    voxels = settle()
    check(voxels["pending"] == 0 and voxels["bricks"] > 0 and not voxels["overflow"],
          f"the voxel world is built, got {voxels}")
    check(voxels["cpu_ms"] < 100, f"building keeps near its budget, got {voxels}")
    built = voxels["bricks"]

    def probe(position):  # the finest level holding the point
        levels = tool("probe_voxels", {"position": position})["levels"]
        return next((l["state"] for l in levels if l["state"] != "outside"), "outside")

    # The block's +X face (x = 2) and the ground are solid voxels; inside the block is empty.
    check(probe([2.05, 2.1, -10.1]) == "solid", "the block's side is in the voxel world")
    check(probe([0.1, 0.05, 0.1]) == "solid", "the ground is in the voxel world")
    check(probe([0.1, 2.1, -10.1]) == "empty", "the block is hollow (a shell of voxels)")

    def centre():
        tool("set_render_settings", {"debug_view": "voxels"})
        call("ping")
        shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 480}})
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height // 2
        tool("set_render_settings", {"debug_view": "lit"})
        return pixels[(y * width + x) * 4:(y * width + x) * 4 + 3]

    real = tool("get_engine_info")["backend"] != "null"
    if real:
        r, g, b = centre()
        check(r > 120 and r - g > 50 and r - b > 50, f"the voxel view shows the red block, got {(r, g, b)}")
    # Moving the block rebuilds only around it; the view follows.
    tool("set_entity", {"id": block, "position": [30, 2, -10]})
    voxels = settle()
    check(voxels["pending"] == 0 and abs(voxels["bricks"] - built) <= built // 4,
          f"the moved block is rebuilt where it went, got {voxels} (was {built} bricks)")
    check(probe([2.05, 2.1, -10.1]) == "empty", "the block's old place is empty")
    check(probe([32.05, 2.1, -10.1]) == "solid", "the block is in the voxel world where it went")
    check(probe([0.1, 0.05, 0.1]) == "solid", "the ground stayed")
    if real:
        r, g, b = centre()
        check(r - g < 30 and r - b < 30, f"the block's old place is no longer red, got {(r, g, b)}")
    tool("set_render_settings", {"voxel_ms_per_frame": 1})
    tool("new_scene")


def far_field_gate(tool, call, check):
    """N2 part 3: past the far-field distance small instances are not drawn as meshes; the
    voxel world shows them instead, lit like the meshes."""
    tool("new_scene")
    tool("set_camera", {"position": [0, 10, 0], "look_at": [0, 10, -600]})
    tool("create_entity", {"name": "Far block", "shape": "cube", "position": [0, 10, -600],
                           "scale": [30, 30, 30], "base_color": [0.9, 0.05, 0.05], "roughness": 0.9})
    tool("set_render_settings", {"voxel_ms_per_frame": 50, "far_field_distance": 300})

    def frame():
        for _ in range(60):
            for _ in range(10):
                call("ping")
            last = tool("get_render_settings")["last_frame"]
            if last["voxels"]["pending"] == 0:
                return last
        return last

    def centre():
        call("ping")
        shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 480}})
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height // 2
        return pixels[(y * width + x) * 4:(y * width + x) * 4 + 3]

    real = tool("get_engine_info")["backend"] != "null"
    last = frame()
    check(last["voxels"]["pending"] == 0, f"the voxel world is built, got {last['voxels']}")
    check(last["far_field"] == {"on": True, "culled": 1},
          f"the far block is left to the voxel world, got {last['far_field']}")
    if real:
        r, g, b = centre()
        check(r > 80 and r - g > 40 and r - b > 40, f"the far field shows the red block, got {(r, g, b)}")
    # Pushed out past the block, the distance gives it back to the meshes.
    tool("set_render_settings", {"far_field_distance": 3000})
    last = frame()
    check(last["far_field"] == {"on": True, "culled": 0}, f"the block is a mesh again, got {last['far_field']}")
    tool("set_render_settings", {"far_field_distance": 300, "voxel_far_field": False})
    last = frame()
    check(last["far_field"] == {"on": False, "culled": 0}, f"the far field turns off, got {last['far_field']}")
    if real:
        r, g, b = centre()
        check(r > 80 and r - g > 40 and r - b > 40, f"the mesh shows the red block, got {(r, g, b)}")
    tool("set_render_settings", {"voxel_ms_per_frame": 1, "far_field_distance": 3000, "voxel_far_field": True})
    tool("new_scene")


def terrain_gate(tool, call, check):
    """N3 part 4: terrain tiles are made by command, built off the main thread, drawn as
    meshes at every distance (never left to the far field) and undone in one step."""
    tool("new_scene")
    made = tool("create_terrain", {"from": [-64, -64], "to": [63, 63], "samples": 16,
                                   "hills": {"amplitude": 6, "size": 80, "seed": 2}})
    check(made["tiles"] == 4 and made["spacing"] == 4.0, f"four tiles made, got {made}")
    # A lone tile far out, past the far-field distance, beside a small block there.
    tool("create_terrain", {"from": [0, -1000], "to": [10, -990], "height": 0})
    tool("create_entity", {"name": "Far block", "shape": "cube", "position": [100, 5, -1000],
                           "scale": [10, 10, 10]})
    tool("set_terrain_material", {"base_color": [0.1, 0.6, 0.1], "roughness": 0.9})
    tool("set_render_settings", {"voxel_ms_per_frame": 50, "far_field_distance": 300})
    tool("set_camera", {"position": [0, 60, 40], "look_at": [0, 0, -40]})
    info = None
    for _ in range(200):
        call("ping")
        info = tool("get_terrain")
        if info["meshes"]["building"] == 0:
            break
    meshes = {k: v for k, v in info["meshes"].items() if k != "built"}  # built: ever, other gates too
    # Two triangles a square, and the edge walls, facing out of the tile: each edge's 16 steps
    # in spans of 2 (every 16 / 8th edge vertex locked), a span's outline (its 3 tops and 2
    # bottoms) cut into 3 triangles.
    # The lone tile a kilometre out is level: built from every 8th sample (coarse_far), its
    # edges still at every vertex (no neighbours: locked) with skirts. The four near ones whole.
    whole = 16 * 16 * 2 + 4 * (16 // 2) * 3
    check(meshes == {"tiles": 5, "building": 0, "restriding": 0, "coarse": 1, "coarse_far": True,
                     "triangles": 4 * whole + 192},
          f"every tile's mesh is built, the far one from fewer samples, got {info['meshes']}")
    height = tool("get_terrain", {"points": [[0, 0], [500, 500]]})["heights"]
    check(height[1] is None and abs(height[0]) <= 6, f"the ground's height is sampled, got {height}")
    # N3 part 5: a brush stroke raises the ground and is undone in one step.
    sculpted = tool("sculpt_terrain", {"op": "raise", "points": [[-20, 0], [20, 0]], "radius": 10,
                                       "strength": 3, "falloff": 0})
    raised = tool("get_terrain", {"points": [[0, 0]]})["heights"][0]
    # On the line between two rows of tiles: all four change; the middle gets every dab in reach.
    check(sculpted["tiles_changed"] == 4 and raised > height[0] + 3,
          f"the stroke raises the ground, got {sculpted} and {raised}")
    tool("undo")
    check(tool("get_terrain", {"points": [[0, 0]]})["heights"][0] == height[0], "undo puts the ground back")
    # A layer from a scan's folder: one that is not there is refused, and nothing changes.
    missing = call("tools/call", {"name": "set_terrain_layer_scan", "arguments": {"folder": "no/such/scan"}})
    check(missing.get("isError") is True, f"a scan folder that is not there is refused, got {missing}")
    # Photoreal 5c: a second layer painted on (drawn from the tiles' paint); undone, it goes.
    tool("set_terrain_layers", {"layers": [{"base_color": [0.1, 0.4, 0.1]}, {"base_color": [0.5, 0.1, 0.1],
                                                                             "min_height": 9000}]})
    painted = tool("paint_terrain", {"layer": 1, "points": [[-20, 0], [20, 0]], "radius": 10, "strength": 1,
                                     "falloff": 0})
    for _ in range(5):
        call("ping")  # frames draw the paint
    weights = tool("get_terrain", {"points": [[0, 0]]})
    check(painted["tiles_changed"] == 4 and weights["paint"][0][0] == 1 and weights["painted_tiles"] == 4,
          f"the layer is painted on, got {painted} and {weights}")
    tool("undo")
    check(tool("get_terrain")["painted_tiles"] == 0, "undo takes the paint off")
    tool("undo")  # the layers
    # A height map (16-bit RAW, 2 x 2: black then white rows) makes ground; undone too.
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "hills.r16")
        with open(path, "wb") as f:
            f.write(bytes([0, 0, 0, 0, 255, 255, 255, 255]))
        imported = tool("import_height_map", {"file": path, "from": [2000, 2000], "to": [2100, 2100],
                                              "low": 0, "high": 50})
    ramp = tool("get_terrain", {"points": [[2000, 2000], [2000, 2100]]})["heights"]
    check(imported["tiles"] == 4 and ramp[0] == 0 and abs(ramp[1] - 50) < 1e-3,
          f"the height map makes ground, got {imported} and {ramp}")
    tool("undo")
    check(tool("get_terrain")["tiles"] == 5, "undo takes the imported ground away")
    # N3 part 6: a scatter layer strews stones over the four tiles (a point every 8 m square),
    # placed on a worker; undone, they go.
    tool("add_scatter_layer", {"name": "stones", "items": [{"shape": "sphere", "scale": [0.5, 1]}],
                               "spacing": 8, "area": {"from": [-64, -64], "to": [64, 64]}})
    scatter = None
    for _ in range(200):
        call("ping")
        scatter = tool("get_scatter")
        if scatter["building"] == 0:
            break
    check(scatter["cells"] == 4 and scatter["points"] == 256 and scatter["layers"][0]["points"] == 256,
          f"the stones are placed, got cells {scatter['cells']}, points {scatter['points']}")
    # Far scatter: on by default; the stones here are near (drawn one by one), so it holds no tile for them.
    far = scatter["far"]
    check(far["on"] and far["radius"] == 8192 and far["tiles"] == 0 and far["far_field_from"] is None and far["budget_edge"] is None,
          f"far scatter is on and holds nothing near, got {far}")
    far = tool("set_far_scatter", {"on": False, "radius": 4096})
    check(not far["on"] and far["radius"] == 4096, f"far scatter is set, got {far}")
    tool("set_far_scatter", {"on": True, "radius": 8192})
    tool("undo")
    for _ in range(200):
        call("ping")
        scatter = tool("get_scatter")
        if scatter["building"] == 0:
            break
    check(scatter["layers"] == [] and scatter["points"] == 0, f"undo takes the stones away, got {scatter}")
    last = None
    for _ in range(60):
        for _ in range(10):
            call("ping")
        last = tool("get_render_settings")["last_frame"]
        if last["voxels"]["pending"] == 0:
            break
    check(last["far_field"] == {"on": True, "culled": 1},
          f"the far block is left to the voxels, the far tile is not, got {last['far_field']}")
    if tool("get_engine_info")["backend"] != "null":
        call("ping")
        shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 480}})
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height_px, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height_px // 2
        r, g, b = pixels[(y * width + x) * 4:(y * width + x) * 4 + 3]
        check(g > r + 20 and g > b + 20, f"the green ground fills the view, got {(r, g, b)}")
    tool("undo")  # the material
    tool("undo")  # the block
    tool("undo")  # the far tile
    check(tool("get_terrain")["tiles"] == 4, "undo takes the far tile away")
    tool("set_render_settings", {"voxel_ms_per_frame": 1, "far_field_distance": 3000})
    tool("new_scene")


COVER_PAGES = 27  # the sun's pages kept about the camera whatever shading asks for (RendererDesc::shadow_cover)


def shadow_gate(tool, call, check):
    """N2 part 4: sun shadows from virtual shadow pages. The pages shading asks for are drawn
    a few frames later, cast where the sun says, and stay cached until something moves."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [200, 1, 200],
                           "base_color": [0.6, 0.6, 0.6], "roughness": 0.9})
    # A slab floating 2 m up, east of the origin (x 3 to 9, z -4 to 4).
    block = tool("create_entity", {"name": "Block", "shape": "cube", "position": [6, 3, 0],
                                   "scale": [6, 2, 8], "base_color": [0.6, 0.6, 0.6]})["id"]
    # The sun in the east, 30 degrees up: the shadow falls west, over the origin (x -3.9 to 5.5).
    tool("set_lighting", {"sun_elevation_degrees": 30, "sun_azimuth_degrees": 90})
    tool("set_camera", {"position": [0, 12, 6], "look_at": [0, 0, 0]})

    def settle():
        # Requests take a few frames to come back: quiet three samples in a row.
        last, quiet = None, 0
        for _ in range(60):
            for _ in range(10):
                call("ping")
            last = tool("get_render_settings")["last_frame"]
            shadows = last["shadows"]
            still = not shadows["on"] or (shadows["pages"] > COVER_PAGES and shadows["waiting"] == 0 and shadows["drawn"] == 0)
            quiet = quiet + 1 if still else 0
            if not real or quiet >= 3:
                return last
        return last

    def centre():
        call("ping")
        shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 480}})
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height // 2
        return pixels[(y * width + x) * 4:(y * width + x) * 4 + 3]

    real = tool("get_engine_info")["backend"] != "null"
    settings = tool("get_render_settings")
    check(settings["shadows"] is True and settings["shadow_pages_per_frame"] == 64, "shadows are on by default")
    last = settle()
    check(last["shadows"]["on"] and last["shadows"]["capacity"] == 2048,
          f"the shadow page pool is there, got {last['shadows']}")
    if real:
        check(last["shadows"]["pages"] > COVER_PAGES and last["shadows"]["missing"] == 0,
              f"shading asked for pages and they were drawn, got {last['shadows']}")
        shaded = centre()
        tool("set_render_settings", {"shadows": False})
        settle()
        sunlit = centre()
        check(sum(shaded) < 0.6 * sum(sunlit), f"the block shadows the ground, got {shaded} against {sunlit}")
        tool("set_render_settings", {"shadows": True})
        # Moved away, the block takes its shadow along: its pages are drawn again.
        tool("set_entity", {"id": block, "position": [6, 3, 40]})
        settle()
        moved = centre()
        check(abs(sum(moved) - sum(sunlit)) <= 9, f"the ground is sunlit again, got {moved} against {sunlit}")
    tool("set_render_settings", {"shadows": False})
    last = settle()
    check(not last["shadows"]["on"] and last["shadows"]["draws"] == 0, f"shadows turn off, got {last['shadows']}")
    tool("set_render_settings", {"shadows": True})
    tool("new_scene")


def weather_gate(tool, call, check):
    """N3 part 7: weather. A sky the sun shines through, clouds that drift on the wind and
    shade the ground, and fog; undoable, and a scene without it keeps the flat sky."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [2000, 1, 2000],
                           "base_color": [0.5, 0.5, 0.5], "roughness": 0.9})
    tool("set_lighting", {"sun_elevation_degrees": 40, "sun_azimuth_degrees": 180})
    tool("set_camera", {"position": [0, 2, 0], "look_at": [0, 6, -40]})
    real = tool("get_engine_info")["backend"] != "null"

    def frames(n=6):
        for _ in range(n):
            call("ping")
        return tool("get_weather")

    def sky_pixel():
        call("ping")
        shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 320}})
        image = [c for c in shot["content"] if c["type"] == "image"][0]
        width, height, pixels = decode_png(base64.b64decode(image["data"]))
        x, y = width // 2, height // 8
        return pixels[(y * width + x) * 4:(y * width + x) * 4 + 3]

    state = frames()
    check(state["weather"] is None and not state["sky"]["on"], f"no weather: the flat sky, got {state}")
    check(set(state["presets"]) >= {"clear", "overcast", "storm", "fog"}, f"presets listed, got {state['presets']}")
    tool("set_weather", {"preset": "clear"})
    state = frames()
    check(state["weather"]["cloud_cover"] == 0 and state["sky"]["on"] and state["progress"] == 1,
          f"clear weather: the sky on, got {state}")
    clear = sky_pixel() if real else None
    tool("set_weather", {"preset": "overcast", "over_seconds": 3600})
    state = frames()
    check(state["weather"]["cloud_cover"] > 0.9 and state["progress"] < 1
          and state["shown"]["cloud_cover"] < 0.1, f"overcast blends in slowly, got {state}")
    tool("set_weather", {"preset": "overcast"})
    state = frames()
    check(state["shown"] == state["weather"] and state["sky"]["clouds"], f"overcast at once, got {state}")
    if real:
        grey = sky_pixel()
        check(clear[2] > clear[0] + 20, f"the clear sky is blue, got {clear}")
        check(abs(grey[2] - grey[0]) < abs(clear[2] - clear[0]), f"overcast is greyer, got {grey} against {clear}")
    # N3 part 8: snow falls and lies on the ground; rain wets it.
    tool("set_weather", {"preset": "snow", "snow_cover": 1})  # a preset alone keeps the ground as it is
    state = frames()
    check(state["falling"]["snow"] > 0 and state["falling"]["rain"] == 0 and state["ground"]["snow_cover"] == 1
          and state["sky"]["falling"] and state["sky"]["wet_surfaces"], f"snow falls and lies, got {state}")
    tool("set_weather", {"preset": "rain", "wetness": 0.5, "snow_cover": 0})
    state = frames()
    check(state["falling"]["rain"] > 0 and state["ground"]["snow_cover"] == 0
          and abs(state["ground"]["wetness"] - 0.5) < 0.05, f"rain on half-wet ground, got {state}")
    tool("undo")  # the rain
    tool("undo")  # the snow
    bad = call("tools/call", {"name": "set_weather", "arguments": {"preset": "hail"}})
    check(bad.get("isError") is True, "an unknown preset is refused")
    tool("undo")  # the overcast at once
    tool("undo")  # the overcast blending in
    check(tool("get_weather")["weather"]["cloud_cover"] == 0, "undo brings the clear sky back")
    tool("clear_weather")
    state = frames()
    check(state["weather"] is None and not state["sky"]["on"], f"cleared: the flat sky again, got {state}")
    tool("new_scene")


def physics_gate(tool, call, check):
    """N4 part 1: physics. Entities with bodies collide; simulating (a play button) lets the
    dynamic ones fall in real time, drawn where they are while the scene keeps where they were
    put; edits are followed, and stopping puts them back."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [200, 1, 200]})
    ball = tool("create_entity", {"name": "Ball", "shape": "sphere", "position": [0, 20, 0], "body": "dynamic"})["id"]
    hit = tool("raycast", {"origin": [0, 50, 0], "direction": [0, -1, 0]})
    check(hit["hit"] and hit["entity"] == ball and abs(hit["point"][1] - 20.5) < 0.01, f"a ray meets the ball, got {hit}")
    tool("simulate", {"on": True})

    def where(entity):
        e = tool("get_entity", {"id": entity})
        return e["simulated"]["position"] if "simulated" in e else e["position"]

    def fall(entity, rest_y, what):
        # Frames move it (no step_physics): about 2 s of falling, then still long enough to
        # sleep. Judged by the clock, so a slow software GPU only takes longer, and a frame
        # rate with no vsync cannot run out (CI's debug build on a software GPU draws a frame
        # in 2 to 3 s: 2 minutes was only about 40 frames, too few to settle and sleep).
        started = time.monotonic()
        y = None
        while time.monotonic() - started < 360:
            call("ping")
            y = where(entity)[1]
            if abs(y - rest_y) < 0.03 and tool("get_physics")["active"] == 0:
                return
        check(False, f"{what}: comes to rest at y {rest_y} in real time, at {y}")

    fall(ball, 0.5, "the ball")
    state = tool("get_physics")
    check(state["simulating"] and state["dynamic_bodies"] == 1 and state["steps"] > 0 and state["refused"] == 0
          and state["moved"] == 1, f"physics while simulating, got {state}")
    check(tool("get_entity", {"id": ball})["position"] == [0, 20, 0], "the scene keeps where the ball was put")
    tool("set_entity", {"id": ball, "position": [5, 10, 0]})  # an edit: falls from there
    fall(ball, 0.5, "the moved ball")
    check(abs(where(ball)[0] - 5) < 0.05, "the moved ball falls straight down")
    tool("simulate", {"on": False})
    for _ in range(3):
        call("ping")
    e = tool("get_entity", {"id": ball})
    check(e["position"] == [5, 10, 0] and "simulated" not in e, f"stopping puts the ball back, got {e}")
    check(not tool("get_physics")["simulating"], "stopped")
    tool("new_scene")


def player_gate(tool, call, check):
    """N4 part 2: play mode. The player stands on what is under the camera, walks in real time
    where it is told (frames move it), up a step, and stopping gives the camera back."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [200, 1, 200]})
    step = tool("create_entity", {"name": "Step", "shape": "cube", "position": [0, 0.15, -8],
                                  "scale": [4, 0.3, 4]})["id"]
    tool("set_camera", {"position": [0, 6, 0], "look_at": [0, 0, -10]})
    camera = tool("get_camera")
    player = tool("play", {"on": True})
    check(player["playing"] and abs(player["position"][1]) < 0.05, f"the player stands on the ground, got {player}")
    # (Long enough to outlast the frames between here and the check: a slow runner's
    # software frames take over two seconds each, and a toast's time is the wall clock's.)
    tool("show_toast", {"text": "Smoke test \u2013 caf\u00e9", "seconds": 30})
    call("ping")
    game_ui = tool("get_game_ui")
    check(game_ui["shown"] and game_ui["toasts"] == 1 and game_ui["font"]["glyphs"] > 300 and game_ui["vertices"] > 32
          and game_ui["error"] == "", f"the game UI shows over play, got {game_ui}")
    # Third person: the camera glides back from the eyes, and first person brings it home.
    view = tool("set_player_view", {"view": "third", "distance": 3})
    check(view["view"] == "third" and view["view_distance"] == 3, f"the view is set, got {view}")
    started = time.monotonic()
    while time.monotonic() - started < 60:
        call("ping")
        view = tool("get_player")
        if view["view_back"] > 2.9:
            break
    check(view["view_back"] > 2.9 and abs(view["camera"][1] - view["eye"][1]) < 3.1, f"the camera stands behind the eyes, got {view}")
    tool("set_player_view", {"view": "toggle"})
    started = time.monotonic()
    while time.monotonic() - started < 60:
        call("ping")
        view = tool("get_player")
        if view["view_back"] == 0:
            break
    check(view["view"] == "first" and view["view_back"] == 0 and view["camera"] == view["eye"], f"first person again, got {view}")
    # A key bound to a command, pressed as the player would: run with the next frame's keys.
    tool("bind_key", {"key": "t", "command": "show_toast", "args": {"text": "A key", "seconds": 30}})
    # (The first toast may be over by now: a slow runner's frames while the view glided are wall clock too.)
    toasts_before = tool("get_game_ui")["toasts"]
    tool("press_key", {"key": "t"})
    call("ping")
    call("ping")
    keys = tool("get_key_binds")
    toasts_after = tool("get_game_ui")["toasts"]
    known = {t["name"] for t in call("tools/list")["tools"]}
    check(len(keys["commands"]) > 30 and all(name in known for name in keys["commands"]),
          f"every command a key may run is a command, got {[n for n in keys['commands'] if n not in known]}")
    check(keys["presses"] == 1 and keys["last"] == {"key": "t", "command": "show_toast", "ok": True}
          and toasts_after >= 1 and toasts_before <= toasts_after <= toasts_before + 1,
          f"a bound key pressed runs its command in play, got {keys}, toasts {toasts_before} then {toasts_after}")
    # (Under a menu a press is dropped.)
    tool("open_menu", {"menu": "settings"})
    tool("press_key", {"key": "t"})
    call("ping")
    call("ping")
    check(tool("get_key_binds")["presses"] == 1, "a key pressed under a menu does nothing")
    tool("open_menu", {"menu": "none"})
    tool("unbind_key", {"all": True})
    # A camera rig: the view put 10 m over the player's eyes at once, then back to them.
    eye = tool("get_player")["eye"]
    tool("set_camera_rig", {"name": "smoke", "kind": "fixed", "position": [eye[0], eye[1] + 10, eye[2] + 0.5], "collide": False})
    tool("use_camera_rig", {"name": "smoke", "blend": 0})
    call("ping")
    call("ping")
    rigs = tool("get_camera_rigs")
    seen = tool("get_player")["camera"]
    check(rigs["playing"]["active"] == "smoke" and rigs["playing"]["drives"] and abs(seen[1] - (eye[1] + 10)) < 0.5,
          f"a camera rig sets the view in play, got {rigs}, camera {seen}")
    tool("use_camera_rig", {"blend": 0})
    tool("remove_camera_rig", {"all": True})
    # Photo mode: the game stands still, the picture's view leaves the player's eyes (the game's
    # camera stays with them), a picture is saved, and leaving goes on as before.
    call("ping")
    eye = tool("get_player")["eye"]
    photo = tool("set_photo_mode", {"on": True, "position": [eye[0], eye[1] + 3, eye[2]], "tilt": 10, "focus": 4,
                                    "hide_ui": True})
    call("ping")
    call("ping")
    seen = tool("get_player")["camera"]
    check(photo["on"] and photo["tilt"] == 10 and abs(photo["position"][1] - (eye[1] + 3)) < 1e-3 and
          abs(seen[1] - eye[1]) < 0.2 and tool("get_player")["eye"] == eye,
          f"photo mode flies the picture's view over a game standing still, got {photo}, camera {seen}")
    taken = tool("take_photo", {"max_width": 128})
    for _ in range(200):
        if tool("get_photo_mode")["writing"] == 0:
            break
        time.sleep(0.05)
    check(os.path.getsize(taken["saved_to"]) > 8 and taken["width"] > 0 and tool("get_photo_mode")["pictures"] == 1,
          f"take_photo saves a picture, got {taken}")
    os.remove(taken["saved_to"])
    # One twice as large each way: drawn over the next frames, one at a time.
    large = tool("take_photo", {"scale": 2})
    wait = call("tools/call", {"name": "take_photo", "arguments": {}})
    film = call("tools/call", {"name": "export_cutscene", "arguments": {"name": "none"}})
    check(large["taking"] is True and large["width"] == 2 * taken["width"] and wait.get("isError") is True and
          film.get("isError") is True and "picture" in film["content"][0]["text"],
          f"a larger picture is begun, one at a time, and no film meanwhile, got {large}, {wait}, {film}")
    for _ in range(2000):
        now = tool("get_photo_mode")
        if "taking" not in now and now["writing"] == 0:
            break
        time.sleep(0.05)
    with open(large["saved_to"], "rb") as f:
        head = f.read(24)
    check(now["pictures"] == 2 and "last_error" not in now and head[:4] == b"\x89PNG" and
          struct.unpack(">II", head[16:24]) == (large["width"], large["height"]),
          f"the larger picture is saved, got {now}, {head}")
    os.remove(large["saved_to"])
    # Another given up: no file left.
    large = tool("take_photo", {"scale": 2})
    gone = tool("take_photo", {"cancel": True})
    now = tool("get_photo_mode")
    check(gone["cancelled"] is True and "taking" not in now and "last_error" in now and not os.path.exists(large["saved_to"]) and
          tool("take_photo", {"cancel": True})["cancelled"] is False, f"a larger picture is given up, got {gone}, {now}")
    left = tool("set_photo_mode", {"toggle": True})
    call("ping")
    check(not left["on"], f"photo mode left, got {left}")
    # The gamepad: none on a test machine, and asking it to shake is no failure.
    pad = tool("get_gamepad")
    check("connected" in pad and pad["vibration"] is True and (pad["connected"] or tool("rumble_gamepad")["felt"] is False),
          f"the gamepad is reported, got {pad}")
    # The pause menu's Photo mode: the menu closes and photo mode holds the game from there.
    tool("open_menu", {"menu": "pause"})
    call("ping")
    tool("ui_click", {"screen": "menu.pause", "id": "photo"})
    call("ping")
    call("ping")
    photo = tool("get_photo_mode")
    check(photo["on"] and tool("get_menu")["menu"] == "none", f"the pause menu begins photo mode, got {photo}")
    tool("set_photo_mode", {"on": False})
    call("ping")
    # A trigger zone round the player: in play, the frame after, it goes in and its command runs.
    eye = tool("get_player")["eye"]
    tool("set_trigger", {"name": "smoke", "shape": "sphere", "position": eye, "size": 20,
                         "on_enter": [{"command": "show_toast", "args": {"text": "A zone", "seconds": 30}}]})
    started = time.monotonic()
    while time.monotonic() - started < 30:
        call("ping")
        zones = tool("get_triggers")
        if zones["playing"]["runs"] >= 1:
            break
    check(zones["zones"][0]["playing"]["inside"] == 1 and zones["zones"][0]["playing"]["enters"] == 1
          and zones["playing"]["last"] == {"zone": "smoke", "command": "show_toast", "enter": True, "ok": True},
          f"a trigger zone round the player runs its command in play, got {zones}")
    tool("remove_trigger", {"all": True})
    # A use point at the player: in play it is shown with its label, and used its action runs.
    tool("set_use", {"name": "smoke lever", "position": eye, "look": False, "through_walls": True, "label": "pull it",
                     "actions": [{"command": "show_toast", "args": {"text": "Pulled", "seconds": 30}}]})
    started = time.monotonic()
    while time.monotonic() - started < 30:
        call("ping")
        uses = tool("get_uses")
        if uses["playing"]["shown"] == "smoke lever":
            break
    check(uses["playing"]["shown"] == "smoke lever" and uses["playing"]["label"] == "pull it"
          and uses["points"][0]["playing"]["shown"] is True, f"a use point at the player is shown in play, got {uses}")
    check(tool("use") == {"used": "smoke lever"}, "the use command takes the point shown")
    started = time.monotonic()
    while time.monotonic() - started < 30:
        call("ping")
        uses = tool("get_uses")
        if uses["playing"]["runs"] >= 1:
            break
    check(uses["playing"]["last"] == {"point": "smoke lever", "command": "show_toast", "ok": True}
          and uses["points"][0]["playing"]["used"] == 1, f"used, its action runs, got {uses}")
    tool("remove_use", {"all": True})
    # A checkpoint where the player stands, and a respawn back to it (the same place: the play goes on as it was).
    began = tool("get_checkpoint")
    check(began["playing"] is True and began["checkpoint"] is None and began["from"] in ("began", "start"),
          f"no checkpoint yet in a play, got {began}")
    reached = tool("set_checkpoint", {"name": "smoke gate"})
    check(reached["changed"] is True and reached["checkpoint"]["name"] == "smoke gate" and reached["from"] == "checkpoint",
          f"a checkpoint is set where the player stands, got {reached}")
    check(tool("set_checkpoint", {"name": "smoke gate"})["changed"] is False, "the same checkpoint again changes nothing")
    limit = tool("set_fall_limit", {"height": -5000, "fade": 0})
    check(limit["set"] is True and limit["height"] == -5000 and limit["falls"] == 0, f"a fall limit far under the world is set, got {limit}")
    check(tool("get_checkpoint")["falls"] == 0, "nobody fell")
    check(tool("set_fall_limit", {"clear": True})["set"] is False, "and taken away")
    back = tool("respawn", {"fade": 0})
    check(back["respawns"] == 1 and back["respawn_at"]["name"] == "smoke gate", f"respawn goes to the checkpoint, got {back}")
    for _ in range(20):
        call("ping")
        if not tool("get_player").get("waiting_for_ground"):
            break
    moved = tool("set_checkpoint", {"name": "smoke gate", "yaw": 45})
    check(moved["changed"] is True and moved["checkpoint"]["yaw"] == 45, f"a yaw given turns the checkpoint held, got {moved}")
    check(tool("set_checkpoint", {"clear": True})["checkpoint"] is None, "a checkpoint is cleared")
    screen = {"type": "panel", "stretch": [True, True], "children": [
        {"type": "text", "id": "ammo", "text": "Ammo {ammo}", "anchor": [1, 1], "offset": [-40, -40]},
        {"type": "button", "id": "go", "text": "Go", "size": [200, 50], "anchor": [0.5, 0.5]}]}
    loaded = tool("ui_load_screen", {"name": "hud", "screen": screen})
    check(loaded["screens"][0]["widgets"] == 3, f"a screen loads, got {loaded}")
    tool("ui_set_values", {"values": {"ammo": 30}})
    call("ping")
    laid = tool("get_ui_screen", {"name": "hud"})
    go = laid["widgets"][2]
    check(go["id"] == "go" and go["shown"] and go["rect"][2] > 0, f"the screen is laid out, got {laid}")
    clicked = tool("ui_click", {"x": go["rect"][0] + 5, "y": go["rect"][1] + 5})
    check(clicked["event"] == {"screen": "hud", "id": "go"}, f"its button clicks, got {clicked}")
    check(tool("get_ui_events")["events"] == [{"screen": "hud", "id": "go"}], "the click is an event")
    tool("ui_remove_screen", {"all": True})
    tool("ui_set_marker", {"id": "ahead", "position": [0, 1, -50], "label": "Ahead"})
    call("ping")
    markers = tool("get_ui_markers")["markers"]
    check(len(markers) == 1 and markers[0]["shown"], f"a marker is drawn, got {markers}")
    faded = tool("ui_fade", {"alpha": 1, "seconds": 2})
    check(faded["fade"]["to"] == 1, f"a fade starts, got {faded['fade']}")
    tool("ui_fade", {"alpha": 0, "seconds": 0})
    tool("ui_remove_marker", {"all": True})
    menu = tool("open_menu", {"menu": "settings"})
    check(menu["menu"] == "settings" and menu["paused"], f"the settings menu opens over play and pauses it, got {menu}")
    menu = tool("set_game_settings", {"fov": 80})
    check(menu["settings"]["fov"] == 80, f"a setting is set, got {menu['settings']}")
    menu = tool("set_game_settings", {"fullscreen": True})
    check(menu["settings"]["fullscreen"] is True and menu["settings"]["fullscreen_now"] is False and menu["settings"]["kept_in"] == "",
          f"fullscreen is a game's: the editor shows it and leaves its own window alone, got {menu['settings']}")
    tool("set_game_settings", {"fullscreen": False})
    tool("set_game_settings", {"fov": 70})  # (back to the default for the play below)
    # The Accessibility page: a colour-blind filter, the subtitles, run pressed once.
    menu = tool("open_menu", {"menu": "access"})
    check(menu["menu"] == "access" and menu["paused"], f"the Accessibility page opens, got {menu['menu']}")
    menu = tool("set_game_settings", {"colour_filter": "deuteranopia", "colour_filter_strength": 0.5, "subtitle_size": 1.5,
                                      "subtitle_background": 1.0, "run_toggle": True})
    s = menu["settings"]
    check(s["colour_filter"] == "deuteranopia" and s["colour_filter_strength"] == 0.5 and s["subtitle_size"] == 1.5 and
          s["subtitle_background"] == 1.0 and s["run_toggle"] is True and s["subtitles"] is True, f"the accessibility settings are set, got {s}")
    subs = tool("get_subtitles")
    check(subs["size"] == 1.5 and subs["background"] == 1.0, f"the subtitles follow the player's settings, got {subs}")
    call("ping")  # (a frame drawn through the filter)
    subs = tool("set_subtitles", {"size": 1.0, "background": 0.6})
    menu = tool("set_game_settings", {"colour_filter": "none", "colour_filter_strength": 1.0, "run_toggle": False})
    check(menu["settings"]["subtitle_size"] == 1.0 and menu["settings"]["colour_filter"] == "none",
          f"set_subtitles and the settings say the same, got {menu['settings']}")
    look = tool("set_render_settings", {"colour_filter": "protanopia", "colour_filter_strength": 0.75})
    check(look["colour_filter"] == "protanopia" and look["colour_filter_strength"] == 0.75, f"the view's own filter is set, got {look.get('colour_filter')}")
    call("ping")
    tool("set_render_settings", {"colour_filter": "none", "colour_filter_strength": 1.0})
    # Ropes and chains: a rope between two points and a chain hanging free, drawn, pushed, gone.
    rope = tool("create_entity", {"shape": "rope", "position": [3, 6, 3], "rope": {"end": [3, 0, 0], "slack": 1.2}})
    chain = tool("create_entity", {"shape": "rope", "position": [3, 6, 4],
                                   "rope": {"end": [0, -2, 0], "hold_end": False, "look": "chain", "thickness": 0.06, "weight": 3}})
    check(rope["rope"]["look"] == "rope" and chain["rope"]["look"] == "chain" and chain["rope"]["hold_end"] is False,
          f"rope entities are made, got {rope.get('rope')} and {chain.get('rope')}")
    for _ in range(12):
        call("ping")  # their meshes made and loaded, a few steps taken
    ropes = tool("get_ropes", {"id": rope["id"]})
    check(ropes["lines"] >= 2 and ropes["line"]["drawn"] and abs(ropes["line"]["metres"] - 3.6) < 1e-3 and ropes["resets"] == 0,
          f"the rope hangs and is drawn, got {dict((k, v) for k, v in ropes.items() if k != 'line')}")
    middle = ropes["line"]["points"][len(ropes["line"]["points"]) // 2]
    check(middle[1] < -0.3, f"the rope sags between its ends, got {middle}")
    tool("push_ropes", {"position": [3, 5, 4], "radius": 3, "velocity": [0, 0, 5]})
    call("ping")
    check(tool("get_ropes", {"id": chain["id"]})["line"]["asleep"] is False, "a pushed chain moves")
    bad = call("tools/call", {"name": "create_entity", "arguments": {"shape": "rope", "rope": {"slack": 9}}})
    check(bad.get("isError") is True, "a rope's numbers out of range are refused")
    tool("delete_entities", {"ids": [rope["id"], chain["id"]]})
    check(tool("get_ropes")["lines"] == ropes["lines"] - 2, "deleted ropes are gone")
    tool("open_menu", {"menu": "settings"})
    langs = tool("set_language", {"code": "en", "name": "English", "strings": {"line.hi": "Hi {n}"}})
    check(langs["languages"][0]["strings"] == 1, f"a language is added, got {langs}")
    tool("set_language", {"code": "fr", "name": "Francais", "strings": {"menu.resume": "Reprendre"}})
    # Another alphabet's letters are made in the background, before they are shown.
    tool("set_language", {"code": "ru", "name": "\u0420\u0443\u0441\u0441\u043a\u0438\u0439", "strings": {"line.hi": "\u041f\u0440\u0438\u0432\u0435\u0442"}})
    for _ in range(2000):
        font = tool("get_game_ui")["font"]
        if font["to_come"] == 0 and font["added"] >= 6:
            break
        time.sleep(0.05)
    check(font["to_come"] == 0 and font["added"] >= 6 and font["no_room"] == 0 and font["on_gpu"] is True,
          f"Russian letters join the game's font, got {font}")
    tool("remove_language", {"code": "ru"})
    menu = tool("set_game_settings", {"language": "fr"})
    check(menu["settings"]["language"] == "fr", f"the language is picked, got {menu['settings']}")
    call("ping")
    shown = tool("get_languages", {"text": "{#menu.resume}/{#menu.back}"})
    check(shown["shown"] == "Reprendre/Back" and shown["in_use"] == "fr", f"the picked language shows, the engine's English under it, got {shown}")
    tool("set_game_settings", {"language": ""})
    tool("remove_language", {"code": "fr"})
    tool("remove_language", {"code": "en"})
    menu = tool("set_player_keys", {"move": "jump", "slot": 1, "key": "j"})
    check(menu["keys"]["jump"] == ["space", "j", "pad_a"], f"a move gets a second key, got {menu['keys']}")
    menu = tool("set_player_keys", {"reset": True})
    check(menu["keys"]["jump"] == ["space", "", "pad_a"] and menu["moved_keys"] == {}, f"the keys go back as the game made them, got {menu['keys']}")
    check(tool("open_menu", {"menu": "none"})["menu"] == "none", "the menu closes")
    tool("set_player_input", {"forward": 1, "yaw": 0})  # down -z, onto the step
    # (Seven metres at a frame's capped step each: a slow runner's software frames take three
    # seconds, and 120 s of them left the player a metre short of the step.)
    started = time.monotonic()
    player = None
    while time.monotonic() - started < 600:
        call("ping")
        player = tool("get_player")
        if player["position"][2] < -7 and player["on_ground"]:
            break
    tool("set_player_input", {"forward": 0})  # stays on the step, the eyes catch up
    for _ in range(30):
        call("ping")
    player = tool("get_player")
    check(player["standing_on"] == step and abs(player["position"][1] - 0.3) < 0.03,
          f"the player walks up onto the step in real time, got {player}")
    check(abs(tool("get_camera")["position"][1] - (0.3 + 1.65)) < 0.2, "the camera is at the player's eyes")
    stopped = tool("play", {"on": False})
    check(not stopped["playing"] and not tool("get_physics")["simulating"], f"stopped, got {stopped}")
    back = tool("get_camera")
    check(all(abs(a - b) < 1e-6 for a, b in zip(back["position"], camera["position"])),
          f"the camera goes back, got {back}")
    tool("new_scene")


def gi_gate(tool, call, check):
    """N2 part 5: global illumination. The voxel world is lit a budgeted number of bricks a
    frame (new ones first, then all in turn), in the lit views and the voxel view."""
    tool("new_scene")
    tool("create_entity", {"name": "Ground", "shape": "plane", "scale": [40, 1, 40],
                           "base_color": [0.8, 0.8, 0.8], "roughness": 0.9})
    tool("create_entity", {"name": "Wall", "shape": "cube", "position": [2, 1, 0], "scale": [0.4, 2, 8],
                           "base_color": [0.9, 0.05, 0.05], "roughness": 0.9})
    tool("set_lighting", {"sun_elevation_degrees": 37, "sun_azimuth_degrees": 270})
    tool("set_camera", {"position": [-2, 8, 6], "look_at": [1, 0, 0]})
    # (The voxel world gets a loading screen's time a frame while this gate waits on it: a debug
    # build fits only a few bricks in the usual millisecond, and frames here take seconds.)
    tool("set_render_settings", {"gi": True, "gi_bricks_per_frame": 64, "screen_space_reflections": True,
                                 "ambient_occlusion": True, "contact_shadows": True,
                                 "subsurface_scattering": True, "voxel_ms_per_frame": 50})

    def settle():
        last = None
        for _ in range(60):
            for _ in range(5):
                call("ping")
            last = tool("get_render_settings")["last_frame"]
            if last["voxels"]["pending"] == 0 and last["gi"]["waiting"] == 0:
                return last
        # (Never settled: what was left, for the log.)
        print(f"mcp_smoke: gi_gate did not settle: voxels {last['voxels']}, gi {last['gi']}", flush=True)
        return last

    last = settle()
    check(last["gi"]["on"] and last["gi"]["waiting"] == 0 and last["gi"]["lit"] > 0,
          f"the voxel world is lit, new bricks first, then in turn, got {last['gi']}")
    # N2 part 5b: reflections, from the lit voxels and from the image itself.
    check(last["reflections"]["voxel"] and last["reflections"]["screen"],
          f"glossy surfaces reflect the voxel world and the screen, got {last['reflections']}")
    tool("set_render_settings", {"screen_space_reflections": False})
    last = settle()
    check(last["reflections"]["voxel"] and not last["reflections"]["screen"],
          f"screen-space reflections turn off on their own, got {last['reflections']}")
    tool("set_render_settings", {"reflections": False, "screen_space_reflections": True})
    last = settle()
    check(not last["reflections"]["voxel"] and not last["reflections"]["screen"],
          f"reflections turn off, got {last['reflections']}")
    tool("set_render_settings", {"reflections": True, "screen_space_reflections": False})
    # Characters part C4: skin spreads its light under the surface in a
    # pass of its own (on here, off in the other gates like the passes above).
    face = tool("create_entity", {"name": "Face", "shape": "sphere", "position": [0, 1, 2], "scale": [0.3, 0.3, 0.3],
                                  "base_color": [0.8, 0.6, 0.5],
                                  "skin": {"scatter": 0.02, "lobe_roughness": [0.7, 1.4]}})["id"]
    skin = tool("get_entity", {"id": face}).get("skin", {})
    check(abs(skin.get("scatter", 0) - 0.02) < 1e-6 and abs(skin.get("lobe_roughness", [0, 0])[1] - 1.4) < 1e-6
          and skin.get("transmission") == 1 and skin.get("detail_tiling") == 16,
          f"an entity keeps its skin, fields left out at their defaults, got {skin}")
    last = settle()
    check(last["subsurface_scattering"], f"skin spreads its light, got {last['subsurface_scattering']}")
    tool("set_render_settings", {"subsurface_scattering": False})
    check(not tool("get_render_settings")["subsurface_scattering"], "skin's spread turns off")
    last = settle()
    check(not last["subsurface_scattering"], f"the pass stops with the setting, got {last['subsurface_scattering']}")
    tool("set_render_settings", {"subsurface_scattering": True})
    tool("set_entity", {"id": face, "skin": {"on": False}})
    check("skin" not in tool("get_entity", {"id": face}), "skin comes off")
    last = settle()
    check(not last["subsurface_scattering"], f"with no skin the pass stops, got {last['subsurface_scattering']}")
    # Hair cards (drawn in shading itself too): kept, fields left out at their defaults, off again.
    tool("set_entity", {"id": face, "hair_cards": {"shine": 2.0, "along_u": True}})
    cards = tool("get_entity", {"id": face}).get("hair_cards", {})
    check(abs(cards.get("shine", 0) - 2.0) < 1e-6 and abs(cards.get("strands", 0) - 96.0) < 1e-6
          and cards.get("along_u") is True, f"an entity keeps its hair cards, got {cards}")
    settle()
    tool("set_entity", {"id": face, "hair_cards": {"on": False}})
    check("hair_cards" not in tool("get_entity", {"id": face}), "hair cards come off")
    # Part C5: an eye (drawn in shading itself: no pass of its own).
    tool("set_entity", {"id": face, "eye": {"iris_radius": 0.2, "iris_color": [0.1, 0.3, 0.9]}})
    eye = tool("get_entity", {"id": face}).get("eye", {})
    check(abs(eye.get("iris_radius", 0) - 0.2) < 1e-6 and abs(eye.get("iris_depth", 0) - 0.35) < 1e-6
          and "skin" not in tool("get_entity", {"id": face}),
          f"an entity keeps its eye, fields left out at their defaults, and is not skin, got {eye}")
    settle()
    tool("delete_entities", {"ids": [face]})
    tool("set_render_settings", {"debug_view": "lighting"})
    check(tool("get_render_settings")["debug_view"] == "lighting", "the lighting view can be picked")
    last = settle()
    check(last["gi"]["on"], f"the lighting view has global illumination, got {last['gi']}")
    tool("set_render_settings", {"debug_view": "clusters"})
    last = settle()
    check(not last["gi"]["on"] and last["gi"]["lit"] == 0, f"debug views of the geometry have none, got {last['gi']}")
    tool("set_render_settings", {"debug_view": "lit", "gi": False, "ambient_occlusion": False, "contact_shadows": False,
                                 "subsurface_scattering": False})
    last = settle()
    check(not last["gi"]["on"], f"global illumination turns off, got {last['gi']}")
    tool("set_render_settings", {"voxel_ms_per_frame": 1})
    tool("new_scene")


def crowd_gate(tool, call, check):
    """Crowds part 1: a person held in a pose becomes a small plain mesh, baked on a worker."""
    with tempfile.TemporaryDirectory() as folder:
        path = os.path.join(folder, "person.glb").replace("\\", "/")
        person = write_person(path, detail=0.25)
        tool("import_mesh", {"path": path})
        clip = person["clips"][0]
        begun = tool("bake_pose", {"mesh": path, "clip": clip, "time": 0.25, "triangles": 3000})
        check(begun["pose"] == 0 and begun["state"] in ("baking", "ready"), f"a bake begins, got {begun}")
        pose = tool("bake_pose", {"mesh": path, "clip": clip, "time": 0.25, "triangles": 3000, "wait": True})
        check(pose["pose"] == 0 and pose["state"] == "ready", f"the same pose, baked, got {pose}")
        check(pose["parts"] == len(person["materials"]), f"a mesh for each part of the file, got {pose}")
        check(pose["source_triangles"] == person["triangles"] and 900 <= pose["baked_triangles"] <= 3900,
              f"cut down to about the triangles asked for, got {pose}")
        check(0.0 < pose["error"] < 0.05 and 0.7 < pose["radius"] < 1.6 and 0.5 < pose["center"][1] < 1.3,
              f"still a person where it stood, got {pose}")
        rest = tool("bake_pose", {"mesh": path, "triangles": 3000, "wait": True})
        check(rest["pose"] == 1 and rest["clip"] == "" and rest["state"] == "ready", f"the rest pose, got {rest}")
        listed = tool("get_baked_poses")
        check(len(listed["poses"]) == 2 and listed["baking"] == 0 and listed["baked"] >= 2, f"both listed, got {listed}")
        refused = call("tools/call", {"name": "bake_pose", "arguments": {"mesh": path, "clip": "no such clip"}})
        check(refused.get("isError") is True and "no clip" in refused["content"][0]["text"], "an unknown clip is refused")
        # Drawn frames go on with the poses in the renderer; cleared, they are gone.
        tool("get_engine_info")
        check(tool("clear_baked_poses")["cleared"] == 2 and tool("get_baked_poses")["poses"] == [], "cleared")

        # Crowds part 2: people far from the camera are drawn as figures, instances of their look's pose.
        tool("new_scene")
        model = tool("create_entity", {"shape": "mesh", "mesh": path, "position": [0, 0, -500]})["id"]
        tool("set_person_look", {"name": "villager", "entity": model})
        tool("delete_entities", {"ids": [model]})
        # (Crowds part 5: a look comes in colours, one a person.)
        coloured = tool("set_person_look", {"name": "villager", "tints": [[0.75, 0.25, 0.25], [0.25, 0.25, 0.75]]})
        check(coloured["tints"] == [[0.75, 0.25, 0.25], [0.25, 0.25, 0.75]] and
              tool("get_person_looks")["person_looks"][0]["tints"] == coloured["tints"], f"a look's tints are kept, got {coloured}")
        many = call("tools/call", {"name": "set_person_look",
                                   "arguments": {"name": "villager", "tints": [[0.5, 0.5, 0.5]] * 17}})
        check(many.get("isError") is True, "more tints than a look may have are refused")
        tool("create_people", {"people": [{"look": "villager", "position": [300 + 2 * (i % 20), 0, 2 * (i // 20)]}
                                          for i in range(200)]})
        # (Beyond where one looked towards is given an entity: 200 m.)
        tool("set_camera", {"position": [0, 2, 0], "look_at": [300, 1, 20]})
        culling = tool("get_render_settings")["gpu_culling"]
        tool("set_render_settings", {"gpu_culling": False})  # (exact counts on the frame itself)
        check(tool("set_figure_settings")["on"] is True, "figures are on unless turned off")
        off = tool("set_figure_settings", {"on": False})
        for _ in range(3):
            off = tool("set_figure_settings")
        check(off["on"] is False and off["figures"] == 0, f"turned off, no figures are drawn, got {off}")
        before = tool("get_engine_info")["last_frame"]["scene_instances"]
        tool("set_figure_settings", {"on": True})
        drawn = off
        for _ in range(400):
            drawn = tool("set_figure_settings")
            if drawn["figures"] == 200:
                break
        parts = len(person["materials"])
        check(drawn["figures"] == 200 and drawn["looks_ready"] == 1 and drawn["slots"] == 256,
              f"everyone far off is a figure once the look's pose is baked, got {drawn}")
        check(tool("set_people_settings")["embodied"] == 0, "nobody that far has an entity")
        for _ in range(3):
            call("ping")  # (a frame with all of them)
        after = tool("get_engine_info")["last_frame"]["scene_instances"]
        check(after == before + 200 * parts, f"each figure draws its pose's parts: {before} instances, then {after}")
        pose = tool("get_baked_poses")["poses"][0]
        check(pose["clip"] == "idle" and pose["triangles"] == 1500 and pose["state"] == "ready",
              f"the look's people stand in its idle clip, got {pose}")
        gone = tool("set_figure_settings", {"on": False})
        for _ in range(3):
            call("ping")
        check(gone["on"] is False and tool("set_figure_settings")["figures"] == 0
              and tool("get_engine_info")["last_frame"]["scene_instances"] == before, "off, nobody is drawn so")
        tool("clear_baked_poses")

        # Crowds part 3: one travelling is put along its way, in the poses of its look's walk baked in place.
        tool("create_route", {"points": [[300, 0, -20], [300, 0, -120]], "kind": "road"})
        tool("simulate", {"on": True})
        tool("set_figure_settings", {"on": True})
        tool("send_person", {"id": 1, "to": [300, 0, -120], "speed": 1.4})
        figure, state = None, None
        seen = set()
        until = time.monotonic() + 60  # (by the clock: the simulation's time is the frames')
        while time.monotonic() < until:
            state = tool("set_figure_settings", {"id": 1})
            figure = state["figure"]
            if figure and figure["pose"] == "walk":
                seen.add(figure["walk_pose"])
            if len(seen) >= 3 and state["poses"] >= 9 and figure and figure["at"][2] < -1:
                break
        check(figure is not None and figure["pose"] == "walk" and len(seen) >= 3 and state["walking"] == 1,
              f"one sent along the road walks as a figure, stepping through the walk's poses: {sorted(seen)}, {state}")
        check(figure["at"][2] < -1 and abs(figure["at"][0] - 300) < 0.01 and abs(abs(figure["yaw"]) - 180) < 1,
              f"put along its way, facing along it, got {figure}")
        walks = [p for p in tool("get_baked_poses", {"wait": True})["poses"] if p["clip"] == "walk"]
        check(len(walks) == 8 and all(p["in_place"] and p["state"] == "ready" for p in walks),
              f"the walk's poses are baked in place, got {walks}")
        check(all(abs(p["center"][2]) < 0.35 for p in walks), f"each over the spot it stands on, got {walks}")
        tool("simulate", {"on": False})
        tool("clear_baked_poses")
        tool("set_figure_settings", {"on": True})  # (as it is by default)
        tool("set_render_settings", {"gpu_culling": culling})


def n1_gate(tool, call, check):
    """N1 part 6, the N1 gate scene (tools/n1_gate.py measures its speed on a real GPU): a
    kit-built town and 10,000 trees in a fixed number of draws, with every bit of detail the
    view asks for loaded, and anti-aliasing that only touches edges."""
    materials = build_gate_scene(tool)
    count = tool("list_entities")["count"]
    check(count == ENTITIES, f"the town and 10,000 trees are placed, got {count} entities")
    tool("set_render_settings", {"gpu_culling": False})

    def settle():  # CPU culling: what a frame asks for loads by the next
        for _ in range(40):
            call("ping")
            frame = tool("get_render_settings")["last_frame"]
            if frame["streaming"]["waiting"] == 0 and frame["streaming"]["streamed_in"] == 0:
                return frame
        return frame

    for position, look_at in flight_path(6):
        tool("set_camera", {"position": position, "look_at": look_at})
        frame = settle()
        check(frame["draws"] == 3 and frame["post_draws"] == 4,
              f"20,000 pieces still take one raster pass, multisampling's sorting, one shading pass, tone mapping and 3 anti-aliasing passes, got {frame}")
        check(frame["materials"] == materials, f"{materials} shared materials, got {frame['materials']}")
        check(not frame["overflow"], f"nothing dropped, got {frame}")
        check(frame["streaming"]["waiting"] == 0, f"all detail in view loaded (no late sharpening), got {frame}")
    tool("set_render_settings", {"antialiasing": False})
    call("ping")
    check(tool("get_render_settings")["last_frame"]["post_draws"] == 1, "anti-aliasing turns off (tone mapping stays)")
    tool("set_render_settings", {"antialiasing": True, "gpu_culling": True})
    if tool("get_engine_info")["backend"] != "null":
        # Popping: small steps down the street change the image a little each time, evenly.
        # This only catches large jumps (detail switching across much of the view, e.g. a
        # whole level or the pool being flushed); the error bound (under a pixel) and the
        # "nothing left waiting" checks above cover the fine scale.
        # (A fixed exposure: auto exposure easing between shots would change the whole view.)
        tool("set_render_settings", {"auto_exposure": False})
        changes, previous = [], None
        for step in range(5):
            z = -20.0 - step * 0.2
            tool("set_camera", {"position": [STREET_X, 1.8, z], "look_at": [STREET_X, 1.6, z - 30]})
            for _ in range(6):
                call("ping")
            shot = call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 480}})
            image = [c for c in shot["content"] if c["type"] == "image"][0]
            width, height, pixels = decode_png(base64.b64decode(image["data"]))
            # The middle of the viewport, away from the panels' changing numbers.
            rows = range(int(height * 0.2), int(height * 0.6))
            cols = range(int(width * 0.3), int(width * 0.65))
            region = [pixels[(y * width + x) * 4 + c] for y in rows for x in cols for c in range(3)]
            if previous is not None:
                changes.append(sum(abs(a - b) for a, b in zip(region, previous)) / len(region))
            previous = region
        check(max(changes) <= 3 * min(changes) + 1.5, f"the view changes evenly while moving, got {changes}")
        tool("set_render_settings", {"auto_exposure": True})
    tool("new_scene")


def mod_scripts_gate(tool, call, check, sample, settings):
    """A mod's scripts (LW7 part 3d): run beside the world while it is open, and only once allowed
    on this machine (the list is in the editor's settings folder, not the world's)."""
    def log_mark():
        lines = tool("get_log", {"count": 1})["lines"]
        return lines[-1]["sequence"] if lines else 0

    def logged_since(mark, text):
        return sum(1 for line in tool("get_log", {"count": 500})["lines"] if line["sequence"] > mark and text in line["text"])

    def listing():
        return sorted(os.path.relpath(os.path.join(at, name), world) for at, _, names in os.walk(world) for name in names)

    def frames(until):
        for _ in range(300):
            if until():
                return True
            call("ping")
        return until()

    with tempfile.TemporaryDirectory() as folder:
        world = os.path.join(folder, "modded")
        if tool("get_world").get("open"):
            tool("close_world")  # (a gate before left its world open)
        tool("new_scene")
        tool("save_world", {"folder": world})
        mod = os.path.join(world, "mods", "hello")
        os.makedirs(os.path.join(mod, "scripts"))
        for name in os.listdir(os.path.dirname(sample)):
            if name.startswith("HelloGiant."):
                shutil.copy(os.path.join(os.path.dirname(sample), name), os.path.join(mod, "scripts", name))
        with open(os.path.join(mod, "mod.json"), "w", encoding="utf-8") as out:
            json.dump({"format": "giant-mod", "format_version": 1, "id": "hello", "name": "Hello",
                       "version": "1.0.0", "scripts": "scripts/HelloGiant.dll"}, out)
        # On, and not allowed: nothing of it runs, and list_mods says why.
        on = tool("enable_mod", {"id": "hello"})
        check(on["loaded"] and on["scripts_allowed"] is False, f"the mod is on, its scripts not allowed, got {on}")
        tool("open_world", {"folder": world})
        for _ in range(30):
            call("ping")
        told = tool("list_mods")["world"]["scripts"]
        check(told["run"] == [] and len(told["not_run"]) == 1 and "not allowed" in told["not_run"][0]["why"],
              f"scripts not allowed are not run, got {told}")
        state = tool("get_scripts")
        check(state["mods"] == [] and state["running"] == 0, f"nothing of the mod ran, got {state}")
        # Not by loading the file either: a mod's scripts start only once allowed.
        around = call("tools/call", {"name": "load_scripts", "arguments": {"path": os.path.join(mod, "scripts", "HelloGiant.dll")}})
        check(around.get("isError") is True and "mods folder" in around["content"][0]["text"],
              f"load_scripts refuses a file in the world's mods folder, got {around}")
        files = listing()
        # Allowed here: said to need the world opened again, then loaded with it.
        on = tool("enable_mod", {"id": "hello", "scripts": True})
        check(on["scripts_allowed"] is True and tool("list_mods")["world"]["reopen"] is True, f"allowed, got {on}")
        check(os.path.isfile(os.path.join(settings, "Giant", "mods_scripts_allowed.json")), "kept in the settings folder")
        check(listing() == files, "and nothing of it in the world's folder")
        mark = log_mark()
        tool("open_world", {"folder": world, "discard_unsaved": True})  # (the script changed the sky)
        check(frames(lambda: tool("get_scripts")["mods"] == ["hello"]), f"the mod's scripts load, got {tool('get_scripts')}")
        state = tool("get_scripts")
        check(state["running"] == 1 and state["loaded"] == "", f"the mod's script runs, got {state}")
        check(logged_since(mark, "Hello from C#") == 1, "it was started once")
        before = tool("get_clear_color")
        for _ in range(30):
            call("ping")
        check(tool("get_clear_color") != before, "the mod's script changes the background through commands")
        # The world's own scripts beside it, loaded and unloaded without touching the mod's.
        tool("load_scripts", {"path": sample})
        check(frames(lambda: tool("get_scripts")["running"] == 2), "both run")
        tool("unload_scripts")
        check(frames(lambda: tool("get_scripts")["running"] == 1) and tool("get_scripts")["mods"] == ["hello"],
              "the mod's runs on")
        # Opened again: stopped, and started anew with it.
        mark = log_mark()
        tool("open_world", {"folder": world, "discard_unsaved": True})  # (the script changed the sky)
        check(frames(lambda: logged_since(mark, "Hello from C#") == 1), "started anew with the world")
        state = tool("get_scripts")
        check(state["mods"] == ["hello"] and state["running"] == 1 and logged_since(mark, "SunsetFade stopped.") == 1,
              f"the one before was stopped, got {state}")
        # Forbidden: stopped at once, the world still open.
        mark = log_mark()
        off = tool("enable_mod", {"id": "hello", "scripts": False})
        check(off["enabled"] is True and off["scripts_allowed"] is False, f"forbidden, the mod still on, got {off}")
        check(frames(lambda: tool("get_scripts")["mods"] == []) and logged_since(mark, "SunsetFade stopped.") == 1,
              "its script was stopped at once")
        check(tool("get_scripts")["running"] == 0 and tool("get_world")["open"], "nothing of it runs, the world still open")
        # Allowed and opened again, then the world closed: stopped with it.
        tool("enable_mod", {"id": "hello", "scripts": True})
        tool("open_world", {"folder": world, "discard_unsaved": True})
        check(frames(lambda: tool("get_scripts")["mods"] == ["hello"]), "loaded again once allowed again")
        mark = log_mark()
        tool("close_world")
        check(frames(lambda: tool("get_scripts")["mods"] == []), "unloaded with the world")
        state = tool("get_scripts")
        check(state["running"] == 0 and logged_since(mark, "SunsetFade stopped.") == 1, f"stopped with the world, got {state}")
        tool("new_scene")


def late_reader_gate(editor, tool, call, check):
    """A client slow to read a reply bigger than the pipe holds (4 KiB on Windows; made so here
    elsewhere) holds no frame: the reply is written on a thread of its own."""
    if sys.platform == "win32":
        holds = 4096  # (what subprocess's pipes hold there)
    else:
        try:
            import fcntl
            fcntl.fcntl(editor.stdout.fileno(), getattr(fcntl, "F_SETPIPE_SZ", 1031), 4096)
            holds = fcntl.fcntl(editor.stdout.fileno(), getattr(fcntl, "F_GETPIPE_SZ", 1032))
        except (ImportError, OSError):
            print("mcp_smoke: the late reader is not tried (the pipe's size cannot be set or read here)")
            return
    since = tool("get_engine_info")["frame_times"]["recorded"]
    message = {"jsonrpc": "2.0", "id": "late", "method": "tools/list"}  # (every command: a big reply)
    editor.stdin.write(json.dumps(message) + "\n")
    editor.stdin.flush()
    time.sleep(LATE_READ_SECONDS)
    line = editor.stdout.readline()
    check(len(line) > 2 * holds, f"the reply read late is bigger than the pipe holds ({holds}), got {len(line)} bytes")
    check(json.loads(line).get("id") == "late", "the reply read late is the one asked for")
    for _ in range(3):
        call("ping")  # (the frame that answered is recorded when the next begins)
    limit = 500.0 * LATE_READ_SECONDS
    times = tool("get_engine_info", {"phases_since": since, "phases_over_ms": limit})["frame_times"]
    held = [frame for frame in times["phases"]["slow"] if frame["phases"].get("mcp", 0.0) >= limit]
    check(not held, f"no frame waited for the client to read a reply, got {held}")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    # (A run with no person at the window: enable_mod may allow a mod's scripts itself.)
    command = [sys.argv[1], "--mcp", "--allow-mods-scripts-by-command", "--allow-scripts-by-command", *sys.argv[2:]]
    # The editor's settings folder for this run (which mods' scripts are allowed is kept there).
    settings_folder = tempfile.mkdtemp(prefix="giant_smoke_settings_")
    editor = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=None, text=True, encoding="utf-8", bufsize=1,
                              env=dict(os.environ, APPDATA=settings_folder, XDG_CONFIG_HOME=settings_folder))
    timer = threading.Timer(TIMEOUT, editor.kill)
    timer.start()
    next_id = 0

    def call(method, params=None):
        nonlocal next_id
        next_id += 1
        message = {"jsonrpc": "2.0", "id": next_id, "method": method}
        if params is not None:
            message["params"] = params
        editor.stdin.write(json.dumps(message) + "\n")
        editor.stdin.flush()
        line = editor.stdout.readline()
        if not line:
            raise RuntimeError(f"editor closed the connection during {method}")
        reply = json.loads(line)
        if reply.get("id") != next_id:
            raise RuntimeError(f"reply id {reply.get('id')} does not match {next_id}")
        if "error" in reply:
            raise RuntimeError(f"{method} failed: {reply['error']}")
        return reply["result"]

    def tool(name, arguments=None):
        result = call("tools/call", {"name": name, "arguments": arguments or {}})
        if result.get("isError"):
            raise RuntimeError(f"tool {name} failed: {result['content'][0]['text']}")
        return result.get("structuredContent", {})

    def check(condition, what):
        if not condition:
            raise RuntimeError("check failed: " + what)

    try:
        init = call("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                   "clientInfo": {"name": "mcp_smoke", "version": "1"}})
        check(init["serverInfo"]["name"] == "giant-editor", "server name")
        editor.stdin.write(json.dumps({"jsonrpc": "2.0",
                                       "method": "notifications/initialized"}) + "\n")
        editor.stdin.flush()

        names = {t["name"] for t in call("tools/list")["tools"]}
        for expected in ("get_engine_info", "get_profiler", "set_profiler", "save_profile", "set_clear_color", "undo", "get_log", "quit_editor", "get_animation",
                         "get_swing", "find_path", "get_nav", "set_nav_link", "remove_nav_link", "get_nav_links", "set_nav_view", "get_nav_view", "walk_to", "get_walker", "grow", "stop_growth", "get_growth", "growth_pulse", "set_growth_pulse", "get_growth_pulses", "set_footfalls", "follow", "stop_following", "get_followers", "offer_hand", "pick_up", "put_down", "withdraw_hand", "get_hands", "kick", "get_kicks", "set_limbs", "get_limbs", "ride", "dismount", "get_ride", "order", "get_orders", "bind_key", "unbind_key", "press_key", "get_key_binds", "set_camera_rig", "remove_camera_rig", "get_camera_rigs", "use_camera_rig", "shake_camera", "set_photo_mode", "get_photo_mode", "take_photo", "get_gamepad", "rumble_gamepad", "set_trigger", "remove_trigger", "get_triggers", "enable_trigger", "set_use", "remove_use", "get_uses", "enable_use", "use", "set_checkpoint", "get_checkpoint", "respawn", "get_ropes", "push_ropes", "get_footfalls", "set_window_minimized", "play_sound", "speak",
                         "record_audio", "get_audio", "set_sound_emitter", "remove_sound_emitter", "get_sound_emitters", "play_sound_emitter",
                         "set_reverb_zone", "remove_reverb_zone", "get_reverb_zones", "set_look_zone", "remove_look_zone", "get_look_zones",
                         "set_weather_zone", "remove_weather_zone", "use_weather_zones", "get_weather_zones", "set_weather_lens", "set_icicles", "save_game", "load_game", "list_saves", "get_save",
                         "set_autosave", "set_run_settings", "get_run_settings", "travel_player", "set_player_view", "set_player_start", "get_player_start", "set_fall_limit", "get_fall_limit", "get_game_ui", "set_game_ui", "show_toast", "set_ui_font", "remove_ui_font", "ui_load_screen",
                         "ui_remove_screen", "ui_set_values", "ui_click", "ui_key", "get_ui_events",
                         "get_ui_screen", "ui_set_marker", "ui_remove_marker", "get_ui_markers", "ui_fade", "get_menu", "open_menu",
                         "set_game_settings", "set_language", "remove_language", "get_languages", "set_player_keys", "set_water_falls", "get_water_falls", "set_water_rocks", "get_water_rocks", "set_live_water", "get_live_water", "settle_water", "bake_pose", "get_baked_poses", "clear_baked_poses", "set_figure_settings"):
            check(expected in names, f"tool {expected} is listed")

        info = tool("get_engine_info")
        check(info["frames_completed"] >= 0, "engine info")
        profile = tool("get_profiler", {"frames": 1})
        check(profile["kept"] >= 1 and len(profile["frames"]) == 1 and profile["frames"][0]["ms"] >= 0,
              f"the profiler keeps frames, got {profile}")
        tool("show_panel", {"name": "Profiler"})  # (drawn a few frames: its bars, with frames kept)
        for _ in range(3):
            call("ping")
        check(tool("set_profiler", {"paused": True})["paused"] and not tool("set_profiler", {"paused": False})["paused"],
              "the profiler pauses and resumes")
        tool("show_panel", {"name": "Profiler", "open": False})
        late_reader_gate(editor, tool, call, check)
        unseen_frames_gate(tool, call, check)

        way = tool("find_path", {"from": [0, 0, 0], "to": [5, 0, 0]})
        check(way["state"] in ("found", "failed"), "find_path answers")
        check(tool("get_nav")["settings"]["agent_radius"] > 0, "get_nav answers")
        # A nav link: made, listed, changed, refused when too long, removed.
        link = tool("set_nav_link", {"name": "smoke hop", "from": [0, 0, 0], "to": [3, 0, 0], "kind": "drop"})
        check(link["kind"] == "drop" and link["both_ways"] is False and abs(link["length"] - 3.0) < 1e-6, f"a nav link is made, got {link}")
        check(tool("set_nav_link", {"name": "smoke hop", "both_ways": True})["both_ways"] is True, "a nav link is changed")
        listed = tool("get_nav_links")
        check(listed["count"] == 1 and listed["links"][0]["name"] == "smoke hop", f"the nav link is listed, got {listed}")
        long = call("tools/call", {"name": "set_nav_link", "arguments": {"name": "smoke far", "from": [0, 0, 0], "to": [300, 0, 0]}})
        check(long.get("isError") is True, "a nav link longer than 64 m is refused")
        # Drawn in the viewport while editing (set_nav_view): seen from where the camera stands, and not when turned off.
        view = tool("set_nav_view", {"distance": 5000})
        check(view["links"] is True and view["distance"] == 5000 and view["max_links"] == 512, f"set_nav_view answers, got {view}")
        camera = tool("get_camera")
        tool("set_camera", {"position": [0, 2, 10], "look_at": [0, 0, 0]})
        tool("set_nav_link", {"name": "smoke seen", "from": [-1.5, 0, 0], "to": [1.5, 0, 0.5]})
        for _ in range(3):
            call("ping")
        seen = tool("get_nav_view")
        check(seen["drawn"] >= 1 and seen["lines"] >= 12, f"a nav link ahead of the camera is drawn in the viewport, got {seen}")
        tool("set_nav_view", {"links": False})
        for _ in range(3):
            call("ping")
        check(tool("get_nav_view")["drawn"] == 0, "nav links are not drawn when turned off")
        tool("remove_nav_link", {"name": "smoke seen"})
        tool("set_camera", {"position": camera["position"], "yaw": camera["yaw"], "pitch": camera["pitch"]})
        tool("set_nav_view", {"links": True, "distance": 150})
        check(tool("remove_nav_link", {"name": "smoke hop"})["count"] == 0, "the nav link is removed")
        check(tool("get_walker")["walkers"] == 0, "get_walker answers")
        heard = tool("play_sound", {"at": [30, 2, 0], "loudness": 100})
        check(len(heard["taps"]) >= 1 and abs(heard["taps"][0]["delay"] - heard["distance"] / 343.0) < 1e-6,
              "play_sound is heard late by its distance")
        check(tool("get_audio")["played"] == 1, "get_audio answers")
        # A sound emitter and a reverb zone where the camera is: heard, and the camera in the room, a frame later.
        here = tool("get_camera")["position"]
        tool("set_sound_emitter", {"name": "smoke", "sound": "tone", "position": [here[0] + 5, here[1], here[2]]})
        tool("set_reverb_zone", {"name": "smoke", "position": here, "size": 50, "seconds": 4})
        started = time.monotonic()
        while time.monotonic() - started < 30:
            call("ping")
            emitter = tool("get_sound_emitters", {"name": "smoke"})["emitters"][0]
            room = tool("get_reverb_zones")["room"]
            if "heard" in emitter and room is not None:
                break
        check(emitter.get("heard", {}).get("distance", 99) < 5.5 and (room or {}).get("zone") == "smoke",
              f"a sound emitter is heard and the camera is in its reverb zone, got {emitter} {room}")
        tool("remove_sound_emitter", {"all": True})
        tool("remove_reverb_zone", {"all": True})
        # A look zone where the camera is: its look is what the zones lay there; a graded, vignetted, grainy frame draws.
        tool("set_look_zone", {"name": "smoke", "position": here, "size": 50, "temperature": 0.5, "vignette": 0.4, "exposure": -1,
                               "film_grain": 0.3, "gain": [1.0, 0.9, 0.8]})
        tool("set_render_settings", {"grade_tint": 0.1, "vignette": 0.2})
        call("ping")
        looks = tool("get_look_zones")
        check(looks["view_in"] == 1 and abs(looks["look"]["temperature"] - 0.5) < 1e-6 and looks["zones"][0]["view_in"] == 1.0,
              f"the camera is in its look zone, got {looks}")
        tool("set_render_settings", {"grade_tint": 0, "vignette": 0})
        check(tool("remove_look_zone", {"all": True})["count"] == 0, "look zones are removed")
        shot = tool("fire", {"origin": [0, 2, -200], "direction": [0, 0, 1], "resolve": True})
        check("heard" in shot and len(shot["heard"]["report"]["taps"]) >= 1, "a shot is heard")

        before = tool("get_clear_color")
        tool("set_clear_color", {"r": 0.5, "g": 0.25, "b": 1.0})
        check(tool("get_clear_color") == {"r": 0.5, "g": 0.25, "b": 1.0}, "colour changed")
        tool("undo")
        check(tool("get_clear_color") == before, "undo restored the colour")
        history = tool("get_history")
        check(len(history["redo"]) == 1, "redo history has the undone change")

        bad = call("tools/call", {"name": "set_clear_color", "arguments": {"r": 2}})
        check(bad.get("isError") is True, "bad arguments are a tool error")

        log = tool("get_log", {"count": 200})
        check(any("MCP server" in line["text"] for line in log["lines"]), "log readable")

        shot = call("tools/call", {"name": "capture_screenshot",
                                   "arguments": {"max_width": 1600,
                                                 "file_name": "mcp_smoke"}})
        check(not shot.get("isError"), "screenshot taken")
        images = [c for c in shot["content"] if c["type"] == "image"]
        check(len(images) == 1 and images[0]["mimeType"] == "image/png", "one PNG image")
        width, height, pixels = decode_png(base64.b64decode(images[0]["data"]))
        info = shot["structuredContent"]
        check((width, height) == (info["width"], info["height"]), "PNG size matches")
        # The viewport (centre of the default layout) shows the background
        # colour, sRGB-encoded: linear (0.15, 0.34, 0.71) is about (108, 157, 219).
        x, y = int(width * 0.47), int(height * 0.3)
        r, g, b, _ = pixels[(y * width + x) * 4:(y * width + x) * 4 + 4]
        check(abs(r - 108) <= 3 and abs(g - 157) <= 3 and abs(b - 219) <= 3,
              f"viewport pixel is the background colour, got {(r, g, b)}")
        check(os.path.isfile(info["saved_to"]), "screenshot saved")

        settings = tool("get_render_settings")
        check(settings["gi"] is True and settings["gi_bricks_per_frame"] == 256 and settings["gi_ms_per_frame"] == 1.5, "global illumination is on by default")
        check(settings["reflections"] is True and settings["screen_space_reflections"] is True,
              "reflections are on by default")
        # Lighting the voxel world, the screen reflections pass, ambient
        # occlusion, contact shadows and skin's spread are heavy on the
        # software GPU CI runs on (full-size passes, with GPU validation): off
        # for the other gates (the renderer's own d3d12 tests check them), on
        # in gi_gate.
        tool("set_render_settings", {"gi": False, "screen_space_reflections": False,
                                     "ambient_occlusion": False, "contact_shadows": False,
                                     "subsurface_scattering": False})
        for gate in (build_scene, world_gate, lod_gate, kit_gate, voxel_gate, far_field_gate,
                     terrain_gate, shadow_gate, weather_gate, physics_gate, player_gate, gi_gate, n1_gate, crowd_gate):
            # Each gate's time, so a run near the timeout shows which one grew.
            started = time.monotonic()
            frames = tool("get_engine_info")["frames_completed"]
            gate(tool, call, check)
            frames = tool("get_engine_info")["frames_completed"] - frames
            print(f"mcp_smoke: {gate.__name__} took {time.monotonic() - started:.1f} s, "
                  f"{frames} frames", flush=True)

        sample = os.environ.get("GIANT_SAMPLE_SCRIPTS")
        if sample:
            # C# scripts: the sample fades the background through commands.
            history_before = len(tool("get_history")["undo"])
            tool("load_scripts", {"path": sample})
            for _ in range(200):
                if tool("get_scripts")["running"] == 1:
                    break
            check(tool("get_scripts")["running"] == 1, "the sample script runs")
            for _ in range(60):
                call("ping")  # let a few frames pass
            lines = tool("get_log", {"count": 200})["lines"]
            check(any("Hello from C#" in line["text"] for line in lines), "the script logged")
            check(tool("get_clear_color") != before, "the script changed the background")
            check(len(tool("get_history")["undo"]) == history_before,
                  "script changes stay out of the undo history")
            # A file that is no assembly, loaded in place of the running scripts: they run on.
            noise = os.path.join(tempfile.mkdtemp(prefix="giant_smoke_scripts_"), "Noise.dll")
            with open(noise, "wb") as f:
                f.write(b"not an assembly\n" * 64)
            tool("load_scripts", {"path": noise})
            for _ in range(10):
                call("ping")
            still = tool("get_scripts")
            check(still["running"] == 1 and os.path.normcase(still["loaded"]) == os.path.normcase(sample),
                  f"a file that cannot load leaves the running scripts, got {still}")
            tool("unload_scripts")
            call("ping")
            check(tool("get_scripts")["loaded"] == "", "scripts unloaded")

            # Load then unload sent together (usually handled in one frame):
            # the latest request wins, so nothing stays loaded.
            ids = []
            for name, arguments in (("load_scripts", {"path": sample}), ("unload_scripts", {})):
                next_id += 1
                ids.append(next_id)
                editor.stdin.write(json.dumps({"jsonrpc": "2.0", "id": next_id,
                                               "method": "tools/call",
                                               "params": {"name": name, "arguments": arguments}}) + "\n")
            editor.stdin.flush()
            replies = [json.loads(editor.stdout.readline()) for _ in ids]
            check([r.get("id") for r in replies] == ids, "replies to both requests, in order")
            for _ in range(30):
                call("ping")  # let the requests apply
            state = tool("get_scripts")
            check(state["loaded"] == "" and state["running"] == 0,
                  f"load then unload leaves nothing loaded, got {state}")
            mod_scripts_gate(tool, call, check, sample, settings_folder)
        else:
            print("mcp_smoke: C# scripts skipped (GIANT_SAMPLE_SCRIPTS not set)")

        tool("quit_editor")
        code = editor.wait(timeout=TIMEOUT)
        check(code == 0, f"editor exit code {code}")
    except Exception as error:  # report and fail
        print(f"mcp_smoke: {error}", file=sys.stderr)
        editor.kill()
        editor.wait()
        return 1
    finally:
        timer.cancel()
        shutil.rmtree(settings_folder, ignore_errors=True)

    # A client that just goes away must not leave the editor running.
    editor = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                              stderr=None)
    editor.stdin.close()
    try:
        code = editor.wait(timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        editor.kill()
        print("mcp_smoke: editor kept running after the client disconnected", file=sys.stderr)
        return 1
    if code != 0:
        print(f"mcp_smoke: editor exit code {code} after disconnect", file=sys.stderr)
        return 1

    # A client that crashes with requests in flight (both pipes close while
    # the editor still has replies to write) must not kill the editor.
    editor = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=None)
    ping = (json.dumps({"jsonrpc": "2.0", "id": 1, "method": "ping"}) + "\n").encode()
    editor.stdout.close()
    try:
        editor.stdin.write(ping * 200)
        editor.stdin.close()
    except (BrokenPipeError, OSError):
        pass  # the editor may already have closed; its exit code is checked below
    try:
        code = editor.wait(timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        editor.kill()
        print("mcp_smoke: editor kept running after the client crashed", file=sys.stderr)
        return 1
    if code != 0:
        print(f"mcp_smoke: editor exit code {code} after the client crashed", file=sys.stderr)
        return 1
    print("mcp_smoke: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
