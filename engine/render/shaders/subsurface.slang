// Skin's light spread under its surface (characters part C4a): the
// separable blur of src/subsurface.h over the skin pixels resolve.slang
// set aside (rgb their diffuse light, past the fog, over the square root
// of the skin's colour; a their scatter in metres, 0 elsewhere). Across the screen first (into the second
// target), then down, adding the result to the rest of the pixels' light
// (radiance) into the first target, which then stands for radiance. The
// other half of the skin's colour is laid on after the blur, so that its
// freckles and pores stay as sharp as they are.
//
// A tap's reach on screen is its offset times the scatter at the pixel's
// distance (at most k_max_spread_share of the view's height, or
// k_max_spread_pixels). Reaching further than those pixels, the taps that
// carry the light are taken as two, half as far apart: a face filling the
// view keeps its whole spread, its steps past a hard shadow's edge half
// what they were, for 27 taps an axis at the most (17 further off). A tap on a pixel that is not
// skin, or further in depth than the scatter, takes the middle's light
// instead (Jimenez 2015), so light never leaks across a silhouette or
// into what lies behind.
#include "common.slang"

struct SubsurfacePush {
    uint frame;
    uint frame_offset;
    uint source;   // read: rgb the light to spread, a the scatter in metres (0: not skin)
    uint depth;    // read: reverse-Z
    uint radiance; // read (direction 1): the rest of the light (a: 0.5 plus half skin's part of the pixel)
    uint target;   // write
    uint kernel;   // float4 per tap: rgb weight, a offset (the middle tap first)
    uint kernel_offset;
    uint width;
    uint height;
    uint direction; // 0 across, 1 down
    uint taps;
    uint color; // read (direction 1): the share of the skin's colour laid on after (resolve.slang's skin_color_after)
};
ConstantBuffer<SubsurfacePush> push : register(b0);

// (64 pixels alone cut a close ear's spread to a third at 1080p and a sixth at 4K: the red that
// runs through the folds of a backlit ear in Character Creator was missing from ours.)
static const float k_max_spread_pixels = 64.0;
static const float k_max_spread_share = 0.18;
static const float k_split_weight = 0.01; // a tap's red share worth two

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_spread(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    Texture2D<float4> source = read_texture(push.source);
    RWTexture2D<float4> target = write_texture(push.target);
    const int2 px = int2(id.xy);
    const float4 middle = source.Load(int3(px, 0));
    const bool down = push.direction != 0u;
    float4 rest = float4(0.0, 0.0, 0.0, 0.0);
    if (down) {
        rest = read_texture(push.radiance).Load(int3(px, 0));
    }
    if (!(middle.a > 0.0)) {
        target[id.xy] = down ? rest : float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    Texture2D<float> depth = read_texture_float(push.depth);
    const float d = depth.Load(int3(px, 0));
    const float z = d > 0.0 ? f.near_plane / d : 1.0e6;
    // The scatter's reach in pixels here.
    const float most = max(k_max_spread_pixels * shown_pixels(f), k_max_spread_share * float(f.height));
    const float reach = min(middle.a * f.p11 * float(f.height) / (2.0 * z), most);
    const bool wide = reach > k_max_spread_pixels * shown_pixels(f);
    // Taps lie at t * |t|, t a step of `half_step` * 2 apart (src/subsurface.h).
    const float half_step = 1.0 / float(push.taps - 1u);
    const int2 axis = down ? int2(0, 1) : int2(1, 0);
    const int2 size = int2(int(push.width), int(push.height));
    ByteAddressBuffer kernel = read_buffer(push.kernel);
    float3 sum = float3(0.0, 0.0, 0.0);
    [loop] for (uint i = 0; i < push.taps; ++i) {
        const float4 tap = asfloat(kernel.Load4(push.kernel_offset + i * 16u));
        float3 c = middle.rgb;
        if (i > 0u) {
            const float t = sqrt(abs(tap.a));
            const uint parts = wide && tap.r > k_split_weight ? 2u : 1u;
            c = float3(0.0, 0.0, 0.0);
            [loop] for (uint k = 0; k < parts; ++k) {
                const float u = min(t + half_step * ((2.0 * float(k) + 1.0) / float(parts) - 1.0), 1.0);
                const int2 q = clamp(px + axis * int(round(sign(tap.a) * u * u * reach)), int2(0, 0), size - 1);
                const float4 there = source.Load(int3(q, 0));
                const float dq = depth.Load(int3(q, 0));
                const float zq = dq > 0.0 ? f.near_plane / dq : 1.0e6;
                // Further in depth than the scatter: the middle's instead. (The lesser of the
                // two's: a person standing before a giant's skin, whose light spreads metres,
                // does not bleed onto it.)
                c += there.a > 0.0 ? lerp(there.rgb, middle.rgb, saturate(abs(zq - z) / min(middle.a, there.a))) : middle.rgb;
            }
            c /= float(parts);
        }
        sum += c * tap.rgb;
    }
    if (down) {
        // (On an edge the skin is a part of the pixel: resolve.slang's shade_pixel keeps the
        // part in the alpha, 0.5 to 1. The light set aside there is the whole skin's. 0: a colour
        // to be shown as it is, a shadow debug view's, with none of it.)
        const float3 color = read_texture(push.color).Load(int3(px, 0)).rgb;
        target[id.xy] = float4(rest.rgb + sum * color * saturate(2.0 * rest.a - 1.0), rest.a > 0.0 ? 1.0 : 0.0);
    } else {
        target[id.xy] = float4(sum, middle.a);
    }
}
