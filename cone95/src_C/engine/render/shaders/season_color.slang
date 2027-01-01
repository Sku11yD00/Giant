// The colour the year turns what is green to (src/season_color.h, the same line for line).
#pragma once

float season_when(float tone) { return frac(tone * 37.0); }
float3 season_held(float3 v) { return v * (0.9 / max(0.9, max(v.r, max(v.g, v.b)))); }
float3 season_color(float3 c, float2 season, float tone, float when, bool grass) {
    const float3 weights = float3(0.2126, 0.7152, 0.0722);
    const float g = max(c.g, 1e-4);
    const float green = smoothstep(0.0, 0.2, (g - c.r) / g) * smoothstep(0.1, 0.35, (g - c.b) / g);
    const float lum = dot(c, weights);
    if (grass) {
        const float3 straw = season_held(float3(1.3195, 0.9790, 0.4682) * (lum * 1.25));
        return lerp(c, straw, (0.35 * season.x + 0.6 * season.y) * green);
    }
    const float t = smoothstep(0.0, 1.0, season.x * 1.7 - 0.7 * when);
    const float red = smoothstep(0.65, 0.95, tone);
    const float3 yellow = float3(0.80, 0.52, 0.05);
    const float3 own = lerp(lerp(yellow, float3(0.75, 0.27, 0.03), smoothstep(0.2, 0.55, tone)), float3(0.50, 0.085, 0.03), red);
    const float3 hue = lerp(yellow, own, t);
    float3 turned = lerp(c, season_held(hue * (lum * (1.55 - 0.35 * red) / dot(hue, weights))), t);
    turned = lerp(turned, season_held(float3(1.5802, 0.8955, 0.4214) * (lum * 0.8)), season.y * 0.85 * t);
    return lerp(c, turned, green);
}
