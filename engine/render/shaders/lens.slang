// The weather on the camera's lens (FrameInput's lens_*; the CPU keeps how wet and how frosted it is:
// editor/src/weather_lens.h): drops of rain that sit, dry and are struck anew, drops that run down leaving a
// trail and beads behind them, and frost growing in from the picture's edges. Each drop is a little lens of
// its own: the picture upside down in it, dark at its rim. Worked out at each pixel from a hash of its cell
// and the clock: no texture, nothing kept from earlier frames. Lengths are shares of the picture's height,
// so a drop is as large at any resolution. (post.slang's image pass, on the light before exposure.)

static const float k_lens_round = 3600.0; // the clocks' round: every drop's lives go a whole number of times in it

struct LensHere {
    float2 shift;  // where the picture is read from this pixel, from its own place (heights)
    float cover;   // how much of the pixel is a drop's
    float shade;   // the light left at a drop's rim
    float squeeze; // how many of the picture's pixels a drop packs into one, across
    float frost;   // how much is frost's
    float crystal; // 0 to 1: how thick its crystals are here
};

float4 lens_random(uint a, uint b, uint c) {
    uint3 v = uint3(a, b, c) * uint3(1664525u, 1013904223u, 2654435761u) + uint3(374761393u, 1664525u, 1013904223u);
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return float4(float3(v & 0xFFFFFFu), float((v.x ^ (v.y >> 8u)) & 0xFFFFFFu)) / 16777216.0;
}

// A drop over what is there: `d` from its middle, `r` its radius, `turn` its shape (0 to 1 each), `deep` how
// far round it shows (heights), `texel` a pixel's height.
void lens_drop(inout LensHere here, float2 d, float r, float2 turn, float deep, float texel) {
    const float away = length(d);
    if (r < texel || away > r * 1.3) {
        return;
    }
    // (Never quite round: twice and three times about.)
    const float2 u = away > 0.0 ? d / away : float2(1.0, 0.0);
    const float twice = lerp(u.x * u.x - u.y * u.y, 2.0 * u.x * u.y, turn.x);
    const float thrice = u.y * (3.0 - 4.0 * u.y * u.y) * (turn.y * 2.0 - 1.0);
    const float edge = r * (1.0 + 0.09 * twice + 0.07 * thrice);
    const float q = away / edge;
    const float soft = clamp(2.0 * texel / edge, 0.3, 0.7); // (nearer than the lens can focus)
    const float cover = 1.0 - smoothstep(1.0 - soft, 1.0, q);
    if (cover <= here.cover) {
        return;
    }
    here.cover = cover;
    here.squeeze = 1.0 + deep / edge;
    // (Bent more toward the rim, as a cap of water is steeper there.)
    here.shift = -d - u * (q * (0.6 + 0.4 * q * q) * deep);
    here.shade = 1.0 - 0.3 * smoothstep(0.3, 0.95, q);
}

// Drops that sit: one at most in each cell of a grid, `rows` to the picture's height; each lives for 9 to 24 seconds,
// then another strikes elsewhere in the cell.
void lens_sitting(inout LensHere here, float2 p, float rows, float wet, float clock, uint seed, float texel) {
    const float2 g = p * rows;
    const int2 cell = int2(floor(g));
    const float4 own = lens_random(uint(cell.x), uint(cell.y), seed);
    const float lives = 150.0 + floor(own.x * 250.0);
    const float t = clock * (lives / k_lens_round) + own.y;
    const float life = frac(t);
    const float4 h = lens_random(uint(cell.x), uint(cell.y), seed + 17u + uint(floor(t)) % uint(lives));
    // (As it dries they shrink away, the last come first; one struck spreads at once and is gone by its life's end.)
    const float there = saturate((wet - h.w) * 5.0) * smoothstep(0.0, 0.012, life) * (1.0 - smoothstep(0.6, 1.0, life));
    if (there <= 0.0) {
        return;
    }
    const float r = lerp(0.07, 0.23, h.z * h.z) * sqrt(there) / rows;
    const float2 middle = (float2(cell) + 0.5 + (h.xy - 0.5) * 0.44) / rows;
    lens_drop(here, p - middle, r, own.zw, 0.11, texel);
}

// Drops that run: one at most in each column, down the picture in 5 to 10 seconds by fits and starts, along a crooked
// way; behind it a trail that closes up, and beads.
static const float k_lens_column = 0.11;
static const float k_lens_trail = 0.3;
void lens_running(inout LensHere here, float2 p, float wet, float clock, uint seed, float texel) {
    const float column = floor(p.x / k_lens_column);
    const float4 own = lens_random(uint(int(column)), 7919u, seed);
    const float lives = 360.0 + floor(own.x * 360.0);
    const float t = clock * (lives / k_lens_round) + own.y;
    const float life = frac(t);
    const float4 h = lens_random(uint(int(column)), seed + 31u, uint(floor(t)) % uint(lives));
    if (h.w >= wet * 0.7) {
        return;
    }
    const float head = -0.1 + (1.2 + k_lens_trail * 1.6) * (life + 0.045 * sin(life * 18.8496 + own.z * 6.2832) - 0.045 * sin(own.z * 6.2832));
    const float above = head - p.y;
    const float r = lerp(0.008, 0.017, h.x) * saturate((wet * 0.7 - h.w) * 8.0);
    if (above < -r * 1.5 || above > k_lens_trail * 1.6) {
        return;
    }
    const float way = 0.012 * sin(p.y * 17.0 + h.y * 6.2832) + 0.006 * sin(p.y * 41.0 + own.w * 6.2832);
    const float dx = p.x - (column + 0.5 + (h.z - 0.5) * 0.28) * k_lens_column - way;
    // Its beads: one in some rows of the way behind it, drying.
    const float row = floor(p.y / 0.024);
    const float4 bead = lens_random(uint(int(row) + 64), uint(int(column)), seed + 101u + uint(h.y * 65535.0));
    const float bead_y = (row + 0.5 + (bead.x - 0.5) * 0.4) * 0.024;
    const float gone = saturate((head - bead_y) / (k_lens_trail * 1.6));
    if (head > bead_y && bead.y < 0.7) {
        lens_drop(here, float2(dx + (bead.z - 0.5) * r * 0.5, p.y - bead_y), r * lerp(0.2, 0.5, bead.w) * sqrt(1.0 - gone), bead.xz, 0.08, texel);
    }
    // Its trail: a thread of water, bending sideways only.
    const float wide = r * 0.6 * (1.0 - above / k_lens_trail);
    if (above > 0.0 && wide > texel) {
        const float q = abs(dx) / wide;
        const float cover = 0.8 * (1.0 - smoothstep(0.7, 1.0, q)) * saturate(1.5 - 1.5 * above / k_lens_trail);
        if (cover > here.cover) {
            here.cover = cover;
            here.shift = float2(-dx - 0.05 * sign(dx) * q, 0.0);
            here.squeeze = 1.0 + 0.05 / wide;
            here.shade = 1.0 - 0.35 * smoothstep(0.4, 1.0, q);
        }
    }
    // The drop itself, longer above than below.
    lens_drop(here, float2(dx, (p.y - head) * (above > 0.0 ? 0.65 : 1.0)), r, float2(0.0, 0.5), 0.13, texel);
}

// Smooth noise, 0 to 1.
float lens_noise(float2 p, uint seed) {
    const float2 c = floor(p);
    const float2 f = p - c;
    const float2 s = f * f * (3.0 - 2.0 * f);
    const uint2 i = uint2(int2(c));
    return lerp(lerp(lens_random(i.x, i.y, seed).x, lens_random(i.x + 1u, i.y, seed).x, s.x),
                lerp(lens_random(i.x, i.y + 1u, seed).x, lens_random(i.x + 1u, i.y + 1u, seed).x, s.x), s.y);
}

// Ferns of frost, 0 to 1: feathers from a place in each cell of a grid, five ways and each as long as chance has it, fine
// barbs slanting off them; a pixel is the nearest place's. `sharp`: how many cells a pixel is.
float lens_ferns(float2 g, uint seed, float sharp) {
    const int2 c = int2(floor(g));
    float nearest = 1e9;
    float2 to = float2(0.0, 0.0);
    int2 whose = c;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const int2 cell = c + int2(x, y);
            const float2 d = g - float2(cell) - lens_random(uint(cell.x), uint(cell.y), seed).xy;
            const float far = dot(d, d);
            if (far < nearest) {
                nearest = far;
                to = d;
                whose = cell;
            }
        }
    }
    const float r = sqrt(nearest);
    const float a = (atan2(to.y, to.x) / 6.2831853 + 0.5) * 5.0;
    const float way = floor(a);
    const float4 h = lens_random(uint(whose.x) * 5u + uint(way), uint(whose.y), seed + 1u);
    const float across = (frac(a) - 0.3 - 0.4 * h.x) * 1.2566 * r; // from this feather's stem
    const float side = abs(across);
    const float reach = 0.35 + 0.75 * h.y;
    const float barb = abs(frac((r - side * (0.7 + 0.5 * h.z)) * 19.0 + (across > 0.0 ? 0.4 : 0.0)) - 0.5) * 2.0; // 0 along a barb's middle to 1 between two
    const float barbs = (1.0 - smoothstep(0.0, 0.8 + 38.0 * sharp, barb)) * (1.0 - smoothstep(0.0, 0.32 * (1.2 - r / reach), side));
    const float stem = 1.0 - smoothstep(0.0, 0.022 + sharp, side);
    return max(stem * 0.8, barbs) * (1.0 - smoothstep(reach * 0.5, reach, r));
}

// Frost from the edges in: `out_from` 0 in the picture's middle to 1 at its corners. White rime at the edges, grainy,
// feathers of crystals reaching on from it.
void lens_frosted(inout LensHere here, float2 p, float out_from, float frost, float texel) {
    const float front = 1.12 - 0.85 * frost; // where it has come to
    if (out_from < front - 0.6) {
        return;
    }
    const float broad = lens_noise(p * 5.0, 11u) * 0.55 + lens_noise(p * 13.0, 12u) * 0.3 + lens_noise(p * 37.0, 13u) * 0.15;
    const float2 bent = p + 0.11 * float2(lens_noise(p * 5.0, 3u), lens_noise(p * 5.0, 5u)) + 0.012 * float2(lens_noise(p * 31.0, 6u), lens_noise(p * 31.0, 7u));
    const float large = lens_ferns(bent * 6.0, 21u, 6.0 * texel);
    const float small = lens_ferns(bent * 17.0 + 3.7, 23u, 17.0 * texel);
    const float at = out_from + (broad - 0.5) * 0.7;
    const float rime = smoothstep(front - 0.1, front + 0.4, at);
    const float grain = lens_noise(p * 260.0, 8u) * 0.5 + lens_noise(p * 110.0, 9u) * 0.5;
    here.crystal = saturate(max(large, small * 0.8) * 0.75 + grain * 0.45);
    here.frost = saturate(rime * (0.55 + 0.4 * here.crystal) + (1.0 - rime) * smoothstep(front - 0.25, front + 0.05, at) * max(large, small) * 0.5) * saturate(frost * 8.0);
}

// What is on the lens at `uv` of a picture `aspect` times as wide as high, `texel` a pixel's height: `wet` and
// `frost` 0 to 1, the clocks in seconds within k_lens_round (`run`: the one drops run down by, still where the camera looks
// straight up or down).
LensHere lens_at(float2 uv, float aspect, float texel, float wet, float frost, float clock, float run) {
    LensHere here;
    here.shift = float2(0.0, 0.0);
    here.cover = 0.0;
    here.shade = 1.0;
    here.squeeze = 1.0;
    here.frost = 0.0;
    here.crystal = 0.0;
    const float2 p = float2(uv.x * aspect, uv.y);
    [branch] if (wet > 0.0) {
        lens_sitting(here, p, 9.0, wet * 0.55, clock, 1u, texel);
        lens_sitting(here, p + 0.37, 21.0, wet * 0.5, clock, 2u, texel);
        lens_sitting(here, p + 0.71, 48.0, wet * 0.4, clock, 3u, texel);
        lens_running(here, p, wet, run, 4u, texel);
    }
    [branch] if (frost > 0.0) {
        const float2 d = (uv * 2.0 - 1.0) * float2(lerp(1.0, aspect, 0.5), 1.0);
        lens_frosted(here, p, length(d) / length(float2(lerp(1.0, aspect, 0.5), 1.0)), frost, texel);
    }
    return here;
}
