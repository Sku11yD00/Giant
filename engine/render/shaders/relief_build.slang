// Skin relief's lists (relief.slang; architecture.md, "Skin relief"), made
// for each raster pass of the main view, after culling found its clusters
// and before they are drawn:
//   cs_step 0   the pass's first refined triangle; arguments for cs_pick
//   cs_pick     a thread per cluster of the pass: skin with relief whose
//               cluster could hold an edge longer than the target on
//               screen is a candidate
//   cs_step 1   arguments for a group per candidate (too many in the
//               first pass: no relief this frame)
//   cs_need     the triangles the candidates take at each budget step
//               (both passes: the frame's whole need, kept for the next)
//   cs_step 2   (first pass) the first step that fits the budget, for the
//               whole frame: every edge is cut alike, so nothing cracks;
//               the need it fits is the larger of last frame's whole (what
//               the second pass found then too) and this pass's grown by
//               half, so the second pass has room
//   cs_emit     a group per candidate: its triangles' edges cut at the
//               frame's step; if any edge is cut, its patches and refined
//               triangles are listed and its visible-list entry marked (its
//               plain triangles are not drawn)
//   cs_step 3   the draw's arguments for this pass's refined triangles; the
//               frame's need so far kept (after the candidates' list) for
//               the next frame's step
// Counter slots match engine/render/src/gpu_layout.h.
#include "relief.slang"

static const uint k_slot_range = 60;
static const uint k_slot_relief_need = 64;
static const uint k_slot_relief_step = 72;
static const uint k_slot_relief_triangles = 73;
static const uint k_slot_relief_patches = 74;
static const uint k_slot_relief_candidates = 75;
static const uint k_slot_relief_candidate_overflow = 76;
static const uint k_slot_relief_first = 77;
static const uint k_slot_relief_clusters = 79;
static const uint k_slot_relief_plain = 80;
static const uint k_slot_relief_need_wrapped = 81;
static const uint k_args_relief_pick = 96;
static const uint k_args_relief_groups = 112;
static const uint k_args_relief_draw = 128;
static const uint k_args_relief_all = 144;
static const float k_relief_first_growth = 1.5; // src/relief.h

// relief.h's relief_expected_need: what the frame is expected to take at a
// step, from its first pass's need and last frame's whole (saturating).
uint relief_expected_need(uint first, uint last) {
    const float grown = float(first) * k_relief_first_growth;
    const uint scaled = grown >= 4294967040.0 ? 0xFFFFFFFFu : uint(ceil(grown));
    return max(scaled, last);
}

struct ReliefPush {
    uint frame;
    uint frame_offset;
    uint instances;
    uint instance_offset;
    uint meshes;
    uint mesh_offset;
    uint materials;
    uint material_offset;
    uint material_count;
    uint skin_looks;
    uint skin_looks_offset;
    uint skin_look_count;
    uint counters;
    uint visible;
    uint candidates;
    uint patches;
    uint triangles;
    uint args;
    uint pass;
    uint mode;
    uint capacity;
    uint candidate_capacity;
    uint pad0;
    uint pad1;
};
ConstantBuffer<ReliefPush> push : register(b0);

RWByteAddressBuffer counters() { return write_buffer(push.counters); }
uint counter(uint slot) { return counters().Load(slot * 4u); }

// The last frame's need at each step, after the candidates.
uint history_at(uint k) { return push.candidate_capacity * 4u + k * 4u; }

// Adds `n` to step k's need; a sum that wraps (many candidates' needs) marks the step as
// not fitting (k_slot_relief_need_wrapped's bit k), as its count no longer says.
void add_need(uint k, uint n) {
    uint was;
    counters().InterlockedAdd((k_slot_relief_need + k) * 4u, n, was);
    if (was > 0xFFFFFFFFu - n) {
        uint ignored;
        counters().InterlockedOr(k_slot_relief_need_wrapped * 4u, 1u << k, ignored);
    }
}

// Step k's need, or 0xFFFFFFFF when it wrapped.
uint need_at(uint k) {
    return (counter(k_slot_relief_need_wrapped) & (1u << k)) != 0u ? 0xFFFFFFFFu : counter(k_slot_relief_need + k);
}

// Takes `n` from a counter: its old value; k_relief_unused, and nothing taken, once it has
// reached `most` (so it never wraps: only groups running at once can pass it, by little).
uint take(uint slot, uint n, uint most) {
    if (counter(slot) >= most) {
        return k_relief_unused;
    }
    uint was;
    counters().InterlockedAdd(slot * 4u, n, was);
    return was;
}

// Groups along x at most 65535: the rest in rows.
uint3 groups_for(uint n) { return uint3(min(n, 65535u), n == 0u ? 1u : (n + 65534u) / 65535u, 1u); }

[shader("compute")]
[numthreads(1, 1, 1)]
void cs_step(uint3 id : SV_DispatchThreadID) {
    RWByteAddressBuffer args = write_buffer(push.args);
    if (push.mode == 0u) {
        const uint2 range = counters().Load2(k_slot_range * 4u);
        args.Store3(k_args_relief_pick, groups_for((range.y + 63u) / 64u));
        counters().Store(k_slot_relief_candidates * 4u, 0u);
        counters().Store(k_slot_relief_first * 4u, counter(k_slot_relief_triangles));
        return;
    }
    if (push.mode == 1u) {
        const uint n = min(counter(k_slot_relief_candidates), push.candidate_capacity);
        args.Store3(k_args_relief_groups, groups_for(n));
        return;
    }
    if (push.mode == 2u) {
        // (Candidates left out: no step at all, so no cluster is refined beside one that is not.)
        // The first step whose expected whole need fits: the larger of last frame's (both
        // passes) and this first pass's grown by k_relief_first_growth, so the second pass
        // (what this frame's depth shows that last frame's hid) rarely runs out of room;
        // when it does, its clusters are drawn plain (relief_plain) for that frame.
        uint step = k_relief_no_step;
        if (counter(k_slot_relief_candidate_overflow) == 0u) {
            RWByteAddressBuffer history = write_buffer(push.candidates);
            for (uint k = 0u; k < k_relief_steps; ++k) {
                if (relief_expected_need(need_at(k), history.Load(history_at(k))) <= push.capacity) {
                    step = k;
                    break;
                }
            }
        }
        counters().Store(k_slot_relief_step * 4u, step);
        return;
    }
    const uint first = counter(k_slot_relief_first);
    const uint end = min(counter(k_slot_relief_triangles), push.capacity); // (every one written)
    const uint count = end > first ? end - first : 0u;
    counters().Store((k_slot_relief_first + 1u) * 4u, count);
    args.Store4(k_args_relief_draw, uint4(count * 3u, 1u, 0u, 0u));
    args.Store4(k_args_relief_all, uint4(end * 3u, 1u, 0u, 0u)); // (both passes' so far: raster.slang's vs_relief_shadow)
    RWByteAddressBuffer history = write_buffer(push.candidates);
    for (uint k = 0u; k < k_relief_steps; ++k) {
        history.Store(history_at(k), need_at(k));
    }
}

Instance instance_at(uint index) {
    return load_instance(read_buffer(push.instances), push.instance_offset + index * k_instance_bytes);
}

ReliefLook look_of(Instance inst) {
    const uint at = push.material_offset + min(inst.material, push.material_count) * k_relief_material_bytes;
    return relief_look(read_buffer(push.materials), at, push.skin_looks, push.skin_looks_offset, push.skin_look_count);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_pick(uint3 group : SV_GroupID, uint tid : SV_GroupIndex) {
    const uint2 range = counters().Load2(k_slot_range * 4u);
    const uint i = (group.y * 65535u + group.x) * 64u + tid;
    if (i >= range.y) {
        return;
    }
    const uint entry_index = range.x + i;
    const uint2 entry = write_buffer(push.visible).Load2(entry_index * 8u);
    const Instance inst = instance_at(entry.x);
    const ReliefLook look = look_of(inst);
    if (look.levels == 0u) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster c = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & ~k_relief_refined);
    const uint base = group_offset(mesh, c.group);
    // Refinable or not is read from the cluster's vertex 0 alone: build_skinned_clusters gives
    // every vertex of a skinned mesh its relief word (k_relief_vertex) and a skinned mesh
    // grows none, while other meshes' grow words are never taken for one (relief_refinable),
    // so a cluster is refinable whole or not at all (whole meshes are skinned or not).
    if (base == k_not_resident || c.vertex_count == 0u ||
        !relief_refinable(read_buffer(f.pool).Load(cluster_vertex_at(base, c, 0u) + 28u))) {
        return; // (not a skinned mesh's)
    }
    // No edge in it is longer than its sphere is wide: none could be cut there.
    const float3 centre = to_world(inst, c.bounds.xyz);
    const float radius = c.bounds.w * inst.max_scale;
    const float d = length(centre - eye_of(f)) - radius;
    const float widest = 2.0 * radius * f.pixels_per_unit / max(d, f.near_plane);
    if (!(widest > k_relief_pixels)) {
        return;
    }
    uint at;
    counters().InterlockedAdd(k_slot_relief_candidates * 4u, 1u, at);
    if (at < push.candidate_capacity) {
        write_buffer(push.candidates).Store(at * 4u, entry_index);
    } else {
        uint ignored;
        counters().InterlockedOr(k_slot_relief_candidate_overflow * 4u, 1u << push.pass, ignored);
        // (The first pass's: no relief this frame. The second's: drawn plain, maybe beside relief.)
        if (push.pass == 1u) counters().InterlockedAdd(k_slot_relief_plain * 4u, 1u, ignored);
    }
}

// A candidate cluster's triangle `t` (thread), its corners camera-relative.
struct ReliefCluster {
    bool valid;
    uint entry_index;
    Instance inst;
    ReliefLook look;
    Cluster cluster;
    uint base;
};

ReliefCluster candidate(uint3 group) {
    ReliefCluster r;
    r.valid = false;
    const uint g = group.y * 65535u + group.x;
    if (g >= min(counter(k_slot_relief_candidates), push.candidate_capacity)) {
        return r;
    }
    r.entry_index = write_buffer(push.candidates).Load(g * 4u);
    const uint2 entry = write_buffer(push.visible).Load2(r.entry_index * 8u);
    r.inst = instance_at(entry.x);
    r.look = look_of(r.inst);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + r.inst.mesh * k_mesh_bytes);
    r.cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & ~k_relief_refined);
    r.base = group_offset(mesh, r.cluster.group);
    r.valid = true;
    return r;
}

// Triangle t's corners in the pool, camera-relative, and which of its edges
// (0: a to b, 1: b to c, 2: c to a) are pinned (relief_edge_pinned).
struct ReliefCorners {
    float3 a;
    float3 b;
    float3 c;
    bool3 pinned;
};

ReliefCorners corners_of(ReliefCluster r, uint t) {
    ByteAddressBuffer pool = read_buffer(load_frame(push.frame, push.frame_offset).pool);
    const uint3 i = cluster_triangle(pool, r.base, r.cluster, t);
    ReliefCorners o;
    o.a = to_world(r.inst, cluster_position(pool, r.base, r.cluster, i.x));
    o.b = to_world(r.inst, cluster_position(pool, r.base, r.cluster, i.y));
    o.c = to_world(r.inst, cluster_position(pool, r.base, r.cluster, i.z));
    const uint3 w = uint3(pool.Load(cluster_vertex_at(r.base, r.cluster, i.x) + 28u),
                          pool.Load(cluster_vertex_at(r.base, r.cluster, i.y) + 28u),
                          pool.Load(cluster_vertex_at(r.base, r.cluster, i.z) + 28u));
    o.pinned = bool3(relief_edge_pinned(w.x, w.y), relief_edge_pinned(w.y, w.z), relief_edge_pinned(w.z, w.x));
    return o;
}

// Its edges' segments at `step` (relief.h's relief_segments, through relief_edge_segments;
// a pinned edge: 1).
uint3 segments_of(Frame f, ReliefCluster r, ReliefCorners t, uint step) {
    const float reach = abs(r.look.depth) * r.inst.max_scale;
    return uint3(t.pinned.x ? 1u : relief_edge_segments(f, t.a, t.b, reach, step, r.look.levels),
                 t.pinned.y ? 1u : relief_edge_segments(f, t.b, t.c, reach, step, r.look.levels),
                 t.pinned.z ? 1u : relief_edge_segments(f, t.c, t.a, reach, step, r.look.levels));
}

groupshared uint g_need[k_relief_steps];
groupshared uint g_cut[k_relief_steps];

[shader("compute")]
[numthreads(128, 1, 1)]
void cs_need(uint3 group : SV_GroupID, uint tid : SV_GroupIndex) {
    const ReliefCluster r = candidate(group);
    if (!r.valid) {
        return; // (whole group)
    }
    if (tid < k_relief_steps) {
        g_need[tid] = 0u;
        g_cut[tid] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid < r.cluster.triangle_count) {
        const Frame f = load_frame(push.frame, push.frame_offset);
        const ReliefCorners t = corners_of(r, tid);
        for (uint k = 0u; k < k_relief_steps; ++k) {
            const uint3 s = segments_of(f, r, t, k);
            const uint n = max(s.x, max(s.y, s.z));
            uint ignored;
            InterlockedAdd(g_need[k], n * n, ignored);
            if (n > 1u) InterlockedOr(g_cut[k], 1u, ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    // A cluster none of whose edges is cut is drawn plain: it takes nothing.
    if (tid < k_relief_steps && g_cut[tid] != 0u) {
        add_need(tid, g_need[tid]);
    }
}

groupshared uint g_first[129];
groupshared uint g_any;
groupshared uint g_triangle_base;
groupshared uint g_patch_base;
groupshared uint g_room;

[shader("compute")]
[numthreads(128, 1, 1)]
void cs_emit(uint3 group : SV_GroupID, uint tid : SV_GroupIndex) {
    const uint step = counter(k_slot_relief_step);
    const ReliefCluster r = candidate(group);
    if (!r.valid || step >= k_relief_no_step) {
        return; // (whole group)
    }
    if (tid == 0u) {
        g_any = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = min(r.cluster.triangle_count, 128u);
    uint3 s = uint3(1u, 1u, 1u);
    uint n = 0u;
    if (tid < count) {
        const Frame f = load_frame(push.frame, push.frame_offset);
        s = segments_of(f, r, corners_of(r, tid), step);
        n = max(s.x, max(s.y, s.z));
        if (n > 1u) {
            uint ignored;
            InterlockedOr(g_any, 1u, ignored);
        }
    }
    g_first[tid] = n * n;
    GroupMemoryBarrierWithGroupSync();
    if (g_any == 0u) {
        return; // (whole group) drawn plain
    }
    if (tid == 0u) {
        uint sum = 0u;
        for (uint i = 0u; i < 128u; ++i) {
            const uint own = g_first[i];
            g_first[i] = sum;
            sum += own;
        }
        g_first[128] = sum;
        // Room for its triangles and patches (a patch taken in vain is never named; triangle
        // slots taken in vain are written k_relief_unused below, drawn as nothing).
        const uint triangle_base = take(k_slot_relief_triangles, sum, push.capacity);
        const uint patch_base =
            triangle_base == k_relief_unused ? k_relief_unused : take(k_slot_relief_patches, count, push.capacity);
        const bool room = patch_base != k_relief_unused && triangle_base + sum <= push.capacity &&
                          patch_base + count <= push.capacity;
        g_triangle_base = triangle_base;
        g_patch_base = patch_base;
        g_room = room ? 1u : 0u;
        uint ignored;
        if (room) {
            const uint2 entry = write_buffer(push.visible).Load2(r.entry_index * 8u);
            write_buffer(push.visible).Store(r.entry_index * 8u + 4u, entry.y | k_relief_refined);
            counters().InterlockedAdd(k_slot_relief_clusters * 4u, 1u, ignored);
        } else {
            counters().InterlockedAdd(k_slot_relief_plain * 4u, 1u, ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (g_room == 0u) {
        // (whole group) drawn plain; the slots it took within the list say so.
        if (g_triangle_base < push.capacity) {
            const uint end = min(g_triangle_base + g_first[128], push.capacity);
            for (uint t = g_triangle_base + tid; t < end; t += 128u) {
                write_buffer(push.triangles).Store(t * 4u, k_relief_unused);
            }
        }
        return;
    }
    if (tid < count) {
        const uint word = (r.entry_index & 0x3FFFFFu) | (tid << 22);
        const uint cut = (s.x - 1u) | ((s.y - 1u) << 6) | ((s.z - 1u) << 12);
        write_buffer(push.patches).Store2((g_patch_base + tid) * 8u, uint2(word, cut));
    }
    // The refined triangles, a thread each in turn: which patch (the last
    // whose first is not past it) and which of its triangles.
    const uint total = g_first[128];
    RWByteAddressBuffer triangles = write_buffer(push.triangles);
    for (uint t = tid; t < total; t += 128u) {
        uint lo = 0u;
        uint hi = count; // g_first[lo] <= t < g_first[hi]
        while (hi - lo > 1u) {
            const uint mid = (lo + hi) / 2u;
            if (g_first[mid] <= t) lo = mid; else hi = mid;
        }
        triangles.Store((g_triangle_base + t) * 4u, ((g_patch_base + lo) << 12) | (t - g_first[lo]));
    }
}
