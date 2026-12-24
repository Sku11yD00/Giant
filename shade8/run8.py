"""shade8: passed-by rule with and without the origin gate, eave boxes on PR 597's build."""
import glob, os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
PKG = os.path.join(ROOT, "shade4", "pkg"); SRC = os.path.join(ROOT, "shade5", "src")
SLANGC = os.path.join(ROOT, "look1", "slang", "bin", "slangc.exe")
PROBE = os.path.join(ROOT, "shade3", "shade2_probe.py")
specs = re.findall(r"shaders/([\w./]+):(\w+):(\w+):(\w+)", open(os.path.join(SRC, "engine", "render", "CMakeLists.txt"), encoding="utf-8").read())
VARIANTS = {"N0": "N0.slang", "P4": "P4.slang", "G2": "G2.slang", "G4": "G4.slang"}
log = open(os.path.join(HERE, "run8.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
say("specs", len(specs), time.strftime("%H:%M:%S"))
probe_dst = os.path.join(PKG, "indoor_outdoor_probe.py")
if not os.path.exists(probe_dst + ".shade7"): shutil.copy(probe_dst, probe_dst + ".shade7")
shutil.copy(os.path.join(HERE, "indoor_outdoor_probe.py"), probe_dst)
for v in (sys.argv[1:] or list(VARIANTS)):
    root = os.path.join(HERE, "var_" + v)
    if os.path.isdir(root): shutil.rmtree(root)
    for sub in ("render", "rhi"):
        shutil.copytree(os.path.join(SRC, "engine", sub, "shaders"), os.path.join(root, "engine", sub, "shaders"))
    p = os.path.join(root, "engine", "render", "shaders", "voxel_gi.slang"); s = open(p, encoding="utf-8").read()
    s = open(os.path.join(HERE, VARIANTS[v]), encoding="utf-8").read()
    open(p, "w", encoding="utf-8", newline="\n").write(s)
    out = os.path.join(HERE, "shaders_" + v); os.makedirs(out, exist_ok=True)
    def one(sp):
        f, e, st, n = sp
        r = subprocess.run([SLANGC, os.path.join(root, "engine", "render", "shaders", f), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", st, "-O3", "-warnings-as-errors", "all", "-I", os.path.join(root, "engine", "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
        return n, r.returncode, (r.stdout + r.stderr)[-500:]
    with ThreadPoolExecutor(8) as ex: res = list(ex.map(one, specs))
    bad = [x for x in res if x[1] != 0]
    say(v, "compiled", len(res) - len(bad), "/", len(res), time.strftime("%H:%M:%S"))
    for b in bad: say("FAIL", *b)
    if bad: continue
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", GIANT_SHADER_DIR=out); env.pop("IO_ONLY", None)
    o = os.path.join(HERE, "out", v); os.makedirs(o, exist_ok=True)
    t0 = time.time()
    with open(os.path.join(o, "cube_run.txt"), "w") as fo, open(os.path.join(o, "cube_err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, "-I", PROBE, PKG, o, v], env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=15 * 60)
        except subprocess.TimeoutExpired: rc = "HUNG"; pr.kill()
    say(v, "cube rc", rc, round((time.time() - t0) / 60, 1), "min")
    for f in glob.glob(os.path.join(PKG, "screenshots", "io_*.png")): os.remove(f)
    shutil.rmtree(os.path.join(PKG, "indoor_outdoor_out"), ignore_errors=True)
    env["IO_ONLY"] = "noon"; t0 = time.time()
    with open(os.path.join(o, "io_run.txt"), "w") as fo, open(os.path.join(o, "io_err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, "indoor_outdoor_probe.py", "giant_editor.exe", "L", "W", "--muted"], cwd=PKG, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=30 * 60)
        except subprocess.TimeoutExpired:
            rc = "HUNG"; pr.kill()
            subprocess.run(["powershell", "-NoProfile", "-Command", f"Get-Process giant_editor -EA SilentlyContinue | ? {{ $_.Path -eq '{os.path.join(PKG, 'giant_editor.exe')}' }} | Stop-Process -Force"])
    for f in glob.glob(os.path.join(PKG, "screenshots", "io_W_noon_*.png")) + glob.glob(os.path.join(PKG, "screenshots", "io_L_noon*.png")): shutil.move(f, o)
    src = os.path.join(PKG, "indoor_outdoor_out")
    if os.path.isdir(src): shutil.move(src, os.path.join(o, "indoor_outdoor_out"))
    say(v, "house rc", rc, round((time.time() - t0) / 60, 1), "min", time.strftime("%H:%M:%S"))
say("ALLDONE", time.strftime("%H:%M:%S"))
