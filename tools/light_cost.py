"""What lighting the voxel world costs a brick, two builds in turns: python -u light_cost.py <folder> A.exe B.exe
(Trial only.) Each: bricks a frame held at a few counts with no time limit, the pass's GPU ms at each, then the bricks lit within its usual time."""
import os
import sys
from gate_common import Editor
from glass_probe import GROUND, cube, fresh
from n2_gate import set_resolution, settle

COUNTS = (32, 96, 192, 384)


def mid(v):
    return sorted(v)[len(v) // 2]


def run(exe, label):
    os.environ.setdefault("SDL_AUDIO_DRIVER", "dummy")
    e = Editor(os.path.abspath(exe), ["--no-vsync"] + sys.argv[4:], "light_cost", timeout=240)
    T = e.tool
    try:
        set_resolution(e, 1920, 1080)
        fresh(T, 10.0)
        g = GROUND
        things = [cube("slab", (0, g + 0.05, 0), (60, 0.1, 60), [0.5, 0.45, 0.4], 0.5, "stone")]
        for i in range(-3, 4):
            for k in range(-3, 4):
                things.append(cube("block", (8 * i, g + 2, 8 * k + 2), (3, 4, 3), [0.3 + 0.1 * (i + 3), 0.4, 0.3 + 0.1 * (k + 3)], 0.7, "concrete"))
        T("create_entities", {"entities": things})
        for i in range(-2, 3):
            T("create_entity", {"name": "lamp", "shape": "sphere", "body": "none", "scale": [0.1] * 3, "position": [8 * i + 4, g + 3, 6], "base_color": [1, 1, 1],
                                "lamp": {"on": True, "color": [1.0, 0.8, 0.55], "intensity": 60.0, "range": 12.0}})
        T("set_camera", {"position": [4, g + 2, 20], "look_at": [0, g + 1.5, 0]})
        settle(e, 1500)
        out, sun = [], [40.0]

        def sample(frames=8):
            ms, lit = [], []
            for _ in range(frames):
                sun[0] += 0.5  # (the light keeps changing, so there is always a round to go on with)
                T("set_lighting", {"sun_elevation_degrees": 30 + sun[0] % 30})
                e.hover(4)
                p = e.gpu_passes(4)
                ms.append(p.get("gi", 0.0)); lit.append(e.last_frame()["gi"]["lit"])
            return mid(ms), mid(lit)
        for n in COUNTS:
            T("set_render_settings", {"gi_ms_per_frame": 0, "gi_bricks_per_frame": n}); e.hover(20)
            ms, lit = sample(); out.append("%d: %.3f ms, %d lit" % (n, ms, lit))
        T("set_render_settings", {"gi_ms_per_frame": 2.0, "gi_bricks_per_frame": 4096}); e.hover(120)
        ms, lit = sample(12); out.append("held to 2 ms: %.3f ms, %d lit" % (ms, lit))
        print("LIGHT", label, "| ".join(out), flush=True)
        errors = T("get_log", {"min_level": "error", "count": 50}).get("lines", [])
        if errors: print("LOG", label, errors, flush=True)
    finally:
        e.close()


os.chdir(sys.argv[1])
for turn in range(3):
    for label, exe in (("A", sys.argv[2]), ("B", sys.argv[3])) if turn % 2 == 0 else (("B", sys.argv[3]), ("A", sys.argv[2])):
        run(exe, label)
print("DONE", flush=True)
