import sys
p = "engine/render/shaders/voxel_gi.slang"; t = open(p).read()
def sub(a, b):
    global t
    assert t.count(a) == 1, a
    t = t.replace(a, b)
v = sys.argv[1]
if "eight" in v: sub("const float four = quick ? saturate(", "const float four = quick ? 0.0 * saturate(")
if "end" in v: sub("static const float k_quick_enough = 0.7;", "static const float k_quick_enough = 1.0;")
if "80" in v: sub("static const float k_quick_enough = 0.7;", "static const float k_quick_enough = 0.8;")
if "85" in v: sub("static const float k_quick_enough = 0.7;", "static const float k_quick_enough = 0.85;")
open(p, "w").write(t)
