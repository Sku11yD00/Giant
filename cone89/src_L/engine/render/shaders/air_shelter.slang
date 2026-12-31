// How open to the sky the air round the camera is (fog_light.slang reads it): cells a metre wide,
// k_shelter_cells a side and k_shelter_layers up, fixed to the world (whole metres), so a cell says
// the same from frame to frame as the camera moves. The haze of a fog or a blizzard is the sky's
// light scattered: in a closed room there is none of it, and it stood there as bright as outside.
//
// A cell with nothing over it is open. One under a roof is as open as the ways out of it: 8 rays a
// little over level, each way round, free for k_shelter_reach metres, and 4 half way up. So a porch
// or an eave keeps its haze, and a room with a window does not. Trees are no roof (k_no_leaves):
// a wood keeps its haze, its crowns shade it as they did.
//
// Only an eighth of the cells (k_shelter_turns: 8 of each group's 64) is asked again each frame, and
// those come new into reach as the camera moves; the others keep their answer. Nothing is blended: a door
// opened shows within 8 frames. The ways out of the cells under a roof are shared out among the group's
// threads: asked by a cell's own thread one after the other, a wide shed in a dense wood held the frame up
// 4 ms for a few thousand rays (the longest chain of steps, not their number; PC 2026-12-26).
//
// Out (two channels, weighted for the linear filter): r: open * known, g: known (0: a cell in the
// ground, a wall or a slab, which says nothing of the air beside it).
//
// Layouts: ShelterPush in src/gpu_layout.h.
#include "sky_common.slang"
#include "voxel_march.slang"

struct ShelterPush {
    uint params; // gpu::SkyParams (the voxel world's descriptors)
    uint params_offset;
    uint target; // write descriptor
    float x;     // the cells' lowest corner, camera-relative
    float y;
    float z;
    uint before;  // read descriptor: the cells as the last frame left them
    int moved_x;  // their corner now less their corner then, in cells
    int moved_y;
    int moved_z;
    uint turn;    // which of k_shelter_turns groups of cells is asked again this frame (k_shelter_turns: all)
};
ConstantBuffer<ShelterPush> push : register(b0);

static const uint k_shelter_turns = 8; // (renderer.cpp's of the same name)
static const float k_shelter_reach = 40.0; // metres a way out must be free
static const float k_shelter_near = 8.0;   // ...from here on asked in voxels
static const uint k_shelter_far_level = 1; // of this level (a wood is walked voxel by voxel; at 2, a metre, a low roof's edge stood in the way out)
static const float k_shelter_roof = 400.0; // how high a roof is looked for
static const float k_shelter_floor = 60.0; // and how deep what a room stands on
// Ground and roof over a cell nearer together than this: it is in something solid, not in a room.
static const float k_shelter_gap = 1.6;
static const uint k_shelter_ways = 12;    // 8 low, then 4 half way up
static const float k_shelter_shut = 1.0;  // ways out a closed room may still have (a window, a door)
static const float k_shelter_wide = 2.5;  // and this many more: open air

// Whether nothing is in the way from `start` to `reach` metres along `dir`, in voxels of `level` and up.
bool free_way(VoxelWorld w, float3 p, float3 dir, uint level, float start, float reach, out float met, out bool back) {
    const float4 no_skip = float4(0.0, 0.0, 0.0, -1.0);
    const float4 no_ground = float4(0.0, 0.0, 0.0, 0.0);
    uint packed;
    uint hit_at;
    float hit_voxel;
    float4 woods;
    const bool hit = march_voxels_carved(w, p, dir, level, start, reach, no_skip, no_ground, false, false, met, packed, hit_at,
                                         hit_voxel, woods);
    // (Met from behind, a voxel facing the way the ray goes: the land from below.)
    back = hit && !thin_voxel(packed) && dot(unpack_normal(packed), dir) > 0.7;
    return !hit;
}

static const uint k_shelter_threads = 64;
groupshared uint g_asked[k_shelter_threads]; // the cells under a roof (their texel: x, y << 16)
groupshared uint g_asked_count;
groupshared uint g_ways[k_shelter_threads]; // the ways out found free

float3 shelter_point(uint2 texel) {
    const uint3 cell = uint3(texel.x % k_shelter_cells, texel.x / k_shelter_cells, texel.y);
    return float3(push.x, push.y, push.z) + float3(cell) + k_shelter_at;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_air_shelter(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    g_ways[lane] = 0u;
    if (lane == 0u) {
        g_asked_count = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const Sky s = load_sky(push.params, push.params_offset);
    VoxelWorld w;
    w.pool = s.voxel_pool;
    w.table = s.voxel_table;
    w.levels = s.voxel_levels;
    w.levels_offset = s.voxel_levels_offset;
    w.level_count = min(s.voxel_level_count, k_max_levels);
    w.bricks_per_axis = s.voxel_bricks_per_axis;
    w.stand_ins = k_no_leaves; // everything else shelters
    w.lamps = 0u;
    w.lamps_on = 0u;
    if (id.x < k_shelter_cells * k_shelter_layers && id.y < k_shelter_cells) {
        const uint3 cell = uint3(id.x % k_shelter_cells, id.x / k_shelter_cells, id.y);
        const int3 was = int3(cell) + int3(push.moved_x, push.moved_y, push.moved_z);
        if (push.turn < k_shelter_turns && (id.x + 3u * id.y) % k_shelter_turns != push.turn && all(was >= int3(0, 0, 0)) &&
            all(was < int3(k_shelter_cells, k_shelter_layers, k_shelter_cells))) {
            write_texture(push.target)[id.xy] =
                read_texture(push.before).Load(int3(was.y * int(k_shelter_cells) + was.x, was.z, 0));
        } else {
            const float3 p = shelter_point(id.xy);
            float up;
            bool under_land;
            float known = 1.0;
            bool roof = false;
            if (!free_way(w, p, float3(0.0, 1.0, 0.0), 0u, 0.0, k_shelter_roof, up, under_land)) {
                // In the ground (the land right over it, seen from below, or nothing under it: the land is a
                // sheet), or its floor and its roof near together (in a wall or a slab): it says nothing.
                float down;
                bool back;
                const bool nothing = free_way(w, p, float3(0.0, -1.0, 0.0), 0u, 0.0, k_shelter_floor, down, back);
                known = under_land || nothing || up + down < k_shelter_gap ? 0.0 : 1.0;
                roof = known > 0.0;
            }
            if (roof) {
                uint slot;
                InterlockedAdd(g_asked_count, 1u, slot);
                g_asked[slot] = id.x | (id.y << 16);
            } else {
                write_texture(push.target)[id.xy] = float4(known, known, 0.0, 0.0);
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = g_asked_count;
    for (uint j = lane; j < count * k_shelter_ways; j += k_shelter_threads) {
        const uint which = j % count;
        const uint i = j / count;
        const float3 p = shelter_point(uint2(g_asked[which] & 0xFFFFu, g_asked[which] >> 16));
        // (The low ones 7 degrees up: a ceiling closes a long hall or a straight tunnel. The others over a
        // street's far side from under its awnings.)
        const bool low = i < 8u;
        const float around = low ? float(i) + 0.25 : float(i - 8u) * 2.0 + 0.75;
        const float turn = around * (6.2831853 / 8.0);
        const float3 dir = low ? float3(cos(turn) * 0.9925, 0.1219, sin(turn) * 0.9925)
                               : float3(cos(turn) * 0.7071, 0.7071, sin(turn) * 0.7071);
        float met;
        bool back;
        if (free_way(w, p, dir, 0u, 0.0, k_shelter_near, met, back) &&
            free_way(w, p, dir, k_shelter_far_level, k_shelter_near, k_shelter_reach, met, back)) {
            InterlockedAdd(g_ways[which], 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < count) {
        const float open = saturate((float(g_ways[lane]) - k_shelter_shut) / k_shelter_wide);
        write_texture(push.target)[uint2(g_asked[lane] & 0xFFFFu, g_asked[lane] >> 16)] = float4(open, 1.0, 0.0, 0.0);
    }
}
