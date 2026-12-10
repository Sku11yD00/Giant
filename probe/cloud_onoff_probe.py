#!/usr/bin/env python3
"""Clouds on/off GPU timing at hour 14, cloudy: horizon, street_up and in_layer views; median of 8 each.
    python cloud_onoff_probe.py giant_editor.exe"""
import json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402
import sandbox  # noqa: E402


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "cloud_probe_out"); os.makedirs(out, exist_ok=True)
    editor = Editor(exe, [], "cloud_onoff_probe", timeout=1500, cwd=here)
    tool = editor.tool
    log = open(os.path.join(out, "onoff_frames.jsonl"), "w", encoding="utf-8")

    def sample(label, n=8):
        rows = []
        for _ in range(n):
            time.sleep(0.3)
            g = tool("get_engine_info").get("gpu", {})
            rows.append((g.get("frame_ms"), {p["name"]: p["ms"] for p in (g.get("passes") or [])}))
        frames = sorted(r[0] for r in rows if r[0] is not None)
        med = frames[len(frames) // 2]
        avg = {k: sum(r[1].get(k, 0) for r in rows) / len(rows) for k in rows[-1][1]}
        log.write(json.dumps({"label": label, "gpu_ms_median": med, "gpu_ms_all": frames, "passes_avg": avg}) + "\n"); log.flush()
        print(f"probe: {label} gpu median {med:.3f} clouds {avg.get('clouds', 0):.3f} sky {avg.get('sky', 0):.3f} "
              f"shadows {avg.get('shadows', 0):.3f} shading {avg.get('shading', 0):.3f}", flush=True)

    try:
        h = sandbox.build_town(tool)
        tool("set_time", {"on": True, "hours": 14.0, "day": 172, "latitude": 45, "speed": 0})
        tool("set_weather", {"preset": "cloudy"})
        views = {"horizon": ([0, h + 1.7, -60], [0, h + 40, 2000]),
                 "street_up": ([0, h + 1.7, -60], [300, h + 500, 600]),
                 "in_layer": ([0, 1700, 0], [0, 1700, 3000])}
        for v, (pos, look) in views.items():
            tool("set_camera", {"position": pos, "look_at": look})
            time.sleep(3)
            sample(f"{v}_on_1")
            tool("set_render_settings", {"clouds": False}); time.sleep(2)
            sample(f"{v}_off")
            tool("set_render_settings", {"clouds": True}); time.sleep(2)
            sample(f"{v}_on_2")
        print("probe: done", flush=True)
        return 0
    finally:
        log.close()
        try:
            editor.process.kill()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
