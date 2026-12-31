// Local lights (src/lights.h), for shading: lamps binned on the CPU into
// the view's clusters, 16 x 9 screen tiles by 24 slices of depth spaced
// evenly in log depth. A pixel finds its cluster and walks the lights
// listed there; resolve.slang lights the surface with each.
#pragma once
#include "common.slang"

static const uint k_light_columns = 16;
static const uint k_light_rows = 9;
static const uint k_light_slices = 24;
static const uint k_light_bytes = 112; // gpu::Light

struct LocalLights {
    uint buffer;   // lights, clusters and entries (count 0: none)
    uint count;
    uint lights;   // byte offsets in it
    uint clusters; // u32 first entry, u32 count per cluster
    uint entries;  // u32 light index each
    float near_depth;
    float scale;   // slice = floor(log2(depth / near_depth) * scale)
    uint shadows;  // byte offset of the LightShadow records
    uint atlas;    // read descriptor of the shadow tiles (atlas_on 0: none)
    uint atlas_on;
};

struct LocalLight {
    float3 position; // camera-relative
    float range;
    float3 color;    // colour x intensity
    float source_radius;
    float3 direction;
    float spot_scale; // cone: saturate(dot(-l, direction) * spot_scale + spot_offset)^2
    float spot_offset;
    uint shadow;      // 0: none; else 1 + its LightShadow's index
    float half_width; // rect (> 0): a panel at `position` facing `direction`
    float half_height;
    float3 right;     // rect: along its width
    bool boxed;       // it lights nothing outside its lit box (src/local_shadows.h's bound):
    float3 box_lo;    // ...from the light
    float3 box_hi;
};

LocalLight load_light(ByteAddressBuffer b, uint at) {
    const float4 a = asfloat(b.Load4(at));
    const float4 c = asfloat(b.Load4(at + 16));
    const float4 d = asfloat(b.Load4(at + 32));
    LocalLight l;
    l.position = a.xyz;
    l.range = a.w;
    l.color = c.xyz;
    l.source_radius = c.w;
    l.direction = d.xyz;
    l.spot_scale = d.w;
    const uint4 tail = b.Load4(at + 48);
    l.spot_offset = asfloat(tail.x);
    l.shadow = tail.y;
    l.half_width = asfloat(tail.z);
    l.half_height = asfloat(tail.w);
    l.right = asfloat(b.Load3(at + 64));
    l.boxed = b.Load(at + 76) != 0u;
    l.box_lo = asfloat(b.Load3(at + 80));
    l.box_hi = asfloat(b.Load3(at + 92));
    return l;
}

// False where a light with a lit box cannot reach (`to_light`: from the point to it): its
// shadow tiles found nothing it lights there (lights part L7). Shading so never leaks it
// through walls past the box, shadowed or not (its faces not drawn yet, or no room for them).
bool light_boxed_in(LocalLight light, float3 to_light) {
    if (!light.boxed) {
        return true;
    }
    const float3 d = -to_light;
    return all(d >= light.box_lo) && all(d <= light.box_hi);
}

bool light_is_rect(LocalLight light) {
    return light.half_width > 0.0;
}

// The light's spread by direction, towards `l` (from the lit point to the
// light): a spot's cone (squared, as it has always been), a rect's face
// (Lambert: none behind it), 1 all round for a point light.
float light_cone(LocalLight light, float3 l) {
    const float c = saturate(dot(-l, light.direction) * light.spot_scale + light.spot_offset);
    return light_is_rect(light) ? c * saturate(dot(-l, light.direction)) : c * c;
}

// Shadows (src/local_shadows.h): a spot's one tile, a point light's six
// (+x, -x, +y, -y, +z, -z), 256 x 256 depths each for a light near the
// camera and 128 x 128 for one far from it (near / distance along the
// face's axis, larger nearer; 0 nothing). A light's faces follow one
// another in the atlas from its first quarter tile (128 x 128 words).
static const uint k_light_shadow_quarter = 128 * 128;
static const uint k_light_shadow_bytes = 48; // gpu::LightShadow

// Where a camera-relative point `d` from a shadowed light (d = world -
// position) falls in its tiles: the tile, the texel position (texel
// centres at whole numbers), and its depth there (near / along). False:
// not in a drawn face (or nearer than its near plane, or outside a spot's
// tile). `push`: moved along `push_n` by that many texels first (off the
// surface: no acne; or into it).
struct LightTexel {
    uint first; // the face's first word in the atlas
    uint size;  // texels across it
    float2 p;
    float receiver;
    float lifted; // the same with the surface's plane half a texel further out: for a filter's outer taps
    float2 slope; // the receiver's change a texel across the tile, along the plane through it facing `push_n`
    float near_dist;
    float along; // the point's distance along the face's axis (before the push)
    float texel; // a texel's size there, metres
    float3 d;    // the point from where the faces were drawn (a moving light's are a frame or two old)
};

bool light_texel(LocalLights ls, ByteAddressBuffer b, LocalLight light, float3 d, float3 push_n, float push,
                 out LightTexel o) {
    o.first = 0u;
    o.size = 1u;
    o.p = float2(0.0, 0.0);
    o.receiver = 0.0;
    o.lifted = 0.0;
    o.slope = float2(0.0, 0.0);
    o.along = 0.0;
    o.texel = 0.0;
    o.d = d;
    const uint at = ls.shadows + (light.shadow - 1u) * k_light_shadow_bytes;
    const float4 a = asfloat(b.Load4(at));
    const float4 turned = asfloat(b.Load4(at + 16));
    const float4 from = asfloat(b.Load4(at + 32));
    const uint size = clamp((asuint(a.y) >> 16) & 1023u, 1u, 256u);
    d -= from.yzw;
    o.d = d;
    const float near_dist = a.x;
    o.near_dist = near_dist;
    const uint tile = asuint(a.y) & 0xffffu;
    const uint drawn = asuint(a.y) >> 26;
    const float tan_half = a.z;
    uint face = 0;
    float3 forward = float3(turned.zw, from.x);
    float3 right = float3(a.w, turned.xy);
    if (light.spot_scale <= 0.0) {
        // A point light: the cube face its major axis points through.
        const float3 m = abs(d);
        if (m.x >= m.y && m.x >= m.z) {
            face = d.x >= 0.0 ? 0u : 1u;
            forward = float3(d.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
            right = float3(0.0, 0.0, 1.0);
        } else if (m.y >= m.z) {
            face = d.y >= 0.0 ? 2u : 3u;
            forward = float3(0.0, d.y >= 0.0 ? 1.0 : -1.0, 0.0);
            right = float3(1.0, 0.0, 0.0);
        } else {
            face = d.z >= 0.0 ? 4u : 5u;
            forward = float3(0.0, 0.0, d.z >= 0.0 ? 1.0 : -1.0);
            right = float3(1.0, 0.0, 0.0);
        }
    }
    if (((drawn >> face) & 1u) == 0u) {
        return false; // not drawn yet
    }
    float along = dot(d, forward);
    if (along <= near_dist) {
        return false;
    }
    const float texel = 2.0 * tan_half * along / float(size);
    o.along = along;
    o.texel = texel;
    d += push_n * (push * texel);
    along = dot(d, forward);
    if (along <= near_dist) {
        return false;
    }
    const float3 up = cross(right, forward);
    const float x = dot(d, right) / (along * tan_half);
    const float y = dot(d, up) / (along * tan_half);
    if (abs(x) > 1.0 || abs(y) > 1.0) {
        return false; // outside the tile (a spot's cone ends before)
    }
    o.first = tile * k_light_shadow_quarter + face * size * size;
    o.size = size;
    o.p = float2(0.5 + 0.5 * x, 0.5 - 0.5 * y) * float(size) - 0.5;
    o.receiver = near_dist / along;
    // (The plane n.q = c holds near / along = near * n.(forward + x right + y up) / c. Tiles' y runs down.
    // Limited to a texel's slope of 1 in 4: a plane the light runs along would take any depth.)
    const float c = abs(dot(d, push_n));
    const float lift = c > 5.5 * texel ? c / (c - 0.5 * texel) : 1.1;
    const float2 across = float2(dot(push_n, right), -dot(push_n, up)) * (2.0 * tan_half * near_dist / float(size));
    o.lifted = o.receiver * lift;
    o.slope = across * (lift / (dot(d, push_n) < 0.0 ? min(-c, -1e-4) : max(c, 1e-4)));
    o.slope *= min(1.0, 0.25 * o.receiver / max(length(o.slope), 1e-12));
    return true;
}

// Four neighbours along a row of a face's tile (its side's texel again past the side).
float4 light_shadow_four(ByteAddressBuffer atlas, LightTexel t, int2 texel) {
    const int last = int(t.size) - 1;
    const uint row = t.first + uint(clamp(texel.y, 0, last)) * t.size;
    const int first = clamp(texel.x, 0, last - 3);
    const float4 four = asfloat(atlas.Load4((row + uint(first)) * 4));
    if (first == texel.x) {
        return four;
    }
    const int4 at = clamp(texel.x + int4(0, 1, 2, 3), 0, last) - first;
    return float4(four[at.x], four[at.y], four[at.z], four[at.w]);
}

// Round a texel, where light_shadow looks whether an edge's soft part reaches it.
static const int2 k_light_ring[8] = {int2(5, 1), int2(4, 4), int2(0, 5), int2(-3, 4), int2(-4, 0), int2(-3, -3), int2(1, -4), int2(4, -3)};

// How much of a shadowed light reaches `world` (camera-relative) on a surface
// facing `surface_n`: 1 lit, 0 shadowed.
// Moved off the surface by about a texel and a half (no acne).
// An edge runs straight, without the tile's stairs: 3 x 3 filtered taps find it, 12 x 12 texels
// draw it (shadow_edge_lit, common.slang). Both hold a texel against the surface's own depth
// there (lifted by half a texel more) where that is nearer the lamp: near / along runs straight over
// a tile, so exact on a flat face; not where it is further: past a wall's foot the tile holds the
// floor, which would stand over the wall carried on down. Lit only where a texel within one and a
// half is as far as the point itself: a floor carried on under a wall would let the light through
// (and lamp_bounds.slang counts on it). 4 loads of four texels, 40 at an edge.
// `pixel`: a pixel's size there, metres. Where a texel covers less, and with none given (the air,
// drops, hair strands: no edge shows), the four nearest taps alone, bilinearly.
float light_shadow(LocalLights ls, ByteAddressBuffer b, LocalLight light, float3 world, float3 surface_n, float pixel = 1e9) {
    LightTexel t;
    if (!light_texel(ls, b, light, world - light.position, surface_n, 1.5, t)) {
        return 1.0; // not drawn yet, or outside it: lit
    }
    ByteAddressBuffer atlas = read_buffer(ls.atlas);
    const float4 ones = float4(1.0, 1.0, 1.0, 1.0);
    const float4 none = float4(0.0, 0.0, 0.0, 0.0);
    const int2 base = int2(floor(t.p));
    const float2 w = t.p - float2(base);
    const float shows = saturate(3.0 - 3.0 * pixel / t.texel); // (all from one and a half pixels on)
    // How wide the lamp itself is, in the tile's texels at the point: an edge's width is this times how much
    // further the point is than what casts it. (Less than a pixel: hard edges all.)
    const float bulb = pixel < 1e8 && 2.0 * light.source_radius > pixel ? 2.0 * light.source_radius / t.texel : 0.0;
    if (shows <= 0.0 && bulb <= 0.0) {
        const float4 above = select(light_shadow_four(atlas, t, base) <= t.receiver * 1.0005, ones, none);
        const float4 below = select(light_shadow_four(atlas, t, base + int2(0, 1)) <= t.receiver * 1.0005, ones, none);
        return lerp(lerp(above.x, above.y, w.x), lerp(below.x, below.y, w.x), w.y);
    }
    const float4 x = float4(-1.0, 0.0, 1.0, 2.0) - w.x;
    const float4 wx = float4(1.0 - w.x, 1.0, 1.0, w.x);     // (3 x 3 filtered taps)
    const float4 close = max(1.5 - abs(x), 0.0);
    float hard = 0.0;
    float seen = 0.0;
    [unroll] for (int j = -1; j <= 2; ++j) {
        const float y = float(j) - w.y;
        const float4 stored = light_shadow_four(atlas, t, base + int2(-1, j));
        const float4 lit = select(stored <= (t.lifted + max(x * t.slope.x + y * t.slope.y, 0.0)) * 1.0005, ones, none);
        const float4 plain = select(stored <= t.receiver * 1.0005, ones, none);
        hard += dot(lit, wx) * (j == -1 ? 1.0 - w.y : (j == 2 ? w.y : 1.0));
        seen += dot(plain, close) * max(1.5 - abs(y), 0.0);
    }
    hard /= 9.0;
    // All lit or none: so at a ring round it too, else it is in an edge's soft part.
    bool in_edge = hard > 0.001 && hard < 0.999;
    if (!in_edge && bulb > 0.25) {
        [loop] for (uint k = 0; k < 8 && !in_edge; ++k) {
            const float2 to = float2(k_light_ring[k]);
            const int2 at = clamp(base + k_light_ring[k], int2(0, 0), int2(int(t.size) - 1, int(t.size) - 1));
            const float stored = asfloat(atlas.Load((t.first + uint(at.y) * t.size + uint(at.x)) * 4));
            const bool lit = stored <= (t.lifted + max(dot(to - w, t.slope), 0.0)) * 1.0005;
            in_edge = lit != (hard >= 0.999);
        }
    }
    if (!in_edge) {
        return seen <= 0.0 || hard <= 0.001 ? 0.0 : min(1.0, 4.0 * seen);
    }
    uint rows[12];
    float2 casts = float2(0.0, 0.0); // what stands before the point: its depths summed, and how many
    [loop] for (int v = 0; v < 12; ++v) {
        const float y = float(v) - 5.0 - w.y;
        rows[v] = 0u;
        [loop] for (int u = 0; u < 12; u += 4) {
            const float4 across = float(u) - 5.0 + float4(0.0, 1.0, 2.0, 3.0) - w.x;
            const float4 stored = light_shadow_four(atlas, t, base + int2(u, v) - 5);
            const bool4 lit = stored <= (t.lifted + max(across * t.slope.x + y * t.slope.y, 0.0)) * 1.0005;
            rows[v] |= shadow_edge_bits(lit) << uint(u);
            casts += float2(dot(select(lit, none, stored), ones), dot(select(lit, none, ones), ones));
        }
    }
    // The edge's half width (a tent as wide as a round bulb's shadow is), texels: by how much nearer the lamp
    // what casts it is (near / along: the depths' ratio). No wider than what was read.
    const float reach = min(0.6 * bulb * max(casts.x / max(casts.y, 1.0) / t.receiver - 1.0, 0.0), 5.5);
    const float soft = casts.y > 0.0 ? saturate(reach - 1.0) : 0.0;
    float sharp = 0.0;
    if (soft < 1.0) {
        sharp = min(lerp(hard, shadow_edge_mix(hard, shadow_edge_lit(rows, w)), max(shows, 0.0)), 4.0 * seen);
    }
    if (soft <= 0.0) {
        return sharp;
    }
    float2 sum = float2(0.0, 0.0);
    [loop] for (int j = 0; j < 12; ++j) {
        const float wy = max(reach - abs(float(j) - 5.0 - w.y), 0.0);
        [loop] for (int u = 0; u < 12; u += 4) {
            const float4 wx = max(reach - abs(float(u) - 5.0 + float4(0.0, 1.0, 2.0, 3.0) - w.x), 0.0) * wy;
            sum += float2(dot(wx, float4((rows[j] >> (uint(u) + uint4(0u, 1u, 2u, 3u))) & 1u)), dot(wx, ones));
        }
    }
    return lerp(sharp, sum.x / max(sum.y, 1e-6), soft);
}

// How far light from a shadowed light goes through whatever is between it
// and `world` (camera-relative, on a surface facing `surface_n`), in
// metres: the distance along the ray from the nearest surface the tile
// holds to the point (bilinear between four taps), looked up a texel
// and a half into the surface (so an edge's taps land on it, not past
// it), with the sideways part of that push put back (shadow_pages.slang's
// sun_thickness_on says why). Taps that hold nothing, or what lies well
// beyond the point, are left out of the four. -1: not known (not drawn,
// outside, or all four taps left out: lit straight on).
float light_thickness(LocalLights ls, ByteAddressBuffer b, LocalLight light, float3 world, float3 surface_n) {
    LightTexel t;
    if (!light_texel(ls, b, light, world - light.position, -surface_n, 1.5, t)) {
        return -1.0;
    }
    const float along = t.along;
    // Along the face's axis to along the ray.
    const float to_ray = length(t.d) / along;
    const float c = saturate(dot(surface_n, normalize(t.d)));
    const float slant = min(1.5 * t.texel * (1.0 - c * c) / max(c, 0.2), 3.0 * t.texel);
    const int2 i = int2(floor(t.p));
    const float2 w = t.p - floor(t.p);
    ByteAddressBuffer atlas = read_buffer(ls.atlas);
    float sum = 0.0;
    float weight = 0.0;
    [unroll] for (uint k = 0; k < 4; ++k) {
        const int2 d = int2(k & 1u, k >> 1u);
        const int2 q = clamp(i + d, int2(0, 0), int2(t.size - 1, t.size - 1));
        const float stored = asfloat(atlas.Load((t.first + uint(q.y) * t.size + uint(q.x)) * 4));
        const float raw = (along - t.near_dist / max(stored, 1e-20)) * to_ray + slant;
        // A tap past the edge of what stands in front (or on nothing) is
        // left out, the others weighed up: one such tap of four made a
        // thin part's whole pixel "not known", and an ear lit by a lamp
        // beside it glowed in hard blotches along the edges its tile's
        // texels drew (the owner's PC, 2026-12-24).
        const float wk = (d.x != 0 ? w.x : 1.0 - w.x) * (d.y != 0 ? w.y : 1.0 - w.y);
        if (stored > 0.0 && raw >= -2.0 * t.texel) {
            sum += max(raw, 0.0) * wk;
            weight += wk;
        }
    }
    // (A tap's weight can be 0 where the point sits on a texel's middle.)
    return weight > 1e-3 ? sum / weight : -1.0;
}

// The pixel's cluster: its first entry and how many (count 0: none, or
// past the last slice).
uint2 light_cluster(LocalLights ls, ByteAddressBuffer b, float2 position, float width, float height, float depth) {
    float slice = 0.0;
    if (depth > ls.near_depth) {
        slice = floor(log2(depth / ls.near_depth) * ls.scale);
    }
    if (slice >= float(k_light_slices)) {
        return uint2(0, 0);
    }
    const uint x = min(uint(position.x * float(k_light_columns) / width), k_light_columns - 1);
    const uint y = min(uint(position.y * float(k_light_rows) / height), k_light_rows - 1);
    const uint cluster = (uint(slice) * k_light_rows + y) * k_light_columns + x;
    return b.Load2(ls.clusters + cluster * 8);
}

// How much of a light reaches `world` from direction `l` (unnormalized
// `to_light`): the windowed inverse square, softened by the source's size,
// and the spot's cone.
float light_falloff(LocalLight light, float3 to_light, float3 l) {
    const float d2 = dot(to_light, to_light);
    const float r2 = light.range * light.range;
    const float q = d2 / r2;
    const float window = saturate(1.0 - q * q);
    const float falloff = window * window / (d2 + light.source_radius * light.source_radius);
    return falloff * light_cone(light, l);
}

// The range's window alone (a rect's light ends there too).
float light_window(LocalLight light, float d2) {
    const float q = d2 / (light.range * light.range);
    const float window = saturate(1.0 - q * q);
    return window * window;
}

// --- Rect lights: linearly transformed cosines (Heitz, Dupuy, Hill and
// Neubelt 2016). The panel's four corners, carried into the space where
// the surface's GGX lobe is a plain cosine, are integrated in closed form
// (the polygon's vector form factor, edge by edge, then the horizon's
// clip as the clipped sphere approximates it; Hill and Heitz 2016). The
// lobe's transform and its Fresnel split come from the LTC table (src/ltc.h):
// 64 x 64 points of 8 floats, by perceptual roughness and sqrt(1 - n.v).
static const uint k_ltc_size = 64;

struct LtcFit {
    float4 m;       // the inverse transform's free entries: its first column's x, z, its third's x, z
    float2 fresnel; // specular colour = f0 * x + (1 - f0) * y
};

LtcFit ltc_lookup(ByteAddressBuffer table, uint at, float roughness, float n_dot_v) {
    const float last = float(k_ltc_size - 1u);
    const float2 p = float2(saturate(roughness), sqrt(saturate(1.0 - n_dot_v))) * last;
    const uint2 i = min(uint2(p), uint2(k_ltc_size - 2u, k_ltc_size - 2u));
    const float2 t = saturate(p - float2(i));
    const uint row = k_ltc_size * 32u;
    const uint a = at + (i.y * k_ltc_size + i.x) * 32u;
    const float4 m00 = asfloat(table.Load4(a));
    const float4 m10 = asfloat(table.Load4(a + 32u));
    const float4 m01 = asfloat(table.Load4(a + row));
    const float4 m11 = asfloat(table.Load4(a + row + 32u));
    const float2 f00 = asfloat(table.Load2(a + 16u));
    const float2 f10 = asfloat(table.Load2(a + 48u));
    const float2 f01 = asfloat(table.Load2(a + row + 16u));
    const float2 f11 = asfloat(table.Load2(a + row + 48u));
    LtcFit o;
    o.m = lerp(lerp(m00, m10, t.x), lerp(m01, m11, t.x), t.y);
    o.fresnel = lerp(lerp(f00, f10, t.x), lerp(f01, f11, t.x), t.y);
    return o;
}

// One edge's part of the vector form factor (unit vectors in): a rational
// fit of theta / sin(theta) / 2 pi, as Hill's.
float3 ltc_edge(float3 v1, float3 v2) {
    const float x = dot(v1, v2);
    const float y = abs(x);
    const float a = 0.8543985 + (0.4965155 + 0.0145206 * y) * y;
    const float b = 3.4175940 + (4.1616724 + y) * y;
    const float v = a / b;
    const float theta_sintheta = x > 0.0 ? v : 0.5 * rsqrt(max(1.0 - x * x, 1e-7)) - v;
    return cross(v1, v2) * theta_sintheta;
}

// The surface's frame for the LTC (a pixel's, the same for every rect):
// x towards the view in the surface's plane, z its normal.
float3x3 ltc_frame(float3 n, float3 v) {
    float3 t1 = v - n * dot(v, n);
    const float t1_len = length(t1);
    t1 = t1_len > 1e-5 ? t1 / t1_len : (abs(n.y) < 0.9 ? normalize(cross(float3(0.0, 1.0, 0.0), n))
                                                     : normalize(cross(n, float3(1.0, 0.0, 0.0))));
    const float3 t2 = -cross(n, t1); // (mirrored, as the fits were made: it keeps the winding's sign)
    return float3x3(t1, t2, n);
}

// World space to the lobe's cosine space: the frame, then the fit's inverse
// transform (`m`: LtcFit::m; the table's four are the matrix's columns' x
// and z, m.x and m.y the first column's).
float3x3 ltc_to_lobe(float3x3 frame, float4 m) {
    const float3x3 m_inv = float3x3(m.x, 0.0, m.z, 0.0, 1.0, 0.0, m.y, 0.0, m.w);
    return mul(m_inv, frame);
}

// What a rect sends a point at `world` through a lobe (`to_lobe`:
// ltc_to_lobe's, or ltc_frame's alone for Lambert): the form factor, 0 to 1
// (times the panel's brightness, the light). The caller has the point in
// front of the panel.
float ltc_rect(LocalLight light, float3 world, float3x3 to_lobe) {
    // The corners, counter-clockwise seen from in front.
    const float3 up = cross(light.direction, light.right);
    const float3 w = light.right * light.half_width;
    const float3 h = up * light.half_height;
    const float3 c = light.position - world;
    const float3 p0 = normalize(mul(to_lobe, c - w - h));
    const float3 p1 = normalize(mul(to_lobe, c + w - h));
    const float3 p2 = normalize(mul(to_lobe, c + w + h));
    const float3 p3 = normalize(mul(to_lobe, c - w + h));
    const float3 f = ltc_edge(p0, p1) + ltc_edge(p1, p2) + ltc_edge(p2, p3) + ltc_edge(p3, p0);
    // The horizon's clip (the clipped sphere's form factor, Hill's fit).
    const float len = length(f);
    return max((len * len + f.z) / (len + 1.0), 0.0);
}
