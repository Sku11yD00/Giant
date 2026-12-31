// Skin's light spread (src/subsurface.h): the separable kernel from the
// measured skin profile.
#include "subsurface.h"

#include "giant_test.h"

#include "giant/rhi/rhi.h"

#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::render;

GIANT_TEST("subsurface: skin's kernel keeps the light, the middle first, red spreading furthest") {
    const SubsurfaceKernel k = subsurface_kernel();
    float sum[3] = {};
    float spread[3] = {}; // second moments
    for (const SubsurfaceTap& t : k) {
        GIANT_CHECK(std::isfinite(t.offset) && t.offset >= -1.0f && t.offset <= 1.0f);
        for (u32 c = 0; c < 3; ++c) {
            GIANT_CHECK(std::isfinite(t.weight[c]) && t.weight[c] >= 0.0f);
            sum[c] += t.weight[c];
            spread[c] += t.weight[c] * t.offset * t.offset;
        }
    }
    for (u32 c = 0; c < 3; ++c) GIANT_CHECK(std::fabs(sum[c] - 1.0f) < 1e-4f); // nothing gained or lost
    GIANT_CHECK(spread[0] > spread[1] && spread[1] > spread[2]);
    // The middle tap first, the heaviest; the rest in order, mirrored.
    GIANT_CHECK(k[0].offset == 0.0f);
    for (u32 i = 1; i < k_subsurface_taps; ++i) {
        for (u32 c = 0; c < 3; ++c) GIANT_CHECK(k[i].weight[c] <= k[0].weight[c]);
        if (i + 1 < k_subsurface_taps) GIANT_CHECK(k[i].offset < k[i + 1].offset);
        const SubsurfaceTap& mirror = k[k_subsurface_taps - i];
        GIANT_CHECK(std::fabs(k[i].offset + mirror.offset) < 1e-6f);
        for (u32 c = 0; c < 3; ++c) GIANT_CHECK(std::fabs(k[i].weight[c] - mirror.weight[c]) < 1e-6f);
    }
    GIANT_CHECK(k[1].offset == -1.0f && k[k_subsurface_taps - 1].offset == 1.0f);
    // The profile: falls away from the middle, red's slowest.
    const auto at0 = skin_profile(0.0f);
    const auto at2 = skin_profile(2.0f);
    for (u32 c = 0; c < 3; ++c) GIANT_CHECK(at2[c] < at0[c]);
    GIANT_CHECK(at2[0] / at0[0] > at2[1] / at0[1] && at2[1] / at0[1] >= at2[2] / at0[2]);
    GIANT_CHECK(std::fabs(skin_profile_reach_mm() - 3.0f * std::sqrt(7.41f)) < 1e-4f);
}

GIANT_TEST("subsurface: light through skin: all at none, less the deeper, red getting through furthest") {
    const std::array<float, 3> none = skin_transmittance(0.0f);
    for (u32 c = 0; c < 3; ++c) GIANT_CHECK(std::fabs(none[c] - 1.0f) < 1e-3f);
    std::array<float, 3> before = none;
    for (float mm = 0.25f; mm <= 8.0f; mm += 0.25f) {
        const std::array<float, 3> t = skin_transmittance(mm);
        for (u32 c = 0; c < 3; ++c) {
            GIANT_CHECK(t[c] <= before[c] + 1e-6f && t[c] >= 0.0f);
        }
        GIANT_CHECK(t[0] >= t[1] && t[1] >= t[2]);
        before = t;
    }
    // A millimetre lets some red through and almost no blue; ten, none.
    const std::array<float, 3> one = skin_transmittance(1.0f);
    GIANT_CHECK(one[0] > 0.25f && one[2] < 0.01f);
    const std::array<float, 3> ten = skin_transmittance(10.0f);
    GIANT_CHECK(ten[0] < 0.01f);
}

GIANT_TEST("subsurface: a skin look for the GPU keeps its values in range, its detail map's descriptor as given") {
    SkinLook look;
    const gpu::SkinLook plain = to_gpu(look, 7u);
    GIANT_CHECK(plain.scatter == 0.012f && plain.strength == 1.0f && plain.lobe_mix == 0.15f);
    GIANT_CHECK(plain.lobe_roughness[0] == 0.75f && plain.lobe_roughness[1] == 1.3f);
    GIANT_CHECK(plain.transmission == 1.0f && plain.detail_normal == 7u && plain.detail_tiling == 16.0f);
    GIANT_CHECK(plain.detail_strength == 1.0f && plain.gloss == 1.0f);
    look.gloss = 0.85f;
    GIANT_CHECK(to_gpu(look, 7u).gloss == 0.85f);
    look.gloss = 2.0f;
    GIANT_CHECK(to_gpu(look, 7u).gloss == 1.0f);
    look.gloss = -1.0f;
    GIANT_CHECK(to_gpu(look, 7u).gloss == 0.0f);
    look.gloss = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(to_gpu(look, 7u).gloss == 1.0f);
    look.gloss = 1.0f;
    look.scatter = 500.0f; // (a giant's goes to 100)
    look.strength = -1.0f;
    look.lobe_roughness[0] = 0.0f;
    look.lobe_roughness[1] = 99.0f;
    look.lobe_mix = 2.0f;
    look.transmission = 3.0f;
    look.detail_tiling = 0.0f;
    look.detail_strength = -2.0f;
    const gpu::SkinLook kept = to_gpu(look, rhi::k_no_descriptor);
    GIANT_CHECK(kept.scatter == 100.0f && kept.strength == 0.0f && kept.lobe_mix == 1.0f);
    GIANT_CHECK(kept.lobe_roughness[0] == 0.1f && kept.lobe_roughness[1] == 4.0f);
    GIANT_CHECK(kept.transmission == 1.0f && kept.detail_tiling == 1.0f && kept.detail_normal == rhi::k_no_descriptor);
    GIANT_CHECK(kept.detail_strength == 0.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    look.scatter = nan;
    look.transmission = nan;
    look.detail_tiling = std::numeric_limits<float>::infinity();
    look.detail_strength = nan;
    const gpu::SkinLook fixed = to_gpu(look, 3u);
    GIANT_CHECK(fixed.scatter == 0.012f && fixed.transmission == 1.0f && fixed.detail_tiling == 16.0f);
    GIANT_CHECK(fixed.detail_strength == 1.0f);
    look.transmission = -0.5f;
    look.detail_tiling = 1000.0f;
    const gpu::SkinLook low = to_gpu(look, 3u);
    GIANT_CHECK(low.transmission == 0.0f && low.detail_tiling == 256.0f);
}

GIANT_TEST("subsurface: a skin look's transmission map for the GPU: its descriptor, none when nothing passes") {
    SkinLook look;
    GIANT_CHECK(to_gpu(look, 7u).transmission_map == rhi::k_no_descriptor);
    GIANT_CHECK(to_gpu(look, 7u, 8u, 9u).transmission_map == 9u);
    look.transmission = 0.0f;
    GIANT_CHECK(to_gpu(look, 7u, 8u, 9u).transmission_map == rhi::k_no_descriptor);
    look.transmission = std::numeric_limits<float>::quiet_NaN(); // (taken as 1, the default)
    GIANT_CHECK(to_gpu(look, 7u, 8u, 9u).transmission_map == 9u);
    look.transmission = -1.0f;
    GIANT_CHECK(to_gpu(look, 7u, 8u, 9u).transmission_map == rhi::k_no_descriptor);
}

GIANT_TEST("subsurface: a skin look's relief for the GPU: its map's descriptor, depth and levels in range") {
    SkinLook look;
    const gpu::SkinLook plain = to_gpu(look, 7u);
    GIANT_CHECK(plain.displacement == rhi::k_no_descriptor && plain.displacement_depth == 0.0f && plain.relief_levels == 5);
    look.displacement_depth = 0.002f;
    look.relief_levels = 3;
    const gpu::SkinLook mapped = to_gpu(look, 7u, 9u);
    GIANT_CHECK(mapped.displacement == 9u && mapped.displacement_depth == 0.002f && mapped.relief_levels == 3);
    look.displacement_depth = 5.0f;
    look.relief_levels = 40;
    const gpu::SkinLook high = to_gpu(look, 7u, 9u);
    GIANT_CHECK(high.displacement_depth == 1.0f && high.relief_levels == 6);
    look.displacement_depth = -1.0f;
    GIANT_CHECK(to_gpu(look, 7u, 9u).displacement_depth == 0.0f);
    look.displacement_depth = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(to_gpu(look, 7u, 9u).displacement_depth == 0.0f);
}

GIANT_TEST("hair cards: a look for the GPU keeps its values in range, the defaults for what is not a number") {
    HairCardLook look;
    const gpu::HairCardLook plain = to_gpu(look);
    GIANT_CHECK(plain.shine == 1.0f && plain.second_shine == 0.6f && plain.shift == 0.1f && plain.backlight == 0.4f);
    GIANT_CHECK(plain.root_darkness == 0.3f && plain.strands == 96.0f && plain.variation == 0.3f &&
                plain.depth_shade == 0.5f && plain.along_u == 0.0f && plain.flip == 0.0f);
    look.shine = 9.0f;
    look.second_shine = -1.0f;
    look.shift = 2.0f;
    look.backlight = 3.0f;
    look.root_darkness = -4.0f;
    look.strands = 0.0f;
    look.variation = 5.0f;
    look.depth_shade = 7.0f;
    look.along_u = true;
    look.flip = true;
    const gpu::HairCardLook kept = to_gpu(look);
    GIANT_CHECK(kept.shine == 4.0f && kept.second_shine == 0.0f && kept.shift == 0.5f && kept.backlight == 1.0f);
    GIANT_CHECK(kept.root_darkness == 0.0f && kept.strands == 1.0f && kept.variation == 1.0f && kept.depth_shade == 1.0f &&
                kept.along_u == 1.0f && kept.flip == 1.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    look.shine = nan;
    look.shift = std::numeric_limits<float>::infinity();
    look.strands = nan;
    look.backlight = nan;
    const gpu::HairCardLook fixed = to_gpu(look);
    GIANT_CHECK(fixed.shine == 1.0f && fixed.shift == 0.1f && fixed.strands == 96.0f && fixed.backlight == 0.4f);
}

GIANT_TEST("hair cards: Character Creator's maps, shifts, colours and dyes go to the GPU in range, a dye's range in "
           "order; none set is the look as before") {
    HairCardLook look;
    const gpu::HairCardLook plain = to_gpu(look);
    // (No maps, no recolouring: resolve.slang reads nothing more and shades as before.)
    GIANT_CHECK(plain.flow_map == rhi::k_no_descriptor && plain.root_map == rhi::k_no_descriptor &&
                plain.id_map == rhi::k_no_descriptor && plain.recolor == 0.0f && plain.id_shift_dark == 0.0f &&
                plain.id_shift_light == 0.0f && plain.dyes[0].strength == 0.0f && plain.dyes[1].strength == 0.0f);
    GIANT_CHECK(plain.dyes[1].more[0] == 0.0f && plain.dyes[0].more[0] == 0.0f);
    {
        HairCardLook shaded;
        shaded.painted = 3.0f;
        shaded.painted_color = {0.25f, -1.0f, 2.0f};
        const gpu::HairCardLook g = to_gpu(shaded);
        GIANT_CHECK(g.dyes[1].more[0] == 1.0f && g.dyes[0].more[0] == 0.25f && g.dyes[0].more[1] == 0.0f && g.dyes[0].more[2] == 1.0f);
        shaded.painted = std::numeric_limits<float>::quiet_NaN();
        shaded.painted_color.x = std::numeric_limits<float>::infinity();
        GIANT_CHECK(to_gpu(shaded).dyes[1].more[0] == 0.0f && to_gpu(shaded).dyes[0].more[0] == 0.0f);
        // (Where resolve.slang's hair_cards reads them.)
        static_assert(offsetof(gpu::HairCardLook, dyes) + offsetof(gpu::HairCardLook::Dye, more) == 132 &&
                      offsetof(gpu::HairCardLook, dyes) + sizeof(gpu::HairCardLook::Dye) + offsetof(gpu::HairCardLook::Dye, more) == 180);
    }
    const gpu::HairCardLook mapped = to_gpu(look, 3u, 4u, 5u);
    GIANT_CHECK(mapped.flow_map == 3u && mapped.root_map == 4u && mapped.id_map == 5u);
    look.id_shift_dark = -2.0f;
    look.id_shift_light = 0.25f;
    look.recolor = 3.0f;
    look.root_tip = std::numeric_limits<float>::quiet_NaN();
    look.root_color = {2.0f, -1.0f, 0.5f};
    look.tip_color = {std::numeric_limits<float>::infinity(), 0.25f, 0.5f};
    look.dyes[0].color = {0.5f, 0.25f, 0.125f};
    look.dyes[0].strength = 2.0f;
    look.dyes[0].from = 0.75f; // (out of order: sorted)
    look.dyes[0].peak = 0.25f;
    look.dyes[0].to = 0.5f;
    look.dyes[0].root_mask = -1.0f;
    look.dyes[0].root_mask_invert = 0.5f;
    look.dyes[1].from = std::numeric_limits<float>::quiet_NaN();
    const gpu::HairCardLook kept = to_gpu(look);
    GIANT_CHECK(kept.id_shift_dark == -0.5f && kept.id_shift_light == 0.25f && kept.recolor == 1.0f && kept.root_tip == 1.0f);
    GIANT_CHECK(kept.root_color[0] == 1.0f && kept.root_color[1] == 0.0f && kept.root_color[2] == 0.5f &&
                kept.tip_color[0] == HairCardLook{}.tip_color.x && kept.tip_color[1] == 0.25f);
    GIANT_CHECK(kept.dyes[0].color[1] == 0.25f && kept.dyes[0].strength == 1.0f && kept.dyes[0].from == 0.25f &&
                kept.dyes[0].peak == 0.5f && kept.dyes[0].to == 0.75f && kept.dyes[0].root_mask == 0.0f &&
                kept.dyes[0].root_mask_invert == 0.5f);
    GIANT_CHECK(kept.dyes[1].from == 0.1f && kept.dyes[1].peak == 0.2f && kept.dyes[1].to == 0.3f);
}

GIANT_TEST("eyes: an eye look for the GPU keeps its values in range, the defaults for what is not a number") {
    EyeLook look;
    const gpu::EyeLook plain = to_gpu(look);
    GIANT_CHECK(plain.iris_radius == 0.15f && plain.pupil_radius == 0.3f && plain.iris_depth == 0.35f);
    GIANT_CHECK(plain.limbal == 0.15f && plain.limbal_darkness == 0.7f && plain.painted == 0.0f);
    GIANT_CHECK(plain.iris_color[0] == 0.25f && plain.iris_color[2] == 0.55f);
    GIANT_CHECK(plain.cornea_roughness == 0.06f && plain.bulge == 0.3f && plain.shade == 0.5f);
    GIANT_CHECK(plain.shade_color[0] == 0.0f && plain.white_brightness == 1.0f && plain.iris_brightness == 1.0f);
    {
        EyeLook bright;
        bright.white_brightness = 5.0f;
        bright.iris_brightness = -1.0f;
        bright.shade_color = {2.0f, 0.5f, std::numeric_limits<float>::quiet_NaN()};
        const gpu::EyeLook b = to_gpu(bright);
        GIANT_CHECK(b.white_brightness == 2.0f && b.iris_brightness == 0.0f);
        GIANT_CHECK(b.shade_color[0] == 1.0f && b.shade_color[1] == 0.5f && b.shade_color[2] == 0.0f);
        GIANT_CHECK(b.shade_to == 0.0f && b.shade_from == 0.0f); // (the old shade)
        bright.shade_to = 0.001f;
        bright.shade_from = 0.5f;
        GIANT_CHECK(to_gpu(bright).shade_to == 0.02f && to_gpu(bright).shade_from == 0.02f);
    }
    {
        // The tear line: none by default, in range.
        GIANT_CHECK(plain.tear_line == 0.0f && plain.tear_width == 0.02f);
        EyeLook tears;
        tears.tear_line = 7.0f;
        tears.tear_width = 0.0f;
        GIANT_CHECK(to_gpu(tears).tear_line == 1.0f && to_gpu(tears).tear_width == 0.002f);
        tears.tear_line = std::numeric_limits<float>::quiet_NaN();
        tears.tear_width = std::numeric_limits<float>::infinity();
        GIANT_CHECK(to_gpu(tears).tear_line == 0.0f && to_gpu(tears).tear_width == 0.02f);
    }
    {
        // The upper lid's shade: none by default; its colour and reach in range, its angle a
        // unit direction in the uvs (0 degrees +v, 90 +u).
        GIANT_CHECK(plain.lid_shade == 0.0f && plain.lid_up[0] == 0.0f && plain.lid_up[1] == 1.0f);
        EyeLook lid;
        lid.lid_shade = 3.0f;
        lid.lid_color = {-1.0f, 0.25f, std::numeric_limits<float>::quiet_NaN()};
        lid.lid_from = 0.6f;
        lid.lid_to = 0.4f;
        lid.lid_angle = 90.0f;
        const gpu::EyeLook l = to_gpu(lid);
        GIANT_CHECK(l.lid_shade == 1.0f && l.lid_color[0] == 0.0f && l.lid_color[1] == 0.25f && l.lid_color[2] == 0.5f);
        GIANT_CHECK(l.lid_to == 0.4f && std::abs(l.lid_from - 0.38f) < 1e-6f); // (fading in over 0.02 at least)
        GIANT_CHECK(std::abs(l.lid_up[0] - 1.0f) < 1e-6f && std::abs(l.lid_up[1]) < 1e-6f);
        lid.lid_angle = 270.0f; // (-90: toward -u)
        GIANT_CHECK(std::abs(to_gpu(lid).lid_up[0] + 1.0f) < 1e-6f && std::abs(to_gpu(lid).lid_up[1]) < 1e-6f);
        lid.lid_angle = std::numeric_limits<float>::infinity();
        GIANT_CHECK(to_gpu(lid).lid_up[1] == 1.0f);
        lid.lid_to = 0.0f; // (below the centre is allowed)
        GIANT_CHECK(to_gpu(lid).lid_to == 0.0f && to_gpu(lid).lid_from == -0.02f);
        lid.lid_to = -5.0f;
        GIANT_CHECK(to_gpu(lid).lid_to == -0.98f && to_gpu(lid).lid_from == -1.0f);
    }
    {
        // The darkening's reach: none (the ring) by default; in range, its start before its end.
        GIANT_CHECK(plain.limbal_from == 0.0f && plain.limbal_to == 0.0f);
        EyeLook reach;
        reach.limbal_from = 0.5f;
        reach.limbal_to = 1.8f;
        GIANT_CHECK(to_gpu(reach).limbal_from == 0.5f && to_gpu(reach).limbal_to == 1.8f);
        reach.limbal_from = 3.0f;
        reach.limbal_to = 9.0f;
        GIANT_CHECK(to_gpu(reach).limbal_to == 4.0f && to_gpu(reach).limbal_from == 3.0f);
        reach.limbal_from = 2.0f;
        reach.limbal_to = 1.0f;
        GIANT_CHECK(to_gpu(reach).limbal_to == 1.0f && std::abs(to_gpu(reach).limbal_from - 0.98f) < 1e-6f);
        reach.limbal_to = 0.0f; // (the ring: no start)
        GIANT_CHECK(to_gpu(reach).limbal_to == 0.0f && to_gpu(reach).limbal_from == 0.0f);
        reach.limbal_to = std::numeric_limits<float>::quiet_NaN();
        GIANT_CHECK(to_gpu(reach).limbal_to == 0.0f);
    }
    {
        // A painted iris's soft edge: none by default; in range, its start before its end; its white
        // 10 bits a channel (out of range or NaN: the default's).
        GIANT_CHECK(to_gpu(EyeLook{}).white_from == 0.0f && to_gpu(EyeLook{}).white_to == 0.0f);
        EyeLook soft;
        soft.white_from = 0.6f;
        soft.white_to = 0.87f;
        soft.white_color = {1.0f, 0.5f, 0.0f};
        const gpu::EyeLook g = to_gpu(soft);
        GIANT_CHECK(g.white_from == 0.6f && g.white_to == 0.87f);
        GIANT_CHECK((g.white_color & 1023u) == 1023u && ((g.white_color >> 10) & 1023u) == 512u && (g.white_color >> 20) == 0u);
        soft.white_from = 2.0f;
        soft.white_to = 1.0f;
        GIANT_CHECK(to_gpu(soft).white_to == 1.0f && std::abs(to_gpu(soft).white_from - 0.98f) < 1e-6f);
        soft.white_to = 9.0f;
        GIANT_CHECK(to_gpu(soft).white_to == 4.0f);
        soft.white_to = std::numeric_limits<float>::quiet_NaN();
        GIANT_CHECK(to_gpu(soft).white_to == 0.0f && to_gpu(soft).white_from == 0.0f);
        soft.white_color = {std::numeric_limits<float>::quiet_NaN(), 7.0f, -1.0f};
        const u32 c = to_gpu(soft).white_color;
        GIANT_CHECK((c & 1023u) == static_cast<u32>(std::lround(0.85f * 1023.0f)) && ((c >> 10) & 1023u) == 1023u && (c >> 20) == 0u);
    }
    look.iris_radius = 9.0f;
    look.pupil_radius = 2.0f;
    look.iris_depth = -1.0f;
    EyeLook deep;
    deep.iris_depth = 3.0f;
    GIANT_CHECK(to_gpu(deep).iris_depth == 0.45f);
    look.limbal = 3.0f;
    look.limbal_darkness = 7.0f;
    look.iris_color = {-1.0f, 0.5f, 4.0f};
    look.painted = true;
    look.cornea_roughness = 0.0f;
    look.bulge = 5.0f;
    look.shade = -2.0f;
    const gpu::EyeLook kept = to_gpu(look);
    GIANT_CHECK(kept.iris_radius == 0.5f && kept.pupil_radius == 0.95f && kept.iris_depth == 0.0f);
    GIANT_CHECK(kept.limbal == 0.5f && kept.limbal_darkness == 1.0f && kept.painted == 1.0f);
    GIANT_CHECK(kept.iris_color[0] == 0.0f && kept.iris_color[1] == 0.5f && kept.iris_color[2] == 1.0f);
    GIANT_CHECK(kept.cornea_roughness == 0.045f && kept.bulge == 1.0f && kept.shade == 0.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    look.iris_radius = nan;
    look.iris_depth = std::numeric_limits<float>::infinity();
    look.iris_color.y = nan;
    look.cornea_roughness = nan;
    const gpu::EyeLook fixed = to_gpu(look);
    GIANT_CHECK(fixed.iris_radius == 0.15f && fixed.iris_depth == 0.35f && fixed.iris_color[1] == 0.4f &&
                fixed.cornea_roughness == 0.06f);
}

GIANT_TEST("subsurface: a skin glow for the GPU: colour times strength, shares in range, places camera-relative") {
    SkinGlow g;
    GIANT_CHECK(!skin_glow_shows(g)); // (strength 0 by default: not sent)
    g.strength = 4.0f;
    g.color = {1.0f, 0.5f, 0.25f};
    g.rim = 2.0f;
    g.lines = 99.0f;
    g.band_width = 0.0f;
    g.feet = {1000.0, 5.0, -2000.0};
    g.core_at = {1000.0, 6.0, -2000.0};
    g.core_radius = 0.2f;
    g.core = 3.0f;
    g.flow = 1234.5f;
    GIANT_CHECK(skin_glow_shows(g));
    const gpu::SkinGlow out = to_gpu(g, DVec3{999.0, 0.0, -2000.0});
    GIANT_CHECK(out.color_strength[0] == 4.0f && out.color_strength[1] == 2.0f && out.color_strength[2] == 1.0f);
    GIANT_CHECK(out.rim == 2.0f && out.lines == 16.0f && out.band_width == 0.005f);
    GIANT_CHECK(out.feet[0] == 1.0f && out.feet[1] == 5.0f && out.feet[2] == 0.0f && out.core_at[1] == 6.0f);
    GIANT_CHECK(out.core == 3.0f && out.core_radius == 0.2f && std::fabs(out.flow - 234.5f) < 1e-3f);
    // Nothing that is not a number gets through; a place that is not one is no glow.
    g.rim = std::nanf("");
    g.core_radius = 0.0f;
    const gpu::SkinGlow plain = to_gpu(g, DVec3{});
    GIANT_CHECK(plain.rim == SkinGlow{}.rim && plain.core == 0.0f);
    g.feet.x = std::numeric_limits<double>::infinity();
    GIANT_CHECK(!skin_glow_shows(g) && to_gpu(g, DVec3{}).color_strength[0] == 0.0f);
    g.feet.x = 0.0;
    g.color = {0.0f, 0.0f, 0.0f};
    GIANT_CHECK(!skin_glow_shows(g)); // (black gives off nothing)
}
