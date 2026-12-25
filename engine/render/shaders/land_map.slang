#pragma once
#include "common.slang"

// The land's heights round the camera (src/voxel_ground.h LandMap): k_land_side squared floats over the
// camera, k_land_cell metres apart from `corner` (camera-relative x, z) on; 1e30 where not known.
static const uint k_land_side = 128;
static const float k_land_cell = 4.0;
struct LandMap {
    uint buffer; // read descriptor
    uint offset;
    float2 corner;
    bool on;
};

// How far `p` (camera-relative) is over the land, metres (under it: less than 0). False: not known there.
bool over_land(LandMap m, float3 p, out float over) {
    over = 0.0;
    const float2 at = (p.xz - m.corner) / k_land_cell;
    const int2 i = int2(floor(at));
    if (!m.on || any(i < int2(0, 0)) || any(i + 1 >= int2(1, 1) * int(k_land_side))) {
        return false;
    }
    ByteAddressBuffer b = read_buffer(m.buffer);
    const uint first = m.offset + (uint(i.y) * k_land_side + uint(i.x)) * 4u;
    const float2 low = asfloat(b.Load2(first));
    const float2 high = asfloat(b.Load2(first + k_land_side * 4u));
    if (max(max(low.x, low.y), max(high.x, high.y)) > 1.0e29) {
        return false;
    }
    const float2 f = at - float2(i);
    over = p.y - lerp(lerp(low.x, low.y, f.x), lerp(high.x, high.y, f.x), f.y);
    return true;
}


