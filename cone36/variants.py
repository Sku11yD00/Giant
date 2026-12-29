"""Blotchy bounce light in a house of thin walls: each round's cones turned anew, the light kept as a running mean,
and let go of where a brick's light as a whole has changed."""
SPECS = [("voxel_light.slang", "cs_light", "compute", "light_voxels_cs")]
TURN_A = ("voxel_light.slang", """float2 cone_turn(int3 voxel) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u);""", """groupshared uint g_was;
groupshared uint g_now;
groupshared uint g_known;
float2 cone_turn(int3 voxel, uint round) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u) ^ (round * 2654435761u);""")
TURN_B = ("voxel_light.slang", "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6))));",
          "cone_turn(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), f.frame_number));")
ZERO = ("voxel_light.slang", """    if (lane == 0) {
        g_count = 0;
    }""", """    if (lane == 0) {
        g_count = 0;
        g_was = 0;
        g_now = 0;
        g_known = 0;
    }""")
SUMS_A = ("voxel_light.slang", """    const uint count = g_count;
    for (uint j = lane; j < count; j += k_light_threads) {""", """    const uint count = g_count;
    float sum_was = 0.0;
    float sum_now = 0.0;
    uint known = 0u;
    for (uint j = lane; j < count; j += k_light_threads) {""")
SUMS_B = ("voxel_light.slang", """        g_gathered[g_filled[j]] = pack_light(bounce, sun);
""", """        g_gathered[g_filled[j]] = pack_light(bounce, sun);
        const uint before = light.Load(slot * 4);
        if (light_lit(before)) {
            sum_was += dot(unpack_light(before), float3(0.2126, 0.7152, 0.0722));
            sum_now += dot(min(bounce, float3(63.875, 63.875, 63.875)), float3(0.2126, 0.7152, 0.0722));
            ++known;
        }
""")
def keep(k):
    return [("voxel_light.slang", """    // Each face's own gather, averaged with its neighbours' (one round's: the brick's own are all here).
    GroupMemoryBarrierWithGroupSync();
""", """    if (known > 0u) {
        InterlockedAdd(g_was, uint(sum_was * 1024.0 + 0.5));
        InterlockedAdd(g_now, uint(sum_now * 1024.0 + 0.5));
        InterlockedAdd(g_known, known);
    }
    // Each face's own gather, averaged with its neighbours' (one round's: the brick's own are all here).
    GroupMemoryBarrierWithGroupSync();
    const float all_was = float(g_was);
    const float all_now = float(g_now);
    const float changed = abs(all_now - all_was) / (max(all_now, all_was) + 1.0);
    const float steady = 0.1 + 0.6 / sqrt(float(max(g_known, 1u)));
    const float take = lerp(%s, 1.0, saturate((changed - steady) / (steady + 0.1)));
""" % k), ("voxel_light.slang", """        const float3 bounce = surface_average(light, pool, table, from, int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n, own);
""", """        float3 bounce = surface_average(light, pool, table, from, int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n, own);
        const uint was = light.Load(light_slot(index, i, back) * 4);
        if (light_lit(was)) {
            bounce = lerp(unpack_light(was), bounce, take);
        }
""")]
P = "blotch2_probe.py"
COMMON = [TURN_A, TURN_B, ZERO, SUMS_A, SUMS_B]
VARIANTS = {"OLD": ([], P), "B16": (COMMON + keep("0.0625"), P), "B32": (COMMON + keep("0.03125"), P)}
