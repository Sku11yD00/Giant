import sys
D = "engine/render/shaders/"
def sub(f, a, b):
    s = open(D + f, encoding="utf-8").read()
    if a not in s:
        print("  (not here:", a[:50], ")"); return
    open(D + f, "w", encoding="utf-8", newline="\n").write(s.replace(a, b))
for v in sys.argv[1].split("+"):
    if v == "even":
        sub("sky_common.slang", "moves ? 4.0 : pixel", "(moves || shape.driven > 0.0) ? 4.0 : pixel")
    elif v == "ground":
        sub("resolve.slang", "float ground = tn.a > 1.5 ? 0.0 : (tn.a < 0.0 && tn.a >= -1.0 ? -tn.a : s.laid_soft);",
            "float ground = tn.a < 0.0 ? saturate(-tn.a) : (tn.a > 1.5 ? 0.0 : s.laid_soft);")
    elif v == "nomoves":
        sub("resolve.slang", "s.blotches_own || s.blotches_none, puddle", "false, puddle")
    elif v == "nodust":
        sub("sky_common.slang", "0.12 * saturate(lying.y * 3.0)", "0.0 * saturate(lying.y * 3.0)")
    elif v == "nogrime":
        sub("shading_extras.slang", "o.grime_on = gm.w;", "o.grime_on = 0u;")
    elif v == "noglow":
        sub("shading_extras.slang", "o.glow_on = glow.w;", "o.glow_on = 0u;")
    elif v == "oldsnow":
        sub("sky_common.slang", "snow = snow_lies(at, lying.y, tilt, moves ? 4.0 : pixel) * facing;",
            "snow = saturate(lying.y * 1.4 - lumps * 0.4) * facing;")
    elif v == "tangent":
        sub("resolve.slang", "if (h.textures.y != k_no_texture || skin) {", "if (h.textures.y != k_no_texture || skin || inst.laid) {")
