// Exposure's last step: the tone mappers (RenderSettings::tone_mapper),
// for the finished image (post.slang), the dust over a flat background
// (resolve.slang) and the hair and particles drawn over what is shown as it
// is. tone_map_frame picks the frame's curve and its look (white point,
// contrast, saturation); a uniform branch, so changing the curve while the
// game runs makes no pipeline and costs nothing.
#pragma once
#include "common.slang"
#include "giant/display.slang"

// Khronos PBR Neutral tone mapping. It takes the grey a surface's own
// reflection lays over its colour (4% of the light) back off: made for a
// product in full light. In dim light that is nearly all of a colour's
// weakest channel (at 0.02, seven eighths of it), so shade goes darker and
// far more coloured than it is lit. `toe` is how much of it is taken: 1 all
// (Khronos's curve), 0 none (colours keep their hue all the way down).
float3 tone_map(float3 color, float toe) {
    const float start = 0.8 - 0.04;
    const float desaturation = 0.15;
    const float x = min(color.r, min(color.g, color.b));
    const float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset * toe;
    const float peak = max(color.r, max(color.g, color.b));
    if (peak < start) {
        return color;
    }
    const float d = 1.0 - start;
    const float new_peak = 1.0 - d * d / (peak + d - start);
    color *= new_peak / peak;
    const float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    return lerp(color, float3(new_peak, new_peak, new_peak), g);
}

// AgX (Troy Sobotka's), in Benjamin Wrensch's fitted form: the light
// moved a little towards the middle of the colours, encoded in stops from
// -12.5 to +4 around middle grey, a sigmoid over them, then back out to
// the screen's linear colours, so very bright colours go gently over to
// white instead of clipping in hue.
float3 agx_contrast(float3 x) {
    const float3 x2 = x * x;
    const float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

// AgX's looks (Blender's, in Wrensch's form), applied to its encoded
// image before it goes back out: look 1 "punchy" (more contrast and
// colour), look 2 "golden" (warm, a little softer and paler).
float3 agx_look(float3 v, uint look) {
    const float luma = dot(v, float3(0.2126, 0.7152, 0.0722));
    float3 slope = float3(1.0, 1.0, 1.0);
    float power = 1.35;
    float saturation = 1.4;
    if (look == 2u) {
        slope = float3(1.0, 0.9, 0.5);
        power = 0.8;
        saturation = 0.8;
    }
    v = pow(max(v * slope, float3(0.0, 0.0, 0.0)), float3(power, power, power));
    return luma + saturation * (v - luma);
}

float3 tone_map_agx(float3 color, uint look = 0u) {
    const float k_low = -12.47393;
    const float k_high = 4.026069;
    color = max(color, float3(0.0, 0.0, 0.0));
    float3 v = float3(dot(color, float3(0.842479062253094, 0.0784335999999992, 0.0792237451477643)),
                      dot(color, float3(0.0423282422610123, 0.878468636469772, 0.0791661274605434)),
                      dot(color, float3(0.0423756549057051, 0.0784336, 0.879142973793104)));
    v = clamp(log2(max(v, float3(1e-10, 1e-10, 1e-10))), float3(k_low, k_low, k_low), float3(k_high, k_high, k_high));
    v = agx_contrast((v - k_low) / (k_high - k_low));
    if (look != 0u) {
        v = agx_look(v, look);
    }
    v = float3(dot(v, float3(1.19687900512017, -0.0980208811401368, -0.0990297440797205)),
               dot(v, float3(-0.0528968517574562, 1.15190312990417, -0.0989611768448433)),
               dot(v, float3(-0.0529716355144438, -0.0980434501171241, 1.15107367264116)));
    return pow(max(v, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2));
}

// Reinhard, extended (Reinhard et al. 2002): `white` (exposed light)
// comes out as white.
float3 tone_map_reinhard(float3 color, float white) {
    return color * (1.0 + color / (white * white)) / (1.0 + color);
}

// Filmic: John Hable's curve (Uncharted 2), with Godot's exposure bias of
// 2; `white` comes out as white.
float3 hable(float3 x) {
    const float a = 0.15; // shoulder strength
    const float b = 0.50; // linear strength
    const float c = 0.10; // linear angle
    const float d = 0.20; // toe strength
    const float e = 0.02; // toe numerator
    const float f = 0.30; // toe denominator
    return (x * (a * x + c * b) + d * e) / (x * (a * x + b) + d * f) - e / f;
}

float3 tone_map_filmic(float3 color, float white) {
    return hable(2.0 * color) / hable(float3(2.0 * white, 2.0 * white, 2.0 * white));
}

// ACES: Stephen Hill's fit of the reference rendering and output
// transforms (sRGB in, sRGB out), as Godot has it: an exposure bias of 1.8
// and `white` coming out as white.
float3 aces_fit(float3 v) {
    return (v * (v + 0.0245786) - 0.000090537) / (v * (0.983729 * v + 0.4329510) + 0.238081);
}

float3 tone_map_aces(float3 color, float white) {
    color *= 1.8;
    const float3 rrt = float3(dot(color, float3(0.59719, 0.35458, 0.04823)),
                              dot(color, float3(0.07600, 0.90834, 0.01566)),
                              dot(color, float3(0.02840, 0.13383, 0.83777)));
    const float3 fitted = aces_fit(rrt);
    const float3 shown = float3(dot(fitted, float3(1.60475, -0.53108, -0.07367)),
                                dot(fitted, float3(-0.10208, 1.10813, -0.00605)),
                                dot(fitted, float3(-0.00327, -0.07276, 1.07602)));
    return shown / aces_fit(float3(white, white, white) * 1.8).x;
}

// ACES, the quick fit (Krzysztof Narkowicz's): the one most games used
// for years; a little more contrast and saturation than the full fit. The
// input scaled by 0.6 first, as he gives it, so it is as bright as ACES.
float3 tone_map_aces_fast(float3 x) {
    x *= 0.6;
    return (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
}

// Gran Turismo's (Hajime Uchimura's, 2017): a toe, a long straight middle
// that keeps contrast true, and a shoulder up to 1.
float3 tone_map_gran_turismo(float3 x) {
    const float p = 1.0;  // the brightest shown
    const float a = 1.0;  // contrast
    const float m = 0.22; // where the straight middle starts
    const float l = 0.4;  // its length
    const float c = 1.33; // the toe's curve
    const float b = 0.0;  // black
    const float l0 = ((p - m) * l) / a;
    const float s0 = m + l0;
    const float s1 = m + a * l0;
    const float c2 = (a * p) / (p - s1);
    const float cp = -c2 / p;
    const float3 w0 = 1.0 - smoothstep(0.0, m, x);
    const float3 w2 = step(float3(s0, s0, s0), x);
    const float3 w1 = 1.0 - w0 - w2;
    const float3 toe = m * pow(max(x, float3(0.0, 0.0, 0.0)) / m, float3(c, c, c)) + b;
    const float3 shoulder = p - (p - s1) * exp(cp * (x - s0));
    const float3 middle = m + a * (x - m);
    return toe * w0 + middle * w1 + shoulder * w2;
}

// Timothy Lottes's (AMD, 2016): contrast and the shoulder set apart;
// middle grey 0.18 shows as 0.267, `white` comes out white.
float3 tone_map_lottes(float3 x, float white) {
    const float a = 1.6;
    const float d = 0.977;
    const float mid_in = 0.18;
    const float mid_out = 0.267;
    const float hdr_max = white; // (at least 0.5: tone_map_by)
    const float ad_max = pow(hdr_max, a * d);
    const float ad_mid = pow(mid_in, a * d);
    const float b = (-pow(mid_in, a) + pow(hdr_max, a) * mid_out) / ((ad_max - ad_mid) * mid_out);
    const float c = (ad_max * pow(mid_in, a) - pow(hdr_max, a) * ad_mid * mid_out) / ((ad_max - ad_mid) * mid_out);
    const float3 xa = pow(max(x, float3(0.0, 0.0, 0.0)), float3(a, a, a));
    return xa / (pow(max(x, float3(0.0, 0.0, 0.0)), float3(a * d, a * d, a * d)) * b + c);
}

// Reinhard on brightness alone: the colour's hue and saturation kept, its
// brightness rolled off (`white` comes out white).
float3 tone_map_reinhard_luminance(float3 color, float white) {
    const float lum = dot(color, float3(0.2126, 0.7152, 0.0722));
    if (lum <= 1e-8) {
        return float3(0.0, 0.0, 0.0);
    }
    const float shown = lum * (1.0 + lum / (white * white)) / (1.0 + lum);
    return color * (shown / lum);
}

// Unreal Engine 3's filmic curve (Brian Karis's fit), with its gamma taken
// back out: punchy, dark shadows, the old Unreal look.
float3 tone_map_unreal_classic(float3 x) {
    const float3 shown = x / (x + 0.155) * 1.019;
    return pow(saturate(shown), float3(2.2, 2.2, 2.2));
}

// Exposure check (Filament's display range): no curve, the brightness in
// bands of one stop from middle grey: cyan is middle grey, greens and
// yellows brighter, blues darker, red six stops over, white blown, black
// eight under. For lighting a scene.
float3 exposure_bands(float3 color) {
    static const float3 bands[16] = {
        float3(0.0, 0.0, 0.0),   float3(0.1, 0.0, 0.25), float3(0.2, 0.0, 0.5), float3(0.0, 0.0, 0.6),
        float3(0.0, 0.0, 1.0),   float3(0.0, 0.35, 1.0), float3(0.0, 0.6, 0.8), float3(0.0, 0.7, 0.5),
        float3(0.0, 1.0, 1.0),   float3(0.0, 0.8, 0.0),  float3(0.5, 1.0, 0.0), float3(1.0, 1.0, 0.0),
        float3(1.0, 0.6, 0.0),   float3(1.0, 0.3, 0.0),  float3(1.0, 0.0, 0.0), float3(1.0, 1.0, 1.0),
    };
    const float lum = dot(color, float3(0.2126, 0.7152, 0.0722));
    const float stops = log2(max(lum, 1e-10) / 0.18);
    return bands[uint(clamp(floor(stops + 0.5) + 8.0, 0.0, 15.0))];
}

// RenderSettings::tone_mapper's numbers (renderer.h ToneMapper; gpu_layout.h FrameConstants::tone_mapper).
static const uint k_tone_pbr_neutral = 0u;
static const uint k_tone_agx = 1u;
static const uint k_tone_agx_punchy = 2u;
static const uint k_tone_agx_golden = 3u;
static const uint k_tone_aces = 4u;
static const uint k_tone_aces_fast = 5u;
static const uint k_tone_filmic = 6u;
static const uint k_tone_gran_turismo = 7u;
static const uint k_tone_lottes = 8u;
static const uint k_tone_reinhard = 9u;
static const uint k_tone_reinhard_luminance = 10u;
static const uint k_tone_unreal_classic = 11u;
static const uint k_tone_linear = 12u;
static const uint k_tone_exposure_bands = 13u;

// The exposed light into the screen's 0 to 1 by `mapper`, with the look:
// tone.x the white point (ACES, Filmic, Lottes and both Reinhards: the
// exposed light that comes out white), tone.y contrast (around middle
// grey, before the curve; 1: none), tone.z saturation (after it; 1: none,
// 0: grey), tone.w how much PBR Neutral takes off the darks (tone_map).
// The exposure check takes no look.
float3 tone_map_by(uint mapper, float4 tone, float3 color) {
    const float3 k_most = float3(65504.0, 65504.0, 65504.0);
    color = clamp(color, float3(0.0, 0.0, 0.0), k_most); // (no curve meets inf / inf)
    [branch] if (mapper == k_tone_exposure_bands) {
        return exposure_bands(color);
    }
    [branch] if (tone.y != 1.0) {
        // Stops from middle grey scaled: darks darker and lights lighter,
        // middle grey where it was.
        color = min(0.18 * pow(color * (1.0 / 0.18), float3(tone.y, tone.y, tone.y)), k_most);
    }
    const float white = max(tone.x, 0.5); // (renderer.cpp keeps it 0.5 to 64)
    float3 shown;
    // A uniform branch (one curve a frame), never flattened into all of them.
    [branch] if (mapper == k_tone_agx) {
        shown = tone_map_agx(color);
    } else [branch] if (mapper == k_tone_agx_punchy) {
        shown = tone_map_agx(color, 1u);
    } else [branch] if (mapper == k_tone_agx_golden) {
        shown = tone_map_agx(color, 2u);
    } else [branch] if (mapper == k_tone_aces) {
        shown = tone_map_aces(color, white);
    } else [branch] if (mapper == k_tone_aces_fast) {
        shown = tone_map_aces_fast(color);
    } else [branch] if (mapper == k_tone_filmic) {
        shown = tone_map_filmic(color, white);
    } else [branch] if (mapper == k_tone_gran_turismo) {
        shown = tone_map_gran_turismo(color);
    } else [branch] if (mapper == k_tone_lottes) {
        shown = tone_map_lottes(color, white);
    } else [branch] if (mapper == k_tone_reinhard) {
        shown = tone_map_reinhard(color, white);
    } else [branch] if (mapper == k_tone_reinhard_luminance) {
        shown = tone_map_reinhard_luminance(color, white);
    } else [branch] if (mapper == k_tone_unreal_classic) {
        shown = tone_map_unreal_classic(color);
    } else [branch] if (mapper == k_tone_linear) {
        shown = color;
    } else {
        shown = tone_map(color, tone.w);
    }
    shown = max(shown, float3(0.0, 0.0, 0.0));
    if (tone.z != 1.0) {
        const float luma = dot(shown, float3(0.2126, 0.7152, 0.0722));
        shown = luma + tone.z * (shown - luma);
    }
    return saturate(shown);
}

float3 tone_map_frame(Frame f, float3 color) { return tone_map_by(f.tone_mapper, f.tone, color); }

// HDR output: the tone mapped image (`shown`, 0 to 1, its curve and look)
// given the screen's range above the paper white, `peak` times it: up to
// the middle of the curve nothing changes (so turning HDR on does not
// brighten the picture), and as the curve rolls the highlights off they
// are brought up towards the exposed light's own brightness (`exposed`),
// held under the peak by a soft shoulder (PBR Neutral's, reaching `peak`
// instead of 1). The highlight's colour goes over from the curve's to the
// exposed light's own, its channels scaled alike: an SDR curve fades a
// bright red lamp to white to fit it under 1, but an HDR screen has the
// room to show it red.
float3 hdr_extend(float3 exposed, float3 shown, float peak) {
    const float most_shown = max(shown.r, max(shown.g, shown.b));
    if (peak <= 1.0 || most_shown <= 0.5) {
        return shown;
    }
    const float start = 0.8;
    float held = max(exposed.r, max(exposed.g, exposed.b));
    if (held > start) {
        const float d = peak - start;
        held = peak - d * d / (held + d - start);
    }
    const float t = smoothstep(0.5, 1.0, most_shown);
    const float most_exposed = max(exposed.r, max(exposed.g, exposed.b));
    const float3 bright = most_exposed > 0.0 ? exposed * (max(held, most_shown) / most_exposed) : shown;
    return lerp(shown, bright, t);
}

// The exposed light tone mapped for the frame's screen, not yet encoded:
// for an HDR one carried on into its range (not the exposure check). What
// is drawn "as it is" (a: 0, post passes it on) uses this too.
float3 tone_map_screen(Frame f, float3 exposed) {
    const float3 shown = tone_map_frame(f, exposed);
    if (f.display.x <= 0.0 || f.tone_mapper == k_tone_exposure_bands) {
        return shown;
    }
    return hdr_extend(clamp(exposed, float3(0.0, 0.0, 0.0), float3(65504.0, 65504.0, 65504.0)), shown, f.display.z);
}

// What the target takes: sRGB targets the colour as it is (the view
// encodes it); an HDR10 target its PQ signal, the paper white at f.display.y nits.
float3 display_output(Frame f, float3 shown) {
    return f.display.x > 0.0 ? hdr10_encode(shown, f.display.y) : shown;
}
