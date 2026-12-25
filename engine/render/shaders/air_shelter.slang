// How open to the sky the air round the camera is (fog_light.slang reads it): cells a metre wide,
// k_shelter_cells a side and k_shelter_layers up, fixed to the world (whole metres), so a cell says
// the same from frame to frame as the camera moves. The haze of a fog or a blizzard is the sky's
// light scattered: in a closed room there is none of it, and it stood there as bright as outside.
//
// A cell with nothing over it is open. One under a roof is as open as the ways out of it: rays a
// little over level, each way round, free for k_shelter_reach metres. So a porch, an eave or a wood
// (crowns overhead, room between its trunks) keeps its haze, and a room with a window does not.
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
};
ConstantBuffer<ShelterPush> push : register(b0);

static const float k_shelter_reach = 32.0; // metres a way out must be free
static const float k_shelter_roof = 400.0; // how high a roof is looked for
// Ground and roof over a cell nearer together than this: it is in something solid, not in a room.
static const float k_shelter_gap = 1.6;
static const uint k_shelter_ways = 8;
static const float k_shelter_shut = 1.0;  // ways out a closed room may still have (a window, a door)
static const float k_shelter_wide = 2.5;  // and this many more: open air

bool free_way(VoxelWorld w, float3 p, float3 dir, float reach, out float met) {
    const float4 no_skip = float4(0.0, 0.0, 0.0, -1.0);
    const float4 no_ground = float4(0.0, 0.0, 0.0, 0.0);
    uint packed;
    uint hit_at;
    float hit_voxel;
    float4 woods;
    const bool hit = march_voxels_carved(w, p, dir, 0u, 0.0, reach, no_skip, no_ground, false, false, met, packed, hit_at,
                                         hit_voxel, woods);
    return !hit;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_air_shelter(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_shelter_cells * k_shelter_layers || id.y >= k_shelter_cells) {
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
    w.stand_ins = 0u; // everything shelters
    w.lamps = 0u;
    w.lamps_on = 0u;
    const uint3 cell = uint3(id.x % k_shelter_cells, id.x / k_shelter_cells, id.y);
    const float3 p = float3(push.x, push.y, push.z) + float3(cell) + 0.5;
    float open = 1.0;
    float known = 1.0;
    float up;
    if (!free_way(w, p, float3(0.0, 1.0, 0.0), k_shelter_roof, up)) {
        open = 0.0;
        if (up < k_shelter_gap) {
            // Something close over it: a ceiling, with a floor well below, or the ground it is in
            // (the land is a sheet with nothing under it, a slab or a wall has its other side near).
            float down;
            const bool nothing = free_way(w, p, float3(0.0, -1.0, 0.0), 8.0, down);
            known = nothing || up + down < k_shelter_gap ? 0.0 : 1.0;
        }
        if (known > 0.0) {
            float ways = 0.0;
            [loop] for (uint i = 0; i < k_shelter_ways && ways < k_shelter_shut + k_shelter_wide; ++i) {
                // (Opposite ways one after the other, 7 degrees up: a ceiling closes a long hall or a
                // straight tunnel.)
                const float turn = (float((i >> 1u) + (i & 1u) * (k_shelter_ways / 2u)) + 0.25) * (6.2831853 / float(k_shelter_ways));
                float met;
                ways += free_way(w, p, float3(cos(turn) * 0.9925, 0.1219, sin(turn) * 0.9925), k_shelter_reach, met) ? 1.0 : 0.0;
            }
            open = saturate((ways - k_shelter_shut) / k_shelter_wide);
        }
    }
    write_texture(push.target)[id.xy] = float4(open * known, known, 0.0, 0.0);
}
