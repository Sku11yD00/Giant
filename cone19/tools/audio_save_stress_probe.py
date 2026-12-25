#!/usr/bin/env python3
"""Audio and game saves stress probe: tries to break sound and saving, and to find where they stall
a frame. Sections (each can be run alone):
  A  sounds: 256 loaded (the 257th refused), broken and empty WAV files refused, a two minute one
  B  plays: 2,000 sounds played as fast as commands go in a walled town (echo rays), then 500 with
     no rays, sounds 20 km off, rates at both ends, loudness at the most, a 1000x giant speaking;
     voices, dropped and stolen plays, the mixer's peak; frames timed
  C  saves: a world with a town knocked down, craters, walkers and ragdolls saved to 20 slots, each
     timed; loaded back ten rounds; a save begun while one runs, a load while saving, a slot deleted
     while it loads; list_saves over them; memory over the rounds
  D  bad saves: a slot's manifest cut short, a chunk file filled with noise, a slot folder emptied:
     each load refused with a reason and the game as it was; autosave every second for 20 s
One row a step to audio_save_stress_out/steps.jsonl, as the other stress probes.

    python audio_save_stress_probe.py giant_editor [sections] [--backend null --hidden ...]"""
import json
import math
import os
import random
import shutil
import struct
import sys
import tempfile
import time
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_common import Editor  # noqa: E402

# Silent on a real machine: these probes play test tones at extreme loudness and rates, fell towers and
# walk crowds. The mixer still runs (SDL's dummy device pulls it); only the speakers are left out.
# PROBE_SOUND=1 lets it be heard.
if os.environ.get("PROBE_SOUND") != "1":
    os.environ["SDL_AUDIO_DRIVER"] = "dummy"


def write_wav(path, seconds, hz=220.0, rate=48000):
    n = int(seconds * rate)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"".join(struct.pack("<h", int(12000 * math.sin(2 * math.pi * hz * i / rate) * min(1.0, (n - i) / 2400.0)))
                               for i in range(n)))


def rss_mb(pid):
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return round(int(line.split()[1]) / 1024)
    except OSError:
        pass
    try:
        import psutil  # type: ignore
        return round(psutil.Process(pid).memory_info().rss / 2**20)
    except Exception:  # noqa: BLE001
        return None


def main() -> int:
    exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "giant_editor.exe")
    options, letters, args = [], [], sys.argv[2:]
    for i, a in enumerate(args):
        if a.startswith("--"):
            options.append(a)
        elif i > 0 and args[i - 1] in ("--backend", "--frames"):
            options.append(a)
        else:
            letters.append(a)
    sections = set("".join(letters).upper()) or set("ABCD")
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "audio_save_stress_out")
    os.makedirs(out, exist_ok=True)
    editor = Editor(exe, options, "audio_save_stress_probe", timeout=7200, cwd=here)
    tool = editor.tool
    pid = editor.process.pid
    log = open(os.path.join(out, "steps.jsonl"), "a", encoding="utf-8")
    failures = []
    state = {"recorded": tool("get_engine_info")["frame_times"]["recorded"]}
    rng = random.Random(4)

    def frames_since():
        ft = tool("get_engine_info", {"phases_since": state["recorded"], "phases_over_ms": 20.0})["frame_times"]
        new = ft["recorded"] - state["recorded"]
        for frame in (ft.get("phases") or {}).get("slow", []):
            if state.get("slow") is None or frame["ms"] > state["slow"]["ms"]:
                state["slow"] = frame
        state["recorded"] = ft["recorded"]
        recent = ft["recent_ms"]
        state["cut"] = new > len(recent)
        return recent[-new:] if 0 < new <= len(recent) else (recent if new > 0 else [])

    def row(step, cmd_ms=None, times=None, extra=None):
        r = {"step": step, "cmd_ms": None if cmd_ms is None else round(cmd_ms, 2)}
        if times:
            s = sorted(times)
            r.update({"frames": len(times), "worst_ms": round(s[-1], 2),
                      "p99_ms": round(s[min(len(s) - 1, int(len(s) * 0.99))], 2),
                      "avg_ms": round(sum(s) / len(s), 2), "over25": sum(1 for t in s if t > 25.0)})
            if state.get("cut"):
                r["frames_cut"] = True  # (more frames than the editor keeps: the last 240)
        slow, state["slow"] = state.get("slow"), None
        if slow and times:
            top = sorted(slow["phases"].items(), key=lambda kv: -kv[1])[:7]
            r["slowest"] = {"ms": round(slow["ms"], 1), "phases": {k: round(v, 1) for k, v in top if v >= 0.3}}
        r["rss_mb"] = rss_mb(pid)
        if extra:
            r.update(extra)
        log.write(json.dumps(r) + "\n")
        log.flush()
        print("audsave:", json.dumps(r), flush=True)
        return r

    def timed(step, name, arguments=None, expect_fail=False, frames=0, keep=()):
        frames_since()
        t0 = time.perf_counter()
        result, err = None, None
        try:
            result = tool(name, arguments)
        except Exception as e:  # noqa: BLE001
            err = str(e)
        ms = (time.perf_counter() - t0) * 1000
        if err and not expect_fail:
            failures.append(f"{step}: {err[:300]}")
        if not err and expect_fail:
            failures.append(f"{step}: not refused")
        editor.hover(frames)
        e = {}
        if err:
            e["error"] = err[:300]
        if isinstance(result, dict):
            for k in keep:
                if k in result:
                    e[k] = result[k]
        row(step, ms, frames_since(), e)
        return result

    def safe(label, fn):
        try:
            fn()
        except Exception as e:  # noqa: BLE001
            failures.append(f"{label}: {e}")
            print("audsave: FAILED", label, e, flush=True)


    info = tool("get_engine_info")
    print("audsave: backend", info["backend"], flush=True)
    tmp = tempfile.mkdtemp(prefix="giant_audsave_")
    timed("ground", "create_terrain", {"from": [-256, -256], "to": [256, 256], "samples": 64})
    tool("set_camera", {"position": [0, 8, -25], "look_at": [0, 1, 0]})

    def audio():
        a = tool("get_audio")
        return {"voices": a.get("voices"), "dropped": a.get("dropped"), "stolen": a.get("stolen"),
                "peak": a.get("peak"), "played": a.get("played"), "sounds": len(a.get("sounds", []))}

    if "A" in sections:
        def a():
            long = os.path.join(tmp, "long.wav")
            write_wav(long, 120.0)
            timed("wav_two_minutes", "load_sound", {"name": "long", "path": long, "auto_lips": True}, frames=240, keep=("seconds", "lip_sync"))
            bad = os.path.join(tmp, "bad.wav")
            with open(bad, "wb") as f:
                f.write(os.urandom(4096))
            timed("wav_noise", "load_sound", {"name": "bad0", "path": bad}, expect_fail=True)
            with open(bad, "wb") as f:
                f.write(b"")
            timed("wav_empty", "load_sound", {"name": "bad1", "path": bad}, expect_fail=True)
            with open(bad, "wb") as f:  # a header that claims far more data than the file has
                f.write(b"RIFF" + struct.pack("<I", 0x7FFFFFF0) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 96000, 2, 16)
                        + b"data" + struct.pack("<I", 0x7FFFFF00) + b"\0" * 64)
            timed("wav_lying_header", "load_sound", {"name": "bad2", "path": bad}, frames=10, keep=("seconds",))  # (what there is of it is read)
            timed("wav_missing", "load_sound", {"name": "bad3", "path": os.path.join(tmp, "none.wav")}, expect_fail=True)
            frames_since()
            t0 = time.perf_counter()
            made = 0
            for k in range(240):
                p = os.path.join(tmp, f"s{k}.wav")
                write_wav(p, 0.25, 110.0 + 5 * k)
                try:
                    tool("load_sound", {"name": f"s{k}", "path": p, "auto_lips": False})
                    made += 1
                except RuntimeError:
                    break
            row("sounds_loaded", (time.perf_counter() - t0) * 1000, frames_since(), dict(audio(), made=made))
            # Past the most: each refused, none crash.
            over = 0
            for k in range(240, 280):
                p = os.path.join(tmp, f"s{k}.wav")
                write_wav(p, 0.1)
                try:
                    tool("load_sound", {"name": f"s{k}", "path": p, "auto_lips": False})
                except RuntimeError:
                    over += 1
            row("sounds_past_most", None, frames_since(), dict(audio(), refused=over))
            if audio()["sounds"] > 256:
                failures.append("more than 256 sounds are kept")
        safe("A", a)

    if "B" in sections:
        def b():
            # A walled town for the echo rays: 100 fixed houses.
            tool("create_entities", {"entities": [
                {"name": f"house{k}", "shape": "cube", "body": "fixed",
                 "position": [(k % 10 - 4.5) * 20, 4, (k // 10 - 4.5) * 20], "scale": [10, 8, 10]} for k in range(100)]})
            tool("simulate", {"on": True})
            editor.hover(60)
            for label, count, rays in (("plays_2000_rays", 2000, 64), ("plays_500_no_rays", 500, 0), ("plays_300_most_rays", 300, 256)):
                frames_since()
                t0 = time.perf_counter()
                worst = 0.0
                for k in range(count):
                    c0 = time.perf_counter()
                    tool("play_sound", {"at": [rng.uniform(-100, 100), rng.uniform(0.5, 20), rng.uniform(-100, 100)],
                                        "sound": "gunshot" if k % 2 else "tone", "loudness": rng.choice([1, 10, 100]), "rays": rays})
                    worst = max(worst, (time.perf_counter() - c0) * 1000)
                row(label, (time.perf_counter() - t0) * 1000, frames_since(), dict(audio(), worst_call_ms=round(worst, 1)))
            editor.hover(240)
            row("plays_after", None, frames_since(), audio())
            timed("play_20km", "play_sound", {"at": [20000, 100, 0], "loudness": 10000, "max_distance": 20000}, frames=30)
            timed("play_far_past_range", "play_sound", {"at": [9.0e7, 0, 0], "loudness": 10000}, frames=10)
            timed("play_slowest", "play_sound", {"at": [0, 2, 0], "rate": 0.125, "loudness": 10000}, frames=30)
            timed("play_fastest", "play_sound", {"at": [0, 2, 0], "rate": 4, "loudness": 10000}, frames=30)
            timed("play_at_camera", "play_sound", {"at": [0, 8, -25], "loudness": 10000}, frames=30)
            timed("play_underground", "play_sound", {"at": [0, -500, 0], "loudness": 100}, frames=10)
            for bad in ({"at": [float("nan"), 0, 0]}, {"at": [0, 0, 0], "loudness": -1}, {"at": [0, 0, 0], "sound": "no such"}):
                try:
                    tool("play_sound", bad)
                    failures.append(f"play_sound {bad} not refused")
                except (RuntimeError, ValueError):
                    pass
            g = tool("create_entity", {"shape": "cube", "position": [0, 1, 30], "scale": [0.5, 1.8, 0.5], "body": "none"})["id"]
            try:
                tool("grow", {"id": g, "size": 1000, "seconds": 0})
                editor.hover(10)
                timed("giant_speaks", "speak", {"id": g}, frames=60)
            except RuntimeError as e:
                row("giant_speaks", None, None, {"error": str(e)[:200]})
            m = audio()
            row("audio_end", None, frames_since(), m)
            if m["peak"] is not None and not math.isfinite(m["peak"]):
                failures.append(f"the mixer's peak is not finite: {m['peak']}")
            if m["voices"] is not None and m["voices"] > 64:
                failures.append(f"more than 64 voices: {m['voices']}")
            tool("simulate", {"on": False})
        safe("B", b)

    world = os.path.join(tmp, "world")

    def save_state():
        s = tool("get_save")
        return {k: s.get(k) for k in ("doing", "slot", "error", "saves", "autosaves", "loads", "written", "cells", "bodies", "walkers", "ragdolls")}

    def wait_idle(limit=600):
        for _ in range(limit):
            if tool("get_save").get("doing", "") == "":
                return True
            editor.hover(2)
        failures.append("a save or load did not finish in time")
        return False

    if "C" in sections or "D" in sections:
        def setup():
            # A town of breakable towers, some knocked down; craters; walkers.
            tool("create_kit", {"name": "tower", "pieces": [
                {"name": f"b{x}{z}{y}", "shape": "cube", "position": [x * 1.0, 0.5 + y * 1.0, z * 1.0], "scale": [1, 1, 1]}
                for x in range(2) for z in range(2) for y in range(8)], "breakable": True})
            tool("create_entities", {"entities": [
                {"name": f"t{k}", "kit": "tower", "position": [(k % 12 - 5.5) * 12, 0, 40 + (k // 12) * 12]} for k in range(144)]})
            walkers = [tool("create_entity", {"shape": "cube", "position": [-40 + k, 0.9, -40], "scale": [0.5, 1.8, 0.5], "body": "none"})["id"]
                       for k in range(40)]
            timed("save_world", "save_world", {"folder": world})
            tool("simulate", {"on": True})
            editor.hover(30)
            for k in range(12):
                tool("impact", {"point": [(k % 4 - 1.5) * 30, 2, 50 + (k // 4) * 40], "radius": 14, "impulse": 2e5})
                editor.hover(10)
            for k in range(8):
                try:
                    tool("dent_ground", {"point": [-100 + k * 20, 0, -100], "radius": 6, "depth": 1.5})
                except RuntimeError:
                    break
            for k, w in enumerate(walkers):
                try:
                    tool("walk_to", {"id": w, "to": [-40 + k, 0, 20]})
                except RuntimeError:
                    pass
            editor.hover(240)
            ph = tool("get_physics")
            row("setup_done", None, frames_since(), {k: ph.get(k) for k in ("bodies", "loose", "rubble", "broken", "active")})
        safe("setup", setup)

    if "C" in sections:
        def c():
            for k in range(20):
                timed(f"save_{k}", "save_game", {"slot": f"slot{k}", "wait": True}, frames=5)
                if k % 5 == 4:
                    row(f"save_state_{k}", None, None, save_state())
            timed("save_same_slot_again", "save_game", {"slot": "slot19", "wait": True}, frames=5)
            timed("list_saves_20", "list_saves", frames=5)
            for k in range(10):
                timed(f"load_{k}", "load_game", {"slot": f"slot{k % 3}", "wait": True}, frames=60)
            row("after_loads", None, frames_since(), save_state())
            # Things begun on top of each other: each refused or queued, none crash, and all ends idle.
            for label, first, second in (("save_while_saving", ("save_game", {"slot": "aa"}), ("save_game", {"slot": "bb"})),
                                         ("load_while_saving", ("save_game", {"slot": "aa"}), ("load_game", {"slot": "slot0"})),
                                         ("delete_while_loading", ("load_game", {"slot": "slot1"}), ("delete_save", {"slot": "slot1"})),
                                         ("save_while_loading", ("load_game", {"slot": "slot2"}), ("save_game", {"slot": "slot2"})),
                                         ("close_while_loading", ("load_game", {"slot": "slot3"}), ("close_game", {}))):
                frames_since()
                out = {}
                for name, arguments in (first, second):
                    try:
                        tool(name, arguments)
                        out[name] = "ok"
                    except RuntimeError as e:
                        out[name] = str(e)[:120]
                wait_idle()
                editor.hover(30)
                row(label, None, frames_since(), dict(save_state(), calls=out))
            for bad in ("", "..", "../x", "a/b", "con", "x" * 300, "slot\0"):
                try:
                    tool("save_game", {"slot": bad, "wait": True})
                    if not os.path.isdir(os.path.join(world, "saves", bad)) or bad in ("..", "../x", "a/b"):
                        failures.append(f"save_game to slot {bad!r} not refused")
                except (RuntimeError, ValueError):
                    pass
            row("bad_slot_names", None, frames_since(), save_state())
        safe("C", c)

    if "D" in sections:
        def d():
            timed("save_good", "save_game", {"slot": "good", "wait": True}, frames=5)
            folder = os.path.join(world, "saves")
            src = os.path.join(folder, "good")
            files = sorted(os.path.relpath(os.path.join(d, f), src) for d, _, fs in os.walk(src) for f in fs) if os.path.isdir(src) else []
            row("save_files", None, None, {"files": len(files), "names": files[:8]})
            manifest = "save.json" if "save.json" in files else None
            chunk = next((f for f in files if f != manifest), None)
            cases = []
            if manifest:
                def cut(dst):
                    p = os.path.join(dst, manifest)
                    data = open(p, "rb").read()
                    open(p, "wb").write(data[:len(data) // 2])
                cases.append(("manifest_cut_short", cut))
                def noise_manifest(dst):
                    open(os.path.join(dst, manifest), "wb").write(os.urandom(2048))
                cases.append(("manifest_noise", noise_manifest))
                def none(dst):
                    os.remove(os.path.join(dst, manifest))
                cases.append(("manifest_gone", none))
            if chunk:
                def noise(dst):
                    p = os.path.join(dst, chunk)
                    open(p, "wb").write(os.urandom(max(64, os.path.getsize(p))))
                cases.append(("chunk_noise", noise))
                def cut_chunk(dst):
                    p = os.path.join(dst, chunk)
                    data = open(p, "rb").read()
                    open(p, "wb").write(data[:max(1, len(data) // 3)])
                cases.append(("chunk_cut_short", cut_chunk))
                def gone(dst):
                    os.remove(os.path.join(dst, chunk))
                cases.append(("chunk_gone", gone))
            for label, spoil in cases:
                dst = os.path.join(folder, label)
                shutil.copytree(src, dst)
                spoil(dst)
                r = timed(label, "load_game", {"slot": label, "wait": True}, expect_fail=True, frames=20)
                wait_idle()
            timed("load_no_such_slot", "load_game", {"slot": "never", "wait": True}, expect_fail=True)
            timed("list_saves_spoiled", "list_saves", frames=5)
            timed("load_good_after", "load_game", {"slot": "good", "wait": True}, frames=60)
            # Autosave every second while simulating: the frames while it saves.
            tool("simulate", {"on": True})
            try:
                tool("play", {"on": True})
            except RuntimeError:
                pass
            before = tool("get_save").get("autosaves", 0)
            tool("set_autosave", {"seconds": 1})
            frames_since()
            for k in range(5):
                editor.hover(240)
                row(f"autosave_{k}", None, frames_since(), dict(save_state(), playing=tool("get_player").get("playing")))
            tool("set_autosave", {"seconds": 0})
            s_ = tool("get_save")
            if s_.get("autosaves", 0) < before + 5:
                failures.append(f"autosave every second saved {s_.get('autosaves', 0) - before} times in 1,200 frames of play (autosave_error {s_.get('autosave_error')!r})")
        safe("D", d)

    row("end", None, frames_since())
    print("audsave: failures", len(failures), flush=True)
    for f in failures:
        print("audsave: FAIL", f, flush=True)
    editor.close()
    shutil.rmtree(tmp, ignore_errors=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
