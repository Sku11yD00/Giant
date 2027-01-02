// The near light (near bounce): light bounced between things closer than
// the voxel world can show, from this frame's lit picture alone (no
// history, so nothing smears). A red rug tints the foot of the wall
// beside it, the sunlit floor lights the underside of a table, folds of
// cloth and the gap between two crates light each other.
//
// Screen space indirect lighting with a visibility bitmask (Therrien,
// Levesque and Gilet 2023), on the slices ambient occlusion (ao.slang)
// marches: each sample is a surface `k_near_thickness` metres deep, and
// a slice's half circle round the normal is 32 sectors. What a sample
// covers that nothing nearer covered sends its light (this frame's
// radiance there, before exposure) in, times the cosine at the receiver
// and at the sample (its normal from depth: what faces away sends none),
// faded towards the radius as ambient occlusion's horizon is.
// So a thin pole lets the light from behind it through, and a wall's own
// light is counted once, by its nearest pixels.
//
// Ambient occlusion already takes out the ambient light from what stands
// within its radius; this puts back what those things send, out to the
// same radius. Past it the voxel world's bounce light has the room.
//
// - cs_gather: per half-size pixel (the full-size pixel 2i), two slices
//   turned by ao.slang's fixed 4x4 pattern, k_near_steps steps a side.
//   rgba16_float: rgb the light gathered (1 where all round is lit by 1),
//   a the view depth (0: nothing drawn).
// - cs_denoise: each the 4x4 block round it (all 16 turns), weighted by
//   depth, as ao.slang's.
// - vs_main / ps_add: over the screen, added to the radiance (blend add):
//   the half-size light round the pixel weighted by depth, times what
//   shading left of the pixel's diffuse colour for ambient light, dimmed
//   by the air before it as the rest of its light is (`albedo`, rgba8,
//   written by resolve.slang: 0 for the sky; hair strands, water, glass
//   and particles, drawn after, are not in it).
//
// Layout: NearPush in src/gpu_layout.h.
#include "common.slang"
#include "view_depth.slang"

struct NearPush {
    uint frame;
    uint frame_offset;
    uint depth;    // read: the scene depth (reverse-Z, full size)
    uint radiance; // read (cs_gather): this frame's light before exposure, full size
    uint source;   // read: cs_denoise's input, ps_add's light (half size)
    uint target;   // write: rgba16_float, half size
    uint width;    // half size
    uint height;
    uint albedo;   // read (ps_add): resolve.slang's near_albedo, full size
    float radius;  // metres (ambient occlusion's)
    float strength;
    uint pad;
};
ConstantBuffer<NearPush> push : register(b0);

static const float k_near_pi = 3.14159265;
static const uint k_near_slices = 2;
static const uint k_near_steps = 8;
static const float k_near_max_pixels = 96.0; // full-size pixels, as ao.slang's
static const float k_near_thickness = 0.25;  // metres: how deep a sample's surface is taken to be
static const float k_near_brightest = 4.0;   // a tap's luminance at most, exposed (white about 1)

// acos to within about 0.0001 radians (Abramowitz and Stegun 4.4.45, odd
// extension): the march takes two a step.
float acos_fast(float x) {
    const float a = abs(x);
    const float r = sqrt(1.0 - a) * (1.5707288 + a * (-0.2121144 + a * (0.0742610 - 0.0187293 * a)));
    return x >= 0.0 ? r : k_near_pi - r;
}

// The normal from depth at a full-size pixel (view space, towards the eye),
// as the receiver's: the flatter neighbour on each axis.
float3 normal_at(Frame f, Texture2D<float> depth, int2 px, float3 p) {
    bool l_drawn, r_drawn, u_drawn, d_drawn;
    const float3 l = view_point(f, depth, px - int2(1, 0), l_drawn);
    const float3 r = view_point(f, depth, px + int2(1, 0), r_drawn);
    const float3 u = view_point(f, depth, px - int2(0, 1), u_drawn);
    const float3 d = view_point(f, depth, px + int2(0, 1), d_drawn);
    const float3 v = safe_normalize(-p, float3(0.0, 0.0, 1.0));
    float3 n = safe_normalize(cross(flatter(p, u, d, u_drawn, d_drawn), flatter(p, l, r, l_drawn, r_drawn)), v);
    return dot(n, v) < 0.0 ? -n : n;
}

// The sectors of 32 over a half circle between `low` and `high` (0 to 1).
uint sector_bits(float low, float high) {
    const uint first = uint(clamp(floor(low * 32.0), 0.0, 31.0));
    const uint count = uint(clamp(ceil((high - low) * 32.0), 0.0, 32.0 - float(first)));
    return count == 0u ? 0u : (count >= 32u ? 0xffffffffu : ((1u << count) - 1u) << first);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_gather(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    Texture2D<float> depth = read_texture_float(push.depth);
    Texture2D<float4> radiance = read_texture(push.radiance);
    RWTexture2D<float4> target = write_texture(push.target);
    const int2 px = int2(id.xy) * 2;
    bool drawn;
    const float3 p = view_point(f, depth, px, drawn);
    if (!drawn) {
        target[id.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const float3 v = safe_normalize(-p, float3(0.0, 0.0, 1.0));
    const float3 n = normal_at(f, depth, px, p);

    const float radius = max(push.radius, 0.01);
    const float pixels = min(radius * f.p00 * 0.5 * f.width / max(-p.z, 1e-3), k_near_max_pixels * shown_pixels(f));
    if (pixels < 1.0) {
        target[id.xy] = float4(0.0, 0.0, 0.0, -p.z);
        return;
    }
    const uint cell = (id.x & 3u) + 4u * (id.y & 3u);
    const float rotation = float((cell * 5u) & 15u) / 16.0;
    const float jitter = (float((cell * 7u + 3u) & 15u) + 0.5) / 16.0;
    const int2 last = int2(int(f.width) - 1, int(f.height) - 1);
    float3 light = float3(0.0, 0.0, 0.0);
    float weights = 0.0;
    [loop]
    for (uint slice = 0; slice < k_near_slices; ++slice) {
        const float phi = (float(slice) + rotation) / float(k_near_slices) * k_near_pi;
        const float2 screen_dir = float2(cos(phi), sin(phi)); // pixels, y down
        const float3 dir = float3(screen_dir.x, -screen_dir.y, 0.0);
        const float3 ortho = safe_normalize(dir - dot(dir, v) * v, dir);
        const float3 axis = safe_normalize(cross(dir, v), float3(0.0, 1.0, 0.0));
        const float3 projected = n - axis * dot(n, axis);
        const float projected_len = length(projected);
        if (projected_len < 1e-4) continue;
        const float cos_n = clamp(dot(projected, v) / projected_len, -1.0, 1.0);
        const float angle_n = (dot(ortho, projected) >= 0.0 ? 1.0 : -1.0) * acos(cos_n);
        uint covered = 0u;
        float3 slice_light = float3(0.0, 0.0, 0.0);
        [unroll]
        for (uint side = 0; side < 2; ++side) {
            const float s = side == 0 ? -1.0 : 1.0;
            [loop]
            for (uint step = 0; step < k_near_steps; ++step) {
                const float t = (float(step) + jitter) / float(k_near_steps);
                const float2 offset = s * screen_dir * max(t * t * pixels, 1.0);
                bool q_drawn;
                const float3 q = view_point_between(f, depth, float2(px) + offset, q_drawn);
                if (!q_drawn) continue;
                const float3 front = q - p;
                const float len2 = dot(front, front);
                if (len2 < 1e-8 || len2 > radius * radius) continue;
                // The sample's back: as far again behind it along the eye's ray.
                const float3 back = front + safe_normalize(q, float3(0.0, 0.0, -1.0)) * k_near_thickness;
                const float a_front = s * acos_fast(clamp(dot(front, v) * rsqrt(len2), -1.0, 1.0));
                const float a_back = s * acos_fast(clamp(dot(safe_normalize(back, v), v), -1.0, 1.0));
                // Across the half circle round the normal: 0 at one side's ground, 1 at the other's.
                const float x_front = saturate((a_front - angle_n + 0.5 * k_near_pi) / k_near_pi);
                const float x_back = saturate((a_back - angle_n + 0.5 * k_near_pi) / k_near_pi);
                const uint bits = sector_bits(min(x_front, x_back), max(x_front, x_back));
                const uint fresh = bits & ~covered;
                covered |= bits;
                if (fresh == 0u) continue;
                const float3 to = front * rsqrt(len2);
                // In the slice's plane, the receiver's cosine (dot(n, to) holds the projected
                // normal's length, which weighs the slice below).
                const float facing = saturate(dot(n, to) / projected_len);
                if (facing <= 0.0) continue;
                // Only what faces the receiver sends it light (a sunlit crate top seen from above
                // lights nothing on the floor beside it).
                const int2 at = clamp(int2(round(float2(px) + offset)), int2(0, 0), last);
                const float sending = saturate(dot(normal_at(f, depth, at, q), -to));
                if (sending <= 0.0) continue;
                // Faded towards the radius as ambient occlusion's horizon is, so what it takes out
                // is what comes back; and no one tap brighter than k_near_brightest exposed (a
                // highlight caught by a tap in one place and not the next would shimmer).
                const float fade = saturate(1.0 - len2 / (radius * radius));
                const float4 seen = radiance.Load(int3(at, 0));
                float3 tap = seen.rgb * saturate(seen.a);
                const float exposed = dot(tap, float3(0.2126, 0.7152, 0.0722)) * f.exposure;
                tap *= exposed > k_near_brightest ? k_near_brightest / exposed : 1.0;
                slice_light += tap * (float(countbits(fresh)) / 32.0) * facing * fade;
            }
        }
        // (pi / 2: uniform sectors times the cosine sum to 2 / pi over an open half circle.)
        light += slice_light * projected_len * (0.5 * k_near_pi);
        weights += projected_len;
    }
    light = weights > 0.0 ? light / weights : float3(0.0, 0.0, 0.0);
    target[id.xy] = float4(min(light, float3(65000.0, 65000.0, 65000.0)), -p.z);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_denoise(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    Texture2D<float4> source = read_texture(push.source);
    const float4 here = source.Load(int3(int2(id.xy), 0));
    if (here.a <= 0.0) {
        write_texture(push.target)[id.xy] = here;
        return;
    }
    const int2 last = int2(int(push.width) - 1, int(push.height) - 1);
    const float zl = source.Load(int3(clamp(int2(id.xy) - int2(1, 0), int2(0, 0), last), 0)).a;
    const float zr = source.Load(int3(clamp(int2(id.xy) + int2(1, 0), int2(0, 0), last), 0)).a;
    const float zu = source.Load(int3(clamp(int2(id.xy) - int2(0, 1), int2(0, 0), last), 0)).a;
    const float zd = source.Load(int3(clamp(int2(id.xy) + int2(0, 1), int2(0, 0), last), 0)).a;
    const float gx = min(zl > 0.0 ? abs(zl - here.a) : 1e9, zr > 0.0 ? abs(zr - here.a) : 1e9);
    const float gy = min(zu > 0.0 ? abs(zu - here.a) : 1e9, zd > 0.0 ? abs(zd - here.a) : 1e9);
    const float slope_x = gx < 1e8 ? gx : 0.0;
    const float slope_y = gy < 1e8 ? gy : 0.0;
    const float base_tolerance = 0.02 * here.a + 0.05;
    float total = 0.0;
    float3 sum = float3(0.0, 0.0, 0.0);
    [loop]
    for (int y = -2; y < 2; ++y) {
        [loop]
        for (int x = -2; x < 2; ++x) {
            const float4 s = source.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), last), 0));
            if (s.a <= 0.0) continue;
            const float tolerance = base_tolerance + 1.5 * (abs(float(x)) * slope_x + abs(float(y)) * slope_y);
            const float w = saturate(1.0 - abs(s.a - here.a) / tolerance);
            total += w;
            sum += s.rgb * w;
        }
    }
    write_texture(push.target)[id.xy] = float4(total > 0.0 ? sum / total : here.rgb, here.a);
}

[shader("vertex")]
float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

// Added to the radiance (BlendMode::add; its alpha kept).
[shader("pixel")]
float4 ps_add(float4 position : SV_Position) : SV_Target {
    const int2 pixel = int2(position.xy);
    const float4 albedo = read_texture(push.albedo).Load(int3(pixel, 0));
    if (all(albedo.rgb <= 0.0)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    bool drawn;
    const float3 p = view_point(f, read_texture_float(push.depth), pixel, drawn);
    if (!drawn) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float z = -p.z;
    Texture2D<float4> near = read_texture(push.source);
    // Half-size texel i stands for full-size pixel 2i: the four round it,
    // bilinear, each as much as its depth is this pixel's.
    const float2 at = float2(pixel) * 0.5;
    const int2 base = int2(floor(at));
    const float2 frac_at = at - float2(base);
    const int2 last = int2(int(push.width) - 1, int(push.height) - 1);
    const float tolerance = 0.03 * z + 0.05;
    float total = 0.0;
    float3 sum = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int i = 0; i < 4; ++i) {
        const int2 o = int2(i & 1, i >> 1);
        const float4 s = near.Load(int3(clamp(base + o, int2(0, 0), last), 0));
        if (s.a <= 0.0) continue;
        const float bilinear = (o.x == 1 ? frac_at.x : 1.0 - frac_at.x) * (o.y == 1 ? frac_at.y : 1.0 - frac_at.y);
        const float w = (bilinear + 1e-3) * saturate(1.0 - abs(s.a - z) / tolerance);
        total += w;
        sum += s.rgb * w;
    }
    if (total <= 1e-4) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    return float4(albedo.rgb * (sum / total) * push.strength, 0.0);
}
