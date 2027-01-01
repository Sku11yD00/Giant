"""PR 771's package: the glow in fog, three forms of fog_light.slang timed (A the package's own, B, C). NEW_PKG = glow771."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
SLANGC = os.path.join(ROOT, "face5", "ci_slang", "bin", "slangc.exe"); assert os.path.exists(SLANGC) and os.path.exists(EXE)
END = time.time() + 400; OUT = os.path.join(NEW, "out104"); os.makedirs(OUT, exist_ok=True)
shutil.copy(os.path.join(HERE, "fog_probe.py"), NEW)
for v in "BC":
    src = os.path.join(HERE, "src_" + v, "engine"); out = os.path.join(HERE, "shaders_" + v); os.makedirs(out, exist_ok=True)
    subprocess.run([SLANGC, os.path.join(src, "render", "shaders", "fog_light.slang"), "-target", "dxil", "-profile", "sm_6_6", "-entry", "cs_fog_light", "-stage", "compute", "-O3", "-I", os.path.join(src, "rhi", "shaders"), "-o", os.path.join(out, "fog_light_cs.bin")], check=True)
for turn, v in enumerate("ABCABC"):
    began = time.time()
    if END - began < 50: print("NO TIME LEFT", v, flush=True); break
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy", GLOW_ONLY="street")
    if v != "A": env["GIANT_SHADER_DIR"] = os.path.join(HERE, "shaders_" + v)
    log = os.path.join(OUT, "%d%s.txt" % (turn, v))
    with open(log, "w") as o, open(log + ".err", "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, "fog_probe.py"), EXE, "--background"], cwd=NEW, env=env, stdout=o, stderr=e)
        try: rc = p.wait(min(90, END - began))
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(OUT, "fog_%d%s.png" % (turn, v)))
    print("==", turn, v, "rc", rc, "%.0f s" % (time.time() - began), "own shaders" if "NOT the built-in" in open(log + ".err", errors="replace").read() else "package's shaders"); print(open(log, errors="replace").read()[-900:], flush=True)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
