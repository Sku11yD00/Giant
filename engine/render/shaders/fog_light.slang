// Light in the air (light shafts, and lamps lit in fog): what the sun and
// the lamps give the fog and dust between the camera and what it sees, with
// their shadows, in froxels over the view: k_fog_light_width by
// k_fog_light_height rays through the screen, each marched over
// k_fog_light_slices slices (slice k ends fog_light_far * ((k + 1) / n)^2
// away), the slices side by side across the target as the air over the
// view's are. Each slice holds, from the camera to its end:
//   rgb: the light added on the way: the lamps' in the fog and the dust,
//        and the sun's in the dust, each dimmed by the fog before it;
//   a:   the share of the fog's light on the way that gets there (1: all):
//        the sun's own part of it (fog_sun_share) where the sun reaches, the
//        sky's where the air is open to it (air_shelter.slang: not in a closed
//        room); with the camera under the ground, over the land alone.
// Shading (sky_common.slang's fog_light_at, shading_extras.slang's
// clouds_and_fog) darkens the fog by the share in shade and adds the light.
// Open ground in fog is as it was (the share is 1 there). A ray stops at
// the furthest thing its froxel shows (the slices past it hold what it had
// there), so nothing is looked up under the ground or behind a wall.
//
// Every frame from this frame alone (AGENTS.md rule 2): nothing is blended
// over frames and nothing is dithered, so nothing smears or crawls. The
// froxels are coarse instead (shafts are soft), and the screen reads them
// with a linear filter across and between slices.
//
// Layouts: FogLightPush in src/gpu_layout.h.
#include "shading_extras.slang"
#include "land_map.slang"

struct FogLightPush {
    uint frame;
    uint frame_offset;
    uint extras; // gpu::ResolveExtras: the sun's shadows, the lamps, the sky
    uint extras_offset;
    uint target; // write descriptor
    float dust;  // what the dust in the air scatters, per metre
    uint sun_on; // 1: the sun (or moon) gives light
    uint depth;  // read descriptor: the frame's depth
    uint land;   // the land's heights round the camera (LandMap; land_on 0: none)
    uint land_offset;
    float land_x;
    float land_z;
    uint land_on;    // 1: the camera is under the ground: only the fog over the land is lit
    uint shelter;    // read descriptor: air_shelter.slang's cells (shelter_on 0: none, all open)
    float shelter_x; // their lowest corner, camera-relative
    float shelter_y;
    float shelter_z;
    uint shelter_on;
};
ConstantBuffer<FogLightPush> push : register(b0);

static const float k_dust_g = 0.6; // dust and mist scatter forwards

// How open to the sky the air at a camera-relative point is, 0 to 1. Past the cells: as at their edge
// (a long hall goes on), and open from as far again (a porch 16 m off does not dim the fog behind it).
float air_open(float3 p) {
    if (push.shelter_on == 0u) {
        return 1.0;
    }
    const float side = float(k_shelter_cells);
    const float layers = float(k_shelter_layers);
    const float3 at = p - float3(push.shelter_x, push.shelter_y, push.shelter_z);
    const float3 in_cells = clamp(at, float3(0.5, 0.5, 0.5), float3(side, layers, side) - 0.5);
    const float3 over = abs(at - in_cells);
    const float past = saturate(max(over.x, max(over.y, over.z)) / (side * 0.5));
    if (past >= 1.0) {
        return 1.0;
    }
    const float y = in_cells.y - 0.5;
    const float low = min(floor(y), layers - 2.0);
    Texture2D<float4> cells = read_texture(push.shelter);
    const SamplerState filter = get_sampler(k_sampler_linear_clamp);
    const float2 a = cells.SampleLevel(filter, float2((low * side + in_cells.x) / (side * layers), in_cells.z / side), 0.0).rg;
    const float2 b = cells.SampleLevel(filter, float2(((low + 1.0) * side + in_cells.x) / (side * layers), in_cells.z / side), 0.0).rg;
    const float2 both = lerp(a, b, y - low);
    // (Only cells in walls or the ground about it: nothing to go by, open.)
    const float open = both.g > 0.02 ? saturate(both.r / both.g) : 1.0;
    return lerp(open, 1.0, past);
}

// The lamps' light along a stretch of a ray through the air (from `from`
// to `to` metres along `dir` from `eye`), scattered evenly: each lamp's
// inverse square summed along the stretch in closed form (a sample at its
// middle would swell and fall as the stretch slides past a lamp), with its
// reach, cone and shadow as at the stretch's point nearest the lamp.
float3 lamps_in_air(Extras e, Frame f, float2 position, float3 eye, float3 dir, float from, float to, float view_z) {
    float3 sum = float3(0.0, 0.0, 0.0);
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_lamp = lamp.position - eye;
        const float along = dot(to_lamp, dir);
        const float3 p = eye + dir * clamp(along, from, to);
        const float3 to_light = lamp.position - p;
        const float d2 = dot(to_light, to_light);
        const float r2 = lamp.range * lamp.range;
        if (d2 >= r2 || d2 < 1e-8) {
            continue;
        }
        const float3 l = to_light * rsqrt(d2);
        const float q = d2 / r2;
        const float window = saturate(1.0 - q * q);
        float reach = window * window * light_cone(lamp, l);
        if (reach <= 0.0) {
            continue;
        }
        if (lamp.shadow != 0u && e.local.atlas_on != 0u) {
            reach *= light_shadow(e.local, b, lamp, p, l);
        }
        // The ray passes the lamp `c` away (no nearer than its own size, or a hand's width).
        const float beside2 = max(dot(to_lamp, to_lamp) - along * along, 0.0);
        const float c = sqrt(beside2 + max(lamp.source_radius * lamp.source_radius, 0.01));
        sum += lamp.color * (reach * (atan((to - along) / c) - atan((from - along) / c)) / c);
    }
    return sum * (1.0 / (4.0 * 3.14159265));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_fog_light(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_fog_light_width || id.y >= k_fog_light_height) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const Extras e = load_extras(push.extras, push.extras_offset);
    const Sky s = load_sky(e.sky_params, e.sky_params_offset);
    const float2 grid = float2(k_fog_light_width, k_fog_light_height);
    const float2 uv = (float2(id.xy) + 0.5) / grid;
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 dir = safe_normalize(f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz, float3(0.0, 0.0, -1.0));
    const float3 eye = eye_of(f);
    const float2 position = uv * float2(f.width, f.height);
    const float forward = max(-dot(f.view_rows[2].xyz, dir), 1e-3);
    // The furthest thing the froxel shows (nine pixels of it): the ray's end.
    Texture2D<float> scene = read_texture_float(push.depth);
    float behind = 0.0;
    [unroll] for (uint j = 0; j < 3; ++j) {
        [unroll] for (uint i = 0; i < 3; ++i) {
            const float2 at = (float2(id.xy) + (float2(i, j) + 0.5) / 3.0) / grid * float2(f.width, f.height);
            const float d = scene.Load(int3(int2(min(at, float2(f.width, f.height) - 1.0)), 0));
            behind = max(behind, d > 0.0 ? f.near_plane / d : 3.0e38);
        }
    }
    const float end_at = behind / forward;
    // A froxel's width a metre away (the wider way).
    const float spread = 2.0 / max(min(f.p00 * float(k_fog_light_width), f.p11 * float(k_fog_light_height)), 1e-6);
    const bool sun_on = push.sun_on != 0u;
    const bool lamps_on = e.local.count != 0u;
    const float sun_phase = hg_phase(dot(dir, s.sun_direction), k_dust_g);
    const float sun_part = fog_sun_share(s);
    const float n = float(k_fog_light_slices);
    const float far_end = max(s.fog_light_far, 1.0);
    float3 light = float3(0.0, 0.0, 0.0);
    float depth = 0.0;  // the fog's optical depth so far
    float clear_depth = 0.0; // (of it, what is in the open: the lamps' light comes through that)
    float lit = 0.0;    // the light the fog on the way gets,
    float weight = 0.0; // of all of it (as much as comes through to the camera)
    float share = 1.0;
    LandMap land;
    land.buffer = push.land;
    land.offset = push.land_offset;
    land.corner = float2(push.land_x, push.land_z);
    land.on = push.land_on != 0u;
    float out_over = 0.0; // (under the ground: whether the last slice was over the land)
    float from = 0.0;
    [loop] for (uint k = 0; k < k_fog_light_slices; ++k) {
        const float end = (float(k) + 1.0) / n;
        const float to = far_end * end * end;
        // (Past what the froxel shows, or through fog nothing comes back through: as it was there.)
        if (from <= end_at && depth < 12.0) {
            const float ds = to - from;
            const float t = from + 0.5 * ds;
            const float3 p = eye + dir * t;
            const float fog = fog_density_at(s, p.y);
            // The dust thins out as the haze does past 3 km over the weather's ground level (a scene
            // on high ground keeps its dust): from tens of km up the same dust as on the ground lit
            // the black of space a tan haze.
            const float dust = push.dust * exp(-clamp((s.cam_alt - s.fog_floor + p.y - 3000.0) / k_mie_height, 0.0, 80.0));
            const float through = exp(-(depth + fog * (0.5 * ds)));
            // (The weather's fog is not in a closed room: clouds_and_fog leaves it out, so the lamps there light none.)
            const float open = air_open(p);
            const float fog_here = fog * open;
            const float lamp_through = exp(-(clear_depth + fog_here * (0.5 * ds)));
            float sun = 1.0;
            if (land.on) {
                float over;
                if (over_land(land, p, over)) {
                    out_over = saturate(0.5 + over);
                }
            }
            if (sun_on) {
                // (As wide as the slice is long too: a shadow finer than the slice would flicker as it slides.)
                sun = sun_in_air(e.shadows, p, max(t * spread, 0.5 * ds));
            }
            // (With no fog the share is the plain average along the ray.)
            const float w = (through * fog + 1e-7) * ds;
            weight += w;
            lit += w * (land.on ? out_over : 1.0) * lerp(open, sun, sun_part);
            share = lit / weight;
            float3 in_light = float3(0.0, 0.0, 0.0);
            if (lamps_on) {
                in_light = lamps_in_air(e, f, position, eye, dir, from, to, t * forward) * (fog_here + dust);
            }
            if (sun_on && dust > 0.0) {
                in_light += s.sun_light * (sun * cloud_shadow(s, p) * sun_phase * dust * ds);
            }
            light += in_light * lamp_through;
            depth += fog * ds;
            clear_depth += fog_here * ds;
        }
        from = to;
        const uint2 at = uint2(k * k_fog_light_width + id.x, id.y);
        write_texture(push.target)[at] = float4(min(light, float3(60000.0, 60000.0, 60000.0)), share);
    }
}
