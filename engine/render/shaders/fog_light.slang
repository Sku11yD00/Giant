// Light in the air (light shafts, and lamps lit in fog): what the sun and
// the lamps give the fog and dust between the camera and what it sees, with
// their shadows, in froxels over the view: k_fog_light_width by
// k_fog_light_height rays through the screen, each marched over
// k_fog_light_slices slices (slice k ends fog_light_far * ((k + 1) / n)^2
// away), the slices side by side across the target as the air over the
// view's are. Each slice holds, from the camera to its end:
//   rgb: the light added on the way: the lamps' in the fog and the dust,
//        and the sun's in the dust, each dimmed by the fog before it;
//   a:   the share of the fog on the way that the sun reaches (1: all).
// Shading (sky_common.slang's fog_light_at, shading_extras.slang's
// clouds_and_fog) darkens the fog by the share in shade and adds the light.
// Open ground in fog is as it was (the share is 1 there).
//
// Every frame from this frame alone (AGENTS.md rule 2): nothing is blended
// over frames and nothing is dithered, so nothing smears or crawls. The
// froxels are coarse instead (shafts are soft), and the screen reads them
// with a linear filter across and between slices.
//
// Layouts: FogLightPush in src/gpu_layout.h.
#include "shading_extras.slang"

struct FogLightPush {
    uint frame;
    uint frame_offset;
    uint extras; // gpu::ResolveExtras: the sun's shadows, the lamps, the sky
    uint extras_offset;
    uint target; // write descriptor
    float dust;  // what the dust in the air scatters, per metre
    uint sun_on; // 1: the sun (or moon) gives light and has shadows
    uint pad;
};
ConstantBuffer<FogLightPush> push : register(b0);

static const float k_dust_g = 0.6; // dust and mist scatter forwards

// The lamps' light at a point in the air (camera-relative), scattered
// evenly: the sum of what each gives there, with its shadow.
float3 lamps_in_air(Extras e, Frame f, float2 position, float3 p, float view_z) {
    float3 sum = float3(0.0, 0.0, 0.0);
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_light = lamp.position - p;
        const float d2 = dot(to_light, to_light);
        if (d2 >= lamp.range * lamp.range || d2 < 1e-8) {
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
        sum += lamp.color * falloff;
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
    const float2 uv = (float2(id.xy) + 0.5) / float2(k_fog_light_width, k_fog_light_height);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 dir = safe_normalize(f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz, float3(0.0, 0.0, -1.0));
    const float3 eye = eye_of(f);
    const float2 position = uv * float2(f.width, f.height);
    const float forward = -dot(f.view_rows[2].xyz, dir);
    // A froxel's width a metre away (the wider way).
    const float spread = 2.0 / max(min(f.p00 * float(k_fog_light_width), f.p11 * float(k_fog_light_height)), 1e-6);
    const bool sun_on = push.sun_on != 0u;
    const bool lamps_on = e.local.count != 0u;
    const float sun_phase = hg_phase(dot(dir, s.sun_direction), k_dust_g);
    const float n = float(k_fog_light_slices);
    const float far_end = max(s.fog_light_far, 1.0);
    float3 light = float3(0.0, 0.0, 0.0);
    float depth = 0.0;  // the fog's optical depth so far
    float lit = 0.0;    // the fog on the way the sun reaches,
    float weight = 0.0; // of all of it (as much as comes through to the camera)
    float from = 0.0;
    for (uint k = 0; k < k_fog_light_slices; ++k) {
        const float end = (float(k) + 1.0) / n;
        const float to = far_end * end * end;
        const float ds = to - from;
        const float t = from + 0.5 * ds;
        const float3 p = eye + dir * t;
        const float fog = fog_density_at(s, p.y);
        const float through = exp(-min(depth + fog * (0.5 * ds), 80.0));
        float sun = 1.0;
        if (sun_on) {
            sun = sun_in_air(e.shadows, p, t * spread);
        }
        // (With no fog the share is the plain average along the ray.)
        const float w = (through * fog + 1e-7) * ds;
        weight += w;
        lit += w * sun;
        float3 in_light = float3(0.0, 0.0, 0.0);
        if (lamps_on) {
            in_light = lamps_in_air(e, f, position, p, t * forward) * (fog + push.dust);
        }
        if (sun_on && push.dust > 0.0) {
            in_light += s.sun_light * (sun * cloud_shadow(s, p) * sun_phase * push.dust);
        }
        light += in_light * (through * ds);
        depth += fog * ds;
        from = to;
        const uint2 at = uint2(k * k_fog_light_width + id.x, id.y);
        write_texture(push.target)[at] = float4(min(light, float3(60000.0, 60000.0, 60000.0)), lit / weight);
    }
}
