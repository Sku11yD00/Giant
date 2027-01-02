// GPU data layouts shared with the shaders (shaders/common.slang and
// shaders/cull.slang). Change both together; the static_asserts pin sizes.
#pragma once

#include "giant/core/types.h"

#include <cstddef>

namespace giant::render::gpu {

// Frame constants: Frame in common.slang.
struct FrameConstants {
    float view_proj[16];      // column-major
    float view_rows[12];      // 3 rows of float4
    float prev_view_rows[12];
    float planes[20];         // 5 planes
    float camera_delta[4];    // xyz, w: last frame's HZB usable
    float ray_x[4];
    float ray_y[4];
    float ray_z[4];
    float sun_direction[4];
    float sun_light[4];
    float sky_light[4];
    float ground_light[4];
    float exposure;
    u32 debug_view;
    float threshold;
    float pixels_per_unit;
    float near_plane;
    float width;
    float height;
    float p00;
    float p11;
    u32 hzb_width;
    u32 hzb_height;
    u32 hzb_mips;
    u32 instance_count;
    u32 occlusion;
    u32 pool;         // read descriptor of the geometry pool
    u32 frame_number; // marks the groups a frame used
    u32 skip_offset;  // instance buffer byte offset of the not-drawn bits (InstanceStore)
    u32 sky_ambient;  // read descriptor: the sky's light from all round (9 spherical harmonics)
    u32 sky_flags;    // bit 0: ambient light from sky_ambient (else sky_light and ground_light)
    u32 tone_mapper;  // RenderSettings::tone_mapper, as ToneMapper's numbers (tone_map.slang k_tone_*)
    // Wind (giant/core/wind.h; common.slang's wind_offset).
    float wind[4];        // velocity xyz (m/s), w: gustiness
    float wind_clock[4];  // the gusts' drift (x, z metres), the sway and flutter clocks
    float wind_camera[4]; // the camera's place modulo 64 m (xyz), w: RenderSettings::wind_distance (0: none sway)
    u32 wind_table;       // read descriptor of per-material (sway, flutter), the default last
    u32 wind_table_offset;
    u32 wind_table_count; // materials before the default
    // The highest sea's level, camera-relative (k_no_sea: none): voxel
    // cones meet it where they cross it going down (voxel_gi.slang).
    float sea_level;
    // Growing (common.slang's grow_by): metres every vertex grows by along
    // the way it grows (x), and metres more for each metre it is in front
    // of the eye (y: half a pixel there), so nothing drawn is thinner than
    // a pixel. w: metres a laid instance's depth is raised by for each
    // metre it is in front of the eye (raster.slang's clip_position; 0 in
    // shadows' frames).
    float grow[4];
    // The tone mapper's look: white point, contrast, saturation, PBR Neutral's toe.
    float tone[4];
    // The screen (tone_map.slang display_output): x 1 for an HDR10 target
    // (0: sRGB), y the paper white (nits), z the brightest shown over the
    // paper white (1 or more), w unused.
    float display[4];
    // How far the year has turned what is green (season_color.slang): x leaves gone yellow to red, y on
    // to brown (FrameInput::season_turned, season_withered; 0, 0: nothing turns); then the camera's
    // place (x, z) wrapped at 4096 m, for far leaves' tones.
    float season[4];
    // How many of the leaves that turn have fallen (FrameInput::season_fallen; y to w unused).
    float bare[4];
    // Snow on what light bounces off (voxel_gi.slang's snowed_at): x how much of the open ground it
    // covers (0: none is looked for), y the bits of the cover map's read descriptor, z metres to add
    // to its wide square's heights, w unused; then that square's corner (x, z), camera-relative.
    float snow[4];
    float snow_corner[4];
};
static_assert(sizeof(FrameConstants) == 624);
inline constexpr float k_no_sea = -1.0e30f;

// 64 bytes, kept on the GPU from frame to frame (InstanceStore). The
// normal matrix is worked out in the shader (the cofactors of the model's
// 3x3).
struct Instance {
    float model[12]; // rows of the 3x4 model matrix, translation from the cell anchor
    u32 mesh;
    u32 material; // into the frame's material table (checked on the CPU; k_material_index_mask), its copy tone
                  // over it (k_copy_tone_shift), then the two k_blotches_*_bit, k_laid_bit and k_always_mesh_bit
    float max_scale;
    u32 anchor; // byte offset in the same buffer of the anchor's camera-relative xyz
};
static_assert(sizeof(Instance) == 64);
// In Instance::material: render::Instance::always_mesh.
inline constexpr u32 k_always_mesh_bit = 0x8000'0000u;
inline constexpr u32 k_laid_bit = 0x4000'0000u; // Instance::material: Instance::laid
inline constexpr u32 k_blotches_own_bit = 0x2000'0000u;  // Instance::material: render::Blotches::own
inline constexpr u32 k_blotches_none_bit = 0x1000'0000u; // and Blotches::none; both: Blotches::paved
// Instance::material: the material's index is its low 20 bits; over them, 8 bits of the copy's tone
// (render::Instance::seed hashed, 0 to k_copy_tones - 1: Material::copy_tone), then the four flags.
inline constexpr u32 k_material_index_mask = 0x000F'FFFFu;
inline constexpr u32 k_copy_tone_shift = 20;
inline constexpr u32 k_copy_tones = 256;
static_assert(((k_copy_tones - 1u) << k_copy_tone_shift) < k_blotches_none_bit && (k_material_index_mask >> k_copy_tone_shift) == 0u);

struct Material {
    float base_roughness[4];
    float emissive_metallic[4];
    // Read descriptors of its textures (rhi::k_no_descriptor: none): base
    // colour, normal, roughness and metallic, occlusion.
    u32 textures[4];
    u32 flags; // k_material_terrain: shaded from the frame's terrain layers; k_material_two_sided; k_material_cut_out
    float translucency; // 0 to 1
    float alpha_cutoff; // k_material_cut_out: base colour alpha under it is cut away
    float canopy;       // 0 to 1: shading normal bent out from the instance's bounding sphere
};
static_assert(sizeof(Material) == 64);
inline constexpr u32 k_material_bytes = 64; // resolve.slang's k_material_bytes
inline constexpr u32 k_material_terrain = 1;
inline constexpr u32 k_material_two_sided = 2;
inline constexpr u32 k_material_cut_out = 4;
inline constexpr u32 k_material_skin = 8;        // Material::flags: skin (its look index + 1 in bits 8 to 15)
inline constexpr u32 k_material_eye = 16;        // Material::flags: an eye (its look index + 1 in the same bits; never with skin)
inline constexpr u32 k_material_hair_cards = 32; // Material::flags: hair on cards (its look index + 1 in the same bits; never with skin or an eye)
inline constexpr u32 k_material_glass = 64;      // Material::flags: glass (never terrain, skin, an eye, hair or a cut-out; its refraction in translucency)
inline constexpr u32 k_material_skin_sized = 128; // Material::flags: skin whose scatter is times its instance's largest scale
inline constexpr u32 k_material_look_shift = 8;
// Material::flags (set by the renderer, not a Material's own): a GPU foliage kind's two-sided
// material (FoliageKind), shaded and multisampled as blades (samples.slang, resolve.slang).
inline constexpr u32 k_material_blades = 1u << 16;
// Material::flags: not drawn into shadow pages (render::Material::casts_shadow false).
inline constexpr u32 k_material_no_shadow = 1u << 17;
// Material::flags: the ground itself (render::Material::ground or terrain): what a print is laid on.
inline constexpr u32 k_material_ground = 1u << 18;
// Material::flags: how far up what stands on the ground it creeps (render::Material::grime_seam), 8 bits,
// 255 of them k_seam_most metres; 0: not at all.
inline constexpr u32 k_material_seam_shift = 19; // (bits 19 to 26)
inline constexpr float k_seam_most = 0.5f;
// Material::flags: what is green in it turns with the year (render::Material::season), as leaves or as grass.
inline constexpr u32 k_material_season_leaves = 1u << 27;
inline constexpr u32 k_material_season_grass = 1u << 28;
// Material::flags: reflections a wide soft glow, never sharp ones (render::Material::soft_reflections).
inline constexpr u32 k_material_soft_reflections = 1u << 29;
// RasterPush::kinds: the pass draws a shadow (its materials with k_material_no_shadow left out).
inline constexpr u32 k_kinds_shadow = 1u << 8;
inline constexpr u32 k_kinds_small = 1u << 9; // raster.slang: instances under 0.6 m in radius alone (glass's last surfaces)
// A material's kind, as the visibility raster draws it in its own pass
// (RasterPush::kinds): opaque one-sided 0, opaque two-sided 1, cut-out
// one-sided 2, cut-out two-sided 3.
// Glass is kind 4: not in those passes (nor in shadows), drawn into its own
// visibility buffer after them.
inline constexpr u32 k_material_kinds = 4;
inline constexpr u32 k_material_kind_glass = 4;
inline constexpr u32 material_kind(u32 flags) {
    if ((flags & k_material_glass) != 0u) return k_material_kind_glass;
    return ((flags & k_material_two_sided) != 0u ? 1u : 0u) + ((flags & k_material_cut_out) != 0u ? 2u : 0u);
}

// A terrain layer (terrain.slang's TerrainLayer): FrameInput::terrain_layers.
struct TerrainLayer {
    float color_rough[4];
    u32 textures[4]; // read descriptors: base colour, normal, roughness and metallic; then flags (1: the
                     // third's second channel is ambient occlusion; 2: patches; 4: its mud only where
                     // it is painted; bits 8 to 15: how muddy it gets, of 255)
    float tiling;    // metres a texture repeat covers
    float min_slope; // degrees
    float max_slope;
    float slope_blend;
    float min_height; // metres above y = 0
    float max_height;
    float height_blend;
    float far_tiling;   // the images this many times larger a step, far off (1: never)
    float uv_offset[4]; // frac(camera / tiling) on x, y, z: world uvs continue as the camera moves; w: far_from
    float uv_offset_far[2][4]; // the same for the two larger sizes (tiling * far_tiling, * far_tiling again); w, as
                               // bits: [0] the height texture's read descriptor, [1] the heights it is read
                               // between (low in the low 16 bits, high above, each of 65535)
    // The larger sizes from above are turned about y (their grid does not run along the small
    // one's): frac(turned camera xz / size), then the turn's cosine and sine.
    float top_far[2][4];
};
static_assert(sizeof(TerrainLayer) == 144);

// A material's grime (ResolveExtras::grime), one per material, the default last: what is laid
// over its colour where it is drawn (render::Material's copy_tone and grime_noise).
struct MaterialGrime {
    float copy_tone; // 0 to 1
    float noise;     // 0 to 1
    // The blotches' cells a metre (1 / grime_noise_size, rounded so a whole number of cells spans
    // k_grime_wrap metres: the world's wrapped place, ResolveExtras::grime_place, shows no seam).
    float noise_frequency;
    u32 noise_period; // cells across k_grime_wrap (the larger layer's; the finer one has twice)
    float ground;            // 0 to 1: dirt splashed up from the ground
    float ground_height;     // metres up it reaches
    // Glass's own wear (render::Material::glass_smudges and on), 8 bits each from the lowest:
    // smudges, prints, dust, spots (0 to 255 for 0 to 1). Read by ps_glass alone.
    u32 glass_wear;
    u32 wear; // rain streaks, algae, how abandoned (render::Material::grime_streaks and on), 8 bits each from the lowest
};
// A road's section by material (render::Material::road_repeat and the rest): resolve.slang's
// road_shape. Repeat 0: not a road's mesh (a slab thrown off one keeps its `dry`).
struct MaterialRoad {
    float repeat;  // metres a repeat of its uv (0: not a road)
    float puddles; // how much water gathers on it, times
    float tracks;  // 0 to 1: how packed the snow is where wheels run
    float dry;     // what its roughness texture's values are shifted by (road_dry_rough; kept though repeat is 0)
    // Its textures are pictures of a road (Material::RoadImage; resolve.slang's road_image).
    u32 image;     // 0: tiles; else k_road_strip and the others
    float length;  // metres of road an image covers along it
    u32 span;      // from (low 16 bits) and to (high), of 65535
    u32 plain;     // plain_from and plain_to, the same
    float plain_color[3]; // its bare surface's mean (black: not evened; resolve.slang's road_even)
    float pad;
};
inline constexpr u32 k_road_strip = 1;
inline constexpr u32 k_road_half = 2;
inline constexpr u32 k_road_turned = 4;
static_assert(sizeof(MaterialRoad) == 48);
inline constexpr double k_grime_wrap = 4096.0; // metres: ResolveExtras::grime_place wraps at it
static_assert(sizeof(MaterialGrime) == 32);

// A material's glow map and light-through tint (ResolveExtras::glow), one per material, the
// default last (render::Material's emissive_texture, through_tinted, through_color and
// through_texture).
struct MaterialGlow {
    float through_color[3];
    u32 through_tinted; // 1: the light through it is through_color (times through_map), not its base colour
    u32 emissive_map;   // read descriptors (rhi::k_no_descriptor: none)
    u32 through_map;
    u32 emissive_dark; // 1: its glow map is not here (yet): no glow at all, not emissive all over
    u32 pad;
};
static_assert(sizeof(MaterialGlow) == 32);

// A material's wind (FrameConstants::wind_table), one per material.
struct MaterialWind {
    float sway;
    float flutter;
};
static_assert(sizeof(MaterialWind) == 8);

// A decal: camera-relative positions to its unit box ([-0.5, 0.5] on each
// axis; it stamps from +Y).
struct Decal {
    float rows[12];
    float color_opacity[4];
    float emissive_roughness[4];
    float metallic;
    float softness;
    u32 shape; // the shape in the low 8 bits, its flags (decals.h) above it, the hole's depth (centimetres) in the high 16
    u32 seed;
    // An image decal's read descriptors (rhi::k_no_descriptor: none): colour, normal,
    // roughness, height.
    u32 maps[4];
    float height_surface;
    u32 pad[3];
};
static_assert(sizeof(Decal) == 128);

// A local light (src/lights.h), camera-relative. Spot: the cone's light is
// saturate(dot(-l, direction) * spot_scale + spot_offset)^2 (a point
// light and a rect: scale 0, offset 1). Rect (half_width > 0): a panel at
// `position` facing `direction`, `right` along its width (its face's
// brightness: color / its area).
struct Light {
    float position[3];
    float range;
    float color[3]; // colour x intensity
    float source_radius;
    float direction[3];
    float spot_scale;
    float spot_offset;
    u32 shadow; // 0: none; else 1 + its LightShadow's index
    float half_width;  // rect: metres (0: not a rect)
    float half_height; // rect: metres
    float right[3];    // rect: along its width (unit, square to direction)
    // Its lit box (lights part L7, LocalShadows::bound), from the light: it lights nothing
    // outside (boxed 0: none, its range alone).
    u32 boxed;
    float box_lo[3];
    float box_hi[3];
    u32 glow; // a glowing surface's (LocalLight::glow; voxel_light.slang alone reads it)
    float pad;
};
static_assert(sizeof(Light) == 112);
inline constexpr u32 k_light_glows_together = 2; // Light::glow: several glowing surfaces as one light, which lies on none of them
inline constexpr u32 k_lamp_entry_own = 0x80000000u; // a brick's lamp entry (src/voxel_lamps.h): for the glow of its own voxels alone, its light is in another's

// A local light's shadow tiles (src/local_shadows.h): the first tile (a
// spot has one, a point light six: +x, -x, +y, -y, +z, -z), which are
// drawn (bit per face), the depth's near distance, the face's half width
// (tan) and a spot's right axis.
struct LightShadow {
    float near;
    u32 tile : 16; // its first face's first quarter tile (128 x 128 texels); its faces follow one another
    u32 size : 10; // texels across each face (256 or 128)
    u32 drawn : 6; // a bit a face
    float tan_half;
    float right[3];
    float forward[3]; // a spot's direction as its face was drawn
    float offset[3];  // where its faces were drawn from, metres from where the light is now
};
// (Three reads in the shader, written out at every place a lamp's shadow is looked up.)
static_assert(sizeof(LightShadow) == 48);

struct MeshEntry {
    u32 residency;  // u32 per group: its geometry's byte offset in the pool, or k_not_resident
    u32 group_base; // first of its groups in the global numbering (usage)
    float top;      // its highest vertex's y (swaying things bend from y = 0 to this)
    u32 clusters;
    u32 groups;
    u32 nodes;
    u32 levels; // 0: removed
    // Skinned meshes: how far the pose may move any vertex from bind (mesh
    // units), so the LOD spheres (at bind) are widened by it; else 0.
    float pose_reach;
    float bounds[4];
    // The box round its vertices (mesh units): centre, then half sizes; half x < 0: none
    // (skinned meshes: a pose moves them), only the sphere is tested.
    float box_center[3];
    u32 wet; // a character's own wetness (WetBody): bytes from this table's start; 0: none
    float box_half[3];
    // The colour painted on it (geometry::pack_paint; 0: white): one for the whole mesh, or bit 0: each
    // vertex's own, in its grow word (skinned meshes; geometry::k_paint_in_words).
    u32 paint;
};
// How wet a skinned mesh is (common.slang's WetBody), after the mesh table.
struct WetBody {
    u32 marks; // read descriptor, or k_no_descriptor
    u32 tick;
    float dry;
    float rain;
    float rain_since;
    float snow;
    float frost;
    u32 source; // read descriptor: SkinVertex each
    float low;  // at bind (mesh units)
    float tall;
    u32 pad[2];
};
static_assert(sizeof(WetBody) == 48);
inline constexpr double k_wet_ticks = 16.0; // the wet clock's, a second
inline constexpr u32 k_wet_tick_mask = 0xFF'FFFFu;
inline constexpr float k_wet_none = -1e7f; // no water there (skin_wet.slang's heights)
inline constexpr u32 k_not_resident = 0xFFFF'FFFFu;
static_assert(sizeof(MeshEntry) == 80 && offsetof(MeshEntry, paint) == 76);

// A loaded group's geometry, in the pool: per cluster, its vertices
// (geometry::PackedVertex, 32 bytes: position, octahedral normal and
// tangent, uv) at vertex_offset, then its triangles (u32: three
// local indices, 8 bits apart) at triangle_offset; offsets are bytes from
// the group's start.
struct Cluster {
    u32 vertex_offset;
    u32 vertex_count;
    u32 triangle_offset;
    u32 triangle_count;
    u32 group;
    u32 refined; // k_no_group for original triangles
    u32 level;
    u32 skin_first; // skinned meshes: its first vertex in the skin source (skin.slang); else 0
    float bounds[4]; // skinned meshes: refit to the pose by skin.slang
};
static_assert(sizeof(Cluster) == 48);

struct Group {
    float bounds[4];
    float error;
    u32 first_cluster;
    u32 cluster_count;
    u32 depth;
};
static_assert(sizeof(Group) == 32);

struct Node {
    float bounds[4];
    float error;
    u32 group; // k_no_group for internal nodes
    u32 child_offset;
    u32 child_count;
};
static_assert(sizeof(Node) == 32);

inline constexpr u32 k_no_group = 0xFFFF'FFFFu;

// (instance, cluster) or (instance, node).
struct Entry {
    u32 instance;
    u32 index;
};
static_assert(sizeof(Entry) == 8);

// Counter slots (u32 each) in the counters buffer.
inline constexpr u32 k_slot_zero = 0;
inline constexpr u32 k_slot_visible = 1;
inline constexpr u32 k_slot_visible_pass0 = 2;
inline constexpr u32 k_slot_occluded_instances = 3;
inline constexpr u32 k_slot_occluded_clusters = 4;
inline constexpr u32 k_slot_overflow = 5;
inline constexpr u32 k_slot_triangles = 6;
inline constexpr u32 k_slot_instances = 7;
// Items at tree level k of pass p: slot 8 + 25 p + k. A pass walks at most
// k_max_tree_levels levels; the 25th slot takes the (empty) level below.
inline constexpr u32 k_slot_levels = 8;
inline constexpr u32 k_max_tree_levels = 24;
inline constexpr u32 k_level_slots_per_pass = k_max_tree_levels + 1;
inline constexpr u32 k_slot_range = 60; // base, count of the current raster pass
inline constexpr u32 k_slot_requests = 62; // streaming requests this frame
// Skin relief (relief_build.slang; the main view's counters alone): the
// triangles the frame's skin takes at each budget step (both passes); the
// step chosen (k_relief_no_step: none); refined triangles and patches
// taken (may pass the room by a little: past it, none is written; slots
// within it a cluster took and did not fit are marked unused); candidate
// clusters this raster pass (and whether they overflowed: no relief); the
// first refined triangle this raster pass draws and how many; clusters
// drawn as relief, and left plain for want of room (second pass only);
// steps whose need wrapped.
inline constexpr u32 k_slot_relief_need = 64; // 8 slots
inline constexpr u32 k_slot_relief_step = 72;
inline constexpr u32 k_slot_relief_triangles = 73;
inline constexpr u32 k_slot_relief_patches = 74;
inline constexpr u32 k_slot_relief_candidates = 75;
inline constexpr u32 k_slot_relief_candidate_overflow = 76;
inline constexpr u32 k_slot_relief_first = 77; // first, then count
inline constexpr u32 k_slot_relief_clusters = 79;
inline constexpr u32 k_slot_relief_plain = 80;
inline constexpr u32 k_slot_relief_need_wrapped = 81; // bit k: step k's need passed 2^32
// GPU foliage's instances asked for this frame (written in finish_cull: its own counter's, or 0).
inline constexpr u32 k_slot_foliage = 82;
inline constexpr u32 k_counter_slots = 96;
static_assert(k_slot_relief_need + 8 <= k_slot_relief_step && k_slot_relief_need_wrapped < k_slot_foliage &&
              k_slot_foliage < k_counter_slots);
inline constexpr u32 k_counter_bytes = k_counter_slots * 4;
static_assert(k_slot_levels + 2 * k_level_slots_per_pass <= k_slot_range);

inline constexpr u32 level_slot(u32 pass, u32 level) {
    return k_slot_levels + pass * k_level_slots_per_pass + level;
}

inline constexpr u32 k_overflow_queue = 1;
inline constexpr u32 k_overflow_visible = 2;
inline constexpr u32 k_overflow_occluded_clusters = 4;
inline constexpr u32 k_overflow_occluded_instances = 8;

// Indirect argument offsets (bytes) in the args buffer.
inline constexpr u32 k_args_traverse = 0;
inline constexpr u32 k_args_instances = 16;
inline constexpr u32 k_args_retest = 32;
inline constexpr u32 k_args_raster = 48; // mesh dispatch (12 bytes), then a draw at +16
inline constexpr u32 k_args_relief_pick = 96;    // dispatch: a thread per entry of the raster pass
inline constexpr u32 k_args_relief_groups = 112; // dispatch: a group per candidate cluster
inline constexpr u32 k_args_relief_draw = 128;   // draw: three vertices per refined triangle
inline constexpr u32 k_args_bytes = 144;

struct CullPush {
    u32 frame;
    u32 frame_offset;
    u32 instances;
    u32 instance_offset;
    u32 meshes;
    u32 mesh_offset;
    u32 counters;
    u32 queue_in;
    u32 queue_out;
    u32 visible;
    u32 occluded_instances;
    u32 occluded_clusters;
    u32 hzb;
    u32 args;
    u32 pass;
    u32 slot_in;
    u32 slot_out;
    u32 queue_capacity;
    u32 visible_capacity;
    u32 occluded_capacity;
    u32 instance_capacity;
    u32 mode;
    u32 arg_offset;
    u32 requests;
    u32 request_capacity;
    u32 usage;
    u32 request_counters; // whose counters count the streaming requests (the lists' own, or the frame's for a mirror's view)
    // Skin relief's reach past a cluster's bounds (cull.slang's relief_reach): read descriptor
    // of a float per material, the default last (below 0: no relief; else the displacement's
    // depth, mesh units); count 0: no table (no relief in this view).
    u32 relief_reach;
    u32 relief_reach_offset;
    u32 relief_reach_count;
    // Instances from this one on are the GPU's foliage: past foliage_reach metres from the
    // view's eye they are left out (a mirror's view: RenderSettings::planar_water_foliage).
    // ~0u: none counted so, and foliage_reach above 0 is then a lamp's shadow_housing: an
    // instance no larger, which the view's eye (the lamp) is inside of, is left out.
    u32 foliage_from;
    float foliage_reach;
};
static_assert(sizeof(CullPush) == 128);

// skin.slang's SkinPush: poses one skinned mesh.
struct SkinPush {
    u32 source;    // read descriptor: SkinVertex each
    u32 clusters;  // write descriptor: the mesh's clusters
    u32 residency; // read descriptor: the mesh's residency table
    u32 pool;      // write descriptor: the geometry pool
    u32 matrices;  // read descriptor (transient): 3 rows of float4 per joint
    u32 matrix_offset;
    u32 cluster_count;
    u32 joint_count;
    u32 first_cluster; // the dispatch poses clusters first_cluster .. + cluster_count
    u32 morph_ranges;  // read descriptor: MorphRange per source vertex (morph_count > 0)
    u32 morph_entries; // read descriptor: MorphEntry
    u32 weight_offset; // into `matrices`: a float per morph target
    u32 morph_count;   // 0: no morphs
    u32 pad[3];
};
static_assert(sizeof(SkinPush) == 64);

// skin_wet.slang's cs_wet: marks what of a skinned mesh is under water.
struct WetPush {
    u32 source;
    u32 marks;
    u32 matrices;
    u32 matrix_offset;
    u32 joint_count;
    u32 morph_ranges;
    u32 morph_entries;
    u32 weight_offset;
    u32 morph_count;
    u32 vertex_count;
    u32 water;
    u32 water_offset;
    u32 across;
    float band;
    u32 tick;
    u32 forget;
    float x0;
    float z0;
    float cell;
    u32 pad;
};
static_assert(sizeof(WetPush) == 80);

// A skinned mesh's vertex at bind, in the skin source.
// Normal and tangent packed as in geometry::PackedVertex.
struct SkinVertex {
    float position[3];
    u32 normal;
    u32 tangent;
    u16 joints[4];
    u8 weights[4]; // 255ths, summing to 255
};
static_assert(sizeof(SkinVertex) == 32);

// Where a skin source vertex's morph deltas are: MorphEntry first .. +
// count (count 0: none).
struct MorphRange {
    u32 first;
    u32 count;
};
static_assert(sizeof(MorphRange) == 8);
// One morph target's move of a vertex at weight 1: the position's in
// floats, the normal's as three signed 10-bit numbers (x low) over -2..2.
struct MorphEntry {
    float position[3];
    u32 normal;
    u32 target;
};
static_assert(sizeof(MorphEntry) == 20);
inline constexpr float k_morph_normal_range = 2.0f;
inline constexpr u32 k_morph_vertex_entries = 2048; // skin.slang's: a vertex's moves at most, one a target
inline constexpr u32 k_skin_dispatch_width = 65535; // cluster groups along x (skin.slang)

struct HzbPush {
    u32 depth;
    u32 hzb;
    u32 width;
    u32 height;
    u32 hzb_width;
    u32 hzb_height;
    u32 mip;
    u32 samples;
};
static_assert(sizeof(HzbPush) == 32);

// samples.slang's SamplesPush.
struct SamplesPush {
    u32 vis;
    u32 depth;
    u32 visible;
    u32 visible_offset;
    u32 surfaces;
    u32 instances;       // the instance buffer and the materials, to tell a leaf's or a hair card's samples
    u32 instance_offset;
    u32 materials;
    u32 material_offset;
    u32 material_count;
    u32 layered;         // what is told as layers (one surface near in depth): k_layered_leaves, k_layered_hair
};
inline constexpr u32 k_layered_leaves = 1; // leaves made as triangles (two-sided, with canopy)
inline constexpr u32 k_layered_hair = 2;   // hair on cards (RenderSettings::multisampling_hair_layers)
static_assert(sizeof(SamplesPush) == 44);

struct RasterPush {
    u32 frame;
    u32 frame_offset;
    u32 instances;
    u32 instance_offset;
    u32 meshes;
    u32 mesh_offset;
    u32 visible;
    u32 visible_offset;
    u32 range;
    u32 range_offset;
    // Shadow pages only (raster.slang's ps_shadow): the atlas (write
    // descriptor; u32 depths, page after page of 128 x 128), the level's
    // page table (its first entry) and its window's minimum page.
    u32 shadow_atlas;
    u32 shadow_table;
    u32 shadow_table_offset;
    i32 shadow_page_x;
    i32 shadow_page_y;
    // Which clusters draw, by their material's kind (bit k for
    // material_kind k, by the frame's material table, below); 0: all.
    u32 kinds;
    u32 materials;
    u32 material_offset;
    u32 material_count;
    // Local light shadow tiles (ps_shadow): their side in texels (0: sun
    // pages); the tile's first word is shadow_table_offset.
    u32 local_size;
    // Skin relief (vs_relief): the frame's patches and refined triangles,
    // the counters holding this pass's first and count, the skin looks.
    u32 relief_patches;
    u32 relief_triangles;
    u32 relief_counters;
    u32 skin_looks;
    u32 skin_looks_offset;
    u32 skin_look_count;
};
static_assert(sizeof(RasterPush) == 104);

// relief_build.slang's ReliefPush.
struct ReliefPush {
    u32 frame;
    u32 frame_offset;
    u32 instances;
    u32 instance_offset;
    u32 meshes;
    u32 mesh_offset;
    u32 materials;
    u32 material_offset;
    u32 material_count;
    u32 skin_looks;
    u32 skin_looks_offset;
    u32 skin_look_count;
    u32 counters;   // write descriptors from here on: the main view's culling counters
    u32 visible;    // its visible list (entries drawn as relief are marked)
    u32 candidates; // u32 visible-list entry each
    u32 patches;    // ReliefPatch each
    u32 triangles;  // u32 each (src/relief.h's relief_triangle_word)
    u32 args;
    u32 pass;       // raster pass 0 or 1
    u32 mode;       // cs_step: 0 begin, 1 candidates listed, 2 pick the step, 3 the draw's arguments
    u32 capacity;   // refined triangles (and patches)
    u32 candidate_capacity;
    u32 pad0;
    u32 pad1;
};
static_assert(sizeof(ReliefPush) == 96);

// A patch: an original triangle refined (src/relief.h's words).
struct ReliefPatch {
    u32 entry;    // relief_patch_word: visible-list entry, triangle in its cluster
    u32 segments; // relief_segments_word
};
static_assert(sizeof(ReliefPatch) == 8);

// shadow_clear.slang's ClearPush: zeroes shadow pages (a list of physical
// pages) or a run of words.
struct ShadowClearPush {
    u32 target; // write descriptor
    u32 list;   // read descriptor of the physical pages (u32 each)
    u32 list_offset;
    u32 count;  // pages, or words
};
static_assert(sizeof(ShadowClearPush) == 16);

// lamp_bounds.slang's LampBoundsPush: the lit boxes of the lamp shadow faces drawn this frame.
struct LampBoundsPush {
    u32 atlas;  // read descriptor
    u32 faces;  // read descriptor: 12 words a face (first word, size, tan_half, near, range, forward, right, spare)
    u32 faces_offset;
    u32 out;    // write descriptor: 6 floats a face
};
static_assert(sizeof(LampBoundsPush) == 16);

// instance_store.slang's RebasePush: the instances a grown store copied over
// on the GPU, their anchor offsets moved up by `delta` bytes.
struct InstanceRebasePush {
    u32 target; // write descriptor
    u32 count;
    u32 delta;
    u32 pad = 0;
};
static_assert(sizeof(InstanceRebasePush) == 16);

struct ResolvePush {
    float background[4];
    u32 frame;
    u32 frame_offset;
    u32 instances;
    u32 instance_offset;
    u32 meshes;
    u32 mesh_offset;
    u32 visible;
    u32 visible_offset;
    u32 vis;
    u32 materials;
    u32 material_offset;
    u32 material_count;
    u32 decals; // decals, tiles and entries share one upload
    u32 decal_offset;
    u32 tile_offset;
    u32 entry_offset;
    u32 tile_columns; // 0: no decals
    u32 tile_rows;
    u32 specular_aa;
    u32 extras; // read descriptor of the ResolveExtras (push constants hold 128 bytes)
    u32 extras_offset;
    u32 behind; // ps_glass: read descriptors of the light behind the glass and the scene's depth
    u32 depth;
    u32 relief_patches;   // skin relief's patches and refined triangles (k_no_descriptor: none)
    u32 relief_triangles;
    u32 far_vis; // ps_glass: read descriptor of glass's last surfaces (k_no_descriptor: none)
};
static_assert(sizeof(ResolvePush) == 120);

// Where the ground's heights are (ground_heights.slang's WaterBed): the foliage's tiles, a hashed table of
// them and their pool, GroundTileStore. For the sea's bed, right before the swell in the water's upload; for
// grime near the ground, ResolveExtras::grime_ground. All 0: none.
struct WaterBed {
    u32 table;        // descriptor
    u32 table_offset; // bytes into it
    u32 mask;         // its entries - 1
    u32 pool;         // descriptor
    u32 samples;      // a tile's side
    float spacing;    // metres between samples
    i32 tile_x;       // the camera's tile
    i32 tile_z;
    float corner_x;   // that tile's corner, camera-relative
    float corner_z;
    float eye_y;      // the camera's height (the heights are the world's)
    u32 on;
};
static_assert(sizeof(WaterBed) == 48);

// The rest of what shading needs, in the frame's transient memory.
struct ResolveExtras {
    // The voxel world (voxel_march.slang), for the far field (beyond
    // far_start it stands in for the meshes left out there) and global
    // illumination.
    u32 voxel_pool;
    u32 voxel_table;
    u32 voxel_levels; // VoxelLevel per level
    u32 voxel_levels_offset;
    u32 voxel_level_count;
    u32 voxel_bricks_per_axis;
    float far_start;  // metres from the camera
    float far_radius; // instances this small are stand-ins: one still drawn ignores its own voxels
    // Sun shadows (shadow_pages.slang). shadow_level_count 0: off, all lit.
    u32 shadow_atlas;  // read descriptor: u32 depths, page after page
    u32 shadow_table;  // read descriptor: u32 entry per page slot, level after level
    u32 shadow_table_offset;
    u32 shadow_levels; // ShadowLevel per level
    u32 shadow_levels_offset;
    u32 shadow_level_count;
    u32 shadow_requests; // write descriptor: a bit per page slot, level after level
    float shadow_texel;  // level 0's texel, metres
    float shadow_x[4];   // the light's axes (camera-relative dot products); x.w: 1 / depth range
    float shadow_y[4];   // y.w: shadow_edge_pixels in quarters + the sun's width (under a quarter)
    float shadow_z[4];   // z.w: the depth offset (depths from the CPU's anchor, ShadowPages::depth_offset)
    // What uses the voxel fields at the top (either sets them).
    u32 far_on;   // bit 0: the far field marches; bits 8 to 15: how dark its stand-ins' shadows are, of 255 (0: none)
    u32 gi_on;    // 1: bounce light from the lit voxels (voxel_gi.slang)
    u32 gi_light; // write descriptor of the voxel light pool (two u32 slots per voxel, brick after brick: voxel_gi.slang light_slot)
    // Reflections. Bit 0: voxel cones (needs gi_on); bit 1: glossy pixels
    // are marked for the screen reflections pass; bit 2: those blurred by
    // roughness; bit 3: the cones blend the voxels round a sample; bit 4:
    // water with the mirrored view traces the cones too (planar_water_cone).
    u32 reflect_on;
    // The sky (sky_common.slang): its SkyParams, or sky_on 0 (the flat background).
    u32 sky_params;
    u32 sky_params_offset;
    u32 sky_on;
    // Dust in the air: dust_count GpuDustPuff at dust_offset (0: none).
    u32 dust_puffs;
    u32 dust_offset;
    u32 dust_count;
    // Texture streaming: a write descriptor of u32 per material (the
    // largest ceil(-log2 footprint) + 1 a sampled pixel needed), for the
    // first feedback_materials (0: off).
    u32 texture_feedback;
    u32 feedback_materials;
    // The split-sum BRDF table (src/brdf.h): dfg_size^2 float2.
    u32 dfg;
    u32 dfg_size;
    // Ambient occlusion (ao.slang): its half-size rgba16_float, or ao_on 0.
    u32 ao;
    u32 ao_on;
    // Contact shadows (ao.slang's cs_contact): the sun let through, full
    // size r32_float (contact_on 0: off).
    u32 contact;
    u32 contact_on;
    // Local lights (src/lights.h): light_count gpu::Light, their clusters
    // and entries share one upload (light_count 0: none).
    u32 lights;
    u32 light_count;
    // Terrain layers (terrain.slang): the ground's colour and roughness
    // and its shading normal, full size rgba16_float (terrain_on 0: off; 2: plain
    // ground without that pass, its colour and roughness in these two, 16 bits each from the lowest).
    u32 terrain_surface;
    u32 terrain_normal;
    u32 terrain_on;
    // Multisampling (samples.slang): each pixel's other surfaces (r32_uint;
    // rhi::k_no_descriptor: off); the multisampled visibility buffer they
    // are read from is sample_vis below.
    u32 sample_groups;
    // The sun shadows' previous view (ShadowPages::has_previous), standing
    // in while the new one is drawn and faded to: its axes, prev_x.w 1
    // while there is one (0: none) plus how much of the current view shows
    // (0 to 1: ShadowPages::current_weight), prev_z.w its depth offset. Its table
    // and levels follow the current view's (level_count * 256 entries and
    // level_count levels on).
    float shadow_prev_x[4];
    float shadow_prev_y[4];
    float shadow_prev_z[4];
    // Local lights, continued: where in the upload, and the depth slices
    // (slice = floor(log2(depth / light_near) * light_scale), 0 nearer).
    u32 light_offset;
    u32 light_cluster_offset; // u32 first entry, u32 count per cluster
    u32 light_entry_offset;   // u32 light index each
    float light_near;
    float light_scale;
    // Their shadows (src/local_shadows.h): LightShadow records at
    // light_shadow_offset in the lights' upload, and the tiles' depths
    // (read descriptor; local_atlas_on 0: none this frame).
    u32 light_shadow_offset;
    u32 local_atlas;
    u32 local_atlas_on;
    // Lamps in the voxel world (src/voxel_lamps.h): the lamp word per voxel
    // beside the light pool, for the far field (gi_lamps_on 0: none).
    u32 gi_lamps;
    u32 gi_lamps_on;
    // Characters in the light (occluders.slang): rgb the light their
    // bodies bounce back, a the ambient light let through, full size
    // rgba8_unorm (occlusion_on 0: none this frame).
    u32 occlusion;
    u32 occlusion_on;
    // Skin looks (gpu::SkinLook each; skin_look_count 0: none).
    u32 skin_looks;
    u32 skin_looks_offset;
    u32 skin_look_count;
    // Eye looks (gpu::EyeLook each; eye_look_count 0: none).
    u32 eye_look_count;
    u32 eye_looks;
    u32 eye_looks_offset;
    // Hair's shadows on the world (hair_shadow.slang): the frame's drawn
    // grooms (gpu::HairGroom each, nearest first), the first hair_casters
    // of which shade what is behind them by their tiles (0: none).
    u32 hair_grooms;
    u32 hair_grooms_offset;
    u32 hair_casters;
    u32 hair_depth;
    u32 hair_opacity;
    u32 sample_vis;
    // Hair card looks (gpu::HairCardLook each; hair_card_look_count 0: none).
    u32 hair_card_looks;
    u32 hair_card_looks_offset;
    u32 hair_card_look_count;
    u32 pad_cards;
    // A mirror (planar reflections, mirror.h): the mirrored view's light,
    // which the reflector's own pixels show (planar_on 0: none; 1: a
    // mirror, shading's; 2: water's surface, the water pass's).
    u32 planar;
    u32 planar_on;
    float planar_fade;     // 1 near; 0 at the distance it is left out from
    u32 planar_depth;      // the mirrored view's depth (0: nothing drawn there)
    float planar_plane[4];  // the reflector's plane, camera-relative: xyz . p + w, the metres p is in front of it
    float planar_center[4]; // its middle
    float planar_across[4]; // (p - middle) . this: -1 to 1 across it
    float planar_up[4];     // and up it
    float planar_box[4];    // what of the image was drawn this frame, in its uv: left, top, right, bottom (texel middles)
    u32 water_seen;         // two counts the water pass adds to (write): sea pixels, other water's (one in 64)
    u32 water_seen_on;
    float planar_reach;     // water: metres from the plane within which it shows the image (none from twice that)
    float planar_far;       // how far from the mirrored eye the view drew (0: no limit)
    // A giant's shadow (the frame's largest skinned instance, tall enough to cast an edge wider
    // than the rest get): its ball's middle across the light (camera-relative, on the sun
    // shadows' x and y axes), the ball's radius with the edge's width, metres, and that width
    // (0: none). Points under it look for her high above them, for an edge that wide.
    float shadow_giant[4];
    // Bounce light from its own pass (RenderSettings::half_size_bounce): resolve.slang's
    // cs_bounce's light and trust for each pixel (rgba16_float, the frame's size; bounce_on 0:
    // none, each pixel works its own out).
    u32 bounce;
    u32 sun; // the sun's shadows in a pass of their own (rg32_uint), its descriptor
    u32 bounce_on;
    u32 sun_on; // 1: shading takes the own surface's sun from `sun`; 2: and how open to the sky it stands
    // The grass's shade (foliage.slang's cs_shade, foliage.h): float4 a texel (leaf a square metre,
    // its top over the ground, the ground's height from the eye, 1: known), grass_side a side of
    // grass_texel metres, texel (0, 0)'s corner at camera-relative (grass_base_x, grass_base_z);
    // the leaf times grass_strength (grass_on 0: none).
    u32 grass;
    u32 grass_on;
    float grass_base_x;
    float grass_base_z;
    float grass_texel;
    float grass_strength;
    u32 grass_side;
    float grass_reach; // metres from the camera past which it shades nothing
    // Edge pixels' other surfaces shaded in a pass of their own (RenderStats::edge_pass):
    // resolve.slang's cs_sun lists them (list_edges), cs_edges shades them with every lane busy, and
    // shading mixes in what they came to. One buffer (k_edge_*): its header, each pixel's first
    // in the list (k_edge_none: no room for it, its own surface alone), the list, their light.
    u32 edges;       // read descriptor
    u32 edges_write; // write descriptor (cs_sun's list_edges, cs_edges)
    u32 edge_on;     // 1: listed and shaded this frame
    u32 edge_room;   // the list's room
    u32 edge_width;  // the frame's pixels across and down, as the list keeps them
    u32 edge_height;
    // The shore map (render::WaterShoreInput): the water's level near each place, r32_float, a
    // texel a cell (shore_on 0: none): texel (0, 0)'s corner at camera-relative (shore_x, shore_z),
    // shore_cell metres a texel, its levels metres over the camera's height less shore_lift.
    u32 shore_on;
    u32 shore;
    float shore_x;
    float shore_z;
    float shore_cell;
    float shore_lift;
    // The sea's swash (WaterShoreInput::swash; 0: none): the sea's still level as the map's levels are, and
    // how far over it the map's sea stands.
    float shore_sea;
    float shore_swash;
    // Grime by material (MaterialGrime each, grime_count of them then the default; grime_on 0: no
    // material has any this frame, and none is read; its bits: shading_extras.slang).
    u32 grime;
    u32 grime_offset;
    u32 grime_count;
    u32 grime_on;
    // The camera's place wrapped at k_grime_wrap metres (each axis 0 to k_grime_wrap): grime's
    // blotches laid in the world (camera-relative + this) stay put as the camera moves.
    float grime_place[3];
    // What the weather did to what stands in the open (render::Sky's rinsed, spotted, frost), 8 bits
    // each from the lowest, one value for the whole view (0: nothing, or no weather on surfaces).
    u32 grime_weather;
    WaterBed grime_ground; // the ground's heights, for dirt splashed up from it (on 0: none)
    // Glow maps and light-through tints by material (MaterialGlow each, glow_count of them then the
    // default; glow_on 0: no material has either this frame, and none is read).
    u32 glow;
    u32 glow_offset;
    u32 glow_count;
    u32 glow_on;
    // Roads by material (MaterialRoad each, road_count of them; 0: none this frame, and none is read).
    u32 roads;
    u32 roads_offset;
    u32 road_count;
    // The far field's light from its own pass (resolve.slang's cs_far), the frame's size (far_on 0: none).
    u32 far_light;
    // The pictures grime lays on walls (assets/wear_*.bc4: clinging snow, rain streaks, algae; wear_on 0: none is read).
    u32 wear_snow;
    u32 wear_streaks;
    u32 wear_algae;
    u32 wear_on;
    // Frost's feathers on glass (frost_map.h): r8_unorm, wrapped, with its levels.
    u32 frost_map;
    // The near light (near_light.slang): write descriptor of the full-size rgba8 target shading
    // writes each pixel's diffuse colour left for ambient light into (near_on 0: none written).
    u32 near_albedo;
    u32 near_on;
};
static_assert(sizeof(ResolveExtras) == 740);
static_assert(offsetof(ResolveExtras, near_albedo) == 732); // (shading_extras.slang's load)
static_assert(offsetof(ResolveExtras, wear_snow) == 712); // (shading_extras.slang's load)
static_assert(offsetof(ResolveExtras, frost_map) == 728); // (shading_extras.slang's load)
static_assert(offsetof(ResolveExtras, roads) == 696); // (shading_extras.slang's load; far_light its fourth)
static_assert(offsetof(ResolveExtras, glow) == 680); // (shading_extras.slang's load)
static_assert(offsetof(ResolveExtras, grime_ground) == 632); // (resolve.slang's k_grime_ground_at)
static_assert(offsetof(ResolveExtras, shore_on) == 568);
// The edge pass's buffer (ResolveExtras::edges): a header (the count asked for, the count listed,
// how many a pixel may list this frame and how many all asked for where that is not 3, the same as shading reads it),
// then a word a pixel, then the list (a word a surface: pixel x, y and which other), then each
// surface's light (two words: rgb as halves, then radiance's a as 0 or 1).
inline constexpr u32 k_edge_header = 32;
inline constexpr u32 k_edge_none = 0xFFFFFFFFu;
inline constexpr u64 edge_buffer_bytes(u32 width, u32 height, u32 room) {
    return k_edge_header + u64{width} * height * 4 + u64{room} * 4 + u64{room} * 8; // (a light: 4 halves)
}

// A hair card look (render::HairCardLook, cleaned): resolve.slang's
// hair_cards.
struct HairCardLook {
    float shine;
    float second_shine;
    float shift;
    float backlight;
    float root_darkness;
    float strands;
    float variation;
    float depth_shade;
    float along_u; // 1: the strands run along u
    float flip;    // 1: the roots are at 1
    float id_shift_dark;
    float id_shift_light;
    u32 flow_map; // read descriptors (rhi::k_no_descriptor: none)
    u32 root_map;
    u32 id_map;
    float recolor; // 0: the colour rows below are not read
    float root_color[3];
    float root_tip;
    float tip_color[3];
    u32 shine_mask; // a read descriptor (rhi::k_no_descriptor: none)
    struct Dye {
        float color[3];
        float strength;
        float from; // from <= peak <= to
        float peak;
        float to;
        float root_mask;
        float root_mask_invert;
        float more[3]; // (the first's: painted_color; the second's: painted, how far to it)
    };
    Dye dyes[2];
};
static_assert(sizeof(HairCardLook::Dye) == 48);
static_assert(offsetof(HairCardLook, along_u) == 32 && offsetof(HairCardLook, flow_map) == 48 &&
              offsetof(HairCardLook, root_color) == 64 && offsetof(HairCardLook, tip_color) == 80 &&
              offsetof(HairCardLook, dyes) == 96);
static_assert(sizeof(HairCardLook) == 192);
inline constexpr u32 k_hair_card_look_bytes = 192; // resolve.slang's

// An eye look (render::EyeLook, cleaned): resolve.slang's eye_surface.
struct EyeLook {
    float iris_radius;
    float pupil_radius;
    float iris_depth;
    float limbal;
    float iris_color[3];
    float painted; // 1: the base colour texture holds iris and pupil
    float limbal_darkness;
    float cornea_roughness;
    float bulge;
    float shade;
    float shade_color[3]; // linear
    float white_brightness;
    float iris_brightness;
    float shade_from;
    float shade_to; // 0: the old shade
    float lid_shade; // 0: no lid shade
    float lid_color[3];
    float lid_from;
    float lid_up[2]; // uv, unit: toward the upper lid
    float lid_to;
    float limbal_from; // iris radii; limbal_to 0: the ring over the outer `limbal`
    float limbal_to;
    float white_from; // iris radii; white_to 0: the painted iris as painted
    float white_to;
    u32 white_color; // linear, 10 bits each: red low, then green, then blue
    float tear_line; // 0: none
    float tear_width; // uv
    float unused[2];
};
static_assert(sizeof(EyeLook) == 144 && offsetof(EyeLook, tear_line) == 128 && offsetof(EyeLook, limbal_from) == 108 && offsetof(EyeLook, white_from) == 116);
inline constexpr u32 k_eye_look_bytes = 144; // resolve.slang's

// A skin look (render::SkinLook, cleaned): resolve.slang's two-lobe
// highlight and subsurface.slang's spread.
struct SkinLook {
    float scatter;  // metres
    float strength; // 0 to 1
    float lobe_roughness[2];
    float lobe_mix;
    float transmission; // 0 to 1
    u32 detail_normal;  // a texture's read descriptor (rhi::k_no_descriptor: none)
    float detail_tiling;
    u32 wrinkles; // byte offset of its SkinWrinkles in the looks' buffer (0xFFFFFFFF: none)
    float detail_strength; // 0 to 1
    u32 glow; // byte offset of its SkinGlow in the looks' buffer (0xFFFFFFFF: none)
    float gloss; // 0 to 1; 2 more: the roughness texture's second channel is its shine (render::SkinLook::shine)
    // Skin relief (relief.slang): the displacement map (read descriptor;
    // rhi::k_no_descriptor: none), mesh units its whole range spans, and
    // the most levels an edge is cut (0: no relief).
    u32 displacement;
    float displacement_depth;
    u32 relief_levels;
    u32 transmission_map; // read descriptor (rhi::k_no_descriptor: none): where it is thin
    // Read descriptor (rhi::k_no_descriptor: none): red, the share of its detail normals drawn
    // there; green, twice the share of `strength` (render::SkinLook::masks).
    u32 masks;
    u32 pad[3];
};
static_assert(sizeof(SkinLook) == 80);
static_assert(offsetof(SkinLook, masks) == 64); // resolve.slang's k_skin_masks_look
static_assert(offsetof(SkinLook, transmission_map) == 60); // resolve.slang's k_skin_through_look
static_assert(offsetof(SkinLook, glow) == 40); // resolve.slang's k_skin_glow_look
static_assert(offsetof(SkinLook, gloss) == 44); // resolve.slang's k_skin_gloss_look
inline constexpr u32 k_skin_look_bytes = 80; // resolve.slang's and relief.slang's

// A face's expression wrinkles (render::SkinWrinkles), after the looks in
// their buffer: the sets' maps (read descriptors; k_no_descriptor: none),
// then the grid, a u32 a texel (a set's weight in each low byte).
struct SkinWrinkles {
    u32 normal[3];
    u32 roughness[3];
    u32 base_color[3];
    u32 pad[3];
};
static_assert(sizeof(SkinWrinkles) == 48);
inline constexpr u32 k_skin_wrinkle_bytes = 48 + 64 * 64 * 4; // with its grid

// A glow over skin (render::SkinGlow, resolve.slang's skin_glow), after the
// looks and wrinkles in their buffer; positions camera-relative.
struct SkinGlow {
    float color_strength[4]; // rgb times strength, a unused
    float even, rim, lines, line_scale;
    float flow, band, band_at, band_width;
    float feet[3];
    float height;
    float core_at[3];
    float core_radius;
    float core;
    u32 pad[3];
};
static_assert(sizeof(SkinGlow) == 96);
inline constexpr u32 k_skin_glow_bytes = 96; // resolve.slang's

// The separable skin blur (subsurface.slang): one direction a dispatch.
struct SubsurfacePush {
    u32 frame;
    u32 frame_offset;
    u32 source;   // what is spread: rgb the skin's light, a its scatter in metres (0: not skin)
    u32 depth;
    u32 radiance; // the vertical pass: the rest of the pixels' light, added to
    u32 target;
    u32 kernel;   // the profile's taps (float4 each: rgb weight, a offset in scatter widths)
    u32 kernel_offset;
    u32 width;
    u32 height;
    u32 direction; // 0 across, 1 down (and adds to radiance)
    u32 taps;
    u32 color; // the vertical pass: the skin's colour laid on after the spread
};
static_assert(sizeof(SubsurfacePush) == 52);

// resolve.slang's dust puff: centre camera-relative.
struct GpuDustPuff {
    float center[3];
    float radius;
    float color[3];
    float density;
};
static_assert(sizeof(GpuDustPuff) == 32);

// sky_common.slang's Sky: what the sky's passes and shading read.
// A thunderstorm (render::StormCloud; sky.slang Storm): its foot's middle
// camera-relative, heights above 0 and sizes in metres.
struct GpuStormCell {
    float x;
    float z;
    float base;
    float top;
    float radius;
    float anvil;
    float strength;
    float flash;
    float flash_at[3]; // from the foot's middle: x, height above 0, z
    float pad;
};
static_assert(sizeof(GpuStormCell) == 48);

// A weather zone (render::SkyZone; sky_common.slang's sky_zone), camera-relative.
struct GpuSkyZone {
    float x; // its middle
    float z;
    float radius;
    float edge;
    float cloud_cover;
    float cloud_density;
    float wetness;
    float snow_cover;
    float fog_density; // all of it
    float fog_falloff;
    float rest_density; // and without what falls
    float rest_falloff;
    float ice;
    float strength;
    float falling_snow; // optical depth a metre
    float falling_rain;
    float bank;
    float cloud_strength;
    float dust; // the share of its fog that is
    float pad;
};
static_assert(sizeof(GpuSkyZone) == 80);

struct SkyParams {
    float sun_direction[3];
    float cloud_cover;
    float sun_light[3];
    float cloud_density;
    float sky_light[3];
    float cloud_base;
    float ground_light[3];
    float cloud_top;
    float cam_x;   // the camera's place in the cloud pattern (within a tile)
    float cam_alt; // its height above y = 0
    float cam_z;
    float cloud_tile;
    float fog_density;
    float fog_falloff;
    float haze;
    float cloud_steps;
    float shadow_origin[2]; // camera-relative x, z of the cloud shadow map's corner
    float shadow_size;
    u32 flags; // bit 0: clouds; bit 1: cloud shadows
    float half_size[2];
    float full_size[2];
    u32 sky_view; // read descriptors
    u32 cloud_map;
    u32 cloud_shadow;
    u32 clouds_a;
    u32 clouds_b;
    u32 depth;
    u32 multi_scatter; // read descriptors: light scattered many times, the air over the view
    u32 aerial;
    float sun_top[3];
    float aerial_far; // metres the air over the view's last slice ends
    // What falls and the ground under it (N3 part 8).
    float rain;       // 0 to 1
    float snow;       // 0 to 1
    float wetness;    // the ground, 0 to 1
    float snow_cover; // 0 to 1
    float wind[2];    // x, z metres a second
    float time;       // seconds (wrapped): what falls moves with it
    u32 cover;        // read descriptor: the cover map (camera-relative height of what is on top, r32)
    float cover_origin[2]; // camera-relative x, z of the cover map's corner
    float cover_size;      // metres it covers
    u32 weather_flags;     // bit 0: falling; bit 1: wet and snowy surfaces; bit 2: the cover map
    float place[2];        // the camera's x, z wrapped at k_weather_wrap metres (patterns on the ground)
    float pixel_angle;     // radians a pixel spans (vertically)
    u32 atmosphere;        // bit 0: light scattered many times; bit 1: the air over the view; bit 2: sky_ambient;
                           // bits 8-15: snow blown off the ground (Sky::blown, 0 to 255);
                           // bits 16-31: still water frozen over (Sky::ice, 0 to 65535)
    // The voxel world, for the cover map (voxel_march.slang's VoxelWorld).
    u32 voxel_pool;
    u32 voxel_table;
    u32 voxel_levels;
    u32 voxel_levels_offset;
    u32 voxel_level_count;
    u32 voxel_bricks_per_axis;
    u32 aerial_through; // read descriptor: what comes through the air over the view, by colour
    u32 sky_ambient;    // read descriptor: the sky's light from all round (atmosphere bit 2)
    // The night sky: rows taking a world direction into the stars' frame,
    // their brightness, whether the disc is the moon (1) and from where
    // the sun lights it. An eclipse of the sun: moon -1 to -2 (by how dark the day is), moon_lit the
    // share of the sun's light left, moon_sun towards the moon before it.
    float celestial_x[3];
    float stars;
    float celestial_y[3];
    float moon;
    float celestial_z[3];
    float moon_lit;
    float moon_sun[3];
    u32 ground_albedo; // the land past the scene's own ground (Sky::ground_color): 8 bits each, red lowest
    u32 fog_light;       // read descriptor: the light in the air (fog_light.slang; fog_light_far 0: none)
    float fog_light_far; // metres its last slice ends
    u32 cover_bodies;    // big bodies' capsules over the cover map (GpuCoverBody, at SkyPush::bodies; the cover pass only)
    u32 cover_falling;   // read descriptor: the cover map with them in it, for what falls (r32; with none, the cover map)
    u32 cloud_noise;     // read descriptor: the clouds' billows (sky_common.slang cloud_noise)
    // The cloud stir map (where big bodies have pushed the clouds aside;
    // flags bit 2: in use): its read descriptor, camera-relative x, z of its
    // corner and metres a side; for the pass that keeps it, last frame's map,
    // how much of each channel is kept this frame, the texels it moved by (x
    // and z, 16 bits each, signed) and how many bodies (at SkyPush::bodies).
    u32 cloud_stir;
    float stir_origin[2];
    float stir_size;
    float stir_keep;     // of the cleared channel
    float stir_rim_keep; // of the piled-up rim
    u32 stir_shift;
    u32 cloud_stir_last;
    u32 cloud_bodies;
    u32 storm_count; // of `storms` (sky.slang load_storm)
    float night; // night vision's amount (FrameConstants sky_light.w's): the clouds and the land past the ground
    // The camera's place in the billows (metres, wrapped at k_billow_period: a whole number of
    // every billow repeat, sky_common.slang billow_at), and the fog's floor (metres above 0).
    float billow_xz[2];
    float fog_floor;
    // The camera's place along and across the wind (metres, wrapped at k_drift_period: blown
    // snow's streaks, sky_common.slang weather_surface).
    float drift_place[2];
    // The camera's height over the one what falls is leant from (metres): that one follows it
    // slowly, so a jump moves the eye through the rain's slant and never bends it (sky_common.slang
    // falling_kind).
    float fall_lift;
    float place_y; // the camera's height wrapped at k_weather_wrap metres (a fall's face patterned down it: water.slang)
    float flash;   // lightning's light on the land now (the fog's share of it: fog_color)
    GpuStormCell storms[12]; // render::k_max_storms
    // A lightning bolt (sky_common.slang k_bolt_at; src/bolt_shape.h): its light and how far
    // its nearest point is, then its points and the balls round its runs.
    float bolt_light;
    float bolt_near;
    float high_cloud_at[2]; // the camera's place in the high clouds' pattern, in repeats of it (sky_common.slang high_clouds)
    float bolt_points[172][4]; // render::k_bolt_points
    float bolt_balls[28][4];   // render::k_bolt_runs
    float bolt_bound[4];       // a ball round all of it (a ray past it tests nothing more)
    float rainbow[4];          // x: how plain the rainbow is, 0 to 1 (sky_common.slang k_rainbow_at); y: the aurora's strength; z: its map's read descriptor, as a number; w: its soft map's share, 0 to 1
    float cold[2];             // x: how much of the seas is ice, 0 to 1; y: the sea smoke, 0 to 1 (sky_common.slang k_cold_at)
    float dust;                // 0 to 1: the share of the fog that is dust
    u32 dust_look;             // its colour, 8 bits each from the lowest, then how much of it streams over the ground
    float high_cloud[4];       // x: how much high cloud, 0 to 1; y: its map's read descriptor, as a number; z: how bright the aurora is drawn; w: its share of the sky's light on the land (sky_common.slang k_high_cloud_at)
    // Weather zones (sky_common.slang k_zones_at): how many, whether there is cloud in any
    // or outside them, and what every other place has (render::Sky::outside).
    u32 zone_count;
    u32 zone_clouds; // 1: cloud somewhere
    float outside_ice;
    u32 zone_dust; // 0: no dust in or outside them; bit 0: some, bits 8 to 15: the share of the fog outside
    float outside_cloud_cover;
    float outside_cloud_density;
    float outside_wetness;
    float outside_snow_cover;
    float outside_fog_density;
    float outside_fog_falloff;
    float fall_near; // metres from the camera what falls in the zones is fog
    u32 zone_fog;    // the zones' fog over the view (sky.slang cs_zone_fog): its read descriptor and 1 (0: none made)
    GpuSkyZone zones[8]; // render::k_max_sky_zones
    float under[4];            // x: how far under the ground the camera is, 0 to 1 (its haze is lit over the land only; negative: no fog_light.slang to tell where); yzw: the read descriptors of the high clouds' three kinds, as numbers
    float shelter[4];          // xyz: the frame's camera in air_shelter.slang's cells (metres from their lowest corner); w: their read descriptor, as a number (-1: none)
    // The cover map's near square: camera-relative x, z of its corner; then metres to add to the near
    // square's heights and to the wide one's (each is drawn every other frame, relative to the camera then).
    float cover_near[4];
};
static_assert(sizeof(SkyParams) == 432 + 12 * sizeof(GpuStormCell) + 16 + 172 * 16 + 28 * 16 + 16 + 16 + 16 + 16 + 48 + 8 * sizeof(GpuSkyZone) + 16 + 16 + 16);
static_assert(offsetof(SkyParams, cold) == offsetof(SkyParams, rainbow) + 16); // sky_common.slang k_cold_at
static_assert(offsetof(SkyParams, high_cloud) == offsetof(SkyParams, cold) + 16); // sky_common.slang k_high_cloud_at
static_assert(offsetof(SkyParams, zone_count) == offsetof(SkyParams, high_cloud) + 16); // sky_common.slang k_zones_at
static_assert(offsetof(SkyParams, under) == offsetof(SkyParams, zone_count) + 48 + 8 * 80 && offsetof(SkyParams, shelter) == offsetof(SkyParams, under) + 16); // sky_common.slang k_under_at
static_assert(offsetof(SkyParams, rainbow) == 432 + 12 * sizeof(GpuStormCell) + 16 + 172 * 16 + 28 * 16 + 16); // sky_common.slang k_rainbow_at
static_assert(offsetof(SkyParams, bolt_light) == 432 + 12 * sizeof(GpuStormCell)); // sky_common.slang k_bolt_at
static_assert(offsetof(SkyParams, storms) == 432); // sky_common.slang k_storms_at

// A big body's capsule over the cover map (sky.slang's cover pass): camera-relative.
struct GpuCoverBody {
    float a[3];
    float radius;
    float b[3];
    float pad;
};
static_assert(sizeof(GpuCoverBody) == 32);

// fog_light.slang's FogLightPush.
struct FogLightPush {
    u32 frame;
    u32 frame_offset;
    u32 extras;
    u32 extras_offset;
    u32 target; // write descriptor
    float dust; // what the dust in the air scatters, per metre
    u32 sun_on;
    u32 depth;  // read descriptor: the frame's depth
    u32 land;   // read descriptor: the land's heights round the camera (land_on 0: none)
    u32 land_offset;
    float land_x;
    float land_z;
    u32 land_on; // 1: the camera is under the ground (only the fog over the land is lit)
    // What glows (src/glow_lights.h), binned as the lamps are: LocalLights' buffer, count and offsets.
    u32 glows;
    u32 glow_count;
    u32 glow_offset;
    u32 glow_cluster_offset;
    u32 glow_entry_offset;
};
static_assert(sizeof(FogLightPush) == 72);

// air_shelter.slang's push.
struct ShelterPush {
    u32 params;
    u32 params_offset;
    u32 target; // write descriptor
    float x;    // the cells' lowest corner, camera-relative
    float y;
    float z;
    u32 before; // read descriptor: the cells as the last frame left them
    i32 moved_x; // their corner now less their corner then, in cells
    i32 moved_y;
    i32 moved_z;
    u32 turn;   // which of k_shelter_turns groups of cells is asked again this frame (k_shelter_turns: all)
};
static_assert(sizeof(ShelterPush) == 44);

// sky.slang's SkyPush (all its passes).
struct SkyPush {
    u32 params;
    u32 params_offset;
    u32 frame;
    u32 frame_offset;
    u32 target;   // write descriptor
    u32 target_b; // the clouds' second target
    u32 bodies;   // read descriptor and offset of the GpuCoverBody list (SkyParams::cover_bodies of them)
    u32 bodies_offset;
};
static_assert(sizeof(SkyPush) == 32);

// reflect.slang's ReflectPush: screen reflections, then exposure and tone
// mapping, from shading's targets.
struct ReflectPush {
    u32 frame;
    u32 frame_offset;
    u32 radiance; // read descriptors of shading's targets
    u32 gloss;
    u32 fallback;
    u32 depth;
    u32 on;       // 1: trace screen reflections
    u32 blur;     // how many of `levels` there are (0: every reflection sharp)
    u32 levels[6]; // read descriptors: the radiance halved `first` + 1, + 2, ... times (rgb times a: the lit share)
    u32 first;     // the frame's halvings down to the screen's pixels
    u32 pad;
};
static_assert(sizeof(ReflectPush) == 64);

// post.slang's PostPush (all its passes): the histogram, bloom, exposure
// and tone mapping.
struct PostPush {
    u32 frame;
    u32 frame_offset;
    u32 source; // read descriptor: the light, or the bloom level before
    u32 add;    // read descriptor: the level down at this size (up), the bloom's top (the image)
    u32 target; // write descriptor: the level made, or the histogram's bins
    u32 width;  // of what is made (the histogram: the image)
    u32 height;
    u32 flags;  // (depth of field's pass: a read descriptor, the light its taps gather) bit 0: the first level down; bit 2: bloom; bit 3: the first level uncapped; bit 4: the picture's look; bit 5: depth of field (target: its blur, read); bits 6-7: a colour-blind filter's kind, bits 8-15 its strength in 255ths; bit 16: weather on the lens; bit 17: local exposure
    float strength;
    float levels;
    float grain;       // the image, with flags bit 4: film grain's strength
    u32 grain_seed;    // the frame's
    float balance[3];  // the white balance: times the light before the tone mapper
    float vignette;    // how dark the corners
    float lift[3];
    float vignette_start;
    float inverse_gamma[3];
    float grain_cell;  // frame pixels a grain (supersampling's scale)
    float gain[3];
    u32 local_grid;    // the image, with flags bit 17 (local exposure): read descriptor of its blurred grid
    u32 lens_wet_frost; // the image, with flags bit 16 (FrameInput's lens_*): wet and frost as 16-bit fractions, wet low
    // Local exposure, with flags bit 17: highlights (bits 0-7) and shadows (8-15) in 255ths, where global exposure put the
    // view's mean (16-31: stops, exposed, -12 to +4 in 65535ths). Its grid: local_grid.
    u32 local_look;
    float lens_clock;
    float lens_run;
};
static_assert(sizeof(PostPush) == 128); // (the most push constants rhi allows)
static_assert(offsetof(PostPush, balance) == 48 && offsetof(PostPush, lift) == 64 && offsetof(PostPush, inverse_gamma) == 80 &&
              offsetof(PostPush, gain) == 96); // (each three a register's start, as post.slang's float3s)

// occluders.slang's capsule: view space (camera at the origin looking down -Z); albedo rgb8 (r in the low byte).
struct GpuOccluder {
    float a[3];
    float radius;
    float b[3];
    u32 albedo;
};
static_assert(sizeof(GpuOccluder) == 32);

// occluders.slang's OccluderPush.
struct OccluderPush {
    u32 frame;
    u32 frame_offset;
    u32 depth;     // read: the scene depth (reverse-Z, full size)
    u32 target;    // write: rgba8_unorm, full size
    u32 occluders; // read: count GpuOccluder at offset
    u32 offset;
    u32 count;
    u32 width;
    u32 height;
    float reach; // k_occluder_reach
    u32 pad[2];
};
static_assert(sizeof(OccluderPush) == 48);

// ao.slang's AoPush (all its passes; cs_contact: radius is the contact length, target full size).
struct AoPush {
    u32 frame;
    u32 frame_offset;
    u32 depth;
    u32 source;
    u32 target;
    u32 width;
    u32 height;
    u32 vis; // cs_contact alone reads this and the next four
    float radius;
    u32 visible;
    u32 visible_offset;
    u32 instances;
    u32 instance_offset;
    u32 pad[3];
};
static_assert(sizeof(AoPush) == 64);

// near_light.slang's NearPush.
struct NearPush {
    u32 frame;
    u32 frame_offset;
    u32 depth;
    u32 radiance; // cs_gather
    u32 source;   // cs_denoise's input, ps_add's light
    u32 target;
    u32 width; // half size
    u32 height;
    u32 albedo; // ps_add
    float radius;
    float strength;
    u32 pad;
};
static_assert(sizeof(NearPush) == 48);

// terrain.slang's TerrainPush.
struct TerrainPush {
    u32 frame;
    u32 frame_offset;
    u32 vis;
    u32 visible;
    u32 visible_offset;
    u32 instances;
    u32 instance_offset;
    u32 meshes;
    u32 mesh_offset;
    u32 materials;
    u32 material_offset;
    u32 material_count; // bits 0 to 23; bits 24 to 27: the layers' count
    u32 layers; // TerrainLayer each
    u32 layers_offset;
    // Far grass: the kinds (a word, 12 spare bytes, then their FoliageGrow); k_no_descriptor: none.
    u32 foliage;
    u32 surface; // write descriptors
    u32 normal;
    u32 sample_groups; // multisampling: each pixel's other surfaces (k_no_descriptor: off)
    u32 sample_vis;    // and the multisampled visibility buffer
    float camera_y;
    float camera_xz[2]; // modulo 4096 m (terrain.slang's k_macro_period)
    // Painted layers (GroundTileStore): the table (a 16-byte header of
    // the painted tiles' bounds, then 16-byte entries, paint_mask + 1 of
    // them) and pool; none: paint_pool k_no_descriptor.
    u32 paint_table;
    u32 paint_table_offset;
    u32 paint_mask;
    u32 paint_pool;
    u32 paint_samples;
    float paint_spacing; // metres between samples
    i32 paint_tile[2];   // the tile the camera is over
    float paint_origin[2]; // the camera from that tile's corner, metres
};
static_assert(sizeof(TerrainPush) == 128);
// Right after the layers at TerrainPush::layers: what the ground creeping up things needs (terrain.slang's
// seam_share).
struct TerrainSeam {
    u32 depth; // read descriptor: the scene's depth
    u32 on;    // 1: some material has it, and the ground's heights are there
    u32 pad[2];
    WaterBed heights;
};
static_assert(sizeof(TerrainSeam) == 64);

// smaa.slang's SmaaPush (all three passes).
struct SmaaPush {
    float metrics[4]; // 1 / width, 1 / height, width, height
    u32 color;
    u32 edges;
    u32 weights;
    u32 area;
    u32 search;
    // HDR10 (PQ) image: its luma read as it is (already perceptual), over
    // the paper white's signal (hdr_white: 1 / PQ(paper white)); 0: sRGB.
    float hdr_white;
    u32 pad[2];
};
static_assert(sizeof(SmaaPush) == 48);

// shrink.slang's ShrinkPush.
struct ShrinkPush {
    float scale[2]; // source texels a target pixel spans, each way
    float size[2];  // the source, texels
    u32 color;
    u32 hdr; // 1: HDR10 (PQ) source and target: decoded, averaged, encoded
    u32 looks;         // 1: a picture shown smaller (show_picture)
    float paper_white; // and its white, nits, into an HDR10 target (0: an rgba8 one)
};
static_assert(sizeof(ShrinkPush) == 32);

// voxels.slang: one clipmap level, in the frame's levels upload.
struct VoxelLevel {
    float origin[4];   // xyz: the window's minimum corner, camera-relative; w: brick size (m)
    i32 brick[4];      // xyz: the window's minimum brick (slots wrap on it); w: 1 if the far field need look (stand-ins)
    // Bounds around every brick of the level (camera-relative; may be loose,
    // never tight): rays that miss them skip the level. Empty: min > max.
    // filled_max.w: the highest top of this level's bounds and every coarser
    // one's (-1e30: none), above which a rising ray meets nothing.
    float filled_min[4];
    float filled_max[4];
};
static_assert(sizeof(VoxelLevel) == 64);

// A sun shadow level (shadow_pages.h): its window of 16 x 16 pages in
// light space. Light-space x and y are the shadow basis's axes.
struct ShadowLevel {
    float origin[2];  // the window's minimum corner, light space, relative to the camera
    float page_size;  // metres
    float texel_size;
    i32 page[2];      // the window's minimum page (slots wrap on it)
    i32 pad[2];
};
static_assert(sizeof(ShadowLevel) == 32);

// voxels.slang's VoxelPush (the voxel debug view).
struct VoxelPush {
    u32 frame;
    u32 frame_offset;
    u32 pool;  // read descriptor of the brick pool (voxel::Brick each)
    u32 table; // read descriptor of the slot tables (u32 brick per slot, level after level)
    u32 levels; // VoxelLevel per level
    u32 levels_offset;
    u32 level_count;
    u32 bricks_per_axis;
    float background[4];
    u32 light;    // write descriptor of the voxel light pool
    u32 light_on; // 1: show the voxels with their light (bounce and the sun bit)
    u32 lamps;    // write descriptor of the lamp words (lamps_on 0: none)
    u32 lamps_on;
};
static_assert(sizeof(VoxelPush) == 64);

// voxel_light.slang: lighting voxel bricks (src/voxel_light.h).
inline constexpr u32 k_light_job_holes = 1u << 31;
struct LightJob {
    u32 index;    // the brick's pool index
    u32 level;    // | k_light_job_holes: holes in the land over it (levels of 8 m voxels and more: src/voxel_ground.h)
    u32 lamp_first; // its lamps (src/voxel_lamps.h): u32 entries in LightPush's list
    u32 lamp_count;
    i32 brick[4]; // xyz: its brick coordinate on the level; w: its bodies (src/voxel_bodies.h): first entry << 4 | count
    float ground[4]; // the land's height over the brick's lowest corners (-x-z, +x-z, -x+z, +x+z), metres over its lowest y (src/voxel_ground.h)
};
static_assert(sizeof(LightJob) == 48);
inline constexpr u32 light_job_level(const LightJob& j) { return j.level & ~k_light_job_holes; }

// A character's capsule in the voxel world's light (src/voxel_bodies.h), camera-relative.
struct VoxelBody {
    float a[3];
    float radius;
    float b[3];
    float pad0;
    float albedo[3];
    float pad1;
};
static_assert(sizeof(VoxelBody) == 48);

struct LightPush {
    u32 frame;
    u32 frame_offset;
    u32 jobs;     // read descriptor: LightJob each (cs_light), or u32 pool indices (cs_clear)
    u32 jobs_offset;
    u32 count;
    u32 pool;     // the voxel world (VoxelWorld in voxel_march.slang)
    u32 table;
    u32 levels;
    u32 levels_offset;
    u32 level_count;
    u32 bricks_per_axis;
    u32 light;    // write descriptor of the light pool
    // Lamps (src/voxel_lamps.h): the lamp word per voxel beside the light
    // pool (write descriptor; lamps_on 0: none), and this frame's lamps
    // (gpu::Light each) and the jobs' entries (u32 light index each).
    u32 lamps;
    u32 lamps_on;
    u32 lamp_lights;
    u32 lamp_lights_offset;
    u32 lamp_entries_offset;
    // Bodies (src/voxel_bodies.h): this frame's (VoxelBody each) and the
    // jobs' entries (u32 body index each); no job has any when there are none.
    u32 bodies;
    u32 bodies_offset;
    u32 body_entries_offset;
    u32 smooth_cones; // RenderSettings::gi_smooth_cones
    u32 land;         // read descriptor: the land's heights round the camera (land_map.slang; land_on 0: none)
    u32 land_offset;
    float land_x;     // its corner, camera-relative
    float land_z;
    u32 land_on;
};
static_assert(sizeof(LightPush) == 104);
inline constexpr u32 k_no_brick = ~0u;  // a slot with nothing in it
inline constexpr u32 k_unbuilt = ~1u;   // a slot not built yet: use the next coarser level

// Water (shaders/water.slang; src/water.h packs them).
struct WaterVertex {
    float position[3]; // camera-relative
    u32 look;          // its look (low nine bits); the top bit: rides the swell (k_water_swell_bit); a fall's sheet: water.h's k_water_fall_*
    float flow[2];     // m/s; the last eight bits of x: how far it has thinned out over the water under it (255: gone; riding the swell: `slope`)
    float rapids; // 0 to 1 (a fall's sheet: its width in metres)
    u32 slope;    // the surface's slope x, z: snorm16 each (low, high) of k_water_slope_most; riding the swell: how far it has thinned out (65535: gone)
};
static_assert(sizeof(WaterVertex) == 32);
struct WaterLook {
    float color[3];
    float turbidity;
    float absorption[3];
    float waves;
    float surf; // 0 to 1
    float caps; // 0 to 1
    float litter;  // 0 to 1
    float carried; // metres downstream its litter has gone, wrapped at k_water_course_period; under 0: it does not run
};
static_assert(sizeof(WaterLook) == 48);
// One travelling wave: height steepness / k * sin(k * dot(dir, xz) + phase),
// xz camera-relative (the camera's own place folded into phase).
struct WaterWave {
    float dir_x;
    float dir_z;
    float k;         // radians a metre (2 pi / wavelength)
    float steepness; // amplitude times k at waves 1
    float phase;     // radians, 0 to 2 pi
    float pad[3];
};
static_assert(sizeof(WaterWave) == 32);
// The sea's swell's waves (camera-relative phase): height a sin(k dir.p + phase).
struct SwellWave {
    float dir_x;
    float dir_z;
    float k;         // radians a metre
    float amplitude; // metres
    float phase;     // radians at the camera, 0 to 2 pi
    float pad[3];
};
static_assert(sizeof(SwellWave) == 32);
// What stands in the water (render::WaterObstacle), camera-relative: after
// the waves, 16 bytes (a count, then a circle round all any of them reaches:
// its middle's x and z and its radius, -1 with none) then k_max_water_obstacles of these.
struct WaterObstacle {
    float x;      // camera-relative, at the surface
    float z;
    float radius;
    float flow_x;
    float flow_z;
    float covered;
    float phase;
    float level; // its water's surface, camera-relative
};
static_assert(sizeof(WaterObstacle) == 32);
// Radii from its centre one of them reaches at most (water.slang's obstacles_here: its wake behind it,
// r + k_obstacle_carry * 2 r / k_obstacle_strouhal * k_obstacle_eddies + 3 r = 36 r; to its sides k_obstacle_reach, 6 r:
// that box's corner 36.5 r off).
inline constexpr float k_water_obstacle_reach = 37.0f;
inline constexpr u32 k_water_bed_bytes = 48;
// The seas' chop (water.slang's WaterChop): its fields' textures, right before the bed in the water's
// upload. `on` 0: none.
struct WaterChop {
    u32 move[3];   // descriptors (rgba32_float)
    u32 lean[3];
    float tile[3]; // metres each repeats over
    float at_x[3]; // the camera's place in each, metres (0 to its tile)
    float at_z[3];
    u32 on;             // bit 1: the chop's fields, bit 2: the ripples', bit 4: the foam's pattern, bit 8: the sea ice's, bit 16: the pattern is the foam's pictures, bit 32: the wakes'
    u32 ripple[2];      // descriptors (rgba32_float): the ripples' slopes
    float ripple_tile[2];
    float ripple_at_x[2]; // the camera's place in each
    float ripple_at_z[2];
    u32 foam;        // descriptor (rgba32_float): the foam's pattern (renderer.cpp's foam_pattern), `on` bit 4
    float foam_tile; // metres it repeats over
    u32 sea_ice[2];  // descriptors (rgba8_unorm): the sea ice's floes, its pancakes and drifts (src/sea_ice.h), `on` bit 8
    u32 wake[2];     // descriptors (rgba16_float): the waves of what moves in the water (WaterWakesInput), `on` bit 32
    float wake_side[2]; // metres each repeats over
    float wake_at_x[2]; // the camera's place in each
    float wake_at_z[2];
    float wake_centre[2]; // the squares' middle, camera-relative (x, z)
    float shafts;         // RenderSettings::water_shafts and water_specks
    float specks;
    float line; // RenderSettings::water_line
    u32 shaft_beams; // where the shafts' beams are (water_shaft_beams), bytes after this; 0: none
    float spare[2];
};
static_assert(sizeof(WaterChop) == 176);
inline constexpr u32 k_water_chop_bytes = 176;
struct WaterPush {
    u32 frame;
    u32 frame_offset;
    u32 data;           // the frame's water: vertices, indices, looks, waves (one upload)
    u32 vertices_offset; // bytes into `data`
    u32 indices_offset;
    u32 looks_offset;
    u32 waves_offset;
    u32 look_count;
    u32 light;          // the light before exposure to draw over (read)
    u32 depth;          // the scene depth (reverse-Z)
    u32 wave_count;
    u32 extras;         // shading's ResolveExtras (shadows, voxel light, sky, dust, lamps)
    u32 extras_offset;
    u32 extras_on;      // 0: shading had none (lit by the flat sky, unfogged)
    u32 under_on;       // 1: the near plane dips under the water the camera is in (FrameInput::underwater)
    u32 under_look;     // that water's look (an index into the looks)
    float under_level;  // its surface, camera-relative (metres)
    float flow_clock;   // running water's clock: seconds into its cycle (0 to k_water_flow_period)
    float surf_clock;   // the surf's clock: seconds into a wave's run in (0 to k_water_surf_period)
    float surf;         // how high the surf runs (0 to 1, from the wind)
    u32 swell_offset;   // bytes into `data`: the swell's waves
    u32 swell_count;    // 0: none
    u32 under_swell;    // 1: the camera's water rides the swell
    u32 sea_on;         // 1: this draw is a sea's rings (made from the vertex id), not the vertices; 2: its breakers' lips
    u32 sea_radii_offset; // bytes into `data`: the rings' radii (floats, the first 0)
    u32 sea_rings;      // how many radii
    float sea_level;    // camera-relative
    u32 sea_look;       // its look (an index into the looks)
    float whitecaps;    // the share of open water foaming on the crests (0 to 0.3, from the wind)
    float whitecap_z;   // the normal deviate the top `whitecaps` of the crests lie above (water_whitecap_z)
    float rain;         // how hard it rains on the water (0 to 1)
    float rain_clock;   // the weather's clock on the water: seconds into its cycle (0 to k_water_rain_period)
};
static_assert(sizeof(WaterPush) == 128); // (all push constants hold)

// One particle in the ring (effects plan FX1, particles.h): where and how
// it was born, all the closed form needs (particles.slang's Particle). A
// particle that bounces is one record a leg: each from where the last met
// the world, at the age it did (`start`), all with the first's `born`, seed
// and life (so its look and wobble go on by its whole age).
struct Particle {
    float position[3]; // at birth, relative to the ring's anchor (metres)
    u32 born;          // the particle clock at birth (microseconds, wrapping)
    float velocity[3]; // at birth (m/s)
    float life;        // seconds
    float air[3];      // the air it takes the speed of (m/s, the wind at birth)
    float stop;        // age it stops at, on the ground (>= life: never; negative: it is gone at -stop)
    u32 lift_drag;     // halves: lift (m/s^2 up: gravity down, buoyancy up) low, drag (1/s) high
    float start;       // age this record begins at (a bounce's leg: its motion from there; before: not drawn)
    float size;        // its style's sizes are scaled by
    u32 seed_style;    // seed << 8 | style
};
static_assert(sizeof(Particle) == 64);

// A particle style as the shaders read it (particles.slang's ParticleStyle).
struct ParticleStyle {
    float size_start;
    float size_end;
    float opacity_start;
    float opacity_end;
    float color_start[3];
    float emissive_end;
    float color_end[3];
    float soft;
    float emissive[3];
    u32 flags; // bit 0: streak, bit 1: lit, bit 2: usable (a bad style draws nothing), bit 3: wisp, bit 4: flame, bit 5: ball of fire
    float wobble;
    float pad[3];
};
static_assert(sizeof(ParticleStyle) == 80);
inline constexpr u32 k_particle_style_streak = 1u;
inline constexpr u32 k_particle_style_lit = 2u;
inline constexpr u32 k_particle_style_usable = 4u;
inline constexpr u32 k_particle_style_wisp = 8u;
inline constexpr u32 k_particle_style_flame = 16u;
inline constexpr u32 k_particle_style_fireball = 32u;

// One particle as this frame draws it (particles.slang's cs_prepare writes
// it, vs_main reads it): where, how big, lit and fogged.
struct ParticleDrawn {
    float center[3]; // camera-relative
    float size;      // half its width (metres; 0: not drawn)
    float light[3];  // the light it gives towards the camera (lit, emissive, fogged; before exposure)
    float opacity;
    float axis[3];   // a streak: half its length along its motion (camera-relative), as a flame; a puff: 0
    float soft;      // metres it fades into what it meets
    u32 seed;
    float view_z;    // its centre's depth along the view
    u32 streak;      // 1: drawn as a streak (a capsule), even when not moving; 2: a wisp; 3: a flame; 4: a ball of fire
    float age;       // seconds (a ball of fire: the share of its life)
};
static_assert(sizeof(ParticleDrawn) == 64);

// The particle passes' push constants (particles.slang's ParticlePush).
struct ParticlePush {
    u32 frame;
    u32 frame_offset;
    u32 ring;          // read: the particles (gpu::Particle, k_max_particles)
    u32 drawn;         // cs_prepare: write; vs_main: read (gpu::ParticleDrawn, `count`)
    u32 styles;        // read: gpu::ParticleStyle at styles_offset
    u32 styles_offset;
    u32 style_count;
    u32 first;         // ring index of the oldest alive
    u32 count;         // the alive range
    u32 now;           // the particle clock (microseconds, wrapping)
    u32 extras;        // shading's ResolveExtras (extras_on 0: none, lit by the frame's flat light)
    u32 extras_offset;
    float anchor[3];   // the ring's anchor, camera-relative (16-byte aligned: a float3 in the shader)
    u32 extras_on;
    u32 depth;         // the scene depth (reverse-Z), full size
    u32 accum;         // composite: the half-size sums
    u32 reveal;
    u32 half_width;    // the half-size targets
    u32 half_height;
    u32 light;         // composite: the light before exposure, read (the result goes to a target of its own)
    u32 pad[2];
};
static_assert(sizeof(ParticlePush) == 96);

// Hair (characters plan C6c, src/hair.h, shaders/hair.slang). A groom's
// buffer holds its strands (HairStrand each), then their points: 8 bytes
// each (x, y, z as 16 bits across the groom's bounds, 16 spare), 16 a
// strand, root first.
struct HairStrand {
    u32 guides01;       // the guides it follows: the first | the second << 16
    u32 guide2_weight0; // the third | the first's weight (16 bits of 0 to 1) << 16
    u32 weight1;        // the second's weight (the third's: what is left of 1)
    u32 seed;
};
static_assert(sizeof(HairStrand) == 16);
inline constexpr u32 k_hair_point_bytes = 8;

// A groom as a frame draws it (hair.slang's Groom).
struct HairGroom {
    float to_world[12];   // rows: the groom's space to camera-relative world (turn, size, place)
    float bounds_min[3];  // what its points' 16 bits span (the groom's space)
    u32 buffer;           // read descriptor: its strands and points
    float bounds_size[3];
    u32 points_offset;    // bytes into `buffer`
    u32 posed;            // read descriptor: its guides as simulated (float3 each, 12 bytes), with posed_on
    u32 posed_offset;
    u32 posed_on;         // 0: at rest
    u32 first;            // its first strand's place among the frame's drawn strands
    float color[3];
    float roughness;
    float half_width;     // metres, at the root: half a strand's width, sized and widened for the strands left out
    float tip_width;      // the share of it at the tip
    float variation;
    u32 count;            // strands drawn
    u32 stride;           // points a piece spans (1, 3, 5 or 15)
    u32 shadow_count;     // strands drawn into its tile of the sun's hair shadows (its first)
    u32 shadow_stride;    // points a piece of those spans
    float shadow_stands;  // the strands each of those stands for (count / shadow_count)
    float ball[4];        // camera-relative centre and radius: what its shadow tile spans
};
static_assert(sizeof(HairGroom) == 160);
static_assert(offsetof(HairGroom, ball) == 144); // (shading_extras.slang's hair_shade reads it there)

// A strand's point as drawn (cs_pose writes where it is, cs_light its light; the ribbons read it).
struct HairPoint {
    float position[3]; // camera-relative
    u32 light;         // towards the camera, before exposure: rgb 9 bits each and a shared 5-bit exponent
};
static_assert(sizeof(HairPoint) == 16);

// The hair passes' push constants (hair.slang's HairPush).
struct HairPush {
    u32 frame;
    u32 frame_offset;
    u32 grooms;        // read: gpu::HairGroom at grooms_offset
    u32 grooms_offset;
    u32 groom;         // which of them this draw or dispatch is
    u32 drawn;         // cs_pose, cs_light: write; the ribbons: read (gpu::HairPoint)
    u32 extras;        // shading's ResolveExtras (extras_on 0: none)
    u32 extras_offset;
    u32 extras_on;
    u32 depth;         // the scene's depth (reverse-Z)
    u32 front;         // the nearest hair's depth
    u32 accum;         // composite: the sums
    u32 reveal;
    u32 light;         // composite: the light before exposure
    u32 shadow_depth;  // the hair shadows' tiles: the depth nearest the sun (shadows_on 1)
    u32 shadow_opacity; // and how much hair lies within three depths of it, and in all
    u32 shadows_on;
    u32 lamps_on;      // the frame's lamps light hair (with extras_on)
    u32 pad[2];
};
static_assert(sizeof(HairPush) == 80);

// water_sim.slang's WaterSimPush (src/water_sim.h).
struct WaterSimPush {
    u32 state; // write descriptor
    u32 width;
    u32 height;
    float spacing;
    float dt;
    float gravity;
    float roughness;
    float min_depth;
    float max_courant;
    u32 edges; // open edges: 1 west, 2 east, 4 south, 8 north
    u32 bed;   // byte offsets into state
    u32 lift;
    u32 depth;
    u32 u;
    u32 u2;
    u32 qx;
    u32 w;
    u32 w2;
    u32 qz;
    u32 share;
    u32 sources; // read descriptor: (cell, flow's float bits) pairs
    u32 source_offset;
    u32 source_count;
    u32 hold;      // byte offset: cells held at a level (not finite: free)
    u32 hold_rate; // byte offset: how fast each is pulled to it (1/s)
    u32 lift_next; // byte offset: set_lift's new lift
    u32 hold_u;    // byte offsets: the speed held water is calmed to, across each face
    u32 hold_w;
};
static_assert(sizeof(WaterSimPush) == 112);
// water_sim_mesh.slang's WaterMeshPush.
struct WaterMeshPush {
    u32 state; // write descriptor (the sim's arrays: read)
    u32 mesh;  // write descriptor
    u32 width;
    u32 height;
    float spacing;
    u32 stride;
    u32 quads_x;
    u32 quads_z;
    float origin[3]; // cell (0, 0)'s outer corner, camera-relative
    u32 look;
    float min_depth;
    u32 bed; // byte offsets into state
    u32 lift;
    u32 depth;
    u32 u;
    u32 w;
    u32 indices_offset;
    u32 pad;
};
static_assert(sizeof(WaterMeshPush) == 80);

// foliage.slang's Grow: a kind's grow parameters, 256 bytes a kind in an uploaded table.
struct FoliageGrow {
    u32 frame = 0;
    u32 frame_offset = 0;
    u32 instances = 0;
    u32 first = 0;
    u32 capacity = 0;
    u32 anchor = 0;
    u32 counter = 0;
    u32 meshes = 0;
    u32 mesh_offset = 0;
    u32 mesh = 0;
    u32 material = 0;
    u32 seed = 0;
    float spacing = 0.0f;
    float density = 0.0f;
    float jitter = 0.0f;
    float scale_min = 0.0f;
    float scale_max = 0.0f;
    float height_min = 0.0f;
    float height_max = 0.0f;
    float slope_min = 0.0f;
    float slope_max = 0.0f;
    float align = 0.0f;
    float sink = 0.0f;
    float clump_size = 0.0f;
    float clumping = 0.0f;
    float reach = 0.0f;
    i32 i0 = 0;
    i32 j0 = 0;
    u32 side = 0;
    float base_x = 0.0f;
    float base_z = 0.0f;
    i32 knot_x = 0;
    i32 knot_z = 0;
    float knot_offset_x = 0.0f;
    float knot_offset_z = 0.0f;
    float eye_y = 0.0f;
    u32 heights_table = 0;
    u32 heights_table_offset = 0;
    u32 heights_mask = 0;
    u32 heights_pool = 0;
    u32 heights_samples = 0;
    float heights_spacing = 0.0f;
    u32 crush_table = 0;
    u32 crush_table_offset = 0;
    u32 crush_mask = 0;
    u32 crush_pool = 0;
    float crush_texel = 0.0f;
    u32 crush_now = 0;
    i32 tile_x = 0;
    i32 tile_z = 0;
    float origin_x = 0.0f;
    float origin_z = 0.0f;
    u32 mask_table = 0;
    u32 mask_table_offset = 0;
    u32 mask_mask = 0;
    u32 mask_pool = 0;  // ~0: none (a masked kind then grows nothing)
    float mask_texel = 0.0f;
    u32 mask_bit = ~0u; // ~0: not masked
    u32 shade = 0;      // 1: blades, which shade the ground and each other (cs_shade)
    // Far grass (terrain.slang's far_grass): its leaf a square metre of ground seen from afar (0:
    // none); bit 0: ground with no mask tile counts as grown (a kind kept out of water alone), bits 8
    // to 15: how strongly its blades shade the ground near (0 to 255); its colour from afar (linear).
    float tint = 0.0f;
    u32 far_bits = 0;
    float far_color[3] = {};
};
static_assert(sizeof(FoliageGrow) == 256);
static_assert(offsetof(FoliageGrow, shade) == 232 && offsetof(FoliageGrow, tint) == 236 &&
              offsetof(FoliageGrow, far_bits) == 240 &&
              offsetof(FoliageGrow, far_color) == 244); // (terrain.slang reads them there)
// cs_grow: the kind's parameters at params_offset. cs_shade: `kinds` of them from there, and the
// grass shade's grid (side texels a side of `texel` metres, texel (0, 0)'s corner at camera-relative
// (base_x, base_z)) written to `target` (float4 a texel: leaf, top, ground from the eye, known).
struct FoliagePush {
    u32 params = 0;
    u32 params_offset = 0;
    u32 kinds = 0;
    u32 target = 0;
    float base_x = 0.0f;
    float base_z = 0.0f;
    float texel = 0.0f;
    u32 side = 0;
    float reach = 0.0f; // cs_shade: the furthest shading kind's reach (none past it)
    float edge = 0.0f;  // and the grid's reach each way from the camera (faded out over the last 8 m to it)
    u32 pad[2] = {};
};
static_assert(sizeof(FoliagePush) == 48);

// Assemblies (assembly.slang; Renderer::set_assembly). A placement: rows of its 3x4 transform in
// its plant's space, its part's mesh and largest scale. An entry per assembly: its placements'
// first and count, its far mesh's error (metres). An item per plant expanded: (instance, assembly,
// its first slot in the room, -).
inline constexpr u32 k_assembly_item_words = 4;
struct AssemblyPlacement {
    float rows[12];
    u32 mesh;
    float max_scale;
    u32 pad[2] = {};
};
static_assert(sizeof(AssemblyPlacement) == 64);
struct AssemblyEntry {
    u32 first;
    u32 count;
    float far_error;
    u32 pad = 0;
};
static_assert(sizeof(AssemblyEntry) == 16);
struct AssemblyPush {
    u32 frame = 0;
    u32 frame_offset = 0;
    u32 instances = 0;
    u32 placements = 0;
    u32 entries = 0;
    u32 items = 0;
    u32 items_offset = 0;
    u32 item_count = 0;
    u32 first = 0;
    u32 capacity = 0;
    u32 anchor = 0;
    u32 pad[5] = {};
};
static_assert(sizeof(AssemblyPush) == 64);

} // namespace giant::render::gpu
