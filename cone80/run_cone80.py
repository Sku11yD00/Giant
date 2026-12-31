"""PR 734's bounce light shaders against main's (793bfbdb) in PR 734's own package, and against the light pass with its voxels kept at hand (CUT), in turn: NEW_PKG = pkg734."""
from concurrent.futures import ThreadPoolExecutor
import glob, json, os, shutil, statistics, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
SLANGC = os.path.join(ROOT, "face5", "ci_slang", "bin", "slangc.exe"); assert os.path.exists(SLANGC) and os.path.exists(EXE)
MAPLE = r"C:\Users\gagem\Downloads\giant-editor-windows\chop3\pkg\maple2\SM_GV_Maple_Vol_3_Tree_A_low.assembly"
SPECS = [("resolve.slang", "cs_bounce", "resolve_bounce_cs"), ("voxel_light.slang", "cs_clear", "light_clear_cs"), ("voxel_light.slang", "cs_light", "light_voxels_cs")]
END = time.time() + 420; OUT = os.path.join(NEW, "blotch_out80"); os.makedirs(OUT, exist_ok=True)
for f in os.listdir(HERE):
    if f.endswith("_probe.py"): shutil.copy(os.path.join(HERE, f), NEW)
def build(job):
    v, (f, e, n) = job; src = os.path.join(HERE, "src_" + v, "engine"); out = os.path.join(HERE, "shaders_" + v); os.makedirs(out, exist_ok=True)
    r = subprocess.run([SLANGC, os.path.join(src, "render", "shaders", f), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", "compute", "-O3", "-I", os.path.join(src, "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
    return v, n, r.returncode, (r.stdout + r.stderr)[-400:]
with ThreadPoolExecutor(6) as pool:
    done = list(pool.map(build, [(v, s) for v in ("OLD", "NEW", "CUT") for s in SPECS]))
for d in done:
    if d[2]: print("FAIL", d, flush=True); sys.exit(1)
print("compiled", time.strftime("%H:%M:%S"), flush=True)
rows = {}; longest = 45
for k, v in enumerate(["OLD", "NEW", "CUT", "CUT", "NEW", "OLD", "NEW", "CUT", "OLD"]):
    if END - time.time() < 130 + longest: print('NO TIME LEFT', flush=True); break
    began = time.time(); base = os.path.join(OUT, f"{k}_{v}")
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", GIANT_SHADER_DIR=os.path.join(HERE, "shaders_" + v))
    with open(base + ".txt", "w") as o, open(base + ".err.txt", "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, "ab_wood_probe.py"), EXE, MAPLE], cwd=NEW, env=env, stdout=o, stderr=e)
        try: rc = p.wait(90)
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    longest = max(longest if k else 0, time.time() - began)
    print(k, v, "rc", rc, "%.0f s" % (time.time() - began), "own shaders" if "NOT the built-in" in open(base + ".err.txt", errors="replace").read() else "NO OVERRIDE LINE", flush=True)
    for line in open(base + ".txt"):
        if line.startswith("AB "):
            r = json.loads(line[3:])
            for pas in ("gi", "bounce light"): rows.setdefault((r["view"], pas), {}).setdefault(v, []).append((k, r["passes"].get(pas), r["lit"]))
for key, arms in rows.items():
    print(key, *(f"{v}: median {statistics.median(x[1] for x in arms[v]):.3f} " + " ".join(f"{x[0]}:{x[1]}({x[2]})" for x in arms[v]) for v in sorted(arms, reverse=True)), sep="\n   ", flush=True)
for name in ("even", "dim"):
    began = time.time(); d = os.path.join(OUT, name); os.makedirs(d, exist_ok=True)
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", GIANT_SHADER_DIR=os.path.join(HERE, "shaders_CUT"))
    with open(os.path.join(d, "run.txt"), "w") as o, open(os.path.join(d, "err.txt"), "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, name + "_probe.py"), EXE, "--muted", "--background"], cwd=NEW, env=env, stdout=o, stderr=e)
        try: rc = p.wait(110)
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(d, os.path.basename(f)))
    print(name, "rc", rc, "%.0f s" % (time.time() - began), flush=True)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
