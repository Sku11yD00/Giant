// Skin relief (architecture.md, "Skin relief"; src/relief.h is the CPU form
// of the arithmetic, its tests the proof): near the camera the triangles of
// a skinned mesh's skin are cut finer (patches of N x N triangles, each
// edge into segments from its own length on screen), rounded toward their
// corners' normals and their new points pushed along the normal by the
// skin's displacement map, by how far the map there is above or below the
// corners' (so the corners stay where they are, and every corner and edge
// a refined triangle shares with a plain one stays put).
//
// No vertices are kept: relief_build.slang lists patches and the refined
// triangles; raster.slang's vs_relief and resolve.slang work each point out
// from the patch's three corners in the pool, the same way. A point on an
// edge is worked out from the edge's two corners alone, always in the same
// order (relief_before), so the two triangles sharing an edge reach the
// same bits: no cracks.
//
// Layouts match engine/render/src/gpu_layout.h (ReliefPatch, the skin look's
// relief fields) and src/relief.h's words.
#pragma once
#include "common.slang"

static const uint k_relief_most_levels = 6;
static const float k_relief_pixels = 4.0;
static const uint k_relief_steps = 8;
static const uint k_relief_no_step = 8;
static const float k_relief_round = 0.75;
// The visible list's cluster word of an entry drawn as relief (its plain
// triangles are not drawn), and a visibility buffer triangle that is one
// of the refined ones (the rest: the triangle's index among them).
static const uint k_relief_refined = 0x80000000u;
// A pool vertex's grow word (geometry's k_relief_*).
static const uint k_relief_vertex = 1u;
static const uint k_relief_fixed = 2u;
static const uint k_relief_flat = 4u;

// --- Which skin has relief ------------------------------------------------------

static const uint k_relief_material_bytes = 64; // gpu::Material; flags at +48
static const uint k_relief_skin_look_bytes = 64; // gpu::SkinLook; relief at +48
static const uint k_relief_no_texture = 0xFFFFFFFFu;

struct ReliefLook {
    uint map;     // the displacement map's read descriptor (k_relief_no_texture: none)
    float depth;  // mesh units the map's whole range spans
    uint levels;  // 0: no relief
};

// The relief of a material (in `materials` at `material_at`): only opaque,
// one-sided skin whose look asks for it (levels 0 otherwise).
ReliefLook relief_look(ByteAddressBuffer materials, uint material_at, uint looks, uint looks_offset, uint look_count) {
    ReliefLook r;
    r.map = k_relief_no_texture;
    r.depth = 0.0;
    r.levels = 0u;
    const uint flags = materials.Load(material_at + 48);
    // (Skin 8; not two-sided 2, cut out 4 or glass 64.)
    const uint look = (flags >> 8) & 255u;
    if ((flags & 8u) == 0u || (flags & (2u | 4u | 64u)) != 0u || look < 1u || look > look_count) {
        return r;
    }
    const uint3 w = read_buffer(looks).Load3(looks_offset + (look - 1u) * k_relief_skin_look_bytes + 48);
    r.map = w.x;
    r.depth = asfloat(w.y);
    r.levels = min(w.z, k_relief_most_levels);
    return r;
}

// --- Edges cut into segments (relief.h) -----------------------------------------

float relief_step_scale(uint step) { return exp2(0.5 * float(step)); }

uint relief_segments(float pixels, uint step, uint levels) {
    const float s = pixels / (k_relief_pixels * relief_step_scale(step));
    const uint most = 1u << min(levels, k_relief_most_levels);
    if (!(s > 1.0)) return 1u;
    if (s >= float(most)) return most;
    return uint(ceil(s));
}

// Whether an edge whose ends have these relief words is pinned: both ends
// fixed and flat (a material's or part's border, a hard edge, an open
// border) never move, so the edge stays straight; it is not cut at all,
// so a neighbour across it with another look (other levels, or no relief)
// meets the same straight edge with no T-junction. (relief.h's
// relief_edge_pinned.)
bool relief_edge_pinned(uint word_a, uint word_b) {
    const uint pin = k_relief_fixed | k_relief_flat;
    return (word_a & word_b & pin) == pin;
}

// An edge's segments at budget step `step` (camera-relative ends): from
// its length on screen; 1 when wholly outside one side of the view, past
// how far relief could take it (`reach`, and rounding's most along an edge:
// k_relief_round / 2 of its length). The same either way round.
uint relief_edge_segments(Frame f, float3 a, float3 b, float reach, uint step, uint levels) {
    const float len = length(b - a);
    const float margin = 0.5 * k_relief_round * len + reach;
    [unroll] for (uint p = 0; p < 5; ++p) {
        if (dot(f.planes[p].xyz, a) + f.planes[p].w < -margin && dot(f.planes[p].xyz, b) + f.planes[p].w < -margin) {
            return 1u;
        }
    }
    const float d = length((a + b) * 0.5 - eye_of(f));
    return relief_segments(len * f.pixels_per_unit / max(d, f.near_plane), step, levels);
}

// --- The patch's grid (relief.h) -------------------------------------------------

// Grid triangle t's corners (weights of the corners 0, 1 and 2 in Nths): `corner` 0 to 2.
uint3 relief_grid_point(uint n, uint t, uint corner) {
    uint r = uint(sqrt(float(t)));
    if ((r + 1u) * (r + 1u) <= t) ++r;
    if (r * r > t) --r;
    const uint k = t - r * r;
    const uint top = n - r;
    const uint j = k / 2u;
    uint c;
    uint b;
    if ((k & 1u) == 0u) {
        c = corner == 2u ? top : top - 1u;
        b = corner == 1u ? j + 1u : j;
    } else {
        c = corner == 0u ? top - 1u : top;
        b = corner == 2u ? j : j + 1u;
    }
    return uint3(n - c - b, b, c);
}

// --- Points ----------------------------------------------------------------------

// A corner as the pool holds it (posed), with its relief word.
struct ReliefCorner {
    float3 p;
    float3 n;
    float2 uv;
    float4 t; // tangent, bitangent sign
    uint3 bits; // its position's, for relief_before
    uint word;
};

ReliefCorner relief_corner(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    const uint at = cluster_vertex_at(base, c, local_vertex);
    const uint4 a = pool.Load4(at);
    const uint4 b = pool.Load4(at + 16);
    ReliefCorner r;
    r.bits = a.xyz;
    r.p = asfloat(a.xyz);
    r.n = unpack_vertex_normal(a.w);
    r.t = unpack_vertex_tangent(b.x);
    r.uv = asfloat(b.yz);
    r.word = b.w;
    return r;
}

// Whether a vertex's word lets relief refine its triangles (a skinned mesh's).
bool relief_refinable(uint word) { return (word & k_relief_vertex) != 0u && (word >> 24) == 0u; }

// The order an edge's ends are taken in, whichever triangle asks: by
// their positions' bits (equal positions: a triangle folded to nothing).
bool relief_before(ReliefCorner x, ReliefCorner y) {
    if (x.bits.x != y.bits.x) return x.bits.x < y.bits.x;
    if (x.bits.y != y.bits.y) return x.bits.y < y.bits.y;
    return x.bits.z < y.bits.z;
}

struct ReliefVertex {
    float3 p; // mesh space
    float3 n;
    float2 uv;
    float4 t;
};

ReliefVertex relief_as_vertex(ReliefCorner c) {
    ReliefVertex v;
    v.p = c.p;
    v.n = c.n;
    v.uv = c.uv;
    v.t = c.t;
    return v;
}

// The displacement map's height at `uv` (its red channel, 0 to 1).
float relief_height(uint map, float2 uv, float lod) {
    return read_texture_nonuniform(map).SampleLevel(get_sampler(k_sampler_linear_wrap), uv, lod).r;
}

// The map's level for an edge cut into `segments` (one texel a segment).
float relief_lod(uint map, float2 uv0, float2 uv1, uint segments) {
    uint w;
    uint h;
    read_texture_nonuniform(map).GetDimensions(w, h);
    const float texels = length((uv1 - uv0) * float2(float(w), float(h))) / float(segments);
    return max(log2(max(texels, 1e-6)), 0.0);
}

// The point that rounding toward the corner `c`'s plane takes p to.
float3 relief_on_plane(ReliefCorner c, float3 p) { return p - c.n * dot(p - c.p, c.n); }

float relief_free(ReliefCorner c, uint pin) { return (c.word & pin) != 0u ? 0.0 : 1.0; }

// Point `m` of the `segments` of the edge x to y. Its position is `precise`
// (no multiply-add contracted in one shader or call site and not another):
// the two triangles sharing the edge reach the same bits, as the CPU's
// arithmetic would.
ReliefVertex relief_edge_point(ReliefCorner x, ReliefCorner y, uint m, uint segments, ReliefLook look) {
    const bool kept = relief_before(x, y);
    const ReliefCorner a = kept ? x : y;
    const ReliefCorner b = kept ? y : x;
    const uint q = kept ? m : segments - m;
    if (q == 0u) return relief_as_vertex(a);
    if (q >= segments) return relief_as_vertex(b);
    const float t = float(q) / float(segments);
    ReliefVertex v;
    precise float3 p = a.p + (b.p - a.p) * t;
    precise const float3 n = safe_normalize(a.n + (b.n - a.n) * t, a.n);
    v.n = n;
    v.uv = a.uv + (b.uv - a.uv) * t;
    v.t = float4(a.t.xyz + (b.t.xyz - a.t.xyz) * t, a.t.w);
    const float fa = relief_free(a, k_relief_flat);
    precise const float round = fa + (relief_free(b, k_relief_flat) - fa) * t;
    precise const float3 pa = relief_on_plane(a, p);
    precise const float3 rounded = pa + (relief_on_plane(b, p) - pa) * t;
    p += (rounded - p) * (k_relief_round * round);
    const float da = relief_free(a, k_relief_fixed);
    precise const float free = da + (relief_free(b, k_relief_fixed) - da) * t;
    if (look.map != k_relief_no_texture && look.depth != 0.0 && free > 0.0) {
        const float lod = relief_lod(look.map, a.uv, b.uv, segments);
        const float ha = relief_height(look.map, a.uv, lod);
        precise const float rise =
            relief_height(look.map, v.uv, lod) - (ha + (relief_height(look.map, b.uv, lod) - ha) * t);
        p += n * (rise * look.depth * free);
    }
    v.p = p;
    return v;
}

// A point inside the patch, at weights `w` of its corners (`lod`: the map's level there).
// (`precise` as relief_edge_point: every vertex shader that reaches it reaches the same bits.)
ReliefVertex relief_inner_point(ReliefCorner c0, ReliefCorner c1, ReliefCorner c2, float3 w, float lod, ReliefLook look) {
    ReliefVertex v;
    precise float3 p = c0.p * w.x + c1.p * w.y + c2.p * w.z;
    precise const float3 n = safe_normalize(c0.n * w.x + c1.n * w.y + c2.n * w.z, c0.n);
    v.n = n;
    v.uv = c0.uv * w.x + c1.uv * w.y + c2.uv * w.z;
    v.t = float4(c0.t.xyz * w.x + c1.t.xyz * w.y + c2.t.xyz * w.z, c0.t.w);
    precise const float round = relief_free(c0, k_relief_flat) * w.x + relief_free(c1, k_relief_flat) * w.y +
                                relief_free(c2, k_relief_flat) * w.z;
    precise const float3 rounded =
        relief_on_plane(c0, p) * w.x + relief_on_plane(c1, p) * w.y + relief_on_plane(c2, p) * w.z;
    p += (rounded - p) * (k_relief_round * round);
    precise const float free = relief_free(c0, k_relief_fixed) * w.x + relief_free(c1, k_relief_fixed) * w.y +
                               relief_free(c2, k_relief_fixed) * w.z;
    if (look.map != k_relief_no_texture && look.depth != 0.0 && free > 0.0) {
        const float base = relief_height(look.map, c0.uv, lod) * w.x + relief_height(look.map, c1.uv, lod) * w.y +
                           relief_height(look.map, c2.uv, lod) * w.z;
        precise const float rise = relief_height(look.map, v.uv, lod) - base;
        p += n * (rise * look.depth * free);
    }
    v.p = p;
    return v;
}

// A grid point a slides to on an edge cut into `segments` (halves up).
uint relief_snap(uint along, uint n, uint segments) { return (2u * along * segments + n) / (2u * n); }

// Grid point (a, b, c) of a patch with N segments a side, its edges cut into
// `segments` (0: corner 0 to 1, 1: 1 to 2, 2: 2 to 0). `at`: where it lands
// on the flat triangle, as weights of its corners (shading's undisplaced point).
ReliefVertex relief_point(ReliefCorner c0, ReliefCorner c1, ReliefCorner c2, uint3 segments, uint n, uint3 g,
                          ReliefLook look, out float3 at) {
    if (g.x == n) { at = float3(1.0, 0.0, 0.0); return relief_as_vertex(c0); }
    if (g.y == n) { at = float3(0.0, 1.0, 0.0); return relief_as_vertex(c1); }
    if (g.z == n) { at = float3(0.0, 0.0, 1.0); return relief_as_vertex(c2); }
    // On an edge: its ends, how far along and its segments picked here, then one call, so
    // the compiler has one body to contract alike (never three copies that might differ).
    if (g.x == 0u || g.y == 0u || g.z == 0u) {
        const uint e = g.z == 0u ? 0u : (g.x == 0u ? 1u : 2u);
        const ReliefCorner x = e == 0u ? c0 : (e == 1u ? c1 : c2);
        const ReliefCorner y = e == 0u ? c1 : (e == 1u ? c2 : c0);
        const uint along = e == 0u ? g.y : (e == 1u ? g.z : g.x);
        const uint seg = e == 0u ? segments.x : (e == 1u ? segments.y : segments.z);
        const uint m = relief_snap(along, n, seg);
        const float t = float(m) / float(seg);
        at = e == 0u ? float3(1.0 - t, t, 0.0) : (e == 1u ? float3(0.0, 1.0 - t, t) : float3(t, 0.0, 1.0 - t));
        return relief_edge_point(x, y, m, seg, look);
    }
    at = float3(g) / float(n);
    float lod = 0.0;
    if (look.map != k_relief_no_texture) {
        lod = min(relief_lod(look.map, c0.uv, c1.uv, segments.x),
                  min(relief_lod(look.map, c1.uv, c2.uv, segments.y), relief_lod(look.map, c2.uv, c0.uv, segments.z)));
    }
    return relief_inner_point(c0, c1, c2, at, lod, look);
}

// --- Patches and refined triangles (gpu_layout.h, relief.h's words) --------------

struct ReliefTriangle {
    uint entry;     // the visible list's
    uint triangle;  // in its cluster
    uint3 segments; // of its edges
    uint n;         // the patch's grid: the most of them
    uint local;     // which of the patch's n^2 triangles
    bool valid;     // false: a slot no cluster wrote
};

// A listed slot no cluster wrote (its room was taken, then it did not fit): drawn as nothing.
static const uint k_relief_unused = 0xFFFFFFFFu;

ReliefTriangle relief_triangle(uint patches, uint triangles, uint index) {
    const uint word = read_buffer(triangles).Load(index * 4u);
    ReliefTriangle r;
    r.valid = word != k_relief_unused;
    if (!r.valid) {
        r.entry = 0u;
        r.triangle = 0u;
        r.segments = uint3(1u, 1u, 1u);
        r.n = 1u;
        r.local = 0u;
        return r;
    }
    const uint2 patch = read_buffer(patches).Load2((word >> 12) * 8u);
    r.entry = patch.x & 0x3FFFFFu;
    r.triangle = (patch.x >> 22) & 127u;
    r.segments = uint3(patch.y & 63u, (patch.y >> 6) & 63u, (patch.y >> 12) & 63u) + 1u;
    r.n = max(r.segments.x, max(r.segments.y, r.segments.z));
    r.local = word & 0xFFFu;
    return r;
}
