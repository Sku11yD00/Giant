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
#include "skin_pose.slang"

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
