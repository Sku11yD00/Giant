// Lights voxel bricks (src/voxel_light.h): for each filled voxel of the
// bricks listed, whether the sun reaches it (a march through the voxel
// world towards the sun) and the bounce and sky light reaching it (five
// cones, voxel_gi.slang, averaged with its neighbours' on the same surface), into its light word. Bricks just put in the pool
// are first cleared to "not lit" (cs_clear), so nothing reads what the pool
// index held before.
//
// Lamps (src/voxel_lamps.h): each brick lists the lamps reaching it; a
// voxel adds each one's light (with a march towards it for its shadow)
// into its lamp word.
//
// Layouts: LightPush and LightJob in src/gpu_layout.h.
#include "voxel_gi.slang"
#include "lights.slang"

struct LightPush {
    uint frame;
    uint frame_offset;
    uint jobs;     // LightJob each (cs_light), or u32 pool indices (cs_clear)
    uint jobs_offset;
    uint count;
    uint pool;
    uint table;
    uint levels;
    uint levels_offset;
    uint level_count;
    uint bricks_per_axis;
    uint light;    // write descriptor of the light pool
    uint lamps;    // write descriptor of the lamp words (lamps_on 0: none)
    uint lamps_on;
    uint lamp_lights; // gpu::Light each, then the jobs' entries
    uint lamp_lights_offset;
    uint lamp_entries_offset;
    uint bodies;      // gpu::VoxelBody each, then the jobs' entries
    uint bodies_offset;
    uint body_entries_offset;
    uint smooth_cones;
    uint land;        // the land's heights round the camera (LandMap; land_on 0: none)
    uint land_offset;
    float land_x;
    float land_z;
    uint land_on;
};
ConstantBuffer<LightPush> push : register(b0);

// One group row per brick: 2 groups of 64 threads, 4 words each.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_clear(uint3 id : SV_DispatchThreadID) {
    if (id.y >= push.count || id.x * 4 >= k_brick_voxels) {
        return;
    }
    const uint index = read_buffer(push.jobs).Load(push.jobs_offset + id.y * 4);
    // (Both slots: the voxels' and the thin ones' back faces'.)
    for (uint back = 0; back < 2; ++back) {
        const uint slot = light_slot(index, id.x * 4, back != 0u);
        write_buffer(push.light).Store4(slot * 4, uint4(0, 0, 0, 0));
        if (push.lamps_on != 0u) {
            write_buffer(push.lamps).Store4(slot * 4, uint4(0, 0, 0, 0));
        }
    }
}

// The light a lamp gives a voxel (centre, normal, size; `origin` a voxel out
// along the normal), over pi as light words hold it; 0 where the voxel
// world stands between them. Coarse voxels are much bigger than a lamp's
// reach: the light is taken over the voxel (from its nearest point for the
// reach, at least half a voxel away, the normal wrapped as the lamp gets
// inside it, a voxel only grazed by its reach taking as much less) so a
// distant town's lamps still light the coarse ground, and about as much.
float3 lamp_on_voxel(VoxelWorld w, LocalLight lamp, float3 centre, float3 n, float size, float3 origin, uint level) {
    const float3 to_light = lamp.position - centre;
    const float len = length(to_light);
    const float reach = max(len - 0.87 * size, 0.0);
    if (!(reach < lamp.range)) {
        return float3(0.0, 0.0, 0.0);
    }
    const float3 l = len > 1e-6 ? to_light / len : n; // (at its centre: straight on)
    const float q = reach * reach / (lamp.range * lamp.range);
    const float window = saturate(1.0 - q * q);
    const float d2 = max(len * len, 0.25 * size * size) + lamp.source_radius * lamp.source_radius;
    const float inside = saturate(size / max(len, 1e-6) - 0.5);
    const float n_dot_l = lerp(saturate(dot(n, l)), saturate(dot(n, l) * 0.5 + 0.5), inside);
    const float cone = light_cone(lamp, l);
    // How much of the voxel its reach covers, roughly (1 for small voxels).
    const float covered = saturate((lamp.range - max(len - 0.5 * size, 0.0)) / min(lamp.range, size));
    const float3 light = lamp.color * (window * window / d2 * cone * n_dot_l * covered / k_gi_pi);
    if (max(light.x, max(light.y, light.z)) < 1e-5) {
        return float3(0.0, 0.0, 0.0);
    }
    if (len < 0.87 * size) {
        return light; // the lamp in the voxel itself: nothing between
    }
    // Its shadow: the voxel world between (the lamp's own fitting, within a
    // couple of voxels of it, left out; the voxel's own surface too).
    const float3 from = origin;
    const float3 to = lamp.position - from;
    const float dist = length(to);
    if (dist <= size) {
        return light;
    }
    float hit_t;
    uint hit;
    uint hit_at;
    const bool blocked = march_voxels_from(w, from, to / dist, level, size * 0.5, dist, float4(lamp.position, 0.1),
                                           float4(n, dot(n, centre) + size), hit_t, hit, hit_at);
    return blocked ? float3(0.0, 0.0, 0.0) : light;
}

// --- Characters' bodies (src/voxel_bodies.h) --------------------------------
//
// The capsules a brick lists. One standing between a voxel and the sun
// shades it. Each hides the share of the voxel's sky and bounce light a
// ball there would (the cosine times the ball's solid angle over pi) and
// gives part of it back in its colour: within 4 radii that is the
// character occlusion pass's, on the pixels (occluders.slang, fading over
// its last radius), so here only what lies past it counts, in from 3 to 4
// radii and out again from 6 to 8. The sunlight falling on a capsule is
// sent on to the voxels round it (out to 8 radii as well).
static const uint k_max_voxel_bodies = 12;
static const uint k_voxel_body_bytes = 48;

struct VoxelBody {
    float3 a;
    float radius;
    float3 b;
    float3 albedo;
};

VoxelBody load_body(ByteAddressBuffer buffer, uint at) {
    VoxelBody body;
    const float4 a = asfloat(buffer.Load4(at));
    const float4 b = asfloat(buffer.Load4(at + 16));
    body.a = a.xyz;
    body.radius = a.w;
    body.b = b.xyz;
    body.albedo = asfloat(buffer.Load3(at + 32));
    return body;
}

// The point of the capsule's axis nearest `p`.
float3 body_axis_point(VoxelBody body, float3 p) {
    const float3 ab = body.b - body.a;
    const float h = saturate(dot(p - body.a, ab) / max(dot(ab, ab), 1e-12));
    return body.a + ab * h;
}

// Whether the ray from `o` along unit `d` meets the capsule: the ray's and
// the axis's nearest points are within its radius, ahead of `o`.
bool body_blocks(VoxelBody body, float3 o, float3 d) {
    const float3 u = body.b - body.a;
    const float3 w = body.a - o;
    const float uu = dot(u, u);
    const float ud = dot(u, d);
    const float uw = dot(u, w);
    const float dw = dot(d, w);
    const float det = uu - ud * ud;
    float s = det > 1e-6 * max(uu, 1.0) ? saturate((ud * dw - uw) / det) : 0.0;
    float t = max(dw + s * ud, 0.0);
    if (uu > 1e-12) {
        s = saturate((t * ud - uw) / uu);
    }
    t = max(dw + s * ud, 0.0);
    const float3 gap = body.a + u * s - (o + d * t);
    return t > 0.0 && dot(gap, gap) <= body.radius * body.radius;
}

// The mean brightness of a matt ball lit by the sun, seen from where the
// angle between the sun and the eye at the ball is acos(`c`): 2/3 lit
// full on, none from behind (times its colour and the sun's light over pi).
float lit_ball(float c) {
    const float alpha = acos(clamp(c, -1.0, 1.0));
    return (2.0 / (3.0 * k_gi_pi)) * (sin(alpha) + (k_gi_pi - alpha) * cos(alpha));
}

groupshared uint g_filled[k_light_slots]; // a face to light: voxel, + 512 for a thin voxel's back face
groupshared uint g_count;
groupshared uint g_gathered[k_light_slots]; // each face's own gather (a light word), before the averaging
groupshared float g_body_sun[k_max_voxel_bodies]; // per listed body: whether the sun reaches it

groupshared uint g_averaged[k_light_slots]; // each face's gather averaged with its neighbours' (a light word)

// What a brick's faces held before this round and what the round gives them (averaged, as what they held was:
// the faces' own gathers summed differ from it for good wherever the averaging carries light across a brick's
// edge, and such bricks began their means again every round), summed (luminance, in 1024ths), and how many of
// them, and the faces' differences squared: whether its light as a whole has changed (rounds_kept). Each
// thread's own (x was, y now, z squares, w faces), summed in two steps of sixteen.
groupshared float4 g_part[k_light_threads];
groupshared float4 g_sixteenth[16];

// How a voxel's cones are turned: anything that differs from each neighbour's, and from round to round
// (`round`: the frame's number). Five cones are few: with a turn that stayed, a room lit through small
// windows kept the same lucky and unlucky voxels for good, and its plain walls and ceilings were blotched a
// metre across, however long one waited (a house of 0.2 m kit walls, the owner's machine, 2026-12-29; twenty
// cones a voxel made them even, at 3.5 times the pass's time). Turned anew each round the rounds differ, and
// a face keeps their mean (light_kept).
uint turn_hash(int3 voxel, uint round) {
    uint h = (uint(voxel.x) * 73856093u) ^ (uint(voxel.y) * 19349663u) ^ (uint(voxel.z) * 83492791u) ^ (round * 2654435761u);
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}
float2 cone_turn(uint h) { return float2(float(h & 1023u), float((h >> 10) & 1023u)) / 1024.0; }

// The share a face takes of a round's light when its mean is of `rounds` rounds so far. The first rounds after
// a change count for most (light takes a few rounds to pass from wall to wall: an even mean of them held on to
// the first, and a room followed the sun's jump in five seconds for two); then by and by a running mean of
// sixty-four, which no longer wanders to the eye (of sixteen, a ceiling's patches drifted by a sixth in 2 s).
float round_share(uint rounds) {
    const float of[8] = {1.0, 1.5, 2.0, 3.0, 5.0, 10.0, 24.0, 64.0};
    return 1.0 / of[min(rounds, 7u)];
}

// How many rounds a brick's faces may count their means as, at most, by its light as a whole: `was` before the
// round and `now` given by it, summed over `known` faces, and `squares` of each face's difference. A round's
// sum is off by chance too: by about half a face's light over the root of the faces, or, where the faces
// scatter more than that (round a window or a patch of sun a cone finds the sky or misses it), by their
// scatter about the brick's own shift, twice over as neighbours share their gathers. Past five times that the
// light has changed (a door opened, a wall blown out, a lamp put out) and the means begin again; from 3.5
// and 2.5 times they are of three and five rounds at most, and follow in a few. (At twice, a fifth of all
// rounds passed for changes and the light wandered; with no heed to the scatter, bricks by the windows began
// again every few rounds.) A face judged alone took its lucky rounds for changes: the bright ones only, and a
// room's brick edges glowed.
uint rounds_kept(float was, float now, float squares, float known) {
    const float top = max(now, was) + 1e-5;
    const float faces = max(known, 1.0);
    const float scatter = sqrt(max(squares - (now - was) * (now - was) / faces, 0.0));
    const float by_chance = max(0.5 / sqrt(faces) + 0.02, 2.0 * scatter / top);
    const float times = abs(now - was) / (top * by_chance);
    return times > 5.0 ? 0u : (times > 3.5 ? 3u : (times > 2.5 ? 5u : 7u));
}

// Where the averaging looks from: the brick being lit.
struct SurfaceBrick {
    uint index; // in the pool
    uint level;
    int3 in_window; // from the window's first brick
    int3 first;     // ...which is this
};

// The voxel at `v` (0 to 7 in the brick being lit, past it a neighbour brick's): its brick's pool index,
// its place in it and its packed word. False: empty, not built or out of the window.
bool surface_voxel(ByteAddressBuffer pool, ByteAddressBuffer table, SurfaceBrick from, int3 v, out uint held, out uint at,
                   out uint packed) {
    held = from.index;
    at = 0u;
    packed = 0u;
    const int3 over = v >> 3;
    if (any(over != int3(0, 0, 0))) {
        const int bricks = int(push.bricks_per_axis);
        const int3 b = from.in_window + over;
        if (any(b < int3(0, 0, 0)) || any(b >= int3(bricks, bricks, bricks))) {
            return false;
        }
        held = table.Load((from.level * uint(bricks * bricks * bricks) + slot_of(from.first + b, bricks)) * 4);
        if (held >= k_unbuilt) {
            return false;
        }
    }
    const int3 local = v & 7;
    at = uint(local.x + 8 * (local.y + 8 * local.z));
    if (((pool.Load(held * k_brick_bytes + (at >> 5) * 4) >> (at & 31u)) & 1u) == 0u) {
        return false;
    }
    packed = pool.Load(held * k_brick_bytes + 64 + at * 4);
    return true;
}

// How far two faces are of one surface, by their normals.
float same_surface(float3 a, float3 b) { return saturate(dot(a, b) * 5.0 - 4.0); }

// Whether something stands on the face of the voxel at `v` (normal `n`, `out_step`: a voxel out along its
// largest axis): the floor that runs on under a wall, a wall's end behind the wall it meets. What such a
// face gathers is not its room's light: its cones start inside what stands on it, and see the other side.
bool surface_covered(ByteAddressBuffer pool, ByteAddressBuffer table, SurfaceBrick from, int3 v, int3 out_step, float3 n) {
    uint held;
    uint at;
    uint packed;
    return surface_voxel(pool, table, from, v + out_step, held, at, packed) && same_surface(face_normal(packed, n), n) <= 0.0;
}

// The light word of the voxel at `v`, its face looking the way of `n`, and how much it is of the same
// surface (0: empty, not lit yet, covered or facing elsewhere). In the brick this round's gather; next
// door what the last round left.
float surface_mate(RWByteAddressBuffer light, ByteAddressBuffer pool, ByteAddressBuffer table, SurfaceBrick from, int3 v,
                   int3 out_step, float3 n, out uint word) {
    word = 0u;
    uint held;
    uint at;
    uint packed;
    if (!surface_voxel(pool, table, from, v, held, at, packed)) {
        return 0.0;
    }
    const float same = same_surface(face_normal(packed, n), n);
    if (same <= 0.0 || surface_covered(pool, table, from, v, out_step, n)) {
        return 0.0;
    }
    const uint slot = face_slot(held, at, packed, n);
    word = held == from.index ? g_gathered[slot - held * k_light_slots] : light.Load(slot * 4);
    return light_lit(word) ? same : 0.0;
}

// A face's gather averaged with those round it on the same surface, two voxels each way (a tent):
// each looks along its own five cones, so 25 together see as with many more, for the price of
// five. The surface is followed where it slopes; past an edge or under a wall it ends. A covered
// face (surface_covered) takes only its neighbours', the darker ones more: between a room's floor and
// the street's under the wall, the light must not come in.
static const int k_mates = 2;
static const float k_beyond = 3.0;
float3 surface_average(RWByteAddressBuffer light, ByteAddressBuffer pool, ByteAddressBuffer table, SurfaceBrick from, int3 v,
                       float3 n, uint own) {
    const float3 size = abs(n);
    const uint axis = size.x > size.y ? (size.x > size.z ? 0u : 2u) : (size.y > size.z ? 1u : 2u);
    const uint ua = (axis + 1u) % 3u;
    const uint va = (axis + 2u) % 3u;
    const float rise_u = -n[ua] / n[axis];
    const float rise_v = -n[va] / n[axis];
    int3 out_step = int3(0, 0, 0);
    out_step[axis] = n[axis] > 0.0 ? 1 : -1;
    const bool covered = surface_covered(pool, table, from, v, out_step, n);
    float weight = covered ? 0.0 : float((k_mates + 1) * (k_mates + 1));
    float3 sum = unpack_light(own) * weight;
    // Those next door hold what they had a round ago, averaged with this brick's of the round before: old
    // light (a wood grown over a sunny field) died away in the bricks and lingered along their edges, round
    // after round, as a grid of lines on the ground. So together they count for no more than k_beyond times
    // the most of this brick's own gathers here, nor less than that part of the least (nearer to them, steady
    // light changed at the edges too, as a few of the cones hit a window). A covered face only for no more:
    // the dark room past a wall is what it is to take.
    float3 beyond = float3(0.0, 0.0, 0.0);
    float beyond_weight = 0.0;
    float3 low = covered ? float3(0.0, 0.0, 0.0) : unpack_light(own);
    float3 high = covered ? float3(0.0, 0.0, 0.0) : unpack_light(own);
    uint fresh = covered ? 0u : 1u;
    uint near = 0u; // the eight beside it: which are of the surface
    // The eight beside it first, then those past them, each only over one that is.
    for (uint ring = 0; ring < 2; ++ring) {
        const int reach = ring == 0 ? 1 : k_mates;
        for (int j = -reach; j <= reach; ++j) {
            for (int i = -reach; i <= reach; ++i) {
                const bool inner = max(abs(i), abs(j)) <= 1;
                if (inner != (ring == 0) || (i == 0 && j == 0)) {
                    continue;
                }
                const uint bit = uint(clamp(i, -1, 1) * (abs(i) == 2 || inner ? 1 : 0) + 1 +
                                      3 * (clamp(j, -1, 1) * (abs(j) == 2 || inner ? 1 : 0) + 1));
                if (!inner && ((near >> bit) & 1u) == 0u) {
                    continue;
                }
                int3 at = v;
                at[ua] += i;
                at[va] += j;
                at[axis] += int(round(rise_u * float(i) + rise_v * float(j)));
                uint word;
                const float same = surface_mate(light, pool, table, from, at, out_step, n, word);
                if (same > 0.0) {
                    near |= inner ? 1u << bit : 0u;
                    const float3 lit = unpack_light(word);
                    float share = same * float((k_mates + 1 - abs(i)) * (k_mates + 1 - abs(j)));
                    if (covered) {
                        share /= dot(lit, float3(0.2126, 0.7152, 0.0722)) + 1e-3;
                    }
                    if (any((at >> 3) != int3(0, 0, 0))) {
                        beyond += share * lit;
                        beyond_weight += share;
                    } else {
                        sum += share * lit;
                        weight += share;
                        low = min(low, lit);
                        high = max(high, lit);
                        ++fresh;
                    }
                }
            }
        }
    }
    if (beyond_weight > 0.0) {
        float3 mean = beyond / beyond_weight;
        if (fresh >= 4u) { // (fewer tell too little)
            mean = clamp(mean, low / k_beyond, high * k_beyond);
        }
        sum += mean * beyond_weight;
        weight += beyond_weight;
    }
    return weight > 0.0 ? sum / weight : unpack_light(own);
}

// Whether a coarse voxel (k_buried_from metres and more) lies under the land, all of it: 1 from half its size down.
// Its cones start a voxel out, which for one that holds a tunnel's roof 10 m down is in the land's own voxel: they met
// no land and took the open sky, and as the up-facing voxel nearest the floor under it, it lit a strip of that floor
// from 115 m on (the owner's machine, 2026-12-26). So no sky for it (g_buried): what comes down there comes by the finer
// levels, and they are what is looked at first; the light of what its cones meet, lamplit walls, it keeps. By the land's map over its
// middle and corners, or past the map by `land`, the job's (metres over the voxel's top;
// nowhere over the land in the whole brick), if the brick has no `holes` in the land over it: a pit is under no land.
static const float k_buried_from = 7.0;
float buried(float3 centre, float size, float land, bool holes) {
    if (size < k_buried_from) {
        return 0.0;
    }
    float all_under = 1.0;
    for (uint k = 0u; k < 5u; ++k) {
        const float2 to = k == 4u ? float2(0.0, 0.0) : float2((k & 1u) != 0u ? 0.4 : -0.4, (k & 2u) != 0u ? 0.4 : -0.4);
        float over;
        const float3 at = centre + float3(to.x, 0.5, to.y) * size;
        const bool known = over_land(g_land, at, over) && !land_hole(g_land, at);
        all_under = min(all_under, known ? saturate(-over / size * 4.0 - 1.0) : 0.0);
    }
    return holes ? all_under : max(all_under, saturate(land / size * 4.0 - 1.0));
}

// One group per brick, 256 threads: its filled voxels' faces are listed first (in
// order within each wave: neighbours' marches run alike; a thin voxel's two
// faces as two), then lit one a thread, two at most (four for a brick full of
// thin voxels). A brick's time is a voxel's or two's, not up to 8
// voxels' in turn as with 64 threads: a forest's bricks are full and their
// marches long, and the frame waited on the slowest brick however few were
// lit. (512 threads would need the shader in 128 registers a thread.)
static const uint k_light_threads = 256;

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_light(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (group.x >= push.count) {
        return;
    }
    g_smooth_cones = push.smooth_cones != 0u;
    g_land.buffer = push.land;
    g_land.offset = push.land_offset;
    g_land.corner = float2(push.land_x, push.land_z);
    g_land.on = push.land_on != 0u;
    ByteAddressBuffer jobs = read_buffer(push.jobs);
    const uint at = push.jobs_offset + group.x * 48;
    const uint4 head = jobs.Load4(at);
    const int3 brick = asint(jobs.Load4(at + 16)).xyz;
    const float4 over = asfloat(jobs.Load4(at + 32));
    const uint index = head.x;
    const uint level = head.y & 0x7fffffffu; // (its top bit: holes in the land over it, gpu_layout.h)
    ByteAddressBuffer pool = read_buffer(push.pool);
    RWByteAddressBuffer light = write_buffer(push.light);
    const uint base = index * k_brick_bytes;

    if (lane == 0) {
        g_count = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 0; k < k_brick_voxels / k_light_threads; ++k) {
        const uint v = lane + k * k_light_threads;
        const uint word = pool.Load(base + (v >> 5) * 4);
        const bool full = ((word >> (v & 31u)) & 1u) != 0u;
        // Its faces (a thin voxel's two): one add a wave, the wave's in order.
        const uint faces = full ? (thin_voxel(pool.Load(base + 64 + v * 4)) ? 2u : 1u) : 0u;
        const uint wave_faces = WaveActiveSum(faces);
        uint first = 0;
        if (WaveIsFirstLane() && wave_faces > 0u) {
            InterlockedAdd(g_count, wave_faces, first);
        }
        first = WaveReadLaneFirst(first) + WavePrefixSum(faces);
        if (full) {
            g_filled[first] = v;
            if (faces == 2u) {
                g_filled[first + 1u] = v + k_brick_voxels;
            }
        } else {
            light.Store(light_slot(index, v, false) * 4, 0u); // empty: never read
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const Frame f = load_frame(push.frame, push.frame_offset);
    VoxelWorld w;
    w.pool = push.pool;
    w.table = push.table;
    w.levels = push.levels;
    w.levels_offset = push.levels_offset;
    w.level_count = push.level_count;
    w.bricks_per_axis = push.bricks_per_axis;
    w.stand_ins = 0u; // everything casts and bounces
    w.lamps = push.lamps;
    w.lamps_on = push.lamps_on;
    const Level l = load_level(read_buffer(push.levels), push.levels_offset, level);
    const float3 brick_min = l.origin + float3(brick - l.brick) * l.brick_size;
    const float size = l.brick_size / 8.0;
    const float3 sun_dir = f.sun_direction.xyz;
    const bool sun_up = dot(sun_dir, sun_dir) > 0.5;
    // Its bodies: whether the sun reaches each (one march a body a brick:
    // from just outside its end nearest the sun, through the voxel world at
    // its finest; and none of the brick's much wider capsules, a giant's
    // leg, in the way).
    const uint body_word = jobs.Load(at + 28);
    const uint body_first = body_word >> 4;
    const uint body_count = min(body_word & 15u, k_max_voxel_bodies);
    ByteAddressBuffer bodies = read_buffer(push.bodies);
    if (lane < body_count) {
        float lit = 0.0;
        if (sun_up) {
            const VoxelBody body = load_body(
                bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + lane) * 4) * k_voxel_body_bytes);
            const float finest = load_level(read_buffer(push.levels), push.levels_offset, 0u).brick_size / 8.0;
            const float3 end = dot(body.b - body.a, sun_dir) > 0.0 ? body.b : body.a;
            const float3 from = end + sun_dir * (body.radius + finest);
            float hit_t;
            uint hit;
            uint hit_at;
            lit = march_voxels_from(w, from, sun_dir, 0u, 0.0, 3.0e38, float4(0.0, 0.0, 0.0, -1.0),
                                    float4(0.0, 0.0, 0.0, 0.0), hit_t, hit, hit_at)
                      ? 0.0
                      : 1.0;
            for (uint o = 0; o < body_count && lit > 0.0; ++o) {
                const VoxelBody other = load_body(
                    bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + o) * 4) * k_voxel_body_bytes);
                if (o != lane && other.radius >= 2.0 * body.radius && body_blocks(other, from, sun_dir)) {
                    lit = 0.0;
                }
            }
        }
        g_body_sun[lane] = lit;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = g_count;
    for (uint j = lane; j < count; j += k_light_threads) {
        const uint i = g_filled[j] & (k_brick_voxels - 1u);
        const bool back = g_filled[j] >= k_brick_voxels; // (a thin voxel's back face)
        const uint packed = pool.Load(base + 64 + i * 4);
        const float3 centre = brick_min + (float3(float(i & 7u), float((i >> 3) & 7u), float(i >> 6)) + 0.5) * size;
        const float3 n = back ? -unpack_normal(packed) : unpack_normal(packed);
        const uint slot = light_slot(index, i, back);
        // Out of its own voxel first, along the normal.
        const float3 origin = centre + n * size;
        // How far under the land it starts: from a voxel's depth on (a wall's foot at the ground's level is
        // not), at two all of it (LightJob::ground: the land's
        // height over the brick's corners).
        const float2 across = saturate((origin.xz - brick_min.xz) / l.brick_size);
        const float land = lerp(lerp(over.x, over.y, across.x), lerp(over.z, over.w, across.x), across.y);
        g_under = saturate((land - (origin.y - brick_min.y)) / size - 1.0);
        g_buried = buried(centre, size, land - (centre.y + 0.5 * size - brick_min.y), (head.y >> 31) != 0u);
        g_under = max(g_under, g_buried);
        bool sun = false;
        // Its bodies (see above).
        bool body_shade = false;
        float body_through = 1.0;                      // of its ambient light, past the far share they hide
        float3 body_back = float3(0.0, 0.0, 0.0);      // of what they hide, the share given back, by colour
        float3 body_sunlit = float3(0.0, 0.0, 0.0);    // the sunlight on them, sent on
        float body_hidden = 0.0;                       // what they hide, summed
        float body_open = 1.0;                         // ...and multiplied (overlapping capsules hide the same sky)
        float body_most = 0.0;
        float3 body_towards = float3(0.0, 0.0, 0.0);
        float body_gap = 0.0;
        for (uint q = 0; q < body_count; ++q) {
            const VoxelBody body = load_body(
                bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + q) * 4) * k_voxel_body_bytes);
            body_shade = body_shade || (sun_up && body_blocks(body, origin, sun_dir));
            const float3 to = body_axis_point(body, origin) - origin;
            const float d = max(length(to), 1e-4);
            const float3 dir = to / d;
            const float r = body.radius;
            const float out_of_reach = saturate((8.0 * r - d) / (2.0 * r));
            // (Inside it: less the deeper, as the pixels' pass has it.)
            const float solid = d >= r ? (r * r) / (d * d) : (d * d) / (r * r);
            const float hidden = min(saturate(dot(n, dir)) * solid, 0.9) * out_of_reach;
            if (hidden <= 0.0) {
                continue;
            }
            const float far_share = hidden * saturate(d / r - 3.0);
            body_through *= 1.0 - far_share;
            body_back += body.albedo * (0.5 * far_share);
            body_hidden += hidden;
            body_open *= 1.0 - hidden;
            if (sun_up) {
                body_sunlit += body.albedo * (g_body_sun[q] * lit_ball(dot(sun_dir, -dir)) * hidden);
            }
            if (hidden > body_most) {
                body_most = hidden;
                body_towards = dir;
                body_gap = d - r;
            }
        }
        if (!body_shade && dot(n, sun_dir) > 0.0 && sun_up) {
            float hit_t;
            uint hit;
            uint hit_at;
            // The voxel's own surface is left out: a plane a voxel above its
            // centre, as a surface on a voxel boundary fills a voxel on each
            // side, and the inner one's must not shade it.
            sun = !march_voxels_from(w, origin, sun_dir, level, size * 0.5, 3.0e38, float4(0.0, 0.0, 0.0, -1.0),
                                     float4(n, dot(n, centre) + size), hit_t, hit, hit_at);
        }
        // (In a character's shade the light is the round's own, to follow her at once: its cones stay turned as
        // they are, or it would flicker from round to round.)
        const bool in_shade = body_most > 1e-4;
        float3 bounce = gather_cones(w, light, f, origin, n, centre + n * size, level, size,
                                     cone_turn(turn_hash(brick * 8 + int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)),
                                                         in_shade ? 0u : f.frame_number)));
        if (body_most > 1e-4) {
            // Only where the voxel world lets the one hiding most be seen (a wall between: as if none).
            bool seen = true;
            if (body_gap > size) {
                float hit_t;
                uint hit;
                uint hit_at;
                seen = !march_voxels_from(w, origin, body_towards, level, size * 0.5, body_gap, float4(0.0, 0.0, 0.0, -1.0),
                                          float4(n, dot(n, centre) + size), hit_t, hit, hit_at);
            }
            if (seen) {
                // (Capsules one behind another hide the same sky: their light counts once.)
                const float once = min(1.0, (1.0 - body_open) / max(body_hidden, 1e-6));
                bounce = bounce * (body_through + min(body_back, float3(1.0, 1.0, 1.0) * (1.0 - body_through))) +
                         body_sunlit * f.sun_light.rgb * (once / k_gi_pi);
            }
        }
        g_gathered[g_filled[j]] = pack_light_rounded(bounce, sun, in_shade ? 1u : 0u, 0.5); // (its rounds' bits: in a character's shade)
        if (push.lamps_on != 0u) {
            float3 lamp = float3(0.0, 0.0, 0.0);
            ByteAddressBuffer lamps = read_buffer(push.lamp_lights);
            for (uint k = 0; k < head.w; ++k) {
                const uint li = lamps.Load(push.lamp_entries_offset + (head.z + k) * 4);
                lamp += lamp_on_voxel(w, load_light(lamps, push.lamp_lights_offset + li * k_light_bytes), centre, n,
                                      size, origin, level);
            }
            write_buffer(push.lamps).Store(slot * 4, pack_light(lamp, false));
        }
    }
    // Each face's own gather, averaged with its neighbours' (one round's: the brick's own are all here), then
    // with what the face held: the mean of its rounds.
    GroupMemoryBarrierWithGroupSync();
    ByteAddressBuffer table = read_buffer(push.table);
    SurfaceBrick from;
    from.index = index;
    from.level = level;
    from.in_window = brick - l.brick;
    from.first = l.brick;
    float4 sums = float4(0.0, 0.0, 0.0, 0.0);
    for (uint m = lane; m < count; m += k_light_threads) {
        const uint i = g_filled[m] & (k_brick_voxels - 1u);
        const bool back = g_filled[m] >= k_brick_voxels;
        const uint packed = pool.Load(base + 64 + i * 4);
        const float3 n = back ? -unpack_normal(packed) : unpack_normal(packed);
        const uint own = g_gathered[g_filled[m]];
        const int3 voxel = int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6));
        const float3 averaged = surface_average(light, pool, table, from, voxel, n, own);
        g_averaged[g_filled[m]] = pack_light_rounded(averaged, light_sun(own), light_rounds(own), 0.5);
        const uint before = light.Load(light_slot(index, i, back) * 4);
        if (light_lit(before) && light_rounds(own) == 0u) {
            const float held = dot(unpack_light(before), float3(0.2126, 0.7152, 0.0722));
            const float given = dot(min(averaged, float3(63.75, 63.75, 63.75)), float3(0.2126, 0.7152, 0.0722));
            sums += float4(held, given, (given - held) * (given - held), 1.0);
        }
    }
    g_part[lane] = sums;
    GroupMemoryBarrierWithGroupSync();
    if (lane < 16u) {
        float4 part = float4(0.0, 0.0, 0.0, 0.0);
        for (uint t = 0; t < k_light_threads / 16u; ++t) {
            part += g_part[lane * (k_light_threads / 16u) + t];
        }
        g_sixteenth[lane] = part;
    }
    GroupMemoryBarrierWithGroupSync();
    float4 all = float4(0.0, 0.0, 0.0, 0.0);
    for (uint u = 0; u < 16u; ++u) {
        all += g_sixteenth[u];
    }
    const uint kept = rounds_kept(all.x, all.y, all.z, all.w);
    for (uint q = lane; q < count; q += k_light_threads) {
        const uint i = g_filled[q] & (k_brick_voxels - 1u);
        const bool back = g_filled[q] >= k_brick_voxels;
        const int3 voxel = int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6));
        const uint own = g_averaged[g_filled[q]];
        float3 bounce = unpack_light(own);
        const uint was = light.Load(light_slot(index, i, back) * 4);
        // (A face in a character's shade, or just out of it: this round's alone.)
        const bool in_shade = light_rounds(own) != 0u;
        const uint rounds = light_lit(was) && !in_shade ? min(light_rounds(was), kept) : 0u;
        bounce = lerp(unpack_light(was), bounce, round_share(rounds));
        const float round_up = float(turn_hash(brick * 8 + voxel + int3(back ? 8 : 0, 0, 0), f.frame_number ^ 0x9e3779b9u) >> 8) / 16777216.0;
        light.Store(light_slot(index, i, back) * 4,
                    pack_light_rounded(bounce, (own & 0x80000000u) != 0u, in_shade ? 0u : rounds + 1u, rounds == 0u ? 0.5 : round_up));
    }
}
