"""sky1 (set FACE5_SHA = the main commit of face5 pkg, which it uses): untouched shaders of that exact commit first, then variants.
then, only if the CI-toolchain set runs clean, the diagnosis variants compiled with it."""
import glob, os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
SHA = os.environ["FACE5_SHA"]
PKG = os.path.join(ROOT, "face5", "pkg"); SRC = os.path.join(ROOT, "face5", "src_" + SHA[:8])
LOOK1 = os.path.join(ROOT, "look1", "slang", "bin", "slangc.exe")
CI = os.path.join(ROOT, "face5", "ci_slang")
def ci_toolchain():
    import io, urllib.request, zipfile, hashlib
    exe = os.path.join(CI, "bin", "slangc.exe")
    if os.path.exists(exe) and os.path.exists(os.path.join(CI, "bin", "dxcompiler.dll")):
        return exe
    z = urllib.request.urlopen("https://github.com/shader-slang/slang/releases/download/v2026.19/slang-2026.19-windows-x86_64.zip").read()
    assert hashlib.sha256(z).hexdigest() == "fc922f214b5d115f663932e59e80e0f6b6cc6fae140979cf307da6459b6f8f33"
    zipfile.ZipFile(io.BytesIO(z)).extractall(CI)
    d = urllib.request.urlopen("https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.dxc/1.9.2609.5/microsoft.direct3d.dxc.1.9.2609.5.nupkg").read()
    assert hashlib.sha256(d).hexdigest() == "73cfa082245918c2cc1ec6740250eb7377e83a757b3b3a3e16e0d71535bfbfc3"
    with zipfile.ZipFile(io.BytesIO(d)) as zz:
        for dll in ("dxcompiler.dll", "dxil.dll"):
            open(os.path.join(CI, "bin", dll), "wb").write(zz.read("build/native/bin/x64/" + dll))
    return exe
PROBE = os.path.join(ROOT, "shade3", "shade2_probe.py")
if not os.path.isdir(os.path.join(SRC, "engine")):
    import io, urllib.request, zipfile
    data = urllib.request.urlopen("https://codeload.github.com/Sku11yD00/Giant/zip/" + SHA).read()
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        for name in z.namelist():
            rel = name.split("/", 1)[1] if "/" in name else ""
            if rel.startswith(("engine/render/", "engine/rhi/shaders/", "tools/")) and not name.endswith("/"):
                dst = os.path.join(SRC, *rel.split("/")); os.makedirs(os.path.dirname(dst), exist_ok=True)
                open(dst, "wb").write(z.read(name))
for f in glob.glob(os.path.join(SRC, "tools", "*.py")): shutil.copy(f, PKG)
shutil.copy(os.path.join(HERE, "destruction_light_probe.py"), PKG)
specs = re.findall(r"shaders/([\w./]+):(\w+):(\w+):(\w+)", open(os.path.join(SRC, "engine", "render", "CMakeLists.txt"), encoding="utf-8").read())
CLEAR = ("    return color + (1.0 - a) * sky_radiance(f, dir);", "    return color + saturate((1.0 - a - 0.05) / 0.95) * sky_radiance(f, dir);")
DEPTH = [("        color += (1.0 - a) * k_cone_alpha * met.rgb;\n        a += (1.0 - a) * k_cone_alpha * met.a;\n        t += max(width * 0.5, size * 0.5);",
          "        const float along = clamp(width * 0.5, size * 0.5, size);\n        if (met.a > 1e-5) {\n            const float stopped = 1.0 - exp(-3.5 * met.a * along / size);\n"
          "            color += (1.0 - a) * stopped * (met.rgb / met.a);\n            a += (1.0 - a) * stopped;\n        }\n        t += along;"),
         ("static const uint k_cone_steps = 24;", "static const uint k_cone_steps = 32;")]
FOOT = ("saturate(k_passed_by * dot(n, p - centre) / size)", "saturate(k_passed_by * dot(n, p - centre) / size + 1.0)")
REPS = {"S2": [CLEAR] + DEPTH, "S1": [CLEAR], "S3": [CLEAR, FOOT] + DEPTH, "N": []}
VARIANTS = {k: k for k in REPS}
log = open(os.path.join(HERE, "run_sky1.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
BEGAN = time.time(); LIMIT = float(os.environ.get("FACE5_MINUTES", "40")) * 60
LOST = ("device was lost", "device lost", "did not finish its work", "0x887A", "closed the connection")
def resets():
    """GPU driver resets Windows logged since this script began."""
    since = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(BEGAN))
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{since}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
def run(tag, name, cmd, env, minutes, cwd=None):
    """One probe, alone; ends the whole script at the first lost GPU or driver reset."""
    o = os.path.join(HERE, "out", tag); os.makedirs(o, exist_ok=True); t0 = time.time()
    a, b = os.path.join(o, name + "_run.txt"), os.path.join(o, name + "_err.txt")
    with open(a, "w") as fo, open(b, "w") as fe:
        pr = subprocess.Popen(cmd, cwd=cwd, env=env, stdout=fo, stderr=fe)
        try: rc = pr.wait(timeout=minutes * 60)
        except subprocess.TimeoutExpired:
            rc = "HUNG"; pr.kill()
            subprocess.run(["powershell", "-NoProfile", "-Command", f"Get-Process giant_editor -EA SilentlyContinue | ? {{ $_.Path -eq '{os.path.join(PKG, 'giant_editor.exe')}' }} | Stop-Process -Force"])
    text = open(a, errors="replace").read() + open(b, errors="replace").read()
    lost = [w for w in LOST if w in text]; n = resets()
    say(tag, name, "rc", rc, round((time.time() - t0) / 60, 1), "min", "LOST " + str(lost) if lost else "clean", "driver resets", n, time.strftime("%H:%M:%S"))
    if lost or n:
        say("STOPPED at", tag, name); sys.exit(1)
say("specs", len(specs), "commit", SHA, time.strftime("%H:%M:%S"))
for v in (sys.argv[1:] or list(VARIANTS)):
    if time.time() - BEGAN > LIMIT - 6 * 60:
        say("out of time before", v); break
    SLANGC = ci_toolchain()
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
    if v != "N": run(v, "cube", [sys.executable, "-I", PROBE, PKG, o, v], env, 6)
    for f in glob.glob(os.path.join(PKG, "screenshots", "io_*.png")): os.remove(f)
    shutil.rmtree(os.path.join(PKG, "indoor_outdoor_out"), ignore_errors=True)
    env["IO_ONLY"] = "noon"
    if v != "N": run(v, "io", [sys.executable, "indoor_outdoor_probe.py", "giant_editor.exe", "L", "W", "--muted"], env, 10, PKG)
    for f in glob.glob(os.path.join(PKG, "screenshots", "io_W_noon_*.png")) + glob.glob(os.path.join(PKG, "screenshots", "io_L_noon*.png")): shutil.move(f, o)
    src = os.path.join(PKG, "indoor_outdoor_out")
    if os.path.isdir(src): shutil.move(src, os.path.join(o, "indoor_outdoor_out"))
    if v != "N": run(v, "tower", [sys.executable, "skyscraper_cull_probe.py", "giant_editor.exe", "L", "--muted"], env, 6, PKG)
    run(v, "cost", [sys.executable, "-I", os.path.join(HERE, "gi_cost_probe.py"), PKG, os.path.join(o, "cost.json"), v], env, 5)
    if v == "S2":  # the destruction light probe, with the shaders the package came with
        plain = env
        run("destruction", "dl", [sys.executable, "destruction_light_probe.py", "giant_editor.exe", "--muted"], plain, 8, PKG)
        shutil.copytree(os.path.join(PKG, "destruction_light_out"), os.path.join(HERE, "out", "destruction", "data"), dirs_exist_ok=True)
        for f in glob.glob(os.path.join(PKG, "screenshots", "dl_*.png")): shutil.move(f, os.path.join(HERE, "out", "destruction", os.path.basename(f)))
say("ALLDONE", time.strftime("%H:%M:%S"))
