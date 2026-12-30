"""cone50: set NEW_PKG (PR 693's unzipped package pkg693b, head 5e8860df). The gable wall under the roof line indoors: the bounce
light as it is (OLD), painted by why a point found nothing (DIAG), and with the lit voxels a little farther (FIX)."""
from concurrent.futures import ThreadPoolExecutor
import glob, hashlib, io, os, shutil, subprocess, sys, time, urllib.request, zipfile
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe"); SHA = "5e8860df334e969b577139dbd03944c296df5ec0"
CI = os.path.join(ROOT, "face5", "ci_slang"); OUT = os.path.join(NEW, "gable_out50"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_cone50.log"), "a"); BEGAN = time.time()
END = time.time() + 40 * 60
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
def resets():
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
SLANGC = os.path.join(CI, "bin", "slangc.exe")
if not (os.path.exists(SLANGC) and os.path.exists(os.path.join(CI, "bin", "dxcompiler.dll"))):
    z = urllib.request.urlopen("https://github.com/shader-slang/slang/releases/download/v2026.19/slang-2026.19-windows-x86_64.zip").read()
    assert hashlib.sha256(z).hexdigest() == "fc922f214b5d115f663932e59e80e0f6b6cc6fae140979cf307da6459b6f8f33"
    zipfile.ZipFile(io.BytesIO(z)).extractall(CI)
    d = urllib.request.urlopen("https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.dxc/1.9.2609.5/microsoft.direct3d.dxc.1.9.2609.5.nupkg").read()
    assert hashlib.sha256(d).hexdigest() == "73cfa082245918c2cc1ec6740250eb7377e83a757b3b3a3e16e0d71535bfbfc3"
    with zipfile.ZipFile(io.BytesIO(d)) as zz:
        for dll in ("dxcompiler.dll", "dxil.dll"): open(os.path.join(CI, "bin", dll), "wb").write(zz.read("build/native/bin/x64/" + dll))
SRC = os.path.join(HERE, "src")
if not os.path.isdir(SRC):
    data = urllib.request.urlopen("https://codeload.github.com/Sku11yD00/Giant/zip/" + SHA).read()
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for name in z.namelist():
            rel = name.split("/", 1)[1] if "/" in name else ""
            if rel.startswith(("engine/render/shaders/", "engine/rhi/shaders/")) and not name.endswith("/"):
                dst = os.path.join(SRC, *rel.split("/")); os.makedirs(os.path.dirname(dst), exist_ok=True); open(dst, "wb").write(z.read(name))
for f in glob.glob(os.path.join(HERE, "*.py")):
    if "run_cone" not in f and "variants" not in f: shutil.copy(f, NEW)
MAPLE = r"C:\Users\gagem\Downloads\giant-editor-windows\chop3\pkg\maple2\SM_GV_Maple_Vol_3_Tree_A_low.assembly"
from variants import VARIANTS, SPECS
say("begin", time.strftime("%H:%M:%S"))
for v, (more, probe) in VARIANTS.items():
    edits = []
    left = (END - time.time()) / 60
    if left < 2: say(v, "NO TIME LEFT"); break
    root = os.path.join(HERE, "var_" + v); shutil.rmtree(root, ignore_errors=True); shutil.copytree(SRC, root)
    for f, a, b in edits:
        p = os.path.join(root, "engine", "render", "shaders", f); s = open(p, encoding="utf-8").read()
        assert s.count(a) == 1, (v, f, a, s.count(a)); open(p, "w", encoding="utf-8", newline="\n").write(s.replace(a, b))
    for f in () if v == "OLD" else ("voxel_gi.slang",):
        p = os.path.join(root, "engine", "render", "shaders", f); t = open(os.path.join(HERE, f), encoding="utf-8").read()
        for ff, a, b in more:
            if ff == f: assert t.count(a) == 1, (v, a); t = t.replace(a, b)
        open(p, "w", encoding="utf-8", newline="\n").write(t)
    out = os.path.join(HERE, "shaders_" + v); shutil.rmtree(out, ignore_errors=True); os.makedirs(out); bad = False
    def build(spec):
        f, e, st, n = spec
        r = subprocess.run([SLANGC, os.path.join(root, "engine", "render", "shaders", f), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", st, "-O3", "-I", os.path.join(root, "engine", "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
        return n, r.returncode, (r.stdout + r.stderr)[-600:]
    c0 = time.time()
    with ThreadPoolExecutor(8) as pool:
        for n, rc_, text in pool.map(build, [] if v == "OLD" else SPECS):
            if rc_: say(v, "FAIL", n, text); bad = True
    say(v, "compiled in %.0f s" % (time.time() - c0))
    if bad: continue
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
    if v != "OLD": env["GIANT_SHADER_DIR"] = out
    stop = False
    for name, args in probe:
        left = (END - time.time()) / 60
        if left < 1: say(v, name, "NO TIME LEFT"); break
        o = os.path.join(OUT, v, name); os.makedirs(o, exist_ok=True); t0 = time.time()
        args = [EXE if a == "EXE" else MAPLE if a == "MAPLE" else a for a in args]
        with open(os.path.join(o, "run.txt"), "w") as fo, open(os.path.join(o, "err.txt"), "w") as fe:
            pr = subprocess.Popen([sys.executable] + args, cwd=NEW, env=env, stdout=fo, stderr=fe)
            try: rc = pr.wait(timeout=min(8, left) * 60)
            except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
        for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
            if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f)))
        n = resets(); say(v, name, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
        for line in open(os.path.join(o, "run.txt"), errors="replace").read().splitlines():
            if "PASS" in line or "FAIL" in line: say("   ", line[:200])
        if n: say("STOP"); stop = True; break
    if stop: break
for d in glob.glob(os.path.join(HERE, "var_*")) + glob.glob(os.path.join(HERE, "shaders_*")) + [SRC]: shutil.rmtree(d, ignore_errors=True)
say("ALLDONE", time.strftime("%H:%M:%S"))
