"""On this morning's main: the corner cure's lookup timed (L against N), and the dark blotches at a dense wood's edge (N against W). NEW_PKG = a fresh folder; SRC_PKG = the package it is copied from."""
from concurrent.futures import ThreadPoolExecutor
import glob, json, os, shutil, statistics, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
if not os.path.exists(EXE): shutil.copytree(os.environ["SRC_PKG"], NEW, dirs_exist_ok=True)
SLANGC = os.path.join(ROOT, "face5", "ci_slang", "bin", "slangc.exe"); assert os.path.exists(SLANGC) and os.path.exists(EXE)
SPECS = [("resolve.slang", e, s, n) for e, s, n in (("ps_main", "pixel", "resolve_ps"), ("ps_direct", "pixel", "resolve_direct_ps"), ("ps_glass", "pixel", "resolve_glass_ps"),
    ("cs_bounce", "compute", "resolve_bounce_cs"), ("cs_sun", "compute", "resolve_sun_cs"), ("cs_sun_view", "compute", "resolve_sun_view_cs"), ("cs_far", "compute", "resolve_far_cs"),
    ("ps_spread", "pixel", "resolve_spread_ps"), ("ps_direct_spread", "pixel", "resolve_direct_spread_ps"), ("ps_mirror", "pixel", "resolve_mirror_ps"))] + [("fog_light.slang", "cs_fog_light", "compute", "fog_light_cs"), ("lamp_bounds.slang", "cs_faces", "compute", "lamp_bounds_faces_cs"), ("ao.slang", "cs_contact", "compute", "ao_contact_cs")]
END = time.time() + 560; OUT = os.path.join(NEW, "out101"); os.makedirs(OUT, exist_ok=True)
for f in os.listdir(HERE):
    if f.endswith("_probe.py"): shutil.copy(os.path.join(HERE, f), NEW)
def build(job):
    v, (f, e, st, n) = job; src = os.path.join(HERE, "src_" + v, "engine"); out = os.path.join(HERE, "shaders_" + v); os.makedirs(out, exist_ok=True)
    r = subprocess.run([SLANGC, os.path.join(src, "render", "shaders", f), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", st, "-O3", "-I", os.path.join(src, "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
    return v, n, r.returncode, (r.stdout + r.stderr)[-400:]
LIGHT = ("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")
def compile_L():
    with ThreadPoolExecutor(8) as pool: done = list(pool.map(build, [(v, s) for v in "LW" for s in SPECS if s[3].startswith("resolve")] + [("W", LIGHT)]))
    bad = [d for d in done if d[2]]
    for d in bad: print("FAIL", d, flush=True)
    print("compiled", time.strftime("%H:%M:%S"), flush=True); return not bad
def go(name, v, args, limit, env2={}):
    began = time.time(); d = os.path.join(OUT, name + "_" + v); os.makedirs(d, exist_ok=True)
    if END - began < 5: print("NO TIME LEFT", name, v, flush=True); return
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", **env2)
    if v != "N": env["GIANT_SHADER_DIR"] = os.path.join(HERE, "shaders_" + v)
    with open(os.path.join(d, "run.txt"), "w") as o, open(os.path.join(d, "err.txt"), "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, name + "_probe.py"), EXE] + args, cwd=NEW, env=env, stdout=o, stderr=e)
        try: rc = p.wait(min(limit, END - began))
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(d, os.path.basename(f)))
    print(name, v, "rc", rc, "%.0f s" % (time.time() - began), "own shaders" if "NOT the built-in" in open(os.path.join(d, "err.txt"), errors="replace").read() else "NO OVERRIDE LINE", flush=True)
if compile_L():
    for v in ("N", "L", "N", "L"):
        go("corner", v, [], 60)
        d = os.path.join(OUT, "corner_" + v); k = len(glob.glob(os.path.join(d, "times*.txt"))); shutil.copy(os.path.join(d, "run.txt"), os.path.join(d, "times%d.txt" % k))
    MAPLE = os.path.join(os.path.dirname(NEW), "chop39", "pkg", "maple6", "SM_GV_Maple_Vol_3_Tree_A_low.assembly")
    for v in ("N", "W"): go("blotch", v, [MAPLE, v], 90)
for f in glob.glob(os.path.join(OUT, "*", "times*.txt")):
    print("==", os.path.basename(os.path.dirname(f)), os.path.basename(f)); print(open(f, errors="replace").read()[-3000:], flush=True)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
