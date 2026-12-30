// The sky's passes (sky_common.slang has the model): the physical sky's
// tables (light scattered many times, the air over the view, the sky's
// light from all round), the sky view table, the clouds' pattern and the
// high clouds' ice (made once), the cloud shadow map and the clouds themselves at half
// resolution, every frame and without history (each
// frame stands alone, AGENTS.md rule 2: the march's start is dithered by a
// fixed pattern, not one that changes per frame).
//
// Layouts: SkyPush and SkyParams in src/gpu_layout.h.
#include "sky_common.slang"
#include "voxel_march.slang"

struct SkyPush {
    uint params; // read descriptor of the SkyParams
    uint params_offset;
    uint frame;
    uint frame_offset;
    uint target; // write descriptor of what the pass fills
    uint target_b; // the clouds' second target
    uint bodies;   // read descriptor and offset of the big bodies over the cover map (Sky::cover_bodies)
    uint bodies_offset;
};
ConstantBuffer<SkyPush> push : register(b0);

// The sky's light per direction from the camera, this frame's sun.
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sky_view(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_sky_view_width || id.y >= k_sky_view_height) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const float2 uv = (float2(id.xy) + 0.5) / float2(k_sky_view_width, k_sky_view_height);
    const float3 dir = sky_view_dir(uv, s.sun_direction);
    // (target_b: whether the ambient table holds last frame's light, for the land under the horizon.)
    const float3 c = sky_radiance(s, dir, max(s.cam_alt, 1.0), (s.atmosphere & 1u) != 0u, push.target_b != 0u);
    write_texture(push.target)[id.xy] = float4(min(c, float3(60000.0, 60000.0, 60000.0)), 1.0);
}

// The weather zones' fog over the view (sky_common.slang zone_fog_at): along each ray of a coarse grid,
// its depth to each mark and what of its light there is a zone's bank. By the ray and the
// zones alone, not by what the ray meets: it runs smoothly from ray to ray over any scene.
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_zone_fog(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_zone_fog_width || id.y >= k_zone_fog_height) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const Frame f = load_frame(push.frame, push.frame_offset);
    const float2 uv = (float2(id.xy) + 0.5) / float2(k_zone_fog_width, k_zone_fog_height);
    const float3 dir = safe_normalize(f.ray_x.xyz * (uv.x * 2.0 - 1.0) + f.ray_y.xyz * (1.0 - uv.y * 2.0) + f.ray_z.xyz, float3(0.0, 0.0, -1.0));
    FogWalk w = fog_walk(s, dir, k_zone_fog_to, s.fall_near);
    float4 last = float4(0.0, 0.0, 0.0, 0.01); // the fog's depth, the share of its light that is a bank's, that by its sun, and how fast it thins with height
    float thins = 0.0;
    [loop] for (uint k = 0u; k < k_zone_fog_marks; ++k) {
        if (last.x < 20.0) { // (else shut: the rest as here)
            const float depth = fog_walk_to(s, dir, w, zone_fog_mark(s, dir, float(k + 1u)));
            // (Its falloff on the mean from the last mark to here; none there: the last one's.)
            last.w = depth - last.x > 1e-6 ? clamp((w.thins_to - thins) / (depth - last.x), 0.0, 10.0) : last.w;
            last.xyz = float3(min(depth, 60000.0), w.lit_to);
            thins = w.thins_to;
        }
        write_texture(push.target)[uint2(k * k_zone_fog_width + id.x, id.y)] = last;
    }
}

// The northern lights by direction (src/aurora_map.h): the sharp map's rows from target_b on, or
// from its size on the soft map under it. A curtain's edge is hard, and one look a texel drew it
// in steps that showed as teeth on a 4K screen: a texel unlike one beside it is the mean of four
// looks across it (the group's own texels and the ring round them are looked at first).
groupshared float g_aurora[324]; // 18 x 18: how bright each is
float3 aurora_texel(Sky s, float2 at, bool soft) {
    const float size = soft ? k_aurora_soft_size : k_aurora_map_size;
    return aurora_light(s, aurora_map_dir(saturate((at - float2(0.0, soft ? k_aurora_map_size : 0.0)) / size)));
}
[shader("compute")]
[numthreads(16, 16, 1)]
void cs_aurora(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 own : SV_GroupThreadID, uint index : SV_GroupIndex) {
    const Sky s = load_sky(push.params, push.params_offset);
    const bool soft = push.target_b >= uint(k_aurora_map_size);
    const float2 corner = float2(group.xy * 16u + uint2(0u, push.target_b)); // the group's first texel
    float3 light = float3(0.0, 0.0, 0.0);
    // This thread's own texel, then (64 of the 256) one of the ring, its corners left out.
    [loop] for (uint turn = 0u; turn < 2u; ++turn) {
        int2 cell = int2(own.xy) + 1;
        if (turn == 1u) {
            if (index >= 64u) {
                break;
            }
            const int along = int(index % 16u) + 1;
            const uint side = index / 16u;
            cell = side == 0u ? int2(along, 0) : (side == 1u ? int2(17, along) : (side == 2u ? int2(along, 17) : int2(0, along)));
        }
        const float3 c = aurora_texel(s, corner + float2(cell) - 0.5, soft);
        g_aurora[cell.y * 18 + cell.x] = c.r + c.g + c.b;
        light = turn == 0u ? c : light;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint here = (own.y + 1u) * 18u + own.x + 1u;
    const float mine = g_aurora[here];
    const float least = min(min(g_aurora[here - 1u], g_aurora[here + 1u]), min(g_aurora[here - 18u], g_aurora[here + 18u]));
    const float most = max(max(g_aurora[here - 1u], g_aurora[here + 1u]), max(g_aurora[here - 18u], g_aurora[here + 18u]));
    if (max(most, mine) - min(least, mine) > 0.1 * max(most, mine) + 0.002) {
        static const float2 k_across[4] = { float2(-0.125, -0.375), float2(0.375, -0.125), float2(0.125, 0.375), float2(-0.375, 0.125) };
        light = float3(0.0, 0.0, 0.0);
        [loop] for (uint look = 0u; look < 4u; ++look) {
            light += aurora_texel(s, corner + float2(own.xy) + 0.5 + k_across[look], soft) * 0.25;
        }
    }
    write_texture(push.target)[id.xy + uint2(0u, push.target_b)] = float4(light, 1.0);
}

// --- The physical sky's tables -----------------------------------------------------

// Light scattered more than once (Hillaire 2020, "A Scalable and
// Production Ready Sky and Atmosphere Rendering Technique"): from a point
// `h` up with the sun at cosine mu_s from the zenith, the light scattered
// once towards it from every way round (evenly, as many orders of
// scattering spread it), and how much of it the air there scatters again
// (f_ms): the orders after sum as a geometric series, L2 / (1 - f_ms).
// Per unit of the sun above the air.
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sky_multi(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_multi_size || id.y >= k_multi_size) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const float2 f = float2(id.xy) / float(k_multi_size - 1); // (multi_uv's inverse)
    const float mu_s = f.x * 2.0 - 1.0;
    const float h = max(f.y * f.y * k_atmosphere_top, 1.0);
    const float3 sun = float3(sqrt(saturate(1.0 - mu_s * mu_s)), mu_s, 0.0);
    const float uniform_phase = 1.0 / (4.0 * k_pi_sky);
    float3 second = float3(0.0, 0.0, 0.0);
    float3 again = float3(0.0, 0.0, 0.0);
    const uint rings = 8;  // directions: even in the cosine up and round
    const uint around = 8;
    const uint steps = 20;
    for (uint a = 0; a < rings; ++a) {
        const float cos_t = 1.0 - 2.0 * (float(a) + 0.5) / float(rings);
        const float sin_t = sqrt(saturate(1.0 - cos_t * cos_t));
        for (uint b = 0; b < around; ++b) {
            const float phi = 2.0 * k_pi_sky * (float(b) + 0.5) / float(around);
            const float3 d = float3(sin_t * cos(phi), cos_t, sin_t * sin(phi));
            const float2 top = sphere_hits(h, k_atmosphere_top, d.y);
            const float2 ground = sphere_hits(h, 0.0, d.y);
            const bool hits = ground.x > 0.0;
            const float far_end = hits ? min(max(top.y, 0.0), ground.x) : max(top.y, 0.0);
            const float ds = far_end / float(steps);
            float3 depth = float3(0.0, 0.0, 0.0);
            float3 lum = float3(0.0, 0.0, 0.0);
            float3 scattered = float3(0.0, 0.0, 0.0);
            for (uint i = 0; i < steps; ++i) {
                const float hh = height_at(h, d * ((float(i) + 0.5) * ds));
                const float rho_r = exp(-max(hh, 0.0) / k_rayleigh_height);
                const float rho_m = exp(-max(hh, 0.0) / k_mie_height);
                const float3 sigma_s = k_rayleigh * rho_r + k_mie * s.haze * rho_m;
                const float3 ext = air_extinction(hh, s.haze);
                const float3 through = exp(-(depth + ext * (0.5 * ds)));
                lum += through * sun_transmittance(hh, sun, s.haze) * sigma_s * (uniform_phase * ds);
                scattered += through * sigma_s * ds;
                depth += ext * ds;
            }
            if (hits) {
                // The sunlit ground under it gives back its share.
                lum += exp(-depth) * sun_transmittance(0.0, sun, s.haze) * (saturate(mu_s) * k_ground_albedo / k_pi_sky);
            }
            second += lum;
            again += scattered;
        }
    }
    const float count = float(rings * around);
    second /= count;
    again /= count;
    const float3 psi = second / max(1.0 - again, float3(1e-3, 1e-3, 1e-3));
    write_texture(push.target)[id.xy] = float4(psi, 1.0);
}

// The air over the view: from each of k_aerial_size^2 rays through the
// screen, the light scattered in and what comes through, out to the end
// of each slice (slice k ends aerial_far * ((k + 1) / n)^2 away), the
// slices side by side across the targets (the light; what comes through,
// by colour). Two steps a slice.
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sky_aerial(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_aerial_size || id.y >= k_aerial_size) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const Frame f = load_frame(push.frame, push.frame_offset);
    const float n = float(k_aerial_size);
    const float2 uv = (float2(id.xy) + 0.5) / n;
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float3 dir = safe_normalize(f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz, float3(0.0, 0.0, -1.0));
    const float alt = max(s.cam_alt, 1.0);
    const float mu = dot(dir, s.sun_direction);
    const float pr = rayleigh_phase(mu);
    const float pm = hg_phase(mu, k_mie_g);
    const bool multi = (s.atmosphere & 1u) != 0u;
    const float far_end = max(s.aerial_far, 1.0);
    float3 sum = float3(0.0, 0.0, 0.0);
    float3 depth = float3(0.0, 0.0, 0.0);
    float from = 0.0;
    for (uint k = 0; k < k_aerial_size; ++k) {
        const float e = (float(k) + 1.0) / n;
        const float to = far_end * e * e;
        const float ds = (to - from) * 0.5;
        for (uint j = 0; j < 2; ++j) {
            const float t = from + (float(j) + 0.5) * ds;
            const float h = height_at(alt, dir * t);
            const float3 ext = air_extinction(h, s.haze);
            sum += exp(-(depth + ext * (0.5 * ds))) * air_scattering(s, h, pr, pm, multi) * ds;
            depth += ext * ds;
        }
        from = to;
        const float3 through = exp(-depth);
        const float3 light = min(sum * s.sun_top, float3(60000.0, 60000.0, 60000.0));
        const uint2 at = uint2(k * k_aerial_size + id.x, id.y);
        write_texture(push.target)[at] = float4(light, 1.0);
        write_texture(push.target_b)[at] = float4(through, 1.0);
    }
}

// The sky's light from all round, for surfaces' ambient light (common.slang's
// ambient_light) and the sky's other lighting (sky_light_of): the sky view
// table over the upper half; under the clouds, as they cover the sky, their
// deck (grey, even: the clear sky's light and half the sunlight the clouds
// take out); below, the ground lit by the sun and that sky. In the dusk
// (the sun 7 to 10 degrees under the horizon) it goes over to the flat
// sky_light and ground_light (the night's, from the moon and stars: with
// the moon as the light, s.moon, they are all of it). Projected onto 9
// spherical harmonics, convolved with the cosine and over pi (so a
// surface's diffuse light is its albedo times the sum). One group: 1024
// directions even over the sphere, 16 a thread.
groupshared float3 g_up[64];
groupshared float3 g_sh[9 * 64];

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_sky_ambient(uint tid : SV_GroupIndex) {
    const Sky s = load_sky(push.params, push.params_offset);
    const float clouded = (s.flags & 1u) != 0u ? saturate(s.cloud_cover) : 0.0;
    const float day = 1.0 - sky_night(s);
    const uint rings = 32;
    const uint around = 32;
    const float solid = 4.0 * k_pi_sky / float(rings * around);
    // The clear sky's light on flat ground.
    float3 up = float3(0.0, 0.0, 0.0);
    for (uint m = 0; m < 16u; ++m) {
        const uint k = tid * 16u + m;
        const float cos_t = 1.0 - 2.0 * (float(k / around) + 0.5) / float(rings);
        if (cos_t > 0.0) {
            const float sin_t = sqrt(saturate(1.0 - cos_t * cos_t));
            const float phi = 2.0 * k_pi_sky * (float(k % around) + 0.5) / float(around);
            const float3 d = float3(sin_t * cos(phi), cos_t, sin_t * sin(phi));
            up += sample_sky(s, d) * (cos_t * solid);
        }
    }
    g_up[tid] = up;
    GroupMemoryBarrierWithGroupSync();
    float3 clear = float3(0.0, 0.0, 0.0);
    for (uint i = 0; i < 64u; ++i) {
        clear += g_up[i];
    }
    const float3 lum = float3(0.2126, 0.7152, 0.0722);
    const float shade = clouded > 0.0 ? 1.0 - 0.65 * clouded * saturate(s.cloud_density) : 1.0;
    const float3 sun_on_ground = s.sun_light * max(s.sun_direction.y, 0.0);
    const float deck_value = dot(clear + sun_on_ground * (0.5 * (1.0 - shade)), lum) / k_pi_sky;
    const float3 deck = float3(deck_value, deck_value, deck_value);
    // (Through dust all of it comes in the dust's colour.)
    const float dust = dust_overhead(s);
    const float3 from_above = dusty(s, lerp(clear, deck * k_pi_sky, clouded), dust);
    const float3 ground = lerp(s.ground_light, (sun_on_ground * shade + from_above) * (k_ground_albedo / k_pi_sky), day);
    // Projected.
    float3 c0 = float3(0.0, 0.0, 0.0);
    float3 c1 = c0;
    float3 c2 = c0;
    float3 c3 = c0;
    float3 c4 = c0;
    float3 c5 = c0;
    float3 c6 = c0;
    float3 c7 = c0;
    float3 c8 = c0;
    for (uint m = 0; m < 16u; ++m) {
        const uint k = tid * 16u + m;
        const float cos_t = 1.0 - 2.0 * (float(k / around) + 0.5) / float(rings);
        const float sin_t = sqrt(saturate(1.0 - cos_t * cos_t));
        const float phi = 2.0 * k_pi_sky * (float(k % around) + 0.5) / float(around);
        const float3 d = float3(sin_t * cos(phi), cos_t, sin_t * sin(phi));
        const float3 sky = lerp(s.sky_light, dusty(s, lerp(sample_sky(s, d), deck, clouded), dust), day);
        const float3 l = (cos_t > 0.0 ? sky : ground) * solid;
        c0 += l * sh_basis(d, 0u);
        c1 += l * sh_basis(d, 1u);
        c2 += l * sh_basis(d, 2u);
        c3 += l * sh_basis(d, 3u);
        c4 += l * sh_basis(d, 4u);
        c5 += l * sh_basis(d, 5u);
        c6 += l * sh_basis(d, 6u);
        c7 += l * sh_basis(d, 7u);
        c8 += l * sh_basis(d, 8u);
    }
    g_sh[0u * 64u + tid] = c0;
    g_sh[1u * 64u + tid] = c1;
    g_sh[2u * 64u + tid] = c2;
    g_sh[3u * 64u + tid] = c3;
    g_sh[4u * 64u + tid] = c4;
    g_sh[5u * 64u + tid] = c5;
    g_sh[6u * 64u + tid] = c6;
    g_sh[7u * 64u + tid] = c7;
    g_sh[8u * 64u + tid] = c8;
    GroupMemoryBarrierWithGroupSync();
    if (tid < 9u) {
        float3 sum = float3(0.0, 0.0, 0.0);
        for (uint i = 0; i < 64u; ++i) {
            sum += g_sh[tid * 64u + i];
        }
        // The cosine's convolution over pi: 1 (band 0), 2/3 (band 1), 1/4 (band 2).
        const float band = tid == 0u ? 1.0 : (tid < 4u ? 2.0 / 3.0 : 0.25);
        write_texture(push.target)[uint2(tid, 0u)] = float4(clamp(sum * band, float3(-60000.0, -60000.0, -60000.0),
                                                                  float3(60000.0, 60000.0, 60000.0)), 1.0);
    }
}

// --- The clouds' pattern: tiling noise, made once -------------------------------

uint hash2(uint2 p, uint seed) {
    uint h = p.x * 0x8da6b343u ^ p.y * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return h;
}

float hash_unit(uint2 p, uint seed) { return float(hash2(p, seed) >> 8) / 16777216.0; }

// Value noise that repeats every `period` lattice cells across the unit square.
float tiling_noise(float2 uv, uint period, uint seed) {
    const float2 x = uv * float(period);
    const float2 i = floor(x);
    const float2 f = x - i;
    const float2 w = f * f * (3.0 - 2.0 * f);
    const uint2 c = uint2(int2(i)) % period;
    const uint2 n = (c + 1u) % period;
    const float a = hash_unit(c, seed);
    const float b = hash_unit(uint2(n.x, c.y), seed);
    const float d = hash_unit(uint2(c.x, n.y), seed);
    const float e = hash_unit(n, seed);
    return lerp(lerp(a, b, w.x), lerp(d, e, w.x), w.y);
}

float tiling_fbm(float2 uv, uint period, uint seed, uint octaves) {
    float sum = 0.0;
    float amp = 0.5;
    float total = 0.0;
    uint p = period;
    for (uint o = 0; o < octaves; ++o) {
        sum += tiling_noise(uv, p, seed + o * 17u) * amp;
        total += amp;
        amp *= 0.5;
        p *= 2u;
    }
    return sum / total;
}

// Cellular noise (1 at a cell's point, falling off): puffy, round shapes.
float tiling_cells(float2 uv, uint period, uint seed) {
    const float2 x = uv * float(period);
    const float2 i = floor(x);
    const float2 f = x - i;
    float nearest = 1.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int2 cell = int2(i) + int2(dx, dy);
            const uint2 wrapped = uint2((cell + int(period) * 4) % int(period));
            const float2 spot = float2(hash_unit(wrapped, seed), hash_unit(wrapped, seed + 101u));
            const float2 d = float2(dx, dy) + spot - f;
            nearest = min(nearest, dot(d, d));
        }
    }
    return saturate(1.0 - sqrt(nearest));
}

// The same in 3D: value noise and cells that repeat every `period` cells
// across the unit cube (the clouds' billows).
uint hash3(uint3 p, uint seed) { return hash2(uint2(p.x ^ (p.z * 0x9e3779b9u), p.y), seed); }
float hash3_unit(uint3 p, uint seed) { return float(hash3(p, seed) >> 8) / 16777216.0; }

float tiling_noise3(float3 uvw, uint period, uint seed) {
    const float3 x = uvw * float(period);
    const float3 i = floor(x);
    const float3 f = x - i;
    const float3 w = f * f * (3.0 - 2.0 * f);
    const uint3 c = uint3(int3(i)) % period;
    const uint3 n = (c + 1u) % period;
    const float a0 = lerp(hash3_unit(c, seed), hash3_unit(uint3(n.x, c.y, c.z), seed), w.x);
    const float a1 = lerp(hash3_unit(uint3(c.x, n.y, c.z), seed), hash3_unit(uint3(n.x, n.y, c.z), seed), w.x);
    const float b0 = lerp(hash3_unit(uint3(c.x, c.y, n.z), seed), hash3_unit(uint3(n.x, c.y, n.z), seed), w.x);
    const float b1 = lerp(hash3_unit(uint3(c.x, n.y, n.z), seed), hash3_unit(n, seed), w.x);
    return lerp(lerp(a0, a1, w.y), lerp(b0, b1, w.y), w.z);
}

// 1 at a cell's point, falling off (round billows).
float tiling_cells3(float3 uvw, uint period, uint seed) {
    const float3 x = uvw * float(period);
    const float3 i = floor(x);
    const float3 f = x - i;
    float nearest = 1.0;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int3 cell = int3(i) + int3(dx, dy, dz);
                const uint3 wrapped = uint3((cell + int(period) * 4) % int(period));
                // (One hash, ten bits a coordinate.)
                const uint bits = hash3(wrapped, seed);
                const float3 spot = (float3(bits & 1023u, (bits >> 10u) & 1023u, (bits >> 20u) & 1023u) + 0.5) / 1024.0;
                const float3 d = float3(dx, dy, dz) + spot - f;
                nearest = min(nearest, dot(d, d));
            }
        }
    }
    return saturate(1.0 - sqrt(nearest));
}

// Three octaves of cells, each twice as fine and half as strong.
float tiling_cells3_fbm(float3 uvw, uint period, uint seed) {
    return tiling_cells3(uvw, period, seed) * 0.625 + tiling_cells3(uvw, period * 2u, seed + 7u) * 0.25 +
           tiling_cells3(uvw, period * 4u, seed + 13u) * 0.125;
}

// One texel of the billow atlas (sky_common.slang cloud_noise): slice z of
// the k_cloud_noise_size cube at x, y (each wrapped, the slice's border
// texels repeating the far side so bilinear reads never cross slices).
void cloud_noise_texel(uint2 at) {
    const uint tile = k_cloud_noise_size + 2u;
    const uint2 slice2 = at / tile;
    const uint2 in_tile = at % tile;
    const uint z = slice2.y * k_cloud_noise_slices_across + slice2.x;
    const uint3 v = uint3((in_tile + k_cloud_noise_size - 1u) % k_cloud_noise_size, z);
    const float3 uvw = (float3(v) + 0.5) / float(k_cloud_noise_size);
    // r: the billows' large shapes (value noise carved by cells, "Perlin-
    // Worley"); g, b, a: cells at three sizes, for the edges' detail.
    const float value = tiling_noise3(uvw, 4u, 61u) * 0.5 + tiling_noise3(uvw, 8u, 67u) * 0.3 +
                        tiling_noise3(uvw, 16u, 71u) * 0.2;
    const float cells = tiling_cells3_fbm(uvw, 4u, 73u);
    const float billows = saturate((value - (1.0 - cells)) / max(cells, 0.001) * 0.5 + cells * 0.5);
    write_texture(push.target_b)[at] =
        float4(billows, tiling_cells3_fbm(uvw, 4u, 79u), tiling_cells3_fbm(uvw, 8u, 83u), tiling_cells3_fbm(uvw, 16u, 89u));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_cloud_map(uint3 id : SV_DispatchThreadID) {
    if (id.x < k_cloud_noise_atlas && id.y < k_cloud_noise_atlas) {
        cloud_noise_texel(id.xy);
    }
    if (id.x >= k_cloud_map_size || id.y >= k_cloud_map_size) {
        return;
    }
    const float2 uv = (float2(id.xy) + 0.5) / float(k_cloud_map_size);
    const float big = tiling_fbm(uv, 6u, 11u, 5u);
    const float puffs = tiling_cells(uv, 12u, 23u) * 0.6 + tiling_cells(uv, 24u, 29u) * 0.4;
    const float detail = tiling_fbm(uv, 32u, 41u, 3u) * 0.5 + tiling_cells(uv, 48u, 43u) * 0.5;
    const float tall = tiling_fbm(uv, 4u, 53u, 3u);
    // Stretch the contrast so cover maps onto the sky's share.
    const float r = saturate((big - 0.25) / 0.5);
    write_texture(push.target)[id.xy] = float4(r, puffs, detail, tall);
}

// The kind of high cloud at a place of their map (wrapping): low for streaks, high for fields of small
// round ones, feathers between. (Three kinds mixed by a map of their kind, as the cirrus of Horizon
// Forbidden West is: Nubis Evolved, SIGGRAPH 2022.)
float high_cloud_kind(float2 at) {
    const float2 uv = frac(at);
    return tiling_noise(uv, 3u, 521u) * 0.6 + tiling_noise(uv, 6u, 523u) * 0.4;
}

// Smooth noise along a line (cells of one), for the high clouds' feathers.
float feather_noise(float t, uint seed) {
    const float i = floor(t);
    const float f = t - i;
    const float w = f * f * (3.0 - 2.0 * f);
    const uint c = uint(int(i));
    return lerp(hash_unit(uint2(c & 1023u, 7u), seed), hash_unit(uint2((c + 1u) & 1023u, 7u), seed), w);
}

// One size of the high clouds' feathers at `at` (of the map, wrapping), `cells` of them a side: x with
// all their fibres, y without the finest, z with the broad ones only, w with none. A feather is ice
// drawn out from one place: its fibres part from there like a fan (each keeps its angle, so they
// widen as they go), the whole of it turned its own way, curling to one side as it goes (a hook) and
// swaying a little; the fibres reach each its own length, so the far end is frayed. Real cirrus in
// the owner's photographs of 2026-12-30 is that: separate plumes and mares' tails on clear blue.
// (Before it the ice was summed back along lanes that ran the whole map: parallel bands from end to
// end, "ours still dont look real".) Two cells round: a feather is up to 2.2 cells long.
float4 high_cloud_feathers(float2 at, uint cells, uint seed) {
    const float2 g = at * float(cells);
    const int2 cell = int2(floor(g));
    float4 ice = float4(0.0, 0.0, 0.0, 0.0);
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int2 c = cell + int2(dx, dy);
            const uint2 id = uint2((c % int(cells) + int(cells)) % int(cells));
            if (hash_unit(id, seed) >= 0.8) {
                continue;
            }
            const float2 jitter = 0.15 + 0.7 * float2(hash_unit(id, seed + 1u), hash_unit(id, seed + 2u));
            const float2 from = float2(c) + jitter;
            // (Too far off to reach here, whatever kind it is: most cells stop at this.)
            const float2 d = g - from;
            if (dot(d, d) >= 1.3 * 1.7 * 1.3 * 1.7) {
                continue;
            }
            // Where the sky's kind says so (high_cloud_kind, at the feather's own place) it is a
            // streak: a narrow fan, long and nearly straight, with fewer fibres (cirrus fibratus,
            // the long straight tails of the photographs), not a broad plume.
            const float streak = hash_unit(id, seed + 14u) < smoothstep(0.56, 0.66, 1.0 - high_cloud_kind((float2(id) + jitter) / float(cells))) ? 1.0 : 0.0;
            const float turn = 0.9 * (hash_unit(id, seed + 3u) - 0.5) * (1.0 - 0.6 * streak);
            const float reach = lerp(0.8 + 0.9 * hash_unit(id, seed + 4u), 1.2 + 0.3 * hash_unit(id, seed + 4u), streak);
            const float spread = lerp(0.3 + 0.45 * hash_unit(id, seed + 5u), 0.08 + 0.08 * hash_unit(id, seed + 5u), streak);
            const float count = (1.0 - 0.6 * streak) / spread; // (fibres to the radian, of the broadest: times 4, 13 and 34)
            const float curl = 0.5 * (hash_unit(id, seed + 6u) - 0.5) * (1.0 - 0.8 * streak);
            const float strength = 0.5 + 0.5 * hash_unit(id, seed + 7u);
            const float phase = hash_unit(id, seed + 8u) * 100.0;
            const float2 way = float2(cos(turn), sin(turn));
            const float2 local = float2(dot(d, way), dot(d, float2(-way.y, way.x)));
            const float s = length(local) / reach;
            if (s >= 1.3 || s <= 0.03) {
                continue;
            }
            const float angle = atan2(local.y, local.x);
            if (abs(angle) >= 2.2) {
                continue;
            }
            const float a = angle - curl * s * s + 0.1 * sin(s * 5.0 + phase) * s;
            const float across = exp(-1.6 * (a / spread) * (a / spread));
            // (How far this fibre reaches: the frayed end, finer further out.)
            const float tip = 0.35 + 0.55 * feather_noise(a * 3.5 * count + phase, seed + 9u) +
                              0.45 * feather_noise(a * 13.0 * count + phase * 2.0, seed + 13u) * saturate(s / 0.3);
            const float gone = saturate((s - 0.45 * tip) / (0.55 * tip + 0.001));
            const float along = saturate((s - 0.03) / 0.2) * pow(1.0 - gone, 1.5);
            const float here = across * along * strength;
            if (here <= 0.0) {
                continue;
            }
            // (The finer fibres come in a little way out: at the stem they are closer than texels.)
            const float broad = 0.42 + 0.5 * (feather_noise(a * 4.0 * count + phase, seed + 10u) - 0.5);
            const float mid = 0.8 * (feather_noise(a * 13.0 * count + phase * 3.0, seed + 11u) - 0.5) * saturate(s / 0.12);
            const float fine = 1.0 * (feather_noise(a * 34.0 * count + phase * 7.0, seed + 12u) - 0.5) * saturate((s - 0.1) / 0.3);
            // (A milky body with soft threads in it, not hard stripes: the fibres swing about the ice and
            // seldom take it all away. Of one mean: 1.045, 1.045 and 0.451 measured on a model of the map.)
            ice += here * float4(clamp(broad + mid + fine, 0.02, 3.0), clamp(broad + mid, 0.02, 3.0) * 1.045, clamp(broad, 0.02, 3.0) * 1.045, 0.451);
        }
    }
    return ice;
}

// The high clouds' ice (sky_common.slang high_clouds), k_high_cloud_map_size texels a side, wrapping both
// ways: feathers of two sizes (three and five to the map across), the place they are looked up at
// pushed about broadly so none is as regular as it was made. Four of it of one mean, as square roots:
// r with all its fibres, g without the finest, a with the broad ones only, b with none; a pixel reads
// the one its width can show. Made once, in rows (push.bodies_offset: the first).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_high_cloud_map(uint3 id : SV_DispatchThreadID) {
    const Sky s = load_sky(push.params, push.params_offset);
    const Texture2D<float4> map = read_texture(s.cloud_map);
    const SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    const uint2 texel = uint2(id.x, id.y + push.bodies_offset);
    const float2 uv = (float2(texel) + 0.5) / float(k_high_cloud_map_size);
    const float2 pushed = uv + 0.06 * (float2(map.SampleLevel(wrap, uv * 2.0 + float2(0.13, 0.61), 0.0).a,
                                             map.SampleLevel(wrap, uv * 2.0 + float2(0.71, 0.27), 0.0).a) - 0.5);
    // Fields of small round clouds in ripples (cirrocumulus, a mackerel sky) where the kind is high,
    // the feathers giving way to them: grains some 300 m across in wavy rows, in ragged patches.
    // (x and y: as they are, z: softer, for a pixel wider than a grain, w: the patch alone; of one mean, modelled.)
    const float round_here = smoothstep(0.58, 0.68, high_cloud_kind(uv));
    float4 ice = (1.0 - round_here) * (high_cloud_feathers(pushed, 3u, 300u) + 0.7 * high_cloud_feathers(pushed, 5u, 400u));
    if (round_here > 0.0) {
        const float2 at = frac(pushed);
        const float grain = tiling_noise(at, 190u, 527u) * 0.5;
        const float rows = 0.125 + 0.125 * sin(2.0 * k_pi_sky * (pushed.x * 118.0 + pushed.y * 37.0) + 7.0 * tiling_noise(at, 7u, 533u));
        const float patch = 0.22 * round_here * smoothstep(0.3, 0.7, tiling_noise(at, 9u, 531u));
        const float whole = patch * smoothstep(0.40, 0.80, grain + tiling_noise(at, 380u, 529u) * 0.25 + rows);
        // (The broad kind keeps two fifths of the grains only: whole, a third of what a pixel four
        // to eight texels wide read of them was finer than the pixel, and the fields shimmered: review.)
        const float soft = patch * smoothstep(0.38, 0.82, grain + 0.125 + rows) * 1.012;
        ice += float4(whole, whole, lerp(patch * 0.285, soft, 0.4), patch * 0.285);
    }
    write_texture(push.target)[texel] = sqrt(saturate(float4(ice.x, ice.y, ice.w, ice.z)));
}

// --- Cloud shadows: the sunlight through the layer, from above the ground -------

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_cloud_shadow(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_cloud_shadow_size || id.y >= k_cloud_shadow_size) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const float2 xz = s.shadow_origin + (float2(id.xy) + 0.5) / float(k_cloud_shadow_size) * s.shadow_size;
    const float3 sun = s.sun_direction;
    const float up = max(sun.y, 0.05);
    // From the base, up through the layer along the sun.
    const float3 start = float3(xz.x, s.cloud_base - s.cam_alt, xz.y);
    const float3 dir = normalize(float3(sun.x, up, sun.z));
    const float length_through = (s.cloud_top - s.cloud_base) / dir.y;
    const uint steps = 8;
    const float ds = length_through / float(steps);
    float depth = 0.0;
    for (uint i = 0; i < steps; ++i) {
        const float3 p = start + dir * ((float(i) + 0.5) * ds);
        depth += cloud_shape(s, p, 0.0) * cloud_here(s, p.xz).y * ds;
    }
    const float t = exp(-depth * k_cloud_extinction);
    // Light through many clouds is never quite black (it scatters through).
    write_texture(push.target)[id.xy] = float4(max(t, 0.06), 0.0, 0.0, 1.0);
}

// --- The clouds, at half resolution ------------------------------------------------

// A fixed dither (interleaved gradient noise), the same every frame.
float dither(uint2 p) { return frac(52.9829189 * frac(dot(float2(p), float2(0.06711056, 0.00583715)))); }

// The optical depth (sigma times metres) towards the sun from a point in
// the clouds: a few steps, longer each time. The first three see the
// billows; the last two, past their size, the outline at the billows'
// mean share of it (half the reads).
float tau_to_sun(Sky s, float3 p) {
    const float thickness = max(s.cloud_top - s.cloud_base, 1.0);
    float ds = thickness * 0.05;
    float t = ds * 0.5;
    float depth = 0.0;
    float reach = 0.0; // (the length marched)
    [unroll] for (uint i = 0; i < 5; ++i) {
        const float3 q = p + s.sun_direction * t;
        float h;
        float torn;
        const float outline = cloud_outline(s, q, h, torn);
        if (outline > 0.0) {
            depth += (i < 3u ? cloud_shape_of(s, q, outline, h, torn, 0.0) : outline * 0.6) * ds;
        }
        reach += ds;
        ds *= 1.8;
        t += ds;
    }
    // The march reaches about the layer's thickness towards the sun. Through a broad deck a low
    // sun's path runs on inside it for many kilometres more (a sun on the horizon lit an overcast
    // or snowy dawn's underside brown-orange through what was left of the march): the rest of the
    // way out of the deck, at the shut deck's mean outline (about a third), where it is broad.
    // Up, the way out is the column's own top (cloud_outline_stirred's `tall`, fading from
    // under half of it): the layer's top lies well above the billows, and counting the clear
    // air up to it put a low sun out on the deck's tops too.
    const float2 here = cloud_here(s, p.xz);
    const float broad = smoothstep(0.6, 0.95, here.x);
    if (broad > 0.0) {
        const float hp = saturate((height_at(s.cam_alt, p) - s.cloud_base) / thickness);
        const float sy = s.sun_direction.y;
        float left = hp;
        if (sy >= 0.0) {
            const float tall = lerp(0.45, 1.0, cloud_pattern(s, p.xz, 1.0).a);
            left = max(tall * 0.75 - hp, 0.0);
        }
        const float out_of = left * thickness / max(abs(sy), 0.005);
        depth += broad * 0.35 * clamp(out_of - reach, 0.0, 200000.0);
    }
    return depth * here.y * k_cloud_extinction;
}

// The phase of the three octaves of cloud_sun_scatter for a view at
// cosine `mu` to the sun (the same all along a ray).
float3 cloud_phases(float mu) {
    float3 phase;
    float c = 1.0;
    [unroll] for (uint k = 0; k < 3; ++k) {
        phase[k] = lerp(hg_phase(mu, 0.8 * c), hg_phase(mu, -0.25 * c), 0.3);
        c *= 0.5;
    }
    return phase;
}

// The sunlight a point in the clouds scatters to the eye (per unit of the
// sun's light), from its optical depth to the sun: light scattered once
// plus two more octaves standing for light scattered many times (each
// reaches deeper, more weakly, less forward: Wrenninge's approximation;
// `phase` from cloud_phases). What keeps the clouds' insides bright and
// gives their sunward sides the silver lining.
float cloud_sun_scatter(float tau, float3 phase) {
    float sum = 0.0;
    float a = 1.0;
    float b = 1.0;
    [unroll] for (uint k = 0; k < 3; ++k) {
        sum += a * exp(-tau * b) * phase[k];
        a *= 0.5;
        b *= 0.35;
    }
    // And the light that has wandered through most of the cloud (fades
    // slowest of all: what keeps a deck's underside lit, not black).
    return sum + exp(-tau * 0.1) * 0.07;
}

// --- Thunderstorms: towers seen from afar -----------------------------------

// A thunderstorm (world/weather.h StormCell; gpu_layout.h GpuStormCell):
// its foot's middle (camera-relative x, z), base and top (metres above
// 0), the tower's core and the anvil's reach (metres), how strong (0 to 1)
// and the lightning in it now (0 to 1).
struct Storm {
    float2 xz;
    float base;
    float top;
    float radius;
    float anvil;
    float strength;
    float flash;
    float3 flash_at; // camera-relative x, z; height above 0
};

Storm load_storm(uint descriptor, uint offset, uint i) {
    ByteAddressBuffer b = read_buffer(descriptor);
    const float4 a = load4(b, offset + k_storms_at + i * 48u);
    const float4 c = load4(b, offset + k_storms_at + i * 48u + 16u);
    const float4 d = load4(b, offset + k_storms_at + i * 48u + 32u);
    Storm o;
    o.xz = a.xy;
    o.base = a.z;
    o.top = max(a.w, a.z + 100.0);
    o.radius = max(c.x, 100.0);
    o.anvil = max(c.y, o.radius);
    o.strength = saturate(c.z);
    o.flash = saturate(c.w);
    o.flash_at = float3(a.x + d.x, d.y, a.y + d.z);
    return o;
}

static const float k_storm_steps = 40.0;      // along the ray through one storm's bounds
// A storm's cloud takes out less light a metre than the layer's: its sunlit
// skin is deeper than a short step (no speckle at its edges far off), and a
// tower kilometres thick is shut all the same.
static const float k_storm_extinction = 0.012;
static const float k_storm_billow_metres = 1800.0; // the towers' cauliflower
static const float k_storm_rain = 0.001;      // per metre: the rain shaft's light taken out at its heart
static const uint k_storm_fine_steps = 32u;   // short steps from where a ray first meets a storm's cloud
static const uint k_storm_near_steps = 64u;   // shorter clear steps within reach of its cloud (storm_envelope)
// The lightning's light inside a storm: this many times the sky's light from
// above, or k_lightning_least at night (some 25 full moons).
static const float k_lightning = 12.0;
static const float k_lightning_least = 3.0;

// How far (metres) the anvil's top is carried downwind of the tower.
float2 storm_lean(Sky s, Storm c) {
    const float w = length(s.wind);
    return w > 0.01 ? s.wind / w * (c.anvil - c.radius) * 0.5 : float2(0.0, 0.0);
}

// The tower's core radius (metres) at `hn` through the storm's height (0
// base, 1 top): a broad trunk that widens upwards into the anvil (no neck).
float storm_core(Storm c, float hn) {
    return c.radius * (0.85 + 0.15 * smoothstep(0.0, 0.25, hn) + 0.35 * smoothstep(0.45, 0.8, hn));
}

// How far out from the storm's middle (metres) its cloud reaches at `hn`
// (the anvil's spread where it is widest), and in `spread` how far into
// the anvil's heights it is (0 to 1: how far it is carried downwind).
float storm_reach(Storm c, float hn, out float spread) {
    spread = smoothstep(0.62, 0.88, hn);
    return lerp(storm_core(c, hn), c.anvil, spread);
}

// The storm's cloud (0 to 1) at camera-relative `p`, `y` metres above 0,
// and in `rain` its rain shaft's share (0 to 1) under the base. The tower:
// its core, bulged by its billows, the top domed (overshooting) over the
// middle; the anvil: a wedge spread from the tower's upper part, thick at
// the tower and thinning to its edge, its underside rising outwards.
// `spacing`: the metres between the march's short samples there (the same all along a ray: the
// outline the march meets is the one it then steps through). Billows finer than that are taken
// at their mean: each pixel's jittered samples caught a different few of them (the march has no
// history to average them over), a grain over the towers and anvils.
float storm_cloud(Sky s, Storm c, float3 p, float y, float2 lean, float spacing, out float rain, out float lumps) {
    rain = 0.0;
    lumps = 0.5;
    const float hn = (y - c.base) / (c.top - c.base);
    if (hn >= 1.0 || y < s.fog_floor) { // (nothing under the weather's ground level)
        return 0.0;
    }
    if (hn <= 0.0) {
        // The rain: curtains under the base, blown downwind as they fall
        // (about 8 m a second), in streaks across the ground (noise drawn
        // straight down), thinning out to the core's edge and, ragged,
        // before the ground (it evaporates).
        // (The drift kept within most of the core: a gale or a high base blew the shaft out of
        // its storm's bounds, cut off or gone.)
        float2 drift = s.wind * ((c.base - y) / 8.0);
        const float drift_length = length(drift);
        if (drift_length > c.radius * 0.75) {
            drift *= c.radius * 0.75 / drift_length;
        }
        const float2 at = p.xz - c.xz - drift;
        const float r = length(at) / c.radius;
        const float3 flat = billow_at(s, float3(p.x - drift.x, 0.0, p.z - drift.y), k_storm_billow_metres * 0.5);
        const float4 n = cloud_noise(s, flat);
        const float streaks = saturate((n.r * 0.6 + n.g * 0.4) * 2.2 - 0.6);
        const float edge = 1.0 - smoothstep(0.35, 0.95, r + (n.b - 0.5) * 0.3);
        const float ground = smoothstep(0.0, 0.35 + 0.3 * n.a, (y - s.fog_floor) / max(c.base - s.fog_floor, 1.0));
        rain = edge * streaks * ground * smoothstep(0.3, 0.8, c.strength);
        return 0.0;
    }
    const float4 n = cloud_noise(s, billow_at(s, p, k_storm_billow_metres));
    // (The fine octave's cells are 45 to 180 m, the coarse one's smallest 225 m: each faded to
    // its mean as the samples spread past about a third of them. Kept whole where a sample is
    // about every 50 m: the fine steps near the camera and at a storm's skin close up.)
    const float fine = saturate((150.0 - spacing) / 100.0);
    const float coarse = saturate((700.0 - spacing) / 400.0);
    float m_lumps = 0.33;
    if (fine > 0.0) {
        const float4 m = cloud_noise(s, billow_at(s, p, k_storm_billow_metres * 0.4) + float3(0.31, 0.57, 0.19));
        m_lumps = lerp(0.33, m.r * 0.6 + m.g * 0.4, fine); // (r's mean about 0.22, the cells' 0.48)
    }
    lumps = (n.r * 0.55 + n.g * 0.3 + lerp(0.48, n.b, coarse) * 0.15) * 0.7 + m_lumps * 0.3; // (about 0.2 to 0.8)
    const float d_tower = length(p.xz - c.xz);
    // The tower, its edge pushed well out and in by the billows (turrets, cauliflower).
    const float core = storm_core(c, hn) * (0.6 + 0.8 * lumps);
    const float dome = 0.88 + 0.12 * saturate(1.0 - d_tower / (c.radius * 0.7));
    const float tower = saturate((1.0 - d_tower / core) * 3.0) * smoothstep(0.0, 0.04, hn) *
                        (1.0 - smoothstep(dome - 0.08, dome, hn));
    // The anvil, carried downwind: thick where it leaves the tower, its
    // underside rising and its top sinking a little out to its edge, thinning
    // out to it (its lip a thin plate: dense, seen along it, it drew a bright line).
    float spread;
    storm_reach(c, hn, spread);
    const float d_anvil = length(p.xz - c.xz - lean * spread);
    const float x = saturate((d_anvil - c.radius * 0.6) / max(c.anvil - c.radius * 0.6, 1.0)); // 0 at the tower, 1 at its edge
    const float under = lerp(0.5, 0.84, x * x) - 0.08 * lumps;
    const float over = lerp(0.99, 0.9, x) + 0.03 * (lumps - 0.5);
    const float anvil = saturate((1.0 - d_anvil / (c.anvil * (0.8 + 0.4 * lumps))) * 1.5) *
                        smoothstep(under, under + 0.05, hn) * (1.0 - smoothstep(over - 0.04, over, hn)) * lerp(1.0, 0.2, x * x);
    const float outline = max(tower, anvil);
    if (outline <= 0.0) {
        return 0.0;
    }
    const float low = saturate((lumps - 0.1) * 1.8);
    return cloud_remap(outline, (1.0 - low) * 0.35, 1.0) * smoothstep(0.0, 0.3, c.strength);
}

// Whether a point is within the most a storm's cloud can reach there (its
// tower and anvil at their widest, before the billows eat into them): where
// march_storm's long steps through clear air could stride over a thin part
// of it (an anvil's lip is a few hundred metres thick, the steps there
// kilometres: each pixel's jittered steps caught it or not, a speckle).
bool storm_envelope(Storm c, float3 p, float y, float2 lean) {
    const float hn = (y - c.base) / (c.top - c.base);
    if (hn <= 0.0 || hn >= 1.02) {
        return false;
    }
    if (length(p.xz - c.xz) < storm_core(c, hn) * 1.45) {
        return true;
    }
    if (hn <= 0.4) {
        return false;
    }
    // The anvil: within its widest reach and over its underside there (storm_cloud's `under`,
    // less its lumps at most and a margin), which rises out to its edge.
    const float spread = smoothstep(0.62, 0.88, hn);
    const float d_anvil = length(p.xz - c.xz - lean * spread);
    const float x = saturate((d_anvil - c.radius * 0.6) / max(c.anvil - c.radius * 0.6, 1.0));
    return d_anvil < c.anvil * 1.25 && hn > lerp(0.5, 0.84, x * x) - 0.1;
}

// The radius of the cylinder round a storm's middle that holds all of its cloud.
float storm_bound(Storm c, float2 lean) {
    return max(c.anvil * 1.25 + length(lean), c.radius * 1.9);
}

// The metres of storm cloud towards the sun from a point in it (out
// through its side or its top, whichever first): its optical depth at
// about the cloud's mean density, no reads.
float storm_tau_to_sun(Sky s, Storm c, float3 p, float y, float2 lean, float lumps) {
    const float hn = saturate((y - c.base) / (c.top - c.base));
    float spread;
    const float core_reach = storm_reach(c, hn, spread);
    const float2 q = p.xz - c.xz - lean * spread;
    // Out through the side: to the tower's edge at this height, or to the anvil's where it
    // reaches farther: its underside rises outwards (storm_cloud's `under`, less its lumps
    // at most), so at this height it reaches out to where the underside comes down to it.
    // (storm_reach's circle widens to the anvil only near its top: a lower point of the
    // anvil lay outside it, lit as if at its edge, a bright line along its lip.)
    const float x_edge = sqrt(saturate((hn + 0.08 - 0.5) / 0.34));
    const float reach = max(core_reach, c.radius * 0.6 + x_edge * max(c.anvil - c.radius * 0.6, 0.0));
    const float2 d = s.sun_direction.xz;
    const float a = dot(d, d);
    float side = 3.0e5;
    if (a > 1e-6) {
        const float b = dot(q, d);
        const float k = b * b - a * (dot(q, q) - reach * reach);
        side = k > 0.0 ? max((-b + sqrt(k)) / a, 0.0) : 0.0;
        // (Its edge thins out over the outer part of its reach (storm_cloud's fade, by its
        // lumps there): from a point in that thinning the cloud on to the edge is thinner
        // still, its depth about half this point's density along the way, not the mean's.)
        const float edge = reach * (0.8 + 0.4 * lumps);
        const float thinning = saturate((1.0 - length(q) / max(edge, 1.0)) * 1.5);
        side *= 0.2 + 0.8 * thinning;
    }
    // Up through the cloud over it: to the anvil's own top there (sinking
    // out to its edge, as storm_cloud's `over`), not the tower's: the
    // underside out under the anvil, thinner above, is lit through it,
    // fading out from the tower, not dark up to a bright line at its lip.
    const float x = saturate((length(q) - c.radius * 0.6) / max(c.anvil - c.radius * 0.6, 1.0));
    const float top_here = c.base + (c.top - c.base) * lerp(0.99, 0.9, x);
    const float up = s.sun_direction.y > 1e-3 ? max(top_here - y, 0.0) / s.sun_direction.y : 3.0e5;
    // In the anvil, at its own density there rather than the tower's (storm_cloud: thinning
    // out to its lip, fading out over its outer part): light gets through its thin outer
    // reaches, so its rim glows round a darker middle (checked against a model of the march
    // before the PC: no arc where storm_reach's circle ends, no line along the lip). Thinned
    // faster than storm_cloud's own lip (sqrt, down to a tenth) so its sunlit side reads cream,
    // not grey (PC polish5: the rim was a pale grey sheen).
    const float thin_out = x > 0.0 ? lerp(1.0, 0.1, sqrt(x)) *
                                         (0.15 + 0.85 * saturate((1.0 - length(q) / max(c.anvil * (0.8 + 0.4 * lumps), 1.0)) * 1.5))
                                   : 1.0;
    // (At least a few hundred metres of it above: a rim's underside is not lit as if outside.)
    return max(min(side, up), min(up, 400.0)) * 0.5 * k_storm_extinction * thin_out * smoothstep(0.0, 0.3, c.strength);
}

// Where a camera ray `dir` is within `bound` metres of the vertical line
// through camera-relative `xz` (t0 to t1, from 0): false where it is not.
// (Measured across, not from the camera: no cancelling at large offsets.)
bool storm_bounds(float2 xz, float bound, float3 dir, out float t0, out float t1) {
    t0 = 0.0;
    t1 = 3.0e5;
    const float a = dot(dir.xz, dir.xz);
    if (a < 1e-8) {
        return dot(xz, xz) <= bound * bound;
    }
    const float along = dot(xz, dir.xz) / a;
    const float2 across = xz - dir.xz * along;
    const float k = (bound * bound - dot(across, across)) / a;
    if (k <= 0.0) {
        return false;
    }
    t0 = max(along - sqrt(k), 0.0);
    t1 = along + sqrt(k);
    return t1 > 0.0;
}

// The air before the clouds, taken at each of the march's samples (not once a texel, at one
// distance: a storm's thin rain begins at the camera and its base lies kilometres off, a far
// tower stands behind a near veil; one distance for all of it switched the air on and off by
// which sample the march's first was, dark and pale texels side by side, a grain of blocks).
// A sample's light is dimmed by the air to it, and the air's own light over it is added: the
// sky's along the ray (sample_sky: what the same air shows with nothing in it), as much of
// it as arises before the sample. None of that from within a storm's shade (sh0 to sh1 along
// the ray: its tower's cylinder, carried off along the sun's light): the air under a storm
// is not sunlit, its base is dark, not veiled as bright as the sky.
// The fog the same way (it was taken to the first sample's distance too, and where that was
// the far one a storm seen from its rain was the fog's colour, the sky's: not there at all):
// dimmed by the fog to the sample, the fog's light over it, a share of it in the shade.
struct AirAlong {
    bool on;
    bool fog_on;
    float3 fog;      // the fog's colour along the ray
    float3 fog_shade; // and in a storm's shade
    float bank_dust; // how much of a bank of it is dust
    float3 sky;      // the sky's light along the ray
    float3 rate_r;   // Rayleigh's and the haze's extinction a metre at the camera's height
    float rate_m;
    float3 dir;
    float climb;     // the ray's rise a metre
    float all;       // 1 less what gets through all of the air along the ray (green)
    float most;      // metres the air goes on for along the ray (to the ground, looking down)
    float sh0;       // the stretch in a storm's shade
    float sh1;
    float shade0;    // the air's depth (green) to the stretch's ends
    float shade1;
    float fog0;      // what the fog lets through to them
    float fog1;
};

// The optical depth (green) of the air along the ray from the camera to `t` metres. Flat
// earth (within a few hundred kilometres; the round one only thins it), closed form.
float3 air_depth_to(AirAlong a, float far) {
    float t = far;
    const float kr = a.climb / k_rayleigh_height;
    const float km = a.climb / k_mie_height;
    // (No farther than the ground, and the exponents kept in what floats hold: from high up
    // looking down they overflowed, the haze's first.)
    t = min(t, a.most);
    const float lr = abs(kr * t) > 1e-3 ? (1.0 - exp(min(-kr * t, 80.0))) / kr : t;
    const float lm = abs(km * t) > 1e-3 ? (1.0 - exp(min(-km * t, 80.0))) / km : t;
    return a.rate_r * lr + float3(a.rate_m, a.rate_m, a.rate_m) * lm;
}

static float2 g_uv; // where on the screen this thread's ray is

// What the fog lets through to `distance` along the thread's ray, and what of its light is a bank's.
float3 fog_along(Sky s, float3 dir, float distance) {
    [branch] if (s.zone_count == 0u) {
        return float3(fog_plain(s, dir, distance), 0.0, 0.0);
    }
    return zone_fog_at(s, g_uv, dir, distance);
}

AirAlong air_along(Sky s, float3 dir) {
    AirAlong a;
    a.on = (s.atmosphere & 2u) != 0u;
    a.fog_on = s.fog_density > 0.0;
    const float2 dust = a.fog_on ? fog_dust(s, dir) : float2(0.0, 0.0);
    a.fog = a.fog_on ? fog_color(s, dir, dust.x) : float3(0.0, 0.0, 0.0);
    a.fog_shade = a.fog_on ? fog_shade_color(s, dir, dust.x) : float3(0.0, 0.0, 0.0);
    a.bank_dust = dust.y;
    a.sky = float3(0.0, 0.0, 0.0);
    a.rate_r = float3(0.0, 0.0, 0.0);
    a.rate_m = 0.0;
    a.dir = dir;
    a.climb = dir.y;
    a.all = 1.0;
    a.most = 3.0e5;
    a.sh0 = 0.0;
    a.sh1 = 0.0;
    a.shade0 = 0.0;
    a.shade1 = 0.0;
    a.fog0 = 1.0;
    a.fog1 = 1.0;
    if (!a.on && !a.fog_on) {
        return a;
    }
    if (a.on) {
        const float h = max(s.cam_alt, 0.0);
        a.rate_r = k_rayleigh * exp(-h / k_rayleigh_height);
        a.rate_m = k_mie * k_mie_extinction * s.haze * exp(-h / k_mie_height);
        // The sky's light along the ray, and all of the air it comes from. Under the horizon
        // the sky's table holds the land's light too: the air's alone is taken as the level
        // ray's that way (its light for its depth), so a deck seen from over it does not take
        // on the ground's colour.
        const float3 up = normalize(float3(dir.x, max(dir.y, 0.02), dir.z));
        a.sky = sample_sky(s, up);
        AirAlong level = a;
        level.climb = up.y;
        a.all = max(1.0 - exp(-air_depth_to(level, 3.0e5).g), 1e-3);
        // (To the ground looking down, else out of the air.)
        a.most = dir.y < -1e-4 ? min(h / -dir.y, 3.0e5) : 3.0e5;
    }
    // The storm's shade the ray meets first (the camera's own before all: the air and the fog
    // are nearly all in the first kilometres), of two the camera is in the longer.
    bool found = false;
    const float2 slant = s.sun_direction.xz / max(s.sun_direction.y, 0.2);
    for (uint i = 0u; i < s.storm_count; ++i) {
        const Storm c = load_storm(push.params, push.params_offset, i);
        if (c.strength < 0.3) {
            continue;
        }
        const float rise = max(c.base - s.cam_alt, 0.0) * 0.5;
        float t0;
        float t1;
        if (storm_bounds(c.xz - slant * rise, storm_core(c, 0.3), dir, t0, t1)) {
            if (dir.y > 1e-5) {
                t1 = min(t1, (c.top - s.cam_alt) / dir.y); // (not the air over its top)
            }
            if (t1 > t0 && (!found || t0 < a.sh0 || (t0 == a.sh0 && t1 > a.sh1))) {
                found = true;
                a.sh0 = t0;
                a.sh1 = t1;
            }
        }
    }
    if (found) {
        if (a.on) {
            a.shade0 = air_depth_to(a, a.sh0).g;
            a.shade1 = air_depth_to(a, a.sh1).g;
        }
        if (a.fog_on) {
            a.fog0 = fog_along(s, dir, min(a.sh0, 30000.0)).x;
            a.fog1 = fog_along(s, dir, min(a.sh1, 30000.0)).x;
        }
    }
    return a;
}

// The share of the fog's light before `reach` metres (`through`: what the fog lets through
// to there) that arises outside the storm's shade.
float fog_lit_to(AirAlong a, float reach, float through) {
    if (!(a.sh1 > a.sh0) || reach <= a.sh0 || through >= 0.9999) {
        return 1.0;
    }
    // (The light from a stretch: what gets through to its near end less what gets through to
    // its far one, which is no less than what gets through to `reach`.)
    return saturate(1.0 - (a.fog0 - max(a.fog1, through)) / max(1.0 - through, 1e-4));
}

// A sample's light `in_light` at `t` metres as the camera sees it through the air and the fog.
float3 through_air(Sky s, AirAlong a, float3 in_light, float t) {
    float3 seen = in_light;
    if (a.on) {
        const float3 depth = air_depth_to(a, t);
        // (The air's own light: from the sunlit stretches alone.)
        // (The depth only grows along the ray: the shaded stretch's share of it from its ends'.)
        const float shaded = clamp(depth.g, a.shade0, a.shade1) - a.shade0;
        const float veil = saturate((1.0 - exp(-(depth.g - shaded))) / a.all);
        seen = seen * exp(-depth) + a.sky * veil;
    }
    if (a.fog_on) {
        const float reach = min(t, 30000.0); // (as far as the fog goes over the scene)
        const float3 fog = fog_along(s, a.dir, reach);
        const float through = fog.x;
        const float lit = fog_lit_to(a, reach, through);
        seen = seen * through + fog_light_to(s, a.dir, fog, a.fog, a.bank_dust) * lit + a.fog_shade * ((1.0 - lit) * (1.0 - through));
    }
    return seen;
}

// The share of the sky's light that reaches the rain and the base under a storm's middle.
static const float k_storm_core_dark = 0.45;

// One storm along a camera ray `dir` up to `scene` metres: its light
// (rgb) and transmittance (a), in `first` the metres to where it begins
// (3e38: missed) and in `end` where its march ended.
float4 march_storm(Sky s, Storm c, float3 dir, float scene, float jitter, float3 phases, float3 above,
                   float3 below, inout uint near_left, AirAlong air, out float first, out float end) {
    // (`scene`: as far as it may go: the scene, or where the clouds in front shut it.)
    first = 3.0e38;
    end = 0.0;
    const float2 lean = storm_lean(s, c);
    // Its bounds: a cylinder round the middle (the anvil carried downwind inside it).
    const float bound = storm_bound(c, lean);
    float t0;
    float t1;
    if (!storm_bounds(c.xz, bound, dir, t0, t1)) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    // And between the ground and its top (flat: the round earth only falls
    // away below a ray, so these bound it).
    if (dir.y > 1e-5) {
        t1 = min(t1, (c.top - s.cam_alt) / dir.y);
    } else if (dir.y < -1e-5) {
        t0 = max(t0, (s.cam_alt - c.top) / -dir.y);
    }
    t1 = min(t1, scene);
    if (t1 <= t0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float ds = (t1 - t0) / k_storm_steps;
    const float3 flash_light =
        float3(0.75, 0.82, 1.0) * (c.flash * max(k_lightning * dot(above, float3(0.2126, 0.7152, 0.0722)), k_lightning_least));
    float3 light = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float t = t0 + ds * jitter;
    // Clear air two steps at a time, as the layer's march (the core is far
    // narrower than the bounds below the anvil). Where a ray first meets
    // the cloud it steps back and goes on in short steps (a pixel's size, a
    // sixteenth of a step at least 40 m), k_storm_fine_steps of them: the
    // sunlit skin a storm shows is a few hundred metres deep, and a long
    // step's first sample deep inside saw only the sky's light (flat,
    // pale) and stepped its outline.
    const float pixel = max(s.pixel_angle, 1e-5) * 2.0;
    uint fine_left = 0u;
    // (`near_left`: shorter clear steps within its envelope, a budget the pixel's storms share.)
    bool met = false;
    float last_clear = t0; // the last sample found clear
    float3 last_in = float3(0.0, 0.0, 0.0); // the light scattered in at the last cloudy sample
    for (uint i = 0; i < uint(k_storm_steps) + k_storm_fine_steps + k_storm_near_steps && t < t1 && transmittance > 0.01; ++i) {
        const float3 p = dir * t;
        const float y = height_at(s.cam_alt, p);
        float rain;
        float lumps;
        const float spacing = max(max(ds / 16.0, 40.0), t * pixel);
        const float shape = storm_cloud(s, c, p, y, lean, spacing, rain, lumps);
        if (shape > 0.0 && !met) {
            met = true;
            fine_left = k_storm_fine_steps;
            const float back = max(last_clear, t0); // (back to the last clear sample: the cloud begins after it)
            if (back < t) {
                t = back + max(ds / 16.0, 40.0) * jitter;
                continue;
            }
        }
        // (The last short step a share of a long one more, the pixel's own: the long steps
        // after it fell at the same depths in every pixel, rings and columns through a storm
        // seen from inside it.)
        const float step = fine_left > 0u ? max(max(ds / 16.0, 40.0), t * pixel) + (fine_left == 1u ? ds * jitter : 0.0) : ds;
        if (fine_left > 0u) {
            --fine_left;
        }
        const float sigma = shape * k_storm_extinction + rain * k_storm_rain;
        if (sigma > 0.0) {
            if (first >= 3.0e38) {
                first = max(t - step, t0);
            }
            const float hn = saturate((y - c.base) / (c.top - c.base));
            // How near the storm's side (1) or deep under its middle (0): the sky's light
            // comes in under a storm from its sides, and its middle is the darkest. (Lit the
            // same all the way in, the kilometres of rain before the base added up as pale
            // as the open sky: no dark base seen from in the rain, towards the sun least.)
            const float side = smoothstep(0.35, 1.0, length(p.xz - c.xz) / max(storm_core(c, 0.0), 1.0));
            float3 in_light;
            if (shape > 0.0) {
                // Dark below, bright where the sun meets its top; the
                // lightning lights it from inside.
                const float3 ambient = lerp(below * 0.5 + above * 0.3, above, hn) * lerp(0.45, 1.0, hn) *
                                       lerp(lerp(k_storm_core_dark, 1.0, side), 1.0, smoothstep(0.0, 0.3, hn));
                in_light = s.sun_light * cloud_sun_scatter(storm_tau_to_sun(s, c, p, y, lean, lumps), phases) + ambient * 0.33;
                // (From the strike's own place, dimming through the cloud round it.)
                // (Stretched up and down along the channel, broken up by the billows: not a round disc.)
                const float3 q = (float3(p.x, y, p.z) - c.flash_at) * float3(1.0, 0.45, 1.0);
                const float near = length(q) / max(c.radius * 0.35, 700.0);
                in_light += flash_light * exp(-near * near) * saturate(lumps * 2.5 - 0.5);
            } else {
                // The rain's grey: the light under the storm.
                in_light = (above * 0.22 + below * 0.15 + s.sun_light * 0.01) * lerp(k_storm_core_dark, 1.0, side) +
                           flash_light * 0.01;
            }
            in_light = through_air(s, air, in_light, t);
            const float step_t = exp(-sigma * step);
            light += transmittance * in_light * (1.0 - step_t);
            transmittance *= step_t;
            last_in = in_light;
            end = t;
            t += step;
        } else if (fine_left > 0u) {
            last_clear = t;
            t += step;
        } else if (near_left > 0u && storm_envelope(c, p, y, lean)) {
            last_clear = t;
            // Clear air within reach of its cloud: a quarter step (a pixel's size at least), so
            // its thin parts are met and the fine steps begin, not strode over.
            --near_left;
            t += max(max(ds * 0.25, 40.0), t * pixel);
        } else {
            last_clear = t;
            t += ds * 2.0;
        }
    }
    if (transmittance <= 0.01) {
        // Shut: the march stops at a hundredth, but the cloud goes on far
        // deeper (the sun's disc, 2000 times the sky, showed through that
        // hundredth as a crisp bright ball). The rest is the cloud's own light.
        light += transmittance * last_in;
        transmittance = 0.0;
    }
    return float4(light, transmittance);
}

// --- What falls in the weather zones --------------------------------------------------

static const uint k_fall_steps = 16u;
// How far what falls leans with the wind, metres a metre up at most, and its curtains repeat over.
static const float k_fall_lean = 0.22;
static const float k_fall_metres = 1300.0;
static const float k_fall_top = 150.0; // metres into the clouds it goes on for

// How far off its circle a zone's curtains reach, a share of its edge.
static const float k_fall_ragged = 0.4;

// The falling snow (x) and rain (y) a metre at camera-relative `p`, `up` metres over the weather's
// ground level, and in `inside` how far into its zone that is: as fog_density_at takes the zones, a
// later one's in the place of an earlier's. `top`: where the clouds' base is.
float2 fall_at(Sky s, float3 p, float up, float top, float2 lean, out float inside) {
    float2 fall = float2(0.0, 0.0);
    inside = 0.0;
    // What is here fell from upwind: the curtains stand on the ground where the zone is.
    const float2 foot = p.xz + lean * up;
    float4 n = float4(0.0, 0.0, 0.0, 0.0);
    bool torn = false;
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        float4 shape = sky_zone(s, i, 0u);
        const float off = length(foot - shape.xy);
        if (off >= shape.z + shape.w * k_fall_ragged) {
            continue;
        }
        if (!torn) {
            // (Drawn straight down: the noise of the place it comes to, not of its height, though a
            // little of that: a curtain is torn, not ruled.)
            const float3 place = billow_at(s, float3(foot.x, 0.0, foot.y), k_fall_metres);
            n = cloud_noise(s, float3(place.xy, 0.37 + up / 9000.0));
            torn = true;
        }
        // (For a camera in it, thinning with height as the fog it goes on from does,
        // world::snow_haze: as deep as the clouds, a downpour hid the sky from under it.)
        const float within = sky_zone_reach(shape, float2(0.0, 0.0));
        const float base = max(top, 1.0);
        float2 thin = lerp(float2(1.0, 1.0), exp2(-up / float2(0.5 * base, min(0.5 * base, 200.0))), within);
        // (A zone of a few metres is snow about a spot: gone a few times its width up, no pillar.)
        thin *= lerp(1.0, exp2(-up / (3.0 * max(shape.z, 1.0))), saturate(1.0 - shape.z / 300.0));
        shape.z += shape.w * (n.b - 0.6) * sky_zone(s, i, 64u).x;
        const float reach = sky_zone_reach(shape, foot);
        if (reach > 0.0) {
            const float share = reach * sky_zone(s, i, 48u).y;
            fall = lerp(fall, sky_zone(s, i, 48u).zw * thin, share);
            // (And in the folds between its broad curtains: lit all alike, a thick fall was a flat wall.)
            inside = lerp(inside, clamp((shape.z - off) / max(shape.z * 0.6, 1.0), 0.0, 1.0) + (0.55 - n.g) * 1.2, share);
        }
    }
    const float curtains = clamp((n.r * 1.5 + n.g * 1.1) * 1.4 - 0.2, 0.25, 1.9); // (about 1 over all)
    return fall * (curtains * (1.0 - smoothstep(top, top + k_fall_top, up)));
}

// Whether something behind the clouds may be so bright that it shows through a hundredth of them or
// of the fog: the sun's or moon's disc, a bolt. (There nothing that hides it may be left out.)
// (Through less fog than this not the sun either: 2000 times the sky, a fiftieth of it left. Kept in
// beyond that, the clouds before a low sun stood as a blue patch in a sandstorm that hid all else.)
static const float k_fog_hides_sun = 1.0e-5;
bool bright_behind(Sky s, float3 dir) {
    return dot(dir, s.sun_direction) > 0.998 || s.bolt_light > 0.0;
}

// Snow and rain falling in the weather zones further off than the fog has them (Sky::fall_near),
// along a camera ray up to `scene` metres: curtains from under the clouds to the ground. Their light
// (rgb) and transmittance (a); `first` and `end` as march_storm's, and in `mean` the metres to what shows.
float4 march_fall(Sky s, float3 dir, float scene, float jitter, float3 above, float3 below, AirAlong air, out float first, out float end,
                  out float mean) {
    first = 3.0e38;
    end = 0.0;
    mean = 0.0;
    // Between the ground and the clouds.
    const float top = max(s.cloud_base - s.fog_floor, 100.0);
    const float eye = s.cam_alt - s.fog_floor;
    float near = max(s.fall_near, 1.0);
    float far = min(scene, 40000.0);
    if (dir.y > 1e-5) {
        far = min(far, (top + k_fall_top - eye) / dir.y);
    } else if (dir.y < -1e-5) {
        near = max(near, (eye - top - k_fall_top) / -dir.y);
        far = min(far, max(eye, 0.0) / -dir.y + 500.0); // (the ground may lie under the weather's level)
    } else if (eye > top + k_fall_top) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    if (far <= near) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    // (Nothing of it is seen through the fog before it, as in a blizzard.)
    if (air.fog_on && fog_along(s, dir, near).x < (bright_behind(s, dir) ? k_fog_hides_sun : 0.01)) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float wind = length(s.wind);
    const float2 way = wind > 0.01 ? s.wind / wind : float2(0.0, 0.0);
    // (Rain falls some 8 m a second, snow a few: leaning to k_fall_lean at most.)
    const float2 lean = way * (k_fall_lean * (1.0 - exp(-wind / 12.0)));
    // The stretches of the ray in one zone or another, the nearest first, those that meet as one:
    // the steps are shared out over them, none over the clear air between.
    const float2 off = lean * (0.5 * (top + k_fall_top));
    float2 spans[k_max_sky_zones];
    [unroll] for (uint k = 0u; k < k_max_sky_zones; ++k) {
        spans[k] = float2(0.0, 0.0);
    }
    uint count = 0u;
    [loop] for (uint left = s.zones_on; left != 0u; left &= left - 1u) {
        const uint i = firstbitlow(left);
        const float2 falls = sky_zone(s, i, 48u).zw;
        if (falls.x + falls.y <= 0.0) {
            continue;
        }
        const float4 shape = sky_zone(s, i, 0u);
        float2 span;
        if (!storm_bounds(shape.xy - off, shape.z + shape.w * k_fall_ragged + length(off), dir, span.x, span.y)) {
            continue;
        }
        span = float2(max(span.x, near), min(span.y, far));
        if (span.y <= span.x) {
            continue;
        }
        // (Put in its place, with those it meets taken into it.)
        uint kept = 0u;
        float2 rest[k_max_sky_zones] = spans;
        bool put = false;
        [loop] for (uint k = 0u; k < count; ++k) {
            const float2 one = spans[k];
            if (one.y < span.x) {
                rest[kept++] = one;
            } else if (one.x > span.y) {
                if (!put) {
                    rest[kept++] = span;
                    put = true;
                }
                rest[kept++] = one;
            } else {
                span = float2(min(span.x, one.x), max(span.y, one.y));
            }
        }
        if (!put) {
            rest[kept++] = span;
        }
        count = kept;
        [loop] for (uint k = 0u; k < count; ++k) {
            spans[k] = rest[k];
        }
    }
    float whole = 0.0;
    [loop] for (uint k = 0u; k < count; ++k) {
        whole += spans[k].y - spans[k].x;
    }
    if (whole <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float transmittance = 1.0;
    float snowy = 0.0;  // the share of it that is snow
    float deep = 0.0;   // and how far in it lies
    float high = 0.0;   // and how high
    float past = 0.0; // (metres along the stretches)
    for (uint k = 0u; k < k_fall_steps && transmittance > 0.01; ++k) {
        // (Steps longer the farther along, as far off less is made out.)
        const float u1 = float(k + 1u) / float(k_fall_steps);
        const float next = whole * u1 * (0.4 + 0.6 * u1);
        float t = lerp(past, next, jitter);
        [loop] for (uint j = 0u; j < count; ++j) { // (from metres along the stretches to metres along the ray)
            const float long = spans[j].y - spans[j].x;
            if (t <= long || j + 1u == count) {
                t = spans[j].x + min(t, long);
                break;
            }
            t -= long;
        }
        const float3 p = dir * t;
        const float up = max(height_at(s.cam_alt, p) - s.fog_floor, 0.0);
        float inside;
        const float2 fall = fall_at(s, p, up, top, lean, inside);
        const float sigma = fall.x + fall.y;
        if (sigma > 0.0) {
            first = min(first, max(t - (next - past), near));
            end = min(t + (next - past), far);
            const float shown = transmittance * (1.0 - exp(-sigma * (next - past)));
            transmittance -= shown;
            mean += shown * t;
            snowy += shown * (fall.x / sigma);
            deep += shown * inside;
            high += shown * saturate(up / (top + k_fall_top));
        }
        past = next;
    }
    const float shown = 1.0 - transmittance;
    if (shown < 0.001) {
        first = 3.0e38;
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    mean /= shown;
    snowy /= shown;
    deep /= shown;
    high /= shown;
    if (transmittance <= 0.01) {
        transmittance = 0.0;
    }
    // Its light: the sky's from round under the clouds' edge, less far in and up under the base; the
    // ground's from below; the sun's where the clouds let it by. Snow pale, rain a dark grey.
    // (Their mean shade there, not the shadow map's: one look at one distance a texel drew the
    // clouds' shadow over the curtain in wavy bands, and cut it off from its cloud.)
    const float sunlit = cloud_mean_shade_of(s, cloud_here(s, dir.xz * mean));
    const float3 sun = sun_through_cloud(s);
    const float mu = dot(dir, s.sun_direction);
    const float3 grey = float3(0.2126, 0.7152, 0.0722);
    const float3 open = lerp(above, dot(above, grey).xxx, 0.8);
    const float3 land = lerp(below, dot(below, grey).xxx, 0.8);
    const float under = lerp(1.0, 0.72, clamp(deep, -0.4, 1.3)) * lerp(1.0, 0.8, high);
    const float3 snow = open * 0.95 + land * 0.35 + sun * (sunlit * (0.08 + 0.09 * (0.5 - 0.5 * mu) + 0.06 * min(hg_phase(mu, 0.7) * 2.0, 1.5)));
    const float3 rain = open * 0.3 + land * 0.2 + sun * (sunlit * (0.01 + 0.05 * min(hg_phase(mu, 0.8), 1.0)));
    const float3 lit = lerp(rain, snow, snowy) * under + float3(0.8, 0.86, 1.0) * (s.flash * 0.3);
    return float4(through_air(s, air, lit, mean) * (1.0 - transmittance), transmittance);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_clouds(uint3 id : SV_DispatchThreadID) {
    Sky s = load_sky(push.params, push.params_offset);
    if (float(id.x) >= s.half_size.x || float(id.y) >= s.half_size.y) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    // The full-resolution pixel this texel stands for: its ray and depth.
    const uint2 full = min(id.xy * 2u, uint2(s.full_size) - 1u);
    // The ray through the texel's centre (the corner its 2x2 pixels share,
    // where the upsample in clouds_at puts it).
    const float2 centre = min(float2(id.xy * 2u) + 1.0, s.full_size);
    const float2 ndc = float2((centre.x / f.width) * 2.0 - 1.0, 1.0 - (centre.y / f.height) * 2.0);
    const float3 ray = f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
    const float ray_length = length(ray);
    const float3 dir = ray / ray_length;
    const float depth = read_texture_float(s.depth).Load(int3(int2(full), 0));
    // Reverse-Z with no far plane: view depth is near / depth.
    const float scene = depth > 0.0 ? f.near_plane / depth * ray_length : 3.0e38;
    const float scene_km = min(scene * 0.001, k_no_cloud_km);

    g_uv = centre / s.full_size;
    // (Weather zones: those the ray comes by, or its samples' light on the way to the sun.)
    s.zones_on = zones_along(s, dir, 1.1 * max(s.cloud_top - s.cloud_base, 0.0) * length(s.sun_direction.xz) + k_zone_cloud_bends +
                                         k_fall_lean * max(s.cloud_base - s.fog_floor, 0.0)); // (their rims' bends, and what falls leaning)
    const AirAlong air = air_along(s, dir);
    float3 light = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float first = k_no_cloud_km;
    // Where the ray first comes near a thunderstorm's core (metres): the
    // layer's clouds before it are laid in front of the storms, the rest
    // behind (light_before, transmittance_before: the layer's up to there).
    float split = 3.0e38;
    for (uint i = 0u; i < s.storm_count; ++i) {
        const Storm c = load_storm(push.params, push.params_offset, i);
        float t0;
        float t1;
        if (storm_bounds(c.xz, c.radius * 1.1, dir, t0, t1)) {
            split = min(split, t0);
        }
        // Or where it comes into the anvil's bounds at the anvil's heights (rays that cross only
        // the anvil, from over a deck: else the whole layer counted as in front of the storm,
        // its anvil cut off round the core, or skipped where the deck shut the ray).
        if (storm_bounds(c.xz, storm_bound(c, storm_lean(s, c)), dir, t0, t1)) {
            const float anvil_low = c.base + (c.top - c.base) * 0.4; // (storm_envelope's floor)
            if (dir.y > 1e-5) {
                t0 = max(t0, (anvil_low - s.cam_alt) / dir.y);
            } else if (dir.y < -1e-5) {
                t1 = min(t1, (s.cam_alt - anvil_low) / -dir.y);
            } else if (s.cam_alt < anvil_low) {
                t1 = -1.0;
            }
            if (t1 > t0) {
                split = min(split, t0);
            }
        }
    }
    float3 light_before = float3(0.0, 0.0, 0.0);
    float transmittance_before = 1.0;
    bool split_seen = false;
    float opaque = 3.0e38; // where the layer's clouds shut the ray
    const float2 span = cloud_span(s, dir);
    const float enter = span.x;
    const float leave = min(min(span.y, scene), enter + 40000.0);
    // How far off the layer fades into the sky behind it: past its own height
    // over a high camera (looking down on a deck from 50 km it stays).
    const float fade_from = 25000.0 + max(s.cam_alt - s.cloud_top, 0.0);
    const float2 met = cloud_here(s, dir.xz * enter); // (the clouds where the ray comes to them)
    const bool clouds = s.zone_count > 0u ? s.zone_clouds != 0u : s.cloud_cover > 0.0 && s.cloud_density > 0.0;
    // (None through a fog that hides them, as a blizzard's.)
    const bool hidden = clouds && air.fog_on && leave > enter && s.cam_alt < s.cloud_base &&
                        fog_along(s, dir, min(enter, 30000.0)).x < (bright_behind(s, dir) ? k_fog_hides_sun : 0.003);
    if (leave > enter && enter < fade_from + 35000.0 && clouds && !hidden) {
        const uint steps = clamp(uint(s.cloud_steps), 8u, 256u);
        const float ds = (leave - enter) / float(steps);
        const float mu = dot(dir, s.sun_direction);
        const float3 phases = cloud_phases(mu);
        // Under a broad deck the light from all round is the deck's own (the
        // sun's, scattered through it many times): grey, not the blue sky's.
        const float3 lum = float3(0.2126, 0.7152, 0.0722);
        const float3 above = sky_light_of(s); // (the physical sky's own, or the flat colours)
        const float3 below = ground_light_of(s);
        // (The physical sky's deck holds the sunlight it scatters already.)
        const float sun_share = (s.atmosphere & 4u) != 0u ? 0.0 : 0.15;
        const float deck = dot(above, lum) + dot(s.sun_light, lum) * sun_share * saturate(s.sun_direction.y * 2.0);
        const float3 deck_light = float3(deck, deck, deck);
        // Steps through clear air go two at a time (the pattern alone says
        // where there is none); the billows and the light only where it says
        // there may be.
        float t = enter + ds * dither(id.xy);
        float clear_until = max(t - ds, 0.0); // the last sample known clear
        // The edges' detail is about 26 to 420 m: gone where a step or a
        // pixel spans more than a few tens of metres.
        const float pixel = max(s.pixel_angle, 1e-5) * 2.0; // (half resolution)
        // Where a giant has stirred the clouds, the hole's walls are a few
        // tens of metres thick, far less than a step out over a deck (up to
        // most of a kilometre): stepped over at the same offsets in every
        // pixel, they showed as stripes. So through stirred cloud (the map,
        // read only while a stir is on) the steps shorten to the pixel's
        // size or k_stir_step, whichever is longer, on a budget of their own.
        // Where the fine steps begin, their offset is the pixel's own
        // (hashed: white, not the coarse steps' interleaved gradient, whose
        // diagonals showed through as stripes). All of the stirred cloud
        // takes them: inside a hole the clear air's double steps jumped its
        // far wall; and a coarse step looks ahead along itself for a stirred
        // patch it would stride over.
        const bool stirring = (s.flags & 4u) != 0u;
        uint fine_left = k_stir_fine_steps;
        bool fine_begun = false;
        float3 last_in = float3(0.0, 0.0, 0.0); // the light scattered in at the last cloudy sample
        for (uint i = 0; i < steps + k_stir_fine_steps && t < leave && transmittance > 0.01; ++i) {
            if (!split_seen && t >= split) {
                split_seen = true;
                light_before = light;
                transmittance_before = transmittance;
            }
            const float3 p = dir * t;
            float h;
            float torn;
            const float outline = cloud_outline(s, p, h, torn);
            float step = ds;
            bool fine = false; // (a fine step may come out as long as ds: told apart by this, not its length)
            if (stirring && fine_left > 0u && h > 0.0 && h < 1.0) {
                const float2 stir = cloud_stir(s, p.xz, h);
                if (stir.x + stir.y > 0.01) {
                    fine = true;
                    step = min(ds, max(k_stir_step, t * pixel * 2.0));
                    --fine_left;
                    if (!fine_begun) {
                        // The first fine step a hashed share of one long: the
                        // ones after land at the pixel's own offset.
                        fine_begun = true;
                        uint k = id.x * 1973u + id.y * 9277u + 26699u;
                        k = (k ^ (k >> 16)) * 0x7feb352du;
                        k = (k ^ (k >> 15)) * 0x846ca68bu;
                        k ^= k >> 16;
                        step *= max(float(k & 0xffffu) / 65536.0, 1.0 / 64.0);
                    }
                }
            }
            if (outline <= 0.0 && !fine) {
                step = ds * 2.0; // (clear air: two at a time)
            }
            if (stirring && fine_left > 0u && !fine) {
                // A coarse step can stride over a stirred patch whole (its
                // first sample landing past the hole): looked ahead along it
                // at eighths, and stopped at the first stirred point.
                for (uint k = 1u; k < 8u; ++k) {
                    const float ahead = t + step * (float(k) * 0.125);
                    const float3 q = dir * ahead;
                    const float qh = (height_at(s.cam_alt, q) - s.cloud_base) / max(s.cloud_top - s.cloud_base, 1.0);
                    if (qh > 0.0 && qh < 1.0) {
                        const float2 qs = cloud_stir(s, q.xz, qh);
                        if (qs.x + qs.y > 0.01) {
                            step = max(ahead - t, t * 1e-4);
                            break;
                        }
                    }
                }
            }
            if (outline <= 0.0) {
                clear_until = t;
                t += step;
                continue;
            }
            const float detail = 1.0 - saturate((max(ds, t * pixel * 4.0) - 60.0) / 120.0);
            const float shape = cloud_shape_of(s, p, outline, h, torn, detail);
            if (shape > 0.0) {
                if (first >= k_no_cloud_km) {
                    first = clear_until * 0.001;
                }
                const float2 here = cloud_here(s, p.xz);
                const float sigma = shape * (here.y * k_cloud_extinction);
                // Lower in a cloud, less of the sky's light reaches in.
                const float3 ambient = lerp(lerp(below * 0.5 + above * 0.3, above, h), deck_light, here.x) *
                                       lerp(0.7, 1.0, h);
                // The sky's light from all round, scattered evenly (a third reaches the eye).
                const float3 in_light =
                    through_air(s, air, s.sun_light * cloud_sun_scatter(tau_to_sun(s, p), phases) + ambient * 0.33, t);
                const float step_t = exp(-sigma * step);
                // Energy-conserving: the light scattered in over the step, as it is attenuated.
                light += transmittance * in_light * (1.0 - step_t);
                transmittance *= step_t;
                last_in = in_light;
            } else {
                clear_until = t;
            }
            t += step;
        }
        // Under a shut deck its thin places are still cloud (a mottled overcast lets up to
        // a third through at a high sun: the disc there was a crisp ball with no sunlight
        // on the ground, the shadow map's deck being shut). What little comes through is
        // taken as the cloud's own light: a bright patch where the sun stands, no ball.
        const float shut_deck = smoothstep(0.75, 1.0, saturate(met.x * 1.2 + 0.03));
        if (shut_deck > 0.0 && transmittance > 0.01 && transmittance < 0.6) {
            const float shut = shut_deck * (1.0 - smoothstep(0.3, 0.6, transmittance));
            light += transmittance * shut * last_in;
            transmittance *= 1.0 - shut;
        }
        if (transmittance <= 0.01) {
            opaque = t;
            // Shut: the march stops at a hundredth, but a deck goes on far
            // deeper (the sun's disc, 2000 times the sky, showed through
            // that hundredth crisp under overcast). The rest is the cloud's own light.
            light += transmittance * last_in;
            transmittance = 0.0;
        }
        if (!split_seen) {
            light_before = light;
            transmittance_before = transmittance;
        }
        // Far clouds fade into the sky behind them.
        const float fade = saturate((enter - fade_from) / 30000.0);
        light *= 1.0 - fade;
        transmittance = lerp(transmittance, 1.0, fade);
        light_before *= 1.0 - fade;
        transmittance_before = lerp(transmittance_before, 1.0, fade);
        if (fade > 0.0) {
            opaque = 3.0e38;
        }
        if (transmittance > 0.999) {
            first = k_no_cloud_km;
        }
    }
    // (Only where the layer's clouds are along it: past them the march's end says nothing.)
    float storm_first = 3.0e38; // metres to the nearest thunderstorm along it
    float end_km = leave > enter && first < k_no_cloud_km ? min(leave * 0.001, k_no_cloud_km) : k_no_cloud_km;
    if (s.storm_count > 0u && transmittance_before > 0.01) {
        // The thunderstorms (nearest first, as the CPU lists them), each
        // marched on its own up to where the layer's clouds shut the ray,
        // laid over one another in that order (they seldom overlap); then
        // between the layer's clouds in front of them and those behind.
        const float3 phases = cloud_phases(dot(dir, s.sun_direction));
        const float3 above = sky_light_of(s);
        const float3 below = ground_light_of(s);
        const float jitter = dither(id.xy);
        float reach = min(scene, hidden ? min(opaque, enter) : opaque);
        // Over a shut deck, looking down: a storm's parts under its top are hidden in it (its
        // rain and the tower's foot, laid over the deck as a grey cylinder seen from high up).
        // (Eased in with the deck's cover and density: no pop as a weather blend shuts it; on the
        // round deck, as cloud_span draws it.)
        const float shut = smoothstep(0.85, 0.95, met.x) * saturate(met.y * 4.0);
        if (s.cam_alt > s.cloud_top && shut > 0.0) {
            const float2 deck = sphere_hits(s.cam_alt, s.cloud_top, dir.y);
            if (deck.x > 0.0) {
                reach = min(reach, deck.x + (1.0 - shut) * 2.0e5);
            }
        }
        float3 storm_light = float3(0.0, 0.0, 0.0);
        float storm_through = 1.0;
        float nearest = 3.0e38;
        float last = 0.0;
        uint near_left = k_storm_near_steps; // (one budget for all of them: the cost a pixel can take is bounded)
        for (uint i = 0u; i < s.storm_count && storm_through > 0.01; ++i) {
            const Storm c = load_storm(push.params, push.params_offset, i);
            float from;
            float to;
            const float4 m = march_storm(s, c, dir, reach, jitter, phases, above, below, near_left, air, from, to);
            if (m.a < 0.999) {
                storm_light += storm_through * m.rgb;
                storm_through *= m.a;
                nearest = min(nearest, from);
                last = max(last, to);
            }
        }
        if (nearest < 3.0e38) {
            // The layer's light behind the split, as seen from the split.
            const float3 behind = (light - light_before) / max(transmittance_before, 1e-4);
            const float behind_through = transmittance / max(transmittance_before, 1e-4);
            light = light_before + transmittance_before * (storm_light + storm_through * behind);
            transmittance = transmittance_before * storm_through * behind_through;
            first = min(first, nearest * 0.001);
            storm_first = nearest;
            end_km = min(max(end_km < k_no_cloud_km ? end_km : 0.0, last * 0.001), k_no_cloud_km);
        }
    }
    if (s.zone_count > 0u) {
        // What falls in the weather zones. It is under the layer: before it for a camera down there,
        // behind it for one over it (one order going over to the other through the base), and
        // behind a thunderstorm that stands nearer.
        float from;
        float to;
        float mean;
        const float4 m = march_fall(s, dir, scene, dither(id.xy), sky_light_of(s), ground_light_of(s), air, from, to, mean);
        if (m.a < 0.999) {
            const float behind = storm_first < mean ? 1.0 : smoothstep(s.cloud_base, s.cloud_base + k_fall_top, s.cam_alt);
            light = lerp(m.rgb + m.a * light, light + transmittance * m.rgb, behind);
            // (Where the cloud is said to begin and end: between the two's, by how much each shows. A
            // thin curtain close by must not put a deck kilometres off at the camera's feet.)
            const float shown = 1.0 - transmittance;
            const float falls = (1.0 - m.a) / max(1.0 - m.a + shown * m.a, 1e-4);
            const bool alone = first >= k_no_cloud_km;
            first = alone ? from * 0.001 : lerp(first, from * 0.001, first > from * 0.001 ? falls : 0.0);
            end_km = min(max(alone ? 0.0 : end_km, to * 0.001), k_no_cloud_km);
            transmittance *= m.a;
        }
    }
    // (By night the moon's light on them as the rods see it: grey, not a low moon's orange.)
    light = night_seen_by(s.night, light);
    write_texture(push.target)[id.xy] = float4(min(light, float3(60000.0, 60000.0, 60000.0)), transmittance);
    // .z: where the march ended (km), so a pixel nearer than that (the far
    // field's voxels, not in depth) takes only the clouds in front of it.
    // (The fog over the scene itself: how much of its light is out of the storm's shade.)
    float fog_lit = 1.0;
    if (air.fog_on) {
        const float reach = min(scene, 30000.0);
        fog_lit = fog_lit_to(air, reach, fog_along(s, dir, reach).x);
    }
    write_texture(push.target_b)[id.xy] = float4(first, scene_km, end_km, fog_lit);
}

// The clouds' light and transmittance averaged over the 3x3 texels round
// each (push.bodies: the march's own target), only those whose scene is as
// far as its own (within a tenth of a doubling, as clouds_at blends: the
// sky's never mixed with a near hill's). The march starts each texel's
// steps at a fixed dither, even over every 3x3 texels: over thin cloud,
// stepped hundreds of metres at a time, that pattern itself showed, as
// diagonal hatching that crawled as the clouds drifted (no frames blended).
// Their distances too (push.bodies_offset: the march's, a read descriptor;
// push.target_b: Sky::clouds_b): where the clouds begin and end is the mean
// of the cloudy texels', by how much each hides. Left as marched, the
// dither showed again through them wherever fog or rain lay before the
// clouds (each texel's cloud fogged over its own dithered distance: a weave
// over the whole night sky), and a texel whose steps had missed a thin
// cloud whole stood clear among its neighbours, a grid of dots; a bolt
// going up into the base was cut into dots by the same.
[numthreads(8, 8, 1)]
void cs_cloud_filter(uint3 id : SV_DispatchThreadID) {
    const Sky s = load_sky(push.params, push.params_offset);
    if (float(id.x) >= s.half_size.x || float(id.y) >= s.half_size.y) {
        return;
    }
    Texture2D<float4> raw = read_texture(push.bodies);
    Texture2D<float4> raw_b = read_texture(push.bodies_offset);
    const int2 hsize = int2(s.half_size);
    const int2 at = int2(id.xy);
    const float4 own = raw.Load(int3(at, 0));
    const float4 own_b = raw_b.Load(int3(at, 0));
    const float want = log2(own_b.y + 1.0);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    float total = 0.0;
    float2 begin = float2(0.0, 0.0); // km to the first cloud times its weight; the weights
    float2 finish = float2(0.0, 0.0);
    bool cloudy = false;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            const int2 q = clamp(at + int2(x, y), int2(0, 0), hsize - 1);
            const float4 a = raw.Load(int3(q, 0));
            const float4 b = raw_b.Load(int3(q, 0));
            if (abs(log2(b.y + 1.0) - want) > 0.1) {
                continue;
            }
            sum += a;
            total += 1.0;
            cloudy = cloudy || a.a < 0.999; // (as the march: above that it calls a texel clear, no distance kept)
            const float hides = max(1.0 - a.a, 1e-3);
            if (b.x < k_no_cloud_km) {
                begin += float2(b.x, 1.0) * hides;
            }
            if (b.z < k_no_cloud_km) {
                finish += float2(b.z, 1.0) * hides;
            }
        }
    }
    // (Clear sky stays exactly clear, and as far off as nothing met.)
    if (!cloudy || total <= 0.0) {
        write_texture(push.target)[id.xy] = own;
        write_texture(push.target_b)[id.xy] = own_b;
        return;
    }
    write_texture(push.target)[id.xy] = sum / total;
    // (No farther than the texel's own scene: a hillside in the cloud is not put before the
    // mean of its neighbours' and so shown clear.)
    const float first = begin.y > 0.0 ? min(begin.x / begin.y, own_b.y) : k_no_cloud_km;
    const float last = finish.y > 0.0 ? max(finish.x / finish.y, min(first, k_no_cloud_km)) : k_no_cloud_km;
    write_texture(push.target_b)[id.xy] = float4(first, own_b.y, min(last, k_no_cloud_km), own_b.w);
}

// --- The cloud stir map: where big bodies push the clouds aside ---------------

// Each texel of a square that follows the camera (in the clouds' frame, so
// it drifts with them): last frame's (moved by the texels the square moved,
// healing a little: the cleared share closes over a minute or so), and the
// bodies reaching into the layer now (pick_cloud_bodies: camera-relative,
// cut to the layer). Across the ground, within 1 to 1.6 radii of a body's axis
// the clouds are cleared; from 1.3 to 4.2 radii they pile up (pushed
// aside). b and a: the heights through the layer (0 base, 1 top) the
// stirring reaches from and to (a hand dipped into a cloud's top clears
// the top only), each times r + g, so a bilinear read divides them by its
// own r + g and blends a texel's heights only by how stirred it is (an
// unstirred texel beside one would otherwise pull them toward nothing,
// and the hole's walls would step with the texels). A wake in the world,
// not a screen history (rule 2).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_cloud_stir(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_stir_size || id.y >= k_stir_size) {
        return;
    }
    const Sky s = load_sky(push.params, push.params_offset);
    const int2 shift = int2(int(s.stir_shift << 16u) >> 16, int(s.stir_shift) >> 16);
    const int2 from = int2(id.xy) + shift;
    float4 kept = float4(0.0, 0.0, 0.0, 0.0);
    float low = 1.0;
    float high = 0.0;
    if ((s.stir_keep > 0.0 || s.stir_rim_keep > 0.0) && all(from >= 0) && all(from < int(k_stir_size))) {
        kept = read_texture(s.cloud_stir_last).Load(int3(from, 0));
        const float had = kept.r + kept.g;
        if (had > 0.004) {
            low = kept.b / had;
            high = kept.a / had;
        }
        kept.rg *= float2(s.stir_keep, s.stir_rim_keep);
    }
    const float texel = s.stir_size / float(k_stir_size);
    const float2 q = s.stir_origin + (float2(id.xy) + 0.5) * texel;
    const float base = s.cloud_base - s.cam_alt; // camera-relative
    const float thick = max(s.cloud_top - s.cloud_base, 1.0);
    float cleared = 0.0;
    float piled = 0.0;
    ByteAddressBuffer bodies = read_buffer(push.bodies);
    const uint count = min(s.cloud_bodies, 32u);
    for (uint i = 0; i < count; ++i) {
        const float4 a = asfloat(bodies.Load4(push.bodies_offset + i * 32));
        const float3 b = asfloat(bodies.Load3(push.bodies_offset + i * 32 + 16));
        // The distance across the ground to the part's axis (an upright limb: to its point).
        const float2 along = b.xz - a.xz;
        const float t = saturate(dot(q - a.xz, along) / max(dot(along, along), 1e-6));
        const float d = length(a.xz + along * t - q);
        const float r = max(a.w, 0.5 * texel);
        const float c = 1.0 - smoothstep(1.0 * r, 1.6 * r, d);
        const float g = smoothstep(1.3 * r, 1.9 * r, d) * (1.0 - smoothstep(2.6 * r, 4.2 * r, d));
        if (max(c, g) > 0.0) {
            low = min(low, (min(a.y, b.y) - r - base) / thick);
            high = max(high, (max(a.y, b.y) + r - base) / thick);
        }
        cleared = max(cleared, c);
        piled = max(piled, g);
    }
    // (Kept unmasked by what is cleared: cloud_stir takes the pile only
    // where it is not; masked here it would fade again every frame.)
    const float c = max(kept.r, cleared);
    const float g = max(kept.g, piled);
    // The weight as the half floats will hold it, so the next frame and
    // cloud_stir divide by exactly what was multiplied.
    const float w = f16tof32(f32tof16(c)) + f16tof32(f32tof16(g));
    write_texture(push.target)[id.xy] = w > 0.004 ? float4(c, g, low * w, high * w) : float4(0.0, 0.0, 0.0, 0.0);
}

// --- Cover from above (rain and snow) ------------------------------------------

// What is on top over each metre round the camera: the camera-relative
// height where a ray straight down first meets the voxel world (-1e9:
// nothing), less the voxel it met (the surface is
// somewhere in that voxel: so what is on top is never judged under
// itself). Rain and snow reach only what is at that height; what is under
// a roof, a bridge or a tree stays dry. Marched in two parts: from the top
// of the coarsest window (at most 800 m up) down to the top of the finest
// window holding the column, then down that window (a march only goes to
// coarser levels, so the second part finds the ground near the camera on
// its finest voxels).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_weather_cover(uint3 id : SV_DispatchThreadID) {
    if (id.x >= k_cover_size || id.y >= k_cover_size) {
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
    float height = -1.0e9;
    if (w.level_count > 0u) {
        const float texel = s.cover_size / float(k_cover_size);
        const float2 xz = s.cover_origin + (float2(id.xy) + 0.5) * texel;
        ByteAddressBuffer levels = read_buffer(w.levels);
        const float n = float(w.bricks_per_axis);
        const Level coarsest = load_level(levels, w.levels_offset, w.level_count - 1u);
        const float top = min(coarsest.origin.y + n * coarsest.brick_size - 0.001, 800.0);
        // The finest window holding this column.
        uint fine = w.level_count;
        float fine_top = top;
        for (uint i = 0; i < w.level_count; ++i) {
            const Level c = load_level(levels, w.levels_offset, i);
            const float size = n * c.brick_size;
            if (xz.x >= c.origin.x && xz.x < c.origin.x + size && xz.y >= c.origin.z && xz.y < c.origin.z + size) {
                fine = i;
                fine_top = min(c.origin.y + size - 0.001, top);
                break;
            }
        }
        const float3 down = float3(0.0, -1.0, 0.0);
        const float4 no_skip = float4(0.0, 0.0, 0.0, -1.0);
        const float4 no_ground = float4(0.0, 0.0, 0.0, 0.0);
        float hit_t;
        uint packed;
        uint hit_at;
        float hit_voxel;
        float4 woods;
        float3 hit = float3(0.0, 0.0, 0.0);
        bool found = false;
        if (fine < w.level_count) {
            // (Far woods' slabs flat: what is met is their top, the slab under it.)
            if (fine_top < top && march_voxels_carved(w, float3(xz.x, top, xz.y), down, 0u, 0.0, top - fine_top, no_skip,
                                                      no_ground, false, false, hit_t, packed, hit_at, hit_voxel, woods)) {
                hit = float3(xz.x, top - hit_t, xz.y);
                found = true;
            } else if (march_voxels_carved(w, float3(xz.x, fine_top, xz.y), down, fine, 0.0, 4000.0, no_skip, no_ground,
                                           false, false, hit_t, packed, hit_at, hit_voxel, woods)) {
                hit = float3(xz.x, fine_top - hit_t, xz.y);
                found = true;
            }
        }
        if (found) {
            height = hit.y - voxel_fill(packed) * hit_voxel; // the voxel it met, whichever level (a cut one: its slab)
        }
    }
    write_texture_float(push.target)[id.xy] = height;
    // Big bodies (a giant's capsules: she is not in the voxel world) stop what falls too,
    // in a map of its own (`target_b`: surfaces stay as wet and snowy under her as beside
    // her): under a capsule's axis, within its radius of it across the ground. (The axis's
    // height where it passes over the column: the higher end of that stretch.)
    if (s.cover_bodies != 0u) {
        const float texel = s.cover_size / float(k_cover_size);
        const float2 q = s.cover_origin + (float2(id.xy) + 0.5) * texel;
        ByteAddressBuffer bodies = read_buffer(push.bodies);
        const uint count = min(s.cover_bodies, k_cover_bodies);
        for (uint i = 0; i < count; ++i) {
            const float4 a = asfloat(bodies.Load4(push.bodies_offset + i * 32));
            const float3 b = asfloat(bodies.Load3(push.bodies_offset + i * 32 + 16));
            // The stretch of the axis within the radius of this column across the ground
            // (|from + along t| < r: a quadratic in t), and its higher end.
            const float2 along = b.xz - a.xz;
            const float2 from = a.xz - q;
            const float aa = dot(along, along);
            const float cc = dot(from, from) - a.w * a.w;
            float t0 = 0.0;
            float t1 = 1.0;
            bool over = cc < 0.0; // (an upright limb: all of it, or none)
            if (aa > 1e-6) {
                const float bb = dot(from, along);
                const float disc = bb * bb - aa * cc;
                over = disc > 0.0;
                if (over) {
                    const float root = sqrt(disc);
                    t0 = max((-bb - root) / aa, 0.0);
                    t1 = min((-bb + root) / aa, 1.0);
                    over = t0 <= t1;
                }
            }
            if (over) {
                height = max(height, max(lerp(a.y, b.y, t0), lerp(a.y, b.y, t1)));
            }
        }
        write_texture_float(push.target_b)[id.xy] = height;
    }
}
