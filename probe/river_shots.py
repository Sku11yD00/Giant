"""River foam pictures in the water sandbox: a level stretch looked down on from 2.5 m above the water (close,
along, from the bank), the close view again 0.7 s and 1.4 s later, the fastest water that is no fall from 4 m
and 15 m, and the level stretch again with the river's flow set to 4 m/s. Round 2 adds a burst of 6 close views
0.25 s apart (rv_close_b0..b5), the rapids spot straight down from 6 m (rv_seam_top) and in a wireframe/cluster
debug view if one is offered (rv_seam_debug), and the level stretch at 1.5 m/s (rv_slow_*). Round 3 adds the
drift check (rv_drift_0..5, rv_slowdrift_0..5: straight down from 8 m, 0.15 s apart). Run from the folder with
water_sandbox.py:
    python river_shots.py <full path>\\giant_editor.exe [--background]
Pictures: screenshots/rv_*.png; camera, GPU and water pass times in rv_shots.txt."""
import math
import os
import sys
import tempfile
import time

here = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [here, os.path.dirname(here), os.getcwd()]
import water_sandbox as ws
from gate_common import Editor
from n2_gate import settle, set_resolution
from valley_gate import wait_scatter


def unit(x, y, z):
    n = math.sqrt(x * x + y * y + z * z) or 1.0
    return x / n, y / n, z / n


def main():
    editor = Editor(sys.argv[1], sys.argv[2:], "rv_shots", timeout=4000)
    tool = editor.tool
    out = open("rv_shots.txt", "w")

    def say(text):
        out.write(text + "\n")
        out.flush()
        print("rv_shots: " + text, flush=True)

    def place(eye, look):
        tool("play", {"on": False})
        # (Play off: in play the camera is the player's eyes, and the player drops into the river and drifts.)
        tool("set_camera", {"position": [round(v, 2) for v in eye], "look_at": [round(v, 2) for v in look]})

    def capture(name):
        # The picture first (so its time is the one asked for), then the GPU times of the frames just drawn.
        t = time.monotonic()
        editor.call("tools/call", {"name": "capture_screenshot", "arguments": {"max_width": 1920, "file_name": f"rv_{name}"}})
        info = tool("get_engine_info")
        gpu = info.get("gpu", {})
        cam = tool("get_camera") if has_get_camera else {}
        passes = gpu.get("passes", [])
        water_ms = sum(p["ms"] for p in passes if "water" in p["name"].lower())
        listed = ", ".join(f"{p['name']} {p['ms']:.2f}" for p in passes if p["ms"] >= 0.05)
        pos = cam.get("position")
        say(f"rv_{name}.png camera {[round(v, 1) for v in pos] if pos else '?'} GPU {gpu.get('frame_ms', 0):.2f} ms, "
            f"water passes {water_ms:.2f} ms ({listed})")
        return t

    def shot(name, eye, look, wait=True):
        place(eye, look)
        if wait:
            tool("set_render_settings", {"voxel_ms_per_frame": 8.0})
            wait_scatter(editor, 3000)
            settle(editor, 6000)
        hold = time.monotonic()
        while time.monotonic() - hold < 3.0:  # hover ~3 s
            editor.hover(5)
        say(f"  eye {[round(v, 1) for v in eye]} look at {[round(v, 1) for v in look]}")
        return capture(name)

    def later(name, since, seconds):
        while time.monotonic() - since < seconds:
            editor.call("ping")
        t = capture(name)
        say(f"  taken {t - since:.2f} s after the one it follows")
        return t

    try:
        set_resolution(editor, 1920, 1080)
        tool_list = editor.call("tools/list").get("tools", [])
        tools = {t["name"] for t in tool_list}
        has_get_camera = "get_camera" in tools
        with tempfile.TemporaryDirectory() as folder:
            ws.build(tool, folder)
            water = ws.Valley(tool)
            boulders = water.boulders()
            falls = sorted(tool("get_water_falls", {"most": 8})["falls"], key=lambda f: f["at"][0])
            places = water.places(falls)
            say(f"{len(falls)} falls at x {[round(f['at'][0]) for f in falls]} drops {[round(f['drop'], 1) for f in falls]}")
            rivers = water.rivers()
            for r in rivers:
                keys = sorted(k for k in r if k not in ("path", "outline", "bounds"))
                say(f"river {r['name']}: {len(r['path'])} points x {r['path'][0]['x']:.0f}..{r['path'][-1]['x']:.0f}, "
                    f"fields {keys}, flow {r.get('flow')}; point fields {sorted(r['path'][0])}")

            def at_points(points):
                result = tool("get_water", {"points": points})
                for key in ("points", "at", "samples", "water_at"):
                    if isinstance(result.get(key), list) and len(result[key]) == len(points):
                        return result[key]
                raise RuntimeError(f"get_water with points gave {sorted(result)}")

            def near_fall(x, z, metres):
                return any(math.hypot(f["at"][0] - x, f["at"][2] - z) < metres for f in falls)

            # Every path point of every river, with the current there (get_water's points).
            samples = []
            for r in rivers:
                path = r["path"]
                s = 0.0
                for k, q in enumerate(path):
                    if k:
                        s += math.hypot(q["x"] - path[k - 1]["x"], q["z"] - path[k - 1]["z"])
                    samples.append((r, k, s, q))
            speeds = []
            for i in range(0, len(samples), 4000):
                chunk = samples[i:i + 4000]
                got = at_points([[q["x"], q["z"]] for _, _, _, q in chunk])
                speeds += [math.hypot(*(g.get("flow") or [0.0, 0.0])) if g else 0.0 for g in got]

            # A level stretch: least drop over the next 40 m, no fall within 80 m, off the boulders, not at an end.
            best = None
            for (r, k, s, q), v in zip(samples, speeds):
                path = r["path"]
                total = sum(math.hypot(path[j]["x"] - path[j - 1]["x"], path[j]["z"] - path[j - 1]["z"])
                            for j in range(1, len(path)))
                if s < 30.0 or s > total - 60.0 or near_fall(q["x"], q["z"], 80.0) or q["width"] < 6.0:
                    continue
                if ws.BOULDERS_X[0] - 30.0 < q["x"] < ws.BOULDERS_X[1] + 30.0:
                    continue
                j, d = k, 0.0
                while j + 1 < len(path) and d < 40.0:
                    j += 1
                    d += math.hypot(path[j]["x"] - path[j - 1]["x"], path[j]["z"] - path[j - 1]["z"])
                if d < 40.0:
                    continue
                drop = q["level"] - path[j]["level"]
                if best is None or drop < best[0]:
                    best = (drop, r, k, q, v)
            drop, level_river, lk, lq, lv = best
            say(f"level stretch: {level_river['name']} point {lk} at ({lq['x']:.1f}, {lq['z']:.1f}) level {lq['level']:.2f} "
                f"width {lq['width']:.1f}, drop {drop:.2f} m over the next 40 m, current {lv:.2f} m/s")

            # The fastest water that is no fall: not within 25 m of one.
            fast = max(((v, r, k, q) for (r, k, s, q), v in zip(samples, speeds) if not near_fall(q["x"], q["z"], 25.0)),
                       key=lambda e: e[0])
            fv, fast_river, fk, fq = fast
            say(f"fastest water off the falls: {fast_river['name']} point {fk} at ({fq['x']:.1f}, {fq['z']:.1f}) "
                f"level {fq['level']:.2f} width {fq['width']:.1f}, current {fv:.2f} m/s")
            top = sorted(((v, q["x"]) for (r, k, s, q), v in zip(samples, speeds)), reverse=True)[:8]
            say("fastest anywhere (m/s at x): " + ", ".join(f"{v:.1f} at {x:.0f}" for v, x in top))

            # The views.
            def views_at(river, q):
                (_, (dx, dz)) = water.at(river, q["x"])
                L = q["level"]
                eye = (q["x"], L + 2.5, q["z"])
                views = {}
                for name, down in (("close", 30.0), ("along", 10.0)):
                    a = math.radians(down)
                    views[name] = (eye, (eye[0] + dx * 10 * math.cos(a), eye[1] - 10 * math.sin(a), eye[2] + dz * 10 * math.cos(a)))
                out_m = q["width"] / 2.0 + 3.0
                bx, bz = q["x"] - dz * out_m, q["z"] + dx * out_m
                by = max(water.ground(bx, bz) or 0.0, L) + 2.5
                views["bank"] = ((bx, by, bz), (q["x"] + dz * q["width"] * 0.25, L, q["z"] - dx * q["width"] * 0.25))
                return views

            level_views = views_at(level_river, lq)
            (_, (fdx, fdz)) = water.at(fast_river, fq["x"])
            fast_views = {}
            for metres, up in ((4.0, 3.0), (15.0, 7.0)):
                # From upstream and off to one side (45 degrees), looking at the spot.
                ox, oz = (-fdx - fdz) / math.sqrt(2), (-fdz + fdx) / math.sqrt(2)
                ex, ez = fq["x"] + ox * metres, fq["z"] + oz * metres
                ey = max((water.ground(ex, ez) or 0.0) + 1.5, fq["level"] + up)
                fast_views[f"rapids_{int(metres)}m"] = ((ex, ey, ez), (fq["x"], fq["level"], fq["z"]))

            ws.open_views(tool, places + [(list(e), list(l)) for e, l in list(level_views.values()) + list(fast_views.values())])
            ws.begin(tool, ws.key_plan())
            tool("ui_set_values", {"values": {"keys_shown": False}})
            show = ws.Show(editor, places, boulders)
            show.go(2)
            tool("play", {"on": False})
            editor.hover(360)  # auto exposure settles

            t0 = shot("close", *level_views["close"])
            t1 = later("close_t1", t0, 0.7)
            later("close_t2", t0, 1.4)
            # Round 2: a burst of 6 of the close view 0.25 s apart, to judge motion.
            tb = shot("close_b0", *level_views["close"])
            for i in range(1, 6):
                later(f"close_b{i}", tb, 0.25 * i)
            shot("along", *level_views["along"])
            shot("bank", *level_views["bank"])
            for name, (eye, look) in fast_views.items():
                shot(name, eye, look)

            # Round 2: the seam at the rapids, straight down from 6 m (a hair off vertical so the camera has an up).
            sx, sz, sl = fq["x"], fq["z"], fq["level"]
            seam_eye, seam_look = (sx, sl + 6.0, sz), (sx + fdx * 0.05, sl, sz + fdz * 0.05)
            shot("seam_top", seam_eye, seam_look)
            # Round 3: does the foam drift? Straight down from 8 m on the level stretch, downstream up the picture,
            # 6 pictures 0.15 s apart (the times taken are written: the pattern should move speed x time).
            (_, (ddx, ddz)) = water.at(level_river, lq["x"])
            drift_eye = (lq["x"], lq["level"] + 8.0, lq["z"])
            drift_look = (lq["x"] + ddx * 0.05, lq["level"], lq["z"] + ddz * 0.05)

            def drift(tag, speed):
                td = shot(f"{tag}_0", drift_eye, drift_look)
                for i in range(1, 6):
                    later(f"{tag}_{i}", td, 0.15 * i)
                say(f"  {tag}: current {speed:.2f} m/s, downstream ({ddx:.3f}, {ddz:.3f}), camera "
                    f"{tool('get_camera') if has_get_camera else '?'}")
            drift("drift", lv)
            settings = tool("get_render_settings")
            say(f"get_render_settings: {settings}")
            choices = []

            def collect(value):
                if isinstance(value, dict):
                    for k, v in value.items():
                        if "debug" in k.lower() and isinstance(v, list):
                            choices.extend(str(c) for c in v)
                        collect(v)
                elif isinstance(value, list):
                    for v in value:
                        collect(v)
            collect(settings)
            if not choices:  # the tool's own schema may list them
                for t in tool_list:
                    if t["name"] == "set_render_settings":
                        dv = t.get("inputSchema", {}).get("properties", {}).get("debug_view", {})
                        choices = [str(c) for c in dv.get("enum", [])]
                        say(f"set_render_settings debug_view schema: {dv}")
            say(f"debug views offered: {choices}")
            pick = None
            for word in ("wire", "triangle", "cluster", "mesh", "lod"):
                pick = pick or next((c for c in choices if word in c.lower()), None)
            if pick is None:
                say("no wireframe/cluster/triangle debug view offered: rv_seam_debug skipped")
            else:
                try:
                    tool("set_render_settings", {"debug_view": pick})
                    say(f"debug_view -> {pick}")
                    shot("seam_debug", seam_eye, seam_look)
                except Exception as error:
                    say(f"debug view {pick} FAILED: {error!r}")
                finally:
                    tool("set_render_settings", {"debug_view": "lit"})
                    say("debug_view -> lit")

            flow = level_river.get("flow")
            try:
                tool("set_water", {"name": level_river["name"], "flow": 1.5})
                say(f"set {level_river['name']} flow {flow} -> 1.5: get_water says "
                    f"{next(b for b in tool('get_water')['water'] if b['name'] == level_river['name']).get('flow')}")
                lx, lz = lq["x"], lq["z"]
                say(f"  current at the spot now {math.hypot(*(at_points([[lx, lz]])[0].get('flow') or [0, 0])):.2f} m/s")
                drift("slowdrift", math.hypot(*(at_points([[lx, lz]])[0].get('flow') or [0, 0])))
                ts = shot("slow_close", *level_views["close"])
                later("slow_close_t1", ts, 0.7)
                later("slow_close_t2", ts, 1.4)
                shot("slow_along", *level_views["along"])
                shot("slow_bank", *level_views["bank"])
            except Exception as error:
                say(f"flow 1.5 m/s FAILED: {error!r}")
            finally:
                if flow is not None:
                    try:
                        tool("set_water", {"name": level_river["name"], "flow": flow})
                        say(f"flow set back to {flow}")
                    except Exception as error:
                        say(f"setting the flow back FAILED: {error!r}")

            flow = level_river.get("flow")
            try:
                tool("set_water", {"name": level_river["name"], "flow": 4.0})
                say(f"set {level_river['name']} flow {flow} -> 4.0: get_water says "
                    f"{tool('get_water')['water'] and next(b for b in tool('get_water')['water'] if b['name'] == level_river['name']).get('flow')}")
                lx, lz = lq["x"], lq["z"]
                say(f"  current at the spot now {math.hypot(*(at_points([[lx, lz]])[0].get('flow') or [0, 0])):.2f} m/s")
                shot("fast_close", *level_views["close"])
                shot("fast_along", *level_views["along"])
            except Exception as error:
                say(f"flow 4 m/s FAILED: {error!r}")
            finally:
                if flow is not None:
                    try:
                        tool("set_water", {"name": level_river["name"], "flow": flow})
                        say(f"flow set back to {flow}")
                    except Exception as error:
                        say(f"setting the flow back FAILED: {error!r}")
        editor.close()
    except Exception as error:
        say(f"FAILED: {error!r}")
        editor.kill()
    finally:
        out.close()


if __name__ == "__main__":
    main()


