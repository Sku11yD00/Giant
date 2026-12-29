#!/usr/bin/env python3
"""The weather sandbox: the sample town (sandbox.py's: a street of houses with lanterns, a square, a pond,
a forest round it) to walk in while the weather, the time of day and the place you look from change on keys.

    python weather_sandbox.py <path to giant_editor> [--check] [editor options...]

The editor opens, builds the town by commands, starts play and shows the keys on screen. Play it in the
editor's window: the mouse looks, W A S D walk, Shift runs, Space jumps. The keys (named as on a US
keyboard):

    1 to 0       the weather, blended in over 6 s: clear, fair, cloudy, overcast, rain, storm, thunderheads,
                 snow, blizzard, fog
    R            arctic: the hard frost of the far north (ponds, then the sea, freeze over)
    '            a sandstorm (its wind may be set with - and =)
    O / P        the weather changes on its own (its spells, two hours each, passed in two minutes) / it stays
    - / =        the wind: calm / a gale (kept as the weather changes, until set again)
    [ / ]        ground fog thinner / thicker, in 6 steps from none to dense (about 15 m seen); kept as the
                 weather changes, until set again
    F1 to F8     the time: dawn twilight (3:40), sunrise (4:20), morning (8:00), noon, afternoon (17:00),
                 sunset (19:45), dusk (20:30), night (23:30)
    T / Y        the clock runs (a day in about two and a half minutes) / stops
    M            the moon: full / new (the night's light; the sun's place moves a little with the day)
    I            the aurora, seen at night: none / faint in the north / strong / full, overhead (kept as the
                 weather changes)
    ;            a weather zone, a kilometre off past the end of the street, with a weather of its own: none / a
                 blizzard / fog / a storm / a sandstorm (seen from outside; the last two views stand beside it and in it)
    Z / X        the view: lifted to the previous / next place to look from (over the square at 30 m, 300 m
                 up, at the clouds, over them, over the forest, beside the weather zone and in it); you stand
                 on a small platform there
    H            back down to the street
    G            a light put down a few metres in front of you, of the kind chosen (V): a lantern, a street
                 light, a campfire, a floodlight aimed where you look, or a searchlight's beam up into the sky
                 (its shaft shows in fog, rain and snow); all of them cast shadows
    V / B        the next kind of light / its next colour (its own, white, cool, sodium, red, green, blue)
    , / .        the lights you put down dimmer / brighter (half or twice as bright)
    U / J        the last light you put down taken away / all of them
    N            the town's own lanterns off / on
    K / L        the list of keys shown / hidden
    Esc          the pause menu (its Quit to editor ends play)

Keys are read five times a second: two pressed within that, only the second counts.

The script stays connected while you play (it does what the keys ask and keeps the weather, time and
view on screen): close the editor's window to end it. Nothing is saved.

`--check` (no window needed: add --hidden --backend null): builds the same town, presses every key through
`press_key` and checks what each did, then closes. The automated test of this script.
"""
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402

PRESETS = ("clear", "fair", "cloudy", "overcast", "rain", "storm", "thunderheads", "snow", "blizzard", "fog", "arctic", "sandstorm")
RAINY = ("rain", "storm")                    # those whose name says that something falls
SNOWY = ("snow", "blizzard", "arctic")
PRESET_KEYS = ("1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "r", "apostrophe")  # one each, in that order
BLEND_SECONDS = 6.0
TIMES = (("f1", 3.67, "dawn twilight"), ("f2", 4.33, "sunrise"), ("f3", 8.0, "morning"), ("f4", 12.0, "noon"),
         ("f5", 17.0, "afternoon"), ("f6", 19.75, "sunset"), ("f7", 20.5, "dusk"), ("f8", 23.5, "night"))
CLOCK_FAST = 600.0         # game seconds a real second while the clock runs: a day in 144 s
AURORA = (0.0, 0.35, 0.7, 1.0)  # the aurora's strengths the I key steps through
MOON_DAYS = (168, 183)     # a full moon and a new one (engine/world clock: new on day 1, a month 365/12 days)
WEATHER_PACE = 60.0        # the weather's clock while it changes on its own: a 2-hour spell in 2 minutes
WIND = {"minus": 1.0, "equals": 25.0}
# Ground fog, stepped thinner / thicker by [ and ] (set_weather's fog_density: 0.6 is the fog
# preset's, about 85 m seen; 1 a dense fog, about 15 m).
FOG_STEPS = (0.0, 0.15, 0.35, 0.6, 0.8, 1.0)
# Where the lift takes you: (name, feet x, metres over the town, z). The first is the street, where play starts.
VIEWS = (("the street", 0.0, 0.0, 36.0), ("over the square, 30 m", 0.0, 30.0, 48.0), ("300 m up", 0.0, 300.0, 0.0),
         ("at the clouds, 1.5 km", 0.0, 1500.0, 0.0), ("over the clouds, 6 km", 0.0, 6000.0, 0.0),
         ("over the forest, 100 m", 600.0, 100.0, 600.0), ("beside the weather zone (;)", 0.0, 80.0, -200.0),
         ("in the weather zone (;)", 0.0, 80.0, -1000.0))
# The weather zone ; sets: its weathers in turn (None: no zone), and where it stands.
ZONES = (None, "blizzard", "fog", "storm", "sandstorm")
ZONE_PLACE = {"x": 0.0, "z": -1000.0, "radius": 600.0, "edge": 200.0}
LIFT_PARK = -60.0          # metres under the town where the lift waits
# The lights G puts down: (name, metres ahead, lamp, the body it hangs on: (height of its middle, scale, emissive
# share) or None, its pole: height or None, aim: None (as the lamp's kind has it), 'ahead' (where you look,
# a little down) or 'up' (60 degrees over where you look)). Spot lamps shine down the entity's own -y. Each
# lamp's shadow_near clears its own body (else the body's faces shadow all of its light).
LIGHTS = (
    ("lantern", 3.0, {"kind": "point", "color": [1.0, 0.7, 0.4], "intensity": 3.0, "range": 10.0,
                      "source_radius": 0.08, "shadow_near": 0.25}, (2.2, [0.25, 0.35, 0.25], 0.7), None, None),
    ("street light", 4.0, {"kind": "spot", "color": [1.0, 0.85, 0.65], "intensity": 60.0, "range": 25.0,
                           "inner_degrees": 35.0, "outer_degrees": 55.0, "source_radius": 0.1, "shadow_near": 0.4},
     (6.0, [0.6, 0.15, 0.4], 0.5), 6.0, None),
    ("campfire", 3.0, {"kind": "point", "color": [1.0, 0.45, 0.15], "intensity": 8.0, "range": 15.0,
                       "source_radius": 0.3, "offset": [0.0, 1.5, 0.0]},  # (scaled: 0.45 m over its middle)
     (0.15, [0.9, 0.3, 0.9], 1.0), None, None),
    ("floodlight", 2.0, {"kind": "spot", "color": [1.0, 0.97, 0.9], "intensity": 200.0, "range": 80.0,
                         "inner_degrees": 12.0, "outer_degrees": 22.0, "source_radius": 0.15, "shadow_near": 0.45},
     (1.5, [0.5, 0.4, 0.5], 0.3), None, "ahead"),
    ("searchlight", 2.0, {"kind": "spot", "color": [0.9, 0.95, 1.0], "intensity": 4000.0, "range": 600.0,
                          "inner_degrees": 2.0, "outer_degrees": 4.0, "source_radius": 0.3, "shadow_near": 0.75},
     (0.8, [0.8, 0.8, 0.8], 0.3), None, "up"),
)
COLOURS = (("its own", None), ("white", [1.0, 1.0, 1.0]), ("cool", [0.7, 0.85, 1.0]), ("sodium", [1.0, 0.55, 0.15]),
           ("red", [1.0, 0.08, 0.05]), ("green", [0.1, 1.0, 0.2]), ("blue", [0.15, 0.3, 1.0]))
BRIGHTNESS = (1.0 / 16.0, 16.0)   # the most the lights put down go under / over their own brightness
NOTE_SECONDS = 6.0


def key_plan():
    """The keys: (key, action, what it says on screen, what the pause menu's Controls page says). Each key shows
    a toast at once; the script, reading which key was pressed, does the rest."""
    plan = []
    for i, (key, name) in enumerate(zip(PRESET_KEYS, PRESETS, strict=True)):
        # (Two lines: all ten on one ran past the panel's edge on the PC.)
        says = ("1 to 5  weather: " + ", ".join(PRESETS[:5]) if i == 0 else
                "6 to 0  weather: " + ", ".join(PRESETS[5:10]) if i == 5 else
                "R  weather: arctic, water freezes over" if i == 10 else
                "'  weather: a sandstorm" if i == 11 else None)
        plan.append((key, ("weather", name), says, f"the weather: {name}"))
    plan += [("o", ("changes", 0.8), "O / P  the weather changes on its own / stays", "the weather changes on its own"),
             ("p", ("changes", 0.0), None, "the weather stays as it is"),
             ("minus", ("wind", WIND["minus"]), "- / =  wind calm / a gale", "the wind: calm"),
             ("equals", ("wind", WIND["equals"]), None, "the wind: a gale"),
             ("left_bracket", ("fog", -1), "[ / ]  ground fog thinner / thicker (6 steps, none to dense)",
              "ground fog: thinner"),
             ("right_bracket", ("fog", 1), None, "ground fog: thicker")]
    for i, (key, hours, name) in enumerate(TIMES):
        plan.append((key, ("time", hours), "F1 to F8  dawn, sunrise, morning, noon, afternoon, sunset, dusk, night"
                     if i == 0 else None, f"the time: {name}"))
    plan += [("t", ("clock", CLOCK_FAST), "T / Y  the clock runs fast / stops", "the clock runs fast"),
             ("y", ("clock", 0.0), None, "the clock stops"),
             ("m", ("moon", None), "M  the moon full / new", "the moon: full or new"),
             ("i", ("aurora", None), "I  the aurora at night: none, faint, strong, full", "the aurora: the next strength"),
             ("semicolon", ("zone", None), ";  a weather zone past the street's end: none, blizzard, fog, storm, sandstorm",
              "the weather zone: the next weather"),
             ("backslash", ("zones_on", None), "\\  weather zones / the same weather everywhere",
              "weather zones, or the same weather everywhere"),
             ("z", ("view", -1), "Z / X  lifted to the previous / next view, H back to the street",
              "the previous place to look from"),
             ("x", ("view", 1), None, "the next place to look from"),
             ("h", ("view", 0), None, "back down to the street"),
             ("g", ("light", None), "G  a light put down in front of you", "a light put down"),
             ("v", ("light_kind", None), "V / B  the next kind of light / its next colour", "the next kind of light"),
             ("b", ("light_colour", None), None, "the light's next colour"),
             ("comma", ("brightness", 0.5), ", / .  your lights dimmer / brighter", "your lights dimmer"),
             ("period", ("brightness", 2.0), None, "your lights brighter"),
             ("u", ("unlight", "last"), "U / J  the last light taken away / all of them", "the last light taken away"),
             ("j", ("unlight", "all"), None, "all your lights taken away"),
             ("n", ("lanterns", None), "N  the town's lanterns off / on", "the town's lanterns off or on"),
             ("k", ("keys", True), "K / L  this list shown / hidden", "the key list on screen shown"),
             ("l", ("keys", False), None, "the key list on screen hidden")]
    return plan


def hud_screen(plan):
    """The weather, the time and the view, then the keys (K and L show and hide them), top left."""
    head = [{"type": "text", "text": "{weather}", "font_size": 20, "color": "#ffe9b0", "outline": 1},
            {"type": "text", "text": "{clock}", "font_size": 16, "color": "#ffe9b0", "outline": 1},
            {"type": "text", "text": "{view}", "font_size": 15, "color": "#d8e8ff", "outline": 1},
            {"type": "text", "text": "{lights}", "font_size": 15, "color": "#fff0c8", "outline": 1},
            {"type": "text", "text": "{note}", "font_size": 15, "color": "#ffb0a0", "outline": 1, "visible": "note"}]
    lines = [{"type": "text", "text": says, "font_size": 14, "color": "#ffffff", "outline": 1}
             for _, _, says, _ in plan if says]
    lines.append({"type": "text", "text": "W A S D walk, Shift runs, Space jumps, Esc the menu", "font_size": 14,
                  "color": "#c8c8c8", "outline": 1})
    return {"type": "panel", "stretch": [True, True], "children": [
        {"type": "panel", "anchor": [0, 0], "offset": [12, 12], "layout": "column", "gap": 3, "padding": 8,
         "background": "#00000080", "children": head + [
             {"type": "text", "text": "K shows the keys", "font_size": 14, "color": "#c8c8c8", "outline": 1,
              "visible": "!keys_shown"},
             {"type": "panel", "layout": "column", "gap": 2, "visible": "keys_shown", "children": lines}]}]}


def clock_text(hours):
    """'19:45' from hours (wrapped to a day)."""
    m = int(round((hours % 24.0) * 60.0)) % (24 * 60)
    return f"{m // 60:02d}:{m % 60:02d}"


class Sandbox:
    """What the keys have set (the weather chosen, the view) and doing what a key asks."""

    def __init__(self, tool, town_h, lift):
        self.tool, self.town_h, self.lift = tool, town_h, lift
        self.preset, self.changes, self.view, self.day = "fair", 0.0, 0, MOON_DAYS[0]
        self.note, self.note_since = "", 0.0
        self.wind, self.fog = None, None   # set by keys: kept over presets
        self.aurora = 0                    # which of AURORA: kept over presets too
        self.zone = 0                      # which of ZONES
        self.zones_on = True               # or the same weather everywhere
        self.blend_end = 0.0               # when the preset's blend ends (a later change must not cut it)
        self.weather_clock, self.ticked = None, time.monotonic()
        self.light_kind, self.colour, self.brightness = 0, 0, 1.0
        self.placed = []          # the lights put down: [(lamp entity id, [every id it is made of], its lamp)]
        self.lanterns_on = True
        self._lanterns = None     # the town's lanterns' ids (found on first use)

    def weather_line(self):
        extra = ", changing on its own" if self.changes > 0.0 else ""
        # (What falls now where the preset's name does not say so: one that changes by itself, the last
        # one still blending out, a storm drifting over. The line said "fair" in pouring rain.)
        now = self.tool("get_weather")
        falling = now.get("falling") or {}
        if self.preset not in SNOWY and falling.get("snow", 0.0) > 0.05:
            extra += ", snowing now"
        elif self.preset not in RAINY and max(falling.get("rain", 0.0), now.get("storm_rain") or 0.0) > 0.05:
            extra += ", raining now"
        if ZONES[self.zone]:
            extra += f"  (weather zone: {ZONES[self.zone]})" if self.zones_on else "  (the same weather everywhere)"
        return f"Weather: {self.preset}{extra}"

    def lights_line(self):
        name = LIGHTS[self.light_kind][0]
        colour = COLOURS[self.colour][0]
        bright = f", x{self.brightness:g} as bright" if self.brightness != 1.0 else ""
        return f"Lights put down: {len(self.placed)}  next: {name}, colour {colour}{bright}"

    def lamp_of(self, kind):
        """The lamp of a light of `kind` as the keys have it now (colour, brightness), casting shadows."""
        lamp = dict(LIGHTS[kind][2])
        colour = COLOURS[self.colour][1]
        if colour is not None:
            lamp["color"] = colour
        lamp["intensity"] = lamp["intensity"] * self.brightness
        lamp.update({"on": True, "shadows": True})
        return lamp

    def put_light(self):
        """A light of the chosen kind a few metres in front of the player, facing where they look."""
        tool = self.tool
        feet = tool("get_player").get("position")
        cam = tool("get_camera")
        if feet is None:
            return
        name, ahead, _, body, pole, aim = LIGHTS[self.light_kind]
        yaw = float(cam.get("yaw", 0.0))
        fx, fz = -math.sin(math.radians(yaw)), -math.cos(math.radians(yaw))
        x, z = feet[0] + fx * ahead, feet[2] + fz * ahead
        lamp = self.lamp_of(self.light_kind)
        mid, scale, glow = body
        # (A spot shines down its own -y: pitched 90 degrees it shines where yaw faces; more, up from there.)
        pitch = {None: 0.0, "ahead": 85.0, "up": 150.0}[aim]
        colour = lamp["color"]
        ids = []
        if pole is not None:
            ids.append(tool("create_entity", {"name": f"Your {name} pole", "shape": "cube",
                                              "position": [x, feet[1] + pole / 2, z], "scale": [0.12, pole, 0.12],
                                              "base_color": [0.12, 0.12, 0.13], "metallic": 1.0, "roughness": 0.5})["id"])
        made = tool("create_entity", {"name": f"Your {name}", "shape": "cube", "position": [x, feet[1] + mid, z],
                                      "scale": scale, "rotation": {"yaw": yaw, "pitch": pitch},
                                      "base_color": [0.15, 0.13, 0.1], "roughness": 0.6,
                                      "emissive": [c * 2.0 * glow for c in colour], "lamp": lamp})["id"]
        ids.append(made)
        self.placed.append((made, ids, self.light_kind))
        self.say(f"{name[0].upper() + name[1:]} put down")

    def relight(self):
        """The lights put down given the brightness the keys have set (each keeps its own colour)."""
        there = {e["id"] for e in self.tool("list_entities", {"limit": 10000})["entities"]}
        self.placed = [p for p in self.placed if p[0] in there]
        for lamp_id, _, kind in self.placed:
            base = LIGHTS[kind][2]["intensity"]
            self.tool("set_entity", {"id": lamp_id, "lamp": {"intensity": base * self.brightness}})

    def lantern_ids(self):
        if self._lanterns is None:
            found, offset = [], 0
            while True:
                page = self.tool("list_entities", {"offset": offset, "limit": 1000})
                found += [e["id"] for e in page["entities"] if str(e.get("name", "")).startswith("Lantern ")]
                offset += len(page["entities"])
                if not page["entities"] or offset >= page.get("count", 0):
                    break
            self._lanterns = found
        return self._lanterns

    def say(self, note):
        self.note, self.note_since = note, time.monotonic()

    def act(self, action):
        kind, value = action
        tool = self.tool
        # (A change made mid-blend blends on to the end of the preset's: set_weather starts a new blend
        # from what shows, and one over less time cut the preset's short.)
        over = lambda own: max(own, self.blend_end - time.monotonic())  # noqa: E731
        if kind == "weather":
            self.preset = value
            args = {"preset": value, "changes": self.changes, "over_seconds": BLEND_SECONDS}
            if self.wind is not None:
                args["wind_speed"] = self.wind
            if self.fog is not None:
                args["fog_density"] = self.fog
            if self.aurora:
                args["aurora"] = AURORA[self.aurora]
            tool("set_weather", args)
            self.blend_end = time.monotonic() + BLEND_SECONDS
        elif kind == "changes":
            self.changes = value
            tool("set_weather", {"changes": value, "over_seconds": over(1.0)})
        elif kind == "wind":
            self.wind = value
            tool("set_weather", {"wind_speed": value, "over_seconds": over(2.0)})
        elif kind == "fog":
            now = self.fog
            if now is None:
                now = float(tool("get_weather")["weather"].get("fog_density", 0.0))
            at = min(range(len(FOG_STEPS)), key=lambda i: abs(FOG_STEPS[i] - now))
            self.fog = FOG_STEPS[max(0, min(len(FOG_STEPS) - 1, at + value))]
            tool("set_weather", {"fog_density": self.fog, "over_seconds": over(2.0)})
        elif kind == "time":
            tool("set_time", {"hours": value})
        elif kind == "clock":
            tool("set_time", {"speed": value})
        elif kind == "aurora":
            self.aurora = (self.aurora + 1) % len(AURORA)
            tool("set_weather", {"aurora": AURORA[self.aurora], "over_seconds": over(2.0)})
        elif kind == "zone":
            to = (self.zone + 1) % len(ZONES)
            if ZONES[to] is None:
                tool("set_weather_zone", {"name": "sandbox", "strength": 0.0, "over_seconds": 3.0})
            else:
                tool("set_weather_zone", {"name": "sandbox", "preset": ZONES[to], "strength": 1.0, "over_seconds": 3.0,
                                          **ZONE_PLACE})
            self.zone = to
        elif kind == "zones_on":
            self.zones_on = not self.zones_on
            tool("use_weather_zones", {"on": self.zones_on, "over_seconds": 3.0})
        elif kind == "moon":
            self.day = MOON_DAYS[1] if self.day == MOON_DAYS[0] else MOON_DAYS[0]
            tool("set_time", {"day": self.day})
        elif kind == "view":
            to = 0 if value == 0 else (self.view + value) % len(VIEWS)
            self.lift_to(to)
        elif kind == "keys":
            tool("ui_set_values", {"values": {"keys_shown": value}})
        elif kind == "light":
            self.put_light()
        elif kind == "light_kind":
            self.light_kind = (self.light_kind + 1) % len(LIGHTS)
        elif kind == "light_colour":
            self.colour = (self.colour + 1) % len(COLOURS)
        elif kind == "brightness":
            self.brightness = min(max(self.brightness * value, BRIGHTNESS[0]), BRIGHTNESS[1])
            self.relight()
        elif kind == "unlight":
            gone = self.placed[-1:] if value == "last" else self.placed
            self.placed = self.placed[:-1] if value == "last" else []
            # (Only those still there: one taken away by other means, an undo, must not stop the rest.)
            there = {e["id"] for e in tool("list_entities", {"limit": 10000})["entities"]}
            ids = [i for _, made, _ in gone for i in made if i in there]
            if ids:
                tool("delete_entities", {"ids": ids})
        elif kind == "lanterns":
            self.lanterns_on = not self.lanterns_on
            for i in self.lantern_ids():
                tool("set_entity", {"id": i, "lamp": {"on": self.lanterns_on},
                                    "emissive": [2.0, 1.4, 0.6] if self.lanterns_on else [0.0, 0.0, 0.0]})

    def lift_to(self, index):
        """The player carried by the lift to view `index` (0: set down on the street, the lift parked)."""
        tool = self.tool
        player = tool("get_player")
        feet = player.get("position")
        if not player.get("playing") or feet is None:
            return
        if player.get("carried_by") is None:
            # The lift slid under the player's feet where they stand, then carries them.
            tool("set_entity", {"id": self.lift, "position": [feet[0], feet[1] - 0.16, feet[2]]})
            tool("carry_player", {"entity": self.lift})
        _, x, up, z = VIEWS[index]
        to_y = self.town_h + up + (0.5 if index == 0 else 0.0)
        tool("set_entity", {"id": self.lift, "position": [x, to_y - 0.16, z]})
        if index == 0:
            # Back on the street: let go just over it once there (the body follows the entity within a
            # frame or a few: let go before, the player fell from where the lift was), and park the lift.
            self.wait(lambda: abs((tool("get_player").get("position") or [0, 1e9, 0])[1] - to_y) < 1.0)
            tool("carry_player", {"release": True})
            self.wait(lambda: tool("get_player").get("carried_by") is None)
            tool("set_entity", {"id": self.lift, "position": [0.0, self.town_h + LIFT_PARK, 0.0]})
        self.view = index

    wait_frames = None  # (--check: frames go by on request; playing: they go by on their own)

    def wait(self, done, tries=40):
        for _ in range(tries):
            if done():
                return True
            if self.wait_frames is not None:
                self.wait_frames(3)
            else:
                time.sleep(0.05)
        return done()

    def tick(self):
        """While the weather changes on its own, its clock runs WEATHER_PACE times as fast (view state)."""
        now = time.monotonic()
        dt, self.ticked = min(now - self.ticked, 1.0), now
        if self.changes <= 0.0:
            self.weather_clock = None
            return
        if self.weather_clock is None:
            self.weather_clock = float((self.tool("get_weather").get("changing") or {}).get("seconds", 0.0))
        self.weather_clock += dt * WEATHER_PACE
        self.tool("set_weather", {"weather_seconds": self.weather_clock})

    def show(self):
        t = self.tool("get_time")
        hours = (t.get("shown") or t.get("clock") or {}).get("hours", 0.0)
        moon = t.get("moon") or {}
        lit = moon.get("lit")
        moon_text = f"  moon {round(100 * lit)}% lit" if isinstance(lit, (int, float)) else ""
        note = self.note if time.monotonic() - self.note_since < NOTE_SECONDS else ""
        self.tool("ui_set_values", {"values": {"weather": self.weather_line(), "clock": f"Time: {clock_text(hours)}{moon_text}",
                                               "view": f"View: {VIEWS[self.view][0]}", "lights": self.lights_line(),
                                               "note": note}})


def build(tool):
    """The town, the lift, the keys and the screen; play started on the street. Returns (Sandbox, plan)."""
    town_h = sandbox.build_town(tool, clock=0.0)
    # (The weather stands on the town's ground, not on 0: its fog, a thin layer above all,
    # lay under the town, which is some 20 m up; presets keep it.)
    tool("set_weather", {"preset": "fair", "ground_level": round(float(town_h), 2)})
    lift = tool("create_entity", {"name": "Viewpoint lift", "shape": "cube", "position": [0.0, town_h + LIFT_PARK, 0.0],
                                  "scale": [3.0, 0.3, 3.0], "base_color": [0.15, 0.16, 0.18], "roughness": 0.6})["id"]
    plan = key_plan()
    for key, action, _, label in plan:
        tool("bind_key", {"key": key, "command": "show_toast", "args": {"text": label[0].upper() + label[1:], "seconds": 2},
                          "label": label})
    tool("ui_load_screen", {"name": "weather_sandbox", "screen": hud_screen(plan)})
    tool("ui_set_values", {"values": {"weather": "Weather: fair", "clock": "", "view": "View: the street", "lights": "",
                                      "note": "",
                                      "keys_shown": True}})
    _, x, _, z = VIEWS[0]
    tool("set_camera", {"position": [x, town_h + 1.7, z], "look_at": [x, town_h + 8.0, z - 60.0]})
    tool("set_player_view", {"view": "first"})
    tool("play", {"on": True})
    return Sandbox(tool, town_h, lift), plan


def follow_keys(box, plan, presses, last):
    """Does what the key last pressed asks, once per press. Returns the presses seen."""
    if presses is None or last is None:
        return presses
    actions = {key: action for key, action, _, _ in plan}
    key = last.get("key")
    if key in actions:
        try:
            box.act(actions[key])
        except RuntimeError as problem:
            if "closed the connection" in str(problem):
                raise
            box.say(f"{str(key).upper()}: {problem}"[:160])
    return presses


def stay(editor, box, plan):
    """Does what the keys ask and keeps the screen up to date while the owner plays; ends when the editor closes."""
    seen = editor.tool("get_key_binds")["presses"]
    while True:
        time.sleep(0.2)
        try:
            if not editor.tool("get_player")["playing"]:
                continue
            keys = editor.tool("get_key_binds")
            if keys["presses"] != seen:
                seen = follow_keys(box, plan, keys["presses"], keys.get("last"))
            box.tick()
            box.show()
        except RuntimeError as problem:
            if "closed the connection" in str(problem):
                raise
        except (KeyError, TypeError):
            continue  # (play stopped between a read and its use)


def check(editor, box, plan):
    """Presses every key and checks what each did. Returns the failures (each printed as it is found)."""
    tool = editor.tool
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)
            print("weather_sandbox: FAILED", what, flush=True)

    def press(key):
        before = tool("get_key_binds")["presses"]
        tool("press_key", {"key": key})
        editor.hover(6)
        binds = tool("get_key_binds")
        expect(binds["presses"] == before + 1, f"key {key} ran nothing: {binds.get('last')}")
        follow_keys(box, plan, binds["presses"], binds.get("last"))
        box.show()

    binds = tool("get_key_binds")
    expect(len(binds["binds"]) == len(plan) and not any(b.get("refused") for b in binds["binds"]),
           f"every key is bound and none refused: {binds['binds']}")
    box.wait_frames = editor.hover
    for key, name in zip(PRESET_KEYS, PRESETS, strict=True):
        press(key)
        w = tool("get_weather")["weather"]
        expect(w is not None and box.preset == name, f"key {key} chose {name}: {box.preset}")
        if name == "clear":
            expect(w["cloud_cover"] == 0.0, f"1 clears the sky: {w['cloud_cover']}")
        if name == "overcast":
            expect(w["cloud_cover"] >= 0.9, f"4 covers it: {w['cloud_cover']}")
        if name == "snow":
            expect(w["temperature"] < 0.0, f"8 is cold: {w['temperature']}")
        if name == "fog":
            expect(w["fog_density"] > 0.0, f"0 is foggy: {w['fog_density']}")
    press("6")  # storm, then the extras on it
    press("equals")
    expect(abs(tool("get_weather")["weather"]["wind_speed"] - WIND["equals"]) < 1e-3, "= blows a gale")
    press("minus")
    expect(abs(tool("get_weather")["weather"]["wind_speed"] - WIND["minus"]) < 1e-3, "- calms the wind")
    for _ in range(len(FOG_STEPS)):
        press("right_bracket")
    expect(abs(tool("get_weather")["weather"]["fog_density"] - FOG_STEPS[-1]) < 1e-3, "] thickens the fog to dense")
    for _ in range(len(FOG_STEPS)):
        press("left_bracket")
    expect(tool("get_weather")["weather"]["fog_density"] == 0.0, "[ clears the fog")
    press("o")
    expect(tool("get_weather")["weather"]["changes"] > 0.0, "O lets the weather change")
    seconds = float((tool("get_weather").get("changing") or {}).get("seconds", 0.0))
    box.ticked -= 1.0
    box.tick()
    expect(float((tool("get_weather").get("changing") or {}).get("seconds", 0.0)) > seconds + 30.0,
           "while it changes, its clock runs fast")
    press("p")
    expect(tool("get_weather")["weather"]["changes"] == 0.0, "P holds it")
    tool("set_weather", {"preset": "rain"})
    box.preset = "fair"
    expect(box.weather_line().startswith("Weather: fair, raining now"), f"the line says that it rains: {box.weather_line()}")
    tool("set_weather", {"preset": "fair"})
    expect("now" not in box.weather_line(), f"and not under a fair sky: {box.weather_line()}")
    press("equals")
    press("3")  # a preset keeps the wind set by a key
    expect(abs(tool("get_weather")["weather"]["wind_speed"] - WIND["equals"]) < 1e-3, "a preset keeps the gale")
    for key, hours, name in TIMES:
        press(key)
        clock = tool("get_time")
        got = (clock.get("clock") or {}).get("hours")
        expect(got is not None and abs(got - hours) < 1e-3, f"{key} sets {name} ({hours} h): {got}")
    press("t")
    expect(abs((tool("get_time").get("clock") or {}).get("speed", 0.0) - CLOCK_FAST) < 1e-3, "T runs the clock")
    press("y")
    expect((tool("get_time").get("clock") or {}).get("speed", 1.0) == 0.0, "Y stops it")
    press("f8")
    for want in AURORA[1:] + AURORA[:1]:
        press("i")
        got = tool("get_weather")["weather"].get("aurora")
        expect(got is not None and abs(got - want) < 1e-3, f"I sets the aurora to {want}: {got}")
    press("i")
    press("2")
    expect(abs(tool("get_weather")["weather"].get("aurora", -1.0) - AURORA[1]) < 1e-3, "a preset keeps the aurora")
    for _ in range(len(AURORA) - 1):
        press("i")
    expect(tool("get_weather")["weather"].get("aurora") == 0.0, "I comes back round to none")
    lits = []
    for _ in range(2):
        press("m")
        clock = tool("get_time")
        expect((clock.get("clock") or {}).get("day") == box.day, f"M sets the moon's day {box.day}")
        lits.append((clock.get("moon") or {}).get("lit", -1.0))
    expect(max(lits) > 0.95 and min(lits) < 0.05, f"M gives a full moon and a new one: {lits}")
    # The weather zone: each weather in turn, and gone again.
    for want in ZONES[1:] + ZONES[:1]:
        press("semicolon")
        if want == "fog":
            for on in (False, True):
                press("backslash")
                expect(tool("get_weather_zones")["on"] is on, f"\\ has the weather zones {'on' if on else 'off'}")
        zone = tool("get_weather_zones", {"name": "sandbox"})["zones"][0]
        expect(zone["strength"] == (1.0 if want else 0.0), f"; sets the weather zone to {want}: {zone}")
        if want:
            is_there = zone["weather"]
            expect((is_there["precipitation"] > 0.9) == (want in ("blizzard", "storm")) and (is_there["fog_density"] > 0.5) == (want == "fog") and
                   (is_there["dust"] > 0.5) == (want == "sandstorm"),
                   f"; gives the weather zone a {want}: {is_there}")
    # The lift: up through every view, then home.
    for i in range(1, len(VIEWS)):
        press("x")
        editor.hover(20)
        player = tool("get_player")
        _, x, up, z = VIEWS[i]
        feet = player["position"]
        expect(player.get("carried_by") == box.lift and abs(feet[1] - (box.town_h + up)) < 3.0,
               f"X lifts to {VIEWS[i][0]}: {feet}, carried by {player.get('carried_by')}")
    press("z")
    editor.hover(20)
    feet = tool("get_player")["position"]
    expect(box.view == len(VIEWS) - 2 and abs(feet[1] - (box.town_h + VIEWS[-2][2])) < 3.0,
           f"Z goes back a view: {box.view}, {feet}")
    press("h")
    editor.hover(60)
    player = tool("get_player")
    expect(player.get("carried_by") is None and abs(player["position"][1] - box.town_h) < 3.0,
           f"H sets the player down on the street: {player['position']}, carried by {player.get('carried_by')}")
    # Lights: one of each kind put down (each casting, the spots aimed), colours, brightness, taken away.
    for i in range(len(LIGHTS)):
        press("g")
        lamp_id, ids, kind = box.placed[-1]
        e = tool("get_entity", {"id": lamp_id})
        lamp = e.get("lamp") or {}
        expect(kind == i and lamp.get("on") is True and lamp.get("shadows") is True
               and lamp.get("kind") == LIGHTS[i][2]["kind"],
               f"G puts down a {LIGHTS[i][0]}: {lamp}")
        press("v")
    expect(len(box.placed) == len(LIGHTS) and box.light_kind == 0, f"V goes through the kinds: {box.light_kind}")
    press("b")
    press("g")
    lamp = tool("get_entity", {"id": box.placed[-1][0]}).get("lamp") or {}
    expect(lamp.get("color") == COLOURS[1][1], f"B colours the next light: {lamp.get('color')}")
    press("period")
    lamp = tool("get_entity", {"id": box.placed[0][0]}).get("lamp") or {}
    expect(abs(lamp.get("intensity", 0.0) - 2.0 * LIGHTS[0][2]["intensity"]) < 1e-3, f". brightens: {lamp}")
    press("comma")
    press("comma")
    lamp = tool("get_entity", {"id": box.placed[0][0]}).get("lamp") or {}
    expect(abs(lamp.get("intensity", 0.0) - 0.5 * LIGHTS[0][2]["intensity"]) < 1e-3, f", dims: {lamp}")
    gone = box.placed[-1][0]
    press("u")
    expect(len(box.placed) == len(LIGHTS) and all(e["id"] != gone for e in tool("list_entities", {"limit": 10000})["entities"]),
           "U takes the last light away")
    press("n")
    lanterns = box.lantern_ids()
    expect(lanterns and all((tool("get_entity", {"id": i}).get("lamp") or {}).get("on") is False for i in lanterns),
           f"N puts the town's lanterns out ({len(lanterns)})")
    press("n")
    expect(all((tool("get_entity", {"id": i}).get("lamp") or {}).get("on") is True for i in lanterns),
           "N lights them again")
    press("j")
    expect(not box.placed, "J takes them all away")
    expect(not any(str(e.get("name", "")).startswith("Your ") for e in tool("list_entities", {"limit": 10000})["entities"]),
           "J leaves none of them")
    press("l")
    press("k")
    expect(tool("get_key_binds")["last"].get("ok") is True, "K and L show the list")
    return failures


def main():
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    checking = "--check" in sys.argv[2:]
    options = [a for a in sys.argv[2:] if a != "--check"]
    editor = Editor(exe, options, "weather_sandbox", timeout=7 * 24 * 3600, muted=False)
    try:
        box, plan = build(editor.tool)
        if checking:
            failures = check(editor, box, plan)
            print("weather_sandbox: " + ("FAILED" if failures else "all checks passed"))
            return 1 if failures else 0
        print("weather_sandbox: the town is ready. Play in the editor's window; close it to end.")
        stay(editor, box, plan)
    except (RuntimeError, BrokenPipeError, ConnectionError, ValueError) as problem:
        closed = isinstance(problem, (OSError, ValueError)) or "closed the connection" in str(problem)
        if checking or not closed:
            raise
        print("weather_sandbox: the editor closed.")
        return 0
    finally:
        editor.timer.cancel()
        if editor.process.poll() is None:
            editor.process.kill()


if __name__ == "__main__":
    sys.exit(main())
