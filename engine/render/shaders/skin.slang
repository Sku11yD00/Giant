// Skinned meshes (renderer.h: add_skinned_mesh, set_pose): poses a mesh's
// vertices into its geometry in the pool, from its bind-space copy, and
// fits each cluster's culling sphere around what it became. One thread
// group per cluster, a thread per vertex.
//
// The source (k_skin_vertex_bytes each, cluster after cluster from
// Cluster::skin_first): bind position, bind normal and tangent (packed as in
// the pool, common.slang), four joints (u16) and
// four weights (u8, in 255ths summing to 255). The matrices: one per joint,
// three rows of float4 (a 3x4 affine matrix), bind space to the mesh's;
// after them, a weight per morph target. A morphed mesh's source vertex
// has a MorphRange (8 bytes: first, count) of MorphEntries (20 bytes: the
// position's move as floats, the normal's as three signed 10-bit numbers
// over -2..2, the target), added by their weights to the bind position and
// normal before skinning. Layouts match engine/render/src/gpu_layout.h
// (SkinPush, Cluster, MorphRange, MorphEntry).
#include "common.slang"

static const uint k_skin_vertex_bytes = 32;
static const uint k_skin_matrix_bytes = 48;
static const uint k_skin_dispatch_width = 65535; // groups along x

struct SkinPush {
    uint source;        // read descriptor
    uint clusters;      // write descriptor: the mesh's clusters (their bounds are refit)
    uint residency;     // read descriptor: the mesh's residency table
    uint pool;          // write descriptor: the geometry pool
    uint matrices;      // read descriptor (transient memory)
    uint matrix_offset;
    uint cluster_count;
    uint joint_count;
    uint first_cluster; // this dispatch: clusters first_cluster .. + cluster_count
    uint morph_ranges;  // read descriptor (morph_count > 0)
    uint morph_entries; // read descriptor
    uint weight_offset; // into matrices: a float per morph target
    uint morph_count;   // 0: no morphs
    uint pad0;
    uint pad1;
    uint pad2;
};
ConstantBuffer<SkinPush> push : register(b0);

// Floats ordered as uints (for atomics): larger floats give larger uints.
uint ordered(float f) {
    const uint u = asuint(f);
    return (u & 0x80000000u) != 0 ? ~u : u | 0x80000000u;
}
float unordered(uint u) {
    return asfloat((u & 0x80000000u) != 0 ? u & 0x7FFFFFFFu : ~u);
}

groupshared uint g_lo[3];
groupshared uint g_hi[3];
groupshared uint g_radius;

static const uint k_morph_entry_bytes = 20;
static const float k_morph_normal_range = 2.0;
// A vertex's moves at most: one a target (geometry::k_max_morph_targets).
static const uint k_morph_vertex_entries = 2048;

// A signed 10-bit number (bits `shift` up) over -1..1.
float snorm10(uint packed, uint shift) {
    const int v = int(packed << (22u - shift)) >> 22;
    return max(float(v) / 511.0, -1.0);
}

float3 row_apply(float4 r0, float4 r1, float4 r2, float3 p, float w) {
    const float4 h = float4(p, w);
    return float3(dot(r0, h), dot(r1, h), dot(r2, h));
}

// What poses a vertex (SkinPush's, and WetPush's).
struct Pose {
    uint source;
    uint matrices;
    uint matrix_offset;
    uint joint_count;
    uint morph_ranges;
    uint morph_entries;
    uint weight_offset;
    uint morph_count;
};
struct PosedVertex {
    float3 p;
    float3 n;
    float4 t; // the tangent, and the bitangent's sign
};
// The skin source's vertex `at`, posed, in the mesh's space.
PosedVertex posed(Pose pose, uint at) {
    ByteAddressBuffer source = read_buffer(pose.source);
    const uint s = at * k_skin_vertex_bytes;
    const float3 rest = asfloat(source.Load3(s)); // (unmorphed)
    float3 bind = rest;
    const uint2 frame = source.Load2(s + 12);
    float3 bind_normal = unpack_vertex_normal(frame.x);
    if (pose.morph_count > 0) {
        // Its morphs' moves, by their weights, before the joints.
        ByteAddressBuffer morph_weights = read_buffer(pose.matrices);
        const uint2 range = read_buffer(pose.morph_ranges).Load2(at * 8);
        ByteAddressBuffer entries = read_buffer(pose.morph_entries);
        const uint count = min(range.y, k_morph_vertex_entries);
        for (uint k = 0; k < count; ++k) {
            const uint e = (range.x + k) * k_morph_entry_bytes;
            const uint target = entries.Load(e + 16);
            if (target >= pose.morph_count) continue;
            const float w = asfloat(morph_weights.Load(pose.weight_offset + target * 4));
            if (w == 0.0) continue;
            const uint turn = entries.Load(e + 12);
            bind += asfloat(entries.Load3(e)) * w;
            bind_normal += float3(snorm10(turn, 0u), snorm10(turn, 10u), snorm10(turn, 20u)) * (k_morph_normal_range * w);
        }
    }
    const float4 bind_tangent = unpack_vertex_tangent(frame.y);
    const uint2 joints = source.Load2(s + 20);
    const uint weights = source.Load(s + 28);
    ByteAddressBuffer matrices = read_buffer(pose.matrices);
    float3 p = float3(0.0, 0.0, 0.0);
    float3 n = float3(0.0, 0.0, 0.0);
    float3 t = float3(0.0, 0.0, 0.0);
    // The first weighted joint mirroring turns the bitangent (as the CPU
    // rest pose does with slot 0, which glTF import always weights).
    float handedness = 0.0;
    for (uint k = 0; k < 4; ++k) {
        const float w = float((weights >> (8 * k)) & 0xFFu) / 255.0;
        const uint joint = ((k < 2 ? joints.x : joints.y) >> (16 * (k & 1))) & 0xFFFFu;
        if (w == 0.0 || joint >= pose.joint_count) {
            continue;
        }
        const uint m = pose.matrix_offset + joint * k_skin_matrix_bytes;
        const float4 r0 = asfloat(matrices.Load4(m));
        const float4 r1 = asfloat(matrices.Load4(m + 16));
        const float4 r2 = asfloat(matrices.Load4(m + 32));
        p += row_apply(r0, r1, r2, bind, 1.0) * w;
        n += row_apply(r0, r1, r2, bind_normal, 0.0) * w;
        t += row_apply(r0, r1, r2, bind_tangent.xyz, 0.0) * w;
        if (handedness == 0.0) {
            handedness = dot(r0.xyz, cross(r1.xyz, r2.xyz)) < 0.0 ? -1.0 : 1.0;
        }
    }
    handedness = handedness < 0.0 ? -1.0 : 1.0;
    const float len2 = dot(n, n);
    n = len2 > 1e-24 ? n * rsqrt(len2) : float3(0.0, 1.0, 0.0);
    // The tangent stays perpendicular to the posed normal.
    t -= n * dot(n, t);
    const float tlen2 = dot(t, t);
    t = tlen2 > 1e-24 ? t * rsqrt(tlen2) : (abs(n.x) < 0.9 ? normalize(float3(1.0, 0.0, 0.0) - n * n.x)
                                                            : normalize(float3(0.0, 1.0, 0.0) - n * n.y));
    if (!all(isfinite(p))) {
        p = rest; // a broken matrix: left at bind rather than spread over the screen
    }
    PosedVertex v;
    v.p = p;
    v.n = n;
    v.t = float4(t, bind_tangent.w * handedness);
    return v;
}

[shader("compute")]
[numthreads(128, 1, 1)]
void cs_skin(uint3 group_id : SV_GroupID, uint tid : SV_GroupIndex) {
    // Whole groups leave together (before any barrier).
    const uint nth = group_id.x + group_id.y * k_skin_dispatch_width;
    if (nth >= push.cluster_count) {
        return;
    }
    const uint index = push.first_cluster + nth;
    RWByteAddressBuffer clusters = write_buffer(push.clusters);
    const uint at = index * k_cluster_bytes;
    const uint4 a = clusters.Load4(at);
    const uint4 d = clusters.Load4(at + 16);
    const uint vertex_offset = a.x;
    const uint vertex_count = min(a.y, 128u);
    const uint group = d.x;
    const uint first = d.w; // skin_first
    const uint base = read_buffer(push.residency).Load(group * 4);
    if (base == k_not_resident) {
        return; // not loaded: nothing to pose (it is posed once it is)
    }
    if (tid == 0) {
        for (uint k = 0; k < 3; ++k) {
            g_lo[k] = 0xFFFFFFFFu;
            g_hi[k] = 0u;
        }
        g_radius = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    float3 p = float3(0.0, 0.0, 0.0);
    const bool mine = tid < vertex_count;
    if (mine) {
        Pose pose;
        pose.source = push.source;
        pose.matrices = push.matrices;
        pose.matrix_offset = push.matrix_offset;
        pose.joint_count = push.joint_count;
        pose.morph_ranges = push.morph_ranges;
        pose.morph_entries = push.morph_entries;
        pose.weight_offset = push.weight_offset;
        pose.morph_count = push.morph_count;
        const PosedVertex at_now = posed(pose, first + tid);
        p = at_now.p;
        RWByteAddressBuffer pool = write_buffer(push.pool);
        // The uv (at 20) never moves.
        const uint v = base + vertex_offset + tid * k_mesh_vertex_bytes;
        pool.Store3(v, asuint(p));
        pool.Store2(v + 12, uint2(pack_vertex_normal(at_now.n), pack_vertex_tangent(at_now.t.xyz, at_now.t.w)));
        uint ignored;
        for (uint k = 0; k < 3; ++k) {
            InterlockedMin(g_lo[k], ordered(p[k]), ignored);
            InterlockedMax(g_hi[k], ordered(p[k]), ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (vertex_count == 0) {
        return; // (whole group) nothing to bound
    }
    const float3 lo = float3(unordered(g_lo[0]), unordered(g_lo[1]), unordered(g_lo[2]));
    const float3 hi = float3(unordered(g_hi[0]), unordered(g_hi[1]), unordered(g_hi[2]));
    const float3 centre = (lo + hi) * 0.5;
    if (mine) {
        uint ignored;
        InterlockedMax(g_radius, asuint(length(p - centre)), ignored); // non-negative: orders as uints
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid == 0) {
        // A hair over, for rounding: culling must never cut what is drawn.
        const float r = asfloat(g_radius);
        clusters.Store4(at + 32, asuint(float4(centre, r * 1.0001 + 1e-5 * max(length(centre), 1.0))));
    }
}

// --- What water touched (renderer.h: soak) -------------------------------------
//
// Each vertex of a skinned mesh keeps when water last reached it and how far
// under it was: a word each, in the skin source's order (every level of
// detail's own), so the wet stays where it is on the body however it moves
// after. Bits 8 to 31 the wet clock's tick (common.slang's k_wet_ticks a
// second), bits 0 to 7 the depth in bands of k_wet_band of its size, 1 to 255
// for -k_wet_reach to k_wet_reach (128: at the surface; over it, under 0, so a triangle the
// waterline crosses has it where it ran and not along its edges). 0: dry.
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
