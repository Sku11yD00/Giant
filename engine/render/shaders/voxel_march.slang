// Marching a view ray through the voxel clipmap (src/voxel_scene.h), shared
// by the voxel debug view (voxels.slang) and the far field (resolve.slang).
//
// Finest level first; where the ray leaves a level's window the next level
// up takes over, out to the coarsest, and bricks not built yet (just come
// into view) are stood in for by the next coarser level. Each level's
// filled bounds let the ray skip empty space in one step.
//
// Layouts: VoxelLevel in src/gpu_layout.h (64 bytes per level); bricks are
// voxel::Brick (16 u32 of occupancy bits, one packed u32 per voxel, then 16
// u32 of stand-in bits: voxels of the small objects the far field shows).
#pragma once
#include "common.slang"

static const uint k_brick_bytes = 2176;
static const uint k_stand_in_offset = 2112; // the stand-in bits, after occupancy and voxels
static const uint k_no_brick = 0xFFFFFFFFu;
static const uint k_unbuilt = 0xFFFFFFFEu; // not built yet: use the next coarser level
static const uint k_max_steps = 1024;
static const uint k_max_levels = 16;

// Where the voxel world is, for one shader.
static const uint k_no_water = 2u; // VoxelWorld::stand_ins: water voxels let through
static const uint k_no_leaves = 4u; // trees, cut-outs and far woods let through (the march)
// VoxelWorld::stand_ins' top byte: how many of the leaves that turn have fallen (their voxels let through).
uint fallen_leaves(float fallen) { return uint(saturate(fallen) * 255.0 + 0.5) << 24u; }

struct VoxelWorld {
    uint pool;            // read descriptor of the bricks
    uint table;           // u32 per slot, level after level: brick index, k_no_brick or k_unbuilt
    uint levels;          // VoxelLevel per level
    uint levels_offset;
    uint level_count;
    uint bricks_per_axis;
    uint stand_ins;       // bit 0: only voxels with the stand-in bit (the far field), else every voxel;
                          // bit 1 (k_no_water): reflections skip water voxels (the water's own);
                          // bit 2 (k_no_leaves): the march passes through trees; its top byte: fallen_leaves
    uint lamps;           // write descriptor of the lamp words beside the light pool (voxel_gi.slang)
    uint lamps_on;        // 0: no lamp light in the voxel world
};

struct Level {
    float3 origin;     // the window's minimum corner, camera-relative
    float brick_size;  // metres
    int3 brick;        // the window's minimum brick
    bool stands;       // the far field need look at it (it, or a coarser level standing in, has stand-ins)
    float3 filled_min; // around the level's bricks (min > max: none)
    float3 filled_max;
    float top;         // the highest top of this level's bounds and every coarser one's (-1e30: none)
};

Level load_level(ByteAddressBuffer b, uint offset, uint level) {
    const uint at = offset + level * 64;
    const float4 o = load4(b, at);
    Level l;
    l.origin = o.xyz;
    l.brick_size = o.w;
    const int4 brick = asint(b.Load4(at + 16));
    l.brick = brick.xyz;
    l.stands = brick.w != 0;
    l.filled_min = load4(b, at + 32).xyz;
    const float4 filled_max = load4(b, at + 48);
    l.filled_max = filled_max.xyz;
    l.top = filled_max.w;
    return l;
}

// Where the ray from p enters the box [lo, hi], as a distance from p
// (0 if p is inside); negative if it misses the box.
float enter_distance(float3 p, float3 inv_dir, float3 lo, float3 hi) {
    const float3 a = (lo - p) * inv_dir;
    const float3 b = (hi - p) * inv_dir;
    const float3 near3 = min(a, b);
    const float3 far3 = max(a, b);
    const float t_in = max(max(near3.x, near3.y), max(near3.z, 0.0));
    const float t_out = min(far3.x, min(far3.y, far3.z));
    return t_in <= t_out ? t_in : -1.0;
}

// Distance along the ray from `p` (inside the box) to where it leaves the
// box [lo, lo + size].
float exit_distance(float3 p, float3 inv_dir, float3 lo, float3 size) {
    const float3 hi = lo + size;
    const float tx = ((inv_dir.x > 0.0 ? hi.x : lo.x) - p.x) * inv_dir.x;
    const float ty = ((inv_dir.y > 0.0 ? hi.y : lo.y) - p.y) * inv_dir.y;
    const float tz = ((inv_dir.z > 0.0 ? hi.z : lo.z) - p.z) * inv_dir.z;
    return max(min(tx, min(ty, tz)), 0.0);
}

// A voxel's colour (5 bits each, green's in the upper 5 of RGB565's 6, sRGB-ish: squared to linear) and normal
// (octahedral, 8 bits a component), as voxel::Brick packs them.
// (A cut voxel's red and blue: 4 bits each over its kept crowns' bits, voxel::pack_cut_voxel.)
float3 unpack_color(uint v) {
    const bool cut = ((v >> 16) & 255u) == 0u && (v >> 24) != 0u;
    const float3 c = cut ? float3(float((v >> 12) & 15u) / 15.0, float((v >> 5) & 63u) / 63.0, float((v >> 1) & 15u) / 15.0)
                         : float3(float((v >> 11) & 31u) / 31.0, float((v >> 6) & 31u) / 31.0, float(v & 31u) / 31.0);
    return c * c;
}

float sign_not_zero(float v) { return v < 0.0 ? -1.0 : 1.0; }

// Water's surface (voxel::pack_water_voxel): both normal bytes 0, facing up.
bool water_voxel(uint v) { return (v >> 16) == 0u; }
// A cut voxel (voxel::pack_cut_voxel): a far tile's woods filling a slab of
// it, from cut_bottom to cut_top of its height, facing up.
bool cut_voxel(uint v) { return ((v >> 16) & 255u) == 0u && (v >> 24) != 0u; }
// A tree, cut-outs alone, or a far wood (voxel::k_leaf_bit): air passes through.
bool leaf_voxel(uint v) { return cut_voxel(v) || (v & 32u) != 0u; }
// How a tree's voxel turns with the year (voxel::Turn), by what is left of its colour's blue (a cut
// voxel's green) over threes: 0 as leaves, 1 not at all, 2 as grass. A wall's: not at all.
static const uint k_turn_leaves = 0u;
static const uint k_turn_stays = 1u;
static const uint k_turn_grass = 2u;
uint voxel_turn(uint v) { return !leaf_voxel(v) ? k_turn_stays : (cut_voxel(v) ? (v >> 5) & 63u : v & 31u) % 3u; }
bool turning_voxel(uint v) { return voxel_turn(v) != k_turn_stays; }
// A thin voxel (voxel::pack_thin_voxel): a wall, floor or roof thinner than it, across an axis
// (its normal: the axis's positive way); its light is found for each face (voxel_gi.slang's
// light_slot).
bool thin_voxel(uint v) { return ((v >> 16) & 255u) == 127u && (v >> 24) >= 253u; }
float3 thin_axis(uint v) {
    const uint code = v >> 24;
    return code == 255u ? float3(0.0, 1.0, 0.0) : code == 253u ? float3(1.0, 0.0, 0.0) : float3(0.0, 0.0, 1.0);
}
float cut_bottom(uint v) { return float(v >> 28) / 16.0; }
float cut_top(uint v) { return float(((v >> 24) & 15u) + 1u) / 16.0; }
// A thin far wood's share of crowns kept (brick.h, pack_cut_voxel: quarters in the colour's lowest
// red and blue bits; 1: all, a wood whole or no wood).
float cut_keep(uint v) {
    const uint quarters = ((v >> 10) & 2u) | (v & 1u);
    return cut_voxel(v) && quarters != 0u ? float(quarters) * 0.25 : 1.0;
}
// How much of a voxel is filled (1 but for a cut voxel: its slab's height).
float voxel_fill(uint v) { return cut_voxel(v) ? cut_top(v) - cut_bottom(v) : 1.0; }
// How much it hides, for cones that take voxels as fog: its fill, a thin wood's by its crowns kept.
float voxel_opacity(uint v) { return voxel_fill(v) * cut_keep(v); }
// The same with the leaves fallen (`stand_ins`: VoxelWorld's, fallen_leaves): thinned evenly, as a cone is wider
// than the voxels a ray finds bare one by one (march_voxels).
float voxel_opacity_now(uint stand_ins, uint v) {
    const uint fallen = stand_ins >> 24u;
    return voxel_opacity(v) * (fallen != 0u && voxel_turn(v) == k_turn_leaves && !cut_voxel(v) ? 1.0 - 0.97 * float(fallen) / 255.0 : 1.0);
}

// A far wood's crowns over a cut voxel's slab: how high the canopy stands at world (x, z),
// 1 on a crown's top, 0 between crowns. Crowns `size` metres apart, one a square of that size,
// each a little off its square's middle, of its own width and height (0.7 to 1 of the
// tallest's), by a hash of the square (so the same at every level and from frame to frame);
// their rows bent by a slow wave each way. `slope`: how the height changes a metre along x and
// z (of the crown standing highest there; its foot's steepness capped at half its height's).
// `keep`: the share of squares with a crown (a thin wood's, cut_keep; by a hash of its own).
static const float k_crown_blend = 0.3; // of a crown's height: over this much its slope fades to level, towards a neighbour or its foot
float crown_shape(float2 xz, float size, float keep, out float2 slope) {
    // (Rows of crowns bent a little: no straight lanes into the distance.)
    // (A wave of parabolas, -1 to 1 over a period of 1: as a sine's, with no sine to pay for at
    // each sample along a ray.)
    const float2 phase = frac(float2(xz.y * (0.21 / size), xz.x * (0.17 / size) + 0.15)) * 2.0 - 1.0;
    const float2 bent = xz + 0.3 * size * 4.0 * phase * (1.0 - abs(phase));
    const float2 q = bent / size;
    const float2 cell = floor(q);
    const float2 toward = float2(q.x - cell.x < 0.5 ? -1.0 : 0.0, q.y - cell.y < 0.5 ? -1.0 : 0.0);
    float h2 = 0.0; // (the highest's height, squared)
    float next2 = 0.0; // (the next highest's)
    float4 best = float4(0.0, 0.0, 1.0, 1.0); // (its d, how tall and how wide it is)
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const float2 c = cell + toward + float2(float(i), float(j));
            const int2 ci = int2(c);
            const uint k = hash(uint(ci.x) * 73856093u ^ uint(ci.y) * 19349663u);
            if (keep < 1.0 && float(hash(k) & 1023u) >= keep * 1024.0) {
                continue; // (a thin wood: no crown in this square)
            }
            const float2 centre = c + 0.5 + (float2(float(k & 255u), float((k >> 8) & 255u)) / 255.0 - 0.5) * 0.25; // (an eighth of a square off at most: so no crown reaches past the squares looked at)
            // (A thin wood's crowns narrower too, by the root of its share kept: with half the squares
            // kept at full width its crowns still met as a carpet, PC 2026-12-18; so the ground
            // shows about as much as its cover leaves.)
            const float r = (0.65 + 0.2 * float((k >> 16) & 255u) / 255.0) * (keep < 1.0 ? 0.85 * sqrt(keep) : 1.0); // (rows overlap at the foot: no lane between them)
            const float2 d = (q - centre) / r;
            const float tall = 0.7 + 0.3 * float(k >> 24) / 255.0; // (trees of their own heights: a wood's top is not level)
            const float high2 = tall * tall * (1.0 - dot(d, d));
            if (high2 > h2) {
                next2 = h2;
                h2 = high2;
                best = float4(d, tall, r);
            } else {
                next2 = max(next2, high2);
            }
        }
    }
    const float h = sqrt(h2);
    // Its slope (along the bent rows first: a step along x moves the bent z too, and the other way).
    const float2 down = best.xy * (-best.z * best.z / (best.w * size * max(h, 0.5 * best.z)));
    const float2 turn = (float2(0.17, 0.21) * 0.3 * 4.0 * 2.0) * (1.0 - 2.0 * abs(phase.yx));
    // Level where two crowns meet and at a crown's foot: the highest's slope alone would turn
    // about there from one pixel to the next (a sparkle of lit and unlit rims as the camera moves).
    const float lone = smoothstep(0.0, k_crown_blend, h - sqrt(next2)) * saturate(h / k_crown_blend);
    slope = float2(down.x + turn.x * down.y, down.y + turn.y * down.x) * lone;
    return h;
}
static const float k_crown_size = 8.0; // metres between crowns, at every level (a far tile's column)
static const float k_crown_dip = 4.0;  // metres down between them (a voxel's height at most)
static const uint k_crown_samples = 12; // along the ray through the crowns' band, at most
static const uint k_crown_halves = 2;   // halvings of the last step to where the view meets a crown (to a quarter of it)
static const float k_thin_voxel = 32.0; // metres: a thin wood's gaps in voxels finer than this (some 2 to 2.9 km out; voxel::k_thin_voxel: coarser, a lower slab)

// A far wood's side face as a wall of leaves, met at `world` (metres), `off` from the voxel's
// middle in voxels (on the face: half a voxel along x or z): enter_woods' `woods` for it. The
// crowns over the wall: along it and up it.
float4 wall_of_leaves(float3 world, float3 off) {
    const bool by_x = abs(off.x) >= abs(off.z);
    const float3 face = by_x ? float3(off.x < 0.0 ? -1.0 : 1.0, 0.0, 0.0) : float3(0.0, 0.0, off.z < 0.0 ? -1.0 : 1.0);
    const float3 along = by_x ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    const float2 uv = float2(dot(world, along) + dot(world, face) * 0.5, world.y);
    float2 slope;
    const float h = crown_shape(uv, k_crown_size, 1.0, slope);
    // (Leaves face the sky more than the wall does: a normal along the face would leave it dark
    // whenever the sun is behind the wood.)
    return float4(normalize(float3(0.0, 1.0, 0.0) + 0.3 * face - along * (0.5 * k_crown_dip * slope.x)),
                  -2.0 - max(h, 1e-3));
}

// Where a ray from `p` meets a cut voxel's woods: its slab [lo, hi], the distance or -1 (missed).
// Where the woods' top (`top`, camera-relative height) is in or just over the voxel (`carved`),
// crowns are carved in the band `dip` deep under it (crown_shape over world xz: `shift` turns
// camera-relative xz to world), and a ray may pass between them, wherever it comes in. So a far
// wood's outline against the sky is a row of crowns, not a box, at every level (the band is the
// same depth however the wood's top falls in the voxels: the voxel under a thin top slab is
// carved too).
// `woods`: how it was met. w -2 to -3: where it comes in, under the slab's top; -2 from inside
// it, less through a side face: a wall of leaves, -2 - w how far out its crowns stand there (0
// between them, 1 on one: crown_shape over the wall, so a wood stepping up a slope shows crowns
// on its risers, not flat panels), xyz the wall's normal there (only with `walls`: else -2); w 0 to 1: on a crown carved in
// the band, how high on it (0 between crowns, 1 on a top), xyz the crown's normal there; w -1:
// the slab's flat top (not carved). `shift`: camera-relative to world (y for the walls).
// `keep` under 1: a thin wood (cut_keep), its crowns only in that share of their squares, and no
// wood under the band or between crowns: crowns on unseen trunks, the ground showing between
// them, whichever way the ray comes (no walls, no solid floor: a thin wood's voxels stood as pale
// green blocks, the owner's PC 2026-12-17).
float enter_woods(float3 p, float3 dir, float3 inv_dir, float3 lo, float3 hi, bool carved, float top, float band_dip,
                  float3 shift, bool walls, bool outside, float keep, out float4 woods) {
    float t_in = enter_distance(p, inv_dir, lo, hi);
    float3 at = p + dir * max(t_in, 0.0);
    const bool thin = keep < 1.0;
    if (thin && t_in >= 0.0) {
        // (Only the band: come in under it, the ray goes on to where it rises into it, if it does.)
        const float band_floor = top - band_dip;
        if (!carved || (at.y <= band_floor && dir.y <= 0.0)) {
            woods = float4(0.0, 1.0, 0.0, -1.0);
            return -1.0;
        }
        if (at.y < band_floor) {
            const float rise = t_in + (band_floor - at.y) / dir.y;
            if (rise >= t_in + exit_distance(at, inv_dir, lo, hi - lo)) {
                woods = float4(0.0, 1.0, 0.0, -1.0);
                return -1.0;
            }
            t_in = rise;
            at = p + dir * t_in;
        }
    }
    const bool side = t_in >= 0.0 && at.y < hi.y - 1e-3 * (hi.x - lo.x);
    woods = float4(0.0, 1.0, 0.0, side ? -2.0 : -1.0);
    const float3 off = (at - 0.5 * (lo + hi)) / (hi - lo);
    // (On one of the four faces: not from inside, where the far field begins among the trees.)
    const bool wall = walls && side && max(abs(off.x), abs(off.z)) > 0.5 - 1e-3;
    if (t_in < 0.0) {
        return t_in;
    }
    // Come in through a side face from outside the woods (`outside`: no wood's voxel met on the way
    // here; the view's, `walls`), the voxel its wood's top: the crowns carved down to the slab's
    // floor, not the band alone, so where a wood steps up a voxel (a slope, a taller stand) its riser
    // is a row of crowns against what is behind, not a box's wall (seen from up high the far woods
    // were a field of boxes and steps, the owner's PC, 2026-12-12). (From a wood's voxel next to it,
    // between its crowns, it stays the band: no holes down a flat wood's voxels' faces.)
    // (Twice the band at most: deeper, crowns k_crown_size apart would stand as spires.)
    const float dip = !thin && side && walls && outside && carved && top <= hi.y + 1e-3 * (hi.x - lo.x)
                          ? max(band_dip, min(top - lo.y, 2.0 * k_crown_dip))
                          : band_dip;
    const float band = top - dip; // (under it: solid)
    if (!thin && (!carved || at.y <= band)) {
        if (wall) {
            woods = wall_of_leaves(at + shift, off);
        }
        return t_in;
    }
    float t_end = t_in + exit_distance(at, inv_dir, lo, hi - lo);
    // Going down, a ray that reaches the band's floor in the slab meets the wood there at the latest.
    bool sure = false;
    if (dir.y < 0.0 && band >= lo.y) {
        const float t_band = t_in + (band - at.y) / dir.y;
        if (t_band <= t_end) {
            t_end = t_band;
            sure = true;
        }
    }
    // Samples a third of a crown's spacing apart across the ground (or as many as allowed: the
    // narrowest crown is two of them wide).
    const float run = length(dir.xz) * (t_end - t_in);
    // (A thin wood met by a ray not the view's, a shadow's or the sky's: a third as many at most.
    // Most of those go on through it, between its crowns, voxel after voxel.)
    const uint samples = clamp(uint(ceil(run * 3.0 / k_crown_size)), 1u, thin && !walls ? max(k_crown_samples / 3u, 1u) : k_crown_samples);
    for (uint s = 0; s <= samples; ++s) {
        const float t = t_in + (t_end - t_in) * float(s) / float(samples);
        const float3 q = p + dir * t;
        const float2 xz = q.xz + shift.xz;
        float2 slope;
        const float h = crown_shape(xz, k_crown_size, keep, slope);
        if (q.y <= top - dip * (1.0 - h) && (!thin || h > 0.0)) {
            if (side && s == 0u && !walls) {
                return t; // (woods: a side)
            }
            // (In the band a side is a crown cut by the voxel's face: with `walls`, the crown.)
            // The crown's normal: its slope (dip times the height's). For the view (`walls`),
            // where on the crown first: between this sample and the one before (outside it),
            // by halves. A sample's own place is up to a step inside the crown, and jumps a
            // step as the camera moves: its height and slope with it (a shimmer of crowns).
            float t_hit = t;
            float h_hit = h;
            float2 slope_hit = slope;
            if (walls && s > 0u) {
                float t_out = t_in + (t_end - t_in) * float(s - 1u) / float(samples);
                for (uint i = 0; i < k_crown_halves; ++i) {
                    const float t_mid = 0.5 * (t_out + t_hit);
                    const float3 m = p + dir * t_mid;
                    float2 slope_mid;
                    const float h_mid = crown_shape(m.xz + shift.xz, k_crown_size, keep, slope_mid);
                    if (m.y <= top - dip * (1.0 - h_mid) && (!thin || h_mid > 0.0)) {
                        t_hit = t_mid;
                        h_hit = h_mid;
                        slope_hit = slope_mid;
                    } else {
                        t_out = t_mid;
                    }
                }
            }
            // Lit by how high in the band it is met: on a crown that is the crown's height there;
            // on a voxel's face cutting a crown (the first sample, a side) it is lower, down to
            // the band's floor (so the face is not striped by the crowns' tops over it), and the
            // slope less with it.
            // (By the band's depth, as on a top: a riser carved deeper is lit as its crowns' tops.)
            const float met = saturate(1.0 - (top - (p.y + dir.y * t_hit)) / max(band_dip, 1e-4));
            const float cut = saturate(1.0 - 3.0 * (h_hit - met));
            woods = float4(normalize(float3(-band_dip * cut * slope_hit.x, 1.0, -band_dip * cut * slope_hit.y)), min(h_hit, met));
            return t_hit;
        }
    }
    woods = float4(0.0, 1.0, 0.0, 0.0); // (the band's floor, between crowns)
    return sure && !thin ? t_end : -1.0;
}

float3 unpack_normal(uint v) {
    if (water_voxel(v) || cut_voxel(v)) {
        return float3(0.0, 1.0, 0.0);
    }
    if (thin_voxel(v)) {
        return thin_axis(v);
    }
    const float u = float((v >> 16) & 255u) / 255.0 * 2.0 - 1.0;
    const float w = float((v >> 24) & 255u) / 255.0 * 2.0 - 1.0;
    float3 n = float3(u, w, 1.0 - abs(u) - abs(w));
    if (n.z < 0.0) {
        n.x = (1.0 - abs(w)) * sign_not_zero(u);
        n.y = (1.0 - abs(u)) * sign_not_zero(w);
    }
    return safe_normalize(n, float3(0.0, 1.0, 0.0));
}

// A voxel's normal as seen along `dir`: a thin voxel's face towards it (the other way round when
// its axis points along `dir`).
float3 seen_normal(uint v, float3 dir) {
    const float3 n = unpack_normal(v);
    return thin_voxel(v) && dot(n, dir) > 0.0 ? -n : n;
}

int wrap(int v, int n) {
    const int m = v % n;
    return m < 0 ? m + n : m;
}

// A brick's slot in its level's table (voxel::Clipmap::slot).
uint slot_of(int3 brick, int n) {
    return uint(wrap(brick.x, n) + n * (wrap(brick.y, n) + n * wrap(brick.z, n)));
}

// The first filled voxel along the ray from `origin` (camera-relative)
// along `dir` (unit), from distance `t_start` up to `t_limit` (a mesh drawn
// there, or 3e38), looking at levels `first_level` and up. With
// w.stand_ins only stand-in voxels count, so meshes still drawn are never
// covered by their own voxels. Out: the distance to the voxel, its packed
// colour and normal, and where it is (pool index * 512 + voxel). `skip`
// (xyz: camera-relative centre, w: radius; negative: none) is a stand-in
// still drawn as a mesh at t_limit: its own voxels, within two voxels of
// its bounding sphere, do not count (they would cover it), others in
// front of it do. `ground` (xyz: unit normal, w: offset; a camera-relative
// plane) leaves out voxels whose centre is less than half a voxel above
// it: a ray leaving a surface does not meet that surface's own voxels,
// however coarse the level it goes on in (zero normal: none left out).
// `hit_voxel`: metres the voxel it met spans (whichever level, or stand-in
// brick, it was found on). `crowns`: far woods' tops carved in crowns
// (enter_woods), or flat (their slabs whole). `hit_woods`: how a far wood (a
// cut voxel) was met (enter_woods' `woods`; w -1 for anything else), its side faces as walls of
// leaves only with `walls` (the far field's march: no other asks how).
bool march_voxels_carved(VoxelWorld w, float3 origin, float3 dir, uint first_level, float t_start, float t_limit,
                         float4 skip, float4 ground, bool crowns, bool walls, out float hit_t, out uint packed, out uint hit_at,
                         out float hit_voxel, out float4 hit_woods) {
    hit_voxel = 0.0;
    hit_woods = float4(0.0, 1.0, 0.0, -1.0);
    hit_at = 0u;
    hit_t = 0.0;
    packed = 0u;
    // No division by zero: axis-parallel rays get a tiny slope.
    const float3 safe = float3(abs(dir.x) > 1e-7 ? dir.x : 1e-7, abs(dir.y) > 1e-7 ? dir.y : 1e-7,
                               abs(dir.z) > 1e-7 ? dir.z : 1e-7);
    const float3 inv_dir = 1.0 / safe;
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const uint level_count = min(w.level_count, k_max_levels);
    if (level_count == 0u || n <= 0) {
        return false;
    }
    const bool stand_ins = (w.stand_ins & 1u) != 0u;

    float t = t_start;
    bool outside = true; // no wood's voxel met yet (enter_woods)
    // A ray leaves each window (a box) once for good, so once past a
    // level's window it only goes up. (One from far off may yet enter a
    // finer window, nearer the camera: it stays on the coarser level,
    // which holds the same things.)
    uint first = first_level;
    for (uint step = 0; step < k_max_steps; ++step) {
        if (t >= t_limit) {
            break;
        }
        const float3 p = origin + dir * t;
        // The finest level whose window holds the point.
        // (Levels are loaded as needed, not into an array: a dynamically
        // indexed local array spills, slowly on software GPUs.)
        uint level = level_count;
        Level l = load_level(levels, w.levels_offset, 0);
        int3 local = int3(0, 0, 0);
        for (uint i = first; i < level_count; ++i) {
            const Level c = load_level(levels, w.levels_offset, i);
            const int3 b = int3(floor((p - c.origin) / c.brick_size));
            if (all(b >= int3(0, 0, 0)) && all(b < int3(n, n, n))) {
                level = i;
                l = c;
                local = b;
                break;
            }
        }
        if (level == level_count) {
            break; // past the coarsest level: nothing more to hit
        }
        first = level;
        // Skip straight to the level's bricks, or out of its window when
        // the ray misses them all (the sky, mostly).
        const float window = l.brick_size * float(n);
        const float leave = exit_distance(p, inv_dir, l.origin, float3(window, window, window));
        const float reach = enter_distance(p, inv_dir, l.filled_min, l.filled_max);
        if (reach < 0.0 || reach >= leave || (stand_ins && !l.stands)) {
            t += leave + l.brick_size * 1e-4;
            continue;
        }
        if (reach > 0.0) {
            t += reach + l.brick_size * 1e-4;
            continue;
        }
        const int3 brick = l.brick + local;
        const float3 brick_min = l.origin + float3(local) * l.brick_size;
        const float brick_exit =
            exit_distance(p, inv_dir, brick_min, float3(l.brick_size, l.brick_size, l.brick_size));
        uint index = table.Load((level * slots + slot_of(brick, n)) * 4);
        // A brick not built yet: the next coarser level that has one stands
        // in (stepping no further than this brick, whose neighbours may be built).
        float sample_size = l.brick_size;
        float3 sample_min = brick_min;
        int3 sample_brick = brick; // (world brick coordinates: its world corner is these times its size)
        uint sample_level = level;
        int sample_y = local.y; // (in its level's window)
        if (index == k_unbuilt) {
            index = k_no_brick;
            for (uint j = level + 1; j < level_count; ++j) {
                const Level c = load_level(levels, w.levels_offset, j);
                const int3 b = int3(floor((p - c.origin) / c.brick_size));
                if (any(b < int3(0, 0, 0)) || any(b >= int3(n, n, n))) {
                    break;
                }
                const uint found = table.Load((j * slots + slot_of(c.brick + b, n)) * 4);
                if (found != k_unbuilt) {
                    index = found;
                    sample_size = c.brick_size;
                    sample_min = c.origin + float3(b) * c.brick_size;
                    sample_brick = c.brick + b;
                    sample_level = j;
                    sample_y = b.y;
                    break;
                }
            }
        }
        if (index == k_no_brick) {
            t += brick_exit + l.brick_size * 1e-4;
            continue;
        }
        const uint base = index * k_brick_bytes;
        if (stand_ins) {
            // A brick with no stand-in voxels (only meshes still drawn): skipped whole.
            const uint4 m0 = pool.Load4(base + k_stand_in_offset);
            const uint4 m1 = pool.Load4(base + k_stand_in_offset + 16);
            const uint4 m2 = pool.Load4(base + k_stand_in_offset + 32);
            const uint4 m3 = pool.Load4(base + k_stand_in_offset + 48);
            const uint4 any_set = m0 | m1 | m2 | m3;
            if ((any_set.x | any_set.y | any_set.z | any_set.w) == 0u) {
                t += brick_exit + l.brick_size * 1e-4;
                continue;
            }
        }
        const float voxel = sample_size / 8.0;
        const int3 v = clamp(int3(floor((p - sample_min) / voxel)), int3(0, 0, 0), int3(7, 7, 7));
        const uint i = uint(v.x + 8 * (v.y + 8 * v.z));
        const uint bits_at = stand_ins ? k_stand_in_offset : 0u;
        const uint word = pool.Load(base + bits_at + (i >> 5) * 4);
        const float3 centre = sample_min + (float3(v) + 0.5) * voxel;
        const bool own = dot(ground.xyz, centre) - ground.w < 0.5 * voxel && dot(ground.xyz, ground.xyz) > 0.5;
        if (((word >> (i & 31u)) & 1u) != 0u && !(skip.w >= 0.0 && length(p - skip.xyz) < skip.w + 2.0 * voxel) &&
            !own) {
            const uint found = pool.Load(base + 64 + i * 4);
            // A cut voxel: hit only where the ray meets its slab.
            float into = 0.0;
            float4 woods = float4(0.0, 1.0, 0.0, -1.0);
            // A thin wood's voxel come into under its crowns' band, going down: missed whatever is
            // over it (its top is at the slab's top or higher, so the band's floor no lower than
            // a band under that), with none of the lookups over and under it (most rays that cross
            // a thin wood low, towards the ground under it, cross many such voxels). (Not the
            // brick's top row: what is over it may not be built yet, and it is whole till known.)
            const float3 cell_min = sample_min + float3(v) * voxel;
            const bool under_thin = cut_voxel(found) && crowns && voxel < k_thin_voxel && cut_keep(found) < 1.0 &&
                                    dir.y <= 0.0 && (v.y < 7 || cut_top(found) < 1.0) &&
                                    p.y < cell_min.y + cut_top(found) * voxel - min(k_crown_dip, voxel);
            const uint fallen = w.stand_ins >> 24u;
            // (Not a far wood's cut voxels: they stand for whole trees, twigs and all.)
            const bool bare = fallen != 0u && leaf_voxel(found) && !cut_voxel(found) && voxel_turn(found) == k_turn_leaves &&
                              fallen_leaf(sample_brick * 8 + v, 0u, 0.97 * float(fallen) / 255.0);
            if (under_thin || bare || ((w.stand_ins & k_no_leaves) != 0u && leaf_voxel(found))) {
                into = -1.0;
            } else if (cut_voxel(found)) {
                // The woods' top: in this voxel (its slab ends under its top), at its top (nothing
                // over it), or in the slab of a cut voxel over it from that one's floor; else
                // more woods (or something else) are over it, and it is not carved.
                float top = cell_min.y + cut_top(found) * voxel;
                bool carved = crowns && cut_top(found) < 1.0;
                bool known = true; // (what is over it: else a brick not built yet, or the window's top)
                if (crowns && !carved) {
                    uint above = 0u;
                    bool open = false;
                    if (v.y < 7) {
                        const uint up = i + 8u;
                        open = ((pool.Load(base + bits_at + (up >> 5) * 4) >> (up & 31u)) & 1u) == 0u;
                        above = open ? 0u : pool.Load(base + 64 + up * 4);
                    } else if (sample_y + 1 < n) {
                        const uint over = table.Load((sample_level * slots + slot_of(sample_brick + int3(0, 1, 0), n)) * 4);
                        open = over == k_no_brick; // (one not built yet: unknown, left flat)
                        known = over != k_unbuilt;
                        if (over != k_no_brick && over != k_unbuilt) {
                            const uint up = uint(v.x + 64 * v.z);
                            const uint over_base = over * k_brick_bytes;
                            open = ((pool.Load(over_base + bits_at + (up >> 5) * 4) >> (up & 31u)) & 1u) == 0u;
                            above = open ? 0u : pool.Load(over_base + 64 + up * 4);
                        }
                    } else {
                        known = false; // (the window's top: unknown, left flat)
                    }
                    if (open) {
                        carved = true;
                    } else if (cut_voxel(above) && cut_bottom(above) == 0.0 && cut_top(above) < 1.0) {
                        carved = true;
                        top = cell_min.y + (1.0 + cut_top(above)) * voxel;
                    }
                }
                // A slab from its floor with the band reaching under it: more woods under it (the
                // gaps go on down), or not (its own ground: the slab's floor holds).
                const float dip = min(k_crown_dip, voxel);
                float lowest = cell_min.y + cut_bottom(found) * voxel;
                if (carved && cut_bottom(found) == 0.0 && top - dip < cell_min.y) {
                    uint below = 0u;
                    if (v.y > 0) {
                        const uint down = i - 8u;
                        if (((pool.Load(base + bits_at + (down >> 5) * 4) >> (down & 31u)) & 1u) != 0u) {
                            below = pool.Load(base + 64 + down * 4);
                        }
                    } else if (sample_y > 0) {
                        const uint under = table.Load((sample_level * slots + slot_of(sample_brick - int3(0, 1, 0), n)) * 4);
                        if (under != k_no_brick && under != k_unbuilt) {
                            const uint down = uint(v.x + 8 * (7 + 8 * v.z));
                            const uint under_base = under * k_brick_bytes;
                            if (((pool.Load(under_base + bits_at + (down >> 5) * 4) >> (down & 31u)) & 1u) != 0u) {
                                below = pool.Load(under_base + 64 + down * 4);
                            }
                        }
                    }
                    if (cut_voxel(below) && cut_top(below) == 1.0) {
                        lowest = top - dip;
                    }
                }
                const float3 shift = float3(sample_brick) * sample_size - sample_min; // camera-relative to world
                // (A thin wood's gaps only with its crowns carved, and in voxels finer than
                // k_thin_voxel: past those its crowns are a few pixels wide, and gaps between them
                // would sparkle as the camera moves; there it is whole, as a wood is.)
                // (Nor where what is over it is not known, a brick not built yet: whole, as before,
                // not a gap the whole wood's height while it streams.)
                const float keep = crowns && voxel < k_thin_voxel && (carved || known) ? cut_keep(found) : 1.0;
                into = enter_woods(p, dir, inv_dir, cell_min + float3(0.0, cut_bottom(found) * voxel, 0.0),
                                   cell_min + float3(voxel, cut_top(found) * voxel, voxel), carved, top,
                                   top - max(top - dip, lowest), shift, walls, outside, keep, woods);
                // (A wood's voxel passed: what comes next is among its crowns. Not a thin wood's
                // passed through: a thick wood's edge behind its fringe keeps its walls of leaves.)
                outside = outside && keep < 1.0 && into < 0.0;
            }
            if (into >= 0.0 && t + into < t_limit) {
                hit_t = t + into;
                packed = found;
                hit_at = index * 512u + i;
                hit_voxel = voxel;
                hit_woods = woods;
                return true;
            }
        }
        float step_to;
        if (word == 0u) {
            // The word's 32 voxels (a row block: all of x, 4 of y, 1 of z) are empty.
            const float3 block_min = sample_min + float3(0.0, float(v.y & ~3), float(v.z)) * voxel;
            step_to = exit_distance(p, inv_dir, block_min, float3(8.0, 4.0, 1.0) * voxel);
        } else {
            step_to = exit_distance(p, inv_dir, sample_min + float3(v) * voxel, float3(voxel, voxel, voxel));
        }
        t += min(step_to, brick_exit) + l.brick_size / 8.0 * 1e-4;
    }
    return false;
}

bool march_voxels_sized(VoxelWorld w, float3 origin, float3 dir, uint first_level, float t_start, float t_limit,
                        float4 skip, float4 ground, out float hit_t, out uint packed, out uint hit_at,
                        out float hit_voxel) {
    float4 hit_woods;
    return march_voxels_carved(w, origin, dir, first_level, t_start, t_limit, skip, ground, true, false, hit_t, packed,
                               hit_at, hit_voxel, hit_woods);
}

bool march_voxels_from(VoxelWorld w, float3 origin, float3 dir, uint first_level, float t_start, float t_limit,
                       float4 skip, float4 ground, out float hit_t, out uint packed, out uint hit_at) {
    float hit_voxel;
    return march_voxels_sized(w, origin, dir, first_level, t_start, t_limit, skip, ground, hit_t, packed, hit_at,
                              hit_voxel);
}

// From the camera, as march_voxels, and how a far wood was met (march_voxels_carved's hit_woods).
// It begins at the finest level whose window reaches t_start along the axes (half a window: 128
// voxels): a finer one holds points that far only in its window's corners, along the world's
// diagonals, where its voxels would show as wedges of finer squares fixed to the axes (and trees'
// leaves there plain voxels beside the coarser levels' crowns, voxel's k_crown_voxel).
bool march_voxels_woods(VoxelWorld w, float3 dir, float t_start, float t_limit, float4 skip, out float hit_t,
                        out uint packed, out uint hit_at, out float4 hit_woods) {
    float hit_voxel;
    uint first_level = 0u;
    {
        ByteAddressBuffer levels = read_buffer(w.levels);
        const uint level_count = min(w.level_count, k_max_levels);
        const float half_bricks = 0.5 * float(w.bricks_per_axis);
        for (uint i = 0u; i + 1u < level_count; ++i) {
            if (load_level(levels, w.levels_offset, i).brick_size * half_bricks >= t_start) {
                break;
            }
            first_level = i + 1u;
        }
    }
    return march_voxels_carved(w, float3(0.0, 0.0, 0.0), dir, first_level, t_start, t_limit, skip, float4(0.0, 0.0, 0.0, 0.0),
                               true, true, hit_t, packed, hit_at, hit_voxel, hit_woods);
}

// From the camera: the view ray through a pixel.
bool march_voxels(VoxelWorld w, float3 dir, float t_start, float t_limit, float4 skip, out float hit_t,
                  out uint packed, out uint hit_at) {
    return march_voxels_from(w, float3(0.0, 0.0, 0.0), dir, 0u, t_start, t_limit, skip, float4(0.0, 0.0, 0.0, 0.0),
                             hit_t, packed, hit_at);
}
