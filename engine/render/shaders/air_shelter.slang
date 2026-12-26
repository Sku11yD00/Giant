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
// Only an eighth of the cells (k_shelter_turns, whole groups of threads) is asked again each frame, and
// those come new into reach as the camera moves; the others keep their answer (a wide shed in a dense wood
// took 7 ms asked whole, PC 2026-12-26). Nothing is blended: a door opened shows within 8 frames.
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
static const float k_shelter_roof = 400.0; // how high a roof is looked for
static const float k_shelter_floor = 60.0; // and how deep what a room stands on
// Ground and roof over a cell nearer together than this: it is in something solid, not in a room.
static const float k_shelter_gap = 1.6;
static const uint k_shelter_ways = 12;    // 8 low, then 4 half way up
static const float k_shelter_shut = 1.0;  // ways out a closed room may still have (a window, a door)
static const float k_shelter_wide = 2.5;  // and this many more: open air

bool free_way(VoxelWorld w, float3 p, float3 dir, float reach, out float met, out bool back) {
    const float4 no_skip = float4(0.0, 0.0, 0.0, -1.0);
    const float4 no_ground = float4(0.0, 0.0, 0.0, 0.0);
    uint packed;
    uint hit_at;
    float hit_voxel;
    float4 woods;
    const bool hit = march_voxels_carved(w, p, dir, 0u, 0.0, reach, no_skip, no_ground, false, false, met, packed, hit_at,
                                         hit_voxel, woods);
    // (Met from behind, a voxel facing the way the ray goes: the land from below.)
    back = hit && !thin_voxel(packed) && dot(unpack_normal(packed), dir) > 0.7;
    return !hit;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_air_shelter(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID) {
    if (id.x >= k_shelter_cells * k_shelter_layers || id.y >= k_shelter_cells) {
        return;
    }
    const uint3 cell = uint3(id.x % k_shelter_cells, id.x / k_shelter_cells, id.y);
    const int3 was = int3(cell) + int3(push.moved_x, push.moved_y, push.moved_z);
    if (push.turn < k_shelter_turns && (group.x + 3u * group.y) % k_shelter_turns != push.turn && all(was >= int3(0, 0, 0)) &&
        all(was < int3(k_shelter_cells, k_shelter_layers, k_shelter_cells))) {
        write_texture(push.target)[id.xy] =
            read_texture(push.before).Load(int3(was.y * int(k_shelter_cells) + was.x, was.z, 0));
        return;
    }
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
    const float3 p = float3(push.x, push.y, push.z) + float3(cell) + k_shelter_at;
    float open = 1.0;
    float known = 1.0;
    float up;
    bool under_land;
    if (!free_way(w, p, float3(0.0, 1.0, 0.0), k_shelter_roof, up, under_land)) {
        open = 0.0;
        // In the ground (the land right over it, seen from below, or nothing under it: the land is a
        // sheet), or its floor and its roof near together (in a wall or a slab): it says nothing.
        float down;
        bool back;
        const bool nothing = free_way(w, p, float3(0.0, -1.0, 0.0), k_shelter_floor, down, back);
        known = under_land || nothing || up + down < k_shelter_gap ? 0.0 : 1.0;
        if (known > 0.0) {
            float ways = 0.0;
            [loop] for (uint i = 0; i < k_shelter_ways && ways < k_shelter_shut + k_shelter_wide; ++i) {
                // (Opposite ways one after the other. The low ones 7 degrees up: a ceiling closes a long
                // hall or a straight tunnel. The others over a street's far side from under its awnings.)
                const bool low = i < 8u;
                const float around = low ? float((i >> 1u) + (i & 1u) * 4u) + 0.25 : float((i & 1u) * 4u + (i & 2u)) + 0.75;
                const float turn = around * (6.2831853 / 8.0);
                const float3 dir = low ? float3(cos(turn) * 0.9925, 0.1219, sin(turn) * 0.9925)
                                       : float3(cos(turn) * 0.7071, 0.7071, sin(turn) * 0.7071);
                float met;
                ways += free_way(w, p, dir, k_shelter_reach, met, back) ? 1.0 : 0.0;
            }
            open = saturate((ways - k_shelter_shut) / k_shelter_wide);
        }
    }
    write_texture(push.target)[id.xy] = float4(open * known, known, 0.0, 0.0);
}
