"""Trial only: times the editors of one package against main's, each twice, in turns (there and back), silent.
python time_variants.py <main's folder> <variants' folder> <glass probe .py> <out folder> [minutes]"""
import os, re, subprocess, sys, time
main_dir, var_dir, glass, out = [os.path.abspath(p) for p in sys.argv[1:5]]
limit = time.time() + 60.0 * float(sys.argv[5] if len(sys.argv) > 5 else 26)
os.makedirs(out, exist_ok=True)
EXE = {"main": os.path.join(main_dir, "giant_editor.exe")}
for v in ("plain", "edge", "film", "people", "day"):
    EXE[v] = os.path.join(var_dir, f"giant_editor_{v}.exe")
rows = {}
def run(kind, v, turn):
    if time.time() > limit:
        print(f"out of time: {kind} {v} {turn} not run", flush=True); return
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
    if kind == "frost":
        env.update(GLASS_ONLY="frost", GLASS_ROUNDS="3"); cmd = [sys.executable, glass, EXE[v], "3840", "2160"]
    else:
        env.update(WOODS_QUICK="1", WOODS_PLACES="high,deep"); cmd = [sys.executable, os.path.join(var_dir, "woods_probe.py"), EXE[v], "3840", "2160"]
    log = os.path.join(out, f"{kind}_{v}_{turn}.log"); t = time.time()
    with open(log, "w", encoding="utf-8") as f:
        code = subprocess.call(cmd, env=env, stdout=f, stderr=subprocess.STDOUT, cwd=os.path.dirname(EXE[v]))
    text = open(log, encoding="utf-8", errors="replace").read()
    got = []
    if kind == "frost":
        m = re.search(r"frosted pane filling.*?shading on ([\d.]+), off ([\d.]+)", text)
        got = [("frost shading glass on", m and m.group(1)), ("frost shading glass off", m and m.group(2))]
        m = re.search(r"frosted pane filling.*?GPU total \w+ on ([\d.]+)", text); got.append(("frost GPU total", m and m.group(1)))
    else:
        for place in ("high", "deep"):
            line = re.search(rf"woods_probe: {place}: settled.*", text); line = line.group(0) if line else ""
            for p in ("shading", "edge surfaces", "edge list", "sun shadows"):
                m = re.search(rf"\b{p} ([\d.]+)", line); got.append((f"{place} {p}", m and m.group(1)))
        # keep this run's pictures
        import shutil
        shots = os.path.join(os.path.dirname(EXE[v]), "screenshots")
        for place in ("high", "deep"):
            src = os.path.join(shots, f"woods_{place}_lit.png")
            if os.path.exists(src): shutil.copy(src, os.path.join(out, f"{v}_{turn}_{place}.png"))
    for name, value in got: rows.setdefault(name, {}).setdefault(v, []).append(value or "-")
    print(f"{kind} {v} {turn}: exit {code}, {time.time() - t:.0f} s, {got}", flush=True)
order = list(EXE)
run("frost", "main", 0); rows.clear()  # (a first run only to warm up: not counted)
for turn, names in ((1, order), (2, order[::-1])):
    for v in names: run("frost", v, turn)
woods = ["main", "plain", "people", "day"]
for turn, names in ((1, woods), (2, woods[::-1])):
    for v in names: run("woods", v, turn)
table = ["what | " + " | ".join(order)] + [name + " | " + " | ".join(" / ".join(per.get(v, ["-"])) for v in order) for name, per in rows.items()]
open(os.path.join(out, "table.txt"), "w").write("\n".join(table)); print("\n".join(table), flush=True)
