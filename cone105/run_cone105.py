"""PR 771's second package at 4K: the lit sign wall, fog, rooms, motions, the swarm. NEW_PKG = the package's folder. Up to 8 minutes."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe"); assert os.path.exists(EXE)
END = time.time() + 480; OUT = os.path.join(NEW, "out105"); JPG = os.path.join(OUT, "jpg"); os.makedirs(JPG, exist_ok=True)
shutil.copy(os.path.join(HERE, "glow4k_probe.py"), NEW)
for only, limit in (("street", 170), ("room", 130), ("motions,off", 90), ("swarm", 120)):
    began = time.time(); name = only.split(",")[0]; log = os.path.join(OUT, name + ".txt")
    if END - began < 30: print("NO TIME LEFT", name, flush=True); break
    with open(log, "w") as o, open(log + ".err", "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, "glow4k_probe.py"), EXE, "--background"], cwd=NEW, env=dict(os.environ, SDL_AUDIO_DRIVER="dummy", GLOW_ONLY=only), stdout=o, stderr=e)
        try: rc = p.wait(min(limit, END - began))
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(OUT, os.path.basename(f)))
    print("==", name, "rc", rc, "%.0f s" % (time.time() - began)); print(open(log, errors="replace").read()[-3000:], flush=True)
from PIL import Image
for f in glob.glob(os.path.join(OUT, "*.png")): Image.open(f).convert("RGB").save(os.path.join(JPG, os.path.basename(f)[:-4] + ".jpg"), quality=92)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
