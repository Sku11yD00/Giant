"""cone38: set NEW_PKG (PR 673's unzipped package, head 1854b8c6) and END_AT (HH:MM). A person and a giant in the middle of a sealed
hall under the ground, with the bounce light pass as it is (OLD) and with cones for points far from every wall (NEW)."""
from concurrent.futures import ThreadPoolExecutor
import glob, hashlib, io, os, shutil, subprocess, sys, time, urllib.request, zipfile
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe"); SHA = "1854b8c636a2a137bd21bab454e169889a17e674"
CI = os.path.join(ROOT, "face5", "ci_slang"); OUT = os.path.join(NEW, "blotch_out38"); os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(HERE, "run_cone38.log"), "a"); BEGAN = time.time()
END = time.mktime(time.strptime(time.strftime("%Y-%m-%d ") + os.environ["END_AT"], "%Y-%m-%d %H:%M"))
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
for f in ("smear_probe.py", "blotch2_probe.py", "gate_person.py"): shutil.copy(os.path.join(HERE, f), NEW)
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
    for f in () if v == "OLD" else ("voxel_gi.slang", "voxel_light.slang"):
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
    o = os.path.join(OUT, v); os.makedirs(o, exist_ok=True); t0 = time.time()
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
    if v != "OLD": env["GIANT_SHADER_DIR"] = out
    with open(os.path.join(o, "run.txt"), "w") as fo, open(os.path.join(o, "err.txt"), "w") as fe:
        pr = subprocess.Popen([sys.executable, probe, EXE, "--muted", "--background"], cwd=NEW, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=min(5, left) * 60)
        except subprocess.TimeoutExpired: rc = "OUT OF TIME"; subprocess.run(["taskkill", "/PID", str(pr.pid), "/T", "/F"])
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= t0: shutil.move(f, os.path.join(o, os.path.basename(f)))
    n = resets(); say(v, "rc", rc, "%.1f min" % ((time.time() - t0) / 60), "driver resets", n, time.strftime("%H:%M:%S"))
    if n: say("STOP"); break
for d in glob.glob(os.path.join(HERE, "var_*")) + glob.glob(os.path.join(HERE, "shaders_*")) + [SRC]: shutil.rmtree(d, ignore_errors=True)
say("ALLDONE", time.strftime("%H:%M:%S"))
