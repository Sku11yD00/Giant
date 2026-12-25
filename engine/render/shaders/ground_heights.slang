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
    w.samples = b.Load(at + 16u);
    w.spacing = asfloat(b.Load(at + 20u));
    w.tile_x = int(b.Load(at + 24u));
    w.tile_z = int(b.Load(at + 28u));
    w.corner = asfloat(b.Load2(at + 32u));
    w.eye_y = asfloat(b.Load(at + 40u));
    w.on = b.Load(at + 44u);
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
    } else if (!bed_sample(w, l, a) || !bed_sample(w, l + int2(1, 0), b) || !bed_sample(w, l + int2(0, 1), c) ||
               !bed_sample(w, l + int2(1, 1), d)) {
        return false;
    }
    height = lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y) - w.eye_y;
    rise = float2(lerp(b - a, d - c, f.y), lerp(c - a, d - b, f.x)) / w.spacing;
    return true;
}
