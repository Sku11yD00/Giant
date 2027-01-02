#include "giant/render/renderer.h"

#include "giant/core/assert.h"
#include "giant/core/free_later.h"
#include "giant/core/log.h"
#include "giant/geometry/assembly.h"
#include "giant/geometry/mesh.h"
#include "cells.h"
#include "decals.h"
#include "occluders.h"
#include "light_occlusion.h"
#include "lights.h"
#include "ltc.h"
#include "mirror.h"
#include "local_shadows.h"
#include "voxel_bodies.h"
#include "voxel_ground.h"
#include "voxel_lamps.h"
#include "glow_lights.h"
#include "foam_pictures.h"
#include "sea_ice.h"
#include "water.h"
#include "aurora_map.h"
#include "bolt_shape.h"
#include "brdf.h"
#include "exposure.h"
#include "instance_store.h"
#include "terrain_paint.h"
#include "hair.h"
#include "particles.h"
#include "pipeline_list.h"
#include "water_sim.h"
#include "foliage.h"
#include "gpu_layout.h"
#include "eclipse.h"
#include "season_color.h"
#include "render_shaders.h"
#include "shadow_pages.h"
#include "skin_lod.h"
#include "sky_zones.h"
#include "smaa.h"
#include "frost_map.h"
#include "streaming.h"
#include "relief.h"
#include "screen_box.h"
#include "subsurface.h"
#include "voxel_light.h"
#include "voxel_scene.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <span>
#include <utility>

namespace giant::render::assets {
std::span<const std::uint8_t> cirrus_wispy();
std::span<const std::uint8_t> cirrus_streaky();
std::span<const std::uint8_t> cirrus_round();
std::span<const std::uint8_t> wear_snow();
std::span<const std::uint8_t> wear_streaks();
std::span<const std::uint8_t> wear_algae();
} // namespace giant::render::assets

namespace giant::render {

namespace {

// Capacities of the GPU culling lists. Past them geometry is dropped (and
// RenderStats::overflow says so); streaming (N1 part 4) revisits them.
constexpr float k_night_most = 0.85f;          // night vision: the most of a colour lost (a night sky's blue stays)

// HDR output's paper white and peak, nits (RenderSettings::hdr_*): the
// peak the setting's, else the screen's, else 1000; never under the paper.
struct DisplayRange {
    float paper = 200.0f;
    float peak = 1000.0f;
};

DisplayRange display_range_of(const RenderSettings& settings, float screen_peak) {
    DisplayRange r;
    if (std::isfinite(settings.hdr_paper_white_nits)) r.paper = std::clamp(settings.hdr_paper_white_nits, 80.0f, 1000.0f);
    if (std::isfinite(settings.hdr_peak_nits) && settings.hdr_peak_nits > 0.0f) {
        r.peak = std::clamp(settings.hdr_peak_nits, 400.0f, 10000.0f);
    } else if (std::isfinite(screen_peak) && screen_peak > 0.0f) {
        r.peak = std::clamp(screen_peak, 100.0f, 10000.0f);
    }
    r.peak = std::max(r.peak, r.paper);
    return r;
}

// giant/display.slang's hdr10_encode on the CPU (clear colours): linear
// Rec.709, 1 the paper white, to the PQ signal of BT.2020.
Vec3 hdr10_encode(const Vec3& c, float paper_nits) {
    const auto pq = [](float nits) {
        const float y = std::pow(std::clamp(nits / 10000.0f, 0.0f, 1.0f), 0.1593017578125f);
        return std::pow((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f);
    };
    const Vec3 l{std::max(c.x, 0.0f), std::max(c.y, 0.0f), std::max(c.z, 0.0f)};
    return {pq((0.6274040f * l.x + 0.3292820f * l.y + 0.0433136f * l.z) * paper_nits),
            pq((0.0690970f * l.x + 0.9195400f * l.y + 0.0113612f * l.z) * paper_nits),
            pq((0.0163916f * l.x + 0.0880132f * l.y + 0.8955950f * l.z) * paper_nits)};
}

// Night vision's amount (common.slang night_seen): by the night_vision
// setting and how dim the light from above is (full moonlight's 0.06
// against a low sun's 0.4 and more; and the sky's light as dim as a
// night's: an overcast day's 0.1 and more is day). Under strong northern
// lights less: their green shows on the land, as in photographs of it.
float night_vision_amount(const RenderSettings& settings, const Lighting& light) {
    const float amount = std::isfinite(settings.night_vision) ? std::clamp(settings.night_vision, 0.0f, 1.0f) : 0.0f;
    const Vec3 above = light.sun_light;
    const float above_lum = 0.2126f * above.x + 0.7152f * above.y + 0.0722f * above.z;
    const float dark = std::isfinite(above_lum) ? 1.0f - std::clamp((above_lum - 0.08f) / (0.4f - 0.08f), 0.0f, 1.0f) : 0.0f;
    const Vec3 sky = light.sky_light;
    const float sky_lum = 0.2126f * sky.x + 0.7152f * sky.y + 0.0722f * sky.z;
    const float dim_sky = std::isfinite(sky_lum) ? 1.0f - std::clamp((sky_lum - 0.03f) / (0.1f - 0.03f), 0.0f, 1.0f) : 0.0f;
    const float aurora = std::isfinite(light.aurora) ? std::clamp(light.aurora, 0.0f, 1.0f) : 0.0f;
    return amount * (1.0f - 0.7f * aurora) * k_night_most * dark * dark * (3.0f - 2.0f * dark) * dim_sky * dim_sky * (3.0f - 2.0f * dim_sky);
}
constexpr u32 k_most_queue = 1u << 23;        // (instance, node) items per tree level, at most (64 MiB a queue)
constexpr u32 k_most_visible = 1u << 22;      // clusters drawn per frame, at most
static_assert(k_most_visible <= k_relief_most_entries); // (skin relief's patches name visible-list entries in 22 bits)
constexpr u32 k_occluded_capacity = 1u << 18; // clusters retested in the second pass
// The instances live in the InstanceStore, uploaded in chunks
// (k_max_instances: renderer.h).
constexpr u32 k_vertices_per_cluster = geometry::k_cluster_max_triangles * 3;
// Per frame (64 MiB): the default's index, k_max_materials, still fits gpu::k_material_index_mask.
constexpr u32 k_max_materials = gpu::k_material_index_mask;
constexpr u32 k_max_mesh_groups = 65535; // per dimension of a mesh dispatch
// Mesh groups in one dispatch: whole rows of 65535 under the 2^22 total.
constexpr u32 k_max_cpu_clusters = 64u * k_max_mesh_groups;

template <typename T>
std::span<const u8> bytes_of(const std::vector<T>& v) {
    return {reinterpret_cast<const u8*>(v.data()), v.size() * sizeof(T)};
}

template <typename T>
std::span<const u8> bytes_of_one(const T& v) {
    return {reinterpret_cast<const u8*>(&v), sizeof(T)};
}

void set4(float* out, const Vec3& v, float w) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
    out[3] = w;
}

u32 groups_of(u32 items, u32 per_group) { return (items + per_group - 1) / per_group; }

// `descriptor(id, srgb)`: the read descriptor of a live texture in that
// colour space, else rhi::k_no_descriptor.
template <class Descriptor>
gpu::Material to_gpu(const Material& m, Descriptor&& descriptor, usize skin_looks, usize eye_looks,
                     usize hair_card_looks, bool glass_on = false) {
    gpu::Material out{};
    set4(out.base_roughness, m.base_color, m.roughness);
    set4(out.emissive_metallic, m.emissive, m.metallic);
    out.textures[0] = descriptor(m.base_color_texture, true);
    out.textures[1] = descriptor(m.normal_texture, false);
    out.textures[2] = descriptor(m.roughness_metal_texture, false);
    out.textures[3] = descriptor(m.occlusion_texture, false);
    out.flags = (m.terrain ? gpu::k_material_terrain : 0u) | (m.two_sided ? gpu::k_material_two_sided : 0u) |
                (m.terrain || m.ground ? gpu::k_material_ground : 0u);
    out.translucency = std::isfinite(m.translucency) ? std::clamp(m.translucency, 0.0f, 1.0f) : 0.0f;
    if (m.terrain) {
        // The layers map their own textures by world position.
        for (u32& t : out.textures) t = rhi::k_no_descriptor;
    }
    // Cut out only with a base colour texture to cut by (solid without; the
    // editor gives one still loading a clear texel).
    const float cutoff = std::isfinite(m.alpha_cutoff) ? std::clamp(m.alpha_cutoff, 0.0f, 1.0f) : 0.0f;
    if (cutoff > 0.0f && out.textures[0] != rhi::k_no_descriptor) {
        out.flags |= gpu::k_material_cut_out;
        out.alpha_cutoff = cutoff;
    }
    out.canopy = std::isfinite(m.canopy) ? std::clamp(m.canopy, 0.0f, 1.0f) : 0.0f;
    if (!m.casts_shadow && !m.terrain) out.flags |= gpu::k_material_no_shadow;
    if (m.soft_reflections) out.flags |= gpu::k_material_soft_reflections;
    // (Glass's metallic is its coating, ps_glass's: drawn solid, glass off or a debug view, it is no metal.)
    if (m.glass && !glass_on && !m.terrain) out.emissive_metallic[3] = 0.0f;
    if (m.glass && glass_on && !m.terrain) {
        // Glass: from both sides, never cut out, and nothing else; how far it bends what is behind it in translucency's place.
        out.flags = gpu::k_material_glass | gpu::k_material_two_sided;
        out.alpha_cutoff = 0.0f;
        out.canopy = 0.0f;
        out.translucency = std::isfinite(m.refraction) ? std::clamp(m.refraction, 0.0f, 1.0f) : 0.0f;
        return out;
    }
    if (m.eye_look < std::min<usize>(eye_looks, k_max_eye_looks) && !m.terrain) {
        out.flags |= gpu::k_material_eye | ((m.eye_look + 1) << gpu::k_material_look_shift);
    } else if (m.skin_look < std::min<usize>(skin_looks, k_max_skin_looks) && !m.terrain) {
        out.flags |= gpu::k_material_skin | ((m.skin_look + 1) << gpu::k_material_look_shift) |
                     (m.skin_sized ? gpu::k_material_skin_sized : 0u);
    } else if (m.hair_card_look < std::min<usize>(hair_card_looks, k_max_hair_card_looks) && !m.terrain) {
        out.flags |= gpu::k_material_hair_cards | ((m.hair_card_look + 1) << gpu::k_material_look_shift);
    }
    const u32 own_look = gpu::k_material_skin | gpu::k_material_eye | gpu::k_material_hair_cards | gpu::k_material_ground;
    if ((out.flags & own_look) == 0u) {
        const SeasonTurn turn = turns_as(m);
        out.flags |= turn == SeasonTurn::leaves ? gpu::k_material_season_leaves : turn == SeasonTurn::grass ? gpu::k_material_season_grass : 0u;
    }
    return out;
}

float finite_in(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

// How far the two larger sizes of a layer's images are turned about y, radians (37 and 71
// degrees: neither along the small grid's rows nor each other's).
constexpr double k_terrain_far_turns[2] = {0.6457718232379019, 1.239183768915974};

// A layer for the GPU, its uvs continued from where the camera is.
template <class Descriptor>
gpu::TerrainLayer to_gpu(const TerrainLayer& l, const DVec3& camera, Descriptor&& descriptor) {
    gpu::TerrainLayer out{};
    const Vec3 c{finite_in(l.base_color.x, 0.0f, 1.0f, 0.5f), finite_in(l.base_color.y, 0.0f, 1.0f, 0.5f),
                 finite_in(l.base_color.z, 0.0f, 1.0f, 0.5f)};
    set4(out.color_rough, c, finite_in(l.roughness, 0.0f, 1.0f, 0.9f));
    out.textures[0] = descriptor(l.base_color_texture, true);
    out.textures[1] = descriptor(l.normal_texture, false);
    out.textures[2] = descriptor(l.roughness_metal_texture, false);
    out.textures[3] = (l.occlusion_packed && out.textures[2] != rhi::k_no_descriptor ? 1u : 0u) | (l.patches ? 2u : 0u) | (l.mud_painted ? 4u : 0u) |
                      (static_cast<u32>(std::lround(finite_in(l.mud, 0.0f, 1.0f, 0.0f) * 255.0f)) << 8); // flags, mud
    out.tiling = finite_in(l.tiling, 0.05f, 1000.0f, 4.0f);
    // A band's edge at the end of the range is open (level ground and
    // sheer faces covered whole, not half by the soft edge's middle).
    out.min_slope = finite_in(l.min_slope, 0.0f, 90.0f, 0.0f);
    out.max_slope = finite_in(l.max_slope, 0.0f, 90.0f, 90.0f);
    if (out.min_slope <= 0.0f) out.min_slope = -1.0e3f;
    if (out.max_slope >= 90.0f) out.max_slope = 1.0e3f;
    out.slope_blend = finite_in(l.slope_blend, 0.0f, 90.0f, 5.0f);
    out.min_height = finite_in(l.min_height, -2.0e4f, 2.0e4f, -1.0e4f);
    out.max_height = finite_in(l.max_height, -2.0e4f, 2.0e4f, 1.0e4f);
    out.height_blend = finite_in(l.height_blend, 0.0f, 1.0e4f, 10.0f);
    const double tiling = out.tiling;
    const auto frac = [tiling](double v) {
        const double t = v / tiling;
        return static_cast<float>(t - std::floor(t));
    };
    out.uv_offset[0] = frac(camera.x);
    out.uv_offset[1] = frac(camera.y);
    out.uv_offset[2] = frac(camera.z);
    // Under 1.5 times is off (two sizes that near would only double the detail in a thin ring),
    // and a step is 2 times at least (each size has faded out before the one after fades in).
    out.far_tiling = finite_in(l.far_tiling, 1.0f, 16.0f, 5.0f);
    out.far_tiling = out.far_tiling < 1.5f ? 1.0f : std::max(out.far_tiling, 2.0f);
    out.uv_offset[3] = finite_in(l.far_from, 0.0f, 1.0e5f, 0.0f);
    double size = tiling;
    for (usize i = 0; i < 2; ++i) {
        size *= out.far_tiling;
        const auto frac_far = [size](double v) {
            const double t = v / size;
            return static_cast<float>(t - std::floor(t));
        };
        out.uv_offset_far[i][0] = frac_far(camera.x);
        out.uv_offset_far[i][1] = frac_far(camera.y);
        out.uv_offset_far[i][2] = frac_far(camera.z);
        const double turn = k_terrain_far_turns[i];
        const double turn_c = std::cos(turn), turn_s = std::sin(turn);
        out.top_far[i][0] = frac_far(turn_c * camera.x - turn_s * camera.z);
        out.top_far[i][1] = frac_far(turn_s * camera.x + turn_c * camera.z);
        out.top_far[i][2] = static_cast<float>(turn_c);
        out.top_far[i][3] = static_cast<float>(turn_s);
    }
    // The height image (as bits in the two floats the larger sizes' offsets leave free).
    const u32 height = descriptor(l.height_read ? l.height_texture : k_no_texture, false);
    const float low = finite_in(l.height_low, 0.0f, 1.0f, 0.0f);
    const float high = finite_in(l.height_high, 0.0f, 1.0f, 1.0f);
    const u32 between = static_cast<u32>(std::lround(low * 65535.0f)) | (static_cast<u32>(std::lround(high * 65535.0f)) << 16);
    std::memcpy(&out.uv_offset_far[0][3], &height, sizeof(u32));
    std::memcpy(&out.uv_offset_far[1][3], &between, sizeof(u32));
    return out;
}

constexpr u32 k_texture_slot_bits = 20;
constexpr u32 k_texture_slot_mask = (1u << k_texture_slot_bits) - 1;
constexpr u32 k_texture_generations = 4095; // generations 1 to 4094: ~0u stays k_no_texture
// Texture streaming's feedback: the first materials of a frame asked (the
// rest count as wanting their finest levels), and frames per window.
constexpr u32 k_feedback_materials = 1u << 16;
constexpr u64 k_feedback_window = 32;
// note_wanted's q for "the finest level" (past any texture's size).
constexpr u32 k_sharpest = 31;
constexpr u32 k_terrain_height_sharpness = 10; // a ground layer's height image: 2^10 texels a side
constexpr u32 k_skin_masks_sharpness = 10;     // skin's masks (where pores show, where light spreads): broad areas, the same
constexpr u32 k_skin_through_sharpness = 10;   // skin's transmission map: 2^10 texels a side at most

bool is_srgb(rhi::Format f) {
    return f == rhi::Format::rgba8_srgb || f == rhi::Format::bc1_srgb || f == rhi::Format::bc7_srgb;
}

void set_bounds(float* out, const Vec3& center, float radius) { set4(out, center, radius); }

float wind_value(float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 4.0f) : 0.0f; }

// Leaves fallen, by steps of a 64th: shadow pages kept are drawn again at each (a season of them, not every frame).
float fallen_of(const FrameInput& f) { return std::round(finite_in(f.season_fallen, 0.0f, 1.0f, 0.0f) * 64.0f) / 64.0f; }

// RenderSettings::grow_pixels as used: 0 to 2, 0 if it is no number.
float grow_of(const RenderSettings& s) { return std::isfinite(s.grow_pixels) ? std::clamp(s.grow_pixels, 0.0f, 2.0f) : 0.0f; }

// RenderSettings::air_dust as used: 0 to 0.01, 0 if it is no number.
float air_dust_of(const RenderSettings& s) { return std::isfinite(s.air_dust) ? std::clamp(s.air_dust, 0.0f, 0.01f) : 0.0f; }

// Whether the weather's haze is thick enough to see in a room (its glow a few metres deep against
// walls some stops darker), and is kept out of closed ones (air_shelter.slang).
bool haze_sheltered(const FrameInput& frame) {
    const auto thick = [](float density) { return std::isfinite(density) && density > 1e-4f; };
    if (!frame.sky.on || !frame.settings.weather_cover || !frame.settings.voxel_world || !frame.settings.air_light) return false;
    // (Of a weather zone too: the camera may stand by the rim of one, in a room or looking into it.)
    bool haze = thick(frame.sky.fog_density) || (frame.sky.zone_count > 0 && thick(frame.sky.outside.fog_density));
    for (u32 i = 0; i < std::min(frame.sky.zone_count, k_max_sky_zones); ++i) haze = haze || thick(frame.sky.zones[i].here.fog_density);
    return haze;
}

// RenderSettings::supersampling as used: 1 to 2, 1 if it is no number.
float supersampling_of(const RenderSettings& s) {
    return std::isfinite(s.supersampling) ? std::clamp(s.supersampling, 1.0f, 2.0f) : 1.0f;
}

// The LOD error allowed, in the target's pixels (and a shadow's texels); 1 if it is no number.
float lod_error_of(const RenderSettings& s);
// Pixels a laid instance's depth is raised by (SceneInstance::laid): the ground's far triangles
// are within the detail's error of the true ground, and a far ground tile made from fewer samples
// within less than a pixel more. No more than that: what stands on a road loses as much of its
// foot to it.
float laid_pixels(const RenderSettings& s, float super_scale) { return (lod_error_of(s) + 1.0f) * super_scale; }
float lod_error_of(const RenderSettings& s) {
    return std::isfinite(s.lod_error_pixels) ? std::clamp(s.lod_error_pixels, 0.01f, 1000.0f) : 1.0f;
}

gpu::MaterialWind wind_of(const Material& m) { return {wind_value(m.sway), wind_value(m.flutter)}; }

// Material::flags of what shades by its own look: no grime.
constexpr u32 k_grime_own_look = gpu::k_material_terrain | gpu::k_material_skin | gpu::k_material_eye |
                                 gpu::k_material_hair_cards | gpu::k_material_glass;

// Glass's wear as gpu::MaterialGrime::glass_wear keeps it: 8 bits each, smudges lowest.
u32 glass_wear_bits(const Material& m) {
    const auto byte = [](float v) { return std::isfinite(v) ? static_cast<u32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f) : 0u; };
    return byte(m.glass_smudges) | byte(m.glass_prints) << 8u | byte(m.glass_dust) << 16u | byte(m.glass_spots) << 24u;
}

// A road's section (gpu::MaterialRoad), cleaned; all 0 for what is none.
gpu::MaterialRoad road_of(const Material& m) {
    const auto within = [](float v, float lo, float hi, float bad) { return std::isfinite(v) ? std::clamp(v, lo, hi) : bad; };
    gpu::MaterialRoad r{};
    r.dry = within(m.road_dry_shift, -1.0f, 1.0f, 0.0f);
    r.repeat = within(m.road_repeat, 0.0f, 1000.0f, 0.0f);
    if (r.repeat <= 0.0f) {
        r.repeat = 0.0f;
        return r;
    }
    r.puddles = within(m.road_puddles, 0.0f, 2.0f, 1.0f);
    r.tracks = within(m.road_tracks, 0.0f, 1.0f, 1.0f);
    if (const Material::RoadImage& i = m.road_image; i.strip) {
        r.image = gpu::k_road_strip | (i.half ? gpu::k_road_half : 0u) | (i.turned ? gpu::k_road_turned : 0u);
        r.length = within(i.length, 0.1f, 1000.0f, 4.0f);
        const auto two = [&](float lo, float hi) {
            const auto part = [&](float v) { return static_cast<u32>(within(v, 0.0f, 1.0f, 0.0f) * 65535.0f + 0.5f); };
            return part(lo) | part(hi) << 16u;
        };
        r.span = two(i.from, i.to);
        r.plain = two(i.plain_from, i.plain_to);
        const float c[3] = {i.plain_color.x, i.plain_color.y, i.plain_color.z};
        for (usize k = 0; k < 3; ++k) r.plain_color[k] = within(c[k], 0.0f, 1.0f, 0.0f);
    }
    return r;
}

// What a material lays over its colour (gpu::MaterialGrime): none on what shades by its own look
// (the ground, skin, an eye, hair cards), nor anything not a number; glass its own wear alone.
// (`flags`: its gpu::Material's, which say what it is drawn as this frame.)
gpu::MaterialGrime grime_of(const Material& m, u32 flags) {
    gpu::MaterialGrime g{};
    if ((flags & gpu::k_material_glass) != 0u) { // (drawn as glass: its own wear alone)
        g.glass_wear = glass_wear_bits(m);
        return g;
    }
    if ((flags & k_grime_own_look) != 0u) return g;
    g.copy_tone = std::isfinite(m.copy_tone) ? std::clamp(m.copy_tone, 0.0f, 1.0f) : 0.0f;
    g.noise = std::isfinite(m.grime_noise) ? std::clamp(m.grime_noise, 0.0f, 1.0f) : 0.0f;
    // A whole number of cells across the wrap, so the world's wrapped place shows no seam.
    const float size = std::isfinite(m.grime_noise_size) ? std::clamp(m.grime_noise_size, 0.25f, 64.0f) : 3.0f;
    g.noise_period = std::max(1u, static_cast<u32>(std::lround(gpu::k_grime_wrap / size)));
    g.noise_frequency = static_cast<float>(g.noise_period / gpu::k_grime_wrap);
    g.ground = std::isfinite(m.grime_ground) ? std::clamp(m.grime_ground, 0.0f, 1.0f) : 0.0f;
    g.ground_height = std::isfinite(m.grime_ground_height) ? std::clamp(m.grime_ground_height, 0.05f, 10.0f) : 0.6f;
    const auto byte = [](float v) { return static_cast<u32>(std::lround((std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f) * 255.0f)); };
    g.wear = byte(m.grime_streaks) | byte(m.grime_algae) << 8u | byte(m.grime_abandoned) << 16u;
    return g;
}

// A material's glow map and light-through tint (gpu::MaterialGlow): none on the ground, and glass its glow map alone.
template <class Descriptor>
gpu::MaterialGlow glow_of(const Material& m, u32 flags, Descriptor&& descriptor) {
    gpu::MaterialGlow g{{0.0f, 0.0f, 0.0f}, 0u, rhi::k_no_descriptor, rhi::k_no_descriptor, 0u, 0u};
    if ((flags & gpu::k_material_terrain) != 0u) return g;
    g.emissive_map = descriptor(m.emissive_texture, true);
    g.emissive_dark = m.emissive_mapped && g.emissive_map == rhi::k_no_descriptor ? 1u : 0u;
    if (m.through_tinted && (flags & gpu::k_material_glass) == 0u) {
        g.through_tinted = 1u;
        const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 4.0f) : 1.0f; };
        g.through_color[0] = unit(m.through_color.x);
        g.through_color[1] = unit(m.through_color.y);
        g.through_color[2] = unit(m.through_color.z);
        g.through_map = descriptor(m.through_texture, true);
    }
    return g;
}

// How far the ground creeps up it, as Material::flags keep it (gpu::k_material_seam_shift).
u32 seam_bits(const Material& m, u32 flags) {
    if ((flags & k_grime_own_look) != 0u || !std::isfinite(m.grime_seam) || !(m.grime_seam > 0.0f)) return 0;
    const float share = std::min(m.grime_seam / gpu::k_seam_most, 1.0f) * 255.0f;
    return std::max(1u, static_cast<u32>(share + 0.5f)) << gpu::k_material_seam_shift;
}

// How far an instance can sway past its bounds this frame (common.slang's
// wind_reach with swayer_of): 0 for still ones and past wind_distance.
float wind_reach(const FrameInput& frame, const Instance& in, float top) {
    const float distance = frame.settings.wind_distance;
    if (!(distance > 0.0f) || !std::isfinite(distance) || top == 0.0f) return 0.0f;
    // (Most are past the distance: told before the material is looked at.)
    const DVec3 rel = in.position - frame.view.position;
    const double away2 = rel.x * rel.x + rel.y * rel.y + rel.z * rel.z;
    if (!(away2 < static_cast<double>(distance) * static_cast<double>(distance))) return 0.0f; // still out there
    static const Material k_default{};
    const Material& m = in.material < frame.materials.size() && in.material < k_max_materials
                            ? frame.materials[in.material]
                            : k_default;
    const gpu::MaterialWind w = wind_of(m);
    if (!(w.sway > 0.0f || w.flutter > 0.0f)) return 0.0f;
    const float away = static_cast<float>(std::sqrt(away2));
    const float fade = std::clamp((distance - away) / (distance / 3.0f), 0.0f, 1.0f);
    const float scale = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
    WindState wind = frame.wind;
    wind.velocity.y = 0.0f;
    wind.gustiness = std::isfinite(wind.gustiness) ? std::clamp(wind.gustiness, 0.0f, 1.0f) : 0.0f;
    return max_sway_offset(wind, std::fabs(top) * scale, w.sway, w.flutter) * fade; // (under 0: it hangs that deep)
}

} // namespace

// This frame's uploads, shared by the passes.
// The sky's fixed textures (sky_common.slang has the same sizes).
constexpr u32 k_sky_view_width = 192;
constexpr u32 k_sky_view_height = 108;
constexpr u32 k_multi_size = 32;  // sky_common.slang's k_multi_size
constexpr u32 k_aerial_size = 32; // its k_aerial_size
constexpr u32 k_fog_light_width = 160; // its k_fog_light_width, _height, _slices
constexpr u32 k_fog_light_height = 90;
constexpr u32 k_fog_light_slices = 64;
constexpr u32 k_shelter_cells = 32;  // its k_shelter_cells, k_shelter_layers
constexpr u32 k_shelter_layers = 12;
constexpr u32 k_shelter_turns = 8;   // and k_shelter_turns
constexpr u32 k_zone_fog_width = 256; // its k_zone_fog_width, _height, _marks
constexpr u32 k_zone_fog_height = 144;
constexpr u32 k_zone_fog_marks = 48;
constexpr u32 k_cloud_map_size = 512;
constexpr u32 k_high_cloud_map_size = 1024; // its k_high_cloud_map_size
constexpr u32 k_high_cloud_kind_size = 2048; // a side of the three kinds' textures (tools/make_cirrus_textures.py)
constexpr u32 k_high_cloud_kind_mips = 10;   // down to 4 (whole blocks)
constexpr u32 k_high_cloud_map_rows = 8;    // of it, made a frame while no high clouds show
constexpr u32 k_high_cloud_map_hurry = 64;  // and once they should (a start: all of it at once)
// The high clouds' frame (sky_common.slang's k_high_cloud_*: the same numbers): the way
// their wisps lie (20 degrees round from +x) and the pattern's repeat along and across it.
constexpr double k_high_cloud_cos = 0.9396926207859084;
constexpr double k_high_cloud_sin = 0.3420201433256687;
constexpr double k_high_cloud_along = 256000.0;
constexpr double k_high_cloud_across = 256000.0;
// The cloud stir map (sky.slang cs_cloud_stir): texels a side and the metres
// it covers round the camera; how long its cleared share and piled-up rim
// take to heal to 1/e (seconds of the sky's clock); how long it is kept
// once no body reaches the clouds (by then all but healed).
constexpr u32 k_stir_size = 512;
constexpr double k_stir_metres = 16384.0;
constexpr double k_stir_heal_seconds = 40.0;
constexpr double k_stir_rim_heal_seconds = 15.0;
constexpr double k_stir_linger_seconds = 200.0;
// The clouds' billows (sky_common.slang cloud_noise): a cube of noise this
// many texels a side, its slices in a square atlas, each with a border texel.
constexpr u32 k_cloud_noise_size = 64;
constexpr u32 k_cloud_noise_slices_across = 8;
constexpr u32 k_cloud_noise_atlas = (k_cloud_noise_size + 2) * k_cloud_noise_slices_across;
static_assert(k_cloud_noise_slices_across * k_cloud_noise_slices_across == k_cloud_noise_size);
constexpr u32 k_cloud_shadow_size = 256;
constexpr double k_cloud_shadow_metres = 32000.0; // the square the cloud shadow map covers
// Metres the clouds' billows wrap at: a whole number of each of their repeats (sky_common.slang
// k_billow_metres 2600, k_billow_detail_metres 420; sky.slang's storms 1800, 900, 720).
constexpr double k_billow_period = 327600.0;
// Metres blown snow's streaks wrap at along and across the wind: their noises (sky_common.slang
// weather_surface: their scales are whole tenths of a cell a metre) repeat a whole number of times.
constexpr double k_drift_period = 40960.0;
constexpr u32 k_cover_size = 256;        // the cover map (sky_common.slang has the same)
constexpr double k_cover_near = 0.25;    // metres a texel of its near square (sky_common.slang has the same)
constexpr u32 k_cover_rows = 6 * k_cover_size; // its two squares, then the highest round each texel of both, then the lowest (sky_common.slang)
constexpr double k_cover_metres = 256.0; // the square it covers: a metre a texel
constexpr double k_weather_wrap = 4096.0; // ground patterns repeat this far (sky_common.slang)
static_assert(k_weather_wrap == gpu::k_grime_wrap, "water.slang takes either wrapped place as the camera's");

struct Renderer::FrameData {
    rhi::TransientMemory frame;
    rhi::TransientMemory materials; // the frame's, then the default
    u32 material_count = 0;         // the frame's
    u32 kinds = 1;                  // bit k: a material of gpu::material_kind k (each kind is a visibility pass)
    bool table_glass = false;       // glass in the material table, in view or not (shadow passes leave it out)
    bool no_shadow = false;         // a material left out of shadows (gpu::k_material_no_shadow): shadow passes check
    bool skin = false;              // a skin material this frame (with its looks)
    bool spread = false;            // one whose look spreads its light (strength over 0)
    bool relief = false;            // skin relief's lists made and drawn this frame (main view, GPU culling)
    rhi::TransientMemory roads; // a gpu::MaterialRoad per material (none: no road)
    bool grime_ground = false; // some material has dirt splashed up from the ground, or a seam (the heights are wanted)
    bool grime_seam = false;   // the ground creeps up some material
    bool grime_wear = false;   // some material has rain streaks or algae
    bool grime_left = false;   // something is abandoned (then grime_streaks too: all it has is asked for anywhere)
    bool grime_streaks = false; // rain streaks (the rest of what stands outdoors take needs ground under it)
    rhi::TransientMemory grime; // a gpu::MaterialGrime per material, the default last (none: no grime anywhere)
    rhi::TransientMemory glow;  // a gpu::MaterialGlow per material, the default last (none: no glow map or tint anywhere)
    rhi::TransientMemory relief_reach; // with relief: a float per material, the default last (gpu::CullPush::relief_reach)
    rhi::TransientMemory skin_looks; // gpu::SkinLook each
    u32 skin_look_count = 0;
    rhi::TransientMemory eye_looks; // gpu::EyeLook each
    u32 eye_look_count = 0;
    rhi::TransientMemory hair_card_looks; // gpu::HairCardLook each
    u32 hair_card_look_count = 0;
    rhi::TransientMemory hair;      // prepare_hair's: gpu::HairGroom each of the plan, then posed guides (null: no hair this frame)
    bool hair_tiles = false;        // the hair shadows' tiles are drawn
    u32 hair_draws = 0;             // dispatches and draws so far
    rhi::TransientMemory terrain_layers; // gpu::TerrainLayer each (terrain_count of them)
    u32 terrain_count = 0;
    rhi::TransientMemory decals;    // decals, tiles, entries (DecalBins)
    u32 decal_offset = 0;
    u32 tile_offset = 0;
    u32 entry_offset = 0;
    u32 tile_columns = 0; // 0: no decals this frame
    u32 tile_rows = 0;
    rhi::TransientMemory lights;    // lights, clusters, entries (LightBins)
    u32 light_offset = 0;
    u32 light_cluster_offset = 0;
    u32 light_entry_offset = 0;
    u32 light_count = 0; // 0: no local lights this frame
    u32 light_shadow_offset = 0;
    u32 local_shadows = 0; // LightShadow records there
    // The same for a mirror's view (the lamps in its clusters; the frame's LightShadow records again).
    rhi::TransientMemory mirror_lights;
    u32 mirror_light_cluster_offset = 0;
    u32 mirror_light_entry_offset = 0;
    u32 mirror_light_count = 0;
    u32 mirror_light_shadow_offset = 0;
    rhi::TransientMemory instances;
    rhi::TransientMemory meshes;
    u32 instance_count = 0;
    // The scene's alone, without the GPU foliage after them: shadow views cull these (the
    // shadow cache keeps pages it could not keep up to date). A mirror's view culls the
    // foliage too: grown for the main view's frustum, which holds what a lake mirrors of
    // its banks seen across it (their reflection lies under them on screen).
    u32 scene_instance_count = 0;
    u32 tree_levels = 0; // deepest LOD tree of any mesh drawn
    bool occlusion = false;
    bool use_mesh_shaders = false;
    bool glass_back_walls = false; // glass is drawn a second time, its last surfaces kept (RenderSettings::glass_back_walls)
    // CPU culling: the chosen (instance, cluster) pairs and their range.
    rhi::TransientMemory entries;
    rhi::TransientMemory range;
    u32 entry_count = 0;
    // The voxel world's levels (gpu::VoxelLevel each), for the voxel view
    // and the far field; null when neither is on.
    rhi::TransientMemory voxel_levels;
    // Sun shadows: the page table and levels (null when off).
    rhi::TransientMemory shadow_table;
    rhi::TransientMemory shadow_levels;
};

rhi::TextureDesc texture_from_mip(const rhi::TextureDesc& desc, u32 first_mip) {
    rhi::TextureDesc out = desc;
    const u32 k = desc.mips == 0 ? 0 : std::min(first_mip, desc.mips - 1);
    out.width = std::max(desc.width >> k, 1u);
    out.height = std::max(desc.height >> k, 1u);
    out.mips = desc.mips - k;
    return out;
}

u32 coarsest_first_mip(const rhi::TextureDesc& desc) {
    if (desc.mips == 0) {
        return 0;
    }
    if (!rhi::is_block_compressed(desc.format)) {
        return desc.mips - 1;
    }
    u32 k = 0;
    while (k + 1 < desc.mips && k + 1 < 32) {
        const u32 w = desc.width >> (k + 1);
        const u32 h = desc.height >> (k + 1);
        if (w < 4 || h < 4 || w % 4 != 0 || h % 4 != 0) {
            break;
        }
        ++k;
    }
    return k;
}

std::unique_ptr<Renderer> Renderer::create(rhi::Device& device, const RendererDesc& desc) {
    auto renderer = std::make_unique<Renderer>(ConstructKey{}, device, desc);
    if (!renderer->init()) {
        return nullptr;
    }
    return renderer;
}

namespace {
// The foam's pattern, begun on a thread of its own the first time a renderer is made (it takes some ten
// milliseconds: made on the first frame water was drawn it was a frame's hitch), once for the process.
const std::shared_future<std::vector<float>>& foam_pattern_made();
const std::shared_future<std::vector<u8>>& foam_levels_made(u32 which);
const std::vector<u8>* sea_ice_made(u32 picture); // (the sea ice's likewise)
// RenderSettings::near_light_strength as used (0 to 4).
float near_strength(const RenderSettings& settings) {
    const float strength = settings.near_light_strength;
    return std::isfinite(strength) ? std::clamp(strength, 0.0f, 4.0f) : 1.0f;
}
} // namespace

Renderer::Renderer(ConstructKey, rhi::Device& device, const RendererDesc& desc)
    : m_device(device), m_desc(desc), m_decal_bins(std::make_unique<DecalBins>()),
      m_light_bins(std::make_unique<LightBins>()),
      m_light_depth_meta(std::make_unique<DepthSnapshot[]>(3)), m_light_depth(std::make_unique<DepthSnapshot>()) {
    m_mirror = std::make_unique<MirrorView>();
    m_mirror_bins = std::make_unique<LightBins>();
    foam_levels_made(0); // (the pattern and the pictures, both)
    sea_ice_made(0);
}

Renderer::~Renderer() {
    // Deferred by the device until the GPU is done with them.
    for (const rhi::PipelineHandle p :
         {m_glass_far_vertex, m_glass_far_mesh, m_raster_mesh[0], m_raster_mesh[1], m_raster_mesh[2], m_raster_mesh[3], m_raster_vertex[0],
          m_raster_vertex[1], m_raster_vertex[2], m_raster_vertex[3], m_shadow_mesh_cut, m_shadow_vertex_cut,
          m_raster_mesh_samples[0], m_raster_mesh_samples[1], m_raster_mesh_samples[2], m_raster_mesh_samples[3],
          m_raster_vertex_samples[0], m_raster_vertex_samples[1], m_raster_vertex_samples[2],
          m_raster_vertex_samples[3], m_sort_samples, m_sort_samples8, m_hzb_first_samples,
          m_raster_mesh_samples8[0], m_raster_mesh_samples8[1], m_raster_mesh_samples8[2], m_raster_mesh_samples8[3],
          m_raster_vertex_samples8[0], m_raster_vertex_samples8[1], m_raster_vertex_samples8[2],
          m_raster_vertex_samples8[3],
          m_resolve, m_cull_reset, m_cull_prepare, m_cull_instances,
          m_cull_traverse, m_cull_retest, m_hzb_first, m_hzb_down, m_smaa_edges, m_smaa_weights,
          m_smaa_blend, m_shrink, m_voxel_view, m_smaa_blend_hdr, m_shrink_hdr, m_voxel_view_hdr, m_post_hdr, m_reflect, m_resolve_direct, m_shadow_mesh, m_shadow_vertex,
          m_shadow_clear_pages, m_shadow_clear_words, m_lamp_bounds_faces, m_light_clear, m_light_voxels, m_sky_view_pass,
          m_cloud_map_pass, m_high_cloud_map_pass, m_cloud_shadow_pass, m_cloud_stir_pass, m_clouds_pass, m_cloud_filter_pass, m_cover_pass, m_cover_guide_pass, m_shelter_pass, m_sky_multi_pass, m_sky_aerial_pass,
          m_air_light_pass, m_zone_fog_pass, m_sky_ambient_pass, m_aurora_pass, m_skin, m_skin_wet, m_histogram_clear, m_histogram, m_bloom_down, m_dof_pass, m_local_grid_pass, m_local_blur_pass, m_bloom_up, m_post,
          m_ao_gtao, m_ao_denoise, m_near_gather, m_near_denoise, m_near_add, m_bounce_pass, m_bounce_glass_pass, m_sun_view_pass, m_far_pass, m_sun_pass, m_sun_open_pass, m_edge_reset, m_edge_args, m_edge_shade, m_contact_pass, m_occlusion_pass, m_terrain_pass, m_foliage_grow, m_foliage_shade, m_water_copy, m_water, m_water_sea, m_water_lip, m_water_over, m_water_line, m_particle_prepare, m_particle_draw, m_particle_composite,
          m_resolve_spread, m_resolve_direct_spread, m_people, m_people_direct, m_people_spread, m_people_direct_spread, m_mirror_pass, m_subsurface_pass, m_hair_pose, m_hair_shadow_front,
          m_hair_shadow_sums, m_hair_light_pass, m_hair_front, m_hair_draw, m_hair_composite, m_hair_depth_pass,
          m_relief_step, m_relief_pick, m_relief_need, m_relief_emit, m_raster_relief[0], m_raster_relief[1],
          m_raster_relief[2]}) {
        m_device.destroy(p);
    }
    for (const rhi::BufferHandle b : {m_relief_patches, m_relief_triangles, m_relief_candidates}) m_device.destroy(b);
    for (const rhi::TextureHandle t : m_subsurface) m_device.destroy(t);
    m_device.destroy(m_skin_color);
    m_device.destroy(m_water_light);
    m_device.destroy(m_water_depth);
    for (const rhi::TextureHandle t : {m_glass_vis, m_glass_depth, m_glass_light, m_glass_far_vis, m_glass_far_depth}) m_device.destroy(t);
    m_device.destroy(m_glass);
    for (u32 i = 0; m_grooms != nullptr && i < m_groom_slots_made; ++i) m_device.destroy(m_grooms->slot(i).buffer);
    for (const rhi::TextureHandle t :
         {m_hair_depth, m_hair_accum, m_hair_reveal, m_hair_light, m_hair_shadow_depth, m_hair_shadow_opacity}) {
        m_device.destroy(t);
    }
    m_device.destroy(m_hair_drawn);
    m_device.destroy(m_particle_ring);
    m_device.destroy(m_particle_drawn);
    m_device.destroy(m_particle_accum);
    m_device.destroy(m_particle_reveal);
    m_device.destroy(m_particle_light);
    m_device.destroy(m_ao_raw);
    m_device.destroy(m_ao);
    m_device.destroy(m_near_albedo);
    m_device.destroy(m_near_raw);
    m_device.destroy(m_near);
    m_device.destroy(m_bounce_light);
    m_device.destroy(m_sun_shadow);
    m_device.destroy(m_far_light);
    m_device.destroy(m_edge_surfaces);
    m_device.destroy(m_edge_dispatch);
    m_device.destroy(m_contact);
    m_device.destroy(m_occlusion);
    m_device.destroy(m_terrain_surface);
    m_device.destroy(m_terrain_normal);
    m_device.destroy(m_foliage_counter);
    m_device.destroy(m_assembly_placements);
    m_device.destroy(m_assembly_entries);
    m_device.destroy(m_assembly_emit);
    m_device.destroy(m_grass_shade);
    m_device.destroy(m_far_grass);
    for (const rhi::TextureHandle t : m_bloom_downs) {
        m_device.destroy(t);
    }
    for (const rhi::TextureHandle t : m_bloom_ups) {
        m_device.destroy(t);
    }
    m_device.destroy(m_dof);
    m_device.destroy(m_local_grid);
    m_device.destroy(m_local_blur);
    m_device.destroy(m_scene);
    for (const rhi::BufferHandle b : {m_histogram_bins, m_histogram_readback[0], m_histogram_readback[1],
                                      m_histogram_readback[2]}) {
        m_device.destroy(b);
    }
    for (const rhi::TextureHandle t : {m_wear[0], m_wear[1], m_wear[2], m_sky_view, m_cloud_map, m_high_cloud_map, m_high_cloud_kinds[0], m_high_cloud_kinds[1], m_high_cloud_kinds[2], m_cloud_noise, m_cloud_stir[0], m_cloud_stir[1], m_cloud_shadow, m_clouds_a, m_clouds_raw, m_clouds_raw_b, m_clouds_b, m_shelter[0], m_shelter[1], m_cover, m_cover_falling, m_shore[0], m_shore[1], m_chop_move[0][0], m_chop_move[0][1], m_chop_move[0][2], m_chop_move[1][0], m_chop_move[1][1], m_chop_move[1][2], m_chop_move[2][0], m_chop_move[2][1], m_chop_move[2][2], m_chop_lean[0][0], m_chop_lean[0][1], m_chop_lean[0][2], m_chop_lean[1][0], m_chop_lean[1][1], m_chop_lean[1][2], m_chop_lean[2][0], m_chop_lean[2][1], m_chop_lean[2][2], m_ripples[0], m_ripples[1], m_wakes[0][0], m_wakes[0][1], m_wakes[1][0], m_wakes[1][1], m_wakes[2][0], m_wakes[2][1], m_foam_pattern, m_foam_pictures, m_sea_ice[0], m_sea_ice[1], m_sky_multi,
                                       m_sky_aerial, m_sky_aerial_through, m_sky_ambient, m_air_light, m_zone_fog[0], m_zone_fog[1], m_aurora_map}) {
        m_device.destroy(t);
    }
    m_device.destroy(m_voxel_light);
    m_device.destroy(m_voxel_lamps);
    m_device.destroy(m_smaa_area);
    m_device.destroy(m_frost_map);
    m_device.destroy(m_smaa_search);
    for (Mesh& mesh : m_meshes) {
        destroy(mesh);
    }
    for (const TextureSlot& t : m_textures) {
        m_device.destroy(t.handle);
        m_device.destroy(t.next);
    }
    for (const rhi::BufferHandle b : {m_feedback, m_feedback_zero, m_feedback_readback[0], m_feedback_readback[1],
                                      m_feedback_readback[2], m_dfg, m_water_seen, m_water_seen_readback[0],
                                      m_water_seen_readback[1], m_water_seen_readback[2]}) {
        m_device.destroy(b);
    }
    m_device.destroy(m_depth);
    m_device.destroy(m_vis);
    m_device.destroy(m_vis_samples);
    m_device.destroy(m_depth_samples);
    m_device.destroy(m_sample_groups);
    m_device.destroy(m_hzb);
    for (const rhi::BufferHandle b : m_light_depth_readback) m_device.destroy(b);
    m_device.destroy(m_color);
    m_device.destroy(m_super);
    m_device.destroy(m_edges);
    m_device.destroy(m_weights);
    m_device.destroy(m_radiance);
    m_device.destroy(m_gloss);
    m_device.destroy(m_fallback);
    drop_mirror_targets();
    for (const CullBuffers* c : {&m_cull, &m_shadow_cull, &m_mirror_cull}) {
        for (const rhi::BufferHandle b : {c->counters, c->args, c->queues[0], c->queues[1], c->visible,
                                          c->occluded_clusters, c->occluded_instances, c->readback[0],
                                          c->readback[1], c->readback[2]}) {
            m_device.destroy(b);
        }
    }
    for (const rhi::BufferHandle b : {m_shadow_atlas, m_shadow_requests, m_shadow_readback[0], m_shadow_readback[1],
                                      m_shadow_readback[2], m_local_atlas, m_lamp_bounds, m_lamp_bounds_back[0],
                                      m_lamp_bounds_back[1], m_lamp_bounds_back[2]}) {
        m_device.destroy(b);
    }
}

void Renderer::init_relief(PipelineList& pipelines, const rhi::GraphicsPipelineDesc& raster) {
    // Skin relief: its passes, its draw at one, four and eight samples (the plain clusters'
    // target, depth and pixel shader) and its lists, all made here (rule 9). Any of it
    // refused: no relief, the rest as before.
    pipelines.compute(m_relief_step, shaders::relief_step_cs(), "skin relief: steps");
    pipelines.compute(m_relief_pick, shaders::relief_pick_cs(), "skin relief: candidates");
    pipelines.compute(m_relief_need, shaders::relief_need_cs(), "skin relief: need");
    pipelines.compute(m_relief_emit, shaders::relief_emit_cs(), "skin relief: list");
    static constexpr std::array<u32, 3> k_samples{1u, 4u, 8u};
    static constexpr std::array<const char*, 3> k_names{"skin relief to visibility", "skin relief to visibility, four samples",
                                                       "skin relief to visibility, eight samples"};
    for (usize i = 0; i < k_samples.size(); ++i) {
        rhi::GraphicsPipelineDesc d = raster;
        d.vertex = shaders::raster_relief_vs();
        d.pixel = shaders::raster_ps();
        d.cull = rhi::CullMode::back;
        d.samples = k_samples[i];
        d.name = k_names[i];
        pipelines.add(m_raster_relief[i], d);
    }
    m_relief_capacity = std::clamp(m_desc.relief_triangles, 4096u, k_relief_most_patches);
    const auto make = [this](u64 size, const char* name) {
        rhi::BufferDesc desc;
        desc.size = size;
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = name;
        return m_device.create_buffer(desc);
    };
    m_relief_patches = make(u64{m_relief_capacity} * sizeof(gpu::ReliefPatch), "skin relief: patches");
    m_relief_triangles = make(u64{m_relief_capacity} * 4, "skin relief: triangles");
    // (After the candidates: the last frame's need at each step, relief_build.slang's history.)
    {
        // (Zeroed: the first frame has no last frame's need.)
        const std::vector<u8> zeros(usize{k_relief_candidates + k_relief_steps} * 4, 0);
        rhi::BufferDesc desc;
        desc.size = zeros.size();
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "skin relief: candidates";
        m_relief_candidates = m_device.create_buffer(desc, zeros);
    }
}

void Renderer::check_relief() {
    const bool ready = m_relief_step.valid() && m_relief_pick.valid() && m_relief_need.valid() &&
                       m_relief_emit.valid() && m_raster_relief[0].valid() && m_relief_patches.valid() &&
                       m_relief_triangles.valid() && m_relief_candidates.valid();
    if (!ready) {
        log_warning("render", "skin relief's pipelines or lists failed; skin drawn without it");
        for (rhi::PipelineHandle& p : m_raster_relief) {
            m_device.destroy(p);
            p = {};
        }
    }
}

u32 voxel_bricks_for(u64 video_memory) {
    constexpr u64 gib = u64{1} << 30;
    if (video_memory >= 20 * gib) return 65536;
    if (video_memory >= 10 * gib) return 49152;
    return 32768;
}

bool Renderer::init() {
    // Every pipeline is put on this list and made at one point below, side by side: no handle is
    // there before it.
    PipelineList pipelines;
    m_streamer = std::make_unique<GeometryStreamer>(m_device, m_desc.geometry_pool_bytes);
    if (!m_streamer->init()) {
        return false;
    }
    const u32 bricks =
        m_desc.voxel_bricks != 0 ? m_desc.voxel_bricks : voxel_bricks_for(m_device.adapter().dedicated_video_memory);
    m_voxels = std::make_unique<VoxelScene>(m_device, m_desc.voxel_clipmap, bricks);
    m_store = std::make_unique<InstanceStore>(m_device, &pipelines);
    m_paint = std::make_unique<GroundTileStore>(m_device);
    m_foliage_heights = std::make_unique<GroundTileStore>(m_device, u64{1} << 28, 4, "foliage heights", true);
    m_foliage_crush = std::make_unique<GroundTileStore>(m_device, u64{1} << 28, 4, "foliage crush");
    m_foliage_mask = std::make_unique<GroundTileStore>(m_device, u64{1} << 26, 2, "foliage mask");
    {
        // The grass's shade (shade_grass): made at load, never mid-game.
        rhi::BufferDesc desc;
        desc.size = u64{k_foliage_shade_side} * k_foliage_shade_side * 16;
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "foliage: the grass's shade";
        m_grass_shade = m_device.create_buffer(desc);
        // The ground's far grass: the kinds, copied each frame (made at load).
        rhi::BufferDesc far;
        far.size = 16 + u64{k_max_foliage_kinds} * sizeof(gpu::FoliageGrow);
        far.usage = rhi::BufferUsage::shader_read;
        far.name = "foliage: far grass";
        m_far_grass = m_device.create_buffer(far);
    }
    m_particles = std::make_unique<ParticleRing>();
    m_water_sim = std::make_unique<WaterSim>(m_device, &pipelines); // its pipelines and window at load, never mid-game
    m_grooms = std::make_unique<Grooms>();
    m_hair_plan = std::make_unique<HairPlan>();
    {
        rhi::BufferDesc ring;
        ring.size = u64{k_max_particles} * sizeof(gpu::Particle);
        ring.usage = rhi::BufferUsage::shader_read;
        ring.name = "particles";
        m_particle_ring = m_device.create_buffer(ring);
        ring.size = u64{k_max_particles} * sizeof(gpu::ParticleDrawn);
        ring.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        ring.name = "particles: as drawn";
        m_particle_drawn = m_device.create_buffer(ring);
        if (!m_particle_ring.valid() || !m_particle_drawn.valid()) {
            log_error("render", "could not create the particle ring");
            return false;
        }
    }
    if (!m_voxels->init()) {
        return false;
    }
    GeometryStreamer::Budget budget;
    budget.bytes_per_frame = std::max<u64>(m_desc.stream_bytes_per_frame, 1);
    m_streamer->set_budget(budget);
    pipelines.compute(m_cull_reset, shaders::cull_reset_cs(), "cull: reset");
    pipelines.compute(m_cull_prepare, shaders::cull_prepare_cs(), "cull: prepare arguments");
    pipelines.compute(m_cull_instances, shaders::cull_instances_cs(), "cull: instances");
    pipelines.compute(m_cull_traverse, shaders::cull_traverse_cs(), "cull: LOD trees");
    pipelines.compute(m_cull_retest, shaders::cull_retest_cs(), "cull: retest hidden clusters");
    pipelines.compute(m_hzb_first, shaders::hzb_first_cs(), "HZB: from depth");
    pipelines.compute(m_hzb_down, shaders::hzb_down_cs(), "HZB: down");
    pipelines.compute(m_shadow_clear_pages, shaders::shadow_clear_pages_cs(), "shadows: clear pages");
    pipelines.compute(m_shadow_clear_words, shaders::shadow_clear_words_cs(), "shadows: clear requests");
    pipelines.compute(m_lamp_bounds_faces, shaders::lamp_bounds_faces_cs(), "lamp shadows: lit boxes");
    pipelines.compute(m_light_clear, shaders::light_clear_cs(), "GI: clear new bricks");
    pipelines.compute(m_light_voxels, shaders::light_voxels_cs(), "GI: light voxels");
    pipelines.compute(m_sky_view_pass, shaders::sky_view_cs(), "sky: view table");
    pipelines.compute(m_cloud_map_pass, shaders::cloud_map_cs(), "sky: cloud pattern");
    pipelines.compute(m_high_cloud_map_pass, shaders::high_cloud_map_cs(), "sky: high clouds' pattern");
    pipelines.compute(m_cloud_shadow_pass, shaders::cloud_shadow_cs(), "sky: cloud shadows");
    pipelines.compute(m_cloud_stir_pass, shaders::cloud_stir_cs(), "sky: cloud stir");
    pipelines.compute(m_clouds_pass, shaders::clouds_cs(), "sky: clouds");
    pipelines.compute(m_cloud_filter_pass, shaders::cloud_filter_cs(), "sky: clouds filtered");
    pipelines.compute(m_cover_pass, shaders::weather_cover_cs(), "weather: cover from above");
    pipelines.compute(m_cover_guide_pass, shaders::weather_cover_guide_cs(), "weather: cover from above, its guide");
    pipelines.compute(m_shelter_pass, shaders::air_shelter_cs(), "weather: how open the air is");
    pipelines.compute(m_sky_multi_pass, shaders::sky_multi_cs(), "sky: light scattered many times");
    pipelines.compute(m_sky_aerial_pass, shaders::sky_aerial_cs(), "sky: the air over the view");
    pipelines.compute(m_zone_fog_pass, shaders::zone_fog_cs(), "sky: the weather zones' fog over the view");
    pipelines.compute(m_air_light_pass, shaders::fog_light_cs(), "sky: the light in the air");
    pipelines.compute(m_sky_ambient_pass, shaders::sky_ambient_cs(), "sky: its light from all round");
    pipelines.compute(m_aurora_pass, shaders::aurora_cs(), "sky: aurora map");
    pipelines.compute(m_skin, shaders::skin_cs(), "skin: pose meshes");
    pipelines.compute(m_skin_wet, shaders::skin_wet_cs(), "skin: what water touches");
    pipelines.compute(m_histogram_clear, shaders::histogram_clear_cs(), "exposure: clear the histogram");
    pipelines.compute(m_histogram, shaders::histogram_cs(), "exposure: histogram");
    pipelines.compute(m_bloom_down, shaders::bloom_down_cs(), "bloom: down");
    pipelines.compute(m_dof_pass, shaders::dof_cs(), "depth of field");
    pipelines.compute(m_local_grid_pass, shaders::local_grid_cs(), "local exposure: the grid");
    pipelines.compute(m_local_blur_pass, shaders::local_blur_cs(), "local exposure: spread");
    pipelines.compute(m_ao_gtao, shaders::ao_gtao_cs(), "ambient occlusion");
    pipelines.compute(m_bounce_pass, shaders::resolve_bounce_cs(), "bounce light at half size");
    pipelines.compute(m_bounce_glass_pass, shaders::resolve_bounce_glass_cs(), "bounce light on frosted glass");
    pipelines.compute(m_sun_pass, shaders::resolve_sun_cs(), "sun shadows in a pass of their own");
    pipelines.compute(m_sun_open_pass, shaders::resolve_sun_open_cs(), "sun shadows, and how open to the sky");
    pipelines.compute(m_sun_view_pass, shaders::resolve_sun_view_cs(), "sun shadows: how they were found");
    pipelines.compute(m_far_pass, shaders::resolve_far_cs(), "far field in a pass of its own");
    pipelines.compute(m_edge_reset, shaders::resolve_edge_reset_cs(), "edge surfaces: list emptied");
    pipelines.compute(m_edge_args, shaders::resolve_edge_args_cs(), "edge surfaces: counted");
    pipelines.compute(m_edge_shade, shaders::resolve_edges_cs(), "edge surfaces: shaded");
    pipelines.compute(m_ao_denoise, shaders::ao_denoise_cs(), "ambient occlusion: denoise");
    pipelines.compute(m_near_gather, shaders::near_gather_cs(), "near light");
    pipelines.compute(m_near_denoise, shaders::near_denoise_cs(), "near light: denoise");
    pipelines.compute(m_contact_pass, shaders::ao_contact_cs(), "contact shadows");
    pipelines.compute(m_occlusion_pass, shaders::occlusion_cs(), "character occlusion");
    pipelines.compute(m_particle_prepare, shaders::particles_prepare_cs(), "particles: light each");
    pipelines.compute(m_terrain_pass, shaders::terrain_cs(), "terrain layers");
    pipelines.compute(m_foliage_grow, shaders::foliage_grow_cs(), "foliage: grow");
    pipelines.compute(m_assembly_emit, shaders::assembly_emit_cs(), "assemblies: parts written"); // (none: plants draw as their far meshes)
    pipelines.compute(m_foliage_shade, shaders::foliage_shade_cs(), "foliage: the grass's shade");
    pipelines.compute(m_subsurface_pass, shaders::subsurface_cs(), "subsurface scattering");
    {
        const SubsurfaceKernel kernel = subsurface_kernel();
        static_assert(sizeof(kernel) == sizeof(m_subsurface_kernel));
        std::memcpy(m_subsurface_kernel.data(), kernel.data(), sizeof(kernel));
    }
    pipelines.compute(m_bloom_up, shaders::bloom_up_cs(), "bloom: up");
    m_light_plan = std::make_unique<VoxelLight>(m_voxels->capacity());
    m_gi_budget = std::make_unique<VoxelLightBudget>();
    m_voxel_ground = std::make_unique<VoxelGround>();
    m_land_map = std::make_unique<LandMap>();
    m_voxel_lamp_lists = std::make_unique<VoxelLamps>();
    m_glow_lights = std::make_unique<GlowLights>();
    m_glow_bins = std::make_unique<LightBins>();
    m_voxel_body_lists = std::make_unique<VoxelBodies>();
    ShadowDesc shadow_desc;
    shadow_desc.pool_pages = m_desc.shadow_pages;
    shadow_desc.cover = m_desc.shadow_cover;
    m_shadows = std::make_unique<ShadowPages>(shadow_desc);
    m_local_shadows = std::make_unique<LocalShadows>(std::min<u32>(m_desc.local_shadow_tiles, 4096u));
    m_shadow_readback_windows = std::make_unique<ShadowWindows[]>(3);

    rhi::GraphicsPipelineDesc raster;
    raster.vertex = shaders::raster_vs();
    raster.pixel = shaders::raster_ps();
    raster.color_formats[0] = rhi::Format::rg32_uint;
    raster.depth_format = rhi::Format::depth32_float;
    raster.depth = rhi::DepthMode::test_write;
    raster.cull = rhi::CullMode::back;
    // One pipeline a material kind (gpu::material_kind): two-sided ones
    // (leaves) draw both faces, cut-out ones drop pixels by alpha.
    static constexpr std::array<const char*, gpu::k_material_kinds * 2> k_kind_names{
        "clusters to visibility (vertex)",
        "two-sided clusters to visibility (vertex)",
        "cut-out clusters to visibility (vertex)",
        "two-sided cut-out clusters to visibility (vertex)",
        "clusters to visibility (mesh)",
        "two-sided clusters to visibility (mesh)",
        "cut-out clusters to visibility (mesh)",
        "two-sided cut-out clusters to visibility (mesh)"};
    for (u32 kind = 0; kind < gpu::k_material_kinds; ++kind) {
        const bool cut = (kind & 2u) != 0u;
        rhi::GraphicsPipelineDesc d = raster;
        d.cull = (kind & 1u) != 0u ? rhi::CullMode::none : rhi::CullMode::back;
        d.vertex = cut ? shaders::raster_cut_vs() : shaders::raster_vs();
        d.pixel = cut ? shaders::raster_cut_ps() : shaders::raster_ps();
        d.name = k_kind_names[kind];
        pipelines.add(m_raster_vertex[kind], d);
        if (kind == 1) { // (glass's last surfaces: glass_back_walls)
            rhi::GraphicsPipelineDesc far = d;
            far.depth = rhi::DepthMode::test_write_far;
            far.name = "glass's last surfaces to visibility (vertex)";
            pipelines.add(m_glass_far_vertex, far);
        }
        if (m_device.adapter().mesh_shaders) {
            d.geometry = rhi::GeometryStage::mesh;
            d.mesh = cut ? shaders::raster_cut_ms() : shaders::raster_ms();
            d.name = k_kind_names[gpu::k_material_kinds + kind];
            pipelines.add(m_raster_mesh[kind], d);
            if (kind == 1) {
                rhi::GraphicsPipelineDesc far = d;
                far.depth = rhi::DepthMode::test_write_far;
                far.name = "glass's last surfaces to visibility (mesh)";
                pipelines.add(m_glass_far_mesh, far);
            }
        }
    }
    // Multisampling: the same into four or eight samples a pixel; cut-out
    // materials keep a share of them (ps_cut_samples). With its sorting
    // pass and the depth pyramid's start from the samples. All made here (rule 9); a
    // GPU that refuses any draws without multisampling.
    for (u32 kind = 0; kind < gpu::k_material_kinds; ++kind) {
        const bool cut = (kind & 2u) != 0u;
        for (const u32 samples : {4u, 8u}) {
            const bool eight = samples == 8;
            rhi::GraphicsPipelineDesc d = raster;
            d.samples = samples;
            d.cull = (kind & 1u) != 0u ? rhi::CullMode::none : rhi::CullMode::back;
            d.vertex = cut ? shaders::raster_cut_vs() : shaders::raster_vs();
            d.pixel = !cut ? shaders::raster_ps() : eight ? shaders::raster_cut_samples8_ps() : shaders::raster_cut_samples_ps();
            d.name = eight ? "clusters to visibility, eight samples (vertex)"
                           : "clusters to visibility, four samples (vertex)";
            rhi::PipelineHandle& vertex = eight ? m_raster_vertex_samples8[kind] : m_raster_vertex_samples[kind];
            pipelines.add(vertex, d);
            if (m_device.adapter().mesh_shaders) {
                d.geometry = rhi::GeometryStage::mesh;
                d.mesh = cut ? shaders::raster_cut_ms() : shaders::raster_ms();
                d.name = eight ? "clusters to visibility, eight samples (mesh)"
                               : "clusters to visibility, four samples (mesh)";
                rhi::PipelineHandle& mesh = eight ? m_raster_mesh_samples8[kind] : m_raster_mesh_samples[kind];
                pipelines.add(mesh, d);
            }
        }
    }
    {
        rhi::GraphicsPipelineDesc sort;
        sort.vertex = shaders::samples_vs();
        sort.pixel = shaders::samples_ps();
        sort.cull = rhi::CullMode::none;
        sort.color_count = 2;
        sort.color_formats[0] = rhi::Format::rg32_uint;
        sort.color_formats[1] = rhi::Format::r32_uint;
        sort.depth_format = rhi::Format::depth32_float;
        sort.depth = rhi::DepthMode::write;
        sort.name = "multisampling: sort samples";
        pipelines.add(m_sort_samples, sort);
        sort.pixel = shaders::samples8_ps();
        sort.name = "multisampling: sort eight samples";
        pipelines.add(m_sort_samples8, sort);
        rhi::ComputePipelineDesc first;
        first.compute = shaders::hzb_first_samples_cs();
        first.name = "HZB: from multisampled depth";
        pipelines.add(m_hzb_first_samples, first);
    }
    init_relief(pipelines, raster);
    // Shadow pages: the same geometry stages, no targets (the pixel shader
    // writes the atlas), both faces (thin and open meshes cast too).
    rhi::GraphicsPipelineDesc shadow;
    shadow.vertex = shaders::raster_vs();
    shadow.pixel = shaders::raster_shadow_ps();
    shadow.color_count = 0;
    shadow.cull = rhi::CullMode::none;
    shadow.name = "clusters to shadow pages (vertex)";
    pipelines.add(m_shadow_vertex, shadow);
    rhi::GraphicsPipelineDesc shadow_cut = shadow;
    shadow_cut.vertex = shaders::raster_cut_vs();
    shadow_cut.pixel = shaders::raster_shadow_cut_ps();
    shadow_cut.name = "cut-out clusters to shadow pages (vertex)";
    pipelines.add(m_shadow_vertex_cut, shadow_cut);
    if (m_device.adapter().mesh_shaders) {
        shadow.geometry = rhi::GeometryStage::mesh;
        shadow.mesh = shaders::raster_ms();
        shadow.name = "clusters to shadow pages (mesh)";
        pipelines.add(m_shadow_mesh, shadow);
        shadow_cut.geometry = rhi::GeometryStage::mesh;
        shadow_cut.mesh = shaders::raster_cut_ms();
        shadow_cut.name = "cut-out clusters to shadow pages (mesh)";
        pipelines.add(m_shadow_mesh_cut, shadow_cut);
    }
    rhi::GraphicsPipelineDesc resolve;
    resolve.vertex = shaders::resolve_vs();
    resolve.pixel = shaders::resolve_ps();
    resolve.color_formats[0] = rhi::Format::rgba16_float; // radiance
    resolve.color_formats[1] = rhi::Format::rg32_uint;    // gloss
    resolve.color_formats[2] = rhi::Format::rgba16_float; // the reflected light used
    resolve.color_count = 3;
    resolve.cull = rhi::CullMode::none;
    resolve.name = "shade visibility";
    pipelines.add(m_resolve, resolve);
    resolve.pixel = shaders::resolve_people_ps();
    resolve.name = "shade people";
    pipelines.add(m_people, resolve);
    resolve.pixel = shaders::resolve_direct_ps(); // without screen reflections: the radiance alone
    resolve.color_formats = {};
    resolve.color_formats[0] = rhi::Format::rgba16_float;
    resolve.color_count = 1;
    resolve.name = "shade visibility (no screen reflections)";
    pipelines.add(m_resolve_direct, resolve);
    resolve.pixel = shaders::resolve_people_direct_ps();
    resolve.name = "shade people (no screen reflections)";
    pipelines.add(m_people_direct, resolve);
    resolve.pixel = shaders::resolve_mirror_ps(); // a mirrored view (shade_mirror): without what it never shows
    resolve.name = "shade a mirrored view";
    pipelines.add(m_mirror_pass, resolve);
    // Glass over the light (ps_glass): the same vertex shader and push constants.
    resolve.pixel = shaders::resolve_glass_ps();
    resolve.name = "glass";
    pipelines.add(m_glass, resolve);
    // With skin's light set aside for subsurface.slang (a target more).
    resolve.pixel = shaders::resolve_direct_spread_ps();
    resolve.color_formats[1] = rhi::Format::rgba16_float;
    resolve.color_formats[2] = rhi::Format::rgba8_unorm;
    resolve.color_count = 3;
    resolve.name = "shade visibility, skin set aside (no screen reflections)";
    pipelines.add(m_resolve_direct_spread, resolve);
    resolve.pixel = shaders::resolve_people_direct_spread_ps();
    resolve.name = "shade people, skin set aside (no screen reflections)";
    pipelines.add(m_people_direct_spread, resolve);
    resolve.pixel = shaders::resolve_spread_ps();
    resolve.color_formats[0] = rhi::Format::rgba16_float;
    resolve.color_formats[1] = rhi::Format::rg32_uint;
    resolve.color_formats[2] = rhi::Format::rgba16_float;
    resolve.color_formats[3] = rhi::Format::rgba16_float;
    resolve.color_formats[4] = rhi::Format::rgba8_unorm;
    resolve.color_count = 5;
    resolve.name = "shade visibility, skin set aside";
    pipelines.add(m_resolve_spread, resolve);
    resolve.pixel = shaders::resolve_people_spread_ps();
    resolve.name = "shade people, skin set aside";
    pipelines.add(m_people_spread, resolve);
    rhi::GraphicsPipelineDesc reflect;
    reflect.vertex = shaders::reflect_vs();
    reflect.pixel = shaders::reflect_ps();
    reflect.color_formats[0] = rhi::Format::rgba16_float;
    reflect.cull = rhi::CullMode::none;
    reflect.name = "screen reflections";
    pipelines.add(m_reflect, reflect);
    rhi::GraphicsPipelineDesc near_add;
    near_add.vertex = shaders::near_vs();
    near_add.pixel = shaders::near_add_ps();
    near_add.color_formats[0] = rhi::Format::rgba16_float;
    near_add.cull = rhi::CullMode::none;
    near_add.blend = rhi::BlendMode::add;
    near_add.name = "near light: added";
    pipelines.add(m_near_add, near_add);
    rhi::GraphicsPipelineDesc water;
    water.vertex = shaders::water_copy_vs();
    water.pixel = shaders::water_copy_ps();
    water.color_formats[0] = rhi::Format::rgba16_float;
    water.depth_format = rhi::Format::depth32_float; // (the pass's own depth, for the seas: m_water_sea)
    water.cull = rhi::CullMode::none;
    water.name = "water: the light under it";
    pipelines.add(m_water_copy, water);
    water.vertex = shaders::water_vs();
    water.pixel = shaders::water_ps();
    water.name = "water";
    // (A fall's sheet covers part of its pixels, water.slang's veil: blended over what is drawn behind it;
    // all other water writes its pixels whole, as without.)
    water.blend = rhi::BlendMode::alpha;
    pipelines.add(m_water, water);
    // A sea's own surface hides itself: a breaker's crest is pushed over its own face and its lip thrown
    // over that, a mesh folded on itself, and drawn in the mesh's order the farther triangles showed
    // through the nearer in a saw-tooth along the surf's front (PC water_ocean20). Tested against the
    // water pass's own depth, which only the seas write: the water drawn before lies under them and the
    // water drawn after over them, as they did.
    water.depth = rhi::DepthMode::test_write;
    water.name = "water: a sea";
    pipelines.add(m_water_sea, water);
    // (Its breakers' lips are tested against it and write nothing: a lip fades out to nothing at its torn
    // edge, and what is nearly clear must not hide the lip or the sea behind it.)
    water.depth = rhi::DepthMode::test_only;
    water.name = "water: a sea's lips";
    pipelines.add(m_water_lip, water);
    // (Where other water will cover the seas: nothing seen, only in their depth.)
    water.pixel = shaders::water_over_ps();
    water.depth = rhi::DepthMode::test_write;
    water.name = "water: over the seas";
    pipelines.add(m_water_over, water);
    water.vertex = shaders::water_copy_vs();
    water.pixel = shaders::water_line_ps();
    water.depth = rhi::DepthMode::none;
    water.name = "water: its line across the lens";
    pipelines.add(m_water_line, water);
    rhi::GraphicsPipelineDesc particles;
    particles.vertex = shaders::particles_vs();
    particles.pixel = shaders::particles_ps();
    particles.color_formats[0] = rhi::Format::rgba32_float; // (bright sums outgrow 16-bit floats)
    particles.color_formats[1] = rhi::Format::rgba16_float;
    particles.color_count = 2;
    particles.cull = rhi::CullMode::none;
    particles.blend = rhi::BlendMode::weighted_transparency;
    particles.name = "particles";
    pipelines.add(m_particle_draw, particles);
    particles.vertex = shaders::particles_full_vs();
    particles.pixel = shaders::particles_composite_ps();
    particles.color_formats[0] = rhi::Format::rgba16_float;
    particles.color_formats[1] = rhi::Format::unknown;
    particles.color_count = 1;
    particles.blend = rhi::BlendMode::opaque;
    particles.name = "particles: over the light";
    pipelines.add(m_particle_composite, particles);
    // Hair (shaders/hair.slang).
    pipelines.compute(m_hair_pose, shaders::hair_pose_cs(), "hair: strands posed");
    pipelines.compute(m_hair_light_pass, shaders::hair_light_cs(), "hair: strands lit");
    rhi::GraphicsPipelineDesc hair;
    hair.vertex = shaders::hair_shadow_vs();
    hair.pixel = shaders::hair_shadow_front_ps();
    hair.color_count = 0;
    hair.depth_format = rhi::Format::depth32_float;
    hair.depth = rhi::DepthMode::test_write;
    hair.cull = rhi::CullMode::none;
    hair.name = "hair shadows: nearest the sun";
    pipelines.add(m_hair_shadow_front, hair);
    hair.pixel = shaders::hair_shadow_sums_ps();
    hair.color_formats[0] = rhi::Format::rgba16_float;
    hair.color_count = 1;
    hair.depth_format = rhi::Format::unknown;
    hair.depth = rhi::DepthMode::none;
    hair.blend = rhi::BlendMode::weighted_transparency; // (its first target: added up)
    hair.name = "hair shadows: hair by depth";
    pipelines.add(m_hair_shadow_sums, hair);
    hair.color_formats[0] = rhi::Format::unknown;
    hair.blend = rhi::BlendMode::opaque;
    hair.vertex = shaders::hair_ribbon_vs();
    hair.pixel = shaders::hair_front_ps();
    hair.color_count = 0;
    hair.depth_format = rhi::Format::depth32_float;
    hair.depth = rhi::DepthMode::test_write;
    hair.cull = rhi::CullMode::none;
    hair.name = "hair: nearest depth";
    pipelines.add(m_hair_front, hair);
    hair.pixel = shaders::hair_ps();
    hair.color_formats[0] = rhi::Format::rgba16_float;
    hair.color_formats[1] = rhi::Format::rgba16_float;
    hair.color_count = 2;
    hair.depth_format = rhi::Format::unknown;
    hair.depth = rhi::DepthMode::none;
    hair.blend = rhi::BlendMode::weighted_transparency;
    hair.name = "hair";
    pipelines.add(m_hair_draw, hair);
    hair.vertex = shaders::hair_full_vs();
    hair.pixel = shaders::hair_composite_ps();
    hair.color_formats[1] = rhi::Format::unknown;
    hair.color_count = 1;
    hair.blend = rhi::BlendMode::opaque;
    hair.name = "hair: over the light";
    pipelines.add(m_hair_composite, hair);
    hair.pixel = shaders::hair_depth_ps();
    hair.color_formats[0] = rhi::Format::unknown;
    hair.color_count = 0;
    hair.depth_format = rhi::Format::depth32_float;
    hair.depth = rhi::DepthMode::test_write;
    hair.name = "hair: its depth into the scene's";
    pipelines.add(m_hair_depth_pass, hair);
    rhi::GraphicsPipelineDesc post;
    post.vertex = shaders::post_vs();
    post.pixel = shaders::post_ps();
    post.color_formats[0] = rhi::Format::rgba8_srgb;
    post.cull = rhi::CullMode::none;
    post.name = "bloom, exposure and tone mapping";
    pipelines.add(m_post, post);
    post.color_formats[0] = rhi::Format::rgb10a2_unorm;
    post.name = "bloom, exposure and tone mapping (HDR10)";
    pipelines.add(m_post_hdr, post);
    rhi::GraphicsPipelineDesc smaa;
    smaa.vertex = shaders::smaa_vs();
    smaa.cull = rhi::CullMode::none;
    smaa.pixel = shaders::smaa_edges_ps();
    smaa.color_formats[0] = rhi::Format::rgba8_unorm;
    smaa.name = "SMAA: edges";
    pipelines.add(m_smaa_edges, smaa);
    smaa.pixel = shaders::smaa_weights_ps();
    smaa.name = "SMAA: blend weights";
    pipelines.add(m_smaa_weights, smaa);
    smaa.pixel = shaders::smaa_blend_ps();
    smaa.color_formats[0] = rhi::Format::rgba8_srgb;
    smaa.name = "SMAA: blend";
    pipelines.add(m_smaa_blend, smaa);
    smaa.color_formats[0] = rhi::Format::rgb10a2_unorm;
    smaa.name = "SMAA: blend (HDR10)";
    pipelines.add(m_smaa_blend_hdr, smaa);
    rhi::GraphicsPipelineDesc shrink;
    shrink.vertex = shaders::shrink_vs();
    shrink.pixel = shaders::shrink_ps();
    shrink.cull = rhi::CullMode::none;
    shrink.color_formats[0] = rhi::Format::rgba8_srgb;
    shrink.name = "supersampling: shrink";
    pipelines.add(m_shrink, shrink);
    shrink.color_formats[0] = rhi::Format::rgb10a2_unorm;
    shrink.name = "supersampling: shrink (HDR10)";
    pipelines.add(m_shrink_hdr, shrink);
    rhi::GraphicsPipelineDesc voxels;
    voxels.vertex = shaders::voxels_vs();
    voxels.pixel = shaders::voxels_ps();
    voxels.color_formats[0] = rhi::Format::rgba8_srgb;
    voxels.cull = rhi::CullMode::none;
    voxels.name = "voxel view";
    pipelines.add(m_voxel_view, voxels);
    voxels.color_formats[0] = rhi::Format::rgb10a2_unorm;
    voxels.name = "voxel view (HDR10)";
    pipelines.add(m_voxel_view_hdr, voxels);
    // The driver compiles them all here, on several threads.
    bool stopped = false;
    rhi::PipelineBatchOptions how;
    how.threads = m_desc.pipeline_threads;
    if (m_desc.progress) {
        how.progress = [&](const rhi::PipelineProgress& p) {
            const bool go_on = m_desc.progress(p);
            stopped = stopped || (!go_on && p.done < p.total);
            return go_on;
        };
    }
    pipelines.make(m_device, how);
    m_desc.progress = nullptr; // (what it draws with may be gone from here on)
    if (stopped) {
        log_info("render", "stopped while its pipelines were made");
        return false;
    }
    m_water_sim->check_made();
    // Mesh shaders draw everything or nothing: one of their pipelines refused, vertex shaders draw.
    const auto drop = [this](std::span<rhi::PipelineHandle> handles) {
        for (rhi::PipelineHandle& p : handles) {
            m_device.destroy(p);
            p = {};
        }
    };
    const auto all = [](std::span<const rhi::PipelineHandle> handles) {
        return std::all_of(handles.begin(), handles.end(), [](rhi::PipelineHandle p) { return p.valid(); });
    };
    const bool mesh = all(m_raster_mesh);
    if (!mesh) {
        if (m_device.adapter().mesh_shaders) {
            log_warning("render", "mesh shader pipeline failed; drawing with vertex shaders");
        }
        drop(m_raster_mesh);
        drop(m_raster_mesh_samples);
        drop(m_raster_mesh_samples8);
    }
    if (!mesh || !m_shadow_mesh.valid() || !m_shadow_mesh_cut.valid()) {
        drop({&m_shadow_mesh, 1});
        drop({&m_shadow_mesh_cut, 1});
    }
    m_samples_ready = all(m_raster_vertex_samples) && (!mesh || all(m_raster_mesh_samples)) &&
                      m_sort_samples.valid() && m_hzb_first_samples.valid();
    m_samples8_ready = all(m_raster_vertex_samples8) && (!mesh || all(m_raster_mesh_samples8)) &&
                       m_sort_samples8.valid();
    if (!m_samples_ready) {
        log_warning("render", "multisampling's pipelines failed; drawing without it");
    } else if (!m_samples8_ready) {
        log_warning("render", "multisampling's eight-sample pipelines failed; four samples at the most");
    }
    check_relief();
    for (const rhi::PipelineHandle p :
         {m_cull_reset, m_cull_prepare, m_cull_instances, m_cull_traverse, m_cull_retest, m_hzb_first,
          m_hzb_down, m_raster_vertex[0], m_raster_vertex[1], m_raster_vertex[2], m_raster_vertex[3],
          m_shadow_vertex_cut, m_resolve, m_smaa_edges, m_smaa_weights, m_smaa_blend, m_shrink, m_voxel_view,
          m_smaa_blend_hdr, m_shrink_hdr, m_voxel_view_hdr, m_post_hdr,
          m_reflect, m_resolve_direct, m_shadow_vertex, m_shadow_clear_pages, m_shadow_clear_words, m_lamp_bounds_faces, m_light_clear,
          m_light_voxels, m_sky_view_pass, m_cloud_map_pass, m_high_cloud_map_pass, m_cloud_shadow_pass, m_cloud_stir_pass, m_clouds_pass, m_cloud_filter_pass, m_cover_pass, m_cover_guide_pass, m_shelter_pass,
          m_sky_multi_pass, m_sky_aerial_pass, m_air_light_pass, m_zone_fog_pass, m_sky_ambient_pass, m_aurora_pass, m_skin, m_skin_wet, m_histogram_clear, m_histogram,
          m_bloom_down, m_dof_pass, m_local_grid_pass, m_local_blur_pass, m_bloom_up, m_post, m_ao_gtao, m_ao_denoise, m_near_gather, m_near_denoise, m_near_add, m_bounce_pass, m_bounce_glass_pass, m_sun_pass, m_sun_open_pass, m_sun_view_pass, m_far_pass, m_contact_pass, m_occlusion_pass, m_terrain_pass, m_foliage_grow, m_foliage_shade, m_water_copy,
          m_water, m_water_sea, m_water_lip, m_water_over, m_water_line, m_particle_prepare, m_particle_draw, m_particle_composite, m_resolve_spread,
          m_resolve_direct_spread, m_people, m_people_direct, m_people_spread, m_people_direct_spread, m_mirror_pass, m_subsurface_pass, m_hair_pose, m_hair_shadow_front, m_hair_shadow_sums,
          m_hair_light_pass, m_hair_front, m_hair_draw, m_hair_composite, m_hair_depth_pass, m_glass}) {
        if (!p.valid()) {
            log_error("render", "could not create the renderer's pipelines");
            return false;
        }
    }
    SmaaTextures tables;
    if (!create_smaa_textures(m_device, tables)) {
        log_error("render", "could not create SMAA's lookup textures");
        return false;
    }
    m_smaa_area = tables.area;
    m_smaa_search = tables.search;
    {
        // Frost's feathers on glass: a picture built in, its smaller levels made here, read by ps_glass where a pane is frosted.
        rhi::TextureDesc feathers;
        feathers.width = k_frost_map_size;
        feathers.height = k_frost_map_size;
        feathers.format = rhi::Format::r8_unorm;
        feathers.usage = rhi::TextureUsage::sampled;
        feathers.name = "frost feathers";
        const std::vector<u8> grown = frost_feathers(feathers.mips);
        if (!grown.empty()) m_frost_map = m_device.create_texture(feathers, grown);
        if (!m_frost_map.valid()) {
            log_error("render", "could not create frost's feather texture");
            return false;
        }
    }
    // Auto exposure's histogram and its read-back copies (small: made once).
    {
        rhi::BufferDesc bins;
        bins.size = u64{k_exposure_bins} * 4;
        bins.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        bins.name = "exposure histogram";
        m_histogram_bins = m_device.create_buffer(bins);
        bins.usage = rhi::BufferUsage::none;
        bins.memory = rhi::Memory::readback;
        bins.name = "exposure histogram (read back)";
        for (rhi::BufferHandle& b : m_histogram_readback) {
            b = m_device.create_buffer(bins);
        }
        if (!m_histogram_bins.valid() || !m_histogram_readback[0].valid() || !m_histogram_readback[1].valid() ||
            !m_histogram_readback[2].valid()) {
            log_error("render", "could not create the exposure histogram");
            return false;
        }
    }
    // Texture streaming's feedback (256 KiB each: made once), and the zeros
    // that clear it.
    {
        rhi::BufferDesc fb;
        fb.size = u64{k_feedback_materials} * 4;
        fb.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        fb.name = "texture feedback";
        m_feedback = m_device.create_buffer(fb);
        fb.usage = rhi::BufferUsage::none;
        fb.name = "texture feedback (zeros)";
        const std::vector<u8> zeros(static_cast<usize>(fb.size), 0);
        m_feedback_zero = m_device.create_buffer(fb, zeros);
        fb.memory = rhi::Memory::readback;
        fb.name = "texture feedback (read back)";
        for (rhi::BufferHandle& b : m_feedback_readback) {
            b = m_device.create_buffer(fb);
        }
        if (!m_feedback.valid() || !m_feedback_zero.valid() || !m_feedback_readback[0].valid() ||
            !m_feedback_readback[1].valid() || !m_feedback_readback[2].valid()) {
            log_error("render", "could not create texture streaming's feedback");
            return false;
        }
    }
    // What the water pass sees of the water (two counts: the seas', the rest's).
    {
        rhi::BufferDesc seen;
        seen.size = 8;
        seen.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        seen.name = "water seen";
        m_water_seen = m_device.create_buffer(seen);
        seen.usage = rhi::BufferUsage::none;
        seen.memory = rhi::Memory::readback;
        seen.name = "water seen (read back)";
        for (rhi::BufferHandle& b : m_water_seen_readback) {
            b = m_device.create_buffer(seen);
        }
        if (!m_water_seen.valid() || !m_water_seen_readback[0].valid() || !m_water_seen_readback[1].valid() ||
            !m_water_seen_readback[2].valid()) {
            log_error("render", "could not create the water pass's counts");
            return false;
        }
    }
    // The split-sum BRDF table (8 KiB; some 50 ms of CPU, so made once a
    // process and shared by every renderer), and after it the rect lights'
    // LTC table (src/ltc.h, 128 KiB): shading.extras' dfg finds both.
    {
        static const std::vector<float> dfg = [] {
            std::vector<float> t = make_dfg_table();
            GIANT_ASSERT(t.size() == usize{k_dfg_size} * k_dfg_size * 2, "the LTC table follows the BRDF table");
            const std::vector<float> ltc = make_ltc_table();
            t.insert(t.end(), ltc.begin(), ltc.end());
            return t;
        }();
        rhi::BufferDesc desc;
        desc.size = dfg.size() * sizeof(float);
        desc.usage = rhi::BufferUsage::shader_read;
        desc.name = "BRDF table";
        m_dfg = m_device.create_buffer(desc, bytes_of(dfg));
        if (!m_dfg.valid()) {
            log_error("render", "could not create the BRDF table");
            return false;
        }
    }
    // A finely cut sphere, so its LOD has room to work.
    const geometry::TriangleMesh shapes[] = {geometry::make_cube(), geometry::make_sphere(128, 64),
                                             geometry::make_plane()};
    for (const geometry::TriangleMesh& shape : shapes) {
        const MeshId id = add_mesh(geometry::build_clusters(shape));
        if (id == k_no_mesh) {
            log_error("render", "could not create the built-in meshes");
            return false;
        }
        m_builtin.push_back(id);
    }
    return true;
}

Renderer::SharedBuffers::~SharedBuffers() {
    if (device != nullptr) {
        for (const rhi::BufferHandle b : {groups, nodes, source, morph_ranges, morph_entries}) device->destroy(b);
    }
}

void Renderer::destroy(Mesh& mesh) {
    if (mesh.skin != nullptr && mesh.skin->wet.valid()) m_device.destroy(mesh.skin->wet);
    m_device.destroy(mesh.clusters); // the rest go with the last mesh sharing them
    free_later(std::move(mesh.data)); // (a detailed mesh's vertices: milliseconds to free, free_later.h)
    mesh = {};
}

namespace {

// A mesh's tables for the GPU (its clusters' places in the pool are the
// streamer's to fill) and the depth of its tree: false, with the reason
// logged, for a tree the GPU cannot walk. Reads nothing but the mesh.
bool describe_mesh(const geometry::ClusterMesh& data, std::vector<gpu::Cluster>& clusters, std::vector<gpu::Group>& groups,
                   std::vector<gpu::Node>& nodes, u32& tree_levels) {
    // Per cluster: where its geometry sits in its group's streamed data
    // (the streamer lays that out below), then its LOD data.
    clusters.assign(data.clusters.size(), gpu::Cluster{});
    for (u32 ci = 0; ci < data.clusters.size(); ++ci) {
        const geometry::Cluster& c = data.clusters[ci];
        gpu::Cluster& g = clusters[ci];
        g.group = c.group;
        g.refined = c.refined >= 0 ? static_cast<u32>(c.refined) : gpu::k_no_group;
        g.level = data.groups[c.group].depth;
        set_bounds(g.bounds, c.bounds.center, c.bounds.radius);
    }
    groups.clear();
    groups.reserve(data.groups.size());
    for (const geometry::ClusterGroup& gr : data.groups) {
        gpu::Group g{};
        set_bounds(g.bounds, gr.simplified.center, gr.simplified.radius);
        g.error = gr.simplified.error;
        g.first_cluster = gr.first_cluster;
        g.cluster_count = gr.cluster_count;
        g.depth = gr.depth;
        groups.push_back(g);
    }
    nodes.clear();
    nodes.reserve(data.nodes.size());
    for (const geometry::ClusterNode& n : data.nodes) {
        gpu::Node g{};
        set_bounds(g.bounds, n.bounds.center, n.bounds.radius);
        g.error = n.bounds.error;
        g.group = n.group >= 0 ? static_cast<u32>(n.group) : gpu::k_no_group;
        g.child_offset = n.child_offset;
        g.child_count = n.child_count;
        nodes.push_back(g);
    }
    // The GPU walks one tree level per dispatch: find the deepest.
    tree_levels = 0;
    {
        std::vector<std::pair<u32, u32>> stack; // node, depth
        for (u32 r = 0; r < data.levels && r < data.nodes.size(); ++r) {
            stack.push_back({r, 0});
        }
        while (!stack.empty()) {
            const auto [node, depth] = stack.back();
            stack.pop_back();
            tree_levels = std::max(tree_levels, depth + 1);
            const geometry::ClusterNode& n = data.nodes[node];
            if (n.group < 0 && depth + 1 <= gpu::k_max_tree_levels) {
                for (u32 i = 0; i < n.child_count; ++i) {
                    stack.push_back({n.child_offset + i, depth + 1});
                }
            }
        }
    }
    if (tree_levels == 0 || tree_levels > gpu::k_max_tree_levels) {
        log_error("render", "a mesh's LOD tree is empty or deeper than 24 levels; mesh not added");
        return false;
    }
    return true;
}

} // namespace

// A mesh ready to be added: all that takes time by its size, done.
struct PreparedMesh {
    std::shared_ptr<const geometry::ClusterMesh> data;
    std::vector<gpu::Cluster> clusters;
    std::vector<gpu::Group> groups;
    std::vector<gpu::Node> nodes;
    u32 tree_levels = 0;
    float top = 0.0f;
    Vec3 box_center{};
    Vec3 box_half{-1.0f, -1.0f, -1.0f};
    std::shared_ptr<const GeometryStreamer::Layout> lay;
};

namespace {

// The box round a mesh's vertices (half x < 0: none, no finite vertex): every level's,
// coarse ones' too (simplifying keeps vertices where they are; merged leaf pieces' are added
// to the same list before this sees it).
void box_of(std::span<const geometry::Vertex> vertices, Vec3& center, Vec3& half) {
    Vec3 lo{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    Vec3 hi = -lo;
    bool any = false;
    for (const geometry::Vertex& v : vertices) {
        const Vec3 p = v.position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        any = true;
    }
    if (!any) {
        center = {};
        half = {-1.0f, -1.0f, -1.0f};
        return;
    }
    center = (lo + hi) * 0.5f;
    half = (hi - lo) * 0.5f;
}

} // namespace

float Renderer::mesh_top(MeshId mesh) const { return mesh < m_meshes.size() && m_meshes[mesh].live ? m_meshes[mesh].top : 0.0f; }

MeshId Renderer::add_mesh(geometry::ClusterMesh data) { return add_mesh(prepare_mesh(std::move(data))); }

std::shared_ptr<PreparedMesh> Renderer::prepare_mesh(geometry::ClusterMesh data, float top) {
    if (data.empty()) return nullptr;
    const std::shared_ptr<PreparedMesh> out = std::make_shared<PreparedMesh>();
    if (!describe_mesh(data, out->clusters, out->groups, out->nodes, out->tree_levels)) return nullptr;
    out->lay = GeometryStreamer::lay_out(data, out->clusters);
    if (!out->lay) return nullptr;
    for (const geometry::Vertex& v : data.vertices) {
        if (std::isfinite(v.position.y)) out->top = std::max(out->top, v.position.y);
    }
    if (std::isfinite(top)) out->top = top < 0.0f ? top : std::max(out->top, top);
    box_of(data.vertices, out->box_center, out->box_half);
    out->data = std::make_shared<const geometry::ClusterMesh>(std::move(data));
    return out;
}

MeshId Renderer::add_mesh(std::shared_ptr<PreparedMesh> prepared) {
    if (!prepared || m_meshes.size() >= k_no_mesh) return k_no_mesh;
    // A removed mesh's slot first (as add).
    const u32 id = m_free_meshes.empty() ? static_cast<u32>(m_meshes.size()) : m_free_meshes.back();
    if (!m_streamer->add(id, prepared->lay, false)) {
        free_later(std::move(prepared)); // (as any big mesh let go of: free_later.h)
        return k_no_mesh;
    }
    const auto upload = [this](std::span<const u8> bytes, const char* name) {
        rhi::BufferDesc desc;
        desc.usage = rhi::BufferUsage::shader_read;
        desc.size = std::max<u64>(bytes.size(), 4);
        desc.name = name;
        return m_device.create_buffer(desc, bytes);
    };
    Mesh mesh;
    mesh.clusters = upload(bytes_of(prepared->clusters), "mesh clusters");
    mesh.groups = upload(bytes_of(prepared->groups), "mesh cluster groups");
    mesh.nodes = upload(bytes_of(prepared->nodes), "mesh LOD tree");
    mesh.shared = std::make_shared<SharedBuffers>();
    mesh.shared->device = &m_device;
    mesh.shared->groups = mesh.groups;
    mesh.shared->nodes = mesh.nodes;
    if (!mesh.clusters.valid() || !mesh.groups.valid() || !mesh.nodes.valid()) {
        destroy(mesh);
        m_streamer->remove(id);
        log_error("render", "could not upload a mesh (out of GPU memory?)");
        return k_no_mesh;
    }
    mesh.tree_levels = prepared->tree_levels;
    mesh.top = prepared->top;
    mesh.box_center = prepared->box_center;
    mesh.box_half = prepared->box_half;
    mesh.data = std::move(prepared->data);
    mesh.live = true;
    if (id == m_meshes.size()) {
        m_meshes.push_back(std::move(mesh));
    } else {
        m_free_meshes.pop_back();
        m_voxels->id_reused(id); // (one replace_mesh removed, its copies not yet seen with the other)
        m_meshes[id] = std::move(mesh);
    }
    free_later(std::move(prepared)); // (its tables, megabytes of a big mesh's)
    ++m_meshes_version;
    return id;
}

MeshId Renderer::add_skinned_mesh(geometry::SkinnedClusterMesh skinned, u32 joints) {
    const geometry::ClusterMesh& data = skinned.mesh;
    if (data.empty() || joints == 0 || joints > k_max_skin_joints ||
        skinned.weights.size() != data.vertices.size()) {
        log_error("render", "a skinned mesh must have one weight per vertex and 1 to 1024 joints; not added");
        return k_no_mesh;
    }
    // The pose pass takes the shown depths as runs of clusters.
    bool ordered = data.levels >= 1 && data.levels <= gpu::k_max_tree_levels && data.nodes.size() >= data.levels &&
                   !data.groups.empty() && data.groups.back().depth + 1 == data.levels &&
                   data.groups.back().first_cluster + data.groups.back().cluster_count == data.clusters.size();
    for (usize g = 0; ordered && g < data.groups.size(); ++g) {
        const geometry::ClusterGroup& gr = data.groups[g];
        const u32 expected = g == 0 ? 0 : data.groups[g - 1].first_cluster + data.groups[g - 1].cluster_count;
        ordered = gr.first_cluster == expected && gr.depth < data.levels &&
                  (g == 0 || gr.depth >= data.groups[g - 1].depth);
    }
    if (!ordered) {
        log_error("render", "a skinned mesh's clusters must come group by group, depth by depth; not added");
        return k_no_mesh;
    }
    for (const geometry::SkinWeights& w : skinned.weights) {
        if (u32{w.weights[0]} + w.weights[1] + w.weights[2] + w.weights[3] != 255) {
            log_error("render", "a skinned mesh's vertex weights do not sum to 255; not added");
            return k_no_mesh;
        }
        for (usize k = 0; k < 4; ++k) {
            if (w.weights[k] != 0 && w.joints[k] >= joints) {
                log_error("render", "a skinned mesh's vertex is moved by a joint it does not have; not added");
                return k_no_mesh;
            }
        }
    }
    static_assert(gpu::k_morph_vertex_entries >= geometry::k_max_morph_targets);
    if (skinned.morphs.size() > geometry::k_max_morph_targets) {
        log_error("render", "a skinned mesh has more than " + std::to_string(geometry::k_max_morph_targets) +
                                       " morph targets; not added");
        return k_no_mesh;
    }
    {
        std::vector<u8> seen(data.vertices.size(), 0);
        for (const geometry::MorphTarget& t : skinned.morphs) {
            bool sound = true;
            for (const geometry::MorphDelta& d : t.deltas) {
                const Vec3& p = d.position;
                const Vec3& n = d.normal;
                // (Moves past a kilometre are no body's: refused, as their
                // bounds would cover everything.)
                if (d.vertex >= seen.size() || seen[d.vertex] != 0 || !(length(p) <= 1000.0f) ||
                    !(length(n) <= 1000.0f)) {
                    sound = false;
                    break;
                }
                seen[d.vertex] = 1;
            }
            for (const geometry::MorphDelta& d : t.deltas) {
                if (d.vertex < seen.size()) seen[d.vertex] = 0;
            }
            if (!sound) {
                log_error("render", "a skinned mesh's morph target moves a vertex out of range, twice, past a "
                                    "kilometre or by a number that is not finite; not added");
                return k_no_mesh;
            }
        }
    }
    return add(std::move(skinned.mesh), &skinned.weights, skinned.morphs.empty() ? nullptr : &skinned.morphs, joints);
}

u32 Renderer::morph_targets(MeshId id) const {
    return skinned(id) ? static_cast<u32>(m_meshes[id].skin->morph_weights.size()) : 0u;
}

void Renderer::fit_pose(Skin& skin, const geometry::Sphere& bounds) {
    const float morphs = morph_reach(skin.matrices, skin.shape->joint_spheres, skin.morph_weights, skin.shape->morph_max);
    skin.bounds = {bounds.center, bounds.radius + morphs};
    skin.reach = pose_reach(skin.matrices, skin.shape->joint_spheres) + morphs;
}

MeshId Renderer::add_skinned_copy(MeshId of) {
    if (!skinned(of) || m_meshes.size() >= k_no_mesh) {
        return k_no_mesh;
    }
    const u32 id = m_free_meshes.empty() ? static_cast<u32>(m_meshes.size()) : m_free_meshes.back();
    if (!m_streamer->add_copy(id, of)) {
        return k_no_mesh;
    }
    const Mesh& src = m_meshes[of];
    const Skin& from = *src.skin;
    Mesh mesh;
    mesh.data = src.data;
    mesh.shared = src.shared;
    mesh.bind_clusters = src.bind_clusters;
    mesh.groups = src.groups;
    mesh.nodes = src.nodes;
    mesh.tree_levels = src.tree_levels;
    mesh.top = src.top;
    mesh.skin = std::make_unique<Skin>();
    Skin& skin = *mesh.skin;
    skin.source = from.source;
    skin.morph_ranges = from.morph_ranges;
    skin.morph_entries = from.morph_entries;
    skin.joints = from.joints;
    skin.vertices = from.vertices;
    skin.shape = from.shape;
    skin.matrices.assign(usize{skin.joints} * 12, 0.0f); // until posed: the bind pose, the base shape
    for (u32 j = 0; j < skin.joints; ++j) {
        float* rows = skin.matrices.data() + usize{j} * 12;
        rows[0] = rows[5] = rows[10] = 1.0f;
    }
    skin.morph_weights.assign(skin.shape->morph_max.size(), 0.0f);
    fit_pose(skin, mesh.data->bounds);
    skin.posed_bounds = skin.bounds;
    // Its own clusters: their spheres are refit to its pose.
    rhi::BufferDesc desc;
    desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    desc.size = std::max<u64>(src.bind_clusters->size(), 4);
    desc.name = "skinned mesh clusters (copy)";
    mesh.clusters = m_device.create_buffer(desc, *src.bind_clusters);
    if (!mesh.clusters.valid()) {
        m_streamer->remove(id);
        log_error("render", "could not upload a skinned mesh's copy (out of GPU memory?)");
        return k_no_mesh;
    }
    mesh.live = true;
    m_skinned.push_back(id);
    if (id == m_meshes.size()) {
        m_meshes.push_back(std::move(mesh));
    } else {
        m_free_meshes.pop_back();
        m_voxels->id_reused(id); // (one replace_mesh removed, its copies not yet seen with the other)
        m_meshes[id] = std::move(mesh);
    }
    ++m_meshes_version;
    return id;
}

bool Renderer::skinned(MeshId id) const {
    return id < m_meshes.size() && m_meshes[id].live && m_meshes[id].skin != nullptr;
}

bool Renderer::set_pose(MeshId id, std::span<const Mat4> skin, const geometry::Sphere& bounds,
                        std::span<const float> morph_weights) {
    if (!skinned(id)) {
        return false;
    }
    Skin& s = *m_meshes[id].skin;
    if (skin.size() != s.joints || !std::isfinite(bounds.center.x) || !std::isfinite(bounds.center.y) ||
        !std::isfinite(bounds.center.z) || !std::isfinite(bounds.radius) || !(bounds.radius >= 0.0f)) {
        return false;
    }
    if (!morph_weights.empty() && morph_weights.size() != s.morph_weights.size()) {
        return false;
    }
    for (const float w : morph_weights) {
        if (!(std::fabs(w) <= k_max_morph_weight)) return false; // (NaN too)
    }
    for (const Mat4& m : skin) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                if (!std::isfinite(m.at(r, c))) {
                    return false;
                }
            }
        }
    }
    for (usize j = 0; j < skin.size(); ++j) {
        float* rows = s.matrices.data() + j * 12;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) {
                rows[r * 4 + c] = skin[j].at(r, c);
            }
        }
    }
    std::copy(morph_weights.begin(), morph_weights.end(), s.morph_weights.begin());
    fit_pose(s, bounds);
    ++s.version;
    return true;
}

MeshId Renderer::add(geometry::ClusterMesh data, const std::vector<geometry::SkinWeights>* weights,
                     const std::vector<geometry::MorphTarget>* morphs, u32 joints) {
    if (data.empty() || m_meshes.size() >= k_no_mesh) {
        return k_no_mesh;
    }
    std::vector<gpu::Cluster> clusters;
    std::vector<gpu::Group> groups;
    std::vector<gpu::Node> nodes;
    u32 tree_levels = 0;
    if (!describe_mesh(data, clusters, groups, nodes, tree_levels)) return k_no_mesh;

    Mesh mesh;
    const auto upload = [this](std::span<const u8> bytes, const char* name) {
        rhi::BufferDesc desc;
        desc.usage = rhi::BufferUsage::shader_read;
        desc.size = std::max<u64>(bytes.size(), 4);
        desc.name = name;
        return m_device.create_buffer(desc, bytes);
    };
    // A removed mesh's slot first, so meshes coming and going (terrain
    // tiles rebuilt) do not grow the mesh table every frame walks.
    const u32 id = m_free_meshes.empty() ? static_cast<u32>(m_meshes.size()) : m_free_meshes.back();
    if (!m_streamer->add(id, data, clusters, weights != nullptr)) {
        return k_no_mesh;
    }
    // A skinned mesh's source: its vertices at bind, cluster by cluster in
    // the order the pool has them (skin.slang poses them into it).
    std::vector<gpu::SkinVertex> source;
    // Its morphs: each vertex's moves, vertex by vertex (`first` per mesh
    // vertex, plus the end), and per source vertex where its are.
    std::vector<gpu::MorphEntry> morph_entries;
    std::vector<u32> morph_first;
    std::vector<gpu::MorphRange> morph_ranges;
    if (morphs != nullptr) {
        morph_first.assign(data.vertices.size() + 1, 0);
        for (const geometry::MorphTarget& t : *morphs) {
            for (const geometry::MorphDelta& d : t.deltas) ++morph_first[d.vertex + 1];
        }
        for (usize v = 0; v < data.vertices.size(); ++v) morph_first[v + 1] += morph_first[v];
        morph_entries.resize(morph_first.back());
        std::vector<u32> at(morph_first.begin(), morph_first.end() - 1);
        const auto snorm10 = [](float x) {
            const float c = std::clamp(x / gpu::k_morph_normal_range, -1.0f, 1.0f);
            return static_cast<u32>(static_cast<i32>(std::lround(c * 511.0f))) & 0x3FFu;
        };
        for (u32 t = 0; t < morphs->size(); ++t) {
            for (const geometry::MorphDelta& d : (*morphs)[t].deltas) {
                gpu::MorphEntry& e = morph_entries[at[d.vertex]++];
                e.position[0] = d.position.x;
                e.position[1] = d.position.y;
                e.position[2] = d.position.z;
                e.normal = snorm10(d.normal.x) | (snorm10(d.normal.y) << 10) | (snorm10(d.normal.z) << 20);
                e.target = t;
            }
        }
    }
    if (weights != nullptr) {
        ClusterPacking packing;
        for (u32 ci = 0; ci < data.clusters.size(); ++ci) {
            packing.pack(data, ci);
            clusters[ci].skin_first = static_cast<u32>(source.size());
            for (const u32 v : packing.order) {
                if (morphs != nullptr) morph_ranges.push_back({morph_first[v], morph_first[v + 1] - morph_first[v]});
                const geometry::PackedVertex p = geometry::pack_vertex(data.vertices[v]);
                const geometry::SkinWeights& w = (*weights)[v];
                gpu::SkinVertex out{};
                std::copy_n(p.position, 3, out.position);
                out.normal = p.normal;
                out.tangent = p.tangent;
                for (usize k = 0; k < 4; ++k) {
                    out.joints[k] = w.weights[k] != 0 ? w.joints[k] : u16{0};
                    out.weights[k] = w.weights[k];
                }
                source.push_back(out);
            }
        }
        mesh.skin = std::make_unique<Skin>();
        mesh.skin->joints = joints;
        // Each joint's sphere around the bind vertices it moves: a box,
        // then the farthest from its centre.
        const std::shared_ptr<SkinShape> shape = std::make_shared<SkinShape>();
        mesh.skin->shape = shape;
        std::vector<float>& spheres = shape->joint_spheres;
        std::vector<Vec3> lo(joints, Vec3{1e30f, 1e30f, 1e30f}), hi(joints, Vec3{-1e30f, -1e30f, -1e30f});
        for (usize v = 0; v < data.vertices.size(); ++v) {
            const Vec3 p = data.vertices[v].position;
            for (usize k = 0; k < 4; ++k) {
                if ((*weights)[v].weights[k] == 0) continue;
                const u32 j = (*weights)[v].joints[k];
                lo[j] = Vec3{std::min(lo[j].x, p.x), std::min(lo[j].y, p.y), std::min(lo[j].z, p.z)};
                hi[j] = Vec3{std::max(hi[j].x, p.x), std::max(hi[j].y, p.y), std::max(hi[j].z, p.z)};
            }
        }
        spheres.assign(usize{joints} * 4, 0.0f);
        for (u32 j = 0; j < joints; ++j) {
            const bool any = lo[j].x <= hi[j].x;
            const Vec3 c = any ? (lo[j] + hi[j]) * 0.5f : Vec3{};
            spheres[j * 4 + 0] = c.x;
            spheres[j * 4 + 1] = c.y;
            spheres[j * 4 + 2] = c.z;
            spheres[j * 4 + 3] = any ? 0.0f : -1.0f;
        }
        for (usize v = 0; v < data.vertices.size(); ++v) {
            const Vec3 p = data.vertices[v].position;
            for (usize k = 0; k < 4; ++k) {
                if ((*weights)[v].weights[k] == 0) continue;
                float* s = spheres.data() + usize{(*weights)[v].joints[k]} * 4;
                s[3] = std::max(s[3], length(p - Vec3{s[0], s[1], s[2]}));
            }
        }
        for (u32 j = 0; j < joints; ++j) {
            float& r = spheres[j * 4 + 3];
            if (r >= 0.0f) r = r * 1.0001f + 1e-6f; // a hair over, for rounding
        }
        shape->depth_first.assign(data.levels + 1, static_cast<u32>(data.clusters.size()));
        for (u32 g = static_cast<u32>(data.groups.size()); g-- > 0;) {
            shape->depth_first[data.groups[g].depth] = data.groups[g].first_cluster;
        }
        for (u32 d = data.levels; d-- > 0;) { // a depth without groups starts where the next does
            shape->depth_first[d] = std::min(shape->depth_first[d], shape->depth_first[d + 1]);
        }
        for (const geometry::ClusterGroup& g : data.groups) {
            if (!geometry::is_root_group(g)) continue;
            std::vector<std::array<u32, 3>>& runs = shape->terminal_runs;
            if (!runs.empty() && runs.back()[1] == g.first_cluster) {
                runs.back()[1] += g.cluster_count; // (groups come depth by depth: the run's first is its finest)
            } else {
                runs.push_back({g.first_cluster, g.first_cluster + g.cluster_count, g.depth});
            }
        }
        shape->depth_lod = depth_bounds(data);
        if (joints <= k_skin_ball_joints) {
            std::vector<u16> vertex_joints(data.vertices.size() * 4);
            std::vector<u8> vertex_weights(data.vertices.size() * 4);
            for (usize v = 0; v < data.vertices.size(); ++v) {
                for (usize k = 0; k < 4; ++k) {
                    vertex_joints[v * 4 + k] = static_cast<u16>((*weights)[v].joints[k]);
                    vertex_weights[v * 4 + k] = static_cast<u8>((*weights)[v].weights[k]);
                }
            }
            // (Cluster by cluster: each one's triangles are its own run of the indices.)
            std::vector<u32> triangles;
            triangles.reserve(data.indices.size());
            for (const geometry::Cluster& c : data.clusters) {
                const usize end = std::min<usize>(usize{c.first_index} + usize{c.triangle_count} * 3, data.indices.size());
                for (usize i = c.first_index; i < end; ++i) triangles.push_back(data.indices[i]);
            }
            joints_beside(vertex_joints, vertex_weights, triangles, joints, shape->beside_first, shape->beside);
        }
        if (morphs != nullptr) {
            for (const geometry::MorphTarget& t : *morphs) {
                float most = 0.0f;
                for (const geometry::MorphDelta& d : t.deltas) most = std::max(most, length(d.position));
                shape->morph_max.push_back(most);
            }
            if (joints <= k_skin_ball_joints) {
                std::vector<u8> on(joints, 0);
                shape->morph_joints_first.push_back(0u);
                for (const geometry::MorphTarget& t : *morphs) {
                    std::fill(on.begin(), on.end(), u8{0});
                    for (const geometry::MorphDelta& d : t.deltas) {
                        if (d.vertex >= data.vertices.size()) continue;
                        for (usize k = 0; k < 4; ++k) {
                            const u32 j = (*weights)[d.vertex].joints[k];
                            if ((*weights)[d.vertex].weights[k] != 0 && j < joints) on[j] = 1;
                        }
                    }
                    for (u32 j = 0; j < joints; ++j) {
                        if (on[j] != 0) shape->morph_joints.push_back(j);
                    }
                    shape->morph_joints_first.push_back(static_cast<u32>(shape->morph_joints.size()));
                }
            }
        }
        // Until posed: the identity (the bind pose), the base shape.
        mesh.skin->matrices.assign(usize{joints} * 12, 0.0f);
        for (u32 j = 0; j < joints; ++j) {
            float* rows = mesh.skin->matrices.data() + usize{j} * 12;
            rows[0] = rows[5] = rows[10] = 1.0f;
        }
        mesh.skin->morph_weights.assign(shape->morph_max.size(), 0.0f);
        fit_pose(*mesh.skin, data.bounds);
        mesh.skin->posed_bounds = mesh.skin->bounds;
        mesh.skin->source = upload(bytes_of(source), "skinned mesh source");
        mesh.skin->vertices = static_cast<u32>(source.size());
        if (!morph_entries.empty()) { // (targets that move nothing need nothing on the GPU)
            mesh.skin->morph_ranges = upload(bytes_of(morph_ranges), "skinned mesh morph ranges");
            mesh.skin->morph_entries = upload(bytes_of(morph_entries), "skinned mesh morph moves");
        }
        const std::span<const u8> laid_out = bytes_of(clusters);
        mesh.bind_clusters = std::make_shared<const std::vector<u8>>(laid_out.begin(), laid_out.end());
    }
    if (weights != nullptr) {
        // Its clusters' spheres are refit to every pose.
        rhi::BufferDesc desc;
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.size = std::max<u64>(clusters.size() * sizeof(gpu::Cluster), 4);
        desc.name = "skinned mesh clusters";
        mesh.clusters = m_device.create_buffer(desc, bytes_of(clusters));
    } else {
        mesh.clusters = upload(bytes_of(clusters), "mesh clusters");
    }
    mesh.groups = upload(bytes_of(groups), "mesh cluster groups");
    mesh.nodes = upload(bytes_of(nodes), "mesh LOD tree");
    mesh.shared = std::make_shared<SharedBuffers>();
    mesh.shared->device = &m_device;
    mesh.shared->groups = mesh.groups;
    mesh.shared->nodes = mesh.nodes;
    mesh.shared->source = mesh.skin != nullptr ? mesh.skin->source : rhi::BufferHandle{};
    const bool morphed = mesh.skin != nullptr && morphs != nullptr && !morph_entries.empty();
    if (morphed) {
        mesh.shared->morph_ranges = mesh.skin->morph_ranges;
        mesh.shared->morph_entries = mesh.skin->morph_entries;
    }
    for (const rhi::BufferHandle b : {mesh.clusters, mesh.groups, mesh.nodes,
                                      mesh.skin != nullptr ? mesh.skin->source : mesh.nodes,
                                      morphed ? mesh.skin->morph_ranges : mesh.nodes,
                                      morphed ? mesh.skin->morph_entries : mesh.nodes}) {
        if (!b.valid()) {
            destroy(mesh);
            m_streamer->remove(id);
            log_error("render", "could not upload a mesh (out of GPU memory?)");
            return k_no_mesh;
        }
    }
    mesh.tree_levels = tree_levels;
    mesh.top = 0.0f;
    for (const geometry::Vertex& v : data.vertices) {
        if (std::isfinite(v.position.y)) mesh.top = std::max(mesh.top, v.position.y);
    }
    box_of(data.vertices, mesh.box_center, mesh.box_half);
    mesh.data = std::make_shared<const geometry::ClusterMesh>(std::move(data));
    mesh.live = true;
    if (mesh.skin != nullptr) {
        m_skinned.push_back(id);
    }
    if (id == m_meshes.size()) {
        m_meshes.push_back(std::move(mesh));
    } else {
        m_free_meshes.pop_back();
        m_voxels->id_reused(id); // (one replace_mesh removed, its copies not yet seen with the other)
        m_meshes[id] = std::move(mesh);
    }
    ++m_meshes_version;
    return id;
}

// Groups of meshes came to show: the pages that drew what stood in for them are drawn again.
// (Skinned meshes are posed again for them, and their shadows follow the pose.)
void Renderer::follow_shown_groups(bool shadows_on) {
    const std::vector<GeometryStreamer::Shown>& shown = m_streamer->take_shown();
    if (!shadows_on) {
        return; // (all is drawn again when shadows return)
    }
    // (The streamer's frame numbers, as update was given them this frame.)
    const u64 now = m_device.frames_completed() + 1;
    for (const GeometryStreamer::Shown& g : shown) {
        if (g.mesh < m_meshes.size() && m_meshes[g.mesh].live && m_meshes[g.mesh].skin == nullptr) {
            // Pages drawn before the groups last went held them: only those drawn since (and a
            // frame or two more, for the clocks' step) are redrawn.
            const u64 within = g.since == 0 || g.since > now ? ~u64{0} : now - g.since + 2;
            m_shadows->finer(g.mesh, g.error, m_shadow_detail, within); // (lod_error_of the frame's settings)
        }
    }
}

Renderer::LiveCounts Renderer::live_counts() const {
    LiveCounts out;
    out.meshes = static_cast<u32>(m_meshes.size() - std::min(m_free_meshes.size(), m_meshes.size()));
    out.skinned = static_cast<u32>(m_skinned.size());
    out.textures = static_cast<u32>(m_textures.size() - std::min(m_free_textures.size(), m_textures.size()));
    return out;
}

void Renderer::remove_mesh(MeshId id) {
    if (id >= m_meshes.size() || std::find(m_builtin.begin(), m_builtin.end(), id) != m_builtin.end()) {
        return;
    }
    if (!m_meshes[id].live) {
        return; // removed already
    }
    if (const Skin* skin = m_meshes[id].skin.get(); skin != nullptr) {
        m_skinned.erase(std::find(m_skinned.begin(), m_skinned.end(), id));
        // Its shadow where the pose had it (shadow tracking sees only the
        // bind sphere go). With shadows off, all is redrawn when they return.
        if (skin->shadow_known && m_shadows_on) {
            const DVec3 past{skin->shadow_past, skin->shadow_past, skin->shadow_past};
            m_shadows->invalidate(skin->shadow_min - past, skin->shadow_max + past);
        }
    }
    // An assembly it is the far mesh or a part of is a plain mesh no more (the id is handed out again).
    remove_assembly(id);
    for (usize k = m_assemblies.size(); k-- > 0;) {
        const std::vector<MeshId>& parts = m_assemblies[k].parts;
        if (std::find(parts.begin(), parts.end(), id) != parts.end()) remove_assembly(m_assemblies[k].far);
    }
    destroy(m_meshes[id]); // the slot stays, empty, until a new mesh takes it
    m_streamer->remove(id);
    if (!m_replacing) m_voxels->forget_mesh(id); // (replace_mesh: its copy's cuts go when the instance takes the other)
    m_shadows->forget_mesh(id); // (what takes the id next may have its bounds: its casters are redrawn)
    m_free_meshes.push_back(id);
    ++m_meshes_version;
}

void Renderer::replace_mesh(MeshId mesh, MeshId with) {
    const auto live = [&](MeshId id) {
        return id < m_meshes.size() && m_meshes[id].live && std::find(m_builtin.begin(), m_builtin.end(), id) == m_builtin.end();
    };
    if (mesh == with || !live(mesh) || !live(with) || m_meshes[mesh].skin != nullptr || m_meshes[with].skin != nullptr) {
        remove_mesh(mesh);
        return;
    }
    m_voxels->stands_for(with, mesh);
    m_shadows->stands_for(with, mesh);
    m_replacing = true;
    remove_mesh(mesh);
    m_replacing = false;
}

TextureId Renderer::add_texture(const rhi::TextureDesc& desc, std::span<const u8> contents) {
    return add_texture(desc, contents, 0);
}

TextureId Renderer::add_texture(const rhi::TextureDesc& desc, std::span<const u8> contents, u32 first_mip) {
    const char* problem = rhi::texture_desc_problem(desc);
    if (problem == nullptr && (desc.array || desc.layers != 1 || desc.usage != rhi::TextureUsage::sampled)) {
        problem = "a material texture is one sampled layer, not an array";
    }
    if (problem == nullptr && first_mip > coarsest_first_mip(desc)) {
        problem = "a streamed texture starts past its coarsest level";
    }
    rhi::TextureDesc part = texture_from_mip(desc, first_mip);
    if (problem == nullptr) {
        problem = contents.empty() ? "a material texture is made with its contents"
                                   : rhi::texture_contents_problem(part, contents.size());
    }
    if (problem == nullptr && m_free_textures.empty() && m_textures.size() >= k_texture_slot_mask) {
        problem = "too many textures";
    }
    if (problem != nullptr) {
        log_error("render", std::string("texture refused: ") + problem);
        return k_no_texture;
    }
    part.name = "material texture";
    const rhi::TextureHandle handle = m_device.create_texture(part, contents);
    if (!handle.valid()) {
        return k_no_texture; // the device logged why
    }
    u32 slot = 0;
    if (!m_free_textures.empty()) {
        slot = m_free_textures.back();
        m_free_textures.pop_back();
    } else {
        slot = static_cast<u32>(m_textures.size());
        m_textures.emplace_back();
    }
    TextureSlot& t = m_textures[slot];
    t.handle = handle;
    t.descriptor = m_device.read_descriptor(handle);
    t.srgb = is_srgb(desc.format);
    t.desc = desc;
    t.desc.name = "material texture"; // (the caller's name may not outlive the call)
    t.first_mip = first_mip;
    t.target = first_mip;
    t.bytes = rhi::texture_bytes(part);
    t.wanted_now = k_unseen;
    t.wanted_before = k_unseen;
    m_texture_bytes += t.bytes;
    return slot | (t.generation << k_texture_slot_bits);
}

const Renderer::TextureSlot* Renderer::texture_slot(TextureId id) const {
    const u32 slot = id & k_texture_slot_mask;
    if (id == k_no_texture || slot >= m_textures.size()) {
        return nullptr;
    }
    const TextureSlot& t = m_textures[slot];
    return t.handle.valid() && t.generation == (id >> k_texture_slot_bits) ? &t : nullptr;
}

Renderer::TextureSlot* Renderer::texture_slot(TextureId id) {
    return const_cast<TextureSlot*>(std::as_const(*this).texture_slot(id));
}

void Renderer::release_texture_change(TextureSlot& t) {
    m_device.destroy(t.next); // (deferred past frames in flight, which may have copied into it)
    t.next = {};
    std::vector<u8>().swap(t.levels);
    t.written = 0;
    t.target = t.first_mip;
}

void Renderer::remove_texture(TextureId id) {
    TextureSlot* t = texture_slot(id);
    if (t == nullptr) {
        return;
    }
    release_texture_change(*t);
    m_device.destroy(t->handle); // deferred by the device past frames in flight
    m_texture_bytes -= t->bytes;
    t->handle = {};
    t->descriptor = rhi::k_no_descriptor;
    t->bytes = 0;
    t->generation = t->generation + 1 >= k_texture_generations ? 1 : t->generation + 1;
    m_free_textures.push_back(id & k_texture_slot_mask);
}

void Renderer::set_terrain_paint_grid(double tile_size, u32 samples) {
    if (!(tile_size > 0.0) || !std::isfinite(tile_size) || samples == 0 || samples > 4096) {
        log_warning("render", "set_terrain_paint_grid: tiles must be over 0 m and 1 to 4096 samples a side");
        return;
    }
    m_paint->set_grid(tile_size, samples);
}

bool Renderer::set_terrain_paint(i32 tile_x, i32 tile_z, std::vector<u8> weights) {
    return m_paint->set(tile_x, tile_z, std::move(weights));
}

bool Renderer::copy_terrain_paint(i32 tile_x, i32 tile_z, std::span<const u8> weights) {
    return m_paint->set_copy(tile_x, tile_z, weights);
}

void Renderer::clear_terrain_paint() { m_paint->clear(); }

usize Renderer::terrain_paint_tiles() const { return m_paint->tiles(); }

usize Renderer::terrain_paint_waiting() const { return m_paint->waiting(); }

void Renderer::set_foliage_ground_grid(double tile_size, u32 samples) {
    if (!(tile_size > 0.0) || !std::isfinite(tile_size) || samples == 0 || samples > 4096) {
        log_warning("render", "set_foliage_ground_grid: tiles must be over 0 m and 1 to 4096 samples a side");
        return;
    }
    m_foliage_heights->set_grid(tile_size, samples);
    m_foliage_crush->set_grid(tile_size, k_foliage_crush_side);
    m_foliage_mask->set_grid(tile_size, k_foliage_mask_side);
}

bool Renderer::set_foliage_heights(i32 tile_x, i32 tile_z, std::vector<float> heights) {
    std::vector<u8> bytes(heights.size() * 4);
    if (!heights.empty()) std::memcpy(bytes.data(), heights.data(), bytes.size());
    return m_foliage_heights->set(tile_x, tile_z, std::move(bytes));
}

bool Renderer::set_foliage_crush(i32 tile_x, i32 tile_z, std::span<const u32> texels) {
    std::vector<u8> bytes(texels.size() * 4);
    if (!texels.empty()) std::memcpy(bytes.data(), texels.data(), bytes.size());
    return m_foliage_crush->set(tile_x, tile_z, std::move(bytes));
}

bool Renderer::set_foliage_mask(i32 tile_x, i32 tile_z, std::vector<u16> texels) {
    std::vector<u8> bytes(texels.size() * sizeof(u16));
    if (!texels.empty()) std::memcpy(bytes.data(), texels.data(), bytes.size());
    return m_foliage_mask->set(tile_x, tile_z, std::move(bytes));
}

void Renderer::clear_foliage_ground() {
    m_foliage_heights->clear();
    m_foliage_crush->clear();
    m_foliage_mask->clear();
}

usize Renderer::foliage_ground_waiting() const {
    return m_foliage_heights->waiting() + m_foliage_crush->waiting() + m_foliage_mask->waiting();
}

const rhi::TextureDesc* Renderer::texture(TextureId id) const {
    const TextureSlot* t = texture_slot(id);
    return t != nullptr ? &t->desc : nullptr;
}

void Renderer::queue_texture_change(u32 slot) {
    // Once: a slot already waiting (even from a texture since removed, its
    // slot reused) keeps its place.
    if (!m_textures[slot].queued) {
        m_textures[slot].queued = true;
        m_texture_changes.push_back(slot);
    }
}

bool Renderer::stream_texture(TextureId id, u32 first_mip, std::vector<u8> levels) {
    TextureSlot* t = texture_slot(id);
    const char* problem = nullptr;
    if (t == nullptr) {
        problem = "an unknown texture";
    } else if (first_mip >= t->first_mip) {
        problem = "levels no finer than those it has";
    } else if (levels.size() != rhi::level_offset(t->desc, t->first_mip) - rhi::level_offset(t->desc, first_mip)) {
        problem = "the levels do not fit the texture";
    }
    if (problem != nullptr) {
        log_error("render", std::string("texture levels refused: ") + problem);
        return false;
    }
    release_texture_change(*t);
    t->target = first_mip;
    t->levels = std::move(levels);
    queue_texture_change(id & k_texture_slot_mask);
    return true;
}

bool Renderer::trim_texture(TextureId id, u32 first_mip) {
    TextureSlot* t = texture_slot(id);
    if (t == nullptr || first_mip < t->first_mip || first_mip > coarsest_first_mip(t->desc)) {
        return false;
    }
    release_texture_change(*t);
    if (first_mip != t->first_mip) {
        t->target = first_mip;
        queue_texture_change(id & k_texture_slot_mask);
    }
    return true;
}

std::optional<TextureResidency> Renderer::texture_residency(TextureId id) const {
    const TextureSlot* t = texture_slot(id);
    if (t == nullptr) {
        return std::nullopt;
    }
    TextureResidency r;
    r.first_mip = t->first_mip;
    r.target_mip = t->target;
    const u8 wanted = std::min(t->wanted_now, t->wanted_before);
    r.wanted_mip = wanted == k_unseen ? TextureResidency::k_not_seen : wanted;
    r.bytes = t->bytes;
    return r;
}

void Renderer::change_textures() {
    u64 budget = std::max<u64>(m_desc.texture_stream_bytes_per_frame, 1);
    u32 creations = std::max(m_desc.texture_changes_per_frame, 1u);
    bool wrote = false;
    // A finished (or given up) change leaves its texture as it now is.
    const auto swap_in = [this](TextureSlot& t, rhi::TextureHandle handle, u32 first_mip) {
        m_device.destroy(t.handle);
        m_texture_bytes -= t.bytes;
        t.handle = handle;
        t.descriptor = m_device.read_descriptor(handle);
        t.first_mip = first_mip;
        t.bytes = rhi::texture_bytes(texture_from_mip(t.desc, first_mip));
        m_texture_bytes += t.bytes;
        if (t.next == handle) {
            t.next = {};
        }
        release_texture_change(t);
    };
    const auto pop_change = [this] {
        m_textures[m_texture_changes.front()].queued = false;
        m_texture_changes.pop_front();
    };
    while (!m_texture_changes.empty()) {
        TextureSlot& t = m_textures[m_texture_changes.front()];
        if (!t.handle.valid() || t.target == t.first_mip) {
            pop_change(); // removed or given up
            continue;
        }
        if (t.target > t.first_mip) {
            // Coarser: the levels it keeps, copied into a smaller texture.
            if (creations == 0) {
                break;
            }
            --creations;
            rhi::TextureDesc part = texture_from_mip(t.desc, t.target);
            part.name = "material texture";
            const rhi::TextureHandle handle = m_device.create_texture(part);
            if (handle.valid() && m_device.copy_texture_levels(handle, 0, t.handle, t.target - t.first_mip, part.mips)) {
                swap_in(t, handle, t.target);
            } else {
                m_device.destroy(handle);
                release_texture_change(t); // (logged by the device)
            }
            pop_change();
            continue;
        }
        // Finer: a texture from the target down, the levels it has copied
        // in at once, the new ones a row of blocks at a time.
        if (!t.next.valid()) {
            if (creations == 0) {
                break;
            }
            --creations;
            rhi::TextureDesc part = texture_from_mip(t.desc, t.target);
            part.name = "material texture";
            t.next = m_device.create_texture(part);
            if (!t.next.valid() || !m_device.copy_texture_levels(t.next, t.first_mip - t.target, t.handle, 0,
                                                                  t.desc.mips - t.first_mip)) {
                release_texture_change(t);
                pop_change();
                continue;
            }
        }
        bool failed = false;
        while (t.written < t.levels.size()) {
            // The level (and row) the next byte is in.
            u32 level = t.target;
            u64 start = 0;
            u64 size = 0;
            for (; level < t.first_mip; ++level) {
                size = rhi::level_bytes(t.desc.format, std::max(t.desc.width >> level, 1u),
                                        std::max(t.desc.height >> level, 1u));
                if (t.written < start + size) {
                    break;
                }
                start += size;
            }
            const u64 row = rhi::level_row_bytes(t.desc.format, std::max(t.desc.width >> level, 1u));
            const u64 rows_left = (start + size - t.written) / row;
            u64 rows = std::min(rows_left, budget / row);
            if (rows == 0 && !wrote) {
                rows = 1; // a row a frame at least, whatever the budget
            }
            if (rows == 0) {
                break;
            }
            const auto first_row = static_cast<u32>((t.written - start) / row);
            const std::span<const u8> bytes(t.levels.data() + t.written, static_cast<usize>(rows * row));
            if (!m_device.write_texture(t.next, level - t.target, first_row, bytes)) {
                failed = true;
                break;
            }
            wrote = true;
            t.written += rows * row;
            budget -= std::min(budget, rows * row);
            m_texture_streamed += rows * row;
        }
        if (failed) {
            release_texture_change(t);
            pop_change();
            continue;
        }
        if (t.written < t.levels.size()) {
            break; // the budget is spent: on next frame
        }
        swap_in(t, t.next, t.target);
        pop_change();
    }
}

void Renderer::note_wanted(TextureId id, u32 q) {
    TextureSlot* t = texture_slot(id);
    if (t == nullptr) {
        return;
    }
    // The level drawn about one texel to a pixel: the side 2^q needed.
    const u32 top = static_cast<u32>(std::bit_width(std::max(t->desc.width, t->desc.height))) - 1;
    const u32 level = std::min(q >= top ? 0u : top - q, t->desc.mips - 1);
    t->wanted_now = std::min(t->wanted_now, static_cast<u8>(std::min(level, 254u)));
}

void Renderer::read_texture_feedback() {
    const u64 now = m_device.frames_completed();
    // A new window: this one's become the last's.
    // (Two or more windows on, with no render() between: neither holds.)
    if (now / k_feedback_window != m_feedback_window) {
        const bool skipped = now / k_feedback_window > m_feedback_window + 1;
        m_feedback_window = now / k_feedback_window;
        for (TextureSlot& t : m_textures) {
            t.wanted_before = skipped ? k_unseen : t.wanted_now;
            t.wanted_now = k_unseen;
        }
    }
    u32 best = 3;
    for (u32 i = 0; i < 3; ++i) {
        const u64 tag = m_feedback_frame[i];
        if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now &&
            (best == 3 || tag > m_feedback_frame[best])) {
            best = i;
        }
    }
    // (Nor one from before the last window: older than the windows hold.)
    if (best == 3 || m_feedback_frame[best] == m_feedback_taken ||
        m_feedback_frame[best] / k_feedback_window + 1 < m_feedback_window) {
        return;
    }
    m_feedback_taken = m_feedback_frame[best];
    const u8* bytes = m_device.mapped(m_feedback_readback[best]);
    if (bytes == nullptr) {
        return;
    }
    for (const FeedbackMaterial& m : m_feedback_materials[best]) {
        u32 value = 0;
        std::memcpy(&value, bytes + usize{m.material} * 4, 4);
        if (value == 0) {
            continue; // not drawn (or not in a sampled pixel this frame)
        }
        for (const TextureId id : m.textures) {
            note_wanted(id, value - 1);
        }
        for (const TextureId id : m.hair) {
            note_wanted(id, value - 1);
        }
        note_wanted(m.detail, value - 1 + m.detail_levels);
        note_wanted(m.displacement, value - 1);
    }
}

bool Renderer::mesh_ready(MeshId id) const {
    return id < m_meshes.size() && m_meshes[id].live && m_streamer->ready(id);
}

u32 Renderer::set_far_tiles(std::span<const FarTile> set, std::span<const FarTileKey> removed) {
    return m_voxels->set_far_tiles(set, removed);
}

void Renderer::clear_far_tiles() { m_voxels->clear_far_tiles(); }

u32 Renderer::far_tiles() const { return m_voxels->far_tiles(); }

const geometry::ClusterMesh* Renderer::mesh(MeshId id) const {
    return id < m_meshes.size() && m_meshes[id].live ? m_meshes[id].data.get() : nullptr;
}

std::shared_ptr<const geometry::ClusterMesh> Renderer::shared_mesh(MeshId id) const {
    return id < m_meshes.size() && m_meshes[id].live ? m_meshes[id].data : nullptr;
}

std::vector<VoxelProbeLevel> Renderer::probe_voxels(const DVec3& position) const {
    std::vector<VoxelProbeLevel> out;
    for (u32 level = 0; level < m_voxels->levels(); ++level) {
        out.push_back({level, m_voxels->clipmap().voxel_size(level), to_string(m_voxels->probe(level, position))});
    }
    return out;
}

MeshId Renderer::builtin(BuiltinMesh mesh) const { return m_builtin[static_cast<usize>(mesh)]; }

Mat4 Renderer::view_projection(const View& view, float aspect) {
    const float fov = degrees_to_radians(std::clamp(view.vertical_fov_degrees, 1.0f, 170.0f));
    const float near_plane = std::max(view.near_plane, 1e-4f);
    return perspective_reverse_z(fov, aspect, near_plane) * view_from_orientation(view.orientation);
}

u64 Renderer::target_bytes() const {
    u64 bytes = 0;
    const auto add = [&](std::span<const rhi::TextureHandle> textures) {
        for (const rhi::TextureHandle t : textures) {
            if (const rhi::TextureDesc* desc = m_device.describe(t); desc != nullptr) bytes += rhi::texture_bytes(*desc);
        }
    };
    const rhi::TextureHandle own[] = {
        m_depth, m_vis, m_color, m_edges, m_weights, m_radiance, m_gloss, m_fallback, m_scene, m_super, m_vis_samples, m_depth_samples,
        m_sample_groups, m_dof, m_local_grid, m_local_blur, m_ao_raw, m_ao, m_near_albedo, m_near_raw, m_near, m_bounce_light, m_sun_shadow, m_far_light, m_contact, m_occlusion, m_terrain_surface, m_terrain_normal,
        m_particle_accum, m_particle_reveal, m_particle_light, m_water_light, m_water_depth, m_glass_vis, m_glass_depth, m_glass_light, m_glass_far_vis, m_glass_far_depth,
        m_hair_depth, m_hair_accum, m_hair_reveal, m_hair_light, m_clouds_a, m_clouds_b, m_clouds_raw, m_clouds_raw_b};
    add(own);
    add(m_bloom_downs);
    add(m_bloom_ups);
    add(m_subsurface);
    for (const MirrorTargets& t : m_mirror_targets) {
        const rhi::TextureHandle mirror[] = {t.vis, t.depth, t.radiance};
        add(mirror);
    }
    for (const rhi::BufferHandle b : {m_hzb, m_edge_surfaces}) {
        if (const rhi::BufferDesc* desc = m_device.describe(b); desc != nullptr) bytes += desc->size;
    }
    return bytes;
}

u64 Renderer::target_bytes(u32 width, u32 height) const {
    if (m_width == 0 || m_height == 0) return 0;
    const double super = static_cast<double>(std::max(m_super_scale, 1.0f));
    const double pixels = static_cast<double>(m_width) * static_cast<double>(m_height);
    return static_cast<u64>(static_cast<double>(target_bytes()) * (static_cast<double>(width) * static_cast<double>(height) * super * super / pixels));
}

bool Renderer::ensure_targets(u32 width, u32 height, bool super, bool hdr) {
    const bool kept = m_super.valid() == super && m_depth.valid() && m_vis.valid() && m_hzb.valid() && m_color.valid() &&
                      m_edges.valid() && m_weights.valid() && m_radiance.valid() && m_gloss.valid() &&
                      m_fallback.valid() && m_scene.valid() && m_width == width && m_height == height;
    if (kept && m_targets_hdr == hdr) {
        return true;
    }
    if (kept) {
        // Only the screen's kind changed (HDR switched, or a screenshot's
        // sRGB target): the two images that take the target's format alone
        // are made again; the rest, and what was learnt (exposure,
        // occlusion), stay.
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = hdr ? rhi::Format::rgb10a2_unorm : rhi::Format::rgba8_srgb;
        desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        m_device.destroy(m_color);
        desc.name = "shaded image";
        m_color = m_device.create_texture(desc);
        if (super) {
            m_device.destroy(m_super);
            desc.name = "supersampled image";
            m_super = m_device.create_texture(desc);
        }
        m_targets_hdr = hdr;
        if (m_color.valid() && (!super || m_super.valid())) {
            return true;
        }
        // (Out of memory: everything made again below.)
    }
    m_device.destroy(m_depth);
    m_device.destroy(m_vis);
    m_device.destroy(m_hzb);
    for (rhi::BufferHandle& b : m_light_depth_readback) {
        m_device.destroy(b); // (deferred by the device until the GPU is done with it)
        b = {};
    }
    for (u64& tag : m_light_depth_frame) tag = ~u64{0};
    m_light_depth->valid = false;
    m_light_depth_taken = ~u64{0};
    m_device.destroy(m_color);
    m_device.destroy(m_edges);
    m_device.destroy(m_weights);
    m_device.destroy(m_radiance);
    m_device.destroy(m_gloss);
    m_device.destroy(m_fallback);
    m_device.destroy(m_scene);
    m_device.destroy(m_super);
    m_super = {};
    for (rhi::TextureHandle* t : {&m_vis_samples, &m_depth_samples, &m_sample_groups}) {
        m_device.destroy(*t); // the frame's size: made again by ensure_sample_targets
        *t = {};
    }
    m_samples_failed = 0;
    m_sample_count = 0;
    for (rhi::TextureHandle& t : m_bloom_downs) { // sized to the frame: made again below
        m_device.destroy(t);
        t = {};
    }
    m_device.destroy(m_dof);
    m_dof = {};
    for (rhi::TextureHandle* t : {&m_local_grid, &m_local_blur}) { // by the frame's size: made again below
        m_device.destroy(*t);
        *t = {};
    }
    for (rhi::TextureHandle& t : m_bloom_ups) {
        m_device.destroy(t);
        t = {};
    }
    drop_mirror_targets(); // by the frame's size: made again when next wanted
    m_device.destroy(m_ao_raw); // half the frame's size: made again below
    m_device.destroy(m_ao);
    m_ao_raw = {};
    m_ao = {};
    m_ao_ready = false;
    m_device.destroy(m_near_albedo); // made again below, when the near light is first wanted
    m_device.destroy(m_near_raw);
    m_device.destroy(m_near);
    m_near_albedo = {};
    m_near_raw = {};
    m_near = {};
    m_near_ready = false;
    m_device.destroy(m_bounce_light); // the frame's size: made again below
    m_bounce_light = {};
    m_bounce_ready = false;
    m_device.destroy(m_sun_shadow);
    m_sun_shadow = {};
    m_device.destroy(m_far_light); // (made again when a far field is next marched)
    m_far_light = {};
    m_far_failed = false;
    m_device.destroy(m_edge_surfaces); // by the frame's size: made again when next wanted
    m_edge_surfaces = {};
    m_edge_room = 0;
    m_edges_failed = false;
    m_device.destroy(m_contact); // the frame's size: made again below
    m_contact = {};
    m_contact_ready = false;
    m_device.destroy(m_occlusion); // the frame's size: made again when next used
    m_occlusion = {};
    for (rhi::TextureHandle& t : m_subsurface) {
        m_device.destroy(t); // the frame's size: made again when next used
        t = {};
    }
    m_device.destroy(m_skin_color);
    m_skin_color = {};
    m_device.destroy(m_terrain_surface); // the frame's size: made again below
    m_device.destroy(m_terrain_normal);
    m_terrain_surface = {};
    m_terrain_normal = {};
    m_device.destroy(m_particle_accum); // half the frame's size: made again below
    m_device.destroy(m_particle_reveal);
    m_device.destroy(m_particle_light);
    m_particle_accum = {};
    m_particle_reveal = {};
    m_particle_light = {};
    m_particles_ready = false;
    m_device.destroy(m_water_light); // the frame's size: made again when water is drawn
    m_water_light = {};
    m_device.destroy(m_water_depth);
    m_water_depth = {};
    for (rhi::TextureHandle* t : {&m_glass_vis, &m_glass_depth, &m_glass_light, &m_glass_far_vis, &m_glass_far_depth}) { // and when glass is
        m_device.destroy(*t);
        *t = {};
    }
    for (rhi::TextureHandle* t : {&m_hair_depth, &m_hair_accum, &m_hair_reveal, &m_hair_light}) {
        m_device.destroy(*t); // the frame's size: made again when hair is drawn
        *t = {};
    }
    m_terrain_ready = false;
    m_bloom_ready = false;
    m_device.destroy(m_clouds_a); // half the frame's size: made again with the sky's
    m_device.destroy(m_clouds_b);
    m_device.destroy(m_clouds_raw);
    m_device.destroy(m_clouds_raw_b);
    m_clouds_a = {};
    m_clouds_b = {};
    m_clouds_raw = {};
    m_clouds_raw_b = {};
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = rhi::Format::depth32_float;
    desc.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
    desc.name = "scene depth";
    m_depth = m_device.create_texture(desc);
    desc.format = rhi::Format::rg32_uint;
    desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
    desc.name = "visibility buffer";
    m_vis = m_device.create_texture(desc);
    // Anti-aliasing: the shaded image, then SMAA's two working images.
    // (For an HDR10 target, as it is: PQ encoded, which SMAA's edges and
    // blending take as they take sRGB's, both curves being perceptual.)
    m_targets_hdr = hdr;
    desc.format = hdr ? rhi::Format::rgb10a2_unorm : rhi::Format::rgba8_srgb;
    desc.name = "shaded image";
    m_color = m_device.create_texture(desc);
    if (super) {
        // Supersampling: the finished frame, before it is averaged down.
        desc.name = "supersampled image";
        m_super = m_device.create_texture(desc);
    }
    desc.format = rhi::Format::rgba8_unorm;
    desc.name = "SMAA edges";
    m_edges = m_device.create_texture(desc);
    desc.name = "SMAA blend weights";
    m_weights = m_device.create_texture(desc);
    // Shading's output before the screen reflections pass finishes it.
    desc.format = rhi::Format::rgba16_float;
    desc.name = "radiance";
    m_radiance = m_device.create_texture(desc);
    desc.name = "reflected light";
    m_fallback = m_device.create_texture(desc);
    desc.name = "light with screen reflections";
    m_scene = m_device.create_texture(desc);
    desc.format = rhi::Format::rg32_uint;
    desc.name = "gloss";
    m_gloss = m_device.create_texture(desc);
    // The HZB: mip 0 the largest power of two not above the viewport.
    m_hzb_width = std::bit_floor(width);
    m_hzb_height = std::bit_floor(height);
    m_hzb_mips = static_cast<u32>(std::bit_width(std::max(m_hzb_width, m_hzb_height)));
    u64 texels = 0;
    for (u32 m = 0; m < m_hzb_mips; ++m) {
        texels += u64{std::max(m_hzb_width >> m, 1u)} * std::max(m_hzb_height >> m, 1u);
    }
    rhi::BufferDesc hzb;
    hzb.size = texels * 4;
    hzb.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    hzb.name = "depth pyramid (HZB)";
    m_hzb = m_device.create_buffer(hzb);
    m_hzb_valid = false;
    // Its coarse levels' copies for the CPU (lamps hidden behind walls): up to about 350 KiB each.
    {
        const u32 first = light_occlusion_first_level(m_hzb_width, m_hzb_height, m_hzb_mips);
        rhi::BufferDesc back;
        back.size = light_occlusion_texels(m_hzb_width, m_hzb_height, first, m_hzb_mips) * 4;
        back.usage = rhi::BufferUsage::none;
        back.memory = rhi::Memory::readback;
        back.name = "depth pyramid's coarse levels (read back)";
        for (rhi::BufferHandle& b : m_light_depth_readback) b = m_device.create_buffer(back); // (none: no lamp is hidden)
    }
    m_width = width;
    m_height = height;
    if (m_super.valid() != super || !m_depth.valid() || !m_vis.valid() || !m_hzb.valid() || !m_color.valid() || !m_edges.valid() ||
        !m_weights.valid() || !m_radiance.valid() || !m_gloss.valid() || !m_fallback.valid() || !m_scene.valid()) {
        // Half-made targets are not reused: the next frame tries again.
        m_width = 0;
        m_height = 0;
        log_error("render", "could not create the frame's targets (out of GPU memory?)");
        return false;
    }
    // The sky's textures with the frame's (rule 9: no allocation on the
    // first frame with weather); a failure is tried again on the next resize.
    m_sky_failed = false;
    ensure_sky_targets();
    // Bloom's levels and ambient occlusion's likewise (without them, none:
    // the frame still draws).
    m_post_logged = false;
    ensure_post_targets();
    return true;
}

void Renderer::bloom_first(u32 halvings, bool same_size) {
    if (halvings == m_bloom_first) return;
    m_bloom_first = halvings;
    for (rhi::TextureHandle& t : m_bloom_downs) {
        m_device.destroy(t);
        t = {};
    }
    for (rhi::TextureHandle& t : m_bloom_ups) {
        m_device.destroy(t);
        t = {};
    }
    m_bloom_ready = false;
    if (same_size) ensure_post_targets(); // (else by ensure_targets)
}

bool Renderer::ensure_post_targets() {
    bool ok = true;
    u32 w = m_width;
    u32 h = m_height;
    for (u32 i = 0; i < m_bloom_first + k_bloom_levels; ++i) {
        w = std::max((w + 1) / 2, 1u);
        h = std::max((h + 1) / 2, 1u);
        m_bloom_width[i] = w;
        m_bloom_height[i] = h;
        const auto make = [&](rhi::TextureHandle& t, const char* name) {
            if (t.valid()) {
                return;
            }
            rhi::TextureDesc desc;
            desc.width = w;
            desc.height = h;
            desc.format = rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
            desc.name = name;
            t = m_device.create_texture(desc);
            ok = ok && t.valid();
        };
        make(m_bloom_downs[i], "bloom: down");
        if (i >= m_bloom_first && i + 1 < m_bloom_first + k_bloom_levels) {
            make(m_bloom_ups[i], "bloom: up");
        }
    }
    m_bloom_ready = ok;
    // Depth of field's blurred light: half the frame's size (bloom's first level's).
    if (!m_dof.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_bloom_width[0];
        desc.height = m_bloom_height[0];
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "depth of field";
        m_dof = m_device.create_texture(desc);
        ok = ok && m_dof.valid();
    }
    // Local exposure's grid: a cell of 32 x 32 pixels, 16 bins of brightness in each, a stop apart (post.slang).
    m_local_cells_x = std::max((m_width + 31) / 32, 1u);
    for (rhi::TextureHandle* t : {&m_local_grid, &m_local_blur}) {
        if (!t->valid()) {
            rhi::TextureDesc desc;
            desc.width = m_local_cells_x * 16;
            desc.height = std::max((m_height + 31) / 32, 1u);
            desc.format = rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
            desc.name = t == &m_local_grid ? "local exposure: grid" : "local exposure: grid spread";
            *t = m_device.create_texture(desc);
            ok = ok && t->valid();
        }
    }
    // Ambient occlusion: half the frame's size.
    m_ao_width = std::max((m_width + 1) / 2, 1u);
    m_ao_height = std::max((m_height + 1) / 2, 1u);
    for (rhi::TextureHandle* t : {&m_ao_raw, &m_ao}) {
        if (!t->valid()) {
            rhi::TextureDesc desc;
            desc.width = m_ao_width;
            desc.height = m_ao_height;
            desc.format = rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
            desc.name = t == &m_ao ? "ambient occlusion" : "ambient occlusion (noisy)";
            *t = m_device.create_texture(desc);
        }
    }
    m_ao_ready = m_ao_raw.valid() && m_ao.valid();
    ok = ok && m_ao_ready;
    // Bounce light in a pass of its own: the frame's size.
    if (!m_bounce_light.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "bounce light";
        m_bounce_light = m_device.create_texture(desc);
    }
    m_bounce_ready = m_bounce_light.valid() && m_bounce_pass.valid();
    ok = ok && m_bounce_light.valid();
    // The sun's shadows in a pass of their own: the frame's size.
    if (!m_sun_shadow.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rg32_uint; // (the sun on its side and through from behind, as floats)
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "sun shadows";
        m_sun_shadow = m_device.create_texture(desc);
    }
    ok = ok && m_sun_shadow.valid();
    // Particles' sums: half the frame's size, as ambient occlusion's; the
    // light with them over it, the frame's size.
    for (rhi::TextureHandle* t : {&m_particle_accum, &m_particle_reveal, &m_particle_light}) {
        if (!t->valid()) {
            rhi::TextureDesc desc;
            const bool full = t == &m_particle_light;
            desc.width = full ? m_width : m_ao_width;
            desc.height = full ? m_height : m_ao_height;
            desc.format = t == &m_particle_accum ? rhi::Format::rgba32_float : rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::render_target;
            desc.name = full ? "light with particles" : t == &m_particle_accum ? "particles: sums" : "particles: let through";
            *t = m_device.create_texture(desc);
        }
    }
    m_particles_ready = m_particle_accum.valid() && m_particle_reveal.valid() && m_particle_light.valid();
    ok = ok && m_particles_ready;
    // Contact shadows: the frame's size.
    if (!m_contact.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::r32_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "contact shadows";
        m_contact = m_device.create_texture(desc);
    }
    m_contact_ready = m_contact.valid();
    ok = ok && m_contact_ready;
    // Terrain layers' colour and roughness, and shading normal: the frame's size.
    for (rhi::TextureHandle* t : {&m_terrain_surface, &m_terrain_normal}) {
        if (!t->valid()) {
            rhi::TextureDesc desc;
            desc.width = m_width;
            desc.height = m_height;
            desc.format = rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
            desc.name = t == &m_terrain_surface ? "terrain layers: colour" : "terrain layers: normal";
            *t = m_device.create_texture(desc);
        }
    }
    m_terrain_ready = m_terrain_surface.valid() && m_terrain_normal.valid();
    ok = ok && m_terrain_ready;
    if (!ok && !m_post_logged) {
        // Tried again with the next resize.
        m_post_logged = true;
        log_error("render", "could not create bloom's, ambient occlusion's, the sun's or contact shadows', terrain layers' or particles' textures (out of GPU memory?)");
    }
    return ok;
}

u32 culling_list_room(u32 has, u32 asked, u32 most) {
    u32 room = 1;
    while (room < has && room < most) room *= 2;
    while (room < most && u64{asked} * 4 > u64{room} * 3) room *= 2;
    return std::min(room, most);
}

bool Renderer::ensure_cull_buffers(CullBuffers& c, u32 instance_count) {
    const auto make = [this](u64 size, rhi::BufferUsage usage, rhi::Memory memory, const char* name) {
        rhi::BufferDesc desc;
        desc.size = size;
        desc.usage = usage;
        desc.memory = memory;
        desc.name = name;
        return m_device.create_buffer(desc);
    };
    const auto rw = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    const bool complete = c.counters.valid() && c.args.valid() && c.queues[0].valid() &&
                          c.queues[1].valid() && c.visible.valid() && c.occluded_clusters.valid() &&
                          c.readback[0].valid() && c.readback[1].valid() && c.readback[2].valid();
    if (!complete) {
        // All or nothing: a partial set from a failed attempt is made again.
        for (rhi::BufferHandle* b : {&c.counters, &c.args, &c.queues[0], &c.queues[1], &c.visible,
                                     &c.occluded_clusters, &c.readback[0], &c.readback[1],
                                     &c.readback[2]}) {
            m_device.destroy(*b);
            *b = {};
        }
        for (u64& tag : c.readback_frame) {
            tag = ~u64{0};
        }
        c.counters = make(gpu::k_counter_bytes, rw, rhi::Memory::gpu, "cull counters");
        c.args = make(gpu::k_args_bytes, rhi::BufferUsage::shader_write | rhi::BufferUsage::indirect,
                      rhi::Memory::gpu, "cull indirect arguments");
        c.queue_capacity = c.visible_capacity = 0; // (made below)
        c.occluded_clusters = make(u64{k_occluded_capacity} * sizeof(gpu::Entry), rw, rhi::Memory::gpu,
                                   "hidden clusters to retest");
        for (rhi::BufferHandle& r : c.readback) {
            r = make(gpu::k_counter_bytes, rhi::BufferUsage::none, rhi::Memory::readback,
                     "cull counters (read back)");
        }
    }
    // The queues: room for each instance's first items (one a level of its mesh) and more as the
    // counters read back ask; the visible list room for a cluster of each instance, so a field of grown
    // foliage, a cluster a clump, does not have it made again in play. (Made again only to grow; where
    // the larger could not be made, tried again only while something is left out.)
    const auto room = [](u32 has, u32 least, u32 asked, u32 refused, u32 most) {
        const u32 next = culling_list_room(std::max({has, std::min(least, most), 1u}), asked, most);
        return next == refused && has > 0 && asked <= has ? has : next;
    };
    const u32 queue = room(c.queue_capacity, std::max(m_desc.cull_queue_items, std::min(instance_count, k_most_queue / 4) * 4),
                           c.queue_asked, c.queue_refused, k_most_queue);
    const u32 visible = room(c.visible_capacity, std::max(m_desc.cull_visible_clusters, instance_count),
                             c.visible_asked, c.visible_refused, k_most_visible);
    c.queue_asked = c.visible_asked = 0;
    // (The larger ones made before the old go: where they cannot be, the old stay in use.)
    if (queue != c.queue_capacity || !c.queues[0].valid() || !c.queues[1].valid()) {
        const rhi::BufferHandle q0 = make(u64{queue} * sizeof(gpu::Entry), rw, rhi::Memory::gpu, "cull node queue");
        const rhi::BufferHandle q1 = make(u64{queue} * sizeof(gpu::Entry), rw, rhi::Memory::gpu, "cull node queue");
        if (q0.valid() && q1.valid()) {
            m_device.destroy(c.queues[0]);
            m_device.destroy(c.queues[1]);
            c.queues[0] = q0;
            c.queues[1] = q1;
            c.queue_capacity = queue;
        } else {
            m_device.destroy(q0);
            m_device.destroy(q1);
            c.queue_refused = queue;
        }
    }
    if (visible != c.visible_capacity || !c.visible.valid()) {
        const rhi::BufferHandle v = make(u64{visible} * sizeof(gpu::Entry), rw, rhi::Memory::gpu, "visible clusters");
        if (v.valid()) {
            m_device.destroy(c.visible);
            c.visible = v;
            c.visible_capacity = visible;
        } else {
            c.visible_refused = visible;
        }
    }
    if (instance_count > c.instance_capacity || !c.occluded_instances.valid()) {
        m_device.destroy(c.occluded_instances);
        c.instance_capacity = std::max(1024u, std::bit_ceil(instance_count));
        c.occluded_instances = make(u64{c.instance_capacity} * 4, rw, rhi::Memory::gpu,
                                    "hidden instances to retest");
    }
    for (const rhi::BufferHandle b :
         {c.counters, c.args, c.queues[0], c.queues[1], c.visible, c.occluded_clusters,
          c.occluded_instances, c.readback[0], c.readback[1], c.readback[2]}) {
        if (!b.valid()) {
            if (!m_cull_buffers_logged) {
                m_cull_buffers_logged = true;
                log_error("render", "could not create the GPU culling buffers (out of GPU memory?)");
            }
            return false;
        }
    }
    return true;
}

void Renderer::read_stats_slot(u32 slot) {
    const u8* bytes = m_device.mapped(m_cull.readback[slot]);
    if (bytes == nullptr) {
        return;
    }
    u32 counters[gpu::k_counter_slots];
    std::memcpy(counters, bytes, sizeof(counters));
    RenderStats s;
    s.from_gpu = true;
    s.clusters = std::min(counters[gpu::k_slot_visible], m_cull.readback_visible[slot]);
    s.triangles = counters[gpu::k_slot_triangles];
    s.instances = counters[gpu::k_slot_instances];
    s.occluded_instances = counters[gpu::k_slot_occluded_instances];
    s.occluded_clusters = counters[gpu::k_slot_occluded_clusters];
    s.relief_triangles = std::min(counters[gpu::k_slot_relief_triangles], m_relief_capacity); // (listed: a few may be unused slots)
    s.relief_clusters = counters[gpu::k_slot_relief_clusters];
    s.foliage_wanted = counters[gpu::k_slot_foliage];
    s.foliage_grown = std::min(s.foliage_wanted, m_desc.foliage_instances);
    s.assembly_parts = m_assembly_stats[0]; // (the CPU's pick, the latest frame's)
    s.assembly_wanted = m_assembly_stats[1];
    s.assembly_plants = m_assembly_stats[2];
    s.relief_plain = counters[gpu::k_slot_relief_plain];
    s.relief_step = s.relief_clusters + s.relief_plain > 0 ? std::min(counters[gpu::k_slot_relief_step], k_relief_no_step)
                                                           : k_relief_no_step;
    m_request_count = counters[gpu::k_slot_requests];
    // A full retest list costs time only (the geometry is drawn at once);
    // a full queue or visible list drops geometry.
    s.overflow = (counters[gpu::k_slot_overflow] & (gpu::k_overflow_queue | gpu::k_overflow_visible)) != 0;
    // More room next frame where it is wanted (every counter counts on past its list's end; what the
    // queues drop is not counted further down, so a list may grow once more when they have).
    m_cull.visible_asked = std::max(m_cull.visible_asked, counters[gpu::k_slot_visible]);
    for (u32 pass = 0; pass < 2; ++pass) {
        for (u32 level = 0; level < gpu::k_level_slots_per_pass; ++level) {
            m_cull.queue_asked = std::max(m_cull.queue_asked, counters[gpu::level_slot(pass, level)]);
        }
    }
    if (s.overflow && !m_overflow_logged) {
        m_overflow_logged = true;
        log_warning("render", "GPU culling lists overflowed (flags " +
                                  std::to_string(counters[gpu::k_slot_overflow]) +
                                  "): some geometry was not drawn");
    }
    m_gpu_stats = s;
}

void Renderer::read_gpu_stats() {
    u32 newest = 3;
    for (u32 i = 0; i < 3; ++i) {
        if (m_cull.readback_frame[i] != ~u64{0} &&
            (newest == 3 || m_cull.readback_frame[i] > m_cull.readback_frame[newest])) {
            newest = i;
        }
    }
    if (newest < 3 && m_cull.readback[newest].valid()) {
        read_stats_slot(newest);
        // The GPU's counts replace the CPU's guesses; what the CPU knows
        // exactly (draws, materials, decals) stays.
        const RenderStats cpu = m_stats;
        m_stats = m_gpu_stats;
        m_stats.draws = cpu.draws;
        m_stats.post_draws = cpu.post_draws;
        m_stats.materials = cpu.materials;
        m_stats.decals = cpu.decals;
        m_stats.decal_overflow = cpu.decal_overflow;
        m_stats.multisampled = cpu.multisampled;
        m_stats.samples = cpu.samples;
        m_stats.lights = cpu.lights;
        m_stats.light_overflow = cpu.light_overflow;
        m_stats.light_lamps = cpu.light_lamps;
        m_stats.lights_merged = cpu.lights_merged;
        m_stats.local_shadows = cpu.local_shadows;
        m_stats.local_shadow_drawn = cpu.local_shadow_drawn;
        m_stats.local_shadow_waiting = cpu.local_shadow_waiting;
        m_stats.local_shadow_tiles = cpu.local_shadow_tiles;
        m_stats.local_shadow_small = cpu.local_shadow_small;
        m_stats.local_shadow_no_room = cpu.local_shadow_no_room;
        m_stats.foliage_kinds = cpu.foliage_kinds;
        m_stats.foliage_ground_waiting = cpu.foliage_ground_waiting;
        m_stats.foliage_room = cpu.foliage_room;
        m_stats.foliage_thin = cpu.foliage_thin;
        particle_stats();
        m_stats.particles_drawn = cpu.particles_drawn;
        m_stats.hair_grooms = cpu.hair_grooms;
        m_stats.hair_strands = cpu.hair_strands;
        m_stats.hair_segments = cpu.hair_segments;
        m_stats.hair_left_out = cpu.hair_left_out;
        m_stats.hair_draws = cpu.hair_draws;
        copy_streaming_stats();
    }
}

// (The clock begins later than the longest anything takes to dry, for what is loaded as wet since before it.)
static constexpr double k_wet_before = 20'000.0;

u32 Renderer::wet_tick(double ago) const {
    return static_cast<u32>(static_cast<u64>(std::max(m_wet_clock + k_wet_before - ago, 0.0) * gpu::k_wet_ticks)) & gpu::k_wet_tick_mask;
}

void Renderer::set_wet_clock(double seconds) {
    if (std::isfinite(seconds)) m_wet_clock = std::clamp(seconds, m_wet_clock, 1e12);
}

bool Renderer::set_wetness(MeshId id, const Wetness& w) {
    if (!skinned(id) || !std::isfinite(w.dry_seconds) || !std::isfinite(w.rain) || !std::isfinite(w.rain_since) ||
        !std::isfinite(w.snow) || !std::isfinite(w.frost)) {
        return false;
    }
    Skin& skin = *m_meshes[id].skin;
    skin.own_wet = true;
    skin.wetness.dry_seconds = std::clamp(w.dry_seconds, 1.0f, 3600.0f);
    skin.wetness.rain = std::clamp(w.rain, 0.0f, 1.0f);
    skin.wetness.rain_since = std::max(w.rain_since, 0.0f);
    skin.wetness.snow = std::clamp(w.snow, 0.0f, 1.0f);
    skin.wetness.frost = std::clamp(w.frost, 0.0f, 1.0f);
    return true;
}

bool Renderer::soak(MeshId id, const WaterOver& w) {
    const auto sound = [](float v) { return std::isfinite(v); };
    if (!skinned(id) || w.across < 1 || w.across > WaterOver::k_most_across || !sound(w.x0) || !sound(w.z0) || !(w.cell > 0.0f) ||
        !sound(w.cell) || !(w.ago >= 0.0f) || !sound(w.ago) || !(w.size >= 0.0f) || !sound(w.size) || !sound(w.rotation.x) || !sound(w.rotation.y) || !sound(w.rotation.z) ||
        !sound(w.rotation.w) || !sound(w.scale.x) || !sound(w.scale.y) || !sound(w.scale.z) ||
        !std::all_of(w.heights.begin(), w.heights.begin() + w.across * w.across, sound)) {
        return false;
    }
    Skin& skin = *m_meshes[id].skin;
    skin.own_wet = true;
    skin.water = w;
    return true;
}

void Renderer::forget_wetness(MeshId id) {
    if (!skinned(id)) return;
    Skin& skin = *m_meshes[id].skin;
    if (skin.wet.valid()) m_device.destroy(skin.wet); // (kept until the frames drawing with it are done)
    skin.wet = {};
    skin.own_wet = false;
    skin.wetness = {};
    skin.water.reset();
}

bool Renderer::soaked(MeshId id) const { return skinned(id) && m_meshes[id].skin->wet.valid(); }

bool Renderer::own_wetness(MeshId id) const { return skinned(id) && m_meshes[id].skin->own_wet; }

float Renderer::soak_size(MeshId id) const { return skinned(id) ? m_meshes[id].data->bounds.radius : 0.0f; }

u32 Renderer::soak_vertices(MeshId id) const { return skinned(id) ? m_meshes[id].skin->vertices : 0u; }

// Marks what of each mesh given water (soak) is under it (skin_wet.slang's cs_wet), from its newest pose.
void Renderer::soak_skins(rhi::CommandList& cmd) {
    m_soaks = 0;
    bool begun = false;
    for (const MeshId id : m_skinned) {
        Mesh& mesh = m_meshes[id];
        Skin& skin = *mesh.skin;
        if (!skin.water && skin.wet.valid() &&
            m_wet_clock - skin.soaked_at > static_cast<double>(skin.wetness.dry_seconds * k_wet_longest)) {
            m_device.destroy(skin.wet); // all dry (kept until the frames drawing with it are done)
            skin.wet = {};
        }
        if (!skin.water || skin.vertices == 0) continue;
        if (!skin.wet.valid()) {
            rhi::BufferDesc desc;
            desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
            desc.size = u64{skin.vertices} * 4;
            desc.name = "skinned mesh wet marks";
            const std::vector<u8> dry(desc.size, 0);
            skin.wet = m_device.create_buffer(desc, dry);
            if (!skin.wet.valid()) {
                skin.water.reset(); // (out of memory: it stays as it is)
                continue;
            }
        }
        const WaterOver& w = *skin.water;
        m_wet_upload.assign(skin.matrices.begin(), skin.matrices.end());
        m_wet_upload.insert(m_wet_upload.end(), skin.morph_weights.begin(), skin.morph_weights.end());
        while (m_wet_upload.size() % 4 != 0) m_wet_upload.push_back(0.0f);
        const u32 water_at = static_cast<u32>(m_wet_upload.size() * 4);
        const Vec3 axes[3] = {rotate(w.rotation, {w.scale.x, 0, 0}), rotate(w.rotation, {0, w.scale.y, 0}), rotate(w.rotation, {0, 0, w.scale.z})};
        for (int row = 0; row < 3; ++row) {
            for (const Vec3& a : axes) m_wet_upload.push_back(row == 0 ? a.x : row == 1 ? a.y : a.z);
            m_wet_upload.push_back(0.0f);
        }
        m_wet_upload.insert(m_wet_upload.end(), w.heights.begin(), w.heights.begin() + w.across * w.across);
        const rhi::TransientMemory memory = cmd.upload(bytes_of(m_wet_upload));
        if (memory.data == nullptr) break; // out of transient memory: next frame
        if (!begun) {
            begun = true;
            cmd.begin_timing("wet skins");
            cmd.set_pipeline(m_skin_wet);
        }
        cmd.barrier(skin.wet, rhi::ResourceState::shader_write);
        gpu::WetPush push{};
        push.source = m_device.read_descriptor(skin.source);
        push.marks = m_device.write_descriptor(skin.wet);
        push.matrices = memory.descriptor;
        push.matrix_offset = memory.offset;
        push.joint_count = skin.joints;
        if (skin.morph_ranges.valid() && std::any_of(skin.morph_weights.begin(), skin.morph_weights.end(), [](float v) { return v != 0.0f; })) {
            push.morph_ranges = m_device.read_descriptor(skin.morph_ranges);
            push.morph_entries = m_device.read_descriptor(skin.morph_entries);
            push.weight_offset = memory.offset + skin.joints * 48u;
            push.morph_count = static_cast<u32>(skin.morph_weights.size());
        }
        push.vertex_count = skin.vertices;
        push.water = memory.descriptor;
        push.water_offset = memory.offset + water_at;
        push.across = w.across;
        const float scale = std::max({std::fabs(w.scale.x), std::fabs(w.scale.y), std::fabs(w.scale.z)});
        push.band = std::max(k_wet_band * (w.size > 0.0f ? w.size : mesh.data->bounds.radius * scale), 1e-5f);
        skin.soaked_at = std::max(skin.soaked_at, m_wet_clock - static_cast<double>(w.ago));
        push.tick = wet_tick(static_cast<double>(w.ago));
        push.forget = static_cast<u32>(static_cast<double>(skin.wetness.dry_seconds * k_wet_longest) * gpu::k_wet_ticks);
        push.x0 = w.x0;
        push.z0 = w.z0;
        push.cell = w.cell;
        cmd.push(push);
        const u32 groups = (skin.vertices + 127u) / 128u;
        // (Rows of the widest dispatch: the shader leaves past the last vertex.)
        cmd.dispatch(std::min(groups, gpu::k_skin_dispatch_width), (groups + gpu::k_skin_dispatch_width - 1) / gpu::k_skin_dispatch_width);
        cmd.barrier(skin.wet, rhi::ResourceState::shader_read);
        skin.water.reset();
        ++m_soaks;
    }
    if (begun) cmd.end_timing();
}

void Renderer::pose_skins(rhi::CommandList& cmd) {
    m_posed = 0;
    m_posed_clusters = 0;
    if (m_skinned.empty() || !m_streamer->tables_current()) {
        return; // (stale tables: posed once they are current)
    }
    bool begun = false;
    for (const MeshId id : m_skinned) {
        Mesh& mesh = m_meshes[id];
        Skin& skin = *mesh.skin;
        // A new pose, or groups that came to show (loaded, or the floor
        // lowered: they hold the bind pose, or an old one): pose it.
        const u32 shown = m_streamer->shown_version(id);
        if ((skin.posed == skin.version && skin.posed_shown == shown) || !m_streamer->ready(id)) {
            continue;
        }
        // Its matrices, then any morph weights that move it, in one upload.
        const bool morphing = skin.morph_ranges.valid() &&
                              std::any_of(skin.morph_weights.begin(), skin.morph_weights.end(),
                                          [](float w) { return w != 0.0f; });
        if (morphing) {
            m_skin_upload.assign(skin.matrices.begin(), skin.matrices.end());
            m_skin_upload.insert(m_skin_upload.end(), skin.morph_weights.begin(), skin.morph_weights.end());
        }
        const rhi::TransientMemory matrices = cmd.upload(morphing ? bytes_of(m_skin_upload) : bytes_of(skin.matrices));
        if (matrices.data == nullptr) {
            break; // out of transient memory: next frame
        }
        if (!begun) {
            begun = true;
            cmd.begin_timing("skin");
            cmd.set_pipeline(m_skin);
            cmd.barrier(m_streamer->pool(), rhi::ResourceState::shader_write);
        }
        cmd.barrier(mesh.clusters, rhi::ResourceState::shader_write);
        gpu::SkinPush push{};
        push.source = m_device.read_descriptor(skin.source);
        push.clusters = m_device.write_descriptor(mesh.clusters);
        push.residency = m_device.read_descriptor(m_streamer->residency_table(id));
        push.pool = m_device.write_descriptor(m_streamer->pool());
        push.matrices = matrices.descriptor;
        push.matrix_offset = matrices.offset;
        push.joint_count = skin.joints;
        if (morphing) {
            push.morph_ranges = m_device.read_descriptor(skin.morph_ranges);
            push.morph_entries = m_device.read_descriptor(skin.morph_entries);
            push.weight_offset = matrices.offset + skin.joints * 48u;
            push.morph_count = static_cast<u32>(skin.morph_weights.size());
        }
        // The shown depths (from the floor down to the coarsest), then any
        // terminal group finer than the floor (always shown). Groups not
        // shown inside these runs are skipped by the pass itself.
        const auto run = [&](u32 first, u32 end) {
            if (end <= first) return;
            push.first_cluster = first;
            push.cluster_count = end - first;
            m_posed_clusters += push.cluster_count;
            cmd.push(push);
            const u32 n = push.cluster_count;
            cmd.dispatch(std::min(n, gpu::k_skin_dispatch_width),
                         (n + gpu::k_skin_dispatch_width - 1) / gpu::k_skin_dispatch_width);
        };
        const u32 floor = std::min(m_streamer->floor(id), mesh.data->levels > 0 ? mesh.data->levels - 1 : 0u);
        const u32 from = skin.shape->depth_first[floor];
        run(from, static_cast<u32>(mesh.data->clusters.size()));
        for (const std::array<u32, 3>& t : skin.shape->terminal_runs) {
            if (t[2] >= floor || t[0] >= from) break; // (the rest are in the run above)
            run(t[0], std::min(t[1], from));
        }
        cmd.barrier(mesh.clusters, rhi::ResourceState::shader_read);
        skin.posed = skin.version;
        skin.posed_shown = shown;
        skin.posed_bounds = skin.bounds;
        skin.posed_reach = skin.reach;
        ++m_posed;
    }
    if (begun) {
        cmd.barrier(m_streamer->pool(), rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
}

void Renderer::track_skin_shadows(const FrameInput& frame) {
    m_local_changed.clear(); // (filled here, then with the sun pages' boxes)
    m_skin_tracked = 0;
    m_skin_moved = 0;
    m_skin_largest = 0.0;
    if (!m_shadows_on || m_skinned.empty()) {
        for (const MeshId id : m_skinned) {
            m_meshes[id].skin->shadow_known = false; // casters may change meanwhile (invalidate_all on return)
        }
        return;
    }
    // The world box around a skinned mesh's instances drawn this frame.
    // Shadow tracking sees the bind sphere; a pose moves past it, so each
    // change of pose or place dirties where its casters were and are.
    m_skin_boxes.assign(m_meshes.size(), SkinBox{});
    // (Cells drawn whole hold no skinned mesh: only the rest are looked at.)
    for (const u32 i : m_valid_alone) {
        const Instance& in = frame.instances[i];
        const Mesh& mesh = m_meshes[in.mesh];
        if (mesh.skin == nullptr) {
            continue;
        }
        const geometry::Sphere& b = mesh.skin->posed_bounds;
        const Vec3 c = rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        const double r = static_cast<double>(b.radius) *
                         std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
        const DVec3 centre = in.position + DVec3{c.x, c.y, c.z};
        const DVec3 lo = centre - DVec3{r, r, r}, hi = centre + DVec3{r, r, r};
        SkinBox& box = m_skin_boxes[in.mesh];
        ++box.instances;
        box.instance = i;
        box.radius = r;
        if (std::isfinite(r) && r > m_skin_largest) {
            m_skin_largest = r;
            m_skin_largest_at = centre;
        }
        box.position = in.position;
        box.rotation = in.rotation;
        box.scale = in.scale;
        box.min = box.any ? DVec3{std::min(box.min.x, lo.x), std::min(box.min.y, lo.y), std::min(box.min.z, lo.z)} : lo;
        box.max = box.any ? DVec3{std::max(box.max.x, hi.x), std::max(box.max.y, hi.y), std::max(box.max.z, hi.z)} : hi;
        box.any = true;
    }
    for (const MeshId id : m_skinned) {
        Skin& skin = *m_meshes[id].skin;
        const SkinBox& box = m_skin_boxes[id];
        // The pose drawn is the one in the pool.
        const bool same = skin.shadow_known == box.any &&
                          (!box.any || (skin.shadow_version == skin.posed && skin.shadow_shown == skin.posed_shown &&
                                        skin.shadow_min == box.min && skin.shadow_max == box.max &&
                                        // (One drawn: placed as it was too. Turned about its middle, its box is the same.)
                                        (box.instances != 1 ||
                                         (skin.shadow_position == box.position && skin.shadow_scale == box.scale &&
                                          skin.shadow_rotation.x == box.rotation.x && skin.shadow_rotation.y == box.rotation.y &&
                                          skin.shadow_rotation.z == box.rotation.z && skin.shadow_rotation.w == box.rotation.w))));
        if (same) {
            if (box.any && !skin.shadow_balls[0].empty()) ++m_skin_tracked;
            continue;
        }
        // A big one (a giant), drawn once, its pose in the pool the one set (a frame the pool
        // could not take it, what is drawn is not what the matrices say: by the box then):
        // joint by joint.
        const SkinShape& shape = *skin.shape;
        const bool giant = box.any && box.instances == 1 && box.radius >= k_skin_ball_radius;
        const bool big = box.any && box.instances == 1 && box.radius >= k_skin_ball_radius && skin.posed == skin.version &&
                         skin.joints <= k_skin_ball_joints && shape.joint_spheres.size() == usize{skin.joints} * 4 &&
                         shape.beside_first.size() == usize{skin.joints} + 1 &&
                         (skin.morph_weights.empty() || shape.morph_joints_first.size() == skin.morph_weights.size() + 1);
        const bool by_joint = big && skin.shadow_known && skin.shadow_shown == skin.posed_shown &&
                              skin.shadow_balls[0].size() == usize{skin.joints} &&
                              skin.shadow_morphs.size() == skin.morph_weights.size();
        if (big) {
            // What morph targets add to each joint's sphere, and what they moved since last looked at.
            m_skin_more.assign(skin.joints, 0.0f);
            m_skin_step.assign(skin.joints, 0.0);
            for (usize t = 0; t < skin.morph_weights.size() && t < shape.morph_max.size(); ++t) {
                const float weight = skin.morph_weights[t];
                const float change = by_joint ? std::fabs(weight - skin.shadow_morphs[t]) : 0.0f;
                if (weight == 0.0f && change == 0.0f) continue;
                for (u32 k = shape.morph_joints_first[t]; k < shape.morph_joints_first[t + 1] && k < shape.morph_joints.size(); ++k) {
                    const u32 joint = shape.morph_joints[k];
                    if (joint >= skin.joints) continue;
                    m_skin_more[joint] += std::fabs(weight) * shape.morph_max[t];
                    m_skin_step[joint] += static_cast<double>(change) * static_cast<double>(shape.morph_max[t]);
                }
            }
            const Instance& in = frame.instances[box.instance];
            skin_balls(skin.matrices, shape.joint_spheres, m_skin_more, in.position, in.rotation, in.scale, m_skin_balls);
        }
        if (by_joint) {
            const u32 levels = m_shadows->levels();
            for (u32 tier = 0; tier < k_skin_ball_tiers && tier * k_skin_ball_tier_levels < levels; ++tier) {
                const u32 first = tier * k_skin_ball_tier_levels;
                const u32 count = tier + 1 == k_skin_ball_tiers ? levels - first : k_skin_ball_tier_levels;
                const double slack = m_shadows->texel_size(first) * k_skin_ball_slack_texels;
                m_skin_dirty.clear();
                const u32 moved = moved_balls(skin.shadow_balls[tier], m_skin_balls, slack, m_skin_step, shape.beside_first,
                                              shape.beside, k_skin_ball_boxes, m_skin_before, m_skin_dirty);
                std::pair<DVec3, DVec3> all{DVec3{1e300, 1e300, 1e300}, DVec3{-1e300, -1e300, -1e300}};
                for (const auto& [lo, hi] : m_skin_dirty) {
                    m_shadows->invalidate(lo, hi, first, count, true);
                    all.first = DVec3{std::min(all.first.x, lo.x), std::min(all.first.y, lo.y), std::min(all.first.z, lo.z)};
                    all.second = DVec3{std::max(all.second.x, hi.x), std::max(all.second.y, hi.y), std::max(all.second.z, hi.z)};
                }
                if (tier == 0) {
                    // Lamps' tiles: as the finest pages; each lamp is tried against each box, so
                    // past a few (most of her moves) one round them all.
                    if (m_skin_dirty.size() > usize{k_skin_ball_lamp_boxes}) {
                        m_local_changed.push_back(all);
                    } else {
                        m_local_changed.insert(m_local_changed.end(), m_skin_dirty.begin(), m_skin_dirty.end());
                    }
                    m_skin_moved += moved;
                }
                // A page of this tier may hold her up to a slack from the balls kept, and those a
                // slack from where she is: what to dirty past her box when she is next taken whole.
                skin.shadow_past = 2.0 * slack;
            }
            skin.shadow_morphs = skin.morph_weights;
            ++m_skin_tracked;
        } else {
            if (skin.shadow_known) {
                const DVec3 past{skin.shadow_past, skin.shadow_past, skin.shadow_past};
                // (A giant's whole box, where she was and where she is: hers too, past the budget;
                // by her size alone, so a frame the pool could not take her pose counts.)
                m_shadows->invalidate(skin.shadow_min - past, skin.shadow_max + past, 0, m_shadows->levels(), giant);
                m_local_changed.emplace_back(skin.shadow_min - past, skin.shadow_max + past);
            }
            skin.shadow_past = 0.0;
            if (box.any) {
                m_shadows->invalidate(box.min, box.max, 0, m_shadows->levels(), giant);
                m_local_changed.emplace_back(box.min, box.max);
            }
            // From here on joint by joint, if it is one for that.
            for (std::vector<SkinBall>& kept : skin.shadow_balls) {
                if (big) {
                    kept = m_skin_balls;
                } else {
                    kept.clear();
                }
            }
            if (big) {
                skin.shadow_morphs = skin.morph_weights;
            } else {
                skin.shadow_morphs.clear();
            }
        }
        skin.shadow_known = box.any;
        skin.shadow_position = box.position;
        skin.shadow_rotation = box.rotation;
        skin.shadow_scale = box.scale;
        skin.shadow_min = box.min;
        skin.shadow_max = box.max;
        skin.shadow_version = skin.posed;
        skin.shadow_shown = skin.posed_shown;
    }
}

void Renderer::aim_skin_floors(const FrameInput& frame, u32 height) {
    if (m_skinned.empty()) {
        return;
    }
    // The finest depth the camera may draw of each skinned mesh, over its
    // instances in view (its nearest decides); the streamer hides finer ones
    // (after a while), so the pose pass skips them. Shadows draw no finer
    // than what shows, but keep shown what they draw (and bring back what
    // they reach hidden: the streamer's usage marks).
    const float fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(
        view_projection(frame.view, m_aspect));
    geometry::LodView lod;
    lod.pixels_per_unit = 0.5f / std::tan(fov * 0.5f) * static_cast<float>(height);
    lod.near_plane = std::max(frame.view.near_plane, 1e-4f);
    lod.threshold_pixels = lod_error_of(frame.settings) * m_super_scale; // (in the frame's pixels)
    m_skin_aims.assign(m_meshes.size(), ~0u);
    const usize count = std::min<usize>(frame.instances.size(), k_max_instances);
    for (usize i = 0; i < count; ++i) {
        const Instance& in = frame.instances[i];
        if (!skinned(in.mesh) || m_skin_aims[in.mesh] == 0) {
            continue;
        }
        const Skin& skin = *m_meshes[in.mesh].skin;
        lod.position = to_camera_relative(in.position, frame.view.position);
        lod.rotation = in.rotation;
        lod.scale = in.scale;
        const geometry::Sphere& b = skin.bounds;
        const Vec3 c = lod.position + rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y,
                                                                b.center.z * in.scale.z});
        const float s = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
        if (!geometry::sphere_in_frustum(frustum, c, b.radius * s)) {
            continue;
        }
        lod.pose_reach = std::max(skin.reach, skin.posed_reach);
        m_skin_aims[in.mesh] = std::min(m_skin_aims[in.mesh], finest_depth(skin.shape->depth_lod, lod));
    }
    for (const MeshId id : m_skinned) {
        // Not drawn: the coarsest (the streamer clamps it).
        m_streamer->aim_floor(id, m_skin_aims[id]);
    }
}

void Renderer::select_on_cpu(const FrameInput& frame, const Mat4& view_proj, u32 height, u32 frame_number) {
    const float fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(view_proj);
    geometry::LodView lod;
    lod.pixels_per_unit = 0.5f / std::tan(fov * 0.5f) * static_cast<float>(height);
    lod.near_plane = std::max(frame.view.near_plane, 1e-4f);
    lod.threshold_pixels = lod_error_of(frame.settings) * m_super_scale; // (in the frame's pixels)
    lod.frustum = &frustum;
    m_entries.clear();
    for (u32 slot = 0; slot < m_valid.size(); ++slot) {
        const Instance& in = frame.instances[m_valid[slot]];
        const Mesh& mesh = m_meshes[in.mesh];
        const geometry::ClusterMesh& data = *mesh.data;
        lod.position = to_camera_relative(in.position, frame.view.position);
        lod.rotation = in.rotation;
        lod.scale = in.scale;
        m_selected.clear();
        m_wanted.clear();
        m_touched.clear();
        const geometry::LodResidency residency{&m_streamer->shown(in.mesh), &m_wanted, &m_touched};
        if (mesh.skin != nullptr) {
            // The CPU's cluster spheres are at bind: the pose's sphere
            // decides, then every cluster of the cut is drawn (LOD by the
            // bind spheres widened by how far the pose moved them).
            const geometry::Sphere& b = mesh.skin->posed_bounds;
            const Vec3 c = lod.position + rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y,
                                                                    b.center.z * in.scale.z});
            const float s = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
            if (geometry::sphere_in_frustum(frustum, c, b.radius * s)) {
                lod.frustum = nullptr;
                lod.pose_reach = mesh.skin->posed_reach;
                geometry::select_clusters(data, lod, m_selected, &residency);
                lod.pose_reach = 0.0f;
                lod.frustum = &frustum;
            }
        } else if (const float reach = wind_reach(frame, in, mesh.top); reach > 0.0f) {
            // Swaying: the CPU's cluster spheres are at rest, so the mesh's
            // sphere grown by how far it can sway decides, then every
            // cluster of the cut is drawn.
            const geometry::Sphere& b = data.bounds;
            const Vec3 c = lod.position + rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y,
                                                                    b.center.z * in.scale.z});
            const float s = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
            if (geometry::sphere_in_frustum(frustum, c, b.radius * s + reach)) {
                lod.frustum = nullptr;
                geometry::select_clusters(data, lod, m_selected, &residency);
                lod.frustum = &frustum;
            }
        } else {
            geometry::select_clusters(data, lod, m_selected, &residency);
        }
        m_streamer->want(in.mesh, m_wanted);
        m_streamer->touch(in.mesh, m_touched, frame_number);
        if (!m_selected.empty() && m_entries.size() / 2 < k_max_cpu_clusters) {
            ++m_stats.instances;
        }
        for (const u32 c : m_selected) {
            if (m_entries.size() / 2 >= k_max_cpu_clusters) {
                m_stats.overflow = true; // one mesh dispatch takes no more
                break;
            }
            m_entries.push_back(m_valid[slot]); // instances are addressed by their place in the frame
            m_entries.push_back(c);
            m_stats.triangles += data.clusters[c].triangle_count;
        }
    }
    m_stats.clusters = static_cast<u32>(m_entries.size() / 2);
}

void Renderer::raster(rhi::CommandList& cmd, const FrameData& data, u32 pass, bool gpu) {
    if (gpu) {
        cmd.barrier(m_cull.args, rhi::ResourceState::indirect_argument);
        cmd.barrier(m_cull.counters, rhi::ResourceState::shader_read);
        cmd.barrier(m_cull.visible, rhi::ResourceState::shader_read);
        if (data.relief) {
            cmd.barrier(m_relief_patches, rhi::ResourceState::shader_read);
            cmd.barrier(m_relief_triangles, rhi::ResourceState::shader_read);
        }
    }
    cmd.begin_timing("raster");
    rhi::RenderPassDesc desc;
    const rhi::LoadOp load = pass == 0 ? rhi::LoadOp::clear : rhi::LoadOp::load;
    desc.colors[0] = {m_multisampled ? m_vis_samples : m_vis, load, {0.0f, 0.0f, 0.0f, 0.0f}};
    desc.depth = {m_multisampled ? m_depth_samples : m_depth, load, 0.0f};
    cmd.begin_render_pass(desc);
    const bool eight = m_sample_count == 8;
    const std::array<rhi::PipelineHandle, 4>& pipelines =
        data.use_mesh_shaders
            ? (m_multisampled ? (eight ? m_raster_mesh_samples8 : m_raster_mesh_samples) : m_raster_mesh)
            : (m_multisampled ? (eight ? m_raster_vertex_samples8 : m_raster_vertex_samples) : m_raster_vertex);
    if (gpu || data.entry_count > 0) {
        draw_kinds(cmd, data, pipelines, data.frame, gpu ? &m_cull : nullptr);
    }
    if (gpu && data.relief) {
        draw_relief(cmd, data);
    }
    cmd.end_render_pass();
    // Glass: the same clusters' glass into its own visibility buffer and depth (the nearest glass in
    // each pixel; one sample a pixel), for draw_glass. It is not in the solid world's.
    if (pass == 0) m_glass_drawn = false;
    if ((data.kinds & (1u << gpu::k_material_kind_glass)) != 0u && (gpu || data.entry_count > 0)) {
        if (!m_glass_vis.valid() || !m_glass_depth.valid()) {
            rhi::TextureDesc target;
            target.width = m_width;
            target.height = m_height;
            target.format = rhi::Format::depth32_float;
            target.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
            target.name = "glass depth";
            if (!m_glass_depth.valid()) m_glass_depth = m_device.create_texture(target);
            target.format = rhi::Format::rg32_uint;
            target.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
            target.name = "glass visibility buffer";
            if (!m_glass_vis.valid()) m_glass_vis = m_device.create_texture(target);
        }
        if (m_glass_vis.valid() && m_glass_depth.valid()) { // (else out of memory: no glass this frame)
            rhi::RenderPassDesc glass;
            const rhi::LoadOp glass_load = m_glass_drawn ? rhi::LoadOp::load : rhi::LoadOp::clear;
            glass.colors[0] = {m_glass_vis, glass_load, {0.0f, 0.0f, 0.0f, 0.0f}};
            glass.depth = {m_glass_depth, glass_load, 0.0f};
            cmd.begin_render_pass(glass);
            draw_kind(cmd, data, (data.use_mesh_shaders ? m_raster_mesh : m_raster_vertex)[1],
                      1u << gpu::k_material_kind_glass, data.frame, gpu ? &m_cull : nullptr);
            cmd.end_render_pass();
            m_glass_drawn = true;
        }
        // Its last surfaces (glass_back_walls): the same again, the farthest kept.
        if (pass == 0) m_glass_far_drawn = false;
        const rhi::PipelineHandle far_pipeline = data.use_mesh_shaders ? m_glass_far_mesh : m_glass_far_vertex;
        if (m_glass_drawn && data.glass_back_walls && far_pipeline.valid()) {
            if (!m_glass_far_vis.valid() || !m_glass_far_depth.valid()) {
                rhi::TextureDesc target;
                target.width = m_width;
                target.height = m_height;
                target.format = rhi::Format::depth32_float;
                target.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
                target.name = "glass's last depth";
                if (!m_glass_far_depth.valid()) m_glass_far_depth = m_device.create_texture(target);
                target.format = rhi::Format::rg32_uint;
                target.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
                target.name = "glass's last visibility buffer";
                if (!m_glass_far_vis.valid()) m_glass_far_vis = m_device.create_texture(target);
            }
            if (m_glass_far_vis.valid() && m_glass_far_depth.valid()) { // (else out of memory: the nearest alone)
                rhi::RenderPassDesc last;
                const rhi::LoadOp last_load = m_glass_far_drawn ? rhi::LoadOp::load : rhi::LoadOp::clear;
                last.colors[0] = {m_glass_far_vis, last_load, {0.0f, 0.0f, 0.0f, 0.0f}};
                last.depth = {m_glass_far_depth, last_load, 1.0f};
                cmd.begin_render_pass(last);
                // (Small things alone: a pane's far face is not read, and a window behind a cup must not
                // take the place of the cup's far wall.)
                draw_kind(cmd, data, far_pipeline, (1u << gpu::k_material_kind_glass) | gpu::k_kinds_small, data.frame,
                          gpu ? &m_cull : nullptr);
                cmd.end_render_pass();
                m_glass_far_drawn = true;
            }
        }
    }
    cmd.end_timing();
}

void Renderer::draw_kinds(rhi::CommandList& cmd, const FrameData& data,
                          const std::array<rhi::PipelineHandle, 4>& pipelines, const rhi::TransientMemory& frame,
                          const CullBuffers* culled) {
    // A draw for each kind of material in the frame (opaque one-sided
    // first; each draw skips the other kinds' clusters). With one kind only,
    // the draw takes every cluster. (Glass, a kind past these, is in none.)
    const bool one_kind = (data.kinds & (data.kinds - 1u)) == 0u;
    for (u32 kind = 0; kind < gpu::k_material_kinds; ++kind) {
        if ((data.kinds & (1u << kind)) == 0u) continue;
        draw_kind(cmd, data, pipelines[kind], one_kind ? 0u : 1u << kind, frame, culled);
    }
}

void Renderer::draw_kind(rhi::CommandList& cmd, const FrameData& data, rhi::PipelineHandle pipeline, u32 kinds,
                         const rhi::TransientMemory& frame, const CullBuffers* culled) {
    cmd.set_pipeline(pipeline);
    gpu::RasterPush push{};
    push.kinds = kinds;
    push.materials = data.materials.descriptor;
    push.material_offset = data.materials.offset;
    push.material_count = data.material_count;
    push.frame = frame.descriptor;
    push.frame_offset = frame.offset;
    push.instances = data.instances.descriptor;
    push.instance_offset = data.instances.offset;
    push.meshes = data.meshes.descriptor;
    push.mesh_offset = data.meshes.offset;
    if (culled != nullptr) {
        push.visible = m_device.read_descriptor(culled->visible);
        push.visible_offset = 0;
        push.range = m_device.read_descriptor(culled->counters);
        push.range_offset = gpu::k_slot_range * 4;
    } else {
        push.visible = data.entries.descriptor;
        push.visible_offset = data.entries.offset;
        push.range = data.range.descriptor;
        push.range_offset = data.range.offset;
    }
    cmd.push(push);
    if (culled != nullptr && data.use_mesh_shaders) {
        cmd.dispatch_mesh_indirect(culled->args, gpu::k_args_raster);
    } else if (culled != nullptr) {
        cmd.draw_indirect(culled->args, gpu::k_args_raster + 16);
    } else if (data.use_mesh_shaders) {
        const u32 n = data.entry_count;
        cmd.dispatch_mesh(std::min(n, k_max_mesh_groups), groups_of(n, k_max_mesh_groups));
    } else {
        cmd.draw(k_vertices_per_cluster, data.entry_count);
    }
    ++m_stats.draws;
}

void Renderer::build_relief(rhi::CommandList& cmd, const FrameData& data, u32 pass) {
    // relief_build.slang's passes for this raster pass (its order there): after culling
    // listed the pass's clusters, before they are drawn.
    CullBuffers& c = m_cull;
    cmd.begin_timing("skin relief");
    gpu::ReliefPush p{};
    p.frame = data.frame.descriptor;
    p.frame_offset = data.frame.offset;
    p.instances = data.instances.descriptor;
    p.instance_offset = data.instances.offset;
    p.meshes = data.meshes.descriptor;
    p.mesh_offset = data.meshes.offset;
    p.materials = data.materials.descriptor;
    p.material_offset = data.materials.offset;
    p.material_count = data.material_count;
    p.skin_looks = data.skin_looks.descriptor;
    p.skin_looks_offset = data.skin_looks.offset;
    p.skin_look_count = data.skin_look_count;
    p.counters = m_device.write_descriptor(c.counters);
    p.visible = m_device.write_descriptor(c.visible);
    p.candidates = m_device.write_descriptor(m_relief_candidates);
    p.patches = m_device.write_descriptor(m_relief_patches);
    p.triangles = m_device.write_descriptor(m_relief_triangles);
    p.args = m_device.write_descriptor(c.args);
    p.pass = pass;
    p.capacity = m_relief_capacity;
    p.candidate_capacity = k_relief_candidates;
    // Every list ready for (more) writes: a repeat is a UAV barrier, so the last
    // dispatch's writes land.
    const auto writes = [&](bool with_args) {
        cull_barriers(cmd, c, with_args);
        for (const rhi::BufferHandle b : {m_relief_candidates, m_relief_patches, m_relief_triangles}) {
            cmd.barrier(b, rhi::ResourceState::shader_write);
        }
    };
    const auto step = [&](u32 mode) {
        writes(true);
        p.mode = mode;
        cmd.set_pipeline(m_relief_step);
        cmd.push(p);
        cmd.dispatch(1);
    };
    const auto wide = [&](rhi::PipelineHandle pipeline, u32 args) {
        writes(false);
        cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
        cmd.set_pipeline(pipeline);
        cmd.push(p);
        cmd.dispatch_indirect(c.args, args);
    };
    step(0);
    wide(m_relief_pick, gpu::k_args_relief_pick);
    step(1);
    wide(m_relief_need, gpu::k_args_relief_groups); // (the second pass's kept for the next frame's step)
    if (pass == 0) step(2);
    wide(m_relief_emit, gpu::k_args_relief_groups);
    step(3);
    cmd.end_timing();
}

void Renderer::draw_relief(rhi::CommandList& cmd, const FrameData& data) {
    // In the raster pass's render pass, after its plain clusters (raster() makes the
    // lists readable before it): the pass's refined triangles.
    const usize which = !m_multisampled ? 0 : m_sample_count == 8 ? 2 : 1;
    cmd.set_pipeline(m_raster_relief[which]);
    gpu::RasterPush push{};
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.instances = data.instances.descriptor;
    push.instance_offset = data.instances.offset;
    push.meshes = data.meshes.descriptor;
    push.mesh_offset = data.meshes.offset;
    push.visible = m_device.read_descriptor(m_cull.visible);
    push.visible_offset = 0;
    push.materials = data.materials.descriptor;
    push.material_offset = data.materials.offset;
    push.material_count = data.material_count;
    push.relief_patches = m_device.read_descriptor(m_relief_patches);
    push.relief_triangles = m_device.read_descriptor(m_relief_triangles);
    push.relief_counters = m_device.read_descriptor(m_cull.counters);
    push.skin_looks = data.skin_looks.descriptor;
    push.skin_looks_offset = data.skin_looks.offset;
    push.skin_look_count = data.skin_look_count;
    cmd.push(push);
    cmd.draw_indirect(m_cull.args, gpu::k_args_relief_draw);
    ++m_stats.draws;
}

bool Renderer::relief_ready() const {
    const usize which = !m_multisampled ? 0 : m_sample_count == 8 ? 2 : 1;
    return m_raster_relief[which].valid() && m_relief_patches.valid() && m_relief_triangles.valid() &&
           m_relief_candidates.valid();
}

void Renderer::build_hzb(rhi::CommandList& cmd) {
    cmd.begin_timing("HZB");
    // (Multisampled: from every sample, before they are sorted.)
    const rhi::TextureHandle depth = m_multisampled ? m_depth_samples : m_depth;
    cmd.barrier(depth, rhi::ResourceState::shader_read);
    cmd.barrier(m_hzb, rhi::ResourceState::shader_write);
    gpu::HzbPush push{};
    push.depth = m_device.read_descriptor(depth);
    push.hzb = m_device.write_descriptor(m_hzb);
    push.width = m_width;
    push.height = m_height;
    push.hzb_width = m_hzb_width;
    push.hzb_height = m_hzb_height;
    push.samples = m_sample_count;
    cmd.set_pipeline(m_multisampled ? m_hzb_first_samples : m_hzb_first);
    cmd.push(push);
    cmd.dispatch(groups_of(m_hzb_width, 8), groups_of(m_hzb_height, 8));
    cmd.set_pipeline(m_hzb_down);
    for (u32 mip = 1; mip < m_hzb_mips; ++mip) {
        cmd.barrier(m_hzb, rhi::ResourceState::shader_write); // waits for the mip above
        push.mip = mip;
        cmd.push(push);
        cmd.dispatch(groups_of(std::max(m_hzb_width >> mip, 1u), 8),
                     groups_of(std::max(m_hzb_height >> mip, 1u), 8));
    }
    cmd.barrier(m_hzb, rhi::ResourceState::shader_read);
    cmd.end_timing();
}

u32 Renderer::ensure_sample_targets(u32 samples) {
    const auto drop = [&] {
        for (rhi::TextureHandle* t : {&m_vis_samples, &m_depth_samples, &m_sample_groups}) {
            m_device.destroy(*t); // (deferred by the device until the GPU is done with them)
            *t = {};
        }
        m_sample_count = 0;
    };
    const auto make = [&](u32 count) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.samples = count;
        desc.format = rhi::Format::depth32_float;
        desc.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
        desc.name = "scene depth, multisampled";
        m_depth_samples = m_device.create_texture(desc);
        desc.format = rhi::Format::rg32_uint;
        desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        desc.name = "visibility buffer, multisampled";
        m_vis_samples = m_device.create_texture(desc);
        desc.samples = 1;
        desc.format = rhi::Format::r32_uint;
        desc.name = "multisampling: other surfaces";
        m_sample_groups = m_device.create_texture(desc);
        if (m_vis_samples.valid() && m_depth_samples.valid() && m_sample_groups.valid()) {
            m_sample_count = count;
            return true;
        }
        drop();
        m_samples_failed = count;
        log_error("render", count == 8 ? "multisampling: no room for the eight-sample targets"
                                       : "multisampling: no room for the four-sample targets");
        return false;
    };
    if (samples == 0 || !m_samples_ready) {
        if (m_sample_count != 0 || m_samples_failed != 0) {
            drop();
            m_samples_failed = 0; // tried again when next asked for
        }
        return 0;
    }
    // (ensure_targets drops them, and forgets what failed, when the frame's
    // size changes.) What failed at this size is not tried again each
    // frame: after eight, four; after four, none.
    if (m_samples_failed == 4) {
        return 0;
    }
    if (samples == 8 && (!m_samples8_ready || m_samples_failed == 8)) {
        samples = 4;
    }
    if (m_sample_count == samples) {
        return samples;
    }
    drop();
    if (make(samples)) {
        return samples;
    }
    return samples == 8 && make(4) ? 4u : 0u;
}

void Renderer::sort_samples(rhi::CommandList& cmd, const FrameData& data, bool gpu) {
    cmd.begin_timing("multisampling");
    cmd.barrier(m_vis_samples, rhi::ResourceState::shader_read);
    cmd.barrier(m_depth_samples, rhi::ResourceState::shader_read);
    gpu::SamplesPush push{};
    push.vis = m_device.read_descriptor(m_vis_samples);
    push.depth = m_device.read_descriptor(m_depth_samples);
    push.surfaces = std::clamp(m_sample_surfaces, 2u, 4u);
    push.instances = data.instances.descriptor != rhi::k_no_descriptor ? data.instances.descriptor : data.frame.descriptor;
    push.instance_offset = data.instances.offset;
    push.materials = data.materials.descriptor != rhi::k_no_descriptor ? data.materials.descriptor : data.frame.descriptor;
    push.material_offset = data.materials.offset;
    push.material_count = data.material_count;
    const bool tables = data.instances.descriptor != rhi::k_no_descriptor && data.materials.descriptor != rhi::k_no_descriptor;
    push.layered = !tables ? 0u : gpu::k_layered_leaves | (m_sample_hair_layers ? gpu::k_layered_hair : 0u);
    if (gpu && m_cull.visible.valid()) {
        cmd.barrier(m_cull.visible, rhi::ResourceState::shader_read);
        push.visible = m_device.read_descriptor(m_cull.visible);
        push.visible_offset = 0;
    } else {
        // (Nothing drawn: every sample is empty and the list is not read.)
        push.visible = data.entries.data != nullptr ? data.entries.descriptor : data.frame.descriptor;
        push.visible_offset = data.entries.offset;
    }
    rhi::RenderPassDesc pass;
    pass.color_count = 2;
    // Every pixel is written; the clears keep the targets' contents defined
    // where no draw is recorded, as on the null device.
    pass.colors[0] = {m_vis, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
    pass.colors[1] = {m_sample_groups, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
    pass.depth = {m_depth, rhi::LoadOp::clear, 0.0f};
    cmd.begin_render_pass(pass);
    cmd.set_pipeline(m_sample_count == 8 ? m_sort_samples8 : m_sort_samples);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
    cmd.barrier(m_sample_groups, rhi::ResourceState::shader_read);
    ++m_stats.draws;
    m_stats.multisampled = true;
    m_stats.samples = m_sample_count;
    cmd.end_timing();
}

void Renderer::cull_barriers(rhi::CommandList& cmd, const CullBuffers& c, bool with_args) {
    // Every list the culling shaders write, ready for (more) writes; a
    // repeat is a UAV barrier, so the previous dispatch's writes land.
    for (const rhi::BufferHandle b : {c.counters, c.queues[0], c.queues[1], c.visible, c.occluded_clusters,
                                      c.occluded_instances, m_streamer->requests(), m_streamer->usage()}) {
        cmd.barrier(b, rhi::ResourceState::shader_write);
    }
    if (with_args) {
        cmd.barrier(c.args, rhi::ResourceState::shader_write);
    }
}

gpu::CullPush Renderer::cull_push(const CullBuffers& c, const FrameData& data, const rhi::TransientMemory& frame,
                                  bool streaming_requests) {
    gpu::CullPush base{};
    base.frame = frame.descriptor;
    base.frame_offset = frame.offset;
    base.instances = data.instances.descriptor;
    base.instance_offset = data.instances.offset;
    base.meshes = data.meshes.descriptor;
    base.mesh_offset = data.meshes.offset;
    base.counters = m_device.write_descriptor(c.counters);
    base.visible = m_device.write_descriptor(c.visible);
    base.occluded_instances = m_device.write_descriptor(c.occluded_instances);
    base.occluded_clusters = m_device.write_descriptor(c.occluded_clusters);
    base.hzb = m_device.read_descriptor(m_hzb);
    base.args = m_device.write_descriptor(c.args);
    base.queue_capacity = c.queue_capacity;
    base.visible_capacity = c.visible_capacity;
    base.occluded_capacity = k_occluded_capacity;
    base.instance_capacity = c.instance_capacity;
    base.requests = m_device.write_descriptor(m_streamer->requests());
    // Without requests (shadow pages): what is loaded is drawn. The usage
    // marks still keep the groups they use loaded.
    base.request_capacity = streaming_requests ? GeometryStreamer::k_request_capacity : 0u;
    base.usage = m_device.write_descriptor(m_streamer->usage());
    base.request_counters = base.counters;
    base.foliage_from = ~0u; // (the frame's view: its foliage as grown)
    base.foliage_reach = 0.0f;
    return base;
}

void Renderer::cull_first_pass(rhi::CommandList& cmd, CullBuffers& c, const FrameData& data,
                               const gpu::CullPush& base) {
    cmd.barrier(m_hzb, rhi::ResourceState::shader_read);
    cull_barriers(cmd, c, true);
    cmd.set_pipeline(m_cull_reset);
    cmd.push(base);
    cmd.dispatch(1);

    // Pass 0: against last frame's HZB (when there is one, and occlusion is on).
    cull_barriers(cmd, c, false);
    {
        gpu::CullPush p = base;
        p.pass = 0;
        p.queue_out = m_device.write_descriptor(c.queues[0]);
        p.slot_out = gpu::level_slot(0, 0);
        cmd.set_pipeline(m_cull_instances);
        cmd.push(p);
        cmd.dispatch(groups_of(data.instance_count, 64));
    }
    cull_walk(cmd, c, base, data, 0);
    cull_prepare(cmd, c, base, 0, 1, 0, c.visible_capacity, gpu::k_args_raster);
}

void Renderer::cull_prepare(rhi::CommandList& cmd, const CullBuffers& c, const gpu::CullPush& base, u32 pass,
                            u32 mode, u32 slot_in, u32 capacity, u32 arg_offset) {
    cull_barriers(cmd, c, true);
    gpu::CullPush p = base;
    p.pass = pass;
    p.mode = mode;
    p.slot_in = slot_in;
    p.queue_capacity = capacity;
    p.arg_offset = arg_offset;
    cmd.set_pipeline(m_cull_prepare);
    cmd.push(p);
    cmd.dispatch(1);
}

void Renderer::cull_walk(rhi::CommandList& cmd, const CullBuffers& c, const gpu::CullPush& base,
                         const FrameData& data, u32 pass) {
    for (u32 level = 0; level < data.tree_levels; ++level) {
        cull_prepare(cmd, c, base, pass, 0, gpu::level_slot(pass, level), c.queue_capacity, gpu::k_args_traverse);
        cull_barriers(cmd, c, false);
        cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
        gpu::CullPush p = base;
        p.pass = pass;
        p.queue_in = m_device.write_descriptor(c.queues[level % 2]);
        p.queue_out = m_device.write_descriptor(c.queues[(level + 1) % 2]);
        p.slot_in = gpu::level_slot(pass, level);
        p.slot_out = gpu::level_slot(pass, level + 1);
        cmd.set_pipeline(m_cull_traverse);
        cmd.push(p);
        cmd.dispatch_indirect(c.args, gpu::k_args_traverse);
    }
}

// What grime lays on walls (assets/wear_*.bc4). False: one could not be made (none is drawn).
bool Renderer::wear_pictures() {
    const std::span<const std::uint8_t> pictures[3] = {assets::wear_snow(), assets::wear_streaks(), assets::wear_algae()};
    for (u32 k = 0; k < 3; ++k) {
        if (m_wear[k].valid()) continue;
        rhi::TextureDesc desc;
        desc.width = 2048;
        desc.height = 2048;
        desc.format = rhi::Format::bc4_unorm;
        desc.usage = rhi::TextureUsage::sampled;
        desc.mips = 10; // (2048 to 4)
        desc.name = "grime: a picture laid on walls";
        if (pictures[k].size() != rhi::texture_bytes(desc)) {
            log_error("render", "a built-in grime picture is not the size its description has (assets/wear_*.bc4)");
            return false;
        }
        m_wear[k] = m_device.create_texture(desc, pictures[k]);
        if (!m_wear[k].valid()) return false;
    }
    return true;
}

// The ground's heights moved on (uploads within the budget) and their table made, in a frame the foliage
// pass did not run.
void Renderer::take_ground_heights(rhi::CommandList& cmd) {
    GroundTileStore::Frame heights;
    m_bed_on = m_foliage_heights->update(cmd, std::max<u64>(m_desc.foliage_ground_bytes_per_frame, 1), true, heights);
    m_bed_asked = true;
    m_bed_table = heights.table.descriptor;
    m_bed_table_offset = heights.table.offset;
    m_bed_mask = heights.table_mask;
    m_bed_pool = heights.pool;
}

// Where a shader finds them from `view` (m_bed_on and a grid set; `on` 1).
gpu::WaterBed Renderer::ground_heights_of(const View& view) const {
    const double tile = m_foliage_heights->tile_size();
    const double tx = std::clamp(std::floor(view.position.x / tile), -2147483648.0, 2147483647.0);
    const double tz = std::clamp(std::floor(view.position.z / tile), -2147483648.0, 2147483647.0);
    gpu::WaterBed bed;
    bed.table = m_bed_table;
    bed.table_offset = m_bed_table_offset;
    bed.mask = m_bed_mask;
    bed.pool = m_device.read_descriptor(m_bed_pool);
    bed.samples = m_foliage_heights->samples();
    bed.spacing = static_cast<float>(tile / m_foliage_heights->samples());
    bed.tile_x = static_cast<i32>(tx);
    bed.tile_z = static_cast<i32>(tz);
    bed.corner_x = static_cast<float>(tx * tile - view.position.x);
    bed.corner_z = static_cast<float>(tz * tile - view.position.z);
    bed.eye_y = static_cast<float>(view.position.y);
    bed.on = 1;
    return bed;
}

// GPU foliage (foliage.slang): the ground's heights and crush uploaded within the budget (every frame,
// grown or not), then a dispatch a kind writes what grows into the instance buffer's room after the
// scene's (their not-drawn bits cleared), before culling.
void Renderer::grow_foliage(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, float distance) {
    const bool growing = m_foliage_grown > 0 && data.instances.buffer.valid();
    // One budget for the three stores, the heights first (each still sends a tile a frame at least).
    u64 budget = std::max<u64>(m_desc.foliage_ground_bytes_per_frame, 1);
    const auto rest = [&](const GroundTileStore::Frame& f) { budget = std::max<u64>(budget - std::min(budget, f.sent), 1); };
    GroundTileStore::Frame heights, crush, mask;
    // (The table also for a sea with no foliage grown: its swell reads the bed from it.)
    const bool bed = !frame.seas.empty() && m_foliage_heights->tiles() > 0 && frame.settings.water &&
                     (frame.settings.water_shoaling || frame.settings.water_breakers);
    // (And for dirt splashed up from the ground, shading's.)
    const bool grimy = data.grime_ground && frame.settings.grime && m_foliage_heights->tiles() > 0;
    const bool have_heights = m_foliage_heights->update(cmd, budget, growing || bed || grimy, heights);
    m_bed_asked = true;
    m_bed_on = have_heights && (growing || bed || grimy);
    m_bed_table = heights.table.descriptor;
    m_bed_table_offset = heights.table.offset;
    m_bed_mask = heights.table_mask;
    m_bed_pool = heights.pool;
    rest(heights);
    const bool have_crush = m_foliage_crush->update(cmd, budget, growing, crush);
    rest(crush);
    const bool have_mask = m_foliage_mask->update(cmd, budget, growing, mask);
    m_stats.foliage_ground_waiting = static_cast<u32>(foliage_ground_waiting());
    m_stats.foliage_kinds = 0;
    if (!growing || !have_heights) return;
    if (!m_foliage_counter.valid()) {
        rhi::BufferDesc desc;
        desc.size = 16;
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "foliage counter";
        m_foliage_counter = m_device.create_buffer(desc);
        if (!m_foliage_counter.valid()) return;
    }
    const DVec3 eye = frame.view.position;
    const double tile = m_foliage_heights->tile_size();
    const double tx = std::clamp(std::floor(eye.x / tile), -2147483648.0, 2147483647.0);
    const double tz = std::clamp(std::floor(eye.z / tile), -2147483648.0, 2147483647.0);
    // Asking for more than its room (counted on the GPU, a few frames late): thinned alike over
    // all kinds, so which are left out does not hang on the order the GPU happens to run in.
    if (m_foliage_thin_wait > 0) {
        --m_foliage_thin_wait;
    } else if (m_gpu_stats.from_gpu) {
        const float room = static_cast<float>(m_foliage_grown);
        const float wanted = static_cast<float>(m_gpu_stats.foliage_wanted); // (at the share then)
        float next = m_foliage_thin;
        if (wanted > 0.95f * room) {
            next = m_foliage_thin * std::max(0.5f, 0.9f * room / wanted);
        } else if (m_foliage_thin < 1.0f && wanted < 0.75f * room) {
            next = m_foliage_thin * std::min(1.1f, 0.85f * room / std::max(wanted, 1.0f));
        }
        next = std::clamp(next, 1.0f / 64.0f, 1.0f);
        if (next != m_foliage_thin) {
            m_foliage_thin = next;
            m_foliage_thin_wait = 6; // (the readback is up to three frames behind)
        }
    }
    const float cover = std::min(1.4f, 1.0f / std::sqrt(m_foliage_thin)); // (what is left grown to cover)
    m_stats.foliage_thin = m_foliage_thin;
    const u32 material_count = data.material_count;
    std::vector<gpu::FoliageGrow> table;
    table.reserve(m_foliage_kinds.size());
    // Far grass (terrain.slang's far_grass): off at 0; how strongly blades shade the ground near
    // (the far look's darkening takes over as that fades).
    const float far_setting = std::isfinite(frame.settings.far_grass) ? std::clamp(frame.settings.far_grass, 0.0f, 1.0f) : 1.0f;
    const float near_shade = std::isfinite(frame.settings.grass_shade) ? std::clamp(frame.settings.grass_shade, 0.0f, 1.0f) : 1.0f;
    for (const FoliageKind& f : m_foliage_kinds) {
        gpu::FoliageGrow g;
        const double s = std::max(f.spacing, k_min_foliage_spacing);
        // (At most 1024 points a side: the reach held to 512 spacings.)
        const double reach = std::min(std::clamp(static_cast<double>(f.reach) * distance, 0.0, double{k_max_foliage_reach}), 512.0 * s);
        const double i0 = std::floor((eye.x - reach) / s), i1 = std::floor((eye.x + reach) / s);
        const double j0 = std::floor((eye.z - reach) / s), j1 = std::floor((eye.z + reach) / s);
        if (!(std::fabs(i0) < 2.0e9 && std::fabs(i1) < 2.0e9 && std::fabs(j0) < 2.0e9 && std::fabs(j1) < 2.0e9)) continue;
        g.frame = data.frame.descriptor;
        g.frame_offset = data.frame.offset;
        g.instances = m_device.write_descriptor(data.instances.buffer);
        g.first = m_store->generated_first() + m_assembly_room; // (after the assemblies' parts)
        g.capacity = m_foliage_grown;
        g.anchor = m_store->generated_anchor();
        g.counter = m_device.write_descriptor(m_foliage_counter);
        g.meshes = data.meshes.descriptor;
        g.mesh_offset = data.meshes.offset;
        g.mesh = f.mesh;
        g.material = f.material < material_count ? f.material : material_count; // the default, last
        g.seed = f.seed;
        g.spacing = static_cast<float>(s);
        g.density = std::clamp(f.density, 0.0f, 1.0f) * m_foliage_thin;
        g.jitter = std::clamp(f.jitter, 0.0f, 1.0f);
        g.scale_min = std::max(0.0f, std::min(f.scale_min, f.scale_max)) * cover;
        g.scale_max = std::max(f.scale_min, f.scale_max) * cover;
        g.height_min = f.height_min;
        g.height_max = f.height_max;
        g.slope_min = std::cos(degrees_to_radians(std::clamp(f.slope_min, 0.0f, 90.0f)));
        g.slope_max = std::cos(degrees_to_radians(std::clamp(f.slope_max, 0.0f, 90.0f)));
        g.align = std::clamp(f.align, 0.0f, 1.0f);
        g.sink = std::isfinite(f.sink) ? f.sink : 0.0f;
        g.clump_size = std::isfinite(f.clump_size) && f.clump_size > 0.0f ? f.clump_size : 0.0f;
        g.clumping = std::clamp(f.clumping, 0.0f, 1.0f);
        g.reach = static_cast<float>(reach);
        g.i0 = static_cast<i32>(i0);
        g.j0 = static_cast<i32>(j0);
        g.side = static_cast<u32>(std::max(i1 - i0, j1 - j0)) + 1;
        g.base_x = static_cast<float>(i0 * s - eye.x);
        g.base_z = static_cast<float>(j0 * s - eye.z);
        if (g.clump_size > 0.0f) {
            const double size = g.clump_size;
            const double kx = std::clamp(std::floor(eye.x / size), -2.0e9, 2.0e9), kz = std::clamp(std::floor(eye.z / size), -2.0e9, 2.0e9);
            g.knot_x = static_cast<i32>(kx);
            g.knot_z = static_cast<i32>(kz);
            g.knot_offset_x = static_cast<float>(eye.x - kx * size);
            g.knot_offset_z = static_cast<float>(eye.z - kz * size);
        }
        g.eye_y = static_cast<float>(eye.y);
        g.heights_table = heights.table.descriptor;
        g.heights_table_offset = heights.table.offset;
        g.heights_mask = heights.table_mask;
        g.heights_pool = m_device.read_descriptor(heights.pool);
        g.heights_samples = m_foliage_heights->samples();
        g.heights_spacing = static_cast<float>(tile / m_foliage_heights->samples());
        g.crush_pool = rhi::k_no_descriptor;
        if (have_crush) {
            g.crush_table = crush.table.descriptor;
            g.crush_table_offset = crush.table.offset;
            g.crush_mask = crush.table_mask;
            g.crush_pool = m_device.read_descriptor(crush.pool);
        }
        g.crush_texel = static_cast<float>(tile / k_foliage_crush_side);
        // Masked (a bit of the mask's texels): no mask uploaded, none grows.
        g.mask_bit = f.mask < k_max_foliage_kinds ? f.mask : rhi::k_no_descriptor;
        g.mask_pool = rhi::k_no_descriptor;
        if (g.mask_bit != rhi::k_no_descriptor && have_mask) {
            g.mask_table = mask.table.descriptor;
            g.mask_table_offset = mask.table.offset;
            g.mask_mask = mask.table_mask;
            g.mask_pool = m_device.read_descriptor(mask.pool);
        }
        g.mask_texel = static_cast<float>(tile / k_foliage_mask_side);
        // Blades (its material's flag, set as the materials went up) shade the ground and each other.
        const bool blades = f.material < m_gpu_materials.size() && (m_gpu_materials[f.material].flags & gpu::k_material_blades) != 0u;
        g.shade = f.counts && blades ? 1u : 0u;
        g.tint = far_grass_leaf(f, s) * far_setting * (std::isfinite(f.share) ? std::clamp(f.share, 0.0f, 1.0f) : 1.0f);
        g.far_bits = (f.far_without_mask ? 1u : 0u) |
                     (blades || f.among_blades ? static_cast<u32>(std::lround(near_shade * 255.0f)) << 8 : 0u);
        // Its colour from afar: the material's, by its texture's average where alpha keeps it.
        Vec3 c;
        const Material fallback{}; // (the default, last in the GPU's table, as g.material falls back to)
        {
            const Material& m = f.material < frame.materials.size() ? frame.materials[f.material] : fallback;
            const Vec3 a = m.base_color_texture != k_no_texture ? m.base_color_average : Vec3{1.0f, 1.0f, 1.0f};
            c = {m.base_color.x * a.x, m.base_color.y * a.y, m.base_color.z * a.z};
            // (Turned with the year, as its blades are near by.)
            const u32 turns = f.material < m_gpu_materials.size() ? m_gpu_materials[f.material].flags : 0u;
            if ((turns & (gpu::k_material_season_leaves | gpu::k_material_season_grass)) != 0u) {
                c = season_color(c, finite_in(frame.season_turned, 0.0f, 1.0f, 0.0f), finite_in(frame.season_withered, 0.0f, 1.0f, 0.0f),
                                 0.4f, 0.5f, (turns & gpu::k_material_season_grass) != 0u);
            }
        }
        const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
        g.far_color[0] = unit(c.x);
        g.far_color[1] = unit(c.y);
        g.far_color[2] = unit(c.z);
        g.crush_now = frame.crush_now;
        g.tile_x = static_cast<i32>(tx);
        g.tile_z = static_cast<i32>(tz);
        g.origin_x = static_cast<float>(eye.x - tx * tile);
        g.origin_z = static_cast<float>(eye.z - tz * tile);
        table.push_back(g);
    }
    if (table.empty()) return;
    const rhi::TransientMemory params = cmd.upload_array<gpu::FoliageGrow>(table);
    const u32 zero[4] = {};
    const rhi::TransientMemory cleared = cmd.upload_array<u32>(zero);
    if (params.data == nullptr || cleared.data == nullptr) return;
    cmd.begin_timing("foliage");
    cmd.barrier(m_foliage_counter, rhi::ResourceState::copy_dest);
    cmd.copy_buffer(m_foliage_counter, 0, cleared.buffer, cleared.offset, 16);
    cmd.barrier(m_foliage_counter, rhi::ResourceState::shader_write);
    cmd.barrier(data.instances.buffer, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_foliage_grow);
    for (usize k = 0; k < table.size(); ++k) {
        gpu::FoliagePush p{params.descriptor, static_cast<u32>(params.offset + k * sizeof(gpu::FoliageGrow))};
        cmd.push(p);
        cmd.dispatch(groups_of(table[k].side * table[k].side, 64)); // (kinds take slots by an atomic: no waits between)
    }
    cmd.barrier(data.instances.buffer, rhi::ResourceState::shader_read);
    far_grass(cmd, table);
    // (Not when it is off.)
    const float shade = frame.settings.grass_shade;
    if (!std::isfinite(shade) || shade > 0.0f) { // (a bad number shades at 1, as shading takes it)
        shade_grass(cmd, params, table, eye);
    }
    cmd.end_timing();
    m_stats.foliage_kinds = static_cast<u32>(table.size());
}

// --- Assemblies (assembly.slang) ---

bool Renderer::is_assembly(MeshId far) const { return far < m_assembly_of.size() && m_assembly_of[far] != 0; }

bool Renderer::set_assembly(MeshId far, std::span<const AssemblyPart> parts, float far_error) {
    if (parts.empty()) {
        remove_assembly(far);
        return true;
    }
    const auto plain = [this](MeshId id) {
        return id < m_meshes.size() && m_meshes[id].live && m_meshes[id].skin == nullptr &&
               std::find(m_builtin.begin(), m_builtin.end(), id) == m_builtin.end();
    };
    if (!plain(far) || parts.size() > geometry::k_max_assembly_placements || !std::isfinite(far_error) || !(far_error > 0.0f)) {
        return false;
    }
    AssemblySlot slot;
    slot.far = far;
    slot.far_error = far_error;
    slot.placements.reserve(parts.size());
    for (const AssemblyPart& p : parts) {
        const bool finite = std::isfinite(p.position.x) && std::isfinite(p.position.y) && std::isfinite(p.position.z) &&
                            std::isfinite(p.scale.x) && std::isfinite(p.scale.y) && std::isfinite(p.scale.z) &&
                            std::isfinite(p.rotation.x) && std::isfinite(p.rotation.y) && std::isfinite(p.rotation.z) &&
                            std::isfinite(p.rotation.w);
        if (!finite || !plain(p.mesh) || p.mesh == far) return false;
        const Mat4 m = mat4_from_transform(p.position, normalize(p.rotation), p.scale);
        gpu::AssemblyPlacement g{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) g.rows[r * 4 + c] = m.at(r, c);
        }
        g.mesh = p.mesh;
        g.max_scale = std::max({std::fabs(p.scale.x), std::fabs(p.scale.y), std::fabs(p.scale.z)});
        slot.placements.push_back(g);
        if (std::find(slot.parts.begin(), slot.parts.end(), p.mesh) == slot.parts.end()) slot.parts.push_back(p.mesh);
    }
    if (m_assembly_of.size() <= far) m_assembly_of.resize(far + 1, 0);
    if (m_assembly_of[far] != 0) {
        m_assemblies[m_assembly_of[far] - 1] = std::move(slot);
    } else {
        m_assemblies.push_back(std::move(slot));
        m_assembly_of[far] = static_cast<u32>(m_assemblies.size());
    }
    m_assemblies_changed = true;
    return true;
}

void Renderer::remove_assembly(MeshId far) {
    if (!is_assembly(far)) return;
    const u32 k = m_assembly_of[far] - 1;
    m_assembly_of[far] = 0;
    if (k + 1 != m_assemblies.size()) {
        m_assemblies[k] = std::move(m_assemblies.back());
        m_assembly_of[m_assemblies[k].far] = k + 1;
    }
    m_assemblies.pop_back();
    m_assemblies_changed = true;
}

bool Renderer::upload_assemblies(rhi::CommandList& cmd) {
    if (!m_assemblies_changed && m_assembly_placements.valid()) return true;
    u32 total = 0;
    for (const AssemblySlot& a : m_assemblies) total += static_cast<u32>(a.placements.size());
    // (Made a size up, and kept: a plant set again costs its copy, not a buffer.)
    const auto grow = [this](rhi::BufferHandle& b, u64& room, u64 bytes, const char* name) {
        if (b.valid() && room >= bytes) return true;
        m_device.destroy(b);
        rhi::BufferDesc desc;
        desc.size = std::max<u64>(std::bit_ceil(bytes), 256);
        room = desc.size;
        desc.usage = rhi::BufferUsage::shader_read;
        desc.name = name;
        b = m_device.create_buffer(desc);
        return b.valid();
    };
    if (!grow(m_assembly_placements, m_assembly_placement_bytes, u64{std::max(total, 1u)} * sizeof(gpu::AssemblyPlacement),
              "assembly placements") ||
        !grow(m_assembly_entries, m_assembly_entry_bytes, u64{std::max<usize>(m_assemblies.size(), 1)} * sizeof(gpu::AssemblyEntry),
              "assembly entries")) {
        return false;
    }
    std::vector<gpu::AssemblyEntry> entries;
    entries.reserve(m_assemblies.size());
    std::vector<gpu::AssemblyPlacement> all;
    all.reserve(total);
    for (const AssemblySlot& a : m_assemblies) {
        entries.push_back({static_cast<u32>(all.size()), static_cast<u32>(a.placements.size()), a.far_error});
        all.insert(all.end(), a.placements.begin(), a.placements.end());
    }
    if (!all.empty()) {
        // (In pieces a transient allocation holds.)
        constexpr usize k_piece = rhi::k_max_transient_allocation / sizeof(gpu::AssemblyPlacement);
        for (usize at = 0; at < all.size(); at += k_piece) {
            const std::span<const gpu::AssemblyPlacement> piece(all.data() + at, std::min(k_piece, all.size() - at));
            const rhi::TransientMemory up = cmd.upload_array(piece);
            if (up.data == nullptr) return false;
            cmd.barrier(m_assembly_placements, rhi::ResourceState::copy_dest);
            cmd.copy_buffer(m_assembly_placements, at * sizeof(gpu::AssemblyPlacement), up.buffer, up.offset,
                            piece.size() * sizeof(gpu::AssemblyPlacement));
        }
        const rhi::TransientMemory up = cmd.upload_array<gpu::AssemblyEntry>(entries);
        if (up.data == nullptr) return false;
        cmd.barrier(m_assembly_entries, rhi::ResourceState::copy_dest);
        cmd.copy_buffer(m_assembly_entries, 0, up.buffer, up.offset, entries.size() * sizeof(gpu::AssemblyEntry));
    }
    cmd.barrier(m_assembly_placements, rhi::ResourceState::shader_read);
    cmd.barrier(m_assembly_entries, rhi::ResourceState::shader_read);
    m_assembly_placement_count = total;
    m_assemblies_changed = false;
    return true;
}

void Renderer::pick_assemblies(const FrameInput& frame, u32 height, bool on) {
    // A plant goes to parts where its far mesh would show its error: more than the frame's LOD
    // threshold in pixels, from its sphere's nearest point (projected_error's measure), within the
    // reach. Once in parts it stays so until that falls under 0.8 of the threshold (no flicker of
    // shadows at the edge). The view's frustum is left aside: a plant behind the camera casts the
    // same shadow as one in front, and turning round changes nothing. The nearest win the room.
    const RenderSettings& settings = frame.settings;
    const float reach = std::isfinite(settings.assembly_reach) ? std::clamp(settings.assembly_reach, 0.0f, 100000.0f) : 0.0f;
    const float fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
    const double pixels_per_unit = 0.5 / std::tan(fov * 0.5) * static_cast<double>(std::max(height, 1u));
    const double threshold = double(lod_error_of(settings)) * m_super_scale;
    const double near_plane = std::max(double(frame.view.near_plane), 1e-4);
    struct Wanted {
        double d;
        u32 instance;
        u32 assembly;
        u32 count;
        DVec3 min, max;
    };
    static thread_local std::vector<Wanted> wanted;
    wanted.clear();
    u64 parts_wanted = 0;
    if (on && reach > 0.0f) {
        for (const u32 i : m_valid) {
            if (i >= frame.instances.size()) continue;
            const Instance& in = frame.instances[i];
            if (in.mesh >= m_assembly_of.size() || m_assembly_of[in.mesh] == 0) continue;
            const geometry::ClusterMesh* m = mesh(in.mesh);
            if (m == nullptr) continue;
            const u32 a = m_assembly_of[in.mesh] - 1;
            const double big = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
            const double r = (length(m->bounds.center) + m->bounds.radius) * big;
            const DVec3 to = in.position - frame.view.position;
            const double d = std::max(std::sqrt(dot(to, to)) - r, 0.0);
            if (!(d <= reach)) continue;
            const auto was = std::lower_bound(m_assembly_near.begin(), m_assembly_near.end(), i,
                                              [](const AssemblyNear& n, u32 k) { return n.instance < k; });
            const bool near_before = was != m_assembly_near.end() && was->instance == i;
            const double pixels = double(m_assemblies[a].far_error) * big / std::max(d, near_plane) * pixels_per_unit;
            if (!(pixels > threshold * (near_before ? 0.8 : 1.0))) continue;
            const u32 count = static_cast<u32>(m_assemblies[a].placements.size());
            parts_wanted += count;
            const DVec3 half{r, r, r};
            wanted.push_back({d, i, a, count, in.position - half, in.position + half});
        }
    }
    // The room: the most parts asked for so far, in powers of two (made as more plants come near,
    // not every frame), within the setting.
    const u32 cap = std::min(m_desc.assembly_instances, 1u << 22);
    if (parts_wanted > m_assembly_kept && m_assembly_kept < cap) {
        u32 room = std::max(m_assembly_kept, 4096u);
        while (room < parts_wanted && room < cap) room *= 2;
        m_assembly_kept = std::min(room, cap);
    }
    const u32 room = std::min(m_assembly_kept, cap);
    std::sort(wanted.begin(), wanted.end(), [](const Wanted& x, const Wanted& y) {
        return x.d < y.d || (x.d == y.d && x.instance < y.instance);
    });
    m_assembly_near_next.clear();
    u32 written = 0;
    for (const Wanted& w : wanted) {
        if (w.count > room - written) break; // (the nearest first; past the first that won't fit, far meshes)
        m_assembly_items.insert(m_assembly_items.end(), {w.instance, w.assembly, written, 0u});
        written += w.count;
        m_assembly_near_next.push_back({w.instance, w.min, w.max});
    }
    m_assembly_room = m_assembly_items.empty() ? 0u : room;
    m_assembly_stats = {written, static_cast<u32>(std::min<u64>(parts_wanted, ~0u)),
                        static_cast<u32>(m_assembly_near_next.size())};
    // Shadows: what changed between parts and far mesh drawn again there (both within its far
    // error of each other, but a cached page would keep the other's leaves).
    std::sort(m_assembly_near_next.begin(), m_assembly_near_next.end(),
              [](const AssemblyNear& x, const AssemblyNear& y) { return x.instance < y.instance; });
    m_assembly_dirty.clear();
    const auto dirty = [this](const AssemblyNear& n) {
        if (m_shadows != nullptr) m_shadows->invalidate(n.min, n.max);
        m_assembly_dirty.emplace_back(n.min, n.max); // (the lamps' tiles: render adds them to m_local_changed)
    };
    usize x = 0, y = 0;
    while (x < m_assembly_near.size() || y < m_assembly_near_next.size()) {
        if (y == m_assembly_near_next.size() ||
            (x < m_assembly_near.size() && m_assembly_near[x].instance < m_assembly_near_next[y].instance)) {
            dirty(m_assembly_near[x++]);
        } else if (x == m_assembly_near.size() || m_assembly_near_next[y].instance < m_assembly_near[x].instance) {
            dirty(m_assembly_near_next[y++]);
        } else {
            ++x;
            ++y;
        }
    }
    std::swap(m_assembly_near, m_assembly_near_next);
}

void Renderer::expand_assemblies(rhi::CommandList& cmd, const FrameData& data) {
    if (m_assembly_room == 0 || m_assembly_items.empty() || !data.instances.buffer.valid() || !m_assembly_emit.valid()) return;
    if (!upload_assemblies(cmd)) {
        if (!m_assembly_logged) {
            m_assembly_logged = true;
            log_error("render", "could not upload the assemblies' parts (out of GPU memory?); plants drawn as their far meshes");
        }
        return;
    }
    const rhi::TransientMemory items = cmd.upload_array<u32>(m_assembly_items);
    if (items.data == nullptr) return;
    const u32 count = static_cast<u32>(m_assembly_items.size() / gpu::k_assembly_item_words);
    gpu::AssemblyPush p;
    p.frame = data.frame.descriptor;
    p.frame_offset = data.frame.offset;
    p.instances = m_device.write_descriptor(data.instances.buffer);
    p.placements = m_device.read_descriptor(m_assembly_placements);
    p.entries = m_device.read_descriptor(m_assembly_entries);
    p.items = items.descriptor;
    p.items_offset = static_cast<u32>(items.offset);
    p.item_count = count;
    p.first = m_store->generated_first();
    p.capacity = m_assembly_room;
    p.anchor = m_store->generated_anchor();
    cmd.begin_timing("assemblies");
    cmd.barrier(data.instances.buffer, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_assembly_emit);
    cmd.push(p);
    cmd.dispatch(std::min(count, 65535u), groups_of(count, 65535u));
    cmd.barrier(data.instances.buffer, rhi::ResourceState::shader_read);
    cmd.end_timing();
}

// The leaf a square metre of ground a kind stands for, unthinned (the ground past it stands for all
// of it): density x its mesh's radius x top x mean squared scale / spacing squared, as cs_shade
// weighs it; its density alone while the mesh is not here.
float Renderer::far_grass_leaf(const FoliageKind& f, double spacing) const {
    const float density = std::isfinite(f.density) ? std::clamp(f.density, 0.0f, 1.0f) : 0.0f;
    if (f.mesh >= m_meshes.size() || !m_meshes[f.mesh].live || m_meshes[f.mesh].data == nullptr) return density;
    const Mesh& m = m_meshes[f.mesh];
    const float r = m.data->bounds.radius, top = m.top;
    if (!(r > 0.0f) || !(top > 0.0f) || !std::isfinite(r) || !std::isfinite(top)) return density;
    const float lo = std::max(0.0f, std::min(f.scale_min, f.scale_max)), hi = std::max(0.0f, std::max(f.scale_min, f.scale_max));
    const double leaf = static_cast<double>(density) * r * top * ((lo * lo + lo * hi + hi * hi) / 3.0) / (spacing * spacing);
    return std::isfinite(leaf) ? static_cast<float>(std::min(leaf, 64.0)) : density;
}

// The ground's far grass (terrain.slang's far_grass): this frame's kinds, with their count first, for
// the terrain pass (its push constants hold no more than a buffer's descriptor).
void Renderer::far_grass(rhi::CommandList& cmd, std::span<const gpu::FoliageGrow> table) {
    if (!m_far_grass.valid()) return;
    bool any = false;
    for (const gpu::FoliageGrow& g : table) any = any || g.tint > 0.0f;
    if (!any) return;
    const usize kinds = std::min<usize>(table.size(), k_max_foliage_kinds);
    std::vector<u8> bytes(16 + kinds * sizeof(gpu::FoliageGrow), 0);
    const u32 count = static_cast<u32>(kinds);
    std::memcpy(bytes.data(), &count, sizeof(count));
    std::memcpy(bytes.data() + 16, table.data(), kinds * sizeof(gpu::FoliageGrow));
    const rhi::TransientMemory up = cmd.upload(bytes);
    if (up.data == nullptr) return;
    cmd.barrier(m_far_grass, rhi::ResourceState::copy_dest);
    cmd.copy_buffer(m_far_grass, 0, up.buffer, up.offset, bytes.size());
    cmd.barrier(m_far_grass, rhi::ResourceState::shader_read);
    m_far_grass_ready = true;
}

// The grass's shade (foliage.slang's cs_shade, foliage.h): the blade kinds' leaf over the ground on a
// grid about the camera, fixed in the world (texel edges on multiples of its size), for shading.
void Renderer::shade_grass(rhi::CommandList& cmd, const rhi::TransientMemory& params,
                           std::span<const gpu::FoliageGrow> table, const DVec3& eye) {
    float reach = 0.0f; // the furthest blades shading
    for (const gpu::FoliageGrow& g : table) {
        if (g.shade != 0u) reach = std::max(reach, g.reach);
    }
    if (!(reach > 0.0f) || !m_grass_shade.valid()) return;
    const double t = foliage_shade_texel(reach);
    const double half = 0.5 * k_foliage_shade_side;
    const double cx = std::clamp(std::floor(eye.x / t), -2.0e9, 2.0e9), cz = std::clamp(std::floor(eye.z / t), -2.0e9, 2.0e9);
    gpu::FoliagePush p;
    p.params = params.descriptor;
    p.params_offset = static_cast<u32>(params.offset);
    p.kinds = static_cast<u32>(table.size());
    p.target = m_device.write_descriptor(m_grass_shade);
    p.base_x = static_cast<float>((cx - half) * t - eye.x);
    p.base_z = static_cast<float>((cz - half) * t - eye.z);
    p.texel = static_cast<float>(t);
    p.side = k_foliage_shade_side;
    p.reach = reach;
    p.edge = static_cast<float>((half - 1.0) * t); // (texels past the camera's: the grid's reach each way, less one)
    cmd.barrier(m_grass_shade, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_foliage_shade);
    cmd.push(p);
    cmd.dispatch(groups_of(k_foliage_shade_side, 8), groups_of(k_foliage_shade_side, 8), 1);
    cmd.barrier(m_grass_shade, rhi::ResourceState::shader_read);
    m_grass_base_x = p.base_x;
    m_grass_base_z = p.base_z;
    m_grass_texel = p.texel;
    m_grass_reach = std::min(reach, static_cast<float>(half * t * 1.4143));
    m_grass_shaded = true;
}

void Renderer::cull_on_gpu(rhi::CommandList& cmd, const FrameData& data) {
    CullBuffers& c = m_cull;
    // Timed apart from the raster passes and HZB builds between them.
    cmd.begin_timing("culling");
    gpu::CullPush base = cull_push(c, data, data.frame, true);
    // Skin relief's surface past its clusters' bounds (the main view's alone: shadows and
    // mirrors draw the plain triangles).
    if (data.relief && data.relief_reach.data != nullptr) {
        base.relief_reach = data.relief_reach.descriptor;
        base.relief_reach_offset = data.relief_reach.offset;
        base.relief_reach_count = data.material_count;
    }
    cull_first_pass(cmd, c, data, base);
    cmd.end_timing();
    if (data.relief) build_relief(cmd, data, 0);
    raster(cmd, data, 0, true);

    if (data.occlusion) {
        // Pass 1: what pass 0 found hidden, against the HZB of what it drew.
        build_hzb(cmd);
        cmd.begin_timing("culling");
        cull_prepare(cmd, c, base, 1, 0, gpu::k_slot_occluded_instances, c.instance_capacity, gpu::k_args_instances);
        cull_prepare(cmd, c, base, 1, 0, gpu::k_slot_occluded_clusters, k_occluded_capacity, gpu::k_args_retest);
        cull_barriers(cmd, c, false);
        cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
        gpu::CullPush p = base;
        p.pass = 1;
        p.queue_out = m_device.write_descriptor(c.queues[0]);
        p.slot_out = gpu::level_slot(1, 0);
        cmd.set_pipeline(m_cull_instances);
        cmd.push(p);
        cmd.dispatch_indirect(c.args, gpu::k_args_instances);
        cull_barriers(cmd, c, false);
        cmd.set_pipeline(m_cull_retest);
        cmd.push(p);
        cmd.dispatch_indirect(c.args, gpu::k_args_retest);
        cull_walk(cmd, c, base, data, 1);
        cull_prepare(cmd, c, base, 1, 1, 0, c.visible_capacity, gpu::k_args_raster);
        cmd.end_timing();
        if (data.relief) build_relief(cmd, data, 1);
        raster(cmd, data, 1, true);
        // For the next frame's first pass.
        build_hzb(cmd);
        copy_light_depth(cmd);
    }

}

void Renderer::finish_cull(rhi::CommandList& cmd) {
    // Counts for the stats and the streaming requests (the view's, and a mirror's view's
    // after them), read once the GPU is done with this frame.
    CullBuffers& c = m_cull;
    const u64 frame_index = m_device.frames_completed();
    const u32 slot = static_cast<u32>(frame_index % 3);
    // (GPU foliage's count: its counter's when it grew this frame, else 0.)
    const u32 zero[4] = {};
    const rhi::TransientMemory none = m_stats.foliage_kinds > 0 ? rhi::TransientMemory{} : cmd.upload_array<u32>(zero);
    if (m_stats.foliage_kinds > 0 || none.data != nullptr) {
        cmd.barrier(c.counters, rhi::ResourceState::copy_dest);
        if (m_stats.foliage_kinds > 0) {
            cmd.barrier(m_foliage_counter, rhi::ResourceState::copy_source);
            cmd.copy_buffer(c.counters, u64{gpu::k_slot_foliage} * 4, m_foliage_counter, 0, 4);
        } else {
            cmd.copy_buffer(c.counters, u64{gpu::k_slot_foliage} * 4, none.buffer, none.offset, 4);
        }
    }
    cmd.barrier(c.counters, rhi::ResourceState::copy_source);
    cmd.copy_buffer(c.readback[slot], 0, c.counters, 0, gpu::k_counter_bytes);
    c.readback_frame[slot] = frame_index;
    c.readback_visible[slot] = c.visible_capacity;
    m_streamer->after_cull(cmd, slot, frame_index);
}

bool Renderer::ensure_shadow_buffers(u32 instance_count) {
    if (!ensure_cull_buffers(m_shadow_cull, instance_count)) {
        return false;
    }
    const auto make = [this](u64 size, rhi::BufferUsage usage, rhi::Memory memory, const char* name) {
        rhi::BufferDesc desc;
        desc.size = size;
        desc.usage = usage;
        desc.memory = memory;
        desc.name = name;
        return m_device.create_buffer(desc);
    };
    const auto rw = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    const u64 request_bytes = u64{m_shadows->levels()} * (ShadowPages::k_slots / 8);
    if (!m_shadow_atlas.valid()) {
        // Zeroed: nothing there (lit) until a page is drawn.
        m_shadow_atlas = make(u64{m_shadows->desc().pool_pages} * ShadowPages::k_page_texels *
                                  ShadowPages::k_page_texels * 4,
                              rw, rhi::Memory::gpu, "shadow page atlas");
    }
    if (!m_shadow_requests.valid()) {
        m_shadow_requests = make(request_bytes, rw, rhi::Memory::gpu, "shadow page requests");
    }
    for (u32 i = 0; i < 3; ++i) {
        if (!m_shadow_readback[i].valid()) {
            m_shadow_readback[i] = make(request_bytes, rhi::BufferUsage::none, rhi::Memory::readback,
                                        "shadow page requests (read back)");
            m_shadow_readback_frame[i] = ~u64{0};
        }
    }
    const bool ok = m_shadow_atlas.valid() && m_shadow_requests.valid() && m_shadow_readback[0].valid() &&
                    m_shadow_readback[1].valid() && m_shadow_readback[2].valid();
    if (!ok && !m_shadow_buffers_logged) {
        m_shadow_buffers_logged = true;
        log_error("render", "could not create the shadow page buffers (out of GPU memory?); no sun shadows");
    }
    return ok;
}

bool Renderer::ensure_local_atlas() {
    if (m_local_atlas.valid()) return true;
    if (m_local_atlas_failed || m_local_shadows->tiles() == 0) return false;
    rhi::BufferDesc desc;
    // (And past them, room for the faces drawn for lit boxes alone: LocalShadows::measure.)
    desc.size = (u64{m_local_shadows->tiles()} + k_lamp_measure_faces / 4) * k_local_shadow_size * k_local_shadow_size * 4;
    desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    desc.memory = rhi::Memory::gpu;
    desc.name = "local light shadow tiles";
    m_local_atlas = m_device.create_buffer(desc); // zeroed: lit until drawn
    if (!m_local_atlas.valid()) {
        m_local_atlas_failed = true;
        log_error("render", "could not create the local light shadow tiles (out of GPU memory?); no lamp shadows");
        return false;
    }
    // The drawn faces' lit boxes and their copies for the CPU (none: lamps keep their spheres).
    rhi::BufferDesc boxes;
    boxes.size = u64{k_lamp_bounds_most} * 24;
    boxes.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
    boxes.memory = rhi::Memory::gpu;
    boxes.name = "lamp shadows' lit boxes";
    m_lamp_bounds = m_device.create_buffer(boxes);
    boxes.usage = rhi::BufferUsage::none;
    boxes.memory = rhi::Memory::readback;
    boxes.name = "lamp shadows' lit boxes (read back)";
    for (rhi::BufferHandle& b : m_lamp_bounds_back) b = m_device.create_buffer(boxes);
    m_lamp_bounds_reading = std::make_unique<LampBoundsReading[]>(3);
    return true;
}

void Renderer::measure_lamp_faces(rhi::CommandList& cmd) {
    const std::vector<LocalShadows::Face>& faces = m_local_shadows->draws(); // (those drawn: undo_draws drops the rest)
    if (faces.empty() || !m_lamp_bounds.valid() || m_lamp_bounds_reading == nullptr) return;
    const u64 frame_index = m_device.frames_completed();
    const u32 slot = static_cast<u32>(frame_index % 3);
    LampBoundsReading& reading = m_lamp_bounds_reading[slot];
    reading.tag = ~u64{0};
    if (!m_lamp_bounds_back[slot].valid()) return;
    const usize count = std::min<usize>(faces.size(), k_lamp_bounds_most);
    std::vector<u32> words(count * 12, 0u);
    for (usize i = 0; i < count; ++i) {
        const LocalShadows::Face& f = faces[i];
        u32* w = &words[i * 12];
        w[0] = f.tile * k_local_shadow_small * k_local_shadow_small;
        w[1] = f.size;
        std::memcpy(&w[2], &f.tan_half, 4);
        std::memcpy(&w[3], &f.near, 4);
        std::memcpy(&w[4], &f.range, 4);
        std::memcpy(&w[5], &f.forward, 12);
        std::memcpy(&w[8], &f.right, 12);
    }
    const rhi::TransientMemory list = cmd.upload(bytes_of(words));
    if (list.data == nullptr) return;
    gpu::LampBoundsPush push{};
    push.atlas = m_device.read_descriptor(m_local_atlas);
    push.faces = list.descriptor;
    push.faces_offset = list.offset;
    push.out = m_device.write_descriptor(m_lamp_bounds);
    cmd.barrier(m_local_atlas, rhi::ResourceState::shader_read);
    cmd.barrier(m_lamp_bounds, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_lamp_bounds_faces);
    cmd.push(push);
    cmd.dispatch(static_cast<u32>(count));
    cmd.barrier(m_lamp_bounds, rhi::ResourceState::copy_source);
    cmd.copy_buffer(m_lamp_bounds_back[slot], 0, m_lamp_bounds, 0, u64{count} * 24);
    cmd.barrier(m_lamp_bounds, rhi::ResourceState::shader_write);
    reading.faces.assign(faces.begin(), faces.begin() + static_cast<std::ptrdiff_t>(count));
    reading.plan = m_local_shadows->frame();
    reading.tag = frame_index;
}

void Renderer::read_lamp_faces() {
    if (m_lamp_bounds_reading == nullptr) return;
    // The copies the GPU is done with, oldest first (a later reading of a face wins).
    const u64 now = m_device.frames_completed();
    for (;;) {
        u32 best = 3;
        for (u32 i = 0; i < 3; ++i) {
            const u64 tag = m_lamp_bounds_reading[i].tag;
            if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now &&
                (best == 3 || tag < m_lamp_bounds_reading[best].tag)) {
                best = i;
            }
        }
        if (best == 3) return;
        LampBoundsReading& reading = m_lamp_bounds_reading[best];
        reading.tag = ~u64{0};
        const u64 bytes = u64{reading.faces.size()} * 24;
        const u8* data = m_device.invalidate_readback(m_lamp_bounds_back[best], bytes) ? m_device.mapped(m_lamp_bounds_back[best])
                                                                                       : nullptr;
        if (data == nullptr) continue;
        std::vector<float> boxes(reading.faces.size() * 6);
        std::memcpy(boxes.data(), data, bytes);
        m_local_shadows->read_bounds(reading.plan, reading.faces, boxes);
    }
}

namespace {
// Culls the scene's instances alone while it lives (FrameData::scene_instance_count).
template <typename Data>
struct SceneInstancesOnly {
    Data& data;
    u32 was;
    explicit SceneInstancesOnly(Data& d) : data(d), was(d.instance_count) { d.instance_count = d.scene_instance_count; }
    ~SceneInstancesOnly() { data.instance_count = was; }
    SceneInstancesOnly(const SceneInstancesOnly&) = delete;
    SceneInstancesOnly& operator=(const SceneInstancesOnly&) = delete;
};
} // namespace

void Renderer::draw_local_shadows(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame,
                                  const gpu::FrameConstants& base) {
    const std::vector<LocalShadows::Face>& faces = m_local_shadows->draws();
    if (faces.empty()) return;
    const SceneInstancesOnly scene_only(data);
    cmd.begin_timing("lamp shadows");
    // The tiles drawn again start empty (as pages of the sun's clear: four
    // 128 x 128 pages a large face, one a small).
    constexpr u32 page_words = ShadowPages::k_page_texels * ShadowPages::k_page_texels;
    static_assert(page_words == k_local_shadow_small * k_local_shadow_small); // (a quarter tile is a page)
    constexpr u32 pages_per_tile = k_local_shadow_size * k_local_shadow_size / page_words;
    std::vector<u32> pages;
    pages.reserve(faces.size() * pages_per_tile);
    for (const LocalShadows::Face& f : faces) {
        const u32 held = f.size * f.size / page_words;
        for (u32 k = 0; k < held; ++k) pages.push_back(f.tile + k);
    }
    const rhi::TransientMemory list = cmd.upload(bytes_of(pages));
    if (list.data == nullptr) {
        m_local_shadows->undo_draws(); // not even cleared: drawn again later
        cmd.end_timing();
        return;
    }
    cmd.barrier(m_local_atlas, rhi::ResourceState::shader_write);
    {
        gpu::ShadowClearPush push{};
        push.target = m_device.write_descriptor(m_local_atlas);
        push.list = list.descriptor;
        push.list_offset = list.offset;
        push.count = static_cast<u32>(pages.size());
        cmd.set_pipeline(m_shadow_clear_pages);
        cmd.push(push);
        cmd.dispatch(page_words / 4 / 64, push.count);
    }
    cmd.barrier(m_local_atlas, rhi::ResourceState::shader_write); // cleared before drawn
    // (Counted: the shadow tiles' faces, not those drawn for lit boxes alone past them.)
    const auto shadow_face = [&](const LocalShadows::Face& f) { return f.tile < m_local_shadows->tiles() * 4; };
    if (data.instance_count == 0) {
        m_local_drawn = static_cast<u32>(std::count_if(faces.begin(), faces.end(), shadow_face)); // drawn empty
    }
    // A light's faces drawn this frame (plan keeps them together) share one
    // culling: what is within its reach (a lone face: what it sees), each
    // face then rasterising that into its tile (the rest clipped). The cull
    // is a chain of small dependent dispatches, so this is most of the cost.
    // (The mesh shaders drop each face's clusters outside it: raster.slang
    // in_face. The vertex path, without mesh shaders, rasterises them all
    // and the hardware clips them.)
    CullBuffers& c = m_shadow_cull;
    const auto same_light = [](const LocalShadows::Face& a, const LocalShadows::Face& b) {
        return a.first_tile == b.first_tile;
    };
    const auto constants = [&](const LocalShadows::Face& f) {
        gpu::FrameConstants k = base;
        k.instance_count = data.instance_count; // (the scene's: SceneInstancesOnly)
        k.threshold = lod_error_of(frame.settings); // (texels: supersampling is the view's alone)
        const Mat4 m = LocalShadows::face_matrix(f, frame.view.position);
        std::memcpy(k.view_proj, m.m, sizeof(k.view_proj));
        LocalShadows::face_planes(f, frame.view.position, k.planes);
        // Detail by the texel half way out (the error over a distance that never wins).
        const double texel = 2.0 * f.tan_half * 0.5 * f.range / f.size;
        constexpr float k_far = 1.0e7f;
        k.near_plane = k_far;
        k.pixels_per_unit = float(double(k_far) / std::max(texel, 1e-4));
        k.occlusion = 0;
        k.camera_delta[3] = 0.0f;
        std::fill_n(k.grow, 4, 0.0f); // (a lamp's shadows: as they are)
        return k;
    };
    for (u32 fi = 0; fi < faces.size() && data.instance_count > 0; ++fi) { // (no casters: left clear)
        const LocalShadows::Face& f = faces[fi];
        const bool first_of_light = fi == 0 || !same_light(faces[fi - 1], f);
        if (first_of_light) {
            gpu::FrameConstants k = constants(f);
            if (fi + 1 < faces.size() && same_light(faces[fi + 1], f)) {
                LocalShadows::light_planes(f, frame.view.position, k.planes);
            }
            const Vec3 eye = to_camera_relative(f.position, frame.view.position);
            k.ray_x[3] = eye.x; // (common.slang's eye_of: the light, for its housing)
            k.ray_y[3] = eye.y;
            k.ray_z[3] = eye.z;
            const rhi::TransientMemory cull_k = cmd.upload(bytes_of_one(k));
            if (cull_k.data == nullptr) {
                m_local_shadows->undo_draws(fi); // cleared, not drawn: drawn again later
                break;
            }
            gpu::CullPush push = cull_push(c, data, cull_k, false);
            push.foliage_reach = f.housing; // (foliage_from is ~0u: cull.slang's houses_eye)
            cull_first_pass(cmd, c, data, push);
            ++m_local_culls;
            cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
            cmd.barrier(c.counters, rhi::ResourceState::shader_read);
            cmd.barrier(c.visible, rhi::ResourceState::shader_read);
        }
        const rhi::TransientMemory frame_k = cmd.upload(bytes_of_one(constants(f)));
        if (frame_k.data == nullptr) {
            m_local_shadows->undo_draws(fi); // cleared, not drawn: drawn again later
            break;
        }
        cmd.barrier(m_local_atlas, rhi::ResourceState::shader_write);
        rhi::RenderPassDesc pass;
        pass.color_count = 0;
        pass.width = f.size;
        pass.height = f.size;
        cmd.begin_render_pass(pass);
        const bool mesh = data.use_mesh_shaders && m_shadow_mesh.valid();
        gpu::RasterPush r{};
        r.frame = frame_k.descriptor;
        r.frame_offset = frame_k.offset;
        r.instances = data.instances.descriptor;
        r.instance_offset = data.instances.offset;
        r.meshes = data.meshes.descriptor;
        r.mesh_offset = data.meshes.offset;
        r.visible = m_device.read_descriptor(c.visible);
        r.visible_offset = 0;
        r.range = m_device.read_descriptor(c.counters);
        r.range_offset = gpu::k_slot_range * 4;
        r.shadow_atlas = m_device.write_descriptor(m_local_atlas);
        r.shadow_table = data.frame.descriptor; // (unused for tiles)
        r.shadow_table_offset = f.tile * k_local_shadow_small * k_local_shadow_small;
        r.local_size = f.size;
        r.materials = data.materials.descriptor;
        r.material_offset = data.materials.offset;
        r.material_count = data.material_count;
        constexpr u32 k_cut_kinds = 0b1100u;
        const bool cuts = (data.kinds & k_cut_kinds) != 0u;
        for (u32 draw = 0; draw < (cuts ? 2u : 1u); ++draw) {
            const bool cut = draw == 1;
            cmd.set_pipeline(mesh ? (cut ? m_shadow_mesh_cut : m_shadow_mesh)
                                  : (cut ? m_shadow_vertex_cut : m_shadow_vertex));
            // (Never glass, a kind past these: it casts no shadow; nor what casts none.)
            // (Glass out of view is still in the table: it is left out too.)
            r.kinds = !cuts && !data.table_glass ? 0u : cut ? k_cut_kinds : ~k_cut_kinds & 0b1111u;
            if (data.no_shadow) r.kinds = (r.kinds == 0u ? 0b1111u : r.kinds) | gpu::k_kinds_shadow;
            cmd.push(r);
            if (mesh) {
                cmd.dispatch_mesh_indirect(c.args, gpu::k_args_raster);
            } else {
                cmd.draw_indirect(c.args, gpu::k_args_raster + 16);
            }
            ++m_shadow_draws;
        }
        cmd.end_render_pass();
        if (shadow_face(f)) ++m_local_drawn;
    }
    cmd.barrier(m_local_atlas, rhi::ResourceState::shader_read);
    measure_lamp_faces(cmd);
    cmd.end_timing();
}

void Renderer::plan_shadows(const FrameInput& frame, bool on) {
    m_shadows_on = on;
    if (!on) {
        m_shadows_were_on = false;
        // Requests from before are not taken when shadows come back.
        for (u64& tag : m_shadow_readback_frame) {
            tag = ~u64{0};
        }
        follow_shown_groups(false);
        return;
    }
    m_shadows->begin_frame(frame.view.position, frame.lighting.sun_direction);
    if (!m_shadows_were_on) {
        // Casters may have changed while shadows were off.
        m_shadows->invalidate_all();
        m_shadows_were_on = true;
    }
    // Cut-outs cast by their texture's alpha: a cut-out coming, going or
    // changing its cutoff or texture redraws every page (rare: an edit).
    u64 cut_outs = 0xcbf29ce484222325ull;
    const auto mix = [&cut_outs](u64 v) { cut_outs = (cut_outs ^ v) * 0x100000001b3ull; };
    for (usize i = 0; i < frame.materials.size(); ++i) {
        const Material& m = frame.materials[i];
        if (!(m.alpha_cutoff > 0.0f) || texture_slot(m.base_color_texture) == nullptr) continue;
        if (m.coverage == 0.0f) continue; // casts nothing (its image on its way): counted once it does
        u32 cutoff_bits = 0;
        std::memcpy(&cutoff_bits, &m.alpha_cutoff, 4);
        mix(i);
        mix(m.base_color_texture);
        mix(cutoff_bits);
    }
    if (cut_outs != m_shadow_cut_outs) {
        m_shadow_cut_outs = cut_outs;
        m_shadows->invalidate_all();
        m_local_shadows->invalidate_all();
    }
    // Casters grow by a share of a texel (grow_pixels): pages drawn with
    // another share are drawn again (a setting changed: rare).
    if (const float grow = grow_of(frame.settings); grow != m_shadow_grow) {
        m_shadow_grow = grow;
        m_shadows->invalidate_all();
    }
    // Nor are pages drawn at another detail error kept (a setting changed: rare).
    if (const float detail = lod_error_of(frame.settings); detail != m_shadow_detail) {
        m_shadow_detail = detail;
        m_shadows->invalidate_all();
        m_local_shadows->invalidate_all(); // lamps' faces are drawn at it too
    }
    // Leaves come down by steps (fallen_of): pages kept have the shadows of those gone since.
    // (None where no material's leaves fall: a town without a tree keeps its pages.)
    const float fallen_now = fallen_of(frame);
    const bool some_fall = fallen_now > 0.0f && std::any_of(frame.materials.begin(), frame.materials.end(),
                                                            [](const Material& m) { return turns_as(m) == SeasonTurn::leaves; });
    if (const float fallen = some_fall ? fallen_now : 0.0f; fallen != m_shadow_fallen) {
        m_shadow_fallen = fallen;
        m_shadows->invalidate_all();
        m_local_shadows->invalidate_all();
    }
    // Only what is drawn as a mesh casts (not the instances left to the
    // voxel world, nor those whose mesh is not ready).
    // Nor does glass cast (one made glass, or solid again, changes here: its pages are drawn again).
    const bool glass_on = frame.settings.glass && frame.settings.debug_view == DebugView::lit;
    m_casts.assign(frame.instances.size(), 0);
    // (Nor one that casts none: eyelashes.)
    const auto glass_of = [&](u32 material) {
        if (material >= frame.materials.size() || frame.materials[material].terrain) return false;
        return (glass_on && frame.materials[material].glass) || !frame.materials[material].casts_shadow;
    };
    const auto one = [&](u32 i) { m_casts[i] = glass_of(frame.instances[i].material) ? 0 : 1; };
    each_valid(
        [&](const DrawnCell& c) {
            std::array<u8, CellLook::k_kept> casts{}; // by the look's materials
            bool all = true;
            for (u32 k = 0; k < c.look->material_count; ++k) {
                casts[k] = glass_of(c.look->materials[k]) ? 0 : 1;
                all = all && casts[k] != 0;
            }
            if (all) {
                for (u32 s = c.at; s < c.at + c.drawn; ++s) m_casts[m_valid[s]] = 1;
                return;
            }
            for (u32 s = c.at; s < c.at + c.drawn; ++s) {
                const u32 i = m_valid[s];
                m_casts[i] = casts[c.look->material_of[i - c.look->first]];
            }
        },
        one);
    follow_shown_groups(true);
    m_shadows->track(frame.instances, frame.cells, m_casts, m_meshes_version,
                     [this](MeshId id) { return mesh(id); });
    sway_shadows(frame);
    // The newest requests the GPU is done with, taken once.
    const u64 now = m_device.frames_completed();
    u32 best = 3;
    for (u32 i = 0; i < 3; ++i) {
        const u64 tag = m_shadow_readback_frame[i];
        if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now &&
            (best == 3 || tag > m_shadow_readback_frame[best])) {
            best = i;
        }
    }
    if (best < 3 && m_shadow_readback_frame[best] != m_shadow_requests_taken) {
        m_shadow_requests_taken = m_shadow_readback_frame[best];
        const u8* bytes = m_device.mapped(m_shadow_readback[best]);
        if (bytes != nullptr) {
            m_shadow_requests_cpu.resize(size_t{m_shadows->levels()} * (ShadowPages::k_slots / 32));
            std::memcpy(m_shadow_requests_cpu.data(), bytes, m_shadow_requests_cpu.size() * 4);
            m_shadows->request(m_shadow_requests_cpu, &m_shadow_readback_windows[best]);
        }
    }
}

// A cell's look (`look`, moved with its cell from frame to frame, by version): made again when the cell is
// another (version, place or size) or a mesh of it was made again with other bounds; null when it has none to use.
const Renderer::CellLook* Renderer::cell_look(const FrameInput& frame, const CellRange& cell, CellLook& look) {
    if (cell.version == 0 || cell.count == 0 || usize{cell.first} + cell.count > frame.instances.size()) {
        return nullptr;
    }
    if (look.version == cell.version && look.first == cell.first && look.count == cell.count) {
        if (!look.usable) {
            // (Too many meshes or materials: never usable. A mesh not there yet: looked at again once the
            // mesh table changes.)
            if (look.meshes_version == 0 || look.meshes_version == m_meshes_version) return nullptr;
        } else {
            // (A mesh made again under the same id: its bounds may differ.)
            bool same = true;
            for (u32 k = 0; k < look.mesh_count && same; ++k) {
                const geometry::ClusterMesh* m = mesh(look.meshes[k]);
                same = m != nullptr && m->bounds.center == look.bounds[k].center && m->bounds.radius == look.bounds[k].radius;
            }
            if (same) return &look;
        }
    }
    if (look.usable && cell.prev_version != 0 && look.version == cell.prev_version && look.first == cell.first &&
        look.count == cell.count && renew_look(frame, cell, look)) {
        ++m_cells_renewed;
        return &look;
    }
    ++m_cells_looked;
    look.version = cell.version;
    look.first = cell.first;
    look.count = cell.count;
    look.usable = false;
    look.meshes_version = 0;
    look.mesh_count = look.material_count = 0;
    look.meshes.clear();
    look.bounds.clear();
    look.materials.clear();
    look.pairs.clear();
    look.any_pairs = false;
    look.material_uses.clear();
    look.most_radius = 0.0;
    look.most_scale = 0.0f;
    look.kept_as_mesh = false;
    look.finite = true;
    look.holes.clear(); // (its room kept)
    look.kept.clear();
    look.square.assign(cell.count, 0);
    look.material_of.assign(cell.count, 0);
    look.places = {}; // (worked out again when split: split_places)
    m_look_spheres.clear();
    constexpr double inf = std::numeric_limits<double>::infinity();
    look.lo = look.at_lo = {inf, inf, inf};
    look.hi = look.at_hi = {-inf, -inf, -inf};
    u32 mesh_slot = 0, material_slot = 0;
    for (u32 i = cell.first; i < cell.first + cell.count; ++i) {
        const Instance& in = frame.instances[i];
        if (in.mesh == k_no_mesh) {
            look.holes.push_back(i - cell.first);
            continue;
        }
        const geometry::ClusterMesh* m = mesh(in.mesh);
        if (m == nullptr) {
            look.meshes_version = m_meshes_version; // (its bounds are not known yet)
            return nullptr;
        }
        // (Most runs of a cell's instances share their mesh and material: the last ones' slots first. The
        // kept ones' are added after the walk: add_kept.)
        if (!in.always_mesh) {
            if (mesh_slot >= look.mesh_count || look.meshes[mesh_slot] != in.mesh) {
                mesh_slot = 0;
                while (mesh_slot < look.mesh_count && look.meshes[mesh_slot] != in.mesh) ++mesh_slot;
                if (mesh_slot == look.mesh_count) {
                    if (mesh_slot == CellLook::k_kept) return nullptr;
                    look.meshes.push_back(in.mesh);
                    look.bounds.push_back(m->bounds);
                    look.pairs.push_back(0);
                    ++look.mesh_count;
                }
            }
            if (material_slot >= look.material_count || look.materials[material_slot] != in.material) {
                material_slot = 0;
                while (material_slot < look.material_count && look.materials[material_slot] != in.material) {
                    ++material_slot;
                }
                if (material_slot == look.material_count) {
                    if (material_slot == CellLook::k_kept) return nullptr;
                    look.materials.push_back(in.material);
                    look.material_uses.push_back(0);
                    ++look.material_count;
                }
            }
            look.pairs[mesh_slot] |= u64{1} << material_slot;
            look.material_of[i - cell.first] = static_cast<u8>(material_slot);
            look.any_pairs = true;
            ++look.material_uses[material_slot];
        }
        // As the far field judges it (left_to_voxels): the mesh's sphere at the largest scale.
        const geometry::Sphere& b = m->bounds;
        const Vec3 c = rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        const double r = static_cast<double>(stand_in_radius_of(*m, in.scale));
        const DVec3 centre = in.position + DVec3{c.x, c.y, c.z};
        if (in.always_mesh) {
            // Drawn wherever it is (a cell's ground tile, most often): kept apart, out of the spheres' box,
            // so the rest of the cell may still be the voxel world's.
            look.kept.push_back(i - cell.first);
        } else {
            look.most_radius = std::max(look.most_radius, r);
            const float scale = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
            look.most_scale = std::isfinite(scale) ? std::max(look.most_scale, scale) : look.most_scale;
            // (A sphere of no size or none (NaN): never wholly past, so never the voxel world's by cell.)
            look.kept_as_mesh = look.kept_as_mesh || in.moves || !(r >= 0.0);
            look.lo = {std::min(look.lo.x, centre.x - r), std::min(look.lo.y, centre.y - r), std::min(look.lo.z, centre.z - r)};
            look.hi = {std::max(look.hi.x, centre.x + r), std::max(look.hi.y, centre.y + r), std::max(look.hi.z, centre.z + r)};
            m_look_spheres.push_back({i - cell.first, centre, r});
        }
        // (A place or sphere not finite leaves the boxes wrong: `finite` then makes the look unusable, and
        // the cell is looked at one by one.)
        look.at_lo = {std::min(look.at_lo.x, in.position.x), std::min(look.at_lo.y, in.position.y), std::min(look.at_lo.z, in.position.z)};
        look.at_hi = {std::max(look.at_hi.x, in.position.x), std::max(look.at_hi.y, in.position.y), std::max(look.at_hi.z, in.position.z)};
        look.finite = look.finite && std::isfinite(centre.x) && std::isfinite(centre.y) && std::isfinite(centre.z) &&
                      std::isfinite(in.position.x) && std::isfinite(in.position.y) && std::isfinite(in.position.z);
    }
    look.loose_meshes = look.mesh_count;
    look.loose_materials = look.material_count;
    if (!add_kept(frame, look)) return nullptr;
    look.usable = look.finite;
    // Its squares, of its places' box (x and z).
    for (CellLook::Square& q : look.squares) {
        q.lo = {inf, inf, inf};
        q.hi = {-inf, -inf, -inf};
        q.at_lo = {inf, inf, inf};
        q.at_hi = {-inf, -inf, -inf};
        q.stand_ins_stamp = 0;
    }
    if (look.usable) {
        constexpr double n = static_cast<double>(CellLook::k_squares);
        const double wx = std::max(look.at_hi.x - look.at_lo.x, 1e-9), wz = std::max(look.at_hi.z - look.at_lo.z, 1e-9);
        for (const LookSphere& b : m_look_spheres) {
            const DVec3& at = frame.instances[cell.first + b.at].position;
            const u32 sx = static_cast<u32>(std::clamp((at.x - look.at_lo.x) / wx * n, 0.0, n - 1.0));
            const u32 sz = static_cast<u32>(std::clamp((at.z - look.at_lo.z) / wz * n, 0.0, n - 1.0));
            const u32 k = sz * CellLook::k_squares + sx;
            look.square[b.at] = static_cast<u8>(k);
            CellLook::Square& q = look.squares[k];
            const DVec3& c = b.centre;
            const double r = b.radius;
            q.lo = {std::min(q.lo.x, c.x - r), std::min(q.lo.y, c.y - r), std::min(q.lo.z, c.z - r)};
            q.hi = {std::max(q.hi.x, c.x + r), std::max(q.hi.y, c.y + r), std::max(q.hi.z, c.z + r)};
            q.at_lo = {std::min(q.at_lo.x, at.x), std::min(q.at_lo.y, at.y), std::min(q.at_lo.z, at.z)};
            q.at_hi = {std::max(q.at_hi.x, at.x), std::max(q.at_hi.y, at.y), std::max(q.at_hi.z, at.z)};
        }
    }
    return look.usable ? &look : nullptr;
}

bool Renderer::add_kept(const FrameInput& frame, CellLook& look) {
    look.meshes.resize(look.loose_meshes);
    look.bounds.resize(look.loose_meshes);
    look.pairs.resize(look.loose_meshes);
    look.materials.resize(look.loose_materials);
    look.mesh_count = look.loose_meshes;
    look.material_count = look.loose_materials;
    for (const u32 r : look.kept) {
        const Instance& in = frame.instances[look.first + r];
        const geometry::ClusterMesh* m = mesh(in.mesh);
        if (m == nullptr) return false; // (not so: looked at with its mesh there)
        if (std::find(look.meshes.begin(), look.meshes.end(), in.mesh) == look.meshes.end()) {
            if (look.mesh_count == CellLook::k_kept) return false;
            look.meshes.push_back(in.mesh);
            look.bounds.push_back(m->bounds);
            look.pairs.push_back(0); // (kept ones draw no pairs)
            ++look.mesh_count;
        }
        const auto slot = std::find(look.materials.begin(), look.materials.end(), in.material);
        look.material_of[r] = static_cast<u8>(slot - look.materials.begin());
        if (slot == look.materials.end()) {
            if (look.material_count == CellLook::k_kept) return false;
            look.materials.push_back(in.material);
            ++look.material_count;
        }
    }
    return true;
}

bool Renderer::renew_look(const FrameInput& frame, const CellRange& cell, CellLook& look) {
    if (cell.changed_first > cell.count || cell.changed_count > cell.count - cell.changed_first) return false;
    // (The meshes as when looked at: their bounds too.)
    for (u32 k = 0; k < look.loose_meshes; ++k) {
        const geometry::ClusterMesh* m = mesh(look.meshes[k]);
        if (m == nullptr || !(m->bounds.center == look.bounds[k].center) || m->bounds.radius != look.bounds[k].radius) {
            return false;
        }
    }
    const auto listed = [](const std::vector<u32>& list, u32 r) { return std::binary_search(list.begin(), list.end(), r); };
    for (u32 r = cell.changed_first; r < cell.changed_first + cell.changed_count; ++r) {
        const Instance& in = frame.instances[cell.first + r];
        const bool hole = in.mesh == k_no_mesh;
        if (hole != listed(look.holes, r)) return false;
        if (hole) continue;
        // Kept if it was, with a mesh there, its place within the box round the places (the squares are of
        // that box: a place past it moves them all), its sphere a number.
        if (in.always_mesh != listed(look.kept, r)) return false;
        const geometry::ClusterMesh* m = mesh(in.mesh);
        if (m == nullptr) return false;
        const geometry::Sphere& b = m->bounds;
        const Vec3 c = rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        const double radius = static_cast<double>(stand_in_radius_of(*m, in.scale));
        const DVec3 centre = in.position + DVec3{c.x, c.y, c.z};
        const DVec3& p = in.position;
        if (!(p.x >= look.at_lo.x && p.x <= look.at_hi.x && p.y >= look.at_lo.y && p.y <= look.at_hi.y &&
              p.z >= look.at_lo.z && p.z <= look.at_hi.z) ||
            !std::isfinite(centre.x) || !std::isfinite(centre.y) || !std::isfinite(centre.z)) {
            return false;
        }
        if (in.always_mesh) continue; // (its mesh and material: add_kept)
        // Another: of a mesh and material the look has, moving only if the cell was one with a moving one
        // (it starts or comes to rest: looked at afresh, once). It stays of its square, which grows.
        const auto slot = std::find(look.meshes.begin(), look.meshes.begin() + look.loose_meshes, in.mesh);
        const u32 material = look.material_of[r];
        const float scale = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
        if (slot == look.meshes.begin() + look.loose_meshes || look.materials[material] != in.material ||
            in.moves != look.kept_as_mesh || !std::isfinite(radius) || !std::isfinite(scale)) {
            return false;
        }
        look.pairs[static_cast<usize>(slot - look.meshes.begin())] |= u64{1} << material;
        look.most_radius = std::max(look.most_radius, radius);
        look.most_scale = std::max(look.most_scale, scale);
        const auto grow = [&](DVec3& lo, DVec3& hi, const DVec3& at, double by) {
            lo = {std::min(lo.x, at.x - by), std::min(lo.y, at.y - by), std::min(lo.z, at.z - by)};
            hi = {std::max(hi.x, at.x + by), std::max(hi.y, at.y + by), std::max(hi.z, at.z + by)};
        };
        CellLook::Square& q = look.squares[look.square[r]];
        grow(look.lo, look.hi, centre, radius);
        grow(q.lo, q.hi, centre, radius);
        grow(q.at_lo, q.at_hi, p, 0.0);
        q.stand_ins_stamp = 0;
        if (!look.places.empty()) look.places[r] = {centre, radius};
    }
    if (!add_kept(frame, look)) return false;
    look.version = cell.version;
    return true;
}

void Renderer::split_places(const FrameInput& frame, const CellRange& cell, CellLook& look) {
    if (look.places.size() == cell.count) return;
    look.places.assign(cell.count, {});
    usize kept = 0;
    for (u32 r = 0; r < cell.count; ++r) {
        if (kept < look.kept.size() && look.kept[kept] == r) {
            ++kept;
            continue;
        }
        const Instance& in = frame.instances[cell.first + r];
        if (in.mesh == k_no_mesh) continue;
        const geometry::ClusterMesh* m = mesh(in.mesh);
        if (m == nullptr) continue; // (not so in a usable look)
        // (As cell_look and left_to_voxels work it out.)
        const geometry::Sphere& b = m->bounds;
        const Vec3 c = rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        look.places[r] = {in.position + DVec3{c.x, c.y, c.z}, static_cast<double>(stand_in_radius_of(*m, in.scale))};
    }
}

namespace {

// The farthest and nearest a box is from a point, squared (NaN in the box: NaN).
double farthest2(const DVec3& lo, const DVec3& hi, const DVec3& p) {
    const double x = std::max(std::fabs(lo.x - p.x), std::fabs(hi.x - p.x));
    const double y = std::max(std::fabs(lo.y - p.y), std::fabs(hi.y - p.y));
    const double z = std::max(std::fabs(lo.z - p.z), std::fabs(hi.z - p.z));
    return x * x + y * y + z * z;
}
double nearest2(const DVec3& lo, const DVec3& hi, const DVec3& p) {
    const double x = std::max({lo.x - p.x, p.x - hi.x, 0.0});
    const double y = std::max({lo.y - p.y, p.y - hi.y, 0.0});
    const double z = std::max({lo.z - p.z, p.z - hi.z, 0.0});
    return x * x + y * y + z * z;
}

} // namespace

// What sways near the camera, gathered in 32 m squares (a few boxes for a
// forest): the shadow pages under it are drawn again in turn.
// (Tens of thousands of instances sway near the camera in a wood: each is a few multiplies here.
// How far one sways is its material's lean per metre of height times its height, plus its
// flutter's shake (max_sway_offset is that line), so a material's two numbers are found once a
// frame; the squares round the camera are a grid, filled as the instances come, with no sort.)
void Renderer::sway_shadows(const FrameInput& frame) {
    if (!(frame.settings.wind_distance > 0.0f) || !std::isfinite(frame.settings.wind_distance) ||
        frame.settings.wind_shadow_pages_per_frame == 0) {
        return;
    }
    const usize material_limit = std::min<usize>(frame.materials.size(), k_max_materials);
    m_material_sways.assign(material_limit + 1, 0);
    m_material_lean.assign(material_limit + 1, {0.0f, 0.0f});
    WindState wind = frame.wind;
    wind.velocity.y = 0.0f;
    wind.gustiness = std::isfinite(wind.gustiness) ? std::clamp(wind.gustiness, 0.0f, 1.0f) : 0.0f;
    bool any = false;
    for (usize i = 0; i < material_limit; ++i) {
        const gpu::MaterialWind w = wind_of(frame.materials[i]);
        if (!(w.sway > 0.0f || w.flutter > 0.0f)) continue;
        // (wind_reach's max_sway_offset at heights of 1 and 2 m: its slope and where it starts.)
        const float one = max_sway_offset(wind, 1.0f, w.sway, w.flutter);
        const float two = max_sway_offset(wind, 2.0f, w.sway, w.flutter);
        if (!(one > 0.0f || two > 0.0f)) continue; // (still air: nothing moves, so no instance is looked at)
        m_material_sways[i] = 1;
        m_material_lean[i] = {two - one, one - (two - one)};
        any = true;
    }
    if (!any) {
        return;
    }
    constexpr double k_square = 32.0;
    const double wind_distance = static_cast<double>(frame.settings.wind_distance);
    const DVec3& eye = frame.view.position;
    // The grid of squares round the camera's (centres a little past the distance, as a mesh's
    // centre may lie off its place: those past it take the list, sorted as before).
    const i64 half = static_cast<i64>(std::ceil(wind_distance / k_square)) + 2;
    const bool grid = half <= 32 && std::isfinite(eye.x) && std::isfinite(eye.z);
    const i64 side = grid ? 2 * half + 1 : 0;
    const i64 cx = grid ? static_cast<i64>(std::floor(eye.x / k_square)) - half : 0;
    const i64 cz = grid ? static_cast<i64>(std::floor(eye.z / k_square)) - half : 0;
    m_sway_grid.assign(static_cast<usize>(side * side), SwayBox{0, {}, {}, -1.0f});
    m_sway_boxes.clear(); // a vector: keeps its room from frame to frame
    const float distance = frame.settings.wind_distance;
    // A box that sways by `reach`, into its centre's square.
    const auto add = [&](const DVec3& lo, const DVec3& hi, float reach) {
        const i64 sx = static_cast<i64>(std::floor(0.5 * (lo.x + hi.x) / k_square));
        const i64 sz = static_cast<i64>(std::floor(0.5 * (lo.z + hi.z) / k_square));
        if (grid && sx >= cx && sx < cx + side && sz >= cz && sz < cz + side) {
            SwayBox& box = m_sway_grid[static_cast<usize>((sz - cz) * side + (sx - cx))];
            if (box.reach < 0.0f) {
                box = {0, lo, hi, reach};
            } else {
                box.min = {std::min(box.min.x, lo.x), std::min(box.min.y, lo.y), std::min(box.min.z, lo.z)};
                box.max = {std::max(box.max.x, hi.x), std::max(box.max.y, hi.y), std::max(box.max.z, hi.z)};
                box.reach = std::max(box.reach, reach);
            }
            return;
        }
        const u64 key = (static_cast<u64>(sx) << 32) ^ (static_cast<u64>(sz) & 0xFFFF'FFFFu);
        m_sway_boxes.push_back({key, lo, hi, reach});
    };
    const auto one = [&](u32 i) {
        const Instance& in = frame.instances[i];
        const usize m = std::min<usize>(in.material, material_limit);
        if (m_material_sways[m] == 0) {
            return;
        }
        const Mesh& mesh = m_meshes[in.mesh];
        if (mesh.skin != nullptr || !(mesh.top > 0.0f)) {
            return;
        }
        // (wind_reach, by the material's line.)
        const DVec3 rel = in.position - eye;
        const double away2 = rel.x * rel.x + rel.y * rel.y + rel.z * rel.z;
        if (!(away2 < wind_distance * wind_distance)) {
            return;
        }
        const float away = static_cast<float>(std::sqrt(away2));
        const float fade = std::clamp((distance - away) / (distance / 3.0f), 0.0f, 1.0f);
        const float scale = std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)});
        const float reach = (m_material_lean[m].first * mesh.top * scale + m_material_lean[m].second) * fade;
        if (!(reach > 0.0f) || !std::isfinite(reach)) {
            return; // (a reach of no size, or none: a box of inf would hide its square's others)
        }
        const geometry::Sphere& b = mesh.data->bounds;
        const Vec3 c = rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        const double r = static_cast<double>(b.radius) * static_cast<double>(scale);
        const DVec3 centre = in.position + DVec3{c.x, c.y, c.z};
        add(centre - DVec3{r, r, r}, centre + DVec3{r, r, r}, reach);
    };
    // (A cell wholly past the wind's distance, or of materials that do not sway, has none that sways.)
    each_valid(
        [&](const DrawnCell& c) {
            bool sways = false;
            std::array<bool, CellLook::k_kept> swaying{}; // by the look's materials
            usize swaying_count = 0;                      // of its instances not kept
            for (u32 k = 0; k < c.look->material_count; ++k) {
                swaying[k] = m_material_sways[std::min<usize>(c.look->materials[k], material_limit)] != 0;
                sways = sways || swaying[k];
                if (swaying[k] && k < c.look->loose_materials) swaying_count += c.look->material_uses[k];
            }
            if (!sways || !(nearest2(c.look->at_lo, c.look->at_hi, eye) < wind_distance * wind_distance)) {
                return;
            }
            // Few of its instances sway (a plant in a tower): those one by one. (By squares, the plant would
            // have the whole tower's height of pages drawn again, leaning as its largest wall would.)
            if (swaying_count * 8 < c.look->count) {
                for (u32 s = c.at; s < c.at + c.drawn; ++s) {
                    if (swaying[c.look->material_of[m_valid[s] - c.look->first]]) one(m_valid[s]);
                }
                return;
            }
            // A cell drawn whole, none of whose meshes is skinned: by its squares' boxes (CellLook::squares,
            // round its instances' spheres: those that do not sway, a tree's trunk among its crowns, widen
            // them a little), its tallest mesh leaning as its material that leans most would, faded as an instance at the nearest point of the box round its places would be (no
            // less than any of its instances', which fade by their places: a square in the outer third of
            // the wind's distance has its pages drawn again a little more than one by one would, not each
            // of its instances read every frame); its kept ones one by one.
            const CellLook& look = *c.look;
            // (It used to need all of a cell's materials to sway and all its meshes to have a top: a wood's
            // trunks do not, so every tree near the camera was read one by one, every frame.)
            // (Its kept ones, a cell's ground tile among them, go one by one: their meshes and materials,
            // a tile's top hundreds of metres up, are not the squares'. CellLook::pairs: which of its meshes
            // its other instances draw with which of its materials.)
            bool by_square = look.any_pairs;
            for (u32 k = 0; by_square && k < look.mesh_count; ++k) {
                const bool used = look.pairs[k] != 0;
                by_square = !used || m_meshes[look.meshes[k]].skin == nullptr;
            }
            if (grid && by_square && look.usable && c.drawn + look.holes.size() == look.count) {
                // (Each mesh's top as it is now, at the largest scale: a mesh made again under its id with
                // the same sphere may stand taller than when the look was made.)
                float reach = 0.0f;
                for (u32 k = 0; k < look.mesh_count; ++k) {
                    const float top = m_meshes[look.meshes[k]].top;
                    if (!(top > 0.0f)) continue; // (it does not sway, or hangs: its shadow keeps still)
                    for (u32 j = 0; j < look.material_count; ++j) {
                        if ((look.pairs[k] >> j & 1u) == 0) continue;
                        const auto& lean = m_material_lean[std::min<usize>(look.materials[j], material_limit)];
                        reach = std::max(reach, lean.first * top * look.most_scale + lean.second);
                    }
                }
                if (std::isfinite(reach)) {
                    for (const CellLook::Square& q : look.squares) {
                        if (!(q.lo.x <= q.hi.x) || !(reach > 0.0f)) continue;
                        const float away = static_cast<float>(std::sqrt(nearest2(q.at_lo, q.at_hi, eye)));
                        const float fade = std::clamp((distance - away) / (distance / 3.0f), 0.0f, 1.0f);
                        if (fade > 0.0f) add(q.lo, q.hi, reach * fade);
                    }
                    for (const u32 r : look.kept) one(look.first + r);
                    return;
                }
            }
            for (u32 s = c.at; s < c.at + c.drawn; ++s) one(m_valid[s]);
        },
        one);
    for (const SwayBox& box : m_sway_grid) {
        if (box.reach > 0.0f) m_shadows->sway(box.min, box.max, box.reach);
    }
    // The rest (no grid, or off it): one box per square, sorted by square, then merged.
    std::sort(m_sway_boxes.begin(), m_sway_boxes.end(),
              [](const SwayBox& a, const SwayBox& b) { return a.square < b.square; });
    for (usize i = 0; i < m_sway_boxes.size();) {
        SwayBox box = m_sway_boxes[i];
        usize j = i + 1;
        for (; j < m_sway_boxes.size() && m_sway_boxes[j].square == box.square; ++j) {
            const SwayBox& b = m_sway_boxes[j];
            box.min = {std::min(box.min.x, b.min.x), std::min(box.min.y, b.min.y), std::min(box.min.z, b.min.z)};
            box.max = {std::max(box.max.x, b.max.x), std::max(box.max.y, b.max.y), std::max(box.max.z, b.max.z)};
            box.reach = std::max(box.reach, b.reach);
        }
        m_shadows->sway(box.min, box.max, box.reach);
        i = j;
    }
}

void Renderer::draw_shadows(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame,
                            const gpu::FrameConstants& base) {
    const SceneInstancesOnly scene_only(data);
    const u32 budget = std::clamp<u32>(frame.settings.shadow_pages_per_frame, 1u, 4096u);
    const u32 sway_budget = std::min<u32>(frame.settings.wind_shadow_pages_per_frame, 4096u);
    const u32 giant_budget = std::min<u32>(frame.settings.giant_shadow_pages_per_frame, 4096u);
    const std::vector<ShadowPages::Draw> draws = m_shadows->plan(budget, sway_budget, giant_budget);
    // The table and levels as they are now, drawn pages marked: shading and
    // the page raster read them.
    // (The previous view's after the current's: shading falls back on it.)
    m_shadow_table.resize(2 * size_t{m_shadows->levels()} * ShadowPages::k_slots);
    m_shadows->write_table(m_shadow_table);
    m_shadow_levels.resize(2 * size_t{m_shadows->levels()});
    m_shadows->write_levels(m_shadow_levels, frame.view.position);
    data.shadow_table = cmd.upload(bytes_of(m_shadow_table));
    data.shadow_levels = cmd.upload(bytes_of(m_shadow_levels));
    if (data.shadow_table.data == nullptr || data.shadow_levels.data == nullptr) {
        return;
    }
    cmd.begin_timing("shadows");
    // This frame's requests start empty.
    cmd.barrier(m_shadow_requests, rhi::ResourceState::shader_write);
    {
        gpu::ShadowClearPush push{};
        push.target = m_device.write_descriptor(m_shadow_requests);
        push.list = data.frame.descriptor;
        push.count = m_shadows->levels() * (ShadowPages::k_slots / 32);
        cmd.set_pipeline(m_shadow_clear_words);
        cmd.push(push);
        cmd.dispatch(groups_of(push.count, 64));
    }
    if (!draws.empty()) {
        // Pages drawn again start empty.
        std::vector<u32> pages;
        pages.reserve(draws.size());
        for (const ShadowPages::Draw& d : draws) {
            pages.push_back(d.physical);
        }
        const rhi::TransientMemory list = cmd.upload(bytes_of(pages));
        if (list.data != nullptr) {
            cmd.barrier(m_shadow_atlas, rhi::ResourceState::shader_write);
            gpu::ShadowClearPush push{};
            push.target = m_device.write_descriptor(m_shadow_atlas);
            push.list = list.descriptor;
            push.list_offset = list.offset;
            push.count = static_cast<u32>(pages.size());
            cmd.set_pipeline(m_shadow_clear_pages);
            cmd.push(push);
            constexpr u32 page_words = ShadowPages::k_page_texels * ShadowPages::k_page_texels;
            cmd.dispatch(page_words / 4 / 64, push.count);
            cmd.barrier(m_shadow_atlas, rhi::ResourceState::shader_write); // cleared before drawn
        }
    }
    // Per level with pages to draw: cull and draw what casts onto them,
    // seen from the sun over the level's window, kept to those pages.
    const ShadowPages::Basis& b = m_shadows->basis();
    const double range = m_shadows->desc().depth_range;
    const DVec3 camera_light = m_shadows->to_light(frame.view.position);
    const double depth_offset = m_shadows->depth_offset(frame.view.position);
    for (u32 level = 0; level < m_shadows->levels() && data.instance_count > 0; ++level) {
        i32 x0 = std::numeric_limits<i32>::max(), y0 = x0;
        i32 x1 = std::numeric_limits<i32>::min(), y1 = x1;
        for (const ShadowPages::Draw& d : draws) {
            if (d.level == level) {
                x0 = std::min(x0, d.page_x);
                y0 = std::min(y0, d.page_y);
                x1 = std::max(x1, d.page_x);
                y1 = std::max(y1, d.page_y);
            }
        }
        if (x0 > x1) {
            continue;
        }
        const double page = m_shadows->page_size(level);
        const double texel = m_shadows->texel_size(level);
        const double width = page * ShadowPages::k_pages_per_axis;
        const i32 wx = m_shadows->window_x(level);
        const i32 wy = m_shadows->window_y(level);
        // The window's corner, light space, relative to the camera.
        const double ox = double(wx) * page - camera_light.x;
        const double oy = double(wy) * page - camera_light.y;
        gpu::FrameConstants k = base;
        k.instance_count = data.instance_count; // (the scene's: SceneInstancesOnly)
        // Casters grow by the same share of a texel as the view's of a
        // pixel: a trunk thinner than a texel still casts onto one.
        k.grow[0] = float(texel) * grow_of(frame.settings);
        k.grow[1] = 0.0f;
        k.grow[2] = 0.0f;
        k.grow[3] = 0.0f; // (a laid instance casts from where it is)
        k.threshold = lod_error_of(frame.settings); // (texels: supersampling is the view's alone)
        // Camera-relative world to the window's clip space: x right, y
        // down the texel rows, depth 0.5 - (z - anchor) / range (larger:
        // nearer the sun; from a fixed anchor, so cached pages stay right
        // as the camera moves).
        Mat4 m;
        const double sx = 2.0 / width;
        m.at(0, 0) = float(b.x.x * sx);
        m.at(0, 1) = float(b.x.y * sx);
        m.at(0, 2) = float(b.x.z * sx);
        m.at(0, 3) = float(-ox * sx - 1.0);
        m.at(1, 0) = float(-b.y.x * sx);
        m.at(1, 1) = float(-b.y.y * sx);
        m.at(1, 2) = float(-b.y.z * sx);
        m.at(1, 3) = float(oy * sx + 1.0);
        m.at(2, 0) = float(-b.z.x / range);
        m.at(2, 1) = float(-b.z.y / range);
        m.at(2, 2) = float(-b.z.z / range);
        m.at(2, 3) = float(0.5 + depth_offset);
        m.at(3, 0) = 0.0f;
        m.at(3, 1) = 0.0f;
        m.at(3, 2) = 0.0f;
        m.at(3, 3) = 1.0f;
        std::memcpy(k.view_proj, m.m, sizeof(k.view_proj));
        // Culling: the pages' rectangle across the light, and nothing
        // nearer the sun than half the depth range from the anchor (depth 1).
        const double lx0 = ox + double(x0 - wx) * page;
        const double lx1 = ox + double(x1 + 1 - wx) * page;
        const double ly0 = oy + double(y0 - wy) * page;
        const double ly1 = oy + double(y1 + 1 - wy) * page;
        const auto plane = [&k](u32 i, const DVec3& n, double w) {
            k.planes[i * 4 + 0] = float(n.x);
            k.planes[i * 4 + 1] = float(n.y);
            k.planes[i * 4 + 2] = float(n.z);
            k.planes[i * 4 + 3] = float(w);
        };
        plane(0, b.x, -lx0);
        plane(1, -b.x, lx1);
        plane(2, b.y, -ly0);
        plane(3, -b.y, ly1);
        plane(4, b.z, range * (0.5 - depth_offset)); // depth 1 is z_rel = range * (offset - 0.5)
        // LOD by the texel: the error over a distance that never wins. (The levels the soft
        // edges read together by one error at most: ShadowPages::detail_texel.)
        constexpr float k_far = 1.0e7f;
        k.near_plane = k_far;
        k.pixels_per_unit = float(double(k_far) / texel);
        // The levels the soft edges read together go by one rule instead (ShadowPages::
        // detail_texel): the view's own detail there (the error it allows at that distance from
        // the camera, which `base` holds), and k_caster_error at the finest. So they hold the
        // same shapes, no finer than what the view draws and has loaded: a far page of theirs
        // draws no whole trees, and keeps no fine groups in memory.
        if (const double view_error = double(base.threshold) / std::max(double(base.pixels_per_unit), 1e-6);
            ShadowPages::detail_texel(texel, double(k.threshold)) < texel && view_error > 0.0) {
            k.pixels_per_unit = float(double(k.threshold) / view_error);
            k.near_plane = float(ShadowPages::k_caster_error / view_error);
        }
        k.occlusion = 0;
        k.camera_delta[3] = 0.0f;
        const rhi::TransientMemory frame_k = cmd.upload(bytes_of_one(k));
        if (frame_k.data == nullptr) {
            break;
        }
        CullBuffers& c = m_shadow_cull;
        const gpu::CullPush push = cull_push(c, data, frame_k, false);
        cull_first_pass(cmd, c, data, push);
        cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
        cmd.barrier(c.counters, rhi::ResourceState::shader_read);
        cmd.barrier(c.visible, rhi::ResourceState::shader_read);
        cmd.barrier(m_shadow_atlas, rhi::ResourceState::shader_write);
        rhi::RenderPassDesc pass;
        pass.color_count = 0;
        pass.width = ShadowPages::k_pages_per_axis * ShadowPages::k_page_texels;
        pass.height = pass.width;
        cmd.begin_render_pass(pass);
        const u32 t = ShadowPages::k_page_texels;
        cmd.set_scissor(u32(x0 - wx) * t, u32(y0 - wy) * t, u32(x1 - x0 + 1) * t, u32(y1 - y0 + 1) * t);
        const bool mesh = data.use_mesh_shaders && m_shadow_mesh.valid();
        gpu::RasterPush r{};
        r.frame = frame_k.descriptor;
        r.frame_offset = frame_k.offset;
        r.instances = data.instances.descriptor;
        r.instance_offset = data.instances.offset;
        r.meshes = data.meshes.descriptor;
        r.mesh_offset = data.meshes.offset;
        r.visible = m_device.read_descriptor(c.visible);
        r.visible_offset = 0;
        r.range = m_device.read_descriptor(c.counters);
        r.range_offset = gpu::k_slot_range * 4;
        r.shadow_atlas = m_device.write_descriptor(m_shadow_atlas);
        r.shadow_table = data.shadow_table.descriptor;
        r.shadow_table_offset = data.shadow_table.offset + level * ShadowPages::k_slots * 4;
        r.shadow_page_x = wx;
        r.shadow_page_y = wy;
        r.materials = data.materials.descriptor;
        r.material_offset = data.materials.offset;
        r.material_count = data.material_count;
        // Cut-out materials cast through their own draw (alpha tested);
        // the rest in one.
        constexpr u32 k_cut_kinds = 0b1100u;
        const bool cuts = (data.kinds & k_cut_kinds) != 0u;
        for (u32 draw = 0; draw < (cuts ? 2u : 1u); ++draw) {
            const bool cut = draw == 1;
            cmd.set_pipeline(mesh ? (cut ? m_shadow_mesh_cut : m_shadow_mesh)
                                  : (cut ? m_shadow_vertex_cut : m_shadow_vertex));
            // (Never glass, a kind past these: it casts no shadow; nor what casts none.)
            // (Glass out of view is still in the table: it is left out too.)
            r.kinds = !cuts && !data.table_glass ? 0u : cut ? k_cut_kinds : ~k_cut_kinds & 0b1111u;
            if (data.no_shadow) r.kinds = (r.kinds == 0u ? 0b1111u : r.kinds) | gpu::k_kinds_shadow;
            cmd.push(r);
            if (mesh) {
                cmd.dispatch_mesh_indirect(c.args, gpu::k_args_raster);
            } else {
                cmd.draw_indirect(c.args, gpu::k_args_raster + 16);
            }
            ++m_shadow_draws;
        }
        cmd.end_render_pass();
    }
    cmd.barrier(m_shadow_atlas, rhi::ResourceState::shader_read);
    cmd.end_timing();
}

void Renderer::copy_light_depth(rhi::CommandList& cmd) {
    const u64 frame_index = m_device.frames_completed();
    const u32 slot = static_cast<u32>(frame_index % 3);
    m_light_depth_frame[slot] = ~u64{0}; // (until its meta is set, at the end of culling)
    const rhi::BufferHandle back = m_light_depth_readback[slot];
    if (!back.valid() || m_hzb_mips == 0) return;
    const u32 first = light_occlusion_first_level(m_hzb_width, m_hzb_height, m_hzb_mips);
    const u64 texels = light_occlusion_texels(m_hzb_width, m_hzb_height, first, m_hzb_mips);
    cmd.barrier(m_hzb, rhi::ResourceState::copy_source);
    cmd.copy_buffer(back, 0, m_hzb, light_occlusion_offset(m_hzb_width, m_hzb_height, first) * 4, texels * 4);
    cmd.barrier(m_hzb, rhi::ResourceState::shader_read);
    m_light_depth_copied = true;
    m_light_depth_slot = slot;
    m_light_depth_index = frame_index;
}

const DepthSnapshot* Renderer::light_depth() {
    // The newest copy the GPU is done with, no more than 8 frames old.
    const u64 now = m_device.frames_completed();
    u32 best = 3;
    for (u32 i = 0; i < 3; ++i) {
        const u64 tag = m_light_depth_frame[i];
        if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now && now - tag <= 8 &&
            (best == 3 || tag > m_light_depth_frame[best])) {
            best = i;
        }
    }
    if (best == 3) return nullptr;
    if (m_light_depth_taken != m_light_depth_frame[best] || !m_light_depth->valid) {
        const DepthSnapshot& meta = m_light_depth_meta[best];
        const u64 texels = light_occlusion_texels(meta.width, meta.height, meta.first, meta.levels);
        if (meta.width != m_hzb_width || meta.height != m_hzb_height || texels == 0) {
            return nullptr; // (copied before the size changed: its buffer is not that size)
        }
        const u8* bytes = m_device.invalidate_readback(m_light_depth_readback[best], texels * 4)
                              ? m_device.mapped(m_light_depth_readback[best])
                              : nullptr;
        if (bytes == nullptr) return nullptr;
        DepthSnapshot& d = *m_light_depth;
        d.camera = meta.camera;
        d.view = meta.view;
        d.p00 = meta.p00;
        d.p11 = meta.p11;
        d.near_plane = meta.near_plane;
        d.width = meta.width;
        d.height = meta.height;
        d.first = meta.first;
        d.levels = meta.levels;
        d.depths.resize(texels);
        std::memcpy(d.depths.data(), bytes, texels * 4);
        light_occlusion_nearest(d);
        d.valid = true;
        m_light_depth_taken = m_light_depth_frame[best];
    }
    return m_light_depth.get();
}

void Renderer::water_seen(float seen[2]) const {
    seen[0] = seen[1] = 0.0f;
    if (m_device.backend() == rhi::Backend::null) {
        seen[0] = seen[1] = 4.0f; // (nothing is drawn to count: all of it, as given)
        return;
    }
    // The newest count the GPU is done with; none in the last frames (no water pass ran): none seen.
    const u64 now = m_device.frames_completed();
    u32 best = 3;
    for (u32 i = 0; i < 3; ++i) {
        const u64 tag = m_water_seen_frame[i];
        if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now && now - tag <= 8 &&
            (best == 3 || tag > m_water_seen_frame[best])) {
            best = i;
        }
    }
    const u8* bytes = best < 3 ? m_device.mapped(m_water_seen_readback[best]) : nullptr;
    if (bytes == nullptr || m_width == 0 || m_height == 0) {
        return;
    }
    u32 counts[2];
    std::memcpy(counts, bytes, sizeof(counts));
    // (One pixel in 64 is counted, water.slang's k_seen_step squared; under two: none
    // worth a view. In the units of a reflector's box: all the screen is 4.)
    const float pixels = static_cast<float>(m_width) * static_cast<float>(m_height);
    for (u32 i = 0; i < 2; ++i) {
        seen[i] = counts[i] >= 2 ? std::min(static_cast<float>(counts[i]) * 64.0f * 4.0f / pixels, 4.0f) : 0.0f;
    }
}

void Renderer::drop_mirror_targets(u32 set) {
    MirrorTargets& targets = m_mirror_targets[set];
    for (rhi::TextureHandle* t : {&targets.vis, &targets.depth, &targets.radiance}) {
        m_device.destroy(*t); // (deferred by the device until the GPU is done with them)
    }
    targets = MirrorTargets{};
}

bool Renderer::ensure_mirror_targets(u32 set, float scale) {
    MirrorTargets& targets = m_mirror_targets[set];
    const float share = std::isfinite(scale) ? std::clamp(scale, 0.25f, 1.0f) : 1.0f;
    const u32 width = std::max<u32>(static_cast<u32>(std::lround(static_cast<float>(m_width) * share)), 1u);
    const u32 height = std::max<u32>(static_cast<u32>(std::lround(static_cast<float>(m_height) * share)), 1u);
    if (targets.width == width && targets.height == height) {
        return !targets.failed;
    }
    drop_mirror_targets(set);
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = rhi::Format::depth32_float;
    desc.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
    desc.name = "mirror depth";
    targets.depth = m_device.create_texture(desc);
    desc.format = rhi::Format::rg32_uint;
    desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
    desc.name = "mirror visibility buffer";
    targets.vis = m_device.create_texture(desc);
    desc.format = rhi::Format::rgba16_float;
    desc.name = "mirror radiance";
    targets.radiance = m_device.create_texture(desc);
    targets.width = width;
    targets.height = height;
    if (!targets.depth.valid() || !targets.vis.valid() || !targets.radiance.valid()) {
        // Not tried again each frame at this size (the size is remembered).
        for (rhi::TextureHandle* t : {&targets.vis, &targets.depth, &targets.radiance}) {
            m_device.destroy(*t);
            *t = {};
        }
        targets.failed = true;
        log_error("render", "mirrors: no room for the mirrored view's targets");
        return false;
    }
    return true;
}

namespace {
// How far a mirrored view draws (0: no limit): a mirror's, or water's.
float mirror_reach(const RenderSettings& settings, bool water) {
    const float reach = water ? settings.planar_water_far : settings.planar_reflection_far;
    return std::isfinite(reach) ? std::clamp(reach, 0.0f, 1.0e6f) : 0.0f;
}
} // namespace

bool Renderer::raster_mirror(rhi::CommandList& cmd, const FrameData& all, const FrameInput& frame,
                             const gpu::FrameConstants& base) {
    FrameData data = all;
    // (The foliage too: grown for the main view, which sees most of what water mirrors,
    // the far bank's grass and bushes over their reflection.)
    const MirrorView& m = *m_mirror;
    mirror_scissor(m, m_mirror_targets[m_mirror_set].width, m_mirror_targets[m_mirror_set].height, m_mirror_box);
    if (!m.on || data.instance_count == 0 || m_mirror_box[2] == 0 || m_mirror_box[3] == 0) {
        return false;
    }
    // The frame's constants for the mirrored camera: positions stay relative to the frame's
    // camera, so its eye goes with them (the rays' w: common.slang's eye_of).
    gpu::FrameConstants k = base;
    k.instance_count = data.instance_count;
    std::memcpy(k.view_proj, m.view_proj.m, sizeof(k.view_proj));
    const Mat4 view = view_from_orientation(m.view.orientation);
    float view_rows[12];
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col) {
            view_rows[r * 4 + col] = view.at(r, col);
        }
        view_rows[r * 4 + 3] = 0.0f;
    }
    // (How far it draws: common.slang's far_cut. Nothing hides anything from its culling, so
    // without it a mirror would draw all the world in its cone.)
    view_rows[3] = mirror_reach(frame.settings, m.water);
    std::memcpy(k.view_rows, view_rows, sizeof(view_rows));
    std::memcpy(k.prev_view_rows, view_rows, sizeof(view_rows));
    std::memcpy(k.planes, m.planes, sizeof(m.planes));
    static_assert(sizeof(k.planes) == sizeof(m.planes));
    const float view_fov = degrees_to_radians(std::clamp(m.view.vertical_fov_degrees, 1.0f, 170.0f));
    const float tan_y = std::tan(view_fov * 0.5f);
    set4(k.ray_x, rotate(m.view.orientation, {1, 0, 0}) * (tan_y * m_aspect), m.eye.x);
    set4(k.ray_y, rotate(m.view.orientation, {0, 1, 0}) * tan_y, m.eye.y);
    set4(k.ray_z, rotate(m.view.orientation, {0, 0, -1}), m.eye.z);
    k.width = static_cast<float>(m_mirror_targets[m_mirror_set].width);
    k.height = static_cast<float>(m_mirror_targets[m_mirror_set].height);
    // (Detail by the mirrored image's own pixels.)
    k.pixels_per_unit = 0.5f / tan_y * static_cast<float>(m_mirror_targets[m_mirror_set].height);
    k.grow[1] = grow_of(frame.settings) / k.pixels_per_unit;
    k.grow[3] = laid_pixels(frame.settings, 1.0f) / k.pixels_per_unit;
    k.occlusion = 0;          // no depth pyramid of its own
    k.camera_delta[3] = 0.0f;
    m_mirror_frame = cmd.upload(bytes_of_one(k));
    if (m_mirror_frame.data == nullptr) {
        return false; // out of memory: no mirror this frame
    }
    cmd.begin_timing("mirror");
    // What its view holds (asking streaming for what is not loaded, after the view's own
    // requests in the same list: what only a mirror shows is as fine as the rest), then
    // drawn by the frame's own pipelines, one sample a pixel.
    CullBuffers& c = m_mirror_cull;
    gpu::CullPush cull = cull_push(c, data, m_mirror_frame, true);
    cull.request_counters = m_device.write_descriptor(m_cull.counters);
    // (Water's mirror shows the GPU foliage within its reach; a mirror's, none: a wall
    // mirror sees what is behind the camera, which the foliage was not grown for.)
    const float foliage = std::isfinite(frame.settings.planar_water_foliage)
                              ? std::clamp(frame.settings.planar_water_foliage, 0.0f, 1000.0f)
                              : 0.0f;
    cull.foliage_from = all.scene_instance_count;
    cull.foliage_reach = m.water ? foliage : -1.0f;
    cmd.barrier(m_cull.counters, rhi::ResourceState::shader_write);
    cull_first_pass(cmd, c, data, cull);
    cmd.barrier(c.args, rhi::ResourceState::indirect_argument);
    cmd.barrier(c.counters, rhi::ResourceState::shader_read);
    cmd.barrier(c.visible, rhi::ResourceState::shader_read);
    rhi::RenderPassDesc pass;
    pass.colors[0] = {m_mirror_targets[m_mirror_set].vis, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
    pass.depth = {m_mirror_targets[m_mirror_set].depth, rhi::LoadOp::clear, 0.0f};
    cmd.begin_render_pass(pass);
    cmd.set_scissor(m_mirror_box[0], m_mirror_box[1], m_mirror_box[2], m_mirror_box[3]);
    draw_kinds(cmd, data, data.use_mesh_shaders ? m_raster_mesh : m_raster_vertex, m_mirror_frame, &c);
    cmd.end_render_pass();
    cmd.barrier(m_mirror_targets[m_mirror_set].vis, rhi::ResourceState::shader_read);
    cmd.barrier(m_mirror_targets[m_mirror_set].depth, rhi::ResourceState::shader_read); // (water reads what it drew)
    cmd.end_timing();
    return true;
}

bool Renderer::shade_mirror(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                            const gpu::ResolvePush& push, const gpu::ResolveExtras& extras, bool sky) {
    // Shading's extras for it: what goes by the frame's own pixels is left out (the far
    // field, ambient occlusion, contact shadows, characters' occlusion, the ground's layers,
    // hair's shade, dust, the screen's and the voxels' reflections, multisampling, the clouds
    // and the air over the view, what falls), and its lamps are its own clusters'.
    gpu::ResolveExtras e = extras;
    e.far_on = 0;
    e.reflect_on = 0;
    e.ao_on = 0;
    e.contact_on = 0;
    e.grass_on = 0;
    e.occlusion_on = 0;
    e.terrain_on = 0;
    e.hair_casters = 0;
    e.dust_count = 0;
    e.sample_groups = rhi::k_no_descriptor;
    e.edge_on = 0; // (the edge pass lists the frame's own pixels)
    e.planar_on = 0;
    const bool lamps = data.mirror_lights.data != nullptr && data.mirror_light_count != 0;
    e.lights = lamps ? data.mirror_lights.descriptor : data.frame.descriptor;
    e.light_count = lamps ? data.mirror_light_count : 0u;
    e.light_offset = lamps ? data.mirror_lights.offset : 0u;
    e.light_cluster_offset = data.mirror_light_cluster_offset;
    e.light_entry_offset = data.mirror_light_entry_offset;
    e.light_shadow_offset = data.mirror_light_shadow_offset;
    bool zone_fog = false;
    if (sky && m_sky_params != nullptr) {
        gpu::SkyParams p = *m_sky_params;
        p.flags &= ~1u;         // no clouds before its pixels (the cloud targets are the frame's)
        p.atmosphere &= ~2u;    // nor the air over the view (its froxels are the frame's)
        p.fog_light_far = 0.0f; // nor the light in the air (the same)
        p.under[0] = -std::abs(p.under[0]); // (under the ground, then, no light in its air at all)
        p.weather_flags &= ~9u; // nor rain, snow or sand in the air (the frame's fall over the mirror already)
        // The zones' fog over its own view (what of it a pixel is, by its own image's size).
        zone_fog = p.zone_fog != 0u;
        if (zone_fog) p.zone_fog = m_device.read_descriptor(m_zone_fog[1]) + 1u;
        p.full_size[0] = static_cast<float>(m_mirror_targets[m_mirror_set].width);
        p.full_size[1] = static_cast<float>(m_mirror_targets[m_mirror_set].height);
        p.bolt_light = 0.0f;    // nor a bolt (its points are from the frame's camera; the frame draws it over the mirror's part)
        const rhi::TransientMemory params = cmd.upload(bytes_of_one(p));
        e.sky_params = params.data != nullptr ? params.descriptor : data.frame.descriptor;
        e.sky_params_offset = params.data != nullptr ? params.offset : 0u;
        e.sky_on = params.data != nullptr ? 1u : 0u;
        zone_fog = zone_fog && params.data != nullptr;
    }
    const rhi::TransientMemory extras_memory = cmd.upload(bytes_of_one(e));
    if (extras_memory.data == nullptr) {
        return false; // out of memory: no mirror this frame
    }
    cmd.begin_timing("mirror");
    if (zone_fog) {
        gpu::SkyPush fog{};
        fog.params = e.sky_params;
        fog.params_offset = e.sky_params_offset;
        fog.frame = m_mirror_frame.descriptor;
        fog.frame_offset = m_mirror_frame.offset;
        fog.target = m_device.write_descriptor(m_zone_fog[1]);
        fog.bodies = data.frame.descriptor;
        cmd.barrier(m_zone_fog[1], rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_zone_fog_pass);
        cmd.push(fog);
        cmd.dispatch((k_zone_fog_width + 7) / 8, (k_zone_fog_height + 7) / 8);
        cmd.barrier(m_zone_fog[1], rhi::ResourceState::shader_read);
    }
    // Shaded as the frame is, by a pass of its own without what is left out above (under half the shader). (Every pixel of
    // its box is written, and the frame reads no other: nothing to clear.)
    rhi::RenderPassDesc shade;
    const Vec3& bg = frame.lighting.background;
    shade.colors[0] = {m_mirror_targets[m_mirror_set].radiance, rhi::LoadOp::discard, {bg.x, bg.y, bg.z, 0.0f}};
    cmd.begin_render_pass(shade);
    cmd.set_scissor(m_mirror_box[0], m_mirror_box[1], m_mirror_box[2], m_mirror_box[3]);
    cmd.set_pipeline(m_mirror_pass);
    gpu::ResolvePush p = push;
    p.relief_patches = rhi::k_no_descriptor; // (a mirror's view draws no relief)
    p.relief_triangles = rhi::k_no_descriptor;
    p.frame = m_mirror_frame.descriptor;
    p.frame_offset = m_mirror_frame.offset;
    p.visible = m_device.read_descriptor(m_mirror_cull.visible);
    p.visible_offset = 0;
    p.vis = m_device.read_descriptor(m_mirror_targets[m_mirror_set].vis);
    p.tile_columns = 0; // no decals: their tiles are the frame's
    p.tile_rows = 0;
    p.extras = extras_memory.descriptor;
    p.extras_offset = extras_memory.offset;
    cmd.push(p);
    cmd.draw(3);
    ++m_stats.draws;
    cmd.end_render_pass();
    cmd.barrier(m_mirror_targets[m_mirror_set].radiance, rhi::ResourceState::shader_read);
    cmd.end_timing();
    return true;
}

void Renderer::update_particles(rhi::CommandList& cmd, const FrameInput& frame) {
    const double seconds = frame.particle_seconds >= 0.0f ? frame.particle_seconds : frame.delta_seconds;
    const ParticleRing::Frame& f = m_particles->update(frame.particle_bursts, frame.particle_styles, seconds,
                                                       frame.view.position, frame.wind, frame.particle_world);
    const std::span<const gpu::Particle> born = m_particles->born_records();
    if (born.empty()) {
        return;
    }
    // Written into the ring where they go, in two copies where they wrap
    // past its end. No upload memory (logged): they are taken back, so no
    // slot is left holding an old record the ring thinks is new.
    const u32 bytes = static_cast<u32>(born.size() * sizeof(gpu::Particle)); // at most 1 MiB
    const rhi::TransientMemory up = cmd.allocate(bytes);
    if (up.data == nullptr) {
        m_particles->forget_births();
        return;
    }
    std::memcpy(up.data, born.data(), bytes);
    const u32 first = std::min(static_cast<u32>(born.size()), k_max_particles - f.born_first);
    cmd.barrier(m_particle_ring, rhi::ResourceState::copy_dest);
    cmd.copy_buffer(m_particle_ring, u64{f.born_first} * sizeof(gpu::Particle), up.buffer, up.offset,
                    u64{first} * sizeof(gpu::Particle));
    if (first < born.size()) {
        cmd.copy_buffer(m_particle_ring, 0, up.buffer, up.offset + u64{first} * sizeof(gpu::Particle),
                        u64{born.size() - first} * sizeof(gpu::Particle));
    }
    cmd.barrier(m_particle_ring, rhi::ResourceState::shader_read);
}

void Renderer::step_water_sim(rhi::CommandList& cmd, const FrameInput& frame) {
    m_water_sim_stats = {};
    const WaterSimInput& in = frame.water_sim;
    if (!in.on || !m_water_sim->usable()) {
        return;
    }
    if (in.start != m_water_sim_start && in.grid != nullptr) {
        m_water_sim_start = in.start;
        m_water_sim_owed = 0.0;
        if (!m_water_sim->start(cmd, *in.grid)) {
            log_error("render", "water sim: the window could not start (too big, or no upload memory)");
        } else {
            // What stands in it and the ground under it as they are now (the
            // foot that woke it among them), not just as the grid began.
            if (!in.bed.empty()) m_water_sim->set_bed(cmd, in.bed);
            if (!in.lift.empty()) m_water_sim->set_lift(cmd, in.lift);
            if (!in.hold.empty()) m_water_sim->set_hold(cmd, in.hold);
            m_water_sim->set_sources(in.sources);
        }
        m_water_sim_lift = in.lift_version;
        m_water_sim_bed = in.bed_version;
        m_water_sim_hold = in.hold_version;
        m_water_sim_sources = in.sources_version;
    }
    if (!m_water_sim->started()) {
        return;
    }
    if (in.bed_version != m_water_sim_bed) {
        if (m_water_sim->set_bed(cmd, in.bed)) {
            m_water_sim_bed = in.bed_version;
        }
    }
    if (in.lift_version != m_water_sim_lift) {
        if (m_water_sim->set_lift(cmd, in.lift)) {
            m_water_sim_lift = in.lift_version;
        }
    }
    if (in.hold_version != m_water_sim_hold) {
        if (m_water_sim->set_hold(cmd, in.hold)) {
            m_water_sim_hold = in.hold_version;
        }
    }
    if (in.sources_version != m_water_sim_sources) {
        m_water_sim->set_sources(in.sources);
        m_water_sim_sources = in.sources_version;
    }
    m_water_sim_stats.cells = m_water_sim->width() * m_water_sim->height();
    // Steps short enough for water and waves up to max_speed (the solver
    // also holds each face's speed within its step).
    const float max_speed = std::isfinite(in.max_speed) ? std::clamp(in.max_speed, 0.1f, 1000.0f) : 10.0f;
    // (The window's own, kept as it started: the grid is read only then.)
    const float dt = m_water_sim->settings().max_courant * m_water_sim->spacing() / max_speed;
    const double seconds = std::isfinite(in.seconds) ? std::clamp(in.seconds, 0.0, 1.0) : 0.0;
    m_water_sim_owed += seconds;
    const u32 most = std::clamp(in.max_steps, 1u, 64u);
    u32 steps = static_cast<u32>(m_water_sim_owed / dt);
    if (steps > most) {
        steps = most;
        m_water_sim_owed = 0.0; // let the rest go: slower than real time, never over budget
        m_water_sim_stats.behind = true;
    } else {
        m_water_sim_owed -= steps * static_cast<double>(dt);
    }
    if (steps == 0) {
        return;
    }
    cmd.begin_timing("water sim");
    for (u32 n = 0; n < steps; ++n) {
        m_water_sim->step(cmd, dt);
    }
    cmd.end_timing();
    m_water_sim_stats.steps = steps;
}

bool Renderer::water_sim_surface(WaterSimSurface& out) const { return m_water_sim->surface(out); }

void Renderer::particle_stats() {
    // (With the water sim's: both the CPU's, put back wherever the GPU's counts replace the frame's.)
    m_stats.water_sim_steps = m_water_sim_stats.steps;
    m_stats.water_sim_cells = m_water_sim_stats.cells;
    m_stats.water_sim_behind = m_water_sim_stats.behind;
    const ParticleRing::Frame& p = m_particles->frame();
    m_stats.particles = p.count;
    m_stats.particles_born = p.born;
    m_stats.particles_dropped = p.dropped;
    m_stats.particles_cut = p.cut;
    m_stats.particles_traced = p.traced;
    m_stats.particles_hits = p.hits;
    m_stats.particles_casts = p.casts;
    m_stats.particles_untraced = p.untraced;
}

void Renderer::render(rhi::CommandList& cmd, rhi::TextureHandle target, const FrameInput& frame) {
    // mark(s) gives section s the CPU time since the last mark.
    m_cpu_ms = {};
    auto since = std::chrono::steady_clock::now();
    const auto mark = [&](CpuSection section) {
        const auto now = std::chrono::steady_clock::now();
        m_cpu_ms[static_cast<usize>(section)] += std::chrono::duration<float, std::milli>(now - since).count();
        since = now;
    };
    m_stats = {};
    m_land_memory = {};
    m_land_map->update(frame.ground, frame.view.position);
    m_stats.foliage_room = m_desc.foliage_instances;
    m_bed_on = false; // (the ground's heights for the sea's bed: this frame's, or none)
    m_bed_asked = false;
    m_shadow_draws = 0;
    m_shading_extras = {}; // until shading uploads this frame's
    m_grass_shaded = false; // until the grass's shade is made this frame
    m_far_grass_ready = false;
    // Particles are born whatever is drawn (their clock runs on).
    update_particles(cmd, frame);
    // Water that moves runs on whatever is drawn (its clock is the game's).
    step_water_sim(cmd, frame);
    particle_stats();
    upload_grooms(cmd);
    mark(CpuSection::particles);
    const rhi::TextureDesc* target_desc = m_device.describe(target);
    GIANT_ASSERT(target_desc != nullptr && (target_desc->format == rhi::Format::rgba8_srgb ||
                                            target_desc->format == rhi::Format::rgb10a2_unorm),
                 "the renderer draws into a live rgba8_srgb or rgb10a2_unorm (HDR10) render target");
    if (target_desc == nullptr) {
        return;
    }
    m_hdr = target_desc->format == rhi::Format::rgb10a2_unorm;
    {
        const DisplayRange range = display_range_of(frame.settings, frame.display_peak_nits);
        m_display = {range.paper, range.peak};
    }

    const RenderSettings& settings = frame.settings;
    // Supersampling: the frame is drawn larger than the target and averaged
    // down into it at the end (shrink).
    // (Copied: making targets may move the device's descriptions.)
    const u32 target_width = target_desc->width;
    const u32 target_height = target_desc->height;
    const float super_asked = supersampling_of(settings);
    const float picture_scale = std::isfinite(frame.picture_scale) ? std::clamp(frame.picture_scale, 1.0f, k_max_picture_scale) : 1.0f;
    // (No side past what a texture may be, 16384: both sides by the same, so the frame's pixels stay square.)
    const float longest = static_cast<float>(std::max({target_width, target_height, 1u}));
    const float super = std::max(std::min(super_asked, 16384.0f / longest), 1.0f);
    const auto scaled = [&](u32 side) {
        return std::clamp(static_cast<u32>(std::lround(static_cast<float>(side) * super)), side, std::max(side, 16384u));
    };
    u32 width = scaled(target_width);
    u32 height = scaled(target_height);
    bool shrinks = width != target_width || height != target_height;
    if (super_asked != m_super_asked) {
        m_super_asked = super_asked; // a new setting: tried again
        m_super_failed = ~u64{0};
    }
    if (shrinks && u64{width} * height >= m_super_failed) {
        // A larger frame no bigger than this could not be made: as the target is, until the setting changes.
        width = target_width;
        height = target_height;
        shrinks = false;
    }
    // Bloom's halvings down to the screen's pixels (its levels made again for another number of them).
    const auto halvings_to_screen = [&](u32 lines) {
        const float finer = static_cast<float>(lines) / static_cast<float>(std::max(target_height, 1u)) * picture_scale;
        return std::min(static_cast<u32>(std::lround(std::log2(std::max(finer, 1.0f)))), k_most_bloom_first);
    };
    bloom_first(halvings_to_screen(height), width == m_width && height == m_height);
    if (!ensure_targets(width, height, shrinks, m_hdr)) {
        if (!shrinks) {
            return;
        }
        m_super_failed = u64{width} * height;
        log_error("render", "supersampling: no room for the larger frame; drawing at the target's size");
        width = target_width;
        height = target_height;
        shrinks = false;
        bloom_first(halvings_to_screen(height), width == m_width && height == m_height);
        if (!ensure_targets(width, height, false, m_hdr)) {
            return;
        }
    }
    m_multisampled = ensure_sample_targets(!settings.multisampling ? 0u : settings.multisampling_samples == 8 ? 8u : 4u) != 0;
    m_sample_surfaces = settings.multisampling_surfaces;
    m_sample_hair_layers = settings.multisampling_hair_layers;
    // The frame's pixels down one of the target's, and the view's shape:
    // the target's own (the two sides round apart, so the frame's pixels
    // may be a hair off square; what the caller lays over the target with
    // its shape still lines up).
    m_super_scale = static_cast<float>(height) / static_cast<float>(std::max(target_height, 1u));
    m_shown_scale = m_super_scale * picture_scale;
    m_aspect = static_cast<float>(target_width) / static_cast<float>(std::max(target_height, 1u));
    m_frame_height = std::max(height, 1u);
    const rhi::TextureHandle shown = target; // what the caller sees
    if (shrinks) {
        target = m_super;
    }
    bool gpu = settings.gpu_culling;
    // The cells (for the stats: the voxel world and shadows keep their own).
    m_cells_count = static_cast<u32>(frame.cells.size());
    m_cells_changed = changed_cells(frame.cells, frame.instances.size(), m_seen_cells, m_changed_cells)
                          ? static_cast<u32>(m_changed_cells.size())
                          : m_cells_count;
    mark(CpuSection::cells);

    // Newest GPU counts the GPU is done with (frames in flight: two back).
    if (gpu) {
        const u64 now = m_device.frames_completed();
        u32 best = 3;
        for (u32 i = 0; i < 3; ++i) {
            const u64 tag = m_cull.readback_frame[i];
            if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now &&
                (best == 3 || tag > m_cull.readback_frame[best])) {
                best = i;
            }
        }
        if (best < 3) {
            read_stats_slot(best);
            // Each frame's streaming requests are taken once.
            if (m_cull.readback_frame[best] != m_requests_taken) {
                m_requests_taken = m_cull.readback_frame[best];
                m_streamer->take_gpu_requests(best, m_request_count);
            }
        }
    }
    // Load what culling asked for (and the coarsest levels of new meshes)
    // before anything reads the geometry.
    const u32 frame_number = static_cast<u32>(m_device.frames_completed() + 1); // 0 means never
    cmd.begin_timing("streaming");
    aim_skin_floors(frame, height);
    m_streamer->update(cmd, frame_number);
    cmd.end_timing();
    pose_skins(cmd);
    soak_skins(cmd);
    // Textures: what drawn pixels asked for, then level changes (before
    // the material table takes their descriptors).
    read_texture_feedback();
    m_texture_streamed = 0;
    m_feedback_on = false;
    change_textures();
    mark(CpuSection::streaming);
    if (settings.voxel_world) {
        cmd.begin_timing("voxels");
        m_voxels->set_stand_in_radius(settings.far_field_max_radius);
        // (Water off: none in the voxel world either, so the setting compares with and without.)
        if (settings.water) {
            // Changed again within half a second or so (a river running dry below a hole changes
            // ten times a second): the voxel world takes the newest then, not each one (every
            // change makes the whole body's bricks again).
            constexpr u32 k_voxel_water_frames = 30;
            if (frame.water_version != m_voxel_water_given && m_voxel_water_wait == 0) {
                m_voxel_water_given = frame.water_version;
                m_voxel_water_wait = k_voxel_water_frames;
            } else if (m_voxel_water_wait > 0) {
                --m_voxel_water_wait;
            }
            m_voxels->set_water(frame.water_vertices, frame.water_indices, frame.water_looks, m_voxel_water_given);
        } else {
            m_voxel_water_given = ~u64{0};
            m_voxel_water_wait = 0;
            m_voxels->set_water({}, {}, {}, ~u64{0});
        }
        // Skinned meshes are not held: their pose is not the bind the
        // voxels would be made from (they bounce no light; known gap).
        m_voxels->update(cmd, frame.view.position, frame.instances, frame.cells, frame.materials, m_meshes_version,
                         [this](MeshId id) -> std::shared_ptr<const geometry::ClusterMesh> {
                             // Shared: a brick being built on a worker keeps its meshes.
                             return id < m_meshes.size() && m_meshes[id].live && !skinned(id) ? m_meshes[id].data : nullptr;
                         },
                         std::clamp(settings.voxel_ms_per_frame, 0.0f, 1000.0f));
        cmd.end_timing();
    } else {
        m_voxels->idle();
    }
    mark(CpuSection::voxels);
    // Views that light the scene: the lit view and the light alone.
    const bool lit_view = settings.debug_view == DebugView::lit || settings.debug_view == DebugView::lighting ||
                          settings.debug_view == DebugView::far_woods || settings.debug_view == DebugView::diffuse_light ||
                          settings.debug_view == DebugView::specular_light || settings.debug_view == DebugView::bounce_light ||
                          settings.debug_view == DebugView::shadow_search || settings.debug_view == DebugView::shadow_filter;
    // Global illumination: the voxel world lit (in the lit views and the
    // voxel view), a budgeted number of bricks a frame.
    if (!settings.gi) {
        m_voxel_light_failed = false; // try again when turned back on
        m_voxel_lamps_failed = false;
    }
    m_gi_on = settings.gi && settings.voxel_world && (lit_view || settings.debug_view == DebugView::voxels) &&
              ensure_voxel_light();

    if (m_gi_on) {
        // (Where characters' bodies changed since the last frame: lit again ahead of the round.)
        m_voxel_body_lists->track(settings.gi_characters ? frame.occluders : std::span<const Occluder>{},
                                  normalize_or_zero(frame.lighting.sun_direction));
        // The newest "gi" GPU time (a frame or two late) against the bricks
        // lit then, and the bricks that fit this frame's time.
        for (const rhi::GpuTiming& t : m_device.gpu_timings()) {
            if (t.name == "gi") {
                // (Not before two frames were lit: the first timing would be paired with half its bricks;
                // and only where the last two frames lit about as many, so the timing, a frame or two
                // late, is of that many whichever it is.)
                const u32 lit_new = m_gi_lit_before[0];
                const u32 lit_old = m_gi_lit_before[1];
                const bool alike = (lit_new > lit_old ? lit_new - lit_old : lit_old - lit_new) * 20u <=
                                   std::max(lit_new, lit_old);
                if (t.ms != m_gi_timed) {
                    m_gi_timed = t.ms;
                    if (lit_old > 0 && alike) m_gi_budget->measured(t.ms, (lit_new + lit_old) / 2u);
                }
                break;
            }
        }
        const u32 most_bricks = std::clamp<u32>(settings.gi_bricks_per_frame, 1u, 4096u);
        m_gi_allowed = m_gi_budget->bricks(most_bricks, std::min(settings.gi_ms_per_frame, 1000.0f));
        // Flying into new ground, the new bricks waiting (flat, unshaded light until lit) take
        // twice the time while they are many.
        if (m_light_plan->stats().waiting > 4u * m_gi_allowed) {
            m_gi_allowed = std::min(most_bricks, 2u * m_gi_allowed);
        }
        m_gi_allowed = m_gi_budget->vary(m_gi_allowed); // (now and then, for the budget's fit)
        const float turned = finite_in(frame.season_turned, 0.0f, 1.0f, 0.0f), withered = finite_in(frame.season_withered, 0.0f, 1.0f, 0.0f);
        const float fallen = fallen_of(frame);
        // (Leaves another colour at once, a date set by hand: the light they give back too.)
        const bool recolored = std::fabs(turned - m_gi_turned_before) + std::fabs(withered - m_gi_withered_before) + std::fabs(fallen - m_gi_fallen_before) > 0.1f;
        if (m_gi_light_known && (recolored || light_jumped(m_gi_light_before, frame.lighting))) m_light_plan->jumped(frame.view.position);
        m_gi_light_before = frame.lighting;
        m_gi_turned_before = turned;
        m_gi_withered_before = withered;
        m_gi_fallen_before = fallen;
        m_gi_light_known = true;
        if (settings.glow_light) {
            m_glow_lights->find(
                frame.instances, frame.cells, frame.materials, settings.local_lights ? frame.lights : std::span<const LocalLight>{},
                m_meshes_version,
                [this](MeshId id) -> std::shared_ptr<const geometry::ClusterMesh> {
                    return id < m_meshes.size() && m_meshes[id].live && !skinned(id) ? m_meshes[id].data : nullptr;
                },
                [this](const DVec3& lo, const DVec3& hi, std::vector<u32>& out) { m_voxels->over(lo, hi, out); }, frame.view.position);
            for (const GlowChange& c : m_glow_lights->changes()) m_light_plan->changed(c.lo, c.hi);
        } else {
            m_glow_lights->forget();
        }
        m_light_plan->plan(*m_voxels, m_gi_allowed, m_voxel_body_lists->changes());
        m_voxel_ground->fill(m_light_plan->jobs(), m_voxels->clipmap(), frame.ground);
        m_gi_lit_before[1] = m_gi_lit_before[0];
        m_gi_lit_before[0] = m_light_plan->stats().lit;
    } else {
        m_glow_lights->forget();
        m_voxel_body_lists->forget();
        m_light_plan->off();
        m_gi_budget->forget();
        m_gi_lit_before = {};
        m_gi_timed = -1.0f;
        m_gi_allowed = 0;
    }
    mark(CpuSection::gi_plan);

    // Instances with a live mesh, but for the small ones wholly past the
    // far field's distance: the voxel world shows those (once it holds
    // them as they are now).
    const bool far_wanted = settings.voxel_far_field && settings.voxel_world;
    if (!far_wanted && m_far_light.valid()) {
        m_device.destroy(m_far_light); // (its memory back while there is no far field)
        m_far_light = {};
    }
    if (far_wanted && !m_far_light.valid() && !m_far_failed) {
        // Its light's own target (resolve.slang's cs_far), before anything is left to it.
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "far field's light";
        m_far_light = m_device.create_texture(desc);
        m_far_failed = !m_far_light.valid();
        if (m_far_failed) log_warning("render", "far field: no memory for its light; far things are drawn as meshes at this size");
    }
    const bool far_field = far_wanted && lit_view && m_far_light.valid();
    const double far_distance = std::max(static_cast<double>(settings.far_field_distance), 0.0);
    const double far_radius = std::max(static_cast<double>(settings.far_field_max_radius), 0.0);
    // The instance's bounding sphere is wholly past the distance, it is
    // small enough, and the voxel world shows it as it is now.
    VoxelScene::Seen holds_seen; // (this frame's: nothing of the voxel world changes while the instances are asked)
    const auto left_to_voxels = [&](u32 index, const Instance& in, const geometry::ClusterMesh* m) {
        const geometry::Sphere& bounds = m->bounds;
        const double radius = stand_in_radius_of(*m, in.scale);
        if (in.always_mesh || in.moves || !(radius <= far_radius) || skinned(in.mesh)) {
            return false;
        }
        // (Glass is not in the voxel world: nothing would show in its place.)
        if (in.material < frame.materials.size() && frame.materials[in.material].glass) {
            return false;
        }
        const Vec3 c = rotate(in.rotation, Vec3{bounds.center.x * in.scale.x, bounds.center.y * in.scale.y,
                                                bounds.center.z * in.scale.z});
        const DVec3 center = in.position + DVec3{c.x, c.y, c.z};
        if (!(length(center - frame.view.position) - radius > far_distance)) {
            return false;
        }
        return m_voxels->holds(index, holds_seen);
    };
    m_far_field = far_field;
    m_far_culled = 0;
    m_valid.clear();
    // Instances past k_max_instances are not stored on the GPU: never drawn.
    const u32 instance_count = static_cast<u32>(std::min<usize>(frame.instances.size(), k_max_instances));
    if (instance_count < frame.instances.size() && !m_instances_logged) {
        m_instances_logged = true;
        log_error("render", "more than " + std::to_string(k_max_instances) +
                                " instances in one frame; the rest are not drawn");
    }
    m_drawn_cells.clear();
    m_valid_alone.clear();
    m_cells_whole = m_cells_past = m_cells_held = m_cells_split = m_cells_looked = m_cells_renewed = 0;
    const auto one = [&](u32 i) {
        const Instance& in = frame.instances[i];
        const geometry::ClusterMesh* m = mesh(in.mesh);
        if (m == nullptr || !m_streamer->ready(in.mesh) || !m_streamer->tables_current()) {
            return;
        }
        // A skinned mesh whose shown groups were not all posed (out of
        // transient memory): some would draw at bind or an old pose.
        if (const Skin* skin = m_meshes[in.mesh].skin.get();
            skin != nullptr && skin->posed_shown != m_streamer->shown_version(in.mesh)) {
            return;
        }
        if (far_field && left_to_voxels(i, in, m)) {
            ++m_far_culled;
            return;
        }
        m_valid.push_back(i);
        m_valid_alone.push_back(i);
    };
    // By cell where the cells cover the instances end to end: a cell whose meshes are all ready (and none
    // skinned) and that lies wholly within the far field's distance is drawn whole, its instances not
    // looked at one by one (what they would each have said, from its look: their spheres' box).
    bool by_cell = !frame.cells.empty() && instance_count == frame.instances.size();
    {
        usize next = 0;
        for (const CellRange& c : frame.cells) {
            by_cell = by_cell && c.first == next;
            next += c.count;
        }
        by_cell = by_cell && next == frame.instances.size();
    }
    // A cell drawn whole: all but its holes, as one drawn cell.
    const auto whole_cell = [&](const CellRange& c, const CellLook& look) {
        const u32 at = static_cast<u32>(m_valid.size());
        usize hole = 0;
        for (u32 r = 0; r < c.count; ++r) {
            if (hole < look.holes.size() && look.holes[hole] == r) {
                ++hole; // (no mesh: never drawn)
            } else {
                m_valid.push_back(c.first + r);
            }
        }
        if (m_valid.size() > at) m_drawn_cells.push_back({at, static_cast<u32>(m_valid.size()) - at, &look});
    };
    // A cell wholly past the far field's distance: the voxel world's where it holds them as they are now,
    // asked once about the cell, else one by one; its always meshes drawn either way. Those drawn are one
    // drawn cell with the cell's look. True: held whole.
    const auto past_cell = [&](const CellRange& c, const CellLook& look) {
        const u32 at = static_cast<u32>(m_valid.size());
        const bool all = m_voxels->holds_all(c.first, c.count, look.holes, look.kept, holds_seen);
        // Else by square (CellLook::squares), each asked once: one with a brick under it still building or a
        // tree in it changed is drawn as meshes till the voxel world has it all, the rest are the voxel world's.
        constexpr u32 squares = CellLook::k_squares * CellLook::k_squares;
        std::array<bool, squares> held{};
        if (!all) {
            for (std::vector<u32>& list : m_square_lists) list.clear();
            usize hole = 0, kept = 0;
            for (u32 r = 0; r < c.count; ++r) {
                if (hole < look.holes.size() && look.holes[hole] == r) {
                    ++hole;
                } else if (kept < look.kept.size() && look.kept[kept] == r) {
                    ++kept;
                } else {
                    m_square_lists[look.square[r]].push_back(c.first + r);
                }
            }
            for (u32 k = 0; k < squares; ++k) {
                held[k] = !m_square_lists[k].empty() && m_voxels->holds_these(m_square_lists[k], holds_seen);
            }
        }
        usize hole = 0, kept = 0;
        for (u32 r = 0; r < c.count; ++r) {
            const u32 i = c.first + r;
            if (hole < look.holes.size() && look.holes[hole] == r) {
                ++hole;
            } else if (kept < look.kept.size() && look.kept[kept] == r) {
                ++kept;
                m_valid.push_back(i);
            } else if (all || held[look.square[r]]) {
                ++m_far_culled;
            } else {
                m_valid.push_back(i);
            }
        }
        if (m_valid.size() > at) m_drawn_cells.push_back({at, static_cast<u32>(m_valid.size()) - at, &look});
        return all;
    };
    if (by_cell) {
        const bool tables = m_streamer->tables_current();
        // Last frame's looks moved to their cells' places now (by version: a cell's version is its own,
        // never another's); the rest worked out afresh. (Put in place only here, so the runs' looks stay
        // where they are for the frame.)
        // (Most frames every cell is where it was: nothing moved.)
        // (A cell changed in part from the version last looked at keeps that look too: CellRange::prev_version.)
        const auto look_of = [](const CellLook& look, const CellRange& c) {
            return look.version == c.version || (c.prev_version != 0 && look.version == c.prev_version);
        };
        bool in_place = m_cell_looks.size() == frame.cells.size();
        for (usize ci = 0; in_place && ci < frame.cells.size(); ++ci) {
            in_place = look_of(m_cell_looks[ci], frame.cells[ci]);
        }
        if (!in_place) {
            m_look_at.clear();
            for (u32 j = 0; j < m_cell_looks.size(); ++j) {
                if (m_cell_looks[j].version != 0) m_look_at.emplace(m_cell_looks[j].version, j);
            }
            m_next_looks.resize(frame.cells.size());
            for (usize ci = 0; ci < frame.cells.size(); ++ci) {
                auto was = m_look_at.find(frame.cells[ci].version);
                if (was == m_look_at.end() && frame.cells[ci].prev_version != 0) {
                    was = m_look_at.find(frame.cells[ci].prev_version);
                }
                if (was != m_look_at.end()) {
                    std::swap(m_next_looks[ci], m_cell_looks[was->second]);
                    m_cell_looks[was->second].version = 0; // (taken)
                    m_look_at.erase(was);
                } else {
                    m_next_looks[ci].version = 0;
                }
            }
            std::swap(m_cell_looks, m_next_looks);
        }
        // (A sliver of margin each way: a cell within rounding of the distance is looked at one by one,
        // as the one-by-one test would have it.)
        const double within = far_distance * (1.0 - 1e-9), past_from = far_distance * (1.0 + 1e-9) + 1e-9;
        for (usize ci = 0; ci < frame.cells.size(); ++ci) {
            const CellRange& c = frame.cells[ci];
            const CellLook* look = tables ? cell_look(frame, c, m_cell_looks[ci]) : nullptr;
            // (A cell of always meshes only has no box: drawn whole wherever it is, never the voxel world's.)
            const bool boxed = look != nullptr && look->lo.x <= look->hi.x;
            // Its meshes all ready to draw, none skinned: what each instance would have been asked.
            bool ready = look != nullptr;
            for (u32 k = 0; ready && k < look->mesh_count; ++k) {
                const MeshId id = look->meshes[k];
                ready = m_streamer->ready(id) && m_meshes[id].skin == nullptr;
            }
            const bool whole =
                ready && (!far_field || !boxed || farthest2(look->lo, look->hi, frame.view.position) <= within * within);
            // Of meshes the voxel world may stand in for (each is the voxel world's past the distance if it
            // holds it as it is now).
            bool may_go = ready && far_field && boxed && look->mesh_count > 0 && !look->kept_as_mesh &&
                          look->most_radius <= far_radius;
            for (u32 k = 0; may_go && k < look->material_count; ++k) {
                may_go = !(look->materials[k] < frame.materials.size() && frame.materials[look->materials[k]].glass);
            }
            const bool past = !whole && may_go && nearest2(look->lo, look->hi, frame.view.position) > past_from * past_from;
            if (!(!whole && may_go && !past) && !m_cell_looks[ci].places.empty()) {
                m_cell_looks[ci].places = {}; // (no longer across the distance)
            }
            if (past) {
                ++m_cells_past;
                if (past_cell(c, *look)) ++m_cells_held;
            } else if (whole) {
                ++m_cells_whole;
                whole_cell(c, *look);
            } else if (may_go) {
                // Across the distance: by square (CellLook::squares), only those across it one by one.
                ++m_cells_split;
                constexpr u32 squares = CellLook::k_squares * CellLook::k_squares;
                std::array<u8, squares> state{}; // 0 across, 1 within, 2 past
                for (u32 k = 0; k < squares; ++k) {
                    m_square_lists[k].clear();
                    const CellLook::Square& q = look->squares[k];
                    if (!(q.lo.x <= q.hi.x)) continue; // (none in it)
                    if (farthest2(q.lo, q.hi, frame.view.position) <= within * within) {
                        state[k] = 1;
                    } else if (nearest2(q.lo, q.hi, frame.view.position) > past_from * past_from) {
                        state[k] = 2;
                    }
                }
                // Each instance: 0 a hole, 1 drawn (a kept one, or within the distance), 2 past it (the voxel
                // world's where it holds their square). Those of a square across the distance are measured one by one, but
                // asked of the voxel world with the rest of their square, once (a square not held: drawn as meshes).
                split_places(frame, c, m_cell_looks[ci]);
                m_split_marks.assign(c.count, 1);
                for (const u32 h : look->holes) m_split_marks[h] = 0;
                usize kept = 0;
                for (u32 r = 0; r < c.count; ++r) {
                    if (m_split_marks[r] == 0) continue;
                    if (kept < look->kept.size() && look->kept[kept] == r) {
                        ++kept;
                        continue;
                    }
                    const u32 k = look->square[r];
                    bool gone = state[k] == 2;
                    if (state[k] == 0) {
                        // (As left_to_voxels measures it; the cell's look says the rest: small enough, still,
                        // no glass, no always mesh but those kept apart.)
                        // (Its sphere as cell_look worked it out, the same way.)
                        const CellLook::Place& p = look->places[r];
                        gone = length(p.centre - frame.view.position) - p.radius > far_distance;
                    }
                    if (gone) {
                        m_split_marks[r] = 2;
                        m_square_lists[k].push_back(c.first + r);
                    }
                }
                std::array<bool, squares> held{};
                CellLook& mine = m_cell_looks[ci]; // (`look`, to keep what its squares' copies come to)
                for (u32 k = 0; k < squares; ++k) {
                    if (m_square_lists[k].empty()) continue;
                    if (state[k] != 2) {
                        held[k] = m_voxels->holds_these(m_square_lists[k], holds_seen);
                        continue;
                    }
                    // Wholly past: the same instances as last frame (all the square's), so the box round
                    // their copies stands while the copies do.
                    CellLook::Square& q = mine.squares[k];
                    const u64 stamp = m_voxels->copies_stamp();
                    if (q.stand_ins_stamp != stamp) {
                        q.stand_ins = m_voxels->stand_ins_box(m_square_lists[k], q.stand_ins_lo, q.stand_ins_hi);
                        q.stand_ins_stamp = stamp;
                    }
                    held[k] = q.stand_ins &&
                              m_voxels->holds_these_in(m_square_lists[k], q.stand_ins_lo, q.stand_ins_hi, holds_seen);
                }
                // (Those drawn are one drawn cell with the cell's look: what it says of the cell holds for any
                // of its instances.)
                const u32 at = static_cast<u32>(m_valid.size());
                for (u32 r = 0; r < c.count; ++r) {
                    const u32 i = c.first + r;
                    const u8 how = m_split_marks[r];
                    if (how == 0) continue; // (no mesh: never drawn)
                    if (how == 2 && held[look->square[r]]) {
                        ++m_far_culled;
                    } else {
                        m_valid.push_back(i);
                    }
                }
                if (m_valid.size() > at) m_drawn_cells.push_back({at, static_cast<u32>(m_valid.size()) - at, look});
            } else {
                for (u32 i = c.first; i < c.first + c.count; ++i) one(i);
            }
        }
    } else {
        for (u32 i = 0; i < instance_count; ++i) one(i);
    }
    // GPU foliage (the lit main view, with GPU culling, over ground given): its kinds whose meshes are
    // ready, and room for what it grows after the scene's instances.
    m_foliage_kinds.clear();
    if (gpu && lit_view && settings.foliage && m_desc.foliage_instances > 0 && m_foliage_heights->tiles() > 0) {
        for (const FoliageKind& f : frame.foliage.first(std::min<usize>(frame.foliage.size(), k_max_foliage_kinds))) {
            const bool sane = std::isfinite(f.spacing) && std::isfinite(f.reach) && f.reach > 0.0f &&
                              std::isfinite(f.scale_min) && std::isfinite(f.scale_max) && f.scale_max > 0.0f;
            if (sane && mesh(f.mesh) != nullptr && !skinned(f.mesh) && m_streamer->ready(f.mesh)) {
                m_foliage_kinds.push_back(f);
            }
        }
    }
    m_foliage_grown = m_foliage_kinds.empty() ? 0u : m_desc.foliage_instances;
    // Its room made as soon as the frame has foliage, not when the first kind's mesh streams in: the
    // buffers sized for it (store, cull queues) are made then, while the scene comes in, not in play.
    const u32 foliage_room = gpu && lit_view && settings.foliage && (!frame.foliage.empty() || frame.foliage_coming) ? m_desc.foliage_instances : 0u;
    const u32 foliage_kept = std::max(m_foliage_grown, foliage_room);
    // Assemblies: room for the parts of plants drawn near, after the scene's instances and before
    // the foliage's.
    m_assembly_items.clear();
    m_assembly_room = 0;
    // (Off: none near, and the shadows of those that were back to their far meshes.)
    pick_assemblies(frame, height, gpu && lit_view && settings.assemblies && !m_assemblies.empty() && m_assembly_emit.valid());
    if (m_assemblies.empty()) m_assembly_kept = 0;
    if (gpu && !ensure_cull_buffers(m_cull, static_cast<u32>(m_valid.size()) + m_assembly_room + foliage_kept)) {
        m_valid.clear(); // out of memory: draw nothing
        m_drawn_cells.clear();
        m_valid_alone.clear();
    }
    mark(CpuSection::instances);
    // Sun shadows: the lit view, with GPU culling (pages are drawn with it).
    plan_shadows(frame, settings.shadows && gpu && lit_view &&
                            ensure_shadow_buffers(static_cast<u32>(m_valid.size()) + m_assembly_room)); // (the scene's: SceneInstancesOnly)
    track_skin_shadows(frame);
    mark(CpuSection::shadow_plan);

    // The instances, kept on the GPU by cell (before the frame constants:
    // the store may grow, which moves its not-drawn bits).
    const u32 material_count = static_cast<u32>(std::min<usize>(frame.materials.size(), k_max_materials));
    bool stored = false;
    if (!m_valid.empty() || foliage_kept > 0) {
        stored = m_store->update(cmd, frame.instances.first(instance_count),
                                 instance_count == frame.instances.size() ? frame.cells
                                                                          : std::span<const CellRange>{},
                                 material_count, frame.view.position, m_valid, m_assembly_room + foliage_kept);
        if (!stored) {
            m_foliage_grown = 0;
            m_assembly_room = 0;
            m_valid.clear(); // out of memory: draw nothing
            m_drawn_cells.clear();
            m_valid_alone.clear();
        }
    }
    if (m_assembly_room == 0) m_assembly_items.clear(); // (the store refused: none)
    mark(CpuSection::store);

    // Frame constants.
    const Lighting& light = frame.lighting;
    const float aspect = m_aspect;
    const float fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
    const float near_plane = std::max(frame.view.near_plane, 1e-4f);
    const float focal = 1.0f / std::tan(fov * 0.5f);
    const Mat4 view_proj = view_projection(frame.view, aspect);
    const Mat4 view = view_from_orientation(frame.view.orientation);
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(view_proj);
    // Each instance of a material `wanted` to `each`, until it says stop (a cell drawn whole with none is passed over).
    const auto each_wanted = [&](auto&& wanted, auto&& each) {
        if (std::none_of(frame.materials.begin(), frame.materials.end(), wanted)) return;
        bool going = true;
        const auto is = [&](u32 material) { return material < frame.materials.size() && wanted(frame.materials[material]); };
        const auto pass_on = [&](u32 i) {
            if (going && is(frame.instances[i].material) && mesh(frame.instances[i].mesh) != nullptr) going = each(frame.instances[i]);
        };
        each_valid(
            [&](const DrawnCell& c) {
                bool any = false;
                std::array<bool, CellLook::k_kept> kept{}; // by the look's materials
                for (u32 g = 0; g < c.look->material_count; ++g) {
                    kept[g] = is(c.look->materials[g]);
                    any = any || kept[g];
                }
                for (u32 at = c.at; any && going && at < c.at + c.drawn; ++at) {
                    const u32 i = m_valid[at];
                    if (kept[c.look->material_of[i - c.look->first]]) pass_on(i);
                }
            },
            pass_on);
    };
    const auto seen_sphere = [&](const Instance& in, const geometry::Sphere& b) {
        const Vec3 c = to_camera_relative(in.position, frame.view.position) +
                       rotate(in.rotation, Vec3{b.center.x * in.scale.x, b.center.y * in.scale.y, b.center.z * in.scale.z});
        return geometry::Sphere{c, b.radius * std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)})};
    };
    // Glass's passes only with an instance of glass whose bounds are in the view.
    m_glass_in_view = false;
    if (frame.settings.glass && frame.settings.debug_view == DebugView::lit) {
        each_wanted([](const Material& m) { return m.glass; },
                    [&](const Instance& in) {
                        const Skin* skin = m_meshes[in.mesh].skin.get();
                        const geometry::Sphere s = seen_sphere(in, skin != nullptr ? skin->bounds : mesh(in.mesh)->bounds);
                        m_glass_in_view = geometry::sphere_in_frustum(frustum, s.center, s.radius);
                        return !m_glass_in_view;
                    });
    }
    // Where on the screen people are (skin, eyes, hair cards): the squares ps_people shades. One
    // outside them is shaded as a plain thing, so all that may move a pixel of theirs past their bounds counts: skin's
    // relief (0.75 of them and its map's depth), wind in what has no pose, far things' growing in pixels; and with a
    // pose both the one set and the one drawn.
    const auto people = [&](const Material& m) {
        return m.skin_look < frame.skin_looks.size() || m.eye_look < frame.eye_looks.size() || m.hair_card_look < frame.hair_card_looks.size();
    };
    ScreenCells people_cells(m_width, m_height);
    const float grown = 1.0f + 2.0f * (frame.settings.grow_pixels > 0.0f ? std::min(frame.settings.grow_pixels, 2.0f) : 0.0f);
    const auto show = [&](const geometry::Sphere& s, float further) {
        constexpr float k_wider = 1.8f;
        const float radius = s.radius * k_wider + further;
        if (geometry::sphere_in_frustum(frustum, s.center, radius)) {
            const Vec4 at = view * Vec4{s.center.x, s.center.y, s.center.z, 1.0f};
            ScreenBox box;
            box.add({at.x, at.y, at.z}, radius, focal / aspect, focal, near_plane);
            people_cells.mark(box, grown);
        }
    };
    each_wanted(people, [&](const Instance& in) {
        const u32 look = frame.materials[in.material].skin_look;
        const float depth = look < frame.skin_looks.size() ? std::fabs(frame.skin_looks[look].displacement_depth) : 0.0f;
        float further = depth < 1.0f ? depth * std::max({std::fabs(in.scale.x), std::fabs(in.scale.y), std::fabs(in.scale.z)}) : 0.0f;
        if (const Skin* skin = m_meshes[in.mesh].skin.get(); skin != nullptr) {
            show(seen_sphere(in, skin->bounds), further);
            show(seen_sphere(in, skin->posed_bounds), further);
        } else {
            further += wind_reach(frame, in, m_meshes[in.mesh].top);
            show(seen_sphere(in, mesh(in.mesh)->bounds), further);
        }
        return !people_cells.all();
    });
    // (Plants the GPU grows are never looked at here: one of such a material, and it is the whole screen.)
    for (const FoliageKind& f : m_foliage_kinds) {
        if (f.material < frame.materials.size() && people(frame.materials[f.material])) people_cells.mark_all();
    }
    people_cells.rects(true, m_people_rects);
    people_cells.rects(false, m_plain_rects);
    gpu::FrameConstants k{};
    std::memcpy(k.view_proj, view_proj.m, sizeof(k.view_proj));
    float view_rows[12];
    for (int r = 0; r < 3; ++r) {
        for (int col = 0; col < 3; ++col) {
            view_rows[r * 4 + col] = view.at(r, col);
        }
        view_rows[r * 4 + 3] = 0.0f;
    }
    std::memcpy(k.view_rows, view_rows, sizeof(view_rows));
    std::memcpy(k.prev_view_rows, m_hzb_view_rows, sizeof(view_rows));
    for (u32 p = 0; p < 5; ++p) {
        const Vec4& plane = frustum.planes[p];
        k.planes[p * 4 + 0] = plane.x;
        k.planes[p * 4 + 1] = plane.y;
        k.planes[p * 4 + 2] = plane.z;
        k.planes[p * 4 + 3] = plane.w;
    }
    const bool occlusion = gpu && settings.occlusion_culling;
    // Last frame's HZB is usable if it saw this projection at this size.
    const bool hzb_usable = occlusion && m_hzb_valid && m_hzb_p00 == focal / aspect &&
                            m_hzb_p11 == focal && m_hzb_near == near_plane;
    set4(k.camera_delta, to_camera_relative(frame.view.position, m_hzb_camera), hzb_usable ? 1.0f : 0.0f);
    const float tan_y = std::tan(fov * 0.5f);
    set4(k.ray_x, rotate(frame.view.orientation, {1, 0, 0}) * (tan_y * aspect), 0.0f);
    set4(k.ray_y, rotate(frame.view.orientation, {0, 1, 0}) * tan_y, 0.0f);
    set4(k.ray_z, rotate(frame.view.orientation, {0, 0, -1}), 0.0f);
    set4(k.sun_direction, normalize_or_zero(light.sun_direction), 0.0f);
    set4(k.sun_light, light.sun_light, 0.0f);
    // w: night vision (common.slang night_seen): how much of the sun's (the
    // moon's) and the sky's light on surfaces goes a cool grey: by the
    // night_vision setting and how dim the light from above is (full
    // moonlight's 0.06 against a low sun's 0.4 and more), so day shade and
    // interiors are never touched and lamps keep their colour at any time.
    set4(k.sky_light, light.sky_light, lit_view ? night_vision_amount(settings, light) : 0.0f);
    set4(k.ground_light, light.ground_light, 0.0f);
    // The physical sky's ambient light: from the table a frame before
    // filled (global illumination lights voxels before this frame's sky;
    // shading, after, reads this frame's), else the flat colours.
    const bool sky_ambient = frame.sky.on && settings.physical_sky && lit_view && m_sky_ambient_made &&
                             m_sky_ambient.valid() && !m_sky_failed;
    k.sky_ambient = sky_ambient ? m_device.read_descriptor(m_sky_ambient) : 0u;
    k.sky_flags = sky_ambient ? 1u : 0u;
    k.tone_mapper = static_cast<u32>(settings.tone_mapper) < k_tone_mapper_count ? static_cast<u32>(settings.tone_mapper) : 0u;
    // (Kept in range, NaN to the default: a bad value never blacks the image out.)
    const auto in_range = [](float v, float lo, float hi, float fallback) {
        return v >= lo && v <= hi ? v : (v < lo ? lo : (v > hi ? hi : fallback));
    };
    k.tone[0] = in_range(settings.tone_white, 0.5f, 64.0f, 6.0f);
    k.tone[1] = in_range(settings.tone_contrast, 0.5f, 2.0f, 1.0f);
    k.tone[2] = in_range(settings.tone_saturation, 0.0f, 2.0f, 1.0f);
    k.tone[3] = in_range(settings.tone_toe, 0.0f, 1.0f, RenderSettings{}.tone_toe);
    // The screen: an HDR10 target's paper white and how far over it the peak is.
    k.display[0] = m_hdr ? 1.0f : 0.0f;
    k.display[1] = m_display.paper;
    k.display[2] = m_display.peak / m_display.paper;
    k.season[0] = finite_in(frame.season_turned, 0.0f, 1.0f, 0.0f);
    k.season[1] = finite_in(frame.season_withered, 0.0f, 1.0f, 0.0f);
    const auto season_place = [](double v) {
        const double m = std::fmod(v, 4096.0);
        return std::isfinite(m) ? static_cast<float>(m < 0.0 ? m + 4096.0 : m) : 0.0f;
    };
    k.season[2] = season_place(frame.view.position.x);
    k.season[3] = season_place(frame.view.position.z);
    k.bare[0] = fallen_of(frame);
    // Snow on what light bounces off (voxel_gi.slang's snowed_at), only where the ground is drawn snowed on and
    // the cover map says what is open. The voxels' light goes by the map as last drawn; what is shaded after the
    // sky by this frame's, which draws it again (below, after draw_sky).
    const auto snow_by_map = [&] {
        const CoverSquare& held = m_cover_square[0];
        if (!settings.wet_surfaces || !settings.weather_cover || !frame.sky.on || !held.drawn || !m_cover.valid()) return false;
        // (The open ground's mean share of it: sky_common.slang's snow_lies, its unevenness spread out.)
        const float t = std::clamp((finite_in(frame.sky.snow_cover, 0.0f, 1.0f, 0.0f) - 0.08f) / 0.62f, 0.0f, 1.0f);
        k.snow[0] = t * t * (3.0f - 2.0f * t);
        k.snow[1] = std::bit_cast<float>(m_device.read_descriptor(m_cover));
        k.snow[2] = static_cast<float>(held.y - frame.view.position.y);
        k.snow_corner[0] = static_cast<float>(held.x - frame.view.position.x);
        k.snow_corner[1] = static_cast<float>(held.z - frame.view.position.z);
        return k.snow[0] > 0.0f;
    };
    snow_by_map();
    k.exposure = update_exposure(frame, lit_view);
    k.ground_light[3] = flash_seen(light.flash, k.exposure); // (common.slang ambient_light2)
    k.debug_view = static_cast<u32>(settings.debug_view);
    k.threshold = lod_error_of(settings) * m_super_scale; // (in the frame's pixels)
    k.pixels_per_unit = 0.5f * focal * static_cast<float>(height);
    k.grow[1] = grow_of(settings) / k.pixels_per_unit; // (a pixel d metres off is d / pixels_per_unit metres)
    k.grow[2] = m_shown_scale; // (what goes by pixels on screen: by the screen's, not the frame's)
    k.grow[3] = laid_pixels(settings, m_super_scale) / k.pixels_per_unit;
    k.near_plane = near_plane;
    k.width = static_cast<float>(width);
    k.height = static_cast<float>(height);
    k.p00 = focal / aspect;
    k.p11 = focal;
    k.hzb_width = m_hzb_width;
    k.hzb_height = m_hzb_height;
    k.hzb_mips = m_hzb_mips;
    // Culling walks every instance, skipping those not drawn (InstanceStore).
    k.instance_count = stored ? instance_count + m_assembly_room + m_foliage_grown : 0; // (the GPU's own after the scene's)
    k.skip_offset = m_store->skip_offset();
    k.occlusion = occlusion ? 1u : 0u;
    k.pool = m_device.read_descriptor(m_streamer->pool());
    k.frame_number = frame_number;
    // Wind: what each material does in it, and the wind itself.
    const usize material_limit = std::min<usize>(frame.materials.size(), k_max_materials);
    m_gpu_wind.clear();
    bool any_sway = false;
    for (usize i = 0; i < material_limit; ++i) {
        m_gpu_wind.push_back(wind_of(frame.materials[i]));
        any_sway = any_sway || m_gpu_wind.back().sway > 0.0f || m_gpu_wind.back().flutter > 0.0f;
    }
    m_gpu_wind.push_back(gpu::MaterialWind{});
    // Nothing that sways: the shaders skip the wind altogether.
    const rhi::TransientMemory wind_table = any_sway ? cmd.upload(bytes_of(m_gpu_wind)) : rhi::TransientMemory{};
    const WindState& wind = frame.wind;
    const bool blowing = any_sway && wind_table.data != nullptr && settings.wind_distance > 0.0f && std::isfinite(settings.wind_distance) &&
                         std::isfinite(wind.velocity.x) && std::isfinite(wind.velocity.z) &&
                         length(Vec3{wind.velocity.x, 0.0f, wind.velocity.z}) > 1e-4f;
    const float gustiness = std::isfinite(wind.gustiness) ? std::clamp(wind.gustiness, 0.0f, 1.0f) : 0.0f;
    set4(k.wind, blowing ? Vec3{wind.velocity.x, 0.0f, wind.velocity.z} : Vec3{}, gustiness);
    const auto clock = [](float v) { return std::isfinite(v) ? v : 0.0f; };
    k.wind_clock[0] = clock(wind.gust_x);
    k.wind_clock[1] = clock(wind.gust_z);
    k.wind_clock[2] = clock(wind.sway_clock);
    k.wind_clock[3] = clock(wind.flutter_clock);
    const auto modulo = [](double v) { return static_cast<float>(v - k_gust_tile * std::floor(v / k_gust_tile)); };
    k.wind_camera[0] = modulo(frame.view.position.x);
    k.wind_camera[1] = modulo(frame.view.position.y);
    k.wind_camera[2] = modulo(frame.view.position.z);
    k.wind_camera[3] = blowing ? std::min(settings.wind_distance, 100000.0f) : 0.0f;
    k.wind_table = wind_table.descriptor;
    k.wind_table_offset = wind_table.offset;
    k.wind_table_count = static_cast<u32>(material_limit);
    k.sea_level = gpu::k_no_sea;
    for (const SeaSurface& sea : settings.water ? frame.seas : std::span<const SeaSurface>{}) {
        const double level = sea.level - frame.view.position.y;
        if (std::isfinite(level) && std::fabs(level) < 1.0e6) {
            k.sea_level = std::max(k.sea_level, static_cast<float>(level));
        }
    }

    FrameData data;
    data.frame = cmd.upload(bytes_of_one(k));
    data.instance_count = k.instance_count;
    data.scene_instance_count = stored ? instance_count + m_assembly_room : 0; // (assemblies' parts with the scene's: shadows see them)
    if (stored) {
        data.instances.buffer = m_store->buffer();
        data.instances.descriptor = m_device.read_descriptor(m_store->buffer());
        data.instances.offset = 0;
    }
    data.occlusion = occlusion;
    data.use_mesh_shaders = settings.mesh_shaders && m_raster_mesh[0].valid();
    data.glass_back_walls = settings.glass && settings.glass_back_walls && settings.debug_view == DebugView::lit;

    // The material table, with the default appended (out-of-range indices).
    if (frame.materials.size() > material_limit && !m_materials_logged) {
        m_materials_logged = true;
        log_error("render", "more than " + std::to_string(k_max_materials) +
                                " materials in one frame; instances using the rest draw the default");
    }
    m_gpu_materials.clear();
    const auto texture_descriptor = [this](TextureId id, bool srgb) {
            const TextureSlot* slot = texture_slot(id);
            if (slot == nullptr) return rhi::k_no_descriptor;
            if (slot->srgb != srgb) {
                if (!m_texture_kind_logged) {
                    m_texture_kind_logged = true;
                    log_error("render", srgb ? "a linear texture used as base colour: left out"
                                             : "an sRGB texture used as a normal, roughness or occlusion map: left out");
                }
                return rhi::k_no_descriptor;
            }
            return slot->descriptor;
        };
    // Textured materials: the first are asked by the GPU what detail they
    // need; the rest are taken to need their textures' finest levels.
    m_feedback_now.clear();
    m_feedback_count = 0;
    for (usize i = 0; i < material_limit; ++i) {
        const Material& m = frame.materials[i];
        m_gpu_materials.push_back(to_gpu(m, texture_descriptor, frame.skin_looks.size(), frame.eye_looks.size(),
                                         frame.hair_card_looks.size(),
                                         frame.settings.glass && frame.settings.debug_view == DebugView::lit));
        const std::array<TextureId, 4> ids{m.base_color_texture, m.normal_texture, m.roughness_metal_texture,
                                           m.occlusion_texture};
        // Skin's detail normals, tiled: finer by the tiling's levels.
        TextureId detail = k_no_texture;
        u32 detail_levels = 0;
        TextureId displacement = k_no_texture; // skin relief's, over the mesh's own uvs
        TextureId through = k_no_texture;      // skin's transmission map, over them too
        TextureId masks = k_no_texture;        // and its masks
        if ((m_gpu_materials.back().flags & gpu::k_material_skin) != 0u) {
            const gpu::SkinLook g = to_gpu(frame.skin_looks[m.skin_look], rhi::k_no_descriptor);
            // (Only one it can sample: a linear texture.)
            if (texture_descriptor(frame.skin_looks[m.skin_look].detail_normal, false) != rhi::k_no_descriptor) {
                detail = frame.skin_looks[m.skin_look].detail_normal;
            }
            detail_levels = static_cast<u32>(std::ceil(std::log2(g.detail_tiling)));
            if (frame.settings.skin_relief && g.relief_levels > 0 &&
                texture_descriptor(frame.skin_looks[m.skin_look].displacement, false) != rhi::k_no_descriptor) {
                displacement = frame.skin_looks[m.skin_look].displacement;
            }
            if (g.transmission > 0.0f &&
                texture_descriptor(frame.skin_looks[m.skin_look].transmission_map, false) != rhi::k_no_descriptor) {
                through = frame.skin_looks[m.skin_look].transmission_map;
            }
            masks = frame.skin_looks[m.skin_look].masks;
        }
        // Hair cards' own maps (Character Creator's flow, root and ID maps): over the same uvs
        // as the base colour, so wanted as sharp as it.
        std::array<TextureId, 4> hair{k_no_texture, k_no_texture, k_no_texture, k_no_texture};
        if ((m_gpu_materials.back().flags & gpu::k_material_hair_cards) != 0u) {
            const HairCardLook& look = frame.hair_card_looks[m.hair_card_look];
            hair = {look.flow_map, look.root_map, look.id_map, look.shine_mask};
        } else {
            // (Else the glow and light-through maps there: over the same uvs, as sharp as the colour.)
            hair = {m.emissive_texture, m.through_tinted ? m.through_texture : k_no_texture, k_no_texture, k_no_texture};
        }
        // (A transmission map's glow is soft, an ear's or a finger's breadth: never wanted
        // sharper than k_skin_through_sharpness, so not through the feedback either.)
        note_wanted(through, k_skin_through_sharpness);
        // (Its masks: where pores show and light spreads, broad areas: never wanted sharper either.)
        note_wanted(masks, k_skin_masks_sharpness);
        if (m.terrain || (detail == k_no_texture && displacement == k_no_texture &&
                          std::all_of(ids.begin(), ids.end(), [](TextureId id) { return id == k_no_texture; }) &&
                          std::all_of(hair.begin(), hair.end(), [](TextureId id) { return id == k_no_texture; }))) {
            continue; // (ground: the layers' textures are wanted below)
        }
        if (i < k_feedback_materials) {
            m_feedback_now.push_back({static_cast<u32>(i), ids, detail, detail_levels, displacement, hair});
            m_feedback_count = static_cast<u32>(i + 1);
        } else {
            for (const TextureId id : ids) note_wanted(id, k_sharpest);
            for (const TextureId id : hair) note_wanted(id, k_sharpest);
            note_wanted(detail, k_sharpest);
            note_wanted(displacement, k_sharpest);
        }
    }
    // GPU foliage's two-sided materials are blades: thin, packed, each a share of a pixel.
    // (Not skin, an eye, hair cards or glass: those keep their own shading.)
    for (const FoliageKind& f : m_foliage_kinds) {
        if (f.material >= m_gpu_materials.size()) continue;
        gpu::Material& m = m_gpu_materials[f.material];
        const u32 own_look = gpu::k_material_skin | gpu::k_material_eye | gpu::k_material_hair_cards | gpu::k_material_glass;
        if ((m.flags & gpu::k_material_two_sided) != 0u && (m.flags & own_look) == 0u) {
            m.flags |= gpu::k_material_blades;
            // (Its tufts turn as grass, those of a file that marks them as leaves, for their light, too.)
            if (frame.materials[f.material].season == SeasonTurn::automatic) {
                m.flags = (m.flags & ~gpu::k_material_season_leaves) | gpu::k_material_season_grass;
            }
        }
    }
    m_gpu_materials.push_back(to_gpu(Material{}, texture_descriptor, 0, 0, 0));
    // Grime: only uploaded when some material has any (its table is read by no shader otherwise).
    m_gpu_grime.clear();
    bool any_grime = false;
    data.grime_ground = false;
    data.grime_seam = false;
    data.grime_wear = false;
    data.grime_streaks = false;
    data.grime_left = false;
    for (usize i = 0; i < material_limit; ++i) {
        // (The ground creeping up it: in its flags, terrain.slang's pass reads no table for it.)
        if (const u32 seam = frame.settings.grime ? seam_bits(frame.materials[i], m_gpu_materials[i].flags) : 0u; seam != 0u) {
            m_gpu_materials[i].flags |= seam;
            data.grime_ground = true;
            data.grime_seam = true;
        }
        m_gpu_grime.push_back(grime_of(frame.materials[i], m_gpu_materials[i].flags));
        any_grime = any_grime || m_gpu_grime.back().copy_tone > 0.0f || m_gpu_grime.back().noise > 0.0f ||
                    m_gpu_grime.back().ground > 0.0f || m_gpu_grime.back().glass_wear != 0u || m_gpu_grime.back().wear != 0u;
        data.grime_ground = data.grime_ground || m_gpu_grime.back().ground > 0.0f || (m_gpu_grime.back().wear >> 8u) != 0u;
        data.grime_wear = data.grime_wear || m_gpu_grime.back().wear != 0u;
        data.grime_left = data.grime_left || (m_gpu_grime.back().wear >> 16u) != 0u;
        data.grime_streaks = data.grime_streaks || (m_gpu_grime.back().wear & 255u) != 0u || data.grime_left;
    }
    m_gpu_grime.push_back(gpu::MaterialGrime{});
    data.grime = any_grime ? cmd.upload(bytes_of(m_gpu_grime)) : rhi::TransientMemory{};
    // Glow maps and light-through tints: the same, uploaded only when some material has one.
    m_gpu_glow.clear();
    bool any_glow = false;
    for (usize i = 0; i < material_limit; ++i) {
        m_gpu_glow.push_back(glow_of(frame.materials[i], m_gpu_materials[i].flags, texture_descriptor));
        const gpu::MaterialGlow& g = m_gpu_glow.back();
        any_glow = any_glow || g.through_tinted != 0u || g.emissive_map != rhi::k_no_descriptor || g.emissive_dark != 0u;
    }
    m_gpu_glow.push_back(gpu::MaterialGlow{{0.0f, 0.0f, 0.0f}, 0u, rhi::k_no_descriptor, rhi::k_no_descriptor, 0u, 0u});
    data.glow = any_glow ? cmd.upload(bytes_of(m_gpu_glow)) : rhi::TransientMemory{};
    // Roads likewise: only uploaded when some material is one.
    m_gpu_roads.clear();
    bool any_road = false;
    for (usize i = 0; i < material_limit; ++i) {
        m_gpu_roads.push_back(road_of(frame.materials[i]));
        any_road = any_road || m_gpu_roads.back().repeat > 0.0f || m_gpu_roads.back().dry != 0.0f;
    }
    data.roads = any_road ? cmd.upload(bytes_of(m_gpu_roads)) : rhi::TransientMemory{};
    data.kinds = 0;
    data.no_shadow = false;
    data.skin = false;
    data.spread = false;
    bool eyes = false;
    bool hair_cards = false;
    for (const gpu::Material& m : m_gpu_materials) {
        data.kinds |= 1u << gpu::material_kind(m.flags);
        data.no_shadow = data.no_shadow || (m.flags & gpu::k_material_no_shadow) != 0u;
        eyes = eyes || (m.flags & gpu::k_material_eye) != 0u;
        hair_cards = hair_cards || (m.flags & gpu::k_material_hair_cards) != 0u;
        if ((m.flags & gpu::k_material_skin) == 0u) continue;
        data.skin = true;
        const u32 look = ((m.flags >> gpu::k_material_look_shift) & 255u) - 1u;
        data.spread = data.spread || to_gpu(frame.skin_looks[look], rhi::k_no_descriptor).strength > 0.0f;
    }
    // (Glass with none of it in the view: no pass of its own this frame.)
    data.table_glass = (data.kinds & (1u << gpu::k_material_kind_glass)) != 0u;
    if (!m_glass_in_view) data.kinds &= ~(1u << gpu::k_material_kind_glass);
    // Skin looks (only with skin to use them).
    data.skin_look_count = 0;
    bool relief_looks = false; // a look with relief
    if (data.skin) {
        const usize looks = std::min<usize>(frame.skin_looks.size(), k_max_skin_looks);
        // Faces' wrinkles after the looks, each once (only those a look names, with a whole grid).
        static_assert(gpu::k_skin_wrinkle_bytes == sizeof(gpu::SkinWrinkles) + k_wrinkle_grid * k_wrinkle_grid * 4);
        const usize faces = std::min<usize>(frame.skin_wrinkles.size(), k_max_skin_wrinkles);
        m_wrinkle_at.assign(faces, 0xFFFFFFFFu);
        u32 wrinkled = 0;
        for (usize i = 0; i < looks; ++i) {
            const u32 w = frame.skin_looks[i].wrinkles;
            if (w < faces && m_wrinkle_at[w] == 0xFFFFFFFFu &&
                frame.skin_wrinkles[w].weights.size() == usize{k_wrinkle_grid} * k_wrinkle_grid) {
                // (A face at rest, its grid all 0, is as one without: nothing sent, nothing read.)
                u32 any = 0;
                for (const u32 texel : frame.skin_wrinkles[w].weights) any |= texel;
                if ((any & 0xFFFFFFu) == 0u) {
                    m_wrinkle_at[w] = 0xFFFFFFFEu; // looked at: none
                    continue;
                }
                m_wrinkle_at[w] = static_cast<u32>(looks * sizeof(gpu::SkinLook)) + wrinkled++ * gpu::k_skin_wrinkle_bytes;
            }
        }
        // Glows after the wrinkles, each once (only those a look names that glow at all).
        const usize glows = std::min<usize>(frame.skin_glows.size(), k_max_skin_glows);
        m_glow_at.assign(glows, 0xFFFFFFFFu);
        const u32 glow_from = static_cast<u32>(looks * sizeof(gpu::SkinLook)) + wrinkled * gpu::k_skin_wrinkle_bytes;
        u32 glowing = 0;
        for (usize i = 0; i < looks; ++i) {
            const u32 g = frame.skin_looks[i].glow;
            if (g < glows && m_glow_at[g] == 0xFFFFFFFFu) {
                m_glow_at[g] = skin_glow_shows(frame.skin_glows[g]) ? glow_from + glowing++ * gpu::k_skin_glow_bytes
                                                                    : 0xFFFFFFFEu; // looked at: none
            }
        }
        data.skin_looks = cmd.allocate(glow_from + glowing * gpu::k_skin_glow_bytes);
        if (data.skin_looks.data == nullptr) {
            data.skin = false; // (out of memory: shaded as plain this frame)
            data.spread = false;
        } else {
            for (usize i = 0; i < looks; ++i) {
                const SkinLook& look = frame.skin_looks[i];
                gpu::SkinLook g = to_gpu(look, texture_descriptor(look.detail_normal, false),
                                         texture_descriptor(look.displacement, false),
                                         texture_descriptor(look.transmission_map, false), texture_descriptor(look.masks, false));
                relief_looks = relief_looks || g.relief_levels > 0;
                if (look.wrinkles < faces && m_wrinkle_at[look.wrinkles] < 0xFFFFFFFEu) g.wrinkles = m_wrinkle_at[look.wrinkles];
                if (look.glow < glows && m_glow_at[look.glow] < 0xFFFFFFFEu) g.glow = m_glow_at[look.glow];
                std::memcpy(data.skin_looks.data + i * sizeof(gpu::SkinLook), &g, sizeof(g));
            }
            for (usize w = 0; w < faces; ++w) {
                if (m_wrinkle_at[w] >= 0xFFFFFFFEu) continue;
                const SkinWrinkles& face = frame.skin_wrinkles[w];
                // Which sets show anywhere: only those are read, and wanted sharp.
                u32 any = 0;
                for (const u32 texel : face.weights) any |= texel;
                gpu::SkinWrinkles g{};
                for (u32 set = 0; set < k_wrinkle_sets; ++set) {
                    const bool shows = ((any >> (set * 8)) & 255u) != 0u;
                    g.normal[set] = shows ? texture_descriptor(face.normal[set], false) : rhi::k_no_descriptor;
                    g.roughness[set] = shows ? texture_descriptor(face.roughness[set], false) : rhi::k_no_descriptor;
                    g.base_color[set] = shows ? texture_descriptor(face.base_color[set], true) : rhi::k_no_descriptor;
                    if (shows) {
                        note_wanted(face.normal[set], k_sharpest);
                        note_wanted(face.roughness[set], k_sharpest);
                        note_wanted(face.base_color[set], k_sharpest);
                    }
                }
                std::memcpy(data.skin_looks.data + m_wrinkle_at[w], &g, sizeof(g));
                std::memcpy(data.skin_looks.data + m_wrinkle_at[w] + sizeof(g), face.weights.data(),
                            face.weights.size() * sizeof(u32));
            }
            for (usize i = 0; i < glows; ++i) {
                if (m_glow_at[i] >= 0xFFFFFFFEu) continue;
                const gpu::SkinGlow g = to_gpu(frame.skin_glows[i], frame.view.position);
                std::memcpy(data.skin_looks.data + m_glow_at[i], &g, sizeof(g));
            }
            data.skin_look_count = static_cast<u32>(looks);
        }
    }
    // Eye looks (only with eyes to use them; out of memory: their
    // materials shade as plain this frame, the count 0).
    data.eye_look_count = 0;
    if (eyes) {
        const usize looks = std::min<usize>(frame.eye_looks.size(), k_max_eye_looks);
        data.eye_looks = cmd.allocate(static_cast<u32>(looks * sizeof(gpu::EyeLook)));
        if (data.eye_looks.data != nullptr) {
            for (usize i = 0; i < looks; ++i) {
                const gpu::EyeLook g = to_gpu(frame.eye_looks[i]);
                std::memcpy(data.eye_looks.data + i * sizeof(gpu::EyeLook), &g, sizeof(g));
            }
            data.eye_look_count = static_cast<u32>(looks);
        }
    }
    // Hair card looks, the same way.
    data.hair_card_look_count = 0;
    if (hair_cards) {
        const usize looks = std::min<usize>(frame.hair_card_looks.size(), k_max_hair_card_looks);
        data.hair_card_looks = cmd.allocate(static_cast<u32>(looks * sizeof(gpu::HairCardLook)));
        if (data.hair_card_looks.data != nullptr) {
            for (usize i = 0; i < looks; ++i) {
                const HairCardLook& look = frame.hair_card_looks[i];
                const gpu::HairCardLook g =
                    to_gpu(look, texture_descriptor(look.flow_map, false), texture_descriptor(look.root_map, false),
                           texture_descriptor(look.id_map, false), texture_descriptor(look.shine_mask, false));
                std::memcpy(data.hair_card_looks.data + i * sizeof(gpu::HairCardLook), &g, sizeof(g));
            }
            data.hair_card_look_count = static_cast<u32>(looks);
        }
    }
    data.material_count = static_cast<u32>(material_limit);
    data.materials = cmd.upload(bytes_of(m_gpu_materials));
    // The ground's layers (their textures always wanted at their finest:
    // they have no feedback of their own yet).
    if (!frame.terrain_layers.empty()) {
        std::array<gpu::TerrainLayer, k_max_terrain_layers> layers{};
        const usize count = std::min<usize>(frame.terrain_layers.size(), k_max_terrain_layers);
        for (usize i = 0; i < count; ++i) {
            const TerrainLayer& l = frame.terrain_layers[i];
            layers[i] = to_gpu(l, frame.view.position, texture_descriptor);
            for (const TextureId id : {l.base_color_texture, l.normal_texture, l.roughness_metal_texture}) {
                if (id != k_no_texture) note_wanted(id, k_sharpest);
            }
            // (The height image only says whose stone wins over a patch's edge: 1024 a side tells
            // stones apart, as the relief's own mesh reads it, at a sixteenth of a 4096 image's memory.)
            if (l.height_texture != k_no_texture) note_wanted(l.height_texture, k_terrain_height_sharpness);
        }
        // (With room after them for gpu::TerrainSeam, filled in before their pass.)
        data.terrain_layers = cmd.allocate(static_cast<u32>(count * sizeof(gpu::TerrainLayer) + sizeof(gpu::TerrainSeam)));
        if (data.terrain_layers.data != nullptr) {
            std::memcpy(data.terrain_layers.data, layers.data(), count * sizeof(gpu::TerrainLayer));
            std::memset(data.terrain_layers.data + count * sizeof(gpu::TerrainLayer), 0, sizeof(gpu::TerrainSeam));
        }
        data.terrain_count = data.terrain_layers.data != nullptr ? static_cast<u32>(count) : 0u;
    }

    // Decals in view, binned into screen tiles (lit view only).
    if ((!frame.decals.empty() || !frame.decals_over.empty()) && settings.debug_view == DebugView::lit) {
        // An image decal's textures: asked for at the level its size on screen needs (a texel a
        // pixel), as no material's feedback covers them.
        const DecalTexture decal_texture = [this](TextureId id, bool srgb, float pixels) {
            const TextureSlot* slot = texture_slot(id);
            if (slot == nullptr || slot->srgb != srgb) return rhi::k_no_descriptor;
            note_wanted(id, static_cast<u32>(std::bit_width(static_cast<u32>(std::clamp(pixels, 1.0f, 65536.0f)))));
            return slot->descriptor;
        };
        bin_decals(frame.decals, frame.view.position, view_proj, frustum, width, height, *m_decal_bins, decal_texture,
                   m_bloom_first, frame.decals_over);
    } else {
        m_decal_bins->decals.clear();
        m_decal_bins->overflow = false;
    }
    if (!m_decal_bins->decals.empty()) {
        const DecalBins& bins = *m_decal_bins;
        const usize decal_bytes = bins.decals.size() * sizeof(gpu::Decal);
        const usize tile_bytes = bins.tiles.size() * 4;
        const usize total = decal_bytes + tile_bytes + std::max<usize>(bins.entries.size(), 1) * 4;
        data.decals = cmd.allocate(static_cast<u32>(total));
        if (data.decals.data != nullptr) {
            std::memcpy(data.decals.data, bins.decals.data(), decal_bytes);
            std::memcpy(data.decals.data + decal_bytes, bins.tiles.data(), tile_bytes);
            std::memcpy(data.decals.data + decal_bytes + tile_bytes, bins.entries.data(), bins.entries.size() * 4);
            data.decal_offset = data.decals.offset;
            data.tile_offset = data.decals.offset + static_cast<u32>(decal_bytes);
            data.entry_offset = data.tile_offset + static_cast<u32>(tile_bytes);
            data.tile_columns = bins.columns | (bins.halvings << 24); // (see decals.slang)
            data.tile_rows = bins.rows;
        }
    }
    if (m_decal_bins->overflow && !m_decals_logged) {
        m_decals_logged = true;
        log_warning("render", "too many decals on screen; some are not drawn");
    }

    // A mirror (planar reflections): the reflector to mirror this frame, if any (a lit view
    // with GPU culling and something to draw). Its targets and lists are made with the
    // setting on, mirrors or none (rule 9: not when the first one streams in).
    *m_mirror = MirrorView{};
    m_mirror_drawn = false;
    m_mirror_bins->lights.clear();
    m_mirror_bins->sources.clear();
    m_reflectors.clear();
    m_reflector_cover.clear();
    m_mirror_sea = false;
    const bool water_mirrors = settings.planar_reflections && settings.planar_water && settings.water;
    const auto metres = [](float d) { return std::isfinite(d) ? std::clamp(d, 0.0f, 10000.0f) : 0.0f; };
    usize own_reflectors = 0; // the frame's own (its glass joined), before the seas'
    if (!settings.planar_reflections && m_mirror_targets[0].width != 0) drop_mirror_targets(0);
    if (!water_mirrors && m_mirror_targets[1].width != 0) drop_mirror_targets(1); // (made again with the setting)
    // (A window gives back a few hundredths of the light: its image at half a mirror's size each way.)
    const bool glass_mirrors = settings.planar_reflections && settings.glass_reflections && settings.glass;
    if (!glass_mirrors && m_mirror_targets[2].width != 0) drop_mirror_targets(2);
    if (settings.planar_reflections && gpu && lit_view) {
        // (Both sets of targets before anything else is asked: neither waits for its first reflector.)
        const bool mirrors = ensure_mirror_targets(0, settings.planar_reflection_scale);
        const bool waters = water_mirrors &&
                            ensure_mirror_targets(1, std::isfinite(settings.planar_water_scale) ? settings.planar_water_scale : 0.5f);
        const bool glasses = glass_mirrors && mirrors &&
                             ensure_mirror_targets(2, 0.5f * (std::isfinite(settings.planar_reflection_scale) ? settings.planar_reflection_scale : 1.0f));
        const bool lists = (!m_valid.empty() || m_foliage_grown > 0) &&
                           ensure_cull_buffers(m_mirror_cull, static_cast<u32>(m_valid.size()) + m_assembly_room + m_foliage_grown);
        if (lists && (mirrors || waters)) {
            // What the water pass saw of the seas and of the other water a frame or two
            // ago: a water's rectangle says little of what shows of it (a sea's is
            // everywhere under the camera), so it counts for no more than was seen, and
            // gets no view while none is (inland, indoors, behind a hill).
            float seen[2] = {0.0f, 0.0f};
            water_seen(seen);
            m_reflectors.assign(frame.reflectors.begin(), frame.reflectors.end());
            // Glass panes' own (Reflector::glass): none with the setting off; the panes of one
            // face (a shop front's, a tower's side) as one reflector, so all of them show the image.
            join_glass(m_reflectors, frame.view,
                       glasses ? metres(settings.planar_reflection_distance) : 0.0f);
            own_reflectors = m_reflectors.size();
            for (const Reflector& r : m_reflectors) {
                m_reflector_cover.push_back(r.water ? seen[1] : 4.0f);
            }
            // The seas' surfaces: of each, the square round the camera in which something
            // within the view's reach can be mirrored (nothing further off is drawn).
            const float reach = mirror_reach(settings, true);
            for (const SeaSurface& sea : waters ? frame.seas : std::span<const SeaSurface>{}) {
                const double over_sea = frame.view.position.y - sea.level;
                if (!std::isfinite(over_sea) || !(over_sea > 0.0) || over_sea >= 1.0e6) {
                    continue;
                }
                const float h = static_cast<float>(over_sea);
                const float half = reach > 0.0f ? std::sqrt(std::max(reach * reach - h * h, 1.0f)) : 8192.0f;
                Reflector r;
                r.center = {frame.view.position.x, sea.level, frame.view.position.z};
                r.across = {half, 0.0f, 0.0f};
                r.up = {0.0f, 0.0f, -half};
                r.water = true;
                m_reflectors.push_back(r);
                m_reflector_cover.push_back(seen[0]);
            }
        }
        if (!m_reflectors.empty()) {
            *m_mirror = plan_mirror(m_reflectors, frame.view, aspect, mirrors ? metres(settings.planar_reflection_distance) : 0.0f,
                                    m_mirror_kept ? &m_mirror_last : nullptr,
                                    waters ? metres(settings.planar_water_distance) : 0.0f, m_reflector_cover);
        }
    }
    m_mirror_kept = m_mirror->on;
    if (m_mirror->on) {
        m_mirror_last = m_reflectors[m_mirror->reflector].center;
        m_mirror_set = m_mirror->water ? 1u : m_reflectors[m_mirror->reflector].glass ? 2u : 0u;
        m_mirror_sea = m_mirror->reflector >= own_reflectors;
    }
    // Lamps' lit boxes (every frame, lamps or not): what changed since grows them (casters
    // changed: the sun pages' boxes, posed skinned meshes', plants to parts or back), then the
    // readings in. Off with light occlusion (the way to see a lamp's whole sphere); with sun
    // shadows off nothing tracks changes: none kept.
    if (m_shadows_on) {
        for (const auto& [key, box] : m_shadows->changed_boxes()) m_local_changed.push_back(box);
        m_local_changed.insert(m_local_changed.end(), m_assembly_dirty.begin(), m_assembly_dirty.end());
    }
    const bool boxes_on = settings.light_occlusion && settings.local_shadows && m_shadows_on;
    if (boxes_on) {
        // (Back on: every lamp's faces drawn again, a few a frame, for readings to come.)
        if (!m_lamp_boxes_were_on) m_local_shadows->invalidate_all(false);
        m_local_shadows->note_changes(m_local_changed, m_shadows->changed_all());
        read_lamp_faces();
    } else {
        m_local_shadows->forget_bounds(); // (and readings drawn meanwhile refused)
    }
    m_lamp_boxes_were_on = boxes_on;
    // Local lights near enough, binned into the view's clusters (lit views).
    if (!frame.lights.empty() && settings.local_lights && lit_view) {
        const bool hide = settings.light_occlusion && settings.occlusion_culling && settings.gpu_culling &&
                          settings.debug_view == DebugView::lit;
        const LocalShadows* lit_boxes = boxes_on ? m_local_shadows.get() : nullptr;
        bin_lights(frame.lights, frame.view, aspect, frustum, *m_light_bins, hide ? light_depth() : nullptr, lit_boxes);
        if (m_mirror->on) {
            // And into the mirrored view's: those reaching what the reflector can show (not
            // all behind the camera, nor those behind the glass), their places kept relative
            // to the frame's camera.
            bin_lights(frame.lights, m_mirror->view, aspect, mirror_frustum(*m_mirror), *m_mirror_bins, nullptr, lit_boxes);
            for (gpu::Light& l : m_mirror_bins->lights) {
                l.position[0] += m_mirror->eye.x;
                l.position[1] += m_mirror->eye.y;
                l.position[2] += m_mirror->eye.z;
            }
        }
    } else {
        m_light_bins->lights.clear();
        m_light_bins->sources.clear();
        m_light_bins->merged_lamps.clear();
        m_light_bins->merged_at.clear();
        m_light_bins->overflow = false;
        m_light_bins->lamps = 0;
        m_light_bins->merged = 0;
        m_light_bins->hidden = 0;
        m_light_bins->boxed = 0;
        m_light_bins->box_hidden = 0;
        m_light_bins->box_untried = 0;
        m_light_bins->hidden_shadows.clear();
    }
    // Their shadows (with the sun's: GPU culling, a lit view): the nearest
    // shadowed lights keep or get tiles, a few faces drawn a frame.
    m_local_planned = false;
    m_local_drawn = 0;
    m_local_culls = 0;
    // (A mirror's lamps too: those its view alone shades cast in it as the rest do. Far
    // lamps merged for it cast none there: their groups are not the frame's.)
    const u32 own_lights = static_cast<u32>(m_light_bins->lights.size());
    if ((own_lights != 0 || !m_mirror_bins->lights.empty()) && m_shadows_on && settings.local_shadows) {
        // Each of the frame's lamps to its light in the view (~0: not shaded there).
        m_light_of_source.clear();
        if (!m_mirror_bins->lights.empty()) {
            m_light_of_source.assign(frame.lights.size(), ~0u);
            for (u32 i = 0; i < own_lights; ++i) {
                const u32 source = m_light_bins->sources[i];
                if (source != k_merged_light) m_light_of_source[source] = i;
            }
        }
        const auto mirror_only = [&](usize j) {
            const u32 source = m_mirror_bins->sources[j];
            return source != k_merged_light && m_light_of_source[source] == ~0u && frame.lights[source].shadow_id != 0;
        };
        bool any = false;
        for (usize j = 0; j < m_mirror_bins->sources.size(); ++j) any = any || mirror_only(j);
        // A light's lamp: the frame's own, or far lamps merged into one (which casts one shadow
        // from its centre when any of them casts).
        const auto lamp_of = [&](usize i) -> const LocalLight& {
            const u32 s = m_light_bins->sources[i];
            return s != k_merged_light ? frame.lights[s] : m_light_bins->merged_lamps[m_light_bins->merged_at[i]];
        };
        for (usize i = 0; i < m_light_bins->sources.size(); ++i) any = any || lamp_of(i).shadow_id != 0;
        // Lamps whose lit box comes from measuring alone (no tile: without shadows, or none to be
        // had), nearest first as binned (LocalShadows::measure picks those still wanting one).
        std::vector<ShadowCandidate> measures;
        if (boxes_on) {
            for (u32 i = 0; i < m_light_bins->sources.size(); ++i) {
                const LocalLight& l = lamp_of(i);
                if (LocalShadows::box_key(l) != 0) measures.push_back({i, &l});
            }
        }
        if ((any || !measures.empty()) && ensure_local_atlas()) {
            if (!m_local_were_on) {
                // Casters may have changed meanwhile (the lit boxes heard of it: note_changes).
                m_local_shadows->invalidate_all(false);
                m_local_were_on = true;
            }
            std::vector<ShadowCandidate> candidates;
            for (u32 i = 0; i < m_light_bins->sources.size(); ++i) {
                const LocalLight& l = lamp_of(i);
                if (l.shadow_id != 0) candidates.push_back({i, &l});
            }
            const usize own_candidates = candidates.size();
            for (u32 j = 0; j < m_mirror_bins->sources.size(); ++j) {
                if (mirror_only(j)) candidates.push_back({own_lights + j, &frame.lights[m_mirror_bins->sources[j]]});
            }
            if (candidates.size() != own_candidates) {
                // The plan takes them nearest first (the nearest keep large tiles, the furthest
                // go without): the mirror's among the view's own by their distance.
                const auto away = [&](const ShadowCandidate& c) {
                    const DVec3 d = c.source->position - frame.view.position;
                    const double d2 = dot(d, d);
                    return std::isfinite(d2) ? d2 : std::numeric_limits<double>::max();
                };
                std::stable_sort(candidates.begin(), candidates.end(),
                                 [&](const ShadowCandidate& x, const ShadowCandidate& y) { return away(x) < away(y); });
            }
            // (Casters changed: the sun pages' boxes and posed skinned meshes', gathered before
            // binning: m_local_changed.)
            // (A pixel's angle: small tiles for lamps whose texels are no larger.)
            const float view_fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
            m_local_shadows->pixel_angle = 2.0f * std::tan(view_fov * 0.5f) / static_cast<float>(m_frame_height) *
                                           (m_shown_scale / m_super_scale); // (a larger picture's lamps share the atlas as the screen's do)
            m_local_shadows->small_texels =
                std::isfinite(settings.local_shadow_small_texels) ? std::clamp(settings.local_shadow_small_texels, 0.0f, 4.0f) : 1.0f;
            m_local_shadows->plan(candidates, frame.view.position, m_local_changed, m_shadows->changed_all(),
                                  std::clamp<u32>(settings.local_shadow_faces_per_frame, 1u, 384u),
                                  m_light_bins->hidden_shadows);
            m_local_planned = true;
            if (!measures.empty()) m_local_shadows->measure(measures);
            const std::vector<LocalShadows::Shadowed>& shadowed = m_local_shadows->shadowed();
            for (u32 i = 0; i < shadowed.size(); ++i) {
                const u32 which = shadowed[i].light;
                (which < own_lights ? m_light_bins->lights[which] : m_mirror_bins->lights[which - own_lights]).shadow = i + 1;
            }
            // The mirror's lights the view shades too: the same shadows.
            for (usize j = 0; j < m_mirror_bins->sources.size(); ++j) {
                const u32 source = m_mirror_bins->sources[j];
                if (source != k_merged_light && m_light_of_source[source] != ~0u) {
                    m_mirror_bins->lights[j].shadow = m_light_bins->lights[m_light_of_source[source]].shadow;
                }
            }
        }
    }
    if (!m_local_planned) {
        m_local_were_on = false; // casters' changes go unseen meanwhile: all drawn again when back
    }
    // The lights, their clusters and entries, then the shadows' records, in one allocation
    // (the mirrored view's the same way, with the records again).
    const auto upload_lights = [&](const LightBins& bins, rhi::TransientMemory& memory, u32& cluster_offset,
                                   u32& entry_offset, u32& count, u32& shadow_offset) {
        const usize light_bytes = bins.lights.size() * sizeof(gpu::Light);
        const usize cluster_bytes = bins.clusters.size() * 4;
        const usize entry_bytes = std::max<usize>(bins.entries.size(), 1) * 4;
        const std::vector<LocalShadows::Shadowed>* shadowed = m_local_planned ? &m_local_shadows->shadowed() : nullptr;
        const usize shadow_bytes = shadowed != nullptr ? shadowed->size() * sizeof(gpu::LightShadow) : 0;
        memory = cmd.allocate(static_cast<u32>(light_bytes + cluster_bytes + entry_bytes + shadow_bytes));
        if (memory.data == nullptr) {
            return;
        }
        std::memcpy(memory.data, bins.lights.data(), light_bytes);
        std::memcpy(memory.data + light_bytes, bins.clusters.data(), cluster_bytes);
        std::memcpy(memory.data + light_bytes + cluster_bytes, bins.entries.data(), bins.entries.size() * 4);
        cluster_offset = memory.offset + static_cast<u32>(light_bytes);
        entry_offset = cluster_offset + static_cast<u32>(cluster_bytes);
        count = static_cast<u32>(bins.lights.size());
        shadow_offset = entry_offset + static_cast<u32>(entry_bytes);
        u8* records = memory.data + light_bytes + cluster_bytes + entry_bytes;
        for (usize i = 0; shadowed != nullptr && i < shadowed->size(); ++i) {
            std::memcpy(records + i * sizeof(gpu::LightShadow), &(*shadowed)[i].record, sizeof(gpu::LightShadow));
        }
        data.local_shadows = shadowed != nullptr ? static_cast<u32>(shadowed->size()) : 0u;
    };
    if (!m_light_bins->lights.empty()) {
        upload_lights(*m_light_bins, data.lights, data.light_cluster_offset, data.light_entry_offset, data.light_count,
                      data.light_shadow_offset);
        data.light_offset = data.lights.offset;
    }
    if (!m_mirror_bins->lights.empty()) {
        upload_lights(*m_mirror_bins, data.mirror_lights, data.mirror_light_cluster_offset,
                      data.mirror_light_entry_offset, data.mirror_light_count, data.mirror_light_shadow_offset);
    }
    if (m_light_bins->overflow && !m_lights_logged) {
        m_lights_logged = true;
        log_warning("render", "too many local lights in view; the furthest are not shaded");
    }

    // Instances and the mesh table.
    std::vector<gpu::MeshEntry>& table = m_table;
    std::vector<bool>& used = m_used;
    table.assign(m_meshes.size(), gpu::MeshEntry{});
    used.assign(m_meshes.size(), false);
    std::vector<gpu::WetBody>& wet_bodies = m_wet_bodies;
    wet_bodies.clear();
    each_valid(
        [&](const DrawnCell& c) {
            for (u32 m = 0; m < c.look->mesh_count; ++m) used[c.look->meshes[m]] = true;
        },
        [&](u32 i) { used[frame.instances[i].mesh] = true; });
    for (const FoliageKind& f : m_foliage_kinds) used[f.mesh] = true; // (its LOD tree is walked too)
    for (usize id = 0; id < m_meshes.size(); ++id) {
        const Mesh& m = m_meshes[id];
        if (!m.live) {
            continue; // levels 0: nothing drawn
        }
        gpu::MeshEntry& e = table[id];
        e.residency = m_device.read_descriptor(m_streamer->residency_table(static_cast<u32>(id)));
        e.group_base = m_streamer->group_base(static_cast<u32>(id));
        e.clusters = m_device.read_descriptor(m.clusters);
        e.groups = m_device.read_descriptor(m.groups);
        e.nodes = m_device.read_descriptor(m.nodes);
        e.levels = m.data->levels;
        e.top = m.skin != nullptr ? 0.0f : m.top; // characters do not sway
        e.pose_reach = m.skin != nullptr ? m.skin->posed_reach : 0.0f;
        const geometry::Sphere& bounds = m.skin != nullptr ? m.skin->posed_bounds : m.data->bounds;
        set_bounds(e.bounds, bounds.center, bounds.radius);
        // (A posed skin moves its vertices off the bind box: the sphere only.)
        const bool boxed = m.skin == nullptr && m.box_half.x >= 0.0f;
        e.box_center[0] = m.box_center.x;
        e.box_center[1] = m.box_center.y;
        e.box_center[2] = m.box_center.z;
        if (m.skin != nullptr && m.skin->own_wet) {
            const Skin& skin = *m.skin;
            gpu::WetBody w{};
            w.marks = skin.wet.valid() ? m_device.read_descriptor(skin.wet) : rhi::k_no_descriptor;
            w.tick = wet_tick(0.0);
            w.dry = skin.wetness.dry_seconds;
            w.rain = skin.wetness.rain;
            w.rain_since = skin.wetness.rain_since;
            w.snow = skin.wetness.snow;
            w.frost = skin.wetness.frost;
            w.source = m_device.read_descriptor(skin.source);
            w.low = m.data->bounds.center.y - m.data->bounds.radius;
            w.tall = 2.0f * m.data->bounds.radius;
            e.wet = static_cast<u32>(m_meshes.size() * sizeof(gpu::MeshEntry) + wet_bodies.size() * sizeof(gpu::WetBody));
            wet_bodies.push_back(w);
        }
        const Vec3 half = boxed ? m.box_half : Vec3{-1.0f, -1.0f, -1.0f};
        e.box_half[0] = half.x;
        e.box_half[1] = half.y;
        e.box_half[2] = half.z;
        e.paint = m.skin != nullptr ? geometry::k_paint_in_words : m.data->paint;
        if (used[id]) {
            // (No barriers for its buffers: they are only read, and a buffer left in common is
            // promoted to a read state by its first use, for free, decaying when the frame's
            // list is done. Recorded one by one, three a used mesh, they were this thread's
            // largest fixed cost: 2.5 to 2.9 ms a frame with a valley's tiles drawn. A posed
            // skin's clusters, written this frame, were put back to shader_read by pose_skins.)
            data.tree_levels = std::max(data.tree_levels, m.tree_levels);
        }
    }
    if (wet_bodies.empty()) {
        data.meshes = cmd.upload(bytes_of(table));
    } else {
        const std::span<const u8> entries = bytes_of(table);
        const std::span<const u8> bodies = bytes_of(wet_bodies);
        m_table_bytes.assign(entries.begin(), entries.end());
        m_table_bytes.insert(m_table_bytes.end(), bodies.begin(), bodies.end());
        data.meshes = cmd.upload(m_table_bytes);
    }
    mark(CpuSection::tables);
    // The weather's cover map reads the voxel world too.
    const bool worn = settings.grime && (data.grime_streaks || (data.grime_ground && m_foliage_heights->tiles() > 0)); // (sky or none)
    const bool weather_cover = (frame.sky.on || worn) && settings.weather_cover && settings.voxel_world &&
                               (worn || frame.sky.rain > 0.0f || frame.sky.snow > 0.0f || frame.sky.wetness > 0.0f ||
                                frame.sky.snow_cover > 0.0f || frame.sky.dust_blown > 0.0f || frame.sky.zone_count > 0u || haze_sheltered(frame) ||
                                (settings.grime && settings.wet_surfaces &&
                                 (frame.sky.rinsed > 0.0f || frame.sky.spotted > 0.0f || frame.sky.frost > 0.0f)));
    if (far_field || m_gi_on || settings.debug_view == DebugView::voxels || weather_cover) {
        m_voxel_levels.resize(m_voxels->levels());
        m_voxels->write_levels(m_voxel_levels.data(), frame.view.position);
        data.voxel_levels = cmd.upload(bytes_of(m_voxel_levels));
    }
    if (data.frame.data == nullptr || data.meshes.data == nullptr || data.materials.data == nullptr) {
        if (m_gi_on) {
            m_light_plan->lost(); // this frame's clears never ran
        }
        if (m_local_planned) {
            m_local_shadows->undo_draws(); // never drawn
        }
        return; // out of memory: the device is lost
    }
    if (!light_voxels(cmd, data, frame)) {
        m_gi_on = false; // this frame shades without it
    }
    mark(CpuSection::light);

    if (gpu && (!m_valid.empty() || (m_foliage_grown > 0 && data.instance_count > 0))) { // (foliage alone too)
        // Skin relief: skin to refine, and room to (its lists and the draw at this many samples).
        data.relief = settings.skin_relief && relief_looks && data.skin && data.skin_look_count > 0 && relief_ready();
        data.relief_reach = {};
        if (data.relief) {
            // Each material's relief reach for culling (cull.slang's relief_reach): what
            // relief.slang's relief_look gives it, -1 for none.
            m_gpu_relief_reach.clear();
            for (const gpu::Material& m : m_gpu_materials) {
                float reach = -1.0f;
                const u32 look = (m.flags >> gpu::k_material_look_shift) & 255u;
                const u32 not_relief = gpu::k_material_two_sided | gpu::k_material_cut_out | gpu::k_material_glass;
                if ((m.flags & gpu::k_material_skin) != 0u && (m.flags & not_relief) == 0u && look >= 1u &&
                    look <= data.skin_look_count && look <= frame.skin_looks.size()) {
                    const SkinLook& sl = frame.skin_looks[look - 1u];
                    const gpu::SkinLook g = to_gpu(sl, rhi::k_no_descriptor, texture_descriptor(sl.displacement, false));
                    if (g.relief_levels > 0u) {
                        reach = g.displacement != rhi::k_no_descriptor && std::isfinite(g.displacement_depth)
                                    ? std::fabs(g.displacement_depth)
                                    : 0.0f;
                    }
                }
                m_gpu_relief_reach.push_back(reach);
            }
            data.relief_reach = cmd.upload(bytes_of(m_gpu_relief_reach));
        }
        expand_assemblies(cmd, data);
        grow_foliage(cmd, data, frame, std::clamp(settings.foliage_distance, 0.25f, 2.0f));
        cull_on_gpu(cmd, data); // counts its raster passes in m_stats.draws
        // A mirror's view: culled and drawn here, so what it asks of streaming goes with the
        // view's own (shaded later, with the frame).
        m_mirror_drawn = m_mirror->on && raster_mirror(cmd, data, frame, k);
        finish_cull(cmd);
        const RenderStats cpu = m_stats;
        m_stats = m_gpu_stats;
        m_stats.draws = cpu.draws;
        m_stats.foliage_kinds = cpu.foliage_kinds; // (this frame's: the CPU knows them)
        m_stats.foliage_ground_waiting = cpu.foliage_ground_waiting;
        m_stats.foliage_thin = cpu.foliage_thin;
        particle_stats(); // (the CPU's: the GPU's counts never hold them)
        m_stats.from_gpu = true;
    } else {
        // No GPU counts are made this frame: forget older ones, so turning
        // GPU culling back on (or filling an empty scene) never shows them.
        for (u64& tag : m_cull.readback_frame) {
            tag = ~u64{0};
        }
        m_gpu_stats = {};
        if (!gpu) {
            select_on_cpu(frame, view_proj, height, frame_number);
            // select_on_cpu stops at what one mesh dispatch takes (16 MiB of
            // entries, well inside one transient allocation).
            static_assert(u64{k_max_cpu_clusters} * 8 <= rhi::k_max_transient_allocation);
            if (m_stats.overflow && !m_cpu_clusters_logged) {
                m_cpu_clusters_logged = true;
                log_warning("render", "more than " + std::to_string(k_max_cpu_clusters) +
                                          " clusters chosen on the CPU; the rest are not drawn");
            }
            data.entry_count = static_cast<u32>(m_entries.size() / 2);
            if (data.entry_count > 0) {
                data.entries = cmd.upload(bytes_of(m_entries));
                const u32 range[2] = {0, data.entry_count};
                data.range = cmd.upload({reinterpret_cast<const u8*>(range), sizeof(range)});
                if (data.entries.data == nullptr || data.range.data == nullptr) {
                    data.entry_count = 0;
                    m_stats = {};
                    m_stats.foliage_room = m_desc.foliage_instances;
                    particle_stats();
                }
            }
        } else {
            m_stats = {}; // GPU culling with nothing to draw
            m_stats.foliage_room = m_desc.foliage_instances;
            particle_stats();
            m_stats.from_gpu = true;
        }
        raster(cmd, data, 0, false); // clears the visibility buffer, draws CPU picks
    }
    mark(CpuSection::culling);
    if (m_shadows_on) {
        draw_shadows(cmd, data, frame, k); // after the view's culling: its streaming requests go first
    }
    if (m_local_planned) {
        draw_local_shadows(cmd, data, frame, k);
    }
    mark(CpuSection::shadows);
    if (data.occlusion && data.instance_count > 0) { // (foliage alone builds it too)
        m_hzb_valid = true;
        m_hzb_camera = frame.view.position;
        std::memcpy(m_hzb_view_rows, view_rows, sizeof(view_rows));
        m_hzb_p00 = k.p00;
        m_hzb_p11 = k.p11;
        m_hzb_near = near_plane;
        if (m_light_depth_copied) {
            const u32 slot = m_light_depth_slot;
            const u64 frame_index = m_light_depth_index;
            DepthSnapshot& meta = m_light_depth_meta[slot];
            meta.camera = frame.view.position;
            meta.view = view;
            meta.p00 = k.p00;
            meta.p11 = k.p11;
            meta.near_plane = near_plane;
            meta.width = m_hzb_width;
            meta.height = m_hzb_height;
            meta.levels = m_hzb_mips;
            meta.first = light_occlusion_first_level(m_hzb_width, m_hzb_height, m_hzb_mips);
            m_light_depth_frame[slot] = frame_index;
        }
    } else {
        m_hzb_valid = false;
    }
    m_light_depth_copied = false;

    // Shade each pixel once from the visibility buffer.
    cmd.barrier(m_vis, rhi::ResourceState::shader_read);
    if (gpu && m_cull.visible.valid()) {
        cmd.barrier(m_cull.visible, rhi::ResourceState::shader_read);
    }
    // With anti-aliasing the shading goes to an image of its own, which
    // SMAA then smooths into the target.
    const bool antialias = settings.antialiasing && lit_view;
    const rhi::TextureHandle shaded = antialias ? m_color : target;
    if (settings.debug_view == DebugView::voxels) {
        draw_voxels(cmd, target, data, light.background);
        if (shrinks) {
            shrink(cmd, shown, on_screen(light.background));
        }
        finish_stats(data);
        mark(CpuSection::shading);
        return;
    }
    if (m_multisampled) {
        // The one-sample visibility buffer and depth every later pass reads.
        sort_samples(cmd, data, gpu);
        cmd.barrier(m_vis, rhi::ResourceState::shader_read);
    }
    if (m_shadows_on) {
        cmd.barrier(m_shadow_atlas, rhi::ResourceState::shader_read);
        cmd.barrier(m_shadow_requests, rhi::ResourceState::shader_write);
    }
    if (m_local_planned && m_local_atlas.valid()) {
        cmd.barrier(m_local_atlas, rhi::ResourceState::shader_read);
    }
    const bool gi = m_gi_on && data.voxel_levels.data != nullptr;
    if (gi) {
        cmd.barrier(m_voxel_light, rhi::ResourceState::shader_write); // after lighting's writes
        if (lamps_in_voxels()) cmd.barrier(m_voxel_lamps, rhi::ResourceState::shader_write);
    }
    // Reflections (lit views): voxel cones need the lit voxel world.
    const bool reflections = settings.reflections && lit_view;
    const bool voxel_reflections = reflections && gi;
    // (Not in the shadow views, which show the sun lookup's own working and no light.)
    const bool shadow_view = settings.debug_view == DebugView::shadow_search || settings.debug_view == DebugView::shadow_filter;
    const bool screen_reflections = reflections && settings.screen_space_reflections && !shadow_view;
    const bool glossy_reflections = screen_reflections && settings.glossy_reflections && m_bloom_ready;
    // The sky (lit views): its view table, cloud shadows and clouds, before shading.
    rhi::TransientMemory sky_params{};
    const bool sky = frame.sky.on && lit_view && draw_sky(cmd, data, frame, sky_params);
    if (sky && snow_by_map()) {
        // (Its own copy: the voxels' light reads the first with the map as it was then.)
        if (const rhi::TransientMemory again = cmd.upload(bytes_of_one(k)); again.data != nullptr) data.frame = again;
    }
    if (!sky) {
        m_sky_ambient_made = false; // (not kept up: the flat colours until it is filled again)
        m_air_light_on = false;
    }
    // (No sky, a scene with no weather: grime still asks what stands under a roof.)
    const bool cover_alone = !sky && !frame.sky.on && lit_view && draw_cover_alone(cmd, data, frame, sky_params);
    mark(CpuSection::sky);
    // Ambient occlusion (lit views) from this frame's depth, at half size.
    const bool ambient_occlusion = settings.ambient_occlusion && lit_view && m_ao_ready;
    if (ambient_occlusion) {
        cmd.begin_timing("ambient occlusion");
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_ao_raw, rhi::ResourceState::shader_write);
        gpu::AoPush ao{};
        ao.frame = data.frame.descriptor;
        ao.frame_offset = data.frame.offset;
        ao.depth = m_device.read_descriptor(m_depth);
        ao.source = ao.depth;
        ao.target = m_device.write_descriptor(m_ao_raw);
        ao.width = m_ao_width;
        ao.height = m_ao_height;
        const float radius = settings.ambient_occlusion_radius;
        ao.radius = std::isfinite(radius) ? std::clamp(radius, 0.1f, 4.0f) : 1.0f;
        cmd.set_pipeline(m_ao_gtao);
        cmd.push(ao);
        cmd.dispatch((m_ao_width + 7) / 8, (m_ao_height + 7) / 8);
        cmd.barrier(m_ao_raw, rhi::ResourceState::shader_read);
        cmd.barrier(m_ao, rhi::ResourceState::shader_write);
        ao.source = m_device.read_descriptor(m_ao_raw);
        ao.target = m_device.write_descriptor(m_ao);
        cmd.set_pipeline(m_ao_denoise);
        cmd.push(ao);
        cmd.dispatch((m_ao_width + 7) / 8, (m_ao_height + 7) / 8);
        cmd.barrier(m_ao, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    // The near light (the lit view, over ambient occlusion's slices): shading writes the
    // diffuse colour it is multiplied by, its passes follow shading.
    const bool near_light = ambient_occlusion && settings.near_light && settings.debug_view == DebugView::lit &&
                            near_strength(settings) > 0.0f && ensure_near();
    if (near_light) cmd.barrier(m_near_albedo, rhi::ResourceState::shader_write);
    m_stats.near_light = near_light;
    m_stats.ambient_occlusion = ambient_occlusion;
    // Contact shadows (lit views): this frame's depth marched towards the
    // sun for the small shadows the shadow maps miss, at full size.
    const bool contact_shadows = settings.contact_shadows && lit_view && m_contact_ready;
    if (contact_shadows) {
        cmd.begin_timing("contact shadows");
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_contact, rhi::ResourceState::shader_write);
        gpu::AoPush contact{};
        contact.frame = data.frame.descriptor;
        contact.frame_offset = data.frame.offset;
        contact.depth = m_device.read_descriptor(m_depth);
        contact.source = contact.depth;
        contact.target = m_device.write_descriptor(m_contact);
        contact.width = m_width;
        contact.height = m_height;
        const float length = settings.contact_shadow_length;
        contact.radius = std::isfinite(length) ? std::clamp(length, 0.05f, 2.0f) : 0.3f;
        // (Which instance each pixel shows: a laid one shades nothing here.)
        contact.vis = m_device.read_descriptor(m_vis);
        if (gpu && m_cull.visible.valid()) {
            contact.visible = m_device.read_descriptor(m_cull.visible);
            contact.visible_offset = 0;
        } else {
            contact.visible = data.entries.data != nullptr ? data.entries.descriptor : data.frame.descriptor;
            contact.visible_offset = data.entries.offset;
        }
        contact.instances = data.instances.descriptor != rhi::k_no_descriptor ? data.instances.descriptor : data.frame.descriptor;
        contact.instance_offset = data.instances.offset;
        cmd.set_pipeline(m_contact_pass);
        cmd.push(contact);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        cmd.barrier(m_contact, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    m_stats.contact_shadows = contact_shadows;
    // Characters in the light (lit views, with occluders in view): their
    // capsules dim the ambient light round them and give some back.
    bool character_occlusion = false;
    m_stats.occluders = 0;
    if (settings.character_occlusion && lit_view && !frame.occluders.empty()) {
        pick_occluders(frame.occluders, frame.view.position, view, frustum, m_gpu_occluders, m_occluder_order);
        if (!m_gpu_occluders.empty() && !m_occlusion.valid()) {
            rhi::TextureDesc desc;
            desc.width = m_width;
            desc.height = m_height;
            desc.format = rhi::Format::rgba8_unorm;
            desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
            desc.name = "character occlusion";
            m_occlusion = m_device.create_texture(desc);
            if (!m_occlusion.valid() && !m_occlusion_logged) {
                m_occlusion_logged = true; // (tried again each frame, logged once)
                log_error("render", "could not create the character occlusion texture (out of GPU memory?)");
            }
        }
        const rhi::TransientMemory list =
            m_gpu_occluders.empty() || !m_occlusion.valid() ? rhi::TransientMemory{} : cmd.upload(bytes_of(m_gpu_occluders));
        if (list.data != nullptr) {
            cmd.begin_timing("character occlusion");
            cmd.barrier(m_depth, rhi::ResourceState::shader_read);
            cmd.barrier(m_occlusion, rhi::ResourceState::shader_write);
            gpu::OccluderPush op{};
            op.frame = data.frame.descriptor;
            op.frame_offset = data.frame.offset;
            op.depth = m_device.read_descriptor(m_depth);
            op.target = m_device.write_descriptor(m_occlusion);
            op.occluders = list.descriptor;
            op.offset = list.offset;
            op.count = static_cast<u32>(m_gpu_occluders.size());
            op.width = m_width;
            op.height = m_height;
            op.reach = k_occluder_reach;
            cmd.set_pipeline(m_occlusion_pass);
            cmd.push(op);
            cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
            cmd.barrier(m_occlusion, rhi::ResourceState::shader_read);
            cmd.end_timing();
            character_occlusion = true;
            m_stats.occluders = op.count;
        }
    }
    // Its texture goes after a while with no characters in view (made
    // again when one comes).
    constexpr u32 k_occlusion_idle_frames = 600;
    m_occlusion_idle = character_occlusion ? 0u : m_occlusion_idle + 1u;
    if (m_occlusion.valid() && m_occlusion_idle > k_occlusion_idle_frames) {
        m_device.destroy(m_occlusion);
        m_occlusion = {};
    }
    // Terrain layers (lit views, with layers given): the ground's colour,
    // roughness and shading normal, for resolve to read where a material
    // is terrain (its own pass: in resolve it slowed every pixel).
    const bool terrain = lit_view && data.terrain_count > 0 && m_terrain_ready;
    // Painted tiles uploaded every frame (within the budget), whatever is drawn.
    GroundTileStore::Frame paint;
    const bool painted = m_paint->update(cmd, std::max<u64>(m_desc.terrain_paint_bytes_per_frame, 1), terrain, paint);
    if (terrain) {
        cmd.begin_timing("terrain");
        cmd.barrier(m_terrain_surface, rhi::ResourceState::shader_write);
        cmd.barrier(m_terrain_normal, rhi::ResourceState::shader_write);
        gpu::TerrainPush tp{};
        tp.frame = data.frame.descriptor;
        tp.frame_offset = data.frame.offset;
        tp.vis = m_device.read_descriptor(m_vis);
        if (gpu && m_cull.visible.valid()) {
            tp.visible = m_device.read_descriptor(m_cull.visible);
            tp.visible_offset = 0;
        } else {
            tp.visible = data.entries.data != nullptr ? data.entries.descriptor : data.frame.descriptor;
            tp.visible_offset = data.entries.offset;
        }
        tp.instances = data.instances.descriptor != rhi::k_no_descriptor ? data.instances.descriptor
                                                                         : data.frame.descriptor;
        tp.instance_offset = data.instances.offset;
        tp.meshes = data.meshes.descriptor;
        tp.mesh_offset = data.meshes.offset;
        tp.materials = data.materials.descriptor;
        tp.material_offset = data.materials.offset;
        tp.material_count = std::min<u32>(data.material_count, 0xFFFFFFu) | (std::min<u32>(data.terrain_count, 15u) << 24);
        tp.layers = data.terrain_layers.descriptor;
        tp.layers_offset = data.terrain_layers.offset;
        tp.foliage = m_far_grass_ready ? m_device.read_descriptor(m_far_grass) : rhi::k_no_descriptor;
        tp.surface = m_device.write_descriptor(m_terrain_surface);
        tp.normal = m_device.write_descriptor(m_terrain_normal);
        tp.sample_groups = m_multisampled ? m_device.read_descriptor(m_sample_groups) : rhi::k_no_descriptor;
        tp.sample_vis = m_multisampled ? m_device.read_descriptor(m_vis_samples) : rhi::k_no_descriptor;
        tp.camera_y = static_cast<float>(frame.view.position.y);
        const auto period = [](double v) {
            constexpr double k_period = 4096.0; // terrain.slang's k_macro_period
            return static_cast<float>(v - std::floor(v / k_period) * k_period);
        };
        tp.camera_xz[0] = period(frame.view.position.x);
        tp.camera_xz[1] = period(frame.view.position.z);
        // Painted layers: their tiles uploaded within the budget, and the table.
        tp.paint_pool = rhi::k_no_descriptor;
        if (painted) {
            const double size = m_paint->tile_size();
            const auto tile = [size](double v) {
                return std::clamp(std::floor(v / size), -2147483648.0, 2147483647.0);
            };
            const double tx = tile(frame.view.position.x), tz = tile(frame.view.position.z);
            tp.paint_table = paint.table.descriptor;
            tp.paint_table_offset = paint.table.offset;
            tp.paint_mask = paint.table_mask;
            tp.paint_pool = m_device.read_descriptor(paint.pool);
            tp.paint_samples = m_paint->samples();
            tp.paint_spacing = static_cast<float>(size / m_paint->samples());
            tp.paint_tile[0] = static_cast<i32>(tx);
            tp.paint_tile[1] = static_cast<i32>(tz);
            tp.paint_origin[0] = static_cast<float>(frame.view.position.x - tx * size);
            tp.paint_origin[1] = static_cast<float>(frame.view.position.z - tz * size);
        }
        if (data.grime_seam && m_foliage_heights->tiles() > 0) {
            if (!m_bed_asked) take_ground_heights(cmd); // (nothing culled on the GPU this frame: no foliage pass)
            if (m_bed_on && m_foliage_heights->samples() > 0) {
                gpu::TerrainSeam seam{};
                seam.depth = m_device.read_descriptor(m_depth);
                seam.on = 1;
                seam.heights = ground_heights_of(frame.view);
                std::memcpy(data.terrain_layers.data + data.terrain_count * sizeof(gpu::TerrainLayer), &seam, sizeof(seam));
                cmd.barrier(m_depth, rhi::ResourceState::shader_read);
            }
        }
        cmd.set_pipeline(m_terrain_pass);
        cmd.push(tp);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        cmd.barrier(m_terrain_surface, rhi::ResourceState::shader_read);
        cmd.barrier(m_terrain_normal, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    // Skin's light spread under its surface (lit views, with a skin
    // material this frame): shading sets it aside into m_subsurface[0].
    // (Its kernel uploaded first: once shading has set the light aside, the
    // pass must run.)
    // (With none of it in the view neither, but its targets stay: she only looked away.)
    rhi::TransientMemory spread_kernel{};
    const bool spreads = settings.subsurface_scattering && lit_view && data.spread && ensure_subsurface();
    if (spreads && !m_people_rects.empty()) {
        spread_kernel =
            cmd.upload({reinterpret_cast<const u8*>(m_subsurface_kernel.data()), sizeof(m_subsurface_kernel)});
    }
    const bool spread = spread_kernel.data != nullptr;
    m_subsurface_idle = spreads ? 0u : m_subsurface_idle + 1u;
    constexpr u32 k_subsurface_idle_frames = 600;
    if (m_subsurface[0].valid() && m_subsurface_idle > k_subsurface_idle_frames) {
        for (rhi::TextureHandle& t : m_subsurface) {
            m_device.destroy(t);
            t = {};
        }
        m_device.destroy(m_skin_color);
        m_skin_color = {};
    }
    // Hair posed, and its shadow tiles (the lit view): shading reads them
    // for hair's shade on the world, draw_hair for its shade on itself.
    if (settings.debug_view == DebugView::lit && settings.hair && !frame.hair.empty()) {
        prepare_hair(cmd, data, frame);
    }
    // Shading writes the light before exposure into m_radiance (with
    // screen reflections, also what they need, and their pass adds them
    // into m_scene); post() then measures it, blooms it, exposes and tone
    // maps it into `shaded`.
    rhi::RenderPassDesc pass;
    const Vec3& bg = light.background;
    pass.colors[0] = {m_radiance, rhi::LoadOp::clear, {bg.x, bg.y, bg.z, 0.0f}};
    if (screen_reflections) {
        pass.colors[1] = {m_gloss, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
        pass.colors[2] = {m_fallback, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
        pass.color_count = 3;
    }
    if (spread) {
        pass.colors[pass.color_count] = {m_subsurface[0], rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
        ++pass.color_count;
        pass.colors[pass.color_count] = {m_skin_color, rhi::LoadOp::clear, {1.0f, 1.0f, 1.0f, 1.0f}};
        ++pass.color_count;
    }
    // Texture streaming's feedback, cleared for this frame's pixels (lit views).
    const bool feedback = lit_view && m_feedback_count > 0;
    m_feedback_on = feedback;
    if (feedback) {
        cmd.barrier(m_feedback_zero, rhi::ResourceState::copy_source);
        cmd.barrier(m_feedback, rhi::ResourceState::copy_dest);
        cmd.copy_buffer(m_feedback, 0, m_feedback_zero, 0, u64{m_feedback_count} * 4);
        cmd.barrier(m_feedback, rhi::ResourceState::shader_write);
    }
    gpu::ResolvePush push{};
    set4(push.background, bg, 1.0f);
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.instances = data.instances.descriptor != rhi::k_no_descriptor ? data.instances.descriptor
                                                                       : data.frame.descriptor;
    push.instance_offset = data.instances.offset;
    push.meshes = data.meshes.descriptor;
    push.mesh_offset = data.meshes.offset;
    if (gpu && m_cull.visible.valid()) {
        push.visible = m_device.read_descriptor(m_cull.visible);
        push.visible_offset = 0;
    } else {
        push.visible = data.entries.data != nullptr ? data.entries.descriptor : data.frame.descriptor;
        push.visible_offset = data.entries.offset;
    }
    // Skin relief's refined triangles (the visibility buffer names them; none without it).
    push.relief_patches = data.relief ? m_device.read_descriptor(m_relief_patches) : rhi::k_no_descriptor;
    push.relief_triangles = data.relief ? m_device.read_descriptor(m_relief_triangles) : rhi::k_no_descriptor;
    push.far_vis = rhi::k_no_descriptor;
    push.vis = m_device.read_descriptor(m_vis);
    push.materials = data.materials.descriptor;
    push.material_offset = data.materials.offset;
    push.material_count = data.material_count;
    push.decals = data.decals.data != nullptr ? data.decals.descriptor : data.frame.descriptor;
    push.decal_offset = data.decal_offset;
    push.tile_offset = data.tile_offset;
    push.entry_offset = data.entry_offset;
    push.tile_columns = data.tile_columns;
    push.tile_rows = data.tile_rows;
    push.specular_aa = settings.specular_antialiasing ? 1u : 0u;
    gpu::ResolveExtras extras{};
    m_stats.people_pass = !m_people_rects.empty();
    m_stats.people_pixels = 0;
    for (const ScreenCells::Rect& r : m_people_rects) m_stats.people_pixels += r[2] * r[3];
    extras.frost_map = m_device.read_descriptor(m_frost_map); // (frost on glass: glass_wear)
    if (data.glow.data != nullptr) {
        extras.glow = data.glow.descriptor;
        extras.glow_offset = static_cast<u32>(data.glow.offset);
        extras.glow_count = data.material_count;
        extras.glow_on = 1u;
    }
    if (data.roads.data != nullptr) {
        extras.roads = data.roads.descriptor;
        extras.roads_offset = static_cast<u32>(data.roads.offset);
        extras.road_count = data.material_count;
    }
    if (settings.grime && data.grime.data != nullptr) {
        extras.grime = data.grime.descriptor;
        extras.grime_offset = static_cast<u32>(data.grime.offset);
        extras.grime_count = data.material_count;
        extras.grime_on = data.grime_left ? 5u : 1u;
    }
    {
        // (Whatever is on: the water's foam is patterned by this place where there is no sky to give it one. Read
        // only from the sky's, with the sky off its froth was drawn from its waves' crests alone, a grid of white
        // dots down every river and over every shallow of a new scene: PC water_place1, water_place3.)
        const auto wrap = [](double v) {
            const double m = std::fmod(v, gpu::k_grime_wrap);
            return std::isfinite(m) ? static_cast<float>(m < 0.0 ? m + gpu::k_grime_wrap : m) : 0.0f;
        };
        extras.grime_place[0] = wrap(frame.view.position.x);
        extras.grime_place[1] = wrap(frame.view.position.y);
        extras.grime_place[2] = wrap(frame.view.position.z);
    }
    if (settings.grime) {
        if ((data.grime_streaks || ((data.grime_wear || data.grime_seam) && m_foliage_heights->tiles() > 0)) && wear_pictures()) {
            extras.wear_snow = m_device.read_descriptor(m_wear[0]);
            extras.wear_streaks = m_device.read_descriptor(m_wear[1]);
            extras.wear_algae = m_device.read_descriptor(m_wear[2]);
            extras.wear_on = 1u;
        }
        // What the weather did to what stands in the open, one value for the view (glass's wear reads it).
        if (frame.sky.on && settings.wet_surfaces) { // (renderer.cpp's cover map counts them on the same terms)
            const auto byte = [](float v) {
                return static_cast<u32>(std::lround((std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f) * 255.0f));
            };
            extras.grime_weather = byte(frame.sky.rinsed) | byte(frame.sky.spotted) << 8u | byte(frame.sky.frost) << 16u;
        }
    }
    if (settings.grime && data.grime_ground && m_foliage_heights->tiles() > 0) {
        if (!m_bed_asked) take_ground_heights(cmd); // (nothing culled on the GPU this frame: no foliage pass)
        if (m_bed_on && m_foliage_heights->samples() > 0) extras.grime_ground = ground_heights_of(frame.view);
    }
    const bool shadows = m_shadows_on && data.shadow_table.data != nullptr && data.shadow_levels.data != nullptr;
    // Nothing the far field could show (no level has stand-ins): no march.
    const bool far_march = far_field && data.voxel_levels.data != nullptr &&
                           std::any_of(m_voxel_levels.begin(), m_voxel_levels.end(),
                                       [](const gpu::VoxelLevel& l) { return l.brick[3] != 0; });
    // Off: valid descriptors all the same (bindless reads are checked).
    extras.voxel_pool = data.frame.descriptor;
    extras.voxel_table = data.frame.descriptor;
    extras.voxel_levels = data.frame.descriptor;
    extras.shadow_atlas = data.frame.descriptor;
    extras.shadow_table = data.frame.descriptor;
    extras.shadow_levels = data.frame.descriptor;
    extras.shadow_requests = data.frame.descriptor;
    extras.gi_light = data.frame.descriptor;
    if (far_march || gi) {
        extras.voxel_pool = m_device.read_descriptor(m_voxels->pool());
        extras.voxel_table = m_device.read_descriptor(m_voxels->table());
        extras.voxel_levels = data.voxel_levels.descriptor;
        extras.voxel_levels_offset = data.voxel_levels.offset;
        extras.voxel_level_count = m_voxels->levels();
        extras.voxel_bricks_per_axis = static_cast<u32>(m_voxels->clipmap().desc().bricks_per_axis);
        extras.far_start = static_cast<float>(far_distance);
        extras.far_radius = static_cast<float>(far_radius);
        // (Their shadows on what is drawn past the distance: with the sun's shadows, and a
        // sun or moon that gives light.)
        const Vec3 sun_light = frame.lighting.sun_light;
        const bool sun_shines = sun_light.x > 0.0f || sun_light.y > 0.0f || sun_light.z > 0.0f;
        const float far_shade = shadows && sun_shines && std::isfinite(settings.far_field_shadows)
                                    ? std::clamp(settings.far_field_shadows, 0.0f, 1.0f)
                                    : 0.0f;
        extras.far_on = far_march ? 1u | (static_cast<u32>(std::lround(far_shade * 255.0f)) << 8) : 0u;
    }
    extras.gi_lamps = data.frame.descriptor;
    if (gi) {
        extras.gi_on = 1;
        extras.gi_light = m_device.write_descriptor(m_voxel_light);
        if (lamps_in_voxels()) {
            extras.gi_lamps = m_device.write_descriptor(m_voxel_lamps);
            extras.gi_lamps_on = 1;
        }
    }
    extras.reflect_on = (voxel_reflections ? 1u : 0u) | (screen_reflections ? 2u : 0u) | (glossy_reflections ? 4u : 0u) |
                        (settings.smooth_reflections ? 8u : 0u) | (settings.planar_water_cone ? 16u : 0u); // (16: water.slang's alone)
    extras.sky_params = sky || cover_alone ? sky_params.descriptor : data.frame.descriptor;
    extras.sky_params_offset = sky || cover_alone ? sky_params.offset : 0u;
    if (cover_alone) extras.grime_on |= 2u; // (sky_on 0, but its params hold the cover map)
    extras.sky_on = sky ? 1u : 0u;
    m_soft_reach = 0.0f;
    if (shadows) {
        extras.shadow_atlas = m_device.read_descriptor(m_shadow_atlas);
        extras.shadow_table = data.shadow_table.descriptor;
        extras.shadow_table_offset = data.shadow_table.offset;
        extras.shadow_levels = data.shadow_levels.descriptor;
        extras.shadow_levels_offset = data.shadow_levels.offset;
        extras.shadow_level_count = m_shadows->levels();
        extras.shadow_requests = m_device.write_descriptor(m_shadow_requests);
        extras.shadow_texel = static_cast<float>(m_shadows->texel_size(0));
        const ShadowPages::Basis& b = m_shadows->basis();
        const auto axis = [](float* out, const DVec3& v, double w) {
            out[0] = static_cast<float>(v.x);
            out[1] = static_cast<float>(v.y);
            out[2] = static_cast<float>(v.z);
            out[3] = static_cast<float>(w);
        };
        axis(extras.shadow_x, b.x, 1.0 / m_shadows->desc().depth_range);
        // (y.w: the sun's width as seen from the ground, the tangent of its
        // angle (0.533 degrees), times the softness asked for; 0: hard edges.)
        const float softness = frame.settings.shadow_softness;
        // Plus, in quarters, shadow_edge_pixels: the width is well under one.
        const float edge = frame.settings.shadow_edge_pixels;
        const double edge_quarters = std::round((std::isfinite(edge) ? std::clamp(edge, 1.0f, 60.0f) : 2.5f) * 4.0f);
        static_assert(k_sun_width * 4.0 < 0.25);
        axis(extras.shadow_y, b.y, edge_quarters * 0.25 + k_sun_width * (std::isfinite(softness) ? std::clamp(softness, 0.0f, 4.0f) : 1.0f));
        axis(extras.shadow_z, b.z, m_shadows->depth_offset(frame.view.position));
        if (m_shadows->has_previous()) {
            const ShadowPages::Basis& p = m_shadows->previous_basis();
            // (x.w: 1 with a previous view, plus how much of the current one shows: ShadowPages::current_weight.)
            axis(extras.shadow_prev_x, p.x, 1.0 + double(m_shadows->current_weight()));
            axis(extras.shadow_prev_y, p.y, 0.0);
            axis(extras.shadow_prev_z, p.z, m_shadows->previous_depth_offset(frame.view.position));
        }
        extras.shadow_prev_y[3] = grow_of(frame.settings); // (what casters were grown by: soft edges take it back)
        // A giant's shadow falls from hundreds of metres, where the sun's width makes its edge
        // metres wide: as wide as the edge her whole height casts, for what lies under her ball
        // across the light.
        // (The largest one only; her height's edge with the sun overhead. 0 with hard edges.)
        m_soft_reach = softness <= 0.0f ? 0.0f : shadow_soft_reach(m_skin_largest, std::isfinite(softness) ? softness : 1.0f);
        if (m_soft_reach > k_shadow_soft_least) {
            const DVec3 middle = m_skin_largest_at - frame.view.position;
            extras.shadow_giant[0] = static_cast<float>(dot(middle, b.x));
            extras.shadow_giant[1] = static_cast<float>(dot(middle, b.y));
            extras.shadow_giant[2] = static_cast<float>(m_skin_largest) + m_soft_reach;
            extras.shadow_giant[3] = m_soft_reach;
        }
    }
    // Dust in the air (lit views): the first puffs given, camera-relative.
    extras.dust_puffs = data.frame.descriptor;
    if (lit_view && !frame.dust.empty()) {
        std::array<gpu::GpuDustPuff, k_max_dust_puffs> puffs{};
        u32 count = 0;
        // The first k_max_dust_puffs given (a bad one uses up its place).
        for (const DustPuff& d : frame.dust.first(std::min<usize>(frame.dust.size(), k_max_dust_puffs))) {
            const Vec3 c = to_camera_relative(d.center, frame.view.position);
            if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z) || !std::isfinite(d.radius) ||
                !std::isfinite(d.density) || !(d.radius > 0.0f) || !(d.density > 0.0f)) {
                continue;
            }
            gpu::GpuDustPuff& g = puffs[count++];
            g.center[0] = c.x;
            g.center[1] = c.y;
            g.center[2] = c.z;
            g.radius = std::min(d.radius, 1.0e5f);
            g.color[0] = std::isfinite(d.color.x) ? std::clamp(d.color.x, 0.0f, 1.0f) : 0.5f;
            g.color[1] = std::isfinite(d.color.y) ? std::clamp(d.color.y, 0.0f, 1.0f) : 0.5f;
            g.color[2] = std::isfinite(d.color.z) ? std::clamp(d.color.z, 0.0f, 1.0f) : 0.5f;
            g.density = std::min(d.density, 100.0f);
        }
        if (count > 0) {
            const rhi::TransientMemory dust =
                cmd.upload({reinterpret_cast<const u8*>(puffs.data()), count * sizeof(gpu::GpuDustPuff)});
            if (dust.data != nullptr) {
                extras.dust_puffs = dust.descriptor;
                extras.dust_offset = dust.offset;
                extras.dust_count = count;
            }
        }
    }
    m_stats.dust_puffs = extras.dust_count;
    extras.texture_feedback = feedback ? m_device.write_descriptor(m_feedback) : data.frame.descriptor;
    extras.feedback_materials = feedback ? m_feedback_count : 0u;
    extras.dfg = m_device.read_descriptor(m_dfg);
    extras.dfg_size = k_dfg_size;
    extras.ao = ambient_occlusion ? m_device.read_descriptor(m_ao) : data.frame.descriptor;
    extras.ao_on = ambient_occlusion ? 1u : 0u;
    extras.near_albedo = near_light ? m_device.write_descriptor(m_near_albedo) : data.frame.descriptor;
    extras.near_on = near_light ? 1u : 0u;
    extras.contact = contact_shadows ? m_device.read_descriptor(m_contact) : data.frame.descriptor;
    extras.contact_on = contact_shadows ? 1u : 0u;
    // The grass's shade, grown this frame (lit views).
    const float grass_strength = std::isfinite(frame.settings.grass_shade) ? std::clamp(frame.settings.grass_shade, 0.0f, 4.0f) : 1.0f;
    const bool grass = lit_view && m_grass_shaded && grass_strength > 0.0f;
    extras.grass = grass ? m_device.read_descriptor(m_grass_shade) : data.frame.descriptor;
    extras.grass_on = grass ? 1u : 0u;
    extras.grass_base_x = m_grass_base_x;
    extras.grass_base_z = m_grass_base_z;
    extras.grass_texel = m_grass_texel;
    extras.grass_strength = grass_strength;
    extras.grass_side = k_foliage_shade_side;
    extras.grass_reach = m_grass_reach;
    extras.occlusion = character_occlusion ? m_device.read_descriptor(m_occlusion) : data.frame.descriptor;
    extras.occlusion_on = character_occlusion ? 1u : 0u;
    extras.terrain_surface = terrain ? m_device.read_descriptor(m_terrain_surface) : data.frame.descriptor;
    extras.terrain_normal = terrain ? m_device.read_descriptor(m_terrain_normal) : data.frame.descriptor;
    extras.terrain_on = terrain ? 1u : 0u;
    if (!terrain && lit_view && frame.plain_ground && settings.grime && data.grime_seam) {
        // Plain ground: its look for what of it lies at the foot of things (no pass over the whole view for that).
        const auto word = [](float v) { return static_cast<u32>(std::lround((std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f) * 65535.0f)); };
        const TerrainLayer& g = *frame.plain_ground;
        extras.terrain_surface = word(g.base_color.x) | word(g.base_color.y) << 16u;
        extras.terrain_normal = word(g.base_color.z) | word(g.roughness) << 16u;
        extras.terrain_on = 2u;
    }
    extras.sample_groups = m_multisampled ? m_device.read_descriptor(m_sample_groups) : rhi::k_no_descriptor;
    extras.sample_vis = m_multisampled ? m_device.read_descriptor(m_vis_samples) : data.frame.descriptor;
    extras.lights = data.light_count != 0 ? data.lights.descriptor : data.frame.descriptor;
    extras.light_count = data.light_count;
    extras.light_offset = data.light_offset;
    extras.light_cluster_offset = data.light_cluster_offset;
    extras.light_entry_offset = data.light_entry_offset;
    extras.light_near = k_light_near;
    extras.light_scale = light_slice_scale();
    extras.light_shadow_offset = data.light_shadow_offset;
    const bool local_atlas = data.local_shadows != 0 && m_local_atlas.valid();
    extras.local_atlas = local_atlas ? m_device.read_descriptor(m_local_atlas) : data.frame.descriptor;
    extras.local_atlas_on = local_atlas ? 1u : 0u;
    extras.skin_looks = data.skin_look_count != 0 ? data.skin_looks.descriptor : data.frame.descriptor;
    extras.skin_looks_offset = data.skin_look_count != 0 ? data.skin_looks.offset : 0u;
    extras.skin_look_count = data.skin_look_count;
    extras.eye_looks = data.eye_look_count != 0 ? data.eye_looks.descriptor : data.frame.descriptor;
    extras.eye_looks_offset = data.eye_look_count != 0 ? data.eye_looks.offset : 0u;
    extras.eye_look_count = data.eye_look_count;
    extras.hair_card_looks = data.hair_card_look_count != 0 ? data.hair_card_looks.descriptor : data.frame.descriptor;
    extras.hair_card_looks_offset = data.hair_card_look_count != 0 ? data.hair_card_looks.offset : 0u;
    extras.hair_card_look_count = data.hair_card_look_count;
    extras.hair_grooms = data.hair_tiles ? data.hair.descriptor : data.frame.descriptor;
    extras.hair_grooms_offset = data.hair_tiles ? data.hair.offset : 0u;
    extras.hair_casters =
        data.hair_tiles ? std::min(static_cast<u32>(m_hair_plan->grooms.size()), k_hair_casters) : 0u;
    extras.hair_depth = data.hair_tiles ? m_device.read_descriptor(m_hair_shadow_depth) : data.frame.descriptor;
    extras.hair_opacity = data.hair_tiles ? m_device.read_descriptor(m_hair_shadow_opacity) : data.frame.descriptor;
    // A mirror: the world as the frame's reflector shows it, drawn and shaded first; the
    // reflector's own pixels then show that image.
    extras.planar = data.frame.descriptor;
    extras.planar_depth = data.frame.descriptor;
    // (What the water pass sees of the water, for the choice of a reflector: water_seen.)
    extras.water_seen = m_water_seen.valid() ? m_device.write_descriptor(m_water_seen) : data.frame.descriptor;
    extras.water_seen_on = (m_water_seen.valid() && frame.settings.water ? 1u : 0u) | ((frame.settings.water_parts_off & k_water_parts) << 8); // (bit 0: counted; from bit 8: the parts left out)
    // The shore map: a new one written into the texture not in use (three frames after the last at
    // the soonest: the frames still on the GPU read the other), then that one in use.
    extras.shore = data.frame.descriptor;
    m_stats.water_shore = false;
    {
        const WaterShoreInput& shore = frame.water_shore;
        const usize cells = static_cast<usize>(k_water_shore_cells) * k_water_shore_cells;
        if (shore.version == 0 || shore.levels.size() != cells || !frame.settings.water || !frame.settings.wet_shores) {
            m_shore_version = 0;
        } else if (shore.version != m_shore_version &&
                   (m_shore_written_frame == ~u64{0} || m_device.frames_completed() >= m_shore_written_frame + 3)) {
            const u32 next = m_shore_written_frame == ~u64{0} ? 0u : 1u - m_shore_live;
            if (!m_shore[next].valid()) {
                rhi::TextureDesc desc;
                desc.width = k_water_shore_cells;
                desc.height = k_water_shore_cells;
                desc.format = rhi::Format::r32_float;
                desc.usage = rhi::TextureUsage::sampled;
                desc.name = "water: shore map";
                m_shore[next] = m_device.create_texture(desc);
            }
            const std::span<const u8> bytes(reinterpret_cast<const u8*>(shore.levels.data()), shore.levels.size_bytes());
            if (m_shore[next].valid() && m_device.write_texture(m_shore[next], 0, 0, bytes)) {
                m_shore_live = next;
                m_shore_version = shore.version;
                m_shore_written_frame = m_device.frames_completed();
                m_shore_x = shore.origin_x;
                m_shore_z = shore.origin_z;
                m_shore_base = shore.base;
                const bool swash = std::isfinite(shore.sea_level) && std::isfinite(shore.swash) && shore.swash != 0.0f;
                m_shore_sea = swash ? shore.sea_level : 0.0;
                m_shore_swash = swash ? std::clamp(shore.swash, -100.0f, 10.0f) : 0.0f;
                m_shore_cell = std::clamp(std::isfinite(shore.cell) ? shore.cell : 1.0f, 0.01f, 1000.0f);
            }
        }
        if (m_shore_version != 0 && m_shore[m_shore_live].valid()) {
            const DVec3& eye = frame.view.position;
            extras.shore_on = 1u;
            extras.shore = m_device.read_descriptor(m_shore[m_shore_live]);
            extras.shore_x = static_cast<float>(m_shore_x - eye.x);
            extras.shore_z = static_cast<float>(m_shore_z - eye.z);
            extras.shore_cell = m_shore_cell;
            extras.shore_lift = static_cast<float>(eye.y - m_shore_base);
            // (As they were given with the map in use: a new map is not read for a few frames.)
            if (m_shore_swash != 0.0f) {
                extras.shore_sea = static_cast<float>(m_shore_sea - m_shore_base);
                extras.shore_swash = m_shore_swash;
            }
            m_stats.water_shore = true;
        }
    }
    if (m_mirror_drawn && shade_mirror(cmd, data, frame, push, extras, sky)) {
        const MirrorView& mirror = *m_mirror;
        extras.planar = m_device.read_descriptor(m_mirror_targets[m_mirror_set].radiance);
        extras.planar_on = mirror.water ? 2u : 1u;
        extras.planar_depth = m_device.read_descriptor(m_mirror_targets[m_mirror_set].depth);
        // (A sea rides its swell about the plane; a lake lies in it, and a river beside it must not take its image.)
        extras.planar_reach = m_mirror_sea ? 1.0f : 0.1f;
        extras.planar_far = mirror_reach(frame.settings, mirror.water);
        extras.planar_fade = mirror.fade;
        // (The image is drawn in the reflector's box alone: what water's waves may read of it.)
        const MirrorTargets& image = m_mirror_targets[m_mirror_set];
        extras.planar_box[0] = (static_cast<float>(m_mirror_box[0]) + 0.5f) / static_cast<float>(image.width);
        extras.planar_box[1] = (static_cast<float>(m_mirror_box[1]) + 0.5f) / static_cast<float>(image.height);
        extras.planar_box[2] = (static_cast<float>(m_mirror_box[0] + m_mirror_box[2]) - 0.5f) / static_cast<float>(image.width);
        extras.planar_box[3] = (static_cast<float>(m_mirror_box[1] + m_mirror_box[3]) - 0.5f) / static_cast<float>(image.height);
        set4(extras.planar_plane, mirror.normal, mirror.offset);
        set4(extras.planar_center, mirror.center, 0.0f);
        set4(extras.planar_across, mirror.across, 0.0f);
        set4(extras.planar_up, mirror.up, 0.0f);
        m_stats.planar_reflection = true;
        m_stats.planar_reflector = mirror.reflector;
        m_stats.planar_water = mirror.water;
    }
    // Bounce light in a pass of its own (the main view's alone: set after the mirror's shading,
    // which works its own out).
    const bool half_bounce = frame.settings.half_size_bounce && gi && lit_view && m_bounce_ready;
    extras.bounce = half_bounce ? m_device.read_descriptor(m_bounce_light) : data.frame.descriptor;
    // (And glass's under frost or snow, over it once shading is done: draw_glass.)
    m_glass_film_pass = half_bounce && m_glass_drawn && m_bounce_glass_pass.valid() && frame.settings.debug_view == DebugView::lit &&
                        frame.sky.on && (frame.sky.frost > 0.0f || frame.sky.snow_cover > 0.0f);
    extras.bounce_on = (half_bounce ? 1u : 0u) | (m_glass_film_pass ? 2u : 0u);
    m_stats.half_size_bounce = half_bounce;
    // The sun's shadows likewise (in the shadow views it hands on how its lookup went).
    // (No memory for its texture: the sun with no shadows on it, until the next size.)
    // (Where rain, snow or blown sand lies and something may shelter from it, how open each surface stands is found there
    // too, shadows or none: cs_sun_open. Not in the shadow views, which use all of the target.)
    const bool open_pass = sky && m_sky_params != nullptr && (m_sky_params->weather_flags & 6u) == 6u && lit_view && !shadow_view &&
                           frame.settings.debug_view != DebugView::lighting && m_sun_shadow.valid();
    const bool sun_pass = (m_shadows_on || open_pass) && lit_view && m_sun_shadow.valid();
    extras.sun = sun_pass ? m_device.read_descriptor(m_sun_shadow) : data.frame.descriptor;
    extras.sun_on = open_pass ? 2u : sun_pass ? 1u : 0u;
    m_stats.sun_pass = sun_pass;
    m_stats.open_pass = open_pass;
    // The far field's light likewise (cs_far).
    const bool far_pass = (extras.far_on & 1u) != 0u && m_far_light.valid();
    if (!far_pass) extras.far_on = 0u;
    extras.far_light = far_pass ? m_device.read_descriptor(m_far_light) : data.frame.descriptor;
    // Edge pixels' other surfaces in a pass of their own (resolve.slang's cs_edges): with the
    // own surface's sun and bounce light from their passes, where they ran, which it lends them.
    // Whatever is on: shading holds no shading of them (its shader's size, cmake/embed_file.cmake).
    if (!m_multisampled && m_edge_surfaces.valid()) {
        m_device.destroy(m_edge_surfaces); // (its memory back while multisampling is off)
        m_edge_surfaces = {};
    }
    // (Its list keeps a pixel's x and y in 14 bits each.)
    bool edge_pass = m_multisampled &&
                     m_width <= 16384 && m_height <= 16384 &&
                     m_edge_reset.valid() && m_edge_args.valid() && m_edge_shade.valid();
    if (edge_pass && !m_edge_surfaces.valid() && !m_edges_failed) {
        // Room for a surface a pixel up to 4.2 million (50 MB), for half the pixels from about 4K up
        // (a wood at 4K lists about one in three, more the fewer the pixels); near its end each
        // pixel's largest alone (cs_edge_args).
        const u32 pixels = m_width * m_height;
        m_edge_room = m_desc.edge_surfaces != 0
                          ? std::min(m_desc.edge_surfaces, pixels * 3)
                          : std::max({std::min(pixels, 1u << 22), pixels / 2, 1024u});
        rhi::BufferDesc desc;
        desc.size = gpu::edge_buffer_bytes(m_width, m_height, m_edge_room);
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "edge surfaces";
        m_edge_surfaces = m_device.create_buffer(desc);
        if (!m_edge_dispatch.valid()) {
            rhi::BufferDesc args;
            args.size = 16;
            args.usage = rhi::BufferUsage::shader_write | rhi::BufferUsage::indirect;
            args.name = "edge surfaces: dispatch";
            m_edge_dispatch = m_device.create_buffer(args);
        }
        m_edges_failed = !m_edge_surfaces.valid() || !m_edge_dispatch.valid();
        m_edges_new = true;
        if (m_edges_failed) {
            log_warning("render", "edge surfaces: no memory for their list; edges are not smoothed");
        }
    }
    edge_pass = edge_pass && !m_edges_failed && m_edge_surfaces.valid();
    extras.edges = edge_pass ? m_device.read_descriptor(m_edge_surfaces) : data.frame.descriptor;
    extras.edges_write = edge_pass ? m_device.write_descriptor(m_edge_surfaces) : 0u;
    extras.edge_on = edge_pass ? 1u : 0u;
    extras.edge_room = edge_pass ? m_edge_room : 0u;
    extras.edge_width = m_width;
    extras.edge_height = m_height;
    m_stats.edge_pass = edge_pass;
    m_stats.edge_room = edge_pass ? m_edge_room : 0u;
    const rhi::TransientMemory extras_memory = cmd.upload(bytes_of_one(extras));
    m_shading_extras = extras_memory; // the water's lighting too (this frame's)
    push.extras = extras_memory.data != nullptr ? extras_memory.descriptor : data.frame.descriptor;
    push.extras_offset = extras_memory.data != nullptr ? extras_memory.offset : 0u;
    if (extras_memory.data == nullptr) {
        return; // out of memory: the device is lost
    }
    if (m_glass_push == nullptr) m_glass_push = std::make_unique<gpu::ResolvePush>();
    *m_glass_push = push; // (draw_glass shades the glass's surfaces with the same)
    if (half_bounce) {
        // (resolve.slang's cs_bounce: shading's own push, its target in ps_glass's `behind`.)
        cmd.begin_timing("bounce light");
        cmd.barrier(m_bounce_light, rhi::ResourceState::shader_write);
        gpu::ResolvePush bounce = push;
        bounce.behind = m_device.write_descriptor(m_bounce_light);
        // (And the land's heights, for what lies under it: cs_bounce's `land`, in fields it does not read otherwise.)
        const rhi::TransientMemory land = land_heights(cmd, frame);
        const bool land_on = land.data != nullptr;
        bounce.background[0] = bounce.background[1] = bounce.background[3] = 0.0f;
        if (land_on) m_land_map->corner(frame.view.position, bounce.background[0], bounce.background[1]);
        bounce.background[2] = land_on ? 1.0f : 0.0f;
        bounce.depth = land_on ? land.descriptor : 0u;
        bounce.specular_aa = land_on ? land.offset : 0u;
        cmd.set_pipeline(m_bounce_pass);
        cmd.push(bounce);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        cmd.barrier(m_bounce_light, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    if (edge_pass) {
        // (cs_sun lists the edge pass's surfaces as it goes: its list's count empty before, once
        // when its buffer is new; after, cs_edge_args empties it for the next frame.)
        cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_write);
        if (m_edges_new) {
            gpu::ResolvePush reset = push;
            cmd.set_pipeline(m_edge_reset);
            cmd.push(reset);
            cmd.dispatch(1);
            cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_write);
            m_edges_new = false;
        }
    }
    if (sun_pass || edge_pass) {
        // (resolve.slang's cs_sun, or cs_sun_view in the shadow views, the same way; with the edge pass on, it lists the edge
        // pixels' other surfaces too, and does that alone where there are no shadows: extras.sun_on.)
        cmd.begin_timing(sun_pass ? "sun shadows" : "edge list");
        if (sun_pass) cmd.barrier(m_sun_shadow, rhi::ResourceState::shader_write);
        gpu::ResolvePush sun = push;
        sun.behind = sun_pass ? m_device.write_descriptor(m_sun_shadow) : 0u;
        cmd.set_pipeline(shadow_view ? m_sun_view_pass : open_pass ? m_sun_open_pass : m_sun_pass);
        cmd.push(sun);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        if (sun_pass) cmd.barrier(m_sun_shadow, rhi::ResourceState::shader_read);
        if (edge_pass) cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_write); // (its list done)
        cmd.end_timing();
    }
    // The light in the air (fog_light.slang), which shading's fog reads: from the sun's
    // shadows and the lamps, as shading has them.
    if (sky && m_air_light_on) {
        cmd.begin_timing("air light");
        gpu::FogLightPush air{};
        air.frame = data.frame.descriptor;
        air.frame_offset = data.frame.offset;
        air.extras = extras_memory.descriptor;
        air.extras_offset = extras_memory.offset;
        air.dust = air_dust_of(frame.settings);
        const Vec3 sun_light = frame.lighting.sun_light;
        air.sun_on = sun_light.x > 0.0f || sun_light.y > 0.0f || sun_light.z > 0.0f ? 1u : 0u;
        air.depth = m_device.read_descriptor(m_depth);
        air.land = data.frame.descriptor; // (not read with land_on 0)
        if (m_sky_params != nullptr && m_sky_params->under[0] > 0.0f) {
            const rhi::TransientMemory land = land_heights(cmd, frame);
            if (land.data != nullptr) {
                air.land = land.descriptor;
                air.land_offset = land.offset;
                m_land_map->corner(frame.view.position, air.land_x, air.land_z);
                air.land_on = 1;
            }
        }
        static_assert(k_max_glow_lights == 512, "fog_light.slang's k_most_glows");
        air.glows = data.frame.descriptor; // (not read with glow_count 0)
        if (!m_glow_lights->lights().empty()) {
            bin_lights(m_glow_lights->lights(), frame.view, aspect, frustum, *m_glow_bins);
            const usize light_bytes = m_glow_bins->lights.size() * sizeof(gpu::Light);
            const usize cluster_bytes = m_glow_bins->clusters.size() * 4;
            const rhi::TransientMemory glows =
                m_glow_bins->lights.empty()
                    ? rhi::TransientMemory{}
                    : cmd.allocate(static_cast<u32>(light_bytes + cluster_bytes + std::max<usize>(m_glow_bins->entries.size(), 1) * 4));
            if (glows.data != nullptr) {
                std::memcpy(glows.data, m_glow_bins->lights.data(), light_bytes);
                std::memcpy(glows.data + light_bytes, m_glow_bins->clusters.data(), cluster_bytes);
                std::memcpy(glows.data + light_bytes + cluster_bytes, m_glow_bins->entries.data(), m_glow_bins->entries.size() * 4);
                air.glows = glows.descriptor;
                air.glow_count = static_cast<u32>(m_glow_bins->lights.size());
                air.glow_offset = glows.offset;
                air.glow_cluster_offset = glows.offset + static_cast<u32>(light_bytes);
                air.glow_entry_offset = air.glow_cluster_offset + static_cast<u32>(cluster_bytes);
            }
        }
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_air_light, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_air_light_pass);
        air.target = m_device.write_descriptor(m_air_light);
        cmd.push(air);
        cmd.dispatch((k_fog_light_width + 7) / 8, (k_fog_light_height + 7) / 8);
        cmd.barrier(m_air_light, rhi::ResourceState::shader_read);
        cmd.end_timing();
        m_stats.air_light = true;
    }
    if (far_pass) {
        // (resolve.slang's cs_far: shading's own push, its target in ps_glass's `behind`. After the
        // air light, before what reads it: the edge pass, shading and glass.)
        cmd.begin_timing("far field");
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_far_light, rhi::ResourceState::shader_write);
        gpu::ResolvePush far = push;
        far.behind = m_device.write_descriptor(m_far_light);
        far.depth = m_device.read_descriptor(m_depth);
        cmd.set_pipeline(m_far_pass);
        cmd.push(far);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        cmd.barrier(m_far_light, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    // (After the air light: the others' fog and light shafts are this frame's, as the own surface's.)
    if (edge_pass) {
        // (resolve.slang's cs_edge_args and cs_edges, on the list cs_sun made: shading's own
        // push; the dispatch's arguments in ps_glass's `behind`.)
        cmd.begin_timing("edge surfaces");
        cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_write);
        cmd.barrier(m_edge_dispatch, rhi::ResourceState::shader_write);
        gpu::ResolvePush edges = push;
        edges.behind = m_device.write_descriptor(m_edge_dispatch);
        cmd.set_pipeline(m_edge_args);
        cmd.push(edges);
        cmd.dispatch(1);
        cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_write);
        cmd.barrier(m_edge_dispatch, rhi::ResourceState::indirect_argument);
        cmd.set_pipeline(m_edge_shade);
        cmd.push(edges);
        cmd.dispatch_indirect(m_edge_dispatch, 0);
        cmd.barrier(m_edge_surfaces, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    cmd.begin_timing("shading"); // (after the mirror's own)
    cmd.begin_render_pass(pass);
    // (Skin, eyes and hair cards are in one of the two shaders alone, for the squares they may be in. Not
    // in a draw over the other's that leaves its pixels: 4K full of people took 3 ms more so.)
    const auto shade = [&](rhi::PipelineHandle pipeline, const std::vector<std::array<u32, 4>>& rects) {
        if (rects.empty()) return;
        cmd.set_pipeline(pipeline);
        cmd.push(push);
        for (const ScreenCells::Rect& r : rects) {
            cmd.set_scissor(r[0], r[1], r[2], r[3]);
            cmd.draw(3);
            ++m_stats.draws;
        }
    };
    shade(screen_reflections ? (spread ? m_resolve_spread : m_resolve) : (spread ? m_resolve_direct_spread : m_resolve_direct), m_plain_rects);
    shade(screen_reflections ? (spread ? m_people_spread : m_people) : (spread ? m_people_direct_spread : m_people_direct), m_people_rects);
    cmd.end_render_pass();
    // (With glass to come, after it: glass's textures are asked for by its own pass.)
    const bool glass_feedback = feedback && m_glass_drawn && frame.settings.debug_view == DebugView::lit;
    const auto read_feedback = [&] {
        // Read back once the GPU is done (read_texture_feedback), with which
        // textures each material had.
        const u64 frame_index = m_device.frames_completed();
        const u32 slot = static_cast<u32>(frame_index % 3);
        cmd.barrier(m_feedback, rhi::ResourceState::copy_source);
        cmd.copy_buffer(m_feedback_readback[slot], 0, m_feedback, 0, u64{m_feedback_count} * 4);
        m_feedback_frame[slot] = frame_index;
        std::swap(m_feedback_materials[slot], m_feedback_now);
    };
    if (feedback && !glass_feedback) read_feedback();
    cmd.end_timing();
    // The skin's light spread, then added to the rest: m_subsurface[0]
    // stands for the radiance from here on.
    rhi::TextureHandle radiance = m_radiance;
    if (spread) {
        spread_skin(cmd, data, spread_kernel);
        radiance = m_subsurface[0];
    }
    m_stats.subsurface_scattering = radiance == m_subsurface[0];
    if (near_light) add_near_light(cmd, data, settings, radiance);
    if (screen_reflections) {
        // Screen reflections from this frame's radiance (timed apart from
        // shading, so the light's cost can be read pass by pass).
        cmd.begin_timing("screen reflections");
        cmd.barrier(radiance, rhi::ResourceState::shader_read);
        cmd.barrier(m_gloss, rhi::ResourceState::shader_read);
        cmd.barrier(m_fallback, rhi::ResourceState::shader_read);
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        gpu::ReflectPush reflect{};
        if (glossy_reflections) {
            // The light halved six times (bloom's pass and its targets, which it fills again later:
            // lit texels only, without its cap on the brightest), for rougher surfaces' reflections.
            gpu::PostPush down{};
            down.frame = data.frame.descriptor;
            down.frame_offset = data.frame.offset;
            rhi::TextureHandle from = radiance;
            for (u32 i = 0; i < m_bloom_first + k_bloom_levels; ++i) {
                cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_write);
                cmd.set_pipeline(m_bloom_down);
                down.source = m_device.read_descriptor(from);
                down.target = m_device.write_descriptor(m_bloom_downs[i]);
                down.width = m_bloom_width[i];
                down.height = m_bloom_height[i];
                down.flags = i == 0 ? 9u : 0u;
                cmd.push(down);
                cmd.dispatch((down.width + 7) / 8, (down.height + 7) / 8);
                cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_read);
                from = m_bloom_downs[i];
                if (i >= m_bloom_first) reflect.levels[i - m_bloom_first] = m_device.read_descriptor(m_bloom_downs[i]);
            }
            static_assert(std::size(reflect.levels) == k_bloom_levels);
            reflect.blur = k_bloom_levels;
            reflect.first = m_bloom_first;
        }
        rhi::RenderPassDesc finish;
        // Cleared all the same: defined where no draw is recorded (the null device).
        finish.colors[0] = {m_scene, rhi::LoadOp::clear, {bg.x, bg.y, bg.z, 0.0f}};
        cmd.begin_render_pass(finish);
        cmd.set_pipeline(m_reflect);
        reflect.frame = data.frame.descriptor;
        reflect.frame_offset = data.frame.offset;
        reflect.radiance = m_device.read_descriptor(radiance);
        reflect.gloss = m_device.read_descriptor(m_gloss);
        reflect.fallback = m_device.read_descriptor(m_fallback);
        reflect.depth = m_device.read_descriptor(m_depth);
        reflect.on = 1;
        cmd.push(reflect);
        cmd.draw(3);
        ++m_stats.post_draws;
        cmd.end_render_pass();
        cmd.end_timing();
    }
    rhi::TextureHandle exposed = screen_reflections ? m_scene : radiance;
    // Hair before water and particles (the lit view only): they draw over
    // and behind it by the depth it leaves.
    if (frame.settings.debug_view == DebugView::lit && frame.settings.hair && !frame.hair.empty()) {
        exposed = draw_hair(cmd, data, frame, exposed);
    }
    // Water in the lit view only (the light alone shows the scene's light, not the water's own colour).
    if (frame.settings.debug_view == DebugView::lit && frame.settings.water) exposed = draw_water(cmd, data, frame, exposed);
    // Glass over the solid world, hair and water (the lit view only); particles then go over it.
    if (m_glass_drawn) exposed = draw_glass(cmd, data, frame, exposed);
    if (glass_feedback) read_feedback();
    // Particles over it all (the lit view only, like water).
    if (frame.settings.debug_view == DebugView::lit && frame.settings.particles) {
        exposed = draw_particles(cmd, data, frame, exposed);
    }
    post(cmd, data, frame, exposed, shaded, lit_view);
    m_stats.reflections = voxel_reflections;
    m_stats.screen_reflections = screen_reflections;
    m_stats.glossy_reflections = glossy_reflections;
    if (shadows) {
        // What shading asked for, read back once the GPU is done with it.
        const u64 frame_index = m_device.frames_completed();
        const u32 slot = static_cast<u32>(frame_index % 3);
        cmd.barrier(m_shadow_requests, rhi::ResourceState::copy_source);
        cmd.copy_buffer(m_shadow_readback[slot], 0, m_shadow_requests, 0,
                        u64{m_shadows->levels()} * (ShadowPages::k_slots / 8));
        m_shadow_readback_frame[slot] = frame_index;
        m_shadow_readback_windows[slot] = m_shadows->windows();
    }
    if (antialias) {
        cmd.begin_timing("anti-aliasing");
        smaa(cmd, target, on_screen(bg));
        cmd.end_timing();
    }
    if (shrinks) {
        shrink(cmd, shown, on_screen(bg));
    }
    finish_stats(data);
    mark(CpuSection::shading);
}

rhi::TextureHandle Renderer::draw_glass(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                        rhi::TextureHandle light) {
    if (frame.settings.debug_view != DebugView::lit || m_glass_push == nullptr || m_shading_extras.data == nullptr) {
        return light;
    }
    if (!m_glass_light.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        desc.name = "light with glass";
        m_glass_light = m_device.create_texture(desc);
        if (!m_glass_light.valid()) return light; // out of memory: no glass this frame
    }
    cmd.begin_timing("glass");
    cmd.barrier(light, rhi::ResourceState::shader_read);
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    cmd.barrier(m_glass_vis, rhi::ResourceState::shader_read);
    // One draw over the screen: the light as it is, and where glass is nearest, the glass over it.
    gpu::ResolvePush push = *m_glass_push;
    push.vis = m_device.read_descriptor(m_glass_vis);
    m_stats.glass_film_pass = m_glass_film_pass;
    if (m_glass_film_pass) {
        // (resolve.slang's cs_bounce_glass, into the frame's own bounce light: every reader of that is done.)
        cmd.barrier(m_bounce_light, rhi::ResourceState::shader_write);
        gpu::ResolvePush film = push;
        film.behind = m_device.write_descriptor(m_bounce_light);
        film.background[0] = film.background[1] = film.background[2] = film.background[3] = 0.0f; // (no land: `land.on`)
        film.depth = 0u;
        film.specular_aa = 0u;
        cmd.set_pipeline(m_bounce_glass_pass);
        cmd.push(film);
        cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
        cmd.barrier(m_bounce_light, rhi::ResourceState::shader_read);
    }
    push.far_vis = rhi::k_no_descriptor;
    if (m_glass_far_drawn) {
        cmd.barrier(m_glass_far_vis, rhi::ResourceState::shader_read);
        push.far_vis = m_device.read_descriptor(m_glass_far_vis);
    }
    m_stats.glass_back_walls = m_glass_far_drawn;
    push.behind = m_device.read_descriptor(light);
    push.depth = m_device.read_descriptor(m_depth);
    push.tile_columns = 0; // no decals on glass
    // (Its surfaces are lit as shading's were, by this frame's extras, but with no screen images of
    // them: ambient occlusion, contact shadows and the rest are the solid world's.)
    rhi::RenderPassDesc pass;
    pass.colors[0] = {m_glass_light, rhi::LoadOp::discard, {0.0f, 0.0f, 0.0f, 0.0f}}; // every pixel is written
    cmd.begin_render_pass(pass);
    cmd.set_pipeline(m_glass);
    cmd.push(push);
    cmd.draw(3);
    m_stats.post_draws += 1;
    cmd.end_render_pass();
    cmd.end_timing();
    m_stats.glass = true;
    static_cast<void>(data);
    return m_glass_light;
}

// The chop's fields for this frame's seas: new ones (WaterChopInput::version) written into the textures
// not read for longest (three sets in turn: the frames still on the GPU read the others), then where
// they are and how they lie about the camera. `out.on` 0: no chop this frame.
// A chop field into its texture with its smaller levels, each the mean of the four samples over it (far off
// the waves average out).
bool Renderer::write_chop_levels(rhi::TextureHandle t, std::span<const float> from) {
    const usize floats = static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4;
    const std::span<const u8> bytes(reinterpret_cast<const u8*>(from.data()), from.size_bytes());
    bool written = m_device.write_texture(t, 0, 0, bytes);
    const float* above = from.data();
    u32 side = k_water_chop_size;
    usize at = 0;
    m_chop_levels.resize(floats / 3 + 8);
    for (u32 mip = 1; written && side > 1; ++mip) {
        const u32 half = side / 2;
        float* out_level = m_chop_levels.data() + at;
        for (u32 j = 0; j < half; ++j) {
            for (u32 i = 0; i < half; ++i) {
                const float* a = above + (static_cast<usize>(2 * j) * side + 2 * i) * 4;
                const float* b = a + static_cast<usize>(side) * 4;
                float* o = out_level + (static_cast<usize>(j) * half + i) * 4;
                for (u32 k = 0; k < 4; ++k) o[k] = 0.25f * (a[k] + a[k + 4] + b[k] + b[k + 4]);
            }
        }
        const std::span<const u8> level(reinterpret_cast<const u8*>(out_level), static_cast<usize>(half) * half * 4 * sizeof(float));
        written = m_device.write_texture(t, mip, 0, level);
        above = out_level;
        at += static_cast<usize>(half) * half * 4;
        side = half;
    }
    return written;
}

// The waves of what moves in the water (FrameInput::water_wakes) into `out`. Their textures are made with the
// first water drawn, not when something first goes in it.
void Renderer::water_wakes(const FrameInput& frame, gpu::WaterChop& out) {
    if (!(frame.settings.water && frame.settings.water_wakes)) return;
    for (auto& set : m_wakes) {
        for (rhi::TextureHandle& t : set) {
            if (t.valid()) continue;
            rhi::TextureDesc desc;
            desc.width = k_water_wake_size;
            desc.height = k_water_wake_size;
            desc.format = rhi::Format::rgba16_float;
            desc.usage = rhi::TextureUsage::sampled;
            desc.mips = rhi::full_mip_count(k_water_wake_size, k_water_wake_size);
            desc.name = "water: wakes";
            t = m_device.create_texture(desc);
            if (!t.valid()) return;
        }
    }
    const WaterWakesInput& in = frame.water_wakes;
    bool sound = in.version != 0 && std::isfinite(in.centre_x) && std::isfinite(in.centre_z);
    for (u32 f = 0; sound && f < k_water_wake_fields; ++f) {
        sound = in.field[f].size() == usize{k_water_wake_samples} * 4 && std::isfinite(in.sides[f]) && in.sides[f] > 0.001f && in.sides[f] < 1e5f;
    }
    if (!sound) return;
    if (in.version != m_wakes_version) {
        const u32 next = m_wakes_version == 0 ? 0u : (m_wakes_live + 1u) % 3u;
        for (u32 f = 0; f < k_water_wake_fields; ++f) {
            const std::span<const u8> bytes(reinterpret_cast<const u8*>(in.field[f].data()), in.field[f].size_bytes());
            usize from = 0;
            for (u32 side = k_water_wake_size, mip = 0; side > 0; side /= 2, ++mip) {
                const usize count = static_cast<usize>(side) * side * 4 * sizeof(u16);
                // (Not taken: none drawn this frame, for the squares stand elsewhere than those last written.)
                if (!m_device.write_texture(m_wakes[next][f], mip, 0, bytes.subspan(from, count))) return;
                from += count;
            }
        }
        m_wakes_live = next;
        m_wakes_version = in.version;
    }
    for (u32 f = 0; f < k_water_wake_fields; ++f) {
        const double side = in.sides[f];
        out.wake[f] = m_device.read_descriptor(m_wakes[m_wakes_live][f]);
        out.wake_side[f] = in.sides[f];
        out.wake_at_x[f] = static_cast<float>(frame.view.position.x - std::floor(frame.view.position.x / side) * side);
        out.wake_at_z[f] = static_cast<float>(frame.view.position.z - std::floor(frame.view.position.z / side) * side);
    }
    out.wake_centre[0] = static_cast<float>(in.centre_x - frame.view.position.x);
    out.wake_centre[1] = static_cast<float>(in.centre_z - frame.view.position.z);
    out.on |= 32u;
}

// The ripples' fields (FrameInput::water_ripples) into `out`: written once, read from then on.
void Renderer::water_ripples(const FrameInput& frame, gpu::WaterChop& out) {
    if (!(frame.settings.water && frame.settings.water_ripples)) return;
    if (!m_ripples_in) {
        const WaterRipplesInput& in = frame.water_ripples;
        const usize floats = static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4;
        for (u32 r = 0; r < k_water_ripple_fields; ++r) {
            if (in.lean[r].size() != floats || !std::isfinite(in.tiles[r]) || !(in.tiles[r] > 0.001f) || !(in.tiles[r] < 1e5f)) return;
        }
        bool written = true;
        for (u32 r = 0; r < k_water_ripple_fields; ++r) {
            if (!m_ripples[r].valid()) {
                rhi::TextureDesc desc;
                desc.width = k_water_chop_size;
                desc.height = k_water_chop_size;
                desc.format = rhi::Format::rgba32_float;
                desc.usage = rhi::TextureUsage::sampled;
                desc.mips = rhi::full_mip_count(k_water_chop_size, k_water_chop_size);
                desc.name = "water: ripples";
                m_ripples[r] = m_device.create_texture(desc);
            }
            written = m_ripples[r].valid() && write_chop_levels(m_ripples[r], in.lean[r]) && written;
        }
        if (!written) return; // (asked again next frame)
        m_ripples_in = true;
        m_ripple_tiles = in.tiles;
    }
    for (u32 r = 0; r < k_water_ripple_fields; ++r) {
        const double tile = m_ripple_tiles[r];
        out.ripple[r] = m_device.read_descriptor(m_ripples[r]);
        out.ripple_tile[r] = m_ripple_tiles[r];
        out.ripple_at_x[r] = static_cast<float>(frame.view.position.x - std::floor(frame.view.position.x / tile) * tile);
        out.ripple_at_z[r] = static_cast<float>(frame.view.position.z - std::floor(frame.view.position.z / tile) * tile);
    }
    out.on |= 2u;
}

namespace embedded {
std::span<const u8> water_foam_sea();   // (generated: engine/render/CMakeLists.txt)
std::span<const u8> water_foam_river();
} // namespace embedded

namespace {
// How far the foam's pattern reaches before it repeats, metres.
constexpr float k_foam_pattern_tile = 4.0f;

// The pattern foam is drawn through, a square that tiles (k_water_chop_size a side, four floats a sample):
// cells like a froth's bubbles, from the distances to the nearest and second nearest of points scattered
// one to a cell of a grid (wrapped). x: the lace, bright along the cells' walls (what is left of foam as it
// thins); y: the froth's body, darker toward the walls of finer cells (thick foam is not one flat white);
// z: a coarser lace (cells two and a half times the size), for the foam's larger tears.
// Both laces are bent, uneven in width and torn (lace_of below).
std::vector<float> foam_pattern() {
    const u32 n = k_water_chop_size;
    std::vector<float> out(static_cast<usize>(n) * n * 4);
    const auto unit = [](u32 x, u32 y, u32 seed) {
        u32 h = x * 0x8da6b343u ^ y * 0xd8163841u ^ seed * 0xcb1ab31fu;
        h ^= h >> 15;
        h *= 0x2c1b3c6du;
        h ^= h >> 12;
        h *= 0x297a2d39u;
        h ^= h >> 15;
        return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
    };
    // The nearest and second nearest points' distances at (u, v) of the square, in cells of a grid `cells` a side.
    const auto nearest = [&unit](float u, float v, u32 cells, u32 seed, float& first, float& second) {
        const float x = u * static_cast<float>(cells);
        const float y = v * static_cast<float>(cells);
        const int cx = static_cast<int>(std::floor(x));
        const int cy = static_cast<int>(std::floor(y));
        first = 9.0f;
        second = 9.0f;
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                const int gx = cx + i;
                const int gy = cy + j;
                const u32 wx = static_cast<u32>((gx % static_cast<int>(cells) + static_cast<int>(cells)) % static_cast<int>(cells));
                const u32 wy = static_cast<u32>((gy % static_cast<int>(cells) + static_cast<int>(cells)) % static_cast<int>(cells));
                const float px = static_cast<float>(gx) + 0.1f + 0.8f * unit(wx, wy, seed);
                const float py = static_cast<float>(gy) + 0.1f + 0.8f * unit(wx, wy, seed + 1u);
                const float d = std::sqrt((px - x) * (px - x) + (py - y) * (py - y));
                if (d < first) {
                    second = first;
                    first = d;
                } else if (d < second) {
                    second = d;
                }
            }
        }
    };
    const auto ramp = [](float from, float to, float x) {
        const float t = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    // Smooth noise over the square, `cells` a side (wrapped), 0 to 1. (u, v from 0 to 1 only.)
    const auto noise = [&unit](float u, float v, u32 cells, u32 seed) {
        const float x = u * static_cast<float>(cells);
        const float y = v * static_cast<float>(cells);
        const float fx0 = std::floor(x);
        const float fy0 = std::floor(y);
        const u32 x0 = static_cast<u32>(fx0) % cells;
        const u32 y0 = static_cast<u32>(fy0) % cells;
        const u32 x1 = (x0 + 1u) % cells;
        const u32 y1 = (y0 + 1u) % cells;
        float fx = x - fx0;
        float fy = y - fy0;
        fx = fx * fx * (3.0f - 2.0f * fx);
        fy = fy * fy * (3.0f - 2.0f * fy);
        const float low = unit(x0, y0, seed) + (unit(x1, y0, seed) - unit(x0, y0, seed)) * fx;
        const float high = unit(x0, y1, seed) + (unit(x1, y1, seed) - unit(x0, y1, seed)) * fx;
        return low + (high - low) * fy;
    };
    // A lace of `cells` cells a side at (u, v). A plain net of cells' walls is straight lines of one width,
    // which reads as wire netting, not foam: so the place read is pushed about by noise (the walls bend),
    // the walls' width wanders from hair thin to broad, and noise takes stretches of them away (foam's
    // lace is torn, with strands ending in nothing).
    const auto lace_of = [&](float u, float v, u32 cells, u32 seed, float bend, float thin, float broad) {
        const u32 coarse_cells = std::max(2u, cells / 2u);
        const float per = bend / static_cast<float>(cells);
        const float du = per * ((noise(u, v, coarse_cells, seed + 50u) - 0.5f) * 2.0f +
                                (noise(u, v, coarse_cells * 3u, seed + 52u) - 0.5f) * 0.7f);
        const float dv = per * ((noise(u, v, coarse_cells, seed + 51u) - 0.5f) * 2.0f +
                                (noise(u, v, coarse_cells * 3u, seed + 53u) - 0.5f) * 0.7f);
        const float uu = u + du - std::floor(u + du);
        const float vv = v + dv - std::floor(v + dv);
        float a = 0.0f, b = 0.0f;
        nearest(uu, vv, cells, seed, a, b);
        const float width = noise(u, v, coarse_cells, seed + 60u);
        const float kept = ramp(0.25f, 0.5f, noise(u, v, coarse_cells + 2u, seed + 61u) + 0.25f * width);
        // (Torn stretches thin to a third, not to nothing, and the walls are broad enough that the lace's
        // mean stays near the plain net's, about a quarter: the shader's gains and the far levels' even
        // share were set by that.)
        return (1.0f - ramp(0.015f, thin + broad * width, b - a)) * (0.3f + 0.7f * kept);
    };
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(n);
            const float v = (static_cast<float>(j) + 0.5f) / static_cast<float>(n);
            float a = 0.0f, b = 0.0f;
            const float lace = lace_of(u, v, 10u, 11u, 0.45f, 0.09f, 0.27f);
            // (The body's cells are bent too, and their walls shallow: straight and dark, thick foam read
            // as cracked paving from close above, PC water_ocean21.)
            const float bend = 0.5f / 23.0f;
            const float bu = u + bend * ((noise(u, v, 11u, 123u) - 0.5f) * 2.0f + (noise(u, v, 33u, 125u) - 0.5f) * 0.7f);
            const float bv = v + bend * ((noise(u, v, 11u, 124u) - 0.5f) * 2.0f + (noise(u, v, 33u, 126u) - 0.5f) * 0.7f);
            nearest(bu, bv, 23u, 23u, a, b);
            const float body = 0.72f + 0.28f * ramp(0.0f, 0.3f, b - a) * (0.6f + 0.4f * noise(u, v, 9u, 127u));
            const float coarse = lace_of(u, v, 4u, 37u, 0.5f, 0.1f, 0.28f);
            float* o = out.data() + (static_cast<usize>(j) * n + i) * 4;
            o[0] = lace;
            o[1] = body;
            o[2] = coarse;
            o[3] = 1.0f;
        }
    }
    return out;
}

const std::shared_future<std::vector<float>>& foam_pattern_made() {
    static const std::shared_future<std::vector<float>> made = std::async(std::launch::async, foam_pattern).share();
    return made;
}

} // namespace

// (src/foam_pictures.h.)
std::vector<float> foam_pictures() {
    const u32 n = k_foam_pictures_size;
    const std::span<const u8> sea = embedded::water_foam_sea();
    const std::span<const u8> river = embedded::water_foam_river();
    if (sea.size() != static_cast<usize>(n) * n || river.size() != static_cast<usize>(n) * n) return {};
    std::vector<float> out(static_cast<usize>(n) * n * 4);
    const std::shared_future<std::vector<float>> held = foam_pattern_made();
    const std::vector<float>& pattern = held.get();
    const u32 m = k_water_chop_size;
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            // (The pattern's sample centres: (k + 0.5) / m.)
            const float x = (static_cast<float>(i) + 0.5f) * static_cast<float>(m) / static_cast<float>(n) - 0.5f;
            const float y = (static_cast<float>(j) + 0.5f) * static_cast<float>(m) / static_cast<float>(n) - 0.5f;
            const float fx = std::floor(x), fy = std::floor(y);
            const u32 x0 = static_cast<u32>(static_cast<int>(fx) + static_cast<int>(m)) % m, x1 = (x0 + 1u) % m;
            const u32 y0 = static_cast<u32>(static_cast<int>(fy) + static_cast<int>(m)) % m, y1 = (y0 + 1u) % m;
            const auto body = [&pattern](u32 px, u32 py) { return pattern[(static_cast<usize>(py) * k_water_chop_size + px) * 4 + 1]; };
            const float low = body(x0, y0) + (body(x1, y0) - body(x0, y0)) * (x - fx);
            const float high = body(x0, y1) + (body(x1, y1) - body(x0, y1)) * (x - fx);
            float* o = out.data() + (static_cast<usize>(j) * n + i) * 4;
            o[0] = static_cast<float>(sea[static_cast<usize>(j) * n + i]) * (1.0f / 255.0f);
            o[1] = low + (high - low) * (y - fy);
            o[2] = static_cast<float>(river[static_cast<usize>(i) * n + j]) * (1.0f / 255.0f);
            o[3] = 1.0f;
        }
    }
    return out;
}

namespace {
// A square of four floats a sample, `size` a side, as the bytes written: it and its smaller levels after it,
// each half the last a side down to one sample (its samples' means, taken before they are rounded to bytes).
std::vector<u8> foam_levels(std::vector<float> level, u32 size) {
    std::vector<u8> out;
    if (level.size() != static_cast<usize>(size) * size * 4) return out;
    for (u32 side = size; side > 0; side /= 2) {
        const usize count = static_cast<usize>(side) * side * 4;
        const usize from = out.size();
        out.resize(from + count);
        for (usize i = 0; i < count; ++i) out[from + i] = static_cast<u8>(std::clamp(level[i], 0.0f, 1.0f) * 255.0f + 0.5f);
        // (The next level's in place: each of its samples is written after the four it is the mean of are read.)
        for (u32 j = 0; j < side / 2; ++j) {
            for (u32 i = 0; i < side / 2; ++i) {
                const usize a = (static_cast<usize>(2 * j) * side + 2 * i) * 4, b = a + static_cast<usize>(side) * 4;
                const usize o = (static_cast<usize>(j) * (side / 2) + i) * 4;
                for (usize k = 0; k < 4; ++k) level[o + k] = 0.25f * (level[a + k] + level[a + k + 4] + level[b + k] + level[b + k + 4]);
            }
        }
    }
    return out;
}

// Both as written, worked out off the frame (begun with the renderer). The pictures' is empty if a build's
// pictures are not whole: the pattern is drawn then.
// (Each begins the pattern's first, so that is the last of them taken down when the program ends: a task
// still reading it then would read what was freed.)
const std::shared_future<std::vector<u8>>& foam_levels_made(u32 which) {
    foam_pattern_made();
    static const std::shared_future<std::vector<u8>> made[2] = {
        std::async(std::launch::async, [] { return foam_levels(foam_pattern_made().get(), k_water_chop_size); }).share(),
        std::async(std::launch::async, [] { return foam_levels(foam_pictures(), k_foam_pictures_size); }).share(),
    };
    return made[which];
}
} // namespace

// The foam's pattern into `out`: written once (the first frame water is drawn), read from then on. Both of
// them, the pattern worked out and the pictures', so that changing RenderSettings::water_foam_pictures makes
// and writes nothing; each as bytes worked out off the frame, so the frame only hands them over. The pictures
// not in (a write refused, asked again next frame; a build without them): the pattern.
void Renderer::water_foam_pattern(const FrameInput& frame, gpu::WaterChop& out) {
    if (!frame.settings.water) return;
    const auto written = [this](rhi::TextureHandle& texture, u32 which, u32 size, const char* name) {
        if (!texture.valid()) {
            rhi::TextureDesc desc;
            desc.width = size;
            desc.height = size;
            desc.format = rhi::Format::rgba8_unorm; // (0 to 1, and read several times a pixel of foam: the cheapest to filter)
            desc.usage = rhi::TextureUsage::sampled;
            desc.mips = rhi::full_mip_count(size, size);
            desc.name = name;
            texture = m_device.create_texture(desc);
        }
        if (!texture.valid()) return false;
        const std::vector<u8>& bytes = foam_levels_made(which).get(); // (long since made: begun with the renderer)
        if (bytes.empty()) return false;
        usize from = 0;
        for (u32 side = size, mip = 0; side > 0; side /= 2, ++mip) {
            const usize count = static_cast<usize>(side) * side * 4;
            if (!m_device.write_texture(texture, mip, 0, std::span<const u8>(bytes.data() + from, count))) return false;
            from += count;
        }
        return true;
    };
    if (!m_foam_pattern_in) m_foam_pattern_in = written(m_foam_pattern, 0, k_water_chop_size, "water: foam pattern");
    if (!m_foam_pictures_in && !m_foam_pictures_none) {
        m_foam_pictures_in = written(m_foam_pictures, 1, k_foam_pictures_size, "water: foam pictures");
        // (No pictures in this build: not asked for again.)
        m_foam_pictures_none = !m_foam_pictures_in && m_foam_pictures.valid() && foam_levels_made(1).get().empty();
    }
    const bool pictures = frame.settings.water_foam_pictures && m_foam_pictures_in;
    if (!pictures && !m_foam_pattern_in) return;
    out.foam = m_device.read_descriptor(pictures ? m_foam_pictures : m_foam_pattern);
    out.foam_tile = k_foam_pattern_tile;
    out.on |= pictures ? 4u | 16u : 4u;
}

namespace {
// The sea ice's pictures (sea_ice.h) with their smaller levels, begun on a thread of their own the first time a
// renderer is made (they take some tenths of a second), once for the process. Null while they are being made.
const std::vector<u8>* sea_ice_made(u32 picture) {
    static const std::array<std::shared_future<std::vector<u8>>, 2> made = {
        std::async(std::launch::async, [] { return sea_ice_levels(sea_ice_floes()); }).share(),
        std::async(std::launch::async, [] { return sea_ice_levels(sea_ice_cakes()); }).share()};
    const std::shared_future<std::vector<u8>>& one = made[picture];
    return one.wait_for(std::chrono::seconds(0)) == std::future_status::ready ? &one.get() : nullptr;
}
} // namespace

// The sea ice's pattern into `out`: its textures made with the first sea drawn (long before most freeze: none
// is made as a sea freezes), one written a frame once its picture is ready; a sea is drawn open until both are.
void Renderer::water_sea_ice(const FrameInput& frame, gpu::WaterChop& out) {
    if (!frame.settings.water || frame.seas.empty()) return;
    if (m_sea_ice_in < 2) {
        for (rhi::TextureHandle& t : m_sea_ice) {
            if (t.valid()) continue;
            rhi::TextureDesc desc;
            desc.width = k_sea_ice_size;
            desc.height = k_sea_ice_size;
            desc.format = rhi::Format::rgba8_unorm;
            desc.usage = rhi::TextureUsage::sampled;
            desc.mips = rhi::full_mip_count(k_sea_ice_size, k_sea_ice_size);
            desc.name = "water: sea ice pattern";
            t = m_device.create_texture(desc);
            if (!t.valid()) return;
        }
        const std::vector<u8>* made = sea_ice_made(m_sea_ice_in);
        if (made == nullptr) return;
        usize from = 0;
        for (u32 side = k_sea_ice_size, mip = 0; side > 0; side /= 2, ++mip) {
            const usize count = static_cast<usize>(side) * side * 4;
            if (!m_device.write_texture(m_sea_ice[m_sea_ice_in], mip, 0, std::span<const u8>(made->data() + from, count))) return; // (asked again next frame)
            from += count;
        }
        if (++m_sea_ice_in < 2) return;
    }
    out.sea_ice[0] = m_device.read_descriptor(m_sea_ice[0]);
    out.sea_ice[1] = m_device.read_descriptor(m_sea_ice[1]);
    out.on |= 8u;
}

void Renderer::water_chop(const FrameInput& frame, gpu::WaterChop& out) {
    out = {};
    const WaterChopInput& chop = frame.water_chop;
    const usize floats = static_cast<usize>(k_water_chop_size) * k_water_chop_size * 4;
    bool sound = chop.version != 0 && frame.settings.water && frame.settings.water_chop && !frame.seas.empty();
    for (u32 c = 0; sound && c < k_water_chop_cascades; ++c) {
        sound = chop.move[c].size() == floats && chop.lean[c].size() == floats && std::isfinite(chop.tiles[c]) &&
                chop.tiles[c] > 0.001f && chop.tiles[c] < 1e5f;
    }
    if (!sound) return;
    if (chop.version != m_chop_version) {
        const u32 next = m_chop_version == 0 ? 0u : (m_chop_live + 1u) % 3u;
        bool written = true;
        for (u32 c = 0; c < k_water_chop_cascades; ++c) {
            for (const bool lean : {false, true}) {
                rhi::TextureHandle& t = lean ? m_chop_lean[next][c] : m_chop_move[next][c];
                if (!t.valid()) {
                    rhi::TextureDesc desc;
                    desc.width = k_water_chop_size;
                    desc.height = k_water_chop_size;
                    desc.format = rhi::Format::rgba32_float;
                    desc.usage = rhi::TextureUsage::sampled;
                    desc.mips = rhi::full_mip_count(k_water_chop_size, k_water_chop_size);
                    desc.name = lean ? "water: chop's lean" : "water: chop's move";
                    t = m_device.create_texture(desc);
                }
                written = t.valid() && write_chop_levels(t, lean ? chop.lean[c] : chop.move[c]) && written;
            }
        }
        if (written) {
            m_chop_live = next;
            m_chop_version = chop.version;
            m_chop_tiles = chop.tiles;
        } else if (m_chop_version == 0) {
            return; // (half a set must not be read: none until a whole one is in; a whole one before it stays)
        }
    }
    for (u32 c = 0; c < k_water_chop_cascades; ++c) {
        const double tile = m_chop_tiles[c];
        out.move[c] = m_device.read_descriptor(m_chop_move[m_chop_live][c]);
        out.lean[c] = m_device.read_descriptor(m_chop_lean[m_chop_live][c]);
        out.tile[c] = m_chop_tiles[c];
        out.at_x[c] = static_cast<float>(frame.view.position.x - std::floor(frame.view.position.x / tile) * tile);
        out.at_z[c] = static_cast<float>(frame.view.position.z - std::floor(frame.view.position.z / tile) * tile);
    }
    out.on = 1u;
}

rhi::TextureHandle Renderer::draw_water(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                        rhi::TextureHandle light) {
    // The water the camera is in: on where some of the near plane is under it.
    const Underwater& under = frame.underwater;
    const double under_level = under.level - frame.view.position.y;
    // (The ground's heights for the sea's bed, in a frame the foliage pass did not run: nothing else drawn
    // on the GPU's own path.)
    if (!m_bed_asked && !frame.seas.empty() && (frame.settings.water_shoaling || frame.settings.water_breakers) &&
        m_foliage_heights->tiles() > 0) {
        take_ground_heights(cmd);
    }
    // The sea's swell, as the GPU takes it.
    u32 swell_count = 0;
    const std::array<gpu::SwellWave, k_swell_waves> swell = water_swell(frame.swell, frame.water_seconds,
                                                                        frame.view.position, swell_count);
    // Riding the swell, the camera's water may be as high as its highest crest.
    const bool under_swell = under.swell && swell_count > 0;
    double under_reach = 0.0;
    double under_rides = 0.0; // how high the swell stands at the camera now
    if (under_swell) {
        const gpu::WaterLook packed = pack_water_look(under.look);
        for (u32 i = 0; i < swell_count; ++i) {
            under_reach += static_cast<double>(swell[i].amplitude) * packed.waves;
            under_rides += static_cast<double>(swell[i].amplitude) * packed.waves * std::sin(static_cast<double>(swell[i].phase));
        }
    }
    const float aspect = m_aspect;
    const float tan_y = std::tan(degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f)) * 0.5f);
    const float near_plane = std::max(frame.view.near_plane, 1e-4f);
    // The waterline across the lens (ps_line): what it covers to each side of the surface, at the near plane (a
    // little more than its half breadth and its lap; water.slang's k_line_broad and k_line_lap, of the picture's
    // height, and its least of 1.5 pixels).
    constexpr double k_water_line_broad = 0.013;
    const float line = std::isfinite(frame.settings.water_line) ? std::clamp(frame.settings.water_line, 0.0f, 3.0f) : 0.0f;
    const double line_reach = line > 0.0f ? 1.6 * 2.0 * std::max(k_water_line_broad * line, 1.5 / std::max(m_height, 1u)) * tan_y * near_plane : 0.0;
    const bool under_on = under.on && std::isfinite(under.level) &&
                          near_plane_under(frame.view.orientation, tan_y, aspect,
                                           near_plane, under_level + under_reach + line_reach);
    // The seas (a bad level: left out).
    std::array<SeaSurface, k_max_seas> seas{};
    u32 sea_count = 0;
    bool seas_left_out = false;
    for (const SeaSurface& sea : frame.seas) {
        if (!std::isfinite(sea.level) || !(std::fabs(sea.level - frame.view.position.y) < 1.0e6)) continue;
        if (sea_count == k_max_seas) {
            seas_left_out = true;
            break;
        }
        seas[sea_count++] = sea;
    }
    const bool sim_on = frame.water_sim.on && m_water_sim->started();
    if (!under_on && sea_count == 0 && !sim_on && (frame.water_vertices.empty() || frame.water_indices.size() < 3)) {
        return light;
    }
    WaterBatch batch = pack_water(frame.water_vertices, frame.water_indices, frame.water_looks, frame.view.position,
                                  frame.water_indices_under_seas, frame.water_seconds);
    m_stats.water_dropped = batch.dropped;
    m_stats.water_overflow = batch.overflow || seas_left_out;
    if (!under_on && sea_count == 0 && !sim_on && batch.indices.empty()) return light;
    const u32 fallback_look = static_cast<u32>(batch.looks.size() - 1); // (the default, last)
    // The camera's water's look last (after the default).
    const u32 under_look = static_cast<u32>(batch.looks.size());
    if (under_on) batch.looks.push_back(pack_water_look(under.look));
    // Ice on the seas (theirs alone: a look is a body's own) puts their breakers down, to none under a closed one.
    const float sea_ice = frame.sky.on && std::isfinite(frame.sky.sea_ice) ? std::clamp(frame.sky.sea_ice, 0.0f, 1.0f) : 0.0f;
    if (sea_ice > 0.0f) {
        for (u32 i = 0; i < sea_count; ++i) {
            const u32 look = std::min(seas[i].look, fallback_look);
            bool counted = false; // (two seas of one look)
            for (u32 j = 0; j < i; ++j) counted = counted || std::min(seas[j].look, fallback_look) == look;
            if (!counted) batch.looks[look].surf *= 1.0f - sea_ice;
        }
    }
    if (!m_water_light.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        desc.name = "light with water";
        m_water_light = m_device.create_texture(desc);
        if (!m_water_light.valid()) return light; // out of memory: no water this frame
    }
    if (!m_water_depth.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::depth32_float;
        desc.usage = rhi::TextureUsage::depth_target;
        desc.name = "water: the seas' depth";
        m_water_depth = m_device.create_texture(desc);
        if (!m_water_depth.valid()) return light; // out of memory: no water this frame
    }
    // One upload: vertices, indices, looks, waves, the swell (each 16-byte aligned).
    const std::array<gpu::WaterWave, k_water_waves> waves = water_waves(frame.wind.velocity, frame.water_seconds,
                                                                        frame.view.position);
    const auto aligned = [](usize n) { return (n + 15) & ~usize{15}; };
    const usize vertices_at = 0;
    const usize indices_at = aligned(vertices_at + batch.vertices.size() * sizeof(gpu::WaterVertex));
    const usize looks_at = aligned(indices_at + batch.indices.size() * sizeof(u32));
    const usize waves_at = aligned(looks_at + batch.looks.size() * sizeof(gpu::WaterLook));
    // What stands in the water: right after the waves (the shader finds it there: no room in the
    // push), a count and a circle round all they reach, then the nearest k_max_water_obstacles,
    // camera-relative.
    // (And after them a breath of wind's, whatever blows: the little waves that gather the sun's shafts.)
    const std::array<gpu::WaterWave, k_water_waves> little_waves = water_waves(still_water_wind(frame.wind.velocity), frame.water_seconds, frame.view.position);
    const usize obstacles_at = aligned(waves_at + 2 * waves.size() * sizeof(gpu::WaterWave));
    const u32 obstacle_count =
        static_cast<u32>(std::min<usize>(frame.water_obstacles.size(), k_max_water_obstacles));
    // The sea's bed (k_water_bed_bytes, right before the swell: the shader finds it there): where the
    // ground's heights are, for the swell's shoaling.
    // The chop's fields (k_water_chop_bytes) right before the bed.
    const usize chop_at = aligned(obstacles_at + 16 + obstacle_count * sizeof(gpu::WaterObstacle));
    const usize bed_at = chop_at + gpu::k_water_chop_bytes;
    const usize swell_at = bed_at + gpu::k_water_bed_bytes;
    const std::vector<float>& radii = sea_radii();
    const usize radii_at = aligned(swell_at + swell.size() * sizeof(gpu::SwellWave));
    // Under water, how the little waves gather the sun's light, round the line to it (at most 8 KB).
    const Vec3 to_sun = normalize_or_zero(frame.lighting.sun_direction);
    const bool shafts_on = under_on && frame.settings.water_shafts > 0.0f && to_sun.y > 0.0f;
    const usize beams_at = aligned(radii_at + radii.size() * sizeof(float));
    const usize total = shafts_on ? beams_at + k_shaft_beams * sizeof(float) : radii_at + radii.size() * sizeof(float);
    // Written straight into this frame's transient memory.
    const rhi::TransientMemory memory = cmd.allocate(static_cast<u32>(total));
    if (memory.data == nullptr) return light; // out of memory: the device is lost
    u8* const bytes = memory.data;
    std::memset(bytes, 0, total);
    // (Under water with no surfaces: none to copy.)
    if (!batch.vertices.empty()) {
        std::memcpy(bytes + vertices_at, batch.vertices.data(), batch.vertices.size() * sizeof(gpu::WaterVertex));
    }
    if (!batch.indices.empty()) std::memcpy(bytes + indices_at, batch.indices.data(), batch.indices.size() * sizeof(u32));
    std::memcpy(bytes + looks_at, batch.looks.data(), batch.looks.size() * sizeof(gpu::WaterLook));
    std::memcpy(bytes + waves_at, waves.data(), waves.size() * sizeof(gpu::WaterWave));
    std::memcpy(bytes + waves_at + waves.size() * sizeof(gpu::WaterWave), little_waves.data(), little_waves.size() * sizeof(gpu::WaterWave));
    {
        u32 given = 0;
        gpu::WaterObstacle* const out = reinterpret_cast<gpu::WaterObstacle*>(bytes + obstacles_at + 16);
        float low_x = 3.0e38f, high_x = -3.0e38f, low_z = 3.0e38f, high_z = -3.0e38f;
        for (u32 i = 0; i < obstacle_count; ++i) {
            const WaterObstacle& o = frame.water_obstacles[i];
            const double x = o.position.x - frame.view.position.x, z = o.position.z - frame.view.position.z;
            const double level = o.position.y - frame.view.position.y;
            // (A bad number: left out.)
            if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(level) || !std::isfinite(o.radius) || !(o.radius > 0.0f) ||
                !std::isfinite(o.flow_x) || !std::isfinite(o.flow_z) || !std::isfinite(o.covered) ||
                !std::isfinite(o.phase)) {
                continue;
            }
            out[given++] = {static_cast<float>(x), static_cast<float>(z), o.radius, o.flow_x, o.flow_z,
                            std::max(o.covered, 0.0f), o.phase - std::floor(o.phase), static_cast<float>(level)};
            // (All any of them reaches, for the circle round them all below.)
            const float reach = gpu::k_water_obstacle_reach * o.radius;
            low_x = std::min(low_x, static_cast<float>(x) - reach);
            high_x = std::max(high_x, static_cast<float>(x) + reach);
            low_z = std::min(low_z, static_cast<float>(z) - reach);
            high_z = std::max(high_z, static_cast<float>(z) + reach);
        }
        std::memcpy(bytes + obstacles_at, &given, sizeof(u32));
        // After the count, a circle round all they reach (centre x and z, radius; camera-relative): a pixel
        // outside it reads none of them (most of a sea's, every one of a lake's with nothing standing in it).
        const float around[3] = {given > 0 ? 0.5f * (low_x + high_x) : 0.0f, given > 0 ? 0.5f * (low_z + high_z) : 0.0f,
                                 given > 0 ? 0.5f * std::hypot(high_x - low_x, high_z - low_z) : -1.0f};
        std::memcpy(bytes + obstacles_at + 4, around, sizeof(around));
    }
    const bool breakers = m_bed_on && m_foliage_heights->samples() > 0 && frame.settings.water_breakers;
    if (m_bed_on && m_foliage_heights->samples() > 0 && (frame.settings.water_shoaling || frame.settings.water_breakers)) {
        gpu::WaterBed bed = ground_heights_of(frame.view);
        bed.on = (frame.settings.water_shoaling ? 1u : 0u) | (frame.settings.water_breakers ? 2u : 0u);
        std::memcpy(bytes + bed_at, &bed, sizeof bed);
        m_stats.water_bed = true;
    }
    {
        gpu::WaterChop chop{};
        water_chop(frame, chop);
        water_ripples(frame, chop);
        water_wakes(frame, chop);
        water_foam_pattern(frame, chop);
        water_sea_ice(frame, chop);
        const auto amount = [](float a) { return std::isfinite(a) ? std::clamp(a, 0.0f, 3.0f) : 0.0f; };
        chop.shafts = amount(frame.settings.water_shafts);
        chop.specks = amount(frame.settings.water_specks);
        chop.line = amount(frame.settings.water_line);
        if (shafts_on) {
            chop.shaft_beams = static_cast<u32>(beams_at - chop_at);
            water_shaft_beams(little_waves, to_sun, static_cast<float>(under_level),
                              {reinterpret_cast<float*>(bytes + beams_at), k_shaft_beams});
        }
        std::memcpy(bytes + chop_at, &chop, sizeof chop);
        if (chop.on != 0u) {
            m_stats.water_chop = (chop.on & 1u) != 0u;
            m_stats.water_ripples = (chop.on & 2u) != 0u;
            m_stats.water_wakes = (chop.on & 32u) != 0u;
            m_stats.water_sea_ice = (chop.on & 8u) != 0u && sea_ice > 0.0f;
        }
    }
    std::memcpy(bytes + swell_at, swell.data(), swell.size() * sizeof(gpu::SwellWave));
    std::memcpy(bytes + radii_at, radii.data(), radii.size() * sizeof(float));
    cmd.begin_timing("water");
    // Water that moves: its surface made on the GPU into its own buffer,
    // with this frame's looks, waves, swell and rings copied after it (the
    // water pass reads one buffer).
    WaterSim::Mesh sim_mesh;
    const usize extras_bytes = total - looks_at;
    if (sim_on) {
        const DVec3 o = frame.water_sim.origin - frame.view.position;
        const u32 sim_look = frame.water_sim.look < fallback_look ? frame.water_sim.look : fallback_look;
        const Vec3 origin{static_cast<float>(o.x), static_cast<float>(o.y), static_cast<float>(o.z)};
        sim_mesh = m_water_sim->mesh(cmd, origin, sim_look);
        m_water_sim->keep_surface(cmd, origin, m_water_sim_start); // (for what floats: water_sim_surface)
        if (sim_mesh.buffer.valid() && extras_bytes <= sim_mesh.extras_room) {
            cmd.barrier(sim_mesh.buffer, rhi::ResourceState::copy_dest);
            cmd.copy_buffer(sim_mesh.buffer, sim_mesh.extras_offset, memory.buffer, memory.offset + looks_at,
                            extras_bytes);
            cmd.barrier(sim_mesh.buffer, rhi::ResourceState::shader_read);
        } else {
            sim_mesh = {};
        }
    }
    if (m_water_seen.valid()) {
        cmd.barrier(m_feedback_zero, rhi::ResourceState::copy_source);
        cmd.barrier(m_water_seen, rhi::ResourceState::copy_dest);
        cmd.copy_buffer(m_water_seen, 0, m_feedback_zero, 0, 8);
        cmd.barrier(m_water_seen, rhi::ResourceState::shader_write);
    }
    cmd.barrier(light, rhi::ResourceState::shader_read);
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    rhi::RenderPassDesc pass;
    pass.colors[0] = {m_water_light, rhi::LoadOp::discard, {0.0f, 0.0f, 0.0f, 0.0f}}; // the copy covers it all
    pass.depth = {m_water_depth, rhi::LoadOp::clear, 0.0f}; // (the seas' own: m_water_sea)
    cmd.begin_render_pass(pass);
    gpu::WaterPush push{};
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.data = memory.descriptor;
    push.vertices_offset = memory.offset + static_cast<u32>(vertices_at);
    push.indices_offset = memory.offset + static_cast<u32>(indices_at);
    push.looks_offset = memory.offset + static_cast<u32>(looks_at);
    push.waves_offset = memory.offset + static_cast<u32>(waves_at);
    push.look_count = static_cast<u32>(batch.looks.size());
    push.light = m_device.read_descriptor(light);
    push.depth = m_device.read_descriptor(m_depth);
    push.wave_count = k_water_waves;
    const bool extras_on = m_shading_extras.data != nullptr;
    push.extras = extras_on ? m_shading_extras.descriptor : data.frame.descriptor;
    push.extras_offset = extras_on ? m_shading_extras.offset : 0u;
    push.extras_on = extras_on ? 1u : 0u;
    push.under_on = under_on ? 1u : 0u;
    push.under_look = under_look;
    push.under_level = under_on ? static_cast<float>(under_level) : 0.0f;
    push.flow_clock = water_flow_clock(frame.water_seconds);
    push.surf_clock = water_clock(frame.water_seconds, k_water_surf_period);
    push.surf = water_surf(frame.wind.velocity);
    push.whitecaps = water_whitecaps(frame.wind.velocity);
    push.whitecap_z = water_whitecap_z(push.whitecaps);
    // (Rain's rings: with the sky's weather and its rain drawn falling, as
    // the cover map that shelters the water under a roof is then made.)
    push.rain = frame.sky.on && frame.settings.precipitation && std::isfinite(frame.sky.rain)
                    ? std::clamp(frame.sky.rain, 0.0f, 1.0f)
                    : 0.0f;
    push.rain_clock = water_clock(frame.water_seconds, k_water_rain_period);
    push.swell_offset = memory.offset + static_cast<u32>(swell_at);
    push.swell_count = swell_count;
    push.under_swell = under_on && under_swell ? 1u : 0u;
    push.sea_radii_offset = memory.offset + static_cast<u32>(radii_at);
    push.sea_rings = static_cast<u32>(radii.size());
    // The light as it is (dimmed where the view is under water), then the water over it.
    cmd.set_pipeline(m_water_copy);
    cmd.push(push);
    cmd.draw(3);
    m_stats.post_draws += 1;
    // The water lower than the seas, the seas, then the rest over them.
    u32 triangles = 0;
    if (sea_count > 0 || !batch.indices.empty() || sim_mesh.index_count > 0) cmd.set_pipeline(m_water);
    const u32 under_seas = sea_count > 0 ? static_cast<u32>(batch.under_seas) : 0u;
    const auto draw_indices = [&](u32 first, u32 count) {
        if (count == 0) return;
        push.sea_on = 0u;
        push.indices_offset = memory.offset + static_cast<u32>(indices_at) + first * 4u;
        cmd.push(push);
        cmd.draw(count);
        triangles += count / 3;
        m_stats.post_draws += 1;
    };
    draw_indices(0, under_seas);
    // The water over the seas (`seen`; not: only where it covers them, below).
    const auto draw_rest = [&](bool seen) {
        const u32 before = triangles;
        draw_indices(under_seas, static_cast<u32>(batch.indices.size()) - under_seas);
        if (!seen) triangles = before; // (each counted once)
        if (sim_mesh.index_count > 0) {
            gpu::WaterPush sim = push;
            sim.sea_on = 0u;
            sim.data = m_device.read_descriptor(sim_mesh.buffer);
            sim.vertices_offset = 0;
            sim.indices_offset = sim_mesh.indices_offset;
            const u32 shift = sim_mesh.extras_offset - static_cast<u32>(looks_at);
            sim.looks_offset = static_cast<u32>(looks_at) + shift;
            sim.waves_offset = static_cast<u32>(waves_at) + shift;
            sim.swell_offset = static_cast<u32>(swell_at) + shift;
            sim.sea_radii_offset = static_cast<u32>(radii_at) + shift;
            cmd.push(sim);
            cmd.draw(sim_mesh.index_count);
            if (seen) triangles += sim_mesh.index_count / 3;
            m_stats.post_draws += 1;
        }
    };
    // (First, in the seas' depth, where that water will cover them: none of a sea is shaded there.)
    const bool hiding = sea_count > 0 && (static_cast<u32>(batch.indices.size()) > under_seas || sim_mesh.index_count > 0) &&
                        (frame.settings.water_parts_off & k_water_part_hiding) == 0u;
    if (hiding) {
        cmd.set_pipeline(m_water_over);
        draw_rest(false);
    }
    // (Of several seas the nearest shows at a pixel, whichever was given first; of two at one place, the
    // first.)
    if (sea_count > 0) cmd.set_pipeline(m_water_sea);
    const gpu::WaterPush open_water = push;
    // (Under the seas' ice the wind raises the less: water_open_wind. The seas' alone, not a lake's.)
    push.surf = water_surf(water_open_wind(frame.wind.velocity, sea_ice));
    push.whitecaps = water_whitecaps(water_open_wind(frame.wind.velocity, sea_ice));
    push.whitecap_z = water_whitecap_z(push.whitecaps);
    for (u32 i = 0; i < sea_count; ++i) {
        push.sea_on = 1u;
        push.sea_level = static_cast<float>(seas[i].level - frame.view.position.y);
        push.sea_look = seas[i].look < fallback_look ? seas[i].look : fallback_look;
        cmd.push(push);
        cmd.draw(3 * sea_triangles());
        triangles += sea_triangles();
        m_stats.post_draws += 1;
        if (breakers && !under_on) {
            // Its breakers' lips, over it: the same rings again, the corners just ahead of each breaking
            // crest laid along its lip and the rest left out (water.slang's `breaking`). Only the rings near
            // enough to carry a lip (the first radii: they are made far to near from however many are given);
            // not from under water (a lip is no surface seen from below).
            const u32 all = push.sea_rings;
            const u32 near = std::max<u32>(2, static_cast<u32>(std::upper_bound(radii.begin(), radii.end(), k_water_lip_reach) - radii.begin()));
            push.sea_on = 2u;
            push.sea_rings = std::min(near, all);
            cmd.set_pipeline(m_water_lip);
            cmd.push(push);
            cmd.draw(3 * ((push.sea_rings - 2) * 2 * k_sea_segments + k_sea_segments));
            push.sea_rings = all;
            cmd.set_pipeline(m_water_sea);
            m_stats.post_draws += 1;
            m_stats.water_lips = true;
        }
    }
    push.surf = open_water.surf;
    push.whitecaps = open_water.whitecaps;
    push.whitecap_z = open_water.whitecap_z;
    if (sea_count > 0) cmd.set_pipeline(m_water);
    draw_rest(true);
    // Half under: the water clinging to the lens along the line, over all of it. (On a swell the surface leans
    // over the near plane's few centimetres: by half their length at most.)
    const double line_level = under_level + under_rides;
    const double line_slack = line_reach + (under_swell ? 0.5 * near_plane * (1.0 + tan_y * std::max(aspect, 1.0f)) : 0.0);
    if (under_on && line > 0.0f && near_plane_under(frame.view.orientation, tan_y, aspect, near_plane, line_level + line_slack) &&
        near_plane_over(frame.view.orientation, tan_y, aspect, near_plane, line_level - line_slack)) {
        push.sea_on = 0u;
        cmd.set_pipeline(m_water_line);
        cmd.push(push);
        cmd.draw(3);
        m_stats.post_draws += 1;
        m_stats.water_line = true;
    }
    m_stats.underwater = under_on;
    m_stats.water_triangles = triangles;
    cmd.end_render_pass();
    if (m_water_seen.valid()) {
        const u64 frame_index = m_device.frames_completed();
        const u32 slot = static_cast<u32>(frame_index % 3);
        cmd.barrier(m_water_seen, rhi::ResourceState::copy_source);
        cmd.copy_buffer(m_water_seen_readback[slot], 0, m_water_seen, 0, 8);
        m_water_seen_frame[slot] = frame_index;
    }
    cmd.end_timing();
    return m_water_light;
}

rhi::TextureHandle Renderer::draw_particles(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                            rhi::TextureHandle light) {
    const ParticleRing::Frame& ring = m_particles->frame();
    if (ring.count == 0 || !m_particles_ready || frame.particle_styles.empty()) {
        return light;
    }
    // This frame's styles (the same index the same style; a bad one draws nothing).
    const u32 style_count = static_cast<u32>(std::min<usize>(frame.particle_styles.size(), k_max_particle_styles));
    const rhi::TransientMemory styles = cmd.allocate(style_count * static_cast<u32>(sizeof(gpu::ParticleStyle)));
    if (styles.data == nullptr) {
        return light; // out of upload memory (logged): not drawn this frame
    }
    for (u32 i = 0; i < style_count; ++i) {
        const ParticleStyle& s = frame.particle_styles[i];
        const gpu::ParticleStyle g = to_gpu(s, particle_style_ok(s));
        std::memcpy(styles.data + usize{i} * sizeof(gpu::ParticleStyle), &g, sizeof(g));
    }
    cmd.begin_timing("particles");
    gpu::ParticlePush push{};
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.ring = m_device.read_descriptor(m_particle_ring);
    push.styles = styles.descriptor;
    push.styles_offset = styles.offset;
    push.style_count = style_count;
    push.first = ring.first;
    push.count = ring.count;
    push.now = static_cast<u32>(ring.now_us);
    const Vec3 anchor = to_camera_relative(ring.anchor, frame.view.position);
    push.anchor[0] = anchor.x;
    push.anchor[1] = anchor.y;
    push.anchor[2] = anchor.z;
    const bool extras_on = m_shading_extras.data != nullptr;
    push.extras = extras_on ? m_shading_extras.descriptor : data.frame.descriptor;
    push.extras_offset = extras_on ? m_shading_extras.offset : 0u;
    push.extras_on = extras_on ? 1u : 0u;
    push.depth = m_device.read_descriptor(m_depth);
    push.half_width = m_ao_width;
    push.half_height = m_ao_height;
    // Each lit once.
    cmd.barrier(m_particle_ring, rhi::ResourceState::shader_read);
    cmd.barrier(m_particle_drawn, rhi::ResourceState::shader_write);
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    cmd.set_pipeline(m_particle_prepare);
    push.drawn = m_device.write_descriptor(m_particle_drawn);
    cmd.push(push);
    cmd.dispatch((ring.count + 63) / 64, 1);
    // Their quads into the sums (half size).
    cmd.barrier(m_particle_drawn, rhi::ResourceState::shader_read);
    cmd.barrier(m_particle_accum, rhi::ResourceState::render_target);
    cmd.barrier(m_particle_reveal, rhi::ResourceState::render_target);
    rhi::RenderPassDesc sums;
    sums.colors[0] = {m_particle_accum, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
    sums.colors[1] = {m_particle_reveal, rhi::LoadOp::clear, {1.0f, 1.0f, 1.0f, 1.0f}};
    sums.color_count = 2;
    cmd.begin_render_pass(sums);
    cmd.set_pipeline(m_particle_draw);
    push.drawn = m_device.read_descriptor(m_particle_drawn);
    cmd.push(push);
    cmd.draw(ring.count * 6);
    cmd.end_render_pass();
    // The light with the sums over it, into a target of its own.
    cmd.barrier(m_particle_accum, rhi::ResourceState::shader_read);
    cmd.barrier(m_particle_reveal, rhi::ResourceState::shader_read);
    cmd.barrier(light, rhi::ResourceState::shader_read);
    cmd.barrier(m_particle_light, rhi::ResourceState::render_target);
    rhi::RenderPassDesc over;
    over.colors[0] = {m_particle_light, rhi::LoadOp::discard, {}}; // (every pixel written)
    cmd.begin_render_pass(over);
    cmd.set_pipeline(m_particle_composite);
    push.accum = m_device.read_descriptor(m_particle_accum);
    push.reveal = m_device.read_descriptor(m_particle_reveal);
    push.light = m_device.read_descriptor(light);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
    m_stats.post_draws += 2;
    m_stats.particles_drawn = true;
    cmd.end_timing();
    return m_particle_light;
}

std::shared_ptr<PreparedGroom> Renderer::prepare_groom(const geometry::Groom& groom) {
    auto prepared = std::make_shared<PreparedGroom>();
    prepared->packed = pack_groom(groom);
    if (prepared->packed.bytes.empty()) {
        prepared->problem = geometry::groom_problem(groom);
        if (prepared->problem.empty()) prepared->problem = "it has no strands";
    }
    return prepared;
}

GroomId Renderer::add_groom(const geometry::Groom& groom) {
    return add_groom(*prepare_groom(groom));
}

GroomId Renderer::add_groom(PreparedGroom& prepared) {
    PackedGroom packed = std::move(prepared.packed);
    prepared.packed = {};
    if (packed.authored > packed.strands) {
        log_info("render", "groom: its first " + std::to_string(packed.strands) + " strands of " +
                               std::to_string(packed.authored) + " are kept, each drawn wider to cover the same");
    }
    if (packed.bytes.empty()) {
        log_error("render", "groom refused: " + (prepared.problem.empty() ? std::string("it was added before") : prepared.problem));
        return k_no_groom;
    }
    // The strands as drawn, for every groom: made with the first.
    if (!m_hair_drawn.valid()) {
        rhi::BufferDesc drawn;
        drawn.size = u64{k_max_hair_strands} * geometry::k_strand_points * sizeof(gpu::HairPoint);
        drawn.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        drawn.name = "hair: strands as drawn";
        m_hair_drawn = m_device.create_buffer(drawn);
        if (!m_hair_drawn.valid()) {
            return k_no_groom; // the device logged why
        }
        // And the hair's shadow tiles, now and not on the first frame the
        // sun strikes hair (without them hair draws unshaded by itself).
        ensure_hair_shadows();
    }
    rhi::BufferDesc desc;
    desc.size = packed.bytes.size();
    desc.usage = rhi::BufferUsage::shader_read;
    desc.name = "groom";
    const rhi::BufferHandle buffer = m_device.create_buffer(desc);
    if (!buffer.valid()) {
        return k_no_groom;
    }
    const GroomId id = m_grooms->add(std::move(packed));
    if (id == k_no_groom) {
        m_device.destroy(buffer);
        log_error("render", "groom refused: too many grooms");
        return k_no_groom;
    }
    m_grooms->find(id)->buffer = buffer;
    m_groom_slots_made = std::max(m_groom_slots_made, (id & k_groom_slot_mask) + 1);
    return id;
}

void Renderer::remove_groom(GroomId id) {
    const GroomSlot* slot = m_grooms->find(id);
    if (slot == nullptr) {
        return;
    }
    m_device.destroy(slot->buffer); // deferred by the device past frames in flight
    m_grooms->remove(id);
}

bool Renderer::groom_ready(GroomId id) const {
    const GroomSlot* slot = m_grooms->find(id);
    return slot != nullptr && slot->uploaded == slot->size;
}

void Renderer::upload_grooms(rhi::CommandList& cmd) {
    std::vector<u32>& waiting = m_grooms->waiting();
    u32 budget = groom_bytes_per_frame;
    while (!waiting.empty() && budget > 0) {
        GroomSlot& slot = m_grooms->slot(waiting.front());
        const u32 bytes = static_cast<u32>(std::min<u64>(slot.size - slot.uploaded, budget));
        const rhi::TransientMemory up = cmd.allocate(bytes);
        if (up.data == nullptr) {
            return; // out of upload memory (logged): again next frame
        }
        std::memcpy(up.data, slot.groom.bytes.data() + slot.uploaded, bytes);
        cmd.barrier(slot.buffer, rhi::ResourceState::copy_dest);
        cmd.copy_buffer(slot.buffer, slot.uploaded, up.buffer, up.offset, bytes);
        cmd.barrier(slot.buffer, rhi::ResourceState::shader_read);
        slot.uploaded += bytes;
        budget -= bytes;
        if (slot.uploaded == slot.size) {
            slot.groom.bytes = {}; // on the GPU now
            waiting.erase(waiting.begin());
        }
    }
}

bool Renderer::ensure_hair_targets() {
    if (m_hair_depth.valid() && m_hair_accum.valid() && m_hair_reveal.valid() && m_hair_light.valid()) {
        return true;
    }
    rhi::TextureDesc desc;
    desc.width = m_width;
    desc.height = m_height;
    const auto make = [&](rhi::TextureHandle& t, rhi::Format format, const char* name) {
        if (t.valid()) return;
        desc.format = format;
        desc.usage = (rhi::is_depth(format) ? rhi::TextureUsage::depth_target : rhi::TextureUsage::render_target) |
                     rhi::TextureUsage::sampled;
        desc.name = name;
        t = m_device.create_texture(desc);
    };
    make(m_hair_depth, rhi::Format::depth32_float, "hair: nearest depth");
    make(m_hair_accum, rhi::Format::rgba16_float, "hair: sums");
    make(m_hair_reveal, rhi::Format::rgba16_float, "hair: let through");
    make(m_hair_light, rhi::Format::rgba16_float, "light with hair");
    return m_hair_depth.valid() && m_hair_accum.valid() && m_hair_reveal.valid() && m_hair_light.valid();
}

bool Renderer::ensure_hair_shadows() {
    rhi::TextureDesc desc;
    desc.width = k_hair_shadow_size;
    desc.height = k_hair_shadow_size;
    if (!m_hair_shadow_depth.valid()) {
        desc.format = rhi::Format::depth32_float;
        desc.usage = rhi::TextureUsage::depth_target | rhi::TextureUsage::sampled;
        desc.name = "hair shadows: nearest the sun";
        m_hair_shadow_depth = m_device.create_texture(desc);
    }
    if (!m_hair_shadow_opacity.valid()) {
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::render_target | rhi::TextureUsage::sampled;
        desc.name = "hair shadows: hair by depth";
        m_hair_shadow_opacity = m_device.create_texture(desc);
    }
    return m_hair_shadow_depth.valid() && m_hair_shadow_opacity.valid();
}

void Renderer::prepare_hair(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame) {
    // What to draw: the nearest grooms in view, thinned by their size on screen.
    const float aspect = m_aspect;
    const float fov = degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f));
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(view_projection(frame.view, aspect));
    HairView view;
    view.position = frame.view.position;
    for (u32 p = 0; p < 5; ++p) view.planes[p] = frustum.planes[p];
    // (By the target's pixels: supersampling keeps no more strands.)
    view.pixels_per_metre_at_one = 0.5f / std::tan(fov * 0.5f) * static_cast<float>(m_height) / m_super_scale;
    view.detail = frame.settings.hair_detail;
    plan_hair(*m_grooms, frame.hair, view, *m_hair_plan);
    const HairPlan& plan = *m_hair_plan;
    m_stats.hair_left_out = plan.left_out;
    if (plan.grooms.empty() || plan.strands == 0 || !m_hair_drawn.valid() || !ensure_hair_targets()) {
        return;
    }
    // One upload: the grooms as drawn, then the guides of those that are posed (16-byte aligned).
    const auto aligned = [](usize n) { return (n + 15) & ~usize{15}; };
    usize total = plan.grooms.size() * sizeof(gpu::HairGroom);
    for (const HairPlanned& p : plan.grooms) {
        if (p.posed) total = aligned(total) + frame.hair[p.draw].guides.size() * 12;
    }
    const rhi::TransientMemory memory = cmd.allocate(static_cast<u32>(aligned(total)));
    if (memory.data == nullptr) {
        return; // out of upload memory (logged): not drawn this frame
    }
    usize at = plan.grooms.size() * sizeof(gpu::HairGroom);
    for (usize i = 0; i < plan.grooms.size(); ++i) {
        const HairPlanned& p = plan.grooms[i];
        const HairDraw& draw = frame.hair[p.draw];
        const GroomSlot& slot = m_grooms->slot(p.slot);
        gpu::HairGroom g = to_gpu(p, slot, draw, frame.view.position);
        g.buffer = m_device.read_descriptor(slot.buffer);
        g.posed = memory.descriptor;
        if (p.posed) {
            at = aligned(at);
            g.posed_offset = memory.offset + static_cast<u32>(at);
            g.posed_on = 1;
            static_assert(sizeof(Vec3) == 12);
            std::memcpy(memory.data + at, draw.guides.data(), draw.guides.size() * 12);
            at += draw.guides.size() * 12;
        }
        std::memcpy(memory.data + i * sizeof(gpu::HairGroom), &g, sizeof(g));
    }
    data.hair = memory;
    cmd.begin_timing("hair shadows");
    gpu::HairPush push{};
    hair_push(data, frame, push);
    u32& draws = data.hair_draws;
    // Each strand posed.
    cmd.barrier(m_hair_drawn, rhi::ResourceState::shader_write);
    push.drawn = m_device.write_descriptor(m_hair_drawn);
    cmd.set_pipeline(m_hair_pose);
    for (usize i = 0; i < plan.grooms.size(); ++i) {
        push.groom = static_cast<u32>(i);
        cmd.push(push);
        cmd.dispatch((plan.grooms[i].lod.strands + 63) / 64, 1);
        ++draws;
    }
    // Each groom as the sun sees it, into its tile: the depth nearest the
    // sun, then the hair within depths of that.
    const Vec3& sun = frame.lighting.sun_light;
    if (frame.settings.hair_shadows && std::max({sun.x, sun.y, sun.z}) > 0.0f && m_hair_shadow_depth.valid() &&
        m_hair_shadow_opacity.valid()) {
        cmd.barrier(m_hair_drawn, rhi::ResourceState::shader_read);
        push.drawn = m_device.read_descriptor(m_hair_drawn);
        const auto tiles = [&] {
            for (usize i = 0; i < plan.grooms.size(); ++i) {
                const HairLod& lod = plan.grooms[i].lod;
                const u32 strands = std::min(lod.strands, k_hair_shadow_strands);
                const u32 stride = std::max(lod.stride, k_hair_shadow_stride);
                const u32 tile = static_cast<u32>(i);
                cmd.set_scissor((tile % k_hair_shadow_tiles_across) * k_hair_shadow_tile,
                                (tile / k_hair_shadow_tiles_across) * k_hair_shadow_tile, k_hair_shadow_tile, k_hair_shadow_tile);
                push.groom = tile;
                cmd.push(push);
                cmd.draw(strands * ((geometry::k_strand_points - 1) / stride) * 6);
                ++draws;
            }
        };
        cmd.barrier(m_hair_shadow_depth, rhi::ResourceState::depth_write);
        rhi::RenderPassDesc front;
        front.color_count = 0;
        front.depth = {m_hair_shadow_depth, rhi::LoadOp::clear, 0.0f};
        cmd.begin_render_pass(front);
        cmd.set_pipeline(m_hair_shadow_front);
        tiles();
        cmd.end_render_pass();
        cmd.barrier(m_hair_shadow_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_hair_shadow_opacity, rhi::ResourceState::render_target);
        push.shadow_depth = m_device.read_descriptor(m_hair_shadow_depth);
        rhi::RenderPassDesc sums;
        sums.colors[0] = {m_hair_shadow_opacity, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
        cmd.begin_render_pass(sums);
        cmd.set_pipeline(m_hair_shadow_sums);
        tiles();
        cmd.end_render_pass();
        cmd.barrier(m_hair_shadow_opacity, rhi::ResourceState::shader_read);
        data.hair_tiles = true;
    }
    cmd.end_timing();
}

void Renderer::hair_push(const FrameData& data, const FrameInput& frame, gpu::HairPush& push) {
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.grooms = data.hair.descriptor;
    push.grooms_offset = data.hair.offset;
    const bool extras_on = m_shading_extras.data != nullptr;
    push.extras = extras_on ? m_shading_extras.descriptor : data.frame.descriptor;
    push.extras_offset = extras_on ? m_shading_extras.offset : 0u;
    push.extras_on = extras_on ? 1u : 0u;
    push.depth = m_device.read_descriptor(m_depth);
    push.lamps_on = frame.settings.local_lights ? 1u : 0u;
    // (The tiles, or textures bound and never read.)
    push.shadow_depth = data.hair_tiles ? m_device.read_descriptor(m_hair_shadow_depth) : push.depth;
    push.shadow_opacity = data.hair_tiles ? m_device.read_descriptor(m_hair_shadow_opacity) : push.depth;
    push.shadows_on = data.hair_tiles ? 1u : 0u;
}

rhi::TextureHandle Renderer::draw_hair(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                       rhi::TextureHandle light) {
    if (data.hair.data == nullptr) {
        return light; // nothing planned (prepare_hair)
    }
    const HairPlan& plan = *m_hair_plan;
    cmd.begin_timing("hair");
    gpu::HairPush push{};
    hair_push(data, frame, push);
    u32 draws = data.hair_draws;
    // Each strand lit, once (after shading: its extras are this frame's).
    cmd.barrier(m_hair_drawn, rhi::ResourceState::shader_write); // (posed before: in that order)
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    push.drawn = m_device.write_descriptor(m_hair_drawn);
    cmd.set_pipeline(m_hair_light_pass);
    for (usize i = 0; i < plan.grooms.size(); ++i) {
        push.groom = static_cast<u32>(i);
        cmd.push(push);
        cmd.dispatch((plan.grooms[i].lod.strands + 63) / 64, 1);
        ++draws;
    }
    cmd.barrier(m_hair_drawn, rhi::ResourceState::shader_read);
    push.drawn = m_device.read_descriptor(m_hair_drawn);
    const auto ribbons = [&] {
        for (usize i = 0; i < plan.grooms.size(); ++i) {
            const HairLod& lod = plan.grooms[i].lod;
            push.groom = static_cast<u32>(i);
            cmd.push(push);
            cmd.draw(lod.strands * ((geometry::k_strand_points - 1) / lod.stride) * 6);
            ++draws;
        }
    };
    // The nearest hair's depth.
    cmd.barrier(m_hair_depth, rhi::ResourceState::depth_write);
    rhi::RenderPassDesc nearest;
    nearest.color_count = 0;
    nearest.depth = {m_hair_depth, rhi::LoadOp::clear, 0.0f};
    cmd.begin_render_pass(nearest);
    cmd.set_pipeline(m_hair_front);
    ribbons();
    cmd.end_render_pass();
    // Their light, summed by how near the front each lies.
    cmd.barrier(m_hair_depth, rhi::ResourceState::shader_read);
    cmd.barrier(m_hair_accum, rhi::ResourceState::render_target);
    cmd.barrier(m_hair_reveal, rhi::ResourceState::render_target);
    rhi::RenderPassDesc sums;
    sums.colors[0] = {m_hair_accum, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 0.0f}};
    sums.colors[1] = {m_hair_reveal, rhi::LoadOp::clear, {1.0f, 1.0f, 1.0f, 1.0f}};
    sums.color_count = 2;
    cmd.begin_render_pass(sums);
    cmd.set_pipeline(m_hair_draw);
    push.front = m_device.read_descriptor(m_hair_depth);
    ribbons();
    cmd.end_render_pass();
    // The light with the sums over it, into a target of its own.
    cmd.barrier(m_hair_accum, rhi::ResourceState::shader_read);
    cmd.barrier(m_hair_reveal, rhi::ResourceState::shader_read);
    cmd.barrier(light, rhi::ResourceState::shader_read);
    cmd.barrier(m_hair_light, rhi::ResourceState::render_target);
    rhi::RenderPassDesc over;
    over.colors[0] = {m_hair_light, rhi::LoadOp::discard, {}}; // (every pixel written)
    cmd.begin_render_pass(over);
    cmd.set_pipeline(m_hair_composite);
    push.accum = m_device.read_descriptor(m_hair_accum);
    push.reveal = m_device.read_descriptor(m_hair_reveal);
    push.light = m_device.read_descriptor(light);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
    // Where hair covers most of a pixel, its depth is the scene's from here on.
    cmd.barrier(m_depth, rhi::ResourceState::depth_write);
    rhi::RenderPassDesc deep;
    deep.color_count = 0;
    deep.depth = {m_depth, rhi::LoadOp::load, 0.0f};
    cmd.begin_render_pass(deep);
    cmd.set_pipeline(m_hair_depth_pass);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    cmd.end_timing();
    m_stats.hair_grooms = static_cast<u32>(plan.grooms.size());
    m_stats.hair_strands = plan.strands;
    m_stats.hair_segments = plan.segments;
    m_stats.hair_draws = draws + 2;
    return m_hair_light;
}

float Renderer::update_exposure(const FrameInput& frame, bool lit_view) {
    const RenderSettings& settings = frame.settings;
    const float manual = std::isfinite(frame.lighting.exposure) ? std::max(frame.lighting.exposure, 0.0f) : 1.0f;
    m_measure_exposure = settings.auto_exposure && lit_view;
    m_bloom_on = false; // until post() blooms
    m_auto_on = settings.auto_exposure;
    if (!settings.auto_exposure) {
        // Off: measurements from before are not taken when it comes back on
        // (it holds where it was until a new one comes, then eases on).
        for (u64& tag : m_histogram_frame) {
            tag = ~u64{0};
        }
        m_scene_measured = false;
        m_auto_on = false;
        m_frame_exposure = manual;
        return manual;
    }
    // The newest histogram the GPU is done with, taken once.
    const u64 now = m_device.frames_completed();
    u32 best = 3;
    for (u32 i = 0; i < 3; ++i) {
        const u64 tag = m_histogram_frame[i];
        if (tag != ~u64{0} && tag + rhi::Device::k_frames_in_flight <= now &&
            (best == 3 || tag > m_histogram_frame[best])) {
            best = i;
        }
    }
    if (best < 3 && m_histogram_frame[best] != m_histogram_taken) {
        m_histogram_taken = m_histogram_frame[best];
        const u8* bytes = m_device.mapped(m_histogram_readback[best]);
        if (bytes != nullptr) {
            std::array<u32, k_exposure_bins> bins{};
            std::memcpy(bins.data(), bytes, sizeof(bins));
            float stops = 0.0f;
            // By day, what is 9 stops and more under the bright part of the view (the 85th of a hundred
            // pixels) is not metered: the black of space from high up. By night the dark is the view.
            const bool day = !frame.sky.moon && frame.lighting.sun_direction.y > 0.05f && !(frame.sky.eclipse_dark > 0.5f);
            if (histogram_stops(bins, 0.1f, 0.9f, stops, day ? 9.0f : 0.0f)) {
                m_scene_stops = stops;
                m_scene_measured = true;
                m_scene_bins = bins;
                // By day the view's bright part too: sunlit ground under a wood's dark crowns is kept from
                // burning (bright_part_kept). By night a lamp's pool of light is the bright part: as it was.
                float bright = 0.0f;
                m_bright_stops = day && histogram_stops(bins, k_bright_low, k_bright_high, bright, 9.0f)
                                     ? bright
                                     : std::numeric_limits<float>::quiet_NaN();
            }
        }
    }
    if (m_scene_measured) {
        // From the last measurement, with this frame's settings.
        const float gloom = std::isfinite(frame.lighting.gloom) ? std::clamp(frame.lighting.gloom, -4.0f, 4.0f) : 0.0f;
        m_outside_stops = outside_stops(frame.lighting.sun_direction, frame.lighting.sun_light, frame.lighting.sky_light);
        // (Gloom over 0 darkens as a compensation; under 0, over snow, it lifts, never past the limit.)
        const float target = exposure_lifted(
            exposure_target(settings.exposure_bright ? bright_part_kept(m_scene_stops, m_bright_stops, m_outside_stops, frame.lighting.sun_direction.y) : m_scene_stops, std::clamp(settings.exposure_compensation, -10.0f, 10.0f) - std::max(gloom, 0.0f),
                            std::clamp(settings.exposure_min, -20.0f, 20.0f),
                            std::clamp(settings.exposure_max, -20.0f, 20.0f), settings.exposure_dark,
                            // (Under water the deep is dark, not the eye's fault: lifted without end, as ever.)
                            frame.underwater.on
                                ? -std::numeric_limits<float>::infinity()
                                : outside_stops(frame.lighting.sun_direction, frame.lighting.sun_light, frame.lighting.sky_light)),
            -gloom, std::clamp(settings.exposure_max, -20.0f, 20.0f));
        if (!m_exposure_known) {
            m_exposure_known = true; // the first measurement: at once
            m_exposure_stops = target;
        }
        m_exposure_target = target;
        const float up = std::clamp(settings.exposure_speed_up, 0.0f, 100.0f);
        const float down = std::clamp(settings.exposure_speed_down, 0.0f, 100.0f);
        m_exposure_stops = ease_exposure(m_exposure_stops, m_exposure_target, up, down, frame.delta_seconds);
    }
    // Until the first measurement: Lighting::exposure alone.
    m_frame_exposure = m_exposure_known ? manual * std::exp2(m_exposure_stops) : manual;
    return m_frame_exposure;
}

FocusLook focus_look(const RenderSettings& settings) {
    const auto in_range = [](float v, float lo, float hi, float otherwise) {
        return v >= lo && v <= hi ? v : (v < lo ? lo : (v > hi ? hi : otherwise));
    };
    FocusLook look;
    const float focus = in_range(settings.dof_focus, 0.05f, 100000.0f, 10.0f);
    const float range = in_range(settings.dof_range, 0.0f, 100000.0f, 1.0f);
    const float falloff = in_range(settings.dof_falloff, 0.01f, 100000.0f, 10.0f);
    look.near_edge = std::max(focus - range, 0.0f);
    look.far_edge = focus + range;
    // (Nearer than the focus there is only so much room: full blur by the camera at the latest.)
    look.near_falloff = std::max(std::min(falloff, look.near_edge), 0.01f);
    look.far_falloff = falloff;
    look.radius = 0.015f * in_range(settings.dof_blur, 0.0f, 1.0f, 0.0f);
    look.on = settings.depth_of_field && look.radius > 0.0f;
    return look;
}

float focus_blur(const FocusLook& look, float distance) {
    if (!(distance == distance)) return 0.0f;
    if (distance < look.near_edge) return std::min((look.near_edge - distance) / look.near_falloff, 1.0f);
    if (distance > look.far_edge) return std::min((distance - look.far_edge) / look.far_falloff, 1.0f);
    return 0.0f;
}

PictureLook picture_look(const RenderSettings& settings) {
    // (Kept in range, NaN to the neutral value: a bad number never blacks the image out.)
    const auto in_range = [](float v, float lo, float hi, float neutral) {
        return v >= lo && v <= hi ? v : (v < lo ? lo : (v > hi ? hi : neutral));
    };
    PictureLook look;
    const float warm = in_range(settings.grade_temperature, -1.0f, 1.0f, 0.0f);
    const float tint = in_range(settings.grade_tint, -1.0f, 1.0f, 0.0f);
    // The white balance: red against blue for the temperature, green against both for the tint, the
    // brightness (Rec. 709's) of a white kept as it was.
    float balance[3] = {std::exp2(0.5f * warm + 0.25f * tint), std::exp2(-0.5f * tint), std::exp2(-0.5f * warm + 0.25f * tint)};
    const float luminance = 0.2126f * balance[0] + 0.7152f * balance[1] + 0.0722f * balance[2];
    const float lift[3] = {settings.grade_lift.x, settings.grade_lift.y, settings.grade_lift.z};
    const float gamma[3] = {settings.grade_gamma.x, settings.grade_gamma.y, settings.grade_gamma.z};
    const float gain[3] = {settings.grade_gain.x, settings.grade_gain.y, settings.grade_gain.z};
    const bool balanced = warm != 0.0f || tint != 0.0f;
    bool graded = balanced;
    for (usize i = 0; i < 3; ++i) {
        look.balance[i] = balanced ? balance[i] / luminance : 1.0f;
        look.lift[i] = in_range(lift[i], -0.5f, 0.5f, 0.0f);
        look.inverse_gamma[i] = 1.0f / in_range(gamma[i], 0.25f, 4.0f, 1.0f);
        look.gain[i] = in_range(gain[i], 0.0f, 4.0f, 1.0f);
        graded = graded || look.lift[i] != 0.0f || look.inverse_gamma[i] != 1.0f || look.gain[i] != 1.0f;
    }
    look.vignette = in_range(settings.vignette, 0.0f, 1.0f, 0.0f);
    look.vignette_start = in_range(settings.vignette_start, 0.0f, 0.95f, 0.4f);
    look.grain = in_range(settings.film_grain, 0.0f, 1.0f, 0.0f);
    look.neutral = !graded && look.vignette == 0.0f && look.grain == 0.0f;
    return look;
}

namespace {

// Linear RGB to the eye's long, middle and short cones and back (the numbers of giant/display.slang's colour_filter_by).
Vec3 to_lms(const Vec3& c) {
    return {17.8824f * c.x + 43.5161f * c.y + 4.11935f * c.z, 3.45565f * c.x + 27.1554f * c.y + 3.86714f * c.z,
            0.0299566f * c.x + 0.184309f * c.y + 1.46709f * c.z};
}
Vec3 from_lms(const Vec3& l) {
    return {0.0809444479f * l.x - 0.130504409f * l.y + 0.116721066f * l.z,
            -0.0102485335f * l.x + 0.0540193266f * l.y - 0.113614708f * l.z,
            -0.000365296938f * l.x - 0.00412161469f * l.y + 0.693511405f * l.z};
}

} // namespace

Vec3 colour_seen_by(const Vec3& shown, ColourFilter kind) {
    Vec3 l = to_lms(shown);
    switch (kind) {
    case ColourFilter::protanopia: l.x = 2.02344f * l.y - 2.52581f * l.z; break;
    case ColourFilter::deuteranopia: l.y = 0.494207f * l.x + 1.24827f * l.z; break;
    // (The plane through white and red: a green and a blue of one brightness become one colour.)
    case ColourFilter::tritanopia: l.z = -0.0122449719f * l.x + 0.0720345190f * l.y; break;
    case ColourFilter::none: return shown;
    default: return shown; // (a kind there is none of)
    }
    return from_lms(l);
}

Vec3 colour_filtered(const Vec3& shown, ColourFilter kind, float strength) {
    const u32 k = static_cast<u32>(kind);
    if (k == 0 || k >= k_colour_filter_count || strength <= 0.0f) return shown;
    const Vec3 seen = colour_seen_by(shown, kind);
    const Vec3 lost{shown.x - seen.x, shown.y - seen.y, shown.z - seen.z};
    // What is lost goes where it can be seen (Fidaner's daltonization): red's into green and blue with what
    // those lost themselves, or (tritanopia) blue's into red.
    const Vec3 moved = kind == ColourFilter::tritanopia ? Vec3{0.7f * lost.z, 0.0f, 0.0f}
                                                        : Vec3{0.0f, 0.7f * lost.x + lost.y, 0.7f * lost.x + lost.z};
    const float s = std::isfinite(strength) ? std::min(strength, 1.0f) : 1.0f; // (no number: all of it, as the bits say)
    // Never brighter than the colour's own brightest channel (or the paper white): no highlight made of a hue.
    const float top = std::max(1.0f, std::max(shown.x, std::max(shown.y, shown.z)));
    return {std::clamp(shown.x + s * moved.x, 0.0f, top), std::clamp(shown.y + s * moved.y, 0.0f, top), std::clamp(shown.z + s * moved.z, 0.0f, top)};
}

u32 colour_filter_bits(const RenderSettings& settings) {
    const u32 kind = static_cast<u32>(settings.colour_filter);
    if (kind == 0 || kind >= k_colour_filter_count) return 0;
    // (The picture alone: a view that checks the light, or the exposure's colour bands, keeps its own colours.)
    if (settings.debug_view != DebugView::lit || settings.tone_mapper == ToneMapper::exposure_bands) return 0;
    const float strength = std::isfinite(settings.colour_filter_strength) ? std::clamp(settings.colour_filter_strength, 0.0f, 1.0f) : 1.0f;
    const u32 amount = static_cast<u32>(std::lround(strength * 255.0f));
    return amount == 0 ? 0u : (kind << 6) | (amount << 8);
}

LocalExposure local_exposure(const RenderSettings& settings) {
    const auto amount = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    LocalExposure l;
    l.highlights = amount(settings.local_exposure_highlights);
    l.shadows = amount(settings.local_exposure_shadows);
    l.on = settings.local_exposure && settings.debug_view == DebugView::lit && (l.highlights > 0.0f || l.shadows > 0.0f);
    return l;
}

u32 ui_colour_filter(const RenderSettings& settings) {
    const u32 bits = colour_filter_bits(settings);
    return ((bits >> 6) & 3u) | (bits & 0xff00u);
}

void Renderer::post(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, rhi::TextureHandle light,
                    rhi::TextureHandle shaded, bool lit_view) {
    const RenderSettings& settings = frame.settings;
    cmd.begin_timing("post");
    cmd.barrier(light, rhi::ResourceState::shader_read);
    gpu::PostPush push{};
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    const u32 light_read = m_device.read_descriptor(light);
    const auto groups = [](u32 n) { return (n + 7) / 8; };
    // Auto exposure's measurement, copied out once the GPU gets there.
    if (m_measure_exposure) {
        cmd.barrier(m_histogram_bins, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_histogram_clear);
        push.target = m_device.write_descriptor(m_histogram_bins);
        cmd.push(push);
        cmd.dispatch(1, 1);
        cmd.barrier(m_histogram_bins, rhi::ResourceState::shader_write); // the clear before the counts
        cmd.set_pipeline(m_histogram);
        push.source = light_read;
        push.width = m_width;
        push.height = m_height;
        cmd.push(push);
        cmd.dispatch((m_width + 15) / 16, (m_height + 15) / 16);
        const u64 frame_index = m_device.frames_completed();
        const u32 slot = static_cast<u32>(frame_index % 3);
        cmd.barrier(m_histogram_bins, rhi::ResourceState::copy_source);
        cmd.copy_buffer(m_histogram_readback[slot], 0, m_histogram_bins, 0, u64{k_exposure_bins} * 4);
        m_histogram_frame[slot] = frame_index;
    }
    // Bloom: down six times from the light, then back up.
    const float strength = std::isfinite(settings.bloom_strength) ? std::clamp(settings.bloom_strength, 0.0f, 1.0f) : 0.0f;
    const bool bloom = settings.bloom && lit_view && strength > 0.0f && m_bloom_ready;
    if (bloom) {
        rhi::TextureHandle from = light;
        for (u32 i = 0; i < m_bloom_first + k_bloom_levels; ++i) {
            cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_write);
            cmd.set_pipeline(m_bloom_down);
            push.source = m_device.read_descriptor(from);
            push.target = m_device.write_descriptor(m_bloom_downs[i]);
            push.width = m_bloom_width[i];
            push.height = m_bloom_height[i];
            push.flags = i == 0 ? 1u : 0u;
            cmd.push(push);
            cmd.dispatch(groups(push.width), groups(push.height));
            cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_read);
            from = m_bloom_downs[i];
        }
        for (u32 i = m_bloom_first + k_bloom_levels - 1; i-- > m_bloom_first;) {
            cmd.barrier(m_bloom_ups[i], rhi::ResourceState::shader_write);
            cmd.set_pipeline(m_bloom_up);
            push.source = m_device.read_descriptor(from);
            push.add = m_device.read_descriptor(m_bloom_downs[i]);
            push.target = m_device.write_descriptor(m_bloom_ups[i]);
            push.width = m_bloom_width[i];
            push.height = m_bloom_height[i];
            push.flags = 0;
            cmd.push(push);
            cmd.dispatch(groups(push.width), groups(push.height));
            cmd.barrier(m_bloom_ups[i], rhi::ResourceState::shader_read);
            from = m_bloom_ups[i];
        }
    }
    // Depth of field: the light blurred by each pixel's distance from the focus, at half size.
    const FocusLook focus = focus_look(settings);
    const bool dof = focus.on && lit_view && m_dof.valid() && m_depth.valid();
    if (dof) {
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        // (Of a frame finer than the screen the light around each pixel is gathered from it halved
        // down to twice the screen's pixels, bloom's levels, done with: as many taps miss little
        // between them, and little of a sharp bright thing's light is mixed into what is round it.)
        rhi::TextureHandle around = light;
        for (u32 i = 0; i + 1 < m_bloom_first && m_bloom_ready; ++i) {
            gpu::PostPush down{};
            down.frame = data.frame.descriptor;
            down.frame_offset = data.frame.offset;
            cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_write);
            cmd.set_pipeline(m_bloom_down);
            down.source = m_device.read_descriptor(around);
            down.target = m_device.write_descriptor(m_bloom_downs[i]);
            down.width = m_bloom_width[i];
            down.height = m_bloom_height[i];
            down.flags = i == 0 ? 9u : 0u; // (without bloom's cap on the brightest)
            cmd.push(down);
            cmd.dispatch(groups(down.width), groups(down.height));
            cmd.barrier(m_bloom_downs[i], rhi::ResourceState::shader_read);
            around = m_bloom_downs[i];
        }
        cmd.barrier(m_dof, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_dof_pass);
        gpu::PostPush blur{};
        blur.frame = data.frame.descriptor;
        blur.frame_offset = data.frame.offset;
        blur.source = light_read;
        blur.flags = m_device.read_descriptor(around);
        blur.add = m_device.read_descriptor(m_depth);
        blur.target = m_device.write_descriptor(m_dof);
        blur.width = m_bloom_width[0];
        blur.height = m_bloom_height[0];
        // (The pass's own numbers ride the look's fields, which only the image's pass reads: see post.slang cs_dof.)
        blur.balance[0] = focus.near_edge;
        blur.balance[1] = focus.far_edge;
        blur.balance[2] = 1.0f / focus.near_falloff;
        blur.vignette = 1.0f / focus.far_falloff;
        blur.lift[0] = focus.radius * static_cast<float>(m_height); // the most, in the frame's pixels
        cmd.push(blur);
        cmd.dispatch(groups(blur.width), groups(blur.height));
        cmd.barrier(m_dof, rhi::ResourceState::shader_read);
        ++m_stats.post_draws;
    }
    // Local exposure: the grid of how bright the places in the view are, then spread (read in the image's pass).
    const LocalExposure local = local_exposure(settings);
    const bool local_on = local.on && lit_view && m_local_grid.valid() && m_local_blur.valid();
    if (local_on) {
        cmd.begin_timing("local exposure");
        gpu::PostPush grid{};
        grid.frame = data.frame.descriptor;
        grid.frame_offset = data.frame.offset;
        cmd.barrier(m_local_grid, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_local_grid_pass);
        grid.source = light_read;
        grid.target = m_device.write_descriptor(m_local_grid);
        grid.width = m_width;
        grid.height = m_height;
        cmd.push(grid);
        cmd.dispatch(m_local_cells_x, (m_height + 31) / 32);
        cmd.barrier(m_local_grid, rhi::ResourceState::shader_read);
        cmd.barrier(m_local_blur, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_local_blur_pass);
        grid.source = m_device.read_descriptor(m_local_grid);
        grid.target = m_device.write_descriptor(m_local_blur);
        grid.width = m_local_cells_x * 16;
        grid.height = (m_height + 31) / 32;
        cmd.push(grid);
        cmd.dispatch(groups(grid.width), groups(grid.height));
        cmd.barrier(m_local_blur, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    m_stats.local_exposure = local_on;
    // Exposure and tone mapping into the image.
    const Vec3 bg = on_screen(frame.lighting.background);
    rhi::RenderPassDesc pass;
    pass.colors[0] = {shaded, rhi::LoadOp::clear, {bg.x, bg.y, bg.z, 1.0f}};
    cmd.begin_render_pass(pass);
    cmd.set_pipeline(m_hdr ? m_post_hdr : m_post);
    push.source = light_read;
    push.add = bloom ? m_device.read_descriptor(m_bloom_ups[m_bloom_first]) : light_read;
    push.target = dof ? m_device.read_descriptor(m_dof) : 0u; // (read here: depth of field's blurred light)
    push.width = m_width;
    push.height = m_height;
    push.flags = (bloom ? 4u : 0u) | (dof ? 32u : 0u); // (the tone mapper and its look: from the frame's constants)
    push.strength = strength;
    push.levels = static_cast<float>(k_bloom_levels);
    // The picture's look (lit views): a bit and a few numbers; all neutral, the bit is clear and the image as it was.
    const PictureLook picture = picture_look(settings);
    if (lit_view && !picture.neutral) {
        push.flags |= 16u;
        for (usize i = 0; i < 3; ++i) {
            push.balance[i] = picture.balance[i];
            push.lift[i] = picture.lift[i];
            push.inverse_gamma[i] = picture.inverse_gamma[i];
            push.gain[i] = picture.gain[i];
        }
        push.vignette = picture.vignette;
        push.vignette_start = picture.vignette_start;
        push.grain = picture.grain;
        push.grain_seed = static_cast<u32>(m_device.frames_completed() & 0xffffffu);
        push.grain_cell = std::max(m_shown_scale, 1.0f);
    }
    // What the weather has left on the lens: the same pass, a bit and four numbers.
    const float lens_wet = finite_in(frame.lens_wet, 0.0f, 1.0f, 0.0f), lens_frost = finite_in(frame.lens_frost, 0.0f, 1.0f, 0.0f);
    m_stats.lens = lit_view && (lens_wet > 0.0f || lens_frost > 0.0f);
    if (m_stats.lens) {
        push.flags |= 0x10000u;
        const auto fraction = [](float v) { return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f)); };
        push.lens_wet_frost = fraction(lens_wet) | (fraction(lens_frost) << 16);
        const auto round = [](double s) { return std::isfinite(s) ? static_cast<float>(std::fmod(std::max(s, 0.0), 3600.0)) : 0.0f; };
        push.lens_clock = round(frame.lens_seconds);
        push.lens_run = round(frame.lens_run_seconds);
    }
    if (lit_view) push.flags |= colour_filter_bits(settings); // (a colour-blind filter: bits alone)
    if (local_on) {
        push.flags |= 0x20000u;
        push.local_grid = m_device.read_descriptor(m_local_blur);
        // (Around where global exposure put the view's mean: a night it holds dark stays dark.)
        const float grey = settings.auto_exposure && m_scene_measured && m_frame_exposure > 0.0f
                               ? std::clamp(m_scene_stops + std::log2(m_frame_exposure), -12.0f, 4.0f)
                               : std::log2(k_middle_grey);
        const auto bits = [](float v, float most) { return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * most)); };
        push.local_look = bits(local.highlights, 255.0f) | (bits(local.shadows, 255.0f) << 8) | (bits((grey + 12.0f) / 16.0f, 65535.0f) << 16);
    }
    cmd.push(push);
    cmd.draw(3);
    ++m_stats.post_draws;
    cmd.end_render_pass();
    cmd.end_timing();
    m_bloom_on = bloom;
}

void Renderer::finish_stats(const FrameData& data) {
    m_stats.hdr = m_hdr;
    m_stats.hdr_peak_nits = m_hdr ? m_display.peak : 0.0f;
    m_stats.hdr_paper_white_nits = m_hdr ? m_display.paper : 0.0f;
    copy_streaming_stats();
    m_stats.auto_exposure = m_measure_exposure;
    m_stats.exposure = m_frame_exposure;
    m_stats.exposure_measured = m_auto_on && m_exposure_known;
    m_stats.scene_stops = m_scene_stops;
    m_stats.bright_stops = m_scene_measured ? m_bright_stops : std::numeric_limits<float>::quiet_NaN();
    m_stats.exposure_bins = m_scene_bins; // (k_exposure_bins of them)
    m_stats.outside_stops = m_outside_stops;
    m_stats.bloom = m_bloom_on;
    m_stats.materials = data.material_count;
    m_stats.cells = m_cells_count;
    m_stats.cells_changed = m_cells_changed;
    m_stats.decals = data.tile_columns != 0 ? static_cast<u32>(m_decal_bins->decals.size()) : 0;
    m_stats.decal_overflow = m_decal_bins->overflow;
    m_stats.lights = data.light_count;
    m_stats.light_overflow = m_light_bins->overflow;
    m_stats.light_lamps = data.light_count != 0 ? m_light_bins->lamps : 0u;
    m_stats.lights_merged = data.light_count != 0 ? m_light_bins->merged : 0u;
    m_stats.lights_hidden = m_light_bins->hidden;
    m_stats.lights_boxed = m_light_bins->boxed;
    m_stats.lights_box_hidden = m_light_bins->box_hidden;
    m_stats.lights_box_untried = m_light_bins->box_untried;
    m_stats.lamp_boxes_known = m_local_shadows->bounds_whole();
    m_stats.lamp_faces_read = m_local_shadows->faces_read();
    m_stats.lamp_readings_refused = m_local_shadows->readings_refused();
    m_stats.lamp_box_forgets = m_local_shadows->forgets();
    m_stats.lamp_faces_measured = m_local_planned ? m_local_shadows->measured() : 0u;
    m_stats.local_shadows = data.local_shadows;
    m_stats.local_shadow_drawn = m_local_drawn;
    m_stats.local_shadow_culls = m_local_culls;
    m_stats.local_shadow_waiting = m_local_planned ? m_local_shadows->waiting() : 0u;
    m_stats.local_shadow_tiles = m_local_shadows->tiles_used();
    m_stats.local_shadow_small = m_local_planned ? m_local_shadows->small() : 0u;
    m_stats.local_shadow_no_room = m_local_planned ? m_local_shadows->no_room() : 0u;
}

void Renderer::draw_voxels(rhi::CommandList& cmd, rhi::TextureHandle target, const FrameData& data,
                           const Vec3& background) {
    cmd.begin_timing("voxel view");
    if (m_gi_on && data.voxel_levels.data != nullptr) {
        cmd.barrier(m_voxel_light, rhi::ResourceState::shader_write); // after lighting's writes
        if (lamps_in_voxels()) cmd.barrier(m_voxel_lamps, rhi::ResourceState::shader_write);
    }
    rhi::RenderPassDesc pass;
    const Vec3 clear = on_screen(background);
    pass.colors[0] = {target, rhi::LoadOp::clear, {clear.x, clear.y, clear.z, 1.0f}};
    cmd.begin_render_pass(pass);
    if (data.voxel_levels.data != nullptr) {
        cmd.set_pipeline(m_hdr ? m_voxel_view_hdr : m_voxel_view);
        gpu::VoxelPush push{};
        push.frame = data.frame.descriptor;
        push.frame_offset = data.frame.offset;
        push.pool = m_device.read_descriptor(m_voxels->pool());
        push.table = m_device.read_descriptor(m_voxels->table());
        push.levels = data.voxel_levels.descriptor;
        push.levels_offset = data.voxel_levels.offset;
        push.level_count = m_voxels->levels();
        push.bricks_per_axis = static_cast<u32>(m_voxels->clipmap().desc().bricks_per_axis);
        set4(push.background, background, 1.0f);
        push.light = push.pool;
        push.lamps = push.pool;
        if (m_gi_on) {
            push.light = m_device.write_descriptor(m_voxel_light);
            push.light_on = 1;
            if (lamps_in_voxels()) {
                push.lamps = m_device.write_descriptor(m_voxel_lamps);
                push.lamps_on = 1;
            }
        }
        cmd.push(push);
        cmd.draw(3);
        ++m_stats.draws;
    }
    cmd.end_render_pass();
    cmd.end_timing();
}

Vec3 Renderer::on_screen(const Vec3& c) const { return m_hdr ? hdr10_encode(c, m_display.paper) : c; }

void Renderer::smaa(rhi::CommandList& cmd, rhi::TextureHandle target, const Vec3& background) {
    gpu::SmaaPush push{};
    push.metrics[0] = 1.0f / static_cast<float>(m_width);
    push.metrics[1] = 1.0f / static_cast<float>(m_height);
    push.metrics[2] = static_cast<float>(m_width);
    push.metrics[3] = static_cast<float>(m_height);
    push.color = m_device.read_descriptor(m_color);
    push.edges = m_device.read_descriptor(m_edges);
    push.weights = m_device.read_descriptor(m_weights);
    push.area = m_device.read_descriptor(m_smaa_area);
    push.search = m_device.read_descriptor(m_smaa_search);
    push.hdr_white = m_hdr ? 1.0f / std::max(hdr10_encode({1.0f, 1.0f, 1.0f}, m_display.paper).y, 1e-3f) : 0.0f;
    // Each pass reads the one before. The first two clear to zero: the
    // edges pass skips pixels without an edge, and zero means "none".
    const auto pass = [&](rhi::PipelineHandle pipeline, rhi::TextureHandle out, rhi::Color clear) {
        rhi::RenderPassDesc desc;
        desc.colors[0] = {out, rhi::LoadOp::clear, clear};
        cmd.begin_render_pass(desc);
        cmd.set_pipeline(pipeline);
        cmd.push(push);
        cmd.draw(3);
        cmd.end_render_pass();
        ++m_stats.post_draws;
    };
    cmd.barrier(m_color, rhi::ResourceState::shader_read);
    cmd.barrier(m_smaa_area, rhi::ResourceState::shader_read); // no-ops once there
    cmd.barrier(m_smaa_search, rhi::ResourceState::shader_read);
    const rhi::Color zero{0.0f, 0.0f, 0.0f, 0.0f};
    pass(m_smaa_edges, m_edges, zero);
    cmd.barrier(m_edges, rhi::ResourceState::shader_read);
    pass(m_smaa_weights, m_weights, zero);
    cmd.barrier(m_weights, rhi::ResourceState::shader_read);
    // Every pixel is written; the clear (cheap) keeps the target's contents
    // defined where no draw is recorded, as on the null device.
    pass(m_hdr ? m_smaa_blend_hdr : m_smaa_blend, target, {background.x, background.y, background.z, 1.0f});
}

void Renderer::shrink(rhi::CommandList& cmd, rhi::TextureHandle target, const Vec3& background) {
    const rhi::TextureDesc* to = m_device.describe(target);
    if (to == nullptr || !m_super.valid()) {
        return;
    }
    cmd.begin_timing("supersampling");
    gpu::ShrinkPush push{};
    push.scale[0] = static_cast<float>(m_width) / static_cast<float>(std::max(to->width, 1u));
    push.scale[1] = static_cast<float>(m_height) / static_cast<float>(std::max(to->height, 1u));
    push.size[0] = static_cast<float>(m_width);
    push.size[1] = static_cast<float>(m_height);
    push.color = m_device.read_descriptor(m_super);
    push.hdr = m_hdr ? 1u : 0u;
    cmd.barrier(m_super, rhi::ResourceState::shader_read);
    rhi::RenderPassDesc desc;
    // Every pixel is written; the clear keeps the target's contents defined
    // where no draw is recorded, as on the null device.
    desc.colors[0] = {target, rhi::LoadOp::clear, {background.x, background.y, background.z, 1.0f}};
    cmd.begin_render_pass(desc);
    cmd.set_pipeline(m_hdr ? m_shrink_hdr : m_shrink);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
    ++m_stats.post_draws;
    cmd.end_timing();
}

void Renderer::show_picture(rhi::CommandList& cmd, rhi::TextureHandle picture, rhi::TextureHandle target, float paper_white_nits) {
    // (Copied: the device's descriptions may move.)
    const rhi::TextureDesc* from = m_device.describe(picture);
    const rhi::TextureDesc* to = m_device.describe(target);
    if (from == nullptr || to == nullptr) return;
    const bool hdr = to->format == rhi::Format::rgb10a2_unorm;
    gpu::ShrinkPush push{};
    push.scale[0] = static_cast<float>(from->width) / static_cast<float>(std::max(to->width, 1u));
    push.scale[1] = static_cast<float>(from->height) / static_cast<float>(std::max(to->height, 1u));
    push.size[0] = static_cast<float>(from->width);
    push.size[1] = static_cast<float>(from->height);
    push.color = m_device.read_descriptor(picture);
    push.looks = 1u;
    push.paper_white = hdr ? (std::isfinite(paper_white_nits) ? std::clamp(paper_white_nits, 80.0f, 1000.0f) : 200.0f) : 0.0f;
    cmd.barrier(picture, rhi::ResourceState::shader_read);
    rhi::RenderPassDesc desc;
    desc.colors[0] = {target, rhi::LoadOp::clear, {0.0f, 0.0f, 0.0f, 1.0f}};
    cmd.begin_render_pass(desc);
    cmd.set_pipeline(hdr ? m_shrink_hdr : m_shrink);
    cmd.push(push);
    cmd.draw(3);
    cmd.end_render_pass();
}

void Renderer::copy_streaming_stats() {
    m_stats.textures = static_cast<u32>(m_textures.size() - m_free_textures.size());
    m_stats.texture_bytes = m_texture_bytes;
    m_stats.texture_stream_bytes = m_texture_streamed;
    m_stats.texture_feedback = m_feedback_on;
    m_stats.textures_changing = 0;
    for (const u32 slot : m_texture_changes) {
        const TextureSlot& t = m_textures[slot];
        m_stats.textures_changing += t.handle.valid() && t.target != t.first_mip ? 1u : 0u;
    }
    m_stats.skinned_meshes = static_cast<u32>(m_skinned.size());
    m_stats.posed = m_posed;
    m_stats.posed_clusters = m_posed_clusters;
    const StreamingStats& s = m_streamer->stats();
    m_stats.pool_bytes = s.pool_bytes;
    m_stats.pool_used_bytes = s.used_bytes;
    m_stats.resident_groups = s.resident_groups;
    m_stats.total_groups = s.total_groups;
    m_stats.streamed_in = s.loaded;
    m_stats.evicted = s.evicted;
    m_stats.waiting = s.waiting;
    const VoxelStats& v = m_voxels->stats();
    m_stats.voxel_bricks = v.bricks;
    m_stats.voxel_capacity = v.capacity;
    m_stats.voxel_pending = v.pending;
    m_stats.voxel_built = v.built;
    m_stats.voxel_missing = v.missing;
    m_stats.voxel_overflow = v.overflow;
    m_stats.voxel_cpu_ms = v.cpu_ms;
    m_stats.voxel_rebuilds = v.rebuilds;
    m_stats.voxel_waiting = v.waiting;
    m_stats.voxel_building = v.building;
    m_stats.voxel_changes = v.changes;
    m_stats.voxel_marked = v.marked;
    m_stats.voxel_owed = v.owed;
    m_stats.voxel_looks = v.looks;
    m_stats.voxel_shift_ms = v.shift_ms;
    m_stats.voxel_changes_ms = v.changes_ms;
    m_stats.voxel_find_ms = v.find_ms;
    m_stats.voxel_bricks_ms = v.bricks_ms;
    m_stats.voxel_begun_here = v.begun_here;
    m_stats.voxel_begun_rescued = v.begun_rescued;
    m_stats.voxel_partial = v.partial;
    m_stats.voxel_stalled_ms = v.stalled_ms;
    m_stats.voxel_handoff_ms = v.handoff_ms;
    m_stats.far_field = m_far_field;
    m_stats.far_culled = m_far_culled;
    m_stats.cells_whole = m_cells_whole;
    m_stats.cells_past = m_cells_past;
    m_stats.cells_held = m_cells_held;
    m_stats.cells_split = m_cells_split;
    m_stats.cells_looked = m_cells_looked;
    m_stats.cells_renewed = m_cells_renewed;
    const ShadowStats& sh = m_shadows->stats();
    m_stats.shadows = m_shadows_on;
    m_stats.shadow_pages = m_shadows_on ? sh.resident : 0u;
    m_stats.shadow_capacity = sh.capacity;
    m_stats.shadow_drawn = m_shadows_on ? sh.drawn : 0u;
    m_stats.shadow_swayed = m_shadows_on ? sh.swayed : 0u;
    m_stats.shadow_giant = m_shadows_on ? sh.giant : 0u;
    m_stats.shadow_previous = m_shadows_on && m_shadows->has_previous();
    m_stats.shadow_current_weight = m_shadows_on ? m_shadows->current_weight() : 1.0f;
    m_stats.shadow_skin_tracked = m_shadows_on ? m_skin_tracked : 0u;
    m_stats.shadow_skin_moved = m_shadows_on ? m_skin_moved : 0u;
    m_stats.shadow_soft_reach = m_shadows_on ? m_soft_reach : 0.0f;
    m_stats.shadow_waiting = m_shadows_on ? sh.waiting : 0u;
    m_stats.shadow_behind = m_shadows_on ? sh.behind : 0u;
    m_stats.shadow_missing = m_shadows_on ? sh.missing : 0u;
    m_stats.shadow_draws = m_shadow_draws;
    const VoxelLightStats& gi = m_light_plan->stats();
    m_stats.gi = m_gi_on;
    m_stats.gi_lit = gi.lit;
    m_stats.gi_cleared = gi.cleared;
    m_stats.gi_waiting = gi.waiting;
    m_stats.gi_allowed = m_gi_on ? m_gi_allowed : 0u;
    m_stats.gi_ms_per_brick = m_gi_on ? m_gi_budget->ms_per_brick() : 0.0f;
    m_stats.gi_fixed_ms = m_gi_on ? m_gi_budget->fixed_ms() : 0.0f;
    m_stats.gi_lamps = m_gi_on ? m_gi_lamps : 0u;
    m_stats.glowing = m_glow_lights->glowing();
    m_stats.glow_lights = static_cast<u32>(m_glow_lights->lights().size());
    m_stats.gi_bodies = m_gi_on ? m_gi_bodies : 0u;
}

bool Renderer::ensure_voxel_light() {
    if (!m_voxel_light.valid() && !m_voxel_light_failed) {
        rhi::BufferDesc desc;
        // Two slots a voxel (voxel_gi.slang's light_slot): a thin voxel's light for each face. A word each, and at
        // the end a byte each: how bright the face was by its brick alone (voxel_light.slang's own_light).
        desc.size = u64{m_voxels->capacity()} * voxel::k_brick_voxels * 2 * (4 + 1);
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "voxel light";
        m_voxel_light = m_device.create_buffer(desc);
        if (!m_voxel_light.valid()) {
            // Not tried again every frame (a failing 160 MiB allocation each
            // frame would hitch); turning gi off and on tries again.
            m_voxel_light_failed = true;
            log_error("render", "could not create the voxel light pool (out of GPU memory?); no global illumination");
            return false;
        }
    }
    // The lamps' words beside it, made with it (never mid-play: a buffer
    // made then would hitch).
    if (m_voxel_light.valid() && !m_voxel_lamps.valid() && !m_voxel_lamps_failed) {
        rhi::BufferDesc desc;
        desc.size = u64{m_voxels->capacity()} * voxel::k_brick_voxels * 2 * 4; // (laid out as the light)
        desc.usage = rhi::BufferUsage::shader_read | rhi::BufferUsage::shader_write;
        desc.name = "voxel lamps";
        m_voxel_lamps = m_device.create_buffer(desc);
        if (!m_voxel_lamps.valid()) {
            m_voxel_lamps_failed = true;
            log_error("render", "could not create the voxel lamp words (out of GPU memory?); lamps not in global illumination");
        }
    }
    return m_voxel_light.valid();
}

bool Renderer::ensure_near() {
    if (m_near_ready) return true;
    if (!m_near_albedo.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba8_unorm;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = "near light: diffuse colour";
        m_near_albedo = m_device.create_texture(desc);
    }
    for (rhi::TextureHandle* t : {&m_near_raw, &m_near}) {
        if (t->valid()) continue;
        rhi::TextureDesc desc;
        desc.width = m_ao_width;
        desc.height = m_ao_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = t == &m_near ? "near light" : "near light (noisy)";
        *t = m_device.create_texture(desc);
    }
    m_near_ready = m_near_albedo.valid() && m_near_raw.valid() && m_near.valid() && m_near_gather.valid() &&
                   m_near_denoise.valid() && m_near_add.valid();
    return m_near_ready;
}

// The near light (near_light.slang): gathered at half size from this frame's radiance, denoised,
// and added to it over the screen, times what shading left of each pixel's diffuse colour.
void Renderer::add_near_light(rhi::CommandList& cmd, const FrameData& data, const RenderSettings& settings,
                              rhi::TextureHandle radiance) {
    cmd.begin_timing("near light");
    cmd.barrier(radiance, rhi::ResourceState::shader_read);
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    cmd.barrier(m_near_raw, rhi::ResourceState::shader_write);
    gpu::NearPush near{};
    near.frame = data.frame.descriptor;
    near.frame_offset = data.frame.offset;
    near.depth = m_device.read_descriptor(m_depth);
    near.radiance = m_device.read_descriptor(radiance);
    near.source = near.depth;
    near.target = m_device.write_descriptor(m_near_raw);
    near.width = m_ao_width;
    near.height = m_ao_height;
    near.albedo = near.depth;
    const float radius = settings.ambient_occlusion_radius;
    near.radius = std::isfinite(radius) ? std::clamp(radius, 0.1f, 4.0f) : 1.0f; // (ambient occlusion's)
    near.strength = near_strength(settings);
    cmd.set_pipeline(m_near_gather);
    cmd.push(near);
    cmd.dispatch((m_ao_width + 7) / 8, (m_ao_height + 7) / 8);
    cmd.barrier(m_near_raw, rhi::ResourceState::shader_read);
    cmd.barrier(m_near, rhi::ResourceState::shader_write);
    near.source = m_device.read_descriptor(m_near_raw);
    near.target = m_device.write_descriptor(m_near);
    cmd.set_pipeline(m_near_denoise);
    cmd.push(near);
    cmd.dispatch((m_ao_width + 7) / 8, (m_ao_height + 7) / 8);
    cmd.barrier(m_near, rhi::ResourceState::shader_read);
    cmd.barrier(m_near_albedo, rhi::ResourceState::shader_read);
    cmd.barrier(radiance, rhi::ResourceState::render_target);
    near.source = m_device.read_descriptor(m_near);
    near.albedo = m_device.read_descriptor(m_near_albedo);
    near.target = 0;
    rhi::RenderPassDesc pass;
    pass.colors[0] = {radiance, rhi::LoadOp::load, {0.0f, 0.0f, 0.0f, 0.0f}};
    cmd.begin_render_pass(pass);
    cmd.set_pipeline(m_near_add);
    cmd.push(near);
    cmd.draw(3);
    ++m_stats.post_draws;
    cmd.end_render_pass();
    cmd.end_timing();
}

bool Renderer::ensure_subsurface() {
    if (m_subsurface[0].valid() && m_subsurface[1].valid() && m_skin_color.valid()) return true;
    for (u32 i = 0; i < 2; ++i) {
        if (m_subsurface[i].valid()) continue;
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba16_float;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write |
                     (i == 0 ? rhi::TextureUsage::render_target : rhi::TextureUsage{});
        desc.name = i == 0 ? "skin: light to spread, then all the light" : "skin: light spread across";
        m_subsurface[i] = m_device.create_texture(desc);
    }
    if (!m_skin_color.valid()) {
        rhi::TextureDesc desc;
        desc.width = m_width;
        desc.height = m_height;
        desc.format = rhi::Format::rgba8_unorm;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::render_target;
        desc.name = "skin: its colour laid on after the spread";
        m_skin_color = m_device.create_texture(desc);
    }
    if (m_subsurface[0].valid() && m_subsurface[1].valid() && m_skin_color.valid()) return true;
    if (!m_subsurface_logged) {
        m_subsurface_logged = true; // (tried again each frame, logged once)
        log_error("render", "could not create the skin's subsurface scattering textures (out of GPU memory?)");
    }
    return false;
}

void Renderer::spread_skin(rhi::CommandList& cmd, const FrameData& data, const rhi::TransientMemory& kernel) {
    cmd.begin_timing("subsurface scattering");
    gpu::SubsurfacePush p{};
    p.frame = data.frame.descriptor;
    p.frame_offset = data.frame.offset;
    p.depth = m_device.read_descriptor(m_depth);
    p.kernel = kernel.descriptor;
    p.kernel_offset = kernel.offset;
    p.width = m_width;
    p.height = m_height;
    p.taps = k_subsurface_taps;
    cmd.barrier(m_depth, rhi::ResourceState::shader_read);
    cmd.set_pipeline(m_subsurface_pass);
    // Across: [0] into [1].
    cmd.barrier(m_subsurface[0], rhi::ResourceState::shader_read);
    cmd.barrier(m_subsurface[1], rhi::ResourceState::shader_write);
    p.source = m_device.read_descriptor(m_subsurface[0]);
    p.radiance = p.source;
    p.target = m_device.write_descriptor(m_subsurface[1]);
    p.direction = 0;
    cmd.push(p);
    cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
    // Down, added to the rest of the light: [1] and the radiance into [0].
    cmd.barrier(m_subsurface[1], rhi::ResourceState::shader_read);
    cmd.barrier(m_radiance, rhi::ResourceState::shader_read);
    cmd.barrier(m_skin_color, rhi::ResourceState::shader_read);
    cmd.barrier(m_subsurface[0], rhi::ResourceState::shader_write);
    p.color = m_device.read_descriptor(m_skin_color);
    p.source = m_device.read_descriptor(m_subsurface[1]);
    p.radiance = m_device.read_descriptor(m_radiance);
    p.target = m_device.write_descriptor(m_subsurface[0]);
    p.direction = 1;
    cmd.push(p);
    cmd.dispatch((m_width + 7) / 8, (m_height + 7) / 8);
    cmd.barrier(m_subsurface[0], rhi::ResourceState::shader_read);
    cmd.end_timing();
}

rhi::TransientMemory Renderer::land_heights(rhi::CommandList& cmd, const FrameInput& frame) {
    if (m_land_memory.data == nullptr && m_land_map->on()) {
        constexpr usize k_cells = usize{LandMap::k_side} * LandMap::k_side;
        m_land_memory = cmd.allocate(static_cast<u32>(k_cells * sizeof(float)));
        if (m_land_memory.data != nullptr) {
            m_land_map->write(frame.view.position, {reinterpret_cast<float*>(m_land_memory.data), k_cells});
        }
    }
    return m_land_memory;
}

bool Renderer::light_voxels(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame) {
    m_gi_lamps = 0;
    m_gi_bodies = 0;
    if (!m_gi_on) {
        return true;
    }
    // ("gi" times the lighting alone, as the bricks a frame are held to it: not the new bricks'
    // clears, as many as the voxel world placed, a plain fill before it.)
    const std::span<const u32> clears = m_light_plan->clears();
    bool timed = false;
    // The jobs with the lamps reaching each brick (lamps off: none, their
    // words lit to nothing).
    if ((frame.settings.local_lights && !frame.lights.empty()) || !m_glow_lights->lights().empty()) m_voxel_lamps_seen = true;
    const bool lamps = lamps_in_voxels();
    std::span<const gpu::LightJob> jobs = m_light_plan->jobs();
    if (lamps) {
        std::span<const LocalLight> lit = frame.settings.local_lights ? frame.lights : std::span<const LocalLight>{};
        if (!m_glow_lights->lights().empty()) {
            m_voxel_lit_by.assign(lit.begin(), lit.end());
            m_voxel_lit_by.insert(m_voxel_lit_by.end(), m_glow_lights->lights().begin(), m_glow_lights->lights().end());
            lit = m_voxel_lit_by;
        }
        m_voxel_lamp_lists->list(lit, jobs, m_voxels->clipmap(), frame.view.position);
        jobs = m_voxel_lamp_lists->jobs();
    }
    // And with the characters' capsules each brick takes (none: the jobs as they are).
    const bool bodies = frame.settings.gi_characters && !frame.occluders.empty() && !jobs.empty();
    if (bodies) {
        m_voxel_body_lists->list(frame.occluders, jobs, m_voxels->clipmap(), frame.view.position,
                                 normalize_or_zero(frame.lighting.sun_direction));
        if (!m_voxel_body_lists->entries().empty()) jobs = m_voxel_body_lists->jobs();
    }
    if (data.voxel_levels.data == nullptr) {
        m_light_plan->lost(); // out of memory: nothing lit, the clears again next time
    } else if (!clears.empty() || !jobs.empty()) {
        gpu::LightPush push{};
        push.frame = data.frame.descriptor;
        push.frame_offset = data.frame.offset;
        push.pool = m_device.read_descriptor(m_voxels->pool());
        push.table = m_device.read_descriptor(m_voxels->table());
        push.levels = data.voxel_levels.descriptor;
        push.levels_offset = data.voxel_levels.offset;
        push.level_count = m_voxels->levels();
        push.bricks_per_axis = static_cast<u32>(m_voxels->clipmap().desc().bricks_per_axis);
        push.light = m_device.write_descriptor(m_voxel_light);
        push.smooth_cones = frame.settings.gi_smooth_cones ? 1u : 0u;
        push.lamps = push.light;
        push.lamp_lights = data.frame.descriptor;
        push.bodies = data.frame.descriptor; // (never loaded: no job lists any)
        push.land = data.frame.descriptor;   // (nor this with land_on 0)
        if (!jobs.empty()) {
            const rhi::TransientMemory land = land_heights(cmd, frame);
            if (land.data != nullptr) {
                push.land = land.descriptor;
                push.land_offset = land.offset;
                m_land_map->corner(frame.view.position, push.land_x, push.land_z);
                push.land_on = 1;
            }
        }
        if (bodies && !m_voxel_body_lists->entries().empty()) {
            // This frame's bodies, then the jobs' entries.
            const std::vector<gpu::VoxelBody>& bs = m_voxel_body_lists->bodies();
            const std::vector<u32>& es = m_voxel_body_lists->entries();
            const usize body_bytes = bs.size() * sizeof(gpu::VoxelBody);
            const rhi::TransientMemory up = cmd.allocate(static_cast<u32>(body_bytes + es.size() * 4));
            if (up.data == nullptr) {
                jobs = lamps ? std::span<const gpu::LightJob>(m_voxel_lamp_lists->jobs()) : m_light_plan->jobs(); // lit without them this time
            } else {
                std::memcpy(up.data, bs.data(), body_bytes);
                std::memcpy(up.data + body_bytes, es.data(), es.size() * 4);
                push.bodies = up.descriptor;
                push.bodies_offset = up.offset;
                push.body_entries_offset = up.offset + static_cast<u32>(body_bytes);
                m_gi_bodies = m_voxel_body_lists->listed();
            }
        }
        cmd.barrier(m_voxel_light, rhi::ResourceState::shader_write); // after last frame's reads
        if (lamps) {
            push.lamps = m_device.write_descriptor(m_voxel_lamps);
            push.lamps_on = 1;
            cmd.barrier(m_voxel_lamps, rhi::ResourceState::shader_write);
            // This frame's lamps, then the jobs' entries.
            const std::vector<gpu::Light>& ls = m_voxel_lamp_lists->lights();
            const std::vector<u32>& es = m_voxel_lamp_lists->entries();
            const usize light_bytes = ls.size() * sizeof(gpu::Light);
            const usize total = light_bytes + std::max<usize>(es.size(), 1) * 4;
            const rhi::TransientMemory up = cmd.allocate(static_cast<u32>(total));
            if (up.data == nullptr) {
                m_voxel_lamp_lists->drop(); // lit without lamps this time
                for (gpu::LightJob& j : m_voxel_body_lists->jobs()) j.lamp_count = 0; // (its copy of them too)
            } else {
                if (light_bytes > 0) std::memcpy(up.data, ls.data(), light_bytes);
                if (!es.empty()) std::memcpy(up.data + light_bytes, es.data(), es.size() * 4);
                push.lamp_lights = up.descriptor;
                push.lamp_lights_offset = up.offset;
                push.lamp_entries_offset = up.offset + static_cast<u32>(light_bytes);
            }
        }
        if (!clears.empty()) {
            const rhi::TransientMemory list = cmd.upload_array(clears);
            if (list.data == nullptr) {
                m_light_plan->lost();
                return false; // bricks not cleared would read another brick's light
            }
            {
                cmd.set_pipeline(m_light_clear);
                push.jobs = list.descriptor;
                for (usize first = 0; first < clears.size(); first += 65535) { // groups per dimension
                    push.jobs_offset = list.offset + static_cast<u32>(first * 4);
                    push.count = static_cast<u32>(std::min<usize>(clears.size() - first, 65535));
                    cmd.push(push);
                    cmd.dispatch(voxel::k_brick_voxels / 4 / 64, push.count);
                }
                cmd.barrier(m_voxel_light, rhi::ResourceState::shader_write); // cleared before lit
                if (lamps) cmd.barrier(m_voxel_lamps, rhi::ResourceState::shader_write);
            }
        }
        cmd.begin_timing("gi");
        timed = true;
        if (!jobs.empty()) {
            const rhi::TransientMemory list = cmd.upload_array(jobs);
            if (list.data != nullptr) {
                push.jobs = list.descriptor;
                push.jobs_offset = list.offset;
                push.count = static_cast<u32>(jobs.size());
                cmd.set_pipeline(m_light_voxels);
                cmd.push(push);
                cmd.dispatch(push.count); // (a thread per voxel)
                m_gi_lamps = lamps ? m_voxel_lamp_lists->lit() : 0u;
            } else {
                m_light_plan->lost(); // lit next frame instead (they read as not lit meanwhile)
            }
        }
        cmd.end_timing();
    }
    if (!timed) {
        cmd.begin_timing("gi"); // (nothing to do: still in the timings, as every frame with it on)
        cmd.end_timing();
    }
    return true;
}

bool Renderer::ensure_sky_targets() {
    if (m_sky_failed) {
        return false;
    }
    const auto make = [this](rhi::TextureHandle& t, u32 w, u32 h, rhi::Format format, const char* name) {
        if (t.valid()) {
            return;
        }
        rhi::TextureDesc desc;
        desc.width = w;
        desc.height = h;
        desc.format = format;
        desc.usage = rhi::TextureUsage::sampled | rhi::TextureUsage::shader_write;
        desc.name = name;
        t = m_device.create_texture(desc);
    };
    if (!m_cloud_map.valid() || !m_cloud_noise.valid()) {
        m_cloud_map_made = false;
    }
    if (!m_cloud_map_made || !m_high_cloud_map.valid()) {
        m_high_cloud_rows = 0; // (made from the pattern)
    }
    if (!m_cloud_stir[0].valid() || !m_cloud_stir[1].valid()) {
        m_stir_kept = false; // (made new: nothing in them yet)
    }
    make(m_sky_view, k_sky_view_width, k_sky_view_height, rhi::Format::rgba16_float, "sky view");
    make(m_cloud_map, k_cloud_map_size, k_cloud_map_size, rhi::Format::rgba8_unorm, "cloud pattern");
    make(m_high_cloud_map, k_high_cloud_map_size, k_high_cloud_map_size, rhi::Format::rgba8_unorm, "high clouds' pattern");
    {
        const std::span<const std::uint8_t> kinds[3] = {assets::cirrus_wispy(), assets::cirrus_streaky(), assets::cirrus_round()};
        for (u32 k = 0; k < 3; ++k) {
            if (m_high_cloud_kinds[k].valid()) {
                continue;
            }
            rhi::TextureDesc desc;
            desc.width = k_high_cloud_kind_size;
            desc.height = k_high_cloud_kind_size;
            desc.format = rhi::Format::bc4_unorm;
            desc.usage = rhi::TextureUsage::sampled;
            desc.mips = k_high_cloud_kind_mips;
            desc.name = "high clouds' kind";
            if (kinds[k].size() == rhi::texture_bytes(desc)) {
                m_high_cloud_kinds[k] = m_device.create_texture(desc, kinds[k]);
            } else {
                log_error("render", "a built-in high cloud texture is not the size its description has (assets/cirrus_*.bc4)");
            }
        }
    }
    make(m_cloud_noise, k_cloud_noise_atlas, k_cloud_noise_atlas, rhi::Format::rgba8_unorm, "cloud billows");
    make(m_cloud_stir[0], k_stir_size, k_stir_size, rhi::Format::rgba16_float, "cloud stir");
    make(m_cloud_stir[1], k_stir_size, k_stir_size, rhi::Format::rgba16_float, "cloud stir");
    make(m_cloud_shadow, k_cloud_shadow_size, k_cloud_shadow_size, rhi::Format::rgba16_float, "cloud shadows");
    make(m_cover, k_cover_size, k_cover_rows, rhi::Format::r32_float, "weather: cover from above");
    make(m_cover_falling, k_cover_size, 2 * k_cover_size, rhi::Format::r32_float, "weather: cover from above, with big bodies");
    for (rhi::TextureHandle& t : m_shelter) {
        if (!t.valid()) m_shelter_held = false;
        make(t, k_shelter_cells * k_shelter_layers, k_shelter_cells, rhi::Format::rgba16_float, "weather: how open the air is");
    }
    const u32 hw = std::max((m_width + 1) / 2, 1u);
    const u32 hh = std::max((m_height + 1) / 2, 1u);
    make(m_clouds_a, hw, hh, rhi::Format::rgba16_float, "clouds: light");
    make(m_clouds_b, hw, hh, rhi::Format::rgba16_float, "clouds: distances");
    make(m_clouds_raw, hw, hh, rhi::Format::rgba16_float, "clouds: light as marched");
    make(m_clouds_raw_b, hw, hh, rhi::Format::rgba16_float, "clouds: distances as marched");
    make(m_sky_multi, k_multi_size, k_multi_size, rhi::Format::rgba16_float, "sky: light scattered many times");
    make(m_sky_aerial, k_aerial_size * k_aerial_size, k_aerial_size, rhi::Format::rgba16_float, "sky: the air over the view");
    make(m_sky_aerial_through, k_aerial_size * k_aerial_size, k_aerial_size, rhi::Format::rgba16_float,
         "sky: what comes through the air over the view");
    make(m_air_light, k_fog_light_width * k_fog_light_slices, k_fog_light_height * 2, rhi::Format::rgba16_float,
         "sky: the light in the air");
    make(m_zone_fog[0], k_zone_fog_width * k_zone_fog_marks, k_zone_fog_height, rhi::Format::rgba16_float,
         "sky: the weather zones' fog over the view");
    make(m_zone_fog[1], k_zone_fog_width * k_zone_fog_marks, k_zone_fog_height, rhi::Format::rgba16_float,
         "sky: the weather zones' fog over a mirror's view");
    if (!m_sky_ambient.valid()) {
        m_sky_ambient_made = false;
    }
    if (!m_sky_multi.valid()) {
        m_sky_multi_haze = -1.0f;
    }
    if (!m_aurora_map.valid() && m_aurora_kept != nullptr) {
        *m_aurora_kept = {}; // (made new: nothing in it yet)
    }
    make(m_aurora_map, k_aurora_map_size, k_aurora_map_size + k_aurora_soft_size, rhi::Format::rgba16_float, "sky: aurora");
    make(m_sky_ambient, 9, 1, rhi::Format::rgba16_float, "sky: its light from all round");
    if (!m_sky_view.valid() || !m_cloud_map.valid() || !m_high_cloud_map.valid() || !m_high_cloud_kinds[0].valid() || !m_high_cloud_kinds[1].valid() || !m_high_cloud_kinds[2].valid() || !m_cloud_noise.valid() || !m_cloud_shadow.valid() || !m_cover.valid() || !m_cover_falling.valid() || !m_shelter[0].valid() || !m_shelter[1].valid() || !m_clouds_a.valid() ||
        !m_clouds_b.valid() || !m_clouds_raw.valid() || !m_clouds_raw_b.valid() || !m_sky_multi.valid() || !m_sky_aerial.valid() || !m_sky_aerial_through.valid() ||
        !m_sky_ambient.valid() || !m_air_light.valid() || !m_zone_fog[0].valid() || !m_zone_fog[1].valid() || !m_aurora_map.valid()) {
        m_sky_failed = true;
        log_error("render", "could not create the sky's textures (out of GPU memory?); the flat sky stays");
        return false;
    }
    return true;
}

// The cover map's two squares round the camera, each snapped to its own texels, and which of them this frame draws.
void Renderer::place_cover(const DVec3& cam, CoverSquare (&now)[2], bool (&draw)[2]) const {
    // One of the two is drawn a frame, in turns, so both cost what the wide one alone did; both when there is
    // none yet, or when the camera has gone past where the one held serves (a jump, a fast flight).
    const double texels[2] = {k_cover_metres / k_cover_size, k_cover_near};
    const auto corner = [](double at, double metres) {
        return std::floor((at - 0.5 * metres * k_cover_size) / metres) * metres;
    };
    for (int i = 0; i < 2; ++i) {
        now[i] = {corner(cam.x, texels[i]), cam.y, corner(cam.z, texels[i]), true};
        draw[i] = (i == 1) == m_cover_next;
        const CoverSquare& held = m_cover_square[i];
        const double slack = i == 0 ? 4.0 : 1.0; // metres
        if (!held.drawn || !(std::abs(held.x - now[i].x) <= slack) || !(std::abs(held.z - now[i].z) <= slack)) draw[i] = true;
    }
}

// Those drawn are held from now on, and `p` told where both lie.
void Renderer::hold_cover(gpu::SkyParams& p, const DVec3& cam, const CoverSquare (&now)[2], const bool (&draw)[2]) {
    for (int i = 0; i < 2; ++i) {
        if (draw[i]) m_cover_square[i] = now[i];
    }
    p.cover_origin[0] = static_cast<float>(m_cover_square[0].x - cam.x);
    p.cover_origin[1] = static_cast<float>(m_cover_square[0].z - cam.z);
    p.cover_near[0] = static_cast<float>(m_cover_square[1].x - cam.x);
    p.cover_near[1] = static_cast<float>(m_cover_square[1].z - cam.z);
    p.cover_near[2] = static_cast<float>(m_cover_square[1].y - cam.y);
    p.cover_near[3] = static_cast<float>(m_cover_square[0].y - cam.y);
    m_cover_next = !m_cover_next;
}

// Draws them, and their guides. `to`: the params (and the big bodies, with `bodies`).
void Renderer::draw_cover(rhi::CommandList& cmd, const gpu::SkyPush& to, const bool (&draw)[2], bool bodies) {
    gpu::SkyPush push = to;
    const u32 groups = (k_cover_size + 7) / 8;
    cmd.barrier(m_cover, rhi::ResourceState::shader_write);
    if (bodies) cmd.barrier(m_cover_falling, rhi::ResourceState::shader_write);
    push.target = m_device.write_descriptor(m_cover);
    push.target_b = m_device.write_descriptor(m_cover_falling); // (written only with bodies)
    for (const rhi::PipelineHandle pass : {m_cover_pass, m_cover_guide_pass}) {
        cmd.set_pipeline(pass);
        for (u32 i = 0; i < 2; ++i) {
            if (!draw[i]) continue;
            push.frame_offset = i * k_cover_size; // (these passes read no frame: the square's first row)
            cmd.push(push);
            cmd.dispatch(groups, groups);
        }
        if (pass == m_cover_pass) cmd.barrier(m_cover, rhi::ResourceState::shader_write); // (the guides read what was just drawn)
    }
    cmd.barrier(m_cover, rhi::ResourceState::shader_read);
    if (bodies) cmd.barrier(m_cover_falling, rhi::ResourceState::shader_read);
}

// The cover map with no sky (a scene with no weather), for grime alone: `params` hold it and nothing else.
bool Renderer::draw_cover_alone(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                rhi::TransientMemory& params) {
    const RenderSettings& settings = frame.settings;
    const bool voxels = m_voxels != nullptr && data.voxel_levels.data != nullptr && m_voxels->levels() > 0;
    const bool worn = settings.grime && (data.grime_streaks || (data.grime_ground && m_foliage_heights->tiles() > 0));
    if (!settings.weather_cover || !worn || !voxels || !ensure_sky_targets()) {
        m_cover_square[0].drawn = m_cover_square[1].drawn = false; // (what it holds goes stale unseen)
        return false;
    }
    gpu::SkyParams p{};
    CoverSquare now[2];
    bool draw[2];
    place_cover(frame.view.position, now, draw);
    if (m_cover_bodied) draw[0] = draw[1] = true;
    m_cover_bodied = false;
    p.cover_size = static_cast<float>(k_cover_metres);
    hold_cover(p, frame.view.position, now, draw);
    p.weather_flags = 4u;
    p.cover = m_device.read_descriptor(m_cover);
    p.cover_falling = p.cover;
    p.voxel_pool = m_device.read_descriptor(m_voxels->pool());
    p.voxel_table = m_device.read_descriptor(m_voxels->table());
    p.voxel_levels = data.voxel_levels.descriptor;
    p.voxel_levels_offset = data.voxel_levels.offset;
    p.voxel_level_count = m_voxels->levels();
    p.voxel_bricks_per_axis = static_cast<u32>(m_voxels->clipmap().desc().bricks_per_axis);
    params = cmd.upload(bytes_of_one(p));
    if (params.data == nullptr) {
        m_cover_square[0].drawn = m_cover_square[1].drawn = false; // (not drawn after all)
        return false;
    }
    gpu::SkyPush push{};
    push.params = params.descriptor;
    push.params_offset = params.offset;
    push.frame = data.frame.descriptor;
    push.bodies = data.frame.descriptor;
    cmd.begin_timing("sky");
    draw_cover(cmd, push, draw, false);
    cmd.end_timing();
    m_stats.weather_cover = true;
    return true;
}

bool Renderer::draw_sky(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                        rhi::TransientMemory& params) {
    if (!ensure_sky_targets()) {
        return false;
    }
    const Sky& sky = frame.sky;
    const RenderSettings& settings = frame.settings;
    const Lighting& light = frame.lighting;
    const Vec3 sun = normalize_or_zero(light.sun_direction);
    const auto put3 = [](float* out, const Vec3& v) {
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    const auto finite = [](float v, float fallback) { return std::isfinite(v) ? v : fallback; };
    gpu::SkyParams p{};
    put3(p.sun_direction, sun);
    put3(p.sun_light, light.sun_light);
    put3(p.sky_light, light.sky_light);
    put3(p.ground_light, light.ground_light);
    put3(p.sun_top, sky.sun_top);
    const auto byte_of = [&](float v) { return static_cast<u32>(std::clamp(finite(v, 0.2f), 0.0f, 1.0f) * 255.0f + 0.5f); };
    p.ground_albedo = byte_of(sky.ground_color.x) | (byte_of(sky.ground_color.y) << 8) | (byte_of(sky.ground_color.z) << 16);
    p.cloud_cover = std::clamp(finite(sky.cloud_cover, 0.0f), 0.0f, 1.0f);
    p.cloud_density = std::clamp(finite(sky.cloud_density, 0.0f), 0.0f, 1.0f);
    p.cloud_base = finite(sky.cloud_base, 1500.0f);
    p.cloud_top = std::max(finite(sky.cloud_top, 3000.0f), p.cloud_base + 1.0f);
    // The camera's place in the clouds' pattern, within one tile (floats
    // keep it exact however far out the camera is).
    const double tile = std::max(static_cast<double>(finite(sky.cloud_tile, 32000.0f)), 1000.0);
    const DVec3 cam = frame.view.position;
    const auto wrap = [tile](double v) {
        const double m = std::fmod(v, tile);
        return std::isfinite(m) ? (m < 0.0 ? m + tile : m) : 0.0;
    };
    p.cam_x = static_cast<float>(wrap(cam.x - sky.cloud_offset.x));
    p.cam_z = static_cast<float>(wrap(cam.z - sky.cloud_offset.z));
    p.cam_alt = static_cast<float>(cam.y);
    p.cloud_tile = static_cast<float>(tile);
    // The high clouds' pattern has a frame of its own: drawn out along one way of the sky
    // (k_high_cloud_turn from +x), a repeat k_high_cloud_along long and k_high_cloud_across
    // wide, carried by the wind with the rest. The camera's place in it, in repeats, wrapped
    // in doubles: exact however far out, and no seam where the clouds' own tile wraps.
    {
        const double hx = cam.x - sky.cloud_offset.x;
        const double hz = cam.z - sky.cloud_offset.z;
        const double along = (hx * k_high_cloud_cos + hz * k_high_cloud_sin) / k_high_cloud_along;
        const double across = (hz * k_high_cloud_cos - hx * k_high_cloud_sin) / k_high_cloud_across;
        const auto part = [](double v) {
            const double f = v - std::floor(v);
            return std::isfinite(f) ? static_cast<float>(f) : 0.0f;
        };
        p.high_cloud_at[0] = part(along);
        p.high_cloud_at[1] = part(across);
    }
    // The billows' place: their own carry (never rescaled), wrapped in doubles.
    const auto billow_wrap = [](double v) {
        const double m = std::fmod(v, k_billow_period);
        return std::isfinite(m) ? static_cast<float>(m < 0.0 ? m + k_billow_period : m) : 0.0f;
    };
    p.billow_xz[0] = billow_wrap(cam.x - sky.billow_offset.x);
    p.billow_xz[1] = billow_wrap(cam.z - sky.billow_offset.z);
    p.fog_floor = std::clamp(finite(sky.fog_floor, 0.0f), -10000.0f, 10000.0f);
    {
        // Along and across the wind, in doubles (a wrapped place turned into the wind's
        // frame in the shader jumped where it wrapped: 4096 m is no whole number of
        // the streaks' cells along a slanting wind).
        const double wx = std::clamp(finite(sky.wind.x, 0.0f), -200.0f, 200.0f);
        const double wz = std::clamp(finite(sky.wind.z, 0.0f), -200.0f, 200.0f);
        const double w = std::hypot(wx, wz);
        const double ax = w > 0.1 ? wx / w : 1.0;
        const double az = w > 0.1 ? wz / w : 0.0;
        const auto drift_wrap = [](double v) {
            const double m = std::fmod(v, k_drift_period);
            return std::isfinite(m) ? (m < 0.0 ? m + k_drift_period : m) : 0.0;
        };
        // Carried by the camera's move since last frame, turned into the wind's frame now
        // (a jump of kilometres, a new view: placed afresh).
        const double mx = cam.x - m_drift_camera.x;
        const double mz = cam.z - m_drift_camera.z;
        if (!m_drift_on || !std::isfinite(mx) || !std::isfinite(mz) || std::abs(mx) > 2000.0 || std::abs(mz) > 2000.0) {
            m_drift_place[0] = drift_wrap(cam.x * ax + cam.z * az);
            m_drift_place[1] = drift_wrap(-cam.x * az + cam.z * ax);
        } else {
            m_drift_place[0] = drift_wrap(m_drift_place[0] + mx * ax + mz * az);
            m_drift_place[1] = drift_wrap(m_drift_place[1] - mx * az + mz * ax);
        }
        m_drift_camera = cam;
        m_drift_on = true;
        p.drift_place[0] = static_cast<float>(m_drift_place[0]);
        p.drift_place[1] = static_cast<float>(m_drift_place[1]);
    }
    {
        // The wind leans what falls as a slant through the world's heights, taken from a
        // height that follows the camera's over a second or two: a jump moves the eye through
        // the slant (the drops keep their places), where measured from the eye itself the
        // drops at its height slid sideways and the slant bent round them.
        const double dt = std::clamp(static_cast<double>(finite(frame.delta_seconds, 0.0f)), 0.0, 0.25);
        // (A cut to a new view, or a move of over 3 m in a frame: placed afresh; the shader
        // keeps the lift within a third of each cylinder's radius, so a steady climb or fall
        // never takes the slant's band off the eye.)
        const double lift = cam.y - m_fall_ref;
        const double moved = cam.y - m_fall_camera_y;
        if (!m_fall_ref_on || !std::isfinite(lift) || !std::isfinite(moved) || std::abs(moved) > 3.0) {
            m_fall_ref = cam.y;
        } else {
            m_fall_ref += lift * (1.0 - std::exp(-dt / 1.5));
            m_fall_ref = cam.y - std::clamp(cam.y - m_fall_ref, -8.0, 8.0);
        }
        m_fall_camera_y = cam.y;
        m_fall_ref_on = std::isfinite(m_fall_ref);
        p.fall_lift = m_fall_ref_on ? static_cast<float>(cam.y - m_fall_ref) : 0.0f;
    }
    p.fog_density = std::clamp(finite(sky.fog_density, 0.0f), 0.0f, 1.0f);
    p.fog_falloff = std::clamp(finite(sky.fog_falloff, 0.005f), 1e-5f, 10.0f);
    p.haze = std::clamp(finite(sky.haze, 1.0f), 0.0f, 10.0f);
    p.cloud_steps = static_cast<float>(std::clamp<u32>(settings.cloud_steps, 8u, 256u));
    // Thunderstorms (laid over the layer's clouds in the same pass).
    for (u32 i = 0; i < std::min(sky.storm_count, k_max_storms) && settings.clouds; ++i) {
        const StormCloud& c = sky.storms[i];
        const double x = c.center.x - frame.view.position.x;
        const double z = c.center.z - frame.view.position.z;
        if (!std::isfinite(x) || !std::isfinite(z) || std::abs(x) > 4e5 || std::abs(z) > 4e5) continue; // (past any horizon)
        gpu::GpuStormCell& g = p.storms[p.storm_count++];
        g.x = static_cast<float>(x);
        g.z = static_cast<float>(z);
        g.base = std::clamp(finite(c.base, 1200.0f), -20000.0f, 20000.0f); // (a weather's ground level may be under 0)
        g.top = std::clamp(finite(c.top, 11000.0f), g.base + 100.0f, 25000.0f);
        g.radius = std::clamp(finite(c.radius, 3000.0f), 100.0f, 50000.0f);
        g.anvil = std::clamp(finite(c.anvil, g.radius), g.radius, 100000.0f);
        g.strength = std::clamp(finite(c.strength, 1.0f), 0.0f, 1.0f);
        // (Its glow no brighter on the screen for a night's wide-open exposure.)
        g.flash = std::clamp(finite(c.flash, 0.0f), 0.0f, 1.0f) * glare_seen(m_frame_exposure);
        g.flash_at[0] = std::clamp(finite(c.flash_at.x, 0.0f), -g.anvil, g.anvil);
        g.flash_at[1] = std::clamp(finite(c.flash_at.y, g.base), -20000.0f, g.top);
        g.flash_at[2] = std::clamp(finite(c.flash_at.z, 0.0f), -g.anvil, g.anvil);
    }
    // A bolt to the ground: within 100 km and a real length, or none.
    bool lightning = false;
    if (settings.lightning && settings.clouds && std::isfinite(sky.bolt_light) && sky.bolt_light > 0.0f) {
        const DVec3 top = sky.bolt_top - frame.view.position;
        const DVec3 foot = sky.bolt_foot - frame.view.position;
        const auto within = [](const DVec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.x) < 1e5 &&
                   std::abs(v.y) < 1e5 && std::abs(v.z) < 1e5;
        };
        const double len = within(top) && within(foot) ? length(top - foot) : 0.0;
        // (Its light as the screen shows it: one too faint to see is not drawn, nor paid for.)
        const float light_now = std::min(sky.bolt_light, 4.0f) * glare_seen(m_frame_exposure);
        if (len >= 1.0 && len <= 4e4 && light_now * m_frame_exposure * k_bolt_radiance >= 0.02f) {
            const BoltShape shape = bolt_shape(sky.bolt_top, sky.bolt_foot, sky.bolt_seed, frame.view.position);
            std::memcpy(p.bolt_points, shape.points, sizeof(p.bolt_points));
            std::memcpy(p.bolt_balls, shape.balls, sizeof(p.bolt_balls));
            std::memcpy(p.bolt_bound, shape.bound, sizeof(p.bolt_bound));
            // (Nothing nearer than this can be behind it: its nearest point less its glow's reach.)
            p.bolt_near = std::max(shape.nearest * 0.9f - 45.0f, 0.0f); // (sky_common.slang k_bolt_glow, and a little)
            p.bolt_light = light_now;
            lightning = true;
        }
    }
    p.flash = flash_seen(light.flash, m_frame_exposure);
    // (Night vision for the sky's own: the clouds' light and the land past the scene's ground.)
    p.night = night_vision_amount(settings, light);
    bool layer = p.cloud_cover > 0.0f && p.cloud_density > 0.0f;
    if (!layer) p.cloud_cover = 0.0f; // (the sky's light and the night's glow go by the layer's cover alone)
    // Weather zones: what differs by place, over what the rest has.
    bool zone_ground = false;
    fill_sky_zones(p, sky, cam, settings.clouds);
    bool zone_fog = false; // (fog somewhere, by place)
    bool curtains = false; // (rain or snow falling in one, drawn with the clouds)
    if (p.zone_count > 0u) {
        layer = p.zone_clouds != 0u;
        zone_ground = p.outside_wetness > 0.0f || p.outside_snow_cover > 0.0f;
        bool fog = p.outside_fog_density > 0.0f;
        for (u32 i = 0; i < p.zone_count; ++i) {
            zone_ground = zone_ground || p.zones[i].wetness > 0.0f || p.zones[i].snow_cover > 0.0f;
            fog = fog || p.zones[i].fog_density > 0.0f;
            curtains = curtains || p.zones[i].falling_snow + p.zones[i].falling_rain > 0.0f;
        }
        // (Fog somewhere: the shaders' fog is on, by place, though the camera's has none.)
        if (fog) p.fog_density = std::max(p.fog_density, 1e-12f);
        zone_fog = fog;
    }
    const bool clouds = settings.clouds && (layer || p.storm_count > 0u || curtains);
    const bool shadows = clouds && layer && settings.cloud_shadows && sun.y > 0.0f;
    // The shadow map: a square on the camera, its corner snapped to the
    // map's texels in the world (so it does not crawl as the camera moves).
    const double size = k_cloud_shadow_metres;
    const double texel = size / k_cloud_shadow_size;
    // Centred where the ground about the camera meets the sun's ray up to
    // the clouds' base (the shadows it is asked for), at most 40% of the
    // map off the camera.
    double shift_x = 0.0;
    double shift_z = 0.0;
    if (sun.y > 0.0) {
        const double rise = std::max(static_cast<double>(p.cloud_base) - cam.y, 0.0);
        const double along = rise / std::max(static_cast<double>(sun.y), 0.05);
        shift_x = std::clamp(sun.x * along, -0.4 * size, 0.4 * size);
        shift_z = std::clamp(sun.z * along, -0.4 * size, 0.4 * size);
    }
    const double min_x = std::floor((cam.x + shift_x - size * 0.5) / texel) * texel;
    const double min_z = std::floor((cam.z + shift_z - size * 0.5) / texel) * texel;
    p.shadow_origin[0] = static_cast<float>(min_x - cam.x);
    p.shadow_origin[1] = static_cast<float>(min_z - cam.z);
    p.shadow_size = static_cast<float>(size);
    p.flags = (clouds ? 1u : 0u) | (shadows ? 2u : 0u);
    // The cloud stir map: bodies reaching into the layer now, and how far the
    // square has moved in the clouds' frame since it was last made (kept as
    // `stir_next` until this frame's params are uploaded).
    rhi::TransientMemory cloud_bodies{};
    bool stir = false;
    struct StirNext {
        u32 which = 0;
        double corner[2] = {0.0, 0.0};
        double pending = 0.0;
    } stir_next;
    {
        const double stir_texel = k_stir_metres / k_stir_size;
        const double place_x = cam.x - sky.cloud_offset.x;
        const double place_z = cam.z - sky.cloud_offset.z;
        const double corner_x = std::floor((place_x - k_stir_metres * 0.5) / stir_texel);
        const double corner_z = std::floor((place_z - k_stir_metres * 0.5) / stir_texel);
        m_cloud_bodies.clear();
        const bool maps = m_cloud_stir[0].valid() && m_cloud_stir[1].valid();
        if (clouds && layer && maps) {
            pick_cloud_bodies(frame.occluders, cam, p.cloud_base - static_cast<float>(cam.y),
                              p.cloud_top - static_cast<float>(cam.y), static_cast<float>(k_stir_metres * 0.5),
                              m_cloud_bodies);
        }
        const double now = std::isfinite(sky.time) ? sky.time : 0.0;
        if (!m_cloud_bodies.empty()) {
            cloud_bodies = cmd.upload(bytes_of(m_cloud_bodies));
            if (cloud_bodies.data == nullptr) m_cloud_bodies.clear();
        }
        if (!m_cloud_bodies.empty()) m_stir_until = now + k_stir_linger_seconds;
        // (A clock turned back, a new scene, long past the last body: whatever was stirred is gone.)
        if (now < m_stir_time || now > m_stir_until) m_stir_kept = false;
        m_stir_time = now;
        stir = clouds && layer && maps && (m_stir_kept || !m_cloud_bodies.empty());
        if (stir) {
            // Healed by the sky's clock since the map was last made (clouds off
            // meanwhile: it healed all the same), in steps (cloud_stir_heal).
            stir_next.pending = m_stir_kept ? m_stir_heal_pending : 0.0;
            const double heal = m_stir_kept ? cloud_stir_heal(stir_next.pending, now - m_stir_made) : 0.0;
            const double moved_x = m_stir_kept ? corner_x - m_stir_corner[0] : 0.0;
            const double moved_z = m_stir_kept ? corner_z - m_stir_corner[1] : 0.0;
            // (Moved more than the map: nothing of last frame's is on it.)
            const bool far = std::abs(moved_x) >= k_stir_size || std::abs(moved_z) >= k_stir_size;
            const bool keep = m_stir_kept && !far;
            const auto bits = [](double v) { return static_cast<u32>(static_cast<i32>(v)) & 0xFFFFu; };
            p.stir_shift = keep ? bits(moved_x) | (bits(moved_z) << 16) : 0u;
            p.stir_keep = keep ? static_cast<float>(std::exp(-heal / k_stir_heal_seconds)) : 0.0f;
            p.stir_rim_keep = keep ? static_cast<float>(std::exp(-heal / k_stir_rim_heal_seconds)) : 0.0f;
            p.stir_origin[0] = static_cast<float>(corner_x * stir_texel - place_x);
            p.stir_origin[1] = static_cast<float>(corner_z * stir_texel - place_z);
            p.stir_size = static_cast<float>(k_stir_metres);
            p.cloud_bodies = static_cast<u32>(m_cloud_bodies.size());
            // This frame writes one map from the other.
            stir_next.which = m_stir_which ^ 1u;
            stir_next.corner[0] = corner_x;
            stir_next.corner[1] = corner_z;
            p.cloud_stir = m_device.read_descriptor(m_cloud_stir[stir_next.which]);
            p.cloud_stir_last = m_device.read_descriptor(m_cloud_stir[m_stir_which]); // (read only when kept)
            p.flags |= 4u;
        }
    }
    const u32 hw = std::max((m_width + 1) / 2, 1u);
    const u32 hh = std::max((m_height + 1) / 2, 1u);
    p.half_size[0] = static_cast<float>(hw);
    p.half_size[1] = static_cast<float>(hh);
    p.full_size[0] = static_cast<float>(m_width);
    p.full_size[1] = static_cast<float>(m_height);
    p.sky_view = m_device.read_descriptor(m_sky_view);
    p.cloud_map = m_device.read_descriptor(m_cloud_map);
    p.cloud_noise = m_device.read_descriptor(m_cloud_noise);
    p.cloud_shadow = m_device.read_descriptor(m_cloud_shadow);
    p.clouds_a = m_device.read_descriptor(m_clouds_a);
    p.clouds_b = m_device.read_descriptor(m_clouds_b);
    p.depth = m_device.read_descriptor(m_depth);
    // The physical sky.
    const bool physical = settings.physical_sky;
    p.multi_scatter = m_device.read_descriptor(m_sky_multi);
    p.aerial = m_device.read_descriptor(m_sky_aerial);
    p.aerial_through = m_device.read_descriptor(m_sky_aerial_through);
    p.sky_ambient = m_device.read_descriptor(m_sky_ambient);
    p.aerial_far = std::clamp(finite(settings.aerial_distance, 32000.0f), 1000.0f, 100000.0f);
    p.atmosphere = physical ? 7u : 0u; // (the ambient table is filled before the clouds and shading read it)
    // The night sky.
    {
        const auto row = [&finite](const Vec3& v, float* out) {
            out[0] = finite(v.x, 0.0f);
            out[1] = finite(v.y, 0.0f);
            out[2] = finite(v.z, 0.0f);
        };
        row(sky.celestial[0], p.celestial_x);
        row(sky.celestial[1], p.celestial_y);
        row(sky.celestial[2], p.celestial_z);
        p.stars = std::clamp(finite(sky.stars, 0.0f), 0.0f, 100.0f);
        p.moon = sky.moon ? 1.0f : 0.0f;
        p.moon_lit = std::clamp(finite(sky.moon_lit, 1.0f), 0.0f, 1.0f);
        const Vec3 ms = normalize_or_zero(sky.moon_sun);
        row(std::isfinite(ms.x) && std::isfinite(ms.y) && std::isfinite(ms.z) ? ms : Vec3{0.0f, -1.0f, 0.0f}, p.moon_sun);
        const float eclipse = std::clamp(finite(sky.eclipse, 0.0f), -1.0f, 1.0f);
        if (!sky.moon && eclipse != 0.0f) {
            // (sky_common.slang eclipsed_sun: 1 and up below 0, by how dark it is; the sun's fields of the moon hold its own then.)
            const Vec3 to_sun = normalize_or_zero(light.sun_direction);
            p.moon = -1.0f - std::clamp(finite(sky.eclipse_dark, 0.0f), 0.0f, 1.0f);
            p.moon_lit = std::clamp(finite(sky.eclipse_light, 1.0f), 0.001f, 1.0f);
            row(eclipse_moon(to_sun, eclipse), p.moon_sun);
        }
    }
    // Rain and snow, and the ground under them.
    const auto unit = [&finite](float v) { return std::clamp(finite(v, 0.0f), 0.0f, 1.0f); };
    p.rain = unit(sky.rain);
    p.snow = unit(sky.snow);
    p.wetness = unit(sky.wetness);
    p.snow_cover = unit(sky.snow_cover);
    p.rainbow[0] = unit(sky.rainbow);
    p.cold[0] = unit(sky.sea_ice);
    p.cold[1] = unit(sky.sea_smoke);
    p.dust = unit(sky.dust);
    const auto byte = [&unit](float v) { return static_cast<u32>(unit(v) * 255.0f + 0.5f); };
    p.dust_look = byte(sky.dust_color.x) | byte(sky.dust_color.y) << 8u | byte(sky.dust_color.z) << 16u | byte(sky.dust_blown) << 24u;
    p.high_cloud[1] = static_cast<float>(m_device.read_descriptor(m_high_cloud_map)); // (an index: exact in a float)
    // (Off with the clouds. As a float: in 31 steps they came and went in jumps.) They wait for their
    // map: a first sky that has them makes it whole, later on it comes in rows (no frame of play waits).
    const float high_clouds = settings.clouds ? unit(sky.high_clouds) : 0.0f;
    const u32 high_cloud_rows = std::min(k_high_cloud_map_size - m_high_cloud_rows,
                                         high_clouds <= 0.0f      ? k_high_cloud_map_rows
                                         : m_high_cloud_rows == 0 ? k_high_cloud_map_size
                                                                  : k_high_cloud_map_hurry);
    p.high_cloud[0] = m_high_cloud_rows + high_cloud_rows == k_high_cloud_map_size ? high_clouds : 0.0f;
    // (The northern lights, seen with the stars: read out of their map.)
    AuroraMap aurora_next = m_aurora_kept != nullptr ? *m_aurora_kept : AuroraMap{}; // (kept once this frame draws it)
    AuroraRows aurora_draw;
    if (unit(sky.aurora) > 0.0f && p.stars > 0.0f) {
        aurora_draw = aurora_rows(aurora_next, unit(sky.aurora), p.celestial_z[0], p.celestial_z[2], sky.time);
        p.rainbow[1] = unit(sky.aurora);
        p.rainbow[2] = static_cast<float>(m_device.read_descriptor(m_aurora_map)); // (an index: exact in a float)
        p.rainbow[3] = aurora_next.soft;
        p.high_cloud[2] = p.stars * unit(sky.aurora_share);
        p.high_cloud[3] = unit(light.aurora);
    }
    // (Snow blown off the ground: 8 bits in atmosphere's 8 to 15.)
    p.atmosphere = (p.atmosphere & ~0xff00u) | (static_cast<u32>(unit(sky.blown) * 255.0f + 0.5f) << 8u);
    // (Still water frozen over: 16 bits in atmosphere's 16 to 31; fine steps, as the ice's
    // reach in the water shader grows without end towards 1.)
    p.atmosphere = (p.atmosphere & 0xffffu) | (static_cast<u32>(unit(sky.ice) * 65535.0f + 0.5f) << 16u);
    p.wind[0] = std::clamp(finite(sky.wind.x, 0.0f), -200.0f, 200.0f);
    p.wind[1] = std::clamp(finite(sky.wind.z, 0.0f), -200.0f, 200.0f);
    // Wrapped: what falls repeats every 64 s without a seam.
    // (3584 s: a whole number of apply_falling's 64 s cycles.)
    p.time = static_cast<float>(std::isfinite(sky.time) ? std::fmod(std::max(sky.time, 0.0), 3584.0) : 0.0);
    const auto wrap_place = [](double v) {
        const double m = std::fmod(v, k_weather_wrap);
        return std::isfinite(m) ? static_cast<float>(m < 0.0 ? m + k_weather_wrap : m) : 0.0f;
    };
    p.place[0] = wrap_place(cam.x);
    p.place[1] = wrap_place(cam.z);
    p.place_y = wrap_place(cam.y);
    // (A pixel of the screen's: supersampling, or a larger picture, draws the streaks no thinner.)
    p.pixel_angle = 2.0f * std::tan(degrees_to_radians(std::clamp(frame.view.vertical_fov_degrees, 1.0f, 170.0f)) * 0.5f) /
                    static_cast<float>(std::max(m_height, 1u)) * m_shown_scale;
    const bool falling = settings.precipitation && (p.rain > 0.0f || p.snow > 0.0f);
    const bool surfaces = settings.wet_surfaces && (p.wetness > 0.0f || p.snow_cover > 0.0f || (p.dust_look >> 24u) > 0u || zone_ground);
    const bool voxels = m_voxels != nullptr && data.voxel_levels.data != nullptr && m_voxels->levels() > 0;
    // The cover map: a square on the camera snapped to its metre texels. Made from the voxel
    // world, and from big bodies over it (a giant: not in the voxel world), which shelter too.
    CoverSquare cover_now[2];
    bool cover_draw[2];
    place_cover(cam, cover_now, cover_draw);
    p.cover_origin[0] = static_cast<float>(cover_now[0].x - cam.x); // (for the bodies' pick: set below by the square held)
    p.cover_origin[1] = static_cast<float>(cover_now[0].z - cam.z);
    p.cover_size = static_cast<float>(k_cover_metres);
    rhi::TransientMemory cover_bodies{};
    // (Sand streaming through the air: drawn with what falls, sheltered as it is.)
    const bool sand = settings.precipitation && (p.dust_look >> 24u) > 0u;
    if (settings.weather_cover && (falling || sand)) { // (only what falls or blows reads the bodies' map)
        pick_cover_bodies(frame.occluders, cam, p.cover_origin, p.cover_size, m_cover_bodies);
        if (!m_cover_bodies.empty()) {
            cover_bodies = cmd.upload(bytes_of(m_cover_bodies));
            if (cover_bodies.data != nullptr) p.cover_bodies = static_cast<u32>(m_cover_bodies.size());
        }
    }
    // (and for what the weather did to what stands in the open: glass's wear asks how open it stands)
    const bool weathered = settings.grime && settings.wet_surfaces && (sky.rinsed > 0.0f || sky.spotted > 0.0f || sky.frost > 0.0f);
    // (and for grime: rain streaks, algae and dirt from the ground are for what stands outdoors)
    const bool worn = settings.grime && (data.grime_streaks || (data.grime_ground && m_foliage_heights->tiles() > 0));
    const bool cover = settings.weather_cover && (falling || surfaces || weathered || worn || sand) && (voxels || p.cover_bodies != 0);
    if (cover) {
        if ((p.cover_bodies != 0) != m_cover_bodied) cover_draw[0] = cover_draw[1] = true; // (their map: not kept without them)
        m_cover_bodied = p.cover_bodies != 0;
        hold_cover(p, cam, cover_now, cover_draw);
    } else {
        m_cover_square[0].drawn = m_cover_square[1].drawn = false; // (what it holds goes stale unseen)
    }
    p.weather_flags = (falling ? 1u : 0u) | (surfaces ? 2u : 0u) | (cover ? 4u : 0u) | (sand ? 8u : 0u) |
                      (static_cast<u32>(fallen_of(frame) * 255.0f + 0.5f) << 24u);
    p.cover = m_device.read_descriptor(m_cover);
    p.cover_falling = m_device.read_descriptor(p.cover_bodies != 0 ? m_cover_falling : m_cover);
    p.voxel_pool = data.frame.descriptor; // read, never used, without the voxel world
    p.voxel_table = data.frame.descriptor;
    p.voxel_levels = data.frame.descriptor;
    if (voxels) {
        p.voxel_pool = m_device.read_descriptor(m_voxels->pool());
        p.voxel_table = m_device.read_descriptor(m_voxels->table());
        p.voxel_levels = data.voxel_levels.descriptor;
        p.voxel_levels_offset = data.voxel_levels.offset;
        p.voxel_level_count = m_voxels->levels();
        p.voxel_bricks_per_axis = static_cast<u32>(m_voxels->clipmap().desc().bricks_per_axis);
    }
    p.zone_fog = zone_fog ? m_device.read_descriptor(m_zone_fog[0]) + 1u : 0u;
    // The light in the air (filled before shading, air_light below): with
    // fog or dust to show it, and a sun or lamps to light it.
    p.fog_light = m_device.read_descriptor(m_air_light);
    const float dust = air_dust_of(settings);
    // (Under the ground the air is lit over the land only: that pass tells where.)
    const float under = under_ground(frame.ground, frame.view.position);
    const bool sun_shines = light.sun_light.x > 0.0f || light.sun_light.y > 0.0f || light.sun_light.z > 0.0f;
    // (A sun with nothing to show its shadows by, no dust and no shadows of its own, changes nothing.)
    // (With the weather's haze: that pass also tells how much of it is in closed rooms.)
    m_shelter_on = voxels && haze_sheltered(frame) && p.fog_density > 0.0f;
    // (A glow too far off to light any air that pass covers does not have it run.)
    const double air_far = static_cast<double>(std::clamp(finite(settings.air_light_distance, 300.0f), 50.0f, 2000.0f));
    const bool glow_near = std::any_of(m_glow_lights->lights().begin(), m_glow_lights->lights().end(), [&](const LocalLight& l) {
        return length(l.position - frame.view.position) < air_far + static_cast<double>(l.range);
    });
    m_air_light_on = settings.air_light && (p.fog_density > 0.0f || dust > 0.0f) &&
                     (data.light_count != 0 || glow_near || (sun_shines && (dust > 0.0f || m_shadows_on)) || under > 0.0f ||
                      m_shelter_on);
    p.fog_light_far =
        m_air_light_on ? std::clamp(finite(settings.air_light_distance, 300.0f), 50.0f, 2000.0f) : 0.0f;
    p.under[0] = m_air_light_on && m_land_map->on() ? under : -under;
    for (u32 k = 0; k < 3; ++k) {
        p.under[1 + k] = static_cast<float>(m_device.read_descriptor(m_high_cloud_kinds[k])); // (an index: exact in a float)
    }
    // (On whole metres of the world, a third of the cells below the camera: a cell stays the same cell.)
    const auto into = [](double at, double below) { return static_cast<float>(at - std::floor(at - below)); };
    p.shelter[0] = into(cam.x, k_shelter_cells * 0.5);
    p.shelter[1] = into(cam.y, k_shelter_layers / 3.0);
    p.shelter[2] = into(cam.z, k_shelter_cells * 0.5);
    if (m_shelter_on) m_shelter_now ^= 1u;
    const bool shelter_held = m_shelter_held;
    m_shelter_held = false; // (until this frame's are made)
    p.shelter[3] = m_shelter_on ? static_cast<float>(m_device.read_descriptor(m_shelter[m_shelter_now])) : -1.0f;
    params = cmd.upload(bytes_of_one(p));
    if (params.data == nullptr) {
        m_air_light_on = false;
        return false; // out of memory: the flat sky this frame
    }
    if (stir) {
        // (Uploaded: this frame makes the map.)
        m_stir_which = stir_next.which;
        m_stir_corner[0] = stir_next.corner[0];
        m_stir_corner[1] = stir_next.corner[1];
        m_stir_heal_pending = stir_next.pending;
        m_stir_made = m_stir_time;
        m_stir_kept = true;
    }
    if (m_sky_params == nullptr) m_sky_params = std::make_unique<gpu::SkyParams>();
    *m_sky_params = p; // (a mirror's view takes a copy)
    gpu::SkyPush push{};
    push.params = params.descriptor;
    push.params_offset = params.offset;
    push.frame = data.frame.descriptor;
    push.frame_offset = data.frame.offset;
    push.bodies = cover_bodies.data != nullptr ? cover_bodies.descriptor : data.frame.descriptor;
    push.bodies_offset = cover_bodies.data != nullptr ? cover_bodies.offset : 0u;
    const auto groups = [](u32 n) { return (n + 7) / 8; };
    cmd.begin_timing("sky");
    if (!m_cloud_map_made) {
        // The pattern and the billows' atlas, in one pass.
        cmd.barrier(m_cloud_map, rhi::ResourceState::shader_write);
        cmd.barrier(m_cloud_noise, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_cloud_map_pass);
        push.target = m_device.write_descriptor(m_cloud_map);
        push.target_b = m_device.write_descriptor(m_cloud_noise);
        cmd.push(push);
        const u32 made = std::max(k_cloud_map_size, k_cloud_noise_atlas);
        cmd.dispatch(groups(made), groups(made));
        push.target_b = 0u;
        cmd.barrier(m_cloud_map, rhi::ResourceState::shader_read);
        cmd.barrier(m_cloud_noise, rhi::ResourceState::shader_read);
        m_cloud_map_made = true;
    }
    if (high_cloud_rows > 0) {
        // The high clouds' ice, from the pattern.
        cmd.barrier(m_high_cloud_map, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_high_cloud_map_pass);
        gpu::SkyPush ice = push;
        ice.target = m_device.write_descriptor(m_high_cloud_map);
        ice.bodies_offset = m_high_cloud_rows;
        cmd.push(ice);
        cmd.dispatch(groups(k_high_cloud_map_size), groups(high_cloud_rows));
        cmd.barrier(m_high_cloud_map, rhi::ResourceState::shader_read);
        m_high_cloud_rows += high_cloud_rows;
    }
    if (physical && p.haze != m_sky_multi_haze) {
        // Light scattered many times first: the sky view and the air over
        // the view read it. It depends only on the haze: made again when
        // that changes (a table, not history).
        m_sky_multi_haze = p.haze;
        cmd.barrier(m_sky_multi, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_sky_multi_pass);
        push.target = m_device.write_descriptor(m_sky_multi);
        cmd.push(push);
        cmd.dispatch(groups(k_multi_size), groups(k_multi_size));
        cmd.barrier(m_sky_multi, rhi::ResourceState::shader_read);
    }
    cmd.barrier(m_sky_view, rhi::ResourceState::shader_write);
    cmd.set_pipeline(m_sky_view_pass);
    push.target = m_device.write_descriptor(m_sky_view);
    // (The land under the horizon takes the sky's light from the ambient table once a frame has filled it.)
    push.target_b = physical && m_sky_ambient_made ? 1u : 0u;
    cmd.push(push);
    push.target_b = 0u;
    cmd.dispatch(groups(k_sky_view_width), groups(k_sky_view_height));
    cmd.barrier(m_sky_view, rhi::ResourceState::shader_read);
    if (physical) {
        cmd.barrier(m_sky_aerial, rhi::ResourceState::shader_write);
        cmd.barrier(m_sky_aerial_through, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_sky_aerial_pass);
        push.target = m_device.write_descriptor(m_sky_aerial);
        push.target_b = m_device.write_descriptor(m_sky_aerial_through);
        cmd.push(push);
        cmd.dispatch(groups(k_aerial_size), groups(k_aerial_size));
        cmd.barrier(m_sky_aerial, rhi::ResourceState::shader_read);
        cmd.barrier(m_sky_aerial_through, rhi::ResourceState::shader_read);
        // The sky's light from all round, from the view table (one group).
        cmd.barrier(m_sky_ambient, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_sky_ambient_pass);
        push.target = m_device.write_descriptor(m_sky_ambient);
        cmd.push(push);
        cmd.dispatch(1);
        cmd.barrier(m_sky_ambient, rhi::ResourceState::shader_read);
        m_sky_ambient_made = true;
    } else {
        m_sky_ambient_made = false; // (on again: the flat colours until it is filled again)
    }
    if (aurora_draw.count > 0 || aurora_draw.soft) {
        cmd.barrier(m_aurora_map, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_aurora_pass);
        push.target = m_device.write_descriptor(m_aurora_map);
        if (aurora_draw.count > 0) {
            push.target_b = aurora_draw.first;
            cmd.push(push);
            cmd.dispatch(k_aurora_map_size / 16, aurora_draw.count / 16); // (cs_aurora's groups are 16 square)
        }
        if (aurora_draw.soft) { // (other rows of it: neither waits for the other)
            push.target_b = k_aurora_map_size;
            cmd.push(push);
            cmd.dispatch(k_aurora_soft_size / 16, k_aurora_soft_size / 16);
        }
        push.target_b = 0u;
        cmd.barrier(m_aurora_map, rhi::ResourceState::shader_read);
    }
    if (m_aurora_kept == nullptr) m_aurora_kept = std::make_unique<AuroraMap>();
    *m_aurora_kept = aurora_next;
    if (stir) {
        // Before the shadows and the clouds that read it.
        const rhi::TextureHandle now_map = m_cloud_stir[m_stir_which];
        cmd.barrier(m_cloud_stir[m_stir_which ^ 1u], rhi::ResourceState::shader_read);
        cmd.barrier(now_map, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_cloud_stir_pass);
        push.target = m_device.write_descriptor(now_map);
        const u32 bodies = push.bodies;
        const u32 bodies_offset = push.bodies_offset;
        if (cloud_bodies.data != nullptr) {
            push.bodies = cloud_bodies.descriptor;
            push.bodies_offset = cloud_bodies.offset;
        }
        cmd.push(push);
        cmd.dispatch(groups(k_stir_size), groups(k_stir_size));
        push.bodies = bodies;
        push.bodies_offset = bodies_offset;
        cmd.barrier(now_map, rhi::ResourceState::shader_read);
    }
    if (zone_fog) {
        // Before the clouds and shading, which read it.
        cmd.barrier(m_zone_fog[0], rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_zone_fog_pass);
        push.target = m_device.write_descriptor(m_zone_fog[0]);
        cmd.push(push);
        cmd.dispatch(groups(k_zone_fog_width), groups(k_zone_fog_height));
        cmd.barrier(m_zone_fog[0], rhi::ResourceState::shader_read);
    }
    if (shadows) {
        cmd.barrier(m_cloud_shadow, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_cloud_shadow_pass);
        push.target = m_device.write_descriptor(m_cloud_shadow);
        cmd.push(push);
        cmd.dispatch(groups(k_cloud_shadow_size), groups(k_cloud_shadow_size));
        cmd.barrier(m_cloud_shadow, rhi::ResourceState::shader_read);
    }
    if (cover) draw_cover(cmd, push, cover_draw, p.cover_bodies != 0);
    cmd.end_timing();
    if (m_shelter_on) {
        cmd.begin_timing("air shelter");
        gpu::ShelterPush shelter{};
        shelter.params = params.descriptor;
        shelter.params_offset = params.offset;
        shelter.x = -p.shelter[0];
        shelter.y = -p.shelter[1];
        shelter.z = -p.shelter[2];
        const std::array<double, 3> corner{std::round(cam.x - p.shelter[0]), std::round(cam.y - p.shelter[1]),
                                           std::round(cam.z - p.shelter[2])};
        const auto moved = [&](usize axis) {
            return static_cast<i32>(std::clamp(corner[axis] - m_shelter_corner[axis], -1024.0, 1024.0));
        };
        shelter.moved_x = moved(0);
        shelter.moved_y = moved(1);
        shelter.moved_z = moved(2);
        shelter.turn = shelter_held ? m_shelter_turn : k_shelter_turns;
        m_shelter_turn = (m_shelter_turn + 1) % k_shelter_turns;
        m_shelter_corner = corner;
        const rhi::TextureHandle before = m_shelter[m_shelter_now ^ 1u];
        const rhi::TextureHandle now = m_shelter[m_shelter_now];
        cmd.barrier(before, rhi::ResourceState::shader_read);
        cmd.barrier(now, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_shelter_pass);
        shelter.before = m_device.read_descriptor(before);
        shelter.target = m_device.write_descriptor(now);
        cmd.push(shelter);
        cmd.dispatch(groups(k_shelter_cells * k_shelter_layers), groups(k_shelter_cells));
        cmd.barrier(now, rhi::ResourceState::shader_read);
        m_shelter_held = true;
        cmd.end_timing();
    }
    if (clouds) {
        cmd.begin_timing("clouds");
        cmd.barrier(m_depth, rhi::ResourceState::shader_read);
        cmd.barrier(m_clouds_raw, rhi::ResourceState::shader_write);
        cmd.barrier(m_clouds_raw_b, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_clouds_pass);
        push.target = m_device.write_descriptor(m_clouds_raw);
        push.target_b = m_device.write_descriptor(m_clouds_raw_b);
        cmd.push(push);
        cmd.dispatch(groups(hw), groups(hh));
        cmd.barrier(m_clouds_raw, rhi::ResourceState::shader_read);
        cmd.barrier(m_clouds_raw_b, rhi::ResourceState::shader_read);
        // The march's dither (a fixed pattern over each 3x3 texels, stepping
        // over thin cloud by up to most of a kilometre) averaged out over
        // the texels of like depth: thin cloud was hatched with its diagonals.
        // Their distances with them (fog before the clouds showed the dither again).
        cmd.barrier(m_clouds_a, rhi::ResourceState::shader_write);
        cmd.barrier(m_clouds_b, rhi::ResourceState::shader_write);
        cmd.set_pipeline(m_cloud_filter_pass);
        push.target = m_device.write_descriptor(m_clouds_a);
        push.target_b = m_device.write_descriptor(m_clouds_b);
        push.bodies = m_device.read_descriptor(m_clouds_raw);
        push.bodies_offset = m_device.read_descriptor(m_clouds_raw_b); // (the filter's second input)
        cmd.push(push);
        cmd.dispatch(groups(hw), groups(hh));
        cmd.barrier(m_clouds_a, rhi::ResourceState::shader_read);
        cmd.barrier(m_clouds_b, rhi::ResourceState::shader_read);
        cmd.end_timing();
    }
    m_stats.sky = true;
    m_stats.physical_sky = physical;
    m_stats.clouds = clouds;
    m_stats.cloud_shadows = shadows;
    m_stats.lightning = lightning;
    m_stats.falling = falling;
    m_stats.wet_surfaces = surfaces;
    m_stats.weather_cover = cover;
    m_stats.air_shelter = m_shelter_on;
    m_stats.weather_cover_bodies = cover ? p.cover_bodies : 0u;
    return true;
}

} // namespace giant::render
