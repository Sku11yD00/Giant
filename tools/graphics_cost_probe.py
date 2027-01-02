#!/usr/bin/env python3
"""What each graphics setting costs the GPU, one at a time and as the levels lay them: the sandbox
town with dense grass, in four places, at 1920 x 1080 and 3840 x 2160. Not a gate (it fails nothing).
The numbers behind lay_graphics_quality (engine/render/src/graphics_quality.cpp). About 13 minutes on
an RTX 5090, 2 with `levels`.

Usage: graphics_cost_probe.py <giant_editor> [levels] [editor options...]
  levels: Medium and Low as a whole alone, not each setting
"""
import os
import sys
import tempfile

import sandbox
from foliage_probe import foliage_layers
from gate_common import Editor
from n2_gate import set_resolution

SIZES = ((1920, 1080), (3840, 2160))
# (position over the ground, looked at over the ground, hour, weather)
PLACES = {
    "field by day": ((60.0, 1.7, 40.0), (75.0, 0.6, 60.0), 14.0, "fair"),
    "street by day": ((0.0, 1.7, 40.0), (0.0, 2.0, -40.0), 14.0, "fair"),
    "wood's edge by day": ((0.0, 1.7, 120.0), (0.0, 1.0, 160.0), 14.0, "fair"),
    "street on a wet night": ((0.0, 1.7, 40.0), (0.0, 2.0, -40.0), 22.0, "rain"),
}
KNOBS = {
    "lod_error 2": {"lod_error_pixels": 2.0},
    "lod_error 4": {"lod_error_pixels": 4.0},
    "no multisampling": {"multisampling": False},
    "2 surfaces": {"multisampling_surfaces": 2},
    "no edge smoothing": {"antialiasing": False},
    "gi nearest cones": {"gi_smooth_cones": False},
    "gi 0.5 ms": {"gi_ms_per_frame": 0.5},
    "gi off": {"gi": False},
    "reflections nearest": {"smooth_reflections": False},
    "reflections to the end": {"quick_reflections": False},
    "reflections worked out anew": {"stored_reflections": False},
    "no blurry reflections": {"glossy_reflections": False},
    "no screen reflections": {"screen_space_reflections": False},
    "no reflections": {"reflections": False},
    "no occlusion": {"ambient_occlusion": False},
    "no near light": {"near_light": False},
    "no contact shadows": {"contact_shadows": False},
    "hard sun edges": {"shadow_softness": 0.0},
    "24 shadow pages": {"shadow_pages_per_frame": 24},
    "shadows off": {"shadows": False},
    "no planar mirrors": {"planar_reflections": False},
    "foliage half": {"foliage_distance": 0.5},
    "foliage off": {"foliage": False},
    "no lamp shadows": {"local_shadows": False},
    "no lit air": {"air_light": False},
    "24 cloud steps": {"cloud_steps": 24},
    "no clouds": {"clouds": False},
    "no cloud shadows": {"cloud_shadows": False},
    "no bloom": {"bloom": False},
    "no grime": {"grime": False},
    "local exposure on": {"local_exposure": True},  # (off by default: its cost shows as a negative saving)
    "far field 1500 m": {"far_field_distance": 1500.0},
}
# (As lay_graphics_quality lays them over a world's own settings as they come: kept in step by hand;
# hair's detail apart, which the tool does not set.)
LEVELS = {
    "Medium": {"cloud_steps": 32, "planar_reflection_scale": 0.75, "planar_reflection_far": 200.0, "planar_water_scale": 0.4,
               "planar_water_distance": 100.0, "planar_water_foliage": 30.0, "gi_ms_per_frame": 1.0,
               "gi_bricks_per_frame": 192, "foliage_distance": 0.8, "assembly_reach": 300.0, "multisampling": False,
               "glossy_reflections": False, "local_shadow_faces_per_frame": 16, "local_shadow_small_texels": 1.5,
               "wind_distance": 120.0, "far_field_distance": 2400.0, "lod_error_pixels": 1.5},
    "Low": {"cloud_steps": 24, "planar_reflection_scale": 0.5, "planar_reflection_distance": 30.0,
            "planar_reflection_far": 120.0, "planar_water": False, "skin_relief": False, "gi_ms_per_frame": 0.75,
            "gi_bricks_per_frame": 128, "shadow_pages_per_frame": 48, "foliage_distance": 0.4, "assembly_reach": 200.0,
            "multisampling": False, "gi_smooth_cones": False, "smooth_reflections": False,
            "screen_space_reflections": False, "glossy_reflections": False, "contact_shadows": False,
            "shadow_softness": 0.0, "local_shadow_faces_per_frame": 8, "local_shadow_small_texels": 2.0,
            "wind_distance": 80.0, "wind_shadow_pages_per_frame": 16,
            "far_field_distance": 1800.0, "lod_error_pixels": 2.0},
}


def median(v):
    return sorted(v)[len(v) // 2]


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    options = sys.argv[2:]
    whole = "levels" in options
    priced = LEVELS if whole else {**KNOBS, **LEVELS}
    editor = Editor(os.path.abspath(sys.argv[1]), ["--no-vsync", *(o for o in options if o != "levels")], "cost", timeout=1500)
    tool = editor.tool
    real = editor.real_gpu()
    settle, frames = (40, 40) if real else (1, 2)

    def gpu():
        editor.hover(settle)
        seen = []
        for _ in range(frames):
            editor.call("ping")
            seen.append(tool("get_engine_info").get("gpu", {}).get("frame_ms", 0.0))
        return median(seen)

    try:
        with tempfile.TemporaryDirectory() as folder:
            sandbox.build_town(tool)
            tool("set_render_settings", {"lod_error_pixels": 1.0})  # (the default: the town asks for 2)
            foliage_layers(tool, folder)
            editor.hover(300 if real else 5)
            usual = {k: v for k, v in tool("get_render_settings").items() if not isinstance(v, (dict, list))}
            for size in SIZES if real else SIZES[:1]:
                width, height = set_resolution(editor, *size)
                for place, (at, look, hour, weather) in list(PLACES.items())[:None if real else 1]:
                    heights = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
                    tool("set_time", {"on": True, "hours": hour})
                    tool("set_weather", {"preset": weather})
                    tool("set_camera", {"position": [at[0], (heights[0] or 0.0) + at[1], at[2]],
                                        "look_at": [look[0], (heights[1] or 0.0) + look[1], look[2]]})
                    editor.hover(500 if real else 3)
                    base = gpu()
                    print(f"\ncost: {place}, {width} x {height}: {base:.2f} ms", flush=True)
                    passes = editor.gpu_passes(20 if real else 1)
                    print("cost:   passes: " + ", ".join(f"{k} {v:.2f}" for k, v in sorted(passes.items(), key=lambda p: -p[1]) if v >= 0.05))
                    for name, change in priced.items():
                        tool("set_render_settings", change)
                        with_it = gpu()
                        if name in LEVELS:
                            passes = editor.gpu_passes(10 if real else 1)
                        tool("set_render_settings", {k: usual[k] for k in change})
                        after = gpu()
                        saved = (base + after) / 2 - with_it
                        base = after
                        print(f"cost:   {name}: saves {saved:+.2f} ms ({100.0 * saved / max(after, 0.001):+.0f}%)", flush=True)
                        if name in LEVELS:
                            print("cost:     its passes: " + ", ".join(f"{k} {v:.2f}" for k, v in sorted(passes.items(), key=lambda p: -p[1]) if v >= 0.05))
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
