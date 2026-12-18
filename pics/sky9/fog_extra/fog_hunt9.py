"""Extra tests for PR #467 (owner 12-18: "couldn't get the fog to get thicker", plus weird / stress tests).
python fog_hunt.py <pr folder> <exe> [--background]
Part F: the weather sandbox's own [ ] keys, as the owner plays it: after each press, the fog asked and the fog
        shown over time (does it reach the step?), a picture per step, and an image measure of how much the far
        town is hidden (contrast of the middle band). Also in the fog preset, with the weather changing on its own
        (O), after a preset key, after fast presses, at 30 m / 300 m, at sunset and night.
Part W: weird keys: 400 random key presses (all the sandbox's keys) at random gaps, while the lift moves, the clock
        runs and the weather changes; any tool error, editor exit, or NaN / odd value in get_weather is noted.
Results: fog_hunt_out/results.jsonl, pictures fog_* in screenshots/."""
import json
import math
import os
import random
import sys
import time

folder = os.path.abspath(sys.argv[1])
sys.path.insert(0, folder)
from gate_common import Editor  # noqa: E402
import weather_sandbox as ws  # noqa: E402

exe = os.path.abspath(sys.argv[2])
options = [a for a in sys.argv[3:] if a.startswith("--")]
out = os.path.join(folder, "fog_hunt9_out")
os.makedirs(out, exist_ok=True)
log = open(os.path.join(out, "results.jsonl"), "a", encoding="utf-8")
problems = []
FAR = [None]


def note(row):
    log.write(json.dumps(row) + "\n")
    log.flush()
    print("fog_hunt:", json.dumps(row)[:400], flush=True)


def problem(what):
    problems.append(what)
    print("fog_hunt: PROBLEM", what, flush=True)


editor = Editor(exe, options, "fog_hunt", timeout=3 * 3600, cwd=folder)
tool = editor.tool
box, plan = ws.build(tool)
actions = {key: action for key, action, _, _ in plan}


def press(key):
    before = tool("get_key_binds")["presses"]
    tool("press_key", {"key": key})
    editor.hover(4)
    binds = tool("get_key_binds")
    if binds["presses"] != before + 1:
        problem(f"key {key} ran nothing: {binds.get('last')}")
    ws.follow_keys(box, plan, binds["presses"], binds.get("last"))
    box.show()


def weather():
    return tool("get_weather")


def fog_now(w):
    """(asked, shown) fog density, as far as get_weather tells them."""
    asked = (w.get("weather") or {}).get("fog_density")
    shown = (w.get("shown") or {}).get("fog_density") if isinstance(w.get("shown"), dict) else None
    return asked, shown


def picture_measure(path):
    """Contrast (std of luminance) of the middle band (rows 35-65 %) and its mean: fog flattens the far town."""
    try:
        from PIL import Image, ImageStat
        im = Image.open(path).convert("L")
        w, h = im.size
        band = im.crop((0, int(h * 0.35), w, int(h * 0.65)))
        st = ImageStat.Stat(band)
        # Far street only, inside the viewport (1600x900 frame: viewport x 321-1265, y 57-639).
        sx, sy = w / 1600.0, h / 900.0
        far = im.crop((int(560 * sx), int(400 * sy), int(1030 * sx), int(560 * sy)))
        sf = ImageStat.Stat(far)
        FAR[0] = (round(sf.stddev[0], 2), round(sf.mean[0], 1))
        return round(st.stddev[0], 2), round(st.mean[0], 1)
    except Exception as e:  # noqa: BLE001
        return f"measure failed: {e}", None


def snap(name):
    r = tool("capture_screenshot", {"max_width": 1600, "file_name": "fog_" + name})
    path = r.get("path") or os.path.join(folder, "screenshots", "fog_" + name + ".png")
    if not os.path.exists(path):
        cands = [os.path.join(folder, "screenshots", f) for f in os.listdir(os.path.join(folder, "screenshots"))
                 if f.startswith("fog_" + name)]
        path = max(cands, key=os.path.getmtime) if cands else path
    return picture_measure(path)


def watch_fog(label, seconds=4.0):
    """The fog asked vs shown over `seconds`, then a picture."""
    trace = []
    t0 = time.monotonic()
    while time.monotonic() - t0 < seconds:
        w = weather()
        trace.append((round(time.monotonic() - t0, 1), *fog_now(w)))
        time.sleep(0.5)
    w = weather()
    contrast, mean = snap(label)
    row = {"part": "F", "label": label, "fog_asked": fog_now(w)[0], "fog_shown": fog_now(w)[1],
           "box_fog": box.fog, "preset": box.preset, "trace": trace, "contrast": contrast, "mean": mean, "far_street": FAR[0],
           "shown_all": w.get("shown"), "gpu_ms": tool("get_engine_info").get("gpu", {}).get("frame_ms")}
    note(row)
    return row


try:
    # Keep one full get_weather to see its shape.
    note({"part": "shape", "get_weather": weather()})
    press("f4")  # noon
    press("2")   # fair
    time.sleep(ws.BLEND_SECONDS + 1)

    # F1: from none, ] six times at noon, sunset and night, in fair weather, from the street.
    for tkey, tname in (("f4", "noon"), ("f6", "sunset"), ("f8", "night")):
        press(tkey)
        for _ in range(len(ws.FOG_STEPS)):
            press("left_bracket")
        time.sleep(3)
        rows = [watch_fog(f"fair_{tname}_start")]
        for i in range(len(ws.FOG_STEPS) - 1):
            press("right_bracket")
            rows.append(watch_fog(f"fair_{tname}_up{i + 1}"))
        cs = [r["contrast"] for r in rows if isinstance(r["contrast"], float)]
        fs = [r["far_street"][0] for r in rows if r.get("far_street")]
        note({"part": "F", "summary": f"fair {tname} ] steps", "contrast": cs, "far_street": fs,
              "asked": [r["fog_asked"] for r in rows], "shown": [r["fog_shown"] for r in rows]})
        if len(fs) >= 3 and not fs[-1] < fs[0] * 0.6:
            problem(f"{tname}: fog at the top step barely hides the far street: {fs}")
        if rows[-1]["fog_asked"] is not None and abs(rows[-1]["fog_asked"] - 1.0) > 1e-3:
            problem(f"{tname}: ] did not reach 1.0: {rows[-1]['fog_asked']}")
        if rows[-1]["fog_shown"] is not None and abs(rows[-1]["fog_shown"] - 1.0) > 0.05:
            problem(f"{tname}: fog shown did not reach 1.0 after 4 s: {rows[-1]['fog_shown']}")
    press("f4")

    # K: the key list shown, a picture of it.
    press("k")
    time.sleep(1)
    snap("keys_shown")
    press("l")
    time.sleep(1)
    snap("keys_hidden")
    press("k")

    # F2: the fog preset (0.6), then ] twice to 1.0.
    press("0")
    time.sleep(ws.BLEND_SECONDS + 1)
    watch_fog("fogpreset_kept")  # (box.fog is 1.0 from F1: the preset keeps it)
    for _ in range(len(ws.FOG_STEPS)):
        press("left_bracket")
    box.fog = None  # as at a fresh start: the preset's own fog
    press("0")
    time.sleep(ws.BLEND_SECONDS + 1)
    watch_fog("fogpreset_own")
    press("right_bracket")
    watch_fog("fogpreset_up1")
    press("right_bracket")
    watch_fog("fogpreset_up2")
    press("right_bracket")
    watch_fog("fogpreset_up3_max")

    # F3: a preset key after fog set: fog kept?
    press("5")  # rain
    time.sleep(ws.BLEND_SECONDS + 1)
    r = watch_fog("rain_after_fog1")
    if r["fog_asked"] is not None and r["fog_asked"] < 0.95:
        problem(f"rain key dropped the fog set by ]: {r['fog_asked']}")

    # F4: weather changing on its own (O) with the sandbox's tick, 20 s: does the fog stay thick?
    press("o")
    t0 = time.monotonic()
    trace = []
    while time.monotonic() - t0 < 20:
        box.tick()
        box.show()
        trace.append((round(time.monotonic() - t0, 1), *fog_now(weather())))
        time.sleep(0.2)
    r = watch_fog("changing_on_own_20s", 1.0)
    note({"part": "F", "label": "changing trace", "trace": trace[::5]})
    if r["fog_asked"] is not None and r["fog_asked"] < 0.95:
        problem(f"with the weather changing on its own the fog set by ] fell to {r['fog_asked']}")
    press("p")

    # F5: fast presses: [ x6 then ] x6 with no wait.
    for _ in range(6):
        press("left_bracket")
    time.sleep(3)
    for _ in range(6):
        press("right_bracket")
    r = watch_fog("fast_presses", 5.0)
    if r["fog_asked"] is not None and abs(r["fog_asked"] - 1.0) > 1e-3:
        problem(f"fast ] presses ended at {r['fog_asked']}")

    # F6: higher views and other times, fog 1.0.
    press("2")
    time.sleep(ws.BLEND_SECONDS + 1)
    for key, label in (("x", "view_30m"), ("x", "view_300m"), ("h", "view_street")):
        press(key)
        time.sleep(1.5)
        watch_fog("dense_" + label, 2.0)
    for key, label in (("f6", "sunset"), ("f8", "night"), ("f4", "noon")):
        press(key)
        watch_fog("dense_" + label, 3.0)
    # And the same times with no fog, for comparison.
    for _ in range(6):
        press("left_bracket")
    for key, label in (("f6", "sunset"), ("f8", "night"), ("f4", "noon")):
        press(key)
        watch_fog("none_" + label, 3.0)

    # Part W: weird keys.
    keys = [k for k, _, _, _ in plan if k not in ("k", "l")]
    rng = random.Random(467)
    errors = 0
    t0 = time.monotonic()
    for n in range(400):
        key = rng.choice(keys)
        try:
            press(key)
        except RuntimeError as e:
            if "closed the connection" in str(e):
                problem(f"W: the editor closed after {n} presses (last {key})")
                raise
            errors += 1
            problem(f"W: press {n} ({key}): {e}"[:300])
        if n % 10 == 0:
            box.tick()
        if rng.random() < 0.2:
            time.sleep(rng.uniform(0.0, 1.5))
        if n % 25 == 0:
            w = weather()
            text = json.dumps(w)
            if "NaN" in text or "Infinity" in text:
                problem(f"W: odd value in get_weather after {n} presses: {text[:300]}")
            p = tool("get_player")
            pos = p.get("position") or [0, 0, 0]
            if any(not math.isfinite(v) for v in pos) or (p.get("playing") and pos[1] < box.town_h - 80):
                problem(f"W: player at {pos} after {n} presses (town at {box.town_h})")
            note({"part": "W", "n": n, "key": key, "player": pos, "carried": p.get("carried_by"),
                  "gpu_ms": tool("get_engine_info").get("gpu", {}).get("frame_ms"),
                  "weather": (w.get("weather") or {})})
        if n in (100, 200, 300, 399):
            snap(f"weird_{n}")
    note({"part": "W", "done": True, "seconds": round(time.monotonic() - t0), "errors": errors})
finally:
    note({"part": "end", "problems": problems})
    print("fog_hunt: done,", len(problems), "problems", flush=True)
    try:
        editor.close()
    except Exception:  # noqa: BLE001
        editor.kill()
