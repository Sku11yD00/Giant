#include "subsurface.h"

#include "relief.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace giant::render {

namespace {

// d'Eon and Luebke's six Gaussians for skin: variances (mm^2) and each
// channel's weight.
constexpr float k_variance[6] = {0.0064f, 0.0484f, 0.187f, 0.567f, 1.99f, 7.41f};
constexpr float k_weight[6][3] = {{0.233f, 0.455f, 0.649f}, {0.100f, 0.336f, 0.344f}, {0.118f, 0.198f, 0.0f},
                                  {0.113f, 0.007f, 0.007f}, {0.358f, 0.004f, 0.0f}, {0.078f, 0.0f, 0.0f}};

float gaussian(float variance, float x) {
    return std::exp(-x * x / (2.0f * variance)) / std::sqrt(2.0f * std::numbers::pi_v<float> * variance);
}

float finite_in(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

float offset_at(u32 i) {
    const float t = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(k_subsurface_taps - 1);
    return t * std::fabs(t);
}

} // namespace

float skin_profile_reach_mm() { return 3.0f * std::sqrt(k_variance[5]); }

std::array<float, 3> skin_profile(float mm) {
    std::array<float, 3> out{};
    for (u32 g = 0; g < 6; ++g) {
        const float v = gaussian(k_variance[g], mm);
        for (u32 c = 0; c < 3; ++c) out[c] += k_weight[g][c] * v;
    }
    return out;
}

std::array<float, 3> skin_transmittance(float mm) {
    std::array<float, 3> out{};
    for (u32 g = 0; g < 6; ++g) {
        const float e = std::exp(-mm * mm / k_variance[g]);
        for (u32 c = 0; c < 3; ++c) out[c] += k_weight[g][c] * e;
    }
    return out;
}

gpu::SkinLook to_gpu(const SkinLook& look, u32 detail, u32 displacement, u32 through, u32 masks) {
    gpu::SkinLook out{};
    out.scatter = finite_in(look.scatter, 0.0005f, 100.0f, 0.012f);
    out.strength = finite_in(look.strength, 0.0f, 1.0f, 1.0f);
    out.lobe_roughness[0] = finite_in(look.lobe_roughness[0], 0.1f, 4.0f, 0.75f);
    out.lobe_roughness[1] = finite_in(look.lobe_roughness[1], 0.1f, 4.0f, 1.3f);
    out.lobe_mix = finite_in(look.lobe_mix, 0.0f, 1.0f, 0.15f);
    out.transmission = finite_in(look.transmission, 0.0f, 1.0f, 1.0f);
    out.detail_normal = detail;
    out.detail_tiling = finite_in(look.detail_tiling, 1.0f, 256.0f, 16.0f);
    out.detail_strength = finite_in(look.detail_strength, 0.0f, 1.0f, 1.0f);
    out.gloss = finite_in(look.gloss, 0.0f, 1.0f, 1.0f) + (look.shine ? 2.0f : 0.0f);
    out.wrinkles = 0xFFFFFFFFu; // (the renderer places them)
    out.glow = 0xFFFFFFFFu;     // (and these)
    out.displacement = displacement;
    out.displacement_depth = finite_in(look.displacement_depth, 0.0f, 1.0f, 0.0f);
    out.relief_levels = std::min(look.relief_levels, k_relief_most_levels);
    out.transmission_map = out.transmission > 0.0f ? through : rhi::k_no_descriptor;
    out.masks = masks;
    return out;
}

bool skin_glow_shows(const SkinGlow& glow) {
    const float strength = finite_in(glow.strength, 0.0f, 1000.0f, 0.0f);
    const float most = std::max({glow.color.x, glow.color.y, glow.color.z});
    const auto finite = [](const DVec3& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    return strength > 0.0f && std::isfinite(most) && most > 0.0f && finite(glow.feet) && finite(glow.core_at);
}

gpu::SkinGlow to_gpu(const SkinGlow& glow, const DVec3& camera) {
    const SkinGlow d;
    gpu::SkinGlow out{};
    const float strength = skin_glow_shows(glow) ? finite_in(glow.strength, 0.0f, 1000.0f, 0.0f) : 0.0f;
    out.color_strength[0] = finite_in(glow.color.x, 0.0f, 1.0f, d.color.x) * strength;
    out.color_strength[1] = finite_in(glow.color.y, 0.0f, 1.0f, d.color.y) * strength;
    out.color_strength[2] = finite_in(glow.color.z, 0.0f, 1.0f, d.color.z) * strength;
    out.even = finite_in(glow.even, 0.0f, 16.0f, d.even);
    out.rim = finite_in(glow.rim, 0.0f, 16.0f, d.rim);
    out.lines = finite_in(glow.lines, 0.0f, 16.0f, d.lines);
    out.line_scale = finite_in(glow.line_scale, 0.5f, 256.0f, d.line_scale);
    // (Wrapped, so a long game keeps its float precision: the lines' pattern repeats each 1000 s.)
    out.flow = std::isfinite(glow.flow) ? static_cast<float>(std::fmod(static_cast<double>(glow.flow), 1000.0)) : 0.0f;
    out.band = finite_in(glow.band, 0.0f, 16.0f, 0.0f);
    out.band_at = finite_in(glow.band_at, -1.0f, 2.0f, 0.0f);
    out.band_width = finite_in(glow.band_width, 0.005f, 1.0f, d.band_width);
    const Vec3 feet = to_camera_relative(glow.feet, camera);
    const Vec3 core = to_camera_relative(glow.core_at, camera);
    const auto finite3 = [](const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    if (finite3(feet)) {
        out.feet[0] = feet.x;
        out.feet[1] = feet.y;
        out.feet[2] = feet.z;
    }
    out.height = finite_in(glow.height, 0.01f, 100000.0f, d.height);
    if (finite3(core)) {
        out.core_at[0] = core.x;
        out.core_at[1] = core.y;
        out.core_at[2] = core.z;
        out.core_radius = finite_in(glow.core_radius, 0.0f, 100000.0f, 0.0f);
        out.core = out.core_radius > 0.0f ? finite_in(glow.core, 0.0f, 16.0f, 0.0f) : 0.0f;
    }
    return out;
}

gpu::EyeLook to_gpu(const EyeLook& look) {
    const EyeLook d;
    gpu::EyeLook out{};
    out.iris_radius = finite_in(look.iris_radius, 0.02f, 0.5f, d.iris_radius);
    out.pupil_radius = finite_in(look.pupil_radius, 0.0f, 0.95f, d.pupil_radius);
    // (Deeper, the iris would fold over itself at its near rim seen from the side.)
    out.iris_depth = finite_in(look.iris_depth, 0.0f, 0.45f, d.iris_depth);
    out.limbal = finite_in(look.limbal, 0.0f, 0.5f, d.limbal);
    out.iris_color[0] = finite_in(look.iris_color.x, 0.0f, 1.0f, d.iris_color.x);
    out.iris_color[1] = finite_in(look.iris_color.y, 0.0f, 1.0f, d.iris_color.y);
    out.iris_color[2] = finite_in(look.iris_color.z, 0.0f, 1.0f, d.iris_color.z);
    out.painted = look.painted ? 1.0f : 0.0f;
    out.limbal_darkness = finite_in(look.limbal_darkness, 0.0f, 1.0f, d.limbal_darkness);
    // (Over 0.02 of the iris radius at least: no hard edge.)
    out.limbal_to = finite_in(look.limbal_to, 0.0f, 4.0f, 0.0f);
    if (out.limbal_to > 0.0f) out.limbal_to = std::max(out.limbal_to, 0.02f);
    out.limbal_from = out.limbal_to > 0.0f ? finite_in(look.limbal_from, 0.0f, out.limbal_to - 0.02f, 0.0f) : 0.0f;
    // (A painted iris's soft edge into the white: over 0.02 of the iris radius at least, as the
    // ring's; its colour 10 bits a channel, linear.)
    out.white_to = finite_in(look.white_to, 0.0f, 4.0f, 0.0f);
    if (out.white_to > 0.0f) out.white_to = std::max(out.white_to, 0.02f);
    out.white_from = out.white_to > 0.0f ? finite_in(look.white_from, 0.0f, out.white_to - 0.02f, 0.0f) : 0.0f;
    const auto ten = [](float v, float fallback) { return static_cast<u32>(std::lround(finite_in(v, 0.0f, 1.0f, fallback) * 1023.0f)); };
    out.white_color = ten(look.white_color.x, d.white_color.x) | (ten(look.white_color.y, d.white_color.y) << 10) |
                      (ten(look.white_color.z, d.white_color.z) << 20);
    out.cornea_roughness = finite_in(look.cornea_roughness, 0.045f, 1.0f, d.cornea_roughness);
    out.bulge = finite_in(look.bulge, 0.0f, 1.0f, d.bulge);
    out.shade = finite_in(look.shade, 0.0f, 1.0f, d.shade);
    out.shade_color[0] = finite_in(look.shade_color.x, 0.0f, 1.0f, d.shade_color.x);
    out.shade_color[1] = finite_in(look.shade_color.y, 0.0f, 1.0f, d.shade_color.y);
    out.shade_color[2] = finite_in(look.shade_color.z, 0.0f, 1.0f, d.shade_color.z);
    out.white_brightness = finite_in(look.white_brightness, 0.0f, 2.0f, d.white_brightness);
    out.iris_brightness = finite_in(look.iris_brightness, 0.0f, 2.0f, d.iris_brightness);
    out.shade_to = finite_in(look.shade_to, 0.0f, 1.0f, d.shade_to);
    if (out.shade_to > 0.0f) out.shade_to = std::max(out.shade_to, 0.02f);
    out.shade_from = finite_in(look.shade_from, 0.0f, out.shade_to, 0.0f);
    out.lid_shade = finite_in(look.lid_shade, 0.0f, 1.0f, d.lid_shade);
    out.lid_color[0] = finite_in(look.lid_color.x, 0.0f, 1.0f, d.lid_color.x);
    out.lid_color[1] = finite_in(look.lid_color.y, 0.0f, 1.0f, d.lid_color.y);
    out.lid_color[2] = finite_in(look.lid_color.z, 0.0f, 1.0f, d.lid_color.z);
    // (Fading in over 0.02 of the uv at least: a hard edge would crawl across the eye.)
    // (Below the centre too: an eye whose lids part more below its centre than above.)
    out.lid_to = std::max(finite_in(look.lid_to, -1.0f, 1.0f, d.lid_to), -0.98f);
    out.lid_from = finite_in(look.lid_from, -1.0f, out.lid_to - 0.02f, std::min(d.lid_from, out.lid_to - 0.02f));
    // (Any angle, round the circle: 270 is -90.)
    const float degrees = std::isfinite(look.lid_angle) ? std::remainder(look.lid_angle, 360.0f) : d.lid_angle;
    const float angle = degrees * (std::numbers::pi_v<float> / 180.0f);
    out.lid_up[0] = std::sin(angle); // (+u at 90 degrees)
    out.lid_up[1] = std::cos(angle);
    out.tear_line = finite_in(look.tear_line, 0.0f, 1.0f, d.tear_line);
    out.tear_width = finite_in(look.tear_width, 0.002f, 0.1f, d.tear_width);
    return out;
}

gpu::HairCardLook to_gpu(const HairCardLook& look, u32 flow, u32 root, u32 id, u32 shine_mask) {
    const HairCardLook d;
    gpu::HairCardLook out{};
    out.shine = finite_in(look.shine, 0.0f, 4.0f, d.shine);
    out.second_shine = finite_in(look.second_shine, 0.0f, 4.0f, d.second_shine);
    out.shift = finite_in(look.shift, -0.5f, 0.5f, d.shift);
    out.backlight = finite_in(look.backlight, 0.0f, 1.0f, d.backlight);
    out.root_darkness = finite_in(look.root_darkness, 0.0f, 1.0f, d.root_darkness);
    out.strands = finite_in(look.strands, 1.0f, 1024.0f, d.strands);
    out.variation = finite_in(look.variation, 0.0f, 1.0f, d.variation);
    out.depth_shade = finite_in(look.depth_shade, 0.0f, 1.0f, d.depth_shade);
    out.along_u = look.along_u ? 1.0f : 0.0f;
    out.flip = look.flip ? 1.0f : 0.0f;
    out.flow_map = flow;
    out.root_map = root;
    out.id_map = id;
    out.shine_mask = shine_mask;
    out.id_shift_dark = finite_in(look.id_shift_dark, -0.5f, 0.5f, d.id_shift_dark);
    out.id_shift_light = finite_in(look.id_shift_light, -0.5f, 0.5f, d.id_shift_light);
    out.recolor = finite_in(look.recolor, 0.0f, 1.0f, d.recolor);
    out.root_tip = finite_in(look.root_tip, 0.0f, 1.0f, d.root_tip);
    const auto color = [](const Vec3& c, const Vec3& fallback, float* to) {
        to[0] = finite_in(c.x, 0.0f, 1.0f, fallback.x);
        to[1] = finite_in(c.y, 0.0f, 1.0f, fallback.y);
        to[2] = finite_in(c.z, 0.0f, 1.0f, fallback.z);
    };
    color(look.root_color, d.root_color, out.root_color);
    color(look.tip_color, d.tip_color, out.tip_color);
    for (u32 i = 0; i < 2; ++i) {
        const HairCardLook::Dye& dye = look.dyes[i];
        const HairCardLook::Dye& dd = d.dyes[i];
        gpu::HairCardLook::Dye& g = out.dyes[i];
        color(dye.color, dd.color, g.color);
        g.strength = finite_in(dye.strength, 0.0f, 1.0f, dd.strength);
        float range[3] = {finite_in(dye.from, 0.0f, 1.0f, dd.from), finite_in(dye.peak, 0.0f, 1.0f, dd.peak),
                          finite_in(dye.to, 0.0f, 1.0f, dd.to)};
        std::sort(range, range + 3);
        g.from = range[0];
        g.peak = range[1];
        g.to = range[2];
        g.root_mask = finite_in(dye.root_mask, 0.0f, 1.0f, dd.root_mask);
        g.root_mask_invert = finite_in(dye.root_mask_invert, 0.0f, 1.0f, dd.root_mask_invert);
    }
    color(look.painted_color, d.painted_color, out.dyes[0].more);
    out.dyes[1].more[0] = finite_in(look.painted, 0.0f, 1.0f, d.painted);
    return out;
}

SubsurfaceKernel subsurface_kernel() {
    // Each tap stands for the stretch halfway to its neighbours; the
    // profile is integrated over it (a few samples), so the narrow
    // Gaussians (blue's, mostly) land in the middle tap whole.
    std::array<std::array<float, 3>, k_subsurface_taps> w{};
    const float reach = skin_profile_reach_mm();
    for (u32 i = 0; i < k_subsurface_taps; ++i) {
        const float lo = i == 0 ? -1.0f : 0.5f * (offset_at(i - 1) + offset_at(i));
        const float hi = i + 1 == k_subsurface_taps ? 1.0f : 0.5f * (offset_at(i) + offset_at(i + 1));
        constexpr u32 k_steps = 64;
        for (u32 s = 0; s < k_steps; ++s) {
            const float x = lo + (hi - lo) * (static_cast<float>(s) + 0.5f) / static_cast<float>(k_steps);
            const std::array<float, 3> p = skin_profile(x * reach);
            for (u32 c = 0; c < 3; ++c) w[i][c] += p[c] * (hi - lo) / static_cast<float>(k_steps);
        }
    }
    std::array<float, 3> sum{};
    for (const auto& t : w) {
        for (u32 c = 0; c < 3; ++c) sum[c] += t[c];
    }
    SubsurfaceKernel out{};
    // The middle tap first, then the rest in order.
    constexpr u32 middle = k_subsurface_taps / 2;
    u32 at = 0;
    const auto put = [&](u32 i) {
        SubsurfaceTap& t = out[at++];
        for (u32 c = 0; c < 3; ++c) t.weight[c] = w[i][c] / sum[c];
        t.offset = offset_at(i);
    };
    put(middle);
    for (u32 i = 0; i < k_subsurface_taps; ++i) {
        if (i != middle) put(i);
    }
    return out;
}

} // namespace giant::render
