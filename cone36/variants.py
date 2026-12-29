"""Blotchy bounce light in a house of thin walls: each round's cones turned anew, and the light kept as a running mean."""
SPECS = [("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
TURN_A = ("voxel_light.slang", """float2 cone_turn(int3 voxel) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u);""", """float2 cone_turn(int3 voxel, uint round) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u) ^ (round * 2654435761u);""")
TURN_B = ("voxel_light.slang", "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6))));",
          "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), f.frame_number));")
def keep(k):
    return ("voxel_light.slang", """        const float3 bounce = surface_average(light, pool, table, from, int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n, own);
""", """        float3 bounce = surface_average(light, pool, table, from, int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n, own);
        const uint was = light.Load(light_slot(index, i, back) * 4);
        if (light_lit(was)) {
            const float3 o = unpack_light(was);
            const float3 d = abs(bounce - o);
            const float3 m = max(bounce, o);
            const float rel = max(d.x, max(d.y, d.z)) / (max(m.x, max(m.y, m.z)) + 1e-4);
            bounce = lerp(o, bounce, lerp(%s, 1.0, saturate((rel - 0.5) * 4.0)));
        }
""" % k)
P = "blotch2_probe.py"
VARIANTS = {"TIME8": ([TURN_A, TURN_B, keep("0.125")], P), "TIME16": ([TURN_A, TURN_B, keep("0.0625")], P), "TIME32": ([TURN_A, TURN_B, keep("0.03125")], P)}
