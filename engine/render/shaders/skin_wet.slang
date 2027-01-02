// What water touched (renderer.h: soak).
//
// Each vertex of a skinned mesh keeps when water last reached it and how far
// under it was: a word each, in the skin source's order (every level of
// detail's own), so the wet stays where it is on the body however it moves
// after. Bits 8 to 31 the wet clock's tick (common.slang's k_wet_ticks a
// second), bits 0 to 7 the depth in bands of k_wet_band of its size, 1 to 255
// for -k_wet_reach to k_wet_reach (128: at the surface; over it, under 0, so a triangle the
// waterline crosses has it where it ran and not along its edges). 0: dry.
#include "common.slang"
#include "skin_pose.slang"

struct WetPush {
    uint source;
    uint marks; // write descriptor: a word a vertex
    uint matrices;
    uint matrix_offset;
    uint joint_count;
    uint morph_ranges;
    uint morph_entries;
    uint weight_offset;
    uint morph_count;
    uint vertex_count;
    uint water; // read descriptor (transient): the mesh to its place (3 rows), then the surface's heights, across by across
    uint water_offset;
    uint across;
    float band;  // metres
    uint tick;   // now (or, loaded, when it was)
    uint forget; // ticks a mark counts for
    float x0;    // the heights' first corner, metres from its place
    float z0;
    float cell;  // metres between them
    uint pad0;
};
ConstantBuffer<WetPush> wet_push : register(b0);

static const float k_wet_none = -1e6; // (under this: no water there)

float surface_over(ByteAddressBuffer water, uint at, float2 xz) {
    const uint n = wet_push.across;
    const float most = float(n - 1u);
    const float2 g = clamp((xz - float2(wet_push.x0, wet_push.z0)) / max(wet_push.cell, 1e-6), 0.0, most);
    const uint2 i = min(uint2(g), uint2(max(n, 2u) - 2u, max(n, 2u) - 2u));
    const float2 t = g - float2(i);
    const uint2 o = min(i + 1u, uint2(n - 1u, n - 1u));
    const float4 h = asfloat(uint4(water.Load(at + (i.y * n + i.x) * 4u), water.Load(at + (i.y * n + o.x) * 4u),
                                   water.Load(at + (o.y * n + i.x) * 4u), water.Load(at + (o.y * n + o.x) * 4u)));
    const float most_h = max(max(h.x, h.y), max(h.z, h.w));
    const float least_h = min(min(h.x, h.y), min(h.z, h.w));
    // (One water, a river's slope at the steepest: not two with a drop between them.)
    if (least_h > k_wet_none && most_h - least_h <= 0.5 * wet_push.cell) {
        return lerp(lerp(h.x, h.y, t.x), lerp(h.z, h.w, t.x), t.y);
    }
    // (A shore between them: the nearest's.)
    return t.y < 0.5 ? (t.x < 0.5 ? h.x : h.y) : (t.x < 0.5 ? h.z : h.w);
}

[shader("compute")]
[numthreads(128, 1, 1)]
void cs_wet(uint3 group_id : SV_GroupID, uint tid : SV_GroupIndex) {
    const uint at = (group_id.x + group_id.y * k_skin_dispatch_width) * 128u + tid;
    if (at >= wet_push.vertex_count) {
        return;
    }
    Pose pose;
    pose.source = wet_push.source;
    pose.matrices = wet_push.matrices;
    pose.matrix_offset = wet_push.matrix_offset;
    pose.joint_count = wet_push.joint_count;
    pose.morph_ranges = wet_push.morph_ranges;
    pose.morph_entries = wet_push.morph_entries;
    pose.weight_offset = wet_push.weight_offset;
    pose.morph_count = wet_push.morph_count;
    const float3 p = posed(pose, at).p;
    ByteAddressBuffer water = read_buffer(wet_push.water);
    const float3 here = row_apply(asfloat(water.Load4(wet_push.water_offset)), asfloat(water.Load4(wet_push.water_offset + 16u)),
                                  asfloat(water.Load4(wet_push.water_offset + 32u)), p, 1.0);
    const float surface = surface_over(water, wet_push.water_offset + 48u, here.xz);
    const float under = clamp((surface - here.y) / max(wet_push.band, 1e-6), -k_wet_reach, k_wet_reach);
    if (!(under > -k_wet_reach)) {
        return;
    }
    RWByteAddressBuffer marks = write_buffer(wet_push.marks);
    const uint old = marks.Load(at * 4u);
    const bool kept = old != 0u && ((wet_push.tick - (old >> 8u)) & k_wet_tick_mask) < wet_push.forget;
    const float was = kept ? wet_depth(old) : -k_wet_reach;
    if (under <= 0.0 && under < was) {
        return; // (over the water, and it was wetter: it goes on drying)
    }
    marks.Store(at * 4u, ((wet_push.tick & k_wet_tick_mask) << 8u) | uint(round(max(was, under) * (127.0 / k_wet_reach)) + 128.0));
}
