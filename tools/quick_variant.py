import sys
p = "engine/render/shaders/voxel_gi.slang"; t = open(p).read()
def sub(a, b):
    global t
    assert t.count(a) == 1, a
    t = t.replace(a, b)
v = sys.argv[1]
if v != "asis": sub("static const float k_quick_enough = 0.7;", f"static const float k_quick_enough = 0.{v};")
if "raw" in sys.argv[2:]: sub("(1.0 - most) * share * share * share * share", "0.0")
open(p, "w").write(t)
