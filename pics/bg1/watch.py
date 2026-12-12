# Watches every 100 ms: foreground process/title, editor top-level windows, z-order vs foreground.
# If the editor (from MYDIR) is foreground or above the foreground and visible, it kills that editor (mine) and writes ABORT.
import ctypes, ctypes.wintypes as W, time, sys, os, json
u = ctypes.WinDLL("user32", use_last_error=True); k = ctypes.WinDLL("kernel32", use_last_error=True)
LOG, MYDIR, STOP = sys.argv[1], sys.argv[2].lower().replace("/", "\\"), sys.argv[3]
u.GetWindow.restype = W.HWND; u.GetTopWindow.restype = W.HWND; u.GetForegroundWindow.restype = W.HWND
def pid_of(h):
    p = W.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(p)); return p.value
def path_of(pid):
    h = k.OpenProcess(0x1000, False, pid)
    if not h: return ""
    b = ctypes.create_unicode_buffer(1024); n = W.DWORD(1024); k.QueryFullProcessImageNameW(h, 0, b, ctypes.byref(n)); k.CloseHandle(h); return b.value
def title(h):
    b = ctypes.create_unicode_buffer(256); u.GetWindowTextW(h, b, 256); return b.value
cache = {}
def exe(pid):
    if pid not in cache: cache[pid] = path_of(pid)
    return cache[pid]
f = open(LOG, "a", encoding="utf-8")
while not os.path.exists(STOP):
    t = time.time(); fg = u.GetForegroundWindow(); fpid = pid_of(fg) if fg else 0; fexe = exe(fpid)
    h = u.GetTopWindow(None); i = 0; fgi = None; eds = []
    while h:
        if h == fg: fgi = i
        p = pid_of(h)
        if exe(p).lower().endswith("giant_editor.exe") and u.GetWindow(h, 4) is None and title(h):
            eds.append({"i": i, "vis": bool(u.IsWindowVisible(h)), "min": bool(u.IsIconic(h)), "title": title(h)[:40], "pid": p, "mine": exe(p).lower().startswith(MYDIR)})
        h = u.GetWindow(h, 2); i += 1
    rec = {"t": round(t, 2), "fg": os.path.basename(fexe), "fgt": title(fg)[:50] if fg else "", "fgi": fgi, "eds": eds}
    rec["ed_fg"] = os.path.basename(fexe).lower() == "giant_editor.exe"
    rec["ed_above"] = any(e["vis"] and not e["min"] and fgi is not None and e["i"] < fgi for e in eds)
    f.write(json.dumps(rec) + "\n"); f.flush()
    if rec["ed_fg"] or rec["ed_above"]:
        for e in eds:
            if e["mine"]: os.system(f"taskkill /PID {e['pid']} /F >NUL 2>&1")
        open(STOP + ".ABORT", "w").write(json.dumps(rec)); f.write(json.dumps({"ABORT": rec}) + "\n"); break
    time.sleep(max(0, 0.1 - (time.time() - t)))
