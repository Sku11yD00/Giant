"""expo1: what auto exposure meters in a wood (the foliage thread's ground scene, its package chop31) and in the
grey-box house (build-1854b8c6). Silent. Pictures: <package>\\expo_out\\expo_*.png, run.txt beside them."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__))
D = r"C:\Users\gagem\Downloads\giant-editor-windows"
RUNS = [("wood", os.path.join(D, "chop31"), ["wood", os.path.join(D, "chop3", "pkg", "maple2", "SM_GV_Maple_Vol_3_Tree_A_low.assembly")]),
        ("house", os.path.join(D, "build-1854b8c6"), ["house"])]
log = open(os.path.join(HERE, "run_expo1.log"), "w")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
def resets(since):
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return r.stdout.strip()
say("begin", time.strftime("%H:%M:%S"))
for name, pkg, args in RUNS:
    exe = os.path.join(pkg, "giant_editor.exe")
    if not os.path.exists(exe) or (name == "wood" and not os.path.exists(args[1])):
        say(name, "MISSING", exe, args); continue
    shutil.copy(os.path.join(HERE, "expo_probe.py"), pkg)
    out = os.path.join(pkg, "expo_out"); os.makedirs(out, exist_ok=True)
    for f in glob.glob(os.path.join(pkg, "screenshots", "expo_*.png")): os.remove(f)
    env = dict(os.environ); env["SDL_AUDIO_DRIVER"] = "dummy"; env.pop("GIANT_SHADER_DIR", None)
    since = time.strftime("%Y-%m-%dT%H:%M:%S"); t0 = time.time()
    with open(os.path.join(out, "run.txt"), "w") as fo, open(os.path.join(out, "err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, "expo_probe.py", exe] + args, cwd=pkg, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=330)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    n = 0
    for f in glob.glob(os.path.join(pkg, "screenshots", "expo_*.png")):
        shutil.move(f, os.path.join(out, os.path.basename(f))); n += 1
    say(name, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "pictures", n, "driver resets", resets(since), time.strftime("%H:%M:%S"))
say("ALLDONE", time.strftime("%H:%M:%S"))
