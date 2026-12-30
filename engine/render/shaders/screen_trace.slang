// A ray against this frame's depth buffer, for sharp reflections from
// the screen (reflect.slang on glossy surfaces, water.slang on water).
#pragma once
#include "common.slang"

static const uint k_ssr_steps = 32;
static const uint k_ssr_refine = 6;
static const float k_ssr_distance = 200.0; // metres, at most

float2 ndc_to_uv(float2 ndc) { return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5); }

// How far a screen position is from leaving the screen, faded over a
// tenth of it (0 at the edge, 1 well inside).
float edge_fade(float2 uv) {
    const float2 e = min(uv, 1.0 - uv);
    return saturate(min(e.x, e.y) * 10.0);
}

// How thick what the depth buffer holds is taken to be (metres at a
// distance): a ray this far behind a surface still hits it.
float ssr_thickness(float z) { return 0.3 + 0.02 * z; }

// The pixel a view-space point falls in (clamped to the screen), and the
// distance the depth buffer holds there (3e38: nothing drawn).
float scene_distance(Frame f, Texture2D<float> depth, float3 q, out int2 px) {
    const float2 uv = ndc_to_uv(float2(f.p00 * q.x, f.p11 * q.y) / -q.z);
    px = clamp(int2(uv * float2(f.width, f.height)), int2(0, 0), int2(int(f.width) - 1, int(f.height) - 1));
    const float d = depth.Load(int3(px, 0));
    return d > 0.0 ? f.near_plane / d : 3.0e38;
}

// The ray from `p` (camera-relative, already off the surface) along `r`
// (unit) against the depth buffer, in `steps` steps and `refine` halvings.
// True on a hit: `hit_px` is the pixel it hits, `trust` how much to trust
// it (screen edges, rays back at the camera). On a miss that ended on
// screen in front of what is drawn there (the ray went on into the open),
// `end_trust` is as much for where it ended: pixel `end_px`, `end_t` along
// it; 0 when it left the screen or ended behind something.
bool screen_ray_steps(Frame f, Texture2D<float> depth, float3 p, float3 r, uint steps, uint refine, out int2 hit_px,
                      out float trust, out int2 end_px, out float end_t, out float end_trust) {
    hit_px = int2(0, 0);
    trust = 0.0;
    end_px = int2(0, 0);
    end_t = 0.0;
    end_trust = 0.0;
    const float3 vo = float3(dot(f.view_rows[0].xyz, p), dot(f.view_rows[1].xyz, p), dot(f.view_rows[2].xyz, p));
    const float3 vr = float3(dot(f.view_rows[0].xyz, r), dot(f.view_rows[1].xyz, r), dot(f.view_rows[2].xyz, r));
    // Rays coming back at the camera meet what is behind it: faded out.
    const float towards = saturate((0.6 - vr.z) * 2.5);
    if (towards <= 0.0 || -vo.z <= f.near_plane * 1.5) {
        return false;
    }
    float len = k_ssr_distance;
    if (vr.z > 0.0) {
        len = min(len, (-vo.z - f.near_plane * 1.5) / vr.z); // stays in front of the camera
    }
    if (len <= 0.0) {
        return false;
    }
    float before = 0.0;
    bool open = false; // the last step was in front of what the screen shows
    float2 open_uv = float2(0.0, 0.0);
    [loop]
    for (uint i = 0; i < steps; ++i) {
        const float k = float(i + 1) / float(steps);
        const float t = len * k * k; // finer near the surface
        const float3 q = vo + vr * t;
        const float2 uv = ndc_to_uv(float2(f.p00 * q.x, f.p11 * q.y) / -q.z);
        if (any(uv < 0.0) || any(uv >= 1.0)) {
            return false; // left the screen
        }
        int2 px;
        if (-q.z > scene_distance(f, depth, q, px)) {
            open = false;
            // Behind what the screen shows: find where it went in.
            float lo = before;
            float hi = t;
            [loop]
            for (uint j = 0; j < refine; ++j) {
                const float mid = 0.5 * (lo + hi);
                const float3 m = vo + vr * mid;
                int2 mpx;
                if (-m.z > scene_distance(f, depth, m, mpx)) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
            const float3 m = vo + vr * hi;
            int2 mpx;
            const float zs = scene_distance(f, depth, m, mpx);
            if (-m.z - zs < ssr_thickness(zs)) {
                const float2 muv = ndc_to_uv(float2(f.p00 * m.x, f.p11 * m.y) / -m.z);
                hit_px = mpx;
                trust = towards * edge_fade(muv);
                return true;
            }
            // Passed behind something thin: go on, from in front of it.
        } else {
            before = t;
            open = true;
            open_uv = uv;
            end_px = px;
        }
    }
    if (open) {
        end_t = before;
        end_trust = towards * edge_fade(open_uv);
    }
    return false;
}

bool screen_ray(Frame f, Texture2D<float> depth, float3 p, float3 r, out int2 hit_px, out float trust) {
    int2 end_px;
    float end_t;
    float end_trust;
    return screen_ray_steps(f, depth, p, r, k_ssr_steps, k_ssr_refine, hit_px, trust, end_px, end_t, end_trust);
}

// A mirror-sharp surface's ray (glass): its steps even across the screen, not along the ray, so that
// what it passes is sampled every `k_mirror_stride` pixels wherever it runs (steps even along the ray
// are metres apart far off and left holes, stripes and stair-stepped edges in a sharp copy); `most`
// steps at the most (a longer run's are wider), then `refine` halvings. The ray is cut where it leaves
// the view. A step that lands behind what the screen shows by more than that thing can be thick (the
// depth the step itself spans counted) has passed behind it, unseen: the march goes on.
static const float k_mirror_stride = 6.0; // pixels a step at 1080 lines
bool screen_ray_even(Frame f, Texture2D<float> depth, float3 p, float3 r, uint most, uint refine, out int2 hit_px, out float trust) {
    hit_px = int2(0, 0);
    trust = 0.0;
    const float3 vo = float3(dot(f.view_rows[0].xyz, p), dot(f.view_rows[1].xyz, p), dot(f.view_rows[2].xyz, p));
    const float3 vr = float3(dot(f.view_rows[0].xyz, r), dot(f.view_rows[1].xyz, r), dot(f.view_rows[2].xyz, r));
    const float towards = saturate((0.6 - vr.z) * 2.5);
    if (towards <= 0.0 || -vo.z <= f.near_plane * 1.5) {
        return false;
    }
    float len = k_ssr_distance;
    if (vr.z > 0.0) {
        len = min(len, (-vo.z - f.near_plane * 1.5) / vr.z);
    }
    const float4 a = float4(-vo.z - f.p00 * vo.x, -vo.z + f.p00 * vo.x, -vo.z - f.p11 * vo.y, -vo.z + f.p11 * vo.y);
    const float4 b = float4(-vr.z - f.p00 * vr.x, -vr.z + f.p00 * vr.x, -vr.z - f.p11 * vr.y, -vr.z + f.p11 * vr.y);
    if (any(a <= 0.0)) {
        return false;
    }
    const float4 out_at = float4(b.x < 0.0 ? a.x / -b.x : len, b.y < 0.0 ? a.y / -b.y : len, b.z < 0.0 ? a.z / -b.z : len,
                                 b.w < 0.0 ? a.w / -b.w : len);
    len = min(len, 0.999 * min(min(out_at.x, out_at.y), min(out_at.z, out_at.w)));
    if (len <= 0.0) {
        return false;
    }
    // Its two ends on the screen (pixels) and one over their depths: both run evenly between them.
    const float3 ve = vo + vr * len;
    const float2 size = float2(f.width, f.height);
    const float2 from_px = ndc_to_uv(float2(f.p00 * vo.x, f.p11 * vo.y) / -vo.z) * size;
    const float2 to_px = ndc_to_uv(float2(f.p00 * ve.x, f.p11 * ve.y) / -ve.z) * size;
    const float2 inverse = float2(1.0 / -vo.z, 1.0 / -ve.z);
    const float run = length(to_px - from_px);
    const uint steps = clamp(uint(run / (k_mirror_stride * f.height / 1080.0)) + 1u, 4u, most);
    const int2 last = int2(size) - 1;
    float before = 0.0;
    float before_z = -vo.z;
    [loop]
    for (uint i = 0; i < steps; ++i) {
        const float s = float(i + 1u) / float(steps);
        const float z = 1.0 / lerp(inverse.x, inverse.y, s);
        const int2 px = clamp(int2(lerp(from_px, to_px, s)), int2(0, 0), last);
        const float d = depth.Load(int3(px, 0));
        const float scene = d > 0.0 ? f.near_plane / d : 3.0e38;
        if (z > scene) {
            if (z - scene < ssr_thickness(scene) + abs(z - before_z)) {
                // Went in between the last step and this one: where.
                float lo = before;
                float hi = s;
                [loop]
                for (uint j = 0; j < refine; ++j) {
                    const float mid = 0.5 * (lo + hi);
                    const float mz = 1.0 / lerp(inverse.x, inverse.y, mid);
                    const int2 mpx = clamp(int2(lerp(from_px, to_px, mid)), int2(0, 0), last);
                    const float md = depth.Load(int3(mpx, 0));
                    if (mz > (md > 0.0 ? f.near_plane / md : 3.0e38)) {
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                const float hz = 1.0 / lerp(inverse.x, inverse.y, hi);
                const float2 at = lerp(from_px, to_px, hi);
                const int2 hpx = clamp(int2(at), int2(0, 0), last);
                const float hd = depth.Load(int3(hpx, 0));
                const float hs = hd > 0.0 ? f.near_plane / hd : 3.0e38;
                // (Where it went in, it is on the thing's face: within a pixel's reach of it, or it went
                // in behind an edge and this is not what it met.)
                if (hz - hs < ssr_thickness(hs) * 0.5) {
                    hit_px = hpx;
                    trust = towards * edge_fade(at / size);
                    return true;
                }
            }
            // (Behind something, unseen: on, from here.)
        }
        before = s;
        before_z = z;
    }
    return false;
}
