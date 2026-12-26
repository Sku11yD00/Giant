"""The game gate's flights alone, over and over, by turns on several builds: does a hitch come back, and in which?

    python gate_flights.py <rounds> <minutes at most> <editor.exe> [<editor.exe> ...]

Each build flies with its own game_gate.py (beside its editor). The valley is built, saved and packaged as the gate
does before each flight. Prints each round's flight lines, then a table.
"""
import os
import re
import subprocess
import sys
import time

INNER = r'''
import os, shutil, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(sys.argv[1])))
import game_gate as g
folder = tempfile.mkdtemp(prefix="giant_flights_")
work = os.path.join(folder, "work")
os.makedirs(work)
e = g.Editor(os.path.abspath(sys.argv[1]), sys.argv[2:], "gate_flights", timeout=600, cwd=work)
try:
    g.build_valley(e.tool)
    e.tool("set_weather", {"preset": "fair", "wetness": 0, "snow_cover": 0})
    e.tool("save_world", {"folder": "valley"})
    e.tool("package_game", {"folder": os.path.join(folder, "out"), "name": g.NAME})
    print("FAILURES", g.flights(e, e.real_gpu()))
finally:
    try:
        e.close()
    except Exception:
        e.kill()
    shutil.rmtree(folder, ignore_errors=True)
'''


def main():
    rounds, minutes, editors = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3:]
    ends = time.time() + 60.0 * minutes
    rows = []
    for k in range(rounds):
        for editor in editors:
            if time.time() > ends:
                break
            name = os.path.basename(os.path.dirname(os.path.abspath(editor)))
            began = time.strftime("%H:%M:%S")
            done = subprocess.run([sys.executable, "-c", INNER, editor, "--muted"], capture_output=True, text=True, errors="replace")
            text = done.stdout + done.stderr
            print(f"=== {name} round {k + 1}, {began} to {time.strftime('%H:%M:%S')}, exit {done.returncode}")
            print("\n".join(line for line in text.splitlines() if "flying" in line or "FAILURES" in line or "hitch" in line
                            or "first frame drawn" in line or "over typical" in line or "rror" in line), flush=True)
            for speed, average, worst, hitches in re.findall(r"flying at (\d+) m/s for .*?average ([\d.]+) ms.*?worst ([\d.]+) ms, (\d+) hitches", text):
                rows.append((name, k + 1, speed, average, worst, hitches))
    print("\nbuild, round, m/s, average ms, worst ms, hitches")
    for row in rows:
        print(", ".join(map(str, row)))
    print("PROBE DONE", time.strftime("%H:%M:%S"))


main()
