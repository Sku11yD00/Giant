// Draws chosen clusters into the visibility buffer: per pixel, which
// cluster (its index in the visible list, plus one; 0 is nothing) and which
// of its triangles. Materials are shaded afterwards (resolve.slang).
//
// The same geometry stages draw sun shadow pages (ps_shadow): seen from the
// sun, over one level's window of pages, into the page atlas.
//
// Mesh shader path: one group per cluster, a thread per vertex and per
// triangle. Fallback for GPUs without mesh shaders: a draw of 384 vertices
// per cluster (instance i is cluster base + i); unused triangles collapse
// to a point, which the rasterizer drops.
//
// Cut-out materials (leaves on cards) draw with their own entry points
// (ms_cut, vs_cut, ps_cut, ps_shadow_cut): the vertices carry uvs, and
// pixels where the base colour's alpha is under the material's cutoff are
// dropped. Opaque materials keep pixel shaders without discard (early depth).
#include "common.slang"
#include "relief.slang"

struct RasterPush {
    uint frame;
    uint frame_offset;
    uint instances;
    uint instance_offset;
    uint meshes;
    uint mesh_offset;
    uint visible;        // read descriptor of (instance, cluster) entries
    uint visible_offset;
    uint range;          // read descriptor of (first entry, count) to draw
    uint range_offset;
    // Shadow pages (ps_shadow) only.
    uint shadow_atlas;        // write descriptor: u32 depths, page after page of 128 x 128
    uint shadow_table;        // read descriptor of the level's page table
    uint shadow_table_offset; // its first entry
    int shadow_page_x;        // the level window's minimum page
    int shadow_page_y;
    // Which clusters draw, by their material's kind (bit k for kind k:
    // 0 opaque one-sided, 1 opaque two-sided, 2 cut-out one-sided, 3 cut-out
    // two-sided; gpu::Material flags in the frame's table); 0: all.
    uint kinds;
    uint materials;
    uint material_offset;
    uint material_count;
    uint local_size; // local light shadow tiles: their side (0: sun pages); the tile's first word is shadow_table_offset
    // Skin relief (vs_relief): patches, refined triangles, the counters holding this pass's first and
    // count (gpu::k_slot_relief_first), and the skin looks.
    uint relief_patches;
    uint relief_triangles;
    uint relief_counters;
    uint skin_looks;
    uint skin_looks_offset;
    uint skin_look_count;
};
ConstantBuffer<RasterPush> push : register(b0);

static const uint k_material_bytes = 64; // gpu::Material; textures at +32, flags at +48, cutoff at +56
static const uint k_material_two_sided = 2u;
static const uint k_material_cut_out = 4u;
static const uint k_material_glass = 64u; // gpu::k_material_glass: kind 4, its own pass (never the solid world's or a shadow's)
static const uint k_material_hair_cards = 32u;   // gpu::k_material_hair_cards
static const uint k_material_no_shadow = 1u << 17; // gpu::k_material_no_shadow: left out of shadow passes
static const uint k_kinds_shadow = 1u << 8;        // gpu::k_kinds_shadow: push.kinds of a shadow's pass

uint material_at(Instance inst) {
    return push.material_offset + min(inst.material, push.material_count) * k_material_bytes;
}

// Whether this pass draws an instance's clusters (push.kinds).
bool drawn_kind(Instance inst) {
    if (push.kinds == 0u) {
        return true;
    }
    const uint flags = read_buffer(push.materials).Load(material_at(inst) + 48);
    if ((push.kinds & k_kinds_shadow) != 0u && (flags & k_material_no_shadow) != 0u) {
        return false;
    }
    const uint kind = (flags & k_material_glass) != 0u
                          ? 4u
                          : ((flags & k_material_two_sided) != 0u ? 1u : 0u) + ((flags & k_material_cut_out) != 0u ? 2u : 0u);
    return ((push.kinds >> kind) & 1u) != 0u;
}

// A cut-out material's base colour (read descriptor) and alpha cutoff. For
// hair cards (k_cut_see_through: their shadows let light through,
// ps_shadow_cut) the cutoff's top bit is set and its lowest four hold a
// turn of the shadow's dither for the triangle (from its place in its
// mesh, the mesh and the material, which stay the same from frame to
// frame; four mantissa bits
// move a cutoff by under a millionth).
static const uint k_cut_see_through = 0x80000000u;
static const uint k_cut_turn = 15u;

uint2 cut_out_of(Instance inst, Cluster cluster, uint triangle) {
    const uint at = material_at(inst);
    ByteAddressBuffer materials = read_buffer(push.materials);
    const uint flags = materials.Load(at + 48);
    const uint cutoff = materials.Load(at + 56) & ~k_cut_see_through;
    if ((flags & k_material_hair_cards) == 0u) {
        return uint2(materials.Load(at + 32), cutoff);
    }
    uint h = (cluster.triangle_offset / 4u + triangle) * 0x9E3779B1u ^ cluster.group * 0x85EBCA77u ^
             (inst.mesh * 0xC2B2AE3Du + inst.material * 0x27D4EB2Fu);
    h ^= h >> 15u;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12u;
    return uint2(materials.Load(at + 32), (cutoff & ~k_cut_turn) | k_cut_see_through | (h >> 28u));
}

float cutoff_of(uint2 cut) {
    return asfloat((cut.y & k_cut_see_through) != 0u ? cut.y & ~(k_cut_see_through | k_cut_turn) : cut.y);
}

struct Drawn {
    Instance inst;
    MeshEntry mesh;
    Cluster cluster;
    uint base;  // its group's geometry in the pool
    uint entry; // into the visible list
    bool valid; // false past the end of the pass's range
};

// The id-th cluster of this pass, for mesh shaders.
// Branch-free: groups past the end (the last row of a 2D dispatch) load the
// last cluster and draw nothing. Mesh shaders need this: DXIL allows one
// SetMeshOutputCounts call, and the optimizer would copy it into both arms
// of a branch on validity.
Drawn drawn_cluster_flat(uint id) {
    Drawn d = {};
    const uint2 range = read_buffer(push.range).Load2(push.range_offset);
    d.valid = id < range.y;
    d.entry = range.x + min(id, max(range.y, 1u) - 1);
    const uint2 e = read_buffer(push.visible).Load2(push.visible_offset + d.entry * 8);
    d.inst = load_instance(read_buffer(push.instances), push.instance_offset + e.x * k_instance_bytes);
    d.mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + d.inst.mesh * k_mesh_bytes);
    d.cluster = load_cluster(read_buffer_nonuniform(d.mesh.clusters), e.y & ~k_relief_refined);
    d.base = group_offset(d.mesh, d.cluster.group);
    // Never not resident (culling checks it); combined without a branch. An entry drawn as
    // skin relief is not drawn plain (vs_relief draws it).
    d.valid = (uint(d.valid) & uint(d.base != k_not_resident) & uint(drawn_kind(d.inst)) &
               uint((e.y & k_relief_refined) == 0u)) != 0;
    return d;
}

// The id-th cluster of this pass.
Drawn drawn_cluster(uint id) {
    Drawn d = {};
    const uint2 range = read_buffer(push.range).Load2(push.range_offset);
    d.entry = range.x + id;
    d.valid = id < range.y;
    if (!d.valid) {
        return d;
    }
    const uint2 e = read_buffer(push.visible).Load2(push.visible_offset + d.entry * 8);
    d.inst = load_instance(read_buffer(push.instances), push.instance_offset + e.x * k_instance_bytes);
    d.mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + d.inst.mesh * k_mesh_bytes);
    d.cluster = load_cluster(read_buffer_nonuniform(d.mesh.clusters), e.y & ~k_relief_refined);
    d.base = group_offset(d.mesh, d.cluster.group);
    // (Resident: culling checks it. Drawn as skin relief: by vs_relief instead.)
    d.valid = d.base != k_not_resident && drawn_kind(d.inst) && (e.y & k_relief_refined) == 0u;
    return d;
}

// Where a vertex is drawn: swayed by the wind (resolve.slang moves it the
// same way, so the triangle it finds is the one drawn), and grown across
// the screen so that nothing is thinner than a pixel (common.slang's
// grown). Only x and y move, by what the grown point's would be: the depth
// and w stay the vertex's own, so a grown thing is no nearer the eye, and
// a flat face's every point moves by its own depth's half pixel however
// large the face and wherever its corners are (the move is linear in the
// place: clipping and interpolation are exact, also across the eye's
// plane), so a floor does not rise under what stands on it. (In a shadow
// map a face the sun grazes is in effect a little nearer the sun for
// having slid across it: architecture.md, "Growing".)
//
// A mesh point's place and its clip position are `precise` (world_at,
// clip_at), shared with vs_relief: a refined triangle's corner (and a point
// of an edge cut once) is the plain vertex's own position, so it lands on
// the same bits as the plain triangle beside it (skinned meshes neither sway
// nor grow, and adding their zero offsets changes no bit).
float3 world_at(Instance inst, float3 p) {
    precise const float3 r = to_world(inst, p);
    return r;
}
float4 clip_at(Frame f, float3 world) {
    precise const float4 r = transform(f.view_proj[0], f.view_proj[1], f.view_proj[2], f.view_proj[3], float4(world, 1.0));
    return r;
}
// (k_laid_most, common.slang: of the way to the eye a laid instance's depth is brought.)
float4 clip_position(Frame f, Drawn d, Swayer w, uint local_vertex) {
    const float3 p = world_at(d.inst, cluster_position(read_buffer(f.pool), d.base, d.cluster, local_vertex));
    const float3 swayed = p + wind_offset(f, w, p);
    const float4 clip = clip_at(f, swayed);
    const float3 out_by = grown(d.inst, cluster_grow(read_buffer(f.pool), d.base, d.cluster, local_vertex),
                                grow_by(f, depth_ahead(f, swayed)));
    const float4 moved = clip_at(f, swayed + out_by);
    // Laid on the ground (a road): the depth, at each of its pixels, of itself a few pixels
    // higher (f.grow.w metres for each metre ahead; none in a shadow's frame), where it is drawn
    // unmoved. The ground's far triangles are within a pixel or so of the true ground: without
    // this, past where the road's few centimetres over it are a pixel, they show through. A
    // surface `up` metres higher is met by the eye's ray the share up / (the eye's height over
    // it) sooner, so the depth is as of the vertex slid that share of the way to the eye (clip z
    // is the same for every point, the near plane's: math.cpp's projection; only the depth it is
    // divided by is less). At most k_laid_most: seen along its own plane a road is not brought
    // to the eye.
    float depth = clip.z;
    if (d.inst.laid && f.grow.w > 0.0) {
        const float ahead = max(depth_ahead(f, swayed), 0.0);
        const float over = abs(f.ray_y.w - swayed.y);
        const float share = min(f.grow.w * ahead / max(over, 1.0e-3), k_laid_most);
        depth = clip.z / (1.0 - share);
    }
    return float4(moved.xy, depth, clip.w);
}

// A lamp's shadow face (local_size set): whether the cluster is inside the
// face. A light's faces share one culling (the box round its reach), so
// each face drops here what lies in the others (sun pages: culled per
// level already, always). (No skin relief reach here, unlike culling's
// relief_reach: shadow faces draw the plain triangles.)
// Branch-free (as drawn_cluster_flat: a known 0 count could have the
// compiler copy SetMeshOutputCounts into two arms).
uint in_face(Frame f, Drawn d) {
    const float3 centre = to_world(d.inst, d.cluster.bounds.xyz);
    const float radius = d.cluster.bounds.w * d.inst.max_scale + wind_reach(f, swayer_of(f, d.inst, d.mesh));
    float worst = 1.0e30;
    [unroll] for (uint p = 0; p < 5; ++p) {
        worst = min(worst, dot(f.planes[p].xyz, centre) + f.planes[p].w + radius);
    }
    return uint(push.local_size == 0u) | uint(worst >= 0.0);
}

struct MsVertex {
    float4 position : SV_Position;
};
struct MsPrimitive {
    uint2 vis : VIS_ID;
};
struct MsCutVertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};
struct MsCutPrimitive {
    uint2 vis : VIS_ID;
    uint2 cut : CUT_OUT; // base colour descriptor, asuint(cutoff)
};

[shader("mesh")]
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
void ms_main(uint tid : SV_GroupThreadID, uint3 gid : SV_GroupID,
             OutputVertices<MsVertex, 128> verts, OutputIndices<uint3, 128> tris,
             OutputPrimitives<MsPrimitive, 128> prims) {
    const Drawn d = drawn_cluster_flat(gid.y * 65535 + gid.x);
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint drawn = uint(d.valid) & in_face(f, d);
    const uint vertex_count = d.cluster.vertex_count * drawn;
    const uint triangle_count = d.cluster.triangle_count * drawn;
    SetMeshOutputCounts(vertex_count, triangle_count);
    if (tid < vertex_count) {
        MsVertex v;
        v.position = clip_position(f, d, swayer_of(f, d.inst, d.mesh), tid);
        verts[tid] = v;
    }
    if (tid < triangle_count) {
        tris[tid] = cluster_triangle(read_buffer(f.pool), d.base, d.cluster, tid);
        MsPrimitive p;
        p.vis = uint2(d.entry + 1, tid);
        prims[tid] = p;
    }
}

// The mesh shader for cut-out materials: the same, with uvs.
[shader("mesh")]
[numthreads(128, 1, 1)]
[outputtopology("triangle")]
void ms_cut(uint tid : SV_GroupThreadID, uint3 gid : SV_GroupID,
            OutputVertices<MsCutVertex, 128> verts, OutputIndices<uint3, 128> tris,
            OutputPrimitives<MsCutPrimitive, 128> prims) {
    const Drawn d = drawn_cluster_flat(gid.y * 65535 + gid.x);
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint drawn = uint(d.valid) & in_face(f, d);
    const uint vertex_count = d.cluster.vertex_count * drawn;
    const uint triangle_count = d.cluster.triangle_count * drawn;
    SetMeshOutputCounts(vertex_count, triangle_count);
    if (tid < vertex_count) {
        MsCutVertex v;
        v.position = clip_position(f, d, swayer_of(f, d.inst, d.mesh), tid);
        v.uv = cluster_uv(read_buffer(f.pool), d.base, d.cluster, tid);
        verts[tid] = v;
    }
    if (tid < triangle_count) {
        tris[tid] = cluster_triangle(read_buffer(f.pool), d.base, d.cluster, tid);
        MsCutPrimitive p;
        p.vis = uint2(d.entry + 1, tid);
        p.cut = cut_out_of(d.inst, d.cluster, tid);
        prims[tid] = p;
    }
}

struct VsOut {
    float4 position : SV_Position;
    nointerpolation uint2 vis : VIS_ID;
};
struct VsCutOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation uint2 vis : VIS_ID;
    nointerpolation uint2 cut : CUT_OUT;
};

[shader("vertex")]
VsOut vs_main(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID) {
    VsOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    o.vis = uint2(0, 0);
    const Drawn d = drawn_cluster(instance_id);
    const uint triangle = vertex_id / 3;
    if (!d.valid || triangle >= d.cluster.triangle_count) {
        return o; // all three corners at one point: nothing drawn
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint3 corners = cluster_triangle(read_buffer(f.pool), d.base, d.cluster, triangle);
    const uint corner = vertex_id % 3;
    const uint local = corner == 0 ? corners.x : corner == 1 ? corners.y : corners.z;
    o.position = clip_position(f, d, swayer_of(f, d.inst, d.mesh), local);
    o.vis = uint2(d.entry + 1, triangle);
    return o;
}

// Skin relief's refined triangles (relief.slang), this pass's: three
// vertices each, worked out from the patch's corners. Skinned meshes never
// sway nor grow. The visibility buffer holds the plain entry and the
// refined triangle (k_relief_refined and its index).
[shader("vertex")]
VsOut vs_relief(uint vertex_id : SV_VertexID) {
    VsOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    o.vis = uint2(0, 0);
    const uint2 drawn = read_buffer(push.relief_counters).Load2(77u * 4u); // gpu::k_slot_relief_first
    const uint nth = vertex_id / 3u;
    if (nth >= drawn.y) {
        return o;
    }
    const uint index = drawn.x + nth;
    const ReliefTriangle rt = relief_triangle(push.relief_patches, push.relief_triangles, index);
    if (!rt.valid) {
        return o;
    }
    const uint2 e = read_buffer(push.visible).Load2(push.visible_offset + rt.entry * 8u);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + e.x * k_instance_bytes);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), e.y & ~k_relief_refined);
    const uint base = group_offset(mesh, cluster.group);
    const Frame f = load_frame(push.frame, push.frame_offset);
    ByteAddressBuffer pool = read_buffer(f.pool);
    const uint3 corners = cluster_triangle(pool, base, cluster, rt.triangle);
    const ReliefLook look = relief_look(read_buffer(push.materials), material_at(inst), push.skin_looks,
                                        push.skin_looks_offset, push.skin_look_count);
    float3 at;
    const ReliefVertex v = relief_point(relief_corner(pool, base, cluster, corners.x), relief_corner(pool, base, cluster, corners.y),
                                        relief_corner(pool, base, cluster, corners.z), rt.segments, rt.n,
                                        relief_grid_point(rt.n, rt.local, vertex_id % 3u), look, at);
    // (Through clip_position's own world_at and clip_at: a corner lands where the plain vertex does.)
    o.position = clip_at(f, world_at(inst, v.p));
    o.vis = uint2(rt.entry + 1u, k_relief_refined | index);
    return o;
}

// The vertex shader for cut-out materials: the same, with uvs.
[shader("vertex")]
VsCutOut vs_cut(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID) {
    VsCutOut o;
    o.position = float4(0.0, 0.0, 0.0, 1.0);
    o.uv = float2(0.0, 0.0);
    o.vis = uint2(0, 0);
    o.cut = uint2(0xFFFFFFFFu, 0u);
    const Drawn d = drawn_cluster(instance_id);
    const uint triangle = vertex_id / 3;
    if (!d.valid || triangle >= d.cluster.triangle_count) {
        return o; // all three corners at one point: nothing drawn
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint3 corners = cluster_triangle(read_buffer(f.pool), d.base, d.cluster, triangle);
    const uint corner = vertex_id % 3;
    const uint local = corner == 0 ? corners.x : corner == 1 ? corners.y : corners.z;
    o.position = clip_position(f, d, swayer_of(f, d.inst, d.mesh), local);
    o.uv = cluster_uv(read_buffer(f.pool), d.base, d.cluster, local);
    o.vis = uint2(d.entry + 1, triangle);
    o.cut = cut_out_of(d.inst, d.cluster, triangle);
    return o;
}

struct PsIn {
    float4 position : SV_Position;
    nointerpolation uint2 vis : VIS_ID;
};
struct PsCutIn {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation uint2 vis : VIS_ID;
    nointerpolation uint2 cut : CUT_OUT;
};

[shader("pixel")]
uint2 ps_main(PsIn i) : SV_Target {
    return i.vis;
}

// A cut-out's alpha at `uv` over the pixel's footprint, but where its texels are wider than a
// pixel through a cubic B-spline of its largest level (four reads; fully from two pixels a texel,
// bilinear down to one), so the cut's edge up close curves smoothly in place of bilinear
// filtering's straight steps (a grown character's eyelashes cut into blocky leaves at their
// roots; the owner's PC, 2026-12-19).
float cut_alpha(Texture2D<float4> map, float2 uv, float2 dx, float2 dy) {
    const SamplerState aniso = get_sampler(k_sampler_anisotropic_wrap);
    uint w;
    uint h;
    map.GetDimensions(w, h);
    const float2 size = float2(max(w, 1u), max(h, 1u));
    const float texels = max(length(dx * size), length(dy * size));
    const float smooth = saturate(2.0 * (1.0 - texels));
    float alpha = 0.0;
    if (smooth < 1.0) {
        alpha = map.SampleGrad(aniso, uv, dx, dy).a;
    }
    if (smooth > 0.0) {
        const SamplerState wrap = get_sampler(k_sampler_linear_wrap);
        const float2 p = uv * size - 0.5;
        const float2 i = floor(p);
        const float2 f = p - i;
        const float2 f2 = f * f;
        const float2 f3 = f2 * f;
        const float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
        const float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
        const float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
        const float2 w3 = f3 / 6.0;
        const float2 g0 = w0 + w1;
        const float2 g1 = w2 + w3;
        const float2 a = (i - 0.5 + w1 / g0) / size;
        const float2 b = (i + 1.5 + w3 / g1) / size;
        const float cubic = g0.y * (g0.x * map.SampleLevel(wrap, float2(a.x, a.y), 0.0).a + g1.x * map.SampleLevel(wrap, float2(b.x, a.y), 0.0).a) +
                            g1.y * (g0.x * map.SampleLevel(wrap, float2(a.x, b.y), 0.0).a + g1.x * map.SampleLevel(wrap, float2(b.x, b.y), 0.0).a);
        alpha = lerp(alpha, cubic, smooth);
    }
    return alpha;
}

// Whether a cut-out pixel is cut away: its base colour's alpha under the
// cutoff (no texture: kept).
bool cut_away(PsCutIn i) {
    if (i.cut.x == 0xFFFFFFFFu) {
        return false;
    }
    const float alpha = cut_alpha(read_texture_nonuniform(i.cut.x), i.uv, ddx(i.uv), ddy(i.uv));
    return alpha < cutoff_of(i.cut);
}

[shader("pixel")]
uint2 ps_cut(PsCutIn i) : SV_Target {
    if (cut_away(i)) {
        discard;
    }
    return i.vis;
}

// Cut-out materials drawn with four or eight samples a pixel (multisampling): how
// many of the pixel's samples the cut-out keeps, from how far its alpha is
// over the cutoff against how fast it changes across the pixel, so a leaf's
// edge inside its card is as smooth as the card's own edge (cut whole
// pixels at a time, it would crawl as the card moves). Which samples are
// kept for a count goes by the triangle's place in its cluster (the same
// from frame to frame, which its place in the frame's visible list is
// not), so two cards one behind the other mostly do not keep the same ones
// and hide each other wholly. The alpha is read inside the card: a pixel whose middle the
// card does not cover is drawn for the samples it does, and the uv at its
// middle would be past the card's edge (in an atlas, in the next leaf).
uint2 cut_samples<let N : uint>(PsCutIn i, uint covered, out uint coverage) {
    coverage = (1u << N) - 1u;
    if (i.cut.x != 0xFFFFFFFFu) {
        const uint n = N; // 4 or 8
        // The middle of the samples the card covers, from the pixel's
        // middle, and the uv there (uv is linear across the screen as far
        // as a pixel goes).
        float2 middle = float2(0.0, 0.0);
        float samples = 0.0;
        [unroll] for (uint s = 0; s < N; ++s) {
            if ((covered & (1u << s)) != 0u) {
                middle += GetRenderTargetSamplePosition(int(s));
                samples += 1.0;
            }
        }
        middle /= max(samples, 1.0);
        const float2 inside = i.uv + ddx(i.uv) * middle.x + ddy(i.uv) * middle.y;
        const float alpha = cut_alpha(read_texture_nonuniform(i.cut.x), inside, ddx(i.uv), ddy(i.uv));
        const float kept = saturate((alpha - cutoff_of(i.cut)) / max(fwidth(alpha), 1.0e-4) + 0.5);
        const uint count = uint(round(kept * float(n)));
        if (count == 0u) {
            discard;
        }
        const uint hash = i.vis.y * 5u + (i.vis.y >> 2u);
        if (n == 4u) {
            // 1: one sample; 2: two opposite ones; 3: all but one; 4: all.
            const uint turn = hash & 3u;
            coverage = count == 1u ? 1u << turn : count == 2u ? ((turn & 1u) != 0u ? 0x6u : 0x9u)
                     : count == 3u ? 0xFu ^ (1u << turn) : 0xFu;
        } else {
            // Eight: so many in a row of an order in which neighbours lie
            // far apart in the pixel (0, 1, 2, 5, 3, 6, 7, 4), from the
            // triangle's place on.
            uint mask = 0u;
            [unroll] for (uint k = 0; k < 8; ++k) {
                if (k < count) {
                    mask |= 1u << ((0x47635210u >> (4u * ((hash + k) & 7u))) & 0xFu);
                }
            }
            coverage = mask;
        }
    }
    return i.vis;
}

[shader("pixel")]
uint2 ps_cut_samples(PsCutIn i, in uint covered : SV_Coverage, out uint coverage : SV_Coverage) : SV_Target {
    return cut_samples<4>(i, covered, coverage);
}

[shader("pixel")]
uint2 ps_cut_samples8(PsCutIn i, in uint covered : SV_Coverage, out uint coverage : SV_Coverage) : SV_Target {
    return cut_samples<8>(i, covered, coverage);
}

// Sun shadow pages: the pass covers one level's window (16 x 16 pages of
// 128 x 128 texels; no targets). Each texel keeps the depth nearest the sun
// (larger is nearer), in the physical page its virtual page has, if that
// page is drawn this frame; the others keep what they hold.
static const uint k_shadow_page_texels = 128;
static const uint k_shadow_no_page = 0xFFFFFFFFu;
static const uint k_shadow_draw_bit = 1u << 29;

int shadow_wrap(int v) {
    const int m = v % 16;
    return m < 0 ? m + 16 : m;
}

void shadow_texel(float4 position) {
    const uint2 texel = uint2(position.xy);
    if (push.local_size != 0u) {
        // A local light's tile: the pass covers it alone.
        if (texel.x >= push.local_size || texel.y >= push.local_size) {
            return;
        }
        uint kept;
        write_buffer(push.shadow_atlas)
            .InterlockedMax((push.shadow_table_offset + texel.y * push.local_size + texel.x) * 4,
                            asuint(saturate(position.z)), kept);
        return;
    }
    const int2 page = int2(push.shadow_page_x, push.shadow_page_y) + int2(texel / k_shadow_page_texels);
    const uint slot = uint(shadow_wrap(page.x) + 16 * shadow_wrap(page.y));
    const uint entry = read_buffer(push.shadow_table).Load(push.shadow_table_offset + slot * 4);
    if (entry == k_shadow_no_page || (entry & k_shadow_draw_bit) == 0u) {
        return;
    }
    const uint2 local = texel % k_shadow_page_texels;
    const uint index = (entry & 0xFFFFu) * (k_shadow_page_texels * k_shadow_page_texels) +
                       local.y * k_shadow_page_texels + local.x;
    uint ignored;
    write_buffer(push.shadow_atlas).InterlockedMax(index * 4, asuint(saturate(position.z)), ignored);
}

[shader("pixel")]
void ps_shadow(PsIn i) {
    if (i.vis.x == 0u) {
        return; // never (drawn triangles carry their entry plus one); keeps the input linked
    }
    shadow_texel(i.position);
}

// Hair cards' shadows let light through by how much of the card the sun's
// texel covers (its alpha, filtered over the texel's footprint), not by
// the cut: seen from the sun, a texel spans many strands, the filtered
// alpha of a clump is over the cutoff, and its shadow was as solid as a
// wall (a grown character's hair hid the light through her ears; the
// owner's PC, 2026-12-24). A texel casts where the coverage is over its
// threshold in a 3 x 3 ordered dither (nine levels): the shadow filters,
// three texels wide and more (shadow_filter's 1 - f, 1, 1, f a side, the
// tents), average a pattern of three texels exactly wherever they sit, so
// the share shows smooth, also in the sharp filter near what casts. The
// dither is fixed to the sun's texels (counted from the window's place,
// so it does not crawl as the window moves by pages of 128, not a
// multiple of three) and its thresholds are turned by a sixteenth a step
// for each triangle, mesh and material (cut_out_of): two cards one behind
// the other then share about as many texels as chance would have them
// (a turned position would pick the same or the opposite texels).
static const float k_hair_card_shadow_dither[9] = {
    0.5 / 9.0, 5.5 / 9.0, 2.5 / 9.0, 7.5 / 9.0, 4.5 / 9.0, 1.5 / 9.0, 3.5 / 9.0, 8.5 / 9.0, 6.5 / 9.0,
};

// Whether a hair card's pixel casts (see above).
bool hair_card_casts(PsCutIn i) {
    if (i.cut.x == 0xFFFFFFFFu) {
        return true;
    }
    const float coverage = saturate(cut_alpha(read_texture_nonuniform(i.cut.x), i.uv, ddx(i.uv), ddy(i.uv)));
    int2 texel = int2(i.position.xy);
    if (push.local_size == 0u) {
        texel += int2(push.shadow_page_x, push.shadow_page_y) * int(k_shadow_page_texels);
    }
    const int2 at = ((texel % 3) + 3) % 3;
    const float turn = (float(i.cut.y & k_cut_turn) + 0.5) / 16.0;
    return coverage > frac(k_hair_card_shadow_dither[at.y * 3 + at.x] + turn);
}

// Cut-out materials' shadows: only where they are not cut away (hair
// cards: by their coverage, hair_card_casts).
[shader("pixel")]
void ps_shadow_cut(PsCutIn i) {
    if (i.vis.x == 0u) {
        return;
    }
    if ((i.cut.y & k_cut_see_through) != 0u ? !hair_card_casts(i) : cut_away(i)) {
        return;
    }
    shadow_texel(i.position);
}
