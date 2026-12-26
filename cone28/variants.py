G, L, R = "voxel_gi.slang", "voxel_light.slang", "resolve.slang"
SPECS = [("resolve.slang", "cs_bounce", "compute", "resolve_bounce_cs"), ("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
LUM = "dot(%s, float3(0.2126, 0.7152, 0.0722))"
# Whose trust a floor's light is: red the first level's, green the coarser ones', blue the voxels side on to it.
def who(lit):
    x = (lambda c: LUM % c) if lit else (lambda c: "0.1")
    return [
        (G, "        sum += trust * (got.rgb / got.w);", "        sum += trust * %s * g_who;" % x("(got.rgb / got.w)")),
        (G, "void bounce_add(float4 got,", "static float3 g_who = float3(1.0, 0.0, 0.0);\nvoid bounce_add(float4 got,"),
        (G, "        sum += fill * lit * min(1.0, dot(open, k_bright) / max(dot(lit, k_bright), 1e-6));",
            "        sum += fill * float3(0.0, 0.0, 1.0) * %s;" % ("min(dot(lit, k_bright), dot(open, k_bright))" if lit else "0.1")),
        (G, "        const float4 here = bounce_on_level(w, light, levels, pool, table, level + k, p, n, edges, beside_here);",
            "        const float4 here = bounce_on_level(w, light, levels, pool, table, level + k, p, n, edges, beside_here);\n"
            "        g_who = k == 0u ? float3(1.0, 0.0, 0.0) : float3(0.0, 1.0, 0.0);"),
        # (nothing found, or little: no sky's colours)
        (R, "    return float4(min(bounce.rgb, float3(60000.0, 60000.0, 60000.0)), lerp(bounce.w, saturate(bounce.w * 10.0), deep));",
            "    return deep > 0.0 && bounce.w < 1e-3 ? float4(0.1, 0.1, 0.0, 1.0) : float4(bounce.rgb, 1.0);"),
    ]
# Where a voxel's light under the ground comes from: green the open sky at a cone's end, blue a stand-in for one not lit
# yet, red voxels of 16 m and more, grey the rest.
SRC = [
    (G, "    return color + open * sky_radiance(f, dir);", "    return color + open * (g_under > 0.0 ? float3(0.0, 1.0, 0.0) * %s : sky_radiance(f, dir));" % (LUM % "sky_radiance(f, dir)")),
    (G, "            met = voxel_met(f, packed, vn, lw, lamp, dir, origin, origin + dir * t, centre, size);",
        "            met = voxel_met(f, packed, vn, lw, lamp, dir, origin, origin + dir * t, centre, size);\n"
        "            if (g_under > 0.0 && stood) { met.rgb = float3(0.0, 0.0, 1.0) * %s; }\n"
        "            else if (g_under > 0.0 && size > 15.0) { met.rgb = float3(1.0, 0.0, 0.0) * %s; }" % (LUM % "met.rgb", LUM % "met.rgb")),
    (G, "            if (!light_lit(lw)) {\n                lw = stand_in_word(w, light, levels, pool, table, used, centre, vn);",
        "            const bool stood = !light_lit(lw);\n            if (stood) {\n                lw = stand_in_word(w, light, levels, pool, table, used, centre, vn);"),
    (G, "                    const float4 here = wt * voxel_met(f, packed, vn, lw, lamp, dir, origin, p, centre, size);",
        "                    float4 here = wt * voxel_met(f, packed, vn, lw, lamp, dir, origin, p, centre, size);\n"
        "                    if (g_under > 0.0 && stood) { here.rgb = float3(0.0, 0.0, 1.0) * %s; }\n"
        "                    else if (g_under > 0.0 && size > 15.0) { here.rgb = float3(1.0, 0.0, 0.0) * %s; }" % (LUM % "here.rgb", LUM % "here.rgb")),
    (G, "                    if (!light_lit(lw)) {\n                        lw = stand_in_word(",
        "                    const bool stood = !light_lit(lw);\n                    if (stood) {\n                        lw = stand_in_word("),
]
# Candidate fixes. 1: a voxel of 16 m and more wholly under the land is not lit from over it.
F1 = [
    (L, "        g_gathered[g_filled[j]] = pack_light(bounce, sun);",
        "        if (size > 15.0) {\n            float buried = 1.0;\n            for (uint z = 0u; z < 5u; ++z) {\n"
        "                const float2 to = z == 4u ? float2(0.0, 0.0) : float2((z & 1u) != 0u ? 0.4 : -0.4, (z & 2u) != 0u ? 0.4 : -0.4);\n"
        "                float over_it;\n                const bool known = over_land(g_land, centre + float3(to.x, 0.5, to.y) * size, over_it);\n"
        "                buried = min(buried, known ? saturate(-over_it / size * 4.0 - 1.0) : 0.0);\n            }\n"
        "            bounce *= 1.0 - buried;\n        }\n        g_gathered[g_filled[j]] = pack_light(bounce, sun);"),
]
# 2: no stand-in under the ground from a voxel that reaches up over where the cone starts.
F2 = [
    (G, "            if (light_lit(word) && dot(face_normal(packed, n), n) > 0.5) {",
        "            if (light_lit(word) && dot(face_normal(packed, n), n) > 0.5 && !(g_under > 0.0 && i >= 5u)) {"),
]
# 3: up-facing voxels of 8 m and more that reach over where the cone starts: their lit top is not seen from under it.
F3 = [
    (G, "        met *= 1.0 - away * (1.0 - roof) * saturate(k_passed_by * dot(n, p - centre) / size);",
        "        met *= 1.0 - away * (1.0 - roof) * saturate(k_passed_by * dot(n, p - centre) / size);\n"
        "        if (size > 7.0 && n.y > 0.5 && centre.y + 0.5 * size > origin.y) {\n            met.rgb *= 1.0 - g_under;\n        }"),
]
VARIANTS = {"WHO": (who(False), "sealed_only.py"), "WHOLIT": (who(True), "sealed_only.py"), "SRC": (SRC, "sealed_only.py"),
            "F1": (F1, "sealed_only.py"), "F2": (F2, "sealed_only.py"), "F3": (F3, "sealed_only.py"),
            "ALL": (F1 + F2 + F3, "tunnel_light_probe.py")}
