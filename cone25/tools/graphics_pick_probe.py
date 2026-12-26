#!/usr/bin/env python3
"""The graphics a packaged game picks for this PC, and its frame check, on a real GPU: what is
found of the PC and picked; the GPU's time at each level, full screen; the frames of a level
change; the check quiet while the rate is held; a level lowered when the GPU cannot hold it.
Run it from a tools folder of the same commit. Silent.

Usage: graphics_pick_probe.py <giant_editor> [short]
"""
import json, math, os, shutil, sys, tempfile, time

import game_gate as gg
from gate_common import Editor

SHORT = "short" in sys.argv[2:]  # a dry run without a GPU
OPTIONS = ["--backend", "null", "--hidden"] if SHORT else []
problems = []


def say(*what):
    print("pick:", *what, flush=True)


def hold(game, seconds):
    """Frames for `seconds`: (frame times, GPU times)."""
    seconds = min(seconds, 1.0) if SHORT else seconds
    recorded = game.begin_frames()
    times, gpu, end = [], [], time.monotonic() + seconds
    while time.monotonic() < end:
        game.hover(30)
        times, recorded = game.read_frames(times, recorded)
        gpu.append(game.tool("get_engine_info").get("gpu", {}).get("frame_ms", 0.0))
    return times, gpu


def mid(v):
    return sorted(v)[len(v) // 2] if v else 0.0


def told(name, times, gpu):
    if times:
        say(f"{name}: gpu median {mid(gpu):.2f} worst seen {max(gpu):.2f} ms; frames median {mid(times):.2f}, "
            f"99% {sorted(times)[int(len(times) * 0.99)]:.2f}, worst {max(times):.2f} ms ({len(times)})")


def level(g):
    return f"{g['level']} (auto {g['auto']}, recommended {g['recommended']}, checked {g['checked']}, lowered {g['lowered']})"


def to_front(pid, move=True):
    """The game's window in front (the check watches no window behind another's). True: it is."""
    if os.name != "nt":
        return True
    import ctypes
    from ctypes import wintypes
    user = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(window, _):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid and user.IsWindowVisible(window):
            found.append(window)
        return True

    user.EnumWindows(each, 0)
    for window in found if move else []:
        user.keybd_event(0x12, 0, 0, 0)  # (Alt held: Windows lets the caller change the front window)
        user.SetForegroundWindow(window)
        user.keybd_event(0x12, 0, 2, 0)
    time.sleep(0.5)
    front = wintypes.DWORD()
    user.GetWindowThreadProcessId(user.GetForegroundWindow(), ctypes.byref(front))
    return front.value == pid


def main():
    folder = tempfile.mkdtemp(prefix="giant_pick_")
    game = editor = None
    try:
        work = os.path.join(folder, "work")
        os.makedirs(work)
        editor = Editor(os.path.abspath(sys.argv[1]), OPTIONS, "pick", timeout=900, cwd=work)
        gg.build_valley(editor.tool)
        editor.tool("set_weather", {"preset": "fair"})
        ground = editor.tool("get_terrain", {"points": [list(gg.GAME_START)]})["heights"][0]
        editor.tool("set_player_start", {"position": [gg.GAME_START[0], ground + 2.0, gg.GAME_START[1]],
                                         "yaw": gg.heading([gg.GAME_START[0], 0.0, gg.GAME_START[1]], gg.TOWN)})
        editor.tool("save_world", {"folder": "valley"})
        out = os.path.join(folder, "game")
        made = editor.tool("package_game", {"folder": out, "name": "Valley"})
        editor.close()
        editor = None

        kept = os.path.join(folder, "settings.json")
        game = Editor(os.path.join(out, made["program"]), [*OPTIONS, "--player-settings", kept], "pick", timeout=1100, cwd=folder)
        tool = game.tool
        first = tool("get_graphics")
        say("found:", json.dumps(first["hardware"]))
        say("picked:", level(first), "score", first["gpu_score"], "matched", first.get("gpu_matched"), "why", first["why"])
        tool("set_game_settings", {"fullscreen": True})
        game.hover(120)
        say("in front:", to_front(game.process.pid))
        window = tool("get_engine_info")["window"]
        say("window:", json.dumps(window))
        gg.begun(game, lambda: tool("ui_click", {"screen": "menu.main", "id": "new"})["event"] is not None, game.begin_frames())
        say("playing")
        hold(game, 8)

        # Each level, stood still at the start; and the frames of the change to it.
        for name in ("ultra", "high", "medium", "low", "ultra"):
            recorded = game.begin_frames()
            tool("set_graphics", {"level": name})
            game.hover(60)
            times, _ = game.read_frames([], recorded)
            if times:
                say(f"change to {name}: worst frame {max(times):.2f} ms, median {mid(times):.2f}")
            hold(game, 3)
            told(name, *hold(game, 5))

        # Auto, the rate held: nothing lowered.
        say("in front:", to_front(game.process.pid))
        tool("set_graphics", {"level": "auto"})
        picked = tool("get_graphics")
        told("auto, 45 s", *hold(game, 45))
        now = tool("get_graphics")
        say("auto after 45 s held:", level(now))
        if now["level"] != picked["level"]:
            problems.append("lowered although the rate was held")

        # Auto, drawn at four times the pixels and more: over a frame's time, so lowered with the next menu.
        tool("set_render_settings", {"supersampling": 2.0, "multisampling_samples": 8, "multisampling_surfaces": 4})
        times, gpu = hold(game, 45)
        say("in front still:", to_front(game.process.pid, move=False))
        told("overloaded, 45 s", times, gpu)
        now = tool("get_graphics")
        say("still in play:", level(now))
        if now["level"] != picked["level"]:
            problems.append("lowered in the midst of play before 2 minutes")
        tool("open_menu", {"menu": "pause"})
        game.hover(10)
        now = tool("get_graphics")
        say("in the menu:", level(now))
        heavy = mid(times) > 17.3 and mid(gpu) > 0.85 * mid(times)
        if not SHORT and heavy != (now["level"] != picked["level"]):
            problems.append(f"overloaded was {heavy} but the level went from {picked['level']} to {now['level']}")
        if not heavy:
            say("note: this GPU held even that; lowering was not seen")
        tool("open_menu", {"menu": "graphics"})
        game.hover(30)
        tool("quit_editor")
        game.process.wait(timeout=60)
        game.timer.cancel()
        game = None
        with open(kept, encoding="utf-8") as f:
            say("kept:", json.dumps(json.load(f).get("graphics")))
    finally:
        for run in (editor, game):
            if run is not None:
                run.kill()
        time.sleep(1)
        shutil.rmtree(folder, ignore_errors=True)
    for p in problems:
        say("PROBLEM:", p)
    say("done,", len(problems), "problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
