"""Summarise shadow2 logs: per sequence, drawn / waiting / behind / joints moved / GPU shadows ms.
usage: python shadow_table.py <label=log.json> ..."""
import json, sys, statistics as st

def num(v):
    return v if isinstance(v, (int, float)) else None

for arg in sys.argv[1:]:
    label, path = arg.split("=", 1)
    L = json.load(open(path))
    print(f"## {label}")
    print("| sequence | drawn (min-med-max) | waiting (med / max / last) | behind max | joints moved | GPU shadows ms (med / max) | GPU frame ms med | budget fields |")
    print("|---|---|---|---|---|---|---|---|")
    for s in L["sequences"]:
        rows = s["rows"]
        sh = [r.get("shadows") or {} for r in rows]
        dr = [x.get("drawn", 0) for x in sh]
        wt = [x.get("waiting", 0) for x in sh]
        bh = [x.get("behind", 0) for x in sh]
        jm = [x.get("giant_joints_moved", 0) for x in sh]
        g = [num((r.get("gpu_shadow_ms") or {}).get("shadows")) for r in rows]
        g = [v for v in g if v is not None]
        fm = [r.get("gpu_frame_ms") for r in rows if r.get("gpu_frame_ms") is not None]
        extra = sorted(set(k for x in sh for k in x) - {"drawn", "waiting", "behind", "giant_joints_moved", "on",
                                                       "capacity", "current_weight", "draws", "giants", "missing",
                                                       "pages", "previous", "soft_reach", "swayed"})
        ex = {}
        for k in extra:
            v = [x.get(k) for x in sh if isinstance(x.get(k), (int, float))]
            ex[k] = f"{min(v)}-{st.median(v):g}-{max(v)}" if v else sh[-1].get(k)
        print(f"| {s['name']} | {min(dr)}-{int(st.median(dr))}-{max(dr)} | {int(st.median(wt))} / {max(wt)} / {wt[-1]} | "
              f"{max(bh)} | {min(jm)}-{max(jm)} | {st.median(g):.3f} / {max(g):.3f} | {st.median(fm):.2f} | {ex} |")
    print()
