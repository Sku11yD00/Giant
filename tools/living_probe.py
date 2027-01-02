#!/usr/bin/env python3
"""Living buildings to look at and to time: not a gate (it fails nothing, but says what looks or goes wrong).

    python living_probe.py giant_editor.exe [--small] [--quick] [editor options, as --backend null --hidden]

At 3840 x 2160 (or 1920 x 1080 with --small), with the commands the viewport's squares and the card run:
  1. a street of living houses of every roof, one picked (its outline and squares), one turned
  2. drags: a side pushed out and in, storeys up and down and a move, one change a frame, each in place of the one
     before, the frames timed: in the street, and of a big block
  3. looks: another roof, all dressed as one, a wing pulled out, a copy with a seed of its own
     tiled roofs: a ridge that hangs, corners raised with the brush, a stroke of it timed, one seen from near
  4. weather and dirt on them: rain, snow lying, left empty for years (then a storey added to one), night
  5. a blast at one while simulating, reshaped while broken, then put back
It prints what each step returned and the frame times, and saves pictures as screenshots/building_<n>_<name>.png.
"""
import sys

from building_probe import QUICK, Probe
from gate_common import Editor, describe, frame_stats, worst_frame
from n2_gate import ALL_ON, set_resolution


def rectangle(x, z, w, d):
    return [[x, 0, z], [x, 0, z + d], [x + w, 0, z + d], [x + w, 0, z]]


def drag(probe, name, building, steps):
    """`steps` of set_building, one a frame, each from what it was before the first (undone), as the viewport does."""
    editor = probe.editor
    recorded = editor.begin_frames()
    times = []
    made = False
    for args in steps:
        if made:
            probe.tool("undo")
        made = bool(args)
        if args:
            probe.tool("set_building", {"building": building, **args})
        editor.hover(2)
        times, recorded = editor.read_frames(times, recorded)
    editor.end_frames(times)
    probe.say(f"drag {name}: {len(steps)} steps: {describe(frame_stats(times))}")
    worst = worst_frame(editor.slow, editor.typicals)
    if worst:
        probe.say(f"  {worst}")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options = [a for a in sys.argv[2:] if a not in ("--small", "--quick")]
    size = (1920, 1080) if "--small" in sys.argv else (3840, 2160)
    editor = Editor(sys.argv[1], options, "living_probe", timeout=1500)
    probe = Probe(editor)
    tool, run, say = probe.tool, probe.run, probe.say
    try:
        info = tool("get_engine_info")
        say(f"{info['adapter']} ({info['backend']}), version {info.get('version', '?')}")
        width, height = set_resolution(editor, *size)
        say(f"{width}x{height} pixels")
        tool("new_scene")
        tool("create_terrain", {"from": [-256.0, -256.0], "to": [255.0, 255.0], "height": 0.0})
        tool("set_terrain_material", {"base_color": [0.3, 0.32, 0.25], "roughness": 0.9})
        tool("set_render_settings", ALL_ON)
        run("make_grey_box_set", {})

        # 1. A street.
        roofs = ("gable", "hip", "flat", "auto")
        for i in range(8 if QUICK else 24):
            run("add_building", {"set": "grey box", "name": f"house {i}", "points": rectangle((i % 8) * 24.0 - 90.0, (i // 8) * 28.0 - 30.0, 12.0 + 4.0 * (i % 2), 12.0),
                                 "storeys": 2 + i % 3, "roof": roofs[i % 4], "windows": 2})
        run("add_building", {"set": "grey box", "name": "corner", "points": [[-40, 0, -70], [-40, 0, -46], [-28, 0, -46], [-28, 0, -58], [-12, 0, -58], [-12, 0, -70]],
                             "storeys": 3, "roof": "flat"})
        run("set_building", {"building": "corner", "yaw": 20})
        for b in tool("get_buildings")["buildings"]:
            if b["pieces"] == 0:
                probe.bad(f"{b['name']} has no pieces")
        street = ([-60.0, 14.0, -62.0], [-20.0, 3.0, -24.0])
        probe.look("living_street", *street)
        probe.look("living_corner_picked", [-60.0, 12.0, -84.0], [-26.0, 4.0, -58.0])

        # 2. Drags.
        drag(probe, "a side", "house 1", [{"push": {"side": 1, "by": 4.0 * k}} if k else {} for k in (1, 2, 3, 4, 3, 2, 1, 0, -1, 0, 1, 2)])
        drag(probe, "storeys", "house 2", [{"storeys": k} for k in (5, 6, 7, 8, 9, 10, 8, 6, 4, 2, 1, 4)])
        at = next(b for b in tool("get_buildings")["buildings"] if b["name"] == "house 3")["position"]
        drag(probe, "the whole", "house 3", [{"position": [at[0], at[1], at[2] - k]} for k in range(1, 13)])
        run("add_building", {"set": "grey box", "name": "block", "points": rectangle(60, -200, 80, 60), "storeys": 10, "roof": "flat", "stairs": True})
        drag(probe, "a big block's side", "block", [{"push": {"side": 1, "by": 4.0 * k}} for k in (1, 2, 3, 2, 1, 2)])
        probe.look("living_block", [30.0, 40.0, -240.0], [100.0, 12.0, -170.0])

        # 3. Looks.
        run("set_building", {"building": "house 0", "push": {"side": 0, "by": 8.0, "wing": True}})
        run("duplicate_building", {"building": "corner", "offset": [0, 0, -40]})
        run("copy_building_look", {"from": "house 1", "to": [f"house {i}" for i in range(2, 8)]})
        probe.look("living_dressed_alike", *street)
        run("undo", {})
        probe.look("living_wing", [-120.0, 12.0, -50.0], [-84.0, 3.0, -24.0])

        # Roofs that hang and are sculpted: strokes as the viewport's brush makes them, each in place of the one before.
        houses = {b["name"]: b for b in tool("get_buildings")["buildings"]}
        for name, sag in (("house 3", 0.5), ("house 1", 0.4), ("house 4", 0.8)):
            at = houses[name]["position"]
            corner = [at[0], at[1] + 8.0, at[2]]
            run("set_building", {"building": name, "sag": sag, "sculpt": [{"at": corner, "radius": 4.0, "by": 0.6}]})
        at = houses["house 5"]["position"]
        drag(probe, "a grab at a roof's corner", "house 5", [{"sculpt": [{"at": [at[0], at[1] + 8.0, at[2]], "radius": 4.0, "by": 0.05 * k}]} for k in range(1, 25)])
        probe.look("living_sagging", *street)
        at = houses["house 3"]["position"]
        probe.look("living_sagging_near", [at[0] - 9.0, at[1] + 11.0, at[2] - 9.0], [at[0] + 5.0, at[1] + 7.0, at[2] + 5.0])
        at = houses["house 1"]["position"]
        probe.look("living_sculpted_hip", [at[0] - 7.0, at[1] + 14.0, at[2] - 9.0], [at[0] + 6.0, at[1] + 9.0, at[2] + 5.0])
        probe.look("living_eaves_below", [at[0] - 4.0, at[1] + 1.7, at[2] - 6.0], [at[0] + 2.0, at[1] + 9.0, at[2] + 1.0])
        kits = len(tool("list_kits").get("kits", []))
        say(f"{kits} kits in the scene")

        # 4. Weather, dirt, night.
        run("set_weather", {"preset": "rain", "wetness": 1.0})
        probe.look("living_rain", *street)
        run("set_weather", {"preset": "snow", "temperature": -6, "snow_cover": 1.0})
        probe.look("living_snow", *street)
        probe.look("living_snow_corner", [-60.0, 16.0, -84.0], [-26.0, 6.0, -58.0])
        run("set_building", {"building": "house 1", "storeys": 4})
        probe.look("living_snow_raised", *street)
        run("set_weather", {"preset": "clear", "snow_cover": 0.0, "wetness": 0.0})
        picked = run("duplicate_building", {"building": "house 0", "name": "empty one", "offset": [0, 0, 60], "same": True})
        if picked:
            run("set_building_abandoned", {"id": picked["id"], "abandoned": 1.0})
            run("set_building", {"building": "empty one", "storeys": 3})
            probe.look("living_abandoned", [-112.0, 8.0, 10.0], [-84.0, 3.0, 34.0])

        # 5. A blast.
        tool("set_camera", {"position": street[0], "look_at": street[1]})
        run("simulate", {"on": True})
        run("explode", {"position": [-58.0, 1.5, -24.0], "kilograms": 40.0})
        at = houses["house 3"]["position"]
        run("explode", {"position": [at[0] + 4.0, at[1] + 8.5, at[2] + 3.0], "kilograms": 3.0})
        editor.hover(20 if QUICK else 240)
        probe.look("living_blast", *street, frames=300)
        probe.look("living_roof_struck", [at[0] - 9.0, at[1] + 11.0, at[2] - 9.0], [at[0] + 5.0, at[1] + 7.0, at[2] + 5.0], frames=300)
        after = run("simulate", {"on": True})
        if after is not None and after.get("broken_kits", 0) == 0:
            probe.bad("the blast broke nothing")
        run("set_building", {"building": "house 1", "storeys": 2})
        probe.look("living_reshaped_broken", *street, frames=300)
        run("simulate", {"on": False})
        probe.look("living_put_back", *street, frames=300)
        cards = run("list_details_cards", {"id": picked["id"]}) if picked else None
        if cards is not None and "Living building" not in str(cards):
            probe.bad("no Living building card")
        log = tool("get_log")
        for entry in [e for e in log.get("entries", []) if e.get("level") in ("warning", "error")][-15:]:
            say(f"log {entry.get('level')}: {entry.get('text')}")
        say(f"{len(probe.wrong)} things look wrong" + ("" if not probe.wrong else ": " + "; ".join(probe.wrong)))
    finally:
        editor.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
