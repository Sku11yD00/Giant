"""Bounce light's cost in a dense wood (chop_probe's, 2,304 trees) at 4K: from the ground and from above, no chopping."""
import os, statistics, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chop_probe as c
from gate_common import Editor
ed = Editor(sys.argv[1], os.environ.get("CHOP_EDITOR_OPTIONS","--muted").split(), "wood_cost", timeout=2400)
try:
    t = ed.tool; half = 120.0
    print("size", c.set_resolution(ed, 3840, 2160)); t("new_scene")
    t("create_terrain", {"from": [-320, -320], "to": [319, 319], "samples": 32, "hills": {"base": 10, "amplitude": 0.0, "size": 500, "octaves": 1, "seed": 5}})
    t("set_terrain_material", {"base_color": [0.22, 0.26, 0.14], "roughness": 0.9})
    c.plant(ed, t, 5.0, half); t("set_render_settings", c.ALL_ON)
    y = t("get_terrain", {"points": [[0.0, 0.0]]})["heights"][0]
    t("set_camera", {"position": [0.0, y + 1.7, 0.0], "look_at": [10.0, y + 1.7, 0.0]}); c.settle(ed, 6000)
    for name, pos, at in (("ground", [0.0, y + 1.7, 0.0], [10.0, y + 1.0, 4.0]), ("above", [-half * 0.5, y + 40.0, -half * 0.5], [0.0, y, 0.0]),
                          ("overhead", [0.0, y + 28.0, 0.0], [4.0, y, 0.0])):
        t("set_camera", {"position": pos, "look_at": at}); c.settle(ed, 1500); ed.hover(60)
        p = {k: v for k, v in ed.gpu_passes(60).items() if isinstance(v, (int, float))}
        gi = (ed.last_frame().get("gi") or {})
        print(name, "GPU %.2f" % sum(p.values()), "bounce %.2f" % p.get("bounce", -1), "gi %.2f" % p.get("gi", -1), "shading %.2f" % p.get("shading", -1),
              ", ".join(f"{k} {v:.2f}" for k, v in sorted(p.items(), key=lambda x: -x[1])[:9]),
              {k: gi.get(k) for k in ("lit", "allowed", "ms_per_brick", "fixed_ms")}, flush=True)
        t("capture_screenshot", {"max_width": 1920, "file_name": f"io_wood_{name}"})
finally:
    ed.close()
