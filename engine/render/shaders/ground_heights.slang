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
// (GroundTileStore's hash, as foliage.slang's tile_block. `top`: the tile's highest sample, as it is kept.)
uint bed_block(WaterBed w, int x, int z, out float top) {
    top = 0.0;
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
            top = asfloat(e.w);
            return e.z;
        }
        at = (at + 1) & w.mask;
    }
    return k_bed_empty;
}
uint bed_block(WaterBed w, int x, int z) {
    float top;
    return bed_block(w, x, z, top);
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
// `below`: what stands higher than the whole tile there (camera-relative) asks no more: also false.
bool bed_ground(WaterBed w, float2 xz, out float height, out float2 rise, float below = -1.0e30) {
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
        float top;
        const uint block = bed_block(w, w.tile_x + t.x, w.tile_z + t.y, top);
        if (block == k_bed_empty || top - w.eye_y < below) {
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

// Value noise in three directions (cells a unit across, repeating every `period` cells each way: a place a wrap
// on is `period` cells on along each), 0 to 1. Whole-number hashing: the same on every card and at every place.
float seam_hash(float3 cell) {
    const uint3 c = uint3(int3(cell));
    uint h = (c.x * 73856093u) ^ (c.y * 19349663u) ^ (c.z * 83492791u);
    h ^= h >> 13;
    h *= 1274126177u;
    h ^= h >> 16;
    return float(h & 0xFFFFFFu) * (1.0 / 16777216.0);
}
float seam_noise(float3 p, float period) {
    const float3 i = floor(p);
    const float3 u = p - i;
    const float3 s = u * u * (3.0 - 2.0 * u);
    const float3 a = i - period * floor(i / period);
    const float3 b = (i + 1.0) - period * floor((i + 1.0) / period);
    const float low = lerp(lerp(seam_hash(float3(a.x, a.y, a.z)), seam_hash(float3(b.x, a.y, a.z)), s.x),
                           lerp(seam_hash(float3(a.x, a.y, b.z)), seam_hash(float3(b.x, a.y, b.z)), s.x), s.z);
    const float high = lerp(lerp(seam_hash(float3(a.x, b.y, a.z)), seam_hash(float3(b.x, b.y, a.z)), s.x),
                            lerp(seam_hash(float3(a.x, b.y, b.z)), seam_hash(float3(b.x, b.y, b.z)), s.x), s.z);
    return lerp(low, high, s.y);
}

// What of the ground lies on something `up` metres over the ground at its foot, of the `lip` metres it may
// reach, at `xz` (the place in the world, as laid_ground_share's): x, its soil, 0 to 1; y, its stain, 0 to 1.
// As dirt at the foot of a real wall, not a band:
// - soil lying against it: a crust a centimetre or two high, higher in places (to 8 cm, never over 0.6 of the
//   lip), its top crumbled, not blurred; the join itself is always the ground's;
// - over that what rain has splashed up: specks millimetres across, each its own strength, thick low down,
//   thinning to none before the lip (ended at it they stopped in a line);
// - under the specks a film of it, gone by half way up.
// More of all three where the soil is heaped. `pixel`: metres a pixel covers there: each size of grain is given as
// its mean once a pixel is as large as it (nothing blends frames: they would sparkle), the specks as their mean
// cover.
// `snow`: how much snow lies on the ground there, 0 to 1. `white`: what of it is on the thing, within `snow_lip`
// metres of the ground (higher than the soil's lip: `up` may be over `lip`, the earth's parts are none there):
// x, a drift banked against its foot, smooth and rounded, a couple of centimetres under a dusting to 0.7 of
// snow_lip under deep snow, higher where the wind heaps it; y, snow clinging to the side over it (0 here: resolve.slang lays its picture).
// Both none without snow (nothing more is read).
// `wind`: how high the wind drives snow up it there, and how its edge is torn, 0 to 1 each (the heaps' noise, the lumps').
float3 seam_cover(float up, float lip, float pixel, float2 xz, float snow, float snow_lip, out float2 white, out float2 wind) {
    const float t = saturate(up / lip);
    const float swell = laid_noise(xz * 0.625, 2560.0);
    const float heap = swell * 0.6 + laid_noise(xz * 2.5, 10240.0) * 0.4;
    const float much = 0.3 + 0.7 * heap;
    // (Its cells turned across all three axes, or along a wall they line up as a comb: resolve.slang's ground_dirt.)
    const float3 turned = float3(2.0 * xz.x + up - xz.y, 2.0 * up - xz.x - xz.y, xz.x + up + 2.0 * xz.y);
    const float3 p = turned - 4096.0 * floor(turned / 4096.0); // (kept small: times 95 it still has its fractions)
    const float4 see = saturate(2.0 - pixel / float4(0.08, 0.015, 0.006, 0.002));
    const float see_speck = see.z;
    const float see_fine = see.w;
    // (A loop: shading holds the noise once, not four times over.)
    float4 grain = float4(0.0, 0.0, 0.0, 0.0);
    [loop] for (uint k = 0u; k < 4u; ++k) {
        const float4 at = float4(k == 0u ? 1.0 : 0.0, k == 1u ? 1.0 : 0.0, k == 2u ? 1.0 : 0.0, k == 3u ? 1.0 : 0.0);
        const float seen = dot(see, at);
        if (seen > 0.0) {
            const float finer = dot(float4(3.0, 14.0, 34.0, 95.0), at);
            grain += at * ((seam_noise(p * finer, 4096.0 * finer) - 0.5) * seen);
        }
    }
    const float lump = 0.5 + grain.x;
    const float grit = 0.5 + grain.y;
    const float speck = 0.5 + 0.5 * (grain.z + grain.w);
    wind = float2(0.125 * swell + 0.875 * heap, lump);
    const float top = min((0.004 + 0.09 * smoothstep(0.35, 0.85, heap)) * (0.25 + 1.3 * lump), 0.6 * lip);
    const float crumbs = min(0.03, 0.15 * lip);
    const float edge = up + (speck - 0.5) * crumbs + (grit - 0.5) * crumbs;
    const float soil = max(1.0 - smoothstep(top, top + 0.02 + 0.08 * lip, edge), 1.0 - smoothstep(0.002, 0.006, up));
    const float bar = 0.8 - 0.36 * pow(1.0 - t, 1.6) * much; // a speck where the noise is over this
    // (Without its finest grain the noise keeps nearer its middle: the bar nearer too, so as much is specked.)
    const float bar_seen = 0.5 + (bar - 0.5) * lerp(0.707, 1.0, see_fine);
    const float specks = smoothstep(bar_seen - 0.13, bar_seen + 0.13, speck) * (0.3 + 0.5 * grit);
    const float mean = 0.65 * pow(saturate((0.83 - bar) / 0.5), 2.0);
    const float splash = lerp(mean, specks, see_speck) * (1.0 - smoothstep(0.8, 1.0, t));
    const float film = saturate(0.9 * exp(-4.0 * t) * (1.0 - t) * much * (0.4 + 1.2 * grit));
    white = float2(0.0, 0.0);
    if (snow > 0.0) {
        // (A share of what it may reach, so the deepest is as uneven as the rest: capped, its top ran level. In
        // long swells along the wall, as the wind leaves it.)
        // (Mostly the long swells: snow lies no steeper than it slides, and by the soil's heaps it dropped off in cliffs.)
        const float bank = 0.7 * snow_lip * saturate((0.05 + 0.95 * snow) * (0.3 + 0.7 * smoothstep(0.15, 0.85, lerp(swell, heap, 0.35))) * (0.85 + 0.3 * lump));
        const float soft = 0.004 + 0.08 * bank + pixel; // (never under a pixel: a hard top crawls along a far wall)
        white.x = (1.0 - smoothstep(bank - 0.3 * soft, bank + soft, up + (grit - 0.5) * 0.012)) * saturate(snow * 8.0);
        // (white.y stays 0: what clings over it is a picture of clumps, resolve.slang's. Made of noise it read as
        // white paint specks, as grey camouflage in soft mottles, as grey dust in an even bloom.)
    }
    // (Under snow nothing splashes: the earth's specks and film go as it deepens, or they rimmed the drift brown.)
    const float earth = 1.0 - saturate(snow * 1.5);
    // (Soil is not one flat colour: its lumps and grit lighter and darker, evening out with distance as they do.)
    return float3(soil, (1.0 - (1.0 - splash) * (1.0 - film)) * earth, 1.0 + 0.5 * (lump - 0.5) + 0.7 * (grit - 0.5) + 0.8 * (speck - 0.5));
}

// How much of the ground shows at `world` (camera-relative) on something standing on it, 0 to 1: its soil
// against it where they meet, specks and a film of it above, none `lip` metres up (seam_cover), so a wall, a
// post or a rock comes out of the ground instead of being cut by it in a line. Never far up a small thing
// (`radius`, its bounding sphere's: a can stays a can). Flat tops take none (a floor laid a hand over the
// ground stays whole); a rock's shoulder does (`n_y`, its normal's y). `pixel`: metres a pixel covers there:
// it fades out where it is a pixel or two high. `wrapped`: camera_xz (the noise's place in the world).
// `foot`: the ground's normal under it, and metres up from it.
// (seam_reach: all of it but the noise, for what only asks whether any lies there: over 0 wherever seam_share's is.
// `up`: metres over the ground, never under 0; `lip`: as it is here, by its size.)
// What lies under it is looked up once, for all that is asked of it (seam_ground): `within`, the highest lip of them.
struct SeamGround {
    bool held;   // there is some within reach
    float2 rise;
    float over;  // metres over it, under 0 below it
};
SeamGround no_seam_ground() {
    SeamGround g;
    g.held = false;
    g.rise = float2(0.0, 0.0);
    g.over = 0.0;
    return g;
}
SeamGround seam_ground(WaterBed heights, float3 world, float within) {
    SeamGround g = no_seam_ground();
    float ground;
    if (heights.on != 0u && within > 0.0 && bed_ground(heights, world.xz, ground, g.rise, world.y - within)) {
        g.over = world.y - ground;
        // (Under the heights, a little: the ground as drawn may lie lower than them. A cellar's walls: none.)
        g.held = g.over < within && g.over > -0.3;
    }
    return g;
}
// (How much of `lip` a pixel sees, there and by the way it faces; 0: none, whatever lies there.)
float seam_seen(float3 world, float n_y, float lip, float pixel) {
    return saturate(lip / max(pixel, 1e-6) * 0.5 - 0.5) *
           (1.0 - smoothstep(k_grime_ground_reach * (2.0 / 3.0), k_grime_ground_reach, length(world))) *
           (1.0 - smoothstep(0.75, 0.95, n_y));
}
float seam_reach_over(SeamGround g, float3 world, float n_y, float lip, float pixel) {
    return g.held && g.over < lip ? seam_seen(world, n_y, lip, pixel) * smoothstep(-0.3, -0.1, g.over) : 0.0;
}
float seam_reach(WaterBed heights, float3 world, float n_y, inout float lip, float radius, float pixel, out float4 foot,
                 out float up) {
    lip = min(lip, radius * 0.2);
    const SeamGround g = seam_ground(heights, world, seam_seen(world, n_y, lip, pixel) > 0.0 ? lip : 0.0);
    const float reach = seam_reach_over(g, world, n_y, lip, pixel);
    foot = reach > 0.0 ? float4(normalize(float3(-g.rise.x, 1.0, -g.rise.y)), g.over) : float4(0.0, 1.0, 0.0, 0.0);
    up = reach > 0.0 ? max(g.over, 0.0) : 0.0;
    return reach;
}
// `soil`: how much of it is soil lying against the thing (the rest: specks and a film on it, seam_cover).
// `snow`: how much snow lies on the ground there (0 to 1, whatever is over it); `white`: seam_cover's, what of that
// snow is on it, reaching three times as high as the soil (to 0.75 m, and on a small thing to a third of its
// size): a real drift stands knee high against a wall. Not counted in what is returned.
// A side leaning out over its own foot takes less snow, none from 30 degrees.
float seam_snow_lip(float lip, float radius) { return min(min(lip * 3.0, 0.75), radius * 0.35); }
// How high snow may cling to its side over that drift, as far as a wind drives it into rough brick (seven times the
// soil's lip, to 1.1 m; on a small thing over half its size): the most of the three.
float seam_cling_lip(float lip, float radius) { return min(min(lip * 7.0, 1.1), radius * 0.55); }
// `ground`: seam_ground's. `clings`: snow may cling there (seam_cover's `wind` is asked for, whatever else lies).
float seam_share(SeamGround ground, float3 world, float n_y, float lip, float radius, float pixel, float2 wrapped,
                 float snow, bool clings, out float4 foot, out float soil, out float shade, out float2 white, out float2 wind) {
    soil = 0.0;
    shade = 1.0;
    white = float2(0.0, 0.0);
    wind = float2(0.0, 0.0);
    foot = float4(0.0, 1.0, 0.0, 0.0);
    const float snow_lip = seam_snow_lip(lip, radius);
    lip = min(lip, radius * 0.2);
    const float snow_reach = snow > 0.0 ? seam_reach_over(ground, world, n_y, snow_lip, pixel) * saturate(1.0 + 2.0 * n_y) : 0.0;
    const float reach = seam_reach_over(ground, world, n_y, lip, pixel);
    if (reach <= 0.0 && snow_reach <= 0.0 && !clings) {
        return 0.0;
    }
    if (reach > 0.0) {
        foot = float4(normalize(float3(-ground.rise.x, 1.0, -ground.rise.y)), ground.over);
    }
    const float3 cover = seam_cover(max(ground.over, 0.0), lip, pixel, world.xz + wrapped, snow_reach > 0.0 ? snow : 0.0,
                                    snow_lip, white, wind);
    soil = cover.x * reach;
    shade = cover.z;
    white *= snow_reach;
    return max(cover.x, cover.y) * reach;
}
