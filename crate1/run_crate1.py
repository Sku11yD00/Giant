"""crate1: compiles diagnosis shaders for the lookup (resolve.slang only, the rest from cone14/shaders_X1), then pictures of a
sealed box and stacked crates. Uses face5/pkg, cone14/var_X1, cone14/shaders_X1."""
import os, re, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
PKG = os.path.join(ROOT, "face5", "pkg"); SRC = os.path.join(ROOT, "face5", "src_2eb0760f")
VAR = os.path.join(ROOT, "cone14", "var_X1"); X1 = os.path.join(ROOT, "cone14", "shaders_X1")
SLANGC = os.path.join(ROOT, "face5", "ci_slang", "bin", "slangc.exe")
log = open(os.path.join(HERE, "run_crate1.log"), "a")
def say(*a):
    s = " ".join(str(x) for x in a); print(s, flush=True); log.write(s + "\n"); log.flush()
def patched(s, mode):
    def r(a, b):
        nonlocal s
        assert s.count(a) == 1, (s.count(a), a); s = s.replace(a, b)
    r("float4 bounce_on_level(VoxelWorld w,", "static float3 g_dbg_n = float3(0.0, 0.0, 0.0);\nstatic float g_dbg_w = 0.0;\nstatic float4 g_dbg_near = float4(0.0, 0.0, 0.0, 0.0);\nstatic float4 g_dbg_first = float4(0.0, 0.0, 0.0, 0.0);\nstatic float4 g_dbg_along = float4(0.0, 0.0, 0.0, 0.0);\nstatic float g_dbg_have = 0.0;\nstatic bool g_dbg_on = false;\nfloat4 bounce_on_level(VoxelWorld w,")
    r("        const float3 lit = unpack_light(lw);\n        sum += wt * lit;", "        const float3 lit = unpack_light(lw);\n        if (g_dbg_on) {\n            g_dbg_n += near * abs(vn);\n            g_dbg_w += near;\n            if (near > g_dbg_near.w) {\n                g_dbg_near = float4(dot(lit, float3(0.33, 0.33, 0.33)), saturate(facing), thin_voxel(packed) ? 1.0 : 0.0, near);\n            }\n        }\n        sum += wt * lit;")
    r("        float4 beside_here;\n", "        float4 beside_here;\n        g_dbg_on = k == 0u;\n")
    r("            around = beside_here;\n            if (beside && have < 1.0) {\n                bounce_add(bounce_along(w, light, levels, pool, table, level, p, n), sum, have);\n            }",
      "            around = beside_here;\n            g_dbg_first = here;\n            g_dbg_have = have;\n            g_dbg_along = bounce_along(w, light, levels, pool, table, level, p, n);\n            if (beside && have < 1.0) {\n                bounce_add(g_dbg_along, sum, have);\n            }")
    out = {"A": "float3(g_dbg_have, have, float(level) * 0.25)", "B": "g_dbg_n / max(g_dbg_w, 1e-4)",
           "C": "g_dbg_first.rgb / max(g_dbg_first.w, 1e-4)", "D": "g_dbg_along.rgb / max(g_dbg_along.w, 1e-4)",
           "E": "g_dbg_near.rgb"}[mode]
    r("    return have > 1e-3 ? float4(sum / have, have) : float4(0.0, 0.0, 0.0, 0.0);\n}", f"    return float4({out}, 1.0);\n}}")
    return s
specs = [x for x in re.findall(r"shaders/([\w./]+):(\w+):(\w+):(\w+)", open(os.path.join(SRC, "engine", "render", "CMakeLists.txt"), encoding="utf-8").read()) if x[0] == "resolve.slang"]
folders = {"N": None, "X1": X1}
for mode in "ABCDE":
    root = os.path.join(HERE, "var_" + mode)
    if os.path.isdir(root): shutil.rmtree(root)
    shutil.copytree(VAR, root)
    p = os.path.join(root, "engine", "render", "shaders", "voxel_gi.slang")
    text = patched(open(p, encoding="utf-8").read(), mode); open(p, "w", encoding="utf-8", newline="\n").write(text)
    out = os.path.join(HERE, "shaders_" + mode)
    if os.path.isdir(out): shutil.rmtree(out)
    shutil.copytree(X1, out)
    def one(sp):
        f, e, st, n = sp
        r = subprocess.run([SLANGC, os.path.join(root, "engine", "render", "shaders", f), "-target", "dxil", "-profile", "sm_6_6", "-entry", e, "-stage", st, "-O3", "-I", os.path.join(root, "engine", "rhi", "shaders"), "-o", os.path.join(out, n + ".bin")], capture_output=True, text=True)
        return n, r.returncode, (r.stdout + r.stderr)[-500:]
    with ThreadPoolExecutor(8) as ex: bad = [x for x in ex.map(one, specs) if x[1]]
    say(mode, "compiled", len(specs) - len(bad), "/", len(specs), time.strftime("%H:%M:%S"))
    for b in bad: say("FAIL", *b)
    if not bad: folders[mode] = out
if "compile" in sys.argv[1:]: sys.exit(0)
began = time.strftime("%Y-%m-%dT%H:%M:%S")
def resets():
    r = subprocess.run(["powershell", "-NoProfile", "-Command", f"@(Get-WinEvent -FilterHashtable @{{LogName='System';ProviderName='nvlddmkm';StartTime='{began}'}} -EA SilentlyContinue).Count"], capture_output=True, text=True)
    return int((r.stdout.strip() or "0").splitlines()[-1])
for tag, folder in folders.items():
    env = dict(os.environ, SDL_AUDIO_DRIVER="dummy")
    if folder: env["GIANT_SHADER_DIR"] = folder
    r = subprocess.run([sys.executable, os.path.join(HERE, "crate_probe.py"), PKG, os.path.join(HERE, "out"), tag, "--muted"], env=env, capture_output=True, text=True, timeout=300)
    n = resets(); say(tag, "rc", r.returncode, "resets", n, time.strftime("%H:%M:%S"), (r.stdout + r.stderr)[-300:] if r.returncode else "")
    if n: sys.exit(1)
say("ALLDONE")
