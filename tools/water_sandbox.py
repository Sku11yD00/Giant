#!/usr/bin/env python3
"""The water sandbox: a valley to walk in that shows every water system at
work, on keys.

    python water_sandbox.py <path to giant_editor> [--check] [editor options...]

The editor opens and builds the valley by commands (the ground recipe, its
river, two waterfalls, a lake, the river's mouth into the sea, boulders
standing in the current), then starts play at the first place. Play it in
the editor's window: the mouse looks, W A S D walk, Shift runs, Space jumps
(in deep water: swims; Space held rises, C sinks). The keys this adds:

    1 to 8   go to a place: 1 the great fall, 2 the lower fall, 3 the river's
             mouth into the lake, 4 the lake's shore (its mirror), 5 the
             boulders in the current, 6 the river into the sea, 7 the open
             sea, 8 the pond
    F        crates dropped in the current upstream of where you are: they
             float down, carried round the boulders (5 is best; the last
             batch goes when another is dropped)
    R        the water's flow round rocks on / off (bow waves, wakes, eddies)
    M        the falls' mist and spray: normal, double, four times, none
    G        a crater stamped into the ground ahead of you: by water, the
             water runs into it
(Going to another place, or L, stops play and starts it again there: a
crater is filled back in and the crates start over where they were
dropped, as play always puts the scene back.)
    L        live water: play stops, the pond is raised 1.5 m in the editor,
             over its rim: it climbs its banks and spills, settles and bakes
             (the spill becomes lakes of its own); then it is lowered back and
             drains (about a minute; play starts again after)
    T        the time of day: morning, noon, evening, night
    Y        the weather: clear, rain, a storm, snow (the lake freezes over)
    K        the list of keys shown / hidden
    Esc      the pause menu (its Quit to editor ends play)

What to look at: the mist and spray at the falls' feet (1, 2); the river's
current fanning out into the lake, foam and ripples at its mouth (3); the
far hills and trees sharp in the lake's mirror, soft broken foam at its
shore, and no surf on water too narrow for the wind (4); the current
parting round the boulders, a bow wave at each, eddies shed behind them in
turn and foam trailing off (5, then F); the river spreading into the sea,
and the sea's surf (6, 7). Walk into the river or the lake: the surface is
seen from under it, with caustics on the bed.

`--check`: presses every key in turn and checks what each did, then ends
(for the null device on CI: no window needed).
"""
import math
import os
import sys
import tempfile
import time

from gate_common import Editor
import valley_gate as valley

# The valley floor (metres) along x: high ground in the west, a great fall, a shelf, a lower fall, the
# basin's lake, rapids, and the land falling under the sea in the east (a beach shelving 1 in 20 out to 4 m of
# water, 90 m off: room for the sea's waves to rise, break and run in).
FLOOR = [(-1024.0, 92.0), (-620.0, 78.0), (-470.0, 74.0), (-450.0, 73.5), (-446.0, 58.0), (-330.0, 52.0),
         (-300.0, 40.0), (-150.0, 26.0), (-40.0, 27.0), (60.0, 33.0), (110.0, 37.0), (280.0, 35.5), (300.0, 35.0),
         (308.0, 29.0), (560.0, 12.0), (720.0, 8.0), (820.0, 2.0), (840.0, 0.6), (940.0, -4.4), (1024.0, -12.0)]
SEA_LEVEL = 0.0
LAKE_RAISE = 1.5           # metres the pond is raised by L: over its rim, so it spills
POND_X, POND_OFF = -390.0, 75.0  # the pond: on the shelf below the great fall, off the river's north bank
POND_R, POND_DEPTH = 16.0, 2.5
BOULDERS_X = (580.0, 680.0)  # where on the river the boulders stand (a gentle stretch: no white water there)
CRATES = 8                 # dropped by F
LIVE_WAIT = 45.0           # seconds of the editor's own the live water may take to bake, each way
MIST = [1.0, 2.0, 4.0, 0.0]
HOURS = [("morning", 8.0), ("noon", 12.5), ("evening", 18.6), ("night", 23.0)]
WEATHER = [("clear", "clear", 0.0, 0.0), ("rain", "rain", 0.0, 0.0), ("a storm", "storm", 0.0, 0.0),
           ("snow, the lake frozen", "snow", 1.0, 0.8)]  # (name, preset, ice, snow lying: on the ice too, so it reads)
PLACES = ["the great fall", "the lower fall", "the river's mouth into the lake", "the lake's shore",
          "the boulders in the current", "the river into the sea", "the open sea", "the pond (L: live water)"]


def key_plan():
    """(key, what it says on screen, what the pause menu's Controls page says)."""
    plan = [(str(i + 1), None, f"go to {name}") for i, name in enumerate(PLACES)]
    plan[0] = ("1", "1 to 8  go to: falls 1, 2; lake mouth 3; lake shore 4; boulders 5; sea 6, 7; pond 8",
               plan[0][2])
    plan += [
        ("f", "F  crates dropped in the current upstream", "crates dropped in the current upstream"),
        ("r", "R  flow round rocks on / off", "the flow round rocks on / off"),
        ("m", "M  the falls' mist: normal, x2, x4, none", "the falls' mist and spray stronger, then none"),
        ("g", "G  a crater ahead of you (by water: it floods)", "a crater stamped into the ground ahead"),
        ("l", "L  live water: the pond raised over its rim, then lowered", "live water: the pond raised and lowered"),
        ("t", "T  time of day", "the time of day"),
        ("y", "Y  weather (snow freezes the lake)", "the weather"),
        ("k", "K  this list shown / hidden", "the key list shown or hidden"),
    ]
    return plan


def hud_screen(plan):
    head = [{"type": "text", "text": "{place}", "font_size": 20, "color": "#b8e4ff", "outline": 1},
            {"type": "text", "text": "{note}", "font_size": 15, "color": "#ffe9b0", "outline": 1, "visible": "note"}]
    lines = [{"type": "text", "text": says, "font_size": 14, "color": "#ffffff", "outline": 1}
             for _, says, _ in plan if says]
    lines.append({"type": "text", "text": "W A S D walk, Shift runs, Space jumps (swims up), C dives, Esc the menu",
                  "font_size": 14, "color": "#c8c8c8", "outline": 1})
    return {"type": "panel", "stretch": [True, True], "children": [
        {"type": "panel", "anchor": [0, 0], "offset": [12, 12], "layout": "column", "gap": 3, "padding": 8,
         "background": "#00000080", "children": head + [
             {"type": "text", "text": "K shows the keys", "font_size": 14, "color": "#c8c8c8", "outline": 1,
              "visible": "!keys_shown"},
             {"type": "panel", "layout": "column", "gap": 2, "visible": "keys_shown", "children": lines}]}]}


class Valley:
    """The built valley: where its water is, and the places to go."""

    def __init__(self, tool):
        self.tool = tool
        self.water = {b["name"]: b for b in tool("get_water")["water"]}

    def rivers(self):
        return [b for b in self.water.values() if b["kind"] == "river"]

    def lake(self):
        """The recipe's big lake (by its outline's area)."""
        def area(b):
            o = b["outline"]
            return abs(sum(o[i][0] * o[i - 1][1] - o[i - 1][0] * o[i][1] for i in range(len(o)))) / 2.0
        lakes = [b for b in self.water.values()
                 if b["kind"] == "lake" and b["name"] != "pond" and b["level"] > SEA_LEVEL + 1.0]
        return max(lakes, key=area) if lakes else None

    def ground(self, x, z):
        return self.tool("get_terrain", {"points": [[x, z]]})["heights"][0]

    def at(self, river, x):
        """The river's path point nearest x, and its direction (dx, dz) downstream."""
        path = river["path"]
        k = min(range(len(path)), key=lambda i: abs(path[i]["x"] - x))
        a, b = path[max(k - 1, 0)], path[min(k + 1, len(path) - 1)]
        dx, dz = b["x"] - a["x"], b["z"] - a["z"]
        n = math.hypot(dx, dz) or 1.0
        return path[k], (dx / n, dz / n)

    def bank_view(self, river, x, back=30.0, side=1.0, up=6.0, look_ahead=0.0):
        """A place on the bank of `river` near x: `back` metres downstream (negative: up), off to `side`."""
        p, (dx, dz) = self.at(river, x)
        out = p["width"] / 2.0 + 6.0
        ex, ez = p["x"] + dx * back - dz * out * side, p["z"] + dz * back + dx * out * side
        ey = max(self.ground(ex, ez) or 0.0, p["level"]) + up
        tx, tz = p["x"] + dx * look_ahead, p["z"] + dz * look_ahead
        return [ex, ey, ez], [tx, p["level"], tz]

    def clear_view(self, eye, look, over=1.0):
        """`eye` raised until the line from it to `look` clears the ground by `over` metres (a rise between the
        bank and a fall hid the fall: the lower fall's place showed a hillside)."""
        eye = list(eye)
        spots = [((k + 1) / 25.0) for k in range(23)]
        points = [[eye[0] + (look[0] - eye[0]) * t, eye[2] + (look[2] - eye[2]) * t] for t in spots]
        heights = self.tool("get_terrain", {"points": points})["heights"]
        for _ in range(16):
            # (Less asked near what is looked at: the line comes down to it there.)
            if all(h is None or h + over * min(1.0, 4.0 * (1.0 - t)) <= eye[1] + (look[1] - eye[1]) * t for h, t in zip(heights, spots)):
                break
            eye[1] += 1.5
        return eye, look

    def river_at(self, x):
        """The river whose path runs past x (the recipe makes one a stretch between its pools)."""
        rivers = self.rivers()
        inside = [r for r in rivers if r["path"][0]["x"] <= x <= r["path"][-1]["x"]]
        return inside[0] if inside else min(rivers, key=lambda r: min(abs(q["x"] - x) for q in r["path"]))

    def mouths(self):
        """(the river that runs into the lake, the river that runs into the sea), either None."""
        lake = self.lake()
        into_lake = into_sea = None
        for r in self.rivers():
            end = r["path"][-1]
            if lake and abs(end["level"] - lake["level"]) < 0.3:
                into_lake = r
            if end["level"] <= SEA_LEVEL and r["path"][0]["level"] > SEA_LEVEL:
                # (As far as it is drawn: down to the sea's level.)
                k = next(i for i, q in enumerate(r["path"]) if q["level"] <= SEA_LEVEL)
                a, b = r["path"][k - 1], r["path"][k]
                t = (a["level"] - SEA_LEVEL) / max(a["level"] - b["level"], 1e-9)
                into_sea = dict(r, path=r["path"][:k] + [{n: a[n] + (b[n] - a[n]) * t for n in a}])
        return into_lake, into_sea

    def places(self, falls):
        lake = self.lake()
        into_lake, into_sea = self.mouths()
        out = []
        for f in (falls + falls)[:2] if falls else []:  # the great fall, then the lower (or the same, with one)
            river = self.water.get(f["river"]) or self.river_at(f["at"][0])
            eye, _ = self.bank_view(river, f["at"][0], back=28.0, side=1.0, up=4.0)
            out.append((eye, [f["at"][0], f["at"][1] + 0.4 * f["drop"], f["at"][2]]))
        while len(out) < 2:  # (no falls found: the top of the river)
            out.append(self.bank_view(self.river_at(FLOOR[0][0] + 100.0), FLOOR[0][0] + 100.0))
        river = into_lake or self.river_at(0.0)
        end = river["path"][-1]
        out.append(self.bank_view(river, end["x"], back=-25.0, side=-1.0, up=5.0, look_ahead=25.0))
        if lake:
            xs = [p[0] for p in lake["outline"]]
            zs = [p[1] for p in lake["outline"]]
            cx, cz = (min(xs) + max(xs)) / 2.0, (min(zs) + max(zs)) / 2.0
            # From its shore half way along, across it and a little down it (from its end, looking along it,
            # the place showed the valley's river and no shore: PC water_light1).
            ez = min(zs) - 8.0
            ey = max(self.ground(cx, ez) or lake["level"], lake["level"]) + 2.5
            out.append(([cx, ey, ez], [cx + 0.25 * (max(xs) - min(xs)), lake["level"], cz]))
        else:
            out.append(out[-1])
        mid = sum(BOULDERS_X) / 2.0
        # (Across at the rocks from a little upstream: from further along the bank the river is a sliver.)
        out.append(self.bank_view(self.river_at(mid), mid, back=-14.0, side=1.0, up=3.0, look_ahead=6.0))
        river = into_sea or self.river_at(800.0)
        mouth = river["path"][-1]
        out.append(self.bank_view(river, mouth["x"], back=-30.0, side=1.0, up=4.0, look_ahead=20.0))
        # The open sea: from the beach south of the mouth, out over the water.
        sz = mouth["z"] - 40.0
        while sz > mouth["z"] - 400.0 and (self.ground(mouth["x"] - 30.0, sz) or 0.0) < 1.0:
            sz -= 10.0
        out.append(([mouth["x"] - 30.0, (self.ground(mouth["x"] - 30.0, sz) or 0.0) + 3.0, sz],
                    [mouth["x"] + 300.0, SEA_LEVEL, mouth["z"] + 60.0]))
        px, pz = pond_centre()
        pond = self.water.get("pond")
        level = pond["level"] if pond else self.ground(px, pz)
        out.append(([px + 3.0 * POND_R, level + 4.0, pz - 1.0 * POND_R], [px, level, pz]))
        return [self.clear_view(eye, look) for eye, look in out]

    def boulders(self):
        """Big rocks standing in the river's current, some just covered."""
        lower = self.river_at(sum(BOULDERS_X) / 2.0)
        made = []
        for i, x in enumerate(range(int(BOULDERS_X[0]), int(BOULDERS_X[1]), 15)):
            p, (dx, dz) = self.at(lower, x)
            across = (-0.3 + 0.6 * ((i * 0.618) % 1.0)) * p["width"]
            bx, bz = p["x"] - dz * across, p["z"] + dx * across
            r = 1.2 + 0.9 * ((i * 0.37) % 1.0)
            covered = i % 4 == 3
            y = p["level"] - (r * 1.15 if covered else r * 0.45)
            shape = "sphere" if i % 3 else "cube"
            made.append({"name": f"Boulder {i + 1}", "shape": shape, "position": [round(bx, 2), round(y, 2), round(bz, 2)],
                         "scale": [2 * r, 1.6 * r, 2 * r], "rotation": {"yaw": 25 * i},
                         "base_color": [0.4, 0.38, 0.35], "roughness": 0.9, "body": "fixed"})
        return [self.tool("create_entity", e)["id"] for e in made]


def build(tool, folder):
    valley.FLOOR = FLOOR
    valley.MAP_LOW, valley.MAP_HIGH = -32.0, 256.0  # (the floor goes under the sea in the east)
    map_file = os.path.join(folder, "water_valley.r16")
    valley.write_map(map_file)
    valley.build_valley(tool, map_file)
    for b in tool("get_water")["water"]:
        if b["kind"] == "lake" and b["level"] < SEA_LEVEL + 0.5:
            tool("remove_water", {"name": b["name"]})  # (a pool the recipe left where the sea now is)
    # (The recipe's river runs on past the shore, under the sea: the engine trims it where it meets the sea's level.)
    tool("create_water", {"name": "sea", "kind": "sea", "level": SEA_LEVEL, "waves": 1.5})
    # (The woods were laid before the sea was: trees stood in it to their crowns, foam ringed round them.)
    # (Placed layers by the ground's height: keep_out_of_water holds only the dense ones.)
    for layer in tool("get_scatter").get("layers", []):
        if not layer.get("dense", False) and layer.get("height_min", -10000.0) < SEA_LEVEL + 0.5:
            tool("set_scatter_layer", {"name": layer["name"], "height_min": SEA_LEVEL + 0.5})
    make_pond(tool)
    tool("set_weather", {"preset": "fair"})
    tool("set_time", {"on": True, "hours": 12.5, "speed": 0})
    tool("set_live_water", {"on": True})
    tool("set_water_rocks", {"on": True})
    tool("set_water_falls", {"on": True, "amount": 1.0})
    # Trees as trees over the whole valley (2,048 m a side): the placer's default reach. At 600 m the
    # hillsides past it were far tiles, a thin wood's voxels 4 m wide that read as pale green blocks
    # (the owner's PC, 2026-12-17). The valley gate draws the same valley at this reach in budget.
    tool("set_world_streaming", {"scatter_radius": 2048})


def open_views(tool, places):
    """No trees or bushes in the way of a place's view (the recipe's woods come down to the water): each scatter
    layer erased along the line from where you stand to what you look at, and round the pond."""
    layers = [layer["name"] for layer in tool("get_scatter").get("layers", [])]
    px, pz = pond_centre()
    strokes = [([[round(px, 2), round(pz, 2)]], POND_R * 2.6)]
    for eye, look in places:
        dx, dz = look[0] - eye[0], look[2] - eye[2]
        n = math.hypot(dx, dz) or 1.0
        reach = min(n, 90.0)
        strokes.append(([[round(eye[0] + dx / n * reach * t / 8.0, 2), round(eye[2] + dz / n * reach * t / 8.0, 2)]
                         for t in range(9)], 9.0))
    for name in layers:
        for points, radius in strokes:
            tool("brush_scatter", {"layer": name, "mode": "erase", "points": points, "radius": radius})


def pond_centre():
    return POND_X, valley.centre(POND_X) + POND_OFF


def make_pond(tool):
    """A pond dug by hand (live water follows the scene's own water, not the recipe's): a flat ring, a bowl in
    it, and the water a little under its rim."""
    x, z = pond_centre()
    h = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
    tool("sculpt_terrain", {"points": [[x, z]], "op": "flatten", "height": h, "radius": POND_R * 2.2, "strength": 1,
                            "falloff": 0.4})
    tool("sculpt_terrain", {"points": [[x, z]], "op": "lower", "strength": POND_DEPTH, "radius": POND_R * 1.3,
                            "falloff": 0.6})
    outline = [[round(x + POND_R * math.cos(a * math.pi / 12), 2), round(z + POND_R * math.sin(a * math.pi / 12), 2)]
               for a in range(24)]
    tool("create_water", {"name": "pond", "kind": "lake", "outline": outline, "level": round(h - 0.5, 3)})


class Show:
    """What the keys do: the editor runs the bound key's toast; this does the rest when it sees the press."""

    def __init__(self, editor, place_list, boulders):
        self.editor, self.tool = editor, editor.tool
        self.places, self.boulders = place_list, boulders
        self.presses = self.tool("get_key_binds")["presses"]
        self.place, self.mist, self.hour, self.weather = 0, 0, 1, 0
        self.rocks, self.keys_shown, self.crates = True, True, 0
        self.made = []
        self.live_wait, self.live_nap = LIVE_WAIT, 0.5  # (check: longer and no naps, a hidden window idles)

    def note(self, text):
        self.tool("ui_set_values", {"values": {"note": text}})

    def go(self, i, playing=True):
        eye, look = self.places[i]
        if playing:
            self.tool("play", {"on": False})
        self.tool("set_camera", {"position": eye, "look_at": look})
        self.tool("play", {"on": True})
        self.place = i
        self.tool("ui_set_values", {"values": {"place": f"{i + 1}: {PLACES[i]}"}})

    def ahead(self, metres):
        p = self.tool("get_player")
        yaw = math.radians(p.get("yaw", 0.0))
        x, _, z = p["position"]
        return x - math.sin(yaw) * metres, z - math.cos(yaw) * metres, p  # (yaw 0 looks down -z, 90 down -x)

    def crates_now(self):
        x, z, p = self.ahead(0.0)
        water = Valley(self.tool)
        into_sea = water.mouths()[1]  # (as far as the sea: no crates under it)
        rivers = [into_sea if into_sea and r["name"] == into_sea["name"] else r for r in water.rivers()]
        river = min(rivers, key=lambda r: min(math.hypot(q["x"] - x, q["z"] - z) for q in r["path"]))
        k = min(range(len(river["path"])), key=lambda i: math.hypot(river["path"][i]["x"] - x, river["path"][i]["z"] - z))
        k = max(k - 6, 0)
        q, (dx, dz) = river["path"][k], self.direction(river, k)
        if self.made:  # (the last batch goes: no more than one batch floats at a time)
            self.tool("delete_entities", {"ids": self.made})
            self.made = []
        entities = []
        for i in range(CRATES):
            self.crates += 1
            across = (i / max(CRATES - 1, 1) - 0.5) * 0.7 * q["width"]
            entities.append({"name": f"Crate {self.crates}", "shape": "cube",
                             "position": [q["x"] - dz * across, q["level"] + 1.0 + 0.3 * i, q["z"] + dx * across],
                             "scale": [0.8, 0.8, 0.8], "base_color": [0.55, 0.38, 0.2], "surface": "wood",
                             "body": "dynamic", "mass": 150})
        self.made = self.tool("create_entities", {"entities": entities}).get("ids", [])
        return f"{CRATES} crates dropped in {river['name']} upstream: they float down with it"

    @staticmethod
    def direction(river, k):
        path = river["path"]
        a, b = path[max(k - 1, 0)], path[min(k + 1, len(path) - 1)]
        n = math.hypot(b["x"] - a["x"], b["z"] - a["z"]) or 1.0
        return (b["x"] - a["x"]) / n, (b["z"] - a["z"]) / n

    def live(self):
        lake = Valley(self.tool).water.get("pond")
        if not lake:
            return "the pond is gone"
        level = lake["level"]
        self.note("live water: play stops while the pond is raised over its rim and lowered again (about a minute)")
        self.tool("play", {"on": False})
        try:
            px, pz = pond_centre()
            self.tool("set_camera", {"position": [px + 2.5 * POND_R, level + 2.0 * POND_R, pz - 2.5 * POND_R],
                                     "look_at": [px, level, pz]})
            first = self.tool("get_live_water")["baked"]
            for to in (level + LAKE_RAISE, level):
                baked = self.tool("get_live_water")["baked"]
                self.tool("set_water", {"name": lake["name"], "level": round(to, 3)})
                began = time.monotonic()
                while time.monotonic() - began < self.live_wait:
                    time.sleep(self.live_nap)
                    state = self.tool("get_live_water")
                    if state["baked"] > baked or not state["on"]:
                        break
            done = self.tool("get_live_water")["baked"] - first
        finally:
            self.go(self.place, playing=False)
        if done >= 2:
            return f"live water: the pond raised {LAKE_RAISE} m over its rim, settled and baked, then lowered back and baked"
        return f"live water: the pond raised {LAKE_RAISE} m and lowered back; baked {done} of 2 times (still settling)"

    def press(self, key):
        if key.isdigit():
            self.go(int(key) - 1)
            return f"at {PLACES[int(key) - 1]}"
        if key == "f":
            return self.crates_now()
        if key == "r":
            self.rocks = not self.rocks
            self.tool("set_water_rocks", {"on": self.rocks})
            return "flow round rocks " + ("on" if self.rocks else "off: the current runs through them")
        if key == "m":
            self.mist = (self.mist + 1) % len(MIST)
            self.tool("set_water_falls", {"on": MIST[self.mist] > 0, "amount": MIST[self.mist] or 1.0})
            return "falls' mist: " + (f"{MIST[self.mist]:g} times" if MIST[self.mist] else "none")
        if key == "g":
            x, z, _ = self.ahead(14.0)
            y = self.tool("get_terrain", {"points": [[x, z]]})["heights"][0] or 0.0
            self.tool("dent_ground", {"point": [x, y, z], "radius": 7.0, "depth": 3.0})
            return "a crater stamped ahead: by water, the water runs into it"
        if key == "l":
            return self.live()
        if key == "t":
            self.hour = (self.hour + 1) % len(HOURS)
            self.tool("set_time", {"hours": HOURS[self.hour][1]})
            return f"time: {HOURS[self.hour][0]}"
        if key == "y":
            self.weather = (self.weather + 1) % len(WEATHER)
            name, preset, ice, snow = WEATHER[self.weather]
            self.tool("set_weather", {"preset": preset, "ice": ice, "snow_cover": snow})
            return f"weather: {name}"
        if key == "k":
            self.keys_shown = not self.keys_shown
            self.tool("ui_set_values", {"values": {"keys_shown": self.keys_shown}})
            return ""
        return ""

    def poll(self):
        """Runs what the newest press asks for. Returns the key, or None."""
        binds = self.tool("get_key_binds")
        if binds["presses"] == self.presses or not binds.get("last"):
            return None
        self.presses = binds["presses"]
        key = binds["last"]["key"]
        self.note(self.press(key))
        return key


def begin(tool, plan):
    for key, _, label in plan:
        tool("bind_key", {"key": key, "command": "show_toast", "args": {"text": label, "seconds": 2}, "label": label})
    tool("ui_load_screen", {"name": "water_sandbox", "screen": hud_screen(plan)})
    tool("ui_set_values", {"values": {"place": "", "note": "", "keys_shown": True}})
    tool("set_player_view", {"view": "first", "distance": 4})


def check(editor, show, plan):
    """Presses every key as a player would (press_key) and checks what each did. Returns the failures."""
    tool = editor.tool
    failures = []
    real_gpu = editor.real_gpu()

    def expect(ok, what):
        print(f"water_sandbox: {'ok' if ok else 'FAILED'}: {what}")
        if not ok:
            failures.append(what)

    def press(key, frames=6):
        before = tool("get_key_binds")["presses"]
        tool("press_key", {"key": key})
        editor.hover(frames)
        ran = show.poll()
        expect(ran == key, f"key {key} pressed and run ({ran}, presses {before} -> {show.presses})")

    falls = tool("get_water_falls")
    expect(falls["found"] >= 2, f"two waterfalls found ({falls['found']})")
    water = tool("get_water")["water"]
    expect(any(b["kind"] == "sea" for b in water), "the sea is there")
    into_lake, into_sea = Valley(tool).mouths()
    expect(into_lake is not None and into_sea is not None, "a river ends in the lake and one at the sea's level")
    for i in range(len(PLACES)):
        press(str(i + 1))
        expect(tool("get_player")["playing"], f"playing at {PLACES[i]}")
    press("5")
    editor.hover(30)
    rocks = tool("get_water_rocks")
    expect(rocks["entities"] >= 3, f"the boulders part the water ({rocks['entities']} entities, {rocks['found']} in all)")
    press("f")
    placed = [tool("get_entity", {"id": i}) for i in show.made]
    expect(len(placed) == CRATES, f"{CRATES} crates dropped ({len(placed)})")
    editor.hover(240)
    moved = 0
    for e in placed:
        now = tool("get_entity", {"id": e["id"]})
        a, b = e["position"], (now.get("simulated") or {}).get("position", e["position"])
        moved += math.hypot(b[0] - a[0], b[2] - a[2]) > 0.5
    expect(moved >= CRATES // 2, f"the crates float off with the current ({moved} of {CRATES} moved)")
    press("f")
    expect(all("error" in tool_result(tool, "get_entity", {"id": e["id"]}) for e in placed),
           "the last batch goes when another is dropped")
    press("r")
    expect(not tool("get_water_rocks")["on"], "R: flow round rocks off")
    press("r")
    expect(tool("get_water_rocks")["on"], "R again: on")
    press("m")
    expect(tool("get_water_falls")["amount"] == 2.0, "M: mist doubled")
    x, z, _ = show.ahead(14.0)
    ground = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
    press("g")
    editor.hover(10)
    dug = tool("get_terrain", {"points": [[x, z]]})["heights"][0]
    expect(ground is not None and dug is not None and dug < ground - 1.0, f"G: a crater ahead ({ground} -> {dug})")
    press("t")
    for _ in range(3):
        press("y")
    ice = tool("get_weather").get("ground", {}).get("ice", 0.0)
    expect(ice >= 0.99, f"Y three times: snow, the lake frozen over (ice {ice})")
    before = tool("get_live_water")
    show.live_wait, show.live_nap = (120.0, 0.0) if real_gpu else (5.0, 0.0)
    press("l")
    live = tool("get_live_water")
    # (the null device runs no water: nothing settles, so the lowering joins the raise's still-running window)
    woke = 2 if real_gpu else 1
    expect(live["woken"] >= before["woken"] + woke, f"L: the pond's water woke ({before['woken']} -> {live['woken']})")
    if real_gpu:
        expect(live["baked"] >= before["baked"] + 2, f"L: baked both times ({before['baked']} -> {live['baked']})")
    expect(tool("get_player")["playing"], "playing again after L")
    return failures


def tool_result(tool, name, args):
    """A command's result, or {"error": why} when it fails."""
    try:
        return tool(name, args)
    except RuntimeError as problem:
        return {"error": str(problem)}


def main():
    if len(sys.argv) < 2 or sys.argv[1].startswith("-"):
        print(__doc__)
        return 2
    exe, rest = sys.argv[1], sys.argv[2:]
    checking = "--check" in rest
    options = [o for o in rest if o != "--check"]
    editor = Editor(exe, options, "water_sandbox", timeout=7 * 24 * 3600, muted=False)
    try:
        with tempfile.TemporaryDirectory() as folder:
            tool = editor.tool
            print("water_sandbox: building the valley (about a minute)...")
            build(tool, folder)
            water = Valley(tool)
            boulders = water.boulders()
            for _ in range(5):
                tool("get_engine_info")
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])  # (upstream first)
            places = water.places(falls)
            open_views(tool, places)
            plan = key_plan()
            begin(tool, plan)
            show = Show(editor, places, boulders)
            show.go(0, playing=False)
            print(f"water_sandbox: {len(falls)} waterfalls, {len(boulders)} boulders; "
                  f"water: {', '.join(water.water)}")
            if checking:
                failures = check(editor, show, plan)
                print("water_sandbox: " + ("FAILED" if failures else "all checks passed"))
                return 1 if failures else 0
            print("water_sandbox: ready. Play in the editor's window; close it to end.")
            while True:
                time.sleep(0.2)
                try:
                    show.poll()
                except (RuntimeError, BrokenPipeError, ConnectionError) as problem:
                    if not isinstance(problem, RuntimeError) or "closed the connection" in str(problem):
                        raise
                    show.note(f"that did not work: {problem}"[:200])
                except (KeyError, IndexError, TypeError, ValueError) as problem:  # (a key that found the scene changed)
                    show.note(f"that did not work: {problem!r}"[:200])
    except (RuntimeError, BrokenPipeError, ConnectionError, ValueError) as problem:
        closed = isinstance(problem, (OSError, ValueError)) or "closed the connection" in str(problem)
        if checking or not closed:
            raise
        print("water_sandbox: the editor closed.")
        return 0
    finally:
        editor.timer.cancel()
        if editor.process.poll() is None:
            editor.process.kill()


if __name__ == "__main__":
    sys.exit(main())
