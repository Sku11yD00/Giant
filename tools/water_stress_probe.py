#!/usr/bin/env python3
"""All the water at once, on a real card: what each part costs, and the worst frame of everything that happens to it.

    python3 tools/water_stress_probe.py <giant_editor> [--muted]

A sea with tides round hills, a river, a lake with fish and pads, a pond; then, one by one: each setting off and on
(the GPU's frame and water time, by turns, medians), and each event (water placed, moved, taken back, a heavy splash,
fifty crates, a dive, a giant wave, storm, frost, night, play) with its worst frame, and what that frame spent its time
on. WSP_ONLY="costs events" picks; WSP_QUICK=0.1 shortens the waits (a run without a card). Pictures are not its job.
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

ONLY = os.environ.get("WSP_ONLY", "costs events").split()
QUICK = float(os.environ.get("WSP_QUICK", "1"))


def middle(values):
    return sorted(values)[len(values) // 2] if values else 0.0


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "water_stress", timeout=1800)
    tool = editor.tool
    failures = []

    def say(line):
        print("water_stress: " + line, flush=True)

    def hover(frames):
        editor.hover(max(1, round(frames * min(1.0, 3.0 * QUICK))))

    def wait(seconds):
        end = time.monotonic() + seconds * QUICK
        hover(3)
        while time.monotonic() < end:
            hover(3)

    def look(eye, at):
        tool("set_camera", {"position": eye, "look_at": at})

    def newest(count):
        count = max(1, round(count * min(1.0, 3.0 * QUICK)))
        return tool("get_profiler", {"frames": count, "over_ms": 0.2})["frames"]

    def timed(frames=24):
        """The GPU's whole frame and its water passes: medians."""
        hover(frames)
        got = newest(frames)
        return middle([f["gpu_ms"] for f in got]), middle([sum(g["ms"] for g in f["gpu"] if "water" in g["name"].lower()) for f in got]), middle([f["cpu_ms"] for f in got])

    tool("new_scene")
    tool("create_terrain", {"from": [-512, -512], "to": [500, 500], "hills": {"amplitude": 16.0, "size": 260.0}})
    tool("set_weather", {"preset": "fair"})
    tool("set_time", {"on": True, "hours": 14.0, "speed": 0})
    sea = tool("place_water", {"name": "sea", "preset": "open_ocean", "x": 0.0, "z": 0.0})["level"]
    try:
        tool("set_water", {"name": "sea", "tide": 2.0})
        tides = True
    except RuntimeError as error:  # (an older editor: the rest is measured all the same)
        tides = False
        say(f"no tides: {error}")
    lake = tool("place_water", {"name": "lake", "preset": "mountain_lake", "x": 60.0, "z": 40.0})["level"]
    tool("set_water", {"name": "lake", "lilies": 0.6, "fish": 1.0, "plankton": 0.5})
    tool("place_water", {"name": "river", "preset": "wide_river", "x": -120.0, "z": -60.0})
    tool("place_water", {"name": "pond", "preset": "calm_pond", "x": -60.0, "z": 150.0})
    wait(8.0)
    views = {"lake": ([60.0, lake + 2.5, 62.0], [60.0, lake, 30.0]), "above": ([0.0, 90.0, 220.0], [0.0, 0.0, 0.0]),
             "shore": ([300.0, sea + 4.0, 300.0], [0.0, sea, 0.0]), "under": ([60.0, lake - 1.0, 40.0], [75.0, lake - 1.4, 30.0])}

    def costs():
        switches = [("render " + n, "set_render_settings", {n: False}, {n: True}) for n in ("water_wakes", "water_foam_pictures", "water_shafts", "water_specks")]
        switches += [("lake " + n, "set_water", {"name": "lake", n: 0.0}, {"name": "lake", n: full}) for n, full in (("lilies", 0.6), ("fish", 1.0), ("plankton", 0.5), ("litter", 0.3))]
        switches += [("sea tide", "set_water", {"name": "sea", "tide": 0.0}, {"name": "sea", "tide": 2.0})] if tides else []
        switches += [("all water", "set_render_settings", {"water": False}, {"water": True})]
        for view, (eye, at) in views.items():
            look(eye, at)
            wait(2.0)
            whole, water, cpu = timed(60)
            say(f"{view}: gpu {whole:.2f} ms, of it water {water:.2f}; cpu {cpu:.2f}")
            for name, command, off, on in switches:
                with_it, without = [], []
                for _ in range(3):
                    for args, into in ((off, without), (on, with_it)):
                        if command == "set_render_settings" and isinstance(list(args.values())[0], bool) and list(args)[0] in ("water_shafts", "water_specks"):
                            args = {list(args)[0]: 1.0 if args[list(args)[0]] else 0.0}
                        tool(command, args)
                        hover(8)
                        into.append(timed(12))
                gpu, cpu = middle([v[0] for v in with_it]) - middle([v[0] for v in without]), middle([v[2] for v in with_it]) - middle([v[2] for v in without])
                if abs(gpu) >= 0.05 or abs(cpu) >= 0.05:
                    say(f"  {view}, {name}: gpu {gpu:+.2f} ms, cpu {cpu:+.2f}")

    def events():
        look(*views["lake"])
        wait(2.0)
        tool("simulate", {"on": True})
        wait(2.0)
        step = {"n": 0}

        def crates(count, height):
            step["n"] += 1
            tool("create_entities", {"entities": [{"shape": "cube", "name": f"c{step['n']}_{k}", "position": [56.0 + k % 8, lake + height + k // 8 * 1.5, 36.0 + k % 5],
                                                   "scale": [0.6, 0.6, 0.6], "body": "dynamic", "mass": 80.0} for k in range(count)]})

        todo = [("nothing", lambda: None), ("one heavy splash", lambda: crates(1, 12.0)), ("fifty crates fall in", lambda: crates(50, 6.0)),
                ("the camera dives", lambda: look(*views["under"])), ("and comes up", lambda: look(*views["lake"])),
                ("a giant wave set out", lambda: (look([40.0, sea + 12.0, 420.0], [0.0, sea, 480.0]), tool("place_giant_wave", {"name": "wave", "position": [0.0, sea, 470.0], "height": 12.0}))),
                ("storm", lambda: tool("set_weather", {"preset": "storm", "over_seconds": 1.0})), ("arctic frost", lambda: tool("set_weather", {"preset": "blizzard", "over_seconds": 1.0})),
                ("fair again", lambda: tool("set_weather", {"preset": "fair", "over_seconds": 1.0})), ("night", lambda: tool("set_time", {"on": True, "hours": 0.5, "speed": 0})),
                ("day", lambda: tool("set_time", {"on": True, "hours": 14.0, "speed": 0})), ("high tide", lambda: tool("set_water", {"name": "sea", "tide": 4.0})),
                ("simulating ends", lambda: tool("simulate", {"on": False})),
                ("a lake placed", lambda: tool("place_water", {"name": "new", "preset": "mountain_lake", "x": 200.0, "z": -150.0})),
                ("it is moved", lambda: tool("edit_water_points", {"name": "new", "op": "shift", "x": 6.0, "z": 0.0})),
                ("undo", lambda: tool("undo")), ("a river placed", lambda: tool("place_water", {"name": "brook", "preset": "mountain_brook", "x": 150.0, "z": 120.0})),
                ("the brook removed", lambda: tool("remove_water", {"name": "brook"})), ("a jump across the land", lambda: look(*views["shore"])),
                ("and up", lambda: look(*views["above"]))]
        for name, act in todo:
            hover(20)
            before = tool("get_profiler", {})["recorded"]
            try:
                act()
            except Exception as error:  # noqa: BLE001
                failures.append(f"{name}: {error}")
                continue
            end = time.monotonic() + (4.0 if "wave" in name or "crates" in name else 2.0) * QUICK
            seen = {}
            while True:
                hover(60)
                for f in newest(100):
                    if f["index"] >= before and not f["window"]:
                        seen[f["index"]] = f
                if time.monotonic() >= end:
                    break
            took = list(seen.values())
            worst = max(took, key=lambda f: f["ms"])
            usual = middle([f["ms"] for f in took])
            over = [f for f in took if f["ms"] > 1.5 * usual + 2.0]
            say(f"{name}: middle {usual:.1f} ms, worst {worst['ms']:.1f} (cpu {worst['cpu_ms']:.1f}, gpu {worst['gpu_ms']:.1f}), {len(over)} of {len(took)} frames over the line; the worst one's: " +
                ", ".join(f"{p['name']} {p['ms']:.1f}" for p in worst["phases"][:4]) + " | gpu " + ", ".join(f"{p['name']} {p['ms']:.1f}" for p in worst["gpu"][:3]) +
                (f" | made {worst['device']['created']} device objects" if worst["device"]["created"] else ""))

    for name, run in (("costs", costs), ("events", events)):
        if name in ONLY:
            begun = time.monotonic()
            run()
            say(f"{name}: {time.monotonic() - begun:.0f} s")
    log = json.dumps(tool("get_log", {}))
    bad = [line for line in log.split("\\n") if "error" in line.lower()]
    say(f"errors: {failures + bad[:5]}")
    say("done")
    editor.close()
    return 1 if failures or bad else 0


if __name__ == "__main__":
    sys.exit(main())
