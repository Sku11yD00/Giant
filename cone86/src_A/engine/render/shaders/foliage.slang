// GPU foliage (PCG piece 3; renderer.h FoliageKind): a thread per point of
// a kind's grid about the camera works out whether a clump grows there and
// how (src/foliage.cpp is the same on the CPU, and the tests check it
// there), and writes it as an instance into the instance buffer's room
// after the scene's (InstanceStore's generated), clearing its not-drawn
// bit, so culling, drawing, shading and sway take it like any other. A
// dispatch a kind, before culling.
#include "common.slang"

static const uint k_empty = 0xFFFFFFFFu; // a table's empty entry, and rhi::k_no_descriptor
static const float k_most_lean = 80.0;
static const float k_squash = 0.85;
static const float k_most_spread = 2.0;
static const uint k_salt_pick = 0u;
static const uint k_salt_x = 1u;
static const uint k_salt_z = 2u;
static const uint k_salt_yaw = 3u;
static const uint k_salt_scale = 4u;
static const uint k_salt_fade = 5u;
static const uint k_salt_lean = 6u;
static const uint k_salt_tone = 7u; // its copy tone (common.slang Instance::copy_tone), where it grows
static const uint k_crush_side = 256u;    // renderer.h k_foliage_crush_side
static const uint k_gone_bit = 65536u;    // k_foliage_gone_bit
static const uint k_crush_ticks = 65535u; // k_foliage_crush_ticks
static const uint k_stand_ticks = 360u;   // k_foliage_stand_ticks
static const uint k_mask_side = 128u;     // k_foliage_mask_side

// A kind's grow parameters (gpu::FoliageGrow, 256 bytes a kind in an uploaded table; scalars in order):
// the frame and buffers; the kind; its grid about the camera (point (i0 + di, j0 + dj), di and dj below
// `side`, at camera-relative (base_x + (di + 0.5 + jitter) * spacing, ...)); the clump noise's knot about
// the camera and the camera from it; slopes as cosines (slope_min: the most y of the normal, slope_max: the
// least); the ground's heights and crush (GroundTileStore tables) from the camera's tile and the camera
// from its corner.
struct Grow {
    uint frame;
    uint frame_offset;
    uint instances;
    uint first;
    uint capacity;
    uint anchor;
    uint counter;
    uint meshes;
    uint mesh_offset;
    uint mesh;
    uint material;
    uint seed;
    float spacing;
    float density;
    float jitter;
    float scale_min;
    float scale_max;
    float height_min;
    float height_max;
    float slope_min;
    float slope_max;
    float align;
    float sink;
    float clump_size;
    float clumping;
    float reach;
    int i0;
    int j0;
    uint side;
    float base_x;
    float base_z;
    int knot_x;
    int knot_z;
    float knot_offset_x;
    float knot_offset_z;
    float eye_y;
    uint heights_table;
    uint heights_table_offset;
    uint heights_mask;
    uint heights_pool;
    uint heights_samples;
    float heights_spacing;
    uint crush_table;
    uint crush_table_offset;
    uint crush_mask;
    uint crush_pool;
    float crush_texel;
    uint crush_now;
    int tile_x;
    int tile_z;
    float origin_x;
    float origin_z;
    uint mask_table;
    uint mask_table_offset;
    uint mask_mask;
    uint mask_pool;
    float mask_texel;
    uint mask_bit;
    uint shade; // 1: blades, which shade the ground and each other (cs_shade)
};
static const uint k_grow_bytes = 256;

// cs_grow: the kind's parameters at params_offset. cs_shade: `kinds` of them from params_offset on,
// and the grass shade's grid (`side` texels a side, `texel` metres; texel (0, 0)'s corner at
// camera-relative (base_x, base_z)) written to `target`.
struct FoliagePush {
    uint params;
    uint params_offset;
    uint kinds;
    uint target;
    float base_x;
    float base_z;
    float texel;
    uint side;
    float reach; // the furthest shading kind's reach
    float edge;  // the grid's reach each way from the camera
    uint pad0;
    uint pad1;
};
ConstantBuffer<FoliagePush> push_constants : register(b0);

Grow load_grow_at(uint at) {
    ByteAddressBuffer b = read_buffer(push_constants.params);
    Grow g;
    g.frame = b.Load(at + 0u);
    g.frame_offset = b.Load(at + 4u);
    g.instances = b.Load(at + 8u);
    g.first = b.Load(at + 12u);
    g.capacity = b.Load(at + 16u);
    g.anchor = b.Load(at + 20u);
    g.counter = b.Load(at + 24u);
    g.meshes = b.Load(at + 28u);
    g.mesh_offset = b.Load(at + 32u);
    g.mesh = b.Load(at + 36u);
    g.material = b.Load(at + 40u);
    g.seed = b.Load(at + 44u);
    g.spacing = asfloat(b.Load(at + 48u));
    g.density = asfloat(b.Load(at + 52u));
    g.jitter = asfloat(b.Load(at + 56u));
    g.scale_min = asfloat(b.Load(at + 60u));
    g.scale_max = asfloat(b.Load(at + 64u));
    g.height_min = asfloat(b.Load(at + 68u));
    g.height_max = asfloat(b.Load(at + 72u));
    g.slope_min = asfloat(b.Load(at + 76u));
    g.slope_max = asfloat(b.Load(at + 80u));
    g.align = asfloat(b.Load(at + 84u));
    g.sink = asfloat(b.Load(at + 88u));
    g.clump_size = asfloat(b.Load(at + 92u));
    g.clumping = asfloat(b.Load(at + 96u));
    g.reach = asfloat(b.Load(at + 100u));
    g.i0 = asint(b.Load(at + 104u));
    g.j0 = asint(b.Load(at + 108u));
    g.side = b.Load(at + 112u);
    g.base_x = asfloat(b.Load(at + 116u));
    g.base_z = asfloat(b.Load(at + 120u));
    g.knot_x = asint(b.Load(at + 124u));
    g.knot_z = asint(b.Load(at + 128u));
    g.knot_offset_x = asfloat(b.Load(at + 132u));
    g.knot_offset_z = asfloat(b.Load(at + 136u));
    g.eye_y = asfloat(b.Load(at + 140u));
    g.heights_table = b.Load(at + 144u);
    g.heights_table_offset = b.Load(at + 148u);
    g.heights_mask = b.Load(at + 152u);
    g.heights_pool = b.Load(at + 156u);
    g.heights_samples = b.Load(at + 160u);
    g.heights_spacing = asfloat(b.Load(at + 164u));
    g.crush_table = b.Load(at + 168u);
    g.crush_table_offset = b.Load(at + 172u);
    g.crush_mask = b.Load(at + 176u);
    g.crush_pool = b.Load(at + 180u);
    g.crush_texel = asfloat(b.Load(at + 184u));
    g.crush_now = b.Load(at + 188u);
    g.tile_x = asint(b.Load(at + 192u));
    g.tile_z = asint(b.Load(at + 196u));
    g.origin_x = asfloat(b.Load(at + 200u));
    g.origin_z = asfloat(b.Load(at + 204u));
    g.mask_table = b.Load(at + 208u);
    g.mask_table_offset = b.Load(at + 212u);
    g.mask_mask = b.Load(at + 216u);
    g.mask_pool = b.Load(at + 220u);
    g.mask_texel = asfloat(b.Load(at + 224u));
    g.mask_bit = b.Load(at + 228u);
    g.shade = b.Load(at + 232u);
    return g;
}
Grow load_grow() { return load_grow_at(push_constants.params_offset); }
static Grow push;


// --- foliage.cpp's hashes ---

uint foliage_hash(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float foliage_unit(uint seed, int i, int j, uint k) {
    const uint h = foliage_hash(foliage_hash(foliage_hash(seed ^ (k * 0x9E3779B9u)) ^ uint(i)) ^ (uint(j) * 0x85EBCA77u));
    return float(h >> 8) * (1.0 / 16777216.0);
}

float smooth(float t) { return t * t * (3.0 - 2.0 * t); }

// The clump noise at camera-relative (x, z).
float foliage_clump(float x, float z) {
    const float size = push.clump_size;
    if (!(size > 0.0)) {
        return 1.0;
    }
    const float gx = (x + push.knot_offset_x) / size;
    const float gz = (z + push.knot_offset_z) / size;
    const float fx = floor(gx), fz = floor(gz);
    const int i = push.knot_x + int(fx), j = push.knot_z + int(fz);
    const float tx = smooth(gx - fx), tz = smooth(gz - fz);
    const uint s = push.seed ^ 0x5bd1e995u;
    const float a = foliage_unit(s, i, j, 7u), b = foliage_unit(s, i + 1, j, 7u);
    const float c = foliage_unit(s, i, j + 1, 7u), d = foliage_unit(s, i + 1, j + 1, 7u);
    const float ab = a + (b - a) * tx;
    return ab + ((c + (d - c) * tx) - ab) * tz;
}

// --- The ground ---

int floor_div(int v, int n) { return v >= 0 ? v / n : -((-v + n - 1) / n); }

// GroundTileStore's terrain_paint_hash; the byte offset of a tile's block, or k_empty.
uint tile_block(uint table, uint offset, uint mask, int x, int z) {
    uint h = (uint(x) * 0x9E3779B1u) ^ (uint(z) * 0x85EBCA77u);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    ByteAddressBuffer t = read_buffer(table);
    uint at = h & mask;
    for (uint k = 0; k <= mask; ++k) {
        const uint4 e = t.Load4(offset + 16 + at * 16);
        if (e.z == k_empty) {
            return k_empty;
        }
        if (int(e.x) == x && int(e.y) == z) {
            return e.z;
        }
        at = (at + 1) & mask;
    }
    return k_empty;
}

// The height of sample l (counted from the camera's tile's corner), or false.
bool height_sample(int2 l, out float h) {
    const int n = int(push.heights_samples);
    const int2 t = int2(floor_div(l.x, n), floor_div(l.y, n));
    const uint block = tile_block(push.heights_table, push.heights_table_offset, push.heights_mask,
                                  push.tile_x + t.x, push.tile_z + t.y);
    h = 0.0;
    if (block == k_empty) {
        return false;
    }
    const int2 i = l - t * n;
    h = asfloat(read_buffer(push.heights_pool).Load(block + uint(i.y * n + i.x) * 4u));
    return true;
}

// The ground at (x, z) from the camera's tile's corner: its height and normal, or false.
bool ground_at(float x, float z, out float height, out float3 normal) {
    const float sp = push.heights_spacing;
    const float gx = x / sp, gz = z / sp;
    const int2 l = int2(int(floor(gx)), int(floor(gz)));
    const float fx = gx - floor(gx), fz = gz - floor(gz);
    float a, b, c, d;
    height = 0.0;
    normal = float3(0.0, 1.0, 0.0);
    const int n = int(push.heights_samples);
    const int2 t = int2(floor_div(l.x, n), floor_div(l.y, n));
    const int2 in_tile = l - t * n;
    if (in_tile.x < n - 1 && in_tile.y < n - 1) {
        // (All four in one tile, the most often: it is looked up once.)
        const uint block = tile_block(push.heights_table, push.heights_table_offset, push.heights_mask,
                                      push.tile_x + t.x, push.tile_z + t.y);
        if (block == k_empty) {
            return false;
        }
        ByteAddressBuffer pool = read_buffer(push.heights_pool);
        const uint at = block + uint(in_tile.y * n + in_tile.x) * 4u;
        a = asfloat(pool.Load(at));
        b = asfloat(pool.Load(at + 4u));
        c = asfloat(pool.Load(at + uint(n) * 4u));
        d = asfloat(pool.Load(at + uint(n) * 4u + 4u));
    } else if (!height_sample(l, a) || !height_sample(l + int2(1, 0), b) || !height_sample(l + int2(0, 1), c) ||
               !height_sample(l + int2(1, 1), d)) {
        return false;
    }
    height = lerp(lerp(a, b, fx), lerp(c, d, fx), fz);
    const float dx = lerp(b - a, d - c, fz) / sp;
    const float dz = lerp(c - a, d - b, fx) / sp;
    normal = normalize(float3(-dx, 1.0, -dz));
    return true;
}

// How bent (0 to 1) and whether gone at (x, z) from the camera's tile's corner.
float crush_at(float x, float z, out bool gone) {
    gone = false;
    if (push.crush_pool == k_empty) {
        return 0.0;
    }
    const int2 l = int2(int(floor(x / push.crush_texel)), int(floor(z / push.crush_texel)));
    const int n = int(k_crush_side);
    const int2 t = int2(floor_div(l.x, n), floor_div(l.y, n));
    const uint block = tile_block(push.crush_table, push.crush_table_offset, push.crush_mask, push.tile_x + t.x,
                                  push.tile_z + t.y);
    if (block == k_empty) {
        return 0.0;
    }
    const int2 i = l - t * n;
    const uint texel = read_buffer(push.crush_pool).Load(block + uint(i.y * n + i.x) * 4u);
    gone = (texel & k_gone_bit) != 0u;
    const uint up = texel & 0xFFFFu;
    if (up == 0u || push.crush_now == 0u) {
        return 0.0;
    }
    const uint left = (up + k_crush_ticks - push.crush_now) % k_crush_ticks;
    return left > k_stand_ticks ? 0.0 : float(left) / float(k_stand_ticks);
}

// The mask texel at (x, z) from the camera's tile's corner (a u16 a texel, two to a word): a bit a
// masked kind. No mask there (none uploaded, or not this tile's yet): 0, so none grows.
uint mask_texel_at(float x, float z) {
    if (push.mask_pool == k_empty) {
        return 0u;
    }
    const int2 l = int2(int(floor(x / push.mask_texel)), int(floor(z / push.mask_texel)));
    const int n = int(k_mask_side);
    const int2 t = int2(floor_div(l.x, n), floor_div(l.y, n));
    const uint block = tile_block(push.mask_table, push.mask_table_offset, push.mask_mask, push.tile_x + t.x,
                                  push.tile_z + t.y);
    if (block == k_empty) {
        return 0u;
    }
    const int2 i = l - t * n;
    const uint at = block + uint(i.y * n + i.x) * 2u;
    const uint word = read_buffer(push.mask_pool).Load(at & ~3u);
    return (at & 2u) != 0u ? word >> 16 : word & 0xFFFFu;
}

// Whether the kind's mask bit is set at (x, z).
bool mask_allows(float x, float z) { return ((mask_texel_at(x, z) >> push.mask_bit) & 1u) != 0u; }

// --- Turning ---

float4 quat_axis_angle(float3 axis, float radians) {
    return float4(axis * sin(radians * 0.5), cos(radians * 0.5));
}

float4 quat_mul(float4 a, float4 b) {
    return float4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz));
}

float3 quat_rotate(float4 q, float3 v) {
    const float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_grow(uint3 id : SV_DispatchThreadID) {
    push = load_grow();
    if (id.x >= push.side * push.side) {
        return;
    }
    const uint di = id.x % push.side, dj = id.x / push.side;
    const int i = push.i0 + int(di), j = push.j0 + int(dj);
    const uint seed = push.seed;
    const float s = push.spacing;
    const float jit = push.jitter;
    const float x = push.base_x + (float(di) + 0.5 + jit * (foliage_unit(seed, i, j, k_salt_x) - 0.5)) * s;
    const float z = push.base_z + (float(dj) + 0.5 + jit * (foliage_unit(seed, i, j, k_salt_z) - 0.5)) * s;
    const float reach = push.reach;
    const float d = length(float2(x, z));
    if (!(d < reach)) {
        return;
    }
    float take = push.density;
    if (push.clumping > 0.0) {
        take *= 1.0 - push.clumping + push.clumping * foliage_clump(x, z);
    }
    if (!(foliage_unit(seed, i, j, k_salt_pick) < take)) {
        return;
    }
    float grow = 1.0;
    const float fade_from = reach * (2.0 / 3.0);
    if (d > fade_from) {
        const float keep = 1.0 - (d - fade_from) / (reach - fade_from);
        if (!(foliage_unit(seed, i, j, k_salt_fade) < keep)) {
            return;
        }
        grow = min(k_most_spread, 1.0 / sqrt(max(keep, 1e-6)));
    }
    float height;
    float3 n;
    const float gx = x + push.origin_x, gz = z + push.origin_z;
    if (!ground_at(gx, gz, height, n)) {
        return;
    }
    if (!(height >= push.height_min && height <= push.height_max)) {
        return;
    }
    // (Slopes as cosines: steeper is a smaller y.)
    // (A hair over: an approximate normalize may put flat ground's y a little past 1.)
    if (!(n.y <= push.slope_min + 1e-5 && n.y >= push.slope_max - 1e-5)) {
        return;
    }
    const float size = (push.scale_min + (push.scale_max - push.scale_min) * foliage_unit(seed, i, j, k_salt_scale)) * grow;
    const float3 at = float3(x, height - push.sink * size - push.eye_y, z);

    // Seen? Its mesh's sphere turned any way about its foot (lean and squash only bring it
    // nearer), grown by the most its top may sway, as culling grows it, and half a metre more
    // for its shake: tested before the crush is looked up, which most points past the view skip.
    const Frame f = load_frame(push.frame, push.frame_offset);
    const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + push.mesh * k_mesh_bytes);
    if (mesh.levels == 0u) {
        return;
    }
    const float sway = mesh.top > 0.0 ? mesh.top * size * k_max_sway_lean * 1.05 : 0.0;
    if (!sphere_in_frustum(f, at, (length(mesh.bounds.xyz) + mesh.bounds.w) * size + sway + 0.5)) {
        return;
    }
    // Held by a mask (area, outline, erased, out of water): looked up only for what is seen.
    if (push.mask_bit != k_empty && !mask_allows(gx, gz)) {
        return;
    }
    bool gone;
    const float bent = crush_at(gx, gz, gone);
    if (gone) {
        return;
    }
    const float yaw = foliage_unit(seed, i, j, k_salt_yaw) * 6.28318530718;
    float4 q = quat_axis_angle(float3(0.0, 1.0, 0.0), yaw);
    const float3 tilt = cross(float3(0.0, 1.0, 0.0), n);
    if (push.align > 0.0 && length(tilt) > 1e-6) {
        q = quat_mul(quat_axis_angle(normalize(tilt), acos(clamp(n.y, -1.0, 1.0)) * push.align), q);
    }
    if (bent > 0.0) {
        const float way = foliage_unit(seed, i, j, k_salt_lean) * 6.28318530718;
        q = quat_mul(quat_axis_angle(float3(cos(way), 0.0, sin(way)), radians(k_most_lean) * bent), q);
    }
    q = normalize(q);
    const float3 scale = float3(size, size * (1.0 - k_squash * bent), size);
    const float3 ax = quat_rotate(q, float3(scale.x, 0.0, 0.0));
    const float3 ay = quat_rotate(q, float3(0.0, scale.y, 0.0));
    const float3 az = quat_rotate(q, float3(0.0, 0.0, scale.z));

    // A slot: one atomic a wave (the lanes still here take theirs in order after its first).
    const uint lanes = WaveActiveCountBits(true);
    const uint before = WavePrefixCountBits(true);
    uint first = 0u;
    if (WaveIsFirstLane()) {
        write_buffer(push.counter).InterlockedAdd(0, lanes, first);
    }
    const uint slot = WaveReadLaneFirst(first) + before;
    if (slot >= push.capacity) {
        return;
    }
    const uint index = push.first + slot;
    RWByteAddressBuffer b = write_buffer(push.instances);
    const uint base = index * k_instance_bytes;
    b.Store4(base, asuint(float4(ax.x, ay.x, az.x, at.x)));
    b.Store4(base + 16u, asuint(float4(ax.y, ay.y, az.y, at.y)));
    b.Store4(base + 32u, asuint(float4(ax.z, ay.z, az.z, at.z)));
    // (Its tone a copy's own, as a placed thing's: the same wherever it grows again.)
    const uint tone = min(uint(foliage_unit(seed, i, j, k_salt_tone) * float(k_copy_tones)), k_copy_tones - 1u);
    // (No blotches nor dirt from the ground: blades are too small to show either, stand in the splash
    // whole, and are where a pixel costs most.)
    const uint word = (push.material & k_material_index_mask) | (tone << k_copy_tone_shift) | k_blotches_none_bit;
    b.Store4(base + 48u, uint4(push.mesh, word, asuint(size), push.anchor));
    // Drawn: its not-drawn bit cleared.
    b.InterlockedAnd(f.skip_offset + (index >> 5) * 4u, ~(1u << (index & 31u)));
}

// --- The grass's shade (foliage.h foliage_shade_at) ---

// Over the last third of the reach: the leaf a square metre (keep x grow^2) and the height (grow)
// of what is kept and grown there (foliage.h foliage_fade).
float2 shade_fade(float d, float reach) {
    const float fade_from = reach * (2.0 / 3.0);
    if (!(d > fade_from)) {
        return float2(1.0, 1.0);
    }
    if (!(d < reach)) {
        return float2(0.0, 1.0);
    }
    const float keep = 1.0 - (d - fade_from) / (reach - fade_from);
    const float grow = min(k_most_spread, 1.0 / sqrt(max(keep, 1e-6)));
    return float2(keep * grow * grow, grow);
}

// A texel a thread: the kinds' expected leaf a square metre over the ground at its middle, and how
// tall it stands. Written as float4(leaf, top, the ground's height from the eye, 1: known; 0: no
// ground there yet, or nothing shading, nothing shaded). Faded out over the grid's last 8 m (a
// reach past it ends there smoothly, not at a square's edge).
[shader("compute")]
[numthreads(8, 8, 1)]
void cs_shade(uint3 id : SV_DispatchThreadID) {
    const uint side = push_constants.side;
    if (id.x >= side || id.y >= side) {
        return;
    }
    const float x = push_constants.base_x + (float(id.x) + 0.5) * push_constants.texel;
    const float z = push_constants.base_z + (float(id.y) + 0.5) * push_constants.texel;
    const float d = length(float2(x, z));
    const float edge = saturate((push_constants.edge - max(abs(x), abs(z))) / 8.0);
    float4 out = float4(0.0, 0.0, 0.0, 0.0);
    RWByteAddressBuffer target = write_buffer(push_constants.target);
    const uint at = (id.y * side + id.x) * 16u;
    if (!(d < push_constants.reach) || !(edge > 0.0)) {
        target.Store4(at, asuint(out)); // (past every kind's reach: none)
        return;
    }
    const uint stride = k_grow_bytes;
    ByteAddressBuffer params = read_buffer(push_constants.params);
    push = load_grow_at(push_constants.params_offset);
    const float gx = x + push.origin_x, gz = z + push.origin_z;
    float height;
    float3 n;
    if (ground_at(gx, gz, height, n)) {
        out.z = height - push.eye_y;
        out.w = 1.0;
        // The crush and the mask, looked up once (the kinds share their tables) when first wanted.
        bool crushed_known = false, gone = false;
        float bent = 0.0;
        bool mask_known = false;
        uint mask_texel = 0u;
        float tall = 0.0;
        for (uint k = 0u; k < push_constants.kinds; ++k) {
            const uint kind_at = push_constants.params_offset + k * stride;
            // (Whether it shades, and its reach, before the rest of it.)
            if (params.Load(kind_at + 232u) == 0u || !(d < asfloat(params.Load(kind_at + 100u)))) {
                continue;
            }
            push = load_grow_at(kind_at);
            if (!(height >= push.height_min && height <= push.height_max)) {
                continue;
            }
            if (!(n.y <= push.slope_min + 1e-5 && n.y >= push.slope_max - 1e-5)) {
                continue;
            }
            const MeshEntry mesh = load_mesh(read_buffer(push.meshes), push.mesh_offset + push.mesh * k_mesh_bytes);
            if (mesh.levels == 0u || !(mesh.top > 0.0) || !(mesh.bounds.w > 0.0)) {
                continue;
            }
            float take = push.density;
            if (push.clumping > 0.0) {
                take *= 1.0 - push.clumping + push.clumping * foliage_clump(x, z);
            }
            const float2 fade = shade_fade(d, push.reach);
            const float lo = push.scale_min, hi = push.scale_max;
            const float leaf = take * fade.x * mesh.bounds.w * mesh.top * ((lo * lo + lo * hi + hi * hi) / 3.0) /
                               (push.spacing * push.spacing);
            if (!(leaf > 0.0)) {
                continue;
            }
            if (push.mask_bit != k_empty) {
                if (!mask_known) {
                    mask_known = true;
                    mask_texel = mask_texel_at(gx, gz);
                }
                if (((mask_texel >> push.mask_bit) & 1u) == 0u) {
                    continue;
                }
            }
            if (!crushed_known) {
                crushed_known = true;
                bent = crush_at(gx, gz, gone);
            }
            if (gone) {
                continue;
            }
            out.x += leaf;
            tall += leaf * mesh.top * 0.5 * (lo + hi) * fade.y * (1.0 - k_squash * bent);
        }
        out.y = out.x > 0.0 ? tall / out.x : 0.0;
        out.x *= edge;
    }
    target.Store4(at, asuint(out));
}
