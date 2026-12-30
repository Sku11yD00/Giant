"""Pictures of kicks, to look at: a giantess (KICK_SIZE times a person, default 10) kicks a building snapped
together from parts and a one-piece tower, and a person kicks a pane and a brick wall.

    python kick_look.py <path to giant_editor.exe> [--hidden --muted ...]

KICK_CHARACTER: a skinned .glb of one's own (default: the test person). Run beside gate_common.py. Pictures go
to screenshots/kick_<case>_<moment>.png; what each kick did is printed."""
import json
import os
import random
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402
from giant_hits_stress_probe import tower_pieces  # noqa: E402
from modular_stress_probe import layout, library  # noqa: E402

SIZE = float(os.environ.get("KICK_SIZE", "10"))


def main() -> int:
    editor = Editor(sys.argv[1], sys.argv[2:], "kick_look", timeout=900, cwd=os.getcwd())
    tool = editor.tool
    info = tool("get_engine_info")
    print(f"kick_look: {info['adapter']} ({info['backend']})", flush=True)
    person = os.environ.get("KICK_CHARACTER")
    if not person:
        person = os.path.join(tempfile.mkdtemp(prefix="giant_kick_look_"), "person.glb")
        write_person(person)

    def shot(name):
        editor.hover(2)
        tool("capture_screenshot", {"file_name": f"kick_{name}", "max_width": 1920})

    def scene(build):
        tool("simulate", {"on": False})
        tool("new_scene", {})
        tool("create_terrain", {"from": [-256, -256], "to": [255, 255], "samples": 64})
        for name, pieces in library().items():
            tool("create_kit", {"name": name, "breakable": True, "pieces": pieces, "replace": True})
        tool("create_kit", {"name": "tower", "breakable": True, "pieces": tower_pieces(), "replace": True})
        tool("set_footfalls", {"on": False})
        build()
        tool("simulate", {"on": True})
        for _ in range(600):
            editor.hover(5)
            p = tool("get_physics")
            if p["waiting"] == 0 and p["ground_waiting"] == 0:
                break

    def kick(case, who, eye, look_at, size=1, **args):
        tool("set_camera", {"position": eye, "look_at": look_at})
        editor.hover(30)
        shot(f"{case}_0_before")
        first = tool("kick", {"id": who, **args})
        seen, done, stage, frames = [], None, None, 0
        # (Wound back: as the swing begins. The foot on its way: most of a swing in, which takes a giant
        # longer. The foot where it landed.)
        tall = 1.8 * size
        after = {"striking": 0, "recovering": 2}
        names = {"striking": "winding", "recovering": "recovering"}
        swing = max(2, int(0.6 * 0.2 * tall ** 0.5 * 60))
        for _ in range(2000):
            editor.hover(1)
            now = tool("get_kicks")
            mine = [k for k in now["kicks"] if k["id"] == who]
            if mine:
                frames = frames + 1 if mine[0]["stage"] == stage else 0
                stage = mine[0]["stage"]
                if stage in after and stage not in seen and frames >= after[stage]:
                    seen.append(stage)
                    shot(f"{case}_{1 if stage == 'striking' else 3}_{names[stage]}")
                if stage == "striking" and "swing" not in seen and frames >= swing:
                    seen.append("swing")
                    shot(f"{case}_2_striking")
            done = next((k for k in now["done"] if k["number"] == first["number"]), None)
            if done:
                break
        editor.hover(20)
        peak = tool("get_smoke")["amount"]
        shot(f"{case}_4_just_after")
        editor.hover(240)
        shot(f"{case}_5_settled")
        p = tool("get_physics")
        smoke = tool("get_smoke")
        print("kick_look:", json.dumps({"case": case, "dust_m3": round(smoke["amount"]), "puffs": p["dust"], "dust_peak_m3": round(peak), **{n: (done or {}).get(n) for n in ("hit", "held", "surface", "speed", "loosened", "why")},
                                        "loose": p["loose_pieces"], "rubble": p["rubble"], "step_ms": round(p["last_step_ms"], 1)}), flush=True)

    def figure(x, z, size):
        it = tool("create_entity", {"shape": "mesh", "mesh": person, "position": [x, 0, z], "body": "none"})["id"]
        if size != 1:
            tool("grow", {"id": it, "size": size, "seconds": 0})
        editor.hover(20)
        return it

    def modular():
        tool("create_entities", {"entities": [{"kit": kit, "position": [x, y, z], "rotation": {"yaw": turn}}
                                              for kit, x, y, z, turn, _ in layout("brick", 3, random.Random(5))]})

    scene(modular)
    kick("modular", figure(1.8, -5.5 - 0.62 * SIZE, SIZE), [-22, 7, -24], [1, 4, -2], size=SIZE, at=[1.8, min(1.4, 0.45 * SIZE), -4.0])
    scene(lambda: tool("create_entity", {"kit": "tower", "position": [0, 0, 0]}))
    kick("tower", figure(1.8, -5.5 - 0.62 * SIZE, SIZE), [-22, 7, -24], [1, 4, -2], size=SIZE, at=[1.8, min(1.4, 0.45 * SIZE), -4.0])

    def fronts():
        # (Plain glass boxes, cut by the auto cut: what a window nobody modelled is.)
        made = tool("create_entities", {"entities": [{"shape": "cube", "position": [x - 1.5, 1.5, 0], "scale": [1, 3, 0.02], "surface": "glass"} for x in range(4)]})
        tool("make_breakable", {"ids": [e["id"] if isinstance(e, dict) else e for e in made.get("entities", made.get("ids", []))]})
        tool("create_entity", {"kit": "wall_brick", "position": [12, 0, 0]})

    scene(fronts)
    kick("person_pane", figure(0.5, -1.6, 1), [-3.5, 1.5, -3.5], [0.5, 1.0, -0.3])
    kick("person_brick", figure(12.5, -1.6, 1), [8.5, 1.5, -3.5], [12.5, 1.0, -0.3])
    editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
