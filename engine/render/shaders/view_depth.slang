// View-space points, normals and octahedral packing from this frame's
// depth buffer (reverse-Z), shared by the passes that read depth alone:
// ambient occlusion (ao.slang) and the near light (near_light.slang).
#pragma once
#include "common.slang"

// The view-space point of a full-size pixel (z negative ahead), and
// whether anything is drawn there.
// Off the screen counts as nothing drawn.
float3 point_at(Frame f, float d, float2 pos) {
    const float z = f.near_plane / d;
    const float2 uv = (pos + 0.5) / float2(f.width, f.height);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return float3(ndc.x * z / f.p00, ndc.y * z / f.p11, -z);
}

float3 view_point(Frame f, Texture2D<float> depth, int2 px, out bool drawn) {
    drawn = false;
    if (any(px < int2(0, 0)) || px.x >= int(f.width) || px.y >= int(f.height)) {
        return float3(0.0, 0.0, -1.0e6);
    }
    const float d = depth.Load(int3(px, 0));
    drawn = d > 0.0;
    return drawn ? point_at(f, d, float2(px)) : float3(0.0, 0.0, -1.0e6);
}

// The view-space point at a fractional pixel position: reverse-Z depth is
// linear across the screen on a plane, so it is interpolated between the
// four pixels round it (where all four are drawn; else the nearest), and
// samples lie on the slice exactly (rounding them would lift the horizon
// of open ground half the time).
float3 view_point_between(Frame f, Texture2D<float> depth, float2 pos, out bool drawn) {
    drawn = false;
    if (any(pos < float2(0.0, 0.0)) || pos.x > f.width - 1.0 || pos.y > f.height - 1.0) {
        return float3(0.0, 0.0, -1.0e6);
    }
    const int2 base = min(int2(floor(pos)), int2(int(f.width) - 2, int(f.height) - 2));
    const float2 t = saturate(pos - float2(base));
    const float d00 = depth.Load(int3(base, 0));
    const float d10 = depth.Load(int3(base + int2(1, 0), 0));
    const float d01 = depth.Load(int3(base + int2(0, 1), 0));
    const float d11 = depth.Load(int3(base + int2(1, 1), 0));
    float d;
    if (d00 > 0.0 && d10 > 0.0 && d01 > 0.0 && d11 > 0.0) {
        d = lerp(lerp(d00, d10, t.x), lerp(d01, d11, t.x), t.y);
    } else {
        const int2 nearest = base + int2(round(t));
        d = depth.Load(int3(nearest, 0));
    }
    drawn = d > 0.0;
    return drawn ? point_at(f, d, pos) : float3(0.0, 0.0, -1.0e6);
}

float2 encode_octahedral(float3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return n.xy;
}

float3 decode_octahedral(float2 q) {
    float3 n = float3(q, 1.0 - abs(q.x) - abs(q.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return safe_normalize(n, float3(0.0, 0.0, 1.0));
}

// The flatter of two differences (so edges do not bend the normal).
float3 flatter(float3 here, float3 a, float3 b, bool a_drawn, bool b_drawn) {
    const float3 da = here - a;
    const float3 db = b - here;
    if (!a_drawn && !b_drawn) return float3(0.0, 0.0, 0.0); // (the normal falls back to the view)
    if (!a_drawn) return db;
    if (!b_drawn) return da;
    return abs(da.z) < abs(db.z) ? da : db;
}
