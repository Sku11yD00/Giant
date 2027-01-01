// After shading (and the screen reflections), lit views: the light before
// exposure (rgba16_float; a: 1 to expose and tone map, 0 shown as it is)
// is measured, spread round bright things, exposed and tone mapped into
// the sRGB image anti-aliasing then smooths.
//
// - cs_histogram_clear, cs_histogram: the lit pixels' brightness counted
//   into src/exposure.h's bins, for auto exposure (read back on the CPU).
// - cs_bloom_down: the light halved in size (Jimenez's 13 taps; on the
//   first, from the full image, each lit texel's light held to k_bloom_cap
//   times white once exposed, so a lone blazing pixel cannot flicker the
//   whole bloom), six times; alpha carries the share of it lit.
// - cs_bloom_up: back up, each level plus the one below spread by a tent.
// - ps_main: bloom_strength of each pixel's light given over to the bloom
//   (the lit light round it, averaged over the levels), exposure, the tone
//   mapper.
//
// Nothing from earlier frames. Layout: PostPush in src/gpu_layout.h.
#include "common.slang"
#include "tone_map.slang"
#include "lens.slang"

struct PostPush {
    uint frame;
    uint frame_offset;
    uint source; // read: the light (histogram, the first level down, ps_main) or the level before
    uint add;    // read: cs_bloom_up, the level down at this size; ps_main, the bloom's top level
    uint target; // write: the level made, or the histogram's bins
    uint width;  // of what is made (the histogram: the image)
    uint height;
    uint flags;  // (cs_dof: a read descriptor, the light its taps gather: `source`, or it halved) bit 0: the first level down; bit 2: bloom; bit 3: the first level uncapped; bit 4: the picture's look; bit 5: depth of field (target: its blur, read); bits 6-7: a colour-blind filter's kind, bits 8-15: how much of it in 255ths; bit 16: weather on the lens
    float strength; // bloom
    float levels;   // bloom: how many levels make its top
    // ps_main, with flags bit 4 (RenderSettings' grade_*, vignette, film_grain; all neutral: the bit is clear).
    float grain;
    uint grain_seed;
    float3 balance;
    float vignette;
    float3 lift;
    float vignette_start;
    float3 inverse_gamma;
    float grain_cell;
    float3 gain;
    float aspect;
    // ps_main, with flags bit 16 (FrameInput's lens_*; lens.slang).
    float lens_wet;
    float lens_frost;
    float lens_clock;
    float lens_run;
};
ConstantBuffer<PostPush> push : register(b0);

static const uint k_bins = 64;          // src/exposure.h's k_exposure_bins
static const float k_bins_low = -16.0;  // k_exposure_low
static const float k_bins_high = 8.0;   // k_exposure_high
static const float3 k_luminance = float3(0.2126, 0.7152, 0.0722);

// Bin 0: black and under 2^k_bins_low; bins 1 to k_bins - 1 even in stops.
uint histogram_bin(float luminance) {
    if (!(luminance > exp2(k_bins_low))) {
        return 0u;
    }
    const float at = (log2(luminance) - k_bins_low) / (k_bins_high - k_bins_low) * float(k_bins - 1u);
    return 1u + uint(clamp(at, 0.0, float(k_bins - 2u)));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_histogram_clear(uint3 id : SV_DispatchThreadID) {
    if (id.x < k_bins) {
        write_buffer(push.target).Store(id.x * 4, 0u);
    }
}

groupshared uint g_bins[k_bins];

[shader("compute")]
[numthreads(16, 16, 1)]
void cs_histogram(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    if (index < k_bins) {
        g_bins[index] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.x < push.width && id.y < push.height) {
        const float4 c = read_texture(push.source).Load(int3(id.xy, 0));
        if (c.a > 0.0) {
            uint ignored;
            InterlockedAdd(g_bins[histogram_bin(dot(max(c.rgb, float3(0.0, 0.0, 0.0)), k_luminance))], 1u, ignored);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (index < k_bins && g_bins[index] != 0u) {
        uint ignored;
        write_buffer(push.target).InterlockedAdd(index * 4, g_bins[index], ignored);
    }
}

static const float k_bloom_cap = 64.0;      // times white, exposed: the brightest a texel of the first level counts
static const float k_bloom_most = 10000.0;  // and before exposure (six levels summed stay within half floats)

// One texel of the light for the first level: only if lit (the background
// and debug views shown as they are spread nothing), held to the caps,
// kept finite; alpha: 1 lit, 0 not.
float4 bloom_texel(Texture2D<float4> s, int2 p, int2 size, float exposure) {
    const float4 c = s.Load(int3(clamp(p, int2(0, 0), size - 1), 0));
    float3 rgb = clamp(c.rgb, float3(0.0, 0.0, 0.0), float3(k_bloom_most, k_bloom_most, k_bloom_most));
    rgb = select(rgb == rgb, rgb, float3(0.0, 0.0, 0.0)); // NaN to black
    const float shown = dot(rgb, k_luminance) * exposure;
    const float lit = saturate(c.a);
    return float4(rgb * (lit * (shown > k_bloom_cap ? k_bloom_cap / shown : 1.0)), lit);
}

// The light at `uv` (rgb: lit light, a: the share of it lit). The first
// level's taps fall on the full image's texel corners: the four texels
// round each, every one taken by its own alpha (filtering first would mix
// the background in); later levels, filtered.
float4 bloom_tap(float2 uv, bool first, float exposure, int2 size) {
    Texture2D<float4> s = read_texture(push.source);
    if (first) {
        const int2 p = int2(floor(uv * float2(size) - 0.5));
        return (bloom_texel(s, p, size, exposure) + bloom_texel(s, p + int2(1, 0), size, exposure) +
                bloom_texel(s, p + int2(0, 1), size, exposure) + bloom_texel(s, p + int2(1, 1), size, exposure)) *
               0.25;
    }
    return s.SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_bloom_down(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    uint sw;
    uint sh;
    read_texture(push.source).GetDimensions(sw, sh);
    const int2 size = int2(max(sw, 1u), max(sh, 1u));
    const float2 t = 1.0 / float2(size);
    const float2 uv = (float2(id.xy) + 0.5) / float2(push.width, push.height);
    const bool first = (push.flags & 1u) != 0u;
    // (Bit 3: the first level without the cap once exposed: reflect.slang's levels, which must hold a lamp's light.)
    const float exposure = !first ? 1.0 : (push.flags & 8u) != 0u ? 0.0 : max(load_frame(push.frame, push.frame_offset).exposure, 0.0);
    const float4 a = bloom_tap(uv + t * float2(-2.0, -2.0), first, exposure, size);
    const float4 b = bloom_tap(uv + t * float2(0.0, -2.0), first, exposure, size);
    const float4 c = bloom_tap(uv + t * float2(2.0, -2.0), first, exposure, size);
    const float4 d = bloom_tap(uv + t * float2(-2.0, 0.0), first, exposure, size);
    const float4 e = bloom_tap(uv, first, exposure, size);
    const float4 f = bloom_tap(uv + t * float2(2.0, 0.0), first, exposure, size);
    const float4 g = bloom_tap(uv + t * float2(-2.0, 2.0), first, exposure, size);
    const float4 h = bloom_tap(uv + t * float2(0.0, 2.0), first, exposure, size);
    const float4 i = bloom_tap(uv + t * float2(2.0, 2.0), first, exposure, size);
    const float4 j = bloom_tap(uv + t * float2(-1.0, -1.0), first, exposure, size);
    const float4 k = bloom_tap(uv + t * float2(1.0, -1.0), first, exposure, size);
    const float4 l = bloom_tap(uv + t * float2(-1.0, 1.0), first, exposure, size);
    const float4 m = bloom_tap(uv + t * float2(1.0, 1.0), first, exposure, size);
    write_texture(push.target)[id.xy] =
        e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
}

// The level at `uv` spread by a 3 by 3 tent of its own texels (alpha too).
float4 tent(uint descriptor, float2 uv) {
    Texture2D<float4> s = read_texture(descriptor);
    uint w;
    uint h;
    s.GetDimensions(w, h);
    const float2 t = 1.0 / float2(max(w, 1u), max(h, 1u));
    const SamplerState clamped = get_sampler(k_sampler_linear_clamp);
    float4 sum = s.SampleLevel(clamped, uv, 0.0) * 4.0;
    sum += (s.SampleLevel(clamped, uv + float2(-t.x, 0.0), 0.0) + s.SampleLevel(clamped, uv + float2(t.x, 0.0), 0.0) +
            s.SampleLevel(clamped, uv + float2(0.0, -t.y), 0.0) + s.SampleLevel(clamped, uv + float2(0.0, t.y), 0.0)) *
           2.0;
    sum += s.SampleLevel(clamped, uv + float2(-t.x, -t.y), 0.0) + s.SampleLevel(clamped, uv + float2(t.x, -t.y), 0.0) +
           s.SampleLevel(clamped, uv + float2(-t.x, t.y), 0.0) + s.SampleLevel(clamped, uv + float2(t.x, t.y), 0.0);
    return sum * (1.0 / 16.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_bloom_up(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    const float2 uv = (float2(id.xy) + 0.5) / float2(push.width, push.height);
    const float4 here = read_texture(push.add).Load(int3(id.xy, 0));
    write_texture(push.target)[id.xy] = here + tent(push.source, uv);
}

// Depth of field (RenderSettings::depth_of_field; renderer.cpp focus_look):
// the light blurred at half size by how far each pixel is from the focus.
// Its numbers ride the look's fields: balance.x and .y the sharp band's
// near and far edge (metres), balance.z and vignette one over the metres
// the blur comes in over (near, far), lift.x its most as a radius in the
// frame's pixels. source: the light; add: the depth; target: the blur times
// how much of it the image's pass takes (a: that share, 0 to 1). A flat
// background shown as it is (the light's a: 0) is neither blurred nor
// gathered.
float dof_blur_at(float depth, float near_plane) {
    // (No depth: the sky, as far as can be.)
    const float distance = depth > 0.0 ? near_plane / depth : 1e30;
    if (distance < push.balance.x) {
        return saturate((push.balance.x - distance) * push.balance.z);
    }
    return saturate((distance - push.balance.y) * push.vignette);
}

static const uint k_dof_taps = 24;

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_dof(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.width || id.y >= push.height) {
        return;
    }
    Texture2D<float4> light = read_texture(push.source);
    Texture2D<float> depths = read_texture_float(push.add);
    uint full_w, full_h;
    light.GetDimensions(full_w, full_h);
    const int2 most = int2(int(full_w) - 1, int(full_h) - 1);
    const SamplerState clamped = get_sampler(k_sampler_linear_clamp);
    Texture2D<float4> around = read_texture(push.flags);
    const float2 texel = 1.0 / float2(full_w, full_h);
    const float2 centre = (float2(id.xy) * 2.0 + 1.0); // (the middle of its four pixels, in the frame's)
    const int2 at = min(int2(id.xy) * 2, most);
    const float near_plane = load_frame(push.frame, push.frame_offset).near_plane;
    const float depth_here = depths.Load(int3(at, 0));
    const float blur_here = dof_blur_at(depth_here, near_plane);
    const float radius = max(push.lift.x, 0.0);
    const float4 lit_here = light.SampleLevel(clamped, centre * texel, 0.0);
    const float3 here = min(max(lit_here.rgb, float3(0.0, 0.0, 0.0)), k_bloom_most);
    // (Every tap counts 1: by its weight its own light, the rest this pixel's, so a few blurred
    // taps over a sharp pixel tint it by their share and no more.)
    float3 sum = here;
    float in_front = 0.0;
    // (A spiral turned a pixel to the next, so its pattern does not show as rings.)
    const float turn = float((id.x * 7u + id.y * 13u) & 15u) * 0.3927;
    for (uint i = 0; i < k_dof_taps; ++i) {
        const float r = radius * sqrt((float(i) + 0.5) / float(k_dof_taps));
        const float a = float(i) * 2.39996323 + turn;
        const float2 p = centre + float2(cos(a), sin(a)) * r;
        const int2 q = clamp(int2(p), int2(0, 0), most);
        const float d = depths.Load(int3(q, 0));
        float blur = dof_blur_at(d, near_plane);
        // (What is behind this pixel does not spread over it past this pixel's own blur: a sharp
        // thing keeps its edge against a blurred background. What is in front spreads by its own.)
        const bool nearer = d > depth_here;
        if (!nearer) {
            blur = min(blur, blur_here);
        }
        // (Its blur's disc reaches this pixel, and it is blurred at all: what is sharp spreads nowhere,
        // so a picture all in focus comes out untouched, to the bit.)
        const float disc = blur * radius;
        float w = saturate(disc - r + 1.0) * saturate(disc);
        float3 c = here;
        if (w > 0.0) {
            const float4 lit = around.SampleLevel(clamped, p * texel, 0.0);
            // (What is not lit light, a flat background shown as it is, is not gathered.)
            w *= saturate(lit.a);
            // (Halved light is kept times the share of it lit.)
            const float3 light_there = push.flags == push.source ? lit.rgb : lit.rgb / max(lit.a, 1e-4);
            c = min(max(light_there, float3(0.0, 0.0, 0.0)), k_bloom_most);
        }
        sum += c * w + here * (1.0 - w);
        if (nearer) {
            in_front += w;
        }
    }
    // How much of it the image's pass takes: all from two pixels of the pixel's own blur, or by
    // what blurred things in front spread over it. Kept times that share (premultiplied), so the
    // image's pass, reading between texels, never mixes one texel's light with another's share.
    const float spread = saturate(in_front * (4.0 / float(k_dof_taps)));
    const float share = saturate(max(blur_here * radius * 0.5, spread)) * saturate(lit_here.a);
    RWTexture2D<float4> target = write_texture(push.target);
    target[id.xy] = float4(sum / float(k_dof_taps + 1) * share, share);
}

[shader("vertex")]
float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

// A pixel's grain: -1 to 1, even, from its place and the frame (a hash: no
// texture, nothing kept).
float grain_of(uint2 cell, uint seed) {
    uint h = cell.x * 0x9e3779b1u ^ (cell.y * 0x85ebca77u + seed * 0xc2b2ae3du);
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return float(h >> 8) * (2.0 / 16777216.0) - 1.0;
}

// A colour-blind filter on the shown colour (render::ColourFilter; flags
// bits 6-7 the kind: 1 protanopia, 2 deuteranopia, 3 tritanopia; bits 8-15
// how much, in 255ths): giant/display.slang's colour_filter_by, which the
// UI shares.
float3 colour_filter(float3 shown) {
    const uint kind = (push.flags >> 6u) & 3u;
    if (kind == 0u) {
        return shown;
    }
    return colour_filter_by(shown, kind, float((push.flags >> 8u) & 255u) / 255.0);
}

// The picture's look on the tone mapped colour (1: the paper white; an HDR
// screen's highlights above it keep their range): lift, gamma and gain a
// channel, the corners darkened, the grain.
float3 look_of(float3 shown, float2 position) {
    const float3 under = saturate(shown);
    const float3 over = max(shown - under, float3(0.0, 0.0, 0.0));
    float3 c = max(under + push.lift * (1.0 - under), float3(0.0, 0.0, 0.0));
    c = pow(c, push.inverse_gamma) * push.gain + over * push.gain;
    if (push.vignette > 0.0) {
        // (From the middle to a corner: 1; round on a wide screen up to the frame's own shape.)
        float2 d = position / float2(max(float(push.width), 1.0), max(float(push.height), 1.0)) * 2.0 - 1.0;
        d.x *= lerp(1.0, push.aspect, 0.5);
        const float corner = length(float2(lerp(1.0, push.aspect, 0.5), 1.0));
        const float r = length(d) / corner;
        const float t = smoothstep(push.vignette_start, 1.0, r);
        c *= 1.0 - push.vignette * t * t;
    }
    if (push.grain > 0.0) {
        const float n = grain_of(uint2(position / max(push.grain_cell, 1.0)), push.grain_seed);
        const float luminance = dot(saturate(c), k_luminance);
        // (As the eye sees it, so on the colour's square root: even over the
        // darks and the middle greys, fading out in the brights as film's
        // does, and black stays black: nothing lifts it on average.)
        const float3 seen = sqrt(c) + n * push.grain * 0.04 * (1.0 - 0.75 * luminance);
        const float3 held = max(seen, float3(0.0, 0.0, 0.0));
        c = held * held;
    }
    return c;
}

// The light through what the weather has left on the lens (lens.slang). A drop shows the picture round it small
// and out of focus: the light where it bends to, and the bloom's soft light there; frost scatters it, whiter
// where its crystals are thick. (Read before exposure, so a drop holds a lamp's glint.)
float3 lens_light(Frame f, float2 position, float3 light) {
    const float2 size = float2(max(f.width, 1.0), max(f.height, 1.0));
    const float2 uv = position / size;
    const float aspect = size.x / size.y;
    const LensHere here = lens_at(uv, aspect, 1.0 / size.y, push.lens_wet, push.lens_frost, push.lens_clock, push.lens_run);
    const SamplerState clamped = get_sampler(k_sampler_linear_clamp);
    const bool bloomed = (push.flags & 4u) != 0u;
    const float most = min(k_bloom_cap / max(f.exposure, 1e-6), k_bloom_most);
    [branch] if (here.cover > 0.0) {
        // (Past the picture's edge: back into it, as a mirror.)
        const float2 there = 1.0 - abs(1.0 - abs(uv + here.shift * float2(1.0 / aspect, 1.0)));
        // Four looks over what the pixel takes in (a drop packs some ten pixels into one: a single look would let a
        // small lamp blink as it goes by), each held to the cap; none at the edge of a flat background, whose
        // colour is no light.
        const float2 apart = min(here.squeeze, 24.0) * 0.25 / size;
        float3 seen = float3(0.0, 0.0, 0.0);
        [unroll] for (uint k = 0; k < 4; ++k) {
            const float2 to = float2(k < 2u ? -1.0 : 1.0, (k & 1u) != 0u ? 1.0 : -1.0);
            const float2 at = there + float2(to.x + 0.4 * to.y, to.y - 0.4 * to.x) * apart;
            const float4 bent = read_texture(push.source).SampleLevel(clamped, at, 0.0);
            seen += 0.25 * (bent.a > 0.999 ? clamp(bent.rgb, float3(0.0, 0.0, 0.0), float3(most, most, most)) : light);
        }
        if ((push.flags & 32u) != 0u) { // (depth of field: as the picture there has it)
            const float4 blurred = read_texture(push.target).SampleLevel(clamped, there, 0.0);
            seen = seen * (1.0 - saturate(blurred.a)) + max(blurred.rgb, float3(0.0, 0.0, 0.0));
        }
        if (bloomed) {
            const float4 soft = read_texture(push.add).SampleLevel(clamped, there, 0.0);
            seen = soft.a > 1e-4 * push.levels ? lerp(seen, soft.rgb / soft.a, 0.35 + 0.35 * saturate(here.squeeze / 16.0)) : seen;
        }
        light = lerp(light, clamp(seen, float3(0.0, 0.0, 0.0), float3(most, most, most)) * here.shade, here.cover);
    }
    [branch] if (here.frost > 0.0) {
        float3 round = light;
        if (bloomed) {
            const float4 soft = read_texture(push.add).SampleLevel(clamped, uv, 0.0);
            round = soft.a > 1e-4 * push.levels ? max(soft.rgb, float3(0.0, 0.0, 0.0)) / soft.a : round;
        }
        // (White ice: half the colour gone. And lit by the sky all round, not only by what is behind it: pale
        // before dark woods too.)
        const float grey = dot(round, k_luminance);
        const float3 ice = lerp(round, float3(grey, grey, grey), 0.4) * 0.65 + max(ambient_light(f, float3(0.0, 1.0, 0.0)), float3(0.0, 0.0, 0.0)) * 0.35;
        light = lerp(light, ice * (0.6 + 0.75 * here.crystal), here.frost * 0.85);
    }
    return light;
}

[shader("pixel")]
float4 ps_main(float4 position : SV_Position) : SV_Target {
    const int2 pixel = int2(position.xy);
    const float4 c = read_texture(push.source).Load(int3(pixel, 0));
    const bool look = (push.flags & 16u) != 0u;
    if (c.a <= 0.0) {
        // The background and debug views, as they are (encoded for an HDR
        // screen); what was tone mapped where it was drawn (hair, particles,
        // dust over a flat background) takes the look after its curve here,
        // the white balance too (on the shown colour: close, and one picture).
        const float3 as_is = look ? look_of(c.rgb * push.balance, position.xy) : c.rgb;
        return float4(display_output(load_frame(push.frame, push.frame_offset), colour_filter(as_is)), 1.0);
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    float3 light = max(c.rgb, float3(0.0, 0.0, 0.0));
    if ((push.flags & 32u) != 0u) {
        // Depth of field: the blurred light where the pixel is out of focus (all of it from two pixels of blur).
        const float2 uv = position.xy / float2(max(f.width, 1.0), max(f.height, 1.0));
        const float4 blurred = read_texture(push.target).SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0);
        light = light * (1.0 - saturate(blurred.a)) + max(blurred.rgb, float3(0.0, 0.0, 0.0));
    }
    if ((push.flags & 4u) != 0u) {
        // The lit light round the pixel, averaged over the levels and over
        // what of them was lit (so the background beside it takes nothing away).
        const float2 uv = position.xy / float2(max(f.width, 1.0), max(f.height, 1.0));
        const float4 bloom = tent(push.add, uv);
        if (bloom.a > 1e-4 * push.levels) {
            light = lerp(light, max(bloom.rgb, float3(0.0, 0.0, 0.0)) / bloom.a, saturate(push.strength));
        }
    }
    [branch] if ((push.flags & 0x10000u) != 0u) {
        light = lens_light(f, position.xy, light);
    }
    light *= f.exposure;
    if (look) {
        light *= push.balance;
    }
    float3 shown = tone_map_screen(f, light);
    if (look) {
        shown = look_of(shown, position.xy);
    }
    return float4(display_output(f, colour_filter(shown)), 1.0);
}
