import json, sys, statistics as st, glob, os
D = "C:/Users/gagem/Downloads/giant-editor-windows-edge1"
for m in ("grow30", "grow100", "grow30walk", "grow30_p256", "grow30_wind0"):
    f = f"{D}/grow1_{m}.json"
    if not os.path.exists(f): continue
    d = json.load(open(f)); rows = d.get("rows") or []
    if not rows: print(m, "no rows"); continue
    # slowest 2 s window by gpu_frame
    best = None
    for i, r in enumerate(rows):
        win = [x for x in rows if r["t"] <= x["t"] < r["t"] + 2]
        if len(win) < 5: continue
        v = st.median(x["gpu_frame"] or 0 for x in win)
        if best is None or v > best[0]: best = (v, r["t"], win)
    v, t, win = best; s = d["settled_rows"]
    names = sorted({k for x in win + s for k in x["passes"]})
    med = lambda rr, k: st.median(x["passes"].get(k, 0) for x in rr)
    fr = d["frames"]; print(f"\n{m}: frames {len(fr)} median {st.median(fr):.2f} worst {max(fr):.1f} >25 {sum(1 for x in fr if x>25)} >12 {sum(1 for x in fr if x>12)}; settled median {st.median(d['settled_frames']):.2f}")
    print(f" slowest 2 s from t={t:.1f}s: gpu frame {v:.2f} ms vs settled {st.median(x['gpu_frame'] or 0 for x in s):.2f}")
    grew = sorted(((med(win, k) - med(s, k), k, med(win, k), med(s, k)) for k in names), reverse=True)
    print("  passes (slow vs settled):", [(k, round(a, 2), round(b, 2)) for dlt, k, a, b in grew[:6]])
    def sm(rr, f): 
        vals = [f(x) for x in rr]; vals = [x for x in vals if isinstance(x, (int, float))]; return round(st.median(vals), 1) if vals else None
    for lab, f in (("shadow drawn", lambda x: x["shadows"]["drawn"]), ("waiting", lambda x: x["shadows"]["waiting"]), ("behind", lambda x: x["shadows"]["behind"]),
                   ("gi lit", lambda x: x["gi"]["lit"]), ("gi waiting", lambda x: x["gi"]["waiting"]), ("triangles", lambda x: x["triangles"]), ("clusters", lambda x: x["clusters"]), ("instances", lambda x: x["instances"])):
        print(f"  {lab}: {sm(win, f)} vs {sm(s, f)}", end=";")
    print("\n  voxels slow:", json.dumps(win[len(win)//2]["voxels"])[:300], "\n  voxels settled:", json.dumps(s[len(s)//2]["voxels"])[:300])
    print("  streaming slow:", json.dumps(win[len(win)//2]["streaming"])[:300], "\n  cells slow:", json.dumps(win[len(win)//2]["cells"])[:200], "settled:", json.dumps(s[len(s)//2]["cells"])[:200])
    print("  gpu frame by second:", [round(st.median([x["gpu_frame"] or 0 for x in rows if k <= x["t"] < k + 1]), 1) for k in range(0, 25) if any(k <= x["t"] < k + 1 for x in rows)])
