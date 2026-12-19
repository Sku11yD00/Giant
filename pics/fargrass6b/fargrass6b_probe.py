#!/usr/bin/env python3
"""fargrass6b: which light on the far ground does not depend on its colour.

    python fargrass6b_probe.py giant_editor.exe [width height] [editor options...]

Builds grass_stress_probe's scene (the sandbox town and its four-layer meadow), goes to its `high` view with
foliage_distance 0.25 (the blades end inside the clearing; far grass on), takes a baseline, prints every render
setting and the schemas of the render and debug tools, then, one at a time and restoring each, turns off or
zeroes each setting that could add light whatever a surface's colour (reflections, fog/air/haze/weather, bounce
light/GI/voxels, sky/ambient, specular antialiasing, grass shade, tone mapping, auto exposure), and takes the
debug views (lighting, roughness, specular, albedo, ...) the build has. Pictures:
screenshots/fargrass6b_<n>_<what>.png; a JSON line per shot ("fargrass6b_shot").
"""
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from gate_common import Editor
from n2_gate import set_resolution
import sandbox
from grass_stress_probe import meadow, VIEWS

LIGHT_WORDS = ("reflect", "ssr", "fog", "air", "haze", "weather", "mist", "bounce", "gi", "voxel", "indirect",
               "sky", "ambient", "specular", "spec_aa", "grass_shade", "shade", "tone", "exposure", "bloom",
               "sun_shaft", "scatter", "aerial", "ao", "occlusion", "irradiance", "probe", "env")
DEBUG_WORDS = ("lighting", "light", "rough", "spec", "albedo", "base", "color", "colour", "normal", "diffuse")


def words(key):
    k = key.lower()
    return [w for w in LIGHT_WORDS if w == k or k.startswith(w + "_") or k.endswith("_" + w) or f"_{w}_" in k
            or (len(w) > 3 and w in k)]


def off_value(key, value, schema):
    """What turns a setting off: false for a flag, 0 for a number, a plain choice for a named one."""
    prop = (schema or {}).get(key, {})
    if isinstance(value, bool):
        return not value if "auto" in key.lower() or value else None
    if isinstance(value, (int, float)):
        if "exposure" in key.lower() and "auto" not in key.lower():
            return None  # (a fixed exposure value: not a light)
        return 0 if value != 0 else None
    if isinstance(value, str):
        for choice in prop.get("enum", []):
            if any(w in str(choice).lower() for w in ("linear", "none", "plain", "off", "clamp")):
                return choice if choice != value else None
    return None


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    args = sys.argv[2:]
    size = (3840, 2054)
    if len(args) >= 2 and args[0].isdigit() and args[1].isdigit():
        size = (int(args[0]), int(args[1]))
        args = args[2:]
    room = int(os.environ.get("GRASS_ROOMS", "524288").split(",")[0])
    editor = Editor(sys.argv[1], args + ["--foliage-instances", str(room)], "fargrass6b", timeout=3600)
    shots = []
    try:
        tool = editor.tool
        set_resolution(editor, *size)
        tools = {t["name"]: t for t in editor.call("tools/list").get("tools", [])}
        render_schema = tools.get("set_render_settings", {}).get("inputSchema", {}).get("properties", {})
        print("fargrass6b: set_render_settings schema:", json.dumps(render_schema))
        debug_tools = [n for n in tools if "debug" in n or "view_mode" in n or n.endswith("_view")]
        for n in debug_tools:
            print(f"fargrass6b: tool {n} schema:", json.dumps(tools[n].get("inputSchema", {})))
        sandbox.build_town(tool)
        tool("set_time", {"on": False})
        with tempfile.TemporaryDirectory() as folder:
            meadow(tool, folder)
            editor.hover(120)
            at, look = VIEWS["high"]
            h = tool("get_terrain", {"points": [[at[0], at[2]], [look[0], look[2]]]})["heights"]
            tool("set_camera", {"position": [at[0], h[0] + at[1], at[2]], "look_at": [look[0], h[1] + look[1], look[2]]})
            tool("set_render_settings", {"far_grass": 1, "foliage_distance": 0.25})
            editor.hover(150)
            settings = tool("get_render_settings", {})
            print("fargrass6b: render settings:", json.dumps(settings))

            def shot(what, settle=60):
                editor.hover(settle)
                n = len(shots)
                name = f"fargrass6b_{n:02d}_{what}"
                tool("capture_screenshot", {"max_width": size[0], "file_name": name})
                shots.append({"n": n, "what": what, "file": name})
                print("fargrass6b_shot", json.dumps(shots[-1]))

            shot("baseline", 30)
            flat = settings.get("settings", settings) if isinstance(settings, dict) else {}
            for key, value in flat.items():
                if key in ("far_grass", "foliage_distance") or not words(key):
                    continue
                off = off_value(key, value, render_schema)
                if off is None:
                    print(f"fargrass6b: skip {key}={value!r} (no off value)")
                    continue
                try:
                    tool("set_render_settings", {key: off})
                except Exception as e:  # a setting the tool refuses: told and left
                    print(f"fargrass6b: {key} -> {off!r} refused: {e}")
                    continue
                shot(f"{key}_{off}".replace(".", "p").replace("/", "-"))
                tool("set_render_settings", {key: value})
                editor.hover(30)
            # Debug views: a setting naming one, or a debug tool.
            for key, prop in render_schema.items():
                if not any(w in key.lower() for w in ("debug", "view_mode", "visualize", "show")):
                    continue
                before = flat.get(key)
                for choice in prop.get("enum", []):
                    if any(w in str(choice).lower() for w in DEBUG_WORDS):
                        try:
                            tool("set_render_settings", {key: choice})
                        except Exception as e:
                            print(f"fargrass6b: {key}={choice} refused: {e}")
                            continue
                        shot(f"debug_{choice}")
                if before is not None:
                    tool("set_render_settings", {key: before})
            for n in debug_tools:
                props = tools[n].get("inputSchema", {}).get("properties", {})
                for pkey, prop in props.items():
                    for choice in prop.get("enum", []):
                        if any(w in str(choice).lower() for w in DEBUG_WORDS):
                            try:
                                tool(n, {pkey: choice})
                            except Exception as e:
                                print(f"fargrass6b: {n} {pkey}={choice} refused: {e}")
                                continue
                            shot(f"debug_{choice}")
                    off = next((c for c in prop.get("enum", []) if str(c).lower() in ("off", "none", "lit", "final")), None)
                    if off is not None:
                        tool(n, {pkey: off})
            shot("baseline_again", 60)
    finally:
        editor.close()
    print("fargrass6b: shots", json.dumps(shots))
    return 0


if __name__ == "__main__":
    sys.exit(main())
