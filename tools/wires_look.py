#!/usr/bin/env python3
"""Road break probe (a real GPU): a dressed road whose roadside props are kicked, walked through and blown
down with its wires, with pictures and frame times, then a road edited by command. Rows and pictures to wires_look_out/.

    python road_break_probe.py giant_editor.exe [--hidden ...]"""
import json
import math
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "wires_look_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, sys.argv[2:], "road_break_probe", timeout=1800, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "rows.jsonl"), "a", encoding="utf-8")
    problems = []

    def row(name, **fields):
        fields["row"] = name
        log.write(json.dumps(fields) + "\n")
        log.flush()
        print("road_break:", name, json.dumps(fields)[:400], flush=True)

    def problem(text):
        problems.append(text)
        row("PROBLEM", text=text)

    def frames(count=120):
        recorded = editor.begin_frames()
        times = []
        editor.hover(count)
        times, recorded = editor.read_frames(times, recorded, 0)
        editor.end_frames(times)
        times = sorted(times[-count:]) or [0.0]
        return {"median": round(times[len(times) // 2], 2), "p99": round(times[int(len(times) * 0.99) - 1], 2), "max": round(times[-1], 2)}

    def shot(name, position, look):
        tool("set_camera", {"position": position, "look_at": look})
        time.sleep(1.0)
        editor.hover(30)
        tool("capture_screenshot", {"max_width": 1920, "file_name": f"roadbreak_{name}"})

    def stands(p):
        """Whether anything of the pole is left 3 m up where it stood."""
        for dx, dz in ((1.0, 0.0), (0.0, 1.0)):
            hit = tool("raycast", {"origin": [p["x"] - 4 * dx, 6.0, p["z"] - 4 * dz], "direction": [dx, 0, dz], "max_distance": 4.6})
            if hit.get("hit") and abs(hit.get("distance", 99) - 4) < 0.6:
                return True
        return False

    def props(kit=""):
        return [p for p in tool("get_road_props", {"step": 0, "limit": 2000})["props"] if kit in p["kit"]]

    try:
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_terrain", {"from": [-64, -64], "to": [575, 191], "samples": 64, "height": 3})
        path = [{"x": 0 + 20 * k, "z": 60 + 25 * math.sin(k * 0.45), "width": 7} for k in range(25)]
        tool("set_ground_recipe", {"steps": [{"kind": "path", "name": "High Street", "surface": "road", "path": path}]})
        got = tool("dress_road", {"name": "High Street", "style": "country"})
        row("dressed", count=got.get("count"))
        tool("set_time", {"on": True, "hours": 15, "day": 172, "latitude": 48, "speed": 0.0})
        time.sleep(4.0)
        poles = props("pole") or props("lamp")
        rails = props("rail") or props("guard")
        row("props", all=len(props()), poles=len(poles), rails=len(rails), kits=sorted({p["kit"] for p in props()}))
        if not poles:
            problem("no poles or lamps along the road")
            return 1
        p0 = poles[len(poles) // 2]
        y = 3.0
        shot("whole_before", [p0["x"] - 25, y + 6, p0["z"] - 22], [p0["x"], y + 3, p0["z"]])
        still = frames()
        row("still", **still)

        # Looks: the rails close, the wires between two poles, still and in a storm's wind (two moments).
        tool("set_weather", {"preset": "fair", "wind_speed": 2})
        time.sleep(1.5)
        if rails:
            r = rails[len(rails) // 2]
            shot("rail_close", [r["x"] - 4, y + 2.0, r["z"] - 5], [r["x"], y + 0.6, r["z"]])
            shot("rail_far", [r["x"] - 14, y + 5, r["z"] - 12], [r["x"] + 6, y + 0.6, r["z"]])
        q = min((p for p in poles if p["x"] > p0["x"] + 5), key=lambda p: p["x"])
        mid_x, mid_z = (p0["x"] + q["x"]) / 2, (p0["z"] + q["z"]) / 2
        eye, at = [mid_x, y + 5, mid_z - 26], [mid_x, y + 7, mid_z]
        shot("wires_calm", eye, at)
        tool("set_weather", {"wind_speed": 22, "wind_direction_degrees": 0})
        time.sleep(2.0)
        row("windy", **frames())
        # (Across the wires, seen along them: how far they hang aside.)
        eye, at = [p0["x"] - 5, y + 6, p0["z"] - 1.5], [q["x"], y + 6.5, q["z"]]
        tool("set_weather", {"wind_speed": 0})
        time.sleep(2.0)
        shot("sway_none", eye, at)
        tool("set_weather", {"wind_speed": 22})
        time.sleep(2.0)
        shot("sway_a", eye, at)
        time.sleep(0.7)
        shot("sway_b", eye, at)
        shot("wires_wind_near", [p0["x"] - 6, y + 5, p0["z"] - 8], [mid_x, y + 7, mid_z])
        tool("set_weather", {"wind_speed": 4})

        # A person and three giantesses beside the road, each kicks the prop before her.
        folder = tempfile.mkdtemp(prefix="giant_roadbreak_")
        person = os.path.join(folder, "person.glb")
        write_person(person, detail=0.1)
        tool("set_footfalls", {"on": True})
        tool("simulate", {"on": True})
        editor.hover(60)
        near = sorted(poles, key=lambda p: abs(p["x"] - p0["x"]))[:4]
        sizes = [1, 4, 12, 40]
        kicked = []
        for p, size in zip(near, sizes):
            it = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [p["x"], y, p["z"] - 1.2 - 0.6 * size], "body": "none"})["id"]
            if size != 1:
                tool("grow", {"id": it, "size": size, "seconds": 0})
            kicked.append((it, p, size))
        editor.hover(30)
        shot("kickers", [p0["x"] - 30, y + 14, p0["z"] - 45], [p0["x"], y + 5, p0["z"]])
        for it, p, size in kicked:
            try:
                tool("kick", {"id": it, "at": [p["x"], y + min(1.5, 0.45 * size), p["z"]]})
            except Exception as e:  # noqa: BLE001
                problem(f"kick of size {size} refused: {e}")
        worst = 0.0
        for k in range(40):
            f = frames(30)
            worst = max(worst, f["max"])
            if not tool("get_kicks")["kicks"]:
                break
        done = {k["id"]: k for k in tool("get_kicks")["done"]}
        for it, p, size in kicked:
            k = done.get(it, {})
            row("kick", size=size, kit=p["kit"], hit=k.get("hit"), loosened=k.get("loosened"), held=k.get("held"), surface=k.get("surface"))
            if not k.get("hit"):
                problem(f"a kick of size {size} at a {p['kit']} met nothing")
            # (Her body may have felled it before the kick lands, which then loosens nothing: is it down?)
            if size >= 12 and stands(p):
                problem(f"a giantess of {size} kicked a {p['kit']} and it still stands")
            if size == 1 and k.get("loosened"):
                problem(f"a person's kick broke a {p['kit']}")
        row("kicks_frames", worst_ms=round(worst, 2))
        # The wires of a pole that is down hang from its neighbours as ropes.
        wires, down = tool("get_road_props", {"step": 0, "limit": 1})["wires"], tool("get_ropes")
        row("wires", strung=wires, down=down["lines"], drawn=down["drawn"])
        if wires and not down["lines"]:
            problem("poles are down and no wire came down with them")
        shot("kicked", [p0["x"] - 30, y + 14, p0["z"] - 45], [p0["x"], y + 5, p0["z"]])
        shot("kicked_close", [near[2]["x"] - 9, y + 4, near[2]["z"] - 12], [near[2]["x"], y + 2, near[2]["z"]])

        for k, p in enumerate(near):
            shot(f"wires_down_{k}", [p["x"] - 14, y + 6, p["z"] - 18], [p["x"], y + 2.5, p["z"]])
        time.sleep(2.0)
        row("down_frames", **frames())

        # The biggest walks down the road through what stands along it.
        big = kicked[-1][0]
        far = poles[min(len(poles) - 1, len(poles) // 2 + 6)]
        try:
            tool("walk_to", {"id": big, "to": [far["x"], y, far["z"]], "speed": 20})
        except Exception as e:  # noqa: BLE001
            row("walk_refused", why=str(e)[:200])
        worst = 0.0
        for k in range(20):
            f = frames(30)
            worst = max(worst, f["max"])
        ph = tool("get_physics")
        row("walked", worst_ms=round(worst, 2), loose=ph.get("loose_pieces"), rubble=ph.get("rubble"), step_ms=ph.get("last_step_ms"))
        shot("walked", [p0["x"] + 40, y + 18, p0["z"] - 60], [far["x"], y + 6, far["z"]])

        # A blast on a guard rail, and a heavy thing dropped on the road.
        if rails:
            r = rails[len(rails) // 2]
            b = tool("impact", {"point": [r["x"], y + 0.6, r["z"]], "radius": 6.0, "impulse": 400000})
            row("blast", loosened=b.get("loosened"))
            if not b.get("loosened"):
                problem("a blast beside a guard rail loosened nothing")
            editor.hover(120)
            shot("blast", [r["x"] - 10, y + 5, r["z"] - 14], [r["x"], y + 1, r["z"]])
        mid = path[3]
        tool("create_entity", {"shape": "cube", "position": [mid["x"], y + 8, mid["z"]], "scale": [2, 2, 2], "body": "dynamic", "mass": 8000})
        editor.hover(240)
        shot("cracked", [mid["x"] - 6, y + 4, mid["z"] - 8], [mid["x"], y, mid["z"]])
        row("after", **frames())

        # Stopping stands everything up again.
        tool("simulate", {"on": False})
        editor.hover(60)
        if tool("get_ropes")["lines"]:
            problem("wires are still down after stopping")
        shot("whole_after", [p0["x"] - 25, y + 6, p0["z"] - 22], [p0["x"], y + 3, p0["z"]])

        # Editing: a point moved, a prop moved by hand and put back.
        t0 = time.monotonic()
        tool("change_path_point", {"name": "High Street", "point": 12, "x": path[12]["x"], "z": path[12]["z"] + 30})
        row("point_moved", ms=round((time.monotonic() - t0) * 1000))
        time.sleep(3.0)
        row("edited_frames", **frames(), props=len(props()))
        shot("edited", [path[12]["x"] - 40, y + 30, path[12]["z"] - 30], [path[12]["x"], y, path[12]["z"] + 30])
        tool("undo", {})
        time.sleep(2.0)
        row("undone", props=len(props()))
    finally:
        try:
            tool("simulate", {"on": False})
        except Exception:  # noqa: BLE001
            pass
        editor.close()
    row("END", problems=len(problems))
    for p in problems:
        print("road_break: PROBLEM", p)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
