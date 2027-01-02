// The sky, the clouds and the fog (sky.slang draws them; resolve.slang
// puts them in the image): the parameters (gpu::SkyParams, in the frame's
// transient memory), an atmosphere the sun shines through (Rayleigh air and
// Mie haze, single scattering, and with the physical sky the light
// scattered many times, from a table after Hillaire 2020, and the air
// between the camera and what it sees, from a volume over the view), a
// layer of clouds over a round earth, their shadows on the ground and
// height fog.
//
// Positions are camera-relative, as everywhere else; the camera stands
// `cam_alt` metres above y = 0, and the clouds' pattern is looked up from
// the camera's place in it (`cam_xz`, kept small on the CPU).
#pragma once
#include "common.slang"

static const float k_pi_sky = 3.14159265358979;
static const float k_earth_radius = 6360000.0;
static const float k_atmosphere_top = 100000.0; // metres above the ground
static const float3 k_rayleigh = float3(5.802e-6, 13.558e-6, 33.1e-6); // scattering per metre at sea level
static const float k_rayleigh_height = 8000.0;
static const float k_mie = 4.4e-6;            // scattering per metre at sea level, haze 1
static const float k_mie_extinction = 1.11;   // extinction / scattering
static const float k_mie_height = 1200.0;
static const float k_mie_g = 0.76;
// How much light a fully dense cloud takes out, per metre.
static const float k_cloud_extinction = 0.05;
// The sky view table and the cloud shadow map (sizes the CPU makes them).
static const uint k_sky_view_width = 192;
static const uint k_sky_view_height = 108;
static const uint k_cloud_shadow_size = 256;
static const uint k_cloud_map_size = 512;
static const uint k_high_cloud_map_size = 1024;
// The clouds' billows: a cube of noise this many texels a side, its slices
// laid out k_cloud_noise_slices_across to a row in a square atlas, each with
// a border texel (gpu: renderer.cpp's of the same names).
static const uint k_cloud_noise_size = 64;
static const uint k_cloud_noise_slices_across = 8;
static const uint k_cloud_noise_atlas = (k_cloud_noise_size + 2) * k_cloud_noise_slices_across;
// Metres the billows' noise repeats over, and the edges' detail.
static const float k_billow_metres = 2600.0;
static const float k_billow_detail_metres = 420.0;
// The cloud stir map: texels a side (gpu: renderer.cpp's of the same name).
static const uint k_stir_size = 512;
static const float k_stir_step = 20.0;      // metres: the march's shortest step through stirred cloud (cs_clouds)
static const uint k_stir_fine_steps = 192u;  // and how many such steps a ray may take beyond cloud_steps
// Where a pixel has no cloud in front of it (km, as the cloud target stores it).
static const float k_no_cloud_km = 60000.0;
// Thunderstorms (gpu: renderer.h k_max_storms, gpu_layout.h GpuStormCell):
// at most this many, their cells this many bytes after the SkyParams.
static const uint k_max_storms = 12u;
static const uint k_storms_at = 432u; // (each 48 bytes)
// A lightning bolt come down to the ground (gpu_layout.h SkyParams::bolt_light, after the
// storms): its light and nearest distance, then k_bolt_points points and k_bolt_runs balls.
static const uint k_bolt_at = k_storms_at + k_max_storms * 48u;
// (After the bolt's light, its 172 points, 28 balls and bound: gpu_layout.h's SkyParams::rainbow.)
static const uint k_rainbow_at = k_bolt_at + 16u + 172u * 16u + 28u * 16u + 16u;
static const uint k_cold_at = k_rainbow_at + 16u;
// How much high cloud and its map (SkyParams::high_cloud).
static const uint k_high_cloud_at = k_cold_at + 16u;
// Weather zones (gpu_layout.h SkyParams::zone_count, GpuSkyZone): how many and what every other
// place has, then the zones, 80 bytes each.
static const uint k_zones_at = k_high_cloud_at + 16u;
static const uint k_max_sky_zones = 8u;
static const uint k_under_at = k_zones_at + 48u + k_max_sky_zones * 80u; // (past the zones)
static const uint k_cover_middle_at = k_under_at + 64u; // the cover map's middle square: xy: its corner, z: metres to add to its heights (open_sky_for alone)
static const uint k_high_sun_at = k_under_at + 48u; // the light that falls on the high clouds (water.slang alone: in Sky it cost every pixel of the scene)
// A zone's clouds reach this many metres past its rim (seen from under them they are kilometres
// up: no wider than the zone, it rained out of a blue sky with one cloud in it), thinning out over
// so many more than its edge.
static const float k_zone_cloud_out = 1800.0;
static const float k_zone_cloud_edge = 1000.0;
static const float k_zone_cloud_bends = 500.0; // (and off the circle)
// The physical sky's tables (sizes the CPU makes them): light scattered
// many times by height and the sun's height; the air over the view
// (k_aerial_size froxels across, up and deep, the slices side by side).
static const uint k_multi_size = 32;
static const uint k_aerial_size = 32;
// The ground's albedo under the sky (what it gives back to the air and
// the sky's light from below).
static const float k_ground_albedo = 0.2;

// gpu::SkyParams.
struct Sky {
    float3 sun_direction; // unit, towards the sun
    float cloud_cover;
    float3 sun_light;     // at the ground, through the air
    float cloud_density;
    float3 sky_light;
    float cloud_base;     // metres above y = 0
    float3 ground_light;
    float3 ground_albedo; // the land past the scene's own ground (Sky::ground_color)
    float cloud_top;
    float2 cam_xz;        // the camera's place in the cloud pattern (metres, within one tile)
    float cam_alt;        // the camera's height above y = 0
    float cloud_tile;     // metres a tile of the pattern repeats
    float fog_density;    // per metre at the fog's floor (fog_floor)
    float fog_falloff;    // per metre up
    float haze;
    float cloud_steps;
    float2 shadow_origin; // the cloud shadow map's minimum corner, camera-relative x and z
    float shadow_size;    // metres it covers
    uint flags;           // bit 0: clouds; bit 1: cloud shadows; bit 2: the cloud stir map
    float2 half_size;     // the cloud target
    float2 full_size;     // the image
    uint sky_view;        // read descriptors
    uint cloud_map;
    uint cloud_shadow;
    uint clouds_a;        // radiance (rgb) and transmittance (a) of the clouds before each pixel
    uint clouds_b;        // x: km to the first cloud (k_no_cloud_km: none); y: km to what the pixel shows z: km where the march ended
    uint depth;
    uint multi_scatter;   // light scattered many times (k_multi_size square)
    uint aerial;          // the air over the view: the light it scatters in (k_aerial_size^2 by k_aerial_size)
    float3 sun_top;       // the sun above the air (colour times intensity)
    float aerial_far;     // metres the last slice of the air over the view ends
    // What falls and the ground under it.
    float rain;           // 0 to 1
    float snow;           // 0 to 1
    float wetness;        // the ground, 0 to 1
    float snow_cover;     // 0 to 1
    float2 wind;          // x, z metres a second
    float time;           // seconds
    uint cover;           // read descriptor: camera-relative height of what is on top (r32)
    float2 cover_origin;  // camera-relative x, z of the cover map's corner
    float cover_size;     // metres
    uint weather_flags;   // bit 0: falling; bit 1: wet and snowy surfaces; bit 2: the cover map; bit 3: sand in the air; top byte: leaves fallen (voxel_march.slang fallen_leaves)
    float blown;          // 0 to 1: dry snow lifted off the ground by a gale (atmosphere bits 8-15)
    float high_clouds;    // 0 to 1: thin ice cloud at k_high_cloud_height
    float2 high_at;       // the camera's place in the high clouds' pattern, in repeats of it
    float ice;            // 0 to 1: still water frozen over (atmosphere bits 16-31; water.slang)
    float2 place;         // the camera's x, z wrapped at k_weather_wrap metres
    float pixel_angle;    // radians a pixel spans
    uint atmosphere;      // bit 0: light scattered many times; bit 1: the air over the view; bit 2: sky_ambient
    uint voxel_pool;      // the voxel world (VoxelWorld), for the cover map
    uint voxel_table;
    uint voxel_levels;
    uint voxel_levels_offset;
    uint voxel_level_count;
    uint voxel_bricks_per_axis;
    uint aerial_through;  // and what comes through it, by colour
    uint sky_ambient;     // the sky's light from all round (atmosphere bit 2: filled this frame)
    float3 celestial_x;   // the night sky: rows taking a world direction into the stars' frame
    float stars;          // their brightness (0: none)
    float3 celestial_y;
    float moon;           // 1: the disc is the moon; -1 to -2: the moon stands before the sun (eclipsed_sun)
    float3 celestial_z;
    float moon_lit;       // the share of the moon's disc lit (its light carries it already)
    float3 moon_sun;      // towards the sun, lighting the moon's disc
    uint fog_light;       // the light in the air (fog_light.slang; fog_light_far 0: none)
    float fog_light_far;  // metres its last slice ends
    uint cover_bodies;    // big bodies' capsules over the cover map (the cover pass's push has the list)
    uint cover_falling;   // the cover map with them in it: what falls stops at them too (r32; with none, the cover map)
    uint cloud_noise;     // the billows' atlas (cloud_noise)
    uint cloud_stir;      // where big bodies pushed the clouds aside (flags bit 2): r cleared, g piled up
    float2 stir_origin;   // its corner, camera-relative x, z
    float stir_size;      // metres
    float stir_keep;      // (the stir pass: how much of last frame's it keeps, cleared and rim)
    float stir_rim_keep;
    uint stir_shift;      // texels it moved, x and z (16 bits each, signed)
    uint cloud_stir_last; // last frame's map
    uint cloud_bodies;    // bodies at the push's list
    uint storm_count;     // thunderstorms after the params (load_storm)
    float bolt_light;     // a lightning bolt to the ground: how bright now (0: none)
    float bolt_near;      // metres to its nearest point
    uint bolt_buffer;     // its points and balls (bolt_glow): the params' buffer
    uint bolt_offset;     // and where in it
    float under;          // how far under the ground the camera is, 0 to 1 (negative: no fog_light.slang to tell its air from the open air: air_unlit)
    float4 cover_near;    // the cover map's near square: xy: its corner, camera-relative; z: metres to add to its heights; w: to the wide one's
    float4 shelter;       // xyz: the frame's camera in air_shelter.slang's cells, metres; w: their read descriptor (negative: none)
    float rainbow;        // 0 to 1: how plain the rainbow is where rain falls in the sun
    float aurora;         // 0 to 1: the northern lights' strength (0: none)
    float aurora_soft;    // 0 to 1: the share of its soft map in what is seen (src/aurora_map.h)
    float aurora_seen_at; // how bright they are drawn (1 on a moonless night, up to 2.5 under a moon, where the stars are 5)
    float aurora_land;    // 0 to 1: the share of sky_light that is theirs
    uint aurora_map;      // read descriptor: them by direction (cs_aurora; only with aurora > 0)
    float flash;          // lightning's light on the land now (the fog's share: fog_color)
    float night;          // night vision's amount (common.slang night_seen), for the sky's own
    float2 billow_xz;     // the camera's place in the billows (metres, wrapped at a whole number of each repeat)
    float fog_floor;      // metres above 0 the fog (and snow in the air) is measured up from
    float2 drift_place;   // the camera's place along and across the wind (metres, wrapped: blown snow)
    float fall_lift;      // the camera's height over the one what falls is leant from (metres, falling_kind)
    uint high_cloud_map;  // read descriptor: the high clouds' map (sky.slang cs_high_cloud_map)
    uint3 high_cloud_kinds; // read descriptors: their three kinds' textures (wispy, streaky, round)
    float sea_ice;        // 0 to 1: how much of the seas is ice (water.slang)
    float dust;           // 0 to 1: the share of the fog here that is dust
    float3 dust_color;
    float dust_blown;     // 0 to 1: how much of it streams over the ground
    float sea_smoke;      // 0 to 1: the fog that stands off open water in a hard frost (water.slang)
    float place_y;        // the camera's height wrapped at k_weather_wrap metres (place's y)
    // Weather zones (0: none, and every place has the values above). With them the values above
    // are the camera's place's: ask cloud_here, ground_here and the fog's functions for another's.
    uint zone_count;
    uint zones_on;        // those to look at, a bit each (all; a pass that knows where its ray goes leaves out the rest: zones_along)
    uint zone_clouds;     // 1: cloud in one of them or outside
    uint zone_dust;       // 0: no dust in them or outside; bit 0: some, bits 8 to 15: the share outside them
    uint zones_at;        // where in bolt_buffer they are
    uint zone_fog;        // their fog over the view: a read descriptor and 1 (0: none made)
    float4 outside;       // outside them all: cloud cover and density, the ground's wetness and snow cover
    // Metres from the camera what falls in the zones is fog (150 in one, none outside them, growing
    // over an edge); further off the cloud pass draws it, as curtains (sky.slang march_fall).
    float fall_near;
    float2 outside_fog;   // the fog's density and falloff there
    float outside_ice;
};
// Light in the air (fog_light.slang): froxels across, up and deep, the
// slices side by side (gpu: renderer.cpp's of the same names).
static const uint k_fog_light_width = 160;
static const uint k_fog_light_height = 90;
static const uint k_fog_light_slices = 64;
// How open the air round the camera is to the sky (air_shelter.slang): metre cells, a side and up,
// the layers side by side (renderer.cpp's of the same names).
static const uint k_shelter_cells = 32;
static const uint k_shelter_layers = 12;
// Where in its cell each is asked: the middle of a voxel of 0.25 m and of 0.5 m (on a voxel's face,
// rounding would pick the side, another as the camera moves).
static const float k_shelter_at = 0.625;
// The weather zones' fog over the view (sky.slang cs_zone_fog): rays across and up, marks along
// each, side by side as the slices above (gpu: renderer.cpp's of the same names).
static const uint k_zone_fog_width = 256;
static const uint k_zone_fog_height = 144;
static const uint k_zone_fog_marks = 48;
// The marks lie at distances that grow by a fixed ratio (near the camera some 8 m apart).
static const float k_zone_fog_from = 60.0;
static const float k_zone_fog_to = 30000.0;
// Metres under the weather's ground level they go down to: under it a fog that thins with height
// grows without end, and none of that is seen.
static const float k_zone_fog_under = 150.0;
// The most of the fog's light the sun's shadow takes away (fog_sun_share).
static const float k_fog_sun_most = 0.75;
static const uint k_cover_bodies = 64;      // big bodies over the cover map at most (gpu: renderer.h k_cover_bodies)
static const uint k_cover_size = 256;       // texels a side (gpu: renderer.cpp k_cover_size)
static const float k_cover_near = 0.25;     // metres a texel of its near square (Sky::cover_near): the finest voxels' size
static const float k_cover_low = 1.5;       // metres over a surface under which what covers it is a thing, not a roof
static const float k_cover_own = 2.5;       // metres a leaning surface may climb in its own texels
static const float k_deck_fill = 0.6;   // an overcast's fill of the gaps between its clouds (the outline's level)
static const float k_deck_swell = 0.4;  // how far the fill swings with the pattern (thick and thin places)
static const float k_deck_base = 0.25;  // how far up the layer its base sits where it is thinnest
static const float k_deck_base_metres = 400.0; // and at most
static const float k_wet_rough = 0.4;    // a wet surface's roughness at most (wet tarmac: dark with a soft sheen, shapes only at a shallow angle; a puddle is the mirror. 0.14 made the whole road one, 0.26 still showed the tree line: pictures look1, look2)
static const float k_puddle_low = 0.2;   // the puddles' level in the ground's hollows (0 to 1) as they start
static const float k_puddle_high = 0.36; // and on soaked ground
static const float k_puddle_bed = 0.75;  // a puddle's bed against the wet ground round it (the soaked ring's own share)
static const float k_weather_wrap = 4096.0; // metres: ground patterns repeat this far
static const float k_drift_cycle = 4.0; // seconds: blown snow's layers start again (3584 s of wrapped time holds a whole number)

Sky load_sky(uint descriptor, uint offset) {
    ByteAddressBuffer b = read_buffer(descriptor);
    const float4 r0 = load4(b, offset);
    const float4 r1 = load4(b, offset + 16);
    const float4 r2 = load4(b, offset + 32);
    const float4 r3 = load4(b, offset + 48);
    const float4 r4 = load4(b, offset + 64);
    const float4 r5 = load4(b, offset + 80);
    const float4 r6 = load4(b, offset + 96);
    const float4 r7 = load4(b, offset + 112);
    const uint4 r8 = b.Load4(offset + 128);
    const uint4 r9 = b.Load4(offset + 144);
    const float4 r10 = load4(b, offset + 160);
    Sky s;
    s.sun_direction = r0.xyz;
    s.cloud_cover = r0.w;
    s.sun_light = r1.xyz;
    s.cloud_density = r1.w;
    s.sky_light = r2.xyz;
    s.cloud_base = r2.w;
    s.ground_light = r3.xyz;
    s.cloud_top = r3.w;
    s.cam_xz = float2(r4.x, r4.z);
    s.cam_alt = r4.y;
    s.cloud_tile = r4.w;
    s.fog_density = r5.x;
    s.fog_falloff = r5.y;
    s.haze = r5.z;
    s.cloud_steps = r5.w;
    s.shadow_origin = r6.xy;
    s.shadow_size = r6.z;
    s.flags = asuint(r6.w);
    s.half_size = r7.xy;
    s.full_size = r7.zw;
    s.sky_view = r8.x;
    s.cloud_map = r8.y;
    s.cloud_shadow = r8.z;
    s.clouds_a = r8.w;
    s.clouds_b = r9.x;
    s.depth = r9.y;
    s.multi_scatter = r9.z;
    s.aerial = r9.w;
    s.sun_top = r10.xyz;
    s.aerial_far = r10.w;
    const float4 r11 = load4(b, offset + 176);
    const float4 r12 = load4(b, offset + 192);
    const float4 r13 = load4(b, offset + 208);
    const float4 r14 = load4(b, offset + 224);
    const uint4 r15 = b.Load4(offset + 240);
    const uint4 r16 = b.Load4(offset + 256);
    s.rain = r11.x;
    s.snow = r11.y;
    s.wetness = r11.z;
    s.snow_cover = r11.w;
    s.wind = r12.xy;
    s.time = r12.z;
    s.cover = asuint(r12.w);
    s.cover_origin = r13.xy;
    s.cover_size = r13.z;
    s.weather_flags = asuint(r13.w);
    s.place = r14.xy;
    s.pixel_angle = r14.z;
    s.atmosphere = asuint(r14.w);
    s.blown = float((s.atmosphere >> 8u) & 255u) / 255.0;
    s.ice = float(s.atmosphere >> 16u) / 65535.0;
    s.voxel_pool = r15.x;
    s.voxel_table = r15.y;
    s.voxel_levels = r15.z;
    s.voxel_levels_offset = r15.w;
    s.voxel_level_count = r16.x;
    s.voxel_bricks_per_axis = r16.y;
    s.aerial_through = r16.z;
    s.sky_ambient = r16.w;
    const float4 r17 = load4(b, offset + 272);
    const float4 r18 = load4(b, offset + 288);
    const float4 r19 = load4(b, offset + 304);
    const float4 r20 = load4(b, offset + 320);
    s.celestial_x = r17.xyz;
    s.stars = r17.w;
    s.celestial_y = r18.xyz;
    s.moon = r18.w;
    s.celestial_z = r19.xyz;
    s.moon_lit = r19.w;
    s.moon_sun = r20.xyz;
    const uint land = asuint(r20.w);
    s.ground_albedo = float3(float(land & 255u), float((land >> 8u) & 255u), float((land >> 16u) & 255u)) / 255.0;
    const float4 r21 = load4(b, offset + 336);
    s.fog_light = asuint(r21.x);
    s.fog_light_far = r21.y;
    s.cover_bodies = asuint(r21.z);
    s.cover_falling = asuint(r21.w);
    const uint4 r22 = b.Load4(offset + 352);
    s.cloud_noise = r22.x;
    s.cloud_stir = r22.y;
    s.stir_origin = asfloat(r22.zw);
    const float4 r23 = load4(b, offset + 368);
    s.stir_size = r23.x;
    s.stir_keep = r23.y;
    s.stir_rim_keep = r23.z;
    s.stir_shift = asuint(r23.w);
    const uint4 r24 = b.Load4(offset + 384);
    s.cloud_stir_last = r24.x;
    s.cloud_bodies = r24.y;
    s.storm_count = min(r24.z, k_max_storms);
    s.night = asfloat(r24.w);
    const float4 r25 = load4(b, offset + 400);
    s.billow_xz = r25.xy;
    s.fog_floor = r25.z;
    const float4 r26 = load4(b, offset + 416);
    s.drift_place = float2(r25.w, r26.x);
    s.fall_lift = r26.y;
    s.place_y = r26.z;
    s.flash = r26.w;
    const float4 r27 = load4(b, offset + k_bolt_at);
    s.bolt_light = r27.x;
    s.bolt_near = r27.y;
    s.high_at = r27.zw;
    const float4 high_cloud = load4(b, offset + k_high_cloud_at);
    s.high_clouds = high_cloud.x;
    s.high_cloud_map = uint(high_cloud.y);
    s.aurora_seen_at = high_cloud.z;
    s.aurora_land = high_cloud.w;
    s.bolt_buffer = descriptor;
    s.bolt_offset = offset + k_bolt_at + 16u;
    const float4 cold = load4(b, offset + k_cold_at);
    s.sea_ice = cold.x;
    s.sea_smoke = cold.y;
    s.dust = cold.z;
    const uint dust_look = b.Load(offset + k_cold_at + 12u);
    s.dust_color = float3(float(dust_look & 255u), float((dust_look >> 8u) & 255u), float((dust_look >> 16u) & 255u)) / 255.0;
    s.dust_blown = float(dust_look >> 24u) / 255.0;
    s.rainbow = load4(b, offset + k_rainbow_at).x;
    s.aurora = load4(b, offset + k_rainbow_at).y;
    s.aurora_map = uint(load4(b, offset + k_rainbow_at).z);
    s.aurora_soft = load4(b, offset + k_rainbow_at).w;
    const uint4 zones = b.Load4(offset + k_zones_at);
    s.zone_count = min(zones.x, k_max_sky_zones);
    s.zones_on = (1u << s.zone_count) - 1u;
    s.zone_clouds = zones.y;
    s.outside_ice = asfloat(zones.z);
    s.zone_dust = zones.w;
    s.zones_at = offset + k_zones_at + 48u;
    s.outside = load4(b, offset + k_zones_at + 16u);
    const float4 outside_fog = load4(b, offset + k_zones_at + 32u);
    s.outside_fog = outside_fog.xy;
    s.fall_near = outside_fog.z;
    s.zone_fog = b.Load(offset + k_zones_at + 44u);
    const float4 under = load4(b, offset + k_under_at);
    s.under = under.x;
    s.high_cloud_kinds = uint3(under.yzw);
    s.shelter = load4(b, offset + k_under_at + 16u);
    s.cover_near = load4(b, offset + k_under_at + 32u);
    return s;
}

// --- Weather zones --------------------------------------------------------------

// Zone `i`'s sixteen bytes at `at`.
float4 sky_zone(Sky s, uint i, uint at) { return load4(read_buffer(s.bolt_buffer), s.zones_at + i * 80u + at); }

// Metres (`width` at most, either way) a zone's outline lies off its circle at `from` its middle,
// in bends some `width` * 4 long: a circle seen from the air or against the sky reads as cut out.
float zone_bends(float2 from, float width) {
    const float2 q = from / max(width, 1.0);
    return width * (0.5 * sin(q.x * 1.31 + 1.7 * sin(q.y * 0.83 + 0.6)) + 0.3 * sin(q.y * 2.17 + 1.3 * sin(q.x * 1.57 + 2.1)) +
                    0.2 * sin((q.x + q.y) * 3.1 + sin(q.x * 2.3 - q.y * 2.9)));
}

// How much of a zone with an outline that bends (by `bends` metres at most) is at a place. (Most
// places are well in or well out: no bends to work out there.)
float sky_zone_reach_bent(float4 shape, float2 xz, float bends) {
    const float2 from = xz - shape.xy;
    const float off = length(from);
    if (off >= shape.z + bends) {
        return 0.0;
    }
    if (off <= shape.z - shape.w - bends) {
        return 1.0;
    }
    const float t = saturate((shape.z + (bends > 0.0 ? zone_bends(from, bends) : 0.0) - off) / shape.w);
    return t * t * (3.0 - 2.0 * t);
}

// How much of a zone (its middle's x and z, radius and edge) is at a camera-relative place
// (as world::weather_zone_reach).
float sky_zone_reach(float4 shape, float2 xz) {
    const float t = saturate((shape.z - length(xz - shape.xy)) / shape.w);
    return t * t * (3.0 - 2.0 * t);
}

// The clouds' cover (x) and density (y) over a camera-relative place.
float2 cloud_here(Sky s, float2 xz) {
    if (s.zone_count == 0u) {
        return float2(s.cloud_cover, s.cloud_density);
    }
    float2 here = s.outside.xy;
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        const float4 shape = sky_zone(s, i, 0u) + float4(0.0, 0.0, k_zone_cloud_out, k_zone_cloud_edge);
        const float2 rim = sky_zone(s, i, 64u).xy; // its bank, its clouds' strength
        const float reach = sky_zone_reach_bent(shape, xz, k_zone_cloud_bends * rim.x);
        if (reach > 0.0) {
            const float2 own = sky_zone(s, i, 16u).xy;
            const float share = reach * rim.y;
            // (A place with no cloud has no say in how dense it is.)
            const float weigh = share * own.x / max(lerp(here.x, own.x, share), 1e-4);
            here = float2(lerp(here.x, own.x, share), lerp(here.y, own.y, saturate(weigh)));
        }
    }
    return here;
}

// The ground at a camera-relative place: its wetness, snow cover, and ice on still water.
float3 ground_here(Sky s, float2 xz) {
    if (s.zone_count == 0u) {
        return float3(s.wetness, s.snow_cover, s.ice);
    }
    float3 here = float3(s.outside.zw, s.outside_ice);
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        const float4 shape = sky_zone(s, i, 0u);
        const float reach = sky_zone_reach_bent(shape, xz, 0.3 * min(shape.w, 1000.0) * sky_zone(s, i, 64u).x);
        if (reach > 0.0) {
            const float2 more = sky_zone(s, i, 48u).xy;
            here = lerp(here, float3(sky_zone(s, i, 16u).zw, more.x), reach * more.y);
        }
    }
    return here;
}

// The zones within `margin` metres (and their clouds' reach) of a ray from the camera, a bit each.
uint zones_along(Sky s, float3 dir, float margin) {
    uint on = 0u;
    [loop] for (uint i = 0u; i < s.zone_count; ++i) {
        const float4 shape = sky_zone(s, i, 0u);
        // (Or its curtains and its bank, whose rims go off the circle by a share of the edge.)
        const float reach = shape.z + max(k_zone_cloud_out + margin, 0.45 * shape.w);
        const float t = max(dot(shape.xy, dir.xz), 0.0) / max(dot(dir.xz, dir.xz), 1e-8);
        const float2 off = shape.xy - dir.xz * t;
        if (dot(off, off) < reach * reach) {
            on |= 1u << i;
        }
    }
    return on;
}

// How far the night has come (0 by day, 1 at night): from the sun 7 degrees
// under the horizon to 10 (sin -0.1219 to -0.1736, where the moon takes
// over as the light; from 7, as the dusk's own glow is eased out from 6 to 10: coming in over
// the last degree alone, the sky dipped under the night's level at 9 and rose again). The ambient table goes over to the flat sky_light
// and ground_light by it (cs_sky_ambient); by 9 degrees under, the sun's
// share of those is down to the stars' (world's k_dusk_ends), so they are
// the night's own light all the way.
float sky_night(Sky s) {
    return s.moon > 0.5 ? 1.0 : 1.0 - saturate((s.sun_direction.y + 0.1736) / 0.0517);
}

// The night sky's own glow against the light it gives (the flat sky_light:
// an even sky as bright as that would give all of it): half along the
// horizon, where the land, lit by the whole, is still the darker, and
// falling away overhead (as the real night's does, the air there thinner
// to look through) so the sky is not one flat sheet and the stars stand
// out of it; under clouds a third all over, as they are drawn at night.
static const float k_night_glow = 0.5;
static const float k_night_glow_overhead = 0.12;
static const float k_night_glow_clouded = 0.33;

// The ambient light from above and from below (as Lighting's sky_light
// and ground_light, which they stand for): with the physical sky, its own.
float3 sky_light_of(Sky s) {
    return (s.atmosphere & 4u) != 0u ? sh_irradiance(s.sky_ambient, float3(0.0, 1.0, 0.0)) : s.sky_light;
}

float3 ground_light_of(Sky s) {
    return (s.atmosphere & 4u) != 0u ? sh_irradiance(s.sky_ambient, float3(0.0, -1.0, 0.0)) : s.ground_light;
}

// --- Geometry over a round earth ----------------------------------------------

// Where a ray from the camera (`alt` metres up, direction's y `dir_y`)
// meets the sphere `height` metres up: (near, far) distances; far < 0:
// it does not. Written so the earth's radius does not swamp float
// precision (the product of the roots is exact, and the larger root comes
// from no cancellation).
float2 sphere_hits(float alt, float height, float dir_y) {
    const float c = (alt - height) * (2.0 * k_earth_radius + alt + height);
    const float b = (k_earth_radius + alt) * dir_y;
    const float disc = b * b - c;
    if (disc < 0.0) {
        return float2(-1.0, -1.0);
    }
    const float sq = sqrt(disc);
    const float q = -(b + (b >= 0.0 ? sq : -sq));
    const float other = q != 0.0 ? c / q : 0.0;
    return float2(min(q, other), max(q, other));
}

// The height above y = 0 of a camera-relative point (the earth curving away).
float height_at(float alt, float3 p) {
    const float3 centre_to = p + float3(0.0, k_earth_radius + alt, 0.0);
    return length(centre_to) - k_earth_radius;
}

// --- Atmosphere ---------------------------------------------------------------

float rayleigh_phase(float mu) { return 3.0 / (16.0 * k_pi_sky) * (1.0 + mu * mu); }

float hg_phase(float mu, float g) {
    const float g2 = g * g;
    return (1.0 - g2) / (4.0 * k_pi_sky * pow(max(1.0 + g2 - 2.0 * g * mu, 1e-4), 1.5));
}

// Extinction per metre at a height (air and haze).
float3 air_extinction(float h, float haze) {
    const float rho_r = exp(-max(h, 0.0) / k_rayleigh_height);
    const float rho_m = exp(-max(h, 0.0) / k_mie_height);
    return k_rayleigh * rho_r + k_mie * k_mie_extinction * haze * rho_m;
}

// The fraction of sunlight reaching a height `h` along `sun` (a few steps
// to the top of the air; none below the horizon there).
float3 sun_transmittance(float h, float3 sun, float haze) {
    const float2 ground = sphere_hits(h, 0.0, sun.y);
    if (ground.x > 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    const float2 top = sphere_hits(h, k_atmosphere_top, sun.y);
    const float length_up = max(top.y, 0.0);
    float3 depth = float3(0.0, 0.0, 0.0);
    const uint steps = 6;
    const float ds = length_up / float(steps);
    for (uint i = 0; i < steps; ++i) {
        const float t = (float(i) + 0.5) * ds;
        depth += air_extinction(height_at(h, sun * t), haze) * ds;
    }
    return exp(-depth);
}

// The multiple-scattering table (sky.slang's cs_sky_multi): by the sun's
// cosine from the zenith across, the square root of the height up.
float2 multi_uv(float h, float mu_s) {
    const float2 f = float2(saturate(mu_s * 0.5 + 0.5), sqrt(saturate(h / k_atmosphere_top)));
    return (f * float(k_multi_size - 1) + 0.5) / float(k_multi_size);
}

// The light scattered more than once arriving at a height, per unit of
// scattering (times the sun above the air: Hillaire's Psi_ms).
float3 multi_scattering(Sky s, float h, float mu_s) {
    return read_texture(s.multi_scatter).SampleLevel(get_sampler(k_sampler_linear_clamp), multi_uv(h, mu_s), 0.0).rgb;
}

// How much of the sun's direct light reaches the air at height `h` past a
// cloud deck: under it, what the deck leaves (little under an overcast, none
// under a storm's); through it, more and more of it; over it, all. Broken
// cloud (cover 0.6 and less) leaves the air as it is: its shadows fall in
// patches, the clear sky between them as bright as ever.
// The clouds' mean shade of the sun's light at the ground (none: 1): a deck's grey share of
// it, and under a broad deck none of a low sun's (it reaches under only through many kilometres
// of cloud), as cloud_air_shade takes it from the air.
float cloud_mean_shade_of(Sky s, float2 clouds) { // (`clouds`: their cover and density)
    if ((s.flags & 1u) == 0u) {
        return 1.0;
    }
    const float broad = smoothstep(0.6, 0.95, clouds.x);
    return (1.0 - 0.65 * saturate(clouds.x) * saturate(clouds.y)) *
           lerp(1.0, smoothstep(0.0, 0.25, s.sun_direction.y), broad);
}
float cloud_mean_shade(Sky s) { return cloud_mean_shade_of(s, float2(s.cloud_cover, s.cloud_density)); }

float cloud_air_shade(Sky s, float h) {
    if ((s.flags & 1u) == 0u || s.cloud_cover <= 0.6) {
        return 1.0;
    }
    const float broad = smoothstep(0.6, 0.95, s.cloud_cover);
    const float shut = broad * (0.5 + 0.5 * saturate(s.cloud_density));
    // A low sun's light reaches under a broad deck only through many kilometres of it (the
    // light let through is the deck's diffuse glow, already in the sky's light): what was left
    // lit the air under an overcast or a snowfall at dawn and dusk brown-orange.
    const float low = lerp(1.0, smoothstep(0.0, 0.25, s.sun_direction.y), broad);
    return lerp((1.0 - shut) * low, 1.0, saturate((h - s.cloud_base) / max(s.cloud_top - s.cloud_base, 1.0)));
}

// How much of the air's light at height `h`, `t` metres along the view, reaches a camera `alt`
// metres up past a cloud deck between them: from under the deck the air over it (lit by a low
// sun, orange or bright) is seen only through it, so little of it under an overcast and none
// under a storm's. Only past the distance the layer fades out over (sky.slang's cs_clouds: 25
// to 55 km): nearer, the clouds drawn over the sky hide it already, and the sky's light from
// overhead (the ambient table, the deck's own light) keeps the air above it. Broken cloud
// (cover 0.6 and less): all of it, its gaps letting it through. Eased out as the camera rises
// through the layer (no step at its base).
float cloud_view_through(Sky s, float alt, float h, float t) {
    if ((s.flags & 1u) == 0u || s.cloud_cover <= 0.6 || alt >= s.cloud_top) {
        return 1.0;
    }
    const float thick = max(s.cloud_top - s.cloud_base, 1.0);
    const float shut = smoothstep(0.6, 0.95, s.cloud_cover) * (0.5 + 0.5 * saturate(s.cloud_density)) *
                       saturate((s.cloud_top - alt) / thick) * smoothstep(25000.0, 55000.0, t);
    return 1.0 - shut * saturate((h - s.cloud_base) / thick);
}

// What a metre of air `h` metres up sends towards the eye (per unit of the
// sun above the air), with the view's phases `pr` (air) and `pm` (haze):
// sunlight scattered once, and with `multi` the light scattered many times.
float3 air_scattering(Sky s, float h, float pr, float pm, bool multi) {
    const float rho_r = exp(-max(h, 0.0) / k_rayleigh_height);
    const float rho_m = exp(-max(h, 0.0) / k_mie_height);
    const float3 sr = k_rayleigh * rho_r;
    const float sm = k_mie * s.haze * rho_m;
    // (Under the cloud layer the sun's own light on the air is shaded as the ground is: a low
    // sun lit the haze over the land under an overcast or a storm bright orange, and lit the
    // horizon under a shut deck as on a clear day.)
    float3 c = sun_transmittance(h, s.sun_direction, s.haze) * (sr * pr + sm * pm) * cloud_air_shade(s, h);
    if (multi) {
        // (Half of it shaded as well: all of the sun's light under a deck gone but the light
        // scattered many times left the horizon under an overcast a dark blue band.)
        c += multi_scattering(s, h, s.sun_direction.y) * (sr + sm) * lerp(1.0, cloud_air_shade(s, h), 0.5);
    }
    return c;
}

// The sky's light along `dir` from a camera `alt` metres up: sunlight
// scattered on the way (once, or with `multi` many times), and under the
// horizon the land (`sky_table`: the sky's light on it from the ambient
// table, which must be filled; else the flat sky_light).
float3 sky_radiance(Sky s, float3 dir, float alt, bool multi, bool sky_table) {
    const float2 top = sphere_hits(alt, k_atmosphere_top, dir.y);
    const float2 ground = sphere_hits(alt, 0.0, dir.y);
    float far_end = max(top.y, 0.0);
    if (ground.x > 0.0) {
        far_end = min(far_end, ground.x);
    }
    // (From above the air the steps start where the ray enters it: none wasted in empty space.)
    const float start = alt > k_atmosphere_top ? clamp(top.x, 0.0, far_end) : 0.0;
    const float mu = dot(dir, s.sun_direction);
    const float pr = rayleigh_phase(mu);
    const float pm = hg_phase(mu, k_mie_g);
    float3 sum = float3(0.0, 0.0, 0.0);
    float3 view_depth = float3(0.0, 0.0, 0.0);
    const uint steps = 24;
    float prev = start;
    for (uint i = 0; i < steps; ++i) {
        // Steps bunch up near the camera, where the air is densest.
        const float f = (float(i) + 0.5) / float(steps);
        const float t = start + (far_end - start) * f * f;
        const float ds = t - prev;
        prev = t;
        const float h = height_at(alt, dir * t);
        view_depth += air_extinction(h, s.haze) * ds;
        // (Past a deck the camera is under, only what comes through it: the low sun lit the air
        // over the deck out at the horizon, an orange band under a blizzard's sky at sunset.)
        sum += exp(-view_depth) * air_scattering(s, h, pr, pm, multi) * (cloud_view_through(s, alt, h, t) * ds);
    }
    float3 land = float3(0.0, 0.0, 0.0);
    if (ground.x > 0.0) {
        // The ray ends on the ground: the land out to the horizon past the scene's own ground, seen
        // through the air between (without it the sky under the horizon is only that air's light,
        // near black from high up). Lit as the scene's ground beside it is, so the two meet without
        // a step at any hour or weather: by the sun's light at the ground (Lighting's, the moon's at
        // night) under the clouds' mean shade (cs_sky_ambient's), and by the sky's light from above
        // (`sky_table`: last frame's ambient table, which reads this one's upper rows only). Its
        // colour the scene's (Sky::ground_color), white under snow.
        const float shade = cloud_mean_shade(s);
        const float3 falls = s.sun_light * (saturate(s.sun_direction.y) * shade / k_pi_sky) +
                             (sky_table ? sky_light_of(s) : s.sky_light);
        const float3 albedo = lerp(s.ground_albedo, float3(0.8, 0.8, 0.8), saturate(s.zone_count > 0u ? s.outside.w : s.snow_cover));
        // (Seen by night as the scene's ground is: a cool grey.)
        land = exp(-view_depth) * albedo * falls;
    }
    float3 air = sum * s.sun_top;
    if (ground.x > 0.0) {
        // (The land and the air over it seen by night as the scene's ground is: a cool grey.)
        return night_seen_by(s.night, air + land);
    }
    if (ground.x <= 0.0) {
        // The night's sky glows with the light it is said to give (the flat sky_light the ambient
        // table holds at night, from the stars and the moon), so the land, lit by that, stands
        // dark against the sky and not bright under a black one.
        const float clouded = (s.flags & 1u) != 0u ? saturate(s.cloud_cover) : 0.0;
        const float low = 1.0 - saturate(dir.y);
        const float clear = lerp(k_night_glow_overhead, k_night_glow, low * low * low);
        // (Without the northern lights' share of it: they are drawn themselves.)
        // (Their colour taken out with it, weather.cpp's k_aurora_colour, of brightness 1: by the
        // share alone what was left kept the mix's green, and a strong display washed the whole
        // sky teal, the stars' side too.)
        const float3 own = max(s.sky_light - float3(0.45, 1.2, 0.65) * (s.aurora_land * dot(s.sky_light, float3(0.2126, 0.7152, 0.0722))), 0.0);
        air = max(air, own * (sky_night(s) * lerp(clear, k_night_glow_clouded, clouded)));
    }
    return air + land;
}

// The sky view table: azimuth from the sun (0 to pi) across, elevation
// down (more rows near the horizon).
float2 sky_view_uv(float3 dir, float3 sun) {
    const float elevation = asin(clamp(dir.y, -1.0, 1.0));
    const float v = 0.5 - 0.5 * sign(elevation) * sqrt(abs(elevation) / (0.5 * k_pi_sky));
    const float a = atan2(dir.z, dir.x) - atan2(sun.z, sun.x);
    const float u = abs(atan2(sin(a), cos(a))) / k_pi_sky;
    const float2 size = float2(k_sky_view_width, k_sky_view_height);
    return (float2(u, v) * (size - 1.0) + 0.5) / size;
}

float3 sky_view_dir(float2 uv, float3 sun) {
    const float2 size = float2(k_sky_view_width, k_sky_view_height);
    const float2 f = saturate((uv * size - 0.5) / (size - 1.0));
    const float s = 0.5 - f.y; // 0.5 up, -0.5 down
    const float elevation = sign(s) * (2.0 * s) * (2.0 * s) * 0.5 * k_pi_sky;
    const float azimuth = atan2(sun.z, sun.x) + f.x * k_pi_sky;
    const float c = cos(elevation);
    return float3(c * cos(azimuth), sin(elevation), c * sin(azimuth));
}

float3 sample_sky(Sky s, float3 dir) {
    const float2 uv = sky_view_uv(dir, s.sun_direction);
    return read_texture(s.sky_view).SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0).rgb;
}

// A hash of a cell to three values in [0, 1).
float3 star_hash(int3 cell) {
    uint3 v = uint3(cell) * uint3(1664525u, 1013904223u, 2654435761u);
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return float3(v & 0xFFFFu) / 65536.0;
}

// The stars along a world direction: a fixed field in the sky's own frame
// (one star at most per cell of a 3D grid over the unit sphere, about
// 7000 above the horizon, their brightness falling off as a power, most
// faint), each drawn a pixel or so wide (s.pixel_angle) so it neither
// flickers nor vanishes as the view turns, and the Milky Way's faint
// band. Dimmed towards the horizon by the thicker air. No twinkling: no
// noise from frame to frame. At s.stars 1 they are set for a night's
// exposure (a moonless night's ground is lit about 1/2000 of the day's:
// the faint ones just show, the brightest burn white).
float3 star_light(Sky s, float3 dir) {
    const float3 e = float3(dot(s.celestial_x, dir), dot(s.celestial_y, dir), dot(s.celestial_z, dir));
    const float cells = 96.0;
    const float3 p = e * cells;
    // A star's radius in cells: at most a quarter, so all it lights is
    // within half a cell of it and the 8 cells round p - 0.5 hold every
    // star that can reach p (in views under about 330 pixels tall at 60
    // degrees the cap makes them narrower than a pixel).
    const float spread = clamp(s.pixel_angle * cells * 0.75, 0.02, 0.25);
    const int3 base = int3(floor(p - 0.5));
    float3 light = float3(0.0, 0.0, 0.0);
    for (int i = 0; i < 8; ++i) {
        const int3 cell = base + int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        const float3 h = star_hash(cell);
        if (h.x > 0.12) continue; // about one cell in eight near the sphere holds one
        // Where it is: jittered in its cell, on the sphere; kept only where
        // that is still in its own cell (each star belongs to one cell).
        const float3 at = normalize(float3(cell) + 0.5 + (star_hash(cell + int3(17, 31, 47)) - 0.5) * 0.8) * cells;
        if (any(int3(floor(at)) != cell)) continue;
        const float3 d = p - at;
        const float r2 = dot(d, d) / (spread * spread);
        if (r2 > 4.0) continue;
        // Most faint, a few bright; warmer and cooler around white.
        const float bright = pow(h.y, 6.0) * 40.0 + 0.3;
        const float3 tint = lerp(float3(1.0, 0.82, 0.62), float3(0.72, 0.82, 1.0), h.z);
        // The same light however wide it is drawn (a smaller spot is brighter).
        light += tint * (bright * exp(-r2 * 2.0) / (spread * spread * 1.6e6));
    }
    // The Milky Way: a soft band round the galactic plane (its north pole
    // at right ascension 192.9 degrees, declination 27.1).
    const float3 pole = float3(-0.8676, -0.1981, 0.4560);
    const float band = exp(-pow(dot(e, pole) / 0.16, 2.0));
    const float clumps = 0.6 + 0.4 * sin(e.x * 23.0 + sin(e.y * 17.0) * 2.0) * sin(e.z * 19.0 + e.y * 7.0);
    light += float3(0.85, 0.88, 1.0) * (band * clumps * 0.0003);
    const float air = saturate(dir.y * 6.0 + 0.1); // the thick air near the horizon
    return light * (s.stars * air);
}

// --- The aurora ---------------------------------------------------------------

static const float k_aurora_light = 0.0015;// a curtain's light seen square on at its brightest, as the stars' (a night's exposure)
static const float k_aurora_foot = 97.0;   // km: the curtains' lower edge
static const float k_aurora_top = 290.0;   // km: where their red tops end
static const float k_aurora_tallest = 1.3; // a stretch of curtain against that, at most (aurora_light's `tall`)
static const int k_aurora_curtains = 5;
static const float k_aurora_thick = 2.0;   // km through a curtain

// A smooth noise along a line, 0 to 1 (the same again every 65536).
float aurora_noise(float x, uint seed) {
    const float i = floor(x);
    const float u = x - i;
    const float w = u * u * (3.0 - 2.0 * u);
    const uint a = uint(int(i)) & 0xFFFFu;
    return lerp(weather_unit(uint3(a, seed, 0x0A0Bu)), weather_unit(uint3((a + 1u) & 0xFFFFu, seed, 0x0A0Bu)), w);
}

// The same, coming round every `cells` (x not under 0): what drifts along it a whole number of
// rounds in the clock's 3584 s wrap has no jump there.
float aurora_noise_round(float x, uint seed, uint cells) {
    const float i = floor(x);
    const float u = x - i;
    const float w = u * u * (3.0 - 2.0 * u);
    const uint a = uint(int(i)) % cells;
    return lerp(weather_unit(uint3(a, seed, 0x0A0Bu)), weather_unit(uint3((a + 1u) % cells, seed, 0x0A0Bu)), w);
}
// Cells a second of a drift that goes `rounds` times round `cells` in the clock's wrap.
float aurora_drift(float rounds, float cells) { return rounds * cells / 3584.0; }

static const int k_aurora_spans = 24; // stretches of the ray looked through for a curtain's crossings

// The aurora's light by height (km): green from its foot (oxygen's 558 nm, brightest about
// 106 km), a thin violet hem under that in a strong display, red far above.
float3 aurora_glow(float h, float strength) {
    const float green = smoothstep(k_aurora_foot, 106.0, h) * exp(-max(h - 106.0, 0.0) / 45.0);
    // (The red a faint, soft fringe far up, plainer in a strong display: at 0.18 with a short
    // fade the tops stood as dark red blocks with cut edges over the green, a PC look.)
    const float red = smoothstep(130.0, 250.0, h) * smoothstep(k_aurora_top, 215.0, h) * (0.04 + 0.05 * strength);
    const float hem = smoothstep(k_aurora_foot - 1.0, 100.0, h) * smoothstep(108.0, 101.0, h) * strength * strength * 0.5;
    return float3(0.22, 1.0, 0.42) * green + float3(1.0, 0.16, 0.22) * red + float3(0.55, 0.3, 1.0) * hem;
}

// The northern lights along `dir`: five curtains hanging from 97 km up to some 290, standing
// in the world over a round earth (a walk does not move them, and their rays, upright there,
// draw together overhead as real ones do into a corona). Each is a wavy line over the ground
// lying east to west: so far north of the camera (km) `x` km to its east, three waves running
// along it both ways.
// Where the view ray, between the heights of the curtains' foot and top, crosses over a line
// is found (no steps through the sky to show as bands): the ray's stretch is cut in 24, the
// waves taken at each cut once for all five lines (a curtain's own phase is a constant turn of
// them), and each cut-to-cut change of side closed in on (the Illinois rule, three steps, and
// one of Newton's; the curtain's quick ripples then push the crossing along the ray), so a curtain folded back along the view shows each of its faces. Pairs of
// crossings closer than a cut are missed: under 1% of the light, looking along the curtains
// (with eight cuts it was 5 to 7%, and it showed: a fold's edge came out as a row of even
// scallops, one a cut, a twisted rope). Dear for a pixel, so only the map's texels do it.
// The curtain's light is taken at the ray's height there: green from its foot (oxygen's
// 558 nm, brightest about 106 km), a thin violet hem under that in a strong display, red far
// above; more of it where the ray runs along the curtain (its folds' bright edges), fine rays
// along it with ragged feet. They lie towards the pole (the stars' frame's z) and come
// overhead as `aurora` grows. The time's turns are whole in its 3584 s wrap: no jump. (At the
// stars' brightness 1, before k_aurora_light: what cs_aurora keeps in the map.)
float3 aurora_light(Sky s, float3 dir) {
    // (Faded out to nothing 1.2 degrees over the horizon, where it ends: no cut line.)
    const float air = saturate((dir.y - 0.02) * 6.0);
    if (s.aurora <= 0.0 || air <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    const float strength = saturate(s.aurora);
    const float2 pole = float2(s.celestial_z.x, s.celestial_z.z);
    const float pole_far = length(pole);
    const float2 north = pole_far > 1.0e-3 ? pole / pole_far : float2(0.0, -1.0);
    const float2 east = float2(-north.y, north.x);
    const float turn = s.time * (2.0 * k_pi_sky / 3584.0);
    // (The middle of the lit belt: 700 km to the north in a faint display, overhead in a full one.)
    // (Not right overhead at the fullest: the curtains then stand from behind the camera to
    // 500 km north, their feet from the zenith down to ten degrees over the horizon, the whole
    // northern sky hung with them. All of them overhead left the sky under 15 degrees empty.)
    const float belt_at = lerp(700.0, 220.0, strength);
    const float belt_wide = lerp(220.0, 420.0, strength);
    const float earth = 6371.0;
    const float flat = max(length(dir.xz), 1.0e-4);
    const float e = dot(dir.xz, east) / flat;
    const float n = dot(dir.xz, north) / flat;
    const float rise = dir.y / flat;
    // (Along the ground to where the ray is `h` up: h = d rise + d d / 2 earth.)
    const float rag = 10.0; // km: how far a ray's foot hangs under the curtain's
    const float low = k_aurora_foot - rag - 2.0;
    // (And 40 km of ground either way: a curtain the ray runs along, in its thickness, is lit
    // though the ray crosses its middle under its foot or over its top.)
    const float near = max(2.0 * low / (rise + sqrt(rise * rise + 2.0 * low / earth)) - 40.0, 0.0);
    // (To the tallest stretch's top: cut at k_aurora_top, a taller one's red ended in an edge.)
    const float top = k_aurora_foot + (k_aurora_top - k_aurora_foot) * k_aurora_tallest;
    const float far = 2.0 * top / (rise + sqrt(rise * rise + 2.0 * top / earth)) + 40.0;
    // The three waves at a cut, once for every curtain: at the first, then turned on by a cut's
    // step each time (the time is in them: the waves run along the lines).
    const float3 wave = float3(1.0 / 310.0, 1.0 / 83.0, 1.0 / 47.0);
    const float3 size = float3(70.0, 22.0, 7.0);
    // (The broad folds travel along the arcs at one to two and a half kilometres a second.)
    const float3 run = turn * float3(2.0, -12.0, 30.0);
    const float3 first = wave * (e * near) + run;
    const float3 on = wave * (e * (far - near) / float(k_aurora_spans));
    const float3 on_sin = sin(on);
    const float3 on_cos = cos(on);
    float3 cut_sin = sin(first);
    float3 cut_cos = cos(first);
    // Which side of each line the ray is on at the cut before: under 0 south of it (0: none before).
    float side[k_aurora_curtains] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    float3 light = float3(0.0, 0.0, 0.0);
    [loop] for (int j = 0; j <= k_aurora_spans; ++j) {
        const float from = lerp(near, far, float(j - 1) / float(k_aurora_spans));
        const float to = lerp(near, far, float(j) / float(k_aurora_spans));
        if (j > 0) {
            const float3 was = cut_sin;
            cut_sin = was * on_cos + cut_cos * on_sin;
            cut_cos = cut_cos * on_cos - was * on_sin;
        }
        [unroll] for (int k = 0; k < k_aurora_curtains; ++k) {
            const float phase = float(k) * 2.399;
            const float at = belt_at + (float(k) - 0.5 * float(k_aurora_curtains - 1)) * 130.0 + 40.0 * sin(phase * 3.1);
            // (A constant for each curtain: folded by the compiler.)
            const float3 turned = phase * float3(1.0, 1.7, 2.9);
            const float side1 = n * to - (at + dot(size, cut_sin * cos(turned) + cut_cos * sin(turned)));
            const float before = side[k];
            side[k] = side1;
            // (No crossing in most stretches: a real branch, so the search is run only where a
            // curtain is.)
            [branch] if (before * side1 < 0.0) {
                float d0 = from;
                float d1 = to;
                float f0 = before;
                float f1 = side1;
                float d = d0 + (d1 - d0) * f0 / (f0 - f1);
                int kept = 0; // which end the last step left in place: -1 the near one, 1 the far one
                [unroll] for (int step = 0; step < 3; ++step) {
                    const float fd = n * d - (at + dot(size, sin(wave * (e * d) + run + turned)));
                    // (An end left in place twice running has its value halved: a plain secant stalls
                    // on a bend and left dark specks.)
                    if (fd * f0 > 0.0) {
                        d0 = d;
                        f0 = fd;
                        f1 *= kept == 1 ? 0.5 : 1.0;
                        kept = 1;
                    } else {
                        d1 = d;
                        f1 = fd;
                        f0 *= kept == -1 ? 0.5 : 1.0;
                        kept = -1;
                    }
                    const float over = f0 - f1;
                    d = d0 + (d1 - d0) * f0 / (abs(over) > 1.0e-9 ? over : 1.0e-9);
                }
                // The line there.
                const float3 angle = wave * (e * d) + run + turned;
                const float way = (k & 1) == 0 ? 1.0 : -1.0;
                // Over the broad folds the curtain ripples as a drape does in a draught: folds 226,
                // 75 and 31 km long run along it at 2 to 2.5 km a second (the shortest passes in a
                // quarter of a minute), stronger in some stretches than others (a stretch comes
                // alive, kinks, and settles) and in a strong display. (With the broad folds alone,
                // the nearest 300 km long and minutes in passing, its shape hardly changed while the
                // rays slid along it: stiff, the owner's word, and in real-time footage a second
                // apart the line itself kinks and the kinks travel.)
                // The crossing is found on the broad line and then moved along the ray by what the
                // ripple shifts the line there, to the first order: ripple over `fall`, how fast the
                // ray leaves the line, eased to nothing where the ray runs along it (there a step
                // of Newton's onto the rippled line threw the crossing 12 km either way from one
                // texel or frame to the next: torn edges, a review's find). So it is where the
                // broad one is, pushed about smoothly in place and time, and never jumps.
                const float fall_broad = n - e * dot(size * wave, cos(angle));
                const float found = saturate(1.0 - abs(n * d - (at + dot(size, sin(angle)))) / 3.0);
                {
                    const float better = d - (n * d - (at + dot(size, sin(angle)))) / (abs(fall_broad) > 1.0e-3 ? fall_broad : 1.0e-3);
                    d = better > min(d0, d1) && better < max(d0, d1) ? better : d;
                }
                const float alive = aurora_noise_round((e * d + 3000.0) / 90.0 + float(k) * 13.0 + way * s.time * aurora_drift(1.0, 64.0) + 256.0, 103u, 64u);
                const float lively = (0.4 + 0.6 * strength) * (0.1 + 1.2 * alive);
                const float3 ripple_wave = float3(1.0 / 36.0, 1.0 / 11.9, 1.0 / 4.9);
                const float3 ripple_size = float3(28.0, 5.0, 1.5) * lively;
                const float3 ripple = ripple_wave * (e * d) + way * turn * float3(40.0, -120.0, 231.0) + phase * float3(2.3, 4.3, 7.1);
                const float rippled = dot(ripple_size, sin(ripple));
                const float line_at = at + dot(size, sin(wave * (e * d) + run + turned)) + rippled;
                // (Half the ripples' slope in how far the ray runs inside the curtain: a kink seen
                // edge on brightens, as a fold does, without every ripple flaring.)
                const float slope = dot(size * wave, cos(wave * (e * d) + run + turned)) + 0.5 * dot(ripple_size * ripple_wave, cos(ripple));
                // (Eased below a fall of 0.4: at most 1.25 times the ripple, some 55 km at the very most
                // and a few as a rule. Eased only below 0.15 a fold's two faces came in 60 km apart.)
                d = max(d + rippled * fall_broad / (fall_broad * fall_broad + 0.16), 0.0);
                const float x = e * d;
                // Its rays: fine upright streaks, some taller, their feet ragged. They stream along
                // the curtain one way (the next curtain's the other way), 2.2 to 4.5 km a second,
                // as real ones do; a second, coarser lot streams back through them at 1 km a
                // second, so a ray brightens, fades and is another one within a few seconds and
                // the pattern never just slides by. (They swung to and fro about one place before:
                // not what any aurora does.)
                const float along = x + 3000.0; // km, never under 0 (a ray meets a curtain within 2100 km)
                const float fine = along / 9.0 + float(k) * 17.0 + way * s.time * aurora_drift(2.0 + float(k % 3), 448.0) + 2048.0;
                const float ray = aurora_noise_round(fine, 79u, 448u);
                const float coarse = along / 13.0 + float(k) * 31.0 - way * s.time * aurora_drift(1.0, 256.0) + 512.0;
                // Not rayed from end to end: most of it is a smooth, even band, as most of a real
                // arc is in footage (soft ribbons of light, bright along the lower edge, with rays
                // only here and there, and those soft and broad), and the rayed stretches travel.
                // (All of it rayed fine and hard, it was a comb of ruled lines across the sky: the
                // greater part of what looked stiff.)
                const float rayed = smoothstep(0.45, 0.8, aurora_noise_round(along / 110.0 + float(k) * 19.0 - way * s.time * aurora_drift(1.0, 64.0) + 256.0, 107u, 64u));
                const float rays = lerp(0.6, 0.4 + 0.6 * ray * (0.5 + aurora_noise_round(coarse, 83u, 256u)), rayed);
                const float feet = along / 37.0 + float(k) * 5.0 + way * s.time * aurora_drift(1.0, 128.0) + 256.0;
                const float h = d * rise + d * d / (2.0 * earth) - rag * aurora_noise_round(feet, 89u, 128u);
                // Some stretches of it stand taller than others, and that too streams along.
                const float tall = 0.75 + (k_aurora_tallest - 0.75) * aurora_noise_round(along / 23.0 + float(k) * 11.0 + way * s.time * aurora_drift(2.0, 128.0) + 512.0, 97u, 128u);
                const float off_belt = (line_at - belt_at) / belt_wide;
                // Brightenings 70 km long run along it at 3.7 km a second (one passes in some
                // twenty seconds), the whole curtain swells and sinks over two and a half minutes,
                // and a strong display shimmers: a faint ripple of two seconds racing along it.
                const float surge = aurora_noise_round(along / 70.0 + float(k) * 7.0 + way * s.time * aurora_drift(3.0, 64.0) + 256.0, 101u, 64u);
                const float shimmer = 1.0 + 0.12 * strength * sin(turn * 1792.0 - way * x / 9.0 + phase);
                const float belt = exp(-off_belt * off_belt) * (0.6 + 0.4 * sin(turn * 24.0 + phase * 4.0)) * (0.25 + 1.5 * surge) * shimmer * (0.8 + 0.5 * alive);
                // The curtain is 2 km thick: the ray is inside it for `inside` km of ground (more
                // the more it runs along the curtain), climbing through `half` km of height either
                // way of the crossing. Its light is the mean by height over that climb, where the
                // curtain is lit, times the lit way: so a curtain seen end on, or from straight
                // under, is a soft band as wide as it is thick and not a hair line.
                const float inside = min(k_aurora_thick * sqrt(1.0 + slope * slope) / max(abs(n - e * slope), 1.0e-4), 150.0);
                const float climb = rise + d / earth;
                const float half = 0.5 * inside * climb;
                // (A taller stretch: the same glow drawn out upward from the foot.)
                const float from_h = max(h - half, k_aurora_foot - 1.0);
                const float to_h = min(h + half, k_aurora_foot + (k_aurora_top - k_aurora_foot) * tall);
                [branch] if (to_h > from_h) {
                    float3 glow = float3(0.0, 0.0, 0.0);
                    [unroll] for (int tap = 0; tap < 4; ++tap) {
                        glow += aurora_glow(k_aurora_foot + (lerp(from_h, to_h, (float(tap) + 0.5) / 4.0) - k_aurora_foot) / tall, strength);
                    }
                    const float lit = min(min((to_h - from_h) / max(climb, 1.0e-4), inside) / flat, 12.0 * k_aurora_thick);
                    light += glow * (0.25 * rays * belt * lit * found);
                }
            }
        }
    }
    // (A faint display is faint: by the strength's square.)
    return light * ((0.08 + 0.92 * strength * strength) * air);
}

static const float k_aurora_map_size = 1536.0; // src/aurora_map.h
static const float k_aurora_soft_size = 768.0; // the soft map, in the same texture under the sharp one

// The map's fold: the half of the sky over the horizon on a square (an octahedron's upper half
// turned 45 degrees: texels 0.04 to 0.16 degrees wide, the horizon round its rim).
float2 aurora_map_uv(float3 dir) {
    const float2 p = dir.xz / (abs(dir.x) + abs(dir.y) + abs(dir.z));
    return float2(p.x + p.y, p.x - p.y) * 0.5 + 0.5;
}
float3 aurora_map_dir(float2 uv) {
    const float2 q = uv * 2.0 - 1.0;
    const float2 p = float2(q.x + q.y, q.x - q.y) * 0.5;
    return normalize(float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y));
}

// The northern lights along `dir`, out of their map.
float3 aurora_seen(Sky s, float3 dir) {
    if (s.aurora <= 0.0 || dir.y <= 0.02) {
        return float3(0.0, 0.0, 0.0);
    }
    // (Half a texel off each map's edge: what lies past that is the other's.)
    const float2 uv = aurora_map_uv(dir);
    const float2 whole = float2(k_aurora_map_size, k_aurora_map_size + k_aurora_soft_size);
    float3 light = float3(0.0, 0.0, 0.0);
    if (s.aurora_soft < 1.0) {
        const float2 at = clamp(uv * k_aurora_map_size, 0.5, k_aurora_map_size - 0.5);
        light = read_texture(s.aurora_map).SampleLevel(get_sampler(k_sampler_linear_clamp), at / whole, 0.0).rgb * (1.0 - s.aurora_soft);
    }
    if (s.aurora_soft > 0.0) {
        const float2 at = clamp(uv * k_aurora_soft_size, 0.5, k_aurora_soft_size - 0.5) + float2(0.0, k_aurora_map_size);
        light += read_texture(s.aurora_map).SampleLevel(get_sampler(k_sampler_linear_clamp), at / whole, 0.0).rgb * s.aurora_soft;
    }
    return light * (k_aurora_light * s.aurora_seen_at);
}

// The sun with the moon before it (render::Sky::eclipse), over the sky `c`: what is left of the disc as bright as
// the whole sun's; and as the day goes, the corona round the moon, streaming furthest to two sides, and a
// dusk low all round the horizon, lit from beyond the moon's shadow. `disc`: the sun or moon, 0 to 1 (no stars there).
static const float k_sun_radius = 0.00465;         // radians (src/eclipse.h and world/clock.h have the same two)
static const float k_eclipse_moon_radius = 0.005;
float3 eclipsed_sun(Sky s, float3 c, float3 dir, float mu, float plain, float veil, out float disc) {
    const float3 sun = s.sun_light / s.moon_lit; // as it shines uncovered
    const float dark = saturate(-s.moon - 1.0);
    disc = 0.0;
    if (mu > 0.99) {
        const float3 to_moon = s.moon_sun;
        const float soft = max(0.5 * s.pixel_angle, 0.0001);
        const float3 off = dir - to_moon * dot(dir, to_moon);
        const float from_moon = length(off);
        const float apart = length(to_moon - s.sun_direction) / (k_sun_radius + k_eclipse_moon_radius);
        // (The plain sun's soft disc gives way to one with an edge, and the moon comes in, over the first tenth: no jump.)
        const float begun = 1.0 - smoothstep(0.9, 1.0, apart);
        const float moon = begun - begun * smoothstep(k_eclipse_moon_radius - soft, k_eclipse_moon_radius + soft, from_moon);
        const float from_sun = length(dir - s.sun_direction * mu);
        const float round = 1.0 - smoothstep(k_sun_radius - soft, k_sun_radius + soft, from_sun);
        const float face = lerp(plain, round, begun);
        // (Less the moon, not times what it leaves: with pixels wider than the two edges are apart, a ring of sun
        // shone round a moon that covers it whole.)
        c += sun * (max(face - moon, 0.0) * 2000.0 * veil);
        disc = max(face, moon);
        if (dark > 0.0) {
            const float x = max(from_moon / k_eclipse_moon_radius, 1.0);
            const float3 right = normalize(float3(-s.sun_direction.z, 0.0, s.sun_direction.x) + float3(1e-5, 0.0, 0.0));
            const float a = atan2(dot(off, cross(right, s.sun_direction)), dot(off, right) + 1e-9);
            const float far = 1.05 + 0.32 * cos(2.0 * a - 0.7) + 0.11 * sin(5.0 * a + 2.0) + 0.07 * sin(9.0 * a + 0.7) + 0.04 * sin(17.0 * a + 4.0);
            c += sun * float3(1.0, 0.97, 0.94) * (0.12 * dark * (1.0 - moon) * veil * pow(x, -4.6 / far));
        }
    }
    // (Over the horizon alone, dipped as it is from high up: the far land under it is lit as the scene's.)
    const float horizon = -sqrt(2.0 * max(s.cam_alt, 0.0) / 6.36e6);
    const float low = exp(-9.0 * abs(dir.y)) * smoothstep(horizon - 0.002, horizon + 0.002, dir.y);
    return c + dot(sun, float3(0.2126, 0.7152, 0.0722)) * float3(1.0, 0.5, 0.24) * (0.006 * dark * low);
}

// What the sky shows along `dir`: the air, the sun's disc (or the moon's,
// lit by its phase), and at night the stars behind them.
float3 sky_background(Sky s, float3 dir) {
    float3 c = sample_sky(s, dir);
    const float mu = dot(dir, s.sun_direction);
    const float4 high = high_clouds(s, dir, mu);
    c = lerp(c, high.rgb, high.a);
    float disc = smoothstep(0.99996, 0.99999, mu); // about half a degree across
    if (s.moon > 0.5) {
        // The moon's face: its true size (0.26 degrees in radius), lit from the sun with its terminator the phase and
        // no darkening towards the limb (Lommel-Seeliger: the full moon a
        // flat disc), the dark side faintly by the earth. Its light
        // (sun_light) is already scaled by the share lit: the face's own
        // brightness is not.
        // Its edge half a pixel soft either side (no crawl as it moves).
        const float radius = 0.0045;
        const float off = length(dir - s.sun_direction * mu); // the sine of the angle from its middle
        const float soft = max(0.5 * s.pixel_angle, 0.0001);
        disc = mu > 0.0 ? 1.0 - smoothstep(radius - soft, radius + soft, off) : 0.0;
        float shade = 0.0;
        if (disc > 0.0) {
            float3 across = (dir - s.sun_direction * mu) / radius;
            const float r2 = dot(across, across);
            if (r2 > 1.0) across *= rsqrt(r2); // (the soft edge: shaded as the limb)
            const float view = sqrt(saturate(1.0 - dot(across, across)));
            const float3 normal = across - s.sun_direction * view;
            const float lit = saturate(dot(normal, s.moon_sun));
            shade = 2.0 * lit / (lit + max(view, 0.05)) / max(s.moon_lit, 0.05) + 0.01;
        }
        c += s.sun_light * (disc * shade * 2000.0 * (1.0 - 0.6 * high.a));
    } else if (s.moon < -0.5) {
        const float plain = disc;
        c = eclipsed_sun(s, c, dir, mu, plain, 1.0 - 0.6 * high.a, disc);
    } else {
        c += s.sun_light * (disc * 2000.0 * (1.0 - 0.6 * high.a));
    }
    if (s.stars > 0.0 && dir.y > -0.05) {
        c += star_light(s, dir) * ((1.0 - disc) * (1.0 - high.a)); // (hidden behind the disc, veiled by the high cloud)
        c += aurora_seen(s, dir) * (1.0 - high.a);
    }
    return c;
}

// --- Clouds ---------------------------------------------------------------------

// The clouds' 2D pattern at a camera-relative point: r and g shape the
// coverage, b is detail, a varies how tall they grow.
float4 cloud_pattern(Sky s, float2 xz, float scale) {
    const float2 uv = (s.cam_xz + xz) / s.cloud_tile * scale;
    return read_texture(s.cloud_map).SampleLevel(get_sampler(k_sampler_linear_wrap), uv, 0.0);
}

// The high clouds (cirrus): thin ice cloud far above the rest, one flat
// layer on the round earth behind everything else in the sky: rgb its light,
// a how much of what is behind it it hides (never all: the sun and the
// brightest stars show through). Cirrus is ice drawn out of one place into a
// feather of fibres that fan, hook and fray, or into long streaks, or lies in
// fields of small round clouds: three textures made from pictures of the real
// kinds (assets/cirrus_*.bc4, tools/make_cirrus_textures.py), mixed by a map of
// where each is (sky.slang cs_high_cloud_map), over fields tens of kilometres
// wide. (Before it: smears of the clouds'
// pattern, brush strokes of white paint, the owner's water sandbox,
// 2026-12-26; three sizes of hair in bundles; heads with tails summed along
// lanes, parallel bands from end to end, "ours still dont look real" beside
// the owner's photographs, 2026-12-30; feathers drawn by rule: painted.) The frame
// it lies in is turned 20 degrees from +x (the high winds' way, not the
// ground's: the clouds keep their lie as the weather turns), bent by sums of
// sines (the pattern's 256 levels bent it in steps). The camera's place in the
// frame comes wrapped from the CPU (`high_at`), so it is exact far out and
// has no seam; the wind carries it with the other clouds. Lit by the sun as
// it is up there (white when the ground's light is already orange, the last
// cloud lit after sunset; by the moon's light at night, as faint as that
// is), brightest round the sun (ice scatters forward), plus a little of the
// sky's light; seen through the air between, so it pales into the horizon's
// haze. Sky pixels and water's mirror only: the sky's light tables and the other far reflections go
// without (it is thin), a planar mirror and the screen's reflections show it.
static const float k_high_cloud_height = 9000.0;   // metres above y = 0
static const float k_high_cloud_most = 0.8;        // of what is behind, hidden where it is thickest
static const float2 k_high_cloud_way = float2(0.9396926, 0.3420201); // the wisps' lie (renderer.cpp's k_high_cloud_*)
static const float k_high_cloud_along = 256000.0;  // metres the frame repeats at along the wisps
static const float k_high_cloud_across = 256000.0; // and across them (at 64 km the same cloud stood twice in one view)

// One kind's ice at `at` (repeats of its texture, `side` metres each), a pixel `metres` of the layer
// wide: the texture keeps square roots, its smaller copies the roots of the mean, so far off there is
// as much ice as near and nothing finer than a pixel is read (no shimmer as the wind carries it).
// `reads`: 2, the same ice spread some six pixels wide under it as well: the threads lie in a soft
// haze of their own, as real ones do (alone they were scratches of white chalk: seen on the owner's card).
// 1: the ice as fine as the pixel alone (one that water spreads hundreds of metres wide: the two are one
// there); 0: that soft haze alone.
float high_cloud_kind(uint kind, float2 at, float side, float metres, uint reads) {
    const Texture2D<float4> ice = read_texture(kind);
    const float level = log2(max(metres * 2048.0 / side, 1.0));
    const float soft = ice.SampleLevel(get_sampler(k_sampler_linear_wrap), at, reads == 1u ? level : level + 2.5).r;
    if (reads != 2u) {
        return soft * soft;
    }
    const float root = ice.SampleLevel(get_sampler(k_sampler_linear_wrap), at, level).r;
    return 0.55 * root * root + 0.45 * soft * soft;
}

// The ice at a place of the high clouds' frame (`bent`; 256 km a repeat): long streaks, feathers or
// fields of small round clouds by the map of their kind (`where`, 32 by 37 km), each a texture of its
// own size turned its own way (whole numbers of the frame all, so they wrap with it; 21 by 18 km,
// 15.8 km and 9.3 km), of about one mean (the round kind a fifth less: full, its fields were the brightest thing in the sky). `here`: the map there, read once
// for the place and again used for the place toward the sun (the map's cells are 5 km, that step
// under 2). Two reads of a kind (fine and soft), of two kinds where they meet.
float high_cloud_dense(Sky s, float4 here, float2 bent, float metres, uint reads) {
    const float round = smoothstep(0.56, 0.66, here.r);
    const float streaks = 1.0 - smoothstep(0.36, 0.46, here.r);
    const float feathers = 1.0 - round - streaks;
    const float2 p = bent + (here.ba - 0.5) * 0.004;
    float dense = 0.0;
    // (Under a thirtieth of a kind is not read: nearly half the sky read two kinds for a trace of one.)
    if (feathers > 0.03) {
        dense += feathers * 1.37 * high_cloud_kind(s.high_cloud_kinds.x, float2(p.x * 15.0 + p.y * 6.0, p.y * 15.0 - p.x * 6.0), 15846.0, metres, reads);
    }
    if (streaks > 0.03) {
        dense += streaks * 1.07 * high_cloud_kind(s.high_cloud_kinds.y, p * float2(12.0, 14.0) + float2(0.3, 0.6), 18286.0, metres, reads);
    }
    if (round > 0.03) {
        dense += round * 1.2 * high_cloud_kind(s.high_cloud_kinds.z, float2(p.x * 26.0 + p.y * 9.0, p.y * 26.0 - p.x * 9.0), 9305.0, metres, reads);
    }
    return dense * lerp(0.35, 1.0, smoothstep(0.3, 0.6, here.g));
}

// The steps below are shared with water's mirror of them (water.slang high_clouds_mirrored).
// Where a camera-relative place of the layer lies in its frame.
float2 high_cloud_place(Sky s, float2 at) {
    return s.high_at + float2(dot(at, k_high_cloud_way) / k_high_cloud_along,
                              dot(at, float2(-k_high_cloud_way.y, k_high_cloud_way.x)) / k_high_cloud_across);
}

// And in its pattern, bent.
float2 high_cloud_bent(float2 uv) {
    // (Whole multiples of the frame each, so every read wraps where the frame does.)
    const float2 bends = sin((2.0 * k_pi_sky) * (float2(3.0, 7.0) * uv.x + float2(4.0, -9.0) * uv.y + float2(0.1, 0.4)));
    return float2(uv.x, uv.y + dot(bends, float2(0.003, 0.0015)));
}

// The map of their kinds there (cs_high_cloud_map).
float4 high_cloud_kinds_at(Sky s, float2 bent) {
    return read_texture(s.high_cloud_map).SampleLevel(get_sampler(k_sampler_linear_wrap), bent * float2(8.0, 7.0) + float2(0.1, 0.3), 0.0);
}

float high_cloud_field(Sky s, float2 uv) {
    const Texture2D<float4> map = read_texture(s.cloud_map);
    const SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    // Fields tens of kilometres wide. More of it: they widen, then thicken, and the thin veils between
    // the heads, which go first, come back. Of the sky a thirtieth plainly at 0.15, an eighth at 0.3, over
    // a quarter at 0.5 (separate feathers on clear blue), and all of it veiled at 1: modelled. (The first little of it comes in
    // from nothing.)
    const float broad = map.SampleLevel(wrap, uv * float2(3.0, 5.0) + float2(0.77, 0.45), 0.0).a * 0.55 +
                        map.SampleLevel(wrap, uv * float2(4.0, 3.0) + float2(0.2, 0.9), 0.0).r * 0.45;
    const float level = lerp(0.86, 0.06, pow(s.high_clouds, 0.7));
    return saturate(s.high_clouds * 6.5) * smoothstep(level - 0.2, level + 0.4, broad);
}

// How much of what is behind it the ice hides (before k_high_cloud_most).
float high_cloud_cover(Sky s, float raw, float field, float spans) {
    // Less of it erodes it softly, the thin ice first (no cut edge: a floor taken off left the
    // feathers' frayed ends hard); near all of it a veil comes in between them (cirrostratus: at 1
    // the feathers alone left half the sky bare, review). (Erosion by the amount, as Horizon
    // Forbidden West's cirrus has it by its coverage: Nubis Evolved, SIGGRAPH 2022.)
    // (The base kept off zero: a power of nothing to the nothing is no number, and at the full
    // amount every bare place drew black: seen on the owner's card. Gentle, 0.8 at most over a
    // thin 0.12: 1.5 over 0.2 ate the soft fringes that make them wisps. Less of it the wider the
    // pixel: what is read there is already spread thin, and far cloud was a quarter fainter than near: review.)
    const float dense = raw * pow(max(saturate(raw / 0.12), 1e-4), 0.8 * (1.0 - s.high_clouds) / (1.0 + spans / 300.0)) + 0.06 * smoothstep(0.6, 1.0, s.high_clouds);
    return 1.0 - exp(-dense * field * 2.0 * (0.8 + 0.9 * s.high_clouds)); // (thin: 3.2 was solid white)
}

float high_cloud_seen(Sky s, float3 dir, float t) {
    // The air between: beyond some 150 km of it the cloud is the horizon's haze; nothing of
    // it cut off on the horizon's line or as the camera climbs to it.
    return exp(-t * (1.0 + 0.5 * s.haze) / 150000.0) * smoothstep(0.0, 0.04, dir.y) *
                       saturate((k_high_cloud_height - s.cam_alt) / 1500.0);
}

// How open the sky under them is that way: 0, and nothing of them is looked up.
float high_cloud_open(Sky s, float3 dir) {
    // (Under a shut deck nothing of it shows: not looked up.)
    if (s.high_clouds <= 0.0 || dir.y <= 0.0 || s.cam_alt >= k_high_cloud_height ||
        ((s.flags & 1u) != 0u && s.zone_count == 0u && s.cloud_cover > 0.85)) {
        return 0.0;
    }
    // (With weather zones, a deck where the ray meets it; going as the cover closes: cut off at one
    // cover, a zone's cloud had a hard outline in them.)
    float under_deck = 1.0;
    if (s.zone_count > 0u && (s.flags & 1u) != 0u && s.cam_alt < s.cloud_base) {
        under_deck = 1.0 - smoothstep(0.55, 0.9, cloud_here(s, dir.xz * sphere_hits(s.cam_alt, s.cloud_base, dir.y).y).x);
    }
    return under_deck;
}

float4 high_clouds(Sky s, float3 dir, float mu) {
    const float under_deck = high_cloud_open(s, dir);
    if (under_deck <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float t = sphere_hits(s.cam_alt, k_high_cloud_height, dir.y).y;
    if (t <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 uv = high_cloud_place(s, dir.xz * t);
    // Metres of the layer a pixel is wide: the mean of its two ways (toward the horizon it is long and
    // narrow; by its length the streaks were one flat haze under ten degrees: review).
    const float spans = t * s.pixel_angle / sqrt(max(dir.y, 0.02));
    const float2 bent = high_cloud_bent(uv);
    const float field = high_cloud_field(s, uv);
    if (field <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float4 here = high_cloud_kinds_at(s, bent);
    const float raw = high_cloud_dense(s, here, bent, spans, 2u);
    const float cover = high_cloud_cover(s, raw, field, spans);
    if (cover <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float seen = high_cloud_seen(s, dir, t);
    // (The moon's `sun_top` is its colour alone: its light at the ground is the measure.)
    const float3 sun = s.moon > 0.5 ? s.sun_light : s.sun_top * sun_transmittance(k_high_cloud_height, s.sun_direction, s.haze);
    // Its own shade: the sun's light comes through the ice that lies toward the sun (the layer some
    // 300 m deep: a low sun's light runs kilometres through it), so thick places are greyer and
    // the edges turned to the sun bright, most at sunset. One more place of the kind's texture read, its soft copy (of two kinds where they meet). (A
    // flat layer lit as a volume, as Horizon Forbidden West's is with four.)
    const float low = max(s.sun_direction.y, 0.08);
    const float level_sun = length(s.sun_direction.xz);
    // (No cut at a sun overhead: the step goes to nothing there by itself; cut off at 0.02 the
    // whole layer jumped a sixth as the sun passed the zenith: review. One place, 0.6 of the way.)
    const float2 toward = s.sun_direction.xz * (min(300.0 / low, 3000.0) * saturate(level_sun * 4.0) / max(level_sun, 1e-4));
    const float2 step_uv = float2(dot(toward, k_high_cloud_way) / k_high_cloud_along,
                                  dot(toward, float2(-k_high_cloud_way.y, k_high_cloud_way.x)) / k_high_cloud_across);
    const float between = high_cloud_dense(s, here, bent + step_uv * 0.6, spans, 0u);
    const float shade = lerp(0.55, 1.0, exp(-between * field * min(1.0 / low, 6.0) * 1.2 * saturate(level_sun * 4.0)));
    const float3 lit = sun * ((0.2 + 0.35 * min(hg_phase(mu, 0.75), 2.0)) * shade) + sky_light_of(s) * 0.15;
    // (By night as the rods see it, as the low clouds are: the moon's warm light drew them tan.)
    return float4(night_seen_by(s.night, lit), cover * seen * under_deck * k_high_cloud_most);
}

// The billows' noise at a point given in repeats of it (each of x, y, z
// wraps at 1): two bilinear reads of the atlas, a slice either side.
float4 cloud_noise(Sky s, float3 at) {
    const float n = float(k_cloud_noise_size);
    const float z = frac(at.z) * n - 0.5;
    const float zf = floor(z);
    const float blend = z - zf;
    const uint z0 = uint(int(zf) + int(k_cloud_noise_size)) % k_cloud_noise_size;
    const uint z1 = (z0 + 1u) % k_cloud_noise_size;
    const float2 xy = frac(at.xy) * n + 1.0; // (past the slice's border texel)
    const float tile = n + 2.0;
    const float atlas = float(k_cloud_noise_atlas);
    Texture2D<float4> t = read_texture(s.cloud_noise);
    const SamplerState clamped = get_sampler(k_sampler_linear_clamp);
    const float2 o0 = float2(float(z0 % k_cloud_noise_slices_across), float(z0 / k_cloud_noise_slices_across)) * tile;
    const float2 o1 = float2(float(z1 % k_cloud_noise_slices_across), float(z1 / k_cloud_noise_slices_across)) * tile;
    return lerp(t.SampleLevel(clamped, (o0 + xy) / atlas, 0.0), t.SampleLevel(clamped, (o1 + xy) / atlas, 0.0), blend);
}

// remap: v from [lo, hi] onto [0, 1].
float cloud_remap(float v, float lo, float hi) { return saturate((v - lo) / max(hi - lo, 1e-4)); }

// The clouds' outline from their 2D pattern alone (0 to 1): where it is 0
// there is no cloud, whatever the billows (they only take away).
// `h`: the height through the layer (0 base, 1 top).
// Where big bodies have pushed the clouds aside, at a camera-relative point
// `h` through the layer: x cleared (0 to 1), y piled up round it; none past
// the map, or above or below the heights the stirring reached.
float2 cloud_stir(Sky s, float2 xz, float h) {
    if ((s.flags & 4u) == 0u) {
        return float2(0.0, 0.0);
    }
    const float2 uv = (xz - s.stir_origin) / s.stir_size;
    if (any(uv <= 0.0) || any(uv >= 1.0)) {
        return float2(0.0, 0.0);
    }
    const float4 m = read_texture(s.cloud_stir).SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0);
    const float w = m.r + m.g;
    if (w <= 0.004) {
        return float2(0.0, 0.0);
    }
    // The heights reached (stored times r + g: see cs_cloud_stir).
    const float low = m.b / w;
    const float high = m.a / w;
    // Cleared within the heights reached; piled a little past them (a hand
    // dipped into a cloud's top heaps it up round the dent).
    const float within = smoothstep(low - 0.1, low, h) * (1.0 - smoothstep(high, high + 0.1, h));
    const float near = smoothstep(low - 0.25, low, h) * (1.0 - smoothstep(high, high + 0.25, h));
    // (The pile only outside what is cleared.)
    return float2(m.r * within, m.g * (1.0 - m.r) * near);
}

// The outline at a point inside the layer (`h` its height through it): the
// pattern's, less where big bodies cleared it, more where they piled it up;
// `torn` (0 to 1) says how stirred it is there (frayed edges).
float cloud_outline_stirred(Sky s, float3 p, float h, out float torn) {
    torn = 0.0;
    const float asked = cloud_here(s, p.xz).x;
    if (s.zone_count > 0u && asked <= 0.0) {
        return 0.0; // (clear here, cloud elsewhere)
    }
    const float4 m = cloud_pattern(s, p.xz, 1.0);
    const float base = m.r * 0.65 + m.g * 0.35;
    // (Somewhat more than asked of the pattern: the billows eat into it, and
    // a sky asked for 0.95 or more is shut.)
    const float cover = saturate(asked * 1.2 + 0.03);
    float coverage = saturate((base - (1.0 - cover)) / max(cover, 0.05));
    // Overcast: no gaps, eased in over cloud_cover 0.6 to 0.81 (where `cover` comes to 1): a
    // weather blend passing through filled them in one frame, then (0.9 to 1) in a tenth of
    // the blend. The presets (0.6 and less, 0.9 and more) look as they did.
    // (Filled to one level with one flat base, a deck was a featureless grey from below.
    // A real overcast is mottled: thicker and thinner, its base hanging lower in bellies.
    // The fill follows the pattern's own swells, and the base where it is thin sits up to
    // a fifth of the layer higher: darker bellies, paler thin places, a brighter patch
    // where the sun is behind the thinnest.)
    const float filled = smoothstep(0.75, 1.0, cover);
    coverage = max(coverage, (k_deck_fill + k_deck_swell * (m.g - 0.5)) * filled);
    // Rounded bases, rounded tops that reach higher where the pattern says.
    const float tall = lerp(0.45, 1.0, m.a);
    // (In metres, capped: a storm's 7 km layer would hang its base a kilometre lower in
    // places, over rain and fog that start from the one flat base.)
    const float thick = max(s.cloud_top - s.cloud_base, 1.0);
    const float low = min(k_deck_base, k_deck_base_metres / thick) * filled * (1.0 - m.r);
    const float profile = smoothstep(low, low + 0.12, h) * (1.0 - smoothstep(tall * 0.45, tall, h));
    const float outline = coverage * profile;
    if (outline <= 0.0) {
        return 0.0; // (no cloud to stir: the map is not read)
    }
    const float2 stir = cloud_stir(s, p.xz, h);
    torn = saturate(stir.x * (1.0 - stir.x) * 4.0 + stir.y);
    // (Where a deck is already whole, the pile shows only as bulges at its top and base.)
    return saturate(outline * (1.0 - stir.x) * (1.0 + 0.8 * stir.y));
}

// The clouds' outline at a camera-relative point (see cloud_outline_stirred),
// with its height through the layer `h`; 0 outside the layer.
float cloud_outline(Sky s, float3 p, out float h, out float torn) {
    torn = 0.0;
    h = (height_at(s.cam_alt, p) - s.cloud_base) / max(s.cloud_top - s.cloud_base, 1.0);
    if (h <= 0.0 || h >= 1.0) {
        return 0.0;
    }
    return cloud_outline_stirred(s, p, h, torn);
}


// The billows' noise coordinates at a camera-relative point for a repeat
// of `metres` (one of the repeats renderer.cpp's k_billow_period holds a
// whole number of: the place wraps there without a jump). Their own place,
// carried by the wind but never rescaled with the pattern's tile: as a
// weather blend changes the clouds' size the billows neither jumped (a
// repeat rounded to the tile stepped) nor raced across the sky.
float3 billow_at(Sky s, float3 p, float metres) {
    return float3((s.billow_xz.x + p.x) / metres, (s.billow_xz.y + p.z) / metres, height_at(s.cam_alt, p) / metres);
}

// How dense the clouds are (0 to 1) where the outline (cloud_outline, > 0)
// and the height through the layer `h` are known: the outline carved by 3D
// billows (so they have round sides, lumpy bases and cauliflower tops, not
// the pattern drawn upwards). `detail` (0 to 1: the view's march, faded
// out where a step or a pixel spans more than the detail; 0 for the
// light's) erodes their edges finer still: wisps low down, billows high up.
// `torn` (cloud_outline's) frays the edges where big bodies stirred them.
float cloud_shape_of(Sky s, float3 p, float outline, float h, float torn, float detail) {
    const float4 n = cloud_noise(s, billow_at(s, p, k_billow_metres));
    // (Spread over 0 to 1: the channels' mean sits low.)
    const float low = saturate((n.r * 0.55 + n.g * 0.3 + n.b * 0.15 - 0.1) * 1.8);
    // Thin parts (edges, base, top) are eaten most; a deck's middle keeps
    // its body (an overcast sky stays shut).
    const float erode = lerp(0.45, 0.3, smoothstep(0.8, 1.0, cloud_here(s, p.xz).x));
    float shape = cloud_remap(outline, (1.0 - low) * erode, 1.0);
    if (detail > 0.0 && shape > 0.0) {
        // (No offset by `torn` here: it changes across a hole's rim within a
        // stir texel or two, and an offset that changes across space squeezes
        // the noise into stripes.)
        const float4 d = cloud_noise(s, billow_at(s, p, k_billow_detail_metres) + float3(0.37, 0.73, 0.11));
        const float fine = d.g * 0.55 + d.b * 0.3 + d.a * 0.15;
        // Wispy (the noise turned over) near the base, billowed above.
        const float edge = lerp(1.0 - fine, fine, saturate(h * 3.0));
        shape = cloud_remap(shape, edge * 0.4 * detail * (1.0 + torn), 1.0);
    }
    return shape;
}

// The same from the point alone (0 where there is no cloud).
float cloud_shape(Sky s, float3 p, float detail) {
    float h;
    float torn;
    const float outline = cloud_outline(s, p, h, torn);
    return outline > 0.0 ? cloud_shape_of(s, p, outline, h, torn, detail) : 0.0;
}

// The cloud layer's span along a ray from the camera: (enter, leave), or
// leave <= enter where it misses.
float2 cloud_span(Sky s, float3 dir) {
    const float alt = s.cam_alt;
    const float2 low = sphere_hits(alt, s.cloud_base, dir.y);
    const float2 high = sphere_hits(alt, s.cloud_top, dir.y);
    float enter = 0.0;
    float leave = 0.0;
    if (alt < s.cloud_base) {
        enter = low.y;
        leave = high.y;
    } else if (alt <= s.cloud_top) {
        enter = 0.0;
        // (On the base itself looking down: nothing of the layer ahead, not a march out to its far side.)
        leave = low.x > 0.0 ? low.x : (dir.y < -1e-3 && alt - s.cloud_base < 1.0 ? 0.0 : high.y);
    } else {
        if (high.y <= 0.0) {
            return float2(0.0, 0.0);
        }
        enter = max(high.x, 0.0);
        leave = low.x > 0.0 ? low.x : high.y;
    }
    return float2(max(enter, 0.0), max(leave, 0.0));
}

// --- Cloud shadows and fog ----------------------------------------------------

// The fraction of sunlight the clouds let through to a camera-relative
// point (from the cloud shadow map: the point carried along the sun to
// the clouds' base).
float cloud_shadow(Sky s, float3 p) {
    if ((s.flags & 2u) == 0u) {
        return 1.0;
    }
    // Only the cloud above a point shades it: none over the layer's top (a
    // giant's head out of a deck, a peak above it), part of it inside.
    const float y = height_at(s.cam_alt, p);
    const float overhead = saturate((s.cloud_top - y) / max(s.cloud_top - s.cloud_base, 1.0));
    if (overhead <= 0.0) {
        return 1.0;
    }
    const float3 sun = s.sun_direction;
    const float up = max(sun.y, 0.05);
    const float rise = s.cloud_base - y;
    const float2 q = p.xz + sun.xz / up * max(rise, 0.0);
    const float2 uv = (q - s.shadow_origin) / s.shadow_size;
    // Past the map (far off, or a low sun's long shadows), the clouds' mean
    // shade, faded into over the map's outer tenth: no hard edge.
    const float2 edge = min(uv, 1.0 - uv);
    const float inside = saturate(min(edge.x, edge.y) * 10.0);
    float mean = 0.0;
    if (inside < 1.0) {
        mean = cloud_mean_shade_of(s, cloud_here(s, q));
    }
    if (inside <= 0.0) {
        return lerp(1.0, mean, overhead);
    }
    const float map = read_texture(s.cloud_shadow).SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0).r;
    return lerp(1.0, lerp(mean, map, inside), overhead);
}

// The optical depth of a fog of `density` at its floor, thinning by `b` a metre up, along a ray
// from `t0` to `t1` metres.
float fog_depth(Sky s, float3 dir, float density, float b, float t0, float t1) {
    const float distance = t1 - t0;
    if (density <= 0.0 || distance <= 0.0) {
        return 0.0;
    }
    // Optical depth of density * exp(-b h) along the ray, from h0 to h1,
    // in one difference of exponents each clamped (a high camera looking
    // down must neither underflow the camera's term nor overflow the far one).
    const float h0 = max(s.cam_alt - s.fog_floor + dir.y * t0, -1000.0);
    const float h1 = max(h0 + dir.y * distance, -1000.0);
    if (min(-b * h0, -b * h1) > 80.0) {
        return 1.0e6; // the whole ray deep in fog thicker than floats hold: opaque
    }
    const float e0 = exp(clamp(-b * h0, -80.0, 80.0));
    const float k = b * (h1 - h0);
    float depth;
    if (abs(k) > 1e-4) {
        const float e1 = exp(clamp(-b * h1, -80.0, 80.0));
        depth = density * distance * (e0 - e1) / k;
    } else {
        depth = density * distance * e0 * (1.0 - 0.5 * k);
    }
    return isfinite(depth) ? clamp(depth, 0.0, 1.0e6) : 1.0e6;
}

// Fog along a ray from the camera: what is left of what lies `distance` metres on. Inside a
// weather zone its own fog takes the place of what is there without it (the scene's, or an
// earlier zone's), as fog_density_at has it: the ray is taken in the pieces the zones' rims cut
// it into, each fog's depth over a piece in closed form. A zone's edge is cut by three rims one in
// another, and a piece has as much of the zone as its middle is in it, so it has no outline.
// Asked for one distance after another along the same ray (a march's samples), the walk goes on
// from the last piece's start and not from the camera; a nearer one starts it again.
static const float k_fog_end = 1.0e9;
// Metres the billows of a zone's fog bank repeat over.
static const float k_bank_billow = 1600.0; // (its broadest are a quarter of that)
struct FogWalk {
    float2 rims[k_max_sky_zones * 3u]; // where the ray is inside each zone's rims, the outermost first (none: 0 to 0)
    uint all;    // the zones it meets, a bit each
    uint left;   // those it has not come out of yet
    float from;  // where the piece begins that the walk is in
    float depth; // the fog's depth to there
    float near;  // metres to which what falls in the zones is fog
    int alone;   // the one zone all of the ray is well inside of (its own fog, no pieces); -1 none
    float billow[k_max_sky_zones]; // how thick each zone's fog is along the ray, past `near`
    float nearest[k_max_sky_zones]; // metres to where it comes nearest each zone's middle
    float rim[k_max_sky_zones];    // metres its rim lies off its circle that way
    float bank[k_max_sky_zones];   // how much of its light is a bank's, seen from outside (bank_light)
    float sunlit[k_max_sky_zones]; // and the share of that the sun reaches
    float2 lit;  // of the fog's light to `from`: the share that is a bank's, and that share by its sun
    float2 lit_to; // the same to the distance last asked
    float thins;    // the depth to `from` times how fast its fog thins with height (FogWalk::depth's mean falloff)
    float thins_to; // and this and the depth to the distance last asked
    float depth_to;
};

// `limit`: metres past which it will not be asked. `near`: metres to which what falls in the zones
// is fog (all the way where no cloud pass draws the rest). (Only with weather zones: else fog_plain.)
FogWalk fog_walk(Sky s, float3 dir, float limit, float near) {
    FogWalk w;
    w.near = near;
    w.alone = -1;
    w.lit = float2(0.0, 0.0);
    w.lit_to = float2(0.0, 0.0);
    w.thins = 0.0;
    w.thins_to = 0.0;
    w.depth_to = 0.0;
    w.all = 0u;
    w.from = 0.0;
    w.depth = 0.0;
    if (s.fog_density > 0.0) {
        const float flat2 = dot(dir.xz, dir.xz);
        // Well inside the zone laid over the rest, and what is asked for too: no rims to look for
        // (the ground about a camera in a zone, most of the screen).
        const float along_ground = limit * sqrt(flat2);
        [loop] for (uint left = s.zones_on; left != 0u;) {
            const uint i = firstbithigh(left);
            left &= ~(1u << i);
            const float4 shape = sky_zone(s, i, 0u);
            const float off = length(shape.xy);
            if (off - along_ground >= shape.z + shape.w * 0.45) {
                continue; // (it is nowhere near)
            }
            if (off + along_ground <= shape.z - shape.w * 1.45 && sky_zone(s, i, 48u).y >= 1.0) {
                w.alone = int(i);
                w.left = 0u;
                return w;
            }
            break;
        }
        [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
            const uint i = firstbitlow(left);
            float4 shape = sky_zone(s, i, 0u);
            const float along = dot(shape.xy, dir.xz);
            const float middle = dot(shape.xy, shape.xy);
            // Seen from outside, a bank: its rim uneven and its fog billowed, by the noise where the
            // ray passes nearest its middle or meets the ground (none of it close by, and none for
            // the camera in it: it is in the weather itself).
            w.billow[i] = 1.0;
            w.rim[i] = 0.0;
            w.bank[i] = 0.0;
            w.sunlit[i] = 0.0;
            const float bank = sky_zone(s, i, 64u).x * (1.0 - sky_zone_reach(shape, float2(0.0, 0.0)));
            const float widest = shape.z + shape.w * 0.45;
            if (flat2 > 1e-8 && (along < 0.0 ? middle : middle - along * along / flat2) > widest * widest) {
                [unroll] for (uint k = 0u; k < 3u; ++k) {
                    w.rims[i * 3u + k] = float2(0.0, 0.0);
                }
                continue; // (the ray does not come by it)
            }
            if (bank > 0.0) {
                const float down = dir.y < -1e-5 ? max(s.cam_alt - s.fog_floor, 0.0) / -dir.y : k_fog_end;
                const float at = min(max(along / max(flat2, 1e-6), 0.0), down);
                const float amount = bank * smoothstep(100.0, 600.0, at);
                if (amount > 0.0) {
                    const float4 n = cloud_noise(s, billow_at(s, dir * min(at, 60000.0), k_bank_billow));
                    w.billow[i] = lerp(1.0, clamp(1.0 + (n.g - 0.55) * 1.8 + (n.a - 0.55) * 0.5, 0.3, 1.8), amount);
                    w.rim[i] = shape.w * (n.g - 0.55) * amount; // (broad: finer ones tore it into balls)
                    shape.z = max(shape.z + w.rim[i], 1.0);
                }
                w.bank[i] = bank;
                w.sunlit[i] = bank * cloud_mean_shade_of(s, sky_zone(s, i, 16u).xy);
            }
            w.nearest[i] = flat2 > 1e-8 ? along / flat2 : 0.0;
            [unroll] for (uint k = 0u; k < 3u; ++k) {
                const float rim = shape.z - shape.w * ((float(k) + 0.5) / 3.0);
                // (Straight up or down: all of the ray in it or none.)
                float t0 = 0.0;
                float t1 = middle < rim * rim ? k_fog_end : 0.0;
                if (flat2 > 1e-8) {
                    const float under = along * along - flat2 * (middle - rim * rim);
                    const float half = sqrt(max(under, 0.0));
                    t0 = max((along - half) / flat2, 0.0);
                    t1 = under > 0.0 ? (along + half) / flat2 : 0.0;
                }
                // (A rim past `limit` too: it ends the piece before it, and its share is by its middle.)
                w.rims[i * 3u + k] = t1 > t0 ? float2(t0, t1) : float2(0.0, 0.0);
                if (t1 > t0 && t0 < limit) {
                    w.all |= 1u << i;
                }
            }
        }
    }
    w.left = w.all;
    return w;
}

// The fog's depth to `distance` along it (w.depth_to too, with w.thins_to and w.lit_to).
float fog_walk_to(Sky s, float3 dir, inout FogWalk w, float distance) {
    w.lit_to = float2(0.0, 0.0);
    w.thins_to = 0.0;
    w.depth_to = 0.0;
    if (s.fog_density <= 0.0) {
        return 0.0;
    }
    if (w.alone >= 0) {
        // (Seen from inside: no bank.)
        const float4 fog = sky_zone(s, uint(w.alone), 32u);
        const float split = min(w.near, distance);
        const float near = fog_depth(s, dir, fog.x, fog.y, 0.0, split);
        const float far = fog_depth(s, dir, fog.z, fog.w, split, distance);
        w.thins_to = near * fog.y + far * fog.w;
        w.depth_to = near + far;
        return w.depth_to;
    }
    if (w.all == 0u) {
        w.depth_to = fog_depth(s, dir, s.outside_fog.x, s.outside_fog.y, 0.0, distance);
        w.thins_to = w.depth_to * s.outside_fog.y;
        return w.depth_to;
    }
    if (distance < w.from) {
        w.left = w.all;
        w.from = 0.0;
        w.depth = 0.0;
        w.thins = 0.0;
        w.lit = float2(0.0, 0.0);
    }
    [loop] for (uint piece = 0u; piece < k_max_sky_zones * 7u + 2u && w.from < distance; ++piece) {
        // The last zone's share first, what it leaves to those under it, the rest the scene's.
        // (Which rims a piece is in is told by its start: a rim's near end counts in, its far one out.)
        // (And a piece ends where what falls in the zones goes over to the cloud pass.)
        const bool near = w.from < w.near;
        float to = near ? w.near : k_fog_end;
        float2 fogs[k_max_sky_zones]; // of those it is in, the last first
        float shares[k_max_sky_zones];
        uint whose[k_max_sky_zones];
        uint count = 0u;
        float share = 1.0;
        [loop] for (uint over = w.left; over != 0u;) {
            const uint i = firstbithigh(over);
            over &= ~(1u << i);
            const float2 outer = w.rims[i * 3u];
            if (outer.y <= w.from) { // (come out of)
                w.left &= ~(1u << i);
                continue;
            }
            if (outer.x > w.from) { // (ahead)
                to = min(to, outer.x);
                continue;
            }
            to = min(to, outer.y);
            [unroll] for (uint k = 1u; k < 3u; ++k) {
                const float2 r = w.rims[i * 3u + k];
                to = r.x > w.from ? min(to, r.x) : (r.y > w.from ? min(to, r.y) : to);
            }
            // (And where the ray is deepest in it: else a piece that just misses a rim within has the
            // share of its deepest place, one that just meets it two shallower ones: a line in the fog.)
            to = w.nearest[i] > w.from ? min(to, w.nearest[i]) : to;
            whose[count] = i;
            ++count;
        }
        // Each one's share: as far in as the piece's middle is.
        const float2 middle = dir.xz * (0.5 * (w.from + min(to, 40000.0)));
        [loop] for (uint m = 0u; m < count; ++m) {
            const uint i = whose[m];
            const float own = sky_zone_reach(sky_zone(s, i, 0u) + float4(0.0, 0.0, w.rim[i], 0.0), middle) * sky_zone(s, i, 48u).y;
            const float4 fog = sky_zone(s, i, 32u);
            fogs[m] = near ? fog.xy : fog.zw;
            shares[m] = share * own * (near ? 1.0 : w.billow[i]);
            share *= 1.0 - own;
        }
        const float end = min(to, distance);
        float depth = share > 0.0 ? share * fog_depth(s, dir, s.outside_fog.x, s.outside_fog.y, w.from, end) : 0.0;
        float thins = depth * s.outside_fog.y;
        float2 lit = float2(0.0, 0.0); // (of the piece's depth, a bank's)
        [loop] for (uint n = 0u; n < count; ++n) {
            const float own = shares[n] * fog_depth(s, dir, fogs[n].x, fogs[n].y, w.from, end);
            depth += own;
            thins += own * fogs[n].y;
            lit += own * float2(w.bank[whose[n]], w.sunlit[whose[n]]);
        }
        w.lit_to = w.lit + lit * (exp(-w.depth) * (1.0 - exp(-depth)) / max(depth, 1e-9));
        if (to > distance) { // (part of the piece: the next asked goes on from its start)
            w.thins_to = w.thins + thins;
            w.depth_to = w.depth + depth;
            return w.depth_to;
        }
        w.depth += depth;
        w.thins += thins;
        w.from = to;
        w.lit = w.lit_to;
    }
    w.lit_to = w.lit;
    w.thins_to = w.thins;
    w.depth_to = w.depth;
    return w.depth;
}

// The light of a fog that is dust for a share: its brightness in the dust's colour. (Grains take a little
// at every turn, and light in a thick cloud of them has turned often: deeper in colour than the dust lying.)
float3 dusty(Sky s, float3 light, float share) {
    if (share <= 0.0) {
        return light;
    }
    const float grey = dot(light, float3(0.2126, 0.7152, 0.0722));
    const float most = max(max(s.dust_color.r, s.dust_color.g), max(s.dust_color.b, 1e-3));
    return lerp(light, s.dust_color * (grey * (0.5 + 0.5 * most) / most), share);
}

// How much of what comes down from the sky has turned to the dust's colour on its way.
float dust_overhead(Sky s) {
    if (s.dust <= 0.0) {
        return 0.0;
    }
    const float over = exp(clamp(-s.fog_falloff * max(s.cam_alt - s.fog_floor, 0.0), -80.0, 0.0));
    return s.dust * (1.0 - exp(-s.fog_density * over / max(s.fog_falloff, 1e-5)));
}

// How much of the fog along `dir` is dust: of the fog that is no bank (x: the zones' the camera is in, then
// past their sides what there is outside), and of the banks (y: the nearer and the thicker the more).
float2 fog_dust(Sky s, float3 dir) {
    if (s.zone_dust == 0u) {
        return float2(s.dust, 0.0);
    }
    const float flat = max(length(dir.xz), 1e-3);
    const float2 way = dir.xz / flat;
    float out_of = 0.0; // metres on the flat to the last side of those the camera is in
    float bank = 0.0;
    float all = 0.0;
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        const float4 shape = sky_zone(s, i, 0u);
        const float along = dot(shape.xy, way);
        const float off = dot(shape.xy, shape.xy);
        const float by = sqrt(max(off - along * along, 0.0)); // (the ray passes its middle so far off)
        if (off < shape.z * shape.z) {
            out_of = max(out_of, along + sqrt(max(shape.z * shape.z - by * by, 0.0)));
        }
        // (A bank's side is bent, up to 0.45 of its edge out; thin there, so another behind it shows.)
        const float wide = shape.z + shape.w * 0.45;
        const float half_way = sqrt(max(wide * wide - by * by, 0.0));
        const float from = max(along - half_way, 0.0);
        const float within = max(along + half_way - from, 0.0);
        const float deep = saturate((wide - by) / shape.w);
        const float thick = 1.0 - exp(-sky_zone(s, i, 32u).z * within * deep * deep);
        const float near = 100.0 / (100.0 + from);
        const float weight = thick * (1.0 - sky_zone_reach(shape, float2(0.0, 0.0))) * near * near * near * near;
        bank += weight * sky_zone(s, i, 64u).z;
        all += weight;
    }
    const float outside = float((s.zone_dust >> 8u) & 255u) / 255.0;
    return float2(lerp(outside, s.dust, 1.0 - exp(-s.fog_density * out_of / flat)), bank / max(all, 1e-20));
}

// A noise over the ways the eye can look, 0 to 1, for the bulges of a dust wall's face: cells
// some 9 degrees wide at `scale` 1, `lift` cells further up. (Round the compass without a seam:
// of two noises, each laid along one of the level axes, the one that axis runs across the view.)
float bank_bulge(float3 dir, float lift, float scale, uint seed) {
    const float flat = max(length(dir.xz), 1e-4);
    const float2 level = dir.xz / flat;
    const float high = asin(clamp(dir.y, -1.0, 1.0)) * (26.0 / k_pi_sky) + 64.0;
    // (Each bent by a broader one: a plain lattice of cells showed on the wall as a quilt of
    // squares, a PC look.)
    const float2 bend = float2(weather_noise(float2(level.x * 3.1 + 32.0, high * 0.47), 1.0, seed + 5u),
                               weather_noise(float2(level.y * 3.1 + 48.0, high * 0.47), 1.0, seed + 6u)) * 2.4;
    const float up = high * scale + lift;
    const float a = weather_noise(float2(level.x * 6.5 * scale + 64.0 + bend.x, up + bend.y), 1.0, seed) * 0.65 +
                    weather_noise(float2(level.x * 14.3 * scale + 80.0 - bend.y, up * 2.2 + bend.x), 1.0, seed + 2u) * 0.35;
    const float b = weather_noise(float2(level.y * 6.5 * scale + 96.0 + bend.y, up + bend.x), 1.0, seed + 1u) * 0.65 +
                    weather_noise(float2(level.y * 14.3 * scale + 112.0 - bend.x, up * 2.2 + bend.y), 1.0, seed + 3u) * 0.35;
    return lerp(a, b, level.x * level.x);
}

// The light of a fog bank seen from outside along `dir`: its sky's and its sun's. It is a cloud on
// the ground, white from the sun's side, greyer and bright-edged against it; painted as the haze
// before a horizon is (fog_color) it was the sky's own colour, not there at all.
void bank_light(Sky s, float3 dir, float dust, out float3 sky, out float3 sun) {
    const float3 open = sky_light_of(s);
    const float grey = dot(open, float3(0.2126, 0.7152, 0.0722));
    // (Lit from all round and by its own light over again: greyer than the sky that lights it.)
    sky = lerp(open, float3(grey, grey, grey), 0.5) * 0.85 + float3(0.8, 0.86, 1.0) * (s.flash * 0.4);
    const float mu = dot(dir, s.sun_direction);
    const float face = 0.5 - 0.5 * mu; // 1 with the sun behind the camera
    sun = sun_through_cloud(s) * ((0.85 / k_pi_sky) * (0.3 + 0.5 * face + 0.35 * min(hg_phase(mu, 0.7) * 2.0, 1.5)));
    // A wall of dust is no smooth face: it rolls forward in billows, each lit on its top and
    // shaded under it, the whole darker towards its foot where it is thickest and in its own
    // shade (photographs of haboobs; ours was one flat tan sheet). By the way the eye looks, two
    // sizes of bulge (some 9 and 3 degrees), bright over each one's upper half: far off, where a
    // bank is seen as a wall, that is its face.
    if (dust > 0.0) {
        const float broad = bank_bulge(dir, 0.0, 1.0, 211u);
        const float above = bank_bulge(dir, 0.18, 1.0, 211u); // (the same a little higher: its slope up the face)
        const float fine = bank_bulge(dir, 0.0, 3.0, 223u);
        const float fine_above = bank_bulge(dir, 0.22, 3.0, 223u);
        // (Falling off upward: this point is on a bulge's upper side, facing the sky.)
        const float facing = saturate(0.5 + 1.8 * (broad - above) + 0.8 * (fine - fine_above));
        const float foot = smoothstep(-0.02, 0.3, dir.y);
        const float relief = lerp(1.0, (0.65 + 0.6 * facing) * (0.7 + 0.4 * foot), dust);
        sun *= relief;
        sky *= lerp(1.0, 0.75 + 0.35 * facing, dust);
    }
    // (The dust's colour before the night's: by moonlight it is grey as the rest.)
    sun = night_seen_by(s.night, dusty(s, sun, dust));
    sky = night_seen_by(s.night, dusty(s, sky, dust));
}

// The fog's light along `dir` to where it lets `to.x` through, `to.yz` the share of that light that is a
// bank's and that share by its sun; `fog` is the colour of the fog that is no bank, `dust` the banks' (fog_dust).
float3 fog_light_to(Sky s, float3 dir, float3 to, float3 fog, float dust) {
    if (to.y <= 0.0) {
        return fog * (1.0 - to.x);
    }
    float3 sky;
    float3 sun;
    bank_light(s, dir, dust, sky, sun);
    return fog * max(1.0 - to.x - to.y, 0.0) + sky * to.y + sun * to.z;
}

// What the fog lets through where there are no weather zones: one fog, in closed form. (The walk's
// looks and its tables are for cs_zone_fog alone.)
float fog_plain(Sky s, float3 dir, float distance) {
    return s.fog_density <= 0.0 ? 1.0 : exp(-fog_depth(s, dir, s.fog_density, s.fog_falloff, 0.0, distance));
}

// The fog's density (per metre) at a camera-relative point.
float fog_density_at(Sky s, float3 p) {
    if (s.fog_density <= 0.0) {
        return 0.0;
    }
    const float up = max(s.cam_alt - s.fog_floor + p.y, -1000.0);
    if (s.zone_count == 0u) {
        return s.fog_density * exp(clamp(-s.fog_falloff * up, -80.0, 80.0));
    }
    const float near = s.fall_near;
    float density = s.outside_fog.x * exp(clamp(-s.outside_fog.y * up, -80.0, 80.0));
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        const float reach = sky_zone_reach(sky_zone(s, i, 0u), p.xz);
        if (reach > 0.0) {
            const float4 parts = sky_zone(s, i, 32u);
            const float2 fog = dot(p, p) < near * near ? parts.xy : parts.zw;
            density = lerp(density, fog.x * exp(clamp(-fog.y * up, -80.0, 80.0)), reach * sky_zone(s, i, 48u).y);
        }
    }
    return density;
}

// What the weather zones' fog lets through to `distance` by a few looks along the way: where no table
// of it was made (a mirror's view), and for a thin line of light.
float zone_fog_rough(Sky s, float3 dir, float distance) {
    float depth = 0.0;
    float from = 0.0;
    [loop] for (uint k = 1u; k <= 12u; ++k) { // (closer together near the camera)
        const float u = float(k) / 12.0;
        const float to = distance * u * u;
        depth += fog_density_at(s, dir * (0.5 * (from + to))) * (to - from);
        from = to;
    }
    return exp(-min(depth, 80.0));
}

// Metres to mark `k` of the zones' fog (0: the camera), no further than k_zone_fog_under under the
// weather's ground level.
float zone_fog_mark(Sky s, float3 dir, float k) {
    const float t = k_zone_fog_from * (exp2(k * (log2(1.0 + k_zone_fog_to / k_zone_fog_from) / float(k_zone_fog_marks))) - 1.0);
    return dir.y < -1e-5 ? min(t, max(s.cam_alt - s.fog_floor + k_zone_fog_under, 1.0) / -dir.y) : t;
}

// The fog along the camera's ray at `uv` on the screen to `distance`, with weather zones: what it lets
// through (x), and of its light the share that is a zone's bank and that share by its sun (yz:
// fog_light_to). The walk through the zones' rims is long: it is done once a frame, over a coarse
// grid (cs_zone_fog), and looked up here between two marks. Written out in every shader that draws fog,
// it made each a third bigger, and a scene without a zone paid for it too.
float3 zone_fog_at(Sky s, float2 uv, float3 dir, float distance) {
    if (s.zone_fog == 0u) {
        return float3(zone_fog_rough(s, dir, min(distance, k_zone_fog_to)), 0.0, 0.0);
    }
    const float n = float(k_zone_fog_marks);
    const float2 size = float2(k_zone_fog_width, k_zone_fog_height);
    const float2 inside = clamp(uv * size, float2(0.5, 0.5), size - 0.5);
    const float to = clamp(distance, 0.0, k_zone_fog_to);
    const float rate = log2(1.0 + k_zone_fog_to / k_zone_fog_from) / n;
    const float k = min(floor(log2(1.0 + to / k_zone_fog_from) / rate), n - 1.0); // (from mark k to k + 1)
    const Texture2D<float4> table = read_texture(s.zone_fog - 1u);
    const SamplerState linear_clamp = get_sampler(k_sampler_linear_clamp);
    const float2 texel = 1.0 / float2(size.x * n, size.y);
    const float4 b = table.SampleLevel(linear_clamp, float2(k * size.x + inside.x, inside.y) * texel, 0.0);
    float4 a = float4(0.0, 0.0, 0.0, b.w);
    if (k > 0.0) {
        a = table.SampleLevel(linear_clamp, float2((k - 1.0) * size.x + inside.x, inside.y) * texel, 0.0);
    }
    // Between two marks: one fog, thinning with height as theirs does on the mean (b.w), so where one
    // zone's or the scene's alone is, just as the walk has it. (Shared out by the metres, the fog over
    // ground seen from high above lay in rings.)
    const float t0 = zone_fog_mark(s, dir, k);
    const float t1 = zone_fog_mark(s, dir, k + 1.0);
    const float part = t1 > t0 ? saturate((to - t0) / (t1 - t0)) : 1.0;
    const float falls = b.w * dir.y * (t1 - t0);
    const float q = min(abs(falls), 80.0);
    float share = part;
    if (q > 1e-3) {
        share = (1.0 - exp(-q * part)) / (1.0 - exp(-q)) * (falls < 0.0 ? exp(-q * (1.0 - part)) : 1.0);
    }
    const float through = exp(-(a.x + max(b.x - a.x, 0.0) * share));
    // (Its light grows with what is no longer let through.)
    const float t_a = exp(-a.x);
    const float t_b = exp(-b.x);
    const float gone = t_a - t_b > 1e-6 ? saturate((t_a - through) / (t_a - t_b)) : part;
    return float3(through, lerp(a.yz, b.yz, gone));
}

// One slice of the light in the air at `uv` on the screen (kept half a
// froxel inside the slice, so none bleeds into the next).
// `lower`: 0 the light, 1 the lower half: what fog is in closed rooms.
float4 fog_light_slice(Sky s, float2 uv, uint k, uint lower) {
    const float2 size = float2(k_fog_light_width, k_fog_light_height);
    const float2 inside = clamp(uv * size, float2(0.5, 0.5), size - 0.5);
    const float2 at = float2((float(k) * size.x + inside.x) / (size.x * float(k_fog_light_slices)), (float(lower) + inside.y / size.y) * 0.5);
    return read_texture(s.fog_light).SampleLevel(get_sampler(k_sampler_linear_clamp), at, 0.0);
}

// The light in the air between the camera and what a full-resolution pixel
// shows `distance` metres away (fog_light.slang): rgb, the lamps' and the
// sun's light added on the way; a, the share of the fog on the way that the
// sun reaches (1 without it). Past the last slice, the last's.
float4 fog_light_at(Sky s, uint2 pixel, float distance) {
    if (!(s.fog_light_far > 0.0) || !(distance > 0.0)) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float n = float(k_fog_light_slices);
    const float2 uv = saturate((float2(pixel) + 0.5) / max(s.full_size, float2(1.0, 1.0)));
    const float k = clamp(sqrt(min(distance / s.fog_light_far, 1.0)) * n - 1.0, -1.0, n - 1.0);
    const float k0 = floor(k);
    const float4 b = fog_light_slice(s, uv, uint(min(k0 + 1.0, n - 1.0)), 0u);
    // (Nearer than the first slice: from no light at the camera.)
    float4 a = float4(0.0, 0.0, 0.0, b.a);
    if (k0 >= 0.0) {
        a = fog_light_slice(s, uv, uint(k0), 0u);
    }
    return lerp(a, b, k - k0);
}

// How open to the sky the air is, 0 to 1, `rel` metres from the frame's camera (air_shelter.slang's
// cells). Past what the cells are sure to reach (k_shelter_far across, k_shelter_up, k_shelter_down;
// from the camera, not from the cells, which move a metre at a time): open, with the camera in the
// open; with it under a roof, as where the ray left them, for a hall goes on (to four times as far).
static const float k_shelter_far = 15.0;
static const float k_shelter_up = 6.5;
static const float k_shelter_down = 3.3;
float air_open(Sky s, float3 rel, float camera_open) {
    if (s.shelter.w < 0.0) {
        return 1.0;
    }
    const float side = float(k_shelter_cells);
    const float layers = float(k_shelter_layers);
    const float beside = max(abs(rel.x), abs(rel.z));
    const float out_there = max(saturate((beside - (k_shelter_far - 4.0)) / 4.0),
                                max(saturate((rel.y - (k_shelter_up - 2.5)) / 2.5), saturate((-rel.y - (k_shelter_down - 1.5)) / 1.5)));
    const float past = max(beside / k_shelter_far, max(rel.y / k_shelter_up, -rel.y / k_shelter_down));
    const float gone = lerp(saturate((past - 2.0) * 0.5), out_there, camera_open);
    if (gone >= 1.0) {
        return 1.0;
    }
    // (The cells are asked about k_shelter_at of the way across each.)
    const float3 at = clamp(s.shelter.xyz + rel / max(past, 1.0) - k_shelter_at, float3(0.0, 0.0, 0.0),
                            float3(side, layers, side) - 1.0);
    const float low = min(floor(at.y), layers - 2.0);
    Texture2D<float4> cells = read_texture(uint(s.shelter.w));
    const SamplerState filter = get_sampler(k_sampler_linear_clamp);
    const float v = (at.z + 0.5) / side;
    const float2 a = cells.SampleLevel(filter, float2((low * side + at.x + 0.5) / (side * layers), v), 0.0).rg;
    const float2 b = cells.SampleLevel(filter, float2(((low + 1.0) * side + at.x + 0.5) / (side * layers), v), 0.0).rg;
    const float2 both = lerp(a, b, at.y - low);
    // (Only cells in walls or the ground about it, nothing to go by: as at the camera.)
    const float open = both.g > 0.02 ? saturate(both.r / both.g) : camera_open;
    return lerp(open, 1.0, gone);
}

// The fog on the way to a pixel `distance` off that is in closed rooms, where the weather's does not
// come: how much more light comes through without it (1: none; at most 1 over what the way lets
// through). `reach_t`: what comes through the fog as far as it is known (`reach` metres: fog_light.slang's; in a
// mirror's view, which has none, a room's length about the camera).
float shelter_reach(Sky s) { return s.fog_light_far > 0.0 ? s.fog_light_far : 12.0; }
float sheltered_fog(Sky s, uint2 pixel, float distance, float reach_t) {
    if (s.shelter.w < 0.0 || !(distance > 0.0)) {
        return 1.0;
    }
    float share; // of that fog, in closed rooms
    if (s.fog_light_far > 0.0) {
        const float n = float(k_fog_light_slices);
        const float2 uv = saturate((float2(pixel) + 0.5) / max(s.full_size, float2(1.0, 1.0)));
        const float k = clamp(sqrt(min(distance / s.fog_light_far, 1.0)) * n - 1.0, 0.0, n - 1.0);
        const float k0 = min(floor(k), n - 2.0);
        share = lerp(fog_light_slice(s, uv, uint(k0), 1u).r, fog_light_slice(s, uv, uint(k0) + 1u, 1u).r, k - k0);
    } else {
        share = 1.0 - air_open(s, float3(0.0, 0.0, 0.0), 1.0);
    }
    return pow(max(reach_t, 1e-30), -saturate(share));
}

// The share of the haze's (or the clear air's) light on the way to a pixel `distance` off that never gets
// there: with the camera under the ground (Sky::under), the sky lights only the air over the land, out of a
// tunnel's mouth, not that in the tunnel (`share`: fog_light_at's a, over the land). In a storm it glowed
// in the dark 6 times brighter than the walls. `near`: how much of that haze is within the reach of
// fog_light.slang; past it, it is lit once any of the way was over the land. With none of that to go by
// (Sky::under negative: a mirror, `air_light` off) the first hundred metres are taken for the tunnel's.
float air_unlit(Sky s, float share, float near, float distance) {
    if (s.under >= 0.0) {
        return s.under * lerp(saturate(1.0 - 20.0 * share), 1.0 - share, near);
    }
    return -s.under * saturate(100.0 / max(distance, 1.0));
}

// The share of the fog's light that is the sun's own (what a shadow
// through the fog takes away): the sun through the clouds' mean shade
// against the sky's light from all round, so shafts are strong on a clear
// day and fade under an overcast sky. At most k_fog_sun_most.
float fog_sun_share(Sky s) {
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const float clouds = cloud_mean_shade(s);
    const float sun = dot(s.sun_light, luma) * saturate(clouds);
    // (The sky's light on a surface, over pi: from every way round, about half as much again.)
    const float sky = dot(sky_light_of(s), luma) * 4.7;
    return min(sun / max(sun + sky, 1e-6), k_fog_sun_most);
}

// The sun's light once thick cloud or fog has scattered it with the sky's: by day the two together
// are white (each alone warm or blue); low, it stays the colour it is.
float3 sun_through_cloud(Sky s) {
    const float grey = dot(s.sun_light, float3(0.2126, 0.7152, 0.0722));
    return lerp(s.sun_light, float3(grey, grey, grey), 0.8 * saturate((s.sun_direction.y - 0.1) * 3.0));
}

// What lights fog from the horizon along `level`: the sky there, or under a shut deck the deck's own
// light (the table is the open sky over it: a dull day's haze of falling or drifting snow was drawn
// in its blue over the grey clouds).
float3 fog_horizon(Sky s, float3 level) {
    const float3 sky = sample_sky(s, level);
    if ((s.flags & 1u) == 0u || s.cloud_cover <= 0.6) {
        return sky;
    }
    const float under = 1.0 - saturate((s.cam_alt - s.cloud_base) / max(s.cloud_top - s.cloud_base, 1.0));
    // (By night no brighter than the clouds are.)
    const float3 deck = sky_light_of(s) * lerp(1.0, k_night_glow_clouded, sky_night(s));
    return lerp(sky, deck, smoothstep(0.6, 0.95, s.cloud_cover) * (0.5 + 0.5 * saturate(s.cloud_density)) * under);
}

// A storm's sky through its rain: not one even grey. The deck's base shows through in darker and
// paler patches a kilometre or two across (carried by the wind as the clouds' billows are), and the rain's haze is palest low
// down, where the light comes in under the deck from beyond the storm. 1 where there is no such
// deck over the camera (shut, dense, raining) or `dir` is far from it.
float storm_sky(Sky s, float3 dir) {
    const float deck = (s.flags & 1u) == 0u ? 0.0
                     : smoothstep(0.85, 1.0, s.cloud_cover) * smoothstep(0.6, 1.0, s.cloud_density) * saturate(s.rain * 2.0) *
                       saturate((s.cloud_base - s.cam_alt) / 200.0);
    [branch] if (deck <= 0.0) {
        return 1.0;
    }
    float patches = 1.0;
    [branch] if (dir.y > 0.02) {
        const float2 p = dir.xz * (max(s.cloud_base - s.cam_alt, 100.0) / dir.y);
        // (Cells of 1280 and 640 m; the noise starts again after 4096 units, and eight rounds of it
        // are the 327600 m the billows' place wraps at, so nothing jumps there.)
        const float2 q = (s.billow_xz + p) * (8.0 * k_weather_wrap / 327600.0);
        const float n = weather_noise(q, 128.0, 307u) * 0.6 + weather_noise(q + float2(1856.0, 704.0), 64.0, 311u) * 0.4;
        const float even = max(smoothstep(6.0e3 * 6.0e3, 25.0e3 * 25.0e3, dot(p, p)), 1.0 - smoothstep(0.02, 0.1, dir.y));
        patches = lerp(lerp(0.7, 1.2, smoothstep(0.25, 0.75, n)), 1.0, even);
    }
    const float low = 1.0 + 0.35 * exp(-abs(dir.y) * 9.0);
    return lerp(1.0, patches * low, deck);
}

// The colour fog fades towards, looking along `dir`: the horizon's (`dust`: fog_dust's x).
float3 fog_color(Sky s, float3 dir, float dust) {
    const float3 level = normalize(float3(dir.x, max(dir.y, 0.03), dir.z));
    // (The sun's glow through the fog shaded as the air round the camera is: under a shut deck
    // it lit a blizzard's snow haze orange towards a low sun.)
    // (Lightning's flash lights the fog as it does the land.)
    const float mu = dot(dir, s.sun_direction);
    float3 fog = fog_horizon(s, level) * 0.6 + (sky_light_of(s) + float3(0.8, 0.86, 1.0) * s.flash) * 0.4 +
                 s.sun_light * (hg_phase(mu, 0.6) * 0.15 * cloud_air_shade(s, s.cam_alt));
    // A thick fog is a cloud on the ground, and lit as one from within: white by day, the sun and
    // the sky scattered through it many times (the horizon's colour, under a sky blue over it, made
    // it a deep blue).
    // (Dust sooner than mist: half as thick it is a cloud already, lit by what comes down through
    // it. Lit by the open horizon, a sandstorm at sunrise had the low sun's white glare in it, the
    // one bright thing in a storm the sun itself does not get through.)
    const float thick = saturate(smoothstep(0.004, 0.03, s.fog_density) + saturate(dust) * smoothstep(0.001, 0.008, s.fog_density));
    if (thick > 0.0) {
        const float3 open = sky_light_of(s);
        const float grey = dot(open, float3(0.2126, 0.7152, 0.0722));
        const float down = saturate(0.2 + s.sun_direction.y); // (the sun's light on the fog's top)
        const float3 white = lerp(open, float3(grey, grey, grey), 0.75) * 0.85 + float3(0.8, 0.86, 1.0) * (s.flash * 0.4) +
                             sun_through_cloud(s) * ((0.6 / k_pi_sky) * down * cloud_mean_shade(s) * (0.4 + 0.4 * min(hg_phase(mu, 0.6) * 2.0, 1.5)));
        fog = lerp(fog, white * lerp(0.9, 1.1, saturate(dir.y)), thick);
    }
    // (By night as the clouds it stands before are seen: left as it was, they showed blue in it.)
    return night_seen_by(s.night, dusty(s, fog * storm_sky(s, dir), dust));
}

// The share of its light the fog in a storm's shade keeps (cs_clouds finds the shade).
static const float k_storm_shade_fog = 0.25;

// The fog's colour in a storm's shade: no sun in it, and a share of the sky's.
float3 fog_shade_color(Sky s, float3 dir, float dust) {
    const float3 level = normalize(float3(dir.x, max(dir.y, 0.03), dir.z));
    // (Half way to grey: the light under a storm is its base's as much as the open sky's round it.)
    const float3 open = fog_horizon(s, level) * 0.6 + (sky_light_of(s) + float3(0.8, 0.86, 1.0) * s.flash) * 0.4;
    const float grey = dot(open, float3(0.2126, 0.7152, 0.0722));
    return night_seen_by(s.night, dusty(s, lerp(open, float3(grey, grey, grey), 0.5) * k_storm_shade_fog, dust));
}

// The air between the camera and what a pixel shows: the light it
// scatters in and how much of each colour of what lies there comes through.
struct Air {
    float3 light;
    float3 through;
};

// One slice of the air over the view at `uv` on the screen (kept half a
// froxel inside the slice, so none bleeds into the next).
Air aerial_slice(Sky s, float2 uv, uint k) {
    const float n = float(k_aerial_size);
    const float2 inside = clamp(uv * n, float2(0.5, 0.5), float2(n - 0.5, n - 0.5));
    const float2 at = float2((float(k) * n + inside.x) / (n * n), inside.y / n);
    Air a;
    a.light = read_texture(s.aerial).SampleLevel(get_sampler(k_sampler_linear_clamp), at, 0.0).rgb;
    a.through = read_texture(s.aerial_through).SampleLevel(get_sampler(k_sampler_linear_clamp), at, 0.0).rgb;
    return a;
}

// The air between the camera and what a full-resolution pixel shows
// `distance` metres away. Slice k ends aerial_far * ((k + 1) / n)^2 away;
// nearer than the first, from none at the camera; past the last, the
// last's air carried on alike (its transmittance to the power of the
// distance over aerial_far, the light it scatters in growing as it does).
Air aerial_at(Sky s, uint2 pixel, float distance) {
    Air none;
    none.light = float3(0.0, 0.0, 0.0);
    none.through = float3(1.0, 1.0, 1.0);
    if ((s.atmosphere & 2u) == 0u || !(distance > 0.0)) {
        return none;
    }
    const float n = float(k_aerial_size);
    const float far_end = max(s.aerial_far, 1.0);
    const float2 uv = saturate((float2(pixel) + 0.5) / max(s.full_size, float2(1.0, 1.0)));
    if (distance >= far_end) {
        const Air last = aerial_slice(s, uv, k_aerial_size - 1u);
        const float times = min(distance / far_end, 1000.0);
        Air a;
        a.through = pow(max(last.through, float3(1e-6, 1e-6, 1e-6)), float3(times, times, times));
        const float3 gone = float3(1.0, 1.0, 1.0) - last.through;
        // (Thin air, nothing taken out: the light grows with the distance.)
        a.light = last.light * select(gone > 1e-4, (float3(1.0, 1.0, 1.0) - a.through) / max(gone, float3(1e-4, 1e-4, 1e-4)),
                                      float3(times, times, times));
        return a;
    }
    const float k = clamp(sqrt(distance / far_end) * n - 1.0, -1.0, n - 1.0);
    const float k0 = floor(k);
    const float t = k - k0;
    const Air b = aerial_slice(s, uv, uint(min(k0 + 1.0, n - 1.0)));
    Air a = none;
    if (k0 >= 0.0) {
        a = aerial_slice(s, uv, uint(k0));
    }
    Air out_air;
    out_air.light = lerp(a.light, b.light, t);
    out_air.through = lerp(a.through, b.through, t);
    return out_air;
}

// The clouds in front of a full-resolution pixel `distance` metres away,
// from the half-resolution cloud targets: the texel of the four nearest
// whose own distance matches best (so the clouds keep to silhouettes).
// Returns their light (rgb) and transmittance (a), and in `first` the
// distance to the first of them (metres).
// `fog_lit`: the share of the fog's light before the pixel that is not in a storm's shade.
float4 clouds_at(Sky s, uint2 pixel, float distance, out float first, out float end, out float fog_lit) {
    first = 3.0e38;
    end = 3.0e38;
    fog_lit = 1.0;
    if ((s.flags & 1u) == 0u) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const int2 hsize = int2(s.half_size);
    const float2 at = (float2(pixel) + 0.5) * 0.5 - 0.5;
    const int2 base = int2(floor(at));
    Texture2D<float4> ta = read_texture(s.clouds_a);
    Texture2D<float4> tb = read_texture(s.clouds_b);
    const float want = log2(max(distance, 1.0) * 0.001 + 1.0);
    const float2 frac_at = at - float2(base);
    // The four texels round the pixel, each scored by how far its scene
    // depth is from the pixel's: the nearest in depth gives where the clouds
    // start; those as near as it (within a tenth of a doubling, so the sky
    // and a surface never mix) are blended bilinearly, so cloud edges are
    // smooth rather than drawn in 2x2 blocks.
    float score[4];
    int2 q[4];
    float best = 3.0e38;
    int pick = 0;
    [unroll] for (int k = 0; k < 4; ++k) {
        q[k] = clamp(base + int2(k & 1, k >> 1), int2(0, 0), hsize - 1);
        const float d = tb.Load(int3(q[k], 0)).y;
        score[k] = abs(log2(d + 1.0) - want);
        if (score[k] < best) {
            best = score[k];
            pick = k;
        }
    }
    const float4 b = tb.Load(int3(q[pick], 0));
    first = b.x * 1000.0;
    fog_lit = saturate(b.w);
    if (distance < first) {
        return float4(0.0, 0.0, 0.0, 1.0); // the pixel is in front of the clouds
    }
    float4 a = float4(0.0, 0.0, 0.0, 0.0);
    float total = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        const float wx = (k & 1) != 0 ? frac_at.x : 1.0 - frac_at.x;
        const float wy = (k >> 1) != 0 ? frac_at.y : 1.0 - frac_at.y;
        const float w = score[k] <= best + 0.1 ? max(wx * wy, 1e-4) : 0.0;
        a += ta.Load(int3(q[k], 0)) * w;
        total += w;
    }
    a /= total;
    // Nearer than where the march ended (the far field's voxels are not in
    // depth): only the share of the clouds in front of it, by distance.
    end = b.z * 1000.0;
    if (distance < end) {
        const float share = saturate((distance - first) / max(end - first, 1.0));
        a = float4(a.rgb * share, lerp(1.0, a.a, share));
    }
    return a;
}

float4 clouds_at(Sky s, uint2 pixel, float distance, out float first, out float end) {
    float fog_lit;
    return clouds_at(s, pixel, distance, first, end, fog_lit);
}

float4 clouds_at(Sky s, uint2 pixel, float distance, out float first) {
    float end;
    return clouds_at(s, pixel, distance, first, end);
}

// --- Rain and snow ---------------------------------------------------------------

uint weather_hash(uint3 v) {
    v = v * uint3(1664525u, 1013904223u, 2654435761u) + uint3(1013904223u, 1664525u, 374761393u);
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    return v.x ^ (v.x >> 13u);
}

float weather_unit(uint3 v) { return float(weather_hash(v) & 0xFFFFFFu) / 16777216.0; }

// Value noise over the ground, 0 to 1, in cells of `cell` metres, the same
// again every k_weather_wrap metres (so the camera's wrapped place moves
// it on without a jump). `seed` picks the pattern.
float weather_noise(float2 at, float cell, uint seed) {
    const float2 v = at / cell;
    const float2 i = floor(v);
    const float2 u = v - i;
    const float2 w = u * u * (3.0 - 2.0 * u);
    const int period = int(k_weather_wrap / cell);
    const int2 a = int2(i);
    const uint2 c0 = uint2(((a % period) + period) % period);
    const uint2 c1 = uint2((((a + 1) % period) + period) % period);
    const float n00 = weather_unit(uint3(c0.x, c0.y, seed));
    const float n10 = weather_unit(uint3(c1.x, c0.y, seed));
    const float n01 = weather_unit(uint3(c0.x, c1.y, seed));
    const float n11 = weather_unit(uint3(c1.x, c1.y, seed));
    return lerp(lerp(n00, n10, w.x), lerp(n01, n11, w.x), w.y);
}

// How far through its slide a layer of what blows along is (0 to 1; two layers, half a slide apart,
// each faded out as it starts again). `fresh`: what to add to the noise's seed, another every slide
// (with one seed the same four seconds played over and over). The time wraps at 896 slides whole.
float drift_phase(float time, int layer, out uint fresh) {
    const float slides = time / k_drift_cycle + 0.5 * float(layer);
    fresh = (uint(max(slides, 0.0)) % 896u) * 256u;
    return frac(slides);
}

// The cover map holds three squares, one above the other: k_cover_size texels of a metre, under
// them as many of k_cover_near a side round the camera (a roof's edge near by is drawn where it is), and, under
// the guides of these two, as many of twice k_cover_near (as fine as the voxels are out to there),
// each on its own texels' grid in the world, so a texel stays in its place as the camera moves. One is
// drawn a frame, in turns (renderer.cpp): Sky::cover_near has the near one's corner, and what to add
// to each one's heights, which are from the camera's as it was then (the middle one's: k_cover_middle_at).
// Under the first two, and under the third, are their guides (sky.slang cs_weather_cover_guide): for each texel of both the highest
// height in the texels round it that a point in it asks (cover_round), then the same with the lowest.
// Most points on flat ground and floors are over the one or well under the other: one read, or two, is
// their answer. (A slope climbs in its own texels, so there the wide square is often read as well.)
static const uint k_cover_rows = 9u * k_cover_size; // the map's rows (gpu: renderer.cpp k_cover_rows)
int cover_round(bool near) { return near ? 2 : 1; } // texels either side: near by four places a texel aside are asked

// How open to the sky `q` (camera-relative x, z) is for a surface at `p`, facing `n`, by one of the cover
// map's squares (`corner_at`: its corner; `texel`: metres; `row`: its first row): x: 0 to 1, each of the
// four texels round it judged by itself and blended (heights do not blend across a roof's edge);
// y: the same with what is low over the point left out.
float2 cover_open(Sky s, float2 q, float3 p, float3 n, float2 corner_at, float texel, uint row, float lift) {
    const float2 st = (q - corner_at) / texel - 0.5;
    const float2 corner = clamp(floor(st), 0.0, float(k_cover_size) - 2.0);
    const float2 w = saturate(st - corner);
    // (One gather: the four heights at (0,1), (1,1), (1,0), (0,0) of the square the point is in, asked
    // for at the corner the four share, so the card and these weights never disagree on the square.)
    const float2 at = (corner + 1.0 + float2(0.0, float(row))) / float2(float(k_cover_size), float(k_cover_rows));
    const float4 h = read_texture_float(s.cover).GatherRed(get_sampler(k_sampler_linear_clamp), at);
    // What leans is in its own texels higher up its slope: each texel is allowed what the surface's
    // own plane climbs to within it (to k_cover_own), or every steep bank and leaning wall sheltered
    // itself in bands.
    float4 own = float4(0.0, 0.0, 0.0, 0.0);
    if (n.y > 0.0) {
        const float2 slope = -n.xz / max(n.y, 0.1); // metres up a metre along x and z
        const float2 to_corner = (corner + 1.0) * texel + corner_at - p.xz;
        const float half_texel = 0.5 * texel;
        const float within = (abs(slope.x) + abs(slope.y)) * half_texel;
        const float4 dx = to_corner.x + float4(-half_texel, half_texel, half_texel, -half_texel);
        const float4 dz = to_corner.y + float4(half_texel, half_texel, -half_texel, -half_texel);
        own = clamp(slope.x * dx + slope.y * dz + within, 0.0, k_cover_own) * smoothstep(0.0, 0.3, n.y);
    }
    // At (or above) what is on top (the map is a voxel low already): open.
    const float4 over = h + lift - (p.y + max(n.y, 0.0) * 0.25) - own;
    const float4 plain = saturate((0.25 - over) / 0.5);
    const float4 thing = 1.0 - smoothstep(k_cover_low, k_cover_low + 1.0, over);
    const float4 share = float4((1.0 - w.x) * w.y, w.x * w.y, w.x * (1.0 - w.y), (1.0 - w.x) * (1.0 - w.y));
    return float2(dot(plain, share), dot(max(plain, thing), share));
}

// What is low over the point (under k_cover_low: a box, a crate, a car, and fading out a metre higher:
// crates stacked) is a thing standing there, not a roof, wherever there is also open sky close by:
// its texels left a dry (or snowless) band round each (a box sat in a pale square after rain), where
// the rain falls slanted and splashes anyway. Under a ceiling nothing close by is open, and a table,
// a shelf, a low loft stay as dry as the room.
float cover_past_things(float2 open) { return lerp(open.x, open.y, saturate(open.x * 6.0)); }

// How open to the sky a camera-relative point on a surface with normal `n`
// is (1: rain and snow reach it; 0: something above shelters it), from the
// cover map. A wall is judged from the open air just in front of it.
// Without the map (or past it): open. `falling`: for what falls now (rain's
// streaks, its rings on water), which big bodies (a giant overhead) stop
// too; what lies on surfaces (wet, snow) goes by roofs alone, so the ground
// does not dry under her as she walks over it, nor her own skin under her
// own bones.
// `plain`: by the nearest texel alone (always so for what falls), for the far field. The rest is
// for what is near on the ground and it is long: call it once in a shader (three copies of it in the shading
// cost every pixel 0.2 ms at 4K, dry weather too, PC 2026-12-30).
float open_sky_for(Sky s, float3 p, float3 n, bool falling, bool plain = false) {
    if ((s.weather_flags & 4u) == 0u) {
        return 1.0;
    }
    const float2 q = p.xz + n.xz * 0.75;
    const float2 uv = (q - s.cover_origin) / s.cover_size;
    if (any(uv < 0.0) || any(uv >= 1.0)) {
        return 1.0;
    }
    const float reach = 0.5 * k_cover_near * float(k_cover_size); // metres the near square goes to
    const float aside = max(abs(q.x), abs(q.y));
    if (falling || plain) {
        // The nearest texel: heights do not blend across a roof's edge.
        const bool close = aside < reach - 2.0;
        const float2 texel = close ? (q - s.cover_near.xy) / k_cover_near : uv * float(k_cover_size);
        const int2 t = clamp(int2(texel), int2(0, 0), int2(int(k_cover_size) - 1, int(k_cover_size) - 1));
        const float h = read_texture_float(falling ? s.cover_falling : s.cover).Load(int3(t.x, t.y + (close ? int(k_cover_size) : 0), 0)) +
                        (close ? s.cover_near.z : s.cover_near.w);
        // At (or above) what is on top (the map is a voxel low already): open.
        return saturate((p.y + max(n.y, 0.0) * 0.25 - h + 0.25) / 0.5);
    }
    // For the surfaces: by the near square, past it by the middle one, past that by the wide one, each fading
    // into the next. (The voxels of each's size end up to two bricks short of its rim.)
    const float by_near = saturate((reach - 4.0 - aside) / 6.0);
    const float by_middle = saturate((2.0 * reach - 8.0 - aside) / 8.0);
    const float side = s.cover_size / float(k_cover_size);
    const float4 near_at = float4(s.cover_near.xyz, k_cover_near);
    const float4 middle_at = by_near < 1.0 ? float4(load4(read_buffer(s.bolt_buffer), s.bolt_offset - 16u - k_bolt_at + k_cover_middle_at).xyz, 2.0 * k_cover_near)
                                           : near_at;
    const float4 wide_at = float4(s.cover_origin, s.cover_near.w, side);
    // The guide first. Over all there is round the point, or well under it: the answer the rest would give.
    {
        const bool near = by_near >= 1.0;
        const bool middle = !near && by_middle >= 1.0;
        const float4 at = near ? near_at : (middle ? middle_at : wide_at); // xy: its corner; z: to add to its heights; w: metres a texel
        const float2 texel = (q - at.xy) / at.w;
        const int2 t = clamp(int2(texel), int2(0, 0), int2(int(k_cover_size) - 1, int(k_cover_size) - 1));
        const int row = t.y + int(k_cover_size) * (near ? 3 : (middle ? 7 : 2));
        const float level = p.y + max(n.y, 0.0) * 0.25 - at.z;
        Texture2D<float> cover = read_texture_float(s.cover);
        if (cover.Load(int3(t.x, row, 0)) - level <= -0.24995) { // (as the sum below takes 0.9999 for all)
            return 1.0;
        }
        if (near || (by_near <= 0.0 && (middle || by_middle <= 0.0))) {
            // (Not what a leaning surface may climb in its own texels, cover_open's `own` at its most.)
            const float climbs = n.y > 0.0 ? min((abs(n.x) + abs(n.z)) / max(n.y, 0.1) * (2.0 * at.w + 1.0), k_cover_own) : 0.0;
            if (cover.Load(int3(t.x, row + int(k_cover_size) * (middle ? 1 : 2), 0)) - level - climbs >= 0.25) {
                return 0.0;
            }
        }
    }
    // Near by, all open round the point in the wide square is the answer. (All shut is not: the first texel under a roof
    // may be a hand in from its edge, where the near square still says open, and the edge between the two
    // was a straight line along the metres.)
    if (by_near > 0.0 && cover_open(s, q, p, n, wide_at.xy, side, 0u, wide_at.z).x >= 0.9999) {
        return 1.0;
    }
    // How much of the metre (past the near square, of the texel and a half) round the point is open, from four
    // places in the square. A roof's edge has half of it open whichever way it runs, and so has a wall's foot, a
    // little less for the voxels being fatter than the wall: shut only where most of it is covered, a hand or two in.
    // (Asked at one place alone, a turned house's foot had a tooth of bare ground for each of the texels' steps.)
    const float3 shares = float3(by_near, (1.0 - by_near) * by_middle, (1.0 - by_near) * (1.0 - by_middle));
    float2 open_by[3] = { float2(0.0, 0.0), float2(0.0, 0.0), float2(0.0, 0.0) };
    float all_open = 0.0;
    [loop] for (int k = 0; k < 3; ++k) {
        if (shares[k] <= 0.0) {
            continue;
        }
        const float4 at = k == 0 ? near_at : (k == 1 ? middle_at : wide_at);
        const float out_by = k == 0 ? 0.25 : 0.5 * at.w;
        [loop] for (int i = 0; i < 4; ++i) {
            const float2 aside_by = float2((i & 1) != 0 ? out_by : -out_by, (i & 2) != 0 ? out_by : -out_by);
            open_by[k] += 0.25 * cover_open(s, q + aside_by, p, n, at.xy, at.w, k == 0 ? k_cover_size : (k == 1 ? 6u * k_cover_size : 0u), at.z);
        }
        all_open += shares[k] * open_by[k].x;
    }
    if (all_open <= 0.0 || all_open >= 0.9999) {
        return all_open <= 0.0 ? 0.0 : 1.0; // (well under a roof, or out from under it)
    }
    // Rain and snow blow a little way in under an edge, further here than there: two sizes of noise,
    // 0.5 m and 0.125 m, that wrap with the weather's; each its mean where it is too far off to
    // resolve, and on a wall, whose every height has the one place. No ruler's line.
    float ragged = 0.0; // -0.5 to 0.5
    const float2 keep = saturate(2.0 - length(p) / float2(80.0, 20.0)) * saturate(n.y * 3.0);
    if (keep.x > 0.0) {
        const float2 at = s.place + q;
        ragged += (weather_noise(at, 0.5, 79u) - 0.5) * 0.7 * keep.x;
        if (keep.y > 0.0) ragged += (weather_noise(at, 0.125, 73u) - 0.5) * 0.3 * keep.y;
    }
    // (By a share: a turned roof's edge has the texels' own even waves, a hand deep and half a
    // metre long, and they were plain to see until these were as deep. Where one square fades into the next
    // it is what they say that is blended, not each one's line: those lay side by side, a grey band between.)
    const float2 said = open_by[0] * shares.x + open_by[1] * shares.y + open_by[2] * shares.z;
    return smoothstep(0.1, 0.24, cover_past_things(said) * (1.0 + ragged));
}

float open_sky(Sky s, float3 p, float3 n) {
    return open_sky_for(s, p, n, false);
}
// For glass (its two faces): one look at the finest square there, blended, no ragged edge. What is low before
// a pane (a planter) is no roof, and a wall's own thick voxels in a texel or two do not shut the pane in it.
float open_sky_glass(Sky s, float3 p, float3 n) {
    if ((s.weather_flags & 4u) == 0u) {
        return 1.0;
    }
    const float2 q = p.xz + n.xz * 0.75;
    const float2 uv = (q - s.cover_origin) / s.cover_size;
    if (any(uv < 0.0) || any(uv >= 1.0)) {
        return 1.0;
    }
    const bool close = max(abs(q.x), abs(q.y)) < 0.5 * k_cover_near * float(k_cover_size) - 4.0;
    const float2 open = cover_open(s, q, p, n, close ? s.cover_near.xy : s.cover_origin, close ? k_cover_near : s.cover_size / float(k_cover_size),
                                   close ? k_cover_size : 0u, close ? s.cover_near.z : s.cover_near.w);
    return smoothstep(0.04, 0.2, cover_past_things(open));
}

// Rain on the water and on puddles (W5c): rings spreading from where drops land. Three
// layers of cells (k_rain_cells metres, a ground place `at`, wrapped as the
// weather's are); in each cell, each second of a layer's own cycle (its
// second counted within the k_rain_cycle clock, so the clock's wrap is one
// more second), a drop lands with chance `rain` at a place and moment from
// a hash, its ring spreading to 0.3 of the cell in k_rain_life seconds as
// it fades, its middle kept 0.3 of a cell in and the whole faded out
// before the cell's edge. Nothing is kept from frame to frame. Returns the
// rings' slope (x, z); `fine` is how much of them a pixel `footprint`
// metres wide resolves (four pixels a ring's wavelength, as the waves;
// where it does not, the rain roughens the glint instead).
static const float k_rain_cycle = 64.0;      // seconds (water.h's k_water_rain_period)
static const float k_rain_life = 0.6;        // seconds a ring lasts
static const float k_rain_wavelength = 0.03; // metres between a ring's crests
static const float k_rain_height = 0.0012;   // metres: a fresh ring's height
float rain_cell(uint layer) { return layer == 0u ? 0.5 : (layer == 1u ? 0.4 : 0.32); } // metres (each divides k_weather_wrap)
float2 rain_rings(float2 at, float rain, float clock, float footprint, out float fine) {
    fine = saturate(k_rain_wavelength / max(footprint * 4.0, 1e-6) - 1.0);
    float2 slope = float2(0.0, 0.0);
    if (fine <= 0.0 || rain <= 0.0) {
        return slope;
    }
    const float w = k_rain_wavelength;
    const float a = 6.2831853 / w;
    [unroll]
    for (uint layer = 0; layer < 3; ++layer) {
        const float cell = rain_cell(layer);
        const float2 v = at / cell;
        const float2 c = floor(v);
        const int period = int(k_weather_wrap / cell + 0.5);
        const int2 ci = ((int2(c) % period) + period) % period;
        // The layer's cycle (1 s, its start shifted by the layer) and which second.
        const float t = clock + float(layer) * 0.37;
        const float turn = floor(t);
        const uint second = uint(turn) % uint(k_rain_cycle);
        const uint3 key = uint3(uint(ci.x), uint(ci.y), second * 3u + layer + 101u);
        if (weather_unit(key) >= rain * 0.85) {
            continue; // no drop here this time
        }
        const float age = (t - turn) - weather_unit(key + uint3(0u, 0u, 7919u)) * (1.0 - k_rain_life);
        if (age <= 0.0 || age >= k_rain_life) {
            continue;
        }
        const float2 middle = float2(0.3, 0.3) + 0.4 * float2(weather_unit(key + uint3(0u, 0u, 15013u)),
                                                              weather_unit(key + uint3(0u, 0u, 22111u)));
        const float2 in_cell = v - c;
        const float2 off = (in_cell - middle) * cell; // metres from where it landed
        const float r = length(off);
        const float life = age / k_rain_life;
        const float d = r - life * 0.3 * cell;    // from the ring's crest
        const float envelope = exp(-(d * d) / (w * w));
        // Fading as it spreads (in over its first 30 ms), and out before
        // the cell's edge; none at its very middle (no point there).
        const float edge = min(min(in_cell.x, 1.0 - in_cell.x), min(in_cell.y, 1.0 - in_cell.y)) * cell;
        const float fade = (1.0 - life) * (1.0 - life) * saturate(age / 0.03) * smoothstep(0.0, 2.0 * w, edge) *
                           saturate(r / w);
        // The height h = A sin(a d) e^-(d/w)^2, sloped along the radius.
        const float dh = k_rain_height * fade * envelope * (a * cos(a * d) - 2.0 * d / (w * w) * sin(a * d));
        slope += r > 1e-5 ? off / r * dh : float2(0.0, 0.0);
    }
    return slope * fine;
}

// A surface `wet` (0 to 1): water fills the pores (rough, non-metal
// surfaces darken most) and films the surface (glossier).
void wet_surface(float wet, inout float3 base, inout float rough, float metal) {
    if (wet <= 0.0) {
        return;
    }
    const float porous = saturate(rough * 1.3) * (1.0 - saturate(metal));
    base *= lerp(1.0, 0.45, wet * porous);
    // (A film of water, not a damp matt: at 0.2 a road in a downpour showed
    // no sky and no lamp in it; real wet ground is dark with long bright
    // reflections.)
    rough = lerp(rough, min(rough, k_wet_rough), wet);
}

// How much of a surface's film of water the ground's wetness (0 to 1) has
// laid: whole by a quarter (the first minute of hard rain darkens and
// glosses a road; the rest of the way water gathers into puddles).
float wet_film(float wetness) { return saturate(wetness * 4.0); }

// What the ground's shape does with the weather at a point (all 0: plain ground): roads have
// it from their own section (resolve.slang's road_shape), sunk decals from their depth.
struct GroundShape {
    float low;   // metres under what lies round it: water gathers there first (negative: it drains)
    float soil;  // 0 to 1: how much of it is bare soil (soaked, it turns to dark, slick mud)
    // What snow fills until it is level with what lies round it: a hole, a decal's relief.
    float3 settled; // the normal of what lies round it (0: not known, nothing levelled)
    float deep;     // metres of snow that bury it
    // Where wheels run, for the snow (road_shape):
    float driven; // 0 to 1: how much is driven there (0: no tracks at all, and none of the rest is read)
    float track;  // 0 to 1: how far in a track the point lies (1 along its middle)
    float mean;   // the same over the whole road
    float seen;   // 0 to 1: how far a pixel resolves the tracks (0: only their mean is seen)
    float2 lane;  // metres across the road from its middle, and along it
    float2 span;  // metres a pixel spans each way
    float2 lean;  // which way a wheel's groove, a metre deep, would tip the ground there (the normal's x and z)
    float2 across; // the way across the road (lane.x's, x and z)
    float2 along; // and along it (lane.y's)
};
static const float k_low_level = 12.0; // the puddles' level (0 to 1) a metre lower is worth
static const float k_snow_deep = 0.3;  // metres of snow lying where its cover is whole (what it buries)
static const float k_low_dry = 0.9;    // how far the level falls as the ground dries (only what lies low holds water)

// What wheels have done to the snow at a point of a road (GroundShape, with something driven there)
// under `cover` (0 to 1) of it. Real tracks are long: many wheels in nearly one line leave streaks
// metres long and a hand wide, so what breaks them up is laid out along the road, not in the world's
// round patches (they read as blots; the owner's pictures beside photographs, 2026-12-25). In deep
// snow they are only pressed: nearly white, seen by the light on their grooves and raised edges and
// up close by the tyres' tread. Each part fades to its mean as a pixel outgrows it.
struct SnowTracks {
    float packed;  // how much of the snow there is pressed (0 to 1)
    float bare;    // how much of it is worn away to the road (0 to 1)
    float2 tipped; // what its grooves and tread add to the normal (x and z)
};
// How high the snow stands in a tyre's print (0 to 1: where its grooves were), at metres across the road
// and along it: tyres 20 cm wide, side by side, each its own way round. Two grooves run all along it; from
// them slanted cuts to its middle and shoulder blocks out to its sides, a pitch of some 6 cm that varies.
float tyre_groove(float off, float half_wide) { return 1.0 - smoothstep(half_wide * 0.45, half_wide * 1.25, abs(off)); }
float tyre_print(float2 at) {
    const float tyre = floor(at.x / 0.23);
    const float u = at.x - (tyre + 0.5) * 0.23;
    const float turn = frac(tyre * 0.381966 + 0.21);
    const float y = (turn > 0.5 ? at.y : -at.y) + turn * 3.0;
    const float v = y + 0.012 * sin(y * 8.8495);
    const float a = abs(u);
    const float pitch = 0.062;
    const float middle = tyre_groove((frac((v + a * 0.9) / pitch) - 0.5) * pitch, 0.006) * smoothstep(0.006, 0.012, a);
    const float shoulder = tyre_groove((frac((v + a * 0.25) / pitch + (u > 0.0 ? 0.5 : 0.0)) - 0.5) * pitch, 0.008);
    return max(tyre_groove(a - 0.036, 0.0065), a < 0.036 ? middle : shoulder) * (1.0 - smoothstep(0.088, 0.1, a));
}

SnowTracks snow_tracks(GroundShape shape, float cover) {
    const float2 span = max(shape.span, 1e-4);
    const float wide = saturate(2.0 - span.x / 0.07) * saturate(2.0 - span.y / 2.5);
    const float fine = saturate(2.0 - span.x / 0.022) * saturate(2.0 - span.y / 0.8);
    const float crumb = saturate(2.0 - span.x / 0.03) * saturate(2.0 - span.y / 0.045);
    float across = shape.lane.x;
    if (wide > 0.0) { // (no line is quite straight)
        across += (weather_noise(float2(shape.lane.y / 6.0, 0.5), 1.0, 61u) - 0.5) * 0.25;
    }
    float streak = 0.0; // -0.5 to 0.5
    if (wide > 0.0) {
        streak += (weather_noise(float2(across / 0.14, shape.lane.y / 5.0), 1.0, 71u) - 0.5) * 0.55 * wide;
    }
    if (fine > 0.0) {
        streak += (weather_noise(float2(across / 0.045, shape.lane.y / 1.6), 1.0, 73u) - 0.5) * 0.3 * fine;
    }
    if (crumb > 0.0) {
        streak += (weather_noise(float2(shape.lane.x / 0.06, shape.lane.y / 0.09), 1.0, 79u) - 0.5) * 0.15 * crumb;
    }
    const float t = shape.track + streak * 1.4;
    SnowTracks o;
    // (Far off, the means of the same over the road: 1.1 and 0.57 of the tracks' own, measured.)
    o.packed = lerp(saturate(shape.mean * 1.1), smoothstep(0.2, 0.6, t), shape.seen) * shape.driven;
    o.bare = lerp(saturate(shape.mean * 0.57), smoothstep(0.5, 0.95, t), shape.seen) * shape.driven *
             (1.0 - 0.95 * smoothstep(0.0, 0.9, cover));
    o.tipped = shape.lean * (0.05 * cover * shape.driven);
    // The tread, where the last wheel left it whole, while a pixel resolves its grooves. (An even
    // pattern of blocks over the whole track read as a checkerboard; the owner's PC, 2026-12-26.)
    const float tread = saturate(2.0 - max(span.x, span.y) / 0.008) * o.packed * cover * smoothstep(0.35, 0.8, shape.track);
    if (tread > 0.0) {
        const float kept = smoothstep(0.42, 0.75, weather_noise(float2(shape.lane.x / 0.3, shape.lane.y / 1.1), 1.0, 83u) * 0.7 +
                                                      weather_noise(float2(shape.lane.x / 0.09, shape.lane.y / 0.25), 1.0, 84u) * 0.3);
        if (kept > 0.0) {
            const float2 at = float2(across, shape.lane.y);
            // (Tens of kilometres along a road a float steps by millimetres: over a few of its steps there.)
            const float2 a = float2(max(0.003, 0.5 * span.x), max(max(0.003, 0.5 * span.y), abs(shape.lane.y) * 4e-7));
            const float h = tyre_print(at);
            const float2 slope = float2(tyre_print(at + float2(a.x, 0.0)) - h, tyre_print(at + float2(0.0, a.y)) - h) / a;
            o.tipped -= (shape.across * slope.x + shape.along * slope.y) * (0.0035 * tread * kept); // (3.5 mm)
        }
    }
    return o;
}

// How much of the ground at `at` (metres, wrapped) lies under snow at `cover` (0 to 1), a pixel
// `pixel` metres wide there: snow fills the hollows first, whole and white, and what stands up out of
// it stays bare: tufts and stones, then only the odd tuft, none from 0.85 on. (Laid over all the
// ground at once, each spot part white, grass showed through it as through fog.) `tilt`: how far the
// spot leans off its surface (0 flat to 1: a blade, a stone's side: bare for longer).
// The ground's small unevenness is four sizes of noise, 1.8 m down to 3 cm, each its mean once a pixel
// spans it and the snow's edge as much softer: far off the ground is as white as its share of snow.
float snow_lies(float2 at, float cover, float tilt, float pixel) {
    if (cover <= 0.0) return 0.0;
    if (cover >= 0.85) return 1.0;
    const float4 keep = saturate(2.0 - pixel / float4(0.5, 0.125, 0.03125, 0.0078125));
    const float4 size = float4(0.42, 0.36, 0.15, 0.04);
    float h = 0.5 + tilt * 0.25;
    if (keep.x > 0.0) {
        // (Each size turned another way, by whole numbers so all of it still wraps, and the large ones
        // bent: noise is made of squares, and they showed in the patches' outlines.)
        const float2 fold = float2(2.0 * at.x - at.y, at.x + 2.0 * at.y);
        const float2 q = at + (keep.y > 0.0 ? (float2(weather_noise(fold, 1.0, 29u), weather_noise(fold, 1.0, 31u)) - 0.5) * 0.3 * keep.y
                                            : float2(0.0, 0.0));
        h += (weather_noise(float2(q.x - 2.0 * q.y, 2.0 * q.x + q.y), 4.0, 23u) - 0.5) * size.x * keep.x;
        if (keep.y > 0.0) h += (weather_noise(float2(2.0 * q.x - q.y, q.x + 2.0 * q.y), 1.0, 25u) - 0.5) * size.y * keep.y;
        if (keep.z > 0.0) h += (weather_noise(float2(3.0 * at.x - 2.0 * at.y, 2.0 * at.x + 3.0 * at.y), 0.5, 27u) - 0.5) * size.z * keep.z;
        if (keep.w > 0.0) h += (weather_noise(float2(4.0 * at.x - at.y, at.x + 4.0 * at.y), 0.125, 33u) - 0.5) * size.w * keep.w;
    }
    const float level = 0.24 + cover * 0.7 + saturate((cover - 0.75) * 10.0) * 0.3;
    const float edge = 0.05 + 0.37 * length((1.0 - keep) * size);
    return smoothstep(-edge, edge, level - h) * saturate(cover * 20.0);
}

// The weather on a surface at camera-relative `p`: wet (darker where it is
// porous, glossier, puddles in the hollows of flat ground) and snow on
// what faces up, where the sky is open above it. `wet_already`: how wet it
// is otherwise (a wet decal: what went in the water), the wetter counted.
// `surface_n`: the surface's own normal (not the normal map's: a road's
// grain tilted it off flat in patches). `puddle`: how much of it is standing
// water (0 to 1; its highlights' spread from the bumps under it gone too).
// `pixel`: metres a pixel spans there (the puddles' edges a pixel soft).
// `covered`: how much of it lies under standing water or snow (what was in its hollows is not seen).
// `moves`: it may move (render::Blotches not `world`): snow lies evenly on it, or the ground's patches slid over it.
// `film`: how much of it a film of water lies over (0 to 1), snow aside.
// `buried`: how much of what sinks there (shape.deep) is filled with snow, level with what lies round it.
// `looks`: the way it faces as how open it stands is judged: its own normal, a leafy crown's bent out from the
// crown's middle, not a normal map's (its grain leant the look aside); as cs_sun_open has it.
// `plain`: how open it stands by the cover map's nearest texel alone (a constant: the far field, and
// what shading shades without cs_sun_open).
// `known`: how open it stands, where that was found already (0 to 1; below 0: not).
// `shape`: the ground's own there (GroundShape): what lies low holds water first and longest.
void weather_surface(Sky s, float3 p, float wet_already, GroundShape shape, inout float3 base, inout float rough, inout float metal,
                     inout float3 n, float3 surface_n, float pixel, bool moves, out float puddle, out float covered,
                     out float buried, out float film, float3 looks, bool plain = false, float known = -1.0) {
    puddle = 0.0;
    covered = 0.0;
    buried = 0.0;
    film = wet_already;
    if ((s.weather_flags & 2u) == 0u) {
        wet_surface(wet_already, base, rough, metal);
        return;
    }
    const float open = known >= 0.0 ? known : open_sky_for(s, p, looks, false, plain);
    if (open <= 0.0) {
        wet_surface(wet_already, base, rough, metal);
        return;
    }
    const float2 at = s.place + p.xz;
    const float up = n.y;
    const float3 lying = ground_here(s, p.xz); // (wetness, snow cover)
    // (Mud: soaked soil, darker and slicker than what is only wetted; firm when frozen.)
    const float mud = shape.soil * saturate((lying.x - 0.1) / 0.5) * (1.0 - saturate(lying.z)) * open;
    base *= 1.0 - 0.45 * mud;
    rough *= 1.0 - 0.4 * mud;
    // (Walls half: rain runs off them, and a house front is no mirror.)
    film = max(wet_film(lying.x) * open * lerp(0.5, 1.0, saturate(up)), wet_already);
    wet_surface(film, base, rough, metal);
    // Puddles: water standing in the low spots of the ground's small
    // unevenness (a noise of hollows 4 m, 1.3 m and 0.4 m across, its cells
    // warped so they are not round), up to a level that rises as it gets
    // wetter: they grow from the deepest spots and shrink back into them as
    // it dries, each a mirror with a sharp shore (the level's line, a pixel
    // soft), never the whole road half a puddle.
    // Far off, where a pixel spans a hollow, the finer hollows are their mean
    // (filtered by the pixel's size, as the rain's rings are): the shores
    // widen to the pixel and the puddles there blend to their share of the
    // ground, never a speckle that crawls as the camera moves (no frames blended).
    // (Low places fill long before level ground does, and dry last, from their rims in: the level
    // falls to a hole's own floor just as the ground is dry, however deep it is.)
    const float sunk = shape.low * k_low_level;
    const float level = lerp(k_puddle_low, k_puddle_high, saturate((lying.x - 0.35) / 0.65)) -
                        max(k_low_dry, sunk + k_puddle_low + 0.05) * saturate(1.0 - lying.x / 0.35);
    if ((lying.x > 0.35 || (shape.low > 0.0 && level + sunk + max(pixel * 0.8, 0.04) > 0.0)) && surface_n.y > 0.985) {
        // (The level from 0.3 to 0.47 put two fifths of a road under water: one sheet of
        // mirror. Now a hundredth of the ground as they start, a sixth soaked: separate
        // pools in the deepest hollows, as rain leaves them.)
        const float keep4 = saturate(2.0 - pixel / 1.0); // (each octave kept while its cell is over 2 pixels or so)
        const float keep1 = saturate(2.0 - pixel / 0.25);
        const float keep05 = saturate(2.0 - pixel / 0.125);
        // (The coarse hollows first: past them, wholly dry or wholly under water, the rest not looked at.)
        const float2 warp = keep4 > 0.0 ? float2(weather_noise(at, 4.0, 51u), weather_noise(at, 4.0, 53u)) - 0.5 : float2(0.0, 0.0);
        const float2 q = at + warp * 1.6 * keep4;
        const float h4 = lerp(0.5, weather_noise(q, 4.0, 7u), keep4) * 0.55 - sunk;
        const float edge = max(pixel * 0.8, 0.004) * (0.3 + 0.7 * keep4) + (1.0 - keep4) * 0.2;
        float h = h4 + 0.225;
        if (h4 + 0.45 > level - edge && h4 < level + edge) {
            h = h4 + lerp(0.5, weather_noise(q, 1.0, 11u), keep1) * 0.3 + lerp(0.5, weather_noise(q, 0.5, 13u), keep05) * 0.15;
        } else {
            h = h4 < level ? h4 : h4 + 0.45; // (beyond reach of the rest: its sign is all that counts)
        }
        const float depth = level - h;
        // (Far off the widened shore tended to half whatever the level: beyond a couple of
        // hundred metres all flat ground was a third puddle, one sheet again. There it is
        // the share of the ground the level really floods, a hundredth to a sixth.)
        const float share = saturate((level + sunk - 0.13) / 0.56);
        // (None on ground that is dry: far off the soft shore is wider than the level lies under a hole's floor.)
        puddle = lerp(share * share, smoothstep(-edge, edge, depth), keep4) * smoothstep(0.985, 0.998, surface_n.y) *
                 smoothstep(0.0, 0.05, lying.x) * open;
        const float rim = smoothstep(-0.04, 0.0, depth) * smoothstep(0.0, 0.05, lying.x) * (1.0 - puddle); // (the soaked ring round it)
        base *= lerp(1.0, 0.75, rim);
        // Clear water over the ground: the ground under it as dark as the
        // soaked ring round it, its surface a mirror (smoothest where
        // deepest), flat whatever the road's grain under it.
        // (At 0.45, on top of the wet ground's own 0.45, the bed kept a fifth
        // of its colour: from straight above, where the mirror gives back a
        // fiftieth of the sky, a puddle was a black hole in the road. Clear
        // water a few centimetres deep hides nothing of its bed.)
        // (Deeper in a hole or a rut, and stirred: murkier.)
        base = lerp(base, base * lerp(k_puddle_bed, 0.45, saturate(sunk)), puddle);
        rough = lerp(rough, lerp(0.05, 0.02, saturate(depth / 0.04)), puddle);
        // Frozen: a pale sheet, clouded in patches, its mirror dulled.
        const float frozen = smoothstep(0.15, 0.6, lying.z) * puddle;
        if (frozen > 0.0) {
            const float cloudy = weather_noise(at, 0.5, 61u);
            base = lerp(base, float3(0.52, 0.6, 0.66), frozen * lerp(0.25, 0.6, cloudy));
            rough = lerp(rough, lerp(0.12, 0.3, cloudy), frozen);
        }
        metal = lerp(metal, 0.0, puddle);
        n = normalize(lerp(n, float3(0.0, 1.0, 0.0), saturate(puddle * 1.2)));
        // Rain on them: the water's rings (where a pixel resolves them; else
        // the rain roughens the mirror a little, as on the water).
        const float rain_here = s.rain * (1.0 - smoothstep(0.15, 0.6, lying.z)) *
                                open_sky_for(s, p, float3(0.0, 1.0, 0.0), true); // (none on ice)
        if (rain_here > 0.0 && puddle > 0.0) {
            float fine;
            const float2 slope = rain_rings(at, rain_here, fmod(s.time, k_rain_cycle), pixel, fine);
            n = normalize(n + float3(-slope.x, 0.0, -slope.y) * puddle);
            rough = lerp(rough, rough + 0.06 * rain_here, (1.0 - fine) * puddle);
        }
    }
    // Snow, on what faces up.
    float snow = 0.0;
    buried = 0.0;
    float packed = 0.0;
    float2 tipped = float2(0.0, 0.0);
    if (lying.y > 0.0) {
        const float lumps = weather_noise(at, 2.0, 23u); // cells that divide k_weather_wrap
        // (A hole's walls are too steep for snow to lie on, but it fills the hole: left to their own slope
        // they stayed black specks on a road under deep snow, seen shallowly, where only they show.)
        buried = any(shape.settled != 0.0) ? saturate(saturate(lying.y * 1.4 - lumps * 0.4) * k_snow_deep / max(shape.deep, 0.1)) : 0.0;
        const float level_up = lerp(up, shape.settled.y, buried);
        const float facing = smoothstep(0.3, 0.7, level_up + (lumps - 0.5) * 0.2) * open;
        if (facing > 0.0) {
            // (What is buried lies level: its own bumps hold no snow off.)
            const float tilt = saturate(1.0 - dot(n, surface_n)) * (1.0 - buried);
            // (A driven road: wheels and ploughs even its snow out, and patches would break its tracks into blots.)
            snow = snow_lies(at, lying.y, tilt, (moves || shape.driven > 0.0) ? 4.0 : pixel) * facing;
        }
        // (A little bluer than grey: under a low warm sun it read cream.)
        float3 white = float3(0.88, 0.91, 0.97);
        float white_rough = 0.7;
        float bare = 0.0;
        [branch] if (shape.driven > 0.0 && snow > 0.0) {
            const SnowTracks t = snow_tracks(shape, saturate(lying.y));
            packed = t.packed;
            tipped = t.tipped * snow;
            bare = t.bare;
            // Under a light fall the wheels wear through to the road, wet from the thaw under them (as
            // dark as rain makes it, once), and throw the rest aside as brown slush.
            const float thin = 1.0 - saturate(lying.y);
            const float thawed = t.bare * snow;
            wet_surface(thawed * (1.0 - wet_film(max(wet_already, lying.x))), base, rough, metal);
            snow = lerp(snow, max(snow, 0.6 * facing * smoothstep(0.0, 0.25, snow)), packed * thin) * (1.0 - t.bare);
            white = lerp(white, lerp(float3(0.70, 0.735, 0.80), float3(0.36, 0.335, 0.30), 0.9 * thin), packed);
            white_rough = lerp(0.7, 0.45, packed);
        }
        // (What stands out of it is dusted.)
        base = lerp(lerp(base, float3(0.88, 0.91, 0.97), 0.12 * saturate(lying.y * 3.0) * facing * (1.0 - bare)), white, snow);
        rough = lerp(rough, white_rough, snow);
    }
    covered = max(puddle, snow);
    film *= 1.0 - snow;
    // Snow blown off the ground in a gale: pale streaks a few metres long
    // snaking over it along the wind (two layers sliding downwind, each
    // faded out as it starts again, so they never jump).
    // (Dust and sand the same, on ground that faces up and is not wet.)
    const float sand = moves ? 0.0 : s.dust_blown * smoothstep(0.6, 0.9, up) * open * (1.0 - snow) * (1.0 - puddle) * (1.0 - wet_film(lying.x));
    if (s.blown * snow + sand > 0.0) {
        const float wind = length(s.wind);
        if (wind > 0.1) {
            const float2 along = s.wind / wind;
            // (The camera's place along and across the wind from the CPU, in doubles, wrapped where
            // the streaks' cells repeat whole: turning the 4096 m wrapped place made them jump.)
            const float2 q = s.drift_place + float2(dot(p.xz, along), dot(p.xz, float2(-along.y, along.x)));
            // (Where a pixel is too wide for the fine threads they are their mean, and farther off so is the
            // whole pattern: 0.17.)
            float drift = 0.17;
            [branch] if (pixel < 0.6) {
                const float fine = 1.0 - smoothstep(0.06, 0.25, pixel);
                const float least = 0.467 + 0.033 * fine; // (the same share of the ground without the threads)
                float blown = 0.0;
                [unroll] for (int layer = 0; layer < 2; ++layer) {
                    uint fresh;
                    const float phase = drift_phase(s.time, layer, fresh);
                    const float weight = 1.0 - abs(2.0 * phase - 1.0);
                    // (Their slide capped: at gale speeds past it they strobed, half a cell a frame.)
                    const float slide = min(wind, 30.0) * 0.7 * phase * k_drift_cycle;
                    const float2 moved = float2(q.x - slide, q.y);
                    // (Bent aside, or they ran as straight rays to the point the wind blows to. The bends
                    // creep at a tenth of the speed and the sand runs along them: carried with it, they swept
                    // the fine threads across a pixel, and those strobed. Every scale is a whole number
                    // of tenths: drift_place's wrap needs it.)
                    const float bend = weather_noise(float2((q.x - 0.1 * slide) * 0.3, q.y * 0.2), 1.0, 61u + uint(layer) + fresh);
                    const float side = q.y + (bend - 0.5) * 1.6; // (well under half a right angle off the wind: at 2.4 they folded like wood grain)
                    const float gust = weather_noise(float2(moved.x * 0.1, moved.y * 0.2), 1.0, 63u + uint(layer) + fresh);
                    float n = 0.25 + weather_noise(float2(moved.x * 0.2, side * 2.5), 1.0, 31u + uint(layer) + fresh) * 0.5;
                    [branch] if (fine > 0.0) {
                        n += (weather_noise(float2(moved.x * 0.4, side * 8.0), 1.0, 41u + uint(layer) + fresh) - 0.5) * 0.5 * fine;
                    }
                    // (In gusts: some patches run thick, some nearly clear.)
                    blown += weight * smoothstep(least, least + 0.32, n) * (0.4 + 1.1 * smoothstep(0.25, 0.7, gust));
                }
                drift = lerp(saturate(blown), drift, smoothstep(0.2, 0.6, pixel));
            }
            const float amount = drift * s.blown * snow * (1.0 - 0.5 * packed);
            base = lerp(base, float3(0.97, 0.98, 1.0), amount * 0.7);
            rough = lerp(rough, 0.95, amount);
            // (What lay on metal hides it.)
            // (And a film of it over everything open that faces up: the grass stayed green in a sandstorm.)
            const float streak = lerp(drift, 1.0, 0.45) * sand;
            base = lerp(base, s.dust_color, streak * 0.6);
            rough = lerp(rough, 0.95, streak);
            metal = lerp(metal, 0.0, streak * 0.6);
        }
    }
    metal = lerp(metal, 0.0, snow);
    buried *= snow;
    // (Not where water stands: that is level already, and `settled` has the grain it lies over.)
    n = safe_normalize(lerp(n, shape.settled, buried * (1.0 - puddle)), float3(0.0, 1.0, 0.0));
    n = normalize(lerp(n, float3(0.0, 1.0, 0.0), snow * 0.5) + float3(tipped.x, 0.0, tipped.y));
}

// Rain or snow falling in front of what a pixel shows `distance` metres
// away along `dir`: drops on cylinders round the camera (1.5 to 24 m out),
// each a cell's worth of falling streaks or flakes from a hash, moving
// with the time and the wind. None where it is sheltered (the cover map).
// Each cylinder's cells are one size (about 18 pixels at its radius), a
// whole number round it (no seam) and a whole number fallen every 64 s,
// with the hash repeating to match: the time wraps without a jump, and the
// numbers stay small. The wind leans the drops.
static const float k_fall_cycle = 64.0; // seconds
static const float k_drop_dark = 0.5;   // a raindrop against something brighter: this share of it
static const float k_drop_plain = 3.0;  // and how much plainer it is drawn there
static const float k_flake_dark = 0.62; // a flake against a brighter sky (on the PC 0.55 read as soot, 0.7 as too faint)
static const float k_drop_wide = 1.5;   // a raindrop's streak that much wider where dark (thin, hard to see at full size)
static const float k_flake_near_angle = 0.006; // radians: an overhead flake of a wider radius than this thins (out of focus)
static const float k_flake_plain = 3.0; // and how much plainer it is drawn there
// The flat length of a view direction from which the upright cylinders ease out and to
// which the level sheets do (30 and 15 degrees off the vertical).
static const float k_fall_steep_from = 0.25;
static const float k_fall_steep_to = 0.5;
// Looking down, from 30 and 49 degrees: the nearest cylinder (1.5 m out) is under the ground
// at the feet until about 41, and a ring of ground there had no rain over it.
static const float k_fall_steep_down_from = 0.5;
static const float k_fall_steep_down_to = 0.75;

// What falls in front of a pixel, laid over what it shows: the colour with
// the drops' light from the sky (and each drop's own share of what is behind
// it), and the share of the sun's light and the lamps' still to come, which
// only the caller can shadow and find (under_sky_lit; under_sky: unshadowed, no lamps).
struct Falling {
    float3 color;  // with the sky's light on the drops
    float3 sun;    // the sun's light on them, seen (the caller's sun shadow at `at` over it)
    float lamp;    // how much of what the lamps light at `at` the drops show (their albedo, over their coverage)
    float3 at;     // camera-relative: where the drops seen are (for the shadow and the lamps), times `seen`
    float seen;    // how much of the pixel the drops cover
};

// How what falls is drawn over `behind` (the view's colour before any drops; taken once a
// pixel, so drops over each other and each drop's own shade all go the same way).
// By day a drop against something about as bright as its own light (the sky, a wet road
// shining) is seen dark: a raindrop shows the sky bent through it and, round its rim, the
// darker world under it; a flake against the sky is a grey speck. At its own light there it
// could not be told from the sky at all (a PC look: no rain to be seen from 45 degrees up at
// noon). Against anything darker it is light, as it was; against anything far brighter (a
// sunlit wall, the sun's glare, a lamp) too: its own light is dark enough there, and half of
// that at three times the cover was black scratches. The change is quick (rain: 0.7 to 0.82 of
// its own light), so it is seldom drawn at the brightness behind it. A flake looking down is
// never darker than the ground behind it (dark specks on fresh snow, in a PC look). Not at
// night (the moon's either): lamp-lit walls keep their light streaks.
struct DropLook {
    float against; // 0: drawn in its own light, 1: dark against what is behind it
    float plain;   // how much plainer it is drawn
    float3 dark;   // its colour where dark
    float lift;    // its own light raised by this (a flake over brighter ground)
};

DropLook drop_look(Sky s, float3 behind, float3 own, bool flakes, float up) {
    const float3 w = float3(0.2126, 0.7152, 0.0722);
    const float ratio = dot(behind, w) / max(dot(own, w), 1e-5);
    const float day = smoothstep(0.0, 0.3, saturate(s.sun_direction.y * 2.0 + 0.2)) * (1.0 - sky_night(s));
    const float not_far_brighter = 1.0 - smoothstep(1.5, 3.0, ratio);
    DropLook look;
    // (A flake seen from under shows its shaded side, the sky's light on its top: dark against
    // any sky more than half as bright as the light on it. With rain's limits a snow sky,
    // about as bright as the flakes, left them neither light nor dark: an empty sky on a PC.)
    look.against = (flakes ? smoothstep(0.45, 0.6, ratio) * smoothstep(0.0, 0.2, up) : smoothstep(0.7, 0.82, ratio)) * not_far_brighter * day;
    // (Plainer too where it is light but what is behind it is nearly as light: a storm's
    // dark base, a pale wall. A PC look: a storm's rain very faint at every pitch.)
    const float near_own = flakes ? 0.0 : smoothstep(0.4, 0.65, ratio) * not_far_brighter * day;
    look.plain = lerp(lerp(1.0, k_drop_plain, near_own), flakes ? k_flake_plain : k_drop_plain, look.against);
    look.dark = behind * (flakes ? k_flake_dark : k_drop_dark);
    look.lift = flakes ? lerp(clamp(ratio, 1.0, 4.0), 1.0, smoothstep(-0.2, 0.0, up)) : 1.0;
    return look;
}

// One kind of what falls (`flakes`: snow, else rain) at `amount` (0 to 1)
// over `f` (see falling_drops).
void falling_kind(Sky s, inout Falling f, float3 behind, float3 dir, float distance, bool flakes, float amount) {
    const float flat = length(dir.xz);
    const float2 dh = flat > 1e-4 ? dir.xz / flat : float2(0.0, -1.0);
    const float turn = atan2(dh.x, -dh.y) * (0.5 / k_pi_sky) + 0.5; // 0 to 1 round the camera
    const float2 tangent = float2(-dh.y, dh.x);
    const float wind = length(s.wind);
    // In a gale each flake smears into a short streak along its path (a
    // blizzard's look), and the flakes are finer (dry, broken by the wind).
    // Only the flake's shape changes with the wind: the cells and the fall
    // stay as they are, so a changing wind never shifts them.
    const float gale = flakes ? saturate((wind - 6.0) / 12.0) : 0.0;
    const float speed = flakes ? 1.2 : 8.0; // metres a second down
    const float across_wind = wind > 1e-4 ? dot(s.wind / wind, tangent) : 0.0; // -1 to 1 along the cylinder
    const float cycle = fmod(s.time, k_fall_cycle);
    // Their light, as the drops scatter it: snow white and matte, lit from
    // all round, a little brighter towards the sun (ice scatters forwards);
    // rain clear, showing a dim share of the sky and glinting towards the
    // sun (a water drop scatters almost all of it forwards: backlit rain shines).
    const float mu = dot(dir, s.sun_direction);
    const float sun_up = saturate(s.sun_direction.y * 2.0 + 0.2);
    // (A flake's glow towards the sun kept under 2.5 times its light from the side: more, the
    // near flakes under a part blue sky were glowing white discs on a PC.)
    const float sun_scatter = flakes ? 0.28 * (0.5 + 0.5 * min(hg_phase(mu, 0.45) * 4.0 * k_pi_sky, 2.5))
                                     : 0.04 + 0.025 * min(hg_phase(mu, 0.85) * 4.0 * k_pi_sky, 60.0);
    const float3 sky = sky_light_of(s);
    // (A raindrop shows the whole sky above it bent through it, near the sky's own
    // brightness: faint against the sky, light against walls and trees, as rain
    // looks by day. Snow lit by the sky above and its own white ground below.)
    float3 from_sky = sky * (flakes ? 0.85 : 0.9);
    // (Flakes scatter light from every side at once and read white: much of
    // the sky's tint taken out; a PC look showed them tan under a hazy sky.)
    if (flakes) {
        from_sky = lerp(from_sky, dot(from_sky, float3(0.2126, 0.7152, 0.0722)).xxx, 0.6);
    }
    const float albedo = flakes ? 0.85 : 0.12; // (of the lamps' light: what the caller adds)
    const DropLook look = drop_look(s, behind, from_sky * (flakes ? 0.875 : 0.85), flakes, dir.y); // (a middling drop's shade)
    // (A flake seen dark from under shows its shaded side: under cloud, none of the sun's
    // light on its top. With it, added over the dark, a flake under a thin deck came out at
    // the sky's own brightness: three PC looks at an empty snow sky. In the open sun it keeps
    // it all: a flake in sunlight against a blue sky is white.)
    const float sun_lost = flakes ? look.against : 0.0;
    // (How much of the view is the level sheets' below: steeply up or down.)
    const float steep = dir.y >= 0.0 ? 1.0 - smoothstep(k_fall_steep_from, k_fall_steep_to, flat)
                                     : 1.0 - smoothstep(k_fall_steep_down_from, k_fall_steep_down_to, flat);
    // Far to near, so nearer drops are over farther ones.
    [unroll] for (int k = 4; k >= 0; --k) {
        const float radius = 1.5 * exp2(float(k));
        const float t = radius / max(flat, 0.3);
        if (t >= distance || t > 80.0 || steep >= 1.0) {
            continue;
        }
        const float3 p = dir * t;
        const float open = saturate(open_sky_for(s, p, float3(0.0, 1.0, 0.0), true) * 2.0 - 0.5);
        if (open <= 0.0) {
            continue;
        }
        const float px = radius * s.pixel_angle; // metres a pixel spans at this radius
        // Cells: a whole number round the cylinder; tall for streaks. The
        // nearest two cylinders' wider, so their big flakes (several pixels
        // across) fit inside their cells.
        // (Snow's farther cells smaller: more, fainter flakes; a PC look at 18 showed a
        // noon snowfall as a few specks.)
        const float cell_px = k <= 1 ? 30.0 : (flakes ? 12.0 : 18.0);
        const float around = max(floor(2.0 * k_pi_sky * radius / max(px * cell_px, 0.05)), 8.0);
        const float cell_u = 2.0 * k_pi_sky * radius / around;
        const float cell_v = cell_u * (flakes ? 1.0 : 4.0);
        // The fall rounded to whole cells a cycle. The wind leans the drops
        // (a slant with height) rather than carrying them round: a carry
        // would differ by view direction and split the cells column by column.
        const float fall_cells = max(round(speed * k_fall_cycle / cell_v), 1.0);
        const float fall = fall_cells * cell_v / k_fall_cycle;
        // Metres along for each metre down. The lean turns with the view
        // (a cosine of it), so its size and the height it shears are both
        // bounded (1.5, half the radius): the cells never fold across the
        // columns (their step per column stays above a quarter). The slant
        // is the world's: its heights taken from one that follows the
        // camera's slowly (fall_lift), so a jump moves the eye through it,
        // each drop keeping its place, where measured from the eye the drops
        // at its height slid sideways and the slant bent round them.
        const float lean = across_wind * min(wind * 0.8 / fall, 1.5);
        // (The lift kept within a third of the radius: a climb's lag never takes the band of
        // slant off the eye, near rain falling straight while the far leans.)
        const float lifted = clamp(s.fall_lift, -0.3 * radius, 0.3 * radius);
        const float sheared = 0.5 * radius * tanh((p.y + lifted) / (0.5 * radius));
        // Where this point was in the falling frame (cells), the height
        // taken within the hash's vertical period.
        const float period_v = fall_cells * cell_v;
        const float height = fmod(fmod(s.cam_alt, period_v) + period_v, period_v) + p.y;
        const float2 g = float2((turn * 2.0 * k_pi_sky * radius + lean * sheared) / cell_u,
                                (height + fall * cycle) / cell_v);
        const float2 gi = floor(g);
        const int2 cell = int2(gi);
        const int2 periods = int2(int(around), int(fall_cells));
        // (Rain and snow hash apart: in sleet both fall, neither on the other's cells.)
        const uint salt = flakes ? 0x5EEDu : 0x4A1Du;
        float alpha = 0.0;
        float shade = 0.0; // the drop's own brightness (each a little different)
        float most = 1.0e3; // a flake is never drawn plainer than at its full size
        if (flakes) {
            // A streak reaches at most 0.45 of a cell past its own, so in a
            // gale the row on the pixel's nearer side is looked at as well
            // (else streaks near a cell's edge are cut off flat).
            const int rows = gale > 0.0 ? 2 : 1;
            for (int j = 0; j < rows; ++j) {
                const int2 at_cell = cell + int2(0, j == 0 ? 0 : (g.y - gi.y < 0.5 ? -1 : 1));
                const uint2 wrapped = uint2(((at_cell % periods) + periods) % periods);
                const uint3 key = uint3(wrapped.x | (uint(k) << 20), wrapped.y, salt);
                if (weather_unit(key) > amount * 0.9) {
                    continue; // no flake in this cell
                }
                const float u_size = weather_unit(key + uint3(0u, 0u, 4u));
                const float u_look = weather_unit(key + uint3(0u, 0u, 5u));
                // Its size in metres: most 1.5 to 3 mm in radius, a few up
                // to 7 (clumps of flakes), finer in a gale. Drawn at least about a
                // pixel across with as much less opacity as it is smaller,
                // so the far ones are faint specks, the near ones soft flakes.
                // (Bigger looking up, towards the clumps the level sheets overhead show: their
                // count fell off plainly from 60 to 45 degrees up on a PC.)
                const float r = lerp(0.0015, 0.007, u_size * u_size * u_size) * lerp(1.0, 0.6, gale) * (1.0 + 0.7 * saturate(dir.y * 2.0));
                const float soft = 0.6 * px; // (an edge about a pixel wide: no hard dots, no crawl)
                const float drawn = max(r, 0.5 * px) + soft;
                // (A far flake fainter as it is smaller than the pixel it is drawn over. By
                // its width, not its area: each cell stands for the many flakes the cylinder
                // between it and the next leaves out; by area a noon snowfall all but vanished.)
                const float faint = max(saturate(r / drawn), 0.12);
                // Kept whole inside its cell as it flutters (the cells are a few times the biggest).
                const float margin = min(drawn / min(cell_u, cell_v), 0.45);
                const float sway = min(0.15 * (1.0 - gale), 0.45 - margin);
                float2 centre = float2(margin + sway, margin) +
                                float2(weather_unit(key + uint3(0u, 0u, 1u)) * (1.0 - 2.0 * (margin + sway)),
                                       weather_unit(key + uint3(0u, 0u, 2u)) * (1.0 - 2.0 * margin));
                // A flake flutters side to side as it falls (less as the gale drives it)...
                const float wobble = weather_unit(key + uint3(0u, 0u, 3u));
                centre.x += sin(cycle * (2.0 * k_pi_sky / k_fall_cycle) * (4.0 + floor(wobble * 4.0)) + wobble * 6.28) * sway;
                const float2 d0 = (g - float2(at_cell) - centre) * float2(cell_u, cell_v); // metres from its centre
                // ...and tumbles: flattened, each its own way, turning a whole
                // number of times a cycle (the time wraps without a jump).
                const float spin = (u_look * 6.28) + cycle * (2.0 * k_pi_sky / k_fall_cycle) * (floor(u_look * 13.0) - 6.0);
                const float2 cs = float2(cos(spin), sin(spin));
                const float flatten = lerp(0.6, 1.0, frac(u_look * 7.31));
                // (In the sheared cells the path is straight down: a gale's streak is stretched along y.)
                const float stretch = min(1.0 + 3.0 * gale, 0.45 * cell_v / drawn);
                // (A gale's streak eased in over its flattened tumbling shape: the two ellipses' matrices
                // blended (reach squared, each way), never the pixel's place in the two shapes. Those
                // places point opposite ways for a flake turned half round and cancel out: in a middling
                // wind such flakes were slabs seven times their size, cut off square at their cells' edges.)
                const float2 thin = float2(1.0, flatten * flatten);
                const float reach_x = lerp(dot(cs * cs, thin), 1.0, gale);
                const float reach_y = lerp(dot(cs * cs, thin.yx), stretch * stretch, gale);
                const float reach_xy = lerp(cs.x * cs.y * (1.0 - thin.y), 0.0, gale);
                const float x2 = (reach_y * d0.x * d0.x - 2.0 * reach_xy * d0.x * d0.y + reach_x * d0.y * d0.y) /
                                 (reach_x * reach_y - reach_xy * reach_xy);
                const float body = saturate(1.0 - x2 / (drawn * drawn));
                const float a = (0.9 - 0.3 * gale) * faint * body * body;
                if (a > alpha) {
                    alpha = a;
                    shade = lerp(0.75, 1.0, frac(u_size * 13.7));
                    most = 1.0 / faint;
                }
            }
        } else {
            // A streak along its motion, as far as a drop falls in about a
            // sixtieth of a second (12 to 16 cm): straight down in the
            // sheared cells, so it follows the drops' lean; as wide as the
            // drop (0.5 to 2 mm), drawn at least most of a pixel wide and as
            // much fainter as it is thinner; tapered at its ends. A streak
            // reaches past its own cell (near the camera a cell is far
            // shorter than it): the rows it can reach from are looked at too.
            // (Where a cell is twice the streak's half length or more, only the nearer neighbour.)
            const float half_len = 0.08;
            const int reach = min(int(ceil(half_len / cell_v)), 3);
            const bool one_side = cell_v >= 2.0 * half_len;
            const int nearer = g.y - gi.y < 0.5 ? -1 : 1;
            for (int j = -reach; j <= reach; ++j) {
                if (one_side && j != 0 && j != nearer) {
                    continue;
                }
                const int2 at_cell = cell + int2(0, j);
                const uint2 wrapped = uint2(((at_cell % periods) + periods) % periods);
                const uint3 key = uint3(wrapped.x | (uint(k) << 20), wrapped.y, salt);
                if (weather_unit(key) > amount * 0.9) {
                    continue; // no drop in this cell
                }
                const float u_size = weather_unit(key + uint3(0u, 0u, 4u));
                const float width = lerp(0.00025, 0.001, u_size * u_size); // half its width (m)
                // (Drawn at least a pixel and a half across: thinner, a noon rain was all
                // but lost on the PC.)
                const float drawn = (max(width, 0.7 * px) + 0.5 * px) * lerp(1.0, k_drop_wide, look.against);
                const float faint = max(saturate(width / drawn), 0.2); // (a thin far streak: faint, not grey hatching)
                const float len = half_len * lerp(0.8, 1.1, u_size); // (bigger drops fall faster)
                const float2 centre = float2(weather_unit(key + uint3(0u, 0u, 1u)), weather_unit(key + uint3(0u, 0u, 2u)));
                const float2 d = (g - float2(at_cell) - centre) * float2(cell_u, cell_v); // metres from the drop's centre
                const float across = saturate(1.0 - abs(d.x) / drawn);
                const float along = saturate(1.0 - abs(d.y) / len);
                // (0.25 and then 0.55 at most read as no rain at all at noon on the PC.)
                const float a = 0.75 * faint * across * across * sqrt(along);
                if (a > alpha) {
                    alpha = a;
                    shade = lerp(0.7, 1.0, frac(u_size * 13.7));
                }
            }
        }
        // Looking steeply up or down the cylinders close up round the view's middle (their
        // cells crowd into a starburst there, and a flake on an upright wall seen from under it
        // is squashed): eased out from 30 to 15 degrees off the vertical, where the level
        // sheets below take over.
        alpha *= open * (1.0 - steep);
        if (alpha <= 1.0 / 512.0) {
            continue;
        }
        const float in_sun = cloud_shadow(s, p);
        const float3 sun_on = s.sun_light * (sun_scatter * sun_up * in_sun * (1.0 - sun_lost * (1.0 - in_sun)) * shade);
        f.color = lerp(f.color, lerp(from_sky * (shade * look.lift), look.dark, look.against), min(alpha * min(look.plain, most), 1.0));
        f.sun = lerp(f.sun, sun_on, alpha);
        f.lamp = lerp(f.lamp, albedo * shade, alpha);
        // (The drops' place, weighted as they are seen: the lamps and the shadow taken there.)
        f.at = lerp(f.at, p, alpha);
        f.seen = lerp(f.seen, 1.0, alpha);
    }
    // Looking steeply up or down: level sheets of drops falling past the camera, four at a time
    // down a span over it (or under it, looking down), each new on every pass. The upright
    // cylinders have nothing to show there: the sky straight up was empty of rain and snow in
    // a ring of squashed flakes, and the ground at the feet lay in a round patch no rain fell on.
    // A sheet coming down at the eye spreads as it nears, as real drops do seen from under.
    if (steep <= 0.0) {
        return;
    }
    // (A whole number of spans fallen every cycle, as the cylinders' cells.)
    // (Looking down, a short span of small cells: the ground is a couple of metres off.)
    const bool up = dir.y >= 0.0;
    // (Snow looking up: a short span, its flakes near enough to be seen as flakes, several
    // pixels across; down 12.8 m they were specks under a pixel, lost against the sky on a PC.)
    const float span = up ? (flakes ? 3.2 : 12.8) : 2.0;
    const float laps = max(round(speed * k_fall_cycle / span), 1.0);
    // (Cells about as many pixels across, half way down the span, as the cylinders': set in
    // metres alone a snowfall straight up was a quarter as thick as round it, less at 4K.)
    const float cell_m = clamp(s.pixel_angle * (flakes ? 12.0 : 40.0) * (up ? (flakes ? 2.8 : 7.0) : 2.0), flakes ? 0.03 : 0.08, flakes ? 0.2 : 0.3);
    // The share of the span seen (the ground, or a ceiling, cuts it short), the sheets' fade at its
    // two ends, and what evens them: the four sheets' fades summed are scaled to their mean over a
    // pass, so as much is drawn at every moment. With sheets cut off whole at the ground and the
    // sum left as it fell, what was seen at the feet came and went by a third: a blizzard's flakes
    // in pulses.
    const float reach = saturate((distance * max(abs(dir.y), 0.5) - (up ? 0.4 : 0.3)) / span);
    if (reach <= 0.02) {
        return;
    }
    const float ramp = min(0.12, 0.5 * reach);
    float faded = 0.0;
    [unroll] for (int j = 0; j < 4; ++j) {
        const float a = frac(float(j) * 0.25 + cycle * laps / k_fall_cycle + s.place_y / span);
        const float e = up ? 1.0 - a : a;
        faded += smoothstep(0.0, ramp, e) * smoothstep(reach, reach - ramp, e);
    }
    const float even = min(4.0 * (reach - ramp) / max(faded, 0.25), 2.0);
    [unroll] for (int k = 0; k < 4; ++k) {
        // (The sheets stand in the world, not on the eye: the camera's height is in the fall
        // (wrapped at a whole number of every span) and its place in the cells, so a walk or a
        // jump moves the eye among the drops. Near and several pixels across, snow overhead
        // carried along with the camera would show.)
        const float fallen = float(k) * 0.25 + cycle * laps / k_fall_cycle + s.place_y / span;
        const float lap = floor(fallen);
        const float along = fallen - lap; // 0 at the span's top to 1 at its foot
        const float h = (up ? 0.4 : 0.3) + span * (up ? 1.0 - along : along); // metres over (under) the eye
        const float t = h / max(abs(dir.y), 0.5);
        if (t >= distance) {
            continue;
        }
        const float3 p = dir * t;
        const float open = saturate(open_sky_for(s, p, float3(0.0, 1.0, 0.0), true) * 2.0 - 0.5);
        if (open <= 0.0) {
            continue;
        }
        const float px = t * s.pixel_angle;
        // (Not , as the cylinders' are not: a carry by the time fallen slid
        // every sheet its own way as the wind rose.)
        const float2 g = (p.xz + s.place) / cell_m;
        const float2 gi = floor(g);
        const int2 cell = int2(gi);
        const uint salt = flakes ? 0x5EEDu : 0x4A1Du;
        const uint pass = uint(lap) % uint(laps);
        const uint3 key = uint3((uint(cell.x) & 0xFFFFu) | (uint(k) << 16) | (pass << 20), (uint(cell.y) & 0xFFFFu) | 0x80000000u, salt);
        if (weather_unit(key) > amount * 0.9) {
            continue; // none in this cell
        }
        const float u_size = weather_unit(key + uint3(0u, 0u, 4u));
        float alpha;
        float shade;
        float most = 1.0e3;
        if (flakes) {
            // (Seen from under, the clumps that are seen at all: 2.5 to 9 mm. At the sizes round
            // the view, 1.5 to 3 mm mostly, a snow sky overhead was a few pixel specks on a PC.)
            const float r = (up ? lerp(0.0025, 0.009, u_size * u_size) : lerp(0.0015, 0.007, u_size * u_size * u_size)) * lerp(1.0, 0.6, gale);
            const float drawn = min(max(r, 0.5 * px) + 0.6 * px, 0.45 * cell_m); // (whole in its cell)
            const float faint = max(saturate(r / drawn), 0.12);
            // (In a gale smeared along the wind, as the cylinders' flakes are along their fall.)
            // (At most 0.3 of its cell long, as a drop's streak: longer, every smear sat at its
            // cell's middle, and a blizzard overhead or at the feet was a lattice of dashes.)
            const float stretch = min(1.0 + 3.0 * gale, max(0.3 * cell_m / drawn, 1.0));
            const float2 downwind = wind > 1e-4 ? s.wind / wind : float2(1.0, 0.0);
            // (Each way of the cell its own margin, the smear's reach that way: one margin for
            // both, the long one, also pinned the flakes across the wind, in columns.)
            const float2 smear = drawn * sqrt((stretch * stretch - 1.0) * downwind * downwind + 1.0);
            const float2 margin = min(smear / cell_m, 0.45);
            const float2 centre = margin + float2(weather_unit(key + uint3(0u, 0u, 1u)), weather_unit(key + uint3(0u, 0u, 2u))) * (1.0 - 2.0 * margin);
            const float2 d0 = (g - gi - centre) * cell_m;
            const float2 d = float2(dot(d0, downwind) / stretch, dot(d0, float2(-downwind.y, downwind.x)));
            const float body = saturate(1.0 - dot(d, d) / (drawn * drawn));
            alpha = (0.9 - 0.3 * gale) * faint * body * body;
            // (A big clump close over the eye is out of focus: past two thirds of a degree
            // across it thins, by its area. Plain, it was a soft dark disc on the sky, dirt on a lens.)
            if (up) {
                const float small = saturate(k_flake_near_angle * t / r);
                alpha *= small * small;
            }
            shade = lerp(0.75, 1.0, frac(u_size * 13.7));
            most = 1.0 / faint;
        } else {
            // (A drop's streak is along its fall: from under it, a short one out from the
            // view's middle, as long as its 16 cm shows from there.)
            const float width = lerp(0.00025, 0.001, u_size * u_size);
            const float drawn = min((max(width, 0.7 * px) + 0.5 * px) * lerp(1.0, k_drop_wide, look.against), 0.45 * cell_m);
            const float faint = max(saturate(width / drawn), 0.2);
            // (As far as it falls in the tenth of a second the eye holds a streak, and never a dot:
            // short dashes read as dust on the lens looking up, and at the feet, a quarter as long
            // there once, the ground under the eye read as a dry circle no rain fell on.
            // At most 0.3 of its cell, up and down: longer, every streak sat at its cell's middle, a
            // lattice, and at the feet the streaks of cells in a row joined end to end in kinked lines.)
            // (Its length and its way, out from the view's middle, from where the drop itself lies, one
            // for the whole streak: by each pixel's own a long streak near the middle was bowed.)
            const float2 unit = float2(weather_unit(key + uint3(0u, 0u, 1u)), weather_unit(key + uint3(0u, 0u, 2u)));
            const float2 drop_at = (gi + unit) * cell_m - s.place;
            const float drop_far = length(drop_at);
            const float2 out_drop = drop_far > 1e-4 ? drop_at / drop_far : float2(1.0, 0.0);
            const float len = min(max(0.3 * min(drop_far / h, 2.0), 4.0 * drawn) + drawn, 0.3 * cell_m);
            // (Each way of the cell its own margin, as the flakes': the streak's reach that way.)
            const float2 margin = min((len * abs(out_drop) + drawn * abs(out_drop.yx)) / cell_m, 0.45);
            const float2 centre = margin + unit * (1.0 - 2.0 * margin);
            const float2 d = (g - gi - centre) * cell_m;
            const float run = dot(d, out_drop);
            const float side = dot(d, float2(-out_drop.y, out_drop.x));
            const float across = saturate(1.0 - abs(side) / drawn);
            alpha = 0.75 * faint * across * across * sqrt(saturate(1.0 - abs(run) / len));
            shade = lerp(0.7, 1.0, frac(u_size * 13.7));
        }
        // (Faded in at the span's one end and out at its other, or where the ground (a ceiling)
        // cuts the span short: none pops; and evened over the four sheets, see `even`.)
        const float from_eye = up ? 1.0 - along : along;
        alpha = min(alpha * open * steep * even * smoothstep(0.0, ramp, from_eye) * smoothstep(reach, reach - ramp, from_eye), 1.0);
        if (alpha <= 1.0 / 512.0) {
            continue;
        }
        const float in_sun = cloud_shadow(s, p);
        const float3 sun_on = s.sun_light * (sun_scatter * sun_up * in_sun * (1.0 - sun_lost * (1.0 - in_sun)) * shade);
        f.color = lerp(f.color, lerp(from_sky * (shade * look.lift), look.dark, look.against), min(alpha * min(look.plain, most), 1.0));
        f.sun = lerp(f.sun, sun_on, alpha);
        f.lamp = lerp(f.lamp, albedo * shade, alpha);
        f.at = lerp(f.at, p, alpha);
        f.seen = lerp(f.seen, 1.0, alpha);
    }
}

// Sand streaming through the air in a sandstorm, between the camera and what it sees `distance`
// away along `dir`. Seen from inside, a real one is not an even brown fog: sheets and streamers
// of thicker sand race past on the wind, the nearest fastest, things a few metres off dimming
// and showing again as they pass. Four upright shells round the camera (3 to 47 m out), on each
// a noise of streamers some 10 m long and 1.5 m deep lying along the wind, placed in the world
// (the camera's place along and across the wind from the CPU, as blown snow's on the ground)
// and sliding downwind in two layers that fade as they start again. A streamer is more of the
// same dust: it takes what is behind it towards the dust's own colour there, and is a little
// lighter or darker than the murk about it, so it shows against the dust itself too. None under
// a roof. (Nothing is kept from frame to frame: it is all a function of the place and the time.)
// (Rows of streamers a metre of height, by shell: with the finer ones' 2.5 times, 81920 m is whole cells of the noise.)
static const float k_veil_rows[4] = {0.7, 0.5, 0.4, 0.3};
float3 sand_veils(Sky s, float3 color, float3 dir, float distance) {
    const float wind = length(s.wind);
    // (Bit 3: sand in the air is drawn. Not in a mirror's view, which the frame's veils are over already.)
    if ((s.weather_flags & 8u) == 0u || s.dust_blown <= 0.0 || wind <= 0.1 || s.fog_density <= 0.0) {
        return color;
    }
    const float2 along = s.wind / wind;
    const float flat = max(length(dir.xz), 0.3);
    const float3 dust = fog_color(s, dir, 1.0);
    // (81920 m: a whole number of the noise's 4096 cells at every shell's scales, so no jump as it wraps.)
    const float height = fmod(s.cam_alt, 81920.0);
    // (Their slide capped as the ground's streaks': past it they strobed.)
    const float slide = min(wind, 30.0) * 0.7 * k_drift_cycle;
    [unroll] for (int k = 3; k >= 0; --k) {
        const float radius = 3.0 * pow(2.5, float(k));
        const float t = radius / flat;
        if (t >= distance) {
            continue;
        }
        const float3 p = dir * t;
        const float open = saturate(open_sky_for(s, p, float3(0.0, 1.0, 0.0), true) * 2.0 - 0.5);
        if (open <= 0.0) {
            continue;
        }
        const float2 q = s.drift_place + float2(dot(p.xz, along), dot(p.xz, float2(-along.y, along.x)));
        // (Farther shells' streamers larger: each some tens of pixels deep, none a shimmer of specks.)
        const float size = 1.0 + 0.5 * float(k);
        const float rows = frac((height + p.y) * k_veil_rows[k] / 4096.0) * 4096.0;
        const float fine_rows = frac((height + p.y) * k_veil_rows[k] * 2.5 / 4096.0) * 4096.0;
        float veil = 0.0;
        [unroll] for (int layer = 0; layer < 2; ++layer) {
            uint fresh;
            const float phase = drift_phase(s.time, layer, fresh);
            const float weight = 1.0 - abs(2.0 * phase - 1.0);
            const float x = q.x - slide * phase;
            const uint seed = 131u + uint(layer) + 4u * uint(k) + fresh;
            const float n = weather_noise(float2(x * 0.1, rows + q.y * 0.3), 1.0, seed) * 0.65 +
                            weather_noise(float2(x * 0.3, fine_rows + q.y * 0.8), 1.0, seed + 2u) * 0.35;
            veil += weight * smoothstep(0.36, 0.72, n);
        }
        // (As much as the fog before the shell lets through: far shells are in the murk already.)
        // (And coming in over the two thirds of its distance behind it: where a shell cut the
        // ground its edge was a ring drawn round the camera, a PC look.)
        // (And as much as there is of the dust at the shell's height: over the storm, in clear air, none.)
        const float there = exp(-clamp(s.fog_falloff * max(s.cam_alt - s.fog_floor + p.y, 0.0), 0.0, 80.0));
        const float seen = saturate(veil) * s.dust_blown * open * there * fog_plain(s, dir, t) * saturate((distance - t) / (0.66 * t));
        const float3 lit = dust * (0.82 + 0.36 * weather_unit(uint3(uint(k), 7u, 0x5A4Du)));
        color = lerp(color, lit, seen * (0.34 + 0.08 * float(k)));
    }
    return color;
}

// Rain and snow falling between the camera and what it sees `distance`
// away along `dir`: drops on cylinders round the camera (falling_kind),
// lit by the sky, the sun's share and the lamps' left to the caller.
// In sleet both fall, each as much as there is of it (one look switched
// to the other in a frame as the temperature passed half way). None above
// the clouds' base (a camera up a mountain over a deck, or kilometres up).
Falling falling_drops(Sky s, float3 color, float3 dir, float distance) {
    Falling f;
    f.color = color;
    f.sun = float3(0.0, 0.0, 0.0);
    f.lamp = 0.0;
    f.at = float3(0.0, 0.0, 0.0);
    f.seen = 0.0;
    f.color = sand_veils(s, f.color, dir, distance);
    color = f.color;
    if ((s.weather_flags & 1u) == 0u) {
        return f;
    }
    // (Gone only near the layer's top: it falls inside a low deck too, on a village up in it.)
    const float thick = max(s.cloud_top - s.cloud_base, 1.0);
    const float below_clouds = s.cloud_cover > 0.0 ? 1.0 - smoothstep(s.cloud_top - 0.3 * thick, s.cloud_top, s.cam_alt) : 1.0;
    if (s.rain + s.snow <= 0.0 || below_clouds <= 0.0) {
        return f;
    }
    if (s.rain > 0.0) {
        falling_kind(s, f, color, dir, distance, false, s.rain * below_clouds);
    }
    if (s.snow > 0.0) {
        falling_kind(s, f, color, dir, distance, true, s.snow * below_clouds);
    }
    return f;
}

// --- Lightning ---------------------------------------------------------------

static const float k_bolt_radiance = 4000.0; // the channel's brightness at bolt_light 1 (the sun's disc is 2000 x sun_light)
static const float k_bolt_core = 0.5;        // metres: the channel's seen radius (the glare of a few centimetres of plasma)
static const float k_bolt_glow = 40.0;       // metres: the glow round it (its light in the air and the rain) ends this far out
static const float k_bolt_glow_core = 4.0;   // metres: where the glow has fallen to half
static const float k_bolt_glow_light = 0.0003; // the glow's brightness beside the channel, of the channel's own (at 0.0015 a bolt 100 m off had a white halo a fifth of the view wide)
// The bolt's shape, made on the CPU (src/bolt_shape.h): the main channel's 97
// points, then three side channels of 25; a point's w is how bright the segment
// from the one before it is (0: a channel's first). Balls round runs of 7
// points (6 segments): the main channel's sixteen, then four of each side
// channel; after them one ball round it all.
static const uint k_bolt_main = 97u;
static const uint k_bolt_branch = 25u;
static const uint k_bolt_points = 172u;
static const uint k_bolt_main_runs = 16u;
static const uint k_bolt_branch_runs = 4u;
static const uint k_bolt_runs = 28u;
static const uint k_bolt_run = 7u; // points of a run (6 segments)
static const float k_bolt_air = 8000.0; // metres of air its light fades to 1/e over (a far bolt is fainter)

// How bright a segment from `p0` to `p1` is along the unit view ray `dir`
// (from the camera, hidden by what the pixel shows `distance` off): the
// channel a pixel wide at least (fainter by its width there, so a far
// bolt is a thin steady line, never a crawl), and a glow round it that
// ends k_bolt_glow metres out (in metres, not pixels: the same soft band
// at any picture size). `along`: how far along the ray it is.
float bolt_segment(float3 p0, float3 p1, float3 dir, float distance, float pixel_angle, out float along) {
    const float3 u = p1 - p0;
    const float a = dot(u, u);
    const float b = dot(u, dir);
    const float d = dot(u, p0);
    const float e = dot(dir, p0);
    const float denom = a - b * b;
    const float sc = denom > 1e-6 * a ? saturate((b * e - d) / denom) : 0.0;
    const float3 q = p0 + u * sc;
    along = dot(q, dir);
    if (along <= 0.0 || along >= distance) {
        return 0.0;
    }
    const float off = length(q - dir * along);
    const float wide = max(k_bolt_core, 0.75 * pixel_angle * along);
    const float x = off / wide;
    // (Less what it is at three widths, where it ends: no step in the glow there.)
    const float core = x < 3.0 ? (exp(-x * x) - 1.2341e-4) * (k_bolt_core / wide) : 0.0;
    const float out_to = saturate(1.0 - off / k_bolt_glow);
    const float g = off / k_bolt_glow_core;
    return core + k_bolt_glow_light * out_to * out_to / (1.0 + g * g);
}

// --- The rainbow --------------------------------------------------------------

static const float k_rainbow_light = 0.024; // of the sun's light, at the bow's brightest (0.05 was near neon on the PC, 0.035 with the tint too strong)
static const float k_rainbow_from = 150.0;  // metres: nearer than this no bow is seen before a thing
static const float k_rainbow_whole = 1500.0; // and from here it is whole (rain enough before it)
static const float k_rainbow_tint = 0.45;    // how far what is behind a band is tinted its colour
static const float k_rainbow_tint_warm = 0.85; // and behind its yellow to red
static const float k_rainbow_dark = 0.12;    // how much darker the sky is between the two bows

// The colour across a bow: `u` 0 at its violet edge to 1 at its red.
float3 rainbow_colors(float u) {
    // (Red, orange and yellow take the outer half, as the eye sees a bow: with the red only at
    // the rim and a violet's red inside, it was pink, green and blue on the PC, and too wide.)
    const float r = 1.25 * smoothstep(0.38, 0.62, u) + 0.12 * saturate(1.0 - abs(u - 0.04) / 0.1);
    // (Green gone by the rim, and the rim whole to its edge: a bow ends in a clear red stripe.
    // Fading through the red, the rim was a mauve on a blue sky.)
    const float g = smoothstep(0.2, 0.42, u) * smoothstep(0.92, 0.6, u);
    const float b = smoothstep(0.5, 0.26, u);
    return float3(r, g, b) * (smoothstep(-0.06, 0.08, u) * smoothstep(1.1, 0.98, u));
}

// The rainbow's light along a view ray (`distance`: to what the pixel shows): where rain
// falls in the sun's light, round the point opposite the sun: the bow at 40.6 (violet) to
// 42.4 degrees (red), the second, fainter and the other way round, at 50.4 to 53.6, and the
// sky a little lighter inside the first and darker between the two (no drop there sends the sun's
// light to the eye: Alexander's dark band). Added over the scene: the drops that make it are
// (and what is behind tinted a little by its bands) between the eye and what lies far off, so near things stand before it (`distance` no
// further than the first cloud on the ray: a cloud hides what is behind it). By the sun alone
// (the moon's is too faint to be seen in colour), and only in the sun: under a shut deck
// there is none, in a shower's gap there is.
float3 rainbow(Sky s, float3 color, float3 dir, float distance) {
    // (None with the rain not drawn, by the moon, with the sun under the horizon.)
    if (s.rainbow <= 0.0 || s.rain <= 0.0 || (s.weather_flags & 1u) == 0u || s.moon > 0.5 || s.sun_direction.y <= 0.0 ||
        distance <= k_rainbow_from) {
        return color;
    }
    const float c = dot(dir, -s.sun_direction);
    if (c < 0.57 || c > 0.81) {
        return color; // (within 36 to 55 degrees of the point opposite the sun)
    }
    const float a = acos(c) * 57.29578;
    float3 bow = rainbow_colors((a - 40.6) / 1.8);
    bow += rainbow_colors((53.6 - a) / 3.2) * 0.2;
    const float3 bands = bow;
    bow += float3(1.0, 1.0, 1.0) * (0.06 * smoothstep(36.0, 40.4, a) * smoothstep(41.2, 40.4, a));
    // (Rain as it is drawn: none from over the clouds' top, a peak or a giant's head out of a deck.)
    const float thick = max(s.cloud_top - s.cloud_base, 1.0);
    const float below_clouds = s.cloud_cover > 0.0 ? 1.0 - smoothstep(s.cloud_top - 0.3 * thick, s.cloud_top, s.cam_alt) : 1.0;
    const float rain = saturate(s.rain * 3.0) * below_clouds * saturate(s.sun_direction.y * 60.0);
    if (rain <= 0.0) {
        return color;
    }
    const float depth = saturate((min(distance, k_rainbow_whole) - k_rainbow_from) / (k_rainbow_whole - k_rainbow_from));
    // (The sun on the rain out there, a kilometre along the ray: a deck's shade ends it.)
    // (Whole in the open sun, none in a deck's grey light: a thin deck's tenth of sun makes no bow.)
    // (With no cloud shadows drawn, the clouds' mean shade: a shut deck still makes none.)
    // (At two places along the ray: by one alone the bow was torn into stains under broken cloud.)
    // (At a low sun the clouds' mean shade instead: their long shadows in the map cut the bow
    // into straight-edged dashes on the PC at 5 degrees and under.)
    const float mean = (s.flags & 1u) != 0u ? cloud_mean_shade(s) : 1.0;
    float sun_through = mean;
    const float by_place = saturate(s.sun_direction.y * 5.0 - 0.6); // (from 7 degrees, whole at 19)
    if ((s.flags & 2u) != 0u && by_place > 0.0) {
        const float there = 0.5 * (cloud_shadow(s, dir * min(distance, 800.0)) + cloud_shadow(s, dir * min(distance, 2400.0)));
        sun_through = lerp(mean, there, by_place);
    }
    const float lit = smoothstep(0.25, 0.7, sun_through);
    const float seen = s.zone_count == 0u ? fog_plain(s, dir, 600.0) : zone_fog_rough(s, dir, 600.0);
    const float w = s.rainbow * rain * depth * lit * seen;
    // The drops that send a colour back hold a little of the others' light behind them back
    // too (the rain curtain a bow stands on is darker than clear sky): light only added over
    // a blue sky, the red was pink and the yellow pale grey on the PC.
    const float most = max(bands.r, max(bands.g, bands.b));
    // (As bright as it was: tinted alone, the blue band was a dark stripe along the bow's inner
    // edge on the PC, darker than the sky either side of it.)
    if (most > 0.0) {
        const float3 weights = float3(0.2126, 0.7152, 0.0722);
        const float before = dot(color, weights);
        // (The warm bands more than the blue: over a blue sky the yellow and the red were grey on the PC.)
        const float tint = lerp(k_rainbow_tint, k_rainbow_tint_warm, saturate(bands.r / most));
        color *= lerp(float3(1.0, 1.0, 1.0), lerp(float3(1.0, 1.0, 1.0), min(bands / most, 1.0), tint), saturate(w * most));
        color *= min(before / max(dot(color, weights), 1e-6), 2.0);
    }
    color *= 1.0 - k_rainbow_dark * w * smoothstep(42.2, 43.6, a) * smoothstep(50.6, 49.2, a);
    return color + s.sun_light * bow * (k_rainbow_light * w);
}


// A lightning bolt's light along a view ray (`distance`: to what the pixel
// shows): added over the scene, after the fog and the clouds, dimmed by
// the fog up to it and hidden by cloud before it (`cloud_first` metres off,
// letting `cloud_through` of what is behind show). Nothing unless a bolt is
// lit; a ray that passes the ball round all of it pays one test, one that
// passes none of its runs' balls twenty-eight more.
float3 bolt_glow(Sky s, float3 dir, float distance, float cloud_first, float cloud_end, float cloud_through) {
    if (s.bolt_light <= 0.0 || distance <= s.bolt_near) {
        return float3(0.0, 0.0, 0.0);
    }
    ByteAddressBuffer b = read_buffer(s.bolt_buffer);
    const uint balls = s.bolt_offset + k_bolt_points * 16u;
    {
        const float4 all = asfloat(b.Load4(balls + k_bolt_runs * 16u));
        const float mid = dot(all.xyz, dir);
        const float reach = all.w + max(k_bolt_glow, 3.0 * 0.75 * s.pixel_angle * max(mid + all.w, 0.0));
        const float3 off = all.xyz - dir * max(mid, 0.0);
        if (mid + reach <= 0.0 || mid - reach >= distance || dot(off, off) >= reach * reach) {
            return float3(0.0, 0.0, 0.0);
        }
    }
    float most = 0.0;
    float at = 3.0e38;
    [loop] for (uint r = 0u; r < k_bolt_runs; ++r) {
        const float4 ball = asfloat(b.Load4(balls + r * 16u));
        const float mid = dot(ball.xyz, dir);
        const float reach = ball.w + max(k_bolt_glow, 3.0 * 0.75 * s.pixel_angle * max(mid + ball.w, 0.0));
        if (mid + reach <= 0.0 || mid - reach >= distance) {
            continue;
        }
        const float3 off = ball.xyz - dir * max(mid, 0.0);
        if (dot(off, off) >= reach * reach) {
            continue;
        }
        const uint first = r < k_bolt_main_runs ? r * (k_bolt_run - 1u)
                                                : k_bolt_main + ((r - k_bolt_main_runs) / k_bolt_branch_runs) * k_bolt_branch +
                                                      ((r - k_bolt_main_runs) % k_bolt_branch_runs) * (k_bolt_run - 1u);
        float4 last = asfloat(b.Load4(s.bolt_offset + first * 16u));
        [loop] for (uint i = first + 1u; i < first + k_bolt_run; ++i) {
            const float4 p = asfloat(b.Load4(s.bolt_offset + i * 16u));
            float along;
            const float seen = bolt_segment(last.xyz, p.xyz, dir, distance, s.pixel_angle, along) * p.w;
            if (seen > most) {
                most = seen;
                at = along;
            }
            last = p;
        }
    }
    if (most <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    // In or behind cloud: what the cloud before it lets through, the share of the cloud along
    // the ray that lies before it (by distance, as clouds_at shares it out; `cloud_through` is
    // of all the cloud before what the pixel shows, the tower behind the bolt too). A bolt
    // down a storm's rain shaft shows through the rain before it, and its top goes up into
    // the base.
    const float cloud_last = min(cloud_end, distance);
    const float before = saturate((at - cloud_first) / max(cloud_last - cloud_first, 100.0));
    const float hidden = pow(max(cloud_through, 1e-4), before);
    // (What falls in the zones is in `cloud_through`.)
    const float fog_through = s.zone_count == 0u ? fog_plain(s, dir, min(at, 30000.0)) : zone_fog_rough(s, dir, min(at, 30000.0));
    return float3(0.8, 0.86, 1.0) *
           (min(most, 1.0) * hidden * s.bolt_light * k_bolt_radiance * exp(-at / k_bolt_air) * fog_through);
}

// The same with the sun unshadowed and no lamps (where neither can be found).
float3 apply_falling(Sky s, float3 color, float3 dir, float distance) {
    const Falling f = falling_drops(s, color, dir, distance);
    return f.color + f.sun;
}
