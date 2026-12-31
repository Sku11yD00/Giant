"""What made shading dearer: b4d280d2's shaders (V) without the tear line (F), the seasons (S), the painted hair (P), all of them and more (Z); the surface detail thread's frost scene. PKG = grime715c/C."""
from concurrent.futures import ThreadPoolExecutor
import os, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE); PKG = os.path.abspath(os.environ["PKG"]); EXE = os.path.join(PKG, "giant_editor.exe")
SLANGC = os.path.join(ROOT, "face5", "ci_slang", "bin", "slangc.exe"); PROBE = os.path.join(PKG, "glass_probe_grime.py")
assert all(map(os.path.exists, (SLANGC, EXE, PROBE)))
SPECS = [("ps_main", "resolve_ps"), ("ps_direct", "resolve_direct_ps"), ("ps_spread", "resolve_spread_ps"), ("ps_direct_spread", "resolve_direct_spread_ps")]
OUT = os.path.join(PKG, "out92"); os.makedirs(OUT, exist_ok=True)
def build(job):
    v, (e, n) = job; src = os.path.join(HERE, "src_" + v, "engine"); out = os.path.join(HERE, "shaders_" + v); os.makedirs(out, exist_ok=True)
    r = subprocess.run([SLANGC, os.path.join(src, "render", "shaders", "resolve.slang"), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", "pixel", "-O3", "-I", os.path.join(src, "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
    return v, n, r.returncode, (r.stdout + r.stderr)[-400:]
with ThreadPoolExecutor(8) as pool: done = list(pool.map(build, [(v, s) for v in "VFSPZ" for s in SPECS]))
for d in done:
    if d[2]: print("FAIL", d, flush=True); sys.exit(1)
END = time.time() + 400; print("compiled", time.strftime("%H:%M:%S"), flush=True)
for r in (1, 2):
    for v in ("VFSPZ" if r == 1 else "ZPSFV"):
        began = time.time(); left = END - began
        if left < 20: print("NO TIME LEFT", v, r, flush=True); continue
        env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", GLASS_ONLY="frost", GLASS_ROUNDS="4", GIANT_SHADER_DIR=os.path.join(HERE, "shaders_" + v))
        log = os.path.join(OUT, "%s_%d.txt" % (v, r))
        with open(log, "w") as o:
            p = subprocess.Popen([sys.executable, PROBE, EXE, "3840", "2160"], cwd=PKG, env=env, stdout=o, stderr=subprocess.STDOUT)
            try: rc = p.wait(min(75, left))
            except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
        text = open(log, errors="replace").read()
        print(v, r, "rc", rc, "%.0f s" % (time.time() - began), "own" if "NOT the built-in" in text else "NO OVERRIDE LINE", "|", " || ".join(x.strip() for x in text.splitlines() if "shading on" in x), flush=True)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
