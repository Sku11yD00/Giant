import sys, os, json, time
folder = sys.argv[1]; sys.path.insert(0, folder)
from gate_common import Editor
import weather_sandbox as ws
e = Editor(os.path.join(folder, "giant_editor.exe"), ["--background"], "keys_check", timeout=600, cwd=folder)
tool = e.tool
out = os.path.join(folder, "keys_check_out"); os.makedirs(out, exist_ok=True)
try:
    box, plan = ws.build(tool)
    e.hover(10)
    scr = tool("get_ui_screen", {"name": "weather_sandbox"})
    json.dump(scr, open(os.path.join(out, "ui_screen.json"), "w"), indent=1)
    panels = tool("list_panels")
    json.dump(panels, open(os.path.join(out, "panels.json"), "w"), indent=1)
    print("panels:", json.dumps(panels)[:800])
    tool("capture_screenshot", {"max_width": 1600, "file_name": "keys_editor"})
    names = []
    for p in (panels.get("panels") if isinstance(panels, dict) else panels) or []:
        n = p.get("name") if isinstance(p, dict) else p
        if n: names.append(n)
    for n in names:
        try: tool("show_panel", {"name": n, "open": False})
        except Exception as ex: print("show_panel", n, ex)
    e.hover(10)
    tool("capture_screenshot", {"max_width": 1600, "file_name": "keys_no_panels"})
    for w, h in ((1280, 720), (1920, 1080)):
        tool("set_window_size", {"width": w, "height": h}); e.hover(15)
        tool("capture_screenshot", {"max_width": 1920, "file_name": f"keys_no_panels_{w}"})
    scr2 = tool("get_ui_screen", {"name": "weather_sandbox"})
    json.dump(scr2, open(os.path.join(out, "ui_screen_after.json"), "w"), indent=1)
finally:
    e.close()
