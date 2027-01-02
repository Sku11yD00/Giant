#!/usr/bin/env python3
"""Makes the example's world and its guard anew, through the editor's commands: how the level in world/ came to be.

Usage, in a copy of this folder (world/ is written over): make_world.py <giant_editor> [editor options...]
"""
import os
import shutil
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

GREY, WALL, STONE = [0.55, 0.55, 0.55], [0.48, 0.5, 0.55], [0.5, 0.48, 0.42]


def level(t):
    def box(name, x, y, z, sx, sy, sz, colour=GREY):
        t("create_entity", {"shape": "cube", "name": name, "position": [x, y, z], "scale": [sx, sy, sz], "base_color": colour})

    t("create_entity", {"shape": "plane", "name": "Ground", "position": [0, 0, 0], "scale": [60, 1, 60], "base_color": [0.35, 0.36, 0.34]})
    for name, x, z, sx, sz in (("Wall north", 0, -20, 40, 1), ("Wall west", -20, 0, 1, 40), ("Wall east", 20, 0, 1, 40),
                               ("Wall south left", -11, 20, 18, 1), ("Wall south right", 11, 20, 18, 1)):
        box(name, x, 2, z, sx, 4, sz)
    box("Gate", 0, 2, 20, 4, 4, 0.4, [0.5, 0.3, 0.15])
    for i, (x, z, sx, sz) in enumerate(((-8, -8, 12, 1), (8, -4, 1, 14), (-6, 6, 1, 10), (4, 10, 12, 1), (12, -12, 8, 1))):
        box(f"Inner wall {i + 1}", x, 1.5, z, sx, 3, sz, WALL)
    box("Platform", 14, 1, 4, 8, 2, 8, STONE)
    for i in range(6):
        high = (i + 1) / 3
        box(f"Step {i + 1}", 14, high / 2, 8.35 + (5 - i) * 0.35, 3, high, 0.35, STONE)

    # What the game is about: three lanterns to take, a zone behind the gate.
    for i, (x, y, z) in enumerate(((-15, 1, -15), (14, 3, 4), (15, 1, -16))):
        t("create_entity", {"shape": "sphere", "name": f"Lantern {i + 1}", "position": [x, y, z], "scale": [0.4, 0.4, 0.4],
                            "base_color": [1, 0.7, 0.3], "emissive": [1, 0.6, 0.2], "body": "none",
                            "lamp": {"on": True, "color": [1, 0.7, 0.35], "intensity": 6, "range": 10}})
        t("set_use", {"name": f"lantern-{i + 1}", "position": [x, y, z], "reach": 2.5, "label": "take the lantern", "once": True,
                      "actions": [{"command": "play_sound", "args": {"sound": "tone", "at": [x, y, z], "loudness": 2}}]})
    t("set_trigger", {"name": "goal", "position": [0, 1, 23], "size": [6, 3, 4], "on_enter": [{"command": "show_toast", "args": {"text": "The gate"}}]})
    t("set_sound_emitter", {"name": "wind", "sound": "wind", "position": [0, 3, 0], "loudness": 1, "reach": 60})

    # Two guards, each on its round, chasing what they see.
    guard = t("create_entity", {"mesh": "assets/guard.glb", "name": "Guard model", "position": [0, 0, -40], "body": "none"})["id"]
    t("set_person_look", {"name": "guard", "entity": guard})
    t("delete_entities", {"ids": [guard]})
    for name, x, z in (("a", -12, -3), ("c", 3, -14)):
        t("create_place", {"name": name, "position": [x, 0, z], "radius": 1, "tags": ["beat"]})
    seen = {"to": "chase", "when": [{"is": "sensed", "kind": "sight"}]}
    there = [{"is": "arrived"}]
    t("set_behaviour", {"name": "guard", "states": [
        {"name": "out", "activity": "walk", "at": "place", "place": "a", "speed": 1.6, "transitions": [seen, {"to": "back", "when": there}]},
        {"name": "back", "activity": "walk", "at": "place", "place": "c", "speed": 1.6, "transitions": [seen, {"to": "out", "when": there}]},
        {"name": "chase", "activity": "hunt", "at": "stay", "transitions": [{"to": "out", "when": [{"is": "alarm_under", "value": 0.2}]}]}]})
    t("create_people", {"people": [{"look": "guard", "position": [-12, 0, -3], "name": "Guard one", "behaviour": "guard"},
                                   {"look": "guard", "position": [3, 0, -14], "name": "Guard two", "behaviour": "guard"}]})

    t("set_player_start", {"position": [0, 1.7, 16], "yaw": 0})
    t("set_time", {"on": True, "hours": 19.5, "speed": 0})
    t("set_fall_limit", {"height": -5})
    t("set_game_rules", {"name": "Three Lanterns", "version": "1", "scripts": "scripts/ThreeLanterns.dll",
                         "sounds": [{"name": "alarm", "path": "assets/alarm.wav"}], "climb": False})


def main():
    write_person(os.path.join("assets", "guard.glb"), 0.2)
    shutil.rmtree("world", ignore_errors=True)
    editor = Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "make_world", 300)
    try:
        level(editor.tool)
        editor.tool("save_world", {"folder": "world"})
        editor.tool("quit_editor")
        return editor.process.wait(timeout=60)
    finally:
        editor.timer.cancel()
        editor.process.kill()


if __name__ == "__main__":
    sys.exit(main())
