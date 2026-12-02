"""Checks the sandbox's own plan (no editor needed): python test_sandbox.py"""
import math
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sandbox import (ALWAYS_OK, GROW_BY, HER_START, PLAYER_START, POND, SIZES, SQUARE, STREET_HALF,  # noqa: E402
                     TOWN_RADIUS, crates, houses, hud_screen, key_plan, lanterns, parse, rest_clip, stalls,
                     townsfolk, trees)

# What a key may not be (the player's own) and what a key may run (as key_binds.cpp has them).
PLAYERS_KEYS = {"w", "a", "s", "d", "c", "space", "escape", "shift"}
KEY_COMMANDS = {"grow", "stop_growth", "order", "ride", "dismount", "follow", "stop_following", "offer_hand", "pick_up",
                "put_down", "withdraw_hand", "speak", "set_player_view"}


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

    wood = trees()
    check(len(wood) >= 30, f"a wood round the town: {len(wood)} trees")
    check(all(clear(x, z, 2.0) for x, z in wood), "no tree in a house or the pond")
    check(all(math.hypot(x, z) < TOWN_RADIUS + 50 for x, z in wood), "the trees stand on the flattened site")
    check(all(not (abs(x) < 10.0 and 0.0 < z < 90.0) for x, z in wood), "none between the player and her")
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
    check(math.hypot(HER_START[0] - PLAYER_START[0], HER_START[1] - PLAYER_START[1]) >= 20, "she begins a way off")

    # The keys: none the player's own, none twice, each a command a key may run, each grow a real change.
    plan = key_plan(7)
    keys = [key for key, _, _, _ in plan]
    check(len(set(keys)) == len(keys), "no key bound twice")
    check(not set(keys) & PLAYERS_KEYS, "none of the player's own keys")
    check(all(command in KEY_COMMANDS for _, command, _, _ in plan), "only commands a key may run")
    check(all(args.get("id", 7) == 7 for _, _, args, _ in plan), "her commands name her")
    check(not any(set(args) & {"wait", "force", "resolve"} for _, _, args, _ in plan), "no argument a key may not carry")
    grows = {key: args for key, command, args, _ in plan if command == "grow"}
    check(abs(grows["g"]["by"] * grows["h"]["by"] - 1.0) < 1e-5 and grows["g"]["by"] == GROW_BY, "H undoes G")
    check([grows[str(i + 1)]["size"] for i in range(len(SIZES))] == list(SIZES), "the digits are the sizes in order")
    check(all(0.01 <= size <= 1000 for size in SIZES), "sizes grow takes")
    check(set(ALWAYS_OK) <= set(keys), "the keys the check holds to are bound")
    orders = [args["order"] for _, command, args, _ in plan if command == "order"]
    check(sorted(orders) == ["come", "pick_up", "put_down", "ride", "stay"], f"the orders on keys: {orders}")

    # The screen: a line for her size, one for each thing said, and nothing the UI's format lacks.
    screen = hud_screen(plan)
    lines = screen["children"][0]["children"]
    said = [says for _, _, _, says in plan if says]
    check(len(lines) == len(said) + 2, "her size, each key's line and the player's own keys")
    check("{her_size:1}" in lines[0]["text"] and "{her_height:1}" in lines[0]["text"], "her size is filled in")
    check(all(line["type"] == "text" and len(line["text"].encode()) < 4096 for line in lines), "all text, none too long")
    check(all("{" not in line["text"] for line in lines[1:]), "no other line takes a value")

    # The clip a character stands in.
    check(rest_clip(["walk", "Idle_01", "run"]) == "Idle_01" and rest_clip(["walk", "run"]) == "walk"
          and rest_clip([]) is None, "its idle, else its first, else none")

    # The command line.
    with tempfile.TemporaryDirectory() as folder:
        mine = os.path.join(folder, "her.glb")
        open(mine, "wb").close()
        got = parse(["sandbox.py", "editor", "--character", mine, "--check", "--hidden", "--backend", "null"])
        check(got["editor"] == "editor" and got["character"] == mine.replace("\\", "/") and got["figure"] is None
              and got["check"] and got["options"] == ["--hidden", "--backend", "null"], f"the command line: {got}")
        for wrong in (["sandbox.py"], ["sandbox.py", "--check"], ["sandbox.py", "editor", "--character"],
                      ["sandbox.py", "editor", "--figure", os.path.join(folder, "none.glb")]):
            try:
                parse(wrong)
                check(False, f"{wrong} should be refused")
            except SystemExit:
                pass

    for failure in failures:
        print(f"test_sandbox: FAIL: {failure}", file=sys.stderr)
    print("test_sandbox: " + ("FAILED" if failures else "ok"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
