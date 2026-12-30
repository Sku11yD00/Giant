// The ground's heights on the GPU: the tiles the foliage grows on (GroundTileStore: a hashed table of
// tiles and their pool), looked up by place. The sea's bed (water.slang) and grime near the ground
// (resolve.slang) read them; foliage.slang's ground_at reads the same tiles its own way.
#pragma once
#include "common.slang"

static const uint k_bed_empty = 0xFFFFFFFFu; // no tile there

// gpu::WaterBed.
struct WaterBed {
    uint table;
    uint table_offset;
    uint mask;
    uint pool;
    uint samples;
    float spacing;
    int tile_x;
    int tile_z;
    float2 corner;
    float eye_y;
    uint on;
};
WaterBed load_ground_heights(ByteAddressBuffer b, uint at) {
    WaterBed w;
    const uint4 a = b.Load4(at);
    w.table = a.x;
    w.table_offset = a.y;
    w.mask = a.z;
    w.pool = a.w;
    const uint4 c = b.Load4(at + 16u);
    w.samples = c.x;
    w.spacing = asfloat(c.y);
    w.tile_x = int(c.z);
    w.tile_z = int(c.w);
    const uint4 d = b.Load4(at + 32u);
    w.corner = asfloat(d.xy);
    w.eye_y = asfloat(d.z);
    w.on = d.w;
    return w;
}
int bed_floor_div(int v, int n) { return v >= 0 ? v / n : -((-v + n - 1) / n); }
// (GroundTileStore's hash, as foliage.slang's tile_block.)
uint bed_block(WaterBed w, int x, int z) {
    uint h = (uint(x) * 0x9E3779B1u) ^ (uint(z) * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    ByteAddressBuffer t = read_buffer(w.table);
    uint at = h & w.mask;
    for (uint k = 0; k <= w.mask; ++k) {
        const uint4 e = t.Load4(w.table_offset + 16 + at * 16);
        if (e.z == k_bed_empty) {
            return k_bed_empty;
        }
        if (int(e.x) == x && int(e.y) == z) {
            return e.z;
        }
        at = (at + 1) & w.mask;
    }
    return k_bed_empty;
}
bool bed_sample(WaterBed w, int2 l, out float h) {
    const int n = int(w.samples);
    const int2 t = int2(bed_floor_div(l.x, n), bed_floor_div(l.y, n));
    const uint block = bed_block(w, w.tile_x + t.x, w.tile_z + t.y);
    h = 0.0;
    if (block == k_bed_empty) {
        return false;
    }
    const int2 i = l - t * n;
    h = asfloat(read_buffer(w.pool).Load(block + uint(i.y * n + i.x) * 4u));
    return true;
}
// The ground's height (camera-relative) under camera-relative `xz` with its rise a metre along x and z (from
// the cell's four corners), or false where no tile is held. (One look in the table where the four lie in
// one tile, as most do.)
bool bed_ground(WaterBed w, float2 xz, out float height, out float2 rise) {
    const float2 g = (xz - w.corner) / w.spacing;
    const int2 l = int2(int(floor(g.x)), int(floor(g.y)));
    const float2 f = g - floor(g);
    float a, b, c, d;
    height = 0.0;
    rise = float2(0.0, 0.0);
    const int n = int(w.samples);
    const int2 t = int2(bed_floor_div(l.x, n), bed_floor_div(l.y, n));
    const int2 i = l - t * n;
    if (i.x + 1 < n && i.y + 1 < n) {
        const uint block = bed_block(w, w.tile_x + t.x, w.tile_z + t.y);
        if (block == k_bed_empty) {
            return false;
        }
        ByteAddressBuffer pool = read_buffer(w.pool);
        const uint at = block + uint(i.y * n + i.x) * 4u;
        const float2 near = asfloat(pool.Load2(at));
        const float2 far = asfloat(pool.Load2(at + uint(n) * 4u));
        a = near.x;
        b = near.y;
        c = far.x;
        d = far.y;
    } else {
        // (Across tiles: a corner at a time, a loop so that shaders hold the look in the table once more, not four times.)
        float4 h = float4(0.0, 0.0, 0.0, 0.0);
        [loop] for (int k = 0; k < 4; ++k) {
            float one;
            if (!bed_sample(w, l + int2(k & 1, k >> 1), one)) {
                return false;
            }
            h += float4(k == 0 ? one : 0.0, k == 1 ? one : 0.0, k == 2 ? one : 0.0, k == 3 ? one : 0.0);
        }
        a = h.x;
        b = h.y;
        c = h.z;
        d = h.w;
    }
    height = lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y) - w.eye_y;
    rise = float2(lerp(b - a, d - c, f.y), lerp(c - a, d - b, f.x)) / w.spacing;
    return true;
}

// How far from the camera shading reads the heights (renderer.h's k_grime_ground_reach: held that far).
static const float k_grime_ground_reach = 128.0;

// Value noise in three directions (cells a unit across; they repeat with `period` along x and z, as the
// place does), 0 to 1: the same on a wall whichever way it faces.
float seam_hash(float3 p) {
    return frac(sin(dot(p, float3(127.1, 311.7, 74.7))) * 43758.5453);
}
float seam_noise(float3 p, float period) {
    const float3 i = floor(p);
    const float3 u = frac(p);
    const float3 s = u * u * (3.0 - 2.0 * u);
    const float2 x = float2(i.x - period * floor(i.x / period), (i.x + 1.0) - period * floor((i.x + 1.0) / period));
    const float2 z = float2(i.z - period * floor(i.z / period), (i.z + 1.0) - period * floor((i.z + 1.0) / period));
    const float low = lerp(lerp(seam_hash(float3(x.x, i.y, z.x)), seam_hash(float3(x.y, i.y, z.x)), s.x),
                           lerp(seam_hash(float3(x.x, i.y, z.y)), seam_hash(float3(x.y, i.y, z.y)), s.x), s.z);
    const float high = lerp(lerp(seam_hash(float3(x.x, i.y + 1.0, z.x)), seam_hash(float3(x.y, i.y + 1.0, z.x)), s.x),
                            lerp(seam_hash(float3(x.x, i.y + 1.0, z.y)), seam_hash(float3(x.y, i.y + 1.0, z.y)), s.x), s.z);
    return lerp(low, high, s.y);
}

// How much of the ground's look lies on something `up` metres over the ground at its foot, of the `lip` metres
// it may reach, at `xz` (the place in the world, as laid_ground_share's), 0 to 1. As dirt at the foot of a real
// wall, not a band: (1) soil lying against it, a thin heap that is low most of the way along and higher in
// places, soft at its top; (2) over that what rain has splashed up, specks a finger or two across, thick low
// down and none at the lip; (3) under the specks a film of it, fading upwards. More of all three where the
// soil is heaped, little where it is not. `pixel`: metres a pixel covers: specks smaller than that are given
// as their mean (they would flicker: nothing blends frames).
float seam_cover(float up, float lip, float pixel, float2 xz) {
    const float t = saturate(up / lip);
    const float heap = laid_noise(xz * 0.6, 2457.6) * 0.6 + laid_noise(xz * 2.5, 10240.0) * 0.4;
    const float ragged = laid_noise(xz * 6.0, 24576.0) * 0.6 + laid_noise(xz * 20.0, 81920.0) * 0.4;
    const float top = (0.06 + 0.3 * smoothstep(0.45, 0.85, heap)) * (0.5 + 0.5 * ragged);
    const float soil = 1.0 - smoothstep(top, top + 0.18, t);
    const float much = 0.3 + 0.7 * heap;
    const float bar = 0.74 - 0.34 * pow(1.0 - t, 1.3) * much; // a speck where the noise is over this
    const float mean = 0.6 * saturate((0.76 - bar) / 0.45);
    const float fine = saturate(2.0 - pixel * 80.0); // (all of them under 1.25 cm a pixel, none over 2.5 cm)
    float splash = mean;
    if (fine > 0.0) {
        const float3 at = float3(xz.x, up, xz.y);
        const float speck = seam_noise(at * 40.0, 163840.0) * 0.6 + seam_noise(at * 110.0, 450560.0) * 0.4;
        splash = lerp(mean, smoothstep(bar - 0.06, bar + 0.06, speck) * 0.6, fine);
    }
    const float film = 0.5 * pow(1.0 - t, 2.2) * much * (0.7 + 0.3 * ragged);
    return max(soil, 1.0 - (1.0 - splash) * (1.0 - film));
}

// How much of the ground shows at `world` (camera-relative) on something standing on it, 0 to 1: its soil
// against it where they meet, specks and a film of it above, none `lip` metres up (seam_cover), so a wall, a
// post or a rock comes out of the ground instead of being cut by it in a line. Never far up a small thing
// (`radius`, its bounding sphere's: a can stays a can). Flat tops take none (a floor laid a hand over the
// ground stays whole); a rock's shoulder does (`n_y`, its normal's y). `pixel`: metres a pixel covers there:
// it fades out where it is a pixel or two high. `wrapped`: camera_xz (the noise's place in the world).
// `foot`: the ground's normal under it, and metres up from it.
float seam_share(WaterBed heights, float3 world, float n_y, float lip, float radius, float pixel, float2 wrapped,
                 out float4 foot) {
    foot = float4(0.0, 1.0, 0.0, 0.0);
    lip = min(lip, radius * 0.2);
    const float seen = saturate(lip / max(pixel, 1e-6) * 0.5 - 0.5) *
                       (1.0 - smoothstep(k_grime_ground_reach * (2.0 / 3.0), k_grime_ground_reach, length(world))) *
                       (1.0 - smoothstep(0.75, 0.95, n_y));
    float ground;
    float2 rise;
    if (heights.on == 0u || seen <= 0.0 || !bed_ground(heights, world.xz, ground, rise)) {
        return 0.0;
    }
    const float up = world.y - ground;
    if (up >= lip) {
        return 0.0;
    }
    foot = float4(normalize(float3(-rise.x, 1.0, -rise.y)), up);
    // (Under the heights, a little: the ground as drawn may lie lower than them. A cellar's walls: none.)
    return seam_cover(max(up, 0.0), lip, pixel, world.xz + wrapped) * seen * smoothstep(-0.3, -0.1, up);
}
