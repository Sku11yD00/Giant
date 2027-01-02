"""The edges + light update package (NEW_PKG) beside 771's (OLD_PKG) at 4K: the light update's time and pictures. Up to 10 minutes.
LC_TREE = the maple's .assembly (left out: no wood)."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); PK = {"new": os.path.abspath(os.environ["NEW_PKG"]), "old": os.path.abspath(os.environ["OLD_PKG"])}
for p in PK.values(): assert os.path.exists(os.path.join(p, "giant_editor.exe")), p
END = time.time() + 590; OUT = os.path.join(PK["new"], "out106"); JPG = os.path.join(OUT, "jpg"); os.makedirs(JPG, exist_ok=True)
for p in PK.values(): shutil.copy(os.path.join(HERE, "light_cost_probe.py"), p)
for only, limit, which in (("town", 100, "new"), ("town", 100, "old"), ("signs", 60, "new"), ("signs", 60, "old"), ("rooms", 60, "new"), ("rooms", 60, "old"), ("wood", 110, "new"), ("wood", 110, "old"), ("giant", 50, "new")):
    began = time.time(); pkg = PK[which]; log = os.path.join(OUT, only + "_" + which + ".txt")
    if END - began < 30: print("NO TIME LEFT", only, which, flush=True); break
    with open(log, "w") as o, open(log + ".err", "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(pkg, "light_cost_probe.py"), os.path.join(pkg, "giant_editor.exe"), "--background"], cwd=pkg, env=dict(os.environ, SDL_AUDIO_DRIVER="dummy", LC_ONLY=only), stdout=o, stderr=e)
        try: rc = p.wait(min(limit, END - began))
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(pkg, "screenshots", "lc_*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(OUT, which + "_" + os.path.basename(f)))
    print("==", only, which, "rc", rc, "%.0f s" % (time.time() - began)); print("\n".join(s for s in open(log, errors="replace").read().splitlines() if s.startswith("lc:"))[-3000:], flush=True)
from PIL import Image
for f in glob.glob(os.path.join(OUT, "*.png")): Image.open(f).convert("RGB").save(os.path.join(JPG, os.path.basename(f)[:-4] + ".jpg"), quality=92)
print("ALLDONE", time.strftime("%H:%M:%S"), flush=True)
