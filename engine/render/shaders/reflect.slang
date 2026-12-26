// Finishes shading (resolve.slang): sharp reflections from the screen on
// glossy pixels, added to the light before exposure (rgba16_float, a as
// shading's), which post.slang then exposes and tone maps.
//
// Screen reflections: a ray along the mirror direction against this
// frame's depth buffer; where it hits, the light there in this frame's
// radiance takes the place of the reflected light shading used (a voxel
// cone's, or the hemisphere's), faded out at the screen's edges and for
// rays coming back at the camera. Nothing from earlier frames is used.
//
// Blurry reflections (push.blur levels): a rough surface reflects a cone,
// as wide as its highlight (the voxel cone's width: roughness squared).
// Where the ray lands the cone is so many pixels across, and the light is
// read from this frame's radiance halved that many times (push.levels,
// made just before: lit texels only, alpha their share), between two
// levels. A mirror-smooth surface reads the radiance itself, as before.
// A ray that goes on into the open past a thing's outline still gathers
// the part of its cone that thing fills, from the levels where it ended,
// so a blurred reflection is soft on both sides of its outline. Rays of
// rougher surfaces (over 0.3) take half the steps: their blur hides it.
//
// Layout: ReflectPush in src/gpu_layout.h.
#include "common.slang"
#include "screen_trace.slang"

struct ReflectPush {
    uint frame;
    uint frame_offset;
    uint radiance; // rgba16_float, before exposure; a: 1 to tone map, 0 as it is
    uint gloss;    // rg32_uint: x the reflection's weight (10:10:10; 0: none), y the normal (octahedral, 13:13) and roughness (6 bits)
    uint fallback; // rgba16_float: the reflected light shading used
    uint depth;    // the scene depth (reverse-Z)
    uint on;       // 1: trace screen reflections
    uint blur;     // levels of blurred radiance (0: all sharp)
    // (Each its own field: an array in a constant buffer puts every element on a 16-byte row,
    // which is not how gpu_layout.h packs them.)
    uint level0;
    uint level1;
    uint level2;
    uint level3;
    uint level4;
    uint level5;
    uint first; // the frame's halvings down to the screen's pixels: level0 is halved once more
    uint pad;
};
ConstantBuffer<ReflectPush> push : register(b0);

[shader("vertex")]
float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

float3 unpack_octahedral(uint packed) {
    const float2 q = float2(float(packed & 8191u), float((packed >> 13) & 8191u)) / 8191.0 * 2.0 - 1.0;
    float3 n = float3(q, 1.0 - abs(q.x) - abs(q.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return safe_normalize(n, float3(0.0, 1.0, 0.0));
}

// The light a cone `across` pixels wide at pixel `px` gathers: rgb times
// the share of it lit, and that share in a (1 for a lit pixel read sharp).
float4 seen_light(Texture2D<float4> radiance, Frame f, int2 px, float across) {
    const float4 sharp = radiance.Load(int3(px, 0));
    const float4 lit = float4(sharp.rgb * saturate(sharp.a), saturate(sharp.a));
    // A level's texels are 2^(level + 1) of the screen's pixels, spread over about twice that by its taps
    // (half a level finer than the cone's width: about a highlight's spread).
    const float level = min(log2(max(across, 1.0)) - 1.5 - float(push.first), float(push.blur) - 1.0);
    if (push.blur == 0u || level <= -1.0) {
        return lit;
    }
    const SamplerState clamped = get_sampler(k_sampler_linear_clamp);
    const uint levels[6] = { push.level0, push.level1, push.level2, push.level3, push.level4, push.level5 };
    const float2 uv = (float2(px) + 0.5) / float2(f.width, f.height);
    const uint lower = uint(max(floor(level), 0.0));
    const float4 fine = level < 0.0 ? lit : read_texture(levels[lower]).SampleLevel(clamped, uv, 0.0);
    const uint upper = level < 0.0 ? 0u : min(lower + 1u, push.blur - 1u);
    const float4 coarse = read_texture(levels[upper]).SampleLevel(clamped, uv, 0.0);
    return lerp(fine, coarse, level < 0.0 ? level + 1.0 : level - float(lower));
}

[shader("pixel")]
float4 ps_main(float4 position : SV_Position) : SV_Target {
    const int2 pixel = int2(position.xy);
    Texture2D<float4> radiance = read_texture(push.radiance);
    const float4 shaded = radiance.Load(int3(pixel, 0));
    if (shaded.a <= 0.0) {
        return float4(shaded.rgb, 0.0); // the background and debug views, as they are
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    float3 color = shaded.rgb;
    if (push.on != 0) {
        const uint2 gloss = read_texture_uint2(push.gloss).Load(int3(pixel, 0));
        const float d = read_texture_float(push.depth).Load(int3(pixel, 0));
        if (gloss.x != 0u && d > 0.0) {
            const float3 weight =
                float3(float(gloss.x & 1023u), float((gloss.x >> 10) & 1023u), float((gloss.x >> 20) & 1023u)) / 1023.0;
            const float3 n = unpack_octahedral(gloss.y);
            // The point, from the depth: camera-relative.
            const float2 ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
            const float3 world = (f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz) * (f.near_plane / d);
            const float3 v = safe_normalize(-world, n);
            const float3 r = reflect(-v, n);
            // Off the surface by a couple of pixels, so it does not hit itself.
            const float pixel_size = length(world) * 2.0 / max(f.p11 * f.height, 1e-6);
            int2 hit_px;
            float trust;
            int2 end_px;
            float end_t;
            float end_trust;
            const float rough = push.blur != 0u ? float(gloss.y >> 26) / 63.0 : 0.0;
            const float cone_tan = min(rough * rough, 0.577); // (the voxel cone's)
            const bool coarse = rough > 0.3;
            const float3 from = world + n * (2.0 * pixel_size);
            const bool met = screen_ray_steps(f, read_texture_float(push.depth), from, r, coarse ? k_ssr_steps / 2 : k_ssr_steps,
                                              coarse ? 4u : k_ssr_refine, hit_px, trust, end_px, end_t, end_trust);
            const float pixel_tan = 2.0 / max(f.p11 * f.height, 1e-6);
            if (met && trust > 0.0) {
                // How wide the highlight's cone is where the ray lands, in pixels there.
                float across = 0.0;
                if (push.blur != 0u) {
                    const float hd = read_texture_float(push.depth).Load(int3(hit_px, 0));
                    const float2 hit_ndc = float2((float(hit_px.x) + 0.5) / f.width * 2.0 - 1.0, 1.0 - (float(hit_px.y) + 0.5) / f.height * 2.0);
                    const float3 hit = (f.ray_x.xyz * hit_ndc.x + f.ray_y.xyz * hit_ndc.y + f.ray_z.xyz) * (f.near_plane / max(hd, 1e-9));
                    across = 2.0 * cone_tan * length(hit - world) / max(length(hit) * pixel_tan, 1e-6);
                }
                const float4 seen = seen_light(radiance, f, hit_px, across);
                if (seen.a > 0.0) { // lit surfaces (not the background), by their share of the cone
                    const float3 used = read_texture(push.fallback).Load(int3(pixel, 0)).rgb;
                    color += weight * trust * (seen.rgb - used * seen.a);
                }
            } else if (!met) {
                // A near-mirror's ray into the open (a puddle, still water seen off the ground):
                // the sky where the screen shows it along the same direction (it is as far as
                // the sky is from the camera too), clouds and all; else the hemisphere's light,
                // which has no clouds, no sunset, no sun. The screen's own sky pixels only (a
                // surface there stood in front of it from the camera, not from here). Not the
                // sun's or the moon's disc: shading's highlight is the sun's mirror image already.
                float sky_share = 0.0;
                const float mirror_rough = float(gloss.y >> 26) / 63.0;
                const float4 clip = f.view_proj[0] * r.x + f.view_proj[1] * r.y + f.view_proj[2] * r.z;
                if (mirror_rough < 0.12 && r.y > 0.0 && clip.w > 1e-4) {
                    const float2 at = clip.xy / clip.w;
                    const float2 px = float2((at.x * 0.5 + 0.5) * f.width, (0.5 - at.y * 0.5) * f.height);
                    const float edge = min(min(px.x, f.width - px.x) / f.width, min(px.y, f.height - px.y) / f.height);
                    const float sharp = 1.0 - saturate((mirror_rough - 0.08) / 0.04);
                    const float off_disc = 1.0 - smoothstep(0.9995, 0.99995, dot(r, f.sun_direction.xyz));
                    const float fade = saturate(edge * 12.0) * sharp * off_disc;
                    if (fade > 0.0) {
                        const int2 q = clamp(int2(px), int2(0, 0), int2(int(f.width) - 1, int(f.height) - 1));
                        if (read_texture_float(push.depth).Load(int3(q, 0)) <= 0.0) {
                            const float across = 2.0 * cone_tan / max(pixel_tan, 1e-6);
                            const float4 seen = seen_light(radiance, f, q, across);
                            if (seen.a > 0.0) {
                                const float3 used = read_texture(push.fallback).Load(int3(pixel, 0)).rgb;
                                sky_share = fade * seen.a;
                                color += weight * sky_share * (seen.rgb / seen.a - used);
                            }
                        }
                    }
                }
                // (Else, or for the share the sky did not give:)
                if (end_trust > 0.0 && push.blur != 0u && sky_share < 0.999) {
                    // Into the open: what of its cone the things round where it ended fill (none of a
                    // narrow cone's: the pixel there is not what the ray met).
                    const float3 end = from + r * end_t;
                    const float across = 2.0 * cone_tan * end_t / max(length(end) * pixel_tan, 1e-6);
                    const float wide = across / float(1u << push.first); // (in the screen's pixels)
                    if (wide > 3.0) {
                        const float4 seen = seen_light(radiance, f, end_px, across);
                        const float3 used = read_texture(push.fallback).Load(int3(pixel, 0)).rgb;
                        color += weight * (end_trust * saturate(wide - 3.0) * (1.0 - sky_share)) * (seen.rgb - used * seen.a);
                    }
                }
            }
        }
    }
    return float4(min(max(color, float3(0.0, 0.0, 0.0)), float3(60000.0, 60000.0, 60000.0)), 1.0);
}
