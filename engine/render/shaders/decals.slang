// Decal stamps, applied while shading (resolve.slang): each pixel tests the
// decals binned into its 16-pixel tile (src/decals.h), in order, and blends
// their material over the surface's. Masks are shapes worked out here, with
// edges anti-aliased to the pixel's footprint, so they stay sharp and calm
// at any distance.
#include "common.slang"

struct Decal {
    float4 rows[3]; // camera-relative position -> unit box ([-0.5, 0.5]^3)
    float4 color_opacity;
    float4 emissive_roughness;
    float metallic;
    float softness;
    uint shape;
    uint seed;
    uint maps[4]; // an image's: colour, normal, roughness, height (k_decal_no_map: none)
    float height_surface;
};
static const uint k_decal_bytes = 128;
static const uint k_decal_image = 6;
static const uint k_decal_dent = 7;
static const uint k_decal_web = 8;
static const uint k_decal_fracture = 9;
static const uint k_decal_patch = 0x200u; // k_decal_patch_bit: a wet decal that is a patch on the ground
static const uint k_decal_foot = 0x400u;  // k_decal_foot_bit: a patch shaped as a sole
static const uint k_decal_left = 0x800u;  // k_decal_left_bit: a left foot's
static const uint k_decal_press = 0x100u; // src/decals.h k_decal_press_bit
static const uint k_decal_no_map = 0xFFFFFFFFu; // rhi::k_no_descriptor
static const uint k_decal_tile = 16;

Decal load_decal(ByteAddressBuffer b, uint at) {
    Decal d;
    [unroll] for (uint r = 0; r < 3; ++r) { d.rows[r] = load4(b, at + r * 16); }
    d.color_opacity = load4(b, at + 48);
    d.emissive_roughness = load4(b, at + 64);
    const uint4 tail = b.Load4(at + 80);
    d.metallic = asfloat(tail.x);
    d.softness = asfloat(tail.y);
    d.shape = tail.z;
    d.seed = tail.w;
    [unroll] for (uint m = 0; m < 4; ++m) { d.maps[m] = k_decal_no_map; }
    d.height_surface = 0.5;
    if ((tail.z & 0xffu) == k_decal_image || (tail.z & k_decal_foot) != 0u) {
        const uint4 maps = b.Load4(at + 96);
        d.maps[0] = maps.x;
        d.maps[1] = maps.y;
        d.maps[2] = maps.z;
        d.maps[3] = maps.w;
        d.height_surface = asfloat(b.Load(at + 112));
    }
    return d;
}

// An image decal's texture at `uv`, filtered over the pixel's footprint there (`dx`, `dy`).
float4 decal_sample(uint descriptor, float2 uv, float2 dx, float2 dy) {
    return read_texture_nonuniform(descriptor).SampleGrad(get_sampler(k_sampler_anisotropic_wrap), uv, dx, dy);
}

// The mip an image decal's height map is read at over that footprint. (One mip for all of its
// lookups, and no anisotropic filter: a hole takes up to twenty, and written out with that filter
// they made every surface's shader so much larger that a software adapter's device gave up.)
float height_mip(uint height, float2 dx, float2 dy) {
    uint w, h;
    read_texture_nonuniform(height).GetDimensions(w, h);
    return max(0.5 * log2(max(length(dx) * length(dy) * float(w) * float(h), 1e-12)), 0.0);
}

// How far (0 to 1 of its depth) an image decal's hole sinks at q: by its height map (black
// the deepest, `surface` and brighter level), eased to nothing at the box's edges over `walls`.
float image_profile(uint height, float surface, float2 q, float walls, float mip) {
    const float edge = 1.0 - max(abs(q.x), abs(q.y));
    if (edge <= 0.0) {
        return 0.0;
    }
    const float h = read_texture_nonuniform(height).SampleLevel(get_sampler(k_sampler_linear_wrap), q * 0.5 + 0.5, mip).r;
    return saturate((surface - h) / surface) * saturate(edge / walls);
}

// A print's height map's level: by the pixel's footprint across the view alone (seen low, a
// pixel runs long along it, and the even blend of that length smeared the sole over its box: a
// dark slab far off), and never so coarse that its sole's outline is gone (8 texels across).
float press_mip(uint height, float2 dy) {
    uint w, h;
    read_texture_nonuniform(height).GetDimensions(w, h);
    const float finest = max(log2(max(length(dy) * float(max(w, h)), 1e-12)), 0.0);
    return min(finest, max(log2(float(min(w, h))) - 3.0, 0.0));
}

uint hash_uint(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float hash01(uint x) { return float(hash_uint(x) >> 8) * (1.0 / 16777216.0); }

float2 cell_point(int2 cell, uint seed) {
    const uint h = hash_uint(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ seed * 83492791u);
    return float2(cell) + float2(hash01(h), hash01(h ^ 0x9e3779b9u)) * 0.8 + 0.1;
}

// Smooth noise about 0, -0.5 to 0.5.
float crack_noise(float2 p, uint seed) {
    const int2 cell = int2(floor(p));
    float2 t = p - float2(cell);
    t = t * t * (3.0 - 2.0 * t);
    float4 h;
    for (uint i = 0; i < 4; ++i) {
        const int2 at = cell + int2(int(i & 1u), int(i >> 1u));
        h[i] = hash01(uint(at.x) * 73856093u ^ uint(at.y) * 19349663u ^ seed * 83492791u);
    }
    return lerp(lerp(h.x, h.y, t.x), lerp(h.z, h.w, t.x), t.y) - 0.5;
}

// A crack from `from` along `way`, thinning from `width` to nothing over `reach`: positive inside.
float crack_line(float2 q, float2 from, float2 way, float reach, float width) {
    const float2 p = q - from;
    const float t = saturate(dot(p, way) / reach);
    return width * (1.0 - t) - length(p - way * (t * reach));
}

// Positive inside, in units of the stamp's half width (q spans [-1, 1]). `phase` is the
// splat's rim phase, hash01(seed) * 2 pi (splat_phase): taken once per decal, not per lookup.
float decal_distance_at(uint shape, float2 q, uint seed, float phase) {
    const float r = length(q);
    if (shape == 1) { // rectangle
        return 1.0 - max(abs(q.x), abs(q.y));
    }
    if (shape == 2) { // ring
        return 0.18 - abs(r - 0.72);
    }
    if (shape == 3 || shape == k_decal_dent) { // splat; a dent, its rim as uneven: a disc with a seeded, wobbly rim
        const float a = atan2(q.y, q.x);
        const float rim = 0.68 + 0.12 * sin(3.0 * a + phase) + 0.07 * sin(5.0 * a + 2.0 * phase) +
                          0.04 * sin(11.0 * a + 3.0 * phase);
        return rim - r;
    }
    if (shape == 4) { // cracks: Voronoi cell borders, thinning towards the rim
        const float2 g = q * 3.0;
        const int2 base = int2(floor(g));
        float f1 = 1e9;
        float f2 = 1e9;
        for (int y = -1; y <= 1; ++y) {
            for (int x = -1; x <= 1; ++x) {
                const float2 p = cell_point(base + int2(x, y), seed);
                const float d = dot(g - p, g - p);
                if (d < f1) {
                    f2 = f1;
                    f1 = d;
                } else if (d < f2) {
                    f2 = d;
                }
            }
        }
        // Distance to the border with the second-nearest point, in g units.
        const float edge = (sqrt(f2) - sqrt(f1)) * 0.5;
        const float width = 0.09 * saturate(1.0 - r);
        return min((width - edge) / 3.0, 1.0 - r);
    }
    if (shape == k_decal_web) { // web: cracks out from the blow, rings of them broken from spoke to spoke
        const float spokes = 17.0;
        const float turn = atan2(q.y, q.x) / 6.2831853 + 0.5; // 0 to 1
        const int at = int(floor(turn * spokes));
        float nearest = 1e9;
        int sector = at; // between which two spokes
        for (int k = at - 1; k <= at + 1; ++k) {
            const uint wrapped = uint((k + 17) % 17);
            const uint h = hash_uint(wrapped * 73856093u ^ seed);
            const float angle = ((float(k) + 0.5 + 0.7 * (hash01(h) - 0.5)) / spokes - 0.5) * 6.2831853;
            // (Kinked a little as it runs.)
            const float bend = 0.05 * sin(r * 11.0 + 6.2831853 * hash01(h ^ 0x51ed27u));
            const float2 way = float2(cos(angle + bend * r), sin(angle + bend * r));
            const float along = dot(q, way);
            const float reach = 0.55 + 0.45 * hash01(h ^ 0x9e3779b9u); // some stop short
            const float off = abs(q.x * way.y - q.y * way.x);
            if (along > 0.0 && r < reach) nearest = min(nearest, off + 0.009 * saturate(r / reach));
            if (k <= at && q.x * way.y - q.y * way.x < 0.0) sector = k;
        }
        for (uint ring = 0; ring < 3; ++ring) {
            const uint h = hash_uint(uint((sector + 17) % 17) * 19349663u ^ ring * 83492791u ^ seed);
            if (hash01(h) < 0.15 + 0.2 * float(ring)) continue; // broken here
            const float at_r = (0.15 + 0.17 * float(ring)) * (0.88 + 0.24 * hash01(h ^ 0x7f4a7c15u));
            // (Straight from spoke to spoke, as glass breaks.)
            nearest = min(nearest, abs(r * cos(6.2831853 * (turn - (float(sector) + 1.0) / spokes)) - at_r) + 0.004);
        }
        const float crushed = 0.07 - r; // where it was struck: powder
        return max(min(0.015 - nearest, 1.0 - r), crushed);
    }
    if (shape == k_decal_fracture) { // fracture: seven cracks wandering out from the blow, each forking once
        if (r > 1.0) return -1.0; // (none reaches so far; 1 - r is so near 0 there that a ring of it would show)
        const float2 wander = float2(crack_noise(q * 3.1 + 9.0, seed), crack_noise(q * 3.1 + 9.0, seed ^ 77u)) * 0.16 +
                              float2(crack_noise(q * 11.0 + 30.0, seed), crack_noise(q * 11.0 + 30.0, seed ^ 77u)) * 0.05;
        const float2 w = q + wander * saturate(r * 4.0);
        float inside = 0.045 * (1.0 + 0.8 * crack_noise(q * 25.0 + 50.0, seed)) - r; // (crushed where it was struck)
        for (uint k = 0; k < 7; ++k) {
            const uint h = hash_uint(k * 73856093u ^ seed);
            const float angle = (float(k) + 0.5 + 0.9 * (hash01(h) - 0.5)) / 7.0 * 6.2831853;
            const float reach = 0.35 + 0.6 * hash01(h ^ 0x9e3779b9u);
            const float width = 0.02 * (0.45 + 0.55 * reach);
            const float2 way = float2(cos(angle), sin(angle));
            inside = max(inside, crack_line(w, float2(0.0, 0.0), way, reach, width));
            const float at = reach * (0.25 + 0.35 * hash01(h ^ 0x51ed27u));
            const float off = (hash01(h ^ 0x7f4a7c15u) > 0.5 ? 1.0 : -1.0) * (0.5 + 0.5 * hash01(h ^ 0x1234567u));
            inside = max(inside, crack_line(w, way * at, float2(cos(angle + off), sin(angle + off)),
                                            (reach - at) * (0.55 + 0.4 * hash01(h ^ 0x77777u)), width * (1.0 - at / reach) * 0.8));
        }
        return inside;
    }
    return 1.0 - r; // disc
}

float splat_phase(uint seed) { return hash01(seed) * 6.2831853; }

float decal_distance(uint shape, float2 q, uint seed) {
    return decal_distance_at(shape, q, seed, (shape == 3 || shape == k_decal_dent) ? splat_phase(seed) : 0.0);
}

// As decal_distance, a shoe's sole (q.y 1: the toes' end; q.x toward a left foot's outer side): its heel, its waist
// dry on the inner side where the arch keeps off the ground, its ball leaning in to a round toe.
float sole_distance(float2 q, bool left) {
    const float along = 0.5 + 0.5 * q.y;
    const float heel = saturate((0.16 - along) / 0.14);
    const float toe = saturate((along - 0.70) / 0.28);
    const float wide = (0.64 + 0.28 * smoothstep(0.4, 0.72, along)) * sqrt(saturate(1.0 - heel * heel) * saturate(1.0 - toe * toe));
    const float out_by = (left ? q.x : -q.x) + 0.06 * smoothstep(0.3, 0.9, along);
    const float arch = 0.42 * smoothstep(0.22, 0.38, along) * (1.0 - smoothstep(0.46, 0.62, along));
    return min(0.6 * (wide - abs(out_by) - arch * saturate(-out_by / 0.2)), 2.0 * min(along - 0.02, 0.98 - along));
}

// How wet (0 to 1) a print is at q (as sole_distance's) through its picture (Decal::height_map: 0 never wet, the
// brighter the later it dries), `water` of it left: it dries from its rims and its thin places in, each print (`seed`)
// in its own way, pressed harder on one end or side than the next. `aa`: a pixel, in q.
float sole_wet(uint picture, float2 q, bool left, uint seed, float water, float aa) {
    const float2 at = float2(left ? q.x : -q.x, -q.y); // (the pictures: a right foot's, its toes at the top)
    uint w, h;
    read_texture_nonuniform(picture).GetDimensions(w, h);
    // (`aa` is of its width. No coarser than eight texels across: its edges would be wet, and it a box.)
    const float mip = clamp(log2(max(0.5 * aa * float(w), 1e-6)), 0.0, max(log2(float(min(w, h))) - 3.0, 0.0));
    const float late = read_texture_nonuniform(picture).SampleLevel(get_sampler(k_sampler_linear_wrap), at * 0.5 + 0.5, mip).r;
    const float2 lean = float2(hash01(seed), hash01(seed ^ 0x51ed27u)) * 2.0 - 1.0;
    const float2 turn = 6.2831853 * float2(hash01(seed ^ 0x7f4a7c15u), hash01(seed ^ 0x1234567u));
    const float uneven = 0.10 * dot(lean, at) + 0.07 * sin(3.1 * at.x + turn.x) * sin(7.3 * at.y + turn.y);
    const float dry = lerp(0.90, 0.10, saturate(water)) + uneven * (1.0 - 0.5 * water);
    // (Far off its grooves and its ground blend: so does where it is dry.)
    const float soft = lerp(0.07, 0.45, saturate(mip * 0.2));
    // (Thin where it is about to dry, so lighter.)
    const float rim = saturate((1.0 - max(abs(at.x), abs(at.y))) / max(aa, 0.02));
    return rim * saturate(water * 4.0) * smoothstep(dry - soft, dry + soft, late) * smoothstep(0.0, 0.05, late) *
           lerp(0.55, 1.0, smoothstep(dry, dry + 0.45, late));
}

// How far (0 to 1 of its depth) a hole decal sinks at q: its shape's distance inside, over the
// walls' width (softness, at least a pixel `aa` so the lip never aliases), eased so the floor
// is flat and the walls round off at the lip.
float hole_ease(float distance, float walls) {
    const float t = saturate(distance / walls);
    return t * t * (3.0 - 2.0 * t);
}

// (Holes are disc, rectangle and splat only, which need no seed: cracks would need theirs.)
float hole_profile(uint shape, float2 q, float phase, float walls) {
    return hole_ease(decal_distance_at(shape, q, 0u, phase), walls);
}

// A hole decal's parallax: from the surface at q0, along the view ray (dq per metre along it,
// sinking `sink` metres a metre), the first point under the hole's surface, found by `steps`
// even steps then halving. The ray is followed to the floor's depth or to where it leaves the
// stamp, whichever is first (the profile is 0 outside the stamp, so the ray has met the hole
// by then, even grazing). Returns the q there and (z) the ray's depth there, 0 to 1 of `depth`.
float3 hole_march(uint shape, float phase, float walls, float depth, float2 q0, float2 dq, float sink,
                  float reach, uint steps) {
    float before = 0.0;
    float s = reach;
    for (uint i = 1; i <= steps; ++i) {
        const float at = reach * float(i) / float(steps);
        if (at * sink >= depth * hole_profile(shape, q0 + dq * at, phase, walls)) {
            s = at;
            break;
        }
        before = at;
    }
    float lo = before;
    float hi = s;
    [loop] for (uint k = 0; k < 4; ++k) {
        const float mid = 0.5 * (lo + hi);
        if (mid * sink >= depth * hole_profile(shape, q0 + dq * mid, phase, walls)) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    return float3(q0 + dq * hi, saturate(hi * sink / max(depth, 1e-4)));
}

// How much of the sun (0 to 1) reaches a point `deep` (0 to 1 of `hole` metres) down a sunk decal
// at q: a few steps up the sun's ray, in shade where the hole's own floor, wall or lip stands over
// it, softly as a wide source's edge. `rise` is how fast the ray climbs out (a metre along it).
// (`image`, a constant at each call: by its height map, else by its shape's profile.)
float hole_sun(bool image, Decal d, uint shape, float phase, float walls, float hole, float2 q, float deep,
               float3 sun, float3 up, float aa, float mip) {
    const float rise = dot(sun, up);
    const float2 dq = 2.0 * float2(dot(d.rows[0].xyz, sun), dot(d.rows[2].xyz, sun));
    const float start = hole * deep;
    // (Too shallow or too far off for its shade to cross a pixel, or no sun on the surface at all.)
    if (rise <= 0.02 || start * length(dq) <= aa * rise) {
        return 1.0;
    }
    const uint steps = 6;
    float over = 0.0;
    [loop] for (uint i = 1; i <= steps; ++i) {
        const float climbed = start * float(i) / float(steps);
        const float2 there = q + dq * (climbed / rise);
        const float sunk = image ? image_profile(d.maps[3], d.height_surface, there, walls, mip)
                                 : hole_profile(shape, there, phase, walls);
        over = max(over, start - climbed - hole * sunk);
    }
    return 1.0 - smoothstep(0.02, 0.18, over / hole);
}

// `n` bent to a sunk decal's slope: `grad` is its profile's slope per unit of q, each way. Per
// metre along the stamp's axes laid onto the surface, so a sloped road's floor keeps its slope and
// normal map, and there is no seam at the lip.
float3 sunk_normal(Decal d, float3 n, float hole, float2 grad) {
    const float2 slope = hole * grad * 2.0 * float2(length(d.rows[0].xyz), length(d.rows[2].xyz));
    const float3 ax = safe_normalize(d.rows[0].xyz, float3(1.0, 0.0, 0.0));
    const float3 az = safe_normalize(d.rows[2].xyz, float3(0.0, 0.0, 1.0));
    return safe_normalize(n + (ax - n * dot(ax, n)) * slope.x + (az - n * dot(az, n)) * slope.y, n);
}

static const float k_crack_low = 0.03; // metres a drawn crack is taken to be deep, for the water in it

// Blends every decal over `pixel` into the surface's material; `wet`
// (0 to 1) takes the most of the wet decals there. A hole decal (Decal::depth) also bends
// `n` to its walls and floor where it is seen, and `sun_open` (0 to 1) is how much of the sun
// (its direction `sun`) its own walls let in there; `low`, how many metres under the surface its
// walls or floor lie there (water stands in it). A print (press) takes only the terrain
// (`ground`: not a road, a rock or a shoe standing in it), the deepest of those over the pixel
// tinting it once (prints walked over each other do not darken it again and again).
void apply_decals(uint buffer, uint decal_offset, uint tile_offset, uint entry_offset, uint columns,
                  uint rows, uint2 pixel, float3 world, float3 from_eye, inout float3 n, float pixel_size, inout float3 base,
                  inout float roughness, inout float metallic, inout float3 emissive, float3 sun, bool ground, out float wet,
                  out float sun_open, out float low, out float covered) {
    covered = 0.0; // the share of the surface under what is stamped on it
    wet = 0.0;
    low = 0.0;
    sun_open = 1.0;
    float pressed_most = 0.0;            // the deepest print's share over the pixel
    float3 press_tint = float3(1.0, 1.0, 1.0);
    float press_rough = 1.0;
    if (columns == 0) {
        return;
    }
    // (How many times a tile's side is doubled, in the columns' top byte: a frame finer than the screen.)
    const uint across = columns & 0xffffffu;
    const uint2 tile = min(pixel / (k_decal_tile << (columns >> 24)), uint2(across - 1, rows - 1));
    ByteAddressBuffer b = read_buffer(buffer);
    const uint2 list = b.Load2(tile_offset + (tile.y * across + tile.x) * 8);
    for (uint i = 0; i < list.y; ++i) {
        const uint index = b.Load(entry_offset + (list.x + i) * 4);
        const Decal d = load_decal(b, decal_offset + index * k_decal_bytes);
        const float4 p1 = float4(world, 1.0);
        const float3 p = float3(dot(d.rows[0], p1), dot(d.rows[1], p1), dot(d.rows[2], p1));
        if (any(abs(p) > 0.5)) {
            continue;
        }
        const uint shape = d.shape & 0xffu;
        const bool press = (d.shape & k_decal_press) != 0u; // (a print: the surface keeps its look)
        const float hole = float(d.shape >> 16) * (press ? 0.001 : 0.01); // metres deep (0: flat)
        if (press && !ground) {
            continue;
        }
        if (shape == 5) {
            // Wet: all of the box, its top edge (the waterline) soft; how
            // wet is handed on (weather_surface wets the surface with it,
            // as the rain does, after the voxel cones' dry roughness).
            if ((d.shape & k_decal_patch) != 0u) {
                // A patch: a splat's or a sole's outline, on what faces up from it; the box's height fades it out, so a
                // kerb's side or a shoe's toe in it takes none.
                const float3 patch_up = safe_normalize(d.rows[1].xyz, float3(0.0, 1.0, 0.0));
                const float pixel_q = pixel_size * 2.0 * max(length(d.rows[0].xyz), length(d.rows[2].xyz));
                const float soft = max(d.softness, pixel_q);
                const bool foot = (d.shape & k_decal_foot) != 0u;
                const bool left = (d.shape & k_decal_left) != 0u;
                float share;
                if (foot && d.maps[3] != k_decal_no_map) {
                    // (Its colour's first: how much of it its reach leaves.)
                    share = d.color_opacity.r * sole_wet(d.maps[3], p.xz * 2.0, left, d.seed, d.color_opacity.a, pixel_q);
                } else {
                    const float within = foot ? sole_distance(p.xz * 2.0, left) : decal_distance(3u, p.xz * 2.0, d.seed);
                    share = d.color_opacity.a * smoothstep(0.0, soft, within);
                }
                wet = max(wet, share *
                                   saturate((dot(n, patch_up) - 0.5) * 4.0) * saturate((0.5 - abs(p.y)) * 4.0));
                continue;
            }
            wet = max(wet, d.color_opacity.a * saturate((0.5 - p.y) / max(d.softness, 1e-3)));
            continue;
        }
        // Surfaces facing away from the stamp's direction take none of it.
        const float3 up = safe_normalize(d.rows[1].xyz, float3(0.0, 1.0, 0.0));
        const float facing = saturate((dot(n, up) - 0.1) * 2.5);
        const float depth = saturate((0.5 - abs(p.y)) * 8.0);
        // One pixel, in q units (q = 2 * p.xz).
        const float aa = max(pixel_size * 2.0 * max(length(d.rows[0].xyz), length(d.rows[2].xyz)), 1e-5);
        if (shape == k_decal_image) {
            // A picture: its maps over the stamp's face. The pixel's footprint in the picture:
            // a pixel across the view, longer along it by how shallowly the surface is seen.
            const float3 v = safe_normalize(from_eye, float3(0.0, 0.0, -1.0));
            const float sink = -dot(v, up);
            const float2 dq = 2.0 * float2(dot(d.rows[0].xyz, v), dot(d.rows[2].xyz, v));
            const float run = length(dq);
            const float2 along = run > 1e-6 ? dq / run : float2(1.0, 0.0);
            const float2 dx = along * (0.5 * aa / max(abs(sink), 0.125));
            const float2 dy = float2(-along.y, along.x) * (0.5 * aa);
            const float w = max(d.softness, aa);
            float2 at = p.xz * 2.0;
            float deep = 0.0;
            float open = 1.0;                // the sun its walls let in
            float2 sunk = float2(0.0, 0.0);  // its height map's slope, where that lights it
            const float fade = d.color_opacity.a * facing * depth;
            if (fade <= 0.0) {
                continue;
            }
            // (A print outside its stamp: the ground there is at its surface, so nothing of it shows.)
            if (press && max(abs(at.x), abs(at.y)) >= 1.0) {
                continue;
            }
            if (hole > 0.0 && d.maps[3] != k_decal_no_map && sink > 0.0) {
                // Sunk by its height map: where the view ray first meets the map's surface
                // (as a hole's march, the profile read from the picture).
                const float walls = max(d.softness, max(aa, 0.02));
                const float run2 = max(run * run, 1e-12);
                const float bq = dot(at, dq);
                const float leave = (-bq + sqrt(max(bq * bq - run2 * (dot(at, at) - 2.0), 0.0))) / run2;
                const float reach = min(hole / max(sink, 1e-4), leave);
                const float across = reach * run / aa;
                const float mip = press ? press_mip(d.maps[3], dy) : height_mip(d.maps[3], dx, dy);
                if (across > 1.0) {
                    // Even steps until it is under the surface (or out of the stamp), then three halvings.
                    // (A print's walls, seen low: more steps, or they show in bands.)
                    const uint steps = uint(clamp(ceil(across), 2.0, press ? 16.0 : 8.0));
                    float lo = 0.0;
                    float hi = reach;
                    uint halvings = 0;
                    [loop] for (uint k = 1; k <= steps + 3 && halvings < 3; ++k) {
                        const bool fine = hi < reach || k > steps;
                        const float t = fine ? 0.5 * (lo + hi) : reach * float(k) / float(steps);
                        halvings += fine ? 1 : 0;
                        if (t * sink >= hole * image_profile(d.maps[3], d.height_surface, at + dq * t, walls, mip)) {
                            hi = t;
                        } else {
                            lo = t;
                        }
                    }
                    at = at + dq * hi;
                }
                deep = image_profile(d.maps[3], d.height_surface, at, walls, mip);
                if (deep > 0.0) {
                    // (A print's walls are too low to shade its floor from the sun: not looked up.)
                    open = press ? 1.0 : hole_sun(true, d, shape, 0.0, walls, hole, at, deep, sun, up, aa, mip);
                    if (d.maps[1] == k_decal_no_map) {
                        // No normal map of its own: its walls are lit by the height map's slope.
                        if (press) {
                            // A print's: either side over a texel each way (a texel is a centimetre of
                            // sole: its slope from one sample on, a step from texel to texel, lit its
                            // walls in squares seen close).
                            uint w, h;
                            read_texture_nonuniform(d.maps[3]).GetDimensions(w, h);
                            const float2 e = max(float2(aa, aa), 2.0 / float2(max(w, 1u), max(h, 1u)));
                            [loop] for (uint c = 0; c < 2; ++c) {
                                const float2 off = c == 0 ? float2(e.x, 0.0) : float2(0.0, e.y);
                                const float slope = (image_profile(d.maps[3], d.height_surface, at + off, walls, mip) -
                                                     image_profile(d.maps[3], d.height_surface, at - off, walls, mip)) /
                                                    (2.0 * (c == 0 ? e.x : e.y));
                                sunk += c == 0 ? float2(slope, 0.0) : float2(0.0, slope);
                            }
                        } else {
                            const float e = max(aa, 0.015);
                            [loop] for (uint c = 0; c < 2; ++c) {
                                const float2 off = c == 0 ? float2(e, 0.0) : float2(0.0, e);
                                const float to = image_profile(d.maps[3], d.height_surface, at + off, walls, mip);
                                sunk += c == 0 ? float2((to - deep) / e, 0.0) : float2(0.0, (to - deep) / e);
                            }
                        }
                    }
                }
            }
            const float edge = 1.0 - max(abs(at.x), abs(at.y));
            if (edge <= 0.0) {
                continue;
            }
            const float2 uv = at * 0.5 + 0.5;
            // Its colour, normal and roughness images: one lookup in a loop, as the height map's above.
            float4 images[3] = { float4(1.0, 1.0, 1.0, 1.0), float4(0.5, 0.5, 1.0, 1.0), float4(1.0, 1.0, 1.0, 1.0) };
            [loop] for (uint m = 0; m < 3 && images[0].a > 0.0; ++m) {
                if (d.maps[m] != k_decal_no_map) {
                    images[m] = decal_sample(d.maps[m], uv, dx, dy);
                }
            }
            const float4 colour = images[0];
            const float a = fade * colour.a * saturate(edge / w + 0.5 * aa / w);
            if (a <= 0.0) {
                continue;
            }
            if (d.maps[1] != k_decal_no_map) {
                // Its normal map, in the stamp's own frame laid onto the surface.
                const float2 xy = images[1].rg * 2.0 - 1.0;
                const float3 ax = safe_normalize(d.rows[0].xyz, float3(1.0, 0.0, 0.0));
                const float3 az = safe_normalize(d.rows[2].xyz, float3(0.0, 0.0, 1.0));
                const float3 tx = ax - n * dot(ax, n);
                const float3 tz = az - n * dot(az, n);
                const float3 bent = safe_normalize(n * sqrt(saturate(1.0 - dot(xy, xy))) + tx * xy.x - tz * xy.y, n);
                n = safe_normalize(lerp(n, bent, a), n);
            } else if (any(sunk != float2(0.0, 0.0))) {
                n = safe_normalize(lerp(n, sunk_normal(d, n, hole, sunk), a), n);
            }
            if (press) {
                // A print: the surface's own look, tinted and shaded where it is pressed (its
                // flat margin untouched), its roughness scaled: the deepest print's, after the loop.
                const float pressed = a * smoothstep(0.0, 0.15, deep);
                sun_open = min(sun_open, lerp(1.0, open, pressed));
                if (pressed * (0.5 + deep) > pressed_most) {
                    pressed_most = pressed * (0.5 + deep);
                    press_tint = lerp(float3(1.0, 1.0, 1.0), d.color_opacity.rgb * lerp(1.0, 0.85, deep), pressed);
                    press_rough = lerp(1.0, d.emissive_roughness.a, pressed);
                }
                continue;
            }
            sun_open = lerp(sun_open, open, a);
            low = lerp(low, hole * deep, a);
            const float shade = lerp(1.0, 0.5, deep); // (a hole's floor sees less sky)
            base = lerp(base, d.color_opacity.rgb * colour.rgb * shade, a);
            float rough = d.emissive_roughness.a;
            if (d.maps[2] != k_decal_no_map) {
                rough = images[2].r; // (a material's roughness-metal image: roughness in red)
            }
            roughness = lerp(roughness, rough, a);
            metallic = lerp(metallic, d.metallic, a);
            covered = lerp(covered, 1.0, a);
            emissive = lerp(emissive, d.emissive_roughness.rgb, a);
            continue;
        }
        if (d.color_opacity.a * facing * depth <= 0.0) {
            continue;
        }
        // Cracks are thin (their distance peaks near 0.03): soften them in
        // proportion, so the default softness still stamps them fully.
        const float softness = shape == 4 || shape == k_decal_web || shape == k_decal_fracture ? d.softness * 0.1 : d.softness;
        const float w = max(softness, aa);
        const float2 q0 = p.xz * 2.0;
        const float phase = shape == 3 || shape == k_decal_dent ? splat_phase(d.seed) : 0.0;
        const float distance0 = decal_distance_at(shape, q0, d.seed, phase);
        const float mask = saturate(distance0 / w + 0.5 * aa / w);
        if (hole > 0.0 && facing > 0.0 && mask > 0.0) {
            // A hole seen into: where the view ray, from this pixel of the surface, first meets
            // the hole's walls or floor. Its colour there (darker deeper, as the sky sees less
            // of it), its normal the surface's bent by the profile's slope; past the lip, the
            // surface as it is. `from_eye` is the view's own ray (a mirror's in a mirror's view).
            const float3 v = safe_normalize(from_eye, float3(0.0, 0.0, -1.0));
            const float sink = -dot(v, up);
            const float walls = max(d.softness, max(aa, 0.02));
            const float lip = hole_ease(distance0, walls);
            if (lip > 0.0 && sink > 0.0) {
                const float2 dq = 2.0 * float2(dot(d.rows[0].xyz, v), dot(d.rows[2].xyz, v));
                const float run = length(dq); // q a metre along the ray
                // To the floor's depth or out of the stamp (where |q| reaches sqrt 2), whichever
                // is nearer.
                const float run2 = max(run * run, 1e-12);
                const float b = dot(q0, dq);
                const float leave = (-b + sqrt(max(b * b - run2 * (dot(q0, q0) - 2.0), 0.0))) / run2;
                const float reach = min(hole / max(sink, 1e-4), leave);
                // How far the ray crosses the stamp, in pixels: under one, the parallax can't show
                // (a far or shallow hole); else a step a pixel or more, at most 12.
                const float across = reach * run / aa;
                float2 at = q0;
                float deep = lip;
                float lookup = lip; // the profile at `at`
                if (across > 1.0) {
                    const uint steps = uint(clamp(ceil(across), 2.0, 12.0));
                    const float3 hit = hole_march(shape, phase, walls, hole, q0, dq, sink, reach, steps);
                    at = hit.xy;
                    // The profile where it lands, or the ray's own depth (the landing can fall
                    // just past a far lip, where the profile is already 0).
                    const float landed = hole_profile(shape, at, phase, walls);
                    deep = max(landed, hit.z);
                    lookup = landed;
                }
                if (deep > 0.0) {
                    // The slope where the ray lands (forward differences against `lookup`).
                    const float e = 0.005;
                    const float gx = (hole_profile(shape, at + float2(e, 0.0), phase, walls) - lookup) / e;
                    const float gz = (hole_profile(shape, at + float2(0.0, e), phase, walls) - lookup) / e;
                    const float3 hn = sunk_normal(d, n, hole, float2(gx, gz));
                    const float a = d.color_opacity.a * mask * facing * depth;
                    n = safe_normalize(lerp(n, hn, a), n);
                    if (shape == k_decal_dent) {
                        base *= lerp(1.0, 0.7, deep * a); // (pushed in: a little less sky, the paint its own)
                        continue;
                    }
                    sun_open = lerp(sun_open, hole_sun(false, d, shape, phase, walls, hole, at, lookup, sun, up, aa, 0.0), a);
                    low = lerp(low, hole * deep, a);
                    const float shade = lerp(1.0, 0.35, deep); // (a hole's floor sees little sky)
                    base = lerp(base, d.color_opacity.rgb * shade, a);
                    roughness = lerp(roughness, d.emissive_roughness.a, a);
                    metallic = lerp(metallic, d.metallic, a);
                    covered = lerp(covered, 1.0, a);
                    emissive = lerp(emissive, d.emissive_roughness.rgb, a);
                    continue;
                }
            }
        }
        if (shape == k_decal_dent) continue; // (a dent seen from its own plane, or past its lip)
        const float a = d.color_opacity.a * mask * facing * depth;
        sun_open = lerp(sun_open, 1.0, a);
        // (Flat over what it lies on: a patch fills a hole. A crack is a thin one itself.)
        const bool crack = shape == 4 || shape == k_decal_web || shape == k_decal_fracture;
        low = crack ? max(low, k_crack_low * a) : lerp(low, 0.0, a);
        base = lerp(base, d.color_opacity.rgb, a);
        roughness = lerp(roughness, d.emissive_roughness.a, a);
        metallic = lerp(metallic, d.metallic, a);
        covered = lerp(covered, 1.0, a);
        emissive = lerp(emissive, d.emissive_roughness.rgb, a);
    }
    base *= press_tint;
    roughness *= press_rough;
}
