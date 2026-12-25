// Multisampling's sorting pass (RenderSettings::multisampling): the
// visibility buffer and depth are drawn with four or eight samples a pixel
// (RenderSettings::multisampling_samples), and this finds, per pixel, the
// surfaces its samples see.
//
// Samples are of one surface when they show the same triangle, or the same
// instance at depths that run on from one another (a mesh's inner triangle
// edges: shading them apart would cost every pixel of a dense mesh, for
// colours that hardly differ). "Run on": a sample's depth is where the
// other's would be, carried over by that one's slope across the screen
// (its change to the neighbouring pixels: depth is linear across the screen
// on a flat face, so ground seen at a low angle, whose depth changes a lot
// inside one pixel, is still one surface). Where a neighbour shows
// something else the slope is no use and the samples are taken apart: more
// shading there, never a wrong picture. The surface with the most samples is the
// pixel's own: its triangle and depth go to the one-sample visibility
// buffer and depth that every later pass reads, so the rest of the frame is
// as it was. The other surfaces (at most three; the ones with the most
// samples first, as many as RenderSettings::multisampling_surfaces allows)
// are listed in `groups` for resolve.slang, which shades each once more and
// mixes them as their samples stand to each other: an edge is as smooth as
// the samples make it, and a pixel inside a surface is shaded once, as
// before.
//
// `groups`, a word a pixel (sample_groups.slang reads it): 0 where every
// sample sees one surface. Else bits 0 to 3 the pixel's own surface's
// samples (1 to 7), then six bits for each other surface listed, from bit
// 4 (low three: one of its samples; high three: how many it has, 0 ends
// the list).
#include "common.slang"
#include "sample_groups.slang"

struct SamplesPush {
    uint vis;            // read: the visibility buffer, four or eight samples (rg32_uint)
    uint depth;          // read: its depth, as many
    uint visible;        // read: the visible list ((instance, cluster) entries)
    uint visible_offset;
    uint surfaces;       // of a pixel that are listed to be shaded, its own with them (2 to 4)
    uint instances;      // read: the instance buffer and the materials, to tell a leaf's or a hair card's samples
    uint instance_offset;
    uint materials;
    uint material_offset;
    uint material_count;
    uint layered;        // what is told (0 where the buffers are not there): k_layered_leaves, k_layered_hair
};
ConstantBuffer<SamplesPush> push : register(b0);

// Depths (reverse-Z: near over the distance) this near where the slope puts
// them, as a share of the nearer's, run on: half a percent of the distance.
static const float k_same_surface = 0.005;
// Leaves (a two-sided material with `canopy`): each a triangle or four of its own, so the rule
// above makes every leaf a surface and a crown's every pixel an edge of three, shaded three times
// over. So samples of one such instance this near in depth to its first, as a share of the
// distance, are one surface (leaves by each other, lit alike; shown by the triangle most of them
// see, at that triangle's depth), and a pixel whose own surface is a leaf lists one other at most:
// the leaf's edge against the sky, a trunk or the next crown is as smooth as before, and what is
// lost, a third leaf's part of a pixel, did not show (the owner's machine, 2026-12-08: the same
// edges and shimmer, 3.4 ms less shading under a wood at 4K). A pixel whose own surface is no
// leaf (the sky or a branch with leaves across it) lists one leaf among its others at most, the
// one with the most samples: the rest of what it holds (a wall's edge, a wire, the sky) is listed
// as anywhere, and the leaves left out are lit much as the one shaded.
//
// Hair on cards (a material with a hair card look) is told the same way, and for the same reason:
// a hairstyle is layer on layer of cut-out cards a few millimetres apart (centimetres on a giant,
// whose layers lie as far apart against her head as a person's against theirs), so where the
// cut-out keeps part of a pixel the card behind shows through and nearly every pixel of the hair
// was an edge of three hair surfaces, each shaded in full (sun shadow, strand highlights, lamps):
// three shadings a pixel over most of it (the owner's machine, 2026-12-13: 12 ms of shading at
// 4K with a giant's hair over half the screen). The layers of one hairstyle are lit
// alike (one look, the same light a few centimetres apart), so they are one surface, as leaves
// are: the cut-out still smooths the hair's edge against what it is not (a face, a shoulder, the
// sky), and the edges of strands over strands are as sharp as the cut-out, which the hair cards'
// docs always meant (architecture.md, "Hair on cards"). RenderSettings::multisampling_hair_layers
// turns it off, to compare.
static const float k_leaf_depth = 0.02;
// GPU foliage's blades (a two-sided material the renderer marks gpu::k_material_blades: grass,
// ferns, the clumps foliage.slang grows): leaves too, and more so: a field's clumps overlap, so
// samples of any two blades of one material this near in depth (k_blade_depth: clumps a few
// tenths of a metre apart, seen from a few metres) are one surface, whatever instance each is of
// (one clump of grass lit as the next; a flower among grass stays its own). Without it every pixel of a field was an edge of three
// blades, shaded three times over (the owner's machine, 2026-12-13, 4K: grass cost 5 to 10 ms
// of shading). Their edge against the ground, a stone or the sky is as smooth as before.
static const uint k_material_blades = 0x10000u; // gpu::k_material_blades
static const float k_blade_depth = 0.06;
static const uint k_material_bytes = 64; // gpu::Material; flags at +48, canopy at +60
static const uint k_material_two_sided = 2u;
static const uint k_material_hair_cards = 32u; // gpu::k_material_hair_cards
static const uint k_layered_leaves = 1u;       // gpu::k_layered_leaves
static const uint k_layered_hair = 2u;         // gpu::k_layered_hair

[shader("vertex")]
float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

struct Sorted {
    uint2 vis : SV_Target0;
    uint groups : SV_Target1;
    float depth : SV_Depth;
};

// For N samples a pixel (a pass of its own for each count: the one for four
// does four samples' work, not eight's with half left out).
Sorted sorted<let N : uint>(int2 pixel) {
    Texture2DMS<uint2> vis = read_texture_ms_uint2(push.vis);
    Texture2DMS<float> depth = read_texture_ms_float(push.depth);
    const uint n = N;
    uint2 v[N];
    float z[N];
    float2 slope[N]; // each sample's depth's change a pixel right and down
    float2 place[N]; // and where in the pixel it is, from the middle
    bool one = true;
    float sum_all = 0.0;
    [unroll] for (uint i = 0; i < N; ++i) {
        v[i] = vis.Load(pixel, int(i));
        z[i] = depth.Load(pixel, int(i));
        slope[i] = float2(ddx(z[i]), ddy(z[i]));
        place[i] = depth.GetSamplePosition(int(i));
        one = one && all(v[i] == v[0]);
        sum_all += z[i];
    }
    Sorted o;
    if (one) {
        // One triangle (or nothing) over the whole pixel. Depth is linear
        // across the screen and the samples lie evenly round the middle:
        // their mean is the middle's.
        o.vis = v[0];
        o.groups = 0u;
        o.depth = sum_all / float(n);
        return o;
    }
    // Each sample's instance (nothing drawn: none).
    uint instance[N];
    bool leafy[N]; // in layers: a leaf's (a two-sided material with `canopy`), a blade's or a hair card's
    bool blade[N]; // a blade's (k_material_blades)
    uint blade_material[N];
    [unroll] for (uint i = 0; i < N; ++i) {
        blade_material[i] = 0u;
        instance[i] = 0xFFFFFFFFu;
        leafy[i] = false;
        blade[i] = false;
        if (v[i].x != 0u) {
            instance[i] = read_buffer(push.visible).Load(push.visible_offset + (v[i].x - 1u) * 8u);
            if (push.layered != 0u) {
                const uint material = read_buffer(push.instances).Load(push.instance_offset + instance[i] * k_instance_bytes + 52u) & k_material_index_mask;
                const uint look = read_buffer(push.materials).Load(push.material_offset + min(material, push.material_count) * k_material_bytes + 48u);
                const float canopy = asfloat(read_buffer(push.materials).Load(push.material_offset + min(material, push.material_count) * k_material_bytes + 60u));
                blade[i] = (push.layered & k_layered_leaves) != 0u && (look & k_material_blades) != 0u;
                blade_material[i] = material;
                leafy[i] = blade[i] || ((push.layered & k_layered_leaves) != 0u && canopy > 0.0 && (look & k_material_two_sided) != 0u) ||
                           ((push.layered & k_layered_hair) != 0u && (look & k_material_hair_cards) != 0u);
            }
        }
    }
    // Each sample joins the first earlier surface it is of (told by that
    // surface's first sample), or starts one.
    uint leader[N];
    uint count[N];
    [unroll] for (uint i = 0; i < N; ++i) {
        leader[i] = i;
        count[i] = 0u;
        [unroll] for (uint j = 0; j < i; ++j) {
            if (leader[i] == i && leader[j] == j) {
                bool same = all(v[i] == v[j]);
                if (!same && instance[i] == instance[j] && v[i].x != 0u) {
                    const float carried = z[j] + dot(slope[j], place[i] - place[j]);
                    same = abs(z[i] - carried) <= k_same_surface * max(z[i], z[j]);
                    if (!same && leafy[i] && leafy[j]) {
                        same = abs(z[i] - z[j]) <= (blade[i] && blade[j] ? k_blade_depth : k_leaf_depth) * max(z[i], z[j]);
                    }
                } else if (!same && blade[i] && blade[j] && blade_material[i] == blade_material[j]) {
                    same = abs(z[i] - z[j]) <= k_blade_depth * max(z[i], z[j]);
                }
                if (same) {
                    leader[i] = j;
                }
            }
        }
    }
    [unroll] for (uint i = 0; i < N; ++i) {
        [unroll] for (uint j = 0; j < N; ++j) {
            count[j] += leader[i] == j ? 1u : 0u;
        }
    }
    // The pixel's own: the surface with the most samples (the earliest of equals).
    uint own = 0u;
    [unroll] for (uint i = 1; i < N; ++i) {
        own = count[i] > count[own] ? i : own;
    }
    // Shown by the triangle most of its samples see (the earliest of
    // equals), at the mean of its samples' depths.
    uint shown = own;
    uint most = 0u;
    float sum = 0.0;
    [unroll] for (uint i = 0; i < N; ++i) {
        if (leader[i] == own) {
            sum += z[i];
            uint alike = 0u;
            [unroll] for (uint j = 0; j < N; ++j) {
                alike += leader[j] == own && all(v[j] == v[i]) ? 1u : 0u;
            }
            if (alike > most) {
                most = alike;
                shown = i;
            }
        }
    }
    o.vis = v[shown];
    o.depth = sum / float(count[own]);
    if (leafy[own]) {
        // Leaves merged across a gap: the shown leaf's own depth (the mean would lie between
        // leaves, where nothing is, for the passes that read depth).
        float shown_sum = 0.0;
        [unroll] for (uint i = 0; i < N; ++i) {
            shown_sum += leader[i] == own && all(v[i] == v[shown]) ? z[i] : 0.0;
        }
        o.depth = shown_sum / float(max(most, 1u));
    }
    o.groups = 0u;
    if (count[own] < n) {
        // The others, the one with the most samples first (the earliest of
        // equals), as many as are to be shaded.
        uint word = count[own];
        uint shift = k_group_first;
        uint taken = 1u << own;
        const uint allowed = leafy[own] ? 2u : push.surfaces;
        bool leaf_listed = false; // among the others of an own surface that is no leaf
        [unroll] for (uint k = 1u; k < 4u; ++k) {
            uint best = 0u;
            uint best_count = 0u;
            [unroll] for (uint i = 0; i < N; ++i) {
                if ((taken & (1u << i)) == 0u && count[i] > best_count && !(leafy[i] && leaf_listed)) {
                    best = i;
                    best_count = count[i];
                }
            }
            if (best_count != 0u && k < allowed) {
                word |= (best | (best_count << 3u)) << shift;
                shift += k_group_bits;
                taken |= 1u << best;
                leaf_listed = leaf_listed || (!leafy[own] && leafy[best]);
            }
        }
        o.groups = word;
    }
    return o;
}

[shader("pixel")]
Sorted ps_main(float4 position : SV_Position) {
    return sorted<4>(int2(position.xy));
}

[shader("pixel")]
Sorted ps_main8(float4 position : SV_Position) {
    return sorted<8>(int2(position.xy));
}
