// Shades the visibility buffer: per pixel, finds the triangle the raster
// pass stored, intersects the pixel's view ray with it for perspective-
// correct barycentrics, interpolates the normal and lights it once.
//
// Lighting: one sun (GGX specular, Lambert diffuse) plus sky/ground ambient,
// the ambient specular from the split-sum table (src/brdf.h) with
// multi-scatter energy put back and occluded by the material's occlusion,
// written as the light before exposure (a: 1 to expose and tone map, 0
// shown as it is). With screen reflections on, also what reflect.slang
// needs to add them (ps_main); off, the light alone (ps_direct). Either
// way post.slang then exposes and tone maps it.
//
// The far field: pixels past RenderSettings::far_field_distance (with
// nothing drawn, or a mesh drawn farther) march the voxel world from there
// and light the voxel they meet the same way, in a pass of their own
// before this one (cs_far), which gives its light where it stands in front.
//
// Sun shadows: virtual shadow pages (shadow_pages.slang), for meshes and
// far voxels alike.
//
// Global illumination: the bounce and sky light around each pixel, looked
// up in the lit voxel world (voxel_gi.slang), in place of the flat sky
// and ground colours; it also shuts the sky out of reflections where the
// sky is hidden.
//
// Reflections, on glossy surfaces: a cone through the lit voxel world
// along the mirror direction (voxel_gi.slang), the hemisphere colours past
// it. Glossy pixels are marked (their reflection's weight and normal, and
// the reflected light used here) for the screen's sharper reflections,
// which reflect.slang traces once this frame's image is shaded.
#include "common.slang"
#include "decals.slang"
#include "voxel_march.slang"
#include "voxel_gi.slang"
#include "shadow_pages.slang"
#include "lights.slang"
#include "tone_map.slang"
#include "sky_common.slang"
#include "shading_extras.slang"
#include "sample_groups.slang"
#include "relief.slang"
#include "ground_heights.slang"

struct ResolvePush {
    float4 background; // linear; where nothing was drawn
    uint frame;
    uint frame_offset;
    uint instances;
    uint instance_offset;
    uint meshes;
    uint mesh_offset;
    uint visible;      // read descriptor of the visible list
    uint visible_offset;
    uint vis;          // read descriptor of the visibility buffer (rg32_uint)
    uint materials;    // the frame's material table, the default last
    uint material_offset;
    uint material_count;
    uint decals;       // decals, tiles and entries (src/decals.h)
    uint decal_offset;
    uint tile_offset;
    uint entry_offset;
    uint tile_columns; // 0: no decals
    uint tile_rows;
    uint specular_aa;  // 1: widen highlights where normals change quickly
    uint extras;       // read descriptor of the Extras below (push constants hold 128 bytes)
    uint extras_offset;
    uint behind;       // ps_glass: read descriptors of the light behind the glass and the scene's depth
    uint depth;
    uint relief_patches;   // skin relief's patches and refined triangles (relief.slang)
    uint relief_triangles;
    uint far_vis;      // ps_glass: read descriptor of glass's last surfaces (none: k_no_texture)
};
ConstantBuffer<ResolvePush> push : register(b0);

static const uint k_material_bytes = 64; // gpu::Material; textures +32, flags +48, translucency +52, alpha cutoff +56, canopy +60
static const uint k_material_terrain = 1u;
static const uint k_material_two_sided = 2u;
static const uint k_material_skin = 8u;      // gpu::k_material_skin (its look + 1 in bits 8 to 15)
static const uint k_material_eye = 16u;      // gpu::k_material_eye (its look + 1 in the same bits)
static const uint k_material_hair_cards = 32u; // gpu::k_material_hair_cards (its look + 1 in the same bits)
static const uint k_material_skin_sized = 128u; // gpu::k_material_skin_sized (its scatter times the instance's largest scale)
static const uint k_material_glass = 64u;     // gpu::k_material_glass (how far it bends what is behind it in translucency's place)
static const uint k_material_look_shift = 8u;
static const uint k_material_season_leaves = 1u << 27; // gpu::k_material_season_leaves (what is green in it turns with the year)
static const uint k_material_season_grass = 1u << 28;  // gpu::k_material_season_grass (to straw)
static const uint k_material_people = k_material_skin | k_material_eye | k_material_hair_cards; // left out of the shader for where none are (g_no_people)
static const uint k_material_soft_reflections = 1u << 29; // gpu::k_material_soft_reflections (a wide glow, no sharp ray)
static const uint k_material_ground = 0x40000u; // gpu::k_material_ground (the ground itself: what a print is laid on)
static const uint k_material_blades = 0x10000u; // gpu::k_material_blades (GPU foliage's two-sided: shaded as leaves)
static const uint k_no_texture = 0xFFFFFFFFu; // rhi::k_no_descriptor


// A triangle covering the screen.
[shader("vertex")]
float4 vs_main(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

static const float k_pi = 3.14159265;

// GGX / Trowbridge-Reitz normal distribution.
float d_ggx(float n_dot_h, float alpha) {
    const float a2 = alpha * alpha;
    const float d = n_dot_h * n_dot_h * (a2 - 1.0) + 1.0;
    return a2 / (k_pi * d * d);
}

// Height-correlated Smith visibility (includes the 1 / (4 n.l n.v) term).
float v_smith(float n_dot_v, float n_dot_l, float alpha) {
    const float a2 = alpha * alpha;
    const float gv = n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - a2) + a2);
    const float gl = n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-5);
}

float3 f_schlick(float3 f0, float v_dot_h, float f90 = 1.0) {
    return f0 + (f90 - f0) * pow(1.0 - v_dot_h, 5.0);
}

// The split-sum table (src/brdf.h), bilinear between its grid points:
// (a, b) with f0 * a + b the specular light a surface keeps from a white
// surround in a single bounce.
float2 dfg_lookup(Extras e, float n_dot_v, float roughness) {
    if (e.dfg_size < 2u) return float2(1.0, 0.0);
    ByteAddressBuffer table = read_buffer(e.dfg);
    const float last = float(e.dfg_size - 1u);
    const float2 p = float2(saturate(n_dot_v), saturate(roughness)) * last;
    const uint2 i = min(uint2(p), uint2(e.dfg_size - 2u, e.dfg_size - 2u));
    const float2 t = saturate(p - float2(i));
    const uint row = e.dfg_size * 8u;
    const uint at = (i.y * e.dfg_size + i.x) * 8u;
    const float2 a = asfloat(table.Load2(at));
    const float2 b = asfloat(table.Load2(at + 8u));
    const float2 c = asfloat(table.Load2(at + row));
    const float2 d = asfloat(table.Load2(at + row + 8u));
    return lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y);
}

struct Surface {
    float3 position; // camera-relative
    float3 normal;   // unit
};

// The ray through pixel `pixel` (camera-relative, from the camera) against
// the triangle's corners: Moller-Trumbore, without back-face rejection.
// The uv's change to a neighbouring pixel, from where its ray meets the
// plane: at most the whole texture (grazing views), `fallback` (also the
// whole texture) when it misses the plane.
float2 uv_step(float4 there, float2 uv_here, float2 uv0, float2 uv1, float2 uv2, float2 fallback) {
    if (there.w == 0.0) {
        return fallback;
    }
    const float2 d = uv0 * there.x + uv1 * there.y + uv2 * there.z - uv_here;
    const float len = length(d);
    if (!(len <= 1.0)) {
        return len > 1.0 && len < 3.0e38 ? d / len : fallback; // too far, or not a number
    }
    return d;
}

// What a pixel shows, rebuilt from the visibility buffer.
struct Hit {
    float3 world;  // camera-relative
    float3 shadow_world; // where shadows are looked up: world, but skin relief's flat triangle under it, and
                         // skin's lifted to the curved surface its corners' normals describe (terminator_point),
                         // and a road's bank as high as it is drawn (raster.slang), the road by 4 cm at most
    float3 n;      // unit
    float2 uv;     // the mesh's texture coordinates here
    float2 uv_dx;  // and their change to the next pixel right and down (ray
    float2 uv_dy;  // differentials: texture filtering's footprint)
    float4 tangent; // world tangent (along +u) and bitangent sign
    uint4 textures; // the material's (gpu::Material::textures)
    uint flags;     // and its flags (gpu::Material::flags)
    float3 shading_n; // n bent by the material's normal map (shade_pixel sets it)
    float3 face_n; // the triangle's own normal, on the side its corners' normals lean to
    bool flat_faced; // its corners' normals are one (a wall, a crate; not a trunk or rolling ground), the same all over it
    uint instance; // into the frame's instances
    uint material;
    uint copy_tone; // the instance's tone (common.slang Instance::copy_tone)
    bool blotches_own;  // grime's blotches lie in its own space, not the world (common.slang's Instance)
    bool blotches_none; // it takes none
    bool paved;         // it stands on a road: the ground does not creep up it
    float3 blotch_at;   // where they are read, metres: camera-relative, unbent by the wind, or (own) along
                        // its own axes, moved by its tone
    uint cluster;  // the visible list's cluster index
    uint level;
    float3 center; // the instance's bounding sphere, camera-relative
    float radius;
    float scale; // the instance's largest scale
    bool always_mesh; // never a far-field stand-in (terrain tiles)
    float laid_soft; // a laid mesh's soft edge here (common.slang's laid_uv), 0: none
    float4 laid_section; // a road's half width there, metres, and how far it lies on another road (cluster_laid)
    float2 laid_near; // and how near its left and right edges are to one, 1 on it
    bool laid;       // a laid mesh's (a road's: its drawn depth is raised toward the eye, raster.slang)
    float3 paint; // hair cards: the colour painted on the vertices (1: none; vertex_paint)
    float detail_variance; // skin's detail bumps too fine to draw, as normal_variance's (skin_detail sets it)
    uint wet_at;     // a character's own wetness (common.slang's WetBody), bytes into the mesh table; 0: the weather's
    float wet_under; // how far under the water it was here, in bands (-k_wet_reach: it never came near)
    float wet_since; // and the seconds since
    float wet_height; // where on the body at bind, its lowest 0 to its highest 1
};

Hit no_hit() {
    Hit h;
    h.world = float3(0.0, 0.0, 0.0);
    h.shadow_world = h.world;
    h.n = float3(0.0, 1.0, 0.0);
    h.paint = float3(1.0, 1.0, 1.0);
    h.wet_at = 0u;
    h.wet_under = -k_wet_reach;
    h.wet_since = 0.0;
    h.wet_height = 0.5;
    h.uv = float2(0.0, 0.0);
    h.laid_soft = 0.0;
    h.laid_section = float4(0.0, 0.0, 0.0, 0.0);
    h.laid_near = float2(0.0, 0.0);
    h.laid = false;
    h.uv_dx = float2(0.0, 0.0);
    h.uv_dy = float2(0.0, 0.0);
    h.tangent = float4(1.0, 0.0, 0.0, 1.0);
    h.textures = uint4(k_no_texture, k_no_texture, k_no_texture, k_no_texture);
    h.flags = 0u;
    h.shading_n = h.n;
    h.face_n = h.n;
    h.flat_faced = false;
    h.instance = 0xFFFFFFFFu;
    h.material = 0;
    h.copy_tone = 0;
    h.blotches_own = false;
    h.blotches_none = true;
    h.paved = false;
    h.blotch_at = float3(0.0, 0.0, 0.0);
    h.cluster = 0;
    h.level = 0;
    h.center = float3(0.0, 0.0, 0.0);
    h.radius = 0.0;
    h.scale = 1.0;
    h.always_mesh = false;
    h.detail_variance = 0.0;
    return h;
}

// The shadow terminator (Hanika, "Hacking the shadow terminator", Ray Tracing Gems II, ch. 4;
// src/terminator.h is the CPU form, tests/test_terminator.cpp the proof).
// Skin is lit by its corners' smoothed normals, but the sun's shadow pages hold its flat
// triangles, so where the light grazes a curve (under a breast, along a flank) each facet's
// shadow on the next shows: a jagged edge, a step a triangle. A person's triangles are under a
// shadow texel and their push hides it; a giant's are metres across, many texels, and it shows
// (the owner's PC, 2026-12-12: from about ten times a person's size). The point the shadows are
// looked up at moves out to the curved surface the corners' normals describe: each corner's
// tangent plane through the point, blended by the barycentrics (`w`). Nothing moves on a flat
// triangle or where the surface bends inward; the most it moves is a share of the triangle.
// (So on convex skin a contact shadow starts that much off the surface: a few centimetres on a
// giant's metre-wide triangles, under a millimetre on a person's. Contact shadows, which are
// looked up on screen, still draw the touch itself.)
float3 terminator_point(float3 p, float3 a, float3 b, float3 c, float3 na, float3 nb, float3 nc, float3 w) {
    const float da = min(0.0, dot(p - a, na));
    const float db = min(0.0, dot(p - b, nb));
    const float dc = min(0.0, dot(p - c, nc));
    return p - (na * (da * w.x) + nb * (db * w.y) + nc * (dc * w.z));
}

// The normal of the sphere a triangle's corners lie on, where the view ray meets it (an eye's: a
// sphere, or near one, whose corners' normals point out from its centre). The radius from the
// triangle's own spread: two corners' distance over their normals' (the same chord on a sphere).
// Each corner's own normal's difference from the sphere's there is added back by the barycentric
// weights `w`, so the normal is each corner's own at its corner (where the mesh is no one sphere:
// a cornea's bulge); along an edge both sides' spheres are near the same. `p0`..`p2`, `at`: from
// the eye; `dir` the unit view ray; `n` the interpolated normal, kept where the triangle is flat
// and eased back to where the ray grazes the sphere (no hard step at the eye's rim).
float3 eye_sphere_normal(float3 p0, float3 p1, float3 p2, float3 n0, float3 n1, float3 n2, float3 w, float3 dir, float3 at,
                         float3 n) {
    const float turn = length(n0 - n1) + length(n1 - n2) + length(n2 - n0);
    if (!(turn > 1e-3)) {
        return n;
    }
    const float span = length(p0 - p1) + length(p1 - p2) + length(p2 - p0);
    const float radius = span / turn;
    if (!(radius < 100.0 * span)) {
        return n; // (near flat: the interpolated normal is as good, and a huge radius loses precision)
    }
    const float3 centre = (p0 - n0 * radius + p1 - n1 * radius + p2 - n2 * radius) / 3.0;
    // (The ray from the triangle's point `at`, not the eye, so a far eye keeps its precision:
    // |at + s dir - centre| = radius, the root nearer the eye, s within a quarter radius.)
    const float3 q = at - centre;
    const float half_b = dot(dir, q);
    const float d = half_b * half_b - (dot(q, q) - radius * radius);
    if (!(d > 0.0)) {
        return n;
    }
    const float step = -half_b - sqrt(d);
    const float ease = saturate(4.0 - 16.0 * abs(step) / radius); // whole within 3/16 radius, none from 1/4
    if (!(ease > 0.0)) {
        return n;
    }
    const float3 sphere = safe_normalize(q + dir * step, n);
    const float3 own = (n0 - safe_normalize(p0 - centre, n0)) * w.x + (n1 - safe_normalize(p1 - centre, n1)) * w.y +
                       (n2 - safe_normalize(p2 - centre, n2)) * w.z;
    return safe_normalize(lerp(n, safe_normalize(sphere + own, n), ease), n);
}

static const uint k_skin_source_bytes = 32u; // gpu::SkinVertex, its place first

// What water left on a triangle's corners (skin_wet.slang's cs_wet; `at`: into the skin source), at `w` on it.
void wet_marks(inout Hit h, uint3 at, float3 w) {
    const WetBody body = load_wet_body(read_buffer(push.meshes), h.wet_at);
    const bool touched = body.marks != k_no_texture;
    if (!touched && !(body.rain > 0.0)) {
        return;
    }
    // (As it stood at bind, so lying down does not wet a dried head again.)
    ByteAddressBuffer source = read_buffer_nonuniform(body.source);
    const float3 heights = asfloat(uint3(source.Load(at.x * k_skin_source_bytes + 4u), source.Load(at.y * k_skin_source_bytes + 4u),
                                         source.Load(at.z * k_skin_source_bytes + 4u)));
    h.wet_height = saturate((dot(heights, w) - body.low) / max(body.tall, 1e-6));
    if (!touched) {
        return;
    }
    ByteAddressBuffer marks = read_buffer_nonuniform(body.marks);
    float under = 0.0;
    float since = 0.0;
    float share = 0.0;
    [unroll] for (uint k = 0u; k < 3u; ++k) {
        const uint mark = marks.Load(at[k] * 4u);
        under += w[k] * (mark != 0u ? wet_depth(mark) : -k_wet_reach);
        // (A corner no water reached has no time: the others'.)
        if (mark != 0u) {
            since += w[k] * float((body.tick - (mark >> 8u)) & k_wet_tick_mask);
            share += w[k];
        }
    }
    if (share > 0.0) {
        h.wet_under = under;
        h.wet_since = since / (share * k_wet_ticks);
    }
}

Hit surface_at(Frame f, Extras e, float4 position, uint2 vis) {
    const uint2 entry = read_buffer(push.visible).Load2(push.visible_offset + (vis.x - 1) * 8);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + entry.x * k_instance_bytes);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & ~k_relief_refined);
    // Drawn this frame, so its group is loaded (residency only changes
    // between frames).
    ByteAddressBuffer pool = read_buffer(f.pool);
    const uint geometry = group_offset(mesh, cluster.group);
    const uint material_at = push.material_offset + min(inst.material, push.material_count) * k_material_bytes;
    // The triangle's corners (mesh space): the cluster's own, or skin relief's refined triangle,
    // worked out from its patch as vs_relief did (with where each lies on the flat triangle).
    float3 pa;
    float3 pb;
    float3 pc;
    float3 n0;
    float3 n1;
    float3 n2;
    float2 uv0;
    float2 uv1;
    float2 uv2;
    float4 t0;
    float4 t1;
    float4 t2;
    float3 laid_soft = float3(0.0, 0.0, 0.0); // each corner's soft edge (a laid mesh's)
    float4 laid0 = float4(0.0, 0.0, 0.0, 0.0); // and its road's section (cluster_laid)
    float2 near0 = float2(0.0, 0.0);
    float2 near1 = float2(0.0, 0.0);
    float2 near2 = float2(0.0, 0.0);
    float4 laid1 = float4(0.0, 0.0, 0.0, 0.0);
    float4 laid2 = float4(0.0, 0.0, 0.0, 0.0);
    float3 flat0 = float3(0.0, 0.0, 0.0);
    float3 flat1 = float3(0.0, 0.0, 0.0);
    float3 flat2 = float3(0.0, 0.0, 0.0);
    const bool relief = !g_no_people && (vis.y & k_relief_refined) != 0u; // (skin's alone)
    uint3 own_corners; // the cluster's own triangle's (relief's: the one it refines)
    // (Relief's: the cluster's own triangle under the refined one, its corners' normals, and where
    // each refined corner lies on it, for the shadow terminator.)
    float3 flat_corners[3] = { float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0) };
    float3 flat_normals[3] = { float3(0.0, 1.0, 0.0), float3(0.0, 1.0, 0.0), float3(0.0, 1.0, 0.0) };
    float3 flat_at[3] = { float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), float3(0.0, 0.0, 1.0) };
    if (relief) {
        const ReliefTriangle rt = relief_triangle(push.relief_patches, push.relief_triangles, vis.y & ~k_relief_refined);
        const uint3 corners = cluster_triangle(pool, geometry, cluster, rt.triangle);
        own_corners = corners;
        const ReliefCorner c0 = relief_corner(pool, geometry, cluster, corners.x);
        const ReliefCorner c1 = relief_corner(pool, geometry, cluster, corners.y);
        const ReliefCorner c2 = relief_corner(pool, geometry, cluster, corners.z);
        const ReliefLook look =
            relief_look(read_buffer(push.materials), material_at, e.skin_looks, e.skin_looks_offset, e.skin_look_count);
        float3 at0;
        float3 at1;
        float3 at2;
        const ReliefVertex v0 = relief_point(c0, c1, c2, rt.segments, rt.n, relief_grid_point(rt.n, rt.local, 0u), look, at0);
        const ReliefVertex v1 = relief_point(c0, c1, c2, rt.segments, rt.n, relief_grid_point(rt.n, rt.local, 1u), look, at1);
        const ReliefVertex v2 = relief_point(c0, c1, c2, rt.segments, rt.n, relief_grid_point(rt.n, rt.local, 2u), look, at2);
        pa = v0.p;
        pb = v1.p;
        pc = v2.p;
        n0 = v0.n;
        n1 = v1.n;
        n2 = v2.n;
        uv0 = v0.uv;
        uv1 = v1.uv;
        uv2 = v2.uv;
        t0 = v0.t;
        t1 = v1.t;
        t2 = v2.t;
        flat_corners[0] = c0.p;
        flat_corners[1] = c1.p;
        flat_corners[2] = c2.p;
        flat_normals[0] = c0.n;
        flat_normals[1] = c1.n;
        flat_normals[2] = c2.n;
        flat_at[0] = at0;
        flat_at[1] = at1;
        flat_at[2] = at2;
        flat0 = c0.p * at0.x + c1.p * at0.y + c2.p * at0.z;
        flat1 = c0.p * at1.x + c1.p * at1.y + c2.p * at1.z;
        flat2 = c0.p * at2.x + c1.p * at2.y + c2.p * at2.z;
    } else {
        const uint3 corners = cluster_triangle(pool, geometry, cluster, vis.y);
        own_corners = corners;
        pa = cluster_position(pool, geometry, cluster, corners.x);
        pb = cluster_position(pool, geometry, cluster, corners.y);
        pc = cluster_position(pool, geometry, cluster, corners.z);
        n0 = cluster_normal(pool, geometry, cluster, corners.x);
        n1 = cluster_normal(pool, geometry, cluster, corners.y);
        n2 = cluster_normal(pool, geometry, cluster, corners.z);
        uv0 = cluster_uv(pool, geometry, cluster, corners.x);
        uv1 = cluster_uv(pool, geometry, cluster, corners.y);
        uv2 = cluster_uv(pool, geometry, cluster, corners.z);
        if (inst.laid) {
            uv0 = laid_uv(uv0, laid_soft.x);
            uv1 = laid_uv(uv1, laid_soft.y);
            uv2 = laid_uv(uv2, laid_soft.z);
            laid0 = cluster_laid(pool, geometry, cluster, corners.x, near0);
            laid1 = cluster_laid(pool, geometry, cluster, corners.y, near1);
            laid2 = cluster_laid(pool, geometry, cluster, corners.z, near2);
        }
        t0 = cluster_tangent(pool, geometry, cluster, corners.x);
        t1 = cluster_tangent(pool, geometry, cluster, corners.y);
        t2 = cluster_tangent(pool, geometry, cluster, corners.z);
    }
    float3 a = to_world(inst, pa);
    float3 b = to_world(inst, pb);
    float3 c = to_world(inst, pc);
    // Moved by the wind as raster.slang drew them (the normals are left
    // as they rest: the bend is gentle).
    const Swayer sway = swayer_of(f, inst, mesh);
    if (sway.height > 0.0) {
        a += wind_offset(f, sway, a);
        b += wind_offset(f, sway, b);
        c += wind_offset(f, sway, c);
    }

    const float2 ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
    const float3 dir = f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
    // (From the eye: the origin for the frame's own view.)
    const float3 eye = eye_of(f);
    const float4 here = plane_barycentrics(dir, a - eye, b - eye, c - eye);
    const float3 w = on_triangle(here.xyz);
    const float3 object_normal = n0 * w.x + n1 * w.y + n2 * w.z;
    Hit h = no_hit();
    h.n = safe_normalize(to_world_normal(inst, object_normal), float3(0.0, 1.0, 0.0));
    h.shading_n = h.n;
    // Which side of the triangle is seen, for two-sided materials: its
    // plane's normal turned to its corners' (the same over the whole
    // triangle, so smoothed normals leaning away near a silhouette do not
    // flip it).
    const float3 face = cross(b - a, c - a);
    const float3 corner_sum = to_world_normal(inst, n0 + n1 + n2);
    h.face_n = safe_normalize(dot(face, corner_sum) < 0.0 ? -face : face, h.n);
    h.flat_faced = min(dot(n0, n1), dot(n0, n2)) > 0.9995; // (within 2 degrees)
    h.world = a * w.x + b * w.y + c * w.z;
    // Shadows are looked up on the flat skin under relief: the sun's and lamps' depths hold that,
    // not the relief (whose own shade comes from contact shadows and ambient occlusion).
    h.shadow_world = relief ? to_world(inst, flat0 * w.x + flat1 * w.y + flat2 * w.z) : h.world;
    // The material's textures (the CPU keeps the index in range): the
    // texture coordinates and their footprint only for a material with
    // any, the tangent frame only for one with a normal map (skin's
    // detail normals, an eye's cornea and hair cards' strands need both).
    h.textures = read_buffer(push.materials).Load4(material_at + 32);
    h.flags = seen_flags(read_buffer(push.materials).Load(material_at + 48));
    // An eye's normal from the sphere its triangle lies on, not interpolated across the triangle:
    // a wet eye is a near mirror, and interpolated normals bend its reflection at every edge
    // (ripple bands and shards over the white up close; the owner's PC, 2026-12-19).
    if ((h.flags & k_material_eye) != 0u) {
        h.n = eye_sphere_normal(a - eye, b - eye, c - eye, safe_normalize(to_world_normal(inst, n0), h.n),
                                safe_normalize(to_world_normal(inst, n1), h.n), safe_normalize(to_world_normal(inst, n2), h.n),
                                w, normalize(dir), h.world - eye, h.n);
        h.shading_n = h.n;
    }
    // Skin's shadows from the curved surface, not its facets (terminator_point).
    if ((h.flags & k_material_skin) != 0u) {
        if (relief) {
            const float3 at = flat_at[0] * w.x + flat_at[1] * w.y + flat_at[2] * w.z;
            h.shadow_world = terminator_point(h.shadow_world, to_world(inst, flat_corners[0]), to_world(inst, flat_corners[1]),
                                              to_world(inst, flat_corners[2]),
                                              safe_normalize(to_world_normal(inst, flat_normals[0]), h.n),
                                              safe_normalize(to_world_normal(inst, flat_normals[1]), h.n),
                                              safe_normalize(to_world_normal(inst, flat_normals[2]), h.n), at);
        } else {
            h.shadow_world = terminator_point(h.shadow_world, a, b, c, safe_normalize(to_world_normal(inst, n0), h.n),
                                              safe_normalize(to_world_normal(inst, n1), h.n),
                                              safe_normalize(to_world_normal(inst, n2), h.n), w);
        }
    }
    if ((h.flags & k_material_hair_cards) != 0u) {
        // (On its vertices where the mesh has bones; else one colour for all of it, white for most.)
        const uint paint = read_buffer(push.meshes).Load(push.mesh_offset + inst.mesh * k_mesh_bytes + k_mesh_paint_at);
        if ((paint & 1u) != 0u && !relief) {
            const uint3 corners = cluster_triangle(pool, geometry, cluster, vis.y);
            h.paint = cluster_paint(pool, geometry, cluster, corners.x) * w.x + cluster_paint(pool, geometry, cluster, corners.y) * w.y +
                      cluster_paint(pool, geometry, cluster, corners.z) * w.z;
        } else {
            h.paint = unpack_paint(paint);
        }
    }
    [branch] if (mesh.wet != 0u) {
        h.wet_at = push.mesh_offset + mesh.wet;
        wet_marks(h, cluster.skin_first + own_corners, relief ? flat_at[0] * w.x + flat_at[1] * w.y + flat_at[2] * w.z : w);
    }
    h.laid_soft = dot(laid_soft, w);
    h.laid_section = laid0 * w.x + laid1 * w.y + laid2 * w.z;
    h.laid_near = near0 * w.x + near1 * w.y + near2 * w.z;
    h.laid = inst.laid;
    const float softest = max(laid_soft.x, max(laid_soft.y, laid_soft.z)); // (its edge's: the road's own setting)
    if (h.laid) {
        // A road's bank runs in under the ground beside it, and is drawn as if it lay a little higher
        // the further it is (raster.slang): seen where it is still just under the ground, it stood in
        // the ground's own shadow, a thin dark line along a far road's edge (the owner's PC,
        // 2026-12-26). So looked up as high as it is drawn, from nothing at the points next in from its
        // edge. Between them a hand's breadth of it at most, for a far ground triangle that cuts just
        // over the road (a faint line across it): more, and a low sun's shadow jogged at the road's edge.
        const float over = abs(eye.y - h.world.y);
        const float drawn = min(f.grow.w * max(depth_ahead(f, h.world), 0.0), k_laid_most * over);
        h.shadow_world.y += max(min(drawn, 0.04), softest > 0.0 ? drawn * h.laid_soft / softest : 0.0);
    }
    const bool skin = (h.flags & (k_material_skin | k_material_eye | k_material_hair_cards)) != 0u;
    if (any(h.textures != k_no_texture) || skin || h.laid) { // (a laid mesh's: its grain, laid_grain)
        // How far the uv moves to the neighbouring pixels: their rays met
        // with this triangle's plane (unclamped, so the footprint stays
        // right at its edges).
        h.uv = uv0 * w.x + uv1 * w.y + uv2 * w.z;
        const float2 uv_here = uv0 * here.x + uv1 * here.y + uv2 * here.z;
        // (A road's where the ray meets its plane, not brought onto the triangle: an edge pixel's other
        // triangle, half a pixel but a metre off, was read 0.7 m to the side, a pale tick across a wheel's
        // track at every row of the road's points; the owner's PC, 2026-12-26.)
        if (h.laid && here.w > 0.0 && all(abs(here.xyz) < 8.0)) {
            h.uv = uv_here;
        }
        h.uv_dx = uv_step(plane_barycentrics(dir + f.ray_x.xyz * (2.0 / f.width), a - eye, b - eye, c - eye), uv_here, uv0, uv1, uv2,
                          float2(1.0, 0.0));
        h.uv_dy = uv_step(plane_barycentrics(dir - f.ray_y.xyz * (2.0 / f.height), a - eye, b - eye, c - eye), uv_here, uv0, uv1, uv2,
                          float2(0.0, 1.0));
    }
    // (A laid mesh too: a road's section goes by its tangent, road_shape, with or without a normal map.)
    if (h.textures.y != k_no_texture || skin || inst.laid) {
        // The tangent turns with the mesh (not as a normal does); a
        // mirroring instance flips the bitangent.
        const float3 object_tangent = t0.xyz * w.x + t1.xyz * w.y + t2.xyz * w.z;
        const float3 world_tangent = float3(dot(inst.model[0].xyz, object_tangent),
                                            dot(inst.model[1].xyz, object_tangent),
                                            dot(inst.model[2].xyz, object_tangent));
        const float det = dot(inst.model[0].xyz, cross(inst.model[1].xyz, inst.model[2].xyz));
        h.tangent = float4(world_tangent, det < 0.0 ? -t0.w : t0.w);
    }
    h.instance = entry.x;
    h.material = inst.material;
    h.copy_tone = inst.copy_tone;
    h.blotches_own = inst.blotches_own;
    h.blotches_none = inst.blotches_none;
    h.paved = inst.paved;
    const float3 at_rest = pa * w.x + pb * w.y + pc * w.z;
    h.blotch_at = to_world(inst, at_rest); // (not where the wind bends it to: they would crawl over a tree)
    if (inst.blotches_own) {
        // (Metres along its own axes: its scale kept, its turn and place taken out. Moved by its
        // tone, so copies of one thing do not carry the same blotches.)
        const float3 axes = float3(length(float3(inst.model[0].x, inst.model[1].x, inst.model[2].x)),
                                   length(float3(inst.model[0].y, inst.model[1].y, inst.model[2].y)),
                                   length(float3(inst.model[0].z, inst.model[1].z, inst.model[2].z)));
        h.blotch_at = at_rest * axes + float3(0.731, 0.377, 0.913) * float(inst.copy_tone);
    }
    h.cluster = entry.y & ~k_relief_refined;
    h.level = cluster.level;
    h.center = to_world(inst, mesh.bounds.xyz);
    h.radius = mesh.bounds.w * inst.max_scale;
    h.scale = inst.max_scale;
    h.always_mesh = inst.always_mesh;
    return h;
}

// --- Grime (gpu::MaterialGrime) ----------------------------------------------

// A value noise over cells `period` to a wrap (lattice corners taken modulo it, so the wrapped
// place gpu::k_grime_wrap metres on shows no seam), 0 to 1, smooth.
// `period` for each axis: one may run slower. (Each corner's number: its three cells' products
// mixed at once, the eight of them in two vectors.)
uint4 grime_mix(uint4 h) {
    h ^= h >> 15u;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12u;
    h *= 0x297A2D39u;
    return h ^ (h >> 15u);
}
float grime_noise(float3 p, float3 period, uint salt) {
    const float3 lattice = floor(p);
    const float3 f = p - lattice;
    const float3 u = f * f * (3.0 - 2.0 * f);
    // (0 to period - 1; the half: a divide that comes out a hair under a whole number does not
    // leave a cell at `period` itself.)
    const float3 i0 = lattice - period * floor((lattice + 0.5) / period);
    float3 i1 = i0 + 1.0;
    i1 = float3(i1.x >= period.x ? 0.0 : i1.x, i1.y >= period.y ? 0.0 : i1.y, i1.z >= period.z ? 0.0 : i1.z);
    const uint3 k = uint3(0x9E3779B1u, 0x85EBCA77u, 0xC2B2AE3Du);
    const uint3 c0 = uint3(i0) * k;
    const uint3 c1 = uint3(i1) * k;
    const uint4 xy = uint4(c0.x ^ c0.y, c1.x ^ c0.y, c0.x ^ c1.y, c1.x ^ c1.y) ^ (salt * 0x27D4EB2Fu);
    const float4 near = float4(grime_mix(xy ^ c0.z) >> 8u);
    const float4 far = float4(grime_mix(xy ^ c1.z) >> 8u);
    const float4 z = lerp(near, far, u.z);
    const float2 y = lerp(z.xy, z.zw, u.y);
    return lerp(y.x, y.y, u.x) * (1.0 / 16777216.0);
}

// Two such noises about their middle (-1/2 to 1/2), each times its weight (0: not read), a loop so
// that shaders hold its code once: `p` and `period` the first's, the second at `finer` times the detail.
float grime_layers(float3 p, float3 period, float finer, float2 weights, uint salt) {
    float sum = 0.0;
    [loop] for (uint k = 0u; k < 2u; ++k) {
        const float weight = k == 0u ? weights.x : weights.y;
        const float times = k == 0u ? 1.0 : finer;
        if (weight > 0.0) {
            sum += (grime_noise(p * times, period * times, salt + k) - 0.5) * weight;
        }
    }
    return sum;
}

// Dirt splashed up from the ground (within ground_heights.slang's k_grime_ground_reach of the camera): what its
// colour is times at its worst (a brown darkening, not a grey one).
static const float3 k_grime_ground_tint = float3(0.42, 0.34, 0.26);
static const float k_grime_wrap = 4096.0;   // gpu::k_grime_wrap
static const uint k_grime_ground_at = 632u; // gpu::ResolveExtras::grime_ground

// Metres it stands over the ground under it (under 0: a cellar); far over any reach where there is no ground to tell
// by, or it is laid on it (a road, however steep). `within`: how high over it is asked for: where the whole tile of
// ground lies lower than that under it (most of a wall on level ground), as far over it, for one look in the table.
// `under`: seam_ground's, for all that asks after this.
float over_ground(Hit s, float within, out SeamGround under) {
    under = no_seam_ground();
    if (s.laid || length(s.blotch_at) >= k_grime_ground_reach) {
        return 1e6;
    }
    const WaterBed heights = load_ground_heights(read_buffer(push.extras), push.extras_offset + k_grime_ground_at);
    float ground;
    if (heights.on == 0u || !bed_ground(heights, s.blotch_at.xz, ground, under.rise, s.blotch_at.y - within)) {
        return 1e6;
    }
    under.over = s.blotch_at.y - ground;
    under.held = under.over > -0.3;
    return under.over;
}

// What years of weather leave on walls: three pictures (gpu::ResolveExtras::wear_snow and on; tools/make_wear_textures.py).
// Where a pixel lies in the world for them, and what it covers of the surface there.
struct WearSpot {
    float3 place;  // metres in the world, wrapped at k_grime_wrap
    float3 n;      // the side's normal
    float3 longer; // metres the pixel covers, its longer way (seen edge-on) and the way across it
    float3 across;
};
WearSpot wear_spot(float3 place, float3 n, float3 dir, float edge_on, float pixel) {
    WearSpot w;
    w.place = place;
    w.n = n;
    const float3 along = dir - n * dot(dir, n);
    const float3 unit = safe_normalize(along, safe_normalize(cross(n, abs(n.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)), float3(1.0, 0.0, 0.0)));
    w.longer = unit * (pixel / max(edge_on, 0.02));
    w.across = cross(n, unit) * pixel;
    return w;
}
// One of them on an upright side: `wide` metres along the wall a repeat (a whole number of them in k_grime_wrap), `v` how
// far down the picture the pixel is, `high` metres its height covers. Along x or z by the way the side faces, blended
// over the few degrees between.
float wear_picture(uint picture, WearSpot w, float wide, float v, float high) {
    const float2 facing = w.n.xz * w.n.xz;
    const float x_share = saturate((facing.x / max(facing.x + facing.y, 1e-6) - 0.4) * 5.0);
    float sum = 0.0;
    [loop] for (uint k = 0u; k < 2u; ++k) {
        const float share = k == 0u ? x_share : 1.0 - x_share;
        if (share > 0.0) {
            const float2 at = float2((k == 0u ? w.place.z : w.place.x) / wide, v);
            const float2 gx = float2((k == 0u ? w.longer.z : w.longer.x) / wide, w.longer.y / high);
            const float2 gy = float2((k == 0u ? w.across.z : w.across.x) / wide, w.across.y / high);
            sum += share * read_texture(picture).SampleGrad(get_sampler(k_sampler_anisotropic_wrap), at, gx, gy).r;
        }
    }
    return sum;
}

// How far outdoors a side stands, by the weather's cover map (metre texels: the height of what is on top) a metre out from
// it (`n`: the normal of the side seen, a two-sided wall's other). Blended between four texels and read as a vote: over
// half of them roofed counts as under one, a quarter as out in the open, so a wall's own roof before it and the open air
// behind it, each less than half, change nothing. `up`: over_ground's.
struct Outdoors {
    float left;   // 0 to 1: how abandoned it is (gpu::MaterialGrime::wear), told before the rest
    float ground; // 0 to 1: dirt from the ground, and algae (what stands no higher over the ground than a box or a hedge is no roof)
    float rain;   // 0 to 1: what rain brings; 0 with no map to tell by
    float floors; // 0 to 1: of what faces up: no roof over it (what stands lower than one over it is none)
    float under_top; // 1 right under its own top, where the rain comes over it, to 0 many metres down or with none found
    bool known;   // there is a map
};
// Four texels of its wide square round `xz` (camera-relative): what is on top there, over the camera, and the share of each.
float4 cover_round(Sky sky, float2 xz, out float4 share) {
    const float2 at = (xz - sky.cover_origin) * (float(k_cover_size) / sky.cover_size) - 0.5;
    const float2 corner = clamp(floor(at), 0.0, float(k_cover_size) - 2.0);
    const float2 w = saturate(at - corner);
    share = float4((1.0 - w.x) * w.y, w.x * w.y, w.x * (1.0 - w.y), (1.0 - w.x) * (1.0 - w.y)); // (cover_open's order)
    return read_texture_float(sky.cover).GatherRed(get_sampler(k_sampler_linear_clamp),
                                                   (corner + 1.0) / float2(float(k_cover_size), float(k_cover_rows))) + sky.cover_near.w;
}
// How open they say it is, for dirt from the ground (`low`: metres that stands over the ground, of what is no roof) and for rain.
// (z: and for what faces up, where all that stands over it is its roof.)
float3 cover_votes(float4 over, float4 share, float low) {
    return float3(dot(share, saturate((k_cover_low - over - low) * 2.0 + 0.5)), dot(share, saturate((0.25 - over) * 2.0)),
                  dot(share, saturate((k_cover_low - over) * 2.0)));
}
// `rains`: what rain brings is asked for too (else `rain`, `floors` and `under_top` stay 0, for a look less).
Outdoors stands_outdoors(Sky sky, bool sky_on, Hit s, float3 n, float up, bool rains) {
    Outdoors o = { 0.0, 1.0, 0.0, 0.0, 0.0, false };
    const float far = length(s.world);
    if (!sky_on || (sky.weather_flags & 4u) == 0u || far >= k_grime_ground_reach * 0.98) {
        return o;
    }
    const float2 out_from = n.xz / max(length(n.xz), 0.3); // (a floor: what is over the place itself)
    const bool grounded = up < 1e5;
    // (Further out in the distance: the map is made of voxels, up to a metre there, a wall's own standing out before it.)
    const float before = 1.0 + saturate((far - 24.0) / 64.0);
    float4 share;
    float4 high = cover_round(sky, s.world.xz + out_from * before, share);
    const float highest = max(max(high.x, high.y), max(high.z, high.w));
    const float low = grounded ? clamp(up, 0.0, 2.0) : 0.0;
    float3 open = cover_votes(high - s.world.y, share, low);
    [branch] if (highest > 128.0) {
        // (A top over 128 m up is met in voxels of 2 m and more, a tower's own standing out before it: as far out. The
        // more open of the two, or a tower across a lane from a low wall roofed it.)
        high = cover_round(sky, s.world.xz + out_from * max(before, exp2(ceil(log2(highest / 128.0)))), share);
        open = max(open, cover_votes(high - s.world.y, share, low));
    }
    open = smoothstep(0.5, 0.75, open);
    o.ground = open.x;
    o.known = true;
    [branch] if (rains) {
        o.rain = open.y;
        o.floors = open.z;
        // (A hand's width inside it: what is on top of the side itself. The bare ground beside a thin wall is not.)
        const float4 over = cover_round(sky, s.world.xz - out_from * 0.25, share) - s.world.y;
        const float4 stands = grounded ? step(0.7, over + up) : step(-0.3, over);
        o.under_top = saturate(1.6 * dot(share, stands * exp(-0.35 * max(over, 0.0))));
    }
    return o;
}

// How dirty a side of something is from the ground under it (`up`: over_ground's), 0 to 1: all at the ground, none `reach`
// metres up it, higher and lower along it by splashes of its own (a noise of tufts 0.4 m and
// 0.14 m across, at `place`: metres in the world, wrapped at k_grime_wrap; fading to its
// middle where they near a pixel, `footprint`) and by `ragged` (-1 to 1, the blotches' noise). Tops take none (what falls on them is
// not splashed up; a pavement stays as it is), nor undersides, nor what lies under the ground (a cellar),
// nor what is laid on it (a road, however steep).
float ground_dirt(Hit s, float up, float reach, float ragged, float3 place, float footprint) {
    const float far = length(s.blotch_at);
    const float near = 1.0 - smoothstep(k_grime_ground_reach * (2.0 / 3.0), k_grime_ground_reach, far);
    // (By the smoothed normal: by the triangle's own a round rock would show its facets.)
    const float side = (1.0 - smoothstep(0.35, 0.8, s.n.y)) * smoothstep(-0.8, -0.35, s.n.y);
    if (near * side <= 0.0 || up >= reach * 1.9) {
        return 0.0; // (most of what stands there: no noise read)
    }
    const float wide = saturate(0.125 / max(footprint, 1e-6) - 0.5);
    const float thin = saturate(0.0375 / max(footprint, 1e-6) - 0.5);
    // (Its cells turned across all three axes, or along a wall they line up as a comb. By whole numbers,
    // so what is a wrap apart still reads the same.)
    const float3 p = float3(2.0 * place.x + place.y - place.z, 2.0 * place.y - place.x - place.z, place.x + place.y + 2.0 * place.z);
    const float tufts = grime_layers(p, k_grime_wrap.xxx, 3.0, float2(wide, 0.5 * thin), 3u);
    const float left = saturate(1.0 - max(up, 0.0) / (reach * (1.0 + clamp(tufts * 1.1, -0.7, 0.7) + 0.2 * ragged)));
    return near * side * left * left * (3.0 - 2.0 * left) * smoothstep(-0.7, -0.2, up);
}

// What grime lays over this copy of its thing (gpu::MaterialGrime): xyz, what its colour is times;
// w, what its roughness gains. The copy's tone: 1 - copy_tone / 2 to 1 + copy_tone / 2 (each
// placed copy its own, render::Instance::seed), so a kit's walls and curbs do not look cloned.
// Its blotches: a noise of two layers (the second half as large) in the world, or in its own space
// for what can move, darker and rougher where dirtier; each layer fades to its middle where its
// cells come near a pixel (`footprint`: metres a pixel covers here, its longer way along a surface
// seen edge-on), so far off nothing sparkles. The smoother it is (`rough`) the fainter they are, none
// under 0.1: mirrors and polished things stay clean.
// Over both, on what stands in the world outdoors (`outdoors`: stands_outdoors), dirt splashed up from the ground
// (ground_dirt) and the runs rain leaves down it; `green`: how much of it algae covers, at its damp foot.
// (1, 1, 1, 0) where its material has none (or no material has any grime this frame).
// `weathers`: its row's second half (its splashes, wear). `view`: the way the eye looks at it, `edge_on` and `pixel`: wear_spot's.
float4 grime_over(Extras e, Hit s, uint4 weathers, float3 view, float edge_on, float pixel, Outdoors outdoors, float up, float rough, out float green) {
    green = 0.0;
    if ((e.grime_on & 1u) == 0u) {
        return float4(1.0, 1.0, 1.0, 0.0);
    }
    const uint at = e.grime_offset + min(s.material, e.grime_count) * 32u;
    const uint4 g = read_buffer(e.grime).Load4(at);
    const float copy_tone = asfloat(g.x);
    const float footprint = pixel / max(edge_on, 1e-3);
    const float takes = s.blotches_none ? 0.0 : smoothstep(0.1, 0.35, rough);
    const float noise = asfloat(g.y) * takes;
    // (Evenly from -1/2 to just under 1/2; the middle tone, a copy with no seed, exactly 0.)
    const float tone = (float(s.copy_tone) - float(k_copy_tones / 2u)) / float(k_copy_tones);
    float4 over = float4((1.0 + copy_tone * tone).xxx, 0.0);
    float dirt = 0.0; // (the blotches: -1 dirtiest to 1 cleanest)
    if (noise > 0.0) {
        const float frequency = asfloat(g.z);
        const float period = float(g.w);
        const float3 p = (s.blotches_own ? s.blotch_at : s.blotch_at + e.grime_place) * frequency;
        const float cell = 1.0 / max(frequency, 1e-6); // metres across the larger layer's cells
        const float big = saturate(cell / max(footprint, 1e-6) * 0.25 - 0.5);
        const float fine = saturate(cell * 0.5 / max(footprint, 1e-6) * 0.25 - 0.5);
        const float n = grime_layers(p, period.xxx, 2.0, float2(0.7 * big, 0.3 * fine), 1u);
        // (Value noise keeps near its middle: stretched so the dirtiest and cleanest reach the ends.)
        dirt = clamp(n * 2.8, -1.0, 1.0);
        over.xyz *= 1.0 + noise * 0.6 * dirt;
        over.w = noise * 0.25 * max(-dirt, 0.0);
    }
    if (s.blotches_own || takes <= 0.0 && outdoors.left <= 0.0) {
        return over;
    }
    const float3 place = s.blotch_at + e.grime_place;
    const float2 splashed = asfloat(weathers.xy); // how much, metres up
    // (Abandoned: indoors the ground's dirt, stains and algae come as they do outdoors, and more of them everywhere.)
    const float left = outdoors.left;
    float inside = 0.0; // (of what is abandoned: how far under a roof; none where no map tells)
    if (left > 0.0) {
        inside = outdoors.known ? 1.0 - outdoors.rain : 0.0;
        outdoors.under_top = max(outdoors.under_top, outdoors.known ? 0.5 - 0.5 * outdoors.rain : 0.5);
        outdoors.ground = max(outdoors.ground, left);
        outdoors.rain = max(outdoors.rain, left);
        over.xyz *= 1.0 - 0.18 * left * (1.0 - 0.6 * dirt);
        over.w += 0.1 * left;
    }
    const float splashes = saturate(splashed.x + 0.3 * left);
    if (splashes * outdoors.ground > 0.0) {
        const float d = splashes * takes * outdoors.ground * ground_dirt(s, up, splashed.y, -dirt, place, footprint);
        over.xyz *= lerp(float3(1.0, 1.0, 1.0), k_grime_ground_tint, d);
        over.w += 0.3 * d;
    }
    [branch] if (e.wear.w == 0u || (left <= 0.0 && ((weathers.w & 0xFFFFu) == 0u || !outdoors.known))) {
        return over;
    }
    // (Rain streaks, algae; on its sides, as ground_dirt's.)
    float2 wear = saturate(float2(uint2(weathers.w, weathers.w >> 8u) & 255u) * (outdoors.known ? 1.0 / 255.0 : 0.0) + left * float2(0.45, 0.3));
    wear *= takes * float2(outdoors.rain, outdoors.ground) * (1.0 - smoothstep(80.0, 120.0, length(s.blotch_at))) *
            (1.0 - smoothstep(0.35, 0.8, s.n.y)) * smoothstep(-0.8, -0.35, s.n.y);
    [branch] if (wear.x + wear.y <= 0.0) {
        return over;
    }
    const WearSpot w = wear_spot(place, s.face_n, view, edge_on, pixel);
    // (Where along the wall: turned across the axes, so a wall along either runs through it.)
    const float2 along = float2(w.place.x + w.place.z, w.place.x - w.place.z);
    const bool grows = wear.y > 0.0 && up < 0.7 && up > -0.3;
    const float often = left > 0.0 ? 0.5 : 0.125; // (abandoned: the stretches are shorter)
    // Each one's noise along the wall and its picture (a loop: shading holds them once).
    float2 along_it = float2(0.0, 0.0);
    float2 drawn = float2(0.0, 0.0);
    [loop] for (uint k = 0u; k < 2u; ++k) {
        const bool first = k == 0u;
        if (first ? wear.x > 0.0 : grows) {
            const float2 one = first ? float2(1.0, 0.0) : float2(0.0, 1.0);
            const float wide = first ? 4.0 : 2.0;
            along_it += one * grime_noise(first ? float3(along.x, w.place.y, along.y) * float3(often, 0.125, often) : float3(along.x, 0.5, along.y) * 0.5,
                                          k_grime_wrap * (first ? float3(often, 0.125, often) : float3(0.5, 0.5, 0.5)), first ? 12u : 11u);
            drawn += one * wear_picture(first ? e.wear.y : e.wear.z, w, wide, -w.place.y / wide, wide);
        }
    }
    if (wear.x > 0.0) {
        // Strongest where the water comes over the top, thinning down the wall, never quite gone; more on one stretch
        // than the next (the picture alone would stand in rows up a tower).
        // (Indoors it is a leak here and there, a metre or two of wall under each: all along every wall they read as planks.)
        // (Their mean before a pixel is as wide as they are.)
        const float leaks = lerp(0.37, 0.08 + 1.05 * smoothstep(0.5, 0.75, along_it.x), saturate(0.35 / max(length(w.longer.xz), 1e-6) - 0.5));
        const float much = lerp(0.35 + 0.9 * along_it.x, leaks, inside);
        const float runs = saturate(wear.x * 1.7 * (0.4 + 0.6 * outdoors.under_top)) * much * saturate(1.5 * drawn.x);
        over.xyz *= lerp(float3(1.0, 1.0, 1.0), float3(0.36, 0.33, 0.29), runs);
        over.w += 0.15 * runs;
    }
    if (grows) {
        // In patches a metre or two long along the wall: where it stays damp; most of a side turned north.
        const float damp = smoothstep(0.35, 0.75, along_it.y + 0.2 * saturate(-s.n.z)) * saturate(1.0 - max(up, 0.0) / (0.3 + 0.4 * along_it.y));
        green = saturate(wear.y * 2.0) * damp * saturate(1.6 * drawn.y);
        over.w += 0.1 * green;
    }
    return over;
}

// --- Roads (gpu::MaterialRoad) ----------------------------------------------

static const uint k_road_bytes = 48u; // gpu::MaterialRoad
static const uint k_road_half = 2u;   // gpu::k_road_half and on
static const uint k_road_turned = 4u;

// A road's hit as its textures are read, where they are pictures of a road (gpu::MaterialRoad::image):
// its uv (steps and tangent with it) moved from metres along and across the road to where that lies
// in the picture, which spans the road from edge to edge whatever its width, or half of it, the
// other half its mirror image. Where that side of it lies on another road the picture's bare
// surface alone is read, folded back and forth from where it ends, so no painted line or verge
// runs over the other road: the line stops there, as paint does. Any other hit as it is.
Hit road_image(Extras e, Hit s) {
    if (!s.laid || s.material >= e.road_count || s.laid_section.x <= 0.0) {
        return s;
    }
    ByteAddressBuffer roads = read_buffer(e.roads);
    const uint at = e.roads_offset + s.material * k_road_bytes;
    const uint4 p = roads.Load4(at + 16u); // what it is, metres an image, its span, its bare surface
    if (p.x == 0u) {
        return s;
    }
    const float repeat = asfloat(roads.Load(at));
    const float2 span = float2(p.z & 0xffffu, p.z >> 16u) / 65535.0;
    const float2 bare = float2(p.w & 0xffffu, p.w >> 16u) / 65535.0;
    const bool half_road = (p.x & k_road_half) != 0u;
    const float across = s.uv.x * repeat / s.laid_section.x; // -1 its left edge, 1 its right
    // How much of the picture a step across the road crosses, and which way.
    float per = span.y - span.x;
    float c = span.x + per * saturate(half_road ? abs(across) : across * 0.5 + 0.5);
    per *= half_road ? (across < 0.0 ? -1.0 : 1.0) : 0.5;
    float2 dc = float2(s.uv_dx.x, s.uv_dy.x) * (repeat / s.laid_section.x * per);
    // (Not so near where the road ends in the picture that the pixel reads past it, round to the
    // picture's other side: from afar a verge's edge took on the middle's line.)
    const float lo = min(span.x, span.y);
    const float hi = max(span.x, span.y);
    const float reach = min(0.5 * (abs(dc.x) + abs(dc.y)), 0.5 * (hi - lo));
    c = clamp(c, lo + reach, hi - reach);
    const float wide = bare.y - bare.x;
    if (wide > 0.0) {
        const float left = s.laid_section.z;
        const float right = s.laid_section.w;
        // (Its middle where both sides do: a side road joining leaves the middle's line.)
        const float over = abs(across) < 0.35 ? min(left, right) : (across < 0.0 ? left : right);
        // (A worn end, where a pixel is finer than the wear.)
        const float worn = 0.3 * saturate(1.5 - length(float2(s.uv_dx.y, s.uv_dy.y)) * repeat * 6.0);
        if (over > 0.0 && over + worn * (laid_noise(s.uv * repeat * 3.0, 4096.0) - 0.5) > 0.5) {
            float t = (c - bare.x) / wide;
            t -= 2.0 * round(t * 0.5);
            if (t < 0.0) {
                per = -per;
                dc = -dc;
            }
            c = bare.x + wide * abs(t);
        }
    }
    const float along = repeat / asfloat(p.y);
    const float l = s.uv.y * along;
    const float2 dl = float2(s.uv_dx.y, s.uv_dy.y) * along;
    const float way = per < 0.0 ? -1.0 : 1.0; // the picture's side to the road's: the same, or mirrored
    if ((p.x & k_road_turned) != 0u) {
        s.uv = float2(l, c);
        s.uv_dx = float2(dl.x, dc.x);
        s.uv_dy = float2(dl.y, dc.y);
        // (Its u runs as v did, against the bitangent, and its v as u did.)
        s.tangent = float4(-cross(s.n, s.tangent.xyz) * s.tangent.w, -way * s.tangent.w);
    } else {
        s.uv = float2(c, l);
        s.uv_dx = float2(dc.x, dl.x);
        s.uv_dy = float2(dc.y, dl.y);
        s.tangent = float4(s.tangent.xyz * way, s.tangent.w * way);
    }
    return s;
}

// What the colour of a road's picture is times on another road and for some metres round it. A
// picture of a real road has lighter and darker stretches, and where two roads cross each one's
// ended at the other's in a step as straight as the crossing's edge. So toward a crossing the
// surface's colour round the pixel (read coarsely, of the bare surface alone) is taken out and that
// surface's mean put in, on both roads alike; grain and cracks stay. It comes in over metres
// (Hit::laid_near). `textured`: as road_image gives it.
float3 road_even(Extras e, Hit s, Hit textured) {
    if (!s.laid || s.material >= e.road_count || s.laid_section.x <= 0.0 || max(s.laid_near.x, s.laid_near.y) <= 0.0 ||
        s.textures.x == k_no_texture) {
        return 1.0;
    }
    ByteAddressBuffer roads = read_buffer(e.roads);
    const uint at = e.roads_offset + s.material * k_road_bytes;
    const uint kind = roads.Load(at + 16u);
    const float3 mean = asfloat(roads.Load3(at + 32u));
    const uint plain = roads.Load(at + 28u);
    const float2 bare = float2(plain & 0xffffu, plain >> 16u) / 65535.0;
    const float wide = bare.y - bare.x;
    if (kind == 0u || wide <= 0.0 || min(mean.x, min(mean.y, mean.z)) <= 0.0) {
        return 1.0;
    }
    const bool turned = (kind & k_road_turned) != 0u;
    const float c = turned ? textured.uv.y : textured.uv.x;
    // (All of it from where the nearer side is half way there, so a side road that ends at this
    // one's middle finds it even; and less past the bare surface's ends, none where the other lane is.)
    const float across = saturate(s.uv.x * asfloat(roads.Load(at)) / s.laid_section.x * 0.5 + 0.5);
    const float much = saturate(2.0 * lerp(s.laid_near.x, s.laid_near.y, across)) *
                       saturate(2.0 - 2.0 * max(bare.x - c, c - bare.y) / wide);
    if (much <= 0.0) {
        return 1.0;
    }
    // The coarsest level whose texels are at most a quarter of the bare surface wide, no nearer its
    // ends than one and a half of them: no line is in it.
    Texture2D<float4> map = read_texture_nonuniform(s.textures.x);
    float2 size;
    map.GetDimensions(size.x, size.y);
    const float texels = max(turned ? size.y : size.x, 1.0);
    const float level = floor(log2(max(0.25 * wide * texels, 1.0)));
    const float margin = min(1.5 * exp2(level) / texels, 0.5 * wide);
    const float inside = clamp(c, bare.x + margin, bare.y - margin);
    const float2 uv = turned ? float2(textured.uv.x, inside) : float2(inside, textured.uv.y);
    const float3 here = map.SampleLevel(get_sampler(k_sampler_linear_wrap), uv, level).rgb;
    return lerp(float3(1.0, 1.0, 1.0), clamp(mean / max(here, 1e-4), 0.5, 2.0), much);
}

// The shape of a road's own section at a pixel, for the weather: water runs off its crown to the
// gutters along its sides and stands in the wheel tracks, worn a little deeper; snow is packed in
// them. A road of two lanes has a pair of tracks in each, a narrow one a pair down its middle.
// None where it lies on another road (two roads' lanes would cross), nor where the ground shows
// through its soft edge (`ground`, 0 to 1). Far off the tracks are their mean, not gone.
GroundShape road_shape(Extras e, Hit s, float ground) {
    GroundShape o = {};
    if (!s.laid || s.material >= e.road_count) {
        return o;
    }
    const float3 r = asfloat(read_buffer(e.roads).Load3(e.roads_offset + s.material * k_road_bytes)); // repeat, puddles, tracks
    const float side = s.laid_section.x; // metres from its middle to its edge
    const float x = abs(s.uv.x) * r.x;
    const float own = (1.0 - s.laid_section.y) * (1.0 - ground);
    if (r.x <= 0.0 || side <= 0.0 || own <= 0.0) {
        return o;
    }
    const float footprint = length(float2(s.uv_dx.x, s.uv_dy.x)) * r.x; // metres a pixel spans across the road
    const bool lanes = side >= 2.4;
    const float lane = lanes ? side * 0.5 : 0.0;
    const float off = (abs(x - lane) - min(0.8, side * 0.5)) / 0.3; // from a track's middle, in its own half widths
    const float d = abs(off);
    // (A track is 0.64 m of it all told: two or four of them over the road's width.)
    const float mean = min((lanes ? 1.28 : 0.64) / side, 1.0);
    const float seen = saturate(2.0 - footprint / 0.4);
    const float groove = exp2(-d * d);
    const float track = lerp(mean, groove, seen);
    // (Deepest a little in from the edge and level with it at it: water there ends with the ground's
    // own, not in a line along the edge.)
    const float deepest = side - min(0.35, side * 0.2);
    const float gutter = (x < deepest ? smoothstep(side - min(1.0, side * 0.5), deepest, x) : 1.0 - smoothstep(deepest, side, x)) *
                         saturate(2.0 - footprint / 0.6);
    o.low = r.y * (0.008 * track + 0.014 * gutter - 0.006 * saturate(1.0 - x / side)) * own;
    o.driven = r.z * own;
    o.track = groove;
    o.mean = mean;
    o.seen = seen;
    o.lane = s.uv * r.x;
    o.span = float2(footprint, length(float2(s.uv_dx.y, s.uv_dy.y)) * r.x);
    // The groove is -groove * (1 - 0.6 off^2): pressed down in the middle, the snow pushed up along
    // its sides. (Its slope across the road, toward +u.)
    const float2 right = safe_normalize(float3(s.tangent.x, 0.0, s.tangent.z), float3(1.0, 0.0, 0.0)).xz;
    const float slope = off * groove * (2.586 - 0.832 * off * off) / 0.3 * (x < lane ? -1.0 : 1.0) * (s.uv.x < 0.0 ? -1.0 : 1.0);
    o.lean = right * (-slope * saturate(2.0 - footprint / 0.15)); // (finer than the groove: it turns within it)
    // (The way +v grows, whichever side +u lies on: a road's own mesh has it to the other side than a plain
    // slab's, and the tyres' cuts were lit from the wrong end.)
    o.across = right;
    o.along = float2(-right.y, right.x) * s.tangent.w;
    return o;
}

// --- Material textures ------------------------------------------------------


// A material texture at the pixel's uv, filtered over the pixel's
// footprint (anisotropic, its mip from the ray differentials).
float4 material_sample(uint descriptor, Hit s) {
    return read_texture_nonuniform(descriptor)
        .SampleGrad(get_sampler(k_sampler_anisotropic_wrap), s.uv, s.uv_dx, s.uv_dy);
}

// A texture at `uv` through a smooth cubic B-spline over its largest
// level's texels (Sigg and Hadwiger, GPU Gems 2 ch. 20: four bilinear
// reads), for a map seen so close its texels are wider than a pixel:
// plain bilinear filtering shows the texel grid there as creases.
float4 sample_smooth(Texture2D<float4> t, float2 uv, float2 size) {
    const SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    const float2 p = uv * size - 0.5;
    const float2 i = floor(p);
    const float2 f = p - i;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;
    const float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    const float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    const float2 w2 = (1.0 + 3.0 * f + 3.0 * f2 - 3.0 * f3) / 6.0;
    const float2 w3 = f3 / 6.0;
    const float2 g0 = w0 + w1;
    const float2 g1 = w2 + w3;
    // (Texel centres at i + 0.5: the reads between each pair of texels.)
    const float2 a = (i - 0.5 + w1 / g0) / size;
    const float2 b = (i + 1.5 + w3 / g1) / size;
    return g0.y * (g0.x * t.SampleLevel(wrap, float2(a.x, a.y), 0.0) + g1.x * t.SampleLevel(wrap, float2(b.x, a.y), 0.0)) +
           g1.y * (g0.x * t.SampleLevel(wrap, float2(a.x, b.y), 0.0) + g1.x * t.SampleLevel(wrap, float2(b.x, b.y), 0.0));
}

// `uv` moved, by `amount` (0 to 1), so that one bilinear read at it
// eases across each texel (smoothstep between texel centres, Quilez's
// "improved texture interpolation"): one read in place of sample_smooth's
// four, with no crease along the texel grid where the texels are wider
// than a pixel (each texel's middle flat instead). For a map seen too
// close for sample_smooth's cost: skin detail's copies, and a
// multisampled edge's other surfaces' reads (eased_slopes).
float2 eased_uv(float2 uv, float2 size, float amount) {
    const float2 p = uv * size + 0.5;
    const float2 i = floor(p);
    const float2 f = p - i;
    return (i + lerp(f, f * f * (3.0 - 2.0 * f), amount) - 0.5) / size;
}

// Texels of a `size` texture a pixel spans at uv steps `dx`, `dy` (the
// longer way: under 1, its texels are wider than a pixel).
float texels_per_pixel(float2 dx, float2 dy, float2 size) {
    return max(length(dx * size), length(dy * size));
}

// A normal map's slopes (R and G, -1 to 1) at `uv`, filtered over the
// pixel's footprint (`dx`, `dy`), but where its texels are wider than a
// pixel (`texels` a pixel, of a `size` texture, under 1) through
// sample_smooth: fully from two pixels a texel, bilinear down to one. (Not
// eased_uv's one read: from two to eight pixels a texel that read a giant's
// pores coarse and leathery as she walked; the owner's PC, 2026-12-16.)
float2 sharp_slopes(Texture2D<float4> map, float2 uv, float2 dx, float2 dy, float2 size, float texels) {
    const float smooth = saturate(2.0 * (1.0 - texels));
    float2 xy = float2(0.0, 0.0);
    if (smooth < 1.0) {
        xy = map.SampleGrad(get_sampler(k_sampler_anisotropic_wrap), uv, dx, dy).rg;
    }
    if (smooth > 0.0) {
        xy = lerp(xy, sample_smooth(map, uv, size).rg, smooth);
    }
    return xy * 2.0 - 1.0;
}

// One eased read of a normal map's slopes where its texels are wider than a pixel (as
// sharp_slopes but never sample_smooth's four: for a multisampled edge's other surfaces).
float2 eased_slopes(Texture2D<float4> map, float2 uv, float2 dx, float2 dy, float2 size, float texels) {
    if (!(texels < 1.0)) {
        return map.SampleGrad(get_sampler(k_sampler_anisotropic_wrap), uv, dx, dy).rg * 2.0 - 1.0;
    }
    return map.SampleLevel(get_sampler(k_sampler_linear_wrap), eased_uv(uv, size, saturate(2.0 * (1.0 - texels))), 0.0).rg * 2.0 -
           1.0;
}

// The shading normal: the surface's bent by the material's normal map
// (x and y in R and G, z rebuilt; in the frame of the tangent, made
// perpendicular to the normal, and the bitangent its sign gives). Skin
// seen so close that the map's texels are wider than a pixel (a giant's,
// up close) reads it smoothly (sharp_slopes) in place of bilinearly; for
// `edge`, one of a multisampled edge pixel's other surfaces (a share of
// one pixel), with one eased read (eased_slopes).
float3 bent_normal(Hit s, bool edge) {
    if (s.textures.y == k_no_texture) {
        return s.n;
    }
    float2 xy;
    if ((s.flags & k_material_skin) != 0u) {
        Texture2D<float4> map = read_texture_nonuniform(s.textures.y);
        uint w;
        uint h;
        map.GetDimensions(w, h);
        const float2 size = float2(max(w, 1u), max(h, 1u));
        const float texels = texels_per_pixel(s.uv_dx, s.uv_dy, size);
        xy = edge ? eased_slopes(map, s.uv, s.uv_dx, s.uv_dy, size, texels) : sharp_slopes(map, s.uv, s.uv_dx, s.uv_dy, size, texels);
    } else {
        xy = material_sample(s.textures.y, s).rg * 2.0 - 1.0;
    }
    const float z = sqrt(saturate(1.0 - dot(xy, xy)));
    const float3 t = safe_normalize(s.tangent.xyz - s.n * dot(s.n, s.tangent.xyz), float3(1.0, 0.0, 0.0));
    const float3 b = cross(s.n, t) * s.tangent.w;
    return safe_normalize(t * xy.x + b * xy.y + s.n * z, s.n);
}

// The material's other textures (base colour, roughness and metallic,
// occlusion) over its plain values, as glTF combines them.
// `second`: the roughness texture's second channel as it is (metal; or skin's shine; 1 without one).
void apply_textures(Hit s, inout float3 base, inout float rough, inout float metal, inout float occlusion, out float second) {
    second = 1.0;
    if (s.textures.x != k_no_texture) {
        base *= material_sample(s.textures.x, s).rgb; // an sRGB view: linear here
    }
    if (s.textures.z != k_no_texture) {
        const float2 rm = material_sample(s.textures.z, s).rg;
        rough *= rm.x;
        metal *= rm.y;
        second = rm.y;
    }
    if (s.textures.w != k_no_texture) {
        occlusion = material_sample(s.textures.w, s).r;
    }
}

// A road's roughness on a dry day (gpu::MaterialRoad::dry; world::road_dry_shift). Some texture
// sets ship a roughness image of a wet or polished surface (a mean of 0.3 on tarmac): drawn as
// it is, a dry road shines like one after rain. Every texel of the image is shifted by the same
// amount, found from the image's own mean when it is cooked, so its detail stays. `rough` is
// the material's roughness `plain` times the image's. Also on a slab thrown off the road (not
// laid). The weather wets the road after this (weather_surface): rain, puddles and ice still shine.
float road_dry_rough(Extras e, Hit s, float rough, float plain) {
    if (s.material >= e.road_count || s.textures.z == k_no_texture) {
        return rough;
    }
    const float shift = asfloat(read_buffer(e.roads).Load(e.roads_offset + s.material * k_road_bytes + 12u));
    return shift == 0.0 ? rough : saturate(rough + plain * shift);
}

// --- Glow maps and light-through tints (gpu::MaterialGlow) -------------------

// A material's glow map and the colour of the sun through it (render::Material's
// emissive_texture, through_tinted, through_color, through_texture): `glow`, what its emissive is
// times (its map's colour; 1: none; 0 while its map is not here yet); `through` and
// `through_map`, its own light-through colour and map where `tinted` (through_of: read only
// where light comes through, as most of a leaf's pixels face the sun).
struct Glow {
    float3 glow;
    float3 through;
    uint through_map;
    bool tinted;
};
Glow glow_of(Extras e, Hit s) {
    Glow g;
    g.glow = float3(1.0, 1.0, 1.0);
    g.through = float3(1.0, 1.0, 1.0);
    g.through_map = k_no_texture;
    g.tinted = false;
    if (e.glow_on == 0u) {
        return g;
    }
    ByteAddressBuffer table = read_buffer(e.glow);
    const uint at = e.glow_offset + min(s.material, e.glow_count) * 32u;
    const uint4 a = table.Load4(at);
    const uint4 b = table.Load4(at + 16u); // emissive map, through map, dark, -
    if (b.x != k_no_texture) {
        g.glow = material_sample(b.x, s).rgb; // (an sRGB view: linear here)
    } else if (b.z != 0u) {
        g.glow = float3(0.0, 0.0, 0.0);
    }
    if (a.w != 0u) {
        g.tinted = true;
        g.through = asfloat(a.xyz);
        g.through_map = b.y;
    }
    return g;
}

// The tint of the light through a thin surface: its own (glow_of) where it has one, else `base`.
float3 through_of(Glow g, Hit s, float3 base) {
    if (!g.tinted) {
        return base;
    }
    return g.through_map != k_no_texture ? g.through * material_sample(g.through_map, s).rgb : g.through;
}

// Texture streaming's feedback (Renderer::texture_residency): for one
// pixel in 16 a frame (a 4x4 pattern stepping each frame), the texel
// density its textured material needs here, kept as the largest per
// material: ceil(-log2(footprint)) + 1, the footprint the uv step over the
// pixel (anisotropic filtering spreads up to 16 texels along the long
// axis), so a texture 2^(value - 1) texels wide draws a texel to a pixel.
static const float k_max_anisotropy = 16.0;

void texture_feedback(Extras e, Frame f, Hit s, uint2 pixel) {
    // (Skin's detail maps and hair cards' own maps are asked for by it too.)
    if (s.material >= e.feedback_materials ||
        (all(s.textures == k_no_texture) && (s.flags & (k_material_skin | k_material_hair_cards)) == 0u)) {
        return;
    }
    if (((pixel.x & 3u) | ((pixel.y & 3u) << 2u)) != (f.frame_number & 15u)) {
        return;
    }
    const float dx = length(s.uv_dx);
    const float dy = length(s.uv_dy);
    const float footprint = max(min(dx, dy), max(dx, dy) / k_max_anisotropy);
    const float density = clamp(ceil(-log2(max(footprint, 1.0 / 32768.0))), 0.0, 15.0);
    const uint value = uint(density) + 1u;
    RWByteAddressBuffer b = write_buffer(e.texture_feedback);
    if (b.Load(s.material * 4u) < value) { // (a plain read first spares most atomics)
        uint ignored;
        b.InterlockedMax(s.material * 4u, value, ignored);
    }
}

// Specular anti-aliasing (Tokuyoshi and Kaplanyan, "Improved Geometric
// Specular Antialiasing", 2019): where the normal changes quickly across
// the pixel's footprint, the highlight is widened to what the pixel really
// covers, so fine bumps and far-off curves do not sparkle or crawl. The
// change is measured against the neighbouring pixels of the 2x2 quad on the
// same instance, so silhouettes do not count.
static const float k_specular_aa_variance = 0.25; // the pixel filter's variance
static const float k_specular_aa_limit = 0.18;    // the most roughness^4 it may add

float normal_variance(float3 n, uint instance) {
    const float3 nx = QuadReadAcrossX(n);
    const float3 ny = QuadReadAcrossY(n);
    const uint ix = QuadReadAcrossX(instance);
    const uint iy = QuadReadAcrossY(instance);
    float v = 0.0;
    if (ix == instance) {
        v += dot(nx - n, nx - n);
    }
    if (iy == instance) {
        v += dot(ny - n, ny - n);
    }
    return v;
}

float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Skin's highlight: two GGX lobes (gpu::SkinLook), the second `mix` of
// the whole; off, one at the material's roughness. Or hair cards'
// (`hair`: hair_light does the lights' part in place of GGX and Lambert).
struct Lobes {
    bool on;
    float2 scale; // times the roughness
    float mix;
    float f0;  // what it mirrors seen face on (a metal's own colour instead)
    float f90; // and along it
    bool hair;
    float3 strand;  // hair: along the strands, leant for the first highlight (unit)
    float3 strand2; // and for the second
    float2 card;    // hair: shine, second_shine
    float backlight;
    bool along_u;   // hair: its strands run along u, not v
    bool film;      // clear water over the surface (an eye's tear line): what shines is the water's,
    float3 under;   // by its normal; the plain light is the surface's under it, by its own (unit)
};
// Skin mirrors 0.028 of the light met face on (its index of refraction, 1.4; plastic's 1.5 gives
// 0.04). And dry skin, rough and covered in fine hair, does not turn into a mirror along its
// edges as a polished ball does: with a light behind her, her cheek's rim in Character Creator 5
// shines about half as bright as Schlick's rise to 1 made ours. That even glaze is much of what
// makes skin look like wax. Wet or oiled skin keeps it: its film is smooth.
static const float k_skin_f0 = 0.028;
static const float k_skin_f90 = 0.5;
static const float k_skin_wet_rough = 0.12;
static const float k_skin_dry_rough = 0.3;
Lobes one_lobe() {
    Lobes k;
    k.on = false;
    k.scale = float2(1.0, 1.0);
    k.mix = 0.0;
    k.f0 = 0.04;
    k.f90 = 1.0;
    k.along_u = false;
    k.hair = false;
    k.strand = float3(1.0, 0.0, 0.0);
    k.strand2 = k.strand;
    k.card = float2(0.0, 0.0);
    k.backlight = 0.0;
    k.film = false;
    k.under = float3(0.0, 1.0, 0.0);
    return k;
}

// GGX's alpha at a roughness, widened by the normal's change across the
// pixel (specular AA).
float lobe_alpha(float rough, float variance) {
    const float roughness = clamp(rough, 0.045, 1.0);
    float alpha = roughness * roughness;
    if (push.specular_aa != 0) {
        const float kernel = min(2.0 * k_specular_aa_variance * variance, k_specular_aa_limit);
        alpha = sqrt(saturate(alpha * alpha + kernel));
    }
    return alpha;
}

// D times V of the highlight (one lobe, or skin's two); `widen`: added
// to each lobe's alpha (a lamp's size).
float highlight(Lobes k, float alpha, float rough, float variance, float widen, float n_dot_h, float n_dot_v,
                float n_dot_l) {
    if (!k.on) {
        const float a = saturate(alpha + widen);
        return d_ggx(n_dot_h, a) * v_smith(n_dot_v, n_dot_l, a);
    }
    const float a0 = saturate(lobe_alpha(rough * k.scale.x, variance) + widen);
    const float a1 = saturate(lobe_alpha(rough * k.scale.y, variance) + widen);
    return lerp(d_ggx(n_dot_h, a0) * v_smith(n_dot_v, n_dot_l, a0), d_ggx(n_dot_h, a1) * v_smith(n_dot_v, n_dot_l, a1),
                k.mix);
}

// One of hair's highlights (Kajiya and Kay's, as Scheuermann shifts it):
// light off a strand is a cone round it, so the highlight runs across the
// strands where the half vector stands square to them. `t`: the strand,
// leant along the normal (hair_cards), which moves the band along the
// hair; `alpha` its width (GGX's alpha: a Blinn-Phong lobe as wide, which
// keeps its energy as it widens; never under a roughness of a quarter, so
// a flat card does not flash whole as it turns).
float strand_highlight(float3 t, float3 h, float alpha) {
    const float t_dot_h = dot(t, h);
    const float a = clamp(alpha, 0.0625, 1.0);
    const float exponent = 2.0 / (a * a) - 2.0;
    // (Never 0: 0 to the power 0, a lobe at its widest, is no number.)
    const float sin_th = sqrt(clamp(1.0 - t_dot_h * t_dot_h, 1e-6, 1.0));
    // (Over the sphere sin^e sums to about 2 pi sqrt(2 pi / (e + 1.5)).)
    return pow(sin_th, exponent) * sqrt(exponent + 1.5) * (1.0 / 15.75) * smoothstep(-1.0, 0.0, t_dot_h);
}

// Hair on cards under one light from `l` (unit): what it sends to the
// eye for the light's colour, the cosine in it. The diffuse light wraps
// half way round (hair is strands, not a sheet), the light from behind
// glows through in the hair's colour (most looking toward the light: a
// rim: asked for only where a shadow says what is in the way), and two
// highlights run across the strands, a white one and one in the hair's
// colour twice as wide. `diffuse`: its diffuse part. The
// caller shadows it on the side the light is on.
float3 hair_light(Lobes k, float3 base, float alpha, float3 n, float3 v, float3 l, out float3 diffuse) {
    const float n_dot_l = dot(n, l);
    const float wrap = saturate((n_dot_l + 0.5) / 2.25); // (keeps its energy: Lambert's over 1.5 squared)
    const float toward = saturate(-dot(v, l));
    const float rim = lerp(0.3, 1.0, toward * toward * toward);
    const float back = k.backlight * saturate(-n_dot_l) * rim;
    diffuse = base * ((wrap + back) / k_pi);
    if (wrap <= 0.0) {
        return diffuse;
    }
    const float3 h = safe_normalize(v + l, n);
    const float first = strand_highlight(k.strand, h, alpha) * k.card.x;
    const float second = strand_highlight(k.strand2, h, min(alpha * 2.0, 1.0)) * k.card.y;
    const float fresnel = f_schlick(float3(0.04, 0.04, 0.04), saturate(dot(v, h))).x;
    // (The second passed through the strand and back: its colour, a quarter.)
    return diffuse + (float3(fresnel, fresnel, fresnel) * first + base * (0.25 * second)) * saturate(n_dot_l + 0.5);
}

// The normal a hair card's shadow lookup is pushed along: toward the side
// the light is on, less as the light grazes the card (through nothing
// when it lies in it), so no line shows where the side changes.
float3 hair_shadow_side(float3 surface_n, float3 l) {
    return surface_n * clamp(dot(surface_n, l) * 8.0, -1.0, 1.0);
}

// What shade() left of the surface's diffuse colour for ambient light (its
// last call's), and that of a pixel's own surface: shade_pixel writes it
// for near_light.slang, which adds the near light times it.
static float3 g_near_weight = float3(0.0, 0.0, 0.0);
static float3 g_near_own = float3(0.0, 0.0, 0.0);

// Lights a surface: one sun (GGX specular, Lambert diffuse) plus the
// ambient light, before exposure and tone mapping. `variance`: the
// normal's change across the pixel (specular AA); `sun`: how much of the
// sun reaches it (shadows); `bounce`: global illumination's light there
// (rgb) and how far to trust it (a; 0: the flat sky and ground colours);
// `cone`: the light a voxel cone along the mirror direction met (rgb) and
// how much it met (a: the rest is the hemisphere), weighted `cone_weight`
// against the hemisphere alone. Out: what the ambient
// reflection is multiplied by (`spec_weight`) and the reflected light it
// used (`spec_light`), for the screen's reflections to replace;
// `diffuse_part`: how much of what it returns is diffuse light (skin
// spreads it); `lobes`: the highlight's.
float3 shade(Extras e, Frame f, float3 world, float3 n, float3 base, float rough, float metal, float3 emissive, float variance,
             float sun, float4 bounce, float4 cone, float cone_weight, float occlusion, float3 bend, float3 bounced,
             Lobes lobes, out float3 spec_weight, out float3 spec_light, out float3 diffuse_part) {
    const float3 v = safe_normalize(eye_of(f) - world, n);
    const float3 l = f.sun_direction.xyz;
    const float3 h = safe_normalize(v + l, n);
    // Clamped so a mirror-smooth surface keeps a visible, stable highlight.
    const float alpha = lobe_alpha(rough, variance);
    const float metallic = saturate(metal);
    const float3 f0 = lerp(float3(lobes.f0, lobes.f0, lobes.f0), base, metallic);
    const float f90 = lerp(lobes.f90, 1.0, metallic);
    const float3 diffuse_color = base * (1.0 - metallic);

    const float n_dot_l = saturate(dot(n, l));
    const float n_dot_v = max(dot(n, v), 1e-4);
    const float n_dot_h = saturate(dot(n, h));
    const float v_dot_h = saturate(dot(v, h));

    // The split sum: what one bounce keeps (fss_ess) and what bounces
    // between microfacets would add back (fms_ems; Fdez-Aguera 2019), so
    // rough metals do not darken.
    const float2 ab = dfg_lookup(e, n_dot_v, sqrt(alpha));
    const float3 fss_ess = f0 * ab.x + f90 * ab.y;
    const float ess = ab.x + ab.y;
    const float ems = 1.0 - ess;
    const float3 f_avg = f0 + (f90 - f0) / 21.0;
    const float3 fms_ems = fss_ess * f_avg * ems / (1.0 - ems * f_avg);

    float3 color;
    if (lobes.hair) {
        // (`sun`: of the side the sun is on, shade_surface.)
        float3 hair_diffuse;
        color = hair_light(lobes, diffuse_color, alpha, n, v, l, hair_diffuse) * f.sun_light.rgb * sun;
        diffuse_part = hair_diffuse * f.sun_light.rgb * sun;
    } else {
        const float3 fresnel = f_schlick(f0, v_dot_h, f90);
        // The sun's highlight, compensated the same way (Filament).
        const float3 energy = 1.0 + f0 * (1.0 / max(ess, 0.05) - 1.0);
        const float3 specular =
            highlight(lobes, alpha, rough, variance, 0.0, n_dot_h, n_dot_v, n_dot_l) * fresnel * energy;
        const float3 diffuse = (1.0 - (lobes.film ? f0 : fresnel)) * diffuse_color / k_pi;
        diffuse_part = diffuse * f.sun_light.rgb * ((lobes.film ? saturate(dot(lobes.under, l)) : n_dot_l) * sun);
        color = specular * f.sun_light.rgb * (n_dot_l * sun) + diffuse_part;
    }

    // Ambient: the sky's light from all round (or the hemisphere of sky
    // above, ground below), for diffuse along the normal and for specular
    // along the reflection.
    const float3 r = reflect(-v, n);
    float3 ambient_diffuse;
    float3 ambient_specular;
    // (Diffuse from the open direction: the normal bent as the ambient
    // occlusion found the surroundings open.)
    ambient_light2(f, safe_normalize((lobes.film ? lobes.under : n) + bend, n), r, ambient_diffuse, ambient_specular);
    // (Night vision: the sky's own ambient, before the bounce and the
    // voxel cone; what they add past it is lamplight bounced or mirrored.)
    const float3 sky_diffuse = ambient_diffuse;
    const float3 sky_specular = ambient_specular;
    const float3 sun_part = color;
    const float3 sun_diffuse_part = diffuse_part;
    float sky_open = 1.0;
    if (bounce.w > 0.0) {
        // The bounce light takes the flat colours' place; reflections of
        // the sky dim as much as the sky is hidden from here (until they
        // trace rays of their own).
        const float3 gi = lerp(ambient_diffuse, bounce.rgb, bounce.w);
        const float open_sky = saturate(luminance(gi) / max(luminance(ambient_diffuse), 1e-4));
        ambient_specular *= open_sky;
        sky_open = open_sky; // (the bounce light's share is in it already)
        ambient_diffuse = gi;
    }
    // Lightning's flash: from above, as much as the sky is open from here (not in the
    // bounce light, which would keep it; so added after it).
    if (f.ground_light.w > 0.0) {
        ambient_diffuse += flash_light(f, lobes.film ? lobes.under : n) * sky_open;
        ambient_specular += flash_light(f, r) * sky_open;
    }
    // The material's occlusion: small creases the voxels are too coarse to
    // see dim the ambient light, and the reflections by how much of the
    // reflection's cone the occlusion's cone hides (Lagarde 2014).
    // (`bounced`: what characters' bodies near it give back of the light
    // they shut out, occluders.slang, a share of the open light.)
    ambient_diffuse = ambient_diffuse * occlusion + ambient_diffuse * bounced;
    const float spec_occlusion =
        saturate(pow(n_dot_v + occlusion, exp2(-16.0 * alpha - 1.0)) - 1.0 + occlusion); // (alpha: roughness squared)
    // The voxel cone: what it met, and the dimmed hemisphere past it.
    ambient_specular = lerp(ambient_specular, cone.rgb + (1.0 - cone.a) * ambient_specular, cone_weight);
    spec_weight = fss_ess * spec_occlusion; // the screen's reflections too
    spec_light = ambient_specular;
    // Diffuse takes what the specular bounces leave; the light bounced
    // between microfacets comes from all round, like diffuse light.
    const float3 diffuse_weight = diffuse_color * (lobes.film ? 1.0 - f0 : saturate(1.0 - fss_ess - fms_ems));
    color += (diffuse_weight + fms_ems) * ambient_diffuse + spec_weight * ambient_specular;
    diffuse_part += diffuse_weight * ambient_diffuse;
    g_near_weight = diffuse_weight + fms_ems; // (what near_light.slang's light is multiplied by)
    // (By night the moon's and the sky's light seen as the rods see it; the
    // lamps' light, added after, keeps its colour, and so does what of it
    // the bounce carries or the voxel cone mirrors: the ambient is greyed
    // by how much of it the sky alone would give.)
    const float3 ambient_part = color - sun_part;
    const float3 sky_part = (diffuse_weight + fms_ems) * sky_diffuse * (occlusion + bounced) + spec_weight * sky_specular;
    const float night_share = saturate(2.0 * luminance(sky_part) / max(luminance(ambient_part), 1e-6));
    color = night_seen(f, sun_part) + night_seen(f, ambient_part, night_share);
    diffuse_part = night_seen(f, sun_diffuse_part) + night_seen(f, diffuse_part - sun_diffuse_part, night_share);
    return color + emissive;
}

// The lamps' light on a surface (lights.slang): the lights listed in the
// pixel's cluster, each lit like the sun (GGX specular, Lambert diffuse,
// the same energy compensation), with highlights widened by the source's
// size (Karis 2013; the widened lobe keeps its energy), shadowed by their
// tiles where they have them. `skin_through`: skin's light through thin
// parts (x how much, y mm of the profile per metre, z the least metres it
// is taken to be: grown skin's, through_skin; x 0: none), from
// shadowed lights only (the others' tiles do not say how thick it is).
// `shadow_world`: where its shadows and thickness are looked up (skin relief's flat point;
// else `world`; skin's lifted by terminator_point).
float3 local_lighting(Extras e, Frame f, float2 position, float3 world, float3 shadow_world, float3 n, float3 surface_n,
                      float3 base, float rough, float metal, float variance, Lobes lobes, float4 skin_through,
                      out float3 diffuse_part) {
    float3 sum = float3(0.0, 0.0, 0.0);
    diffuse_part = sum;
    if (e.local.count == 0u) {
        return sum;
    }
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const float depth = depth_ahead(f, world); // (of the view's own eye)
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, depth);
    if (listed.y == 0u) {
        return sum;
    }
    const float3 v = safe_normalize(eye_of(f) - world, n);
    const float alpha = lobe_alpha(rough, variance);
    const float metallic = saturate(metal);
    const float3 f0 = lerp(float3(lobes.f0, lobes.f0, lobes.f0), base, metallic);
    const float f90 = lerp(lobes.f90, 1.0, metallic);
    const float3 diffuse_color = base * (1.0 - metallic);
    const float n_dot_v = max(dot(n, v), 1e-4);
    const float pixel_size = depth * 2.0 / max(f.p11 * f.height, 1e-6) * shown_pixels(f);
    const float2 ab = dfg_lookup(e, n_dot_v, sqrt(alpha));
    const float3 energy = 1.0 + f0 * (1.0 / max(ab.x + ab.y, 0.05) - 1.0);
    // Rects' lobe (lights.slang's LTC): the pixel's, made at its first rect.
    bool ltc_ready = false;
    float3x3 ltc_diffuse = float3x3(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0);
    float3x3 ltc_specular = ltc_diffuse;
    float3 ltc_colour = float3(0.0, 0.0, 0.0);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight light = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_light = light.position - world;
        const float d2 = dot(to_light, to_light);
        if (d2 >= light.range * light.range || d2 < 1e-8 || !light_boxed_in(light, to_light)) {
            continue;
        }
        const bool rect = light_is_rect(light);
        if (rect && dot(light.direction, world - light.position) <= 0.0) {
            continue; // behind the panel (or in its plane)
        }
        const float inv_d = rsqrt(d2);
        const float3 l = to_light * inv_d;
        const float n_dot_l = saturate(dot(n, l));
        const float plain_dot_l = lobes.film ? saturate(dot(lobes.under, l)) : n_dot_l; // the plain light's
        const bool through =
            skin_through.x > 0.0 && dot(n, l) < 0.3 && light.shadow != 0u && e.local.atlas_on != 0u;
        if (max(n_dot_l, plain_dot_l) <= 0.0 && !through && !lobes.hair && !rect) {
            continue; // (a rect's corners may rise over the horizon where its middle does not)
        }
        float falloff = light_falloff(light, to_light, l);
        if (falloff <= 0.0) {
            continue;
        }
        if (lobes.hair) {
            // Hair cards: lit from either side, shadowed on the light's
            // (not asked where none of it would show; their shadow's edges plain: thin
            // cards, and a place of its own here for the longer filter does not fit).
            // From behind only by lamps that cast shadows: of the others
            // nothing says a head is in the way.
            const bool shadowed = light.shadow != 0u && e.local.atlas_on != 0u;
            if (dot(n, l) <= (shadowed && lobes.backlight > 0.0 ? -2.0 : shadowed ? -0.5 : 0.0)) {
                continue;
            }
            if (shadowed) {
                falloff *= light_shadow(e.local, b, light, shadow_world, hair_shadow_side(surface_n, l));
                if (falloff <= 0.0) {
                    continue;
                }
            }
            float3 hair_diffuse;
            const float widened = saturate(alpha + light.source_radius * inv_d * 0.5);
            sum += hair_light(lobes, diffuse_color, widened, n, v, l, hair_diffuse) * light.color * falloff;
            diffuse_part += hair_diffuse * light.color * falloff;
            continue;
        }
        if (through) {
            const float thickness = light_thickness(e.local, b, light, shadow_world, surface_n);
            const float3 t = through_skin(diffuse_color, n, l, light.color, thickness, skin_through) *
                             (falloff * skin_through.x);
            sum += t;
            diffuse_part += t;
        }
        // Its shadow, a panel's (from its middle: a point light's tiles) or a lamp's: asked for in one
        // place, for each holds its own copy of a long piece of code ("Shader sizes" in
        // docs/architecture.md).
        float seen = 1.0;
        if (light.shadow != 0u && e.local.atlas_on != 0u && (rect || max(n_dot_l, plain_dot_l) > 0.0)) {
            seen = light_shadow(e.local, b, light, shadow_world, surface_n, pixel_size);
        }
        if (rect) {
            // The whole panel (lights.slang's LTC): its highlight is its
            // shape, its light the broad face's. Its shadow is from its
            // middle (a point light's tiles), the window by its middle too.
            const float reach = light_window(light, d2) * seen;
            if (reach <= 0.0 || e.dfg_size < 2u) {
                continue;
            }
            if (!ltc_ready) {
                ltc_ready = true;
                const LtcFit fit = ltc_lookup(read_buffer(e.dfg), e.dfg_size * e.dfg_size * 8u, sqrt(alpha), n_dot_v);
                ltc_diffuse = ltc_frame(n, v);
                ltc_specular = ltc_to_lobe(ltc_diffuse, fit.m);
                if (lobes.film) ltc_diffuse = ltc_frame(lobes.under, v);
                ltc_colour = (f0 * fit.fresnel.x + (f90 - f0) * fit.fresnel.y) * energy;
            }
            const float spread = ltc_rect(light, world, ltc_diffuse);
            const float shine = ltc_rect(light, world, ltc_specular);
            // The face's brightness: the light's intensity (straight out) over its area.
            const float3 face = light.color * (reach / max(4.0 * light.half_width * light.half_height, 1e-8));
            const float3 diffuse = (1.0 - (lobes.film ? f0 : f_schlick(f0, n_dot_v, f90))) * diffuse_color * spread;
            const float3 specular = ltc_colour * shine;
            sum += (diffuse + specular) * face;
            diffuse_part += diffuse * face;
            continue;
        }
        if (max(n_dot_l, plain_dot_l) <= 0.0) {
            continue;
        }
        falloff *= seen;
        if (falloff <= 0.0) {
            continue;
        }
        const float3 h = safe_normalize(v + l, n);
        const float n_dot_h = saturate(dot(n, h));
        const float v_dot_h = saturate(dot(v, h));
        const float widen = light.source_radius * inv_d * 0.5;
        const float3 fresnel = f_schlick(f0, v_dot_h, f90);
        const float3 specular =
            highlight(lobes, alpha, rough, variance, widen, n_dot_h, n_dot_v, n_dot_l) * fresnel * energy;
        const float3 diffuse =
            (1.0 - (lobes.film ? f0 : fresnel)) * diffuse_color / k_pi * light.color * (falloff * plain_dot_l);
        sum += specular * light.color * (falloff * n_dot_l) + diffuse;
        diffuse_part += diffuse;
    }
    return sum;
}

// How much of the micro shadows from the ground layers' occlusion the sun takes (0: none).
static const float k_micro_shadow = 0.7;

// Ambient occlusion (ao.slang) at this pixel: its half-size texels round
// it, bilinear, each weighted by how near its depth is to this pixel's
// (so occlusion does not bleed over edges). `bend`: the bent normal less
// the surface's (world space), for shade() to add to the shading normal.
float3 ao_octahedral(float2 q) {
    float3 v = float3(q, 1.0 - abs(q.x) - abs(q.y));
    if (v.z < 0.0) {
        v.xy = (1.0 - abs(v.yx)) * float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    }
    return safe_normalize(v, float3(0.0, 0.0, 1.0));
}

void ambient_occlusion(Extras e, Frame f, uint2 pixel, float3 world, float3 surface_n, out float ao,
                       out float3 bend) {
    ao = 1.0;
    bend = float3(0.0, 0.0, 0.0);
    Texture2D<float4> t = read_texture(e.ao);
    uint w;
    uint h;
    t.GetDimensions(w, h);
    if (w == 0u || h == 0u) return;
    const float z = -dot(f.view_rows[2].xyz, world); // this pixel's view depth
    // How much depth changes over a full-size pixel on this surface (its
    // slope as seen), so grazing ground still matches its texels.
    const float3 v = safe_normalize(eye_of(f) - world, surface_n);
    const float n_dot_v = max(abs(dot(surface_n, v)), 0.05);
    const float pixel_size = z * 2.0 / max(f.p11 * f.height, 1e-6);
    const float step_depth = pixel_size * sqrt(max(1.0 - n_dot_v * n_dot_v, 0.0)) / n_dot_v;
    // Half-size texel i stands for full-size pixel 2i.
    const float2 at = float2(pixel) * 0.5;
    const int2 base = int2(floor(at));
    const float2 frac_at = at - float2(base);
    const float tolerance = 0.02 * z + 0.05 + 3.0 * step_depth; // texels up to 1.5 half-size texels off
    float total = 0.0;
    float sum = 0.0;
    float3 bent = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int i = 0; i < 4; ++i) {
        const int2 o = int2(i & 1, i >> 1);
        const int2 q = clamp(base + o, int2(0, 0), int2(int(w) - 1, int(h) - 1));
        const float4 s = t.Load(int3(q, 0));
        if (s.y <= 0.0) continue;
        const float bilinear = (o.x == 1 ? frac_at.x : 1.0 - frac_at.x) * (o.y == 1 ? frac_at.y : 1.0 - frac_at.y);
        const float weight = (bilinear + 1e-3) * saturate(1.0 - abs(s.y - z) / tolerance);
        total += weight;
        sum += s.x * weight;
        bent += ao_octahedral(s.zw) * weight;
    }
    if (total <= 1e-4) return; // nothing alike near: left open
    ao = saturate(sum / total);
    // The bent normal, view space to world (the rows are orthonormal).
    const float3 bv = safe_normalize(bent, float3(0.0, 0.0, 1.0));
    const float3 bw = f.view_rows[0].xyz * bv.x + f.view_rows[1].xyz * bv.y + f.view_rows[2].xyz * bv.z;
    // How far the open direction leans from the surface, as much as the
    // place is occluded (open ground: none; the bent normal of a two-slice
    // estimate leans towards the view even there).
    const float3 lean = bw - surface_n * dot(bw, surface_n);
    bend = lean * (1.0 - ao);
}

// Voxels have a colour and a normal only; the rest is a rough dielectric.
static const float k_far_roughness = 0.8;
static const float k_among_trees = 0.5; // the sky's light left among trees (a far wood met through its side)
static const float k_wall_sky = 0.8; // the sky's light on a crown standing out of a far wood's side
static const float k_crown_relief = 0.6; // of a far wood's crowns' slopes kept where a pixel reaches over several crowns along the ground
static const float k_wood_sheen = 0.5; // of the sky and sun mirrored off a far wood's voxels, kept
static const float k_crown_mean = 0.5; // a far wood's crowns' height on the whole (of the tallest's top)
static const float k_crown_foot = 0.75; // a far wood's colour at its crowns' foot (shaded leaves), of its top's
// A thin far wood's crowns (voxel_march.slang's cut_keep under 1) stand apart, their sides seen as a
// drawn tree's are, most of each in its own shade or its neighbours': with a thick wood's shading
// they were all lit tops, 1.6 times as light on the whole as the trees drawn beside them and
// paler (the owner's PC, 2026-12-18: green 0.20 against 0.13, the darkest tenth 0.12 against 0.045).
static const float k_thin_foot = 0.5;   // its colour at a crown's foot, of its top's
static const float k_thin_shade = 0.3;  // the sun left at a crown's foot (to all of it from k_thin_lit up it)
static const float k_thin_lit = 0.7;
static const float k_thin_sheen = 0.25; // of the mirrored sky and sun, kept (k_wood_sheen's for it)
// The lighting view's surfaces: plain white-grey, the light alone.
static const float3 k_lighting_albedo = float3(0.75, 0.75, 0.75);
static const uint k_view_lighting = 5;
static const uint k_view_diffuse = 7;  // the lit view's diffuse light alone (DebugView::diffuse_light)
static const uint k_view_specular = 8; // its mirrored light alone (highlights, the sky's and the voxels' reflections)
static const uint k_view_bounce = 9;   // the bounce light that reached each surface, on plain white, none where it is not trusted
static const uint k_view_shadow_search = 10; // how the sun's soft edge was found (DebugView::shadow_search)
static const uint k_view_shadow_filter = 11; // how it was filtered (DebugView::shadow_filter)
static const uint k_view_far_woods = 6; // (lit, the far field tinted by what it met: DebugView::far_woods)

// --- Reflections -----------------------------------------------------------

// Rougher than this, the voxel cone's reflection fades out (the hemisphere
// colours, dimmed by global illumination, stay); the screen's, sharp as a
// mirror, fade out sooner.
static const float k_voxel_reflection_rough = 0.6;
static const float k_screen_reflection_rough = 0.4; // mirror sharp only: none past it
// Blurred by roughness (reflect_on bit 2): whole to 0.3, none from 0.4. (One ray stands for
// the whole cone, so past that, where the cone is tens of pixels wide, a ray that meets
// something and its neighbour that does not gave a wet road a blocky, speckled copy of the
// tree line and a pale band between the house fronts: the voxel cone has it from there.)
static const float k_glossy_reflection_rough = 0.4;
static const float k_glossy_reflection_fade = 0.1;
static const float k_reflection_fade = 0.15;
// A mirror's view (planar reflections, src/mirror.h) shows on the frame's
// reflector where the surface is smooth enough to show a sharp image: all of
// it up to k_planar_rough less k_planar_fade, none from k_planar_rough (the
// voxel cone and the screen's reflections do for rougher ones); on surfaces
// within k_planar_reach metres of its plane (none from twice that) that face
// as it does.
static const float k_planar_rough = 0.2;
static const float k_planar_fade = 0.1;
static const float k_planar_reach = 0.02;

// The gloss target's y (reflect.slang unpacks it): the normal in 13 bits a
// side (a 70th of a degree) and the roughness in 6, in 64ths.
uint pack_gloss_normal(float3 n, float rough) {
    float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0) {
        p = (1.0 - abs(p.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    }
    const uint2 q = uint2(round(saturate(p * 0.5 + 0.5) * 8191.0));
    return q.x | (q.y << 13) | (uint(round(saturate(rough) * 63.0)) << 26);
}

// What a pixel's shading gives (each entry point writes what it has
// targets for).
struct Shaded {
    float4 radiance;  // before exposure; a: 1 to tone map, 0 as it is (background, debug views)
    uint2 gloss;      // x: the screen reflection's weight (10:10:10; 0: none), y: the normal and roughness (pack_gloss_normal)
    float4 reflected; // rgb: the reflected light shading used, which the screen's replaces
    float4 subsurface; // skin: rgb its light to spread (left out of radiance) over skin_color, a its scatter in metres (0: none)
    float3 skin_color; // the share of the skin's colour its spread light is multiplied by after (k_skin_color_least up)
};

// How much of the skin's colour is laid over its light before it spreads, and how much after: the
// square root each time (d'Eon and Luebke, GPU Gems 3, chapter 14). All of it before blurs the
// colour with the light, and freckles, pores and lip lines melt into wax; none before loses the
// colour that bleeds from one patch into the next. What is kept is the byte the target holds, so
// that skin of one colour comes back exactly as it was. (Never under this: a black speck would
// divide by nothing.)
static const float k_skin_color_least = 0.06;
float3 skin_color_after(float3 base) {
    return round(clamp(sqrt(saturate(base)), k_skin_color_least, 1.0) * 255.0) / 255.0;
}

Shaded plain_output(float3 color) {
    Shaded o;
    o.radiance = float4(color, 0.0);
    o.gloss = uint2(0u, 0u);
    o.reflected = float4(0.0, 0.0, 0.0, 0.0);
    o.subsurface = float4(0.0, 0.0, 0.0, 0.0);
    o.skin_color = float3(1.0, 1.0, 1.0);
    return o;
}

Shaded lit_unclamped(float3 color) {
    Shaded o = plain_output(color);
    o.radiance.a = 1.0;
    return o;
}
Shaded lit_output(float3 color) { return lit_unclamped(min(color, float3(60000.0, 60000.0, 60000.0))); }

static const uint k_skin_look_bytes = 80; // gpu::SkinLook
static const float k_skin_reach_mm = 8.1664; // src/subsurface.h's skin_profile_reach_mm: the look's scatter

// Skin's look for a material's flags (the CPU keeps the index in range of
// its looks; 0: not skin), its byte offset in Extras::skin_looks.
uint skin_look_at(Extras e, uint flags) {
    const uint look = (flags >> k_material_look_shift) & 255u;
    if ((flags & k_material_skin) == 0u || look < 1u || look > e.skin_look_count) {
        return 0xFFFFFFFFu;
    }
    return e.skin_looks_offset + (look - 1u) * k_skin_look_bytes;
}

// A glow over skin (gpu::SkinGlow, render::SkinGlow): where its look names one
// (0xFFFFFFFF: none), and the light it gives off at a pixel.
static const uint k_skin_glow_look = 40; // gpu::SkinLook::glow
static const uint k_skin_gloss_look = 44; // gpu::SkinLook::gloss
static const uint k_skin_through_look = 60; // gpu::SkinLook::transmission_map
static const uint k_skin_masks_look = 64; // gpu::SkinLook::masks

// A skin look's masks (gpu::SkinLook::masks; its place in the looks at `at`): x, the share of
// its detail normals drawn here; y, what its spread's strength is times here (the map's mid
// grey: 1). (1, 1) without the texture.
float2 skin_masks(ByteAddressBuffer looks, uint at, Hit s) {
    const uint masks = looks.Load(at + k_skin_masks_look);
    if (masks == k_no_texture) {
        return float2(1.0, 1.0);
    }
    const float2 m = material_sample(masks, s).rg;
    const float shown = m.x * m.x; // (kept as its fourth root, a roughness texture's way)
    return float2(shown * shown, min(m.y * 2.0, 2.0));
}
float glow_hash(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}
float glow_noise(float2 p) {
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(glow_hash(i), glow_hash(i + float2(1.0, 0.0)), u.x),
                lerp(glow_hash(i + float2(0.0, 1.0)), glow_hash(i + float2(1.0, 1.0)), u.x), u.y);
}
// (pcg3d, Jarzynski and Olano 2020: one integer hash a lattice corner.)
float glow_hash3(float3 p) {
    uint3 v = uint3(int3(p)) * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    return float(v.x >> 8u) * (1.0 / 16777216.0);
}
float glow_noise3(float3 p) {
    const float3 i = floor(p);
    const float3 f = frac(p);
    const float3 u = f * f * (3.0 - 2.0 * f);
    const float a = lerp(lerp(glow_hash3(i), glow_hash3(i + float3(1, 0, 0)), u.x),
                         lerp(glow_hash3(i + float3(0, 1, 0)), glow_hash3(i + float3(1, 1, 0)), u.x), u.y);
    const float b = lerp(lerp(glow_hash3(i + float3(0, 0, 1)), glow_hash3(i + float3(1, 0, 1)), u.x),
                         lerp(glow_hash3(i + float3(0, 1, 1)), glow_hash3(i + float3(1, 1, 1)), u.x), u.y);
    return lerp(a, b, u.z);
}
// Thin winding lines over her body (a noise's middle contour, its field bent by another
// noise), drifting with `flow`; `at`: the point from her feet in heights of her, so the
// lines run on across her skin's parts (by their uvs they broke at each part's seam: a
// hard edge round her hips); `footprint`: the pixel's size in her heights. Lines thinner
// than a pixel would sparkle, so far off they fade into their average.
float glow_lines(float3 at, float scale, float flow, float footprint) {
    float3 p = at * scale;
    p += float3(glow_noise3(p * 0.5 + flow * 0.15), glow_noise3(p * 0.5 + float3(17.3, 5.1, 2.9) - flow * 0.15),
                glow_noise3(p * 0.5 + float3(4.2, 9.7, 13.5) + flow * 0.1)) * 1.5;
    const float v = glow_noise3(p + float3(flow * 0.3, 0.0, 0.0));
    // (The bent field changes about three times as fast as the uvs: a pixel spans that much of it.)
    const float pixel = footprint * scale * 3.0;
    const float width = 0.035 + pixel * 0.5;
    const float line = 1.0 - smoothstep(0.0, width, abs(v - 0.5));
    // Further, faded into what it averages to (a line's share of the field) before it is under a pixel.
    return lerp(line, min(width * 1.2, 1.0), saturate((pixel - 0.1) * 4.0));
}
float3 skin_glow(Extras e, uint look_at, Hit s, float3 world, float3 n, float3 to_eye, float pixel_size) {
    ByteAddressBuffer b = read_buffer(e.skin_looks);
    const uint w = b.Load(look_at + k_skin_glow_look);
    if (w == 0xFFFFFFFFu) {
        return float3(0.0, 0.0, 0.0);
    }
    const uint at = e.skin_looks_offset + w;
    const float4 color = asfloat(b.Load4(at));
    const float4 shares = asfloat(b.Load4(at + 16)); // even, rim, lines, line scale
    const float4 band = asfloat(b.Load4(at + 32));   // flow, band, band at, band width
    const float4 feet = asfloat(b.Load4(at + 48));   // xyz, height
    const float4 core = asfloat(b.Load4(at + 64));   // xyz, radius
    const float core_strength = asfloat(b.Load(at + 80));
    const float facing = saturate(abs(dot(n, to_eye)));
    const float rim = (1.0 - facing) * (1.0 - facing) * (1.0 - facing);
    pixel_size /= max(facing, 0.25); // (a slanting surface's pixel spans more of her: the rim's lines fade sooner)
    float glow = shares.x + shares.y * rim;
    if (shares.z > 0.0) {
        const float height = max(feet.w, 1e-3);
        glow += shares.z * glow_lines((world - feet.xyz) / height, shares.w, band.x, pixel_size / height);
    }
    if (band.y > 0.0) {
        const float h = (world.y - feet.y) / max(feet.w, 1e-3);
        const float d = (h - band.z) / max(band.w, 1e-3);
        glow += band.y * exp(-d * d);
    }
    if (core.w > 0.0) {
        const float3 to_core = world - core.xyz;
        glow += core_strength * exp(-dot(to_core, to_core) / (core.w * core.w));
    }
    return color.rgb * glow;
}

// Skin's detail normals (gpu::SkinLook::detail_normal) over the shading
// normal `n`: the map's bumps, at the look's tiling of the uvs and its
// detail_strength deep, in the tangent frame turned to `n` (so they ride
// on the material's own normal map's).
//
// Seen so close that the map's texels are wider than a pixel (a giant's
// skin: she grows, her pores with her, and the camera comes near), finer
// copies of the map fade in below it, each k_detail_layer_step times
// finer, turned and shifted so they do not line up, and shallower: a copy
// comes in from nothing, as the one above's texels pass a pixel, to whole,
// as its own reach a pixel. So there are always bumps about a pixel wide,
// whatever her size and however near the camera, and none finer (nothing
// to sparkle). The copies add the map's bumps less its mean slope (its
// smallest level's), so a map that leans as a whole is not leant again. At a person's size and usual distances the map's texels are
// far under a pixel and no copy is read: one read, as before.
//
// Cost up close (the map's texels under a pixel): the map's smooth read
// (sample_smooth: four bilinear reads of its largest level), its mean (one
// read of its 1x1 level, always in cache) and one read a copy, eight in
// all, none waiting on another: the copies' places, levels and
// weights are worked out first and every copy and the mean is read
// whatever its weight (0: one not in, its read at the mean's level, in
// cache), so the reads go out together, one wait on memory, not one a copy,
// with no branch for the compiler to hoist them out of. A copy comes in
// from k_detail_least_fade of the way between its texels passing a pixel
// and its own reaching one (its weight from 0 there, so nothing pops in).
//
// A copy is read bilinearly and trilinearly at a level of its own (at
// level 0, where its texels are wider than a pixel, at a uv eased across
// each texel: bilinearly the texel grid showed as straight-edged facets on
// a 1000x giant up close; the owner's PC, 2026-12-16) rather
// than through the pixel's gradients with anisotropic filtering: by its
// footprint's shorter axis, the longer one counting for at most
// k_detail_copy_aniso times as much (log2(max(longer / k_detail_copy_aniso,
// shorter)), level 0 while they are wider than a texel). Anisotropic
// filtering read up to 8 times along the longer axis; one read at the
// shorter axis's level would take up to 8 texels a pixel along the longer,
// which sparkles where nothing in time smooths it (no TAA), and one at the
// longer axis's blurs a copy seen at a grazing angle. The compromise: at
// most 2 texels a pixel along the longer axis (bilinear filtering takes the
// edge off that), a level sharper than the longer axis's at grazing angles,
// the same seen square on. (The copies fade in by the longer axis, as
// before: at grazing angles fewer are in at all.)
//
// A giant's pores keep near a person's size: the map's bumps (and its
// copies') are drawn scale^-k_giant_detail_fade as deep on a character's
// skin (k_material_skin_sized) drawn `scale` times a person's (0.79 of the
// depth at 10x, 0.63 at 100x: at 1/scale her skin read smooth from 3x, at a
// whole depth a coarse pebbled hide, at scale^-0.2 faint from 30x; the
// owner's PC, 2026-12-16), and past 100x (scale/100)^-0.4 shallower again
// (0.36 at 300x, 0.2 at 1000x): there the map's own pattern, its skin
// cells, is drawn metres across, and at 0.5 deep read as straight-edged
// facets up close on a 1000x giant (gone with the detail off: not her
// triangles or relief). What is not drawn, because of that or
// because the map's texels are finer than a pixel (its levels average its
// slopes away: at a person's size and usual distances, nearly all of
// them), is not lost: it roughens the highlight instead (`lost`, as
// normal_variance's: a share of k_detail_slope_variance, the slopes'
// spread, by depth squared). Drawn whole at a giant's size, the pores
// were centimetres across, an orange peel whose highlight glittered as
// she walked; averaged away at a person's, the skin read wet and oily
// (the owner's PC, 2026-12-14).
//
// `edge`: one of a multisampled edge pixel's other surfaces, a share of one
// pixel: the copies and mean as any pixel (where skin meets skin the band
// is as bumpy as either side), the map itself in one eased read
// (eased_slopes, never sample_smooth's four).
static const uint k_detail_layers = 3;          // finer copies at most (64 times finer than the map)
static const float k_giant_detail_fade = 0.1;   // a giant's bumps: scale^-this as deep
static const float k_giant_detail_far = 100.0;  // and past this scale, (scale / this)^-k_giant_far_fade shallower again
static const float k_giant_far_fade = 0.4;
static const float k_detail_layer_step = 4.0;   // each copy's uvs: the one above's times this (two mip levels)
static const float k_detail_layer_depth = 0.6;  // each copy's bumps: this deep of the one above's
static const float2 k_detail_layer_turn = float2(-0.7374, 0.6755); // cos, sin of the golden angle (2.4 radians)
static const float k_detail_uv_steps = 2097152.0; // 2^21: texels across the uvs a float uv still steps
static const float k_detail_least_fade = 0.0625; // a copy's weight from 0 here (of the way it comes in) to whole
static const float k_detail_copy_aniso = 2.0;    // a copy's level: the longer axis counts at most this times the shorter
// The mean square of a detail map's slopes (R^2 + G^2, -1 to 1, about their mean: both axes
// together, which is what GGX's alpha^2 widens by): Character Creator's skin micro normal map
// (4096 square) measures 0.070. Taken for every detail map.
static const float k_detail_slope_variance = 0.07;
// `lost` in normal_variance's units, which lobe_alpha takes at k_specular_aa_variance twice
// over (alpha^2 += 0.5 x it): so twice the slopes' mean square.
static const float k_detail_lost = k_detail_slope_variance / (2.0 * k_specular_aa_variance);

// `bump` (x, y along the tangent frame turned to `n`, z along `n`) as a normal.
float3 detail_bent(Hit s, float3 n, float3 bump) {
    const float3 t = safe_normalize(s.tangent.xyz - n * dot(n, s.tangent.xyz), float3(1.0, 0.0, 0.0));
    const float3 b = cross(n, t) * s.tangent.w;
    return safe_normalize(t * bump.x + b * bump.y + n * bump.z, n);
}

float2 turned(float2 v, float2 by) { return float2(v.x * by.x - v.y * by.y, v.x * by.y + v.y * by.x); }

float3 skin_detail(Extras e, Hit s, float3 n, bool edge, out float lost) {
    lost = 0.0;
    const uint at = skin_look_at(e, s.flags);
    if (at == 0xFFFFFFFFu) {
        return n;
    }
    ByteAddressBuffer looks = read_buffer(e.skin_looks);
    const uint2 d = looks.Load2(at + 24);
    float whole = asfloat(looks.Load(at + 36));
    if (d.x == k_no_texture || !(whole > 0.0)) {
        return n;
    }
    // (Less of it where its mask says: lips and lids have no pores.)
    whole *= skin_masks(looks, at, s).x;
    if (!(whole > 0.0)) {
        return n;
    }
    // (A giant's: her pores nearer a person's size, the map's drawn shallower as she grows.)
    const float scale_of = (s.flags & k_material_skin_sized) != 0u && s.scale > 1.0 ? s.scale : 1.0;
    const float giant = pow(scale_of, k_giant_detail_fade) *
                        pow(max(scale_of / k_giant_detail_far, 1.0), k_giant_far_fade); // (how much shallower)
    const float strength = whole / giant;
    Texture2D<float4> map = read_texture_nonuniform(d.x);
    const SamplerState wrap = get_sampler(k_sampler_anisotropic_wrap);
    const float tiling = asfloat(d.y);
    const float2 uv = s.uv * tiling;
    const float2 dx = s.uv_dx * tiling;
    const float2 dy = s.uv_dy * tiling;
    uint w;
    uint h;
    uint levels;
    map.GetDimensions(0u, w, h, levels);
    const float2 size = float2(max(w, 1u), max(h, 1u));
    const float own_texels = texels_per_pixel(dx, dy, size);
    // (What is drawn of the bumps' spread: the depth drawn, and of the map's texels a pixel
    // holds, about one in that many (their mean's spread over the pixel's). Up close a copy
    // as fine as a person's pores draws them again (below).)
    float drawn = min(1.0, 1.0 / max(own_texels, 1e-6)) / giant;
    lost = k_detail_lost * whole * whole * saturate(1.0 - drawn * drawn);
    if (!(own_texels < 1.0)) {
        // (Its texels a pixel or finer: the map as any normal map.)
        const float2 xy = map.SampleGrad(wrap, uv, dx, dy).rg * 2.0 - 1.0;
        return detail_bent(s, n, float3(xy * strength, sqrt(saturate(1.0 - dot(xy, xy)))));
    }
    // Up close. Each copy's place, level and weight first (0: not in), then every read at once.
    const SamplerState filtered = get_sampler(k_sampler_linear_wrap);
    const float finest = k_detail_uv_steps / (tiling * max(size.x, size.y));
    // (The footprint's shorter axis, in the map's texels: its longer is own_texels.)
    const float own_shorter = min(length(dx * size), length(dy * size));
    float2 places[k_detail_layers];
    float2 turns[k_detail_layers];
    float weights[k_detail_layers];
    float lods[k_detail_layers];
    {
        float scale = 1.0;
        float depth = whole;
        float2 turn = float2(1.0, 0.0);
        float texels = own_texels;
        bool on = levels > 1u; // (copies only of a map with its smaller levels: its smallest is its mean)
        [unroll] for (uint layer = 0u; layer < k_detail_layers; ++layer) {
            // (A copy as fine as a float uv can step: the map's texels over the uvs, times its scale, within 2^21.)
            on = on && texels < 1.0 && scale * k_detail_layer_step <= finest;
            const float coming = saturate(-log2(texels) / log2(k_detail_layer_step));
            const float fade = saturate((coming - k_detail_least_fade) / (1.0 - k_detail_least_fade));
            scale *= k_detail_layer_step;
            texels *= k_detail_layer_step;
            depth *= k_detail_layer_depth;
            turn = turned(turn, k_detail_layer_turn);
            // (A copy whose texels are wider than a pixel, read eased: bilinearly its
            // texel grid showed as straight-edged facets on a 1000x giant up close.)
            places[layer] = eased_uv(turned(uv * scale, turn) + float2(0.37, 0.61) * float(layer + 1u), size,
                                     saturate(2.0 * (1.0 - texels)));
            turns[layer] = turn;
            // (A copy as fine as a person's pores or finer is drawn whole on a giant: her
            // pores come back up close.)
            const float person = max(min(1.0, scale / scale_of), 1.0 / giant); // (and as deep as the map at least)
            weights[layer] = on ? depth * fade * person : 0.0;
            // (One not in reads the map's smallest level, the mean's: in cache, no memory traffic.)
            places[layer] = on ? places[layer] : uv;
            drawn = on ? max(drawn, fade * person) : drawn;
            lods[layer] = on ? max(log2(max(texels / k_detail_copy_aniso, own_shorter * scale)), 0.0) : float(levels - 1u);
        }
    }
    lost = k_detail_lost * whole * whole * saturate(1.0 - drawn * drawn);
    // Every read at once: the map's own (one eased read on an edge's share), its mean, each copy.
    const float2 xy = edge ? eased_slopes(map, uv, dx, dy, size, own_texels) : sharp_slopes(map, uv, dx, dy, size, own_texels);
    const float2 mean = map.SampleLevel(wrap, uv, float(levels - 1u)).rg * 2.0 - 1.0;
    float2 fine[k_detail_layers];
    [unroll] for (uint layer = 0u; layer < k_detail_layers; ++layer) {
        fine[layer] = map.SampleLevel(filtered, places[layer], lods[layer]).rg * 2.0 - 1.0 - mean;
    }
    // (Strength flattens the map's slopes: its own z kept under them.)
    float3 bump = float3(xy * strength, sqrt(saturate(1.0 - dot(xy, xy))));
    [unroll] for (uint layer = 0u; layer < k_detail_layers; ++layer) {
        // The copy's slopes back in the surface's frame. (The copy is the
        // map turned by `turn` in (u, v); its slopes are kept along u and
        // up the image, -v, a mirrored frame, in which undoing that turn is
        // turning the same way again.)
        bump.xy += turned(fine[layer], turns[layer]) * weights[layer];
    }
    return detail_bent(s, n, bump);
}

// A face's expression wrinkles (gpu::SkinWrinkles and its grid, after the
// looks in their buffer): where they are for a material's flags
// (0xFFFFFFFF: none), and how much of each of the three sets shows at `uv`
// (the grid's texels, smoothed between).
static const uint k_wrinkle_grid = 64; // render::k_wrinkle_grid
static const uint k_wrinkle_head = 48; // gpu::SkinWrinkles, before its grid
uint skin_wrinkles_at(Extras e, uint flags) {
    const uint at = skin_look_at(e, flags);
    if (at == 0xFFFFFFFFu) {
        return 0xFFFFFFFFu;
    }
    const uint w = read_buffer(e.skin_looks).Load(at + 32);
    return w == 0xFFFFFFFFu ? w : e.skin_looks_offset + w;
}
float3 wrinkle_texel(ByteAddressBuffer b, uint at, uint2 i) {
    const uint v = b.Load(at + k_wrinkle_head + (i.y * k_wrinkle_grid + i.x) * 4u);
    return float3(float(v & 255u), float((v >> 8) & 255u), float((v >> 16) & 255u)) / 255.0;
}
float3 wrinkle_weights(Extras e, uint at, float2 uv) {
    ByteAddressBuffer b = read_buffer(e.skin_looks);
    const float last = float(k_wrinkle_grid) - 1.0;
    const float2 p = clamp(uv * float(k_wrinkle_grid) - 0.5, float2(0.0, 0.0), float2(last, last));
    const uint2 i = uint2(p);
    const uint2 j = min(i + 1u, uint2(k_wrinkle_grid - 1u, k_wrinkle_grid - 1u));
    const float2 t = p - float2(i);
    return lerp(lerp(wrinkle_texel(b, at, i), wrinkle_texel(b, at, uint2(j.x, i.y)), t.x),
                lerp(wrinkle_texel(b, at, uint2(i.x, j.y)), wrinkle_texel(b, at, j), t.x), t.y);
}

// The shading normal `n` (the material's own map's) turned toward each
// wrinkle set's normal map by how much of the set shows here: the set's
// map is the whole face's, in the surface's own tangent frame.
float3 skin_wrinkle_normal(Extras e, Hit s, float3 n) {
    const uint at = skin_wrinkles_at(e, s.flags);
    if (at == 0xFFFFFFFFu) {
        return n;
    }
    const float3 w = wrinkle_weights(e, at, s.uv);
    if (max(w.x, max(w.y, w.z)) < 0.002) {
        return n;
    }
    const uint3 maps = read_buffer(e.skin_looks).Load3(at);
    const float3 t = safe_normalize(s.tangent.xyz - s.n * dot(s.n, s.tangent.xyz), float3(1.0, 0.0, 0.0));
    const float3 b = cross(s.n, t) * s.tangent.w;
    for (uint set = 0u; set < 3u; ++set) {
        if (w[set] < 0.002 || maps[set] == k_no_texture) {
            continue;
        }
        const float2 xy = material_sample(maps[set], s).rg * 2.0 - 1.0;
        const float z = sqrt(saturate(1.0 - dot(xy, xy)));
        n = safe_normalize(lerp(n, t * xy.x + b * xy.y + s.n * z, w[set]), n);
    }
    return n;
}

// The skin's colour and roughness toward each wrinkle set's maps the same
// way (`plain`: the material's own values, which its maps multiply).
void skin_wrinkle_colors(Extras e, Hit s, float4 plain, inout float3 base, inout float rough) {
    const uint at = skin_wrinkles_at(e, s.flags);
    if (at == 0xFFFFFFFFu) {
        return;
    }
    const float3 w = wrinkle_weights(e, at, s.uv);
    if (max(w.x, max(w.y, w.z)) < 0.002) {
        return;
    }
    ByteAddressBuffer b = read_buffer(e.skin_looks);
    const uint3 roughs = b.Load3(at + 12);
    const uint3 colors = b.Load3(at + 24);
    for (uint set = 0u; set < 3u; ++set) {
        if (w[set] < 0.002) {
            continue;
        }
        if (colors[set] != k_no_texture) {
            base = lerp(base, plain.rgb * material_sample(colors[set], s).rgb, w[set]); // an sRGB view: linear here
        }
        if (roughs[set] != k_no_texture) {
            rough = lerp(rough, plain.a * material_sample(roughs[set], s).r, w[set]);
        }
    }
}

// How much of each channel passes through `mm` millimetres of skin
// (Jimenez et al. 2010, from d'Eon's six Gaussians; src/subsurface.h's
// skin_transmittance).
float3 skin_transmittance(float mm) {
    const float s = -mm * mm;
    return float3(0.233, 0.455, 0.649) * exp(s / 0.0064) + float3(0.100, 0.336, 0.344) * exp(s / 0.0484) +
           float3(0.118, 0.198, 0.0) * exp(s / 0.187) + float3(0.113, 0.007, 0.007) * exp(s / 0.567) +
           float3(0.358, 0.004, 0.0) * exp(s / 1.99) + float3(0.078, 0.0, 0.0) * exp(s / 7.41);
}

static const float k_skin_least_through = 0.002; // metres a size grown past 1 (a thin ear's)

// With a transmission map (gpu::SkinLook::transmission_map): its share
// passes, k_skin_through_tint of what a side facing the light squarely gives
// back, much the same whichever way the far side faces, wherever what stands between the
// point and the light is no thicker than k_skin_through_thin times the
// character's size (an ear's or a finger's, with a shadow texel's slack),
// none past twice that (the head behind a backlit ear, her other hand). The
// same at any size: a giant's ears glow as a person's do.
//
// The tint, the map's curve and the evenness are fitted to Character Creator
// 5's picture of a backlit ear (one lamp behind it, two views, 2026-12-25;
// each shaded pixel's ray cast through the same mesh and map, the light spread
// under the skin taken out by subsurface.h's profile): 22% off in the red,
// against 27% for a wider curve (0.35 to 0.85) by max(0, -n.l), which left the
// ear's outer rim (map 0.9) 2.5 times too dim and its bowl (0.6 to 0.8) about
// right. All of the light passing by Creator's own Subsurface Falloff (255, 94,
// 77) made ears glow salmon pink, several times brighter than there.
static const float3 k_skin_through_tint = float3(0.38, 0.053, 0.021);
static const float k_skin_through_thin = 0.03; // metres, at a person's size
// How squarely the far side faces away before anything passes, and all of it: none by the
// terminator, where the sun's coarse shadow texels lose a sheet's thickness (sun_thickness_on:
// not known within some 10 degrees of it), so the glow has faded before that can cut it off.
static const float k_skin_through_edge = 0.1;
static const float k_skin_through_side = 0.35;

// A transmission map's texel as the share that passes: Character Creator's
// maps grey the whole face and the back of the hand (0.3 to 0.45), fingers
// (0.6 to 0.72) and the ear's bowl as well as its white outer rim and nostrils
// (0.9), and only the whitest show in it. Rising as the square from
// k_skin_through_from (nothing) to k_skin_through_to (all).
static const float k_skin_through_from = 0.75;
static const float k_skin_through_to = 0.9;
float through_share(float texel) {
    const float t = saturate((texel - k_skin_through_from) / (k_skin_through_to - k_skin_through_from));
    return t * t;
}

// Light through thin skin from a light in direction `l` (unit) whose light
// is `light`, crossing `thickness` metres of it (negative: not known):
// the diffuse it gives the far side, by the profile wrapped a little past
// the terminator (Jimenez's 0.3), by a map on the far side alone. `through`: the look's (shade_surface's skin_through):
// y, mm of the measured profile a metre of the look's skin; w, its
// transmission map's share here (negative: none, the profile by the
// thickness instead); z, without a map the thickness taken at least (a
// grown character's: k_skin_least_through a size grown past 1), with one
// the thickness it passes whole (k_skin_through_thin times her size).
float3 through_skin(float3 base, float3 n, float3 l, float3 light, float thickness, float4 through) {
    if (thickness < 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    if (through.w >= 0.0) {
        // (Only the side facing away from the light: lit past the terminator too, the map lit
        // the whole back of a backlit hand to its knuckles; the owner's PC, 2026-12-24.)
        const float open = 1.0 - smoothstep(through.z, 2.0 * through.z, thickness);
        return k_skin_through_tint * base * (through.w * open * smoothstep(k_skin_through_edge, k_skin_through_side, -dot(n, l)) / k_pi) * light;
    }
    return skin_transmittance(max(thickness, through.z) * through.y) * base * (saturate(0.3 - dot(n, l)) / k_pi) * light;
}

static const uint k_hair_card_look_bytes = 192; // gpu::HairCardLook

// A hair dye (gpu::HairCardLook::Dye at `at`) on a strand of ID `id` (0 to 1) `along` its
// length (0 the root): its colour, and how much of it shows (rising over its range up to its
// peak and falling past it, by its strength, kept to one end by the root map as it says).
// `sharp` (0 to 1): how far the ID map's texels are a pixel's own; where they blur together
// (its coarser levels average neighbouring strands' IDs, which are no strand's) it shows as
// much as it covers of evenly spread IDs instead, so far hair keeps the dye's share and does
// not take on whatever dye the average falls in.
float4 hair_dye(ByteAddressBuffer looks, uint at, float id, float along, float sharp) {
    const float4 c = asfloat(looks.Load4(at));      // colour, strength
    const float4 r = asfloat(looks.Load4(at + 16)); // from, peak, to, root mask
    const float invert = asfloat(looks.Load(at + 32));
    // (A side of no width is a step: the peak's own ID always takes it whole.)
    const float rise = saturate((id - r.x) / max(r.y - r.x, 1e-4) + (r.y - r.x < 1e-4 ? 1.0 : 0.0));
    const float fall = saturate((r.z - id) / max(r.z - r.y, 1e-4) + (r.z - r.y < 1e-4 ? 1.0 : 0.0));
    const float in_range = id <= r.y ? rise : fall;
    const float share = 0.5 * (r.z - r.x);
    const float end = lerp(along, 1.0 - along, invert);
    return float4(c.rgb, saturate(c.w * lerp(share, in_range, sharp) * lerp(1.0, end, r.w)));
}

// Hair on cards (Material::hair_card_look, gpu::HairCardLook): the
// strands' direction and highlights for hair_light, and the hair's colour
// as its strands vary it: darker at the roots, each strand a little
// lighter or darker and its highlights a little along from its
// neighbours' (a smooth step from strand to strand; fading out from where
// a strand is four pixels wide to two, so far hair does not shimmer), and
// the deep strands (`depth`: the occlusion map, white on top) dimmer.
// Character Creator's maps, where the look has them (one texture read
// each, through the pixel's own uv footprint): the flow map turns the
// strands' direction texel by texel, the root map says how far along its
// strand a texel is, the ID map numbers the strands in the hash's place
// (its mips fade the streaks far off) and moves their highlights by the
// look's ID shifts; and with `recolor` the colour map's lightness is
// coloured root to tip and dyed by ID.
// Off (`flags` not hair cards, or no such look): `k` and `base` as they were.
void hair_cards(Extras e, Hit s, float3 n, float depth, inout Lobes k, inout float3 base, inout float metal) {
    const uint look = (s.flags >> k_material_look_shift) & 255u;
    if ((s.flags & k_material_hair_cards) == 0u || look < 1u || look > e.hair_card_look_count) {
        return;
    }
    ByteAddressBuffer looks = read_buffer(e.hair_card_looks);
    const uint at = e.hair_card_looks_offset + (look - 1u) * k_hair_card_look_bytes;
    const float4 a = asfloat(looks.Load4(at));      // shine, second_shine, shift, backlight
    const float4 b = asfloat(looks.Load4(at + 16)); // root_darkness, strands, variation, depth_shade
    const float4 c = asfloat(looks.Load4(at + 32)); // along_u, flip, id_shift_dark, id_shift_light
    const uint4 maps = looks.Load4(at + 48);        // flow, root and ID maps' descriptors, recolor
    const float recolor = asfloat(maps.w);
    const bool along_u = c.x > 0.5;
    k.along_u = along_u;
    const bool flip = c.y > 0.5;
    // The strands' direction: the tangent runs along +u, the bitangent
    // along +v (by the mesh's own normal: `n` may be the other side's),
    // laid in the shaded surface.
    const float3 t = safe_normalize(s.tangent.xyz - s.n * dot(s.n, s.tangent.xyz), float3(1.0, 0.0, 0.0));
    const float3 b_axis = cross(s.n, t) * s.tangent.w;
    float3 tips = (along_u ? t : b_axis) * (flip ? -1.0 : 1.0);
    if (maps.x != k_no_texture) {
        // The flow map's direction in the normal maps' frame (red along the tangent, green the
        // bitangent), the way it points its own (smooth round a curl; `flip` is the card's);
        // where it says little (between strands, or strands crossing in its coarser levels:
        // it is cooked unnormalised) the card's own way makes up the rest.
        const float2 flow = material_sample(maps.x, s).rg * 2.0 - 1.0;
        tips = t * flow.x + b_axis * flow.y + tips * (1.0 - saturate(length(flow) * 4.0));
    }
    k.hair = true;
    // (With no tangent to go by, any way in the surface.)
    const float3 strand = safe_normalize(tips - n * dot(n, tips),
                                         normalize(cross(n, abs(n.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0))));
    k.backlight = a.w;
    metal = 0.0;
    float along = along_u ? s.uv.x : s.uv.y;
    along = saturate(flip ? 1.0 - along : along);
    if (maps.y != k_no_texture) {
        along = material_sample(maps.y, s).r;
    }
    float lightness;
    float moved;
    float vary;
    float id = -1.0;    // (none: no dye takes)
    float sharp = 0.0;  // how far the ID map's texels are the pixel's own (hair_dye)
    if (maps.z != k_no_texture) {
        Texture2D<float4> ids = read_texture_nonuniform(maps.z);
        uint w;
        uint h;
        ids.GetDimensions(w, h);
        id = ids.SampleGrad(get_sampler(k_sampler_anisotropic_wrap), s.uv, s.uv_dx, s.uv_dy).r;
        // (A strand is a few of its texels wide: full while a pixel spans two texels at most,
        // none from four, where its coarser levels blend strands.)
        sharp = saturate(2.0 - 0.5 * texels_per_pixel(s.uv_dx, s.uv_dy, float2(max(w, 1u), max(h, 1u))));
        lightness = id - 0.5; // (its average far off is the middle: the streaks fade by themselves)
        moved = id - 0.5;
        vary = b.z;
    } else {
        const float across = (along_u ? s.uv.y : s.uv.x) * b.y;
        const float step_x = abs(along_u ? s.uv_dx.y : s.uv_dx.x);
        const float step_y = abs(along_u ? s.uv_dy.y : s.uv_dy.x);
        const float pixels = 1.0 / max(max(step_x, step_y) * b.y, 1e-6); // a strand's width
        const float cell = floor(across);
        const float w = smoothstep(0.0, 1.0, across - cell);
        const uint c0 = uint(int(cell) & 0xFFFF);
        const uint c1 = (c0 + 1u) & 0xFFFFu;
        const uint seed = 0x9E3779B9u; // (strand 0's hash would be 0 without)
        lightness = lerp(hash01(c0 * 2u + seed), hash01(c1 * 2u + seed), w) - 0.5;
        moved = lerp(hash01(c0 * 2u + 1u + seed), hash01(c1 * 2u + 1u + seed), w) - 0.5;
        vary = b.z * saturate(pixels * 0.5 - 1.0);
    }
    if (recolor > 0.0) {
        // Coloured from the map's lightness against a mid grey: root to tip, then the dyes.
        const float4 root = asfloat(looks.Load4(at + 64)); // root colour, root_tip
        const float3 tip = asfloat(looks.Load3(at + 80));
        const float lit = min(luminance(base) / 0.18, 3.0);
        float3 dyed = lerp(base, lerp(root.rgb, tip, along) * lit, root.w);
        if (id >= 0.0) {
            const float4 first = hair_dye(looks, at + 96, id, along, sharp);
            const float4 second = hair_dye(looks, at + 144, id, along, sharp);
            dyed = lerp(dyed, first.rgb * lit, first.a);
            dyed = lerp(dyed, second.rgb * lit, second.a);
        }
        base = lerp(base, dyed, recolor);
    }
    // The colour painted on its vertices (Character Creator darkens hair at the scalp by it): the darker
    // it is, the nearer the hair is to the look's own colour for it.
    const float painted = asfloat(looks.Load(at + 180));
    if (painted > 0.0) {
        base = lerp(base, asfloat(looks.Load3(at + 132)), saturate(painted * (1.0 - dot(s.paint, float3(1.0, 1.0, 1.0) / 3.0))));
    }
    const float dim = lerp(1.0, saturate(depth), b.w);
    base *= (1.0 - b.x * (1.0 - smoothstep(0.0, 0.5, along))) * (1.0 + vary * lightness) * dim;
    // Where it shines (Character Creator's Hair Specular Mask Map): both highlights times it.
    float shines = 1.0;
    const uint shine_mask = looks.Load(at + 92);
    if (shine_mask != k_no_texture) {
        shines = read_texture_nonuniform(shine_mask).SampleGrad(get_sampler(k_sampler_anisotropic_wrap), s.uv, s.uv_dx, s.uv_dy).r;
    }
    k.card = float2(a.x, a.y) * (dim * shines);
    // The white highlight toward the roots, the coloured toward the tips
    // (as on real hair), leant along the mesh's own outward side: seen
    // from behind they keep their places. With an ID map each strand's
    // own shift on top (Character Creator's dark to light IDs').
    // (Far off, where the map's IDs blur, the middle of the two for all.)
    const float own = maps.z != k_no_texture ? lerp(0.5 * (c.z + c.w), lerp(c.z, c.w, id), sharp) : 0.0;
    const float3 out_n = dot(n, s.n) < 0.0 ? -n : n;
    k.strand = safe_normalize(strand + out_n * (vary * 0.2 * moved + own - a.z), strand);
    k.strand2 = safe_normalize(strand + out_n * (vary * 0.2 * moved + own + a.z), strand);
}

// --- A character's own wetness ----------------------------------------------
// Water where it reached (Hit::wet_under, cs_wet), rain from above, snow and frost, on skin, hair and
// what is worn. It dries from the top down (what runs off runs down it), skin first, hair and cloth
// long after, in patches.
static const float k_wet_hair_time = 2.5;  // times bare skin's
static const float k_wet_cloth_time = 3.0;
static const float k_wet_wick = 0.5;       // bands cloth and hair draw the water up over its line
static const float k_wet_low = 1.3;        // its feet's time against its middle's (its head's: 2 less this)

// How wet what was wetted `since` seconds ago still is, drying over `life`.
float still_wet(float since, float life, float patches) {
    const float left = saturate(1.0 - since / max(life, 1e-3));
    return saturate(left * 1.6 + (patches - 0.5) * 0.8 * (1.0 - left) * smoothstep(0.0, 0.3, left));
}
// weather_noise, its mean where its cells are finer than the pixels (`footprint`: the pixel's, as `at`).
float wet_noise(float2 at, float cell, uint seed, float footprint) {
    const float gone = smoothstep(0.35, 1.0, footprint / cell);
    return gone < 1.0 ? lerp(weather_noise(at, cell, seed), 0.5, gone) : 0.5;
}

// `film`: how much of it is under a film of water, for its highlights.
void wet_body(Hit s, float3 up_n, inout Lobes lobes, inout float3 base, inout float rough, inout float metal,
              out float film) {
    film = 0.0;
    const WetBody body = load_wet_body(read_buffer(push.meshes), s.wet_at);
    const bool skin = (s.flags & k_material_skin) != 0u;
    const bool hair = lobes.hair;
    if ((s.flags & k_material_eye) != 0u) {
        return; // (always wet, and too warm for snow)
    }
    const bool cloth = !skin && !hair;
    // (In the body's own space, so it goes with it: its texture's.)
    const float2 steps = max(abs(s.uv_dx), abs(s.uv_dy));
    const float footprint = max(steps.x, steps.y);
    const float coarse = wet_noise(s.uv + 7.0, 1.0 / 32.0, 91u, footprint);
    const float fine = wet_noise(s.uv + 3.0, 1.0 / 128.0, 92u, footprint);
    const float patches = coarse * 0.6 + fine * 0.4;
    const float life = body.dry * (hair ? k_wet_hair_time : cloth ? k_wet_cloth_time : 1.0) * lerp(k_wet_low, 2.0 - k_wet_low, s.wet_height);
    // The water: to where it stood, an even line on skin, drawn up a little and uneven in cloth and hair.
    const float line = s.wet_under + (skin ? 0.06 : 0.3) * (patches - 0.5) + (skin ? 0.0 : k_wet_wick);
    const float soaked = smoothstep(-0.08, skin ? 0.08 : 0.35, line) * step(-0.99 * k_wet_reach, s.wet_under) * still_wet(s.wet_since, life, patches);
    // The rain: what faces up first, all of it once soaked.
    const float rained = smoothstep(0.0, 0.35, body.rain * 1.5 - (0.5 - 0.5 * up_n.y) - 0.15 * patches) * step(1e-4, body.rain) *
                         still_wet(body.rain_since, life, patches);
    float wet = max(soaked, rained);
    const float frozen = body.frost * (skin ? 0.0 : 1.0); // (skin is warm)
    if (wet > 0.0) {
        if (skin) {
            // Skin takes little water up: a shade darker, under a film that beads and runs.
            base *= lerp(1.0, 0.9, wet);
            rough = lerp(rough, min(rough, lerp(0.14, 0.3, fine)), wet);
            film = wet;
        } else if (hair) {
            // Hair clings together in strands a finger wide, dark between them, and shines.
            const float clump = wet_noise((lobes.along_u ? s.uv.yx : s.uv) * float2(96.0, 4.0) + 5.0, 1.0, 93u,
                                          96.0 * (lobes.along_u ? steps.y : steps.x));
            base *= lerp(1.0, 0.5 * lerp(0.6, 1.25, smoothstep(0.25, 0.7, clump)), wet);
            rough = lerp(rough, rough * 0.65, wet * (1.0 - frozen));
            lobes.card *= 1.0 + 0.7 * wet * (1.0 - frozen);
        } else {
            // Cloth soaks it up: much darker, hardly glossier (what does not take water, leather and metal, is filmed).
            const float porous = saturate(rough * 1.5 - 0.35) * (1.0 - saturate(metal));
            base *= lerp(1.0, 0.5, wet * porous);
            rough = lerp(rough, min(rough, lerp(0.22, 0.5, porous)), wet);
        }
        // Frozen: a pale rime over what was wet.
        const float rime = wet * frozen * smoothstep(0.2, 0.7, patches + 0.5 * frozen - 0.25);
        base = lerp(base, float3(0.62, 0.68, 0.74), 0.55 * rime);
        rough = lerp(rough, 0.6, rime);
    }
    // Snow on what faces up, until it melts (on warm skin soon).
    const float lies = body.snow * (skin ? 0.35 : 1.0) * smoothstep(0.15, 0.75, up_n.y);
    const float white = smoothstep(0.0, 0.25, lies - 0.75 * patches * (1.0 - 0.5 * lies));
    if (white > 0.0) {
        base = lerp(base, float3(0.88, 0.91, 0.97), white);
        rough = lerp(rough, 0.7, white);
        metal *= 1.0 - white;
        film *= 1.0 - white;
        lobes.card *= 1.0 - 0.8 * white;
    }
}

static const uint k_eye_look_bytes = 144; // gpu::EyeLook
static const float k_cornea_index = 1.376;
static const float k_eye_lid_occlusion = 0.4; // of an eye's ambient light and reflections the lids hide at its corners

// What an eye pixel shows (gpu::EyeLook).
struct Eye {
    bool on;
    float ring;    // the bent ray's distance from the iris's centre, in iris radii
    float edge;    // 0 over the iris to 1 at the texture's edge (the lids' shade)
    float pupil_radius;
    float limbal;
    float limbal_darkness;
    float2 limbal_reach; // (from, to: iris radii; to 0, the ring)
    float2 white_reach;  // (a painted iris's soft edge, from, to: iris radii; to 0, as painted)
    float3 white_color;
    float3 iris_color;
    bool painted;
    float roughness;
    float shade;
    float3 shade_color;
    float white_brightness;
    float iris_brightness;
    float corner;   // how much of the white's shade_color (0 to 1)
    float lid;      // how much of the upper lid's lid_color (0 to 1)
    float3 lid_color;
    float variance; // the cornea's normal's change over the pixel (specular anti-aliasing's)
    float tear;       // how high the wet line along the lower lid stands (0 to 1; tear_line)
    float tear_width; // uv
    float2 tear_up;   // uv, unit: away from the lower lid
    float3 tear_out;  // and the same way over the surface, in the world
};

// An eye's surface (Material::eye_look): the iris is centred at uv
// (0.5, 0.5) under a cornea. The view ray (`view`: unit, from the surface
// to the viewer) bends at the cornea, whose normal leans out from the
// centre, and meets the iris plane below: `s.uv` moves to where it lands
// (so the material's textures show the iris there: its parallax), and `n`
// becomes the cornea's normal.
Eye eye_surface(Extras e, inout Hit s, float3 view, inout float3 n) {
    Eye o;
    o.on = false;
    o.ring = 0.0;
    o.edge = 0.0;
    o.pupil_radius = 0.0;
    o.limbal = 0.0;
    o.limbal_darkness = 0.0;
    o.limbal_reach = float2(0.0, 0.0);
    o.white_reach = float2(0.0, 0.0);
    o.white_color = float3(0.0, 0.0, 0.0);
    o.iris_color = float3(0.0, 0.0, 0.0);
    o.painted = true;
    o.roughness = 1.0;
    o.shade = 0.0;
    o.shade_color = float3(0.0, 0.0, 0.0);
    o.white_brightness = 1.0;
    o.iris_brightness = 1.0;
    o.corner = 0.0;
    o.lid = 0.0;
    o.lid_color = float3(1.0, 1.0, 1.0);
    o.variance = 0.0;
    o.tear = 0.0;
    o.tear_width = 0.0;
    o.tear_up = float2(0.0, 1.0);
    o.tear_out = float3(0.0, 0.0, 0.0);
    const uint look = (s.flags >> k_material_look_shift) & 255u;
    // (Seen from behind, a two-sided one: not an eye.)
    if ((s.flags & k_material_eye) == 0u || look < 1u || look > e.eye_look_count || dot(n, view) <= 0.0) {
        return o;
    }
    ByteAddressBuffer looks = read_buffer(e.eye_looks);
    const uint at = e.eye_looks_offset + (look - 1u) * k_eye_look_bytes;
    const float4 a = asfloat(looks.Load4(at));      // iris radius, pupil radius, iris depth, limbal
    const float4 b = asfloat(looks.Load4(at + 16)); // iris colour, painted
    const float4 c = asfloat(looks.Load4(at + 32)); // limbal darkness, cornea roughness, bulge, shade
    const float4 g = asfloat(looks.Load4(at + 48)); // shade colour, white's brightness
    const float3 h = asfloat(looks.Load3(at + 64)); // iris's brightness, shade from, shade to
    const float radius = max(a.x, 1e-3);
    const float2 from_centre = (s.uv - 0.5) / radius;
    const float r = length(from_centre);
    const float3 t = safe_normalize(s.tangent.xyz - n * dot(n, s.tangent.xyz), float3(1.0, 0.0, 0.0));
    // Along +v (the bitangent the normal maps use runs toward smaller v).
    const float3 along_v = -cross(n, t) * s.tangent.w;
    // The cornea: its normal leans out more toward the rim, where it
    // meets the white.
    const float lean = c.z * r * (1.0 - smoothstep(0.85, 1.05, r));
    const float3 cornea = safe_normalize(n + (t * from_centre.x + along_v * from_centre.y) * (lean / max(r, 1e-3)), n);
    // The chamber under it: deepest at the centre, none at the rim.
    const float depth = a.z * radius * saturate(1.0 - r * r);
    const float3 bent = refract(-view, cornea, 1.0 / k_cornea_index);
    const float3 into = float3(dot(bent, t), dot(bent, along_v), dot(bent, n));
    const float2 surface_uv = s.uv; // (the lid's shade lies on the cornea: not moved with the iris)
    s.uv += into.xy * (depth / max(-into.z, 0.3));
    o.on = true;
    o.ring = length(s.uv - 0.5) / radius;
    o.edge = saturate((length(s.uv - 0.5) - 1.5 * radius) / max(0.5 - 1.5 * radius, 1e-3));
    o.pupil_radius = a.y;
    o.limbal = a.w;
    o.limbal_darkness = c.x;
    o.limbal_reach = asfloat(looks.Load2(at + 108)); // limbal from, to
    const uint3 w = looks.Load3(at + 116); // white from, to, colour (10 bits a channel)
    o.white_reach = asfloat(w.xy);
    o.white_color = float3(w.z & 1023u, (w.z >> 10) & 1023u, (w.z >> 20) & 1023u) * (1.0 / 1023.0);
    o.iris_color = b.rgb;
    o.painted = b.a > 0.5;
    o.roughness = c.y;
    o.shade = c.w;
    o.shade_color = g.rgb;
    o.white_brightness = g.a;
    o.iris_brightness = h.x;
    // (The shade: from 1.5 iris radii to the edge, squared; or Character Creator's, wholly from
    // shade_to out (uv from the centre), fading in from shade_from.)
    o.corner = h.z > 0.0 ? smoothstep(h.y, h.z + 1e-4, length(s.uv - 0.5)) : o.edge * o.edge;
    // (The upper lid's shade: toward the lid from the centre, as Character Creator's eye
    // occlusion shell lays its Shadow Top over the white.)
    const float lid_shade = asfloat(looks.Load(at + 76));
    if (lid_shade > 0.0) {
        const float4 lid = asfloat(looks.Load4(at + 80)); // colour, from
        const float3 up = asfloat(looks.Load3(at + 96));  // toward the lid (uv), to
        o.lid = lid_shade * smoothstep(lid.w, up.z, dot(surface_uv - 0.5, up.xy));
        o.lid_color = lid.rgb;
    }
    const float2 tear = asfloat(looks.Load2(at + 128)); // how high, how wide
    if (tear.x > 0.0) {
        o.tear = tear.x;
        o.tear_width = max(tear.y, 1e-3);
        o.tear_up = asfloat(looks.Load2(at + 96));
        o.tear_out = t * o.tear_up.x + along_v * o.tear_up.y;
    }
    // Its normal turns by about bulge / radius a uv over the iris: a small
    // far eye's highlight is widened to its pixel, not left to flicker.
    const float turn = r < 1.05 ? c.z / radius : 0.0;
    o.variance = turn * turn * (dot(s.uv_dx, s.uv_dx) + dot(s.uv_dy, s.uv_dy));
    n = cornea;
    return o;
}

// What a tap beside an eye's pixel meets: the eye itself (0), skin of someone her size (1: not a
// small person standing before a giantess's eye), or anything else (2).
uint tear_tap(Hit s, float2 at, float2 size) {
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(clamp(at, float2(0.0, 0.0), size - 1.0)), 0));
    if (vis.x == 0u) {
        return 2u;
    }
    const uint instance = read_buffer(push.visible).Load(push.visible_offset + (vis.x - 1u) * 8u);
    if (instance == s.instance) {
        return 0u;
    }
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + instance * k_instance_bytes);
    const uint flags = read_buffer(push.materials).Load(push.material_offset + min(inst.material, push.material_count) * k_material_bytes + 48u);
    return (flags & k_material_skin) != 0u && abs(inst.max_scale - s.scale) <= 0.05 * s.scale ? 1u : 2u;
}

static const float k_tear_slope = 1.7; // how steeply a whole tear line climbs the lid (its normal's lean: 60 degrees)

// The wet line along the lower lid (gpu::EyeLook::tear_line): tears stand in the corner between
// lid and eye, a thin curved film whose normal turns up from the eye's to nearly along it at the
// lid, so it catches a lamp, the sun or the sky over her as one fine bright line. Clear water: it
// shines and no more (Lobes::film), the white under it is lit as beside it; lit by the water's own
// normal it was a matte white band along the lid, not a glint. Where the lid
// is, is read from what is drawn beside this pixel: a look's own place for it (uv) would leave the
// lid as the eye turns or blinks. An eye's pixels alone pay for it: one tap where no lid is near.
// Bends `n`, and widens the highlight to its pixel (eye.variance). True where the line is.
bool tear_line(Frame f, Hit s, float2 position, float3 to_eye, inout Eye eye, inout float3 n) {
    if (g_mirror || !(eye.tear > 0.0)) {
        return false;
    }
    // The way down to the lid on screen, the line's width long: uv's change over the pixels, inverted.
    const float det = s.uv_dx.x * s.uv_dy.y - s.uv_dy.x * s.uv_dx.y;
    const float pixel_uv = max(length(s.uv_dx), length(s.uv_dy));
    if (!(abs(det) > 1e-3 * pixel_uv * pixel_uv)) { // (seen along the surface, or no uvs)
        return false;
    }
    const float2 d = -eye.tear_up * eye.tear_width;
    float2 way = float2(d.x * s.uv_dy.y - d.y * s.uv_dy.x, d.y * s.uv_dx.x - d.x * s.uv_dx.y) / det;
    // (Narrower than a pixel, it is drawn a pixel wide and as much weaker: it fades out with
    // distance, it does not break up.)
    const float wide = length(way);
    const float shown = saturate(wide);
    if (!(wide > 0.05)) {
        return false;
    }
    way *= max(1.0, 1.0 / wide);
    const float2 size = float2(f.width, f.height);
    const uint first = tear_tap(s, position + way, size);
    if (first == 0u) {
        return false;
    }
    bool lid = first == 1u;
    // Where the eye ends along it, to about a pixel or a 256th.
    float near = 0.0;
    float far = 1.0;
    const float pixels = max(wide, 1.0);
    [loop] for (uint i = 0u; i < 8u && (far - near) * pixels > 1.0; ++i) {
        const float mid = 0.5 * (near + far);
        const uint m = tear_tap(s, position + way * mid, size);
        if (m == 0u) {
            near = mid;
        } else {
            far = mid;
            lid = lid || m == 1u;
        }
    }
    // (Skin there: her lid, though a lash lie over its edge. Hair or a thing before the eye has
    // no tears on it.)
    if (!lid) {
        return false;
    }
    const float x = 1.0 - 0.5 * (near + far); // 1 at the lid, 0 at the line's edge
    const float slope = k_tear_slope * eye.tear * shown;
    n = safe_normalize(n + eye.tear_out * (slope * x * x), n);
    // Never turned away from the viewer (looking up at her): such a normal lights as grazing and sparkles.
    n = safe_normalize(n + to_eye * max(0.0, 0.05 - dot(n, to_eye)), n);
    const float turn = 2.0 * slope * x / max(eye.tear_width, pixel_uv);
    eye.variance += turn * turn * (dot(s.uv_dx, s.uv_dx) + dot(s.uv_dy, s.uv_dy));
    return true;
}

// The eye's colours over the material's (after its textures): the drawn
// iris and pupil (not painted), the limbal ring, the lids' shade; wet all
// over.
void eye_colors(Eye o, float3 tint, inout float3 base, inout float rough, inout float metal) {
    if (!o.on) {
        return;
    }
    // (As Character Creator draws it: the iris gives way to the white over the limbus's width inside
    // its edge, colour and brightness alike.)
    const float sclera = smoothstep(1.0 - max(o.limbal, 0.06), 1.0, o.ring);
    // (Or, as Character Creator draws its Limbus Dark Scale, the iris darkening smoothly from
    // limbal_from out to limbal_to: taken as one value where its ring is whole, her darkening's
    // start fell before it and her iris drew no dark edge, the owner's PC 2026-12-23. It darkens
    // the iris alone, before the white takes over, as Reallusion's Unity shader does.)
    const bool reach = o.limbal_reach.y > 0.0;
    const float reach_dark = reach ? o.limbal_darkness * smoothstep(o.limbal_reach.x, o.limbal_reach.y, o.ring) : 0.0;
    // (A painted iris's edge, soft as Character Creator draws it: the painted iris gives way to the
    // white by it over its edge (and the painted white comes back as far past), drawn as the white
    // (its brightness, not darkened as the iris), the material's colour over it as over the map. Drawn
    // sharp, the thin dark outline painted round her iris drew as a dark rim, Character Creator's a
    // soft blue-grey band: the owner's PC against Character Creator 5, 2026-12-23.)
    float soft = 0.0;
    if (o.painted && o.white_reach.y > 0.0) {
        const float2 r = o.white_reach;
        soft = smoothstep(r.x, r.y, o.ring) * (1.0 - smoothstep(r.y, 2.0 * r.y - r.x, o.ring));
        base = lerp(base, o.white_color * tint, soft);
    }
    const float whiter = max(sclera, soft);
    if (!o.painted) {
        const float pupil = smoothstep(o.pupil_radius * 0.92, o.pupil_radius * 1.08 + 1e-3, o.ring);
        const float3 iris = o.iris_color * (lerp(0.7, 1.0, smoothstep(o.pupil_radius, 1.0, o.ring)) * pupil);
        base = lerp(iris * (1.0 - reach_dark), base, sclera);
    }
    // (The white's and the iris's brightness, as Character Creator's eye draws them.)
    // (Past 1, all three scaled down together: a pale iris brightened keeps its hue.)
    base *= lerp(o.iris_brightness, o.white_brightness, whiter);
    base /= max(1.0, max(base.r, max(base.g, base.b)));
    // (The limbal ring: whole where the white starts to take over, fading out with the iris, so it
    // darkens the iris and never the white past its edge. Darkened out to 1.18 radii, it laid a grey
    // band round her iris: the owner's PC against Character Creator 5, 2026-12-23.)
    // (A painted image mixes iris and white already: the reach's darkening weighted (1 - sclera)
    // squared, near the iris's share of the mix, so the white in the blend is not greyed.)
    if (reach) {
        base *= o.painted ? 1.0 - reach_dark * (1.0 - whiter) * (1.0 - whiter) : 1.0;
    } else {
        const float ring = smoothstep(1.0 - 1.5 * o.limbal - 1e-3, 1.0 - o.limbal, o.ring) * (1.0 - sclera);
        base *= (1.0 - o.limbal_darkness * ring);
    }
    base *= lerp(float3(1.0, 1.0, 1.0), o.shade_color, o.shade * o.corner);
    base *= lerp(float3(1.0, 1.0, 1.0), o.lid_color, o.lid);
    rough = o.roughness;
    metal = 0.0;
}

// Voxels up to this size (metres) cast the far field's shadows at full strength; larger, less.
static const float k_far_shade_voxel = 48.0;

// The sun's shadow on a pixel's own surface, for the pixel's other surfaces that are the same
// face going on: right by it, facing as it does and in its plane to a few pixels (two ground
// tiles, two pieces of one floor: each an instance, so multisampling's sorting keeps them apart;
// not a crate's top over the floor, a step or a kerb, whose lower face may lie in the upper's
// shadow), and neither of them hair. They take it for theirs. Their
// own lookup is without the soft edge (shade_surface), so along such a seam a share of every
// pixel was shadowed hard where the ground on both sides was shadowed soft: a line one pixel
// thin, darker or lighter than the soft shade it crossed (the owner's machine, 2026-12-11).
struct SunLent {
    float3 n;    // the own surface's normal, towards the eye
    float3 world; // and where it is, from the camera
    float sun;   // sun_visibility's answer for it
    float3 seen; // and what the shadow debug views show of that lookup
    bool on;     // there is one to take (the own surface is drawn, lit by pages and no leaf)
};
static const float k_same_face = 0.9;       // normals this alike (their dot): one face going on,
static const float k_same_face_pixels = 3.0; // this near the own surface's plane, in the pixel's sizes there

SunLent no_sun_lent() {
    SunLent l;
    l.n = float3(0.0, 1.0, 0.0);
    l.world = float3(0.0, 0.0, 0.0);
    l.sun = 1.0;
    l.seen = float3(0.0, 0.0, 0.0);
    l.on = false;
    return l;
}

// Bounce light from its own pass (RenderSettings::half_size_bounce, cs_bounce): shade_pixel's
// own pixels, the main view's frame alone.
static bool g_bounce_pass = false;
// Set by all that shade the frame's own pixels (ps_main and the rest, cs_edges): the sun's shadows
// read from cs_sun's, no soft lookup in the shader at all (a constant once inlined; with one they
// were half as big again). Not a mirrored view's or glass's: no pass looks theirs up.
static bool g_lean = false;
// Set by cs_edges (a constant, likewise): how open to the sky a surface stands is looked for in full there
// too, as cs_sun_open does for the pixels' own; shading itself holds none of it (open_from_pass).
static bool g_edges = false;
// Set by what shades where no people are (ps_main and its kin; ps_people and its kin shade the rest): skin, eyes and
// hair cards are left out of the shader, the card's registers for them too (0.5 to 0.65 ms of the shading at 4K on the
// owner's PC with nobody in view, 2026-12-31).
static bool g_no_people = false;
uint seen_flags(uint flags) { return g_no_people ? flags & ~k_material_people : flags; }
// How much of a glass surface decals cover (a crack, soot, paint): shade_surface's, for ps_glass.
static float g_glass_covered = 0.0;
// Set by ps_mirror, a mirrored view's shading (Renderer::shade_mirror): what it leaves out is left
// out of the shader too, not only skipped (constants once inlined).
static bool g_mirror = false;

// The extras and the sky a mirrored view is shaded with: what goes by the frame's own pixels is off.
// (Off in what shade_mirror hands over as well: turn one on again in both.)
Extras of_view(Extras e) {
    if (!g_mirror) return e;
    e.near_on = 0u;
    e.far_on = 0u;
    e.reflect_on = 0u;
    e.ao_on = 0u;
    e.contact_on = 0u;
    e.grass_on = 0u;
    e.occlusion_on = 0u;
    e.terrain_on = 0u;
    e.hair_casters = 0u;
    e.dust_count = 0u;
    e.sample_groups = k_no_texture;
    e.edge_on = 0u;
    e.planar_on = 0u;
    return e;
}
Sky of_view(Sky s) {
    if (!g_mirror) return s;
    s.flags &= ~1u;
    s.atmosphere &= ~2u;
    s.fog_light_far = 0.0;
    s.weather_flags &= ~9u;
    s.bolt_light = 0.0;
    return s;
}
// What glass mirrors seen face on: 4% bare, up to 60% with a coating (its material's metallic, 0 to 1:
// the thin metal film of a tower's or a shop front's reflective glazing, of sunglasses, of a one-way
// mirror). What it mirrors it does not let through: ps_glass dims the view by the same Fresnel.
float glass_f0(float coating) {
    return lerp(0.04, 0.6, saturate(coating));
}

// Set by ps_glass (a constant false everywhere else, so no other shader holds the code it guards):
// the wear's film over the glass at this pixel (glass_wear), rgb its colour, a the roughness it takes.
static bool g_glass_pass = false;
static float4 g_glass_film = float4(0.0, 0.0, 0.0, 0.0);
// And how much of the light it gives back there (its Fresnel): seen nearly square on it shows a
// twentieth of its reflection, which the voxel cone's single nearest voxels do for as well as the
// eight blended round each (smooth reflections, half the glass pass's cost on a tower's face).
static float g_glass_fresnel = 1.0;
// How far frost or snow covers the glass here (ps_glass's, from glass_wear): a white, matte film gives
// back no image, so the cone fades out under it, gone at a quarter (k_glass_matte_fade). Half frosted,
// the film's roughness is in the cone's widest, blended reach: on a frosted pane filling a 4K screen
// those cones were 3 ms of the glass pass.
static float g_glass_matte = 0.0;
static const float k_glass_matte_fade = 4.0;
static const float k_glass_smooth_fresnel = 0.12;
static const float k_glass_hollow_bend = 0.2; // of the near wall's bend, left on a hollow thing: with none a bowl reads as a flat pane

// A leafy crown's normal: bent out from the middle of the instance (its bounding sphere) by `canopy`, as one
// rounded mass.
float3 crown_normal(float3 n, float canopy, float3 world, float3 center) {
    const float3 out_n = safe_normalize(world - center, n);
    return safe_normalize(lerp(n, out_n, canopy), out_n);
}

// What cs_sun found for a pixel's own surface: the sun's share on the side towards it, and through
// from behind. No pass, for want of shadows: all of it.
float2 sun_from_pass(Extras extras, uint2 pixel) {
    if (extras.sun_on == 0u) {
        return float2(1.0, 1.0); // (`sun` is no texture then: never read)
    }
    const uint2 got = read_texture_uint2(extras.sun).Load(int3(int2(pixel), 0));
    return float2(asfloat(got.x), extras.sun_on == 2u ? f16tof32(got.y) : asfloat(got.y));
}
// How open to the sky a pixel's own surface stands (open_sky), found by cs_sun_open beside its sun; below
// 0: not known. In shading, dry weather too, that search cost every pixel 0.15 ms at 4K (the owner's
// PC, 2026-12-31) for the shader's size alone: here dry worlds run cs_sun, which holds none of it.
float open_from_pass(Extras extras, uint2 pixel) {
    if (extras.sun_on != 2u) {
        return -1.0;
    }
    return f16tof32(read_texture_uint2(extras.sun).Load(int3(int2(pixel), 0)).y >> 16u);
}

// The shadow views (DebugView::shadow_search, shadow_filter): how the last sun_visibility went, and how
// cs_sun_view's for the pixel's own surface did, which it writes in the sun's place.
float3 shadow_seen_now(Frame f) {
    return f.debug_view == k_view_shadow_filter ? g_shadow_filter : g_shadow_search;
}
uint2 pack_shadow_seen(float3 seen) {
    return uint2(f32tof16(seen.x) | (f32tof16(seen.y) << 16u), f32tof16(seen.z));
}
float3 shadow_seen_from_pass(Extras extras, uint2 pixel) {
    if (extras.sun_on == 0u) {
        return float3(0.0, 0.0, 0.0);
    }
    const uint2 got = read_texture_uint2(extras.sun).Load(int3(int2(pixel), 0));
    return float3(f16tof32(got.x), f16tof32(got.x >> 16u), f16tof32(got.y));
}

// The far field: past far_start the meshes are left out (the CPU drops instances wholly beyond it) and
// the voxel world stands in, in front of whatever mesh is drawn there (lit views only). In a pass of its
// own (cs_far): with it in shading, which shades a surface already, that was a fifth larger.
// What the voxels show along `dir`, between far_start and `mesh_t` metres: rgb their light, a how far
// they are, metres (0: none met).
static const float3 k_bare_twigs = float3(0.12, 0.098, 0.08); // linear
float4 far_light(Frame f, Extras extras, uint2 pixel, float3 dir, float mesh_t, float4 skip) {
    const bool lighting_view = f.debug_view == k_view_lighting;
    const bool far_woods_view = f.debug_view == k_view_far_woods;
    const bool sky_on = extras.sky_on != 0u;
    const Sky sky = load_sky(extras.sky_params, extras.sky_params_offset);
    VoxelWorld w;
    w.pool = extras.voxel_pool;
    w.table = extras.voxel_table;
    w.levels = extras.voxel_levels;
    w.levels_offset = extras.voxel_levels_offset;
    w.level_count = extras.voxel_level_count;
    w.bricks_per_axis = extras.voxel_bricks_per_axis;
    w.stand_ins = 1u | fallen_leaves(0.5 * f.bare.x); // the far field: only what the CPU left out (meshes drawn keep their own look; a bare tree's twigs are half its crown)
    w.lamps = extras.gi_lamps;
    w.lamps_on = extras.gi_on != 0u ? extras.gi_lamps_on : 0u;
    float t;
    uint packed;
    uint hit_at;
    float4 woods;
    if (!march_voxels_woods(w, dir, extras.far_start, mesh_t, skip, t, packed, hit_at, woods)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float3 world = dir * t;
    const float3 vn = seen_normal(packed, dir);
    const float far_pixel = t * 2.0 / max(f.p11 * f.height, 1e-6);
    // (4 taps: a far wood's shadows are coarse texels already.)
    float sun = sun_visibility(extras.shadows, world, vn, f.sun_direction.xyz, far_pixel * shown_pixels(f), false, false);
    if (sky_on) {
        sun *= cloud_shadow(sky, world);
    }
    // A far wood (a cut voxel) is lit by the sky as trees are, never by the light word of
    // the voxel met: those differ voxel to voxel (lit on the wood's top, next to none
    // deeper in, unlit ones not yet lit), a checker of cubes. On a crown carved in its
    // top: its normal, and the sky's light and its colour less down its sides and
    // between crowns; met through its side or from inside (where the trees drawn end,
    // at a clearing, a step between columns): as under trees.
    const bool wood = cut_voxel(packed);
    // On a crown (carved at its top), or on a wall of leaves (a side face: crowns
    // standing out of it, lit a little less than a top's).
    const bool on_wall = wood && woods.w < -2.0;
    const bool on_crown = wood && (woods.w >= 0.0 || on_wall);
    const bool thin = wood && cut_keep(packed) < 1.0;
    // (Crowns smaller than a few pixels are taken as their mean, their normal as the
    // wood's: no sparkle of light and dark crowns far out.)
    const float crown_detail = saturate(k_crown_size / (4.0 * far_pixel) - 0.5);
    // (Their slopes sooner: by a pixel's reach along the ground, long where the view
    // skims the wood.)
    // (Not to level: a wood with no relief at all is flat paint. To a part of them, from
    // a reach of one crown to three.)
    const float reach = far_pixel / max(abs(dir.y), 0.05);
    const float slope_detail = crown_detail * lerp(k_crown_relief, 1.0, saturate(1.5 - reach / (2.0 * k_crown_size)));
    const float crown_h = lerp(k_crown_mean, on_wall ? -2.0 - woods.w : woods.w, crown_detail);
    const float wood_sky = !wood ? 1.0 : on_crown ? lerp(k_among_trees, on_wall ? k_wall_sky : 1.0, crown_h)
                         : woods.w < -1.5 ? k_among_trees : 1.0;
    // The voxel's own light word, and what it gives off (a far sign's glow).
    float3 far_glow = float3(0.0, 0.0, 0.0);
    float4 bounce = float4(0.0, 0.0, 0.0, 0.0);
    if (extras.gi_on != 0 && !wood) {
        const uint slot = hit_slot(hit_at, packed, -dir); // (a thin voxel: the face seen)
        const uint lw = write_buffer(extras.gi_light).Load(slot * 4);
        // (With the lamps' light on it: no lamp lights the far field itself.)
        const uint lamp = voxel_lamp_word(w, slot);
        bounce = light_lit(lw) ? float4(unpack_light(lw) + lamp_light(lamp), 1.0) : bounce;
        far_glow = lighting_view ? far_glow : lamp_glow(lamp);
    }
    float3 albedo = lighting_view ? k_lighting_albedo : unpack_color(packed);
    // (Far leaves turn with the year too, a tree's width at a time, by the world's place.)
    if (f.season.x > 0.0 && !lighting_view && turning_voxel(packed)) {
        // (By smooth noise over the ground: where drawn trees give way to them the colours are the same on the whole.
        // When each starts by another, not by its tone's season_when: that ran in hard stripes over the woods.)
        const float2 tree = f.season.zw + world.xz;
        albedo = season_color(albedo, f.season.xy, 0.1 + 0.8 * weather_noise(tree, 8.0, 91u),
                              f.season.x < 1.0 ? weather_noise(tree, 8.0, 92u) : 0.0, voxel_turn(packed) == k_turn_grass);
    }
    if (f.bare.x > 0.0 && !lighting_view && leaf_voxel(packed) && voxel_turn(packed) == k_turn_leaves) {
        albedo = lerp(albedo, k_bare_twigs, 0.85 * f.bare.x); // (a bare wood from afar: its twigs)
    }
    if (on_crown && !lighting_view) {
        albedo *= lerp(thin ? k_thin_foot : k_crown_foot, 1.0, crown_h);
    }
    if (thin && on_crown) {
        sun *= lerp(k_thin_shade, 1.0, smoothstep(0.0, k_thin_lit, crown_h));
    }
    float far_rough = k_far_roughness;
    float far_metal = 0.0;
    float3 far_n = !on_crown ? vn : normalize(lerp(vn, woods.xyz, on_wall ? max(slope_detail, 0.5) : slope_detail));
    if (sky_on && !lighting_view) {
        float far_puddle;
        float far_covered;
        float far_film;
        float far_buried;
        weather_surface(sky, world, 0.0, {}, albedo, far_rough, far_metal, far_n, vn, far_pixel, false, far_puddle, far_covered, far_buried, far_film, vn, true);
        // (No normal map's spread out here to widen a wet film's highlight: on the
        // voxels' stepped tops it would be a hard glint that crawls.)
        far_rough = max(far_rough, 0.3);
    }
    float3 spec_weight;
    float3 spec_light;
    float3 far_diffuse;
    float3 color = shade(extras, f, world, far_n, albedo, far_rough, far_metal, far_glow, 0.0,
                         sun, bounce, float4(0.0, 0.0, 0.0, 0.0), 0.0, wood_sky,
                         float3(0.0, 0.0, 0.0),
                         float3(0.0, 0.0, 0.0), one_lobe(), spec_weight, spec_light, far_diffuse);
    // A voxel's flat face mirrors the sky and the sun at a skimming view as a pond
    // would; a wood's leaves, each its own way up and in each other's shade, far less
    // (k_wood_sheen of it: with all of it a dark wood's far tiles were grey and pale
    // beside its trees drawn, with none dark and flat).
    if (wood) {
        color = lerp(far_diffuse, color, thin ? k_thin_sheen : k_wood_sheen);
    }
    float far_through = 1.0;
    if (sky_on) {
        color = under_sky_lit(sky, extras, f, color, dir, t, pixel, far_through);
    }
    if (far_woods_view) {
        const float3 tint = !wood ? float3(1.0, 0.0, 1.0) : on_wall ? float3(1.0, 0.5, 0.0)
                          : on_crown ? float3(1.0, 0.0, 0.0)
                          : woods.w < -1.5 ? float3(1.0, 1.0, 0.0) : float3(0.0, 0.3, 1.0);
        color = lerp(color, tint * max(luminance(color), 0.05) * 3.0, 0.6);
    }
    return float4(min(apply_dust(extras, f, color, dir, t, far_through), float3(60000.0, 60000.0, 60000.0)), t);
}

// A stand-in drawn as a mesh (straddling the distance, moving, or not in the voxel world yet): its own
// voxels must not cover it. An always-mesh instance has none, and the stand-ins on it (trees on a terrain
// tile) must still show. (xyz its middle, w its radius; -1: nothing to skip.)
float4 far_skip(Extras extras, Hit s) {
    return !s.always_mesh && s.radius <= extras.far_radius ? float4(s.center, s.radius) : float4(0.0, 0.0, 0.0, -1.0);
}

// How far off anything of an instance can be, metres from the camera (over what moves it: sway, a pose).
float far_reach(Instance inst) {
    const float4 bounds = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes).bounds;
    return length(to_world(inst, bounds.xyz)) + bounds.w * inst.max_scale * 1.5;
}

// Whether the far field's voxels (cs_far's `far`) stand in front of a surface of this pixel: always when
// it is the one marched to (a below 0: the pixel's own was); with multisampling the march went to the
// pixel's furthest.
bool far_covers(Extras extras, float4 far, bool hit, Hit s, float mesh_t, float3 dir, bool own) {
    if (far.a == 0.0) {
        return false;
    }
    if (!hit || (far.a < 0.0 && own && !g_glass_pass)) {
        return true;
    }
    // (Kept as a half, a two thousandth off: a little room for it.)
    const float t = abs(far.a);
    if (t * (1.0 - 1.0 / 1024.0) > mesh_t) {
        return false;
    }
    const float4 skip = far_skip(extras, s);
    if (!(skip.w >= 0.0)) {
        return true;
    }
    // (Its own voxels reach over its sphere, as the march has it: 2 of them from where the ray comes into
    // one, up to another 2 to where it meets what is in it. Theirs: the finest level's that holds the place.)
    const float3 at = dir * t;
    float voxel = 0.0;
    ByteAddressBuffer levels = read_buffer(extras.voxel_levels);
    [loop] for (uint i = 0u; i < min(extras.voxel_level_count, k_max_levels); ++i) {
        const Level l = load_level(levels, extras.voxel_levels_offset, i);
        const float3 b = (at - l.origin) / l.brick_size;
        voxel = l.brick_size / 8.0;
        if (all(b >= 0.0) && all(b < float(extras.voxel_bricks_per_axis))) {
            break;
        }
    }
    return length(at - skip.xyz) >= skip.w + 4.0 * voxel;
}

// What is still to lie over a surface's light, or the sky's own (shade_bare): asked for in one place for both
// (shade_surface). Written out for each, the clouds, the fog and the falling drops were a third of every pixel shader.
struct AirBefore {
    bool sky;       // clouds, fog and drops
    bool dust;
    float distance; // metres of it
    float3 screen;  // the share of its screen reflection, as it is before the air dims it
};

// `spread`: skin's diffuse light goes to Shaded::subsurface (for
// subsurface.slang to spread) instead of radiance.
// What one surface in a pixel shows: `vis` its triangle (x 0: nothing
// drawn) and `s` what surface_at made of it, seen along `position` (the
// pixel's middle, or one of its samples). `own`: the pixel's own surface
// (it asks for texture detail and traces the voxel reflection cone; with
// multisampling a pixel's other surfaces, shade_pixel, reflect the
// hemisphere's colours). `screen`: the screen's one-a-pixel images are of
// it or of something right by it (ambient occlusion, contact shadows,
// characters' occlusion).
// `lent`, `lendable`: the bounce light the pixel's own surface found: the pixel's other
// surfaces take it for theirs.
// `sun_lent`: the sun's shadow the pixel's own surface found (SunLent).
// `air`, `sky`, `view_dir`: what shade_surface lays over it then.
Shaded shade_bare(Frame f, Extras extras, float4 position, uint2 vis, Hit s, float normal_change, bool spread,
                  bool own, bool screen, inout float4 lent, inout bool lendable, inout SunLent sun_lent,
                  out AirBefore air, out Sky sky, out float3 view_dir) {
    air.sky = false;
    air.dust = false;
    air.distance = 3.0e38;
    air.screen = float3(0.0, 0.0, 0.0);
    const uint2 pixel = uint2(position.xy);
    const bool hit = vis.x != 0;
    float variance = normal_change;
    const bool lighting_view = f.debug_view == k_view_lighting;
    const bool far_woods_view = f.debug_view == k_view_far_woods;
    const bool parts_view = f.debug_view == k_view_diffuse || f.debug_view == k_view_specular || f.debug_view == k_view_bounce;
    const bool shadow_view_on = f.debug_view == k_view_shadow_search || f.debug_view == k_view_shadow_filter;
    const bool lit_path = f.debug_view == 0 || lighting_view || far_woods_view || parts_view || shadow_view_on;
    const bool sky_on = lit_path && extras.sky_on != 0u;
    // (Off, the descriptor is the frame's: read, never used.)
    sky = of_view(load_sky(extras.sky_params, extras.sky_params_offset));
    const float2 pixel_ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
    view_dir = normalize(f.ray_x.xyz * pixel_ndc.x + f.ray_y.xyz * pixel_ndc.y + f.ray_z.xyz);
    VoxelWorld w;
    w.pool = extras.voxel_pool;
    w.table = extras.voxel_table;
    w.levels = extras.voxel_levels;
    w.levels_offset = extras.voxel_levels_offset;
    w.level_count = extras.voxel_level_count;
    w.bricks_per_axis = extras.voxel_bricks_per_axis;
    w.stand_ins = 1u | fallen_leaves(0.5 * f.bare.x); // the far field: only what the CPU left out (meshes drawn keep their own look; a bare tree's twigs are half its crown)
    w.lamps = extras.gi_lamps;
    w.lamps_on = extras.gi_on != 0u ? extras.gi_lamps_on : 0u;
    // (The far field's voxels, where they stand in front: far_light.)
    if (lit_path && extras.far_on != 0) {
        const float mesh_t = hit ? length(s.world) : 3.0e38;
        if (mesh_t > extras.far_start) {
            const float4 far = read_texture(extras.far_light).Load(int3(int2(pixel), 0));
            if (far_covers(extras, far, hit, s, mesh_t, view_dir, own)) {
                return lit_output(far.rgb);
            }
        }
    }
    if (!hit) {
        if (sky_on) {
            air.sky = true;
            air.dust = true;
            return lit_unclamped(sky_background(sky, view_dir));
        }
        if (lit_path && extras.dust_count != 0u) {
            // The flat background is shown as it is (not exposed): the
            // dust over it exposed and tone mapped alike.
            float trans;
            float3 scatter;
            dust_along(extras, f, view_dir, 3.0e38, trans, scatter);
            const float3 exposed = scatter * f.exposure;
            return plain_output(push.background.rgb * trans +
                                tone_map_screen(f, exposed));
        }
        return plain_output(push.background.rgb);
    }
    // The shading normal (normal map, decals, weather) lights the surface;
    // the surface's own places shadow lookups and light probes, so bumps do
    // not move them.
    float3 n = s.shading_n;
    float3 surface_n = s.n;
    const float3 world = s.world;

    if (!lit_path) {
        // Flat colour shaded just enough to read the shape.
        const float3 col = f.debug_view == 1 ? hash_color(s.cluster)
                         : f.debug_view == 2 ? level_color(s.level)
                                             : hash_color(s.cluster * 131u + vis.y);
        const float shade_amount = 0.35 + 0.65 * saturate(dot(n, f.sun_direction.xyz) * 0.5 + 0.5);
        return plain_output(col * shade_amount);
    }

    // The instance's material (the CPU keeps the index in range), then
    // the decals over this pixel.
    ByteAddressBuffer materials = read_buffer(push.materials);
    const uint material_at = push.material_offset + min(s.material, push.material_count) * k_material_bytes;
    const float4 base_roughness = load4(materials, material_at);
    const float4 emissive_metallic = load4(materials, material_at + 16);
    float3 base = base_roughness.rgb;
    float rough = base_roughness.a;
    float metal = emissive_metallic.a;
    float3 emissive = emissive_metallic.rgb;
    float occlusion = 1.0;
    // An eye: its textures where the ray bent at the cornea lands.
    Hit textured = s;
    const float3 from_eye = world - eye_of(f); // (the view's own eye: the origin but in a mirror's view)
    Eye eye = eye_surface(extras, textured, safe_normalize(-from_eye, n), n);
    const float3 white_n = n; // (under the tear line's water)
    const bool wet_line = tear_line(f, s, position.xy, safe_normalize(-from_eye, n), eye, n);
    float skin_shine = 1.0; // how much of its highlights and reflections skin keeps here
    textured = road_image(extras, textured);
    apply_textures(textured, base, rough, metal, occlusion, skin_shine);
    base *= road_even(extras, s, textured);
    rough = road_dry_rough(extras, s, rough, base_roughness.a);
    const uint material_flags = seen_flags(materials.Load(material_at + 48));
    const Glow glow = glow_of(extras, textured);
    emissive *= glow.glow;
    // The year's turn of what is green in leaves and grass, each copy by its own tone (its seed's).
    const bool turns = (material_flags & (k_material_season_leaves | k_material_season_grass)) != 0u && f.season.x > 0.0;
    const float season_tone = float(s.copy_tone) / float(k_copy_tones - 1u);
    if (turns) {
        base = season_color(base, f.season.xy, season_tone, season_when(season_tone), (material_flags & k_material_season_grass) != 0u);
    }
    skin_wrinkle_colors(extras, textured, base_roughness, base, rough);
    eye_colors(eye, base_roughness.rgb, base, rough, metal);
    variance += eye.variance;
    // (The lids hide the sky from an eye's white toward its corners: its reflections and ambient
    // light dimmed there, as Character Creator's eye occlusion shell does; without it the white
    // mirrored the open sky right up to the lids, navy blotches on a grown eye.)
    occlusion *= 1.0 - k_eye_lid_occlusion * eye.corner; // (its colour's own shade, eye_colors, darkens the diffuse too)
    // (And the upper lid's, over its reflections and ambient light too: Character Creator's shell
    // darkens all the eye under it.)
    occlusion *= 1.0 - eye.lid * (1.0 - dot(eye.lid_color, float3(0.2126, 0.7152, 0.0722)));
    // Glass (ps_glass shades it): its highlights and reflections and what it
    // gives off (a neon tube, a lamp's globe); its colour tints what shows
    // through it there.
    const bool glass = (material_flags & k_material_glass) != 0u;
    // (Its metallic is its coating: glass_f0.)
    const float glass_coat = glass ? saturate(metal) : 0.0;
    if (glass) {
        base = float3(0.0, 0.0, 0.0);
        metal = 0.0;
    }
    const float translucency = glass ? 0.0 : asfloat(materials.Load(material_at + 52));
    const bool from_behind = (material_flags & k_material_two_sided) != 0u && dot(s.face_n, from_eye) > 0.0;
    if (from_behind) {
        // Two-sided, seen from behind: lit as the side facing the viewer.
        surface_n = -surface_n;
        n = -n;
    }
    // Skin: its look (two lobes; its spread with `spread`; light through
    // its thin parts).
    Lobes lobes = one_lobe();
    if (glass) lobes.f0 = glass_f0(glass_coat);
    lobes.film = wet_line;
    lobes.under = white_n;
    float scatter = 0.0;
    float scatter_strength = 0.0;
    float4 skin_through = float4(0.0, 0.0, 0.0, -1.0); // how much passes, mm of the profile per metre, least metres, the map's (through_skin)
    const uint skin_at = skin_look_at(extras, material_flags);
    if (skin_at != 0xFFFFFFFFu) {
        ByteAddressBuffer looks = read_buffer(extras.skin_looks);
        const float4 a = asfloat(looks.Load4(skin_at));
        const float2 b = asfloat(looks.Load2(skin_at + 16));
        lobes.on = true;
        lobes.scale = a.zw;
        // (Its gloss: rougher by 1 - gloss of its smoothness, gpu::SkinLook::gloss. Then the
        // detail's bumps too fine to draw (skin_detail): rougher whatever specular AA's
        // setting, and so for its reflections too.)
        // (2 more: its shine is in the roughness texture's second channel, where metal would be.)
        const float gloss = asfloat(looks.Load(skin_at + k_skin_gloss_look));
        if (gloss >= 2.0) {
            metal = 0.0;
        } else {
            skin_shine = 1.0;
        }
        rough = 1.0 - (gloss >= 2.0 ? gloss - 2.0 : gloss) * (1.0 - saturate(rough));
        rough = sqrt(sqrt(rough * rough * rough * rough + 2.0 * k_specular_aa_variance * s.detail_variance));
        lobes.mix = b.x;
        // (A character's: over as much of her as of a person, whatever her size; within what
        // the look itself may be, src/subsurface.cpp's to_gpu.)
        const bool sized = (material_flags & k_material_skin_sized) != 0u && s.scale > 0.0;
        scatter = sized ? clamp(a.x * s.scale, 0.0005, 100.0) : a.x;
        // (Its strength by its mask: where the light spreads more, and where not.)
        scatter_strength = spread ? saturate(a.y * skin_masks(looks, skin_at, s).y) : 0.0;
        // (Light through her, though, crosses her own flesh: by the look's own scatter, not one
        // grown with her. A grown hand is as thick as it looks, and lets nothing through: at the
        // grown scatter it glowed red as a person's, and its shade sides speckled red where the
        // shadow map's depths are a texel off, from about 10x.)
        // And a grown character's is at least k_skin_least_through times what she grew by
        // past 1 thick: a depth a shadow texel off read as nothing in the way left tiny red
        // specks on her shaded hand at 10x; a person's thin ears and fingers are unchanged.
        skin_through = float4(b.y, k_skin_reach_mm / max(a.x, 1e-4),
                              sized ? k_skin_least_through * max(s.scale - 1.0, 0.0) : 0.0, -1.0);
        // Where it is thin, by its transmission map (Character Creator's), when it has one:
        // then the least thickness and the profile are not used (a black texel's light, a
        // speck a shadow texel off, is the map's, none), and what passes whole is as thick
        // as an ear or a finger at her size, smaller ones' too. Where the map is black nothing
        // passes: no thickness is looked up for it (most of a body).
        const uint through_map = looks.Load(skin_at + k_skin_through_look);
        if (through_map != k_no_texture && b.y > 0.0) {
            skin_through.w = through_share(material_sample(through_map, s).r);
            skin_through.z = k_skin_through_thin * (sized ? s.scale : 1.0);
            if (!(skin_through.w > 0.0)) {
                skin_through.x = 0.0;
            }
        }
        emissive += skin_glow(extras, skin_at, s, world, n, safe_normalize(-from_eye, n),
                              length(from_eye) * 2.0 / max(f.p11 * f.height, 1e-6));
    }
    hair_cards(extras, s, n, occlusion, lobes, base, metal);
    const float canopy = asfloat(materials.Load(material_at + 60));
    if (canopy > 0.0) {
        // A leafy crown, lit as one rounded mass: the normal bent out from
        // the middle of the instance (its bounding sphere).
        // (The middle at rest: a swaying crown's light shifts a little.)
        n = crown_normal(n, canopy, world, s.center);
        // Never turned away from the viewer (the side of a crown seen
        // edge-on): a normal facing away lights as grazing and sparkles.
        const float3 to_eye = safe_normalize(-from_eye, n);
        n = safe_normalize(n + to_eye * max(0.0, 0.05 - dot(n, to_eye)), n);
    }
    const float eye_far = length(from_eye);
    const float edge_on = abs(dot(s.face_n, from_eye)) / max(eye_far, 1e-6); // (1 seen face on, 0 along it)
    const float eye_pixel = eye_far * 2.0 / max(f.p11 * f.height, 1e-6); // (metres a pixel covers there, face on)
    const float3 view = from_eye / max(eye_far, 1e-6);
    // (How far up the ground's soil may lie on it, or where snow lies what clings over its drift, seam_cling_reach's:
    // most of a wall is higher, and is done with it here, by the height it has looked up.)
    const bool snow_about = sky_on && (sky.weather_flags & 2u) != 0u && (sky.zone_count != 0u || sky.snow_cover > 0.0); // (that flag: also merely wet)
    const float seam_up = snow_about ? min(seam_lip(s.flags) * 7.0, 1.1) : seam_lip(s.flags);
    float up = 1e6; // (over_ground's, where asked)
    SeamGround under = no_seam_ground();
    Outdoors outdoors = { 0.0, 1.0, 0.0, 0.0, 0.0, false };
    float green = 0.0;
    float4 grime = float4(1.0, 1.0, 1.0, 0.0);
    // (Glass has its own wear alone, ps_glass's.)
    [branch] if (!g_glass_pass && (extras.grime_on != 0u || extras.terrain_on != 0u)) {
        // Its sides that stand in the world. What its own material asks for is told first, by its row: only for that
        // are the ground's heights read, and the cover map only by the ground or where rain streaks may run.
        // (What is abandoned: its floors too, and all of it. grime_on's bit 2: something is, or no floor reads its row.)
        const bool some_left = (extras.grime_on & 4u) != 0u;
        const bool side = abs(s.n.y) < 0.95;
        uint4 weathers = uint4(0u, 0u, 0u, 0u);
        [branch] if (!s.laid && !s.blotches_own && !s.blotches_none && (material_flags & k_material_terrain) == 0u &&
                     (side || some_left) && eye_far < k_grime_ground_reach) {
            if ((extras.grime_on & 1u) != 0u) {
                weathers = read_buffer(extras.grime).Load4(extras.grime_offset + min(s.material, extras.grime_count) * 32u + 16u);
            }
            // (How abandoned; gone before the cover map's and the ground's edge.)
            const float left = some_left ? float((weathers.w >> 16u) & 255u) * (1.0 / 255.0) * (1.0 - smoothstep(85.0, 120.0, eye_far)) : 0.0;
            const bool runs = left > 0.0 || (side && extras.wear.w != 0u && (weathers.w & 255u) != 0u);
            // How high over the ground any of the rest reaches: its splashes, the soil against it, algae.
            const float reach = !side ? 0.0 : max(max(asfloat(weathers.x) > 0.0 ? asfloat(weathers.y) * 1.9 : 0.0, extras.terrain_on != 0u && !s.paved ? seam_lip(s.flags) : 0.0),
                                                  ((weathers.w >> 8u) & 255u) != 0u ? 0.7 : 0.0);
            const float3 side_n = dot(s.face_n, from_eye) > 0.0 ? -s.n : s.n; // (of the side seen)
            [branch] if (runs || reach > 0.0) {
                // (Streaks ask for it however high: the open air is told by it.)
                up = over_ground(s, runs ? 1e6 : max(reach, seam_up), under);
                [branch] if (runs || up < reach) {
                    outdoors = stands_outdoors(sky, sky_on || (extras.grime_on & 2u) != 0u, s, side_n, up, runs);
                }
            }
            outdoors.left = left;
            // Dust lies on what faces up where no rain comes, even but for its patches; low over the ground and within two
            // metres of the open it is scuffed and there is earth, carried in (the map holds tops alone: by a doorway or a
            // wall, it cannot tell). Over the thing's own colour before its grime, so a floor's blotches run on through it.
            const float lies = left * smoothstep(0.35, 0.8, side_n.y) * (outdoors.known ? 1.0 - outdoors.floors : 1.0);
            [branch] if (lies > 0.0) {
                const float across_floor = max(eye_pixel / max(edge_on, 1e-3), 1e-6);
                // (Wide drifts of it, and its grain: cells of 2.6 m and 65 cm, of 10 and 2.5 cm, turned across all three axes,
                // or their blobs lined up along the walls as camouflage. Each fades to its mean before a pixel is as large.)
                const float3 floor_at = s.blotch_at + extras.grime_place;
                const float3 across_axes = float3(2.0 * floor_at.x + floor_at.y - floor_at.z, 2.0 * floor_at.y - floor_at.x - floor_at.z,
                                                  floor_at.x + floor_at.y + 2.0 * floor_at.z);
                float2 lumps = float2(0.0, 0.0); // (wide, fine)
                [loop] for (uint j = 0u; j < 4u; ++j) {
                    const float cells = (j < 2u ? 0.15625 : 4.0) * ((j & 1u) == 0u ? 1.0 : 4.0);
                    const float weight = ((j & 1u) == 0u ? 1.0 : 0.6) * saturate(0.1 / (cells * across_floor) - 0.5);
                    if (weight > 0.0) {
                        const float one = (grime_noise(across_axes * cells, (k_grime_wrap * cells).xxx, 13u + j) - 0.5) * weight;
                        lumps += j < 2u ? float2(one, 0.0) : float2(0.0, one);
                    }
                }
                const float patches = 0.5 + lumps.x + 0.45 * lumps.y;
                float near_open = 0.0;
                const float low_down = up > -0.3 ? 1.0 - smoothstep(0.5, 1.5, up) : 0.0; // (its ground floor alone)
                if (outdoors.known && low_down > 0.0) {
                    [loop] for (uint k = 0u; k < 4u; ++k) {
                        const float away = (k & 1u) == 0u ? 2.0 : -2.0;
                        float4 share;
                        const float4 over = cover_round(sky, s.world.xz + (k < 2u ? float2(away, 0.0) : float2(0.0, away)), share) - s.world.y;
                        near_open += 0.5 * dot(share, saturate((k_cover_low - over) * 2.0));
                    }
                    near_open = saturate(near_open) * low_down;
                }
                const float earth = lies * near_open * smoothstep(0.25, 0.9, patches);
                const float dust = lies * (1.0 - 0.6 * near_open) * (0.55 + 0.45 * smoothstep(0.15, 0.85, patches));
                base = lerp(base, float3(0.31, 0.28, 0.235) * (1.0 + 0.35 * lumps.y), 0.8 * dust);
                base = lerp(base, float3(0.13, 0.095, 0.06), 0.55 * earth);
                rough = lerp(rough, 0.95, max(dust, earth));
                metal *= 1.0 - max(dust, earth);
            }
        }
        grime = grime_over(extras, s, weathers, view, edge_on, eye_pixel, outdoors, up, rough, green);
    }
    base = lerp(base * grime.xyz, float3(0.085, 0.135, 0.03), 0.85 * green);
    metal *= 1.0 - green;
    rough = saturate(rough + grime.w);
    if (s.laid && s.textures.x == k_no_texture) {
        // A road given no images of its own: tarmac's grain, not one flat colour.
        const float2 grain = laid_grain(s.uv, sqrt(dot(s.uv_dx, s.uv_dx) + dot(s.uv_dy, s.uv_dy))); // (the footprint's diagonal)
        base *= grain.x;
        rough = saturate(rough + grain.y);
    }
    float far_grass_light = 1.0; // (the sun and sky through far grass, terrain.slang's far_grass)
    float soil = 0.0;            // (how much of it is soil that rain turns to mud, terrain.slang's)
    float laid_ground = 0.0;     // (how much of the ground shows through a road's soft edge)
    float2 seam_white = float2(0.0, 0.0); // (snow at the foot of what stands on the ground: its drift; y: clinging over it)
    float layer_occlusion = 1.0; // (the ground layers' occlusion images: the sky's light in the hollows)
    if (extras.terrain_on == 1u && (material_flags & k_material_terrain) != 0u) {
        // The ground's layers, from terrain.slang's pass. (terrain_on 2 has none: ground still marked so shows its own colour.)
        const float4 sr = read_texture(extras.terrain_surface).Load(int3(int2(pixel), 0));
        base = sr.rgb;
        soil = terrain_soil(sr.a, rough);
        // (The normal folded onto a square about +y, terrain.slang's terrain_fold; then the layers'
        // ambient occlusion and the light through far grass.)
        const float4 tn = read_texture(extras.terrain_normal).Load(int3(int2(pixel), 0));
        n = safe_normalize(ao_octahedral(tn.xy).xzy, surface_n);
        layer_occlusion = saturate(tn.b);
        far_grass_light = tn.a < 0.0 ? 1.0 : saturate(tn.a); // (negative: a road's soft edge over it, terrain.slang)
        n = from_behind ? -n : n;
        metal = 0.0;
    } else if (extras.terrain_on != 0u && !g_glass_pass && (material_flags & k_material_terrain) == 0u &&
               ((s.laid_soft > 0.0 && extras.terrain_on == 1u) || (!s.laid && !s.blotches_own && !s.blotches_none && !s.paved && up < seam_up))) {
        // A road's soft edge: the ground's own shading there (terrain.slang's pass shades it as the
        // ground under it, and gives how much of it shows), so the surface frays into the ground.
        // (Plain ground, terrain_on 2, has no such pass: one colour and roughness, given in its images' place, and
        // its slope from the heights. Its roads end as they are cut.)
        const bool plain = extras.terrain_on == 2u;
        float4 tn = float4(0.0, 0.0, 1.0, 0.0);
        [branch] if (!plain) {
            tn = read_texture(extras.terrain_normal).Load(int3(int2(pixel), 0));
        }
        // (Kept negative, apart from the ground's own far grass light. Over 1: nothing of the
        // ground's was shaded here. Else the pixel's own surface is the ground and this the
        // road's share of the pixel, at its very edge: the ground's look by its softness, or
        // the edge shows as a dotted dark line.)
        // (Under -1: shaded there as the ground creeping up something, not under a road.)
        float ground = tn.a > 1.5 ? 0.0 : (tn.a < 0.0 && tn.a >= -1.0 ? -tn.a : s.laid_soft);
        float lies = ground; // how much of it lies as the ground does (a road's edge: all of it)
        float shade = 1.0;   // (its soil's own lighter and darker lumps)
        bool heaped = false; // (soil against what stands, not a road's edge)
        float4 foot = float4(0.0, 1.0, 0.0, 0.0); // (the ground's slope there, metres up from it)
        // (Where snow lies it drifts against the foot too, higher than the soil reaches: also where the ground's
        // own look was not shaded.)
        const bool snows = !s.laid && snow_about;
        if (!s.laid && (tn.a <= 1.5 || snows)) {
            // What stands on the ground: how much of it creeps up it here, worked out for this surface
            // itself (a pixel at an edge has others: the ground at its foot, a wall far behind it).
            // (By the height already looked up.)
            const float pixel_size = length(s.world) * 2.0 / max(f.p11 * f.height, 1e-6);
            // (The snow lying there looked up only within a drift's reach of the ground: most of a wall is not.)
            float snowed = 0.0;
            const float lip = seam_lip(s.flags);
            const float snow_high = seam_cling_lip(lip, s.radius);
            const float clings = snows ? seam_reach_over(under, s.world, s.n.y, snow_high, pixel_size) * saturate(1.0 + 2.0 * s.n.y) : 0.0;
            if (clings > 0.0) {
                snowed = saturate(ground_here(sky, s.world.xz).y);
            }
            float soil_part = 0.0;
            float share = 0.0;
            float2 wind = float2(0.0, 0.0);
            if (tn.a <= 1.5 || snowed > 0.0) {
                share = seam_share(under, s.world, s.n.y, lip, s.radius, pixel_size, extras.grime_place.xz, snowed,
                                   snowed > 0.0 && extras.wear.w != 0u, foot, soil_part, shade, seam_white, wind);
            }
            if (tn.a <= 1.5) {
                ground = share * max(outdoors.ground, outdoors.left); // (none under a roof, but in what is abandoned)
                lies = soil_part * max(outdoors.ground, outdoors.left);
                heaped = true;
            }
            if (snowed > 0.0 && extras.wear.w != 0u) {
                // Clumps of it over the drift, fewer higher up and the less snow lies.
                const float reaches = snow_high * (0.25 + 0.75 * snowed);
                const float height = max(under.over, 0.0) / reaches;
                [branch] if (height < 1.0) {
                    // Higher where the wind drove it, as the drift under it, its upper edge torn: it ended in one straight
                    // line along the wall, the same clumps every two metres (PC 2026-12-31).
                    const float torn = (wind.y - 0.5) * saturate(height * 4.0) *
                                       saturate(2.0 - eye_pixel / (max(edge_on, 0.02) * 0.035)); // (gone before a pixel is as large as its cells: it would crawl)
                    const float over = height / (0.3 + 0.7 * smoothstep(0.2, 0.75, wind.x)) + 0.9 * torn;
                    [branch] if (over < 1.0) {
                        // The picture as it is, and blurred (its mip of 8 cm along the wall): powder round the clumps, and right over the
                        // drift enough of it that they grow out of it. (Alone they were chips stuck on the wall: PC
                        // 2026-12-31. Less under a dusting, which it drew as an even veil.)
                        const WearSpot spot = wear_spot(s.blotch_at + extras.grime_place, s.face_n, view, edge_on, eye_pixel);
                        const float low = saturate(1.0 - over);
                        const float down = clamp(1.0 - height, 0.01, 0.99);
                        const float2 facing = s.face_n.xz * s.face_n.xz;
                        const float x_share = saturate((facing.x / max(facing.x + facing.y, 1e-6) - 0.4) * 5.0);
                        const float blur = max(5.3, log2(eye_pixel / max(edge_on, 0.02) * 1024.0));
                        const float half_texel = min(exp2(ceil(blur)) / 4096.0, 0.5); // (of that mip: kept in from both ends, or the foot took the empty top's)
                        const float at = clamp(down, half_texel, 1.0 - half_texel);
                        Texture2D picture = read_texture(extras.wear.x);
                        const float soft = lerp(picture.SampleLevel(get_sampler(k_sampler_linear_wrap), float2(spot.place.x * 0.5, at), blur).r,
                                                picture.SampleLevel(get_sampler(k_sampler_linear_wrap), float2(spot.place.z * 0.5, at), blur).r, x_share);
                        const float lain = (0.55 + 0.45 * low) * wear_picture(extras.wear.x, spot, 2.0, down, reaches) +
                                           saturate(1.5 * snowed) * (0.5 + 2.2 * low * low * low) * soft;
                        seam_white.y = clings * saturate(snowed * 4.0) * (1.0 - smoothstep(0.7, 1.0, height)) * (1.0 - smoothstep(0.55, 1.0, over)) * saturate(lain);
                    }
                }
            }
            [branch] if (snows && seam_white.x + seam_white.y > 0.0) {
                // Under an open sky only: a metre out from its side (over its own foot the cover map has the thing
                // itself, a crate's roof), or at the foot itself (a metre out from one crate may be under the next).
                const float2 out_from = s.n.xz / max(length(s.n.xz), 1e-3);
                float open = 0.0;
                [loop] for (uint k = 0u; k < 2u && open < 1.0; ++k) { // (a loop: shading holds the look once)
                    open = max(open, open_sky_glass(sky, s.world + (k == 0u ? float3(out_from.x, 0.5, out_from.y) : float3(0.0, 0.0, 0.0)), float3(0.0, 1.0, 0.0)));
                }
                seam_white *= open;
            }
        }
        if (ground > 0.0) {
            float4 sr = float4(float(extras.terrain_surface & 0xFFFFu), float(extras.terrain_surface >> 16u), float(extras.terrain_normal & 0xFFFFu),
                               float(extras.terrain_normal >> 16u)) * (1.0 / 65535.0);
            [branch] if (!plain) {
                sr = read_texture(extras.terrain_surface).Load(int3(int2(pixel), 0));
            }
            // What is splashed on it is soil, whatever grows on the ground: grass does not splash (green specks
            // on a wall read as paint), so over green ground the specks and film are earth of its brightness.
            const float grown = saturate((sr.g - max(sr.r, sr.b)) / max(sr.g, 1e-3) * 4.0);
            const float3 earth = dot(sr.rgb, float3(0.2126, 0.7152, 0.0722)) * (k_grime_ground_tint / 0.3513);
            base = lerp(lerp(base, lerp(sr.rgb, earth, grown), ground), sr.rgb * shade, lies);
            float ground_rough;
            soil = terrain_soil(sr.a, ground_rough) * ground;
            laid_ground = ground;
            rough = lerp(rough, ground_rough, ground);
            metal *= 1.0 - ground;
            emissive *= 1.0 - ground;
            const float3 ground_n = plain ? foot.xyz : safe_normalize(ao_octahedral(tn.xy).xzy, surface_n);
            // (What is splashed on a wall lies on the wall and is lit as it: lit as the ground, the specks and the
            // band's upper edge stood out pale. A road's soft edge has the ground's own slope.)
            // (The soil against it too: thin on the side, it has the side's light. Lit as flat ground there it was
            // one pale strip with a paler rim; as a heap sloping between the two, paler than the ground itself.)
            const float3 lain = from_behind && s.laid ? -ground_n : ground_n;
            n = safe_normalize(lerp(n, heaped ? n : lain, lies), n);
            layer_occlusion = lerp(1.0, saturate(tn.b), lies);
        }
    }
    if (own) {
        texture_feedback(extras, f, textured, pixel); // (a road's picture: its own steps, not a tile's)
    }
    const float eye_distance = length(from_eye);
    const float pixel_size = eye_distance * 2.0 / max(f.p11 * f.height, 1e-6);
    const float3 undecaled_n = n;
    float decal_wet;
    float decal_sun; // the sun a hole decal's own walls let in
    float decal_low; // metres down in one
    float decal_covers;
    apply_decals(push.decals, push.decal_offset, push.tile_offset, push.entry_offset, g_mirror ? 0u : push.tile_columns,
                 g_mirror ? 0u : push.tile_rows, pixel, world, from_eye, n, pixel_size, base, rough, metal, emissive,
                 f.sun_direction.xyz, (material_flags & k_material_ground) != 0u, decal_wet, decal_sun, decal_low, decal_covers);
    const float3 on_glass = base; // (what is stamped on it, by its share: glass has no colour of its own)
    if (glass) g_glass_covered = decal_covers;
    // The water beside it: the ground under it and in a band over its edge wet (shore_wet; by what the
    // ground is, as any wet: porous earth and sand darken, rock and what is smooth gloss).
    // (Under the water it is soaked, not filmed: darker by its pores, its gloss left to the water over it.)
    float unglazed = rough;
    if (!lighting_view) {
        const bool ground = (material_flags & (k_material_skin | k_material_eye | k_material_hair_cards | k_material_blades)) == 0u &&
                            !lobes.hair && s.wet_at == 0u;
        float2 bed;
        const float3 shore = shore_wet(extras, world, ground, bed);
        // No grass grows under water: what of the ground is green there is silt, from a hand's depth on, its edge
        // uneven. (A pond's bed was a lawn with a bare ring where it was steep, PC water_place9.) As with what is
        // splashed on a wall: earth of the ground's own brightness; sand, rock and gravel stay as they are.
        [branch] if (bed.x > 0.0 && (material_flags & k_material_terrain) != 0u) {
            const float grown = saturate((base.g - max(base.r, base.b)) / max(base.g, 1e-3) * 4.0);
            const float uneven = weather_noise(extras.grime_place.xz + world.xz, 0.5, 74u);
            const float3 silt = dot(base, float3(0.2126, 0.7152, 0.0722)) * (k_grime_ground_tint / 0.3513);
            base = lerp(base, silt, grown * bed.y * smoothstep(0.02, 0.25, bed.x + 0.12 * (uneven - 0.5)));
        }
        // (Darker by all of it, film and soak together: wet_surface darkens by the film again, taken out here.)
        const float porous = saturate(rough * 1.3) * (1.0 - saturate(metal));
        base *= lerp(1.0, 0.45, (shore.x + shore.y) * porous) / lerp(1.0, 0.45, shore.x * porous);
        float film = shore.x;
        unglazed = rough;
        // In a frost (as far as the water itself has frozen) what the water left on its banks is ice: a pale,
        // slick glaze over the ground, broken up by patches the spray never reached.
        const float frost = sky_on ? saturate(3.0 * max(sky.ice, sky.sea_ice)) : 0.0;
        [branch] if (frost > 0.0 && shore.z > 0.0) {
            const float2 place = sky.place + world.xz;
            // (Finer than the pixel lies on the ground: the noise's mean.)
            const float lies = pixel_size / max(abs(dot(surface_n, from_eye)) / max(eye_distance, 1e-6), 0.02);
            const float patchy = 0.5 + (weather_noise(place, 0.5, 71u) - 0.5) * 0.6 * saturate(2.0 - lies / 0.25) +
                                 (weather_noise(place, 0.125, 72u) - 0.5) * 0.4 * saturate(2.0 - lies / 0.0625);
            const float glaze = frost * smoothstep(0.35, 0.6, 1.5 * sqrt(shore.z) - patchy) * saturate(surface_n.y * 2.0);
            base = lerp(base, float3(0.55, 0.64, 0.70) * (0.75 + 0.5 * patchy), 0.75 * glaze);
            rough = lerp(rough, 0.16 + 0.25 * patchy, glaze);
            metal *= 1.0 - glaze;
            film *= 1.0 - glaze;
        }
        decal_wet = max(decal_wet, film);
    }
    // Voxel cones follow the dry surface: rain makes all open ground glossy,
    // and a cone on every wet pixel would cost the frame what a storm must
    // not (the wet gloss shows in the screen's reflections and the sky's).
    // (Glass's wear hazes its cone as it hazes its highlights: the film's roughness, ps_glass's.)
    const float dry_rough = g_glass_pass ? max(unglazed, g_glass_film.a) : unglazed; // (nor on a frozen shore's glaze)
    float film = decal_wet; // how wet it is (0 to 1)
    [branch] if (s.wet_at != 0u) {
        // (A character: by its own wetness alone; no puddle, mud or ground's snow on it, nor a wet decal about it.)
        film = 0.0;
        if (!lighting_view) {
            wet_body(s, surface_n, lobes, base, rough, metal, film);
        }
    } else if (sky_on && !lighting_view) {
        // wet (the rain's or a wet decal's), puddles, snow
        const float across_ground = pixel_size / max(abs(dot(surface_n, from_eye)) / max(eye_distance, 1e-6), 0.1);
        float puddle;
        float covered;
        float buried;
        GroundShape ground_shape = {};
        if ((sky.weather_flags & 2u) != 0u) {
            ground_shape = road_shape(extras, s, laid_ground);
        }
        ground_shape.low += decal_low;
        ground_shape.soil = soil;
        ground_shape.settled = undecaled_n;
        ground_shape.deep = decal_low;
        // (A road's bank from as high as it is drawn, or the ground over it kept the snow off it.)
        weather_surface(sky, s.laid ? s.shadow_world : world, decal_wet, ground_shape, base, rough, metal, n, surface_n, across_ground, s.blotches_own || s.blotches_none, puddle, covered,
                        buried, film, canopy > 0.0 ? crown_normal(surface_n, canopy, world, s.center) : surface_n, g_lean && !g_edges, g_lean && own ? open_from_pass(extras, pixel) : -1.0);
        // Snow at the foot of what stands on the ground (seam_cover): a drift lying against it, sloped between the
        // ground and its side. Over the weather's own (a wet wall stays dark under it).
        if (seam_white.x + seam_white.y > 0.0) {
            const float white = 1.0 - (1.0 - seam_white.x) * (1.0 - seam_white.y);
            base = lerp(base, float3(0.88, 0.91, 0.97), white);
            rough = lerp(rough, 0.7, white);
            metal *= 1.0 - white;
            // (Nearer the ground's slope than the side's: half way between them it was a brighter strip along the snow.)
            // (What clings stands out of the wall in lumps and takes some of the sky's light: lit as the wall alone it was grey.)
            n = safe_normalize(lerp(n, safe_normalize(0.35 * n + float3(0.0, 1.0, 0.0), n), max(seam_white.x, 0.45 * seam_white.y)), n);
            covered = max(covered, seam_white.x);
            film *= 1.0 - white;
        }
        // (Snow fills potholes and cracks: their walls shade nothing any more. A crater it only lines keeps its shade.)
        decal_sun = lerp(decal_sun, 1.0, buried);
        // (Snow and standing water fill the hollows the ground layers' occlusion images shade.)
        layer_occlusion = lerp(layer_occlusion, 1.0, covered);
        // (Standing water is flat however bumpy what is under it: its highlights as sharp as its mirror.)
        variance *= 1.0 - puddle;
    } else if (!lighting_view) {
        wet_surface(decal_wet, base, rough, metal);
    }
    if (glass) {
        // (Wet or snowed on, still its gloss alone, and what is stamped on it; where nothing is, ps_glass's
        // wear lays its film here: its lit colour, the roughness it hazes the reflections to.)
        base = on_glass + (g_glass_pass ? g_glass_film.rgb * (1.0 - g_glass_covered) : float3(0.0, 0.0, 0.0));
        rough = g_glass_pass ? max(rough, g_glass_film.a) : rough;
        metal = 0.0;
    }
    if (lighting_view) {
        base = k_lighting_albedo;
        metal = 0.0;
        emissive = float3(0.0, 0.0, 0.0);
    }
    // A leaf made of triangles of its own (two-sided, with `canopy`) is shaded cheaply, for a
    // crown's every pixel holds several: its shadow is looked up once, on its side towards the
    // sun (that serves its lit face, or the sun through it where it faces away), and without the
    // soft edge, which costs the most where shadows are all edge and shows the least on things a
    // hand wide. (A crown as one closed mesh with `canopy` is not this: it keeps its soft shadows.)
    // GPU foliage's blades (k_material_blades: grass and the like, a field of them) likewise.
    // (But a blade, the own surface of a pixel, keeps the soft edge: a field is ground-sized, and a
    // hard edge on the grass beside the ground's soft one is the sharp and blurred mix seen as wrong.)
    const bool blade = (material_flags & k_material_blades) != 0u && !lobes.hair;
    const bool leaf = ((canopy > 0.0 && (material_flags & k_material_two_sided) != 0u) || blade) && !lobes.hair;
    const bool leaf_away = leaf && dot(surface_n, f.sun_direction.xyz) < 0.0;
    // (Hair cards are lit from either side: shadowed on the sun's.)
    const float3 sun_side = lobes.hair ? hair_shadow_side(surface_n, f.sun_direction.xyz)
                                       : leaf_away ? -surface_n : surface_n;
    // (Nor the soft edge for an edge pixel's other surfaces, a share of a pixel each: in a wood,
    // where most pixels are edges and most shadows are edge, they cost as much again.)
    // (Unless it is the own surface going on, SunLent: then the own surface's answer is its.)
    const bool same_face = !own && screen && !leaf && !lobes.hair && sun_lent.on && dot(surface_n, sun_lent.n) > k_same_face &&
                           abs(dot(world - sun_lent.world, sun_lent.n)) <= k_same_face_pixels * pixel_size;
    // Skin slanted far from the sun takes more depth slack: lit past where the sun leaves it
    // (its light wraps, and spreads under it), a slant the usual slack runs out on shades it
    // in streaks a shadow texel wide and stretched along the slant, and a giant's sharp
    // shadows show them (at a hundred times a person's size, teeth a metre apart under her
    // breasts, the owner's PC, 2026-12-12). By the instance's size, from the usual 4 at three
    // times a person's to 16 at thirty and over: a person keeps the usual slack, and with it
    // thin shadows where the sun grazes (fingers on a cheek, an arm against the side).
    const float skin_grows = saturate(log2(max(s.scale, 1.0) / 3.0) / log2(10.0));
    const float steepest = (material_flags & k_material_skin) != 0u ? lerp(4.0, 16.0, skin_grows) : 4.0;
    float sun = sun_lent.sun;
    float3 shadow_seen = sun_lent.seen;
    float from_behind_sun = 1.0; // (the sun's share through a thin surface from behind)
    if (g_lean && own) {
        // (The own surface's from its pass, cs_sun: shading holds no lookup of its own.)
        if (!shadow_view_on) {
            const float2 found = sun_from_pass(extras, pixel);
            sun = found.x;
            from_behind_sun = found.y;
        } else {
            sun = 1.0;
            shadow_seen = shadow_seen_from_pass(extras, pixel);
        }
    } else {
        // (An edge pixel's other surfaces, a share of a pixel each: 4 taps, not 16. Under trees most
        // pixels are edges: the owner's PC at 4K, 2026-12-12, multisampling a third of the shading pass.)
        // The side towards the sun, then through a thin surface from behind (where its light is
        // used, below): one soft lookup in the shader, gone round twice. Each copy of it is about a
        // tenth of the whole, and with three the software GPU the tests draw on lost its
        // device (0x887A0005) over a mirror's shading.
        const bool through_thin = translucency > 0.0 && !leaf && !lobes.hair && dot(n, f.sun_direction.xyz) < 0.0;
        [loop] for (uint side = same_face ? 1u : 0u; side < (through_thin ? 2u : 1u); ++side) {
            const bool behind = side == 1u;
            const float seen = sun_visibility(extras.shadows, s.shadow_world, behind ? -surface_n : sun_side,
                                              f.sun_direction.xyz, pixel_size * shown_pixels(f),
                                              (behind || !leaf || blade) && own && !g_glass_pass,
                                              (own || (lobes.hair && !behind && !g_lean)) && !g_glass_pass, steepest);
            // (Glass, g_glass_pass: its glints and film need no soft edge: the 4 taps.)
            if (behind) {
                from_behind_sun = seen;
            } else {
                sun = seen;
                shadow_seen = shadow_seen_now(f); // (this lookup's)
            }
        }
    }
    if (own) {
        sun_lent.n = surface_n;
        sun_lent.world = world;
        sun_lent.sun = sun;
        sun_lent.seen = shadow_seen;
        sun_lent.on = !leaf && !lobes.hair;
    }
    if (sun > 0.0) {
        sun *= hair_shade(extras, f.sun_direction.xyz, world); // a head's own hair on its face, on the ground
    }
    float clouds = 1.0;
    if (sky_on) {
        clouds = cloud_shadow(sky, world);
        sun *= clouds;
    }
    // The far field's shadows (shadows part 3): past far_start the small things the voxel world
    // stands in for are in no shadow page (they are not drawn), so what is drawn there, the
    // ground beside a far wood, looks to their voxels for them: one march towards the sun,
    // seeing stand-in voxels alone. Only for pixels the sun still reaches (not under cloud,
    // in a page's shadow or at night), from far_start out to three times that (where it has
    // faded to nothing: voxels are 64 m and more by then), and none where no level has a
    // stand-in.
    const float far_shade = float(extras.far_on >> 8) * (1.0 / 255.0);
    const float far_end = extras.far_start * 3.0;
    const float away2 = dot(world, world);
    if (lit_path && far_shade > 0.0 && sun > 0.02 && dot(sun_side, f.sun_direction.xyz) > 0.0 &&
        away2 > extras.far_start * extras.far_start && away2 < far_end * far_end) {
        const float3 l = f.sun_direction.xyz;
        // (A stand-in still drawn as a mesh there does not shade itself with its own voxels.)
        const float4 own_voxels = !s.always_mesh && s.radius <= extras.far_radius ? float4(s.center, s.radius)
                                                                                  : float4(0.0, 0.0, 0.0, -1.0);
        // As far as the tallest stand-in's shadow goes with the sun this high (and half as
        // much again for ground rising towards it), six of its radius at most (the sun 20
        // degrees up; lower, far shadows end there).
        float reach = min(extras.far_radius * 6.0, extras.far_radius * 3.0 / max(l.y, 0.17));
        reach = max(reach, 1.0);
        // Things within two radii past far_start may still be drawn (one whose sphere
        // crosses it is), with a shadow in the pages: their voxels must not shade twice. So
        // the ray leaves out its part inside that sphere round the camera.
        const float drawn = extras.far_start + 2.0 * extras.far_radius;
        const float along = dot(world, l);
        const float outside = away2 - drawn * drawn;
        const float root = along * along - outside;
        float begin = 0.0;
        if (root > 0.0) {
            if (outside < 0.0) {
                begin = sqrt(root) - along; // from inside it: where the ray leaves
            } else if (along < 0.0) {
                reach = min(reach, -along - sqrt(root)); // towards it: up to where it enters
            }
        }
        // The level to begin on: the one before the first whose window can hold the pixel
        // (the march finds the right one from there; from 0 it would look at each on the way).
        ByteAddressBuffer far_levels = read_buffer(w.levels);
        const float half_window = load_level(far_levels, w.levels_offset, 0).brick_size * float(w.bricks_per_axis) * 0.5;
        const float widest = max(abs(world.x), max(abs(world.y), abs(world.z)));
        const uint begin_level = uint(clamp(floor(log2(max(widest / max(half_window, 1e-6), 1.0))), 0.0, 31.0));
        float shade_t = 0.0;
        float shade_voxel = 0.0;
        uint shade_packed = 0u;
        uint shade_at = 0u;
        if (begin < reach &&
            march_voxels_sized(w, world, l, begin_level, begin, reach, own_voxels, float4(0.0, 0.0, 0.0, 0.0), shade_t,
                               shade_packed, shade_at, shade_voxel)) {
            // A voxel is larger than what it stands for, and so is its shadow: not full, and
            // less the coarser the voxel (a lone tree's 64 m voxel is not a 64 m tree); less
            // where the voxel is smaller than the pixel's footprint on the ground, which
            // would else flicker between lit and shaded as the camera moves; fading along
            // its length, and towards far_end.
            const float footprint = pixel_size / max(dot(surface_n, -view_dir), 0.05);
            const float amount = far_shade * saturate(k_far_shade_voxel / max(shade_voxel, 1e-3)) *
                                 saturate(shade_voxel / max(footprint, 1e-6)) *
                                 (1.0 - smoothstep(0.5 * reach, reach, shade_t)) *
                                 saturate((far_end - sqrt(away2)) / max(extras.far_start, 1e-3));
            sun *= 1.0 - amount;
        }
    }
    // The ground layers' occlusion images shade the sun too where it comes in low over a hollow
    // (micro shadows from occlusion: Chan 2018), most of the way: the scan's stones cast no shadow
    // of their own past the relief by the camera. With contact shadows the darker of the two (both
    // know the same stones where relief is built).
    float small_shadow = 1.0;
    if (layer_occlusion < 1.0 && sun > 0.0) {
        const float aperture = 2.0 * layer_occlusion * layer_occlusion;
        small_shadow = lerp(1.0, saturate(saturate(dot(n, f.sun_direction.xyz)) + aperture - 1.0), k_micro_shadow);
    }
    // (Not on a laid mesh: contact shadows are found in the drawn depth, and a road's is raised
    // toward the eye by more the further it is, so seen low along it the road shadowed itself in
    // a dark stippled streak. The sun's own shadows still fall on it.)
    if (screen && !s.laid && extras.contact_on != 0u && sun > 0.0 && dot(surface_n, f.sun_direction.xyz) > 0.0) {
        small_shadow = min(small_shadow, read_texture_float(extras.contact).Load(int3(int2(pixel), 0)));
    }
    sun *= small_shadow * decal_sun;
    // The grass's shade (foliage.h): the sun and sky through the blades over this point.
    const float2 grass = grass_through(extras, world, f.sun_direction.y);
    sun *= grass.x * far_grass_light;
    // A leaf facing away from the sun: none of it on this face, whatever the crown's bent normal
    // says (the lookup was on its other side); what was found there shines through it below.
    const float leaf_shine = sun;
    if (leaf_away) {
        sun = 0.0;
    }
    float4 bounce = float4(0.0, 0.0, 0.0, 0.0);
    // (Glass, g_glass_pass: no colour to light but its wear's faint film, and its reflections the
    // voxel cone's at full weight, which knows the sky hidden as well as the bounce light would:
    // none looked up. Frosted or worn glass past the cone's fade, and glass under frost or snow by as
    // much as it is covered (g_glass_matte: its cone fades out there), still needs the place's light,
    // to dim the sky on its film: the nearest lit voxels', without a solid surface's search along its
    // edges (`beside`), which a film a hair thick has no use for. Cheaper stand-ins looked wrong: one
    // wide cone out of the pane lit it by the ground alone, and the frame's bounce light behind the
    // pane by the room behind a window seen from the street.)
    const bool cone_all = (extras.reflect_on & 1u) != 0u && dry_rough <= k_voxel_reflection_rough - k_reflection_fade;
    const float film_light = g_glass_pass ? max(cone_all ? 0.0 : 1.0, saturate(g_glass_matte * k_glass_matte_fade)) : 0.0;
    if (extras.gi_on != 0 && g_glass_pass) {
        if (film_light > 0.0) {
            // (Under frost or snow from its own pass at half size, cs_bounce_glass.)
            bounce.w = -1.0;
            if ((extras.bounce_on & 2u) != 0u && g_glass_matte > 0.0) {
                bounce = read_texture(extras.bounce).Load(int3(int2(pixel), 0));
            }
            if (bounce.w < 0.0) {
                bounce = voxel_bounce(w, write_buffer(extras.gi_light), f, world, surface_n, false, false);
            }
            bounce.w *= film_light;
        }
    } else if (extras.gi_on != 0 && !g_glass_pass) {
        // (One leaf's bounce light does for the others in its pixel: it changes over metres,
        // and the leaves of a crown are lit as one rounded mass.)
        // (Nor the own surface's for an edge pixel's others, a share of a pixel each: bounce light
        // changes over metres, and a wrong share at a silhouette is a pixel's quarter of it.)
        if (!own && lendable) {
            bounce = lent;
        } else if (own && g_bounce_pass && extras.bounce_on != 0u) {
            bounce = read_texture(extras.bounce).Load(int3(int2(pixel), 0));
        } else {
            bounce = voxel_bounce(w, write_buffer(extras.gi_light), f, world, surface_n, !leaf && !lobes.hair, s.flat_faced);
        }
    }
    if (own) {
        lent = bounce;
        lendable = extras.gi_on != 0;
    }
    // Reflections: the voxel cone along the mirror direction, and the
    // screen's weight for reflect.slang.
    float4 cone = float4(0.0, 0.0, 0.0, 0.0);
    float cone_weight = 0.0;
    // A mirror first: how much of this surface's reflection is the mirrored
    // view's image (every surface of the pixel: an edge against a mirror
    // must not show a seam).
    float planar = 0.0;
    if (extras.planar_on == 1u && !lobes.hair) {
        const float off = dot(extras.planar_plane.xyz, world) + extras.planar_plane.w;
        const float3 q = world - extras.planar_center.xyz;
        const float2 on = float2(dot(q, extras.planar_across.xyz), dot(q, extras.planar_up.xyz));
        if (all(abs(on) <= float2(1.0, 1.0))) {
            // (Glass by its own smoothness, not its wear's film: under a fingerprint or a dried spot the
            // image gave way to the voxel cone's blocky copy, a coloured blotch each. Frost and snow
            // take the image away as they do the cone.)
            const float shown_rough = g_glass_pass ? unglazed : rough;
            const float bare = g_glass_pass ? saturate(1.0 - g_glass_matte * k_glass_matte_fade) : 1.0;
            planar = extras.planar_fade * bare * saturate((k_planar_rough - shown_rough) / k_planar_fade) *
                     saturate(2.0 - abs(off) / k_planar_reach) *
                     saturate((dot(surface_n, extras.planar_plane.xyz) - 0.99) * 200.0);
        }
    }
    const bool soft_reflections = (material_flags & k_material_soft_reflections) != 0u;
    if (own && (extras.reflect_on & 1u) != 0u && planar < 0.999) {
        // (Not for hair cards: a card's mirror direction says nothing of
        // strands; the hemisphere's light does for them.)
        cone_weight = lobes.hair ? 0.0 : saturate((k_voxel_reflection_rough - dry_rough) / k_reflection_fade);
        if (g_glass_pass) cone_weight *= saturate(1.0 - g_glass_matte * k_glass_matte_fade);
        if (cone_weight > 0.0) {
            const float roughness = clamp(dry_rough, 0.045, 1.0);
            const float3 r = reflect(-safe_normalize(-from_eye, n), n);
            VoxelWorld all_voxels = w;
            all_voxels.stand_ins = fallen_leaves(f.bare.x); // everything reflects, not only the far field's stand-ins
            g_smooth_reflections = (extras.reflect_on & 8u) != 0u && !soft_reflections &&
                                   !(g_glass_pass && g_glass_fresnel < k_glass_smooth_fresnel);
            cone = trace_reflection(all_voxels, write_buffer(extras.gi_light), f, world, surface_n, r,
                                    soft_reflections ? 0.577 : clamp(roughness * roughness, 0.03, 0.577));
        }
    }
    if (planar > 0.0) {
        // The frame's pixel, flipped left to right, in the mirror's image
        // (which may be smaller than the frame: filtered).
        const float2 uv = float2(1.0 - position.x / f.width, position.y / f.height);
        const float4 image = read_texture(extras.planar).SampleLevel(get_sampler(k_sampler_linear_clamp), uv, 0.0);
        // (A flat background, shown as it is: taken back to light.)
        const float3 light = min(image.a > 0.5 ? image.rgb : image.rgb / max(f.exposure, 1e-6),
                                 float3(60000.0, 60000.0, 60000.0));
        cone = lerp(cone * cone_weight, float4(light, 1.0), planar);
        cone_weight = 1.0;
    }
    float3 spec_weight;
    float3 spec_light;
    float3 bend = float3(0.0, 0.0, 0.0);
    // (The darker of the screen's occlusion and the ground layers' images: where relief stands both
    // know the same hollows between the stones, and their product would count them twice.)
    float screen_ao = 1.0;
    if (screen && extras.ao_on != 0u) {
        ambient_occlusion(extras, f, pixel, world, surface_n, screen_ao, bend);
    }
    occlusion *= min(screen_ao, layer_occlusion) * grass.y * far_grass_light;
    float3 bounced = float3(0.0, 0.0, 0.0);
    if (screen && extras.occlusion_on != 0u) {
        // Characters near: the light their bodies shut out, and give back.
        const float4 c = read_texture(extras.occlusion).Load(int3(int2(pixel), 0));
        bounced = c.rgb * occlusion;
        occlusion *= c.a;
    }
    if (lobes.on) {
        // Skin's highlight: weaker than plastic's face on, and no bright glaze along its edges
        // unless it is wet (rain's film leaves it rougher than k_skin_dry_rough) or as smooth.
        lobes.f0 = k_skin_f0 * lerp(skin_shine, 1.0, saturate(film)); // (less in its pores; water fills them)
        lobes.f90 = lerp(skin_shine * lerp(1.0, k_skin_f90, smoothstep(k_skin_wet_rough, k_skin_dry_rough, rough)), 1.0, saturate(film));
    }
    float3 diffuse_sun;
    float3 diffuse_lamps;
    float3 color = shade(extras, f, world, n, base, rough, metal, emissive, variance, sun, bounce, cone, cone_weight,
                         occlusion, bend, bounced, lobes, spec_weight, spec_light, diffuse_sun);
    color += local_lighting(extras, f, position.xy, world, s.shadow_world, n, surface_n, base, rough, metal, variance, lobes,
                            skin_through, diffuse_lamps);
    if (skin_through.x > 0.0 && clouds > 0.0 && dot(n, f.sun_direction.xyz) < 0.3 &&
        any(f.sun_light.rgb > float3(0.0, 0.0, 0.0))) {
        // The sun through skin's thin parts (dimmed by the clouds; the
        // pages say how much is in the way, the skin's own and any other).
        const float thickness = sun_thickness(extras.shadows, s.shadow_world, surface_n, pixel_size * shown_pixels(f));
        const float3 t = through_skin(base * (1.0 - saturate(metal)), n, f.sun_direction.xyz, f.sun_light.rgb,
                                      thickness, skin_through) *
                         (skin_through.x * clouds);
        color += t;
        diffuse_sun += t;
    }
    // Skin's spread light, left out here (added back spread, past the fog:
    // dimmed by the fog's average over the channels, and not by falling
    // rain or snow drawn over it; small at the distances skin shows).
    const float3 spread_light = (diffuse_sun + diffuse_lamps) * scatter_strength;
    color -= spread_light;
    // The light's parts alone (debug views; skin's spread light is left out of them).
    const float3 mirrored = max(color + spread_light - diffuse_sun - diffuse_lamps - emissive, float3(0.0, 0.0, 0.0));
    if (f.debug_view == k_view_diffuse) {
        color -= mirrored;
    } else if (f.debug_view == k_view_specular) {
        color = mirrored;
    }
    if (translucency > 0.0 && !lobes.hair) { // (hair cards have their backlight)
        // Thin surfaces lit from behind: the sun through them, tinted by
        // their colour, shadowed as the side facing it (the leaf itself
        // does not shade its own back).
        // (A leaf by its own face, not the crown's bent normal: its one lookup was on that side.)
        const float back = leaf ? (leaf_away ? saturate(-dot(surface_n, f.sun_direction.xyz)) : 0.0)
                                : saturate(-dot(n, f.sun_direction.xyz));
        if (back > 0.0) {
            const float shine = leaf ? leaf_shine : from_behind_sun * clouds;
            // (Its own tint where it has one, else its colour as shaded.)
            // (A tint of its own turns with the year as its face does.)
            float3 through = through_of(glow, textured, base);
            if (turns && glow.tinted) {
                through = season_color(through, f.season.xy, season_tone, season_when(season_tone), (material_flags & k_material_season_grass) != 0u);
            }
            color += through * ((1.0 - saturate(metal)) * translucency * back * shine / k_pi) * f.sun_light.rgb;
        }
    }
    if (f.debug_view == k_view_bounce) {
        color = k_lighting_albedo * bounce.rgb * bounce.w;
    }
    // (Glass, g_glass_pass: its light as it leaves it; ps_glass lays the air before it over that and
    // what shows through at once. The shadow views: as written.)
    air.sky = sky_on && !g_glass_pass && !shadow_view_on;
    air.dust = !g_glass_pass && !shadow_view_on;
    air.distance = eye_distance;
    Shaded o = lit_unclamped(color);
    if (shadow_view_on) {
        o.radiance = float4(shadow_seen, 0.0); // (as written: no exposure, bloom or tone curve)
    }
    // (The highlights' and the bounce light's views show those alone.)
    if (scatter_strength > 0.0 && !shadow_view_on && f.debug_view != k_view_specular && f.debug_view != k_view_bounce) {
        o.skin_color = skin_color_after(base * (1.0 - saturate(metal)));
        o.subsurface = float4(spread_light / o.skin_color, scatter);
    }
    const float screen_weight =
        (extras.reflect_on & 2u) != 0u && !lobes.hair && !blade && !leaf && !soft_reflections // (blades and leaves: wet ones show no images, a ray each a pixel)
            ? ((extras.reflect_on & 4u) != 0u ? saturate((k_glossy_reflection_rough - rough) / k_glossy_reflection_fade)
                                              : saturate((k_screen_reflection_rough - rough) / k_reflection_fade)) *
                  (1.0 - planar) // (a mirror has its image)
            : 0.0;
    // (Under a fiftieth it is not worth a ray: rough plastics and stone seen face on.)
    // (The diffuse and bounce views: no reflections added after.)
    air.screen = f.debug_view == k_view_diffuse || f.debug_view == k_view_bounce || shadow_view_on ? float3(0.0, 0.0, 0.0) : spec_weight * screen_weight;
    o.gloss = uint2(0u, pack_gloss_normal(n, rough)); // (shade_surface: its share)
    o.reflected = shadow_view_on ? float4(0.0, 0.0, 0.0, 0.0) : float4(min(spec_light, float3(60000.0, 60000.0, 60000.0)), 0.0);
    return o;
}

// The same with the clouds, fog, drops and dust before it.
Shaded shade_surface(Frame f, Extras extras, float4 position, uint2 vis, Hit s, float normal_change, bool spread,
                     bool own, bool screen, inout float4 lent, inout bool lendable, inout SunLent sun_lent) {
    AirBefore air;
    Sky sky;
    float3 view_dir;
    Shaded o = shade_bare(f, extras, position, vis, s, normal_change, spread, own, screen, lent, lendable, sun_lent, air, sky, view_dir);
    float through = 1.0; // of the reflection, which reflect.slang adds over the fog and clouds
    if (air.sky) {
        o.radiance.rgb = under_sky_lit(sky, extras, f, o.radiance.rgb, view_dir, air.distance, uint2(position.xy), through);
    }
    if (air.dust) {
        o.radiance.rgb = apply_dust(extras, f, o.radiance.rgb, view_dir, air.distance, through);
    }
    g_near_weight *= through; // (the near light is added after: as dimmed by the air as the rest)
    if (o.radiance.a > 0.5) { // (a lit surface or the sky: what a half float holds; plain colours as they are)
        o.radiance.rgb = min(o.radiance.rgb, float3(60000.0, 60000.0, 60000.0));
    }
    o.subsurface.rgb = min(o.subsurface.rgb * through, float3(60000.0, 60000.0, 60000.0));
    const float3 screen_part = saturate(air.screen * through);
    const uint3 q = max(screen_part.x, max(screen_part.y, screen_part.z)) < 0.02 ? uint3(0u, 0u, 0u) : uint3(round(screen_part * 1023.0));
    o.gloss.x |= q.x | (q.y << 10) | (q.z << 20);
    return o;
}

// Multisampling (samples.slang): the surfaces of a pixel mixed by their
// shares of it. Lit ones are weighed as they will show (each by 1 over 1 +
// its exposed brightness), so a bright surface with one sample of four
// does not swamp the pixel and leave the edge as jagged as it was. Where
// something in the pixel is far brighter than white (a lamp, the sun's
// glint) that gives way to the plain mean by shares: such a pixel shows
// white either way, and bloom, which reads this light before tone mapping,
// must get all of a small bright thing's light wherever it sits in the
// pixel, or its glow would come and go as the camera moves.
struct Mixed {
    float3 lit;       // the light, weighed as it shows
    float lit_weight;
    float3 sum;       // the light, by share
    float lit_share;  // of the pixel
    float brightest;  // the brightest lit surface, exposed
    float3 plain;     // colours shown as they are (background, debug views), by share
};
// (A bright sky behind dark crowns, a few times white, stays weighed as it shows.)
static const float k_mix_bright_from = 8.0;  // exposed brightness from which the plain mean comes in
static const float k_mix_bright_span = 24.0; // and over which it takes over

// The weight this call gave the surface among the lit ones (0: not lit).
// The edge pass's buffer (gpu::ResolveExtras::edges, gpu_layout.h's k_edge_*).
static const uint k_edge_header = 32u;
static const uint k_edge_most_now = 8u; // others a pixel lists at most this frame: 3, or 1 where there were too many
static const uint k_edge_most_used = 16u; // (as this frame's list was made: k_edge_most_now is the next one's once cs_edge_args ran)
static const uint k_edge_wanted = 12u;  // how many there were to list where that is 1
static const uint k_edge_none = 0xFFFFFFFFu;
static const uint k_edge_row = 1024u; // groups across cs_edges' dispatch (65,535 on an axis are the most: 4 million surfaces)
uint edge_list_at(Extras e) { return k_edge_header + e.edge_width * e.edge_height * 4u; }
uint edge_light_at(Extras e) { return edge_list_at(e) + e.edge_room * 4u; }
// A surface's light as kept, in 8 bytes: rgb as halves (clamped to a half's largest), and
// radiance's a (0 or 1: mix_in's lit or plain) in the last half's place.
static const uint k_edge_light_bytes = 8u;
uint2 edge_word(float4 radiance) {
    const float3 c = min(max(radiance.rgb, 0.0), 65504.0);
    return uint2(f32tof16(c.r) | (f32tof16(c.g) << 16u), f32tof16(c.b) | (radiance.a > 0.5 ? 0x10000u : 0u));
}
float4 edge_light(uint2 word) {
    return float4(f16tof32(word.x & 0xFFFFu), f16tof32(word.x >> 16u), f16tof32(word.y & 0xFFFFu),
                  (word.y >> 16u) != 0u ? 1.0 : 0.0);
}

float mix_in(inout Mixed m, Frame f, float4 radiance, float share) {
    if (radiance.a > 0.5) {
        const float exposed = luminance(radiance.rgb) * max(f.exposure, 0.0);
        const float w = share / (1.0 + exposed);
        m.lit += radiance.rgb * w;
        m.lit_weight += w;
        m.sum += radiance.rgb * share;
        m.lit_share += share;
        m.brightest = max(m.brightest, exposed);
        return w;
    }
    m.plain += radiance.rgb * share;
    return 0.0;
}

// `people`: skin, eyes and hair cards too (ps_people and its kin), or a shader without them, for a
// part of the screen that shows none.
Shaded shade_pixel_turns(float4 position, bool spread, bool people) {
    g_no_people = !people;
    g_bounce_pass = true;
    const uint2 pixel = uint2(position.xy);
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
    const Frame f = load_frame(push.frame, push.frame_offset);
    const Extras extras = of_view(load_extras(push.extras, push.extras_offset));
    Hit s = no_hit();
    if (vis.x != 0u) {
        s = surface_at(f, extras, position, vis);
        s.shading_n = skin_detail(extras, s, skin_wrinkle_normal(extras, s, bent_normal(road_image(extras, s), false)), false, s.detail_variance);
    }
    // Every pixel of the quad reaches this, drawn or not. The shading
    // normal's change: a normal map's bumps widen the highlight too.
    const float variance = normal_variance(s.shading_n, s.instance);
    // Multisampling: the pixel's other surfaces (0: one surface over the
    // whole pixel, or no multisampling).
    uint groups = 0u;
    if (extras.sample_groups != k_no_texture) {
        groups = read_texture_uint(extras.sample_groups).Load(int3(int2(pixel), 0));
    }
    // The pixel's own surface. An edge's others that samples.slang listed (the ones with the most
    // samples first, as many as RenderSettings::multisampling_surfaces allows) are shaded in a pass
    // of their own before this (cs_edges), each along one of its samples, and share the pixel as
    // their samples stand to each other: only mixed in here. (Shaded here too, in a loop, they
    // took an eighth of this shader and kept it at the size it may have, cmake/embed_file.cmake.)
    // (The own surface's skin light is set aside to spread on an edge too, whole, its share
    // of the pixel in the radiance's alpha for subsurface.slang; the others' stays where it
    // lands. Left where it landed, the pixels along the rim of a backlit ear, unlit
    // themselves, drew a dotted black line through the light spread round them.)
    float4 lent = float4(0.0, 0.0, 0.0, 0.0);
    bool lendable = false;
    SunLent sun_lent = no_sun_lent();
    g_near_weight = float3(0.0, 0.0, 0.0);
    Shaded o = shade_surface(f, extras, position, vis, s, variance, spread, true, true, lent, lendable, sun_lent);
    g_near_own = g_near_weight;
    if (groups == 0u || extras.edge_on == 0u) {
        return o;
    }
    ByteAddressBuffer edges = read_buffer(extras.edges);
    const uint edge_at = edges.Load(k_edge_header + (pixel.y * extras.edge_width + pixel.x) * 4u);
    if (edge_at == k_edge_none) {
        return o; // (no room for its others, even with one a pixel: jagged there)
    }
    const uint most = edges.Load(k_edge_most_used);
    uint others = 0u;
    uint listed = group_own_samples(groups); // samples of the surfaces shaded
    [unroll] for (uint k = 0u; k < 3u; ++k) {
        const uint samples_of = k < most ? group_samples(groups, k) : 0u;
        others += samples_of != 0u ? 1u : 0u;
        listed += samples_of;
    }
    Mixed m;
    m.lit = float3(0.0, 0.0, 0.0);
    m.lit_weight = 0.0;
    m.sum = float3(0.0, 0.0, 0.0);
    m.lit_share = 0.0;
    m.brightest = 0.0;
    m.plain = float3(0.0, 0.0, 0.0);
    // (With what it set aside: it counts by all its light.)
    const float own_share = float(group_own_samples(groups)) / float(max(listed, 1u));
    const float own_weight =
        mix_in(m, f, float4(o.radiance.rgb + o.subsurface.rgb * o.skin_color, o.radiance.a), own_share);
    const uint light_at = edge_light_at(extras);
    [loop] for (uint g = 0u; g < others; ++g) {
        mix_in(m, f, edge_light(edges.Load2(light_at + (edge_at + g) * k_edge_light_bytes)), float(group_samples(groups, g)) / float(listed));
    }
    const float plainly = saturate((m.brightest - k_mix_bright_from) / k_mix_bright_span);
    float3 light = float3(0.0, 0.0, 0.0);
    if (m.lit_weight > 0.0) {
        light = lerp(m.lit / m.lit_weight, m.sum / max(m.lit_share, 1.0e-6), plainly);
    }
    if (m.lit_share >= 0.999) {
        // The own surface's part of the whole: its screen reflection, which
        // reflect.slang adds, counts for as much.
        const float part = lerp(own_weight / max(m.lit_weight, 1.0e-6), own_share, plainly);
        // (Its light set aside comes back spread, times its part: over a half in the alpha, lit
        // still. 1 where nothing was set aside.)
        o.radiance = float4(max(light - o.subsurface.rgb * o.skin_color * part, float3(0.0, 0.0, 0.0)),
                            o.subsurface.a > 0.0 ? 0.5 + 0.5 * saturate(part) : 1.0);
        const uint3 q = uint3(round(float3(o.gloss.x & 1023u, (o.gloss.x >> 10u) & 1023u, (o.gloss.x >> 20u) & 1023u) * part));
        o.gloss.x = q.x | (q.y << 10u) | (q.z << 20u);
        return o;
    }
    // Some of it shown as it is: the lit part exposed and tone mapped
    // here, and the pixel left alone by what follows.
    const float3 exposed = light * f.exposure;
    return plain_output(m.plain + tone_map_screen(f, exposed) * m.lit_share);
}

// shade_pixel_turns, and for the near light (extras.near_on) the pixel's
// own surface's diffuse colour left for ambient light: none where the pixel
// is shown as it is (the background, debug views, a part tone mapped here).
Shaded shade_pixel(float4 position, bool spread, bool people) {
    g_near_own = float3(0.0, 0.0, 0.0);
    const Shaded o = shade_pixel_turns(position, spread, people);
    const Extras extras = of_view(load_extras(push.extras, push.extras_offset));
    if (extras.near_on != 0u) {
        const float3 weight = o.radiance.a > 0.0 ? saturate(g_near_own) : float3(0.0, 0.0, 0.0);
        write_texture(extras.near_albedo)[uint2(position.xy)] = float4(weight, 1.0);
    }
    return o;
}

struct Output {
    float4 radiance : SV_Target0;
    uint2 gloss : SV_Target1;
    float4 reflected : SV_Target2;
};

// With screen reflections: the three targets for reflect.slang to finish.
Output shade_all(float4 position, bool people) {
    g_lean = true;
    const Shaded s = shade_pixel(position, false, people);
    Output o;
    o.radiance = s.radiance;
    o.gloss = s.gloss;
    o.reflected = s.reflected;
    return o;
}

// The screen is shared out between two shaders by its squares (ScreenCells): ps_people and its kin where
// skin, eyes or hair cards may be, and for all the rest, most of a frame, ps_main and its kin, which
// hold none of that. Each pixel is shaded once.
[shader("pixel")]
Output ps_main(float4 position : SV_Position) { return shade_all(position, false); }
[shader("pixel")]
Output ps_people(float4 position : SV_Position) { return shade_all(position, true); }

// Without: the light alone, for post.slang.
[shader("pixel")]
float4 ps_direct(float4 position : SV_Position) : SV_Target {
    g_lean = true;
    return shade_pixel(position, false, false).radiance;
}
[shader("pixel")]
float4 ps_people_direct(float4 position : SV_Position) : SV_Target {
    g_lean = true;
    return shade_pixel(position, false, true).radiance;
}

// With skin spreading its light (subsurface.slang): the same, and the
// skin's light to spread.
struct OutputSpread {
    float4 radiance : SV_Target0;
    uint2 gloss : SV_Target1;
    float4 reflected : SV_Target2;
    float4 subsurface : SV_Target3;
    float4 skin_color : SV_Target4;
};

OutputSpread shade_spread(float4 position, bool people) {
    g_lean = true;
    const Shaded s = shade_pixel(position, true, people);
    OutputSpread o;
    o.radiance = s.radiance;
    o.gloss = s.gloss;
    o.reflected = s.reflected;
    o.subsurface = s.subsurface;
    o.skin_color = float4(s.skin_color, 1.0);
    return o;
}
[shader("pixel")]
OutputSpread ps_spread(float4 position : SV_Position) { return shade_spread(position, false); }
[shader("pixel")]
OutputSpread ps_people_spread(float4 position : SV_Position) { return shade_spread(position, true); }

struct DirectSpread {
    float4 radiance : SV_Target0;
    float4 subsurface : SV_Target1;
    float4 skin_color : SV_Target2;
};

DirectSpread shade_direct_spread(float4 position, bool people) {
    g_lean = true;
    const Shaded s = shade_pixel(position, true, people);
    DirectSpread o;
    o.radiance = s.radiance;
    o.subsurface = s.subsurface;
    o.skin_color = float4(s.skin_color, 1.0);
    return o;
}
[shader("pixel")]
DirectSpread ps_direct_spread(float4 position : SV_Position) { return shade_direct_spread(position, false); }
[shader("pixel")]
DirectSpread ps_people_direct_spread(float4 position : SV_Position) { return shade_direct_spread(position, true); }

// --- Glass's wear (gpu::MaterialGrime::glass_wear; ps_glass alone) ---------

// Prints and spots each lie in a cell of their own (one at most a cell), their middles kept to the
// cell's middle 40 % so they never cross into the next: no neighbour is read.
static const float k_print_cell = 0.07;  // metres
static const float k_spot_cell = 0.012;
static const float k_grain_cell = 0.0015; // metres: a grain of dust's cell on glass
static const float k_ridge = 0.00045;    // metres between a print's ridges
static const float k_held = 0.6;         // metres: under this bounding radius it is held (a cup), prints many

struct GlassWear {
    float3 film; // its lit colour (shade_surface's base where it is)
    float rough; // the roughness its reflections take there at the least
    float dim;   // the share of what shows through it that it takes
    float blur;  // the roughness what shows through takes there at the least
    float matte; // frost's and snow's cover (g_glass_matte)
};

// Four numbers (0 to 1) for a cell.
float4 wear_hash(int3 c, uint salt) {
    const uint k = (asuint(c.x) * 0x9E3779B1u) ^ (asuint(c.y) * 0x85EBCA77u) ^ (asuint(c.z) * 0xC2B2AE3Du) ^ (salt * 0x27D4EB2Fu);
    return float4(grime_mix(uint4(k, k + 0x68E31DA4u, k + 0xB5297A4Du, k + 0x1B56C4E9u)) >> 8u) * (1.0 / 16777216.0);
}

// `d` laid flat on the surface (its part along the normal `nl` taken out).
float3 across_surface(float3 d, float3 nl) { return d - dot(d, nl) * nl; }

// The wear on glass at `s` (its material's amounts; none where it has none or grime is off), laid in
// its instance's own space: metres along its own axes from its origin, worked out as a camera-relative
// difference so near glass keeps every hundredth of a millimetre, and moved by its copy's tone so copies
// of one thing differ. `footprint`: metres a pixel spans here; what is finer than that fades to its
// mean, so far off nothing sparkles.
// The weather on a pane, for its wear (ps_glass works it out where the sky is on; all 0 elsewhere):
// what the weather did to it standing in the open (world::Ground's rinsed, spotted, frost, each by
// how open it stands), drops on it (raining now, or left as it dries) and snow lying on it.
struct GlassWeather {
    float rinsed;
    float spotted;
    float frost;
    float drops;
    float snow;
};
GlassWeather no_glass_weather() {
    GlassWeather g;
    g.rinsed = 0.0;
    g.spotted = 0.0;
    g.frost = 0.0;
    g.drops = 0.0;
    g.snow = 0.0;
    return g;
}
static const float k_drop_cell = 0.006;   // metres: a raindrop's cell on glass
static const float k_trail_cell = 0.025;  // metres across a drop's trail's cell (and 12 times that down it)

// Frost's feathers: a tile of fern frost (src/frost_map.h, Extras::frost_map) laid flat on the glass.
static const float k_fern_tile = 0.3;           // metres the tile spans
static const float k_fern_texel = 0.3 / 1024.0; // metres a texel of its finest level (k_frost_map_size)

GlassWear glass_wear(Extras e, Hit s, float footprint, GlassWeather weather) {
    GlassWear w;
    w.film = float3(0.0, 0.0, 0.0);
    w.rough = 0.0;
    w.dim = 0.0;
    w.blur = 0.0;
    w.matte = 0.0;
    // (Drops and snow are the weather's own: on glass with grime off as well.)
    const uint bits = (e.grime_on & 1u) != 0u ? read_buffer(e.grime).Load(e.grime_offset + min(s.material, e.grime_count) * 32u + 24u) : 0u;
    const bool weathered = weather.spotted + weather.frost + weather.drops + weather.snow > 0.0;
    if (bits == 0u && !weathered) {
        return w;
    }
    float4 amount = float4(uint4(bits, bits >> 8u, bits >> 16u, bits >> 24u) & 255u) * (1.0 / 255.0);
    // Rain rinses dust off and some of the grease (fingerprints are mostly inside, held); its drops
    // dry to spots.
    amount.x *= 1.0 - 0.4 * weather.rinsed;
    amount.z *= 1.0 - 0.85 * weather.rinsed;
    amount.w = saturate(amount.w + weather.spotted);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + s.instance * k_instance_bytes);
    const float3 d = s.world - float3(inst.model[0].w, inst.model[1].w, inst.model[2].w);
    float3 q;
    float3 nl;
    float3 up;
    [unroll] for (uint k = 0u; k < 3u; ++k) {
        const float3 axis = float3(inst.model[0][k], inst.model[1][k], inst.model[2][k]);
        const float length_of = max(length(axis), 1e-6);
        q[k] = dot(d, axis) / length_of;
        nl[k] = dot(s.n, axis) / length_of;
        up[k] = axis.y / length_of;
    }
    nl = normalize(nl);
    q += float3(0.731, 0.377, 0.913) * (0.37 * float(s.copy_tone));
    const float3 wrap = float3(4096.0, 4096.0, 4096.0);
    // Smudges: soft patches wiped sideways (streaks longer across than up), the streaks fading far off.
    float smudge = 0.0;
    if (amount.x > 0.0) {
        const float fine = saturate(0.03 / max(footprint, 1e-6) - 0.5);
        const float big = grime_noise(q * 6.0, wrap, 11u);
        const float streak = grime_noise(q * float3(9.0, 40.0, 9.0), wrap, 12u);
        smudge = saturate((big * 0.6 + lerp(0.5, streak, fine) * 0.4 - (0.78 - 0.4 * amount.x)) * 5.0);
    }
    // Prints: an oval 1.7 to 2.3 cm long, ridged, pressed unevenly; past a few millimetres a pixel, a
    // faint even haze; past a centimetre, the share of the glass they cover.
    float print = 0.0;
    if (amount.y > 0.0) {
        const float chance = amount.y * (s.radius < k_held ? 0.9 : 0.2);
        const float spread = saturate(footprint / 0.006 - 0.5);
        if (spread < 1.0) {
            const int3 c = int3(floor(q / k_print_cell));
            const float4 h = wear_hash(c, 21u);
            const float3 to_print = q - (float3(c) + 0.3 + 0.4 * h.xyz) * k_print_cell;
            // (Only a print whose middle lies on the surface near here: on a curved or tilted one a
            // middle far off it along the normal would be drawn cut by its cell's walls.)
            if (h.w < chance && abs(dot(to_print, nl)) < 0.15 * k_print_cell) {
                const float4 g = wear_hash(c, 22u);
                const float3 off = across_surface(to_print, nl);
                const float3 lean = normalize(cross(nl, g.xyz - 0.5) + float3(1e-4, 2e-4, 3e-4));
                const float a = 0.0085 + 0.003 * g.w;
                const float b = 0.72 * a;
                const float along = dot(off, lean);
                const float r = sqrt((along / a) * (along / a) + dot(off - along * lean, off - along * lean) / (b * b));
                if (r < 1.0) {
                    const float wobble = (grime_noise(q * 900.0, wrap, 23u) - 0.5) * 2.0 * k_ridge;
                    const float ridge = 0.5 + 0.5 * cos((r * b + wobble) * (6.2831853 / k_ridge));
                    const float ridges = lerp(ridge, 0.5, saturate(footprint / k_ridge - 0.5));
                    const float pressed = smoothstep(0.25, 0.65, grime_noise(q * 220.0 + g.xyz * 50.0, wrap, 24u));
                    print = (1.0 - smoothstep(0.55, 1.0, r)) * (0.25 + 0.75 * pressed) * (0.3 + 0.7 * ridges);
                }
            }
        }
        print = lerp(print, chance * 0.03, spread);
    }
    // Dust: a dry film, grains of a millimetre or two up close, heaviest on faces turned up, patchy.
    float dust = 0.0;
    if (amount.z > 0.0) {
        // (Round grains, 0.3 to 0.7 mm across, in two cells of five of a 1.5 mm grid and anywhere in
        // their cell, over a faint film: one in every cell read as a printed grid of dots on the PC,
        // and a value noise cut at a level showed square blotches up close.)
        const float fine = saturate(0.0005 / max(footprint, 1e-6) - 0.5); // (gone before a pixel is a grain wide)
        float grain = 0.0;
        if (fine > 0.0) {
            const int3 c = int3(floor(q / k_grain_cell));
            const float4 h = wear_hash(c, 31u);
            const float3 to_grain = q - (float3(c) + 0.25 + 0.5 * h.xyz) * k_grain_cell;
            if (frac(h.w * 7.13 + h.x * 3.7) < 0.4 && abs(dot(to_grain, nl)) < 0.15 * k_grain_cell) {
                const float r = length(across_surface(to_grain, nl)) / (k_grain_cell * (0.1 + 0.13 * h.w));
                grain = 1.0 - smoothstep(0.5, 1.0, r);
            }
        }
        const float grains = lerp(0.6, 0.4 + 3.2 * grain, fine);
        dust = amount.z * (0.3 + 0.7 * saturate(s.n.y)) * (0.4 + grime_noise(q * 3.0, wrap, 32u)) * grains;
    }
    // Spots: dried drops, a chalky rim and a faint middle, 2.4 to 6.8 mm across.
    float spot = 0.0;
    if (amount.w > 0.0) {
        const float chance = amount.w * 0.45;
        const float spread = saturate(footprint / 0.004 - 0.5);
        if (spread < 1.0) {
            const int3 c = int3(floor(q / k_spot_cell));
            const float4 h = wear_hash(c, 41u);
            const float3 to_spot = q - (float3(c) + 0.3 + 0.4 * h.xyz) * k_spot_cell;
            if (h.w < chance && abs(dot(to_spot, nl)) < 0.15 * k_spot_cell) { // (as a print's)
                const float radius = 0.0012 + 0.0022 * wear_hash(c, 42u).x;
                const float at = length(across_surface(to_spot, nl));
                const float rim = 0.0004;
                const float sharp = max(smoothstep(radius - rim, radius - 0.3 * rim, at) * (1.0 - smoothstep(radius - 0.3 * rim, radius, at)),
                                        0.25 * (1.0 - smoothstep(0.9 * radius, radius, at)));
                spot = lerp(sharp, at < radius ? 0.35 : 0.0, saturate(footprint / rim - 0.5));
            }
        }
        spot = lerp(spot, chance * 0.04, spread);
    }
    // Drops: beads 1 to 4 mm, a bright glint high on each (the sky above in it) and what is behind
    // blurred and dimmed through it; raining hard, trails where drops ran down. Past a millimetre or
    // two a pixel, their share as a faint even blur.
    float bead = 0.0;
    float glint = 0.0;
    if (weather.drops > 0.0) {
        const float spread = saturate(footprint / 0.002 - 0.5);
        // (Downhill on the pane; a flat one, a skylight, has none: its drops stand, no trails.)
        const float3 slope = dot(up, nl) * nl - up;
        const float tilt = length(slope);
        const float3 down = tilt > 1e-3 ? slope / tilt : float3(0.0, 0.0, 0.0);
        if (spread < 1.0) {
            const int3 c = int3(floor(q / k_drop_cell));
            const float4 h = wear_hash(c, 51u);
            const float3 to_drop = q - (float3(c) + 0.3 + 0.4 * h.xyz) * k_drop_cell;
            if (h.w < weather.drops * 0.6 && abs(dot(to_drop, nl)) < 0.15 * k_drop_cell) {
                const float radius = 0.0006 + 0.0014 * wear_hash(c, 52u).x;
                const float3 off = across_surface(to_drop, nl);
                const float r = length(off) / radius;
                if (r < 1.0) {
                    bead = 1.0 - smoothstep(0.8, 1.0, r);
                    // (the glint up and to the side of its middle, a fifth of it across; a pixel
                    // wider than it, its share: no sparkle as the camera moves)
                    glint = lerp(1.0 - smoothstep(0.1, 0.25, length(off / radius + down * 0.45)), 0.04,
                                 saturate(footprint / (0.25 * radius) - 0.5));
                }
            }
            // Trails: a thin wet line down from where a drop ran (only in hard rain or just after).
            if (weather.drops > 0.5 && tilt > 0.2) {
                const float3 across = cross(nl, down); // (unit: both are, and square)
                const float a = dot(q, across) / k_trail_cell;
                const float b = dot(q, down) / (12.0 * k_trail_cell);
                const int3 tc = int3(int(floor(a)), int(floor(b)), int(floor(dot(q, nl) / k_trail_cell)));
                const float4 th = wear_hash(tc, 53u);
                // (one trail a cell, in its middle 60%, running part of the way down it)
                if (th.w < (weather.drops - 0.5) * 0.8 && frac(b) < 0.3 + 0.6 * th.y) {
                    const float wiggle = (grime_noise(q * 40.0, wrap, 54u) - 0.5) * 0.004;
                    const float x = abs((frac(a) - 0.2 - 0.6 * th.x) * k_trail_cell + wiggle);
                    // (Its line widened to the pixel, fainter by as much: never thinner than a pixel.)
                    const float width = max(0.0007, footprint);
                    bead = max(bead, (1.0 - smoothstep(0.43 * width, width, x)) * 0.5 * (0.0007 / width) * smoothstep(0.2, 0.5, tilt));
                }
            }
        }
        bead = lerp(bead, weather.drops * 0.25, spread);
        glint = lerp(glint, weather.drops * 0.02, spread);
    }
    // Frost: feathered crystals over patches that close up as it grows, then all of it.
    float frost = 0.0;
    if (weather.frost > 0.0) {
        // How far it has grown here: more where the pane is coldest (broad, soft differences, with no
        // edge of their own: the ferns draw the edges), all of it as the frost closes.
        const float patches = 0.65 * grime_noise(q * 6.0, wrap, 61u) + 0.35 * grime_noise(q * 17.0, wrap, 63u);
        const float grown = saturate(weather.frost * 1.5 - 0.55 + 0.7 * patches);
        // Its ferns, read from their tile (a picture of window frost, Extras::frost_map) along the two of
        // the thing's own axes the face lies along most (flat on a pane or a box; a round wall takes them
        // stretched where it turns between axes), at the level a pixel spans: far off its mean, with
        // nothing left to shimmer. Frost grows along its ferns: thin, their stems alone on clear glass;
        // then their barbs; closed up, a white film the ferns stand out of, a second reading of the tile
        // (turned, larger) filling what the first left bare.
        const float3 lean = abs(nl);
        const uint out_of = lean.x > lean.y ? (lean.x > lean.z ? 0u : 2u) : (lean.y > lean.z ? 1u : 2u);
        const float2 flat = out_of == 0u ? q.yz : (out_of == 1u ? q.zx : q.xy);
        Texture2D<float4> feathers_map = read_texture(e.frost_map);
        const SamplerState wrapped = get_sampler(k_sampler_linear_wrap);
        const float level = log2(max(footprint / k_fern_texel, 1.0));
        const float first = feathers_map.SampleLevel(wrapped, flat / k_fern_tile, level).r;
        const float closed = smoothstep(0.6, 1.0, grown);
        float ferns = first;
        [branch] if (closed > 0.0) {
            const float2 turned = float2(flat.x * 0.74 + flat.y * 0.67, flat.y * 0.74 - flat.x * 0.67) * 0.73 + float2(0.31, 0.57);
            ferns = max(first, closed * feathers_map.SampleLevel(wrapped, turned / k_fern_tile, max(level - 0.45, 0.0)).r);
        }
        // (The picture's brightest are the stems: the threshold falls as it grows. Far off, where the tile
        // is its mean, the same share of the pane whitens evenly.)
        const float low = 1.0 - grown * 1.15;
        const float drawn = saturate((ferns - low) / max(0.35 - 0.2 * grown, 0.05));
        frost = saturate(lerp(drawn * (0.55 + 0.45 * ferns), 0.72 + 0.28 * ferns, closed)) * saturate(grown * 8.0);
    }
    const float snow = weather.snow;
    w.film = smudge * float3(0.012, 0.0118, 0.0114) + print * float3(0.02, 0.0196, 0.019) +
             dust * float3(0.19, 0.175, 0.155) + spot * float3(0.32, 0.32, 0.31) + glint * float3(0.6, 0.6, 0.6) +
             frost * float3(0.8, 0.83, 0.87) + snow * float3(0.88, 0.91, 0.97);
    w.rough = max(max(max(smudge * 0.32, print * 0.42), max(dust * 0.65, spot * 0.5)), max(frost * 0.7, snow * 0.7));
    w.dim = saturate(smudge * 0.04 + print * 0.06 + dust * 0.35 + spot * 0.25 + bead * 0.2 + frost * 0.7 + snow);
    w.matte = saturate(frost + snow);
    w.blur = max(max(max(smudge * 0.18, print * 0.2), max(dust * 0.25, spot * 0.1)), max(max(bead * 0.6, frost * 0.9), snow));
    return w;
}

// Glass (Material::glass) over the light: where the glass's own visibility
// buffer has some in front of the solid world, what lies behind shows
// through it, bent by its normals (looked up to the side on the screen),
// blurred by its roughness and tinted by its colour, less at a glancing
// angle (Fresnel), under the glass's own highlights and reflections
// (shade_surface, with no colour of its own). Elsewhere the light as it
// is. The fog before the glass is in what lies behind already: it is taken
// out before the tint and comes back with the glass's own light.
static const float k_glass_bend = 0.25;  // metres to the side at refraction 1, for a normal square to the view
static const float k_glass_blur = 40.0;  // pixels (at 1080 lines) a wholly rough glass spreads what is behind it
static const uint k_glass_taps = 9u;

// A mirrored view's (Renderer::shade_mirror): it has no sun pass of its own, so its shadows are looked up here.
[shader("pixel")]
float4 ps_mirror(float4 position : SV_Position) : SV_Target {
    g_mirror = true;
    return shade_pixel(position, false, true).radiance;
}

[shader("pixel")]
float4 ps_glass(float4 position : SV_Position) : SV_Target {
    g_no_people = true; // (glass is never skin, an eye or hair: to_gpu)
    g_glass_pass = true;
    const int2 pixel = int2(position.xy);
    Texture2D<float4> light = read_texture(push.behind);
    const float4 behind = light.Load(int3(pixel, 0));
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(pixel, 0));
    if (vis.x == 0u) {
        return behind;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const Extras extras = load_extras(push.extras, push.extras_offset);
    Hit s = surface_at(f, extras, position, vis);
    const float3 from_eye = s.world - eye_of(f);
    const float distance = length(from_eye);
    const float glass_z = depth_ahead(f, s.world);
    Texture2D<float> scene = read_texture_float(push.depth);
    const float d = scene.Load(int3(pixel, 0));
    // Behind something solid: none.
    if (d > 0.0 && f.near_plane / d <= glass_z) {
        return behind;
    }
    s.shading_n = bent_normal(s, false);
    ByteAddressBuffer materials = read_buffer(push.materials);
    const uint material_at = push.material_offset + min(s.material, push.material_count) * k_material_bytes;
    const float4 base_roughness = load4(materials, material_at);
    float3 tint = base_roughness.rgb;
    float rough = base_roughness.a;
    float metal = asfloat(materials.Load(material_at + 28)); // (its coating: glass_f0)
    float occlusion = 1.0;
    float second;
    apply_textures(s, tint, rough, metal, occlusion, second);
    const float refraction = saturate(asfloat(materials.Load(material_at + 52)));
    const float3 v = from_eye / max(distance, 1e-6);
    float3 n = s.shading_n;
    if (dot(n, v) > 0.0) {
        n = -n; // seen from behind
    }
    const float n_dot_v = saturate(-dot(n, v));
    // (Its coating: its metallic, a map's too; shade_surface's own lobe mirrors as much.)
    const float coat_f0 = glass_f0(metal);
    const float fresnel = coat_f0 + (1.0 - coat_f0) * pow(1.0 - n_dot_v, 5.0);
    // Its wear (glass_wear): a film shade_surface lights (g_glass_film), the view through it dimmed and blurred.
    // The weather on it: by how openly each face stands under the sky (a window's outside; not a
    // glass wall deep indoors), what falls now and what lies, and what the weather did to it.
    GlassWeather weather = no_glass_weather();
    if (s.wet_at != 0u) {
        // (A character's glasses or visor: as wet as they are.)
        const WetBody body = load_wet_body(read_buffer(push.meshes), s.wet_at);
        const float soaked = s.wet_under > 0.0 ? still_wet(s.wet_since, body.dry, 0.5) : 0.0;
        weather.drops = max(soaked, body.rain * still_wet(body.rain_since, body.dry, 0.5));
        weather.snow = body.snow * smoothstep(0.5, 0.8, s.n.y);
        weather.frost = body.frost * weather.drops;
    } else if (extras.sky_on != 0u) {
        const Sky sky = load_sky(extras.sky_params, extras.sky_params_offset);
        const float3 done = float3(uint3(extras.grime_weather, extras.grime_weather >> 8u, extras.grime_weather >> 16u) & 255u) * (1.0 / 255.0);
        const bool falls = (sky.weather_flags & 1u) != 0u && sky.rain > 0.0;
        const bool lies = (sky.weather_flags & 2u) != 0u;
        if (falls || lies || any(done > 0.0)) {
            // (Each face's openness once. With no cover map to tell a window's outside from a glass
            // wall deep indoors, what the weather left over days is not laid: only what falls and
            // lies now, as on every other surface.)
            const bool mapped = (sky.weather_flags & 4u) != 0u;
            const float open_front = open_sky_glass(sky, s.world, s.n);
            const float open_back = mapped && abs(s.n.y) < 0.9 ? open_sky_glass(sky, s.world, -s.n) : open_front; // (flat: the same texel)
            const float open = max(open_front, open_back);
            const float left = mapped ? open : 0.0;
            weather.rinsed = done.x * left;
            weather.spotted = done.y * left;
            weather.frost = done.z * left;
            const float rain = falls ? sky.rain * max(open_sky_for(sky, s.world, s.n, true), open_sky_for(sky, s.world, -s.n, true)) : 0.0;
            weather.drops = saturate(max(rain, lies ? wet_film(sky.wetness) * 0.5 * open : 0.0));
            if (lies && sky.snow_cover > 0.0) {
                weather.snow = saturate(sky.snow_cover * 1.4) * smoothstep(0.5, 0.8, abs(s.n.y)) * (s.n.y >= 0.0 ? open_front : open_back);
            }
        }
    }
    const GlassWear wear = glass_wear(extras, s, distance * 2.0 / max(f.p11 * f.height * max(n_dot_v, 0.2), 1e-6), weather);
    g_glass_pass = true;
    g_glass_film = float4(saturate(wear.film), wear.rough); // (frost under snow: no brighter than white)
    g_glass_fresnel = fresnel;
    g_glass_matte = wear.matte;
    rough = max(rough, wear.blur);
    // Its far wall (glass's last surface in the pixel, glass_back_walls): where that is another face of
    // the same small thing (a cup, a bottle; a shard's underside) with nothing solid between, what is
    // behind passes it as well: its colour and what its own mirror keeps taken once more, and the view
    // bent by its lean too (a hollow cup's two walls lean against each other, so it bends little, as a
    // real one). Its own highlights are not drawn. The last surfaces drawn are small things' alone
    // (raster.slang's k_kinds_small), so a window behind a cup does not stand in for its far wall;
    // another cup behind it does, and there the near wall is all there is.
    float3 back_tint = float3(1.0, 1.0, 1.0);
    bool back_found = false;
    if (push.far_vis != k_no_texture && s.radius < k_held) {
        const uint2 last_vis = read_texture_uint2(push.far_vis).Load(int3(pixel, 0));
        // (Another small glass thing behind it: its instance read first, the surface only for its own.)
        if (last_vis.x != 0u && any(last_vis != vis) &&
            read_buffer(push.visible).Load(push.visible_offset + (last_vis.x - 1u) * 8u) == s.instance) {
            const Hit back = surface_at(f, extras, position, last_vis);
            const float back_z = depth_ahead(f, back.world);
            if (back.instance == s.instance && back_z > glass_z && !(d > 0.0 && f.near_plane / d <= back_z)) {
                const uint back_at = push.material_offset + min(back.material, push.material_count) * k_material_bytes;
                const float3 back_n = dot(back.n, v) > 0.0 ? -back.n : back.n;
                // (Bare glass's share: a coating is on one face, and the near one has taken it.)
                const float back_mirror = 0.04 + 0.96 * pow(1.0 - saturate(-dot(back_n, v)), 5.0);
                back_tint = load4(materials, back_at).rgb * (1.0 - back_mirror);
                back_found = true;
            }
        }
    }
    // What is behind: looked up to the side the glass bends the view (against its normal's lean), over a
    // disc as wide as it is rough; a pixel showing something before the glass is left out.
    const float per_metre = 0.5 * f.p11 * f.height / max(glass_z, 0.1); // pixels a metre spans there
    // (The far wall takes off the near one's bend as far as it leans against it, a cup's opposite wall
    // all of it, and adds none of its own: seen from above the last glass is a cup's base, flat to the
    // table, whose lean bent the view by half the cup's height.)
    const float2 near_lean = float2(dot(f.view_rows[0].xyz, n), dot(f.view_rows[1].xyz, n));
    // (All but a little of it (k_glass_hollow_bend) wherever a far wall was found, wall or base alike: taken off by how far the two lean
    // against each other, the bend jumped where the far surface changed from the wall to the base, and
    // drew the base's outline through the cup.)
    const float2 lean = back_found ? near_lean * k_glass_hollow_bend : near_lean;
    const float2 shift = float2(-lean.x, lean.y) * (refraction * k_glass_bend * per_metre);
    const float radius = rough * rough * k_glass_blur * (f.height / 1080.0);
    const uint taps = radius > 0.5 ? k_glass_taps : 1u;
    const float2 last = float2(f.width, f.height) - 1.0;
    float3 sum = float3(0.0, 0.0, 0.0);
    float weight = 0.0;
    [loop] for (uint i = 0u; i < taps; ++i) {
        // (The middle, then a spiral out.)
        const float turn = float(i) * 2.3999632;
        const float2 off = float2(cos(turn), sin(turn)) * (sqrt(float(i) / float(k_glass_taps - 1u)) * radius);
        const int2 at = int2(clamp(position.xy + shift + off, float2(0.0, 0.0), last));
        const float tap = scene.Load(int3(at, 0));
        if (tap > 0.0 && f.near_plane / tap < glass_z) {
            continue;
        }
        const float4 c = light.Load(int3(at, 0));
        // (A flat background, shown as it is: taken back to light.)
        sum += c.a > 0.5 ? c.rgb : c.rgb / max(f.exposure, 1e-6);
        weight += 1.0;
    }
    float3 through = behind.a > 0.5 ? behind.rgb : behind.rgb / max(f.exposure, 1e-6);
    if (weight > 0.0) {
        through = sum / weight;
    }
    float4 lent = float4(0.0, 0.0, 0.0, 0.0);
    bool lendable = false;
    SunLent sun_lent = no_sun_lent();
    const Shaded own = shade_surface(f, extras, position, vis, s, 0.0, false, true, false, lent, lendable, sun_lent);
    float3 shown = own.radiance.rgb + through * tint * back_tint * ((1.0 - fresnel) * (1.0 - g_glass_covered) * (1.0 - wear.dim));
    if (f.debug_view == 0) {
        // The air before the glass, which what is behind already carries: once, over the glass's own
        // light (shade_surface leaves it out in this pass), and what it adds taken from what is behind
        // (`through` has it already). Falling drops and flakes cover the glass's own light as well.
        float3 lit = own.radiance.rgb;
        float clear = 1.0;
        if (extras.sky_on != 0u) {
            const Sky sky = load_sky(extras.sky_params, extras.sky_params_offset);
            lit = under_sky_lit(sky, extras, f, lit, v, distance, uint2(pixel), clear);
        }
        lit = apply_dust(extras, f, lit, v, distance, clear);
        const float3 air = max(lit - own.radiance.rgb * clear, float3(0.0, 0.0, 0.0));
        shown = lit + max(through - air, float3(0.0, 0.0, 0.0)) * tint * back_tint * ((1.0 - fresnel) * (1.0 - g_glass_covered) * (1.0 - wear.dim));
    }
    // A pane's edge seen thinner than a pixel (a 1 cm pane's side face from 3 m): glass has one sample a
    // pixel, so that face came and went along the edge as a bright dashed line. It shows by the share of
    // the pixel it spans, over what is behind. A plate's alone (its box three times as wide both other
    // ways as it is thick), on its faces across its thickness.
    {
        const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + s.instance * k_instance_bytes);
        const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
        if (mesh.box_half.x >= 0.0) {
            float3 half_size;
            float3 along[3];
            [unroll] for (uint k = 0u; k < 3u; ++k) {
                const float3 axis = float3(inst.model[0][k], inst.model[1][k], inst.model[2][k]);
                const float length_of = max(length(axis), 1e-6);
                along[k] = axis / length_of;
                half_size[k] = mesh.box_half[k] * length_of;
            }
            const uint thin = half_size.x < half_size.y ? (half_size.x < half_size.z ? 0u : 2u) : (half_size.y < half_size.z ? 1u : 2u);
            const float least_other = min(half_size[(thin + 1u) % 3u], half_size[(thin + 2u) % 3u]);
            if (half_size[thin] * 3.0 < least_other && abs(dot(s.n, along[thin])) < 0.5) {
                const float across = dot(along[thin], v);
                const float seen = 2.0 * half_size[thin] * sqrt(saturate(1.0 - across * across));
                const float share = saturate(seen / max(distance * 2.0 / max(f.p11 * f.height, 1e-6), 1e-9));
                shown = lerp(behind.a > 0.5 ? behind.rgb : shown, shown, share);
            }
        }
    }
    return float4(min(shown, float3(60000.0, 60000.0, 60000.0)), 1.0);
}

// Bounce light in a pass of its own (RenderSettings::half_size_bounce), for shade_pixel's own
// surfaces: worked out once for each 2 x 2 pixels, at the first (top left) pixel's surface, as
// shade_surface would there (the surface's own normal, turned to the viewer on a two-sided
// material seen from behind), and taken up by every pixel about it that shows the same surface;
// a pixel none of whose nearest match works its own out. Bounce light changes over metres (a
// voxel is a quarter metre near and about a 128th of the distance beyond): the light is the
// pixel's own, at a point within half a voxel of it. No frame is blended with another.
// A group is 8 x 8 pixels and its 5 x 5 points (the next group's first row and column too, so an
// odd pixel at the edge has both its neighbours). Out of the shading pass, whose size keeps few
// of its waves in flight, the lookups' reads one after another cost a fraction (the owner's PC at
// 4K, 2026-12-13: bounce light was 2.3 to 2.9 ms of the woods' shading).
// Shading's own push: `behind` holds the target (rgba16_float: the light and its trust).
static const float k_bounce_near = 0.15;   // metres apart a point may be at the least (a near voxel is 0.25)
static const float k_bounce_far = 0.006;   // of the distance, beyond
static const float k_bounce_facing = 0.7;  // the normals' dot (a leaf's: k_bounce_leaf)
static const float k_bounce_leaf = 0.5;

groupshared float4 gs_bounce_light[25];
groupshared float4 gs_bounce_at[25]; // xyz the point (camera-relative), w its normal packed (0: nothing)
groupshared uint2 gs_bounce_vis[25]; // the point's triangle (vis), 0: nothing
groupshared uint gs_bounce_misses;  // pixels no point fits, queued
groupshared float4 gs_bounce_miss_at[64];
groupshared uint gs_bounce_miss_pixel[64];

// Set by cs_bounce_glass (a constant false in cs_bounce): the surfaces are glass's.
static bool g_glass_bounce = false;

// What shade_surface's lookup works with at a pixel: the point, its normal, whether it is a leaf
// (two-sided with `canopy`), whether it is solid (no leaf nor blade: voxel_bounce's `beside`), whether flat (its `flat`).
// False where nothing is drawn.
bool bounce_surface(Frame f, Extras e, uint2 pixel, out float3 world, out float3 n, out bool leaf, out bool solid, out bool flat) {
    world = float3(0.0, 0.0, 0.0);
    n = float3(0.0, 1.0, 0.0);
    leaf = false;
    solid = true;
    flat = false;
    if (any(pixel >= uint2(uint(f.width), uint(f.height)))) {
        return false;
    }
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
    if (vis.x == 0u) {
        return false;
    }
    const Hit s = surface_at(f, e, float4(float2(pixel) + 0.5, 0.5, 1.0), vis);
    ByteAddressBuffer materials = read_buffer(push.materials);
    const uint material_at = push.material_offset + min(s.material, push.material_count) * k_material_bytes;
    const uint flags = materials.Load(material_at + 48);
    n = s.n;
    world = s.world;
    const bool two_sided = (flags & k_material_two_sided) != 0u;
    if (two_sided && dot(s.face_n, s.world - eye_of(f)) > 0.0) {
        n = -n;
    }
    leaf = two_sided && asfloat(materials.Load(material_at + 60)) > 0.0;
    solid = !leaf && (flags & k_material_blades) == 0u;
    flat = s.flat_faced;
    if (g_glass_bounce) {
        // Its film has no edges to search along (shade_surface). Glass no face of which stands open to the sky has
        // no frost and no snow on it: none of its light is asked for.
        solid = false;
        flat = false;
        const Sky sky = load_sky(e.sky_params, e.sky_params_offset);
        return max(open_sky(sky, s.world, s.n), open_sky(sky, s.world, -s.n)) > 0.0;
    }
    return true;
}

VoxelWorld bounce_world(Frame f, Extras e) {
    VoxelWorld w;
    w.pool = e.voxel_pool;
    w.table = e.voxel_table;
    w.levels = e.voxel_levels;
    w.levels_offset = e.voxel_levels_offset;
    w.level_count = e.voxel_level_count;
    w.bricks_per_axis = e.voxel_bricks_per_axis;
    w.stand_ins = 1u | fallen_leaves(0.5 * f.bare.x); // (as far_light)
    w.lamps = e.gi_lamps;
    w.lamps_on = e.gi_on != 0u ? e.gi_lamps_on : 0u;
    return w;
}

// How deep under the land `p` is, 0 to 1: from k_deep_from metres down (the land's heights here are 4 m apart: a
// ditch between them is not under it) to twice that.
static const float k_deep_from = 2.0;
float under_land(LandMap land, float3 p) {
    float over;
    if (land_hole(land, p)) {
        return 0.0;
    }
    if (over_land(land, p, over)) {
        return saturate(-over / k_deep_from - 1.0);
    }
    // Past the map, for an eye under the land itself (it sees the same tunnel go on): as at the map's edge.
    float eye;
    if (!over_land(land, float3(0.0, 0.0, 0.0), eye) || eye >= 0.0) {
        return 0.0;
    }
    const float2 last = land.corner + (float(k_land_side) - 1.01) * k_land_cell;
    const float2 edge = clamp(p.xz, land.corner + 0.01 * k_land_cell, last);
    return over_land(land, float3(edge.x, p.y, edge.y), over) ? saturate(-over / k_deep_from - 1.0) * saturate(-eye / k_deep_from - 1.0) : 0.0;
}

// The bounce light a pixel is given, `deep` under the land (under_land). What trust it lacks, shading fills with
// the flat sky colours, and they are not to be had down there: at the foot of a tunnel's wall, in voxels as coarse
// as the wall 60 m on, the floor shone in patches as under open sky, and its roof in bars (the owner's machine,
// 2026-12-26). So a tenth of it is enough. (Nothing found at all, a thing far from every wall: as before.)
float4 bounce_given(float4 bounce, float deep) {
    return float4(min(bounce.rgb, float3(60000.0, 60000.0, 60000.0)), lerp(bounce.w, saturate(bounce.w * 10.0), deep));
}

// What the points about one near `at` found, by their trust; for one under the land that found nothing itself, which is
// not to have the sky's colours: lone pixels of a dark tunnel's roof shone in them (where two of its pieces meet, their
// ends seen through the seam, facing along it). None near: nothing.
float4 points_beside(uint2 home, float3 at) {
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    for (int k = 0; k < 9; ++k) {
        const int2 by = int2(home) + int2(k % 3, k / 3) - 1;
        if (any(by < int2(0, 0)) || any(by > int2(4, 4))) {
            continue;
        }
        const uint o = uint(by.y * 5 + by.x);
        if (asuint(gs_bounce_at[o].w) != 0u && length(gs_bounce_at[o].xyz - at) < 0.03 * length(at)) {
            sum += float4(gs_bounce_light[o].rgb, 1.0) * gs_bounce_light[o].w;
        }
    }
    return sum.w > 0.0 ? float4(sum.rgb / sum.w, min(sum.w, 1.0)) : sum;
}

// How much point k of the four about a pixel (k & 1 a step across, k >> 1 one down) counts for it: as
// far between them as it lies (a pixel in line with two points takes only those, half each), so
// light across flat ground changes evenly from point to point, with no steps.
float bounce_weight(uint2 odd, uint k) {
    const float across = odd.x != 0u ? 0.5 : ((k & 1u) == 0u ? 1.0 : 0.0);
    const float down = odd.y != 0u ? 0.5 : ((k >> 1u) == 0u ? 1.0 : 0.0);
    return across * down;
}

void bounce_group(uint3 group, uint3 thread, uint index) {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const Extras extras = load_extras(push.extras, push.extras_offset);
    const VoxelWorld w = bounce_world(f, extras);
    // (In this pass's push the land's heights stand in fields it has no other use for: renderer.cpp.)
    LandMap land;
    land.buffer = push.depth;
    land.offset = push.specular_aa;
    land.corner = push.background.xy;
    land.on = push.background.z > 0.0;
    const uint2 first = group.xy * 8u;
    // The points: 25 of the group's lanes, one each.
    if (index < 25u) {
        const uint2 at = first + uint2(index % 5u, index / 5u) * 2u;
        float3 p;
        float3 pn;
        bool unused;
        bool solid;
        bool flat;
        float4 light = float4(0.0, 0.0, 0.0, 0.0);
        float4 where = float4(0.0, 0.0, 0.0, 0.0);
        uint2 vis = uint2(0u, 0u);
        if (all(at < uint2(uint(f.width), uint(f.height)))) {
            vis = read_texture_uint2(push.vis).Load(int3(int2(at), 0));
        }
        gs_bounce_vis[index] = vis;
        if (vis.x != 0u && bounce_surface(f, extras, at, p, pn, unused, solid, flat)) {
            g_deep = under_land(land, p);
            light = voxel_bounce(w, write_buffer(extras.gi_light), f, p, pn, solid, flat);
            where = float4(p, asfloat(pack_vertex_normal(pn) | 1u)); // (never 0)
        }
        gs_bounce_light[index] = light;
        gs_bounce_at[index] = where;
    }
    if (index == 0u) {
        gs_bounce_misses = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint2 pixel = first + thread.xy;
    const uint2 home = thread.xy >> 1u;
    const uint2 odd = thread.xy & 1u;
    RWTexture2D<float4> target = write_texture(push.behind);
    const bool on_screen = all(pixel < uint2(uint(f.width), uint(f.height)));
    if (on_screen && !any(odd != 0u)) {
        // An even pixel is its own point: nothing to look up again.
        const uint i = home.y * 5u + home.x;
        if (asuint(gs_bounce_at[i].w) != 0u) {
            const float deep = under_land(land, gs_bounce_at[i].xyz);
            const float4 found = gs_bounce_light[i];
            const float4 own = found.w <= 0.0 && deep > 0.0 ? points_beside(home, gs_bounce_at[i].xyz) : found;
            target[pixel] = bounce_given(own, deep);
        } else if (g_glass_bounce) {
            target[pixel] = float4(0.0, 0.0, 0.0, -1.0); // (none: not the solid world's light left there; shade_surface looks it up itself)
        }
    } else if (on_screen) {
        // First the points on its own triangle: one plane, its side, a pixel or two away; the
        // light without looking the surface up at all.
        const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
        // (Only while those points lie close together: then the pixel between them does too.)
        float3 same_sum = float3(0.0, 0.0, 0.0);
        float same_trust = 0.0;
        float same_count = 0.0;
        float3 low = float3(1e30, 1e30, 1e30);
        float3 high = float3(-1e30, -1e30, -1e30);
        [unroll] for (uint k = 0; k < 4; ++k) {
            const uint i = (home.y + (k >> 1u)) * 5u + home.x + (k & 1u);
            const float4 got = gs_bounce_light[i];
            const float near = bounce_weight(odd, k);
            if (near > 0.0 && vis.x != 0u && all(gs_bounce_vis[i] == vis) && got.w > 0.0) {
                same_sum += got.rgb * (got.w * near);
                same_trust += got.w * near;
                same_count += near;
                low = min(low, gs_bounce_at[i].xyz);
                high = max(high, gs_bounce_at[i].xyz);
            }
        }
        // (And only all of them: one alone, beside an edge, may lie a voxel off.)
        if (same_count < 0.999 || length(high - low) > max(k_bounce_near, k_bounce_far * length(low))) {
            same_count = 0.0;
        }
        float3 world;
        float3 n;
        bool leaf;
        bool solid;
        bool flat;
        if (same_count > 0.0) {
            const float4 bounce = float4(same_sum / same_trust, same_trust / same_count);
            target[pixel] = bounce_given(bounce, under_land(land, low)); // (its points lie centimetres apart)
        } else if (vis.x != 0u && bounce_surface(f, extras, pixel, world, n, leaf, solid, flat)) {
            // The four points about it, those close enough and facing the same way, by their trust.
            const float most = max(k_bounce_near, k_bounce_far * length(world));
            const float facing = leaf ? k_bounce_leaf : k_bounce_facing;
            float3 sum = float3(0.0, 0.0, 0.0);
            float trust = 0.0;
            float count = 0.0;
            [unroll] for (uint k = 0; k < 4; ++k) {
                const uint i = (home.y + (k >> 1u)) * 5u + home.x + (k & 1u);
                const float4 at = gs_bounce_at[i];
                const float near = bounce_weight(odd, k);
                if (near <= 0.0 || asuint(at.w) == 0u) {
                    continue;
                }
                const float3 an = unpack_vertex_normal(asuint(at.w));
                if (dot(an, n) < facing || length(at.xyz - world) > most) {
                    continue;
                }
                const float4 got = gs_bounce_light[i];
                if (got.w <= 0.0) {
                    continue; // (it saw nothing: the pixel looks for itself, a window's edge may lie between)
                }
                sum += got.rgb * (got.w * near);
                trust += got.w * near;
                count += near;
            }
            if (count > 0.0) {
                const float4 bounce = float4(sum / trust, trust / count);
                target[pixel] = bounce_given(bounce, under_land(land, world));
            } else {
                // No point fits: queued, so the group's lookups run packed in as few waves as can be.
                uint slot;
                InterlockedAdd(gs_bounce_misses, 1u, slot);
                gs_bounce_miss_at[slot] = float4(world, asfloat(pack_vertex_normal(n) | 1u));
                gs_bounce_miss_pixel[slot] = index | (solid ? 64u : 0u) | (flat ? 128u : 0u);
            }
        } else if (g_glass_bounce) {
            target[pixel] = float4(0.0, 0.0, 0.0, -1.0);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (index < gs_bounce_misses) {
        const float4 at = gs_bounce_miss_at[index];
        const uint who = gs_bounce_miss_pixel[index] & 63u;
        const bool solid = (gs_bounce_miss_pixel[index] & 64u) != 0u;
        const bool flat = (gs_bounce_miss_pixel[index] & 128u) != 0u;
        const float deep = under_land(land, at.xyz);
        g_deep = deep;
        const uint2 to = uint2(who % 8u, who / 8u);
        float4 bounce =
            voxel_bounce(w, write_buffer(extras.gi_light), f, at.xyz, unpack_vertex_normal(asuint(at.w)), solid, flat);
        if (bounce.w <= 0.0 && deep > 0.0) {
            bounce = points_beside(to >> 1u, at.xyz);
        }
        target[first + to] = bounce_given(bounce, deep);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_bounce(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex) {
    bounce_group(group, thread, index);
}

// The same for glass under frost or snow, over the frame's own once shading has read it (Renderer::draw_glass;
// `vis` is glass's): what lights the film (shade_surface's film_light). Each pixel looking it up in ps_glass was
// some 2 of a frosted full-screen pane's 8.4 ms (the owner's PC at 4K, 2026-12-31).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_bounce_glass(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex) {
    g_glass_bounce = true;
    bounce_group(group, thread, index);
}


// The edge pass's list (RenderStats::edge_pass, cs_edges below): each edge pixel's others
// listed, each pixel's all or none (no room: its own surface alone, a jagged edge). In cs_sun, which reads every
// pixel anyway: a pass over the screen less. Every lane of the wave comes here (`inside` false
// past the frame's edge).
void list_edges(Extras extras, uint2 pixel, bool inside) {
    uint groups = 0u;
    if (inside) {
        groups = read_texture_uint(extras.sample_groups).Load(int3(int2(pixel), 0));
    }
    uint others = 0u;
    [unroll] for (uint g = 0u; g < 3u; ++g) {
        others += group_samples(groups, g) != 0u ? 1u : 0u;
    }
    RWByteAddressBuffer edges = write_buffer(extras.edges_write);
    // (Nearly more than there is room for last frame: only each pixel's largest other, cs_edge_args.)
    const uint most = edges.Load(k_edge_most_now);
    if (most < 3u) {
        const uint wanted = WaveActiveSum(others);
        if (WaveIsFirstLane() && wanted != 0u) {
            edges.InterlockedAdd(k_edge_wanted, wanted);
        }
        others = min(others, most);
    }
    // (One count asked for a wave, its lanes' places from it.)
    const uint wave_total = WaveActiveSum(others);
    const uint before = WavePrefixSum(others);
    uint first = 0u;
    if (WaveIsFirstLane() && wave_total != 0u) {
        edges.InterlockedAdd(0, wave_total, first);
    }
    first = WaveReadLaneFirst(first) + before;
    if (others == 0u) {
        return;
    }
    const bool room = first + others <= extras.edge_room;
    edges.Store(k_edge_header + (pixel.y * extras.edge_width + pixel.x) * 4u, room ? first : k_edge_none);
    const uint list_at = edge_list_at(extras);
    if (!room) {
        // (The slots below the room that a pixel straddling its end was given: none shaded.)
        for (uint g = first; g < extras.edge_room; ++g) {
            edges.Store(list_at + g * 4u, k_edge_none);
        }
    } else {
        for (uint g = 0u; g < others; ++g) {
            edges.Store(list_at + (first + g) * 4u, pixel.x | (pixel.y << 14u) | (g << 28u));
        }
    }
}

// ---------------------------------------------------------------------------------------------
// The sun's shadows in a pass of their own, as the bounce light: the
// own surface of each pixel, its lookups as shade_surface makes them, out of the shading pass, whose
// size keeps few of its waves in flight while the lookups' reads follow one another (the owner's
// PC at 4K, 2026-12-13: sun shadows 3 to 6 ms of the woods' shading). With them here the shading
// pass that reads them (g_lean) holds no soft lookup of its own at all, and is a third smaller.
// Shading's own push: `behind` holds the target (rg32_uint: x the sun's share on the side towards
// it, y through from behind for a thin surface that is not a leaf, both as floats; in the shadow
// views how the first was found instead: pack_shadow_seen).
// `view`: for the shadow views (cs_sun_view), how the lookup went in the sun's place.
// `open`: how open to the sky it stands as well (cs_sun_open, where rain or snow lies and something may
// shelter from it): y then two halves, through from behind and that.
void sun_of_pixel(uint3 id, bool view, bool open) {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint2 pixel = id.xy;
    const Extras extras = load_extras(push.extras, push.extras_offset);
    if (extras.edge_on != 0u) {
        list_edges(extras, pixel, all(pixel < uint2(extras.edge_width, extras.edge_height)));
    }
    if (any(pixel >= uint2(uint(f.width), uint(f.height)))) {
        return;
    }
    if (extras.sun_on == 0u) {
        return; // (no shadows: here for the list alone)
    }
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
    if (vis.x == 0u) {
        return; // (nothing drawn: shading reads none)
    }
    RWTexture2D<uint2> target = write_texture_uint2(push.behind);
    const Hit s = surface_at(f, extras, float4(float2(pixel) + 0.5, 0.5, 1.0), vis);
    ByteAddressBuffer materials = read_buffer(push.materials);
    const uint material_at = push.material_offset + min(s.material, push.material_count) * k_material_bytes;
    const uint material_flags = materials.Load(material_at + 48);
    // As shade_surface: seen from behind, two-sided, the viewer's side; hair cards (hair_cards'
    // test) on the sun's side of the card; a leaf (or blade) facing away looked up on its side
    // towards the sun, without the soft edge but for a blade.
    const float3 l = f.sun_direction.xyz;
    const float3 from_eye = s.world - eye_of(f);
    float3 surface_n = s.n;
    if ((material_flags & k_material_two_sided) != 0u && dot(s.face_n, from_eye) > 0.0) {
        surface_n = -surface_n;
    }
    const uint look = (s.flags >> k_material_look_shift) & 255u;
    const bool hair = (s.flags & k_material_hair_cards) != 0u && look >= 1u && look <= extras.hair_card_look_count;
    const float canopy = asfloat(materials.Load(material_at + 60));
    const bool blade = (material_flags & k_material_blades) != 0u && !hair;
    const bool leaf = ((canopy > 0.0 && (material_flags & k_material_two_sided) != 0u) || blade) && !hair;
    const bool leaf_away = leaf && dot(surface_n, l) < 0.0;
    const float3 sun_side = hair ? hair_shadow_side(surface_n, l) : leaf_away ? -surface_n : surface_n;
    const float skin_grows = saturate(log2(max(s.scale, 1.0) / 3.0) / log2(10.0));
    const float steepest = (material_flags & k_material_skin) != 0u ? lerp(4.0, 16.0, skin_grows) : 4.0;
    const float pixel_size = length(from_eye) * 2.0 / max(f.p11 * f.height, 1e-6) * shown_pixels(f);
    const float sun = sun_visibility(extras.shadows, s.shadow_world, sun_side, l, pixel_size, !leaf || blade, true, steepest);
    if (view) {
        target[pixel] = pack_shadow_seen(shadow_seen_now(f));
        return;
    }
    // Through from behind (shade_surface's translucency, but for leaves, which reuse `sun`, and
    // hair cards, which have their backlight): looked up whichever way the shaded normal turns.
    const bool glass = (material_flags & k_material_glass) != 0u;
    const float translucency = glass ? 0.0 : asfloat(materials.Load(material_at + 52));
    // (Not where the sun lights the side seen: shading's light from behind needs its shaded normal
    // turned away from the sun, which a normal map bends from this one by well under 45 degrees.)
    const float back = translucency > 0.0 && !leaf && !hair && dot(surface_n, l) < 0.7
                           ? sun_visibility(extras.shadows, s.shadow_world, -surface_n, l, pixel_size, true, true, steepest)
                           : 1.0;
    if (open) {
        const Sky sky = load_sky(extras.sky_params, extras.sky_params_offset);
        const float stands = open_sky(sky, s.laid ? s.shadow_world : s.world,
                                      canopy > 0.0 ? crown_normal(surface_n, canopy, s.world, s.center) : surface_n);
        target[pixel] = uint2(asuint(sun), f32tof16(back) | (f32tof16(stands) << 16u));
        return;
    }
    target[pixel] = uint2(asuint(sun), asuint(back));
}

// The far field's light, a pixel each (far_light; the target, rgba16_float, in ps_glass's `behind`): to the
// surface drawn, or with multisampling to the furthest of the pixel's, before which shading looks what of
// it stands in front of each (far_covers).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_far(uint3 id : SV_DispatchThreadID) {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint2 pixel = id.xy;
    if (any(pixel >= uint2(uint(f.width), uint(f.height)))) {
        return;
    }
    const Extras extras = load_extras(push.extras, push.extras_offset);
    const float2 ndc = float2(((float(pixel.x) + 0.5) / f.width) * 2.0 - 1.0, 1.0 - ((float(pixel.y) + 0.5) / f.height) * 2.0);
    const float3 ray = f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
    float mesh_t = 0.0;
    float4 skip = float4(0.0, 0.0, 0.0, -1.0);
    bool to_own = true;
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
    if (vis.x == 0u) {
        mesh_t = 3.0e38;
    } else {
        // (By its drawn depth first, a quarter nearer than it is at most (a laid mesh's, k_laid_most):
        // most pixels are near, and stop here.)
        const float ahead = f.near_plane / max(read_texture_float(push.depth).Load(int3(int2(pixel), 0)), 1.0e-9);
        if (ahead * length(ray) > extras.far_start * 0.7) {
            const Hit s = surface_at(f, extras, float4(float2(pixel) + 0.5, 0.5, 1.0), vis);
            mesh_t = length(s.world);
            skip = far_skip(extras, s);
        }
    }
    const uint groups = extras.sample_groups != k_no_texture ? read_texture_uint(extras.sample_groups).Load(int3(int2(pixel), 0)) : 0u;
    if (groups != 0u && mesh_t < 3.0e38) {
        Texture2DMS<uint2> samples = read_texture_ms_uint2(extras.sample_vis);
        [loop] for (uint g = 0u; g < 3u; ++g) {
            if (group_samples(groups, g) == 0u) {
                continue;
            }
            const int at = int(group_sample(groups, g));
            const uint2 v = samples.Load(int2(pixel), at);
            if (v.x == 0u) {
                mesh_t = 3.0e38;
                skip.w = -1.0;
                to_own = false;
                break;
            }
            // (Only one of an instance that reaches so far.)
            const uint instance = read_buffer(push.visible).Load(push.visible_offset + (v.x - 1u) * 8u);
            const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + instance * k_instance_bytes);
            if (!(far_reach(inst) > extras.far_start)) {
                continue;
            }
            const Hit h = surface_at(f, extras, float4(float2(pixel) + 0.5 + samples.GetSamplePosition(at), 0.5, 1.0), v);
            const float far = length(h.world);
            if (far > mesh_t) {
                mesh_t = far;
                skip = far_skip(extras, h);
                to_own = false;
            }
        }
    }
    float4 light = float4(0.0, 0.0, 0.0, 0.0);
    if (mesh_t > extras.far_start) {
        light = far_light(f, extras, pixel, normalize(ray), mesh_t, skip);
        light.a = to_own ? -light.a : light.a;
    }
    write_texture(push.behind)[pixel] = light;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sun(uint3 id : SV_DispatchThreadID) {
    sun_of_pixel(id, false, false);
}

// (A shader of its own: only wet and snowy worlds pay for it.)
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sun_open(uint3 id : SV_DispatchThreadID) {
    sun_of_pixel(id, false, true);
}

// (A shader of its own: keeping what the views show cost every frame's lookups some 0.04 ms, the
// owner's PC at 4K, 2026-12-26.)
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_sun_view(uint3 id : SV_DispatchThreadID) {
    sun_of_pixel(id, true, false);
}


// The edge pass (RenderStats::edge_pass): an edge pixel's other surfaces, listed by cs_sun (list_edges) and shaded by cs_edges one to a lane; shading mixes in
// what they came to. (In the pixel shader, as it was, a wave went round as often as its busiest pixel had
// surfaces, most of its lanes idle (under trees nearly every wave held a pixel of three: the
// owner's PC at 4K, 2026-12-15, multisampling 3.5 to 4.3 ms of the woods' shading); here every
// lane shades one.) (Nothing read across lanes after shading: an earlier try shared them out
// within shading's waves and read their light back, and lanes not yet met again after the
// voxel marches gave black specks on the owner's PC, 2026-12-16.)

// The list's count to none, once, when its buffer is new (cs_edge_args does it after).
[shader("compute")]
[numthreads(1, 1, 1)]
void cs_edge_reset(uint3 id : SV_DispatchThreadID) {
    const Extras extras = load_extras(push.extras, push.extras_offset);
    RWByteAddressBuffer edges = write_buffer(extras.edges_write);
    edges.Store4(0, uint4(0u, 0u, 3u, 0u));
}

// The list's count, and the groups to shade it with (push.behind: the arguments, three words).
[shader("compute")]
[numthreads(1, 1, 1)]
void cs_edge_args(uint3 id : SV_DispatchThreadID) {
    const Extras extras = load_extras(push.extras, push.extras_offset);
    RWByteAddressBuffer edges = write_buffer(extras.edges_write);
    const uint listed = edges.Load(0);
    const uint count = min(listed, extras.edge_room);
    const uint most = edges.Load(k_edge_most_now);
    const uint wanted = most < 3u ? edges.Load(k_edge_wanted) : listed;
    // The next frame's: its list starts empty, and holds each pixel's largest other surface alone
    // once nine tenths of the room are asked for (before the room runs out: what comes after its end
    // is drawn jagged), until a quarter of it would stay free.
    const uint room = extras.edge_room - extras.edge_room / (most < 3u ? 4u : 10u);
    edges.Store4(0, uint4(0u, count, wanted > room ? 1u : 3u, 0u));
    edges.Store(k_edge_most_used, most);
    const uint groups = (count + 63u) / 64u;
    write_buffer(push.behind).Store3(0, uint3(min(groups, k_edge_row), (groups + k_edge_row - 1u) / k_edge_row, 1u));
}

// One listed surface a lane: shaded as shade_pixel shades a pixel's other surfaces, with what it
// takes from the own surface (the bounce light from cs_bounce, the sun from cs_sun) made again here.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_edges(uint3 id : SV_DispatchThreadID) {
    g_lean = true;
    g_edges = true;
    const Extras extras = load_extras(push.extras, push.extras_offset);
    RWByteAddressBuffer edges = write_buffer(extras.edges_write);
    const uint slot = id.y * (k_edge_row * 64u) + id.x;
    if (slot >= edges.Load(4)) {
        return;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const uint word = edges.Load(edge_list_at(extras) + slot * 4u);
    if (word == k_edge_none) {
        return; // (a slot of a pixel the list had no room for)
    }
    const uint2 pixel = uint2(word & 0x3FFFu, (word >> 14u) & 0x3FFFu);
    const uint other = word >> 28u;
    const uint groups = read_texture_uint(extras.sample_groups).Load(int3(int2(pixel), 0));
    const uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(pixel), 0));
    const bool drawn = vis.x != 0u;
    // The own surface: as shade_pixel's, and what its turn would lend (shade_surface's own turn).
    Hit s = no_hit();
    float4 lent = float4(0.0, 0.0, 0.0, 0.0);
    bool lendable = false;
    SunLent sun_lent = no_sun_lent();
    float3 own_n = float3(0.0, 1.0, 0.0);
    if (drawn) {
        s = surface_at(f, extras, float4(float2(pixel) + 0.5, 0.5, 1.0), vis);
    }
    // (Past far_start the own surface may be the far field's voxels, whose turn lends nothing.)
    if (drawn && !((extras.far_on & 1u) != 0u && length(s.world) > extras.far_start)) {
        if (extras.gi_on != 0 && extras.bounce_on != 0u) { // (else each looks up its own)
            lent = read_texture(extras.bounce).Load(int3(int2(pixel), 0));
            lendable = true;
        }
        ByteAddressBuffer materials = read_buffer(push.materials);
        const uint material_at = push.material_offset + min(s.material, push.material_count) * k_material_bytes;
        const uint material_flags = materials.Load(material_at + 48);
        own_n = s.n;
        if ((material_flags & k_material_two_sided) != 0u && dot(s.face_n, s.world - eye_of(f)) > 0.0) {
            own_n = -own_n;
        }
        const uint look = (s.flags >> k_material_look_shift) & 255u;
        const bool hair = (s.flags & k_material_hair_cards) != 0u && look >= 1u && look <= extras.hair_card_look_count;
        const float canopy = asfloat(materials.Load(material_at + 60));
        const bool blade = (material_flags & k_material_blades) != 0u && !hair;
        const bool leaf = ((canopy > 0.0 && (material_flags & k_material_two_sided) != 0u) || blade) && !hair;
        sun_lent.n = own_n;
        sun_lent.world = s.world;
        if (f.debug_view == k_view_shadow_search || f.debug_view == k_view_shadow_filter) {
            sun_lent.seen = shadow_seen_from_pass(extras, pixel);
        } else {
            sun_lent.sun = sun_from_pass(extras, pixel).x;
        }
        sun_lent.on = !leaf && !hair;
    }
    const float own_far = length(s.world);
    Texture2DMS<uint2> samples = read_texture_ms_uint2(extras.sample_vis);
    const int at = int(group_sample(groups, other));
    const uint2 v = samples.Load(int2(pixel), at);
    const float4 through = float4(float2(pixel) + 0.5 + samples.GetSamplePosition(at), 0.5, 1.0);
    Hit h = no_hit();
    bool beside = false;
    float change = 0.0;
    if (v.x != 0u) {
        h = surface_at(f, extras, through, v);
        h.shading_n = skin_detail(extras, h, skin_wrinkle_normal(extras, h, bent_normal(road_image(extras, h), true)), true, h.detail_variance);
        beside = drawn && abs(length(h.world) - own_far) <= max(0.25, 0.01 * own_far);
        if (drawn && h.instance == s.instance) {
            // (The normal's change across the pixel: shading's own surface measures it against
            // its quad's, which this lane has not; between the pixel's two surfaces of the one
            // instance here, each turned to the eye.)
            const float3 a = dot(h.n, h.world) > 0.0 ? -h.n : h.n;
            const float3 b = dot(own_n, s.world) > 0.0 ? -own_n : own_n;
            change = dot(a - b, a - b);
        }
    }
    const Shaded shaded = shade_surface(f, extras, through, v, h, change, false, false, beside, lent, lendable, sun_lent);
    edges.Store2(edge_light_at(extras) + slot * k_edge_light_bytes, edge_word(shaded.radiance));
}
