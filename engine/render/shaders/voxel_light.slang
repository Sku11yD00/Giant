// Lights voxel bricks (src/voxel_light.h): for each filled voxel of the
// bricks listed, whether the sun reaches it (a march through the voxel
// world towards the sun) and the bounce and sky light reaching it (six
// cones, voxel_gi.slang), into its light word. Bricks just put in the pool
// are first cleared to "not lit" (cs_clear), so nothing reads what the pool
// index held before.
//
// Lamps (src/voxel_lamps.h): each brick lists the lamps reaching it; a
// voxel adds each one's light (with a march towards it for its shadow)
// into its lamp word.
//
// Layouts: LightPush and LightJob in src/gpu_layout.h.
#include "voxel_gi.slang"
#include "lights.slang"

struct LightPush {
    uint frame;
    uint frame_offset;
    uint jobs;     // LightJob each (cs_light), or u32 pool indices (cs_clear)
    uint jobs_offset;
    uint count;
    uint pool;
    uint table;
    uint levels;
    uint levels_offset;
    uint level_count;
    uint bricks_per_axis;
    uint light;    // write descriptor of the light pool
    uint lamps;    // write descriptor of the lamp words (lamps_on 0: none)
    uint lamps_on;
    uint lamp_lights; // gpu::Light each, then the jobs' entries
    uint lamp_lights_offset;
    uint lamp_entries_offset;
    uint bodies;      // gpu::VoxelBody each, then the jobs' entries
    uint bodies_offset;
    uint body_entries_offset;
};
ConstantBuffer<LightPush> push : register(b0);

// One group row per brick: 2 groups of 64 threads, 4 words each.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_clear(uint3 id : SV_DispatchThreadID) {
    if (id.y >= push.count || id.x * 4 >= k_brick_voxels) {
        return;
    }
    const uint index = read_buffer(push.jobs).Load(push.jobs_offset + id.y * 4);
    write_buffer(push.light).Store4((index * k_brick_voxels + id.x * 4) * 4, uint4(0, 0, 0, 0));
    if (push.lamps_on != 0u) {
        write_buffer(push.lamps).Store4((index * k_brick_voxels + id.x * 4) * 4, uint4(0, 0, 0, 0));
    }
}

// The light a lamp gives a voxel (centre, normal, size; `origin` a voxel out
// along the normal), over pi as light words hold it; 0 where the voxel
// world stands between them. Coarse voxels are much bigger than a lamp's
// reach: the light is taken over the voxel (from its nearest point for the
// reach, at least half a voxel away, the normal wrapped as the lamp gets
// inside it, a voxel only grazed by its reach taking as much less) so a
// distant town's lamps still light the coarse ground, and about as much.
float3 lamp_on_voxel(VoxelWorld w, LocalLight lamp, float3 centre, float3 n, float size, float3 origin, uint level) {
    const float3 to_light = lamp.position - centre;
    const float len = length(to_light);
    const float reach = max(len - 0.87 * size, 0.0);
    if (!(reach < lamp.range)) {
        return float3(0.0, 0.0, 0.0);
    }
    const float3 l = len > 1e-6 ? to_light / len : n; // (at its centre: straight on)
    const float q = reach * reach / (lamp.range * lamp.range);
    const float window = saturate(1.0 - q * q);
    const float d2 = max(len * len, 0.25 * size * size) + lamp.source_radius * lamp.source_radius;
    const float inside = saturate(size / max(len, 1e-6) - 0.5);
    const float n_dot_l = lerp(saturate(dot(n, l)), saturate(dot(n, l) * 0.5 + 0.5), inside);
    const float cone = saturate(dot(-l, lamp.direction) * lamp.spot_scale + lamp.spot_offset);
    // How much of the voxel its reach covers, roughly (1 for small voxels).
    const float covered = saturate((lamp.range - max(len - 0.5 * size, 0.0)) / min(lamp.range, size));
    const float3 light = lamp.color * (window * window / d2 * cone * cone * n_dot_l * covered / k_gi_pi);
    if (max(light.x, max(light.y, light.z)) < 1e-5) {
        return float3(0.0, 0.0, 0.0);
    }
    if (len < 0.87 * size) {
        return light; // the lamp in the voxel itself: nothing between
    }
    // Its shadow: the voxel world between (the lamp's own fitting, within a
    // couple of voxels of it, left out; the voxel's own surface too).
    const float3 from = origin;
    const float3 to = lamp.position - from;
    const float dist = length(to);
    if (dist <= size) {
        return light;
    }
    float hit_t;
    uint hit;
    uint hit_at;
    const bool blocked = march_voxels_from(w, from, to / dist, level, size * 0.5, dist, float4(lamp.position, 0.1),
                                           float4(n, dot(n, centre) + size), hit_t, hit, hit_at);
    return blocked ? float3(0.0, 0.0, 0.0) : light;
}

// --- Characters' bodies (src/voxel_bodies.h) --------------------------------
//
// The capsules a brick lists: each shades its voxels from the sun, hides
// its share of their sky and bounce light, and sends on the sunlight that
// falls on it.
static const uint k_max_voxel_bodies = 12;
static const uint k_voxel_body_bytes = 48;

struct VoxelBody {
    float3 a;
    float radius;
    float3 b;
    float weight;
    float3 albedo;
};

VoxelBody load_body(ByteAddressBuffer buffer, uint at) {
    VoxelBody body;
    const float4 a = asfloat(buffer.Load4(at));
    const float4 b = asfloat(buffer.Load4(at + 16));
    body.a = a.xyz;
    body.radius = a.w;
    body.b = b.xyz;
    body.weight = b.w;
    body.albedo = asfloat(buffer.Load3(at + 32));
    return body;
}

// The point of the capsule's axis nearest `p`.
float3 body_axis_point(VoxelBody body, float3 p) {
    const float3 ab = body.b - body.a;
    const float h = saturate(dot(p - body.a, ab) / max(dot(ab, ab), 1e-12));
    return body.a + ab * h;
}

// Whether the ray from `o` along unit `d` meets the capsule: the ray's and
// the axis's nearest points are within its radius, ahead of `o`.
bool body_blocks(VoxelBody body, float3 o, float3 d) {
    const float3 u = body.b - body.a;
    const float3 w = body.a - o;
    const float uu = dot(u, u);
    const float ud = dot(u, d);
    const float uw = dot(u, w);
    const float dw = dot(d, w);
    const float det = uu - ud * ud;
    float s = det > 1e-6 * max(uu, 1.0) ? saturate((ud * dw - uw) / det) : 0.0;
    float t = max(dw + s * ud, 0.0);
    if (uu > 1e-12) {
        s = saturate((t * ud - uw) / uu);
    }
    t = max(dw + s * ud, 0.0);
    const float3 gap = body.a + u * s - (o + d * t);
    return t > 0.0 && dot(gap, gap) <= body.radius * body.radius;
}

// The mean brightness of a matt ball lit by the sun, seen from where the
// angle between the sun and the eye at the ball is acos(`c`): 2/3 lit
// full on, none from behind (times its colour and the sun's light over pi).
float lit_ball(float c) {
    const float alpha = acos(clamp(c, -1.0, 1.0));
    return (2.0 / (3.0 * k_gi_pi)) * (sin(alpha) + (k_gi_pi - alpha) * cos(alpha));
}

groupshared uint g_filled[k_brick_voxels];
groupshared uint g_count;
groupshared float g_body_sun[k_max_voxel_bodies]; // per listed body: whether the sun reaches it

// One group per brick. Its filled voxels are listed first, then shared out
// evenly (a brick is mostly empty: a surface's shell).
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_light(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (group.x >= push.count) {
        return;
    }
    ByteAddressBuffer jobs = read_buffer(push.jobs);
    const uint at = push.jobs_offset + group.x * 32;
    const uint4 head = jobs.Load4(at);
    const int3 brick = asint(jobs.Load4(at + 16)).xyz;
    const uint index = head.x;
    const uint level = head.y;
    ByteAddressBuffer pool = read_buffer(push.pool);
    RWByteAddressBuffer light = write_buffer(push.light);
    const uint base = index * k_brick_bytes;

    if (lane == 0) {
        g_count = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 0; k < k_brick_voxels / 64; ++k) {
        const uint i = lane + k * 64;
        const uint word = pool.Load(base + (i >> 5) * 4);
        if (((word >> (i & 31u)) & 1u) != 0u) {
            uint slot;
            InterlockedAdd(g_count, 1u, slot);
            g_filled[slot] = i;
        } else {
            light.Store((index * k_brick_voxels + i) * 4, 0u); // empty: never read
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const Frame f = load_frame(push.frame, push.frame_offset);
    VoxelWorld w;
    w.pool = push.pool;
    w.table = push.table;
    w.levels = push.levels;
    w.levels_offset = push.levels_offset;
    w.level_count = push.level_count;
    w.bricks_per_axis = push.bricks_per_axis;
    w.stand_ins = 0u; // everything casts and bounces
    w.lamps = push.lamps;
    w.lamps_on = push.lamps_on;
    const Level l = load_level(read_buffer(push.levels), push.levels_offset, level);
    const float3 brick_min = l.origin + float3(brick - l.brick) * l.brick_size;
    const float size = l.brick_size / 8.0;
    const float3 sun_dir = f.sun_direction.xyz;
    const bool sun_up = dot(sun_dir, sun_dir) > 0.5;
    // Its bodies: whether the sun reaches each (one march a body a brick, from
    // just outside it on the sun's side through the voxel world).
    const uint body_word = jobs.Load(at + 28);
    const uint body_first = body_word >> 4;
    const uint body_count = min(body_word & 15u, k_max_voxel_bodies);
    ByteAddressBuffer bodies = read_buffer(push.bodies);
    if (lane < body_count) {
        float lit = 0.0;
        if (sun_up) {
            const VoxelBody body = load_body(
                bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + lane) * 4) * k_voxel_body_bytes);
            const float3 from = (body.a + body.b) * 0.5 + sun_dir * (body.radius + size);
            float hit_t;
            uint hit;
            uint hit_at;
            lit = march_voxels_from(w, from, sun_dir, level, size * 0.5, 3.0e38, float4(0.0, 0.0, 0.0, -1.0),
                                    float4(0.0, 0.0, 0.0, 0.0), hit_t, hit, hit_at)
                      ? 0.0
                      : 1.0;
        }
        g_body_sun[lane] = lit;
    }
    if (body_count != 0u) {
        GroupMemoryBarrierWithGroupSync();
    }
    const uint count = g_count;
    for (uint j = lane; j < count; j += 64) {
        const uint i = g_filled[j];
        const uint packed = pool.Load(base + 64 + i * 4);
        const float3 n = unpack_normal(packed);
        const float3 centre = brick_min + (float3(float(i & 7u), float((i >> 3) & 7u), float(i >> 6)) + 0.5) * size;
        // Out of its own voxel first, along the normal.
        const float3 origin = centre + n * size;
        bool sun = false;
        // Its bodies: one between it and the sun shades it; each hides the
        // share of its sky and bounce light a ball there would (the cosine
        // times the ball's solid angle over pi, as the character occlusion
        // pass takes it, by the weight that is the voxel light's) and sends
        // on the sunlight on it, and by that weight the sky's.
        bool body_shade = false;
        float body_through = 1.0;
        float3 body_light = float3(0.0, 0.0, 0.0);
        float body_most = 0.0;
        float3 body_towards = float3(0.0, 0.0, 0.0);
        float body_gap = 0.0;
        for (uint q = 0; q < body_count; ++q) {
            const VoxelBody body = load_body(
                bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + q) * 4) * k_voxel_body_bytes);
            body_shade = body_shade || (sun_up && body_blocks(body, origin, sun_dir));
            const float3 to = body_axis_point(body, origin) - origin;
            const float d = max(length(to), 1e-4);
            const float3 dir = to / d;
            const float r = body.radius;
            // (Inside it: less the deeper, as the pixels' pass has it.)
            const float solid = d >= r ? (r * r) / (d * d) : (d * d) / (r * r);
            const float hidden = min(saturate(dot(n, dir)) * solid, 0.9);
            if (hidden <= 0.0) {
                continue;
            }
            body_through *= 1.0 - hidden * body.weight;
            float3 sent = sky_radiance(f, -dir) * body.weight;
            if (sun_up) {
                sent += f.sun_light.rgb * (g_body_sun[q] * lit_ball(dot(sun_dir, -dir)));
            }
            const float3 added = body.albedo * sent * hidden;
            body_light += added;
            const float most = max(added.x, max(added.y, added.z));
            if (most > body_most) {
                body_most = most;
                body_towards = dir;
                body_gap = d - r;
            }
        }
        if (!body_shade && dot(n, sun_dir) > 0.0 && sun_up) {
            float hit_t;
            uint hit;
            uint hit_at;
            // The voxel's own surface is left out: a plane a voxel above its
            // centre, as a surface on a voxel boundary fills a voxel on each
            // side, and the inner one's must not shade it.
            sun = !march_voxels_from(w, origin, sun_dir, level, size * 0.5, 3.0e38, float4(0.0, 0.0, 0.0, -1.0),
                                     float4(n, dot(n, centre) + size), hit_t, hit, hit_at);
        }
        float3 bounce = gather_cones(w, light, f, origin, n, centre + n * size, level, size);
        if (body_count != 0u) {
            // Their light only where the voxel world lets the brightest of them be seen (a wall between: none).
            if (body_most > 1e-4 && body_gap > size) {
                float hit_t;
                uint hit;
                uint hit_at;
                if (march_voxels_from(w, origin, body_towards, level, size * 0.5, body_gap, float4(0.0, 0.0, 0.0, -1.0),
                                      float4(n, dot(n, centre) + size), hit_t, hit, hit_at)) {
                    body_light = float3(0.0, 0.0, 0.0);
                }
            }
            bounce = bounce * body_through + body_light;
        }
        light.Store((index * k_brick_voxels + i) * 4, pack_light(bounce, sun));
        if (push.lamps_on != 0u) {
            float3 lamp = float3(0.0, 0.0, 0.0);
            ByteAddressBuffer lamps = read_buffer(push.lamp_lights);
            for (uint k = 0; k < head.w; ++k) {
                const uint li = lamps.Load(push.lamp_entries_offset + (head.z + k) * 4);
                lamp += lamp_on_voxel(w, load_light(lamps, push.lamp_lights_offset + li * k_light_bytes), centre, n,
                                      size, origin, level);
            }
            write_buffer(push.lamps).Store((index * k_brick_voxels + i) * 4, pack_light(lamp, false));
        }
    }
}
