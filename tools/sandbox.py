#!/usr/bin/env python3
"""The sample sandbox: a small town to walk in beside a giantess, every
growth system at work, on keys.

    python sandbox.py <path to giant_editor> [--character FILE] [--figure FILE]
                      [--check] [editor options...]

The editor opens, builds the town by commands (as any game would: nothing
here is special to the editor), puts her in the square, starts play and
shows the keys on screen. Play it in the editor's window: the mouse looks,
W A S D walk, Shift runs, Space jumps and climbs. The keys this adds
(`bind_key`, sandbox part 1):

    G / H      she grows by half again / shrinks back by as much
    1 to 5     her size: 1, 3, 10, 30 and 100 times a person's
    N          a growth spurt stops where it is
    F / X      she follows you / stays where she is
    R          she comes to you
    O          she lays a hand on the ground by you (within her reach: R first)
    E          she picks you up            Z   she puts you down
    Q          she sets you on her shoulder: your keys then walk her
    J          you get off her shoulder into her hand
    T          she speaks (deeper and louder the larger she is)
    V          first person / third person (sandbox part 2)
    - / =      third person: the camera further back / nearer

What it shows as you play: growth live (her hair, skin, shadow and the
light she blocks follow), walking at her size, footsteps that dent the
ground, knock the stalls and crates about, thud and shake your view,
following, the hand, being carried, climbing her (walk into her foot once
she is large and hold Space), riding and steering her, her voice by size.

`--character FILE`: your own character (.glb, .gltf or .fbx with a
skeleton whose joints are named as Mixamo's, Unreal's or Character
Creator's) as the giantess; it is read from where it is and never copied.
Without it a plain stand-in person is made (gate_person.py). `--figure
FILE`: the body drawn as yours in third person (default: the stand-in).

The script stays connected while you play (it keeps her size on screen):
close the editor's window to end it. Nothing is saved: a size, a hand, a
ride and the keys' targets belong to this run.

`--check` (no window needed: add --hidden --backend null): builds the
same town, presses every key through `press_key` and checks what each
did, then closes. The automated test of this script.
"""
import math
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

HALF = 512.0             # the ground: 16 x 16 cells of 64 m round the origin
SAMPLES = 32             # a tile's samples a side: 2 m apart
TOWN_RADIUS = 90.0       # the flattened site round the origin
STREET_HALF = 5.0        # the street runs down z, the houses' fronts this far either side
HOUSES_A_SIDE = 6
HOUSE_SPACING = 11.0
SQUARE = (0.0, 48.0)     # the open square at the street's end: where it begins (x, z)
HER_START = (0.0, 66.0)  # where she stands, across the square from the player
PLAYER_START = (0.0, 36.0)
POND = (52.0, 30.0, 16.0)  # x, z, radius
SIZES = (1, 3, 10, 30, 100)
GROW_BY = 1.5
ALWAYS_OK = ("g", "h", "1", "2", "3", "4", "5", "n", "f", "x", "r", "t", "v", "minus", "equals")


def houses():
    """The houses: (x, z, yaw degrees), two rows facing the street."""
    out = []
    for side in (-1.0, 1.0):
        for i in range(HOUSES_A_SIDE):
            z = round(-(HOUSES_A_SIDE - 1) * HOUSE_SPACING + i * HOUSE_SPACING + 30.0, 2)
            out.append((side * (STREET_HALF + 2.5), z, -90.0 if side > 0 else 90.0))
    return out


def lanterns():
    """A lantern over each house's door: (x, z)."""
    return [(math.copysign(STREET_HALF - 0.4, x), z) for x, z, _ in houses()]


def trees():
    """Trees in two rings round the town, clear of the street, the square and the pond: (x, z)."""
    out = []
    for ring, (radius, count) in enumerate(((70.0, 18), (110.0, 30))):
        for i in range(count):
            angle = 2.0 * math.pi * (i + 0.5 * ring) / count
            x, z = round(radius * math.sin(angle), 2), round(radius * math.cos(angle), 2)
            if math.hypot(x - POND[0], z - POND[1]) < POND[2] + 6.0 or (abs(x) < 14.0 and z > 0.0):
                continue
            out.append((x, z))
    return out


def stalls():
    """Market stalls round the square (breakable: her step knocks them down): (x, z)."""
    return [(SQUARE[0] + x, SQUARE[1] + z) for x, z in ((-11.0, -4.0), (11.0, -4.0), (-13.0, 6.0), (13.0, 6.0))]


def crates():
    """Loose crates stacked by the stalls: (x, y over the ground, z)."""
    out = []
    for sx, sz in stalls():
        toward = -1.0 if sx > SQUARE[0] else 1.0
        for i in range(3):
            out.append((sx + toward * 2.4, 0.4 + 0.8 * (i % 2), sz + (0.9 if i == 2 else 0.0)))
    return out


def townsfolk():
    """Where the town's people stand: (x, z)."""
    return [(round(STREET_HALF * 0.6 * math.sin(i * 2.4), 2), round(-44.0 + i * 7.0, 2)) for i in range(10)]


def key_plan(her):
    """The keys: (key, command, args, what it says on screen)."""
    plan = [("g", "grow", {"id": her, "by": GROW_BY, "seconds": 6}, "G / H  she grows / shrinks"),
            ("h", "grow", {"id": her, "by": round(1.0 / GROW_BY, 6), "seconds": 6}, None)]
    for i, size in enumerate(SIZES):
        plan.append((str(i + 1), "grow", {"id": her, "size": size, "seconds": 10},
                     "1 to 5  her size: " + ", ".join(str(s) for s in SIZES) + " times" if i == 0 else None))
    plan += [
        ("n", "stop_growth", {"id": her}, "N  her growth stops"),
        ("f", "follow", {"id": her}, "F / X  she follows / stays"),
        ("x", "order", {"id": her, "order": "stay"}, None),
        ("r", "order", {"id": her, "order": "come"}, "R  she comes to you"),
        ("o", "offer_hand", {"id": her}, "O  she offers her hand (once she is near: R first)"),
        ("e", "order", {"id": her, "order": "pick_up"}, "E / Z  she picks you up / puts you down"),
        ("z", "order", {"id": her, "order": "put_down"}, None),
        ("q", "order", {"id": her, "order": "ride"}, "Q / J  onto her shoulder / off it"),
        ("j", "dismount", {}, None),
        ("t", "speak", {"id": her}, "T  she speaks"),
        ("v", "set_player_view", {"view": "toggle"}, "V  first / third person"),
        ("minus", "set_player_view", {"zoom": 1.5}, "- / =  camera further / nearer"),
        ("equals", "set_player_view", {"zoom": 0.67}, None),
    ]
    return plan


def hud_screen(plan):
    """The keys and her size, top left."""
    lines = [{"type": "text", "text": "Her size: {her_size:1} x   ({her_height:1} m tall)", "font_size": 22,
              "color": "#ffe9b0", "outline": 1}]
    lines += [{"type": "text", "text": says, "font_size": 16, "color": "#ffffff", "outline": 1}
              for _, _, _, says in plan if says]
    lines.append({"type": "text", "text": "W A S D walk, Shift runs, Space jumps and climbs", "font_size": 16,
                  "color": "#c8c8c8", "outline": 1})
    return {"type": "panel", "stretch": [True, True], "children": [
        {"type": "panel", "anchor": [0, 0], "offset": [16, 16], "layout": "column", "gap": 4, "padding": 10,
         "background": "#00000080", "children": lines}]}


def parse(argv):
    """(editor, character, figure, check, editor options) from the command line."""
    if len(argv) < 2 or argv[1].startswith("--"):
        raise SystemExit(__doc__)
    out = {"editor": argv[1], "character": None, "figure": None, "check": False, "options": []}
    rest = argv[2:]
    while rest:
        arg = rest.pop(0)
        if arg in ("--character", "--figure"):
            if not rest:
                raise SystemExit(f"{arg} wants a file")
            path = os.path.abspath(rest.pop(0))
            if not os.path.isfile(path):
                raise SystemExit(f"{arg}: no file at {path}")
            out[arg[2:]] = path.replace("\\", "/")
        elif arg == "--check":
            out["check"] = True
        else:
            out["options"].append(arg)
    return out


def rest_clip(names):
    """The clip a character stands in until its clips are matched: its idle, else its first (None: no clips)."""
    for name in names:
        if "idle" in name.lower():
            return name
    return names[0] if names else None


def build_town(tool):
    """The ground, the town and the pond. Returns the town's ground height."""
    tool("new_scene")
    tool("create_terrain", {"from": [-HALF, -HALF], "to": [HALF - 1, HALF - 1], "samples": SAMPLES,
                            "hills": {"base": 20, "amplitude": 9, "size": 260, "octaves": 4, "seed": 11}})
    tool("set_terrain_material", {"base_color": [0.26, 0.33, 0.17], "roughness": 0.9})
    town_h = round(tool("get_terrain", {"points": [[0, 0]]})["heights"][0], 2)
    tool("sculpt_terrain", {"op": "flatten", "points": [[0, 0]], "radius": TOWN_RADIUS + 50, "strength": 1,
                            "height": town_h, "falloff": 0.4})
    # The pond: its bed cut, then filled to just under the bank.
    tool("sculpt_terrain", {"op": "lower", "points": [[POND[0], POND[1]]], "radius": POND[2] + 4, "strength": 3,
                            "falloff": 0.7})
    outline = [[round(POND[0] + POND[2] * math.cos(i * math.pi / 8), 2),
                round(POND[1] + POND[2] * math.sin(i * math.pi / 8), 2)] for i in range(16)]
    tool("create_water", {"name": "Pond", "kind": "lake", "level": town_h - 0.35, "outline": outline, "waves": 0.3})

    tool("create_kit", {"name": "house", "pieces": [
        {"name": "walls", "shape": "cube", "position": [0, 1.5, 0], "scale": [4, 3, 5], "base_color": [0.8, 0.75, 0.6]},
        {"name": "roof", "shape": "cube", "position": [0, 3.3, 0], "scale": [4.4, 0.6, 5.4],
         "base_color": [0.5, 0.15, 0.1]},
        {"name": "door", "shape": "cube", "position": [0, 1, 2.51], "scale": [1, 2, 0.05],
         "base_color": [0.3, 0.2, 0.1]},
    ]})
    tool("create_kit", {"name": "tree", "pieces": [
        {"name": "trunk", "shape": "cube", "position": [0, 1.5, 0], "scale": [0.35, 3, 0.35],
         "base_color": [0.35, 0.25, 0.15], "roughness": 0.9},
        {"name": "canopy", "shape": "sphere", "position": [0, 4.2, 0], "scale": [3, 3.4, 3],
         "base_color": [0.15, 0.4, 0.12], "roughness": 0.8, "sway": 0.3, "flutter": 1.5},
    ]})
    # A stall of posts, a counter and an awning: breakable, so a giant's step brings it down.
    post = [0.12, 2.2, 0.12]
    tool("create_kit", {"name": "stall", "breakable": True, "strength": 600, "pieces": [
        {"name": "counter", "shape": "cube", "position": [0, 0.5, 0], "scale": [2.6, 1.0, 1.2],
         "base_color": [0.45, 0.3, 0.16], "surface": "wood"},
        *[{"name": f"post {i}", "shape": "cube", "position": [1.2 * (1 if i % 2 else -1), 2.1, 0.5 * (1 if i < 2 else -1)],
           "scale": post, "base_color": [0.4, 0.27, 0.14], "surface": "wood"} for i in range(4)],
        {"name": "awning", "shape": "cube", "position": [0, 3.25, 0], "scale": [2.9, 0.1, 1.6],
         "base_color": [0.7, 0.12, 0.1]},
    ]})
    placed = [{"kit": "house", "position": [x, town_h, z], "rotation": {"yaw": yaw}} for x, z, yaw in houses()]
    spots = trees()
    heights = tool("get_terrain", {"points": [[x, z] for x, z in spots]})["heights"]
    placed += [{"kit": "tree", "position": [x, round(h, 2), z], "scale": [1.0 + 0.3 * (i % 3)] * 3}
               for i, ((x, z), h) in enumerate(zip(spots, heights))]
    placed += [{"kit": "stall", "position": [x, town_h, z], "rotation": {"yaw": 90.0 if x < SQUARE[0] else -90.0}}
               for x, z in stalls()]
    tool("create_entities", {"entities": placed})
    street_from = -(HOUSES_A_SIDE - 1) * HOUSE_SPACING + 30.0 - 8.0
    street_to = SQUARE[1] - 12.0
    tool("create_entity", {"name": "Street", "shape": "cube",
                           "position": [0, town_h + 0.01, (street_from + street_to) / 2],
                           "scale": [2 * STREET_HALF - 2, 0.02, street_to - street_from],
                           "base_color": [0.08, 0.08, 0.09], "roughness": 0.5})
    things = [{"name": f"Lantern {i}", "shape": "cube", "position": [x, town_h + 3.0, z], "scale": [0.25, 0.35, 0.25],
               "base_color": [0.2, 0.15, 0.08], "metallic": 1.0, "roughness": 0.5, "emissive": [2.0, 1.4, 0.6],
               "swing": {"on": True, "length": 0.5, "weight": 1.5},
               "lamp": {"on": True, "intensity": 2.0, "range": 8.0, "color": [1.0, 0.7, 0.4], "source_radius": 0.08}}
              for i, (x, z) in enumerate(lanterns())]
    things += [{"name": f"Banner {i}", "shape": "cloth",
                "position": [math.copysign(STREET_HALF - 0.6, x), town_h + 4.4, z + 3.0],
                "rotation": {"yaw": 90 if x > 0 else -90}, "cloth": {"width": 1.0, "height": 2.0, "weight": 0.3},
                "base_color": [0.55, 0.06, 0.05] if i % 3 else [0.1, 0.15, 0.5], "roughness": 0.85}
               for i, (x, z, _) in enumerate(houses())]
    things += [{"name": f"Crate {i}", "shape": "cube", "position": [x, town_h + y, z], "scale": [0.8, 0.8, 0.8],
                "base_color": [0.5, 0.36, 0.2], "surface": "wood", "body": "dynamic", "mass": 30}
               for i, (x, y, z) in enumerate(crates())]
    tool("create_entities", {"entities": things})
    tool("set_time", {"on": True, "hours": 16.5, "day": 172, "latitude": 45, "speed": 0})
    tool("set_weather", {"preset": "fair"})
    return town_h


def place_characters(tool, town_h, character, figure, folder):
    """Her, the player's figure and the townsfolk. Returns (her id, figure id, notes to print)."""
    notes = []
    stand_in = os.path.join(folder, "person.glb").replace("\\", "/")
    write_person(stand_in, detail=1.0)

    def character_entity(path, name, position, yaw):
        tool("import_mesh", {"path": path})
        made = tool("create_entity", {"name": name, "shape": "mesh", "mesh": path, "position": position,
                                      "rotation": {"yaw": yaw}, "body": "none"})["id"]
        clip = rest_clip([c["name"] for c in tool("list_animations", {"id": made}).get("clips", [])])
        if clip is None:
            notes.append(f"{name}: its file has no clips, so it stands in its rest pose and glides when it walks")
            return made
        try:
            tool("set_animation", {"id": made, "clip": clip, "matched": ["*"]})
        except RuntimeError as problem:
            notes.append(f"{name}: its clips could not be played ({problem}); it stands in its rest pose")
        return made

    # The townsfolk: a look kept from the stand-in, then people of it down the street.
    model = character_entity(stand_in, "Villager", [0, town_h, -400], 0)
    tool("set_person_look", {"name": "villager", "entity": model,
                             "tints": [[0.5, 0.2, 0.15], [0.2, 0.3, 0.5], [0.3, 0.4, 0.2], [0.5, 0.45, 0.3]]})
    tool("delete_entities", {"ids": [model]})
    tool("create_people", {"people": [{"look": "villager", "position": [x, town_h, z], "seed": i, "yaw": 37 * i}
                                      for i, (x, z) in enumerate(townsfolk())]})
    # She faces the player across the square (a mesh's front is its +z; the player stands at lower z).
    her = character_entity(character or stand_in, "Giantess", [HER_START[0], town_h, HER_START[1]], 180)
    body = character_entity(figure or stand_in, "Player figure", [PLAYER_START[0], town_h, PLAYER_START[1] - 20], 0)
    return her, body, notes


def begin_play(tool, town_h, her, body, plan):
    """The keys, the screen, the camera and play itself."""
    for key, command, args, _ in plan:
        tool("bind_key", {"key": key, "command": command, "args": args})
    tool("ui_load_screen", {"name": "sandbox", "screen": hud_screen(plan)})
    tool("ui_set_values", {"values": {"her_size": 1.0, "her_height": 1.8}})
    tool("set_camera", {"position": [PLAYER_START[0], town_h + 1.7, PLAYER_START[1]],
                        "look_at": [HER_START[0], town_h + 1.6, HER_START[1]]})
    tool("set_player_view", {"view": "first", "distance": 4, "figure": body})
    tool("play", {"on": True})
    play_setup(tool)


def play_setup(tool):
    """What is not kept from one play to the next: her limbs as bodies, her steps on the world."""
    tool("set_limbs", {"on": True})
    tool("set_footfalls", {"on": True})


def her_height(tool, her):
    """(size, metres tall) of her now."""
    listed = tool("get_growth", {"id": her}).get("growing", [])
    size = listed[0]["size"] if listed else 1.0
    return size, 1.8 * size


def stay(editor, her):
    """Keeps her size on screen while the owner plays; ends when the window is closed."""
    was_playing = True
    while True:
        time.sleep(0.25)
        playing = editor.tool("get_player")["playing"]
        if playing and not was_playing:
            play_setup(editor.tool)
        was_playing = playing
        if not playing:
            continue
        size, tall = her_height(editor.tool, her)
        editor.tool("ui_set_values", {"values": {"her_size": size, "her_height": tall}})


def check(editor, her, body, plan, town_h):
    """Presses every key and checks what each did. Returns the failures."""
    tool = editor.tool
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)

    def press(key, frames=6):
        before = tool("get_key_binds")["presses"]
        tool("press_key", {"key": key})
        editor.hover(frames)
        binds = tool("get_key_binds")
        expect(binds["presses"] == before + 1, f"key {key} ran nothing: {binds.get('last')}")
        return binds.get("last") or {}

    binds = tool("get_key_binds")
    expect(len(binds["binds"]) == len(plan) and not any(b.get("refused") for b in binds["binds"]),
           f"every key is bound and none refused: {binds['binds']}")
    waited = time.monotonic()
    while tool("get_player").get("waiting_for_ground") and time.monotonic() - waited < 60:
        editor.hover(10)
    player = tool("get_player")
    expect(player["playing"] and abs(player["position"][1] - town_h) < 1.0, f"the player stands in the square: {player}")
    people = tool("get_people")
    expect(people["total"] == len(townsfolk()), f"the townsfolk are in: {people['total']}")

    for key in ALWAYS_OK:
        last = press(key)
        expect(last.get("key") == key and last.get("ok") is True, f"key {key} failed: {last}")
    # After the run above: size 100 asked (5), stopped (n) part way; she follows, then stays; third person.
    size, _ = her_height(tool, her)
    expect(size > 1.0, f"she grew: size {size}")
    expect(tool("get_player")["view"] == "third", "V went to third person")
    expect(tool("get_player")["figure"] == body, "the player's figure is set")
    press("v")
    expect(tool("get_player")["view"] == "first", "V came back to first person")
    # A fixed size at once, then the keys that need her large: the hand, the pick up, the ride.
    tool("grow", {"id": her, "size": 12, "seconds": 0})
    editor.hover(30)
    expect(abs(her_height(tool, her)[0] - 12) < 1e-3, "she is 12 times a person's size")
    limbs = tool("get_limbs")
    expect(limbs.get("bodies", 0) > 0, f"her limbs are bodies at that size: {limbs}")
    def until(done, frames=9000):
        """Frames go by until done() or `frames` have (hidden, a frame is some 30 ms): whether it was."""
        for _ in range(frames // 30):
            if done():
                return True
            editor.hover(30)
        return done()

    def order_state():
        orders = [o for o in tool("get_orders")["orders"] if o["id"] == her]
        return orders[0]["state"] if orders else "none"

    def hand_stage():
        hands = [h for h in tool("get_hands")["hands"] if h["id"] == her]
        return hands[0]["stage"] if hands else "none"

    # O: her hand on the ground by the player. E: she takes them. Q: onto her shoulder. J: back into her hand.
    # Z: set down, and the hand taken back once the player has stepped off (here they stand on it: it stays).
    expect(press("r").get("ok") is True and until(lambda: order_state() in ("staying", "done", "failed"))
           and order_state() != "failed", f"R: she comes within her hand's reach: {tool('get_orders')}")
    expect(press("o").get("ok") is True and until(lambda: hand_stage() == "offered"),
           f"O: her hand lies by the player: {tool('get_hands')}")
    expect(press("e").get("ok") is True and until(lambda: order_state() in ("done", "failed"))
           and order_state() == "done" and hand_stage() == "holding" and tool("get_player")["carried_by"] is not None,
           f"E: she holds the player: {tool('get_orders')} {tool('get_hands')}")
    lifted = tool("get_player")["position"][1] - town_h
    expect(lifted > 5.0, f"the player is held before her chest, {lifted:.1f} m up")
    expect(press("q").get("ok") is True and until(lambda: tool("get_ride").get("stage") == "riding"),
           f"Q: the player rides her shoulder: {tool('get_ride')}")
    expect(press("j").get("ok") is True and until(lambda: not tool("get_ride").get("riding") and hand_stage() == "holding"),
           f"J: off her shoulder into her hand: {tool('get_ride')} {tool('get_hands')}")
    expect(press("z").get("ok") is True and until(lambda: order_state() in ("done", "failed") or
                                                   tool("get_player")["position"][1] - town_h < 1.5),
           f"Z: she puts the player down: {tool('get_orders')}")
    expect(until(lambda: tool("get_player")["position"][1] - town_h < 1.5),
           f"the player is back by the ground: {tool('get_player')['position']}")
    for key in ("x", "f"):
        last = press(key)
        expect(last.get("ok") is True, f"key {key} failed: {last}")
    followers = tool("get_followers")["followers"]
    expect(any(f["id"] == her for f in followers), f"she follows the player: {followers}")
    last = press("t")
    expect(last.get("ok") is True, f"she speaks at her size: {last}")
    footfalls = tool("get_footfalls")
    expect(footfalls.get("on") is True and footfalls["count"] > 0, f"her steps struck the world as she came: {footfalls}")
    tool("play", {"on": False})
    return failures


def main():
    wanted = parse(sys.argv)
    editor = Editor(wanted["editor"], wanted["options"], "sandbox", timeout=7 * 24 * 3600)
    try:
        with tempfile.TemporaryDirectory() as folder:
            town_h = build_town(editor.tool)
            her, body, notes = place_characters(editor.tool, town_h, wanted["character"], wanted["figure"], folder)
            plan = key_plan(her)
            begin_play(editor.tool, town_h, her, body, plan)
            for note in notes:
                print(f"sandbox: {note}")
            if wanted["check"]:
                failures = check(editor, her, body, plan, town_h)
                for failure in failures:
                    print(f"sandbox: FAIL: {failure}", file=sys.stderr)
                print("sandbox: " + ("FAILED" if failures else "all checks passed"))
                return 1 if failures else 0
            print("sandbox: the town is ready. Play in the editor's window; close it to end.")
            try:
                stay(editor, her)
            except (RuntimeError, BrokenPipeError, OSError):
                print("sandbox: the editor closed.")
            return 0
    finally:
        editor.timer.cancel()
        if editor.process.poll() is None:
            editor.process.kill()


if __name__ == "__main__":
    sys.exit(main())
