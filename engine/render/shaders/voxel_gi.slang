// Global illumination from the lit voxel world (src/voxel_light.h).
//
// Every filled voxel has a light word in the light pool (one u32 per voxel,
// brick after brick, beside the brick pool): the bounce and sky light
// reaching it, and whether the sun does. voxel_light.slang fills them a
// budgeted number of bricks a frame, by tracing cones from each voxel
// through the clipmap (its coarser levels serve as the cones' wider
// samples); what the cones meet is lit from those same words, so light
// bounces once more each time a brick is lit again.
//
// Shading then looks the light up at each pixel (voxel_bounce): no rays,
// no noise and nothing carried over from earlier frames, so the picture is
// as sharp moving as standing still.
//
// Light words: 9-bit R, G, B mantissas over a shared 4-bit exponent (1-15:
// m / 512 * 2^(e - 9); 0: not lit yet), then the sun bit (voxel::pack_light).
#pragma once
#include "voxel_march.slang"

static const uint k_brick_voxels = 512;

bool light_lit(uint w) { return ((w >> 27) & 15u) != 0u; }
bool light_sun(uint w) { return (w >> 31) != 0u; }

float3 unpack_light(uint w) {
    const uint e = (w >> 27) & 15u;
    if (e == 0u) {
        return float3(0.0, 0.0, 0.0);
    }
    const float scale = exp2(float(e) - 9.0) / 512.0;
    return float3(float(w & 511u), float((w >> 9) & 511u), float((w >> 18) & 511u)) * scale;
}

uint pack_light(float3 c, bool sun) {
    const float3 v = clamp(c, float3(0.0, 0.0, 0.0), float3(63.875, 63.875, 63.875)); // NaN: 0 (clamp's max(0, NaN))
    const float peak = max(v.x, max(v.y, v.z));
    uint e = 1u;
    [loop]
    while (e < 15u && peak >= exp2(float(e) - 9.0)) {
        ++e;
    }
    float scale = 512.0 / exp2(float(e) - 9.0);
    if (uint(floor(peak * scale + 0.5)) > 511u && e < 15u) {
        ++e;
        scale *= 0.5;
    }
    const uint3 m = min(uint3(floor(v * scale + 0.5)), uint3(511u, 511u, 511u)); // halves up, as std::lround
    return m.x | (m.y << 9) | (m.z << 18) | (e << 27) | (sun ? 0x80000000u : 0u);
}

// The light from the sky along a direction: the ambient light (common.slang).
float3 sky_radiance(Frame f, float3 dir) {
    return ambient_light(f, dir);
}

static const float k_gi_pi = 3.14159265;

// The light lamps give a voxel (src/voxel_lamps.h; its lamp word, beside
// its light word: `at` is pool index * 512 + voxel), over pi as the light
// word holds it. Kept apart from the light word: what the voxel sends on,
// not what pixels near it take again (the lamps light those themselves).
float3 voxel_lamp(VoxelWorld w, uint at) {
    if (w.lamps_on == 0u) {
        return float3(0.0, 0.0, 0.0); // (the descriptor is no lamp words then: never loaded)
    }
    return unpack_light(write_buffer(w.lamps).Load(at * 4));
}

// What a filled voxel sends back (diffuse, the same every way), as shading
// lights a Lambert surface: its colour times the sun over pi (if it
// reaches it) plus the light reaching it (ambient-like, as the flat sky
// colours are) and the lamps'. Not lit yet: the sky colours stand in.
float3 voxel_radiance(Frame f, uint packed, uint light, float3 lamp) {
    const float3 albedo = unpack_color(packed);
    const float3 n = unpack_normal(packed);
    if (!light_lit(light)) {
        return albedo * sky_radiance(f, n);
    }
    const float sun = light_sun(light) ? saturate(dot(n, f.sun_direction.xyz)) : 0.0;
    return albedo * (f.sun_light.rgb * (sun / k_gi_pi) + unpack_light(light) + lamp);
}

// Water's Fresnel (n 1.33) for an eye looking along `dir` down at it, and
// the sky it mirrors there.
float water_fresnel(float3 dir) {
    const float c = saturate(-dir.y);
    return 0.02 + 0.98 * pow(1.0 - c, 5.0);
}
float3 water_sky(Frame f, float3 dir) { return sky_radiance(f, float3(dir.x, abs(dir.y), dir.z)); }

// What a filled voxel sends back towards a cone looking along `dir`: its
// diffuse light; water seen from above mirrors the sky as well (what it
// mirrors taken from what comes up through it).
float3 voxel_seen(Frame f, uint packed, uint light, float3 lamp, float3 dir) {
    float3 c = voxel_radiance(f, packed, light, lamp);
    if (water_voxel(packed) && dir.y < 0.0) {
        const float fresnel = water_fresnel(dir);
        c = c * (1.0 - fresnel) + fresnel * water_sky(f, dir);
    }
    return c;
}

// The sea (Frame::sea_level). Met by a cone going down across it from
// above: deep water's colour lit by the sun and the sky overhead, and its
// mirror of the sky; nothing under it is seen. Met going up across it
// from under it: the water's glow, dimmer (the light that gets down).
static const float3 k_sea_color = float3(0.02, 0.05, 0.06); // (WaterLook's default; the seas' own looks are not in the frame)
bool sea_crossed(Frame f, float3 origin, float3 dir, float t) {
    if (f.sea_level <= k_no_sea) {
        return false;
    }
    const float y = origin.y + dir.y * t;
    return (dir.y < 0.0 && origin.y > f.sea_level && y <= f.sea_level) ||
           (dir.y > 0.0 && origin.y < f.sea_level && y >= f.sea_level);
}
float3 sea_seen(Frame f, float3 dir) {
    const float sun = saturate(f.sun_direction.y);
    const float3 glow = k_sea_color * (f.sun_light.rgb * (sun / k_gi_pi) + sky_radiance(f, float3(0.0, 1.0, 0.0)));
    if (dir.y > 0.0) {
        return glow * 0.5; // from under the sea: what reaches back down through it
    }
    const float fresnel = water_fresnel(dir);
    return glow * (1.0 - fresnel) + fresnel * water_sky(f, dir);
}

// The voxel at a camera-relative point on the finest level from `min_level`
// up whose window holds it (a slot not built yet: the next coarser level).
// False past the coarsest window. `level` is the level looked at; `index`
// and `voxel` place a filled one (pool index, voxel in the brick), `centre`
// its centre (camera-relative).
bool voxel_at(VoxelWorld w, ByteAddressBuffer levels, ByteAddressBuffer pool, ByteAddressBuffer table, float3 p,
              uint min_level, out uint level, out bool filled, out uint index, out uint voxel, out float3 centre) {
    centre = p;
    level = 0u;
    filled = false;
    index = k_no_brick;
    voxel = 0u;
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const uint count = min(w.level_count, k_max_levels);
    for (uint i = min_level; i < count; ++i) {
        const Level l = load_level(levels, w.levels_offset, i);
        const int3 b = int3(floor((p - l.origin) / l.brick_size));
        if (any(b < int3(0, 0, 0)) || any(b >= int3(n, n, n))) {
            continue;
        }
        const uint found = table.Load((i * slots + slot_of(l.brick + b, n)) * 4);
        if (found == k_unbuilt) {
            continue;
        }
        level = i;
        if (found == k_no_brick) {
            return true;
        }
        const float size = l.brick_size / 8.0;
        const float3 brick_min = l.origin + float3(b) * l.brick_size;
        const int3 v = clamp(int3(floor((p - brick_min) / size)), int3(0, 0, 0), int3(7, 7, 7));
        const uint at = uint(v.x + 8 * (v.y + 8 * v.z));
        const uint word = pool.Load(found * k_brick_bytes + (at >> 5) * 4);
        filled = ((word >> (at & 31u)) & 1u) != 0u;
        centre = brick_min + (float3(v) + 0.5) * size;
        index = found;
        voxel = at;
        return true;
    }
    return false;
}

// What a cone's sample at camera-relative `p` meets on `level`: the
// 2 x 2 x 2 voxels around the point, weighted by distance, so the answer
// changes smoothly as the point moves (the nearest voxel alone made every
// voxel whose sample fell in the same coarse voxel take the same light, and
// the next one over another: squares of light on the ground). rgb: what the
// filled ones send back along `dir`, a: how much of the sample they fill
// (both times their weights). `ground` leaves out the cone's own surface
// (trace_cone). Bricks not built yet count as empty. `nearest` is the
// nearest voxel's answer and `brick` its brick's pool index: returned as it
// is within half a voxel of the window's edge, where the eight are not all
// inside.
float4 voxels_around(VoxelWorld w, RWByteAddressBuffer light, Frame f, ByteAddressBuffer levels, ByteAddressBuffer pool,
                     ByteAddressBuffer table, float3 p, float3 dir, float4 ground, uint level, float4 nearest,
                     uint brick) {
    const Level l = load_level(levels, w.levels_offset, level);
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const int edge = n * 8;
    const float size = l.brick_size / 8.0;
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const float3 within = g - float3(base);
    float4 met = nearest;
    if (all(base >= int3(0, 0, 0)) && all(base + 1 < int3(edge, edge, edge))) {
        met = float4(0.0, 0.0, 0.0, 0.0);
        // All eight in one empty brick (most samples: open air): nothing.
        const bool open = brick == k_no_brick && all((base >> 3) == ((base + 1) >> 3));
        if (!open) {
            for (uint c = 0; c < 8; ++c) {
                const int3 o = int3(int(c & 1u), int((c >> 1) & 1u), int(c >> 2));
                const float3 t3 = lerp(1.0 - within, within, float3(o));
                const float wt = t3.x * t3.y * t3.z;
                const int3 v = base + o;
                const uint index = table.Load((level * slots + slot_of(l.brick + (v >> 3), n)) * 4);
                bool take = wt > 0.0 && index < k_unbuilt;
                const int3 local = v & 7;
                const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
                if (take) {
                    const uint word = pool.Load(index * k_brick_bytes + (at >> 5) * 4);
                    take = ((word >> (at & 31u)) & 1u) != 0u;
                }
                if (take) {
                    const float3 centre = l.origin + (float3(v) + 0.5) * size;
                    take = dot(ground.xyz, centre) - ground.w >= 0.5 * size;
                }
                if (take) {
                    const uint packed = pool.Load(index * k_brick_bytes + 64 + at * 4);
                    const uint lw = light.Load((index * k_brick_voxels + at) * 4);
                    const float3 lamp = voxel_lamp(w, index * k_brick_voxels + at);
                    met += wt * voxel_fill(packed) * float4(voxel_seen(f, packed, lw, lamp, dir), 1.0);
                }
            }
        }
    }
    return met;
}

// Cones: tan of the half angle, and how opaque a filled voxel is (a
// surface voxel at its level's size; a little light gets past, as coarse
// voxels are fuller than what they hold).
static const float k_cone_tan = 0.577; // 30 degrees
static const float k_cone_alpha = 0.85;
static const uint k_cone_steps = 24;
// RenderSettings::gi_smooth_cones (set by the pass that lights voxels).
static bool g_smooth_cones = true;

// The light arriving along a cone from `origin` (camera-relative) along
// `dir` (unit), from `t` on, sampling levels `min_level` and up with
// samples about half as wide as the cone. Filled voxels whose centre is
// less than half a voxel above `ground` (the plane of the surface the cone
// leaves: unit normal, offset) are its own surface, coarse voxels being
// fuller than what they hold: left out. Whatever gets through comes from
// the sky.
float3 trace_cone(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 origin, float3 dir, float4 ground,
                  uint min_level, float t) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const uint count = min(w.level_count, k_max_levels);
    const float voxel0 = load_level(levels, w.levels_offset, 0).brick_size / 8.0;
    float3 color = float3(0.0, 0.0, 0.0);
    float a = 0.0;
    for (uint s = 0; s < k_cone_steps && a < 0.95; ++s) {
        const float width = 2.0 * t * k_cone_tan;
        const float wanted = floor(log2(max(width * 0.5 / voxel0, 1.0)));
        const uint level = min(max(uint(wanted), min_level), count - 1u);
        uint used;
        bool filled;
        uint index;
        uint voxel;
        float3 centre;
        if (sea_crossed(f, origin, dir, t)) {
            return color + (1.0 - a) * sea_seen(f, dir); // (the sea: all the rest)
        }
        if (!voxel_at(w, levels, pool, table, origin + dir * t, level, used, filled, index, voxel, centre)) {
            break; // past the coarsest window
        }
        const float size = load_level(levels, w.levels_offset, used).brick_size / 8.0;
        if (filled) {
            filled = dot(ground.xyz, centre) - ground.w >= 0.5 * size;
        }
        float4 met = float4(0.0, 0.0, 0.0, 0.0);
        if (filled) {
            const uint packed = pool.Load(index * k_brick_bytes + 64 + voxel * 4);
            const uint lw = light.Load((index * k_brick_voxels + voxel) * 4);
            const float3 lamp = voxel_lamp(w, index * k_brick_voxels + voxel);
            met = voxel_fill(packed) * float4(voxel_seen(f, packed, lw, lamp, dir), 1.0);
        }
        if (g_smooth_cones && used > min_level) {
            // Coarser than the voxel being lit: its neighbours' samples fall
            // in the same coarse voxels, so the nearest one alone would step.
            // (On its own level each voxel's samples sit in the grid as its
            // neighbours' do, a voxel over.)
            met = voxels_around(w, light, f, levels, pool, table, origin + dir * t, dir, ground, used, met, index);
        }
        color += (1.0 - a) * k_cone_alpha * met.rgb;
        a += (1.0 - a) * k_cone_alpha * met.a;
        t += max(width * 0.5, size * 0.5);
    }
    return color + (1.0 - a) * sky_radiance(f, dir);
}

// Six cones over the hemisphere around `n` from a voxel whose surface's
// plane goes through `centre` (starting at `origin`): one up the normal, five around at 60 degrees,
// weighted by the cosine-weighted solid angle each covers (a quarter for
// the one up, 0.15 for each of the others).
float3 gather_cones(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 origin, float3 n, float3 centre,
                    uint min_level, float t) {
    const float4 ground = float4(n, dot(n, centre));
    const float3 helper = abs(n.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 tx = normalize(cross(helper, n));
    const float3 ty = cross(n, tx);
    float3 sum = 0.25 * trace_cone(w, light, f, origin, n, ground, min_level, t);
    for (uint k = 0; k < 5; ++k) {
        const float phi = float(k) * (6.2831853 / 5.0);
        const float3 dir = n * 0.5 + (tx * cos(phi) + ty * sin(phi)) * 0.8660254;
        sum += 0.15 * trace_cone(w, light, f, origin, dir, ground, min_level, t);
    }
    return sum;
}

// --- Shading's lookup -----------------------------------------------------

// TEST (diag_bounce_show): what the bounce lookup found, shown as light.
static uint g_bounce_show = 0u;
static float4 g_show_a = float4(0.0, 0.0, 0.0, 0.0); // finest level: filled, lit, unbuilt or outside, facing (corners / 8)
static float3 g_show_n = float3(0.0, 0.0, 0.0);      // finest level: the other-facing voxels' normals, by weight
static float g_show_under = 0.0;                     // finest level: facing weight taken off under a wall
static bool g_show_first = false;
static float3 g_show_w = float3(0.0, 0.0, 0.0);      // finest level's facing weight, beside weight; the lookup out from the wall's

// The light around a surface point (camera-relative, normal `n`) on one
// level: the lit voxels of the 2 x 2 x 2 around it, weighted by distance
// and by how much they face the same way
// (a wall's other side, or the floor under a wall, does not count). rgb:
// the weighted sum, a: the weights' (0: nothing lit there).
// `beside`: the lit voxels facing another way that the point stands in front
// of (a wall's at its foot: before the voxel's back, as the wall's face may
// lie anywhere in it; not a wall's other side past that, nor a thin roof's
// top from under it), xyz: their normals times their weights, w: the weights'.
// Where they crowd out the voxels facing the point's way, those are trusted
// further, and the lookup is made again a voxel out from them (bounce_add,
// voxel_bounce).
float4 bounce_on_level(VoxelWorld w, RWByteAddressBuffer light, ByteAddressBuffer levels, ByteAddressBuffer pool,
                       ByteAddressBuffer table, uint level, float3 p, float3 n, out float4 beside) {
    beside = float4(0.0, 0.0, 0.0, 0.0);
    const Level l = load_level(levels, w.levels_offset, level);
    const int n_axis = int(w.bricks_per_axis);
    const uint slots = uint(n_axis * n_axis * n_axis);
    const float size = l.brick_size / 8.0;
    // At the point itself, not pushed out along the normal: a surface on a
    // voxel boundary (its voxel on one side, whichever way it faces) still
    // gets half the weight.
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const float3 within = g - float3(base);
    float3 sum = float3(0.0, 0.0, 0.0);
    float weight = 0.0;
    const int edge = n_axis * 8;
    for (uint c = 0; c < 8; ++c) {
        const int3 o = int3(int(c & 1u), int((c >> 1) & 1u), int(c >> 2));
        const int3 v = base + o;
        if (any(v < int3(0, 0, 0)) || any(v >= int3(edge, edge, edge))) {
            continue;
        }
        const int3 b = v >> 3;
        const uint index = table.Load((level * slots + slot_of(l.brick + b, n_axis)) * 4);
        if (index >= k_unbuilt) {
            if (g_show_first && index == k_unbuilt) {
                g_show_a.z += 0.125;
            }
            continue; // nothing there, or not built yet
        }
        const int3 local = v & 7;
        const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
        const uint word = pool.Load(index * k_brick_bytes + (at >> 5) * 4);
        if (((word >> (at & 31u)) & 1u) == 0u) {
            continue;
        }
        const uint lw = light.Load((index * k_brick_voxels + at) * 4);
        if (g_show_first) {
            g_show_a.x += 0.125;
        }
        if (!light_lit(lw)) {
            continue;
        }
        if (g_show_first) {
            g_show_a.y += 0.125;
        }
        const float3 vn = unpack_normal(pool.Load(index * k_brick_bytes + 64 + at * 4));
        const float3 t3 = lerp(1.0 - within, within, float3(o));
        const float near = t3.x * t3.y * t3.z;
        const float facing = dot(n, vn);
        float wt = near * saturate(facing * 1.25 - 0.25);
        const float wt_before = wt;
        if (g_show_first) {
            g_show_a.w += wt > 0.0 ? 0.125 : 0.0;
            g_show_n += (near - wt) * vn;
        }
        if (wt > 0.0) {
            // A voxel facing the point's way with a wall's voxel on top of
            // it (the next one along the normal's main axis, facing across
            // it) holds the wall's foot: one light for the ground on both
            // sides of the wall, a closed room's and the street's. Not
            // trusted: the voxels a step out from the wall are the point's.
            const float3 an = abs(n);
            const int3 up = an.y >= an.x && an.y >= an.z ? int3(0, n.y > 0.0 ? 1 : -1, 0)
                            : an.x >= an.z ? int3(n.x > 0.0 ? 1 : -1, 0, 0) : int3(0, 0, n.z > 0.0 ? 1 : -1);
            const int3 u = v + up;
            if (all(u >= int3(0, 0, 0)) && all(u < int3(edge, edge, edge))) {
                const int3 ub = u >> 3;
                const uint over = all(ub == b) ? index : table.Load((level * slots + slot_of(l.brick + ub, n_axis)) * 4);
                if (over < k_unbuilt) {
                    const int3 ul = u & 7;
                    const uint uat = uint(ul.x + 8 * (ul.y + 8 * ul.z));
                    if (((pool.Load(over * k_brick_bytes + (uat >> 5) * 4) >> (uat & 31u)) & 1u) != 0u) {
                        const float3 un = unpack_normal(pool.Load(over * k_brick_bytes + 64 + uat * 4));
                        wt *= saturate(abs(dot(n, un)) * 4.0 - 1.0); // (0 under a wall, 1 under a slab)
                    }
                }
            }
        }
        if (g_show_first) {
            g_show_under += wt_before - wt;
        }
        sum += wt * unpack_light(lw);
        weight += wt;
        const float3 centre = l.origin + (float3(v) + 0.5) * size;
        const float bt = (near - wt) * saturate(dot(vn, p - centre) / size * 2.0 + 1.0) * saturate(1.0 + 2.0 * facing);
        beside += float4(bt * vn, bt);
    }
    return float4(sum, weight);
}

// How far a point is inside a level's window (metres; negative: outside).
float inside_window(Level l, float3 p, int n) {
    const float window = l.brick_size * float(n);
    const float3 lo = p - l.origin;
    const float3 hi = l.origin + window - p;
    return min(min(min(lo.x, lo.y), lo.z), min(min(hi.x, hi.y), hi.z));
}

// One level's lookup (bounce_on_level) added to a blend of levels, finest
// first: each level fills what the finer ones left untrusted (a weight of
// a quarter or more is trusted whole), so where a level's voxels beside a
// point mostly face another way the coarser level's light fades in, with
// no step where the lookup would have switched level. At the foot of a
// wall the voxels are the wall's on every level, and the few of the
// ground's that the lookup reaches would leave a strip of the open sky's
// colours a voxel wide: there (`beside`, the wall's weight) they are
// trusted up to k_bounce_lent times further, the strip that much narrower
// on each level. `sum`: the light times its trust, `have`: the trust so far.
static const float k_bounce_lent = 8.0;

void bounce_add(float4 got, float beside, float share, inout float3 sum, inout float have) {
    if (got.w >= 1e-4) {
        const float lent = 1.0 + k_bounce_lent * beside / (got.w + beside);
        const float trust = (1.0 - have) * saturate(got.w * 4.0 * lent) * share;
        sum += trust * (got.rgb / got.w);
        have += trust;
    }
}

// The bounce and sky light reaching a surface point, from the finest level
// that holds it (two voxels in) and the next ones up (bounce_add);
// blended with the same lookup a level up over the last brick before the
// window's edge, so moving windows show no seams. rgb: the light, a: how
// much to trust it (0: nothing lit around here, use the sky colours).
// `walls`: a surface's point (what stands beside it lends its weight,
// bounce_add); not for a point in the air with no surface of its own (hair,
// particles).
float4 voxel_bounce(VoxelWorld w, RWByteAddressBuffer light, float3 p, float3 n, bool walls = true) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const int n_axis = int(w.bricks_per_axis);
    const uint count = min(w.level_count, k_max_levels);
    if (count == 0u || n_axis <= 0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint level = count;
    for (uint i = 0; i < count; ++i) {
        const Level l = load_level(levels, w.levels_offset, i);
        if (inside_window(l, p, n_axis) >= l.brick_size / 4.0) {
            level = i;
            break;
        }
    }
    if (level == count) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const Level l = load_level(levels, w.levels_offset, level);
    const float inside = inside_window(l, p, n_axis);
    const bool seam = level + 1u < count && inside < 2.0 * l.brick_size;
    // Two blends of at most three levels: from the first level, and at a
    // seam from a level up. Each level is looked up once (one place in the
    // code: the shader stays small), and only while a blend using it still
    // lacks trust: on open ground one lookup, two at a seam.
    //
    // Then, for a surface's point still short of trust with a wall beside
    // it, one lookup more, a voxel out from the wall: between a wall's face
    // and the middle of the voxel holding it no level reaches a voxel of
    // the ground's (the levels' grids share their boundaries), which left a
    // strip of the open sky's colours along the foot of every wall.
    const float keep = seam ? saturate((inside - l.brick_size) / l.brick_size) : 1.0;
    float3 sum = float3(0.0, 0.0, 0.0);
    float have = 0.0;
    float3 sum_up = float3(0.0, 0.0, 0.0);
    float have_up = 0.0;
    float3 out_from = float3(0.0, 0.0, 0.0);
    const uint most = min(count - level, seam ? 4u : 3u);
    [loop]
    for (uint k = 0; k <= most; ++k) {
        bool first = k < 3u && have < 1.0;
        bool second = seam && k >= 1u && have_up < 1.0;
        float3 q = p;
        uint on = level + k;
        float share = 1.0;
        if (k == most || (!first && !second)) {
            // The last one, out from the wall (on the level the blend
            // leans to at a seam).
            const float3 across = out_from - n * dot(out_from, n);
            const float far = dot(across, across);
            first = have < 1.0;
            second = seam && have_up < 1.0;
            if (!walls || far < 1e-4 || (!first && !second)) {
                break;
            }
            share = saturate(sqrt(far) * 4.0); // (fading in with the wall's weight: no edge where it starts)
            on = level + (keep < 0.5 ? 1u : 0u);
            const float size = load_level(levels, w.levels_offset, on).brick_size / 8.0;
            q = p + across * (size / sqrt(far));
            k = most;
        }
        float4 beside;
        g_show_first = k == 0u;
        const float4 here = bounce_on_level(w, light, levels, pool, table, on, q, n, beside);
        g_show_first = false;
        if (k == 0u) {
            g_show_w = float3(here.w, beside.w, 0.0);
        } else if (k == most) {
            g_show_w.z = here.w;
        }
        if (k == 0u) {
            out_from = beside.xyz;
        }
        const float lend = walls ? beside.w : 0.0;
        if (first) {
            bounce_add(here, lend, share, sum, have);
        }
        if (second) {
            bounce_add(here, lend, share, sum_up, have_up);
        }
    }
    if (seam) {
        // (Trust-weighted light, so a level with nothing lit gives no colour.)
        sum = lerp(sum_up, sum, keep);
        have = lerp(have_up, have, keep);
    }
    if (g_bounce_show == 1u) {
        return float4(have, have, have, 1.0);
    }
    if (g_bounce_show == 2u) {
        return float4(g_show_w, 1.0); // red: facing weight, green: beside weight, blue: the lookup out from the wall's weight
    }
    if (g_bounce_show == 3u) {
        return float4(g_show_a.xyz, 1.0); // red: filled corners, green: lit, blue: not built yet
    }
    if (g_bounce_show == 4u) {
        return float4(g_show_n * 0.5 + 0.5, 1.0); // the other-facing voxels' normals
    }
    if (g_bounce_show == 5u) {
        return float4(g_show_a.w, g_show_under, float(level) / 8.0, 1.0); // red: facing corners, green: taken off under a wall, blue: level
    }
    return have > 1e-3 ? float4(sum / have, have) : float4(0.0, 0.0, 0.0, 0.0);
}

// --- Reflections ----------------------------------------------------------

static const uint k_reflection_steps = 48;

// The light reflected towards a glossy surface point (camera-relative,
// normal `n`): a cone through the lit voxel world along the mirror
// direction `dir`, as wide as the highlight (`cone_tan`, from roughness).
// Samples are at least a sixth of their distance wide, so steps grow by an
// eighth or more and 48 reach a hundred metres and more (an empty brick
// is crossed in one step, so through open air far further); sharper detail
// comes from the screen (reflect.slang). The surface's own voxels (centres
// within a voxel above it) are left out; so are other voxels holding the
// surface's plane, coarse ones further out holding the foot of what
// stands on it too. rgb: the light the voxels gave; a: how much of the
// cone they filled (the rest, the caller's sky or hemisphere).
float4 trace_reflection(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 p, float3 n, float3 dir,
                        float cone_tan) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const int n_axis = int(w.bricks_per_axis);
    const uint count = min(w.level_count, k_max_levels);
    uint first = count;
    for (uint i = 0; i < count; ++i) {
        if (inside_window(load_level(levels, w.levels_offset, i), p, n_axis) >= 0.0) {
            first = i;
            break;
        }
    }
    if (first == count || n_axis <= 0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float voxel0 = load_level(levels, w.levels_offset, 0).brick_size / 8.0;
    const float own = load_level(levels, w.levels_offset, first).brick_size / 8.0;
    const float4 ground = float4(n, dot(n, p) + 0.5 * own);
    float3 color = float3(0.0, 0.0, 0.0);
    float a = 0.0;
    float t = 1.5 * own;
    // The top of the filled bricks of every window it samples: a ray rising
    // past it has nothing left to meet (the sky, over open sea, at once);
    // but for the sea's surface above it, seen from under it.
    float top = load_level(levels, w.levels_offset, first).top;
    if ((w.stand_ins & k_no_water) == 0u && f.sea_level > k_no_sea && p.y < f.sea_level) {
        top = max(top, f.sea_level);
    }
    for (uint s = 0; s < k_reflection_steps && a < 0.95; ++s) {
        const float wanted_size = max(t * cone_tan, t / 6.0);
        const float wanted = ceil(log2(max(wanted_size / voxel0, 1.0)));
        const uint level = min(max(uint(wanted), first), count - 1u);
        uint used;
        bool filled;
        uint index;
        uint voxel;
        float3 centre;
        // (Not from the water pass: its rays leave the surface, a sea's riding the swell about its level.)
        if ((w.stand_ins & k_no_water) == 0u && sea_crossed(f, p, dir, t)) {
            color += (1.0 - a) * sea_seen(f, dir); // (the sea: all the rest)
            a = 1.0;
            break;
        }
        if (dir.y >= 0.0 && p.y + dir.y * t > top) {
            break;
        }
        if (!voxel_at(w, levels, pool, table, p + dir * t, level, used, filled, index, voxel, centre)) {
            break; // past the coarsest window
        }
        const Level at_level = load_level(levels, w.levels_offset, used);
        const float size = at_level.brick_size / 8.0;
        if (index == k_no_brick && used == level) {
            // An empty brick: on to where the ray leaves it (open air takes
            // a dozen steps to the coarsest window's edge, not all 48 a
            // voxel or less apart). Not a coarser one standing in for an
            // unbuilt finer slot: finer bricks in it may be built and hold
            // what it lost.
            const float3 q = p + dir * t;
            const float edge = at_level.brick_size;
            const float3 lo = at_level.origin + floor((q - at_level.origin) / edge) * edge;
            const float3 hi = lo + edge;
            const float3 gone = float3(dir.x > 0.0 ? (hi.x - q.x) / dir.x : dir.x < 0.0 ? (lo.x - q.x) / dir.x : 1e30,
                                       dir.y > 0.0 ? (hi.y - q.y) / dir.y : dir.y < 0.0 ? (lo.y - q.y) / dir.y : 1e30,
                                       dir.z > 0.0 ? (hi.z - q.z) / dir.z : dir.z < 0.0 ? (lo.z - q.z) / dir.z : 1e30);
            t += max(max(t * cone_tan, size * 0.75), min(min(gone.x, gone.y), gone.z) + 0.05 * size);
            continue;
        }
        if (filled) {
            filled = dot(ground.xyz, centre) - ground.w >= 0.5 * size;
        }
        if (filled) {
            const uint packed = pool.Load(index * k_brick_bytes + 64 + voxel * 4);
            if ((w.stand_ins & k_no_water) == 0u || !water_voxel(packed)) {
                const uint lw = light.Load((index * k_brick_voxels + voxel) * 4);
                const float3 lamp = voxel_lamp(w, index * k_brick_voxels + voxel);
                const float alpha = k_cone_alpha * voxel_fill(packed);
                color += (1.0 - a) * alpha * voxel_seen(f, packed, lw, lamp, dir);
                a += (1.0 - a) * alpha;
            }
        }
        t += max(t * cone_tan, size * 0.75);
    }
    return float4(color, a);
}
