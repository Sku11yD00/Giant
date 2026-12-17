#!/usr/bin/env python3
"""The weather sandbox: the sample town (sandbox.py's: a street of houses with lanterns, a square, a pond,
a forest round it) to walk in while the weather, the time of day and the place you look from change on keys.

    python weather_sandbox.py <path to giant_editor> [--check] [editor options...]

The editor opens, builds the town by commands, starts play and shows the keys on screen. Play it in the
editor's window: the mouse looks, W A S D walk, Shift runs, Space jumps. The keys (named as on a US
keyboard):

    1 to 0       the weather, blended in over 6 s: clear, fair, cloudy, overcast, rain, storm, thunderheads,
                 snow, blizzard, fog
    O / P        the weather changes on its own (spells of a few minutes here: the clock runs fast) / it stays
    - / =        the wind: calm / a gale
    [ / ]        ground fog: none / thick (on top of the weather chosen)
    F1 to F8     the time: dawn twilight (4:00), sunrise (4:45), morning (8:00), noon, afternoon (17:00),
                 sunset (19:45), dusk (20:30), night (23:30)
    T / Y        the clock runs (a day in about two and a half minutes) / stops
    M            the moon: full / new (the night's light)
    Z / X        the view: lifted to the previous / next place to look from (over the square at 30 m, 300 m
                 up, at the clouds, over them, over the forest); you stand on a small platform there
    H            back down to the street
    K / L        the list of keys shown / hidden
    Esc          the pause menu (its Quit to editor ends play)

The script stays connected while you play (it does what the keys ask and keeps the weather, time and
view on screen): close the editor's window to end it. Nothing is saved.

`--check` (no window needed: add --hidden --backend null): builds the same town, presses every key through
`press_key` and checks what each did, then closes. The automated test of this script.
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402

PRESETS = ("clear", "fair", "cloudy", "overcast", "rain", "storm", "thunderheads", "snow", "blizzard", "fog")
BLEND_SECONDS = 6.0
TIMES = (("f1", 4.0, "dawn twilight"), ("f2", 4.75, "sunrise"), ("f3", 8.0, "morning"), ("f4", 12.0, "noon"),
         ("f5", 17.0, "afternoon"), ("f6", 19.75, "sunset"), ("f7", 20.5, "dusk"), ("f8", 23.5, "night"))
CLOCK_FAST = 600.0         # game seconds a real second while the clock runs: a day in 144 s
MOON_DAYS = (172, 186)     # two days half a lunar month apart (which is full is read back from get_time)
WIND = {"minus": 1.0, "equals": 25.0}
FOG = {"left_bracket": 0.0, "right_bracket": 0.6}
# Where the lift takes you: (name, feet x, metres over the town, z). The first is the street, where play starts.
VIEWS = (("the street", 0.0, 0.0, 36.0), ("over the square, 30 m", 0.0, 30.0, 48.0), ("300 m up", 0.0, 300.0, 0.0),
         ("at the clouds, 1.5 km", 0.0, 1500.0, 0.0), ("over the clouds, 6 km", 0.0, 6000.0, 0.0),
         ("over the forest, 100 m", 600.0, 100.0, 600.0))
LIFT_PARK = -60.0          # metres under the town where the lift waits
NOTE_SECONDS = 6.0


def key_plan():
    """The keys: (key, action, what it says on screen, what the pause menu's Controls page says). Each key shows
    a toast at once; the script, reading which key was pressed, does the rest."""
    plan = []
    for i, name in enumerate(PRESETS):
        key = str((i + 1) % 10)
        plan.append((key, ("weather", name), "1 to 0  weather: " + ", ".join(PRESETS) if i == 0 else None,
                     f"the weather: {name}"))
    plan += [("o", ("changes", 0.8), "O / P  the weather changes on its own / stays", "the weather changes on its own"),
             ("p", ("changes", 0.0), None, "the weather stays as it is"),
             ("minus", ("wind", WIND["minus"]), "- / =  wind calm / a gale", "the wind: calm"),
             ("equals", ("wind", WIND["equals"]), None, "the wind: a gale"),
             ("left_bracket", ("fog", FOG["left_bracket"]), "[ / ]  ground fog none / thick", "ground fog: none"),
             ("right_bracket", ("fog", FOG["right_bracket"]), None, "ground fog: thick")]
    for i, (key, hours, name) in enumerate(TIMES):
        plan.append((key, ("time", hours), "F1 to F8  dawn, sunrise, morning, noon, afternoon, sunset, dusk, night"
                     if i == 0 else None, f"the time: {name}"))
    plan += [("t", ("clock", CLOCK_FAST), "T / Y  the clock runs fast / stops", "the clock runs fast"),
             ("y", ("clock", 0.0), None, "the clock stops"),
             ("m", ("moon", None), "M  the moon full / new", "the moon: full or new"),
             ("z", ("view", -1), "Z / X  lifted to the previous / next view, H back to the street",
              "the previous place to look from"),
             ("x", ("view", 1), None, "the next place to look from"),
             ("h", ("view", 0), None, "back down to the street"),
             ("k", ("keys", True), "K / L  this list shown / hidden", "the key list on screen shown"),
             ("l", ("keys", False), None, "the key list on screen hidden")]
    return plan


def hud_screen(plan):
    """The weather, the time and the view, then the keys (K and L show and hide them), top left."""
    head = [{"type": "text", "text": "{weather}", "font_size": 20, "color": "#ffe9b0", "outline": 1},
            {"type": "text", "text": "{clock}", "font_size": 16, "color": "#ffe9b0", "outline": 1},
            {"type": "text", "text": "{view}", "font_size": 15, "color": "#d8e8ff", "outline": 1},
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

    def weather_line(self):
        extra = ", changing on its own" if self.changes > 0.0 else ""
        return f"Weather: {self.preset}{extra}"

    def say(self, note):
        self.note, self.note_since = note, time.monotonic()

    def act(self, action):
        kind, value = action
        tool = self.tool
        if kind == "weather":
            self.preset = value
            tool("set_weather", {"preset": value, "changes": self.changes, "over_seconds": BLEND_SECONDS})
        elif kind == "changes":
            self.changes = value
            tool("set_weather", {"changes": value})
        elif kind == "wind":
            tool("set_weather", {"wind_speed": value, "over_seconds": 2.0})
        elif kind == "fog":
            tool("set_weather", {"fog_density": value, "over_seconds": 3.0})
        elif kind == "time":
            tool("set_time", {"hours": value})
        elif kind == "clock":
            tool("set_time", {"speed": value})
        elif kind == "moon":
            self.day = MOON_DAYS[1] if self.day == MOON_DAYS[0] else MOON_DAYS[0]
            tool("set_time", {"day": self.day})
        elif kind == "view":
            to = 0 if value == 0 else (self.view + value) % len(VIEWS)
            self.lift_to(to)
        elif kind == "keys":
            tool("ui_set_values", {"values": {"keys_shown": value}})

    def lift_to(self, index):
        """The player carried by the lift to view `index` (0: set down on the street, the lift parked)."""
        tool = self.tool
        player = tool("get_player")
        feet = player["position"]
        if player.get("carried_by") is None:
            # The lift slid under the player's feet where they stand, then carries them.
            tool("set_entity", {"id": self.lift, "position": [feet[0], feet[1] - 0.16, feet[2]]})
            tool("carry_player", {"entity": self.lift})
        _, x, up, z = VIEWS[index]
        tool("set_entity", {"id": self.lift, "position": [x, self.town_h + up - 0.16 + (0.5 if index == 0 else 0.0), z]})
        if index == 0:
            # Back on the street: let go just over it, and park the lift under the town.
            time.sleep(0.3)
            tool("carry_player", {"release": True})
            time.sleep(0.2)
            tool("set_entity", {"id": self.lift, "position": [0.0, self.town_h + LIFT_PARK, 0.0]})
        self.view = index

    def show(self):
        t = self.tool("get_time")
        hours = (t.get("shown") or t.get("clock") or {}).get("hours", 0.0)
        moon = t.get("moon") or {}
        lit = moon.get("lit")
        moon_text = f"  moon {round(100 * lit)}% lit" if isinstance(lit, (int, float)) else ""
        note = self.note if time.monotonic() - self.note_since < NOTE_SECONDS else ""
        self.tool("ui_set_values", {"values": {"weather": self.weather_line(), "clock": f"Time: {clock_text(hours)}{moon_text}",
                                               "view": f"View: {VIEWS[self.view][0]}", "note": note}})


def build(tool):
    """The town, the lift, the keys and the screen; play started on the street. Returns (Sandbox, plan)."""
    town_h = sandbox.build_town(tool, clock=0.0)
    tool("set_weather", {"preset": "fair"})
    lift = tool("create_entity", {"name": "Viewpoint lift", "shape": "cube", "position": [0.0, town_h + LIFT_PARK, 0.0],
                                  "scale": [3.0, 0.3, 3.0], "base_color": [0.15, 0.16, 0.18], "roughness": 0.6})["id"]
    plan = key_plan()
    for key, action, _, label in plan:
        tool("bind_key", {"key": key, "command": "show_toast", "args": {"text": label[0].upper() + label[1:], "seconds": 2},
                          "label": label})
    tool("ui_load_screen", {"name": "weather_sandbox", "screen": hud_screen(plan)})
    tool("ui_set_values", {"values": {"weather": "Weather: fair", "clock": "", "view": "View: the street", "note": "",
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
            box.show()
        except RuntimeError as problem:
            if "closed the connection" in str(problem):
                raise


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
    for i, name in enumerate(PRESETS):
        press(str((i + 1) % 10))
        w = tool("get_weather")["weather"]
        expect(w is not None and box.preset == name, f"key {(i + 1) % 10} chose {name}: {box.preset}")
    press("6")  # storm, then the extras on it
    press("equals")
    expect(abs(tool("get_weather")["weather"]["wind_speed"] - WIND["equals"]) < 1e-3, "= blows a gale")
    press("minus")
    expect(abs(tool("get_weather")["weather"]["wind_speed"] - WIND["minus"]) < 1e-3, "- calms the wind")
    press("right_bracket")
    expect(abs(tool("get_weather")["weather"]["fog_density"] - FOG["right_bracket"]) < 1e-3, "] thickens the fog")
    press("left_bracket")
    expect(tool("get_weather")["weather"]["fog_density"] == 0.0, "[ clears the fog")
    press("o")
    expect(tool("get_weather")["weather"]["changes"] > 0.0, "O lets the weather change")
    press("p")
    expect(tool("get_weather")["weather"]["changes"] == 0.0, "P holds it")
    for key, hours, name in TIMES:
        press(key)
        clock = tool("get_time")
        got = (clock.get("clock") or {}).get("hours")
        expect(got is not None and abs(got - hours) < 1e-3, f"{key} sets {name} ({hours} h): {got}")
    press("t")
    expect(abs((tool("get_time").get("clock") or {}).get("speed", 0.0) - CLOCK_FAST) < 1e-3, "T runs the clock")
    press("y")
    expect((tool("get_time").get("clock") or {}).get("speed", 1.0) == 0.0, "Y stops it")
    day = box.day
    press("m")
    expect(box.day != day and (tool("get_time").get("clock") or {}).get("day") == box.day, "M changes the moon's day")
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
    expect(box.view == len(VIEWS) - 2, f"Z goes back a view: {box.view}")
    press("h")
    editor.hover(60)
    player = tool("get_player")
    expect(player.get("carried_by") is None and abs(player["position"][1] - box.town_h) < 3.0,
           f"H sets the player down on the street: {player['position']}, carried by {player.get('carried_by')}")
    press("l")
    press("k")
    return failures


def main():
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    checking = "--check" in sys.argv[2:]
    options = [a for a in sys.argv[2:] if a != "--check"]
    editor = Editor(exe, options, "weather_sandbox", timeout=7 * 24 * 3600)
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
