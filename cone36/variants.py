"""Blotchy bounce light in a house of thin walls: neighbours' cone sets drawn so that any 5 x 5 of a surface look 125 different ways."""
SPECS = [("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
OPAQUE = ("voxel_gi.slang", "const float stopped = min(through, max(most_stopped(met.a, depth) - a, 0.0));", "const float stopped = 1.0 - a;")
TURN_A = ("voxel_light.slang", """float2 cone_turn(int3 voxel) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u);
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return float2(float(h & 1023u), float((h >> 10) & 1023u)) / 1024.0;
}""", """float2 cone_turn(int3 voxel, float3 n) {
    const float3 a = abs(n);
    const uint axis = a.x > a.y ? (a.x > a.z ? 0u : 2u) : (a.y > a.z ? 1u : 2u);
    const int i = ((voxel[(axis + 1u) % 3u] + 5 * voxel[(axis + 2u) % 3u]) % 25 + 25) % 25;
    return float2(float(i) + 0.5, float((i * 7) % 25) + 0.5) / 25.0;
}""")
TURN_B = ("voxel_light.slang", "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6))));",
          "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n));")
P = "blotch2_probe.py"
VARIANTS = {"OLD": ([], P), "STRAT": ([TURN_A, TURN_B], P), "STRAT_OPAQUE": ([TURN_A, TURN_B, OPAQUE], P)}
