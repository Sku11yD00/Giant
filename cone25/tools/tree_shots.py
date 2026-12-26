"""Pictures of a file's tree standing alone, by scatter and as plain entities, with what was drawn: python tree_shots.py giant_editor.exe
Env: CHOP_ASSEMBLY, CHOP_MATERIALS (as chop_probe.py), CHOP_EDITOR_OPTIONS. Run from the package folder
(it uses chop_probe.py and gate_common.py there). Pictures go to screenshots/crown2_<how>_<view>.png."""
import math
import os
import sys

from chop_probe import ALL_ON, RESOLUTION, Editor, set_resolution, settle


def main() -> int:
    editor = Editor(sys.argv[1], os.environ.get("CHOP_EDITOR_OPTIONS", "").split(), "maple_shots", timeout=900)
    try:
        tool = editor.tool
        info = tool("get_engine_info")
        print(f"maple_shots: {info['adapter']} ({info['backend']})")
        set_resolution(editor, *RESOLUTION)
        tool("new_scene")
        tool("create_terrain", {"from": [-300, -300], "to": [299, 299], "samples": 32,
                                "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
        tool("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
        own = os.environ["CHOP_ASSEMBLY"]
        pieces = []
        for k, material in enumerate([m for m in os.environ.get("CHOP_MATERIALS", "").split(",") if m] or [""]):
            path = own + ("|" + material if material else "")
            mesh = tool("import_mesh", {"path": path})
            print(f"maple_shots: {path}: {mesh.get('triangles', '?')} triangles far, bounds {mesh.get('bounds', '?')}")
            pieces.append({"name": f"part{k}", "mesh": path, "sway": 0.1})
        tool("create_kit", {"name": "own", "pieces": pieces})
        tool("add_scatter_layer", {"name": "wood", "items": [{"kit": "own", "scale": [1.0, 1.0],
                                                             "tree": {"trunk_radius": 0.25, "height": 12}}],
                                   "spacing": 30, "density": 1, "jitter": 0.3,
                                   "area": {"from": [-100, -100], "to": [100, 100]}, "seed": 3})
        tool("set_render_settings", ALL_ON)
        y = tool("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
        tool("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [10.0, y + 1.7, 0.0]})
        settle(editor, 6000)
        tool("simulate", {"on": True})
        settle(editor, 600)
        at = None
        for k in range(144):
            a = 2.0 * math.pi * k / 144.0
            d = [math.cos(a), 0.0, math.sin(a)]
            hit = tool("chop_tree", {"origin": [0.0, y + 1.1, 0.0], "direction": d, "reach": 70.0, "damage": 0.0001})
            if hit.get("tree"):
                at = hit["at"]
                break
        if at is None:
            print("maple_shots: WRONG: no tree found within 70 m")
            return 1
        print(f"maple_shots: the tree stands at {[round(v, 2) for v in at]}")
        x, z = at[0], at[2]
        # (direction the sun lights: views from two sides)
        views = [
            ("whole_a", [x - 22.0, y + 6.0, z - 12.0], [x, y + 8.0, z]),
            ("whole_b", [x + 16.0, y + 5.0, z + 20.0], [x, y + 8.0, z]),
            ("mid", [x - 9.0, y + 3.0, z - 5.0], [x, y + 6.0, z]),
            ("bark", [x - 1.3, y + 1.5, z - 0.8], [x, y + 1.5, z]),
            ("base", [x - 3.5, y + 1.6, z - 2.0], [x, y + 0.2, z]),
            ("crown_under", [x - 2.5, y + 1.7, z + 1.5], [x + 1.0, y + 10.0, z - 0.5]),
            ("leaves", [x - 4.0, y + 6.5, z - 2.5], [x - 1.0, y + 8.0, z - 0.5]),
            ("above", [x - 14.0, y + 26.0, z - 10.0], [x, y + 6.0, z]),
        ]
        wanted = {v[0]: v for v in views}
        def drew(label):
            last = editor.last_frame()
            print(f"crown2: {label}: drew", {k: last.get(k) for k in ("instances", "triangles", "clusters", "assemblies")})
        def shots(label, places):
            for name, position, look in places:
                tool("set_camera", {"position": position, "look_at": look})
                settle(editor, 1200)
                tool("capture_screenshot", {"max_width": 1920, "file_name": f"crown2_{label}_{name}"})
                drew(f"{label} {name}")
        two = [wanted["whole_a"], wanted["crown_under"]]
        shots("scatter", two)
        for variant, settings, back in (("triangles", {"debug_view": "triangles"}, {"debug_view": "lit"}),
                                        ("clusters", {"debug_view": "clusters"}, {"debug_view": "lit"}),
                                        ("lod_levels", {"debug_view": "lod_levels"}, {"debug_view": "lit"}),
                                        ("no_mesh_shaders", {"mesh_shaders": False}, {"mesh_shaders": True})):
            try:
                tool("set_render_settings", settings)
                settle(editor, 600)
                shots("scatter_" + variant, two)
                tool("set_render_settings", back)
            except RuntimeError as e:
                print(f"crown2: {variant}: refused: {e}")
        # The same meshes as plain entities, far from the scatter's trees.
        tool("simulate", {"on": False})
        ex, ez = 200.0, 200.0
        ey = tool("get_terrain", {"points": [[ex, ez]]})["heights"][0]
        ids = []
        for k, material in enumerate([m for m in os.environ.get("CHOP_MATERIALS", "").split(",") if m] or [""]):
            path = own + ("|" + material if material else "")
            made = tool("create_entity", {"name": f"lone{k}", "mesh": path, "position": [ex, ey, ez]})
            print("crown2: entity", material, {key: made.get(key) for key in ("id", "two_sided", "translucency", "canopy", "roughness", "shape")})
            ids.append((made["id"], material))
        places = [("whole_a", [ex - 22.0, ey + 6.0, ez - 12.0], [ex, ey + 8.0, ez]),
                  ("crown_under", [ex - 2.5, ey + 1.7, ez + 1.5], [ex + 1.0, ey + 10.0, ez - 0.5])]
        settle(editor, 3000)
        shots("entity", places)
        leaf_ids = [i for i, m in ids if "leaf" in m.lower()]
        for variant, fields in (("one_sided", {"two_sided": False}), ("two_sided_plain", {"two_sided": True, "canopy": 0.0, "translucency": 0.0})):
            try:
                for i in leaf_ids:
                    tool("set_entity", dict(fields, id=i))
                settle(editor, 600)
                shots("entity_" + variant, places)
            except RuntimeError as e:
                print(f"crown2: {variant}: refused: {e}")
        return 0
    finally:
        editor.close()


if __name__ == "__main__":
    sys.exit(main())
