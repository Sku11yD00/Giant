#!/usr/bin/env python3
"""Where the valley's GPU time goes: the valley gate's valley, three views, every feature on and then one off
at a time, GPU time by pass (medians of 40 frames). Put it next to valley_gate.py in the editor's folder:
    python valley_probe.py giant_editor.exe [width height]
Writes valley_probe.txt and pictures valley_probe_<view>.png in screenshots/."""
import os
import statistics
import sys
import tempfile

from gate_common import Editor
from n2_gate import ALL_ON, set_resolution, settle
from valley_gate import build_valley, centre, flight_path, wait_scatter, smoothstep

TOGGLES = [
    ("multisampling", {"multisampling": False}),
    ("gi", {"gi": False}),
    ("reflections", {"reflections": False}),
    ("screen reflections", {"screen_space_reflections": False}),
    ("glossy", {"glossy_reflections": False}),
    ("sun shadows", {"shadows": False}),
    ("shadow softness 0", {"shadow_softness": 0.0}),
    ("ambient occlusion", {"ambient_occlusion": False}),
    ("contact shadows", {"contact_shadows": False}),
    ("planar water", {"planar_water": False}),
    ("water", {"water": False}),
    ("physical sky", {"physical_sky": False}),
    ("air light", {"air_light": False}),
    ("character occlusion", {"character_occlusion": False}),
    ("wind", {"wind_distance": 0.0}),
    ("grow pixels 0", {"grow_pixels": 0.0}),
]
PASSES = ("frame", "shading", "gi", "water", "shadows", "raster", "culling", "multisampling", "screen reflections", "post")


def sample(editor, frames=40):
    rows = []
    for _ in range(frames):
        editor.hover(2)
        gpu = editor.tool("get_engine_info").get("gpu", {})
        row = {"frame": gpu.get("frame_ms", 0.0)}
        for p in gpu.get("passes", []):
            row[p["name"]] = p["ms"]
        rows.append(row)
    names = sorted({k for r in rows for k in r})
    return {n: statistics.median(r.get(n, 0.0) for r in rows) for n in names}


def main():
    exe = sys.argv[1]
    size = (int(sys.argv[2]), int(sys.argv[3])) if len(sys.argv) > 3 else (1920, 1080)
    folder = tempfile.mkdtemp(prefix="valley_probe_")
    map_file = os.path.join(folder, "valley.r16")
    from valley_gate import write_map
    write_map(map_file)
    editor = Editor(exe, [], "valley_probe", timeout=3000)
    tool = editor.tool
    out = open("valley_probe.txt", "w")

    def say(line):
        print(line)
        out.write(line + "\n")
        out.flush()

    try:
        w, h = set_resolution(editor, *size)
        say(f"valley_probe: {tool('get_engine_info')['adapter']} {w}x{h}")
        made, seconds = build_valley(tool, map_file)

        def ground(points):
            return tool("get_terrain", {"points": points})["heights"]

        def water(points):
            return [a["level"] if a else None for a in tool("get_water", {"points": points})["at"]]

        path = flight_path(600, 200, ground, water)
        views = {}
        for name, x in (("river", 420.0), ("lake", -120.0), ("upstream", -420.0)):
            stop = min(range(600), key=lambda k: abs(path[k][0][0] - x))
            views[name] = path[stop]
        views["high"] = path[-1]
        # Standing on the lake's shore looking across it, at eye height.
        sx = -120.0
        sz = centre(sx) + 110.0
        gy = ground([[sx, sz]])[0]
        views["shore"] = ([sx, gy + 1.7, sz], [sx - 40.0, gy - 2.0, centre(sx) - 60.0])
        tool("set_render_settings", ALL_ON)
        base = tool("get_render_settings")
        say("defaults: " + ", ".join(f"{k}={base.get(k)}" for _, change in TOGGLES for k in change))
        for view, (pos, look) in views.items():
            tool("set_camera", {"position": pos, "look_at": look})
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            wait_scatter(editor, 6000)
            settle(editor, 12000)
            tool("set_render_settings", {"voxel_ms_per_frame": 1.0})
            editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"valley_probe_{view}"}})
            last = editor.last_frame()
            say(f"\n== {view}: camera {[round(v, 1) for v in pos]}; triangles {last.get('triangles')}, "
                f"instances drawn {last.get('instances')}, multisampled {last.get('multisampled')}, "
                f"planar water {last.get('planar_water')}, lights {last.get('lights')}")
            all_on = sample(editor)
            say("all on: " + ", ".join(f"{n} {all_on.get(n, 0.0):.2f}" for n in PASSES))
            say("  every pass: " + ", ".join(f"{n} {v:.2f}" for n, v in sorted(all_on.items(), key=lambda i: -i[1]) if v >= 0.02))
            for label, change in TOGGLES:
                undo = {k: base.get(k) for k in change}
                tool("set_render_settings", change)
                editor.hover(30)
                got = sample(editor, 30)
                tool("set_render_settings", undo)
                say(f"  off {label:20s}: frame {got.get('frame', 0):.2f} ({got.get('frame', 0) - all_on.get('frame', 0):+.2f}), "
                    f"shading {got.get('shading', 0):.2f} ({got.get('shading', 0) - all_on.get('shading', 0):+.2f}), "
                    + ", ".join(f"{n} {got.get(n, 0):.2f}" for n in PASSES[2:]))
            for dv in ("lighting", "diffuse_light", "specular_light", "bounce_light"):
                r = tool("set_render_settings", {"debug_view": dv})
                editor.hover(30)
                got = sample(editor, 20)
                say(f"  view {dv:15s}: frame {got.get('frame', 0):.2f}, shading {got.get('shading', 0):.2f}")
            tool("set_render_settings", {"debug_view": "lit"})
        editor.close()
    except Exception as error:
        say(f"valley_probe: FAILED: {error}")
        editor.kill()
    finally:
        out.close()
        try:
            os.remove(map_file)
            os.rmdir(folder)
        except OSError:
            pass


if __name__ == "__main__":
    main()
