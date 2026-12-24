"""face2: diagnosis variants (leaks into small sealed boxes, wall foot) on PR 597 head 3aa833a's package and source."""
import glob, os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
PKG = os.path.join(ROOT, "face1", "pkg"); SRC = os.path.join(HERE, "src")
SLANGC = os.path.join(ROOT, "look1", "slang", "bin", "slangc.exe")
PROBE = os.path.join(ROOT, "shade3", "shade2_probe.py")
if not os.path.isdir(os.path.join(SRC, "engine")):
    import io, urllib.request, zipfile
    data = urllib.request.urlopen("https://codeload.github.com/Sku11yD00/Giant/zip/3aa833ac75ddec89ac6dd9eeb6cadf76ad9e48ed").read()
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for name in z.namelist():
            rel = name.split("/", 1)[1] if "/" in name else ""
            if rel.startswith(("engine/render/", "engine/rhi/shaders/")) and not name.endswith("/"):
                dst = os.path.join(SRC, *rel.split("/")); os.makedirs(os.path.dirname(dst), exist_ok=True)
                open(dst, "wb").write(z.read(name))
specs = re.findall(r"shaders/([\w./]+):(\w+):(\w+):(\w+)", open(os.path.join(SRC, "engine", "render", "CMakeLists.txt"), encoding="utf-8").read())
REPS = {
    "A1": [("static const float k_cone_alpha = 0.85;", "static const float k_cone_alpha = 1.0;")],
    "A2": [("    if (!water_voxel(packed) && !cut_voxel(packed)) {\n        const float away",
            "    if (thin_voxel(packed)) {\n        met *= 1.0 / k_cone_alpha;\n    }\n    if (!water_voxel(packed) && !cut_voxel(packed)) {\n        const float away")],
    "A3": [("const float wanted = floor(log2(max(width * 0.5 / voxel0, 1.0)));", "const float wanted = floor(log2(max(width * 0.25 / voxel0, 1.0)));")],
    "F1": [("saturate(k_passed_by * dot(n, p - centre) / size)", "saturate(k_passed_by * dot(n, p - centre) / size + 1.0)")],
}
VARIANTS = {k: k for k in REPS}
log = open(os.path.join(HERE, "run_face2.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
say("specs", len(specs), time.strftime("%H:%M:%S"))
for v in (sys.argv[1:] or list(VARIANTS)):
    root = os.path.join(HERE, "var_" + v)
    if os.path.isdir(root): shutil.rmtree(root)
    for sub in ("render", "rhi"):
        shutil.copytree(os.path.join(SRC, "engine", sub, "shaders"), os.path.join(root, "engine", sub, "shaders"))
    p = os.path.join(root, "engine", "render", "shaders", "voxel_gi.slang"); s = open(p, encoding="utf-8").read()
    s = open(p, encoding="utf-8").read()
    for a, b in REPS[v]:
        assert s.count(a) == 1, (v, a); s = s.replace(a, b)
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
