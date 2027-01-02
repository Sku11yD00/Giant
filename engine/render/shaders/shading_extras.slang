// What shading gets beside its push constants (gpu::ResolveExtras: the
// far field, sun shadows, the voxel light, the sky, dust, lamps, ...), and
// the air over what a pixel shows (the clear air, fog, clouds, what falls,
// dust). resolve.slang shades with them; water.slang lights and fogs the
// water's surface with the same.
#pragma once
#include "common.slang"
#include "shadow_pages.slang"
#include "lights.slang"
#include "sky_common.slang"
#include "hair_shadow.slang"

// gpu::ResolveExtras.
struct Extras {
    // The far field: beyond far_start the voxel world stands in for the
    // meshes left out there (voxel_level_count 0: off).
    uint voxel_pool;
    uint voxel_table;
    uint voxel_levels;
    uint voxel_levels_offset;
    uint voxel_level_count;
    uint voxel_bricks_per_axis;
    float far_start;  // metres from the camera
    float far_radius; // instances this small are stand-ins (RenderSettings::far_field_max_radius)
    Shadows shadows;
    uint far_on;      // bit 0: the far field marches; bits 8 to 15: how dark its stand-ins' shadows are, of 255 (0: none)
    uint gi_on;       // 1: global illumination from the voxel light
    uint gi_light;    // write descriptor of the voxel light pool
    uint reflect_on;  // bit 0: voxel cone reflections; bit 1: mark pixels for the screen's; bit 2: those blurred by roughness (to rougher surfaces); bit 3: voxel reflections blend the voxels round a sample; bit 4: water with the mirrored view traces the cones too
    uint sky_params;  // the sky's SkyParams (sky_on 0: the flat background)
    uint sky_params_offset;
    uint sky_on;
    uint dust_puffs;  // dust_count puffs of 32 bytes at dust_offset (gpu::GpuDustPuff)
    uint dust_offset;
    uint dust_count;
    uint texture_feedback;   // write descriptor: u32 per material (feedback_materials 0: off)
    uint feedback_materials;
    uint dfg;                // the split-sum BRDF table (src/brdf.h): dfg_size^2 float2; then the LTC table (src/ltc.h)
    uint dfg_size;
    uint ao;                 // ambient occlusion (ao.slang), half size (ao_on 0: off)
    uint ao_on;
    uint contact;            // contact shadows (ao.slang's cs_contact): the sun let through, full size (contact_on 0: off)
    uint contact_on;
    uint terrain_surface;    // terrain.slang's colour and roughness, full size (terrain_on 0: off)
    uint terrain_normal;     // and its shading normal
    uint terrain_on;         // 2: plain ground without that pass: its colour and roughness, 16 bits each, are in the two above
    uint sample_groups;      // multisampling (samples.slang): each pixel's other surfaces, r32_uint (0xFFFFFFFF: off)
    uint sample_vis;         // and the visibility buffer with its samples (four or eight a pixel)
    LocalLights local;       // lamps (lights.slang; count 0: none)
    uint gi_lamps;           // the lamp words beside the voxel light pool (gi_lamps_on 0: none)
    uint gi_lamps_on;
    uint occlusion;          // characters in the light (occluders.slang), full size rgba8 (occlusion_on 0: none)
    uint occlusion_on;
    uint skin_looks;         // gpu::SkinLook each (skin_look_count 0: none)
    uint skin_looks_offset;
    uint skin_look_count;
    uint eye_look_count;     // gpu::EyeLook each, in eye_looks at eye_looks_offset (0: none)
    uint eye_looks;
    uint eye_looks_offset;
    uint hair_grooms;        // gpu::HairGroom each at hair_grooms_offset: the frame's drawn grooms, nearest first
    uint hair_grooms_offset;
    uint hair_casters;       // the first so many of them shade the world by their tiles (0: none)
    uint hair_depth;         // the hair shadows' tiles (hair_shadow.slang)
    uint hair_opacity;
    uint hair_card_looks;    // gpu::HairCardLook each at hair_card_looks_offset (hair_card_look_count 0: none)
    uint hair_card_looks_offset;
    uint hair_card_look_count;
    // Bounce light from its own pass (resolve.slang's cs_bounce): each pixel's light and trust,
    // the frame's size; bounce_on 0: none (each pixel works its own out).
    uint bounce;
    uint bounce_on;
    uint sun;    // the sun's shadows from their own pass (two floats' bits)
    uint sun_on; // 0: no such pass, with no shadows: full sun; 2: how open to the sky it stands is there too
    // A mirror (planar reflections, src/mirror.h): the mirrored view's light,
    // which the reflector's own pixels show (planar_on 0: none; 1: a
    // mirror, shading's; 2: water's surface, the water pass's).
    uint planar;
    uint planar_on;
    float planar_fade;    // 1 near; 0 at the distance it is left out from
    float4 planar_plane;  // the reflector's plane, camera-relative: xyz . p + w, the metres p is in front of it
    float3 planar_center; // its middle
    float3 planar_across; // (p - middle) . this: -1 to 1 across it
    float3 planar_up;     // and up it
    float4 planar_box;    // what of the image was drawn, in its uv: left, top, right, bottom
    uint planar_depth;    // the mirrored view's depth (0: nothing drawn there)
    uint water_seen;      // two counts the water pass adds to: sea pixels, other water's
    uint water_seen_on;
    float planar_reach;   // water: metres from the plane within which it shows the image
    float planar_far;     // how far from the mirrored eye the view drew (0: no limit)
    // The grass's shade (foliage.slang's cs_shade; grass_on 0: none): float4 a texel (leaf a
    // square metre, its top over the ground, the ground's height from the eye, 1: known),
    // grass_side a side of grass_texel metres from camera-relative (grass_base_x, grass_base_z).
    uint grass;
    uint grass_on;
    float grass_base_x;
    float grass_base_z;
    float grass_texel;
    float grass_strength;
    uint grass_side;
    float grass_reach; // metres from the camera past which it shades nothing
    // The edge pass (gpu::ResolveExtras::edges, resolve.slang's list_edges and cs_edges).
    uint edges;
    uint edges_write;
    uint edge_on;
    uint edge_room;
    uint edge_width;
    uint edge_height;
    // The shore map (the water's level near each place; shore_on 0: none): shore_wet below.
    uint shore_on;
    uint shore;
    float2 shore_origin;
    float shore_cell;
    float shore_lift;
    float shore_sea;   // the sea's still level, as the map's levels are; with
    float shore_swash; // how far over it the map's sea stands for its swash (0: none; under 0: for its swell, no swash)
    // Grime by material (gpu::MaterialGrime, grime_count then the default; grime_on bit 0: there are some; bit 1: there
    // is no sky, but sky_params hold the cover map; bit 2: something is abandoned).
    uint grime;
    uint grime_offset;
    uint grime_count;
    uint grime_on;
    float3 grime_place; // the camera's place wrapped at gpu::k_grime_wrap metres
    uint grime_weather; // rinsed, spotted, frost: 8 bits each from the lowest (gpu::ResolveExtras)
    // Glow maps and light-through tints by material (gpu::MaterialGlow, glow_count then the default;
    // glow_on 0: none anywhere).
    uint glow;
    uint glow_offset;
    uint glow_count;
    uint glow_on;
    // Roads by material (gpu::MaterialRoad, road_count of them; road_count 0: none this frame).
    uint roads;
    uint roads_offset;
    uint road_count;
    uint far_light; // resolve.slang's cs_far: rgb the far field's light, a how far (far_on 0: not made)
    uint4 wear; // the pictures grime lays on walls: clinging snow, rain streaks, algae; w 0: none is read
    uint frost_map; // frost's feathers on glass (r8_unorm, wrapped, with its levels): ps_glass
    uint near_albedo; // write descriptor: each pixel's diffuse colour left for ambient light (near_light.slang)
    uint near_on;     // 1: shading writes near_albedo
};

Extras load_extras(uint descriptor, uint offset) {
    ByteAddressBuffer b = read_buffer(descriptor);
    const uint at = offset;
    const uint4 a = b.Load4(at);
    const uint4 c = b.Load4(at + 16);
    const uint4 d = b.Load4(at + 32);
    const uint4 e = b.Load4(at + 48);
    const float4 x = asfloat(b.Load4(at + 64));
    const float4 y = asfloat(b.Load4(at + 80));
    const float4 z = asfloat(b.Load4(at + 96));
    Extras o;
    o.voxel_pool = a.x;
    o.voxel_table = a.y;
    o.voxel_levels = a.z;
    o.voxel_levels_offset = a.w;
    o.voxel_level_count = c.x;
    o.voxel_bricks_per_axis = c.y;
    o.far_start = asfloat(c.z);
    o.far_radius = asfloat(c.w);
    o.shadows.atlas = d.x;
    o.shadows.table = d.y;
    o.shadows.table_offset = d.z;
    o.shadows.levels = d.w;
    o.shadows.levels_offset = e.x;
    o.shadows.level_count = e.y;
    o.shadows.requests = e.z;
    o.shadows.texel = asfloat(e.w);
    o.shadows.x = x.xyz;
    o.shadows.depth_scale = x.w;
    o.shadows.y = y.xyz;
    o.shadows.edge_pixels = floor(y.w * 4.0) * 0.25;
    o.shadows.soft = y.w - o.shadows.edge_pixels;
    o.shadows.z = z.xyz;
    o.shadows.depth_offset = z.w;
    const uint4 g = b.Load4(at + 112);
    o.far_on = g.x;
    o.gi_on = g.y;
    o.gi_light = g.z;
    o.reflect_on = g.w;
    const uint4 k = b.Load4(at + 128);
    o.sky_params = k.x;
    o.sky_params_offset = k.y;
    o.sky_on = k.z;
    o.dust_puffs = k.w;
    const uint4 m = b.Load4(at + 144);
    o.dust_offset = m.x;
    o.dust_count = m.y;
    o.texture_feedback = m.z;
    o.feedback_materials = m.w;
    const uint4 q = b.Load4(at + 160);
    o.dfg = q.x;
    o.dfg_size = q.y;
    o.ao = q.z;
    o.ao_on = q.w;
    const uint4 c2 = b.Load4(at + 176);
    o.contact = c2.x;
    o.contact_on = c2.y;
    o.local.buffer = c2.z;
    o.local.count = c2.w;
    const uint4 t3 = b.Load4(at + 192);
    o.terrain_surface = t3.x;
    o.terrain_normal = t3.y;
    o.terrain_on = t3.z;
    o.sample_groups = t3.w;
    const float4 px = asfloat(b.Load4(at + 208));
    const float4 py = asfloat(b.Load4(at + 224));
    const float4 pz = asfloat(b.Load4(at + 240));
    o.shadows.prev_on = px.w > 0.5 ? 1u : 0u;
    o.shadows.current_weight = px.w > 0.5 ? saturate(px.w - 1.0) : 1.0;
    o.shadows.prev_x = px.xyz;
    o.shadows.prev_y = py.xyz;
    o.shadows.grow = py.w;
    o.shadows.prev_z = pz.xyz;
    o.shadows.prev_depth_offset = pz.w;
    const uint4 lo = b.Load4(at + 256);
    o.local.lights = lo.x;
    o.local.clusters = lo.y;
    o.local.entries = lo.z;
    o.local.near_depth = asfloat(lo.w);
    const uint4 ls = b.Load4(at + 272);
    o.local.scale = asfloat(ls.x);
    o.local.shadows = ls.y;
    o.local.atlas = ls.z;
    o.local.atlas_on = ls.w;
    const uint4 gl = b.Load4(at + 288);
    o.gi_lamps = gl.x;
    o.gi_lamps_on = gl.y;
    o.occlusion = gl.z;
    o.occlusion_on = gl.w;
    const uint4 sk = b.Load4(at + 304);
    o.skin_looks = sk.x;
    o.skin_looks_offset = sk.y;
    o.skin_look_count = sk.z;
    o.eye_look_count = sk.w;
    const uint2 ey = b.Load2(at + 320);
    o.eye_looks = ey.x;
    o.eye_looks_offset = ey.y;
    const uint2 hg = b.Load2(at + 328);
    o.hair_grooms = hg.x;
    o.hair_grooms_offset = hg.y;
    const uint4 hc = b.Load4(at + 336);
    o.hair_casters = hc.x;
    o.hair_depth = hc.y;
    o.hair_opacity = hc.z;
    o.sample_vis = hc.w;
    const uint4 cards = b.Load4(at + 352);
    o.hair_card_looks = cards.x;
    o.hair_card_looks_offset = cards.y;
    o.hair_card_look_count = cards.z;
    const uint4 bl = b.Load4(at + 496);
    o.bounce = bl.x;
    o.bounce_on = bl.z;
    o.sun = bl.y;
    o.sun_on = bl.w;
    o.shadows.giant = asfloat(b.Load4(at + 480));
    const uint4 pl = b.Load4(at + 368);
    o.planar = pl.x;
    o.planar_on = pl.y;
    o.planar_fade = asfloat(pl.z);
    o.planar_plane = asfloat(b.Load4(at + 384));
    o.planar_center = asfloat(b.Load3(at + 400));
    o.planar_across = asfloat(b.Load3(at + 416));
    o.planar_up = asfloat(b.Load3(at + 432));
    o.planar_box = asfloat(b.Load4(at + 448));
    o.planar_depth = pl.w;
    const uint4 seen = b.Load4(at + 464);
    o.water_seen = seen.x;
    o.water_seen_on = seen.y;
    o.planar_reach = asfloat(seen.z);
    o.planar_far = asfloat(seen.w);
    const uint4 gr = b.Load4(at + 512);
    const uint4 gs = b.Load4(at + 528);
    o.grass = gr.x;
    o.grass_on = gr.y;
    o.grass_base_x = asfloat(gr.z);
    o.grass_base_z = asfloat(gr.w);
    o.grass_texel = asfloat(gs.x);
    o.grass_strength = asfloat(gs.y);
    o.grass_side = gs.z;
    o.grass_reach = asfloat(gs.w);
    const uint4 ed = b.Load4(at + 544);
    const uint2 es = b.Load2(at + 560);
    o.edges = ed.x;
    o.edges_write = ed.y;
    o.edge_on = ed.z;
    o.edge_room = ed.w;
    o.edge_width = es.x;
    o.edge_height = es.y;
    const uint2 sh = b.Load2(at + 568);
    const float4 sp = asfloat(b.Load4(at + 576));
    o.shore_on = sh.x;
    o.shore = sh.y;
    o.shore_origin = sp.xy;
    o.shore_cell = sp.z;
    o.shore_lift = sp.w;
    const float2 ss = asfloat(b.Load2(at + 592));
    o.shore_sea = ss.x;
    o.shore_swash = ss.y;
    const uint4 gm = b.Load4(at + 600);
    o.grime = gm.x;
    o.grime_offset = gm.y;
    o.grime_count = gm.z;
    o.grime_on = gm.w;
    o.grime_place = asfloat(b.Load3(at + 616));
    o.grime_weather = b.Load(at + 628);
    const uint4 glow = b.Load4(at + 680);
    o.glow = glow.x;
    o.glow_offset = glow.y;
    o.glow_count = glow.z;
    o.glow_on = glow.w;
    const uint4 rd = b.Load4(at + 696);
    o.roads = rd.x;
    o.roads_offset = rd.y;
    o.road_count = rd.z;
    o.far_light = rd.w;
    o.wear = b.Load4(offset + 712u);
    o.frost_map = b.Load(offset + 728u);
    const uint2 nr = b.Load2(offset + 732u);
    o.near_albedo = nr.x;
    o.near_on = nr.y;
    return o;
}

// How wet the water beside it leaves a surface at `world` (camera-relative): x, a film of water on it (0 to 1:
// wet_surface's: only within k_shore_wet of the level, where the water laps), y, how far it is soaked without
// one (under the water and up the damp band: darker where porous, no gloss of its own). By the shore map (render::WaterShoreInput: the level of the water
// over each place or nearest it, and how many cells off, its ring): wholly wet from the level to k_shore_wet
// metres over it (what the water laps and splashes), damp, fading out, to k_shore_damp over it (what it soaks
// up into: a bank's dark band). The level and ring between its texels' middles, those with water near.
// From the second ring out the band thins to nothing by the third, and what lies under the level dries with
// it and by a metre under: the map's reach ends on no line, and the dry side of a dam, a cellar by a lake, are
// not the water's bed. `ground`: what the band over the water is for (the terrain, the static world); a
// person's clothes, hair and grass on the bank are wet only where they are in the water.
// z: how much of that is over the water's level (what freezes to a glaze in a frost, not what lies under it).
static const float k_shore_cells = 256.0;  // texels a side (renderer.h k_water_shore_cells)
static const float k_shore_none = -1.0e29; // under this: no water near (renderer.h k_water_shore_none)
static const float k_shore_wet = 0.06;     // metres over the water wholly wet
static const float k_shore_damp = 0.4;     // metres over the water damp no more
static const float k_shore_far = 104.0;    // metres from the camera it has faded out by (the map reaches 112 at the least)
// `bed`: x, metres it lies under the water over it (0: over it), y, how surely (1; less where the map ends and
// away from the water itself: a dry hollow beside a lake is no bed).
float3 shore_wet(Extras e, float3 world, bool ground, out float2 bed) {
    bed = float2(0.0, 0.0);
    if (e.shore_on == 0u) {
        return float3(0.0, 0.0, 0.0);
    }
    // (By the distance, not the map's rim: the map moving to another square changes nothing seen.)
    const float inside = saturate((k_shore_far - length(world.xz)) / 16.0);
    const float2 at = (world.xz - e.shore_origin) / e.shore_cell - 0.5;
    if (!(inside > 0.0 && all(at >= 0.0) && all(at < k_shore_cells - 1.0))) {
        return float3(0.0, 0.0, 0.0);
    }
    const int2 t = int2(at);
    const float2 u = at - float2(t);
    Texture2D<float> map = read_texture_float(e.shore);
    const float4 level = float4(map.Load(int3(t, 0)), map.Load(int3(t + int2(1, 0), 0)), map.Load(int3(t + int2(0, 1), 0)),
                                map.Load(int3(t + int2(1, 1), 0)));
    const float4 known = float4(level.x > k_shore_none ? 1.0 : 0.0, level.y > k_shore_none ? 1.0 : 0.0,
                                level.z > k_shore_none ? 1.0 : 0.0, level.w > k_shore_none ? 1.0 : 0.0);
    const float4 w = float4((1.0 - u.x) * (1.0 - u.y), u.x * (1.0 - u.y), (1.0 - u.x) * u.y, u.x * u.y) * known;
    const float sum = w.x + w.y + w.z + w.w;
    if (sum <= 1e-4) {
        return float3(0.0, 0.0, 0.0);
    }
    // (Each known level as far over the surface as it is: unknown ones, huge and negative, never multiplied.
    // A level's two lowest bits are its ring: millionths of it.)
    const float4 over = (world.y + e.shore_lift) - known * level;
    const float4 rings = float4(asuint(level) & 3u);
    const float above = dot(over, w) / sum;
    // (Where a texel has none it is a ring past the last: the fourth.)
    const float ring = dot(rings, w) + (1.0 - sum) * 4.0;
    // Whole to the first ring, none from the third.
    const float reach = saturate(1.5 - 0.5 * ring);
    const float top = k_shore_damp * reach;
    float damp = saturate((top - above) / max(top - k_shore_wet * reach, 1e-3));
    damp *= damp;
    if (above > 0.0 && !ground) {
        damp = 0.0;
    }
    // Under the level: away from the water itself (past the first ring) by a metre under it no more.
    const float beside = saturate(ring - 1.0);
    // (Where the levels about it are of two waters far apart in height, a lake behind its dam and the sea past it,
    // the level between them is neither's.)
    const float4 low = select(known > 0.0, level, float4(1.0e30, 1.0e30, 1.0e30, 1.0e30));
    const float apart = max(max(level.x, level.y), max(level.z, level.w)) - min(min(low.x, low.y), min(low.z, low.w));
    // (A sea's bed is what lies under its still level: the map's stands higher, by its swash or its swell.)
    const float over_still = world.y + e.shore_lift - e.shore_sea;
    const bool of_sea = e.shore_swash != 0.0 && abs(over_still - abs(e.shore_swash) - above) < 0.02;
    bed = float2(max(-(of_sea ? over_still : above), 0.0), inside * (1.0 - beside) * saturate(2.0 - apart));
    const float wet = damp * inside * lerp(1.0, reach * saturate((above + 1.0) / 0.5), above < 0.0 ? beside : 0.0);
    // (A film only where the water laps, k_shore_wet either side of the level: deeper the water itself is over
    // it, and higher the ground is damp, dark and matt. Filmed all the way up the band it mirrored the sky,
    // which from a standing eye made up for its darkening: no band was seen beside a lake or a river.)
    float film = saturate(1.0 - abs(above) / k_shore_wet);
    float over_water = above;
    // A sea's beach, from its still level up to where its swash runs (the map's sea stands that much over
    // the still level): the sheet comes over it every wave, and between two the sand is filmed and mirrors
    // the sky, less toward the top, which the sheet seldom reaches.
    if (ground && e.shore_swash > 0.0) {
        const float over_sea = world.y + e.shore_lift - e.shore_sea;
        if (abs(over_sea - e.shore_swash - above) < 0.02) {
            // (Not the film at the map's level, which here is the top of the run: a glossy stripe there.)
            over_water = over_sea;
            film = (1.0 - smoothstep(0.4, 1.0, over_sea / e.shore_swash)) * saturate(over_sea / k_shore_wet + 1.0);
        }
    }
    return float3(wet * film, wet * (1.0 - film), wet * smoothstep(0.0, 0.03, over_water));
}

// How much of the sun (x) and of the sky (y) the grass lets through to `world` (camera-relative;
// foliage.h foliage_sun_through and foliage_sky_through): the leaf over it, by the shade's grid
// (bilinear between its texels' middles, those with ground known; the top weighted by the leaf),
// over the ground there.
float2 grass_through(Extras e, float3 world, float sun_up) {
    if (e.grass_on == 0u || dot(world.xz, world.xz) >= e.grass_reach * e.grass_reach) {
        return float2(1.0, 1.0);
    }
    const float2 g = (world.xz - float2(e.grass_base_x, e.grass_base_z)) / e.grass_texel - 0.5;
    const float2 c = floor(g);
    const float side = float(e.grass_side);
    if (!(c.x >= 0.0 && c.y >= 0.0 && c.x + 1.0 < side && c.y + 1.0 < side)) {
        return float2(1.0, 1.0);
    }
    const float2 t = g - c;
    const uint row = e.grass_side;
    ByteAddressBuffer b = read_buffer(e.grass);
    const uint at = (uint(c.y) * row + uint(c.x)) * 16u;
    const float4 a = asfloat(b.Load4(at));
    const float4 bx = asfloat(b.Load4(at + 16u));
    const float4 cz = asfloat(b.Load4(at + row * 16u));
    const float4 d = asfloat(b.Load4(at + row * 16u + 16u));
    const float4 w = float4((1.0 - t.x) * (1.0 - t.y) * a.w, t.x * (1.0 - t.y) * bx.w, (1.0 - t.x) * t.y * cz.w, t.x * t.y * d.w);
    const float weight = w.x + w.y + w.z + w.w;
    if (!(weight > 1e-4)) {
        return float2(1.0, 1.0);
    }
    const float4 leaves = w * float4(a.x, bx.x, cz.x, d.x);
    const float leaf_sum = leaves.x + leaves.y + leaves.z + leaves.w;
    if (!(leaf_sum > 0.0)) {
        return float2(1.0, 1.0);
    }
    const float leaf = leaf_sum / weight * e.grass_strength;
    const float top = dot(leaves, float4(a.y, bx.y, cz.y, d.y)) / leaf_sum;
    const float ground = dot(w, float4(a.z, bx.z, cz.z, d.z)) / weight;
    if (!(top > 0.0)) {
        return float2(1.0, 1.0);
    }
    // (Under the ground, fading out a top's height down: a cellar under a meadow is not in it.)
    const float above = world.y - ground;
    const float over = leaf * saturate(1.0 - above / top) * saturate(1.0 + above / top);
    return float2(exp(-0.5 * over / max(sun_up, 0.15)), exp(-0.7 * over));
}

// How much of the sun the hair near `world` (camera-relative) lets
// through to it: the nearest grooms' hair, each by its own tile (1: all).
// A groom shades what lies in the column behind the ball round it, as the
// sun sees it, and within the ball behind its hair.
float hair_shade(Extras e, float3 sun_direction, float3 world) {
    float before = 0.0;
    if (e.hair_casters == 0u) {
        return 1.0;
    }
    // (As hair.slang takes it for the tiles.)
    const float3 l = safe_normalize(sun_direction, float3(0.0, 1.0, 0.0));
    ByteAddressBuffer b = read_buffer(e.hair_grooms);
    [loop] for (uint i = 0u; i < e.hair_casters; ++i) {
        // (gpu::HairGroom is 160 bytes, its ball the last 16.)
        const float4 ball = asfloat(b.Load4(e.hair_grooms_offset + i * 160u + 144u));
        const float3 q = world - ball.xyz;
        const float along = dot(q, l);
        if (along >= ball.w || dot(q, q) - along * along >= ball.w * ball.w) {
            continue;
        }
        // (Fading out by 40 balls' width behind it: so far off a tile's
        // texels are finer than a pixel, and the head's own shadow is soft.)
        const float fade = saturate(1.0 - max(-along - ball.w, 0.0) / (40.0 * ball.w));
        before += fade * hair_before(e.hair_depth, e.hair_opacity, i, in_hair_tile(ball, l, world));
    }
    return exp(-before);
}

// What the clouds and the fog do to the light of whatever a pixel shows some way off: the same to any colour there
// (the water has two to put them over, its own and what it takes off the scene behind it: worked out once).
struct AirOver {
    float3 tint;  // how much of it comes through, by colour
    float3 light; // what is added to that (under 0 where a shaft's shade takes light off; the sum never is)
    float3 after; // and over both: the fog's own light
    float3 over(float3 color) { return max(color * tint + light, float3(0.0, 0.0, 0.0)) + after; }
};

// The clouds in front of what a pixel shows `distance` metres away, then
// the fog over it all (as far as 30 km: the sky's own air does the rest).
// `first`: metres to the first cloud, `cloud_end`: to where the last ends; `cloud_through`: how much shows through them (1: none there).
AirOver clouds_and_fog(Sky s, float3 dir, float distance, uint2 pixel, out float through, out float first, out float cloud_end,
                       out float cloud_through) {
    // The scene fogged over its whole distance, then the clouds over it,
    // themselves fogged sample by sample in their march.
    // `through`: how much of the scene's own light comes through.
    // The clear air first (the physical sky's aerial perspective), then the fog.
    const Air air = aerial_at(s, pixel, distance < 1.0e30 ? distance : 0.0);
    const float air_through = (air.through.r + air.through.g + air.through.b) * (1.0 / 3.0);
    const float2 dust = fog_dust(s, dir);
    const float3 fog = fog_color(s, dir, dust.x);
    // The light in the air (fog_light.slang): the fog within its reach is
    // darker by the share of it the sun does not reach (light shafts), and
    // the lamps' and the dust's light is added over it all.
    const float4 shaft = fog_light_at(s, pixel, distance);
    const float3 air_light = air.light * (1.0 - air_unlit(s, shaft.a, saturate(s.fog_light_far / max(distance, 1.0)), distance));
    const bool shaded = shaft.a < 0.9999;
    const float shade = shaded ? fog_sun_share(s) * (1.0 - shaft.a) : 0.0;
    float fog_lit; // (the share of the fog's light that is not in a storm's shade)
    const float4 cloud = clouds_at(s, pixel, distance, first, cloud_end, fog_lit);
    const float near_reach = min(min(first, distance), s.fog_light_far);
    const float reach = min(distance, shelter_reach(s)); // (fog_light_far's, where there is one)
    const bool before = shaded && cloud.a < 0.9999;
    const bool reached = shaded || s.shelter.w >= 0.0 || s.under != 0.0;
    float near_reach_t = 1.0;
    float reach_t = 1.0;
    float t = 1.0;
    float3 fog_light;
    [branch] if (s.zone_count == 0u) {
        near_reach_t = before ? fog_plain(s, dir, near_reach) : 1.0;
        reach_t = reached ? fog_plain(s, dir, reach) : 1.0;
        t = fog_plain(s, dir, min(distance, 30000.0));
        fog_light = fog * (1.0 - t);
    } else {
        const float2 uv = (float2(pixel) + 0.5) / max(s.full_size, float2(1.0, 1.0));
        near_reach_t = before ? zone_fog_at(s, uv, dir, near_reach).x : 1.0;
        reach_t = reached ? zone_fog_at(s, uv, dir, reach).x : 1.0;
        const float3 seen = zone_fog_at(s, uv, dir, distance);
        t = seen.x;
        fog_light = fog_light_to(s, dir, seen, fog, dust.y);
    }
    // (Without the fog that would be in closed rooms, the scene's or a weather zone's: they are clear.)
    const float cleared = sheltered_fog(s, pixel, distance, reach_t);
    const float clear_t = min(t * cleared, 1.0);
    fog_light *= t < 1.0 ? saturate((1.0 - clear_t) / max(1.0 - t, 1e-6)) : 1.0;
    t = clear_t;
    reach_t = min(reach_t * cleared, 1.0);
    near_reach_t = min(near_reach_t * cleared, 1.0);
    // (Under the ground: how much of the haze's light there is.)
    const float air_lit = s.under != 0.0 ? 1.0 - air_unlit(s, shaft.a, saturate((1.0 - reach_t) / max(1.0 - t, 1e-5)), distance) : 1.0;
    AirOver o;
    o.tint = air.through * t;
    o.light = air_light * t + max(fog_light - fog * (shade * (1.0 - reach_t)), float3(0.0, 0.0, 0.0)) * (air_lit * fog_lit);
    o.after = shaft.rgb;
    if (fog_lit < 0.9999 && t < 0.9999) {
        o.light += fog_shade_color(s, dir, dust.x) * (air_lit * (1.0 - t) * (1.0 - fog_lit));
    }
    through = air_through * t;
    cloud_through = cloud.a;
    if (cloud.a >= 0.9999) {
        return o;
    }
    through = air_through * t * cloud.a;
    // The clouds as the march saw them through the air and the fog before them (cs_clouds,
    // each sample at its own distance: the scene's own air and fog already hold their part's
    // light, but only as much as the clouds let through).
    // (By night as the rods see it: the air's tint over the moonlit clouds goes grey with them.)
    o.tint *= cloud.a;
    o.light = o.light * cloud.a + night_seen_by(s.night, cloud.rgb);
    if (shaded) {
        // (The fog before the clouds darker by the share of it the sun does not reach, as the
        // fog over the scene beside them is: the light shafts.)
        o.light -= fog * (shade * (1.0 - near_reach_t) * (1.0 - cloud.a) * (air_lit * fog_lit));
    }
    return o;
}

// Over one colour.
float3 clouds_and_fog(Sky s, float3 color, float3 dir, float distance, uint2 pixel, out float through) {
    float first;
    float cloud_end;
    float cloud_through;
    return clouds_and_fog(s, dir, distance, pixel, through, first, cloud_end, cloud_through).over(color);
}

// The sky's part over what a pixel shows: clouds, fog, a lightning bolt, then what falls.
// (`bolt`: false for what is blended over a scene that holds the bolt already: particles.)
float3 under_sky(Sky s, float3 color, float3 dir, float distance, uint2 pixel, out float through, bool bolt = true) {
    float first;
    float cloud_end;
    float cloud_through;
    color = clouds_and_fog(s, dir, distance, pixel, through, first, cloud_end, cloud_through).over(color);
    if (bolt) {
        // (What falls in a weather zone may begin at the camera, and the bow stands on it: with
        // zones, as far as the clouds' end.)
        color = rainbow(s, color, dir, min(distance, s.zone_count > 0u ? cloud_end : first));
        color += bolt_glow(s, dir, distance, first, cloud_end, cloud_through);
    }
    return apply_falling(s, color, dir, distance);
}

// The lamps' light on a particle (or a raindrop or flake) at `p` (camera-relative), seen from the
// camera along `v`: as a soft ball, lit a little on its far side too.
float3 lamps_on_ball(Extras e, Frame f, float2 position, float3 p, float view_z, float3 v) {
    float3 sum = float3(0.0, 0.0, 0.0);
    if (e.local.count == 0u) {
        return sum;
    }
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_light = lamp.position - p;
        const float d2 = dot(to_light, to_light);
        if (d2 >= lamp.range * lamp.range || d2 < 1e-8 || !light_boxed_in(lamp, to_light)) {
            continue;
        }
        const float3 l = to_light * rsqrt(d2);
        float falloff = light_falloff(lamp, to_light, l);
        if (falloff <= 0.0) {
            continue;
        }
        if (lamp.shadow != 0u && e.local.atlas_on != 0u) {
            falloff *= light_shadow(e.local, b, lamp, p, l);
        }
        const float wrap = 0.25 + 0.75 * saturate(0.5 - 0.5 * dot(v, l));
        sum += lamp.color * (falloff * wrap / 3.14159265);
    }
    return sum;
}

// What falls in front of `color`, the drops in the sun's shadow and lit by the lamps (under_sky_lit).
// `bare`: their light over something dark, and `keep`, how much of that comes through them (Falling).
float3 drops_lit(Sky s, Extras e, Frame f, float3 color, float3 dir, float distance, uint2 pixel, out float3 bare, out float keep) {
    const Falling drops = falling_drops(s, color, dir, distance);
    bare = drops.bare;
    keep = drops.keep;
    if (drops.seen <= 1.0 / 512.0) {
        return drops.color;
    }
    const float3 at = drops.at / drops.seen;
    float3 lit = drops.color;
    // (The sun's shadow looked up only where its share shows: by night, under
    // a deck, at a low sun, the sky's light alone; the plain lookup, unsoftened.)
    if (dot(drops.sun - 0.05 * drops.color, float3(0.2126, 0.7152, 0.0722)) > 1e-5) {
        const float3 l = f.sun_direction.xyz;
        const float pixel_size = length(at) * 2.0 / max(f.p11 * f.height, 1e-6);
        lit += drops.sun * sun_visibility(e.shadows, at, l, l, pixel_size * shown_pixels(f), false, false);
    } else {
        lit += drops.sun;
    }
    if (drops.lamp > 0.0) {
        const float view_z = -dot(f.view_rows[2].xyz, at);
        lit += lamps_on_ball(e, f, float2(pixel) + 0.5, at, view_z, dir) * drops.lamp;
    }
    bare += lit - drops.color;
    return lit;
}

// The same, the drops in the sun's shadow (a flake under a roof's eave, in
// a wood) and lit by the lamps (snow round a street light at night): both
// taken once a pixel, where drops are seen.
float3 under_sky_lit(Sky s, Extras e, Frame f, float3 color, float3 dir, float distance, uint2 pixel, out float through,
                     bool bolt = true) {
    float first;
    float cloud_end;
    float cloud_through;
    color = clouds_and_fog(s, dir, distance, pixel, through, first, cloud_end, cloud_through).over(color);
    if (bolt) {
        color = rainbow(s, color, dir, min(distance, s.zone_count > 0u ? cloud_end : first)); // (as in under_sky)
        color += bolt_glow(s, dir, distance, first, cloud_end, cloud_through);
    }
    float3 bare;
    float keep;
    return drops_lit(s, e, f, color, dir, distance, pixel, bare, keep);
}

// Over two colours at once, all that costs looked up once: the clouds, the fog and the air, and what falls. `other` is
// what is taken off a darker thing behind (water.slang's `air`): the same drops lie over it in their own light, as they
// do over that. (Looked up for each, what falls was two thirds of the water's shader.)
void under_sky_lit(Sky s, Extras e, Frame f, inout float3 color, inout float3 other, float3 dir, float distance, uint2 pixel, out float through) {
    float first;
    float cloud_end;
    float cloud_through;
    const AirOver air = clouds_and_fog(s, dir, distance, pixel, through, first, cloud_end, cloud_through);
    const float3 glow = bolt_glow(s, dir, distance, first, cloud_end, cloud_through);
    const float bow_to = min(distance, s.zone_count > 0u ? cloud_end : first); // (as in under_sky)
    color = rainbow(s, air.over(color), dir, bow_to) + glow;
    other = rainbow(s, air.over(other), dir, bow_to) + glow;
    float3 bare;
    float keep;
    color = drops_lit(s, e, f, color, dir, distance, pixel, bare, keep);
    other = other * keep + bare;
}

// Dust in the air: soft balls (gpu::GpuDustPuff, centres camera-relative)
// whose density falls as (1 - r^2 / R^2)^2 from the centre, taken along the
// ray exactly from the camera to what the pixel shows `scene_t` metres
// away, over `color`, lit by the sun (scattered about evenly, a little
// forward, and again inside the cloud) and by the sky and ground round it.
// `through` (how much of the scene's own light comes through) thins alike.
float dust_integral(float s, float a, float k) {
    // The antiderivative of (a - s^2 k)^2.
    const float s2k = s * s * k;
    return s * (a * a - s2k * (2.0 * a / 3.0 - s2k / 5.0));
}

// The dust's part along a ray: `trans` of what is behind comes through,
// and `scatter` (radiance) is added over it.
void dust_along(Extras e, Frame f, float3 dir, float scene_t, out float trans, out float3 scatter) {
    trans = 1.0;
    scatter = float3(0.0, 0.0, 0.0);
    if (e.dust_count == 0u) {
        return;
    }
    ByteAddressBuffer puffs = read_buffer(e.dust_puffs);
    float depth = 0.0;
    float3 tint = float3(0.0, 0.0, 0.0);
    const uint count = min(e.dust_count, 32u);
    for (uint i = 0u; i < count; ++i) {
        const uint at = e.dust_offset + i * 32u;
        const float4 cr = asfloat(puffs.Load4(at));
        const float4 cd = asfloat(puffs.Load4(at + 16u));
        const float r2 = cr.w * cr.w;
        const float tc = dot(cr.xyz, dir);
        const float3 across = cr.xyz - dir * tc; // (not |c|^2 - tc^2: that cancels far off)
        const float b2 = dot(across, across);
        if (b2 >= r2) {
            continue;
        }
        const float a = 1.0 - b2 / r2;
        const float h = cr.w * sqrt(a);
        const float s0 = max(-h, -tc);
        const float s1 = min(h, scene_t - tc);
        if (s1 <= s0) {
            continue;
        }
        const float k = 1.0 / r2;
        const float d = cd.w * max(dust_integral(s1, a, k) - dust_integral(s0, a, k), 0.0);
        depth += d;
        tint += cd.rgb * d;
    }
    if (!(depth > 1e-5)) {
        return;
    }
    trans = exp(-min(depth, 60.0));
    const float mu = dot(dir, f.sun_direction.xyz);
    const float phase = (1.0 + 0.5 * mu) / (4.0 * 3.14159265);
    float3 below;
    float3 above;
    ambient_light2(f, float3(0.0, -1.0, 0.0), float3(0.0, 1.0, 0.0), below, above);
    below += flash_light(f, float3(0.0, -1.0, 0.0)); // (lightning's flash: its own light, this frame's)
    above += flash_light(f, float3(0.0, 1.0, 0.0));
    const float3 light = f.sun_light.rgb * (2.0 * phase) + lerp(below, above, 0.6);
    scatter = (tint / depth) * light * (1.0 - trans);
}

float3 apply_dust(Extras e, Frame f, float3 color, float3 dir, float scene_t, inout float through) {
    float trans;
    float3 scatter;
    dust_along(e, f, dir, scene_t, trans, scatter);
    through *= trans;
    return color * trans + scatter;
}

