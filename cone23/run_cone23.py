"""cone23: set NEW_PKG (PR 663's unzipped package) and END_AT (HH:MM, local: nothing runs past it). Tunnels, the haze
indoors, fog, blizzard and storm in and out of the house, lamplight from inside out, the tower in every weather, the dungeon walk."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
NEW = os.path.abspath(os.environ["NEW_PKG"])
OUT = os.path.join(HERE, "out"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_cone23.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
BEGAN = time.time()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
END = time.mktime(time.strptime(time.strftime("%Y-%m-%d ") + os.environ["END_AT"], "%Y-%m-%d %H:%M"))
def run(name, cmd, minutes, more=None):
    left = (END - time.time()) / 60
    if left < 1.5: say(name, "NO TIME LEFT"); return
    o = os.path.join(OUT, name); os.makedirs(o, exist_ok=True); t0 = time.time()
    with open(os.path.join(o, "run.txt"), "w") as fo, open(os.path.join(o, "err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable] + cmd[:1] + [EXE] + cmd[1:] + ["--muted"], cwd=NEW, env=dict(env, **(more or {})), stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=min(minutes, left) * 60)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    n = resets()
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f)))
    for d in ("indoor_outdoor_out", "skyscraper_out", "dungeon_out"):
        d = os.path.join(NEW, d, "rows.jsonl")
        if os.path.isfile(d) and os.path.getmtime(d) >= t0: shutil.copy(d, os.path.join(o, "rows.jsonl"))
    say(name, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
    if n: say("STOP"); sys.exit(1)
EXE = os.path.join(NEW, "giant_editor.exe")
for f in glob.glob(os.path.join(HERE, "tools", "*.py")): shutil.copy(f, NEW)  # the PR's own tools
say("begin", time.strftime("%H:%M:%S"))
run("tunnel", ["tunnel_light_probe.py"], 5)
run("haze", ["indoor_haze_probe.py"], 11)
run("weathers", ["indoor_outdoor_probe.py", "W"], 6, {"IO_ONLY": "noon,fog,blizzard,storm,night_lamp"})
run("tower", ["skyscraper_cull_probe.py", "B", "E"], 8)
run("dungeon", ["dungeon_walk_probe.py"], 5)
run("inside_out", ["indoor_outdoor_probe.py", "O"], 6)
say("ALLDONE", time.strftime("%H:%M:%S"))
