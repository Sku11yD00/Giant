"""Checks the sandbox's own plan (no editor needed): python test_sandbox.py"""
import math
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sandbox import (ALWAYS_OK, FOREST_FROM, GROW_BY, HALF, HER_START, HOUSES_A_SIDE, HOUSE_SPACING,  # noqa: E402
                     PICK_UP_FROM, PLAYER_START, POND, SIZES, SQUARE, STREET_HALF, TOWN_RADIUS, crates,
                     forest_areas, grove_areas, houses, hud_screen, key_plan, lanterns, note_for, Notes, NOTE_SECONDS, parse, remembered,
                     set_pulse_voices, voice_files,
                     place_characters, rest_clip, stalls,
                     townsfolk, tree_kit, tree_reach, TREE_REACH, TREES)

# What a key may not be (the player's own) and what a key may run (as key_binds.cpp has them).
PLAYERS_KEYS = {"w", "a", "s", "d", "c", "space", "escape", "shift"}
KEY_COMMANDS = {"grow", "stop_growth", "growth_pulse", "order", "ride", "dismount", "follow", "stop_following", "offer_hand", "pick_up",
                "put_down", "withdraw_hand", "speak", "set_player_view", "ui_set_values"}


def main():
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    # The town: houses face each other over a street the player and a person fit down, clear of the square.
    town = houses()
    check(len(town) == 12 and len({(x, z) for x, z, _ in town}) == 12, "twelve houses, each its own place")
    check(all(abs(x) - 2.5 >= STREET_HALF - 1e-9 for x, _, _ in town), "their fronts leave the street free")
    check(all(z < SQUARE[1] - 12.0 for _, z, _ in town), "none stands in the square")
    check(all((yaw < 0) == (x > 0) for x, _, yaw in town), "each faces the street")
    check(len(lanterns()) == len(town) and all(abs(x) < STREET_HALF for x, _ in lanterns()), "a lantern a house, over the street")

    def clear(x, z, by):
        return (all(math.hypot(x - hx, z - hz) > by + 3.5 for hx, hz, _ in town)
                and math.hypot(x - POND[0], z - POND[1]) > POND[2] + by)

    grove = grove_areas()
    inside = lambda x, z, by: any(x0 - by < x < x1 + by and z0 - by < z < z1 + by for x0, z0, x1, z1 in grove)  # noqa: E731
    check(len(grove) >= 4 and all(x0 < x1 and z0 < z1 for x0, z0, x1, z1 in grove), "a grove round the town")
    check(all(not inside(hx, hz, 6.0 + 3.5) for hx, hz, _ in town), "no grove tree's crown over a house")
    check(all(not inside(POND[0] + POND[2] * math.sin(a / 8.0 * math.pi), POND[1] + POND[2] * math.cos(a / 8.0 * math.pi), 6.0)
              for a in range(16)), "nor over the pond")
    check(all(not inside(x, z, 6.0) for x, z in stalls()) and not inside(*HER_START, 6.0) and not inside(*PLAYER_START, 6.0),
          "nor over the stalls, her or the player")
    check(all(not inside(x, float(z), 0.0) for x in (-10.0, 0.0, 10.0) for z in range(0, int(FOREST_FROM) + 1)),
          "none between the player and her, nor behind her")
    check(all(max(abs(v) for v in area) <= FOREST_FROM for area in grove), "the grove ends where the forest begins")
    market = stalls()
    check(len(market) == 4 and all(clear(x, z, 1.5) for x, z in market), "four stalls, clear of the houses")
    check(all(math.hypot(x - PLAYER_START[0], z - PLAYER_START[1]) > 6 and math.hypot(x - HER_START[0], z - HER_START[1]) > 6
              for x, z in market), "no stall where the player or she begins")
    loose = crates()
    check(len(loose) == 12 and len(set(loose)) == 12, "three crates a stall")
    check(all(y >= 0.4 for _, y, _ in loose), "no crate begins in the ground")
    check(all(min(math.hypot(x - sx, z - sz) for sx, sz in market) > 1.3 + 0.4 for x, _, z in loose),
          "no crate begins inside a stall")
    folk = townsfolk()
    check(len(folk) == 10 and all(abs(x) < STREET_HALF - 1.0 for x, _ in folk), "ten people in the street")
    street_from = -(HOUSES_A_SIDE - 1) * HOUSE_SPACING + 30.0 - 8.0
    check(all(street_from < z < SQUARE[1] - 12.0 for _, z in folk), "none past either end of it")
    check(all(math.hypot(x - PLAYER_START[0], z - PLAYER_START[1]) > 2 for x, z in folk), "none where the player begins")
    strips = forest_areas()
    check(len(strips) == 4 and all(x0 < x1 and z0 < z1 and max(abs(v) for v in (x0, z0, x1, z1)) < HALF
                                   for x0, z0, x1, z1 in strips), "the forest's strips are on the ground")
    check(all(not (x0 < x < x1 and z0 < z < z1) for x0, z0, x1, z1 in strips
              for x in (-FOREST_FROM + 1, 0.0, FOREST_FROM - 1) for z in (-FOREST_FROM + 1, 0.0, FOREST_FROM - 1)),
          "and none of them over the town")
    check(len({tree_kit(kind, seed) for kind, seed, _, _, _ in TREES}) == len(TREES) >= 4
          and {kind for kind, _, _, _, _ in TREES} == {"broadleaf", "conifer"}
          and all(0.1 < radius < 0.5 and 8.0 <= height <= 24.0 for _, _, radius, height, _ in TREES),
          "made trees of both kinds, each with a trunk for her step to snap")
    # (The engine's default: 8000 N s for a trunk 0.25 m by 10 m. Weaker for its size, a falling tree fells the next.)
    check(all(strength / (radius * radius * height) >= 8000.0 / (0.25 * 0.25 * 10.0) for _, _, radius, height, strength in TREES),
          "none so weak for its size that a falling tree fells its neighbours")
    check([tree_reach(size) for size in (0.5, 1, 3, 7.9, 8, 10, 24, 30, 100, 150)]
          == [384.0, 384.0, 384.0, 384.0, 768.0, 768.0, 768.0, 1024.0, 1024.0, 1024.0],
          "the trees are drawn as themselves further the taller she is")
    check(all(128.0 <= reach <= 16384.0 for _, reach in TREE_REACH) and tree_reach(100) >= HALF - 8,
          "within what set_world_streaming takes, and at her full size to the forest's end")
    check(math.hypot(HER_START[0] - PLAYER_START[0], HER_START[1] - PLAYER_START[1]) >= 20, "she begins a way off")

    # The keys: none the player's own, none twice, each a command a key may run, each grow a real change.
    plan = key_plan(7)
    keys = [key for key, _, _, _, _ in plan]
    check(len(set(keys)) == len(keys), "no key bound twice")
    check(not set(keys) & PLAYERS_KEYS, "none of the player's own keys")
    check(all(command in KEY_COMMANDS for _, command, _, _, _ in plan), "only commands a key may run")
    check(all(args.get("id", 7) == 7 for _, _, args, _, _ in plan), "her commands name her")
    check(not any(set(args) & {"wait", "force", "resolve"} for _, _, args, _, _ in plan), "no argument a key may not carry")
    grows = {key: args for key, command, args, _, _ in plan if command == "grow"}
    check(abs(grows["g"]["by"] * grows["h"]["by"] - 1.0) < 1e-5 and grows["g"]["by"] == GROW_BY, "H undoes G")
    check([grows[str(i + 1)]["size"] for i in range(len(SIZES))] == list(SIZES), "the digits are the sizes in order")
    check(all(0.01 <= size <= 1000 for size in SIZES), "sizes grow takes")
    check(set(ALWAYS_OK) <= set(keys), "the keys the check holds to are bound")
    labels = [label for _, _, _, _, label in plan]
    check(all(isinstance(l, str) and 0 < len(l.encode()) <= 80 and l.isprintable() for l in labels),
          "every key says what it does on the pause menu's Controls page, in one short line")
    check(len(set(labels)) == len(labels), "no two keys say the same")
    orders = [args["order"] for _, command, args, _, _ in plan if command == "order"]
    check(sorted(orders) == ["come", "follow", "pick_up", "put_down", "ride", "stay"], f"the orders on keys: {orders}")

    # The screen: a line for her size, one for each thing said, and nothing the UI's format lacks.
    screen = hud_screen(plan)
    lines = screen["children"][0]["children"]
    said = [says for _, _, _, says, _ in plan if says]
    head, hint, listed = lines[:2], lines[2], lines[3]
    check("{her_size:1}" in head[0]["text"] and "{her_height:1}" in head[0]["text"], "her size is filled in")
    check(head[1]["text"] == "{note}" and head[1]["visible"] == "note", "the note shows only when there is one")
    check(hint["visible"] == "!keys_shown" and "K " in hint["text"], "hidden, the list says how to bring it back")
    check(listed["visible"] == "keys_shown" and len(listed["children"]) == len(said) + 1,
          "each key's line and the player's own keys, shown and hidden by a value")
    check(all(line["type"] == "text" and "{" not in line["text"] and len(line["text"]) <= 64
              for line in listed["children"]), "all text, short, none taking a value")
    shows = {key: args["values"]["keys_shown"] for key, command, args, _, _ in plan if command == "ui_set_values"}
    check(shows == {"k": True, "l": False}, "K shows the keys and L hides them")
    check(str(PICK_UP_FROM) in "".join(said) and PICK_UP_FROM in SIZES, "the size she picks up from is said and on a key")

    # The note under her size: why a key did nothing.
    coming = [{"order": "pick_up", "state": "coming"}]
    check(note_for(12, {"key": "g", "command": "grow", "ok": True}, [], []) == "", "nothing to say when all is well")
    check(note_for(12, {"key": "o", "command": "offer_hand", "ok": False, "error": "out of reach: it reaches 7.7 m"}, [], [])
          == "O: out of reach: it reaches 7.7 m", "a key refused says the command's own reason")
    check(note_for(12, {"key": "t", "command": "speak", "ok": False}, [], []).startswith("T: "), "or names the key at least")
    check(note_for(1, {"key": "n", "command": "stop_growth", "ok": False}, [], []) == "", "N with nothing growing says nothing")
    check("not on her shoulder" in note_for(12, {"key": "j", "command": "dismount", "ok": False}, [], []), "J with no ride")
    check("too small" in note_for(2, {"key": "e", "command": "order", "ok": True}, coming, []), "too small to pick up")
    check(note_for(9, {"key": "e", "command": "order", "ok": True}, coming, []) == "", "not said once her palm holds a person")
    check(note_for(2, None, [{"order": "pick_up", "state": "done"}], []) == "", "nor of an order that is done")
    check(note_for(12, None, [{"order": "ride", "state": "failed", "why": "no way there"}], []) == "She could not ride: no way there",
          "an order that failed says why")
    check(note_for(12, None, [], [{"why": "the palm is too small"}]) == "Her hand: the palm is too small", "a hand that cannot")
    check(len(note_for(12, {"key": "e", "command": "order", "ok": False, "error": "x" * 900}, [], [])) <= 160, "never a long one")
    # A note shows when it comes up or a key is pressed, and goes after a while though it stays true.
    notes = Notes()
    check(notes.take(0, "", 0.0) == "" and notes.take(1, "failed", 1.0) == "failed", "a note comes up with a press")
    check(notes.take(1, "failed", 1.0 + NOTE_SECONDS - 0.1) == "failed" and notes.take(1, "failed", 1.0 + NOTE_SECONDS) == "",
          "and goes after its time")
    check(notes.take(2, "failed", 20.0) == "failed", "the next press shows it again")
    check(notes.take(2, "other", 21.0) == "other" and notes.take(2, "", 22.0) == "", "one that changes shows at once")

    # The clip a character stands in.
    check(rest_clip(["walk", "Idle_01", "run"]) == "Idle_01" and rest_clip(["walk", "run"]) == "walk"
          and rest_clip([]) is None, "its idle, else its first, else none")

    # The command line.
    with tempfile.TemporaryDirectory() as folder:
        mine = os.path.join(folder, "her.glb")
        open(mine, "wb").close()
        got = parse(["sandbox.py", "editor", "--character", mine, "--check", "--hidden", "--backend", "null"])
        check(got["editor"] == "editor" and got["character"] == mine.replace("\\", "/") and got["figure"] is None
              and got["check"] and got["clock"] == 6.0 and got["options"] == ["--hidden", "--backend", "null"],
              f"the command line: {got}")
        check(got["animations"] == [], "no animation files unless given")
        idle, walk = os.path.join(folder, "idle.fbx"), os.path.join(folder, "walk.fbx")
        for path in (idle, walk):
            open(path, "wb").close()
        moves = parse(["sandbox.py", "editor", "--character", mine, "--animations", idle, walk, "--check",
                       "--animations", idle, "--hidden"])
        check(moves["animations"] == [idle.replace("\\", "/"), walk.replace("\\", "/")] and moves["check"]
              and moves["options"] == ["--hidden"], f"--animations takes the files up to the next option, each once: {moves}")
        # The character given is remembered beside it and used again when none is given; not with --mannequin or
        # --check, nor once its files are gone.
        last = os.path.join(folder, "last.json")
        given = parse(["sandbox.py", "editor", "--character", mine, "--animations", idle, walk])
        check(remembered(given, last) == given and os.path.isfile(last), "a character given is remembered")
        again = remembered(parse(["sandbox.py", "editor"]), last)
        check(again["character"] == given["character"] and again["animations"] == given["animations"],
              f"none given: the last one again: {again}")
        check(remembered(parse(["sandbox.py", "editor", "--mannequin"]), last)["character"] is None,
              "--mannequin: the stand-in")
        check(remembered(parse(["sandbox.py", "editor", "--check"]), last)["character"] is None, "--check: as given")
        other = os.path.join(folder, "other.glb")
        open(other, "wb").close()
        remembered(parse(["sandbox.py", "editor", "--character", other, "--check"]), last)
        check(remembered(parse(["sandbox.py", "editor"]), last)["character"] == given["character"],
              "--check with a character remembers nothing")
        more = os.path.join(folder, "run.fbx")
        open(more, "wb").close()
        added = remembered(parse(["sandbox.py", "editor", "--animations", more, walk]), last)
        check(added["character"] == given["character"] and added["animations"] == given["animations"] + [more.replace("\\", "/")],
              f"--animations alone: added to the remembered character's: {added}")
        check(remembered(parse(["sandbox.py", "editor"]), os.path.join(folder, "none.json"))["character"] is None,
              "nothing remembered: the stand-in")
        with open(last, "w", encoding="utf-8") as f:
            f.write('{"character": "' + os.path.join(folder, "gone.fbx").replace("\\", "/") + '", "animations": []}')
        check(remembered(parse(["sandbox.py", "editor"]), last)["character"] is None, "its file gone: the stand-in")
        with open(last, "w", encoding="utf-8") as f:
            f.write("not json")
        check(remembered(parse(["sandbox.py", "editor"]), last)["character"] is None, "a broken file: the stand-in")
        fast = parse(["sandbox.py", "editor", "--clock", "20"])
        check(fast["clock"] == 20.0 and fast["options"] == [], f"--clock 20: {fast}")
        for wrong in (["sandbox.py"], ["sandbox.py", "--check"], ["sandbox.py", "editor", "--character"],
                      ["sandbox.py", "editor", "--figure", os.path.join(folder, "none.glb")],
                      ["sandbox.py", "editor", "--clock"], ["sandbox.py", "editor", "--clock", "fast"],
                      ["sandbox.py", "editor", "--clock", "-1"],
                      ["sandbox.py", "editor", "--character", mine, "--animations"],
                      ["sandbox.py", "editor", "--character", mine, "--animations", "--check"],
                      ["sandbox.py", "editor", "--character", mine, "--animations", os.path.join(folder, "none.fbx")]):
            try:
                parse(wrong)
                check(False, f"{wrong} should be refused")
            except SystemExit:
                pass

        # Her animation files' clips are added to her before she is placed (and her clips listed).
        calls = []

        def tool(name, args):
            calls.append((name, args))
            if name == "add_animations":
                return {"added": [{"file": args["files"][0], "clips": ["Walk"], "warnings": ["3 channels left out"]}]}
            if name == "list_animations":
                return {"clips": [{"name": "Walk"}]}
            return {"id": len(calls)}

        _, _, said = place_characters(tool, 0.0, mine, None, folder, [walk])
        names = [name for name, _ in calls]
        check("add_animations" in names and calls[names.index("add_animations")][1] == {"path": mine, "files": [walk]},
              f"add_animations is called with her file and the animation files: {calls[:3]}")
        her_made = [i for i, (name, args) in enumerate(calls) if name == "create_entity" and args.get("name") == "Giantess"]
        check(her_made and names.index("add_animations") < her_made[0], "before she is placed")
        check(any("3 channels left out" in note for note in said), "its warnings are told")
        calls.clear()
        place_characters(tool, 0.0, mine, None, folder)
        check("add_animations" not in [name for name, _ in calls], "no add_animations without animation files")

        # Her pulse voices: those given, else the WAV files in the settings folder, loaded and handed on.
        laughs = os.path.join(folder, "laughs")
        os.makedirs(laughs)
        for name in ("Laugh_2.wav", "Laugh_1.WAV", "notes.txt"):
            open(os.path.join(laughs, name), "wb").close()
        found = voice_files(None, laughs)
        check([os.path.basename(f) for f in found] == ["Laugh_1.WAV", "Laugh_2.wav"], f"the folder's WAV files in order: {found}")
        check(voice_files(None, os.path.join(folder, "none")) == [] and voice_files([idle], laughs) == [idle],
              "none without the folder; those given win")
        voiced = parse(["sandbox.py", "editor", "--pulse-voices", found[0], found[1], "--check"])
        check(voiced["voices"] == [f.replace("\\", "/") for f in found] and voiced["check"], f"--pulse-voices: {voiced}")
        check(parse(["sandbox.py", "editor"])["voices"] is None, "no --pulse-voices: the folder's")
        calls.clear()
        loaded = set_pulse_voices(tool, found, said)
        check(loaded == ["pulse_voice_1", "pulse_voice_2"] and calls[-1] == ("set_growth_pulse", {"voices": loaded, "voice_pitch": 0.07}),
              f"each loaded as a sound and handed to the pulses: {calls}")

    for failure in failures:
        print(f"test_sandbox: FAIL: {failure}", file=sys.stderr)
    print("test_sandbox: " + ("FAILED" if failures else "ok"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
