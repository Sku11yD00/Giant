// Data shared by the renderer's shaders: frame constants, instances, the
// mesh table and per-mesh cluster data, and the LOD and culling tests.
// Layouts match engine/render/src/gpu_layout.h; keep the two in step.
#pragma once
#include "giant/bindless.slang"

static const float k_terminal_error = 3.0e38; // clusters that are never replaced

// --- Frame constants (k_frame_bytes, in transient memory) ---------------------

struct Frame {
    float4 view_proj[4];  // columns: camera-relative world to clip
    float4 view_rows[3];  // camera-relative world to view (rows; view looks down -Z)
    float4 prev_view_rows[3]; // the same for the frame the HZB was built from
    float4 planes[5];     // frustum, xyz inward normal, w offset
    float4 camera_delta;  // xyz: this camera minus last frame's camera; w: 1 if last frame's HZB is usable
    float4 ray_x;         // camera-relative ray through pixel ndc (x, y): ray_x * x + ray_y * y + ray_z
                          // (their w: the eye's place, camera-relative: eye_of below)
    float4 ray_y;
    float4 ray_z;
    float4 sun_direction;
    float4 sun_light;
    float4 sky_light;
    float4 ground_light;
    float exposure;
    uint debug_view;      // 0 lit, 1 clusters, 2 LOD levels, 3 triangles
    float threshold;      // LOD error, pixels
    float pixels_per_unit;
    float near_plane;
    float width;
    float height;
    float p00;            // projection x scale
    float p11;            // projection y scale
    uint hzb_width;       // mip 0
    uint hzb_height;
    uint hzb_mips;
    uint instance_count;
    uint occlusion;       // 1: test against the HZB
    uint pool;            // read descriptor of the geometry pool (streamed cluster data)
    uint frame_number;    // marks the groups a frame used (streaming)
    uint skip_offset;     // byte offset, in the instance buffer, of the bits of instances not drawn this frame
    uint sky_ambient;     // read descriptor: the sky's light from all round (9 by 1, sky.slang's cs_sky_ambient)
    uint sky_flags;       // bit 0: ambient light from sky_ambient (else sky_light and ground_light)
    uint tone_mapper;     // RenderSettings::tone_mapper (tone_map.slang's k_tone_*)
    // Wind (wind_offset below).
    float4 wind;          // velocity xyz (m/s), w: gustiness
    float4 wind_clock;    // the gusts' drift (x, z metres), the sway and flutter clocks (turns)
    float4 wind_camera;   // the camera's place modulo 64 m, w: how far out things sway (0: none)
    uint wind_table;      // read descriptor of per-material (sway, flutter), the default last
    uint wind_table_offset;
    uint wind_table_count;
    float sea_level;      // the highest sea's level, camera-relative (k_no_sea: none)
    // Growing (grow_by below): x metres every vertex grows by, y metres more for each metre it is in front of the eye.
    // z: supersampling, the frame's pixels down one of the target's (shown_pixels below; 0 in a shadow's frame).
    float4 grow;
    // The tone mapper's look (tone_map.slang tone_map_by): x the white
    // point, y contrast, z saturation, w PBR Neutral's toe.
    float4 tone;
    // The screen (tone_map.slang display_output): x 1 HDR10, y paper
    // white nits, z the brightest shown over it.
    float4 display;
    // How far the year has turned what is green (season_color.slang; 0, 0: not); then the camera's
    // place (x, z) wrapped at 4096 m.
    float4 season;
    // x: how many of the leaves that turn have fallen, 0 to 1 (fallen_leaf); y to w unused.
    float4 bare;
    // Snow on what light bounces off (voxel_gi.slang's snowed_at): x its share of open ground (0: none), y the bits
    // of the cover map's descriptor, z metres to add to its heights; then its wide square's corner (x, z).
    float4 snow;
    float4 snow_corner;
};
static const float k_no_sea = -1.0e30;

// Night vision: in light too dim for colour eyes see with the rods, and
// things go a cool grey (the Purkinje shift). The frame says how much
// (sky_light.w: the night_vision setting by how dim the light from above
// is, renderer.cpp); a colour lit by the moon and the night sky is drawn
// that far toward a moon-blue grey of its own luminance. Lamps and what
// glows keep theirs (not passed through this).
static const float3 k_rod_tint = float3(0.72, 0.88, 1.3);

// `amount` 0 to 1 of the way (the frame's, or the sky's own: Sky::night).
float3 night_seen_by(float amount, float3 c) {
    if (amount <= 0.0) {
        return c;
    }
    const float3 lum_weights = float3(0.2126, 0.7152, 0.0722);
    const float3 grey = k_rod_tint * (dot(c, lum_weights) / dot(k_rod_tint, lum_weights));
    return lerp(c, grey, saturate(amount));
}

float3 night_seen(Frame f, float3 c, float share = 1.0) { return night_seen_by(f.sky_light.w * share, c); }
static const uint k_frame_bytes = 624;

float4 load4(ByteAddressBuffer b, uint at) { return asfloat(b.Load4(at)); }

// normalize() that returns `fallback` instead of NaN for a zero vector
// (the camera on a surface, or looking straight into the sun).
float3 safe_normalize(float3 v, float3 fallback) {
    const float len2 = dot(v, v);
    return len2 > 1e-12 ? v * rsqrt(len2) : fallback;
}


// Real spherical harmonics, bands 0 to 2 (`j` 0 to 8; a constant `j`
// folds to its one term).
float sh_basis(float3 d, uint j) {
    if (j == 0u) return 0.282095;
    if (j == 1u) return 0.488603 * d.y;
    if (j == 2u) return 0.488603 * d.z;
    if (j == 3u) return 0.488603 * d.x;
    if (j == 4u) return 1.092548 * d.x * d.y;
    if (j == 5u) return 1.092548 * d.y * d.z;
    if (j == 6u) return 0.315392 * (3.0 * d.z * d.z - 1.0);
    if (j == 7u) return 1.092548 * d.x * d.z;
    return 0.546274 * (d.x * d.x - d.y * d.y);
}

Frame load_frame(uint descriptor, uint offset) {
    ByteAddressBuffer b = read_buffer(descriptor);
    Frame f;
    uint at = offset;
    [unroll] for (uint i = 0; i < 4; ++i) { f.view_proj[i] = load4(b, at); at += 16; }
    [unroll] for (uint i = 0; i < 3; ++i) { f.view_rows[i] = load4(b, at); at += 16; }
    [unroll] for (uint i = 0; i < 3; ++i) { f.prev_view_rows[i] = load4(b, at); at += 16; }
    [unroll] for (uint i = 0; i < 5; ++i) { f.planes[i] = load4(b, at); at += 16; }
    f.camera_delta = load4(b, at); at += 16;
    f.ray_x = load4(b, at); at += 16;
    f.ray_y = load4(b, at); at += 16;
    f.ray_z = load4(b, at); at += 16;
    f.sun_direction = load4(b, at); at += 16;
    f.sun_light = load4(b, at); at += 16;
    f.sky_light = load4(b, at); at += 16;
    f.ground_light = load4(b, at); at += 16;
    const float4 p0 = load4(b, at); at += 16;
    const float4 p1 = load4(b, at); at += 16;
    const float4 p2 = load4(b, at); at += 16;
    const uint4 p3 = b.Load4(at); at += 16;
    const uint4 p4 = b.Load4(at); at += 16;
    f.exposure = p0.x;
    f.debug_view = asuint(p0.y);
    f.threshold = p0.z;
    f.pixels_per_unit = p0.w;
    f.near_plane = p1.x;
    f.width = p1.y;
    f.height = p1.z;
    f.p00 = p1.w;
    f.p11 = p2.x;
    f.hzb_width = asuint(p2.y);
    f.hzb_height = asuint(p2.z);
    f.hzb_mips = asuint(p2.w);
    f.instance_count = p3.x;
    f.occlusion = p3.y;
    f.pool = p3.z;
    f.frame_number = p3.w;
    f.skip_offset = p4.x;
    f.sky_ambient = p4.y;
    f.sky_flags = p4.z;
    f.tone_mapper = p4.w;
    f.wind = load4(b, at); at += 16;
    f.wind_clock = load4(b, at); at += 16;
    f.wind_camera = load4(b, at); at += 16;
    const uint4 w = b.Load4(at); at += 16;
    f.grow = load4(b, at); at += 16;
    f.tone = load4(b, at); at += 16;
    f.display = load4(b, at); at += 16;
    f.season = load4(b, at); at += 16;
    f.bare = load4(b, at); at += 16;
    f.snow = load4(b, at); at += 16;
    f.snow_corner = load4(b, at);
    f.wind_table = w.x;
    f.wind_table_offset = w.y;
    f.wind_table_count = w.z;
    f.sea_level = asfloat(w.w);
    return f;
}

// The physical sky's light from all round (sky.slang's cs_sky_ambient, 9
// texels of spherical harmonics) for a surface facing `n`, over pi.
float3 sh_irradiance(uint descriptor, float3 n) {
    Texture2D<float4> t = read_texture(descriptor);
    float3 sum = float3(0.0, 0.0, 0.0);
    [unroll] for (uint j = 0; j < 9u; ++j) {
        sum += t.Load(int3(int(j), 0, 0)).rgb * sh_basis(n, j);
    }
    return max(sum, float3(0.0, 0.0, 0.0));
}

// The ambient light a surface facing `n` gets, over pi (its diffuse light
// is its albedo times this): the sky's own from all round (the physical
// sky), or the flat sky and ground colours' hemisphere.
float3 ambient_light(Frame f, float3 n) {
    if ((f.sky_flags & 1u) == 0u) {
        return lerp(f.ground_light.rgb, f.sky_light.rgb, n.y * 0.5 + 0.5);
    }
    return sh_irradiance(f.sky_ambient, n);
}

// A lightning flash's colour (a cool white).
static const float3 k_flash_color = float3(0.8, 0.86, 1.0);
// Lightning's flash on what faces `dir` (ground_light.w: Lighting::flash, capped by the
// exposure): from above, over pi as the ambient light is. Added by what shades this frame's
// pixels, after any bounce light takes the ambient's place; the voxel world's light
// (ambient_light) never has it, so it is gone with the frame.
float3 flash_light(Frame f, float3 dir) {
    // (Steeper than the sky's: it comes from the storm's base overhead, so walls take a
    // quarter and what faces down nothing, and the land keeps its shape under it; an even
    // fill turned open ground one flat grey: pictures bolt1.)
    const float up = dir.y * 0.5 + 0.5;
    return k_flash_color * (f.ground_light.w * up * up);
}

// The same for two directions (shading's normal and reflection), the
// table read once.
void ambient_light2(Frame f, float3 n, float3 r, out float3 along_n, out float3 along_r) {
    if ((f.sky_flags & 1u) == 0u) {
        along_n = lerp(f.ground_light.rgb, f.sky_light.rgb, n.y * 0.5 + 0.5);
        along_r = lerp(f.ground_light.rgb, f.sky_light.rgb, r.y * 0.5 + 0.5);
        return;
    }
    Texture2D<float4> t = read_texture(f.sky_ambient);
    float3 a = float3(0.0, 0.0, 0.0);
    float3 b = float3(0.0, 0.0, 0.0);
    [unroll] for (uint j = 0; j < 9u; ++j) {
        const float3 c = t.Load(int3(int(j), 0, 0)).rgb;
        a += c * sh_basis(n, j);
        b += c * sh_basis(r, j);
    }
    along_n = max(a, float3(0.0, 0.0, 0.0));
    along_r = max(b, float3(0.0, 0.0, 0.0));
}

// --- Instances (k_instance_bytes each) -----------------------------------------

// Leaves coming down (Frame::bare): in clumps of k_twig metres, each tree in its own time, a few hanging on.
static const float k_twig = 0.35;
float fallen_of_copy(float fallen, float tone) { return 0.97 * smoothstep(0.0, 1.0, fallen * 1.6 - 0.6 * frac(tone * 53.0)); }
bool fallen_leaf(int3 cell, uint copy, float fallen) {
    uint3 v = uint3(cell) * uint3(1664525u, 1013904223u, 2654435761u) + uint3(copy * 374761393u + 1013904223u, 1664525u, 374761393u);
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    return float((v.x ^ (v.x >> 13u)) & 0xFFFFFFu) / 16777216.0 < fallen;
}

// Kept from frame to frame, by world cell: the translation is from the
// instance's cell anchor, whose camera-relative position (rewritten each
// frame) sits in the same buffer at byte offset `anchor`.
struct Instance {
    float4 model[3]; // rows of the 3x4 mesh-to-camera-relative matrix (once loaded)
    uint mesh;
    uint material;   // into the frame's material table
    uint copy_tone;  // this copy's tone, 0 to k_copy_tones - 1 (gpu::k_copy_tone_shift; the material's copy_tone)
    uint part;       // of an assembled plant's parts, 0 to 3 (assembly.slang): the same branch loses other leaves each time
    float max_scale; // largest absolute axis scale: bounds and errors grow by it
    bool always_mesh; // never left to the far field (terrain tiles)
    bool laid;        // on the ground (a road): its depth raised in the eye's views (raster.slang)
    bool blotches_own;  // its grime's blotches laid in its own space (render::Blotches::own), not the world
    bool blotches_none; // it takes none (render::Blotches::none)
    bool paved;         // it stands on a road (render::Blotches::paved): the ground does not creep up it
};
static const uint k_instance_bytes = 64;
// gpu_layout.h's: an instance's material word holds the index, then the copy's tone over it.
static const uint k_material_index_mask = 0x000FFFFFu;
static const uint k_copy_tone_shift = 20u;
static const uint k_copy_tones = 256u;
static const uint k_blotches_own_bit = 0x20000000u;
static const uint k_blotches_none_bit = 0x10000000u;
// How far up what stands on the ground it creeps, metres, from a material's flags (gpu::k_material_seam_shift).
static const uint k_material_seam_bits = 0x07F80000u;
float seam_lip(uint flags) { return float((flags & k_material_seam_bits) >> 19u) * (0.5 / 255.0); }

Instance load_instance(ByteAddressBuffer b, uint at) {
    Instance i;
    [unroll] for (uint r = 0; r < 3; ++r) { i.model[r] = load4(b, at + r * 16); }
    const uint4 tail = b.Load4(at + 48);
    i.mesh = tail.x;
    i.material = tail.y & k_material_index_mask; // over it its tone, then always_mesh and laid (gpu::k_always_mesh_bit, k_laid_bit)
    i.copy_tone = (tail.y >> k_copy_tone_shift) & (k_copy_tones - 1u);
    i.always_mesh = (tail.y & 0x80000000u) != 0u;
    i.laid = (tail.y & 0x40000000u) != 0u;
    const uint blotches = tail.y & (k_blotches_own_bit | k_blotches_none_bit);
    i.blotches_own = blotches == k_blotches_own_bit;
    i.blotches_none = blotches == k_blotches_none_bit;
    i.paved = blotches == (k_blotches_own_bit | k_blotches_none_bit);
    i.max_scale = asfloat(tail.z);
    i.part = tail.w & 3u; // (an offset's spare bits)
    const float3 anchor = asfloat(b.Load3(tail.w & ~3u));
    i.model[0].w += anchor.x;
    i.model[1].w += anchor.y;
    i.model[2].w += anchor.z;
    return i;
}

// False for instances not drawn this frame (their mesh is not ready, or
// the voxel world stands in for them): a bit each, after the instances.
bool instance_drawn(Frame f, ByteAddressBuffer b, uint index) {
    return (b.Load(f.skip_offset + (index >> 5) * 4) & (1u << (index & 31u))) == 0u;
}

float3 to_world(Instance i, float3 p) {
    const float4 p1 = float4(p, 1.0);
    return float3(dot(i.model[0], p1), dot(i.model[1], p1), dot(i.model[2], p1));
}

// The normal matrix is the inverse transpose of the model's 3x3; its
// cofactor matrix is that times the determinant, which normalising removes
// (the sign is kept, so mirrored instances keep outward normals). Returns a
// unit vector, or zero.
float3 to_world_normal(Instance i, float3 n) {
    const float3 c0 = float3(i.model[0].x, i.model[1].x, i.model[2].x);
    const float3 c1 = float3(i.model[0].y, i.model[1].y, i.model[2].y);
    const float3 c2 = float3(i.model[0].z, i.model[1].z, i.model[2].z);
    const float3 k0 = cross(c1, c2);
    const float3 k1 = cross(c2, c0);
    const float3 k2 = cross(c0, c1);
    const float det = dot(c0, k0);
    // Normalised here, relative to its own length: the cofactors grow with
    // the square of the scale, so a millimetre-scale instance must not fall
    // under an absolute threshold later.
    const float3 r = (k0 * n.x + k1 * n.y + k2 * n.z) * (det < 0.0 ? -1.0 : 1.0);
    const float len2 = dot(r, r);
    return len2 > 0.0 ? r * rsqrt(len2) : r;
}

// --- Meshes ------------------------------------------------------------------------
//
// The mesh table (k_mesh_bytes per mesh id) holds each mesh's descriptors:
//   residency: u32 per group: byte offset of its geometry in the pool, or
//              k_not_resident while it is not loaded (streaming)
//   clusters:  k_cluster_bytes each
//   groups:    k_group_bytes each
//   nodes:     k_node_bytes each (the LOD tree; roots are nodes 0 to levels - 1)
// group_base numbers the mesh's groups across all meshes (requests, usage).
//
// A loaded group's geometry, in the pool: per cluster, its vertices
// (k_mesh_vertex_bytes each: position as floats, normal and tangent as
// octahedral snorm16 pairs, the tangent's lowest y bit the bitangent sign,
// uv as floats, the way it grows: geometry::PackedVertex) at vertex_offset, and its triangles
// (u32 each: three cluster-local indices, 8 bits apart) at triangle_offset.

static const uint k_not_resident = 0xFFFFFFFFu;

struct MeshEntry {
    uint residency;
    uint group_base;
    float top; // its highest vertex's y (0 for meshes that never sway)
    uint clusters;
    uint groups;
    uint nodes;
    uint levels; // 0: no mesh (removed); nothing is drawn
    float pose_reach; // skinned: how far a pose may move a vertex from bind (LOD spheres widen by it); else 0
    float4 bounds; // whole mesh: centre, radius
    float3 box_center; // the box round its vertices (mesh units)
    float3 box_half;   // x < 0: none (skinned): only the sphere is tested
    uint wet; // a character's own wetness (WetBody): bytes from the mesh table's start; 0: none
};
static const uint k_mesh_bytes = 80;
static const uint k_mesh_paint_at = 76; // gpu::MeshEntry::paint

MeshEntry load_mesh(ByteAddressBuffer b, uint at) {
    MeshEntry m;
    const uint4 a = b.Load4(at);
    const uint4 c = b.Load4(at + 16);
    m.residency = a.x;
    m.group_base = a.y;
    m.top = asfloat(a.z);
    m.clusters = a.w;
    m.groups = c.x;
    m.nodes = c.y;
    m.levels = c.z;
    m.pose_reach = asfloat(c.w);
    m.bounds = load4(b, at + 32);
    const uint4 box = b.Load4(at + 48);
    m.box_center = asfloat(box.xyz);
    m.wet = box.w;
    m.box_half = asfloat(b.Load3(at + 64));
    return m;
}

// Where a group's geometry is in the pool, or k_not_resident.
uint group_offset(MeshEntry m, uint group) {
    return read_buffer_nonuniform(m.residency).Load(group * 4);
}

// How wet a character is (gpu::WetBody, after the mesh table): what water touched, vertex by vertex
// (skin_wet.slang's cs_wet), and what fell on all of it.
struct WetBody {
    uint marks;       // read descriptor: a word per vertex of its skin source; k_no_descriptor: no water touched it
    uint tick;        // the wet clock now
    float dry;        // seconds bare skin takes to dry
    float rain;       // how soaked the rain left it, 0 to 1
    float rain_since; // seconds since it last rained on it
    float snow;       // what snow lies on it, 0 to 1
    float frost;      // how far what is wet on it has frozen, 0 to 1
    uint source;      // read descriptor: its skin source (each vertex at bind)
    float low;        // at bind, its lowest and how high it stands (mesh units): what dries first
    float tall;
};
static const uint k_wet_body_bytes = 48;
static const float k_wet_reach = 4.0; // bands a mark tells how far under or over the water it was, either way
static const uint k_wet_tick_mask = 0xFFFFFFu;
static const float k_wet_ticks = 16.0; // a second (gpu::k_wet_ticks)
WetBody load_wet_body(ByteAddressBuffer b, uint at) {
    WetBody w;
    const uint4 a = b.Load4(at);
    const uint4 c = b.Load4(at + 16);
    const uint2 d = b.Load2(at + 32);
    w.marks = a.x;
    w.tick = a.y;
    w.dry = asfloat(a.z);
    w.rain = asfloat(a.w);
    w.rain_since = asfloat(c.x);
    w.snow = asfloat(c.y);
    w.frost = asfloat(c.z);
    w.source = c.w;
    w.low = asfloat(d.x);
    w.tall = asfloat(d.y);
    return w;
}
// How far under the water a vertex's mark was, in bands, -k_wet_reach to k_wet_reach (0: at the surface).
float wet_depth(uint mark) { return (float(mark & 255u) - 128.0) * (k_wet_reach / 127.0); }

struct Cluster {
    uint vertex_offset;   // bytes, from its group's geometry
    uint vertex_count;
    uint triangle_offset; // bytes, from its group's geometry
    uint triangle_count;
    uint group;
    uint refined;        // the group it was simplified from; ~0 for original triangles
    uint level;          // depth of its group: 0 holds the original triangles
    uint skin_first;     // skinned meshes: its first vertex in the skin source (skin.slang)
    float4 bounds;       // centre, radius
};
static const uint k_cluster_bytes = 48;
static const uint k_no_group = 0xFFFFFFFFu;

Cluster load_cluster(ByteAddressBuffer b, uint index) {
    const uint at = index * k_cluster_bytes;
    Cluster c;
    const uint4 a = b.Load4(at);
    const uint4 d = b.Load4(at + 16);
    c.vertex_offset = a.x;
    c.vertex_count = a.y;
    c.triangle_offset = a.z;
    c.triangle_count = a.w;
    c.group = d.x;
    c.refined = d.y;
    c.level = d.z;
    c.skin_first = d.w;
    c.bounds = load4(b, at + 32);
    return c;
}

// Two snorm16 values in a uint (x low), each in [-1, 1].
float2 unpack_snorm2x16(uint u) {
    return max(float2(float(asint(u << 16) >> 16), float(asint(u) >> 16)) / 32767.0, -1.0);
}
uint pack_snorm2x16(float2 v) {
    const int2 q = int2(round(clamp(v, -1.0, 1.0) * 32767.0));
    return (uint(q.x) & 0xFFFFu) | ((uint(q.y) & 0xFFFFu) << 16);
}
// Octahedral coordinates of a unit vector, and back.
float2 octahedral_encode(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0.0) {
        e = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    return e;
}
float3 octahedral_decode(float2 e) {
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    const float t = max(-n.z, 0.0);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}
float3 unpack_vertex_normal(uint u) { return octahedral_decode(unpack_snorm2x16(u)); }
// xyz the tangent, w the bitangent sign.
float4 unpack_vertex_tangent(uint u) {
    return float4(octahedral_decode(unpack_snorm2x16(u)), (u & 0x10000u) != 0 ? -1.0 : 1.0);
}
uint pack_vertex_normal(float3 n) { return pack_snorm2x16(octahedral_encode(n)); }
uint pack_vertex_tangent(float3 t, float sign) {
    const uint u = pack_vertex_normal(t);
    return (u & ~0x10000u) | (sign < 0.0 ? 0x10000u : 0u);
}

static const uint k_mesh_vertex_bytes = 32;

// A cluster's geometry, from its group's place in the pool (`base`).
uint cluster_vertex_at(uint base, Cluster c, uint local_vertex) {
    return base + c.vertex_offset + local_vertex * k_mesh_vertex_bytes;
}
float3 cluster_position(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    return asfloat(pool.Load3(cluster_vertex_at(base, c, local_vertex)));
}
float3 cluster_normal(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    return unpack_vertex_normal(pool.Load(cluster_vertex_at(base, c, local_vertex) + 12));
}
float4 cluster_tangent(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    return unpack_vertex_tangent(pool.Load(cluster_vertex_at(base, c, local_vertex) + 16));
}
float2 cluster_uv(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    return asfloat(pool.Load2(cluster_vertex_at(base, c, local_vertex) + 20));
}
// A laid mesh's soft edge (a road's: editor/src/road_meshes.h): a vertex on it has its u moved a
// whole k_laid_soft_shift repeats out for each of up to k_laid_soft_levels levels. The uv as the
// textures take it, and how soft the vertex is, 0 (not on a soft edge) to 1.
static const float k_laid_soft_shift = 4096.0;
static const float k_laid_soft_levels = 7.0;
float2 laid_uv(float2 uv, out float soft) {
    const float moved = round(uv.x / k_laid_soft_shift);
    soft = min(abs(moved), k_laid_soft_levels) / k_laid_soft_levels;
    return float2(uv.x - moved * k_laid_soft_shift, uv.y);
}
// How much of the ground shows through a laid mesh where its softness (its corners', mixed) is
// `soft`, at a place in the world (metres, any origin that does not move with the eye): none in
// from the edge, all of it at an edge of full softness, with a ragged outline between (patches
// about a hand and a pace across; the same wherever the eye is: its cells repeat with the place's
// 4096 m, k_macro_period), so the surface frays into the ground instead of ending at a line.
float laid_hash(float2 p) {
    return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
}
// (Its cells repeat every `period`: the place is known only modulo the renderer's 4096 m.)
float laid_noise(float2 p, float period) {
    const float2 i = floor(p);
    const float2 u = frac(p);
    const float2 s = u * u * (3.0 - 2.0 * u);
    const float2 i0 = i - period * floor(i / period);
    const float2 i1 = (i + 1.0) - period * floor((i + 1.0) / period);
    return lerp(lerp(laid_hash(i0), laid_hash(float2(i1.x, i0.y)), s.x),
                lerp(laid_hash(float2(i0.x, i1.y)), laid_hash(i1), s.x), s.y);
}
float laid_ground_share(float soft, float2 xz) {
    if (soft <= 0.0) {
        return 0.0;
    }
    const float ragged = laid_noise(xz * 1.25, 5120.0) * 0.4 + laid_noise(xz * 6.0, 24576.0) * 0.35 +
                         laid_noise(xz * 20.0, 81920.0) * 0.25;
    return smoothstep(ragged * 0.7, ragged * 0.7 + 0.3, soft);
}
// A bed of stones set in bitumen at `p` (a stone a cell or so across, the cells repeating every
// `period`): what the colour is multiplied by there. Each cell holds one stone's middle; the
// nearest is the stone at `p` (its tone its own: most near the mean, a few pale), and where the
// next nearest is almost as near, the dark bitumen between two.
float laid_stones(float2 p, float period) {
    const float2 cell = floor(p);
    const float2 within = p - cell;
    float nearest = 9.0;
    float next = 9.0;
    float tone = 0.5;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const float2 by = float2(float(dx), float(dy));
            const float2 at = cell + by - period * floor((cell + by) / period);
            const float2 middle = float2(laid_hash(at), laid_hash(at + float2(57.0, 113.0)));
            const float d = length(by + middle - within);
            if (d < nearest) {
                next = nearest;
                nearest = d;
                tone = middle.x * 0.6 + middle.y * 0.4;
            } else {
                next = min(next, d);
            }
        }
    }
    const float stone = smoothstep(0.02, 0.14, next - nearest);
    return lerp(0.55, 1.0 + (tone - 0.5) * 0.5 + smoothstep(0.8, 0.95, tone) * 0.5, stone);
}
static const float k_laid_stones_mean = 0.93; // laid_stones' mean (measured), what it fades to
// The grain of a laid mesh with no images of its own (a road's tarmac), at its texture coordinates
// (a repeat is the road's tiling, 4 m unless set) for a pixel `footprint` of a repeat wide: what its
// colour is multiplied by (x) and its roughness raised by (y). Stones of two sizes (a 256th and
// a 96th of a repeat: soft noise alone read as clouds on the road, the owner's PC, 2026-12-23),
// then long worn patches (most of a repeat across, three along) and stretches of older and newer
// surface (nine repeats across, thirty along: what is left to see from far off and from the
// air). Each fades to its mean as its cells near a pixel's width: nothing here is blended over
// frames, and finer grain than a pixel would shimmer.
float2 laid_grain(float2 uv, float footprint) {
    const float fine = 1.0 - smoothstep(0.15, 0.4, footprint * 256.0);
    const float coarse = 1.0 - smoothstep(0.15, 0.4, footprint * 96.0);
    const float wide = 1.0 - smoothstep(0.15, 0.4, footprint * 1.3);
    const float widest = 1.0 - smoothstep(0.15, 0.4, footprint * 0.11);
    float small = k_laid_stones_mean;
    float large = k_laid_stones_mean;
    if (fine > 0.0) {
        small = lerp(small, laid_stones(frac(uv) * 256.0, 256.0), fine);
    }
    if (coarse > 0.0) {
        large = lerp(large, laid_stones(frac(uv) * 96.0 + float2(7.3, 3.1), 96.0), coarse);
    }
    const float stones = small * large / (k_laid_stones_mean * k_laid_stones_mean);
    const float patches = laid_noise(uv * float2(1.3, 0.35), 64.0) - 0.5;
    const float stretches = laid_noise(uv * float2(0.11, 0.033), 64.0) - 0.5;
    const float shade = stones * (1.0 + patches * 0.16 * wide + stretches * 0.14 * widest);
    // (Paler stones are the drier, rougher ones; the grain too fine to draw roughens all of it.)
    return float2(shade, clamp((shade - 1.0) * 0.2, -0.1, 0.1) + 0.04 * (1.0 - fine));
}
// The ground's roughness and how much of it is soil that turns to mud, in the one channel terrain.slang
// has left for both (15 steps of soil, two apart, over a roughness of 0 to 1).
float terrain_rough_soil(float rough, float soil) {
    return rough + 2.0 * round(saturate(soil) * 15.0);
}
float terrain_soil(float both, out float rough) {
    const float steps = floor(both * 0.5);
    rough = saturate(both - 2.0 * steps);
    return steps / 15.0;
}
// A laid mesh's own numbers at a vertex (geometry's pack_laid, in the word others grow by): metres
// from a road's middle to its edge, 1 where it lies on another road, and 1 where its left edge
// (its uv's u under 0) and its right one do. `near`: how near those two are to one, 1 on it.
float4 cluster_laid(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex, out float2 near) {
    const uint u = pool.Load(cluster_vertex_at(base, c, local_vertex) + 28);
    const uint2 steps = uint2(u >> 3, u >> 7) & 15u;
    near = float2(steps) / 15.0;
    const float2 on = float2(steps.x == 15u ? 1.0 : 0.0, steps.y == 15u ? 1.0 : 0.0);
    return float4(float((u >> 11) & 0x1fffu) * 0.01, max(on.x, on.y), on);
}
// The colour painted on a vertex of a mesh with bones (geometry's pack_paint, in the word others grow by).
float3 unpack_paint(uint word) {
    return 1.0 - float3((word >> 3) & 127u, (word >> 10) & 127u, (word >> 17) & 127u) / 127.0;
}
float3 cluster_paint(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    return unpack_paint(pool.Load(cluster_vertex_at(base, c, local_vertex) + 28));
}
// The way a vertex grows (geometry's pack_grow: two snorm12 octahedral
// coordinates, the length in 64ths above them), in the mesh's space; zero
// for one that does not.
float3 cluster_grow(ByteAddressBuffer pool, uint base, Cluster c, uint local_vertex) {
    const uint u = pool.Load(cluster_vertex_at(base, c, local_vertex) + 28);
    const float2 oct = max(float2(int2(asint(u << 20) >> 20, asint(u << 8) >> 20)) / 2047.0, -1.0);
    return octahedral_decode(oct) * (float(u >> 24) / 64.0);
}
// Growing: every vertex is drawn a little further out across the screen,
// so that the thinnest thing is a pixel wide (a texel, in a shadow map) and
// lands on one in every frame, not on one in this frame and between two in
// the next. Drawing alone: shading finds its triangle where it is
// (on_triangle keeps the half pixel round it on it).
//
// By how many metres a point `depth` metres in front of the eye grows for
// each unit of the way it grows: Frame::grow's x, and its y for each of
// those metres (half a pixel there). By the vertex's own depth, so two
// vertices at one place move alike whatever they belong to (the parts of a
// mesh, two pieces laid edge to edge). Not held at nothing behind the eye
// (it is less than nothing there): the amount is then linear across a
// triangle that crosses the eye's plane, as a floor one stands on does,
// and every point of the triangle moves by its own depth's half pixel,
// not by a share of a far corner's.
static const float k_most_grow = 2.0; // geometry's: the longest way a vertex grows
float grow_by(Frame f, float depth) { return f.grow.x + f.grow.y * depth; }

// Supersampling (RenderSettings::supersampling): how many of the frame's
// pixels lie across one of the target's (1: none).
float shown_pixels(Frame f) { return max(f.grow.z, 1.0); }
// A camera-relative point's metres in front of the eye.
float depth_ahead(Frame f, float3 at) { return -dot(f.view_rows[2].xyz, at - float3(f.ray_x.w, f.ray_y.w, f.ray_z.w)); }
// The furthest anything in a sphere is drawn from where it is (culling's
// spheres are wider by it).
float grow_reach(Frame f, float3 centre, float radius) {
    return k_most_grow * (f.grow.x + f.grow.y * (abs(depth_ahead(f, centre)) + radius));
}
// Where to: the way the vertex grows (cluster_grow), turned as a normal
// is, `by` metres for each of its units.
float3 grown(Instance inst, float3 grow, float by) {
    const float reach = dot(grow, grow);
    if (!(reach > 0.0) || by == 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    return to_world_normal(inst, grow) * (sqrt(reach) * by);
}

struct Group {
    float4 bounds; // of its simplified replacement: centre, radius
    float error;   // of that replacement, metres
    uint first_cluster;
    uint cluster_count;
    uint depth;
};
static const uint k_group_bytes = 32;

Group load_group(ByteAddressBuffer b, uint index) {
    const uint at = index * k_group_bytes;
    Group g;
    g.bounds = load4(b, at);
    const uint4 t = b.Load4(at + 16);
    g.error = asfloat(t.x);
    g.first_cluster = t.y;
    g.cluster_count = t.z;
    g.depth = t.w;
    return g;
}

struct Node {
    float4 bounds; // covers the worst error of every group below
    float error;
    uint group;    // leaf: its group; internal: k_no_group
    uint child_offset;
    uint child_count;
};
static const uint k_node_bytes = 32;

Node load_node(ByteAddressBuffer b, uint index) {
    const uint at = index * k_node_bytes;
    Node n;
    n.bounds = load4(b, at);
    const uint4 t = b.Load4(at + 16);
    n.error = asfloat(t.x);
    n.group = t.y;
    n.child_offset = t.z;
    n.child_count = t.w;
    return n;
}

uint3 unpack_triangle(uint packed) {
    return uint3(packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu);
}

uint3 cluster_triangle(ByteAddressBuffer pool, uint base, Cluster c, uint triangle) {
    return unpack_triangle(pool.Load(base + c.triangle_offset + triangle * 4));
}

// --- LOD and culling (as geometry::projected_error and select_clusters) -------------

// Where the view's eye is, camera-relative: the origin for the frame's own view; elsewhere for
// a view of the same frame from another place (a mirror's: the eye behind the glass), which
// shares the frame's camera-relative instances.
float3 eye_of(Frame f) { return float3(f.ray_x.w, f.ray_y.w, f.ray_z.w); }
// How far from the eye the view draws, metres (0: all the way; a mirror's
// view stops short): in the spare w of the view's first row.
float far_cut(Frame f) { return f.view_rows[0].w; }

// Pixels the error of `bounds` (mesh space) covers for instance `i`.
// `reach` widens the sphere (mesh units): a skinned mesh's LOD spheres are
// at bind and its pose moves no vertex further than that.
float projected_error(Frame f, Instance i, float4 bounds, float error, float reach) {
    if (error >= k_terminal_error) {
        return 1.0e30; // never replaced: always "too coarse to swap for something coarser"
    }
    const float3 c = to_world(i, bounds.xyz);
    const float d = length(c - eye_of(f)) - (bounds.w + reach) * i.max_scale;
    return error * i.max_scale / max(d, f.near_plane) * f.pixels_per_unit;
}

bool sphere_in_frustum(Frame f, float3 c, float r) {
    [unroll] for (uint p = 0; p < 5; ++p) {
        if (dot(f.planes[p].xyz, c) + f.planes[p].w < -r) {
            return false;
        }
    }
    return true;
}

// --- Hierarchical depth (HZB) ----------------------------------------------------------
//
// A buffer of floats: mip 0 is the largest power-of-two size not above the
// viewport, each texel the farthest (reverse-Z: smallest) depth over its
// footprint; each further mip halves it, down to 1x1.

uint hzb_mip_offset(uint width, uint height, uint mip) {
    uint offset = 0;
    for (uint m = 0; m < mip; ++m) {
        offset += max(width >> m, 1u) * max(height >> m, 1u);
    }
    return offset;
}

// 2D Polyhedral Bounds of a Clipped, Perspective-Projected 3D Sphere
// (Mara and McGuire, 2013), as in zeux's niagara: the sphere's screen
// rectangle in uv (0..1, y down). `c` is in view space with +z forward.
// False when the sphere reaches the near plane (then it is not culled).
bool project_sphere(float3 c, float r, float near_plane, float p00, float p11, out float4 aabb) {
    aabb = float4(0.0, 0.0, 1.0, 1.0);
    if (c.z < r + near_plane) {
        return false;
    }
    const float3 cr = c * r;
    const float czr2 = c.z * c.z - r * r;
    const float vx = sqrt(c.x * c.x + czr2);
    const float minx = (vx * c.x - cr.z) / (vx * c.z + cr.x);
    const float maxx = (vx * c.x + cr.z) / (vx * c.z - cr.x);
    const float vy = sqrt(c.y * c.y + czr2);
    const float miny = (vy * c.y - cr.z) / (vy * c.z + cr.y);
    const float maxy = (vy * c.y + cr.z) / (vy * c.z - cr.y);
    aabb = float4(minx * p00, miny * p11, maxx * p00, maxy * p11);
    aabb = aabb.xwzy * float4(0.5, -0.5, 0.5, -0.5) + float4(0.5, 0.5, 0.5, 0.5);
    return true;
}

// The view of a camera-relative point: this frame's, or (`previous`) the
// last frame's (from where that camera stood and looked).
float3 hzb_view(Frame f, float3 c, bool previous) {
    if (previous) {
        const float3 p = c + f.camera_delta.xyz;
        return float3(dot(f.prev_view_rows[0].xyz, p), dot(f.prev_view_rows[1].xyz, p),
                      -dot(f.prev_view_rows[2].xyz, p));
    }
    return float3(dot(f.view_rows[0].xyz, c), dot(f.view_rows[1].xyz, c), -dot(f.view_rows[2].xyz, c));
}

// True when a screen rectangle (uv, y down) whose nearest point is at depth
// `nearest` (near / distance) is certainly behind what the HZB holds there.
bool hzb_hides(Frame f, ByteAddressBuffer hzb, float4 aabb, float nearest) {
    aabb = saturate(aabb);
    const float w = (aabb.z - aabb.x) * float(f.hzb_width);
    const float h = (aabb.w - aabb.y) * float(f.hzb_height);
    uint mip = uint(clamp(ceil(log2(max(max(w, h), 1.0))), 0.0, float(f.hzb_mips - 1)));
    // At most 2x2 texels at the chosen mip; a step or two coarser if
    // rounding leaves the rectangle across three. Not occluded if it still
    // does not fit (never guess).
    uint2 lo = uint2(0, 0);
    uint2 hi = uint2(0, 0);
    uint2 size = uint2(1, 1);
    bool fits = false;
    for (uint attempt = 0; attempt < 3 && !fits; ++attempt) {
        if (attempt > 0) {
            mip = min(mip + 1, f.hzb_mips - 1);
        }
        size = uint2(max(f.hzb_width >> mip, 1u), max(f.hzb_height >> mip, 1u));
        lo = min(uint2(aabb.xy * float2(size)), size - 1);
        hi = min(uint2(aabb.zw * float2(size)), size - 1);
        fits = hi.x - lo.x <= 1 && hi.y - lo.y <= 1;
    }
    if (!fits) {
        return false;
    }
    const uint base = hzb_mip_offset(f.hzb_width, f.hzb_height, mip);
    float farthest = 1.0;
    for (uint y = lo.y; y <= hi.y; ++y) {
        for (uint x = lo.x; x <= hi.x; ++x) {
            farthest = min(farthest, asfloat(hzb.Load((base + y * size.x + x) * 4)));
        }
    }
    // Reverse-Z with no far plane: depth = near / distance. Hidden when its
    // nearest point is farther than everything there.
    return nearest < farthest;
}

bool hzb_usable(Frame f, bool previous) {
    // Off, or no HZB from a last frame to test against yet.
    return f.occlusion != 0 && f.hzb_mips != 0 && !(previous && f.camera_delta.w == 0.0);
}

// True when a sphere (camera-relative centre `c`, radius `r`) is certainly
// hidden behind what the HZB holds. `previous`: test against the HZB of
// the last frame (from where that camera stood and looked).
bool occluded(Frame f, ByteAddressBuffer hzb, float3 c, float r, bool previous) {
    if (!hzb_usable(f, previous)) {
        return false;
    }
    const float3 v = hzb_view(f, c, previous);
    float4 aabb;
    if (!project_sphere(v, r, f.near_plane, f.p00, f.p11, aabb)) {
        return false;
    }
    return hzb_hides(f, hzb, aabb, f.near_plane / (v.z - r));
}

// Of the way to the eye a laid instance's depth is brought at most (raster.slang): its
// depth in the HZB may be that much nearer than where it is.
static const float k_laid_most = 0.25;

// The same for a box (camera-relative centre `bc`; `axes`: its three half
// sides as camera-relative vectors, any lengths and turns) grown by `extra`
// metres every way, and kept within the sphere (`c`, `r`), which holds it too:
// what tells a thin slab or a long wall hidden, whose sphere reaches far past
// it (through the floor it lies on into the room under it, say). `depth_share`:
// its depth may be drawn that much nearer (laid instances).
bool occluded_box(Frame f, ByteAddressBuffer hzb, float3 bc, float3x3 axes, float extra, float3 c, float r,
                  float depth_share, bool previous) {
    if (!hzb_usable(f, previous)) {
        return false;
    }
    const float3 row0 = previous ? f.prev_view_rows[0].xyz : f.view_rows[0].xyz;
    const float3 row1 = previous ? f.prev_view_rows[1].xyz : f.view_rows[1].xyz;
    const float3 row2 = previous ? f.prev_view_rows[2].xyz : f.view_rows[2].xyz;
    // In view space: its centre, and how far it reaches along each view axis (the box's
    // own sides turned into the view, then `extra`; rows are unit, so `extra` stays metres).
    const float3 vc = hzb_view(f, bc, previous);
    float3 reach = float3(extra, extra, extra);
    [unroll] for (uint k = 0; k < 3; ++k) {
        reach += float3(abs(dot(row0, axes[k])), abs(dot(row1, axes[k])), abs(dot(row2, axes[k])));
    }
    // (The sphere's box in view space too: where the two overlap.)
    const float3 vs = hzb_view(f, c, previous);
    const float3 vlo = max(vc - reach, vs - r);
    const float3 vhi = max(min(vc + reach, vs + r), vlo);
    if (vlo.z < f.near_plane) {
        return false; // reaches the near plane (or behind the eye): never culled
    }
    // Every point's x / z (and y / z) lies between these (z > 0 throughout).
    const float minx = vlo.x >= 0.0 ? vlo.x / vhi.z : vlo.x / vlo.z;
    const float maxx = vhi.x >= 0.0 ? vhi.x / vlo.z : vhi.x / vhi.z;
    const float miny = vlo.y >= 0.0 ? vlo.y / vhi.z : vlo.y / vlo.z;
    const float maxy = vhi.y >= 0.0 ? vhi.y / vlo.z : vhi.y / vhi.z;
    // (As project_sphere: uv, y down.)
    const float4 aabb = float4(minx * f.p00, maxy * f.p11, maxx * f.p00, miny * f.p11) * float4(0.5, -0.5, 0.5, -0.5) +
                        float4(0.5, 0.5, 0.5, 0.5);
    return hzb_hides(f, hzb, aabb, f.near_plane / (vlo.z * (1.0 - depth_share)));
}

// An instance hidden by its mesh's box where it has one, else by its sphere
// (`c`, `r`). `r0`: the sphere before growing (with wind and relief): the box
// grows by as much, and by growing worked out for the box itself (smaller).
bool instance_occluded(Frame f, ByteAddressBuffer hzb, Instance inst, MeshEntry mesh, float3 c, float r0, float r,
                       bool previous) {
    if (mesh.box_half.x < 0.0) {
        return occluded(f, hzb, c, r, previous);
    }
    const float moves = max(r0 - mesh.bounds.w * inst.max_scale, 0.0); // wind, relief
    const float3 bc = to_world(inst, mesh.box_center);
    // Its half sides: the model's columns (scale and turn) times the mesh's half sizes.
    const float3x3 axes = float3x3(float3(inst.model[0].x, inst.model[1].x, inst.model[2].x) * mesh.box_half.x,
                                   float3(inst.model[0].y, inst.model[1].y, inst.model[2].y) * mesh.box_half.y,
                                   float3(inst.model[0].z, inst.model[1].z, inst.model[2].z) * mesh.box_half.z);
    const float holds = length(axes[0]) + length(axes[1]) + length(axes[2]) + moves; // (holds the box, moved)
    const float extra = moves + grow_reach(f, bc, holds);
    return occluded_box(f, hzb, bc, axes, extra, c, r, inst.laid ? k_laid_most : 0.0, previous);
}

// --- Wind (giant/core/wind.h: the same numbers in the same order) ---------------

static const float k_tau = 6.28318530717958647692;
static const float k_gust_tile = 64.0;
static const float k_max_sway_lean = 0.3;

// What one instance does in the wind.
struct Swayer {
    float3 base;   // its origin, camera-relative
    float height;  // metres above it that bend (0: it stands still)
    float sway;
    float flutter;
    float fade;    // 1 near the camera, 0 at wind_distance and past it
    bool hangs;    // it hangs from its origin, `height` metres deep along `up` (a wire): hang_offset
    float3 up;
};

float wind_wrap(float v) { return v - k_gust_tile * floor(v / k_gust_tile); }

// 0 (a lull) to 1 at a place (any multiple of 64 m off: the same).
float wind_gust(Frame f, float2 xz) {
    const float u = wind_wrap(xz.x - f.wind_clock.x);
    const float v = wind_wrap(xz.y - f.wind_clock.y);
    const float k = k_tau / k_gust_tile;
    return saturate(0.5 + 0.25 * sin(k * (2.0 * u + v)) + 0.15 * sin(k * (-3.0 * u + 5.0 * v) + 1.0) +
                    0.1 * sin(k * (7.0 * u + 4.0 * v) + 2.0));
}

float wind_lean(float sway, float speed) { return sway * (0.004 * speed + 0.00018 * speed * speed); }

float wind_shake(float flutter, float speed) {
    return min(flutter * (0.002 * speed + 0.00008 * speed * speed), 0.12 * flutter);
}

float wind_rock_rate(float height) {
    const float quick = 2.0 - 0.75 * saturate((height - 1.0) / 3.0);
    return clamp(round(16.0 * quick / sqrt(max(height, 0.25))) / 16.0, 0.125, 4.0);
}

float wind_hang_rate(float depth) { return clamp(round(16.0 * 0.7 / sqrt(max(depth, 0.25))) / 16.0, 0.125, 2.0); }

Swayer swayer_of(Frame f, Instance i, MeshEntry m) {
    Swayer w;
    w.base = float3(i.model[0].w, i.model[1].w, i.model[2].w);
    w.height = 0.0;
    w.sway = 0.0;
    w.flutter = 0.0;
    w.fade = 0.0;
    w.hangs = m.top < 0.0;
    w.up = float3(0.0, 1.0, 0.0);
    const float out_to = f.wind_camera.w;
    if (out_to <= 0.0 || m.top == 0.0) {
        return w;
    }
    w.fade = saturate((out_to - length(w.base)) / (out_to / 3.0));
    if (w.fade <= 0.0) {
        return w;
    }
    const float2 values = asfloat(read_buffer(f.wind_table).Load2(
        f.wind_table_offset + min(i.material, f.wind_table_count) * 8));
    w.sway = values.x;
    w.flutter = values.y;
    if (w.sway > 0.0 || w.flutter > 0.0) {
        w.height = abs(m.top) * i.max_scale;
        if (w.hangs) {
            w.up = normalize(float3(i.model[0].y, i.model[1].y, i.model[2].y));
        }
    }
    return w;
}

// How far a point of it (camera-relative, at rest) moves: world::sway_offset.
float3 wind_offset(Frame f, Swayer w, float3 rest) {
    const float speed0 = length(f.wind.xyz);
    if (!(w.height > 0.0) || speed0 <= 1e-4) {
        return float3(0.0, 0.0, 0.0);
    }
    const float3 dir = f.wind.xyz / speed0;
    const float3 side = float3(-dir.z, 0.0, dir.x);
    const float3 base = w.base + f.wind_camera.xyz; // the same modulo 64 m as the world's
    const float3 at = rest + f.wind_camera.xyz;
    const float gust = wind_gust(f, base.xz);
    const float speed = speed0 * (1.0 + f.wind.w * (gust - 0.5) * 1.2);
    const float3 rel = rest - w.base;
    // (What hangs swings whole about its origin: as far out as it is deep. What stands bends.)
    const float h = saturate((w.hangs ? -dot(rel, w.up) : rel.y) / w.height);
    const float bend = w.hangs ? h : h * h;

    const float phase = k_tau * (7.0 * base.x + 13.0 * base.z) / k_gust_tile;
    const float share = 0.3 + 0.6 * f.wind.w;
    // (What hangs is left room to swing in: held at the most it leans, it hung still in the hardest storm.)
    const float lean = min(wind_lean(w.sway, speed), w.hangs ? k_max_sway_lean / (1.0 + 1.3 * share) : 1e9);
    const float rock = lean * share;
    const float m = w.hangs ? wind_hang_rate(w.height) : wind_rock_rate(w.height);
    const float t = f.wind_clock.z;
    const float swing = sin(k_tau * m * t + phase) + 0.3 * sin(k_tau * 2.0 * m * t + 2.0 * phase);
    float along = clamp(lean + rock * swing, -k_max_sway_lean, k_max_sway_lean);
    float across = rock * 0.35 * sin(k_tau * 1.5 * m * t + 3.0 * phase);
    const float bent = sqrt(along * along + across * across);
    const float hold = bent > k_max_sway_lean ? k_max_sway_lean / bent : 1.0;
    along *= hold;
    across *= hold;
    float3 offset = (dir * along + side * across) * (w.height * bend);
    if (w.hangs) {
        offset.y = 0.5 * w.height * h * (along * along + across * across);
        return offset * w.fade;
    }
    const float up = max(rel.y, 0.0);
    offset.y = -min(dot(offset, offset) / (2.0 * max(up, 0.01)), 0.5 * up);

    if (w.flutter > 0.0) {
        const float shake = wind_shake(w.flutter, speed);
        const float spread = length(rel.xz);
        const float weight = h * saturate(spread / (0.25 * w.height + 0.01));
        const float k = k_tau / k_gust_tile;
        const float c = f.wind_clock.w;
        const float3 n = float3(sin(k_tau * 1.25 * c + k * (37.0 * at.x + 41.0 * at.y + 23.0 * at.z)),
                                0.5 * sin(k_tau * 1.5 * c + k * (-29.0 * at.x + 43.0 * at.y + 17.0 * at.z)),
                                sin(k_tau * 2.0 * c + k * (19.0 * at.x - 31.0 * at.y + 47.0 * at.z)));
        offset += n * (shake * weight);
    }
    return offset * w.fade;
}

// The most wind_offset can move any point of it: world::max_sway_offset
// (its bounds grow by this).
float wind_reach(Frame f, Swayer w) {
    const float speed0 = length(f.wind.xyz);
    if (!(w.height > 0.0) || speed0 <= 1e-4) {
        return 0.0;
    }
    const float speed = speed0 * (1.0 + 0.6 * f.wind.w);
    const float lean = wind_lean(w.sway, speed);
    const float rock = lean * (0.3 + 0.6 * f.wind.w);
    const float along = min(lean + 1.3 * rock, k_max_sway_lean);
    const float across = 0.35 * rock;
    return (w.height * min(sqrt(along * along + across * across), k_max_sway_lean) * 1.05 + 1.5 * wind_shake(w.flutter, speed)) * w.fade;
}

// --- Debug colours -------------------------------------------------------------------

// A well-mixed hash (PCG).
uint hash(uint v) {
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float3 hash_color(uint v) {
    const uint h = hash(v);
    return float3(h & 255u, (h >> 8) & 255u, (h >> 16) & 255u) / 255.0 * 0.8 + 0.2;
}

float3 level_color(uint level) {
    static const float3 k_levels[8] = {
        float3(1.0, 0.15, 0.1), float3(1.0, 0.85, 0.1), float3(0.3, 0.9, 0.2), float3(0.1, 0.85, 0.9),
        float3(0.2, 0.35, 1.0), float3(0.75, 0.3, 1.0), float3(1.0, 0.4, 0.75), float3(0.9, 0.9, 0.9),
    };
    return k_levels[min(level, 7u)];
}

// --- A view ray met with a triangle (resolve.slang, terrain.slang) --------

// Unclamped: where the ray meets the triangle's plane, even outside it
// (for the uv differentials of neighbouring pixels' rays). w: 1 if it meets
// the plane in front of the camera, 0 if the ray runs along it or meets it
// behind.
float4 plane_barycentrics(float3 dir, float3 a, float3 b, float3 c) {
    const float3 e1 = b - a;
    const float3 e2 = c - a;
    const float3 p = cross(dir, e2);
    const float det = dot(e1, p);
    if (abs(det) < 1e-20) {
        return float4(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0, 0.0); // seen edge-on
    }
    const float inv = 1.0 / det;
    const float3 s = -a; // the ray starts at the camera, the origin
    const float u = dot(s, p) * inv;
    const float3 q = cross(s, e1);
    const float v = dot(dir, q) * inv;
    const float t = dot(e2, q) * inv;
    return float4(1.0 - u - v, u, v, t > 0.0 ? 1.0 : 0.0);
}

// Clamped onto the triangle: pixels whose centre misses it slightly
// (edges: the rasterizer covers by area) stay on it.
float3 on_triangle(float3 plane) {
    const float3 w = max(plane, float3(0.0, 0.0, 0.0));
    return w / max(w.x + w.y + w.z, 1e-12);
}

// A sharp shadow edge without its map's stairs (the sun's: shadow_pages.slang; lamps': lights.slang).
// Where a texel covers more than a pixel a slanted edge is a row of steps up to dozens of texels
// long, saw teeth under a filter of 2 or 3 texels (the owner's PC, 2026-12-31: a cube under a slab, a
// banner under its lamp), and a round filter wide enough for them runs a railing's bars together.
// So the edge's direction is measured and the filter laid along it: 12 x 12 texels, `rows` (bit i of
// rows[j]: the texel at (i - 5, j - 5) lets light by), the point at `f` (0 to 1) from the one at
// (0, 0). Returned: how much is lit.
static const int k_edge_texels = 12;
static const float k_edge_along = 6.0;  // the filter's half length along the edge, texels
static const float k_edge_across = 1.25; // and across it
static const float k_edge_seen = 5.5;    // how far off a change tells the direction

float shadow_edge_lit(uint rows[12], float2 f) {
    // The direction across it: over every 2 x 2 texels the change along each axis, summed, near ones
    // the most, those of a bar's other side turned round (by the sign along the axis with more of it:
    // both ways are summed; no change along it says nothing). A straight edge's sum has its slope
    // exactly over whole steps. (Weights 0 at the outermost pair, so none comes in with a step.)
    float2 by_x = float2(0.0, 0.0);
    float2 by_y = float2(0.0, 0.0);
    float total = 0.0;
    [loop] for (int j = 0; j < k_edge_texels - 1; ++j) {
        const uint upper = rows[j];
        const uint lower = rows[j + 1];
        if (upper == lower && (upper == 0u || upper == 0xFFFu)) {
            continue;
        }
        const float wy = max(k_edge_seen - abs(float(j) - 4.5 - f.y), 0.0);
        [loop] for (int i = 0; i < 12; i += 4) {
            const uint4 at = uint4(i, i + 1, i + 2, i + 3);
            const float4 a = float4((upper >> at) & 1u);
            const float4 b = float4((upper >> (at + 1u)) & 1u);
            const float4 c = float4((lower >> at) & 1u);
            const float4 d = float4((lower >> (at + 1u)) & 1u);
            // (Twelve columns make eleven pairs.)
            float4 w = max(k_edge_seen - abs(float4(at) - 4.5 - f.x), 0.0) * wy;
            w.w = i == 8 ? 0.0 : w.w;
            const float4 gx = (b + d - a - c) * w;
            const float4 gy = (c + d - a - b) * w;
            by_x += float2(dot(abs(gx), float4(1.0, 1.0, 1.0, 1.0)), dot(gy, sign(gx)));
            by_y += float2(dot(gx, sign(gy)), dot(abs(gy), float4(1.0, 1.0, 1.0, 1.0)));
            total += dot(sqrt(gx * gx + gy * gy), float4(1.0, 1.0, 1.0, 1.0));
        }
    }
    const float2 sum = by_x.x >= by_y.y ? by_x : by_y;
    const float size = length(sum);
    const float2 across = size > 1e-5 ? sum / size : float2(1.0, 0.0);
    // Long only where the changes agree: at a corner's tip, or where shadows cross, about as round as wide.
    const float along = lerp(1.5, k_edge_along, smoothstep(0.75, 0.92, size / max(total, 1e-5)));
    float lit = 0.0;
    float weight = 0.0;
    [loop] for (int v = 0; v < k_edge_texels; ++v) {
        const float y = float(v) - 5.0 - f.y;
        [loop] for (int u = 0; u < 12; u += 4) {
            const uint4 at = uint4(u, u + 1, u + 2, u + 3);
            const float4 x = float4(at) - 5.0 - f.x;
            const float4 w = max(1.0 - abs(x * across.x + y * across.y) / k_edge_across, 0.0) *
                             max(1.0 - abs(y * across.x - x * across.y) / along, 0.0);
            lit += dot(w, float4((rows[v] >> at) & 1u));
            weight += dot(w, float4(1.0, 1.0, 1.0, 1.0));
        }
    }
    return lit / max(weight, 1e-5);
}

// `hard`: a 3 x 3 filter's answer, `edge`: shadow_edge_lit's, which sees a tip or a wire's end from
// further off: it comes in within a fiftieth of all lit or all dark, not with a line round the tip.
float shadow_edge_mix(float hard, float edge) { return lerp(hard, edge, saturate(50.0 * min(hard, 1.0 - hard))); }

// Four texels' bits for shadow_edge_lit's rows.
uint shadow_edge_bits(bool4 lit) {
    return dot(select(lit, uint4(1u, 2u, 4u, 8u), uint4(0u, 0u, 0u, 0u)), uint4(1u, 1u, 1u, 1u));
}
