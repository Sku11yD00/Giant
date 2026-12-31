// Terrain layers (photoreal part 5a): the ground's materials (renderer.h's
// TerrainLayer), stacked like paint by slope and height, mapped by world
// position: from above, and from the sides too where it is steep
// (triplanar, weights |n|^4, so flat ground takes one sample a texture),
// with a slow variation in brightness against the textures' repeats.
// Painted weights (part 5c-2, GroundTileStore) cover as bands do, the
// larger counting; a textured layer's edge is sharpened by its texture's
// brightness as a height (stones show through sand before the sand ends).
//
// Its own full-size compute pass (not in resolve's pixel shader: code
// there slows every pixel of the frame on WARP, terrain or not). Per pixel
// whose instance has a terrain material: the triangle from the visibility
// buffer (as resolve.slang's surface_at), the layers' colour and roughness
// into `surface` (rgba16_float: rgb, a roughness) and the shading normal
// into `normal` (rgba16_float: xyz, w 1). Other pixels are left as they
// are: resolve reads these only where the material is terrain.
//
// With multisampling a pixel whose own surface is not the ground, but one
// of whose other surfaces is (the ground behind a tree's edge), gets that
// one's, along its sample: resolve shades it with them.
//
// Layout: TerrainPush in src/gpu_layout.h. Fixed loops, unrolled (WARP),
// but the paint table's probe (short: the table is at most half full).
#include "common.slang"
#include "sample_groups.slang"
#include "ground_heights.slang"

struct TerrainPush {
    uint frame;
    uint frame_offset;
    uint vis;            // read: the visibility buffer (rg32_uint)
    uint visible;        // read: the visible list
    uint visible_offset;
    uint instances;
    uint instance_offset;
    uint meshes;
    uint mesh_offset;
    uint materials;      // the frame's material table, the default last
    uint material_offset;
    uint material_count; // bits 0 to 23; bits 24 to 27: the layers' count (1 to k_max_terrain_layers)
    uint layers;         // TerrainLayer each
    uint layers_offset;
    // Far grass (renderer.cpp's far_grass): a word, the kinds (at most 16), then 12 spare bytes,
    // then their gpu::FoliageGrow entries of 256 bytes; k_no_texture: none. Past where a kind grows,
    // the ground takes its colour by how thick it stands there.
    uint foliage;
    uint surface;        // write: rgba16_float, full size
    uint normal;         // write: rgba16_float, full size
    // Multisampling (samples.slang): each pixel's other surfaces (r32_uint;
    // 0xFFFFFFFF: off) and the multisampled visibility buffer they are in.
    uint sample_groups;
    uint sample_vis;
    float camera_y;      // the camera's height (metres above y = 0)
    float2 camera_xz;    // the camera's x and z modulo k_macro_period
    // Painted layers (GroundTileStore): a table, a 16-byte header (the
    // painted tiles' min x, min z, max x, max z) then 16-byte entries (tile
    // x, z, its block's byte offset in the pool or ~0 empty, 0), paint_mask
    // + 1 of them, open addressing by paint_hash; paint_pool k_no_texture: none.
    uint paint_table;
    uint paint_table_offset;
    uint paint_mask;
    uint paint_pool;
    uint paint_samples;
    float paint_spacing; // metres between samples
    int2 paint_tile;     // the tile the camera is over
    float2 paint_origin; // the camera from that tile's corner, metres
};
ConstantBuffer<TerrainPush> push : register(b0);

static const uint k_material_bytes = 64; // gpu::Material; flags at +48
static const uint k_material_terrain = 1u;
static const uint k_no_texture = 0xFFFFFFFFu; // rhi::k_no_descriptor
static const uint k_max_terrain_layers = 8;
static const uint k_terrain_layer_bytes = 144; // gpu::TerrainLayer
// Far tiling: a layer's images go a size up where a repeat gets small on screen: the next size
// fades in from where a repeat is k_far_repeat_pixels across down to k_far_gone of that, counted
// in pixels of a picture k_far_reference_height high (so the ground looks the same at 1080p and
// 4K). Most pixels: one size, one sample a texture.
static const float k_far_repeat_pixels = 64.0;
static const float k_far_gone = 0.5;
static const float k_far_reference_height = 1080.0;
// Ground seen at a grazing angle squeezes the repeats into rows: the pick counts a pixel as up
// to this many times larger there (the root of how stretched its footprint is).
static const float k_far_graze = 2.0;
// A larger size's normal map bends the light this much (lumps metres wide have no shadows to match).
static const float k_far_bump_1 = 0.6;
static const float k_far_bump_2 = 0.35;
static const uint k_layer_mud_painted = 4u; // and its mud (bits 8 to 15) lies only where it is painted
static const uint k_layer_occlusion = 1u; // TerrainLayer::textures.w: the roughness texture's second channel is occlusion
static const uint k_layer_patches = 2u;   // and: its images lie in patches near by
// A larger size's occlusion keeps this much of its pattern (hollows metres wide have no stones to
// match); the rest is the image's average, so the far ground takes as much of the sky, and of a low
// sun (resolve's micro shadows), as the layer's own size would out there.
static const float k_far_occlusion_1 = 0.5;
static const float k_far_occlusion_2 = 0.25;

// A normal folded onto a square (octahedral, about +y: ground normals point up, away from the
// fold's seam), so the normal target's third and fourth are free for the layers' occlusion and
// the far grass's light. resolve.slang unfolds it (ao_octahedral, y and z swapped).
float2 terrain_fold(float3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    return n.y >= 0.0 ? n.xz : (1.0 - abs(n.zx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
}
static const float k_macro_period = 4096.0;   // metres: camera_xz's (renderer.cpp)
// Patches (world::terrain_patch, kept the same: the relief lifts the ground by it): where a layer's
// own size shows from above, its images lie turned a quarter, moved about half a repeat, both or
// neither from one irregular patch to the next, and by two more such rules in larger patches moved
// again and turned a half in patches of their own: sixteen places and four directions, so the same stone does not stand in
// rows a repeat apart. One sample a texture inside a patch, two over its thin edges (four where two cross).
static const float k_patch_repeats = 0.9;
static const float k_patch_edge = 0.01;
static const float2 k_patch_turned = float2(0.37, 0.61);
static const float2 k_patch_moved = float2(0.47, 0.53);
static const float2 k_patch_moved_again = float2(0.25, 0.75);
static const float2 k_patch_half = float2(0.19, 0.71);
static const float k_terrain_min_weight = 0.004;

struct TerrainLayer {
    float3 color;
    float rough;
    uint4 textures; // base colour, normal, roughness and metallic
    float tiling;
    float min_slope;
    float max_slope;
    float slope_blend;
    float min_height;
    float max_height;
    float height_blend;
    float far_tiling;
    float3 uv_offset;
    float far_from;
    uint height_texture; // the height image (k_no_texture: none), read between height_low and height_high
    float height_low;
    float height_high;
};

TerrainLayer load_terrain_layer(uint i) {
    ByteAddressBuffer b = read_buffer(push.layers);
    const uint at = push.layers_offset + i * k_terrain_layer_bytes;
    TerrainLayer l;
    const float4 cr = asfloat(b.Load4(at));
    l.color = cr.rgb;
    l.rough = cr.a;
    l.textures = b.Load4(at + 16);
    const float4 a = asfloat(b.Load4(at + 32));
    l.tiling = max(a.x, 0.05);
    l.min_slope = a.y;
    l.max_slope = a.z;
    l.slope_blend = a.w;
    const float4 h = asfloat(b.Load4(at + 48));
    l.min_height = h.x;
    l.max_height = h.y;
    l.height_blend = h.z;
    l.far_tiling = h.w;
    const float4 o = asfloat(b.Load4(at + 64));
    l.uv_offset = o.xyz;
    l.far_from = o.w;
    l.height_texture = b.Load(at + 92);
    const uint between = b.Load(at + 108);
    l.height_low = float(between & 0xffffu) / 65535.0;
    l.height_high = float(between >> 16) / 65535.0;
    return l;
}

// A layer's uv offsets at a size up (1 or 2: tiling * far_tiling, and * far_tiling again):
// x, y, z as uv_offset, and from above (turned): the offset's u and v, the turn's cosine and sine.
float3 terrain_far_offset(uint i, uint size) {
    return asfloat(read_buffer(push.layers).Load3(push.layers_offset + i * k_terrain_layer_bytes + 64 + size * 16));
}
float4 terrain_far_top(uint i, uint size) {
    return asfloat(read_buffer(push.layers).Load4(push.layers_offset + i * k_terrain_layer_bytes + 96 + size * 16));
}

// Which sizes of a layer's images show where a pixel counts as `pick_size` metres, `distance`
// metres off: `size` (0: its own tiling, 1 and 2: far_tiling times larger each) and how much of
// the next one (0: none). far_tiling is 1 (off) or 2 and more, so a size is gone before the one
// after the next begins.
void terrain_far_sizes(TerrainLayer l, float pick_size, float distance, out uint size, out float next) {
    size = 0u;
    next = 0.0;
    if (l.far_tiling > 1.01) {
        float repeat_pixels = l.tiling / max(pick_size, 1e-6);
        const float gone = k_far_repeat_pixels * k_far_gone;
        if (repeat_pixels <= gone) {
            size = 1u;
            repeat_pixels *= l.far_tiling;
            if (repeat_pixels <= gone) {
                size = 2u;
                repeat_pixels = k_far_repeat_pixels; // (the last size: stays)
            }
        }
        next = size < 2u ? 1.0 - smoothstep(gone, k_far_repeat_pixels, repeat_pixels) : 0.0;
        if (l.far_from > 0.0) {
            // Not before far_from metres (a quarter of it to come in).
            const float open = saturate((distance - l.far_from) / (0.25 * l.far_from));
            if (open < 1.0) {
                next = size > 0u ? open : min(next, open);
                size = 0u;
            }
        }
        next = next < 0.004 ? 0.0 : (next > 0.996 ? 1.0 : next);
    }
}

// A point on x and z turned by (cosine, sine): the uvs of a size seen from above.
float2 terrain_turn(float2 xz, float2 turn) {
    return float2(turn.x * xz.x - turn.y * xz.y, turn.y * xz.x + turn.x * xz.y);
}

static const uint k_paint_empty = 0xFFFFFFFFu;
static const uint k_paint_bytes = 8; // a sample: layers 1 to 7, a spare
// How sharp a textured layer's edge is (a part of its coverage's ramp):
// its texture's bright parts (high, as stones over sand) cover first.
static const float k_height_blend = 0.3;

// GroundTileStore's terrain_paint_hash.
uint paint_hash(int x, int z) {
    uint h = (uint(x) * 0x9E3779B1u) ^ (uint(z) * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h;
}

// The byte offset of tile (x, z)'s block in the pool, or k_paint_empty.
uint paint_block(int x, int z) {
    ByteAddressBuffer table = read_buffer(push.paint_table);
    uint at = paint_hash(x, z) & push.paint_mask;
    // At most half full: a probe or two.
    for (uint k = 0; k <= push.paint_mask; ++k) {
        const uint4 e = table.Load4(push.paint_table_offset + 16 + at * 16); // after the header
        if (e.z == k_paint_empty) {
            return k_paint_empty;
        }
        if (int(e.x) == x && int(e.y) == z) {
            return e.z;
        }
        at = (at + 1) & push.paint_mask;
    }
    return k_paint_empty;
}

int floor_div(int v, int n) {
    return v >= 0 ? v / n : -((-v + n - 1) / n);
}

// The painted weights at sample `l` (counted from the camera's tile's
// corner): layers 1 to 4 in `lo`, 5 to 7 in `hi` (w spare).
void paint_sample(int2 l, out float4 lo, out float4 hi) {
    const int n = int(push.paint_samples);
    const int2 t = int2(floor_div(l.x, n), floor_div(l.y, n));
    const uint block = paint_block(push.paint_tile.x + t.x, push.paint_tile.y + t.y);
    if (block == k_paint_empty) {
        lo = float4(0.0, 0.0, 0.0, 0.0);
        hi = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    const int2 i = l - t * n;
    const uint2 v = read_buffer(push.paint_pool).Load2(block + uint(i.y * n + i.x) * k_paint_bytes);
    lo = float4(float(v.x & 255u), float((v.x >> 8) & 255u), float((v.x >> 16) & 255u), float(v.x >> 24)) / 255.0;
    hi = float4(float(v.y & 255u), float((v.y >> 8) & 255u), float((v.y >> 16) & 255u), float(v.y >> 24)) / 255.0;
}

// The painted weights at a point (camera-relative x and z), bilinear
// between samples (and across tiles: a tile's last and the next's first).
void paint_at(float2 xz, out float4 lo, out float4 hi) {
    lo = float4(0.0, 0.0, 0.0, 0.0);
    hi = float4(0.0, 0.0, 0.0, 0.0);
    if (push.paint_pool == k_no_texture) {
        return;
    }
    const float2 s = (push.paint_origin + xz) / push.paint_spacing;
    const float2 base = floor(s);
    const float2 f = s - base;
    const int2 b = int2(base);
    // Away from every painted tile (the table's header holds their bounds): none.
    const int n = int(push.paint_samples);
    const int4 bounds = asint(read_buffer(push.paint_table).Load4(push.paint_table_offset));
    const int2 first = push.paint_tile + int2(floor_div(b.x, n), floor_div(b.y, n));
    const int2 last = push.paint_tile + int2(floor_div(b.x + 1, n), floor_div(b.y + 1, n));
    if (last.x < bounds.x || last.y < bounds.y || first.x > bounds.z || first.y > bounds.w) {
        return;
    }
    [unroll]
    for (uint k = 0; k < 4; ++k) {
        const int2 d = int2(int(k & 1u), int(k >> 1));
        const float w = (d.x == 1 ? f.x : 1.0 - f.x) * (d.y == 1 ? f.y : 1.0 - f.y);
        if (w > 0.0) {
            float4 a;
            float4 c;
            paint_sample(b + d, a, c);
            lo += w * a;
            hi += w * c;
        }
    }
}

// 1 inside [lo, hi], fading to 0 over `soft` centred on each edge.
float terrain_band(float x, float lo, float hi, float soft) {
    const float s = max(soft, 1e-3);
    return saturate((x - lo) / s + 0.5) * saturate((hi - x) / s + 0.5);
}

// Value noise (0 to 1) over x and z, `cells` cells a period (it wraps
// with k_macro_period, as camera_xz does).
float terrain_noise(float2 p, float cells) {
    const float2 q = p * (cells / k_macro_period);
    const float2 i = floor(q);
    const float2 t = q - i;
    const float2 u = t * t * (3.0 - 2.0 * t);
    const uint n = uint(cells);
    const uint2 c0 = uint2(fmod(i + cells * 64.0, cells));
    const uint2 c1 = (c0 + 1u) % n;
    const float a = float(hash(c0.x + c0.y * 7919u) & 0xFFFFu) / 65535.0;
    const float b = float(hash(c1.x + c0.y * 7919u) & 0xFFFFu) / 65535.0;
    const float c = float(hash(c0.x + c1.y * 7919u) & 0xFFFFu) / 65535.0;
    const float d = float(hash(c1.x + c1.y * 7919u) & 0xFFFFu) / 65535.0;
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// world::terrain_patch's noise: 0 to 1 over x and z, `cells` cells a period.
float patch_noise(float2 p, uint cells, uint salt) {
    const float n = float(cells);
    const float2 q = p * (n / k_macro_period);
    const float2 i = floor(q);
    const float2 t = q - i;
    const float2 u = t * t * (3.0 - 2.0 * t);
    // (Wrapped in whole numbers: a float remainder may land on `cells` itself.)
    const uint2 c0 = uint2(int2(i) + int(cells) * 64) % cells;
    const uint2 c1 = (c0 + 1u) % cells;
    const float a = float(hash(c0.x + c0.y * 7919u + salt) & 0xFFFFu) / 65535.0;
    const float b = float(hash(c1.x + c0.y * 7919u + salt) & 0xFFFFu) / 65535.0;
    const float c = float(hash(c0.x + c1.y * 7919u + salt) & 0xFFFFu) / 65535.0;
    const float d = float(hash(c1.x + c1.y * 7919u + salt) & 0xFFFFu) / 65535.0;
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// How much a layer of `tiling` lies turned a quarter (x), moved (y), moved again (z) and turned a
// half (w) at xz (metres, camera_xz added).
float4 terrain_patch(float2 xz, float tiling) {
    const uint cells = uint(clamp(round(k_macro_period / (k_patch_repeats * tiling)), 4.0, 16384.0));
    const float4 n = float4(patch_noise(xz, cells, 0x51u), patch_noise(xz, max(cells * 7u / 9u, 4u), 0xA3u),
                            patch_noise(xz, min(cells * 11u / 9u, 16384u), 0x1Du), patch_noise(xz, min(cells * 10u / 9u, 16384u), 0x77u));
    const float4 s = smoothstep(0.5 - k_patch_edge, 0.5 + k_patch_edge, n);
    // (The last hundredths are one way: no second sample for a weight nobody sees.)
    float4 p = float4(s.x < 0.02 ? 0.0 : (s.x > 0.98 ? 1.0 : s.x), s.y < 0.02 ? 0.0 : (s.y > 0.98 ? 1.0 : s.y),
                      s.z < 0.02 ? 0.0 : (s.z > 0.98 ? 1.0 : s.z), s.w < 0.02 ? 0.0 : (s.w > 0.98 ? 1.0 : s.w));
    // (Two rules' edges at most cross at a place: a third and fourth there are whole, so four ways at most.)
    uint edges = 0u;
    [unroll]
    for (uint k = 0; k < 4; ++k) {
        if (p[k] > 0.0 && p[k] < 1.0) {
            edges += 1u;
            if (edges > 2u) p[k] = p[k] >= 0.5 ? 1.0 : 0.0;
        }
    }
    return p;
}
// The way most of a patch lies (terrain_patch's), and how much of the ground lies a way there.
uint terrain_patch_way(float4 patch) {
    return (patch.x > 0.5 ? 1u : 0u) | (patch.y > 0.5 ? 2u : 0u) | (patch.z > 0.5 ? 4u : 0u) | (patch.w > 0.5 ? 8u : 0u);
}
float terrain_patch_weight(float4 patch, uint way) {
    return ((way & 1u) != 0u ? patch.x : 1.0 - patch.x) * ((way & 2u) != 0u ? patch.y : 1.0 - patch.y) *
           ((way & 4u) != 0u ? patch.z : 1.0 - patch.z) * ((way & 8u) != 0u ? patch.w : 1.0 - patch.w);
}

// Across a patch's edge whole stones win: the ways' shares of a pixel (`w`: up to four, adding up
// to 1, 0 for a way not there) by how high each way's image stands there (`h`: 0 to 1: the layer's
// height image where it has one, else its colour's brightness against its average), so the higher one covers the other over most of the edge and
// two different stones are not seen through each other. `sharp` 0: the plain shares (where the
// edge is a pixel or two wide, far off: no hard line to crawl), 1: all of it. As
// world::terrain_patch_shares.
static const float k_patch_height = 1.0;    // how far a way a whole image higher reaches into the other's side mid-edge, in shares
static const float k_patch_soft = 0.25;     // the shares over which one way gives over to the next, mid-edge
static const float k_patch_soft_rim = 0.6;  // and towards where a way ends: a stone there fades out, not cut off on a line
float4 terrain_patch_shares(float4 w, float4 h, float sharp) {
    const float4 there = step(1e-6, w);
    // (A height counts fully mid-edge and not at all where its way ends or holds everything.)
    const float4 middle = saturate(4.0 * w * (1.0 - w));
    const float4 e = w + k_patch_height * h * middle;
    const float4 held = lerp(float4(-1.0, -1.0, -1.0, -1.0), e, there);
    const float top = max(max(held.x, held.y), max(held.z, held.w));
    const float soft = lerp(k_patch_soft_rim, k_patch_soft, max(max(middle.x, middle.y), max(middle.z, middle.w)));
    const float4 over = max(e - (top - soft), 0.0) * there;
    const float sum = over.x + over.y + over.z + over.w;
    return sum > 0.0 ? lerp(w, over / sum, saturate(sharp)) : w;
}
// How wide a patch's edge is, in repeats (about: the noise crosses k_patch_edge either side in this much).
static const float k_patch_edge_repeats = 0.03;

// Whether a layer's images lie in patches (world::terrain_layer_patches), and it has any.
bool terrain_patched(TerrainLayer l) {
    return (l.textures.w & k_layer_patches) != 0u && l.far_tiling > 1.01 && (l.textures.x != k_no_texture || l.textures.y != k_no_texture || l.textures.z != k_no_texture);
}

// A way's place from above (bits: 1 turned a quarter, 2 moved, 4 moved again, 8 turned a half:
// world::terrain_patch_uv) from the plain one's (offset u, v; cosine, sine).
float4 terrain_patch_lie(float4 plain, uint way) {
    float4 lie = plain;
    if ((way & 1u) != 0u) lie = float4(plain.y + k_patch_turned.x, k_patch_turned.y - plain.x, 0.0, -1.0);
    if ((way & 8u) != 0u) lie = float4(k_patch_half - lie.xy, -lie.zw);
    if ((way & 2u) != 0u) lie.xy += k_patch_moved;
    if ((way & 4u) != 0u) lie.xy += k_patch_moved_again;
    return lie;
}

float4 terrain_sample(uint descriptor, float2 uv, float2 gx, float2 gy) {
    return read_texture_nonuniform(descriptor).SampleGrad(get_sampler(k_sampler_anisotropic_wrap), uv, gx, gy);
}

// Whether a visibility buffer entry (x 0: nothing drawn) is of an instance
// with a terrain material.
// What a visibility buffer entry is to this pass: 0 nothing of its, 1 the ground, 2 a laid instance
// (a road, not itself the ground: its soft edge takes the ground's shading under it, cs_terrain),
// 3 something standing on the ground that the ground creeps up (seam_shows).
// `flags`: its material's.
uint ground_kind(uint2 vis, out uint flags) {
    flags = 0u;
    if (vis.x == 0u) {
        return 0u;
    }
    const uint instance = read_buffer(push.visible).Load(push.visible_offset + (vis.x - 1) * 8);
    const uint material = read_buffer(push.instances).Load(push.instance_offset + instance * k_instance_bytes + 52);
    const uint material_at = push.material_offset + min(material & k_material_index_mask, push.material_count & 0xFFFFFFu) * k_material_bytes;
    flags = read_buffer(push.materials).Load(material_at + 48);
    if ((flags & k_material_terrain) != 0u) {
        return 1u;
    }
    if ((material & 0x40000000u) != 0u) { // (laid: gpu::k_laid_bit)
        return 2u;
    }
    return (flags & k_material_seam_bits) != 0u && (material & (k_blotches_own_bit | k_blotches_none_bit)) == 0u ? 3u : 0u;
}
bool is_ground(uint2 vis) {
    uint flags;
    return ground_kind(vis, flags) == 1u;
}

// --- Far grass (foliage.slang's growing rules, read from its kinds' gpu::FoliageGrow) ---

static const uint k_foliage_empty = 0xFFFFFFFFu;
static const uint k_foliage_grow_bytes = 256;
static const uint k_foliage_mask_side = 128; // renderer.h's k_foliage_mask_side
static const uint k_max_far_kinds = 16;
// A meadow seen from afar is darker than one blade in the sun: the blades shade each other and the
// ground between. Its colour is taken this much (a blade's turned faces and its darker foot), and the
// sun and sky reach it this much (k_far_grass_light, as shading's grass_through does under the blades
// near by): together 0.15 of one lit blade's colour, and the ground's grey shine dimmed with it.
// (Measured on the PC at 4K, by colour alone: at 0.75 the far ground read 2.1x the dense blades'
// brightness, at 0.3 1.7x, at 0.15 1.5x (fargrass3 to fargrass6): the rest was its shine, 1.7x the
// blades' and no colour's to dim, on ground lit over twice as much as they are (fargrass6b).)
static const float k_far_grass_shade = 0.5;
static const float k_far_grass_light = 0.3;
// With the blades' own shade off (grass_shade 0) the blades near by stand brighter: the far ground
// takes this much light instead, between by the setting. (fargrass7: at 0.3 with the shade off the
// far ground read 0.87x the blades' brightness on screen, about three quarters of their light.)
static const float k_far_grass_light_unshaded = 0.42;
static const float k_far_grass_roughness = 0.85;
// The ground still seen between far blades lies in their shade: it keeps as much of its light as it
// is seen (the sun comes through the same leaf the eye does), never less than this (the sky's share).
// (fargrass5 on the PC: a quarter of the sunlit soil showing through made up over half of the far
// ground's light, and left it 1.45x the blades' brightness whatever the grass's own colour.)
static const float k_far_ground_light = 0.2;
// A kind with a mask fades out over this many metres past its reach (its tiles end a tile past it).
static const float k_far_mask_fade = 48.0;

uint far_hash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float far_unit(uint seed, int i, int j, uint k) {
    const uint h = far_hash(far_hash(far_hash(seed ^ (k * 0x9E3779B9u)) ^ uint(i)) ^ (uint(j) * 0x85EBCA77u));
    return float(h >> 8) * (1.0 / 16777216.0);
}

// foliage.slang's foliage_clump for the kind at `at`.
float far_clump(ByteAddressBuffer t, uint at, float x, float z) {
    const float size = asfloat(t.Load(at + 92u));
    if (!(size > 0.0)) {
        return 1.0;
    }
    const float gx = (x + asfloat(t.Load(at + 132u))) / size;
    const float gz = (z + asfloat(t.Load(at + 136u))) / size;
    const float fx = floor(gx), fz = floor(gz);
    const int i = asint(t.Load(at + 124u)) + int(fx), j = asint(t.Load(at + 128u)) + int(fz);
    const float tx = gx - fx, tz = gz - fz;
    const float sx = tx * tx * (3.0 - 2.0 * tx), sz = tz * tz * (3.0 - 2.0 * tz);
    const uint s = t.Load(at + 44u) ^ 0x5bd1e995u;
    const float a = far_unit(s, i, j, 7u), b = far_unit(s, i + 1, j, 7u);
    const float c = far_unit(s, i, j + 1, 7u), d = far_unit(s, i + 1, j + 1, 7u);
    const float ab = a + (b - a) * sx;
    return ab + ((c + (d - c) * sx) - ab) * sz;
}

// The mask's texel (all masked kinds' bits) at camera-relative (x, z), read through the kind at `at`
// (every masked kind shares the table, pool and tile): -1 no mask tile there.
int far_mask(ByteAddressBuffer t, uint at, float x, float z) {
    const uint pool = t.Load(at + 220u);
    if (pool == k_foliage_empty) {
        return -1;
    }
    const float texel = asfloat(t.Load(at + 224u));
    const float gx = x + asfloat(t.Load(at + 200u)), gz = z + asfloat(t.Load(at + 204u));
    const int2 l = int2(int(floor(gx / texel)), int(floor(gz / texel)));
    const int n = int(k_foliage_mask_side);
    const int2 tl = int2(floor_div(l.x, n), floor_div(l.y, n));
    const int tx = asint(t.Load(at + 192u)) + tl.x, tz = asint(t.Load(at + 196u)) + tl.y;
    uint h = (uint(tx) * 0x9E3779B1u) ^ (uint(tz) * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    const uint table = t.Load(at + 208u), offset = t.Load(at + 212u), mask = t.Load(at + 216u);
    ByteAddressBuffer tb = read_buffer(table);
    uint slot = h & mask;
    uint block = k_foliage_empty;
    for (uint k = 0; k <= mask; ++k) {
        const uint4 e = tb.Load4(offset + 16 + slot * 16);
        if (e.z == k_foliage_empty) {
            break;
        }
        if (int(e.x) == tx && int(e.y) == tz) {
            block = e.z;
            break;
        }
        slot = (slot + 1) & mask;
    }
    if (block == k_foliage_empty) {
        return -1;
    }
    const int2 i = l - tl * n;
    const uint a = block + uint(i.y * n + i.x) * 2u;
    const uint word = read_buffer(pool).Load(a & ~3u);
    return int((a & 2u) != 0u ? word >> 16 : word & 0xFFFFu);
}

// Past where each dense kind grows (the last third of its reach, where its grown clumps thin out, and
// on), the ground takes the kind's colour from afar (renderer.cpp's far_grass: its material's colour
// with its texture's cut-out average) by how much of the ground its leaf hides there by its own rules
// (leaf a square metre, clumps, height, slope, mask), more where the view grazes: a meadow stays a
// meadow to the horizon instead of ending in a line. Kinds together hide 1 - (1 - w1)(1 - w2)...,
// coloured by their shares. Returns how much of the ground they hide (its bumps are flattened by it).
float far_grass(float3 world, float3 geo, float height, inout float3 color, inout float roughness, out float light) {
    light = 1.0;
    ByteAddressBuffer t = read_buffer(push.foliage);
    const uint kinds = min(t.Load(0u), k_max_far_kinds);
    const float d = length(world.xz);
    // (Looking along the ground, the blades between hide more of it.)
    const float view_cos = max(abs(dot(geo, world)) / max(length(world), 1e-3), 0.2);
    const float2 xz = world.xz + push.camera_xz;
    bool mask_known = false;
    int mask_texel = -1;
    float bare = 1.0, weight = 0.0;
    float3 sum = float3(0.0, 0.0, 0.0);
    float lit = 0.0;
    [loop] for (uint k = 0u; k < kinds; ++k) {
        const uint at = 16u + k * k_foliage_grow_bytes;
        const float reach = asfloat(t.Load(at + 100u));
        const float from = reach * (2.0 / 3.0);
        const float tint = asfloat(t.Load(at + 236u));
        if (!(tint > 0.0) || !(reach > 0.0) || d < from) {
            continue;
        }
        const float ramp = saturate((d - from) / max(reach - from, 1e-3));
        if (!(height >= asfloat(t.Load(at + 68u)) && height <= asfloat(t.Load(at + 72u)))) {
            continue;
        }
        if (!(geo.y <= asfloat(t.Load(at + 76u)) + 1e-5 && geo.y >= asfloat(t.Load(at + 80u)) - 1e-5)) {
            continue;
        }
        const uint bits = t.Load(at + 240u);
        float keep = 1.0;
        const uint mask_bit = t.Load(at + 228u);
        if (mask_bit != k_foliage_empty) {
            if (!mask_known) {
                mask_known = true;
                mask_texel = far_mask(t, at, world.x, world.z);
            }
            if (mask_texel < 0) {
                // No mask tile: only a kind kept out of water alone takes it as grown (bit 0).
                if ((bits & 1u) == 0u) {
                    continue;
                }
            } else if (((uint(mask_texel) >> mask_bit) & 1u) == 0u) {
                continue;
            } else if ((bits & 1u) == 0u) {
                // The mask's tiles end a tile past the reach: fade out before them, not in a line.
                keep = saturate((reach + k_far_mask_fade - d) / k_far_mask_fade);
            }
        }
        float leaf = tint;
        const float clumping = asfloat(t.Load(at + 96u));
        if (clumping > 0.0) {
            leaf *= 1.0 - clumping + clumping * far_clump(t, at, world.x, world.z);
        }
        const float w = (1.0 - exp(-leaf / view_cos)) * ramp * keep;
        if (!(w > 0.0)) {
            continue;
        }
        // The blades' own shade of the ground (shading's grass_through) fades out over the reach's
        // last twelfth (its grid holds every reach): the far look's darkening takes over as it goes
        // (bits 8 to 15: its strength).
        const float shade_set = float((bits >> 8) & 0xFFu) * (1.0 / 255.0);
        const float near_shade = saturate((1.0 - ramp) * 4.0) * shade_set;
        const float far_light = lerp(k_far_grass_light_unshaded, k_far_grass_light, shade_set);
        const float3 kc = asfloat(uint3(t.Load(at + 244u), t.Load(at + 248u), t.Load(at + 252u)));
        // (Its colour as lit: the shade and the light together; the light's share is taken back below.)
        sum += w * kc * lerp(k_far_grass_shade * far_light, 1.0, near_shade);
        lit += w * lerp(far_light, 1.0, near_shade);
        weight += w;
        bare *= 1.0 - w;
    }
    const float hidden = 1.0 - bare;
    if (hidden > 0.0 && weight > 0.0) {
        // Clump-sized brightness drifts (2 m and 1 m cells): no flat sheet from afar.
        const float fuzz = terrain_noise(xz, 2048.0) * 0.6 + terrain_noise(xz, 4096.0) * 0.4;
        // Shading multiplies the whole ground here by `light` (its shine too): the colour is the look
        // wanted, lit, over it, so soil and grass keep their shares whatever the cover.
        light = lerp(1.0, lit / weight, hidden);
        color = lerp(color * max(bare, k_far_ground_light), sum / weight * lerp(0.88, 1.12, fuzz), hidden) / light;
        roughness = lerp(roughness, k_far_grass_roughness, hidden);
    }
    return hidden;
}

// How far (metres) a point of a laid mesh's upright wall lies under the wall's top:
// the wall's quads have a bottom corner straight under a top one, two of any triangle's three.
// 0 where none is (a wall simplified further).
float wall_drop(float3 a, float3 b, float3 c, float3 at) {
    float3 p = a, q = b;
    float gap = dot(a.xz - b.xz, a.xz - b.xz);
    const float bc = dot(b.xz - c.xz, b.xz - c.xz), ca = dot(c.xz - a.xz, c.xz - a.xz);
    if (bc < gap) { p = b; q = c; gap = bc; }
    if (ca < gap) { p = c; q = a; gap = ca; }
    if (gap > 1e-4) {
        return 0.0;
    }
    // The top edge runs in the wall's plane from the upper of the pair, as the triangle's third
    // corner's edge does: along that edge from whichever of the pair it is level with.
    const float3 r = all(p == a) ? (all(q == b) ? c : b) : (all(p == b) ? a : b);
    const float high = max(p.y, q.y), low = min(p.y, q.y);
    const float2 run = r.xz - p.xz;
    const float along = saturate(dot(at.xz - p.xz, run) / max(dot(run, run), 1e-8));
    const float from = abs(r.y - high) < abs(r.y - low) ? high : low;
    const float edge = lerp(from, r.y, along) + (from == low ? high - low : 0.0);
    return clamp(edge - at.y, 0.0, high - low);
}

// Whether the ground creeps up what stands on it at a pixel (gpu::TerrainSeam; ground_heights.slang's
// seam_share, whose share resolve.slang works out for each surface it shades: here, only whether any, seam_reach).
// `foot`: seam_share's. Cheapest first: most of what is in view is higher than a lip up.
bool seam_shows(Frame f, uint2 vis, uint flags, uint2 pixel, float2 position, out float4 foot) {
    foot = float4(0.0, 1.0, 0.0, 0.0);
    ByteAddressBuffer extra = read_buffer(push.layers);
    const uint at = push.layers_offset + clamp(push.material_count >> 24, 1u, k_max_terrain_layers) * k_terrain_layer_bytes;
    const uint2 head = extra.Load2(at);
    if (head.y == 0u) {
        return false;
    }
    const float d = read_texture_float(head.x).Load(int3(int2(pixel), 0));
    if (d * k_grime_ground_reach <= f.near_plane) { // (nothing there, or past the heights' reach)
        return false;
    }
    const float2 ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
    const float3 world = (f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz) * (f.near_plane / d);
    const float metres = length(world) * 2.0 / max(f.p11 * f.height, 1e-6);
    const float lip = seam_lip(flags);
    const WaterBed heights = load_ground_heights(extra, at + 16u);
    float up_there;
    float lip_any = lip;
    if (!(seam_reach(heights, world, 0.0, lip_any, 1.0e6, metres, foot, up_there) > 0.0)) {
        return false;
    }
    // (Near its foot: now by its size, and by its flattest corner, as much as any place on the triangle has.)
    const uint2 entry = read_buffer(push.visible).Load2(push.visible_offset + (vis.x - 1) * 8);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + entry.x * k_instance_bytes);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & 0x7FFFFFFFu);
    ByteAddressBuffer pool = read_buffer(f.pool);
    const uint geometry = group_offset(mesh, cluster.group);
    const uint3 corners = cluster_triangle(pool, geometry, cluster, vis.y);
    const float3 up = float3(0.0, 1.0, 0.0);
    const float n_y = min(min(safe_normalize(to_world_normal(inst, cluster_normal(pool, geometry, cluster, corners.x)), up).y,
                              safe_normalize(to_world_normal(inst, cluster_normal(pool, geometry, cluster, corners.y)), up).y),
                          safe_normalize(to_world_normal(inst, cluster_normal(pool, geometry, cluster, corners.z)), up).y);
    // (Any at all: its soil, specks or film, resolve.slang's to work out. The join itself is always the ground's.)
    float lip_own = lip;
    return seam_reach(heights, world, n_y, lip_own, mesh.bounds.w * inst.max_scale, metres, foot, up_there) > 0.0;
}

// How much of the ground shows through a laid mesh at a pixel (common.slang's laid_ground_share
// of its triangle's corners' softness there): 0 away from a soft edge.
float laid_share(Frame f, uint2 vis, float2 position) {
    const uint2 entry = read_buffer(push.visible).Load2(push.visible_offset + (vis.x - 1) * 8);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + entry.x * k_instance_bytes);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & 0x7FFFFFFFu);
    ByteAddressBuffer pool = read_buffer(f.pool);
    const uint geometry = group_offset(mesh, cluster.group);
    const uint3 corners = cluster_triangle(pool, geometry, cluster, vis.y);
    float3 soft;
    laid_uv(cluster_uv(pool, geometry, cluster, corners.x), soft.x);
    laid_uv(cluster_uv(pool, geometry, cluster, corners.y), soft.y);
    laid_uv(cluster_uv(pool, geometry, cluster, corners.z), soft.z);
    if (!any(soft > 0.0)) {
        return 0.0;
    }
    const float3 a = to_world(inst, cluster_position(pool, geometry, cluster, corners.x));
    const float3 b = to_world(inst, cluster_position(pool, geometry, cluster, corners.y));
    const float3 c = to_world(inst, cluster_position(pool, geometry, cluster, corners.z));
    const float2 ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
    const float3 dir = f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
    const float3 w = on_triangle(plane_barycentrics(dir, a, b, c).xyz);
    const float3 world = a * w.x + b * w.y + c * w.z;
    return laid_ground_share(dot(soft, w), world.xz + push.camera_xz);
}

// The normal image's w where the ground is shaded under a seam (resolve.slang's; a road's edge: 0 to -1).
static const float k_seam_mark = 2.0;

[shader("compute")]
[numthreads(8, 8, 1)]
void cs_terrain(uint3 id : SV_DispatchThreadID) {
    const Frame f = load_frame(push.frame, push.frame_offset);
    if (float(id.x) >= f.width || float(id.y) >= f.height) {
        return;
    }
    uint2 vis = read_texture_uint2(push.vis).Load(int3(int2(id.xy), 0));
    float2 position = float2(id.xy) + 0.5;
    // The pixel's own surface: the ground, or a laid mesh's soft edge where the ground shows
    // through it (its share: laid_share). Else the ground among the pixel's other samples.
    uint own_flags;
    const uint own = ground_kind(vis, own_flags);
    float laid_ground = -1.0; // (not a laid mesh's)
    float4 foot = float4(0.0, 1.0, 0.0, 0.0); // (where the ground creeps up something: its normal, metres up from it)
    if (own == 2u) {
        laid_ground = laid_share(f, vis, position);
    } else if (own == 3u) {
        laid_ground = seam_shows(f, vis, own_flags, id.xy, position, foot) ? k_seam_mark : 0.0;
    }
    bool ground = own == 1u || laid_ground > 0.0;
    uint groups = 0u;
    if (!ground && push.sample_groups != k_no_texture) {
        groups = read_texture_uint(push.sample_groups).Load(int3(int2(id.xy), 0));
        Texture2DMS<uint2> samples = read_texture_ms_uint2(push.sample_vis);
        [loop] for (uint g = 0u; g < 3u && !ground; ++g) {
            if (group_samples(groups, g) == 0u) {
                break;
            }
            const int at = int(group_sample(groups, g));
            const uint2 v = samples.Load(int2(id.xy), at);
            if (is_ground(v)) {
                vis = v;
                position += samples.GetSamplePosition(at);
                ground = true;
            }
        }
    }
    if (!ground) {
        if (own >= 2u || groups != 0u) {
            // (A laid mesh, or what stands on the ground, with none of the ground showing here, the pixel's own
            // surface or another of its samples': resolve.slang reads that, not what an earlier frame left.)
            write_texture(push.normal)[id.xy] = float4(0.0, 0.0, 1.0, 2.0); // (2: nothing of the ground's here)
        }
        return; // nothing drawn, or not the ground
    }
    if (own >= 2u && !(laid_ground > 0.0)) {
        laid_ground = -1.0; // (the ground of another sample is shaded: its own, whole)
    }
    const uint2 entry = read_buffer(push.visible).Load2(push.visible_offset + (vis.x - 1) * 8);
    const Instance inst = load_instance(read_buffer(push.instances), push.instance_offset + entry.x * k_instance_bytes);
    // The triangle (resolve.slang's surface_at; the ground does not sway).
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + inst.mesh * k_mesh_bytes);
    const Cluster cluster = load_cluster(read_buffer_nonuniform(mesh.clusters), entry.y & 0x7FFFFFFFu); // (the ground is never skin relief)
    ByteAddressBuffer pool = read_buffer(f.pool);
    const uint geometry = group_offset(mesh, cluster.group);
    const uint3 corners = cluster_triangle(pool, geometry, cluster, vis.y);
    const float3 a = to_world(inst, cluster_position(pool, geometry, cluster, corners.x));
    const float3 b3 = to_world(inst, cluster_position(pool, geometry, cluster, corners.y));
    const float3 c3 = to_world(inst, cluster_position(pool, geometry, cluster, corners.z));
    const float2 ndc = float2((position.x / f.width) * 2.0 - 1.0, 1.0 - (position.y / f.height) * 2.0);
    const float3 dir = f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
    const float3 w3 = on_triangle(plane_barycentrics(dir, a, b3, c3).xyz);
    const float3 object_normal = cluster_normal(pool, geometry, cluster, corners.x) * w3.x +
                                 cluster_normal(pool, geometry, cluster, corners.y) * w3.y +
                                 cluster_normal(pool, geometry, cluster, corners.z) * w3.z;
    float3 geo = safe_normalize(to_world_normal(inst, object_normal), float3(0.0, 1.0, 0.0));
    const float3 object_normal_world = geo;
    float3 world = a * w3.x + b3 * w3.y + c3 * w3.z; // camera-relative
    // Creeping up something: shaded as the ground at its foot, on that thing's own plane.
    const bool seam = own == 3u && laid_ground > 0.0;
    // A road's wall is the ground beside it, not a cliff's layers: shaded as level ground, the wall
    // laid out flat from its top (else its layers, laid from above, run down it in streaks).
    // (Upright ones only: a bank down over a crater, however steep, is lit by its own slope.)
    const bool wall = !seam && laid_ground > 0.0 && geo.y < 0.1;
    float3 seen_n = geo; // the plane the footprint is taken on
    float2 out_of_wall = float2(0.0, 0.0);
    if (seam) {
        geo = foot.xyz;
        seen_n = safe_normalize(cross(b3 - a, c3 - a), geo);
        seen_n = dot(seen_n, object_normal_world) < 0.0 ? -seen_n : seen_n;
    } else if (wall) {
        seen_n = safe_normalize(cross(b3 - a, c3 - a), geo);
        out_of_wall = safe_normalize(float3(geo.x, 0.0, geo.z), float3(1.0, 0.0, 0.0)).xz;
        geo = float3(0.0, 1.0, 0.0);
    }
    // (A laid mesh's soft edge is shaded as the ground under it, and how much of the ground shows
    // goes, negative, where the ground's own pixels keep far grass's light: resolve.slang mixes
    // the road's look with it by that.)
    const float pixel_size = length(world) * 2.0 / max(f.p11 * f.height, 1e-6);
    const float3 dir_dx = dir + f.ray_x.xyz * (2.0 / f.width);
    const float3 dir_dy = dir - f.ray_y.xyz * (2.0 / f.height);

    const uint count = clamp(push.material_count >> 24, 1u, k_max_terrain_layers);
    const float slope = degrees(acos(saturate(abs(geo.y))));
    const float height = world.y + push.camera_y;
    // The footprint: the neighbours' rays met with the surface's plane.
    const float plane = dot(world, seen_n);
    const float ddx_n = dot(dir_dx, seen_n);
    const float ddy_n = dot(dir_dy, seen_n);
    float3 dpdx = abs(ddx_n) > 1e-6 ? dir_dx * (plane / ddx_n) - world : float3(pixel_size, 0.0, 0.0);
    float3 dpdy = abs(ddy_n) > 1e-6 ? dir_dy * (plane / ddy_n) - world : float3(0.0, 0.0, pixel_size);
    // (Grazing: no longer than a few hundred pixels' worth.)
    const float longest = pixel_size * 256.0;
    // What far tiling picks a layer's size by: the pixel at the reference height, larger where the
    // ground is seen at a grazing angle (set below, once the footprint is known).
    const float distance = length(world);
    float pick_size = distance * 2.0 / max(f.p11 * k_far_reference_height, 1e-6);
    if (dot(dpdx, dpdx) > longest * longest) dpdx = normalize(dpdx) * longest;
    if (dot(dpdy, dpdy) > longest * longest) dpdy = normalize(dpdy) * longest;
    pick_size *= clamp(sqrt(max(length(dpdx), length(dpdy)) / max(pixel_size, 1e-6)), 1.0, k_far_graze);
    if (wall) {
        dpdx = float3(dpdx.x - out_of_wall.x * dpdx.y, 0.0, dpdx.z - out_of_wall.y * dpdx.y);
        dpdy = float3(dpdy.x - out_of_wall.x * dpdy.y, 0.0, dpdy.z - out_of_wall.y * dpdy.y);
        const float drop = wall_drop(a, b3, c3, world);
        world.x += out_of_wall.x * drop;
        world.z += out_of_wall.y * drop;
    } else if (seam) {
        // The ground's pattern folded up its side: seen from above, a wall would stretch one line of it.
        const float2 side = seen_n.xz / max(length(seen_n.xz), 1e-3) * (1.0 - saturate(seen_n.y));
        dpdx.xz -= side * dpdx.y;
        dpdy.xz -= side * dpdy.y;
        world.xz -= side * foot.w;
    }
    // Painted weights here (layers 1 to 7).
    float4 paint_lo;
    float4 paint_hi;
    paint_at(world.xz, paint_lo, paint_hi);
    // The stack: each layer covers what is under it where its bands hold,
    // or as far as it is painted (the larger), its edge sharpened by its
    // texture's height.
    float w[k_max_terrain_layers];
    float soil = 0.0; // how much of it is bare soil that rain turns to mud
    [unroll]
    for (uint i = 0; i < k_max_terrain_layers; ++i) {
        w[i] = 0.0;
        if (i < count) {
            const TerrainLayer l = load_terrain_layer(i);
            float c = 1.0;
            if (i > 0u) {
                const float4 four = i <= 4u ? paint_lo : paint_hi;
                const float painted = four[(i - 1u) & 3u];
                c = max(terrain_band(slope, l.min_slope, l.max_slope, l.slope_blend) *
                            terrain_band(height, l.min_height, l.max_height, l.height_blend),
                        painted);
                if (c > 0.0 && c < 1.0 && l.textures.x != k_no_texture) {
                    // Height: the texture's brightness against its average
                    // (its coarsest level), from above.
                    // (As the image lies there: the way most of its patch has, so the edge follows the stones drawn.)
                    const float inv = 1.0 / l.tiling;
                    uint way = 0u;
                    if (terrain_patched(l)) {
                        way = terrain_patch_way(terrain_patch(world.xz + push.camera_xz, l.tiling));
                    }
                    const float4 lie = terrain_patch_lie(float4(l.uv_offset.xz, 1.0, 0.0), way);
                    const float2 uv = terrain_turn(world.xz, lie.zw) * inv + lie.xy;
                    const float3 luma = float3(0.2126, 0.7152, 0.0722);
                    const float here =
                        dot(terrain_sample(l.textures.x, uv, terrain_turn(dpdx.xz, lie.zw) * inv, terrain_turn(dpdy.xz, lie.zw) * inv).rgb, luma);
                    const float mean = dot(read_texture_nonuniform(l.textures.x)
                                               .SampleLevel(get_sampler(k_sampler_anisotropic_wrap), uv, 16.0)
                                               .rgb,
                                           luma);
                    const float h = saturate(0.5 + 0.5 * (here / max(mean, 1e-3) - 1.0));
                    const float threshold = k_height_blend * 0.5 + (1.0 - k_height_blend) * (1.0 - h);
                    c = saturate((c - threshold) / k_height_blend + 0.5);
                }
            }
            [unroll]
            for (uint j = 0; j < i; ++j) w[j] *= 1.0 - c;
            w[i] = c;
            const float mud = float((l.textures.w >> 8) & 0xffu) / 255.0;
            const float laid = (l.textures.w & k_layer_mud_painted) == 0u ? c : (i > 0u ? min(c, (i <= 4u ? paint_lo : paint_hi)[(i - 1u) & 3u]) : 0.0);
            soil = soil * (1.0 - c) + mud * laid;
        }
    }
    // Triplanar weights: |n|^4, small ones dropped (flat ground: one plane).
    float3 b = geo * geo;
    b *= b;
    b /= max(b.x + b.y + b.z, 1e-6);
    b *= step(0.02, b);
    b /= max(b.x + b.y + b.z, 1e-6);
    float3 color = float3(0.0, 0.0, 0.0);
    float roughness = 0.0;
    float3 bump = float3(0.0, 0.0, 0.0);
    float shade = 0.0; // (one less the layers' ambient occlusion)
    [unroll]
    for (uint i = 0; i < k_max_terrain_layers; ++i) {
        if (w[i] > k_terrain_min_weight) {
            const TerrainLayer l = load_terrain_layer(i);
            uint size;
            float next;
            terrain_far_sizes(l, pick_size, distance, size, next);
            float3 c = float3(0.0, 0.0, 0.0);
            float r = 0.0;
            float3 nb = float3(0.0, 0.0, 0.0);
            float ao = 0.0;
            const bool has_ao = (l.textures.w & k_layer_occlusion) != 0u;
            // (The occlusion image's average, its coarsest level: what a larger size keeps of it.)
            float mean_ao = 1.0;
            if (has_ao && (size > 0u || next > 0.0)) {
                mean_ao = read_texture_nonuniform(l.textures.z).SampleLevel(get_sampler(k_sampler_anisotropic_wrap), float2(0.5, 0.5), 16.0).g;
            }
            // Patches: the layer's own size from above, where far tiling is on (x: turned a quarter, y: moved, z: moved again, w: turned a half).
            const float4 patch = size == 0u && b.y > 0.0 && terrain_patched(l) ? terrain_patch(world.xz + push.camera_xz, l.tiling) : float4(0.0, 0.0, 0.0, 0.0);
            // (The ways a pixel has any of: the one most of it lies, and over one or two rules' edges the other side's.)
            const uint main_way = terrain_patch_way(patch);
            uint edge_a = 0u;
            uint edge_b = 0u;
            [unroll]
            for (uint e = 0; e < 4; ++e) {
                if (patch[e] > 0.0 && patch[e] < 1.0) {
                    if (edge_a == 0u) edge_a = 1u << e;
                    else edge_b = 1u << e;
                }
            }
            // Over a patch's edge the ways are weighed by their images' heights (terrain_patch_shares): kept
            // here until all of a pixel's ways are read. The heights: the layer's height image where it has one
            // (the relief's own, so the colour changes hands where the mesh's bumps do), else the colour
            // image's brightness.
            const bool true_height = l.height_texture != k_no_texture && l.height_high > l.height_low;
            const bool stones = edge_a != 0u && (l.textures.x != k_no_texture || true_height);
            float mean_luma = 1.0;
            float stones_sharp = 0.0;
            if (stones) {
                if (!true_height) {
                    mean_luma = dot(read_texture_nonuniform(l.textures.x).SampleLevel(get_sampler(k_sampler_anisotropic_wrap), float2(0.5, 0.5), 16.0).rgb,
                                    float3(0.2126, 0.7152, 0.0722));
                }
                // (All of it where the edge is 12 pixels wide and more, none under 4: the step from one way to the
                // next is a sixth of the edge, and under a pixel or two it would crawl as the eye moves.)
                stones_sharp = saturate((k_patch_edge_repeats * l.tiling / max(pick_size, 1e-6) - 4.0) / 8.0);
            }
            float3 way_c[4];
            float3 way_n[4];
            float way_r[4];
            float way_a[4];
            float4 way_w = float4(0.0, 0.0, 0.0, 0.0);
            float4 way_h = float4(0.0, 0.0, 0.0, 0.0);
            [unroll]
            for (uint j = 0; j < 4; ++j) {
                way_c[j] = float3(0.0, 0.0, 0.0);
                way_n[j] = float3(0.0, 0.0, 0.0);
                way_r[j] = 0.0;
                way_a[j] = 0.0;
            }
            // (One size for most pixels; the next one too where it is fading in.)
            [unroll]
            for (uint s = 0; s < 2; ++s) {
                const float share = s == 0u ? 1.0 - next : next;
                if (share > 0.0) {
                    const uint at = size + s;
                    const float inv = 1.0 / (l.tiling * (at == 0u ? 1.0 : (at == 1u ? l.far_tiling : l.far_tiling * l.far_tiling)));
                    const float3 offset = at == 0u ? l.uv_offset : terrain_far_offset(i, at);
                    // From above a larger size is turned: (cosine, sine), and its own offset.
                    const float4 top = at == 0u ? float4(l.uv_offset.xz, 1.0, 0.0) : terrain_far_top(i, at);
                    const float bend = at == 0u ? 1.0 : (at == 1u ? k_far_bump_1 : k_far_bump_2);
                    const float hollow = at == 0u ? 1.0 : (at == 1u ? k_far_occlusion_1 : k_far_occlusion_2);
                    const float3 p = world * inv + offset;
                    const float3 gx = dpdx * inv;
                    const float3 gy = dpdy * inv;
                    // (Three planes, and from above the ways a patch and those across its edges lie: most pixels one of them.)
                    [unroll]
                    for (uint k = 0; k < (s == 0u ? 6u : 3u); ++k) { // (the second of two sizes is never the layer's own)
                        // (From above only: the main way, across the first edge, across the second, across both.)
                        const uint way = at != 0u ? 0u : main_way ^ (k == 3u || k == 5u ? edge_a : 0u) ^ (k >= 4u ? edge_b : 0u);
                        const bool above = k == 0u || k >= 3u;
                        float bw = share * (above ? b.y : (k == 1u ? b.x : b.z));
                        if (at == 0u) {
                            if (above) bw *= terrain_patch_weight(patch, way);
                            if ((k == 3u && edge_a == 0u) || (k == 4u && edge_b == 0u) || (k == 5u && (edge_a == 0u || edge_b == 0u))) bw = 0.0;
                        } else if (k >= 3u) {
                            bw = 0.0;
                        }
                        if (bw > 0.0) {
                            // Above: u along +x, v along +z (turned for a larger size, and a quarter in a turned
                            // patch: u along +z, v along -x). The sides: v down the slope.
                            const float4 lie = terrain_patch_lie(top, way);
                            const float2 uv = above ? terrain_turn(world.xz, lie.zw) * inv + lie.xy
                                                    : (k == 1u ? float2(p.z, -p.y) : float2(p.x, -p.y));
                            const float2 ux = above ? terrain_turn(gx.xz, lie.zw) : (k == 1u ? float2(gx.z, -gx.y) : float2(gx.x, -gx.y));
                            const float2 uy = above ? terrain_turn(gy.xz, lie.zw) : (k == 1u ? float2(gy.z, -gy.y) : float2(gy.x, -gy.y));
                            float3 ck = l.color;
                            float luma = 0.0;
                            if (l.textures.x != k_no_texture) {
                                const float3 image = terrain_sample(l.textures.x, uv, ux, uy).rgb;
                                luma = dot(image, float3(0.2126, 0.7152, 0.0722));
                                ck *= image;
                            }
                            float rk = l.rough;
                            float ak = 1.0;
                            if (l.textures.z != k_no_texture) {
                                const float2 ra = terrain_sample(l.textures.z, uv, ux, uy).rg;
                                rk *= ra.x;
                                if (has_ao) ak = lerp(mean_ao, ra.y, hollow);
                            }
                            float3 nk = float3(0.0, 0.0, 0.0);
                            if (l.textures.y != k_no_texture) {
                                // Green up: +y is up the texture (-v). Turned into the world along the plane's axes
                                // (above: u runs along (cosine, -sine) on x and z, v along (sine, cosine)).
                                const float2 t = (terrain_sample(l.textures.y, uv, ux, uy).rg * 2.0 - 1.0) * bend;
                                nk = above ? float3(t.x * lie.z - t.y * lie.w, 0.0, -t.x * lie.w - t.y * lie.z)
                                           : (k == 1u ? float3(0.0, t.y, t.x) : float3(t.x, t.y, 0.0));
                            }
                            if (stones && at == 0u && above) {
                                const uint j = k == 0u ? 0u : k - 2u;
                                way_c[j] = ck;
                                way_n[j] = nk;
                                way_r[j] = rk;
                                way_a[j] = ak;
                                way_w[j] = bw;
                                // (The height image is read only where it counts: over an edge seen close.)
                                if (true_height) {
                                    if (stones_sharp > 0.0) {
                                        way_h[j] = saturate((terrain_sample(l.height_texture, uv, ux, uy).r - l.height_low) /
                                                            (l.height_high - l.height_low));
                                    }
                                } else {
                                    way_h[j] = saturate(0.5 * luma / max(mean_luma, 1e-3));
                                }
                            } else {
                                c += bw * ck;
                                r += bw * rk;
                                nb += bw * nk;
                                ao += bw * ak;
                            }
                        }
                    }
                }
            }
            const float ways = way_w.x + way_w.y + way_w.z + way_w.w;
            if (ways > 0.0) {
                const float4 shares = terrain_patch_shares(way_w / ways, way_h, stones_sharp) * ways;
                [unroll]
                for (uint j = 0; j < 4; ++j) {
                    c += shares[j] * way_c[j];
                    r += shares[j] * way_r[j];
                    nb += shares[j] * way_n[j];
                    ao += shares[j] * way_a[j];
                }
            }
            color += w[i] * c;
            roughness += w[i] * r;
            bump += w[i] * nb;
            shade += w[i] * (1.0 - ao);
        }
    }
    // Far grass: past where each dense kind grows, the ground takes its colour (its own look from afar).
    float light = 1.0; // (how much of the sun and sky reach it through far grass: the normal's fourth)
    if (push.foliage != k_no_texture && !(laid_ground > 0.0)) {
        const float open = 1.0 - far_grass(world, geo, height, color, roughness, light);
        bump *= open; // (grass hides the ground's bumps, and the hollows between its stones)
        shade *= open;
    }
    // Brightness drifting slowly over tens and hundreds of metres.
    const float2 xz = world.xz + push.camera_xz;
    const float macro = terrain_noise(xz, 128.0) * 0.6 + terrain_noise(xz, 32.0) * 0.4; // 32 m and 128 m cells
    write_texture(push.surface)[id.xy] = float4(color * lerp(0.82, 1.18, macro), terrain_rough_soil(saturate(roughness), soil));
    write_texture(push.normal)[id.xy] =
        float4(terrain_fold(safe_normalize(geo + bump, geo)), saturate(1.0 - shade), laid_ground > 0.0 ? -laid_ground : light);
}
