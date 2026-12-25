#!/usr/bin/env python3
"""Walk-in stress probe: the open world stays one running world when the player walks into a building
and down into a dungeon under the ground and back out, with no loading screen and no hitch.

The world (an open world on disk, streamed as a game streams it):
  ground    1 km of gentle hills
  building  a room with a doorway, walked into and out of
  dungeon   a stairwell slot cut out of the ground with the hole brush (sculpt_terrain op hole), a ramp
            down it 15 m, and a 360 m tunnel under the ground (fixed cubes: floor, walls, ceiling)
  outside   a giant (the stand-in person grown 20 times) walking across the hills, a storm coming in,
            a crate stack knocked over, all left running while the player is underground

What it reads (each a FAIL when wrong):
  hole      the ground reads none over the slot and ground right beside it; a ray down the slot hits the
            ramp, not the ground's lid; the hole is kept by save_world, open_world and a game save
  walk      the player walks the whole way on its own feet (on the ground or the ramp, never falling more
            than a step), never stopped by the hole's edge
  seamless  no frame of the walk is `arriving` (a view jump's loading shares); frame times of the walk:
            the worst under 100 ms and few hitches (frames 1.5x the median and 2 ms over it)
  alive     while underground the giant walked on, the weather turned to the storm, the knocked crates
            stayed where they fell, the clock moved
  save      save_game deep in the tunnel and load_game put the player back there, on the tunnel's floor,
            with the hole still a hole
  culling   what is drawn deep in the tunnel against out on the hills (scene_instances, clusters,
            triangles; the GPU's frame ms on a real GPU): written, and a note when the tunnel draws over
            half of what the hills do (the outside is not hidden underground)

    python dungeon_walk_probe.py giant_editor [--backend null --hidden ...]
Rows to dungeon_walk_out/rows.jsonl; pictures to the editor's screenshot folder (dungeon_*)."""
import json
import math
import os
import shutil
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"

HALF = 512.0
BASE = 30.0
HOUSE = (-100.0, 0.0)          # the building's middle (x, z); its doorway faces -z
MOUTH = (60.0, 0.0)            # where the stairwell slot starts; it runs +x
SLOT = 40.0                    # the slot's length (the ramp under it)
SLOT_HALF = 3.5                # half its width
DEPTH = 15.0                   # the tunnel's floor under the ground at the mouth
TUNNEL = 360.0                 # its length past the ramp
SEG = 20.0                     # a tunnel piece's length
# The giant's footfalls dent the ground all along her walk, across all four far-ground chunks (512 m):
# dented ground streams out with its cell and comes back dented (it keeps no chunk in), checked deep.
GIANT = (-300.0, -300.0)       # where the giant starts; she walks to GIANT_TO
GIANT_TO = (-300.0, 300.0)
STACK = (-60.0, -40.0)          # the crates knocked over before going down
STREAM_RADIUS = 192.0          # cells load this far round the camera (unloading 64 m past it)


def yaw_to(dx, dz):
    """set_player_input's yaw (degrees: 0 looks down -z, 90 down -x) for a way (dx, dz)."""
    return math.degrees(math.atan2(-dx, -dz))


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options = sys.argv[2:]
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "dungeon_walk_out")
    os.makedirs(out, exist_ok=True)
    folder = tempfile.mkdtemp(prefix="dungeon_walk_")
    world_folder = os.path.join(folder, "world").replace("\\", "/")
    person = os.path.join(folder, "person.glb").replace("\\", "/")
    write_person(person, detail=1.0)
    editor = Editor(exe, options, "dungeon_walk_probe", timeout=3600, cwd=here)
    tool = editor.tool
    real = editor.real_gpu()
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    failures, notes = [], []

    def row(r):
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("dungeon:", json.dumps(r), flush=True)

    def try_tool(name, arguments=None):
        try:
            return tool(name, arguments), None
        except Exception as e:  # noqa: BLE001
            return None, str(e)[:300]

    def ground(x, z):
        return tool("get_terrain", {"points": [[x, z]]})["heights"][0]

    def shot(name):
        if real:
            try_tool("capture_screenshot", {"max_width": 1920, "file_name": name})

    try:
        t0 = time.perf_counter()
        # --- the world ---------------------------------------------------------------------------------------
        tool("new_scene")
        tool("create_terrain", {"from": [-HALF, -HALF], "to": [HALF - 1, HALF - 1], "samples": 64,
                                "hills": {"base": BASE, "amplitude": 3, "size": 300, "octaves": 3, "seed": 11}})
        # The building's site and the dungeon's strip level (a tunnel under hills keeps its roof under them).
        tool("sculpt_terrain", {"op": "flatten", "points": [list(HOUSE)], "radius": 30, "strength": 1, "height": BASE})
        strip = [[MOUTH[0] + x, MOUTH[1]] for x in range(-20, int(SLOT + TUNNEL) + 40, 20)]
        tool("sculpt_terrain", {"op": "flatten", "points": strip, "radius": 24, "strength": 1, "height": BASE})
        g = BASE
        floor = g - DEPTH
        # The stairwell slot: a hole the ramp goes down through.
        # (Round dabs: the first a radius in, so the hole starts half a metre past the mouth, where the
        # ramp's top meets the ground.)
        cut = tool("sculpt_terrain", {"op": "hole", "points": [[MOUTH[0] + SLOT_HALF + 0.5, MOUTH[1]], [MOUTH[0] + SLOT, MOUTH[1]]],
                                      "radius": SLOT_HALF, "falloff": 0.0})
        mid = (MOUTH[0] + SLOT / 2, MOUTH[1])
        hole = {"tiles_changed": cut.get("tiles_changed"), "in_slot": ground(*mid),
                "beside_slot": ground(mid[0], mid[1] + SLOT_HALF + 2.5),
                "past_its_end": ground(MOUTH[0] - 6.0, MOUTH[1])}
        if hole["in_slot"] is not None:
            failures.append(f"hole: the ground reads {hole['in_slot']} in the slot (none wanted)")
        if hole["beside_slot"] is None or hole["past_its_end"] is None:
            failures.append(f"hole: no ground beside the slot ({hole})")

        cubes = []

        def cube(name, centre, size, rotation=None, color=(0.42, 0.4, 0.37)):
            c = {"name": name, "shape": "cube", "position": list(centre), "scale": list(size),
                 "base_color": list(color), "roughness": 0.85}
            if rotation:
                c["rotation"] = rotation
            cubes.append(c)

        # The building: a 10 x 10 m room, walls 4 m, a doorway 2 m wide in its -z wall, a roof.
        hx, hz = HOUSE
        cube("house_floor", (hx, g + 0.05, hz), (10, 0.1, 10), color=(0.5, 0.45, 0.35))
        cube("house_back", (hx, g + 2, hz + 5), (10, 4, 0.3))
        cube("house_left", (hx - 5, g + 2, hz), (0.3, 4, 10))
        cube("house_right", (hx + 5, g + 2, hz), (0.3, 4, 10))
        cube("house_front_a", (hx - 3, g + 2, hz - 5), (4, 4, 0.3))
        cube("house_front_b", (hx + 3, g + 2, hz - 5), (4, 4, 0.3))
        cube("house_lintel", (hx, g + 3.5, hz - 5), (2, 1, 0.3))
        cube("house_roof", (hx, g + 4.15, hz), (10.6, 0.3, 10.6), color=(0.35, 0.2, 0.15))
        # The ramp down the slot: its top at the ground at the mouth, its foot at the tunnel's floor.
        angle = math.degrees(math.atan2(DEPTH, SLOT))
        length = math.hypot(SLOT, DEPTH)
        thick = 0.6
        # (Its top face's middle at the slot's middle, half the drop down; the box's middle a half
        # thickness under that, along the ramp's up.)
        up = (math.sin(math.radians(angle)), math.cos(math.radians(angle)))
        cube("ramp", (MOUTH[0] + SLOT / 2 - up[0] * thick / 2, g - DEPTH / 2 - up[1] * thick / 2, MOUTH[1]),
             (length, thick, SLOT_HALF * 2 + 1.2), {"roll": -angle})
        # The stairwell's walls, from the tunnel's floor to a parapet over the ground.
        for side in (-1, 1):
            cube(f"well_wall{side}", (MOUTH[0] + SLOT / 2, (floor + g + 1.0) / 2, MOUTH[1] + side * (SLOT_HALF + 0.3)),
                 (SLOT + 2, g + 1.0 - floor, 0.6))
        # (Under the mouth only: the way in is over the ground at the mouth onto the ramp's top.)
        cube("well_end", (MOUTH[0] - 0.3, (floor + g - 0.05) / 2, MOUTH[1]), (0.6, g - 0.05 - floor, SLOT_HALF * 2 + 1.2))
        # The tunnel: floor, walls and ceiling a piece at a time, then its end wall.
        x0 = MOUTH[0] + SLOT
        pieces = int(TUNNEL / SEG)
        for k in range(pieces):
            cx = x0 + SEG * (k + 0.5)
            cube(f"t_floor{k}", (cx, floor - 0.5, MOUTH[1]), (SEG, 1.0, SLOT_HALF * 2 + 1.2), color=(0.3, 0.28, 0.25))
            for side in (-1, 1):
                cube(f"t_wall{k}_{side}", (cx, floor + 2.5, MOUTH[1] + side * (SLOT_HALF + 0.3)), (SEG, 5.0, 0.6))
            cube(f"t_roof{k}", (cx, floor + 5.3, MOUTH[1]), (SEG, 0.6, SLOT_HALF * 2 + 1.2))
        # (The roof's first piece meets the slot's end: the tunnel's roof starts where the hole stops.)
        cube("t_end", (x0 + TUNNEL + 0.3, floor + 2.5, MOUTH[1]), (0.6, 5.0, SLOT_HALF * 2 + 1.2))
        made, err = try_tool("create_entities", {"entities": cubes})
        if err:
            failures.append(f"create_entities: {err}")
        # Outside: a crate stack to knock over, a giant to walk the hills.
        sg = ground(*STACK)  # (the hills there: not the flattened strip's height)
        crates = [{"name": f"crate{i}", "shape": "cube", "body": "dynamic",
                   "position": [STACK[0], sg + 0.5 + i * 1.02, STACK[1]], "base_color": [0.6, 0.45, 0.3]}
                  for i in range(5)]
        crate_ids = tool("create_entities", {"entities": crates})["ids"]
        tool("import_mesh", {"path": person})
        her = tool("create_entity", {"name": "Giant", "shape": "mesh", "mesh": person, "body": "none",
                                     "position": [GIANT[0], ground(*GIANT), GIANT[1]]})["id"]
        tool("set_player_start", {"position": [hx, g + 0.1, hz - 30]})
        tool("set_time", {"on": True, "hours": 10.0, "speed": 120})
        # The ray down the slot meets the ramp (the ground's lid would be at g).
        ray, err = try_tool("raycast", {"origin": [mid[0], g + 10.0, mid[1]], "direction": [0, -1, 0]})
        hole["ray_down_slot_m"] = round(ray["distance"], 2) if ray and ray.get("hit") else None
        ramp_at_mid = g - DEPTH / 2
        if hole["ray_down_slot_m"] is None or abs((g + 10.0 - hole["ray_down_slot_m"]) - ramp_at_mid) > 0.5:
            failures.append(f"hole: a ray down the slot hit at {hole['ray_down_slot_m']} m "
                            f"(the ramp is {g + 10.0 - ramp_at_mid:.2f} m down)")
        row({"built": {"cubes": len(cubes), "hole": hole, "took_s": round(time.perf_counter() - t0, 1)}})

        # --- saved as an open world and opened again: streamed as a game streams it ------------------------
        tool("save_world", {"folder": world_folder})
        tool("set_camera", {"position": [hx, g + 1.7, hz - 30], "look_at": [hx, g + 1.7, hz]})
        tool("open_world", {"folder": world_folder})
        # A small load radius (a game's is 1.5 km): the walk's 560 m then streams cells in ahead and out
        # behind, the stairwell's and the tunnel's included, as a far bigger world would.
        tool("set_world_streaming", {"load_radius": STREAM_RADIUS, "unload_margin": 64})
        for k in range(120):  # (the world round the start comes in)
            editor.hover(10)
            w = tool("get_world")
            if ground(hx, hz - 30) is not None and not w.get("reading") and not w.get("waiting"):
                break
        else:
            failures.append("open_world: the world round the start never came in")
        streamed_before = tool("get_world")

        def where(i):
            e = tool("get_entity", {"id": i})
            p = (e.get("simulated") or {}).get("position") or e["position"]
            return p

        def her_feet():
            w = tool("get_walker", {"id": her})
            return (w.get("walker") or {}).get("feet") or where(her)

        _, err = try_tool("play", {"on": True})
        if err:
            failures.append(f"play: {err}")
            raise RuntimeError("no play")
        # --- the outside left running (play simulates: set going once it plays) ------------------------
        tool("grow", {"id": her, "size": 20.0, "seconds": 0})
        _, err = try_tool("walk_to", {"id": her, "to": [GIANT_TO[0], ground(*GIANT_TO), GIANT_TO[1]], "speed": 1.0})
        if err:
            failures.append(f"walk_to: {err}")
        # (Knocked over: `impact` loosens breakable kits only, so a heavy slug into the top crates.)
        editor.hover(60)  # (the stack settles: knocked over is judged from here)
        stacked = [where(i) for i in crate_ids]
        for i in (3, 4):
            _, err = try_tool("fire", {"origin": [STACK[0], sg + 0.5 + i * 1.02, STACK[1] - 6.0], "direction": [0, 0, 1],
                                       "speed": 120.0, "mass": 100.0, "penetration": 0.01})
            if err:
                failures.append(f"fire at the crates: {err}")
        editor.hover(120)
        # (open_world's view jump, made before play: its loading shares end before the walk is timed.)
        for _ in range(60):
            if not tool("get_engine_info").get("arriving"):
                break
            editor.hover(20)
        state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}
        walk = {"times": [], "worst_by_leg": {}, "slow": [], "arriving": {}, "falls": [], "stuck": []}
        leg_now = ["start"]

        def frames_since():
            # (Slow: a hitch on this machine, as judged at the end; 40 ms until the walk has a median.)
            t = walk["times"]
            m = sorted(t)[len(t) // 2] if len(t) >= 100 else None
            over = max(1.5 * m, m + 2.0) if m else 40.0
            info = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": over})
            ft = info["frame_times"]
            # (A slow frame's phases, where it was on the walk: what to fix.)
            for f in (ft.get("phases") or {}).get("slow", []):
                if len(walk["slow"]) < 20:
                    walk["slow"].append({"leg": leg_now[0], "ms": f["ms"], "cpu_ms": f["cpu_ms"],
                                         "phases": dict(sorted(f["phases"].items(), key=lambda kv: -kv[1])[:5]),
                                         "device": f.get("device")})
            new = ft["recorded"] - state["recorded"]
            state["recorded"] = ft["recorded"]
            recent = ft["recent_ms"]
            if info.get("arriving"):
                walk["arriving"][leg_now[0]] = walk["arriving"].get(leg_now[0], 0) + 1
            return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

        def walk_to(name, to, limit_s=90.0, sprint=True):
            """Walks the player to `to` (x, z), steering each few frames; True once within 1.2 m."""
            start = time.perf_counter()
            # (Only the walk's own frames: those of a save, a picture or a wait before it are not, and
            # go to what came before.)
            frames_since()
            leg_now[0] = name
            leg_times = []
            last = tool("get_player")
            while time.perf_counter() - start < limit_s:
                p = last["position"]
                dx, dz = to[0] - p[0], to[1] - p[2]
                if math.hypot(dx, dz) < 1.2:
                    tool("set_player_input", {"forward": 0.0})
                    leg_times += frames_since()
                    walk["times"] += leg_times
                    walk["worst_by_leg"][name] = round(max(leg_times, default=0.0), 1)
                    return True
                tool("set_player_input", {"forward": 1.0, "sprint": sprint, "yaw": yaw_to(dx, dz), "pitch": 0})
                editor.hover(4)
                now = tool("get_player")
                # (Down the ramp at a sprint: 8 m/s x sin 20.6 degrees, 2.8 m/s down; faster and off the
                # ground is a fall.)
                vy = (now.get("velocity") or [0, 0, 0])[1]
                if vy < -5.0 and not now.get("on_ground"):
                    walk["falls"].append({"leg": name, "at": [round(v, 1) for v in now["position"]], "vy": round(vy, 1)})
                last = now
                if len(walk["times"]) + len(leg_times) < 100000:
                    leg_times += frames_since()
            tool("set_player_input", {"forward": 0.0})
            walk["times"] += leg_times
            walk["worst_by_leg"][name] = round(max(leg_times, default=0.0), 1)
            walk["stuck"].append({"leg": name, "at": [round(v, 2) for v in last["position"]]})
            return False

        def drawn():
            # (One frame's GPU time is noisy: the median of 11 frames, and each pass's median.)
            reads = []
            for _ in range(11):
                editor.hover(2)
                reads.append(tool("get_engine_info"))
            lf = reads[-1]["last_frame"]
            med = lambda xs: sorted(xs)[len(xs) // 2]  # noqa: E731
            by_pass = {}
            for info in reads:
                for q in info["gpu"].get("passes") or []:
                    by_pass.setdefault(q["name"], []).append(q["ms"])
            passes = sorted(((n, med(v)) for n, v in by_pass.items()), key=lambda nv: -nv[1])[:10]
            return {"instances": lf["scene_instances"], "clusters": lf["scene_clusters"],
                    "triangles": lf["scene_triangles"],
                    "gpu_ms": round(med([i["gpu"]["frame_ms"] for i in reads]), 2),
                    "gpu_passes": {n: round(ms, 3) for n, ms in passes}}

        def face_slot():
            # (The same view at the mouth going down and coming back: looking down the slot, +x.)
            tool("set_player_input", {"forward": 0.0, "yaw": yaw_to(1.0, 0.0), "pitch": 0})

        legs = [("to the doorway", (hx, hz - 8)), ("into the building", (hx, hz)), ("out again", (hx, hz - 8)),
                ("to the mouth", (MOUTH[0] - 3.0, MOUTH[1])), ("down the ramp", (x0 + 2.0, MOUTH[1])),
                ("along the tunnel", (x0 + TUNNEL - 20.0, MOUTH[1]))]
        seen = {}
        inside = {}
        for name, to in legs:
            ok = walk_to(name, to)
            if name == "to the mouth":
                face_slot()
                editor.hover(30)
                # Streamed in as the walk came near (it was past the load radius at the start).
                reopened = ground(*mid)
                if reopened is not None:
                    failures.append(f"hole: the stairwell's cells streamed in with ground over the slot ({reopened})")
                seen["hills"] = drawn()
                shot("dungeon_mouth")
                # Underground from here: the giant's place, the weather and the clock as it goes down.
                inside["giant_before"] = her_feet()
                inside["crates_before"] = [where(i) for i in crate_ids]
                inside["clock_before"] = ((try_tool("get_time")[0] or {}).get("shown") or {}).get("hours")
                try_tool("set_weather", {"preset": "storm", "over_seconds": 20})
                inside["weather_set"] = json.dumps(tool("get_weather").get("weather"), sort_keys=True)
            if name == "into the building":
                shot("dungeon_building")
            if not ok:
                failures.append(f"walk: stuck on the way {name} at {walk['stuck'][-1]['at']}")
                break
        else:
            p = tool("get_player")
            under_floor = p["position"][1] - floor
            walk["deep"] = {"feet_over_floor_m": round(under_floor, 2), "on_ground": p.get("on_ground"),
                            "ground_over_head_m": round(g - p["position"][1], 1)}
            if abs(under_floor) > 0.3 or not p.get("on_ground"):
                failures.append(f"walk: deep in the tunnel the feet are {under_floor:.2f} m over its floor")
            editor.hover(30)
            seen["deep"] = drawn()
            seen["deep_hours"] = ((try_tool("get_time")[0] or {}).get("shown") or {}).get("hours")
            shot("dungeon_deep")
            # Down here a while: the outside goes on without the player. Its cells are past the load
            # radius now, so streaming would let them go; the giant (a walker, grown) and the knocked
            # crates keep theirs loaded (get_world's held) and walk and lie on. Looked at as it goes:
            # a cell let go drops her walk (no walker) and brings her back at her start.
            deep_watch = {"held": [], "ground_away": [], "dents": 0, "lost_walk": 0, "from_start_m": []}

            def from_start():
                # (Gone from the scene, or not walking: none.)
                w, _ = try_tool("get_walker", {"id": her})
                feet = ((w or {}).get("walker") or {}).get("feet")
                return math.dist((feet[0], feet[2]), GIANT) if feet else None

            for _ in range(6 if not real else 12):
                editor.hover(100)
                deep_watch["held"].append(tool("get_world").get("held", 0))
                gr = (tool("get_physics").get("ground") or {})
                deep_watch["ground_away"].append(gr.get("away", 0))
                deep_watch["dents"] = gr.get("dents", 0)
                d = from_start()
                if d is None:
                    # (Arrived and stopped is no loss: she stands at her goal.)
                    e, _ = try_tool("get_entity", {"id": her})
                    p = ((e or {}).get("simulated") or {}).get("position") or (e or {}).get("position")
                    if not p or math.dist((p[0], p[2]), GIANT_TO) > 30.0:
                        deep_watch["lost_walk"] += 1
                deep_watch["from_start_m"].append(None if d is None else round(d, 1))
            walk["deep_watch"] = deep_watch
            if deep_watch["lost_walk"]:
                failures.append(f"alive: the giant stopped walking {deep_watch['lost_walk']} times while the player was underground")
            # Her footprints behind her stream out with their cells (and keep no far-ground chunk in).
            if not deep_watch["dents"]:
                failures.append("streaming: the giant made no dents: dented ground streaming out was not tested")
            elif not any(deep_watch["ground_away"]):
                failures.append(f"streaming: the giant's {deep_watch['dents']} dents never streamed out with their cells")
            if not any(deep_watch["held"]):
                failures.append("alive: no cell was held for the live things outside while underground")
            # She walks straight away from her start: put back (her cell let go and read again), she
            # would be nearer it than before.
            seen_d = [d for d in deep_watch["from_start_m"] if d is not None]
            if any(b2 < a2 - 2.0 for a2, b2 in zip(seen_d, seen_d[1:])):
                failures.append(f"alive: the giant came back toward her start while underground {seen_d} (put back?)")
            # --- a game save deep in the tunnel -----------------------------------------------------------
            deep_at = tool("get_player")["position"]
            _, err = try_tool("save_game", {"slot": "deep", "wait": True})
            if err:
                failures.append(f"save_game underground: {err}")
            else:
                walk_to("on a little", (deep_at[0] - 30.0, MOUTH[1]))
                leg_now[0] = "load_game"  # (a load's view may jump: not the walk's)
                _, err = try_tool("load_game", {"slot": "deep", "wait": True})
                if err:
                    failures.append(f"load_game underground: {err}")
                else:
                    editor.hover(60)
                    p = tool("get_player")
                    back = math.dist(p["position"], deep_at)
                    walk["loaded"] = {"off_m": round(back, 3), "playing": p.get("playing", True),
                                      "on_ground": p.get("on_ground"), "hole": ground(*mid)}
                    if back > 0.5:
                        failures.append(f"load_game put the player {back:.2f} m from where it was saved")
                    if ground(*mid) is not None:
                        failures.append("load_game: the slot is ground again")
                    state["recorded"] = tool("get_engine_info")["frame_times"]["recorded"]
            # --- and back out ----------------------------------------------------------------------------
            out_ok = True
            for name, to in [("back along the tunnel", (x0 + 2.0, MOUTH[1])), ("up the ramp", (MOUTH[0] + 1.5, MOUTH[1])),
                             ("out onto the hills", (MOUTH[0] - 10.0, MOUTH[1] - 10.0))]:
                if not walk_to(name, to):
                    failures.append(f"walk: stuck on the way {name} at {walk['stuck'][-1]['at']}")
                    out_ok = False
                    break
            # What went on outside meanwhile.
            giant_after = her_feet()
            moved = math.dist(giant_after, inside["giant_before"])
            crates_after = [where(i) for i in crate_ids]
            crates_moved = max(math.dist(a, b) for a, b in zip(crates_after, inside["crates_before"]))
            # (Knocked over: the top crate is no longer where the stack put it.)
            fell = math.dist(inside["crates_before"][-1], stacked[-1])
            if fell < 0.5:
                failures.append(f"the shots did not knock the stack over (top crate {fell:.2f} m from where it stood): crates not judged")
            weather = tool("get_weather")
            alive = {"giant_walked_m": round(moved, 1), "crates_moved_m": round(crates_moved, 3),
                     "weather_blend": weather.get("progress"), "raining": (weather.get("sky") or {}).get("rain")}
            hours = ((try_tool("get_time")[0] or {}).get("shown") or {}).get("hours")
            alive["clock_hours"] = [inside.get("clock_before"), hours]
            if hours is None or hours == inside.get("clock_before"):
                failures.append(f"alive: the clock stood still while the player was underground ({alive['clock_hours']})")
            walk["alive"] = alive
            if moved < 5.0:
                failures.append(f"alive: the giant walked only {moved:.1f} m while the player was underground")
            if fell >= 0.5 and crates_moved > 0.25:
                failures.append(f"alive: the knocked crates moved {crates_moved:.2f} m (they lay still: a reset or a reload?)")
            if json.dumps(weather.get("weather"), sort_keys=True) != inside.get("weather_set") or weather.get("progress") != 1.0:
                failures.append(f"alive: the storm set going down did not come in (blend {weather.get('progress')})")
            # The hills again, from the mouth as before, in the storm and at the hour the deep view was
            # measured in (going down it was fair weather, and the clock runs): like with like.
            if out_ok:
                if walk_to("back to the mouth", (MOUTH[0] - 3.0, MOUTH[1])):
                    face_slot()
                    if seen.get("deep_hours") is not None:
                        try_tool("set_time", {"on": True, "hours": seen["deep_hours"]})
                    editor.hover(30)
                    seen["hills_storm"] = drawn()
                    shot("dungeon_mouth_storm")
                else:
                    notes.append("could not walk back to the mouth: the hills were not measured again in the storm")
        try_tool("play", {"on": False})
        times = walk.pop("times")
        if times:
            s = sorted(times)
            median = s[len(s) // 2]
            hitches = sum(1 for t in times if t > 1.5 * median and t > median + 2.0)
            walk["frames"] = {"n": len(s), "median_ms": round(median, 2), "p99_ms": round(s[int(len(s) * 0.99)], 2),
                              "worst_ms": round(s[-1], 2), "hitches": hitches}
            # (Timings are judged on a real GPU only: the null device's frames are the CPU's alone.)
            if real and s[-1] > 100.0:
                failures.append(f"seamless: a {s[-1]:.0f} ms frame on the walk")
            if real and hitches > max(3, len(s) // 200):
                failures.append(f"seamless: {hitches} hitches in {len(s)} frames of the walk")
        streamed = tool("get_world")
        walk["streamed"] = {k: streamed.get(k, 0) - streamed_before.get(k, 0)
                            for k in ("tiles_loaded", "tiles_unloaded", "entities_loaded", "entities_unloaded")}
        if not walk["streamed"]["tiles_loaded"] or not walk["streamed"]["tiles_unloaded"]:
            failures.append(f"the walk streamed no cells in and out ({walk['streamed']}): nothing was tested of streaming")
        walked_arriving = {k: v for k, v in walk["arriving"].items() if k != "load_game"}
        if walked_arriving:
            failures.append(f"seamless: the world was 'arriving' (a jump's loading shares) on the walk: {walked_arriving}")
        if walk["falls"]:
            failures.append(f"walk: the player fell {len(walk['falls'])} times: {walk['falls'][:4]}")
        walk["drawn"] = seen
        if seen.get("deep") and seen.get("hills_storm") and seen["hills_storm"]["gpu_ms"] > 0:
            ratio = seen["deep"]["gpu_ms"] / seen["hills_storm"]["gpu_ms"]
            walk["deep_gpu_over_hills_storm"] = round(ratio, 2)
            if real and ratio > 1.5:
                notes.append(f"GPU: deep in the tunnel costs {ratio:.1f}x the hills (same weather and hour): "
                             f"{seen['deep']['gpu_passes']} against {seen['hills_storm']['gpu_passes']}")
        if seen.get("deep") and seen.get("hills") and seen["hills"]["clusters"]:
            share = seen["deep"]["clusters"] / max(1, seen["hills"]["clusters"])
            walk["deep_draws_share_of_hills"] = round(share, 3)
            if share > 0.5:
                notes.append(f"culling: deep in the tunnel {share:.0%} of the hills' clusters are still drawn")
        row({"walk": walk, "took_s": round(time.perf_counter() - t0, 1)})
    except Exception as problem:  # noqa: BLE001
        failures.append(f"the probe stopped: {problem}")
    finally:
        log.close()
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
        shutil.rmtree(folder, ignore_errors=True)
    print("\ndungeon walk probe:", "PASS" if not failures else "FAIL")
    for f in failures:
        print("  -", f)
    for n in notes:
        print("  note:", n)
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
