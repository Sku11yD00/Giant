"""expo2: the package with the bright part kept (exposure_bright): off against on in the wood and the house, then
the tunnel, places and haze checks as they are. Set NEW_PKG to the unzipped package. Silent.
Results: NEW_PKG\\expo2_out\\<part>\\run.txt and pictures."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
MAPLE = r"C:\Users\gagem\Downloads\giant-editor-windows\chop3\pkg\maple2\SM_GV_Maple_Vol_3_Tree_A_low.assembly"
log = open(os.path.join(HERE, "run_expo2.log"), "w"); BEGAN = time.time(); END = BEGAN + 22 * 60
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
for f in glob.glob(os.path.join(HERE, "*.py")):
    if "run_" not in f: shutil.copy(f, NEW)
say("begin", time.strftime("%H:%M:%S"), EXE, os.path.exists(EXE))
env = {k: v for k, v in os.environ.items() if k != "GIANT_SHADER_DIR"}; env["SDL_AUDIO_DRIVER"] = "dummy"
PARTS = (("WOOD", ["expo2_probe.py", EXE, "wood", MAPLE], 5), ("HOUSE", ["expo2_probe.py", EXE, "house"], 5),
         ("SEALED", ["tunnel_light_probe.py", EXE, "--muted"], 4), ("PLACES", ["places.py", EXE, "--muted"], 3), ("HAZE", ["indoor_haze_probe.py", EXE, "--muted"], 8))
ONLY = os.environ.get("ONLY", "").split(",") if os.environ.get("ONLY") else None
for v, args, most in PARTS:
    if ONLY and v not in ONLY: continue
    left = (END - time.time()) / 60
    if left < 2: say(v, "NO TIME LEFT"); break
    o = os.path.join(NEW, "expo2_out", v); os.makedirs(o, exist_ok=True); t0 = time.time()
    with open(os.path.join(o, "run.txt"), "w") as fo, open(os.path.join(o, "err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable] + args, cwd=NEW, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=min(most, left) * 60)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    k = 0
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f))); k += 1
    n = resets(); say(v, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "pictures", k, "driver resets", n, time.strftime("%H:%M:%S"))
    if n: say("STOP"); break
say("ALLDONE", time.strftime("%H:%M:%S"))
