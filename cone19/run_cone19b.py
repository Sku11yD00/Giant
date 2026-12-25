"""cone19: set NEW_PKG (the lamp shadow PR's unzipped package). Lanterns in a gale, in and out in all 19 weathers,
the night town and the tower."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
NEW = os.path.abspath(os.environ["NEW_PKG"])
OUT = os.path.join(HERE, "out"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_cone19.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
BEGAN = time.time()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
def run(tag, name, cmd, pkg, minutes, more=None):
    left = (time.mktime(time.strptime(time.strftime("%Y-%m-%d ") + os.environ["END_AT"], "%Y-%m-%d %H:%M")) - time.time()) / 60
    if left < 1.5: say(tag, name, "NO TIME LEFT"); return
    minutes = min(minutes, left)
    o = os.path.join(OUT, tag); os.makedirs(o, exist_ok=True); t0 = time.time()
    with open(os.path.join(o, name + "_run.txt"), "w") as fo, open(os.path.join(o, name + "_err.txt"), "w") as fe:
        pr = subprocess.Popen(cmd, cwd=pkg, env=dict(env, **(more or {})), stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=minutes * 60)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    n = resets()
    say(tag, name, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
    if n: say("STOP"); sys.exit(1)
    for f in glob.glob(os.path.join(pkg, "screenshots", "io_*.png")) + glob.glob(os.path.join(pkg, "screenshots", "sky_*.png")) + glob.glob(os.path.join(pkg, "screenshots", "*wood*.png")):
        if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f)))
    for d in ("indoor_outdoor_out", "skyscraper_out"):
        d = os.path.join(pkg, d, "rows.jsonl")
        if os.path.isfile(d) and os.path.getmtime(d) >= t0: shutil.copy(d, os.path.join(o, name + "_rows.jsonl"))
say("begin", time.strftime("%H:%M:%S"))
for f in glob.glob(os.path.join(HERE, "tools", "*.py")): shutil.copy(f, NEW)  # the PR's own tools
for f in ("indoor_outdoor_probe.py", "lantern_gale.py", "wood_cost.py"): shutil.copy(os.path.join(HERE, f), NEW)
exe = os.path.join(NEW, "giant_editor.exe")
run("new", "tower", [sys.executable, "skyscraper_cull_probe.py", exe, "B", "L", "E", "--muted"], NEW, 4)
run("new", "night_few", [sys.executable, "night_gate.py", exe, "--muted"], NEW, 6)
run("new", "weathers2", [sys.executable, "indoor_outdoor_probe.py", exe, "W", "--muted"], NEW, 6, {"IO_ONLY": "sunset,dusk_lamp,night_rain_lamp,night_snow"})
run("new", "wood", [sys.executable, "wood_cost.py", exe], NEW, 5)
run("new", "inside_out", [sys.executable, "indoor_outdoor_probe.py", exe, "O", "--muted"], NEW, 8)
say("ALLDONE", time.strftime("%H:%M:%S"))
