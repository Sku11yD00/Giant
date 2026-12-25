"""cone18: set OLD_PKG and NEW_PKG (the unzipped editors: main 4228c5b's and PR 632's package). Settling in both,
then the night town with few and with all lamps casting, and swinging lanterns in a gale, in the new one."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
OLD, NEW = os.path.abspath(os.environ["OLD_PKG"]), os.path.abspath(os.environ["NEW_PKG"])
OUT = os.path.join(HERE, "out"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_cone18.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
BEGAN = time.time()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
def run(tag, name, cmd, pkg, minutes):
    o = os.path.join(OUT, tag); os.makedirs(o, exist_ok=True); t0 = time.time()
    with open(os.path.join(o, name + "_run.txt"), "w") as fo, open(os.path.join(o, name + "_err.txt"), "w") as fe:
        pr = subprocess.Popen(cmd, cwd=pkg, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=minutes * 60)
        except subprocess.TimeoutExpired: rc = "HUNG"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    n = resets()
    say(tag, name, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
    if n or rc == "HUNG": say("STOP"); sys.exit(1)
    for f in glob.glob(os.path.join(pkg, "screenshots", "io_S_end*.png")) + glob.glob(os.path.join(pkg, "screenshots", "io_G_*.png")):
        shutil.copy(f, os.path.join(o, os.path.basename(f))); os.remove(f)
    d = os.path.join(pkg, "indoor_outdoor_out", "rows.jsonl")
    if name == "settle" and os.path.isfile(d): shutil.copy(d, os.path.join(o, "settle_rows.jsonl")); os.remove(d)
say("begin", time.strftime("%H:%M:%S"))
for pkg in (OLD, NEW): shutil.copy(os.path.join(HERE, "indoor_outdoor_probe.py"), pkg)
for f in ("night_all.py", "lantern_gale.py"): shutil.copy(os.path.join(HERE, f), NEW)
exe = os.path.join(NEW, "giant_editor.exe")
run("old", "settle", [sys.executable, "indoor_outdoor_probe.py", os.path.join(OLD, "giant_editor.exe"), "S", "--muted"], OLD, 6)
run("new", "settle", [sys.executable, "indoor_outdoor_probe.py", exe, "S", "--muted"], NEW, 6)
sb = os.path.join(NEW, "sandbox.py"); keep = open(sb, "rb").read()
shutil.copy(os.path.join(HERE, "sandbox_cast.py"), sb)
try: run("new", "lantern_gale", [sys.executable, "lantern_gale.py", exe, "--muted"], NEW, 3)
finally: open(sb, "wb").write(keep)
run("new", "night_few", [sys.executable, "night_gate.py", exe, "--muted"], NEW, 6)
run("new", "night_all", [sys.executable, "night_all.py", exe, "--muted"], NEW, 6)
say("ALLDONE", time.strftime("%H:%M:%S"))
