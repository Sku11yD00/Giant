"""cone33: the last look at PR 663's own package (nothing overridden). Set NEW_PKG (the unzipped package) and END_AT (HH:MM)."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
log = open(os.path.join(HERE, "run_cone33.log"), "a"); BEGAN = time.time()
END = time.mktime(time.strptime(time.strftime("%Y-%m-%d ") + os.environ["END_AT"], "%Y-%m-%d %H:%M"))
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
for f in glob.glob(os.path.join(HERE, "*.py")):
    if "run_" not in f: shutil.copy(f, NEW)
say("begin", time.strftime("%H:%M:%S"))
env = {k: v for k, v in os.environ.items() if k != "GIANT_SHADER_DIR"}; env["SDL_AUDIO_DRIVER"] = "dummy"
for v, probe, most in (("SEALED", "tunnel_light_probe.py", 4), ("PLACES", "places.py", 3), ("HAZE", "indoor_haze_probe.py", 8)):
    left = (END - time.time()) / 60
    if left < 2: say(v, "NO TIME LEFT"); break
    o = os.path.join(HERE, "out", v); os.makedirs(o, exist_ok=True); t0 = time.time()
    with open(os.path.join(o, "run.txt"), "w") as fo, open(os.path.join(o, "err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, probe, EXE, "--muted"], cwd=NEW, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=min(most, left) * 60)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f)))
    n = resets(); say(v, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
    if n: say("STOP"); break
say("ALLDONE", time.strftime("%H:%M:%S"))
