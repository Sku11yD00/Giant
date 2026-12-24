#!/usr/bin/env python3
"""Stress run of ropes strung over pitched roofs on the real GPU: not a gate (it fails nothing).

    python rope_roofs_stress_probe.py <full path to giant_editor.exe> [width height] [editor options...]

Builds the sandbox's town, stands nine sheds with pitched roofs (cubes: what
ropes are kept out of) in a grid and strings eight lines over each in every
direction, their ends held clear of the roof and with slack enough to sag
through it were nothing there, and drops two loose ropes onto each. Lets them
settle, then counts the lines with a point under their roof's top or inside
the shed, takes pictures, pushes all of them hard, lets them settle and counts
again. Prints a JSON summary last. A step that fails is noted and the rest go on.
"""
import json
import math
import random
import sys

from gate_common import Editor
from n2_gate import set_resolution
import sandbox

AT = (-22.0, 9.0, 34.0)
MIDDLE = (-8.0, 13.5)
SPACING = 9.0
TAN = math.tan(math.radians(30.0))


def roof_top(ground, dz):
    """The height of the roof's upper face over a place `dz` from the ridge, and of the shed's top beyond it."""
    if abs(dz) <= 1.6:
        return ground + 3.0 + (0.8 - abs(dz)) * TAN + 0.1 / math.cos(math.radians(30.0))
    return ground + 2.5


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (2560, 1440)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    editor = Editor(sys.argv[1], args, "rope_roofs_stress_probe", timeout=1800)
    summary = {}
    tool = editor.tool
    rng = random.Random(577)

    def attempt(what, call):
        try:
            summary[what] = call()
        except Exception as error:  # noqa: BLE001 (a probe: the rest is still wanted)
            summary[what] = {"error": str(error)}

    def picture(what):
        editor.hover(60)
        times = sorted(tool("get_engine_info")["frame_times"]["recent_ms"][-60:])
        saved = tool("capture_screenshot", {"max_width": 3840, "file_name": f"rope_roofs_{what}"}).get("saved_to")
        return {"saved_to": saved, "median_ms": round(times[len(times) // 2], 2), "worst_ms": round(times[-1], 2)}

    def brief():
        got = tool("get_ropes")
        return {key: value for key, value in got.items() if not isinstance(value, (list, dict))}

    try:
        info = tool("get_engine_info")
        summary["adapter"] = f"{info['adapter']} ({info['backend']})"
        summary["pixels"] = list(set_resolution(editor, *size))
        sandbox.build_town(tool, clock=16.5)
        tool("set_time", {"on": False})
        sheds = [(MIDDLE[0] + SPACING * (i - 1), MIDDLE[1] + SPACING * (j - 1)) for i in range(3) for j in range(3)]
        heights = tool("get_terrain", {"points": [[AT[0], AT[2]]] + [[x, z] for (x, z) in sheds]})["heights"]
        eye = [AT[0], heights[0] + AT[1], AT[2]]
        tool("set_camera", {"position": eye, "look_at": [MIDDLE[0], heights[5] + 2.0, MIDDLE[1]]})
        lines = []  # (id, shed index, origin, held)
        failed = 0
        for k, (x, z) in enumerate(sheds):
            ground = heights[1 + k]
            try:
                tool("create_entity", {"name": f"shed {k}", "shape": "cube", "position": [x, ground + 1.25, z], "scale": [4.0, 2.5, 3.0]})
                for lean in (30.0, -30.0):
                    tool("create_entity", {"name": f"roof {k}", "shape": "cube", "position": [x, ground + 3.0, z + (0.8 if lean > 0 else -0.8)],
                                           "rotation": {"pitch": lean}, "scale": [4.4, 0.2, 2.0]})
            except Exception as error:  # noqa: BLE001
                summary[f"shed {k}"] = {"error": str(error)}
                continue
            for n in range(8):
                angle = rng.uniform(0.0, math.pi)
                reach_a, reach_b = rng.uniform(3.3, 4.6), rng.uniform(3.3, 4.6)
                a = [x + math.cos(angle) * reach_a + rng.uniform(-0.6, 0.6), ground + rng.uniform(4.2, 5.6), z + math.sin(angle) * reach_a + rng.uniform(-0.6, 0.6)]
                b = [x - math.cos(angle) * reach_b + rng.uniform(-0.6, 0.6), ground + rng.uniform(4.2, 5.6), z - math.sin(angle) * reach_b + rng.uniform(-0.6, 0.6)]
                body = {"name": f"line {k} {n}", "shape": "rope", "position": a,
                        "rope": {"end": [b[0] - a[0], b[1] - a[1], b[2] - a[2]], "hold_end": True, "slack": rng.uniform(1.1, 1.45),
                                 "thickness": rng.choice([0.03, 0.05, 0.08]), "look": rng.choice(["rope", "rope", "chain"])}}
                try:
                    lines.append((tool("create_entity", body).get("id"), k, a, True))
                except Exception:  # noqa: BLE001
                    failed += 1
            for n in range(2):
                a = [x + rng.uniform(-1.5, 1.5), ground + 5.5, z + rng.uniform(-1.0, 1.0)]
                body = {"name": f"loose {k} {n}", "shape": "rope", "position": a,
                        "rope": {"end": [0.0, -rng.uniform(4.0, 7.0), 0.0], "hold_end": False, "slack": 1.0,
                                 "thickness": rng.choice([0.04, 0.08]), "look": rng.choice(["rope", "chain"])}}
                try:
                    lines.append((tool("create_entity", body).get("id"), k, a, False))
                except Exception:  # noqa: BLE001
                    failed += 1
        summary["lines_made"] = len(lines)
        summary["lines_refused"] = failed

        def measure():
            """Lines with a point under their roof's top face (by more than 6 cm) or inside the shed's walls."""
            under, worst, asleep, touching, seen, unread = 0, 0.0, 0, 0, 0, 0
            worst_of = None
            for (rope_id, k, origin, held) in lines:
                if not isinstance(rope_id, int):
                    continue
                try:
                    line = tool("get_ropes", {"id": rope_id})["line"]
                except Exception:  # noqa: BLE001
                    unread += 1
                    continue
                seen += 1
                asleep += 1 if line.get("asleep") else 0
                touching += 1 if line.get("touching", 0) > 0 else 0
                (x, z), ground = sheds[k], heights[1 + k]
                deepest = 0.0
                for p in line.get("points", []):
                    px, py, pz = origin[0] + p[0], origin[1] + p[1], origin[2] + p[2]
                    if abs(px - x) < 1.95 and abs(pz - z) < 1.6:
                        deepest = max(deepest, roof_top(ground, pz - z) - py)
                    elif abs(px - x) < 1.95 and abs(pz - z) < 1.45:
                        deepest = max(deepest, ground + 2.5 - py)
                if deepest > 0.06:
                    under += 1
                if deepest > worst:
                    worst, worst_of = deepest, rope_id
            return {"lines_read": seen, "unread": unread, "under_their_roof": under, "deepest_under_m": round(worst, 3), "deepest_line": worst_of,
                    "asleep": asleep, "touching_a_solid": touching}

        editor.hover(1500)  # they fall and settle
        attempt("ropes_settled", brief)
        attempt("measure_settled", measure)
        attempt("picture_front", lambda: picture("front"))
        attempt("camera_top", lambda: tool("set_camera", {"position": [MIDDLE[0] - 3.0, heights[5] + 30.0, MIDDLE[1] + 6.0],
                                                          "look_at": [MIDDLE[0], heights[5] + 2.0, MIDDLE[1]]}))
        attempt("picture_top", lambda: picture("top"))
        attempt("camera_close", lambda: tool("set_camera", {"position": [MIDDLE[0] - 6.0, heights[5] + 5.5, MIDDLE[1] + 7.0],
                                                            "look_at": [MIDDLE[0], heights[5] + 3.0, MIDDLE[1]]}))
        attempt("picture_close", lambda: picture("close"))
        # Pushed hard, three times from three sides, then left to settle.
        for round_of, velocity in enumerate(([6.0, 3.0, -8.0], [-8.0, 4.0, 5.0], [0.0, -9.0, 0.0])):
            attempt(f"push {round_of}", lambda velocity=velocity: tool("push_ropes", {"position": [MIDDLE[0], heights[5] + 3.0, MIDDLE[1]],
                                                                                    "radius": 30.0, "velocity": velocity}))
            editor.hover(120)
            attempt(f"measure_pushed {round_of}", measure)
        attempt("picture_pushed", lambda: picture("pushed"))
        editor.hover(1500)
        attempt("ropes_last", brief)
        attempt("measure_last", measure)
        attempt("picture_last", lambda: picture("last"))
    finally:
        try:
            editor.close()
        except Exception:  # noqa: BLE001
            editor.kill()
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
