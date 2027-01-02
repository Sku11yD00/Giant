#!/usr/bin/env python3
"""What surfaces mirror of the voxel world, by cones that end once mostly filled and by whole ones (`quick_reflections`),
to look at and to time. Fails only on an error in the log or a view that never settled.

    python reflection_probe.py giant_editor.exe [width height] [editor options...]

Rows of balls from smooth to matt, pale, dark and metal, on a floor of each kind, and the gates' person close up:
by day, in the rain, in a room lit through a door, at night by a lamp, against a low sun and under clouds. At each: shading's time both ways (in
turns, four times) and both pictures, screenshots/reflect_<place>_<quick or whole>.png next to the editor.
REFLECT_SETTING=stored_reflections compares those on (quick) and off (whole) instead. REFLECT_PLACES: only those views, by
name with commas between (and `broken`: a wall blown out beside a shiny floor).
"""
import math
import os
import sys
import tempfile

from gate_common import Editor
from gate_person import write_person
from glass_probe import GROUND, cube, fresh
from n2_gate import set_resolution, settle

SETTING = os.environ.get("REFLECT_SETTING", "quick_reflections")  # what is turned on and off (or stored_reflections)
ROUGH = (0.1, 0.25, 0.35, 0.45, 0.5, 0.55)
LOOKS = (("pale", [0.7, 0.66, 0.6], 0.0), ("dark", [0.04, 0.04, 0.05], 0.0), ("metal", [0.7, 0.68, 0.65], 1.0))
# (not through the panels: the view is the whole window behind them, its middle clear)


def stand(tool, whole, at_x, feet, skin=(0.78, 0.57, 0.46)):
    """A set of balls and a person about x `at_x`, a lit red wall at one side to be mirrored."""
    for k, (name, color, metal) in enumerate(LOOKS):
        for i, rough in enumerate(ROUGH):
            tool("create_entity", {"name": f"{name} {rough}", "shape": "sphere", "body": "none", "base_color": color,
                                   "roughness": rough, "metallic": metal, "scale": [0.36, 0.36, 0.36],
                                   "position": [at_x - 1.0 + 0.4 * i, feet + 0.2 + 0.42 * k, -0.5 * k]})
    tool("create_entities", {"entities": [cube("red wall", (at_x - 2.0, feet + 1.0, -0.5), (0.1, 2.0, 2.5), [0.8, 0.08, 0.05], 0.9),
                                          cube("blue wall", (at_x + 2.3, feet + 1.0, -0.5), (0.1, 2.0, 2.5), [0.08, 0.15, 0.8], 0.9)]})
    looks = {"skin": {"base_color": list(skin), "roughness": 0.5, "skin": {"scatter": 0.012}},
             "clothes": {"base_color": [0.1, 0.12, 0.3], "roughness": 0.5},
             "eye": {"base_color": [0.9, 0.9, 0.88], "roughness": 0.1, "eye": {"iris_radius": 0.3, "iris_color": [0.1, 0.3, 0.5]}}}
    first = tool("import_mesh", {"path": whole})["parts"][0]["name"]
    own = looks.pop(first)
    tool("create_entity", {"name": "Person", "shape": "mesh", "mesh": whole, "position": [at_x + 1.7, feet, 0.2], "body": "none",
                           **own, "parts": looks})


def broken_wall(editor, tool, feet):
    """A brick wall at the end of a bare shiny floor is blown out while few bricks are lit a frame: what is gone of it
    must be gone from the floor in the same picture. Both ways of the same moment (the game paused), at five moments."""
    tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0})
    tool("set_time", {"on": True, "hours": 10.0, "day": 172, "latitude": 40})
    tool("create_entity", cube("floor", (100.0, feet - 0.05, 0.0), (14.0, 0.1, 14.0), [0.7, 0.7, 0.72], 0.3, "stone", metallic=1.0))
    wall = tool("create_entity", cube("wall", (100.0, feet + 1.25, -2.5), (5.0, 2.5, 0.3), [0.75, 0.2, 0.1], 0.9, "brick", body="fixed"))["id"]
    tool("make_breakable", {"ids": [wall], "surface": "brick"})
    tool("set_camera", {"position": [100.0, feet + 1.6, 4.5], "look_at": [100.0, feet + 0.1, -0.8]})
    editor.hover(120)
    settle(editor, 2000)
    tool("set_render_settings", {"auto_exposure": False, "gi_bricks_per_frame": 32})

    def both(moment):
        # (again: what only time changed. REFLECT_TURNED=1: off, on, off instead, to hold against a run the other way)
        turned = os.environ.get("REFLECT_TURNED", "") == "1"
        for quick, name in ((not turned, "first"), (turned, "second"), (not turned, "third")):
            tool("set_render_settings", {SETTING: quick})
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"reflect_broken_{moment}_{name}"})
    both("0_before")
    tool("simulate", {"on": True})
    hit = tool("impact", {"point": [100.0, feet + 1.2, -2.3], "radius": 1.4, "impulse": 6.0e4})
    print(f"reflection_probe: broken: {str(hit)[:200]}", flush=True)
    for moment, frames in (("1_at_once", 3), ("1b_next", 1), ("1c_next", 1), ("1d_next", 1), ("2_soon", 5), ("3_later", 12), ("4_falling", 40), ("5_lying", 300)):
        editor.hover(frames)
        tool("pause_game", {"on": True})
        editor.hover(1)
        both(moment)
        tool("pause_game", {"on": False})
        last = editor.last_frame()
        print(f"reflection_probe: broken {moment}: {last['gi']['waiting']} bricks wait for their light, "
              f"{last['voxels']['pending']} to build", flush=True)
    tool("simulate", {"on": False})
    tool("set_render_settings", {SETTING: True, "auto_exposure": True, "gi_bricks_per_frame": 256})


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (3840, 2160)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    os.environ.setdefault("SDL_AUDIO_DRIVER", "dummy")
    editor = Editor(sys.argv[1], ["--no-vsync", *args], "reflection_probe", timeout=1800)
    tool = editor.tool
    faults = 0
    try:
        width, height = set_resolution(editor, *size)
        print(f"reflection_probe: {width}x{height} pixels, {tool('get_engine_info')['adapter']}", flush=True)
        with tempfile.TemporaryDirectory() as folder:
            whole = os.path.join(folder, "person.glb")
            write_person(whole)
            fresh(tool, 10.0)
            feet = GROUND + 0.1
            # Floors side by side: brushed metal, pale and matt, dark and matt, polished; then the room.
            floors = []
            for i, (color, rough) in enumerate((([0.6, 0.58, 0.55], 0.5), ([0.05, 0.05, 0.05], 0.5), ([0.3, 0.28, 0.26], 0.2))):
                floors.append(cube("floor", (20.0 * i, GROUND + 0.05, 0.0), (12.0, 0.1, 12.0), color, rough, "stone"))
            floors.append(cube("floor", (-20.0, GROUND + 0.05, 0.0), (12.0, 0.1, 12.0), [0.9, 0.9, 0.9], 0.5, "stone", metallic=1.0))
            x = 60.0
            pale = [0.75, 0.73, 0.7]
            floors += [cube("floor", (x, GROUND + 0.05, 0.0), (8.0, 0.1, 10.0), [0.5, 0.42, 0.33], 0.45, "wood"),
                       cube("roof", (x, GROUND + 3.2, 0.0), (8.4, 0.3, 10.4), pale, 0.9, "concrete"),
                       cube("left", (x - 4.1, GROUND + 1.6, 0.0), (0.3, 3.2, 10.4), pale, 0.5, "concrete"),
                       cube("right", (x + 4.1, GROUND + 1.6, 0.0), (0.3, 3.2, 10.4), pale, 0.5, "concrete"),
                       cube("back", (x, GROUND + 1.6, -5.1), (8.4, 3.2, 0.3), pale, 0.5, "concrete"),
                       cube("front left", (x - 2.4, GROUND + 1.6, 5.1), (3.6, 3.2, 0.3), pale, 0.9, "concrete"),
                       cube("front right", (x + 2.4, GROUND + 1.6, 5.1), (3.6, 3.2, 0.3), pale, 0.9, "concrete")]
            tool("create_entities", {"entities": floors})
            for i in range(-1, 4):
                stand(tool, whole, 20.0 * i, feet, (0.17, 0.09, 0.06) if i == 1 else (0.78, 0.57, 0.46))
            lamps = [tool("create_entity", {"name": "lamp", "shape": "sphere", "body": "none", "scale": [0.1, 0.1, 0.1],
                                            "position": [lamp_x, feet + 2.6, 2.0], "base_color": [1, 1, 1]})["id"] for lamp_x in (0.0, 60.0)]

            def eye(at_x, close=False):
                if close:
                    return [at_x + 1.7, feet + 1.68, 0.75], [at_x + 1.7, feet + 1.64, 0.2]
                return [at_x, feet + 1.5, 2.9], [at_x + 0.2, feet + 0.6, -0.3]

            views = [("day_pale", eye(0.0), None), ("day_dark", eye(20.0), None), ("day_polished", eye(40.0), None), ("day_metal", eye(-20.0), None),
                     ("day_face", eye(0.0, True), None), ("day_dark_face", eye(20.0, True), None), ("room", eye(60.0), None), ("room_face", eye(60.0, True), None),
                     ("rain_pale", eye(0.0), "rain"), ("rain_face", eye(0.0, True), "rain"),
                     ("night_pale", eye(0.0), "night"), ("night_face", eye(0.0, True), "night"), ("night_room", eye(60.0), "night"), ("night_room_face", eye(60.0, True), "night"),
                     ("low_sun_face", eye(0.0, True), "low sun"), ("overcast_face", eye(0.0, True), "overcast")]
            views.append(("snow_pale", eye(0.0), "snow"))
            views.append(("snow_polished", eye(40.0), "snow"))
            only = [v for v in os.environ.get("REFLECT_PLACES", "").split(",") if v]
            if only:
                views = [v for v in views if v[0] in only]
            now = None
            for name, (at, look), state in views:
                if state != now:
                    now = state
                    if state == "rain":
                        tool("set_weather", {"preset": "rain", "changes": 0, "wetness": 1})
                    elif state == "low sun": # (the lamps out, behind the head, about half an hour before it sets)
                        for lamp in lamps:
                            tool("set_entity", {"id": lamp, "lamp": {"on": False}})
                        tool("set_time", {"on": False})
                        tool("set_lighting", {"sun_elevation_degrees": 8.0, "sun_azimuth_degrees": 0.0})
                    elif state == "snow": # (lies already, by day)
                        for lamp in lamps:
                            tool("set_entity", {"id": lamp, "lamp": {"on": False}})
                        tool("set_time", {"on": True, "hours": 11.0, "day": 20, "latitude": 40})
                        tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0, "snow_cover": 0.9})
                    elif state == "overcast":
                        tool("set_lighting", {"sun_elevation_degrees": 50.0})
                        tool("set_weather", {"preset": "overcast", "changes": 0, "wetness": 0})
                    elif state == "night":
                        tool("set_weather", {"preset": "clear", "changes": 0, "wetness": 0})
                        tool("set_time", {"on": True, "hours": 23.0, "day": 172, "latitude": 40})
                        for lamp in lamps:
                            tool("set_entity", {"id": lamp, "lamp": {"on": True, "color": [1.0, 0.8, 0.55], "intensity": 60.0, "range": 12.0}})
                    editor.hover(int(os.environ.get("REFLECT_WAIT", "600")))
                tool("set_camera", {"position": at, "look_at": look})
                _, settled = settle(editor, 2000)
                faults += not settled
                editor.hover(150)

                def mid(values):
                    return sorted(values)[len(values) // 2]
                times = {True: [], False: []}
                lighting = []
                for turn in range(4):
                    for quick in ((True, False) if turn % 2 == 0 else (False, True)):
                        tool("set_render_settings", {SETTING: quick})
                        editor.hover(20)
                        seen = [editor.gpu_passes(30) for _ in range(3)]
                        times[quick].append(mid([s.get("shading", 0.0) for s in seen]))
                        lighting.append(mid([s.get("gi", 0.0) for s in seen]))
                print(f"reflection_probe: {name}: settled {settled}; shading quick {mid(times[True]):.3f}, whole {mid(times[False]):.3f} "
                      f"({', '.join(f'{v:.3f}' for v in times[True])} / {', '.join(f'{v:.3f}' for v in times[False])}); light update {mid(lighting):.3f}", flush=True)
                for quick in (True, False):
                    tool("set_render_settings", {SETTING: quick, "auto_exposure": False})
                    editor.hover(30)
                    tool("capture_screenshot", {"max_width": 3840, "file_name": f"reflect_{name}_{'quick' if quick else 'whole'}"})
                tool("set_render_settings", {SETTING: True, "auto_exposure": True})
                if name in ("day_face", "room_face"):
                    # Slowly round the head: where the trace fades out must not be a line that crosses the cheek.
                    for step in range(5):
                        turn = math.radians(-50.0 + 25.0 * step)
                        tool("set_camera", {"position": [look[0] + 0.6 * math.sin(turn), at[1], look[2] + 0.6 * math.cos(turn)], "look_at": look})
                        editor.hover(30)
                        tool("capture_screenshot", {"max_width": 3840, "file_name": f"reflect_{name}_turn{step}"})
            if not only or "broken" in only:
                broken_wall(editor, tool, feet)
            for line in tool("get_log", {"min_level": "warning", "count": 500}).get("lines", [])[-20:]:
                print(f"reflection_probe: log {line}")
            faults += len(tool("get_log", {"min_level": "error", "count": 500}).get("lines", []))
        print(f"reflection_probe: done, {faults} faults", flush=True)
    finally:
        editor.close()
    return 1 if faults else 0


if __name__ == "__main__":
    sys.exit(main())
