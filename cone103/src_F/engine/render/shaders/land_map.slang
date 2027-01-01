#pragma once
#include "common.slang"

// The land's heights round the camera (src/voxel_ground.h LandMap): k_land_side squared floats over the
// camera, k_land_cell metres apart from `corner` (camera-relative x, z) on; 1e30 where not known, 2e30 where
// there is none. In a hole: the land's round it, k_land_hole added.
static const uint k_land_side = 128;
static const float k_land_cell = 4.0;
static const float k_land_hole = 1.0e6;
float2 land_or_hole(float2 h) { return float2(h.x > 0.5 * k_land_hole ? h.x - k_land_hole : h.x, h.y > 0.5 * k_land_hole ? h.y - k_land_hole : h.y); }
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
    float2 low = asfloat(b.Load2(first));
    float2 high = asfloat(b.Load2(first + k_land_side * 4u));
    if (max(max(low.x, low.y), max(high.x, high.y)) > 1.0e29) {
        return false;
    }
    low = land_or_hole(low);
    high = land_or_hole(high);
    const float2 f = at - float2(i);
    over = p.y - lerp(lerp(low.x, low.y, f.x), lerp(high.x, high.y, f.x), f.y);
    return true;
}

// Whether `p` is over or under a hole in the land, as the nearest of the map's points has it.
bool land_hole(LandMap m, float3 p) {
    const int2 i = int2(floor((p.xz - m.corner) / k_land_cell + 0.5));
    if (!m.on || any(i < int2(0, 0)) || any(i >= int2(1, 1) * int(k_land_side))) {
        return false;
    }
    const float h = asfloat(read_buffer(m.buffer).Load(m.offset + (uint(i.y) * k_land_side + uint(i.x)) * 4u));
    return h > 0.5 * k_land_hole && h < 1.0e29;
}

// Whether there is no land at `p`, as the nearest of the map's points has it. False where it is not known (yet).
bool no_land(LandMap m, float3 p) {
    const int2 i = int2(floor((p.xz - m.corner) / k_land_cell + 0.5));
    if (!m.on || any(i < int2(0, 0)) || any(i >= int2(1, 1) * int(k_land_side))) {
        return false;
    }
    return asfloat(read_buffer(m.buffer).Load(m.offset + (uint(i.y) * k_land_side + uint(i.x)) * 4u)) > 1.0e29;
}
