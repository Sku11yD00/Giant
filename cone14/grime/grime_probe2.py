import os, sys, tempfile
os.environ["SDL_AUDIO_DRIVER"] = "dummy"
sys.path.insert(0, os.path.dirname(os.path.abspath(sys.argv[2])))
import grime_probe as g
from gate_common import Editor
from n2_gate import set_resolution
ed = Editor(sys.argv[1], [], "grime2", timeout=900)
t = ed.tool
try:
    set_resolution(ed, 1920, 1080)
    with tempfile.TemporaryDirectory() as folder:
        g.build(t, folder)
        t("set_render_settings", {"auto_exposure": False, "grime": False})
        ed.hover(400)
        ents = t("list_entities")
        ents = ents.get("entities", ents) if isinstance(ents, dict) else ents
        for name in ("walls", "crates", "rocks", "all_high"):
            eye, look = g.VIEWS[name]
            t("set_camera", {"position": list(eye), "look_at": list(look)})
            ed.hover(200)
            for tag, on in (("a_off", False), ("b_on", True), ("c_off", False), ("d_on", True)):
                t("set_render_settings", {"grime": on})
                ed.hover(60)
                print(name, tag, "grime reads", t("get_render_settings").get("grime"),
                      t("capture_screenshot", {"max_width": 1920, "file_name": f"g2_{name}_{tag}"}))
        for e in ents:
            if e["name"].startswith(("crate", "rock")):
                t("set_entity", {"id": e["id"], "grime": {"copy_tone": 1.0}})
        for name in ("crates", "rocks"):
            eye, look = g.VIEWS[name]
            t("set_camera", {"position": list(eye), "look_at": list(look)})
            ed.hover(200)
            print(name, "strong", t("capture_screenshot", {"max_width": 1920, "file_name": f"g2_{name}_strong"}))
finally:
    ed.close()
