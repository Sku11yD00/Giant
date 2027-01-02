#!/usr/bin/env python3
"""Plays the example game (examples/three_lanterns) from end to end, as someone making a game and its player would.

In the editor: its world opens with its own scripts; the player is caught, sees the script's "Caught" screen and plays
again; takes a lantern, saves, goes on, loads, and has what was saved; after play the level is as it was, with nothing
to save. Then the world is exported, and the export is played from its main menu to the open gate and out.

Usage: example_game_smoke.py <giant_editor> <ThreeLanterns.dll> [editor options...]
"""
import math
import os
import shutil
import sys
import tempfile
import time

from gate_common import Editor

EXAMPLE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "examples", "three_lanterns")
LANTERNS = ([-15, 1, -15], [14, 3, 4], [15, 1, -16])  # where Lantern 1, 2 and 3 hang
BESIDE = ([-15, 0, -14], [14, 2, 4.6], [15, 0, -15])  # where one stands to take them
TIMEOUT = 2400


BEGUN = time.monotonic()


def say(what):
    print(f"{time.monotonic() - BEGUN:6.1f} s  {what}", flush=True)


def check(condition, what):
    if not condition:
        raise RuntimeError("check failed: " + what)


class Game(Editor):
    def __init__(self, program, options, cwd, env=None):
        super().__init__(program, options, "example_game", TIMEOUT, cwd, env)

    def until(self, what, done):
        """Polls (each call is a frame of the program) for a minute, and for 60 frames where they take longer than that
        (a slow machine, a build with checks), five minutes at the most."""
        begun, polls = time.monotonic(), 0
        while time.monotonic() < begun + 60 or (polls < 60 and time.monotonic() < begun + 300):
            if done():
                return
            polls += 1
        told = [(e["name"], e["value"]) for e in self.tool("get_game_events")["events"]]
        raise RuntimeError(f"never happened: {what} (menu {self.tool('get_menu')['menu']}, player at {self.tool('get_player').get('position')}, "
                           f"values {self.tool('get_game_values')['values']}, events {told}, used "
                           f"{[(u['name'], u.get('playing')) for u in self.tool('get_uses')['points']]})")

    def over(self):
        """The script's screen that stands ("win" or "lose"), else None."""
        menu = self.tool("get_menu")
        return menu["screen"] if menu["menu"] == "screen" else None

    def texts(self, screen):
        return [w["text"] for w in self.tool("get_ui_screen", {"name": screen})["widgets"] if w["shown"] and w.get("text")]

    def id_of(self, name):
        return self.tool("list_entities", {"name": name})["entities"][0]["id"]

    def face(self, at):
        eye = self.tool("get_player")["eye"]
        dx, dy, dz = (at[i] - eye[i] for i in range(3))
        self.tool("set_player_input", {"yaw": math.degrees(math.atan2(-dx, -dz)), "pitch": math.degrees(math.atan2(dy, math.hypot(dx, dz)))})

    def go(self, goal, near=1.2):
        """Runs there as a player's keys would, round the walls. False: the game ended on the way."""
        path, steps, begun = [], 0, self.tool("get_player")["position"]
        for steps in range(20000):
            player = self.tool("get_player")
            if self.over() is not None or not player["playing"]:
                return False
            x, y, z = player["position"]
            if math.hypot(goal[0] - x, goal[2] - z) < near and abs(goal[1] - y) < 1.2:
                self.tool("set_player_input", {"forward": 0, "sprint": False})
                return True
            if steps % 20 == 0:
                path = self.tool("find_path", {"from": [x, y, z], "to": goal}).get("path", [])
            while len(path) > 1 and math.hypot(path[0][0] - x, path[0][2] - z) < 0.5:
                path = path[1:]
            to = path[0] if path else goal
            self.tool("set_player_input", {"yaw": math.degrees(math.atan2(x - to[0], z - to[2])), "pitch": 0, "forward": 1, "sprint": True})
        raise RuntimeError(f"stuck on the way from {begun} to {goal}: {self.tool('get_player')['position']}")

    def take(self, i):
        if not self.go(BESIDE[i]):
            return False
        for _ in range(60):  # (it still slides to a stop: looked at until the prompt is there)
            self.face(LANTERNS[i])
            self.hover(2)
            if self.over() is not None:
                return False
            if any(u["name"] == f"lantern-{i + 1}" and u["playing"]["shown"] for u in self.tool("get_uses")["points"]):
                break
        self.tool("use")
        self.hover(3)
        return True

    def win(self, tries=12):
        """Plays until the gate is behind the player, again whenever caught (the guards' rounds decide how often)."""
        for _ in range(tries):
            # (Those left: a loaded game has some already.)
            if all(self.take(i) for i in range(3) if self.tool("get_entity", {"id": self.id_of(f"Lantern {i + 1}")})["visible"]):
                gate = self.id_of("Gate")
                self.until("the gate opens", lambda: self.over() is not None or self.tool("get_entity", {"id": gate})["position"][1] < -2.1)
                self.go([0, 0, 23])
            self.until("the game ends", lambda: self.over() is not None)
            if self.over() == "win":
                return
            say("caught on the way")
            self.again()
        raise RuntimeError(f"caught {tries} times")

    def again(self):
        """Presses the screen's button; the game is begun anew."""
        self.tool("ui_click", {"screen": self.over(), "id": "again"})
        self.until("the game begins again", lambda: self.over() is None and self.tool("get_player")["playing"]
                   and math.dist(self.tool("get_player")["position"], [0, 0, 16]) < 1.5 and "Lanterns 0 of 3" in self.texts("hud"))

    def faults(self):
        bad = [x["text"] for x in self.tool("get_log", {"count": 200, "min_level": "error"})["lines"]]
        check(not bad, f"nothing went wrong: {bad}")

    def end(self):
        self.tool("quit_editor")
        code = self.process.wait(timeout=TIMEOUT)
        self.timer.cancel()
        check(code == 0, f"the program ended well: {code}")


def in_the_editor(game, out):
    game.tool("open_world", {"folder": "world"})
    # (A person is asked; where commands may load scripts, as here, the world's are loaded by one.)
    game.hover(3)
    check(game.tool("get_scripts")["loaded"] == "", "a world opened runs nothing by itself")
    game.tool("load_scripts", {"path": game.tool("get_game_rules")["scripts"]})
    game.until("the world's own scripts run", lambda: game.tool("get_scripts")["running"] == 1)
    gate, first = None, None
    game.tool("new_game")
    game.until("play begins at the player start", lambda: game.tool("get_player")["playing"] and "Lanterns 0 of 3" in game.texts("hud"))
    gate, first = game.id_of("Gate"), game.id_of("Lantern 1")

    # Caught: into a guard's arms, until the script says so.
    for _ in range(40):
        if game.over() is not None:
            break
        game.go(game.tool("get_people")["people"][0]["at"], near=0.9)
    check(game.over() == "lose" and "Caught" in game.texts("lose"), f"a guard catches the player: {game.over()}")
    say("caught, as meant")
    at = game.tool("get_player")["position"]
    game.tool("set_player_input", {"forward": 1})
    game.hover(20)
    check(math.dist(at, game.tool("get_player")["position"]) < 1e-6, "the game stands still behind the script's screen")
    game.again()

    # A game saved keeps what the script made of it: the values and the lantern taken.
    for _ in range(12):
        if game.take(0):
            break
        game.until("the game ends", lambda: game.over() is not None)
        game.again()
    check(game.tool("get_game_values")["values"]["taken"] == 1, "the script remembers the lantern")
    say("one lantern taken")
    game.tool("save_game", {"slot": "one"})
    game.until("the game is saved", lambda: not game.tool("get_save")["doing"])
    game.tool("new_game")
    game.until("a new game has all lanterns", lambda: game.tool("get_entity", {"id": first})["visible"] and game.tool("get_game_values")["values"] == {})
    game.tool("load_game", {"slot": "one"})
    game.until("the saved game is back", lambda: not game.tool("get_save")["doing"] and "Lanterns 1 of 3" in game.texts("hud"))
    check(not game.tool("get_entity", {"id": first})["visible"] and game.tool("get_game_values")["values"]["taken"] == 1, "the lantern stays taken")
    say("saved and loaded")
    game.win()
    say("won in the editor")
    check("You got out" in game.texts("win"), "the script's win screen stands")

    # After play the level is the level.
    game.tool("play", {"on": False})
    game.hover(2)
    check(game.tool("get_entity", {"id": gate})["position"] == [0, 2, 20] and game.tool("get_entity", {"id": first})["visible"], "the gate and the lantern are back")
    check(game.tool("get_world")["unsaved_cells"] == 0, "playing left nothing to save")
    made = game.tool("package_game", {"folder": out})
    check(made["game"]["name"] == "Three Lanterns" and made["game"]["scripts"] == "scripts/ThreeLanterns.dll", f"exported under the world's own name: {made}")
    for needed in ("assets/alarm.wav", "assets/guard.glb", "scripts/ThreeLanterns.dll", "managed/Giant.Scripting.dll", "dotnet/host/fxr"):
        check(os.path.exists(os.path.join(out, needed)), f"{needed} is in the export")
    say("exported")
    game.faults()
    game.end()
    return os.path.join(out, made["program"])


def as_a_player(game):
    game.until("the main menu stands", lambda: game.tool("get_menu")["menu"] == "main")
    check(game.tool("get_scripts")["running"] == 1, "the game's scripts run unasked")
    game.tool("ui_click", {"screen": "menu.main", "id": "new"})
    game.until("the game begins", lambda: game.tool("get_player")["playing"] and game.tool("get_menu")["menu"] == "none")
    game.win()
    game.faults()
    game.end()


def main():
    program, scripts, options = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3:]
    folder = tempfile.mkdtemp(prefix="giant_example_")
    games = []
    try:
        work = os.path.join(folder, "work")
        for part in ("world", "assets"):
            shutil.copytree(os.path.join(EXAMPLE, part), os.path.join(work, part), ignore=shutil.ignore_patterns("saves"))
        os.makedirs(os.path.join(work, "scripts"))
        for name in os.listdir(os.path.dirname(scripts)):
            if name.startswith("ThreeLanterns."):
                shutil.copy(os.path.join(os.path.dirname(scripts), name), os.path.join(work, "scripts"))
        out = os.path.join(folder, "Three Lanterns")
        games.append(Game(program, ["--allow-scripts-by-command", *options], work))
        made = in_the_editor(games[0], out)
        shutil.rmtree(work)
        # (A .NET it must not need is not named to it; its own goes before one installed anyway.)
        env = {**os.environ, "DOTNET_ROOT": os.path.join(folder, "nowhere")}
        elsewhere = os.path.join(folder, "elsewhere")
        os.makedirs(elsewhere)
        games.append(Game(made, [*options, "--player-settings", "mine.json"], elsewhere, env))
        as_a_player(games[1])
    finally:
        for game in games:
            game.timer.cancel()
            if game.process.poll() is None:
                game.process.kill()
                game.process.wait()
        shutil.rmtree(folder, ignore_errors=True)
    print("the example game: played in the editor, exported and played to its end")
    return 0


if __name__ == "__main__":
    sys.exit(main())
