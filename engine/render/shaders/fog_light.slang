// Light in the air (light shafts, and lamps lit in fog): what the sun and
// the lamps give the fog and dust between the camera and what it sees, with
// their shadows, in froxels over the view: k_fog_light_width by
// k_fog_light_height rays through the screen, each marched over
// k_fog_light_slices slices (slice k ends fog_light_far * ((k + 1) / n)^2
// away), the slices side by side across the target as the air over the
// view's are. Each slice holds, from the camera to its end:
//   rgb: the light added on the way: the lamps' in the fog and the dust,
//        and the sun's in the dust, each dimmed by the fog before it;
//   a:   the share of the fog on the way that the sun reaches (1: all);
//        with the camera under the ground, the share over the land.
// and, in the target's lower half, with the weather's haze kept out of closed
// rooms (air_shelter.slang: a room's air is left out of all the above but the
// dust's part):
//   r:   the share of the fog on the way that would be in them.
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
    uint land_on;    // 1: the camera is under the ground: `a` is the share of the fog over the land instead
    uint glows;      // what glows (src/glow_lights.h), binned as the lamps are (LocalLights; glow_count 0: none)
    uint glow_count;
    uint glow_offset;
    uint glow_cluster_offset;
    uint glow_entry_offset;
};
ConstantBuffer<FogLightPush> push : register(b0);

static const float k_dust_g = 0.6; // dust and mist scatter forwards

// How far from under a roof what glows is, each light of it (air_open at the light): the same for all of a group's
// rays and steps, so looked up once for them.
static const uint k_most_glows = 512; // (src/glow_lights.h's k_max_glow_lights)
groupshared float g_glow_open[k_most_glows];

// The lamps' light along a stretch of a ray through the air (from `from`
// to `to` metres along `dir` from `eye`), scattered evenly: each lamp's
// inverse square summed along the stretch in closed form (a sample at its
// middle would swell and fall as the stretch slides past a lamp), with its
// reach, cone and shadow as at the stretch's point nearest the lamp.
// `open`: how far from under a roof the air is there (air_open), for lights with no shadow of their own: one in
// a closed room lights the air of rooms, one in the street the street's (below 0: any).
float3 lamps_in_air(LocalLights ls, float open, Frame f, float2 position, float3 eye, float3 dir, float from, float to, float view_z) {
    float3 sum = float3(0.0, 0.0, 0.0);
    ByteAddressBuffer b = read_buffer(ls.buffer);
    const uint2 listed = light_cluster(ls, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(ls.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, ls.lights + index * k_light_bytes);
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
        if (open >= 0.0) {
            reach *= 1.0 - abs(open - g_glow_open[min(index, k_most_glows - 1u)]);
        }
        if (lamp.shadow != 0u && ls.atlas_on != 0u) {
            reach *= light_shadow(ls, b, lamp, p, l);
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
void cs_fog_light(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const Extras e = load_extras(push.extras, push.extras_offset);
    const Sky s = load_sky(e.sky_params, e.sky_params_offset);
    const float3 eye = eye_of(f);
    const bool shelter = s.shelter.w >= 0.0;
    const float camera_open = shelter ? air_open(s, float3(0.0, 0.0, 0.0), 1.0) : 1.0;
    if (shelter) {
        for (uint g = lane; g < min(push.glow_count, k_most_glows); g += 64u) {
            const float3 at = asfloat(read_buffer(push.glows).Load3(push.glow_offset + g * k_light_bytes));
            g_glow_open[g] = air_open(s, at - eye, camera_open);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= k_fog_light_width || id.y >= k_fog_light_height) {
        return;
    }
    const float2 grid = float2(k_fog_light_width, k_fog_light_height);
    const float2 uv = (float2(id.xy) + 0.5) / grid;
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 dir = safe_normalize(f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz, float3(0.0, 0.0, -1.0));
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
    LocalLights glows = e.local;
    glows.buffer = push.glows;
    glows.count = push.glow_count;
    glows.lights = push.glow_offset;
    glows.clusters = push.glow_cluster_offset;
    glows.entries = push.glow_entry_offset;
    glows.atlas_on = 0u;
    const float sun_phase = hg_phase(dot(dir, s.sun_direction), k_dust_g);
    float inside = 0.0; // (the share of the fog so far in closed rooms)
    const float n = float(k_fog_light_slices);
    const float far_end = max(s.fog_light_far, 1.0);
    float3 light = float3(0.0, 0.0, 0.0);
    float depth = 0.0;  // the fog's optical depth so far
    float clear_depth = 0.0; // (of it, what is not in closed rooms)
    float lit = 0.0;    // the fog on the way the sun reaches,
    float weight = 0.0; // of all of it (as much as comes through to the camera)
    float share = 1.0;
    LandMap land;
    land.buffer = push.land;
    land.offset = push.land_offset;
    land.corner = float2(push.land_x, push.land_z);
    land.on = push.land_on != 0u;
    float out_over = 0.0; // (under the ground: whether the last slice was over the land)
    float from = 0.0;
    float3 glow = float3(0.0, 0.0, 0.0); // (what glows gives the air, a metre of it: over two slices at a time)
    [loop] for (uint k = 0; k < k_fog_light_slices; ++k) {
        const float end = (float(k) + 1.0) / n;
        const float to = far_end * end * end;
        // (Past what the froxel shows, or through fog nothing comes back through: as it was there.)
        if (from <= end_at && clear_depth < 12.0) {
            const float ds = to - from;
            const float t = from + 0.5 * ds;
            const float3 p = eye + dir * t;
            const float fog = fog_density_at(s, p);
            // The dust thins out as the haze does past 3 km over the weather's ground level (a scene
            // on high ground keeps its dust): from tens of km up the same dust as on the ground lit
            // the black of space a tan haze.
            const float dust = push.dust * exp(-clamp((s.cam_alt - s.fog_floor + p.y - 3000.0) / k_mie_height, 0.0, 80.0));
            float sun = 1.0;
            if (land.on) {
                float over;
                if (over_land(land, p, over)) {
                    out_over = saturate(0.5 + over);
                }
            }
            // (Not in a closed room, nor under the ground.)
            const float open = shelter ? air_open(s, p, camera_open) : 1.0;
            const float fog_here = fog * (shelter ? open * (land.on ? lerp(1.0, out_over, saturate(s.under)) : 1.0) : 1.0);
            const float through = exp(-(clear_depth + fog_here * (0.5 * ds)));
            if (sun_on) {
                // (As wide as the slice is long too: a shadow finer than the slice would flicker as it slides.)
                sun = sun_in_air(e.shadows, p, max(t * spread, 0.5 * ds));
            }
            // (With no fog the share is the plain average along the ray.)
            const float w = (through * fog_here + 1e-7) * ds;
            weight += w;
            lit += w * (land.on ? out_over : sun);
            share = lit / weight;
            float3 in_light = float3(0.0, 0.0, 0.0);
            // (The lamps, then what glows: the same code for both, once in the shader.)
            const bool pair = (k & 1u) == 0u && glows.count != 0u;
            const float past = (float(k) + 2.0) / n;
            const float pair_to = far_end * past * past;
            [loop] for (uint which = lamps_on ? 0u : 1u; which < (pair ? 2u : 1u); ++which) {
                const bool glowing = which == 1u;
                const float3 given = lamps_in_air(glowing ? glows : e.local, glowing && shelter ? open : -1.0, f, position, eye, dir, from, glowing ? pair_to : to,
                                                  (glowing ? 0.5 * (from + pair_to) : t) * forward);
                if (glowing) {
                    glow = given / (pair_to - from);
                } else {
                    in_light += given;
                }
            }
            in_light = (in_light + glow * ds) * (fog_here + dust);
            if (sun_on && dust > 0.0) {
                in_light += s.sun_light * (sun * cloud_shadow(s, p) * sun_phase * dust * ds);
            }
            light += in_light * through;
            depth += fog * ds;
            clear_depth += fog_here * ds;
            // (No fog met yet: none of it is in a room. A weather zone's, met further on, is measured
            // a little otherwise by zone_fog_at, which would then lose what it has before that.)
            inside = depth > 1e-9 ? saturate(1.0 - clear_depth / depth) : 0.0;
        }
        from = to;
        const uint2 at = uint2(k * k_fog_light_width + id.x, id.y);
        write_texture(push.target)[at] = float4(min(light, float3(60000.0, 60000.0, 60000.0)), share);
        if (shelter) {
            write_texture(push.target)[at + uint2(0u, k_fog_light_height)] = float4(inside, 0.0, 0.0, 0.0);
        }
    }
}
