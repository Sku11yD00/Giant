"""PR 718 from its own package: set NEW_PKG to the unzipped package (giant_editor.exe in it). No shader override."""
import glob, os, shutil, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); NEW = os.path.abspath(os.environ["NEW_PKG"]); EXE = os.path.join(NEW, "giant_editor.exe")
OUT = os.path.join(NEW, "blotch_out64"); MAPLE = r"C:\Users\gagem\Downloads\giant-editor-windows\chop3\pkg\maple2\SM_GV_Maple_Vol_3_Tree_A_low.assembly"
assert os.path.exists(EXE), EXE
env = {k: v for k, v in os.environ.items() if k != "GIANT_SHADER_DIR"}; env["SDL_AUDIO_DRIVER"] = "dummy"
for f in glob.glob(os.path.join(HERE, "*.py")):
    if "run_cone" not in f and not (os.path.basename(f) in ("gate_common.py", "n2_gate.py") and os.path.exists(os.path.join(NEW, os.path.basename(f)))): shutil.copy(f, NEW)
PROBES = [("even", ["even_probe.py", EXE, "--muted", "--background"]), ("dim", ["dim_probe.py", EXE, "--muted", "--background"]),
          ("woodcost", ["wood_cost_probe.py", EXE, MAPLE]), ("sealed", ["tunnel_light_probe.py", EXE, "--muted"]),
          ("smear", ["smear_probe.py", EXE, "--muted", "--background"])]
END = time.time() + 12 * 60
for name, cmd in PROBES:
    if name not in (sys.argv[1:] or [p[0] for p in PROBES]) or time.time() > END: continue
    d = os.path.join(OUT, name); os.makedirs(d, exist_ok=True); began = time.time()
    with open(os.path.join(d, "run.txt"), "w") as o, open(os.path.join(d, "err.txt"), "w") as e:
        p = subprocess.Popen([sys.executable, os.path.join(NEW, cmd[0])] + cmd[1:], cwd=NEW, env=env, stdout=o, stderr=e)
        try: rc = p.wait(300)
        except subprocess.TimeoutExpired: subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True); rc = "timeout"
    for f in glob.glob(os.path.join(NEW, "screenshots", "*.png")):
        if os.path.getmtime(f) >= began: shutil.move(f, os.path.join(d, os.path.basename(f)))
    print(name, "rc", rc, "%.1f min" % ((time.time() - began) / 60), len(glob.glob(os.path.join(d, "*.png"))), "pictures", flush=True)
print("ALLDONE", flush=True)
