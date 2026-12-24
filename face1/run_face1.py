"""face1: PR 597 head 3aa833a package (per-face light for thin voxels + passed-by rule) vs the old package.
Run from the giant-editor-windows folder: python face1\\run_face1.py  (needs face1\\pkg = the new package unzipped)."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
NEW = os.path.join(HERE, "pkg"); OLD = os.path.join(ROOT, "shade4", "pkg")
CUBE = os.path.join(ROOT, "shade3", "shade2_probe.py"); COST = os.path.join(HERE, "gi_cost_probe.py")
OUT = os.path.join(HERE, "out"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_face1.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
env = dict(os.environ, SDL_AUDIO_DRIVER="dummy"); env.pop("GIANT_SHADER_DIR", None); env.pop("IO_ONLY", None)
def run(name, args, cwd, timeout, extra=None):
    e = dict(env, **(extra or {})); t0 = time.time()
    with open(os.path.join(OUT, name + "_run.txt"), "w") as fo, open(os.path.join(OUT, name + "_err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, "-I"] + args if args[0].endswith(".py") and cwd is None else [sys.executable] + args,
                              cwd=cwd, env=e, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=timeout)
        except subprocess.TimeoutExpired: rc = "HUNG"; pr.kill()
    say(name, "rc", rc, round((time.time() - t0) / 60, 1), "min", time.strftime("%H:%M:%S"))
say("start", time.strftime("%H:%M:%S"), "new pkg exists", os.path.exists(os.path.join(NEW, "giant_editor.exe")))
run("cube_new", [CUBE, NEW, os.path.join(OUT, "cube_new"), "NEW"], None, 15 * 60)
for f in glob.glob(os.path.join(NEW, "screenshots", "io_*.png")): os.remove(f)
shutil.rmtree(os.path.join(NEW, "indoor_outdoor_out"), ignore_errors=True)
run("house_new", ["indoor_outdoor_probe.py", "giant_editor.exe", "L", "W", "--muted"], NEW, 30 * 60, {"IO_ONLY": "noon"})
d = os.path.join(OUT, "house_new"); os.makedirs(d, exist_ok=True)
for f in glob.glob(os.path.join(NEW, "screenshots", "io_*.png")): shutil.move(f, d)
if os.path.isdir(os.path.join(NEW, "indoor_outdoor_out")): shutil.move(os.path.join(NEW, "indoor_outdoor_out"), os.path.join(d, "indoor_outdoor_out"))
run("cost_old", [COST, OLD, os.path.join(OUT, "cost_old.json"), "OLD"], None, 15 * 60)
run("cost_new", [COST, NEW, os.path.join(OUT, "cost_new.json"), "NEW"], None, 15 * 60)
say("ALLDONE", time.strftime("%H:%M:%S"))
