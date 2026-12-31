// Sun shadows from virtual shadow pages (src/shadow_pages.h), for shading.
//
// The sun's clipmap: level L is a window of 16 x 16 pages of 128 x 128
// texels in light space (texels of shadow_texel * 2^L metres), centred on
// the camera. A point uses the finest level whose window holds it with
// room for the filter, no finer than its pixel needs; it asks for that
// page, and where the page is not drawn yet falls back to coarser levels
// (asking for each) until one is, and asks for the level above that one
// too, to fall back on later. Nothing drawn: lit. (And a coarse level's
// for shadow_lean, which moves the lookup to follow the real sun between
// the steps the pages are drawn for.)
//
// Depths: 0.5 - (light z - anchor) / depth range, larger nearer the sun,
// from a fixed anchor (cached pages stay right as the camera moves); 0 is
// nothing (lit). Layouts: ShadowLevel and ResolveExtras in src/gpu_layout.h.
//
// A new view (the sun turned a step, or a new anchor) keeps the one before
// as the previous (its own axes, windows, table and depths, after the
// current's in the same buffers), and one of the two is the first asked on
// each level: the previous while the new view is being drawn (the new
// one's page on that level only where the previous has none, before a
// coarser level is tried), then both in turn, mixed by current_weight as
// the new view fades in, then the new one alone.
#pragma once
#include "common.slang"

static const uint k_shadow_texels = 128;      // a page's side
static const uint k_shadow_window = 16 * 128; // a level's side, texels
static const uint k_shadow_no_page = 0xFFFFFFFFu;
static const uint k_shadow_drawn_bit = 1u << 30;
static const uint k_shadow_max_levels = 16;

struct Shadows {
    uint atlas;
    uint table;
    uint table_offset;
    uint levels;
    uint levels_offset;
    uint level_count; // 0: off
    uint requests;
    float texel;      // level 0's texel, metres
    float3 x;         // the light's axes
    float3 y;
    float3 z;
    float depth_scale; // 1 / depth range
    float depth_offset; // depths are 0.5 - z * depth_scale + depth_offset (from the CPU's anchor)
    uint prev_on;       // 1: a previous view stands in
    // How much of the current view shows (1 with no previous view): 0 while
    // it is drawn behind the previous one, which shows whole until then (the
    // current's pages only where it has none); then up to 1 over a few
    // frames, both looked up and mixed. Never page by page: a shadow the
    // sun's step moved would show cut along the pages' edges.
    float current_weight;
    float3 prev_x;      // its axes
    float3 prev_y;
    float3 prev_z;
    float prev_depth_offset;
    float soft; // the sun's width as seen from the ground (the tangent of its angle); 0: hard edges
    float grow; // how far casters were grown when drawn, texels of each level (RenderSettings::grow_pixels)
    // A giant's shadow: her ball's middle across the light (camera-relative, on x and y), its
    // radius with her edge's width, and that width, metres (0: none this frame).
    float4 giant;
};

struct ShadowLevel {
    float2 origin;  // the window's minimum corner, light space, camera-relative
    float page_size;
    float texel_size;
    int2 page;      // the window's minimum page
};

ShadowLevel load_shadow_level(ByteAddressBuffer b, uint offset, uint level) {
    const uint at = offset + level * 32;
    const float4 o = asfloat(b.Load4(at));
    ShadowLevel l;
    l.origin = o.xy;
    l.page_size = o.z;
    l.texel_size = o.w;
    l.page = asint(b.Load2(at + 16));
    return l;
}

int shadow_wrap16(int v) {
    const int m = v % 16;
    return m < 0 ? m + 16 : m;
}

// The page slot (0..255) of a window texel (0..2047 on each axis).
uint shadow_slot(ShadowLevel l, int2 texel) {
    const int2 page = l.page + texel / int(k_shadow_texels);
    return uint(shadow_wrap16(page.x) + 16 * shadow_wrap16(page.y));
}

// Asks the CPU for a page (read back a few frames later). Most pixels ask
// for a page already asked for: a plain read first spares the atomic.
void shadow_request(Shadows s, uint level, uint slot) {
    // Most of a wave asks for the same page: one lane asks for all.
    const uint key = level * 256 + slot;
    if (WaveActiveAllEqual(key) && !WaveIsFirstLane()) {
        return;
    }
    RWByteAddressBuffer r = write_buffer(s.requests);
    const uint at = (level * 8 + slot / 32) * 4;
    const uint bit = 1u << (slot % 32);
    if ((r.Load(at) & bit) == 0u) {
        uint ignored;
        r.InterlockedOr(at, bit, ignored);
    }
}

// 1 where the texel of a window holds nothing nearer the sun than `depth`
// (or its page is not drawn: then it does not count), 0 where it does.
// `valid` is 0 when its page is not drawn.
// `level_at`: the level's first table entry, bytes.
// `reach` (depth units; 0: any): only what is no further than this before
// `depth` counts (what casts from near, whose edge is sharp), less and less
// from there to twice as far (so a leaning post's sharp shadow fades into
// the soft one and is not cut).
float shadow_tap(ByteAddressBuffer table, ByteAddressBuffer atlas, uint level_at, ShadowLevel l, int2 texel,
                 float depth, float reach, out float valid) {
    valid = 0.0;
    if (any(texel < int2(0, 0)) || any(texel >= int2(k_shadow_window, k_shadow_window))) {
        return 1.0;
    }
    const uint entry = table.Load(level_at + shadow_slot(l, texel) * 4);
    if (entry == k_shadow_no_page || (entry & k_shadow_drawn_bit) == 0u) {
        return 1.0;
    }
    valid = 1.0;
    const uint2 local = uint2(texel) % k_shadow_texels;
    const uint index = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x;
    const float stored = asfloat(atlas.Load(index * 4));
    if (stored <= depth) {
        return 1.0;
    }
    return reach <= 0.0 ? 0.0 : saturate((stored - depth) / reach - 1.0);
}

// The depth a tap is held against: the surface's own at the tap's middle, not the point's. A
// surface the light grazes goes several texels along the light for each texel across it; held
// against the point's depth alone, each texel cut its own step into the edge of what casts from
// right over the surface (saw teeth), and the slack that kept such a surface from shading itself
// lit a strip under everything that touches it. `slope`: that surface's change of depth a texel
// (ShadowAt::slope). (Never under 0, which an empty texel holds.)
float shadow_depth_at(float depth, float2 slope, float2 uv, int2 texel) {
    return max(depth + dot(float2(texel) + 0.5 - uv, slope), 0.0);
}

// The bilinear 3 x 3 texel test about `uv` (16 taps): soft by a texel,
// without the blocks of nearest-texel tests. `ask`: neighbouring pages the
// filter reaches are asked for (the current view only). -1: nothing drawn
// under it.
float shadow_filter(Shadows s, ByteAddressBuffer table, ByteAddressBuffer atlas, uint level, uint level_at,
                    ShadowLevel lv, float2 uv, uint slot, float depth, bool ask, float reach = 0.0,
                    float2 slope = float2(0.0, 0.0)) {
    const float2 start = uv - 0.5;
    const int2 base = int2(floor(start)) - int2(1, 1);
    const float2 f = start - floor(start);
    float lit = 0.0;
    float weight = 0.0;
    [unroll] for (int j = 0; j < 4; ++j) {
        const float wy = j == 0 ? 1.0 - f.y : j == 3 ? f.y : 1.0;
        [unroll] for (int i = 0; i < 4; ++i) {
            const float wx = i == 0 ? 1.0 - f.x : i == 3 ? f.x : 1.0;
            const int2 texel = base + int2(i, j);
            float valid;
            const float v = shadow_tap(table, atlas, level_at, lv, texel, shadow_depth_at(depth, slope, uv, texel), reach, valid);
            lit += v * wx * wy * valid;
            weight += wx * wy * valid;
            // A neighbouring page the filter reaches: asked for too.
            if (ask) {
                const uint tap_slot = shadow_slot(lv, texel);
                if (tap_slot != slot && i != 1 && i != 2 && j != 1 && j != 2) {
                    shadow_request(s, level, tap_slot);
                }
            }
        }
    }
    return weight > 0.0 ? lit / weight : 1.0;
}

// The 2 x 2 bilinear texel test about `uv` (4 taps): for a share of an
// edge pixel's other surfaces, where the 3 x 3's softness does not show.
float shadow_bilinear(ByteAddressBuffer table, ByteAddressBuffer atlas, uint level_at, ShadowLevel lv, float2 uv, float depth,
                      float2 slope) {
    const float2 start = uv - 0.5;
    const int2 base = int2(floor(start));
    const float2 f = start - floor(start);
    float lit = 0.0;
    float weight = 0.0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const int2 d = int2(k & 1u, k >> 1u);
        const float w = (d.x != 0 ? f.x : 1.0 - f.x) * (d.y != 0 ? f.y : 1.0 - f.y);
        float valid;
        const float v = shadow_tap(table, atlas, level_at, lv, base + d, shadow_depth_at(depth, slope, uv, base + d), 0.0, valid);
        lit += v * w * valid;
        weight += w * valid;
    }
    return weight > 0.0 ? lit / weight : 1.0;
}

// shadow_filter's answer for all that casts (returned) and, from the same
// taps, for what casts from no further than `reach` alone (`near`; see
// shadow_tap): the point's own filter and its sharp one (shadow_soften's
// `sharp`) for the price of one.
float shadow_filter_near(Shadows s, ByteAddressBuffer table, ByteAddressBuffer atlas, uint level, uint level_at,
                         ShadowLevel lv, float2 uv, uint slot, float depth, float2 slope, bool ask, float reach, out float near) {
    const float2 start = uv - 0.5;
    const int2 base = int2(floor(start)) - int2(1, 1);
    const float2 f = start - floor(start);
    float lit = 0.0;
    float close = 0.0;
    float weight = 0.0;
    [unroll] for (int j = 0; j < 4; ++j) {
        const float wy = j == 0 ? 1.0 - f.y : j == 3 ? f.y : 1.0;
        [unroll] for (int i = 0; i < 4; ++i) {
            const float wx = i == 0 ? 1.0 - f.x : i == 3 ? f.x : 1.0;
            const int2 texel = base + int2(i, j);
            float valid = 0.0;
            float v = 1.0, v_near = 1.0;
            if (all(texel >= int2(0, 0)) && all(texel < int2(k_shadow_window, k_shadow_window))) {
                const uint entry = table.Load(level_at + shadow_slot(lv, texel) * 4);
                if (entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u) {
                    valid = 1.0;
                    const uint2 local = uint2(texel) % k_shadow_texels;
                    const uint index = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x;
                    const float stored = asfloat(atlas.Load(index * 4));
                    const float over = stored - shadow_depth_at(depth, slope, uv, texel);
                    if (over > 0.0) {
                        v = 0.0;
                        v_near = saturate(over / reach - 1.0);
                    }
                }
            }
            const float w = wx * wy * valid;
            lit += v * w;
            close += v_near * w;
            weight += w;
            if (ask) {
                const uint tap_slot = shadow_slot(lv, texel);
                if (tap_slot != slot && i != 1 && i != 2 && j != 1 && j != 2) {
                    shadow_request(s, level, tap_slot);
                }
            }
        }
    }
    near = weight > 0.0 ? close / weight : 1.0;
    return weight > 0.0 ? lit / weight : 1.0;
}

// A view of the sun's (the current, or the one before it that stands in
// while the current's pages are drawn): its axes, and where its levels
// start in the levels and the table.
struct ShadowView {
    float3 x;
    float3 y;
    float3 z;
    float depth_offset;
    uint first;
};

ShadowView shadow_view(Shadows s, uint count, bool previous) {
    ShadowView v;
    v.x = previous ? s.prev_x : s.x;
    v.y = previous ? s.prev_y : s.y;
    v.z = previous ? s.prev_z : s.z;
    v.depth_offset = previous ? s.prev_depth_offset : s.depth_offset;
    v.first = previous ? count : 0u;
    return v;
}

// A level's lookup for a point: where, how deep, and whether its page is
// drawn. The point is pushed off its surface by `push` metres (more where
// the sun grazes it), and its depth has a margin of `margin` texels (by the
// slope's tangent too) for the filter's slope. `follow`: none, the taps follow
// the surface instead (`slope`; no steeper than `tangent`).
struct ShadowAt {
    ShadowLevel lv;
    float2 uv;
    float depth;
    float2 slope; // the surface's depth a texel further on each axis (shadow_depth_at); 0 with a `margin` for it
    uint level; // in its view
    uint slot;
    uint level_at; // its first table entry, bytes
    bool inside;   // the window holds it with room for the filter (2 texels each side)
    bool drawn;
};

ShadowAt shadow_at(Shadows s, ByteAddressBuffer levels, ByteAddressBuffer table, ShadowView view, uint level,
                   float3 world, float3 n, float tangent, float push, float margin, bool follow = false) {
    ShadowAt a;
    a.lv = load_shadow_level(levels, s.levels_offset, view.first + level);
    const float3 p = world + n * (push > 0.0 ? push : a.lv.texel_size * 1.5);
    a.uv = (float2(dot(p, view.x), dot(p, view.y)) - a.lv.origin) / a.lv.texel_size;
    a.inside = all(a.uv >= float2(2.0, 2.0)) && all(a.uv < float2(k_shadow_window - 2, k_shadow_window - 2));
    // Past the far end of the depth range nothing is stored (0): kept at 0
    // there, so empty texels never shadow it.
    a.depth = max(0.5 - dot(p, view.z) * s.depth_scale + view.depth_offset +
                      a.lv.texel_size * (1.0 + (follow ? 0.0 : margin * tangent)) * s.depth_scale,
                  0.0);
    // (z points away from the sun: a surface that leans towards x is nearer the sun back along x.)
    const float2 lean = float2(dot(n, view.x), dot(n, view.y));
    a.slope = follow ? lean * (-tangent * a.lv.texel_size * s.depth_scale / max(length(lean), 1e-6)) : float2(0.0, 0.0);
    a.level = level;
    a.level_at = s.table_offset + ((view.first + level) * 256) * 4;
    a.slot = 0;
    a.drawn = false;
    if (a.inside) {
        a.slot = shadow_slot(a.lv, int2(floor(a.uv)));
        const uint entry = table.Load(a.level_at + a.slot * 4);
        a.drawn = entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u;
    }
    return a;
}

// A soft edge's filter: a tent `k_shadow_tent` texels wide each side of
// `a.uv` on the level one finer than the edge's width asks for (point
// taps weighted by distance, so it changes smoothly as the point moves).
// Its edge is close to as wide as the coarser level's 3 x 3 filter's
// (spread 0.82 of its texels, against 0.96), but built from texels half
// the size: a caster's edge drawn into the coarse level showed through
// that filter as a staircase of its texels, and the staircase shifted
// every time the sun's view stepped (a soft shadow seen to jump). 8 x 8
// taps; where they all lie in one page (nine in ten), one table look-up
// and two loads a row. -1: nothing drawn under it.
static const float k_shadow_tent = 4.0;
static const int k_shadow_tent_taps = 8;

float shadow_tent(ShadowAt a, ByteAddressBuffer table, ByteAddressBuffer atlas, float radius = k_shadow_tent) {
    const int2 base = int2(floor(a.uv - radius + 0.5));
    float wx[k_shadow_tent_taps];
    [unroll] for (int i = 0; i < k_shadow_tent_taps; ++i) {
        wx[i] = max(radius - abs(float(base.x + i) + 0.5 - a.uv.x), 0.0);
    }
    float lit = 0.0;
    float weight = 0.0;
    const int2 local = base - (base / int(k_shadow_texels)) * int(k_shadow_texels);
    const bool one_page = all(base >= int2(0, 0)) && all(base + k_shadow_tent_taps <= int2(k_shadow_window, k_shadow_window)) &&
                          all(local + k_shadow_tent_taps <= int2(k_shadow_texels, k_shadow_texels));
    const uint entry = one_page ? table.Load(a.level_at + shadow_slot(a.lv, base) * 4) : k_shadow_no_page;
    if (one_page && entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u) {
        // (A row's eight depths are side by side in the page: two loads.)
        uint at = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + uint(local.y) * k_shadow_texels + uint(local.x);
        [loop] for (int j = 0; j < k_shadow_tent_taps; ++j) {
            const uint4 d0 = atlas.Load4(at * 4);
            const uint4 d1 = atlas.Load4(at * 4 + 16);
            const float row = wx[0] * (asfloat(d0.x) <= a.depth ? 1.0 : 0.0) + wx[1] * (asfloat(d0.y) <= a.depth ? 1.0 : 0.0) +
                              wx[2] * (asfloat(d0.z) <= a.depth ? 1.0 : 0.0) + wx[3] * (asfloat(d0.w) <= a.depth ? 1.0 : 0.0) +
                              wx[4] * (asfloat(d1.x) <= a.depth ? 1.0 : 0.0) + wx[5] * (asfloat(d1.y) <= a.depth ? 1.0 : 0.0) +
                              wx[6] * (asfloat(d1.z) <= a.depth ? 1.0 : 0.0) + wx[7] * (asfloat(d1.w) <= a.depth ? 1.0 : 0.0);
            const float wy = max(radius - abs(float(base.y + j) + 0.5 - a.uv.y), 0.0);
            lit += wy * row;
            weight += wy;
            at += k_shadow_texels;
        }
        float across = 0.0;
        [unroll] for (int i = 0; i < k_shadow_tent_taps; ++i) {
            across += wx[i];
        }
        weight *= across;
    } else {
        // (Across a page's edge or the window's: tap by tap, not unrolled, as it
        // is inlined wherever the sun is looked up.)
        [loop] for (int j = 0; j < k_shadow_tent_taps; ++j) {
            [loop] for (int i = 0; i < k_shadow_tent_taps; ++i) {
                float valid;
                const float v = shadow_tap(table, atlas, a.level_at, a.lv, base + int2(i, j), a.depth, 0.0, valid);
                const float w = max(radius - abs(float(base.x + i) + 0.5 - a.uv.x), 0.0) *
                                max(radius - abs(float(base.y + j) + 0.5 - a.uv.y), 0.0) * valid;
                lit += v * w;
                weight += w;
            }
        }
    }
    return weight > 0.0 ? lit / weight : -1.0;
}

// The same on 12 x 12 taps, for a tent `k_shadow_tent_fine` texels wide on
// the level two finer than the edge's width asks for. A tent over texels
// shows their staircase as a ripple along a straight edge of about a fifth
// of a texel at most angles to the texel rows (after the view's turn: only
// 45 degrees is clean), which near the camera was teeth a few pixels high:
// texels half the size and twice as many under the tent leave about a
// quarter of it. Its edge (spread 0.61 of the edge level's texels) is a
// quarter narrower than shadow_tent's one level finer (0.82); where the
// level two finer is not to be had (finer than the point's own, outside
// its window, not drawn), shadow_tent takes `k_shadow_tent_near` on the
// level one finer instead, as wide as this. Three loads a row on the
// page-local path (most); 12 x 12 taps across a page's edge.
static const float k_shadow_tent_fine = 6.0;
static const float k_shadow_tent_near = 3.0; // (on the level one finer: as wide as k_shadow_tent_fine two finer)

float shadow_tent12(ShadowAt a, ByteAddressBuffer table, ByteAddressBuffer atlas, float radius = k_shadow_tent_fine) {
    const int2 base = int2(floor(a.uv - radius + 0.5));
    float wx[12];
    [unroll] for (int i = 0; i < 12; ++i) {
        wx[i] = max(radius - abs(float(base.x + i) + 0.5 - a.uv.x), 0.0);
    }
    float lit = 0.0;
    float weight = 0.0;
    const int2 local = base - (base / int(k_shadow_texels)) * int(k_shadow_texels);
    const bool one_page = all(base >= int2(0, 0)) && all(base + 12 <= int2(k_shadow_window, k_shadow_window)) &&
                          all(local + 12 <= int2(k_shadow_texels, k_shadow_texels));
    const uint entry = one_page ? table.Load(a.level_at + shadow_slot(a.lv, base) * 4) : k_shadow_no_page;
    if (one_page && entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u) {
        // (A row's twelve depths are side by side in the page: three loads.)
        uint at = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + uint(local.y) * k_shadow_texels + uint(local.x);
        [loop] for (int j = 0; j < 12; ++j) {
            const uint4 d0 = atlas.Load4(at * 4);
            const uint4 d1 = atlas.Load4(at * 4 + 16);
            const uint4 d2 = atlas.Load4(at * 4 + 32);
            const float row = wx[0] * (asfloat(d0.x) <= a.depth ? 1.0 : 0.0) + wx[1] * (asfloat(d0.y) <= a.depth ? 1.0 : 0.0) +
                              wx[2] * (asfloat(d0.z) <= a.depth ? 1.0 : 0.0) + wx[3] * (asfloat(d0.w) <= a.depth ? 1.0 : 0.0) +
                              wx[4] * (asfloat(d1.x) <= a.depth ? 1.0 : 0.0) + wx[5] * (asfloat(d1.y) <= a.depth ? 1.0 : 0.0) +
                              wx[6] * (asfloat(d1.z) <= a.depth ? 1.0 : 0.0) + wx[7] * (asfloat(d1.w) <= a.depth ? 1.0 : 0.0) +
                              wx[8] * (asfloat(d2.x) <= a.depth ? 1.0 : 0.0) + wx[9] * (asfloat(d2.y) <= a.depth ? 1.0 : 0.0) +
                              wx[10] * (asfloat(d2.z) <= a.depth ? 1.0 : 0.0) + wx[11] * (asfloat(d2.w) <= a.depth ? 1.0 : 0.0);
            const float wy = max(radius - abs(float(base.y + j) + 0.5 - a.uv.y), 0.0);
            lit += wy * row;
            weight += wy;
            at += k_shadow_texels;
        }
        float across = 0.0;
        [unroll] for (int i = 0; i < 12; ++i) {
            across += wx[i];
        }
        weight *= across;
    } else {
        // (Across a page's edge or the window's: tap by tap, not unrolled, as it
        // is inlined wherever the sun is looked up.)
        [loop] for (int j = 0; j < 12; ++j) {
            [loop] for (int i = 0; i < 12; ++i) {
                float valid;
                const float v = shadow_tap(table, atlas, a.level_at, a.lv, base + int2(i, j), a.depth, 0.0, valid);
                const float w = max(radius - abs(float(base.x + i) + 0.5 - a.uv.x), 0.0) *
                                max(radius - abs(float(base.y + j) + 0.5 - a.uv.y), 0.0) * valid;
                lit += v * w;
                weight += w;
            }
        }
    }
    return weight > 0.0 ? lit / weight : -1.0;
}

// A sharp edge without the texels' stairs. The 3 x 3 filter is narrower than the steps a straight
// edge is drawn in at most angles, so close to it, where a texel covers more than a pixel, the edge
// was a row of saw teeth (the owner's PC, 2026-12-31: a cube under a slab). The tent 12 texels wide
// lies over several steps at once: its middle runs straight, and cut twice as steep about it the
// edge is as sharp as the 3 x 3's. What is thinner than the tent (a wire, a corner's tip) would
// fade with that: where the two answers differ by more than a step's worth, the 3 x 3's stands.
// `lit`: all that casts; `near`: what casts from within `reach` (shadow_filter_near's two, in and
// out). Read only in an edge: 37 loads, 145 where the taps lie on two pages.
static const float k_shadow_edge_cut = 2.0;
static const float k_shadow_edge_step = 0.2; // (a step moves the 3 x 3's answer by a sixth at most)

float shadow_edge_cut(float hard, float tent) {
    const float cut = saturate((tent - 0.5) * k_shadow_edge_cut + 0.5);
    return lerp(cut, hard, smoothstep(k_shadow_edge_step, k_shadow_edge_step + 0.15, abs(hard - cut)));
}

void shadow_edge(ShadowAt a, ByteAddressBuffer table, ByteAddressBuffer atlas, float reach, float share, inout float lit,
                 inout float near) {
    const float radius = k_shadow_tent_fine;
    const int2 base = int2(floor(a.uv - radius + 0.5));
    const int2 last = base + 11;
    const int2 page = base / int(k_shadow_texels);
    const bool inside = all(base >= int2(0, 0)) && all(last < int2(k_shadow_window, k_shadow_window));
    const bool one_page = inside && all(last / int(k_shadow_texels) == page);
    const uint entry = one_page ? table.Load(a.level_at + shadow_slot(a.lv, base) * 4) : 0u;
    const float2 first = float2(base) + 0.5 - a.uv;
    float all_lit = 0.0;
    float near_lit = 0.0;
    float weight = 0.0;
    if (inside) {
        [loop] for (int j = 0; j < 12; ++j) {
            const float y = first.y + float(j);
            const float wy = max(radius - abs(y), 0.0);
            [loop] for (int i = 0; i < 12; i += 4) {
                const float4 x = first.x + float(i) + float4(0.0, 1.0, 2.0, 3.0);
                float4 w = max(radius - abs(x), 0.0) * wy;
                float4 stored = float4(0.0, 0.0, 0.0, 0.0);
                if (one_page) {
                    const uint2 local = uint2(base + int2(i, j)) % k_shadow_texels;
                    stored = asfloat(atlas.Load4(((entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x) * 4));
                } else {
                    [loop] for (int k = 0; k < 4; ++k) {
                        const int2 texel = base + int2(i + k, j);
                        const uint other = table.Load(a.level_at + shadow_slot(a.lv, texel) * 4);
                        if (other == k_shadow_no_page || (other & k_shadow_drawn_bit) == 0u) {
                            w[k] = 0.0;
                        } else {
                            const uint2 local = uint2(texel) % k_shadow_texels;
                            stored[k] = asfloat(atlas.Load(((other & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x) * 4));
                        }
                    }
                }
                const float4 over = stored - max(a.depth + x * a.slope.x + y * a.slope.y, 0.0);
                all_lit += dot(w, select(over > 0.0, float4(0.0, 0.0, 0.0, 0.0), float4(1.0, 1.0, 1.0, 1.0)));
                near_lit += dot(w, select(over > 0.0, saturate(over / reach - 1.0), float4(1.0, 1.0, 1.0, 1.0)));
                weight += dot(w, float4(1.0, 1.0, 1.0, 1.0));
            }
        }
    }
    if (weight > 0.0) {
        lit = lerp(lit, shadow_edge_cut(lit, all_lit / weight), share);
        near = lerp(near, shadow_edge_cut(near, near_lit / weight), share);
    }
}

// Soft edges by distance (contact hardening): a shadow's edge is as wide as
// the sun looks from the ground (half a degree) times how far what casts it
// is, so a post's shadow is sharp at its foot and soft at its top's, and a
// tower's softer still. Nothing is blended over frames and nothing is noisy
// (AGENTS.md rule 2): the clipmap's coarser levels are the wider filters.
//
// How far the casters are is read on one coarse level (2 x 2 texels about
// the point, of about half the widest edge's width: k_shadow_soft_reach),
// which sees what is about to shade the point as well as what does. The
// edge's width picks the level whose 3 x 3 filter is that wide (between two
// levels, so the width changes smoothly). What casts from too near to be
// soft (its edge under a texel of the point's own level) keeps the sharp
// filter's answer, so a pebble under a tree's soft shade still has its own
// crisp shadow.
//
// Cost (a tap is two reads): the search's 4 taps where nothing far is
// before the point; one tent more (shadow_tent12 two levels finer: 12 x 12
// taps, mostly 37 loads; shadow_tent one level finer where that is not
// drawn: 8 x 8, 17) well inside a far caster's shadow or well out of it
// (the wider of the two filters says all dark or all lit, as the point's
// own does); in the edge itself, a second tent and the point's own 16 taps. Twice
// under a giant (her own search); each view while the sun's new view
// fades in. None where the
// point's own level is as coarse as the search's (far away), on what faces
// away from the sun, or with softness 0.
static const float k_shadow_soft_reach = 0.5; // the widest edge, metres
// A giant's shadow falls from hundreds of metres, where the sun's width makes its edge metres
// wide. Points under her (Shadows::giant: across the light, inside her ball's circle) search a
// second time, on a coarser level, which sees only what casts from far above them (her), and
// take a filter as wide as that edge, up to k_shadow_soft_most; where that search finds no
// edge wider than the first could show, the first's answer stands, and the wide answer comes
// in over the next k_shadow_soft_reach of width (no line where one takes over). What casts
// from nearer than the first search's reach keeps its darkness in the wide answer (`sharp`),
// but within a coarse texel or two of her outline its own soft edge gives way to hers. Nothing
// changes for what is not under her. Only the largest giant of a frame has it; the edge is
// her height's with the sun overhead (narrower than true with the sun low). Cost: the second
// search's 4 taps under her, and the wide filters' taps in her edge.
static const float k_shadow_soft_most = 4.0; // metres (gpu: renderer.h k_shadow_soft_most)

// The level casters' distances are read on.
uint shadow_search_level(Shadows s, uint count) {
    // (A hair under, so a texel of exactly a power of two picks the same level on every GPU.)
    return min(uint(max(ceil(log2(k_shadow_soft_reach * 0.5 / s.texel) - 0.01), 0.0)), count - 1);
}

// The level a giant's far casting is read on: its filters go as wide as her edge (`reach`).
uint shadow_giant_level(Shadows s, uint count, float reach) {
    return min(uint(max(ceil(log2(min(reach, k_shadow_soft_most) / s.texel) - 0.01), 0.0)), count - 1);
}

// The widest edge a point under a giant may take (0: not under one).
float shadow_giant_reach(Shadows s, float3 world) {
    const float2 off = float2(dot(world, s.x), dot(world, s.y)) - s.giant.xy;
    const bool under = s.giant.w > k_shadow_soft_reach && dot(off, off) < s.giant.z * s.giant.z;
    return under ? min(s.giant.w, k_shadow_soft_most) : 0.0;
}

// How far before a point what the four texels about its lookup on a level
// hold is, metres along the light, summed by their bilinear weights (what
// is within the level's margin is the ground itself and does not count);
// `weight`: those weights' sum (0: nothing before it), to divide by.
float shadow_gap(Shadows s, ByteAddressBuffer table, ByteAddressBuffer atlas, ShadowAt search, out float weight) {
    const float2 start = search.uv - 0.5;
    const int2 base = int2(floor(start));
    const float2 f = start - floor(start);
    float gap = 0.0;
    weight = 0.0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const int2 texel = base + int2(k & 1u, k >> 1u);
        const uint entry = table.Load(search.level_at + shadow_slot(search.lv, texel) * 4);
        if (entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u) {
            const uint2 local = uint2(texel) % k_shadow_texels;
            const uint index = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x;
            const float stored = asfloat(atlas.Load(index * 4));
            const float w = ((k & 1u) != 0u ? f.x : 1.0 - f.x) * ((k >> 1u) != 0u ? f.y : 1.0 - f.y);
            if (stored > search.depth) {
                gap += (stored - search.depth) / s.depth_scale * w;
                weight += w;
            }
        }
    }
    return gap;
}

// The sun between its steps. Pages are drawn for a sun taken in steps of a
// quarter of a degree (ShadowPages::k_sun_step), and looked up as drawn
// their shadows would stand still while the sun moves and jump at each
// step: every edge by a pixel or two at once, every few seconds under a
// running clock, which reads as flicker. So a point is looked up where the
// real sun's ray from it crosses what casts on it: with the caster `h`
// metres along the light, h times the real sun's lean across the view's
// axes away (along the point's surface). The shadows then move with the
// sun all the time, and a view drawn for the next step shows what the one
// before it did.
//
// h is what four texels about the point hold on a coarse level (the one
// above the soft edges' search, half a metre a texel: shadow_lean_gap),
// which see a shadow coming from further than it leans. A page holds only
// what is nearest the sun, though, and coarse texels the tallest thing
// about, so two looks on the point's own level keep a tall caster's lean
// off a low one's shadow:
// - what shades the point itself, where that is under half as far, is the
//   caster (a post's shadow under a tower's edge leans as the post's);
// - where the leant lookup would land in the shadow of something under
//   half as far, the point stays where it is (open ground beside a
//   stone's shadow is not leant into it by the tower).
// Limits: no further than k_shadow_lean_reach across (a caster over 18 m
// along the light at a full step: the rest of its step still jumps, in an
// edge the sun's width has made soft by then); what stands less than the
// coarse texels' slack over the surface (0.3 m along the light, up to
// 1.1 m under a grazing sun) is not leant (under 5 mm); within a coarse
// texel or two of a tall caster's shadow, a low one's edge that the sun is
// moving outwards waits for the step (under a centimetre). A lean over
// k_shadow_lean_most is no clock's (the time of day set, a view older
// than a step): none, fading out before it.
// `l`: to the real sun (unit); `first`: the finest level the point's pixel
// needs (pixels as coarse as the coarse level's texels are not leant: far
// under a pixel there). `ask`: the coarse page is asked for (the current
// view only; with the sun on its step too, so it is there when the sun
// leaves it). Returns the point to look up (camera-relative). Cost: a
// level and a table read a sunward pixel; while the sun is off its step
// 4 taps, and 8 more within a coarse texel or two of a shadow.
static const float k_shadow_lean_most = 0.01;  // (the tangent of 0.57 degrees: two steps and a bit)
static const float k_shadow_lean_reach = 0.08; // metres across the light

// How far over a point's surface (normal `n`, facing the sun), along the
// light, what the four texels about its lookup on a level hold is, metres
// (their bilinear mean; `weight`: of those that hold anything more than
// `slack` texels over it, more under a grazing sun: 0 for none, or not
// `read`). The surface is taken flat about the point, so a slope's own
// texels are not over it. `ask`: the page is asked for.
float shadow_lean_gap(Shadows s, ByteAddressBuffer levels, ByteAddressBuffer table, ByteAddressBuffer atlas,
                      ShadowView view, uint level, float3 world, float3 n, float tangent, float slack, bool ask, bool read,
                      out float weight) {
    weight = 0.0;
    float h = 0.0;
    const ShadowLevel lv = load_shadow_level(levels, s.levels_offset, view.first + level);
    const float2 uv = (float2(dot(world, view.x), dot(world, view.y)) - lv.origin) / lv.texel_size;
    if (all(uv >= float2(2.0, 2.0)) && all(uv < float2(k_shadow_window - 2, k_shadow_window - 2))) {
        if (ask) {
            shadow_request(s, level, shadow_slot(lv, int2(floor(uv))));
        }
        if (read) {
            const uint level_at = s.table_offset + ((view.first + level) * 256) * 4;
            const float depth = 0.5 - dot(world, view.z) * s.depth_scale + view.depth_offset;
            // (How far along the light the surface goes a metre across it.)
            const float2 slope = float2(dot(n, view.x), dot(n, view.y)) / min(dot(n, view.z), -1e-3);
            const float least = lv.texel_size * slack * (1.0 + 2.0 * tangent);
            const float2 start = uv - 0.5;
            const int2 base = int2(floor(start));
            const float2 f = start - floor(start);
            [unroll] for (uint k = 0; k < 4; ++k) {
                const int2 texel = base + int2(k & 1u, k >> 1u);
                const uint entry = table.Load(level_at + shadow_slot(lv, texel) * 4);
                if (entry != k_shadow_no_page && (entry & k_shadow_drawn_bit) != 0u) {
                    const uint2 local = uint2(texel) % k_shadow_texels;
                    const uint index = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x;
                    const float stored = asfloat(atlas.Load(index * 4));
                    const float2 to = (float2(texel) + 0.5 - uv) * lv.texel_size;
                    const float most = 4.0 * length(to);
                    const float along = clamp(-dot(to, slope), -most, most); // the surface there, metres away from the sun
                    const float over = (stored - depth) / s.depth_scale + along;
                    const float w = ((k & 1u) != 0u ? f.x : 1.0 - f.x) * ((k >> 1u) != 0u ? f.y : 1.0 - f.y);
                    if (stored > 0.0 && over > least) {
                        h += over * w;
                        weight += w;
                    }
                }
            }
            h = weight > 0.0 ? h / weight : 0.0;
        }
    }
    return h;
}

// A move across the light, kept on the surface with normal `n` (which
// faces the sun) by its part along the light, four times its length at most.
float3 shadow_on_surface(ShadowView view, float3 n, float3 across) {
    const float most = 4.0 * length(across);
    const float along = clamp(-dot(n, across) / min(dot(n, view.z), -1e-3), -most, most);
    return across + view.z * along;
}

float3 shadow_lean(Shadows s, ByteAddressBuffer levels, ByteAddressBuffer table, ByteAddressBuffer atlas,
                   ShadowView view, uint count, uint first, float3 world, float3 n, float3 l, float tangent, bool ask) {
    float3 moved = world;
    const float2 lean = float2(dot(l, view.x), dot(l, view.y));
    const float len = length(lean);
    const float follow = saturate((k_shadow_lean_most - len) / (0.2 * k_shadow_lean_most));
    const bool on = len > 1e-6 && follow > 0.0;
    const uint coarse = min(shadow_search_level(s, count) + 1, count - 1);
    if (coarse > first) {
        float tall_weight = 0.0;
        const float tall = shadow_lean_gap(s, levels, table, atlas, view, coarse, world, n, tangent, 0.25, ask, on, tall_weight);
        if (tall_weight > 0.0) {
            float h = tall;
            // (Coming in as the caster enters the coarse texels: no line where it does.)
            float share = saturate(tall_weight * 4.0);
            float own_weight = 0.0;
            const float own = shadow_lean_gap(s, levels, table, atlas, view, first, world, n, tangent, 1.0, false, true, own_weight);
            if (own_weight > 0.0 && own < 0.5 * h) {
                h = own;
                share = 1.0;
            }
            const float3 across = (view.x * lean.x + view.y * lean.y) * (min(h * len, k_shadow_lean_reach) / len * share * follow);
            const float3 there = world + shadow_on_surface(view, n, across);
            float low_weight = 0.0;
            const float low = shadow_lean_gap(s, levels, table, atlas, view, first, there, n, tangent, 1.0, false, true, low_weight);
            if (!(low_weight > 0.0 && low < 0.5 * h)) {
                moved = there;
            }
        }
    }
    return moved;
}

// `hard`: the point's own level's filter (`own`); `search`: its lookup on
// the search level of the same view (coarser than its own). `most`: the
// widest edge; `least`: an edge no wider than this leaves `hard` as it is
// (below 0: none such; above: a giant's second search, whose `hard` is the first's answer, and
// the soft answer comes in over the next `least` of width). `ask`: pages of
// the wider filters are asked for (the current view only). Returns the
// softened light. (One way out and one filter in a loop: this is inlined
// wherever the sun is looked up.)
// What the last shadow_soften of this pixel found (DebugView::shadow_search and
// shadow_filter: resolve.slang shows them; nothing else reads them).
static float3 g_shadow_search = float3(0.0, 0.0, 0.0);
static float3 g_shadow_filter = float3(0.0, 0.0, 0.0);

float shadow_soften(Shadows s, ByteAddressBuffer levels, ByteAddressBuffer table, ByteAddressBuffer atlas,
                    ShadowView view, ShadowAt own, ShadowAt search, float3 world, float3 n, float tangent, float hard,
                    bool ask, float most, float least, float near_lit = -1.0) {
    float result = hard;
    // How far before the point what the search's texels hold is, metres
    // (bilinear; what is within the level's margin is the ground itself).
    float weight = 0.0;
    const float gap = shadow_gap(s, table, atlas, search, weight);
    // The edge's width (narrowing to nothing as the last caster leaves
    // the search's texels, so the soft answer meets the hard one there),
    // and the level whose filter is that wide. The 3 x 3 bilinear filter's
    // edge is three texels, of which the casters' growing (they are drawn
    // `grow` of a texel fatter each side, so thin ones do not blink) takes
    // one at the default: `ungrow` takes it back, or every edge would sit
    // half a coarse texel out and a wire high up would cast a band a third
    // as dark as a wall's. No wider than the level under the search's,
    // whose filter reaches no further than the search sees.
    const float grown = clamp(s.grow, 0.0, 1.0) * 2.0 / 3.0;
    const float width = weight > 0.0 ? min(gap / weight * s.soft, most) * saturate(weight * 4.0) : 0.0;
    const float wide = log2(max(width / ((3.0 - 3.0 * grown) * s.texel), 1e-6));
    if (least < 0.0) {
        g_shadow_search = float3(sqrt(saturate(width * 4.0)), saturate(weight), (float(own.level) + 1.0) * 0.125);
        g_shadow_filter = float3(0.0, 0.0, hard);
    }
    if (wide > float(own.level) && width > least) {
        const uint lower = min(uint(wide), search.level - 1);
        const float between = lower >= search.level - 1 ? 0.0 : wide - float(lower);
        const uint upper = between > 0.0 ? lower + 1 : lower;
        const float push = own.lv.texel_size * 1.5;
        // Three filters at most: the wider level's, the one under it, and
        // the point's own with what casts from near alone.
        float wider = hard;
        float soft = hard;
        float sharp = 1.0;
        bool settled = false;
        bool had = false; // the wider filter was read
        float over = lower == upper ? 1.0 : saturate(between * 4.0);
        // One wide filter for both levels where it can be (`single`): the wider level's tent from two
        // levels finer, its radius narrowed to the width between the two (half of it at the lower
        // level's), not the two levels' filters blended by `between`: half the taps where shadows are
        // soft, which is most of the ground under trees (the owner's PC at 4K, 2026-12-12: the soft
        // edge was a third of the shading pass there).
        bool single = false;
        [loop] for (uint turn = 0; turn < 3; ++turn) {
            const uint level = turn == 0 ? upper : turn == 1 ? lower : own.level;
            // (A level that is the point's own is `hard`; the lower one is
            // the wider one where the width falls on a level.)
            const bool skip = settled || (turn < 2 && level <= own.level) || (turn == 1 && (lower == upper || single)) ||
                              (turn == 2 && hard >= 1.0);
            if (skip) {
                if (turn == 1 && (lower == upper || single)) {
                    soft = wider;
                }
                continue;
            }
            if (turn == 2 && near_lit >= 0.0) {
                sharp = near_lit; // (from the point's own filter's taps: shadow_filter_near)
                continue;
            }
            ShadowAt a = own;
            float reach = 0.0;
            // A wider filter's edge from the level under it where that is
            // drawn (shadow_tent), else its own level's 3 x 3 filter (with the point's
            // own push off the surface: a coarse level's own would move the
            // edge by a texel of it; a wider margin makes up for it).
            float lit = -1.0;
            float g = grown;
            if (turn < 2) {
                // (With the margin the coarser level's filter had, two of these texels each, three
                // by the slope's tangent: what casts from as near as that is the point's own filter's
                // alone (turn 2), or a small thing standing in a wide soft edge darkens it around.)
                ShadowAt fine = shadow_at(s, levels, table, view, level - 1, world, n, tangent, push, 6.0);
                fine.depth += fine.lv.texel_size * s.depth_scale;
                if (ask && fine.inside) {
                    shadow_request(s, level - 1, fine.slot);
                }
                if (fine.inside && fine.drawn) {
                    // From two levels finer where drawn (shadow_tent12), with the same margin in metres.
                    // (Not finer than the point's own level: its pages are the ones on screen asked for.)
                    if (level >= 2 && level - 2 >= own.level) {
                        ShadowAt finer = shadow_at(s, levels, table, view, level - 2, world, n, tangent, push, 12.0);
                        finer.depth += 3.0 * finer.lv.texel_size * s.depth_scale; // (the fine one's margin: one fine texel and a half more)
                        if (ask && finer.inside) {
                            shadow_request(s, level - 2, finer.slot);
                        }
                        // (The tent's reach inside the window: taps past it would be dropped.)
                        const bool room = all(finer.uv >= float2(k_shadow_tent_fine, k_shadow_tent_fine)) &&
                                          all(finer.uv < float2(k_shadow_window - k_shadow_tent_fine, k_shadow_window - k_shadow_tent_fine));
                        if (finer.inside && room && finer.drawn) {
                            // (`single`: the wider of two levels, the lower one finer than it and coarser
                            // than the point's own, with the width between them.)
                            const bool one = turn == 0 && lower != upper && lower > own.level;
                            const float radius = one ? k_shadow_tent_fine * exp2(between - 1.0) : k_shadow_tent_fine;
                            lit = shadow_tent12(finer, table, atlas, radius);
                            // (Casters grow `grow` of each level's texel: a third of the 3 x 3's weight on
                            // a texel at its middle, 1 / radius of a tent's.)
                            g = grown * 3.0 / radius;
                            single = one && lit >= 0.0;
                            if (single) {
                                over = 1.0;
                                // Over the last quarter of the step, into what the next step begins with: the
                                // tent half as wide in texels from the level one coarser, its lookup as that
                                // step's (so no line where the width passes a level). Ungrown here, each by its
                                // own texels.
                                // (Not into the search's level below: that step is the wider level's own
                                // tent, as wide as this one's at its end.)
                                const float into = upper + 1 < search.level ? saturate((between - 0.75) * 4.0) : 0.0;
                                if (into > 0.0) {
                                    ShadowAt next = shadow_at(s, levels, table, view, level - 1, world, n, tangent, push, 12.0);
                                    next.depth += 3.0 * next.lv.texel_size * s.depth_scale;
                                    if (ask && next.inside) {
                                        shadow_request(s, level - 1, next.slot);
                                    }
                                    const bool next_room = all(next.uv >= float2(k_shadow_tent_fine, k_shadow_tent_fine)) &&
                                                           all(next.uv < float2(k_shadow_window - k_shadow_tent_fine, k_shadow_window - k_shadow_tent_fine));
                                    const float other = next.inside && next_room && next.drawn ? shadow_tent12(next, table, atlas, radius * 0.5) : -1.0;
                                    if (other >= 0.0) {
                                        const float g2 = grown * 3.0 / (radius * 0.5);
                                        const float a1 = 1.0 - saturate((1.0 - lit - g) / (1.0 - g));
                                        const float a2 = 1.0 - saturate((1.0 - other - g2) / (1.0 - g2));
                                        lit = lerp(a1, a2, into);
                                        g = 0.0; // (ungrown above)
                                    }
                                }
                            }
                        }
                    }
                    if (lit < 0.0) {
                        lit = shadow_tent(fine, table, atlas, k_shadow_tent_near);
                        // (Casters grow `grow` of a finer texel; a tent puts 1 / its radius of its
                        // weight on a texel at its middle, against a third in the 3 x 3 filter.)
                        g = grown * 3.0 / k_shadow_tent_near;
                    }
                }
                if (lit < 0.0) {
                    a = shadow_at(s, levels, table, view, level, world, n, tangent, push, 3.0);
                    if (ask && a.inside) {
                        shadow_request(s, level, a.slot);
                    }
                }
            } else {
                // (As far as the wider filters' margin at least: what is
                // nearer than that they do not see.)
                const ShadowLevel top = load_shadow_level(levels, s.levels_offset, view.first + upper);
                // (And, in a giant's second search, as far as the first search's widest edge
                // is cast from: what the first softened stays as dark here.)
                reach = max(max(own.lv.texel_size, least) / s.soft, top.texel_size * (1.0 + 3.0 * tangent)) * s.depth_scale;
            }
            if (lit < 0.0) {
                if (!a.drawn) {
                    continue; // (not drawn yet: the finer answer stands)
                }
                lit = shadow_filter(s, table, atlas, level, a.level_at, a.lv, a.uv, a.slot, a.depth, false, reach, a.slope);
            }
            if (turn < 2) {
                lit = 1.0 - saturate((1.0 - lit - g) / (1.0 - g)); // (ungrown)
            }
            if (turn == 0) {
                wider = lit;
                // All lit as the point's own filter, whose texels lie inside it: so is all between.
                // All dark, whatever the point's own filter says: a gap in a crown that only the fine
                // levels draw (the wide filter's hold casters grown by their coarser texels) is no
                // sun fleck at this width. It used to stand as lit as the own filter had it, cut out
                // along that filter's texels: pale stair-stepped diamonds 20 cm across in a tree's
                // shade, with the settled dark all round them (the owner's PC, 2026-12-11,
                // DebugView::shadow_filter). (Not while the wider filter weighs next to nothing in
                // the blend, just past the width where it comes in: the narrower one's answer stands
                // there, and the wider's takes over the next quarter of a level: `over`.)
                had = true;
                // (A giant's second search, metres wide, keeps the old rule: a gap must be dark to its own filter too.)
                settled = (lit <= 0.0 && over >= 1.0 && (least < 0.0 || hard <= 0.0)) || (lit >= 1.0 && hard >= 1.0);
            } else if (turn == 1) {
                soft = lit;
            } else {
                sharp = lit;
            }
        }
        if (least < 0.0) {
            g_shadow_filter.x = (float(upper) + 1.0) * 0.125;
            g_shadow_filter.y = settled ? 1.0 : 0.0;
        }
        if (!settled || wider <= 0.0) {
            // (The narrower filter no brighter than four times the wider, where the wider was read
            // and weighs: it goes dark with it, with no step where the wider settles.)
            const float narrow = lerp(soft, min(soft, wider * 4.0), had && least < 0.0 ? over : 0.0);
            result = settled ? 0.0 : min(sharp, lerp(narrow, wider, lower == upper || single ? 1.0 : between));
            if (least > 0.0) {
                result = lerp(hard, result, saturate((width - least) / least));
            }
        }
    }
    return result;
}

// How much of the sun reaches a camera-relative point in the air, `size`
// metres across (a froxel of fog_light.slang): the finest drawn level no
// finer than it (nor than k_shadow_air_texel: the air's shadows are soft,
// and it asks for no fine pages), four taps, nothing counting that casts
// from within half its size (the air against a wall or over the ground is
// not in their shade). Its page is asked for; the previous view's page on
// the same level is taken first or stands in, and the two are mixed in a
// fade, as for sun_visibility (`old_first`).
static const float k_shadow_air_texel = 0.12; // metres

float sun_in_air_from(Shadows s, float3 world, float size, bool old_first) {
    ByteAddressBuffer levels = read_buffer(s.levels);
    ByteAddressBuffer table = read_buffer(s.table);
    ByteAddressBuffer atlas = read_buffer(s.atlas);
    const uint count = min(s.level_count, k_shadow_max_levels);
    const float across = max(size, k_shadow_air_texel);
    const uint first = min(uint(log2(max(across / s.texel, 1.0))), count - 1);
    const ShadowView current = shadow_view(s, count, false);
    const ShadowView before = shadow_view(s, count, true);
    const float3 none = float3(0.0, 0.0, 0.0);
    ShadowAt own;
    bool found = false;
    // (One way out, the loop from 0: as sun_visibility.)
    [loop] for (uint level = 0; level < count; ++level) {
        if (found || level < first) {
            continue;
        }
        const ShadowAt a = shadow_at(s, levels, table, current, level, world, none, 0.0, 1e-6, 0.0);
        if (a.inside) {
            shadow_request(s, level, a.slot);
        }
        ShadowAt b = a;
        b.inside = false;
        if (s.prev_on != 0u && (old_first || !(a.inside && a.drawn))) {
            b = shadow_at(s, levels, table, before, level, world, none, 0.0, 1e-6, 0.0);
        }
        const bool have_a = a.inside && a.drawn;
        const bool have_b = b.inside && b.drawn;
        if (have_b && (old_first || !have_a)) {
            own = b;
            found = true;
        } else if (have_a) {
            own = a;
            found = true;
        }
    }
    float lit = 1.0;
    if (found) {
        const float depth = own.depth + 0.5 * across * s.depth_scale;
        const float2 start = own.uv - 0.5;
        const int2 base = int2(floor(start));
        const float2 f = start - floor(start);
        float sum = 0.0;
        float weight = 0.0;
        [unroll] for (int j = 0; j < 2; ++j) {
            [unroll] for (int i = 0; i < 2; ++i) {
                const float w = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y);
                float valid;
                const float v = shadow_tap(table, atlas, own.level_at, own.lv, base + int2(i, j), depth, 0.0, valid);
                sum += v * w * valid;
                weight += w * valid;
            }
        }
        lit = weight > 0.0 ? sum / weight : 1.0;
    }
    return lit;
}

float sun_in_air(Shadows s, float3 world, float size) {
    if (s.level_count == 0u) {
        return 1.0;
    }
    // (The previous view first until the current one is whole, then both mixed: Shadows::current_weight.)
    const bool both = s.prev_on != 0u && s.current_weight > 0.0 && s.current_weight < 1.0;
    float lit = 0.0;
    [loop] for (uint turn = 0; turn < (both ? 2u : 1u); ++turn) {
        const bool old_first = s.prev_on != 0u && s.current_weight < 1.0 && turn == 0u;
        const float share = !both ? 1.0 : turn == 0u ? 1.0 - s.current_weight : s.current_weight;
        lit += share * sun_in_air_from(s, world, size, old_first);
    }
    return lit;
}

// How much of the sun reaches a camera-relative point with normal `n`
// (unit) and sun direction `l`, whose pixel covers `pixel_size` metres.
// `soften`: its shadows' edges widen with distance (shadow_soften); not for
// what is too fine or too many to show it (hair strands, particles).
// `old_first`: the previous view's page on a level is taken before the
// current's (while the current view is being drawn, and as the one faded
// from); else the current's first, the previous standing in.
float sun_visibility_from(Shadows s, float3 world, float3 n, float3 l, float pixel_size, bool soften, bool old_first,
                          bool full = true, float steepest = 4.0) {
    ByteAddressBuffer levels = read_buffer(s.levels);
    ByteAddressBuffer table = read_buffer(s.table);
    ByteAddressBuffer atlas = read_buffer(s.atlas);
    const uint count = min(s.level_count, k_shadow_max_levels);
    // No finer than the pixel: a texel of about the pixel's size.
    const float wanted = log2(max(pixel_size / s.texel, 1.0));
    const uint first = min(uint(wanted), count - 1);
    const float n_dot_l = saturate(dot(n, l));
    const float tangent = min(sqrt(max(1.0 - n_dot_l * n_dot_l, 0.0)) / max(n_dot_l, 1e-3), steepest);
    const ShadowView current = shadow_view(s, count, false);
    const ShadowView before = shadow_view(s, count, true);
    // Where the view asked first is looked up: leant to the real sun
    // (shadow_lean). The other one, which only stands in where the first
    // has no page, as drawn. Not what faces away from the sun, nor what is
    // too fine to show it (`soften`).
    const float3 here = world;
    float3 world_before = here;
    if (soften && n_dot_l > 0.0) {
        if (old_first) {
            world_before = shadow_lean(s, levels, table, atlas, before, count, first, here, n, l, tangent, false);
        } else {
            world = shadow_lean(s, levels, table, atlas, current, count, first, here, n, l, tangent, true);
        }
    }
    // The finest level from `first` whose page is drawn, in the current
    // view or, where that one is not drawn yet, the previous view's page on
    // the same level (before a coarser level is tried). One way out, the
    // loop from 0 (as sun_thickness, and why).
    ShadowAt own;
    bool found = false;
    bool previous = false;
    for (uint level = 0; level < count; ++level) {
        if (found || level < first) {
            continue;
        }
        const ShadowAt a = shadow_at(s, levels, table, current, level, world, n, tangent, 0.0, 0.0, true);
        if (a.inside) {
            shadow_request(s, level, a.slot); // (always in the current view: it is the one being drawn)
        }
        const bool have_a = a.inside && a.drawn;
        ShadowAt b = a;
        b.inside = false;
        if (s.prev_on != 0u && (old_first || !have_a)) {
            b = shadow_at(s, levels, table, before, level, world_before, n, tangent, 0.0, 0.0, true);
        }
        const bool have_b = b.inside && b.drawn;
        if (have_a) {
            // The next level up is asked for too, so a fallback stays there for
            // when this page is drawn again (a new sun: coarse levels first).
            if (level + 1 < count) {
                const ShadowLevel up = load_shadow_level(levels, s.levels_offset, level + 1);
                const float2 up_uv = (float2(dot(world, s.x), dot(world, s.y)) - up.origin) / up.texel_size;
                if (all(up_uv >= float2(0.0, 0.0)) && all(up_uv < float2(k_shadow_window, k_shadow_window))) {
                    shadow_request(s, level + 1, shadow_slot(up, int2(floor(up_uv))));
                }
            }
        }
        if (have_b && (old_first || !have_a)) {
            own = b;
            found = true;
            previous = true;
        } else if (have_a) {
            own = a;
            found = true;
        }
    }
    float lit = 1.0;
    if (found) {
        const uint search = shadow_search_level(s, count);
        const bool soft_here = soften && s.soft > 0.0 && n_dot_l > 0.0 && search > own.level;
        // What casts from near enough to keep a sharp edge (shadow_soften's `sharp`): as far along the
        // light as an edge under a texel of the finest level is cast from, the same in metres at every
        // level (it used to be a texel of the point's own level: 4 to 16 times as far a few steps off,
        // where whole lower crowns kept sharp blocky shadows inside their soft shade, the owner's PC,
        // 2026-12-12), and at least as far as the wider filters' margin (what is nearer than that
        // they do not see). From the own filter's taps (one filter, not two).
        float near_lit = -1.0;
        if (soft_here) {
            const float margin = s.texel * exp2(float(search) - 1.0) * (1.0 + 3.0 * tangent);
            const float reach = max(s.texel / s.soft, margin) * s.depth_scale;
            lit = shadow_filter_near(s, table, atlas, own.level, own.level_at, own.lv, own.uv, own.slot, own.depth, own.slope, !previous,
                                     reach, near_lit);
            // (Close enough for the finest texel to show: less and less from a pixel as wide as it to one
            // half as wide again; coarser levels are only looked up where their texels are under a pixel.
            // By `lit` alone: `near_lit` lies between 0 and 1 all through a shadow cast from about `reach`.)
            const float shows = saturate(3.0 - 2.0 * pixel_size / s.texel);
            if (shows > 0.0 && lit > 0.0 && lit < 1.0) {
                shadow_edge(own, table, atlas, reach, shows, lit, near_lit);
            }
        } else if (full) {
            lit = shadow_filter(s, table, atlas, own.level, own.level_at, own.lv, own.uv, own.slot, own.depth, !previous, 0.0, own.slope);
        } else {
            lit = shadow_bilinear(table, atlas, own.level_at, own.lv, own.uv, own.depth, own.slope);
        }
        if (soft_here) {
            const float push = own.lv.texel_size * 1.5;
            ShadowAt far_at = shadow_at(s, levels, table, current, search, world, n, tangent, push, 3.0);
            // (Asked for in the current view whichever stands in, so it is
            // there when the point's own page is.)
            if (far_at.inside) {
                shadow_request(s, search, far_at.slot);
            }
            if (previous) {
                far_at = shadow_at(s, levels, table, before, search, world_before, n, tangent, push, 3.0);
            }
            if (far_at.inside && far_at.drawn) {
                ShadowView use = current;
                float3 from = world;
                if (previous) {
                    use = before;
                    from = world_before;
                }
                lit = shadow_soften(s, levels, table, atlas, use, own, far_at, from, n, tangent, lit, !previous,
                                    k_shadow_soft_reach, -1.0, near_lit);
            }
        }
        // Under a giant: her edge, from far above (see k_shadow_soft_most).
        const float giant = soften && s.soft > 0.0 && n_dot_l > 0.0 ? shadow_giant_reach(s, previous ? world_before : world) : 0.0;
        const uint high = shadow_giant_level(s, count, giant);
        if (giant > 0.0 && high > search && high > own.level) {
            const float push = own.lv.texel_size * 1.5;
            ShadowAt far_at = shadow_at(s, levels, table, current, high, world, n, tangent, push, 3.0);
            if (far_at.inside) {
                shadow_request(s, high, far_at.slot);
            }
            if (previous) {
                far_at = shadow_at(s, levels, table, before, high, world_before, n, tangent, push, 3.0);
            }
            if (far_at.inside && far_at.drawn) {
                ShadowView use = current;
                float3 from = world;
                if (previous) {
                    use = before;
                    from = world_before;
                }
                lit = shadow_soften(s, levels, table, atlas, use, own, far_at, from, n, tangent, lit, !previous, giant,
                                    k_shadow_soft_reach);
            }
        }
    }
    return lit;
}

// `full`: the 3 x 3 filter (else 2 x 2, with no soft edge: an edge pixel's other surfaces).
// `steepest`: the most depth slack a lookup takes for a surface slanted from the sun, in its
// texels per texel across (sun_visibility_from's tangent; skin's more: resolve.slang).
float sun_visibility(Shadows s, float3 world, float3 n, float3 l, float pixel_size, bool soften = true, bool full = true,
                     float steepest = 4.0) {
    g_shadow_search = float3(0.0, 0.0, 0.0); // (this lookup's alone)
    g_shadow_filter = float3(0.0, 0.0, 0.0);
    if (s.level_count == 0u) {
        return 1.0;
    }
    // The previous view first until the current one is whole, then both
    // mixed as the current fades in (Shadows::current_weight); with no
    // previous view, the current alone: one lookup but during a fade.
    const bool both = s.prev_on != 0u && s.current_weight > 0.0 && s.current_weight < 1.0;
    float lit = 0.0;
    [loop] for (uint turn = 0; turn < (both ? 2u : 1u); ++turn) {
        const bool old_first = s.prev_on != 0u && s.current_weight < 1.0 && turn == 0u;
        const float share = !both ? 1.0 : turn == 0u ? 1.0 - s.current_weight : s.current_weight;
        lit += share * sun_visibility_from(s, world, n, l, pixel_size, soften && full, old_first, full, steepest);
    }
    return lit;
}

// The sun's path through what lies before a camera-relative point with
// normal `n` (unit) on one level of a view (its axes `x`, `y`, `z` and depth
// offset; `index`: the level's index in the levels and table, past the
// current view's for the previous one): from the nearest surface the page
// holds to the point, metres (bilinear between four taps). Looked up a
// texel and a half into the surface (so an edge's taps land on it, not
// past it), its depth taken at the point itself, and the sideways part of
// that push put back (on a slant the push moves the lookup to where the
// nearer surface is further along: without it, slanted thin skin would
// read as no thickness at all). Taps that hold nothing, or what lies well
// beyond the point, are left out of the four. -2: the page is not drawn;
// -1: not known (all four left out: lit straight on).
float sun_thickness_on(Shadows s, ByteAddressBuffer levels, ByteAddressBuffer table, ByteAddressBuffer atlas,
                       uint index, float3 x, float3 y, float3 z, float depth_offset, float3 world, float3 n) {
    const ShadowLevel lv = load_shadow_level(levels, s.levels_offset, index);
    const float push = lv.texel_size * 1.5;
    const float3 p = world - n * push;
    const float2 uv = (float2(dot(p, x), dot(p, y)) - lv.origin) / lv.texel_size;
    if (any(uv < float2(2.0, 2.0)) || any(uv >= float2(k_shadow_window - 2, k_shadow_window - 2))) {
        return -2.0;
    }
    const uint level_at = s.table_offset + (index * 256) * 4;
    const float2 start = uv - 0.5;
    const int2 base = int2(floor(start));
    const float2 f = start - floor(start);
    const float depth = 0.5 - dot(world, z) * s.depth_scale + depth_offset;
    // z points away from the sun: c is how squarely the shade side faces away.
    const float c = saturate(dot(n, z));
    // (At most two pushes: near a thin part's rim a bigger one would take
    // a surface well behind the point for the part's own.)
    const float slant = min(push * (1.0 - c * c) / max(c, 0.2), 2.0 * push);
    float sum = 0.0;
    float weight = 0.0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const int2 d = int2(k & 1u, k >> 1u);
        const int2 texel = base + d;
        const uint entry = table.Load(level_at + shadow_slot(lv, texel) * 4);
        if (entry == k_shadow_no_page || (entry & k_shadow_drawn_bit) == 0u) {
            return -2.0;
        }
        const uint2 local = uint2(texel) % k_shadow_texels;
        const uint at = (entry & 0xFFFFu) * (k_shadow_texels * k_shadow_texels) + local.y * k_shadow_texels + local.x;
        const float stored = asfloat(atlas.Load(at * 4));
        // Nothing held (0): nothing in the way, not even the surface. Such
        // a tap (past the edge of what stands in front) is left out and the
        // others weighed up, as light_thickness does: one of four made a
        // thin part's pixel "not known" along every edge the page's texels
        // drew.
        const float raw = (stored - depth) / s.depth_scale + slant;
        const float wk = (d.x != 0 ? f.x : 1.0 - f.x) * (d.y != 0 ? f.y : 1.0 - f.y);
        if (stored > 0.0 && raw >= -2.0 * lv.texel_size) {
            sum += max(raw, 0.0) * wk;
            weight += wk;
        }
    }
    return weight > 1e-3 ? sum / weight : -1.0;
}

// How far the sun's light goes through whatever is between the sun and a
// camera-relative point with normal `n` (unit), in metres
// (sun_thickness_on), on the finest level its pixel needs whose page is
// drawn, in the view that shows most (the previous one until the current
// is half faded in: Shadows::current_weight), the other's page on a level
// standing in where that one's is not drawn (no pages are asked for
// here: sun_visibility asks for the same). -1: not known.
float sun_thickness(Shadows s, float3 world, float3 n, float pixel_size) {
    if (s.level_count == 0u) {
        return -1.0;
    }
    ByteAddressBuffer levels = read_buffer(s.levels);
    ByteAddressBuffer table = read_buffer(s.table);
    ByteAddressBuffer atlas = read_buffer(s.atlas);
    const uint count = min(s.level_count, k_shadow_max_levels);
    const float wanted = log2(max(pixel_size / s.texel, 1.0));
    const uint first = min(uint(wanted), count - 1);
    // One way out, the loop from 0: starting at `first` and returning from
    // inside read as no thickness at all on the software adapter (the same
    // lookups, called on their own, were right).
    float result = -1.0;
    bool found = false;
    for (uint level = 0; level < count; ++level) {
        if (found || level < first) {
            continue;
        }
        // (The view that shows most first: the previous until the current is half faded in.)
        const bool old_first = s.prev_on != 0u && s.current_weight < 0.5;
        float t = -2.0;
        [loop] for (uint turn = 0; turn < 2; ++turn) {
            if (t != -2.0 || ((turn == 0u) == old_first && s.prev_on == 0u)) {
                continue;
            }
            if ((turn == 0u) == old_first) {
                t = sun_thickness_on(s, levels, table, atlas, count + level, s.prev_x, s.prev_y, s.prev_z,
                                     s.prev_depth_offset, world, n);
            } else {
                t = sun_thickness_on(s, levels, table, atlas, level, s.x, s.y, s.z, s.depth_offset, world, n);
            }
        }
        if (t != -2.0) {
            result = t;
            found = true;
        }
    }
    return result;
}
