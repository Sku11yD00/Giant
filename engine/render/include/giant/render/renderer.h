// The renderer: turns plain per-frame data (a camera, lighting and a list of
// instances) into a lit image. It never sees the world or the editor, so it
// can be swapped or tested on its own (docs/architecture.md).
//
// Every mesh is cluster LOD (geometry/clusters.h). Each frame the GPU picks,
// per instance, the clusters whose detail is just under a pixel of error,
// inside the view and not hidden behind what is already drawn (two-pass
// occlusion culling against a depth pyramid), and draws them with mesh
// shaders (or a vertex-shader fallback) into a visibility buffer: per pixel,
// which triangle covers it. One full-screen pass then shades every pixel
// once: decals stamped on (binned into screen tiles on the CPU), then a sun
// with GGX specular and sky/ground ambient, tone mapped. Draw calls do not
// grow with instances, meshes or materials: every instance of every mesh
// goes through the same few passes.
//
// Sun shadows are virtual shadow maps (src/shadow_pages.h): a clipmap of
// pages seen from the sun, drawn from the same clusters with the same
// culling, only where shading asked for them, cached until what casts onto
// them changes, a budgeted number of pages a frame.
//
// The CPU can pick the clusters instead (RenderSettings::gpu_culling off):
// the same cut, for reference and tests, on any backend.
//
// Geometry streams: a fixed pool of GPU memory holds the cluster groups the
// view needs, loaded as culling asks for them and evicted when unused
// (src/streaming.h). Until finer detail arrives, coarser clusters stand in.
#pragma once

#include "giant/core/math.h"
#include "giant/core/shallow_water.h"
#include "giant/core/types.h"
#include "giant/core/wind.h"
#include "giant/geometry/clusters.h"
#include "giant/geometry/groom.h"
#include "giant/rhi/rhi.h"
#include "giant/voxel/clipmap.h"

#include <array>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace giant::render {

namespace gpu {
struct MeshEntry; // src/gpu_layout.h
struct WetBody;
struct WaterChop;
struct FoliageGrow;
struct AssemblyPlacement;
struct Material;
struct MaterialWind;
struct MaterialGrime;
struct MaterialGlow;
struct MaterialRoad;
struct WaterBed;
struct GpuOccluder;
struct GpuCoverBody;
struct VoxelLevel;
struct ShadowLevel;
struct FrameConstants;
struct CullPush;
struct HairPush;
struct ResolvePush;
struct ResolveExtras;
struct SkyParams;
struct SkyPush;
}
class GeometryStreamer; // src/streaming.h
class VoxelScene;       // src/voxel_scene.h
class InstanceStore;    // src/instance_store.h
class PipelineList;     // src/pipeline_list.h
class GroundTileStore; // src/terrain_paint.h
class ShadowPages;      // src/shadow_pages.h
class VoxelLight;       // src/voxel_light.h
class VoxelLightBudget; // src/voxel_light.h
class VoxelGround; // src/voxel_ground.h
class LandMap;
struct ShadowWindows;
struct DecalBins;       // src/decals.h
struct LightBins;       // src/lights.h
struct DepthSnapshot;   // src/light_occlusion.h
struct MirrorView;      // src/mirror.h
class LocalShadows;     // src/local_shadows.h
struct LampBoundsReading; // src/local_shadows.h
class VoxelLamps;
class GlowLights;       // src/voxel_lamps.h
class WaterSim;         // src/water_sim.h
class VoxelBodies;      // src/voxel_bodies.h
class ParticleRing;     // src/particles.h
class Grooms;           // src/hair.h
struct PreparedGroom;   // src/hair.h: a groom packed for add_groom
struct HairPlan;

// A mesh loaded into the renderer: a built-in shape or one added with
// add_mesh.
using MeshId = u32;
inline constexpr MeshId k_no_mesh = ~0u;

enum class BuiltinMesh {
    cube,   // 1 m, centred
    sphere, // 1 m wide, centred
    plane,  // 1 m square at y = 0, facing +Y
};

// A texture loaded into the renderer with add_texture: a slot (low 20
// bits) and that slot's generation (high 12), so an id kept after
// remove_texture stops resolving instead of showing whatever is added there
// next.
using TextureId = u32;
inline constexpr TextureId k_no_texture = ~0u;

// Streamed textures (Renderer::stream_texture): a texture holds its levels
// from a first mip down, and finer levels come and go. A texture from one
// of its levels down is a texture of its own: this is its description.
rhi::TextureDesc texture_from_mip(const rhi::TextureDesc& desc, u32 first_mip);
// The coarsest level a texture may start at: its last, or for a
// block-compressed one the last whose sides are whole blocks (multiples
// of 4).
u32 coarsest_first_mip(const rhi::TextureDesc& desc);

// Where a streamed texture stands (Renderer::texture_residency).
struct TextureResidency {
    static constexpr u32 k_not_seen = ~0u;
    u32 first_mip = 0;  // the finest level on the GPU
    u32 target_mip = 0; // where it is going (first_mip when nothing is under way)
    // The finest level the drawn pixels needed lately (GPU feedback over
    // the last 32 to 64 frames, read back two frames late); k_not_seen if
    // nothing drew it then.
    u32 wanted_mip = k_not_seen;
    u64 bytes = 0; // on the GPU
};

inline constexpr u32 k_no_eye_look = ~0u;
inline constexpr u32 k_max_eye_looks = 255;

// How an eye looks (Material::eye_look; FrameInput::eye_looks). An eye is
// a mesh with uvs whose iris is centred at uv (0.5, 0.5), `iris_radius`
// wide in uv (the usual eye texture layout; any transform, skinned too).
// The iris lies under the cornea: what shows through it is where the view
// ray, bent at the cornea (index 1.376), meets the iris plane
// `iris_depth` (of the iris radius) below, so the iris and pupil shift and
// foreshorten as the eye turns, as real ones do. `painted`: the material's
// base colour texture holds the iris and pupil (sampled where the bent ray
// lands); else they are drawn: `iris_color` with a black pupil
// `pupil_radius` (of the iris) wide, the material's base colour the white.
// A dark ring `limbal` (of the iris radius) wide, `limbal_darkness` deep,
// rims the iris. The whole eye is wet: non-metal, its highlight at
// `cornea_roughness`, off a cornea bulging out over the iris (`bulge`: how
// far its normal leans from the centre at the rim). `shade` darkens the
// white toward its edge, where lids and lashes shade it, toward
// `shade_color` (linear; black: darker alone): from 1.5 iris radii to the
// edge, or wholly past `shade_to` fading in from `shade_from` (uv from the
// centre). The white is drawn
// `white_brightness` (0 to 2) as bright, the iris `iris_brightness`.
struct EyeLook {
    float iris_radius = 0.15f;      // uv (0.02 to 0.5)
    float pupil_radius = 0.3f;      // of the iris radius (0 to 0.95)
    float iris_depth = 0.35f;       // of the iris radius (0 to 0.45)
    float limbal = 0.15f;           // of the iris radius (0 to 0.5)
    float limbal_darkness = 0.7f;   // 0 to 1
    Vec3 iris_color{0.25f, 0.4f, 0.55f};
    bool painted = false;
    float cornea_roughness = 0.06f; // 0.045 to 1
    float bulge = 0.3f;             // 0 to 1
    float shade = 0.5f;             // 0 to 1
    Vec3 shade_color{0.0f, 0.0f, 0.0f}; // 0 to 1
    float white_brightness = 1.0f;  // 0 to 2
    float iris_brightness = 1.0f;   // 0 to 2
    float shade_from = 0.0f;        // uv from the centre (0 to shade_to)
    float shade_to = 0.0f;          // uv (0.02 to 1; 0: from 1.5 iris radii to the edge, squared)
    // The upper lid's shade over the white (Character Creator's eye occlusion shell): lid_shade
    // (0 to 1, 0 none) of the way toward lid_color, fading in from lid_from to lid_to (uv from the
    // centre toward the lid, -1 to 1), the lid lid_angle degrees from the uvs' +v toward +u.
    float lid_shade = 0.0f;
    Vec3 lid_color{0.5f, 0.5f, 0.5f};
    float lid_from = 0.05f;
    float lid_to = 0.3f;
    float lid_angle = 0.0f;
    // With limbal_to (iris radii, 0 to 4; 0: the ring over the outer `limbal`): the iris darkened
    // limbal_darkness deep, smoothly from limbal_from (0 to limbal_to) out to limbal_to.
    float limbal_from = 0.0f;
    float limbal_to = 0.0f;
    // With white_to (iris radii, 0 to 4; 0: as painted), a painted iris gives way softly to
    // white_color (linear, 0 to 1) from white_from (0 to white_to) out to white_to, then back to its
    // painted white as far past it: Character Creator's iris fading into its white over its edge.
    float white_from = 0.0f;
    float white_to = 0.0f;
    Vec3 white_color{0.85f, 0.8f, 0.78f};
    // The wet line where the eye meets the lower lid (opposite lid_angle; the lid is whatever skin
    // is drawn there): how high it stands (0 to 1, 0 none) and how wide it is (uv, 0.002 to 0.1).
    float tear_line = 0.0f;
    float tear_width = 0.02f;
};

inline constexpr u32 k_no_hair_card_look = ~0u;
inline constexpr u32 k_max_hair_card_looks = 255;

// How hair on cards looks (Material::hair_card_look;
// FrameInput::hair_card_looks): cards with the hair painted on them, lit
// as hair. The strands run along the cards' v, from the roots at v = 0
// to the tips at 1 (`along_u`: along u; `flip`: roots at 1). Two
// highlights run across them (Scheuermann's two shifted lobes, after
// Kajiya and Kay): a white one moved `shift` toward the roots and one in
// the hair's colour moved as far toward the tips and twice as wide,
// their width the material's roughness; light from behind glows through
// by `backlight`, and the diffuse light wraps round (hair is not a
// sheet). Across a card `strands` strands (over one unit of uv) each
// catch the light a little apart, by `variation`. The roots are darker by
// `root_darkness`; the material's occlusion map says how deep a strand
// lies (white: on top), and the deep ones take less of the lights too, by
// `depth_shade`. Metal is not used. With multisampling a card's cut-out
// edge over anything but its own head's other cards takes its share of
// the pixel, so thin tips fade and do not blink (its cards within 2% of
// the distance of each other, of one instance, are one surface:
// RenderSettings::multisampling_hair_layers).
struct HairCardLook {
    float shine = 1.0f;         // 0 to 4
    float second_shine = 0.6f;  // 0 to 4
    float shift = 0.1f;         // -0.5 to 0.5
    float backlight = 0.4f;     // 0 to 1
    float root_darkness = 0.3f; // 0 to 1
    float strands = 96.0f;      // 1 to 1024
    float variation = 0.3f;     // 0 to 1
    float depth_shade = 0.5f;   // 0 to 1
    bool along_u = false;
    bool flip = false;
    // Character Creator's hair maps (linear, over the mesh's uvs; k_no_texture: none, and the
    // uvs and hashed strands above stand in; each is one more texture read on a hair pixel):
    // `flow_map` each texel's strand direction (R along +u, G up the image, as a normal map's
    // slopes) for both highlights; `root_map` (R) how far along its strand a texel is, 0 at the
    // root, in the uvs' place; `id_map` (R) each strand's own number, in the hash's place: its
    // lightness and highlights vary by it, moved by `id_shift_dark` (ID 0) to `id_shift_light`
    // (ID 1), -0.5 to 0.5, on top of `shift`.
    TextureId flow_map = k_no_texture;
    TextureId root_map = k_no_texture;
    TextureId id_map = k_no_texture;
    // Where it shines (R; k_no_texture: everywhere): both highlights times it.
    TextureId shine_mask = k_no_texture;
    float id_shift_dark = 0.0f;
    float id_shift_light = 0.0f;
    // `recolor` (0 to 1; 0: the colour map as it is, and no cost) of the colour gives way to one
    // made from its lightness: `root_tip` (0 to 1) of `root_color` at the roots blending to
    // `tip_color` at the tips (linear), and over it each dye on the strands whose ID lies in its
    // range (Dye: by the ID map alone; none without one).
    float recolor = 0.0f;
    float root_tip = 1.0f;
    Vec3 root_color{0.14f, 0.07f, 0.045f};
    Vec3 tip_color{0.33f, 0.18f, 0.12f};
    struct Dye {
        Vec3 color{1.0f, 1.0f, 1.0f};
        float strength = 0.0f; // 0 to 1
        float from = 0.1f;     // IDs from..to (0 to 1), wholly at peak
        float peak = 0.2f;
        float to = 0.3f;
        float root_mask = 0.0f;        // 0 to 1: that much of it fades out toward the roots
        float root_mask_invert = 0.0f; // 0 to 1: toward the tips instead
    };
    Dye dyes[2];
    // The colour painted on the mesh's vertices (geometry::pack_paint; ClusterMesh::paint, one for the
    // whole mesh, on one without bones): `painted` (0 to 1) of the way to `painted_color` (linear)
    // where it is black, not at all where it is white.
    float painted = 0.0f;
    Vec3 painted_color{0.0f, 0.0f, 0.0f};
};

inline constexpr u32 k_no_skin_look = ~0u;
inline constexpr u32 k_max_skin_looks = 255;

// How skin looks (Material::skin_look; FrameInput::skin_looks). The light
// its pixels take spreads under the surface by a measured skin profile
// (red furthest, blue least) over `scatter` metres at its widest, in a
// pass of its own (RenderSettings::subsurface_scattering); `strength` (0
// to 1) how much of the light spreads. Its highlight is two GGX lobes, at
// the material's roughness times lobe_roughness[0] and [1], the second
// lobe_mix of the whole: a sharp sheen over a broad soft one.
// Light also passes through its thin parts (ears, nostrils, fingers held up
// to the light): how much skin lies between a point and the sun or a
// shadowed lamp, from their shadow depths, dims it by the same profile
// (red passes furthest), `transmission` (0 to 1) of it. `transmission_map`
// (a linear map over the mesh's uvs, red: 1 where it is thin, Character
// Creator's Transmission Map; k_no_texture: none) says instead how much
// gets through, reddened, the same at any size: through where nothing
// thicker than an ear or a finger (at the character's size) stands between
// it and the light. `detail_normal`: a
// linear normal map (pores, fine wrinkles) over the mesh's uvs times
// `detail_tiling`, bending the shading normal on top of the material's own
// normal map (an unknown, removed or sRGB texture: none).
// Relief (RenderSettings::skin_relief; architecture.md, "Skin relief"):
// near the camera a skinned mesh's triangles with this skin are cut finer
// where their edges pass a few pixels on screen, each edge into at most
// 2^`relief_levels` segments (0 to 6; 0: no relief), rounded toward their
// corners' normals, and their new points pushed along the normal by
// `displacement` (a linear map over the mesh's uvs, red: height 0 to 1;
// k_no_texture: rounding alone) times `displacement_depth` (mesh units the
// map's whole range spans, 0 to 1: a person's skin a millimetre or two).
// Only opaque one-sided skin.
struct SkinLook {
    float scatter = 0.012f;   // metres (0.0005 to 100: a person's is 0.1 at most, a giant's that times her size)
    float strength = 1.0f;    // 0 to 1
    float lobe_roughness[2] = {0.75f, 1.3f}; // times the material's (0.1 to 4)
    float lobe_mix = 0.15f;   // 0 to 1
    float transmission = 1.0f; // 0 to 1
    TextureId transmission_map = k_no_texture;
    // Two masks in one linear texture (k_no_texture: none): red, how much of its detail normals
    // show there (1: all); green, its `strength` there (0.5: as it is, 1: twice it, kept to 1).
    TextureId masks = k_no_texture;
    TextureId detail_normal = k_no_texture;
    float detail_tiling = 16.0f; // 1 to 256
    float detail_strength = 1.0f; // 0 to 1: how deep its bumps are, of the map's
    float gloss = 1.0f; // 0 to 1: roughness 1 - gloss * (1 - the material's) (world::SkinLook::gloss)
    // The roughness texture's second channel is not metal but how much of its highlights and
    // reflections the skin keeps there (world::SkinShine).
    bool shine = false;
    TextureId displacement = k_no_texture;
    float displacement_depth = 0.0f; // mesh units (0 to 1)
    u32 relief_levels = 5;           // 0 to 6
    // Its expression wrinkles (FrameInput::skin_wrinkles; k_no_skin_wrinkles: none).
    u32 wrinkles = 0xFFFFFFFFu;
    // A glow over it this frame (FrameInput::skin_glows; k_no_skin_glow: none).
    u32 glow = 0xFFFFFFFFu;
};
inline constexpr u32 k_no_skin_wrinkles = 0xFFFFFFFFu;
inline constexpr u32 k_no_skin_glow = 0xFFFFFFFFu;

// Light of its own over a character's skin (a giant's growth pulse): every skin
// surface whose look names it (SkinLook::glow) gives off `color` times `strength`
// times the sum of these shares: `even` everywhere; `rim` at grazing angles (her
// outline against what is behind her, which the bloom spreads into a halo);
// `lines`, thin bright lines winding over the skin (laid out over its uvs,
// `line_scale` to a uv unit, drifting with `flow` seconds; kept sharp at any
// distance); `band`, a bright ring `band_width` of her height wide at `band_at`
// (0 her feet, 1 the top of her `height` metres over `feet`, along +y), which
// the game moves up her; and `core`, the skin within `core_radius` metres of
// `core_at` (a heart, a belly) brightest at it. One whose strength is 0 is not
// sent and costs nothing; one that glows costs only its own skin's pixels a
// little arithmetic (no texture reads). Not in the voxel world's bounce light
// (light of the game's: a LocalLight lights what is round her).
struct SkinGlow {
    Vec3 color{1.0f, 0.25f, 0.6f}; // linear
    float strength = 0.0f;         // 0 to 1000
    float even = 0.1f;             // shares, 0 to 16 each
    float rim = 1.0f;
    float lines = 1.0f;
    float line_scale = 6.0f;       // 0.5 to 256
    float flow = 0.0f;             // seconds (wrapped)
    float band = 0.0f;
    float band_at = 0.0f;          // -1 to 2
    float band_width = 0.08f;      // 0.005 to 1
    DVec3 feet{};
    float height = 1.8f;           // metres (0.01 to 100000)
    DVec3 core_at{};
    float core_radius = 0.0f;      // metres (0: none; to 100000)
    float core = 0.0f;
};
inline constexpr u32 k_max_skin_glows = 16; // a frame (past them: no glow)

// Expression wrinkles of one face this frame: up to three sets of maps
// drawn over the skin's own (each a whole map of the same uvs: the face
// with one family of expressions' creases in it), and how much of each
// set shows where, as a coarse grid over the uvs: k_wrinkle_grid squared
// texels, row by row from v = 0, a set's weight (0 to 255) in each of the
// low three bytes (set 0 lowest). The game fills the grid from the face's
// pose (which shapes are on, and where each creases the skin); a pixel
// reads it smoothed between texels, then bends its normal toward each
// set's `normal` (linear, as the material's own), and takes its roughness
// (`roughness`, linear: R) and colour (`base_color`, sRGB) toward the
// set's, by that weight. A set's maps are only read (and only wanted
// sharp) where its weight is over nothing, and a face whose whole grid is
// 0 (at rest) is not sent at all: its skin is shaded as skin without. k_no_texture: that map as the skin's own.
// This frame's pose alone: nothing is kept from frame to frame.
inline constexpr u32 k_wrinkle_grid = 64;
inline constexpr u32 k_wrinkle_sets = 3;
inline constexpr u32 k_max_skin_wrinkles = 64; // faces a frame (past them: no wrinkles)
struct SkinWrinkles {
    TextureId normal[k_wrinkle_sets] = {k_no_texture, k_no_texture, k_no_texture};
    TextureId roughness[k_wrinkle_sets] = {k_no_texture, k_no_texture, k_no_texture};
    TextureId base_color[k_wrinkle_sets] = {k_no_texture, k_no_texture, k_no_texture};
    std::span<const u32> weights; // k_wrinkle_grid * k_wrinkle_grid (another size: no wrinkles)
};

// The colour a crown of leaves made as triangles (a two-sided material with `canopy`) shows from
// afar, of its leaves' own: such a crown shades itself, leaf over leaf with dark between, which one
// voxel or a far tile's lit top does not. Darker and deeper in colour by what the trees drawn were
// beside their far tiles (50 of 255 brighter and greyer; the owner's machine, 2026-12-08). The voxel
// world's stand-ins and the far tiles both take it, so the two match.
inline constexpr float k_leaves_shade = 0.48f;
inline constexpr float k_leaves_depth = 1.3f;
inline Vec3 leaves_from_afar(const Vec3& c) {
    const float grey = (c.x + c.y + c.z) / 3.0f;
    const auto deepened = [grey](float v) {
        const float d = grey + (v - grey) * k_leaves_depth;
        return (d > 0.0f ? d : 0.0f) * k_leaves_shade;
    };
    return {deepened(c.x), deepened(c.y), deepened(c.z)};
}

// How a surface looks (metal/roughness PBR). Instances share them by index
// into FrameInput::materials, so a kit used a thousand times sends its few
// materials once.
enum class SeasonTurn : u8 { automatic, evergreen, leaves, grass };

struct Material {
    Vec3 base_color{0.8f, 0.8f, 0.8f}; // linear
    float roughness = 0.5f;
    float metallic = 0.0f;
    Vec3 emissive{}; // linear
    // How it moves in FrameInput::wind (giant/core/wind.h; 0 to 4 each):
    // bending from its base (trees, grass) and shaking at its tips (leaves).
    float sway = 0.0f;
    float flutter = 0.0f;
    // Textures over the mesh's uvs (giant/texture cooks them), each
    // k_no_texture for none; an unknown or removed id counts as none, and so
    // does a texture of the wrong colour space (logged once): base colour
    // must be sRGB, the others linear. Combined as glTF combines its maps,
    // in the cooker's channels: base colour multiplies base_color (its
    // alpha cuts out, with alpha_cutoff); the normal map (x in
    // R, y in G, green up, z rebuilt) bends the shading normal in the mesh's
    // tangent frame; roughness (R) and metallic (G) multiply theirs;
    // occlusion (R) dims the ambient, bounce and reflected light, not the
    // sun's. Sampled with wrapping. Only meshes drawn as meshes show them:
    // the voxel world (the far field, GI's bounce) takes base_color times
    // base_color_average below.
    TextureId base_color_texture = k_no_texture;
    TextureId normal_texture = k_no_texture;
    TextureId roughness_metal_texture = k_no_texture;
    TextureId occlusion_texture = k_no_texture;
    // Ground: shaded from FrameInput::terrain_layers instead (its own
    // values where none are given; its own textures never: the layers map
    // theirs by world position). The voxel world (GI's bounce, the far
    // field) still takes base_color: set it near the layers' average.
    bool terrain = false;
    // The ground itself (terrain tiles, layered or not): what a print (Decal::press) is laid on.
    bool ground = false;
    // Leaves, grass, cloth: seen from both sides (no back-face culling; the
    // back's normal is turned to the viewer). Each kind of material
    // in a frame (one- or two-sided, solid or cut out) is a visibility pass.
    bool two_sided = false;
    // In the sun's and lamps' shadow pages (false: eyelashes; contact shadows still see it).
    bool casts_shadow = true;
    // Thin surfaces (leaves): how much of the sun shines through to the
    // side away from it (0 to 1), tinted by the base colour.
    float translucency = 0.0f;
    // Small shiny things in their thousands (icicles): reflections as a rough surface's, a wide glow, however
    // smooth it is; the sun's and lamps' glints stay sharp. A sharp ray a pixel costs the most just where
    // its picture is too thin to be seen.
    bool soft_reflections = false;
    // Cut-outs (leaves on cards, grass, fences): where the base colour
    // texture's alpha is under this (0 to 1), nothing is there, in the
    // image and in shadows. 0, or no base colour texture (yet): solid.
    // Drawn in a visibility pass of their own.
    float alpha_cutoff = 0.0f;
    // Leafy crowns (0 to 1): the shading normal bends this far towards the
    // direction out from the instance's bounding sphere's centre, so a
    // crown of cards is lit as one rounded mass (kept from facing away from
    // the viewer); the voxel world's facing bends the same way. Shadows
    // keep the surface's own normal. At 1 the normal map's detail is gone
    // (0.5 to 0.8 keeps some); the middle is the crown's at rest, so a
    // swaying crown's light shifts a little.
    float canopy = 0.0f;
    // For the voxel world, which cannot sample textures: the base colour
    // texture's average colour (linear; for a cut-out, of what its cutoff
    // leaves: texture::summarize_color), which multiplies base_color there,
    // and, for a cut-out, the share of its surface alpha_cutoff leaves (0
    // to 1), which thins its voxels to match (voxel::BrickBuilder). Both
    // count only with base_color_texture. The caller keeps them in step
    // with the texture: 1 while it has none (0 for a clear one standing in). A change
    // builds the voxels of its instances again.
    Vec3 base_color_average{1.0f, 1.0f, 1.0f};
    float coverage = 1.0f;
    // A road's (Instance::laid, its uv's u in repeats from its middle): how the weather lies on it.
    // Metres a repeat of its uv spans (0: not a road; its width is its mesh's: geometry::pack_laid);
    // how much water gathers in its wheel tracks and along its sides (0 to 2); how packed the snow
    // is where wheels run (0: as beside the road, 1).
    float road_repeat = 0.0f;
    float road_puddles = 1.0f;
    float road_tracks = 1.0f;
    // What a road's roughness texture's values are shifted by (-1 to 1, added before the
    // material's own roughness multiplies them; 0: as they are), so a texture that reads as wet
    // draws as a dry road's with its detail kept. The weather wets the road after it. Also on what
    // is not laid (a slab thrown off the road); nothing without a roughness texture.
    float road_dry_shift = 0.0f;
    // A road's textures are pictures of a road, its verges and painted lines in them, not a tile
    // (world::RoadImageFit): laid from its left edge to its right whatever its width, or from its
    // middle to each edge.
    struct RoadImage {
        bool strip = false;  // (false: a tile, the rest unread)
        bool half = false;
        bool turned = false; // the road runs along the image's width
        float length = 4.0f; // metres of road an image covers along it
        float from = 0.0f, to = 1.0f;             // across the image: left edge to right (half: middle to edge)
        float plain_from = 0.0f, plain_to = 0.0f; // its bare surface, all that is drawn where it lies on
                                                  // another road (none: from and to the same)
        // That surface's mean colour (linear, as base_color_average; black: not evened). Where it is
        // drawn, the picture's lighter and darker stretches along the road are evened to it, or they
        // meet the other road's in a step along the crossing's edge.
        Vec3 plain_color{0.0f, 0.0f, 0.0f};
        bool operator==(const RoadImage&) const = default;
    } road_image{};
    // Skin: an index into FrameInput::skin_looks (k_no_skin_look, or past
    // them: not skin). Light under skin spreads out before it leaves
    // (subsurface scattering) and its highlight has two lobes.
    u32 skin_look = k_no_skin_look;
    // Skin on something drawn at any size (a character: a giant's skin is a person's seen
    // bigger): its light spreads over the look's scatter times the instance's largest scale,
    // as far across her as across a person (left as given it would be lost in a pixel and
    // she would look made of plaster). So one look serves every size, and one growing
    // changes nothing in the tables.
    bool skin_sized = false;
    // An eye: an index into FrameInput::eye_looks (k_no_eye_look, or past
    // them: not an eye; an eye is not skin, whatever skin_look says).
    u32 eye_look = k_no_eye_look;
    // Hair on cards: an index into FrameInput::hair_card_looks
    // (k_no_hair_card_look, or past them: not; skin and eyes come first).
    u32 hair_card_look = k_no_hair_card_look;
    // Glass (windows, bottles, visors, ice): seen through. What lies behind
    // shows through it tinted by base_color (white: clear) and bent by its
    // normals (refraction, 0 to 1: how far, a pane 0.05, a bottle 0.5), and
    // blurred by its roughness (frosted glass); the glass itself shows the
    // sun's and the lamps' highlights and its reflections, more at a
    // glancing angle. Drawn after everything solid, from both sides; the
    // nearest glass in a pixel only (glass behind glass does not show).
    // It casts no shadow and is not in the voxel world (it blocks no bounce
    // light and the far field does not show it). Not terrain, skin, an eye,
    // hair or a cut-out, whatever else is set. RenderSettings::glass off:
    // drawn solid.
    bool glass = false;
    float refraction = 0.05f;
    // Copies differ in brightness (0 to 1; world::Grime::copy_tone): each instance's colour is
    // times 1 - copy_tone / 2 to 1 + copy_tone / 2 by its Instance::seed, under decals. Meshes
    // only (not the ground, skin, an eye, hair cards or glass; not the voxel world's colours).
    float copy_tone = 0.0f;
    // Large soft blotches (0 to 1; world::Grime::noise) noise_size metres across (0.25 to 64), in
    // the world's own place (or as Instance::blotches says), under decals; the same meshes. The
    // smoother the material the fainter (none under roughness 0.1: mirrors and polish stay clean).
    float grime_noise = 0.0f;
    float grime_noise_size = 3.0f;
    // Dirt splashed up from the ground (0 to 1; world::Grime::ground) grime_ground_height metres
    // (0.05 to 10), on what stands on it with Blotches::world, over the ground's heights as
    // set_foliage_heights holds them, within k_grime_ground_reach of the camera.
    float grime_ground = 0.0f;
    float grime_ground_height = 0.6f;
    // Where it glows (sRGB, over the mesh's uvs as the base colour's): `emissive` times this
    // map's colour; none: `emissive` all over.
    TextureId emissive_texture = k_no_texture;
    // It has a glow map, drawn or not yet (still cooking, streaming or failed): while
    // emissive_texture is none it gives off no light (`emissive` all over would be wrong).
    bool emissive_mapped = false;
    // The glow map's average colour (linear), and whether what glows lights what is round it (the
    // voxel world's light: "Glowing surfaces" in docs/architecture.md).
    Vec3 emissive_average{1.0f, 1.0f, 1.0f};
    bool glow_light = true;
    // The colour of the sun's light through a thin surface (`translucency`'s), in the base
    // colour's place when `through_tinted`: through_color times through_texture (sRGB, the
    // base colour's uvs; none: through_color alone). A leaf's light through it is yellower than
    // its face (glTF's KHR_materials_diffuse_transmission colour).
    bool through_tinted = false;
    Vec3 through_color{1.0f, 1.0f, 1.0f}; // linear
    TextureId through_texture = k_no_texture;
    // The ground reaches this many metres (0 to 0.5) up what stands on it, where grime_ground would show: its own
    // look as soil against its foot, specks of earth and a film above (ground_heights.slang's seam_cover): no hard
    // line where a mesh meets the ground. Where snow lies under an open sky, a drift banked against the foot
    // instead, higher the deeper the snow (to three times as high, at most 0.75 m).
    float grime_seam = 0.0f;
    // What years of weather leave on its outside walls (0 to 1 each; world::Grime::streaks, algae): dark runs of
    // rainwater, strongest under the wall's top; green algae at its damp foot. Only where the cover map
    // (RenderSettings::weather_cover) shows it stands outdoors: none under a roof, none without the map.
    float grime_streaks = 0.0f;
    float grime_algae = 0.0f;
    // How long it has stood empty (0 to 1; world::Grime::abandoned): grime indoors too, dust on what faces up under a
    // roof, stains and dirt on its inside walls, more of all of it. With no cover map everything counts as indoors.
    float grime_abandoned = 0.0f;
    // Glass's own wear (0 to 1 each; world::Grime::smudges, prints, dust, spots), with glass alone:
    // greasy smears, fingerprints, a dry dust film heaviest on faces turned up, dried water spots;
    // laid in the instance's own space (copies of one thing differ by Instance::seed). Each hazes
    // and lightens the glass's own reflections and lays a faint lit film over what shows through it.
    float glass_smudges = 0.0f;
    float glass_prints = 0.0f;
    float glass_dust = 0.0f;
    float glass_spots = 0.0f;
    // How it turns with the year (FrameInput::season): what is green in it, by the colour itself
    // (bark and flowers stay). Automatic: two-sided leaves (with `canopy`, each copy a colour of its
    // own by Instance::seed) and what else is two-sided, thin and cut out, or grown by the GPU
    // (FoliageKind), as grass. Not the ground, skin, an eye, hair cards or glass.
    SeasonTurn season = SeasonTurn::automatic;
};

// How a material's green turns with the year, automatic worked out: near (a pixel's), in the far field and
// in the light it gives back alike. (world::turns_as says the same of a scene's material, and knows names.)
inline SeasonTurn turns_as(const Material& m) {
    if (m.glass || m.terrain) return SeasonTurn::evergreen;
    if (m.season != SeasonTurn::automatic) return m.season;
    const auto some = [](float v) { return v > 0.0f && v < std::numeric_limits<float>::infinity(); };
    if (m.two_sided && some(m.canopy)) return SeasonTurn::leaves;
    return m.two_sided && some(m.alpha_cutoff) && some(m.translucency) ? SeasonTurn::grass : SeasonTurn::evergreen;
}

// One of the ground's layers (FrameInput::terrain_layers), for materials
// with `terrain`. Layers stack in order like paint: the first covers
// everywhere, each later one covers where both its slope and its height
// bands hold (soft over slope_blend degrees and height_blend metres at
// their edges). Textures as Material's (base colour sRGB, normal map,
// roughness and metallic: roughness multiplies roughness, metallic is not
// used), mapped from above by world x and z, every `tiling` metres, and
// from the sides too where the ground is steep (triplanar), so cliffs do
// not stretch. A slow variation in brightness over tens of metres and
// `far_tiling` (the images mapped larger far off) hide the textures' repeats.
inline constexpr u32 k_max_terrain_layers = 8;
// Painted layers (Renderer::set_terrain_paint): bytes a ground sample, the
// weights (0 to 255) of layers 1 to 7, the last spare.
inline constexpr u32 k_terrain_paint_channels = 8;
struct TerrainLayer {
    Vec3 base_color{0.23f, 0.2f, 0.15f}; // linear
    float roughness = 0.92f;
    TextureId base_color_texture = k_no_texture;
    TextureId normal_texture = k_no_texture;
    TextureId roughness_metal_texture = k_no_texture;
    // The roughness texture's second channel (metal's place: the ground is not metal) holds
    // ambient occlusion: the hollows between a scan's stones take less of the sky's light.
    bool occlusion_packed = false;
    // The layer's height image (its red; the relief's own), for where its patches meet: across an
    // edge the way that stands higher there wins (dark stones that stand up are not covered by
    // bright sand that lies low). Wanted at 1024 texels a side from the frame it is named, and
    // read only while `height_read` (so a caller can name it, wait until it is that sharp, and
    // only then have the edges change hands, once). Read between `height_low` and `height_high`
    // (the image's darkest and brightest worth the name). None, or not read: by the colour
    // image's brightness.
    TextureId height_texture = k_no_texture;
    bool height_read = false;
    float height_low = 0.0f;
    float height_high = 1.0f;
    float tiling = 4.0f;    // metres (0.05 to 1000)
    // Where a repeat of the images gets small on screen (from some 64 pixels across at 1080p,
    // sooner on ground seen at a grazing angle), they are mapped this many times larger and
    // turned, and that many times again where those repeats are that small: the images' grid
    // does not show over far ground. One size fades into the next, so most pixels take one
    // sample a texture as before. 1 (or under 1.5): off; else 2 to 16.
    float far_tiling = 5.0f;
    // Near by, from above, the images lie in patches (world::terrain_patch: turned and moved, one
    // of sixteen ways, from one to the next), against rows of the same stones. Only with far tiling on.
    bool patches = true;
    // No larger size nearer than this many metres (0: wherever the rule says): for a layer whose
    // relief stands near the camera at the layer's own tiling, so its stones keep their own picture.
    float far_from = 0.0f;
    float mud = 0.0f;       // 0 to 1: how dark and slick it turns where the ground is soaked
    bool mud_painted = false; // that only where the layer is painted, not where its bands lay it
    float min_slope = 0.0f; // degrees from level (0 to 90)
    float max_slope = 90.0f;
    float slope_blend = 5.0f;   // degrees
    float min_height = -1.0e4f; // metres above y = 0
    float max_height = 1.0e4f;
    float height_blend = 10.0f; // metres
};

// Where an instance's blotches of grime lie: in the `world` (a row of pieces runs on with no seam);
// in its `own` space, moved by its seed (what can move, a physics body or a swinging sign: they
// ride with it); or on `none` of it (what bends out of shape, a character or cloth: they would
// slide over it in either). `paved`: in the world, for what stands on something laid over the ground (a
// road): the ground under that does not creep up it (Material::grime_seam).
enum class Blotches : u8 { world, own, none, paved };

struct Instance {
    DVec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    MeshId mesh = 0;
    // Into FrameInput::materials; out of range draws the default Material.
    u32 material = 0;
    // Drawn as a mesh at every distance: the far field never stands in for
    // it, however small (terrain tiles: each is small, together they are
    // the ground and the skyline). It is still in the voxel world.
    bool always_mesh = false;
    // The ground (terrain tiles): in the voxel world, what stands or lies on
    // it wins a voxel they share (a road's thin slab over the ground under
    // it: the road's colour, not a mix that changes from voxel to voxel with
    // how many of the ground's triangles each one holds).
    bool ground = false;
    // Laid on the ground (a road's mesh, a few centimetres over it): in the eye's and mirrors'
    // views its depth at each pixel is that of itself a few pixels higher (so by more metres
    // the further off), and the ground's coarser far triangles do not show through it. Where it
    // is drawn does not move, and shadows take its own depth. What stands on it loses as many
    // pixels of its foot to it.
    bool laid = false;
    // Moves often (a swinging lantern): kept out of the voxel world (as
    // skinned meshes are), so moving it each frame costs the voxels
    // nothing, and so drawn as a mesh at every distance (the far field
    // never stands in for it). It bounces no light.
    bool moves = false;
    // What tells this copy apart from others of its look (Material::copy_tone): any number, the
    // same frame after frame for the same thing (an entity's id, a scattered item's place), so its
    // tone never changes as it moves or as cells stream. 0: none, drawn at the middle tone (as
    // without grime).
    u32 seed = 0;
    // Where its grime's blotches (Material::grime_noise) lie.
    Blotches blotches = Blotches::world;
};

// A placement of an assembly's part (Renderer::set_assembly; geometry/assembly.h): the part's
// mesh, and its transform in the plant's space (scale, then rotation, then position).
struct AssemblyPart {
    MeshId mesh = k_no_mesh;
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

// Small foliage the GPU grows round the camera each frame (PCG piece 3):
// grass clumps, twigs, pebbles, small plants, as instances of a mesh it
// writes itself (they are culled, drawn, shaded and sway like any other).
// Each kind stands on its own grid `spacing` metres apart about the camera,
// a point taken by chance (`density`, thinned in clumps), jittered, kept
// within its height and slope (degrees) on the ground given by
// set_foliage_ground, thinned out (and the rest grown to cover) over the
// last third of `reach`, bent flat where stomps pressed it and left out
// where they tore it out (set_foliage_crush), and, with a `mask` bit, only
// where that bit of the ground's mask is set (set_foliage_mask: areas,
// outlines, erased dabs, water kept out). Grown for the main view's
// frustum only: a mirror or a shadow sees just what that view grew.
inline constexpr u32 k_no_foliage_mask = 0xFFFFFFFFu;
struct FoliageKind {
    MeshId mesh = 0;
    u32 material = 0; // into FrameInput::materials
    float spacing = 0.5f;
    float density = 1.0f;
    float jitter = 0.9f;
    float scale_min = 0.8f;
    float scale_max = 1.2f;
    float height_min = -10000.0f;
    float height_max = 10000.0f;
    float slope_min = 0.0f;
    float slope_max = 40.0f;
    float align = 0.0f; // 0 upright, 1 along the ground
    float sink = 0.0f;  // metres into the ground
    float clump_size = 8.0f; // metres across a clump of the noise that thins it
    float clumping = 0.0f;   // 0 even, 1 only in clumps
    float reach = 40.0f;     // metres from the camera it grows to (at most k_max_foliage_reach)
    u32 seed = 1;
    // Its bit (0 to 15) of the mask's texels (set_foliage_mask): grows only where it is set, and
    // nowhere on a tile with no mask. k_no_foliage_mask: everywhere.
    u32 mask = k_no_foliage_mask;
    // Past where it grows the ground takes its colour (RenderSettings::far_grass) by how much its
    // leaf hides; a masked kind fades out over 48 m past its reach (where the masks sent end), but
    // for a kind whose mask keeps it out of water alone (no area, outline or erased dabs), which
    // stands on to the horizon.
    bool far_without_mask = false;
    // A plant grown in parts is a kind a part, in the same places. One of them alone counts in the
    // shade blades throw on the ground (`counts`), or the plant would shade over and over; the far
    // ground takes each part's colour by its share of the plant's surface (`share`, all of a plant's
    // adding to 1), lit as blades where any part is (`among_blades`).
    bool counts = true;
    float share = 1.0f;
    bool among_blades = false;
    bool operator==(const FoliageKind&) const = default;
};
inline constexpr u32 k_max_foliage_kinds = 16;
inline constexpr float k_max_foliage_reach = 256.0f;
inline constexpr float k_min_foliage_spacing = 0.1f;
// The crush grid's texels a ground tile's side (set_foliage_crush).
inline constexpr u32 k_foliage_crush_side = 256;
// A crush texel: the tick it stands up again at in the low 16 bits (0: standing), bit 16: torn out.
inline constexpr u32 k_foliage_gone_bit = 1u << 16;
inline constexpr u32 k_foliage_crush_ticks = 65535;     // ticks run 1 to this and wrap
inline constexpr u32 k_foliage_stand_ticks = 360;       // from flat to standing
// The mask grid's texels a ground tile's side (set_foliage_mask): a u16 each, a bit a masked kind.
inline constexpr u32 k_foliage_mask_side = 128;

// The mask a decal stamps (shapes for now; image stamps arrive with textures).
enum class DecalShape : u32 {
    disc,      // round, soft-edged
    rectangle, // the whole box face
    ring,
    splat,     // an irregular blot (seeded): mud, blood, scorch
    cracks,    // cracked ground (seeded): impacts, giant footfalls
    // Wet (water plan W5f: what went in the water): every surface inside
    // the box, whichever way it faces, darkened where it is porous and
    // made glossier, as rain wets things (its colour, metal and emissive
    // left out); `softness` fades its top edge (the waterline), as a
    // fraction of the box's height. `opacity`: how wet (1 soaked).
    wet,
    // A picture (a scanned crack, a pothole, an oil stain, a tyre mark): the stamp's face shows
    // `color_map` (times base_color; u along the box's x, v along its z), cut out by its alpha
    // and faded over `softness` at the box's edges; `normal_map` bends the surface's normal, `roughness_map` (its red, as a
    // material's cooked roughness-metal image holds it) sets the roughness. With
    // `depth` and a `height_map` it is sunk by parallax as a hole is, by the map: `depth` metres
    // down where the map is black, level with the surface where it is `height_surface` or
    // brighter. Any map may be missing (no colour map: base_color alone).
    image,
    // Dented (metal): the surface looks pushed in, `depth` deep at the middle, its own colour and
    // finish kept (the decal's are left out).
    dent,
    web, // glass cracked round where it was struck (seeded): spokes and broken rings
    fracture, // stone, brick, plaster cracked by a blow (seeded): cracks wandering out from it, forking and thinning
};

// A box that stamps a material onto whatever surfaces lie inside it, seen
// from its local +Y (it projects downwards, along -Y; a wet one wets all
// of what is inside). Later decals in the list draw over earlier ones.
struct Decal {
    DVec3 position{};
    Quat rotation{};
    Vec3 size{1.0f, 1.0f, 1.0f}; // the box, metres: x and z the stamp, y its depth
    Vec3 base_color{0.1f, 0.1f, 0.1f};
    float opacity = 1.0f;
    float roughness = 0.8f;
    float metallic = 0.0f;
    Vec3 emissive{};
    u32 glow_from = 0; // the caller's own (the editor: 1 more than the material whose glow it follows); not read here
    DecalShape shape = DecalShape::disc;
    float softness = 0.1f; // edge fade, as a fraction of the stamp
    u32 seed = 0;          // varies splat and cracks
    // A wet decal's: a wet patch on what faces its +Y (a footprint, what dripped there), as uneven in
    // outline as a splat (seeded), fading over `softness` from its rim; not all of the box.
    bool patch = false;
    // A patch shaped as a foot's sole, its toes toward +Z: 1 a left foot's, -1 a right one's (toward +Z, left is
    // toward +X); 0: uneven, as above.
    i8 foot = 0;
    // A hole this many metres deep seen in it (0: flat): disc, rectangle and splat stamps look
    // sunk into the surface (a pothole, a crater; a dent, always) by parallax, their walls and floor shaded
    // with the bent normal and darker deeper; the surface itself stays where it is (its
    // outline, shadows and what stands on it do not change). The walls slope over `softness`
    // of the stamp (small: a pothole's steep sides; large: a crater's bowl). Up to
    // k_max_decal_depth. The hole is only seen, so the box need not be as tall as it is deep:
    // keep it just tall enough to cover the surface (a taller one stamps the hole onto anything
    // facing up inside it).
    float depth = 0.0f;
    // DecalShape::image's pictures (k_no_texture: none; the colour map sRGB, the rest linear).
    TextureId color_map = k_no_texture;
    TextureId normal_map = k_no_texture;
    TextureId roughness_map = k_no_texture;
    TextureId height_map = k_no_texture;
    float height_surface = 0.5f; // the height map's value level with the surface (0 to 1)
    // Metres from the camera it is drawn to (0: any distance): it fades out over the last
    // quarter before that, so it never pops in or out, and past it costs nothing.
    float reach = 0.0f;
    // A print pressed into the surface (an image decal with a height map: a footprint in snow,
    // mud or sand): sunk by its height map as above, but the surface keeps its own look, its
    // colour only multiplied by base_color (and darker deeper, as a hole's floor) and its
    // roughness by `roughness`, its metal and glow as they are. It takes terrain surfaces alone
    // (not a road's mesh, a rock, or a foot standing in it), and where presses overlap only the
    // deepest tints. One whose height map is none or gone shows nothing. Its depth is kept to the
    // millimetre (up to k_max_press_depth), a hole's to the centimetre.
    bool press = false;
};
inline constexpr float k_max_decal_depth = 100.0f;
inline constexpr float k_max_press_depth = 65.0f; // metres
// How much of a decal shows at `distance` metres from the camera with that `reach` (1 to 0).
inline float decal_fade(float reach, float distance) {
    if (!(reach > 0.0f)) return 1.0f;
    const float t = (reach - distance) / (0.25f * reach);
    return t <= 0.0f ? 0.0f : (t >= 1.0f ? 1.0f : t * t * (3.0f - 2.0f * t));
}

struct Lighting {
    Vec3 sun_direction{0.0f, 1.0f, 0.0f}; // unit, towards the sun
    Vec3 sun_light{3.0f, 3.0f, 3.0f};     // colour times intensity
    Vec3 sky_light{0.2f, 0.3f, 0.5f};     // ambient from above, times intensity
    Vec3 ground_light{0.1f, 0.1f, 0.1f};  // ambient from below, times intensity
    Vec3 background{0.33f, 0.52f, 0.85f}; // linear, where nothing is drawn
    float exposure = 1.0f;
    // Stops auto exposure aims lower by (-4 to 4; a dull day under thick cloud,
    // under 0 lighter, over snow: world/weather.h's WeatherLight::gloom), within its limits as
    // exposure_compensation is; nothing with auto exposure off.
    float gloom = 0.0f;
    // Lightning's light on the land at this moment (ambient from above, as
    // sky_light is measured, a cool white): on surfaces and in the fog for
    // this frame only. Never in the voxel world's light (which would keep it
    // for seconds) nor in what night vision goes by; never more than shows a
    // mid-grey surface a little under mid-grey at the frame's exposure (so a
    // night's flash lights the land without whiting the screen out).
    float flash = 0.0f;
    // The share of sky_light that is the northern lights' (0 to 1): left out of the night
    // sky's own glow (they are drawn in it), and night vision takes less colour by it.
    float aurora = 0.0f;
};

// A thunderstorm in the sky (world/weather.h StormCell): a tower of cloud
// standing on its foot's middle `center` (x and z) from `base` to `top`
// (metres above y = 0), `radius` its core, its anvil reaching `anvil` from
// the middle (carried downwind by Sky::wind), rain falling under it and
// lightning (`flash`, 0 to 1) lighting it from inside. Drawn out to the
// horizon, over the cloud layer's own clouds where it stands in front.
struct StormCloud {
    DVec3 center{};
    float radius = 3000.0f;
    float base = 1200.0f;
    float top = 11000.0f;
    float anvil = 9000.0f;
    float strength = 1.0f; // 0 to 1: how dense, how hard it rains
    float flash = 0.0f;
    Vec3 flash_at{}; // metres from center (x, height above y = 0, z): where the lightning is
};
inline constexpr u32 k_max_storms = 12;

// The most weather zones a frame draws (the nearest are the ones to give it).
inline constexpr u32 k_max_sky_zones = 8;
// The part of a sky that may differ from place to place.
struct SkyPlace {
    float cloud_cover = 0.0f;
    float cloud_density = 0.5f;
    float fog_density = 0.0f; // as Sky's
    float fog_falloff = 0.01f;
    float wetness = 0.0f;
    float snow_cover = 0.0f;
    float ice = 0.0f;
    float dust = 0.0f; // as Sky's
    // A zone's alone: the part of its fog that is falling snow and rain (optical depth a metre), and
    // the rest (fog, haze, snow off the ground) as a fog of its own. What falls, further off than
    // the first 150 m, is then drawn as curtains under its clouds, and only the rest as fog. Both 0:
    // all of it is fog.
    float falling_snow = 0.0f;
    float falling_rain = 0.0f;
    float rest_density = 0.0f;
    float rest_falloff = 0.01f;
};
// A place with a weather of its own (world::WeatherZone): a circle on the ground,
// whatever the height, coming in over `edge` metres in from its rim.
struct SkyZone {
    double x = 0.0; // world metres: its middle
    double z = 0.0;
    float radius = 600.0f;
    float edge = 200.0f;
    float strength = 1.0f; // 0 to 1
    SkyPlace here;
    // 0 to 1: how much its fog, seen from outside, is a bank: billowed, its rim uneven, and lit by
    // the sun and the sky as the cloud it is (0: level, a true circle, in the colour of the scene's fog).
    float bank = 0.0f;
    // 0 to 1: its clouds' own (below 0: as `strength`). A deck closes in the last of its cover: one
    // coming up at the pace of thick fog was there in a blink.
    float cloud_strength = -1.0f;
};
// The sky over the scene: an atmosphere the sun shines through, a layer of
// clouds that shades the ground, and height fog (src/sky shaders). Off:
// Lighting::background, flat, and no fog. Lit views only.
struct Sky {
    bool on = false;
    Vec3 sun_top{3.0f, 3.0f, 3.0f}; // the sun above the air, colour times intensity (Lighting::sun_light is at the ground)
    // The land out to the horizon past the scene's own ground, seen where a
    // view ray meets the round earth (from high up over a small world):
    // its colour (linear albedo, 0 to 1; the scene's terrain colour makes
    // no step at the ground's edge). Lit as the scene's ground is, by
    // Lighting::sun_light under the clouds' shade and by the sky's light;
    // white under snow; seen through the air between.
    Vec3 ground_color{0.2f, 0.2f, 0.2f};
    float haze = 1.0f;              // 0 to 10: dust and moisture (paler sky)
    // Clouds: a layer from cloud_base to cloud_top, metres above y = 0, over
    // a round earth.
    float cloud_cover = 0.0f;    // 0 to 1
    float cloud_density = 0.5f;  // 0 to 1
    float high_clouds = 0.0f;    // 0 to 1: thin ice cloud at 9 km, long wisps (one flat layer behind the rest)
    float rainbow = 0.0f;        // 0 to 1: how plain the rainbow is where rain falls in the sun's light
    float aurora = 0.0f;         // 0 to 1: the northern lights' strength (seen by night, where the stars are)
    float aurora_share = 1.0f;   // 0 to 1: how bright they are against the stars as drawn (`stars` is raised under a moon; they pale in its sky)
    // Weather zones (zone_count 0: none, the sky is the same everywhere). With
    // them the values below and above are the camera's place's; `outside` is
    // every other place's, with the zones over it in their order (the later
    // over the earlier): the clouds, their shadows, the fog and the ground by
    // where they are, so a zone is seen from outside and out of.
    u32 zone_count = 0;
    SkyPlace outside;
    std::array<SkyZone, k_max_sky_zones> zones{};
    float cloud_base = 1500.0f;
    float cloud_top = 3000.0f;
    float cloud_tile = 32000.0f; // metres the clouds' pattern repeats (their size: about a tenth)
    DVec3 cloud_offset{};        // metres the wind has carried the clouds (x and z)
    // Height fog: per metre at y = 0, thinning by exp(-falloff * height).
    float fog_density = 0.0f;
    float fog_falloff = 1.0f / 200.0f;
    // Dust in it: the share of the fog that is (0 to 1), its colour (one for every zone), and how much of it
    // the wind drives over the ground in streaks (0 to 1).
    float dust = 0.0f;
    Vec3 dust_color{0.72f, 0.5f, 0.29f};
    float dust_blown = 0.0f;
    // What falls (0 to 1 each), blown by the wind (metres a second), and
    // the ground under it: wet (darker, glossier, puddles on the flat) and
    // snow on what faces up, except where something above shelters it.
    float rain = 0.0f;
    float snow = 0.0f;
    Vec3 wind{};
    float wetness = 0.0f;
    float snow_cover = 0.0f;
    float blown = 0.0f; // 0 to 1: dry snow lifted off the ground by a gale (drifting streaks over it)
    float ice = 0.0f;   // 0 to 1: still water frozen over (out from the shallows first)
    float sea_ice = 0.0f;   // 0 to 1: how much of the seas is ice (scattered floes to closed; thicker on their shores)
    float sea_smoke = 0.0f; // 0 to 1: the fog that stands off open water in a hard frost
    // What the weather has done to what stands in the open (world::Ground's, 0 to 1 each): rinsed
    // by rain, spotted by its drops drying, frosted. Grime follows them (glass's wear first), one
    // value for the whole view (gpu::ResolveExtras::grime_weather).
    float rinsed = 0.0f;
    float spotted = 0.0f;
    float frost = 0.0f;
    double time = 0.0; // seconds: what falls moves with it
    float fog_floor = 0.0f;  // metres above 0 the fog and snow in the air are measured up from (Weather::ground_level)
    DVec3 billow_offset{};   // metres the wind has carried the clouds' billows (x and z; as cloud_offset, never rescaled
                             // when the clouds' size changes, so the billows neither jump nor race as a weather blends)
    // The night sky (world/clock.h): stars fixed to the sky's own frame,
    // `celestial`'s rows taking a world direction into it, so they turn
    // as the hours pass; `stars` their brightness (0: none; seen where the
    // sky is darker than they are, and through no cloud). `moon`: the disc
    // drawn at sun_direction is the moon, lit from `moon_sun` (towards the
    // sun) by its phase, with a faint earthshine on its dark side;
    // `moon_lit` the share of it lit, which Lighting's light (the moon's)
    // already carries, so its lit face is as bright at any phase.
    float stars = 0.0f;
    std::array<Vec3, 3> celestial{Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}};
    bool moon = false;
    float moon_lit = 1.0f;
    Vec3 moon_sun{0.0f, -1.0f, 0.0f};
    // The moon before the sun (not with `moon`): how far, 0 clear of it to 1 all of it (negative: from its
    // other side); the share of the sun's light that Lighting::sun_light still carries, so what is
    // left of the disc is as bright as ever; and how far day is gone (0 to 1), when the corona shows and
    // a dusk lies all round the horizon.
    float eclipse = 0.0f;
    float eclipse_light = 1.0f;
    float eclipse_dark = 0.0f;
    // Thunderstorms (the first storm_count; RenderSettings::clouds draws them).
    std::array<StormCloud, k_max_storms> storms{};
    u32 storm_count = 0;
    // A lightning bolt come down to the ground (RenderSettings::lightning): a jagged
    // channel with side branches from `bolt_top` (where it leaves the cloud) to
    // `bolt_foot`, as bright as `bolt_light` (0: none; 1: a stroke at its
    // brightest), its shape by `bolt_seed` (the same while the strike lasts).
    // Hidden by what stands before it and by cloud, dimmed by the fog. The
    // land's flash is the caller's (Lighting::flash).
    DVec3 bolt_top{};
    DVec3 bolt_foot{};
    float bolt_light = 0.0f;
    u32 bolt_seed = 0;
};

// A soft ball of dust in the air (a collapse's cloud): densest at its
// centre, thinning to nothing at `radius`, over whatever is behind it, lit
// by the sun and the sky.
struct DustPuff {
    DVec3 center{};
    float radius = 1.0f;
    float density = 0.1f;  // light taken out per metre at the centre
    Vec3 color{0.5f, 0.5f, 0.5f}; // how much light its dust gives back (0 to 1)
};
// Puffs one frame draws at most (the first of FrameInput::dust).
inline constexpr u32 k_max_dust_puffs = 32;

// A flat rectangle that reflects like a mirror (planar reflections): a
// mirror's glass, a polished floor. It reflects on the side
// cross(across, up) points to. The renderer draws the world a second time as
// the reflector shows it (lit view, GPU culling) and its smooth surfaces
// (roughness under 0.2: sharp up to 0.1) lying in the rectangle show that
// image, which the screen's and the voxels' reflections cannot give: what is
// behind the camera or off screen, at the frame's own sharpness. One
// reflector a frame: the one facing the camera, in view and within
// RenderSettings::planar_reflection_distance that covers most of the screen.
// The surface itself is whatever mesh lies there; this says only where the
// mirror is. In the mirrored view: meshes with their materials, the sun and
// its shadows, lamps and theirs, global illumination, the sky and fog; not
// hair strands, particles, water, decals, the ground's layers, the far
// field's voxels, clouds, or a second mirror. Seas (FrameInput::seas) are
// reflectors of themselves (water's: see `water`).
struct Reflector {
    DVec3 center{};
    Vec3 across{0.5f, 0.0f, 0.0f}; // from its middle to the middle of its right edge
    Vec3 up{0.0f, 0.5f, 0.0f};     // and to the middle of its top edge (taken at right angles to `across`)
    // Water's surface (a lake's or a sea's level, facing up; the rectangle
    // may be larger than the water): the water pass shows the image in its
    // waves, where the mirrored view drew something (the sky stays the
    // water's own), on the plane. It counts for no more of the screen than
    // the water pass drew of such water a frame or two before, and gets no
    // view while none shows. Its own settings:
    // RenderSettings::planar_water, _scale, _distance.
    bool water = false;
    // A glass pane's own face (a window: the editor gives every large flat
    // pane of glass one a side, world::Mirror::glass): it gets a view only
    // with RenderSettings::glass_reflections, and the panes that lie in one
    // plane count as one reflector (join_glass, mirror.h), so a shop front's
    // or a tower face's windows all show the image.
    bool glass = false;
};

// A part of a character's body for the light round it (characters plan C2):
// a capsule (the segment a to b, `radius` round it) that shuts the sky's and
// the bounced light out of what is near it, and gives some back as its own
// colour (`albedo`, 0 to 1: light bounced off it). Worked out per pixel from
// the capsules themselves, so it follows the pose with no lag.
struct Occluder {
    DVec3 a{};
    DVec3 b{};
    float radius = 0.1f; // metres (at most 1000)
    Vec3 albedo{0.5f, 0.5f, 0.5f};
};
// Occluders one frame uses at most (of those in view, the ones that look
// nearest: distance over size), and how far from the camera they count: a
// person's limb (k_occluder_limb thick or less) this far, a thicker one as
// much farther as it is thicker.
inline constexpr u32 k_max_occluders = 1024;
inline constexpr float k_occluder_distance = 150.0f;
inline constexpr float k_occluder_limb = 0.25f;
// Occluders this thick or more (a giant's limbs) stop falling rain and snow, as roofs do
// (RenderSettings::weather_cover): the thickest k_cover_bodies of those over the square
// round the camera that the weather's cover is known in. (What lies on surfaces, wet and
// snow, goes by roofs alone: the ground does not dry as she walks over it.)
inline constexpr float k_cover_body_radius = 1.0f;
// Occluders this thick or more (a giant's limbs) push the clouds aside where they
// reach into the cloud layer, leaving a wake that closes again over a minute or
// two (src/sky shaders' cloud stir map): the thickest k_cloud_bodies of them.
inline constexpr float k_cloud_body_radius = 5.0f;
inline constexpr u32 k_cloud_bodies = 32;
inline constexpr u32 k_cover_bodies = 64;

// Particles (effects plan FX1): born in bursts, each moving by a closed
// form from where and how it was born (no simulation state: the same age
// is always the same place, so nothing flickers without history), drawn
// as soft quads. A style is how one looks and moves over its life.
enum class ParticleShape : u32 {
    puff,   // a soft round blot (smoke, dust, spray)
    streak, // stretched along its motion (sparks, rain splashes, chips)
    wisp,   // a puff torn to shreds, each its own way (a veil of spray)
    flame,  // a licking tongue, tall along its motion, never shown so bright that it turns white
    fireball, // a thick billow of burning gas: glowing out of its folds, darker as it cools until it is smoke
};

// What a particle does where it meets the world (FrameInput::particle_world): goes through
// (none), bounces off (`bounce`: the share of its speed into the surface it keeps, out of it;
// `friction`: the share along the surface it loses; at most `bounces` times, then it rests where
// it last met it), stays where it hit (stick: leaves, chips at rest) or is gone (die: rain, embers).
enum class ParticleCollide : u32 { none, bounce, stick, die };

struct ParticleStyle {
    float life_min = 1.0f; // seconds, each particle between (at most k_max_particle_life)
    float life_max = 2.0f;
    float size_start = 0.2f; // metres across, at birth and at the end (linear between)
    float size_end = 0.6f;
    Vec3 color_start{0.5f, 0.5f, 0.5f}; // what it gives back of the light (0 to 1)
    Vec3 color_end{0.5f, 0.5f, 0.5f};
    float opacity_start = 1.0f; // 0 to 1: eased in over the first tenth of its life, then to the end's
    float opacity_end = 0.0f;
    Vec3 emissive{};         // light of its own (sparks, fire, embers), fading with its opacity
    float emissive_end = 1.0f; // the share of `emissive` left at the end
    float gravity = 1.0f;    // how much of the world's gravity pulls it (0: none)
    float buoyancy = 0.0f;   // metres a second squared up (smoke, fire)
    float drag = 0.0f;       // 1/s: how fast it takes the air's speed (0: none, ballistic)
    float wind = 1.0f;       // how much of the wind the air it takes the speed of moves with (with drag)
    float wobble = 0.0f;     // metres it wanders off its path (seeded, slow: smoke curling)
    ParticleShape shape = ParticleShape::puff;
    bool lit = true;         // lit by the sun, sky and lamps (false: emissive only)
    float soft = 0.3f;       // metres over which it fades into what it meets (no hard edge)
    ParticleCollide collide = ParticleCollide::none; // with FrameInput::particle_world
    float bounce = 0.4f;     // 0 to 1: the share of its speed into a surface it keeps, coming off it
    float friction = 0.3f;   // 0 to 1: the share of its speed along a surface it loses as it bounces
    u32 bounces = 2;         // 1 to k_max_particle_bounces: then it rests where it met the world last
};

// The world particles meet (ParticleCollide): the first thing along a straight segment.
struct ParticleHit {
    double fraction = 1.0; // along the segment, 0 to 1
    DVec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f}; // out of what was hit
};
class ParticleWorld {
public:
    virtual ~ParticleWorld() = default;
    // The first thing met going from `from` to `to`, if any. Called at birth only (the CPU traces
    // each colliding particle's path once, k_particle_world_segments segments a leg at most).
    virtual bool cast(const DVec3& from, const DVec3& to, ParticleHit& hit) const = 0;
};

// The land's height (FrameInput::ground), for the light and the haze under it: a tunnel's cones that
// leave the voxel world find no sky there, and the haze in it is not the open air's.
class GroundHeights {
public:
    virtual ~GroundHeights() = default;
    enum class At : u8 {
        none, // no land there (past its edge)
        land,
        hole, // a hole cut in the land (a cave's mouth)
    };
    // The land at (x, z), and its height (land only). Asked during render() on the calling thread.
    virtual At height(double x, double z, double& height) const = 0;
    // Another each time any height changes (heights are kept until it does).
    virtual u64 version() const = 0;
};

// Particles born together: `count` from around `position` (within
// `spread` metres), going `direction` (within `cone_degrees` of it; 180:
// any way) at speed_min to speed_max metres a second, plus `velocity` (what
// they came off). Those that fall to `ground` (a height) stop there
// (a style that dies where it meets the world: are gone). The
// same seed gives the same particles.
struct ParticleBurst {
    u32 style = 0; // into FrameInput::particle_styles
    u32 count = 1;
    DVec3 position{};
    float spread = 0.0f;
    Vec3 direction{0.0f, 1.0f, 0.0f};
    float cone_degrees = 30.0f;
    float speed_min = 1.0f;
    float speed_max = 2.0f;
    Vec3 velocity{};
    float size_scale = 1.0f;
    double ground = -1.0e30;
    u32 seed = 0;
};

inline constexpr u32 k_max_particle_styles = 256;
inline constexpr u32 k_max_particles = 1u << 18;      // alive at once (the oldest make way)
// Born a frame (past it: left out). Births cost the CPU about 0.05
// microseconds each (measured on the build machine).
inline constexpr u32 k_max_particles_born = 1u << 14;
// Of those, born a frame with a `ground` (each costs a search for where it
// lands as well, about 0.3 microseconds; past it: left out). The two caps
// together hold births to about 2 ms of CPU at worst.
inline constexpr u32 k_max_particles_grounded = 1u << 12;
// Of those, born a frame that meet the world (a style with `collide`, a particle_world given):
// each path is traced in segments at birth (a cast each, about 0.4 microseconds against physics).
// Past k_max_particles_colliding they are left out; once a frame's casts reach
// k_max_particle_casts the rest are born as if they met nothing (`untraced`: an emitter's flat
// ground still stops them), so a big burst never holds the frame (about 1 ms at most, measured).
inline constexpr u32 k_max_particles_colliding = 1u << 11;
inline constexpr u32 k_max_particle_casts = 1u << 11;
inline constexpr u32 k_max_particle_bounces = 4;
inline constexpr u32 k_particle_world_segments = 8; // casts a leg of a path at most (and two a bounce)
inline constexpr float k_max_particle_life = 60.0f;   // seconds

// Hair (characters plan C6c): a groom (giant/geometry/groom.h) added with
// add_groom, drawn as strands wherever a frame's HairDraw puts it. The id
// is a slot (low 20 bits) and that slot's generation (high 12), as a
// TextureId is.
using GroomId = u32;
inline constexpr GroomId k_no_groom = ~0u;
inline constexpr u32 k_max_grooms = 4096;             // added at once
inline constexpr u32 k_max_groom_strands = 1u << 18;  // of one groom kept (its first: an even thinning)
inline constexpr u32 k_max_hair_draws = 256;          // grooms drawn a frame (the nearest)
inline constexpr u32 k_max_hair_strands = 1u << 18;   // strands drawn a frame (past it every groom is thinned alike)

// How hair looks. Its colour is what its pigment leaves of white light:
// `melanin` from none (white) to black, `redness` the share of it that is
// the red kind (0 brown to black, 1 ginger), times `tint` (dyed hair: no
// melanin and the dye's colour).
struct HairLook {
    float melanin = 0.5f;   // 0..1
    float redness = 0.2f;   // 0..1
    Vec3 tint{1.0f, 1.0f, 1.0f};
    float roughness = 0.3f; // 0.05..1: how wide its highlights spread along a strand
    float width = 0.00008f; // metres across a strand at its root (0.00001..0.01)
    float tip_width = 0.3f; // 0..1: its width at the tip, as a share of that
    float variation = 0.15f; // 0..1: how much strands differ in shade, by their seeds
};

// The colour of hair of this look (linear; what a thick lock of it gives
// back of white light).
Vec3 hair_color(const HairLook& look);

// A groom drawn this frame: where it hangs (a head joint's place, turn and
// uniform size) and its guides as simulated (sim::HairSim::points(): the
// groom's guide_count * 16 points in its own space; empty or of another
// size: at rest).
struct HairDraw {
    GroomId groom = k_no_groom;
    DVec3 position{};
    Quat rotation{};
    float scale = 1.0f;
    std::span<const Vec3> guides{};
    HairLook look{};
    // The most strands of it to draw (0: all it has). Fewer are drawn the
    // smaller it is on screen, each wider, so it covers the same.
    u32 strands = 0;
};

// A lamp: a point light, or a spot light shining down a cone (lit views,
// not the far field). Its light at distance d is colour x intensity / d^2
// (the same relative units as Lighting::sun_light, so intensity 3 at 1 m
// lights like the default sun), easing smoothly to nothing at `range`.
// A source the size of `source_radius` keeps close surfaces from flaring
// and widens its highlights. With a shadow_id it casts shadows (the
// nearest few in view; the id must stay the same from frame to frame, as
// the shadows are kept by it and drawn again only when the light or what
// is near it changes); without, it lights through walls, unless it has a
// room_id: then it lights the room it is in, unshadowed.
// point: all round; spot: a cone; rect: a glowing panel (a window, a TV, a
// softbox, a strip light) facing `direction`, lit by its whole face (its
// highlights are its shape, its light soft from a broad one), not a point.
enum class LightKind : u8 { point, spot, rect };
struct LocalLight {
    DVec3 position{};
    Vec3 color{1.0f, 1.0f, 1.0f}; // linear
    float intensity = 1.0f;
    float range = 10.0f;          // metres (0.01 to 1000)
    LightKind kind = LightKind::point;
    Vec3 direction{0.0f, -1.0f, 0.0f}; // spot: where it points (normalized here)
    float inner_angle = 0.4f;   // spot: full light inside this half angle, radians
    float outer_angle = 0.6f;   // spot: none outside this (at most 89 degrees)
    float source_radius = 0.05f; // metres (point and spot)
    // rect: its size, metres (0.01 to 100), and its width's way (made square
    // to `direction`; any other when along it). `intensity` is straight out
    // of its face, as a point light's (so it lights the same seen from far:
    // the face's brightness is intensity over its area); none behind it.
    float width = 1.0f;
    float height = 1.0f;
    Vec3 right{1.0f, 0.0f, 0.0f};
    u32 shadow_id = 0;          // nonzero: casts shadows (unique among the frame's lights)
    // Without a shadow_id, nonzero: its light is kept to the room it is in (its lit box, measured
    // now and then from depth views round it), not let through walls and floors; unshadowed
    // within. The same frame to frame, unique among the frame's lights (and their shadow ids).
    u32 room_id = 0;
    float shadow_near = 0.1f;   // metres: nothing nearer the light than this casts (its own lamp's shade)
    u32 mark = 0;               // the caller's own (not read here)
    // Its housing: an instance the light is well inside of (its mesh's box and sphere), itself no
    // larger than this (metres, its bounding sphere's radius), casts none of its shadows, whatever
    // its shape: a bulb's glass, a lantern's box. Walls round it, which it is not inside of, do.
    // Past half a metre only one about as large as this (within 3%): the thing carrying it, not a
    // room of one mesh round both. 0: all cast. (Skinned meshes always do.)
    float shadow_housing = 0.0f;
    // A glowing surface's (src/glow_lights.h, made by the renderer): it lights voxels alone, and
    // pixels take it from them as bounce light. (A lamp lights pixels itself.)
    bool glow = false;
};
// Lights one frame shades at most (the nearest of FrameInput::lights in
// view), and at most per cluster of the screen (the nearest again).
inline constexpr u32 k_max_lights = 4096;
inline constexpr u32 k_max_lights_per_cluster = 256;

struct View {
    DVec3 position{};
    Quat orientation{}; // looks down -Z, +Y up, before rotation
    float vertical_fov_degrees = 60.0f;
    float near_plane = 0.1f; // metres; there is no far plane (reverse-Z)
};

// A filter for a player who is colour-blind (lit views; a player's setting
// more than a world's): the shown colour's part that such eyes cannot tell
// apart is moved into the colours they can (daltonization: Fidaner, Lin
// and Ozguven's, on the shown colour after the tone mapper). Reds and
// greens that would look one colour to a protanope or a deuteranope come
// apart in brightness and blue; a tritanope's blues and yellows in red and
// green. Greys stay as they are. One matrix a pixel in the image's last
// pass: no pass, no pipeline made. The numbers are post.slang's.
enum class ColourFilter : u32 { none, protanopia, deuteranopia, tritanopia };
inline constexpr u32 k_colour_filter_count = 4;
inline constexpr const char* k_colour_filter_names[k_colour_filter_count] = {"none", "protanopia", "deuteranopia", "tritanopia"};

// How the exposed light is brought into the screen's 0 to 1 (lit views).
// Any of them can be changed while the game runs: the shaders pick the
// curve by a number in the frame's constants, so no pipeline is made.
// The numbers are tone_map.slang's k_tone_*.
enum class ToneMapper : u32 {
    pbr_neutral,        // Khronos PBR Neutral: base colours kept true until the highlights roll off
    agx,                // AgX (Blender's default): bright colours go gently over to white
    agx_punchy,         // AgX with Blender's "punchy" look: more contrast and colour
    agx_golden,         // AgX with Blender's "golden" look: warm and soft
    aces,               // ACES (Stephen Hill's fit, as Godot and Unity have it): film-like, warm soft highlights
    aces_fast,          // ACES, Narkowicz's quick fit: the curve most games used; more contrast and colour
    filmic,             // John Hable's filmic curve (Uncharted 2): a soft toe and shoulder
    gran_turismo,       // Uchimura's (Gran Turismo): a long true-contrast middle, a soft shoulder
    lottes,             // Timothy Lottes's (AMD): bright middle, a long shoulder up to tone_white
    reinhard,           // Reinhard, extended: tone_white comes out white; flat, true colours
    reinhard_luminance, // Reinhard on brightness alone: colours keep their hue and saturation
    unreal_classic,     // Unreal Engine 3's filmic curve: punchy, dark shadows
    linear,             // none: the exposed light clipped at 1
    exposure_bands,     // an exposure check, not a look: brightness in one-stop colour bands, cyan middle grey
};
inline constexpr const char* k_tone_mapper_names[] = {
    "pbr_neutral", "agx",     "agx_punchy",         "agx_golden",     "aces",   "aces_fast",     "filmic",
    "gran_turismo", "lottes", "reinhard", "reinhard_luminance", "unreal_classic", "linear", "exposure_bands"};
inline constexpr u32 k_tone_mapper_count = 14;
static_assert(sizeof(k_tone_mapper_names) / sizeof(k_tone_mapper_names[0]) == k_tone_mapper_count);

// What the image shows: the lit scene, or how the geometry is built.
enum class DebugView : u32 {
    lit,
    clusters,   // each cluster in its own colour
    lod_levels, // colour by level: 0 (original triangles) is red, then yellow, green, cyan...
    triangles,  // each triangle in its own colour
    voxels,     // the voxel copy of the scene (RenderSettings::voxel_world), with its light when gi is on
    lighting,   // the lit view in plain white: the light alone (sun, shadows, bounce and sky)
    far_woods,  // the lit view, the far field tinted by what it met: a far wood's crown red, its flat
                // top (not carved) blue, a side face (a wall of leaves) orange, its inside yellow,
                // any other voxel magenta
    diffuse_light,  // the lit view's diffuse light alone (sun, lamps, sky and bounce on the surface's colour)
    specular_light, // its mirrored light alone: highlights and reflections
    bounce_light,   // the bounce light that reached each surface, on plain white; none where it is not trusted
    shadow_search,  // how the sun's soft edge was found (shadow_soften): red the edge's width (full at
                    // 0.25 m, by its square root), green how much of a caster the search's texels held,
                    // blue the point's own level (an eighth a level)
    shadow_filter,  // how it was filtered: red the widest filter's level (an eighth a level; none where
                    // the point's own filter stood), green 1 where the wide filter settled it (all dark
                    // or all lit), blue the point's own filter's answer
};

struct RenderSettings {
    // How much simplification may show: a cluster is used once its error
    // covers at most this many pixels. Lower is sharper and slower.
    float lod_error_pixels = 1.0f;
    DebugView debug_view = DebugView::lit;
    // Clusters are picked on the GPU (off: on the CPU, which also gives
    // exact, same-frame stats; the GPU's arrive a frame or two later).
    bool gpu_culling = true;
    // GPU culling skips what is hidden behind nearer geometry.
    bool occlusion_culling = true;
    // Draw with mesh shaders where the GPU has them (off: the vertex
    // shader fallback, as on GPUs without them).
    bool mesh_shaders = true;
    // Smooths jagged geometry edges from the finished image (SMAA 1x): no
    // history, so the image stays as sharp moving as standing still.
    bool antialiasing = true;
    // Widens shiny highlights where the surface curves faster than a pixel
    // can show, so they do not sparkle or crawl.
    bool specular_antialiasing = true;
    // Keeps the voxel copy of the scene around the camera up to date (the
    // shared voxel world: far geometry and lighting build on it). Off, it
    // stays as it is.
    bool voxel_world = true;
    // CPU time per frame for building voxel bricks (at least one is built
    // when any wait); the rest wait for the next frame.
    float voxel_ms_per_frame = 1.0f;
    // The far field: past far_field_distance (metres) the voxel world
    // stands in for small instances (bounding radius at most
    // far_field_max_radius metres), which are not drawn as meshes at all.
    // Larger ones (terrain, mountains, big buildings) stay meshes; the
    // voxels show in front of them. Lit view only, and only with
    // voxel_world on (a frozen voxel world would show stale far geometry).
    bool voxel_far_field = true;
    float far_field_distance = 3000.0f;
    float far_field_max_radius = 50.0f;
    // The far field's shadows (with `shadows`): what is drawn past the
    // distance (the ground, big buildings) is shaded by the small things
    // the voxel world stands in for there, which are in no shadow page: a
    // march of their voxels towards the sun for each sunlit pixel that far.
    // How dark, 0 to 1: a voxel is larger than what it stands for, so not
    // full by default. 0: none (as before: far trees cast nothing).
    float far_field_shadows = 0.7f;
    // Mirrors (FrameInput::reflectors; lit view, GPU culling only): the
    // world drawn again as the frame's reflector shows it. The mirrored
    // image's size, of the frame's (0.25 to 1; drawn only where the reflector
    // is on screen, without multisampling), and how far from the camera a
    // reflector still gets one (metres; fading out over the last fifth).
    bool planar_reflections = true;
    float planar_reflection_scale = 1.0f;
    float planar_reflection_distance = 60.0f;
    // How far from the mirrored eye (as far behind the reflector as the
    // camera is in front) the mirrored view draws, metres: nothing hides
    // anything from its culling, so this bounds what a mirror costs
    // (0: no limit; past it the image shows the sky).
    float planar_reflection_far = 250.0f;
    // Water's surface as a mirror (Reflector::water; needs
    // planar_reflections): its image's size, of the frame's (0.25 to 1: the
    // waves blur it, so half by default, a quarter of a mirror's pixels),
    // and how far from the camera water still gets one.
    bool planar_water = true;
    float planar_water_scale = 0.5f;
    float planar_water_distance = 150.0f;
    // How far water's mirrored view draws (planar_reflection_far is a
    // mirror's): metres from the mirrored eye, 0: no limit. Past it (a
    // mirror's too) only what is big still is (32 m in radius or more by its
    // mesh's own bounds: the ground's tiles, never a tree; while 12 pixels
    // across in the image): a lake mirrors its far hills sharp, not as the
    // voxel cone's blocks. Within it a mirror with a far limit leaves out what
    // its image shows under 3 pixels across.
    float planar_water_far = 500.0f;
    // Whether water that has the mirrored view traces the voxels' reflection
    // as well, for what that view leaves out (small things past its reach,
    // what its image does not hold where waves turn the mirror direction
    // far). Off by default: the cone's blocky light lay over a choppy sea
    // near a wooded shore as murky green patches, and it was the costliest
    // part of the water's shading (0.5 to 1.9 ms of a 1920 x 1080 screen of
    // sea on an RTX 5090, PC water_cost6). Water without the view (rivers,
    // water past planar_water_distance) and what of it lies past
    // planar_water_far trace it as before.
    bool planar_water_cone = false;
    // How far from the mirrored eye water's image shows the GPU foliage
    // grown for the frame (grass, bushes; metres, 0 to 1000; 0: none): its
    // blades are many small triangles, and nothing hides them in the image.
    float planar_water_foliage = 60.0f;
    // Sun shadows (lit view, GPU culling only). Pages are drawn when shading
    // first asks for them and again when what casts onto them changes; at
    // most shadow_pages_per_frame a frame (at least one when any wait),
    // the rest keep their old content (or fall back to coarser pages).
    bool shadows = true;
    u32 shadow_pages_per_frame = 64;
    // Global illumination: light bouncing off the scene and the sky's light
    // shut out by it (lit views, with voxel_world on), from the lit voxel
    // world. Up to gi_bricks_per_frame voxel bricks are lit again a frame
    // (at least one): new and rebuilt bricks first, then the rest in turn,
    // so light follows the sun and changes within about bricks / budget
    // frames. Off: the flat sky and ground colours.
    bool gi = true;
    u32 gi_bricks_per_frame = 256;
    // The "gi" pass's GPU time a frame is held near this many milliseconds:
    // fewer bricks are lit a frame where each costs more (a forest's are
    // full of leaves, a town's are surface shells), never under 32 nor over
    // gi_bricks_per_frame, so light follows changes more slowly there. 0:
    // gi_bricks_per_frame always.
    float gi_ms_per_frame = 1.5f;
    // A voxel gathers its light with cones that sample coarser voxels as
    // they widen. On: each such sample is the eight voxels round the point,
    // weighted by distance, so the light changes smoothly from voxel to
    // voxel. Off: the nearest voxel alone, cheaper, and neighbouring voxels'
    // light can differ by a third (squares on shaded ground).
    bool gi_smooth_cones = true;
    // Voxel reflections take the eight voxels round each sample, weighted by
    // distance, so a wall mirrored in a rough road is a soft glow; and a
    // rough surface's cone stops where it is tens of metres wide (48 m at
    // roughness 0.5). Off: the nearest voxel alone to the windows' end, with
    // voxel-sized squares of light in rough reflections.
    bool smooth_reflections = true;
    // Reflections on glossy surfaces (lit views): a cone through the lit
    // voxel world along the mirror direction, as wide as the highlight
    // (needs gi), and, where what it meets is on screen, a sharp one from
    // this frame's shaded image (screen_space_reflections). Off: the sky
    // and ground colours, dimmed where global illumination finds them
    // hidden.
    bool reflections = true;
    bool screen_space_reflections = true;
    // Blurry reflections (with screen_space_reflections): a rougher
    // surface's screen reflection is taken from this frame's light blurred
    // as wide as its highlight where the ray lands (the light halved six
    // times, each frame: nothing from earlier frames), and screen
    // reflections reach rougher surfaces (whole to roughness 0.3, none from 0.4).
    // Off: every screen reflection mirror sharp.
    bool glossy_reflections = true;
    // Windows mirror the street (with planar_reflections): glass panes' own reflectors
    // (Reflector::glass) may take the frame's mirrored view, so a shop window shows a true, sharp
    // image by glass's own weight. Off (Medium and Low graphics): the voxel cone's soft copy.
    bool glass_reflections = true;
    // A small glass thing's far wall shows through its near one (a cup, a bottle, a vase: under 0.6 m
    // in radius): glass is drawn a second time, the farthest surface in each pixel kept, and where
    // that is another face of the same thing its tint and its mirror's share dim what shows through,
    // its bend all but undone (a hollow thing's two walls lean against each other). Off (Medium and Low
    // graphics): the nearest glass alone, a cup a single film.
    bool glass_back_walls = true;
    // Ambient occlusion (lit views): creases, corners and contact darken
    // the ambient light and reflections, from this frame's depth (GTAO at
    // half resolution, a spatial denoise, no history), out to
    // ambient_occlusion_radius metres (0.1 to 4); the ambient light also
    // comes from the open direction there (the bent normal).
    bool ambient_occlusion = true;
    float ambient_occlusion_radius = 1.0f;
    // Near light (lit views, with ambient_occlusion): light bounced between things nearer than
    // ambient_occlusion_radius, too close for the voxel world's bounce light (a red rug tinting a
    // wall's foot, the floor lighting a table's underside), from this frame's lit picture
    // (near_light.slang: a visibility bitmask over ambient occlusion's slices, half size, a
    // spatial denoise, no history), times near_light_strength (0 to 4).
    bool near_light = true;
    float near_light_strength = 1.0f;
    // Bounce light (gi) for what each pixel shows worked out in a pass of its own
    // (resolve.slang's cs_bounce), once for each 2 x 2 pixels, and taken up by the pixels about
    // each that show the same surface (within half a voxel, facing alike); a pixel none of whose
    // nearest match works its own out. The same light (it changes over metres), a quarter of the
    // lookups, and out of the shading pass. Off: shading works each pixel's out itself.
    bool half_size_bounce = true;
    // Contact shadows (lit views): the small shadows the sun's shadow maps
    // are too coarse for (a cup on a table, grass blades on the ground,
    // the crease under a rock), from this frame's depth marched towards
    // the sun for contact_shadow_length metres (0.05 to 2), never further
    // than 48 pixels.
    bool contact_shadows = true;
    float contact_shadow_length = 0.3f;
    // Sun shadows' soft edges by distance (contact hardening): an edge is
    // as wide as the sun looks from the ground (half a degree) times how
    // far what casts it is, so a post's shadow is sharp at its foot and
    // soft at its top's. 1: the real sun; 0.5, the default: half as wide
    // (under trees the real sun's edges smeared beside the sharp shadows of
    // low leaves); 0: hard edges everywhere (as
    // before, and the cheapest); up to 4: a hazier sun. No frame is blended
    // with another: the shadow clipmap's coarser levels are the wider
    // filters (shadow_pages.slang): 4 more taps a sunward pixel, 20 inside
    // a far caster's shadow, up to 52 in its edge.
    // (Apart from the 4 to 12 taps with which a sunward pixel follows
    // the real sun between the steps the pages are drawn for: shadow_lean.)
    float shadow_softness = 0.5f;
    // Slanted edges of the sun's shadows are drawn again as straight lines where a texel of the
    // shadow covers more than this many pixels (all of it from one more), kept to 1 to 60; under it
    // the texels' steps do not show. More is cheaper: Medium and Low do it close up only.
    float shadow_edge_pixels = 2.5f;
    // Skin's light spread under its surface (lit views, materials with a
    // skin look): a separable pass over the skin pixels after shading.
    // Off, skin takes its light where it lands (its two-lobe highlight
    // stays).
    bool subsurface_scattering = true;
    // Skin relief (SkinLook's relief_levels and displacement; GPU culling
    // only, the main view): skinned skin near the camera cut finer, rounded
    // and displaced, within RendererDesc::relief_triangles a frame. Off:
    // its triangles as they are.
    bool skin_relief = true;
    // GPU foliage (FrameInput::foliage), and how far it reaches (each
    // kind's reach times this, 0.25 to 2).
    bool foliage = true;
    float foliage_distance = 1.0f;
    // Assemblies (set_assembly; GPU culling only, the lit view): plants near the camera drawn as
    // their parts, where their merged far mesh would show its error, out to this many metres at
    // most (0: always the far mesh).
    bool assemblies = true;
    float assembly_reach = 400.0f;
    // The grass's shade (lit views): GPU foliage's blades cast no shadows,
    // so the sun and sky a field of them takes from the ground and its own
    // lower blades go by how much leaf it holds there, times this (0 to 4;
    // 0: none).
    float grass_shade = 1.0f;
    // Far grass (lit views, terrain ground: the editor gives plain ground one layer of its
    // plain look): past where GPU foliage grows (the last third of a
    // kind's reach, and on to the horizon) the ground takes each kind's colour from afar (its
    // material's, with its texture's cut-out average), by how much of the ground its leaf hides
    // there by its rules (more where the view grazes); this scales the leaf (0 to 1; 0: bare ground
    // past the grass).
    float far_grass = 1.0f;
    // Characters in the light (lit views, FrameInput::occluders): their
    // bodies shut the sky's and bounced light out round them (a person
    // standing on the ground darkens it round their feet) and give back
    // their own colour.
    bool character_occlusion = true;
    // Characters in the bounce light (global illumination on; src/
    // voxel_bodies.h): their capsules (FrameInput::occluders) shade the
    // voxel world's light from the sun, hide their share of its sky past
    // character_occlusion's reach (out to 8 radii) and send on the sunlight
    // on them, so the ground in a character's shadow bounces none and a
    // sunlit one tints what is near. Off: none of it.
    bool gi_characters = true;
    // What glows (a material's emissive) lights what is round it through the voxel world's light
    // (global illumination on; src/glow_lights.h). Material::glow_light leaves one out.
    bool glow_light = true;
    // Local lights (FrameInput::lights; lit views).
    bool local_lights = true;
    // Lights whose whole reach a finished frame's depth hid (behind walls, floors, hills) are
    // left out: not shaded, no shadow tiles (src/light_occlusion.h; with GPU and occlusion
    // culling). Off: every light in the view is.
    bool light_occlusion = true;
    // Glass (Material::glass; the lit view): seen through. Off: drawn solid.
    bool glass = true;
    // Water (FrameInput::water_vertices; lit views).
    bool water = true;
    // Particles drawn (FrameInput::particle_bursts; the lit view). Off,
    // they are still born and age, unseen.
    bool particles = true;
    // Hair drawn (FrameInput::hair; the lit view), and how finely: the
    // strands of a groom drawn are those needed for each to be about
    // 1 / hair_detail of a pixel wide (0.5 to 16; more: finer and softer,
    // and more to draw).
    bool hair = true;
    float hair_detail = 3.0f;
    // Hair shades itself from the sun (each drawn groom's own hair), and
    // the world behind it (the nearest grooms'; off, the sun reaches every
    // strand and surface the world lets it).
    bool hair_shadows = true;
    // Their shadows (lights with a shadow_id; needs `shadows` and GPU
    // culling): faces of shadow tiles drawn a frame at most (nearest first;
    // a face not drawn yet lets its light through), or five more, as a moved light's six are
    // drawn together.
    bool local_shadows = true;
    u32 local_shadow_faces_per_frame = 24;
    // A lamp far enough that a texel of a small shadow tile (128 x 128, a
    // quarter of a large one's room), on what it lights half its range
    // away, covers no more than this many pixels takes small tiles: the
    // same room then holds four times the lamps. 1: about 7 of its ranges
    // away at 1080 lines and 60 degrees. 0: never (large tiles for all);
    // up to 4: sooner, coarser.
    float local_shadow_small_texels = 1.0f;
    // The physical sky (with FrameInput::sky on): the air's light scattered
    // many times (a brighter, deeper sky, and the glow after sunset), the
    // clear air between the camera and what it sees (far hills fade blue
    // into the distance, out to aerial_distance metres), and the ambient
    // light taken from the sky itself all round (the clouds' deck as they
    // cover it, the sunlit ground below) instead of Lighting's flat
    // sky_light and ground_light. All every frame, without history.
    bool physical_sky = true;
    float aerial_distance = 32000.0f; // 1000 to 100000
    // Light in the air (with FrameInput::sky on; lit views): light shafts,
    // and lamps lit in fog. The fog within air_light_distance metres of the
    // camera is darker where the sun's shadows fall through it, so the sun
    // cuts shafts between trees and through windows; lamps light the fog
    // and the dust round them, with their shadows; and the dust in the air
    // (air_dust, what it scatters per metre; 0: none) shows the sun's
    // shafts and the lamps' glow on a clear day too. Worked out in froxels
    // over the view (160 x 90 x 64) every frame from that frame alone:
    // nothing is blended over frames, so nothing smears. Open ground in fog
    // looks as without it but for the dust's light.
    bool air_light = true;
    float air_light_distance = 300.0f; // 50 to 2000
    float air_dust = 0.0001f;          // 0 to 0.01
    // Exposure (lit views): how bright the light is made before tone
    // mapping, Lighting::exposure times, with auto_exposure, the eye's own:
    // the scene's brightness is measured every frame (a histogram of the
    // light before exposure, read back once the GPU is done with it, a
    // frame or two later), its middle (the 10th to 90th percentiles, an
    // average in stops) brought to middle grey, raised or lowered by
    // exposure_compensation stops, kept within exposure_min to exposure_max
    // stops of 1, and eased there by at most exposure_speed_up (brighter)
    // or exposure_speed_down (darker) stops a second of
    // FrameInput::delta_seconds, as eyes adapt. One number, no image
    // history: nothing smears. The first measurement is taken at once.
    // exposure_max as it comes stops the eye short of making every dark place as bright as day:
    // open daylight settles near 0 stops (a multiplier of 0.92), a house's inside at noon near
    // +1, and with no limit the shade under a wood was raised 5.7 stops (its sunlit leaves pale
    // mint, two thirds of the sky between them white) and a town at night 6.3 (a grey twilight).
    // At 3.6 the wood keeps its green and the night is dark with its streets clear, and daylight
    // and lit rooms are as they were (the owner's machine, 2026-12-09). exposure_dark: a place
    // that asks for more than exposure_max is left that many stops dark at most, so the limit
    // gives way where holding it would leave the image black: a moonless night asks for some 11
    // stops, and at 3.6 it would sit 7 under, nothing to be seen; with 2.5 it is a dark night
    // (the wood, asking 5.7, and the moonlit town, 6.3, stay at or near the limit). Negative:
    // exposure_max is the end. It gives way only as far as the dark outside asks: eyes used to
    // the day do not see in an unlit tunnel (one 15 m down, 9 stops under the day outside, was
    // lifted to look like an overcast day), those used to a moonless night do.
    bool auto_exposure = true;
    float exposure_compensation = 0.0f; // stops, -10 to 10
    float exposure_min = -16.0f;        // stops, -20 to 20
    float exposure_max = 3.6f;
    float exposure_dark = 2.5f;         // stops, 0 to 20; negative: none
    // By day the view's bright part is kept from burning where the mean was metered from the dark round it:
    // sunlit ground under a wood's crowns (src/exposure.h, bright_part_kept). Off: the mean alone, as before.
    bool exposure_bright = true;
    float exposure_speed_up = 3.0f;     // stops a second, 0 (held) to 100
    float exposure_speed_down = 1.5f;
    // Local exposure (lit views): as the eye does, a bright place in the view (a window or a door
    // seen from inside, the sky's glare on a street) is brought down and a dark one up, each by
    // its own mean brightness round it, while the detail inside each stays as it is (post.slang,
    // a bilateral grid made each frame: no history, no halo at the edge between them).
    // local_exposure_highlights: of each stop a place is over middle grey, how much is taken back
    // (0 to 1); local_exposure_shadows: of each stop under it, how much is given (0 to 1).
    bool local_exposure = false;
    float local_exposure_highlights = 0.25f;
    float local_exposure_shadows = 0.1f;
    // Bloom (lit views): light spread round bright things as a lens does,
    // from the light before exposure blurred over six halvings of the
    // screen, mixed in as bloom_strength (0 to 1) of every pixel's light
    // (so it only moves light about: none is added).
    bool bloom = true;
    float bloom_strength = 0.04f;
    // Grime (lit views): copies of one material differ in brightness by
    // their seeds, as much as each material's grime asks (automatic by
    // surface). Off draws every copy at its material's own brightness, to
    // compare and to measure what grime costs.
    bool grime = true;
    ToneMapper tone_mapper = ToneMapper::pbr_neutral;
    // The tone mapper's look (lit views; changed freely while the game
    // runs). tone_white: the exposed light that comes out white with ACES,
    // Filmic, Lottes and both Reinhards (0.5 to 64; the others have their
    // own).
    // tone_contrast: stops from middle grey scaled before the curve (0.5
    // to 2; 1: none). tone_saturation: colour after it (0 grey to 2; 1:
    // none). tone_toe: how much PBR Neutral takes off the darks (0 to 1; 1:
    // its own curve, dim places darker and their colours stronger than they
    // are lit; 0: none, and all a little lighter; the others have their own).
    // Half: night streets and shaded walls show, dark hair keeps its hue, and
    // a wood's greens do not turn grey, as they begin to at a quarter.
    float tone_white = 6.0f;
    float tone_contrast = 1.0f;
    float tone_saturation = 1.0f;
    float tone_toe = 0.5f;
    // The picture's look (lit views; Unity's and Godot's colour
    // adjustments), all of it in the image's last pass, on the pixel it
    // already shades: no pass, no texture, and nothing at all when every
    // value is its default (the image is then the same to the bit).
    // grade_temperature: the white balance, -1 cool (blue) to 1 warm
    // (orange); grade_tint: -1 green to 1 magenta; both on the light
    // before the tone mapper, the brightness kept. Then on the tone mapped
    // image, a channel each: grade_lift (-0.5 to 0.5: added to the darks,
    // fading out to none at white), grade_gamma (0.25 to 4: the middle;
    // over 1 brighter) and grade_gain (0 to 4: times all).
    float grade_temperature = 0.0f;
    float grade_tint = 0.0f;
    Vec3 grade_lift{0.0f, 0.0f, 0.0f};
    Vec3 grade_gamma{1.0f, 1.0f, 1.0f};
    Vec3 grade_gain{1.0f, 1.0f, 1.0f};
    // vignette: the corners darkened as a lens does (0 none to 1 black
    // corners), from vignette_start of the way out from the middle to the
    // corner (0 to 0.95), smoothly.
    float vignette = 0.0f;
    float vignette_start = 0.4f;
    // film_grain: fine noise a frame alike over the picture (0 none to 1
    // heavy), less in the brights; made anew each frame from the pixel's
    // place (no texture, nothing kept between frames), a grain a screen
    // pixel whatever supersampling draws at.
    float film_grain = 0.0f;
    // A colour-blind filter over the shown picture (ColourFilter; none by
    // default) and how much of it (0 to 1).
    ColourFilter colour_filter = ColourFilter::none;
    float colour_filter_strength = 1.0f;
    // Depth of field (lit views; off by default, for cutscenes, photo mode
    // and close-ups): what is `dof_range` metres either side of
    // `dof_focus` metres from the camera stays sharp; beyond that it
    // blurs, reaching full blur `dof_falloff` metres further on (nearer
    // than the focus: over the same distance, or what room there is). The
    // blur at full is `dof_blur` (0 to 1) of 1.5% of the picture's height
    // in radius. One pass at half size from this frame's light and depth
    // (24 taps a pixel), mixed in by the image's last pass: nothing from
    // frames before, and off it costs nothing but its half-size target.
    bool depth_of_field = false;
    float dof_focus = 10.0f;   // metres, 0.05 to 100000
    float dof_range = 1.0f;    // metres, 0 to 100000
    float dof_falloff = 10.0f; // metres, 0.01 to 100000
    float dof_blur = 0.5f;     // 0 to 1
    // HDR output. hdr_output: asks the window for HDR10 back buffers where
    // the screen is in HDR mode (the editor's swap chain follows it; the
    // renderer draws HDR whenever its target is rgb10a2_unorm). Its
    // picture: the tone mapped image as on an SDR screen up to the middle
    // of the curve, the highlights carried on up to the screen's peak.
    // hdr_paper_white_nits: how bright white paper (SDR white, the UI) is
    // (80 to 1000, default 200). hdr_peak_nits: the brightest shown (400
    // to 10000; 0, the default: the screen's own, 1000 when it does not say).
    bool hdr_output = true;
    float hdr_paper_white_nits = 200.0f;
    float hdr_peak_nits = 0.0f;
    // Night vision (lit views): by night (the light from above as dim as
    // the moon's), what the moon and the night sky light loses its colour
    // as eyes see in the dark, going a cool grey; lamplit and glowing
    // things keep theirs, and daylight (shade, interiors) is never
    // touched; 0 to 1, how much (0: off).
    float night_vision = 1.0f;
    // The clouds (with FrameInput::sky on): marched at half resolution,
    // cloud_steps steps a ray (8 to 256), and their shadows on the ground.
    bool clouds = true;
    u32 cloud_steps = 48;
    bool cloud_shadows = true;
    // Lightning that comes down to the ground drawn as a bolt (Sky::bolt_light),
    // with the clouds on. Off: the storms still flash inside.
    bool lightning = true;
    // Rain and snow (with FrameInput::sky on): falling (`precipitation`),
    // on surfaces (`wet_surfaces`: the weather's only; wet decals, what
    // went in the water, are decals), and kept off what is sheltered
    // (`weather_cover`: a map from above made from the voxel world; and
    // the weather's fog and snow haze kept out of closed rooms, `air_light` on).
    bool precipitation = true;
    bool wet_surfaces = true;
    bool weather_cover = true;
    // The ground by the water wet (FrameInput::water_shore: under it and in
    // a band over its edge, darker and glossier by what it is made of).
    bool wet_shores = true;
    // The sea's swell dies away over shallows and on dry ground (within k_water_bed_reach of the camera,
    // where the ground's heights are given: set_foliage_heights). Off: the swell as over deep water everywhere.
    bool water_shoaling = true;
    // The sea's waves run in to its shores as breakers made of its own surface (within k_water_bed_reach of
    // the camera, where the ground's heights are given): rising and steepening as the bed comes up, a lip
    // thrown out and curled over at the breaking depth, a bore after it, a thin sheet up the beach and back.
    // Off: the surf as bands of foam on a flat sea.
    bool water_breakers = true;
    // The sea's chop (FrameInput::water_chop): the wind's thousands of shorter waves over the swell, the
    // water moved sideways under them so crests pinch, their slopes in its shine, whitecaps where they fold.
    // Off: the swell's few long waves alone.
    bool water_chop = true;
    // Ripples on water that is no wind sea (FrameInput::water_ripples): lakes, ponds and rivers take their
    // fine waves from a real sea's slopes, sliding over still water and carried down running water, in place
    // of most of the few made-up waves. Off: those alone.
    bool water_ripples = true;
    // The waves and the foam what moves in the water makes (FrameInput::water_wakes): rings round what falls
    // in or bobs, the V behind what wades, swims or sails, over any water, the sea's too. Off: none drawn.
    bool water_wakes = true;
    // Under water: how strong the shafts the sun's light comes down in are (0: an even light, 1: as real, to 3),
    // and how much drifts in the water, specks that catch the light (0: none, 1: as much as its turbidity says, to 3).
    float water_shafts = 1.0f;
    float water_specks = 1.0f;
    // Half under water: how broad the band is where the water clings to the lens (0: a hard edge, 1: as real, to 3).
    float water_line = 1.0f;
    // The foam drawn through pictures of real foam (a sea's lace, a river's white water: built in,
    // engine/render/data) instead of the pattern worked out from scattered points, whose lace of cells read
    // as a honeycomb where foam lay thin and wide. Off: that pattern. (Both are made at start-up and written
    // the first frame water is drawn: changing this makes and writes nothing.)
    bool water_foam_pictures = true;
    // For measuring what the water's shading costs: the parts of it left out, a bit each (k_water_part_*;
    // 0: all drawn). The picture is wrong with any set: a profiling tool's, never a game's.
    u32 water_parts_off = 0;
    // Swaying (materials with sway or flutter, in FrameInput::wind): out to
    // wind_distance metres from the camera, fading out over its last
    // third; further away they stand still (and the far field and the
    // voxel world, which never sway, match them). 0: nothing sways. Sun
    // shadow pages under swaying things that far are drawn again in turn,
    // at most wind_shadow_pages_per_frame a frame (besides
    // shadow_pages_per_frame), so their shadows sway too.
    float wind_distance = 150.0f;
    u32 wind_shadow_pages_per_frame = 32;
    // Pages under a giant whose joints moved (she walks, turns, grows) drawn
    // past shadow_pages_per_frame a frame at most, finest levels (nearest the
    // camera) first: her shadow kept up with her near the player, not drawn
    // a piece at a time from several moments. 0: none past the budget.
    u32 giant_shadow_pages_per_frame = 96;
    // Growing: every mesh vertex is drawn this many pixels further out
    // across the screen (texels, in the sun's shadow pages), along the way
    // its mesh says it grows (geometry's grow_directions). At a half, the
    // thinnest thing is a pixel wide: a far trunk or railing lands on a
    // pixel in every frame, where without it would be on one in this frame
    // and between two in the next, blinking as the camera moves (nothing
    // here blends frames to hide that). Everything is about a pixel fatter
    // on screen for it (up to two at the sharpest edges, or under uneven
    // scale); depths are as they were. 0: off. Skinned meshes and the ground
    // do not grow. (docs/architecture.md, "Growing".)
    float grow_pixels = 0.5f;
    // Supersampling: the frame is drawn this many times the target's size
    // each way (1 to 2; 1: off) and averaged down into it, so a pixel is
    // the mean of several looks at the scene (four at 2), not one. An edge
    // of a small far thing (a forest's crowns and their shadows) crossing
    // a pixel then changes it in steps where with one look it flips it
    // outright: the shimmer as the camera moves is less, not gone
    // (nothing here blends frames to hide it). Costs
    // GPU time with the pixels drawn (the square of this). What goes by
    // pixels on screen stays by the target's: the LOD error, hair's
    // strands, the sun's shadow level, how far ambient occlusion, contact
    // shadows and skin's light reach. Shadows' own detail is untouched.
    // Where the larger frame cannot be made, the frame is drawn as without.
    float supersampling = 1.0f;
    // Multisampling: the visibility buffer and depth are drawn with four
    // samples a pixel, and a pixel whose samples see more than one surface
    // (an edge) is shaded for its main ones (multisampling_surfaces), mixed as their samples
    // stand to each other; a pixel inside a surface is shaded once, as
    // without. An edge crossing a
    // pixel then changes it in four steps where one look flips it outright,
    // for the cost of the edges' pixels and not of the whole frame: small
    // far things' edges (a forest's crowns) shimmer much less as the camera
    // moves, and nothing blends frames to hide it. Cut-out materials'
    // edges inside their cards are smoothed the same way (by how much of
    // the pixel the cut-out keeps). One surface means one triangle, or one
    // instance at depths that run on (a mesh's inner edges and creases are
    // left to `antialiasing`). The passes after shading that work a pixel
    // at a time (water, particles, hair, the screen's reflections, ambient
    // occlusion, contact shadows) see the pixel's main surface, as without.
    // Where the GPU cannot make the multisampled targets, drawn as without.
    // (docs/architecture.md, "Multisampling".)
    bool multisampling = true;
    // Of the surfaces an edge pixel's samples see, how many are shaded
    // (2 to 4, its own with them; the ones with the most samples first).
    // 2: an edge between two things is smooth; where a pixel holds three or
    // four (the inside of a far forest's crowns, trunks before crowns
    // before ground) the ones left out still come and go as the camera
    // moves. More: those are shaded too, and such a pixel costs as many
    // shadings. 3 as it comes: on the valley's far tree line it left 0.52%
    // of the pixels jumping against 0.93% with 2, more than eight samples
    // with 2 did (0.70%) for the same time and half the memory (the
    // owner's probes on an RTX 5090, 2026-11-28; not measured on a
    // mainstream card).
    u32 multisampling_surfaces = 3;
    // (Leaves, a two-sided material with `canopy`, apart: such an instance's samples near in depth
    // are one surface and a leaf's pixel shades one other at most, whatever this says: samples.slang.)
    // Hair on cards in layers, as leaves are: a hairstyle's cards of one instance within 2% of
    // the distance of each other are one surface (lit alike), a pixel whose own surface is hair
    // shades one other at most and any other pixel one hair surface among its others. A head of
    // cut-out cards is otherwise an edge of three hair surfaces nearly everywhere, each shaded in
    // full (12 ms of shading at 4K with a giant's hair over half the screen, the owner's
    // machine, 2026-12-13). The hair's edge against anything else (a face, the sky) stays smooth;
    // strands over strands are as sharp as the cut-out. Off: the layers are shaded apart, to
    // compare look and time (docs/architecture.md, "Hair on cards").
    bool multisampling_hair_layers = true;
    // Samples a pixel the visibility buffer and depth are drawn with: 4 or
    // 8 (anything else: 4). An edge crossing a pixel fades in by that many
    // steps, so with 8 thin far things (trunks, railings) against a bright
    // ground change half as much from frame to frame. 8 doubles the
    // multisampled targets' memory (96 bytes a pixel) and the work of the
    // raster passes, the sorting pass and the depth pyramid's start; where
    // the GPU cannot make them, 4.
    u32 multisampling_samples = 4;
};

// Water (lit views; water plan W2): the surfaces of lakes, rivers and the
// sea as triangles the caller makes (FrameInput::water_vertices, three
// indices a triangle in water_indices), drawn after shading over what lies
// under them: seen through (bent by the waves, the light lost a metre per
// channel by `absorption`, fading into the water's own `color` lit by the
// sun and the sky as it deepens, `turbidity` thickening it), and mirroring
// the sky and the sun as Fresnel's law has it (more the flatter it is
// seen). The waves are a sum of travelling waves blown by
// FrameInput::wind, `waves` high (0 still to 4), their pattern moving with
// FrameInput::water_seconds; the surface itself stays flat (its normals
// wave), but for the sea's swell (FrameInput::swell, WaterVertex::swell),
// which raises and lowers it. Running water (WaterVertex::flow) carries its waves downstream,
// rougher and foaming the faster it runs and in rapids, and a surface that
// slopes (WaterVertex::slope_*) is lit as it leans. Where it shoals over a
// sloping bed, the waves run in to the shore in bands and break into foam
// (higher in a stronger wind). The sun's light through
// the waves gathers into moving caustics on
// what lies under them. Seen from below (FrameInput::underwater) the
// surface lets the world above through a window (Snell's) and mirrors the
// water beyond it.
struct WaterLook {
    Vec3 color{0.02f, 0.05f, 0.06f};       // seen deep (linear RGB, what it scatters back)
    Vec3 absorption{0.45f, 0.09f, 0.065f}; // light lost a metre, per channel (0 to 10)
    float turbidity = 0.1f;                // 0 clear to 1 muddy
    float waves = 1.0f;                    // 0 still to 4
    // The share of the surf that runs in to its shores (0 to 1): waves only
    // grow high enough to break where the wind has room (world::surf_share:
    // a narrow lake's none).
    float surf = 1.0f;
    // The share of the wind's whitecaps it has (0 to 1; a sea has all of them whatever this says): a river none,
    // its waves are the current's; a lake the fewer the calmer it is.
    float caps = 1.0f;
    // How many leaves and twigs float on it (0 none to 1 as under trees in autumn): carried down a river's own
    // course (WaterVertex::course_along) at `flow` m/s, the speed the river runs (0: still water, on which they lie
    // at rest).
    float litter = 0.0f;
    float flow = 0.0f;
};
struct WaterVertex {
    DVec3 position{}; // world, on the surface
    float flow_x = 0.0f; // the water's speed (m/s; rivers)
    float flow_z = 0.0f;
    u32 look = 0;     // index into FrameInput::water_looks (past it: the default look)
    // White water (rivers: rapids where the bed is steep): 0 calm to 1,
    // foaming and rough. (Running water roughens and foams with its speed too.)
    float rapids = 0.0f;
    // How the surface slopes here (its height's rise a metre along x and
    // z; -10 to 10): lit as it leans (a river falling), smoothly across
    // its triangles. 0 for level water.
    float slope_x = 0.0f;
    float slope_z = 0.0f;
    // Rides the swell: raised and lowered by FrameInput::swell, times its
    // look's `waves`, as it lies here, lit as it leans. Waves too short for
    // the triangles to follow fade out with the distance from the camera
    // (made for FrameInput::seas' mesh: about 3 % of the distance across).
    bool swell = false;
    // A waterfall's sheet (thrown off its lip in an arc, breaking into
    // strands and veils as it falls: water.slang): the seconds the water
    // here has fallen since the lip (0 to k_water_fall_time_most; under 0:
    // not a fall's sheet), how far across the fall it is from its left
    // edge, and the fall's width there (metres, 0 to k_water_fall_width_most).
    // The sheet's own `rapids` is not used (all of it white water).
    float fall_time = -1.0f;
    float fall_across = 0.0f;
    float fall_width = 0.0f;    // A river's own place (its foam lines and standing waves are laid out
    // along its course, not over the ground: water.slang): metres down the
    // river, wrapped to k_water_course_period (under 0: none, as a lake's, the
    // sea's and a fall's sheet's; a mouth's plume carries its river's on), and metres across from
    // its left bank (0 to k_water_course_across_most: on a wider river the
    // far side all lies at the most, its pattern drawn out across).
    float course_along = -1.0f;
    float course_across = 0.0f;
    // How wide the river is there, metres (what lies near its banks is told by it; 0: not said, a plume's).
    float course_width = 0.0f;
    // How much of the water drawn under it shows through, 0 (none: it covers it) to 1: a river's plume spreading
    // over a sea, a river over its plume at its mouth. Where it has thinned out nothing of it is left, so it ends
    // at no line. (With `swell` its `slope_x`, `slope_z` are not used: it lies as the sea.)
    float thinned = 0.0f;
};
// Water that moves (FrameInput::water_sim; living ground, piece 3b): one
// window of simulated water on the GPU (core's ShallowWater, step for step)
// where something disturbed it, drawn as water with the rest. The caller
// keeps the window's start on the CPU (a ShallowWater: its size, ground,
// water and edges) and says when to start it again; from then the GPU
// alone moves it, `seconds` a frame in steps short enough for water up to
// `max_speed` (at most `max_steps` a frame: past that it runs slower than
// real time rather than over its budget). What stands in it (a giant's
// legs: lift, its water pushed to its rim), the ground under it (dented
// again) and what pours in or drains away are sent when their versions
// change. Its surface is drawn in `look`.
// The shore map (FrameInput::water_shore): how high the water stands near
// each place round the camera, a square of k_water_shore_cells cells a side,
// `cell` metres each, row after row along x (rows along z), cell (0, 0)'s
// outer corner at (origin_x, origin_z): each the level of the water over it
// or nearest it in metres over `base` (its two lowest bits how many cells
// off that water is, 0 to 3), or under k_water_shore_none for none.
// The ground within a band over that level is wet (darker where it is
// porous, glossier: the banks and beaches by what they are made of), and
// wholly under it. Read when `version` changes (0, or the wrong count of
// levels: none), three frames after the last at the soonest.
inline constexpr u32 k_water_shore_cells = 256;
inline constexpr float k_water_shore_none = -1.0e29f;
struct WaterShoreInput {
    std::span<const float> levels;
    double origin_x = 0.0;
    double origin_z = 0.0;
    double base = 0.0;
    float cell = 1.0f;
    u64 version = 0;
    // The sea's swash: where the map's sea stands `swash` metres over its still level `sea_level` (world) for
    // the breakers' sheet running up the beach (water_swash), the ground from the still level up to it is
    // filmed with water, fading out toward its top: wet sand that mirrors the sky. 0: none. Under 0: the map's
    // sea stands that far over its still level for another reason (its swell's crests), nothing filmed.
    double sea_level = 0.0;
    float swash = 0.0f;
};
// How high over a sea's still level its breakers' swash runs up a beach (metres): by the sea's waves and surf
// (WaterLook's) and the wind over it (water.slang's k_swash of a breaking wave's height).
float water_swash(float waves, float surf, const Vec3& wind_velocity);
// A sea's breakers as water.slang's `breaking` makes them now, for what is made on the CPU along them (their
// spray): a crest stands wherever `depth_of_water / spacing + cycles` is a whole number (crests lie along the
// bed's contours and run in), a whole wave breaks in `depth` metres of water and stands `height` high there,
// its lip landing by the time its crest is in `lands` of that depth. `depth` 0: no breakers.
struct WaterBreakers {
    float depth = 0.0f;
    float height = 0.0f;
    float spacing = 0.8f;
    float cycles = 0.0f;
    float lands = 0.55f;
};
WaterBreakers water_breakers(float waves, float surf, const Vec3& wind_velocity, double water_seconds);
// The sea's chop (world::Chop's fields, by whoever keeps one): k_water_chop_cascades squares of
// k_water_chop_size samples a side that repeat over `tiles` metres each (world x and z from 0), four
// floats a sample row by row: `move` the water's move along x, up, along z (metres) and the foam lying there
// (0 to 1); `lean` the height's slopes along x and z, how far the moves draw the surface apart (under 0:
// together), and the cascade's steepness over all (the same in every sample). `version` 0, a span of another size or a tile not over 0: no chop. A new version: the
// fields have changed (they are copied to the GPU that frame, k_water_chop_bytes_a_frame).
// RenderSettings::water_parts_off's bits: what stands in the water parting it, the made-up waves, the chop's
// slopes, the sun's and clouds' shadows on it, caustics, the water's own colour, lumps of froth, the chop's
// whitecaps, the sky in the mirror, the lamps' highlights, the air in front of it; and `hiding`, of a sea what other
// water covers, not left out of its drawing (the same picture, but for what is counted as seen of each: Renderer::water_seen).
inline constexpr u32 k_water_part_obstacles = 1u << 0;
inline constexpr u32 k_water_part_waves = 1u << 1;
inline constexpr u32 k_water_part_chop = 1u << 2;
inline constexpr u32 k_water_part_shadows = 1u << 3;
inline constexpr u32 k_water_part_caustics = 1u << 4;
inline constexpr u32 k_water_part_glow = 1u << 5;
inline constexpr u32 k_water_part_froth = 1u << 6;
inline constexpr u32 k_water_part_whitecaps = 1u << 7;
inline constexpr u32 k_water_part_sky = 1u << 8;
inline constexpr u32 k_water_part_lamps = 1u << 9;
inline constexpr u32 k_water_part_air = 1u << 10;
inline constexpr u32 k_water_part_hiding = 1u << 11;
inline constexpr u32 k_water_parts = (1u << 12) - 1u;
inline constexpr u32 k_water_chop_cascades = 3;
inline constexpr u32 k_water_chop_size = 128;
inline constexpr u64 k_water_chop_bytes_a_frame =
    u64{k_water_chop_cascades} * 2 * k_water_chop_size * k_water_chop_size * 4 * sizeof(float);
// Ripples for water that is no wind sea (world::chop_ripples): k_water_ripple_fields squares of
// k_water_chop_size samples a side repeating over `tiles` metres, four floats a sample: the rise a metre
// along x and z, 0, and the slopes' root mean square. Copied to the GPU once (the first frame they are given
// sound; later ones are taken to be the same). A span of another size or a tile not over 0: none.
inline constexpr u32 k_water_ripple_fields = 2;
struct WaterRipplesInput {
    std::array<std::span<const float>, k_water_ripple_fields> lean;
    std::array<float, k_water_ripple_fields> tiles{};
};
struct WaterChopInput {
    std::array<std::span<const float>, k_water_chop_cascades> move;
    std::array<std::span<const float>, k_water_chop_cascades> lean;
    std::array<float, k_water_chop_cascades> tiles{};
    u64 version = 0;
};
// What moves in the water: its waves (world::WakeField's squares, by whoever keeps one). `field`: a square of
// k_water_wake_size samples a side that repeats over `sides` metres (world x and z from 0) and all its smaller
// levels after it down to one sample, four half floats a sample: the rise a metre along x and z, foam (0 to 1),
// the height. Drawn only within half a side of (centre_x, centre_z), fading out before it. The finer first: past
// it the coarser alone, within it both added. `version` 0, a span of another size or a side not over 0: none.
// A new version: copied to the GPU that frame (k_water_wake_bytes_a_frame).
inline constexpr u32 k_water_wake_fields = 2;
inline constexpr u32 k_water_wake_size = 256;
inline constexpr u32 k_water_wake_samples = (4 * k_water_wake_size * k_water_wake_size - 1) / 3; // with the smaller levels
inline constexpr u64 k_water_wake_bytes_a_frame = u64{k_water_wake_fields} * k_water_wake_samples * 4 * sizeof(u16);
struct WaterWakesInput {
    std::array<std::span<const u16>, k_water_wake_fields> field;
    std::array<float, k_water_wake_fields> sides{};
    double centre_x = 0.0;
    double centre_z = 0.0;
    u64 version = 0;
};
inline constexpr u32 k_water_sim_cells = 512; // a window's side at most (its grid wider or taller: not started)
struct WaterSimInput {
    bool on = false;
    u64 start = 0;                      // a new number: start the window again from `grid`
    const ShallowWater* grid = nullptr; // read only in the frame `start` changes
    DVec3 origin{};                     // world place of cell (0, 0)'s outer corner; heights from origin.y
    std::span<const float> lift;        // a cell each, read when lift_version changes
    u64 lift_version = 0;
    std::span<const float> bed;         // a cell each (the ground dented since), read when bed_version changes
    u64 bed_version = 0;
    std::span<const float> hold;        // a cell each (the level its held cells are pulled to), read when hold_version changes
    u64 hold_version = 0;
    std::span<const ShallowWater::Source> sources; // read when sources_version changes
    u64 sources_version = 0;
    double seconds = 0.0;   // time to move it on by this frame (the game's: 0 when paused)
    float max_speed = 10.0f; // m/s the water and its waves may reach (sets the step)
    u32 max_steps = 8;       // steps a frame at most (1 to 64)
    u32 look = 0;            // its WaterLook (FrameInput::water_looks)
};
// The surface of the water that moves as the GPU last finished it, a few
// frames old (Renderer::water_sim_surface; what floats rides it: living
// ground, piece 3c): corners `across` by `down`, `spacing` apart from cell
// (0, 0)'s outer corner (WaterSimInput::origin), rows along x; each one's
// surface measured from origin.y (under the ground where it is dry) and the
// water's velocity there (m/s). `start` is the WaterSimInput::start it
// belongs to. Made while the water is drawn (RenderSettings::water, the lit
// view): not drawn, there is none. A window whose side is not a whole
// number of quads (over 256 cells, an odd count) leaves its last part-quad
// out: there the caller's own water stands.
struct WaterSimSurface {
    u64 start = 0;
    u32 across = 0, down = 0;
    float spacing = 0.0f;
    std::vector<float> level, flow_x, flow_z;
    // Room for the biggest window's (257 corners a side), so reading one
    // never allocates in a frame.
    void reserve() {
        constexpr usize most = usize{k_water_sim_cells / 2 + 1} * (k_water_sim_cells / 2 + 1);
        level.reserve(most);
        flow_x.reserve(most);
        flow_z.reserve(most);
    }
};
// A sea (FrameInput::seas): the renderer draws it everywhere, as rings
// round the camera out past the horizon (fine out to 2 km, each 1.03 times
// the last, 256 round, for the swell to ride; then coarse), far to near so
// a nearer crest hides what is behind it (the water pass has no depth),
// riding the swell. Seas are drawn after the water lower than them
// (FrameInput::water_indices_under_seas) and before the rest, which shows
// over them.
struct SeaSurface {
    double level = 0.0; // the still surface (world y)
    u32 look = 0;       // index into FrameInput::water_looks (past it: the default look)
};
inline constexpr u32 k_max_seas = 4;
// The sea's bed: within this many metres of the camera the sea's swell knows how deep the water is under it
// (the ground's heights the GPU foliage's tiles hold: give set_foliage_heights the tiles that far out in a
// scene with a sea), and dies away over shallows and on dry ground (water.slang's shoaling); past it, as
// over deep water.
inline constexpr float k_water_bed_reach = 192.0f;
// Dirt splashed up from the ground (Material::grime_ground) shows within this many metres of the camera
// (fading over the last third), where set_foliage_heights has given the ground's heights.
inline constexpr float k_grime_ground_reach = 128.0f;
// Something standing in running water (world::WaterObstacle, the same
// numbers): the water's flow parts round it, piles at its nose, dips at its
// sides, runs slow behind it with eddies shed from either side in turn,
// foam at its nose, round it and trailing off behind (water.slang's
// obstacle_flow: world::obstacle_flow_at_phase's, to the letter, plus the
// foam). The nearest first; past k_max_water_obstacles left out.
struct WaterObstacle {
    DVec3 position{};    // its middle where it meets the surface (y: the surface)
    float radius = 0.0f; // metres at the surface
    float flow_x = 0.0f; // the current coming at it (m/s)
    float flow_z = 0.0f;
    float covered = 0.0f; // metres its top is under the surface (0: it stands through)
    float phase = 0.0f;   // its eddies' (world::obstacle_phase: 0 to 1)
};
inline constexpr u32 k_max_water_obstacles = 32;
// One of the sea's swell's waves (world::SwellWave, which physics floats
// bodies on): its height at (x, z) at FrameInput::water_seconds `t` is
//   amplitude * sin(k (dir_x x + dir_z z) - sqrt(9.81 k) t + phase).
struct SwellWave {
    float dir_x = 1.0f; // unit, level
    float dir_z = 0.0f;
    float k = 0.0f;         // radians a metre
    float amplitude = 0.0f; // metres (0: none)
    float phase = 0.0f;     // radians
};
inline constexpr u32 k_swell_waves = 8; // (world::k_swell_waves: a set and the one fading out)
// The water the camera is in (water plan W3), as the caller finds it at the
// camera (x, z): wherever the camera's near plane dips under `level`, the
// view there is under water: what is seen dimmed and hidden by the water's
// own colour (its look's absorption and turbidity, lit by the sun and the
// sky, dimmer the deeper), the surface seen from below, caustics on the
// bed. The line where the near plane meets the surface splits the screen.
struct Underwater {
    bool on = false;    // the camera is over (or in) a body of water
    double level = 0.0; // its surface there (world y; the sea's still level)
    WaterLook look;
    bool swell = false; // the sea: its surface rises and falls with the swell (as WaterVertex::swell)
};
// A far tile: everything small standing on one square of ground
// (k_far_tile_size metres a side; tile (x, z) spans [x, x + 1) * size on x,
// and so on z) as one block of data with nothing kept of each thing: a
// grid of columns, each how high they reach over the ground, how much of
// its square they cover seen from above, and their colour. The voxel world
// fills its voxels from the tiles it is given (Renderer::set_far_tiles), as
// stand-ins the far field shows (RenderSettings::voxel_far_field), so a
// forest past where its trees are drawn one by one costs no instance:
// nothing to cull, stream, or plan shadows for. (The editor makes them
// from the scatter layers: world::Canopy.)
inline constexpr double k_far_tile_size = 64.0;
inline constexpr u32 k_far_tile_columns = 8; // a side
struct FarTileColumn {
    float ground = 0.0f; // world y under what stands there
    float height = 0.0f; // how high it reaches over that; 0 or less: nothing there
    Vec3 color{};        // linear RGB
    float cover = 0.0f;  // the share of the square it covers, 0 to 1
    float stays = 0.0f; // of that, the share which keeps its green all year (SeasonTurn::evergreen), 0 to 1
    float grass = 0.0f; // and the share which turns as grass; the rest as leaves
};
struct FarTileKey {
    i32 x = 0;
    i32 z = 0;
    constexpr bool operator==(const FarTileKey&) const = default;
};
struct FarTile {
    FarTileKey key;
    // Column (i, j) is the square at the tile's corner plus (i, j) * size / columns, at [j * k_far_tile_columns + i].
    std::array<FarTileColumn, k_far_tile_columns * k_far_tile_columns> columns{};
};
// Tiles held at most (the rest are left out: Renderer::set_far_tiles returns how many).
inline constexpr u32 k_max_far_tiles = 1u << 18;

// What one frame draws at most (the rest are left out: RenderStats::water_overflow).
inline constexpr u32 k_max_water_vertices = 1u << 18;
inline constexpr float k_water_course_period = 512.0f;             // metres down a river its own place wraps at (WaterVertex::course_along)
inline constexpr u32 k_water_course_rapids = 255;                  // a coursed vertex's rapids word: its rapids in this many steps, its width in
                                                                   // quarter metres over them, and in the fraction what is left of its quarter metre across
inline constexpr float k_water_course_across_most = 254.0f / 4.0f; // metres across it, at most
inline constexpr u32 k_max_water_triangles = 1u << 18;
inline constexpr u32 k_max_water_looks = 256;

// A run of FrameInput::instances that changes together (a world cell).
// Instances one frame draws at most (instance culling is one dispatch of
// 65535 groups of 64); the ones past it are not drawn.
inline constexpr u32 k_max_instances = 65535u * 64u;
// A wet mark's band either side of the surface, of the mesh's size (its sphere's radius at bind), and how
// many times bare skin's time the slowest of it takes to dry (resolve.slang's wet_body: cloth, low down).
inline constexpr float k_wet_band = 0.06f;
inline constexpr float k_wet_longest = 4.0f;
inline constexpr u32 k_max_skin_joints = 1024; // anim::k_max_joints
inline constexpr float k_max_morph_weight = 1000.0f; // either way (set_pose)

// The water's surface about a skinned mesh's instance (Renderer::soak): heights on a square grid,
// metres, in the world's axes from where the instance stands.
struct WaterOver {
    static constexpr u32 k_most_across = 9;
    static constexpr float k_none = -1e7f; // no water there
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    float x0 = 0.0f; // the first corner
    float z0 = 0.0f;
    float cell = 1.0f; // between corners
    u32 across = 1;    // corners each way, 1 to k_most_across
    std::array<float, usize{k_most_across} * k_most_across> heights{}; // over where it stands; row by row (x first)
    float ago = 0.0f; // seconds since it stood there (wet loaded from a save)
    float size = 0.0f; // the whole character's, metres (soak_size's greatest, of its parts'): one waterline's softness on all (0: this mesh's)
};
// How wet a skinned mesh is but for what water touched (Renderer::set_wetness).
struct Wetness {
    float dry_seconds = 90.0f; // bare skin's, out of the water (cloth and hair take longer: resolve.slang)
    float rain = 0.0f;         // how soaked the rain left it, 0 to 1
    float rain_since = 0.0f;   // seconds since it last rained on it
    float snow = 0.0f;         // what snow lies on it, 0 to 1
    float frost = 0.0f;        // how far what is wet on it has frozen, 0 to 1
};

struct CellRange {
    u32 first = 0;
    u32 count = 0;
    // A cell whose version and place are as last frame's holds the same
    // instances as then, by value (their material indices: a material
    // row's values may change under an unchanged cell, as its textures
    // arrive; the voxel world compares the rows itself).
    u64 version = 0;
    // A cell changed from version prev_version (same place and count) only
    // in instances [first + changed_first, + changed_count): the rest are
    // as then, so whoever saw prev_version need look at those alone. 0: no
    // such promise.
    u64 prev_version = 0;
    u32 changed_first = 0;
    u32 changed_count = 0;
};

// FrameInput::picture_scale at most.
inline constexpr float k_max_picture_scale = 8.0f;

struct FrameInput {
    View view;
    Lighting lighting;
    Sky sky;
    RenderSettings settings;
    // The screen's brightest, nits (rhi::DisplayInfo::peak_nits; 0: not
    // known): HDR output's peak when RenderSettings::hdr_peak_nits is 0.
    float display_peak_nits = 0.0f;
    std::span<const Instance> instances;
    // Optional. When given, the cells cover `instances` end to end, in
    // order, and the renderer looks for changes only in the cells that
    // changed; without, it compares every instance with last frame's.
    std::span<const CellRange> cells;
    std::span<const Material> materials;
    // The ground's layers, for materials with `terrain` (the first
    // k_max_terrain_layers).
    std::span<const TerrainLayer> terrain_layers;
    // Ground without layers (its materials not `terrain`): the look it has, its colour and roughness alone, for the
    // soil it leaves at the foot of what stands on it. Not read with terrain_layers.
    std::optional<TerrainLayer> plain_ground;
    std::span<const Decal> decals;
    std::span<const Decal> decals_over; // more, drawn over those (what comes and goes: the scene's need no copy)
    // Dust in the air, nearest first (lit views; past k_max_dust_puffs left out).
    std::span<const DustPuff> dust;
    // Characters' bodies in the light (lit views; see Occluder).
    std::span<const Occluder> occluders;
    // Lamps (lit views; see LocalLight).
    std::span<const LocalLight> lights;
    // Mirrors (lit views; see Reflector).
    std::span<const Reflector> reflectors;
    // Particles born this frame (ParticleBurst), and the styles they and
    // those alive draw with (the same index the same style from frame to
    // frame; past k_max_particle_styles: left out). Their clock is
    // particle_seconds (or delta_seconds when that is negative; 0: still).
    std::span<const ParticleBurst> particle_bursts;
    std::span<const ParticleStyle> particle_styles;
    // What colliding styles' particles meet (null: they go through, as `none`). Asked at birth only,
    // during render() on the calling thread.
    const ParticleWorld* particle_world = nullptr;
    // The land's heights (null: nothing is taken for under the ground).
    const GroundHeights* ground = nullptr;
    // Hair (see HairDraw; the nearest k_max_hair_draws in view).
    std::span<const HairDraw> hair;
    // What swaying materials move in (WindClock::state).
    WindState wind;
    // How many of the target's pixels stand for one on the screen, each way (1 to
    // k_max_picture_scale; 1: the target is what is seen): a picture taken larger than the
    // screen. What goes by pixels on screen (glow's and blurs' widths, grain, how far
    // ambient occlusion and contact shadows look, how thick rain is drawn) then stays as it
    // is seen on the screen, while detail (LOD, hair, textures) is by the target's own pixels.
    // Shadows (the sun's level, lamps' tiles) are the screen's too: their pages and atlas are of
    // one size, and a picture that asked for finer would find no room for some.
    float picture_scale = 1.0f;
    // Seconds since the last frame, for auto exposure's easing (0: held;
    // at most 1 counts).
    float delta_seconds = 1.0f / 60.0f;
    // The particles' clock: seconds since the last frame (the game's, so a
    // paused game's stand still; negative: delta_seconds).
    float particle_seconds = -1.0f;
    // Water's surfaces (see WaterLook), and the clock its waves move by
    // (seconds; the same seconds draw the same waves).
    std::span<const WaterVertex> water_vertices;
    std::span<const u32> water_indices;
    std::span<const WaterLook> water_looks;
    double water_seconds = 0.0;
    // How far the year has turned what is green (world::season_of; 0 to 1 each, both 0: not at all):
    // leaves gone yellow, orange and red, and on to brown (grass to straw). See Material::season.
    float season_turned = 0.0f;
    float season_withered = 0.0f;
    // How many of the leaves that turn have fallen (0 none to 1 all but a few, twig by twig, each tree in
    // its own time): meshes drawn and their shadows, their light and shelter in the voxel world; far woods
    // take the grey of bare twigs. Not grass, nor what stays green.
    float season_fallen = 0.0f;
    // The weather on the camera's lens (0 none to 1 each; lit views): drops of rain, sitting and running
    // down, and frost in from the edges. The clocks they live by (seconds, a round of 3600: the same seconds
    // draw the same drops), the second the one drops run down by. Over a flat
    // background (no sky) only what is lit shows them. See shaders/lens.slang.
    float lens_wet = 0.0f;
    float lens_frost = 0.0f;
    double lens_seconds = 0.0;
    double lens_run_seconds = 0.0;
    // What stands in the water (see WaterObstacle).
    std::span<const WaterObstacle> water_obstacles;
    // Skin looks (Material::skin_look; at most k_max_skin_looks count).
    std::span<const SkinLook> skin_looks;
    // Faces' expression wrinkles (SkinLook::wrinkles; at most k_max_skin_wrinkles).
    std::span<const SkinWrinkles> skin_wrinkles;
    // Glows over skin (SkinLook::glow; at most k_max_skin_glows).
    std::span<const SkinGlow> skin_glows;
    // Eye looks (Material::eye_look; at most k_max_eye_looks count).
    std::span<const EyeLook> eye_looks;
    // Hair card looks (Material::hair_card_look; at most k_max_hair_card_looks count).
    std::span<const HairCardLook> hair_card_looks;
    // The seas (past k_max_seas: left out, RenderStats::water_overflow).
    std::span<const SeaSurface> seas;
    // How many of water_indices (from the first; whole triangles) are
    // drawn before the seas: the water lower than them (the rest after).
    u32 water_indices_under_seas = 0;
    // Changes whenever water_vertices, water_indices or water_looks do
    // (the voxel world then looks at them again); 0: unknown, they are
    // compared every frame (a hash of them all).
    u64 water_version = 0;
    // The sea's swell (WaterVertex::swell): none when every amplitude is 0.
    std::array<SwellWave, k_swell_waves> swell{};
    // The water the camera is in (lit views, with RenderSettings::water).
    Underwater underwater;
    // Water that moves (see WaterSimInput).
    WaterSimInput water_sim;
    // The water's level near each place round the camera (see WaterShoreInput).
    WaterShoreInput water_shore;
    // The seas' chop (see WaterChopInput).
    WaterChopInput water_chop;
    WaterRipplesInput water_ripples;
    // What moves in the water (see WaterWakesInput).
    WaterWakesInput water_wakes;
    // Small foliage the GPU grows (the first k_max_foliage_kinds), and the
    // crush clock's tick now (1 to k_foliage_crush_ticks; 0: nothing bent).
    std::span<const FoliageKind> foliage;
    u32 crush_now = 0;
    // Foliage is on its way (kinds whose meshes are still loading): its room (RendererDesc::
    // foliage_instances) is made now, while the scene comes in, not in play when the first arrives.
    bool foliage_coming = false;
};

struct RenderStats {
    u32 instances = 0; // with at least one cluster drawn (GPU culling: passing instance culling)
    u32 draws = 0;     // draw calls this frame (raster passes, multisampling's sorting pass and shading)
    u32 post_draws = 0; // full-screen passes after shading (screen reflections when on, anti-aliasing, supersampling's averaging down): fixed, not per object
    bool multisampled = false; // RenderSettings::multisampling drew this frame with several samples a pixel
    u32 samples = 1;           // how many (4 or 8; 1: without)
    u32 clusters = 0;
    u32 triangles = 0;
    // GPU culling: the counts above come from the GPU, from a frame or two
    // ago (they are read back once the GPU is done with that frame).
    bool from_gpu = false;
    u32 occluded_instances = 0; // hidden in the first pass (GPU, occlusion on)
    u32 occluded_clusters = 0;
    bool overflow = false; // a list was full: some geometry was dropped
    u32 materials = 0;     // in the frame's material table
    u32 decals = 0;        // in view this frame (on the CPU: never late)
    bool decal_overflow = false; // too many decals on screen: some were not drawn
    u32 cells = 0;         // in FrameInput::cells (0 without them)
    u32 cells_changed = 0; // of them, listed as changed this frame (all of them when the layout changed)
    // Streaming (this frame, on the CPU: never late).
    u64 pool_bytes = 0;      // GPU memory for cluster geometry
    u64 pool_used_bytes = 0;
    u32 resident_groups = 0; // cluster groups loaded, of every mesh
    u32 total_groups = 0;
    u32 streamed_in = 0;     // groups loaded this frame
    u32 evicted = 0;         // groups dropped this frame to make room
    u32 waiting = 0;         // groups asked for but not loaded yet
    // Material textures (this frame, on the CPU).
    u32 textures = 0;              // live
    u64 texture_bytes = 0;         // on the GPU, their levels resident
    u64 texture_stream_bytes = 0;  // finer levels uploaded this frame
    u32 textures_changing = 0;     // waiting for or in a level change
    bool texture_feedback = false; // drawn pixels asked what detail they need this frame
    // The voxel world (this frame, on the CPU).
    u32 voxel_bricks = 0;         // in the GPU pool
    u32 voxel_capacity = 0;       // the pool's size, bricks
    u32 voxel_pending = 0;        // waiting to be built
    u32 voxel_built = 0;          // built this frame
    u32 voxel_missing = 0;        // bricks that did not fit in the pool (built as room frees up)
    bool voxel_overflow = false;  // voxel_missing > 0: the pool is full
    float voxel_cpu_ms = 0.0f;    // voxel work this frame
    u32 voxel_rebuilds = 0;       // whole windows rebuilt (too many changes at once, a new stand-in radius), ever
    u32 voxel_waiting = 0;        // of voxel_pending: bricks waiting to be built
    u32 voxel_building = 0;       // of voxel_pending: bricks under way (handed to the workers, being built, or built and not yet in the pool)
    u32 voxel_changes = 0;        // of voxel_pending: changes not yet turned into bricks
    u32 voxel_marked = 0;         // bricks marked to be built this frame
    u32 voxel_owed = 0;           // of voxel_changes: instances that may have changed, waiting to be compared
    u32 voxel_looks = 0;          // instances compared this frame
    // Where voxel_cpu_ms went: the windows following the camera, taking in the scene's changes,
    // finding bricks, and bricks (placing, uploading, starting, building); and the bricks the
    // main thread began itself this frame.
    float voxel_shift_ms = 0.0f;
    float voxel_changes_ms = 0.0f;
    float voxel_find_ms = 0.0f;
    float voxel_bricks_ms = 0.0f;
    u32 voxel_begun_here = 0;
    u32 voxel_begun_rescued = 0; // of those, taken with the workers standing still 30 frames
    u32 voxel_partial = 0;       // placed built without meshes streaming dropped (built again whole)
    // Of voxel_cpu_ms, what the main thread spent not running (waiting, or kept off its core),
    // and what passed while it handed bricks to the worker threads.
    float voxel_stalled_ms = 0.0f;
    float voxel_handoff_ms = 0.0f;
    // The far field (this frame, on the CPU).
    bool far_field = false; // on this frame
    u32 far_culled = 0;     // instances left to the voxel world
    u32 cells_whole = 0;    // cells drawn whole (each wholly within the far field's distance), not one by one
    u32 cells_past = 0;     // cells wholly past it, each instance asked only whether the voxel world holds it
    u32 cells_held = 0;     // of those, cells the voxel world held whole (asked once, not instance by instance)
    u32 cells_split = 0;    // cells across the far field's distance, looked at by square (CellLook::squares)
    u32 cells_looked = 0;   // cells whose instances were looked over afresh (new or changed cells, or their meshes made again: not those that only moved in the list)
    u32 cells_renewed = 0;  // cells changed in part (a ground tile made finer or coarser, a piece that moves), made new from what changed alone
    // Sun shadows (this frame, on the CPU; requests are a few frames old).
    bool shadows = false;     // on this frame
    u32 shadow_pages = 0;     // pages with room in the pool
    u32 shadow_capacity = 0;  // the pool, pages
    u32 shadow_drawn = 0;     // pages drawn this frame
    u32 shadow_swayed = 0;    // of them, drawn again for what sways on them (RenderSettings::wind_shadow_pages_per_frame)
    u32 shadow_giant = 0;     // of them, under a giant that moved, past the budget (RenderSettings::giant_shadow_pages_per_frame)
    // A sun step under way: the view before it is still held (shown first until the new one is
    // whole, then faded from), and how much of the new one shows (1 with no step under way).
    bool shadow_previous = false;
    float shadow_current_weight = 1.0f;
    // Big skinned casters (giants) whose shadows were tracked joint by joint this frame, and
    // the joints of them that moved enough to dirty the finest pages under them.
    u32 shadow_skin_tracked = 0;
    u32 shadow_skin_moved = 0;
    float shadow_soft_reach = 0.0f; // the widest soft edge this frame, metres (k_shadow_soft_least; more under a giant)
    u32 shadow_waiting = 0;   // pages asked for or changed, not drawn yet
    u32 shadow_behind = 0;    // of them, never drawn or changed over 30 frames ago (ShadowStats::behind)
    u32 shadow_missing = 0;   // pages asked for that found no room
    u32 shadow_draws = 0;     // raster passes for them (one per level with pages to draw, two with cut-out materials)
    // Global illumination (this frame, on the CPU).
    bool gi = false;      // on this frame
    u32 gi_lit = 0;       // voxel bricks lit this frame
    u32 gi_cleared = 0;   // bricks new in the pool, cleared to wait for their light
    u32 gi_waiting = 0;   // new or rebuilt bricks not lit yet
    u32 gi_allowed = 0;   // bricks it was allowed this frame (gi_bricks_per_frame, held to gi_ms_per_frame)
    float gi_ms_per_brick = 0.0f; // the "gi" pass's GPU time a brick lit adds, as measured lately (0: not yet)
    float gi_fixed_ms = 0.0f;     // ...and its time however few are lit (0: not fitted yet)
    // Reflections (this frame).
    bool reflections = false;        // voxel cones on
    bool screen_reflections = false; // screen-space rays on
    bool glossy_reflections = false; // ...blurred by roughness (glossy_reflections)
    bool glass_back_walls = false;   // glass's last surfaces drawn as well (glass_back_walls, with glass in view)
    bool planar_reflection = false;  // a reflector's mirrored view drawn
    u32 planar_reflector = 0;        // which of FrameInput::reflectors, its glass panes' joined by plane first (when drawn; past them: a sea, of those the camera is over, in FrameInput::seas' order)
    bool planar_water = false;       // the view drawn is water's surface's
    bool air_light = false;          // the light in the air (light shafts, lamps in fog) worked out
    bool ambient_occlusion = false;  // GTAO on
    bool near_light = false;         // the near light gathered and added (RenderSettings::near_light)
    bool half_size_bounce = false;   // bounce light worked out at half size (RenderSettings::half_size_bounce)
    bool glass_film_pass = false;    // and frosted or snowed on glass's film likewise, in a pass before its own
    bool sun_pass = false;           // sun shadows looked up, in their own pass before shading (lit views with shadows, or with open_pass)
    bool people_pass = false;        // skin, eyes or hair cards in the view: where they may be is shaded by a shader of its own, which the rest goes without
    u32 people_pixels = 0;           // the part of the screen that shader has
    bool open_pass = false;          // that pass also found how open to the sky each surface stands (rain, snow or blown sand lies, something may shelter)
    bool edge_pass = false;          // with multisampling: edge pixels' other surfaces listed and shaded in their own pass, one to a GPU lane ("edge surfaces" in the timings), and mixed in by shading
    u32 edge_room = 0;               // the surfaces it has room to list (near its end each pixel's largest other alone; past it none: jagged there)
    bool contact_shadows = false;    // the sun's contact shadows marched
    bool subsurface_scattering = false; // skin's light spread this frame
    u32 occluders = 0;               // characters' capsules shading the light round them
    // The sky (this frame).
    bool sky = false;           // the atmosphere drawn
    bool physical_sky = false;  // with light scattered many times, the air over the view and the sky's ambient light
    // Exposure and bloom (this frame).
    bool auto_exposure = false;   // the scene's brightness measured this frame
    float exposure = 0.0f;        // the light's multiplier before tone mapping (Lighting::exposure included)
    float scene_stops = 0.0f;     // the brightness auto exposure last read (log2 of the light, before exposure)
    float bright_stops = 0.0f;    // and of the view's bright part (its 90th to 98th pixels of a hundred), by day; no number: not read
    float outside_stops = 0.0f;   // about how bright open ground is in this light (exposure.h); -infinity: no light
    bool exposure_measured = false; // a measurement has been read back (scene_stops holds it)
    // That measurement's counts: lit pixels by brightness, 64 bins (bin 0: black; bins 1 to 63 even in stops from
    // -16 to 8, exposure.h). For tuning the metering from a script; all 0 before the first.
    std::array<u32, 64> exposure_bins{};
    bool bloom = false;
    bool local_exposure = false; // bright and dark places in the view each brought towards middle grey
    // HDR output (this frame): drawn into an HDR10 target, with the peak
    // and paper white used (nits).
    bool hdr = false;
    float hdr_peak_nits = 0.0f;
    float hdr_paper_white_nits = 0.0f;
    bool clouds = false;        // clouds marched
    bool cloud_shadows = false; // and their shadows cast
    bool lightning = false;     // a bolt to the ground lit this frame
    bool falling = false;       // rain or snow drawn falling
    bool wet_surfaces = false;  // wet or snowy surfaces
    bool lens = false;          // the weather drawn on the camera's lens (FrameInput's lens_*)
    bool weather_cover = false; // the cover map made (sheltered places stay dry)
    bool air_shelter = false;   // how open the air is worked out (the weather's haze kept out of closed rooms)
    bool water_shore = false;   // the shore map read by shading this frame (the ground wet by the water)
    bool water_bed = false;     // the sea read the ground's heights this frame (its shoaling, its breakers)
    bool water_chop = false;    // the seas were drawn with the chop's fields this frame
    bool water_ripples = false; // the water was drawn with the ripples' fields this frame
    bool water_wakes = false;   // and with the waves of what moves in it
    bool water_sea_ice = false; // and its seas with ice on them (Sky::sea_ice, its pattern in)
    bool water_lips = false;    // the seas' breakers' lips' drawing was made (water_breakers, with the bed read; not from under water)
    u32 weather_cover_bodies = 0; // big bodies' capsules sheltering in it (k_cover_body_radius)
    u32 dust_puffs = 0;         // dust puffs drawn
    u32 foliage_kinds = 0;      // GPU foliage kinds grown this frame (their meshes ready)
    u32 foliage_ground_waiting = 0; // its ground tiles (heights, crush and masks) not uploaded yet
    u32 foliage_room = 0;       // RendererDesc::foliage_instances: the most it may grow a frame
    u32 foliage_grown = 0;      // instances grown (from the GPU a frame or two late; at most RendererDesc::foliage_instances)
    u32 foliage_wanted = 0;     // instances the kinds asked for: past foliage_grown, the rest were left out
    u32 assembly_plants = 0;    // plants drawn as their parts (from the GPU a frame or two late)
    u32 assembly_parts = 0;     // their parts drawn as instances (at most RendererDesc::assembly_instances)
    u32 assembly_wanted = 0;    // parts the plants near enough asked for: past assembly_parts, the farthest stayed far meshes
    float foliage_thin = 1.0f;  // the share of each kind's density grown: under 1 while it asks for more than there is room for
    u32 particles = 0;          // alive (the ring's span from the oldest alive to the newest)
    u32 particles_born = 0;     // born this frame
    u32 particles_dropped = 0;  // left out this frame: past the caps a frame, bad numbers or styles, too far
    u32 particles_cut = 0;      // alive ones gone early this frame: made way (past k_max_particles), or the camera went over 4 km from where they were kept
    bool particles_drawn = false; // their passes ran this frame (the lit view, the setting on, some alive)
    u32 particles_traced = 0;   // born this frame meeting the world (FrameInput::particle_world): paths traced
    u32 particles_hits = 0;     // where those met it (each a leg more: a bounce, or at rest)
    u32 particles_casts = 0;    // segments cast tracing them (k_max_particle_casts at most)
    u32 particles_untraced = 0; // born meeting nothing: the frame's casts were spent
    u32 hair_grooms = 0;          // grooms of hair drawn this frame
    u32 hair_strands = 0;         // their strands drawn (thinned by size on screen)
    u32 hair_segments = 0;        // and those strands' pieces (two triangles each, a pass)
    u32 hair_left_out = 0;        // draws not drawn: unknown or not yet uploaded grooms, bad numbers, past k_max_hair_draws or the frame's strands
    u32 hair_draws = 0;           // draw calls and dispatches the hair took
    // Skin relief (from the GPU, a frame or two late): refined triangles drawn, clusters drawn
    // as relief and left plain for want of room, and the budget step used (each 2^(1/2)
    // coarser on screen; 8: none: no relief drawn, none fitted, or too many candidates).
    u32 relief_triangles = 0;
    u32 relief_clusters = 0;
    u32 relief_plain = 0;
    u32 relief_step = 8;
    u32 lights = 0;             // local lights shaded this frame (in view, near enough)
    bool light_overflow = false; // too many: the furthest were left out of some clusters or of the frame
    u32 light_lamps = 0;         // lamps the lights stand for (far lamps merged: each counted)
    u32 lights_merged = 0;       // of the lights, far lamps merged into one (src/lights.h)
    u32 lights_hidden = 0;       // lights in the view left out as hidden behind walls (RenderSettings::light_occlusion)
    u32 lights_boxed = 0;        // lamps tested by the box their shadow says they light (lights part L7)
    u32 lights_box_hidden = 0;   // of them, hidden behind walls (counted in lights_hidden too)
    u32 lights_box_untried = 0;  // of them, shown untested: the binning's texel tests ran out
    u32 lamp_boxes_known = 0;    // lamps with every shadow face read back (a lit box)
    u32 lamp_faces_measured = 0; // faces drawn this frame for lamps' lit boxes alone (lamps without tiles)
    u64 lamp_faces_read = 0;     // shadow faces read back so far (all frames)
    u64 lamp_readings_refused = 0; // readings dropped as drawn before casters changed unseen (all frames)
    u64 lamp_box_forgets = 0;    // times every lit box was dropped (everything changed, a setting; all frames)
    u32 local_shadows = 0;        // lights shaded with shadows this frame
    u32 local_shadow_drawn = 0;   // shadow tile faces drawn this frame
    u32 local_shadow_culls = 0;   // GPU cullings they took (one per light: its faces share it)
    u32 local_shadow_waiting = 0; // faces of shadowed lights not drawn yet, or to draw again
    u32 local_shadow_tiles = 0;   // tiles in use (of RendererDesc::local_shadow_tiles; quarters rounded up)
    u32 local_shadow_small = 0;   // of the lights shaded with shadows, those on small tiles
    u32 local_shadow_no_room = 0; // lights that cast but found no tiles this frame (the furthest)
    u32 glowing = 0;              // instances that glow (RenderSettings::glow_light and global illumination on)
    u32 glow_lights = 0;          // the lights made of them for the voxel world this frame
    u32 gi_lamps = 0;             // lamps lighting the voxel bricks lit this frame (global illumination)
    u32 gi_bodies = 0;            // characters' capsules taken by the voxel bricks lit this frame (gi_characters)
    bool glass = false;           // glass drawn this frame (an instance of it with its bounds in the view, hidden or not)
    u32 water_triangles = 0;      // water triangles drawn (in view or not: the GPU clips them)
    bool water_overflow = false;  // past k_max_water_vertices or _triangles: some left out
    u32 water_dropped = 0;        // triangles left out for bad indices or numbers
    bool water_line = false;      // the waterline was drawn across the lens (RenderSettings::water_line)
    bool underwater = false;      // some of the view was under water (FrameInput::underwater)
    u32 water_sim_steps = 0;      // steps the water that moves took this frame (FrameInput::water_sim)
    u32 water_sim_cells = 0;      // its window's cells (0: none started)
    bool water_sim_behind = false; // it needed more than max_steps: it runs slower than real time
    u32 skinned_meshes = 0;     // skinned meshes added (live)
    u32 posed = 0;              // of them, posed on the GPU this frame (a new pose, or just loaded)
    u32 posed_clusters = 0;     // clusters the pose pass went over (shown depths only; hidden groups among them skipped)
};

// What the voxel world holds at a point, on one clipmap level
// (Renderer::probe_voxels): "outside" its window, "building" (not built
// yet: the next coarser level stands in), "empty" or "solid".
struct VoxelProbeLevel {
    u32 level = 0;
    double voxel_size = 0.0; // metres
    const char* state = "outside";
};

struct RendererDesc {
    // GPU memory for streamed cluster geometry. Every mesh's coarsest level
    // must fit; more keeps more detail around.
    u64 geometry_pool_bytes = 256ull << 20;
    // At most this much is loaded per frame (the rest waits a frame).
    u64 stream_bytes_per_frame = 32ull << 20;
    // Finer texture levels uploaded per frame (Renderer::stream_texture;
    // at least a row of blocks while any wait), and textures made per frame
    // for level changes (each a new GPU resource, into which the levels it
    // keeps are copied on the GPU: copies not counted in the bytes).
    u64 texture_stream_bytes_per_frame = 8ull << 20;
    u32 texture_changes_per_frame = 8;
    // Painted terrain tiles uploaded per frame (Renderer::set_terrain_paint;
    // at least one while any wait).
    u64 terrain_paint_bytes_per_frame = 8ull << 20;
    // GPU foliage: instances it may grow a frame (64 bytes each, with the
    // scene's; 0: none), and its ground's heights and crush uploaded per
    // frame (set_foliage_heights, set_foliage_crush; at least one tile of
    // each while any wait). 2^19 (32 MiB of instances; with the store's headroom and the
    // cull queues sized for them about 120 MiB of GPU memory): a meadow 0.25 m apart out to
    // 256 m grows about 106,000 clumps on screen, which 2^16 thinned to
    // little over half; with 24- to 48-blade clumps that is millions of
    // blades for about a millisecond on a fast GPU.
    u32 foliage_instances = 1u << 19;
    // Assemblies: room for the parts of plants drawn near as theirs (64 bytes each, after the
    // scene's instances; 0: always far meshes). 2^18 (16 MiB): about 130 broadleaf trees of the
    // sandbox's assembly kind as parts (wood and leaves), the nearest first.
    u32 assembly_instances = 1u << 18;
    u64 foliage_ground_bytes_per_frame = 2ull << 20;
    // GPU culling's lists as they start (8 bytes an item; each of the view's, the shadows' and the
    // mirror's): two queues of (instance, node) items, and the clusters drawn. The view's grow by what
    // is asked of them, but the count is frames late: a bare view turned to more than this misses what
    // is over for those frames. (10,000 maples from above asked for 3.3 million clusters before far
    // leaves were packed into fewer, build_piece_clusters.)
    u32 cull_queue_items = 1u << 19;
    u32 cull_visible_clusters = 1u << 21;
    // The voxel world: its levels, and GPU memory for its bricks (2176
    // bytes each, and 4 KiB more each for their light). 0: by the GPU's own
    // memory (voxel_bricks_for): 32768 (68 MiB) under 10 GiB, 49152 under
    // 20 GiB, 65536 from there (a city of towers full of rooms wants ~48,000
    // round the camera: the rest wait, a coarser level standing in).
    voxel::ClipmapDesc voxel_clipmap{};
    u32 voxel_bricks = 0;
    // Sun shadow pages of 128 x 128 depths (64 KiB each; the default is
    // 128 MiB), made on the first frame with shadows. Room for two views
    // of what is on screen: when the sun steps, the pages in use are held
    // as the previous view while as many are drawn for the new one (a
    // town at noon uses about 700; with 1024 each step of a running clock
    // ran the pool dry and coarse pages showed for a moment).
    u32 shadow_pages = 2048;
    // Of them, 27 are kept about the camera on three coarse levels whether
    // anything on screen uses them or not (ShadowDesc::cover), so ground
    // that comes into view (a turn of the head just after the sun stepped)
    // has a coarse shadow until its own pages arrive, never none. Off:
    // only what shading asks for (tests that count pages).
    bool shadow_cover = true;
    // Multisampling's edge surfaces a frame has room for (RenderStats::edge_room; 12 bytes each).
    // 0: one a pixel up to 4.2 million, half the pixels above that (4K and more; a wood there lists one in three).
    u32 edge_surfaces = 0;
    // Local lights' shadow tiles of 256 x 256 depths (256 KiB each; the
    // default is 48 MiB): a spot light takes one, a point light six; one
    // far from the camera (6 of its ranges) a quarter of that. Made on the
    // first frame with a shadowed light.
    u32 local_shadow_tiles = 192;
    // Skin relief's refined triangles a frame (RenderSettings::skin_relief),
    // 4096 to 2^20: 12 bytes each, made at init. Past what the view's skin
    // takes at full detail, every edge is cut coarser alike.
    u32 relief_triangles = 1u << 18;
    // The renderer's pipelines, made at init (Device::create_pipelines): the threads (0: by the
    // processor) and what is told how far they are. A PC's first start has the graphics driver
    // compile them all, which can take a minute: draw a bar. Returning false stops it: create()
    // then returns null, with no error logged.
    u32 pipeline_threads = 0;
    std::function<bool(const rhi::PipelineProgress&)> progress;
};

// Where render()'s CPU time goes (Renderer::last_cpu_ms), for finding what
// makes a slow frame.
enum class CpuSection : u8 {
    cells,       // which cells changed
    streaming,   // geometry and texture streaming
    voxels,      // the voxel world's updates (voxel_ms_per_frame)
    gi_plan,     // which bricks to light
    instances,   // which instances to draw
    shadow_plan, // shadow pages to draw
    store,       // the GPU instance store
    tables,      // frame constants, materials, decals, the mesh table
    light,       // voxel levels and lighting the voxel world
    culling,     // culling and raster
    shadows,     // drawing shadow pages
    sky,         // sky, cloud shadows, clouds
    shading,     // shading, reflections, anti-aliasing
    particles,   // particles born and sent to the GPU
    count
};
inline constexpr std::array<const char*, static_cast<usize>(CpuSection::count)> k_cpu_section_names = {
    "cells", "streaming", "voxels", "gi_plan", "instances", "shadow_plan", "store",
    "tables", "light",     "culling", "shadows", "sky",       "shading", "particles"};
using CpuSectionMs = std::array<float, static_cast<usize>(CpuSection::count)>;

// A mesh ready to be added (Renderer::prepare_mesh).
struct PreparedMesh;

// A ball in the world round what one joint of a posed skinned mesh's instance
// moves (radius < 0: none): what a big character's shadows are tracked by,
// so a giant moving an arm draws again the pages under the arm, not under
// all of her (src/skin_lod.h).
struct SkinBall {
    DVec3 centre{};
    double radius = -1.0;
    double reach = 0.0;   // its sphere's radius in bind space, with what morph targets add
    double stretch = 0.0; // the most `turn` stretches a length (radius = reach * stretch)
    double turn[9] = {};  // the joint's 3x3 as the instance sizes and turns it, row by row
    double drift = 0.0;   // kept ones: what morph targets moved since it was taken, bind space
};
// A skinned mesh whose ball in the world is at least this many metres in radius (a
// character over about 8 m tall), drawn once in a frame, with no more joints than
// k_skin_ball_joints, has its shadows tracked joint by joint; smaller ones (a crowd) and
// cloth of many points by one box each, as cheap as it was.
inline constexpr double k_skin_ball_radius = 4.0;
inline constexpr u32 k_skin_ball_joints = 512;
// The sun's soft shadow edges are no wider than k_shadow_soft_least metres, which is all
// that towers and trees need and keeps the search for casters near. Under the frame's
// largest skinned instance, if it is tall enough to cast a wider one (the ball round it,
// twice its radius times the sun's width), edges cast from far above are as wide as that,
// up to k_shadow_soft_most (shadow_pages.slang has the same two): a giant's shadow is
// sharp at her feet and metres soft from her shoulders. Elsewhere nothing changes.
inline constexpr float k_shadow_soft_least = 0.5f;
inline constexpr float k_shadow_soft_most = 4.0f;
inline constexpr float k_sun_width = 0.0093f; // the tangent of the angle the sun spans
// The widest edge for a frame whose largest skinned instance's ball has `radius` metres, at
// RenderSettings::shadow_softness `softness`.
constexpr float shadow_soft_reach(double radius, float softness) {
    const double wide = 2.0 * radius * static_cast<double>(k_sun_width) *
                        static_cast<double>(softness < 0.0f ? 0.0f : softness > 4.0f ? 4.0f : softness);
    return wide > static_cast<double>(k_shadow_soft_least)
               ? (wide < static_cast<double>(k_shadow_soft_most) ? static_cast<float>(wide) : k_shadow_soft_most)
               : k_shadow_soft_least;
}
// The sun's shadow levels are followed in tiers of this many levels (the last tier takes the
// rest), each with its own kept balls: a joint dirties a tier's pages once it is half a texel
// of the tier's finest level from where that tier last saw it (so a page is never more than
// a texel of that level behind her: drawn within half of the kept place, she within half of
// it the other way). So the pages by her foot
// (millimetres a texel) follow every move, and the coarse ones seen from a kilometre off
// are not drawn again for a move a tenth of their texel. Lamps' tiles go by the first tier.
inline constexpr u32 k_skin_ball_tiers = 4;
inline constexpr u32 k_skin_ball_tier_levels = 3;
inline constexpr double k_skin_ball_slack_texels = 0.5;
// More boxes than this from one tier in a frame (two a joint that moved): one round them all;
// for lamps' tiles (each lamp is tried against each box), more than k_skin_ball_lamp_boxes.
inline constexpr u32 k_skin_ball_boxes = 256;
inline constexpr u32 k_skin_ball_lamp_boxes = 32;
// RendererDesc::voxel_bricks when 0: by the GPU's dedicated memory (bytes; 0: unknown).
u32 voxel_bricks_for(u64 video_memory);

// The picture's look as the image's last pass takes it (RenderSettings'
// grade_*, vignette and film_grain, kept in range): for the renderer, and
// for tests and tools that want the numbers.
struct PictureLook {
    float balance[3] = {1.0f, 1.0f, 1.0f}; // times the light before the tone mapper
    float lift[3] = {0.0f, 0.0f, 0.0f};
    float inverse_gamma[3] = {1.0f, 1.0f, 1.0f};
    float gain[3] = {1.0f, 1.0f, 1.0f};
    float vignette = 0.0f, vignette_start = 0.4f, grain = 0.0f;
    bool neutral = true; // nothing to do: the pass is as without it
};
PictureLook picture_look(const RenderSettings& settings);

// Local exposure as the image's last pass takes it (RenderSettings' local_exposure*, kept in 0 to 1):
// on only in lit views and with something to do.
struct LocalExposure {
    bool on = false;
    float highlights = 0.0f; // of each stop a place is over middle grey, how much is taken back
    float shadows = 0.0f;    // of each stop under it, how much is given
};
LocalExposure local_exposure(const RenderSettings& settings);

// The colour-blind filter as the image's last pass takes it: bits 6 and 7
// of its flags the kind, bits 8 to 15 the strength in 255ths (0: no filter).
u32 colour_filter_bits(const RenderSettings& settings);

// A culling list's next room (items, a power of two) when it has `has` and a frame `asked` for so many:
// at once all it takes, and before it is full (past three quarters), since what does not fit is not
// drawn and the count comes back frames late. At most `most`, never less than it has.
u32 culling_list_room(u32 has, u32 asked, u32 most);

// The same filter as a UI draw list takes it (rhi::UiDrawList::colour_filter:
// bits 0 and 1 the kind, bits 8 to 15 the strength in 255ths), for the
// game's HUD and menus drawn over that image: none wherever the image has
// none (a view that checks the light keeps its colours, and so does its UI).
u32 ui_colour_filter(const RenderSettings& settings);
// A shown colour (linear, 1 the paper white) as that pass's filter leaves
// it, and as eyes with `kind`'s deficiency see one: the shaders' numbers (colour_filter_by),
// for tests and tools.
Vec3 colour_filtered(const Vec3& shown, ColourFilter kind, float strength);
Vec3 colour_seen_by(const Vec3& shown, ColourFilter kind);

// Depth of field as its pass takes it (RenderSettings' dof_*, kept in
// range): the sharp band's near and far edge, the metres over which the
// blur comes in on each side, and its most as a radius in the picture's
// heights. `on`: there is something to blur.
struct FocusLook {
    float near_edge = 0.0f, far_edge = 0.0f; // metres from the camera
    float near_falloff = 1.0f, far_falloff = 1.0f;
    float radius = 0.0f; // of the picture's height
    bool on = false;
};
FocusLook focus_look(const RenderSettings& settings);
// How blurred a point `distance` metres off is: 0 sharp to 1 the most (as the pass works it out).
float focus_blur(const FocusLook& look, float distance);

class Renderer {
    struct ConstructKey {
        explicit ConstructKey() = default;
    };

public:
    // Null (and logs why) if a pipeline cannot be created.
    static std::unique_ptr<Renderer> create(rhi::Device& device, const RendererDesc& desc = {});
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    MeshId builtin(BuiltinMesh mesh) const;

    // Uploads a mesh; k_no_mesh if it is empty or the GPU is out of memory.
    // A removed mesh's id is handed out again, so callers must stop drawing
    // an id once they remove it (an instance left with it would draw
    // whatever mesh comes next). Safe mid-frame.
    MeshId add_mesh(geometry::ClusterMesh mesh);
    // The same in two steps, for big meshes made on worker threads (the
    // ground's relief tiles): prepare_mesh does everything that takes time
    // by the mesh's size (packing its clusters for the pool, its tables),
    // reads nothing of a renderer's and may run on any thread; add_mesh
    // then only makes its buffers (the size of its cluster tables, not of
    // its triangles). None, and k_no_mesh, for a mesh add_mesh refuses.
    // `top`: how high the thing it is a part of stands, where that is higher than its own highest
    // corner: sway bends by the height over the foot as a share of it, so a plant's stem, leaves
    // and flowers, each a mesh, bend as one only when they share it. Under 0: it hangs from its origin
    // and reaches that far down (a wire between two poles): with a material that sways it swings about
    // there (hang_offset), and its shadow keeps still.
    static std::shared_ptr<PreparedMesh> prepare_mesh(geometry::ClusterMesh mesh, float top = 0.0f);
    MeshId add_mesh(std::shared_ptr<PreparedMesh> prepared);
    // A skinned mesh (geometry::build_skinned_clusters, its original
    // triangles alone or with its levels of detail), with `joints` joints.
    // Each is its own copy, one per character: set_pose poses it on the GPU
    // (its vertices, and each cluster's culling sphere refit), and every
    // instance of it shows that pose. It shows the bind pose until posed.
    // With levels, it is drawn with LOD like any mesh: the LOD spheres stay
    // at bind, widened by how far the pose moves any vertex (from the
    // joints; errors stay the bind pose's), and only depths a view draws are
    // posed (the streamer's floor, aimed by the camera: finer ones show a
    // frame or a few after the camera, or shadows already drawing them,
    // first need them, coarser clusters standing in meanwhile). It is never left to the far field
    // and the voxel world does not hold it (no bounce light from it); it
    // casts shadows, its pages drawn again when the pose changes. k_no_mesh
    // when empty, not one weight per vertex, weights not summing to 255, a
    // weighted joint out of range, no joints or more than
    // k_max_skin_joints, or its clusters not depth by depth.
    // Its morph targets (mesh.morphs, at most geometry::k_max_morph_targets)
    // are added to its bind vertices and normals before skinning, by their
    // weights (set_pose; until then 0: the base shape, as a file's rest-pose
    // mesh is; callers apply MorphTarget::weight); refused when a delta
    // names a vertex out of range, twice, moves it past 1 km, or is not
    // finite.
    MeshId add_skinned_mesh(geometry::SkinnedClusterMesh mesh, u32 joints);
    // The pose for a skinned mesh's next frames: one matrix per joint, from
    // bind space to the mesh's space (anim::skin_matrices), a sphere around
    // the posed mesh in its space (anim::pose_bounds: without its morphs,
    // which widen it here by the most they move a vertex), and one weight
    // per morph target (empty: the weights it has; at most
    // k_max_morph_weight either way). False (and nothing changes) for a
    // mesh not skinned, the wrong counts, numbers that are not finite, a
    // weight past that, or a negative radius.
    bool set_pose(MeshId mesh, std::span<const Mat4> skin, const geometry::Sphere& bounds,
                  std::span<const float> morph_weights = {});
    // A skinned mesh's own wetness. From its first set_wetness on, the mesh is wet and snowed on by
    // what is said here alone, not by the ground's weather about it nor by wet decals. The clock
    // everything dries by is set_wet_clock's (seconds of play, never back).
    // soak: what of it is under water as it is posed in the next frame drawn (each vertex keeps
    // when, and how far under: it stays wet there however it moves after). False for a mesh not
    // skinned, or numbers that are not finite. forget_wetness: as it was before (the weather's again).
    void set_wet_clock(double seconds);
    bool set_wetness(MeshId mesh, const Wetness& wetness);
    bool soak(MeshId mesh, const WaterOver& water);
    void forget_wetness(MeshId mesh);
    // Whether water ever touched it (and its marks are kept), and how many were marked last frame.
    bool soaked(MeshId mesh) const;
    // What a soak goes through: a skinned mesh's vertices, every level of detail's (0 for any other id).
    u32 soak_vertices(MeshId mesh) const;
    // Whether the mesh has a wetness of its own now (a copy made anew under an old id has none).
    bool own_wetness(MeshId mesh) const;
    // Its size at bind, mesh units (WaterOver::size, times the scale).
    float soak_size(MeshId mesh) const;
    u32 soaks() const { return m_soaks; }
    // A skinned mesh's morph targets (0 for any other id).
    u32 morph_targets(MeshId mesh) const;
    // Another copy of a skinned mesh, with its own pose (bind until posed),
    // sharing the original's geometry: its CPU clusters, streamed layout,
    // LOD tree and skin source (only its pose, cluster bounds, residency
    // and place in the geometry pool are its own). A crowd of one character
    // costs its geometry once. The original may be removed before its
    // copies. k_no_mesh when `of` is not a skinned mesh.
    MeshId add_skinned_copy(MeshId of);
    bool skinned(MeshId mesh) const;
    // Built-in meshes stay. Unknown or removed ids are ignored.
    void remove_mesh(MeshId mesh);
    // Assemblies (geometry/assembly.h): `far`, a mesh added already (the plant's merged far mesh,
    // geometry::assembly_far_mesh, made with `far_error` metres), is drawn near the camera as
    // `parts` instead, each an instance of its mesh placed in the plant's space, with the plant's
    // material: on the GPU each frame (RenderSettings::assemblies), where the far mesh would show
    // more than the LOD threshold in pixels and the plant is in view, the nearest first while
    // RendererDesc::assembly_instances lasts. Shadows and mirrors see what the frame drew. False
    // (nothing changed) for an unknown, removed or skinned `far`, a part mesh that is not a plain
    // mesh, more than geometry::k_max_assembly_placements parts, or a bad number. Set again to
    // change; an empty `parts` or remove_assembly (and removing `far`) makes it a mesh again.
    bool set_assembly(MeshId far, std::span<const AssemblyPart> parts, float far_error);
    void remove_assembly(MeshId far);
    bool is_assembly(MeshId far) const;
    // Removes `mesh`, whose instances draw `with` from this frame on: the same surface to well
    // within what shows from where it is seen (a far terrain tile built from fewer or more of
    // its height samples). The voxel world and the sun's shadow pages keep what they made of
    // the old one, where remove_mesh and another mesh on the instance would have its bricks
    // built and its pages drawn again; whatever they build next is from `with`. Each instance
    // of `mesh` must be given `with` in the same frame, placed the same. As remove_mesh when
    // `with` is no live mesh.
    void replace_mesh(MeshId mesh, MeshId with);
    // Uploads a sampled texture for materials (texture::Cooked's desc and
    // contents: any format rhi samples, mips and all); k_no_texture (logged)
    // if rhi refuses it or it is an array. Call it, like remove_texture, from
    // the thread that calls render(), between frames or inside one (but not
    // while render() runs).
    TextureId add_texture(const rhi::TextureDesc& desc, std::span<const u8> contents);
    // A streamed texture: `desc` is the whole texture, `contents` its levels
    // from `first_mip` down (up to coarsest_first_mip), as rhi lays them out
    // (texture_from_mip's contents).
    TextureId add_texture(const rhi::TextureDesc& desc, std::span<const u8> contents, u32 first_mip);
    // Brings a texture's finer levels: `levels` holds those from
    // `first_mip` to the one above its first resident level, packed as in
    // the whole texture's contents. render() makes a texture of them that
    // takes the resident levels over on the GPU and uploads the new ones a
    // row of blocks at a time under texture_stream_bytes_per_frame, oldest
    // change first; the texture draws what it had until it is whole, then
    // the new one. False (logged, nothing changes) for an unknown id, a
    // level not finer, or the wrong size. A change under way is replaced.
    bool stream_texture(TextureId texture, u32 first_mip, std::vector<u8> levels);
    // Drops a texture's levels finer than `first_mip` (no upload: the rest
    // are copied on the GPU at the next render()); a finer change under way
    // is given up (the first resident level itself: only that). False for
    // an unknown id, a level finer than its first resident one, or past
    // coarsest_first_mip.
    bool trim_texture(TextureId texture, u32 first_mip);
    std::optional<TextureResidency> texture_residency(TextureId texture) const;
    // Unknown or removed ids are ignored. Frames in flight finish with it;
    // its id then never resolves again (until its slot's generations wrap,
    // after 4094 reuses).
    void remove_texture(TextureId texture);

    // Hair: a groom kept for drawing (its first k_max_groom_strands
    // strands). Its data goes to the GPU over the next frames, under
    // groom_bytes_per_frame; until then it is not drawn (groom_ready).
    // k_no_groom (logged) for a groom with no strands or with a
    // groom_problem, or past k_max_grooms.
    GroomId add_groom(const geometry::Groom& groom);
    // The same in two halves, for large grooms (packing 200,000 strands
    // takes tens of milliseconds): prepare_groom on any thread, then
    // add_groom on the renderer's, which takes the packed data out of
    // `prepared` (adding it again adds nothing: k_no_groom).
    static std::shared_ptr<PreparedGroom> prepare_groom(const geometry::Groom& groom);
    GroomId add_groom(PreparedGroom& prepared);
    void remove_groom(GroomId groom);
    bool groom_ready(GroomId groom) const;
    static constexpr u32 groom_bytes_per_frame = 4u << 20;

    // Painted terrain layers: the ground is tiles `tile_size` metres square
    // from the origin on x and z, `samples` a side (tile_size / samples
    // apart, sample (0, 0) at the tile's corner; between a tile's last and
    // the next tile's first, both blend). A change of grid drops all paint.
    void set_terrain_paint_grid(double tile_size, u32 samples);
    // A tile's painted weights: samples^2 * k_terrain_paint_channels bytes,
    // sample (i, j) layer L at (j * samples + i) * 8 + L - 1; empty removes
    // it. Each painted layer covers the ones before it where its weight is
    // above its bands' coverage (the larger counts). Uploaded in render()
    // under terrain_paint_bytes_per_frame (a tile draws its old weights, or
    // none, until then). False (nothing changes) for the wrong size or
    // before a grid is set. From the thread that calls render().
    bool set_terrain_paint(i32 tile_x, i32 tile_z, std::vector<u8> weights);
    // The same from weights that stay the caller's (not empty): copied into
    // a buffer kept from a tile uploaded before, so tiles sent every frame
    // allocate nothing.
    bool copy_terrain_paint(i32 tile_x, i32 tile_z, std::span<const u8> weights);
    void clear_terrain_paint();
    // GPU foliage's ground (FoliageKind): heights on the same grid as the
    // terrain (tiles `tile_size` metres square, `samples` a side, sample
    // (0, 0) at the corner; between a tile's last sample and the next
    // tile's first, both blend), and what stomps did there
    // (k_foliage_crush_side^2 texels a tile, a quarter of tile_size / 64
    // apart for 64 m tiles, texel (i, j) at row j). Give the tiles about
    // the camera within the kinds' reach, and take away those left behind
    // (an empty vector removes); a tile without heights grows nothing, one
    // without crush grows all standing. A change of grid drops both. False
    // (nothing changes) for the wrong size or before a grid is set.
    // Uploaded in render() under foliage_ground_bytes_per_frame.
    void set_foliage_ground_grid(double tile_size, u32 samples);
    bool set_foliage_heights(i32 tile_x, i32 tile_z, std::vector<float> heights);
    bool set_foliage_crush(i32 tile_x, i32 tile_z, std::span<const u32> texels);
    // Where masked kinds (FoliageKind::mask) may grow: k_foliage_mask_side^2 texels a tile (texel
    // (i, j) at row j, its centre standing for it), bit b set where the kind of mask b grows. Kept
    // like the heights (empty removes); a masked kind grows nothing on a tile without one.
    bool set_foliage_mask(i32 tile_x, i32 tile_z, std::vector<u16> texels);
    void clear_foliage_ground();
    usize foliage_ground_waiting() const;
    usize terrain_paint_tiles() const;   // painted, uploaded or not
    usize terrain_paint_waiting() const; // not uploaded yet
    // The whole texture's description (all its levels, resident or not);
    // null for an unknown or removed id; valid until it is removed.
    const rhi::TextureDesc* texture(TextureId texture) const;
    // Its coarsest level is loaded, so instances of it draw (a mesh added
    // this frame may take a frame or more under a busy streaming budget).
    bool mesh_ready(MeshId mesh) const;

    // Far tiles (see FarTile): `set` adds each or puts it in place of the
    // one held for its key (one with no column over the ground removes it),
    // `removed` lets those go. Kept until changed (not a frame's: tiles
    // come and go a few at a time as the camera moves). Outside a frame.
    // The voxels under each are built again on worker threads, within the
    // voxel world's budget. Kept packed (a height to the centimetre and
    // up to 655 m, a colour to 8 bits a channel, the grounds of one tile
    // within 3 km of each other: about 0.6 KB a tile). Returns how many
    // of `set` were left out (k_max_far_tiles held).
    u32 set_far_tiles(std::span<const FarTile> set, std::span<const FarTileKey> removed);
    void clear_far_tiles();
    u32 far_tiles() const;
    // Null for an unknown or removed id.
    const geometry::ClusterMesh* mesh(MeshId mesh) const;
    // The same, held for as long as it is wanted (by a worker, past its removal here).
    std::shared_ptr<const geometry::ClusterMesh> shared_mesh(MeshId mesh) const;
    float mesh_top(MeshId mesh) const; // the height it bends in the wind by (prepare_mesh's `top`; under 0: it hangs); 0: no such mesh

    // Records the frame into `target`: an rgba8_srgb render target (the
    // swap chain's back buffer or an offscreen image). Clears it to the
    // background first. Instances with an unknown mesh are skipped.
    void render(rhi::CommandList& cmd, rhi::TextureHandle target, const FrameInput& frame);

    // Inside a frame: `picture` (rgba8_srgb, sampled, already drawn: one larger than the screen, being
    // taken) averaged down over all of `target`, on an HDR10 one its white at `paper_white_nits`.
    void show_picture(rhi::CommandList& cmd, rhi::TextureHandle picture, rhi::TextureHandle target, float paper_white_nits);
    const RenderStats& last_stats() const { return m_stats; }
    // Bytes of GPU memory in what is sized by the frame last drawn (its images and depth pyramid,
    // supersampling's and multisampling's in them): a frame of four times the pixels takes four times as much.
    u64 target_bytes() const;
    // And as much for a target of `width` x `height`, everything else as last drawn (0: nothing drawn yet).
    u64 target_bytes(u32 width, u32 height) const;
    // What it holds now, for finding leaks (the editor's take_snapshot):
    // meshes added and not removed (their geometry is in the shared cluster
    // pool, which no GPU buffer row shows), skinned meshes (copies too), textures.
    struct LiveCounts {
        u32 meshes = 0;
        u32 skinned = 0;
        u32 textures = 0;
    };
    LiveCounts live_counts() const;
    // The moving water's surface the GPU is done with (WaterSimSurface): false
    // when there is none from the last few frames (or no GPU: nothing runs).
    // Fills `out`'s vectors (no allocation once they are as big).
    bool water_sim_surface(WaterSimSurface& out) const;
    // The last frame's instances drawn as meshes (into its FrameInput::instances, in order) and, per
    // instance, whether it cast sun shadows (tests and tools).
    std::span<const u32> drawn_instances() const { return m_valid; }
    std::span<const u8> casting_instances() const { return m_casts; }
    // The particles' records on the GPU (src/particles.h; tests read it back).
    rhi::BufferHandle particle_ring() const { return m_particle_ring; }
    // The last render()'s CPU milliseconds by section.
    const CpuSectionMs& last_cpu_ms() const { return m_cpu_ms; }
    // The voxel world at a world position, finest level first.
    std::vector<VoxelProbeLevel> probe_voxels(const DVec3& position) const;
    // The sun's shadow pages (src/shadow_pages.h; tests and tools).
    ShadowPages& shadow_pages() { return *m_shadows; }
    // The streamer of mesh detail (src/streaming.h; tests).
    GeometryStreamer& geometry_streamer() { return *m_streamer; }
    // GPU culling: reads the newest GPU counts now. Only after
    // Device::wait_idle (tests, screenshots), outside a frame.
    void read_gpu_stats();

    // The matrix that takes camera-relative positions to clip space.
    static Mat4 view_projection(const View& view, float aspect);

    // Use create(); public only for make_unique.
    Renderer(ConstructKey, rhi::Device& device, const RendererDesc& desc);

private:
    // What a skinned mesh's pose pass and LOD need of its geometry: the same
    // for every copy (shared).
    struct SkinShape {
        // Per joint, 4 floats: the bind-space sphere around the vertices it
        // moves (radius < 0: none). How far a pose moves any vertex from
        // bind follows from them (set_pose): LOD spheres, at bind, widen by
        // that, so the cut stays whole and is never coarser where things
        // went (errors stay the bind pose's: skin_lod.h pose_reach).
        std::vector<float> joint_spheres;
        // Per depth, plus the end: the first cluster of that depth (clusters
        // come depth by depth), so the pass poses only shown depths; and the
        // runs of clusters of terminal groups (first, end, finest depth in
        // it), posed too where finer than the floor.
        std::vector<u32> depth_first;
        std::vector<std::array<u32, 3>> terminal_runs;
        // Per depth: around its non-terminal groups (skin_lod.h
        // depth_bounds), for the camera's aim.
        std::vector<geometry::LodBounds> depth_lod;
        // Per morph target: the most it moves a bind vertex at weight 1.
        std::vector<float> morph_max;
        // Per morph target: the joints weighing on the vertices it moves, as lists one after
        // another (target t's are morph_joints[morph_joints_first[t]] to [.. t + 1]): whose
        // balls its weight widens, and moves when it changes (track_skin_shadows). Made, as
        // `beside` is, only for meshes of no more than k_skin_ball_joints joints.
        std::vector<u32> morph_joints_first;
        std::vector<u32> morph_joints;
        // Which joints share triangles (skin_lod.h joints_beside): joint j's neighbours are
        // beside[beside_first[j]] to beside[beside_first[j + 1]].
        std::vector<u32> beside_first;
        std::vector<u32> beside;
    };
    // A skinned mesh's pose and its source on the GPU.
    struct Skin {
        rhi::BufferHandle source;     // gpu::SkinVertex each, cluster after cluster
        u32 joints = 0;
        std::vector<float> matrices;  // 12 per joint (3 rows of the 3x4): the pose to draw
        std::vector<float> morph_weights; // per morph target: the pose to draw
        rhi::BufferHandle morph_ranges;  // per source vertex: gpu::MorphRange (only where a target moves something)
        rhi::BufferHandle morph_entries; // gpu::MorphEntry, vertex by vertex
        geometry::Sphere bounds;      // around the pose, in the mesh's space
        u64 version = 1;              // of the pose (set_pose)
        u64 posed = 0;                // the version in the pool; 0: none yet
        geometry::Sphere posed_bounds; // bounds of the pose in the pool (culling and shadows use these)
        float reach = 0.0f;        // of the pose to draw
        float posed_reach = 0.0f;  // of the pose in the pool
        u32 posed_shown = 0;       // the streamer's shown_version the pool's pose covers
        std::shared_ptr<const SkinShape> shape; // the file's, shared by copies
        // Where its instances were when their shadows were last drawn
        // (world box), and with which pose: a change dirties both places.
        bool shadow_known = false;
        DVec3 shadow_min{};
        DVec3 shadow_max{};
        u64 shadow_version = 0;
        u32 shadow_shown = 0;  // and with which groups shown (finer ones loaded or shown redraw it)
        DVec3 shadow_position{}; // and, drawn once, how that instance was placed
        Quat shadow_rotation{};
        Vec3 shadow_scale{};
        double shadow_past = 0.0; // tracked joint by joint: how far past the box its pages may hold it
        // A big one (k_skin_ball_radius) drawn once: per tier of shadow levels, where each
        // joint's ball was when that tier's pages under it were last dirtied, so a pose
        // dirties only under what moved (empty: tracked whole, by the box above); and the
        // morph weights when last looked at (what changed since is each kept ball's drift).
        std::array<std::vector<SkinBall>, k_skin_ball_tiers> shadow_balls;
        std::vector<float> shadow_morphs;
        u32 vertices = 0;       // in the source
        rhi::BufferHandle wet;  // its marks, a word a vertex (made at its first soak)
        bool own_wet = false;   // set_wetness
        Wetness wetness;
        std::optional<WaterOver> water; // the next frame's soak
        double soaked_at = 0.0; // the wet clock's, when water last stood on it (its marks go once all is dry)
    };
    // Buffers copies of a skinned mesh share with it (add_skinned_copy):
    // destroyed with the last mesh holding them.
    struct SharedBuffers {
        rhi::Device* device = nullptr;
        rhi::BufferHandle groups;
        rhi::BufferHandle nodes;
        rhi::BufferHandle source; // skinned: the skin source
        rhi::BufferHandle morph_ranges;  // skinned with morphs
        rhi::BufferHandle morph_entries;
        SharedBuffers() = default;
        SharedBuffers(const SharedBuffers&) = delete;
        SharedBuffers& operator=(const SharedBuffers&) = delete;
        ~SharedBuffers();
    };
    struct Mesh {
        // The CPU copy (CPU culling, stats, editor); copies share it.
        std::shared_ptr<const geometry::ClusterMesh> data;
        std::unique_ptr<Skin> skin; // skinned meshes only
        std::shared_ptr<SharedBuffers> shared; // owns groups, nodes and the skin source
        // Skinned: its gpu::Clusters as laid out, before any pose (a copy's
        // own clusters, refit to its pose, start from these).
        std::shared_ptr<const std::vector<u8>> bind_clusters;
        rhi::BufferHandle clusters;   // gpu::Cluster (streamed: GeometryStreamer); a skinned copy's own
        rhi::BufferHandle groups;     // gpu::Group (shared)
        rhi::BufferHandle nodes;      // gpu::Node (shared)
        u32 tree_levels = 0;          // deepest node, plus one
        float top = 0.0f;             // the highest vertex's y (wind: what sways bends from 0 to this)
        // The box round its vertices (mesh units; every level's): occlusion tests
        // a thin or long thing by it, not by its far rounder sphere. box_half.x < 0: none.
        Vec3 box_center{};
        Vec3 box_half{-1.0f, -1.0f, -1.0f};
        bool live = false;
    };
    // Buffers the GPU culling passes work in, made on first use.
    struct CullBuffers {
        rhi::BufferHandle counters;
        rhi::BufferHandle args;
        rhi::BufferHandle queues[2];
        rhi::BufferHandle visible;
        rhi::BufferHandle occluded_clusters;
        rhi::BufferHandle occluded_instances;
        u32 instance_capacity = 0;
        // Each queue's and the visible list's room (items): made for the frame's instances, and grown by
        // what the counters read back say was asked of them (culling_list_room; the view's own lists
        // only). `refused`: the size that could not be made.
        u32 queue_capacity = 0, visible_capacity = 0;
        u32 queue_asked = 0, visible_asked = 0;
        u32 queue_refused = 0, visible_refused = 0;
        // Counters copied back each frame, tagged with the device frame.
        rhi::BufferHandle readback[3];
        u64 readback_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
        u32 readback_visible[3] = {}; // the room each was counted with
    };
    struct FrameData; // this frame's uploads and descriptors (renderer.cpp)

    bool init();
    bool ensure_targets(u32 width, u32 height, bool super, bool hdr);
    // Bloom's levels begin after `halvings` of the frame (m_bloom_first): made again when that changed.
    // (`same_size`: the frame's own size stays, so they are made here, not by ensure_targets).
    void bloom_first(u32 halvings, bool same_size);
    void shrink(rhi::CommandList& cmd, rhi::TextureHandle target, const Vec3& background);
    // Multisampling: its targets made (or dropped) for the frame's size and
    // the setting; whether this frame is multisampled. And the pass that
    // sorts the samples drawn into the one-sample visibility buffer and
    // depth and the pixels' other surfaces.
    // `samples`: 0 (none), 4 or 8. What the frame is drawn with (0: without).
    u32 ensure_sample_targets(u32 samples);
    void sort_samples(rhi::CommandList& cmd, const FrameData& data, bool gpu);
    bool ensure_subsurface(); // skin's targets (false: none to be had)
    bool ensure_near();       // the near light's targets (false: none to be had)
    void add_near_light(rhi::CommandList& cmd, const FrameData& data, const RenderSettings& settings,
                        rhi::TextureHandle radiance);
    // Skin's light spread and added to the rest (m_subsurface[0] then
    // stands for the radiance), with the kernel uploaded.
    void spread_skin(rhi::CommandList& cmd, const FrameData& data, const rhi::TransientMemory& kernel);
    bool ensure_cull_buffers(CullBuffers& c, u32 instance_count);
    void destroy(Mesh& mesh);
    MeshId add(geometry::ClusterMesh data, const std::vector<geometry::SkinWeights>* weights,
               const std::vector<geometry::MorphTarget>* morphs, u32 joints);
    void update_particles(rhi::CommandList& cmd, const FrameInput& frame); // births and the ring's upload
    void particle_stats(); // into m_stats (again after anything resets it)
    // A skinned mesh's pose bounds and reach from its matrices and morph
    // weights, `bounds` around the pose without morphs.
    static void fit_pose(Skin& skin, const geometry::Sphere& bounds);
    void pose_skins(rhi::CommandList& cmd);           // after streaming, before anything reads the geometry
    void track_skin_shadows(const FrameInput& frame); // after the shadows' own tracking
    void aim_skin_floors(const FrameInput& frame, u32 height); // before the streamer's update: the camera's aims
    void draw_voxels(rhi::CommandList& cmd, rhi::TextureHandle target, const FrameData& data,
                     const Vec3& background); // the voxel debug view, in place of shading
    void select_on_cpu(const FrameInput& frame, const Mat4& view_proj, u32 height, u32 frame_number);
    void cull_on_gpu(rhi::CommandList& cmd, const FrameData& data);
    // Assemblies near the camera expanded into their parts (assembly.slang), before culling.
    void expand_assemblies(rhi::CommandList& cmd, const FrameData& data);
    // This frame's plants to expand (m_assembly_items, m_assembly_room), their shadows dirtied
    // where a plant changed between parts and far mesh.
    void pick_assemblies(const FrameInput& frame, u32 height, bool on);
    bool upload_assemblies(rhi::CommandList& cmd); // the placements and entries, when they changed
    // GPU foliage: its ground uploaded (every frame, within the budget), and this frame's grown
    // into the instance buffer's room after the scene's (m_foliage_kinds, m_foliage_grown).
    void grow_foliage(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, float distance);
    void far_grass(rhi::CommandList& cmd, std::span<const gpu::FoliageGrow> table);
    float far_grass_leaf(const FoliageKind& f, double spacing) const;
    void shade_grass(rhi::CommandList& cmd, const rhi::TransientMemory& params, std::span<const gpu::FoliageGrow> table,
                     const DVec3& eye);
    // Skin relief's lists for a raster pass of the main view (relief_build.slang).
    void build_relief(rhi::CommandList& cmd, const FrameData& data, u32 pass);
    void draw_relief(rhi::CommandList& cmd, const FrameData& data);
    void init_relief(PipelineList& pipelines, const rhi::GraphicsPipelineDesc& raster);
    void check_relief(); // once they are made
    bool relief_ready() const; // its lists, and its draw at this many samples
    // GPU culling's steps, into `c` (the view's lists, or the shadow pages').
    gpu::CullPush cull_push(const CullBuffers& c, const FrameData& data, const rhi::TransientMemory& frame,
                            bool streaming_requests);
    // Reset, the instances, the trees and the raster arguments of pass 0.
    void cull_first_pass(rhi::CommandList& cmd, CullBuffers& c, const FrameData& data, const gpu::CullPush& base);
    void cull_barriers(rhi::CommandList& cmd, const CullBuffers& c, bool with_args);
    void cull_prepare(rhi::CommandList& cmd, const CullBuffers& c, const gpu::CullPush& base, u32 pass, u32 mode,
                      u32 slot_in, u32 capacity, u32 arg_offset);
    void cull_walk(rhi::CommandList& cmd, const CullBuffers& c, const gpu::CullPush& base, const FrameData& data,
                   u32 pass);
    bool ensure_shadow_buffers(u32 instance_count);
    bool ensure_local_atlas();
    void draw_local_shadows(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame,
                            const gpu::FrameConstants& base);
    // Sun shadows: which pages this frame, then drawing them.
    void plan_shadows(const FrameInput& frame, bool on);
    void sway_shadows(const FrameInput& frame);
    // Uploads the page table and levels into `data` (shading reads them).
    void draw_shadows(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame,
                      const gpu::FrameConstants& base);
    // A mirror (src/mirror.h): its targets (the frame's size times `scale`), then the world
    // drawn and shaded again as m_mirror sees it, into m_mirror_radiance. `push` and `extras`:
    // the frame's own shading's, which the mirrored view's start from.
    bool ensure_mirror_targets(u32 set, float scale);
    void drop_mirror_targets(u32 set);
    // What the water pass saw a frame or two ago of the seas [0] and of the
    // other water [1], of the screen (all of it: 4; 0: none, or no count).
    void water_seen(float seen[2]) const;
    // The HZB's coarse levels into this frame's readback slot (after the last build).
    void copy_light_depth(rhi::CommandList& cmd);
    // Lamps' lit boxes (lights part L7): this frame's drawn shadow faces measured and copied
    // for the CPU; the copies the GPU is done with read into m_local_shadows.
    void measure_lamp_faces(rhi::CommandList& cmd);
    void read_lamp_faces();
    // The newest copy the GPU has finished, read out (null: none usable).
    const DepthSnapshot* light_depth();
    void drop_mirror_targets() {
        drop_mirror_targets(0);
        drop_mirror_targets(1);
        drop_mirror_targets(2);
    }
    bool raster_mirror(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                       const gpu::FrameConstants& base);
    bool shade_mirror(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                      const gpu::ResolvePush& push, const gpu::ResolveExtras& extras, bool sky);
    // The view's GPU counts and streaming requests set to be read back (after a mirror's view added its own).
    void finish_cull(rhi::CommandList& cmd);
    // A draw for each kind of material in the frame, of the clusters `culled` lists (null: the CPU's picks).
    void draw_kinds(rhi::CommandList& cmd, const FrameData& data, const std::array<rhi::PipelineHandle, 4>& pipelines,
                    const rhi::TransientMemory& frame, const CullBuffers* culled);
    void raster(rhi::CommandList& cmd, const FrameData& data, u32 pass, bool gpu);
    void build_hzb(rhi::CommandList& cmd);
    void smaa(rhi::CommandList& cmd, rhi::TextureHandle target, const Vec3& background); // after shading, into target
    void read_stats_slot(u32 slot);
    void copy_streaming_stats(); // and the voxel world's
    void finish_stats(const FrameData& data);
    bool ensure_voxel_light();
    // Global illumination's voxel lighting. False: the light pool may hold
    // stale words this frame (out of memory), so nothing may read it.
    // The land's heights round the camera for a pass this frame (copied up once); no data: none.
    rhi::TransientMemory land_heights(rhi::CommandList& cmd, const FrameInput& frame);
    bool light_voxels(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame);
    // (Until a frame first has lamps the words are all zero, as made: not
    // written or read.)
    bool lamps_in_voxels() const { return m_gi_on && m_voxel_lamps.valid() && m_voxel_lamps_seen; }
    // The sky's passes before shading (sky view, cloud shadows, clouds):
    // fills `params` (the SkyParams shading reads). False: no sky this frame.
    bool draw_sky(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                  rhi::TransientMemory& params);
    bool ensure_sky_targets();
    bool ensure_post_targets(); // bloom's levels, sized to the frame
    // Water over `light` (water.h, shaders/water.slang): the light to expose next.
    // Hair (src/hair.h, shaders/hair.slang): grooms' data sent, under the frame's budget.
    void upload_grooms(rhi::CommandList& cmd);
    bool ensure_hair_targets();
    bool ensure_hair_shadows();
    // Before shading: what this frame draws of its hair, posed, and the
    // hair shadows' tiles. draw_hair lights and draws it after.
    void prepare_hair(rhi::CommandList& cmd, FrameData& data, const FrameInput& frame);
    void hair_push(const FrameData& data, const FrameInput& frame, gpu::HairPush& push);
    // Hair over `light`, its depth into the scene's: the light to draw over next.
    rhi::TextureHandle draw_hair(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                 rhi::TextureHandle light);
    void step_water_sim(rhi::CommandList& cmd, const FrameInput& frame);
    void water_chop(const FrameInput& frame, gpu::WaterChop& out);
    void water_ripples(const FrameInput& frame, gpu::WaterChop& out);
    void water_wakes(const FrameInput& frame, gpu::WaterChop& out);
    void water_foam_pattern(const FrameInput& frame, gpu::WaterChop& out);
    void water_sea_ice(const FrameInput& frame, gpu::WaterChop& out);
    bool write_chop_levels(rhi::TextureHandle t, std::span<const float> from);
    rhi::TextureHandle draw_water(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                  rhi::TextureHandle light);
    // Glass over `light` (resolve.slang's ps_glass, from the glass's own visibility buffer): the light to draw over next.
    rhi::TextureHandle draw_glass(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame,
                                  rhi::TextureHandle light);
    // One kind of material's clusters into the bound targets (draw_kinds; the glass's pass).
    void draw_kind(rhi::CommandList& cmd, const FrameData& data, rhi::PipelineHandle pipeline, u32 kinds,
                   const rhi::TransientMemory& frame, const CullBuffers* culled);
    // Particles over `light` (src/particles.h, shaders/particles.slang): the light to expose next.
    rhi::TextureHandle draw_particles(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, rhi::TextureHandle light);
    // Auto exposure from the newest histogram the GPU is done with, eased;
    // the multiplier this frame's light gets before tone mapping.
    float update_exposure(const FrameInput& frame, bool lit_view);
    // The light before exposure (`light`: rgba16_float, a: 1 lit) measured,
    // bloomed, exposed and tone mapped into `shaded`.
    void post(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, rhi::TextureHandle light,
              rhi::TextureHandle shaded, bool lit_view);

    rhi::Device& m_device;
    RendererDesc m_desc;
    std::unique_ptr<GeometryStreamer> m_streamer;
    std::unique_ptr<DecalBins> m_decal_bins; // this frame's, reused
    std::unique_ptr<LightBins> m_light_bins; // this frame's, reused
    std::unique_ptr<LocalShadows> m_local_shadows;
    // The drawn faces' lit boxes (lamp_bounds.slang), and a ring of copies for the CPU, each
    // with the faces it holds (made with the atlas).
    rhi::BufferHandle m_lamp_bounds;
    rhi::BufferHandle m_lamp_bounds_back[3];
    std::unique_ptr<LampBoundsReading[]> m_lamp_bounds_reading;
    bool m_lamp_boxes_were_on = false; // lit boxes kept last frame (turned on: lamps' faces drawn again)
    rhi::BufferHandle m_local_atlas; // u32 depths, quarter tile after quarter tile of 128 x 128 (a large face four in a row: 256 x 256; made when first wanted)
    bool m_local_atlas_failed = false;
    bool m_local_planned = false; // this frame
    bool m_local_were_on = false;
    std::vector<std::pair<DVec3, DVec3>> m_local_changed; // this frame's changed caster boxes
    std::unique_ptr<VoxelScene> m_voxels;
    std::unique_ptr<InstanceStore> m_store; // the instances, on the GPU by cell
    std::unique_ptr<GroundTileStore> m_paint; // painted terrain tiles
    std::unique_ptr<GroundTileStore> m_foliage_heights; // GPU foliage's ground
    std::unique_ptr<GroundTileStore> m_foliage_crush;
    std::unique_ptr<GroundTileStore> m_foliage_mask;
    std::unique_ptr<ParticleRing> m_particles;  // the particles alive (their births and spans)
    std::unique_ptr<WaterSim> m_water_sim;      // water that moves (made at init, one window)
    u64 m_water_sim_start = 0;
    u64 m_water_sim_lift = 0;
    u64 m_water_sim_bed = 0;
    u64 m_water_sim_hold = 0;
    u64 m_voxel_water_given = ~u64{0}; // the water (FrameInput::water_version) the voxel world has
    u32 m_voxel_water_wait = 0;        // frames until it may take another
    u64 m_water_sim_sources = 0;
    double m_water_sim_owed = 0.0; // seconds not stepped yet (less than a step)
    struct {
        u32 steps = 0;
        u32 cells = 0;
        bool behind = false;
    } m_water_sim_stats; // this frame's (RenderStats::water_sim_*)
    rhi::BufferHandle m_particle_ring;          // their records (k_max_particles, made at init)
    u64 m_meshes_version = 0; // changes on every add_mesh and remove_mesh
    bool m_replacing = false; // replace_mesh's remove_mesh: the voxel world is not told to forget
    std::vector<CellRange> m_seen_cells; // last frame's FrameInput::cells
    std::vector<CellRange> m_changed_cells;
    u32 m_cells_count = 0;
    u32 m_cells_changed = 0;
    u32 m_request_count = 0; // GPU streaming requests in the slot read last
    u64 m_requests_taken = ~u64{0}; // the frame whose requests were taken last
    // Pipelines.
    // By material kind (gpu::material_kind): two-sided ones cull no faces,
    // cut-out ones drop pixels by alpha. Mesh ones invalid without mesh shaders.
    std::array<rhi::PipelineHandle, 4> m_raster_mesh;
    std::array<rhi::PipelineHandle, 4> m_raster_vertex;
    // Multisampling: the same into four or eight samples a pixel (cut-out ones
    // keeping a share of them), and the pass that sorts each pixel's
    // samples into surfaces (samples.slang). Any invalid: no multisampling.
    std::array<rhi::PipelineHandle, 4> m_raster_mesh_samples;
    std::array<rhi::PipelineHandle, 4> m_raster_vertex_samples;
    // And into eight (RenderSettings::multisampling_samples). Any invalid: four.
    std::array<rhi::PipelineHandle, 4> m_raster_mesh_samples8;
    std::array<rhi::PipelineHandle, 4> m_raster_vertex_samples8;
    bool m_samples8_ready = false;
    rhi::PipelineHandle m_sort_samples;
    rhi::PipelineHandle m_sort_samples8; // the same for eight samples a pixel
    rhi::PipelineHandle m_hzb_first_samples;
    bool m_samples_ready = false; // those pipelines were made
    rhi::PipelineHandle m_resolve;
    rhi::PipelineHandle m_skin, m_skin_wet; // skin.slang
    // Skin relief (relief_build.slang's passes; vs_relief at one, four and eight samples) and its
    // lists, made at init (RendererDesc::relief_triangles).
    rhi::PipelineHandle m_relief_step, m_relief_pick, m_relief_need, m_relief_emit;
    std::array<rhi::PipelineHandle, 3> m_raster_relief{};
    rhi::BufferHandle m_relief_patches, m_relief_triangles, m_relief_candidates;
    u32 m_relief_capacity = 0;
    u32 m_posed = 0;            // skinned meshes posed this frame
    u32 m_posed_clusters = 0;   // clusters the pose pass went over this frame
    std::vector<MeshId> m_skinned; // the skinned meshes live
    std::vector<float> m_skin_upload; // scratch: a mesh's matrices, then its morph weights
    struct SkinBox {
        DVec3 min{};
        DVec3 max{};
        bool any = false;
        u32 instances = 0; // drawn of it
        u32 instance = 0;  // the last of them (FrameInput::instances)
        double radius = 0.0; // its ball's, in the world
        DVec3 position{};    // and how it is placed
        Quat rotation{};
        Vec3 scale{};
    };
    float m_soft_reach = 0.0f;   // this frame: the widest soft shadow edge handed to shading, metres
    double m_skin_largest = 0.0; // this frame: the largest ball of a skinned mesh's instance, metres (0: none), and its middle
    DVec3 m_skin_largest_at{};
    u32 m_skin_tracked = 0; // this frame: big skinned casters tracked joint by joint, and what of them moved
    u32 m_skin_moved = 0;
    std::vector<SkinBall> m_skin_balls;                     // scratch: a big skinned mesh's joints, placed
    std::vector<SkinBall> m_skin_before;                    // scratch (moved_balls)
    std::vector<float> m_skin_more;                         // scratch: per joint, what morph targets add to its sphere
    std::vector<double> m_skin_step;                        // scratch: per joint, what morph targets moved since last frame
    std::vector<std::pair<DVec3, DVec3>> m_skin_dirty;      // scratch: the boxes under what moved
    std::vector<SkinBox> m_skin_boxes; // scratch, by MeshId: around a skinned mesh's instances drawn
    std::vector<u32> m_skin_aims;      // scratch, by MeshId: the finest depth the camera may draw (~0: none in view)
    rhi::PipelineHandle m_cull_reset;
    rhi::PipelineHandle m_cull_prepare;
    rhi::PipelineHandle m_cull_instances;
    rhi::PipelineHandle m_cull_traverse;
    rhi::PipelineHandle m_cull_retest;
    rhi::PipelineHandle m_hzb_first;
    rhi::PipelineHandle m_hzb_down;
    rhi::PipelineHandle m_smaa_edges;
    rhi::PipelineHandle m_smaa_weights;
    rhi::PipelineHandle m_smaa_blend;
    rhi::PipelineHandle m_shrink; // supersampling's last step
    rhi::PipelineHandle m_voxel_view;
    // The same into HDR10 (rgb10a2_unorm) targets, made at init with the
    // rest (rule 9: switching HDR on makes no pipeline).
    rhi::PipelineHandle m_smaa_blend_hdr;
    rhi::PipelineHandle m_shrink_hdr;
    rhi::PipelineHandle m_voxel_view_hdr;
    rhi::PipelineHandle m_post_hdr;
    bool m_hdr = false;         // this frame's target is HDR10
    struct DisplayNits {
        float paper = 200.0f;
        float peak = 1000.0f;
    };
    DisplayNits m_display; // this frame's paper white and peak (HDR10)
    // A colour as the frame's target takes it (clears): PQ encoded for HDR10.
    Vec3 on_screen(const Vec3& c) const;
    bool m_targets_hdr = false; // m_color and m_super are rgb10a2_unorm
    rhi::PipelineHandle m_reflect; // screen reflections, into m_scene
    rhi::PipelineHandle m_water_copy; // water (shaders/water.slang): the light under it, then
    rhi::PipelineHandle m_water;      // the surfaces, into m_water_light
    rhi::PipelineHandle m_water_sea;  // a sea's surface: tested against and written to m_water_depth
    rhi::PipelineHandle m_water_lip;  // its breakers' lips: tested against it, not written
    rhi::PipelineHandle m_water_line; // where the lens is half under: the water clinging to it, over all of it
    rhi::PipelineHandle m_water_over; // where other water will cover the seas: only their depth
    rhi::PipelineHandle m_particle_prepare;   // particles (shaders/particles.slang): each lit once,
    rhi::PipelineHandle m_particle_draw;      // their quads into the half-size sums,
    rhi::PipelineHandle m_particle_composite; // and the sums over the light
    rhi::BufferHandle m_particle_drawn;       // gpu::ParticleDrawn, k_max_particles (made at init)
    rhi::TextureHandle m_particle_accum;      // half size: weighted transparency's sums
    rhi::TextureHandle m_particle_reveal;
    rhi::TextureHandle m_particle_light;      // the frame's size: the light with them over it
    bool m_particles_ready = false;           // those three made for this size
    rhi::PipelineHandle m_mirror_pass; // a mirrored view shaded (resolve.slang ps_mirror)
    rhi::PipelineHandle m_resolve_direct; // shading without screen reflections: m_radiance alone
    // After shading (post.slang): auto exposure's histogram, bloom, exposure and tone mapping.
    rhi::PipelineHandle m_histogram_clear;
    rhi::PipelineHandle m_histogram;
    rhi::PipelineHandle m_bloom_down;
    rhi::PipelineHandle m_dof_pass;
    rhi::PipelineHandle m_local_grid_pass; // local exposure: the grid, then spread
    rhi::PipelineHandle m_local_blur_pass;
    rhi::PipelineHandle m_ao_gtao;
    rhi::PipelineHandle m_ao_denoise;
    rhi::TextureHandle m_ao_raw; // half size: cs_gtao's, then cs_denoise's into m_ao
    rhi::TextureHandle m_ao;
    u32 m_ao_width = 0;
    u32 m_ao_height = 0;
    bool m_ao_ready = false;     // its textures made for this size
    // The near light (RenderSettings::near_light; near_light.slang): shading's diffuse colour
    // left for ambient light (rgba8, the frame's size), the light gathered and denoised (rgba16_float,
    // ambient occlusion's half size), and the pass adding it to the radiance.
    rhi::PipelineHandle m_near_gather;
    rhi::PipelineHandle m_near_denoise;
    rhi::PipelineHandle m_near_add;
    rhi::TextureHandle m_near_albedo;
    rhi::TextureHandle m_near_raw;
    rhi::TextureHandle m_near;
    bool m_near_ready = false;
    // Bounce light in a pass of its own (RenderSettings::half_size_bounce; resolve.slang's
    // cs_bounce): each pixel's light and its trust (rgba16_float), the frame's size.
    rhi::PipelineHandle m_bounce_pass;
    rhi::PipelineHandle m_bounce_glass_pass; // (glass's film under frost or snow: draw_glass)
    bool m_glass_film_pass = false;          // this frame's glass takes it (ResolveExtras::bounce_on, bit 2)
    rhi::TextureHandle m_bounce_light;
    bool m_bounce_ready = false;
    // The sun's shadows in a pass of their own (resolve.slang's cs_sun).
    rhi::PipelineHandle m_sun_pass;
    rhi::PipelineHandle m_sun_open_pass; // and how open to the sky: only where rain, snow or blown sand lies
    rhi::PipelineHandle m_sun_view_pass; // (the shadow views')
    // The far field's light in a pass of its own (resolve.slang's cs_far).
    rhi::PipelineHandle m_far_pass;
    rhi::TextureHandle m_far_light;
    bool m_far_failed = false; // no memory for it at this size
    rhi::TextureHandle m_sun_shadow;
    // The edge pass (RenderStats::edge_pass): resolve.slang's cs_edge_* and cs_edges, their
    // buffer (gpu::ResolveExtras::edges; made when first wanted, by the frame's size) and the
    // shading pass's dispatch arguments.
    rhi::PipelineHandle m_edge_reset;
    rhi::PipelineHandle m_edge_args;
    rhi::PipelineHandle m_edge_shade;
    rhi::BufferHandle m_edge_surfaces;
    rhi::BufferHandle m_edge_dispatch;
    u32 m_edge_room = 0;
    bool m_edges_failed = false; // could not be made at this size: edges left jagged
    bool m_edges_new = false;    // made since its count was last set to none
    rhi::PipelineHandle m_contact_pass; // contact shadows (ao.slang's cs_contact)
    rhi::TextureHandle m_contact;       // the sun let through, full size
    bool m_contact_ready = false;
    rhi::PipelineHandle m_occlusion_pass; // characters in the light (occluders.slang)
    rhi::TextureHandle m_occlusion;       // its bounce and ambient let through, full size (made on first use)
    bool m_occlusion_logged = false;
    u32 m_occlusion_idle = 0; // frames without the pass (the texture freed after k_occlusion_idle_frames)
    // People alone (ps_people), after each of the four that shade the rest.
    rhi::PipelineHandle m_people;
    rhi::PipelineHandle m_people_direct;
    rhi::PipelineHandle m_people_spread;
    rhi::PipelineHandle m_people_direct_spread;
    // Skin's light spread (subsurface.slang): resolve's pipelines setting
    // it aside, the blur, its two full-size targets (made on first use,
    // freed after a while without skin) and the kernel.
    rhi::PipelineHandle m_resolve_spread;
    rhi::PipelineHandle m_resolve_direct_spread;
    rhi::PipelineHandle m_subsurface_pass;
    std::array<rhi::TextureHandle, 2> m_subsurface{};
    rhi::TextureHandle m_skin_color; // the share of the skin's colour laid on after the spread
    bool m_subsurface_logged = false;
    u32 m_subsurface_idle = 0;
    std::array<float, 4 * 17> m_subsurface_kernel{}; // SubsurfaceTap each (src/subsurface.h)
    std::vector<gpu::GpuOccluder> m_gpu_occluders;          // this frame's (scratch)
    std::vector<gpu::GpuCoverBody> m_cover_bodies;          // this frame's big bodies over the cover map (scratch)
    std::vector<gpu::GpuCoverBody> m_cloud_bodies;          // this frame's big bodies in the cloud layer (scratch)
    std::vector<std::pair<float, u32>> m_occluder_order;    // (scratch)
    rhi::PipelineHandle m_terrain_pass;   // terrain layers (terrain.slang's cs_terrain)
    rhi::PipelineHandle m_foliage_grow;   // GPU foliage (foliage.slang's cs_grow)
    // Assemblies (set_assembly): per assembly its far mesh, error and placements (GPU form); per
    // mesh id its assembly + 1 (0: none); the GPU's copies (remade when they change); this frame's
    // (instance, assembly) items and room.
    struct AssemblySlot {
        MeshId far = k_no_mesh;
        float far_error = 0.0f;
        std::vector<gpu::AssemblyPlacement> placements;
        std::vector<MeshId> parts; // the distinct part meshes (remove_mesh of one removes the assembly)
    };
    std::vector<AssemblySlot> m_assemblies;
    std::vector<u32> m_assembly_of;
    bool m_assemblies_changed = false;
    u32 m_assembly_placement_count = 0;   // in the GPU's copy
    rhi::BufferHandle m_assembly_placements;
    rhi::BufferHandle m_assembly_entries;
    u64 m_assembly_placement_bytes = 0; // their sizes
    u64 m_assembly_entry_bytes = 0;
    rhi::PipelineHandle m_assembly_emit;
    std::vector<u32> m_assembly_items;     // gpu::k_assembly_item_words a plant expanded this frame
    // Plants expanded last frame (instance, its box), by instance: hysteresis, and the shadows
    // dirtied where one changes.
    struct AssemblyNear {
        u32 instance = 0;
        DVec3 min{}, max{};
    };
    std::vector<AssemblyNear> m_assembly_near, m_assembly_near_next;
    std::vector<std::pair<DVec3, DVec3>> m_assembly_dirty; // this frame's boxes of plants changed
    std::array<u32, 3> m_assembly_stats{}; // parts, wanted, plants (RenderStats)
    u32 m_assembly_room = 0;               // room for parts this frame, after the scene's instances
    u32 m_assembly_kept = 0;               // the most room asked for so far (powers of two; 0 with no assemblies)
    bool m_assembly_logged = false;
    rhi::BufferHandle m_foliage_counter;  // its instances written this frame (a uint)
    rhi::PipelineHandle m_foliage_shade;  // the grass's shade (foliage.slang's cs_shade)
    rhi::BufferHandle m_grass_shade;      // its grid (float4 a texel)
    float m_grass_base_x = 0.0f;          // where it lay this frame: texel (0, 0)'s corner, camera-relative
    float m_grass_base_z = 0.0f;
    float m_grass_texel = 0.5f; // metres: grows with the reach (foliage.h's foliage_shade_texel)
    float m_grass_reach = 0.0f;           // and how far from the camera it shades
    bool m_grass_shaded = false;          // written this frame
    rhi::BufferHandle m_far_grass;        // the kinds for the ground's far grass (terrain.slang's far_grass)
    bool m_far_grass_ready = false;       // written this frame
    std::vector<FoliageKind> m_foliage_kinds; // grown this frame (their meshes ready)
    u32 m_foliage_grown = 0;               // room for them after the scene's instances (0: none grown)
    // Over that room, every kind is thinned alike (its points with the lowest picks kept, the
    // same ones frame to frame) and grown to cover, and filled out again when room comes back:
    // its share, and frames until the GPU's count reflects the last change.
    float m_foliage_thin = 1.0f;
    u32 m_foliage_thin_wait = 0;
    rhi::TextureHandle m_terrain_surface; // their colour and roughness, full size
    rhi::TextureHandle m_terrain_normal;  // and shading normal
    bool m_terrain_ready = false;
    rhi::PipelineHandle m_bloom_up;
    rhi::PipelineHandle m_post;
    rhi::TextureHandle m_smaa_area;   // SMAA's precomputed tables
    rhi::TextureHandle m_smaa_search;
    rhi::TextureHandle m_frost_map; // frost's feathers on glass (src/frost_map.h): r8_unorm with its levels, made once
    // Targets, sized to the frame.
    rhi::TextureHandle m_depth;
    rhi::TextureHandle m_vis; // visibility buffer (rg32_uint)
    rhi::BufferHandle m_hzb;  // depth pyramid
    rhi::TextureHandle m_color;   // shaded image before anti-aliasing (rgba8_srgb)
    rhi::TextureHandle m_super;   // supersampling: the finished frame before it is averaged down (rgba8_srgb; else invalid)
    float m_super_scale = 1.0f;   // this frame: its pixels down one of the target's (1: not supersampled)
    float m_shown_scale = 1.0f;   // and down one of the screen's (times FrameInput::picture_scale)
    u32 m_frame_height = 1;       // this frame: lines drawn (supersampling's too)
    float m_aspect = 1.0f;        // this frame: the target's width over its height (the view's shape)
    u64 m_super_failed = ~u64{0}; // pixels of the smallest larger frame that could not be made (none as big is tried until the setting changes)
    float m_super_asked = 1.0f;   // the setting m_super_failed is for
    // Multisampling (made while the setting is on): the visibility buffer
    // and depth with four or eight samples a pixel, and each pixel's other surfaces.
    rhi::TextureHandle m_vis_samples;
    rhi::TextureHandle m_depth_samples;
    rhi::TextureHandle m_sample_groups; // r32_uint (samples.slang)
    bool m_multisampled = false;        // this frame draws into them
    u32 m_sample_count = 0;             // samples a pixel they were made with (4 or 8; 0: not made)
    u32 m_sample_surfaces = 3;          // RenderSettings::multisampling_surfaces this frame
    bool m_sample_hair_layers = true;   // RenderSettings::multisampling_hair_layers this frame
    u32 m_samples_failed = 0;           // the count they could not be made with at this size (not tried again until the size changes or multisampling is turned off and on)
    rhi::TextureHandle m_edges;   // SMAA edges (rgba8_unorm)
    rhi::TextureHandle m_weights; // SMAA blend weights (rgba8_unorm)
    // Shading's output, before exposure (resolve.slang), which the screen
    // reflections pass then finishes (reflect.slang): radiance (a: 1 to
    // tone map, 0 as it is), the glossy pixels' reflection weight and
    // normal, and the reflected light shading used.
    rhi::TextureHandle m_radiance; // rgba16_float
    rhi::TextureHandle m_gloss;    // rg32_uint
    rhi::TextureHandle m_fallback; // rgba16_float
    rhi::TextureHandle m_scene;    // rgba16_float: the light with screen reflections, before exposure
    rhi::TextureHandle m_water_light; // rgba16_float: and with water (made when first drawn)
    rhi::TextureHandle m_water_depth; // depth32_float: the seas' own depth in the water pass (made with it)
    // Glass (Material::glass): its own visibility buffer and depth (the nearest glass in each pixel, drawn
    // after the solid world's, which it is not in), and the light with it over (made when first drawn).
    rhi::TextureHandle m_glass_vis;
    rhi::TextureHandle m_glass_depth;
    rhi::TextureHandle m_glass_light;
    // Its last surface in each pixel (RenderSettings::glass_back_walls): the same glass drawn again, the
    // farthest winning, so a cup's far wall shows through its near one.
    rhi::TextureHandle m_glass_far_vis;
    rhi::TextureHandle m_glass_far_depth;
    rhi::PipelineHandle m_glass_far_vertex;
    rhi::PipelineHandle m_glass_far_mesh;
    bool m_glass_far_drawn = false; // this frame's is in m_glass_far_vis
    rhi::PipelineHandle m_glass;
    std::unique_ptr<gpu::ResolvePush> m_glass_push; // shading's, this frame's
    bool m_glass_drawn = false;                     // this frame's glass is in m_glass_vis
    bool m_glass_in_view = false;                   // an instance drawn as glass has its bounds in the view
    std::vector<std::array<u32, 4>> m_people_rects; // x, y, width, height in pixels: where skin, eyes and hair cards may be (ps_people)
    std::vector<std::array<u32, 4>> m_plain_rects;  // and all the others (ps_main)
    std::unique_ptr<Grooms> m_grooms;      // hair: the grooms added (src/hair.h)
    u32 m_groom_slots_made = 0;            // slots that ever held a groom
    std::unique_ptr<HairPlan> m_hair_plan; // this frame's plan (its memory kept)
    rhi::PipelineHandle m_hair_pose;       // hair (shaders/hair.slang): strands posed,
    rhi::PipelineHandle m_hair_shadow_front; // each groom as the sun sees it: the nearest depth in its tile,
    rhi::PipelineHandle m_hair_shadow_sums;  // and the hair within depths of that, added up,
    rhi::PipelineHandle m_hair_light_pass; // strands lit,
    rhi::PipelineHandle m_hair_front;      // their ribbons' nearest depth,
    rhi::PipelineHandle m_hair_draw;       // their light summed by nearness to it,
    rhi::PipelineHandle m_hair_composite;  // the sums over the light,
    rhi::PipelineHandle m_hair_depth_pass; // and thick hair's depth into the scene's
    rhi::BufferHandle m_hair_drawn;        // gpu::HairPoint, k_max_hair_strands * 16 (made with the first groom)
    rhi::TextureHandle m_hair_depth;       // the frame's size, made when hair is first drawn: the nearest hair
    rhi::TextureHandle m_hair_accum;       // rgba16_float: light x cover x weight (exposed), cover x weight
    rhi::TextureHandle m_hair_reveal;      // rgba16_float: what shows through
    rhi::TextureHandle m_hair_light;       // rgba16_float: the light with hair over it
    rhi::TextureHandle m_hair_shadow_depth; // the sun's hair shadow tiles (k_hair_shadow_size square, made when first drawn)
    rhi::TextureHandle m_hair_shadow_opacity; // rgba16_float beside it
    rhi::TransientMemory m_shading_extras; // this frame's gpu::ResolveExtras (data null: none yet), which the water reads too
    // Bloom: the light halved k_bloom_levels times (down), and back up
    // (up[i]: down[i] plus up[i + 1] spread; the last level is down's own).
    static constexpr u32 k_bloom_levels = 6;
    // (A frame of several pixels for one on the screen is first halved to the screen's,
    // m_bloom_first times: the levels from there on are as wide on screen as in any other.)
    static constexpr u32 k_most_bloom_first = 4; // (supersampling 2 times a picture's 8)
    static constexpr u32 k_bloom_halvings = k_bloom_levels + k_most_bloom_first;
    u32 m_bloom_first = 0;
    rhi::TextureHandle m_bloom_downs[k_bloom_halvings];
    rhi::TextureHandle m_bloom_ups[k_bloom_halvings - 1]; // (from m_bloom_first on)
    // Depth of field's blurred light at half size (a: how blurred, 0 to 1); made with the frame's
    // targets whether it is on or not, so turning it on makes nothing.
    rhi::TextureHandle m_dof;
    rhi::TextureHandle m_local_grid; // local exposure's grid: (cells across x bins) by cells down
    rhi::TextureHandle m_local_blur; // and spread
    u32 m_local_cells_x = 0;
    u32 m_bloom_width[k_bloom_halvings] = {};
    u32 m_bloom_height[k_bloom_halvings] = {};
    // (Blurry reflections make their levels in m_bloom_downs too, before
    // the screen reflections read them: bloom fills them again after.)
    // Auto exposure: the histogram, read back once the GPU is done with it.
    rhi::BufferHandle m_histogram_bins; // src/exposure.h's bins
    rhi::BufferHandle m_histogram_readback[3];
    u64 m_histogram_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    u64 m_histogram_taken = ~u64{0};
    bool m_exposure_known = false; // m_exposure_stops is eased from a measurement
    float m_exposure_stops = 0.0f; // auto exposure's (log2 of its multiplier)
    float m_exposure_target = 0.0f;
    float m_scene_stops = 0.0f;    // the last measurement
    float m_bright_stops = std::numeric_limits<float>::quiet_NaN(); // and of the view's bright part, by day
    std::array<u32, 64> m_scene_bins{}; // the counts both were read from
    float m_outside_stops = 0.0f;      // open ground in the frame's light (outside_stops), as of the last target
    bool m_scene_measured = false; // m_scene_stops holds one
    bool m_auto_on = false;        // auto exposure on this frame
    bool m_bloom_ready = false;    // bloom's levels made for this size
    float m_frame_exposure = 1.0f; // this frame's multiplier (for the stats)
    bool m_measure_exposure = false; // this frame
    bool m_bloom_on = false;         // this frame
    bool m_post_logged = false;      // bloom's textures could not be made (logged once)
    u32 m_width = 0;
    u32 m_height = 0;
    u32 m_hzb_width = 0;
    u32 m_hzb_height = 0;
    u32 m_hzb_mips = 0;
    // What last frame's HZB was built from, for the first occlusion pass.
    bool m_hzb_valid = false;
    DVec3 m_hzb_camera{};
    float m_hzb_view_rows[12] = {};
    float m_hzb_p00 = 0.0f;
    float m_hzb_p11 = 0.0f;
    float m_hzb_near = 0.0f;
    // The HZB's coarse levels read back for the CPU (lamps hidden behind walls, src/light_occlusion.h):
    // a ring of copies, each with the camera that drew it (its depths empty), and the newest the
    // GPU is done with, read out (m_light_depth_taken: its frame).
    rhi::BufferHandle m_light_depth_readback[3];
    u64 m_light_depth_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    std::unique_ptr<DepthSnapshot[]> m_light_depth_meta;
    std::unique_ptr<DepthSnapshot> m_light_depth;
    u64 m_light_depth_taken = ~u64{0};
    bool m_light_depth_copied = false; // this frame's HZB was copied (its meta is set where m_hzb_valid is)
    u32 m_light_depth_slot = 0;        // ...into this slot, as frame:
    u64 m_light_depth_index = 0;
    CullBuffers m_cull;
    // Sun shadows.
    std::unique_ptr<ShadowPages> m_shadows;
    CullBuffers m_shadow_cull; // its own lists: pages are drawn after the view's raster
    // A mirror's view (planar reflections, src/mirror.h).
    std::unique_ptr<MirrorView> m_mirror;     // this frame's (on false: none)
    std::unique_ptr<LightBins> m_mirror_bins; // the lamps in its clusters
    std::vector<u32> m_light_of_source;       // scratch: a frame's lamp to its light in m_light_bins
    CullBuffers m_mirror_cull;                // its own lists: drawn after the view's
    struct MirrorTargets {
        rhi::TextureHandle vis;      // rg32_uint
        rhi::TextureHandle depth;    // depth32_float
        rhi::TextureHandle radiance; // rgba16_float: its light, flipped left to right
        u32 width = 0;
        u32 height = 0;
        bool failed = false; // no room for them at this size: not tried each frame
    };
    std::vector<Reflector> m_reflectors; // the frame's and its seas' (kept between frames: no allocation)
    std::vector<float> m_reflector_cover; // the most of the screen each counts for (mirror.h's `cover`)
    bool m_mirror_sea = false;            // this frame's reflector is a sea's surface
    // The shore map (FrameInput::water_shore): two, the one not in use written when a new map comes.
    // The ground's heights this frame, for the sea's bed (draw_water) and grime near the ground (shading).
    // take_ground_heights: moves their store on, where the foliage pass has not this frame.
    void take_ground_heights(rhi::CommandList& cmd);
    bool wear_pictures(); // m_wear there to be read (made the first time)
    gpu::WaterBed ground_heights_of(const View& view) const;
    u32 m_bed_table = 0, m_bed_table_offset = 0, m_bed_mask = 0;
    rhi::BufferHandle m_bed_pool;
    bool m_bed_on = false;
    double m_shore_sea = 0.0;  // the sea's still level and its swash's run, as given with the shore map in use
    float m_shore_swash = 0.0f;
    bool m_bed_asked = false; // the heights' store moved on this frame (once a frame)
    rhi::TextureHandle m_shore[2];
    // The chop's fields (WaterChopInput): three of each, written in turn (a frame still on the GPU
    // reads the one before).
    rhi::TextureHandle m_chop_move[3][k_water_chop_cascades];
    rhi::TextureHandle m_chop_lean[3][k_water_chop_cascades];
    std::vector<float> m_chop_levels; // a field's smaller levels, worked out here before they are written
    u32 m_chop_live = 0;
    u64 m_chop_version = 0; // the fields in [m_chop_live] (0: none)
    std::array<float, k_water_chop_cascades> m_chop_tiles{};
    rhi::TextureHandle m_ripples[k_water_ripple_fields]; // WaterRipplesInput's, once written
    bool m_ripples_in = false;
    rhi::TextureHandle m_wakes[3][k_water_wake_fields]; // WaterWakesInput's: three of each, written in turn (as the chop's)
    u32 m_wakes_live = 0;
    u64 m_wakes_version = 0; // the fields in [m_wakes_live] (0: none)
    rhi::TextureHandle m_foam_pattern; // the foam's lace and bubbles (made and written the first frame water is drawn)
    bool m_foam_pattern_in = false;
    rhi::TextureHandle m_foam_pictures; // the same from pictures of foam (RenderSettings::water_foam_pictures), written with it
    bool m_foam_pictures_in = false;
    bool m_foam_pictures_none = false; // this build has none (never so as built: the pattern is drawn)
    rhi::TextureHandle m_sea_ice[2]; // the sea ice's floes, and its pancakes and drifts (src/sea_ice.h; made with the foam's)
    u32 m_sea_ice_in = 0;            // how many of them are written
    std::array<float, k_water_ripple_fields> m_ripple_tiles{};
    u32 m_shore_live = 0;
    u64 m_shore_version = 0;       // the map in m_shore[m_shore_live] (0: none)
    u64 m_shore_written_frame = ~u64{0}; // the frame the last was written in (none yet)
    double m_shore_x = 0.0, m_shore_z = 0.0, m_shore_base = 0.0;
    float m_shore_cell = 1.0f;
    rhi::BufferHandle m_water_seen;       // two u32: water pixels the water pass drew (one in 64), seas' and the rest's
    rhi::BufferHandle m_water_seen_readback[3];
    u64 m_water_seen_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    MirrorTargets m_mirror_targets[3]; // a mirror's, water's (smaller: planar_water_scale), and glass panes' (half a mirror's)
    u32 m_mirror_set = 0;              // which of them this frame's view draws into
    std::unique_ptr<gpu::SkyParams> m_sky_params; // this frame's (the mirror's view takes a copy)
    rhi::TransientMemory m_mirror_frame;      // its frame constants, this frame's
    u32 m_mirror_box[4] = {0, 0, 0, 0};       // the pixels of its image the reflector covers
    bool m_mirror_drawn = false;              // culled and drawn this frame: to shade
    bool m_mirror_kept = false;               // last frame had one, its reflector's middle at:
    DVec3 m_mirror_last{};
    rhi::BufferHandle m_shadow_atlas;    // u32 depths, page after page
    rhi::BufferHandle m_shadow_requests; // a bit per page slot, written by shading
    rhi::BufferHandle m_shadow_readback[3];
    u64 m_shadow_readback_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    std::unique_ptr<ShadowWindows[]> m_shadow_readback_windows; // the windows each slot's requests were made in
    u64 m_shadow_requests_taken = ~u64{0};
    bool m_shadows_on = false; // this frame
    bool m_shadows_were_on = false;
    bool m_shadow_buffers_logged = false;
    u32 m_shadow_draws = 0; // this frame
    rhi::PipelineHandle m_shadow_mesh; // invalid without mesh shaders
    rhi::PipelineHandle m_shadow_vertex;
    rhi::PipelineHandle m_shadow_mesh_cut; // cut-out materials' shadows
    rhi::PipelineHandle m_shadow_vertex_cut;
    u64 m_shadow_cut_outs = 0xcbf29ce484222325ull; // the frame's cut-out materials, hashed (a change redraws all pages)
    float m_shadow_detail = -1.0f; // RenderSettings::lod_error_pixels the shadow pages were drawn with (-1: none yet)
    float m_shadow_grow = -1.0f; // RenderSettings::grow_pixels the shadow pages were drawn with (-1: none yet)
    // Groups that came to show (a mesh's first ones, or finer ones loaded later): a shadow page
    // drawn meanwhile holds the coarser shape that stood in (a terrain tile made again with a
    // channel carved in it cast the uncarved ground's shadow on the bed; a tree's leaves loaded
    // after its pages were drawn kept the merged crown's shadow while no wind redrew them). The
    // pages under the mesh's casters, on the levels fine enough to have drawn the groups, are
    // drawn again (ShadowPages::finer).
    void follow_shown_groups(bool shadows_on);
    rhi::PipelineHandle m_shadow_clear_pages;
    rhi::PipelineHandle m_shadow_clear_words;
    rhi::PipelineHandle m_lamp_bounds_faces;
    std::vector<u8> m_casts; // per frame instance: drawn as a mesh, so it casts
    std::vector<u32> m_shadow_requests_cpu;
    std::vector<u32> m_shadow_table;
    std::vector<gpu::ShadowLevel> m_shadow_levels;
    // Global illumination.
    std::unique_ptr<VoxelLight> m_light_plan;
    std::unique_ptr<VoxelGround> m_voxel_ground; // the land's height over the bricks lit
    std::unique_ptr<LandMap> m_land_map;         // and round the camera
    rhi::TransientMemory m_land_memory;          // this frame's copy of it (land_heights)
    std::unique_ptr<VoxelLightBudget> m_gi_budget; // bricks a frame held to gi_ms_per_frame
    float m_gi_turned_before = 0.0f, m_gi_withered_before = 0.0f, m_gi_fallen_before = 0.0f; // and how far the year had turned (FrameInput::season_turned, _withered, _fallen)
    float m_shadow_fallen = 0.0f;   // the leaves fallen in the shadow pages kept (fallen_of)
    Lighting m_gi_light_before{};   // the last frame's light outside, with m_gi_light_known (VoxelLight::jumped)
    bool m_gi_light_known = false;
    std::array<u32, 2> m_gi_lit_before{}; // bricks lit the last two frames (the GPU's timings are a frame or two late)
    float m_gi_timed = -1.0f;             // the "gi" time last taken in (the same frame's is not taken twice)
    u32 m_gi_allowed = 0;                 // bricks allowed this frame
    rhi::BufferHandle m_voxel_light; // two u32 slots per voxel (a thin voxel's back face's), beside the brick pool, then a byte a slot (made on first use)
    bool m_voxel_light_failed = false; // could not be made: not tried again until gi is turned off and on
    // Lamps in it (src/voxel_lamps.h): a lamp word per voxel (made with the
    // first lamp under global illumination), each frame's lists.
    rhi::BufferHandle m_voxel_lamps;
    bool m_voxel_lamps_failed = false;
    bool m_voxel_lamps_seen = false; // some frame has had lamps under global illumination
    std::unique_ptr<VoxelLamps> m_voxel_lamp_lists;
    std::unique_ptr<GlowLights> m_glow_lights;
    std::unique_ptr<LightBins> m_glow_bins; // for the light in the air
    std::vector<LocalLight> m_voxel_lit_by; // this frame's lamps and glows
    u32 m_gi_lamps = 0; // lamps listed this frame
    std::unique_ptr<VoxelBodies> m_voxel_body_lists;
    u32 m_gi_bodies = 0; // bodies listed this frame
    bool m_gi_on = false; // this frame
    rhi::PipelineHandle m_light_clear;
    rhi::PipelineHandle m_light_voxels;
    // The sky.
    rhi::PipelineHandle m_sky_view_pass;
    rhi::PipelineHandle m_cloud_map_pass;
    rhi::PipelineHandle m_high_cloud_map_pass;
    rhi::PipelineHandle m_cloud_shadow_pass;
    rhi::PipelineHandle m_cloud_stir_pass;
    rhi::PipelineHandle m_cover_pass;
    rhi::PipelineHandle m_cover_guide_pass;
    rhi::PipelineHandle m_shelter_pass;
    rhi::PipelineHandle m_clouds_pass;
    rhi::PipelineHandle m_cloud_filter_pass; // the march's light and distances over 3x3 texels of like depth (its dither's pattern gone)
    rhi::PipelineHandle m_sky_multi_pass;
    rhi::PipelineHandle m_sky_aerial_pass;
    rhi::PipelineHandle m_sky_ambient_pass;
    rhi::PipelineHandle m_aurora_pass;
    rhi::TextureHandle m_aurora_map;   // rgba16_float, the northern lights by direction (src/aurora_map.h)
    std::unique_ptr<struct AuroraMap> m_aurora_kept; // what is in it
    rhi::TextureHandle m_sky_view;     // rgba16_float, the sky's light by direction
    rhi::TextureHandle m_sky_multi;    // rgba16_float, light scattered many times (32 square)
    rhi::TextureHandle m_sky_aerial;   // rgba16_float, the air over the view's light (32 slices of 32 square, side by side)
    rhi::TextureHandle m_sky_aerial_through; // rgba16_float, and what comes through it, by colour
    rhi::PipelineHandle m_air_light_pass;
    rhi::PipelineHandle m_zone_fog_pass;
    rhi::TextureHandle m_zone_fog[2]; // rgba16_float, the weather zones' fog over the view and over a mirror's (sky.slang cs_zone_fog)
    rhi::TextureHandle m_air_light; // rgba16_float, the light in the air (fog_light.slang: 64 slices of 160 x 90, side by side)
    bool m_air_light_on = false;    // this frame's sky reads it: filled before shading
    rhi::TextureHandle m_sky_ambient;  // rgba16_float, 9 by 1: the sky's light from all round (spherical harmonics)
    rhi::TextureHandle m_cloud_map;    // rgba8_unorm, the clouds' pattern (made once)
    rhi::TextureHandle m_high_cloud_map; // rgba8_unorm, where the high clouds are of which kind (made once, in rows)
    rhi::TextureHandle m_wear[3]; // bc4, with mips: what grime lays on walls: snow, streaks, algae (built in: assets/wear_*.bc4)
    rhi::TextureHandle m_high_cloud_kinds[3]; // bc4, with mips: ice seen from below, wispy, streaky and round (built in: assets/cirrus_*.bc4)
    rhi::TextureHandle m_cloud_noise;  // rgba8_unorm, the clouds' billows: a 3D noise's slices (made with the pattern)
    // The cloud stir map, two kept in turn (each frame's made from the last):
    // rgba16_float, r cleared, g piled up, b and a the heights reached; the
    // one written last, its corner (texels in the clouds' frame), the sky's
    // clock when it was made and last frame, the healing not yet given
    // (cloud_stir_heal), whether it holds anything, and until when it is
    // kept with no body in the clouds.
    rhi::TextureHandle m_cloud_stir[2];
    u32 m_stir_which = 0;
    double m_stir_corner[2] = {0.0, 0.0};
    double m_stir_made = 0.0;
    double m_stir_time = 0.0;
    // Blown snow's place along and across the wind (SkyParams::drift_place), carried by the
    // camera's moves turned into the wind's frame: a turning wind pivots the streaks about
    // the camera, not about the world's origin kilometres off.
    double m_drift_place[2] = {0.0, 0.0};
    // The height what falls is leant from (gpu::SkyParams::fall_lift): follows the camera's
    // over a second or two, at most 8 m from it.
    double m_fall_ref = 0.0;
    double m_fall_camera_y = 0.0; // (last frame's: a move of metres in a frame is a cut)
    bool m_fall_ref_on = false;
    DVec3 m_drift_camera{};
    bool m_drift_on = false;
    double m_stir_heal_pending = 0.0;
    bool m_stir_kept = false;
    double m_stir_until = -1.0;
    rhi::TextureHandle m_cloud_shadow; // rgba16_float, sunlight through the clouds over the ground
    // rgba16_float, how open the air round the camera is (air_shelter.slang): this frame's (m_shelter_now) and the last's.
    std::array<rhi::TextureHandle, 2> m_shelter;
    u32 m_shelter_now = 0;
    u32 m_shelter_turn = 0;            // of the cells asked again a frame
    std::array<double, 3> m_shelter_corner{}; // the last frame's cells' lowest corner (whole metres)
    bool m_shelter_held = false;       // the last frame's are there to go on from
    bool m_shelter_on = false;         // made this frame
    rhi::TextureHandle m_cover;        // r32_float, camera-relative height of what is on top (rain and snow)
    // Each of its squares (0 the wide, 1 the near one) is drawn every other frame: where in the world the
    // one it holds has its corner, the camera's height its heights are from, and whether there is one.
    struct CoverSquare {
        double x = 0.0, y = 0.0, z = 0.0;
        bool drawn = false;
    };
    CoverSquare m_cover_square[2];
    void place_cover(const DVec3& cam, CoverSquare (&now)[2], bool (&draw)[2]) const;
    void hold_cover(gpu::SkyParams& p, const DVec3& cam, const CoverSquare (&now)[2], const bool (&draw)[2]);
    void draw_cover(rhi::CommandList& cmd, const gpu::SkyPush& to, const bool (&draw)[2], bool bodies);
    bool draw_cover_alone(rhi::CommandList& cmd, const FrameData& data, const FrameInput& frame, rhi::TransientMemory& params);
    bool m_cover_next = false;   // the square whose turn it is (true: the near one)
    bool m_cover_bodied = false; // big bodies were in the last ones drawn
    rhi::TextureHandle m_cover_falling; // the same with big bodies in it (what falls stops at a giant overhead too)
    rhi::TextureHandle m_clouds_a;     // rgba16_float, half resolution: the clouds' light and transmittance
    rhi::TextureHandle m_clouds_raw;   // rgba16_float, half resolution: m_clouds_a as the march leaves it (before the filter)
    rhi::TextureHandle m_clouds_raw_b; // the same of m_clouds_b (the distances)
    rhi::TextureHandle m_clouds_b;     // rgba16_float, half resolution: their distance and the scene's
    bool m_cloud_map_made = false;
    u32 m_high_cloud_rows = 0; // of m_high_cloud_map, made so far
    bool m_sky_ambient_made = false; // filled by a frame before (global illumination reads it before the sky's passes)
    float m_sky_multi_haze = -1.0f;  // the haze the multiple-scattering table was made for (-1: none; it depends on nothing else)
    bool m_sky_failed = false; // its textures could not be made: tried again when the frame's targets are remade
    bool m_overflow_logged = false;
    bool m_cull_buffers_logged = false;
    bool m_instances_logged = false;
    bool m_cpu_clusters_logged = false;
    bool m_materials_logged = false;
    bool m_decals_logged = false;
    bool m_lights_logged = false;
    u32 m_local_drawn = 0; // shadow tile faces drawn this frame
    u32 m_local_culls = 0; // GPU cullings for them (one per light)

    std::vector<Mesh> m_meshes;
    std::vector<u32> m_free_meshes; // removed slots, reused by add_mesh
    struct TextureSlot {
        rhi::TextureHandle handle; // its levels from first_mip down; invalid when removed
        u32 descriptor = rhi::k_no_descriptor;
        bool srgb = false;
        u32 generation = 1; // TextureId's high bits; never 0 or 4095
        rhi::TextureDesc desc; // the whole texture
        u32 first_mip = 0;
        u64 bytes = 0; // of handle
        // A change of levels (render() makes it): `target` the first mip it
        // goes to (first_mip: none). Finer: `next` takes the levels from
        // target down, `levels` the new ones (target to first_mip - 1),
        // `written` bytes of them uploaded so far.
        u32 target = 0;
        rhi::TextureHandle next;
        std::vector<u8> levels;
        u64 written = 0;
        // GPU feedback: the finest level wanted in this window of frames
        // and the last one (k_unseen: none).
        u8 wanted_now = k_unseen;
        u8 wanted_before = k_unseen;
        bool queued = false; // in m_texture_changes
    };
    static constexpr u8 k_unseen = 0xFF;
    // The live slot an id names, or null.
    const TextureSlot* texture_slot(TextureId id) const;
    TextureSlot* texture_slot(TextureId id);
    void release_texture_change(TextureSlot& t);
    void queue_texture_change(u32 slot);
    // render(): level changes, under the per-frame budgets.
    void change_textures();
    // Feedback: what the GPU asked two frames ago, and this frame's buffer.
    void read_texture_feedback();
    void note_wanted(TextureId id, u32 q);
    std::vector<TextureSlot> m_textures; // by TextureId's slot
    std::vector<u32> m_free_textures;    // removed slots, reused by add_texture
    std::deque<u32> m_texture_changes;   // slots with a change waiting or under way, oldest first
    bool m_texture_kind_logged = false;
    std::vector<u32> m_wrinkle_at; // this frame: each face's wrinkles in the skin looks' buffer (render scratch)
    std::vector<u32> m_glow_at;    // and each skin glow's
    u64 m_texture_bytes = 0;             // resident, all slots
    rhi::BufferHandle m_feedback;        // u32 per material: ceil(-log2 footprint) + 1, largest
    rhi::BufferHandle m_feedback_zero;   // zeros, copied over it each frame
    rhi::BufferHandle m_dfg;             // the split-sum BRDF table (src/brdf.h), made at init
    rhi::BufferHandle m_feedback_readback[3];
    u64 m_feedback_frame[3] = {~u64{0}, ~u64{0}, ~u64{0}};
    u64 m_feedback_taken = ~u64{0};
    u64 m_feedback_window = 0; // frames_completed() / window length when the window last turned
    // Per read-back slot: which textures each textured material used.
    struct FeedbackMaterial {
        u32 material = 0;
        std::array<TextureId, 4> textures{};
        TextureId detail = k_no_texture; // skin's detail normals
        u32 detail_levels = 0;           // finer than the uvs' by its tiling
        TextureId displacement = k_no_texture; // skin relief's, over the uvs
        std::array<TextureId, 4> hair{k_no_texture, k_no_texture, k_no_texture, k_no_texture}; // hair cards' flow, root, ID maps, shine mask
    };
    std::vector<FeedbackMaterial> m_feedback_materials[3];
    std::vector<FeedbackMaterial> m_feedback_now; // this frame's (moved into its slot)
    u32 m_feedback_count = 0;                     // this frame's materials asked (0: none)
    u64 m_texture_streamed = 0;                   // this frame's level uploads, bytes
    bool m_feedback_on = false;                   // this frame
    std::vector<MeshId> m_builtin; // by BuiltinMesh
    // Per-frame scratch, kept to avoid allocating every frame.
    std::vector<u32> m_valid;    // instances (into frame.instances) with a live mesh, drawn as meshes
    // A world cell's instances (FrameInput::cells, kept by the cell's place in that list and checked by its
    // version and size) as last looked at: what each frame's passes over the instances would otherwise read
    // from every one of them, again and again.
    struct CellLook {
        // Meshes and materials at most (more: not usable, its instances looked at one by one every frame).
        // (It was four: a floor of a tower, a dozen materials, was read instance by instance every frame.)
        static constexpr u32 k_kept = 64;
        u64 version = 0;         // of the cell looked at (0: none)
        u32 first = 0;           // ...its place in FrameInput::instances
        u32 count = 0;
        bool usable = false;     // false: more meshes or materials than kept, or a mesh not there yet
        u64 meshes_version = 0;  // the mesh table's when a mesh was not there (looked at again once it moves)
        DVec3 lo{}, hi{};        // around its instances' bounding spheres
        DVec3 at_lo{}, at_hi{};  // around their positions
        std::vector<MeshId> meshes;
        std::vector<geometry::Sphere> bounds; // each mesh's when looked at (another: looked at again)
        std::vector<u32> materials;
        u32 mesh_count = 0, material_count = 0; // (the lists' sizes)
        // The first of them are those of its instances not kept; the kept ones' (a ground tile's) come after,
        // so a cell whose kept ones alone changed (CellRange::prev_version) has them made again alone.
        u32 loose_meshes = 0, loose_materials = 0;
        // By mesh: bit material, drawn together by an instance not kept (none: 0).
        std::vector<u64> pairs;
        bool any_pairs = false;
        std::vector<u32> material_uses; // by material: how many of its instances not kept have it
        // Each instance's material by its slot in `materials`, from its first (holes': unused): what is asked
        // of a cell's materials (is it glass, does it cast) is answered without reading every instance.
        std::vector<u8> material_of;
        double most_radius = 0.0; // the largest of its spheres (as the far field judges them)
        float most_scale = 0.0f;  // its instances' largest scale (not kept ones': wind, by its meshes' tallest top)
        bool kept_as_mesh = false; // one moves (or its sphere is no number): never left to the voxel world
        bool finite = true;        // every instance's place and sphere finite (else not usable)
        std::vector<u32> holes; // its instances with no mesh (k_no_mesh: never drawn), from its first
        std::vector<u32> kept;  // its always_mesh ones (drawn wherever they are; not in lo/hi), from its first
        // Its instances by square: k_squares x k_squares of its places' box (x and z), each square with the
        // box round its spheres (as lo/hi; none in it: lo past hi). A cell across the far field's distance
        // is looked at by square: the instances of one within it drawn, of one past it the voxel world's
        // where it holds them (the bricks under the square asked once), only those of the rest one by one.
        static constexpr u32 k_squares = 4;
        struct Square {
            DVec3 lo{}, hi{};
            DVec3 at_lo{}, at_hi{}; // round its instances' places
            // The box round its instances' copies in the voxel world (VoxelScene::stand_ins_box) as of
            // `stand_ins_stamp` (0: not worked out), and whether there is one: a square wholly past the
            // distance is asked of the voxel world every frame, with the same instances.
            u64 stand_ins_stamp = 0;
            bool stand_ins = false;
            DVec3 stand_ins_lo{}, stand_ins_hi{};
        };
        std::array<Square, k_squares * k_squares> squares{};
        std::vector<u8> square; // each instance's, from its first (holes' and kept ones': unused)
        // Each instance's sphere as the far field judges it (left_to_voxels), from its first (holes' and
        // kept ones': unused), while the cell is across the distance (split_places; empty else: only the
        // ring of cells at the far field's edge keeps them): a square across it measures its instances by
        // these, not by reading each instance and its mesh again frame after frame.
        struct Place {
            DVec3 centre{};
            double radius = 0.0;
        };
        std::vector<Place> places;
    };
    void split_places(const FrameInput& frame, const CellRange& cell, CellLook& look); // CellLook::places
    std::vector<CellLook> m_cell_looks; // by the cell's place in FrameInput::cells
    // Last frame's looks by their cell's version, moved to the cell's place this frame: the cells'
    // order changes as cells come and go, and every look after one that came or went was worked
    // out again (most of a forest's 450 cells a frame, a frame of tens of ms flying low).
    std::vector<CellLook> m_next_looks;
    std::unordered_map<u64, u32> m_look_at;
    struct LookSphere {
        u32 at = 0; // from the cell's first
        DVec3 centre{};
        double radius = 0.0;
    };
    std::vector<LookSphere> m_look_spheres; // cell_look's, while it works
    std::array<std::vector<u32>, CellLook::k_squares * CellLook::k_squares> m_square_lists; // a split cell's, by square
    std::vector<u8> m_split_marks; // a split cell's instances this frame (render: 0 hole, 1 drawn, 2 past)
    // This frame's cells with every instance drawn as a mesh (but those with no mesh), in order: each the
    // run of m_valid from `at`, `drawn` long.
    struct DrawnCell {
        u32 at = 0;
        u32 drawn = 0;
        const CellLook* look = nullptr;
    };
    std::vector<DrawnCell> m_drawn_cells;
    std::vector<u32> m_valid_alone; // the rest of m_valid: instances looked at one by one this frame
    const CellLook* cell_look(const FrameInput& frame, const CellRange& cell, CellLook& look);
    // Calls `whole(cell)` for each run of m_valid that is a drawn cell, and `one(index)` for the rest.
    template <class Whole, class One> void each_valid(Whole&& whole, One&& one) const {
        usize j = 0, k = 0;
        while (j < m_valid.size()) {
            if (k < m_drawn_cells.size() && j == m_drawn_cells[k].at) {
                whole(m_drawn_cells[k]);
                j += m_drawn_cells[k].drawn;
                ++k;
            } else {
                one(m_valid[j]);
                ++j;
            }
        }
    }
    bool m_far_field = false;    // this frame
    std::vector<gpu::VoxelLevel> m_voxel_levels; // this frame's, reused
    u32 m_far_culled = 0;        // this frame: instances left to the voxel world
    u32 m_cells_whole = 0, m_cells_past = 0, m_cells_held = 0, m_cells_split = 0, m_cells_looked = 0; // this frame: RenderStats' own
    u32 m_cells_renewed = 0;
    // A look whose cell changed only in part (CellRange::prev_version: a ground tile made finer, a piece
    // that moves) made new from the changed instances alone: false (the look as it was, or part made: to be
    // looked at afresh) when they changed otherwise. Its boxes grow and never shrink, within its places' box.
    bool renew_look(const FrameInput& frame, const CellRange& cell, CellLook& look);
    // The kept instances' meshes and materials after the others' (false: more than CellLook::k_kept).
    bool add_kept(const FrameInput& frame, CellLook& look);
    std::vector<u32> m_selected; // CPU culling: clusters of one instance
    std::vector<u32> m_entries;  // CPU culling: (instance, cluster) pairs, flattened
    std::vector<u32> m_wanted;   // CPU culling: groups of one instance not loaded
    std::vector<u32> m_touched;  // CPU culling: loaded groups it used
    std::vector<gpu::MeshEntry> m_table; // the mesh table
    std::vector<gpu::WetBody> m_wet_bodies;
    std::vector<u8> m_table_bytes;       // and the characters' wetness after it
    double m_wet_clock = 0.0;
    u32 m_soaks = 0;
    std::vector<float> m_wet_upload;
    u32 wet_tick(double ago) const;
    void soak_skins(rhi::CommandList& cmd);
    std::vector<gpu::Material> m_gpu_materials;
    std::vector<gpu::MaterialWind> m_gpu_wind; // per material, the default last
    std::vector<gpu::MaterialGrime> m_gpu_grime; // per material, the default last
    std::vector<gpu::MaterialGlow> m_gpu_glow;   // per material, the default last
    std::vector<gpu::MaterialRoad> m_gpu_roads;  // per material
    std::vector<float> m_gpu_relief_reach;     // skin relief's per material, the default last (FrameData::relief_reach)
    std::vector<u8> m_material_sways;          // per material (the default last): 1 if it sways
    struct SwayBox {
        u64 square = 0; // the 32 m square of its centre
        DVec3 min{};
        DVec3 max{};
        float reach = 0.0f;
    };
    std::vector<SwayBox> m_sway_boxes; // this frame's swaying instances near the camera (scratch)
    std::vector<SwayBox> m_sway_grid;  // the squares round the camera (scratch; reach < 0: none)
    std::vector<std::pair<float, float>> m_material_lean; // per material: sway reach per metre of height, and at 0 (scratch)
    std::vector<bool> m_used;            // meshes drawn this frame
    RenderStats m_stats;
    CpuSectionMs m_cpu_ms{};
    RenderStats m_gpu_stats; // newest read back
};

} // namespace giant::render
