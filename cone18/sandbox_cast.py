#!/usr/bin/env python3
"""The sample sandbox: a small town to walk in beside a giantess, every
growth system at work, on keys.

    python sandbox.py <path to giant_editor> [--character FILE]
                      [--animations FILE...] [--figure FILE] [--mannequin]
                      [--pulse-voices FILE...]
                      [--clock SPEED] [--check] [editor options...]

The editor opens, builds the town by commands (as any game would: nothing
here is special to the editor), puts her in the square, starts play and
shows the keys on screen. Play it in the editor's window: the mouse looks,
W A S D walk, Shift runs, Space jumps. The keys this adds (`bind_key`,
sandbox part 1; named as on a US keyboard):

    G / H      she grows by half again / shrinks back by as much
    1 to 5     her size: 1, 3, 10, 30 and 100 times a person's
    N          a growth spurt stops where it is
    B          a growth pulse: she surges bigger, swells, glows, sparkles and
               laughs (press again while it runs: they stack)
    F / X      she follows you / stays where she is
    R          she comes to you
    O / P      she lays a hand on the ground by you (within her reach: R
               first) / takes it back
    E / Z      she picks you up (from size 10) / puts you down
    Q / J      she sets you on her shoulder, where your keys walk her
               (from size 10) / you get off it into her hand
    T          she speaks: a tone stands for her voice, higher and louder
               the larger she is
    V          first person / third person (sandbox part 2)
    Mouse wheel / Page Up / Page Down   third person: the camera nearer or
               further back (wheel away: nearer)
    K / L      the list of keys shown / hidden
    Esc        the pause menu (its Quit to editor ends play: her size and
               everything knocked down go back to how they began)

What to try, in order: press 2, then F, and lead her round the square
(her steps now thud, shake your view and knock down a stall she treads
by); press X, then 3: walk into her foot and keep W held to
climb her; press E to be picked up, Q to ride her shoulder and walk her
with your own keys, V to see yourself from behind; press 4, steer her into
the houses (their walls come down) and the forest (the trees snap), and
look at the prints her feet leave (from size 20); press 5 and look how far
her shadow and the light she blocks reach; T at each size. The clock
runs six times as fast as a real day from 5 PM (a whole day in four
hours: dusk after about half an hour, and the lanterns show); `--clock 1`
is the real day's pace, `--clock 20` an hour every three minutes.

Below those sizes a key that cannot act yet says why in the line under
her size.

`--character FILE`: your own character (.glb, .gltf or .fbx with a
skeleton whose joints are named as Mixamo's, Unreal's or Character
Creator's) as the giantess; it is read from where it is and never copied.
Its hair, skin and face then follow her size too. It needs clips (an
idle, a walk) for her steps to land: one with none glides and her steps
do nothing. Without it a plain stand-in person is made (gate_person.py).
`--animations FILE...`: animation files made apart from your character
(Character Creator's "Motion" FBX export of an idle and a walk; .fbx, .glb
or .gltf of the same skeleton, no mesh needed), their clips added to
hers before she is placed (`add_animations`), so a new animation needs no
new export of the character. One or more files after it, up to the next
option; it can be given again. Needs --character.
`--pulse-voices FILE...`: WAV files of her voice (laughs, moans), one played
at random as each growth pulse (B) starts, never the same twice running.
Without it, the WAV files in the Giant settings folder's sounds/pulse_voice
(%APPDATA%/Giant/sounds/pulse_voice on Windows) are used, if there are any.
The character and animations given are remembered (sandbox_last.json,
beside this script): run with neither and the last ones are used again,
while their files are still there. `--mannequin`: the stand-in this time
(what is remembered is kept). `--check` neither reads nor writes it.
`--animations` alone adds its files to the remembered character's.
`--figure FILE`: the body drawn as yours in third person (default: the
stand-in).

The script stays connected while you play (it keeps her size on screen):
close the editor's window to end it. Nothing is saved: a size, a hand, a
ride and the keys' targets belong to this run (only the character and
animations given are remembered, as above).

`--check` (no window needed: add --hidden --backend null): builds the
same town, presses every key through `press_key` and checks what each
did, then closes. The automated test of this script.
"""
import json
import math
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
from gate_person import write_person  # noqa: E402

HALF = 1024.0            # the ground: 32 x 32 cells of 64 m round the origin (room for her at 180 m tall)
SAMPLES = 64             # a tile's samples a side: 1 m apart, so her feet leave prints from size 20
FOREST_FROM = 125.0      # the forest begins this far from the middle, on every side
# The trees: made from rules (docs/architecture.md, "Trees made from rules"), each a kit of its wood and
# its leaves. (kind, seed, the trunk's radius and the tree's height at scale 1, the push that fells it: N s.)
TREES = (("broadleaf", 1, 0.26, 12.0, 10500), ("broadleaf", 2, 0.26, 12.0, 10500), ("broadleaf", 3, 0.26, 12.0, 10500),
         ("conifer", 1, 0.29, 16.0, 17500), ("conifer", 2, 0.29, 16.0, 17500))
GROVE_FROM = 75.0        # the town's own trees begin this far from the middle: a grove, thinner than the forest
# How far the trees are drawn as themselves (far tiles past it), by her size: from the ground 384 m is past
# what the trunks let through; from her eye at size 30 or 100 the far tiles' blocks show to the forest's end,
# so the trees go further the taller she is (measured on the 5090 at her eye, size 100: 384 m to 1024 m adds
# 1.3 ms of drawing and 2 ms on the CPU, 4,800 to 33,600 trees). (her size from, metres)
TREE_REACH = ((1.0, 384.0), (8.0, 768.0), (25.0, 1024.0))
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
VOICE_PITCH = 0.07       # her voice's rate is her size to this power: higher as she grows huge
ALWAYS_OK = ("1", "2", "3", "4", "5", "n", "x", "r", "f", "t", "v", "page_up", "page_down", "l", "k")
PICK_UP_FROM = 10        # the size on a key from which her palm holds a person (it does from HOLDS_FROM)
HOLDS_FROM = 8.1         # the stand-in's palm is longer and wider than a person from here
NOTE_SECONDS = 8.0       # how long a note stays under her size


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


def grove_areas():
    """The open grove round the town, between the houses' site and the forest, clear of the pond and of
    the line from the player past her: (x0, z0, x1, z1)."""
    g, f = GROVE_FROM, FOREST_FROM
    return [(-f, -f, f, -g), (-f, -g, -g, f), (g, -g, f, f), (-g, g, -12.0, f), (12.0, g, g, f)]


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


def tree_kit(kind, seed):
    """The name of a made tree's kit."""
    return f"{kind} {seed}"


def tree_reach(size):
    """The metres to which the trees are drawn as themselves while she is `size` times a person."""
    return [reach for at, reach in TREE_REACH if size >= at or at == TREE_REACH[0][0]][-1]


def forest_areas():
    """The forest's four strips round the town, none nearer the middle than FOREST_FROM: (x0, z0, x1, z1)."""
    reach = HALF - 8   # (to the ground's edge: no bare strip round the forest from her eye)
    return [(-reach, FOREST_FROM, reach, reach), (-reach, -reach, reach, -FOREST_FROM),
            (FOREST_FROM, -FOREST_FROM, reach, FOREST_FROM), (-reach, -FOREST_FROM, -FOREST_FROM, FOREST_FROM)]


def townsfolk():
    """Where the town's people stand: (x, z)."""
    return [(round(STREET_HALF * 0.6 * math.sin(i * 2.4), 2), round(-30.0 + i * 6.5, 2)) for i in range(10)]


def key_plan(her):
    """The keys: (key, command, args, what it says on screen, what the pause menu's Controls page says)."""
    plan = [("g", "grow", {"id": her, "by": GROW_BY, "seconds": 6}, "G / H  she grows / shrinks", "she grows by half again"),
            ("h", "grow", {"id": her, "by": round(1.0 / GROW_BY, 6), "seconds": 6}, None, "she shrinks back by as much")]
    for i, size in enumerate(SIZES):
        plan.append((str(i + 1), "grow", {"id": her, "size": size, "seconds": 10},
                     "1 to 5  her size: " + ", ".join(str(s) for s in SIZES) + " times" if i == 0 else None,
                     f"her size: {size} times a person's"))
    plan += [
        ("n", "stop_growth", {"id": her}, "N  her growth stops", "her growth stops where it is"),
        ("b", "growth_pulse", {"id": her}, "B  a growth pulse (again: they stack)",
         "a growth pulse: she surges bigger, glows and laughs (press again: they stack)"),
        ("f", "order", {"id": her, "order": "follow"}, "F / X  she follows / stays (X before climbing her: W held)",
         "she follows you"),
        ("x", "order", {"id": her, "order": "stay"}, None, "she stays (then W held into her foot: climb her)"),
        ("r", "order", {"id": her, "order": "come"}, "R  she comes to you", "she comes to you"),
        ("o", "offer_hand", {"id": her}, "O / P  her hand down by you (R first) / back", "her hand down by you (R first)"),
        ("p", "withdraw_hand", {"id": her}, None, "she takes her hand back"),
        ("e", "order", {"id": her, "order": "pick_up"}, f"E / Z  picks you up (size {PICK_UP_FROM} up) / puts you down",
         f"she picks you up (size {PICK_UP_FROM} and up)"),
        ("z", "order", {"id": her, "order": "put_down"}, None, "she puts you down"),
        ("q", "order", {"id": her, "order": "ride"}, f"Q / J  onto her shoulder (size {PICK_UP_FROM} up) / off it",
         f"onto her shoulder, your keys walk her (size {PICK_UP_FROM} up)"),
        ("j", "dismount", {}, None, "off her shoulder, into her hand"),
        ("t", "speak", {"id": her}, "T  she speaks", "she speaks"),
        ("v", "set_player_view", {"view": "toggle"}, "V  first / third person", "first / third person"),
        ("page_up", "set_player_view", {"zoom": 1.5}, "Wheel, Page Down / Up  camera nearer / further", "third person: the camera further (or the mouse wheel)"),
        ("page_down", "set_player_view", {"zoom": 0.67}, None, "third person: the camera nearer"),
        ("k", "ui_set_values", {"values": {"keys_shown": True}}, "K / L  this list shown / hidden", "the key list on screen shown"),
        ("l", "ui_set_values", {"values": {"keys_shown": False}}, None, "the key list on screen hidden"),
    ]
    return plan


def hud_screen(plan):
    """Her size and what the last key could not do, then the keys (K and L show and hide them), top left."""
    head = [{"type": "text", "text": "Her size: {her_size:1} x  (a 1.8 m person: {her_height:1} m)", "font_size": 20,
             "color": "#ffe9b0", "outline": 1},
            {"type": "text", "text": "{note}", "font_size": 15, "color": "#ffb0a0", "outline": 1, "visible": "note"}]
    lines = [{"type": "text", "text": says, "font_size": 14, "color": "#ffffff", "outline": 1}
             for _, _, _, says, _ in plan if says]
    lines.append({"type": "text", "text": "W A S D walk, Shift runs, Space jumps, Esc the menu", "font_size": 14,
                  "color": "#c8c8c8", "outline": 1})
    return {"type": "panel", "stretch": [True, True], "children": [
        {"type": "panel", "anchor": [0, 0], "offset": [12, 12], "layout": "column", "gap": 3, "padding": 8,
         "background": "#00000080", "children": head + [
             {"type": "text", "text": "K shows the keys", "font_size": 14, "color": "#c8c8c8", "outline": 1,
              "visible": "!keys_shown"},
             {"type": "panel", "layout": "column", "gap": 2, "visible": "keys_shown", "children": lines}]}]}


def note_for(size, last, orders, hands):
    """What to tell the player under her size: why the key just pressed did nothing, or why an order failed."""
    if last and last.get("ok") is False:
        command = last.get("command", "")
        if command in ("stop_growth", "withdraw_hand"):
            return ""
        if command == "dismount":
            return "You are not on her shoulder"
        key = str(last.get("key", "?")).upper()
        why = str(last.get("error", "it could not act just now"))
        return f"{key}: {why}"[:160]
    for order in orders:
        if order.get("state") == "failed":
            return f"She could not {order['order'].replace('_', ' ')}: {order.get('why', 'no reason given')}"[:160]
        if order.get("order") in ("pick_up", "ride") and order.get("state") != "done" and size < HOLDS_FROM:
            return f"She is too small to hold you yet: size {PICK_UP_FROM} and up (key 3)"
    for hand in hands:
        if hand.get("why"):
            return f"Her hand: {hand['why']}"[:160]
    return ""


class Notes:
    """A note is shown when it first comes up or a key is pressed, for NOTE_SECONDS: one that stays true
    (an order that failed stays listed) does not stay on screen."""

    def __init__(self):
        self.presses, self.was, self.shown, self.since = -1, "", "", 0.0

    def take(self, presses, note, now):
        if presses != self.presses or note != self.was:
            self.shown, self.since = note, now
        self.presses, self.was = presses, note
        return self.shown if now - self.since < NOTE_SECONDS else ""


def parse(argv):
    """(editor, character, animations, figure, clock, check, editor options) from the command line."""
    if len(argv) < 2 or argv[1].startswith("--"):
        raise SystemExit(__doc__)
    out = {"editor": argv[1], "character": None, "animations": [], "figure": None, "check": False, "clock": 6.0,
           "options": [], "voices": None, "mannequin": False}
    rest = argv[2:]
    while rest:
        arg = rest.pop(0)
        if arg == "--animations":
            if not rest or rest[0].startswith("--"):
                raise SystemExit("--animations wants one or more files")
            while rest and not rest[0].startswith("--"):
                path = os.path.abspath(rest.pop(0))
                if not os.path.isfile(path):
                    raise SystemExit(f"--animations: no file at {path}")
                path = path.replace("\\", "/")
                if path not in out["animations"]:
                    out["animations"].append(path)
        elif arg == "--pulse-voices":
            if not rest or rest[0].startswith("--"):
                raise SystemExit("--pulse-voices wants one or more WAV files")
            out["voices"] = out["voices"] or []
            while rest and not rest[0].startswith("--"):
                path = os.path.abspath(rest.pop(0))
                if not os.path.isfile(path):
                    raise SystemExit(f"--pulse-voices: no file at {path}")
                out["voices"].append(path.replace("\\", "/"))
        elif arg in ("--character", "--figure"):
            if not rest:
                raise SystemExit(f"{arg} wants a file")
            path = os.path.abspath(rest.pop(0))
            if not os.path.isfile(path):
                raise SystemExit(f"{arg}: no file at {path}")
            out[arg[2:]] = path.replace("\\", "/")
        elif arg == "--clock":
            try:
                out["clock"] = float(rest.pop(0)) if rest else -1.0
            except ValueError:
                out["clock"] = -1.0
            if not 0.0 <= out["clock"] <= 86400.0:
                raise SystemExit("--clock wants game seconds a real second, 0 to 86400 (6: a day in four hours)")
        elif arg == "--check":
            out["check"] = True
        elif arg == "--mannequin":
            out["mannequin"] = True
        else:
            out["options"].append(arg)
    return out


LAST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sandbox_last.json")


def remembered(wanted, last=LAST):
    """`wanted` with the character and animations of the last run that gave one, when this one gives none (not
    --mannequin, not --check) and those files are all still there; and what is given now remembered."""
    if wanted["check"]:
        return wanted
    if wanted["character"] is not None:
        try:
            with open(last, "w", encoding="utf-8") as f:
                json.dump({"character": wanted["character"], "animations": wanted["animations"]}, f, indent=1)
        except OSError:
            pass  # (a folder it may not write to: nothing remembered)
        return wanted
    if wanted["mannequin"]:
        return wanted
    try:
        with open(last, encoding="utf-8") as f:
            kept = json.load(f)
        character, animations = kept["character"], list(kept.get("animations", []))
    except (OSError, ValueError, KeyError, TypeError):
        return wanted
    if not isinstance(character, str) or not all(isinstance(a, str) for a in animations):
        return wanted
    if not os.path.isfile(character) or not all(os.path.isfile(a) for a in animations):
        print(f"sandbox: the character used last ({character}) or one of its animations is gone: the stand-in")
        return wanted
    print(f"sandbox: your character from last time: {character} (--mannequin for the stand-in)")
    # (Animation files given now are added to hers.)
    return dict(wanted, character=character, animations=animations + [a for a in wanted["animations"] if a not in animations])


def rest_clip(names):
    """The clip a character stands in until its clips are matched: its idle, else its first (None: no clips)."""
    for name in names:
        if "idle" in name.lower():
            return name
    return names[0] if names else None


def build_town(tool, clock=6.0):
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
    outline = [[round(POND[0] + (POND[2] + 3) * math.cos(i * math.pi / 8), 2),
                round(POND[1] + (POND[2] + 3) * math.sin(i * math.pi / 8), 2)] for i in range(16)]
    tool("create_water", {"name": "Pond", "kind": "lake", "level": town_h - 0.35, "outline": outline, "waves": 0.3})

    # (Breakable: from about ten times a person's size her step beside one brings it down.)
    tool("create_kit", {"name": "house", "breakable": True, "strength": 30000, "pieces": [
        # (Four walls, not a block: each comes loose as a slab and the roof falls in.)
        *[{"name": f"wall {i}", "shape": "cube", "position": [x, 1.5, z], "scale": [w, 3, d],
           "base_color": [0.8, 0.75, 0.6]}
          for i, (x, z, w, d) in enumerate(((0, 2.35, 4, 0.3), (0, -2.35, 4, 0.3), (-1.85, 0, 0.3, 4.4), (1.85, 0, 0.3, 4.4)))],
        {"name": "roof", "shape": "cube", "position": [0, 3.3, 0], "scale": [4.4, 0.6, 5.4],
         "base_color": [0.5, 0.15, 0.1]},
        {"name": "door", "shape": "cube", "position": [0, 1, 2.51], "scale": [1, 2, 0.05],
         "base_color": [0.3, 0.2, 0.1]},
    ]})
    for kind, seed, _, _, _ in TREES:
        for part in ("wood", "leaves"):
            tool("import_mesh", {"path": f"@tree/{kind}/{seed}/{part}"})
        tool("create_kit", {"name": tree_kit(kind, seed), "pieces": [
            {"name": "wood", "mesh": f"@tree/{kind}/{seed}/wood", "sway": 0.15},
            {"name": "leaves", "mesh": f"@tree/{kind}/{seed}/leaves", "sway": 0.15},
        ]})
    # (Trees of this many triangles are drawn as themselves to a few hundred metres, as far tiles past it,
    # and with twice the usual error on screen: no loss seen in the wood, a third fewer triangles.)
    tool("set_world_streaming", {"scatter_radius": tree_reach(1.0)})
    tool("set_render_settings", {"lod_error_pixels": 2.0})
    # A stall of posts, a counter and an awning: breakable, so a giant's step brings it down.
    post = [0.12, 2.2, 0.12]
    tool("create_kit", {"name": "stall", "breakable": True, "strength": 300, "pieces": [
        {"name": "counter", "shape": "cube", "position": [0, 0.5, 0], "scale": [2.6, 1.0, 1.2],
         "base_color": [0.45, 0.3, 0.16], "surface": "wood"},
        *[{"name": f"post {i}", "shape": "cube", "position": [1.2 * (1 if i % 2 else -1), 2.1, 0.5 * (1 if i < 2 else -1)],
           "scale": post, "base_color": [0.4, 0.27, 0.14], "surface": "wood"} for i in range(4)],
        {"name": "awning", "shape": "cube", "position": [0, 3.25, 0], "scale": [2.9, 0.1, 1.6],
         "base_color": [0.7, 0.12, 0.1]},
    ]})
    placed = [{"kit": "house", "position": [x, town_h, z], "rotation": {"yaw": yaw}} for x, z, yaw in houses()]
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
               "lamp": {"on": True, "intensity": 2.0, "range": 8.0, "color": [1.0, 0.7, 0.4], "source_radius": 0.08, "shadows": True, "shadow_near": 0.25}}
              for i, (x, z) in enumerate(lanterns())]
    things += [{"name": f"Banner {i}", "shape": "cloth",
                "position": [math.copysign(STREET_HALF - 0.15, x), town_h + 3.5, z + 1.4],
                "rotation": {"yaw": 90 if x > 0 else -90}, "cloth": {"width": 1.0, "height": 2.0, "weight": 0.3},
                "base_color": [0.55, 0.06, 0.05] if i % 3 else [0.1, 0.15, 0.5], "roughness": 0.85}
               for i, (x, z, _) in enumerate(houses())]
    things += [{"name": f"Crate {i}", "shape": "cube", "position": [x, town_h + y, z], "scale": [0.8, 0.8, 0.8],
                "base_color": [0.5, 0.36, 0.2], "surface": "wood", "body": "dynamic", "mass": 30}
               for i, (x, y, z) in enumerate(crates())]
    tool("create_entities", {"entities": things})
    # The forest round the town, on every side: trees that snap and topple when her step strikes them.
    # (The grove's too: scattered, not placed one by one, so each has a trunk to walk into and to snap.)
    for i, (x0, z0, x1, z1) in enumerate(grove_areas()):
        tool("add_scatter_layer", {"name": f"grove {i}", "items": [
            {"kit": tree_kit(kind, seed), "scale": [0.8, 1.1],
             "tree": {"trunk_radius": radius, "height": height, "strength": strength}}
            for kind, seed, radius, height, strength in TREES if kind == "broadleaf"],
            "spacing": 18, "density": 0.7, "seed": 31 + i, "area": {"from": [x0, z0], "to": [x1, z1]}})
    reach = HALF - 8
    for i, (x0, z0, x1, z1) in enumerate(forest_areas()):
        tool("add_scatter_layer", {"name": f"forest {i}", "items": [
            {"kit": tree_kit(kind, seed), "scale": [0.8, 1.25],
             "tree": {"trunk_radius": radius, "height": height, "strength": strength}}
            for kind, seed, radius, height, strength in TREES],
            "spacing": 7, "density": 0.75, "clump_size": 70, "clumping": 0.5, "slope_max": 35, "seed": 7 + i,
            "area": {"from": [x0, z0], "to": [x1, z1]}})
    assert reach > FOREST_FROM
    # The clock runs in play from late afternoon, `clock` game seconds a real second (6: a day in four hours).
    tool("set_time", {"on": True, "hours": 17.0, "day": 172, "latitude": 45, "speed": clock})
    tool("set_weather", {"preset": "fair"})
    return town_h


def place_characters(tool, town_h, character, figure, folder, animations=()):
    """Her, the player's figure and the townsfolk (her clips first given `animations`' files, if any).
    Returns (her id, figure id, notes to print)."""
    notes = []
    if character and animations:
        added = tool("add_animations", {"path": character, "files": list(animations)})
        for a in added.get("added", []):
            for warning in a.get("warnings", []):
                notes.append(f"{os.path.basename(a['file'])}: {warning}")
    stand_in = os.path.join(folder, "person.glb").replace("\\", "/")
    write_person(stand_in, detail=1.0)

    def character_entity(path, name, position, yaw):
        tool("import_mesh", {"path": path})
        made = tool("create_entity", {"name": name, "shape": "mesh", "mesh": path, "position": position,
                                      "rotation": {"yaw": yaw}, "body": "none"})["id"]
        clip = rest_clip([c["name"] for c in tool("list_animations", {"id": made}).get("clips", [])])
        if clip is None:
            notes.append(f"{name}: its file has no clips, so it stands in its rest pose, glides when it walks "
                         "and its steps strike nothing (give it an idle and a walk)")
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


def voice_folder():
    """Where her pulse voices are looked for without --pulse-voices: the Giant settings folder's sounds/pulse_voice."""
    base = os.environ.get("APPDATA") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "Giant", "sounds", "pulse_voice")


def voice_files(given, folder=None):
    """Her pulse voices: those given, else the WAV files in `folder` (voice_folder()), in name order."""
    if given is not None:
        return list(given)
    folder = folder or voice_folder()
    if not os.path.isdir(folder):
        return []
    return [os.path.join(folder, n).replace("\\", "/") for n in sorted(os.listdir(folder)) if n.lower().endswith(".wav")][:32]


def set_pulse_voices(tool, files, notes):
    """Loads her pulse voices and hands them to the growth pulses (one at random each pulse)."""
    names = []
    for i, path in enumerate(files):
        try:
            # (Never spoken by a face: no lip sync worked out for them.)
            tool("load_sound", {"name": f"pulse_voice_{i + 1}", "path": path, "auto_lips": False})
            names.append(f"pulse_voice_{i + 1}")
        except RuntimeError as problem:
            notes.append(f"{os.path.basename(path)}: not loaded ({problem})")
    # Her voice rises as she grows huge (the owner's choice; the engine's own deepens it).
    tool("set_growth_pulse", {"voices": names, "voice_pitch": VOICE_PITCH})
    return names


def begin_play(tool, town_h, her, body, plan):
    """The keys, the screen, the camera and play itself."""
    for key, command, args, _, label in plan:
        tool("bind_key", {"key": key, "command": command, "args": args, "label": label})
    tool("ui_load_screen", {"name": "sandbox", "screen": hud_screen(plan)})
    tool("ui_set_values", {"values": {"her_size": 1.0, "her_height": 1.8, "note": "", "keys_shown": True}})
    tool("set_camera", {"position": [PLAYER_START[0], town_h + 1.7, PLAYER_START[1]],
                        "look_at": [HER_START[0], town_h + 1.6, HER_START[1]]})
    tool("set_player_view", {"view": "first", "distance": 4, "figure": body})
    tool("play", {"on": True})


def her_height(tool, her):
    """(size, metres tall) of her now."""
    listed = tool("get_growth", {"id": her}).get("growing", [])
    size = listed[0]["size"] if listed else 1.0
    return size, 1.8 * size


def stay(editor, her):
    """Keeps her size, and why a key did nothing, on screen while the owner plays; ends when the editor closes
    (`Editor.call` then raises). A command refused (her entity gone with another scene, say) is not the end."""
    notes = Notes()
    reach = tree_reach(1.0)
    while True:
        time.sleep(0.25)
        try:
            if not editor.tool("get_player")["playing"]:
                continue
            size, tall = her_height(editor.tool, her)
            if tree_reach(size) != reach:
                reach = tree_reach(size)
                editor.tool("set_world_streaming", {"scatter_radius": reach})
            keys = editor.tool("get_key_binds")
            note = note_for(size, keys.get("last"),
                            [o for o in editor.tool("get_orders")["orders"] if o["id"] == her],
                            [h for h in editor.tool("get_hands")["hands"] if h["id"] == her])
            editor.tool("ui_set_values", {"values": {"her_size": size, "her_height": tall,
                                                     "note": notes.take(keys["presses"], note, time.monotonic())}})
        except RuntimeError as problem:
            if "closed the connection" in str(problem):
                raise


def check(editor, her, body, plan, town_h):
    """Presses every key and checks what each did. Returns the failures (each printed as it is found)."""
    tool = editor.tool
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)
            print(f"sandbox: FAIL: {what}", file=sys.stderr, flush=True)
        return ok

    def press(key, frames=6):
        before = tool("get_key_binds")["presses"]
        tool("press_key", {"key": key})
        editor.hover(frames)
        binds = tool("get_key_binds")
        expect(binds["presses"] == before + 1, f"key {key} ran nothing: {binds.get('last')}")
        last = binds.get("last") or {}
        return last if last.get("key") == key else {}

    def until(done, frames=3000):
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

    def follows():
        return [f["state"] for f in tool("get_followers")["followers"] if f["id"] == her]

    def up():
        return tool("get_player").get("position", [0, 1e9, 0])[1] - town_h

    def size():
        return her_height(tool, her)[0]

    def growing():
        listed = tool("get_growth", {"id": her}).get("growing", [])
        return bool(listed and listed[0]["growing"])

    binds = tool("get_key_binds")
    expect(len(binds["binds"]) == len(plan) and not any(b.get("refused") for b in binds["binds"]),
           f"every key is bound and none refused: {binds['binds']}")
    until(lambda: not tool("get_player").get("waiting_for_ground"), 1800)
    player = tool("get_player")
    if not expect(player["playing"] and "position" in player and abs(player["position"][1] - town_h) < 1.0,
                  f"the player stands in the square: {player}"):
        return failures
    people = tool("get_people")
    expect(people["total"] == len(townsfolk()), f"the townsfolk are in: {people['total']}")
    shown = tool("get_ui_screen", {"name": "sandbox"})["widgets"]
    expect(sum(1 for w in shown if w.get("shown")) >= len([1 for _, _, _, says, _ in plan if says]) + 2,
           f"the keys are listed on screen: {len(shown)} widgets")

    def listed():
        return sum(1 for w in tool("get_ui_screen", {"name": "sandbox"})["widgets"] if w.get("shown"))

    for key in ALWAYS_OK:
        last = press(key)
        expect(last.get("ok") is True, f"key {key} failed: {last}")
    with_keys = listed()
    press("l")
    expect(listed() < with_keys - 5, f"L hides the list of keys: {listed()} of {with_keys} widgets shown")
    press("k")
    expect(listed() == with_keys, "K shows it again")
    # After those: third person with the figure; F (after X and R left her an order) has her following again.
    view = tool("get_player")
    expect(view["view"] == "third" and view["figure"] == body, f"V went to third person with the figure: {view}")
    expect(abs(view["view_distance"] - 4.0 * 1.5 * 0.67) < 0.05, f"Page Up and Down moved the camera: {view}")
    press("v")
    expect(tool("get_player")["view"] == "first", "V came back to first person")
    expect(order_state() in ("none", "done") and follows() and follows()[0] not in ("waiting", "lost"),
           f"F has her following, no order holding her: {tool('get_orders')} {tool('get_followers')}")
    # G and H: half again over six seconds, and back.
    tool("grow", {"id": her, "size": 2, "seconds": 0})
    editor.hover(10)
    expect(press("g").get("ok") is True and until(lambda: not growing()) and abs(size() - 2 * GROW_BY) < 1e-3,
           f"G grew her by half again: {size()}")
    expect(press("h").get("ok") is True and until(lambda: not growing()) and abs(size() - 2) < 1e-3,
           f"H shrank her back: {size()}")
    # Too small, E tells why on screen (what `stay` shows) and nothing takes the player.
    press("e", frames=30)
    note = note_for(size(), tool("get_key_binds").get("last"),
                    [o for o in tool("get_orders")["orders"] if o["id"] == her], [])
    expect(note != "" and up() < 1.5, f"E at size 2 says why not: {note!r}")
    press("x")

    # At a size that holds a person: R she comes; O her hand lies by the player, P takes it back; E she takes
    # them; Q onto her shoulder; J back into her hand; Z set down. Each needs the one before.
    # (The player is first put 30 m before her: grown at once where she stands, her solid feet would
    # come up round them, and her idle shove them about, wherever she then lays her hand.)
    feet = tool("get_walker", {"id": her})["walker"]["feet"]
    tool("travel_player", {"position": [feet[0], town_h + 1.7, feet[2] - 30.0], "yaw": 0})
    editor.hover(30)
    tool("grow", {"id": her, "size": 12, "seconds": 0})
    editor.hover(30)
    expect(abs(size() - 12) < 1e-3, "she is 12 times a person's size")
    limbs = tool("get_limbs")
    expect(limbs.get("bodies", 0) > 0, f"her limbs are bodies at that size (to climb): {limbs}")

    def carried():
        if not expect(press("r").get("ok") is True and until(lambda: order_state() in ("staying", "done", "failed"))
                      and order_state() != "failed", f"R: she comes within her hand's reach: {tool('get_orders')}"):
            return
        if not expect(press("o").get("ok") is True and until(lambda: hand_stage() == "offered"),
                      f"O: her hand lies by the player: {tool('get_hands')}"):
            return
        if not expect(press("p").get("ok") is True and until(lambda: hand_stage() == "none"),
                      f"P: she takes her hand back: {tool('get_hands')}"):
            return
        if not expect(press("e").get("ok") is True and until(lambda: order_state() in ("done", "failed"))
                      and order_state() == "done" and hand_stage() == "holding"
                      and tool("get_player")["carried_by"] is not None and up() > 5.0,
                      f"E: she holds the player before her chest: {tool('get_orders')} {tool('get_hands')} {up():.1f} m up"):
            return
        if not expect(press("q").get("ok") is True and until(lambda: tool("get_ride").get("stage") == "riding"),
                      f"Q: the player rides her shoulder: {tool('get_ride')}"):
            return
        if not expect(press("j").get("ok") is True
                      and until(lambda: not tool("get_ride").get("riding") and hand_stage() == "holding"),
                      f"J: off her shoulder into her hand: {tool('get_ride')} {tool('get_hands')}"):
            return
        expect(press("z").get("ok") is True and until(lambda: up() < 1.5 or order_state() == "failed")
               and up() < 1.5, f"Z: she puts the player down: {tool('get_orders')} {up():.1f} m up")

    carried()
    # Sent off across the square at that size, her steps strike the world.
    trodden = tool("get_footfalls")["count"]
    tool("order", {"id": her, "order": "go", "to": [HER_START[0], town_h, HER_START[1] + 45.0]})
    expect(until(lambda: tool("get_footfalls")["count"] >= trodden + 2),
           f"her steps strike the world as she walks: {trodden} before, {tool('get_footfalls')}")
    spoken = tool("speak", {"id": her})
    expect(press("t").get("ok") is True and spoken["size"] > 11 and spoken["rate"] > 1.15,
           f"T: she speaks higher at her size: {spoken}")
    # B: a growth pulse surges her a step bigger and runs a while; two stack.
    before = size()
    expect(press("b").get("ok") is True and press("b").get("ok") is True, "B: two growth pulses")
    pulsing = tool("get_growth_pulses")["pulsing"]
    expect(len(pulsing) == 1 and pulsing[0]["id"] == her and pulsing[0]["pulses"] == 2,
           f"B: both pulses run on her: {pulsing}")
    expect(until(lambda: not growing()) and abs(size() - before * 1.12 * 1.12) < 1e-2 * before,
           f"B: each pulse is 1.12 times bigger: {before} to {size()}")
    expect(until(lambda: not tool("get_growth_pulses")["pulsing"]), "B: the pulses end")
    tool("play", {"on": False})
    return failures


def main():
    wanted = remembered(parse(sys.argv))
    if wanted["animations"] and wanted["character"] is None:
        raise SystemExit("--animations wants --character (given now or last time): the files' clips are added to her")
    editor = Editor(wanted["editor"], wanted["options"], "sandbox", timeout=7 * 24 * 3600, muted=False)
    try:
        with tempfile.TemporaryDirectory() as folder:
            town_h = build_town(editor.tool, wanted["clock"])
            her, body, notes = place_characters(editor.tool, town_h, wanted["character"], wanted["figure"], folder,
                                                wanted["animations"])
            plan = key_plan(her)
            set_pulse_voices(editor.tool, voice_files(wanted["voices"]), notes)
            begin_play(editor.tool, town_h, her, body, plan)
            for note in notes:
                print(f"sandbox: {note}")
            if wanted["check"]:
                failures = check(editor, her, body, plan, town_h)
                print("sandbox: " + ("FAILED" if failures else "all checks passed"))
                return 1 if failures else 0
            print("sandbox: the town is ready. Play in the editor's window; close it to end.")
            stay(editor, her)
    except (RuntimeError, BrokenPipeError, ConnectionError, ValueError) as problem:
        # The window closed (by the owner, while playing or while the town was still being built): the
        # connection ends, a write to it fails or its last line comes half written. Anything else is a fault.
        closed = isinstance(problem, (OSError, ValueError)) or "closed the connection" in str(problem)
        if wanted["check"] or not closed:
            raise
        print("sandbox: the editor closed.")
        return 0
    finally:
        editor.timer.cancel()
        if editor.process.poll() is None:
            editor.process.kill()


if __name__ == "__main__":
    sys.exit(main())
