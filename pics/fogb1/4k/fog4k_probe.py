"""4K fog timing: python fog4k_probe.py <build folder> <out tag>
Window 3840x2160; fog 0 / 0.35 / 1.0 at noon street, sunset street, night by a lamp; 8 timed samples a view."""
import json, os, sys, time, statistics as st
build = os.path.abspath(sys.argv[1]); tag = sys.argv[2]
sys.path.insert(0, build)
from gate_common import Editor  # noqa
from n2_gate import set_resolution  # noqa
import sandbox  # noqa

editor = Editor(os.path.join(build, "giant_editor.exe"), ["--background"], "fog4k_probe", timeout=1800, cwd=build)
tool = editor.tool
out = open(os.path.join(build, f"fog4k_{tag}.jsonl"), "w")
try:
    print("fog4k:", set_resolution(editor, 3840, 2160), flush=True)
    h = sandbox.build_town(tool)
    tool("set_weather", {"preset": "fair", "ground_level": round(float(h), 2)})
    lx, lz = sandbox.lanterns()[3]
    street = ([0, h + 1.7, 0], [0, h + 120, -2000])
    lamp = ([lx + 6, h + 1.7, lz + 10], [lx, h + 2.5, lz])
    for hours, name, view in ((12.0, "noon", street), (19.7, "sunset", street), (23.0, "night_lamp", lamp)):
        for d in (0.0, 0.35, 1.0):
            tool("set_time", {"on": True, "hours": hours, "day": 172, "latitude": 45, "speed": 0})
            tool("set_weather", {"preset": "fog", "fog_density": d, "weather_seconds": 1000})
            tool("set_camera", {"position": view[0], "look_at": view[1]})
            time.sleep(2.5)
            samples = []
            for _ in range(8):
                time.sleep(0.4)
                g = tool("get_engine_info")
                gpu = g.get("gpu", {})
                samples.append({"gpu": gpu.get("frame_ms"), **{p["name"]: p["ms"] for p in gpu.get("passes") or []}})
            win = g.get("window", {})
            row = {"shot": f"{name}_{d}", "px": [win.get("pixel_width"), win.get("pixel_height")],
                   "gpu_med": st.median(s["gpu"] for s in samples),
                   "air_med": st.median(s.get("air light", 0) for s in samples), "samples": samples}
            out.write(json.dumps(row) + "\n"); out.flush()
            tool("capture_screenshot", {"max_width": 3840, "file_name": f"fog4k_{tag}_{name}_{str(d).replace('.', 'p')}"})
            print("fog4k:", row["shot"], row["px"], round(row["gpu_med"], 3), round(row["air_med"], 3), flush=True)
finally:
    out.close()
    editor.process.kill()
